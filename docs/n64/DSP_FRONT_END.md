# The S-DSP front end ("earless DSP"): what it costs and the plan

("The lifted driver" below is the sound driver converted to C, which the
interpreter replaced on 2026-12-30: [SPC_DRIVER_HLE.md](SPC_DRIVER_HLE.md). What
is said of its stores and accesses holds for the interpreter's.)

The front end (`runner/src/snes/dsp_frontend.c`) is the part of the S-DSP
that stays on the CPU beside the sound driver. It makes no sound. It exists
because a small part of the S-DSP talks back to the SPC700 at once: the
driver can read which voices have ended (ENDX) and their envelope levels
(ENVX), and the S-DSP on the RSP ("Yellow", [RED_DESIGN.md](RED_DESIGN.md))
is always some samples behind. So the front end follows every voice's
position and envelope, answers those reads itself, and hands the RSP what
it needs at the right sample: each 9-byte sample block as a voice reaches
it, each key on's start address, and every register write with its sample
time.

This document records what that costs (measured 2026-12-14), what was
changed that day, and the plan for the rest. Owner direction for all of it
(2026-12-14): the three test games are not the SNES library, and none has a
coprocessor; nothing is removed because these three do not use it. A
saving is a fast path with a guard, and the general path stays.

## What it costs

ares, HLE draft, `TIER1=1`, the lifted sound driver; `-DN64_FE_PROF` (its
timers add to the times they measure). Per frame, steady play.

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| All sound on the CPU (`[tcat]` spc) | 6.4-6.8 ms | 6.7-7.3 ms | 7.0-7.6 ms |
| Front end, `dsp_fe_run` in all | 2.4-2.7 ms | 2.4-2.6 ms | 1.1-1.3 ms |
| block records to the RSP (`on_block`) | 0.55-0.6 | 0.6-0.7 | 0.25 |
| envelope catch-up | 0.4 | 0.27 | 0.15 |
| echo check of each read (`on_read`) | 0.35 | 0.4 | 0.2-0.25 |
| next event | 0.25-0.3 | 0.35 | 0.25 |
| not attributed to a step | about 1.0 | about 0.8 | about 0.3 |
| Block decodes | 270-290 | 150-200 | 45-65 |

A block decode costs about 10 us, some 900 CPU cycles, for a few additions
and a 9-byte copy.

What the drivers read back, 120 s from power on, no input (`[feprof] the
SPC's reads`): SMW's and JM2's read no ENDX, ENVX or OUTX at all.
Pitfall's reads ENVX about 7 times a frame and ENDX about once, and writes
ENDX (which clears every bit) 0.8 times a frame. None reads OUTX.

PC profile, Pitfall, steady play (frames 2150-2270, 6,217 samples): sound
is 34.9% of all samples. The lifted driver's runtime 10.6% (`spc_hle_sync`
3.6%: sound time moved to each I/O access), register and port functions
and the audio pump 8.3%, the front end 6.9%, the driver's own C 5.4%, the
SPC700's run loop and timers 3.3%. SMW (frames 900-1020): sound 19.9%;
front end 7.8%, registers, ports and pump 5.2%, driver C 4.6%, its runtime
2.1%.

## What the voices do

On the S-DSP a voice never stops: released and silent, it still steps
through its sample, block after block, for ever. Per-voice dumps
(`[fevoice]`) and counters (`[feprof] block decodes`):

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Decodes by a voice in release at envelope 0 | 53% | 45% | 72% |
| of all decodes: with its ENDX bit set already | 53% | 45% | 14% |

Pitfall's driver gives every voice its own entry of the sample directory
(voice n plays source n; the directory is at $0200 among the driver's
variables, and an instrument change rewrites the entry). Voices it does
not use sit on entries that point at address 0, and "play" the driver's
zero page at pitch $0200, about 4 blocks a frame each. Stores into sound
RAM lines a voice had read in the last second were all of this kind: pages
$00 and $02 (driver variables), nothing in sample data except one burst of
256 stores in $6E-$6F (a song load).

## Done: parked voices (`FEPARK=1`, a trial)

Made exact on 2026-12-23 (below, "Exact parking, as built"). The numbers
here are of the first form, of 2026-12-14, whose sound could differ from
the S-DSP's after a key on.

A voice in release whose envelope has reached 0 is silent until its next
key on. It is parked: from the next sample its pitch counts as 0 for the
front end and for the S-DSP alike, so it takes no decodes and no block
records. The S-DSP is told through ordinary pitch writes in the log
(`apu_fePark`), so the microcode is unchanged and both sides change at the
same sample; the driver's own writes of a parked voice's pitch are kept by
the front end and stay out of the log.

N64, ares, against `FEPARK=0` (both with the front end's timers), after
frame 420:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Block decodes a frame | 276 -> 130 | 198 -> 108 | 64 -> 27 |
| Front end | 4.3 -> 2.4 ms | 3.3 -> 2.0 ms | 1.5 -> 0.75 ms |
| All sound on the CPU | 8.9 -> 6.4 ms | 9.3 -> 7.5 ms | 13.7 -> 12.9 ms |
| Run stage | -10.4% | -10.8% | -3.6% |
| Frame | -6.8% | -0.8% | -2.8% |

State hashes, `FEPARK=1` against 0: game RAM equal on all three (646, 953
and 848 frames). Sound RAM equal on SMW and JM2, whose drivers read nothing
back; on Pitfall it differs from frame 229 (its driver reads ENDX and
ENVX). The audio output's hash differs on all three, as the design says it
must; whether it sounds right has not been checked by ear.

## The plan

In the order to build. Each item keeps the general path and says what
sends a voice or a game back to it.

### 1. No echo check while echo writes are off (small)

`on_read` asks, for every block and directory read, whether the S-DSP's
echo has still to write those bytes. While echo writes are off (FLG bit 5)
there is nothing to ask. Leave `on_read` unset then and set it when the
driver turns echo writes on (a FLG write the front end sees already).
Exact. Worth about 0.3 ms a frame where echo writes are off, as in all
three games' runs; a game with echo keeps today's path.

### 2. The envelope only when it is needed (small)

`voice_sample` brings the envelope current at every block decode. It is
needed at an ENVX read, at a sample's end without a loop, at a key on, and
to know when a released voice reaches 0 (parking). The last is a
computation: release takes the envelope down by 8 a sample. So: no
catch-up at a decode; a planned event at the sample release reaches 0.
Exact. Worth about 0.3-0.4 ms a frame.

### 3. One run a batch, from the list of writes (the large one)

Today the front end is brought current before every store the driver
makes to sound RAM and at every S-DSP register write, because it must read
each sample block as it was at that block's sample. So it runs hundreds of
times a frame, a few events each, between stretches of driver code, with
its data out of the 8 KB data cache each time: the suspected reason a
decode costs 900 cycles (inferred from the cost, not measured).

The register writes are already a list: each goes into the log
(`apu->dspLog`) with its sample time, for the S-DSP. The front end can
read the same list instead of being called at each write, as the SPC700's
ports take the CPU's writes from a queue at their cycles
(`apu->portQueue`). Then:

- A register write appends to the log and returns. Nothing is brought
  current.
- A store to sound RAM brings the front end current only if it falls in a
  page some voice is playing from (page bits, as the echo's
  `dspWatchLog`/`dspWatchSync`; the front end sets a voice's pages as it
  moves). Stores elsewhere, the driver's variables, go straight through.
- The front end runs when a batch is posted (256 samples at most), or when
  the driver reads ENDX or ENVX, or on a store to a watched page: one loop
  over the batch's events and the log's entries in time order.
- Parking's own pitch writes, and leaving a parked voice's pitch writes
  out, move to that pass: it writes the list the S-DSP gets.

Exact: the same events at the same samples, in a different order of
execution. A driver that reads back often (Pitfall, 8 reads a frame)
brings it current that often and gains less. Expected to take most of the
unattributed millisecond and the per-write cost in the driver's runtime
(`apu_feNow` at every write). Check: the existing front end tests, with
the run deferred; state hashes equal to before on the three games.

### 4. Cheaper records and next-event (small)

The block record built in place instead of through `on_block`; the next
decode's sample without a division for each event (the counter's wrap
after n more samples, kept instead of recomputed); key on, key off and FLG
writes re-plan only the voices they change. Exact. Worth a few tenths of a
millisecond after item 3; measure then.

### 5. Two independent S-DSPs (owner decision, 2026-12-29; not built)

Put off by the owner the same day: at most 0.8 ms, to be taken up when half a
millisecond is wanted, or with "The driver's pass in one go" in
[CODE_SIZE.md](CODE_SIZE.md), section 4, which needs its part 2.

Since 2026-12-31 the wait for the picture that ate SMW's gain below is nearly gone
(0.0 ms on `AVG` in ares), and the RSP has 2 ms more to spare: worth another look, once the
console has shown how much the RSP waits for the RDP.

The front end serves only the sound driver, when it asks for ENDX or ENVX.
The S-DSP on the RSP finds its own samples and never waits for the front
end. This replaces the part of the design of 2026-11-16
([RED_DESIGN.md](RED_DESIGN.md), "ARAM between the SPC and the S-DSP") in
which the front end read every block for the RSP. That was chosen then so
that the RSP need not read the SPC's sound RAM at all.

*How they share sound RAM.* The RSP runs behind the driver, so a byte may
have been overwritten since the sample it is needed at. The undo ledger
settles it, as built for pitch modulation: each driver store is noted as
(time, address, old value) in a ring of 4,096, with the time of the newest
note per page; a read of a page not stored into since needs one look, else
the ring is searched and the old value taken. Today it is filled only while
a voice is untracked. The echo stays as it is (stores to lines the S-DSP has
still to touch are sent to it: "Echo in place").

*Parts.*

1. The main microcode reads directory entries and blocks from sound RAM
   through the ledger. The path without records is in the source
   (`RSPDSP_BLOCKS` off, `ARAM_FETCH`), and the ledger's search in the
   voice-major variant. Not known: whether both fit in the main overlay's
   IMEM, and their cost.
2. The ledger always on. A store that does not change the byte needs no note.
   The lines noted are to be written back from the CPU's cache at each post.
   To be counted first: stores a frame, and searches they cause. Pitfall's
   idle voices sit on the driver's own variables, which it stores into some
   370 times a frame, so silent voices must not search for each block.
3. The front end starts at the driver's first ask, from the RSP's state (one
   wait, by the handover that exists: `feValid`), and follows the voices from
   then on. A game that never asks never runs it.
4. The echo's position is still followed on the CPU, from register writes.
5. Block records, key-on records and parking's pitch writes go.

*What it can save.* A scratch build with no tracking at all (its sound is
wrong; ares, play windows from 480, 60 s runs, run stage in ms):

| | Now | No tracking | |
|---|---:|---:|---:|
| SMW (5 windows) | 11.80 | 10.99 | -0.81 |
| Joe & Mac 2 (14) | 8.64 | 8.31 | -0.33 |
| Pitfall (11) | 11.40 | 11.36 | -0.04 |

That is the most it can give, before the ledger's cost; Pitfall asks, so it
keeps its tracking. SMW's whole frame did not get shorter (21.58, 22.32):
the wait before the picture grew by more than was saved. Whether that is the
RSP playing wrong records in this build or the RSP's own length is not known.
The front end's 1.0 to 1.7 ms in the profile includes work that stays (the
echo, the posts).

*Reads and stores* (`N64_FE_PROF_LINES`, one second of play): SMW's and
Joe & Mac 2's drivers read neither register; Pitfall's reads ENVX 400 times
and ENDX 50. Stores to lines a voice read in the last second: SMW 0, Joe &
Mac 2 38, Pitfall 1,408, none of which changed the byte.

*Checks.* The RSP test ROM and the split test against the lockstep
reference, state and every output sample on the three games, and the RSP's
cycles a sample before and after.

### Not in this plan

- Sound by real time and read-backs from the RSP (owner decision
  2026-12-14, [TODO.md](TODO.md) section 2): with the front end exact and
  cheap, ENDX and ENVX stay answered here, at once; only OUTX, which no
  test game reads, would come from the RSP. Real-time ticks are the
  driver runtime's (`spc_hle.inc`), not the front end's.
- The time-keeping before each I/O access of the lifted driver
  (`spc_hle_sync`): a third of Pitfall's sound samples; item 3 removes the
  front end's part of it, the timers and ports are separate work.
- Song loads on the SPC700 interpreter ([TODO.md](TODO.md), section 4).

## The front end run late on main (2026-12-20)

`FEDEFER=1` alone on `main` (ares, console timing, main's defaults, frames
from 480; state hashes against the same build with 0):

| Run stage against `FEDEFER=0` | as backported | watch once a batch | and only a directory store makes it again |
|---|---|---|---|
| SMW | +7.8% | +3.0% | +2.6% |
| Joe & Mac 2 | +16.6% | +7.2% | +3.0% |
| Pitfall | +10.3% | +12.3% | +3.5% (whole frame +15.0%, not looked into) |

State equal on the three games at every frame compared, in each column
measured (SMW 248 frames, JM2 256, Pitfall 192).

Why it was slow: Pitfall's front end ran 63% less often run late, as
designed, but the watch (the lines a store must check) was made again after
every run, about 120 times a frame, each a 512-byte clear and three ranges
of some 600 bytes a voice (`apu_feWatchRange`, `apu_feStore`: 3.7% of the
run stage). A watch made at the front end's place covers each voice's reach
for a whole batch at the highest pitch, so it is now made again only at a
batch's post, after a register write that changes what the voices read,
when the late mode has just been allowed, and after a store into a voice's
directory entry (its start or loop address). A first cut made it again
after any store into a watched line: Pitfall stores there often, and that
took 4.9% of its run stage. Planted errors 23 (never made again) and 24 (no
store makes it again) are caught by the host test that stores into the
playing data and the directory.

Still slower than kept at the SPC's time, by 3%. The next idea (owner's,
2026-12-20): sound RAM as values with a history, as the CPU's port writes
are a queue at their cycles: the undo ledger the RSP already reads for
untracked voices (`apu_streamLedger`, `apu_dsp_batch.h`) read by the front
end too, so that a store never brings it up to date.

### With the lifted driver and a layout for each build (2026-12-23)

The table above was measured on the translator and one shared layout, which
moves such a comparison by several per cent (SPC_LIFT_IR.md at `1163887`, "Translator
and lifted C, each with its own layout"). Again, `SPCDRV=1`, each build
with its own layout by that search; run stage / whole frame, median ms:

| | `FEDEFER=0` | `FEDEFER=1` | Run stage |
|---|---|---|---|
| SMW (480-3420) | 24.59 / 34.13 | 23.56 / 33.16 | -4.2% |
| Joe & Mac 2 (480-4020) | 15.65 / 29.65 | 14.60 / 29.54 | -6.7% |
| Pitfall (480-3600) | 19.28 / 27.48 | 19.08 / 27.35 | -1.0% |

State equal to the reference at every frame compared (119, 136 and 125,
one in 30). The medians overstate it, and Pitfall is mixed: "The same windows, paired"
below.
Not measured again on the translator with a layout of its own.

The driver's stores to sound RAM, for the history idea above (host, the
recorded port traces, 7,188 frames; stack pushes left out): 428 a frame in
SMW, 560 in Joe & Mac 2, 377 in Pitfall, of which 44%, 53% and 46% write
the value already there and would need no entry.

### Parked voices on top (2026-12-23, the form before "Exact parking, as built")

`FEPARK=1 FEDEFER=1`, lifted driver, a layout for each build, against
`FEDEFER=1`: Joe & Mac 2 14.59 -> 14.03 ms run stage (-3.8%, whole frame
29.52 -> 29.45), Pitfall 19.10 -> 19.27 (+0.9%, whole 27.39 -> 27.58).
State: Joe & Mac 2 equal (119 frames); Pitfall's sound RAM differs in 38 of
76 frames compared from frame 300 on, game RAM and S-DSP registers equal,
as "Parked voices" above says it does. So it is not an exact option.
Super Mario World's own layout did not start (below); on the `FEDEFER`
build's layout, 23.56 -> 22.77 (-3.4%, whole 33.16 -> 32.05), state equal
(160 frames).

**A layout can use up the RAM.** That build stopped in `abort`, without a
message, at the first screen: `n64_cmprsp_init`'s `memalign` had no room.
Its layout block was 224 KB against 192 for the `FEDEFER` build, which
left 900 KB above the heap at the start; 916 KB is enough. So Super Mario
World has less than 16 KB to spare with a layout of this kind. A build that
makes its own layout must limit its size, and running out of RAM there
should say so.

### I/O accesses without the clock (`SPCIO=1`, 2026-12-23)

The lifted driver brought SPC time up to date at every access to $F0-$FF.
At $F2-$F7 most cannot tell (`spc_hle_write_free`, `spc_hle_read_free` in
`spc_hle.inc`), and the read an instruction makes of its destination first
is left out. On top of `FEDEFER=1`, a layout for each build, median ms, run
stage / whole frame:

| | `SPCIO=0` | `SPCIO=1` | Run stage |
|---|---|---|---|
| SMW (480-3240) | 23.07 / 32.67 | 23.37 / 32.64 | +1.3% |
| Joe & Mac 2 (480-3900) | 14.58 / 29.51 | 14.36 / 29.63 | -1.5% |
| Pitfall (480-3540) | 19.10 / 27.37 | 18.32 / 26.62 | -4.1% |

State equal at every frame compared (107, 130 and 123). SMW's +1.3% is not
a slowdown: see next.

### The same windows, paired (2026-12-23)

The tables above compare the medians of two runs. The windows (60 frames
each) differ a lot in cost, so a median can land on another window in
another build, and it hid Pitfall's loading. Below, each window is taken
against the same window of the other build; frames from 540, windows over
40 ms a frame (Pitfall's loading) left out; mean change of the run stage /
whole frame, and in how many windows the run stage was faster:

| | `FEDEFER=1` | `SPCIO=1` on top | Both |
|---|---|---|---|
| SMW | -2.2% / -1.5%, 43 of 49 | -0.6% / -0.4%, 33 of 46 | -2.8% / -1.8%, 40 of 46 |
| Joe & Mac 2 | -3.5% / -0.3%, 46 of 59 | -1.3% / -0.6%, 41 of 57 | -4.7% / -0.8%, 45 of 57 |
| Pitfall | +1.0% / +0.8%, 23 of 44 | -4.5% / -3.0%, 43 of 43 | -3.5% / -2.1%, 43 of 43 |

- Pitfall with `FEDEFER=1` alone is slower before its second loading
  (840-1740: +3.4%, all 16 windows) and slightly faster after it (2220-3600:
  -0.8%, 23 of 24). `FEPARK=1` on top is the other way round: -3.4%, then
  +1.1%. Why is not known.
- SMW with the two layouts swapped (31 and 32 windows): `SPCIO=1` is faster
  on either, -0.9% on `FEDEFER`'s layout and -1.0% on its own; the layouts
  differ by 0.4%.

## Design: sound RAM with a history, rewound and replayed (2026-12-23)

Not built. Name: `FEHIST=1`, on top of `FEDEFER=1`; 0 stays the reference.

**The idea.** The driver runs ahead of the front end. The CPU's port writes
have the same problem the other way round: there the reader is behind the
new values, so they wait in a queue at their cycles. Here the driver reads
its own stores back at once, so sound RAM must hold the new value, and the
list holds the old one. When the front end runs (once a batch, or at a read
of ENDX or ENVX), sound RAM is taken back to where the front end stands,
and each store is made again when the front end reaches its time. The front
end reads plain sound RAM, right for the sample it is at. No store asks
what a voice may read, so there is no watch (`feWatch`, `apu_feLagPlan`).

**The list.** `{ uint32_t time; uint16_t adr; uint8_t val; }`, 8 bytes.

- *A store:* if the byte changes, append (time, address, old value), then
  store. If it does not, nothing: at that moment old and new are the same.
- *A run:* if the front end has no event before the target and no register
  write to take, empty the list and return: nothing is read. Otherwise swap
  `val` with sound RAM for each entry from last to first (rewind), then run
  as now with three things merged in time order: the front end's events,
  the logged register writes, and the entries, each swapped again (replay).
  What is left is replayed at the end, and the list is empty.
- *List full* (1,024, say; a song load fills it): run, then go on.

A store at sample s is seen by the front end's events from s on, as today,
where the front end is brought to s before the store.

**Why a swap.** Sound RAM ends as the driver left it whatever happened in
between: an address stored to twice, or written by something that did not
use the list, gets its last value back. So a missed entry can only show the
front end a wrong byte; it cannot damage the driver's memory. A list of new
values would not have this property.

**Length** (host count above, one entry a changed byte): about 240 a frame
in SMW, 264 in Joe & Mac 2, 202 in Pitfall. Three drivers: not a bound for
others, hence the full-list path. Cost, from the three loops compiled
alone for the VR4300 (-O2; not run): a store that changes its byte 19
instructions more than a plain one, one that does not about 4, the rewind
8 an entry, the replay 8. So about 35 an entry, 8,000 to 10,500 a frame,
0.08 to 0.11 ms at one a cycle. Data cache misses come on top (the list is
about 2 KB a frame, and the lines rewound): by estimate 0.15 to 0.35 ms a
frame in all. The store's part must stay in one shared routine: at each
store it would cost instruction cache.

### When it may not be used

- **The RSP reads or writes the same bytes.** A rewound line may leave the
  data cache for RDRAM at any moment, where the RSP would read it. So the
  list is kept only when `FEDEFER` runs late now (`feLag`: echo writes off,
  no voice untracked, no echo line owed). With echo writes off the S-DSP
  still *reads* its echo slots: a store to a page with its slow bit set
  brings the front end up to date first and takes today's path, so such a
  page is never in the list. Entering or leaving the mode empties it.
- **Posting a batch** writes sound RAM back for the RSP: after the replay.
- **Writers other than the driver's stores** (the IPL's transfer, the SPC700
  interpreter, the translator, a state load) either keep the list or bring
  the front end up to date first, as `APU_FE_BEFORE_ARAM_WRITE` does.
- **Stack pushes** (`PUSH` in `spc_hle.h`) write sound RAM directly and do
  not ask the front end today either, so a voice reading page $01 sees the
  stack as of the front end's run, not of its sample. That is an existing
  inexactness which running late widens. Pitfall's unused voices play from
  address 0, so it may be reached: count block reads in the stack's part of
  page $01 first. If there are any, pushes keep the list while a voice is
  in page $01.

**A limit that matters beyond the three games:** a game with echo writes on
gets nothing, from this or from `FEDEFER`. Many SNES games use echo. The
slow page bits already send stores and reads in the echo's pages down their
own path, so the condition could perhaps be made one of pages and not of
the whole mode; step 4, not worked out.

### Steps, each measured and checked alone

1. **The list, with today's stops.** The time is `dspEdges`. Removes the
   watch and the catch-ups for stores. KON, SRCN and DIR writes no longer
   need the front end at once (they did because the watch depended on
   them); PMON, FLG, ESA and EDL still do.
2. **Times in SPC cycles, and fewer stops.** An entry's time is the pass's
   cycle count (`spc_hle_cyc()`), turned into a sample only in the replay.
   The driver then no longer stops at each sample edge: its countdown aims
   at the nearest of a full batch, the output ring's end, a queued port
   write and the end of the run, and is aimed again after an I/O access. A
   store exactly on an edge must fall on the same side as in
   `spc_hle_due` now.
3. **Decide `FEDEFER`'s watch:** if step 1 is the faster on all three games
   the watch goes, by the owner's rule of 2026-12-04.
4. **Echo writes on,** if a design for it holds up.

What it can win: on Joe & Mac 2 (tuned build, one profile, `FEDEFER=0`)
stops at edges are 0.70 ms a frame and the front end 2.79 ms. Step 2 can
take most of the first. Of the second, part is gone already with `FEDEFER`,
and the sample events themselves stay. Pitfall gains least: its time is in
about 1,000 clock syncs a frame at I/O accesses, a separate piece of work.

If step 1 is not faster than `FEDEFER=1`, it is still needed for step 2, so
the two are judged together; if step 2 is not faster either, both go.

### Checks

- A host test: the front end late with the list against the front end kept
  at the SPC's time, on random stores (into playing blocks, headers, the
  directory, the same address repeatedly), register writes and reads of
  ENDX and ENVX: equal block records, key ons, ENDX, ENVX and sound RAM.
- Planted errors, each to be caught: rewinding first to last; an entry's
  time one sample late; an unchanged byte judged against the wrong value;
  the list not emptied after a run; a full list dropped; a store on an edge
  taken to the wrong side (step 2).
- State hashes on the three games in ares, and times with a layout for each
  build.

## Exact parking, as built (2026-12-23)

`FEPARK=1`, with `FEDEFER=1`. A parked voice is right at every sample in
what the driver can read (ENDX, ENVX), in the sound, and in the S-DSP's
state once it leaves the park.

**What was wrong before.** Parking planned a sample's end from the block
headers as they were when it planned, and Pitfall's unused voices step
through the driver's own variables: ENDX was wrong on 831,609 of 3.8 million
samples of a recorded run (none in the other two games). And the decoder's
last two samples were not kept up, which matters when the new note's first
block has a filter other than 0: 5 key ons of 1,550 in Pitfall, none in the
others.

**The walk.** At a voice's key on the front end reads the headers of its
sample once: the blocks up to the one that ends it, then the loop. From
that and the number of blocks passed, arithmetic gives where the voice is,
when it next sets ENDX, and which blocks its decoder's last two samples
come from. Those two are made again only when needed, from the last block
with filter 0 (`walk_history`). A key on of the same note keeps the walk it
has. When a voice's source or the directory changes, the walk holds up to
the sample's end, and a silent voice gets a new one at its new loop.

**What ends a park.** A key on; a store into anything the walk covers, or
its loop's directory entry (the front end is brought up to that sample
first); pitch modulation switched on; a state save; `FEDEFER` going out of
its late mode. The S-DSP on the RSP gets the voice's counter, place, flags
and last two samples through log entries that write its state
(`apu_feState`); the microcode is unchanged.

**Stores by translated code.** The SPC translator's stores bring the front
end up to date without an address, so at first they did not end a park: one
byte of Pitfall's driver variables ($53, a copy of ENDX) was wrong in some
frames. Found when the switches became defaults, in one frame of the 150
compared. Now the pages a walk covers have the page mark that translated
stores already test, and such a store goes through `apu_dbtWriteSlow`, which
has the address. The host test makes its stores that way too
(`SNESRECOMP_TEST_DBT_STORES`; planted error 37). A sample in page $01 is
not parked: the lifted driver's stack pushes ask nothing.

**What it cost Pitfall with the translator (found and fixed 2026-12-24).**
As first made the default, the four switches made Pitfall's run stage in
play 8.0% slower. Instruction and data cache traces of the builds named
four causes:

- *Parks on the driver's variables.* Pitfall's unused voices "play" the
  pages its driver keeps its variables in. Such a park ends at the next
  store, and until then all of the driver's translated stores there took
  the slow path (some 9,000 cache lines of code a frame). Now a page whose
  stores have dropped walks four times within 2^17 samples (some 4 s) has
  no walk made through it until those are over (`walk_note_drop`,
  `walk_busy_page`; `SNESRECOMP_FE_WALK_DROPS=0`: never, for tests).
  The build also finds such pages beforehand (`FEVARS=1`, 2026-12-24): the
  lifter lists the addresses the driver stores into with the address fixed
  in the instruction (`g_spc_var_pages`; since 2026-12-30 the interpreter learns
  them instead), and no walk is
  made through a page with one, for either driver. SMW has 3 such pages,
  Joe & Mac 2 3, Pitfall 8. A page too many or too few costs time, never a
  wrong value; the counting stays for what the list does not know (stores
  through pointers, a driver that cannot be lifted). `FEVARS=0`: no list.
  Against that build, run stage in play: SMW -0.1% (faster in 36 of 64
  windows), Joe & Mac 2 -0.4% (68 of 68), Pitfall -0.3% (43 of 44); state
  equal to the reference with either driver (534, 683, 795 frames).
- *Marking what walks read, by lines.* A walk covers a whole sample; by
  16-byte lines that was a good part of the making of the watch. Now by the 256-byte
  pages already kept for translated stores.
- *The watch made for a few stores.* The watch goes old whenever translated
  code has run, and the next interpreted store made it again for all eight
  voices, 17 times a frame. Now the first eight stores that find it old
  and the front end behind bring the front end up to date instead, as the
  reference does at any store; only then is it made
  (`SNESRECOMP_FE_WATCH_AFTER`; 8 was faster than 2 in 23 of 24 windows).
- *Placement.* `struct Apu` had grown, and `g_spc_dbt_enabled`, read at
  each SPC step, shared a data cache line with another variable in the
  boot screens (4,800 misses a frame each). It is pinned now
  (`data_order.ld`), and the struct's end padding takes up most of the
  growth. Its exact size matters to the PPU's state after it in the heap:
  145,408 bytes cost the PPU stage 0.6 ms a frame in Pitfall, 145,832 none.

**Limits.** Only while the front end runs late, since that is when stores
are watched: so nothing with `FEDEFER=0`, with echo writes on, or with a
voice left to the S-DSP. A voice whose walk a store has dropped is stepped
until its next key on or source. A sample with no block of filter 0, or with
a run of over 1,024 blocks without one, is not parked.

**Checks.**

- `tests/audio/dsp_fe_park_test.c`: 6.3 million samples, 78,567 stores
  (many aimed at what the voices read), 32,681 parks, against the C S-DSP
  with every write: output, ENDX, place and history equal. Planted errors
  31, 32, 33 and 36 are caught.
- The whole split against lockstep (`tests/run_c_tests.sh`): port reads,
  sound RAM, output and the S-DSP's whole state equal at every checkpoint,
  600,000 steps, also with no page left unparked and with the watch always
  made at once; planted errors 34, 35 and 37 are caught. This found two faults
  in the first version: a store could drop a walk while the front end stood
  at an earlier sample, and two voices' log entries could go in out of the
  order of their samples.
- Recorded port traces, about 3.8 million samples a game: no wrong ENDX,
  output or voice state in any of the three. Blocks a frame: SMW 360 ->
  189, Joe & Mac 2 137 -> 77, Pitfall 74 -> 34.
- State hashes in ares (sound and game RAM, sound output) equal to a build
  with the four switches at 0, one frame in 3 (Pitfall) or 6: the default
  build and the lifted driver, each SMW 534 frames compared, Joe & Mac 2
  683, Pitfall 795 (2026-12-24).

**Times.** ares, with `PORTRETRY=0`, before the fix for translated stores; the same 60-frame
windows of both builds, from frame 540 on, Pitfall without its two
loadings; the mean, and in how many windows parking is the faster. All
three with `FEDEFER=1 SPCIO=1 FEPARK=1` and the lifted driver:

| against | | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|---|
| the same without `FEPARK` | run stage | -2.0%, 40 of 46 | -0.5%, 45 of 57 | -0.7%, 35 of 41 |
| | whole frame | -2.2%, 39 of 46 | -0.8%, 45 of 57 | -1.4%, 38 of 41 |
| the lifted driver alone | run stage | -4.9% | -5.3% | -4.2% |
| | whole frame | -4.1% | -1.7% | -3.5% |
| the translator | run stage | 26.75 -> 24.06 ms | 17.60 -> 16.11 | 19.95 -> 18.03 |
| | whole frame | 37.81 -> 34.52 ms | 32.49 -> 31.19 | 28.44 -> 25.99 |

With the translator, the default build against the same source with the four
switches at 0 (2026-12-24, both on the committed layout, in play, the mean):

| | SMW | Joe & Mac 2 | Pitfall |
|---|---|---|---|
| time in the SPC and front end | 9.02 -> 8.17 ms | 8.68 -> 8.18 | 8.92 -> 9.08 |
| run stage | 29.83 -> 29.76 (-0.2%, faster in 27 of 53 windows) | 19.50 -> 18.87 (-3.2%, 45 of 59) | 20.42 -> 20.48 (+0.3%, 8 of 16) |
| whole frame | 0.0% | -1.4% | +0.4% |

Pitfall was +8.0% before the fixes above; with its loadings its run stage is
22% shorter (`PORTRETRY`). Every translated store brings a late front end up
to date, so with the translator there is little for `FEDEFER` to win. The
0.85 ms SMW gains in sound are lost to placement: its 65816 code is 0.75 ms
slower in that build. `bridge_jit_event_update`, which runs after each piece
of translated game code, has no place in `icache_order.ld`, and the link put
it on `bridge_lean_run`'s cache lines (863 misses a frame, 248 in the other
build). Two builds that do the same (switches at 0, before and after these
changes) differ by up to 1.8% in the run stage, so smaller differences than
that say little here. With the lifted driver the times above were not
measured again after 2026-12-24's changes.

Each build has a layout made for it, except Super Mario World with parking:
its own came to 224 KB, too large for the RAM left (it stops at the start),
so it has the layout of the build without parking. On such a borrowed
layout, and before a repeated note kept its walk, Pitfall was about 2% slower
with parking, so for Pitfall the gain is less than what a layout moves.


## Skipped voices (`FESKIP=1`, not exact; 2026-12-24)

The default with `SPCDRV=1` since 2026-12-25 (owner decision; kept 2026-12-30 with
the learned list of variables); off with the translator, where it gains nothing. `FESKIP=0` is the reference.

Pitfall's unused voices are left "playing" the driver's variables. Nothing
is heard; the one thing a driver can see of them is the ENDX bit, set when
a block header with bit 0 set goes by. Where that header is a variable, the
bit comes whenever the driver's values happen to say so, and no driver can
mean anything by it. With `FESKIP=1` such a voice is parked where it is and
not read again until its next key on, or a source or directory that leads
it to a real sample: no blocks, no ENDX bit, no stores watched for it.

A silent voice on a real sample is not touched: its end comes when it
should, since a driver may use one as a timer. So a voice is skipped only
if a header on the way to its next end and one round its loop are both in
the lifter's list (`g_spc_vars`, by address: a page may hold variables and
a sample; `walk_ends_by_vars`).

**What differs** (the owner accepted it, 2026-12-24; the first chosen
difference in a game's state): the ENDX bits of such voices and what the
driver keeps of them, and the decoder's last two samples if the next note
does not begin with filter 0. In Pitfall that is one byte of sound RAM,
$0053, its copy of ENDX: a recorded game, 232 images of sound RAM over two
minutes, no other byte, the same orders to the S-DSP at the same times and
the same output; in ares, 1,085 frames with that byte left out of the hash
(`N64_STATE_HASH_BUT=0x53`), game RAM, sound RAM and output equal, with
either driver. SMW and Joe & Mac 2 skip no voice, and stay exact (485 and
683 frames with the translator, 534 and 683 with the lifted driver).

**Times**, Pitfall, run stage in play, the same program with the list of
variables and with it empty (every address equal, so no placement in it):

| Driver | Without | With | Windows faster |
|---|---:|---:|---|
| lifted (`SPCDRV=1`) | 18.86 ms | 18.50 (-1.9%) | 16 of 16 |
| translator (the default then) | 21.40 | 21.44 (+0.2%) | 6 of 22 |

The blocks not read (34.3 to 27.6 a frame) save next to nothing; the lifted
driver gains because its stores to the variables no longer find a voice
reading there. Between separate builds SMW was 1.7% and Joe & Mac 2 2.4%
faster with the switch, though they skip no voice: placement. The gain is
in the game's code, and `bridge_jit_event_update`, which has no place in
`icache_order.ld`, lies 672 bytes further on in those builds.

A voice once skipped stays skipped while the echo is on (2026-12-25): it is
the choice to skip that needs the watch, not the skipping.

The first form woke the voice at each new source, which Pitfall's driver
gives such voices all the time (1.54 parks a frame against 0.46), and was
0.7% slower.

Checks: `dsp_fe_park_test.c` with the switch (output equal; only voices
that may be skipped are; planted errors 38, a voice skipped for its page,
and 39, for its loop alone, are caught).

## What the lifted driver's store checks cost (2026-12-24)

Each store of the lifted driver asks whether a voice or the echo may be
about to read there. An upper bound of what a way around that could gain:
the stores at fixed addresses (353, 265 and 395 of them) made as plain
memory writes, the clock test before each kept. A measurement, not exact,
not in the tree. Run stage in play, `SPCDRV=1`:

| | As it is | Plain | |
|---|---:|---:|---|
| SMW | 27.51 ms | 26.04 | -5.3%, 27 of 27 windows |
| Joe & Mac 2 | 15.82 | 14.62 | -7.6%, 36 of 36 |
| Pitfall | 19.04 | 17.74 | -6.9%, 16 of 16 |

The sound part falls by 1.2 to 1.3 ms a frame in each. (Separate builds, so
some 2% of it may be placement.) The way there: look once, when a note
starts or a source, the directory or the echo's place changes, whether
anything reads the variables; if nothing does, the plain stores. In Pitfall
that is only so with `FESKIP=1`.

## Plain stores for variables (`SPCPLAIN=1`, 2026-12-25)

With `SPCDRV=1`. Each store the driver makes to one of its variables
at a fixed address (`g_spc_vars`, which the interpreter learns: `FEVARS=1`) looks at one
flag, `g_apu_vars_plain`. While it is 1, the store is a plain memory write;
otherwise it is made as before and then asks. Exact: the flag is 1 only
while every one of those variables is out of reach of all that reads sound
RAM later than the store:

- **the voices**: none can come to a variable, below;
- **the echo**: no page of theirs is one the S-DSP's echo writes;
- **the SPC700 translator**: no translated code stands there.

### The driver owns its variables (2026-12-26)

As first built, the question was asked again with every new watch: at least
once a batch, and whenever the front end's watch ended for a reason of its
own. In Pitfall 63% of the stores were plain and a yes served 30 of them, so
asking cost about what the plain stores gained. Two causes: a walk marks the
whole page of its directory entry, and Pitfall keeps 13 of its 135 variables
on the page of its directory ($0226-$0243, the directory at $0200); and any
move of the echo's position ended a yes, wherever the echo was.

Now the variables are the driver's, and what may read them has to say so. A
yes stands, over any number of batches, until one of these happens
(`APU_VARS_NEW`, apu.h):

| | Where |
|---|---|
| a voice is led elsewhere: a key on latched or taken, another source or directory, a walk made, dropped or left, a park's end | `DspFrontEnd.moved` |
| a voice leaves its **room**, below | the same |
| a store to a directory entry in use (by the entry's four bytes) | `APU_VARS_ENTRY` |
| a still voice is given a pitch | `apu_cpuWrite` |
| the echo comes to a page that holds variables | `apu_streamSetSlow` |
| code newly translated; a run of translated code, whose stores say nothing | `spc_dbt.c`, `apu_native.inc` |
| a voice no longer tracked, a new front end, an upload past the SPC700 | |

**Room.** A voice reads forward from where it is, and otherwise jumps only to
its loop. So from an address the next variable **ahead** (over the end of
sound RAM) is all that matters. With samples above the variables, as is
usual, the room is most of sound RAM. The answer (`apu_varsFree`) looks up
the room from the voice's place, from its loop, and from its start if a key
on is latched, less what a voice can read in one batch at the highest pitch
(the front end may be that far behind the store). The front end compares two
numbers at each block and says when a voice is out of its room or its loop
is not where it was looked up.

A **still voice** (pitch 0) and a **skipped** one read nothing and are left
out; what sets them going is in the table. A no is asked again at the next
batch or change.

**Why the variables stay where they are.** Sound RAM is ordinary memory to
the CPU: a store to an array of their own would cost the same. It is the
asking that costs. Moving them would let the compiler keep them in
registers, but needs a proof of what each computed address of a driver may
reach (Pitfall has `$0237+X`), and copies at each hand-over to the SPC700.
Not measured; possible on top of this.

Fixed on the way: a still voice whose high pitch byte had bit 6 set (which
is not part of the pitch) was not seen to move when its pitch came by a
second write to that register.

Checks. `SPCPLAIN=2` makes the plain store and asks all the same, counting
those that should not have been plain, with the reasons by page
(`[spcplain]`). `tests/audio/echo_in_place_test.c` runs random programs that
store to variables under voices, echo and directory changes against the
lockstep reference, with four tables of variables: 1.1 million plain stores,
none wrong. Eight planted errors are caught, in the output or by the check at
each store: the voices (40), the echo's pages (41), a store to a directory
entry (42), a still voice's pitch (43), a voice out of its room (48), its
loop (49), the echo coming to a page of variables (50) and a latched key on
(51), each not looked at.
In ares with `SPCPLAIN=2`, no store wrong in any of the three games, and the
state equal to the reference at every frame compared (Pitfall 831 with $0053
left out, Joe & Mac 2 533, SMW 376). In play:

| | Stores a frame | Plain, first form | Plain, now | Asked a frame, first form | now |
|---|---:|---:|---:|---:|---:|
| SMW | 536 | 98.8% | 99.9% | 3.2 | 0.5 |
| Joe & Mac 2 | 471 | 98.7% | 100.0% | 3.1 | 0.2 |
| Pitfall | 396 | 63.4% | 91.9% | 8.0 | 9.0 |

(First form: the answers that were yes; now: all.) Run stage in play, ares,
same frames:

| | Plain stores off | First form (2026-12-25) | Now | against the first form | Windows faster |
|---|---:|---:|---:|---:|---|
| SMW | 25.31 ms | 23.27 | 23.38 | +0.5% | 7 of 25 |
| Joe & Mac 2 | 14.90 | 13.10 | 13.09 | -0.1% | 29 of 42 |
| Pitfall | 17.93 | 17.75 | 17.31 | -2.5% | 16 of 16 |

"Off" and "now" are this code and its layout; the first form has its own.
The off column of SMW and Pitfall is not a fair bound of the gain to a tenth
of a millisecond: two builds that behave the same differed by up to 1.1 ms a
frame in Pitfall by where the link put one function.

What it took besides the rule, each found by a trace or a counter:

- Fields added to the voices' records moved what lies behind them in the data
  cache: Pitfall +0.7 ms, with plain stores or without. They are a table of
  their own (`g_dsp_fe_room`).
- The question used to make the watch anew, and the driver's other stores
  lived on that. Without it they brought the front end up to date up to 8
  times before making it: 1,525 runs in 60 frames of SMW for 1,143, for the
  same blocks. With plain stores `SNESRECOMP_FE_WATCH_AFTER` is 1.
- The rest was instruction-cache placement: functions had grown out of their
  places. `icache_pos.txt` was made again from traces of this code (lifted
  driver: three games in play and starting, Pitfall loading; the older traces
  for the translator). Simulated misses in play: SMW -1.6%, Joe & Mac 2
  -1.0%, Pitfall -18.2%; for the translator, SMW starting +6.3%, the others
  between -11.7% and +2.4%. The translator was not timed with it.

Two placement traps on the way, both of which looked like the plain stores
being slow in Pitfall (+4% in play, +23% in its longest loading screens):

- `apu_spcWriteRam` was `static inline`, and with plain stores the compiler
  kept a copy out of line in three files. The layout places one; another
  shared its instruction-cache lines with the wait loop. It is one function
  now (`APU_SPC_WRITE_RAM`), and `layout_pack.py` warns of a hot name that
  several objects have.
- The rest was the **data** cache: a few new variables moved the driver's
  state (`s_hle`) and stack onto the lines of its descriptor (`auto_drv`).
  Data-cache misses in a loading screen went from 6.3 to 8.6 million over
  the traced frames, instruction-cache misses not at all. The three are
  pinned now (`data_order.ld`) on lines the games leave quiet.

## Room in the S-DSP microcode for reading the blocks itself (2026-12-23)

Assembled sizes; 4,096 bytes each of code and data, rspq's kernel (704 bytes
of code) included:

| | Code free | Data free |
|---|---|---|
| As built | 16 | 32 |
| No-echo variant | 336 | 32 |
| As built, `RSPDSP_COMPACT_BRR` | 224 | 48 |
| No-echo, compact | 544 | 48 |
| Reading blocks and directory itself (no `RSPDSP_BLOCKS`, no `RSPDSP_STREAM`), compact | 208 | 432 |
| The same, no echo | 528 | 432 |

So reading its own blocks costs about 16 bytes of code against taking
records, and gives back data memory. That source is the older batch
microcode, not the stream: it has no answer to a block changed by the SPC
after its sample, which is what the front end's watch would have to rule
out, voice by voice. The compact decoder is one filter loop for four; its
cost in RSP time has not been measured here.
