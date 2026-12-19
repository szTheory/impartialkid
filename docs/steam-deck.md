# Linux and Steam Deck setup

Impartialkid is a Fairchild Channel F emulator core for RetroArch and other
libretro frontends. This guide covers Linux x86-64. The included setup tool
handles one arrangement, RetroArch Flatpak with ES-DE, and needs `python3`.
If you do not use RetroArch Flatpak together with ES-DE, follow the manual
steps further down.

Bring your own NTSC firmware and cartridge images. The project includes
neither. The core admits 35 standard ROM-only identities by exact file size and
CRC-32; the [Channel F NTSC media policy](channel-f-ntsc.md) lists the identity
table. Other cartridges are refused.

Compatibility is published as three separate claims: admitted identities,
boot-checked titles and owner-verified titles. Only an owner-verified title is
playable. The generated `channel-f-replay-evidence` region in the
[replay evidence](channel-f-ntsc.md#replay-evidence) table records the separate
counts and the four-title replay set.

Each release provides an archive and a `SHA256SUMS` file. The archive holds the
libretro core, license notices, this documentation, an ES-DE template, the
setup tool and a provenance manifest.

The core is built on Ubuntu 22.04 x86_64, where CI checks its ELF
architecture, runtime dependencies, versioned glibc symbols and libretro
behavior.

## Download and verify

Open the [releases page](https://github.com/szTheory/impartialkid/releases) and
choose your version. Download the `.tar.gz` archive and `SHA256SUMS` into a new,
empty directory named `impartialkid` inside your `Downloads` directory. If that
directory already holds an earlier download, move it aside first. Keep the
archive under its original file name.

Run the commands in this section in one terminal, and keep that terminal open
for the install or upgrade that follows. First check the download:

    cd "$HOME/Downloads/impartialkid"
    sha256sum --check SHA256SUMS

Stop here if this does not report `OK`. Download both files again, and do not
extract an archive that fails the check.

Then extract the archive:

    EXPECTED_ARCHIVE_SHA256=$(awk '{print $1}' SHA256SUMS)
    ARCHIVE="$PWD/$(awk '{print $2}' SHA256SUMS)"
    EXTRACT_DIR="$PWD/candidate"
    mkdir -p "$EXTRACT_DIR"
    tar -xzf "$ARCHIVE" -C "$EXTRACT_DIR"
    ROOT="$EXTRACT_DIR/impartialkid-linux-x86_64"
    CORE="$ROOT/lib/impartialkid_libretro.so"
    sha256sum "$CORE"
    cat "$ROOT/manifest.json"

Compare the core digest with the one in the release notes and in the manifest.
The manifest also records the source commit, workflow run, build host, compiler,
CMake and glibc.

## Install with the setup tool

Start RetroArch (Flatpak) and ES-DE once so both create their folders, then
quit both before running setup.

Firmware is your own step. Set `OWNED_PSU1` and `OWNED_PSU2` to your two
firmware files, then copy them into the RetroArch system directory:

    SYSTEM_DIR="$HOME/.var/app/org.libretro.RetroArch/config/retroarch/system"
    mkdir -p "$SYSTEM_DIR"
    cp -n -- "${OWNED_PSU1:?Set OWNED_PSU1 to your PSU 1 firmware file}" "$SYSTEM_DIR/sl31253.rom"
    cp -n -- "${OWNED_PSU2:?Set OWNED_PSU2 to your PSU 2 firmware file}" "$SYSTEM_DIR/sl31254.rom"

Some versions of `cp`, including coreutils 9.4 and 9.5, warn that the behavior
of `-n` is non-portable. You can ignore that warning here and in the manual
steps: an existing file is still kept.

Setup only reads the firmware and checks the 1 KiB length and documented
identity of each file. It never writes them. Fix whatever it reports and run it
again. If a destination already exists, compare it with the intended file
before replacing it.

Run the tool from the extracted archive. It takes the downloaded archive and the
digest you read from `SHA256SUMS`:

    python3 "$ROOT/tools/setup-steam-deck.py" "$ARCHIVE" --sha256 "$EXPECTED_ARCHIVE_SHA256"

The tool verifies the archive and manifest, then prints the installed core
digest, the files it wrote and the launch command. From a source checkout the
same script is `tools/setup-steam-deck.py`.

Setup writes two files: the core in the Flatpak RetroArch cores directory and
`custom_systems/es_systems.xml` in the ES-DE application directory. It never
changes `retroarch.cfg`, gamelists, firmware, saves or states. The custom
entry hides the bundled Channel F emulator choices, so ES-DE offers only this
core for Channel F.

Known limit: ES-DE can keep a saved emulator choice for a game or a system that
no longer exists, and can go on showing its old name. To see what actually ran,
check the launch command in ES-DE's `es_log.txt`. Change the saved choice in
ES-DE.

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

## Upgrade from v1.3.0-rc.1 and roll back

### Upgrade

These steps are for RetroArch Flatpak with ES-DE. If you installed v1.3.0-rc.1 another
way, for example into a standalone or EmuDeck RetroArch, use
[Install by hand](#install-by-hand-without-retroarch-flatpak) instead. It keeps
the v1.3.0-rc.1 core as `impartialkid_libretro.so.backup`. Copy that file back to roll
back.

1. Quit RetroArch and ES-DE.
2. Move the earlier download aside, then download and verify the new version as
   described above.
3. In the same terminal, run the setup tool with `--replace`. Without that
   option the tool refuses to overwrite the v1.3.0-rc.1 core and changes nothing.

       python3 "$ROOT/tools/setup-steam-deck.py" "$ARCHIVE" --sha256 "$EXPECTED_ARCHIVE_SHA256" --replace

4. Write down the paths on the `Installed core:` line and on the
   `Backup of the original impartialkid_libretro.so:` line. You need both to
   roll back. A second run prints `Already installed.`, the core SHA-256 and
   the launch command, but not these paths. Setup also keeps the backups at
   `~/.local/state/impartialkid-setup/backups/<run>/core` and
   `~/.local/state/impartialkid-setup/backups/<run>/systems`.
   If a `Backup of the original es_systems.xml:` line appears, write that path
   down too.

If a different core with the same name sits in a directory that ES-DE searches
before the Flatpak one, setup refuses even with `--replace`. Move that file
yourself. This version's tool cannot install the v1.3.0-rc.1 archive, and `--recover` handles only
interrupted runs, so use the steps below to go back.

### Roll back

Quit RetroArch and ES-DE. Set `BACKUP` to the recorded backup path and
`INSTALLED_CORE` to the recorded installed core path, then copy the old core
back:

    cp -- "${BACKUP:?Set BACKUP to the recorded core backup path}" "${INSTALLED_CORE:?Set INSTALLED_CORE to the recorded installed core path}"
    sha256sum "$BACKUP" "$INSTALLED_CORE"

The two digests must match. If setup also printed a backup of `es_systems.xml`,
copy that file back over `custom_systems/es_systems.xml` in the same way.

## Install by hand without RetroArch Flatpak

Use these steps instead of the setup tool for a standalone, EmuDeck or other
RetroArch installation, or for RetroArch Flatpak without ES-DE. Each variant
keeps its cores and system files in its own directories, so confirm them in your
installation first. For RetroArch Flatpak the usual directories are
`$HOME/.var/app/org.libretro.RetroArch/config/retroarch/cores` and
`$HOME/.var/app/org.libretro.RetroArch/config/retroarch/system`. If you do not
use ES-DE, stop after the firmware step. Quit RetroArch and ES-DE before copying
anything.

In the terminal you used to download and verify, set these variables:

- `RETROARCH_CORE_DIR`: your RetroArch cores directory
- `RETROARCH_SYSTEM_DIR`: your RetroArch system directory
- `OWNED_PSU1` and `OWNED_PSU2`: your own firmware files

`ROOT` and `CORE` are already set by the download steps. Check the variables and
create both directories:

    : "${ROOT:?Set ROOT to the extracted impartialkid-linux-x86_64 directory}"
    : "${CORE:?Set CORE to the extracted core file}"
    : "${RETROARCH_CORE_DIR:?Set RETROARCH_CORE_DIR to your RetroArch cores directory}"
    : "${RETROARCH_SYSTEM_DIR:?Set RETROARCH_SYSTEM_DIR to your RetroArch system directory}"
    : "${OWNED_PSU1:?Set OWNED_PSU1 to your PSU 1 firmware file}"
    : "${OWNED_PSU2:?Set OWNED_PSU2 to your PSU 2 firmware file}"
    mkdir -p "$RETROARCH_CORE_DIR" "$RETROARCH_SYSTEM_DIR"

Install the core. If a different core already has the filename, this first
copies it to `impartialkid_libretro.so.backup`, and refuses if that backup name
is taken:

    TARGET="$RETROARCH_CORE_DIR/impartialkid_libretro.so"
    if [ ! -f "$CORE" ] || [ ! -d "$RETROARCH_CORE_DIR" ]; then
      printf '%s\n' 'Nothing copied: set CORE and RETROARCH_CORE_DIR first.' >&2
      false
    elif [ ! -e "$TARGET" ]; then
      cp -n -- "$CORE" "$TARGET"
    elif ! cmp -s -- "$CORE" "$TARGET"; then
      if [ -e "$TARGET.backup" ]; then
        printf '%s\n' "Nothing copied: $TARGET.backup already exists." >&2
        false
      else
        cp -p -- "$TARGET" "$TARGET.backup" && cp -- "$CORE" "$TARGET" ||
          { printf '%s\n' 'The core was not replaced cleanly.' >&2; false; }
      fi
    fi
    sha256sum "$TARGET"

The digest must match the core digest you checked after extracting. To go back
to the previous core, copy the `.backup` file over the installed one.

Copy the firmware without overwriting existing files:

    [ -e "$RETROARCH_SYSTEM_DIR/sl31253.rom" ] || cp -n -- "${OWNED_PSU1:?}" "${RETROARCH_SYSTEM_DIR:?}/sl31253.rom"
    [ -e "$RETROARCH_SYSTEM_DIR/sl31254.rom" ] || cp -n -- "${OWNED_PSU2:?}" "${RETROARCH_SYSTEM_DIR:?}/sl31254.rom"

The core checks the length and documented identity of each firmware file. If a
file was already there, compare it with yours.

For ES-DE, the custom systems file is `custom_systems/es_systems.xml` in the
ES-DE application directory. The block below uses `ESDE_APPDATA_DIR` when it is
set and `~/ES-DE` otherwise. Packaged and EmuDeck installs can use another
directory, so check yours and set `ESDE_DIR` to it first. The block copies the
included template only when no file exists, and prints the path it used:

    ESDE_DIR="${ESDE_DIR:-${ESDE_APPDATA_DIR:-$HOME/ES-DE}}"
    ESDE_SYSTEMS="$ESDE_DIR/custom_systems/es_systems.xml"
    mkdir -p "$ESDE_DIR/custom_systems"
    if [ -e "$ESDE_SYSTEMS" ]; then
      printf '%s\n' "$ESDE_SYSTEMS exists. Merge the channelf entry by hand."
    else
      cp -n -- "$ROOT/docs/es-de-channelf.xml" "$ESDE_SYSTEMS" &&
        printf '%s\n' "Wrote $ESDE_SYSTEMS"
    fi

If the file exists, merge only the template's single `channelf` system into its
`systemList`. Update an existing `channelf` entry instead of adding a second
one, keep every other entry, and do not add `loadExclusive`. Then check that
ES-DE resolves `%EMULATOR_RETROARCH%` and `%CORE_RETROARCH%` to the RetroArch
and core directory you meant to use.

## Use the core

In RetroArch, load the Impartialkid core and choose Start Core to run the
firmware alone. To play a supported cartridge, use Load Content and select your
own raw ROM-only image with a .bin, .rom or .chf extension. Do not use an
archive or a dummy cartridge to test firmware startup. The core refuses a
failed firmware or cartridge load and sends the frontend a fixed message: to its
log if the frontend provides one, otherwise as an on-screen message. Correct the
file and load again.

The ES-DE command has one raw cartridge argument enclosed in quotes. ES-DE
supplies the selected path through %ROMRAW%, so a filename such as Supported
Cart.bin stays one argument. The template does not claim that firmware-only
launch is available from the ES-DE entry.

## Save states and rewind

The core supports save slots and rewind. Enable rewind in RetroArch under
Settings → Frame Throttle → Rewind (granularity 1 is a good default), bind a
save-state key and a load-state key, then save during play, continue, and load
the slot back. A slot also loads after you quit and relaunch RetroArch. Rewind
steps back through play while you hold its key. Run-ahead is unavailable for
this core.

State files can contain picture and video memory. Keep test states in an
isolated directory, and turn off the frontend's auto save state and auto load
state settings before a session so an existing state is never loaded by
accident. A state is tied to its firmware and cartridge identity; loading a
state made with different media is refused and the running game continues.

The [video and sound model](channel-f-ntsc.md) records the measured save and
load cost, the limits (no migration of older state formats, no RAM-cart states,
no libfuturo snapshots) and the audible check that is still pending.

## Deck status

v1.3.0-rc.1 was checked by the owner on a Steam Deck with RetroArch Flatpak
1.22.2 through the regular ES-DE Video Whizball entry, with isolated saves and
states: a slot saved during play loaded back within the session and after a
relaunch, and rewind stepped back through play. Live audio restoration was not
separately scored. Results differ by build; CI does not test SteamOS or a
RetroArch installation, and the release notes for your version state what was
checked on a Deck.

## Maintainer checks from a source checkout

These checks need a source checkout. Their tools are not in the release
archive.

The ES-DE template check:

    ./tools/check-linux-candidate.sh --check-es-de-template docs/es-de-channelf.xml

### Run the owner-local Video Whizball check

Run `tools/check-whizball.sh` with the owner-local NTSC firmware pair and Video
Whizball cart in `.local/deck-retail-comparison/`. Keep the core under test in
`.local/retail-boot/candidates/` and always pass `--core FILE --sha256 DIGEST`,
because the script's default names an older core. Use `--media DIR` for a
different local media directory with the same layout.

The check exercises the reference and candidate through RetroArch on a
virtual display. It looks for the red court, presses RetroPad B to check
the settings transition, verifies clean exit at the frame limit, and
repeats the candidate launch. On an Xbox-style pad, RetroPad B is physical
Xbox A; wait for the red GAME 14 court to settle, then hold it until the red
score changes to 11 (see [the control mapping](channel-f-ntsc.md#controls-and-installed-frontend-qualification)).
It stores screenshots, logs, and separate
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

### Qualification notes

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

For boot diagnosis, `tools/trace-channel-f-boot.py --help` describes the
bounded no-input probe. Use `--baseline-core` with an earlier Impartialkid core
to compare both builds against the same firmware and cartridge. The JSON shows
the first frame with different raw pixels and the first frame if one build
stopped before the other. Inspect the first recognizable screen during live
qualification. A row with multiple colors is useful for comparing startup
output.
