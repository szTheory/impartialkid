# Linux and Steam Deck candidate setup

This guide uses the single archive produced and smoke-tested by the
Public history workflow. The archive contains the production libretro core,
license notices, public setup documentation, a local ES-DE template and a
provenance manifest. It contains no firmware, games, generated test module or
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

## Install RetroArch files

Use the core directory and system directory belonging to the installed
RetroArch variant. On Steam Deck, those locations differ across standalone,
Flatpak and EmuDeck setups. Confirm them from that installation before copying
files.

    if [ -z "$RETROARCH_CORE_DIR" ]; then
      printf '%s\n' 'Set RETROARCH_CORE_DIR to the installed RetroArch cores directory.' >&2
      exit 2
    fi
    if [ -z "$RETROARCH_SYSTEM_DIR" ]; then
      printf '%s\n' 'Set RETROARCH_SYSTEM_DIR to the installed RetroArch system directory.' >&2
      exit 2
    fi
    mkdir -p "$RETROARCH_CORE_DIR" "$RETROARCH_SYSTEM_DIR"
    cp -n -- "$CORE" "$RETROARCH_CORE_DIR/impartialkid_libretro.so"
    sha256sum "$RETROARCH_CORE_DIR/impartialkid_libretro.so"

Compare this installed digest with the candidate core digest before testing.
If a different core already occupies that filename, back it up and install
the candidate, then check the digest again.

Place your own NTSC PSU files in the RetroArch system directory using the
published names. Keep those files outside the project checkout:

    if [ -z "$OWNED_PSU1" ] || [ -z "$OWNED_PSU2" ]; then
      printf '%s\n' 'Set OWNED_PSU1 and OWNED_PSU2 to your own firmware files.' >&2
      exit 2
    fi
    cp -n -- "$OWNED_PSU1" "$RETROARCH_SYSTEM_DIR/sl31253.rom"
    cp -n -- "$OWNED_PSU2" "$RETROARCH_SYSTEM_DIR/sl31254.rom"

The frontend checks the 1 KiB length and documented identity of each file.
Firmware is not bundled. If a destination already exists, compare it with the
intended file before replacing it.

In RetroArch, load the verified Impartialkid core and choose Start Core to
exercise the firmware-only route. To test a supported cartridge, use Load
Content and select an owned, supported raw ROM-only image with a .bin, .rom or
.chf extension. Do not use an archive or a dummy cartridge to test firmware
startup. A failed firmware or cartridge load should show a fixed refusal and
leave the active session available for retry.

## Add the ES-DE Channel F entry

First record the ES-DE version, installation type and custom-systems directory.
For standard Linux installs the documented directory is
~/ES-DE/custom_systems/es_systems.xml; packaged and EmuDeck variants can use
another home directory. Check the selected install before copying the template.

The included docs/es-de-channelf.xml contains one Channel F entry. If there
is no local custom systems file, copy the template without overwriting an
existing file:

    mkdir -p "$HOME/ES-DE/custom_systems"
    cp -n -- "$ROOT/docs/es-de-channelf.xml" "$HOME/ES-DE/custom_systems/es_systems.xml"

If a custom systems file already exists, keep its other entries. Merge only
the template's single channelf system entry into its existing systemList. If
a channelf override already exists, update that entry while leaving the other
entries intact. Do not add loadExclusive; ES-DE should continue to load its
bundled systems. Confirm the install's %EMULATOR_RETROARCH% and
%CORE_RETROARCH% lookup resolves to RetroArch and the verified core directory.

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
