# Agent entry point

## Start here

1. [`README.md`](README.md): what the project is, its status, how to build
   and test, and an index of the documents.
2. [`docs/n64/TODO.md`](docs/n64/TODO.md): the open work. Section 2 lists
   the questions waiting for the owner.
3. [`docs/n64/TESTING.md`](docs/n64/TESTING.md) and
   [`docs/n64/MEASURING.md`](docs/n64/MEASURING.md): how to check a change
   in ares, and how to decide it.

Branches: `main` is the exact build (every game's state matches the
interpret-only reference) and the default. `hle-draft` is `main` plus the
HLE draft and Tier 1, behind `HLEDRAFT=1` and `TIER1=1`; merge `main` into
it, not the other way. Other branches are experiments and history.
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
developer's machine (the recompiler, generators, test harnesses) remain tools,
not targets. Measure on N64: ares, and the owner's EverDrive for hardware
questions.

## Optimization scope (owner direction, 2026-10-28)

Prioritize game-agnostic mechanisms in the shared snesrecomp engine. Each game
may improve or remain neutral; a reproducible regression in one game cannot
be offset by gains elsewhere. Equal percentage gains are not required.

When custom renderers duplicate a useful mechanism, reuse an existing shared
facility or elevate the mechanism into the engine with real consumer validation.
Keep game-specific scene, asset and camera policy in title adapters. Moving
game-specific code or adding an unused abstraction is not engine consolidation.

Owner direction 2026-10-29: reject concrete proposals that show no value;
explicitly defer dedicated memory-budget work. Up to three concurrent item
agents are authorized, one item per agent, with isolated worktrees/evidence
and independent result review. Non-N64 platforms are out of scope (see
Target). Games remain test consumers; new title-specific adoption is outside
the engine queue. Publish at the end.

The engine queue these directions were first written for (MMX, Super
Metroid, X2/X3, SMK's DSP-1, the R8 questions, and the desktop burndown notes, now removed) predates the N64-only target and is
history. The N64 work list is [`docs/n64/TODO.md`](docs/n64/TODO.md); the
test games are Super Mario World, Joe & Mac 2 and Pitfall. Questions waiting
for the owner are listed in its section 2 ("Owner decisions"): do not settle
one in a change without asking, and add new ones there.

Owner direction 2026-12-04 (`docs/n64/CPU_REDESIGN.md`, step 8): a proper
design becomes the default; one that measures slower is fixed or removed,
not left as an option. `0` stays the reference for each default. A default
changes by owner decision, with numbers on all three games
([`docs/n64/MEASURING.md`](docs/n64/MEASURING.md), "Deciding").

## Orientation for the HLE draft

When the HLE draft work gets lost in detail, re-read
[what the CPU does for audio and video](docs/n64/CPU_INVENTORY.md): each job,
its nearest N64 hardware, and whether it stays on the CPU.

## HLE/LLE policy

For HLE/LLE replacements and accuracy/performance tradeoffs, follow the shared
[HLE policy](https://github.com/mstan/recomp-ai-rules/blob/main/HLE.md)
(`F:\Projects\recomp-template\HLE.md` in the owner's workspace).

Maintain a functioning LLE reference for the replaced behavior. Select HLE or
LLE at build time; preserve the caller contract while allowing different
algorithms, private state, internal timing and documented minute differences.
Keep exact-core validation requirements scoped to exact-core changes.

Measure representative whole-title N64 cost and validate affected gameplay
before promoting HLE defaults. Follow [`docs/n64/MEASURING.md`](docs/n64/MEASURING.md)
for measurement and `docs/DSP1_IMPLEMENTATIONS.md` for DSP-1 build selection.
Desktop results do not apply.
