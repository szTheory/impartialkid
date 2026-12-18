# SPDX-License-Identifier: Apache-2.0
"""Check the Whizball court and push input through RetroArch on a virtual X display."""

import hashlib
import itertools
import os
from pathlib import Path
import subprocess
import sys
import time
import zlib


def check_inputs(candidate, expected, media):
    if hashlib.sha256(candidate.read_bytes()).hexdigest() != expected:
        raise ValueError("Candidate SHA-256 mismatch")
    for source, size, crc in zip(media, (1024, 1024, 3072), (0x04694ED9, 0x9C047BA3, 0x65FDFE49)):
        data = source.read_bytes()
        if len(data) != size or zlib.crc32(data) != crc:
            raise ValueError(f"Size or CRC mismatch for {source.name}")


def profile(directory, firmware, overrides=None):
    directory.mkdir()
    paths = {
        "system_directory": "system",
        "savefile_directory": "saves",
        "savestate_directory": "states",
        "playlist_directory": "playlists",
        "input_remapping_directory": "remaps",
        "joypad_autoconfig_dir": "autoconfig",
        "rgui_config_directory": "overrides",
        "log_dir": "logs",
    }
    for folder in (*paths.values(), "config", "cache", "data"):
        (directory / folder).mkdir()
    for index, source in enumerate(firmware, start=31253):
        for suffix in ("rom", "bin"):
            (directory / "system" / f"sl{index}.{suffix}").symlink_to(source)

    settings = {
        **{setting: str(directory / name) for setting, name in paths.items()},
        "video_driver": "sdl2",
        "audio_driver": "sdl2",
        "input_driver": "x",
        "midi_driver": "null",
        "video_fullscreen": "false",
        "video_windowed_fullscreen": "false",
        "video_windowed_position_width": "640",
        "video_windowed_position_height": "480",
        "video_scale": "2.0",
        "video_smooth": "false",
        "video_gpu_screenshot": "false",
        "video_font_enable": "false",
        "video_vsync": "false",
        "audio_sync": "true",
        "gamemode_enable": "false",
        "suspend_screensaver_enable": "false",
        "pause_nonactive": "false",
        "config_save_on_exit": "false",
        "savestate_auto_load": "false",
        "savestate_auto_save": "false",
        "rewind_enable": "false",
        "run_ahead_enabled": "false",
        "preemptive_frames_enable": "false",
        "auto_overrides_enable": "false",
        "auto_remaps_enable": "false",
        "auto_shaders_enable": "false",
        "content_history_enable": "false",
        "input_player1_b": "z",
        "input_enable_hotkey": "nul",
        "input_toggle_fast_forward": "nul",
        "input_hold_fast_forward": "nul",
    }
    # Callers may layer session settings (rewind, run-ahead, hotkey bindings) on
    # top of the isolated defaults. Path keys stay owned by this function.
    if overrides is not None:
        settings.update(overrides)
    config = directory / "retroarch.cfg"
    config.write_text("".join(f'{key} = "{value}"\n' for key, value in settings.items()))
    env = dict(os.environ, HOME=str(directory), XDG_CONFIG_HOME=str(directory / "config"),
               XDG_CACHE_HOME=str(directory / "cache"), XDG_DATA_HOME=str(directory / "data"),
               SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy")
    return config, env


def xdotool(*args):
    return subprocess.run(["xdotool", *args], capture_output=True, text=True, timeout=3)


def viewport(pid):
    search = xdotool("search", "--onlyvisible", "--pid", str(pid))
    for window in reversed(search.stdout.splitlines()):
        geometry = xdotool("getwindowgeometry", "--shell", window)
        values = dict(line.split("=", 1) for line in geometry.stdout.splitlines() if "=" in line)
        if int(values.get("WIDTH", 0)) >= 100 and int(values.get("HEIGHT", 0)) >= 60:
            x, y, width, height = (int(values[key]) for key in ("X", "Y", "WIDTH", "HEIGHT"))
            return window, (x, y, x + width, y + height)
    return None, None


def screen_kind(image):
    from PIL import Image

    # Compare the geometry and glyph columns. FreeChaF has different crop and colors.
    width, height = 204, 144
    pixels = image.convert("RGB").resize((width, height), Image.Resampling.NEAREST).load()

    def red(x, y):
        r, g, b = pixels[x, y]
        return r >= 180 and g <= 100 and b <= 100

    crossbars = [y for y in range(height) if sum(red(x, y) for x in range(width)) >= width * 0.60]
    if not crossbars or crossbars[-1] - crossbars[0] < height * 0.45:
        return None
    top, bottom = crossbars[0], crossbars[-1]
    bar = [x for x in range(width) if red(x, top)]
    left, right = bar[1], bar[-2]
    middle = (top + bottom) // 2
    for x in (left, right):
        if not red(x, (4 * top + bottom) // 5) or not red(x, (top + 4 * bottom) // 5):
            return None
        if red(x, middle):
            return None

    lines = range(middle - (bottom - top) // 6, middle + (bottom - top) // 6)

    def glyphs(predicate):
        columns = (any(predicate(*pixels[x, y]) for y in lines) for x in range(left + 2, right - 1))
        return sum(active for active, _ in itertools.groupby(columns))

    if glyphs(lambda r, g, b: b > 150 and r < 120 and g < 130) != 2:
        return None
    green = glyphs(lambda r, g, b: g > 110 and r < 120 and b < 120)
    return {4: "game", 5: "score"}.get(green)


def wait_screen(process, expected, capture, deadline=15):
    from PIL import ImageGrab

    deadline = time.monotonic() + deadline
    last_frame = None
    previous_match = None
    window, bounds = None, None
    while time.monotonic() < deadline and process.poll() is None:
        if window is None:
            window, bounds = viewport(process.pid)
        if bounds:
            last_frame = ImageGrab.grab(bbox=bounds, xdisplay=os.environ["DISPLAY"])
            if screen_kind(last_frame) == expected:
                current = last_frame.tobytes()
                if current == previous_match:
                    last_frame.save(capture)
                    return window
                previous_match = current
            else:
                previous_match = None
        time.sleep(0.08)
    if last_frame is not None:
        last_frame.save(capture.with_name(f"{capture.stem}-unexpected.png"))
    raise RuntimeError(f"RetroArch did not show the {expected.upper()} court")


def launch(directory, label, core, cart, config, env):
    log = directory / "logs" / f"{label}.log"
    with log.open("w") as output:
        process = subprocess.Popen(
            ["retroarch", "--verbose", "--config", str(config), "--libretro", str(core),
             "--max-frames=660", str(cart)], env=env, stdout=output, stderr=subprocess.STDOUT,
        )
        try:
            window = wait_screen(process, "game", directory / f"{label}-game.png")
            xdotool("windowfocus", window).check_returncode()
            # Let the guest finish its setup before pressing the hand controller.
            time.sleep(0.5)
            xdotool("keydown", "z").check_returncode()
            try:
                time.sleep(0.3)
            finally:
                xdotool("keyup", "z").check_returncode()
            wait_screen(process, "score", directory / f"{label}-score.png")
            if process.wait(timeout=16) != 0:
                raise RuntimeError(f"{label} RetroArch quit failed")
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()

    text = log.read_text(errors="replace")
    if not all(marker in text for marker in (
        f'Loading dynamic libretro core from: "{core}"',
        f'Loading content file: "{cart}"',
        "Unloading game", "Unloading core symbols",
    )):
        raise RuntimeError(f"{label} log did not confirm core, content and clean unload")
    for name in ("saves", "states"):
        if any((directory / name).iterdir()):
            raise RuntimeError(f"{label} unexpectedly wrote to {name}")
    print(f"{label}: red court, B advanced to SCORE, clean exit", flush=True)


def main():
    from PIL import Image

    report, candidate, digest, reference, psu1, psu2, cart = sys.argv[1:]
    report, candidate, reference, psu1, psu2, cart = (
        Path(value).resolve() for value in (report, candidate, reference, psu1, psu2, cart)
    )
    check_inputs(candidate, digest, (psu1, psu2, cart))
    version = subprocess.check_output(["retroarch", "--version"], text=True)
    (report / "retroarch-version.txt").write_text(version)

    for engine, core, labels in (
        ("reference", reference, ("freechaf",)),
        ("candidate", candidate, ("candidate-first", "candidate-repeat")),
    ):
        directory = report / engine
        config, env = profile(directory, (psu1, psu2))
        for label in labels:
            launch(directory, label, core, cart, config, env)
    for screen in ("game", "score"):
        first, repeat = (report / "candidate" / f"candidate-{label}-{screen}.png"
                         for label in ("first", "repeat"))
        with Image.open(first) as left, Image.open(repeat) as right:
            if left.size != right.size or left.tobytes() != right.tobytes():
                raise RuntimeError(f"Cold relaunch did not reproduce the {screen.upper()} screen")
    print("Pinned core matched the reference court and input transition on both launches.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as failure:
        sys.exit(str(failure))
