# The S-DSP front end ("earless DSP"): what it costs and the plan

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

A voice in release whose envelope has reached 0 is silent until its next
key on. It is parked: from the next sample its pitch counts as 0 for the
front end and for the S-DSP alike, so it takes no decodes and no block
records. The S-DSP is told through two ordinary pitch writes in the log
(`apu_fePark`), so the microcode is unchanged and both sides change at the
same sample; the driver's own writes of a parked voice's pitch are kept by
the front end and stay out of the log. The key on ends the park at the
sample that takes it, with the driver's pitch.

Only the voice's ENDX bit has to stay right meanwhile. The front end reads
ahead through the block headers to the block that ends the sample, and
computes the sample at which the voice's counter would have wrapped that
many times; one event then sets the bit. A write that clears ENDX, or
changes the voice's pitch, source or the directory, settles the walk so
far (headers only, a repeated loop cut short) and plans again.

What differs from the S-DSP, by design:

- A parked voice's pitch counter stands still. After its next key on its
  blocks fall up to one block's time from where they would, so the sound
  is not the reference's sample for sample.
- The headers a parked voice passes are read when they are needed, not at
  their samples. That differs only if they change in between: Pitfall's
  two voices in the zero page.
- A state saved while a voice is parked loads with that voice's pitch 0
  until the driver writes it.

Checks. Host: `tests/audio/dsp_fe_park_test.c` runs the front end against
two copies of the C S-DSP over 6.3 million samples and 43,814 parks. One
copy is driven as the back end is (the log's writes): every tracked voice's
counter, block address, flags, key-on latch, pitch and envelope agree at
every sample, and the blocks reported are the blocks it decodes. The other
gets every write (the S-DSP itself): a voice's ENDX bit agrees for as long
as it has not left a park. The audio split test with parking on reports no
missing record; the tests that compare the split with lockstep sample for
sample build with `SNESRECOMP_FE_PARK=0`.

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

Open before it can be a default (owner decision, three-game rule): a
listen; the cause of the audio hash differing as early as it does in SMW
(frame 4), which a per-frame output level comparison is to settle.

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

### Items 1 to 4, built (2026-12-14)

Items 1, 2 and 4 are in and exact (state hashes equal to before on the
three games). Item 3 is `FEDEFER=1`, a trial like `FEPARK=1`. Besides what
is described above it needed three things found on N64, where it first ran
several times slower: a store to a watched line does nothing unless an
event is due or a logged write is not made yet; the watch is made when a
store first asks, not each time the front end is brought up to date; and
only a read of ENVX, OUTX or ENDX brings it up to date (Pitfall's driver
touches the S-DSP about 250 times a frame). A KON of 0, and a write of the
value a register already has, also wait in the log.

Everything on (`FEPARK=1 FEDEFER=1`) against both off, ares, after frame
420, both builds with the front end's timers:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Front-end runs a frame | 63 -> 8 | 97 -> 27 | 290 -> 54 |
| All sound on the CPU | 6.9 -> 4.5 ms | 8.1 -> 5.5 ms | 14.2 -> 12.9 ms |
| Run stage | -9.1% | -8.3% | -4.0% |
| Frame | -5.2% | +1.7% | -2.5% |
| State, the late mode alone | equal | equal | equal |
| State, with parking | equal | equal | sound RAM differs; game RAM and audio equal |

With the key on's counter and silence as on the S-DSP ([TODO.md](TODO.md);
`dsp.h`, `dsp_konCounter`), a parked voice restarts exactly as an unparked
one, and the audio is equal on all three games; the paragraph above that
says a park shifts a voice's blocks describes the code before that.
Pitfall's sound RAM differs with parking, by inference through the two
voices that walk the driver's variables (their headers are read late); not
confirmed. JM2's frame does not follow its run stage; not looked into.
Both switches are off by default: an owner decision, and nobody has
listened yet.

### 5. The S-DSP reads sample data itself: superseded

Decided 2026-12-14 ([TODO.md](TODO.md), sections 2 and 4): the microcode
is to be replaced by a mixer of the N64's own shape, a voice and a buffer
at a time, which fetches each voice's sample data itself as a matter of
course. The present main variant has no room for it in any case: 4080 of
4096 bytes of instruction memory and 4064 of 4096 of data memory in the
game build. The front end of this document is that mixer's control side.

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
