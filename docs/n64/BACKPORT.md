# Work from `hle-draft` brought to `main` (2026-12-16)

Owner direction 2026-12-16: take what the HLE draft built that does not
depend on dropping the clock, one item at a time, keeping `main`'s
reference behaviour as 0 and measuring each on the three games. Order:
the S-DSP and tooling items, then the translator's speedups, then Tier 1
with cycles, then the lifted sound driver once its differences on the
exact build are explained.

All numbers: ares with console timing, `main`'s defaults (`ROMPAGING=1`
for Joe & Mac 2 and Pitfall, as `README.md` says), medians of 60-frame
windows over the frames both builds reached. The machine was loaded by
other runs: ares's console timing does not depend on that, but how far a
run got does, so some windows are short.

## Group 1: the S-DSP model and tooling

Brought over: the two chip-model fixes (a key on restarts the voice's
pitch counter and clears its ENDX bit; the sample that takes a key on is
silent), the front end's optimisations (lazy envelope at block events, no
echo check while no line is the echo's, block records written in place;
`FEDEFER` and `FEPARK` as switches, off), `N64_FE_PROF`,
`N64_SPCHLE_LOG`, `build_run.sh` keeping the linked program. Not brought:
the coverage explorer (it came with Tier 1); `ROMPAGING=1` as the default
(an owner decision for the draft's builds; `main` keeps 0).

**State.** Against `main`, every state hash (game RAM, sound RAM, S-DSP
output, every 30 frames) is equal on the three games with the two chip
fixes taken out (SMW to frame 360, Pitfall to 1830). With them, the S-DSP
output differs (SMW from frame 90, JM2 from 270, Pitfall from 720), and
in Pitfall, whose driver reads ENDX and ENVX, sound RAM and at 5 of 61
frames game RAM (from frame 1500). The fixes are the hardware's
behaviour; nobody has listened.

**Speed: slower on `main`.** The front end's optimisations, which made the
draft's run stage 4 to 9% faster, make `main`'s slower, with or without
the chip fixes:

| | frames | `main` run | without the fixes | with `FEPARK=1 FEDEFER=1` too |
|---|---|---|---|---|
| SMW | 540-4560 | 41.17 ms | 41.68 (+1.2%) | 43.52 (+5.7%, with the fixes) |
| JM2 | 720-2280 | 18.13 ms | 18.42 (+1.6%) | 19.43 (+7.2%) |
| Pitfall | 720-1200 | 19.52 ms | 20.49 (+5.0%) | 21.68 (+11.1%) |

Why is not known. A guess: `main` brings the front end up to date at many
small SPC catch-ups, where the draft does it at a batch's end. Section 2 of
[TODO.md](TODO.md) holds the decision.

## Group 2: the translator's speedups

Brought over: `JITXFER` (calls, jumps and returns chain), `JITMEMO` (event
time memo), `JITCHASH` (hashed chain index), `JITCSLOTS` (chain table
size), with the draft's other translator commits whose switches stay off
here; the speedups the owner removed on the draft (`JITNZL`, `JITCREG`,
`JITSOFT`, the lifting stages) are not brought. The translator's draft
switch reads as 0 outside the draft (`interp_bridge.c`).

Five switches refuse to build without the draft (`#error`): `JITXSH`,
`JITIND`, `JITCCONT`, `JITBLEAN`, `JITSRUN`. They were written for
translated code that keeps no time; on `main` each needs a version that
keeps cycles. Not done; removed from `main` on 2026-12-30, they are on
`hle-draft`.

With `JITXFER=1 JITMEMO=1 JITCHASH=1 JITCSLOTS=512` (all four; defaults
unchanged):

- The torture test (`n64/tools/jit816_torture.sh`, `TORTURE_IO=1
  TORTURE_IND=1`) passes against the interpreter: seed 3, 1,082 sampled
  frames; seed 15, 914.
- State hashes equal to the build without them on the three games (SMW to
  frame 360, JM2 to 2640, Pitfall to 1800).
- Speed:

| | frames | run | whole frame |
|---|---|---|---|
| SMW | 540-4320 | 41.23 -> 40.52 ms (-1.7%) | 51.01 -> 50.53 (-0.9%) |
| JM2 | 720-2160 | 18.38 -> 18.28 ms (-0.5%) | 31.30 -> 31.32 (+0.1%) |
| Pitfall | 720-1080 (6 windows) | 20.15 -> 19.12 ms (-5.1%) | 27.54 -> 26.50 (-3.8%) |

Their default on `main` is an owner decision (section 2 of
[TODO.md](TODO.md)).

## Owner decisions (2026-12-17)

- Tier 1 on `main` is the default, without the code cache ([TIER1_C.md](TIER1_C.md),
  "Tier 1 on main"; `ROMPAGING=1` with it).
- Group 1's front-end optimisations stay, although slower on `main`; why
  is to be looked into.
- Group 2's four switches are on by default.
- 2026-12-18: Tier 1 on `main` keeps 99% (`T1KEEP=990`) with `T1OOL=1`, and
  the code cache with far calls (`T1COLD=1 T1CACHE=256 T1FAR=1`) is on; the
  two stacks are 64 KB each ([TIER1_C.md](TIER1_C.md), "Why the code cache
  is slower on main").
