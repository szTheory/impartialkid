#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Owner-local boot and input check for a four-title Channel F replay batch.

Pins the core by SHA-256 (there is no default pin), checks the firmware pair and
each cartridge by exact size and CRC-32, then runs the core through its native
interface and asserts bounds on the boot and on the response to scripted input.

The default batch is catalog/replay-batch-1.json; --batch reloads another
manifest. A calibrated row asserts its bounds. A structural row is an
observation recorded as structural-only and never a pass. Videocart 1 and
Videocart 2 assert their panel Start response; Video Whizball and Pro Football
report that input is not asserted. Use --observe to record measurements without
asserting the bounds. Reports hold measurements only, with no media bytes,
pixels or per-frame hashes.

Exit status: 0 pass, 1 refusal or violation, 2 usage.
"""

import argparse
import contextlib
import hashlib
import importlib.util
import json
import os
import re
import sys
import tempfile
import zlib
from pathlib import Path


def load_trace_tool():
    """Load the trace tool by path, registering the module before executing it."""
    name = "trace_channel_f_boot"
    path = Path(__file__).resolve().with_name("trace-channel-f-boot.py")
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def load_manifest_tool():
    """Load the manifest validator by path, registering it before execution."""
    name = "replay_manifest"
    path = Path(__file__).resolve().with_name("replay_manifest.py")
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


TRACE = load_trace_tool()
replay_manifest = load_manifest_tool()

CHECKOUT_ROOT = Path(__file__).resolve().parents[1]
CART_BASE = 0x0800
MAX_CORE_BYTES = 64 * 1024 * 1024
MIN_FRAMES, MAX_FRAMES = 1, 600
PANEL_START = 0x08
PRESS_HOLD_FRAMES = 20

# Name, file, size and CRC-32 of the two original firmware images.
FIRMWARE = (
    ("PSU 1", "sl31253.rom", 1024, 0x04694ed9),
    ("PSU 2", "sl31254.rom", 1024, 0x9c047ba3),
)


def default_batch():
    """The committed batch manifest, resolved against the current checkout."""
    return CHECKOUT_ROOT / "catalog" / "replay-batch-1.json"


def default_catalog():
    """The committed catalog that every manifest row must agree with."""
    return CHECKOUT_ROOT / "catalog" / "channel_f_catalog.json"


# This is the committed four-title batch, not the admitted set. Each row's
# identity comes from catalog/channel_f_catalog.json and its bounds and
# calibration provenance from catalog/replay-batch-1.json. --batch reloads
# another manifest; a structural row is an observation and never a pass.
TITLES = replay_manifest.titles_from_batch(
    replay_manifest.load_batch(default_batch(), default_catalog()))


class Refusal(Exception):
    """The check cannot run or its identity or pin does not hold."""


class UsageError(Exception):
    pass


def check_identity(data, label, size, crc):
    if not data:
        raise Refusal(f"{label} is empty")
    if len(data) != size:
        raise Refusal(f"{label} has {len(data)} bytes; expected {size}")
    if zlib.crc32(data) & 0xffffffff != crc:
        raise Refusal(f"{label} does not match the expected CRC-32 {crc:08x}")


def check_core_pin(core_bytes, expected):
    digest = hashlib.sha256(core_bytes).hexdigest()
    if digest != expected:
        raise Refusal("core SHA-256 does not match the required pin")
    return digest


@contextlib.contextmanager
def private_core_copy(core_bytes, pin):
    """Yield the path of a private copy of the pinned bytes, hashed as written.

    The copy lives in a 0700 directory under .local, so the file that is hashed
    here is the file the trace tool loads and no other process can swap it."""
    base = CHECKOUT_ROOT / ".local" / "retail-boot"
    try:
        os.makedirs(base, mode=0o700, exist_ok=True)
        directory = Path(tempfile.mkdtemp(prefix="core-", dir=base))
    except OSError:
        raise Refusal("a private directory for the core could not be made") from None
    path = directory / "core.so"
    try:
        try:
            os.chmod(directory, 0o700)
            descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL
                                 | getattr(os, "O_NOFOLLOW", 0), 0o600)
            with os.fdopen(descriptor, "wb") as output:
                output.write(core_bytes)
            copied = read_bounded(path, MAX_CORE_BYTES)
        except OSError:
            raise Refusal("the private copy of the core could not be written") from None
        if hashlib.sha256(copied).hexdigest() != pin:
            raise Refusal("the private copy of the core does not match the required pin")
        yield path
    finally:
        with contextlib.suppress(OSError):
            os.unlink(path)
        with contextlib.suppress(OSError):
            os.rmdir(directory)


def evaluate(observed, bounds):
    """Return the list of violations of the numeric bounds."""
    found = []
    if observed["frames_completed"] != bounds["frames"]:
        found.append(f"frames completed {observed['frames_completed']}; expected {bounds['frames']}")
    if observed["stop_reason"] != "frame":
        found.append(f"stop reason {observed['stop_reason']}; expected frame")
    fetch_frame = observed["first_cart_fetch_frame"]
    address = observed["first_cart_fetch_address"]
    if fetch_frame is None:
        found.append("first cart fetch frame: the cartridge was never fetched")
    elif fetch_frame > bounds["max_first_cart_fetch_frame"]:
        found.append(f"first cart fetch frame {fetch_frame} exceeds "
                     f"{bounds['max_first_cart_fetch_frame']}")
    if address is not None:
        if bounds["first_cart_fetch_address"] is not None and \
                address != bounds["first_cart_fetch_address"]:
            found.append(f"first cart fetch address {address:04x}; expected "
                         f"{bounds['first_cart_fetch_address']:04x}")
        if not CART_BASE <= address < CART_BASE + bounds["cart_size"]:
            found.append(f"cart window: first cart fetch address {address:04x} is outside "
                         f"the cartridge window")
    mixed = observed["first_mixed_frame"]
    if mixed is None:
        found.append("first mixed frame: no row ever held two colors")
    elif mixed > bounds["max_first_mixed_frame"]:
        found.append(f"first mixed frame {mixed} exceeds {bounds['max_first_mixed_frame']}")
    if not observed["repeat_equal"]:
        found.append("repeat launch: two cold launches produced different frames")
    if bounds["response_required"]:
        if observed.get("response_before_press"):
            found.append("input response: the pressed run differs before the press frame")
        else:
            response = observed["response_frames"]
            if response is None:
                found.append("input response: the press changed no frame")
            elif response > bounds["max_response_frames"]:
                found.append(f"input response {response} frames after the press exceeds "
                             f"{bounds['max_response_frames']}")
    # The pressed run is the one the harness exists to validate. A pressed run
    # that stops early (or for another reason) cannot stand in for the control.
    pressed_frames = observed.get("pressed_frames_completed")
    if pressed_frames is not None and pressed_frames != observed["frames_completed"]:
        found.append(f"input run frames completed {pressed_frames}; "
                     f"expected {observed['frames_completed']}")
    pressed_stop = observed.get("pressed_stop_reason")
    if pressed_stop is not None and pressed_stop != observed["stop_reason"]:
        found.append(f"input run stop reason {pressed_stop}; "
                     f"expected {observed['stop_reason']}")
    return found


def observe(core, images, press, frames):
    """Run the control twice and the press run once through the native core.

    press is (pattern, press_frame, hold). Returns the measurements and the core
    digests the trace route reported for each run.
    """
    pattern, press_frame, hold = press
    # A zero-length hold must not overwrite its own press with a release at the
    # same frame: the release only means something after a real hold.
    inputs = {press_frame: pattern}
    if hold > 0:
        inputs[press_frame + hold] = (0, 0, 0)
    control_a, frames_a = TRACE.trace(core, images, frames, None)
    control_b, frames_b = TRACE.trace(core, images, frames, None)
    pressed, frames_p = TRACE.trace(core, images, frames, None, inputs=inputs)
    digests = [report["core_sha256"] for report in (control_a, control_b, pressed)]
    fetch = control_a["first_cart_fetch"]
    stop = control_a["stop"] or {}
    pressed_stop = pressed["stop"] or {}
    response = TRACE.compare_frames(frames_p, frames_a)["first_video_difference"]
    # A difference before the press frame cannot be the press's response.
    before_press = response is not None and response < press_frame
    observed = {
        "frames_completed": control_a["frames"],
        "stop_reason": stop.get("reason"),
        "pressed_frames_completed": pressed["frames"],
        "pressed_stop_reason": pressed_stop.get("reason"),
        "first_cart_fetch_frame": fetch["frame"] if fetch else None,
        "first_cart_fetch_address": int(fetch["address"], 16) if fetch else None,
        "first_mixed_frame": control_a["first_mixed_frame"],
        "repeat_equal": frames_a == frames_b,
        "response_frame": response,
        "response_frames": None if response is None or before_press else response - press_frame,
        "response_before_press": before_press,
    }
    return observed, digests


def read_bounded(path, limit):
    if not path.is_file():
        raise Refusal(f"missing file {path.name}")
    with path.open("rb") as source:
        data = source.read(limit + 1)
    if len(data) > limit:
        raise Refusal(f"{path.name} is larger than {limit} bytes")
    return data


def load_firmware(media):
    images = []
    for label, name, size, crc in FIRMWARE:
        data = read_bounded(media / "system" / name, size)
        try:
            check_identity(data, f"{label} ({name})", size, crc)
        except Refusal:
            for other_label, _, other_size, other_crc in FIRMWARE:
                if other_label != label and len(data) == other_size and \
                        zlib.crc32(data) & 0xffffffff == other_crc:
                    raise Refusal(f"{label} ({name}) holds the other PSU image; "
                                  f"the pair is swapped") from None
            raise
        images.append(data)
    return images


def load_cart(media, title):
    data = read_bounded(media / "carts" / title["file"], title["size"])
    check_identity(data, f"{title['label']} ({title['file']})", title["size"], title["crc"])
    return data


def safe_report_dir(argument):
    """Return an absolute report directory under the checkout's .local, or refuse."""
    root = Path(os.path.abspath(CHECKOUT_ROOT))
    path = Path(os.path.abspath(argument))
    try:
        relative = path.relative_to(root)
    except ValueError:
        raise UsageError("--report must lie under a .local directory of the checkout") from None
    if not relative.parts or relative.parts[0] != ".local" or len(relative.parts) < 2:
        raise UsageError("--report must lie under a .local directory of the checkout")
    walk = root
    for part in relative.parts:
        walk = walk / part
        if walk.is_symlink():
            raise UsageError("--report passes through a symbolic link")
    return path


def write_report(directory, name, document):
    os.makedirs(directory, mode=0o700, exist_ok=True)
    os.chmod(directory, 0o700)
    target = directory / f"report-{name}.json"
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | getattr(os, "O_NOFOLLOW", 0)
    descriptor = os.open(target, flags, 0o600)
    with os.fdopen(descriptor, "w") as output:
        os.fchmod(output.fileno(), 0o600)
        json.dump(document, output, indent=2, sort_keys=True)
        output.write("\n")
    return target


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise UsageError(message)


def build_parser():
    parser = Parser(description=__doc__.split("\n\n")[0], add_help=True)
    parser.add_argument("--core", type=Path, required=True)
    parser.add_argument("--sha256", required=True, help="required SHA-256 of the core")
    parser.add_argument("--media", type=Path,
                        help="directory with system/ and carts/ (default under .local)")
    parser.add_argument("--title", default="all")
    parser.add_argument("--report", type=Path,
                        help="report directory under a .local directory of the checkout")
    parser.add_argument("--frames", type=int, metavar="1..600")
    parser.add_argument("--observe", action="store_true",
                        help="record measurements without asserting the bounds")
    parser.add_argument("--batch", type=Path,
                        help="replay batch manifest to run instead of the committed default")
    parser.add_argument("--catalog", type=Path,
                        help="catalog a batch manifest is validated against")
    return parser


def parse(argv):
    options = build_parser().parse_args(argv)
    if not re.fullmatch(r"[0-9a-f]{64}", options.sha256):
        raise UsageError("--sha256 must be a lowercase 64-digit SHA-256")
    if options.batch is not None and options.frames is not None:
        raise UsageError("--frames is accepted only without --batch")
    batch = None
    if options.batch is not None:
        try:
            batch = replay_manifest.load_batch(
                options.batch, options.catalog or default_catalog())
        except replay_manifest.Refusal as error:
            raise Refusal(str(error)) from None
        known = replay_manifest.titles_from_batch(batch)
    else:
        known = TITLES
    if options.title != "all" and options.title not in known:
        raise UsageError("--title must be all or one of " + ", ".join(known))
    if options.frames is not None:
        if not options.observe:
            raise UsageError("--frames is accepted only with --observe")
        if options.title == "all":
            raise UsageError("--frames needs a single --title")
        if not MIN_FRAMES <= options.frames <= MAX_FRAMES:
            raise UsageError("--frames must be between 1 and 600")
    media = options.media or CHECKOUT_ROOT / ".local" / "deck-retail-comparison"
    report = options.report or CHECKOUT_ROOT / ".local" / "retail-boot" / "retail-checks"
    return options, media, safe_report_dir(report), batch


def run_title(core, options, name, title, images, pin):
    bounds = {**title["bounds"], "cart_size": title["size"]}
    status = title.get("bounds_status", "calibrated")
    frames = bounds["frames"]
    press_frame = bounds["press_frame"]
    if options.observe and options.frames is not None:
        frames = options.frames
        press_frame = max(1, frames // 2)
        bounds = {**bounds, "frames": frames, "press_frame": press_frame,
                  "max_response_frames": frames - press_frame}
    press = (tuple(bounds["press"]), press_frame, bounds["press_hold"])
    try:
        observed, digests = observe(core, images, press, frames)
    except TRACE.CoreLoadError as error:
        if error.symbol:
            raise Refusal(f"the core lacks the native symbol {error.symbol}") from None
        raise Refusal("the core could not be loaded on this host; the pinned core "
                      "needs a Linux x86-64 host") from None
    except OSError as error:
        raise Refusal(f"native boot failed: {error.strerror or 'a file operation failed'}") from None
    except ValueError as error:
        raise Refusal(f"native boot failed: {error}") from None
    if any(digest != pin for digest in digests):
        raise Refusal("the core changed during the run")
    complete = (
        observed["frames_completed"] == frames and observed["stop_reason"] == "frame"
        and observed["pressed_frames_completed"] == frames
        and observed["pressed_stop_reason"] == "frame")
    if status == "structural":
        if not complete:
            raise Refusal(f"{title['label']} did not complete {frames} frames")
        violations = []
        result = "structural-only"
    elif options.observe:
        if not complete:
            raise Refusal(f"{title['label']} did not complete {frames} frames")
        violations = []
        result = "observed"
    else:
        violations = evaluate(observed, bounds)
        result = "pass" if not violations else "violations"
    document = {
        "core_sha256": pin,
        "title": name,
        "identity": {"size": title["size"], "crc32": f"{title['crc']:08x}"},
        "mode": "observe" if options.observe or status == "structural" else "assert",
        "bounds_status": status,
        "checkpoint": title.get("checkpoint"),
        "categories": list(title.get("categories", [])),
        "calibration": title.get("calibration"),
        "result": result,
        "measured": observed,
        "bounds": {key: list(value) if isinstance(value, tuple) else value
                   for key, value in bounds.items()},
        "violations": violations,
    }
    return document, violations


def main(argv=None):
    try:
        options, media, report_dir, batch = parse(sys.argv[1:] if argv is None else argv)
    except UsageError as error:
        print(f"usage: {error}", file=sys.stderr)
        return 2
    except Refusal as error:
        print(f"refused: {error}", file=sys.stderr)
        return 1
    try:
        core_bytes = read_bounded(options.core, MAX_CORE_BYTES)
        pin = check_core_pin(core_bytes, options.sha256)
        firmware = load_firmware(media)
        titles = replay_manifest.titles_from_batch(batch) if batch is not None else TITLES
        names = list(titles) if options.title == "all" else [options.title]
        carts = {name: load_cart(media, titles[name]) for name in names}
        documents = []
        with private_core_copy(core_bytes, pin) as core:
            for name in names:
                document, violations = run_title(core, options, name, titles[name],
                                                 [*firmware, carts[name]], pin)
                documents.append((name, document, violations))
    except Refusal as error:
        print(f"refused: {error}", file=sys.stderr)
        return 1
    failed = False
    for name, document, violations in documents:
        write_report(report_dir, name, document)
        print(f"{name}: {document['result']}")
        if document["result"] == "pass" and not document["bounds"]["response_required"]:
            print("  input: not asserted")
        for violation in violations:
            print(f"  {violation}", file=sys.stderr)
        failed = failed or bool(violations)
    if batch is not None:
        # report-summary.json is written through the same confined writer.
        summary = replay_manifest.build_summary(
            batch, pin, "observe" if options.observe else "assert",
            [{"key": name, "bounds_status": document["bounds_status"],
              "result": document["result"], "violations": violations}
             for name, document, violations in documents])
        write_report(report_dir, "summary", summary)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
