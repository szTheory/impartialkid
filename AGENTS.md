# Impartialkid

Impartialkid is a portable-C emulator project for the Fairchild Channel F.

- Keep one deterministic machine behind a small native C interface. Put file IO,
  platform policy, and libretro/libfuturo translation at the edges. Use domain
  names and introduce a boundary when it gives a device, host, or test clear
  ownership.
- Prioritize a qualified libfuturo route from the first usable machine slice.
  Keep libretro as the first owner-play route on RetroArch and ES-DE. Record
  exact artifacts and evidence for each host.
- For future hands-on Deck checks, default to launching from ES-DE in Gaming
  Mode through RetroArch Flatpak. Use the regular ES-DE game entry, verify
  its launch command and pinned core, and isolate test saves and states.
  Run the owner-local reference comparison and frontend relaunch check
  before asking for a specific physical controller, audio, or frontend
  observation that automation cannot settle.
- Prefer a small release-ready vertical slice and early user feedback. Cover
  success, failure and boundary behavior. Use deterministic properties,
  meaningful mutation checks and independent references where they reveal bugs.
  Minimize discoveries into ordinary regression tests.
- Keep owner data, firmware, game files and raw playtest logs in `.local/` or
  outside the checkout. Commit only deliberately publishable, rights-cleared
  materials. Read [maintainer workflow](docs/maintainer-workflow.md) before
  committing or packaging. Never include private source locations in public files.
- Maintainers with planning access should read `.planning/bootstrap/START-HERE.md`
  before OpenGSD kickoff and keep `.planning` in its own ignored Git checkout.
  Public contributors and CI can work from the public tree alone.
- At a milestone boundary, maintainers with planning access follow the
  rolling-roadmap refresh in `.planning/bootstrap/START-HERE.md`.
  Build, test and qualify release candidates at useful delivery points.
