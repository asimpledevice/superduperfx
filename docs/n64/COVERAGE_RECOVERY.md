# Recovering code at recomp time: coverage proof of concept

2026-12-11. Owner request: run brute-force disassembly, coverage runs and
state mutation ("game shark") over our three ROMs and see how much code the
recomper can recover on its own, without per-game cfg files. Companion:
[LIFTING_TRANSLATOR.md](LIFTING_TRANSLATOR.md). The tool is a host-side proof
of concept in `tools/n64/coverage/`; nothing here runs on the N64.

**Removed 2026-12-31** (owner decision). The branch `tier1-jit-ref`, at `385aa17`, has
the explorer and Z3; paths and options named here are that branch's. The rest of this file is history.

## Summary

- Code the explorer **ran** is almost exactly right: 99.99% of those bytes
  are code in the Super Mario World community disassembly (SMWDisX, US).
- Code that ran plus code **reached by following it** covers 93.1% of SMW's
  code (94.8% correct).
- Over half of what ran in SMW was reached only by state mutation, and it is
  as accurate as the rest.
- Proposed cutover (owner discussion, not decided as policy; adopted
  2026-12-12, see "Tier cutover"): code that ran
  (Tier 1) is translated at recomp time; everything else (Tier 2 and
  unknown) goes to the JIT.
- Loop optimization is kept in reserve: a census found little long-loop
  work beyond wait loops (already replayed) and sprite-table clears.

## The tool

`tools/n64/coverage/`, built with `build.sh` against the runner's 65816
interpreter (the LLE reference) and SPC700 core.

| File | Role |
|---|---|
| `cov.c` | Headless LoROM SNES and explorer. `cov ROM OUTDIR SECONDS` |
| `run_all.sh` | `run_all.sh SECONDS OUTROOT ROM...` |
| `disx_map.py` | Per-byte code/data map of SMW (US) from the SMWDisX source, read as text (asar is not run) |
| `compare.py` | Scores a run against that map |
| `loops.py` | Loop census from execution counts |
| `render.py` | Rough picture of the screen from a state dump, to see where a game is |
| `d65.py` | Minimal 65816 disassembler for inspection |

Machine model: bus, DMA, NMI and H/V IRQ timing, math and status registers,
joypad (auto and serial), SPC700 with ports and timers. No picture and no
S-DSP sound; DSP registers read back. HDMA is not run. About 2,100 frames/s
per process; four worker processes.

Diagnostic switches for the single-run mode (`cov ROM OUT 0 MODE FRAMES`):
`PCHIST=frame` (execution histogram from that frame), `PCDUMP=file`
(per-address counts), `DUMP=file` (VRAM, CGRAM, OAM, PPU registers, WRAM),
`DBG=1` (reason for each derail). Input modes: 0 none, 1 random, 2 menu
presser, 3 menu presser then random, 4 random without Start/Select,
5 menu presser then mode 4.

Outputs per ROM: `summary.txt`, `classes.bin` (per ROM byte: 1 ran,
2 reached statically, 3 data, 4 padding, 0 unknown) and `cov.bin`
(instruction starts by address and width state). (Since 2026-12-12 also
`ent.bin` (entries), `facts.bin` (D, DB and stack facts) and `sites.txt`
(indirect jump targets), which Tier 1 reads; see TIER1_C.md.) Never commit outputs:
they are derived from the ROM.

## Methods

Phases share one budget:

1. **Plain and menu runs.** 90 s with no input, and 120 s of a menu
   presser (Start, then A, every 2 s) to get past title screens.
2. **Input fuzzing** from snapshots, 120-frame windows; a window's snapshot
   is kept only if it found new code.
3. **Dispatch tables.** At each executed indirect jump, enumerate plausible
   table entries and run each.
4. **Frontier branches.** At each branch seen going one way only, either
   write the RAM value it tests (RAM solve) or force it.
5. **Mixed rounds** until the budget ends.

Safeguards: a run that executes BRK/COP/STP/WDM, code in I/O space, a stack
outside low WRAM, or (perturbed runs) bytes clean runs read as data is
rolled back 20,000 instructions and dropped. Coverage is kept as **clean**
(no perturbation in the snapshot's history) or **perturbation only**.

Afterwards: static tracing from executed code and table targets
(Tier 2), and superset scoring of the rest (opcode statistics trained on
the ROM's own code and data).

## Results (900 s per ROM)

| | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| ROM | 512 KB | 1 MB | 2 MB |
| Code that ran (Tier 1) | 17.09% | 8.16% | 1.11% |
| of which clean | 7.64% | 3.08% | 0.90% |
| Reached statically (Tier 2) | 7.83% | 0.54% | 0.02% |
| Data read by the game | 41.9% | 65.4% | 54.6% |
| Unknown | 26.9% | 21.2% | 41.3% |
| Clean code also read as data | 0.02% | 1.22% | 0.01% |

SMW and Joe & Mac 2 are from the run before the menu presser was added;
Pitfall is from the run after. A 20 s SMW smoke test with the menu presser
reached 5.84% in phase 1 against 4.65% without it.

### SMW against the disassembly

`disx_map.py` re-synchronizes at every label of the symbol file (6,624 of
6,624 matched) and its instruction lengths agree with the ROM's opcodes
(61,528 of 61,528). 99.4% of the ROM is classified.

| We said | Bytes | Really code | Precision | Share of SMW's code |
|---|---|---|---|---|
| Ran | 89,198 | 89,192 | 99.99% | 67.2% |
| Reached statically | 41,053 | 34,325 | 83.6% | 25.9% |
| Both | | | 94.8% | 93.1% |

99.48% of executed instruction starts are disassembly instruction starts.
The missed 7% is almost all marked unknown, not data: late-game and boss
routines. Static tracing errs in three ways:

- **Inline data after calls.** A dispatch routine that reads a pointer
  table placed after its call site and never returns there; the tracer
  decodes the table as code.
- **Width guesses.** An immediate's length depends on M or X.
- **Table entries that are not code pointers**, landing in music data,
  level tiles or padding.

### Pitfall: not a coverage failure

Pitfall first ran 4 instructions and stopped. Two fixes in the tool:

- The interpreter starts S at $0100; Pitfall pushes before setting its
  stack, so native-mode S became $00FF, which the derail rule rejected.
  The tool now starts S at $01FF and only rejects S above $1FFF.
- Random input rarely gets past the title screen, and in gameplay presses
  Start often enough to keep pausing. The menu presser gets Pitfall into
  the first level by frame 2,400.

Pitfall's native code is one 32 KB bank, fully accounted for (23,272 bytes
ran, 363 reached statically, 9,133 data). Game logic is bytecode run by an
interpreter in that bank (213 of about 225 handlers ran); the other banks
are compressed graphics, levels and scripts. The attract demo already
plays gameplay, so getting into the game found almost no new native code.

## Tier cutover (proposal)

(2026-12-13: adopted as the recomp pipeline by the owner on 2026-12-12 and
built behind `TIER1=1`; see [TIER1_C.md](TIER1_C.md) and the pipeline in
[LIFTING_TRANSLATOR.md](LIFTING_TRANSLATOR.md).)

Tier 1 (code that ran) is translated at recomp time with the full lifting
pipeline; Tier 2 and unknown code go to the JIT. Conditions:

1. Tier 1 blocks check their entry state (address, M/X/E) and fall back to
   the JIT on a mismatch.
2. Both sides keep guest registers and flags in the same homes at every
   sync point, so a handoff is a plain jump.
3. Builds are reproducible: fixed seeds and budget.
4. Tier 2 can be passed to the JIT as likely entries (early translation),
   never as truth.
5. Code run from RAM always goes to the JIT.
6. The interpreter stays as the LLE reference.

Open, for the owner: precompiled code must sit in RDRAM, so its size
competes with the JIT cache (dedicated memory-budget work is deferred).

## Loop census (kept in reserve)

Three-minute samples (boot, title, first level) with per-instruction
counts; `loops.py` finds back edges and classifies bodies.

| | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| Executed instructions in wait loops | 78% | 60% | 49% |
| **Share of the remaining work:** | | | |
| Clear/copy loops | 5.3% | 30.6% | 12.6% |
| Loops writing hardware registers | 18.5% | 1.1% | 5.1% |
| Loops with calls | 18.9% | 23.4% | 18.6% |
| Other loops | 15.1% | 29.9% | 27.3% |
| Tiny loops passing the unrolling rule | 1.2% | 12.5% | 0.3% |

- Wait loops are already skipped by the draft's wait replay.
- The hottest real loop in Joe & Mac 2 and Pitfall is the same idiom: hide
  unused sprites each frame by writing every fourth byte of a 512-byte
  sprite table. A clear/copy recognizer must handle **strided** fills.
- SMW's largest loops write hardware registers (sound uploads, palette
  and VRAM loops) and must keep their write order.
- Decompression loops (bit buffers in direct page) appear in "other".

Decision (owner, 2026-12-11): keep loop optimization for later, if longer
loops turn up deeper into gameplay. Re-run the census on longer play first.

## Not done

- Comparison with what the N64 build actually executes.
- Stricter static tracing (non-returning dispatch calls, tighter table
  filter), re-scored against SMWDisX.
- No ground truth for Joe & Mac 2 or Pitfall.

## Solving branches: the concolic frontier (2026-12-17, a trial)

Owner direction 2026-12-17: solve a frontier branch's condition instead of
pattern-matching it or forcing it. `COV_CONC=1` adds a job per frontier
branch (`tools/n64/coverage/conc.inc`): a traced run from the branch's
snapshot evaluates each instruction's lifted IR (lift816, the semantics
Tier 1 is checked against) over (value, expression) pairs, with WRAM bytes
read before the run writes them as inputs; at the branch its condition is
solved for the way not yet seen by trying every value of up to three
input bytes, and the run starts again from the snapshot with them.
Expressions past 512 nodes are taken at their value; the arena is
compacted when three quarters full (before that, most traces ran out of
room). Z3 is in `third_party/z3` for conditions wider than three bytes;
not used yet.

600 s per game, 4 workers, one game at a time, without and with:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| instructions found | 29,512 -> 28,215 | 34,410 -> 32,858 | 10,634 -> 10,642 |
| of them clean | 16,603 -> 16,521 | 12,107 -> 14,340 | 8,766 -> 8,779 |
| ran starts passing the code check | 90.1% -> 91.1% | 85.1% -> 86.7% | 88.5% -> 88.6% |
| found by the concolic jobs | 896 | 926 | 193 |
| concolic jobs / conditions from RAM / solved / branch flipped | 486 / 348 / 229 / 160 | 640 / 327 / 238 / 170 | 304 / 113 / 82 / 73 |
| conditions not from RAM / wider than 3 bytes / tracing lost | 134 / 74 / 0 | 112 / 52 / 191 | 167 / 28 / 11 |

Added beside the other methods it is no gain in total at this budget (its
jobs take budget, and mostly open branches the RAM-solve and forced jobs
open too); a solution flips the branch by the game's own logic 70-89% of
the time, accuracy is a little higher, and JM2's clean coverage grew (the
traced run replays from snapshots). Next: concolic first and the other
methods only where it cannot solve; joypad reads as inputs; JM2's lost
traces (all a read the IR does not make).

### Second cut: concolic first, the pad as input (2026-12-17)

Changes: a branch's first job is the concolic one, the RAM-solve or forced
job only once it fails; each frame's pad bytes are inputs (the traced run
keeps the snapshot's input, the run after it replays it with the solved
frame's reads overridden, random input only after the branch); an
instruction's fetches are matched by its length, not a window after the
pc (a jump table right after `JMP (a,X)` lost 191 of JM2's traces).

600 s per game, against the same baseline as above:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| instructions found | 29,512 -> 28,928 (-2.0%) | 34,410 -> 34,903 (+1.4%) | 10,634 -> 10,651 (+0.2%) |
| of them clean | 16,603 -> 16,609 | 12,107 -> 13,801 (+14%) | 8,766 -> 8,773 |
| ran starts passing the code check | 90.1% -> 90.9% | 85.1% -> 86.8% | 88.5% -> 88.5% |
| found by concolic / RAM solve / forced | 3,876 / 2,867 / 1,038 | 5,011 / 1,360 / 1,078 | 606 / 281 / 503 |
| jobs / reached / symbolic / solved / flipped | 656 / 646 / 483 / 282 / 206 | 815 / 798 / 579 / 352 / 277 | 321 / 307 / 129 / 89 / 82 |
| wider than 3 bytes / not from RAM or pad | 140 / 161 | 134 / 205 | 34 / 178 |

The concolic jobs now find the most of the three frontier methods; the
total is level (traced runs cost more, so fewer jobs run). Conditions
wider than three bytes are now a quarter of the symbolic ones (each
frame's pad bytes are inputs of their own): Z3's case.

### Third cut: Z3 and cached lifting (2026-12-17)

Z3 (`Z3_LIB`, `COV_Z3`) for conditions over 4 to 32 input bytes, and each
ROM instruction's lifted form cached by (pc24, M, X), the parent filling
the cache before the workers fork. 600 s per game, against the same
baseline:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| instructions found | 29,512 -> 30,795 (+4.3%) | 34,410 -> 34,887 (+1.4%) | 10,634 -> 10,633 |
| code bytes | 62,821 -> 65,564 (+4.4%) | 73,987 -> 77,107 (+4.2%) | 23,120 -> 23,111 |
| of the instructions clean | 16,603 -> 16,611 | 12,107 -> 13,414 (+10.8%) | 8,766 -> 8,782 |
| ran starts passing the code check | 90.1% -> 91.0% | 85.1% -> 87.2% | 88.5% -> 88.5% |
| found by the concolic jobs | 6,429 | 4,767 | 730 |
| jobs / symbolic / solved / flipped | 771 / 586 / 475 / 312 | 869 / 643 / 521 / 343 | 312 / 118 / 116 / 103 |
| not from RAM or pad | 179 | 198 | 183 |

The first net gain at equal budget, with accuracy up as well. Pitfall is
level: most of its frontier conditions (183 of 312) are not from RAM or
the pad (hardware registers: the next input to model), and its covered
code is 1.1% of a ROM that is mostly data.

### What holds Pitfall back: nothing; its program is one bank (2026-12-17)

Pitfall reaches 10,633 instructions by 228 s of a 600 s run and the last
372 s add none, in every variant of the frontier. Its 65816 program is the
first 32 KB bank: all 10,619 instruction starts are in `$80` (the bank's
fast-ROM mirror; 5 in `$00`), its 7 long jumps and calls go to `$80`, it
has no `JML [a]`, its `JMP (a,X)`/`JSR (a,X)` stay in the bank, its two
`RTL`s return from those calls, and nothing runs from RAM. That bank is
classified to the byte: 23,111 bytes ran, 501 reachable statically and not
run (244 instructions), 9,156 read as data, none unknown. The rest of the
2 MB is data (39% read, 56% never read: later levels' assets the runs did
not load); the 36 KB of unknown bytes the superset scoring flags as likely
code are in banks no code reaches, so false positives.

The three games, the latest 600 s records (with Z3 and cached lifting):

| | SMW (512 KB) | JM2 (1 MB) | Pitfall (2 MB) |
|---|---|---|---|
| code that ran | 65,564 (12.5%) | 77,107 (7.4%) | 23,111 (1.1%) |
| reachable statically, not run | 51,810 (28,570 instructions) | 13,984 (6,870) | 501 (244) |
| unknown bytes flagged as likely code | 26,756 | 11,016 | 35,982 (false: see above) |
| banks with code / fully classified | 11 / 0 | 8 / 1 | 1 / 1 |

Where more code is to be had: SMW above all (statically reachable code
not run is 79% of what ran), then JM2.
