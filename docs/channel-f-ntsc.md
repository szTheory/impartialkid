# Channel F NTSC media policy

The original-profile libretro route accepts either Start Core or a positively
identified raw ROM-only cartridge. It reads system firmware from the frontend's
system directory and never logs owner paths or media bytes.

## Firmware slots

Place the two 1 KiB files in the frontend system directory:

| Slot | Filename | Length | CRC-32/ISO-HDLC |
|---|---|---:|---:|
| PSU 1, address `0x0000` | `sl31253.rom` | 1024 | `04694ed9` |
| PSU 2, address `0x0400` | `sl31254.rom` | 1024 | `9c047ba3` |

The identifiers follow the NTSC ROM declarations in the [MAME Channel F
driver at revision `954def46685cd0276671138fbd032036b1a771fb`](https://github.com/mamedev/mame/blob/954def46685cd0276671138fbd032036b1a771fb/src/mame/fairchild/channelf.cpp).
The two CRCs identify expected dumps for compatibility; CRC-32 is not an
authenticity check and collisions are possible. The firmware bytes are not
included with the project. Each read is bounded to 1024 bytes plus one probe
byte so a short file, extra data and read error are reported separately.

The frontend receives a fixed, slot-specific message for unavailable system
directory, missing file, short or long file, I/O error, or identity mismatch.
Correct the named file in the frontend system directory and retry. A failed
replacement leaves the active machine and its A/V profile selected.

## Raw cartridge policy

Raw `.bin`, `.rom` and `.chf` data is read from the in-memory libretro span.
The `IKD1` marker selects the built-in diagnostic route. Cartridge
board type is not inferred from file length: there is no universal in-band
board marker in the available metadata. Production accepts only exact
published `(length, CRC-32)` identities for standard ROM-only boards.

<!-- BEGIN GENERATED: channel-f-identities -->
### Admitted standard ROM-only identities

| Cartridge | Board | Length | CRC-32/ISO-HDLC | Policy |
|---|---|---:|---:|---|
| Baseball (`baseball`) | ROM-only | 2048 | `01129bcd` | admitted |
| Spitfire (prototype) (`spitfirep`) | ROM-only | 2048 | `0a728afc` | admitted |
| Memory Match 1 & 2 (`memory`) | ROM-only | 2048 | `104b5e18` | admitted |
| Desert Fox / Shooting Gallery (`dsrtfox`) | ROM-only | 2048 | `1570934b` | admitted |
| Space War (`spacewar`) | ROM-only | 2048 | `22ef49e8` | admitted |
| Magic Numbers / Mind Reader / Nim (`magicnum`) | ROM-only | 2048 | `24da0529` | admitted |
| Robot War / Torpedo Alley (`robotwar`) | ROM-only | 2048 | `38241e4f` | admitted |
| Color Organ (prototype) (`clrorgan`) | ROM-only | 2048 | `3fa2d4eb` | admitted |
| Democart 1 (`democrt1`) | ROM-only | 2048 | `42727ad5` | admitted |
| Democart 2 (`democrt2`) | ROM-only | 2048 | `44cf1d89` | admitted |
| Math Quiz 2 (`mthquiz2`) | ROM-only | 2048 | `4aa7ea97` | admitted |
| Spitfire (`spitfire`) | ROM-only | 2048 | `5357c5f6` | admitted |
| Drag Race (`dragrace`) | ROM-only | 2048 | `6a64dda3` | admitted |
| Muehle / Tontauben-Schiessen / Kreatives Malspiel / Videoscope (Germany) (`muehle`) | ROM-only | 2048 | `7124dc59` | admitted |
| Pinball Challenge (alt) (`pinballa`) | ROM-only | 2048 | `7cadf0fd` | admitted |
| Robot War (prototype) (`robotwarp`) | ROM-only | 2048 | `7f62a23c` | admitted |
| Bowling (`bowling`) | ROM-only | 2048 | `94322c79` | admitted |
| Backgammon / Acey-Deucey (`backgamm`) | ROM-only | 2048 | `a1731b52` | admitted |
| Galactic Space Wars (prototype) (`galacticp`) | ROM-only | 2048 | `a61258a8` | admitted |
| Slot Machine (`slotmchn`) | ROM-only | 2048 | `b7eabd08` | admitted |
| Math Quiz 1 (`mthquiz1`) | ROM-only | 2048 | `bb4c24a2` | admitted |
| Pinball Challenge (`pinball`) | ROM-only | 2048 | `c610b330` | admitted |
| Galactic Space Wars / Lunar Lander (`galactic`) | ROM-only | 2048 | `c8ef3410` | admitted |
| Sonar Search (`sonrsrch`) | ROM-only | 2048 | `dbdc56bf` | admitted |
| Dodge It (`dodgeit`) | ROM-only | 2048 | `e3c1811c` | admitted |
| Video Blackjack (`vblckjck`) | ROM-only | 2048 | `e98d4456` | admitted |
| Checkers (`checkers`) | ROM-only | 2048 | `fdae7044` | admitted |
| Tic-Tac-Toe / Shooting Gallery / Doodle / Quadra-Doodle (`tctactoe`) | ROM-only | 2048 | `ff4768b0` | admitted |
| Video Whizball (`whizball`) | ROM-only | 3072 | `65fdfe49` | admitted |
| Casino Poker (`casinop`) | ROM-only | 4096 | `5aa30c12` | admitted |
| Draw Poker (prototype) (`drawpkr`) | ROM-only | 4096 | `619fcc00` | admitted |
| Football (prototype) (`football`) | ROM-only | 4096 | `7e5dafea` | admitted |
| Alien Invasion (`alieninv`) | ROM-only | 4096 | `85e00865` | admitted |
| Pro Football (`pfootbll`) | ROM-only | 4096 | `a1ae99be` | admitted |
| Werbetextcassette (`werbetxt`) | ROM-only | 4096 | `da351c39` | admitted |

### Refused non-standard identities

| Cartridge | Board | Length | CRC-32/ISO-HDLC | Policy |
|---|---|---:|---:|---|
| Maze / Jailbreak / Blind-man's-bluff / Trailblazer (alt) (`mazea`) | RAM board | 2048 | `0a948b61` | refused: RAM board (maze class) |
| Maze / Jailbreak / Blind-man's-bluff / Trailblazer (`maze`) | RAM board | 2048 | `4d42b296` | refused: RAM board (maze class) |
| Ordtävling (Sweden) (`ordtvlng`) | RAM board | 3072 | `3a386e79` | refused: RAM board (hangman class) |
| Rat' Mal (Germany) (`ratmal`) | RAM board | 3072 | `87752425` | refused: RAM board (hangman class) |
| Hangman (`hangman`) | RAM board | 3072 | `9238d6ce` | refused: RAM board (hangman class) |
| Schach (Germany) (`schach`) | RAM board | 6144 | `04fb6dce` | refused: RAM board (chess class) |
| Channel F Multi-Cart (final) (`multicrt`) | banked board | 262144 | `a1ecbd58` | refused: banked board (MAME slot multi) |
| Channel F Multi-Cart (older) (`multicrto`) | banked board | 262144 | `ad4ebe3f` | refused: banked board (MAME slot multi_old) |
<!-- END GENERATED: channel-f-identities -->

The sizes, CRCs and board labels are published metadata facts from the
[CC0-1.0 MAME Channel F software list at the same revision](https://github.com/mamedev/mame/blob/954def46685cd0276671138fbd032036b1a771fb/hash/channelf.xml).
No software-list implementation or game bytes are included. The test module
uses a separate generated identity table; those synthetic values are absent
from the production module and are not installable.

Refusal messages distinguish malformed or container input, a known RAM/banked
board, an unknown board, and input beyond the media scan or mapped window. For
unknown input, use a published ROM-only identity. For a known unsupported board,
use a supported ROM-only cart. Container files must be extracted before load.

## Replay evidence

Admission is an identity match. Boot-checked is a bounded harness observation.
Owner-verified is a named checkpoint on a named build, host route and date. Only
an owner-verified row is playable. The counts and table below are generated by
`tools/render-replay-evidence.py` from the catalog, the batch manifest and the
owner-results file.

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

## Address map and unpopulated reads

The F8 user guide describes PSU memory and reset/address behavior. The Channel F
driver declares PSU 1 at `0x0000–0x03ff`, PSU 2 at `0x0400–0x07ff`, and the
program area from `0x0800` through `0xffff`. This leaves a maximum mapped cart
span of 63,488 bytes. Known unsupported board tuples are checked before that
smaller mapping limit; unknown content is scanned only up to 262,144 bytes.

For empty or out-of-image cartridge reads, this implementation returns `0xff`
as a deterministic idle convention. The F8 guide describes a bidirectional data
bus but does not guarantee an electrical value for a floating, unpopulated
socket. Therefore `0xff` is not claimed as a primary-source hardware
measurement; physical qualification may refine it.

## F3850 execution model

The original profile implements the F3850 opcode families and W status bits
from Fairchild's [F8 Guide to Programming (1976), opcode, status, ROMC and
timing tables](https://www.bitsavers.org/components/fairchild/f8/67095664_F8_Guide_To_Programming_1976.pdf)
and the [F8 User's Guide (May 1976)](https://bitsavers.trailing-edge.com/components/fairchild/f8/67095665B_F8_Users_Guide_May76.pdf).
The native test checks every encoding and uses exact and one-Phi-short
budgets for legal instructions. Generated programs cover all byte pairs for
binary add and compare and all two-digit packed decimal pairs for AMD and ASD.
The decimal instructions take their status from the binary sum, then correct
each digit separately using its carry. PI and JMP leave the high byte of the
target in the accumulator.

The branch matrix covers every BT and BF condition mask and W value, all BR7
low ISAR values, and offsets at and around the signed boundaries. ROMC 01 adds
the signed offset to the displacement byte address. Untaken branches use
ROMC 03 and advance past that byte. The console has no modeled external
interrupt source, so DI and EI update the instruction-visible interrupt bit.

One original guest cycle is one Phi period at 3,579,545 / 2 Hz. Instruction
effects retire atomically; an instruction that crosses a frame boundary carries
its Phi overrun into the next frame. The FVE100 board schematic identifies the
colorburst source and horizontal/vertical divider paths ([Fairchild FVE100
schematic, sheets 1–2](https://seanriddle.com/fairchild_schematics.pdf)). As a
secondary raster comparison, the [MAME Channel F model](https://github.com/mamedev/mame/blob/954def46685cd0276671138fbd032036b1a771fb/src/mame/fairchild/channelf.cpp)
uses a 3.579545 MHz color reference, 256 × 264 total raster and pixel clock
3,579,545 × 8 / 7. These values yield 29,568 Phi periods per frame and
60.5307 frames per second. This is a software timing model, not a physical
console measurement.

## Video and sound model

The deterministic machine keeps a 128 × 64 logical backing plane and exposes a
102 × 58 crop from logical cell `(4, 4)` with a 16:9 frontend aspect. This
corresponds to the model's visible raster near `(8, 16)`, represented as two
horizontal pixels and four raster lines per logical cell. The crop also agrees
with the secondary [VESwiki resolution](https://channelf.se/veswiki/index.php?title=Resolution)
and [video RAM notes](https://channelf.se/veswiki/index.php?title=VRAM). For each
logical row, the high bits of cells 125 and 126 select the background among
black, light blue, light gray and light green. A black-background line renders
all three foreground codes white. The other line palettes render the same
codes blue, red and green. The FVE100 schematic identifies the color-data and
foreground/background paths. The palette values are deterministic digital
approximations.

The board's sound divider and selector paths motivate three deterministic
square-wave periods of 1,820, 3,640 and 14,560 Phi periods. At the NTSC Phi
rate these are about 983.4, 491.7 and 122.9 Hz. Selector `00` is silent. A
transition from silence to an active selector starts a 50 ms linear envelope.
Row writes and changes between active selectors leave the envelope running.
The envelope's shape, amplitude and decay follow the emulator's model of the
board circuit and have not been checked against hardware, so their accuracy is
unverified. Speaker acoustics have not been measured. The native API returns signed 16-bit mono at
48 kHz; libretro duplicates the samples into stereo at the ABI edge. The exact
rational frame average is 792.9857 samples, with 792 and 793 samples in the
first two frames and 475,791 samples across 600 frames.

Generated tests independently check VRAM strobe gating, palette cells, crop
edges, active-low inputs, tone periods and decay, long-run sample counts, and
reset/replay. The diagnostic profile retains its existing 128 × 64,
60000/1001 video and audio behavior.

## Controls and installed-frontend qualification

Each hand is a separate libretro joypad port. Both ports map D-pad directions
to movement, L/R to counter-clockwise/clockwise, and A/B to pull/push.
Port 0 also maps L2 to TIME, R2 to HOLD, Select to MODE and Start to START.
Static `RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS` entries label every action so
the frontend can remap them. A disconnected hand stops polling only that port;
the other controller and panel remain independent. The native API receives a
typed state with four panel bits and eight bits per hand. Guest reads from
port 4 return the column latch while the left hand is gated. Port 5 reads
return the row and tone latch.

On an Xbox-style pad, RetroArch's default mapping swaps the face buttons:
physical Xbox A is RetroPad B (push), and physical Xbox B is RetroPad A (pull).
For Video Whizball, wait for the red GAME 14 court to settle, then hold
physical Xbox A until the red score changes to 11. Physical Xbox B does nothing
there. Short taps are missed, so hold the button rather than tapping; a second
press is only needed if the first was too short.

### Save states and rewind

Save slots and rewind were exercised through this core in an
isolated RetroArch 1.14 container session on a workstation. A slot saved during play
loaded back to the same court within the session and after quitting and
relaunching the frontend; rewind stepped back across the screen change and play
resumed. The measured cost was about 72 microseconds per save and 89
microseconds per load (min/max 69–144 and 86–162 microseconds) for the
36,176-byte state on an unoptimized workstation build; the exact line is
recorded with the phase evidence.

Run-ahead is unavailable under the profile-local `savestate_features =
"serialized"` claim: the frontend logs `Run-Ahead unavailable` and disables it.
A future tracked core-info file or a `deterministic` claim would require
re-qualifying run-ahead. The v1.3.0-rc.1 release records a Steam Deck save-state
check through the regular ES-DE entry: a slot saved during play loaded back
within the session and after relaunching, and rewind stepped back through play.
The audible quality of rewind is still pending a scored check. Before a live
session, check the frontend's auto save state and auto load state settings, and
keep test states in an isolated directory.

The v1.3.0-rc.1 release notes record a Steam Deck check on Video Whizball:
save, load, relaunch-then-load and rewind through the regular ES-DE entry. That
check predates this candidate's core. Before claiming owner playability of a
given build, run the following bounded smoke procedure on the installed
frontend:

1. With rewind, run-ahead and fast-forward off, load Start Core and each
   supported ROM-only game you intend to qualify. Require recognizable content
   within 10 seconds for each load. The save-state checks above use rewind on in
   an isolated profile; do not enable it for this cadence and audio pass.
2. Run the supported cartridge continuously for 60 seconds. Record the
   advertised cadence and frontend FPS at 15, 30 and 60 seconds. Each reading
   must be within the larger of 1 FPS or 2% of 60.5307 FPS.
3. Require no visible stall longer than 0.25 seconds and no audio underrun or
   unintended gap longer than 0.25 seconds after initial load. If the frontend
   has no underrun counter, repeatedly trigger sound at 15, 30 and 60 seconds;
   each trigger must be audible without crackle or dropout. Record frontend
   resampling settings if its UI exposes them.

The generated native and dynamic-ABI tests do not establish Deck performance or
physical hardware accuracy. The release notes for your version state what was
checked on a Deck.

## Sources

- [Fairchild F8 User's Guide, May 1976](https://bitsavers.trailing-edge.com/components/fairchild/f8/67095665B_F8_Users_Guide_May76.pdf)
- [Fairchild F8 Guide to Programming, 1976](https://www.bitsavers.org/components/fairchild/f8/67095664_F8_Guide_To_Programming_1976.pdf)
- [Fairchild VES service manual](https://archive.org/details/Fairchild_VES_Service_Manual_1976_Fairchild)
- [Fairchild FVE100 service schematic](https://seanriddle.com/fairchild_schematics.pdf)
- [MAME Channel F driver and software list, revision `954def46685cd0276671138fbd032036b1a771fb`](https://github.com/mamedev/mame/tree/954def46685cd0276671138fbd032036b1a771fb)
- [Libretro core development guidance](https://docs.libretro.com/development/cores/developing-cores/)
