#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Isolated RetroArch 1.14 session for save slots, rewind and run-ahead.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
core=""
media="$root/.local/deck-retail-comparison"
reports="$root/.local/phase-19/session"
container=true
cases=""

usage() {
    printf '%s\n' "Usage: $0 [--core FILE] [--media DIR] [--reports DIR] [--case NAME]... [--container|--no-container]"
}

while (( $# )); do
    case "$1" in
        --core) core=${2:?Missing core file}; shift ;;
        --media) media=${2:?Missing media directory}; shift ;;
        --reports) reports=${2:?Missing reports directory}; shift ;;
        --case) name=${2:?Missing case name}; shift
            [[ "$name" =~ ^[a-z-]+$ ]] || { printf 'Invalid case name: %s\n' "$name" >&2; exit 2; }
            cases="$cases $name" ;;
        --container) container=true ;;
        --no-container) container=false ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
    shift
done

psu1="$media/system/sl31253.rom"
psu2="$media/system/sl31254.rom"
cart="$media/carts/video-whizball.bin"
for file in "$psu1" "$psu2" "$cart"; do
    [[ -f "$file" ]] || { printf 'Missing input: %s\n' "$file" >&2; exit 1; }
done
if [[ -n "$core" ]]; then
    [[ -f "$core" ]] || { printf 'Missing core: %s\n' "$core" >&2; exit 1; }
fi

# The run directory holds private owner captures and logs. Inside the checkout it must
# lie under .local without symbolic links; outside the checkout it must not resolve into it.
confine='
import os, sys
root = os.path.abspath(sys.argv[1])
path = os.path.abspath(sys.argv[2])
real_root, real_path = os.path.realpath(root), os.path.realpath(path)
local = os.path.join(real_root, ".local")
def inside(base, target):
    return os.path.commonpath([base, target]) == base
if inside(root, path):
    parts = os.path.relpath(path, root).split(os.sep)
    if parts[0] != ".local" or len(parts) < 2:
        sys.exit("--reports must lie under .local of the checkout or outside the checkout")
    walk = root
    for part in parts:
        walk = os.path.join(walk, part)
        if os.path.islink(walk):
            sys.exit("--reports passes through a symbolic link")
elif inside(real_root, real_path) and not (inside(local, real_path) and real_path != local):
    sys.exit("--reports resolves into the checkout outside .local")
'
python3 -B -c "$confine" "$root" "$reports" || exit 2

runner="$root/tools/whizball-states.py"
harness="$root/tools/whizball-retroarch.py"
umask 077
mkdir -p "$reports"
run=$(mktemp -d "$reports/run.XXXXXXXX")
printf 'State session evidence: %s\n' "$run"

if [[ -z "$core" ]]; then
    # The session container is linux/amd64, so the core must be built for the
    # same architecture; an arm64 builder would emit an unloadable shared object.
    core_dir="$root/.local/phase-19/core"
    mkdir -p "$core_dir"
    builder="$root/tools/state-builder.Dockerfile"
    builder_image="impartialkid-state-builder:$(git hash-object "$builder")"
    if ! docker image inspect "$builder_image" >/dev/null 2>&1; then
        docker build --platform linux/amd64 -t "$builder_image" - < "$builder" > "$run/builder-image.log" 2>&1 ||
            { tail -35 "$run/builder-image.log" >&2; exit 1; }
    fi
    docker run --platform linux/amd64 --rm --user "$(id -u):$(id -g)" \
        --mount "type=bind,src=$root,dst=/src,readonly" \
        --mount "type=bind,src=$core_dir,dst=/out" \
        "$builder_image" /bin/sh -c \
        'cmake -S /src -B /tmp/build -DBUILD_TESTING=OFF -DIMPARTIALKID_ENABLE_LIBFUTURO=OFF > /tmp/configure.log 2>&1 &&
         cmake --build /tmp/build --target impartialkid_libretro -j2 > /tmp/build.log 2>&1 &&
         cp /tmp/build/impartialkid_libretro.so /out/impartialkid_libretro.so' > "$run/core-build.log" 2>&1 ||
        { tail -35 "$run/core-build.log" >&2; exit 1; }
    core="$core_dir/impartialkid_libretro.so"
fi
core_arch=$(python3 -B -c '
import struct, sys
with open(sys.argv[1], "rb") as handle:
    header = handle.read(20)
if header[:4] != b"\x7fELF" or header[4] != 2 or header[5] != 1:
    print("not-a-64-bit-little-endian-elf")
else:
    print("amd64" if struct.unpack("<H", header[18:20])[0] == 62 else "elf-machine-%d"
          % struct.unpack("<H", header[18:20])[0])
' "$core")
[[ "$core_arch" == amd64 ]] || { printf 'Core is not linux/amd64: %s\n' "$core_arch" >&2; exit 1; }
core_digest=$(python3 -B -c \
    'import hashlib, sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' "$core")
printf 'Core: %s (%s) sha256 %s\n' "$core" "$core_arch" "$core_digest"

if [[ "$container" == false ]]; then
    [[ "$(uname -s)" == Linux && "$(uname -m)" == x86_64 ]] &&
        command -v retroarch >/dev/null ||
        { printf 'The host driver needs a Linux x86-64 host with RetroArch installed.\n' >&2; exit 1; }
    # shellcheck disable=SC2086  # case names are validated above
    timeout --kill-after=5s 600s xvfb-run -e "$run/xvfb.log" -a -s '-screen 0 800x600x24' \
        python3 "$runner" "$run" "$core" "$psu1" "$psu2" "$cart" $cases
else
    # The installed macOS/arm64 frontend cannot load the Linux x86-64 ELF.
    recipe="$root/tools/whizball-retroarch.Dockerfile"
    image="impartialkid-whizball-check:$(git hash-object "$recipe")"
    if ! docker image inspect "$image" >/dev/null 2>&1; then
        docker build --platform linux/amd64 -t "$image" - < "$recipe" > "$run/image.log" 2>&1 ||
            { tail -35 "$run/image.log" >&2; exit 1; }
    fi
    # shellcheck disable=SC2086  # case names are validated above
    docker run --rm --init --platform linux/amd64 --network none --user "$(id -u):$(id -g)" \
        --mount "type=bind,src=$(realpath "$core"),dst=/inputs/core.so,readonly" \
        --mount "type=bind,src=$(realpath "$psu1"),dst=/inputs/sl31253.rom,readonly" \
        --mount "type=bind,src=$(realpath "$psu2"),dst=/inputs/sl31254.rom,readonly" \
        --mount "type=bind,src=$(realpath "$cart"),dst=/inputs/whizball.bin,readonly" \
        --mount "type=bind,src=$runner,dst=/check.py,readonly" \
        --mount "type=bind,src=$harness,dst=/whizball-retroarch.py,readonly" \
        --mount "type=bind,src=$run,dst=/reports" \
        "$image" timeout --kill-after=5s 600s xvfb-run -e /reports/xvfb.log -a -s '-screen 0 800x600x24' \
        python3 /check.py /reports /inputs/core.so \
        /inputs/sl31253.rom /inputs/sl31254.rom /inputs/whizball.bin $cases
fi

printf 'State session: PASS\n'
