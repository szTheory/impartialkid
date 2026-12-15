#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the archived core's trace interface with project-authored bytes."""

import json
import runpy
import subprocess
import sys
import tempfile
from pathlib import Path


def main(core):
    probe = Path(__file__).resolve().parents[1] / "tools" / "trace-channel-f-boot.py"
    compare_frames = runpy.run_path(str(probe))["compare_frames"]
    blank_frame = (102, 58, "blank")
    mixed_frame = (102, 58, "mixed")
    assert compare_frames([blank_frame, mixed_frame], [blank_frame]) == {
        "first_video_difference": None,
        "first_frame_availability_difference": 2,
    }
    assert compare_frames([blank_frame], [mixed_frame]) == {
        "first_video_difference": 1,
        "first_frame_availability_difference": None,
    }

    with tempfile.TemporaryDirectory(prefix="impartialkid-trace-test-") as temp:
        root = Path(temp)
        psu1, psu2, cart = (root / name for name in ("psu1.bin", "psu2.bin", "cart.bin"))
        # Set QU and QL, then transfer control with LR P0,Q.
        psu1.write_bytes(bytes.fromhex("20 08 06 20 02 07 0d").ljust(1024, b"\x2b"))
        psu2.write_bytes(b"\x2b" * 1024)
        # Draw a visible cell, then loop on an unconditional relative branch.
        cart.write_bytes(bytes.fromhex("2b 2b 20 7b b4 20 3b b5 20 3f b1 20 20 b0 90 ff"))
        argv = [
            sys.executable, str(probe), "--core", core, "--baseline-core", core,
            "--psu1", str(psu1), "--psu2", str(psu2), "--cart", str(cart),
            "--frames", "3", "--require-mixed-frame",
        ]
        result = subprocess.run(argv, check=True, capture_output=True, text=True)
        report = json.loads(result.stdout)
        assert report["first_cart_fetch"] == {"frame": 1, "address": "0802"}
        assert report["first_mixed_frame"] == 1
        assert report["frames"] == 3
        assert report["baseline"]["core_sha256"] == report["core_sha256"]
        assert report["comparison"] == {
            "first_video_difference": None,
            "first_frame_availability_difference": None,
        }

        cart.write_bytes(bytes.fromhex("2b 2b 90 ff"))
        result = subprocess.run(argv, capture_output=True, text=True)
        report = json.loads(result.stdout)
        assert result.returncode == 1
        assert report["frames"] == 3
        assert report["first_mixed_frame"] is None
        assert report["baseline"]["first_mixed_frame"] is None

    print("Archived native boot trace distinguished generated drawing from uniform output.")


if __name__ == "__main__":
    main(sys.argv[1])
