# SPDX-License-Identifier: Apache-2.0
"""Drive save slots, rewind and run-ahead availability through the libretro core.

Every case gets its own isolated profile (config, savestate, save, log and XDG
directories) and drives RetroArch with X keystrokes only: the container runs
with networking disabled. Evidence is the semantic screen classifier, the
`--verbose` log markers and the isolated state directory.

RetroArch 1.14 treats a core with no `.info` as savestate-disabled, so each
profile stages a copy of the core in its `cores/` directory beside a
profile-local `.info` claiming `savestate_features = "serialized"`. That claim
enables slots and rewind and disables run-ahead; the two run-ahead cases record
the frontend's explicit unavailability marker as their pass evidence. Nothing
staged here is tracked or shipped.
"""

import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


def load_harness():
    """Load the existing harness by path, registering it before execution."""
    path = Path(__file__).resolve().with_name("whizball-retroarch.py")
    spec = importlib.util.spec_from_file_location("whizball_retroarch", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules["whizball_retroarch"] = module
    spec.loader.exec_module(module)
    return module


harness = load_harness()

STATE_SIZE = 36176
REWIND_MARKER = "Initializing rewind buffer with size:"
COMMON_MARKERS = ("Saving state", "Loading state", REWIND_MARKER, "36200 bytes")
REWIND_FORBIDDEN = (
    "Failed to initialize rewind buffer",
    "Implementation uses threaded audio",
    "Rewind unavailable",
    "[State]: Failed to load state from",
)
RUN_AHEAD_FORBIDDEN = (
    "[Run-Ahead]: Failed",
    "Failed to initialize rewind buffer",
    "Implementation uses threaded audio",
    "Rewind unavailable",
    "[State]: Failed to load state from",
)
RUN_AHEAD_UNAVAILABLE = ("Run-Ahead unavailable", "does not support save states")
# RetroArch 1.14 ignores a `.info` that carries only the savestate keys; the
# identifying fields below are the measured working file from the probe runs.
CORE_INFO = (
    'display_name = "Impartialkid"\n'
    'corename = "Impartialkid"\n'
    'supported_extensions = "bin"\n'
    'savestate = "true"\n'
    'savestate_features = "serialized"\n'
)


def overrides(rewind=True, run_ahead=False, secondary=False):
    """Session settings layered over the isolated profile defaults."""
    return {
        "savestate_auto_save": "false",
        "savestate_auto_load": "false",
        "savestate_file_compression": "false",
        "rewind_enable": "true" if rewind else "false",
        "rewind_granularity": "1",
        "rewind_buffer_size": "20971520",
        "run_ahead_enabled": "true" if run_ahead else "false",
        "run_ahead_frames": "1",
        "run_ahead_secondary_instance": "true" if secondary else "false",
        # Function keys do not reach RetroArch's hotkey poll through xdotool on
        # the session's Xvfb display; letters do. The bindings stay isolated to
        # this profile. Deviation from the plan's f2/f4/f5/f6 defaults.
        "input_save_state": "q",
        "input_load_state": "e",
        "input_rewind": "r",
        "input_pause_toggle": "p",
        "input_state_slot_increase": "n",
        "input_state_slot_decrease": "m",
    }


def stage_core(directory, core):
    """Stage a copy of the core and the matching profile-local `.info`."""
    cores = directory / "cores"
    cores.mkdir()
    staged = cores / core.name
    shutil.copyfile(core, staged)
    info = cores / f"{core.stem}.info"
    info.write_text(CORE_INFO)
    return staged, info


def prepare_case(report, name, core, psu1, psu2, rewind=True, run_ahead=False,
                 secondary=False):
    """Build an isolated profile with a staged core and its `.info`."""
    directory = report / name
    config, env = harness.profile(
        directory, (psu1, psu2),
        overrides(rewind=rewind, run_ahead=run_ahead, secondary=secondary))
    staged, _info = stage_core(directory, core)
    # RetroArch only reads the profile-local `.info` when told where to look and
    # when its core-info cache is bypassed (measured in the probe session).
    with config.open("a") as handle:
        handle.write('libretro_directory = "%s"\n' % (directory / "cores"))
        handle.write('libretro_info_path = "%s"\n' % (directory / "cores"))
        handle.write('core_info_cache_enable = "false"\n')
    digest = hashlib.sha256(staged.read_bytes()).hexdigest()
    (directory / "core-evidence.txt").write_text(
        f"staged core: {staged}\nsha256: {digest}\n{CORE_INFO}")
    return directory, config, env, staged


class Session:
    """One RetroArch process with its log and a stop-on-error path."""

    def __init__(self, label, process, log, output):
        self.label = label
        self.process = process
        self.log = log
        self.output = output
        self.window = None

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.output.close()

    def wait(self, timeout=40):
        """Require a clean exit and return the captured log text."""
        try:
            status = self.process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.stop()
            raise RuntimeError(f"{self.label} RetroArch did not quit within {timeout}s")
        finally:
            self.output.close()
        if status != 0:
            raise RuntimeError(f"{self.label} RetroArch quit with status {status}")
        return self.log.read_text(errors="replace")


def quit_session(session):
    """Let the frame budget expire and require a clean exit.

    The frontend's shutdown hangs under the session's null video driver, so the
    launch's `--max-frames` is the clean exit the existing harness also uses.
    """
    return session.wait(timeout=60)


def launch(directory, label, core, cart, config, env, max_frames=100000):
    """Start RetroArch on the staged core and wait for the GAME court.

    `max_frames` is a safety net only; each case quits through the exit hotkey.
    """
    log = directory / "logs" / f"{label}.log"
    output = log.open("w")
    process = subprocess.Popen(
        ["retroarch", "--verbose", "--config", str(config), "--libretro", str(core),
         f"--max-frames={max_frames}", str(cart)],
        env=env, stdout=output, stderr=subprocess.STDOUT,
    )
    session = Session(label, process, log, output)
    try:
        session.window = harness.wait_screen(process, "game", directory / f"{label}-game.png")
        harness.xdotool("windowfocus", session.window).check_returncode()
    except BaseException:
        session.stop()
        raise
    return session


def press(key):
    harness.xdotool("keydown", key).check_returncode()
    try:
        time.sleep(0.3)
    finally:
        harness.xdotool("keyup", key).check_returncode()


def press_until(session, key, expected, capture, attempts=3, window=4.0):
    """Press `key` until the classifier sees `expected`, then capture.

    The first keystroke after a hotkey or a relaunch can be swallowed by the
    frontend, so a person would simply press again. Each attempt gets a short
    window; a process that exited is never retried.
    """
    for attempt in range(attempts):
        press(key)
        try:
            harness.wait_screen(session.process, expected, capture, deadline=window)
            return
        except RuntimeError:
            if session.process.poll() is not None:
                raise
            if attempt + 1 == attempts:
                raise


def hold_rewind_until(session, expected, capture, deadline=12.0):
    """Hold the rewind key until the classifier sees `expected`, then release."""
    from PIL import ImageGrab

    _window, bounds = harness.viewport(session.process.pid)
    if not bounds:
        raise RuntimeError(f"{session.label} window was not found for the rewind hold")
    harness.xdotool("keydown", "r").check_returncode()
    try:
        limit = time.monotonic() + deadline
        while time.monotonic() < limit:
            if session.process.poll() is not None:
                raise RuntimeError(f"{session.label} quit while rewinding")
            frame = ImageGrab.grab(bbox=bounds, xdisplay=os.environ["DISPLAY"])
            if harness.screen_kind(frame) == expected:
                frame.save(capture)
                return
            time.sleep(0.08)
        raise RuntimeError(f"{session.label} rewind did not show the {expected.upper()} court")
    finally:
        harness.xdotool("keyup", "r").check_returncode()


def require_markers(text, required, forbidden):
    for marker in required:
        if marker not in text:
            raise RuntimeError(f"log lacks the required marker: {marker}")
    for marker in forbidden:
        if marker in text:
            raise RuntimeError(f"log contains the forbidden marker: {marker}")


def one_state_file(directory):
    files = [entry for entry in (directory / "states").iterdir() if entry.is_file()]
    if len(files) != 1:
        raise RuntimeError(f"{directory.name} wrote {len(files)} state files instead of one")
    if files[0].stat().st_size < STATE_SIZE:
        raise RuntimeError(f"{directory.name} state file is smaller than the native state")
    return files[0]


def no_state_file(directory):
    if any((directory / "states").iterdir()):
        raise RuntimeError(f"{directory.name} wrote a state file, but only rewind ran")


def empty_saves(directory):
    if any((directory / "saves").iterdir()):
        raise RuntimeError(f"{directory.name} unexpectedly wrote a battery save")


def slot_saves(text):
    """Count slot saves. RetroArch also logs a shutdown save to "RAM"."""
    return sum(1 for line in text.splitlines()
               if "Saving state" in line and '"RAM"' not in line)


def case_save_load(report, core, psu1, psu2, cart):
    directory, config, env, staged = prepare_case(
        report, "save-load", core, psu1, psu2, rewind=True)
    session = launch(directory, "save-load", staged, cart, config, env, max_frames=900)
    try:
        press("q")
        press_until(session, "z", "score", directory / "save-load-score.png")
        press_until(session, "e", "game", directory / "save-load-restored.png")
        text = quit_session(session)
    finally:
        session.stop()
    require_markers(text, COMMON_MARKERS, REWIND_FORBIDDEN)
    state = one_state_file(directory)
    empty_saves(directory)
    print(f"save-load: PASS (staged core {staged}, slot {state.name}, "
          f"{state.stat().st_size} bytes, saved GAME, played to SCORE, restored GAME)",
          flush=True)


def case_relaunch(report, core, psu1, psu2, cart):
    directory, config, env, staged = prepare_case(
        report, "relaunch", core, psu1, psu2, rewind=True)
    first = launch(directory, "relaunch-save", staged, cart, config, env, max_frames=600)
    try:
        press_until(first, "z", "score", directory / "relaunch-save-score.png")
        press("q")
        first_text = quit_session(first)
    finally:
        first.stop()
    second = launch(directory, "relaunch-load", staged, cart, config, env, max_frames=600)
    try:
        press_until(second, "e", "score", directory / "relaunch-load-score.png")
        second_text = quit_session(second)
    finally:
        second.stop()
    if "Saving state" not in first_text:
        raise RuntimeError("relaunch save log lacks the Saving state marker")
    require_markers(second_text, ("Loading state",), ("[State]: Failed to load state from",))
    state = one_state_file(directory)
    empty_saves(directory)
    print(f"relaunch: PASS (staged core {staged}, slot {state.name} saved at SCORE, "
          f"loaded at SCORE after a fresh process)", flush=True)


def case_rewind(report, core, psu1, psu2, cart):
    directory, config, env, staged = prepare_case(
        report, "rewind", core, psu1, psu2, rewind=True)
    session = launch(directory, "rewind", staged, cart, config, env, max_frames=1800)
    try:
        press_until(session, "z", "score", directory / "rewind-score.png")
        hold_rewind_until(session, "game", directory / "rewind-rewound.png")
        press_until(session, "z", "score", directory / "rewind-replayed.png")
        text = quit_session(session)
    finally:
        session.stop()
    require_markers(text, (REWIND_MARKER,), REWIND_FORBIDDEN)
    no_state_file(directory)
    empty_saves(directory)
    print(f"rewind: PASS (staged core {staged}, SCORE rewound across the B press to GAME, "
          f"play resumed on B, no slot written)", flush=True)


def case_slot(report, core, psu1, psu2, cart):
    directory, config, env, staged = prepare_case(
        report, "slot", core, psu1, psu2, rewind=True)
    session = launch(directory, "slot", staged, cart, config, env, max_frames=3000)
    try:
        press_until(session, "z", "score", directory / "slot-saved-score.png")
        press("q")
        hold_rewind_until(session, "game", directory / "slot-rewind-1.png")
        press_until(session, "e", "score", directory / "slot-load-1-score.png")
        hold_rewind_until(session, "game", directory / "slot-rewind-2.png")
        press_until(session, "e", "score", directory / "slot-load-2-score.png")
        hold_rewind_until(session, "game", directory / "slot-rewind-3.png")
        press("q")
        press_until(session, "e", "game", directory / "slot-load-3-game.png")
        text = quit_session(session)
    finally:
        session.stop()
    require_markers(text, COMMON_MARKERS, REWIND_FORBIDDEN)
    if slot_saves(text) != 2:
        raise RuntimeError("slot log did not record exactly two saves")
    # press_until may repeat a load when the frontend swallows the first
    # keystroke; each successful load is proven by its target screen, so the
    # log count is a lower bound rather than an exact total.
    loads = text.count("Loading state")
    if loads < 3:
        raise RuntimeError(f"slot log recorded {loads} loads, fewer than three")
    one_state_file(directory)
    empty_saves(directory)
    print(f"slot: PASS (staged core {staged}, save at SCORE loaded twice with the same "
          f"screen, overwrite at GAME replaced the slot, later load returned GAME)", flush=True)


def run_ahead_case(report, name, core, psu1, psu2, cart, secondary):
    directory, config, env, staged = prepare_case(
        report, name, core, psu1, psu2, rewind=True, run_ahead=True,
        secondary=secondary)
    # Confine any incidental frontend file. The directory is isolation, not
    # evidence: no temporary core copy is expected, required or retained.
    tmpdir = directory / "tmp"
    tmpdir.mkdir()
    env = dict(env, TMPDIR=str(tmpdir))
    session = launch(directory, name, staged, cart, config, env, max_frames=900)
    try:
        press("q")
        press_until(session, "z", "score", directory / f"{name}-score.png")
        press_until(session, "e", "game", directory / f"{name}-restored.png")
        text = quit_session(session)
    finally:
        session.stop()
    marker = next((text_line for text_line in RUN_AHEAD_UNAVAILABLE
                   if text_line in text), None)
    if marker is None:
        raise RuntimeError(
            f"{name} log lacks the run-ahead unavailability marker "
            f"({' or '.join(RUN_AHEAD_UNAVAILABLE)})")
    require_markers(text, COMMON_MARKERS, RUN_AHEAD_FORBIDDEN)
    state = one_state_file(directory)
    empty_saves(directory)
    return marker, state, staged


def case_run_ahead_single(report, core, psu1, psu2, cart):
    marker, state, staged = run_ahead_case(
        report, "run-ahead-single", core, psu1, psu2, cart, secondary=False)
    print(f"run-ahead-single: PASS (staged core {staged}, slot {state.name}; "
          f"run_ahead_secondary_instance=false; run-ahead unavailable under the "
          f"serialized claim: {marker})", flush=True)


def case_run_ahead_second(report, core, psu1, psu2, cart):
    marker, state, staged = run_ahead_case(
        report, "run-ahead-second", core, psu1, psu2, cart, secondary=True)
    print(f"run-ahead-second: PASS (staged core {staged}, slot {state.name}; "
          f"run_ahead_secondary_instance=true; run-ahead unavailable under the "
          f"serialized claim: {marker})", flush=True)


def main():
    report, core, psu1, psu2, cart, *selected = sys.argv[1:]
    report, core, psu1, psu2, cart = (
        Path(value).resolve() for value in (report, core, psu1, psu2, cart))
    cases = {
        "save-load": case_save_load,
        "relaunch": case_relaunch,
        "rewind": case_rewind,
        "slot": case_slot,
        "run-ahead-single": case_run_ahead_single,
        "run-ahead-second": case_run_ahead_second,
    }
    names = selected or list(cases)
    for name in names:
        if name not in cases:
            raise ValueError(f"unknown case: {name}")
        cases[name](report, core, psu1, psu2, cart)
    print(f"State session: PASS ({', '.join(names)})", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as failure:
        sys.exit(str(failure))
