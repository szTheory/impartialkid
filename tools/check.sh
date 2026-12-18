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

# Assembled from pieces so this script never matches its own pattern.
path_root='/'
users_prefix="${path_root}Users"
home_prefix="${path_root}home"
private_path_pattern="(${users_prefix}/|${home_prefix}/)[^/[:space:]]+"
publishable_paths='.gitattributes .githooks .github .gitignore AGENTS.md CLAUDE.md CMakeLists.txt LICENSE README.md catalog cmake diagnostics docs impartialkid_libretro.info include src tests third_party tools'

# Succeeds only when every listed path was read and nothing matched.
scan_private_paths()
{
    scan_root=$1
    shift
    status=0
    (cd "$scan_root" && grep -R -I -n -E "$private_path_pattern" "$@") || status=$?
    [ "$status" -eq 1 ]
}

# Prove the scan rejects what it should before trusting it on the source.
scan_test_dir="$check_dir/scan-self-test"
mkdir -p "$scan_test_dir/clean" "$scan_test_dir/plant-users" "$scan_test_dir/plant-home"
printf '%s\n' 'no private path here' >"$scan_test_dir/clean/file"
printf '%s\n' "${users_prefix}/planted/file" >"$scan_test_dir/plant-users/file"
printf '%s\n' "${home_prefix}/planted/file" >"$scan_test_dir/plant-home/file"
if ! scan_private_paths "$scan_test_dir/clean" . >/dev/null 2>&1 ||
    scan_private_paths "$scan_test_dir/plant-users" . >/dev/null 2>&1 ||
    scan_private_paths "$scan_test_dir/plant-home" . >/dev/null 2>&1 ||
    scan_private_paths "$scan_test_dir/clean" missing >/dev/null 2>&1; then
    printf '%s\n' 'Private-path scan self-test failed.' >&2
    exit 1
fi

in_checkout=false
toplevel=$(git -C "$root" rev-parse --show-toplevel 2>/dev/null || true)
# An export nested inside another checkout is not itself a checkout.
if [ -n "$toplevel" ] &&
    [ "$(CDPATH= cd -- "$toplevel" && pwd -P)" = "$(CDPATH= cd -- "$root" && pwd -P)" ]; then
    in_checkout=true
    tracked_paths=$(git -C "$root" ls-files)
    while IFS= read -r tracked_path; do
        # A checkout with no tracked files yields one empty line.
        [ -n "$tracked_path" ] || continue
        entry=${tracked_path%%/*}
        case " $publishable_paths " in
            *" $entry "*) ;;
            *)
                printf 'Tracked top-level entry is not in the private-path scan list: %s\n' "$entry" >&2
                exit 1
                ;;
        esac
    done <<EOF
$tracked_paths
EOF
fi

# The list is split into one argument per path on purpose.
# shellcheck disable=SC2086
if ! scan_private_paths "$root" $publishable_paths; then
    printf '%s\n' 'Public source contains a private absolute path.' >&2
    exit 1
fi
printf '%s\n' 'Private-path scan: passed'

if [ "$in_checkout" = true ]; then
    (cd "$root" && sh tools/check-public-tree.sh --index)
    printf '%s\n' 'Public-tree index check: passed'
else
    for reserved in .planning .local .gsd; do
        if [ -e "$root/$reserved" ]; then
            printf 'Public export contains reserved private path: %s\n' "$reserved" >&2
            exit 1
        fi
    done
    printf '%s\n' 'Public-only export path and source-hygiene checks: passed'
fi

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
machine_state
state_fuzz
state_negative_control
latency_contract
latency_negative_control
channel_f_catalog
channel_f_catalog_drift
catalog_negative_control
catalog_load_path
replay_batch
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
ctest --test-dir "$build_dir" --output-on-failure --no-tests=error --timeout 180 --parallel 4 \
    -R '^channel_f_f8$|^channel_f_devices$|^f8_reset_cart$|^diagnostic_devices$|^diagnostic_replay$|^machine_rule_negative_control$|^libretro_abi$|^channel_f_no_content$|^production_media_refusal$|^staged_diagnostic$|^setup_steam_deck$|^promote_rehearsal$|^native_boot_trace$|^retail_boot_checks$|^machine_state$|^state_fuzz$|^state_negative_control$|^latency_contract$|^latency_negative_control$|^channel_f_catalog$|^channel_f_catalog_drift$|^catalog_negative_control$|^catalog_load_path$|^replay_batch$|^libfuturo_source$|^libfuturo_relocated$|^libfuturo_content_contract$'
printf 'CTest: %s s\n' "$(elapsed "$started")"
if [ -f "$build_dir/tests/staged-diagnostic-evidence.txt" ]; then
    printf '%s\n' 'Staged diagnostic evidence:'
    sed 's/^/  /' "$build_dir/tests/staged-diagnostic-evidence.txt"
else
    printf '%s\n' 'Staged diagnostic evidence file is missing.' >&2
    exit 1
fi

printf 'Total check runtime: %s s\n' "$(elapsed "$elapsed_started")"
