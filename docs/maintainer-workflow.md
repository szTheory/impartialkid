# Maintainer workflow

## Planning and public Git

The source repo ignores `.planning/`, `.local/` and `.gsd/`. Keep planning in a
separate checkout at `.planning/`. Project maintainers obtain its private
repository URL privately and can clone it into that directory in a fresh source
checkout. OpenGSD can read and write there with `commit_docs: false`. Save it
independently at useful checkpoints. Its seed includes a local save helper.
Review planning before backing it up. Keep credentials, ROMs, firmware, logs,
inventory and machine-specific records in `.local/` or outside both histories.

Install the public Git guards with `git config --local core.hooksPath .githooks`
from the source checkout. The commit guard checks the index. The push guard
checks the complete history of outgoing refs. The GitHub job checks history
without cloning the planning repo. These checks cover reserved paths including
a forced planning gitlink. Review content and staged diffs for sensitive data
in other locations, and keep local inputs out of release staging. CI can detect
a leak after a push, so run the local guards before sending refs. Avoid sweeping
ignored directories with `git clean -xdf`.

Full development and release checks should run from a public-only checkout
with synthetic or rights-cleared inputs. An owner-local gameplay run is a
separate manual check and can yield a minimized public regression without
publishing the original content or log.

## CI platforms

Pull requests run Linux checks only. Branch protection on `main` should require
the single `gate` check; the other jobs either feed it or do not run on pull
requests.

The `platform-macos` and `platform-windows` jobs run on pushes to the listed
branches and tags, weekly when `main` has moved since the last successful
scheduled run, and by manual dispatch. macOS runs `tools/check.sh`. Windows
builds and tests the core without the libfuturo integration and without the
tests of the POSIX-only Steam Deck and maintainer tools.

A release needs `platform-macos` to succeed in the push run that built the
candidate. A skipped, missing or failed job makes the rehearsal below refuse; a
weekly or manual run does not stand in for it. Windows does not block a release
yet. Its job may fail without failing the run, so check its result. It is
intended to become required later. GitHub disables scheduled workflows in a
public repository after 60 days without activity.

## Rehearse promotion of a CI archive

`tools/promote-rehearsal.py` rehearses promotion of a Linux x86-64 candidate
archive that CI already built. It lives in the checkout, not in the archive. It
needs an authenticated `gh` and network access, and it makes only read-only API
requests. It never rebuilds, tags, releases or uploads anything. Publication
needs separate authorization.

Collect the inputs from a finished push run. The run page gives the run ID, the
attempt and the ID of the candidate job's artifact. The verifier job reports the
archive, core and container digests. `--describe-run RUN_ID` prints those
values from the verifier job log as flag lines for copying. That output is a
convenience, not verification: the rehearsal still checks every value against
the run record and the downloaded bytes.

    python3 -B tools/promote-rehearsal.py \
      --artifact-id ARTIFACT_ID --run-id RUN_ID --run-attempt ATTEMPT \
      --tag-target TAG_TARGET --archive-sha256 ARCHIVE_DIGEST \
      --core-sha256 CORE_DIGEST [--container-sha256 CONTAINER_DIGEST] \
      [--repo OWNER/NAME] [--stage-root DIR]

The tag target is either a 40-hex commit, for a tag that does not exist yet, or
a tag name. A tag name is resolved through the remote, never through the local
checkout.

Before anything is staged the script refuses on any of these:

- the archive, core or container digest differs from the flag or the record
- the manifest source commit differs from the run's head commit
- the tag target differs from the run's head commit, or a named tag points
  elsewhere
- the workflow or run is not the expected one
- a candidate or platform job did not succeed (the one commit built before the
  platform jobs existed is exempt from the platform jobs)
- the run attempt or its conclusion is not the expected successful push run
- the artifact identity, expiry or fork origin is wrong
- the archive members break the rules shared with the setup tool

Exit 0 means staged or already staged. Exit 1 means a refusal or a failure.
After a refusal nothing is staged. If a failed write cannot clean up after
itself, the message names the leftover path to remove by hand. A later run
sweeps stale `.partial-*` directories before it writes. Exit 2 means a usage
error.

A staged candidate goes under `.local/retail-boot/promotion/`, in a directory
named after the archive. It holds the archive byte for byte, a `SHA256SUMS`
file that works with `sha256sum --check`, and `provenance.json`, which is
marked as a rehearsal and not published. Running the same command again
reports that the candidate is already staged and changes nothing. A different
archive at the same path is refused.

The rehearsal adds identity and provenance proof. It does not repeat the ELF or
ABI checks. The verifier job already ran those on the same bytes.

## Retained owner-local boot and input checks

`catalog/replay-batch-1.json` is the batch source for `tools/check-retail-boot.py`.
It checks a four-title replay set against a pinned core, not the full admitted
set. The identities are the sizes and CRC-32 values in the standard cart table
of the generated `src/host/libretro/channel_f_catalog.h`: Videocart 1 (2048
bytes, `ff4768b0`), Videocart 2 (2048 bytes, `1570934b`), Video Whizball (3072
bytes, `65fdfe49`) and Pro Football (4096 bytes, `a1ae99be`). The firmware pair
must also match its public CRC-32 values.

Lay out the local media directory with `system/` holding `sl31253.rom` and
`sl31254.rom`, and `carts/` holding `videocart-1.bin`, `videocart-2.bin`,
`video-whizball.bin` and `pro-football.bin`. Keep it under `.local/`. The core
SHA-256 is a required argument with no default.

    python3 -B tools/check-retail-boot.py --core FILE --sha256 DIGEST \
      [--batch MANIFEST] [--catalog CATALOG] [--media DIR] [--title all|KEY] \
      [--report DIR] [--frames N] [--observe]

`--batch` reads `catalog/replay-batch-1.json` and writes one `report-<key>.json`
per title plus `report-summary.json`. A calibrated row asserts its bounds and may
print `pass`. A structural row is an observation: it prints `structural-only`
and is counted separately, never as a pass. `--title` filters one row.
`--observe` records measurements without asserting the bounds. `--frames` needs
`--observe` and a single `--title`, and cannot be combined with `--batch`,
because the manifest owns the frame budget. `--report` picks the report directory. Reports
go under `.local/retail-boot/retail-checks/` and hold measurements only, never
media bytes or pictures. The script loads the Linux x86-64 core natively, so run
it on a Linux x86-64 host or in a Linux container, not on macOS.

Videocart 2's first cartridge fetch and first mixed frame limits come from a
local `--observe` calibration on the pinned core; the manifest records the core
SHA-256, date, route and observed values. Video Whizball's limits come from
recorded qualification evidence. Videocart 1 and Pro Football use boot limits
calibrated on the pinned core. Videocart 1 and Videocart 2 also require a frame
change within 60 frames of the panel Start press. Every case checks that the
requested frames complete and the two cold launches match.

The check copies the pinned core into a private directory under `.local/`,
confirms the copy hashes to the pin and loads that copy, so the bytes that were
pinned are the bytes that run. Rows without an asserted input response report
`input: not asserted` on a boot pass.

Owner replay is a separate, human-gated step. Record each run in
`catalog/owner-batch-1.json` with the build digest, a generic host route, an ISO
date, the result, the checkpoint flag and a short observation. Only a run whose
result is `verified` counts as owner-verified; a boot-checked row is never
playable.

Public CI runs these scripts only against generated media and a generated
identity table. A pass there does not show that the owner's cartridges boot.

The Video Whizball frontend check in `docs/steam-deck.md` remains the
RetroArch-level check. It now accepts `--reports DIR` to place its run
directory somewhere other than the default. Inside the checkout the directory
must lie under `.local/` without symbolic links, and outside the checkout it
must not resolve into the tree. Owner media and reports stay under `.local/` or
outside the checkout.
