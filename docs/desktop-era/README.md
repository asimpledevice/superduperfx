# Desktop-era notes

These notes come from SNESRecomp, the desktop project SuperDuperFX was forked
from. They describe desktop hosts (Windows, SDL, the original-Xbox budget),
the desktop launcher, mods and content packs, other games (Mega Man X, Super
Metroid, DKC2, SMK and others) or optimization campaigns run on the desktop.

They are kept for their history and for the reasoning behind code that is
still in the runtime. They are not current guidance for this project:

- SuperDuperFX targets only the N64 (`AGENTS.md`, "Target").
- Their measurements were taken on desktop machines and do not apply. Measure
  as [`docs/n64/MEASURING.md`](../n64/MEASURING.md) describes.
- Some code they describe is still compiled into the N64 build (for example
  the widescreen shadow, `ws_shadow.c`); some is not built for the N64 at all
  (MSU-1, the mod runtime). Check `n64/Makefile`, not these notes.

Evidence files these notes cite (`qualification/`, `measurements/`, local
paths on the owner's machines) were never part of this repository; the links
say so.

Current notes: [`docs/n64/`](../n64/) for the N64 work, and the remaining
notes in [`docs/`](../) for the recompiler and the runtime's contracts.
