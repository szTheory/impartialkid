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

hash_stream()
{
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum | awk '{print $1}'
    else
        shasum -a 256 | awk '{print $1}'
    fi
}

source_identity()
{
    (
        cd "$root"
        find . \
            \( -name .git -o -name .planning -o -name .local -o -name .gsd \
               -o -name build -o -name 'build-*' -o -name out -o -name dist \) \
            -prune -o -type f -print |
            LC_ALL=C sort |
            while IFS= read -r path; do
                digest=$(cmake -E sha256sum "$path" | awk 'NR == 1 { print $1 }')
                printf '%s  %s\n' "$digest" "$path"
            done |
            hash_stream
    )
}

elapsed_started=$(date +%s)
source_digest=$(source_identity)
source_id="public-tree-sha256:$source_digest"
printf 'Source identity: %s\n' "$source_id"
printf 'Compiler selection: %s\n' "${CC:-CMake default}"
cmake --version | sed -n '1p'

started=$(date +%s)
if ! env \
    GIT_TERMINAL_PROMPT=0 \
    GIT_CONFIG_COUNT=2 \
    GIT_CONFIG_KEY_0=http.lowSpeedLimit \
    GIT_CONFIG_VALUE_0=1024 \
    GIT_CONFIG_KEY_1=http.lowSpeedTime \
    GIT_CONFIG_VALUE_1=60 \
    cmake -S "$root" -B "$build_dir" -DBUILD_TESTING=ON \
        -DIMPARTIALKID_ENABLE_LIBFUTURO=ON \
        -DIK_SOURCE_IDENTITY="$source_id"; then
    printf '%s\n' 'Configure/fetch failed for pinned public libfuturo or Nesturbator source.' >&2
    exit 1
fi
compiler_path=$(sed -n 's/^CMAKE_C_COMPILER:[^=]*=//p' "$build_dir/CMakeCache.txt")
if [ -n "$compiler_path" ]; then
    printf 'Compiler: %s\n' "$compiler_path"
    "$compiler_path" --version | sed -n '1p'
fi
printf 'Configure: %s s\n' "$(elapsed "$started")"
printf 'Fetch idle bound: 60 s below 1024 bytes/s\n'

expected_tests='channel_f_f8
channel_f_devices
f8_reset_cart
diagnostic_devices
diagnostic_replay
machine_rule_negative_control
libretro_abi
channel_f_no_content
production_media_refusal
staged_diagnostic
setup_steam_deck
promote_rehearsal
native_boot_trace
retail_boot_checks
libfuturo_source
libfuturo_relocated
libfuturo_content_contract'
actual_required_tests=$(cat "$build_dir/required-tests.txt")
if [ "$actual_required_tests" != "$expected_tests" ]; then
    printf 'Required test set mismatch.\nExpected:\n%s\nActual:\n%s\n' \
        "$expected_tests" "$actual_required_tests" >&2
    exit 1
fi

registered_tests=$(ctest --test-dir "$build_dir" --show-only)
while IFS= read -r test_name; do
    if [ -n "$test_name" ] && ! printf '%s\n' "$registered_tests" | awk -v expected="$test_name" \
        '$1 == "Test" && $3 == expected { found = 1 } END { exit !found }'; then
        printf 'Required test is not registered: %s\n' "$test_name" >&2
        exit 1
    fi
done <<EOF
$expected_tests
EOF
printf '%s\n' 'Exact native, SDK, ABI and staged test set: registered'

started=$(date +%s)
cmake --build "$build_dir"
printf 'Build: %s s\n' "$(elapsed "$started")"

started=$(date +%s)
ctest --test-dir "$build_dir" --output-on-failure --no-tests=error --timeout 180 \
    -R '^channel_f_f8$|^channel_f_devices$|^f8_reset_cart$|^diagnostic_devices$|^diagnostic_replay$|^machine_rule_negative_control$|^libretro_abi$|^channel_f_no_content$|^production_media_refusal$|^staged_diagnostic$|^setup_steam_deck$|^promote_rehearsal$|^native_boot_trace$|^retail_boot_checks$|^libfuturo_source$|^libfuturo_relocated$|^libfuturo_content_contract$'
printf 'CTest: %s s\n' "$(elapsed "$started")"
if [ -f "$build_dir/tests/staged-diagnostic-evidence.txt" ]; then
    printf '%s\n' 'Staged diagnostic evidence:'
    sed 's/^/  /' "$build_dir/tests/staged-diagnostic-evidence.txt"
else
    printf '%s\n' 'Staged diagnostic evidence file is missing.' >&2
    exit 1
fi

if git -C "$root" rev-parse --show-toplevel >/dev/null 2>&1; then
    (cd "$root" && sh tools/check-public-tree.sh --index)
    printf '%s\n' 'Public-tree index check: passed'
else
    for reserved in .planning .local .gsd; do
        if [ -e "$root/$reserved" ]; then
            printf 'Public export contains reserved private path: %s\n' "$reserved" >&2
            exit 1
        fi
    done
    path_root='/'
    users_prefix="${path_root}Users"
    home_prefix="${path_root}home"
    private_path_pattern="(${users_prefix}/|${home_prefix}/)[^/[:space:]]+"
    if grep -R -n -E "$private_path_pattern" \
        "$root/README.md" "$root/docs" "$root/src" "$root/tests" \
        "$root/tools" "$root/.github"; then
        printf '%s\n' 'Public source contains a private absolute path.' >&2
        exit 1
    fi
    printf '%s\n' 'Public-only export path and source-hygiene checks: passed'
fi
printf 'Total check runtime: %s s\n' "$(elapsed "$elapsed_started")"
