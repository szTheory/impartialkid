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
import re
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


def run_tool(home, argv, *, path_dirs=(), environ=None, euid=1000, system_exports=None,
             production_identities=False):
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
                mock.patch.object(tool, "SYSTEM_FLATPAK_EXPORTS",
                                  pathlib.Path(system_exports or empty), create=True), \
                (contextlib.nullcontext() if production_identities else
                 mock.patch.object(tool, "FIRMWARE_CRC32", tuple(
                     zlib.crc32(data) for data in FIRMWARE.values()), create=True)), \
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


class RefusalSandbox(Sandbox):
    def assert_refused(self, expected, argv, home=None, **options):
        home = home or self.home
        before = snapshot(home)
        code, output = run_tool(home, argv, **options)
        self.assertEqual(code, 1, output)
        self.assertIn(expected, output)
        self.assertIn("Nothing was changed.", output)
        self.assertEqual(snapshot(home), before)
        self.assertFalse((home / STATE).exists())


def edited(*path, value):
    """A manifest edit that sets, or with None removes, one field."""
    def edit(manifest):
        for key in path[:-1]:
            manifest = manifest[key]
        if value is None:
            del manifest[path[-1]]
        else:
            manifest[path[-1]] = value
    return edit


class CandidateRefusalTests(RefusalSandbox):
    def test_damaged_candidates(self):
        member = ARCHIVE_ROOT + "/"
        cases = [
            ("altered core", "core SHA-256 does not match",
             {"core": b"altered", "manifest_core": CORE_BYTES}),
            ("schema", "schema is unexpected", {"manifest_edit": edited("schema", value="v2")}),
            ("commit", "source commit is invalid",
             {"manifest_edit": edited("source_commit", value="abc")}),
            ("workflow", "is missing workflow", {"manifest_edit": edited("workflow", value="")}),
            ("run id absent", "is missing run_id",
             {"manifest_edit": edited("run_id", value=None)}),
            ("run id", "not numeric", {"manifest_edit": edited("run_id", value="seven")}),
            ("run attempt", "not numeric",
             {"manifest_edit": edited("run_attempt", value="one")}),
            ("archive name", "original file name",
             {"manifest_edit": edited("archive_name", value="other.tar.gz")}),
            ("untied name", "not tied to its source commit",
             {"manifest_edit": edited("run_id", value="8")}),
            ("artifact name", "artifact name does not match",
             {"manifest_edit": edited("artifact_name", value="other")}),
            ("runner type", "runner record is not a JSON object",
             {"manifest_edit": edited("runner", value=[])}),
            ("image", "not Ubuntu 22.04",
             {"manifest_edit": edited("runner", "image", value="ubuntu-24.04")}),
            ("machine", "not Ubuntu 22.04",
             {"manifest_edit": edited("runner", "machine", value="arm64")}),
            ("distribution", "not Ubuntu 22.04",
             {"manifest_edit": edited("runner", "distribution", value="Debian 12")}),
            ("architecture", "not Ubuntu 22.04",
             {"manifest_edit": edited("runner", "architecture", value="ARM64")}),
            ("core type", "core record is not a JSON object",
             {"manifest_edit": edited("core", value="core")}),
            ("core path", "core path is unexpected",
             {"manifest_edit": edited("core", "path", value="core.so")}),
            ("core digest", "core SHA-256 does not match",
             {"manifest_edit": edited("core", "sha256", value="0" * 64)}),
            ("manifest array", "is not a JSON object", {"manifest_bytes": b"[]"}),
            ("manifest text", "cannot be decoded", {"manifest_bytes": b"{"}),
            ("manifest encoding", "cannot be decoded", {"manifest_bytes": b"\xff"}),
            ("manifest nesting", "cannot be decoded", {"manifest_bytes": b"[" * 60000}),
            ("extra member", "more than 8 members",
             {"extra_members": [(member + "extra", b"")]}),
            ("unexpected member", "unexpected archive member",
             {"replace_members": {"LICENSE": None, "other": b""}}),
            ("duplicate member", "duplicate archive member",
             {"replace_members": {"LICENSE": None},
              "extra_members": [(member + "manifest.json", b"{}")]}),
            ("traversal", "unsafe archive member path",
             {"replace_members": {"LICENSE": None},
              "extra_members": [(member + "../escape", b"")]}),
            ("missing member", "missing members", {"replace_members": {"LICENSE": None}}),
            ("link member", "not a regular file",
             {"member_types": {"LICENSE": tarfile.SYMTYPE}}),
            ("oversized member", "size bound",
             {"replace_members": {"docs/es-de-channelf.xml": b" " * (128 * 1024 + 1)}}),
            ("truncated", "cannot be decoded", {"truncate": 100}),
            ("renamed", "original file name",
             {"archive_name": ARCHIVE_NAME.replace(".tar.gz", " (1).tar.gz")}),
        ]
        for label, expected, damage in cases:
            with self.subTest(label):
                archive, digest = make_candidate(self.tmp, **damage)
                self.assert_refused(expected, [archive, "--sha256", digest])

    def test_wrong_digest_is_reported(self):
        archive, _ = make_candidate(self.tmp)
        self.assert_refused("SHA-256 mismatch", [archive, "--sha256", "0" * 64])

    def test_root_is_refused(self):
        archive, digest = make_candidate(self.tmp)
        self.assert_refused("as root", [archive, "--sha256", digest], euid=0)

    def test_usage_errors_exit_2(self):
        for argv in ([], ["archive.tar.gz"], ["archive.tar.gz", "--sha256", "abc"]):
            with self.subTest(argv=argv):
                self.assertEqual(run_tool(self.home, argv)[0], 2)


def rules(emulator=None, cores=None):
    text = "<ruleList>"
    if emulator is not None:
        kind, entry = emulator
        text += (f'<emulator name="RETROARCH"><rule type="{kind}">'
                 f"<entry>{entry}</entry></rule></emulator>")
    if cores is not None:
        text += (f'<core name="RETROARCH"><rule type="corepath">'
                 f"<entry>{cores}</entry></rule></core>")
    return (text + "</ruleList>").encode()


class DiscoveryRefusalTests(RefusalSandbox):
    def setUp(self):
        super().setUp()
        self.archive, self.digest = make_candidate(self.tmp)
        self.argv = [self.archive, "--sha256", self.digest]

    def fresh_home(self):
        temporary = tempfile.mkdtemp(dir=self.tmp)
        return make_home(temporary)

    def assert_installs(self, home, **options):
        code, output = run_tool(home, self.argv, **options)
        self.assertEqual(code, 0, output)
        return output

    def config(self, home, key=None, line=None):
        """Drop the line for key, then append the given line."""
        path = home / CONFIG
        lines = [old for old in path.read_text().splitlines()
                 if key is None or not old.startswith(key + " ")]
        path.write_text("\n".join(lines + ([line] if line else [])) + "\n")

    def test_configuration(self):
        for key in ("libretro_directory", "system_directory"):
            cases = [
                ("missing", f"{key} is not set", None),
                ("unquoted", "not in the quoted form", f"{key} = /tmp"),
                ("relative", "relative", f'{key} = "cores"'),
                ("default", "default", f'{key} = "default"'),
                ("empty", "empty", f'{key} = ""'),
                ("application", "':'", f'{key} = ":/cores"'),
                ("sandbox", "inside the Flatpak", f'{key} = "/app"'),
                ("sandbox child", "inside the Flatpak", f'{key} = "/app/lib"'),
                ("absent", "not an existing directory", f'{key} = "~/nowhere"'),
            ]
            for label, expected, line in cases:
                with self.subTest(key=key, case=label):
                    home = self.fresh_home()
                    self.config(home, key, line)
                    self.assert_refused(expected, self.argv, home)
        cases = [
            ("repeated", "different values", 'libretro_directory = "~/other"'),
            ("include", "#include", '#include "other.cfg"'),
            ("content directory", "systemfiles_in_content_dir",
             'systemfiles_in_content_dir = "true"'),
        ]
        for label, expected, line in cases:
            with self.subTest(label):
                home = self.fresh_home()
                self.config(home, line=line)
                self.assert_refused(expected, self.argv, home)

    def test_missing_configuration(self):
        (self.home / CONFIG).unlink()
        self.assert_refused("start RetroArch once and quit it", self.argv)

    def test_harmless_configuration_installs(self):
        self.config(self.home, line=(
            '# system_directory = "default"\n'
            f'system_directory = "~/{SYSTEM}"\n'
            'systemfiles_in_content_dir = "false"'))
        put(self.home, FLATPAK + "/config/Impartialkid Channel F/x.cfg",
            b'video_smooth = "false"\n')
        self.assert_installs(self.home)

    def test_overrides(self):
        folder = "/Impartialkid Channel F/"
        for line in ('system_directory = "/tmp"', "libretro_directory = /tmp",
                     'systemfiles_in_content_dir = "false"', '#include "a.cfg"'):
            with self.subTest(line):
                home = self.fresh_home()
                put(home, FLATPAK + "/config" + folder + "game.cfg", line.encode())
                self.assert_refused("game.cfg", self.argv, home)
        with self.subTest("configured override directory"):
            home = self.fresh_home()
            self.config(home, line='rgui_config_directory = "~/overrides"')
            put(home, "overrides" + folder + "core.cfg", b'system_directory = "/tmp"\n')
            self.assert_refused("core.cfg", self.argv, home)

    def test_emulator(self):
        stub = b"#!/bin/sh\n"
        with self.subTest("no export"):
            home = self.fresh_home()
            (home / EXPORT).unlink()
            self.assert_refused("found none", self.argv, home)
        with self.subTest("two exports"):
            home = self.fresh_home()
            exports = put(self.tmp, "exports/org.libretro.RetroArch", stub, 0o755).parent
            self.assert_refused("exactly one", self.argv, home, system_exports=exports)
        with self.subTest("native on PATH"):
            home = self.fresh_home()
            native = put(self.tmp, "native/retroarch", stub, 0o755)
            self.assert_refused(str(native), self.argv, home, path_dirs=[native.parent])
        with self.subTest("AppImage"):
            home = self.fresh_home()
            image = put(home, "Applications/RetroArch-Linux-x86_64.AppImage", stub, 0o755)
            self.assert_refused(str(image), self.argv, home)
        with self.subTest("Flatpak export on PATH"):
            home = self.fresh_home()
            self.assert_installs(home, path_dirs=[(home / EXPORT).parent])

    def test_earlier_core(self):
        shadow = put(self.home, ".config/retroarch/cores/impartialkid_libretro.so", b"old")
        self.assert_refused(str(shadow), self.argv)
        self.assert_refused(str(shadow), self.argv + ["--replace"])

    def test_unsearched_core_directory(self):
        (self.home / "elsewhere").mkdir()
        self.config(self.home, "libretro_directory", 'libretro_directory = "~/elsewhere"')
        self.assert_refused("does not search", self.argv)

    def test_custom_find_rules(self):
        path = "ES-DE/custom_systems/es_find_rules.xml"
        put(self.tmp, "elsewhere/retroarch", b"#!/bin/sh\n", 0o755)
        refused = [
            ("emulator", "instead of the RetroArch Flatpak",
             rules(emulator=("staticpath", self.tmp / "elsewhere/retroarch"))),
            ("no emulator", "found no RetroArch",
             rules(emulator=("staticpath", "~/nothing"))),
            ("cores", "does not search", rules(cores="~/elsewhere")),
            ("variable", "not supported", rules(cores="%ESPATH%/cores")),
            ("relative corepath", "not supported", rules(cores="cores")),
            ("relative staticpath", "not supported",
             rules(emulator=("staticpath", "bin/retroarch"))),
            ("doctype", "DOCTYPE", b"<!DOCTYPE ruleList []><ruleList/>"),
            ("malformed", "malformed XML", b"<ruleList>"),
            ("root", "ruleList", b"<systemList/>"),
        ]
        for label, expected, content in refused:
            with self.subTest(label):
                home = self.fresh_home()
                put(home, path, content)
                self.assert_refused(expected, self.argv, home)
        accepted = [
            ("same locations", rules(emulator=("staticpath", "~/" + EXPORT),
                                     cores="~/" + CORES)),
            ("unrelated", b'<ruleList><emulator name="MAME"><rule type="staticpath">'
                          b"<entry>%ESPATH%/mame</entry></rule></emulator></ruleList>"),
        ]
        for label, content in accepted:
            with self.subTest(label):
                home = self.fresh_home()
                put(home, path, content)
                self.assert_installs(home)

    def test_esde_application_directory(self):
        with self.subTest("absent"):
            home = self.fresh_home()
            (home / "ES-DE").rename(home / "moved")
            self.assert_refused("start ES-DE once", self.argv, home)
        with self.subTest("legacy"):
            home = self.fresh_home()
            (home / "ES-DE").rename(home / ".emulationstation")
            self.assert_refused("older layout", self.argv, home)
        with self.subTest("ESDE_APPDATA_DIR"):
            home = self.fresh_home()
            (home / "ES-DE").rename(home / "moved")
            self.assert_installs(home, environ={"ESDE_APPDATA_DIR": str(home / "moved")})
            self.assertTrue((home / "moved/custom_systems/es_systems.xml").is_file())

    def test_linked_destinations(self):
        for relative in (CORE, SYSTEMS_XML):
            with self.subTest(relative):
                home = self.fresh_home()
                (home / relative).parent.mkdir(parents=True, exist_ok=True)
                (home / relative).symlink_to(home / "ES-DE/settings/es_settings.xml")
                self.assert_refused("symbolic link", self.argv, home)
                self.assert_refused("symbolic link", self.argv + ["--replace"], home)

    def test_library_name_matches_the_core(self):
        source = (ROOT / "src/host/libretro/core.c").read_text(encoding="utf-8")
        self.assertIn(f'"{tool.CORE_LIBRARY_NAME}", "', source)


class FirmwareTests(RefusalSandbox):
    SLOTS = (("PSU 1 sl31253.rom", "sl31253.rom"), ("PSU 2 sl31254.rom", "sl31254.rom"))
    DAMAGE = (
        ("missing", None, " is missing from the system directory"),
        ("short", b"\x00" * 1023, " is shorter than 1024 bytes"),
        ("long", b"\x00" * 1025, " has extra bytes"),
        ("wrong", b"\x01" * 1024,
         " identity mismatch; provide the documented 1 KiB firmware"),
    )

    def setUp(self):
        super().setUp()
        self.archive, self.digest = make_candidate(self.tmp)
        self.argv = [self.archive, "--sha256", self.digest]

    def damage(self, name, data):
        path = self.home / SYSTEM / name
        if path.is_dir():
            path.rmdir()
        elif os.path.lexists(path):
            path.unlink()
        if data == "directory":
            path.mkdir()
        elif data is not None:
            path.write_bytes(data)

    def test_bad_firmware_refuses_with_nothing_written(self):
        cases = list(self.DAMAGE) + [
            ("directory", "directory", " could not be read")]
        for slot, name in self.SLOTS:
            for label, data, problem in cases:
                with self.subTest(slot=slot, case=label):
                    self.damage(name, data)
                    self.assert_refused(slot + problem, self.argv)
                    self.damage(name, FIRMWARE[name])

    def test_both_problems_are_reported_in_one_run(self):
        self.damage("sl31253.rom", None)
        self.damage("sl31254.rom", b"\x00" * 1023)
        before = snapshot(self.home)
        code, output = run_tool(self.home, self.argv)
        self.assertEqual(code, 1, output)
        self.assertIn("PSU 1 sl31253.rom is missing from the system directory", output)
        self.assertIn("PSU 2 sl31254.rom is shorter than 1024 bytes", output)
        self.assertIn(str(self.home / SYSTEM), output)
        self.assertEqual(snapshot(self.home), before)

    def test_corrected_pair_installs_on_the_same_tree(self):
        self.damage("sl31253.rom", None)
        self.assert_refused("PSU 1 sl31253.rom is missing", self.argv)
        put(self.home, SYSTEM + "/sl31253.rom", FIRMWARE["sl31253.rom"])
        code, output = run_tool(self.home, self.argv)
        self.assertEqual(code, 0, output)
        self.assertTrue((self.home / CORE).is_file())

    def test_firmware_is_never_written(self):
        run_tool(self.home, self.argv)
        for name, data in FIRMWARE.items():
            self.assertEqual((self.home / SYSTEM / name).read_bytes(), data)

    def test_unpatched_tool_rejects_generated_patterns(self):
        self.assert_refused("identity mismatch", self.argv, production_identities=True)

    def test_identities_match_the_core(self):
        header = (ROOT / "src/host/libretro/channel_f_media.h").read_text(encoding="utf-8")
        match = re.search(r"production\[2\]\s*=\s*\{\s*UINT32_C\((0x[0-9a-fA-F]+)\)"
                          r",\s*UINT32_C\((0x[0-9a-fA-F]+)\)", header)
        self.assertIsNotNone(match)
        self.assertEqual(tool.FIRMWARE_CRC32, tuple(int(value, 16) for value in match.groups()))
        source = (ROOT / "src/host/libretro/core.c").read_text(encoding="utf-8")
        for slot, name in self.SLOTS:
            self.assertIn(f'"{slot}"', source)
        self.assertEqual(tool.FIRMWARE_NAMES, tuple(name for _, name in self.SLOTS))


if __name__ == "__main__":
    unittest.main()
