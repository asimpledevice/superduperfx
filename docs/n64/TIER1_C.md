# Tier 1 as C: the IR-to-C back end

Owner direction 2026-12-12 (the pipeline in
[LIFTING_TRANSLATOR.md](LIFTING_TRANSLATOR.md)): Tier 1 code is lifted to the
IR, optimized, lowered to C at recompile time, compiled by GCC for the VR4300
and shipped in the N64 ROM. This page covers the back end that writes C from
the IR, the whole-program builder and the eight optimization passes, checked
on the host against the IR evaluator and interp816, and then the N64 binding
(on the `hle-draft` branch, `make HLEDRAFT=1 TIER1=1`, from "The N64 contract" on).

**Removed 2026-12-31** (owner decision). The branch `tier1-jit-ref`, at `385aa17`, has
the code, its tools and its tests; paths and options named here are that branch's. The rest of this file is history.

**Since 2026-12-30** the compact interpreter ([CODE_SIZE.md](CODE_SIZE.md),
section 4) is the default build, by owner decision, and Tier 1 was kept for
reference: `COMPACT=0` (or `TIER1=1`) builds it. Its code is fast by itself and
too large for the instruction cache; there may be lessons left in it, or a
way back. Where this page says "the default", read "with `COMPACT=0`".

**Where it stood (2026-12-13).** On the N64 (ares, HLE draft, all passes,
`T1KEEP=990` because all of a game's covered code does not fit in memory):
game state equal with and without Tier 1 on all three games; Tier 1 runs
72-82% of 65816 instructions. From frame 180 on, the 65816 and sound CPU's
time a frame falls 5.3% (Pitfall), 13.6% (SMW) and 12.4% (JM2), the whole
frame 4.7%, 9.9% and 8.2%; some windows are slower, listed in "Speed (step
4)", with their causes not measured. Not run on the console. The host tests
(lift_test, o_test, c_test) run in `tests/run_c_tests.sh`; p_test needs a
ROM and its coverage file.

## What it does

`tools/n64/t1/t1c.c` takes a **routine**: a set of lifted regions
(`lift816_region_at`, no assumptions), each the entry for one key (pc24, M, X).
It writes one C function for the routine:

- Every IR value becomes a `const uint32_t`; GCC does the rest (constant
  folding, dead flags, register allocation).
- Every region is a label. A region exit (a taken branch, `LO_END`) whose
  target key is in the set becomes a `goto`, with a budget decrement. Any
  other exit, a failed guard, or a spent budget returns `how` (0 end, 1 exit,
  2 guard, 3 budget).
- Guest state lives in a `T1Cpu` struct. A region reads its entry values from
  it, and each exit stores only the registers the region changed. That includes
  M and X when they differ from the key, which is the caller's contract. It also
  stores pc, the instruction count and the cycle count.
- Memory goes through `T1_RD`/`T1_WR` (and `T1_RDW`/`T1_WRW` for accesses the
  lifter proved are WRAM), which the including build defines in `t1_abi.h`.

The semantics are those of a stepping driver over `lift816_eval`: run a
region; on a guard, stop; if the exit's key is in the set and the budget
allows, continue there; otherwise stop. The driver is written out in
`t1_abi.h`.

## The test (`tools/n64/t1/c_test.c`, `build.sh`)

Each routine runs three ways from the same state and memory:

- the generated C, compiled by `gcc -O2` into a shared object and loaded;
- the stepping driver over `lift816_eval`;
- `interp816` (the LLE reference) for the same number of instructions.

Registers, flags, pc, the way it left, instruction and cycle counts, every
data access in order, and the WRAM checks must all be equal.

- **Random mode:** generated programs. Half the branches loop back to an
  earlier instruction. REP and SEP are frequent, so loops meet one pc at two
  widths.
- **Game mode** (`T1_ROM`, `T1_COV`): routines start at random Tier 1 keys
  from the coverage explorer's `cov.bin` (ROM instructions that ran, at a
  width they ran with) and gather only Tier 1 keys. The ROM is the game's;
  registers and RAM are random. The generated C goes to a temporary file
  that is deleted afterwards.

Planted emitter errors (`c_test N SEED PLANT`) must fail:

| Plant | Error | Failures |
|---|---|---|
| 1 | a taken exit does not count its instruction | 98 of 400 |
| 2 | SEL's operands swapped | 12 of 400 |
| 3 | the budget runs out one transfer late | 40 of 400 |
| 4 | a transfer ignores X | 1 of 400 |

Plants 1 and 3 also fail on SMW routines. Plants 2 and 4 need shapes that are
rare in game code, so the random mode is their check.

Results, 2026-12-12:

- Random mode: 14,000 routines (seeds 1–3 at 4,000 each, before the last two
  emitter changes; seed 11 at 2,000 after them).
- Game mode: 1,801 SMW routines (2.8 regions each) and 1,728 JM2 routines.
- 0 failures.

## How much of Tier 1 lifts

Counts come from `T1_STATS=1`. A key is one instruction at one width, taken from
the explorer runs in the
coverage report.

| Game | Tier 1 keys | first instruction lifts | instructions per region | at the 128 limit |
|---|---|---|---|---|
| SMW | 44,620 | 89.2% | 15.6 | 91 |
| JM2 | 38,607 | 86.9% | 11.1 | 92 |
| Pitfall | 10,723 | 88.4% | 12.1 | 0 |

The roughly 11% that do not lift start with a call, return, jump, BRA/BRL,
interrupt, block move or mode switch. Those are the next IR coverage
questions, before whole routines can be C.

## Size: all of Tier 1 as VR4300 code

`T1_ALL=out.c` writes one function per key that no earlier region runs into.
This is an estimate: functions are single regions with no gotos between them,
and entries inside a region are not separate. The output is compiled with
libdragon's `mips64-elf-gcc -march=vr4300 -mabi=o64 -Os -G0`, and memory
accesses are calls.

| Game | regions | instructions lifted | `.text` | bytes per instruction |
|---|---|---|---|---|
| SMW | 4,568 | 58,656 | 1,881 KB | 32 |
| JM2 | 6,108 | 56,748 | 2,123 KB | 37 |
| Pitfall | 1,166 | 12,326 | 536 KB | 43 |

The VR4300 runs code from RDRAM, so this is RAM, which the owner is now
budgeting. Two emitter changes have been made so far, measured on Pitfall:

- write back only changed registers: 645 → 619 KB;
- keep the state in `*cpu`, so that unused registers are never loaded:
  → 544 KB, then → 536 KB.

Where SMW's 470,356 instructions go:

| Part | Share |
|---|---|
| ALU | 42% |
| stack frame (callee-saved registers around the memory calls) | 15% |
| stores of guest state at exits | 15% |
| moves and constants | 11% |
| loads | 7% |
| calls | 7% |
| branches | 4% |

The levers, for the next steps:

- **Flags in the JIT's form.** A lazy N/Z value and the carry in one
  register, instead of four computed bytes at every exit. This is also the
  shared JIT↔C convention the integration needs.
- **WRAM accesses inline instead of calls.** This needs the dense context, or
  a guard. Fewer calls also means smaller frames.
- **Regions that stop at other regions' entries.** Today 58,656 instructions
  are lifted for 44,620 keys, because superblocks overlap. With true entry
  points from the explorer (its ENT map, not yet saved), regions can stop
  there and use a goto instead. (2026-12-13: the explorer saves it as `ent.bin`
  since 2026-12-12; nothing reads it yet. The whole-program builder below
  cuts regions at leaders instead.)
- **Routine-sized functions.** One frame for several regions.

## The whole program and its passes (2026-12-12)

`tools/n64/t1/t1prog.c` builds all of a game's Tier 1 as one program:

- **Leaders:** branch and jump targets, return sites, and keys with no Tier 1
  instruction falling into them.
- **Regions:** lifted with `kLiftCtl` (calls, returns and jumps are IR
  `LO_JUMP`), cut at the next leader.
- **Functions:** call targets first, then the rest, each taking what it
  reaches by branches and jumps, plus its return sites.

`t1p_emit` writes them as C, with a key → (function, entry) table for the
dispatcher.

The eight whole-program passes of
[LIFTING_TRANSLATOR.md](LIFTING_TRANSLATOR.md) are bits of one opt word
(`t1opt.h`). Each one off gives the plain translation. All eight are on by
default (`OPT_ALL`; owner direction 2026-12-12: worth their code size).

VR4300 `.text` for all of Tier 1 (`-Os`, the host test's memory macros, so
every WRAM access is a call):

| Game | No passes | All eight (default) |
|---|---|---|
| SMW | 1,569 KB | 1,934 KB (+23%) |
| JM2 | 1,685 KB | 2,162 KB (+28%) |
| Pitfall | 573 KB | 650 KB (+13%) |

By pass, on Pitfall: native calls +76 KB (the call sequence is written at
every exit into another function), facts with memory classes +25 KB,
dispatch +4 KB, value numbering about 0, flag liveness −34 KB.

| # | Switch | Where | What is built |
|---|---|---|---|
| 1 | `OPT_STATE_FACTS` | t1opt, t1c | D, DB, decimal clear and the S range observed by the coverage runs (`facts.bin`) become constants or ranges. Each region guards them at its label, unless a goto's values prove them (S by its range from the source's own fact). |
| 2 | `OPT_MEM_CLASS` | t1opt | Each access's address range is classed as WRAM (any mirror), ROM or other. ROM reads at constant addresses fold. With 7, WRAM loads are reused and stores forwarded; any I/O access clears what is known. |
| 3 | `OPT_IPA_FLAGS` | t1c | Forward gotos drop the budget check (a cycle still has a backward one). Per-function liveness, from nothing read up to a fixed point, skips an exit's stores of A, X, Y, N, V, Z, C when its sure successor writes them before reading. Every other way out (dispatcher, guard, backward goto, call) counts as reading everything. |
| 4 | `OPT_NATIVE_CALL` | t1c | A call or jump into another function is a C call, depth-bounded. A return checks pc and PB against the expected return site before its goto. |
| 5 | `OPT_DISPATCH` | t1c | A computed jump (not a return) compares against the targets the coverage runs saw there (`sites.txt`), hottest first, then falls back to the dispatcher. |
| 6 | `OPT_INLINE` | t1prog | A call of a small leaf (one region ending in a return, ≤ 24 instructions, same bank) is spliced into the caller's region. It is kept only when, after passes 1, 2 and 7, the return's target folds to the return site, so the return becomes a goto. In practice it needs 1, 2 and 7. |
| 7 | `OPT_GVN` | t1opt | Value numbering, folding, simplification by value ranges; guards and exits decided at recomp time. |
| 8 | `OPT_LAYOUT` | t1prog, t1c | Functions are numbered and written hottest first by coverage entries. The functions taking 90% of entries get `hot`, those never entered get `cold`, and guard exits are `__builtin_expect`ed unlikely. |

Loops (pass 9) are deferred.

### Checks

Tests:
- `p_test` runs the program from random states at random Tier 1 keys, with
  `interp816` for anything outside it, and compares against `interp816` alone.
  It compares registers, flags, pc, cycles, every I/O access in order, and the
  WRAM/ROM class checks.
- `o_test` checks the region-level passes against the IR evaluator.

Starts meet each entry fact with probability 3/4, independently. Most random
starts therefore fail some region's guard soon after. The low share of
instructions in C with facts on comes from the test, not from games.

SMW (coverage rerun 2026-12-12: 30,716 keys, 5,594 regions, 1,046
functions), 200 tests of 3,000 instructions each:

| Opt word | Failures |
|---|---|
| 0x00 (no passes) | 0 |
| 0x01, 0x03, 0x10, 0x43, 0x4b, 0x53, 0x58, 0x5b, 0x63, 0x6b, 0x4f, 0x04 | 0 each |
| 0x7c (3 without facts) | 0 |
| 0x7f (1–7) | 0 |
| 0xff (all) | 0 |

`o_test` (0x43, 3,000 random regions, seeds 1, 5, 9): 0.

Planted errors, each shown to fail:

| Plant | Pass | Error | Failures |
|---|---|---|---|
| 11 | 1 | the DB fact used without its guard | 10 of 200 (0x41) |
| 21 | 2 | addresses with different bases never alias | 3 of 3,000 (`o_test`) |
| 37 | 3 | liveness ignores reads of the entry carry | 4 of 200 (0x7c) |
| 41 | 4 | a native call's return not checked | 33 of 200 (0x48) |
| 51 | 5 | dispatch takes its first target without comparing | 16 of 200 (0x58) |
| 61 | 6 | an inlined call's own instruction not counted | 13 of 200 (0x63) |
| 71 | 7 | value numbering ignores a shift's amount | 52,676 (`o_test`) |
| 81 | 8 | the layout's new function numbers not given to the regions | 166 of 200 (0x80) |

With facts on, plant 37 did not show (0 of 200 at 0x7f): the few extra
skipped stores it causes were not reached. Its check is the 0x7c run.

JM2 (35,425 keys, 6,364 regions, 1,566 functions), 200 tests each:

| Opt word | Failures | Notes |
|---|---|---|
| 0x00 | 0 | 740,645 ops |
| 0x5b | 0 | 415,240 ops |
| 0x7c | 0 | C calls 5,834 → 1,669; 6,694 exit stores skipped |
| 0xff | 0 | 258 small-leaf calls, 84 inlined |

Pitfall (10,714 keys, 1,821 regions, 432 functions), 200 tests each:

| Opt word | Failures | Notes |
|---|---|---|
| 0x00 | 0 | 239,309 ops |
| 0x7c | 0 | C calls 3,669 → 1,655; 2,848 exit stores skipped |
| 0xff | 0 | 125,827 ops (53%); 94 small-leaf calls, 15 inlined |

### What the passes give (SMW)

- **7 + 2 + 1:** IR operations 694,921 → 384,382 (55%); generated C 24.3 →
  14.3 MB.
- **4:** C calls from the dispatcher 10,291 → 1,561 in the 0x7c run (the
  same starts as 0x00).
- **6:** 515 calls of small leaves; 176 spliced. The rest keep the call
  because the return address does not fold, mostly where the stack range is
  not a fact or an I/O access sits in between.
- **3:** 7,545 exit stores skipped and 4,673 budget checks dropped.
  VR4300 `.text` (`-Os`) 1,937,588 → 1,895,220 bytes (−2.2%; measured before
  goto-proved stack facts, which lets more exits qualify).
- **8:** the 6 functions taking 90% of coverage entries total 14 KB. Without
  layout they are spread over 1.58 MB and touch five 16 KB pages; with it
  they are one 14 KB run, inside the 16 KB instruction cache. Entry counts
  are a proxy for time: a wait loop counts every lap.

### A code cache for Tier 1 (simulated, 2026-12-12)

Tier 1 is built ahead of time, so it can sit in the cartridge and be loaded
into a least-recently-used cache in RDRAM when entered. A miss need not
stall: the JIT runs the function exactly while it loads.

The trace:
- `cov ROM OUT 0 5 36000` with `T1TRACE`/`T1TRACE_MAP` runs 10 minutes from
  reset: scripted Start and A to frame 2,400, then random input. It records
  every entry into a different Tier 1 function, per frame.
- The map comes from `p_test`'s `T1_MAP` for the default build (all eight
  passes).
- Function sizes are that build's VR4300 code (`-Os`).

`tools/n64/t1/cache_sim.c` replays the trace. Load time assumes the
cartridge DMA rate ares gave the earlier code cache (3.7 MB/s) and leaves
out any fixed cost per load.

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Function entries a frame | 332 | 114 | 6,170 |
| Tier 1 code entered in 10 min | 974 KB of 1,806 | 772 KB of 2,021 | 540 KB of 608 |

Loads in 10 minutes. Worst frame and average are load time per frame.

| Cache | SMW | JM2 | Pitfall |
|---|---|---|---|
| 256 KB | 1,648,741 loads (thrashes) | 66,402 | 215,197 (thrashes) |
| 400 KB | 10,541, avg 0.14 ms | 843, avg 0.01 ms | 909, avg 0.01 ms |
| 600 KB | 3,354 (5.9 MB), avg 0.045 ms | 540 | 356 (only first loads) |
| 800 KB | 833 | 511 (only first loads) | 356 |
| 1,000 KB | 523 (only first loads) | 511 | 356 |

From 600 KB in JM2 and Pitfall, and from about 1 MB in SMW, nearly every
load is a function's first.

The worst frame does not depend on the cache size: it is a scene change
loading many new functions at once.
- Whole run: SMW 235 KB (65 ms), JM2 104 KB (29 ms), Pitfall 82 KB (23 ms).
- After the first minute, at 600 KB: SMW 135 KB (37 ms), JM2 35 KB
  (10 ms), Pitfall under 1 KB.

Those frames are what the JIT fallback (or loading a scene's functions ahead)
is for.

Free RAM in today's draft (`HARDWARE_MAP.md`) for comparison:
- SMW: 680 KB above the heap plus a 393 KB hole from the freed ROM loading
  buffer.
- JM2: about 1.4 MB.

So 600 KB serves JM2 and Pitfall, and SMW wants about 800 KB to 1 MB, which
the hole and the free space together cover.

Limits:
- The input is random, not real play.
- Earlier, real SMW play (a TAS) entered about three times the code the
  attract demo did, at routine granularity.
- Code outside Tier 1 goes to the JIT and is not counted here.

None of this has run on N64 yet. Time on hardware or ares is the next
measure, once Tier 1 links into a build.

## The N64 contract (step 1, 2026-12-12)

What Tier 1's C must do to stand where the JIT stands in the HLE draft's
lean loop (`interp_bridge.c`, before `jit816_run`). In the draft the
65816's work costs no clock: the clock moves only inside a C bus function
(and DMA). So Tier 1 keeps no time. It must match what translated code
does at the four points where the draft can see it:

| Point | Translated code (`jit816.inc`) | Tier 1 (`t1_abi.h`) |
|---|---|---|
| Entry | not when the event is already due, or with a handler's timed instructions, emulation mode, a guest scope, or WRAM stores that are not plain | the same tests, made by the caller before the call |
| A general access (not proved WRAM or ROM) | `jit_rd8`/`jit_wr8`: charge the line, `bridge_bus_read`/`write`, `bridge_jit_event_update` | `T1_RD`/`T1_WR`, to be bound to the same functions |
| The end of an instruction that made one | leaves if the event is due (`JR <= 0`) | `if (T1_DUE())` leaves with how 4, state at that instruction's end |
| Leaving | `g_jit816_prev` = pc24 of the last instruction run (wait-loop detection) | `cpu->last`, stored at every return; before a goto or native call that may fail before running anything; and on budget-out |

The step count (`jn`) is `insns`. The JIT stops chaining when its room
runs out; Tier 1's budget counts transfers, and the caller sets it from
the room. Neither stops at an exact instruction, and in the draft that
costs no clock.

The new emitter output, both plants shown to fail:
- the event test after an instruction with a general access, or before
  the jump an instruction ends with (plant 91: no test);
- the last pc (plant 92: not stored before a goto or native call into a
  region that can fail first).

The check is p_test. While C runs, a general access makes the event due
one time in eight. The C must then leave where that access's instruction
ends; this is checked against the instruction count at which the
reference made the access. Each call's last pc must equal the reference's
pc for the instruction the call ran last.

| Game | Passes | Failures | Event exits | Last pcs checked |
|---|---|---|---|---|
| SMW | all | 0 | 581 | 960 |
| SMW | none | 0 | 1,925 | 11,815 |
| JM2 | all | 0 | 947 | 1,515 |
| JM2 | none | 0 | 3,205 | 8,608 |
| Pitfall | all | 0 | 2,595 | 3,537 |
| Pitfall | none | 0 | 7,968 | 10,855 |

Plants (200 tests, seed 3):

| Plant | Game and passes | Failures |
|---|---|---|
| 91 | SMW, all | 17 |
| 91 | SMW, none | 57 |
| 92 | SMW, all | 13 |
| 92 | JM2, all | 14 |

c_test (800 routines, seed 21): 0 failures.

The check found one gap, now fixed: a budget-out return (how 3) left the
last pc stale.

## Step 2, first half: the emitter's side of the N64 binding (2026-12-12)

Owner direction 2026-12-12: the runtime and Tier 1 are both ours, so the
boundary between them should be as thin as possible. Four changes, plus
direct register calls. This half changes what the emitter writes and
checks it on the host; the N64 binding, the build-time generator and the
lean-loop hook come next.

1. **Leave Tier 1 less often.** C leaves only where the JIT would: the
   event test after an instruction that made a general access, the
   return limit, the budget, a guard, or code it does not have. Every
   register access still gets the event test, because whether it can make
   the event due depends on runtime state (the handler flag, the known
   event times); the test is two loads and a compare.
2. **One home for the registers.** C no longer reads or writes a struct.
   It reads a register as it was at the region's entry with `T1_IN_<r>()`,
   and writes the ones it changed at an exit with `T1_OUT_<r>(v)`. On the
   N64 these become the runtime's own FPU-register accessors. N and Z are
   written together, in the runtime's lazy form: `T1_OUT_NZ8/16(x)` when
   both come from one result `x` (as the lifter's `setzn` makes them),
   else `T1_OUT_NZ(n, z)`. M, X, D and I are written together with
   `T1_OUT_P`. A flag the liveness pass found dead keeps its entry value
   in these group stores.
3. **No cycle counting** in the HLE draft, where the 65816's work costs no
   clock: `g_t1c_notime` (p_test: `T1_NOTIME=1`) drops `cyc`.
4. **Direct memory and registers.** WRAM was already direct (`T1_RDW`,
   `T1_WRW`). A general access at a constant address in the hardware
   registers ($2100-$5FFF of banks $00-$3F and $80-$BF) is now
   `T1_RD_REG(adr)` / `T1_WR_REG(adr, v)`. The address is a literal, so
   the binding can pick the device when the C is compiled, with no
   decoding at run time. It keeps every side effect of the bus path.

To stand in for the JIT, C must also do what the lean loop sees
translated code do around calls and returns:

- **The return limit.** Before a return (RTS, RTL) does anything, if it
  would leave S above the run's limit, C stops there (how 0) with the
  return not run, as `jit816_run` does: `T1_RET_STOP(S, long)`.
- **Call records.** Each call and return makes the record the JIT makes
  for the big loop's tail jumps: `T1_CALL(S after, long, return pc24,
  target)` and `T1_RET(S before, long)`. A JSL and an RTL are now marked
  long in the IR (`kLiftOpLong`), and an inlined call's SYNC keeps both
  marks.
- **The last pc.** For a call or a return, translated code gives the
  wait-loop detector the address just below the target, not the
  instruction itself. For a stop at the return limit, it gives the
  return. C now does the same. Step 1's rule (always the instruction run
  last) was wrong for these.

### Checks

p_test gained these checks:
- Half the tests run with a return limit a little above the start's S.
  Every stop must be at a return that crosses the limit, and C must
  never run such a return.
- The call records C makes must equal those the reference's calls and
  returns make, in order: S, long or not, return address and target.
- The last pc must follow the rule above.
- `T1_DEBUG=1` names the first C call after which the state differs.

The checks found a step-1 bug. The flag-liveness pass (`OPT_IPA_FLAGS`)
skips storing a flag at an exit that always goes on to a region that
overwrites the flag first. It did not know about the event exits step 1
added at an instruction's end. A region reached by such a goto could
return there, passing on a flag nobody had stored. Pitfall showed this
as a wrong Z after 1,057 instructions. The pass now treats an
instruction-end exit (event or return limit) as an exit to unknown code.
It also no longer counts an exit that has the event test as a sure
goto; no such exit exists in the three games, so plant 97 has nothing to
catch.

200 tests, seed 3; all games and passes 0 failures (also with
`T1_NOTIME=1`, the same numbers as with time):

| Game | Passes | Event exits | Last pcs checked | Call records | Return-limit stops |
|---|---|---|---|---|---|
| SMW | all | 1,001 | 1,606 | 6,644 | 261 |
| SMW | none | 2,471 | 18,144 | 10,652 | 495 |
| JM2 | all | 929 | 2,009 | 2,588 | 14 |
| JM2 | none | 2,505 | 9,046 | 4,872 | 100 |
| Pitfall | all | 1,663 | 2,426 | 237 | 18 |
| Pitfall | none | 5,073 | 6,395 | 629 | 42 |

Plants (all passes):

| Plant | Error | Game | Failures |
|---|---|---|---|
| 91 | no event test | SMW | 28 |
| 92 | last pc not stored before a goto that can fail first | SMW | 24 |
| 93 | no return-limit test | SMW, JM2 | 12, 10 |
| 94 | no call records | SMW | 54 |
| 95 | N and Z from a result at the other width | SMW | 13 |
| 96 | a call's or return's last pc is its own | SMW, JM2 | 74, 80 |
| 97 | an exit with the event test counts as a sure goto | all three | 0 (no such exit) |
| 98 | liveness ignores the instruction-end exits | Pitfall (SMW: 0) | 1 |

(2026-12-27: the call records, the table's "Call records" column and plant 94
are gone. Only the removed recompiler's compiled routines read them.)

c_test (800 routines, seed 21): 0 failures. lift_test (20,000): 0 failures.

## Step 2, second half: the N64 binding (2026-12-12)

Tier 1 now runs on the N64 in the HLE draft, behind a build switch:

```
make HLEDRAFT=1 TIER1=1 T1COV=<dir with cov.bin, facts.bin, sites.txt> ROM=<rom>
```

- **`tools/n64/t1/t1gen`** (`t1gen ROM COV FACTS SITES OUT.c [OPT [KEEP]]`) writes
  the game's Tier 1 at build time from the ROM and the coverage files,
  into the build directory. It is never committed. Generation uses no
  time (`notime`). A cart that is not plain LoROM gets an empty table.
- **`n64/Makefile`**: `TIER1=1` builds t1gen with the host compiler
  (`HOSTCC`), generates `$(BUILD_DIR)/t1/t1_game.c`, and defines
  `SNESRECOMP_TIER1=1`. `T1OPT` picks the passes (default all).
- **`runner/src/snes/t1_bind.inc`** is the N64 side of `t1_abi.h`,
  included by `interp_bridge.c`. It needs `SNESRECOMP_JIT816` and
  `SNESRECOMP_JIT_REG_DIRECT`, because it uses the JIT's bus functions and
  event state.
  - `T1_IN`/`T1_OUT` are the `cpu_*` FPU-register accessors.
  - `T1_RDW`/`T1_WRW` index `g_ram` directly and bump the write epoch.
  - General reads and writes try the fast page map first.
  - `T1_RD_REG`/`T1_WR_REG` call one of eight small functions: read or
    write, sound port or other register, quiet or not. The literal address
    picks the function when the C is compiled.
  - `T1_DUE()` reads the same event time the JIT counts down to.
  - The return limit and call records use `jit_tail_call`/`jit_tail_ret`.
- **The lean loop** calls `t1_run` before `jit816_run`. `t1_run` returns 0
  (and the JIT is tried) if:
  - the key is not in the table;
  - the event is already due;
  - the run is within the JIT's own margin of the stuck-run step cap;
  - WRAM stores are not plain;
  - the cart has an SA-1;
  - any key has a compiled body (`cpu_dispatch_has_entry`), since
    translated code never transfers into one.

Three more things C must do as translated code does, found while making
the N64 build match the JIT build:

1. **The open-bus latch.** Before a slow read, translated code sets the
   open-bus value and the cart's bus address to the instruction's last
   byte. C now passes that latch with every general read:
   `T1_RD(adr, latch)`.
2. **The progress rule at backward transfers.** A transfer that is not
   forward must ask the lean loop's rule (`T1_BACK(target)`) before going
   on, as the JIT's chaining does:
   - leave at a port poll's head;
   - leave after the same A, X and Y have arrived there
     `SNESRECOMP_LEAN_BACK_LAPS` times.
   A "no" makes the transfer an exit. So the flag-liveness pass no longer
   counts a backward transfer as a sure goto. Before this fix, Pitfall
   had a wrong N, and JM2 a wrong I.
3. **Word accesses.** This was the one difference left on the N64. Pitfall
   matched the JIT build until frame 18, then made one extra sound-port
   read; the JIT build with the JIT off matched the JIT build exactly. A
   log of every sound-port read showed where:
   - The interpreter and the JIT read the IPL handshake (`CMP $2140`, 16
     bits) as **one** word access (`bridge_hw_word`).
   - Tier 1 made two byte reads, as the IR has them.
   - In the draft, every port read that finds nothing pending gives the
     sound CPU 128 cycles, so the sound CPU ran ahead.

   The lifter now marks the two halves of a `readWord`/`writeWord` access
   (`kLiftOpWord`, `kLiftOpWordHi`). The emitter makes such a pair
   `T1_RD16`/`T1_WR16`, unless either half is proved WRAM or ROM. That is
   one bus access wherever the bus takes the pair as one, and two bytes
   otherwise.

### Checks

p_test now also checks:
- the latch of every general read C makes;
- that C asks the progress rule at every backward transfer, in order, and
  stops right after a "no" (the host's rule says no one time in four);
- that C makes a word access exactly where the reference interpreter's
  word handlers would take one.

200 tests, seed 3, all passes:

| Game | Latches | Transfers back | Word accesses | Failures |
|---|---|---|---|---|
| SMW | 6,044 | 6,927 | 1,717 | 0 |
| JM2 | 7,077 | 14,910 | 3,328 | 0 |
| Pitfall | 10,465 | 13,796 | 2,724 | 0 |

New plants:

| Plant | Error | Game | Failures |
|---|---|---|---|
| 99 | the latch one byte off | SMW | 16 |
| 100 | no progress rule | SMW | 52 |
| 101 | no word accesses | SMW, Pitfall | 7, 24 |
| 102 | a backward transfer counts as a sure goto | JM2, Pitfall (SMW: 0) | 1, 1 |

The earlier plants 91-96 still fail. Plant 98 now finds nothing in any of the three games: its one
case (Pitfall) was a backward transfer, which is no longer a sure goto. The same
200 tests pass with no passes and with `T1_NOTIME=1`. c_test (800 routines) and
lift_test (20,000) pass.

**On the N64 (ares, Pitfall, HLE draft, 40 s, state hash every frame).**
Tier 1 against the JIT build: WRAM, sound RAM, audio output and sample
count are identical in all 565 frames both reached. The Tier 1 build
reached 681 frames, the JIT build 565, but both hashed the whole state
every frame, so this is not a speed measurement (step 4). Tier 1 ran 61%
to 95% of the 65816's instructions in each 60-frame window
(`N64_T1_REPORT`).

Not yet validated:
- SMW and JM2 on the N64, and speed: steps 3 and 4, below.
- The budget counts transfers, not instructions. A chain of forward gotos
  could in principle run past the steps left before the stuck-run cap
  (2,000,000 steps without a write). Tier 1 already refuses to start
  within the JIT's margin of that cap.

## Steps 3 and 4: state and speed on the N64 (2026-12-12)

All three games, HLE draft, ares with console timing (deterministic: a
rerun of the same image gives the same numbers). Tier 1 builds are
`TIER1=1`, all passes, `T1KEEP=990`. Pitfall and JM2 use `ROMPAGING=1`.

### What it took

1. **Memory.** All of a game's covered code does not fit. SMW and JM2 ran
   out of memory at boot ("Out of memory for the RDP frame planes"; SMW
   also crashed in `cart_load`). `T1KEEP` (thousandths, t1gen's KEEP) now
   writes only the hottest functions: those holding that share of the
   coverage runs' region entries, in layout order. Regions of dropped
   functions leave the table, and their code is the JIT's. SMW boots at
   990 but not at 995 or 999 (its ROM is loaded whole). 990 is the
   default.

   | Game | Functions written | Code | Table |
   |---|---|---|---|
   | Pitfall | 102 of 431 | 517 KB | 12.6 KB |
   | SMW | 139 of 1,046 | 553 KB | 18.9 KB |
   | JM2 | 70 of 1,566 | 453 KB | 12.9 KB |

2. **Keep the rest of the program where it was.** Half a megabyte of
   generated code moved everything linked after it to other cache lines.
   So timings measured Tier 1 plus a new layout. Tier 1's code, data and
   table now have sections of their own (`T1_FN`, `T1_DATA`, `T1_TABLE`).
   `n64/tier1_order.ld` places them after the pinned code, each padded to
   whole 16 KB. Every symbol both builds have keeps its 16 KB colour:
   1,326 of 1,326 in Pitfall and JM2, 1,320 of 1,320 in SMW
   (`n64/profile` map comparison).
3. **Keep the lean loop as it was.** Calling `t1_run` grew
   `bridge_lean_run` past its pinned slot (6,088 > 6,048 bytes). That
   moved the code after it. A wrapper that called both `t1_run` and
   `jit816_run` fixed the placement, but took the inlined `jit816_run`
   out of the pinned loop. That cost about 2% in every window, which an
   empty-table build showed. `t1_run` is now `noinline` in Tier 1's
   section, and `jit816_run` stays inlined. With an empty table
   (`T1KEEP=0`), the Tier 1 build now times the same as the build without
   it in every window.
4. **Make a miss cheap.** The lean loop asks for keys with no entry over
   and over. JM2's boot asks for 154,000 in 60 frames, and Pitfall's title
   for 56 a frame. Each miss was a call into Tier 1's section plus a
   binary search across the table. That made JM2's first 60 frames 24%
   slower. There is now a 64-slot cache of the search's answer, hit or
   miss (the table never changes). The lean loop tests it inline
   (`t1_no`) and calls `t1_run` only for a key not known to have no entry.
   The loop is 5,680 bytes, within its slot.

### State (step 3)

Every frame's WRAM, sound RAM, audio output and sample count were hashed
in a 40 s run, with and without Tier 1:

| Game | Frames both reached | Frames that differ | 65816 instructions Tier 1 ran |
|---|---|---|---|
| Pitfall | 401 | 0 | 72% (783,751 of 1,087,908) |
| SMW | 253 | 0 | 76% (2,117,868 of 2,791,753) |
| JM2 | 387 | 0 | 82% (1,708,952 of 2,072,040) |

(Both builds hash every frame, so these runs say nothing about speed. The
three Tier 1 runs shared the machine, so they reached fewer frames than
earlier single runs did.)

Plant 103 (a cache slot's entry taken for another key) is caught. Pitfall
differs from frame 0, and JM2 from frame 1. (A weaker first form, which
also took a slot's "no entry" for any key, only stopped Tier 1 from
running and was not caught. It was replaced.)

### Speed (step 4)

These are 60 s runs. The number of frames reached is not the measure.
The measure is the average time per frame in each 60-frame window: run
(the 65816 and sound CPU), and frame (run + PPU + present). The table
compares the Tier 1 build with the same build without Tier 1, from frame
180 on:

| Game | Windows | Run | Frame |
|---|---|---|---|
| Pitfall | 11 | −5.3% | −4.7% |
| SMW | 6 | −13.6% | −9.9% |
| JM2 | 14 | −12.4% | −8.2% |

The first windows are faster too:
- JM2 frames 0-60: −3.7% run.
- SMW frames 60-120: −18.3% run.
- Pitfall frames 0-60: −8.0% run.

**Windows that are slower.** These are reported, not offset:

| Game, window | Run | Frame | What runs there |
|---|---|---|---|
| Pitfall, frames 60-180 | +1.2%, +1.7% | +1.2%, +0.3% | 195 65816 instructions a frame, 37 of them in 4 Tier 1 runs |
| SMW, frames 120-180 | +7.4% | +1.6% | |
| JM2, frames 660-840 | +4.2% to +4.3% | −0.1% to +0.1% | 13 Tier 1 runs a frame, 96% of the instructions |
| JM2, frames 960-1020 | −5.6% | +2.0% | PPU and present take longer, not run |

- In Pitfall's title, Tier 1 runs a few cold functions a frame. Their code
  and `t1_run` are not in the cache, and they push out lines of the
  pinned code that the rest of the frame uses.
- In JM2's 660-840 windows, Tier 1 runs almost everything and is still
  slower. The frame time does not change because those frames wait for
  the display. The cause has not been measured. Likely candidates are
  I-cache conflicts between Tier 1's hot functions and the pinned runtime
  code, or code that is cold in Tier 1 where the JIT's buffer is warm.
  Measuring it needs the I-cache profiler (`n64/profile`). Placing Tier
  1's hot functions against the pinned layout is layout work (the pinning
  task), which waits for the owner's go-ahead.

Not yet validated:
- Real hardware.
- Games beyond these three.
- Runs longer than 40 s with hashes, or 60 s for timing.
- A `T1KEEP` lower than 990 might trade coverage for fewer cold functions.
  It was not tried.

### Where the frame goes, and what an instruction costs (2026-12-12)

Measurement builds with `N64_TIME_CATS`, Tier 1 on and off, ares console
timing. The categories are exclusive time per frame (`[tcat]`). "Other"
holds the PPU and present. The 65816's code is `opcodes`: the JIT or Tier
1, with nested I/O and sound CPU time charged to their own categories.

| Per frame | JM2, frames 1500-1560 | SMW, 1560-1620 (no Tier 1) | Pitfall, 1560-1620 |
|---|---|---|---|
| whole frame | 28 ms | 35 ms | 109 ms |
| 65816 code, off → on | 4.6 → 3.7 ms | 13.2 ms | 41.4 → 39.8 ms |
| sound CPU | 7.8 ms | 8.9 ms | 45.8 ms |
| PPU + present | about 13 ms | about 8 ms | about 9 ms |

The SMW Tier 1 run reached only frame 1,020: runs are fixed in wall time,
and how many frames they reach depends on the machine's load. In the
windows both SMW runs reached, 65816 code went 13.3 → 9.8 ms (frames
720-780) and 18.1 → 15.7 ms (frames 960-1020). Comparing profiles needs
runs that stop at a fixed frame, not after a fixed time.

So the 65816's code is 13-38% of the frame. Even making it free could not
give much more than that.

The cost per 65816 instruction (VR4300 at 93.75 MHz):

| Game | With Tier 1 | Without |
|---|---|---|
| JM2 | about 79 cycles | about 95 |
| SMW, frames 960-1020 | about 190 | about 215 |
| Pitfall | about 650 | |

These are not the instruction counts. Tier 1's code is about 10-12 MIPS
instructions (40-50 bytes) per 65816 instruction. On top of that come:
- the runtime functions it calls;
- load-use stalls;
- probably instruction-cache misses on code that runs once a frame (not
  yet measured: `n64/profile/ares-icache-profiler.patch` would show it).

Pitfall's figure suggests something heavier inside its 65816 time,
perhaps ROM paging. That is not measured either.

**Where the MIPS instructions go.** From SMW's hottest function, `t1f_0`,
disassembled. The guest's own arithmetic is usually 2-4 MIPS instructions
per 65816 instruction. The rest is the contract Tier 1 keeps so that it
can hand over to the JIT and interpreter at any instruction:

1. **Entry guards, about 12 instructions per entry.** D = 0, DB = 0, the
   decimal flag and S = $1FF, each an `mfc1` and a branch, at every
   entry point.
2. **Registers in FPU homes** (`$f17`-`$f24`). Every use needs an `mfc1`
   and every change an `mtc1`. They are read again after every call.
3. **General accesses, about 20 instructions on the fast path.** For an
   address not proven WRAM (for example `$7F8002+X`): a range check, a
   bank check, then a call to `jit_wr16` with about six spills and six
   reloads around it.
4. **The event test after each general access**, 4 instructions
   (`dmfc1`, `ld`, `dsubu`, `blez`).
5. **The write epoch**, a 64-bit `ld`/`daddiu`/`sd` for WRAM stores.
   GCC merges these within a straight run.
6. **Calls, about 30 instructions plus two runtime calls.** A `JSR` calls
   `cpu_dispatch_inline_arg_bytes` and `jit_tail_call` for the call
   records, then the target's function, then checks how it ended.
   `t1f_0` has 21 `jal`s.
7. **Exit bookkeeping**: pc, the instruction count, the last pc, the
   budget and the registers, at every exit.

**ares note.** ares can hang at start-up connecting to PulseAudio (it
printed only its OpenGL lines and never loaded the image). Running it with
`ARES_ARGS="--setting Audio/Driver=None"` fixes this. A JM2 image rerun
that way gave exactly its earlier per-window timings.

## The code left out of RAM (2026-12-14)

Owner direction 2026-12-14: all covered Tier 1 code is optimized and
compiled when the game is recompiled, the cold part too; how it gets into
RAM is decided afterwards.

What is built (`T1COLD=1`, the default with `TIER1=1`):
- `t1gen ... KEEP COLD.c` writes the functions `KEEP` leaves out into a
  second file (`t1p_emit_cold`), with a table of their own (`t1c_table`,
  `t1c_ntable`). It is the same IR through the same passes and emitter.
  Inside it a transfer or call goes straight to any function, kept or not.
  A kept function still leaves to the dispatcher for one that is not, as
  before.
- The build compiles `interp_bridge.c` a second time with that file read
  after the kept code (`T1_COLD_UNIT`, `t1_bind.inc`), into
  `build/t1/t1_cold.o`. The left-out code and its table are in sections
  `.text.tier1c` and `.rodata.tier1c`, with the same binding as the kept
  code (registers in their FPU homes, the inlined bus paths).
- The object is not linked and nothing loads it. The program that runs is
  unchanged: the kept code's C is byte for byte what `t1gen` wrote before
  (compared on Pitfall), and the ROM is linked before the second compile.

Sizes (cov3 records, all passes, `T1KEEP=990`, VR4300 code as the build
compiles it):

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Functions kept / left out | 145 / 891 | 128 / 1,680 | 96 / 334 |
| C kept / left out (MB) | 3.36 / 12.19 | 3.42 / 17.75 | 2.17 / 3.12 |
| Kept code, `.text.tier1` (KB) | 552 | 686 | 486 |
| Left-out code, `.text.tier1c` (KB) | 1,845 | 3,295 | 647 |
| Its table, `.rodata.tier1c` (KB) | 62 | 86 | 14 |
| Whole build, `make -j2` (min:s) | 3:11 | 5:03 | 1:26 |

Not done, and what the paging has to solve:
- The object still holds the whole unit; the left-out sections have to be
  cut out and linked against the linked program. Their references are
  calls to kept functions (2,574 in Pitfall) and to the unit's static bus
  functions (about 1,950), and `$gp`-relative data (4,692). The code-cache
  pack (`tools/n64/pack_code_cache.py`, since removed) resolved imports this way.
- Where it runs. Owner decision 2026-12-14: route 2, the code cache in RAM.
  The two routes were:
  1. Mapped: the image linked at a fixed address behind the TLB and read
     from the cartridge page by page on a miss, as `ROMPAGING` reads the
     ROM (`n64_platform_rom_window`). Every key can then be in the table
     and every call is an ordinary call. Calls between the image and the
     runtime in kseg0 cannot be `jal` (different 256 MB region): they need
     long calls or stubs. A miss stalls the frame for one 8 KB read.
  2. Loaded: functions copied into a cache in kseg0 and relocated, as the
     code cache does, with the JIT running a function while it loads
     ("A code cache for Tier 1" above: 600 KB to 1 MB of cache).
- JM2's left-out code is the largest because it has the most covered code
  (41,862 instruction keys against SMW's 30,300 and Pitfall's 10,667), not
  because its code is fatter: all Tier 1 code is about 90 bytes a 65816
  instruction in JM2, 72 in SMW, 105 in Pitfall. 1,324 of JM2's 7,473
  regions start at a bank $00 address whose bank $80 mirror (the same ROM
  bytes) also starts a region, so about 18% of its regions are compiled
  twice; whether the two can share one body is not examined.
- The kept code and the left-out code together must still leave room: SMW
  with the sound driver as C does not boot at `T1KEEP=990` without
  `ROMPAGING=1` (the C is gone since: `SPC_DRIVER_HLE.md`).

### Where the bytes go (JM2, 2026-12-14)

All of JM2's Tier 1 code, kept and left out, is 4,077 KB for 44,299 lifted
65816 instructions: 92 bytes, 23 VR4300 instructions, each. The code is in
7,473 regions of 6.0 instructions on average (median 4; 3,533 regions have
3 or fewer). A region reads 16.7 registers from their homes on average
(entry test included) and has 2.7 exits writing 8.0 registers back between
them.

The unit compiled again with one kind of work taken out (size experiments
only; the switches were not committed and the code would not run):

| Taken out | Size (KB) | Less | Bytes a 65816 instruction |
|---|---|---|---|
| Nothing | 4,077 | | 92 |
| The inlined fast path of general reads and writes (a call instead) | 3,316 | 18.7% | 17 |
| The event test after a general access, with its exit | 3,491 | 14.4% | 13 |
| The register stores at exits, and what only they need | 3,462 | 15.1% | 14 |
| All three | 2,330 | 42.8% | 39 |

What stays, 53 bytes an instruction, is not split further: the entry test
and register reads of each region, function entry and return, the
instruction's own work, WRAM accesses, calls and returns, and each exit's
pc, instruction count and budget.

## Routines from the coverage record (prototype, 2026-12-14)

After the literature search ([research/LIFTING_PRIOR_WORK.md](research/LIFTING_PRIOR_WORK.md)):
would the covered code form routines with few true entries, if only what
something outside reaches counted as an entry? `tools/n64/coverage/routines.py
ROM COVDIR` counts it from the coverage record; it builds nothing. Every
covered instruction (address, widths) is a node; the edges are decoded from
the ROM, computed transfers taken from `sites.txt`. Routines are the
connected parts of that graph without the call edges (Nucleus's rule), with
a jump or a fall into a call target kept as a transfer between routines,
and no computed jump joining ("cut" in the tool; without that last rule
SMW's shared jump-table dispatcher joins 5,316 instructions into one
routine with 37 entries). An entry is a call target, a node nothing covered
leads to (interrupt handlers, targets of altered returns), or the target of
a transfer from another routine.

| cov3 records | SMW | JM2 | Pitfall |
|---|---|---|---|
| Covered instructions | 30,437 | 41,868 | 10,667 |
| Today: functions / regions (each region an entry) | 1,036 / 5,542 | 1,808 / 7,473 | 430 / 1,818 |
| Routines | 903 | 1,398 | 361 |
| Entries in all | 1,071 | 1,572 | 433 |
| Entries a routine (mean); routines with one | 1.19; 808 | 1.12; 1,297 | 1.20; 319 |
| Most entries in one routine | 11 | 9 | 6 |
| Instructions a routine: mean / median / largest | 33.7 / 16 / 559 | 29.9 / 16 / 708 | 29.5 / 18 / 212 |
| Routine an average instruction is in | 122 | 118 | 63 |
| Share of instructions in routines of up to 8 | 3.7% | 4.2% | 4.2% |
| Transfers between routines by jump or fall | 300 | 343 | 59 |
| Computed-jump targets (a dispatch at the site) | 165 | 123 | 4 |

What it says:
- The covered code does form routines: about 30 instructions each on
  average, nine in ten with one entry.
- Today's functions are already about as many as the routines. The
  difference is inside them: every region is an entry with its own test,
  register reads and exits. Entries would fall to a fifth (SMW 5,542 to
  1,071, JM2 7,473 to 1,572, Pitfall 1,818 to 433).
- A few routines are large (500 to 700 instructions): a limit and a rule
  for cutting them is needed, as `maxfn` is today.

Not looked at: how often each entry is taken (the record's hit counts are
not used here); the width state after PLP and after a call's return, taken
as any covered state at that address; JM2's code covered in a bank and in
its mirror (8,503 instructions twice), counted as separate; what the entry
facts (D, DB, stack) do across a whole routine.

## What runs, and what it costs (2026-12-14)

Before building routine-sized units: does the compiled code pay for its
entries and exits when it runs? `-DN64_T1_REPORT` now also counts how each
run of Tier 1 (one call from the lean loop) left and how long it was.
HLE draft, `TIER1=1`, `T1KEEP=990`, `ROMPAGING=1`, cov3 records, ares, 60
frames late in each run:

| A frame | SMW | JM2 | Pitfall |
|---|---|---|---|
| Runs of Tier 1 | 89-95 | 44-45 | 51 |
| Instructions in Tier 1 / all | 4,270 / 5,250 | 5,690 / 6,100 | 4,030 / 4,490 |
| Instructions a run | 47 | 126 | 79 |
| Runs that left for the event | 7-8 | 6-7 | 3 |
| Runs that left by a failed entry test | 0 | 0 | 0 |
| Keys asked for and not in the table | 63-97 | 25-28 | 21 |

So the gotos between a function's regions and the native calls already
keep execution inside compiled code for dozens of instructions at a time,
and the entry tests do not fail. Fewer entries and exits would make the
code smaller, not noticeably faster.

`T1OOL=1` (a trial switch): general reads and writes call one shared copy
of the fast path instead of inlining it (the 18.7% of "Where the bytes
go"). Against the default, after frame 420: the run stage +0.9% (SMW, 26
windows), +0.9% (JM2, 41), -1.1% (Pitfall, 36); the frame +0.6%, +0.2%,
-0.8%. No gain or loss in time; it stays off, and is there for the code
cache, where the size counts.

Pitfall by PC samples (`PROFILE=1`, 39,999 samples over frames 1500-1800,
`profile/symbolize.py` on the linked program; my grouping of the
functions):

| Share of samples | |
|---|---|
| 42.3% | sound: the SPC700, the driver as C, the S-DSP, mixing |
| 23.0% | 65816 outside Tier 1 and the bus: JIT, interpreter, register access |
| 11.5% | the dispatcher: `bridge_lean_run` 8.4%, `t1_run`, the event update |
| 6.9% | picture and present |
| 6.8% | Tier 1: the compiled functions 5.4%, their access helpers 1.4% |
| 9.9% | other |

Tier 1's own code is about 7% of what Pitfall's CPU does. What is in
`bridge_lean_run`'s 8.4% for some 50 runs a frame is not looked at (wait
loops are a candidate). JM2's and SMW's profile builds stop at start (the
sample buffer leaves no room beside Tier 1), so there is no such table
for them.

### The dispatcher and the code outside Tier 1 (Pitfall, 2026-12-14)

The same build with `-DN64_JIT_EXITS -DN64_T1_REPORT`, a frame:

| A frame | Runs | Instructions |
|---|---|---|
| Tier 1 | 51 | 4,030 |
| JIT blocks | about 94 | about 430 (4.6 a block) |
| Interpreted, lean loop + big loop | 17 + 16 | 33 |
| Settles (the event worked out again) | 46 | |

`bridge_lean_run`'s 8.4% of the samples has no hot line: they are spread
over the function, most at the Tier 1 and JIT run calls and the tests
before them (`interp_bridge.c` 3594, 3569, 3609, 3555; `t1_bind.inc` 233).
So it is the cost of one pass of the loop, about 160 times a frame, each
after other code has run (probably cache misses; not measured). Two thirds
of the passes are for the tenth of the instructions that are outside
Tier 1, in blocks of 4 to 5 instructions.

The profile's "65816 outside Tier 1 and the bus" group, split:

| Share of samples | |
|---|---|
| 9.5% | the bus: memory and register access functions (Tier 1 calls these too) |
| 4.8% | JIT-made code |
| 4.8% | other bridge and SNES runtime (clock, beam, DMA, HDMA) |
| 3.6% | the interpreter (`_interp_run_core` 2.5%) |
| 0.5% | the JIT's translator and lookups |

What the lean loop interprets is one interrupt handler's entry a frame
(17 instructions: the draft interprets a handler's instructions, which keep
time), and the big loop takes RTI and RTS there (`[lean-break-op]` 40, 60).

## Files

- `tools/n64/t1/t1c.h`, `t1c.c`: the emitter.
- `tools/n64/t1/t1prog.h`, `t1prog.c`: the whole-program builder, inlining
  and layout.
- `tools/n64/t1/t1opt.h`, `t1opt.c`: the region-level passes.
- `tools/n64/t1/p_test.c`, `o_test.c`: the program and IR-level tests.
- `tools/n64/t1/cache_sim.c`: the code cache simulation.
- `tools/n64/coverage/routines.py`: the routine count from a coverage record.
- `tools/n64/t1/t1_abi.h`: the host ABI (`T1Cpu`, and the register, memory,
  event and call-record macros).
- `tools/n64/t1/c_test.c`, `build.sh`: the test.
- `tools/n64/t1/t1gen.c`, `t1src.inc`: the build-time generator, with the
  left-out code's second file (and the
  ROM, coverage and facts loading p_test shares).
- `runner/src/snes/t1_bind.inc`: the N64 binding.
- `n64/tier1_order.ld`: Tier 1's sections in whole 16 KB blocks, after the
  pinned code.

Generated C from game code stays out of the repository.

## Tier 1 on main: keeping the clock (design, 2026-12-17)

Owner direction 2026-12-16 ([BACKPORT.md](BACKPORT.md)): Tier 1 on `main`,
which keeps the SNES's clock. Brought over as it is on the draft (no
clock); `t1_bind.inc` refuses to build without the draft until this is
done.

**What `main` charges** (the lean loop's interpreter step,
`interp_bridge.c`; translated code gives the same): an instruction costs
the speed of each of its bus accesses (`bridge_region_speed`: fetched
bytes, data, pointers, stack) plus 6 for each cycle the opcode's count
has beyond its accesses; the master clock moves by that after the
instruction, and the event is looked at after every instruction
(`g_master_cycles >= s_lean_event`). C bus functions see the clock as it
was at the instruction's start; translated code brings the clock up to
date (`jit_syncout_body`) before each C bus function, zeroes
`s_interp_bus_master`, and after the call adds what the function put there
and takes the time left again (DMA moves the clock, a register write can
move the event).

With the cycle count at least the access count (true of every opcode's
count), an instruction's clocks are

    6 x cycles + the sum over its accesses of (speed - 6).

Tier 1's lifter already has the cycle count, equal to `interp816`'s
(c_test). So the timed C needs only each access's surcharge over 6:

- fetched bytes: the code's own addresses, known when the C is made; the
  speed of ROM in banks $80-$FF depends on MEMSEL at run time, so the
  surcharge is read from one variable;
- WRAM accesses the lifter proved: 2 each;
- ROM accesses the lifter proved: as fetched bytes;
- general accesses: what the C bus function put on `s_interp_bus_master`.

**The binding.** Time left before the event (`left`, as the JIT's JR) is
taken at entry. Each instruction subtracts its clocks at its end and
leaves if none is left (how 4, the instruction's end), which is where the
interpreter would take the event: no block bounds are needed, at a
subtract and a branch an instruction. Before a general access the clock is
written out as the JIT's `jit_syncout_body` does, and taken again after.
Leaving writes it out. In the draft (`notime`) none of this is emitted.

**Checks.** p_test's reference gains the master clock (the host's region
speeds, MEMSEL both ways) and compares it at every exit and before every
general access; plants for a missing surcharge, a stale clock at a general
access and a missing per-instruction test. On the N64: the JIT's torture
ROM through Tier 1 (its coverage made by the explorer), then state hashes
on the three games against `main` without Tier 1, then speed.

### Built and checked (2026-12-17)

- **Emitter** (`g_t1c_master`, t1gen with `T1_MASTER=1`, which the
  Makefile on `main` always passes): `t1_mc` sums an instruction's
  price (6 x its cycles; each data access's `T1_SUR`, 2 for proved WRAM;
  each fetched byte's, the lifter keeping each instruction's length in
  `insn_pc` bits 24-27); `t1_left` falls by it at the instruction's end
  and at a finished instruction's exit, and the C leaves there (how 4)
  when it is gone. Every access is kept (`g_t1o_timed`: no ROM folding, no
  load reused, no store forwarded). A backward exit asks the progress rule
  once, however many ways on it tries (it could ask twice before).
- **Binding** (`t1_bind.inc`): `t1_left` 64 bits, as JR; taken at
  `t1_run`'s entry, the clock written out after, and around every C bus
  function written out and taken again; plain accesses set the open-bus
  latch. A first cut clamped `t1_left` to 32 bits: when a bus function
  dropped the event to 0, the clock written out went back, and the sound
  CPU's catch-up never ended.
- **p_test `T1_MASTER=1`**: 200 tests a game, all passes, 0 failures on
  the three games (and without it). Plants 111-115 caught (8, 53, 50, 17,
  29 of 100 SMW tests).
- **On the N64** (ares, `ROMPAGING=1`, the state hashes every 30 frames,
  against the same build without Tier 1): game RAM, sound RAM and S-DSP
  output equal at every frame compared: SMW 72 frames (to 2130), JM2 24
  (to 690), Pitfall 61 (to 1800); SMW with the code cache (`T1CACHE=256`)
  71 (to 2100). JM2 at `T1KEEP=990` has 484 KB left at start and stops
  without a word, and SMW with the code cache did too: `T1KEEP` is 950 on
  `main`.

### Speed on main (2026-12-17)

ares, console timing, `ROMPAGING=1`, `T1KEEP=950`, medians of 60-frame
windows over the frames all three builds reached, against `main` with the
backport's groups 1 and 2 at their defaults and no Tier 1:

| | frames | run, no Tier 1 | Tier 1, no code cache | Tier 1, `T1CACHE=256` |
|---|---|---|---|---|
| SMW | 540-2820 | 39.43 ms | 32.99 (-16.3%) | 42.77 (+8.5%) |
| JM2 | 540-2580 | 17.88 ms | 17.01 (-4.9%) | 16.95 (-5.2%) |
| Pitfall | 540-1500 | 23.42 ms | 22.99 (-1.8%) | 25.30 (+8.0%) |

Whole frame without the code cache: SMW 48.84 -> 42.44 ms (-13.1%), JM2
31.21 -> 30.34 (-2.8%), Pitfall 31.43 -> 30.67 (-2.4%). The code cache is
slower on SMW and Pitfall here (units come and go every frame). On the
draft, with a function a unit, it measured SMW -2.2% and Pitfall +4.0%
(commit 52daa30): see "Why the code cache is slower on main" below. Whether Tier 1 becomes `main`'s default, and with or without the
cache, is an owner decision (TODO.md, section 2).

### Why the code cache is slower on main (2026-12-18)

ares, console timing, the cov3 records, `ROMPAGING=1`, medians of 60-frame
windows from frame 480 over the frames both runs reached; `N64_T1_REPORT`
builds for the counts (a function a load unit, `T1UNIT=1`).

What main asks of the cache. `T1KEEP=950` keeps 31 of SMW's 1,041
functions (the draft at 990: 145) and 27 of Pitfall's 431; the rest,
packed, is 4.4 MB of VR4300 code for SMW (the draft's left-out code: 1.8
MB, without the clock's work and at 990).

Two costs, from the counts (SMW, 256 KB, a 60-frame window):
- Churn: about 1,000 units loaded and as many dropped, and 6,000 to 16,000
  keys asked while their unit was away (run by the JIT meanwhile).
- Leaving: a unit cannot reach a function in another unit, nor kept code a
  left-out one; each such transfer leaves to the lean loop. About 11,000
  Tier 1 runs, half of them of 1 to 4 instructions.

A larger cache, run stage (ms):

| | no cache | 256 KB | 512 KB | 1 MB |
|---|---|---|---|---|
| SMW | 33.91 | 43.20 | 38.47 | stops at start |
| Pitfall | 22.89 | 25.16 | 22.77 | 22.68 |

**Far calls** (`T1FAR=1`, a trial, off): a call or jump to a function not
written beside the caller looks it up (`t1_far`: the memo, the kept table,
the cache) and calls it if it is in RAM; if not, the transfer leaves as
before. It never starts a load: a load drops the units it overwrites, and
one may be running further up. At 256 KB: SMW 43.20 -> 41.02 ms, Pitfall
25.16 -> 24.14; SMW's runs a window about 14,000 -> 7,000, those of 1 to 4
instructions 7,000 -> 2,000-2,700; about 40% of far calls find their unit
away. Not yet checked for state.

**Keeping more in RAM** (`T1OOL=1`, general accesses through one shared
copy of the fast path, which makes the code smaller): with it,
`T1KEEP=990` starts on all three games (RAM left at start: SMW 836 KB,
JM2 660, Pitfall 1,140; JM2 without `T1OOL` had 484 and stopped). No
cache:

| Run stage (ms) | `T1KEEP=950` (default) | `T1OOL=1` at 950 | `T1OOL=1 T1KEEP=990` |
|---|---|---|---|
| SMW | 33.94 | 35.13 | 27.62 (-18.6%) |
| JM2 | 17.49 | 17.76 | 17.26 (-1.3%) |
| Pitfall | 22.89 | 22.62 | 21.62 (-5.5%) |

SMW's whole frame 43.42 -> 37.10 ms. With the draft's arrangement on top
(`T1COLD=1 T1CACHE=256 T1FAR=1`): Pitfall 20.96 ms (-8.4%); SMW stops at
start (788 KB left, and the JIT takes about 540 KB in the first frames);
JM2's cache did not get its memory and stayed off (17.46 ms).

State (`N64_STATE_HASH_PERIOD=30`, game RAM, sound RAM and S-DSP output,
against the same build with `TIER1=0 ROMPAGING=1`): `T1OOL=1 T1KEEP=990`
equal at every frame compared, SMW 248 frames (to 7410), JM2 250 (to
7470), Pitfall 192 (to 5730); Pitfall with `T1COLD=1 T1CACHE=256 T1FAR=1`
as well, 192 (to 5730).

**Room for the cache** (2026-12-18): the two stacks 256 -> 64 KB each
(`STACKKB`; at most 9 KB deep measured) and the three differential traces
removed (72 KB): RAM left at start SMW 836 -> 1,220 KB, JM2 660 -> 1,044,
Pitfall 1,140 -> 1,588. The run stage without the cache, before -> after,
frames 480 to about 7,500: SMW 28.25 -> 28.25 ms, JM2 17.48 -> 17.50,
Pitfall 22.57 -> 22.80 (+1.0%); the whole frame +0.7%, +0.9%, +1.3% (the
data moved; not looked into). With `T1OOL=1 T1KEEP=990` and the smaller
stacks, the cache (`T1COLD=1 T1CACHE=256 T1FAR=1`) now starts on all three
games (at frame 300 SMW has 324 KB left, JM2 120). Against the same build
without it, frames 480 to about 7,200:

| Run stage (ms) | no cache | 256 KB cache, far calls |
|---|---|---|
| SMW | 28.22 | 27.33 (-3.2%; whole frame -1.5%) |
| JM2 | 17.43 | 17.67 (+1.4%; whole frame -0.8%) |
| Pitfall | 22.80 | 21.17 (-7.1%; whole frame -5.9%) |

State with the cache, against the same reference: equal at every frame
compared, SMW 236 frames (to 7050), JM2 209 (to 6240). Owner decision
2026-12-18: this is `main`'s default (`T1OOL=1 T1KEEP=990 T1COLD=1
T1CACHE=256 T1FAR=1`, `STACKKB=64`).

### The coverage record made by the build (2026-12-17)

Owner direction 2026-12-17: when no record is given (`T1COV`), the build
makes it. For a cartridge Tier 1 takes (plain LoROM without a coprocessor:
`n64/tools/t1_romid.py`, the check t1gen makes), `make` builds the
coverage explorer from the runner's cores into the build directory, runs
it once for `T1COVSECS` seconds (default 900) and keeps the record in
`T1COVCACHE` (default `~/.cache/superduperfx/coverage`) under the first 16
digits of the ROM's SHA-1: outside the repository, since it is made from
the ROM, and outside the build directory, so `make clean` keeps it. A
record already there is used. Other cartridges get no record, and
`TIER1` is then 0. Checked on SMW with 30 s (16,110 keys; the 900 s
record has 30,300).
