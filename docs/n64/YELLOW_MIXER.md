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

## Sample data that changes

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
