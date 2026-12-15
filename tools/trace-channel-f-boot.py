#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Trace a bounded, no-input Channel F boot through an existing core's native API.

The command line always runs with no input. Library callers can pass a mapping
of frame number to (panel, right hand, left hand) pressed masks to trace() to
script input for generated media.
"""

import argparse
import ctypes as c
import hashlib
import json
import os
import sys
import tempfile
from pathlib import Path


class Allocator(c.Structure):
    _fields_ = [("allocate", c.c_void_p), ("release", c.c_void_p), ("context", c.c_void_p)]


class Span(c.Structure):
    _fields_ = [("data", c.c_void_p), ("size", c.c_size_t)]


class Media(c.Structure):
    _fields_ = [("psu1", Span), ("psu2", Span), ("cart", Span)]


class Run(c.Structure):
    _fields_ = [
        ("status", c.c_int), ("stop", c.c_int), ("cycles", c.c_uint64),
        ("has_fetch", c.c_int), ("has_cart", c.c_int),
        ("first_fetch", c.c_uint16), ("first_cart_fetch", c.c_uint16),
        ("last_fetch", c.c_uint16), ("opcode", c.c_uint8), ("frame", c.c_int),
        ("pc", c.c_uint16), ("pc1", c.c_uint16),
        ("dc0", c.c_uint16), ("dc1", c.c_uint16),
    ]


class Input(c.Structure):
    _fields_ = [("panel", c.c_uint8), ("right_hand", c.c_uint8), ("left_hand", c.c_uint8)]


class Video(c.Structure):
    _fields_ = [
        ("format", c.c_int), ("width", c.c_uint32), ("height", c.c_uint32),
        ("pitch", c.c_size_t), ("size", c.c_size_t),
    ]


class Game(c.Structure):
    _fields_ = [
        ("path", c.c_char_p), ("data", c.c_void_p),
        ("size", c.c_size_t), ("meta", c.c_char_p),
    ]


class GameGeometry(c.Structure):
    _fields_ = [
        ("base_width", c.c_uint), ("base_height", c.c_uint),
        ("max_width", c.c_uint), ("max_height", c.c_uint),
        ("aspect_ratio", c.c_float),
    ]


class SystemTiming(c.Structure):
    _fields_ = [("fps", c.c_double), ("sample_rate", c.c_double)]


class SystemAVInfo(c.Structure):
    _fields_ = [("geometry", GameGeometry), ("timing", SystemTiming)]


STOP = {
    0: "none", 1: "budget", 2: "frame", 3: "illegal-opcode",
    4: "unmapped-fetch", 5: "unmapped-data",
}


class CoreLoadError(OSError):
    """The core could not be loaded, or lacks a required native symbol (symbol is set)."""

    def __init__(self, message, symbol=None):
        super().__init__(message)
        self.symbol = symbol


def bind(core):
    try:
        library = c.CDLL(str(core.resolve()))
    except OSError:
        raise CoreLoadError("the core could not be loaded") from None
    for name, arguments, result in (
        ("create", [c.POINTER(c.c_void_p), Allocator], c.c_int),
        ("load_channel_f", [c.c_void_p, c.POINTER(Media)], c.c_int),
        ("cold_reset", [c.c_void_p], c.c_int),
        ("run", [c.c_void_p, c.c_uint64, c.POINTER(Run)], c.c_int),
        ("set_channel_f_input", [c.c_void_p, c.POINTER(Input)], c.c_int),
        ("video", [c.c_void_p, c.c_void_p, c.c_size_t, c.POINTER(Video)], c.c_int),
        ("destroy", [c.c_void_p], None),
    ):
        symbol = f"ik_machine_{name}"
        try:
            function = getattr(library, symbol)
        except AttributeError:
            raise CoreLoadError(f"the core lacks {symbol}", symbol) from None
        function.argtypes = arguments
        function.restype = result
    return library


def summarize_frame(buffer, info):
    pixels = bytes(buffer[:info.size])
    row_size = 3 * info.width
    rows = [
        pixels[y * info.pitch:y * info.pitch + row_size]
        for y in range(info.height)
    ]
    colors = set()
    mixed_rows = 0
    for row in rows:
        row_colors = {row[x:x + 3] for x in range(0, len(row), 3)}
        colors.update(row_colors)
        mixed_rows += len(row_colors) > 1
    packed = b"".join(rows)
    return {
        "size": [info.width, info.height],
        "colors": len(colors),
        "mixed_rows": mixed_rows,
        "distinct_rows": len(set(rows)),
        "frame_sha256": hashlib.sha256(packed).hexdigest(),
    }, packed


def save_frame(directory, number, info, pixels, prefix="frame"):
    header = f"P6\n{info.width} {info.height}\n255\n".encode("ascii")
    with (directory / f"{prefix}-{number:03d}.ppm").open("xb") as output:
        output.write(header)
        output.write(pixels)


def trace(core, images, frame_limit, capture_dir, capture_prefix="frame", inputs=None):
    # Hash before loading, so the digest names what was mapped, not a later read.
    core_sha256 = hashlib.sha256(core.read_bytes()).hexdigest()
    library = bind(core)
    buffers = [c.create_string_buffer(image) for image in images]
    media = Media(*(Span(c.addressof(buffer) if image else None, len(image))
                    for buffer, image in zip(buffers, images)))
    machine = c.c_void_p()
    if library.ik_machine_create(c.byref(machine), Allocator()) != 0:
        raise ValueError("native machine creation failed")
    try:
        if (library.ik_machine_load_channel_f(machine, c.byref(media)) != 0 or
                library.ik_machine_cold_reset(machine) != 0):
            raise ValueError("native media initialization failed")
        output = c.create_string_buffer(128 * 64 * 3)
        report = {"core_sha256": core_sha256,
                  "frames": 0, "first_cart_fetch": None, "first_mixed_frame": None,
                  "frames_sampled": [], "stop": None}
        cycles = 0
        frame_hashes = []
        for number in range(1, frame_limit + 1):
            if inputs is not None and number in inputs:
                pressed = Input(*inputs[number])
                if library.ik_machine_set_channel_f_input(machine, c.byref(pressed)) != 0:
                    raise ValueError("native input delivery failed")
            run = Run()
            if library.ik_machine_run(machine, 100000, c.byref(run)) != 0:
                raise ValueError("native run failed")
            cycles += run.cycles
            if run.has_cart and report["first_cart_fetch"] is None:
                report["first_cart_fetch"] = {"frame": number, "address": f"{run.first_cart_fetch:04x}"}
            report["stop"] = {"reason": STOP.get(run.stop, run.stop), "pc": f"{run.pc:04x}",
                              "opcode": f"{run.opcode:02x}" if run.has_fetch else None,
                              "guest_cycles": cycles}
            if not run.frame:
                break
            report["frames"] = number
            info = Video()
            if library.ik_machine_video(machine, output, len(output), c.byref(info)) != 0:
                raise ValueError("native frame copy failed")
            if (info.format != 1 or info.width == 0 or info.height == 0 or
                    info.width * 3 > info.pitch or info.pitch * info.height != info.size or
                    info.size > len(output)):
                raise ValueError("unexpected native frame format")
            stats, pixels = summarize_frame(output, info)
            frame_signature = (*stats["size"], stats["frame_sha256"])
            first_mixed = report["first_mixed_frame"] is None and stats["mixed_rows"] > 0
            if first_mixed:
                report["first_mixed_frame"] = number
            if first_mixed or number in (1, 10, 30, 60, frame_limit):
                report["frames_sampled"].append({"frame": number, "pc": f"{run.pc:04x}", **stats})
            if capture_dir is not None and (not frame_hashes or frame_hashes[-1] != frame_signature):
                save_frame(capture_dir, number, info, pixels, capture_prefix)
            frame_hashes.append(frame_signature)
        return report, frame_hashes
    finally:
        library.ik_machine_destroy(machine)


def compare_frames(candidate, baseline):
    first_pixel_difference = next(
        (number for number, (new, old) in enumerate(zip(candidate, baseline), 1)
         if new != old), None
    )
    first_missing_frame = None
    if len(candidate) != len(baseline):
        first_missing_frame = min(len(candidate), len(baseline)) + 1
    return {
        "first_video_difference": first_pixel_difference,
        "first_frame_availability_difference": first_missing_frame,
    }


def reference_trace(core, psu1, psu2, cart, cart_bytes, frame_limit, capture_dir):
    """Run a separately installed libretro reference, without input or display."""
    callbacks = (
        ("environment", c.CFUNCTYPE(c.c_bool, c.c_uint, c.c_void_p)),
        ("video_refresh", c.CFUNCTYPE(None, c.c_void_p, c.c_uint, c.c_uint, c.c_size_t)),
        ("audio_sample", c.CFUNCTYPE(None, c.c_int16, c.c_int16)),
        ("audio_sample_batch", c.CFUNCTYPE(c.c_size_t, c.c_void_p, c.c_size_t)),
        ("input_poll", c.CFUNCTYPE(None)),
        ("input_state", c.CFUNCTYPE(c.c_int16, c.c_uint, c.c_uint, c.c_uint, c.c_uint)),
    )
    library = c.CDLL(str(core.resolve()))
    library.retro_api_version.restype = c.c_uint
    if library.retro_api_version() != 1:
        raise ValueError("reference core has an unsupported libretro ABI")
    library.retro_load_game.argtypes = [c.POINTER(Game)]
    library.retro_load_game.restype = c.c_bool
    library.retro_get_system_av_info.argtypes = [c.POINTER(SystemAVInfo)]
    library.retro_get_system_av_info.restype = None
    data = c.create_string_buffer(cart_bytes)
    game = Game(os.fsencode(cart.resolve()), c.addressof(data), len(cart_bytes), None)
    report = {"core_sha256": hashlib.sha256(core.read_bytes()).hexdigest(),
              "frames_with_video": 0, "first_mixed_frame": None, "frames_sampled": []}
    pixel_format = 0
    frame = None

    with tempfile.TemporaryDirectory(prefix="channel-f-reference-") as system_dir:
        Path(system_dir, "sl31253.bin").symlink_to(psu1.resolve())
        Path(system_dir, "sl31254.bin").symlink_to(psu2.resolve())
        directory = c.create_string_buffer(os.fsencode(system_dir))

        def environment(command, value):
            nonlocal pixel_format
            if not value:
                return False
            if command == 9:  # RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY
                c.cast(value, c.POINTER(c.c_void_p))[0] = c.addressof(directory)
                return True
            if command == 10:  # RETRO_ENVIRONMENT_SET_PIXEL_FORMAT
                request = c.cast(value, c.POINTER(c.c_int))[0]
                if request in (0, 1, 2):
                    pixel_format = request
                    return True
            if command == 3:  # RETRO_ENVIRONMENT_GET_CAN_DUPE
                c.cast(value, c.POINTER(c.c_bool))[0] = False
                return True
            return False

        def video(pointer, width, height, pitch):
            nonlocal frame
            if pointer and 0 < width <= 512 and 0 < height <= 512:
                bytes_per_pixel = 4 if pixel_format == 1 else 2
                if width * bytes_per_pixel <= pitch <= 4096:
                    frame = (c.string_at(pointer, pitch * height), width, height, pitch, pixel_format)

        handlers = (environment, video, lambda *_: None, lambda _, frames: frames,
                    lambda: None, lambda *_: 0)
        handles = [kind(handler) for (_, kind), handler in zip(callbacks, handlers)]
        for (name, kind), handler in zip(callbacks, handles):
            setter = getattr(library, f"retro_set_{name}")
            setter.argtypes = [kind]
            setter.restype = None
            setter(handler)

        library.retro_init()
        try:
            if not library.retro_load_game(c.byref(game)):
                raise ValueError("reference core refused the original PSU pair or cartridge")
            try:
                # FreeChaF requests its pixel format during the AV info query.
                av_info = SystemAVInfo()
                library.retro_get_system_av_info(c.byref(av_info))
                previous_frame = None
                for number in range(1, frame_limit + 1):
                    frame = None
                    library.retro_run()
                    if frame is None:
                        continue
                    report["frames_with_video"] += 1
                    stats, pixels, info = summarize_reference_frame(*frame)
                    first_mixed = report["first_mixed_frame"] is None and stats["mixed_rows"] > 0
                    if first_mixed:
                        report["first_mixed_frame"] = number
                    if first_mixed or number in (1, 10, 30, 60, frame_limit):
                        report["frames_sampled"].append({"frame": number, **stats})
                    if capture_dir is not None and previous_frame != stats["frame_sha256"]:
                        save_frame(capture_dir, number, info, pixels, "reference")
                    previous_frame = stats["frame_sha256"]
            finally:
                library.retro_unload_game()
        finally:
            library.retro_deinit()
    return report


def summarize_reference_frame(data, width, height, pitch, pixel_format):
    bytes_per_pixel = 4 if pixel_format == 1 else 2
    pixels = bytearray()
    for y in range(height):
        for x in range(width):
            offset = y * pitch + bytes_per_pixel * x
            value = int.from_bytes(data[offset:offset + bytes_per_pixel], sys.byteorder)
            if pixel_format == 1:  # XRGB8888
                channels = [(value >> shift) & 255 for shift in (16, 8, 0)]
            elif pixel_format == 2:  # RGB565
                channels = [(value >> 11) * 255 // 31, (value >> 5 & 63) * 255 // 63,
                            (value & 31) * 255 // 31]
            else:  # 0RGB1555
                channels = [(value >> shift & 31) * 255 // 31 for shift in (10, 5, 0)]
            pixels.extend(channels)
    info = Video(1, width, height, width * 3, len(pixels))
    stats, packed = summarize_frame(pixels, info)
    return stats, packed, info


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--core", type=Path, required=True)
    parser.add_argument("--psu1", type=Path, required=True)
    parser.add_argument("--psu2", type=Path, required=True)
    parser.add_argument("--cart", type=Path)
    parser.add_argument("--baseline-core", type=Path,
                        help="optional previous Impartialkid core using the same media and frame limit")
    parser.add_argument("--reference-core", type=Path,
                        help="optional installed FreeChaF core for a no-input comparison")
    parser.add_argument("--frames", type=int, default=120, metavar="1..600")
    parser.add_argument("--capture-dir", type=Path, help="existing private directory for optional PPM frames")
    parser.add_argument("--require-mixed-frame", action="store_true",
                        help="exit 1 if no row ever contains two different colors")
    options = parser.parse_args()
    if not 1 <= options.frames <= 600:
        parser.error("--frames must be between 1 and 600")
    if options.reference_core and options.cart is None:
        parser.error("--reference-core requires --cart")
    try:
        images = []
        for path, limit in ((options.psu1, 1024), (options.psu2, 1024), (options.cart, 0xf800)):
            if path is None:
                images.append(b"")
                continue
            with path.open("rb") as source:
                image = source.read(limit + 1)
            if not image or len(image) > limit or (limit == 1024 and len(image) != limit):
                raise ValueError("media size is outside the native profile bounds")
            images.append(image)
        report, candidate_frames = trace(options.core, images, options.frames, options.capture_dir)
        if options.baseline_core is not None:
            baseline, baseline_frames = trace(options.baseline_core, images, options.frames,
                                              options.capture_dir, "baseline")
            report["baseline"] = baseline
            report["comparison"] = compare_frames(candidate_frames, baseline_frames)
        if options.reference_core is not None:
            # A third-party core can print owner paths. Only emit our summary.
            with open(os.devnull, "wb") as quiet:
                previous = [os.dup(1), os.dup(2)]
                try:
                    os.dup2(quiet.fileno(), 1)
                    os.dup2(quiet.fileno(), 2)
                    reference = reference_trace(options.reference_core, options.psu1,
                                                options.psu2, options.cart, images[2],
                                                options.frames, options.capture_dir)
                except (OSError, AttributeError):
                    reference = {"error": "reference core or capture unavailable"}
                except ValueError as error:
                    reference = {"error": str(error)}
                finally:
                    c.CDLL(None).fflush(None)
                    for fd, saved in enumerate(previous, 1):
                        os.dup2(saved, fd)
                        os.close(saved)
            report["reference"] = reference
    except (OSError, AttributeError):
        print("Could not open the core/media or write a capture. Check the paths and native symbols locally.",
              file=sys.stderr)
        return 2
    except ValueError as error:
        print(error, file=sys.stderr)
        return 2
    print(json.dumps(report, indent=2))
    return int(options.require_mixed_frame and report["first_mixed_frame"] is None)


if __name__ == "__main__":
    sys.exit(main())
