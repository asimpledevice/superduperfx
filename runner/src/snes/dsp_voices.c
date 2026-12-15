/* The S-DSP's voices a voice and a round at a time (dsp_voices.h). The
 * rules are the earless DSP's (dsp_frontend.c: voice_sample, decode,
 * env_catch_up_jump, the rounds), which follow dsp.c. */
#include <string.h>

#include "dsp.h"
#include "dsp_voices.h"

/* ---- Envelope (dsp_frontend.c env_gain, env_tick) ----------------------- */
static void env_gain(DvVoice *v, bool live_gain) {
  if (v->state == 4) {
    v->gain -= 8;
    if (v->gain > 0x7ff) v->gain = 0;
    return;
  }
  if (live_gain) {
    switch (v->gain_mode) {
      case 0: v->gain -= 32; if (v->gain > 0x7ff) v->gain = 0; break;
      case 1: v->gain -= ((v->gain - 1) >> 8) + 1; break;
      case 2: v->gain += 32; if (v->gain > 0x7ff) v->gain = 0x7ff; break;
      case 3: v->gain += v->gain < 0x600 ? 32 : 8; if (v->gain > 0x7ff) v->gain = 0x7ff; break;
    }
  } else if (v->state == 0) {
    v->gain += v->rates[0] == 1 ? 1024 : 32;
    if (v->gain > 0x7ff) v->gain = 0x7ff;
  } else {
    v->gain -= ((v->gain - 1) >> 8) + 1;
  }
  if (v->state == 0 && v->gain >= 0x7e0) {
    v->state = 1;
    if (v->gain > 0x7ff) v->gain = 0x7ff;
  } else if (v->state == 1 && v->gain < v->sustain) {
    v->state = 2;
  }
}
static void env_tick(DvVoice *v) {
  const bool releasing = v->state == 4;
  const bool live_gain = !releasing && v->use_gain;
  if (releasing) {
    env_gain(v, live_gain);
  } else if (!(live_gain && v->direct_gain)) {
    const uint16_t rate = live_gain ? v->rates[3] : v->rates[v->state > 2 ? 2 : v->state];
    if (rate != 0) {
      const uint16_t rc = (uint16_t)(v->rate_counter + 1);
      if (rc >= rate) { v->rate_counter = 0; env_gain(v, live_gain); }
      else v->rate_counter = rc;
    }
  } else {
    v->gain = v->gain_value;
  }
}

/* The voice's own state while a round is stepped. */
typedef struct {
  DvVoice *v;
  const DvMem *m;
  uint32_t s0;       /* the round's first sample */
  int bit;
  uint8_t odd;       /* the round's first sample is odd */
  uint16_t dir;
  bool reset;
} Run;
static inline bool even(const Run *r, int j) { return ((j + r->odd) & 1) == 0; }

/* Samples [j, k) of the envelope with nothing else among them: key off
 * (on even samples) and reset act on each (env_catch_up_jump). */
static void env_advance(const Run *r, DvVoice *v, int j, int k) {
  if (v->pmod) return;
  while (j < k) {
    const uint32_t n = (uint32_t)(k - j);
    if (r->reset) { v->state = 4; v->gain = 0; break; }
    if (v->key_off && v->state != 4) {
      if (even(r, j)) v->state = 4;
      env_tick(v);
      j++;
      continue;
    }
    if (v->state == 4) {
      if (!v->gain) break;
      const uint32_t t = ((uint32_t)v->gain + 7u) / 8u < n ? ((uint32_t)v->gain + 7u) / 8u : n;
      v->gain = (uint32_t)v->gain >= 8u * t ? (uint16_t)(v->gain - 8u * t) : 0;
      j += (int)t;
      continue;
    }
    const bool live_gain = v->use_gain;
    if (live_gain && v->direct_gain) { v->gain = v->gain_value; break; }
    const uint16_t rate = live_gain ? v->rates[3] : v->rates[v->state > 2 ? 2 : v->state];
    if (!rate) break;
    const uint32_t until = (uint32_t)v->rate_counter + 1u >= rate ? 1u : (uint32_t)rate - v->rate_counter;
    if (until > n) { v->rate_counter = (uint16_t)(v->rate_counter + n); break; }
    v->rate_counter = 0;
    env_gain(v, live_gain);
    j += (int)until;
  }
}
/* The envelope after sample j's step, predicted from here (round_gain_after). */
static uint16_t gain_after(const Run *r, const DvVoice *v, int j) {
  if (v->pmod) return 0;
  DvVoice c = *v;
  env_advance(r, &c, j, j + 1);
  return c.gain;
}

/* A block decoded on sample j (dsp_frontend.c decode). */
static void decode(Run *r, DvState *st, int j, DspFeVoiceRound *out) {
  DvVoice *v = r->v;
  const uint32_t t = r->s0 + (uint32_t)j;
  if (v->prev_flags == 1 || v->prev_flags == 3) {
    const uint16_t p = (uint16_t)(r->dir + 4 * v->srcn);
    v->offset = (uint16_t)(dv_read(r->m, (uint16_t)(p + 2), t) | dv_read(r->m, (uint16_t)(p + 3), t) << 8);
    if (v->prev_flags == 1) { v->state = 4; v->gain = 0; }
    st->endx |= (uint8_t)r->bit;
  }
  uint8_t b[9];
  for (int k = 0; k < 9; k++) b[k] = dv_read(r->m, (uint16_t)(v->offset + k), t);
  DspFeSeg *g = &out->seg[out->nseg - 1];
  if (g->nblocks < kDspFeRoundBlocks) {
    memcpy(g->data[g->nblocks], b, 9);
    g->blocks[g->nblocks++] = v->offset; g->wraps++;
  } else out->over = true;
  v->prev_flags = b[0] & 3;
  v->offset = (uint16_t)(v->offset + 9);
}

static void seg_init(DspFeSeg *g) {
  g->from = g->to = 0; g->key_on = false; g->nblocks = g->wraps = 0;
  g->u0 = g->u_end = 0; g->g0 = g->g1 = 0;
}

/* Sample j (voice_sample, the envelope stepped at every sample). */
static void sample(Run *r, DvState *st, int j, int n, DspFeVoiceRound *out) {
  DvVoice *v = r->v;
  const uint32_t nc = (uint32_t)v->counter + v->pitch;
  const uint16_t c_before = v->counter, g_before = v->gain;
  bool kon = false;
  if (nc > 0xffff) decode(r, st, j, out);
  v->counter = (uint16_t)nc;
  if (even(r, j)) {
    if (v->key_off) {
      v->state = 4;
    } else if (v->key_on) {
      v->key_on = false;
      v->prev_flags = 0;
      const uint16_t p = (uint16_t)(r->dir + 4 * v->srcn);
      v->offset = (uint16_t)(dv_read(r->m, p, r->s0 + (uint32_t)j) | dv_read(r->m, (uint16_t)(p + 1), r->s0 + (uint32_t)j) << 8);
      v->gain = 0;
      v->state = 0;
      v->counter = dsp_konCounter(v->pitch);
      DspFeSeg *g = &out->seg[out->nseg - 1];
      if (nc > 0xffff && g->wraps) g->wraps--;
      g->to = (uint8_t)j;
      g->u_end = c_before + 65536u * g->wraps;
      g->g1 = g_before;
      kon = true;
      st->endx &= (uint8_t)~r->bit;
    }
  }
  if (r->reset) { v->state = 4; v->gain = 0; }
  env_tick(v);
  if (kon) {
    if (j + 1 >= n) st->kon_next |= (uint8_t)r->bit;
    else if (out->nseg == kDspFeRoundSegs) out->over = true;
    else {
      DspFeSeg *g = &out->seg[out->nseg++];
      seg_init(g);
      g->from = g->to = (uint8_t)(j + 1);
      g->key_on = true;
      g->u0 = v->counter;
      g->g0 = gain_after(r, v, j + 1);
    }
  }
}

/* A write before sample j, as it concerns voice i (dsp_fe_write). */
static void write(Run *r, DvState *st, int i, uint8_t adr, uint8_t val) {
  DvVoice *v = r->v;
  const int *rv = dsp_rate_values();
  if (adr >> 4 == i) {
    switch (adr & 0xf) {
      case 2: v->pitch = (uint16_t)((v->pitch & 0x3f00) | val); break;
      case 3: v->pitch = (uint16_t)(((v->pitch & 0x00ff) | (val << 8)) & 0x3fff); break;
      case 4: v->srcn = val; break;
      case 5:
        v->rates[0] = (uint16_t)rv[(val & 0xf) * 2 + 1];
        v->rates[1] = (uint16_t)rv[((val & 0x70) >> 4) * 2 + 16];
        v->use_gain = (val & 0x80) == 0;
        break;
      case 6:
        v->rates[2] = (uint16_t)rv[val & 0x1f];
        v->sustain = (uint16_t)((((val & 0xe0) >> 5) + 1) * 0x100);
        break;
      case 7:
        v->direct_gain = (val & 0x80) == 0;
        if (val & 0x80) { v->gain_mode = (uint8_t)((val & 0x60) >> 5); v->rates[3] = (uint16_t)rv[val & 0x1f]; }
        else v->gain_value = (uint16_t)((val & 0x7f) * 16);
        break;
      default: break;
    }
  }
  switch (adr) {
    case 0x4c: v->key_on = (val >> i) & 1; break;
    case 0x5c: v->key_off = (val >> i) & 1; break;
    case 0x7c: st->endx &= (uint8_t)~r->bit; break;   /* (any write clears ENDX: each voice its own bit) */
    case 0x2d: if (i > 0 && ((val >> i) & 1)) v->pmod = true; break;
    case 0x5d: r->dir = (uint16_t)(val << 8); break;
    case 0x6c: r->reset = (val & 0x80) != 0; break;
    default: break;
  }
}

/* One voice through the round. */
static void voice_round(DvState *st, int i, const DvMem *m, uint32_t s0, const DvWrite *w, int nw, int n, DspFeVoiceRound *out) {
  Run r = {&st->v[i], m, s0, 1 << i, st->odd, st->dir, st->reset};
  DvVoice *v = r.v;
  out->nseg = 1; out->over = out->untracked = out->noise = out->echo = false; out->vol_l = out->vol_r = 0;
  seg_init(&out->seg[0]);
  out->seg[0].key_on = (st->kon_next >> i) & 1;
  st->kon_next &= (uint8_t)~r.bit;
  out->seg[0].u0 = v->counter;
  bool g0_taken = false;
  int j = 0, wi = 0;
  for (;;) {
    while (wi < nw && w[wi].s == j) { write(&r, st, i, w[wi].reg, w[wi].val); wi++; }
    if (j == n) break;
    /* the next event: a write, the sample a block is decoded on, a key on's even sample */
    int e = n;
    if (wi < nw && w[wi].s < e) e = w[wi].s;
    if (!v->pmod) {
      if (v->pitch) {
        const uint32_t d = (0xffffu - v->counter) / v->pitch;
        if ((uint32_t)j + d < (uint32_t)e) e = j + (int)d;
      }
      if (v->key_on && !v->key_off) {
        const int k = even(&r, j) ? j : j + 1;
        if (k < e) e = k;
      }
    }
    if (!g0_taken && j == 0 && e > 0) { out->seg[0].g0 = gain_after(&r, v, 0); g0_taken = true; }
    /* plainly to e */
    if (!v->pmod) v->counter = (uint16_t)(v->counter + (uint32_t)v->pitch * (uint32_t)(e - j));
    env_advance(&r, v, j, e);
    j = e;
    if (j == n || (wi < nw && w[wi].s == j)) continue;
    /* sample j has an event */
    if (!v->pmod) sample(&r, st, j, n, out);
    j++;
    if (!g0_taken && j == 1) { out->seg[0].g0 = v->pmod ? 0 : v->gain; g0_taken = true; }
  }
  DspFeSeg *g = &out->seg[out->nseg - 1];
  if (!((st->kon_next >> i) & 1)) {
    g->to = (uint8_t)n;
    g->u_end = v->counter + 65536u * g->wraps;
    g->g1 = v->pmod ? 0 : v->gain;
  }
  out->untracked = v->pmod;
  /* (the voice's view of DIR and FLG is the round's: the same for each voice) */
  if (i == 7) { st->dir = r.dir; st->reset = r.reset; }
}

void dv_round(DvState *st, const DvMem *m, uint32_t s0, const DvWrite *w, int nw, int n, DspFeVoiceRound out[8]) {
  for (int i = 0; i < 8; i++) voice_round(st, i, m, s0, w, nw, n, &out[i]);
  for (int k = 0; k < nw; k++) if (w[k].reg < 0x80) st->reg[w[k].reg] = w[k].val;
  for (int i = 0; i < 8; i++) {
    out[i].vol_l = (int8_t)st->reg[i << 4]; out[i].vol_r = (int8_t)st->reg[i << 4 | 1];
    out[i].noise = (st->reg[0x3d] >> i) & 1; out[i].echo = (st->reg[0x4d] >> i) & 1;
  }
  st->odd = (uint8_t)((st->odd + n) & 1);
}

void dv_init(DvState *st, const Dsp *d) {
  memset(st, 0, sizeof *st);
  memcpy(st->reg, d->ram, sizeof st->reg);
  st->dir = d->dirPage;
  st->endx = d->ram[0x7c];
  st->reset = d->reset;
  st->odd = d->evenCycle ? 0 : 1;
  for (int i = 0; i < 8; i++) {
    const DspChannel *c = &d->channel[i];
    DvVoice *v = &st->v[i];
    v->pitch = c->pitch; v->counter = c->pitchCounter; v->offset = c->decodeOffset;
    v->srcn = c->srcn; v->prev_flags = c->previousFlags;
    v->key_on = c->keyOn; v->key_off = c->keyOff;
    v->pmod = i > 0 && c->pitchModulation;
    v->gain = c->gain; v->rate_counter = c->rateCounter; v->sustain = c->sustainLevel; v->gain_value = c->gainValue;
    for (int k = 0; k < 4; k++) v->rates[k] = c->adsrRates[k];
    v->state = c->adsrState; v->gain_mode = c->gainMode; v->use_gain = c->useGain; v->direct_gain = c->directGain;
  }
}

/* ---- Watched pages (dv_watch) ------------------------------------------ */
static void watch_range(uint8_t pages[32], uint16_t from, uint32_t bytes) {
  if (!bytes) return;
  uint32_t p = from >> 8;
  const uint32_t last = ((uint32_t)from + bytes - 1u) >> 8;
  for (; p <= last && p < (from >> 8) + 257u; p++) pages[(p & 255) >> 3] |= (uint8_t)(1u << (p & 7));
}
/* The bytes of the blocks a voice at this pitch can decode in `samples`
 * samples, and one more on each side. */
static uint32_t reach(uint16_t pitch, uint32_t samples) {
  return 9u * (uint32_t)((((uint64_t)pitch * samples) >> 16) + 2u);
}
void dv_watch_keyon(const uint8_t *aram, uint16_t dir, uint8_t srcn, uint16_t pitch, uint32_t samples, uint8_t pages[32]) {
  const uint16_t p = (uint16_t)(dir + 4 * srcn);
  watch_range(pages, p, 4);
  const uint16_t start = (uint16_t)(aram[p] | aram[(uint16_t)(p + 1)] << 8);
  const uint16_t loop = (uint16_t)(aram[(uint16_t)(p + 2)] | aram[(uint16_t)(p + 3)] << 8);
  watch_range(pages, start, reach(pitch, samples));
  watch_range(pages, loop, reach(pitch, samples));
}
void dv_watch(const DvState *st, const uint8_t *aram, uint32_t samples, uint8_t pages[32]) {
  for (int i = 0; i < 8; i++) {
    const DvVoice *v = &st->v[i];
    if (v->pmod) continue;
    const uint16_t p = (uint16_t)(st->dir + 4 * v->srcn);
    watch_range(pages, p, 4);
    watch_range(pages, v->offset, reach(v->pitch, samples));
    const uint16_t loop = (uint16_t)(aram[(uint16_t)(p + 2)] | aram[(uint16_t)(p + 3)] << 8);
    watch_range(pages, loop, reach(v->pitch, samples));
    if (v->key_on) dv_watch_keyon(aram, st->dir, v->srcn, v->pitch, samples, pages);
  }
}
