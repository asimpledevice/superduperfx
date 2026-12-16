/* The S-DSP as a mixer (docs/n64/YELLOW_MIXER.md): the C model of what the
 * RSP microcode is to do, a voice and a round at a time. It is not the
 * S-DSP sample for sample (dsp.c is); it is what the microcode must equal.
 *
 * A voice's samples are a stream of decoded BRR blocks. Its window holds
 * the last 3 samples before the block it is playing, that block's 16, and
 * the blocks a round decodes after it. A round's output sample j is
 * interpolated at u0 + (j + 1) * step, in 1/4096 of a sample from the
 * start of the block being played, with the S-DSP's own Gaussian taps. */
#ifndef SNES_DSP_MIX_H
#define SNES_DSP_MIX_H

#include <stdint.h>
#include <stdbool.h>

enum { kDspMixRound = 32, kDspMixRoundMax = 64, kDspMixMaxBlocks = 10, kDspMixWindow = 19 + 16 * kDspMixMaxBlocks };

/* What a voice keeps between rounds: the window's first 19 samples, and
 * the last two samples it decoded, which the next block's filter starts
 * from. They are the window's last two except after a key on, which
 * clears the window (dsp_mix_key_on) and, as on the S-DSP, not them. */
typedef struct { int16_t w[19]; int16_t old, older; } DspMixVoice;
void dsp_mix_key_on(DspMixVoice *v);

/* Decode n blocks (their addresses in sound RAM) after the voice's 19
 * samples, into win[19 ...]; win[0..18] are the voice's. exact: sample by
 * sample as the S-DSP does (the reference for the vector form). */
void dsp_mix_decode(const DspMixVoice *v, const uint8_t *aram, const uint16_t *blocks, int n,
                    int16_t win[kDspMixWindow], bool exact);
/* The voice's samples from..to-1 of a round. Sample from + k is
 * interpolated at pos0 + (k + 1) * step, positions in 1/65536 of a sample
 * from the start of the block being played (a pitch p of the S-DSP is a
 * step of p << 4), under the envelope g0 + ((k * dg) >> 16), with the
 * voice's two volumes, which stand for the round. The arithmetic is the
 * S-DSP's (interpolate, times the envelope >> 11, times a volume >> 6), so
 * a round in which neither pitch nor envelope changes is the S-DSP's
 * sample for sample. Writes the voice's left and right contributions. */
void dsp_mix_voice(const int16_t win[kDspMixWindow], uint32_t pos0, uint32_t step, int from, int to,
                   int g0, int32_t dg, int vol_l, int vol_r, int32_t *left, int32_t *right);
/* The step and the envelope's increment for a stretch of n samples that
 * goes from u0 to u_end (1/4096 of a sample) and from envelope g0 at its
 * first sample to g1 at its last. */
static inline uint32_t dsp_mix_step(uint32_t u0, uint32_t u_end, int n) { return (uint32_t)((((uint64_t)(u_end - u0)) << 4) / (uint32_t)n); }
static inline int32_t dsp_mix_dg(int g0, int g1, int n) { return n > 1 ? (int32_t)(((int64_t)(g1 - g0) << 16) / (n - 1)) : 0; }
/* After a round that decoded n blocks: the window's last 19 samples. */
void dsp_mix_keep(DspMixVoice *v, const int16_t win[kDspMixWindow], int n);

/* A stretch of a voice's samples as the front end describes it
 * (DspFeSeg, dsp_frontend.h), as the commands the mixer takes: each with at
 * most two runs of adjoining blocks and kDspMixMaxBlocks blocks, the
 * samples its blocks reach, and the position, step and envelope they start
 * from. Returns how many (0: nothing to do), or -1 if max is too few. */
typedef struct {
  uint8_t from, to;
  bool key_on;
  uint8_t n0, n1;
  uint16_t blk0, blk1;
  uint32_t pos, step;
  int32_t dg;
  int16_t g0;
} DspMixCmd;
struct DspFeSeg;
int dsp_mix_commands(const struct DspFeSeg *seg, DspMixCmd *out, int max);
/* The same as one command, the stretch's blocks one run (they lie one
 * after another where they are kept: the voices' records): 0, 1, or -1
 * if they are more than kDspMixMaxBlocks. What the RSP's converter makes
 * (n64/rspvox/rsp_snesvoxcmd.S). */
int dsp_mix_command_whole(const struct DspFeSeg *seg, DspMixCmd *c);

/* ---- The round's buses, the echo and the output ---------------------------
 * A round has four buses of 16-bit samples: dry left and right, and what
 * goes into the echo, left and right. Each voice's command adds its
 * samples to them in voice order with saturation, as the S-DSP's running
 * sums do. The round's last command (dsp_mix_output) reads the round's
 * slots of the echo ring, all of them before any is written, runs the
 * 8-tap filter over them, and makes the output: the dry bus at the master
 * volume plus the filter's result at the echo volume. It writes the ring
 * back (echo in plus feedback) if echo writes are on. The arithmetic is
 * the S-DSP's, so with a ring no shorter than a round (EDL not 0) and
 * registers that hold through the round it is the S-DSP's output. */
typedef struct {
  int16_t fir_l[7], fir_r[7];   /* the ring's last 7 samples (halved), oldest first */
  int16_t noise; uint16_t noise_count;
} DspMixBus;
void dsp_mix_bus_reset(DspMixBus *b);
/* The noise generator's value at each of n samples, at the rate of FLG's
 * low 5 bits; a noise voice plays it in place of its sample. */
void dsp_mix_noise(DspMixBus *b, int flg_rate, int n, int16_t *out);
int dsp_mix_noise_period(int flg_rate);   /* samples a step; 0: the generator stands */
/* A noise voice's samples from..to-1: as dsp_mix_voice, from the noise. */
void dsp_mix_voice_noise(const int16_t *noise, int from, int to, int g0, int32_t dg, int vol_l, int vol_r,
                         int32_t *left, int32_t *right);
/* Add a voice's samples from..to-1 to the buses (bus[0..1] dry, bus[2..3] echo in). */
void dsp_mix_add(int16_t bus[4][kDspMixRoundMax], const int32_t *left, const int32_t *right, int from, int to, bool echo);
typedef struct {
  uint8_t n;                    /* samples in the round */
  bool echo_writes, mute;
  int8_t mvol_l, mvol_r, evol_l, evol_r, feedback, fir[8];
  uint16_t esa;                 /* the ring's address in sound RAM */
  uint16_t index, remain;       /* its slot at the round's first sample; samples before it wraps */
  uint16_t delay;               /* its length in samples (1 for EDL 0) */
} DspMixOutCmd;
/* out: n stereo samples. ring: the 64K the echo ring is in (sound RAM). */
void dsp_mix_output(DspMixBus *b, uint8_t *ring, const DspMixOutCmd *c, int16_t bus[4][kDspMixRoundMax], int16_t *out);

#endif
