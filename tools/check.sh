#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
scratch_root=${TMPDIR:-/tmp}
check_dir=$(mktemp -d "${scratch_root%/}/impartialkid-check.XXXXXX")
build_dir="$check_dir/build"

cleanup()
{
    rm -rf "$check_dir"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

elapsed()
{
    start_time=$1
    end_time=$(date +%s)
    printf '%s' "$((end_time - start_time))"
}

printf 'Compiler selection: %s\n' "${CC:-CMake default}"
cmake --version | sed -n '1p'

started=$(date +%s)
if ! cmake -S "$root" -B "$build_dir" -DBUILD_TESTING=ON \
    -DIMPARTIALKID_ENABLE_LIBFUTURO=ON; then
    printf '%s\n' 'Configure/fetch failed for pinned public libfuturo or Nesturbator source.' >&2
    exit 1
fi
compiler_path=$(sed -n 's/^CMAKE_C_COMPILER:[^=]*=//p' "$build_dir/CMakeCache.txt")
if [ -n "$compiler_path" ]; then
    printf 'Compiler: %s\n' "$compiler_path"
    "$compiler_path" --version | sed -n '1p'
fi
printf 'Configure: %s s\n' "$(elapsed "$started")"

registered_tests=$(ctest --test-dir "$build_dir" --show-only)
for test_name in f8_reset_cart diagnostic_devices diagnostic_replay machine_rule_negative_control; do
    if ! printf '%s\n' "$registered_tests" | awk -v expected="$test_name" \
        '$1 == "Test" && $3 == expected { found = 1 } END { exit !found }'; then
        printf 'Required native test is not registered: %s\n' "$test_name" >&2
        exit 1
    fi
done
while IFS= read -r test_name; do
    if [ -n "$test_name" ] && ! printf '%s\n' "$registered_tests" | awk -v expected="$test_name" \
        '$1 == "Test" && $3 == expected { found = 1 } END { exit !found }'; then
        printf 'Required libfuturo test is not registered: %s\n' "$test_name" >&2
        exit 1
    fi
done < "$build_dir/required-libfuturo-tests.txt"
printf '%s\n' 'Required native and libfuturo tests: registered'

started=$(date +%s)
cmake --build "$build_dir"
printf 'Build: %s s\n' "$(elapsed "$started")"

started=$(date +%s)
required_test_regex='^(f8_reset_cart|diagnostic_devices|diagnostic_replay|machine_rule_negative_control'
while IFS= read -r test_name; do
    if [ -n "$test_name" ]; then
        required_test_regex="${required_test_regex}|${test_name}"
    fi
done < "$build_dir/required-libfuturo-tests.txt"
required_test_regex="${required_test_regex})$"
ctest --test-dir "$build_dir" --output-on-failure --no-tests=error \
    -R "$required_test_regex"
printf 'CTest: %s s\n' "$(elapsed "$started")"

sh "$root/tools/check-public-tree.sh" --index
printf '%s\n' 'Public-tree index check: passed'
