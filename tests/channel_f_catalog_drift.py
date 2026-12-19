#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Prove the committed Channel F catalog, header and docs cannot drift.

This gate reads only the committed catalog and the generator. It renders the
header and the docs identity region into temporary directories, compares the
bytes, and runs the generator's ``--check`` mode against the committed tree.
It then injects a duplicate, a cross-set overlap, a removed row, a truncated
table and an empty entry list into scratch copies and requires each to fail.
Finally it checks the published prose counts, the Rat' Mal tuple and the absence
of a blended games-supported total.

Everything it writes lives under ``tempfile.TemporaryDirectory``. It never
writes the committed catalog, header or docs. It is Python standard library
only, uses no shell, fork, symlink or chmod, and is Windows-portable.

Exit status: 0 pass, 1 failure.
"""

import importlib.util
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
GENERATOR = ROOT / "tools" / "generate-channel-f-catalog.py"
CATALOG = ROOT / "catalog" / "channel_f_catalog.json"
HEADER = ROOT / "src" / "host" / "libretro" / "channel_f_catalog.h"
DOCS = ROOT / "docs" / "channel-f-ntsc.md"

SCHEMA = "impartialkid-channel-f-catalog-v1"
REVISION = "954def46685cd0276671138fbd032036b1a771fb"
XML_SHA256 = "6fda4db4867b1e52db394b5dfea6ccf1b96df6f1bd5dbd172003a8a33b0f0c7f"
LICENSE = "CC0-1.0"
ADMISSION_RULE = 'slot == "std"'

BEGIN_MARKER = "<!-- BEGIN GENERATED: channel-f-identities -->"
END_MARKER = "<!-- END GENERATED: channel-f-identities -->"
BEGIN_REPLAY_MARKER = "<!-- BEGIN GENERATED: channel-f-replay-evidence -->"
END_REPLAY_MARKER = "<!-- END GENERATED: channel-f-replay-evidence -->"

STALE_PHRASES = (
    "accepts four",
    "admits four",
    "three standard cartridges",
    "three-title",
    "three titles",
)
PROSE_FILES = (
    "README.md",
    "docs/steam-deck.md",
    "docs/maintainer-workflow.md",
    "docs/channel-f-ntsc.md",
)
BLENDED_FILES = PROSE_FILES + ("catalog/README.md",)

# A count presented as one supported, playable or working total. Each pattern
# requires an explicit numeric count, so prose that names the prohibition (for
# example ``catalog/README.md``) does not match.
BLENDED = (
    r"\b\d+\s+(?:games?|titles?)\s+(?:are\s+)?supported\b",
    r"\bsupports?\s+\d+\s+(?:games?|titles?)\b",
    r"\b\d+\s+(?:games?|titles?)\s+(?:are\s+)?playable\b",
    r"\b\d+\s+(?:games?|titles?)\s+work\b",
)

EVIDENCE_LINES = (
    "Admitted: 35 standard ROM-only identities.",
    "Boot-checked: 4 titles in batch 1.",
    "Owner-verified: ",
    "| Title |",
    "| Length |",
    "| CRC-32 |",
    "| Admitted |",
    "| Boot-checked |",
    "| Owner-verified |",
)


def blended_match(text):
    """True when a text presents a blended supported/playable/work total."""
    return any(re.search(pattern, text) for pattern in BLENDED)


def evidence_faults(name, text):
    """Return the faults in one file's replay-evidence region."""
    if text.count(BEGIN_REPLAY_MARKER) != 1 or text.count(END_REPLAY_MARKER) != 1:
        return [f"{name}: expected exactly one replay-evidence marker pair"]
    region = text.split(BEGIN_REPLAY_MARKER)[1].split(END_REPLAY_MARKER)[0]
    faults = [f"{name}: missing {expected!r}" for expected in EVIDENCE_LINES
              if expected not in region]
    if blended_match(region):
        faults.append(f"{name}: blended total in the replay-evidence region")
    return faults


def load_tool(filename, name):
    """Load a hyphenated tool by path, registering it before execution."""
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / filename)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


GENERATOR_MODULE = load_tool(
    "generate-channel-f-catalog.py", "generate_channel_f_catalog_under_test"
)


def run_generator(*args):
    """Run the generator with an explicit, no-shell argument list."""
    return subprocess.run(
        [sys.executable, "-B", str(GENERATOR), *map(str, args)],
        cwd=str(ROOT),
        capture_output=True,
        text=True,
        timeout=120,
    )


def read_catalog():
    return json.loads(CATALOG.read_text(encoding="utf-8"))


def write_catalog(path, document):
    path.write_text(
        json.dumps(document, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )


def render(catalog_path, directory):
    """Render a catalog into a scratch directory and return the artifacts."""
    directory = Path(directory)
    docs = directory / "channel-f-ntsc.md"
    shutil.copyfile(DOCS, docs)
    header = directory / "channel_f_catalog.h"
    completed = run_generator(
        "--catalog", catalog_path, "--header", header, "--docs", docs
    )
    return completed, header, docs


class CatalogDriftTest(unittest.TestCase):
    def test_provenance_and_counts(self):
        document = read_catalog()
        self.assertEqual(document["schema"], SCHEMA, "catalog schema")
        source = document["source"]
        self.assertEqual(source["revision"], REVISION, "catalog revision")
        self.assertEqual(source["xml_sha256"], XML_SHA256, "catalog XML SHA-256")
        self.assertEqual(source["license"], LICENSE, "catalog license")
        self.assertEqual(
            document["admission_rule"], ADMISSION_RULE, "catalog admission rule"
        )

        # The generator's own constants must match the pinned values.
        self.assertEqual(GENERATOR_MODULE.SCHEMA, SCHEMA, "generator schema")
        self.assertEqual(GENERATOR_MODULE.PINNED_REVISION, REVISION, "generator revision")
        self.assertEqual(
            GENERATOR_MODULE.PINNED_XML_SHA256, XML_SHA256, "generator XML SHA-256"
        )

        entries = document["entries"]
        self.assertEqual(len(entries), 43, "catalog entry count")
        admitted = [entry for entry in entries if entry["admitted"]]
        refused = [entry for entry in entries if not entry["admitted"]]
        self.assertEqual(len(admitted), 35, "admitted identity count")
        self.assertEqual(len(refused), 8, "refused identity count")

        seen = set()
        for entry in entries:
            key = (entry["size"], int(entry["crc32"], 16))
            self.assertNotIn(key, seen, entry["name"])
            seen.add(key)
            self.assertEqual(
                entry["admitted"], entry["slot"] == "std", entry["name"]
            )

        ratmal = next(entry for entry in entries if entry["name"] == "ratmal")
        self.assertEqual(ratmal["size"], 3072, "ratmal size")
        self.assertEqual(ratmal["crc32"], "87752425", "ratmal CRC-32")
        self.assertEqual(ratmal["board"], "ram", "ratmal board")

    def test_regeneration_is_byte_identical(self):
        with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as first:
            with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as second:
                first_completed, first_header, first_docs = render(CATALOG, first)
                second_completed, second_header, second_docs = render(CATALOG, second)
                for label, completed in (
                    ("first render", first_completed),
                    ("second render", second_completed),
                ):
                    self.assertEqual(completed.returncode, 0, f"{label}: {completed.stderr}")
                self.assertEqual(
                    first_header.read_bytes(),
                    second_header.read_bytes(),
                    "two renders of the header differ",
                )
                self.assertEqual(
                    first_docs.read_bytes(),
                    second_docs.read_bytes(),
                    "two renders of the docs region differ",
                )
                self.assertEqual(
                    first_header.read_bytes(),
                    HEADER.read_bytes(),
                    "regenerated header differs from the committed header",
                )
                self.assertEqual(
                    first_docs.read_bytes(),
                    DOCS.read_bytes(),
                    "regenerated docs region differs from the committed docs",
                )

        checked = run_generator(
            "--catalog", CATALOG, "--header", HEADER, "--docs", DOCS, "--check"
        )
        self.assertEqual(checked.returncode, 0, f"--check: {checked.stderr}")

    def test_duplicate_fails_naming_the_entry(self):
        document = read_catalog()
        original = document["entries"][0]
        document["entries"].append(dict(original))
        with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as directory:
            scratch = Path(directory) / "channel_f_catalog.json"
            write_catalog(scratch, document)
            completed, _, _ = render(scratch, directory)
            self.assertEqual(completed.returncode, 1, completed.stderr)
            self.assertIn("duplicate", completed.stderr, original["name"])
            self.assertIn(original["name"], completed.stderr, original["name"])

    def test_cross_set_overlap_fails_naming_the_entry(self):
        document = read_catalog()
        admitted = next(entry for entry in document["entries"] if entry["admitted"])
        # A cross-set overlap repeats a (size, CRC-32) tuple, so the generator's
        # duplicate guard refuses it first. Assert the refusal still names the
        # offending catalog entry rather than a bare non-zero exit.
        overlap = dict(admitted)
        overlap.update(
            {
                "admitted": False,
                "slot": "maze",
                "board": "ram",
                "exclusion_reason": "RAM board (maze class)",
            }
        )
        document["entries"].append(overlap)
        with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as directory:
            scratch = Path(directory) / "channel_f_catalog.json"
            write_catalog(scratch, document)
            completed, _, _ = render(scratch, directory)
            self.assertEqual(completed.returncode, 1, completed.stderr)
            self.assertIn(overlap["name"], completed.stderr, overlap["name"])
            self.assertRegex(completed.stderr, "duplicate|overlap", overlap["name"])

    def test_removed_row_fails_regeneration(self):
        document = read_catalog()
        document["entries"] = document["entries"][1:]
        with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as directory:
            scratch = Path(directory) / "channel_f_catalog.json"
            write_catalog(scratch, document)
            rendered, header, docs = render(scratch, directory)
            self.assertEqual(rendered.returncode, 0, rendered.stderr)
            checked = run_generator(
                "--catalog", CATALOG, "--header", header, "--docs", docs, "--check"
            )
            self.assertEqual(checked.returncode, 1, checked.stderr)
            self.assertIn("differs at line", checked.stderr, "removed row")

    def test_truncated_table_fails_regeneration(self):
        with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as directory:
            rendered, header, docs = render(CATALOG, directory)
            self.assertEqual(rendered.returncode, 0, rendered.stderr)
            data = header.read_bytes()
            header.write_bytes(data[: len(data) // 2])
            checked = run_generator(
                "--catalog", CATALOG, "--header", header, "--docs", docs, "--check"
            )
            self.assertEqual(checked.returncode, 1, checked.stderr)
            self.assertIn("differs at line", checked.stderr, "truncated table")

    def test_empty_table_fails_generation(self):
        document = read_catalog()
        document["entries"] = []
        with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as directory:
            scratch = Path(directory) / "channel_f_catalog.json"
            write_catalog(scratch, document)
            completed, _, _ = render(scratch, directory)
            self.assertEqual(completed.returncode, 1, completed.stderr)
            self.assertIn("entries are empty", completed.stderr, "empty table")

    def test_injected_name_is_refused(self):
        document = read_catalog()
        document["entries"][0]["name"] = "evil\n#error injected\nstatic const int x"
        with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as directory:
            scratch = Path(directory) / "channel_f_catalog.json"
            write_catalog(scratch, document)
            completed, header, _ = render(scratch, directory)
            self.assertEqual(completed.returncode, 1, completed.stderr)
            self.assertIn("catalog name must match", completed.stderr, "injected name")
            self.assertIn("evil", completed.stderr, "injected name")
            self.assertFalse(
                header.exists(), "generator wrote a header for an injected name"
            )

    def test_line_ending_only_drift_is_refused(self):
        with tempfile.TemporaryDirectory(prefix="impartialkid-catalog-") as directory:
            rendered, header, docs = render(CATALOG, directory)
            self.assertEqual(rendered.returncode, 0, rendered.stderr)
            header.write_bytes(header.read_bytes().rstrip(b"\n"))
            checked = run_generator(
                "--catalog", CATALOG, "--header", header, "--docs", docs, "--check"
            )
            self.assertEqual(checked.returncode, 1, checked.stderr)
            self.assertIn(
                "differs only in line endings or a trailing newline",
                checked.stderr,
                "trailing newline drift",
            )

    def test_wrong_typed_fields_are_refused(self):
        cases = (
            ("slot", [], "unknown slot"),
            ("description", 123, "description must be a non-empty string"),
            ("exclusion_reason", [], "exclusion_reason must be a string or null"),
        )
        for field, value, message in cases:
            document = read_catalog()
            entry = next(entry for entry in document["entries"] if entry["admitted"])
            entry[field] = value
            with tempfile.TemporaryDirectory(
                prefix="impartialkid-catalog-"
            ) as directory:
                scratch = Path(directory) / "channel_f_catalog.json"
                write_catalog(scratch, document)
                completed, _, _ = render(scratch, directory)
                self.assertEqual(completed.returncode, 1, f"{field}: {completed.stderr}")
                self.assertIn(message, completed.stderr, field)
                self.assertIn(entry["name"], completed.stderr, field)

    def test_empty_admitted_or_nonstandard_group_is_refused(self):
        for keep_admitted, message in (
            (False, "no admitted standard ROM-only entries"),
            (True, "no non-standard entries"),
        ):
            document = read_catalog()
            document["entries"] = [
                entry
                for entry in document["entries"]
                if entry["admitted"] == keep_admitted
            ]
            with tempfile.TemporaryDirectory(
                prefix="impartialkid-catalog-"
            ) as directory:
                scratch = Path(directory) / "channel_f_catalog.json"
                write_catalog(scratch, document)
                completed, header, _ = render(scratch, directory)
                self.assertEqual(completed.returncode, 1, completed.stderr)
                self.assertIn(message, completed.stderr, message)
                self.assertFalse(
                    header.exists(), "generator wrote a header for an empty group"
                )

    def test_prose_counts_and_no_blended_total(self):
        texts = {
            name: (ROOT / name).read_text(encoding="utf-8") for name in PROSE_FILES
        }
        blended_texts = {
            name: (ROOT / name).read_text(encoding="utf-8") for name in BLENDED_FILES
        }
        self.assertIn(
            "35 standard ROM-only identities", texts["README.md"], "README.md"
        )
        # The prose must agree with the generated owner-verified count, so a
        # completed batch cannot be described as still pending.
        owner_count = re.search(r"Owner-verified: (\d+) titles", texts["README.md"])
        self.assertIsNotNone(owner_count, "README.md")
        self.assertIn(
            f"{owner_count.group(1)} owner-verified titles",
            texts["README.md"],
            "README.md prose disagrees with the generated owner-verified count",
        )
        self.assertIn(
            "35 standard ROM-only identities",
            texts["docs/steam-deck.md"],
            "docs/steam-deck.md",
        )
        self.assertIn(
            "replay set",
            texts["docs/maintainer-workflow.md"],
            "docs/maintainer-workflow.md",
        )
        for state in ("admitted", "boot-checked", "owner-verified"):
            self.assertIn(state, texts["README.md"].lower(), "README.md")

        for name, text in texts.items():
            for stale in STALE_PHRASES:
                self.assertNotIn(stale, text, name)
            self.assertNotRegex(text, r"\b\d+\s+games?\s+supported\b", name)
            self.assertNotIn("games supported", text, name)

        for name, text in blended_texts.items():
            self.assertFalse(blended_match(text), f"{name}: blended total")

        self.assertEqual(evidence_faults("README.md", texts["README.md"]), [],
                         "README.md")
        self.assertEqual(
            evidence_faults("docs/channel-f-ntsc.md", texts["docs/channel-f-ntsc.md"]),
            [],
            "docs/channel-f-ntsc.md",
        )

        ntsc = texts["docs/channel-f-ntsc.md"]
        self.assertEqual(ntsc.count(BEGIN_MARKER), 1, "docs/channel-f-ntsc.md")
        self.assertEqual(ntsc.count(END_MARKER), 1, "docs/channel-f-ntsc.md")
        region = ntsc.split(BEGIN_MARKER)[1].split(END_MARKER)[0]
        self.assertEqual(region.count("| admitted |"), 35, "docs/channel-f-ntsc.md")
        self.assertEqual(region.count("| refused:"), 8, "docs/channel-f-ntsc.md")
        self.assertIn(
            "(`ratmal`) | RAM board | 3072 | `87752425` |",
            region,
            "docs/channel-f-ntsc.md",
        )

    def test_blended_patterns_reject_and_accept_the_claim_ladder(self):
        for sample in (
            "35 games supported",
            "supports 35 games",
            "35 games playable",
            "35 games work",
        ):
            self.assertTrue(blended_match(sample), sample)
        for sample in (
            "35 standard ROM-only identities",
            "4 titles boot-checked",
            "Owner-verified: 0 titles (batch 1 pending).",
        ):
            self.assertFalse(blended_match(sample), sample)

    def test_evidence_guard_rejects_a_dropped_column_and_a_blended_total(self):
        text = DOCS.read_text(encoding="utf-8")
        self.assertEqual(evidence_faults("committed", text), [], "committed docs")
        dropped = text.replace("| Owner-verified |", "", 1)
        self.assertTrue(evidence_faults("dropped", dropped), "dropped column")
        blended = re.sub(
            r"Owner-verified: \d+ titles",
            "35 games playable. Owner-verified: 2 titles",
            text,
            count=1,
        )
        self.assertTrue(evidence_faults("blended", blended), "blended total")


if __name__ == "__main__":
    unittest.main(verbosity=2)
