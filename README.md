# Impartialkid

Impartialkid is an early-stage Fairchild Channel F emulator written in portable
C. It runs original NTSC Channel F software as a libretro core.

## Get it

[v1.4.0-rc.1](https://github.com/szTheory/impartialkid/releases/tag/v1.4.0-rc.1)
is a prerelease for Linux x86-64. Follow the
[Steam Deck install guide](docs/steam-deck.md), which covers RetroArch Flatpak
with ES-DE, upgrading, rolling back and installing by hand.

You supply your own NTSC firmware (`sl31253.rom` and `sl31254.rom`) and
cartridge files. None are included.

## What works

The core admits 35 standard ROM-only identities, matched by exact file size and
CRC-32. Other cartridges are refused. The
[release notes](https://github.com/szTheory/impartialkid/releases/tag/v1.4.0-rc.1)
say what was checked for this build and where.

Admission is an identity match. Boot-checked is a bounded harness observation.
Owner-verified is a named checkpoint on a named build, host route and date. Only
an owner-verified row is playable.

The counts are published as three separate claims. The catalog admits 35
standard ROM-only identities. The batch harness boot-checks 4 titles in batch 1.
Batch 1 records 3 owner-verified titles and 1 title not reached, as the generated
region below shows. The region records the four-title replay set; the
[media policy](docs/channel-f-ntsc.md#replay-evidence) carries the same table.

<!-- BEGIN GENERATED: channel-f-replay-evidence -->
Admitted: 35 standard ROM-only identities.
Boot-checked: 4 titles in batch 1.
Owner-verified: 3 titles for build f5edd1d7.

| Title | Length | CRC-32 | Admitted | Boot-checked | Owner-verified |
|---|---:|---:|---|---|---|
| Videocart 2 (Desert Fox / Shooting Gallery) (`videocart-2`) | 2048 | `1570934b` | yes | calibrated (build 71e2e669) | verified 2026-12-18 |
| Videocart 1 (`videocart-1`) | 2048 | `ff4768b0` | yes | calibrated (build 71e2e669) | verified 2026-12-18 |
| Video Whizball (`video-whizball`) | 3072 | `65fdfe49` | yes | boot-checked (recorded evidence) | verified 2026-12-19 |
| Pro Football (`pro-football`) | 4096 | `a1ae99be` | yes | calibrated (build 71e2e669) | not reached 2026-12-18 |
<!-- END GENERATED: channel-f-replay-evidence -->

These playability results are for build `f5edd1d7` on 2026-12-18 and 2026-12-19 through Steam Deck, RetroArch Flatpak and ES-DE Gaming Mode; the named checkpoint for each verified title is recorded in `catalog/replay-batch-1.json` (Videocart 2: the two-tank scene; Videocart 1: the grid and placing an X; Video Whizball: the GAME 14 court and the score changing to 11), and Pro Football was not reached.

Save states and rewind work through the core. A slot saved during play loads
back within the session and after relaunching RetroArch, and rewind steps back
through play. Run-ahead is unavailable. State files can hold picture and video
memory, so keep test states in an isolated directory; the
[Steam Deck install guide](docs/steam-deck.md) shows the setup. The
[video and sound model](docs/channel-f-ntsc.md) records the measured cost,
the controls and the limits: no migration of older state formats, no RAM-cart
states and no libfuturo snapshots. It also says what has not been compared with
original hardware.

The repository also holds a project-authored diagnostic that runs through the
native machine, libretro and a scoped libfuturo profile.

## Public check

Run the complete contributor gate from a clean public checkout:

    ./tools/check.sh

The command configures and builds native C, fetches the pinned public
libfuturo and Nesturbator sources, checks the exact required CTest set, and
runs the native, SDK, libretro ABI, staged-artifact, and machine-rule negative
control checks. CTest bounds each test run. Git fetches fail after 60 seconds
below 1 KiB/s. The gate also checks public-path hygiene and records the actual
source, toolchain, runtime, and staged artifact digests.

## Native diagnostic

The full check creates its build in a disposable directory. To keep a local
build and run the generated fixture directly:

    cmake -S . -B build -DBUILD_TESTING=ON -DIMPARTIALKID_ENABLE_LIBFUTURO=ON
    cmake --build build
    ./build/impartialkid-diagnostic --write-fixture build/channel-f.ikd
    ./build/impartialkid-diagnostic --run build/channel-f.ikd --cycles 100000

The fixture is original synthetic F8 code with a generated firmware window and
cartridge window. It exercises a bounded reset-to-frame path, one logical
joypad input, a 128x64 RGB diagnostic picture, and deterministic 48 kHz signed
16-bit audio. It is not a firmware dump or commercial game image.

The staged_diagnostic check installs an explicit local component containing
only the runner, generated fixture, libretro module, project license, and
vendored libretro ABI header as its notice. It checks the exact inventory and
digests, then runs both the staged CLI and the dynamic ABI harness against the
staged module and fixture. It leaves no release or submission artifact.

## Public dependency provenance

The libretro ABI uses the public libretro-common header pinned to
ae22debd425c33fe355ac2e51d9a140d7e8b3fa6
(SHA-256 469b0fbe2919ca9f5372b48a94ff8af51f70ee00c364798ec70670ecf6b7f9da).
Its MIT license notice is preserved with the staged diagnostic.

The libfuturo diagnostic is built from
szTheory/libfuturo@ee59aae281ff2d21a157c5aa2377197994fec559 and its pinned
Nesturbator source dependency
2338608ab184f040620a30d17756f5e06a42d4e3. The checked profile supports the
combined synthetic diagnostic input only; it does not establish loading
separate real firmware and cartridge content. See
[the libfuturo diagnostic notes](docs/libfuturo-diagnostic.md) for the
profile contract, source and relocated package evidence, limits, and
reproduction commands.

The public GitHub workflow runs the same check from a clean Linux checkout.
Its execution evidence belongs to that CI run; no CI result is implied by a
local pass.

See the [maintainer workflow](docs/maintainer-workflow.md) for source,
fixture, and release boundaries.
