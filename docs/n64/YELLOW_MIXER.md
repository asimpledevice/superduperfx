# Yellow as a mixer: design

Owner decision 2026-12-14 ([TODO.md](TODO.md), section 2): the S-DSP on the
RSP ("Yellow") becomes a mixer of the N64's own shape, a voice at a time
and a buffer at a time, and sample-exact audio against the chip model
(`dsp.c`) is given up for it. The front end on the CPU
([DSP_FRONT_END.md](DSP_FRONT_END.md)) stays exact and becomes the mixer's
control side. What the sound driver can read back, ENDX and ENVX, stays
exact, because the front end answers it.

This is the design, before any of it is built. Nothing here is measured
except where it says so.

## Why

The present microcode (`n64/rspdsp/rsp_snesdsp.S`) emulates the S-DSP's
state machine: it walks output samples, 32,000 a second, with the 8 voices
in the 8 lanes of the RSP's vectors, and does the whole chip's work for
each. Measured in ares (`RED_DESIGN.md`): about 880 RSP cycles a sample,
some 47% of the RSP, which is 110 cycles a voice-sample. Its main variant
fills the RSP: 4080 of 4096 bytes of instruction memory and 4064 of 4096
of data memory in the game build.

The N64's own audio microcode works the other way, and so does libdragon's
mixer, which is in this tree. Both were read for this design (2026-12-14):

- The audio microcode's commands, from mupen64plus-rsp-hle's C
  re-implementation (`alist.c`, `alist_audio.c`, `audio.c`): load a buffer,
  decode ADPCM into it, resample it, mix it through an envelope ramp, save
  it. One voice, one buffer, at a time. Its ADPCM frame is one header byte
  (scale in the high nibble, predictor number in the low) and 8 bytes of
  16 four-bit residuals, each sample predicted from the two before: the
  S-DSP's BRR block in all but the header's layout and the predictors
  being a table.
- `third_party/libdragon/src/audio/rsp_mixer.S` and `mixer.c`: a command
  a channel a round. The RSP fetches the channel's compressed frames
  itself, decodes them into a window in data memory, resamples with 4
  taps, applies a volume ramp and adds into a stereo buffer; a last
  command flushes the buffer. Its comments state the costs: about 50
  cycles for a group of eight output samples (6.25 a sample) to resample
  and mix, and about 37 cycles a 16-sample frame (2.3 a sample) to decode.
  The decode is eight samples a step: the predictor's response over eight
  outputs is a table entry, so a half-frame is one chain of ten vector
  multiply-accumulates (`VADPCM_DecodeLoop`).

So the shape costs about a tenth of ours per voice-sample, before what the
S-DSP has and that mixer has not (echo, the Gaussian table, noise, pitch
modulation). libdragon is public domain and this copy is the project's own
(`third_party/libdragon/SUPERDUPERFX.md`).

## The shape

Time is cut into **rounds** of a fixed number of output samples (32 to
start with: 1 ms). For each round the CPU sends one command for each
voice that sounds, then one for the echo and the output. A voice that is
silent, parked or not, gets no command and costs nothing.

The front end is exact at every sample, and runs late already
(`apu.c`, "The front end run late"). At a round's end it knows, exactly,
where each voice was at the round's start and where it is at its end, and
its envelope at both. The command is made from those two ends:

| Field | From |
|---|---|
| The block to decode next, and how many | the front end's walk of the voice's blocks |
| A second run of blocks, if the voice loops in the round | the loop address the front end read |
| Position at the round's start, in samples with a 12-bit fraction | the front end's counter |
| Step a sample | (position at the end - position at the start) / the round's samples |
| Gain at the start and at the end, left and right | envelope x voice volume at the two ends |
| Samples that sound, if the voice starts or ends in the round | the key on's sample, the end block's sample |
| Flags | echo on, noise, pitch modulation |

The step is the round's average, not the pitch register: a pitch write in
the middle of a round is spread over the round, and the voice is exactly
where the S-DSP has it at every round's end, so nothing drifts. Register
writes otherwise take effect at a round's edge: at most 1 ms from their
sample.

On the RSP a voice's command does what libdragon's does:

1. **Fetch** the blocks by DMA from sound RAM (at most 8 a round at the
   highest pitch) and the voice's 16 bytes of state: its last 8 decoded
   samples, which are the predictor's history and the resampler's first
   taps.
2. **Decode** them into a window in data memory, eight samples a step, by
   a table of the four BRR filters' responses. The coefficients are whole
   numbers at the table's scale of 2048 (1920; 3904 and -1920; 3680 and
   -1664). The filter is bits 2-3 of the header and the shift its high
   nibble; the loop and end flags are the CPU's business.
3. **Resample** to the round's samples with 4 taps from the S-DSP's own
   Gaussian table (it is what makes the SNES sound as it does; libdragon's
   Catmull-Rom would be brighter). The table is laid out a fraction a row,
   the four coefficients together, so that one load fetches a sample's
   coefficients as one load fetches its taps: 2 KB.
4. **Ramp** the gain from the start value to the end value and add into
   the round's buffers: left, right, and the echo's left and right if the
   voice has echo on.
5. **Save** the state.

The last command of a round is the **echo and output**: fetch the round's
samples of the echo ring from sound RAM, run the 8-tap filter over the
round (vectors across samples; 7 samples of history kept), add the result
to the output at the echo volume, write the ring back with feedback if
echo writes are on, apply the master volume and the mute, and flush the
round to the output ring. The echo's delay is 512 samples or more whenever
EDL is not 0, so a round's echo input is known before the round starts.

## What is not exact, by design

- **Register timing**: at a round's edge. Pitch is the round's average.
- **The envelope**: a straight ramp between its exact values at the two
  ends of a round, not its steps.
- **BRR decode**: the S-DSP clamps and wraps each sample as it is decoded,
  and each feeds the next; eight samples a step can clamp only at the
  step's end. A sample that overflows inside a block decodes differently.
  Shifts 13 to 15 (not valid, but the chip does something with them) take
  a path of their own.
- **Pitch modulation**: a voice's pitch follows the previous voice's
  output. Voices are mixed in order, so the previous voice's round is
  there to read; the first form takes the round's average of it, which
  loses modulation faster than a round. A slower exact-order path can
  follow if a game needs it.
- **EDL 0** (a one-sample echo ring): no feedback within the round.

## What stays exact

- The front end: every voice's position, envelope and ENDX at every
  sample, tested against `dsp.c` as now.
- ENDX and ENVX as the driver reads them. OUTX would come from the RSP, a
  round late (no test game reads it).
- The mixer against **its own model**: a C version of the mixer is
  written first and the microcode must equal it on every sample, in a test
  ROM as now (`n64/rspdsp/test`). What is given up is the C model's
  equality with `dsp.c`; that becomes a measure of closeness (below).

## Step 1, done: the C model and how close it is (2026-12-14)

`runner/src/snes/dsp_mix.c` is the model of a voice's command: decode,
interpolate, envelope ramp, volumes. `tools/n64/mix/mix_check.c` runs it
beside `dsp.c`, a round at a time, giving it what the front end would
(taken from the S-DSP's own state, which the front end equals).

**Equal where nothing changes.** `mix_check --self` (in
`tests/run_c_tests.sh`): random looping samples at any pitch, key ons, and
register writes that land only between rounds. 1.92 million samples, 13,353
key ons, rounds of 32, 16 and 8: every voice is the S-DSP's sample for
sample. So the mixer differs from the chip only through what changes
inside a round. Writing the test found two things the design had wrong:
a key on clears what the voice interpolates from but not the two samples
its next block is filtered from (as on the S-DSP), and a block the S-DSP
decodes on the very sample that takes a key on is never heard but is that
history.

**On the games.** 3600 frames of each game's own sound (the coverage
explorer's port writes replayed), every voice and their sum before echo
and master volume, as signal to difference:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Rounds of 32 (1 ms): the voices' sum | 38.4 dB | 42.6 dB | 39.8 dB |
| a voice, worst to best | 30.7 - 46.5 | 38.3 - 61.7 | 37.3 - 78.6 |
| Rounds of 16: the voices' sum | 45.4 dB | 49.3 dB | 47.7 dB |
| a voice, worst to best | 43.2 - 51.1 | 45.8 - 71.6 | 43.3 - 77.6 |
| Rounds of 32 with the envelope of every sample | 41.9 dB | 43.6 dB | 49.1 dB |
| Rounds of 32 with the position of every sample | 40.9 dB | 47.2 dB | 39.8 dB |

The difference is all timing: an envelope step or a pitch write smoothed
over a round. Which of the two matters more depends on the game (the
envelope in Pitfall, the pitch in JM2, both in SMW). Whether 1 ms is fine
is for the ear; the round's length is a parameter, and the N64's own games
moved their envelopes a good deal more coarsely.

**BRR is decoded sample by sample, not eight a step** (a change to the
design above). The eight-a-step form was built and measured. Its two
faults:

- A sample outside 15 bits is clamped or wrapped by the S-DSP and feeds
  what follows. That is not rare: 3.2% of JM2's half-blocks and 3.9% of
  Pitfall's have one (none of SMW's). Those halves can be found (the sum
  is known before it is clamped) and decoded sample by sample.
- The S-DSP makes each filter term by shifts, which round down, by an
  amount that depends on the samples; the filters carry that on, and
  filter 2 rings. With the average rounding added in, a half is within a
  few units of the S-DSP's, but on a quiet sample the difference stays at
  tens of units: one JM2 voice came out at 20 dB of signal to difference
  (46 dB decoded sample by sample), and the game's sum at 26.5 dB against
  42.6.

Sample by sample costs the RSP about a dozen cycles a decoded sample more
(the present microcode's loop), which at the pitches the games play is
about as much again as the resampling. It keeps the decode the S-DSP's own
in every case, which leaves timing as the mixer's only difference. The
eight-a-step form stays in the model (`DSP_MIX_BRR_EXACT=0`) to be weighed
again against measured RSP time.

**The envelope and the volumes are two multiplies, as on the S-DSP**, not
one combined gain: that is what makes a quiet round equal, and it costs
the RSP one more multiply a group of samples.

## Step 2, done: the voice kernel in microcode (2026-12-14)

`n64/rspmix/rsp_snesmix.S`: one command a voice a round (fetch the state
and the round's blocks, decode, interpolate with the Gaussian taps, the
envelope's ramp, the two volumes, add into the round's buffers, store the
state), and one to write the buffers out. The decode loop and the
interpolation are the present microcode's own arithmetic, the vector's
lanes holding two samples' taps where they held two voices'. 2488 bytes of
instruction memory, 1744 of data and 800 of scratch.

**Equal to the model.** `n64/rspmix/test`, in ares: 3000 random rounds of
1 to 8 voices (any position and step the window allows, blocks in two
runs, key ons, parts of a round), every voice's state after and both
buffers equal to `dsp_mix.c`.

**Time**, ares, rounds of 8 voices of 32 samples and 2 blocks each (a
pitch near 1), RSP cycles a voice-sample:

| | filter 0 | 1 | 2 | 3 |
|---|---|---|---|---|
| The command's fetches and the flush | 8.1 | 8.1 | 8.1 | 8.1 |
| Interpolate, envelope, volumes, add | 24.7 | 24.7 | 24.7 | 24.7 |
| Decode (a decoded sample) | 10 | 16 | 22 | 26 |
| All | 43 | 49 | 55 | 59 |

Against about 110 a voice-sample for the present microcode (880 a sample
for its 8 voices, whether they sound or not). The decode is done the quick
way, the filter's arithmetic without the clamp, while every sample stays
inside 15 bits (one test a sample), and again the careful way for a block
in which one does not; sample by sample it is some 19 instructions a
sample for filter 3, and that is what it costs.

So a voice that sounds is about twice as cheap, not several times: the
estimate above (about 24) was wrong, mostly about the decode. What makes
the mixer several times cheaper in a game is that a voice that does not
sound costs nothing. From the three games' own sound (`mix_check`, "the
mixer's work") and the table:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Voices sounding in a round, of 8 | 3.5 | 2.85 | 1.45 |
| Blocks decoded a round (mostly filter) | 9.4 (3) | 2.7 (2) | 0.8 (3) |
| RSP cycles a sample, estimated | about 230 | about 120 | about 56 |
| against the present 880 | 3.9 times less | 7 times less | 16 times less |

Not in these figures: the echo and output command (step 4; the present
echo is about 180 cycles a sample when it is on). Still to try on the
kernel: the Gaussian table with a sample's four coefficients together
(one load for them instead of three), which should take the middle row
toward half; and the round at 64 samples where the ear allows, which
halves the top row.

## Step 3, done: the front end describes each round (2026-12-15)

The front end now says, at each round's end, what every voice did in it
(`dsp_fe_rounds` in `dsp_frontend.h`): up to three stretches a voice (a
key on ends one and starts the next), each with its samples, its position
at both ends, its envelope after its first and last sample, and the blocks
it decoded; and the voice's volumes, noise and echo bits at the round's
end. Off unless asked for: with no rounds set the front end runs as
before, and the host suite's front end tests pass unchanged.
`dsp_mix_commands` (`dsp_mix.c`) turns a stretch into the mixer's
commands, cutting it where it has more blocks than a command carries (two
runs, 10 blocks).

Checked in the harness with a front end run beside the S-DSP on the same
register writes, the mixer fed only from the front end's description:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Voices' sum at 32 samples, from the S-DSP's own state | 38.4 dB | 42.6 | 39.8 |
| the same, from the front end's description | 38.4 | 42.6 | 39.8 |
| at 16 samples, both | 45.3 | 49.3 | 47.7 |

No round was left out in 3600 frames a game. One voice of JM2 differs in
the first decimal (60.6 against 61.8 dB at 32): the description carries
one pair of volumes a round, the S-DSP-derived one a pair per stretch.
The random self-test (`mix_check --self`, in `tests/run_c_tests.sh`)
requires both to equal the S-DSP exactly when nothing changes inside a
round.

Not described yet: a voice under pitch modulation (marked `untracked`,
step 6) and a parked voice (envelope 0: no command). The description is
built at every sample event as today; nothing here is timed on the N64
yet (step 5).

## Step 4, done: noise, echo and output (2026-12-15)

**In the C model** (`dsp_mix.h`, "The round's buses, the echo and the
output"): four buses a round (dry left and right, echo in left and
right), each voice added in voice order with saturation; the noise
generator, a round at a time (`dsp_mix_noise`), which a noise voice plays
in place of its sample; and the round's last command, `dsp_mix_output`:
it reads the round's slots of the echo ring, all before any is written,
runs the 8-tap filter with the S-DSP's own rounding, makes the output
(dry at the master volume plus the filter's result at the echo volume),
and writes the ring back with feedback when echo writes are on. The front
end gives the ring's position at the round's first sample.

Checked on the host (`mix_check`): the self-test now has echo, noise
voices and writes to the echo, volume, filter and flag registers between
rounds, and requires the mixer's final output to equal the S-DSP's on
every sample, at rounds of 32 and 16 (it does; an error planted in the
feedback or in the noise step fails it). On the games, the final output
against the S-DSP's, from the front end's description alone:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Final output at 32 samples | 38.4 dB | 42.3 | 39.9 |

which is the voices' closeness carried through: the echo and the output
add no difference of their own.

**In microcode** (`rsp_snesmix.S`: `MixCmd_Noise`, `MixCmd_Output`, and
the voice command's echo and noise flags). The output command works in
stereo order, four samples a vector, as the ring and the output are laid
out: the ring's bytes are swapped and halved by vector, the filter is a
load and three operations a tap, and only the buses are rearranged (a
store a sample). In the test ROM (`n64/rspmix/test`, ares): 2000 of 2000
random whole rounds (0 to 8 voices with echo and noise among them, the
noise, the output with the ring wrapping inside a round or not) equal
the C model in output and in the ring's bytes, and sound RAM is the
model's everywhere else; the 3000 voice rounds of step 2 still pass.
Microcode text 3544 bytes, data 1920, bss 1672.

| RSP cycles | a round | a sample |
|---|---|---|
| The output command | 1954 | 61 |
| The noise (only in a round where a noise voice sounds) | 466 | 15 |
| A voice, as before (decode and mix, by filter) | | 44 to 60 a voice-sample |

So the estimate for the whole mixer is about 290 (SMW), 180 (JM2) and
120 (Pitfall) RSP cycles a sample against the present 880. The output
command is twice what I estimated (about 30); what it spends is four
DMAs and the filter. Not done: a short way for a round with the echo off
(no ring to read, nothing to filter), which is most of SMW's rounds.

Limits of this build, for step 6: the ring's run for a round is one piece
or two (a wrap), so EDL 0 (a ring of one sample) is not handled; sound
RAM and the ring's ends must be 8-byte aligned in RDRAM, and the ring's
write-back rewrites up to 4 bytes of the slot beside the run with what
was read at the round's start. Rounds of 64 need more blocks a voice
than the commands and the descriptions carry (the self-test at 64 does
not pass, and did not before this step).

## Step 5, design: the mixer behind the runner's S-DSP interface

Read from the code on 2026-12-15 (`apu_dsp_batch.h`, `apu.c` "The audio
split: Blue's side", `n64/rspdsp/snesdsp_rsp.c`). The runner talks to its
S-DSP back end through `apu_yellow_*`: start (take the state over from the
C `Dsp` at a sample), post (samples and their register writes), progress,
wait, regs, stop (hand the state back into the `Dsp`), ring and publish
(the output). The mixer becomes a second back end behind the same
interface (`n64/rspmix/snesmix_rsp.c`, build switch `YMIX=1`, default 0),
so the runner changes little. What that needs:

1. **Rounds start where the mixer takes over.** A start is at any sample.
   Rounds are counted from it, not from sample 0, so no round begins
   before the mixer owns the state. (`dsp_fe_rounds` takes the origin.)
2. **A last, short round at a stop.** A stop is at any sample too. The
   front end describes the samples since the last round's end as a short
   round (`dsp_fe_round_flush`) and the output command takes a round's
   length: its ring run, its ring write-back and the filter's kept samples
   follow it. The next start begins a new count.
3. **A block's bytes are copied when the front end decodes it**, into the
   round's description, and the voice command reads them from there, not
   from sound RAM. This is what the present back end does with its
   records. It removes the wait on a store into playing sample data (the
   section below) and the question of which bytes are still in the CPU's
   cache: the driver may write sample data freely, the copy was taken at
   the sample the S-DSP would have read it. A voice's blocks in a round
   are then one run, loop or not.
4. **Output goes to the round's own buffer**, and publish copies it into
   the ring the consumer reads (left, right, two unused, as now): a round
   need not line up with that ring, and the consumer does not change.
5. **A voice with envelope 0 that is not parked still gets its command**
   when it decodes a block (nothing is mixed): its window must be right
   when the envelope rises again without a key on. The work estimates
   above counted only voices with an envelope; this adds decodes.
6. **Handing the state back** (stop): registers from a `Dsp` kept up to
   date with the posted writes (as the present back end's shadow), each
   voice's position, envelope and latches from the front end
   (`dsp_fe_export`, checked on the host against the S-DSP), its window
   and last two samples from the mixer's state (the same 19 samples as
   `decodeBuffer`), the filter's history and the noise generator from
   `MixCmd_StateOut`. Start is the reverse.
7. **Reads**: ENDX and ENVX from the front end, as now. OUTX is given as
   0 for now (no test game reads it; counted). A wait for the mixer's
   progress to a sample inside a round still in the making returns at the
   last whole round: a read of an echo byte written less than a round ago
   can see the byte from before (counted, to know whether any game does
   it).
8. **Not in the first build**: voices under pitch modulation and voices
   that read the echo ring (they are silent, counted), EDL 0, and the
   short way for rounds with the echo off.

### Step 5, built so far (2026-12-15)

- **The back end in C** (`runner/src/snes/dsp_yellow_mix.c`, switch
  `SNESRECOMP_YELLOW_MIX`): it takes each round from the front end, makes
  the mixer's commands with the blocks' bytes, keeps the output ring and
  the progress, and at a stop hands the state back to the `Dsp` as point 6
  says. What runs the commands is an executor behind six calls
  (`dsp_yellow_mix.h`); the one in C runs the model as late as it may.
  The runner's side is two hooks in `apu.c` (attach after the front end
  is built; an SPC store into a ring line the S-DSP owns).
- **Front end**: a round's first envelope is now taken after its first
  sample has run (it was predicted before it, which missed a voice that
  ended on that sample).
- **Microcode**: the buses are saved state (another overlay's commands
  may come between a round's); the output command posts a word to the
  CPU when done and takes a short round; state in and out.
- **Checked on the host** (`tests/run_c_tests.sh`, "The S-DSP as a mixer
  behind the audio split"): the late-mode script (register writes of
  every kind, stores into playing sample data and directory entries,
  reads of ENVX and ENDX, a hand-back of the state at every checkpoint)
  through the runner with the mixer back end, against lockstep. What the
  SPC can see, sound RAM and the state handed back (all but what only
  the mixer holds: decoded samples, OUTX, the filter's history, the
  noise) are lockstep's at all 81 checkpoints, at rounds of 32 and of 1.
  With rounds of 1 sample the sound is lockstep's on every one of
  939,291 samples, so nothing but the round's length separates the two.
  With rounds of 32 this script measures 17 dB: it writes a register at
  random about every 0.7 ms, far more than a game (the games' own
  writes: 38 to 42 dB, above).

### Step 5, the three games (2026-12-15)

**On the host**, a game's recorded port writes replayed through the
runner's APU (`tests/audio/apu_replay.c`; the recordings derive from the
ROMs and stay outside the repository), lockstep against the mixer back
end with parked voices and the late front end on, 3600 frames a game:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| What the 65816 reads from the SPC's ports | equal | equal | equal |
| Final output, signal to difference | 38.3 dB | 43.4 | 39.1 |
| Voice commands a round | 3.6 | 2.9 | 1.6 |
| Blocks a round | 9.4 | 2.7 | 1.0 |

Three mistakes were found this way and fixed: an SPC store into a line
the S-DSP owns was delivered only with the next round (the boot loader
reads its pointer back at once); FLG after a reset was read from the
register byte, which says echo writes are on; a one-sample ring was
written in a round of one sample.

**On the N64 in ares** (`YMIX=1`; `n64/rspmix/snesmix_rsp.c` is the
executor): Red's command ring holds three commands, so a round is one
command (`MixCmd_Round`: a header, its voice blocks, its output block)
and consecutive rounds are handed over in one, with one done message
from the last. 60 seconds a game, against the present microcode, both
with `FEPARK=1 FEDEFER=1`:

| | SMW | JM2 | Pitfall |
|---|---|---|---|
| Game RAM, frame by frame | equal (15 of 15) | equal (23 of 23) | equal (20 of 20) |
| Sound RAM | equal | equal | differs from frame 540: the echo ring, which holds sound |
| Output level a frame, mixer / present | 0.999 to 1.000 | 1.000 | 1.000 to 1.002 |
| Run stage | +18% | +22% | +16% |
| Frame (run + PPU + present) | +10% | +1% | +12% |

(SMW after the last change; the other two before it, when SMW stood at
+20% and +12%.)

**So it works, and it is slower so far.** The RSP's work fell as
planned, but the CPU's rose by more than that buys, except in JM2. Per
frame the mixer's CPU side spends about 1.7 ms in the rounds' callback
(17 rounds a frame: about 100 us a round), of which 0.75 ms is the
executor filling a slot and its cache lines, and more in the front end's
own bookkeeping at each round's two ends. The present back end is given
its work 8 times a frame; the mixer 17 times, 8 voices each. This is
CPU work of my making, not the design's floor. What to try, in order:

1. Measure where the 100 us go (the front end's timers and a PC
   profile) before changing anything.
2. The round's description is large (a voice's three stretches with
   their blocks' bytes, 4 KB for the 8 voices) and is read out of an
   8 KB data cache: a small header a voice and one pool of block bytes
   a round.
3. The output block carries 128 bytes of volumes and filter taps that
   change a few times a song: send them when they change.
4. The front end at a round's ends: nothing for a parked voice, and the
   envelope of a voice in steady sustain needs no catch-up.
5. A round of 64 samples would halve all of it; the microcode's buffers
   are sized for 32 and its data memory is nearly full.

Not done in step 5: the echo script on the host through the mixer (ring
bytes by closeness), a listen by the owner, and whether the RSP's lower
load shows on hardware, where ares's timing of the RSP against the CPU
cannot be trusted.

## Voices on the RSP (design, 2026-12-15)

**Revised the same day (owner, after the discussion below was written;
it stands where the sections below differ):**

- **Reads** of ENVX and ENDX are answered by the earless DSP on the CPU,
  exactly and without a wait. It runs only when the driver reads them,
  catching up through the register log (the late mode's replay, the
  parked voices' walk from block headers, the envelope's jumps). It no
  longer describes rounds or makes block records. A driver that never
  reads (SMW, JM2) never runs it. B and A below are not built.
- **The RSP** runs one overlay, the mixer with the voices code in a
  paging slot (no second overlay), once a frame on the normal queue
  ahead of the frame's display work, as N64 games run their audio
  task. Its done signal is the mailbox's up word, carrying its progress
  in samples (Blue wakes on it). OUTX can be published from it, late.
- **What remains on the CPU** besides the earless DSP: the register log
  and posting it once a frame, the echo ring's order against the
  driver's stores, writing back sound RAM's dirty lines before a run,
  and the store watch the earless DSP needs to stay exact.
- **Risk:** the RSP and the earless DSP are two exact copies of the
  voice logic from the same log. They part only where the driver
  rewrites sample data a voice is playing and the RSP reads newer bytes;
  the sound is then off, what the driver reads is still the chip's.
- **First measurement:** the earless DSP run only at reads, timed on the
  three games, before the RSP's voices code is written.

Owner decision 2026-12-15 ([TODO.md](TODO.md), section 2): the RSP owns
the voices; reads of ENVX and ENDX return what it last published ("B",
the default), or, behind a flag, wait for it to reach the SPC's time
("A", exact).

**Why.** Step 5 put the round's bookkeeping on the CPU, as N64 games do
(SM64's `src/audio/synthesis.c` steps each note's position and envelope
and builds the RSP's command list itself). It measured 1.8 to 2.7 ms a
frame more sound time than the present microcode. N64 games do that
work 4 times a frame and nothing reads it back; ours had to be stepped
32 samples at a time and chip-exact, on top of a front end that is
exact at every sample. Done on the RSP, the bookkeeping sits beside the
mixing it serves and the CPU's front end goes from the N64 build.

### The earless DSP, run at reads (design, 2026-12-15)

The earless DSP stays on the CPU as the driver's model of the chip. It
answers ENVX and ENDX exactly and nobody waits. It has two states:

- **Asleep.** The voices are not stepped and writes to them are not
  made (`dsp_fe_sleep`); the registers and the echo ring's position
  still are, for the CPU's own echo rules. The register log is kept from
  the last point it could wake from. A driver that never reads ENVX or
  ENDX keeps it asleep for good: SMW and JM2.
- **Awake.** As today with `FEDEFER=1`: late, from the log, brought up to
  date at a read, at a store into a line a voice may read (the store
  watch), and at a write that changes what the voices read. It costs
  what it costs today, minus the block records and round descriptions
  it no longer makes.

**Waking.** At a read while asleep: take the RSP's voices as of the end
of its last run (it steps them exactly; at a run's end it writes their
state, about 40 bytes a voice, to RDRAM beside its done signal), then
replay the log from that sample to the SPC's, and answer. The log since
the RSP's last run is at most about a frame of register writes. A wake
costs about one frame of the earless DSP's work, once.

**Falling asleep.** After a stretch with no read (a second, to start
with), it drops its state. Pitfall reads 7.5 times a frame and never
sleeps; a driver that reads only at song changes wakes for them.

**Order of samples and sound RAM while asleep.** The replay at a wake
reads sample data and directory entries as they are now, which may be
newer than at the samples it replays, if the driver rewrote sample data
a voice was playing in that stretch. That is the one way a wake can be
inexact; none of the three games does it. The undo ledger would close
it if a game needs that.

**Measured so far** (`YNULL=1`: a silent back end, so that only the
CPU's side is timed; `FESLEEP=1`: asleep from the start, no waking yet):
host replays of the three games' port writes are equal to lockstep
awake on all three, and asleep on SMW and JM2; Pitfall asleep departs
at event 114,400 of 318,004, as it should, since its reads are then
answered from voices that were not stepped.

The time in ares (2026-12-15, 60 s a game, `FEPARK=1 FEDEFER=1`
throughout; "present" is today's back end; the two others have the
silent back end, the earless DSP awake as today or asleep throughout):

| | SMW | JM2 |
|---|---|---|
| Sound, ms a frame: present / silent, awake / silent, asleep | 4.5 / 3.9 / 3.1 | 3.8 / 4.2 / 2.7 |
| Run stage, asleep against awake | -12.8% | -26.2% |
| Run stage, asleep against present | -15.6% | -28.6% |
| Frame, asleep against present | -5.2% | -17.0% |
| Game RAM and sound RAM against present, frame by frame | equal (14 of 14) | equal (23 of 23) |

Asleep against awake is what the earless DSP costs while it runs: about
0.9 ms a frame in SMW and 1.5 in JM2, more than the profile's bound
suggested (the profile timed `dsp_fe_run` only, not what the runner
does around it). The frame figures also gain from the RSP having no
sound work at all here, so they overstate what voices on the RSP will
give.

Pitfall: the silent back end hangs at its first song load (frame
about 190, while the SPC700 runs the loader; the present back end
passes it), not yet found. To frame 180, awake and asleep both run
7% faster than present, as expected: it has made no read by then.
Pitfall reads, so it would stay awake in the design.

### The voices, stepped as the RSP will (C model, 2026-12-15)

`runner/src/snes/dsp_voices.c` steps the voices a voice and a round at a
time from the round's register writes, event to event, with a state
block of fixed size: the shape the RSP's code will have. Its description
of each round must equal the earless DSP's (`mix_check` compares them
field by field and block byte by block byte, and ENVX and ENDX at each
round's end). The random self-test: 60,000 rounds at 32 and at 16
samples, all equal. The three games' port writes, 3600 frames each:

| Round | SMW | JM2 | Pitfall |
|---|---|---|---|
| 1 sample: rounds that differ | 0 of 1.9 M | 0 of 1.9 M | 0 of 1.9 M |
| 32 samples: rounds that differ (with a voice sounding) | 8 (4) | 7 (0) | 12,440 (7,770) |
| 32 samples: rounds with ENVX or ENDX otherwise | 0 | 0 | 13,980 |

With rounds of one sample the model reads sound RAM when the chip does,
and nothing differs: its rules are the earless DSP's. With rounds of 32
it reads a block at the round's end, after the driver may have written
it. In Pitfall a noise voice's sample points into page 0, where the
driver keeps its variables; its walk through them, and so when an end
flag cuts that voice, depends on the bytes at the sample it reads them.
The RSP, up to a frame behind, would follow another walk and cut the
voice at other times, audibly, and its ENDX would not be the chip's.
So the RSP cannot read sound RAM late where the driver writes what a
voice plays. Where it gets its bytes is open (TODO.md, section 2).

### The voices a frame behind, through the selective undo ledger (2026-12-15)

Owner decision 2026-12-15 ("B", TODO.md section 2). Built in the model:
`dv_round` reads sound RAM through a view (`DvMem`: sound RAM now, the
ledger of old bytes, each page's newest entry) as of the sample the chip
reads on; `dv_watch` gives the pages the voices may read in a number of
samples, from where they are at their pitch, with their loop targets
and directory entries; `dv_watch_keyon` those a key on would read.

Checked in `mix_check`: the model runs 17 rounds (about a frame) behind
the earless DSP, as the RSP will. Before each sample every byte changed
in a watched page goes into the ledger; the watched pages are published
from the model's state every 17 rounds, for the samples until the next
publication is caught up with, and added at a key-on, source or
directory write.

| A frame behind | SMW | JM2 | Pitfall | Pitfall, page 0 not watched |
|---|---|---|---|---|
| Rounds differing (with a voice sounding) | 0 | 0 | 0 | 10,888 (8,681) |
| Rounds with ENVX or ENDX different | 0 | 0 | 0 | 15,168 |
| Ledger entries a frame | 44 | 122 | 512 | |
| Most held at once | 710 | 1,084 | 1,152 | |
| Pages watched, on average | 26.5 | 24.9 | 18.8 | |

The ledger counts are an upper bound: the harness enters every byte that
changed in a watched page, the chip model's echo writes included, which
on the N64 are the RSP's own and not SPC stores. A store that writes the
byte it finds needs no entry.

In `tests/run_c_tests.sh` (no ROM): the self-test with stores into the
sample data the voices play (`DV_POKE=1`): 59,983 rounds, all equal; the
same with no page watched (`DV_PLANT=2`) differs in 55,445 and must fail.

### The voices in microcode (2026-12-15)

`n64/rspvox/rsp_snesvox.S`, its own overlay for now, with its test ROM
`n64/rspvox/test`: `dsp_voices.c` in microcode. A run is a command: each
voice through every round of the run, from event to event (a write, the
sample a block is decoded on, a key on's even sample; the pitch counter
is stepped 8 samples at a time and then one, as the RSP has no divide;
the envelope jumps from step to step). Sound RAM is read by DMA through
a 64-byte window, and through the ledger where a page changed after the
sample read at. A record per round and voice goes to RDRAM.

- **Equal to the C model:** 400 of 400 random runs (14,712 voice-rounds,
  27,670 blocks, 1,112 key ons, 29,512 ledger entries), records and the
  state after each run. Two planted errors (`RSPVOX_PLANT=1`: release by
  4 a sample; `=2`: the ledger not read) are caught.
- **Its time** (ares, runs of 17 rounds of 32): 326 RSP cycles a sample
  with 3 voices sounding and 5 released, 352 with 8 sounding and a key
  on every 4 rounds. That is more than I estimated (tens a voice, from
  the old microcode's envelope phase of 131 for all 8): the work is
  scalar, one voice at a time, with a stall on most loads. Not
  optimized yet: stepping the counter by vector, not copying the bytes
  of a released voice's blocks, fewer loads.
- **Instruction memory:** the voices code is about 3.5 KB and the
  mixer's own about 3.2 KB, beside the queue's kernel of 704 bytes. They
  cannot share one 4 KB code memory: the voices code has to be paged in
  for its pass and the mixer's back for its own, or they stay two
  overlays, each loaded once a frame.

#### Locked to the chip's work (2026-12-15)

The first version spent most of its time on its own machinery, not on
the chip's rules. Reworked so that a round of a voice does what the chip
requires and little else:

- **Register writes as operations.** The CPU turns each round's writes
  into per-voice operations (`snesvox_ops.c`: the half at a state offset
  becomes `(it & AND) | OR`; the envelope rates come from the rate table
  there). The microcode no longer decodes DSP registers.
- **Compact records.** A record keeps each block's address; the 9 bytes
  are copied only when the block's page changed after the sample it was
  read at (the ledger says so). Otherwise only the header byte is read.
- **The next block boundary, tracked.** It is found once, when something
  changes it (the run's start, a pitch write, a key on: a 16-step search,
  as the RSP has no divide), and after each boundary it follows from
  `floor($FFFF / pitch)` (the steps to the next are that or one less).
  The counter at any other sample is the counter at the last boundary
  plus pitch times at most 32, by shifts and adds.
- **Quiet rounds.** A round with no writes, no key on or held key off,
  no modulation and no reset (most rounds of most voices) takes a short
  path: the envelope to the next boundary, the block, and on. Every
  other round takes the general path, event by event.
- **Code room.** One sample of the envelope is the batched routine run
  for one sample (the separate per-sample routine is gone); the
  directory read is shared by key ons and loops; the run's ledger
  entries are read in contiguous chunks (the CPU keeps the ring's first
  16 entries again after its end). The code fills the 4 KB exactly with
  the queue's kernel.

Still equal to the C model on 400 of 400 runs (the same 14,712
voice-rounds, 27,670 blocks, 1,112 key ons, 29,512 ledger entries; 10,278
blocks copied because their page changed), and both planted errors are
caught. A voice-round (RSP cycles, runs of 17 rounds of 32, ares):

| Voices | Before | Locked | Fixed costs cut |
|---|---|---|---|
| pitch 0, silent | 453 | 407 | 320 |
| pitches like music's, all released | 1,162 | 688 | 628 |
| 3 sounding, 5 released | 1,456 | 818 | 765 |
| 8 sounding, a key on every 4 rounds | 1,405 | 970 | 971 |

"Fixed costs cut" (2026-12-16): the record goes out by an asynchronous
DMA, waited for only when the next round starts its record (it cost
about 44 cycles a round); the envelope returns at once for a voice
released at 0 (nothing can change it); the counter's multiply returns at
once for a step of 0. Paid for in code room by filling delay slots and
merging the quiet path's block step. A frame of 17 rounds with 3 voices
sounding is about 104,000 RSP cycles (1.7 ms), from 198,000. A run's start costs about 300 cycles a
voice (the boundary search), so short runs cost more a round. Still
spent on fixed costs a round (about 320 for a silent voice): the
round's setup and end, the record's fields, and the envelope call for
the first stretch's starting value. Profiling
(`RSPVOX_PROF`, the RCP clock around regions) no longer fits beside the
code; it needs regions removed to build.

### Integration (2026-12-16)

In stages, each checked against the present back end on the three games
(game RAM frame by frame) and in the host's split harness against
lockstep (`tests/run_c_tests.sh`).

**Stage A: the rounds from the voices model** (`YMIX=1 YVOX=1`,
`SNESRECOMP_YELLOW_VOX`). The mixer back end (`dsp_yellow_mix.c`) makes
its rounds from the register writes the runner posts, through the voices
(`dsp_voices.c`), instead of taking them from the earless DSP, which
sleeps. The back end follows the echo ring's position itself; the undo
ledger is kept for every store; ENVX and ENDX reads are answered by the
voices (a wait). At a stop, the writes made at the last posted sample are
applied too (a round of no samples). Two faults of the mixer back end
showed up and are fixed: a store diverted into the echo ring is due
before the sample after the one it was made in, and stores diverted
while the back end was stopped were dropped at its start.

- Host harness: with rounds of 1 sample, sample-exact against lockstep;
  with rounds of 32, what the SPC sees is lockstep's.
- The games: game RAM equal to the present back end at every frame both
  reached. Sound time higher, as expected with the voices in C on the
  CPU: SMW about 4.6 to 9.2 ms a frame, JM2 5.7 to 7.2; Pitfall much worse
  (its ENVX reads wait for the RSP's mixer).

**Stage B: the voices on the RSP.** The back end groups rounds into runs
(up to 16 rounds, about a frame) for an executor: the C model on the host,
the microcode on the N64 (`n64/rspvox/snesvox_x.c`), one command a run on
libdragon's high-priority queue. A run's records become the mixer's
rounds when it is done. Its done message takes the next of the mixer's
sequence numbers, so that the mailbox (which keeps only the latest)
stays in order. Shared converters (`n64/rspvox/snesvox_state.h`: state
both ways, a record to a round) are checked against the C model in the
test ROM.

- Sound RAM and the RSP. The microcode reads sound RAM from memory while
  the CPU stores into it. Stores made before a run go to memory before
  it is posted (a bitmap of the 16-byte lines stored into, set with each
  ledger entry). Stores made after can reach memory at any time (a cache
  eviction): so the microcode reads each block's pages' newest entry,
  and the ledger's tail just after it, after the bytes
  (`g_apu_ledger_page2`, written uncached before the store), and every
  block's bytes go into the record so that nothing reads sound RAM by
  address later. Cost in the microcode's test: released voices 628 to
  722 RSP cycles a round, 3 sounding 765 to 892.
- Bytes 0-15 again after `$FFFF` (`Apu.ramWrap`, from the padding after
  sound RAM), refreshed at each run.
- Memory: the executor's buffers are about 120 KB (two slots of 16
  rounds); a first version with three slots of 24 rounds ran out of heap
  (SMW, then JM2). In mixer builds the old microcode's output ring and the
  earless DSP's block records (64 KB each), which these builds never use,
  are now a few bytes: the heap left at start is back to about the
  present back end's.
- The ledger, made cheap enough for Pitfall. Its silent voices loop over
  blocks in page `$00`, which its driver stores into hundreds of times a
  frame; every block read looked through the ledger, and a voices run
  took over 50 ms (the mixer's waits ran out). Three changes, each exact:
  the newest entry is kept per 16-byte line, not per page (4096 pairs);
  a store of the byte's own value makes no entry; and the ledger is
  looked through from the newest entry down, stopping at the first one
  not after the read's sample (the C model and the microcode alike).
- Reads of ENVX and ENDX: the earless DSP answers, as in the present
  build. It sleeps; a read wakes it, from the S-DSP as it is at that
  sample: the voices from the executor's state at the end of the posted
  runs (a wait for those runs, not for the mixer), stepped through the
  rest by the voices model through the ledger, the registers and the
  echo ring's position from the back end. It sleeps again after 2 s
  without a read (after 64 rounds, Pitfall woke about once a frame, and
  each wake waited about 5 ms for the voices' run in flight); awake, its parked voices tell the voices on
  the RSP nothing (they need no help). A first version stepped a copy of
  the voices model instead: 11% of Pitfall's CPU time.
- The three games (ares, 60 s, the last build): game RAM equal to the
  present back end's at every frame both reached; no done message
  missed. Sound time a frame: SMW 6.1 ms against 4.6, JM2 6.3 against
  5.5, Pitfall about 19 against 7 in steady play. (An earlier build,
  before the ledger changes and the earless DSP's wake, measured SMW 4.8
  and JM2 5.5: the difference is not yet understood.) The CPU still makes
  the mixer's rounds, and in Pitfall waits for the RSP at each of its
  stores into the echo ring (17% of its time) and keeps the ledger for
  every store (about 7%). Next: stage C, the mixer making its own
  commands from the records and applying those stores itself; the
  selective ledger.

**Stage C: the mixer's rounds made on the RSP** (2026-12-16). The voices'
records keep a stretch's blocks one after another; a converter overlay
(`n64/rspvox/rsp_snesvoxcmd.S`, its C reference `snesvoxcmd_ref.h`)
makes each round's voice blocks from them, a stretch one command
(`dsp_mix_command_whole`, which the host's C path uses too); the mixer
applies the SPC's stores into the echo ring itself (`SNESMIX_R_POKES`),
so the CPU no longer waits for it to. Per run the CPU gives each round
its output block, header fields and stores, and queues the voices, the
converter and the mixer in that order. The converter equals its
reference on 1,791 random rounds (12,899 voice blocks); the mixer's test
ROM passes; the host harness is sample-exact with rounds of 1; game RAM
is equal to the present back end's on the three games; no done message
missed. The CPU makes no mixer command: the mixer's per-round CPU time
fell from about 2.4 ms a frame to 0.3-0.4 ms.

But the whole frame did not get faster. The time category quoted so far
as "sound" (`spc`, `N64_TIME_CATS`) is only the time inside the SPC's
catch-up: the round making that stage C removed ran mostly outside it
(at frame ends, in the audio callback), so that figure could not show
it. Whole-frame run time a frame, steady play (ares, 60 s):

| ms a frame | Present back end | Stage C | Silent back end, earless DSP asleep |
|---|---|---|---|
| SMW | 17.6 | 18.8 | 14.6 |
| JM2 | 12.4 | 12.7 | 7.4 |
| Pitfall | about 13.3 | about 24 | about 10.8 |

The silent back end is the floor of this design (the driver and the log,
nothing done with them): stage C is 4 to 5 ms above it in SMW and JM2,
13 in Pitfall. Profiled (SMW), the sound path's own functions account
for about 2 ms of it: the ledger (an entry, uncached, for every store),
making runs and their operations, taking the output; the rest is not yet
attributed (the RSP queue's calls from the CPU, the caches). Pitfall
adds the earless DSP awake and waits for the voices' runs.

### The split

| Job | Today | With voices on the RSP |
|---|---|---|
| Register writes | the CPU's front end applies them at their sample | logged with their sample, as now; posted raw; applied by the RSP at their sample |
| Positions, blocks, loops, key on/off, envelopes, ENDX | the CPU's front end, every sample exact | the RSP, every sample exact (event by event, not sample by sample) |
| What to mix each round | the CPU describes it (step 5) | the RSP describes it to itself |
| ENVX, ENDX reads | the CPU's front end, exact | B: the RSP's last published values; A: wait for the RSP, then read |
| Block bytes | copied by the CPU when decoded | read by the RSP from sound RAM |
| The echo ring's order against the SPC's stores | the CPU (diverted stores, waits) | unchanged |
| Hand-back of the state (saves, song loads) | the front end's export plus the mixer's | the RSP's state alone |

The CPU's front end stays on the host as the reference the RSP is
tested against. The echo ring's position, which the CPU needs for its
part, depends on ESA, EDL and time only: a small tracker of its own.

### On the RSP: a voices overlay beside the mixer

The mixer overlay is at 3,888 of 4,096 bytes of instruction memory, so
the voice logic is a second overlay ("voices"). For each run of rounds
the CPU hands over, it reads the run's register writes and steps each
voice from event to event, as `dsp_frontend.c` does in C: the next write
that concerns it, the next block (pitch counter wrap), the next envelope
step, the next even sample for a latched key on or off. Between events a
position is linear and an envelope stands still. At each round's end it
writes, per voice, what step 5's CPU code made (the mixer's commands:
position, step, envelope at both ends, blocks, key on), and publishes
ENVX, ENDX and the sample they are as of. Then the mixer overlay runs
those rounds, unchanged. Two overlay loads a run, not a round.

What a load costs, measured in the mixer's test ROM
(`RSPMIX_SWITCH=1`: a tiny mixer command alternated with one of rdpq's,
against the same in two blocks): 601 RSP cycles a switch in ares, which
gives RSP DMA no latency, so more on hardware. The game runs of step 5
hand the RSP 3.6 to 4.5 runs a frame; each run is a switch in and,
since it interrupts the display's command stream, a switch back. With
the voices overlay that is 3 switches a run: about 12 a frame, 7,000 RSP
cycles, under 1% of the RSP's time. Posting every 64 samples for fresher
reads would double it. Runs need not follow posts: a game whose driver
has not read ENVX or ENDX lately can be run less often, and one that
reads more often.

It reads block headers, block bytes and directory entries from sound RAM
in RDRAM itself. The old microcode's own pieces for this (`Env_KeyOn`,
the `PG_K` page's block walk, the ledger scan) are its starting point.

Its check, as the mixer's: a test ROM in ares runs random register logs
through it and through `dsp_frontend.c` and compares every round's
description and every published value (`n64/rspmix/test`).

### Sound RAM that the SPC has written

The RSP reads sound RAM after the SPC has gone on. Two things follow.

- **The CPU's cache.** A store by the SPC may sit in the CPU's data
  cache, not in RDRAM. Before a post, the CPU writes back the dirty lines
  of sound RAM. To find them without a cost on every store: read the
  data cache's tags (8 KB, 512 lines, `Index_Load_Tag`) and write back
  those that are dirty and inside sound RAM. ares models the tag as
  expected (`ares/n64/cpu/interpreter-ipu.cpp`, `Index_Load_Tag`: the
  physical address's bits 12-31 and valid and dirty bits in TagLo);
  hardware is to confirm. Its cost is the loop, about 40 us, which at a
  post every 2 ms is 0.3 ms a frame: too much. Cheaper: the RSP
  publishes which pages of sound RAM its voices read from; an SPC store
  into such a page takes the slow store path that exists for the echo
  ring's pages and writes its line back at once; and the full scan runs
  once a frame and at each start, for a page a voice begins to read
  after the SPC wrote it.
- **Order.** In B the RSP may read a byte the SPC stored after the
  sample the RSP is at: it sees data too new, never too old. That
  matters only for a driver that rewrites sample data a voice is
  playing, which none of the three games does. In A the RSP reads
  through the undo ledger (every store with its time and old value), as
  the old microcode's voice-major variant does today; its cost on every
  SPC store is A's price.

### Reads in B: how stale, and the driver's own writes

The RSP's published values lag the SPC by the samples not yet posted
plus the rounds queued. Today the runner posts every 256 samples (8 ms)
or at a frame's end; with this design it posts every 64 (2 ms), so a
value is at most about 2 ms plus the RSP's queue behind. Where the
driver itself changed a bit after the published sample, the CPU applies
its own write: an ENDX write (which clears every bit) or a key on reads
as ENDX 0 for those voices, and a key on reads as ENVX 0. So a driver
that clears ENDX and polls it, or keys on and checks ENDX, does not see
the old bit come back.

### Exact reads in A

A read of ENVX or ENDX posts what is owed, ends the round in the making
at the SPC's sample (a short round), waits for the RSP to publish it,
and reads. With the voices exact on the RSP, the value is the chip's.
The wait is the cost: about 0.2 ms each, by step 5's waits. Pitfall
reads about 8 times a frame; SMW and JM2 never.

### What this removes from the CPU, and what it costs

Measured 2026-12-15 in ares, 60 s a game, present back end with
`FEPARK=1 FEDEFER=1`:

| ms a frame | SMW | JM2 | Pitfall |
|---|---|---|---|
| Sound, all of it (no profiling) | 4.5 | 3.8 | 7.3 |
| The front end's run (`dsp_fe_run`, `N64_FE_PROF`), at most | 1.25 | 1.54 | 0.58 |
| The mixer of step 5, sound in all | 7.2 | 6.3 | 9.2 |
| Driver reads of ENVX and ENDX a frame | 0 | 0 | 7.5 |

The profile's timers cost about as much as they measure (SMW's sound
time is 6.0 ms with them, 4.5 without), so the front end's real share is
below these figures. Against the step 5 mixer, the design removes the
front end and the round building, about 2.7 / 2.5 / 1.9 ms of excess.
Against the present back end the gain is the front end's share plus the
block records and the log's decode into the old microcode's operations
(not yet measured): about 1 ms a frame in SMW and JM2 at most, about
0.5 ms in Pitfall, whose sound time is mostly the driver's time-keeping
(TODO.md, section 4).

On the RSP, a bound on the voices overlay: the old microcode's phase C
(key on and off, reset, envelope; 8 voices in the lanes, every sample)
costs 131 RSP cycles a sample (883 with it, 752 without, its test ROM
with `RSPDSP_VM=0 RSPDSP_REAL_PITCH`, ares; the first try timed the
voice-major variant, which the switch does not touch). Done sample by
sample, the voices would cost about that; stepped from event to event,
as planned, a voice whose envelope and pitch stand still costs a few
dozen cycles a round, not 32 samples' worth. Added: the tag scan
once a frame (about 40 us), stores into pages the voices read taking
the slow path, the posting itself.

### What it does not settle

- **Pitch modulation.** A modulated voice's position follows the
  previous voice's output, so its blocks are known only after that voice
  is mixed. The voices overlay cannot describe it ahead; the mixer would
  have to walk it itself, sample by sample. Step 6, as before.
- **EDL 0** and voices reading the echo ring: step 6, as before.
- **OUTX** becomes possible (the mixer has each voice's samples), a
  round late.

### Order of work

1. Numbers first: the front end's share today; the old microcode's
   envelope and counter phases by omission, as a bound on what the
   voices overlay will cost.
2. The voices overlay and its test ROM against `dsp_frontend.c`.
3. The CPU side: raw log, posting every 64 samples, the tag scan,
   published reads (B) and the waiting read (A), the echo tracker; the
   front end off in the N64 build.
4. The three games in ares against the present back end: game RAM,
   output level, sound time a frame. Then a listen.

## Sample data that changes

*(Superseded for sample data by point 3 of step 5's design: blocks are
copied at decode time. The echo ring's rules still hold.)*


The RSP fetches a voice's blocks when its round runs, after the driver
has gone on. The late mode's watch already knows the lines of sound RAM a
voice may read; a store into one brings the front end up to date. For the
mixer the same store must also wait until the RSP has run the rounds
already queued, so that they read the old bytes. In the three test games
no store lands in sample data a sounding voice plays
([DSP_FRONT_END.md](DSP_FRONT_END.md), "What the voices do"); a game that
streams samples pays the wait. The directory is read by the front end, not
by the RSP.

The echo ring is sound RAM too, and the driver may read or clear it. The
rules of the present stream path (a read of lines the S-DSP has still to
write waits for it; a store there goes to the S-DSP in order) carry over a
round at a time.

## Budget

Instruction memory: libdragon's mixer is 3280 bytes with PCM, stereo
sources and three residual widths, none of which is needed; the echo and
output command is new. Data memory: the round's four buffers are 256
bytes at 32 samples (libdragon's is 2048 for 512), which leaves room for
the 2 KB Gaussian table beside the decode window (320 bytes) and the
filter table (128 bytes). Both have to be shown by building it.

RSP time, estimated from libdragon's stated costs, not measured: 8
voices, all sounding, at about 12 cycles a voice-sample (resampling with
the second gather for the coefficients, and decoding at a typical pitch)
is about 100 cycles a sample, plus the echo pass and each command's
fetches. Against 880.

## How it is checked

1. The C model against `dsp.c`: the three games' own register logs and
   random ones, a voice at a time and mixed, as signal-to-difference
   ratios; the cases that differ by design (above) named and bounded.
2. The microcode against the C model: equal, every sample.
3. In ares on the three games: the front end's hashes (game RAM, sound
   RAM) unchanged; output level by frame against the present microcode;
   the RSP's time.
4. A listen, by the owner.

## Order of work

1. The C model of the mixer and its closeness test (host only).
2. The voice kernel in microcode (fetch, decode, resample, ramp, add) and
   its time for one voice in ares, against 110 cycles a voice-sample. If
   it is not several times cheaper, stop and look again.
3. The front end's round commands: positions and envelopes at the ends.
4. Echo and output; noise.
5. The CPU side (queueing rounds, the wait on a store into playing
   sample data), then the three games: numbers, levels, a listen.
6. Pitch modulation, EDL 0, voices that play from the echo ring.
7. The present microcode, its variants and its exactness test stay as the
   reference until the mixer has numbers on the three games and the owner
   decides.

With the mixer the front end needs a voice's place only at a round's ends
and at the samples its blocks end or loop, not at every block: the
per-block events that remain for sounding voices can go the way the parked
voices' did (read ahead, compute the sample). That is a later saving on
the CPU side, not part of the first build.
