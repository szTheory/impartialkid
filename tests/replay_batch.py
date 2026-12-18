#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Prove the committed replay batch manifest and its projection cannot drift.

The test reads the committed manifest and catalog, validates the four-title
batch, and exercises the validator's refusal matrix and the summary builder. It
is Python standard library only, uses no shell, fork, symlink or chmod, and is
Windows-portable. Everything it writes lives under
``tempfile.TemporaryDirectory``; it never writes the committed manifest.

Exit status: 0 pass, 1 failure.
"""

import copy
import importlib.util
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "catalog" / "replay-batch-1.json"
CATALOG = ROOT / "catalog" / "channel_f_catalog.json"
SCHEMA = "impartialkid-replay-batch-v1"


def load_tool(filename, name):
    """Load a tool by path, registering the module before executing it."""
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / filename)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


MANIFEST_TOOL = load_tool("replay_manifest.py", "replay_manifest_under_test")


def read_document():
    return json.loads(MANIFEST.read_text(encoding="utf-8"))


class CommittedManifestTests(unittest.TestCase):
    def setUp(self):
        self.document = read_document()
        self.batch = MANIFEST_TOOL.load_batch(MANIFEST, CATALOG)
        self.rows = {row["key"]: row for row in self.batch["titles"]}

    def test_four_titles_span_the_size_classes(self):
        self.assertEqual(len(self.batch["titles"]), 4)
        self.assertEqual({row["identity"]["size"] for row in self.batch["titles"]},
                         {2048, 3072, 4096})

    def test_videocart_2_is_the_desert_fox_identity(self):
        row = self.rows["videocart-2"]
        self.assertEqual(row["catalog"], "dsrtfox")
        self.assertEqual(row["identity"]["size"], 2048)
        self.assertEqual(row["identity"]["crc32"], "1570934b")

    def test_required_categories_are_covered(self):
        categories = {category for row in self.batch["titles"]
                      for category in row["categories"]}
        self.assertIn("two_player", categories)
        self.assertIn("panel_key", categories)

    def test_calibrated_rows_carry_provenance(self):
        for row in self.batch["titles"]:
            with self.subTest(row["key"]):
                self.assertEqual(row["bounds"]["status"], "calibrated")
                calibration = row["calibration"]
                self.assertIn(calibration["source"], ("observed", "recorded-evidence"))
                self.assertTrue(calibration["route"].strip())
                if calibration["source"] == "observed":
                    self.assertRegex(calibration["core_sha256"], r"^[0-9a-f]{64}$")
                    self.assertRegex(calibration["date"], r"^\d{4}-\d{2}-\d{2}$")
                    observed = calibration["observed"]
                    self.assertGreaterEqual(row["bounds"]["max_first_mixed_frame"],
                                            observed["first_mixed_frame"])
                    if row["bounds"]["response_required"]:
                        self.assertGreaterEqual(row["bounds"]["max_response_frames"],
                                                observed["response_frames"])

    def test_observed_bounds_cover_the_recorded_observation(self):
        for row in self.batch["titles"]:
            calibration = row["calibration"]
            if calibration["source"] != "observed":
                continue
            with self.subTest(row["key"]):
                observed = calibration["observed"]
                self.assertGreaterEqual(row["bounds"]["max_first_mixed_frame"],
                                        observed["first_mixed_frame"])
                if row["bounds"]["response_required"]:
                    self.assertGreaterEqual(row["bounds"]["max_response_frames"],
                                            observed["response_frames"])

    def test_recorded_evidence_rows_name_their_route(self):
        rows = [row for row in self.batch["titles"]
                if row["calibration"]["source"] == "recorded-evidence"]
        self.assertTrue(rows)
        for row in rows:
            with self.subTest(row["key"]):
                self.assertTrue(row["calibration"]["route"].strip())

    def test_videocart_2_has_its_own_observation(self):
        calibration = self.rows["videocart-2"]["calibration"]
        self.assertEqual(calibration["source"], "observed")
        self.assertRegex(calibration["core_sha256"], r"^[0-9a-f]{64}$")
        self.assertRegex(calibration["date"], r"^\d{4}-\d{2}-\d{2}$")

    def test_every_file_is_a_bare_basename(self):
        for row in self.batch["titles"]:
            with self.subTest(row["key"]):
                name = row["file"]
                self.assertTrue(MANIFEST_TOOL._bare_file_name(name), name)
                self.assertNotIn("/", name)
                self.assertNotIn("\\", name)
                self.assertNotIn("..", name)

    def test_no_private_path_nul_or_media_bytes(self):
        raw = MANIFEST.read_bytes()
        self.assertLess(len(raw), 1024 * 1024)
        self.assertNotIn(b"\x00", raw)
        text = raw.decode("ascii")
        # Assembled so this source file never contains the private-path pattern.
        for prefix in ("/" + "Users/", "/" + "home/"):
            self.assertNotIn(prefix, text)

    def test_committed_bytes_are_canonical_json(self):
        expected = json.dumps(self.document, indent=2, sort_keys=True) + "\n"
        self.assertEqual(MANIFEST.read_bytes(), expected.encode("utf-8"))


class ProjectionTests(unittest.TestCase):
    def test_projection_keeps_the_legacy_title_shape(self):
        titles = MANIFEST_TOOL.titles_from_batch(MANIFEST_TOOL.load_batch(MANIFEST, CATALOG))
        self.assertEqual(set(titles), {"videocart-1", "videocart-2",
                                       "video-whizball", "pro-football"})
        row = titles["videocart-1"]
        self.assertEqual(row["size"], 2048)
        self.assertEqual(row["crc"], 0xFF4768B0)
        self.assertEqual(row["bounds"]["press"], (8, 0, 0))
        self.assertEqual(row["bounds"]["first_cart_fetch_address"], 0x0802)
        self.assertEqual(row["bounds_status"], "calibrated")
        self.assertTrue(row["checkpoint"])

    def test_structural_rows_project_through_structural_bounds(self):
        batch = {"titles": [{
            "key": "later-title", "label": "Later", "file": "later.bin",
            "identity": {"size": 2048, "crc32": "1570934b"},
            "bounds": {"status": "structural", "frames": 10},
            "checkpoint": "later checkpoint", "categories": [],
        }]}
        row = MANIFEST_TOOL.titles_from_batch(batch)["later-title"]
        self.assertEqual(row["bounds_status"], "structural")
        self.assertEqual(row["bounds"], MANIFEST_TOOL.structural_bounds(10))
        self.assertFalse(row["bounds"]["response_required"])


class RefusalTests(unittest.TestCase):
    def setUp(self):
        self.document = read_document()

    def refuse(self, mutate):
        document = copy.deepcopy(self.document)
        mutate(document)
        with tempfile.TemporaryDirectory(prefix="replay-batch-test-") as temp:
            path = Path(temp) / "manifest.json"
            path.write_text(json.dumps(document, indent=2, sort_keys=True) + "\n",
                            encoding="utf-8")
            with self.assertRaises(MANIFEST_TOOL.Refusal) as caught:
                MANIFEST_TOOL.load_batch(path, CATALOG)
        return str(caught.exception), path

    def test_row_faults_name_the_row(self):
        cases = {
            "duplicate key": (lambda d: d["titles"][1].update(key="videocart-2"),
                              "videocart-2"),
            "duplicate file": (lambda d: d["titles"][1].update(file="videocart-2.bin"),
                               "videocart-1"),
            "unknown catalog": (lambda d: d["titles"][0].update(catalog="nope"),
                                "videocart-2"),
            "identity mismatch": (lambda d: d["titles"][0]["identity"].update(size=2047),
                                  "videocart-2"),
            "calibrated without calibration": (lambda d: d["titles"][0].pop("calibration"),
                                               "videocart-2"),
            "structural with calibration": (lambda d: d["titles"][0]["bounds"].update(
                status="structural"), "videocart-2"),
            "missing category coverage": (lambda d: [row.update(categories=[])
                                                     for row in d["titles"]],
                                          "pro-football"),
            "file traversal": (lambda d: d["titles"][0].update(file="../escape.bin"),
                               "videocart-2"),
        }
        for name, (mutate, token) in cases.items():
            with self.subTest(name):
                message, _ = self.refuse(mutate)
                self.assertIn(token, message)

    def test_document_faults_name_the_manifest(self):
        def empty(document):
            document["titles"] = []

        message, path = self.refuse(empty)
        self.assertIn(str(path), message)
        message, path = self.refuse(lambda document: document.pop("schema"))
        self.assertIn(str(path), message)

    def test_malformed_and_oversized_manifests_are_refused(self):
        with tempfile.TemporaryDirectory(prefix="replay-batch-test-") as temp:
            path = Path(temp) / "manifest.json"
            path.write_text("{", encoding="utf-8")
            with self.assertRaises(MANIFEST_TOOL.Refusal) as caught:
                MANIFEST_TOOL.load_batch(path, CATALOG)
            self.assertIn(str(path), str(caught.exception))
            path.write_bytes(b"x" * (1024 * 1024 + 1))
            with self.assertRaises(MANIFEST_TOOL.Refusal) as caught:
                MANIFEST_TOOL.load_batch(path, CATALOG)
            self.assertIn(str(path), str(caught.exception))


class SummaryTests(unittest.TestCase):
    def test_structural_rows_are_counted_separately_and_never_pass(self):
        results = [
            {"key": "a", "bounds_status": "calibrated", "result": "pass", "violations": []},
            {"key": "b", "bounds_status": "structural", "result": "structural-only",
             "violations": []},
            {"key": "c", "bounds_status": "calibrated", "result": "violations",
             "violations": ["late"]},
        ]
        summary = MANIFEST_TOOL.build_summary({"batch": "batch-1"}, "0" * 64, "assert", results)
        self.assertEqual(summary["schema"], "impartialkid-replay-report-summary-v1")
        self.assertEqual(summary["titles"],
                         {"total": 3, "calibrated": 2, "structural": 1,
                          "pass": 1, "violations": 1, "structural_only": 1})
        self.assertEqual([row["result"] for row in summary["results"]],
                         ["pass", "structural-only", "violations"])

    def test_a_mislabelled_structural_row_is_never_a_pass(self):
        results = [{"key": "b", "bounds_status": "structural", "result": "pass",
                    "violations": []}]
        summary = MANIFEST_TOOL.build_summary({"batch": "batch-1"}, "0" * 64, "assert", results)
        self.assertEqual(summary["titles"]["pass"], 0)
        self.assertEqual(summary["titles"]["structural_only"], 1)
        self.assertEqual(summary["results"][0]["result"], "structural-only")


if __name__ == "__main__":
    unittest.main(verbosity=2)
