#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check scripted input delivery and the retained boot checks with generated media.

The first command-line argument is the path of the built core. Remaining
arguments select test classes, as with unittest.
"""

import ast
import copy
import importlib.util
import json
import os
import re
import stat
import subprocess
import contextlib
import hashlib
import io
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
CORE = None


def load_tool(filename, name):
    """Load a hyphenated tool by path, registering it before execution."""
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / filename)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


TRACE = load_tool("trace-channel-f-boot.py", "trace_channel_f_boot_under_test")

# Generated stand-ins for the two PSU images: they set QU and QL, then jump to
# the cartridge base plus two.
PSU1 = bytes.fromhex("20 08 06 20 02 07 0d").ljust(1024, b"\x2b")
PSU2 = b"\x2b" * 1024
# Generated cartridge. After a two byte prefix it reads the right-hand pins
# (port 1, active low), keeps the two low bits, and uses the result as the x
# coordinate of one drawn cell, then loops. Only those two right-hand bits are
# read; the left hand and the panel are not.
PROGRAM = bytes.fromhex(
    "2b 2b 20 00 b0 20 00 b1 a1 21 03 22 78 b4 20 3b b5 20 3f b1 20 20 b0 20 00 b0 29 08 02"
)
CART_SIZE = 2048
CART = PROGRAM.ljust(CART_SIZE, b"\x2b")
PRESS_FRAME = 4
RIGHT_HAND = (0, 1, 0)
FRAMES = 12


def run_trace(inputs=None, frames=FRAMES, cart=CART):
    return TRACE.trace(Path(CORE), [PSU1, PSU2, cart], frames, None, inputs=inputs)


class NativeInputTests(unittest.TestCase):
    def test_no_input_runs_are_deterministic(self):
        first = run_trace()
        second = run_trace()
        self.assertEqual(first[1], second[1])
        self.assertEqual(first[0]["frames"], FRAMES)
        self.assertEqual(first[0]["first_cart_fetch"], {"frame": 1, "address": "0802"})
        self.assertEqual(first[0]["first_mixed_frame"], 1)

    def test_right_hand_press_changes_frames_from_the_press_frame(self):
        control = run_trace()[1]
        pressed = run_trace({PRESS_FRAME: RIGHT_HAND})[1]
        self.assertEqual(pressed[:PRESS_FRAME - 1], control[:PRESS_FRAME - 1])
        self.assertEqual(TRACE.compare_frames(pressed, control)["first_video_difference"],
                         PRESS_FRAME)
        self.assertNotEqual(pressed[PRESS_FRAME - 1], control[PRESS_FRAME - 1])

    def test_each_read_hand_bit_responds_and_unread_inputs_do_not(self):
        control = run_trace()[1]
        for label, triple in (("right bit 0", (0, 1, 0)), ("right bit 1", (0, 2, 0))):
            with self.subTest(label):
                difference = TRACE.compare_frames(
                    run_trace({PRESS_FRAME: triple})[1], control)
                self.assertEqual(difference["first_video_difference"], PRESS_FRAME)
        for label, triple in (("left hand", (0, 0, 1)), ("panel", (8, 0, 0)),
                              ("right bit 3", (0, 8, 0))):
            with self.subTest(label):
                difference = TRACE.compare_frames(
                    run_trace({PRESS_FRAME: triple})[1], control)
                self.assertIsNone(difference["first_video_difference"])

    def test_release_entry_is_delivered_and_input_persists_until_changed(self):
        control = run_trace()[1]
        held = run_trace({PRESS_FRAME: RIGHT_HAND})[1]
        released = run_trace({PRESS_FRAME: RIGHT_HAND, PRESS_FRAME + 2: (0, 0, 0)})[1]
        self.assertEqual(released[:PRESS_FRAME + 1], held[:PRESS_FRAME + 1])
        self.assertEqual(TRACE.compare_frames(held, control)["first_video_difference"],
                         PRESS_FRAME)
        self.assertEqual(TRACE.compare_frames(released, control)["first_video_difference"],
                         PRESS_FRAME)

    def test_delivery_off_mutation_finds_no_difference(self):
        control = run_trace()[1]
        original = TRACE.bind

        def disabled(core):
            library = original(core)

            class Library:
                def __getattr__(self, name):
                    if name == "ik_machine_set_channel_f_input":
                        return lambda *_: 0
                    return getattr(library, name)
            return Library()

        with mock.patch.object(TRACE, "bind", disabled):
            pressed = run_trace({PRESS_FRAME: RIGHT_HAND})[1]
        self.assertEqual(pressed, control)
        self.assertIsNone(TRACE.compare_frames(pressed, control)["first_video_difference"])

    def test_default_trace_without_inputs_is_unchanged(self):
        report, frames = TRACE.trace(Path(CORE), [PSU1, PSU2, CART], 3, None)
        self.assertEqual(len(frames), 3)
        self.assertEqual(report["frames"], 3)


CHECK = load_tool("check-retail-boot.py", "check_retail_boot_under_test")
MEDIA_HEADER = ROOT / "src" / "host" / "libretro" / "channel_f_media.h"
CATALOG_HEADER = ROOT / "src" / "host" / "libretro" / "channel_f_catalog.h"

GEN_FIRMWARE = (("PSU 1", "sl31253.rom", 1024, zlib.crc32(PSU1)),
                ("PSU 2", "sl31254.rom", 1024, zlib.crc32(PSU2)))
GEN_PRESS_FRAME = 4
GEN_BOUNDS = {
    "frames": FRAMES, "max_first_cart_fetch_frame": 1, "first_cart_fetch_address": 0x0802,
    "max_first_mixed_frame": 1, "press": RIGHT_HAND, "press_frame": GEN_PRESS_FRAME,
    "press_hold": 3, "max_response_frames": 2, "response_required": True,
}
GEN_CARTS = {
    name: PROGRAM.ljust(size, pad)
    for name, size, pad in (("videocart-1", 2048, b"\x2b"), ("videocart-2", 2048, b"\x2e"),
                            ("video-whizball", 3072, b"\x2c"), ("pro-football", 4096, b"\x2d"))
}


def generated_titles():
    return {
        name: {"label": name.title(), "file": f"{name}.bin", "size": len(data),
               "crc": zlib.crc32(data), "bounds": dict(GEN_BOUNDS)}
        for name, data in GEN_CARTS.items()
    }


def forge_crc(prefix, target):
    """Return prefix plus four bytes whose CRC-32 is target (GF(2) solve)."""
    def crc_of(word):
        return zlib.crc32(prefix + word.to_bytes(4, "little"))
    base = crc_of(0)
    columns = [crc_of(1 << bit) ^ base for bit in range(32)]
    basis = {}
    for bit, column in enumerate(columns):
        mask = 1 << bit
        while column:
            top = column.bit_length() - 1
            if top not in basis:
                basis[top] = (column, mask)
                break
            other, other_mask = basis[top]
            column ^= other
            mask ^= other_mask
    want, word = target ^ base, 0
    while want:
        top = want.bit_length() - 1
        column, mask = basis[top]
        want ^= column
        word ^= mask
    forged = prefix + word.to_bytes(4, "little")
    assert zlib.crc32(forged) == target
    return forged


class Workspace:
    """A temporary checkout root with generated media, patched into the tool."""

    def __init__(self, test, core=None):
        self.temp = tempfile.TemporaryDirectory(prefix="retail-boot-test-")
        test.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.media = self.root / ".local" / "media"
        self.reports = self.root / ".local" / "reports"
        (self.media / "system").mkdir(parents=True)
        (self.media / "carts").mkdir()
        (self.media / "system" / "sl31253.rom").write_bytes(PSU1)
        (self.media / "system" / "sl31254.rom").write_bytes(PSU2)
        self.titles = generated_titles()
        for name, data in GEN_CARTS.items():
            (self.media / "carts" / f"{name}.bin").write_bytes(data)
        self.catalog = self.root / "catalog" / "channel_f_catalog.json"
        self.catalog.parent.mkdir()
        entries = [
            {"admitted": True, "board": "rom_only",
             "crc32": f"{zlib.crc32(data):08x}", "description": name,
             "exclusion_reason": None, "name": name.replace("-", "_"),
             "size": len(data), "slot": "std"}
            for name, data in GEN_CARTS.items()
        ]
        self.catalog.write_text(json.dumps(
            {"schema": "impartialkid-channel-f-catalog-v1", "entries": entries},
            indent=2, sort_keys=True) + "\n", encoding="utf-8")
        self.core = Path(core or CORE)
        self.digest = hashlib.sha256(self.core.read_bytes()).hexdigest()
        for patch in (mock.patch.object(CHECK, "CHECKOUT_ROOT", self.root),
                      mock.patch.object(CHECK, "FIRMWARE", GEN_FIRMWARE),
                      mock.patch.object(CHECK, "TITLES", self.titles)):
            patch.start()
            test.addCleanup(patch.stop)

    def batch_row(self, key, status="calibrated", categories=(), **overrides):
        """A scratch manifest row matching one generated cart."""
        data = GEN_CARTS[key]
        calibrated = status == "calibrated"
        row = {
            "key": key,
            "label": key.title(),
            "file": f"{key}.bin",
            "catalog": key.replace("-", "_"),
            "identity": {"size": len(data), "crc32": f"{zlib.crc32(data):08x}"},
            "bounds": {
                "status": status,
                "frames": 40,
                "max_first_cart_fetch_frame": 1,
                "first_cart_fetch_address": "0802",
                "max_first_mixed_frame": 1,
                "press": [0, 1, 0] if calibrated else [8, 0, 0],
                "press_frame": 20,
                "press_hold": 3 if calibrated else 20,
                "max_response_frames": 20,
                "response_required": calibrated,
            },
            "checkpoint": f"{key} checkpoint",
            "categories": list(categories),
        }
        if calibrated:
            row["calibration"] = {
                "source": "observed", "core_sha256": "a" * 64,
                "date": "2026-12-18", "route": "generated media",
                "observed": {"first_mixed_frame": 1, "response_frames": 0},
            }
        row.update(overrides)
        return row

    def batch_manifest(self, rows):
        """Write a scratch batch manifest and return its path."""
        path = self.root / "replay-batch-test.json"
        path.write_text(json.dumps(
            {"schema": "impartialkid-replay-batch-v1", "batch": "batch-test",
             "titles": rows}, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        return path

    def run(self, *extra, core=None, digest=None, media=None, report=None, title="all",
            batch=None, catalog=None):
        argv = ["--core", str(core or self.core), "--sha256", digest or self.digest,
                "--media", str(media or self.media), "--report", str(report or self.reports),
                "--title", title]
        if batch is not None:
            argv += ["--batch", str(batch), "--catalog", str(catalog or self.catalog)]
        argv += list(extra)
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = CHECK.main(argv)
        return code, out.getvalue(), err.getvalue()

    def report_files(self):
        return sorted(self.reports.glob("report-*.json")) if self.reports.exists() else []


class IdentityTests(unittest.TestCase):
    def test_exact_identity_is_accepted_and_each_fault_refused(self):
        data = forge_crc(b"identity-sample" * 8, 0x12345678)
        CHECK.check_identity(data, "Sample", len(data), 0x12345678)
        flipped = bytes([data[0] ^ 1]) + data[1:]
        for label, candidate in (("wrong size", data + b"x"), ("flipped byte", flipped),
                                 ("empty", b"")):
            with self.subTest(label):
                with self.assertRaises(CHECK.Refusal) as caught:
                    CHECK.check_identity(candidate, "Sample", len(data), 0x12345678)
                self.assertIn("Sample", str(caught.exception))

    def test_core_pin_refuses_one_digit_off_and_has_no_default(self):
        core = b"core bytes"
        digest = hashlib.sha256(core).hexdigest()
        self.assertEqual(CHECK.check_core_pin(core, digest), digest)
        wrong = digest[:-1] + ("0" if digest[-1] != "0" else "1")
        with self.assertRaises(CHECK.Refusal):
            CHECK.check_core_pin(core, wrong)
        source = (ROOT / "tools" / "check-retail-boot.py").read_text()
        self.assertIsNone(re.search(r"default=.*[0-9a-f]{64}", source))
        with self.assertRaises(CHECK.UsageError):
            CHECK.parse(["--core", "x"])

    def test_retained_title_identities_match_the_public_header(self):
        catalog = CATALOG_HEADER.read_text()
        carts = re.search(r"ik_cf_standard_carts\[\] = \{(.*?)\};", catalog, re.S).group(1)
        rows = [(int(size), int(crc, 16)) for size, crc in re.findall(
            r'\{(\d+)u, UINT32_C\((0x[0-9a-f]+)\), "[^"]*", IK_CF_BOARD_[A-Z_]+\}', carts)]
        table = [(row["size"], row["crc"]) for row in CHECK.TITLES.values()]
        # The retained replay tool's `all` mode has its own fixed title set.
        for identity in table:
            self.assertIn(identity, rows)
        count = int(re.search(r"#define IK_CF_STANDARD_CART_COUNT (\d+)u", catalog).group(1))
        self.assertEqual(len(rows), count)
        self.assertEqual(len(rows), len(set(rows)))
        production = re.search(r"production\[2\] = \{(.*?)\};",
                               MEDIA_HEADER.read_text(), re.S).group(1)
        firmware = [int(value, 16) for value in re.findall(r"UINT32_C\((0x[0-9a-f]+)\)", production)]
        self.assertEqual([crc for _, _, _, crc in CHECK.FIRMWARE], firmware)
        self.assertEqual([size for _, _, size, _ in CHECK.FIRMWARE], [1024, 1024])

    def test_production_table_accepts_exact_identity_and_refuses_a_flipped_byte(self):
        for name, title in CHECK.TITLES.items():
            with self.subTest(name):
                data = forge_crc(bytes(range(256)) * ((title["size"] - 4) // 256)
                                 + bytes(range((title["size"] - 4) % 256)), title["crc"])
                self.assertEqual(len(data), title["size"])
                CHECK.check_identity(data, title["label"], title["size"], title["crc"])
                with self.assertRaises(CHECK.Refusal):
                    CHECK.check_identity(bytes([data[5] ^ 1]).join([data[:5], data[6:]]),
                                         title["label"], title["size"], title["crc"])

    def test_production_rows_are_calibrated_or_evidence_backed(self):
        rows = {name: CHECK.TITLES[name]["bounds"] for name in CHECK.TITLES}
        keys = ("frames", "max_first_cart_fetch_frame", "first_cart_fetch_address",
                "max_first_mixed_frame")
        expected = {"videocart-1": (240, 1, 0x0802, 100),
                    "videocart-2": (240, 1, 0x0802, 100),
                    "video-whizball": (300, 1, 0x0802, 293),
                    "pro-football": (240, 1, 0x0802, 200)}
        for name, values in expected.items():
            self.assertEqual(tuple(rows[name][key] for key in keys), values, name)
        for name in ("videocart-1", "videocart-2"):
            with self.subTest(name):
                self.assertEqual((rows[name]["press"], rows[name]["press_frame"],
                                  rows[name]["press_hold"], rows[name]["max_response_frames"]),
                                 ((CHECK.PANEL_START, 0, 0), 120, 20, 60))

    def test_module_registration_precedes_execution(self):
        for path in (ROOT / "tools" / "check-retail-boot.py", Path(__file__)):
            tree = ast.parse(path.read_text())
            registered, executed = [], []
            for node in ast.walk(tree):
                if isinstance(node, ast.Assign) and any(
                        isinstance(t, ast.Subscript) and ast.unparse(t.value) == "sys.modules"
                        for t in node.targets):
                    registered.append(node.lineno)
                if isinstance(node, ast.Call) and ast.unparse(node.func).endswith("exec_module"):
                    executed.append(node.lineno)
            self.assertTrue(registered and executed, path.name)
            self.assertLess(min(registered), min(executed), path.name)


class RunThroughTests(unittest.TestCase):
    def test_production_limits_accept_boundary_observations_and_reject_regressions(self):
        production_bounds = {name: title["bounds"] for name, title in CHECK.TITLES.items()}
        workspace = Workspace(self)
        cases = (
            ("videocart-1", 240, 100, 60, "response_frames", 61, "input response"),
            ("videocart-2", 240, 100, 60, "response_frames", 61, "input response"),
            ("video-whizball", 300, 293, None, "first_mixed_frame", 294, "first mixed frame"),
            ("pro-football", 240, 200, None, "first_mixed_frame", 201, "first mixed frame"),
        )
        for name, frames, mixed_frame, response, field, late, diagnostic in cases:
            with self.subTest(title=name):
                workspace.titles[name]["bounds"] = production_bounds[name]
                observed = {
                    "frames_completed": frames,
                    "stop_reason": "frame",
                    "pressed_frames_completed": frames,
                    "pressed_stop_reason": "frame",
                    "first_cart_fetch_frame": 1,
                    "first_cart_fetch_address": 0x0802,
                    "first_mixed_frame": mixed_frame,
                    "repeat_equal": True,
                    "response_frames": response,
                    "response_frame": 120 + response if response is not None else None,
                }
                digests = [workspace.digest] * 3
                with mock.patch.object(CHECK, "observe", return_value=(observed, digests)):
                    code, out, err = workspace.run(title=name)
                self.assertEqual((code, err), (0, ""), out)

                regressions = [(field, late, diagnostic)]
                if response is not None:
                    regressions.append(("first_mixed_frame", mixed_frame + 1, "first mixed frame"))
                for field, late, diagnostic in regressions:
                    delayed = {**observed, field: late}
                    if field == "response_frames":
                        delayed["response_frame"] = 120 + late
                    with mock.patch.object(CHECK, "observe", return_value=(delayed, digests)):
                        code, _, err = workspace.run(title=name)
                    self.assertEqual(code, 1)
                    self.assertIn(diagnostic, err)

    def test_pinned_generated_run_passes_with_reports_and_no_media_bytes(self):
        workspace = Workspace(self)
        code, out, err = workspace.run()
        self.assertEqual((code, err), (0, ""), out)
        files = workspace.report_files()
        self.assertEqual([f.name for f in files], [f"report-{n}.json" for n in sorted(GEN_CARTS)])
        for file in files:
            self.assertEqual(stat.S_IMODE(file.stat().st_mode), 0o600)
            document = json.loads(file.read_text())
            self.assertEqual(document["violations"], [])
            self.assertEqual(document["core_sha256"], workspace.digest)
            raw = file.read_bytes()
            for cart in GEN_CARTS.values():
                windows = {cart[i:i + 9] for i in range(len(cart) - 8)}
                self.assertFalse([w for w in windows if w in raw])
            self.assertNotIn("frame_sha256", file.read_text())
        self.assertEqual(stat.S_IMODE(workspace.reports.stat().st_mode), 0o700)

    def test_refusals_happen_before_anything_runs(self):
        cases = {}
        workspace = Workspace(self)

        def corrupt(path, change):
            original = path.read_bytes()
            path.write_bytes(change(original))
            return lambda: path.write_bytes(original)

        wrong_pin = workspace.digest[:-1] + ("0" if workspace.digest[-1] != "0" else "1")
        flip = lambda data: data[:10] + bytes([data[10] ^ 1]) + data[11:]
        system, carts = workspace.media / "system", workspace.media / "carts"
        with mock.patch.object(CHECK.TRACE, "trace", side_effect=AssertionError("ran")):
            code, _, err = workspace.run(digest=wrong_pin)
            cases["pin"] = (code, err)
            restore = corrupt(system / "sl31253.rom", lambda d: PSU2)
            restore_b = corrupt(system / "sl31254.rom", lambda d: PSU1)
            cases["swapped"] = workspace.run()[::2]
            restore(); restore_b()
            (system / "sl31254.rom").rename(system / "moved.rom")
            cases["missing firmware"] = workspace.run()[::2]
            (system / "moved.rom").rename(system / "sl31254.rom")
            (carts / "pro-football.bin").rename(carts / "moved.bin")
            cases["missing cart"] = workspace.run()[::2]
            (carts / "moved.bin").rename(carts / "pro-football.bin")
            restore = corrupt(carts / "videocart-1.bin", lambda d: d + b"x")
            cases["wrong size"] = workspace.run()[::2]
            restore()
            restore = corrupt(carts / "videocart-1.bin", flip)
            cases["flipped byte"] = workspace.run()[::2]
            restore()
        # A single title needs only its own cartridge.
        (carts / "pro-football.bin").unlink()
        self.assertEqual(workspace.run(title="video-whizball")[0], 0)
        for name in ("pin", "swapped", "missing firmware", "missing cart", "wrong size",
                     "flipped byte"):
            with self.subTest(name):
                code, err = cases[name]
                self.assertEqual(code, 1)
                self.assertTrue(err.startswith("refused: "), err)
        self.assertIn("swapped", cases["swapped"][1])
        self.assertIn("sl31254.rom", cases["missing firmware"][1])
        self.assertIn("pro-football.bin", cases["missing cart"][1])
        self.assertIn("videocart-1.bin", cases["wrong size"][1])
        self.assertIn("CRC-32", cases["flipped byte"][1])
        self.assertEqual([f.name for f in workspace.report_files()], ["report-video-whizball.json"])

    def test_unloadable_core_is_a_named_refusal_without_a_report(self):
        workspace = Workspace(self)
        junk = workspace.root / ".local" / "junk.so"
        junk.write_bytes(b"not a native library")
        code, _, err = workspace.run(core=junk, digest=hashlib.sha256(junk.read_bytes()).hexdigest())
        self.assertEqual(code, 1)
        self.assertIn("Linux x86-64", err)
        self.assertEqual(workspace.report_files(), [])

    def test_usage_errors_exit_two(self):
        workspace = Workspace(self)
        outside = workspace.root / "elsewhere"
        base = ["--core", str(workspace.core), "--sha256", workspace.digest]
        cases = {
            "missing core": ["--sha256", workspace.digest],
            "missing digest": ["--core", str(workspace.core)],
            "short digest": ["--core", str(workspace.core), "--sha256", "abc"],
            "uppercase digest": ["--core", str(workspace.core), "--sha256", workspace.digest.upper()],
            "unknown title": base + ["--title", "nope"],
            "frames too low": base + ["--observe", "--frames", "0"],
            "frames too high": base + ["--observe", "--frames", "601"],
            "frames without observe": base + ["--frames", "5"],
            "frames with all titles": base + ["--observe", "--frames", "5"],
            "report outside": base + ["--report", str(outside)],
            "report traversal": base + ["--report", str(workspace.root / ".local" / ".." / "x")],
        }
        for name, argv in cases.items():
            with self.subTest(name), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(CHECK.main(argv), 2)
        self.assertFalse(outside.exists())

    def test_report_directory_refuses_symbolic_links(self):
        workspace = Workspace(self)
        target = workspace.root / "target"
        target.mkdir()
        link = workspace.root / ".local" / "link"
        link.symlink_to(target)
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(workspace.run(report=link / "out")[0], 2)
        self.assertEqual(list(target.iterdir()), [])

    def test_core_change_during_the_run_is_refused_without_a_report(self):
        workspace = Workspace(self)
        original = CHECK.TRACE.trace

        def changed(*args, **kwargs):
            report, frames = original(*args, **kwargs)
            return {**report, "core_sha256": "0" * 64}, frames
        with mock.patch.object(CHECK.TRACE, "trace", changed):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertIn("core changed", err)
        self.assertEqual(workspace.report_files(), [])

    def test_repeat_launch_difference_is_a_violation(self):
        workspace = Workspace(self)
        original = CHECK.TRACE.trace
        calls = []

        def unstable(*args, **kwargs):
            report, frames = original(*args, **kwargs)
            calls.append(1)
            if len(calls) == 2:
                frames = frames[:-1] + [(1, 1, "different")]
            return report, frames
        with mock.patch.object(CHECK.TRACE, "trace", unstable):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertIn("repeat launch", err)

    def test_a_pre_press_difference_is_not_accepted_as_an_input_response(self):
        workspace = Workspace(self)
        original = CHECK.TRACE.trace

        def early(*args, **kwargs):
            report, frames = original(*args, **kwargs)
            if kwargs.get("inputs") is not None:
                # Force the pressed run to differ from the very first frame,
                # before the press frame.
                frames = [(0, 0, "pressed-early")] + list(frames[1:])
            return report, frames
        with mock.patch.object(CHECK.TRACE, "trace", early):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertIn("input response", err)
        self.assertIn("before the press", err)

    def test_an_early_pressed_stop_is_a_violation(self):
        workspace = Workspace(self)
        original = CHECK.TRACE.trace

        def stopped(*args, **kwargs):
            report, frames = original(*args, **kwargs)
            if kwargs.get("inputs") is not None:
                report = {**report, "frames": report["frames"] - 2,
                          "stop": {**(report["stop"] or {}), "reason": "budget"}}
                frames = frames[:-2]
            return report, frames
        with mock.patch.object(CHECK.TRACE, "trace", stopped):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertIn("input run", err)

    def test_a_zero_length_hold_still_delivers_the_press(self):
        workspace = Workspace(self)
        for title in workspace.titles.values():
            title["bounds"].update(press_hold=0, response_required=False)
        code, out, err = workspace.run(title="videocart-1")
        self.assertEqual((code, err), (0, ""), out)
        measured = json.loads(workspace.report_files()[0].read_text())["measured"]
        self.assertEqual(measured["response_frame"], GEN_PRESS_FRAME)

    def test_input_response_is_measured_and_delivery_off_violates_the_bound(self):
        workspace = Workspace(self)
        code, _, _ = workspace.run(title="videocart-1")
        self.assertEqual(code, 0)
        measured = json.loads(workspace.report_files()[0].read_text())["measured"]
        self.assertEqual((measured["response_frame"], measured["response_frames"]),
                         (GEN_PRESS_FRAME, 0))
        original = CHECK.TRACE.trace
        with mock.patch.object(
                CHECK.TRACE, "trace",
                lambda core, images, frames, capture, **kw: original(core, images, frames, capture)):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertIn("input response", err)

    def test_observe_records_measurements_without_asserting(self):
        workspace = Workspace(self)
        for title in workspace.titles.values():
            title["bounds"].update(max_first_mixed_frame=0, max_response_frames=-1)
        code, out, err = workspace.run("--observe", "--frames", "8", title="pro-football")
        self.assertEqual((code, err), (0, ""), out)
        document = json.loads(workspace.report_files()[0].read_text())
        self.assertEqual(document["mode"], "observe")
        self.assertEqual(document["violations"], [])
        self.assertEqual(document["measured"]["frames_completed"], 8)
        for key in ("first_cart_fetch_frame", "first_mixed_frame", "response_frame"):
            self.assertIn(key, document["measured"])
        self.assertNotIn("sha256\": \"", json.dumps(document["measured"]))
        code, _, _ = workspace.run(title="pro-football")
        self.assertEqual(code, 1)


class BatchTests(unittest.TestCase):
    def base_rows(self, workspace):
        return [workspace.batch_row("videocart-1", "calibrated", ["panel_key"]),
                workspace.batch_row("videocart-2", "calibrated", ["two_player"])]

    def test_batch_runs_calibrated_and_structural_rows_with_a_summary(self):
        workspace = Workspace(self)
        rows = [workspace.batch_row("videocart-1", "calibrated", ["panel_key"]),
                workspace.batch_row("videocart-2", "structural", ["two_player"])]
        path = workspace.batch_manifest(rows)
        code, out, err = workspace.run(batch=path, catalog=workspace.catalog)
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(out.splitlines(),
                         ["videocart-1: pass", "videocart-2: structural-only"])
        files = {file.name: file for file in workspace.report_files()}
        self.assertEqual(sorted(files), ["report-summary.json", "report-videocart-1.json",
                                         "report-videocart-2.json"])
        summary = json.loads(files["report-summary.json"].read_text())
        self.assertEqual(summary["batch"], "batch-test")
        self.assertEqual(summary["titles"],
                         {"total": 2, "calibrated": 1, "structural": 1,
                          "pass": 1, "violations": 0, "structural_only": 1})
        structural = json.loads(files["report-videocart-2.json"].read_text())
        self.assertEqual((structural["bounds_status"], structural["result"],
                          structural["violations"]),
                         ("structural", "structural-only", []))
        calibrated = json.loads(files["report-videocart-1.json"].read_text())
        self.assertEqual((calibrated["bounds_status"], calibrated["result"]),
                         ("calibrated", "pass"))
        for name, file in files.items():
            with self.subTest(name):
                self.assertEqual(stat.S_IMODE(file.stat().st_mode), 0o600)
                raw = file.read_bytes()
                self.assertNotIn(b"frame_sha256", raw)
                for cart in GEN_CARTS.values():
                    windows = {cart[i:i + 9] for i in range(len(cart) - 8)}
                    self.assertFalse([w for w in windows if w in raw])
        self.assertEqual(stat.S_IMODE(workspace.reports.stat().st_mode), 0o700)

    def test_manifest_refusals_name_the_row_or_the_document(self):
        workspace = Workspace(self)
        base = {"schema": "impartialkid-replay-batch-v1", "batch": "batch-test"}

        def document(rows):
            return {**base, "titles": rows}

        def mutated(change):
            rows = copy.deepcopy(self.base_rows(workspace))
            change(rows)
            return document(rows)

        cases = {
            "duplicate key": (mutated(lambda rows: rows[1].update(key="videocart-1")),
                              "videocart-1"),
            "duplicate file": (mutated(lambda rows: rows[1].update(file="videocart-1.bin")),
                               "videocart-2"),
            "unknown catalog": (mutated(lambda rows: rows[0].update(catalog="nope")),
                                "videocart-1"),
            "identity mismatch": (mutated(
                lambda rows: rows[0]["identity"].update(size=2047)), "videocart-1"),
            "calibrated without calibration": (mutated(
                lambda rows: rows[0].pop("calibration")), "videocart-1"),
            "structural with calibration": (mutated(
                lambda rows: rows[0]["bounds"].update(status="structural")), "videocart-1"),
            "missing category coverage": (mutated(
                lambda rows: [row.update(categories=[]) for row in rows]), "videocart-2"),
            "file traversal": (mutated(
                lambda rows: rows[0].update(file="../escape.bin")), "videocart-1"),
            "zero press hold": (mutated(
                lambda rows: rows[0]["bounds"].update(press_hold=0)), "press_hold"),
            "reserved summary key": (mutated(
                lambda rows: rows[0].update(key="summary")), "summary"),
            "unhashable category": (mutated(
                lambda rows: rows[0].update(categories=[{}])), "category"),
        }
        for name, (manifest, token) in cases.items():
            with self.subTest(name):
                path = workspace.root / "case.json"
                path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n",
                                encoding="utf-8")
                code, _, err = workspace.run(batch=path, catalog=workspace.catalog)
                self.assertEqual(code, 1, err)
                self.assertTrue(err.startswith("refused: "), err)
                self.assertIn(token, err)
        self.assertEqual(workspace.report_files(), [])

        malformed = workspace.root / "malformed.json"
        malformed.write_text("{", encoding="utf-8")
        code, _, err = workspace.run(batch=malformed, catalog=workspace.catalog)
        self.assertEqual(code, 1, err)
        self.assertIn(str(malformed), err)
        oversized = workspace.root / "oversized.json"
        oversized.write_bytes(b"x" * (1024 * 1024 + 1))
        code, _, err = workspace.run(batch=oversized, catalog=workspace.catalog)
        self.assertEqual(code, 1, err)
        self.assertIn(str(oversized), err)
        empty = workspace.root / "empty.json"
        empty.write_text(json.dumps(document([]), indent=2, sort_keys=True) + "\n",
                         encoding="utf-8")
        code, _, err = workspace.run(batch=empty, catalog=workspace.catalog)
        self.assertEqual(code, 1, err)
        self.assertIn(str(empty), err)


class InputAssertionReportingTests(unittest.TestCase):
    def test_a_pass_says_when_input_was_not_asserted(self):
        workspace = Workspace(self)
        for title in workspace.titles.values():
            title["bounds"]["response_required"] = False
        code, out, err = workspace.run(title="videocart-1")
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(out.splitlines(), ["videocart-1: pass", "  input: not asserted"])

    def test_a_pass_with_an_asserted_response_has_no_such_note(self):
        workspace = Workspace(self)
        code, out, err = workspace.run(title="videocart-1")
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(out.splitlines(), ["videocart-1: pass"])

    def test_only_the_videocart_titles_assert_their_input_response(self):
        for name, title in CHECK.TITLES.items():
            self.assertEqual(title["bounds"]["response_required"],
                             name in {"videocart-1", "videocart-2"}, name)

    def test_frames_override_recomputes_the_response_window(self):
        workspace = Workspace(self)
        code, out, err = workspace.run("--observe", "--frames", "10", title="pro-football")
        self.assertEqual((code, err), (0, ""), out)
        bounds = json.loads(workspace.report_files()[0].read_text())["bounds"]
        self.assertEqual((bounds["frames"], bounds["press_frame"], bounds["max_response_frames"]),
                         (10, 5, 5))


class LoadedCoreTests(unittest.TestCase):
    """The bytes that are pinned are the bytes that are loaded."""

    def private_workspace(self):
        workspace = Workspace(self)
        core = workspace.root / ".local" / "candidate.so"
        core.write_bytes(Path(CORE).read_bytes())
        return Workspace(self, core=core), core

    def test_the_core_is_loaded_from_a_private_copy_of_the_pinned_bytes(self):
        workspace, core = self.private_workspace()
        original = CHECK.TRACE.trace
        seen = []

        def spy(path, *args, **kwargs):
            seen.append((Path(path), stat.S_IMODE(Path(path).parent.stat().st_mode),
                         stat.S_IMODE(Path(path).stat().st_mode),
                         hashlib.sha256(Path(path).read_bytes()).hexdigest()))
            return original(path, *args, **kwargs)
        with mock.patch.object(CHECK.TRACE, "trace", spy):
            code, out, err = workspace.run(title="videocart-1")
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(len(seen), 3)
        for path, directory_mode, file_mode, digest in seen:
            self.assertNotEqual(path, core)
            self.assertEqual((directory_mode, file_mode, digest), (0o700, 0o600, workspace.digest))
        self.assertFalse(seen[0][0].parent.exists())

    def test_the_reported_digest_is_taken_before_the_load(self):
        workspace, core = self.private_workspace()
        original = TRACE.bind
        pinned = hashlib.sha256(core.read_bytes()).hexdigest()

        def bind_then_swap(path):
            library = original(path)
            # Replace the file with a new inode, as an installer would. Truncating
            # a mapped library in place raises SIGBUS on Linux.
            swapped = Path(path).with_name("swapped-after-the-load")
            swapped.write_bytes(b"swapped after the load")
            os.replace(swapped, path)
            return library
        with mock.patch.object(TRACE, "bind", bind_then_swap):
            report, _ = TRACE.trace(core, [PSU1, PSU2, CART], 2, None)
        self.assertEqual(report["core_sha256"], pinned)

    def test_a_swap_after_the_pin_check_does_not_change_what_runs(self):
        workspace, core = self.private_workspace()
        original = CHECK.check_core_pin

        def pin_then_swap(data, expected):
            digest = original(data, expected)
            core.write_bytes(b"swapped after the pin check")
            return digest
        with mock.patch.object(CHECK, "check_core_pin", pin_then_swap):
            code, out, err = workspace.run(title="videocart-1")
        self.assertEqual((code, err), (0, ""), out)
        self.assertEqual(len(workspace.report_files()), 1)

    def test_a_copy_that_does_not_hash_to_the_pin_is_refused_before_running(self):
        workspace, _ = self.private_workspace()
        original = CHECK.read_bounded

        def corrupted(path, limit):
            data = original(path, limit)
            return b"x" + data[1:] if path.name == "core.so" else data
        with mock.patch.object(CHECK, "read_bounded", corrupted), \
                mock.patch.object(CHECK.TRACE, "trace", side_effect=AssertionError("ran")):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertIn("private copy", err)
        self.assertEqual(workspace.report_files(), [])

    def test_the_private_copy_is_removed_after_a_failed_run(self):
        workspace, _ = self.private_workspace()
        base = workspace.root / ".local" / "retail-boot"
        with mock.patch.object(CHECK.TRACE, "trace", side_effect=ValueError("boom")):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertEqual(list(base.iterdir()), [])


class LoadFailureTests(unittest.TestCase):
    def test_a_missing_symbol_is_reported_by_name_not_as_a_host_problem(self):
        workspace = Workspace(self)
        real = TRACE.c.CDLL

        class Lacking:
            def __init__(self, path):
                self.library = real(path)

            def __getattr__(self, name):
                if name == "ik_machine_set_channel_f_input":
                    raise AttributeError(name)
                return getattr(self.library, name)
        with mock.patch.object(CHECK.TRACE.c, "CDLL", Lacking):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertIn("ik_machine_set_channel_f_input", err)
        self.assertNotIn("Linux x86-64", err)
        self.assertEqual(workspace.report_files(), [])

    def test_an_attribute_error_after_the_load_is_a_bug_not_a_load_failure(self):
        workspace = Workspace(self)
        with mock.patch.object(CHECK.TRACE, "trace", side_effect=AttributeError("bug")):
            with self.assertRaises(AttributeError):
                workspace.run(title="videocart-1")

    def test_an_os_error_after_the_load_is_not_called_a_load_failure(self):
        workspace = Workspace(self)
        with mock.patch.object(CHECK.TRACE, "trace", side_effect=OSError(2, "vanished")):
            code, _, err = workspace.run(title="videocart-1")
        self.assertEqual(code, 1)
        self.assertNotIn("could not be loaded", err)
        self.assertNotIn("Linux x86-64", err)
        self.assertTrue(err.startswith("refused: "), err)

    def test_an_unloadable_core_still_names_the_host_requirement(self):
        workspace = Workspace(self)
        junk = workspace.root / ".local" / "junk.so"
        junk.write_bytes(b"not a native library")
        code, _, err = workspace.run(core=junk, digest=hashlib.sha256(junk.read_bytes()).hexdigest())
        self.assertEqual(code, 1)
        self.assertIn("could not be loaded", err)
        self.assertIn("Linux x86-64", err)


class BoundsTests(unittest.TestCase):
    @staticmethod
    def at_limit(bounds, size):
        address = bounds["first_cart_fetch_address"]
        observed = {
            "frames_completed": bounds["frames"], "stop_reason": "frame",
            "first_cart_fetch_frame": bounds["max_first_cart_fetch_frame"],
            "first_cart_fetch_address": address if address is not None else CHECK.CART_BASE,
            "first_mixed_frame": bounds["max_first_mixed_frame"], "repeat_equal": True,
            "response_frames": bounds["max_response_frames"],
        }
        return observed, {**bounds, "cart_size": size, "response_required": True}

    def test_limits_hold_and_each_tightened_bound_reports_exactly_itself(self):
        for name, title in CHECK.TITLES.items():
            observed, bounds = self.at_limit(title["bounds"], title["size"])
            self.assertEqual(CHECK.evaluate(observed, bounds), [], name)
            tightened = {
                "frames completed": ("frames", -1),
                "first cart fetch frame": ("max_first_cart_fetch_frame", -1),
                "first mixed frame": ("max_first_mixed_frame", -1),
                "input response": ("max_response_frames", -1),
            }
            if bounds["first_cart_fetch_address"] is not None:
                tightened["first cart fetch address"] = ("first_cart_fetch_address", 1)
            for expected, (key, delta) in tightened.items():
                with self.subTest(f"{name} {expected}"):
                    found = CHECK.evaluate(observed, {**bounds, key: bounds[key] + delta})
                    self.assertEqual(len(found), 1, found)
                    self.assertIn(expected, found[0])

    def test_cart_window_stop_reason_and_repeat_bounds(self):
        for name, title in CHECK.TITLES.items():
            bounds = {**title["bounds"], "cart_size": title["size"], "response_required": False,
                      "first_cart_fetch_address": None}
            last = CHECK.CART_BASE + title["size"] - 1
            observed, _ = self.at_limit(title["bounds"], title["size"])
            observed["first_cart_fetch_address"] = last
            self.assertEqual(CHECK.evaluate(observed, bounds), [], name)
            tight = CHECK.evaluate(observed, {**bounds, "cart_size": title["size"] - 1})
            self.assertEqual(len(tight), 1)
            self.assertIn("cart window", tight[0])
            low = CHECK.evaluate({**observed, "first_cart_fetch_address": CHECK.CART_BASE - 1}, bounds)
            self.assertEqual(len(low), 1)
            for key, value, expected in (("stop_reason", "budget", "stop reason"),
                                         ("repeat_equal", False, "repeat launch")):
                found = CHECK.evaluate({**observed, key: value}, bounds)
                self.assertEqual(len(found), 1, found)
                self.assertIn(expected, found[0])

    def test_missing_observations_are_violations_and_missing_response_is_tolerated_when_optional(self):
        title = CHECK.TITLES["video-whizball"]
        observed, bounds = self.at_limit(title["bounds"], title["size"])
        missing = {**observed, "first_cart_fetch_frame": None, "first_cart_fetch_address": None,
                   "first_mixed_frame": None, "response_frames": None}
        found = CHECK.evaluate(missing, bounds)
        self.assertEqual(len(found), 3, found)
        optional = CHECK.evaluate(missing, {**bounds, "response_required": False})
        self.assertEqual(len(optional), 2, optional)
        self.assertFalse([v for v in optional if "input response" in v])
        far = {**observed, "response_frames": 10 ** 6}
        self.assertEqual(CHECK.evaluate(far, {**bounds, "response_required": False}), [])


WHIZBALL_PATH = ROOT / "tools" / "whizball-retroarch.py"
WHIZBALL_SCRIPT = ROOT / "tools" / "check-whizball.sh"


@contextlib.contextmanager
def image_library_blocked():
    saved = {name: sys.modules.get(name) for name in ("PIL", "PIL.Image", "PIL.ImageGrab")}
    try:
        for name in saved:
            sys.modules[name] = None
        yield
    finally:
        for name, module in saved.items():
            if module is None:
                sys.modules.pop(name, None)
            else:
                sys.modules[name] = module


def load_whizball():
    saved = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        with image_library_blocked():
            return load_tool("whizball-retroarch.py", "whizball_retroarch_under_test")
    finally:
        sys.dont_write_bytecode = saved


class WhizballTests(unittest.TestCase):
    CART_CRC = 0x65FDFE49

    def media(self):
        temp = tempfile.TemporaryDirectory(prefix="whizball-test-")
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        files = {
            "psu1": forge_crc((b"psu-one" * 20).ljust(1020, b"\1"), 0x04694ED9),
            "psu2": forge_crc((b"psu-two" * 20).ljust(1020, b"\1"), 0x9C047BA3),
            "cart": forge_crc((b"cart" * 100).ljust(3068, b"\1"), self.CART_CRC),
        }
        paths = {}
        for name, data in files.items():
            paths[name] = root / f"{name}.bin"
            paths[name].write_bytes(data)
        core = root / "core.so"
        core.write_bytes(b"generated core")
        return root, paths, core, hashlib.sha256(core.read_bytes()).hexdigest()

    def test_runner_imports_without_the_image_library(self):
        tree = ast.parse(WHIZBALL_PATH.read_text())
        for node in tree.body:
            if isinstance(node, ast.Import):
                self.assertNotIn("PIL", [a.name.split(".")[0] for a in node.names])
            if isinstance(node, ast.ImportFrom):
                self.assertNotEqual((node.module or "").split(".")[0], "PIL")
        module = load_whizball()
        self.addCleanup(sys.modules.pop, "whizball_retroarch_under_test", None)
        self.assertTrue(callable(module.check_inputs))

    def test_input_pins_equal_the_public_header(self):
        module = load_whizball()
        self.addCleanup(sys.modules.pop, "whizball_retroarch_under_test", None)
        root, paths, core, digest = self.media()
        media = (paths["psu1"], paths["psu2"], paths["cart"])
        module.check_inputs(core, digest, media)
        with self.assertRaisesRegex(ValueError, "Candidate SHA-256 mismatch"):
            module.check_inputs(core, "0" * 64, media)
        for index in range(3):
            original = media[index].read_bytes()
            for bad in (original[:-1], original + b"\0",
                        original[:5] + bytes([original[5] ^ 1]) + original[6:]):
                media[index].write_bytes(bad)
                with self.assertRaisesRegex(ValueError, "Size or CRC mismatch"):
                    module.check_inputs(core, digest, media)
            media[index].write_bytes(original)
        media_header = MEDIA_HEADER.read_text().lower()
        catalog_header = CATALOG_HEADER.read_text().lower()
        for crc in ("0x04694ed9", "0x9c047ba3"):
            self.assertIn(crc, media_header)
        self.assertIn("0x65fdfe49", catalog_header)

    def test_profile_is_isolated(self):
        module = load_whizball()
        self.addCleanup(sys.modules.pop, "whizball_retroarch_under_test", None)
        root, paths, _, _ = self.media()
        target = root / "profile"
        config, env = module.profile(target, (paths["psu1"], paths["psu2"]))
        text = config.read_text()
        for key in ("savefile_directory", "savestate_directory", "system_directory"):
            match = re.search(rf'^{key} = "([^"]+)"$', text, re.M)
            self.assertTrue(match and Path(match.group(1)).parent == target, key)
        for name in ("saves", "states", "playlists", "remaps", "overrides"):
            self.assertEqual(list((target / name).iterdir()), [])
        for index in (31253, 31254):
            for suffix in ("rom", "bin"):
                self.assertTrue((target / "system" / f"sl{index}.{suffix}").is_symlink())
        self.assertEqual(env["HOME"], str(target))

    def wrapper(self, *args, path=None):
        env = dict(os.environ)
        if path:
            env["PATH"] = f"{path}{os.pathsep}{env['PATH']}"
        return subprocess.run(["bash", str(WHIZBALL_SCRIPT), *args], capture_output=True,
                              text=True, env=env, timeout=25)

    def test_wrapper_argument_handling(self):
        root, paths, core, digest = self.media()
        layout = root / "layout"
        (layout / "system").mkdir(parents=True)
        (layout / "carts").mkdir()
        (layout / "system" / "sl31253.rom").write_bytes(paths["psu1"].read_bytes())
        (layout / "system" / "sl31254.rom").write_bytes(paths["psu2"].read_bytes())
        reports = root / "reports"
        args = ["--core", str(core), "--sha256", digest, "--media", str(layout),
                "--reports", str(reports)]
        missing = self.wrapper(*args)
        self.assertEqual(missing.returncode, 1, missing.stderr)
        self.assertIn("Missing input", missing.stderr)
        self.assertFalse(reports.exists())
        (layout / "carts" / "video-whizball.bin").write_bytes(paths["cart"].read_bytes())
        bad = self.wrapper("--core", str(core), "--sha256", "XYZ", "--media", str(layout),
                           "--reports", str(reports))
        self.assertEqual(bad.returncode, 2)
        self.assertFalse(reports.exists())
        unknown = self.wrapper("--bogus")
        self.assertEqual(unknown.returncode, 2)
        self.assertIn("--reports", unknown.stderr)

    def test_wrapper_writes_its_run_directory_under_the_override(self):
        root, paths, core, digest = self.media()
        layout = root / "layout"
        (layout / "system").mkdir(parents=True)
        (layout / "carts").mkdir()
        (layout / "system" / "sl31253.rom").write_bytes(paths["psu1"].read_bytes())
        (layout / "system" / "sl31254.rom").write_bytes(paths["psu2"].read_bytes())
        (layout / "carts" / "video-whizball.bin").write_bytes(paths["cart"].read_bytes())
        stubs = root / "stubs"
        stubs.mkdir()
        stub = stubs / "docker"
        stub.write_text("#!/bin/sh\nexit 1\n")
        stub.chmod(0o755)
        default = ROOT / ".local" / "retail-boot" / "whizball-checks"
        before = sorted(p.name for p in default.iterdir()) if default.exists() else None
        reports = root / "reports"
        result = self.wrapper("--container", "--core", str(core), "--sha256", digest,
                              "--media", str(layout), "--reports", str(reports), path=str(stubs))
        self.assertEqual(result.returncode, 1, result.stderr)
        runs = list(reports.glob("run.*"))
        self.assertEqual(len(runs), 1)
        self.assertTrue((runs[0] / "image.log").exists())
        after = sorted(p.name for p in default.iterdir()) if default.exists() else None
        self.assertEqual(before, after)


    def checkout_copy(self):
        """A throwaway checkout holding a copy of the wrapper, so confinement is judged there."""
        root, paths, core, digest = self.media()
        checkout = root / "checkout"
        (checkout / "tools").mkdir(parents=True)
        (checkout / ".local").mkdir()
        for name in ("check-whizball.sh", "whizball-retroarch.py", "whizball-retroarch.Dockerfile"):
            (checkout / "tools" / name).write_bytes((ROOT / "tools" / name).read_bytes())
        layout = root / "layout"
        (layout / "system").mkdir(parents=True)
        (layout / "carts").mkdir()
        (layout / "system" / "sl31253.rom").write_bytes(paths["psu1"].read_bytes())
        (layout / "system" / "sl31254.rom").write_bytes(paths["psu2"].read_bytes())
        (layout / "carts" / "video-whizball.bin").write_bytes(paths["cart"].read_bytes())
        stubs = root / "stubs"
        stubs.mkdir()
        (stubs / "docker").write_text("#!/bin/sh\nexit 1\n")
        (stubs / "docker").chmod(0o755)

        def run(reports):
            env = dict(os.environ, PATH=f"{stubs}{os.pathsep}{os.environ['PATH']}")
            return subprocess.run(
                ["bash", str(checkout / "tools" / "check-whizball.sh"), "--container",
                 "--core", str(core), "--sha256", digest, "--media", str(layout),
                 "--reports", str(reports)],
                capture_output=True, text=True, env=env, timeout=25)
        return root, checkout, run

    def test_reports_inside_local_are_accepted(self):
        _, checkout, run = self.checkout_copy()
        reports = checkout / ".local" / "somewhere" / "reports"
        result = run(reports)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(len(list(reports.glob("run.*"))), 1)

    def test_reports_inside_the_checkout_but_outside_local_are_refused(self):
        _, checkout, run = self.checkout_copy()
        for label, relative in (("tracked tree", "docs/reports"), ("checkout root", "reports"),
                                ("local itself", ".local"), ("dot dot escape", ".local/../docs/x")):
            with self.subTest(label):
                result = run(checkout / relative)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("--reports", result.stderr)
                self.assertFalse((checkout / "docs").exists())
                self.assertFalse((checkout / "reports").exists())
                self.assertEqual(list((checkout / ".local").iterdir()), [])

    def test_reports_through_a_symbolic_link_are_refused(self):
        root, checkout, run = self.checkout_copy()
        elsewhere = root / "elsewhere"
        elsewhere.mkdir()
        (checkout / ".local" / "link").symlink_to(elsewhere)
        result = run(checkout / ".local" / "link" / "out")
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(list(elsewhere.iterdir()), [])
        (checkout / "docs").mkdir()
        (root / "outer").mkdir()
        (root / "outer" / "into-checkout").symlink_to(checkout / "docs")
        result = run(root / "outer" / "into-checkout" / "out")
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(list((checkout / "docs").iterdir()), [])


def main():
    global CORE
    CORE = sys.argv.pop(1)
    unittest.main(verbosity=1)


if __name__ == "__main__":
    main()
