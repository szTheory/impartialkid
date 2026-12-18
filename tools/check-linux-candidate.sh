#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

usage() {
    cat >&2 <<'USAGE'
Usage:
  tools/check-linux-candidate.sh ARCHIVE EXPECTED_SHA256 ABI_HARNESS FIXTURE
  tools/check-linux-candidate.sh --check-es-de-template XML
  tools/check-linux-candidate.sh --check-linux-elf LIBRETRO_CORE
USAGE
}

fail() {
    printf 'Linux candidate check failed: %s\n' "$1" >&2
    exit 1
}

temp_root=""

check_es_de_template() {
    local template=$1
    [ -f "$template" ] || fail "ES-DE template does not exist: $template"
    [ ! -L "$template" ] || fail "ES-DE template must not be a symbolic link."
    python3 - "$template" <<'PY'
import json
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

template = pathlib.Path(sys.argv[1])
try:
    root = ET.parse(template).getroot()
except (ET.ParseError, OSError) as error:
    raise SystemExit(f"invalid ES-DE XML: {error}")

if root.tag != "systemList":
    raise SystemExit("ES-DE template root must be systemList")
if root.find("loadExclusive") is not None:
    raise SystemExit("ES-DE template must preserve the bundled system list")

systems = root.findall("system")
if len(systems) != 1:
    raise SystemExit("ES-DE template must contain exactly one system entry")
system = systems[0]
expected_text = {
    "name": "channelf",
    "fullname": "Fairchild Channel F",
    "path": "%ROMPATH%/channelf",
    "platform": "channelf",
    "theme": "channelf",
}
for tag, expected in expected_text.items():
    node = system.find(tag)
    if node is None or (node.text or "").strip() != expected:
        raise SystemExit(f"ES-DE {tag} must be {expected!r}")

extensions_node = system.find("extension")
extensions = (extensions_node.text or "").split() if extensions_node is not None else []
supported_extensions = {".bin", ".BIN", ".rom", ".ROM", ".chf", ".CHF"}
if set(extensions) != supported_extensions or len(extensions) != len(supported_extensions):
    raise SystemExit("ES-DE extensions must list only .bin, .rom and .chf in both cases")

commands = system.findall("command")
if len(commands) != 1:
    raise SystemExit("ES-DE template must define one RetroArch launch command")
command = (commands[0].text or "").strip()
required_parts = (
    '"%EMULATOR_RETROARCH%"',
    "-L",
    '"%CORE_RETROARCH%/impartialkid_libretro.so"',
    '"%ROMRAW%"',
)
if any(part not in command for part in required_parts):
    raise SystemExit("ES-DE command must quote the RetroArch, core and raw cart paths")
if command.count("%ROMRAW%") != 1 or command.count("%CORE_RETROARCH%") != 1:
    raise SystemExit("ES-DE command must expand exactly one selected cart and core")
if command.count("%EMULATOR_RETROARCH%") != 1:
    raise SystemExit("ES-DE command must use one RetroArch executable")
if ".zip" in " ".join(extensions).lower() or ".7z" in " ".join(extensions).lower():
    raise SystemExit("ES-DE template must not advertise archive content")

with tempfile.TemporaryDirectory(prefix="impartialkid-esde-template-") as temp_name:
    temp = pathlib.Path(temp_name)
    stub = temp / "retroarch stub"
    records = temp / "argv.json"
    stub.write_text(
        "#!/usr/bin/env python3\n"
        "import json, os, pathlib, sys\n"
        "pathlib.Path(os.environ['IK_STUB_ARGV']).write_text("
        "json.dumps(sys.argv[1:]), encoding='utf-8')\n",
        encoding="utf-8",
    )
    stub.chmod(0o700)
    core = temp / "RetroArch Cores" / "impartialkid_libretro.so"
    cart = temp / "owned games" / "supported cart with spaces.bin"
    expanded = command.replace("%EMULATOR_RETROARCH%", str(stub))
    expanded = expanded.replace("%CORE_RETROARCH%", str(core.parent))
    expanded = expanded.replace("%ROMRAW%", str(cart))
    argv = shlex.split(expanded, posix=True)
    expected_argv = [str(stub), "-L", str(core), str(cart)]
    if argv != expected_argv:
        raise SystemExit(f"ES-DE launch tokenization mismatch: {argv!r}")
    environment = dict(os.environ)
    environment["IK_STUB_ARGV"] = str(records)
    subprocess.run(argv, check=True, env=environment)
    recorded = json.loads(records.read_text(encoding="utf-8"))
    if recorded != expected_argv[1:]:
        raise SystemExit(f"ES-DE stub received split or altered arguments: {recorded!r}")

print("ES-DE Channel F template and quoted filename-with-spaces argument check passed.")
PY
}

check_linux_elf() {
    local core=$1
    [ -f "$core" ] || fail "core does not exist: $core"
    [ ! -L "$core" ] || fail "core must not be a symbolic link."
    command -v readelf >/dev/null 2>&1 || fail "readelf is required for ELF qualification."
    python3 - "$core" <<'PY'
import pathlib
import re
import subprocess
import sys

core = pathlib.Path(sys.argv[1])
header = subprocess.run(
    ["readelf", "--file-header", str(core)],
    check=True,
    capture_output=True,
    text=True,
).stdout
for expected in ("Class:                             ELF64", "Type:                              DYN", "Machine:                           Advanced Micro Devices X86-64"):
    if expected not in header:
        raise SystemExit(f"core ELF header is not Linux x86-64 shared-object ABI: {expected}")

symbols_output = subprocess.run(
    ["readelf", "--dyn-syms", "--wide", str(core)],
    check=True,
    capture_output=True,
    text=True,
).stdout
defined_symbols = set()
for line in symbols_output.splitlines():
    fields = line.split()
    if len(fields) >= 8 and fields[6] != "UND":
        defined_symbols.add(fields[-1].split("@", 1)[0])
required_symbols = {
    "retro_api_version",
    "retro_init",
    "retro_deinit",
    "retro_get_system_info",
    "retro_load_game",
    "retro_run",
}
missing = sorted(required_symbols - defined_symbols)
if missing:
    raise SystemExit(f"core is missing required libretro exports: {', '.join(missing)}")

dynamic_output = subprocess.run(
    ["readelf", "--dynamic", "--wide", str(core)],
    check=True,
    capture_output=True,
    text=True,
).stdout
needed = re.findall(r"\(NEEDED\).*Shared library: \[([^\]]+)\]", dynamic_output)
allowed_needed = {
    "libc.so.6",
    "libm.so.6",
    "libgcc_s.so.1",
    "libpthread.so.0",
    "libdl.so.2",
    "librt.so.1",
}
unexpected = sorted(set(needed) - allowed_needed)
if unexpected:
    raise SystemExit(f"core has unexpected runtime dependencies: {', '.join(unexpected)}")
if not needed:
    raise SystemExit("core ELF has no dynamic runtime dependency record")

versions_output = subprocess.run(
    ["readelf", "--version-info", "--wide", str(core)],
    check=True,
    capture_output=True,
    text=True,
).stdout
versions = sorted(
    {(int(major), int(minor)) for major, minor in re.findall(r"\bGLIBC_(\d+)\.(\d+)\b", versions_output)}
)
if not versions:
    raise SystemExit("core ELF has no inspectable versioned glibc requirements")
baseline = (2, 35)
too_new = [version for version in versions if version > baseline]
if too_new:
    rendered = ", ".join(f"GLIBC_{major}.{minor}" for major, minor in too_new)
    raise SystemExit(f"core requires symbols newer than the Ubuntu 22.04 glibc 2.35 baseline: {rendered}")

rendered_versions = ", ".join(f"GLIBC_{major}.{minor}" for major, minor in versions)
print(f"ELF64 x86-64 libretro core; NEEDED={','.join(sorted(set(needed)))}")
print(f"Versioned glibc requirements do not exceed 2.35: {rendered_versions}")
PY
}

check_archive() {
    local archive=$1
    local expected_sha256=$2
    local harness=$3
    local fixture=$4
    [ -f "$archive" ] || fail "candidate archive does not exist: $archive"
    [ ! -L "$archive" ] || fail "candidate archive must not be a symbolic link."
    [[ "$expected_sha256" =~ ^[0-9a-fA-F]{64}$ ]] || fail "expected SHA-256 must be 64 hexadecimal characters."
    [ -x "$harness" ] || fail "ABI harness is not executable: $harness"
    [ -f "$fixture" ] || fail "generated diagnostic fixture does not exist: $fixture"
    [ ! -L "$fixture" ] || fail "generated diagnostic fixture must not be a symbolic link."

    temp_root="$(mktemp -d "${TMPDIR:-/tmp}/impartialkid-candidate.XXXXXX")"
    trap 'rm -rf "$temp_root"' EXIT HUP INT TERM
    python3 - "$archive" "$expected_sha256" "$temp_root" <<'PY'
import hashlib
import json
import pathlib
import re
import tarfile
import sys

archive = pathlib.Path(sys.argv[1])
expected_digest = sys.argv[2].lower()
destination = pathlib.Path(sys.argv[3])
if archive.stat().st_size > 64 * 1024 * 1024:
    raise SystemExit("archive exceeds the 64 MiB candidate bound")

digest = hashlib.sha256()
with archive.open("rb") as stream:
    for chunk in iter(lambda: stream.read(1024 * 1024), b""):
        digest.update(chunk)
actual_digest = digest.hexdigest()
if actual_digest != expected_digest:
    raise SystemExit(f"archive SHA-256 mismatch: expected {expected_digest}, got {actual_digest}")

root_name = "impartialkid-linux-x86_64"
expected = {
    f"{root_name}/LICENSE",
    f"{root_name}/THIRD-PARTY-NOTICES/libretro.h",
    f"{root_name}/docs/channel-f-ntsc.md",
    f"{root_name}/docs/es-de-channelf.xml",
    f"{root_name}/docs/steam-deck.md",
    f"{root_name}/lib/impartialkid_libretro.info",
    f"{root_name}/lib/impartialkid_libretro.so",
    f"{root_name}/manifest.json",
    f"{root_name}/tools/setup-steam-deck.py",
}
size_limits = {
    f"{root_name}/LICENSE": 1024 * 1024,
    f"{root_name}/THIRD-PARTY-NOTICES/libretro.h": 2 * 1024 * 1024,
    f"{root_name}/docs/channel-f-ntsc.md": 2 * 1024 * 1024,
    f"{root_name}/docs/es-de-channelf.xml": 128 * 1024,
    f"{root_name}/docs/steam-deck.md": 2 * 1024 * 1024,
    f"{root_name}/lib/impartialkid_libretro.info": 4 * 1024,
    f"{root_name}/lib/impartialkid_libretro.so": 16 * 1024 * 1024,
    f"{root_name}/manifest.json": 64 * 1024,
    f"{root_name}/tools/setup-steam-deck.py": 256 * 1024,
}

with tarfile.open(archive, mode="r:gz") as bundle:
    members = []
    seen = set()
    total_size = 0
    for member in bundle:
        if len(members) >= len(expected):
            raise SystemExit(f"archive contains more than the allowed {len(expected)} members")
        name = member.name
        if not name or name.startswith("/") or "\\" in name or "//" in name:
            raise SystemExit(f"unsafe archive member path: {name!r}")
        components = name.split("/")
        if any(part in ("", ".", "..") for part in components):
            raise SystemExit(f"unsafe archive path component: {name!r}")
        if re.match(r"^[A-Za-z]:", name):
            raise SystemExit(f"drive-qualified archive path is forbidden: {name!r}")
        if name in seen:
            raise SystemExit(f"duplicate archive member: {name}")
        seen.add(name)
        if name not in expected:
            raise SystemExit(f"unexpected archive member: {name}")
        if member.type not in (tarfile.REGTYPE, tarfile.AREGTYPE):
            raise SystemExit(f"archive member is not a regular file: {name}")
        if member.pax_headers:
            raise SystemExit(f"extended tar metadata is forbidden: {name}")
        if member.mode & 0o7000:
            raise SystemExit(f"setuid/setgid/sticky mode is forbidden: {name}")
        if member.size < 0 or member.size > size_limits[name]:
            raise SystemExit(f"archive member exceeds its size bound: {name}")
        total_size += member.size
        if total_size > 32 * 1024 * 1024:
            raise SystemExit("archive expanded contents exceed the 32 MiB bound")
        members.append(member)
    if len(members) != len(expected):
        raise SystemExit(f"archive has {len(members)} members; expected exactly {len(expected)}")
    if seen != expected:
        missing = sorted(expected - seen)
        raise SystemExit(f"archive is missing required members: {', '.join(missing)}")

    for member in members:
        target = destination.joinpath(*member.name.split("/"))
        target.parent.mkdir(parents=True, exist_ok=True)
        source = bundle.extractfile(member)
        if source is None:
            raise SystemExit(f"could not read regular archive member: {member.name}")
        with source, target.open("xb") as output:
            while True:
                chunk = source.read(1024 * 1024)
                if not chunk:
                    break
                output.write(chunk)
        target.chmod(0o600)

root = destination / root_name
manifest_path = root / "manifest.json"
try:
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
except (OSError, UnicodeError, json.JSONDecodeError) as error:
    raise SystemExit(f"candidate manifest is unreadable: {error}")
if manifest.get("schema") != "impartialkid-linux-candidate-v1":
    raise SystemExit("candidate manifest schema is unexpected")
if not re.fullmatch(r"[0-9a-fA-F]{40}|[0-9a-fA-F]{64}", str(manifest.get("source_commit", ""))):
    raise SystemExit("candidate manifest source commit is invalid")
for key in ("workflow", "run_id", "run_attempt", "archive_name"):
    if not str(manifest.get(key, "")).strip():
        raise SystemExit(f"candidate manifest is missing {key}")
if not str(manifest["run_id"]).isdigit() or not str(manifest["run_attempt"]).isdigit():
    raise SystemExit("candidate manifest run identity must be numeric")
if manifest["archive_name"] != archive.name:
    raise SystemExit("candidate manifest archive name does not match the downloaded file")
expected_archive_name = (
    f"impartialkid-linux-x86_64-{manifest['source_commit'][:12]}-"
    f"run{manifest['run_id']}-attempt{manifest['run_attempt']}.tar.gz"
)
if manifest["archive_name"] != expected_archive_name:
    raise SystemExit("candidate archive name is not tied to its source commit and run attempt")
if manifest.get("artifact_name") != archive.name.removesuffix(".tar.gz"):
    raise SystemExit("candidate manifest artifact name does not match the archive identity")
runner = manifest.get("runner", {})
if runner.get("image") != "ubuntu-22.04" or runner.get("machine") != "x86_64":
    raise SystemExit("candidate manifest does not identify the documented Ubuntu 22.04 x86_64 runner")
if not str(runner.get("distribution", "")).startswith("Ubuntu 22.04"):
    raise SystemExit("candidate manifest runner distribution is not Ubuntu 22.04")
if str(runner.get("architecture", "")).lower() not in ("x64", "x86_64"):
    raise SystemExit("candidate manifest runner architecture is not x86_64")
toolchain = manifest.get("toolchain", {})
for key in ("cmake", "compiler_path", "compiler", "glibc", "steam_os_compatibility"):
    if not str(toolchain.get(key, "")).strip():
        raise SystemExit(f"candidate manifest is missing toolchain.{key}")
if "Not claimed" not in toolchain["steam_os_compatibility"]:
    raise SystemExit("candidate manifest must reserve installed SteamOS compatibility for owner qualification")

core_record = manifest.get("core", {})
core_rel = f"{root_name}/lib/impartialkid_libretro.so"
if core_record.get("path") != "lib/impartialkid_libretro.so":
    raise SystemExit("candidate manifest core path is unexpected")
if not re.fullmatch(r"[0-9a-fA-F]{64}", str(core_record.get("sha256", ""))):
    raise SystemExit("candidate manifest core SHA-256 is invalid")
core_path = destination / core_rel
core_hash = hashlib.sha256(core_path.read_bytes()).hexdigest()
if core_hash != core_record["sha256"].lower():
    raise SystemExit("candidate manifest core SHA-256 does not match the extracted core")
print(f"Archive SHA-256 verified: {actual_digest}")
print(f"Core SHA-256 verified: {core_hash}")
PY

    local core="$temp_root/impartialkid-linux-x86_64/lib/impartialkid_libretro.so"
    check_linux_elf "$core"
    "$harness" "$core" "$fixture"
    local refusal_dir="$temp_root/production-media-refusal"
    mkdir "$refusal_dir"
    "$harness" --production-media-refusal "$core" "$refusal_dir"
    local root
    root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
    python3 "$root/tests/trace_channel_f_boot.py" "$core"
    printf '%s\n' 'Downloaded Linux candidate archive, production core, ABI and media-refusal checks passed.'
}

case "$#" in
    2)
        case "$1" in
            --check-es-de-template) check_es_de_template "$2" ;;
            --check-linux-elf) check_linux_elf "$2" ;;
            *) usage; exit 2 ;;
        esac
        ;;
    4)
        check_archive "$1" "$2" "$3" "$4"
        ;;
    *)
        usage
        exit 2
        ;;
esac
