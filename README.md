# Impartialkid

Impartialkid is an early-stage Fairchild Channel F emulator written in portable
C. It runs original NTSC Channel F software as a libretro core.

## Get it

[v1.2.0-rc.2](https://github.com/szTheory/impartialkid/releases/tag/v1.2.0-rc.2)
is a prerelease for Linux x86-64. Follow the
[Steam Deck install guide](docs/steam-deck.md), which covers RetroArch Flatpak
with ES-DE, upgrading, rolling back and installing by hand.

You supply your own NTSC firmware (`sl31253.rom` and `sl31254.rom`) and
cartridge files. None are included.

## What works

The core accepts four cartridges: Videocart 1, Video Whizball, Pro Football and
Videocart 2 (Desert Fox / Shooting Gallery). Other cartridges are refused. The
[release notes](https://github.com/szTheory/impartialkid/releases/tag/v1.2.0-rc.2)
say what was checked for this build and where.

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
