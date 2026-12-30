# How far ares's clock can be trusted (2026-12-07)

**Where this ended (2026-12-08):** the full console run is at the bottom.
Stock ares overstates this project's CPU time by 7 to 11 per cent and counts
no time at all for the RDP's pixels. `ares-console-timing.patch` adds a switch
that makes ares match the console on the CPU side, and since 2026-12-08 it is
the default of `n64/profile/ares_run.sh` (`ARES_STOCK_TIMING=1` for the stock
clock). The sections in between
are the path there, kept as written; the `ARES_DCACHE_HIT_FREE` switch they
mention was replaced by `ARES_CONSOLE_TIMING`.

Every time in these documents was measured in ares. This note records a check
of ares itself against a test ROM written for real hardware.

## The check

`nemu64-test` (github.com/thelemmy/nemu64-test, MIT; the successor of
n64-systemtest) decides pass or fail by itself and prints to the IS-Viewer.
Built at its pinned nightly with `--features timing` and run in the ares build
used here:

| | recompiler (our default) | interpreter |
|---|---|---|
| base tests failed, of 4637 | 445 | 423 |
| timing tests failed, of 1604 | 1593 | 924 |

Most base failures are of no concern to this project: 386 are reserved
coprocessor-1 encodings that should trap, the rest COP0 register details.
Two groups are:

- **Stale instruction cache.** On hardware, code that is overwritten keeps
  running in its old form until the instruction cache line is flushed. The
  ares recompiler runs the new code at once (24 tests fail; 2 in the
  interpreter). Our 65816 and SPC translators write MIPS code at run time. A
  missing flush would work in ares and fail on a console. ares cannot show
  that our flushes are complete; only a console can.
- **Data cache contents** (14 tests, both modes): cache instructions that
  move, mark or drop lines do not behave as on hardware. We use the data
  cache only in the ordinary way, so this matters only if someone starts
  using `cache` instructions on data lines for tricks.

In recompiler mode nearly every timing test fails because the test reads the
cycle counter around a single instruction and the recompiler brings the
counter up to date only at certain points. Those failures say little. The
interpreter's failures, and a loop test of our own, say more.

## The loop test

`n64/profile/looptime` times loops of 100,000 turns and prints VR4300 cycles
per turn, to the IS-Viewer and on screen (so it can run from an EverDrive).
The empty loop is 3 cycles; subtract it.

| loop body | ares | ares with `ARES_DCACHE_HIT_FREE=1` | what nemu64-test expects of hardware |
|---|---|---|---|
| 8 adds | 8 | 8 | 8 |
| divu, mflo | 38 | 38 | 38 |
| multu | 5 | 5 | 5 |
| 8 loads (lw), results unused | 16 | 8 | 8 |
| 8 byte loads (lbu) | 16 | 8 | 8 |
| 8 stores (sw) | 16 | 8 | 8 |
| 4 × (lw, add using it) | 12 | 8 | 12 (4 load-use stalls) |
| 4 × (lw, nop, add using it) | 16 | 12 | 12 |

ares charges one extra cycle for every data-cache hit, load or store, in both
the interpreter (`dcache.cpp`) and the recompiler (`recompiler-ipu.cpp`). The
test suite says a warm load or store takes one cycle, and that the extra cycle
belongs only to a load whose result the next instruction uses. Neither ares
variant models that stall, so stock ares is right for "load then use at once"
and one cycle high for every other load and for every store; the switched
build is right for those and one cycle low for "load then use at once".

`n64/profile/ares-dcache-hit-free.patch` adds the switch (an environment
variable read by ares; without it ares behaves as before). (That patch is no
longer in the repository; `ares-console-timing.patch`, below, replaced it.)

## What it is worth

The Terrific Audio Driver ROM (JIT816, SCENE, the three-load input session,
same ROM, same frames):

| per frame | stock ares | hit cycle removed |
|---|---|---|
| sound | 8.09 ms | 6.19 ms |
| CPU run | 13.27 ms | 11.84 ms |
| PPU | 4.76 ms | 4.17 ms |

So if hardware agrees with the test suite, the true cost lies between the two
columns, and the times recorded so far are high by up to a tenth to a quarter,
depending on how load-heavy the code is. Comparisons between two builds in the
same ares still hold in direction; a change that trades instructions for loads
or stores looks worse in stock ares than it is.

## Not settled

When this was written nothing had been run on a console (see the console run below). The table's last column is the test
suite's claim, not a measurement made here. Running `looptime` from the
EverDrive settles it: 8 loads reading 8 means the suite is right, 16 means
ares is. Until then the default stays stock ares, the more pessimistic clock.
(Settled 2026-12-08 below; the console-calibrated clock is now the default.)

Also not modelled by either: the cost of instruction-cache misses and of
data-cache misses was not compared here beyond the suite's own result (a
data-cache miss: 43 against 41 expected in the recompiler, 41 against about
43 in the interpreter; close either way).

## First console run (owner's EverDrive, 2026-12-08)

The first version of `looptime`, read from a photo of a CRT. Overhead of 3
removed:

| loop body | console | stock ares | hit cycle removed |
|---|---|---|---|
| 8 adds | 8 | 8 | 8 |
| divu, mflo | 38 | 38 | 38 |
| multu | 5 | 5 | 5 |
| 8 loads back to back | 15 | 16 | 8 |
| 8 stores back to back | 15 | 16 | 8 |
| 4 × (lw, add using it) | 12 | 12 | 8 |
| 4 × (lw, nop, add using it) | 12 | 16 | 12 |

The back-to-back lines were read as 18.06 on a screen where 0 and 8 look
alike; 10.06 is the other reading and is impossible for a loop of eleven
instructions.

Neither clock matches. A rule that fits these lines (an inference from four
numbers, not yet tested): a cached load or store takes one cycle; one more if
the instruction before it also accessed the data cache; one more if the next
instruction uses a loaded value. The test suite's "a warm load is one cycle"
holds only for a load standing alone.

Stock ares is right or one cycle in sixteen high for dense memory code and
a third high where accesses are spaced out. The switched build is right for
spaced-out accesses and far too low for dense ones. Stock ares stays the
default clock; it errs on the slow side. (Superseded the same day by
`ARES_CONSOLE_TIMING`, below.)

## The full ROM (looptime, third version)

To keep trips to the console few, `looptime` now asks every timing question
this project is likely to have in one run, about 135 lines:

- CPU: integer operations, multiply and divide, branches (taken, untaken,
  likely), 25 patterns of cached loads and stores (back to back, spaced, load
  then use, pointer chasing, load then store and the reverse), floating point
  (arithmetic, conversions, moves to and from the integer registers, loads and
  stores), uncached loads and stores, a hardware register read.
- Caches: a data-cache hit, a miss with a clean and with a dirty victim, a
  store miss, an instruction-cache hit and miss, the cost of writing back and
  of invalidating lines.
- Overwritten code: whether code stored without a flush runs in its old form
  (a console should print 1 1 1 2; ares prints the same in this simple case).
- Memory and cartridge: memcpy, memset, cartridge DMA, the length of a video
  frame.
- RSP: scalar and vector operations with and without a dependency on the
  instruction before, loads and stores, load then use, taken branches, a
  vector and a scalar instruction alternating, and DMA into its memory.
- RDP (run on Start, after the rest is on screen, so a hang there cannot lose
  the other results): filling, copy mode and one-cycle mode over a 320x224
  picture as 8x8 tiles, 32x32 tiles, lines and whole-screen rectangles, with
  and without a texture load per tile, with and without blending.

Loops are written wholly in assembly (the compiler changed the shape of one
loop in the second version), run with interrupts off, and each number is
followed by the same number in letters and, where small, a bar of marks.
A shows the next page, B the one before, Z writes `looptime.txt` to the flash
cart's SD card (not tested here: ares has no SD card).

`ares_recompiler.txt` and `ares_interpreter.txt` beside the source are what
the ares used here prints, for comparison with a console. Two things in them
are already known to be emulator shortcuts: every RDP time is the same
whatever the area drawn, and in the recompiler invalidating an
instruction-cache line takes no time.

## The full console run (owner's console and EverDrive, 2026-12-08)

`n64/profile/looptime/console.txt` is the file the ROM wrote to the SD card.
Beside it: stock ares (`ares_recompiler.txt`, `ares_interpreter.txt`) and
ares with the switch below (`ares_console_*.txt`).

### CPU: what the console does

Integer operations, shifts, multiply, divide, taken and untaken branches and
jumps: as ares has them. The differences:

- **A cached load or store takes one cycle**, not two.
- **A load stalls the next instruction one cycle if that instruction names
  the loaded register in its rs or rt field**, whether or not it reads it:
  eight `lw` into the same register cost 15, into alternating registers 8.
  A load whose result is used two instructions later costs nothing extra.
- **A store stalls a load or store that follows it at once** by one cycle. A
  load followed by a store that does not name its register does not stall.
- **The same holds for floating-point registers**: an instruction naming, in
  its fs or ft field, the register just written by an FPU load or an FPU
  operation stalls one cycle (so do one-operand operations whose unused ft
  field happens to be that register's number).
- **An untaken likely branch pays for its skipped delay slot** (ares: free).
- A data-cache read miss costs 37 cycles (ares 40), with a dirty line to
  write back 70 (ares 80). An instruction-cache miss costs 46 (ares 48).
- Moves between integer and FPU registers (`mtc1`, `mfc1` and the 64-bit
  forms) are one cycle with no stall, as in ares. The project's use of FPU
  registers as storage rests on that.
- Code stored without a flush ran in its old form, as expected.

Every one of the 25 load and store patterns fits those rules exactly.

Not as ares has them, and left alone because our hot code does not lean on
them: an uncached load is about 35 cycles and an uncached store 15 to 18
(ares: 2 to 9); writing back a data-cache line 23 cycles (ares 40 to 48);
invalidating an instruction-cache line 10 (ares recompiler 0, interpreter
6); and the ares recompiler charges 5 cycles for `add.s` and 3 for a compare
where the console and the ares interpreter take 3 and 1.

### RSP: ares is right

All thirteen RSP loops read the same on the console as in ares, to the
hundredth of a cycle: one instruction a cycle, a taken branch one extra, a
vector result used by the next instruction three extra, a scalar load used at
once two extra, a vector and a scalar instruction alternating no faster than
one a cycle in this test. The timing notes in `n64/rspcmp/rsp_cmp.S` stand.
RSP DMA is slightly slower on the console (4 KB: 13.0 against 10.9 us).

### RDP: ares counts nothing for pixels

Microseconds for a 320x224 picture, command building included:

| | console | ares | the RDP's own time |
|---|---|---|---|
| fill mode, one rectangle | 776 | 72 | 0.70 ms |
| fill mode, 1120 8x8 | 3397 | 2388 | 1.0 ms |
| copy mode, 1120 8x8 tiles | 4847 | 2461 | 2.4 ms |
| copy mode, 70 32x32 tiles | 1281 | 346 | 0.9 ms |
| one-cycle textured, 1120 8x8 | 5033 | 2536 | 2.5 ms |
| one-cycle textured, 70 32x32 | 2012 | 365 | 1.6 ms |
| one-cycle textured, 224 lines | 1856 | 731 | 1.1 ms |
| one-cycle flat, one rectangle | 1331 | 78 | 1.25 ms |
| one-cycle flat, blended | 2601 | 82 | 2.5 ms |
| one-cycle textured and blended, 8x8 | 9374 | 2520 | 6.9 ms |

In ares a full-screen rectangle costs the same as none. On the console one
layer of 8x8 tiles is about 2.5 ms of RDP time, small tiles cost more than
large ones over the same area, and blending (which reads the framebuffer)
doubles or nearly triples the cost. The RDP works while the CPU does other
things, so this is not CPU time; but a frame of several layers with colour
math is some 10 ms or more of RDP work that no ares measurement has ever
shown, and a frame that waits for the RDP waits that long. This is the
largest unknown left for 60 frames a second, and only a console can measure
it.

### The switch: ARES_CONSOLE_TIMING=1

Owner decision 2026-12-08: this is the default in `n64/profile/ares_run.sh`.
`ARES_STOCK_TIMING=1` gives ares's own clock; each run records which clock it
used in `timing.txt`, and the script warns when the ares binary lacks the
patch. Figures recorded before this date are on the stock clock unless they
say otherwise.

`n64/profile/ares-console-timing.patch` (apply to the ares checkout, rebuild;
without the variable set ares behaves as before) puts the CPU rules above
into the interpreter and the recompiler: no flat cycle on a cache hit, the
load, store and FPU-register stalls, the likely-branch slot, and the two
data-cache miss costs. In the recompiler the stall is decided between
neighbouring instructions of a block, so the first instruction of a block is
never stalled; the interpreter applies it everywhere.

With it, 85 of the ROM's 104 lines outside the RDP read as on the console in
both modes (stock ares: about 40); the other 19 are the items listed as left
alone, memcpy and memset (within 8 and 18 per cent), and DMA.

### What it does to our numbers

The Terrific Audio Driver ROM, same ROM, the same frames (400 to 950), per
frame:

| | sound | CPU run | PPU |
|---|---|---|---|
| stock ares, recompiler | 7.83 ms | 14.67 ms | 4.75 ms |
| console timing, recompiler | 6.96 ms | 13.45 ms | 4.39 ms |
| stock ares, interpreter | 7.93 ms | 15.52 ms | 4.99 ms |
| console timing, interpreter | 7.18 ms | 14.38 ms | 4.60 ms |

Stock ares overstates CPU time by 7 to 11 per cent. Earlier figures in these
documents were all taken with stock ares and are high by about that much;
comparisons between two builds keep their direction, except that a change
trading instructions for spaced-out loads or stores looked worse than it is.

### What this changes in how we write code

- Two loads in a row into different registers are free of stalls; a load
  into the register the next instruction names is not. Generated code
  (the 65816 and SPC translators) can order loads and uses accordingly.
- Back-to-back stores cost two cycles each after the first. Interleaving a
  store with a register operation costs nothing.
- Likely branches are no cheaper than ordinary ones when not taken.
- Avoid uncached accesses in loops: 35 cycles a load.

Not done: none of the three games has been timed with the switch (no ROMs
here), and the RDP's time is not modelled in ares at all. (The switch became
the default of `ares_run.sh` later on 2026-12-08, commit bfd4aa5; see above.)

## Misses ares does not count (2026-12-30)

ares's recompiler looks at the instruction-cache tag at the first instruction
of a block and at each line's start. A block can also be entered in the middle
of a line: where a call returns to, and where a branch goes. There it does not
look. If the called function has thrown the line out, a console fetches it
again; ares goes on for nothing. ares's interpreter looks at every fetch.

`ares-console-timing.patch` has made the recompiler look there too since
2026-12-30, whenever the console's clock is on (owner decision: the default for
measuring); `ARES_ICACHE_ENTRY=0` gives the figures from before, and an ares
built with the older patch gets a warning from `ares_run.sh`. Checked against ares's interpreter over the same frames: with it the two
agree to 0.1 to 0.7 ms a frame, without it the recompiler is 1 to 13 ms below. The
console itself has not been asked.

What it adds (the default interpreter build as of e364ac6, ms):

| | run stage, as before | with the check | whole frame, as before | with it |
|---|---|---|---|---|
| Super Mario World, play | 12.61 | 13.35 | 21.72 | 22.03 |
| Joe & Mac 2, play | 9.00 | 9.54 | 20.52 | 20.72 |
| Pitfall, play | 11.74 | 12.48 | 17.76 | 18.31 |
| Pitfall, loading (2 windows) | 56.67 | 67.56 | 63.36 | 74.77 |

Two things follow. Figures recorded before this are too low by about that
much, and by an amount that depends on the layout. And the traces that the layout
search (`icopt`) worked from lacked exactly these entries, so it could not see
two functions that throw each other out when one calls the other. In one layout
`host_main`, `ppu_rasterApplyLine`, `dma_doHdma` and `ppu_rasterTakeHdmaen` did
so 224 times a frame: 0.69 ms that no run showed. The positions are now found
from traces with every entry in them.
