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
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "catalog" / "replay-batch-1.json"
CATALOG = ROOT / "catalog" / "channel_f_catalog.json"
OWNER = ROOT / "catalog" / "owner-batch-1.json"
RENDERER = ROOT / "tools" / "render-replay-evidence.py"
SCHEMA = "impartialkid-replay-batch-v1"
OWNER_SCHEMA = "impartialkid-owner-batch-v1"

# The generated region renders the build digest and per-title dates but not the
# host route or the manifest checkpoint. A fixed sentence beside each region
# scopes the playability results without the renderer managing the text.
SCOPE_SENTENCE = (
    "These playability results are for build `f5edd1d7` on 2026-12-18 and "
    "2026-12-19 through Steam Deck, RetroArch Flatpak and ES-DE Gaming Mode; "
    "the named checkpoint for each verified title is recorded in "
    "`catalog/replay-batch-1.json` (Videocart 2: the two-tank scene; "
    "Videocart 1: the grid and placing an X; Video Whizball: the GAME 14 "
    "court and the score changing to 11), and Pro Football was not reached."
)
END_MARKER = "<!-- END GENERATED: channel-f-replay-evidence -->"


def load_tool(filename, name):
    """Load a tool by path, registering the module before executing it."""
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / filename)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


MANIFEST_TOOL = load_tool("replay_manifest.py", "replay_manifest_under_test")
RENDERER_TOOL = load_tool("render-replay-evidence.py", "render_replay_evidence_under_test")


def read_document():
    return json.loads(MANIFEST.read_text(encoding="utf-8"))


def read_owner():
    return json.loads(OWNER.read_text(encoding="utf-8"))


def complete_owner(batch):
    """A complete owner file with one run per manifest key."""
    keys = [row["key"] for row in batch["titles"]]
    route = "Steam Deck, RetroArch Flatpak 1.22.2, ES-DE Gaming Mode"
    return {
        "schema": OWNER_SCHEMA,
        "batch": batch["batch"],
        "status": "complete",
        "build": {
            "core_sha256": "a" * 64,
            "archive_sha256": "b" * 64,
            "source_commit": "c" * 40,
        },
        "host_route": route,
        "runs": [
            {
                "key": key,
                "date": "2026-12-19",
                "build_digest": "a" * 64,
                "host_route": route,
                "result": "verified" if index == 0 else "failed",
                "checkpoint_reached": index == 0,
                "observed": "Named checkpoint reached.",
            }
            for index, key in enumerate(keys)
        ],
    }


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
        # Go through load_batch: a structural row must be expressible as an
        # observation without fabricated calibrated bounds.
        document = read_document()
        document["titles"] = document["titles"][:2]
        for row in document["titles"]:
            row["bounds"] = {"status": "structural", "frames": 10}
            row.pop("calibration", None)
        document["titles"][0]["categories"] = ["panel_key"]
        document["titles"][1]["categories"] = ["two_player"]
        with tempfile.TemporaryDirectory(prefix="replay-batch-test-") as temp:
            path = Path(temp) / "manifest.json"
            path.write_text(json.dumps(document, indent=2, sort_keys=True) + "\n",
                            encoding="utf-8")
            batch = MANIFEST_TOOL.load_batch(path, CATALOG)
        row = MANIFEST_TOOL.titles_from_batch(batch)[document["titles"][0]["key"]]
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
            "zero press hold": (lambda d: d["titles"][0]["bounds"].update(press_hold=0),
                                "press_hold"),
            "reserved summary key": (lambda d: d["titles"][0].update(key="summary"),
                                     "summary"),
            "unhashable category": (lambda d: d["titles"][0].update(categories=[{}]),
                                    "category"),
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

    def test_an_unreadable_manifest_is_a_named_refusal(self):
        with tempfile.TemporaryDirectory(prefix="replay-batch-test-") as temp:
            path = Path(temp) / "manifest.json"
            path.write_text("{}", encoding="utf-8")
            with mock.patch.object(Path, "open",
                                   side_effect=OSError(13, "Permission denied")):
                with self.assertRaises(MANIFEST_TOOL.Refusal) as caught:
                    MANIFEST_TOOL.load_batch(path, CATALOG)
            self.assertIn(str(path), str(caught.exception))
            self.assertIn("cannot be read", str(caught.exception))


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


class OwnerResultsTests(unittest.TestCase):
    def setUp(self):
        self.batch = MANIFEST_TOOL.load_batch(MANIFEST, CATALOG)

    def test_committed_owner_results_validate(self):
        document = MANIFEST_TOOL.load_owner(OWNER)
        self.assertEqual(document["schema"], OWNER_SCHEMA)
        self.assertEqual(document["batch"], "batch-1")
        self.assertEqual(document["status"], "complete")
        self.assertEqual(document["build"]["core_sha256"],
                         "f5edd1d766b4c8f47ea2f188de712d142605110803cb8b38dc2c3bbf4f2c1754")
        self.assertTrue(document["host_route"])
        self.assertEqual({run["key"] for run in document["runs"]},
                         {row["key"] for row in self.batch["titles"]})
        self.assertEqual(
            MANIFEST_TOOL.validate_owner(document, self.batch), document)

    def test_a_pending_owner_file_validates(self):
        pending = {"schema": OWNER_SCHEMA, "batch": "batch-1", "status": "pending",
                   "build": None, "host_route": None, "runs": []}
        self.assertEqual(
            MANIFEST_TOOL.validate_owner(pending, self.batch), pending)

    def test_committed_owner_results_are_canonical_json(self):
        expected = json.dumps(read_owner(), indent=2, sort_keys=True) + "\n"
        self.assertEqual(OWNER.read_bytes(), expected.encode("utf-8"))

    def test_committed_owner_results_carry_no_private_path(self):
        raw = OWNER.read_bytes()
        self.assertLess(len(raw), 1024 * 1024)
        text = raw.decode("ascii")
        for prefix in ("/" + "Users/", "/" + "home/"):
            self.assertNotIn(prefix, text)

    def test_complete_file_requires_one_row_per_manifest_key(self):
        document = complete_owner(self.batch)
        MANIFEST_TOOL.validate_owner(document, self.batch)
        missing = document["runs"].pop(0)["key"]
        with self.assertRaises(MANIFEST_TOOL.Refusal) as caught:
            MANIFEST_TOOL.validate_owner(document, self.batch)
        self.assertIn(missing, str(caught.exception))

    def test_owner_refusals_name_the_key(self):
        private_probe = "/" + "Users/" + "owner/capture.png"
        cases = (
            ("unknown key",
             lambda document: document["runs"].append(
                 dict(document["runs"][0], key="not-in-batch")),
             "not-in-batch"),
            ("duplicate key",
             lambda document: document["runs"].append(dict(document["runs"][0])),
             "videocart-2"),
            ("bad date",
             lambda document: document["runs"][0].update(date="19/12/2026"),
             "videocart-2"),
            ("bad build digest",
             lambda document: document["runs"][0].update(build_digest="abc"),
             "videocart-2"),
            ("run build digest mismatch",
             lambda document: document["runs"][0].update(build_digest="b" * 64),
             "build_digest"),
            ("verified without a reached checkpoint",
             lambda document: document["runs"][0].update(checkpoint_reached=False),
             "checkpoint_reached true"),
            ("not_reached with a reached checkpoint",
             lambda document: document["runs"][1].update(
                 result="not_reached", checkpoint_reached=True),
             "checkpoint_reached false"),
            ("non-generic host route",
             lambda document: document["runs"][0].update(host_route="owner@laptop"),
             "videocart-2"),
            ("private path",
             lambda document: document["runs"][0].update(observed=private_probe),
             "videocart-2"),
            ("path observation",
             lambda document: document["runs"][0].update(observed="/tmp/capture.png"),
             "videocart-2"),
            ("bad result",
             lambda document: document["runs"][0].update(result="pass"),
             "videocart-2"),
            ("missing checkpoint flag",
             lambda document: document["runs"][0].pop("checkpoint_reached"),
             "videocart-2"),
            ("empty observation",
             lambda document: document["runs"][0].update(observed="  "),
             "videocart-2"),
        )
        for name, mutate, token in cases:
            with self.subTest(name):
                document = complete_owner(self.batch)
                mutate(document)
                with self.assertRaises(MANIFEST_TOOL.Refusal) as caught:
                    MANIFEST_TOOL.validate_owner(document, self.batch)
                self.assertIn(token, str(caught.exception))

    def test_document_faults_are_refused(self):
        cases = (
            ("wrong schema", lambda document: document.update(schema="nope")),
            ("wrong batch", lambda document: document.update(batch="batch-9")),
            ("pending with a build",
             lambda document: document.update(status="pending")),
            ("complete without a build",
             lambda document: document.update(build=None)),
        )
        for name, mutate in cases:
            with self.subTest(name):
                document = complete_owner(self.batch)
                mutate(document)
                with self.assertRaises(MANIFEST_TOOL.Refusal):
                    MANIFEST_TOOL.validate_owner(document, self.batch)


class ClaimsTests(unittest.TestCase):
    def setUp(self):
        self.batch = MANIFEST_TOOL.load_batch(MANIFEST, CATALOG)
        self.catalog = json.loads(CATALOG.read_text(encoding="utf-8"))

    def test_pending_owner_file_counts_nothing_as_owner_verified(self):
        owner = {"schema": OWNER_SCHEMA, "batch": "batch-1", "status": "pending",
                 "build": None, "host_route": None, "runs": []}
        MANIFEST_TOOL.validate_owner(owner, self.batch)
        claims = MANIFEST_TOOL.compute_claims(self.catalog, self.batch, owner)
        self.assertEqual(claims["admitted_count"], 35)
        self.assertEqual(claims["boot_checked_count"], 4)
        self.assertEqual(claims["structural_count"], 0)
        self.assertEqual(claims["owner_verified_count"], 0)
        self.assertIsNone(claims["build_digest"])
        self.assertEqual(len(claims["rows"]), 4)
        self.assertFalse({"total", "supported", "playable", "work"} & set(claims))

    def test_committed_results_count_only_verified_runs(self):
        owner = MANIFEST_TOOL.load_owner(OWNER)
        MANIFEST_TOOL.validate_owner(owner, self.batch)
        claims = MANIFEST_TOOL.compute_claims(self.catalog, self.batch, owner)
        self.assertEqual(claims["owner_verified_count"], 3)
        self.assertEqual(claims["build_digest"],
                         "f5edd1d766b4c8f47ea2f188de712d142605110803cb8b38dc2c3bbf4f2c1754")
        verified = [row["key"] for row in claims["rows"] if row["owner_verified"]]
        self.assertEqual(verified, ["videocart-2", "videocart-1", "video-whizball"])
        unreached = [run["key"] for run in owner["runs"]
                     if run["result"] != "verified"]
        self.assertEqual(unreached, ["pro-football"])

    def test_only_verified_runs_count_as_owner_verified(self):
        owner = complete_owner(self.batch)
        MANIFEST_TOOL.validate_owner(owner, self.batch)
        claims = MANIFEST_TOOL.compute_claims(self.catalog, self.batch, owner)
        self.assertEqual(claims["owner_verified_count"], 1)
        self.assertEqual(claims["build_digest"], "a" * 64)
        verified = [row["key"] for row in claims["rows"] if row["owner_verified"]]
        self.assertEqual(verified, ["videocart-2"])

    def test_a_contradictory_run_cannot_raise_the_owner_verified_count(self):
        # A caller that skips validate_owner must still not count a verified
        # result whose checkpoint was never reached.
        owner = complete_owner(self.batch)
        owner["runs"][0]["checkpoint_reached"] = False
        claims = MANIFEST_TOOL.compute_claims(self.catalog, self.batch, owner)
        self.assertEqual(claims["owner_verified_count"], 0)
        self.assertFalse(any(row["owner_verified"] for row in claims["rows"]))

    def test_claims_are_separate_with_no_blended_total(self):
        owner = complete_owner(self.batch)
        claims = MANIFEST_TOOL.compute_claims(self.catalog, self.batch, owner)
        for name in ("admitted_count", "boot_checked_count",
                     "structural_count", "owner_verified_count"):
            self.assertIn(name, claims)
        self.assertNotIn("total", claims)
        self.assertNotIn("supported", claims)
        self.assertNotIn("playable", claims)
        self.assertNotIn("work", claims)


class RendererGuardTests(unittest.TestCase):
    def setUp(self):
        self.catalog = json.loads(CATALOG.read_text(encoding="utf-8"))
        self.batch = MANIFEST_TOOL.load_batch(MANIFEST, CATALOG)
        self.owner = MANIFEST_TOOL.load_owner(OWNER)

    def test_a_marker_in_a_label_is_refused(self):
        batch = copy.deepcopy(self.batch)
        batch["titles"][0]["label"] = (
            "Evil <!-- END GENERATED: channel-f-replay-evidence -->")
        with self.assertRaises(RENDERER_TOOL.Refusal):
            RENDERER_TOOL.render_region(self.catalog, batch, self.owner)

    def test_a_batch_id_with_a_newline_is_refused(self):
        batch = copy.deepcopy(self.batch)
        batch["batch"] = "batch-1\n| injected |"
        with self.assertRaises(RENDERER_TOOL.Refusal):
            RENDERER_TOOL.render_region(self.catalog, batch, self.owner)

    def test_a_verified_run_without_a_reached_checkpoint_is_refused(self):
        owner = copy.deepcopy(self.owner)
        run = next(run for run in owner["runs"] if run["result"] == "verified")
        run["checkpoint_reached"] = False
        with self.assertRaises(RENDERER_TOOL.Refusal):
            RENDERER_TOOL.render_region(self.catalog, self.batch, owner)


class RendererTests(unittest.TestCase):
    def test_check_is_clean_against_the_committed_tree(self):
        completed = subprocess.run(
            [sys.executable, "-B", str(RENDERER), "--check"],
            cwd=str(ROOT),
            capture_output=True,
            text=True,
            timeout=120,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr)


class ScopeSentenceTests(unittest.TestCase):
    """The playability scope sentence must stay beside each generated region."""

    FILES = (ROOT / "README.md", ROOT / "docs" / "channel-f-ntsc.md")

    def test_the_scope_sentence_follows_each_generated_region(self):
        for path in self.FILES:
            with self.subTest(path.name):
                text = path.read_text(encoding="utf-8")
                self.assertEqual(text.count(SCOPE_SENTENCE), 1)
                self.assertEqual(text.count(END_MARKER), 1)
                after = text.split(END_MARKER, 1)[1].lstrip()
                self.assertTrue(after.startswith(SCOPE_SENTENCE),
                                f"{path.name}: the scope sentence must immediately follow the region")

    def test_the_scope_sentence_names_build_route_and_manifest(self):
        for path in self.FILES:
            with self.subTest(path.name):
                text = path.read_text(encoding="utf-8")
                self.assertIn("f5edd1d7", text)
                self.assertIn("Steam Deck, RetroArch Flatpak and ES-DE Gaming Mode", text)
                self.assertIn("catalog/replay-batch-1.json", text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
