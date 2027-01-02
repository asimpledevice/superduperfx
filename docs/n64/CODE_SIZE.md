# Smaller code, and keeping time: measurements and ideas

2026-12-28, from a discussion with the owner. The compact interpreter (section
4) is built, and the default since 2026-12-30; the rest here is not. Its frame
times against Tier 1 are at the end of that section. Sections 1 to 3 are about the
build of 2026-12-28, Tier 1 with the JIT: they say
what the instruction cache cost in play then, which ideas for smaller code
and cheaper time-keeping are open, and which other structures were weighed.

Numbers are from ares (console clock), the build of `e622d82`, frames
1020-1080 (play), one window a game. A scene of another kind can differ.

## 1. What play costs

| A frame | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| Whole frame | 30.1 ms | 28.3 ms | 21.9 ms |
| Instruction-cache misses | 19,146 = 9.8 ms | 5,974 = 3.1 ms | 11,944 = 6.1 ms |
| The same in an ideal cache of 16 KB (LRU, any line anywhere) | 15,892 | 5,124 | 9,598 |
| Data-cache misses (40 to 80 cycles each) | 10,475 | 7,859 | 6,290 |

An ideal cache still takes 80 to 86% of the misses: **placement has little
left to give.**

By part of the frame (code: distinct lines touched a frame):

| | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| Game code, bus, timing | 7.4 ms, 255 KB | 1.4 ms, 42 KB | 3.6 ms, 115 KB |
| Sound CPU and S-DSP front end | 1.5 ms, 35 KB | 1.0 ms, 19 KB | 1.7 ms, 38 KB |
| HDMA and picture lines | 0.6 ms, 33 KB | 0.3 ms, 13 KB | 0.5 ms, 24 KB |
| Host, audio out, interrupts | 0.4 ms, 19 KB | 0.3 ms, 15 KB | 0.3 ms, 16 KB |

**Play is not one loop over all the chips.** The sound CPU interrupts game
code 6, 3 and 13 times a frame, and the HDMA and picture lines run in one
batch. (Loading is different: Pitfall waits for the sound CPU about 350
times a game frame, once a byte.) What interrupts game code most is our own
dispatcher (Tier 1 entered again 238, 76 and 45 times) and the beam (137, 31
and 107).

**Most compiled 65816 code runs once a frame.** Tier 1 and JIT lines by how
often they run in a frame:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| Once | 148 KB, 4,727 misses | 8 KB, 249 | 61 KB, 1,954 |
| 2 to 4 times | 47 KB, 2,688 | 6 KB, 378 | 8 KB, 435 |
| 5 to 16 | 19 KB, 1,291 | 3 KB, 210 | 7 KB, 339 |
| More | 2 KB, 592 | 2 KB, 250 | 2 KB, 470 |

A line that runs once is a miss whatever the cache, the placement or the
order of the work. Only fewer bytes help it. The same runtime is cheap in
Joe & Mac 2, which has little such code.

**Longer slices** (the trace put in order by kind of work, then replayed;
not exact, so a bound): grouped over up to 1/8 of a frame, 0 to 3% fewer
misses; over a whole frame 7, 15 and 15% (0.7, 0.5 and 0.9 ms).

## 2. Ideas for Tier 1, in order

Today every 65816 instruction in Tier 1 subtracts its clocks, stores the
time left, tests it, and has its own way out. That also keeps the compiler
from joining neighbouring instructions.

Pitfall's kept code, compiled for size only (never run):

| | `.text.tier1` | |
|---|---|---|
| Now (`-O2`) | 857 KB | |
| `-Os` | 689 KB | -20% |
| One time check a straight run | 579 KB | -32% |
| Both, and no open-bus byte | 433 KB | -50% |

If the code that runs shrinks as much (some of the saving is ways out that
seldom run), an ideal cache takes 12 to 17% fewer misses in SMW, 7 to 10% in
Pitfall, 4 to 6% in Joe & Mac 2.

1. **`-Os` for Tier 1.** Shows whether smaller is faster here.
2. **One time check a run.** Enter a straight run of instructions only if its
   longest cost fits before the next event; else leave, and the JIT goes up
   to the event. An instruction that may reach hardware keeps its own check.
   The open-bus byte is written where something can read it. The
   JIT's form of this is `JITLINE` (CPU_REDESIGN, step 1b); p_test
   (`T1_MASTER=1`) compares the clock at every exit.
3. **The check as an overflow trap.** `daddi` raises an exception on signed
   overflow. With the time left kept offset so that "none left" is the
   overflow, one instruction subtracts and tests, with no branch and no way
   out in the code: the handler finds the place by EPC in a table that names
   where the 65816's registers are. In a three-instruction example compiled
   both ways, 3 instructions for time in place of about 20, ways out
   included. ares has the exception. To settle: what an
   exception costs (600 cycles through libdragon was assumed, not measured,
   BRINGUP_NOTES), how often time runs out in Tier 1, a register held for the
   time, and a check on the N64, since p_test runs on the host.
   A timer interrupt (Count/Compare) does not serve: it counts the N64's
   time, which has no fixed relation to the SNES's, so it would stop at a
   different instruction each run.
4. **Why Tier 1 is left** (238 times a frame in SMW): count the reasons. Code
   that is not in RAM is one.

5. **Tier 1 lowered straight to MIPS assembly, not to C** (owner's idea,
   2026-12-28; for later). Today the lifter writes C and GCC compiles it.
   For: every 65816 register keeps one N64 register across all of Tier 1, so
   ways out, calls and loops need no loads, stores or moves to suit GCC; the
   time check and its way out can be shaped by hand (2 and 3 above, the trap
   above all, which C cannot express); a build no longer runs GCC over
   megabytes of generated C (about 5 GB of memory each); the compact
   interpreter's assembly has the same register plan already, so the two
   could call each other without saving anything. Against: what GCC does
   across instructions (dead flags, shared addresses, scheduling) has to be
   done by the lifter's own passes, some of which `t1opt` has; p_test
   compiles the C for the host, so the test would have to move to the MIPS
   emulator, as `tools/n64/compact/run.sh` does; a second back end to keep.
   First step when it is taken up: a hot function of each game by hand both
   ways, for size and cycles. Worth it only if hot loops still need Tier 1
   beside the compact interpreter (section 4).
   Taken further in section 6, as blocks the compact interpreter runs;
   dropped for now.

After those: the runtime (460 to 490 functions a game run in a frame; rare
paths out of the hot ones), and the JIT's cost batching (skipped by the owner
2026-12-03; its code is 4 to 8% of the misses).

## 3. Other structures

What has to hold is in CPU_REDESIGN, section 3: the clock at each timed read
and register write, and the instruction at which an interrupt is taken.
Between those points nothing needs to know the time.

| Structure | Exact | What it could give | View |
|---|---|---|---|
| **A. Time as a budget.** A whole routine or loop pass is entered with a check that its longest path fits before the next event, and keeps no time inside; what it cost is added at its end. When it does not fit, the timed code or the JIT runs it. Step 2 above, taken from a run to a routine. | yes | time leaves the code almost wholly; the compiler sees whole routines | The natural next step after 2.2. Needs a bound for loops and splits at hardware accesses |
| **B. A dense form for code that runs once.** 65816 code as a list of handler numbers and operands (some 8 bytes an instruction, LESSONS "Threaded code"), run by a few handlers that stay cached; hot code stays compiled. Chosen at run time by counting, not from a profile. | yes | aims at the "once" row, 4,727 of SMW's misses; little for Joe & Mac 2 | The only idea that removes that row. More data misses and a dispatch an instruction: prototype before believing it |
| **C. Hardware time read as a formula.** A read of the beam or a flag computes its value from the clock; the beam is not walked (CPU_REDESIGN step 2, lazy timed reads, not built). | yes | 31 to 137 interruptions of game code a frame | Good, small, independent of the rest |
| **D. The sound CPU on the RSP again.** | yes | 1.0 to 1.7 ms of instruction misses and the sound CPU's own work | Taken out 2026-11-15 because the 65816 and the SPC talk too much. In play they now talk 3 to 13 times a frame, but not in loading, and the RSP's room beside the S-DSP and the picture is not known. Not now |
| **E. Run without checking, undo if an event was passed.** | yes | as A | Needs a log of every store to undo; A gets the same without |
| **F. No SNES time** (`hle-draft`). | no | most | Decided against, 2026-12-24 |

A and B fit together: A for code that repeats, B for code that does not.

### B in more detail

Each 65816 instruction becomes one 8-byte entry: which handler (2 bytes), its
clocks (2), its operand with the address already worked out (4). A handler
does the work, takes the clocks off, and jumps to the next entry's handler.
What an interpreter finds out each time (length, register widths, address
mode, speed of the memory, whether an address is plain RAM) is settled when
the list is made. The emulated state and the exactness rules are the JIT's.

Counted 2026-12-28 from the coverage records:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| Covered instructions | 30,430 | 41,862 | 10,667 |
| All of them as lists, 8 bytes each | 238 KB | 327 KB | 83 KB |
| Forms (opcode and the width that matters) | 307 | 310 | 200 |
| Forms that make up 90% / 99% of the instructions | 92 / 197 | 88 / 190 | 69 / 147 |

- Compiled, SMW's kept Tier 1 code is now over 100 bytes an instruction, ways
  out included (1,129 KB for some 8,300 instructions, not counting the jumps
  that end regions); the 72 to 105 of TIER1_C was before the clock was added.
- Eight handlers compiled as a trial (not run) are 10 to 16 MIPS
  instructions each, some 10 of them the clock and the jump. 90 of them are
  about 5 KB, a third of the instruction cache. That is the main risk: if they
  do not stay cached the form loses.
- An entry costs half a data-cache line, some 20 cycles when it is not cached.
- Estimate for SMW, not measured: the "once" row is 2.4 ms of misses, perhaps
  2,000 instructions; as lists about 1 ms, so some 1.5 ms less at best. If
  one check a run halves the compiled code first, the gain is about half that.
  So measure B after section 2's step 2, not beside it.
- Apart from speed: all covered code would be in RAM, with no loads from the
  cartridge during play, and code outside the record could be turned into a
  list on the console, as the JIT does now into MIPS.
- To settle: code changes form at a routine's entry, by a count of its runs a
  frame; hardware accesses call the bus functions the JIT uses; frequent
  pairs could share one handler.

### Would B replace the JIT? (owner's question, 2026-12-28)

What the JIT still does beside Tier 1: code the coverage record lacks, and
code whose Tier 1 unit is not in RAM. JIT lines by runs a frame, KB (misses):

| Window | Once | 2 to 16 | More | JIT's share of all misses |
|---|---|---|---|---|
| SMW, play (1020-1080) | 23 (722) | 5 (281) | 1.6 (550) | 8% |
| Joe & Mac 2, play | 1 (39) | 2 (139) | 0.5 (72) | 4% |
| Pitfall, play | 4 (137) | 2 (134) | 1.1 (276) | 5% |
| SMW, 180-240 | 0 (10) | 2 (140) | 1.5 (4,607) | 16% |
| Pitfall, 540-600 | 1 (40) | 0 (24) | 0.9 (5,012) | 25% |

(The last two are of the build before `f040d07`'s final positions, which
moved what those loops clashed with: their sizes hold, their misses do not.)

- Most of the JIT's code in play runs once or a few times: B's kind.
- The rest is 0.5 to 1.6 KB of loops. They are small but run often, and as
  lists they would be slower. A hot loop that no coverage run found is what
  the JIT protects against; without it a game we have not explored well
  could be slow in places.
- Gone with the JIT: its 384 KB buffer, 38 KB of translator, and one of the
  ways to run an instruction. Left: Tier 1 for hot code, lists for the rest,
  the interpreter as the reference.
- So: first B beside the JIT, with the JIT making only what a count shows to
  be hot; remove it if that turns out to be next to nothing on all three
  games, or if such loops can be covered by Tier 1.

## 4. The compact interpreter, running the whole game (`COMPACT=1`)

Structure B above. The whole game runs on the compact interpreter, with no
Tier 1 and no translated code: a build switch at first (`COMPACT=1`), the default
since 2026-12-30 (owner decision; `COMPACT=0` was Tier 1 until that was removed on
2026-12-31, and is the plain interpreter now). "The
default" further down in this section, before that date, is Tier 1. Code: `runner/src/snes/compact816.inc`; it stood
where the lean loop called `jit816_run`, with the same contract.

**What it does**
- An instruction is an 8-byte entry: handler, clocks, operand. A list of
  entries is made the first time its first instruction is reached. M, X, the
  data bank and whether D is 0 are part of a list's key, so a fixed address
  in WRAM or ROM is worked out once.
- Handlers take the plain cases. A hardware register, an address that turns
  out not to be plain, or a rare instruction is one whole step of the
  reference interpreter.
- `RTI`, `XCE`, `SED` and code in RAM go back to the lean loop. Block moves
  and waits for a sound port have handlers of their own (below).
- Entries, keys and the lookup table take 512 KB. The translator is not in the
  build: the linker leaves out all but some 150 bytes of its code.
- The 65816's A, X, Y, S, D, carry and the N/Z result are in the VR4300's own
  general registers while handlers run. V, the program bank and P's other bits
  are in FPU registers. M, X and the data bank are part of the list's key, so
  handlers need not look at them ("The VR4300's registers", below).
- A hardware register's access works out the next event in place and the run
  goes on ("What ends a run", below).
- The open-bus latch is not kept after a plain access, only by the reference's
  steps; translated code keeps it. The state checks show no difference, but
  whether a game could read a stale one has not been worked out.
- A short loop back in a run's first instructions goes on without asking the
  progress rule. Without that, a loop polling a sound port never reaches the
  poll replay (Pitfall's loading took 1.1 s a frame, against 0.1).
- Time is charged once a run: an entry holds the most that it and the rest of
  its straight run can take. If the event falls inside, the run is copied
  with a check before each instruction (`c8_slow`).
- The handlers are assembly (`compact816_core.S`), in order of use: the 150
  that make up 99% of play lie in 8 KB, of 50 KB for all 576. That order is
  the only thing taken from profiling; a game that uses others runs them from
  the rest. What is rare is one C function each (`c8h_*`). The code starts on
  the cache line after the reference interpreter's switch, so that a single
  step leaves the handlers in the cache.
- The progress rule's common answer at a branch back is in assembly; known
  hardware registers are accessed without a step; a run begins at the entry
  the last one left.

**Exact.** State on the N64 build (every tenth frame, against the
reference, `16ee656`): SMW 197 frames, Joe & Mac 2 307, Pitfall 187, 0 differ.

**Speed.** Averages a frame after frame 480, over the windows every build
reached (one run a build, ares), run / whole frame. `main` is `7ea7ea4`,
Tier 1 with the JIT.

| | SMW (19 windows) | Joe & Mac 2 (27) | Pitfall (22) |
|---|---:|---:|---:|
| `main` | 22.1 / 29.9 ms | 11.4 / 24.9 | 27.3 / 33.8 |
| compact, handlers in C (`bbc9ec2`) | 19.6 / 27.4 | 13.4 / 25.3 | 32.2 / 38.7 |
| compact, assembly, no other change | 20.0 / 27.7 | 13.2 / 25.4 | 35.7 / 42.2 |
| and faster edges (`d3e6439`) | 17.2 / 25.6 | 11.5 / 25.5 | 32.3 / 38.9 |
| and 1,024 return slots (`16ee656`) | 17.1 / 25.5 | 11.5 / 25.4 | 32.2 / 38.8 |

In play its run is shorter than `main`'s in all three games: Pitfall 5 to
11% in most windows, Joe & Mac 2 3 to 5% in most and up to 4% longer in a few
(its whole frame does not follow: the time turns up in present). Loading is
longer: Pitfall's windows with loading in them take from 1.04 to 2.4 times
as long, and one of Joe & Mac 2's (1080) 1.55 times.

**What the profile showed.** Assembly alone changed little: in one scene of
SMW the handlers' samples fell by 36%, and the C around them took it back.
The cost was at the edges: entering and leaving a run, a C call at each
branch back, a reference step for each register. Each touches many tables,
so it is mostly cache misses.

**Waits on `$4212` skipped** (`5aa54ff`). A loop of `LDA $4212`, a test of the
byte and a branch back does nothing but take time, the same each lap. After a
read, the clock goes at once to the first `LDA` that can find the tested bits
changed, or the last one before the event, and that read is made for real
(`c8h_wait`; it has to be a read: the loop can be left at its branch, and
the untested bits and the carry of an `LSR` must be right there). State on the
N64 build: SMW 171 frames, Joe & Mac 2 307, Pitfall 187, 0 differ. Run /
whole frame after frame 480, one run a build, over more windows than the table
above:

| | SMW (22 windows) | Joe & Mac 2 (30) | Pitfall (26) |
|---|---:|---:|---:|
| `main` | 22.1 / 29.9 ms | 11.4 / 25.3 | 36.1 / 43.0 |
| before (`16ee656`) | 17.2 / 25.5 | 11.5 / 25.8 | 42.3 / 49.3 |
| waits skipped | 16.7 / 25.3 | 11.5 / 25.7 | 33.1 / 40.1 |

Pitfall's window 360 went from 128.8 to 13.1 ms of run (`main`: 54.4), 1800
from 69.3 to 15.5 (35.1). SMW has no such wait in its covered code; its 0.5 ms,
the same in every window, is probably layout. Still longer than `main`:
Pitfall 660 (121 against 117), 720 (147 against 141), 1860 (102 against 99)
and 1920 (158 against 151); Joe & Mac 2's 1080 (25.6 against 18.3). Tier 1 on
`main` would gain from the same skip; not built there.

**Where the run stage goes now** (`5aa54ff`, samples over 60 frames from the
profiler's frame 1020, some 1 ms apart, one run a game, grouped by function
name; ms a frame; Joe & Mac 2's falls in its slow window):

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| The interpreter: handlers and its C | 6.2 | 8.0 | 3.4 |
| The loops around it, and the event clock | 2.3 | 7.1 | 1.7 |
| Reference interpreter and the general bus | 1.7 | 5.3 | 1.9 |
| Beam, registers, DMA, HDMA | 2.1 | 0.9 | 3.3 |
| Sound: the lifted driver and the S-DSP front end | 4.4 | 4.2 | 5.6 |
| The rest | 1.0 | 0.7 | 1.0 |
| **Run stage** | **17.7** | **26.1** | **16.9** |

In Joe & Mac 2's window the second and third rows are 12.4 ms: the lean loop
ran many instructions itself, one at a time: block moves, traced and given a
handler since (below).

**Has the lifted sound driver Tier 1's problem?** (owner's question,
2026-12-28.) In kind yes, in size no. Same build; time from the samples
above, instruction-cache misses from ares over frames 1020-1080 (1,953 misses
taken as 1 ms; Joe & Mac 2's samples are of another second than its misses).
ms a frame, all / of it misses:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| The driver's routines, lifted C | 1.27 / 0.69 | 0.85 / 0.40 | 0.92 / 0.61 |
| Its glue: turns, stops, port access (`spc_hle_*`) | 0.98 / 0.20 | 1.12 / 0.11 | 2.08 / 0.30 |
| Ports, sound RAM, clock (`apu_*`) | 0.47 / 0.18 | 1.07 / 0.14 | 1.27 / 0.37 |
| S-DSP front end | 1.63 / 0.25 | 1.02 / 0.23 | 1.33 / 0.32 |

- The routines are 89 to 138 KB, of which 23 to 39 KB missed in that second;
  about half their time or more is misses. (Tier 1 kept 1,129 KB for SMW.)
- Lists for the SPC700 could save at most those 0.4 to 0.7 ms, and would pay
  for a dispatch at each of some 3,000 to 4,400 instructions a frame, and for
  a second set of handlers beside the 65816's in the same cache. Not worth
  building on these numbers.
- The other three rows are 3.1 to 4.7 ms and mostly not misses: work done to
  keep the two CPUs and the S-DSP in step. That is where sound can still give.

**Does interpreting give more freedom in keeping the two CPUs in step?**
(owner's question, 2026-12-28.) Counted with the compact interpreter, a
frame (60-frame windows; a scratch build with counters at the 65816's port
accesses):

| | Port reads | Port writes | Times the sound CPU is caught up |
|---|---:|---:|---:|
| SMW, play | 1 | 3 | 6 |
| Joe & Mac 2, play | 1 to 2 | 1 to 2 | 3 to 6 |
| Pitfall, play | 0 to 15 | 0 to 0.4 | 4 to 19 |
| Loading, the busiest windows after the start | 290 to 690 | 100 to 570 | 570 to 1,890 |

(Reads inside a replayed poll count only as catch-ups.)

- In play there is next to nothing left: the two meet only at port accesses
  and a few fixed points a frame. The glue's time (above) is the sound CPU
  against its own timers and the S-DSP's sample edges, some 533 a frame, which
  does not depend on how the 65816 is run.
- In loading there was, in two ways, both built the same day (below).

**Block moves and waits for the sound CPU (2026-12-28).** Run stage, ms:

| Window | main | Before | Block moves | and sound waits | and `PORTQ=1` |
|---|---:|---:|---:|---:|---:|
| SMW 120 (loading) | 30.9 | 59.4 | 57.3 | 42.0 | 41.7 |
| SMW 240 (loading) | 38.1 | 72.1 | 69.3 | 50.6 | 50.1 |
| Joe & Mac 2 180 (loading) | 111.5 | 135.9 | 134.2 | 90.9 | 82.3 |
| Joe & Mac 2 240 (loading) | 94.1 | 102.7 | 102.3 | 75.3 | 64.9 |
| Joe & Mac 2 1080 (play) | 18.3 | 25.6 | 10.7 | 11.1 | 11.2 |
| Pitfall 660 (loading) | 117.1 | 121.0 | 119.9 | 75.4 | 74.4 |
| Pitfall 720 (loading) | 141.3 | 147.4 | 145.8 | 84.4 | 84.0 |
| SMW, mean after 480 | 19.8 | 15.9 | 15.9 | 16.0 | 16.0 |
| Joe & Mac 2, mean after 480 | 11.0 | 11.3 | 10.6 | 10.6 | 10.8 |
| Pitfall, mean after 480 | 27.1 | 24.7 | 24.6 | 19.4 | 19.4 |

SMW's loading is still longer than main's: windows 60, 120 and 240.

- **Block moves** (`c8h_move`). Joe & Mac 2's window at 1080 copies 42,501
  bytes with `MVN` and `MVP`, which had no handler: each byte was a run that
  failed and a step of the lean loop. That was the 12.4 ms above. The handler
  moves as many bytes as begin before the event.
- **Waits for the sound CPU** (`c8h_port`). Nearly all of the three games'
  waits are two instructions: read the port, branch back to the read. The
  read is made; if the branch would go back, the sound CPU runs ahead
  (`rtl_apu_run_ahead`) to its first change of the port or the lean loop's
  next event, the laps in between are taken at once, and the read after them
  is made for real. The run goes on, answered or not. Three things found on
  the way: a port's read that does not walk the beam drops only the lean
  loop's event, so `JIT_IO_END` does not put it back; where the sound CPU
  cannot run ahead (the lifted driver has it) the wait must go to the
  port-poll replay, and be made known to it, since its learner goes by runs
  that leave; and the laps asked of the progress rule in here must not count
  against the lean loop's own.
- **Writes only queued** (`PORTQ=1`, the default since, by the owner). With guest time, a write
  to a port waits in the APU's queue for the next catch-up.

Checks: emulated test, 20,000 runs a game, three seeds, 0 failures. State, 0
frames differ: with `PORTQ=0` SMW 191, Joe & Mac 2 236, Pitfall 187; with
`PORTQ=1` 195, 238, 187.

**Code in RAM: a design (2026-12-28; built 2026-12-29, `C8RAM=1`, below).** The interpreter makes
lists for code in ROM only; code in RAM is stepped by the lean loop, and calls
into it and out of it go by the big loop. Counted, three games, to about frame
1,200 to 1,500:

| | Steps in RAM code | What it is |
|---|---:|---|
| SMW | 130 a frame, always the same | built once at the start: hides the 128 sprites, a store each, unrolled |
| Joe & Mac 2 | 2,048, once | a block move and a return in the direct page, written with its banks before the call |
| Pitfall | 0 | |

So there are two kinds: written once and kept, and patched before each call.
SMW's is most of its lean loop's 1.4 ms a frame (measured with the time
counters in, which add to it: an upper bound). Nothing in the design names a
game, an address or a pattern:

1. A list is made from RAM as from ROM, and the bytes it was made from are
   kept beside it.
2. Control comes into such a list only by an entry that compares those bytes
   with RAM; the same for a run that goes on in the middle of one after an
   event. Same: on. Different: the list is made again in its place. (Lists
   are 48 instructions at most, so 192 bytes at most.)
3. Inside a list nothing may change what is still to run. So it ends after an
   instruction that might: a store by index or pointer, a hardware write
   (DMA can write RAM), a fixed store that hits the list itself, and, for code
   below $2000, a push. What comes next is another list, compared again. A
   store to a fixed address elsewhere, as SMW's 128, goes on. Interrupt
   handlers run only where a run has ended.
4. Code that is different nearly each time it is entered goes back to being
   stepped, by a count kept while the game runs: no profile.

ROM code pays nothing: no store looks at anything, and the handlers in the
cache stay as they are. Not chosen: a check in every store (all games pay for
a few), and write protection by the TLB (its pages are 4 KB at least, and
Joe & Mac 2's code is in the direct page, where most stores go).

At build time instead? (owner's question, 2026-12-28.) Found, yes: the
coverage explorer runs the game, and its record has SMW's 130 instructions and
Joe & Mac 2's two. It keeps where they are, not what they were or whether they
changed. Fixed there, no: a list made ahead would save making it once a run of
the game, and still need the comparison, since a run that saw no other write
does not prove there is none (it misses some 7% of SMW's code). Replacing such
a routine by code of its own is the assembly blocks again (section 6). What
the build could give is a report: which code ran in RAM, and whether it stayed
the same, to know what to test.

To check: the emulated test with code in RAM that the run itself changes, at
the next instruction, by each kind of write; state on the three games.

**Fills and copies as one entry: an idea (2026-12-28; fills built and removed 2026-12-29, below).** (Owner's
question: can such a routine become something more idiomatic?) SMW's 128 even
stores are a loop written out, because a loop's own work is dear on the SNES.
Here the loop is the cheap form: one entry "store this, n times, so far
apart", run by one handler, as a block move is now. It is data, not code of
its own, so nothing grows but the one handler (and one for copies).

- All three games have this very job: the hottest real loop of Joe & Mac 2 and
  of Pitfall is hiding unused sprites, every fourth byte of 512
  (COVERAGE_RECOVERY.md, "Loop census"). Clear and copy loops are 5.3, 30.6
  and 12.6% of the instructions outside waits there (SMW without its routine
  in RAM, or with it: not looked at; not the windows timed here).
- Written out in ROM (code that ran; 4 or more even stores): 13 places with
  133 stores in SMW, 10 with 70, 10 with 51. Copies (3 or more even pairs):
  16, 12 and 4 places. So the loops matter more than the written-out runs.
- Where: when a list is made. The bytes are at hand, so ROM, RAM and patched
  code are alike, and nothing depends on a profile. A loop that takes more
  analysis could be found by the build and given as a small table of places,
  for ROM only, which cannot change.
- Exact if: each store goes to plain WRAM, not into the list's own code; whole
  laps are taken while they begin before the event, the rest one instruction
  at a time; registers, flags, clock, instruction count and the progress rule
  end as the laps would leave them. Loops that write hardware registers stay.

Loop work was put off on 2026-12-11 until longer loops turned up
(COVERAGE_RECOVERY.md); the owner has not taken it up again yet.

**What the build could tell the interpreter (owner's question, 2026-12-28; not
built).** Not code: facts, of which a wrong or missing one may cost time,
never a different result.

What there is to win, frames 1020-1080, a frame (time: samples of `5aa54ff`;
instruction-cache misses of the same build, 1,953 as 1 ms; the rest of
`PORTQ=1`'s, data-cache misses at ares's 40 cycles):

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| 65816 instructions run in lists | 5,800 | 8,710 | 2,990 |
| The interpreter, handlers and its C | 6.2 ms | 8.0 | 3.4 |
| of it, its code not in the cache | 1.6 ms | 2.5 | 1.3 |
| Lists not in the data cache (`s_c8_ops`) | 2,083 = 0.9 ms | 244 = 0.1 | 555 = 0.2 |
| Its lines that missed at least once in the second | 24 KB | 23 KB | 22 KB |

In SMW the lists are the largest single cause of data-cache misses, 22% of
the frame's. So the interpreter's cost is in good part its own bytes, code
and lists. By what they could give:

1. **A handler set for each game.** Its handlers in its own order of use, and
   joined handlers for its own frequent pairs (one dispatch and one entry for
   two instructions). Counted on the host (explorer, menu presses, frames
   1,200 to 4,800, waits left out, pairs side by side in the code and at most
   as often as the rarer half): a game's 16 most frequent pairs start at 14%
   (SMW), 35% (Joe & Mac 2) and 21% (Pitfall) of its instructions; the same
   pairs on another game, 0 to 10%. So one set for all games gives little.
   Who chooses, and from what: below. A joined handler has to push another
   out of the first 16 KB. The order alone may give little on these three:
   today's was made from them, and 150 handlers in 8 KB are 99% of play.
2. **Where control can come in.** Any instruction can be entered now, so each
   entry has the clocks of the rest of its run, and its own key. With the
   places known (branch targets, returns), only those need them, and an entry
   could go from 8 bytes to 4 to 6 where its operand fits. An entry not
   foreseen gets a list of its own, as now. Whether the smaller form costs
   more instructions than it saves in misses: not worked out.
3. **Loops that count.** A short branch back asks the progress rule each
   lap, some 40 instructions. Where X or Y goes one way in each lap the answer
   is known: 69, 59 and 42% of them, 70 to 250 a frame. Some 0.1 ms at most for
   those; its trips into C (below) come on top. A list's maker could see it too.
4. **Fills and copies** that take more analysis to see (above).

Little or nothing: lists made ahead (0 to 200 made a second in play, and they
go in RAM either way), D and the data bank (in a list's key already), dead
flags (N and Z are one register's move).

**Who learns it: the build, or the game as it is played?** (Owner, 2026-12-28:
the build's run mostly sees loading, menus and an attract sequence; could a
save file keep what the interpreter learns?) Two kinds of knowledge:

- *Maps* (where code is, where it can be entered, what a loop does) hold
  wherever they were found. The explorer is good at these: 67% of SMW's code
  ran and 93% with what follows from it, against its disassembly.
- *Weights* (what is used most) depend on what was played.

Weights, tested on the host: 14,400 frames of menu presses, in windows of 10
s from 20 s on, waits left out; the share of instructions that a set chosen
in advance covers (pairs: starts one). Mean of the windows:

| Chosen from | SMW, 16 pairs / 60 handlers | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| the window itself (the best there is) | 16 / 74% | 38 / 90% | 28 / 93% |
| the 10 s before it | 15 / 71 | 37 / 90 | 26 / 92 |
| all of the session before it | 13 / 67 | 36 / 89 | 21 / 87 |
| a run without input (attract) | 13 / 68 | 27 / 86 | 24 / 89 |
| that run's first 20 s | 9 / 60 | 31 / 79 | 15 / 82 |
| loops in the code, no counts | 1 / 49 | 9 / 75 | 2 / 73 |

Not real play: menu presses, whose windows are much alike, which flatters the
two session rows; just after a change of scene those fall to 0 to 28% (SMW).
Loop depth is no substitute for counts. The attract run is better than feared,
the session better still.

So: the build's choice to start with, then what the session shows. Counting
can be a look at the current handler from a timer, some 1,000 a second. The
handlers are in RAM, so they could be copied in a new order at a change of
scene; they branch to shared code by distance, so the copy has to mend those.
Joined handlers would come from a pool made at build time. It changes no
result, only speed, but runs are then harder to compare: measuring needs a
fixed order. A save file (the cartridge ROM cannot be written; the save
memory can) would only spare the first 10 s or so of learning: a few hundred
bytes, apart from the game's own save, with the build's number and a checksum,
each value checked. `SAVE=1` has never run yet. After the rest, if at all.

**Other things the build could note down** (ideas; what they aim at, from the
samples of frames 1020-1080):

- *What unpacking gives.* A routine that turns ROM bytes into WRAM bytes gives
  the same each time. The build could keep results it saw: which routine,
  which inputs, the bytes, registers and clocks. In cartridge space, not
  in the cache. For loading, where most of a frame's work is such loops
  (Pitfall 660 and 720: 75 and 84 ms). Hard: an interrupt can fall inside and
  see the half-made result, the inputs have to be all known, and data the
  build's run did not load (56% of Pitfall's ROM was never read) goes the
  usual way.
- *Rows of register writes.* Beam, registers, DMA and HDMA are 2.1, 0.9 and
  3.3 ms. Where straight code writes several registers in a row, their times
  are known from the first: one look at the beam for all. A list's maker can
  see these too.
- *The data bank after `PLB`.* The context is looked up each time
  (`c8_ctx_of` 0.23 ms in SMW, and 131 to 141 data-cache misses a frame in
  `c8h_plb` in SMW and Joe & Mac 2). The explorer has the bank seen at each
  place (`facts.bin`): a guess, checked by one comparison. The entry could
  also remember its last answer, with no build.
- *Where returns and jump tables go* (`sites.txt`): `c8_look`, 0.1 ms in SMW.
- Graphics turned into N64 tiles ahead: little in play (the tile cache's
  sync is 0.07 ms in SMW).

**Would hints save checks an instruction?** (Owner's question, 2026-12-28.)
Some, but the checks are not where the time is. N64 instructions executed in
the handlers for one 65816 instruction (counted from the handlers' code by how
often each instruction ran: host, no input, 240 s without the first 20, waits
left out; an estimate, no stalls or misses):

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| All | 13.0 | 11.9 | 12.9 |
| Going on to the next entry | 4.0 | 4.0 | 4.0 |
| The instruction itself, with its operand and flags | 4.2 | 4.1 | 4.2 |
| Loops: the progress rule | 1.3 | 1.9 | 1.9 |
| Clocks | 1.0 | 0.6 | 0.7 |
| Branches, calls, returns | 1.3 | 0.8 | 1.1 |
| Checks: index, stack, pointer | 1.2 | 0.5 | 1.0 |

Measured on the N64 build, an instruction takes about 100, 86 and 107 cycles
(the interpreter's 6.2, 8.0 and 3.4 ms over the instructions above). So some
13 of 100 are handler code. The rest is misses, and trips out of the handlers
into C, each of which stores and loads the registers again. Trips a frame,
frames 1020-1080, `PORTQ=1`:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Hardware registers and other cases not plain (`c8h_gen`) | 111 | 27 | 90 |
| The progress rule's rare answers (`c8h_back`) | 72 | 92 | 63 |
| Runs left (`c8h_leave`) | 52 | 35 | 42 |
| Whole steps, mostly `PLP` in SMW (`c8h_genx`) | 24 | 4 | 8 |
| `PLB` | 18 | 6 | 4 |
| Returns not in the table | 15 | 1 | 0 |

That is one for every 20 instructions in SMW, 53 in Joe & Mac 2 and 14 in
Pitfall. What could go, and who knows it:

- **Rows of register writes.** 69, 86 and 57% of the register writes have
  another after them in the same straight run: one trip for the row. The
  list's maker sees it. The largest group in SMW and Pitfall.
- **Loops that count** (69, 59 and 42% of short branches back): neither the
  40 instructions nor the trip. The list's maker sees the simple ones, the
  build could see more.
- **`PLP` and `PLB`**: the context after them is nearly always the same, so the
  entry can keep its last answer and compare. The build could give the first.
- **The index check** with 8-bit X or Y: a base that is 255 bytes or more from
  its region's end needs none. In SMW 92% of the indexed accesses, 4% of the
  handlers' instructions; in the other two, with 16-bit indexes, none. Known
  when the list is made. It needs handlers of its own, so more code: likely
  not worth it.
- **N and Z** nobody reads: 67% of them, but one instruction each.
- **Going on to the next entry** only gets less with fewer entries: joined
  handlers, fills and copies.

**What ends a run (2026-12-28).** A run leaves the handlers for the lean
loop (`bridge_lean_run`), which looks after the rest of the machine: the
beam, interrupts, the frame's deadline, sound that is due, waits. Nothing
compiled runs there but the runtime. Runs ended a frame, frames 1020-1080, and
the time until the next begins (with what is done in it):

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| A register's access dropped the event | 25.2, 0.56 ms | 4.5, 0.11 ms | 29.5, 0.71 ms |
| The progress rule said no | 20.5, 0.51 | 24.6, 0.38 | 9.5, 0.46 |
| `RTI`, and calls into RAM (SMW) | 3.0, 0.74 | 1.0, 0.35 | 2.0, 0.95 |
| The event reached | 3.1, 0.08 | 3.7, 0.09 | 1.3, 0.04 |
| The longest a run may be | 0.1, 0 | 1.4, 0.03 | 0 |
| **All** | **51.9, 1.90** | **35.2, 0.96** | **42.2, 2.16** |
| **After the two changes below** | **14.6, 1.21** | **9.3, 0.59** | **20.5, 1.58** |

- **Loops taken for a port wait.** The progress rule's first test is a mask of
  the port waits' addresses by their low five bits. Other loops share those
  bits, nearly all of these counting X or Y down; each lap left. `c8_back`
  now compares the whole address, as the lean loop does.
- **Settled in place.** Starting a DMA (`$420B`, 16 a frame in SMW, 19 in
  Pitfall), and `$420C`, `$4200`, `$4210`, the pads: the next event has to be
  worked out again, for which the run left. `bridge_lean_settle_here` does
  what the loop's settle does and the run goes on. It leaves as before where
  the loop has more to do: a sound port read, sound due, an interrupt latched,
  the deadline reached.

Run stage, mean after frame 480: SMW 16.66 to 16.18 ms, Joe & Mac 2 11.16 to
10.67, Pitfall 22.35 to 21.42. (The settle's place matters: among the
runtime's code instead of beside the handlers it was 16.58, 10.29, 21.72.)

What is left: the wait for the next frame, `RTI` (its time has the return
from the interrupt and what is due then in it: not taken apart), SMW's calls
into RAM, and sound ports read outside a wait (Pitfall's `CMP`, 9 a frame).

**The loops around the interpreter: an audit (2026-12-29).** (Owner's
question: is any of their work wasted, now that everything is interpreted?)
Around `c8_run` stand the lean loop (`bridge_lean_run`, 2.2 KB), around that
the big loop (`_interp_run_core`, 7.3 KB), and around that the frame's
scheduler (`beam_frame_driver.c`). ms a frame, samples some 1 ms apart over
frames 1020-1080, one run a game, grouped by function name:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| The loops, with entering and leaving the handlers | 1.65 | 0.58 | 1.58 |
| Working out the next event, and the refresh pauses | 0.70 | 0.20 | 0.48 |
| Single steps and the general bus | 1.42 | 0.32 | 0.83 |
| The beam | 0.67 | 0.27 | 0.83 |
| **Together** | **4.4** | **1.4** | **3.7** |
| Of a run stage of | 17.0 | 10.8 | 16.1 |

Times a frame, same frames:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Big loop entered (the game / an interrupt) | 1 / 1 | 1 / 1 | 2 / 2 |
| Its steps | 12.5 | 6.9 | 19.6 |
| Lean loop entered | 7.5 | 3.2 | 11.6 |
| Next event worked out (`bridge_jit_event_update`) | 302 | 43 | 146 |
| Switches to the 65816's thread | 1 | 1 | 2 |

- **Few steps, each dear.** The big loop's own samples (0.37, 0.15 and 0.58 ms)
  over its steps are some 22 to 30 us a step, entering it included. They are
  spread over the whole function, with no hot place: most likely code and data
  that are not in the caches by the time it is needed.
- **Taking out what these games never use is not enough.** Tried: no
  coprocessor, hook, declared poll, Star Ocean or diagnostic paths, and no name
  made for each run. Run stage after frame 480: SMW +0.2 ms, Joe & Mac 2 -0.5,
  Pitfall +0.1: no gain that holds. (Not kept; state not checked.)
- **The next event is worked out again when it cannot have changed.** The answer
  depends only on the lean loop's event and the clock at the last refresh
  pause, not on the clock now (400,000 random cases, 0 differ). Keeping it: SMW
  +0.25 ms, Joe & Mac 2 -0.35, Pitfall -0.08: no gain that holds either. (Not
  kept; state not checked.)
- **What is left over from translated code** is the division itself: two loops
  that do the same accounts, each with its own rules for when to hand over, and
  three forms of the next event (the beam's, the lean loop's, and that one less
  the refresh pauses). It dates from when the big loop interpreted most
  instructions and the lean loop was the fast path.

So the work to take away is the going round, not branches within it. A design,
not built: one small loop for `COMPACT=1` that enters the handlers, settles,
delivers interrupts and knows the waits, with `RTI` a handler. The big loop
stays for the rest (coprocessor cartridges, diagnostics) and as the reference.
At most it could save the first two rows; part of those is needed work, how
much is not known. Of the third row, SMW's 128 steps a frame in RAM go with
lists for code in RAM.

**The VR4300's registers (owner's question, 2026-12-29).** The handlers use
them directly already (above). The FPU's hold two things: the 65816's registers
between C functions (`$f17`-`$f30`; an entry to or exit from C is seven moves
each way), and the thread that is not running (`$f5`-`$f11`, `$f14`-`$f16`).
The second made sense at some 80 switches a frame. Now there are one or two, so
nine of the ten can be had for nothing: with `SNESRECOMP_PARK_ON_STACK=1`
(written before, off) the run stage after frame 480 is 16.13 ms against 16.12,
10.62 against 10.61 and 22.80 against 22.79. (State not checked with it.)

What to put in them: values that C reads from memory at each trip, such as the
next event, the refresh state and the sound CPU's pending clocks. Not the
65816's registers: a value in an FPU register has to be moved to a general one
before it can be used, so the handlers would get slower. A gain is not
measured; at 14 to 53 instructions a trip it is likely small. It belongs with
the one loop, which would decide which values those are.

**Its own places in the instruction cache (2026-12-29).** The runtime's hot
functions lie at fixed positions in the 16 KB cache (`icache_pos.txt`), found
from traces of builds with Tier 1 and the JIT. The interpreter build used them
too, though its handlers fill lines those builds had free. It now has positions
of its own (`icache_pos_compact.txt`; since 2026-12-29 the one loop's, `icache_pos_compact_spcint.txt`), found the same way (`icopt`) from
thirteen windows of the three games, with the handlers' block held where it is.
Simulated misses: a quarter fewer. In ares, run stage, ms a frame:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| play (60-frame windows under 28 ms) | 16.01 to 14.81 | 11.14 to 10.25 | 13.58 to 13.07 |
| starts and loading (the others) | 110.6 to 97.3 | 71.8 to 63.0 | 73.0 to 59.3 |

State: 207, 307 and 187 frames compared, 0 differ. Other builds are untouched.

A game it was not made with: found again with one game left out (one round),
simulated instruction-cache misses of that game against the positions before:

| Left out | Start | Upload, loading | Play |
|---|---:|---:|---:|
| SMW | -16.7% | +1.1% | +2.2%, -3.0% |
| Joe & Mac 2 | +80.3% | -16.6% | -6.8%, -5.3% |
| Pitfall | +89.4% | -19.6%, -22.1%, -17.7% | -3.4% |

So another game's loading should gain and its play a little; its first second
may be slower. (Simulated, instruction misses only; not built.)

The positions hold only while the handlers' block keeps its shape: 40 bytes
less in `c8_run`, which moves the handlers after it, cost 0.1 to 0.7 ms. So a
change to the handlers is to be measured with the positions found again, or a
gain or loss below that says nothing.

**One loop (`C8LOOP=1`, 2026-12-29).** `c8_loop` (`interp_bridge.c`) takes the
place of the lean and the big loop for the game's code and its interrupt
handlers in the interpreter build. It enters the handlers, settles the clocks
where the event is due, takes interrupts and the deadline, ends a handler's run
at its `RTI`, and knows the waits: where the progress rule or the port learner
says there may be one, it records a lap by stepping and hands it to the same
replay the big loop uses. The old loops still have the first second or so, until
the sound clock is set up, waits that may not be replayed, cartridges with a
coprocessor and the diagnostic builds; `C8LOOP=0` was the reference until 2026-12-30. The loop is
2.4 KB and its waits 2.0 KB (the target was 2 KB in all), against 9.5 KB.

Run stage, ms a frame, each build at positions found for it, both with the
sound CPU's change below:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| play (60-frame windows under 28 ms), old loops | 13.96 | 10.07 | 12.26 |
| play, one loop | 13.20 | 9.58 | 11.64 |
| starts and loading, old loops | 101.8 | 62.5 | 58.5 |
| starts and loading, one loop | 98.4 | 65.5 | 60.7 |
| all after frame 480, old loops | 14.17 | 9.81 | 19.70 |
| all after frame 480, one loop | 13.21 | 9.33 | 19.35 |

- Slower: Joe & Mac 2's first two seconds (96.7 to 106.0, 38.5 to 44.4), and
  one window of Pitfall's loading (240: 49.1 to 58.3).
- Some 0.5 ms of SMW's gain is not the loop: code in RAM is no longer offered
  to the handlers, which refuse it. The old loops with that alone: 14.73 to
  14.24 in play (an earlier build).
- State: 207, 307 and 187 frames compared, 0 differ. Not run: the emulated test
  (it does not reach the loop) and planted errors for the loop.

**SMW does not show more frames for it.** The work in its frame falls by 1.0 ms
(21.97 to 20.94), but the wait for a free picture buffer and for the RDP grows by
1.6 (3.1 to 4.8), and the whole frame goes from 25.1 to 25.7 ms (ten windows,
`N64_PRESENT_PROF`). There are two buffers, so a frame that is ready waits for
the display's next refresh. Joe & Mac 2: work 17.51 to 17.02, frame 22.54 to
22.60. A third buffer turns the wait into frames (below).

**A third picture buffer (`PICBUFS=3`, the default since 2026-12-29, by owner
decision; 2 is the reference).** The interpreter build, `C8RAM=1`, ares, play
windows after frame 480. Delay: from reading the pad to the picture
made from it reaching the screen, average; its absolute value may be up to one
refresh off (when the interrupt handler looks), the same in both.

| | Frames a second, 2 buffers | 3 | Delay, 2 | 3 |
|---|---:|---:|---:|---:|
| SMW | 36.8 | 45.9 | 65.9 ms | 59.4 ms |
| Joe & Mac 2 | 43.1 | 48.7 | 56.4 | 60.3 |
| Pitfall | 53.1 | 54.4 | 48.4 | 54.6 |

With two, the CPU always starts a frame with exactly one finished frame not yet
on screen; with three, with one or two (two in 46 to 62% of frames). The wait
for a buffer stands between reading the pad and drawing, so where it was long
(SMW) the delay falls too. The run stage does not change. A game fast enough
to keep 60 would fill the third buffer and show each frame a refresh later;
none of the three does yet. ares charges no time for the RDP's pixels: on
hardware drawing takes longer, and there is one set of planes, so the next
frame's build waits for the RDP whatever the number of buffers. The gain is as
large there: SMW on the owner's console, frames 480 to 1200, 31.3 to 38.7
frames a second (31.9 to 25.8 ms; the wait 9.4 to 3.3; RDP busy 9.5). State: 207, 302 and 187 frames compared, none differ. 2.5 MB of
RAM is left at the start on each game. The switch is for every build, but Tier 1
builds were not measured with it; they have less room (1.1 to 1.3 MB left in
earlier runs, before these 150 KB).

It is an ordinary N64 technique: Nintendo's introductory manual (step 2, 4-2-2
"Triple Frame Buffering") and libdragon's `display.h` both recommend it where
frames often miss the refresh, and Super Mario 64 has three. The manual's price
is ours: memory, and a picture up to two frames behind. It is worth asking again
once a game holds 60.

**The sound CPU runs ahead in two more cases (2026-12-29).** While the 65816
polls a sound port, the SPC may run ahead (`PORTAHEAD=1`), but not where the
driver runs as C, nor while the SPC700 is watched for the driver's wait (40,000
cycles after each hand-over); one refusal gave it up for that whole wait, 8,000
polls a frame in Pitfall's loading. Which of these a wait met was chance. Now a
driver at rest says when it wakes, and a watched SPC700 runs ahead as far as the
driver's wait at most. Pitfall's loading windows 660 and 1860: 53.8 to 48.8 and
52.4 to 48.1 ms with the old loops; with the one loop, window 720: 72 to 60.
SMW's start is slower with the old loops (208.6 to 218.2).

**Code in RAM, built (`C8RAM=1`; the interpreter build's default since
2026-12-29, by owner decision).** As designed
above (`c8_ram_start`, `compact816.inc`). A run's list goes on only after
immediates, register operations and fixed reads and stores in memory that do not
reach the list; a transfer to code in RAM leaves the run. Point 4 became one
budget for all lists: after the first 64, one list may be made for each 16
times code in RAM is reached; else it is stepped. ares, windows after frame
480, `C8RAM` 0 to 1, ms a frame:

| | Run stage 0 | 1 |
|---|---:|---:|
| SMW, play | 13.83 | 12.96 |
| Joe & Mac 2, play | 9.34 | 9.35 |
| Pitfall, play | 12.37 | 12.39 |
| Pitfall, loading (5 windows) | 50.96 | 52.43 |

SMW gains 0.8 to 0.9 in every window. As with the one loop, it shows no more
frames for it: the wait for a picture buffer grows by 1.1, and the average
frame goes from 25.4 to 26.6 (two buffers; TODO.md, section 2, a third).
Pitfall runs no code in RAM: its 1.5 ms in loading is taken to be the cache
places of the code that grew (`c8_loop`, 56 bytes), not proven.

The first form cost Pitfall's loading 8.3 ms, none of it work. Worth keeping
in mind for the next change:

- 6.9 KB of new data moved every table behind it within the 8 KB data cache:
  2 ms, shown with the same bytes and no new code. Its state is now one block
  of exactly 8 KB.
- A second caller of `c8_core` and `c8_flush` took them out of `c8_run`, to
  places nobody chose. Now the entry is left where `c8_run` looks first, and
  `c8_run` is unchanged.
- Four more callers of one small inline function made GCC build
  `bridge_reg_read` and `bridge_bus_write` 180 and 148 bytes longer. Now there
  is one more caller, and they are unchanged.

So compare the sizes of all functions with the switch at 0 and 1 before
measuring (`nm -S`).

Checked: state on the three games (207, 290 and 187 frames, none differ); with
`C8RAM=0` the code is the same, byte for byte (Pitfall's build). The emulated
test has a part for code in RAM: made-up code whose stores, pushes
and moves aim at the instructions just ahead, and bytes changed between runs.
6,000 tests with each game's ROM, no failure. `plants.sh` has six more errors,
all found; it now takes the larger of the two parts' failure counts. Not run:
`RENDER=2`, a real N64.

**Fills as one entry: built, measured and removed (2026-12-29); copies not
built.** A short loop that only stores one value at a fixed step was known when
its closing branch was linked, whatever the game, and that branch got a handler
which did all the laps but one at once. It was exact (state on the three games;
16,000 emulated tests with each game's ROM), but gave too little for its code;
removed by owner decision. The code is in commit `b48cd8f` (`C8FILL=1`).

ares, run stage, ms a frame, windows after 480, `C8RAM=1`:

| | Without fills | With |
|---|---:|---:|
| SMW, play | 12.97 | 13.06 |
| Joe & Mac 2, play | 9.30 | 9.26 |
| Pitfall, play | 12.39 | 12.24 |
| Pitfall, loading | 52.43 | 52.38 |

Why so little: hiding the unused sprites is 10.4% of Joe & Mac 2's instructions
and 11.7% of Pitfall's (counted on the N64, every backward branch after frame
480), but they are the cheapest there are: a few handlers, all in the cache. So
a loop's share of instructions says little about its share of time. The one
plain copy loop among the largest nine of either game, Joe & Mac 2's
`$80:A75C`, is 4.0%: 0.05 ms at most by what fills gave. Larger than any copy
are loops that shift bits into two registers of memory (14.1%), search a list
(8.5%) and unpack (7.4%), each its own kind. SMW has no fill loop in play; its
other loops were not counted again.

**The run stage again: an audit (2026-12-29).** (Owner's request.) `C8LOOP=1`,
samples over frames 900 to 1140, ms a frame:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| 65816: handlers, the loop, entering lists | 5.70 | 2.30 | 2.93 |
| 65816: single steps, bus and registers | 1.63 | 0.52 | 1.18 |
| Clock, beam, events | 1.16 | 0.65 | 1.04 |
| DMA, writes to the PPU | 0.96 | 0.30 | 0.91 |
| Sound: the driver's C | 1.19 | 0.82 | 1.04 |
| Sound: its glue | 1.14 | 1.20 | 1.93 |
| Sound: ports, RAM, clock | 0.60 | 0.83 | 1.55 |
| Sound: S-DSP front end | 1.70 | 1.05 | 1.14 |
| Shared (`memset`, cache writebacks, ...) | 0.95 | 0.58 | 0.75 |
| all | 15.03 | 8.25 | 12.47 |

Counts and instruction-cache misses are from a fetch trace of 300 to 490 frames
(from frame 1080, 1200 and 1080), a direct-mapped cache simulated over it:
misses are about 3.9, 2.5 and 3.3 ms of the stage; the driver's C alone 0.71,
0.62 and 0.64. What stands out (savings are estimates, nothing is built):

1. *Code in RAM, SMW.* 175 instructions a frame are stepped, some 130 of them
   the sprite routine in RAM. Each asks the bus three or four times and works
   out the next event anew. About 0.8 to 1.0 ms with the design above; Joe &
   Mac 2 steps 15 a frame, Pitfall 42.
2. *The sound clock moved for stores that do not need it.* The driver's C stops
   at each sample edge before its next store (`spc_hle_due`: 386, 411 and 247
   a frame; `spc_hle_advance`: 420, 493 and 512). While `g_apu_vars_plain` is 1
   a store to one of its variables is a plain write that nothing looks at, and
   the edge could wait for the next access that can tell. `due`, `advance`,
   `sync` and `set_stop` are 0.85, 0.76 and 1.10 ms; perhaps half of it.
3. *The beam walks line by line.* `snes_advance_beam` takes a turn for each of
   262 lines and asks the same questions on each, 0.38, 0.24 and 0.33 ms. It
   could go straight to the next line on which something happens. About 0.2.
4. *Pitfall's register reads*: 464 a frame through `spc_hle_io_read`, 385 of
   them by one routine of its driver; with `apu_cpuRead` 0.62 ms. Which
   registers, and whether a shorter path is exact, not looked at. About 0.3.
5. *The front end in SMW*: `dsp_fe_run` 1.0 ms. Explained 2026-12-30: it is the
   work, not a fault. A block of a voice that sounds costs about 8.8 us (820 CPU
   cycles, timers included), and SMW's music plays 76 to 136 of them a
   frame against 2 to 17 in Joe & Mac 2 (`-DN64_FE_PROF`, the first 720 and 780 frames;
   Pitfall not measured this way). Nearly all are audible (0 to 18 a
   frame are not), so parking has nothing left to take. Reading a sample's headers at
   a key on (`walk_make`) and looking for the driver's variables in it, the first
   guesses, are 3 to 20 us a frame. Of a block's time the parts with a timer of their
   own (the record, the envelope, the voice's next event, the first look at the
   block) are half; the rest is the turn round the eight voices for each event and
   the moves between voices. What could still go, not built or measured: a run
   takes some 6 blocks of several voices in the order of their samples; taken
   voice by voice, with the records sorted after, each voice's state would be
   loaded once a run and not once a block. The other way is the S-DSP reading
   the blocks from sound RAM itself, without records.

Interpreting the sound driver could still save at most its misses, 0.6 to 0.7
ms, before its own cost: the answer above stands.

**What could still leave the CPU (2026-12-29; ideas, nothing built).** All
three stages of the default interpreter build (`C8RAM=1`, `PICBUFS=3`), samples
over frames 900 to 1140, ares, ms a frame:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Run stage | 14.18 | 8.28 | 12.52 |
| of it sound (driver, glue, ports, front end) | 4.62 | 3.87 | 5.63 |
| of that the S-DSP front end | 1.68 | 1.04 | 1.07 |
| of that moving the sound clock (`due`, `advance`, `sync`, `set_stop`) | 0.89 | 0.73 | 1.00 |
| PPU stage: which sprites are on which line | 0.83 | 0.35 | 0.89 |
| Present: the sound output's resampling (`RtlRenderAudio`) | 0.62 | 0.62 | 0.57 |
| Present: drawing the timing text | 0.20 | 0.15 | 0.19 |

1. ~~*Resampling the finished sound*~~: built (`AUDIORATE=1`), below; removed since.
2. *The front end*: the RSP reads sample blocks from sound RAM itself
   ([DSP_FRONT_END.md](DSP_FRONT_END.md), item 5: "decide after 3", and 3 is
   built). It changes the microcode, and the RSP's load must be measured.
3. ~~*Sprites by line*~~: whole runs of quiet lines in one step
   ([PPU_DESIGN.md](PPU_DESIGN.md), "Runs of quiet lines", 2026-12-31).
4. ~~*The timing text*~~ off in ordinary builds (`STATUSLINE=0`), below.

The SPC700 itself on the RSP was built and removed in November
([RED_DESIGN.md](RED_DESIGN.md)); this is not that again. SMW on the console
has about 22.5 ms of CPU work a frame, 5.8 too many for 60: these do not close
that alone.

**Sound sent as it is, and no timing text (2026-12-29).** `STATUSLINE=0`, the
default by owner decision, leaves the two times off the screen (the measuring
displays bring their own). `AUDIORATE=1` (removed 2026-12-31, never listened to: the RSP
resamples since, which left it nothing to save)
sends every finished sample once, in order, and the same servo as before sets
`AI_DACRATE` in place of a resampling ratio: steps of 0.066%, about a hundredth
of a semitone, some 2.6 a second in a model of ten minutes at full speed, with
the same cushion as the resampler. ares, play windows after 480, ms a frame:

| | Present: with text | `STATUSLINE=0` | and `AUDIORATE=1` | Whole frame, first and last |
|---|---:|---:|---:|---:|
| SMW | 3.38 | 2.72 | 2.37 | 21.71, 21.82 |
| Joe & Mac 2 | 5.88 | 5.42 | 5.13 | 20.32, 20.03 |
| Pitfall | 2.68 | 2.31 | 2.10 | 17.86, 17.38 |

With `AUDIORATE=1` the run stage is 0.02 to 0.11 longer (Pitfall's loading 0.4;
not explained). State: 207, 307 and 187 frames compared, none differ. 900,000
samples compared with the S-DSP's: none differ. Not run: a console, by ear.

**The picture takes the RSP 16 ms, and the CPU waits for it (2026-12-29).** SMW
gained nothing from the above: the wait before building a picture
(`n64_ppu_present_sync`) grew from 1.8 to 2.3 ms. It is 2.4 in Joe & Mac 2 and
nothing in Pitfall. From a picture's first drawing command to its last being
done takes 13 to 17 ms in SMW, 16 to 17 in Joe & Mac 2 and 8 to 9 in Pitfall,
in ares, which charges no time for the RDP's pixels; sound batches share the
RSP. Until that is shorter, or a second set of what the drawing reads (planes,
palettes, VRAM snapshot) lets the CPU build meanwhile, part of any CPU time
saved in those two games becomes waiting, and work moved to the RSP makes it
longer. With 16 to 17 ms it is itself about a whole frame at 60. Not known: how
much of it is the scene, sound, or waiting in the queue. (Known since
2026-12-31, next: the RSP is idle for a third to a half of a frame.)

**Where a frame goes, CPU and RSP (2026-12-31).** The default build after the layout
search, `d2d777d`; ares, frames 900 to 1140, ms a frame. CPU: samples every 0.25 ms
(`PROFILE=1`, which adds a little).

| CPU | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| 65816: interpreter and its loop | 6.43 | 2.56 | 3.22 |
| 65816: single steps, bus and registers | 1.26 | 0.71 | 1.65 |
| Clock, beam, events | 0.85 | 0.55 | 0.90 |
| Sound: driver, ports, sound RAM, clock | 3.04 | 3.45 | 4.69 |
| Sound: S-DSP front end | 2.19 | 1.38 | 1.52 |
| DMA, writes to the PPU | 1.16 | 0.30 | 1.04 |
| Shared (`memset`, cache writebacks, ...) | 0.83 | 0.65 | 0.66 |
| **Run stage** | 15.76 | 9.59 | 13.69 |
| **PPU stage** | 3.97 | 3.15 | 3.25 |
| of it sprites by line (`line_sprites`; the stage is 1.1 to 1.6 less since, same day) | 0.68 | 0.28 | 0.68 |
| of it HDMA (`dma_doHdma`) | 0.68 | 0.24 | 0.24 |
| **Present** (Joe & Mac 2: some 3 of it waiting for the screen) | 2.28 | 4.77 | 1.76 |
| of it resampling the sound (on the RSP since, same day) | 0.62 | 0.62 | 0.63 |

RSP: every clock, counted in ares (a local patch of `RSP::main`, by overlay and
block); the frame times are the same with it.

| RSP | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| A frame | 19.4 | 17.0 | 17.5 |
| Scene (`rsp_scene`) | 7.2 | 3.1 | 4.1 |
| S-DSP (`rsp_snesdsp_ne`) | 5.6 | 4.5 | 4.4 |
| rdpq, tiles, VRAM copy | 1.1 | 0.5 | 0.5 |
| **Idle** | 5.5 | 9.0 | 8.5 |

ares charges no time for the RDP's pixels, so waits of the RSP for the RDP are not in
this. The console's one reading of the RDP is 9.5 ms busy (SMW, 2026-12-29).

*The scene walks each layer twice*, once a priority. Map entries a frame:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Visited | 6,849 | 3,031 | 3,581 |
| Of the priority asked for | 3,426 | 1,516 | 1,792 |
| Drawn (not empty) | 1,684 | 485 | 1,062 |

An entry of the wrong priority costs about 0.34 us: 1.2, 0.5 and 0.6 ms a frame that
one walk with two lists would save (estimated; built another way the same day, 2.1,
0.9 and 1.2 ms: [PPU_DESIGN.md](PPU_DESIGN.md), "The scene's walk"). It shortens the RSP's frame, not the
CPU's, which hardly waits for the picture now (SMW 0.0, Pitfall 0.3 ms on `AVG`): it
is room for work to move there.

**What is left in the sound, and what could move to the RSP (2026-12-31).** The default build `6b9bfcd`, ares, frames 900 to 1140, ms a frame
(`PROFILE=1`, which adds a little):

| CPU | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Moving the sound clock on (`spc_hle_advance`, `due`, `set_stop`, `sync`, `run`, timers) | 0.69 | 0.76 | 1.00 |
| Following the voices (the S-DSP front end) | 1.82 | 0.88 | 1.13 |
| Packing batches for the RSP | 0.25 | 0.51 | 0.32 |
| Resampling the finished sound (`RtlRenderAudio`, in present) | 0.63 | 0.61 | 0.62 |

1. ~~*Resampling on the RSP.*~~ Built 2026-12-31, below.
2. ~~*The sound clock by the batch.*~~ Built 2026-12-31: `spc_hle_advance` and the SPC700's
   wait skip count all their sample edges at once up to a batch's end (`apu_dspEdges`,
   `apu.c`), where they called `apu_dspEdge` for each. Exact. Run stage, ms: SMW
   12.93 -> 12.85, Joe & Mac 2 9.40 -> 9.31, Pitfall 11.63 -> 11.55; less than the 0.1 to 0.2
   guessed, since most steps cross only one edge.
3. *The S-DSP on the RSP finding its own samples* ([DSP_FRONT_END.md](DSP_FRONT_END.md),
   item 5): at most 0.8, 0.3 and 0 ms. The wait for the picture that ate SMW's gain
   in that trial is nearly gone since. 16 bytes of its microcode's code memory are free.

3 needs numbers from the console: ares has the RSP idle for 7.5 to
9.7 ms a frame, but there the RSP may spend part of that waiting for the RDP. The whole
sound CPU on the RSP was built and removed in November and is not meant here.

**The resampling on the RSP (2026-12-31).** `n64/rsprsm`: one command makes a buffer of the
output (640 frames, 20 ms) from the S-DSP's ring, by the same linear interpolation as the
CPU, four frames a pass, in 0.16 ms. The CPU keeps the fades and a buffer's last one or two frames,
and no longer drops the ring from its cache (267 lines a frame). The position's fraction
is cut to 16 bits, in the CPU's version too: at most one step of 65,536 from before.

- *Handing a buffer on.* It goes to the output at the next pump, a frame later, once the RSP
  has written its number; some seven more are queued then. Only when two are due at once (a
  slow frame) does the CPU wait.
- *Red's ring, not the picture's queue.* Queued behind the picture's commands it was waited for
  up to some milliseconds at a time (Joe & Mac 2's start: 0.56 ms a frame). In the ring, as the
  S-DSP's batches, hardly.

The sound step (the audio pump), ms a frame, ares:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Play, before -> after | 0.65 -> 0.07 | 0.64 -> 0.07 | 0.67 -> 0.14 (its loading included) |
| To frame 540 | 0.74 -> 0.22 | 0.73 -> 0.23 | 0.72 -> 0.24 |
| Whole frame, play | 17.54 -> 17.23 | 16.65 -> 16.66 | 16.85 -> 16.79 |

Two of the games wait for the screen in most frames, so their whole frame does not show it.

Checked: `rsprsm/test`, 3,000 random runs against the C reference, 0 differ; `-DN64_RSM_CHECK`
makes every buffer of a game again on the CPU, 0 differ. Not yet on the console.

**The driver's pass in one go (`SPCRUN=1`, 2026-12-29; the default with the
lifted driver, owner decision the same day).** The idea was larger than what it gives: 0.2 to 0.6 ms of
run stage. Of the sound's 4.6, 3.9 and 5.7 ms (SMW, Joe & Mac 2, Pitfall) only
1.19, 0.82 and 1.04 is the driver's own C, and the driver stopped at each
sample edge before its next store, so the stops looked like the rest. Counted
in play, a frame:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Stops at sample edges | 315-390 | 410 | 245 |
| Stores to the driver's own variables | 450-570 | 485 | 390 |
| Other stores | 57-65 | 105 | 72 |
| S-DSP writes | 18-41 | 51 | 43 |
| Port reads by the driver (needing the 65816 first) | 15 (≤2) | 36 (≤2) | 235 (≤2) |
| Pass broken off by the 65816 | 3 | 4 | 4 |
| Stops with `SPCRUN=1` | 39-47 | 64 | 55 |

Nearly all the stops were for variables that no voice and no echo can reach
before the next batch (`SPCPLAIN`, [DSP_FRONT_END.md](DSP_FRONT_END.md)). With
`SPCRUN=1` a store to one waits only for the end of the catch-up or of the
batch. Any other store, and a register the S-DSP answers for, first has the
edges before it made (`spc_hle_edge`). No ledger is needed.

The first form was not exact: it let a write to `$F2` (which register is next)
pass without the edges, as if only the driver saw it, but the byte of sound RAM
under the register changes too, and a voice may play it. No game's state showed
it; the made-up driver does. That byte now counts as one of the driver's
variables (`apu_varsAhead`), and while they are plain the write is two stores
and no call.

Milliseconds in ares, play, the same windows; "moved" has the driver's code at
another place in the instruction cache, to tell the change from the layout:

| | Run stage, 0 → 1 | moved, 0 → 1 | CPU busy, 0 → 1 | Whole frame, 0 → 1 |
|---|---:|---:|---:|---:|
| SMW | 12.34 → 11.98 | 12.60 → 12.04 | 18.85 → 18.49 | 21.78 → 21.80 |
| Joe & Mac 2 | 8.89 → 8.68 | 9.11 → 8.80 | 17.11 → 16.92 | 19.62 → 19.56 |
| Pitfall | 11.73 → 11.41 | 12.02 → 11.50 | 17.48 → 17.32 | 17.57 → 17.42 |

With `$F2` corrected the run stage is 11.99, 8.63 and 11.25 ms and the whole
frame 21.83, 19.56 and 17.39.

SMW's and Joe & Mac 2's frames stay as long: the CPU then waits longer for the
last picture's RSP and RDP work (SMW 2.82 → 3.20 ms). What is left of the
sound's cost is not the stopping but the work itself: some 530 sample edges a
frame, the voices followed, the registers.

Checks: state equal to the reference on the three games (207, 307 and 187
frames). `tools/n64/spc_hle/test/run_edge_test.sh`, a made-up driver whose
stores race its voices: 4,448 port replies equal, with their cycles; planted
errors 52 (a pass runs on over a batch's end), 53 (a store a voice may see
does not wait for the edges) and 54 (the byte under `$F2` not looked at) are
caught there; 52 and 53 were **not** by the games' state in the windows tried
(54 not tried there). Not covered, as before: a voice that plays the stack page.
Not run on the console.

**What the drivers spend their instructions on (2026-12-29; ideas, not built).**
Shares of the instructions outside the wait loop, from the coverage explorer's
record (with its made-up input and its loading, so not play alone):

- SMW: a pitch worked out for a voice, nearly one a tick, 26% (half of that in
  one routine that shifts a table value down to its octave); the look at each
  voice for a slide or vibrato, some 25%; the ports 3%.
- Joe & Mac 2: the ten shared registers written again each tick, 13%; the eight
  players and their voices looked at, some 12%; the port exchange 17%.
- Pitfall: one loop, 36%: 21 volume registers compared with where they should be,
  each read back through `$F2` and `$F3`, and moved a step if not. 2% need a step.

Most of it is asking whether there is anything to do. The driver's own C is 0.8
to 1.2 ms a frame, so half of it gone is 0.4 to 0.6. What could be made simpler:

1. Register access (exact, any game): reads of `$F3` for a register that only
   the driver writes, and port reads, made in place like `$F2` now. Joe & Mac 2
   writes the same values again: whether such writes can stay out of the
   S-DSP's log is to be looked at (KON, KOFF and ENDX cannot).
2. Routines that depend on nothing but a register and constants (SMW's
   octave routine: one byte in) could become a table made at build time, found by the
   lifter. About 0.1 ms on SMW, against 512 bytes and more of data cache.
3. A driver written again by hand, for each family of drivers: not general, and
   not exact.
4. **Assembly in place of the C (owner's question, 2026-12-30; not built).**
   Little by itself. The lifted drivers are 112, 92 and 153 KB of MIPS code
   (Joe & Mac 2's from some 3.6 KB of SPC700 code seen), but the bytes are checks,
   not GCC's waste: about a third of the instructions load and store, 12% are
   branches. Tried before in C ([SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md)): fixed
   registers for A, X, Y, SP and the RAM base -2 to +2% of the size, `-Os` 39
   to 43% smaller and slower on two games of three. What would help either way
   is leaving checks out: an indexed read asks if the address is a register
   and if the echo owns the page, 16 to 21% of the instructions run. The
   lifter could prove the first away (SMW's loops have X from 0 to 14), and
   "plain" could cover the reads as it does the stores.
5. Where assembly would save space: a small SPC700 interpreter in the compact
   one's manner, in place of the lifted C. 90% of what runs is 220 to 300
   SPC700 instructions. Built 2026-12-30, next.

**The sound driver interpreted (`SPCDRV=1`, 2026-12-30; the default since the same
day, by owner decision: see "Second round"; the C it is compared with was removed
that day too).** The
driver's own bytes, read from sound RAM an instruction at a time, in place of
the C the lifter makes of them. 159 of the 256 opcodes are assembly
(`spc_int_core.S`: 8.3 KB and a table of 512 bytes at first; now 188 and 12.7 KB, below; a handler ends by going
straight to the next one), and every opcode is in C once (`spc_int.c`, 7 KB),
where a handler goes with what is not plain. A, X, Y, SP, the flags, the clock
and the place in the code stay in registers. The host (`spc_hle.inc`) is the
same: the wait skipped, a pass stopped and gone on with, `SPCRUN`, `SPCPLAIN`.
What still comes from the game's record is the description (where the main
loop waits) and the list of the driver's variables; code the record has not
seen runs too, where the C hands over to the SPC700. A pass that reads the
ports over 1,024 times is an upload: the SPC700 goes on with it (first tried
without: Pitfall's loading 240 ms a frame in place of 57).

Exact: state 207, 307 and 187 frames, 0 differ. The program is 105, 72 and
138 KB smaller. Slower (ares, play, ms a frame; the same frames):

| | run stage, C | interpreted | whole frame, C | interpreted |
|---|---|---|---|---|
| Super Mario World | 12.66 | 13.66 | 21.67 | 21.82 |
| Joe & Mac 2 | 9.05 | 10.27 | 20.66 | 20.91 |
| Pitfall | 11.74 | 14.44 | 17.76 | 19.67 |

(SMW and Joe & Mac 2 wait for the previous picture, which hides most of it.)
The first version was 0.6 to 1.0 ms slower still: it went to C for each
register access.

Why: 3,600 (Joe & Mac 2) to 4,400 (Pitfall) SPC700 instructions a frame at
31 to 39 cycles each, by the profile (frames 900 to 1,100), against 20 to 25
for the C. The interpreter's own time is 1.2 and 1.8 ms, the C's 0.75 and
1.16. The lifted drivers do not fill the cache as Tier 1's 65816 code did: what runs
of them in a pass is small. The rest of the difference is outside the
interpreter; the cache is part of it: the block lies on lines the sound
functions share (0 to 203), as the 65816's handlers have the others. Two other
places for it (lines 250 and 380) were worse by 0.1 to 1.0 ms.

**Second round (2026-12-30): a third fewer cycles.** The figures above were
taken by sampling, and too low. Counted at every instruction (ares's
interpreter, frames 900 to 960), cycles per SPC700 instruction in the
assembly:

| | first version | now | of which instructions | I-cache | D-cache | other |
|---|---|---|---|---|---|---|
| Super Mario World | 44.0 | 33.7 | 20.0 | 8.4 | 4.2 | 1.2 |
| Joe & Mac 2 | 47.8 | 33.8 | 22.1 | 6.3 | 4.2 | 1.2 |
| Pitfall | 60.1 | 40.6 | 23.7 | 9.3 | 6.3 | 1.3 |

What was done:
- **Slots.** Each opcode's handler is one cache line at `spci_base + 32 *
  opcode`: no table (a load, its stall and its data-cache line), and one line
  to fetch instead of two halves. What does not fit goes on in shared endings.
- **Registers answered in place.** A port already read in the turn reads the
  same until the host says otherwise (`spc_hle_ports_min`); `$F2` and most of
  `$F3` are plain bytes. Pitfall reads registers 540 times a frame, 241 of them
  a port it has just read; each took over 100 instructions in C.
- **29 more opcodes** in assembly (188 of 256): none of the three games goes to
  C for one more than about 5 times a frame.
- **Positions of its own** (`n64/icache_pos_compact_spcint.txt`), searched with
  the block in the picture and with every miss counted (`ARES_TIMING.md`,
  "Misses ares does not count").

Against the lifted C, both with newly searched positions, every miss counted
(ms a frame, the same frames):

| | run stage, C | interpreted | whole frame, C | interpreted |
|---|---|---|---|---|
| Super Mario World, play | 13.09 | 13.47 | 21.72 | 21.85 |
| Joe & Mac 2, play | 9.23 | 9.74 | 20.61 | 20.65 |
| Pitfall, play | 12.01 | 12.73 | 17.91 | 18.38 |
| Pitfall, loading (2 windows) | 63.84 | 65.46 | 70.65 | 72.21 |

(Those are the interpreter build, `COMPACT=1`. In the Tier 1 build the same default
costs 0.5 to 0.8 ms of run stage in play, and the whole frame 0.6 in Joe & Mac 2 and
Pitfall; the block has no place of its own in that build's layout.)

So the distance went from 1.0, 1.2 and 2.7 ms of run stage to 0.4, 0.5 and 0.7. It
is still behind, and the C did not get slower: it simply does less for each
SPC700 instruction, and what runs of it in a pass is small enough for the cache.

What is left, small: the test for the register page in each direct-page
access; stores that are not to the driver's variables (100 to 180 a frame, about 100
instructions each in the host, which must ask whether a voice or the echo may
read the byte: the lifted C pays that too); the V flag in a register.

**Why the C is still faster (the owner's question, 2026-12-30).** It does miss
the instruction cache more, 1.5 to 2 times as often. It makes up for that by running a third as many
instructions. Per SPC700 instruction, in the driver's own code (frames 900 to
960, both with their new positions):

| | cycles | instructions | I-cache | D-cache | lines touched | size |
|---|---|---|---|---|---|---|
| Super Mario World, C | 28.0 | 7.5 | 17.2 | 1.9 | 1,263 | 110 KB |
| interpreted | 33.7 | 20.0 | 8.4 | 4.2 | 211 | 12 KB |
| Joe & Mac 2, C | 18.2 | 6.8 | 9.6 | 1.1 | 179 | 89 KB |
| interpreted | 33.8 | 22.1 | 6.3 | 4.2 | 122 | 12 KB |
| Pitfall, C | 24.0 | 7.6 | 13.6 | 2.1 | 1,308 | 149 KB |
| interpreted | 40.6 | 23.7 | 9.3 | 6.3 | 216 | 12 KB |

- The lifter has done at build time what the interpreter does each time: the
  opcode fetched and jumped to, operands read, the address made, the question
  whether it is a register, flags kept that nothing reads, cycles counted
  (the C counts them once for a stretch).
- The driver's code is data to the interpreter, so it adds D-cache misses.
- The interpreter's cache misses do not go to zero either: other code (the host's C, the
  65816) runs between its passes and takes its lines, so each pass starts partly cold.
- Unlike the 65816, where the same exchange was worth it: a sound driver
  is small and spends its time in a few routines. 90% of what the C runs is in
  104 to 297 lines (3 to 9 KB), which a 16 KB cache mostly holds.

The driver itself is the smaller part of the sound's cost: 1.1 to 1.9 ms of
3.8 to 5.0 in that profile. The other 2.7 to 3.1 ms is the host, the same for either form:
SPC time moved forward, the ports, stores checked, the front end of the S-DSP
(`dsp_fe_run` 1.0 ms in Super Mario World, whose music plays more blocks, 0.13 to
0.15 in the others).

**A driver the build does not know (2026-12-30, built).** The interpreter takes
nothing from the build's record but the list of variables, and that only for
speed. No description is made for it any more; a game without a record gets it
too. What the description said is found while the game runs (`spc_hle.inc`):
1. *Where the main loop waits* (`spc_hle_watch`). While the SPC700 has the
   driver, it is stepped now and then, as it was before; the wait is a place
   come back to by a branch with every register as it was less than 1,000
   cycles before, a timer's count having been read as 0 in between. Without the
   1,000 cycles, Joe & Mac 2's was taken for a search loop run once a tick.
2. *What it is* (`spc_hle_look`), looked at each time the driver is back there:
   the read of a count into Y and a `BEQ` back is not run at all, only its end
   worked out; any other is a loop that polls, run a turn at a time and skipped
   while nothing it read changes.
3. *That it is the wrong one, or gone.* A wrong one is slow and not wrong: a
   pass goes from there until it is back there, whatever it does. One not back
   within 200,000 cycles is given up, the SPC700 goes on, and is watched again.
   So a driver loaded over another needs nothing said.

Two faults came to light on the way:
- The assembly saw the wait only where a branch led to it. Joe & Mac 2's
  driver falls into its wait and, when a tick takes longer than the timer's
  period, never turns back there: a pass then went on through all the ticks
  that followed, until it was handed over, 26 times in 1,800 frames. Now the read
  of the count itself looks (a slow way already, so free for the others): 0.
- A driver that stops itself in a loop with no access would have kept the
  interpreter in it for good (`spci_far`: the catch-up's end is looked for).

Exact: state 0 differ on the three games (207, 307, 187 frames). Frame, before
and after: SMW 21.77 and 21.81 ms, Joe & Mac 2 20.64 and 20.62, Pitfall 18.37 and
18.31, its loading 72.21 and 72.99. With no record at all: 22.57, 21.14, 20.63 and
74.75: every store then waits for the sample edges before it, as no address is
known to be a variable. State the same as the SPC700's there too (Pitfall's
against `SPCDRV=0`: `FESKIP` skips nothing without the list, and so `$53` is as
the S-DSP has it). To find the variables while the game runs, as the wait is
found, closes that: built next ("The driver's variables learned", below).

Not covered: code run from a page the echo writes. The interpreter reads
instructions straight from sound RAM, where the S-DSP's newest bytes may still
be missing. A driver would have to run its own echo as code.

**The driver's variables learned while it runs (owner decision 2026-12-30).** The
build made the list of them from its
explorer's record. It was the last thing an interpreter build (`COMPACT=1`) took
from the explorer: such a build now runs no explorer and needs no record.
The figures below are against that list, which is gone with the C.
- *What is learned*: an address that a store names in the instruction itself
  (`d` or `!a`), the build's own rule. One sighting is enough: it is a fact, not
  a weight.
- *What it costs*: nothing in the quick path. A store to an address not on the
  list goes through C already (`spci_store`, `st`), and `learn` (`spc_int.c`) notes
  it there. Once known it does not come there for that reason again.
- *Why a wrong one is slow, not wrong*: with each new one `g_apu_vars_plain` goes
  back to "not known", so whether a voice or the echo can reach any of them is
  asked before the next plain store.
- *Another driver*: the list is emptied when the wait loop is found elsewhere.
- *Not built*: taking out an address a voice often reads near, which keeps every
  variable's stores from being plain; keeping the list in a save.

| | Super Mario World | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| on the build's list | 79 | 67 | 135 |
| learned in 75 s | 66 | 59 | 115 |
| of them not on the build's list | 0 | 1 | 2 |
| seconds from the first to 90 % / all | 6.8 / 12.3 | 10.6 / 11.9 | 12.3 / 16.7 |
| frame in play, the build's list | 21.81 ms | 19.89 | 17.82 |
| frame in play, learned, no record | 21.82 ms | 19.94 | 17.91 |

The seconds are mostly the game's: a variable is met when the driver first uses
it, with the first music or effect. Window by window no stretch at the start is
slower than with the build's list, so nothing would be won by a save. (With the
list empty for good, play took 22.57, 21.14 and 20.63 ms.)

State with no record: 207, 307 and 187 frames, none differ from the usual
reference, sound RAM included; with `FESKIP=0` Pitfall is as `SPCDRV=0` in 316 of
316. With `SPCPLAIN=2` none of 1.7 million plain stores was wrong.

*`FESKIP=1` goes by the learned list too.* It is the one use that changes a
result (a silent voice's end bit: Pitfall's `$53`), and that now depends on when an
address was first stored to. It is the same in every run of a ROM, for nothing is
kept between runs, and was the same as with the build's list in the frames
compared. `FESKIP=0` is exact, and costs Pitfall 3.1 ms a frame in play (20.85
against 17.77 with the build's list; 21.02 against 17.86 learned) and 2.1 in its
loading; the other two games nothing. Decided 2026-12-30: it stays on.

**Is the SPC700 emulator still needed? (the owner's question, 2026-12-30.)** (No longer, since
2027-01-01: "The SPC700 emulator removed", below.) Then: yes,
for what is left to it: the boot ROM and the upload; a driver's start-up, until
its main loop is found; a pass that reads the ports over 1,024 times (a transfer);
`PUSH PSW`, `POP PSW`, `DAA`, `DAS`, `RETI`, `BRK`, `SLEEP`, `STOP` and code in the boot
ROM's place; and while the echo is on the direct page, the stack or the wait.
To do without it the interpreter needs those opcodes, the boot ROM, a start
from any address and the emulator's quick ways through a transfer (its
translator, and the 65816 and it run in turns), or loading gets slower.

**One interpreter for both processors? (the owner's question, 2026-12-30.)**
No: merging the code would save next to nothing, and what it promises is had by
placing the two together.
- They have little to share. The 65816's handlers work on lists decoded ahead,
  16-bit registers and banks; the SPC700's on raw bytes, 8-bit registers and one
  64 KB page. A handler for both would have to ask which processor it is.
- They are not in each other's way. Control passes between them about 3 times
  a frame, so each has the cache for thousands of instructions at a time.
- The whole of both does not fit (9 KB and 12.7 KB in 16), but only what runs
  counts: in 60 frames the SPC700's block touches 84 to 123 of the cache's 512
  lines, the 65816's 115 to 262.
- What threw the SPC700's lines out was neither: it was the C both call (port
  writes, the front end of the sound chip, the host's clock). Against that a
  joint layout helps, and that is what the new positions are.

Tests: `tools/n64/spc_hle/test/run_int_test.sh [CASES] [SEED]` (in a MIPS
emulator: assembly, C and SPC700 over made-up code), `plants_int.sh` (42
deliberate errors in it, all caught), `INT=1 run_edge_test.sh` (the C half in
the host, on the developer's machine; with `LEARN=1 GEN=make_learn_test.py`, a
variable learned in a voice's way) and `run_swap_test.sh` (the same with four
drivers loaded one over the other; both part of `tests/run_c_tests.sh`).

**Can the list of positions be short? (the owner's question, 2026-12-30.)**
Yes, but not simpler: a short list is as good in play, and still has to be
searched for in traces. The list (`icache_pos_compact_spcint.txt`) places 478
functions in this build. Whole frame, ms, in ares; "no positions" is
`ICACHE_POS=` with an empty list:

| | today's list | 200 functions, new search | all, new search | no positions |
|---|---|---|---|---|
| Super Mario World, play (9 windows) | 19.4 | 19.4 | - | 25.3 |
| Joe & Mac 2, play (15) | 17.4 | 17.3 | - | 18.9 |
| Pitfall, play (11) | 18.0 | 18.0 | - | 21.4 |
| the same three, all windows (12, 17, 10) | 19.9, 17.5, 18.0 | 19.8, 17.4, 18.0 | 19.5, 17.3, 17.8 | - |
| first 120 frames | 84, 87, 101 | 85, 86, 102 | 83, 85, 107 | 127, 144, 140 |
| frames 121 to 480 | 33, 40, 45 | 33, 39, 47 | 33, 39, 48 | 41, 53, 57 |

- The busiest 120 functions alone, searched: play +0.9, 0.0 and +0.5 ms.
- A rule without a search (busiest first, back to back; simulated, 60 or 120
  functions) misses about as often as no positions at all.
- **A search breaks what its traces do not show.** The first search had no
  trace of Joe & Mac 2's and Pitfall's first 60 frames; there its lists cost
  60 to 105 ms a frame (113 -> 175 to 216, 146 -> 221 to 249): two functions
  that call each other, on the same lines. With those traces added this was
  gone, and another window without one (Pitfall, 180 to 240) got 7 to 16 ms
  slower. Simulated, a list searched without a game's traces misses up to 2.4
  times as often in that game's start. Today's list has the same blind spots,
  in code nobody has traced.
- So the list stays as it is until the code settles, and is then searched for
  once, with traces from every game's start, loading and play. Done 2026-12-31, with
  300 functions ([WORKLOG](WORKLOG_2026-11.md), "The layout searched once more").

What would make the list matter less is fewer busy lines. In a second of play
the 200 busiest functions cover 3200 to 3800 cache lines, of which 650 to 1000
(20 to 27%) run 20 times a frame or more; the cache has 512. The rest is rare
paths between the busy ones, which every position has to carry along. Splitting
rare paths out of a big function (as `n64_ppu_build_line`, 2026-12-30) is worth
it for that; cutting busy code into many small functions is not: the busy lines
stay as many, plus calls. The largest by lines that rarely run: `spci` (the
SPC700 interpreter; about 300 of 400), `PpuDrawVisibleLine` (221 of 235),
`n64_ppu_draw_and_show` (about 200 of 214).

**Replies as a list with times (the owner's idea, 2026-12-29; not built).** The
65816's writes to the sound ports are already one (`portQueue`: value, port and
the SPC700's cycle). The replies (`outPorts`) are four single values, so a read
first brings the SPC700 to that moment. With the replies in a list too, the
driver could run ahead and a read look up what stood there at its time. It can
be exact if the driver stops at a port read later than the 65816's present,
since that write may still come. In play it has little to save: the 65816 reads
the ports 0 to 2 times a frame, and the replies hardly change. In loading,
where the two talk all the time, the driver would stop at every such read;
`PORTAHEAD` already covers the waits there.

The other way is sound by the tick, without a clock (not exact). Its first cut
on `hle-draft` (`SNDFRAME=1`, 2026-12-16) was slower: run stage +0.2, +20 and
+66%, with only the first of its four steps built; why was not looked into.

**Next**, by what it should give:
1. ~~Skipping the laps of a wait on `$4212`.~~ Done, above.
2. **The unpacking loops** (Pitfall, frame 750): now 4% behind Tier 1 at most
   (window 720). Joined handlers for frequent pairs.
3. The other single steps: `PLP`, `PLD`, `JML [a]`. (~~`JSR (a,X)`~~: done 2026-12-31.)
4. ~~The block moves, which go back to the lean loop.~~ Done, above.
5. Lists for code in WRAM that stays as it is (SMW's 128 `STA`s a frame).
6. ~~One loop around the interpreter instead of two.~~ Done, above; the freed
   FPU registers are still to be used, and the first seconds to be won back.
7. Rows of register writes in one trip.

Today's interpreter alone (`TIER1=0 JIT816=0`) takes about four times the run
time of the first compact one on SMW and Joe & Mac 2; its Pitfall build
stops while loading the ROM (the ROM was not paged there; it is in every build since 2026-12-30).

**Tests.** `tools/n64/compact/run.sh ROM [N] [SEED]` (until 2026-12-31 with the explorer's `cov.bin` too) builds the
interpreter for MIPS and runs it in an emulator (qemu-user-static) over a
game's own code, from random registers and memory, against interp816:
registers, flags, clock, WRAM, hardware accesses and their clocks, the last
pc, the progress rule and its table. `CP_ONE=1` keeps runs to an instruction
or two, so that a failure names its own. `plants.sh ROM cov.bin` puts 65
deliberate errors in, one at a time. Each is caught on at least one game; no
game shows all (8,000 runs each: SMW 46, Joe & Mac 2 47, Pitfall 47, and one
in the block moves only since the test also makes them with 8-bit X and Y,
then on all three at 20,000).

What the test cannot see: `c8_run`, `c8_step` and `c8_reg` as the N64 build
has them (it has models of the last two). The state checks cover those.

**Against Tier 1, as the default (2026-12-30, `aabbdb1`).** One source state,
`COMPACT=0 TIER1=1` (explorer's record given) against the default, ares, one
run a build, the 60-frame windows both reached after frame 480 (Pitfall's up
to 4560). Run / drawing / display / whole frame, ms:

| | windows | Tier 1 | the interpreter |
|---|---:|---:|---:|
| SMW | 25 | 23.4 / 4.8 / 2.8 / 31.0 | 13.8 / 5.4 / 2.7 / 21.9 |
| Joe & Mac 2 | 31 | 13.8 / 4.8 / 5.4 / 23.9 | 10.0 / 5.9 / 5.7 / 21.7 |
| Pitfall, play | 61 | 20.3 / 4.2 / 2.3 / 26.8 | 14.2 / 4.0 / 2.4 / 20.5 |
| Pitfall, loading | 7 | 133.7 / 4.7 / 3.1 / 141.5 | 58.4 / 4.5 / 2.8 / 65.6 |

The interpreter's whole frame is the shorter in every one of these windows.
Its drawing is the longer in SMW and Joe & Mac 2, by 0.6 and 1.1 ms; why is not
looked at (the two builds place the drawing code differently).

*Pitfall's waterfall scene, from about frame 4620.* Drawing takes 38 to 46 ms
and display some 30 in the interpreter build, 31 to 35 and some 30 in Tier 1's:
88 to 99 ms a frame against 84 to 95, the only windows where Tier 1 is
ahead. The interpreter build logs 17 to 18 ms a frame of waiting for the last
frame's RSP and RDP work there, against 0 before the scene. (Later that day: it was
the composer of two-screen colour math, the CPU waiting for the RSP; Tier 1's longer
run stage probably hid part of that wait. Such a scene is blended by the RDP
now: [PPU_DESIGN.md](PPU_DESIGN.md), "One background at 50%", which also has
newer frame times than the table above.)

### Is the CPU done? An audit (2026-12-31)

Owner's question before turning to the graphics. Default build `b985a28`, ares. **Not yet:**
three things of a known cause were left (two are done since, below), and one game's level is far over 16.7 ms.

**The CPU's own work a frame**, without waits (ms, made-up pad input; the build has the
frame log on, which adds a little):

| | run | draw | send | all | over 16.7 ms |
|---|---:|---:|---:|---:|---:|
| SMW, the "Welcome" message (1080-1199) | 12.1 | 2.8 | 4.1 | 19.1 | 100% |
| SMW, map and what is round it (1800-2159) | 13.4-14.5 | 2.5-2.8 | 3.4-4.1 | 19.9-21.2 | 97-99% |
| Joe & Mac 2, a level (3000-3239) | 12.6-12.9 | 2.5-2.7 | 1.7-1.8 | 16.9-17.6 | 46-73% |
| Pitfall, a level (2640-2879) | 20.5-22.3 | 2.8-2.9 | 1.4-1.5 | 24.9-26.8 | 93-100% |

The pad script never got SMW into free play in a level, so that is not measured. The windows
used until now (900-1140, no pad) are light for Pitfall: its run stage is 13.4 there.

**Where the run stage goes** (PC samples, ms a frame; sampling adds a little):

| | SMW 900 | Joe & Mac 2, 900 | Pitfall 900 | Joe & Mac 2, 3000 | Pitfall 2640 |
|---|---:|---:|---:|---:|---:|
| 65816: interpreter | 5.98 | 2.46 | 3.05 | 5.64 | 8.14 |
| 65816: single steps, bus and registers | 1.51 | 0.84 | 1.86 | 1.32 | 4.66 |
| Sound: driver, ports, RAM, clock | 2.40 | 2.74 | 3.52 | 3.00 | 4.09 |
| Sound: S-DSP front end | 1.81 | 1.15 | 1.30 | 1.53 | 1.95 |
| DMA, PPU registers, HDMA | 1.15 | 0.30 | 0.97 | 0.56 | 1.98 |
| Clock, beam, events | 0.75 | 0.41 | 0.68 | 0.51 | 0.94 |
| Shared | 1.76 | 1.34 | 1.90 | 1.83 | 2.52 |

The interpreter itself is where it was: about 94 cycles an instruction in SMW (5,970 a frame) and
87 in Pitfall (3,270). The rest is flat, but for these:

1. **Sound uploads (loading).** SMW is at some 90 ms a frame (554-573). A frame there reads or
   writes `$2140` 1,830 times and nothing else: 29 us each, 54 of the 90 ms. The loop
   (`CMP $2140`, `BNE`, `INC A`, `STA $2140`) sends one byte a turn and waits for its echo, so
   the 65816 and the SPC700's emulator change places three times a byte. Pitfall's loading has the
   same loop at another address: 568 a frame, 16 of its some 45 ms. Ways to make it
   cheaper: "Sound uploads: what could be done", below; the first is built.
2. ~~**DMA from the cartridge.**~~ Done 2026-12-31. Starting DMA was 3.6 ms a frame in Pitfall's level
   (20 starts), 1.0 to 1.2 in SMW (17): `ppu_dmaRun` asked `cart_read` for each byte. It now finds the
   ROM's place once a stretch. The transfers `dma_bulk` left to the byte-by-byte way were Pitfall's
   to `$2180`, some 17 a frame of about 14 bytes; from ROM they go as a run now (`snes_wmdataRun`).
3. ~~**`JSR (a,X)`** had no handler~~ Done 2026-12-31 (`c8h_jsrx`): 135 steps a frame in Pitfall's level.
   Left as single steps: SMW's `PLP`, `JML [a]` and `STA a,X` to a register, 0.4 to 0.6 ms together.
4. Small, each 0.2 to 0.6 ms: `memset` (0.3 to 0.6 over all stages; it has no place in the
   layout), the HDMA in SMW's drawing stage (0.9 in all).

**What 2 and 3 gave** (whole frame, ms, the same pad input, ares):

| | before | with 2 | with 2 and 3 |
|---|---:|---:|---:|
| Pitfall, level (2640-2880) | 25.50 | 23.95 | 21.30 |
| Pitfall, level (3420-3900) | 26.41 | 24.62 | 21.75 |
| Joe & Mac 2, level (3000-3120) | 16.82 | 16.80 | 16.70 |
| SMW, map and what is round it (1860-2280) | 21.62 | 21.62 | 21.83 |

**The price of 3 is in loading, by layout.** With it an upload's frames got 10% slower (Pitfall 540:
55.2 -> 60.8 ms) though the game's and the sound CPU's work was the same. `c8h_port` and `bridge_reg_read` share cache
lines and both run for every byte; the new code moved the one by 3 lines, and changed what the
compiler puts inside the other. Putting back only one of the two gave little (60.8, 60.0), both
58.8: that is what is built (`bridge_timing_bus_on` out of line, a gap in `compact_order.ld`).
The rest was not found; `c8h_poll`, 3 lines off its old place, is the suspect. Left so, because the ways below would write
these functions anew. (They did, the next day: way 1 below more than takes it back.)

Nothing here brings SMW to 16.7: its send stage (4 ms) is the picture's. After this, what is left of the
CPU is the interpreter's cost an instruction, the sound driver and the uploads, each a design question and
not a leak. The console's own numbers (TODO, section 1) may change the order.

### Where play goes: the owner's sessions, profiled (2027-01-01)

Build `72b2d17`, ares, the console sessions of 2027-01-01 replayed: SMW frames 4500-5399, Pitfall 2040-2939, both in a level. PC samples
every 499 us; cache misses from the ares profilers on the replay ROMs of `312230d` (the same run stage code), at 48 cycles an
instruction miss and 40 a data miss. Sampling adds some 8%: without it the run stage is 16.2 and 17.5 ms here. ms a frame:

| | SMW | I-miss | D-miss | Pitfall | I-miss | D-miss |
|---|---:|---:|---:|---:|---:|---:|
| 65816: handlers (assembly) | 4.02 | 0.90 | 1.22 | 4.09 | 0.55 | 0.86 |
| 65816: the C side | 2.91 | 1.05 | 0.39 | 2.45 | 0.67 | 0.24 |
| 65816: single steps and the bus | 2.19 | 0.86 | 0.19 | 1.79 | 0.74 | 0.12 |
| Sound CPU: instructions | 1.34 | 0.33 | 0.15 | 2.38 | 0.60 | 0.22 |
| Sound CPU: running it, ports, clock | 1.16 | 0.52 | 0.16 | 2.29 | 0.79 | 0.21 |
| S-DSP front end | 2.27 | 0.38 | 0.35 | 2.21 | 0.71 | 0.26 |
| DMA, HDMA | 0.97 | 0.17 | 0.12 | 1.32 | 0.27 | 0.16 |
| PPU and other registers | 0.69 | 0.24 | 0.11 | 0.70 | 0.22 | 0.10 |
| Clock, beam, events | 0.91 | 0.20 | 0.05 | 0.84 | 0.21 | 0.04 |
| memcpy, memset, cache, queue; other | 1.09 | | | 0.83 | | |
| all | 17.55 | 4.96 | 2.8 | 18.90 | 5.18 | 2.2 |

(The data misses are counted over all stages and given to the function; the last row but one is shared with drawing, so its are left out.)
No function is over 1.3 ms. Instruction misses are spread too: the largest is `c8_loop`, 0.2. Of the data misses, the decoded
instructions (`s_c8_ops`) are the most: 2,165 of SMW's 8,378 a frame, 1,293 of Pitfall's 7,157.

What has a cause of its own. **The gains are estimates, except where "built" gives what was measured:**

1. **DMA's word loops** (`ppu_dmaRun`), 0.60 and 0.62 ms. SMW sends 1,400 bytes a frame, some 80 cycles a word: each
   word reads and stores the PPU's pointer, step and counters anew. In registers over the run, and palette bytes by the word: 0.3 to 0.4 in both.
   **Built 2027-01-01** (video, sprite and palette memory; `tests/ppu/ppu_dma_run_test.c` against the bytes one at a time). Run stage with
   the pad: SMW 12.50 to 12.34 ms, Pitfall 14.94 to 14.88, Joe & Mac 2 10.93 to 10.87: **half the estimate or less.**
2. **The sound front end's upkeep.** `dsp_fe_run` is 1.25 ms in SMW, 0.28 of it copying each block's nine bytes one at a time
   (0.2 to win). In Pitfall, planning the watch on what voices may read (`apu_feLagPlan`, `apu_feWatchRange` and the `memset` of the
   whole map) is some 0.6: clear only what was set, 0.2.
   **Tried 2027-01-01, dropped: no gain** (SMW -0.03 to -0.04 ms, Pitfall +0.01 to +0.06, Joe & Mac 2 -0.01 to -0.02). Both were the cache, not
   the instructions: the block's bytes and the map's lines have to be fetched either way, and with eight voices most of the map is set again at once.
3. **The beam's walk** (`snes_advance_beam`, `snes_sync_master_clock`), 0.79 and 0.71 ms: a line at a time, each with every check.
   Straight to the next line on which something happens: 0.3 to 0.5.
   **Built 2027-01-01, another way.** Most walks end on the line they began on, so it is those that had to be cheap: `snes_sync_master_clock`
   now moves the beam itself when it stays on its line and the line has no stop, and only else calls the walk (`snes_sync_far`, which also
   takes lines with nothing on them in one step). Run stage with the pad: SMW 12.34 to 12.11 ms (levels 0.27 less), Joe & Mac 2 10.23 to 10.15,
   Pitfall 14.54 to 14.51. The same test put into the old walk, or larger in this function, **lost** 0.05 and 0.4 to 0.55 in SMW: the
   function had grown over `spci_step`'s lines of the instruction cache. It is 152 bytes now, 220 before.
4. **Single steps.** SMW takes 55 a frame: `PLP` 20, `STA a,X` 17, `BIT a` 12, `JML [a]` 5. Pitfall 12, of them `CMP a` 11.
   Handlers for these: 0.4 to 0.6 in SMW, 0.1 in Pitfall.
   **Built 2027-01-01:** `PLP`; `JMP (a)`, `JMP (a,X)` and `JML [a]` to ROM; `STA a,X`, `STA a,Y` and `STZ a,X` from a register's address on;
   `BIT`, `CMP`, `CPX`, `CPY`, `AND`, `ORA` and `EOR` of a register. Run stage with the pad: SMW 12.11 to 11.78 ms (0.5 to 0.67 less in its
   heavier parts), Joe & Mac 2 10.15 to 10.10, Pitfall 14.51 as before. **A sound port that is tested stays a step**: all of Pitfall's
   `CMP a` are such, and a run that did not end after them kept the port-poll replay from finding the wait (0.06 ms more).
5. **Register accesses**: 122 a frame in SMW, 100 in Pitfall, each through 4 or 5 functions. They are most of the "single steps and the bus"
   and "registers" rows, a third of it instruction misses. A short way for registers that only latch a value (scroll, DMA's own):
   0.5 to 1, the largest and the least certain.

The estimate for all five was 1.7 to 2.5 ms in SMW and 1.4 to 2.2 in Pitfall, half of what each needs (about 4 and 5.5).

**1, 3 and 4 together, on the sessions themselves** (`ff24f7f` against 2027-01-01's build, run stage, ms, ares):

| | before | after | |
|---|---:|---:|---:|
| SMW, the level (4501-5400) | 16.33 | 14.84 | -1.49 |
| SMW, the session from 421 to 5880 | 14.16 | 13.06 | -1.10 |
| Pitfall, the level (2041-2940) | 17.34 | 16.92 | -0.42 |
| Pitfall, the session from 421 to 2940 | 16.17 | 15.94 | -0.23 |

The pad scripts show a third of that in SMW: their play is lighter than a person's. **Measure such work on the sessions too.**
Left of the five is 5, a design question, as the cache misses are.

### What an instruction costs, and a plan to lower it (2027-01-02; steps 1 to 3 built, step 4 tried and taken out)

Counted, not sampled: 60 frames of level, every N64 instruction of the run stage by address, in an ares changed locally to
run its interpreter for that window. Build `67d2987`. SMW (frames 4561-4620) and Pitfall (2461-2520) are the owner's sessions,
Joe & Mac 2 (1201-1260) the pad script. The totals agree with the frame timer (Pitfall 14.56 ms against 14.48).

| Per guest instruction | SMW | Pitfall | Joe & Mac 2 |
|---|---:|---:|---:|
| 65816 instructions a frame, in handlers | 5,256 | 7,309 | 7,452 |
| N64 instructions: handlers / with the C around them | 17.5 / 41.8 | 16.5 / 33.2 | 17.7 / 25.5 |
| Cycles: handlers / with the C around them | 52 / 117 | 36 / 76 | 24 / 43 |
| SPC700 instructions a frame, in handlers | 2,660 | 4,349 | 4,141 |
| N64 instructions: handlers / with running it | 21.6 / 31.9 | 26.1 / 43.7 | 23.9 / 36.2 |
| Cycles: handlers / with running it | 40 / 78 | 46 / 86 | 35 / 62 |

(The front end of the S-DSP is not in it: its work goes by voices and samples, not by instructions. DMA, beam and the
registers' own functions are not in it either.) Of the 65816 handlers' 17 instructions some 9 are the instruction itself with
going on to the next; 2.5 are trips to C and back, 2 branches and calls, 2 entering a run, 1.5 to 2 the loop rule.

**Causes**, by what they cost:
- **A register access is some 1,000 cycles** in SMW (152 a frame, about 1.7 ms with the beam's walk; Pitfall 94, about 1.3 ms):
  `c8h_gen`, `c8_reg`, `bridge_reg_write`, `cpu_write8_hwreg`, `WriteReg`, then the device. Of SMW's 174 byte writes some 77 are
  a DMA channel's registers, which only keep a value, and 58 the PPU's.
- **The loop rule goes to C for nothing.** `c8a_backj` asks `s_port_head_mask` by the low five bits of the address. Bits are
  never cleared, so it fills as a session goes on: 223 of 345 loops back a frame leave for C there in Pitfall, 243 of 781 in
  Joe & Mac 2, 53 of 222 in SMW, some 200 to 280 cycles each, and `c8_back` then finds no such head. (Only half right: step 1 below.)
- `JSR (a,X)` in C: 95 a frame in Pitfall, 310 cycles each. `PLB` and `PLP` in SMW: 42 a frame, 450 to 510 each, and the
  context and the return table looked up besides.
- The lists' data misses (1,823 and 1,231 a frame): 14 and 7 cycles an instruction.

**The plan**, each its own commit, exact. Gains are estimates from the counts, run stage ms, SMW / Pitfall / Joe & Mac 2:
1. **The loop rule's mask**: made again from the eight heads when one is replaced, and by more address bits. 0.14 / 0.5 / 0.4.
   *Built.* Old bits were half of it in Pitfall and none of it in Joe & Mac 2, whose busiest loop shares its low six bits with a
   head that is there: eight heads in 64 bits still stop one loop in eight. So there are two masks, by the low six bits and by the next six, and
   both must be set (one loop in some sixty). Same size in the hot block: the way out to `c8h_back` moved to the late section.
   Run stage, same frames: level of the sessions, SMW 14.84 to 14.70 ms, Pitfall 16.77 to 16.19; pad scripts, whole run, SMW -0.05,
   Pitfall -0.58, Joe & Mac 2 -0.16. No window slower by more than 0.06 ms. A trip saved is worth some 170 cycles, not the 280 of its functions.
   (With the first mask alone the trips saved gave nothing in Pitfall: `c8h_jsrx`, which has no place of its own, slid 64 bytes onto
   `INC16_S`, and the new misses took it all back.)
2. **A short way for registers**: the list's maker knows the register, so it picks a handler for its kind: one that only keeps a
   value (DMA channels, multiplier, WRAM port), and the PPU's. The clock and the pauses once, the beam by its near path, then the
   device; the rest as now. 0.6 to 1.0 / 0.4 to 0.6 / little. To settle first: which of them must see the beam walked before the write
   (HDMA reads the channels' registers).
   *Built*, in two kinds. **A DMA channel's registers that only keep a value (`$43x1`-`$43xA`) are stores like any other**
   (`c8_regs`): the entry holds the host address of the field, its clocks are in the run's price, and no C runs. This is exact
   because nothing reads a channel before the run's event: HDMA run by the beam is an event of each line, and with the beam's HDMA off it reads none.
   Word stores have four small handlers (`c8a_sh`). `$43x0`, and words over two fields, take the second kind. **The PPU's, the WRAM port's and the
   multiplier's** go by `c8h_regw` and `c8_reg_put`: clock and pauses, the beam to now (the journal notes the line), the device, the events kept.
   Not in it: `$2133`, `$4200`, `$4207`-`$420D` (they can move an event), and reads.
   Run stage, same frames: level of the sessions, SMW 14.70 to 14.07 ms, Pitfall 16.19 to 15.67; pad scripts, whole run, SMW -0.52,
   Pitfall -0.06, Joe & Mac 2 -0.15. SMW's loading windows are 0.2 to 0.4 ms a frame slower (code without a place moved); for the layout search at the end.
   A first version with both kinds in C gave 0.17 and nothing: 40% fewer instructions, but the two functions were cold at each access and
   cost 750 cycles there, most of it misses. And one more entry in the handlers' block moved `c8h_port` by 32 bytes: 2 ms a frame more in SMW's
   loading. `compact_order.ld` now gives the code after the handlers a fixed offset.
3. **`JSR (a,X)` in assembly; `PLB` and `PLP` remember their last answer** in the entry. 0.2 / 0.25 / 0.
   *Built.* The C functions stay for the rest: a target not in the return table, a table or stack outside plain memory, another value than
   last time. The place remembered is compared by its context alone; that is enough, because code in RAM is in no hash and no return
   table: the place is always in a list of ROM's, which only a flush takes away, and the entry with it.
   Run stage, same frames, on top of step 2: level of the sessions, SMW 14.08 to 13.67 ms, Pitfall 15.79 to 15.51; pad scripts, whole run, SMW -0.09,
   Pitfall -0.07, Joe & Mac 2 -0.07; no window slower by more than 0.01.
   **Steps 1 to 3 together**, against `67d2987`: level SMW 14.84 to 13.67, Pitfall 16.92 to 15.51; pad scripts, whole run, SMW -0.63,
   Pitfall -0.62, Joe & Mac 2 -0.40; the worst window +0.11 (SMW 3060, loading). (Each pair of numbers is over the frames both runs reached,
   so the same build's level differs a little between comparisons.)
4. **Entries of 4 bytes** where the operand fits 16 bits. A run's clocks go to the transfer that enters it, whose entry is in the
   cache already. 0.2 to 0.35 / 0.15 to 0.25 / small. The largest change (maker, slow copies, every handler's operand), the least certain.
   *Built, exact, not faster, taken out* (commit `1257c20` has it, reverted by the next). Same frames, against step 3, ms:

   | | Run stage | Picture stage |
   |---|---:|---:|
   | SMW, level of the session | 13.67 to 13.57 | 1.87 to 1.91 |
   | Pitfall, level of the session | 15.62 to 15.65 | 2.91 to 3.03 |
   | Joe & Mac 2, pad script | 9.76 to 9.82 | 1.68 to 1.70 |

   The saving was there, but small. Counted over 60 frames, a frame: data misses SMW 462 fewer, Pitfall 278 fewer, Joe & Mac 2 23 more (0.19 / 0.11 / 0 ms);
   N64 instructions 5,800 / 4,600 / 950 more (0.06 / 0.05 / 0.01 ms): a store or read of WRAM adds the base, a taken branch adds its distance, a return
   makes the entry's address from its number. That leaves 0.13 / 0.06 / 0 at best, and the code's moved lines took the rest. The picture stage's
   code is the same; why it is slower was not looked into. Worth another look only if the lists' misses grow.
   What it showed about the layout: **`h_jsrx`, the assembly of `JSR (a,X)`, has no place of its own**. It lies after the last C function of the block, and when
   those grew it landed on `LDA16_IDL` and `INC16_S`: 0.45 ms a frame in Pitfall. The stubs after the forms (`c8a_jsrx`, `c8a_regw`) did the same on
   `c8a_any2`. Before code in the block grows again, give each part an offset in `compact_order.ld` (that commit has one that works).
5. **The sound CPU**: in its handlers little, some 2 to 3 of 24 (one table of pages for the checks an absolute read makes), 0.1 or less.
   What runs it is the larger part (Pitfall: 76,600 N64 instructions a frame for 4,349): fewer stops and plans, not yet designed.

New code takes cache lines too: what is added in assembly must not push the hot handlers out of their lines, and the layout is
searched again once, at the end.

### Sound uploads: what could be done (ways 1 and 5 built, way 2 tried and dropped, 2027-01-01)

**Who receives.** Counted by SPC700 address (`-DSNESRECOMP_SPC_PC_PROFILE`). The sender is the same loop
in SMW and Pitfall. The receivers are three:

| receiver | where | in |
|---|---|---|
| the console's boot ROM (`$FFDA`-`$FFE5`) | the first upload of each game | every SNES |
| a copy of it in the driver, with `!abs` for `dp` (`$130A`-`$1318`) | SMW's later uploads | SMW |
| a loader in page 0 that reads each port twice until both agree (`$003C`-`$0059`) | Pitfall's later uploads | Pitfall |

So neither "the boot ROM's loop" nor one shape of loop covers all. (Later the same day a fourth: Joe & Mac 2's own loader, which takes several
bytes a handshake, with a sender loop of its own.)

**Where a byte's time goes** (SMW, frames 554-573, PC samples): some 39% is the SPC700's own
side, some 44% the change of places (a port's access through the bus, both clocks
converted, the run ahead set up, the event worked out again, three times a byte), and most of the rest the
65816's own loop. A byte is about 28 SPC700 cycles and 150 us of ours.

**Ways**, all exact but the last:
1. *A cheap change of places.* While the 65816 is in a port wait, one small loop owns both sides: it holds
   the SPC700's clock and the 65816's in one unit, puts a write where the SPC700 will see it, runs the
   SPC700 to its next port write and takes the 65816's laps from that, without going through
   the bus, the queue and the event each time. It knows nothing about the receiver, so it serves any
   handshake of any game. It aims at the 44%.
2. *Quiet turns for any receiver.* A turn of a loop that wrote nothing, and read only ports and
   timers that did not change, will be the same turn again. The driver's interpreter
   has this rule already; the SPC700 emulator knows only certain shapes (`apu_native_waitSkip`), and in
   Pitfall's later uploads it skips nothing. One rule for both.
3. *The receiver's loop recognised by its shape and worked out in one step*: the byte stored, the
   echo at its time. Cheapest a byte, but a recogniser for each kind of loop; the table above has
   two kinds in two games. Only if 1 and 2 are not enough.
4. *The upload done at once* (the sound RAM filled, the handshake skipped). Not exact: loading
   would end earlier than on the machine. Was done once for known titles; not for `main`.

5. *A block copied at once, its time charged* (between 3 and 4; owner and agent, 2026-12-31): the
   bytes moved in one step and both CPUs given the exact time the handshake would have taken. Exact if the
   time a byte is known, which needs the sender's and the receiver's loops recognised, as 3 does.

**Way 1, built 2027-01-01: a direct way to the port**, not the one loop sketched above. The 65816's port
read in a wait (`c8_port_rd`) and its port write (`c8_port_wr`, by a handler of its own, `c8h_portw`, which the
list gets when it is made) bring the clock up, convert it with one multiplication where a 64-bit division was
(exact below 2^21 clocks: all tried), run the SPC700 there and take the value, in place of some fourteen
functions. Where a thing it needs does not hold (an interrupt latched, a beam event due, the
queue nearly full, an observer) the old way does it. Nothing in it knows the game or the receiver.

Average run stage of 60 frames, ms, the same pad input, ares:

| | before | after |
|---|---:|---:|
| Pitfall, uploads (481-540, 1141-1200) | 58.81, 59.92 | 40.96, 42.31 |
| Joe & Mac 2, loading (121-180, 1441-1500) | 55.83, 49.89 | 42.97, 40.02 |
| SMW, boot upload (1-60) | 103.63 | 70.33 |
| SMW, loading (421-480, 1621-1680) | 48.32, 53.63 | 35.77, 38.77 |
| Play, all three | | -0.1 to +0.3, most within 0.05 |

Learned on the way:
- **Where the new functions lie decided it.** With the same code and no place chosen, Pitfall's upload was 62.2 (slower
  than before); placed, with the port's other functions, 41.0. Placing: a code-line trace of five windows, `icopt` with
  only those fourteen functions free, the rest held (`icache_pos_compact_spcint.txt`). `snes_refresh_charge` was
  free too at first and went onto `c8h_gen`: up to +0.8 ms in SMW, in windows the traces did not have. It is held.
- **A function that grows moves what follows it in the handlers' block**: `c8h_gen` 144 bytes larger put `c8h_back` five
  lines on, +1.2 ms a frame in Pitfall's level. Hence a handler for the port's stores and a pass of its own
  over a new list (`c8_ports`), not a test in `c8h_gen` or `c8_make`.
- A poll has to leave its port and value in `s_step_port_mask`: the wait replay takes the
  waits that `c8h_port` leaves to it. Without, the state is right and a wait is stepped (34 -> 56 ms).

**Way 2, tried and dropped.** A rule for any loop was built in the SPC700 emulator (same registers and flags at a
backward branch, nothing stored, no port write landed, no timer read that ticked) and run on port
traces of all three games: the replies, the S-DSP's writes, the RAM and the registers were the same, and it saved 32 to
136 of 4.2 to 6.7 million instructions. The guess that Pitfall's loader idles was wrong: between two bytes, 48
SPC700 cycles apart, it makes one turn, all of it work (SMW's: 28). What idling there is,
`apu_native_waitSkip` already takes. So the SPC700's side can only get cheaper by running its instructions
faster, or by 3 or 5.

**Way 5, built 2027-01-01, without recognising loops: both CPUs in one small loop** (`runner/src/snes/apu_pair.inc`,
entered from `c8h_port` by `c8h_pair`). It is the loop way 1 sketched, and not the block copy way 5 describes:
no byte is moved ahead of its handshake. Both CPUs' instructions are still run one by one from the live bytes, each charged what it
costs, by two small functions on one clock, for as long as the 65816 does nothing but the handshake. So there are no templates,
and a receiver or sender nobody has seen works too:
- The SPC700's side has the common instructions; any other goes through `spc_runOpcode`.
- The 65816's side has loads, stores, compares, logic, counting, transfers, REP/SEP and short branches, in plain memory and
  at the sound ports. At anything else (ADC, a call, a register, code in RAM) or near the event it
  leaves before that instruction with both CPUs whole, and the interpreter goes on.
- A wait lets the SPC700 run ahead to its first change of the port; the laps until the read that sees it
  are charged, not run.

It went in with the boot ROM's receiver and the loaders of all three games (counted by the SPC700's page, frames
up to about 240-450). Average run stage of 60 frames, ms, the same pad input, ares:

| | before | after |
|---|---:|---:|
| Pitfall, uploads (481-540, 721-780, 1141-1200, 1501-1560) | 40.96, 41.23, 42.31, 41.98 | 17.13, 17.32, 18.23, 17.87 |
| Pitfall, first upload (181-240, 241-300) | 62.63, 49.49 | 51.63, 33.26 |
| Joe & Mac 2, loading (121-180, 181-240, 241-300) | 42.97, 35.88, 28.40 | 26.58, 19.85, 10.84 |
| Joe & Mac 2, level (1381-1440, 1441-1500) | 65.14, 40.02 | 58.35, 23.20 |
| SMW, boot upload (1-60) | 70.33 | 25.82 |
| SMW, loading (421-480, 1621-1680, 2341-2400) | 35.77, 38.77, 42.93 | 22.51, 22.62, 26.95 |
| Play, all three | | -0.1 to +0.1, but one window +0.2 (SMW, 1681-1740) |

State: 0 differ on all three games, with and without pad input (every 10th frame: with the pad up to
frame 1920, 2150 and 1970 in Pitfall, Joe & Mac 2 and SMW, without up to 2040, 3330 and 3020). `tools/n64/pair/run.sh` compares it with the plain way on the
host, with made-up uploads and made-up code (80,000 tests, 0 failures); `plants.sh` has 31 planted errors, all
caught. Not exercised there: a write that would move the anchor of guest time (the loop leaves before it).

Learned:
- An instruction missing from the 65816's side costs more than having no loop: Pitfall's sender has an `XBA`, and with
  one way out and back a byte its upload was 73 ms, not 21.5.
- A lap can only be skipped if its read does the same each time. `EOR port` changes A each lap; the host
  test found it.
- Size again: `-Os` for the file took Pitfall's upload from 21.5 to 19.8; the two jump tables, which shared data-cache
  lines with the stack (70% of the data misses), placed in `dcache_pos.txt`: 17.2; the seven functions placed by
  `icopt`: 17.1, and SMW's boot upload 33.7 -> 25.8.

What is left of an upload is mostly the SPC700's own instructions and the 65816's, run here. Way 3, or a real block
copy, could still take those, at the price of recognising loops.

**An upload manager (the owner's idea, 2027-01-01).** One thing that owns a load: it takes over when the 65816 waits on a
port, runs both CPUs, goes fast where it can, and hands back when the handshakes stop. Its first half is what way 5
built. Not built:
- *The fast half: watch a byte, then repeat.* One byte is run as now and what both CPUs did is noted; while the next
  would go the same way, it is worked out in one step. No loop has to be known beforehand. The time cannot be
  copied from the byte before, since a wait can end a lap sooner or later: it has to be worked out for each byte.
- *The SPC700 emulator replaced:* built since, next.

One set of handlers for both CPUs is still no ("One interpreter for both processors?", above): the answer
there is about play, with 3 changes of place a frame, and for uploads the small loop does the joining.

**The SPC700 emulator removed (the owner's request, 2027-01-01).** `spc.c` is gone from the program. What it did (the
boot ROM, a driver's start-up, hand-overs, `SPCDRV=0`) is now done by two things that were there already:
- `spc_int.c`, the C half of the driver's interpreter, which got the opcodes it lacked and `spc_runOpcode`: one
  instruction, from any state, at any address;
- the sound CPU's side of the upload loop, now a file of its own (`apu_spc.inc`) with more opcodes, which
  `apu_runCycles_native` uses too, in place of a loop that ran one instruction a turn.

The old emulator stays as the tests' second SPC700 (`tools/n64/spc_hle/test/spc700_ref.c`).

What it took to be no slower. The first version, every instruction through `spc_runOpcode`, lost 1 to 7 ms a frame in
start-up and loading. Then: the shared loop; 89 opcodes in its `switch`, since under about 85 `-Os` makes a tree of compares
in place of one table; and a new place for the 29 functions concerned, by `icopt` from traces of ten windows (two functions
that evicted each other were 100,000 misses in SMW's first 60 frames), and for 11 tables. Run stage, ms a
frame, before -> after:

| Window | Pitfall | Joe & Mac 2 | SMW |
|---|---:|---:|---:|
| 1-60 | 36.45 -> 37.59 | 31.24 -> 32.36 | 25.82 -> 24.75 |
| 181-240 | 51.63 -> 53.09 | 19.85 -> 18.69 | 16.38 -> 16.54 |
| 421-480 | 19.62 -> 19.72 | 8.56 -> 8.58 | 22.51 -> 22.30 |
| 781-840 | 24.96 -> 24.83 | 8.09 -> 8.08 | 12.17 -> 12.11 |
| 1261-1320 | 12.57 -> 12.57 | 8.02 -> 8.05 | 10.59 -> 10.53 |

Play is within 0.1. Slower by more than noise: power-on in two games, and Pitfall's first upload.

**Waits on a port that were stepped (2027-01-01).** The slowest loads were not uploads: the 65816 only waited for the sound
driver. Joe & Mac 2's level load (frames 1381-1440) made 204,000 polls in 60 frames, one at a time, each with the SPC
brought up to it; Pitfall did the same in its first 240 frames. `bridge_wait_replay` skips such laps when
it is told up to when the ports stay as they are. Two things kept it from that:
- *One no was for good.* Where the driver was awake at the first question, the rest of the wait, up to a frame, was stepped.
  Now it asks again eight laps later.
- *An awake driver had no answer.* Only the SPC700 an instruction at a time could be run ahead to its next port change; the
  driver's interpreter could only say that it sleeps. Joe & Mac 2's driver sits inside one long pass
  meanwhile and never sleeps. Now `apu_runAhead` runs the interpreter too: a store that changes a polled port ends the
  catch-up a cycle after that instruction's first, which is a catch-up's end like any other.

Run stage, ms a frame, before -> after: Joe & Mac 2 1321-1380 23.8 -> 8.8, 1381-1440 57.0 -> 16.5; Pitfall 1-60 37.6 -> 27.7,
61-180 26.0 and 22.5 -> 3.3, 181-240 53.1 -> 39.1, 661-720 21.6 -> 15.9, 1081-1140 25.1 -> 17.8, 1441-1500 21.2 -> 15.6; SMW 181-240
16.5 -> 12.5, 421-480 22.3 -> 18.6, 1441-1500 18.7 -> 15.1. Play within 0.05. Slower: Pitfall 1201-1260, 18.8 -> 20.4: the
interpreter takes the driver back a little later there (it looks at every eighth catch-up, and there are fewer).

The replay harness (`tools/n64/spc_hle/harness.c`) makes about half its catch-ups by way of `apu_runAhead`, with ports at random, and
checks where each ends. It found one error while this was written: a store that had waited from one catch-up to
the next was asked about with the first one's ports.

What is left of Pitfall's first upload (39 ms) is work, not waiting: both CPUs' loop (22%), then the 65816's, no one thing
above 5%.

## 5. Tier 1 made smaller: what was measured

Both options are off by default. Against `e622d82`, after frame 480, run /
whole frame; the first row is in all the others.

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| register fix alone (on `main`) | +8.0% / +4.0% | +0.6% / -0.2% | -0.3% / 0.0% |
| `T1RUN=400`, one time check a run | -7.5% / -5.0% | -1.3% / +0.1% | -3.2% / -2.2% |
| `T1RUN=400 T1OS=1` | -9.2% / -5.8% | +0.8% / +0.1% | -2.2% / -1.6% |

`-Os` without `T1RUN` was slower (run +1.4%, +2.2%, +0.5%). Not done yet for
`T1RUN`: state on the N64 build, and p_test with it on SMW and Joe & Mac 2.
Until then it is not a candidate for the default.

## 6. Optimized assembly blocks for the interpreter (dropped, 2026-12-28)

**Dropped for now by the owner, 2026-12-28**, before anything was built: it
risks the old problem again, optimized code so large that its cache misses
eat the gain, while the interpreter is far easier to keep within 16 KB. The
work goes into the interpreter (section 4). Kept for its counts.

Owner's idea: lift the 65816 code as Tier 1 does, run the passes, and lower
the result to MIPS assembly that the compact interpreter runs, so that the
same work takes fewer instructions.

**What the passes would leave.** Counted with `lift816` and `t1opt` over all
covered code (all passes but inlining), IR operations a 65816 instruction,
without constants, which a real back end also has to place:

| | SMW | Joe & Mac 2 | Pitfall |
|---|---:|---:|---:|
| Arithmetic, no passes | 6.5 / 6.0 | 6.2 / 6.0 | 7.6 / 6.9 |
| all passes, registers exact after every instruction | 3.9 / 3.3 | 3.3 / 3.5 | 3.7 / 4.2 |
| all passes, exact only at the block's ways out | 2.9 / 3.1 | 2.7 / 2.7 | 2.9 / 3.9 |
| Data accesses (bytes) | 0.7 / 1.2 | 0.9 / 0.8 | 1.2 / 1.0 |
| Ways out | 0.2 / 0.4 | 0.2 / 0.3 | 0.2 / 0.4 |
| 65816 instructions a block | 6.0 / 5.1 | 5.9 / 9.4 | 5.9 / 3.8 |

(Every block counted once / weighted by the coverage runs' entries, where a
wait loop counts every lap.) So some 4 to 5 operations an instruction, perhaps
5 to 7 MIPS instructions (an estimate), against 10 to 14 for a handler, of
which 5 fetch the operand and go on to the next entry. Reusing loads, which
the clock forbids Tier 1 today (`g_t1o_timed`), gives next to nothing.

**Why it can be simpler than Tier 1.** The block's entries stay in the list.
If the event falls inside the block, or a fact the block relies on does not
hold, the interpreter runs those entries instead, from the block's start. So a
block has one time check, at its start, and no ways out in the middle, and the
registers need be right only at its end. The ways out, event tests and
register stores Tier 1 pays for were 43% of its size on Joe & Mac 2
together with the inlined general accesses (TIER1_C, "Where the bytes go").

**What limits it.**
- An access that may reach hardware has to end a block, or its address has to
  be checked at the block's start.
- Size: at 5 to 7 MIPS instructions, 20 to 28 bytes a 65816 instruction,
  against 8 as an entry. Code that runs once a frame would miss the
  instruction cache more than it saves. So blocks are for code that repeats;
  the rest stays lists. A counter at a loop's branch back can tell, with no
  profile.
- The handler offset in an entry has 16 bits, so a block is reached through
  one shared handler with the block's address as its operand.

**Would it thrash the cache again?** (owner's question, 2026-12-28.) If blocks
took the place of all lists, yes: that is Tier 1 again. The blocks are extra
code beside the ROM and the lists, and only a few are in RAM. How much of
the 65816 instructions run in a frame a pool of blocks could cover at best,
at 28 bytes an instruction, from counts of an early compact build (the
hottest instructions, chosen afterwards and singly, so a bound):

| | Run at most once a frame | 1 KB | 2 KB | 4 KB | 8 KB |
|---|---:|---:|---:|---:|---:|
| SMW, play (1080) | 35% (69 KB as blocks) | 10% | 16% | 25% | 35% |
| Joe & Mac 2, 1080 | 7% (22 KB) | 60% | 69% | 81% | 91% |
| Pitfall, play (1080) | 23% (36 KB) | 51% | 60% | 71% | 79% |
| Pitfall, loading (750) | 20% (25 KB) | 57% | 76% | 80% | 85% |

So rules for it:
- The pool is small and fixed, some 2 KB at one place in the cache, never
  grown to cover more. The handlers' hot 8 KB must stay clear of it; what the
  pool overlaps instead is to be chosen from a profile of misses.
- A block goes in only when its loop runs many times a frame (a counter at
  the branch back), and what does not fit stays interpreted.
- SMW has little to gain (16% at 2 KB): there it must only do no harm.
- A reserved slice of the cache measured worse in 2026-11 (LESSONS, "Reserved
  I-cache slices"), when each stage's code was far larger than the cache.
  So count instruction-cache misses with and without the pool, all three
  games, before building the counter or the loading.

**Where blocks are made:** at build time, by owner decision 2026-12-28.
1. Chosen: at build time, for all covered code, kept in the cartridge; the console
   loads those its counter finds hot. Strong passes cost nothing, and the
   blocks can be tested in the emulator before they ship. Code the explorer
   did not find stays interpreted.
2. Not taken: on the console, from the list, when the counter finds it hot. Covers all
   code, but it is a JIT again: the passes' code and time are on the N64.

**First step:** pick the loops by what the interpreter spends on them now.
Since the waits are skipped, loading is no longer far behind Tier 1: Pitfall's
windows are 3 to 5% longer at most, and the largest gap left is Joe & Mac 2's
window 1080 (25.6 against 18.3 ms, not yet profiled). So profile that window,
Pitfall's 720, and a scene of play, and lower the hottest loop of each by the
build. The test is `tools/n64/compact/run.sh`, which already compares with the
reference. Keep blocks only if they beat the interpreter there and play does
not get slower.
