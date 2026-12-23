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

### 5. The S-DSP reads sample data itself (decide after 3)

With item 3's page watch, the bytes a voice plays are known not to change
under it. Then the RSP can fetch blocks from sound RAM itself, given only
"this voice starts at this address" at a key on, and the CPU's per-block
events for sounding voices go: a voice's end is planned as a parked
voice's is. A store into a watched page sends that voice back to block
records. This is the voice-major variant's way of reading (`RSPDSP_VM`)
without its ledger, which is what makes that variant slow. It is the only
item that changes the microcode, and its cost on the RSP has to be
measured; decide once item 3 shows what is left.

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
moves such a comparison by several per cent (SPC_LIFT_IR.md, "Translator
and lifted C, each with its own layout"). Again, `SPCDRV=1`, each build
with its own layout by that search; run stage / whole frame, median ms:

| | `FEDEFER=0` | `FEDEFER=1` | Run stage |
|---|---|---|---|
| SMW (480-3420) | 24.59 / 34.13 | 23.56 / 33.16 | -4.2% |
| Joe & Mac 2 (480-4020) | 15.65 / 29.65 | 14.60 / 29.54 | -6.7% |
| Pitfall (480-3600) | 19.28 / 27.48 | 19.08 / 27.35 | -1.0% |

State equal to the reference at every frame compared (119, 136 and 125,
one in 30). So run late it is the faster one here, on all three games.
Not measured again on the translator with a layout of its own.

The driver's stores to sound RAM, for the history idea above (host, the
recorded port traces, 7,188 frames; stack pushes left out): 428 a frame in
SMW, 560 in Joe & Mac 2, 377 in Pitfall, of which 44%, 53% and 46% write
the value already there and would need no entry.
