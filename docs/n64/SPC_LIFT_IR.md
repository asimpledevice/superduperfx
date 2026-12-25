# The sound driver through an IR (design)

Status 2026-12-13: steps 0 and 2 are done and the first three passes
are built as a trial (`SPCIR=`, off by default); see "What is built" at
the end. The design below is as it was written before that. It follows [SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md): the sound driver
is already converted to C ahead of time, one SPC700 instruction at a
time, with no passes of our own between the SPC700 code and the C.

## What there is to gain, as far as it is known

From the explorer's 7200-frame runs and the generated C:

| | SPC700 instructions a frame | of them the wait loop's | compiled (host macros, `-O2 -march=vr4300`) |
|---|---|---|---|
| Super Mario World | 4,343 | about a third | 32 bytes an instruction, 59 KB |
| Joe & Mac 2 | 4,081 | | 27 bytes, 46 KB |
| Pitfall | 4,388 | none (it polls) | 36 bytes, 94 KB |

That is roughly 3,000 to 4,400 instructions a frame at 7 to 9 MIPS
instructions each: some 25,000 to 40,000 MIPS instructions, 0.3 to
0.5 ms a frame if nothing missed the cache. The code is three to six
times the 16 KB instruction cache, so it does miss. Sound as a whole is
5.7 to 6.8 ms a frame with the C driver (ares). **How much of that is the
driver's own code has not been measured on N64**: step 0 below. The S-DSP
front end is known to be 1.2 to 3 ms of it. An IR can only take from the
driver's share, so the likely gain is tenths of a millisecond a frame,
not milliseconds.

What the generated C spends that passes could remove (Joe & Mac 2's
driver: 1,685 instructions):

1. **Flags set and never read.** 840 instructions set N and Z
   (`fZ = fN = ...`), most of them loads whose flags the next
   instruction overwrites.
2. **Registers and flags in memory.** A, X, Y, SP and the flags are
   fields of a global; a store or I/O call between two uses makes the
   compiler reload them.
3. **Cycle counts.** 933 `HLE_CYC`, each an add to a global. Time must be
   right only at an I/O access, a call that can reach one, and a pass's
   end.
4. **Store checks.** 94 stores test whether the address is on a line
   that holds driver code, then test `g_spc_hle_dirty`; 227 already skip
   it (a fixed address). A direct-page indexed store cannot reach code
   when no code lies in pages 0 and 1.
5. **Calls.** 74 calls push the return address into sound RAM and
   compare it on return, so that the SPC700 can take over anywhere.
6. **Jump tables** are a `switch` on the word read from the table.
7. **Layout.** Routines in address order; code that never ran sits
   between code that runs every pass.

## The IR: Tier 1's

Tier 1's value form (`runner/src/snes/lift816.h`: `LiftOp`, `LiftSnap`,
`LiftRegion`) is not tied to the 65816 except for its register list. Its
operations are what the SPC700 needs: constants, add, subtract, and, or,
xor, shifts, compares, select, 8-bit load and store, cycles, guard, exit,
jump. The passes (`tools/n64/t1/t1opt.c`, `t1prog.c`) mention the 65816
in six places each; the C emitter (`t1c.c`) in 49.

So: no new IR. An SPC700 lifter writes the same operations with its own
register list, the existing passes run on them, and an emitter for the
SPC side writes the C.

- **Registers**: A, X, Y, SP, and N, V, P, H, Z, C one value each. (The
  C today does not keep H; the IR does, so DAA, DAS and a hand-over are
  right.)
- **Memory classes** for loads and stores, in place of WRAM/ROM/other:
  *plain* (sound RAM that is neither of the next two), *I/O* ($F0-$FF,
  and any address that may be one), *code* (a line the driver's code is
  on). An access the lifter cannot class is I/O-or-code and keeps
  today's checks.
- **Regions**: a routine, as `spc2c.py` finds them (from the main loop
  and the calls), cut at loop heads. A snapshot at each exit, as in
  Tier 1.
- **Exits**: a hand-over point (`HLE_LOST` today) is an exit with a
  snapshot: registers and flags are written back there and nowhere
  else.

## Passes, in the order of expected yield

Each has a switch and a planted error, as Tier 1's.

1. **Layout by run counts** (the explorer's hit counts): the main loop
   and what it calls every pass first and together, code never seen to
   run in a section of its own. Uses `t1prog`'s layout.
2. **Flag liveness**, within a routine and across calls (`t1prog`'s). A
   flag is live at every exit that can hand over.
3. **Value numbering, folding, load reuse and store forwarding**
   (`t1opt`), with the memory classes above. A store of class *plain*
   needs no code check; a load after a plain store to the same address
   is the stored value.
4. **Cycles summed to where time is observed**: an I/O access, a call
   into a routine that has one, an exit, a loop's back edge.
5. **Native calls**: a call to a routine that cannot hand over and does
   not touch the stack page pushes nothing (`t1prog`'s native calls).
   The stack pointer still moves if anything reads it.
6. **Registers in C locals** across a routine. Last, and only if it
   measures faster: the same idea in Tier 1 (`OPT_LOCALS`) grew the code
   10 to 15 % and gained nothing.
7. **Jump tables as tables**: with the table's bytes added to the code
   hash, a `switch` on the index.

Not in scope: changing what the driver does (its timing model, the
hand-over and take-back rules, the S-DSP interface). The output must be
the same S-DSP writes and port replies at the same SPC cycles.

## Checks

The oracle exists: `tools/n64/spc_hle/check.sh` compares every S-DSP
write and port reply, with its SPC cycle, against the SPC700 over an
explorer run (7200 frames, three games, all the same today). Every pass
is checked with it, on and off, and with its planted error, which must
differ. Then ares: state hashes on the exact build against the build
with the passes off, and times in windows on the three games
([MEASURING.md](MEASURING.md)).

A pass that does not measure faster is removed (owner direction
2026-12-04).

## Steps

0. Measure the driver's share on N64: time inside the passes
   (`spc_hle_pass` to its return) apart from the front end and the rest
   of the catch-up, three games. If it is under about half a
   millisecond a frame, say so before building anything.
1. Layout alone, on today's `spc2c.py` output (it needs no IR: an order
   for the routines and a cold section). Measure.
2. The SPC700 lifter to Tier 1's operations and an emitter that
   reproduces today's C with all passes off: the harness must say
   "same" before any pass is turned on.
3. Passes 2 to 5, one at a time, each measured.
4. Passes 6 and 7 if the numbers so far justify them.

## Open

- Whether the hit counts of a 120 s run are enough for layout, or the
  900 s record should be used.
- Pitfall's code in page 0 and its self-rewritten instructions stay with
  the SPC700 either way.
- The game-memory differences on the exact build
  ([SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md)) are unsolved and should be
  understood first: a faster driver that is not right is no use.

## What is built (2026-12-13)

### Step 0: the driver's share

`APUTIME=1` builds log the time a frame inside the driver's passes
(`[spchle] time a frame`). HLE draft, ares, `spc2c.py`'s C, after the
title screens:

| | in the driver's passes | of it S-DSP sample edges |
|---|---|---|
| Super Mario World | 5.3 to 5.7 ms | 0.8 to 0.9 ms |
| Joe & Mac 2 | 6.1 to 6.5 ms | 0.8 to 1.0 ms |
| Pitfall | 5.7 to 6.6 ms | 0.9 to 1.1 ms |

That time includes what the driver's code calls: the S-DSP front end when
a store finds it due, the I/O registers, the catch-up of SPC time. A PC
sampling profile of Joe & Mac 2 (`PROFILE=1`, 300 frames, 18,147
samples) puts 7.2 % of all samples in the generated routines
themselves: about 2.2 ms a frame, some 50 CPU cycles an SPC700
instruction. So the estimate above (0.3 to 0.5 ms) was too low by a
factor of about five, and the driver's own code is worth working on.
(Super Mario World's profile build does not start: with the profiler's
buffer the ROM no longer fits. Pitfall's was not read.)

### Step 2 and passes 1 to 3

- `tools/n64/spc_hle/liftspc.c`: the SPC700 lifter. It takes the
  instructions `spc2c.py` takes and writes Tier 1's operations. P is part
  of an instruction's key, not a value. H is not kept (as in `spc2c.py`).
- `tools/n64/spc_hle/spcir.c`: routines and regions (a region is a
  straight run of instructions from a place something jumps to; a branch
  is an exit with a snapshot), the passes, and the C. The C uses the same
  runtime as `spc2c.py`'s (`spc_hle.h`). Inside a region the registers
  and flags are C locals; they are written back at its exits. Cycles are
  added up to where time is looked at: an I/O register (or an access
  that may be one), a call, an exit.
- `tools/n64/t1/t1opt.c` takes a flat address map and the registers'
  ranges from its caller; the 65816's stay the default.
- `spc2c.py --ir=OPT[,spc_cov.bin]`, `check.sh` with `IR=`, and the N64
  build with `SPCIR=OPT` (and `SPCHLE_COV=` for the layout). Off by
  default: `spc2c.py`'s own generator is the reference.

The passes (`OPT` is their sum):

| bit | pass | what it does to Joe & Mac 2's driver (1,668 instructions) |
|---|---|---|
| 1 | memory classes (`t1opt`) | an access that cannot be an I/O register skips that test |
| 2 | value numbering, folding, load reuse, store forwarding (`t1opt`) | 11,626 operations written become 7,613; 55 stores forwarded |
| 4 | register and flag liveness, routines included | 2,195 register writes become 1,273 |
| 8 | layout by the explorer's run counts | routines and regions hottest first; 28 of 289 regions never ran and are marked cold |

What the design called passes 4 and 3's store checks: cycles are summed
in every setting (it is how the emitter works), and a store's code check
is dropped only for a fixed address, as before.

### Checks

`check.sh` (every S-DSP write and port reply with its SPC cycle, against
the SPC700, 7200-frame explorer runs):

| | `IR=0` | `IR=3` | `IR=7` |
|---|---|---|---|
| Super Mario World (247,076 events) | same | same | same |
| Joe & Mac 2 (471,050) | same | same | same |
| Pitfall (455,919) | same | same | same |

Planted errors (`SPCIR_PLANT=`, with `IR=7`): 1 ADC without its carry,
2 a taken branch's cycles not counted, 3 a push that does not move SP,
11 Z taken as not read by the next region, 12 an I/O register classed
plain memory, 13 cycles not brought up to date before an I/O access.

| planted error | Super Mario World | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| 1, 2, 3, 13 | differs | differs | differs |
| 11 | differs | same: no check there | same: no check there |
| 12 | differed in a first run; the repeat did not end in 15 minutes | differs | differs |

With all four passes (`IR=15,spc_cov.bin`) and the lifter's symbolic SP
(pushes and pulls counted from one value, so that a pull after a push
names the push's address and is forwarded): the same on all three
games.

### On N64 (ares, HLE draft): passes 1 to 3 gain nothing

Time inside the driver's passes, ms a frame, in the same 300-frame
windows (`[spchle] time a frame`):

| | `spc2c.py` | `SPCIR=7` |
|---|---|---|
| Super Mario World | 4.39 | 4.08 |
| Joe & Mac 2 | 3.34, 4.93, 4.15, 6.24 | 3.52, 5.20, 4.48, 6.31 |
| Pitfall | 1.70, 6.07, 6.22 | 1.64, 5.88, 6.06 |

Level: 3 to 7 % less on two games, 1 to 8 % more on the third. (The
`SPCIR=7` run covered fewer frames; whole-frame times were not read.)
The MIPS code is no smaller either (`-O2 -march=vr4300`, bytes:
59,005 / 45,589 / 93,929 from `spc2c.py`, 61,325 / 48,209 / 100,417 with
`SPCIR=7`): a region reads the registers it uses when it starts and
writes the changed ones at every exit, which costs about what the
passes save.

So what is slow is not the number of operations in a region. Of the 4
to 6 ms inside the passes about 2.2 ms is the generated routines (Joe &
Mac 2's profile), at some 50 CPU cycles an SPC700 instruction, and the
rest is what they call. Two things follow, neither built:

- Where the other 2 to 4 ms go (the front end run from a store, the
  catch-up at each I/O access) needs a profile with callers.
- For the generated code itself: the registers, the cycle count and the
  sound RAM pointer in fixed MIPS registers for a whole pass (the target
  is N64 only), so that nothing is read or written back at region ends,
  and the layout pass for the cache.

### On N64: with the layout pass and the symbolic SP, a small gain

`SPCIR=15 SPCHLE_COV=spc_cov.bin`, the same measure, the same windows
(the first seven after the title's, ms a frame):

| | `spc2c.py` | `SPCIR=15` | |
|---|---|---|---|
| Super Mario World | 4.39, 5.73, 5.50, 5.64, 5.39, 5.26 | 4.14, 5.44, 5.25, 5.41, 5.16, 5.02 | 4 to 6 % less, about 0.25 ms |
| Joe & Mac 2 | 4.93, 4.15, 6.24, 6.52, 6.50, 6.30 | 4.50, 3.90, 5.69, 5.98, 6.00, 5.77 | 6 to 9 % less, about 0.5 ms |
| Pitfall | 6.07, 6.22, 6.18, 6.26, 5.74, 6.60 | 5.89, 6.07, 6.05, 6.16, 5.66, 6.52 | 1 to 3 % less, about 0.1 ms |

Which of the two (layout, symbolic SP) gives it was not separated, and
whole-frame times were not read.

By the owner's rule a pass that does not measure faster is removed.
These stay only as a trial behind `SPCIR=` until the owner says.

`tests/run_c_tests.sh` passes with the `t1opt` change (Tier 1's own
tests are in it).

## The default (owner decision 2026-12-14)

With `HLEDRAFT=1` and the explorer's record (`SPCCOV=`, default `T1COV`)
the driver through the IR with all four passes is the default;
`SPCDRV=0` is the SPC700. The exact build is not changed.

Host, drivers made from the 900 s records (`check.sh`, `IR=15`): the
same as the SPC700 on the three games, with the C running (54,660 passes
on Super Mario World, 2,918 on Joe & Mac 2, 57,091 on Pitfall). Before
`auto.py`'s jump-table rule was changed the C never ran on Super Mario
World and Pitfall with those records (a stray jump made data count as
code), which the comparison alone does not show: read the passes line.

N64, ares, `HLEDRAFT=1 TIER1=1 T1COV=<900 s record>`, the default against
`SPCDRV=0`, 60-frame windows after frame 420 (`window_cmp.py`):

| | run | whole frame | |
|---|---|---|---|
| Joe & Mac 2 (`ROMPAGING=1`) | -8.4 % | -0.3 % | 109 windows |
| Pitfall (`ROMPAGING=1`) | -0.1 % | +2.8 % | 87 windows |
| Super Mario World, `ROMPAGING=1` on both | -9.3 % | -5.4 % | 92 windows |
| Super Mario World, `T1KEEP=980` against 990 | -8.4 % | -4.9 % | 87 windows |

- **Super Mario World does not start with the default as it is**
  (`TIER1=1`, `T1KEEP=990`, the ROM loaded whole): the ROM's allocation
  fails. The driver's C is about 65 KB and that build was at the 8 MB
  limit. It runs with `ROMPAGING=1` or with `T1KEEP=980`; neither is
  made its default here (both are settings the owner has not decided).
- Pitfall's whole frame is 2.8 % slower. Not looked into. By the rule
  of 2026-12-04 that is to be fixed or the default taken back for it.
- Not done for the default: exact-build state hashes, listening, the
  console.

## On main, keeping the SPC700's clock (2026-12-18)

Owner direction 2026-12-18: port the lifted driver to `main` with cycle
counting. Ported as `SPCDRV=1` (the description made from the explorer's
record, `spcir` with all four passes); `SPCDRV=0`, the SPC700 under the
translator, stayed `main`'s default until 2026-12-25 ("The default on main"
below).

The generated C already kept the SPC700's cycle count (SPC time brought
up to each I/O access, call and exit; a pass stops at an I/O access where
a catch-up ends). The host check (`check.sh`, 7200-frame explorer runs)
gave every S-DSP write and port reply at the same SPC cycle on the three
games from the start. On the N64 the state hashes (game RAM, sound RAM,
S-DSP output, every 30 frames, against the same build with `SPCDRV=0`)
found four differences, each fixed:

1. **A catch-up's end.** The SPC700 runs an instruction in a catch-up only
   if it starts before the end; the C made an I/O access that fell on the
   end at once, so the 65816 could see a port reply a catch-up early (SMW's
   game RAM at frames 150 and 240). Now it waits for the next catch-up
   (planted error 21: the old rule).
2. **Plain stores past the end.** Stores did not look at the end at all
   (sound RAM differed at frame ends). Now a plain store keeps the clock up
   to date and stops the pass at the end too (`HLE_ST`,
   `g_spc_hle_stop`; planted error 14).
3. **Dummy reads.** `MOV mem,reg`, `MOV dp,#imm` and `MOVW dp,YA` read
   their destination before writing it, on the SPC700 and in the
   translator; the C did not. For an I/O register that read matters (a
   timer's counter is cleared by it; an ENDX read moves the front end).
   Now made (`kSpcDummy`, `IOR` before `IOW`, `WRD`; planted error 15).
4. **Sample edges.** A plain store was made at the SPC time of the pass's
   last sync, so the S-DSP front end, which reads sound RAM at sample
   edges, could see it before edges the SPC700 makes first (Pitfall: ENDX
   and its copy at `$0053`). Now a store past an edge not yet made brings
   SPC time up first (planted error 22). Checked that the interpreter
   (`SPCDBT=0`) and the translator agree there.

**State:** equal at every frame compared on the three games: SMW 248
frames (to 7410), Joe & Mac 2 238 (to 7110), Pitfall 192 (to 5730).

**Speed** (ares, console timing, `main`'s defaults otherwise, frames from
480), run stage, against `SPCDRV=0`:

| | fixes 1 only | 1 to 3 | 1 to 4 (exact) |
|---|---|---|---|
| SMW | -7.9% | -5.0% | +4.7% |
| Joe & Mac 2 | -2.3% (no fix) | -0.4% | +14.8% |
| Pitfall | -0.3% (no fix) | +3.4% | +8.3% |

So, exact, the lifted driver is slower than the translator on the three
games, and stays off. Fix 4 is what costs: a store syncs at up to every
sample edge it passes. A rule that waits only for the front end's next
due event (`APU_FE_DUE`) was tried and was slower still (SMW +10.0%, JM2
+21.2%, Pitfall +8.1%): with a block a voice the front end has an event
every sample or two. Not tried yet: syncing only for a store to a line
the front end may read (its watch, `APU_FE_WATCHED`, kept as it is when
it runs late), and what the rest of the cost is (no profile yet).

## Cheap turn-taking for the lifted driver (design, 2026-12-21)

Owner direction 2026-12-21. A profile of Joe & Mac 2 (frames 1500-1800,
run-stage samples) with the lifted driver against the translator: the
driver's own code 2,183 samples against 3,500 (38% less), but the C's
time-keeping 2,063 (`spc_hle_sync`, `spc_hle_advance`, `spc_hle_set_stop`,
the coroutine), sound RAM through out-of-line calls about 700 more
(`apu_spcWriteRam`, `spc_hle_rd`), and the front end about 375 more; sound
in all 10,138 against 8,646. The translator keeps time inline (a register
compare against its limit; a flag at each sample edge; a short call only
when something is due); the C does it by calls. The design makes the C's
turn-taking as cheap, in three parts measured one at a time.

**Part 1: time in a register.** The generated code keeps `left`, the SPC
cycles before the next point the pass must stop at: the catch-up's end,
the next queued port write, and (while a store there could be seen: fix 4)
the next sample edge. `HLE_CYC(n)` is `left -= n` on a local;
`HLE_ST()` is `if (left < 0) left = spc_hle_due(left)`; an I/O access
passes its exact cycle to the runtime, which returns the new `left`. One
short `spc_hle_due` replaces the chain stop check, sync, advance, set stop.
Invariant: `left >= 0` means no event lies between the last sync and the
instruction. The rules of fixes 1 to 4 are unchanged. Planted errors:
`left` off by one; a taken branch's cycles not taken off.

**Part 2: one slow-page map.** One byte a page, the OR of every reason a
store or read there needs the runtime (the driver's code lines, the RSP's
page bits `dspWatchLog`, the translator's code marks, the ledger while a
voice is untracked); a store is `if (slow[a >> 8]) slow_write(a, v); else
RAM[a] = v;`, a read likewise. Each reason's update gets a planted error.

**Part 3: registers kept for a pass** (kept only if it measures faster).
`left`, the sound RAM base and A, X, Y in callee-saved MIPS registers as
GCC global register variables, in the generated driver's file only; written
to `g_spc_hle_regs` only where the runtime needs them (a hand-over, a pass's
end, an I/O call that reads them). As main keeps the 65816's registers in
reserved FPU registers (`cpu_regs.h`, `fpu_slots.h`).

**Part 4, later: the ledger.** With the front end reading old values from
it, a store never needs it current, and the sample edge leaves `left`'s
list: a pass stops only at the catch-up's end and port writes.

Checks for each part: `check.sh` on the three games with its planted
errors; state hashes in ares on the three games; times; a profile of
Joe & Mac 2. Estimate (one profile, one game): parts 1 and 2 take the
lifted driver's sound on Joe & Mac 2 from about 10,100 to 7,400-7,800
samples, against the translator's 8,646.

### Part 1, first cut: results (2026-12-21)

Built (`2f51a24`) with `left` as a global, not a local: one countdown
`g_spc_hle_left` against a mark `g_spc_hle_mark` in place of the two
globals, and a lean `spc_hle_stop_check` that, when only sample edges lie
before the store (no queued port write lands, the catch-up does not end
there), runs the edges, sets the next mark and returns without the full
sync. Planted errors 25 (`left < 0` for `<= 0`) and 26 (lean path despite
a landing port write).

- `check.sh`: same on all three games; 25 and 26 not caught there
  (no front end on the host).
- State in ares, against the interpret-only reference: exact on all
  three (SMW 248 frames, JM2 262, Pitfall 192). Plant 25 on Pitfall:
  also exact, so not caught: a store exactly at the mark is either
  harmless or not seen by frame-end hashes. Plant 26 not run in ares.
- Run stage (ms, median, frames 480 on), translator / fix 4 / part 1:
  SMW 27.45 / 28.75 / 28.61; JM2 17.76 / 20.38 / 19.57;
  Pitfall 21.20 / 22.97 / 22.19. Part 1 against fix 4: SMW -0.5%,
  JM2 -4.0%, Pitfall -3.4%; still +4.2%, +10.2%, +4.7% on the
  translator.
- JM2 profile (frames 1500-1800): sound 10,080 samples (was 10,138);
  time-keeping 2,175 (was 2,063, within noise): `spc_hle_advance` 4.2%,
  `spc_hle_sync` 2.4%, `spc_hle_stop_check` 2.3%, `spc_hle_set_stop`
  1.8%. The gain did not come from time-keeping's share.

Reading: as a global the counter still costs a load and a store at each
`HLE_CYC`, and the call-outs are as many as before; the lean path only
makes some of them shorter. What the design counted on, the countdown in
a local or register and one `spc_hle_due` returning the new `left`, is
not built yet.

### Part 1 as designed: results (2026-12-21)

`1a2f8c1`: the countdown a local of each generated routine (`hle_left`),
put into `g_spc_hle_left` only around calls that can look at the clock
(I/O, calls, returns, hand-overs); a store past the mark calls
`spc_hle_due(left)`, which runs the edges and gives back the next
countdown (set_stop's rule inline) or does the full sync. spc2c.py's own
output keeps the global (`SPC_HLE_GLOBAL_CLOCK`). Planted error 27 (the
countdown not taken back after a call): caught by `check.sh` on JM2.

- `check.sh`: same on all three games.
- State in ares: exact on all three (SMW 248 frames, JM2 256,
  Pitfall 192). Plant 26 on Pitfall: also exact, so not caught (like 25).
- Run stage (ms), translator / fix 4 / first cut / part 1:
  SMW 27.45 / 28.75 / 28.61 / 28.57; JM2 17.76 / 20.38 / 19.57 / 19.55;
  Pitfall 21.20 / 22.97 / 22.19 / 21.66. Against fix 4: -0.6%, -4.1%,
  -5.7%; against the translator still +4.1%, +10.1%, +2.2%.
- JM2 profile: sound about 10,280 samples (10,080 with the first cut):
  time-keeping 1,671 (2,175) but the runtime group 962 (519), which now
  holds `spc_hle_due` (2.8%) and two helpers GCC no longer inlines
  (`spc_hle_rdm` 0.7%, `spc_hle_wm` 0.5%). `spc_hle_advance` 4.5%.

Reading: the countdown's own cost was small; what remains is the number
of call-outs. With fix 4 a store stops at every sample edge it passes (one
each 32 SPC cycles), and each stop runs the edge through
`spc_hle_advance`. Part 1's estimate assumed the call-outs would be cheap
enough not to matter; they are not. The edge stops go only with part 4
(the ledger: the front end reads old values, so a store need not wait for
an edge).

## Turn-taking as the translator does it (design, 2026-12-21)

Owner direction 2026-12-21, after part 1. The translator (`n64/src/spc_dbt.c`)
and the lifted C run the same driver over the same 533 sample edges a frame
(JM2); they differ in what each access costs.

| | Translator | Lifted C (part 1) |
|---|---|---|
| A, X, Y, the RAM base, the clock | MIPS registers for the block | A, X, Y and the RAM base globals, reloaded after calls; the countdown a local |
| Port writes and the catch-up's end | once per block: its longest path must fit before them | at each store and I/O access, through the countdown's mark |
| A store | the page's bit (`dspWatchLog`) and the byte, inline | `apu_spcWriteRam`: the front end's question, the translator's code lines, the stream's page bit, the untracked test, the byte (out of line in the driver's file) |
| The front end's question | once a block and after each edge, from the flag `spc_dbt_edge` gives back | at every store (`APU_FE_BEFORE_ARAM_WRITE_AT`) |
| An I/O access | the clock set to the instruction's cycle (the block fits), the access | `spc_hle_sync`: the edges, the port queue, the next mark |
| A sample edge | an inline test before a store or I/O; a small C call | `spc_hle_due`, `spc_hle_advance`, the next mark |

### Regions

The unit is the lifter's region (`liftspc_region`): one entry key (pc, P),
straight-line instructions, conditional branches as side exits, ending at a
jump, call, return, an instruction left to the SPC700 or the instruction
limit; each exit's cycles are known when the C is written, so the region's
longest path is. In the generated C a region is a label `L_xxxx`. Static
sizes (not weighted by how often they run):

| | Regions | Longest path: median | 90% | largest | Stores a region | I/O a region |
|---|---|---|---|---|---|---|
| SMW | 408 | 13 cycles | 34 | 137 | 1.1 | 0.1 |
| JM2 | 289 | 14 | 43 | 147 | 1.2 | 0.1 |
| Pitfall | 434 | 13 | 44 | 233 | 1.4 | 0.4 |

The translator's blocks are the same shape (to a branch, at most 32
instructions).

### The design

- **Fit at region entry.** A region runs freely if its longest path ends
  before the next queued port write and the catch-up's end. Sample edges
  are not part of the test (a 13-cycle region crosses one about 40% of the
  time).
- **Inside a region that fits.** An I/O access sets SPC time to its cycle
  (the edges up to it) and is made, with no sync; a store tests only for
  a sample edge, and past one calls a small edge routine that runs the
  edges and gives back the front end's flag; a store's path is the page
  bit and the byte (the code-line bit where the generator cannot rule it
  out), the front end caught up only when the flag says.
- **A region that does not fit** (rare): the countdown's mark set to the
  event, and the checks already in the code stop there (part 1's path);
  one copy of each region. (Two copies, free and checked, is the other
  way: about twice the driver's C.)
- **Later:** a chain of regions without a loop, or a routine, checked
  once for its summed longest path.

Checks: `check.sh` with planted errors (a region's longest path short by
one cycle; an I/O access past a port write in a region taken as fitting;
the front end's flag not given back); state in ares on the three games;
times; a profile of JM2.

### What the profile says it can gain (read before building)

The JM2 profiles (frames 1500-1800, run-stage samples) set against each
other function by function, translator / lifted C after part 1:

| | Translator | Lifted C |
|---|---|---|
| Driver code with its time-keeping and runtime (translated blocks hold their edge and front-end stubs) | 4,670 | 4,872 |
| Front end (`dsp_fe_run` 1,727 / 2,447; `voice_next` 303 / 468; `apu_feStore` 1 / 103) | 3,263 | 3,986 |
| Sound RAM stores and reads out of line (`apu_spcWriteRam` 26 / 338, `apu_spcReadRam` 0 / 136) | 160 | 629 |
| I/O (`apu_cpuRead` 87 / 246) | 553 | 744 |
| Sound in all | 8,763 | 10,277 |

The comparison made before this one (time-keeping 1,170 against 2,633) set
the translator's runtime alone against the C's, while the translator's
inline time-keeping sits in its blocks: driver code and time-keeping
together differ by about 200 samples. The 1,500 the lifted C loses are
mostly elsewhere: the front end does about 720 more work for the same
samples (explained since: an instruction-cache collision, "Why the front
end cost more" below), and the store and read paths, which the translator has
inline, are calls in the driver's file (about 470). The regions address
the time-keeping and part of the I/O; the front end's question once an
edge may address some of the front end's extra. So before regions:
1. the sound RAM paths inline in the generated C (or a store path of its
   own), measured alone;
2. why the front end costs more with the lifted C: its calls and the
   samples each processes, counted in both builds.

### Store and read paths inline: measured, removed (2026-12-21)

`bf2f5af` forced `apu_spcWriteRam`, `apu_spcReadRam` and the driver's
wrappers inline in the generated C only (`APU_RAM_INLINE`). `check.sh`
same; state in ares exact on the three games. Run stage (ms), translator /
fix 4 / part 1 / inline: SMW 27.45 / 28.75 / 28.57 / 29.19; JM2 (frames
480-5580: the run was shorter) 18.38 / 21.64 / 20.46 / 20.39; Pitfall
21.20 / 22.97 / 21.66 / 21.63. Against part 1: SMW +2.2%, JM2 -0.3%,
Pitfall -0.1%. The JM2 profile: the calls' 479 samples went, and the
driver's routines grew by 410 (the same checks, now in them); sound in all
9,868 against 10,277, which the times do not show. The calls cost little;
the checks inside are the cost. Reverted.

### Why the front end cost more: an instruction-cache collision (2026-12-22)

The front end does the same work in both builds: its blocks and events are
equal on the three games over the whole run (JM2: 1,421,391 and 1,119,661),
and it is entered slightly less often with the lifted C. `dsp_fe_run` was
slower because `spc_hle_due`, `spc_hle_sync` and `spc_hle_advance` share its
instruction-cache lines. JM2, frames 1500-1560, ares with both cache
profilers, misses a frame, translator / lifted C:

| | Translator | Lifted C |
|---|---|---|
| `dsp_fe_run`, instructions | 246 | 1,215 |
| `dsp_fe_run`, data | 925 | 896 |
| Run stage, instructions | 13,620 | 15,193 |

`spc_hle_due` and `spc_hle_sync` evict `dsp_fe_run` 1,018 times a frame and
it evicts them 1,046 times. `icache_order.ld` places the translator's
helpers; it was trained before the lifted C and names none of its functions.

Tried with a layout file only (`ICACHE_ORDER=`, not committed), positions
chosen on JM2's trace: A places seven runtime helpers, B also ten of the
driver's routines. The old layout relinked the same way (19.04) equals the
earlier build. Run stage, ms, over the frames all runs reached:

| | Translator | Lifted C | A | B |
|---|---|---|---|---|
| SMW (480-3060) | 27.00 | 27.94 | 25.72 | |
| JM2 (480-3540) | 17.25 | 19.04 | 17.53 | 16.59 |
| Pitfall (480-2760) | 21.17 | 21.60 | 21.80 | |

JM2's run-stage instruction misses: 13,932 with A, 11,830 with B. Not
settled: the translator had no such retraining (replaying its trace with
eight sound functions moved gives 12,058 for 13,612); the added block also
shifts unplaced code, so not all of SMW's gain need be the driver's; B is
fitted to the game it is measured on; Pitfall gains nothing from A; state
was not hashed in these builds (only addresses differ).

The comparisons above of fix 4, part 1 and the forced inlining were all
made with this collision in the build, so differences of a few per cent
between them may be layout. Compare the translator and the lifted C again
only with a layout trained for each.

### A layout of its own, -Os, and a two-instruction stop check (2026-12-23)

Each build below had the lifted C's own functions (the 24 with the most
misses: routines and `spc_hle_*`) placed by a search over a 60-frame trace
(frames 1500-1560) of that build and game: each function tried at 128
positions, the whole trace replayed, the fewest misses kept. Scratch tools,
not committed. Run stage, median ms; the frames are those the first four
columns' runs all reached (Pitfall's last two columns: 480-3840, where the
translator is 21.13 and -O2 19.73):

| | Translator | -O2, old layout | -O2, own layout | -Os, own layout | Check + folded clock | Check alone |
|---|---|---|---|---|---|---|
| SMW (480-3600) | 27.51 | 28.30 | 25.77 | 25.68 | 26.23 | 25.99 |
| JM2 (480-4020) | 17.64 | 19.42 | 16.60 | 17.04 | 16.82 | 16.65 |
| Pitfall (480-3360) | 21.14 | 21.60 | 19.75 | 19.98 | 19.84 | 19.71 |

State in ares equal to the reference at every frame compared (97-144 a
run, one in 30) for the four builds with their own layout. Not settled:
the translator has not been given a layout by the same search, and each
layout is measured on the game it was made from.

- **-Os**: the driver is 39-43% smaller (JM2 96,749 -> 55,577 bytes) and
  what runs in a median frame falls from 21.8 / 11.6 / 21.2 KB to 14.0 /
  8.0 / 13.2 (SMW / JM2 / Pitfall), but it is slower on two games of three.
  -O2 stays.
- **Two-instruction stop check**: the countdown less 1 in $17 for the whole
  driver file, a store's test `bltzal $17` to a stub that calls
  `spc_hle_due`. Exact; the driver 7%, 3% and 0.6% smaller; +0.9%, +0.3%
  and -0.1% time. Removed.
- **The next clock update in that branch's delay slot**: exact, and slower
  still. The stub took the slot's cycles from the instruction, a read of
  code through the data cache: 226 (SMW) and 158 (JM2) misses a frame there,
  about 1,000 and 340 more in both caches together, which is about the time
  lost. It saves one instruction a store. Removed.
- **Not a size problem**: fixed registers for A, X, Y, SP and the RAM base
  change the size by -2% to +2%; the store path is already out of line (a
  bare byte store would save 3-4%). GCC moves 216 bytes or fewer of a
  driver's cold regions out of line (`__attribute__((cold))` labels).

The driver's size was not a guide to its time once the layout was good.

### Translator and lifted C, each with its own layout (2026-12-23)

The same search for both: of each build's linked functions, the 60 with the
most run-stage misses in its own 60-frame trace (frames 1500-1560) may
move, engine, translator and driver alike; the translator's run-time code
cannot. Run stage / whole frame, median ms:

| | Translator, committed layout | Translator, own layout | Lifted C, own layout | Lifted against translator, own layouts |
|---|---|---|---|---|
| SMW (480-3420) | 28.26 / 38.10 | 26.00 / 36.14 | 24.59 / 34.13 | -5.4% / -5.6% |
| JM2 (480-4020) | 17.64 / 30.38 | 15.94 / 30.04 | 15.65 / 29.65 | -1.8% / -1.3% |
| Pitfall (480-3600) | 21.12 / 29.08 | 20.35 / 28.90 | 19.28 / 27.48 | -5.3% / -4.9% |

State equal to the reference at every frame compared (112-149 a run, one in
30) in all six. Simulated run-stage misses a frame, before -> after:
translator 31,077 -> 25,704, 13,891 -> 10,254, 16,963 -> 13,789; lifted C
34,257 -> 24,182, 17,275 -> 9,099, 16,622 -> 11,722.

Each layout is measured on the game it was made from, over a run about 50
times longer than its trace; none has been tried on a game it was not made
from. The search tools and layouts are not committed (a driver's routines
are named by its addresses, so a layout with them is made at build time or
not at all).

## The default on main (2026-12-25)

`SPCDRV=1` is the default (owner decisions 2026-12-23 and 2026-12-25), with
`FESKIP=1`, `SPCPLAIN=1` ([DSP_FRONT_END.md](DSP_FRONT_END.md)) and the
layout made by the build ([WORKLOG](WORKLOG_2026-11.md), "The layout made by
the build"). `SPCDRV=0` is the reference: the SPC700 under the translator,
also used when no description can be made of a game's driver.

Run stage / whole frame, mean ms over the same 60-frame windows in play:

| | Default before (translator) | Default now | | Windows faster |
|---|---:|---:|---:|---|
| SMW | 27.91 / 39.23 | 23.47 / 34.63 | -15.9% / -11.7% | 28 of 28 |
| Joe & Mac 2 | 16.62 / 31.30 | 13.26 / 29.37 | -20.3% / -6.2% | 44 / 36 of 44 |
| Pitfall | 20.91 / 28.61 | 19.29 / 26.75 | -7.7% / -6.5% | 41 / 43 of 44 |

(Pitfall from the repository's defaults as they stand; the other two with the
same switches given by hand.) Against the translator **with the new layout
too**, the run stage is 11.5%, 14.9% and 8.0% shorter, so most of the gain is
the driver's.

Loading, Pitfall, run stage in ms a frame: the two longest screens
198 -> 165 and 245 -> 203, the start 126 -> 99. That depends on placement:
another build of the same source, with the switches given by hand, had 184,
226 and 134, and there the translator with the new layout was the faster one
(178, 221, 123). So the lifted driver is ahead in play; while a game loads
the two are about level.

It uses 128 KB (SMW, Pitfall) to 176 KB (Joe & Mac 2) less RAM than the
default before.

### The echo beside the driver's variables

With the S-DSP late, a store to a line the echo may still use is not made
at once: it goes to the log, and the S-DSP makes it at its own sample
(`apu_echoDivert`). The SPC700's reads know that (`apu_dspReadSlow`); the C
reads sound RAM directly and does not. Pitfall sets a flag at `$08` just
before its main loop, while the echo still stands near page 0; the C, taking
over there, read the old value, wrote it back with its next `CLR1`, and the
game waited for ever. The bug was there before; plain stores only moved the
moment of the take-over onto it.

`spcir` now lists the pages the C reads directly (`g_spc_hle_pages`), and:

- the C does not take over while one of them has an echo or a store waiting
  (`spc_hle_echo_near`; asked again 1,024 cycles later);
- while it runs, a store to one of them waits for the S-DSP and is then made
  at once, not logged;
- if the echo is moved onto one, the C hands back to the SPC700 at its next
  turn (`g_spc_hle_echo`).

The test for it (`tools/n64/spc_hle/test/run_echo_test.sh`, a made-up driver,
no game data) compares every port reply, with its cycle, between the SPC700
alone and the C beside the late S-DSP. Planted errors 44 to 47 are caught.

It also found an older error on the SPC700's side: a byte stored beside the
echo and read back **in the same sample** gave the old value, since a batch
of no samples was not waited for. Fixed in `apu_dspReadSlow`.

Not covered: the C's `PUSH` does not ask the front end. Its stack page is in
the list above, so the echo is; a voice playing the stack page is not.
