# Linux and Steam Deck candidate setup

This guide uses the single archive produced and smoke-tested by the
Public history workflow. The archive contains the production libretro core,
license notices, public setup documentation, a local ES-DE template, the
setup tool and a provenance manifest. It contains no firmware, games, generated test module or
test fixtures.

The CI candidate is built on Ubuntu 22.04 x86_64. Its ELF architecture,
runtime dependencies, versioned glibc symbols and libretro behavior are checked
there. CI does not claim compatibility with a particular SteamOS or RetroArch
installation; confirm that with the installed Deck qualification tied to the
archive and core digests below.

## Verify and inspect the candidate

From the successful candidate workflow run, download the archive whose name
includes the source commit, run ID and attempt. The workflow summary reports
the archive SHA-256, the GitHub artifact container SHA-256, and the core
SHA-256 separately. Verify the downloaded archive against the archive digest
before extracting it. The artifact container digest is not the digest of the
inner tar archive.

    ARCHIVE="$HOME/Downloads/impartialkid-linux-x86_64-<commit>-run<run>-attempt<attempt>.tar.gz"
    EXPECTED_ARCHIVE_SHA256="<archive-sha256-from-the-verifier-summary>"
    printf '%s  %s\n' "$EXPECTED_ARCHIVE_SHA256" "$ARCHIVE" | sha256sum --check
    EXTRACT_DIR="$HOME/Downloads/impartialkid-candidate"
    mkdir -p "$EXTRACT_DIR"
    tar -xzf "$ARCHIVE" -C "$EXTRACT_DIR"

The verifier checks archive member names and types before extracting its own
copy. After extraction, inspect the manifest and compare the production core
with the core digest in the workflow summary:

    ROOT="$EXTRACT_DIR/impartialkid-linux-x86_64"
    CORE="$ROOT/lib/impartialkid_libretro.so"
    sha256sum "$CORE"
    cat "$ROOT/manifest.json"

The manifest records the source commit, workflow and run attempt, Ubuntu
runner distribution and architecture, compiler, CMake, glibc, and core digest.
Keep the archive with the test notes if you need to reproduce the exact host
run later.

## Install with the setup tool

Start RetroArch (Flatpak) and ES-DE once so both create their folders, then
quit both before running setup.

Firmware is your own step. Place `sl31253.rom` and `sl31254.rom` in the
RetroArch system directory, keeping the files outside the project checkout:

    SYSTEM_DIR="$HOME/.var/app/org.libretro.RetroArch/config/retroarch/system"
    mkdir -p "$SYSTEM_DIR"
    if [ -z "$OWNED_PSU1" ] || [ -z "$OWNED_PSU2" ]; then
      printf '%s\n' 'Set OWNED_PSU1 and OWNED_PSU2 to your own firmware files.' >&2
      exit 2
    fi
    cp -n -- "$OWNED_PSU1" "$SYSTEM_DIR/sl31253.rom"
    cp -n -- "$OWNED_PSU2" "$SYSTEM_DIR/sl31254.rom"

Setup only reads the firmware and checks the 1 KiB length and documented
identity of each file. It never writes them. Fix whatever it reports and run it
again. If a destination already exists, compare it with the intended file
before replacing it.

Run the tool from the extracted archive, passing the downloaded `.tar.gz` and
the archive SHA-256 from the verifier summary:

    python3 "$ROOT/tools/setup-steam-deck.py" "$ARCHIVE" --sha256 "$EXPECTED_ARCHIVE_SHA256"

From a source checkout the same script is `tools/setup-steam-deck.py`. Keep the
archive under its original file name. If the browser delivered a zip, pass the
inner `.tar.gz`. The tool verifies the archive and manifest, then prints the
installed core digest, the files it wrote and the launch command.

Setup writes two files: the core in the Flatpak RetroArch cores directory and
`custom_systems/es_systems.xml` in the ES-DE application directory. It never
changes `retroarch.cfg`, gamelists, firmware, saves or states. The custom
entry hides the bundled Channel F emulator choices, so ES-DE offers only this
core for Channel F.

Setup stops without changing anything when a different core already occupies
the filename or a different Channel F entry already exists. `--replace` backs
up the original and replaces it. An extra command in a replaced entry is
removed and kept only in the backup. Whenever setup edits an existing
`es_systems.xml`, with or without `--replace`, it keeps the original and
prints the backup path. A core of the same name that shadows the Flatpak
directory elsewhere must be moved by you.

If a run is interrupted or fails midway, the next run restores the original
files first, or run `python3 "$ROOT/tools/setup-steam-deck.py" --recover`.
Setup keeps its journal and backups in `~/.local/state/impartialkid-setup`.
Exit codes: 0 done, 1 refused or failed with everything restored, 2 usage, 3
recovery incomplete. For 3, copy the printed backup over the printed target,
then run `--recover` again.

ES-DE reads `ESDE_APPDATA_DIR` when it is set. Compare the application
directory and launch command that setup prints with ES-DE's `es_log.txt`,
since Gaming Mode may see a different PATH. Cartridge names with spaces work.
Names containing a double quote, dollar sign or backtick are not supported by
the command.

Live Steam Deck behavior of the setup tool has not been checked yet. Only
generated test trees and archives have exercised it.

In RetroArch, load the verified Impartialkid core and choose Start Core to
exercise the firmware-only route. To test a supported cartridge, use Load
Content and select an owned, supported raw ROM-only image with a .bin, .rom or
.chf extension. Do not use an archive or a dummy cartridge to test firmware
startup. A failed firmware or cartridge load should show a fixed refusal and
leave the active session available for retry.

The command has one raw cartridge argument enclosed in quotes. ES-DE supplies
the selected path through %ROMRAW%, so a filename such as Supported Cart.bin
stays one argument. The template does not claim that firmware-only launch is
available from the ES-DE entry; record the observed behavior for the installed
frontend version.

The local template check can be run from the project checkout:

    ./tools/check-linux-candidate.sh --check-es-de-template docs/es-de-channelf.xml

## Run the owner-local Video Whizball check

Run `tools/check-whizball.sh` from the source checkout with the owner-local
NTSC firmware pair and Video Whizball cart in `.local/deck-retail-comparison/`
and the retained Court Fix core in `.local/retail-boot/candidates/`. Use
`--core FILE --sha256 DIGEST` to exercise a later pinned candidate and
`--media DIR` for a different local media directory with the same layout.

The check exercises the reference and candidate through RetroArch on a
virtual display. It looks for the red court, presses RetroPad B to check
the settings transition, verifies clean exit at the frame limit, and
repeats the candidate launch. It stores screenshots, logs, and separate
frontend profiles under `.local/retail-boot/whizball-checks/`. Those profiles
isolate controller settings, remaps, playlists, saves, and states from the
regular installation.

On x86-64 Linux with RetroArch installed, the command uses that installation,
Xvfb, xdotool, Python with Pillow, and the installed FreeChaF core. Supply
`--reference FILE` if the reference is outside the standard Debian core
directory. On macOS the Linux ELF requires a Linux runtime. The command runs
Debian's pinned RetroArch package and a pinned FreeChaF build in an offline
test container. Docker downloads the build dependencies before any owner
media is mounted.

## Qualification notes

Tie every host result to the same source commit, run attempt, artifact ID,
archive SHA-256 and core SHA-256 from the successful verifier job. Test the
RetroArch Start Core route, a supported cart route, missing-firmware refusal,
both hands and the four panel actions. From ES-DE, launch the same supported
cart, quit back to ES-DE and relaunch. Record whether that installed version
supports a firmware-only launch from the Channel F entry.

For each installed frontend, record recognizable video, audible tones, load
time, pacing readings at 15, 30 and 60 seconds, stalls, audio gaps, and
quit/relaunch behavior. Follow the bounds in channel-f-ntsc.md. Keep firmware,
cartridges, private paths, inventory and raw logs under .local/ or outside
the checkout. Public evidence should contain only the candidate identity,
frontend version/install type, invocation type, controls and summarized
observations.

For boot diagnosis, `tools/trace-channel-f-boot.py --help` in the source
checkout describes the bounded no-input probe. Use `--baseline-core` with
an earlier Impartialkid core to compare both builds against the same firmware
and cartridge. The JSON shows the first frame with different raw pixels and
the first frame if one build stopped before the other. Inspect the first
recognizable screen during live qualification. A row with multiple colors is
useful for comparing startup output.
