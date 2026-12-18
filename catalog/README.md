# Channel F identity catalog

`channel_f_catalog.json` is the single source of truth for the Channel F
cartridge identities this core admits. The C table in
`src/host/libretro/channel_f_catalog.h` and the identity region in
`docs/channel-f-ntsc.md` are generated from it.

## Provenance

- Source: MAME `hash/channelf.xml`
- Revision: `954def46685cd0276671138fbd032036b1a771fb`
- Provenance page:
  <https://github.com/mamedev/mame/blob/954def46685cd0276671138fbd032036b1a771fb/hash/channelf.xml>
- Raw fetch URL (returns XML):
  <https://raw.githubusercontent.com/mamedev/mame/954def46685cd0276671138fbd032036b1a771fb/hash/channelf.xml>
- License: CC0-1.0
- XML SHA-256:
  `6fda4db4867b1e52db394b5dfea6ccf1b96df6f1bd5dbd172003a8a33b0f0c7f`

The GitHub blob URL above is the human-readable provenance page; it serves HTML.
Only the raw URL (or a maintainer local copy) returns the XML. The generator
verifies the SHA-256 before parsing and refuses on any mismatch.

The catalog holds no ROM bytes. It records only published metadata (short name,
description, MAME slot, byte length, CRC-32) and needs no network at build or
test time. CI reads the committed JSON and never fetches the XML.

## Admission rule

An identity is admitted when its MAME `slot` is `std` (a standard ROM-only
board). Every other slot is refused with its board class. The board class comes
from the catalog `slot`, never from the file length: Whizball (3072 bytes,
standard) and Hangman (3072 bytes, RAM) are the counterexample. The generator
fails if `admitted` does not equal `slot == "std"`.

Admitted and owner-verified are different claims. The catalog records admitted
identities only; it says nothing about playability. Owner-verified titles are
recorded in release notes with a build digest, host route, date and named
checkpoint. No blended "N games supported" total appears anywhere.

## Replay batches

`replay-batch-1.json` is the committed batch manifest. It holds each title's
catalog identity, expected size and CRC-32, bounds status, calibration
provenance, named checkpoint and categories. `owner-batch-1.json` holds the
owner runs: a build digest, a generic host route, an ISO date, the result, the
checkpoint flag and a short observation.

A calibrated row asserts its bounds and may pass. A structural row is an
observation labelled `structural-only` and is never a pass. Only an owner run
whose result is `verified` is playable. The generated replay-evidence region in
`docs/channel-f-ntsc.md` and `README.md` publishes admitted, boot-checked and
owner-verified separately, with no blended total.

## Regeneration

Edit the JSON, never the generated header. The generator is the only writer of
derived artifacts. Every error names the catalog entry.

Maintainer extraction from the pinned XML (offline; verify the SHA-256 first):

```sh
python3 -B tools/generate-channel-f-catalog.py --source-xml .local/channelf.xml
```

Render the C header and the docs identity region from the committed JSON:

```sh
python3 -B tools/generate-channel-f-catalog.py
```

CI drift check (writes nothing, exits 1 on the first differing line):

```sh
python3 -B tools/generate-channel-f-catalog.py --check
```

Regeneration is byte-identical: entries are sorted by `(size, CRC-32)`, JSON
keys are sorted, the C header is ASCII with `\n` newlines, and no timestamp,
host name or absolute path is emitted.
