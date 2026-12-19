#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Render the Channel F replay-evidence claims from committed data.

The counts and the per-title table are generated from three inputs:

* ``catalog/channel_f_catalog.json`` supplies the admitted identity count.
* ``catalog/replay-batch-1.json`` supplies the boot-checked titles and bounds.
* ``catalog/owner-batch-1.json`` supplies the owner-verified runs and dates.

The same region is written into ``README.md`` and ``docs/channel-f-ntsc.md``.
Admitted, boot-checked and owner-verified are published separately; there is no
blended supported, playable or work total. Only an owner-verified row is
playable.

The tool is Python standard library only and emits no clock, host name,
absolute path or media byte. ``--check`` renders in memory and compares bytes.

Exit status: 0 pass, 1 refusal, 2 usage.
"""

import argparse
import importlib.util
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

DEFAULT_CATALOG = ROOT / "catalog" / "channel_f_catalog.json"
DEFAULT_MANIFEST = ROOT / "catalog" / "replay-batch-1.json"
DEFAULT_OWNER = ROOT / "catalog" / "owner-batch-1.json"
DEFAULT_README = ROOT / "README.md"
DEFAULT_DOCS = ROOT / "docs" / "channel-f-ntsc.md"

BEGIN_MARKER = "<!-- BEGIN GENERATED: channel-f-replay-evidence -->"
END_MARKER = "<!-- END GENERATED: channel-f-replay-evidence -->"

KEY_PATTERN = re.compile(r"[a-z0-9-]+")
CRC_PATTERN = re.compile(r"[0-9a-f]{8}")


class Refusal(Exception):
    """The committed data or a generated artifact cannot be trusted."""


class UsageError(Exception):
    pass


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise UsageError(message)


def load_manifest_tool():
    name = "replay_manifest"
    path = Path(__file__).resolve().with_name("replay_manifest.py")
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module  # register BEFORE exec_module
    spec.loader.exec_module(module)
    return module


MANIFEST = load_manifest_tool()


def escape_cell(text):
    if not isinstance(text, str):
        raise Refusal(f"{text!r}: evidence cell text must be a string")
    # A rendered value must never carry a marker pair or an HTML comment that
    # could open, close or hide the generated region.
    if (BEGIN_MARKER in text or END_MARKER in text
            or "<!--" in text or "-->" in text):
        raise Refusal(
            f"{text!r}: refusing to emit generated-region marker or comment text")
    return (
        text.replace("\\", "\\\\")
        .replace("|", "\\|")
        .replace("`", "\\`")
        .replace("\r", " ")
        .replace("\n", " ")
        .strip()
    )


def safe_key(key):
    """Re-check a title key before interpolating it into the table."""
    if not isinstance(key, str) or not KEY_PATTERN.fullmatch(key):
        raise Refusal(f"{key!r}: refusing to emit an unsafe title key")
    return key


def boot_label(title):
    """Label a boot-checked row without ever calling it playable."""
    if title["bounds"]["status"] == "structural":
        return "structural-only"
    calibration = title.get("calibration") or {}
    source = calibration.get("source")
    if source == "observed":
        digest = calibration.get("core_sha256")
        if not isinstance(digest, str) or len(digest) < 8:
            raise Refusal(f"{title['key']}: observed calibration has no build digest")
        return f"calibrated (build {digest[:8]})"
    if source == "recorded-evidence":
        return "boot-checked (recorded evidence)"
    raise Refusal(f"{title['key']}: calibrated row has no recognised calibration source")


def owner_label(run):
    """Label an owner run, or ``not yet`` when the batch is pending."""
    if run is None:
        return "not yet"
    result = run["result"]
    date = run["date"]
    if result == "verified":
        if run.get("checkpoint_reached") is not True:
            raise Refusal(
                f"{run.get('key', 'owner')}: a verified run must have checkpoint_reached true")
        return f"verified {date}"
    if result == "failed":
        return f"failed {date}"
    return f"not reached {date}"


def render_region(catalog, batch, owner):
    """Render the generated evidence body, with no blended total."""
    claims = MANIFEST.compute_claims(catalog, batch, owner)
    batch_id = batch.get("batch") if isinstance(batch, dict) else None
    if not isinstance(batch_id, str) or not KEY_PATTERN.fullmatch(batch_id):
        raise Refusal(f"{batch_id!r}: refusing to emit an unsafe batch id")
    batch_name = batch_id.replace("-", " ")
    lines = [
        f"Admitted: {claims['admitted_count']} standard ROM-only identities.",
        f"Boot-checked: {claims['boot_checked_count']} titles in {batch_name}.",
    ]
    if claims["structural_count"]:
        lines.append(f"Structural-only: {claims['structural_count']} titles.")
    digest = claims["build_digest"]
    if digest is None:
        lines.append(
            f"Owner-verified: {claims['owner_verified_count']} titles "
            f"({batch_name} pending).")
    else:
        lines.append(
            f"Owner-verified: {claims['owner_verified_count']} titles "
            f"for build {digest[:8]}.")
    lines.extend([
        "",
        "| Title | Length | CRC-32 | Admitted | Boot-checked | Owner-verified |",
        "|---|---:|---:|---|---|---|",
    ])
    titles = {row["key"]: row for row in batch["titles"]}
    runs = {run["key"]: run for run in (owner.get("runs") or [])}
    for row in claims["rows"]:
        key = safe_key(row["key"])
        title = titles[key]
        crc = row["crc32"]
        if not isinstance(crc, str) or not CRC_PATTERN.fullmatch(crc):
            raise Refusal(f"{key}: CRC-32 must be eight lowercase hex digits")
        admitted = "yes" if row["admitted"] else "no"
        lines.append(
            f"| {escape_cell(row['label'])} (`{key}`) | {row['size']} | `{crc}` | "
            f"{admitted} | {escape_cell(boot_label(title))} | "
            f"{escape_cell(owner_label(runs.get(key)))} |"
        )
    body = "\n".join(lines)
    if BEGIN_MARKER in body or END_MARKER in body:
        raise Refusal("refusing to emit a generated region that contains a marker")
    return body


def replace_region(text, body, begin=BEGIN_MARKER, end=END_MARKER):
    """Replace only the content between one replay-evidence marker pair."""
    if text.count(begin) != 1 or text.count(end) != 1:
        raise Refusal("file is missing exactly one replay-evidence region")
    start = text.index(begin) + len(begin)
    stop = text.index(end)
    if stop < start:
        raise Refusal("replay-evidence region markers are out of order")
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
        raise Refusal(f"{path}: differs only in line endings or a trailing newline")
    line, expected_line, actual_line = difference
    raise Refusal(
        f"{path} differs at line {line}: expected {expected_line!r}, "
        f"observed {actual_line!r}")


def build_parser():
    parser = Parser(description=__doc__.split("\n\n")[0], add_help=True)
    parser.add_argument("--catalog", type=Path, default=DEFAULT_CATALOG)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--owner", type=Path, default=DEFAULT_OWNER)
    parser.add_argument("--readme", type=Path, default=DEFAULT_README)
    parser.add_argument("--docs", type=Path, default=DEFAULT_DOCS)
    parser.add_argument(
        "--check",
        action="store_true",
        help="write nothing and exit 1 on the first differing line",
    )
    return parser


def main(argv=None):
    try:
        options = build_parser().parse_args(sys.argv[1:] if argv is None else argv)
        catalog = load_catalog(options.catalog)
        batch = MANIFEST.load_batch(options.manifest, options.catalog)
        owner = MANIFEST.load_owner(options.owner)
        MANIFEST.validate_owner(owner, batch)
        body = render_region(catalog, batch, owner)
        readme_text = replace_region(read_exact(options.readme, "utf-8"), body)
        docs_text = replace_region(read_exact(options.docs, "utf-8"), body)
        if options.check:
            compare(options.readme, readme_text, "utf-8")
            compare(options.docs, docs_text, "utf-8")
            return 0
        write_exact(options.readme, readme_text, "utf-8")
        write_exact(options.docs, docs_text, "utf-8")
        return 0
    except UsageError as error:
        print(f"usage: {error}", file=sys.stderr)
        return 2
    except (Refusal, MANIFEST.Refusal) as error:
        print(f"refused: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
