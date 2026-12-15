#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check scripted input delivery and the retained boot checks with generated media.

The first command-line argument is the path of the built core. Remaining
arguments select test classes, as with unittest.
"""

import ast
import importlib.util
import json
import os
import re
import stat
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


def main():
    global CORE
    CORE = sys.argv.pop(1)
    unittest.main(verbosity=1)


if __name__ == "__main__":
    main()
