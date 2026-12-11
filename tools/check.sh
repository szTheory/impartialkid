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
cmake -S "$root" -B "$build_dir" -DBUILD_TESTING=ON
compiler_path=$(sed -n 's/^CMAKE_C_COMPILER:[^=]*=//p' "$build_dir/CMakeCache.txt")
if [ -n "$compiler_path" ]; then
    printf 'Compiler: %s\n' "$compiler_path"
    "$compiler_path" --version | sed -n '1p'
fi
printf 'Configure: %s s\n' "$(elapsed "$started")"

started=$(date +%s)
cmake --build "$build_dir"
printf 'Build: %s s\n' "$(elapsed "$started")"

started=$(date +%s)
ctest --test-dir "$build_dir" --output-on-failure --no-tests=error
printf 'CTest: %s s\n' "$(elapsed "$started")"

sh "$root/tools/check-public-tree.sh" --index
printf '%s\n' 'Public-tree index check: passed'
