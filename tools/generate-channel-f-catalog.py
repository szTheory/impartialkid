#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the Channel F identity catalog and its derived artifacts.

The committed catalog at ``catalog/channel_f_catalog.json`` is the single source
of truth for cartridge identities. This tool is the only writer of the generated
C header and the generated identity region in ``docs/channel-f-ntsc.md``.

Three paths:

* ``--source-xml PATH`` is maintainer-only. It verifies the pinned SHA-256 of the
  MAME software list before parsing, then emits the committed catalog JSON.
* The default render path reads only the committed JSON and writes the C header
  and the docs region. It re-validates the JSON instead of trusting it.
* ``--check`` renders in memory and exits 1 with the first differing line, so CI
  fails on drift without writing anything.

The tool is Python standard library only, offline at build and test time, and
emits no timestamps, host names, private paths or ROM bytes.

Exit status: 0 pass, 1 refusal, 2 usage.
"""

import argparse
import hashlib
import json
import re
import sys
import xml.etree.ElementTree as ElementTree
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

SCHEMA = "impartialkid-channel-f-catalog-v1"
PINNED_REVISION = "954def46685cd0276671138fbd032036b1a771fb"
PINNED_XML_SHA256 = "6fda4db4867b1e52db394b5dfea6ccf1b96df6f1bd5dbd172003a8a33b0f0c7f"
PROVENANCE_URL = (
    "https://github.com/mamedev/mame/blob/"
    f"{PINNED_REVISION}/hash/channelf.xml"
)
LICENSE = "CC0-1.0"
ADMISSION_RULE = 'slot == "std"'

DEFAULT_CATALOG = ROOT / "catalog" / "channel_f_catalog.json"
DEFAULT_HEADER = ROOT / "src" / "host" / "libretro" / "channel_f_catalog.h"
DEFAULT_DOCS = ROOT / "docs" / "channel-f-ntsc.md"

BEGIN_MARKER = "<!-- BEGIN GENERATED: channel-f-identities -->"
END_MARKER = "<!-- END GENERATED: channel-f-identities -->"

BOARD_BY_SLOT = {
    "std": "rom_only",
    "maze": "ram",
    "hangman": "ram",
    "chess": "ram",
    "multi": "banked",
    "multi_old": "banked",
}

BOARD_CONSTANT = {
    "rom_only": "IK_CF_BOARD_ROM_ONLY",
    "ram": "IK_CF_BOARD_RAM",
    "banked": "IK_CF_BOARD_BANKED",
}

BOARD_LABEL = {
    "rom_only": "ROM-only",
    "ram": "RAM board",
    "banked": "banked board",
}

CRC_PATTERN = re.compile(r"[0-9a-f]{8}")
# MAME software-item identifiers are lowercase ASCII identifiers. The generated
# C header embeds the name inside a string literal and the docs embed it inside
# backticks, so the grammar is also the injection boundary for both artifacts.
NAME_PATTERN = re.compile(r"[a-z0-9_]+")
# The header renders the size as a `{size}u` literal; keep it inside the range
# an unsigned int literal can represent.
MAX_C_LITERAL_SIZE = 0xFFFFFFFF


class Refusal(Exception):
    """The catalog, source or generated artifact cannot be trusted."""


class UsageError(Exception):
    pass


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise UsageError(message)


def exclusion_reason(slot, board):
    """Return the reviewable reason a non-standard identity is refused."""
    if board == "ram":
        return f"RAM board ({slot} class)"
    if board == "banked":
        return f"banked board (MAME slot {slot})"
    return f"{board} board ({slot} class)"


def build_document(entries):
    return {
        "schema": SCHEMA,
        "source": {
            "name": "MAME hash/channelf.xml",
            "url": PROVENANCE_URL,
            "revision": PINNED_REVISION,
            "xml_sha256": PINNED_XML_SHA256,
            "license": LICENSE,
        },
        "admission_rule": ADMISSION_RULE,
        "entries": entries,
    }


def check_source(xml_path):
    """Read the pinned XML only when its SHA-256 matches the recorded constant."""
    try:
        data = xml_path.read_bytes()
    except OSError as error:
        raise Refusal(f"{xml_path}: cannot read pinned source XML ({error})") from error
    digest = hashlib.sha256(data).hexdigest()
    if digest != PINNED_XML_SHA256:
        raise Refusal(
            f"{xml_path}: SHA-256 {digest} does not match the pinned {PINNED_XML_SHA256}"
        )
    return data


def extract_entries(xml_bytes):
    """Extract one catalog entry per channelf_cart software item, sorted."""
    try:
        root = ElementTree.fromstring(xml_bytes)
    except ElementTree.ParseError as error:
        raise Refusal(f"pinned source XML is malformed: {error}") from error

    entries = []
    for software in root.iter("software"):
        name = software.get("name")
        parts = [
            part
            for part in software.findall("part")
            if part.get("interface") == "channelf_cart"
        ]
        if not parts:
            continue
        if name is None:
            raise Refusal("source XML has a channelf_cart software item with no name")
        if len(parts) != 1:
            raise Refusal(
                f"{name}: expected exactly one channelf_cart part, found {len(parts)}"
            )
        part = parts[0]
        features = {feature.get("name"): feature.get("value") for feature in part.findall("feature")}
        slot = features.get("slot")
        if slot is None:
            raise Refusal(f"{name}: missing slot feature")
        if slot not in BOARD_BY_SLOT:
            raise Refusal(f"{name}: unknown slot {slot!r}")
        roms = list(part.iter("rom"))
        if len(roms) != 1:
            raise Refusal(f"{name}: expected exactly one rom, found {len(roms)}")
        rom = roms[0]
        size_text = rom.get("size")
        crc_text = rom.get("crc")
        if size_text is None or not size_text.isdigit() or int(size_text) == 0:
            raise Refusal(f"{name}: missing, non-numeric or zero rom size {size_text!r}")
        if crc_text is None or not CRC_PATTERN.fullmatch(crc_text.lower()):
            raise Refusal(f"{name}: missing or malformed rom crc {crc_text!r}")
        size = int(size_text)
        crc32 = crc_text.lower()
        description = (software.findtext("description") or "").strip() or name
        admitted = slot == "std"
        board = BOARD_BY_SLOT[slot]
        entries.append(
            {
                "name": name,
                "description": description,
                "slot": slot,
                "size": size,
                "crc32": crc32,
                "admitted": admitted,
                "board": board,
                "exclusion_reason": None if admitted else exclusion_reason(slot, board),
            }
        )

    entries.sort(key=lambda entry: (entry["size"], int(entry["crc32"], 16)))
    return entries


def validate(document):
    """Re-validate a catalog document and return its entries."""
    if document.get("schema") != SCHEMA:
        raise Refusal(f"catalog schema is not {SCHEMA}")
    source = document.get("source")
    if not isinstance(source, dict):
        raise Refusal("catalog is missing its source provenance block")
    for key in ("name", "url", "revision", "xml_sha256", "license"):
        if not source.get(key):
            raise Refusal(f"catalog source is missing {key}")
    if document.get("admission_rule") != ADMISSION_RULE:
        raise Refusal(f"catalog admission_rule is not {ADMISSION_RULE}")

    entries = document.get("entries")
    if not isinstance(entries, list) or not entries:
        raise Refusal("catalog entries are empty")

    seen = {}
    admitted = []
    refused = []
    for entry in entries:
        if not isinstance(entry, dict):
            raise Refusal("catalog entry is not an object")
        name = entry.get("name")
        if not isinstance(name, str) or not name:
            raise Refusal("catalog entry is missing a name")
        for key in (
            "name",
            "description",
            "slot",
            "size",
            "crc32",
            "admitted",
            "board",
            "exclusion_reason",
        ):
            if key not in entry:
                raise Refusal(f"{name}: missing {key}")
        if not NAME_PATTERN.fullmatch(name):
            raise Refusal(
                f"{name!r}: catalog name must match [a-z0-9_]+ "
                "(lowercase MAME identifier)"
            )

        description = entry["description"]
        if not isinstance(description, str) or not description:
            raise Refusal(f"{name}: description must be a non-empty string")
        slot = entry["slot"]
        if not isinstance(slot, str) or slot not in BOARD_BY_SLOT:
            raise Refusal(f"{name}: unknown slot {slot!r}")
        if entry["board"] != BOARD_BY_SLOT[slot]:
            raise Refusal(
                f"{name}: board {entry['board']!r} does not match slot {slot!r}"
            )
        size = entry["size"]
        if isinstance(size, bool) or not isinstance(size, int) or size <= 0:
            raise Refusal(f"{name}: size must be a positive integer")
        if size > MAX_C_LITERAL_SIZE:
            raise Refusal(
                f"{name}: size {size} does not fit the generated C literal"
            )
        crc_text = entry["crc32"]
        if not isinstance(crc_text, str) or not CRC_PATTERN.fullmatch(crc_text):
            raise Refusal(f"{name}: crc32 must be a lowercase 8-hex string")
        if not isinstance(entry["admitted"], bool):
            raise Refusal(f"{name}: admitted must be a boolean")
        if entry["admitted"] != (slot == "std"):
            raise Refusal(f"{name}: admitted must equal slot == std")
        reason = entry["exclusion_reason"]
        if reason is not None and not isinstance(reason, str):
            raise Refusal(f"{name}: exclusion_reason must be a string or null")
        if entry["admitted"] and reason is not None:
            raise Refusal(f"{name}: admitted entry has an exclusion reason")
        if not entry["admitted"] and (not isinstance(reason, str) or not reason):
            raise Refusal(f"{name}: refused entry has no exclusion reason")

        key = (size, int(crc_text, 16))
        if key in seen:
            raise Refusal(
                f"{name}: duplicate (size, crc32) {size}/{crc_text} also in {seen[key]}"
            )
        seen[key] = name
        (admitted if entry["admitted"] else refused).append(entry)

    # The renderer emits one fixed-size array per group. An empty group would
    # render a zero-length array that the project's -Werror build rejects, so
    # refuse here instead of writing an uncompilable header.
    if not admitted:
        raise Refusal("catalog has no admitted standard ROM-only entries")
    if not refused:
        raise Refusal("catalog has no non-standard entries")

    admitted_keys = {(entry["size"], int(entry["crc32"], 16)) for entry in admitted}
    for entry in refused:
        if (entry["size"], int(entry["crc32"], 16)) in admitted_keys:
            raise Refusal(
                f"{entry['name']}: admitted and non-admitted identity sets overlap"
            )
    return entries


def safe_name(entry):
    """Re-check a catalog name before interpolating it into an artifact."""
    name = entry.get("name")
    if not isinstance(name, str) or not NAME_PATTERN.fullmatch(name):
        raise Refusal(f"{name!r}: refusing to emit an unsafe catalog name")
    return name


def render_identity_row(entry):
    """Render one C table row, re-checking the name at the sink."""
    return (
        f'    {{{entry["size"]}u, UINT32_C(0x{entry["crc32"]}), '
        f'"{safe_name(entry)}", {BOARD_CONSTANT[entry["board"]]}}},'
    )


def render_header(entries):
    standard = [entry for entry in entries if entry["admitted"]]
    nonstandard = [entry for entry in entries if not entry["admitted"]]
    total = len(entries)

    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* GENERATED by tools/generate-channel-f-catalog.py - do not edit by hand.",
        f" * Source: MAME hash/channelf.xml @ {PINNED_REVISION} ({LICENSE})",
        " * Catalog: catalog/channel_f_catalog.json",
        f" * {total} identities: {len(standard)} standard ROM-only, {len(nonstandard)} non-standard. */",
        "#ifndef IMPARTIALKID_CHANNEL_F_IDENTITY_TYPES",
        '#error "include channel_f_media.h; the generated catalog carries data only"',
        "#endif",
        '#include "impartialkid/machine.h"',
        "",
        f"#define IK_CF_STANDARD_CART_COUNT {len(standard)}u",
        f"#define IK_CF_NONSTANDARD_CART_COUNT {len(nonstandard)}u",
        "",
        "static const ik_cf_identity ik_cf_standard_carts[] = {",
    ]
    lines.extend(render_identity_row(entry) for entry in standard)
    lines.append("};")
    lines.append("")
    lines.append("static const ik_cf_identity ik_cf_nonstandard_carts[] = {")
    lines.extend(render_identity_row(entry) for entry in nonstandard)
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def escape_cell(text):
    if not isinstance(text, str):
        raise Refusal(f"{text!r}: catalog cell text must be a string")
    return (
        text.replace("\\", "\\\\")
        .replace("|", "\\|")
        .replace("`", "\\`")
        .replace("\r", " ")
        .replace("\n", " ")
        .strip()
    )


def render_docs_region(entries):
    standard = [entry for entry in entries if entry["admitted"]]
    nonstandard = [entry for entry in entries if not entry["admitted"]]

    lines = [
        "### Admitted standard ROM-only identities",
        "",
        "| Cartridge | Board | Length | CRC-32/ISO-HDLC | Policy |",
        "|---|---|---:|---:|---|",
    ]
    for entry in standard:
        lines.append(
            f"| {escape_cell(entry['description'])} (`{safe_name(entry)}`) | "
            f"{BOARD_LABEL[entry['board']]} | {entry['size']} | "
            f"`{entry['crc32']}` | admitted |"
        )
    lines.extend(
        [
            "",
            "### Refused non-standard identities",
            "",
            "| Cartridge | Board | Length | CRC-32/ISO-HDLC | Policy |",
            "|---|---|---:|---:|---|",
        ]
    )
    for entry in nonstandard:
        lines.append(
            f"| {escape_cell(entry['description'])} (`{safe_name(entry)}`) | "
            f"{BOARD_LABEL[entry['board']]} | {entry['size']} | "
            f"`{entry['crc32']}` | refused: {escape_cell(entry['exclusion_reason'])} |"
        )
    return "\n".join(lines)


def replace_region(text, body):
    """Replace only the content between the generated-region markers."""
    if text.count(BEGIN_MARKER) != 1 or text.count(END_MARKER) != 1:
        raise Refusal("docs is missing exactly one generated identity region")
    start = text.index(BEGIN_MARKER) + len(BEGIN_MARKER)
    stop = text.index(END_MARKER)
    if stop < start:
        raise Refusal("docs generated identity region markers are out of order")
    return text[:start] + "\n" + body + "\n" + text[stop:]


def read_exact(path, encoding):
    try:
        return path.read_bytes().decode(encoding)
    except OSError as error:
        raise Refusal(f"{path}: cannot read ({error})") from error
    except UnicodeDecodeError as error:
        raise Refusal(f"{path}: not valid {encoding} ({error})") from error


def write_exact(path, text, encoding):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding=encoding, newline="\n") as output:
        output.write(text)


def load_catalog(path):
    text = read_exact(path, "utf-8")
    try:
        document = json.loads(text)
    except json.JSONDecodeError as error:
        raise Refusal(f"{path}: malformed JSON ({error})") from error
    if not isinstance(document, dict):
        raise Refusal(f"{path}: catalog root is not an object")
    return document


def write_catalog(path, document):
    text = json.dumps(document, indent=2, sort_keys=True) + "\n"
    write_exact(path, text, "utf-8")


def render_docs(path, entries):
    return replace_region(read_exact(path, "utf-8"), render_docs_region(entries))


def first_difference(expected, actual):
    expected_lines = expected.splitlines()
    actual_lines = actual.splitlines()
    count = max(len(expected_lines), len(actual_lines))
    for index in range(count):
        expected_line = expected_lines[index] if index < len(expected_lines) else "<end of file>"
        actual_line = actual_lines[index] if index < len(actual_lines) else "<end of file>"
        if expected_line != actual_line:
            return index + 1, expected_line, actual_line
    return None


def compare(path, expected, encoding):
    actual = read_exact(path, encoding)
    if actual == expected:
        return
    difference = first_difference(expected, actual)
    if difference is None:
        raise Refusal(
            f"{path}: differs only in line endings or a trailing newline"
        )
    line, expected_line, actual_line = difference
    raise Refusal(
        f"{path} differs at line {line}: expected {expected_line!r}, observed {actual_line!r}"
    )


def build_parser():
    parser = Parser(description=__doc__.split("\n\n")[0], add_help=True)
    parser.add_argument(
        "--source-xml",
        type=Path,
        default=None,
        help="maintainer-only: pinned MAME channelf.xml to emit the catalog JSON",
    )
    parser.add_argument("--catalog", type=Path, default=DEFAULT_CATALOG)
    parser.add_argument("--header", type=Path, default=DEFAULT_HEADER)
    parser.add_argument("--docs", type=Path, default=DEFAULT_DOCS)
    parser.add_argument(
        "--check",
        action="store_true",
        help="write nothing and exit 1 on the first differing line",
    )
    return parser


def parse(argv):
    return build_parser().parse_args(argv)


def main(argv=None):
    try:
        options = parse(sys.argv[1:] if argv is None else argv)
        if options.source_xml is not None:
            xml_bytes = check_source(options.source_xml)
            entries = extract_entries(xml_bytes)
            document = build_document(entries)
            validate(document)
            write_catalog(options.catalog, document)
            return 0
        document = load_catalog(options.catalog)
        entries = validate(document)
        header_text = render_header(entries)
        docs_text = render_docs(options.docs, entries)
        if options.check:
            compare(options.header, header_text, "ascii")
            compare(options.docs, docs_text, "utf-8")
            return 0
        write_exact(options.header, header_text, "ascii")
        write_exact(options.docs, docs_text, "utf-8")
        return 0
    except UsageError as error:
        print(f"usage: {error}", file=sys.stderr)
        return 2
    except Refusal as error:
        print(f"refused: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
