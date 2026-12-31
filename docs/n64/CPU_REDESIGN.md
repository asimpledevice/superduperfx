# The 65816 core, translator first: a plan

2026-12-01. Owner direction: the execution core came from a project that
interpreted; we now translate. Redesign it for that, in steps. Companion:
[PRETRANSLATE.md](PRETRANSLATE.md) (translating on the host during
recompilation). Background: [HARDWARE_MAP.md](HARDWARE_MAP.md), and "The
loop between blocks" in [WORKLOG_2026-11.md](WORKLOG_2026-11.md) (the old TODO).

Nothing here is built. Each step states how it is proved and what would
make us stop.

**Removed 2026-12-31** (owner decision). The branch `tier1-jit-ref`, at `385aa17`, has
the JIT; paths and options named here are that branch's. The rest of this file is history.

Status (2026-12-30): the default build no longer uses this translator. The 65816
runs on the compact interpreter ([CODE_SIZE.md](CODE_SIZE.md), section 4); the JIT
described here was kept for reference (`COMPACT=0 TIER1=0`). Of the options named
below, `BEAMSPARSE`, `PORTKEEP` and `SPCPORT` are plain code now
([BUILD_OPTIONS.md](BUILD_OPTIONS.md)).

Status (2026-12-13): that line was true on 2026-12-01 only. Built and on by
default in `n64/Makefile` (0 selects each reference): step 1a (`JITCHAIN`,
`JITBACK`), 1b (`JITLINE`, `JITBT=2`), step 2's first pieces (`BEAMSPARSE`,
`PORTKEEP`, `JITIOKEEP`), step 3 (`JITDENSE`, `JITREG`), step 4 (`JITNZ`,
`JITDEAD`), the code ring (`JITRING`), step 8b/8c (`SPCPORT`), and since
2026-12-04 `JIT816`, `SPCDBT`. Built and off: step 10 (idle passes) and
step 11 (`SPCHLE`, a trial; removed 2026-12-30). Removed: 8a (lazy sample edges). Not built:
indirect-jump chaining (1a), step 2's lazy timed reads and timeline,
steps 5 to 7, the cost batching. Each section below keeps the state on
the day it was written.

## 1. Why

Measured 2026-12-01 (ares; Joe & Mac 2 unless said):

- The 65816's own work is small: about 4,000 instructions a frame in play.
- Around it: the lean loop 3.7 ms a frame for 789 block trips (4.7 us a
  trip), translated blocks 7 ms, the big loop 0.8 ms (4.2 ms in Super
  Mario World).
- About a third of the CPU phase is instruction-cache misses (13,759 a
  frame, 7.6 ms; Super Mario World 24,210, 13.4 ms). `bridge_lean_run` and
  the blocks evict each other 1,700 times a frame.
- A translated instruction is about 21 words, 4 of them a time test after
  every instruction; Pitfall's translated set is 254 KB against a 16 KB
  cache.

The structure that produces this: the interpreter's loop is the host and a
block is called like one large instruction. Every block end returns to C;
time, events and waits are found out by that loop at run time.

## 2. Starting point: keep the translator, replace what is around it

Not from scratch. What exists and is proved stays:

- `jit816.inc`'s instruction selection: 239 of 256 opcodes, every address
  mode, checked by the torture test (random programs, interpreter against
  translator, WRAM hash every second frame, cycle-exact by the frame
  deadline).
- The interpreter (`interp816`), as the reference and as the fallback for
  what is not translated.
- The devices (PPU, DMA, APU) and their register handlers.
- The exactness harness: state hashes, `[ppumem]`, S-DSP marks, the
  torture test.

What is replaced, piece by piece: who owns the loop, how time and events
are kept, how a register access is emitted, how a wait is recognised, where
the 65816's state lives, and how code is laid out.

The reference path (interpreter in its present loop, `JIT816=0`) stays
selectable at build time through every step.

## 3. The contract

What must stay the same as the reference, exactly:

1. Every value a timed read returns (blank and interrupt flags, beam
   counters, sound ports, pad data), which means the clock at each such
   read.
2. The order and the clock of every register write and DMA.
3. The instruction boundary at which each interrupt is taken.
4. WRAM, save RAM, video memory and sound output, at every frame end.

What may differ: everything between those points. How often C is entered,
when the beam's internal position is walked, where state is kept, how a
wait is passed.

## 4. Target structure

| Part | Today | Target |
|---|---|---|
| Who runs | `_interp_run_core` and `bridge_lean_run` call a block and get it back | A dispatcher in generated code; blocks jump to blocks; C is entered for an event, an untranslated instruction, a missing block |
| Time | Master clock in an FPU register; a time-left register tested after every instruction; the event time "dropped" by any register access | One clock, one deadline. A block subtracts its cost and tests once where it can prove the bound; the deadline is recomputed only by accesses that can move it |
| Events | Found by a settle step: refresh, beam walk, SPC flush, then the minimum of four things | A small timeline of next times (beam event, interrupt, HDMA line, pad timer, SPC threshold, frame end); the deadline is its minimum |
| Devices | Beam walked before any access outside RAM and ROM | Lazy: a timed read computes its value from the clock; the beam is walked only when one of its events is due |
| Register access | A shared read or store routine finds the page is not plain memory and calls the generic bus | Decided when the block is made: the register's own handler for a constant address, a run-time test only for computed addresses |
| Waits | Learned at run time: state ring, epochs, lap replay, port-poll replay | Recognised from the block's shape where possible and emitted as "advance to the deadline"; the learned machinery stays behind it |
| State | A, X, Y in integer registers; S, D, DB, PB, P, N/Z, C, V, clock in FPU registers | The same set, re-measured: which of them a chain keeps in integer registers is decided by counting moves, not assumed |
| Code layout | Blocks in arrival order; exits beside the work; dispatcher and loop at whatever address the engine's layout gives | Hot paths contiguous, rare exits out of line, fixed cache positions for the dispatcher and helpers |
| SPC700 | Its own translator with its own block cache, linking and time-keeping | The same core, second front end, once the 65816's has settled |

## 5. The duties that must not be lost

From a read of the present loop (2026-12-01). Each is a line a step below
must account for.

- **Time:** clocks per bus transfer by region speed, 6 per internal cycle;
  the coprocessor clock is the instruction-start clock; 40 clocks of
  refresh per line crossed, shared with compiled code's count; the beam
  walk stops one clock past an interrupt latch.
- **Interrupts:** the beam latches an IRQ at the comparator; it is sampled
  between instructions with I clear; delivery is by the frame driver, which
  pushes the frame and runs the handler until RTI (never on the stack
  mark: handlers switch stacks). NMI at frame start when enabled; the
  blank flag set at line 225 and cleared at 0. WAI yields.
- **Pad and HDMA:** auto-read at line 225 with a 4224-clock busy timer;
  HDMA at column 1024 of visible lines, initialised at line 0.
- **Waits:** the quiescent detector (64 states, three epochs), the wait
  replay (refused for coprocessors and HDMA to the WRAM port), the
  port-poll replay, declared idle polls, the stable-poll and pad-wait
  detectors.
- **SPC:** pending clocks flushed at a threshold, before every sound-port
  access, on every exit, before a quiescent yield; advanced again after a
  port write; 16-bit port accesses as one word, high byte first.
- **Entries:** run to a return above a stack mark; run an interrupt
  handler to RTI; run until quiescent; resume a task; scheduler runs with
  no stack mark; calls into compiled C bodies and back ("bounces"),
  including non-local returns and deadline unwinds.
- **Frame:** NMI, slices to the frame end measured from the beam's next
  line 225, IRQs, park, walk the beam to the boundary, flush the SPC
  before the frame counter moves.
- **Rules learned the hard way:** DMA's time is charged before the
  transfer; a beam exactly on the match column has not latched; rollback
  saves and restores bridge state including the deadline.

## 6. Steps

Each step: a build option with the previous behaviour as its reference;
the torture test and state hashes on the three games; frame times on plain
builds; no game slower.

### Step 0. Make the tests cover what the steps touch

The torture test does not cover register accesses from translated code,
interrupts inside a run of blocks, or waits. Add:

- a register case generator: every row of HARDWARE_MAP sections 3 to 5,
  read and written from translated code at random clocks, compared with
  the interpreter (values, clocks, order);
- interrupt cases: IRQ at a random column and line with the handler
  writing WRAM, so a boundary off by one instruction changes the hash;
- wait cases: loops on the blank flag, on a WRAM byte an interrupt
  changes, on a sound port.

*Proved by:* each new case failing when a deliberate error is planted
(late event test, swapped write order).

*Done so far (2026-12-01):* `jit816_torture.py --io` and
`TORTURE_IO=1 jit816_torture.sh`: the multiplier and divider, the WRAM
port, VRAM, CGRAM and OAM through their ports, sound ports, timed reads
(blank and interrupt flags, the latched counters, pad data), general DMA
of random shapes, NMI and a line IRQ with handlers that hash the address
they interrupted, and waits on the blank flag and on the NMI's counter.
`[ppumem]` is compared as well as WRAM; `REF_FLAGS` compares two
translator builds. Seed 3: interpreter against translator with DMABULK=1,
1,312 lines the same. Planted errors (`PLANT=n`, `-DSNESRECOMP_PLANT=n`, never in a real
build): 1 the blank flag 16 dots late, caught (997 of 1,312 lines differ);
2 one word in 128 of a DMA to VRAM wrong, caught (638); 5 a latched IRQ
taken a block late half the time, caught (683). Plants 3 and 4 (the lean
loop's entry check for `inIrq`, and `inIrq` cutting the settle's next
event short) pass: with `N64_TORTURE_COUNTS` the ROM's handlers are seen
to take one NMI and one IRQ a frame with changing hashes, so those two
checks are redundant beside the one before each block, which is the one
chaining has to keep. Not done: more seeds, and the write-only latches
(window, colour math, mode registers), which have nothing to read back.

### Step 1. Blocks chain; C is the exception

**Status (2026-12-01).** This step has two parts, and only the first is
built:

- **1a. Chaining.** Blocks jump to the next block without going through
  C. Forward exits: built, `JITCHAIN`, **on by default by owner decision
  of 2026-12-01**. Backward exits under the lean loop's progress rule:
  built, `JITBACK`, off until the game state hashes pass (torture `--io`
  seeds 3 and 7 pass). (Default on since later on 2026-12-01, below.) Indirect calls and jumps (`JSR (a,X)`, `JMP (a)`,
  `JMP (a,X)`, `JML [a]`): queued next, as their own option.
- **1b. The block-level time test.** Built in three parts: the refresh
  pause is not an event for translated code (`JITLINE`); each instruction
  carries a bound, the dearest cost of the run of untested instructions
  from it to the next one that tests the time, and a block is entered
  only with more time than that left (`JITBT`); instructions that cannot
  reach C drop their own test (`JITBT=2`). **On by default by owner
  decision of 2026-12-03**, as the proper structure and not on its
  timings: in plain builds on the committed layout Joe & Mac 2 gains
  0.3 to 0.5 ms a frame, Super Mario World loses 0.2, Pitfall 0.2 in
  play and 0.7 later, and Pitfall's loading 5 to 14. Each instruction
  still pays its cost subtraction and its count; batching those is next.
  The notes below are the design as it was written before the build.
  (Parked by the owner on 2026-12-01, taken up on 2026-12-02.) Design notes: (1) it needs refresh not to be an event first, because a
  block's bound is of the order of a scanline and a refresh falls every
  line; refresh is a function of the clock and can be applied wherever
  the clock is observed. (2) With that, the events needing an exact
  instruction are a handful a frame (NMI, IRQ, frame end, pad window), so
  a failed entry test can hand those instructions to the interpreter; no
  second copy of each block. (3) The count and the cost can move to the
  exits before the test is removed, which is exact by construction. (4) A
  register access that moves the next event must re-test. (5) Plant a
  too-small bound and see the torture test's interrupt cases fail first.

**Later the same day:** `JITBACK=1` and `JITIOKEEP=1` (step 2's register
accesses that cannot move an event) are defaults too, by owner decision,
with a layout trained on chaining builds (`n64/icache_order.ld`). Exact
with all of them: torture `--io` seeds 3 and 7 on the ROM whose programs
move the IRQ (the planted error, every register taken as quiet, fails);
Joe & Mac 2, Super Mario World and Pitfall states, S-DSP marks and video
memory against the earlier defaults. Plain builds, ms a frame, the earlier
defaults and layout against chaining, backward chaining and the refresh
call with the new layout (JITIOKEEP not in these timings):

| | before | now |
|---|---|---|
| Joe & Mac 2 | 34.02 | 31.99 |
| Super Mario World | 45.90 | 45.88 |
| Pitfall play (840-1680) | 33.04 | 32.36 |
| Pitfall later play (2160-4000) | 43.50 | 42.52 |
| Pitfall loading (660, 720) | 217, 225 | 221, 221 |
| Pitfall loading (1860, 1920) | 211, 249 | 215, 251 |

The loading scenes are 0.7% slower summed, from the layout (the same
with chaining off); accepted by the owner as immaterial at 200 ms a
frame, which later work is aimed at. `JITSOFT` stayed off (its torture run
predated the stronger ROM) and was removed on 2026-12-12 as unused.

The census (`n64/tools/jit816_census.py`) on the torture ROM showed it
chains 23 times a frame against 439 in Joe & Mac 2: its programs reach a
register so often that most blocks end there. For chaining the games'
hashes are the stronger evidence until the generator has longer
register-free stretches with loops and calls.

Known when the default changed: chaining is exact on Joe & Mac 2 and the
torture ROM; Pitfall and Super Mario World state hashes with it were
still running. With the layout of that day, Pitfall was level to slightly
slower with chaining (table below); a layout trained on chaining builds
was being confirmed.

- A block's end jumps to the next block's code when it is known (direct
  branch, fall through), through a patched link as the SPC translator
  does; unknown targets (returns, computed jumps) go through a small
  lookup in generated code.
- The time test moves from every instruction to the points where it is
  needed for exactness. A block carries an upper bound on its clocks
  (fixed costs are known when it is made; an access is at most 12). A link
  is taken only when the time left exceeds the next block's bound;
  otherwise the present per-instruction form of the block runs, so the
  event is still taken at the exact instruction.
- The interrupt sample between instructions becomes part of the deadline:
  an IRQ latch is a timeline entry, so a block that could not see `inIrq`
  change is cut by time, not by a flag.
- `bridge_lean_run` remains as the slow path and the reference
  (`JITCHAIN=0`).

*Built, first form (2026-12-01, `JITCHAIN=1`, off by default; on by
default later that day, above):* the
shared exit code, after it has set the pc, the last-instruction record and
the bus latch as it always did, looks the next block up in a small
direct-mapped table (`s_jit_chain`, filled by `jit816_run` as it enters
blocks) and jumps to it when: the exit is a branch out or the block's end
(not the event), the target is forward of the instruction left, time is
left, the step cap is not near, the key (widths, direct page's low byte,
pc) matches, the page is mapped where the block was made from, and not
decimal mode with ADC/SBC. Backward exits and events go to
`bridge_lean_run` as before. Not yet the block-level time test of the
plan: the per-instruction test is still there.

Joe & Mac 2: exact against the reference (42 states, 19 S-DSP marks, 42
`[ppumem]`); the `--io` torture ROM, seed 3, passes. A second of play:
about 26,000 exits chained; not chained: the event 7,600, a backward
branch 6,400, time due 500, no table entry 700-2,600 (6,900-18,400 with 64
slots), cap/page/decimal 0. Frame, plain builds: 35.35 ms without, 35.00
with 64 slots, 34.31 with 256 (the default), 34.52 with 512; one function
(`jit816_flush`, which emits the shared routines) is 188 bytes over its
layout slot in these builds, so the comparison is not clean. Lean loop,
instrumented: 3.7 -> 2.2-3.0 ms a frame; what is left is about 420 trips a
frame at 5-7 us, mostly event exits (step 2's subject). Other games, same day (256 slots, plain builds, one run each):

| | without | chaining |
|---|---|---|
| Joe & Mac 2 | 35.35 ms | 34.31 |
| Pitfall play (840-1680) | 34.20 | 34.38 |
| Pitfall later play (2160-4000) | 45.28 | 46.09 |
| Pitfall loading (660, 720) | 222, 227 | 226, 238 |
| Super Mario World, seed build, 768 KB | 47.72 | 49.14 |

Torture: `--io` seeds 3 and 7 and plain seed 11 pass with chaining.

So it is exact wherever it has been checked, a gain in one game and
level-to-worse in two, with every chaining build carrying five functions
off their layout positions. It stays off by default: by the rule, the
Pitfall and seed-build numbers have to be explained (layout, the table's
data-cache lines, or the extra instructions on exits that do not chain)
before it can be on. Next: a layout made for the chaining build so the
comparison is clean; then backward exits under the lean loop's own rule
(`bridge_lean_back_ok`).

*Expected:* the 789 trips a frame and their 1,700 misses in Joe & Mac 2;
4 words fewer per instruction in the common form. *Stop if:* the bound
makes most links fail (measure the share of block entries that take the
slow form; above a quarter means the bound needs to be per path, not per
block).

### Step 2. One timeline: master clocks, slices, events

**The stopwatch is the console's master clock** (owner question,
2026-12-01), not the CPU's. It is the 21.48 MHz crystal everything divides
down from, and it never pauses. What pauses is the CPU: during a refresh
(40 clocks a line), a DMA (8 clocks a byte) or an HDMA transfer the master
clock runs on and the CPU executes nothing. `g_master_cycles` (an FPU
register in translated code) is that clock: an instruction adds its bus
and internal cycles to it, a refresh adds 40, a DMA its length. So "the
CPU was paused" is already a number of master clocks added with no
instruction run, and the beam, the interrupt comparators and the frame
are all read off the same count. A count of CPU cycles would be the wrong
stopwatch for exactly the reason raised: it stops when the CPU does.
(Gap, in HARDWARE_MAP: HDMA's pause is not added today. The sound CPU has
its own crystal and is tied to this clock by a fixed ratio.)

**A slice is the unit of work:** the stretch of CPU execution from now to
the next event, in master clocks. Translated code is given one number, the
slice's length, counts it down, and comes back to C only when it runs out.

**An event** is only something that can interrupt the CPU or that it would
otherwise have to be told about. The list is short:

| Event | When |
|---|---|
| NMI | the start of line 225 (delivered by the frame driver at the frame's end today) |
| IRQ latch | the line and column the game programmed |
| the frame's end | the driver's deadline |
| the SPC's catch-up | when its pending time reaches the threshold |
| the pad read's window | lines 225-228, while its timer and an IRQ can interact |
| HDMA | each visible line, only when the beam runs it (not on the N64 host) |

Everything else the CPU learns by reading a register, and a register
access brings the device up to date first. Those are not events.

**The timeline** is the one place that holds "now" and each source's next
time, and the slice ends at the earliest. What is built around it:

- Who may change an event's time: the handlers of class X registers
  (interrupt enable, the timer targets, DMA and HDMA enable) and the
  devices themselves when they fire. An access that cannot move an event
  leaves the slice alone. Today any access outside RAM and ROM drops the
  event time and it is rebuilt (`BRIDGE_LEAN_EVENT_RESET`,
  `bridge_beam_catchup`); PORTKEEP below is the first case of not doing so.
- Stolen time inside a slice: refresh is regular (40 clocks for every 1,364
  clocks of CPU work, on a counter of its own, not the beam's), so a
  slice's length can be given in clocks of CPU work with the refresh
  charges folded in, and refresh stops being a stop. DMA is charged in one
  step at its start, as now.
- Timed reads as functions of the clock: the blank and interrupt flags
  with their clear-on-read, the beam counters and their latch. The beam's
  position is walked when one of its events is due, at a register access
  and at the frame's end.

*Proved by:* Step 0's register cases; the lazy values compared with the
walked beam on every timed read in a check build
(`SNESRECOMP_LAZY_DEVICE_CHECK`). *Risk:* the beam walk has side effects
at fixed positions (HDMA, pad read, blank flag); each must be a timeline
entry before the walk can be skipped.

*Built, first piece (2026-12-01, `BEAMSPARSE=1`, off by default; default
on the same day, below):* what
the stops are, from `[lean-settle]` in Joe & Mac 2: of about 175 a frame,
105 are the beam's "next event" and 65 a refresh charge for a new line.
The beam's next event was the next half line (column 1024 of a visible
line, then the line's end) whether or not anything happens there: the
column for HDMA the beam runs itself, the split for the pad read's timer.
With `hdmaBeamOff` and the timer idle, `SNESRECOMP_BEAM_SPARSE_EVENTS=1`
gives the start of line 225, or the IRQ latch if sooner; lines 225-228 keep
the old stops. The walk itself is unchanged.

Exact: `--io` torture seed 7; Joe & Mac 2 (22 states, 10 marks, 22
`[ppumem]`) and Super Mario World (28, 13, 28) against the reference.
Plain builds, every function at its layout position, ms a frame, against
the build with the new lookup hash:

| | without | BEAMSPARSE=1 |
|---|---|---|
| Joe & Mac 2 | 35.35 | 33.99 |
| Super Mario World | 46.20 | 45.90 |
| Pitfall play (840-1680) | 34.11 | 33.07 |
| Pitfall later play (2160-4000) | 45.28 (old hash) | 43.52 |
| Pitfall loading (660, 720) | 222, 229 | 227, 235 |

Play gains 0.3 to 1.8 ms; Pitfall's first loading scene is 2-3% slower,
outside the +-2 ms those two samples have shown across five other builds.
Not explained yet (the replay of port polls uses the beam's next event as
a bound; that is the first place to look), so it stays off by default.
(Pitfall's second loading scene, frames 1860 and 1920, went 259/308 ->
221/260 with the lookup hash alone: its gain, not this change's.)

*The loading scene, explained and fixed (same day, `PORTKEEP=1`, off by
default; default on the same day, below).* Profiled, frames 600-780, both builds: the same port reads,
writes and SPC catch-ups to the unit; beam stops 5,900 a second -> 47; wait
replay 41.8 -> 43.2 ms, lean loop 16.5 -> 17.3. A replayed step that reads
a sound port walks the beam (`bridge_beam_catchup`), which drops the cached
next event, and the step's `bridge_beam_after_step` works it out again,
about 9,300 times a frame; the sparse form is a few tests and a multiply
dearer than the old. A port read does nothing to the event and the walk to
now has not passed it: `SNESRECOMP_PORT_REPLAY_KEEP_EVENT=1` keeps it.

With `DMABULK=1 BEAMSPARSE=1 PORTKEEP=1`, ms a frame, plain builds, every
function at its layout position:

| | before | both |
|---|---|---|
| Joe & Mac 2 | 35.35 | 34.02 |
| Super Mario World | 46.20 | 45.90 |
| Pitfall play (840-1680) | 34.11 | 33.04 |
| Pitfall later play (2160-4000) | 45.28 (old hash) | 43.50 |
| Pitfall loading (660, 720) | 222, 229 | 217, 225 |
| Pitfall loading (1860, 1920) | 217, - | 211, 249 |

Exact with all three on: `--io` torture seeds 3 and 7; Joe & Mac 2 (42
states, 19 marks, 42 `[ppumem]`), Super Mario World (19, 9, 19), Pitfall
(121 states, 58 marks; no `[ppumem]` reference for it). No scene slower.

**Defaults, owner decision 2026-12-01:** `DMABULK=1`, `BEAMSPARSE=1` and
`PORTKEEP=1` are the Makefile's defaults; 0 selects each reference. (The
torture test's reference build is `JIT816=0 DMABULK=0`; without the JIT
the other two are off anyway.) Not yet on the owner's hardware.

Next in this step: the refresh charge, the other stop a line, applied
where translated code tests the clock; then chaining again on top, since
fewer event exits leave more exits chainable.

### Step 3. Register accesses decided when the block is made

- For a constant address the translator emits by class: L a call to that
  register's handler (or the store itself for plain latches), no bus
  decode, no beam; C the arithmetic; T the lazy read of step 2; X the
  handler and a deadline recompute; B (DMA start) as today.
- Computed addresses keep the run-time page test, then the same table.
- The table is HARDWARE_MAP's class column as data, one row a register,
  shared with the pre-translator.

*Expected:* small in the three games (registers and DMA are 1.1 to 1.6 ms
after bulk DMA), larger where a game writes registers per line. Do it
after step 2 because it falls out of it, not for its own gain.

### Step 4. Where the state lives

- Count, per chained path, the moves between FPU and integer registers
  for S, D, DB, flags and the clock. Move to integer registers only what
  the count justifies; the VR4300 has the registers but every one kept
  must be saved around C calls.
- Lazy flags: a chain knows which flags its successor reads before it
  writes them (within the chain), so dead flag work can be left out. This
  is the translator's version of the dead-flag item deferred for compiled
  C.

*Expected:* words per instruction, measured by the existing class
counters (`g_jit816_words`).

### Step 5. Waits by shape

- When a block is made, recognise: a backward branch to itself whose body
  only reads (RAM, a timed register, a sound port) and tests. Emit: if the
  condition cannot change before the deadline, advance the clock by whole
  laps to the deadline (the lap's cost is known); else run the lap.
- "Cannot change before the deadline" comes from step 2: a WRAM byte
  changes only by an interrupt (a timeline entry); a timed register's next
  change is a timeline time; a sound port needs the SPC caught up, as the
  port-poll replay does today.
- The detector, the replay and the port-poll replay stay for loops the
  shapes do not match, and as the reference (`JITWAIT=0`).

*Proved by:* Step 0's wait cases and the three games' hashes; the count of
laps passed must equal the replay's.

### Step 6. Layout for a 16 KB cache

- Blocks are built into traces along taken links; exits that were never
  taken at trace time go to an out-of-line area.
- The dispatcher, the lookup, the read and store helpers and the event
  entry get fixed cache positions that blocks avoid (the avoidance exists
  today for the shared routines only).
- Density: the per-instruction bookkeeping (pc table entry, bus latch,
  open bus) once per straight run. Target stated after step 1's numbers;
  today 21 words.

*Measured by:* misses a frame in run-time code (5,981 in Joe & Mac 2) and
evictions between run-time code and the engine (the icprof report).

### Step 7. The loop shrinks to what is left

With chaining, the timeline and waits by shape in, `bridge_lean_run` and
the hot half of `_interp_run_core` serve only the slow path. Remove what
no build option reaches; keep the reference build whole.

### Step 8. The SPC700: its own timeline first

Order unchanged: this follows the 65816 chaining work (steps 1 and 2),
because it uses the same measurement tools and the same layout retraining.
The notes below are from the owner discussion of 2026-12-01 and replace the
earlier one-paragraph version of this step.

**Where the sound side stands.** The SPC700 runs through its own
translator (`n64/src/spc_dbt.c`); the DSP runs behind it on the RSP. The
translator already chains blocks and keeps time per block. It stops for a
sample edge every 32 SPC cycles, 533 times a frame, and each stop calls
into C. The front end (`dsp_frontend.c`) tracks which sample blocks each
voice reads and is entered about 180 times a frame. In Joe & Mac 2 the
sound side is 9 to 10 ms a frame: about 3.6 ms in translated code (roughly
half of it instruction-cache misses), 2.2 ms in the front end, the rest in
the C calls around them.

**8a. Sample edges are not events.** Same finding as the beam's half-line
stop in step 2. Nothing the SPC can observe changes at an edge: the DSP is
deferred, and the SPC meets it only through register reads and writes and
a few watched memory pages. The edge count is the cycle count divided by
32 and can be computed when something asks. A slice for the SPC ends at
the earliest of:

| Event | Why it needs a stop |
|---|---|
| End of the stretch it was asked to run | the 65816 needs it caught up to a point |
| Next queued port write from the 65816 | must arrive at the right cycle |
| The front end's next sample-block read | only if the SPC writes sound RAM before it |
| End of a DSP batch | the RSP is handed whole batches |

Timer reads, DSP register accesses and writes to watched pages settle the
timeline at the access, as register accesses do on the 65816 side.

Evidence so far: letting the front end lag (`SNESRECOMP_FE_LAG`) saved
0.8 ms; removing the per-edge question alone (`SNESRECOMP_FE_EDGE_FLAG`)
saved nothing. The gain is in not stopping, not in a cheaper stop, which
is what the refresh soft call showed on the 65816 side.

**8b. Layout.** About 2,000 of the 3,300 instruction-cache misses a frame
in translated SPC code are evictions by engine code. The SPC's shared
routines and the C helpers it calls need cache positions that do not
collide with its blocks (found the same way as the `bridge_bus_read_slow`
collision: icprof by colour). Fewer calls into C means fewer evictions.
The SPC runs in one long stretch a frame, so it and the 65816 code mostly
take turns; keep that.

**8c. Density.** The SPC700 is 8-bit with no width modes, so the
narrow-operation notes in section 8 apply without the split accumulator.
The translator is at about 18 words an instruction with nearly half on
time-keeping; 8a shrinks the code as well as the stop count.

**What does not transfer.**

- Pre-translation and translating ahead: the driver is uploaded to sound
  RAM at run time and can be overwritten, so blocks are invalidated on
  writes. The translator does this already; it limits how far ahead
  anything can work.
- Idle skipping: Super Mario World's driver idles about a third of the
  time and that is skipped today. Joe & Mac 2's never idles.

**Expectation.** Roughly 2 to 3 ms of the 10, mostly from 8a, with 8b on
top. Held loosely: the front-end lag was estimated at more than it gave.
(Measured since: 8a costs time. See "Step 8: what was built and measured"
below.)

**Rules.** The per-edge path stays as the reference behind a build option.
Check with the SPC state hashes (`dbpair.sh`; not in the repository) on all three games, and
listen in ares, before any default changes. Porting the SPC onto the
65816's block cache and linker is a later question, and only if 8a to 8c
leave duplicated mechanism worth sharing.

### Step 8: what was built and measured (2026-12-03 and 04)

**8a, lazy sample edges: built, exact, slower. Removed.**
Two forms were built behind a build option (`SPCLAZY`). The code was taken
out again on the owner's decision of 2026-12-04; it is in the history of
the `spc-lazy-edges` branch (commit e6e5b36).

1. Edges run in one C call when a store or an I/O access asks, at the
   run's end, or at a block end past an edge that starts or ends a batch.
2. As 1, and a store asks only at the edge after which the front end has
   a sample to process (`DspFrontEnd.next`) or at a batch edge; a store to
   a watched page runs the edges in its slow path; while a voice is
   untracked a store asks at every edge.

Both match the SPC interpreter (`SPCDBT=0`) on Pitfall, Joe & Mac 2 and
Super Mario World (state lines and audio marks, no differences). In Joe &
Mac 2 form 2 stops about 300 times a frame (217 for stores, 85 for I/O)
against 533.

ares, ms a frame (run + PPU + present), same flags otherwise:

| Game | Per-edge | Form 1 | Form 2 | Per-edge, layout retrained for form 2 | Form 2, same layout |
|---|---|---|---|---|---|
| Super Mario World, play | 46.30 | 47.70 | 47.72 | 45.99 | 46.41 |
| Joe & Mac 2, play | 31.48 | 32.75 | 33.21 | 31.53 | 31.95 |
| Joe & Mac 2, late | 36.51 | 38.17 | 38.28 | 36.45 | 36.76 |
| Pitfall, play | 32.25 | 34.96 | 34.52 | 33.05 | 33.76 |
| Pitfall, later | 42.79 | 44.95 | 45.05 | 42.99 | 43.85 |

On the committed layout most of the loss is two pairs of functions on the
same cache lines (`spc_dbt_settle` with `dsp_fe_run`, `spc_dbt_marks` with
`apu_feBlock`: about 1,050 misses a frame each way in Joe & Mac 2; 11,700
-> 15,300 misses a frame in emulation). With the layout retrained on the
lazy build that goes away, and lazy edges are still 0.3 to 0.9 ms slower.

Why: a per-edge stop is a short stub and a small C function that stay in
the cache; what costs is the front end, which runs as often either way.
The marks the lazy form keeps (after every helper call) cost more than the
stops it removes. The expectation above (2 to 3 ms, mostly from 8a) was
wrong; the evidence already listed there (`SNESRECOMP_FE_EDGE_FLAG` saved
nothing) pointed this way. The retrained layout was not installed.

**Defaults from 2026-12-04 (owner decision).** `SPCDBT`, `JIT816`,
`RSPDSP_STREAM` and `SCENE` are on in `n64/Makefile`: the configuration
every measurement in this document was made in is now the build with no
flags. `0` stays the reference for each (`SPCDBT=0` is the SPC
interpreter, the reference for everything in this step). The per-game
options (`CODECACHE`, since removed, and `ROMPAGING`) are still given per game. The rule
going forward: a proper design becomes the default; one that measures
slower is fixed or removed, not left as an option.

**A fault found on the way (fixed in both modes).** The shared edge
routine used `t3`; `mov dp,dp` with an I/O destination (`mov $F3,dp`)
holds its operand there across the edge test. With an edge due at that
instruction the wrong byte went to the register. The per-edge build seldom
has an edge due there, so its hashes had not shown it; the lazy build did,
in Pitfall (key-on written as 00). The routine now keeps `t3` and `t4`.

**What the checks do and do not show.** Planted errors: an I/O access or
run end seeing the edges a sample late fails on Joe & Mac 2 and Pitfall;
the front end asked for a sample late fails on Pitfall and is not seen on
Joe & Mac 2; a run not ending at a batch's first edge is not seen in any
of the three (that rule is kept from the reference, not shown needed).

**8b/8c, CPU port reads inline (`SPCPORT`, default 1).** In the per-edge
build `apu_cpuRead` and translated code evict each other about 330 times a
frame each way in Joe & Mac 2: the driver polls the ports. A read of
$F4-$F7 at a fixed address is now a two-instruction load from
`Apu.inPorts` (the byte changes only at a queued port write, where a run
already ends), with no edge test and no call.
Checked against the SPC interpreter: Pitfall 70 state lines / 33 audio
marks, Joe & Mac 2 44 / 21, Super Mario World 46 / 22, no differences; a
planted error (the neighbouring port) fails on Joe & Mac 2 and Pitfall.
ares, ms a frame, off -> on: Super Mario World 46.30 -> 46.11; Joe & Mac 2
31.48 -> 31.28, late 36.51 -> 36.34; Pitfall 32.25 -> 32.01, later 42.79
-> 42.54; about 250 fewer instruction-cache misses a frame in Joe & Mac 2.
Default on from 2026-12-04 (a load where a call was; `SPCPORT=0` is the
reference). Not run on hardware.

**Still open in 8b.** The remaining evictions in translated SPC code are
between blocks and the helpers they call. The fix that fits is for the
block buffer to leave out the cache lines of those helpers (their
addresses are known at link time); not built.

### Step 9: why the SPC interpreter still ran (2026-12-04)

With the translator on, the interpreter still executed 155 instructions a
frame in Super Mario World, 130 in Pitfall and 41 in Joe & Mac 2 in play
(`-DSNESRECOMP_SPC_PC_PROFILE` now prints `[spcwhy]`: the interpreter's
instructions by reason and opcode). Reasons, instructions a frame:

| Reason | Super Mario World | Pitfall | Joe & Mac 2 |
|---|---|---|---|
| [dp+X] / [dp]+Y not translated | 11 | 61 | 15 |
| Tail: after one handed-over instruction, on to the next jump | 99 | 33 | 19 |
| Port access through abs+X (`SPC_DBT_DYN_IO` is 0) | 23 | 0 | 0 |
| SETP / CLRP | 15 | 0 | 0 |
| Code on a 32-byte line the program stores into | 17 | 9 | 0 |
| op dp,dp / op dp,#imm writing an I/O register | 0 | 8 | 0 |
| No time left for the block at the end of a slice | 5 | 8 | 4 |

Built:

1. **The IPL ROM range test.** `sltiu t1, t0, 0xffc0` never fires (the CPU
   sign-extends the immediate), so translated code read ARAM where the SPC
   reads the ROM. Pitfall keeps the ROM readable and reads through a
   pointer up there: that was its divergence with [dp+X]/[dp]+Y on. The
   same test sat in the default build's abs+X/abs+Y path. Fixed
   (`rom_test`); those modes are now always translated.
   `SNESRECOMP_PLANT=14` (the old test) fails on Pitfall.
2. **No tails.** When a block leaves an instruction to the interpreter at
   run time, the instruction after it may start a block. Leaving for want
   of time or at a batch change does not count.
3. **I/O registers as destination** of op dp,dp, op dp,#imm and
   read-modify-write.
4. **A new sync mark makes only the blocks that read the page stale**
   (`spc_dbt_page_marked`; `SPC_DBT_MARK_EPOCH=1` is the old way, a new
   epoch for every block). Pitfall gets such a mark about 0.8 times a
   frame in play; each made every block re-check through the slow link
   path (about 0.9 ms a frame in its profile). Now 15 blocks per mark.

All four match the SPC interpreter on the three games (state lines and
audio marks, no differences; the last build: Pitfall 67 / 32, Joe & Mac 2
74 / 35, Super Mario World 53 / 25). The random differential test
(`SPCDBT_TEST=1`, without the audio split) passed its first 96 programs in
the eight minutes it was given.

What the checks do not show: neither skipping every other block in 4
(`SNESRECOMP_PLANT=15`) nor making no block stale at all changes Pitfall's
or Joe & Mac 2's hashes. In these games a block is never refused for a
sync mark in play (the mark is stale and the exact test clears it), so 4
rests on the argument (a block's validity depends on its own read pages'
marks only), not on the hashes. No planted error was tried for 3.

ares, ms a frame (run + PPU + present), same frames on each side:

| Game, frames | Before | 1 and 2 | 1 to 4 |
|---|---|---|---|
| Pitfall, 1000-1600 | 32.78 | 32.08 | 31.53 |
| Pitfall, 2400-3660 | 42.60 | 41.53 | 41.15 |
| Joe & Mac 2, 1300-2620 | 31.27 | 31.09 | 31.01 |
| Joe & Mac 2, 3060-3840 | 35.16 | 34.80 | 34.76 |
| Super Mario World, 900-1560 | 46.18 | 46.11 | 46.31 |
| Super Mario World, 1560-2040 | 49.39 | 49.28 | 49.39 |

Super Mario World's +0.2 ms with 4 is code placement, not behaviour: it
has no such marks in play; the same build with `SPC_DBT_MARK_EPOCH=1`
reads 46.26 and 49.40; with 1 to 3 only it reads 46.10 and 49.29; and a
variant that only moves 4's table to the heap reads 46.33 and 48.98. The
layout has not been retrained since step 1b; that is the fix for it.

What this showed about cost. The instructions moved out of the
interpreter cost about as much translated as interpreted in Super Mario
World (its profile: interpreter functions -0.4 ms, translated code +0.4).
Code that runs a few times a frame pays for cache misses whoever runs it.
The SPC side's cost is the cost per instruction of translated code (about
1 microsecond, some 90 CPU cycles, per SPC instruction) and the front end,
not the interpreter's share.

Still interpreted, and not built: port access through abs+X (Super Mario
World, 23 a frame), SETP/CLRP (15), code on lines the program stores into
(17 and 9), reads of the IPL ROM through a pointer (Pitfall, 13), block
ends for want of time (about 30 with their tails). Pitfall's loading
scene (frames 1800-2400, 85 ms a frame) runs its SPC code from the direct
page ($003C-$0059), which the translator does not cover (below $0200):
1,700 interpreted instructions a frame there.

### Step 10: idle passes (2026-12-06; built, exact, off by default; removed 2026-12-30)

The code was last in commit `a4880ed`.

`SNESRECOMP_SPC_IDLE_SKIP` (apu.h, default 0; the code is in
`runner/src/snes/apu_native.inc`).

**What it is for.** The wait skip handles a driver that spins on a timer
counter (Super Mario World at $0549). Pitfall's driver does not spin: its
main loop runs from a timer read at $072F round to it again, 887 cycles
and 235 instructions when there is nothing to do, comparing 21 shadow
values with S-DSP registers and polling a port. About eight such passes a
frame, some 40% of its SPC cycles. Joe & Mac 2's driver is never idle.

**The mechanism.** One pass is recorded while the interpreter runs it (the
SPC core reports every read and write through `Spc.idleRec`): the
registers at the read, the cells read before they were written with their
values, the cells written first with their last values, the ports, the
S-DSP registers the S-DSP does not change, $F2, and each timer read with
its cycle. The pass is idle if it returns to the read with the same
registers and changed no cell it had read. A later arrival at the read
with those registers and values in place is the same pass as long as its
timer reads return what a recorded pass saw (worked out in closed form
from the timers), and is skipped: time moves on, the cells written first
get their values, the timers the state the reads leave, the S-DSP its
sample edges. A skip never crosses a queued CPU write or the end of the
run. Nothing is assumed about the code.

**Where translated code stops.** At a timer read with a record a block
ends, and the block that starts there asks C before it runs, as for a
wait loop. At other timer reads nothing changes, except that a block
which happens to start at one is marked the same way until the read has
led nowhere often enough (then it is left alone for a doubling number of
frames). A read that never starts a block is never found.

**What is checked.** The three games match the SPC-interpreter reference
with the skip on: state lines / audio marks Pitfall 41 / 19, Super Mario
World 36 / 17, Joe & Mac 2 56 / 26, no differences. Two planted errors
are caught: every third cell unchecked (`SNESRECOMP_PLANT=16`) and any
counter values accepted (`SNESRECOMP_PLANT=17`): Pitfall differs with
both (2 and 42 state lines), Super Mario World with the second (40);
Joe & Mac 2 with neither, having no pass to skip. The default build
(skip off) matches too.
Not checked: hardware, listening, the random differential test ROM, save
states taken while a pass is being recorded.

**What it gives.** Pitfall in play: 1.3 to 2.1 million SPC cycles skipped
per 300 frames (4,000 to 7,000 of about 17,000 a frame), in 1,500 to
2,400 passes. Joe & Mac 2 and Super Mario World: nothing to skip.

ares, ms a frame (run + PPU + present), same frames on each side. "First"
ended a block at every timer read; "last" is the code as committed:

| Game, frames | Before | First | Last |
|---|---|---|---|
| Pitfall, 1000-1600 | 31.53 | 30.76 | 31.26 |
| Pitfall, 1800-2400 | 84.86 | 85.82 | 86.23 |
| Joe & Mac 2, 1300-2620 | 31.01 | 31.36 | 31.05 |
| Joe & Mac 2, 3060-3900 | 35.97 | 36.31 | 36.80 |
| Super Mario World, 900-1560 | 46.31 | 45.53 | 45.73 |

**Why it is off.** The gain is one game's, at most 0.8 ms a frame, and
not steady: five variants of where blocks end moved every row by 0.3 to
1 ms in both directions, including rows where the variants run the same
SPC code (Joe & Mac 2 in play, where every read is left alone, measured
from 30.85 to 31.36). That is the size of the effect of code placement,
so these runs cannot show that the other games do not lose, and
Pitfall's second scene lost in four variants of five. Four costs were
measured on the way:

- Growing the run loop by 540 bytes made it share I-cache lines with
  `snes_advance_beam`: +13% in Pitfall's loading scene. The run loop is
  now the size it was (0xa84 bytes); the work is in the wait skip's call
  and in the SPC core's hooks.
- Ending a block at every timer read, with the block after it asking C
  each time: about 0.6 ms a frame in Joe & Mac 2, 1 ms in Pitfall's
  second scene.
- Making translated code again when a read changes state: about 30 ms a
  flush (300 blocks). Removed.
- A look at an arrival that goes past the quick test costs about 12,000
  CPU count ticks (0.26 ms): it checks up to six records of a few hundred
  cells. Pitfall pays 0.5 to 0.8 ms a frame for it, against roughly 2 ms
  of translated code not run.

**What would make it worth turning on.** A cheaper look (one record per
state, cells checked by 16-byte line, or stores into the cells a record
depends on marked the way S-DSP pages are), and a measurement that
separates the mechanism from code placement: counts of SPC cycles run
and host ticks in the SPC, not frame times.

## 7. Order and size

Steps 0, 1 and 2 are the redesign; 3 to 6 are what it then allows. Step 1
is the first measurable gain and the smallest change that inverts who owns
the loop. I have not sized the steps in days; step 2 is the one with the
most unknowns, because the beam's side effects have to be found and moved
one by one.

Target for the 65816 side of the CPU phase in play: 7 ms a frame (today
about 12 in Joe & Mac 2 and 16 in Pitfall, loop and blocks together, by
instrumented builds). Whether step 6 reaches it depends on code size, which
is the part no step here can promise from measurements we have.

## 8. Notes from the owner discussions (2026-12-01)

Ideas and facts agreed while the steps above were being built. None of
this section is built unless a step above says so.

**The aim, in one line (owner):** long uninterrupted stretches of compact
code, however produced. On this machine the cost is how much code is in
play against a 16 KB cache and how often execution leaves it, not how good
each instruction's code is: GCC's compiled C is 19.6 words a 65816
instruction, the translator's 21, and Super Mario World runs level either
way.

**Guessing is safe here.** A block is filed under its address and the
widths and direct-page state it was made for, and is entered only when the
CPU's state matches. Translating data as code, or code for the wrong
width, costs time and memory and can never run wrongly. So "guess what is
code" and "translate at run time" are not alternatives: guesses go into
the keyed cache.

**Translating ahead.**
- When a block is made its successors are mostly known: both arms of a
  branch, the fall-through, a direct call's or jump's target, the address
  after a call. Widths are known along straight code, through REP and SEP;
  unknown after PLP and RTI, at indirect jumps, and across a call that
  changes them. So a region can be made at once, not a block on its second
  visit. Making a block costs about 1.9 ms today; what that is made of has
  not been measured and should be before this is designed.
- On the console only with spare CPU (owner). There is some already: the
  present phase waits on the RSP and RDP for part of its 2.6-7.9 ms. The
  region maker should be able to run from an idle hook.
- On the host there is unlimited time. Pre-translation (PRETRANSLATE.md,
  deferred) need not rely on cfg files or a recorded session: start at the
  vectors, follow every edge, guess where none is visible.

**Calls and returns.** A return's target is on the stack, but at a call
the normal return address is known. Two forms: translate through the call
(the routine inline, a compare of the popped address at its return, on in
the caller if it matches, out as today if not), or chain a call and a
predicted return like any other exit. Each is a block of its own through C
today. "Block end" is about half of all exits in Joe & Mac 2; how many of
those are calls and returns is the next count to take.

**Block length.** The 32-instruction limit is not what ends blocks: the
average entry runs 4.5 (Joe & Mac 2) to 4.8 (Pitfall) instructions, under
1% to 4% of instructions in runs of 16 or more. Blocks end at calls,
returns, jumps, branches out, width and direct-page changes, untranslated
instructions and page ends. After `REP #` or `SEP #` the new widths are
known when the block is made, so a block could go on; only PLP has to end
it. Count how many block ends that is.

**Layout is ours to choose.** Blocks are position-independent and already
moved by collections. A run of code up to 16 KB contiguous in memory
cannot evict itself (the cache is direct-mapped), so: blocks in the order
they execute, a loop's blocks together, the engine's hot routines at
positions translated code avoids. A frame does not fit (97 KB of code a
second in Joe & Mac 2, 340 KB in Super Mario World, at 32 bytes a line),
but its phases are much smaller; the floor is about one miss a line the
first time a phase touches it. A guess, not measured: 1,000-1,500 misses a
frame in translated code for Joe & Mac 2 against 6,000 today.
The same lesson from the other side: the chaining code lengthened the
translator's shared routines onto the cache positions of
`bridge_bus_read_slow` and cost Pitfall's loading scenes 25,000 misses a
frame. Anything added to the shared routines needs the engine layout made
again, or positions reserved for it.

**Registers.** The 65816's registers, flags and the master clock are each
pinned to an FPU register so that compiled C, the interpreter and
translated code agree with nothing saved between them. Integer work
cannot be done there: each use is a move out and a move back. A block
already holds A, X and Y in integer registers, written back before a C
call and on the way out; the rest it fetches each time. With chaining
keeping execution in translated code, more belongs in integer registers
(flags and the stack pointer first), decided by counting the moves
(step 4).

**Where the 21 words go** (`[jit816-words]`, all translations of a run):

| words a 65816 instruction | Joe & Mac 2 | Pitfall |
|---|---|---|
| the instruction's work | 9.8 | 10.3 |
| clock, count, event test at each instruction's end | 3.1 | 3.2 |
| branches | 2.6 | 2.3 |
| calls, returns, jumps | 2.9 | 3.3 |
| exit stubs and block tails | 2.1 | 2.0 |
| total | 20.6 | 21.0 |

Not counted: the shared read and store routines a memory access calls (a
dozen instructions or so each). Rough savings, to be measured one by one:
the time test once a straight run (about 3); calls and returns chained
(1-2); direct loads and stores where the address is known to be work RAM,
which the dense forms already prototype (2-3, and most of the shared
routine); flags and S in integer registers and dead flag work left out
(1-2); the bus latch only where something can observe it (about 1). That
is 11-13 words. Density and layout multiply: half the code is half the
lines in play.

**Narrow operations on a wide machine.** The VR4300 is MIPS III: byte and
halfword loads and stores, but no sign-extend-byte, no bit-field insert or
extract (those came with MIPS32 release 2), so "replace the low byte of a
16-bit register" is an and, an and and an or. What other translators do,
and what fits here:
- *Do not keep the register joined.* A block's widths are fixed (they are
  in its key). In a block with an 8-bit accumulator hold A's low byte in
  one host register and leave the hidden high byte where it is; join them
  only at XBA, TCD and the like, or when the width changes. No merge per
  operation. The x86 translators' answer to AL/AH/AX is the opposite (one
  full host register, extra instructions at each partial access to keep
  the other bits), which is the cost to avoid.
- *Index registers need no merge at all:* with 8-bit X and Y the high byte
  is zero by the CPU's own rule.
- *Leave the result wide and read flags off it.* An 8-bit add done as a
  32-bit add has its carry in bit 8 and its sign in bit 7: keep the
  unmasked result, mask only when the value is next used as a value.
- *Flags unevaluated until read* (the lazy N/Z this core already has; the
  x86-to-Alpha translators patented "condition codes in an unevaluated
  state", and a PowerPC-to-Alpha paper reports half the flag stores removed
  by liveness analysis). Within a chain the next writer is often visible,
  so the work can be left out, not just deferred.
- A 6502-to-AArch64 translator maps the guest's flags onto the host's own
  flag register; MIPS has none, which is why every flag here is a value in
  a register.
Sources found 2026-12-01 (no paper on 8- or 16-bit guests on MIPS as such
turned up; these are the nearest): the x86-to-Alpha translator patents
(US 5,930,509 partial registers and condition codes; US 6,000,028
condition codes unevaluated), "Register liveness analysis for optimizing
dynamic binary translation" (IEEE, PowerPC to Alpha), D. Sharp's Tarmac
report (an ARM dynamic recompiler), the apple-one-jit project (6502 to
AArch64), and A. Kelley's account of statically recompiling NES games
through LLVM, which concludes for a dynamic approach.

### Step 11: the sound driver as C (2026-12-07; removed 2026-12-30, interpreted instead)

The game's sound driver converted to C at build time and called once for
each count of its timer, in place of the SPC700 translator. SMW in ares:
46.31 to 41.98 ms a frame. One game, not listened to, not on hardware.
See [SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md).

A fallback was added the same day: where the C cannot go on (a jump or
return the generator did not know, a store into the driver's code) the
SPC700 goes on from that instruction, and the C takes over again at the
main loop's wait once the code is as generated. Checked on the host
with a made-up driver only; no game has been run with it.

A second driver, the homebrew Terrific Audio Driver, runs as C too
(polling main loop, passes that stop at a catch-up's end, operands the
driver rewrites): the same S-DSP writes and port replies at the same SPC
cycles as the SPC700 on the host, equal S-DSP output hashes in ares, and
9.08 to 1.51 ms a frame in SPC catch-ups.

### Steps 3 and 4 and block-making: what was built (2026-12-01 and 02)

All on by default by owner decision, 2026-12-02; 0 selects each reference.

- **Step 3, `JITDENSE`: direct forms.** In the dense context (D = 0, a
  data bank that shows WRAM's first 8 KB, plain stores) loads, stores and
  read operations at a WRAM address known when the block is made go to
  the host address; so do read-modify-write instructions, the same with
  an 8-bit index, pushes and pulls (S tested as the instruction runs, the
  general form out of line), and the pointer of `(dp)`, `(dp),Y`,
  `(dp,X)`, `[dp]`, `[dp],Y`. Dense blocks chain. A block with no dense
  form is entered under both contexts and made once. Still general:
  16-bit indexed, `(sr,S),Y`, 16-bit register accesses.
- **Step 3, `JITREG`: registers.** A byte access to a hardware register
  from a block goes through register-only bus functions (no page lookup,
  no ROM or stable-memory classification, no decode in `cpu_read8` /
  `cpu_write8`). Decided where the access arrives in C, so computed
  addresses are covered; the in-block page test for fixed registers is
  left to step 6.
- **Step 4, `JITNZ`: the lazy N/Z value in a general register** (a3)
  inside a block. The count that chose it (`[jit816-fpr]`): 1,446 of
  about 3,000 moves between FPU and general registers in the blocks Joe &
  Mac 2 keeps. Carry and the rest wait for a free register (the
  instruction count's goes with 1b). Dead flag work goes with 1b too.
- **Step 4, `JITDEAD`: dead flag writes left out** (2026-12-03, on by
  default). Inside a run of instructions that cannot leave the block
  (1b: no bus access, no time test), a write of N/Z, C or V is not
  emitted when a later instruction of the run writes the flag again
  before anything reads it. No way out and no C function can fall
  between the two, and an entry in the middle of the run only skips the
  write, so it is exact by construction. Any instruction not in the
  table of flag uses reads everything; any instruction that can leave
  makes everything live. Limit: only register and immediate forms are
  in such runs for this purpose, because whether a memory form can leave
  is known only while it is translated (a second pass over the block
  would lift that; not built). Joe & Mac 2's blocks: 627 N/Z writes,
  112 C and 1 V left out, of 1,681 such instructions that write a flag.
  Checked: torture `--io` seeds 3 and 7; the planted error (`PLANT=9`,
  every such write taken as dead) fails on every frame; the three
  games' hashes without differences.
- **Step 4, carry in a general register: waits for a register.** Every
  general register a block may use is taken. The instruction count's
  (s1) is the candidate, but the count cannot be estimated or dropped
  yet: the big loop's wait detector indexes its history by the step
  count (`steps & 63`, `steps - old->step`), so a different count
  changes which waits are found. It comes free when waits no longer
  depend on step counts (steps 5 and 7).
- **Batching the cost subtraction: designed, not built** (skipped by the
  owner, 2026-12-03). A run's known costs summed and subtracted once, at
  the tested instruction that ends it. Every instruction is an entry, so
  an entry in the middle of a run needs a correction: from C, in the
  entry record's spare bits; from a branch inside the block, in the
  branch's own subtraction; from a chained exit, either a word more in
  the chain table and two instructions on every chained exit, or (the
  recommendation) chain only to entries with no correction and start a
  new block at a chained target that has one.
- **Block-making, `JITRING`: the code buffer as a ring with a second
  chance.** Nothing is moved; only the new block is written to the
  caches. A block that ran since the hand last passed is stepped over
  (marks from `jit816_run`, and from one store in the chained exit); the
  hand may not go round within `kJitHoldSteps` of its last start, and
  when it would, or finds everything in use, nothing is made for a while.
  Two forms before this were measured and wrong, and are in the history:
  eviction by age alone (127 blocks made a frame where collections made
  1.2) and marks without the rate limit (219). Two generations, promoted
  by being asked for twice, made it worse and was dropped.

Joe & Mac 2, frames 3,060-3,900, report builds, per frame, and the longest
single search for room in a 60-frame interval:

| | frame | made | finding room | interpreted | longest |
|---|---|---|---|---|---|
| collections, 192 KB | 52.6 ms | 1.2 | 0.96 ms | 589 | 18.7 ms |
| ring, 192 KB | 52.9 | 0.5 | 0.64 | 519 | 4.6 |
| collections, 384 KB | 40.5 | 0.5 | 0.08 | 88 | 34.3 |
| ring, 384 KB | 40.4 | 0.4 | 0.09 | 88 | 4.2 |

Plain builds on the layout trained with all four on (seed 6; Super Mario
World, Pitfall play and Pitfall loading traces, Joe & Mac 2 held out), ms
a frame; "before" is the defaults and layout of 2026-12-01:

| | before | off, new layout | on, new layout |
|---|---|---|---|
| Super Mario World | 45.88 | 46.14 | 46.03 |
| Joe & Mac 2 (1300-2620) | 31.77 | 32.41 | 31.67 |
| Joe & Mac 2 late (3060-3900) | not measured | 38.29 | 36.75 |
| Pitfall play (840-1680) | 32.39 | 32.50 | 31.95 |
| Pitfall later play (2160-4000) | 42.40 | 42.62 | 42.01 |
| Pitfall loading (660, 720) | 225, 224 | 228, 227 | 228, 226 |
| Pitfall loading (1860, 1920) | 220, 259 | 222, 265 | 223, 265 |

Loading is about 1.5% slower than before, from the layout (the options
make no difference to it); accepted as immaterial at 200 ms a frame.
**Joe & Mac 2 has a second timing window, frames 3,060-3,900**: the scene
past the first window where the code no longer fitted 192 KB, never timed
before 2026-12-01.

Exact with all four on: torture `--io` seeds 3 and 7 (also with a 64 KB
buffer, 3,552 trips round in one run); Joe & Mac 2, Super Mario World and
Pitfall states, S-DSP marks and video memory against the earlier defaults
(also Joe & Mac 2 and Pitfall with 96 KB). Report builds count each dense
form: the torture ROM reaches all of them.

**The ring's longest pause: tried and not taken (2026-12-02, branch
`small-ring-spread`).** Making room before a block is translated, 48
blocks a call, cut the longest search for room from about 4.5 ms to 1.2,
exact, but the frame was slower: 52.9 -> 67.8 ms at 192 KB and 40.4 ->
44.5 at 384. The block's length is not known before it is translated, so
room was cleared for a generous length, and every block that had to stay
inside that stretch was stepped over with the space before it abandoned;
the ring wrapped ten times as often and tripped its own rate limit. To do
it properly the length must be known before the hand moves: hold a
translated block aside until there is room, or let the hand keep a reserve
of free space in small steps apart from block-making.

### The code buffer: owner notes (2026-12-01)

- **384 KB now** (default). 192 KB held the timed windows, but Joe & Mac 2
  past frame 3,000 runs more code than that: 54.4 -> 42.1 ms a frame over
  frames 3,060-4,380 in report builds. That scene is past the end of the
  game's timing window (2,620); a second window for it is to be added.
  (Added: frames 3,060-3,900, in the tables above.)
- **A megabyte later.** Once RDRAM use is being optimised, the owner wants
  the translator's code to have a lot of room, about 1 MB to itself. To do
  first: find why 768 KB with 32,768 entries hung before the first frame.
- **A ring, then two generations** (`JITRING`, opt-in; block-making, item
  4). (`JITRING` is on by default since 2026-12-02, as a ring with a
  second chance; two generations were tried and dropped, above.) The buffer as a ring: the oldest code is written over, nothing is
  moved, no pause longer than making one block. Then two rings: a block
  is first made in the young one; evicted and asked for again, it is made
  in the old one. Being asked for twice is the evidence that code is hot,
  and the translator already keeps it (the table of addresses translated
  before), so nothing is marked in generated code. Considered and not
  taken: second chance (a used mark, stepped over by the ring), because
  chained blocks never pass through C, so marking would need a store on
  every block entry.
- **To check:** the reference collections rely on a used mark set only
  when a block is entered from C. With chaining on by default, blocks
  entered only from other blocks may look unused and be dropped. Read
  from the code, not measured.

## 9. Open questions

- Compiled C bodies (Super Mario World) are entered by a "bounce" from the
  loop. A chain cannot jump into a C function without a call frame. Until
  pre-translation replaces them, a bounce stays an exit to C; see
  PRETRANSLATE.md.
- Emulation mode and code in RAM are interpreted today. Leave them so
  unless a game lives there; count it in step 0.
- Rollback and speculative frames save bridge state. The timeline is new
  state and must be in that set.
- Hardware: every number here is from ares. The miss cost is measured on
  hardware (52 cycles); the miss counts are not.

## 10. Where the CPU emulation time goes (2026-12-26)

(The default was Tier 1 then. The interpreter build's: [CODE_SIZE.md](CODE_SIZE.md),
section 4.)

The default options (commit `7afcf49`), `-DN64_TIME_CATS`, ares with the
console clock, milliseconds a frame, averages of the 60-frame windows in
play (SMW frames 540-1980, 25 windows; Joe & Mac 2 540-3000, 42; Pitfall
840-1740, 16):

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| The game's 65816 code | 14.6 | 5.0 | 6.2 |
| Sound (SPC driver, front end, catch-up) | 4.8 | 5.3 | 7.1 |
| The loops around the code (lean loop, big loop, wait replay) | 1.9 | 1.3 | 1.9 |
| Registers and DMA | 1.2 | 0.9 | 1.2 |
| Beam | 0.4 | 0.3 | 0.3 |
| Not in a category | 0.4 | 0.4 | 0.6 |
| **Run stage** | **23.4** | **13.1** | **17.3** |
| Drawing | 5.1 | 6.2 | 4.1 |
| Display | 3.9 | 10.4 | 2.8 |
| **Whole frame** | **32.3** | **29.7** | **24.1** |

The categories (`runner/src/time_cats.h`) are exclusive: a register access
or the sound's catch-up made by the game's code is in its own row. "The
game's code" (`opcodes` in the log) is Tier 1's C, the JIT's blocks and
interpreted opcodes together, with their memory accesses and cache misses;
how it divides among these is not measured here. All categories together
come to 0.7 to 1.3% more than the whole frame.

The game's code varies most: 7.4 to 25.1 ms a window in SMW, 2.2 to 14.6 in
Joe & Mac 2, 4.5 to 10.3 in Pitfall.
