/* S-DSP front end (dsp_frontend.h). Mirrors dsp_cycleChannel, dsp_decodeBrr
 * and dsp_write in dsp.c for everything that decides positions. */
#include "dsp_frontend.h"

#include <string.h>

#include "dsp.h"

const int *dsp_rate_values(void);   /* dsp.c */

#ifndef SNESRECOMP_FE_ECHO_LAZY
#define SNESRECOMP_FE_ECHO_LAZY 1   /* 0: the echo position is caught up at every block and key on */
#endif

static inline bool even_at(const DspFrontEnd *fe, uint32_t s) {
  return ((s - fe->even_base) & 1u) == 0;
}

/* The next sample >= from at which voice v has work. */
static uint32_t voice_next(const DspFrontEnd *fe, const DspFeVoice *v, uint32_t from) {
  if (v->pmod) return UINT32_MAX;
  uint32_t next = UINT32_MAX;
  if (v->pitch) {
    /* Counter at sample `from` (no overflow before then: from <= its next event). */
    const uint32_t c = v->counter + (uint32_t)v->pitch * (from - v->t);
    /* Decode on the sample k where c + pitch * (k + 1) first exceeds $FFFF. */
    next = from + (0xffffu - c) / v->pitch;
  }
  if (v->key_on && !v->key_off) {
    const uint32_t e = even_at(fe, from) ? from : from + 1;
    if (e < next) next = e;
  }
  if (v->parked && v->gend < next) next = v->gend;
  return next;
}

static void refresh_next(DspFrontEnd *fe) {
  uint32_t n = UINT32_MAX;
  for (int i = 0; i < 8; i++)
    if (fe->vnext[i] < n) n = fe->vnext[i];
  fe->next = n;
}

/* Bring voice v's counter to the start of sample s (s <= its next event). */
static inline void voice_catch_up(DspFeVoice *v, uint32_t s) {
  if (!v->pmod) v->counter = (uint16_t)(v->counter + (uint32_t)v->pitch * (s - v->t));
  v->t = s;
}

/* ---- Echo position (dsp_handleEcho's indexes) --------------------------- */

static void owned_set(DspFrontEnd *fe, uint32_t unit, uint32_t n) {
  /* units [unit, unit + n) mod 16384 */
  while (n) {
    unit &= 0x3fff;
    const uint32_t w = unit >> 5, b = unit & 31;
    const uint32_t take = (32 - b) < n ? (32 - b) : n;
    const uint32_t mask = take == 32 ? 0xffffffffu : ((1u << take) - 1u) << b;
    fe->echo_owned[w] |= mask;
    unit += take;
    n -= take;
  }
}

/* Mark `count` samples of echo writes from ring index `index`. */
static inline void echo_mark(DspFrontEnd *fe, uint32_t index, uint32_t count, uint32_t s_end) {
  if (!count) return;
  const uint32_t unit = ((uint32_t)fe->esa >> 2) + index;
  if (fe->echo_writes) owned_set(fe, unit, count);
  if (fe->on_echo) fe->on_echo(fe->ctx, unit & 0x3fff, count, s_end, fe->echo_writes);
}

/* Advance the echo position over samples [echo_t, s). */
static void echo_catch_up(DspFrontEnd *fe, uint32_t s) {
  if ((int32_t)(s - fe->echo_t) <= 0) return;
  uint32_t n = s - fe->echo_t;
  fe->echo_t = s;
  if (!n) return;
  /* Up to the next wrap. */
  uint32_t step = n < fe->echo_remain ? n : fe->echo_remain;
  echo_mark(fe, fe->echo_index, step, fe->echo_t - n + step);
  fe->echo_index = (uint16_t)(fe->echo_index + step);
  fe->echo_remain = (uint16_t)(fe->echo_remain - step);
  n -= step;
  if (fe->echo_remain) return;
  fe->echo_index = 0;
  fe->echo_remain = fe->delay;
  if (!n) return;
  /* Whole rings, then the rest (the delay holds: writes to EDL catch up first). */
  const uint32_t rest = n % fe->delay;
  echo_mark(fe, 0, n >= fe->delay ? fe->delay : rest, s);
  fe->echo_index = (uint16_t)rest;
  fe->echo_remain = (uint16_t)(fe->delay - rest);
}

void dsp_fe_echo_sync(DspFrontEnd *fe) { echo_catch_up(fe, fe->now); }

bool dsp_fe_echo_owned(const DspFrontEnd *fe, uint16_t adr, unsigned len) {
  const uint32_t first = adr >> 2, last = ((uint32_t)adr + len - 1) >> 2;
  for (uint32_t u = first; u <= last; u++)
    if ((fe->echo_owned[(u & 0x3fff) >> 5] >> (u & 31)) & 1) return true;
  return false;
}

void dsp_fe_echo_clear(DspFrontEnd *fe, uint16_t adr, unsigned len) {
  const uint32_t first = adr >> 2, last = ((uint32_t)adr + len - 1) >> 2;
  for (uint32_t u = first; u <= last; u++) fe->echo_owned[(u & 0x3fff) >> 5] &= ~(1u << (u & 31));
}

void dsp_fe_echo_position(DspFrontEnd *fe, uint16_t *index, uint16_t *remain) {
  echo_catch_up(fe, fe->now);
  *index = fe->echo_index;
  *remain = fe->echo_remain;
}

/* ---- Envelope (dsp_cycleChannel / dsp_handleGain) ---------------------- */

static void env_gain(DspFeVoice *v, bool live_gain) {
  if (v->state == 4) {   /* release */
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
  } else {   /* decay, sustain */
    v->gain -= ((v->gain - 1) >> 8) + 1;
  }
  if (v->state == 0 && v->gain >= 0x7e0) {
    v->state = 1;
    if (v->gain > 0x7ff) v->gain = 0x7ff;
  } else if (v->state == 1 && v->gain < v->sustain) {
    v->state = 2;
  }
}

/* The envelope's own step for one sample (after key on/off and reset). */
static inline void env_tick(DspFeVoice *v) {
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

/* Step samples [te, s) of a voice with no decode or key on among them: key
 * off (even samples) and reset act on each, then the envelope steps. */
static void env_catch_up_each(DspFrontEnd *fe, DspFeVoice *v, uint32_t s) {
  for (uint32_t k = v->te; k < s; k++) {
    if (v->key_off && even_at(fe, k)) v->state = 4;
    if (fe->reset) { v->state = 4; v->gain = 0; }
    env_tick(v);
  }
  v->te = s;
}
/* The same, without a step per sample: what a run of samples does to the
 * envelope is known in closed form except where env_gain acts, so it jumps
 * from one env_gain to the next (SNESRECOMP_FE_ENV_JUMP=0: each sample;
 * SNESRECOMP_FE_ENV_CHECK=1: both, compared). */
#ifndef SNESRECOMP_FE_ENV_JUMP
#define SNESRECOMP_FE_ENV_JUMP 1
#endif
#ifndef SNESRECOMP_FE_ENV_CHECK
#define SNESRECOMP_FE_ENV_CHECK 0
#endif
uint32_t g_dsp_fe_env_mismatches;
static void env_catch_up_jump(DspFrontEnd *fe, DspFeVoice *v, uint32_t s) {
  uint32_t k = v->te;
  while (k < s) {
    const uint32_t n = s - k;
    if (fe->reset) {            /* each sample: release at gain 0 */
      v->state = 4; v->gain = 0;
      break;
    }
    if (v->key_off && v->state != 4) {   /* until the first even sample */
      if (even_at(fe, k)) v->state = 4;
      env_tick(v);
      k++;
      continue;
    }
    if (v->state == 4) {        /* release: 8 a sample down to 0 */
      if (!v->gain) break;
      const uint32_t t = ((uint32_t)v->gain + 7u) / 8u < n ? ((uint32_t)v->gain + 7u) / 8u : n;
      v->gain = (uint32_t)v->gain >= 8u * t ? (uint16_t)(v->gain - 8u * t) : 0;
      k += t;
      continue;
    }
    const bool live_gain = v->use_gain;
    if (live_gain && v->direct_gain) { v->gain = v->gain_value; break; }
    const uint16_t rate = live_gain ? v->rates[3] : v->rates[v->state > 2 ? 2 : v->state];
    if (!rate) break;
    /* the rate counter reaches the rate on the sample `until` from here */
    const uint32_t until = (uint32_t)v->rate_counter + 1u >= rate ? 1u : (uint32_t)rate - v->rate_counter;
    if (until > n) { v->rate_counter = (uint16_t)(v->rate_counter + n); break; }
    v->rate_counter = 0;
    env_gain(v, live_gain);
    k += until;
  }
  v->te = s;
}
static void env_catch_up(DspFrontEnd *fe, DspFeVoice *v, uint32_t s) {
  if (v->pmod) { v->te = s; return; }
#if SNESRECOMP_FE_ENV_CHECK
  DspFeVoice ref = *v;
  env_catch_up_each(fe, &ref, s);
  env_catch_up_jump(fe, v, s);
  if (ref.gain != v->gain || ref.state != v->state || ref.rate_counter != v->rate_counter || ref.te != v->te) {
    g_dsp_fe_env_mismatches++;
    *v = ref;
  }
#elif SNESRECOMP_FE_ENV_JUMP
  env_catch_up_jump(fe, v, s);
#else
  env_catch_up_each(fe, v, s);
#endif
}

void dsp_fe_env_sync(DspFrontEnd *fe, int i) { env_catch_up(fe, &fe->v[i], fe->now); }

uint8_t dsp_fe_envx(DspFrontEnd *fe, int i) {
  env_catch_up(fe, &fe->v[i], fe->now);
  return (uint8_t)(fe->v[i].gain >> 4);
}

#ifdef N64_FE_PROF   /* Count ticks (half the CPU clock) in the parts of a block decode and of a run (the host logs them) */
uint32_t g_fe_park[4];   /* (voice_sample's counts below, and [3] writes to ENDX) */
uint32_t g_fe_prof[8];   /* 0 echo catch-up, 1 the block's 9 bytes, 2 on_read, 3 on_block, 4 envelope catch-up, 5 the rest of a voice's sample, 6 next-event, 7 decodes */
static inline uint32_t fp_count(void) { uint32_t c; __asm__ volatile("mfc0 %0, $9" : "=r"(c)); return c; }
#define FP_T() fp_count()
#define FP_ADD(i, t0) (g_fe_prof[i] += fp_count() - (t0))
#else
#define FP_T() 0u
#define FP_ADD(i, t0) ((void)(t0))
#endif
#ifndef SNESRECOMP_FE_BLOCK_COPY
#define SNESRECOMP_FE_BLOCK_COPY 0
#endif
static void decode(DspFrontEnd *fe, int i, uint32_t s) {
  DspFeVoice *v = &fe->v[i];
  /* Echo writes of the samples before s are in (this sample's comes after
   * its decodes), so on_read may ask dsp_fe_echo_owned. (With echo writes
   * off there are none to wait for: the position is caught up when it is
   * asked for -- dsp_fe_echo_sync, an FLG, ESA or EDL write -- and not at
   * every block.) */
  uint32_t ft = FP_T();
  if (fe->echo_writes || !SNESRECOMP_FE_ECHO_LAZY) echo_catch_up(fe, s);
  FP_ADD(0, ft);
  const uint8_t *ram = fe->aram;
  if (v->prev_flags == 1 || v->prev_flags == 3) {   /* loop (and end) */
    const uint16_t p = (uint16_t)(fe->dir + 4 * v->srcn);
    v->offset = (uint16_t)(ram[(uint16_t)(p + 2)] | ram[(uint16_t)(p + 3)] << 8);
    if (fe->on_read) fe->on_read(fe->ctx, i, s, (uint16_t)(p + 2), 2);
    if (v->prev_flags == 1) { v->state = 4; v->gain = 0; }   /* end: release, gain 0 */
    fe->endx |= (uint8_t)(1u << i);
  }
  /* The block's nine bytes: read where they are (the record is the one
   * copy), through a copy only when they wrap at the end of ARAM.
   * SNESRECOMP_FE_BLOCK_COPY=1: always through the copy (the reference). */
  uint8_t wrap[9];
  const uint8_t *b = ram + v->offset;
  ft = FP_T();
  if (SNESRECOMP_FE_BLOCK_COPY || v->offset > 0xfff7) {
    for (int k = 0; k < 9; k++) wrap[k] = ram[(uint16_t)(v->offset + k)];
    b = wrap;
  }
  FP_ADD(1, ft); ft = FP_T();
  const uint8_t flags = b[0] & 3;   /* (before the callbacks: they may not change ARAM, but the compiler cannot know) */
  if (fe->on_read) fe->on_read(fe->ctx, i, s, (uint16_t)(v->offset - 0), 9);
  FP_ADD(2, ft); ft = FP_T();
  if (fe->round_n) {   /* (the round's description: the block's address) */
    DspFeVoiceRound *const r = &fe->round[i];
    DspFeSeg *const g = &r->seg[r->nseg - 1];
    if (g->nblocks < kDspFeRoundBlocks) {
      for (int k = 0; k < 9; k++) g->data[g->nblocks][k] = b[k];
      g->blocks[g->nblocks++] = v->offset; g->wraps++;
    } else r->over = true;
  }
  if (fe->rec) {   /* (the record written here: no call for each block) */
    if (!v->pmod) {   /* (not a voice on_read has just left to the S-DSP) */
      if (fe->rec == fe->rec_end) fe->rec_full = true;
      else {
        DspFeBlockRec *const r = fe->rec++;
        r->start = v->offset;
        for (int k = 0; k < 9; k++) r->b[k] = b[k];
        for (int k = 0; k < (int)sizeof r->pad; k++) r->pad[k] = 0;
      }
    }
  } else if (fe->on_block) fe->on_block(fe->ctx, i, s, v->offset, b);
  FP_ADD(3, ft);
#ifdef N64_FE_PROF
  g_fe_prof[7]++;
#endif
  v->prev_flags = flags;
  v->offset = (uint16_t)(v->offset + 9);
}

/* ---- Parked voices (dsp_frontend.h) -------------------------------------- */
#ifndef SNESRECOMP_FE_PARK
#define SNESRECOMP_FE_PARK 1   /* 0: every voice is stepped through its blocks (the reference) */
#endif
uint32_t g_dsp_fe_parks, g_dsp_fe_ghost_ends, g_dsp_fe_ghost_blocks;
/* The parked voice's own counter up to the start of sample s: the decodes
 * it would have made are owed to the walk. */
static void ghost_now(DspFeVoice *v, uint32_t s) {
  if (s == v->gt) return;
  const uint64_t total = v->gcounter + (uint64_t)v->gpitch * (uint32_t)(s - v->gt);
  const uint64_t owed = v->gowed + (total >> 16);
  v->gowed = owed > 0xffffffffu ? 0xffffffffu : (uint32_t)owed;
  v->gcounter = (uint16_t)total;
  v->gt = s;
}
/* Make the decodes owed: the next block's address and the last one's flags
 * as decode() leaves them, from the headers alone. True if one of them
 * passed the end of a sample (which sets ENDX). A walk that comes back to
 * the same loop is cut to what is left of its last round. */
static bool ghost_walk(DspFrontEnd *fe, DspFeVoice *v) {
  const uint8_t *ram = fe->aram;
  uint32_t n = v->gowed, mark_n = 0;
  uint16_t mark_at = 0;
  bool ended = false, mark = false;
  v->gowed = 0;
  if (n > 0x20000u) n = 0x20000u;   /* (a walk that meets no loop: bounded, not exact) */
  g_dsp_fe_ghost_blocks += n;
  while (n) {
    if (v->gflags & 1) {
      const uint16_t p = (uint16_t)(fe->dir + 4 * v->srcn);
      const uint16_t to = (uint16_t)(ram[(uint16_t)(p + 2)] | ram[(uint16_t)(p + 3)] << 8);
      ended = true;
      if (mark && to == mark_at) {
        n %= mark_n - n;
        mark = false;
        if (!n) break;
      } else if (!mark) {
        mark = true; mark_at = to; mark_n = n;
      }
      v->goffset = to;
    }
    v->gflags = ram[v->goffset] & 3;
    v->goffset = (uint16_t)(v->goffset + 9);
    n--;
  }
  return ended;
}
/* Plan the decode that sets the parked voice's ENDX bit, if the bit is
 * clear: read ahead to the first block with the end flag (the decode after
 * it sets the bit), and take the sample at which the voice's counter has
 * wrapped that many times. Nothing is owed (ghost_walk first). */
static void ghost_plan(DspFrontEnd *fe, int i) {
  DspFeVoice *v = &fe->v[i];
  v->gend = UINT32_MAX;
  if (((fe->endx >> i) & 1) || !v->gpitch) return;
  enum { kAhead = 4096 };
  uint32_t k = 1;
  if (!(v->gflags & 1)) {
    uint16_t o = v->goffset;
    for (k = 2; k <= kAhead; k++) {   /* (the block read by decode k - 1) */
      if (fe->aram[o] & 1) break;
      o = (uint16_t)(o + 9);
    }
    if (k > kAhead) k = kAhead;      /* (none in reach: looked at again then) */
  }
  /* decode k is made on the sample whose step takes the counter past k * 65536 */
  const uint64_t need = (uint64_t)k * 65536u - v->gcounter;
  const uint64_t d = (need + v->gpitch - 1) / v->gpitch;
  if (d < 0x7fffffffu) v->gend = v->gt - 1 + (uint32_t)d;
}
/* The planned decode, on sample s. */
static void ghost_event(DspFrontEnd *fe, int i, uint32_t s) {
  DspFeVoice *v = &fe->v[i];
  ghost_now(v, s + 1);
  if (ghost_walk(fe, v)) { fe->endx |= (uint8_t)(1u << i); g_dsp_fe_ghost_ends++; }
  ghost_plan(fe, i);
}
static void voice_park(DspFrontEnd *fe, int i, uint32_t from) {
  DspFeVoice *v = &fe->v[i];
  v->parked = true;
  fe->parked |= (uint8_t)(1u << i);
  v->gpitch = v->pitch; v->gcounter = v->counter; v->gt = from;
  v->goffset = v->offset; v->gflags = v->prev_flags; v->gowed = 0;
  v->pitch = 0;
  g_dsp_fe_parks++;
  ghost_plan(fe, i);
}
static void voice_unpark(DspFrontEnd *fe, int i, uint32_t from) {
  DspFeVoice *v = &fe->v[i];
  voice_catch_up(v, from);   /* (at pitch 0: the counter stood still) */
  v->parked = false;
  fe->parked &= (uint8_t)~(1u << i);
  v->pitch = v->gpitch;
  v->gend = UINT32_MAX;
  if (fe->on_park) fe->on_park(fe->ctx, i, from, false, v->pitch);
}
void dsp_fe_repark(DspFrontEnd *fe, int i, uint16_t pitch) {
  DspFeVoice *v = &fe->v[i];
  if (v->parked || v->pmod) return;
  voice_catch_up(v, fe->now);
  v->pitch = pitch;
  voice_park(fe, i, fe->now);
  fe->vnext[i] = voice_next(fe, v, fe->now);
  refresh_next(fe);
}
/* Before something the walk reads changes at fe->now (the voice's source,
 * the directory): the decodes owed are made with what was there. */
static void ghost_sync(DspFrontEnd *fe, int i) {
  DspFeVoice *v = &fe->v[i];
  ghost_now(v, fe->now);
  if (ghost_walk(fe, v)) fe->endx |= (uint8_t)(1u << i);
}
/* A parked voice's pitch registers written at fe->now. */
static void ghost_pitch(DspFrontEnd *fe, int i, uint16_t pitch) {
  DspFeVoice *v = &fe->v[i];
  ghost_now(v, fe->now);
  v->gpitch = pitch;
  if (!((fe->endx >> i) & 1)) {
    if (ghost_walk(fe, v)) fe->endx |= (uint8_t)(1u << i);
    ghost_plan(fe, i);
  }
}

/* ---- Rounds (dsp_frontend.h) --------------------------------------------- */
/* The envelope after sample s's step, without moving the voice (s is the
 * voice's next sample or later, and nothing is written before it). */
static uint16_t round_gain_after(DspFrontEnd *fe, const DspFeVoice *v, uint32_t s) {
  if (v->parked || v->pmod) return 0;
  DspFeVoice c = *v;
  env_catch_up(fe, &c, s + 1);
  return c.gain;
}
/* (Not a memset: a stretch carries its blocks' bytes, which need no clearing.) */
static inline void seg_init(DspFeSeg *g) {
  g->from = g->to = 0; g->key_on = false; g->nblocks = g->wraps = 0;
  g->u0 = g->u_end = 0; g->g0 = g->g1 = 0;
}
static void round_start(DspFrontEnd *fe, uint32_t s0) {
  fe->round_s0 = s0;
  for (int i = 0; i < 8; i++) {
    DspFeVoice *const v = &fe->v[i];
    DspFeVoiceRound *const r = &fe->round[i];
    r->nseg = 1; r->over = r->untracked = r->noise = r->echo = false; r->vol_l = r->vol_r = 0;
    seg_init(&r->seg[0]);
    r->seg[0].key_on = (fe->round_kon >> i) & 1;
    voice_catch_up(v, s0);
    r->seg[0].u0 = v->counter;
  }
  echo_catch_up(fe, s0);
  fe->round_echo_index = fe->echo_index; fe->round_echo_remain = fe->echo_remain;
  fe->round_kon = 0;
  fe->round_g0_due = true;
  fe->stop = s0 + 1;
}
/* fe->now is the round's end: every sample before it is processed, no
 * write at it is made yet. */
static void round_end(DspFrontEnd *fe, uint32_t len) {
  const uint32_t s = fe->round_s0 + len;
  fe->round_len = len;
  for (int i = 0; i < 8; i++) {
    DspFeVoice *const v = &fe->v[i];
    DspFeVoiceRound *const r = &fe->round[i];
    DspFeSeg *const g = &r->seg[r->nseg - 1];
    voice_catch_up(v, s);
    if (!(fe->round_kon >> i & 1)) {   /* (a key on taken on the round's last sample closed the stretch) */
      g->to = (uint8_t)len;
      g->u_end = v->counter + 65536u * g->wraps;
      if (v->parked || v->pmod) g->g1 = 0;
      else { env_catch_up(fe, v, s); g->g1 = v->gain; }
    }
    r->untracked = v->pmod;
    r->vol_l = (int8_t)fe->reg[i << 4]; r->vol_r = (int8_t)fe->reg[i << 4 | 1];
    r->noise = (fe->reg[0x3d] >> i) & 1; r->echo = (fe->reg[0x4d] >> i) & 1;
  }
  if (fe->on_round) fe->on_round(fe->ctx, fe->round_s0, fe->round);
  round_start(fe, s);
}
void dsp_fe_export(DspFrontEnd *fe, Dsp *d) {
  const uint32_t now = fe->now;
  echo_catch_up(fe, now);
  d->evenCycle = even_at(fe, now);
  d->echoBufferIndex = fe->echo_index;
  d->echoRemain = fe->echo_remain;
  for (int i = 0; i < 8; i++) {
    DspFeVoice *const v = &fe->v[i];
    DspChannel *const c = &d->channel[i];
    if (v->pmod) continue;
    if (v->parked) {   /* (where the S-DSP has it: the blocks it would have decoded since) */
      ghost_sync(fe, i);
      c->pitchCounter = v->gcounter; c->decodeOffset = v->goffset; c->previousFlags = v->gflags;
    } else {
      voice_catch_up(v, now);
      c->pitchCounter = v->counter; c->decodeOffset = v->offset; c->previousFlags = v->prev_flags;
    }
    env_catch_up(fe, v, now);
    c->keyOn = v->key_on; c->keyOff = v->key_off;
    c->gain = v->gain; c->rateCounter = v->rate_counter; c->adsrState = v->state;
    d->ram[i << 4 | 8] = (uint8_t)(v->gain >> 4);
  }
  d->ram[0x7c] = (uint8_t)((d->ram[0x7c] & fe->untracked) | (fe->endx & ~fe->untracked));
}

void dsp_fe_rounds_from(DspFrontEnd *fe, uint32_t n, DspFeRoundFn *fn) {
  fe->on_round = fn;
  fe->round_n = n;
  fe->round_kon = 0;
  if (!n) { fe->stop = UINT32_MAX; return; }
  round_start(fe, fe->now);
}
void dsp_fe_round_flush(DspFrontEnd *fe) {
  if (!fe->round_n) return;
  const uint32_t len = fe->now - fe->round_s0;
  if (!len) return;
  /* (now > round_s0: the first sample's envelopes are taken, dsp_fe_run) */
  round_end(fe, len);
}
void dsp_fe_rounds(DspFrontEnd *fe, uint32_t n, DspFeRoundFn *fn) {
  fe->on_round = fn;
  fe->round_n = n;
  fe->round_kon = 0;
  if (!n) { fe->stop = UINT32_MAX; return; }
  round_start(fe, fe->now - fe->now % n);
  /* (a round entered in its middle: its first stretch starts here) */
  for (int i = 0; i < 8; i++) fe->round[i].seg[0].from = fe->round[i].seg[0].to = (uint8_t)(fe->now - fe->round_s0);
}

#ifndef SNESRECOMP_FE_ENV_LAZY
#define SNESRECOMP_FE_ENV_LAZY 1
#endif
/* Sample s for voice v (its counter is at the start of s). */
static void voice_sample(DspFrontEnd *fe, int i, uint32_t s) {
  DspFeVoice *v = &fe->v[i];
  uint32_t ft = FP_T();
  /* The envelope is stepped here only where this sample needs it or
   * changes it: a voice on its way out (key off held, in release, reset),
   * whose reaching 0 parks it; a key on taken on this sample; a decode
   * that ends the sample without a loop. For any other voice this sample
   * is one more of those env_catch_up steps when the envelope is next
   * asked for (SNESRECOMP_FE_ENV_LAZY=0: at every event, the reference). */
  const bool env_now = !SNESRECOMP_FE_ENV_LAZY || v->key_off || v->state == 4 || fe->reset ||
                       (v->key_on && even_at(fe, s)) || (v->prev_flags == 1 && (uint32_t)v->counter + v->pitch > 0xffff);
  if (env_now) env_catch_up(fe, v, s);
  FP_ADD(4, ft);
  if (v->parked && v->gend == s) ghost_event(fe, i, s);
  /* A key on taken on this sample ends the park first: the voice has its
   * own pitch again for this sample, since the key on sets the counter
   * from it. (At that pitch the counter may wrap here, where it stood: a
   * block from where the voice was parked, on both sides, and nothing of
   * it outlasts the key on.) */
  if (v->parked && v->key_on && !v->key_off && even_at(fe, s)) voice_unpark(fe, i, s);
#ifdef N64_FE_PROF
  /* (block decodes: all; by a voice released at envelope 0; of those, with its ENDX bit set already) */
  if ((uint32_t)v->counter + v->pitch > 0xffff) {
    g_fe_park[0]++;
    if (v->state == 4 && !v->gain) { g_fe_park[1]++; if (fe->endx >> i & 1) g_fe_park[2]++; }
  }
#endif
  const uint32_t nc = (uint32_t)v->counter + v->pitch;
  const uint16_t c_before = v->counter, g_before = v->gain;   /* (for a round's stretch that a key on ends here) */
  bool round_kon = false;
  if (nc > 0xffff) decode(fe, i, s);
  v->counter = (uint16_t)nc;
  if (even_at(fe, s)) {
    if (v->key_off) {
      v->state = 4;
    } else if (v->key_on) {
      if (fe->echo_writes || !SNESRECOMP_FE_ECHO_LAZY) echo_catch_up(fe, s);
      v->key_on = false;
      v->prev_flags = 0;
      const uint16_t p = (uint16_t)(fe->dir + 4 * v->srcn);
      v->offset = (uint16_t)(fe->aram[p] | fe->aram[(uint16_t)(p + 1)] << 8);
      if (fe->on_read) fe->on_read(fe->ctx, i, s, p, 2);
      if (fe->on_keyon) fe->on_keyon(fe->ctx, i, s, v->offset);
      v->gain = 0;
      v->state = 0;
      v->counter = dsp_konCounter(v->pitch);   /* (the voice restarts, and its ENDX bit is cleared: dsp.h) */
      if (fe->round_n) {
        /* The stretch ends before this sample (a block decoded on it is
         * the last of its blocks, and no wrap of its positions). */
        DspFeVoiceRound *const r = &fe->round[i];
        DspFeSeg *const g = &r->seg[r->nseg - 1];
        if (nc > 0xffff && g->wraps) g->wraps--;
        g->to = (uint8_t)(s - fe->round_s0);
        g->u_end = c_before + 65536u * g->wraps;
        g->g1 = g_before;
        round_kon = true;
      }
      fe->endx &= (uint8_t)~(1u << i);
    }
  }
  if (env_now) {
    if (fe->reset) { v->state = 4; v->gain = 0; }
    env_tick(v);
    v->te = s + 1;
  }
  v->t = s + 1;
  if (round_kon) {   /* the stretch after the key on, from the next sample */
    DspFeVoiceRound *const r = &fe->round[i];
    if (s + 1 - fe->round_s0 >= fe->round_n) fe->round_kon |= (uint8_t)(1u << i);   /* (in the next round) */
    else if (r->nseg == kDspFeRoundSegs) r->over = true;
    else {
      DspFeSeg *const g = &r->seg[r->nseg++];
      seg_init(g);
      g->from = g->to = (uint8_t)(s + 1 - fe->round_s0);
      g->key_on = true;
      g->u0 = v->counter;
      g->g0 = round_gain_after(fe, v, s + 1);
    }
  }
  if (SNESRECOMP_FE_PARK && fe->on_park && !v->parked && !v->pmod && v->pitch && v->state == 4 && !v->gain &&
             !(v->key_on && !v->key_off) && !fe->reset) {
    voice_park(fe, i, s + 1);
    fe->on_park(fe->ctx, i, s + 1, true, 0);
  }
}

static void fe_run(DspFrontEnd *fe, uint32_t target);
void dsp_fe_run(DspFrontEnd *fe, uint32_t target) {
  /* Rounds: stop after the first sample of a round to take the envelopes
   * as that sample left them (what ended a sample on it, or a write made
   * at it, is in), and at each round's end to describe it. */
  while (fe->stop <= target) {
    fe_run(fe, fe->stop);
    if (fe->round_g0_due) {
      for (int i = 0; i < 8; i++) {
        DspFeVoice *const v = &fe->v[i];
        if (fe->round[i].seg[0].from != 0) continue;
        if (v->parked || v->pmod) { fe->round[i].seg[0].g0 = 0; continue; }
        env_catch_up(fe, v, fe->round_s0 + 1);
        fe->round[i].seg[0].g0 = v->gain;
      }
      fe->round_g0_due = false;
      fe->stop = fe->round_s0 + fe->round_n;
      continue;
    }
    round_end(fe, fe->round_n);
  }
  fe_run(fe, target);
}
static void fe_run(DspFrontEnd *fe, uint32_t target) {
  fe->runs++;
#ifdef N64_FE_PROF
  const uint32_t ft_all = FP_T();
#endif
  while (fe->next < target) {
    const uint32_t s = fe->next;
    fe->events++;
    for (int i = 0; i < 8; i++) {
      if (fe->vnext[i] != s) continue;   /* (only a voice with work has its record read) */
      DspFeVoice *v = &fe->v[i];
      voice_catch_up(v, s);
      voice_sample(fe, i, s);
      { const uint32_t ft = FP_T();
        fe->vnext[i] = voice_next(fe, v, s + 1);
        FP_ADD(6, ft); }
    }
    refresh_next(fe);
  }
  fe->now = target;
#ifdef N64_FE_PROF
  g_fe_prof[5] += fp_count() - ft_all;   /* (all of the run: the parts are inside it) */
#endif
}


void dsp_fe_init(DspFrontEnd *fe, const Dsp *d, const uint8_t *aram, uint32_t now,
                 DspFeBlockFn *on_block, void *ctx) {
  memset(fe, 0, sizeof *fe);
  fe->aram = aram;
  fe->now = now;
  fe->even_base = d->evenCycle ? now : now + 1;
  fe->dir = d->dirPage;
  fe->endx = d->ram[0x7c];
  fe->reset = d->reset;
  fe->echo_t = now;
  fe->esa = d->echoBufferAdr;
  fe->delay = d->echoDelay;
  fe->echo_index = d->echoBufferIndex;
  fe->echo_remain = d->echoRemain;
  fe->echo_writes = d->echoWrites;
  fe->on_block = on_block;
  fe->ctx = ctx;
  fe->stop = UINT32_MAX;
  memcpy(fe->reg, d->ram, sizeof fe->reg);
  /* (FLG as the Dsp's fields have it: after a reset they are not what the register byte says) */
  fe->reg[0x6c] = (uint8_t)((d->reset ? 0x80 : 0) | (d->mute ? 0x40 : 0) | (d->echoWrites ? 0 : 0x20) | (d->ram[0x6c] & 0x1f));
  for (int i = 0; i < 8; i++) {
    const DspChannel *c = &d->channel[i];
    DspFeVoice *v = &fe->v[i];
    v->t = now;
    v->pitch = c->pitch;
    v->counter = c->pitchCounter;
    v->offset = c->decodeOffset;
    v->srcn = c->srcn;
    v->prev_flags = c->previousFlags;
    v->key_on = c->keyOn;
    v->key_off = c->keyOff;
    v->pmod = i > 0 && c->pitchModulation;
    v->te = now;
    v->gain = c->gain;
    v->rate_counter = c->rateCounter;
    v->sustain = c->sustainLevel;
    v->gain_value = c->gainValue;
    for (int k = 0; k < 4; k++) v->rates[k] = c->adsrRates[k];
    v->state = c->adsrState;
    v->gain_mode = c->gainMode;
    v->use_gain = c->useGain;
    v->direct_gain = c->directGain;
    if (v->pmod) fe->untracked |= (uint8_t)(1u << i);
    fe->vnext[i] = voice_next(fe, v, now);
  }
  refresh_next(fe);
}

uint16_t dsp_fe_counter(const DspFrontEnd *fe, int i) {
  const DspFeVoice *v = &fe->v[i];
  return (uint16_t)(v->counter + (uint32_t)v->pitch * (fe->now - v->t));
}

/* Voice i's timing changes at fe->now: bring it current, apply, re-plan. */
#define VOICE_CHANGE(i, stmt)                                                \
  do {                                                                       \
    DspFeVoice *v_ = &fe->v[i];                                              \
    voice_catch_up(v_, fe->now);                                             \
    env_catch_up(fe, v_, fe->now);                                           \
    stmt;                                                                    \
    fe->vnext[(i)] = voice_next(fe, v_, fe->now);                            \
  } while (0)

void dsp_fe_sleep(DspFrontEnd *fe) {
  fe->asleep = true;
  for (int i = 0; i < 8; i++) fe->vnext[i] = UINT32_MAX;
  fe->next = UINT32_MAX;
}
void dsp_fe_write(DspFrontEnd *fe, uint8_t adr, uint8_t val) {
  const int ch = adr >> 4;
  if (adr < 0x80) fe->reg[adr] = val;
  if (fe->asleep) {   /* (the echo's registers only) */
    switch (adr) {
      case 0x5d: fe->dir = (uint16_t)(val << 8); break;
      case 0x6c: echo_catch_up(fe, fe->now); fe->reset = (val & 0x80) != 0; fe->echo_writes = (val & 0x20) == 0; break;
      case 0x6d: echo_catch_up(fe, fe->now); fe->esa = (uint16_t)(val << 8); break;
      case 0x7d:
        echo_catch_up(fe, fe->now);
        fe->delay = (uint16_t)((val & 0xf) * 512);
        if (!fe->delay) fe->delay = 1;
        break;
      default: break;
    }
    return;
  }
  switch (adr & 0x0f) {
    case 0x02:
      if (adr < 0x80 && fe->v[ch].parked) VOICE_CHANGE(ch, ghost_pitch(fe, ch, (uint16_t)((v_->gpitch & 0x3f00) | val)));
      else if (adr < 0x80) VOICE_CHANGE(ch, v_->pitch = (uint16_t)((v_->pitch & 0x3f00) | val));
      break;
    case 0x03:
      if (adr < 0x80 && fe->v[ch].parked)
        VOICE_CHANGE(ch, ghost_pitch(fe, ch, (uint16_t)(((v_->gpitch & 0x00ff) | (val << 8)) & 0x3fff)));
      else if (adr < 0x80)
        VOICE_CHANGE(ch, v_->pitch = (uint16_t)(((v_->pitch & 0x00ff) | (val << 8)) & 0x3fff));
      break;
    case 0x04:
      if (adr < 0x80) {
        if (fe->v[ch].parked) ghost_sync(fe, ch);
        fe->v[ch].srcn = val;   /* read at the next loop or key on */
      }
      break;
    case 0x05:
      if (adr < 0x80) {
        const int *rv = dsp_rate_values();
        VOICE_CHANGE(ch, (v_->rates[0] = (uint16_t)rv[(val & 0xf) * 2 + 1],
                          v_->rates[1] = (uint16_t)rv[((val & 0x70) >> 4) * 2 + 16],
                          v_->use_gain = (val & 0x80) == 0));
      }
      break;
    case 0x06:
      if (adr < 0x80) {
        const int *rv = dsp_rate_values();
        VOICE_CHANGE(ch, (v_->rates[2] = (uint16_t)rv[val & 0x1f],
                          v_->sustain = (uint16_t)((((val & 0xe0) >> 5) + 1) * 0x100)));
      }
      break;
    case 0x07:
      if (adr < 0x80) {
        const int *rv = dsp_rate_values();
        VOICE_CHANGE(ch, {
          v_->direct_gain = (val & 0x80) == 0;
          if (val & 0x80) {
            v_->gain_mode = (uint8_t)((val & 0x60) >> 5);
            v_->rates[3] = (uint16_t)rv[val & 0x1f];
          } else {
            v_->gain_value = (uint16_t)((val & 0x7f) * 16);
          }
        });
      }
      break;
    default:
      break;
  }
  switch (adr) {
    case 0x4c:   /* (only the voices whose latch changes are brought current and planned again) */
      for (int i = 0; i < 8; i++)
        if (fe->v[i].key_on != (((val >> i) & 1) != 0)) VOICE_CHANGE(i, v_->key_on = (val >> i) & 1);
      break;
    case 0x5c:
      for (int i = 0; i < 8; i++)
        if (fe->v[i].key_off != (((val >> i) & 1) != 0)) VOICE_CHANGE(i, v_->key_off = (val >> i) & 1);
      break;
    case 0x7c:
      fe->endx = 0;   /* any write clears ENDX */
      /* (a parked voice sets its bit again where it next passes a sample's end) */
      for (int i = 0; i < 8; i++)
        if (fe->v[i].parked) VOICE_CHANGE(i, (ghost_now(v_, fe->now), (void)ghost_walk(fe, v_), ghost_plan(fe, i)));
#ifdef N64_FE_PROF
      g_fe_park[3]++;
#endif
      break;
    case 0x2d:
      for (int i = 1; i < 8; i++)
        if (((val >> i) & 1) && !fe->v[i].pmod) {
          if (fe->v[i].parked) voice_unpark(fe, i, fe->now);   /* (the back end reads its samples itself from here) */
          VOICE_CHANGE(i, v_->pmod = true);
          fe->untracked |= (uint8_t)(1u << i);
        }
      /* Clearing PMON does not resume tracking: the counter is unknown. */
      break;
    case 0x5d:
      for (int i = 0; i < 8; i++) if (fe->v[i].parked) ghost_sync(fe, i);
      fe->dir = (uint16_t)(val << 8);
      break;
    case 0x6c:
      if (fe->reset != ((val & 0x80) != 0))
        for (int i = 0; i < 8; i++) VOICE_CHANGE(i, (void)0);   /* envelopes to now first */
      fe->reset = (val & 0x80) != 0;
      echo_catch_up(fe, fe->now);
      fe->echo_writes = (val & 0x20) == 0;
      break;
    case 0x6d:
      echo_catch_up(fe, fe->now);
      fe->esa = (uint16_t)(val << 8);
      break;
    case 0x7d:
      echo_catch_up(fe, fe->now);
      fe->delay = (uint16_t)((val & 0xf) * 512);
      if (!fe->delay) fe->delay = 1;
      break;
    default:
      break;
  }
  refresh_next(fe);
}
