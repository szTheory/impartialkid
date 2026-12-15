#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
core="$root/.local/retail-boot/candidates/whizball-court-4c16b45b/impartialkid_libretro.so"
sha256=4c16b45b7aea873e887bf765eb0017d4a2c566e6581025dfcd86786c59e9e0c9
media="$root/.local/deck-retail-comparison"
reference=""
container=false
reports=""

usage() {
    printf '%s\n' "Usage: $0 [--core FILE --sha256 DIGEST] [--media DIR] [--reference FILE] [--container] [--reports DIR]"
}

while (( $# )); do
    case "$1" in
        --core) core=${2:?Missing core file}; shift ;;
        --sha256) sha256=${2:?Missing core digest}; shift ;;
        --media) media=${2:?Missing media directory}; shift ;;
        --reference) reference=${2:?Missing reference core}; shift ;;
        --reports) reports=${2:?Missing reports directory}; shift ;;
        --container) container=true ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
    shift
done

psu1="$media/system/sl31253.rom"
psu2="$media/system/sl31254.rom"
cart="$media/carts/video-whizball.bin"
for file in "$core" "$psu1" "$psu2" "$cart"; do
    [[ -f "$file" ]] || { printf 'Missing input: %s\n' "$file" >&2; exit 1; }
done
[[ "$sha256" =~ ^[a-f0-9]{64}$ ]] || { printf 'Expected a lowercase SHA-256 digest.\n' >&2; exit 2; }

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
if [[ -n "$reports" ]]; then
    python3 -B -c "$confine" "$root" "$reports" || exit 2
fi

runner="$root/tools/whizball-retroarch.py"
umask 077
reports=${reports:-"$root/.local/retail-boot/whizball-checks"}
mkdir -p "$reports"
run=$(mktemp -d "$reports/run.XXXXXXXX")
printf 'Private report: %s\n' "$run"

if [[ "$container" == false && "$(uname -s)" == Linux && "$(uname -m)" == x86_64 ]] &&
   command -v retroarch >/dev/null; then
    reference=${reference:-/usr/lib/x86_64-linux-gnu/libretro/freechaf_libretro.so}
    [[ -f "$reference" ]] || { printf 'Supply the installed FreeChaF core with --reference.\n' >&2; exit 1; }
    timeout --kill-after=5s 75s xvfb-run -e "$run/xvfb.log" -a -s '-screen 0 800x600x24' python3 "$runner" \
        "$run" "$core" "$sha256" "$reference" "$psu1" "$psu2" "$cart"
else
    # The installed macOS/arm64 frontend cannot load the Linux x86-64 ELF.
    recipe="$root/tools/whizball-retroarch.Dockerfile"
    image="impartialkid-whizball-check:$(git hash-object "$recipe")"
    set -- --rm --init --platform linux/amd64 --network none --user "$(id -u):$(id -g)"
    reference_path=/usr/local/lib/freechaf_libretro.so
    if [[ -n "$reference" ]]; then
        [[ -f "$reference" ]] || { printf 'Missing reference core: %s\n' "$reference" >&2; exit 1; }
        reference_path=/inputs/reference.so
        set -- "$@" --mount "type=bind,src=$(realpath "$reference"),dst=$reference_path,readonly"
    fi
    if ! docker image inspect "$image" >/dev/null 2>&1; then
        docker build --platform linux/amd64 -t "$image" - < "$recipe" > "$run/image.log" 2>&1 ||
            { tail -35 "$run/image.log" >&2; exit 1; }
    fi
    docker run "$@" \
        --mount "type=bind,src=$(realpath "$core"),dst=/inputs/candidate.so,readonly" \
        --mount "type=bind,src=$(realpath "$psu1"),dst=/inputs/sl31253.rom,readonly" \
        --mount "type=bind,src=$(realpath "$psu2"),dst=/inputs/sl31254.rom,readonly" \
        --mount "type=bind,src=$(realpath "$cart"),dst=/inputs/whizball.bin,readonly" \
        --mount "type=bind,src=$runner,dst=/check.py,readonly" \
        --mount "type=bind,src=$run,dst=/reports" \
        "$image" timeout --kill-after=5s 75s xvfb-run -e /reports/xvfb.log -a -s '-screen 0 800x600x24' python3 /check.py \
        /reports /inputs/candidate.so "$sha256" "$reference_path" \
        /inputs/sl31253.rom /inputs/sl31254.rom /inputs/whizball.bin
fi
