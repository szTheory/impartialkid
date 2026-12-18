#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Install a verified Impartialkid candidate into RetroArch Flatpak and ES-DE.

Everything is checked before anything is written. The tool never prompts and
never creates, copies or changes firmware, frontend settings, saves or states.
"""

from __future__ import annotations

import argparse
import contextlib
import datetime
import fcntl
import glob
import hashlib
import io
import json
import os
import re
import shutil
import signal
import stat
import sys
import tarfile
import threading
import xml.etree.ElementTree as ElementTree
import xml.parsers.expat
import zlib
from dataclasses import dataclass
from pathlib import Path

ARCHIVE_ROOT = "impartialkid-linux-x86_64"
ARCHIVE_MEMBERS = {
    "LICENSE": 1024 * 1024,
    "THIRD-PARTY-NOTICES/libretro.h": 2 * 1024 * 1024,
    "docs/channel-f-ntsc.md": 2 * 1024 * 1024,
    "docs/es-de-channelf.xml": 128 * 1024,
    "docs/steam-deck.md": 2 * 1024 * 1024,
    "lib/impartialkid_libretro.info": 4 * 1024,
    "lib/impartialkid_libretro.so": 16 * 1024 * 1024,
    "manifest.json": 64 * 1024,
    "tools/setup-steam-deck.py": 256 * 1024,
}
ARCHIVE_LIMIT = 64 * 1024 * 1024
EXPANDED_LIMIT = 32 * 1024 * 1024
TEXT_LIMIT = 4 * 1024 * 1024
CORE_NAME = "impartialkid_libretro.so"
INFO_NAME = "impartialkid_libretro.info"
CORE_LIBRARY_NAME = "Impartialkid Channel F"
FLATPAK_APP = "org.libretro.RetroArch"
SYSTEM_FLATPAK_EXPORTS = Path("/var/lib/flatpak/exports/bin")
FIRMWARE_NAMES = ("sl31253.rom", "sl31254.rom")
FIRMWARE_CRC32 = (0x04694ed9, 0x9c047ba3)


class Refusal(Exception):
    """A preflight finding that stops setup before anything is written."""


class SetupFailed(Exception):
    """A failure after writing began."""


class Interrupted(BaseException):
    """SIGTERM or SIGHUP arrived; derived from BaseException so no handler swallows it."""


class IncompleteRollback(Exception):
    """Recovery stopped with evidence kept; problems are (target, backup, reason) rows."""

    def __init__(self, summary, problems=()):
        super().__init__(summary)
        self.problems = list(problems)


@dataclass(frozen=True)
class Candidate:
    core: bytes
    core_sha256: str
    info: bytes
    template: bytes


@dataclass(frozen=True)
class RetroArchDirs:
    config: Path
    cores: Path
    system: Path


@dataclass(frozen=True)
class FindRules:
    """A custom RETROARCH definition; None keeps the bundled rule."""
    emulator: tuple[tuple[str, ...], tuple[str, ...]] | None
    cores: tuple[str, ...] | None


@dataclass(frozen=True)
class Launch:
    emulator: Path
    core_dirs: tuple[Path, ...]


@dataclass(frozen=True)
class Change:
    target: Path
    data: bytes
    mode: int
    old_sha256: str | None
    kind: str


@dataclass(frozen=True)
class Plan:
    candidate: Candidate
    home: Path
    environ: dict
    replace: bool
    changes: tuple[Change, ...]
    appdata: Path
    core_path: Path
    systems_path: Path
    command: str


def digest(data):
    return hashlib.sha256(data).hexdigest()


def read_bounded(path, limit):
    """Read a regular file, refusing anything else or anything oversized."""
    if not path.is_file():
        raise Refusal(f"not a regular file: {path}")
    with open(path, "rb") as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise Refusal(f"file is larger than {limit} bytes: {path}")
    return data


def file_digest(path):
    return digest(read_bounded(path, ARCHIVE_LIMIT))


# Candidate archive

def read_members(data):
    """Return the archive members in memory after checking each one."""
    expected = {f"{ARCHIVE_ROOT}/{name}": limit for name, limit in ARCHIVE_MEMBERS.items()}
    contents = {}
    total = 0
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as bundle:
        for member in bundle:
            name = member.name
            if len(contents) >= len(expected):
                raise Refusal(f"archive holds more than {len(expected)} members")
            if (not name or name.startswith("/") or "\\" in name
                    or any(part in ("", ".", "..") for part in name.split("/"))
                    or re.match(r"^[A-Za-z]:", name)):
                raise Refusal(f"unsafe archive member path: {name!r}")
            if name in contents:
                raise Refusal(f"duplicate archive member: {name}")
            if name not in expected:
                raise Refusal(f"unexpected archive member: {name}")
            if member.type not in (tarfile.REGTYPE, tarfile.AREGTYPE):
                raise Refusal(f"archive member is not a regular file: {name}")
            if member.pax_headers:
                raise Refusal(f"extended tar metadata on archive member: {name}")
            if member.mode & 0o7000:
                raise Refusal(f"setuid, setgid or sticky mode on archive member: {name}")
            if member.size < 0 or member.size > expected[name]:
                raise Refusal(f"archive member exceeds its size bound: {name}")
            total += member.size
            if total > EXPANDED_LIMIT:
                raise Refusal("archive contents exceed the expanded size bound")
            with bundle.extractfile(member) as source:
                contents[name] = source.read()
            if len(contents[name]) != member.size:
                raise Refusal(f"archive member is truncated: {name}")
    missing = sorted(set(expected) - set(contents))
    if missing:
        raise Refusal(f"archive is missing members: {', '.join(missing)}")
    return {name.removeprefix(ARCHIVE_ROOT + "/"): body for name, body in contents.items()}


def check_manifest(raw, archive_name, core_sha256):
    def require(condition, what):
        if not condition:
            raise Refusal(f"candidate manifest {what} in {archive_name}")

    manifest = json.loads(raw.decode("utf-8"))
    require(isinstance(manifest, dict), "is not a JSON object")
    require(manifest.get("schema") == "impartialkid-linux-candidate-v1", "schema is unexpected")
    commit = str(manifest.get("source_commit", ""))
    require(re.fullmatch(r"[0-9a-fA-F]{40}|[0-9a-fA-F]{64}", commit), "source commit is invalid")
    for key in ("workflow", "run_id", "run_attempt", "archive_name"):
        require(str(manifest.get(key, "")).strip(), f"is missing {key}")
    run, attempt = str(manifest["run_id"]), str(manifest["run_attempt"])
    require(run.isdigit() and attempt.isdigit(), "run identity is not numeric")
    require(manifest["archive_name"] == archive_name,
            f"names {manifest['archive_name']!r}; keep the original file name of the download,")
    require(archive_name == f"{ARCHIVE_ROOT}-{commit[:12]}-run{run}-attempt{attempt}.tar.gz",
            "archive name is not tied to its source commit and run attempt")
    require(manifest.get("artifact_name") == archive_name.removesuffix(".tar.gz"),
            "artifact name does not match the archive")
    runner = manifest.get("runner")
    require(isinstance(runner, dict), "runner record is not a JSON object")
    require(runner.get("image") == "ubuntu-22.04" and runner.get("machine") == "x86_64"
            and str(runner.get("distribution", "")).startswith("Ubuntu 22.04")
            and str(runner.get("architecture", "")).lower() in ("x64", "x86_64"),
            "runner is not Ubuntu 22.04 x86_64")
    core = manifest.get("core")
    require(isinstance(core, dict), "core record is not a JSON object")
    require(core.get("path") == "lib/impartialkid_libretro.so", "core path is unexpected")
    require(str(core.get("sha256", "")).lower() == core_sha256,
            "core SHA-256 does not match the core member")


def load_candidate(archive_path, expected_sha256):
    path = Path(archive_path)
    data = read_bounded(path, ARCHIVE_LIMIT)
    actual = digest(data)
    if actual != expected_sha256.lower():
        raise Refusal(f"archive SHA-256 mismatch for {path}: "
                      f"expected {expected_sha256.lower()}, found {actual}")
    try:
        members = read_members(data)
        core = members["lib/impartialkid_libretro.so"]
        core_sha256 = digest(core)
        info = members["lib/impartialkid_libretro.info"]
        if b'savestate_features = "serialized"' not in info:
            raise Refusal("core info does not claim serialized save states")
        check_manifest(members["manifest.json"], path.name, core_sha256)
    except (tarfile.TarError, OSError, EOFError, zlib.error, ValueError, RecursionError) as error:
        raise Refusal(f"archive {path} cannot be decoded: {error}") from error
    return Candidate(core, core_sha256, info, members["docs/es-de-channelf.xml"])


def parse_xml(data, path):
    """Parse XML without accepting a DOCTYPE and therefore any entity."""
    def refuse_doctype(*_):
        raise Refusal(f"DOCTYPE is not accepted in {path}")

    parser = xml.parsers.expat.ParserCreate()
    parser.StartDoctypeDeclHandler = refuse_doctype
    try:
        parser.Parse(data, True)
        return ElementTree.fromstring(data)
    except (xml.parsers.expat.ExpatError, ElementTree.ParseError, ValueError, LookupError) as error:
        raise Refusal(f"malformed XML in {path}: {error}") from error


def template_command(template):
    root = parse_xml(template, "the archive member docs/es-de-channelf.xml")
    systems = root.findall("system")
    if (root.tag != "systemList" or len(systems) != 1
            or (systems[0].findtext("name") or "").strip() != "channelf"
            or len(systems[0].findall("command")) != 1):
        raise Refusal("the archive's ES-DE template is not one channelf system with one command")
    return (systems[0].findtext("command") or "").strip()


# The Channel F entry in ES-DE's custom systems file

TAG = re.compile(rb"""<[^>"']*(?:(?:"[^"]*"|'[^']*')[^>"']*)*>""")


def not_edited(path):
    return (f"{path} may carry loadExclusive outside the list or be malformed; "
            "setup does not edit it")


def scan_systems(data, path):
    """Return the byte span of each system directly under systemList and the list itself."""
    if len(data) > TEXT_LIMIT:
        raise Refusal(f"{path} is larger than {TEXT_LIMIT} bytes")
    try:
        data.decode("utf-8")
    except UnicodeDecodeError:
        raise Refusal(f"{path} is not valid UTF-8") from None
    parser = xml.parsers.expat.ParserCreate()
    stack, systems, found = [], [], {}

    def refuse_doctype(*_):
        raise Refusal(f"DOCTYPE is not accepted in {path}")

    def declaration(_version, encoding, _standalone):
        if encoding and encoding.upper().replace("_", "-") not in ("UTF-8", "UTF8"):
            raise Refusal(f"{path} declares the encoding {encoding}; only UTF-8 is accepted")

    def start(tag, _attributes):
        if not stack and tag != "systemList":
            raise Refusal(f"the root of {path} is {tag}, not systemList; {not_edited(path)}")
        index = parser.CurrentByteIndex
        if not stack:
            found["start"] = index
        if [name for name, _ in stack] == ["systemList"] and tag == "system":
            systems.append([index, None])
        stack.append((tag, index))

    def end(tag):
        index = parser.CurrentByteIndex
        _, opened = stack.pop()
        # An empty-element tag ends where its end event is reported.
        empty = TAG.match(data, opened).group().endswith(b"/>")
        finish = index if empty else data.index(b">", index) + 1
        if [name for name, _ in stack] == ["systemList"] and tag == "system":
            systems[-1][1] = finish
        if not stack:
            found["close"] = None if empty else index
            found["end"] = finish

    parser.StartDoctypeDeclHandler = refuse_doctype
    parser.XmlDeclHandler = declaration
    parser.StartElementHandler, parser.EndElementHandler = start, end
    try:
        parser.Parse(data, True)
    except xml.parsers.expat.ExpatError as error:
        raise Refusal(f"{path} could not be parsed ({error}); {not_edited(path)}") from error
    return [tuple(span) for span in systems], found


def system_spans(data):
    """The byte spans of the system elements under systemList, and the list's own offsets."""
    return scan_systems(data, "the ES-DE systems data")


def system_name(data, span, path):
    try:
        element = ElementTree.fromstring(data[span[0]:span[1]])
    except ElementTree.ParseError as error:
        raise Refusal(f"a system element in {path} cannot be read: {error}") from error
    return (element.findtext("name") or "").strip()


def canonical(element):
    """Tags, attributes, stripped text and child order; comments never count."""
    return (element.tag, tuple(sorted(element.attrib.items())), (element.text or "").strip(),
            tuple(canonical(child) for child in element))


def describe_commands(element):
    commands = [f"{command.get('label') or '(no label)'}: {(command.text or '').strip()}"
                for command in element.findall("command")]
    return "; ".join(commands) or "no command"


def plan_channelf_entry(existing, template, replace, path="the ES-DE systems file"):
    """The new bytes for the custom systems file, or None when nothing needs writing."""
    template_spans, _ = scan_systems(template, "the archive's ES-DE template")
    named = [span for span in template_spans
             if system_name(template, span, "the archive's ES-DE template") == "channelf"]
    if len(named) != 1:
        raise Refusal("the archive's ES-DE template is not one channelf system")
    wanted = bytes(template[named[0][0]:named[0][1]])
    wanted_form = canonical(ElementTree.fromstring(wanted))
    if existing is None:
        return template

    spans, root = scan_systems(existing, path)
    names = [system_name(existing, span, path) for span in spans]
    matches = [span for span, name in zip(spans, names) if name == "channelf"]
    if len(matches) > 1:
        raise Refusal(f"{path} has {len(matches)} channelf entries; setup does not choose between them")
    eol = b"\r\n" if b"\r\n" in existing else b"\n"
    element = wanted.replace(b"\r\n", b"\n").replace(b"\n", eol)

    if matches:
        found = ElementTree.fromstring(existing[matches[0][0]:matches[0][1]])
        if canonical(found) == wanted_form:
            return None
        if not replace:
            raise Refusal(f"{path} already has a different channelf entry ({describe_commands(found)}); "
                          "use --replace to keep the originals in a backup and install this one")
        result = existing[:matches[0][0]] + element + existing[matches[0][1]:]
    else:
        if root["close"] is None:
            tag = existing[root["start"]:root["end"]]
            opening = tag[:-2].rstrip() + b">"
            result = (existing[:root["start"]] + opening + eol + b"  " + element + eol
                      + b"</systemList>" + existing[root["end"]:])
        else:
            lead = b"" if existing[:root["close"]].endswith(b"\n") else eol
            result = (existing[:root["close"]] + lead + b"  " + element + eol
                      + existing[root["close"]:])

    # Prove the edit before anything is written.
    new_spans, _ = scan_systems(result, path)
    new_names = [system_name(result, span, path) for span in new_spans]
    channelf = [span for span, name in zip(new_spans, new_names) if name == "channelf"]
    others = [result[span[0]:span[1]] for span, name in zip(new_spans, new_names)
              if name != "channelf"]
    before = [existing[span[0]:span[1]] for span, name in zip(spans, names)
              if name != "channelf"]
    if (len(channelf) != 1
            or canonical(ElementTree.fromstring(result[channelf[0][0]:channelf[0][1]])) != wanted_form
            or others != before):
        raise Refusal(f"the edit to {path} did not pass its own check; nothing was written")
    return result


# Destinations

def expand_home(value, home):
    return str(home) + value[1:] if value == "~" or value.startswith("~/") else value


def checked_directory(key, value, where, home):
    """A frontend directory value setup can use without guessing."""
    if value == "":
        raise Refusal(f"{key} is empty in {where}")
    if value == "default":
        raise Refusal(f"{key} is 'default' in {where}; set a directory")
    if value.startswith(":"):
        raise Refusal(f"{key} starts with ':' in {where}; that is inside RetroArch's application")
    value = expand_home(value, home)
    if value == "/app" or value.startswith("/app/"):
        raise Refusal(f"{key} points inside the Flatpak sandbox ({value}) in {where}")
    if not value.startswith("/"):
        raise Refusal(f"{key} is relative ({value}) in {where}")
    return Path(value)


def parse_config(path):
    quoted_keys = ("libretro_directory", "system_directory")
    keys = quoted_keys + ("systemfiles_in_content_dir", "rgui_config_directory")
    values = {}
    for line in read_bounded(path, TEXT_LIMIT).decode("utf-8-sig").splitlines():
        text = line.strip()
        if text.startswith("#include"):
            raise Refusal(f"{path} uses #include, which setup does not follow")
        key, separator, rest = text.partition("=")
        key, rest = key.strip(), rest.strip()
        if not separator or key not in keys:
            continue
        quoted = re.fullmatch(r'"([^"]*)"', rest)
        if quoted is None and key in quoted_keys:
            raise Refusal(f"{key} is not in the quoted form key = \"value\" in {path}")
        value = quoted[1] if quoted else rest
        if values.setdefault(key, value) != value:
            raise Refusal(f"{key} is set to different values in {path}")
    return values


def check_overrides(base, path):
    """Core overrides must not redirect the directories setup relies on."""
    folder = base / CORE_LIBRARY_NAME
    for directory, _, names in os.walk(folder):
        for name in sorted(names):
            override = Path(directory) / name
            if not name.lower().endswith(".cfg"):
                continue
            text = read_bounded(override, TEXT_LIMIT).decode("utf-8-sig")
            if re.search(r"^\s*(#include|system_directory\s*=|libretro_directory\s*="
                         r"|systemfiles_in_content_dir\s*=)", text, re.MULTILINE):
                raise Refusal(f"the override {override} sets a directory or includes "
                              f"another file; remove that line (configuration {path})")


def read_retroarch_config(home):
    config = home / ".var" / "app" / FLATPAK_APP / "config" / "retroarch" / "retroarch.cfg"
    if not config.is_file():
        raise Refusal(f"no RetroArch Flatpak configuration at {config}; "
                      "start RetroArch once and quit it")
    values = parse_config(config)
    if values.get("systemfiles_in_content_dir", "").lower() == "true":
        raise Refusal(f"systemfiles_in_content_dir is true in {config}; "
                      "the firmware would be searched beside each cartridge")
    directories = []
    for key in ("libretro_directory", "system_directory"):
        if key not in values:
            raise Refusal(f"{key} is not set in {config}")
        directory = checked_directory(key, values[key], config, home)
        if not directory.is_dir():
            raise Refusal(f"{key} is not an existing directory: {directory} (from {config})")
        directories.append(directory)
    configured = values.get("rgui_config_directory", "")
    if configured not in ("", "default"):
        overrides = checked_directory("rgui_config_directory", configured, config, home)
    else:
        overrides = config.parent / "config"
    check_overrides(overrides, config)
    return RetroArchDirs(config, *directories)


def find_esde_appdata(home, environ):
    configured = environ.get("ESDE_APPDATA_DIR")
    appdata = Path(configured) if configured else home / "ES-DE"
    if not (appdata / "settings" / "es_settings.xml").is_file():
        if not configured and (home / ".emulationstation").is_dir():
            raise Refusal(f"only the older layout {home / '.emulationstation'} exists; "
                          f"this setup supports the ES-DE application directory {appdata}")
        raise Refusal(f"no ES-DE application directory with settings/es_settings.xml at "
                      f"{appdata}; start ES-DE once and quit it")
    return appdata


def read_find_rules(appdata, home):
    """The custom RETROARCH rules ES-DE reads before its bundled ones."""
    path = appdata / "custom_systems" / "es_find_rules.xml"
    if not os.path.lexists(path):
        return FindRules(None, None)
    root = parse_xml(read_bounded(path, 1024 * 1024), path)
    if root.tag != "ruleList":
        raise Refusal(f"the root of {path} must be ruleList")

    def entries(element, *kinds):
        found = []
        for kind in kinds:
            for rule in element.findall("rule"):
                if rule.get("type") != kind:
                    continue
                for entry in rule.findall("entry"):
                    value = (entry.text or "").strip()
                    if "%" in value or (kind != "systempath"
                                        and not expand_home(value, home).startswith("/")):
                        raise Refusal(f"the {kind} entry {value!r} in {path} "
                                      "is not supported")
                    found.append(expand_home(value, home))
        return tuple(found)

    def first(tag):
        return next((element for element in root.findall(tag)
                     if element.get("name") == "RETROARCH"), None)

    emulator, core = first("emulator"), first("core")
    return FindRules(
        None if emulator is None else (entries(emulator, "systempath"),
                                       entries(emulator, "staticpath")),
        None if core is None else entries(core, "corepath"))


def resolve_launch(home, path_env, custom_rules):
    """Apply the ES-DE Linux RETROARCH rules, or the custom ones: first match wins."""
    custom_rules = custom_rules or FindRules(None, None)
    system_export = SYSTEM_FLATPAK_EXPORTS / FLATPAK_APP
    user_export = home / ".local/share/flatpak/exports/bin" / FLATPAK_APP
    if custom_rules.emulator is None:
        names = ("retroarch", FLATPAK_APP)
        statics = [os.path.join(glob.escape(str(home / folder)), "RetroArch-Linux*.AppImage")
                   for folder in ("Applications", "AppImages", ".local/share/applications",
                                  ".local/bin", "bin")]
        statics += [str(system_export), str(user_export)]
    else:
        names, statics = custom_rules.emulator

    exports = [export for export in (system_export, user_export) if export.exists()]
    if len(exports) != 1:
        found = ", ".join(map(str, exports)) or "none"
        raise Refusal("expected exactly one RetroArch Flatpak export at "
                      f"{system_export} or {user_export}; found {found}")
    emulator = None
    for name in names:
        emulator = emulator or shutil.which(name, path=path_env)
    for pattern in statics:
        emulator = emulator or next((match for match in sorted(glob.glob(pattern))
                                     if os.path.exists(match)), None)
    if emulator is None:
        raise Refusal("ES-DE's find rules found no RetroArch; "
                      f"the Flatpak export is {exports[0]}")
    if not os.path.samefile(emulator, exports[0]):
        raise Refusal(f"ES-DE would launch {emulator} instead of the RetroArch Flatpak "
                      f"{exports[0]}")

    if custom_rules.cores is not None:
        return Launch(Path(emulator), tuple(Path(entry) for entry in custom_rules.cores))
    appimage_config = "RetroArch-Linux-x86_64.AppImage.home/.config/retroarch/cores"
    core_dirs = [
        home / ".config/retroarch/cores",
        home / ".config/retroarch/libretro",
        *(home / folder / appimage_config for folder in
          ("Applications", ".local/share/applications", ".local/bin", "bin")),
        home / ".var/app" / FLATPAK_APP / "config/retroarch/cores",
        home / "snap/retroarch/common/.config/retroarch/cores",
        home / "snap/retroarch/current/.config/retroarch/cores",
        Path("/usr/lib/x86_64-linux-gnu/libretro"),
        Path("/usr/lib64/libretro"),
        Path("/usr/lib/libretro"),
        Path("/run/current-system/sw/lib/retroarch/cores"),
        home / ".nix-profile/lib/retroarch/cores",
    ]
    return Launch(Path(emulator), tuple(core_dirs))


def launched_core_dir(launch, configured, core_sha256):
    """The directory ES-DE takes the core from once it is in the configured one."""
    target = os.path.realpath(configured)
    searched = [os.path.realpath(directory) for directory in launch.core_dirs]
    if target not in searched:
        raise Refusal(f"ES-DE does not search the RetroArch core directory {configured}")
    first = None
    for directory in launch.core_dirs[:searched.index(target)]:
        core = directory / CORE_NAME
        if not core.exists():
            continue
        if file_digest(core) != core_sha256:
            raise Refusal(f"ES-DE would launch a different core first: {core}")
        first = first or directory
    return first or configured


def check_firmware(system_dir):
    """Describe every firmware problem in the pair, using the core's own wording."""
    problems = []
    for slot, name in enumerate(FIRMWARE_NAMES):
        label = f"PSU {slot + 1} {name}"
        path = system_dir / name
        if not os.path.lexists(path):
            problems.append(label + " is missing from the system directory")
            continue
        try:
            if not path.is_file():
                raise OSError("not a regular file")
            with open(path, "rb") as stream:
                data = stream.read(1025)
        except OSError:
            problems.append(label + " could not be read")
            continue
        if len(data) < 1024:
            problems.append(label + " is shorter than 1024 bytes")
        elif len(data) > 1024:
            problems.append(label + " has extra bytes")
        elif zlib.crc32(data) != FIRMWARE_CRC32[slot]:
            problems.append(label + " identity mismatch; provide the documented 1 KiB firmware")
    return problems


# Preflight and apply

def preflight(candidate, home, environ, replace):
    """Check every destination without writing and return what would change."""
    retroarch = read_retroarch_config(home)
    problems = check_firmware(retroarch.system)
    if problems:
        raise Refusal(f"firmware problems in {retroarch.system}: " + "; ".join(problems))
    appdata = find_esde_appdata(home, environ)
    launch = resolve_launch(home, environ.get("PATH", ""), read_find_rules(appdata, home))
    core_dir = launched_core_dir(launch, retroarch.cores, candidate.core_sha256)
    core_path = retroarch.cores / CORE_NAME
    info_path = retroarch.cores / INFO_NAME
    systems_path = appdata / "custom_systems" / "es_systems.xml"

    for target in (core_path, info_path, systems_path):
        if os.path.lexists(target.parent) and not target.parent.is_dir():
            raise Refusal(f"not a directory: {target.parent}")
        if os.path.lexists(target) and not stat.S_ISREG(os.lstat(target).st_mode):
            raise Refusal(f"destination is a symbolic link or not a regular file: {target}")

    changes = []
    if not os.path.lexists(core_path):
        changes.append(Change(core_path, candidate.core, 0o644, None, "core"))
    else:
        found = file_digest(core_path)
        if found != candidate.core_sha256:
            if not replace:
                raise Refusal(f"a different core is installed at {core_path} (SHA-256 {found}); "
                              "use --replace to keep it in a backup and install this one")
            changes.append(Change(core_path, candidate.core,
                                  stat.S_IMODE(os.lstat(core_path).st_mode), found, "core"))
    if not os.path.lexists(info_path):
        changes.append(Change(info_path, candidate.info, 0o644, None, "core-info"))
    else:
        found = file_digest(info_path)
        if found != digest(candidate.info):
            changes.append(Change(info_path, candidate.info,
                                  stat.S_IMODE(os.lstat(info_path).st_mode), found,
                                  "core-info"))
    existing = (read_bounded(systems_path, TEXT_LIMIT)
                if os.path.lexists(systems_path) else None)
    edited = plan_channelf_entry(existing, candidate.template, replace, str(systems_path))
    if edited is not None:
        changes.append(Change(
            systems_path, edited,
            0o644 if existing is None else stat.S_IMODE(os.lstat(systems_path).st_mode),
            None if existing is None else digest(existing), "systems"))
    changes = tuple(changes)
    command = (template_command(candidate.template)
               .replace("%EMULATOR_RETROARCH%", str(launch.emulator))
               .replace("%CORE_RETROARCH%", str(core_dir)))
    return Plan(candidate, home, dict(environ), replace, changes, appdata,
                core_path, systems_path, command)


def sync_directory(path):
    descriptor = os.open(path, os.O_RDONLY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def replace_file(target, data, mode, temp):
    descriptor = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, mode)
    with os.fdopen(descriptor, "wb") as output:
        output.write(data)
        output.flush()
        os.fchmod(output.fileno(), mode)
        os.fsync(output.fileno())
    os.replace(temp, target)
    sync_directory(target.parent)


def missing_directories(directory):
    """Directories that must be created, outermost first."""
    missing = []
    while not os.path.lexists(directory):
        missing.append(directory)
        directory = directory.parent
    return missing[::-1]


def write_journal(state_dir, journal):
    temp = state_dir / "journal.json.tmp"
    if os.path.lexists(temp):
        os.unlink(temp)
    data = (json.dumps(journal, indent=1) + "\n").encode()
    replace_file(state_dir / "journal.json", data, 0o600, temp)


def take_backup(state_dir, transaction, change):
    """Copy the file about to be replaced, verify the copy and return its path."""
    directory = state_dir / "backups" / transaction
    for missing in missing_directories(directory):
        os.mkdir(missing, 0o700)
    data = read_bounded(change.target, ARCHIVE_LIMIT)
    if digest(data) != change.old_sha256:
        raise Refusal(f"{change.target} changed while setup was running")
    path = directory / change.kind
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "wb") as output:
        output.write(data)
        output.flush()
        os.fchmod(output.fileno(), change.mode)
        os.fsync(output.fileno())
    sync_directory(directory)
    if file_digest(path) != change.old_sha256:
        raise Refusal(f"the backup of {change.target} does not read back")
    return path


def restore_backup(entry):
    """Put the backed-up original back, verified, through the atomic replace."""
    backup = entry["backup"]
    if backup is None or not os.path.lexists(backup):
        raise Refusal(f"the backup of {entry['target']} is missing")
    data = read_bounded(Path(backup), ARCHIVE_LIMIT)
    if digest(data) != entry["old_sha256"]:
        raise Refusal(f"the backup {backup} was altered")
    replace_file(Path(entry["target"]), data, entry["mode"], Path(entry["temp"]))


TRANSACTION = re.compile(r"\d{8}T\d{6}Z-[0-9a-f]{8}")
HEX = re.compile(r"[0-9a-f]{64}")


def validate_journal(journal, state_dir):
    """Check every path in the journal against the shapes setup itself writes."""
    def bad(why):
        raise IncompleteRollback(f"the journal {state_dir / 'journal.json'} is not usable: {why}")

    if not isinstance(journal, dict) or journal.get("version") != 1:
        bad("unknown version")
    transaction = journal.get("transaction")
    if not isinstance(transaction, str) or not TRANSACTION.fullmatch(transaction):
        bad("bad transaction name")
    if journal.get("status") not in ("applying", "committed"):
        bad("bad status")
    entries = journal.get("entries")
    if not isinstance(entries, list):
        bad("entries is not a list")
    keys = {"target": str, "existed": bool, "mode": int, "old_sha256": (str, type(None)),
            "new_sha256": str, "backup": (str, type(None)), "temp": str, "created_dirs": list}
    backups = str(state_dir / "backups" / transaction)

    def absolute(value):
        return isinstance(value, str) and os.path.isabs(value) and os.path.normpath(value) == value

    for entry in entries:
        if not isinstance(entry, dict) or set(entry) != set(keys):
            bad("an entry has the wrong fields")
        for key, kind in keys.items():
            if not isinstance(entry[key], kind) or (key == "mode" and isinstance(entry[key], bool)):
                bad(f"{key} has the wrong type")
        target, temp, backup = entry["target"], entry["temp"], entry["backup"]
        if not absolute(target) or not (
                os.path.basename(target) in (CORE_NAME, INFO_NAME)
                or target.endswith("/custom_systems/es_systems.xml")):
            bad(f"target {target!r} is not one setup writes")
        if not 0 <= entry["mode"] <= 0o777:
            bad("bad mode")
        if (not absolute(temp) or os.path.dirname(temp) != os.path.dirname(target)
                or os.path.basename(temp)
                != f".{os.path.basename(target)}.ik-setup-{transaction}.tmp"):
            bad(f"temp file {temp!r} is not one setup writes")
        if backup is not None and (
                not absolute(backup) or os.path.dirname(backup) != backups
                or os.path.basename(backup) not in ("core", "core-info", "systems")):
            bad(f"backup {backup!r} is not in {backups}")
        for field in ("old_sha256", "new_sha256"):
            if entry[field] is not None and not HEX.fullmatch(entry[field]):
                bad(f"{field} is not a SHA-256")
        if entry["existed"] != (entry["old_sha256"] is not None):
            bad("existed and old_sha256 disagree")
        for directory in entry["created_dirs"]:
            if not absolute(directory) or not target.startswith(directory + "/"):
                bad(f"created directory {directory!r} does not hold {target}")
    return journal


def remove_transaction_backups(state_dir, transaction):
    directory = state_dir / "backups" / transaction
    if os.path.isdir(directory) and not os.path.islink(directory):
        for name in sorted(os.listdir(directory)):
            os.unlink(directory / name)
        os.rmdir(directory)


def settle(entry):
    """Undo one entry when the file is still exactly what setup wrote or left alone."""
    target = Path(entry["target"])
    if os.path.lexists(target):
        if not stat.S_ISREG(os.lstat(target).st_mode):
            raise Refusal(f"{target} is not a regular file")
        current = file_digest(target)
    else:
        current = None
    if current == entry["old_sha256"]:
        return
    if current == entry["new_sha256"]:
        if entry["existed"]:
            restore_backup(entry)
        else:
            os.unlink(target)
        return
    raise Refusal(f"{target} was changed after setup wrote it, so it was not overwritten")


def rollback(state_dir):
    """Undo or finish the journaled run. Safe to repeat. Returns what was done."""
    journal_path = state_dir / "journal.json"
    stale = state_dir / "journal.json.tmp"
    if not os.path.lexists(journal_path):
        if os.path.lexists(stale):
            os.unlink(stale)
        return None
    try:
        journal = validate_journal(
            json.loads(read_bounded(journal_path, TEXT_LIMIT).decode("utf-8")), state_dir)
    except (ValueError, RecursionError, Refusal, OSError) as error:
        raise IncompleteRollback(f"the journal {journal_path} cannot be read: {error}") from error
    try:
        if os.path.lexists(stale):
            os.unlink(stale)
    except OSError as error:
        raise IncompleteRollback(
            f"could not remove {stale} ({error}); the journal {journal_path} was kept",
            [(str(journal_path), None, str(error))]) from error
    committed = journal["status"] == "committed"
    problems = []
    for entry in reversed(journal["entries"]):
        try:
            if os.path.lexists(entry["temp"]):
                os.unlink(entry["temp"])
            if not committed:
                settle(entry)
        except (OSError, Refusal) as error:
            problems.append((entry["target"], entry["backup"], str(error)))
    backups = state_dir / "backups" / journal["transaction"]
    try:
        if not committed:
            for entry in reversed(journal["entries"]):
                for directory in reversed(entry["created_dirs"]):
                    if os.path.isdir(directory) and not os.path.islink(directory) \
                            and not os.listdir(directory):
                        os.rmdir(directory)
        if problems:
            raise IncompleteRollback(
                f"{len(problems)} file(s) could not be restored; "
                "the journal and backups were kept", problems)
        if not committed:
            remove_transaction_backups(state_dir, journal["transaction"])
        os.unlink(journal_path)
    except OSError as error:
        rows = problems or [(str(journal_path), str(backups), str(error))]
        raise IncompleteRollback(
            f"cleaning up after the restore failed ({error}); "
            f"the journal {journal_path} and the backups in {backups} were kept",
            rows) from error
    return "cleaned" if committed else "restored"


def verify_installed(plan):
    """Re-read what was written and resolve the launch a second time."""
    for change in plan.changes:
        if file_digest(change.target) != digest(change.data):
            raise Refusal(f"written file does not read back: {change.target}")
    launch = resolve_launch(plan.home, plan.environ.get("PATH", ""),
                            read_find_rules(plan.appdata, plan.home))
    cores = read_retroarch_config(plan.home).cores
    directory = launched_core_dir(launch, cores, plan.candidate.core_sha256)
    if file_digest(directory / CORE_NAME) != plan.candidate.core_sha256:
        raise Refusal("ES-DE would not launch the installed core")


def open_lock(state_dir, create):
    """Take the exclusive run lock, creating the state directory when asked."""
    if create:
        missing = missing_directories(state_dir)
        for directory in missing:
            os.mkdir(directory, 0o700 if directory == state_dir else 0o755)
        if missing:
            os.chmod(state_dir, 0o700)
    descriptor = os.open(state_dir / "lock", os.O_RDWR | os.O_CREAT, 0o600)
    try:
        fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        os.close(descriptor)
        raise Refusal(f"another setup run is active (lock in {state_dir})") from None
    return descriptor


SIGNALS = tuple(getattr(signal, name) for name in ("SIGINT", "SIGTERM", "SIGHUP")
                if hasattr(signal, name))


def raise_interrupted(number, _frame):
    raise Interrupted(signal.Signals(number).name)


@contextlib.contextmanager
def signal_handlers(handler, numbers):
    """Install handler for the signals, then put the previous handlers back."""
    if threading.current_thread() is not threading.main_thread():
        yield
        return
    previous = {number: signal.signal(number, handler) for number in numbers}
    try:
        yield
    finally:
        for number, old in previous.items():
            signal.signal(number, old)


def recover(state_dir):
    """Finish or undo an unfinished run; signals are ignored while it works."""
    with signal_handlers(signal.SIG_IGN, SIGNALS):
        return rollback(state_dir)


def apply_plan(plan, state_dir):
    """Write the planned changes under a journal; return the plan and kept backups.

    The caller holds the run lock."""
    if not plan.changes:
        return plan, []
    journal_path = state_dir / "journal.json"
    if os.path.lexists(journal_path):
        raise Refusal(f"an unfinished setup run left its journal at {journal_path}")
    plan = preflight(plan.candidate, plan.home, plan.environ, plan.replace)
    if not plan.changes:
        return plan, []
    transaction = (datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
                   + "-" + os.urandom(4).hex())
    journal = {"version": 1, "transaction": transaction, "status": "applying",
               "replace": plan.replace, "entries": []}
    kept = []
    try:
        # Journal the transaction before any backup exists, so a kill after the first
        # backup still leaves a journal that names (and recovery removes) its directory.
        write_journal(state_dir, journal)
        for change in plan.changes:
            target = change.target
            temp = target.parent / f".{target.name}.ik-setup-{transaction}.tmp"
            backup = None
            if change.old_sha256 is not None:
                backup = take_backup(state_dir, transaction, change)
                kept.append((target, backup))
            created = missing_directories(target.parent)
            journal["entries"].append({
                "target": str(target), "existed": change.old_sha256 is not None,
                "mode": change.mode, "old_sha256": change.old_sha256,
                "new_sha256": digest(change.data),
                "backup": None if backup is None else str(backup), "temp": str(temp),
                "created_dirs": [str(directory) for directory in created]})
            write_journal(state_dir, journal)
            for directory in created:
                os.mkdir(directory, 0o755)
                sync_directory(directory.parent)
            replace_file(target, change.data, change.mode, temp)
        verify_installed(plan)
        journal["status"] = "committed"
        write_journal(state_dir, journal)
    except BaseException as error:
        try:
            if recover(state_dir) == "cleaned":
                # The failure came after the commit record was written: the pair is whole.
                print(f"Warning: installed, but finishing up failed ({error}).", file=sys.stderr)
                return plan, kept
            with signal_handlers(signal.SIG_IGN, SIGNALS):
                remove_transaction_backups(state_dir, transaction)
        except IncompleteRollback:
            raise
        except BaseException as failure:
            raise IncompleteRollback(
                f"Setup failed ({error!r}) and restoring also failed ({failure!r}); "
                f"the journal is at {journal_path}") from failure
        raise SetupFailed(f"Setup failed ({error}); all changes were restored.") from error
    try:
        os.unlink(journal_path)
    except (OSError, Interrupted) as error:
        print(f"Warning: installed, but could not remove {journal_path}: {error}",
              file=sys.stderr)
    return plan, kept


# Command line

def sha256_argument(value):
    if not re.fullmatch(r"[0-9a-fA-F]{64}", value):
        raise argparse.ArgumentTypeError("expected 64 hexadecimal characters")
    return value


def parse_arguments(argv):
    parser = argparse.ArgumentParser(
        description="Install a verified Impartialkid candidate for ES-DE and RetroArch Flatpak.",
        epilog="Quit ES-DE and RetroArch first. Exit codes: 0 done, 1 refused or failed with "
               "everything restored, 2 usage, 3 recovery incomplete.")
    parser.add_argument("archive", metavar="ARCHIVE", nargs="?",
                        help="the downloaded .tar.gz, under its original name")
    parser.add_argument("--sha256", metavar="HEX", type=sha256_argument,
                        help="expected SHA-256 of the archive")
    parser.add_argument("--replace", action="store_true",
                        help="replace a competing core or Channel F entry, keeping backups")
    parser.add_argument("--recover", action="store_true",
                        help="finish or undo an interrupted setup run and stop")
    arguments = parser.parse_args(argv)
    if arguments.recover:
        if arguments.archive or arguments.sha256 or arguments.replace:
            parser.error("--recover cannot be combined with ARCHIVE, --sha256 or --replace")
    elif not arguments.archive or not arguments.sha256:
        parser.error("ARCHIVE and --sha256 are required unless --recover is given")
    return arguments


def run_setup(arguments, home):
    """Recover first, then install. Returns the lines to print and the kept backups."""
    state_dir = home / ".local" / "state" / "impartialkid-setup"
    lock = None
    try:
        if os.path.lexists(state_dir):
            lock = open_lock(state_dir, create=False)
            outcome = recover(state_dir)
            if outcome:
                print("Recovered an unfinished setup run."
                      if outcome == "restored" else "Cleaned up a finished setup run.")
        else:
            outcome = None
        if arguments.recover:
            if not outcome:
                print("Nothing to recover.")
            return None, []
        candidate = load_candidate(arguments.archive, arguments.sha256)
        plan = preflight(candidate, home, os.environ, arguments.replace)
        if not plan.changes:
            return plan, []
        if lock is None:
            lock = open_lock(state_dir, create=True)
        return apply_plan(plan, state_dir)
    finally:
        if lock is not None:
            os.close(lock)


def main(argv=None):
    try:
        arguments = parse_arguments(argv)
    except SystemExit as exit_request:
        return exit_request.code
    try:
        with signal_handlers(raise_interrupted, SIGNALS[1:]):
            if os.geteuid() == 0:
                raise Refusal("do not run setup as root; run it as the user who plays")
            plan, kept = run_setup(arguments, Path.home())
    except IncompleteRollback as error:
        print(f"Recovery is incomplete: {error}", file=sys.stderr)
        for target, backup, reason in error.problems:
            print(f"  target: {target}\n  backup: {backup or 'none'}\n  reason: {reason}",
                  file=sys.stderr)
        print("Nothing else was changed. Put the file you want in place (for example copy the "
              "backup over the target), then run this tool with --recover.", file=sys.stderr)
        return 3
    except (Refusal, OSError, UnicodeError) as error:
        print(f"Refused: {error}. Nothing was changed.", file=sys.stderr)
        return 1
    except SetupFailed as error:
        print(error, file=sys.stderr)
        return 1
    except Interrupted as error:
        print(f"Interrupted by {error}. Nothing was changed.", file=sys.stderr)
        return 1
    if plan is None:
        return 0
    if not plan.changes:
        print("Already installed.")
        print(f"Core SHA-256: {plan.candidate.core_sha256}")
        print(f"Launch command: {plan.command}")
        return 0
    print(f"Installed core: {plan.core_path}")
    print(f"Core SHA-256: {plan.candidate.core_sha256}")
    print(f"ES-DE custom systems: {plan.systems_path}")
    print(f"ES-DE application directory assumed: {plan.appdata}")
    print(f"Launch command: {plan.command}")
    for target, backup in kept:
        print(f"Backup of the original {target.name}: {backup}")
    print("Restart ES-DE to load the entry.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
