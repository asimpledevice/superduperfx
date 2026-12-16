/* The S-DSP as a mixer: the C model (dsp_mix.h, docs/n64/YELLOW_MIXER.md). */
#include "dsp_mix.h"
#include "dsp_frontend.h"

#include <string.h>

extern const uint16_t gaussValues[512];   /* dsp.c */

/* ---- BRR, eight samples a step ------------------------------------------
 * A BRR sample is its residual plus a fixed combination of the two samples
 * before it. Over a half-block of 8 that is a fixed matrix: sample i is
 * the sum of the residuals 0..i, each times the filter's response i - k
 * steps on, plus the two samples before the half times their responses.
 * The responses are kept at a scale of 2048, rounded, as the RSP's
 * multiply-accumulate takes them. Nothing is clamped inside a half; the
 * S-DSP clamps and wraps every sample, so a half in which a sample
 * overflows is decoded sample by sample (below).
 *
 * This form is not the mixer's default (DSP_MIX_BRR_EXACT). Measured on the
 * three games (tools/n64/mix/mix_check.c, 2026-12-14): a half is within a
 * few units of the S-DSP's from the same history, but the S-DSP's shifts
 * round each filter term down, by an amount that depends on the samples,
 * and filter 2 rings: on a quiet sample the difference stays at tens of
 * units (JM2: a voice at 20 dB of signal to difference, 46 dB decoded
 * sample by sample). */
static int16_t s_h[4][8];        /* response to a residual, 0..7 steps on */
static int16_t s_p1[4][8];       /* response of sample i to the sample before the half */
static int16_t s_p2[4][8];       /* and to the one before that */
/* The S-DSP makes each sample's filter terms by shifts, which round down:
 * about one unit a sample too low against the exact fractions (filter 1:
 * 15/32 of a unit; 2: 31/64 + 15/32; 3: 63/128 + 15/32), and the filter
 * carries that on. Over a half it is this much at each sample, on average;
 * added in with the half a unit that rounds the sum to nearest. */
static int32_t s_c[4][8];
static bool s_tables;
uint32_t g_dsp_mix_halves, g_dsp_mix_slow_halves;   /* halves decoded; of them sample by sample */

static void tables(void) {
  /* a: of the last sample, b: of the one before, as fractions of 2048
   * (filter 1: 15/16; 2: 61/32 and -15/16; 3: 115/64 and -13/16) */
  static const int a[4] = {0, 1920, 3904, 3680}, b[4] = {0, 0, -1920, -1664};
  for (int f = 0; f < 4; f++) {
    double h[10] = {0}, x1 = 0, x2 = 0;
    /* impulse response: h[0] = 1 */
    for (int i = 0; i < 8; i++) {
      const double y = (i == 0 ? 1.0 : 0.0) + a[f] / 2048.0 * x1 + b[f] / 2048.0 * x2;
      h[i] = y; x2 = x1; x1 = y;
    }
    for (int i = 0; i < 8; i++) s_h[f][i] = (int16_t)(h[i] * 2048.0 + (h[i] < 0 ? -0.5 : 0.5));
    { static const double down[4] = {0, 15.0 / 32, 31.0 / 64 + 15.0 / 32, 63.0 / 128 + 15.0 / 32};
      double sum = 0;
      for (int i = 0; i < 8; i++) {
        sum += h[i];
        const double c = -down[f] * sum * 2048.0;
        s_c[f][i] = (int32_t)(c - 0.5) + (f ? 1024 : 0);
      } }
    /* response to the last sample before the half (x1 = 1, x2 = 0), and to the one before (x1 = 0, x2 = 1) */
    for (int which = 0; which < 2; which++) {
      x1 = which == 0; x2 = which == 1;
      for (int i = 0; i < 8; i++) {
        const double y = a[f] / 2048.0 * x1 + b[f] / 2048.0 * x2;
        (which ? s_p2 : s_p1)[f][i] = (int16_t)(y * 2048.0 + (y < 0 ? -0.5 : 0.5));
        x2 = x1; x1 = y;
      }
    }
  }
  s_tables = true;
}

static inline int residual(int n, int shift) {
  if (n > 7) n -= 16;
  return shift <= 12 ? (n << shift) >> 1 : (n < 0 ? -2048 : 0);
}
static inline int clip15(int s) {
  s = s < -0x8000 ? -0x8000 : s > 0x7fff ? 0x7fff : s;
  return ((int16_t)((s & 0x7fff) << 1)) >> 1;
}
/* dsp.c's dsp_brrStep */
static inline int brr_exact(int r, int filter, int old, int older) {
  int s = r;
  switch (filter) {
    case 1: s += old + (-old >> 4); break;
    case 2: s += 2 * old + ((3 * -old) >> 5) - older + (older >> 4); break;
    case 3: s += 2 * old + ((13 * -old) >> 6) - older + ((3 * older) >> 4); break;
  }
  return clip15(s);
}

void dsp_mix_decode(const DspMixVoice *v, const uint8_t *aram, const uint16_t *blocks, int n,
                    int16_t win[kDspMixWindow], bool exact) {
  if (!s_tables) tables();
  memcpy(win, v->w, sizeof v->w);
  int16_t *out = win + 19;
  int last1 = v->old, last2 = v->older;   /* (the filter's history: not the window's after a key on) */
  for (int k = 0; k < n; k++, out += 16) {
    const uint16_t at = blocks[k];
    const uint8_t header = aram[at];
    const int shift = header >> 4, filter = (header >> 2) & 3;
    int r[16];
    for (int i = 0; i < 8; i++) {
      const uint8_t byte = aram[(uint16_t)(at + 1 + i)];
      r[2 * i] = residual(byte >> 4, shift);
      r[2 * i + 1] = residual(byte & 0xf, shift);
    }
    if (exact) {
      int old = last1, older = last2;
      for (int i = 0; i < 16; i++) { const int s = brr_exact(r[i], filter, old, older); older = old; old = s; out[i] = (int16_t)s; }
      last1 = out[15]; last2 = out[14];
      continue;
    }
    for (int half = 0; half < 2; half++) {
      int16_t *o = out + 8 * half;
      const int x1 = half ? o[-1] : last1, x2 = half ? o[-2] : last2;
      int32_t y[8];
      for (int i = 0; i < 8; i++) {
        int64_t acc = (int64_t)s_p1[filter][i] * x1 + (int64_t)s_p2[filter][i] * x2 + s_c[filter][i];
        for (int q = 0; q <= i; q++) acc += (int64_t)s_h[filter][i - q] * r[8 * half + q];
        y[i] = (int32_t)(acc >> 11);
      }
      /* A sample outside 15 bits is one the S-DSP clamps or wraps, and what
       * it wraps to feeds the samples after it: such a half is decoded
       * sample by sample instead. (Some games' samples do it often.) */
      bool over = false;
      for (int i = 0; i < 8; i++) over |= y[i] < -0x4000 || y[i] > 0x3fff;
      if (over) {
        int old = x1, older = x2;
        for (int i = 0; i < 8; i++) { const int e = brr_exact(r[8 * half + i], filter, old, older); older = old; old = e; o[i] = (int16_t)e; }
        g_dsp_mix_slow_halves++;
      } else {
        for (int i = 0; i < 8; i++) o[i] = (int16_t)y[i];
      }
      g_dsp_mix_halves++;
    }
    last1 = out[15]; last2 = out[14];
  }
}

/* dsp.c's dsp_interpolate, at a position in 1/65536 of a sample */
static inline int interpolate(const int16_t *buf, uint32_t pos) {
  const int at = (int)(pos >> 16), offset = (pos >> 8) & 0xff;
  int out = (gaussValues[0xff - offset] * buf[at]) >> 10;
  out += (gaussValues[0x1ff - offset] * buf[at + 1]) >> 10;
  out += (gaussValues[0x100 + offset] * buf[at + 2]) >> 10;
  out = (int16_t)(out & 0xffff);
  out += (gaussValues[offset] * buf[at + 3]) >> 10;
  out = out < -0x8000 ? -0x8000 : out > 0x7fff ? 0x7fff : out;
  return out >> 1;
}

void dsp_mix_voice(const int16_t win[kDspMixWindow], uint32_t pos0, uint32_t step, int from, int to,
                   int g0, int32_t dg, int vol_l, int vol_r, int32_t *left, int32_t *right) {
  for (int j = from; j < to; j++) {
    const int k = j - from;
    const int g = g0 + (int)(((int64_t)k * dg) >> 16);
    const int16_t s = (int16_t)((interpolate(win, pos0 + (uint32_t)(k + 1) * step) * g) >> 11);
    left[j] = (s * vol_l) >> 6;
    right[j] = (s * vol_r) >> 6;
  }
}

void dsp_mix_keep(DspMixVoice *v, const int16_t win[kDspMixWindow], int n) {
  memcpy(v->w, win + 16 * n, sizeof v->w);
  if (n) { v->old = v->w[18]; v->older = v->w[17]; }
}

void dsp_mix_key_on(DspMixVoice *v) { memset(v->w, 0, sizeof v->w); }

int dsp_mix_commands(const DspFeSeg *seg, DspMixCmd *out, int max) {
  const int n = seg->to - seg->from;
  if (n <= 0 && !seg->nblocks && !seg->key_on) return 0;
  uint32_t pos = seg->u0 << 4;
  const uint32_t step = n > 0 ? dsp_mix_step(seg->u0, seg->u_end, n) : 0;
  const int32_t dg = n > 0 ? dsp_mix_dg(seg->g0, seg->g1, n) : 0;
  int j = seg->from, b = 0, count = 0;
  for (;;) {
    if (count == max) return -1;
    DspMixCmd *c = &out[count];
    memset(c, 0, sizeof *c);
    /* two runs of adjoining blocks */
    int nb = 0;
    for (int run = 0; run < 2 && b + nb < seg->nblocks && nb < kDspMixMaxBlocks; run++) {
      const int first = b + nb;
      int len = 1;
      while (first + len < seg->nblocks && nb + len < kDspMixMaxBlocks &&
             seg->blocks[first + len] == (uint16_t)(seg->blocks[first + len - 1] + 9)) len++;
      if (run == 0) { c->blk0 = seg->blocks[first]; c->n0 = (uint8_t)len; }
      else { c->blk1 = seg->blocks[first]; c->n1 = (uint8_t)len; }
      nb += len;
    }
    const bool last = b + nb == seg->nblocks;
    int to = seg->to;
    if (!last && j < seg->to) {
      /* the samples whose taps lie inside 19 + 16 nb: pos + k * step < 16 (nb + 1) */
      const uint32_t limit = (uint32_t)(16 * (nb + 1)) << 16;
      const uint32_t reach = step ? (limit - 1 - pos) / step : (uint32_t)(seg->to - j);
      if ((uint32_t)(seg->to - j) > reach) to = j + (int)reach;
    }
    c->from = (uint8_t)j; c->to = (uint8_t)to;
    c->key_on = seg->key_on && count == 0;
    c->pos = pos; c->step = step; c->dg = dg;
    c->g0 = (int16_t)(seg->g0 + (int)(((int64_t)(j - seg->from) * dg) >> 16));
    count++;
    pos += (uint32_t)(to - j) * step - ((uint32_t)(16 * nb) << 16);
    j = to; b += nb;
    if (last) return count;
  }
}

int dsp_mix_command_whole(const DspFeSeg *seg, DspMixCmd *c) {
  const int n = seg->to - seg->from;
  if (n <= 0 && !seg->nblocks && !seg->key_on) return 0;
  if (seg->nblocks > kDspMixMaxBlocks) return -1;
  memset(c, 0, sizeof *c);
  c->blk0 = seg->nblocks ? seg->blocks[0] : 0; c->n0 = seg->nblocks;
  c->from = seg->from; c->to = seg->to; c->key_on = seg->key_on;
  c->pos = seg->u0 << 4;
  c->step = n > 0 ? dsp_mix_step(seg->u0, seg->u_end, n) : 0;
  c->dg = n > 0 ? dsp_mix_dg(seg->g0, seg->g1, n) : 0;
  c->g0 = (int16_t)seg->g0;
  return 1;
}

/* ---- Buses, echo, output (dsp_mix.h) ------------------------------------- */
static inline int clamp16(int x) { return x < -0x8000 ? -0x8000 : x > 0x7fff ? 0x7fff : x; }

void dsp_mix_bus_reset(DspMixBus *b) { memset(b, 0, sizeof *b); b->noise = -0x4000; }

int dsp_mix_noise_period(int flg_rate) {
  /* (dsp.c, rateValues) */
  static const uint16_t kRate[32] = {0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
                                     64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1};
  return kRate[flg_rate & 31];
}

void dsp_mix_noise(DspMixBus *b, int flg_rate, int n, int16_t *out) {
  /* (dsp_handleNoise: a sample plays the value from before its own step) */
  const unsigned rate = (unsigned)dsp_mix_noise_period(flg_rate);
  for (int j = 0; j < n; j++) {
    out[j] = b->noise;
    if (!rate) continue;
    if (++b->noise_count >= rate) {
      const int bit = (b->noise ^ (b->noise >> 1)) & 1;
      const int x = ((b->noise >> 1) & 0x3fff) | bit << 14;
      b->noise = (int16_t)((int16_t)((x & 0x7fff) << 1) >> 1);
      b->noise_count = 0;
    }
  }
}

void dsp_mix_voice_noise(const int16_t *noise, int from, int to, int g0, int32_t dg, int vol_l, int vol_r,
                         int32_t *left, int32_t *right) {
  for (int j = from; j < to; j++) {
    const int g = g0 + (int)(((int64_t)(j - from) * dg) >> 16);
    const int16_t s = (int16_t)((noise[j] * g) >> 11);
    left[j] = (s * vol_l) >> 6;
    right[j] = (s * vol_r) >> 6;
  }
}

void dsp_mix_add(int16_t bus[4][kDspMixRoundMax], const int32_t *left, const int32_t *right, int from, int to, bool echo) {
  for (int j = from; j < to; j++) {
    /* (A voice's sample is within 16 bits but for one case, the lowest
     * sample at volume -128, which the S-DSP adds as 32768.) */
    const int l = clamp16(left[j]), r = clamp16(right[j]);
    bus[0][j] = (int16_t)clamp16(bus[0][j] + l);
    bus[1][j] = (int16_t)clamp16(bus[1][j] + r);
    if (echo) {
      bus[2][j] = (int16_t)clamp16(bus[2][j] + l);
      bus[3][j] = (int16_t)clamp16(bus[3][j] + r);
    }
  }
}

void dsp_mix_output(DspMixBus *b, uint8_t *ring, const DspMixOutCmd *c, int16_t bus[4][kDspMixRoundMax], int16_t *out) {
  int16_t h[2][7 + kDspMixRoundMax];
  uint16_t adr[kDspMixRoundMax];
  const int n = c->n;
  memcpy(h[0], b->fir_l, sizeof b->fir_l);
  memcpy(h[1], b->fir_r, sizeof b->fir_r);
  /* The round's slots, read before any is written. */
  uint32_t index = c->index, remain = c->remain;
  for (int j = 0; j < n; j++) {
    const uint16_t a = adr[j] = (uint16_t)(c->esa + index * 4);
    h[0][7 + j] = (int16_t)((int16_t)(ring[a] | ring[(uint16_t)(a + 1)] << 8) >> 1);
    h[1][7 + j] = (int16_t)((int16_t)(ring[(uint16_t)(a + 2)] | ring[(uint16_t)(a + 3)] << 8) >> 1);
    index++;
    if (--remain == 0) { remain = c->delay; index = 0; }
  }
  const int mvol[2] = {c->mvol_l, c->mvol_r}, evol[2] = {c->evol_l, c->evol_r};
  for (int j = 0; j < n; j++) {
    for (int ch = 0; ch < 2; ch++) {
      /* (dsp_handleEcho: seven taps summed in 16 bits, the eighth added with a clamp, the low bit cleared) */
      int sum = 0;
      for (int i = 0; i < 7; i++) sum += (h[ch][j + i] * c->fir[i]) >> 6;
      sum = (int16_t)sum;
      sum += (int16_t)((h[ch][j + 7] * c->fir[7]) >> 6);
      sum = clamp16(sum) & ~1;
      const int dry = clamp16((bus[ch][j] * mvol[ch]) >> 7);
      out[2 * j + ch] = c->mute ? 0 : (int16_t)clamp16(dry + ((sum * evol[ch]) >> 7));
      if (c->echo_writes) {
        const int in = clamp16(bus[2 + ch][j] + ((sum * c->feedback) >> 7)) & 0xfffe;
        const uint16_t a = (uint16_t)(adr[j] + 2 * ch);
        ring[a] = (uint8_t)in; ring[(uint16_t)(a + 1)] = (uint8_t)(in >> 8);
      }
    }
  }
  memcpy(b->fir_l, h[0] + n, sizeof b->fir_l);
  memcpy(b->fir_r, h[1] + n, sizeof b->fir_r);
}
