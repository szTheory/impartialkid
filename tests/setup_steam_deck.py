#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Setup tool tests on generated home trees and generated candidate archives."""

import ast
import contextlib
import hashlib
import importlib.util
import io
import json
import os
import pathlib
import stat
import subprocess
import sys
import tarfile
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zlib
from unittest import mock

sys.dont_write_bytecode = True

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOL_PATH = ROOT / "tools" / "setup-steam-deck.py"
TEMPLATE_PATH = ROOT / "docs" / "es-de-channelf.xml"

spec = importlib.util.spec_from_file_location("ik_setup", TOOL_PATH)
tool = importlib.util.module_from_spec(spec)
sys.modules["ik_setup"] = tool
spec.loader.exec_module(tool)

ARCHIVE_ROOT = "impartialkid-linux-x86_64"
ARCHIVE_NAME = "impartialkid-linux-x86_64-" + "a" * 12 + "-run7-attempt1.tar.gz"
CORE_BYTES = b"\x7fELF generated stand-in core\n" * 64
FLATPAK = ".var/app/org.libretro.RetroArch/config/retroarch"
CORES = FLATPAK + "/cores"
SYSTEM = FLATPAK + "/system"
CONFIG = FLATPAK + "/retroarch.cfg"
EXPORT = ".local/share/flatpak/exports/bin/org.libretro.RetroArch"
CORE = CORES + "/impartialkid_libretro.so"
SYSTEMS_XML = "ES-DE/custom_systems/es_systems.xml"
STATE = ".local/state/impartialkid-setup"
FIRMWARE = {
    name: bytes((index * 7 + seed) & 0xFF for index in range(1024))
    for name, seed in (("sl31253.rom", 3), ("sl31254.rom", 4))
}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def put(home, relative, data, mode=0o644):
    path = home / relative
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    path.chmod(mode)
    return path


STUB = """#!{python}
import hashlib, json, os, sys
core = sys.argv[sys.argv.index("-L") + 1]
with open(core, "rb") as stream:
    digest = hashlib.sha256(stream.read()).hexdigest()
with open(os.environ["IK_STUB_RECORD"], "w", encoding="utf-8") as record:
    json.dump({{"argv": sys.argv[1:], "core_sha256": digest}}, record)
"""


def make_home(tmp):
    """A clean install: Flatpak RetroArch and ES-DE with no Channel F route."""
    home = pathlib.Path(os.path.realpath(tmp)) / "home"
    put(home, CONFIG, (
        f'libretro_directory = "~/{CORES}"\n'
        f'system_directory = "~/{SYSTEM}"\n'
        'video_driver = "gl"\n').encode())
    put(home, CORES + "/other_libretro.so", b"another core")
    for name, data in FIRMWARE.items():
        put(home, SYSTEM + "/" + name, data)
    put(home, EXPORT, STUB.format(python=sys.executable).encode(), 0o755)
    put(home, "ES-DE/settings/es_settings.xml", b'<?xml version="1.0"?>\n')
    put(home, "ES-DE/gamelists/channelf/gamelist.xml", b"<gameList />\n")
    put(home, FLATPAK + "/saves/other.srm", b"save")
    put(home, FLATPAK + "/states/other.state", b"state")
    (home / ".local" / "state").mkdir(parents=True, exist_ok=True)
    return home


def make_candidate(tmp, *, core=CORE_BYTES, manifest_core=None, manifest_edit=None,
                   manifest_bytes=None, replace_members=None, extra_members=(),
                   member_types=None, archive_name=ARCHIVE_NAME, truncate=None):
    """A valid eight-member candidate unless a keyword asks for damage."""
    members = {
        "LICENSE": b"license\n",
        "THIRD-PARTY-NOTICES/libretro.h": b"/* notice */\n",
        "docs/channel-f-ntsc.md": b"notes\n",
        "docs/es-de-channelf.xml": TEMPLATE_PATH.read_bytes(),
        "docs/steam-deck.md": b"guide\n",
        "lib/impartialkid_libretro.so": core,
        "tools/setup-steam-deck.py": TOOL_PATH.read_bytes(),
    }
    manifest = {
        "schema": "impartialkid-linux-candidate-v1",
        "source_commit": "a" * 40,
        "workflow": "public-history",
        "run_id": "7",
        "run_attempt": "1",
        "archive_name": ARCHIVE_NAME,
        "artifact_name": ARCHIVE_NAME.removesuffix(".tar.gz"),
        "runner": {"image": "ubuntu-22.04", "machine": "x86_64",
                   "distribution": "Ubuntu 22.04.5 LTS", "architecture": "X64"},
        "core": {"path": "lib/impartialkid_libretro.so",
                 "sha256": sha256(core if manifest_core is None else manifest_core)},
    }
    if manifest_edit:
        manifest_edit(manifest)
    members["manifest.json"] = (json.dumps(manifest).encode()
                                if manifest_bytes is None else manifest_bytes)
    for name, data in (replace_members or {}).items():
        if data is None:
            del members[name]
        else:
            members[name] = data

    directory = pathlib.Path(tmp) / "download"
    directory.mkdir(exist_ok=True)
    path = directory / archive_name
    with tarfile.open(path, "w:gz") as bundle:
        entries = [(f"{ARCHIVE_ROOT}/{name}", data) for name, data in members.items()]
        for name, data in entries + list(extra_members):
            info = tarfile.TarInfo(name)
            kind = (member_types or {}).get(name.removeprefix(ARCHIVE_ROOT + "/"))
            if kind is None:
                info.size = len(data)
                bundle.addfile(info, io.BytesIO(data))
            else:
                info.type = kind
                info.linkname = "LICENSE"
                bundle.addfile(info)
    if truncate is not None:
        path.write_bytes(path.read_bytes()[:truncate])
    return path, sha256(path.read_bytes())


def run_tool(home, argv, *, path_dirs=(), environ=None, euid=1000):
    """Run main() against a generated home with every host lookup redirected."""
    with tempfile.TemporaryDirectory() as scratch:
        empty = pathlib.Path(scratch) / "empty"
        empty.mkdir()
        output = io.StringIO()
        patched = {
            "HOME": str(home),
            "PATH": os.pathsep.join(str(entry) for entry in path_dirs) or str(empty),
            **(environ or {}),
        }
        with mock.patch.dict(os.environ, patched), \
                mock.patch.object(tool, "SYSTEM_FLATPAK_EXPORTS", empty, create=True), \
                mock.patch.object(tool, "FIRMWARE_CRC32", tuple(
                    zlib.crc32(data) for data in FIRMWARE.values()), create=True), \
                mock.patch.object(os, "geteuid", return_value=euid), \
                contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            if "ESDE_APPDATA_DIR" not in (environ or {}):
                os.environ.pop("ESDE_APPDATA_DIR", None)
            code = tool.main([str(argument) for argument in argv])
    return code, output.getvalue()


def snapshot(home):
    """Every path under home except setup's own state directory."""
    result = {}
    for directory, names, files in os.walk(home):
        for name in names + files:
            path = pathlib.Path(directory) / name
            relative = path.relative_to(home).as_posix()
            if relative == STATE or relative.startswith(STATE + "/"):
                continue
            info = path.lstat()
            if stat.S_ISLNK(info.st_mode):
                content = os.readlink(path)
            elif stat.S_ISREG(info.st_mode):
                content = sha256(path.read_bytes())
            else:
                content = ""
            result[relative] = (stat.S_IFMT(info.st_mode), stat.S_IMODE(info.st_mode), content)
    return result


class Sandbox(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="ik-setup-test-")
        self.addCleanup(temporary.cleanup)
        self.tmp = pathlib.Path(os.path.realpath(temporary.name))
        self.home = make_home(self.tmp)


class InstallTests(Sandbox):
    def install(self):
        archive, digest = make_candidate(self.tmp)
        code, output = run_tool(self.home, [archive, "--sha256", digest])
        self.assertEqual(code, 0, output)
        return output

    def test_clean_install_writes_core_and_one_entry(self):
        output = self.install()
        core = self.home / CORE
        self.assertEqual(sha256(core.read_bytes()), sha256(CORE_BYTES))
        self.assertEqual(stat.S_IMODE(core.stat().st_mode), 0o644)
        systems = ET.parse(self.home / SYSTEMS_XML).getroot().findall("system")
        self.assertEqual([system.findtext("name") for system in systems], ["channelf"])
        for expected in (str(core), sha256(CORE_BYTES), str(self.home / SYSTEMS_XML),
                         str(self.home / "ES-DE"), "Restart ES-DE to load the entry."):
            self.assertIn(expected, output)
        self.assertFalse((self.home / STATE / "journal.json").exists())
        self.assertEqual(list(self.home.rglob("*.tmp")), [])

    def test_installed_command_passes_spaced_cartridge_as_one_argument(self):
        self.install()
        command = ET.parse(self.home / SYSTEMS_XML).getroot().findtext("system/command")
        cart = self.tmp / "roms" / "supported cart with spaces.bin"
        record = self.tmp / "record.json"
        expanded = (command
                    .replace("%EMULATOR_RETROARCH%", str(self.home / EXPORT))
                    .replace("%CORE_RETROARCH%", str(self.home / CORES))
                    .replace("%ROMRAW%", str(cart)))
        subprocess.run(["/bin/sh", "-c", expanded], check=True,
                       env={**os.environ, "IK_STUB_RECORD": str(record)})
        recorded = json.loads(record.read_text(encoding="utf-8"))
        self.assertEqual(recorded["argv"], ["-L", str(self.home / CORE), str(cart)])
        self.assertEqual(recorded["core_sha256"], sha256(CORE_BYTES))

    def test_wrong_digest_changes_nothing(self):
        archive, _ = make_candidate(self.tmp)
        before = snapshot(self.home)
        code, output = run_tool(self.home, [archive, "--sha256", "0" * 64])
        self.assertEqual(code, 1, output)
        self.assertEqual(snapshot(self.home), before)
        self.assertFalse((self.home / STATE).exists())

    def test_tool_imports_only_the_standard_library(self):
        tree = ast.parse(TOOL_PATH.read_bytes(), feature_version=(3, 10))
        imported = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imported.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom):
                self.assertEqual(node.level, 0)
                imported.add(node.module.split(".")[0])
        self.assertLessEqual(imported, set(sys.stdlib_module_names))


if __name__ == "__main__":
    unittest.main()
