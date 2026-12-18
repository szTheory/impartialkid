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
import shutil
import signal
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
INFO_PATH = ROOT / "impartialkid_libretro.info"
TEMPLATE_PATH = ROOT / "docs" / "es-de-channelf.xml"

def load_tool(path):
    spec = importlib.util.spec_from_file_location("ik_setup", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules["ik_setup"] = module
    spec.loader.exec_module(module)
    return module


tool = load_tool(TOOL_PATH)

ARCHIVE_ROOT = "impartialkid-linux-x86_64"
ARCHIVE_NAME = "impartialkid-linux-x86_64-" + "a" * 12 + "-run7-attempt1.tar.gz"
CORE_BYTES = b"\x7fELF generated stand-in core\n" * 64
FLATPAK = ".var/app/org.libretro.RetroArch/config/retroarch"
CORES = FLATPAK + "/cores"
SYSTEM = FLATPAK + "/system"
CONFIG = FLATPAK + "/retroarch.cfg"
EXPORT = ".local/share/flatpak/exports/bin/org.libretro.RetroArch"
CORE = CORES + "/impartialkid_libretro.so"
INFO = CORES + "/impartialkid_libretro.info"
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


def make_home(tmp, *, systems=None, core=None):
    """A clean install: Flatpak RetroArch and ES-DE with no Channel F route.

    systems and core, when given, are an existing custom systems file and an
    existing Channel F core in the configured core directory."""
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
    if systems is not None:
        put(home, SYSTEMS_XML, systems)
    if core is not None:
        put(home, CORE, core)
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
        "lib/impartialkid_libretro.info": INFO_PATH.read_bytes(),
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


@contextlib.contextmanager
def tool_environment(module, home, *, path_dirs=(), environ=None, euid=1000,
                     system_exports=None, production_identities=False):
    """Redirect every host lookup of the tool at a generated home."""
    with tempfile.TemporaryDirectory() as scratch:
        empty = pathlib.Path(scratch) / "empty"
        empty.mkdir()
        patched = {
            "HOME": str(home),
            "PATH": os.pathsep.join(str(entry) for entry in path_dirs) or str(empty),
            **(environ or {}),
        }
        with mock.patch.dict(os.environ, patched), \
                mock.patch.object(module, "SYSTEM_FLATPAK_EXPORTS",
                                  pathlib.Path(system_exports or empty), create=True), \
                (contextlib.nullcontext() if production_identities else
                 mock.patch.object(module, "FIRMWARE_CRC32", tuple(
                     zlib.crc32(data) for data in FIRMWARE.values()), create=True)), \
                mock.patch.object(os, "geteuid", return_value=euid):
            if "ESDE_APPDATA_DIR" not in (environ or {}):
                os.environ.pop("ESDE_APPDATA_DIR", None)
            yield


MUTATING = ("open", "fsync", "replace", "mkdir", "unlink", "rmdir", "chmod", "fchmod")
WRITE_FLAGS = os.O_WRONLY | os.O_RDWR | os.O_CREAT | os.O_TRUNC | os.O_APPEND


@contextlib.contextmanager
def instrumented(hook):
    """Call hook(name, args) before each mutating os call of the tool."""
    originals = {name: getattr(os, name) for name in MUTATING}

    def wrap(name):
        def call(*args, **kwargs):
            flags = args[1] if len(args) > 1 else kwargs.get("flags", 0)
            if name != "open" or flags & WRITE_FLAGS:
                hook(name, args)
            return originals[name](*args, **kwargs)
        return call

    for name in MUTATING:
        setattr(os, name, wrap(name))
    try:
        yield
    finally:
        for name, original in originals.items():
            setattr(os, name, original)


def run_tool(home, argv, *, hook=None, **options):
    """Run main() against a generated home with every host lookup redirected."""
    output = io.StringIO()
    with tool_environment(tool, home, **options), \
            contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
        with (instrumented(hook) if hook else contextlib.nullcontext()):
            code = tool.main([str(argument) for argument in argv])
    return code, output.getvalue()


def driver(description):
    """Run the tool in this process and SIGKILL it before mutating call kill_at."""
    module = load_tool(pathlib.Path(description["tool"]))
    calls = [0]

    def hook(name, args):
        calls[0] += 1
        if calls[0] == description.get("kill_at"):
            os.kill(os.getpid(), signal.SIGKILL)

    output = io.StringIO()
    with tool_environment(module, description["home"],
                          path_dirs=description["path_dirs"], environ=description["environ"],
                          system_exports=description["exports"]), \
            mock.patch.object(module, "FIRMWARE_CRC32", tuple(description["crcs"])), \
            contextlib.redirect_stdout(output), contextlib.redirect_stderr(output), \
            instrumented(hook):
        code = module.main(description["argv"])
    sys.stdout.write(output.getvalue() + f"\ndriver-calls: {calls[0]}\n")
    return code


def drive(home, argv, kill_at=None, tool_path=None):
    """Run the tool in a child process; a negative code means it was killed."""
    description = {
        "tool": str(tool_path or TOOL_PATH), "home": str(home), "path_dirs": [], "environ": {},
        "exports": None, "crcs": [zlib.crc32(data) for data in FIRMWARE.values()],
        "argv": [str(argument) for argument in argv], "kill_at": kill_at}
    done = subprocess.run(
        [sys.executable, "-B", str(pathlib.Path(__file__).resolve()), "--driver",
         json.dumps(description)], capture_output=True, text=True, check=False)
    calls = re.search(r"driver-calls: (\d+)", done.stdout)
    return done.returncode, done.stdout + done.stderr, int(calls[1]) if calls else None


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


def launch(home, tmp):
    """Expand the installed command the way ES-DE does and run the stand-in."""
    command = next(system.findtext("command")
                   for system in ET.parse(home / SYSTEMS_XML).getroot().findall("system")
                   if system.findtext("name").strip() == "channelf")
    cart = pathlib.Path(tmp) / "roms" / "supported cart with spaces.bin"
    record = pathlib.Path(tmp) / "record.json"
    expanded = (command
                .replace("%EMULATOR_RETROARCH%", str(home / EXPORT))
                .replace("%CORE_RETROARCH%", str(home / CORES))
                .replace("%ROMRAW%", str(cart)))
    subprocess.run(["/bin/sh", "-c", expanded], check=True,
                   env={**os.environ, "IK_STUB_RECORD": str(record)})
    recorded = json.loads(record.read_text(encoding="utf-8"))
    return cart, recorded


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
        info = self.home / CORES / "impartialkid_libretro.info"
        self.assertEqual(info.read_bytes(), INFO_PATH.read_bytes())
        systems = ET.parse(self.home / SYSTEMS_XML).getroot().findall("system")
        self.assertEqual([system.findtext("name") for system in systems], ["channelf"])
        for expected in (str(core), sha256(CORE_BYTES), str(self.home / SYSTEMS_XML),
                         str(self.home / "ES-DE"), "Restart ES-DE to load the entry."):
            self.assertIn(expected, output)
        self.assertFalse((self.home / STATE / "journal.json").exists())
        self.assertEqual(list(self.home.rglob("*.tmp")), [])

    def test_installed_command_passes_spaced_cartridge_as_one_argument(self):
        self.install()
        cart, recorded = launch(self.home, self.tmp)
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
            ("extra member", "more than 9 members",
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


def entry(*, core="%CORE_RETROARCH%/impartialkid_libretro.so", label="Impartialkid (RetroArch)",
          name="channelf", extra=""):
    """One system element at indent 2, closed by a line feed."""
    return (f"  <system>\n    <name>{name}</name>\n    <fullname>Channel F</fullname>\n"
            f"    <path>%ROMPATH%/channelf</path>\n    <extension>.bin</extension>\n"
            f'    <command label="{label}">&quot;%EMULATOR_RETROARCH%&quot; -L &quot;{core}&quot;'
            f" &quot;%ROMRAW%&quot;{extra}</command>\n"
            f"    <platform>channelf</platform>\n  </system>\n").encode()


MAME = (b"  <system>\n    <name>mame</name>\n    <fullname>Custom MAME</fullname>\n"
        b"    <path>%ROMPATH%/mame</path>\n    <extension>.zip</extension>\n"
        b"    <command>mame %ROM%</command>\n    <platform>arcade</platform>\n"
        b"  </system>\n")
COMMENT = b"  <!-- my own <system><name>channelf</name></system> note -->\n"
HEAD = b'<?xml version="1.0"?>\n'


def systems_file(*parts, head=HEAD, tail=b"</systemList>\n"):
    return head + b"<systemList>\n" + b"".join(parts) + tail


def span_of(data, name="channelf"):
    """The byte span of the one named system element, with its indent and line end."""
    spans, _ = tool.system_spans(data)
    found = [(start, end) for start, end in spans
             if ET.fromstring(data[start:end]).findtext("name").strip() == name]
    assert len(found) == 1, found
    start, end = found[0]
    return (start - 2 if data[start - 2:start] == b"  " else start,
            end + 2 if data[end:end + 2] == b"\r\n" else end + 1)


def without_channelf(data):
    start, end = span_of(data)
    return data[:start] + data[end:]


def backups(output):
    """Backup paths printed by a run, keyed by the original file name."""
    return {name: pathlib.Path(path) for name, path in
            re.findall(r"^Backup of the original (\S+): (.+)$", output, re.MULTILINE)}


TEMPLATE_ENTRY = TEMPLATE_PATH.read_bytes()
OLD_CORE = b"an older build of the core\n" * 40


class EntryTests(Sandbox):
    def run_with(self, home=None, *extra):
        archive, digest = make_candidate(self.tmp)
        return run_tool(home or self.home, [archive, "--sha256", digest, *extra])

    def installed_entries(self, home=None):
        root = ET.parse((home or self.home) / SYSTEMS_XML).getroot()
        return [system for system in root.findall("system")
                if system.findtext("name").strip() == "channelf"]

    def assert_template_entry(self, home=None):
        entries = self.installed_entries(home)
        self.assertEqual(len(entries), 1)
        wanted = ET.fromstring(TEMPLATE_ENTRY).find("system")
        self.assertEqual(ET.tostring(entries[0]).strip(), ET.tostring(wanted).strip())

    def assert_only_changed(self, before, after, *paths):
        changed = {key for key in set(before) | set(after) if before.get(key) != after.get(key)}
        allowed = {path.removeprefix(str(self.home) + "/") if isinstance(path, str) else path
                   for path in paths}
        self.assertLessEqual(changed, allowed - {None}, sorted(changed - allowed))

    def test_insert_keeps_every_other_byte_and_the_original(self):
        variants = {
            "lf": systems_file(COMMENT, MAME),
            "crlf": systems_file(COMMENT, MAME).replace(b"\n", b"\r\n"),
            "empty list": HEAD + b"<systemList />\n",
            "empty list no space": HEAD + b"<systemList/>\n",
            "empty list pair": HEAD + b"<systemList></systemList>\n",
        }
        for label, original in variants.items():
            with self.subTest(label):
                home = make_home(tempfile.mkdtemp(dir=self.tmp), systems=original)
                before = snapshot(home)
                code, output = self.run_with(home)
                self.assertEqual(code, 0, output)
                after = (home / SYSTEMS_XML).read_bytes()
                self.assert_template_entry(home)
                if b"mame" in original:
                    self.assertEqual(without_channelf(after), original)
                else:
                    self.assertEqual(len(ET.fromstring(after).findall("system")), 1)
                saved = backups(output)["es_systems.xml"]
                self.assertEqual(saved.read_bytes(), original)
                self.assertTrue(str(saved).startswith(str(home / STATE)))
                self.assert_only_changed(before, snapshot(home), CORE, INFO, SYSTEMS_XML)
                self.assertEqual(stat.S_IMODE((home / SYSTEMS_XML).stat().st_mode), 0o644)

    def test_missing_systems_file_is_created_from_the_template(self):
        code, output = self.run_with()
        self.assertEqual(code, 0, output)
        self.assertEqual((self.home / SYSTEMS_XML).read_bytes(), TEMPLATE_ENTRY)
        self.assertEqual(backups(output), {})

    def test_repeat_run_writes_nothing(self):
        self.assertEqual(self.run_with()[0], 0)
        before = snapshot(self.home)
        times = {path: (self.home / path).stat().st_mtime_ns for path in (CORE, SYSTEMS_XML)}
        state = sorted(path.name for path in (self.home / STATE).rglob("*"))
        for extra in ((), ("--replace",)):
            code, output = self.run_with(self.home, *extra)
            self.assertEqual(code, 0, output)
            self.assertIn("already installed", output.lower())
            self.assertIn(sha256(CORE_BYTES), output)
            self.assertEqual(snapshot(self.home), before)
            self.assertEqual(times, {path: (self.home / path).stat().st_mtime_ns
                                     for path in times})
            self.assertEqual(backups(output), {})
            self.assertFalse((self.home / STATE / "journal.json").exists())
            self.assertEqual(state, sorted(path.name for path in (self.home / STATE).rglob("*")))
        self.assertEqual(len(self.installed_entries()), 1)

    def test_repeat_run_creates_no_state_on_a_prepared_tree(self):
        home = make_home(tempfile.mkdtemp(dir=self.tmp), core=CORE_BYTES,
                         systems=TEMPLATE_ENTRY)
        put(home, INFO, INFO_PATH.read_bytes())
        code, output = self.run_with(home)
        self.assertEqual(code, 0, output)
        self.assertIn("already installed", output.lower())
        self.assertFalse((home / STATE).exists())

    def test_equal_entry_with_other_whitespace_is_not_rewritten(self):
        template_system = TEMPLATE_ENTRY.decode().split("<systemList>")[1].split("</systemList>")[0]
        reformatted = systems_file(MAME, (
            template_system.replace("\n    <", "\n          <")
            .replace("<system>", "<system>\n<!-- note -->")).encode().strip(b"\n") + b"\n")
        home = make_home(tempfile.mkdtemp(dir=self.tmp), core=CORE_BYTES, systems=reformatted)
        put(home, INFO, INFO_PATH.read_bytes())
        before = snapshot(home)
        mtime = (home / SYSTEMS_XML).stat().st_mtime_ns
        code, output = self.run_with(home)
        self.assertEqual(code, 0, output)
        self.assertEqual((home / SYSTEMS_XML).read_bytes(), reformatted)
        self.assertEqual((home / SYSTEMS_XML).stat().st_mtime_ns, mtime)
        after = snapshot(home)
        self.assertEqual(set(after) - set(before), set())
        self.assertEqual({key: after[key] for key in before}, before)
        self.assertIn("already installed", output.lower())

    def test_same_core_without_entry_writes_only_the_systems_file(self):
        original = systems_file(MAME)
        home = make_home(tempfile.mkdtemp(dir=self.tmp), core=CORE_BYTES, systems=original)
        before, mtime = snapshot(home), (home / CORE).stat().st_mtime_ns
        code, output = self.run_with(home)
        self.assertEqual(code, 0, output)
        self.assertEqual((home / CORE).stat().st_mtime_ns, mtime)
        self.assert_only_changed(before, snapshot(home), INFO, SYSTEMS_XML)
        self.assertEqual(set(backups(output)), {"es_systems.xml"})

    def refused_unchanged(self, home, expected, *extra):
        before = snapshot(home)
        code, output = self.run_with(home, *extra)
        self.assertEqual(code, 1, output)
        self.assertIn("Nothing was changed.", output)
        for text in expected:
            self.assertIn(text, output)
        self.assertEqual(snapshot(home), before)
        self.assertFalse((home / STATE).exists())

    def test_different_core_needs_replace_and_is_backed_up(self):
        home = make_home(tempfile.mkdtemp(dir=self.tmp), core=OLD_CORE,
                         systems=systems_file(MAME))
        self.refused_unchanged(home, [sha256(OLD_CORE), "--replace"])
        before = snapshot(home)
        code, output = self.run_with(home, "--replace")
        self.assertEqual(code, 0, output)
        self.assertEqual((home / CORE).read_bytes(), CORE_BYTES)
        saved = backups(output)
        self.assertEqual(saved["impartialkid_libretro.so"].read_bytes(), OLD_CORE)
        self.assertEqual(saved["es_systems.xml"].read_bytes(), systems_file(MAME))
        self.assert_template_entry(home)
        self.assert_only_changed(before, snapshot(home), CORE, INFO, SYSTEMS_XML)

    def test_rc1_tree_is_upgraded_and_rolled_back(self):
        """rc.1 left an older core and an ES-DE file equal to the template."""
        home = make_home(tempfile.mkdtemp(dir=self.tmp), core=OLD_CORE,
                         systems=TEMPLATE_ENTRY)
        before, mtime = snapshot(home), (home / SYSTEMS_XML).stat().st_mtime_ns
        self.refused_unchanged(home, [sha256(OLD_CORE), "--replace"])
        code, output = self.run_with(home, "--replace")
        self.assertEqual(code, 0, output)
        self.assertEqual((home / CORE).read_bytes(), CORE_BYTES)
        saved = backups(output)
        self.assertEqual(set(saved), {"impartialkid_libretro.so"})
        self.assertEqual((home / SYSTEMS_XML).read_bytes(), TEMPLATE_ENTRY)
        self.assertEqual((home / SYSTEMS_XML).stat().st_mtime_ns, mtime)
        code, output = self.run_with(home, "--replace")
        self.assertEqual(code, 0, output)
        self.assertIn("already installed", output.lower())
        self.assertEqual(backups(output), {})
        # The documented rollback: copy the backup onto the installed core and
        # drop the core-info file that only the new release installs.
        shutil.copyfile(saved["impartialkid_libretro.so"], home / CORE)
        (home / INFO).unlink()
        self.assertEqual(snapshot(home), before)

    def test_different_or_edited_entry_needs_replace_and_is_backed_up(self):
        other = entry(core="%CORE_RETROARCH%/other_libretro.so", label="Other core")
        edited = entry(extra=" --verbose")
        for label, mine, expected in (
                ("another core", other, ["Other core", "other_libretro.so"]),
                ("edited entry for this core", edited, ["Impartialkid (RetroArch)",
                                                         "--verbose"])):
            with self.subTest(label):
                original = systems_file(COMMENT, MAME, mine)
                home = make_home(tempfile.mkdtemp(dir=self.tmp), core=CORE_BYTES,
                                 systems=original)
                self.refused_unchanged(home, expected + ["--replace"])
                before = snapshot(home)
                code, output = self.run_with(home, "--replace")
                self.assertEqual(code, 0, output)
                self.assert_template_entry(home)
                self.assertEqual(backups(output)["es_systems.xml"].read_bytes(), original)
                self.assertNotIn("impartialkid_libretro.so", backups(output))
                self.assertEqual(without_channelf((home / SYSTEMS_XML).read_bytes()),
                                 without_channelf(original))
                self.assert_only_changed(before, snapshot(home), INFO, SYSTEMS_XML)

    def test_replace_over_identical_content_writes_nothing(self):
        home = make_home(tempfile.mkdtemp(dir=self.tmp), core=CORE_BYTES,
                         systems=systems_file(MAME) + b"")
        self.assertEqual(self.run_with(home)[0], 0)
        before = snapshot(home)
        code, output = self.run_with(home, "--replace")
        self.assertEqual(code, 0, output)
        self.assertEqual(snapshot(home), before)
        self.assertEqual(backups(output), {})

    def test_unsafe_systems_files_are_refused_with_and_without_replace(self):
        two = systems_file(entry(), entry(label="Again"))
        cases = {
            "two entries": two,
            "malformed": HEAD + b"<systemList><system>",
            "wrong root": HEAD + b"<ruleList/>\n",
            "doctype": HEAD + b"<!DOCTYPE systemList []>\n<systemList/>\n",
            "encoding": b'<?xml version="1.0" encoding="ISO-8859-1"?>\n<systemList/>\n',
            "not utf-8": HEAD + b"<systemList><!-- \xff --></systemList>\n",
            "loadExclusive": HEAD + b"<loadExclusive/>\n<systemList/>\n",
            "oversized": HEAD + b"<systemList>" + b" " * (4 * 1024 * 1024) + b"</systemList>",
        }
        for label, content in cases.items():
            for extra in ((), ("--replace",)):
                with self.subTest(label, extra=extra):
                    home = make_home(tempfile.mkdtemp(dir=self.tmp), systems=content)
                    self.refused_unchanged(home, [str(home / SYSTEMS_XML)], *extra)
                    self.assertFalse((home / CORE).exists())

    def test_loadexclusive_refusal_names_the_cause(self):
        home = make_home(tempfile.mkdtemp(dir=self.tmp),
                         systems=HEAD + b"<loadExclusive/>\n<systemList/>\n")
        self.refused_unchanged(home, ["loadExclusive", "does not edit"])

    def test_launch_works_on_the_replaced_tree(self):
        home = make_home(tempfile.mkdtemp(dir=self.tmp), core=OLD_CORE,
                         systems=systems_file(MAME, entry(core="/elsewhere/x.so")))
        code, output = self.run_with(home, "--replace")
        self.assertEqual(code, 0, output)
        cart, recorded = launch(home, self.tmp)
        self.assertEqual(recorded["argv"], ["-L", str(home / CORE), str(cart)])
        self.assertEqual(recorded["core_sha256"], sha256(CORE_BYTES))

    def test_other_files_survive_every_run(self):
        home = make_home(tempfile.mkdtemp(dir=self.tmp), core=OLD_CORE,
                         systems=systems_file(MAME, entry(label="Old")))
        before = snapshot(home)
        self.assertEqual(self.run_with(home, "--replace")[0], 0)
        after = snapshot(home)
        for key, value in before.items():
            if key not in (CORE, INFO, SYSTEMS_XML):
                self.assertEqual(after.get(key), value, key)
        self.assertEqual(set(after) - set(before), {INFO})


def clean_home(tmp):
    return make_home(tempfile.mkdtemp(dir=tmp))


def replace_home(tmp):
    """A tree with a different core and a different Channel F entry; run with --replace."""
    return make_home(tempfile.mkdtemp(dir=tmp), core=OLD_CORE, systems=systems_file(
        COMMENT, MAME, entry(core="%CORE_RETROARCH%/other_libretro.so", label="Other core")))


def installed_snapshot(tmp, make, argv):
    """What the tree looks like after a complete, uninterrupted run."""
    home = make(tmp)
    code, output = run_tool(home, argv)
    assert code == 0, output
    return snapshot(home)


def profile(home, argv):
    """The core, systems and journal state seen before each mutating call."""
    seen = []

    def digest_of(path):
        return sha256(path.read_bytes()) if path.is_file() else None

    def hook(name, args):
        journal = home / STATE / "journal.json"
        status = json.loads(journal.read_text())["status"] if journal.is_file() else None
        seen.append((digest_of(home / CORE), digest_of(home / SYSTEMS_XML), status))

    code, output = run_tool(home, argv, hook=hook)
    assert code == 0, output
    final = (digest_of(home / CORE), digest_of(home / SYSTEMS_XML))
    return [{"core": core == final[0], "systems": systems == final[1], "status": status}
            for core, systems, status in seen]


def first_call(calls, wanted):
    """The 1-based number of the first mutating call at which wanted holds."""
    return next(number for number, state in enumerate(calls, 1) if wanted(state))


class RecoverySandbox(Sandbox):
    def setUp(self):
        super().setUp()
        self.archive, self.digest = make_candidate(self.tmp)

    def argv(self, *extra):
        return [self.archive, "--sha256", self.digest, *extra]

    def killed(self, make=replace_home, extra=("--replace",), wanted=None):
        """A tree whose installation was killed once wanted(state) became true."""
        wanted = wanted or (lambda state: state["core"] and state["systems"]
                            and state["status"] == "applying")
        probe = make(self.tmp)
        kill_at = first_call(profile(probe, self.argv(*extra)), wanted)
        home = make(self.tmp)
        start = snapshot(home)
        code, output, _ = drive(home, self.argv(*extra), kill_at)
        self.assertEqual(code, -signal.SIGKILL, output)
        return home, start

    def journal(self, home):
        return json.loads((home / STATE / "journal.json").read_text())


class RecoveryTests(RecoverySandbox):
    def test_recover_with_nothing_to_recover(self):
        before = snapshot(self.home)
        code, output = run_tool(self.home, ["--recover"])
        self.assertEqual(code, 0, output)
        self.assertIn("Nothing to recover.", output)
        self.assertEqual(snapshot(self.home), before)
        self.assertFalse((self.home / STATE).exists())

    def test_recover_cannot_be_combined(self):
        for extra in ([self.archive], ["--sha256", self.digest], ["--replace"]):
            with self.subTest(extra=extra):
                self.assertEqual(run_tool(self.home, ["--recover", *extra])[0], 2)

    def test_recover_restores_a_killed_run(self):
        for make, extra in ((clean_home, ()), (replace_home, ("--replace",))):
            with self.subTest(make.__name__):
                home, start = self.killed(make, extra)
                self.assertNotEqual(snapshot(home), start)
                code, output = run_tool(home, ["--recover"])
                self.assertEqual(code, 0, output)
                self.assertIn("recovered", output.lower())
                self.assertEqual(snapshot(home), start)
                self.assertFalse((home / STATE / "journal.json").exists())
                self.assertEqual(run_tool(home, ["--recover"])[1].count("Nothing to recover."), 1)

    def test_a_normal_run_recovers_first_and_then_installs(self):
        for make, extra in ((clean_home, ()), (replace_home, ("--replace",))):
            with self.subTest(make.__name__):
                home, _ = self.killed(make, extra)
                code, output = run_tool(home, self.argv(*extra))
                self.assertEqual(code, 0, output)
                self.assertIn("recovered", output.lower())
                self.assertEqual(snapshot(home), installed_snapshot(self.tmp, make, self.argv(*extra)))
                self.assertFalse((home / STATE / "journal.json").exists())

    def test_a_file_the_owner_changed_is_never_overwritten(self):
        home, start = self.killed()
        target = home / SYSTEMS_XML
        target.write_bytes(target.read_bytes() + b"<!-- the owner added this -->\n")
        edited = target.read_bytes()
        entries = {item["target"]: item for item in self.journal(home)["entries"]}
        backup = entries[str(target)]["backup"]
        code, output = run_tool(home, ["--recover"])
        self.assertEqual(code, 3, output)
        self.assertEqual(target.read_bytes(), edited)
        self.assertEqual((home / CORE).read_bytes(), OLD_CORE)
        self.assertIn(str(target), output)
        self.assertIn(backup, output)
        self.assertTrue((home / STATE / "journal.json").is_file())
        self.assertEqual(pathlib.Path(backup).read_bytes(), systems_file(
            COMMENT, MAME, entry(core="%CORE_RETROARCH%/other_libretro.so", label="Other core")))
        shutil.copy(backup, target)
        code, output = run_tool(home, ["--recover"])
        self.assertEqual(code, 0, output)
        self.assertEqual(snapshot(home), start)

    def test_a_created_file_the_owner_changed_is_kept(self):
        home, _ = self.killed(clean_home, ())
        target = home / CORE
        target.write_bytes(b"owner build")
        code, output = run_tool(home, ["--recover"])
        self.assertEqual(code, 3, output)
        self.assertEqual(target.read_bytes(), b"owner build")
        self.assertIn(str(target), output)
        self.assertTrue((home / STATE / "journal.json").is_file())

    def test_missing_or_altered_backup_leaves_the_target_alone(self):
        for label in ("missing", "altered"):
            with self.subTest(label):
                home, _ = self.killed()
                target = home / SYSTEMS_XML
                new = target.read_bytes()
                backup = pathlib.Path({item["target"]: item["backup"]
                                       for item in self.journal(home)["entries"]}[str(target)])
                if label == "missing":
                    backup.unlink()
                else:
                    backup.write_bytes(b"tampered")
                code, output = run_tool(home, ["--recover"])
                self.assertEqual(code, 3, output)
                self.assertEqual(target.read_bytes(), new)
                self.assertTrue((home / STATE / "journal.json").is_file())

    def test_a_committed_journal_is_only_cleaned_up(self):
        for make, extra in ((clean_home, ()), (replace_home, ("--replace",))):
            with self.subTest(make.__name__):
                home, _ = self.killed(make, extra, lambda state: state["status"] == "committed")
                installed = snapshot(home)
                saved = sorted((home / STATE / "backups").rglob("*")) \
                    if (home / STATE / "backups").exists() else []
                code, output = run_tool(home, ["--recover"])
                self.assertEqual(code, 0, output)
                self.assertEqual(snapshot(home), installed)
                self.assertEqual(snapshot(home), installed_snapshot(self.tmp, make, self.argv(*extra)))
                self.assertFalse((home / STATE / "journal.json").exists())
                self.assertEqual(sorted((home / STATE / "backups").rglob("*"))
                                 if (home / STATE / "backups").exists() else [], saved)

    def test_a_cleanup_failure_while_recovering_exits_three_and_keeps_the_evidence(self):
        """Regression: an OSError after the restore was reported as a refusal with exit 1."""
        cases = {
            "journal unlink": lambda name, path: name == "unlink" and path.endswith("/journal.json"),
            "backup removal": lambda name, path: name == "unlink" and "/backups/" in path,
            "backups rmdir": lambda name, path: name == "rmdir" and "/backups/" in path,
        }
        for label, matches in cases.items():
            for command in (["--recover"], None):
                with self.subTest(label, command=command):
                    home, start = self.killed(replace_home, ("--replace",))
                    argv = command or self.argv("--replace")

                    def hook(name, args):
                        if matches(name, str(args[0])):
                            raise OSError("injected")

                    code, output = run_tool(home, argv, hook=hook)
                    self.assertEqual(code, 3, output)
                    self.assertNotIn("Nothing was changed", output)
                    self.assertIn(str(home / STATE / "journal.json"), output)
                    self.assertTrue((home / STATE / "journal.json").is_file())
                    code, output = run_tool(home, ["--recover"])
                    self.assertEqual(code, 0, output)
                    self.assertEqual(snapshot(home), start)

    def test_a_kill_after_the_first_backup_leaves_nothing_behind(self):
        """Regression: a backup taken before any journal record was never cleaned up."""
        def backup_files(home):
            return sorted((home / STATE / "backups").rglob("*")) \
                if (home / STATE / "backups").exists() else []

        seen = []
        probe = replace_home(self.tmp)

        def hook(name, args):
            journal = probe / STATE / "journal.json"
            named = {item["backup"] for item in json.loads(journal.read_text())["entries"]} \
                if journal.is_file() else set()
            seen.append(any(path.is_file() and str(path) not in named
                            for path in backup_files(probe)))

        code, output = run_tool(probe, self.argv("--replace"), hook=hook)
        self.assertEqual(code, 0, output)
        kill_at = seen.index(True) + 1
        home = replace_home(self.tmp)
        start = snapshot(home)
        code, output, _ = drive(home, self.argv("--replace"), kill_at)
        self.assertEqual(code, -signal.SIGKILL, output)
        self.assertTrue(backup_files(home), "the kill must land after a backup was taken")
        for _ in range(2):
            code, output = run_tool(home, ["--recover"])
            self.assertEqual(code, 0, output)
            self.assertEqual(snapshot(home), start)
            self.assertEqual(backup_files(home), [])
            self.assertFalse((home / STATE / "journal.json").exists())

    def test_recovery_does_not_need_the_configuration(self):
        home, start = self.killed()
        (home / CONFIG).unlink()
        code, output = run_tool(home, ["--recover"])
        self.assertEqual(code, 0, output)
        expected = dict(start)
        del expected[CONFIG]
        self.assertEqual(snapshot(home), expected)

    def test_signals_during_apply_roll_back(self):
        for name in ("SIGTERM", "SIGHUP"):
            with self.subTest(name):
                home = replace_home(self.tmp)
                before = snapshot(home)
                handlers = {number: signal.getsignal(number)
                            for number in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)}
                with mock.patch.object(tool, "verify_installed", side_effect=lambda plan:
                                       os.kill(os.getpid(), getattr(signal, name))):
                    code, output = run_tool(home, self.argv("--replace"))
                self.assertEqual(code, 1, output)
                self.assertEqual(snapshot(home), before)
                self.assertFalse((home / STATE / "journal.json").exists())
                self.assertEqual(handlers, {number: signal.getsignal(number)
                                            for number in handlers})

    def test_a_held_lock_refuses_before_touching_the_journal(self):
        home, _ = self.killed()
        journal = (home / STATE / "journal.json").read_bytes()
        before = snapshot(home)
        descriptor = os.open(home / STATE / "lock", os.O_RDWR | os.O_CREAT, 0o600)
        self.addCleanup(os.close, descriptor)
        fcntl_flock(descriptor)
        for argv in (["--recover"], self.argv("--replace")):
            code, output = run_tool(home, argv)
            self.assertEqual(code, 1, output)
            self.assertIn("another setup run is active", output)
            self.assertEqual((home / STATE / "journal.json").read_bytes(), journal)
            self.assertEqual(snapshot(home), before)

    def test_cleanup_failure_after_commit_still_succeeds(self):
        home = replace_home(self.tmp)

        def hook(name, args):
            if name == "unlink" and str(args[0]).endswith("journal.json"):
                raise OSError("injected")

        code, output = run_tool(home, self.argv("--replace"), hook=hook)
        self.assertEqual(code, 0, output)
        self.assertIn("Warning", output)
        self.assertEqual(snapshot(home), installed_snapshot(self.tmp, replace_home, self.argv("--replace")))
        code, output = run_tool(home, ["--recover"])
        self.assertEqual(code, 0, output)
        self.assertFalse((home / STATE / "journal.json").exists())


def fcntl_flock(descriptor):
    import fcntl
    fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)


class CraftedJournalTests(RecoverySandbox):
    TX = "20260101T000000Z-0123abcd"

    def journal_for(self, home, **entry_edit):
        temp = home / CORES / f".impartialkid_libretro.so.ik-setup-{self.TX}.tmp"
        item = {"target": str(home / CORE), "existed": False, "mode": 0o644,
                "old_sha256": None, "new_sha256": sha256(CORE_BYTES), "backup": None,
                "temp": str(temp), "created_dirs": []}
        item.update(entry_edit)
        return {"version": 1, "transaction": self.TX, "status": "applying",
                "replace": False, "entries": [item]}

    def write(self, home, journal):
        directory = home / STATE
        directory.mkdir(parents=True, exist_ok=True)
        data = journal if isinstance(journal, bytes) else json.dumps(journal).encode()
        (directory / "journal.json").write_bytes(data)

    def test_a_well_formed_journal_is_recovered(self):
        self.write(self.home, self.journal_for(self.home))
        put(self.home, CORE, CORE_BYTES)
        code, output = run_tool(self.home, ["--recover"])
        self.assertEqual(code, 0, output)
        self.assertFalse((self.home / CORE).exists())
        self.assertFalse((self.home / STATE / "journal.json").exists())

    def test_crafted_journals_modify_nothing(self):
        victim = put(self.tmp, "outside/victim.txt", b"owner data")
        outside_dir = self.tmp / "outside" / "empty"
        outside_dir.mkdir()
        backups_dir = self.home / STATE / "backups" / self.TX
        home = self.home
        cases = {
            "target outside": dict(target=str(victim),
                                   new_sha256=sha256(victim.read_bytes()),
                                   temp=str(victim.parent / f".victim.txt.ik-setup-{self.TX}.tmp")),
            "relative target": dict(target="impartialkid_libretro.so"),
            "target with parent steps": dict(target=str(home / CORES / ".." / "cores" / "impartialkid_libretro.so")),
            "temp is another file": dict(temp=str(victim)),
            "temp in another directory": dict(temp=str(victim.parent / f".impartialkid_libretro.so.ik-setup-{self.TX}.tmp")),
            "temp without the transaction": dict(temp=str(home / CORES / ".impartialkid_libretro.so.tmp")),
            "backup outside": dict(existed=True, old_sha256=sha256(victim.read_bytes()),
                                   backup=str(victim)),
            "backup in a subdirectory": dict(backup=str(backups_dir / "x" / "core")),
            "created directory elsewhere": dict(created_dirs=[str(outside_dir)]),
            "created directory not an ancestor": dict(created_dirs=[str(home / "ES-DE")]),
        }
        for label, edit in cases.items():
            with self.subTest(label):
                self.write(home, self.journal_for(home, **edit))
                before, journal = snapshot(home), (home / STATE / "journal.json").read_bytes()
                outside = sorted(path.name for path in (self.tmp / "outside").rglob("*"))
                for argv in (["--recover"], self.argv()):
                    code, output = run_tool(home, argv)
                    self.assertEqual(code, 3, output)
                    self.assertEqual(victim.read_bytes(), b"owner data")
                    self.assertTrue(outside_dir.is_dir())
                    self.assertEqual(sorted(path.name for path in (self.tmp / "outside").rglob("*")),
                                     outside)
                    self.assertEqual((home / STATE / "journal.json").read_bytes(), journal)
                    self.assertEqual(snapshot(home), before)

    def test_unusable_journals_modify_nothing(self):
        wrong = self.journal_for(self.home)
        cases = {
            "not json": b"{not json",
            "not utf-8": b"\xff\xfe",
            "not an object": b"[]",
            "empty": b"",
            "version": {**wrong, "version": 2},
            "transaction": {**wrong, "transaction": "../../etc"},
            "status": {**wrong, "status": "other"},
            "entries": {**wrong, "entries": "x"},
            "entry field": {**wrong, "entries": [{"target": str(self.home / CORE)}]},
        }
        for label, content in cases.items():
            with self.subTest(label):
                self.write(self.home, content)
                before = snapshot(self.home)
                code, output = run_tool(self.home, ["--recover"])
                self.assertEqual(code, 3, output)
                self.assertIn("journal", output)
                self.assertEqual(snapshot(self.home), before)
                self.assertTrue((self.home / STATE / "journal.json").is_file())


class FaultSweepTests(RecoverySandbox):
    """A failure or a kill at every mutating call ends in one of two whole states."""
    BOUND = 200

    def targets(self, home):
        return {"core": home / CORE, "systems": home / SYSTEMS_XML}

    def digests(self, home):
        return {name: sha256(path.read_bytes()) if path.is_file() else None
                for name, path in self.targets(home).items()}

    def replaced(self, home, start):
        now = self.digests(home)
        return {name for name in now if now[name] != start[name]}

    def state_listing(self, home):
        """Everything setup keeps in its state directory, except the lock file."""
        root = home / STATE
        return sorted(path.relative_to(root).as_posix() for path in root.rglob("*")
                      if path.relative_to(root).as_posix() != "lock") if root.exists() else []

    def leftovers(self, home, restored):
        """State that must not outlive a finished run: orphans, journals, temporary files.

        Only backups kept for the owner after an installed --replace run may remain."""
        allowed = re.compile(r"backups(/\d{8}T\d{6}Z-[0-9a-f]{8}(/(core|systems))?)?")
        empty = home / STATE / "backups"  # the container may stay once it holds nothing
        return [name for name in self.state_listing(home)
                if not (name == "backups" and not any(empty.iterdir()))
                and (restored or not allowed.fullmatch(name))]

    def sweep_failures(self, make, extra):
        """Raise OSError at call N for each N. Returns mismatching N and replaced targets."""
        argv = self.argv(*extra)
        installed = installed_snapshot(self.tmp, make, argv)
        mismatches, seen = [], set()
        for number in range(1, self.BOUND + 1):
            home = make(self.tmp)
            start, digests = snapshot(home), self.digests(home)
            calls = [0]

            def hook(name, args):
                calls[0] += 1
                if calls[0] == number:
                    seen.update(self.replaced(home, digests))
                    raise OSError("injected failure")

            code, output = run_tool(home, argv, hook=hook)
            after = snapshot(home)
            if calls[0] < number:
                self.assertEqual((code, after), (0, installed), output)
                return mismatches, seen
            if not ((code != 0 and after == start) or (code == 0 and after == installed)):
                mismatches.append(number)
                continue
            if self.leftovers(home, after == start):
                # A journal kept after a finished run is cleaned by the next run.
                code, output = run_tool(home, ["--recover"])
                if code != 0 or snapshot(home) != after or self.leftovers(home, after == start):
                    mismatches.append(number)
        self.fail(f"the sweep reached its bound of {self.BOUND} calls")

    def sweep_kills(self, make, extra):
        """SIGKILL before call N, then --recover. Returns mismatching N and replaced targets."""
        argv = self.argv(*extra)
        installed = installed_snapshot(self.tmp, make, argv)
        mismatches, seen = [], set()
        for number in range(1, self.BOUND + 1):
            home = make(self.tmp)
            start, digests = snapshot(home), self.digests(home)
            code, output, calls = drive(home, argv, kill_at=number)
            if code != -signal.SIGKILL:
                self.assertEqual((code, snapshot(home)), (0, installed), output)
                return mismatches, seen
            seen.update(self.replaced(home, digests))
            code, output = run_tool(home, ["--recover"])
            after = snapshot(home)
            if code != 0 or after not in (start, installed) \
                    or self.leftovers(home, after == start):
                mismatches.append(number)
                continue
            state = self.state_listing(home)
            code, output = run_tool(home, ["--recover"])
            if (code, "Nothing to recover." in output, snapshot(home), self.state_listing(home)) \
                    != (0, True, after, state):
                mismatches.append(number)
        self.fail(f"the sweep reached its bound of {self.BOUND} calls")

    def assert_clean(self, result):
        mismatches, seen = result
        self.assertEqual(mismatches, [])
        self.assertEqual(seen, {"core", "systems"})

    def test_failure_at_every_call_leaves_a_whole_state_on_a_clean_tree(self):
        self.assert_clean(self.sweep_failures(clean_home, ()))

    def test_failure_at_every_call_leaves_a_whole_state_when_replacing(self):
        self.assert_clean(self.sweep_failures(replace_home, ("--replace",)))

    def test_kill_at_every_call_recovers_to_a_whole_state_on_a_clean_tree(self):
        self.assert_clean(self.sweep_kills(clean_home, ()))

    def test_kill_at_every_call_recovers_to_a_whole_state_when_replacing(self):
        self.assert_clean(self.sweep_kills(replace_home, ("--replace",)))

    def test_killing_recovery_itself_still_ends_in_the_starting_tree(self):
        for make, extra in ((clean_home, ()), (replace_home, ("--replace",))):
            with self.subTest(make.__name__):
                home, start = self.killed(make, extra)
                saved = self.tmp / ("saved-" + make.__name__)
                shutil.copytree(home, saved, symlinks=True)
                for number in range(1, self.BOUND + 1):
                    shutil.rmtree(home)
                    shutil.copytree(saved, home, symlinks=True)
                    code, output, _ = drive(home, ["--recover"], kill_at=number)
                    if code != -signal.SIGKILL:
                        self.assertEqual(code, 0, output)
                        self.assertEqual(snapshot(home), start)
                        break
                    code, output = run_tool(home, ["--recover"])
                    self.assertEqual(code, 0, output)
                    self.assertEqual(snapshot(home), start, number)
                else:
                    self.fail("recovery sweep reached its bound")

    def test_the_sweeps_detect_state_left_behind(self):
        """Mutation check: an orphaned backup directory must show up as a mismatch."""
        original = tool.rollback

        def leaky(state_dir):
            result = original(state_dir)
            if result == "restored":
                (state_dir / "backups" / "20260101T000000Z-0123abcd").mkdir(parents=True)
            return result

        with mock.patch.object(tool, "rollback", leaky):
            mismatches, _ = self.sweep_kills(replace_home, ("--replace",))
        self.assertTrue(mismatches, "leftover state must be caught")

    def test_the_sweeps_detect_a_broken_restore(self):
        with mock.patch.object(tool, "restore_backup", lambda entry: None):
            mismatches, _ = self.sweep_failures(replace_home, ("--replace",))
        self.assertTrue(mismatches, "a restore that does nothing must be caught")

    def test_failure_after_the_commit_record_keeps_the_installation(self):
        """Regression: a failure once the journal said committed was rolled forward as a failure."""
        home = replace_home(self.tmp)
        committed = first_call(profile(replace_home(self.tmp), self.argv("--replace")),
                               lambda state: state["status"] == "committed")
        calls = [0]

        def hook(name, args):
            calls[0] += 1
            if calls[0] == committed:
                raise OSError("injected failure")

        code, output = run_tool(home, self.argv("--replace"), hook=hook)
        self.assertEqual(code, 0, output)
        self.assertIn("installed", output.lower())
        self.assertEqual(snapshot(home),
                         installed_snapshot(self.tmp, replace_home, self.argv("--replace")))


def cmake_members():
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    start = text.index('CMAKE_SYSTEM_NAME STREQUAL "Linux"')
    block = text[start:text.index("\nendif()", start)]
    members = set()
    for call in re.findall(r"install\((.*?)\)\s*(?=install\(|$)", block, re.S):
        if "linux-candidate" not in call:
            continue
        destination = re.search(r"DESTINATION\s+(\S+)", call)[1]
        if call.lstrip().startswith("TARGETS impartialkid_libretro"):
            members.add("lib/impartialkid_libretro.so")
            continue
        names = call.split("DESTINATION")[0].split()[1:]
        members.update(name.rsplit("/", 1)[-1] if destination == "." else
                       f"{destination}/{name.rsplit('/', 1)[-1]}" for name in names)
    return members


def workflow_members():
    text = (ROOT / ".github" / "workflows" / "public-history.yml").read_text(encoding="utf-8")
    payload = re.search(r"expected_payload='([^']*)'", text)
    listed = re.findall(r'"\$root_name/([^"]+)"', text)
    return {line.strip() for line in payload[1].splitlines() if line.strip()}, set(listed)


def checker_literals():
    text = (ROOT / "tools" / "check-linux-candidate.sh").read_text(encoding="utf-8")
    prefix = '{root_name}/'
    expected = re.search(r"\nexpected = \{(.*?)\n\}", text, re.S)[1]
    limits = re.search(r"\nsize_limits = \{(.*?)\n\}", text, re.S)[1]
    names = {item.split(prefix, 1)[1] for item in re.findall(r'f"[^"]+"', expected)
             for item in [item.strip('f"')]}
    sizes = {}
    for line in limits.splitlines():
        match = re.search(r'f"\{root_name\}/([^"]+)":\s*(.+?),?$', line.strip())
        if match:
            sizes[match[1]] = eval(match[2], {"__builtins__": {}})
    return names, sizes


class PackagingTests(Sandbox):
    def test_every_member_list_names_the_same_nine(self):
        wanted = set(tool.ARCHIVE_MEMBERS)
        self.assertEqual(len(wanted), 9)
        built = cmake_members()
        self.assertTrue(built, "no linux-candidate installs found")
        self.assertEqual(built | {"manifest.json"}, wanted)
        payload, listed = workflow_members()
        self.assertTrue(payload and listed, "no workflow member lists found")
        self.assertEqual(payload | {"manifest.json"}, wanted)
        self.assertEqual(listed, wanted)
        names, sizes = checker_literals()
        self.assertTrue(names and sizes, "no checker literals found")
        self.assertEqual(names, wanted)
        self.assertEqual(set(sizes), wanted)

    def test_checker_size_limits_equal_the_tool_limits(self):
        _, sizes = checker_literals()
        self.assertEqual(sizes, dict(tool.ARCHIVE_MEMBERS))

    def extracted_tool(self):
        archive, digest = make_candidate(self.tmp)
        target = self.tmp / "elsewhere"
        target.mkdir()
        with tarfile.open(archive) as bundle:
            data = bundle.extractfile(f"{ARCHIVE_ROOT}/tools/setup-steam-deck.py").read()
        copy = target / "setup-steam-deck.py"
        copy.write_bytes(data)
        return copy, archive, digest

    def test_extracted_copy_answers_help_alone(self):
        copy, _, _ = self.extracted_tool()
        done = subprocess.run([sys.executable, "-B", str(copy), "--help"], cwd=copy.parent,
                              capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        for option in ("--sha256", "--replace", "--recover"):
            self.assertIn(option, done.stdout)

    def test_extracted_copy_installs_its_own_candidate(self):
        copy, archive, digest = self.extracted_tool()
        code, output, _ = drive(self.home, [archive, "--sha256", digest], tool_path=copy)
        self.assertEqual(code, 0, output)
        self.assertEqual(sha256((self.home / CORE).read_bytes()), sha256(CORE_BYTES))
        self.assertEqual(len(ET.parse(self.home / SYSTEMS_XML).getroot().findall("system")), 1)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--driver"]:
        sys.exit(driver(json.loads(sys.argv[2])))
    unittest.main()
