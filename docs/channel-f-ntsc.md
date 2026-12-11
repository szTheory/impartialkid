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
The `IKD1` marker continues to select the Phase 1 diagnostic route. Cartridge
board type is not inferred from file length: there is no universal in-band
board marker in the available metadata. Production accepts only exact
published `(length, CRC-32)` identities for standard ROM-only boards.

| Cartridge | Board | Length | CRC-32/ISO-HDLC | Policy |
|---|---|---:|---:|---|
| Videocart 1 | ROM-only | 2048 | `ff4768b0` | supported |
| Video Whizball | ROM-only | 3072 | `65fdfe49` | supported |
| Pro Football | ROM-only | 4096 | `a1ae99be` | supported |
| Maze | RAM board | 2048 | `4d42b296` | known unsupported |
| Maze, alternate dump | RAM board | 2048 | `0a948b61` | known unsupported |
| Hangman | RAM board | 3072 | `9238d6ce` | known unsupported |
| Ordtävling | RAM board | 3072 | `3a386e79` | known unsupported |
| Rat' Mal | RAM board | 4096 | `87752425` | known unsupported |
| Chess / Schach | RAM board | 6144 | `04fb6dce` | known unsupported |
| Multicart | banked board | 262144 | `a1ecbd58` | known unsupported |
| Multicart, earlier dump | banked board | 262144 | `ad4ebe3f` | known unsupported |

The sizes, CRCs and board labels are published metadata facts from the
[CC0-1.0 MAME Channel F software list at the same revision](https://github.com/mamedev/mame/blob/954def46685cd0276671138fbd032036b1a771fb/hash/channelf.xml).
No software-list implementation or game bytes are included. The test module
uses a separate generated identity table; those synthetic values are absent
from the production module and are not installable.

Refusal messages distinguish malformed or container input, a known RAM/banked
board, an unknown board, and input beyond the media scan or mapped window. For
unknown input, use a published ROM-only identity. For a known unsupported board,
use a supported ROM-only cart. Container files must be extracted before load.

## Address map and unpopulated reads

The F8 user guide describes PSU memory and reset/address behavior. The Channel F
driver declares PSU 1 at `0x0000–0x03ff`, PSU 2 at `0x0400–0x07ff`, and the
program area from `0x0800` through `0xffff`. This leaves a maximum mapped cart
span of 63,488 bytes. Known unsupported board tuples are checked before that
smaller mapping limit; unknown content is scanned only up to 262,144 bytes.

For empty or out-of-image cartridge reads, this implementation returns `0xff`
as a deterministic compatibility convention matching the independently
observed [MAME slot behavior](https://github.com/mamedev/mame/blob/954def46685cd0276671138fbd032036b1a771fb/src/devices/bus/chanf/slot.cpp).
The F8 guide describes a bidirectional data bus but does not guarantee an
electrical value for a floating, unpopulated socket. Therefore `0xff` is not
claimed as a primary-source hardware measurement; physical qualification may
refine it.

## Initial NTSC A/V profile

The service-board schematic shows the colorburst source and divider/counter
nets used by horizontal and vertical timing ([Fairchild FVE100 schematic,
sheets 1–2](https://seanriddle.com/fairchild_schematics.pdf)). The F8 guide's
clock section and the schematic support a CPU Phi rate of 3,579,545 / 2 Hz.
For an independent timing comparison, the NTSC model in the [MAME driver](https://github.com/mamedev/mame/blob/954def46685cd0276671138fbd032036b1a771fb/src/mame/fairchild/channelf.cpp)
uses a 3.579545 MHz color reference, 256 × 264 total raster and pixel clock
3,579,545 × 8 / 7. That yields 29,568 CPU Phi cycles per frame and about
60.5307 frames per second. The driver is a comparison model, not a primary
hardware witness.

The original profile retains a 128 × 64 logical backing plane and exposes a
102 × 58 crop beginning at logical cell `(4, 4)`, with a 16:9 frontend aspect.
This crop converts the driver's visible raster near `(8,16)` to two-pixel-wide
and four-line-high logical cells. The dimensions also agree with the secondary
[VESwiki resolution](https://channelf.se/veswiki/index.php?title=Resolution)
and [video RAM notes](https://channelf.se/veswiki/index.php?title=VRAM). The
diagnostic continues to expose its independent 128 × 64, 60000/1001 profile.

The generated first-frame witness writes one foreground cell and checks a white
pixel on a black background. The FVE100 schematic independently identifies
foreground/background and color-data signal paths. Full color selection and
palette timing remain for the next machine-device slice and Deck qualification;
the two-color witness is not a complete palette claim. A silent guest produces
signed 16-bit mono at 48 kHz with all samples zero. The derived count is
48,000 × 29,568 / 1,789,772.5 ≈ 792.9857 samples per frame, so the first two
frames contain 792 and 793 samples. Non-silent tone shape and pacing have not
been qualified by this media-loader slice.

## Sources

- [Fairchild F8 User's Guide, May 1976](https://bitsavers.trailing-edge.com/components/fairchild/f8/67095665B_F8_Users_Guide_May76.pdf)
- [Fairchild VES service manual](https://archive.org/details/Fairchild_VES_Service_Manual_1976_Fairchild)
- [Fairchild FVE100 service schematic](https://seanriddle.com/fairchild_schematics.pdf)
- [MAME Channel F driver and software list, revision `954def46685cd0276671138fbd032036b1a771fb`](https://github.com/mamedev/mame/tree/954def46685cd0276671138fbd032036b1a771fb)
- [Libretro core development guidance](https://docs.libretro.com/development/cores/developing-cores/)
