# Agent entry point

## Start here

1. [`README.md`](README.md): what the project is, its status, how to build
   and test, and an index of the documents.
2. [`docs/n64/TODO.md`](docs/n64/TODO.md): the open work. Section 2 lists
   the questions waiting for the owner.
3. [`docs/n64/TESTING.md`](docs/n64/TESTING.md) and
   [`docs/n64/MEASURING.md`](docs/n64/MEASURING.md): how to check a change
   in ares, and how to decide it.

Branches: `main` is the main branch: the exact build (every game's state
matches the interpret-only reference), and where the work is. `hle-draft`
was an exploration of an inexact build without the emulated timing
(`HLEDRAFT=1`); it is kept for reference only, for solutions worth bringing
over, and will not be merged (owner direction 2026-12-24). Other branches
are experiments and history.
`n64-bringup` is the exact reference up to 2026-12-08 and is now part of
`main`.

Never commit ROMs or anything made from them (generated C, coverage files,
traces, dumps, disassembly, game screenshots); the license is PolyForm
Noncommercial. The three test games' ROMs are not in the repository: ask the
owner for them, or work with the synthetic test ROM
(`n64/tools/ppu_test_rom.py`), which holds no game data.

## Contributions

Contributors are not required to create their own fork.

## Target (owner direction, 2026-11-12)

SuperDuperFX targets only the Nintendo 64: libdragon, the VR4300 CPU, the RSP
and the RDP. Every recompiled game builds for N64 hardware and nothing else.
There are no desktop, Windows, Xbox or mobile targets. Do not keep
cross-platform fallbacks or abstractions for N64-specific mechanisms (FPU
register use, RSP microcode, cache layout). Host-side tools that run on the
developer's machine (generators, test harnesses) remain tools,
not targets. Measure on N64: ares, and the owner's EverDrive for hardware
questions.

## Work

The N64 work list is [`docs/n64/TODO.md`](docs/n64/TODO.md); the test games
are Super Mario World, Joe & Mac 2 and Pitfall. Questions waiting for the
owner are listed in its section 2 ("Owner decisions"): do not settle one in
a change without asking, and add new ones there.

Owner direction 2026-12-04 (`docs/n64/CPU_REDESIGN.md`, step 8): a proper
design becomes the default; one that measures slower is fixed or removed,
not left as an option. A default
changes by owner decision, with numbers on all three games
([`docs/n64/MEASURING.md`](docs/n64/MEASURING.md), "Deciding").

Owner decision 2026-12-30: the default build runs the 65816 on the compact
interpreter (`docs/n64/CODE_SIZE.md`, section 4). Tier 1 and the JIT
are not in the tree since 2026-12-31: the branch `tier1-jit-ref` (`385aa17`) keeps
them, for reference. Also 2026-12-30: a finished
step does not keep its old way as a `0`; a reference is kept for each whole
part instead (`docs/n64/BUILD_OPTIONS.md` lists them).
