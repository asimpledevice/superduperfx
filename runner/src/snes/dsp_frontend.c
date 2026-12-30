/* S-DSP front end (dsp_frontend.h). Mirrors dsp_cycleChannel, dsp_decodeBrr
 * and dsp_write in dsp.c for everything that decides positions. */
#include "dsp_frontend.h"

#include <string.h>

#include "dsp.h"

const int *dsp_rate_values(void);   /* dsp.c */
void dsp_brrHistory(const uint8_t *ram, uint16_t at, int16_t *old, int16_t *older);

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
/* SNESRECOMP_FE_SKIP=1 (needs FE_VAR_PAGES): a silent voice that "plays" the
 * driver's variables is not read at all, "Skipped voices" in the header. */
#ifndef SNESRECOMP_FE_SKIP
#define SNESRECOMP_FE_SKIP 0
#endif
#ifndef SNESRECOMP_PLANT
#define SNESRECOMP_PLANT 0
#endif
DspFeRoom g_dsp_fe_room[8];
static void walk_paid(DspFrontEnd *fe, int i);
static void walk_loop(DspFrontEnd *fe, int i);
/* (dsp_frontend.h, DspFeRoom) The voice i has looped, or has left its room. */
static __attribute__((noinline)) void room_new(DspFrontEnd *fe, int i, bool loops) {
  const uint16_t at = fe->v[i].offset;   /* (after the block) */
  DspFeRoom *const r = &g_dsp_fe_room[i];
  if (loops) {
    if ((uint16_t)(at - 9) != r->loop_at) fe->moved = true;
    r->at = r->loop_at; r->room = r->loop_room;
  }
  if ((uint16_t)(at - r->at) > r->room && SNESRECOMP_PLANT != 48) fe->moved = true;
}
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
  const bool loops = v->prev_flags & 1;
  if (loops) {   /* (and end) */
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
  if (SNESRECOMP_FE_SKIP && loops && !v->walk) v->vars = true;   /* (in its loop now: looked at again) */
  if (loops && (v->leaves || (!v->walk && v->state == 4 && !v->stay && fe->may_park))) walk_loop(fe, i);
  v->prev_flags = flags;
  v->offset = (uint16_t)(v->offset + 9);
  /* (Planted error 48: a voice that leaves its room is not noticed.) */
  if (fe->rooms) {
    const uint32_t past = (uint16_t)(v->offset - g_dsp_fe_room[i].at);
    /* (Back where its room is counted from, as at each loop after the
     * first: the room is as it was.) */
    if ((loops && past != 9) || past > g_dsp_fe_room[i].room) room_new(fe, i, loops);
  }
  v->w.n++;
  if (v->owes) walk_paid(fe, i);   /* (a block with filter 0: nothing is left of the note before) */
}

/* ---- Parked voices (dsp_frontend.h) -------------------------------------- */
#ifndef SNESRECOMP_FE_PARK
#define SNESRECOMP_FE_PARK 1   /* 0: every voice is stepped through its blocks (the reference) */
#endif
/* (A planted error for the tests: 31 the decoder's last two samples are not
 * handed back; 32 a store into a walk is not seen; 33 a walk without filter
 * 0 is used.) */
#ifndef SNESRECOMP_PLANT
#define SNESRECOMP_PLANT 0
#endif
/* parks; walks not used; dropped by a store; ENDX bits set while parked */
uint32_t g_dsp_fe_parks, g_dsp_fe_walks_refused, g_dsp_fe_walk_stores, g_dsp_fe_ghost_ends;
uint32_t g_dsp_fe_skips;            /* silent voices no longer read, on the driver's variables */
uint32_t g_dsp_fe_walks_kept;       /* a key on on the walk the voice had */
uint32_t g_dsp_fe_walk_histories;   /* times the decoder's last two samples were made */
/* The parked voice up to the start of sample s. */
static void ghost_now(DspFeVoice *v, uint32_t s) {
  if (!v->walk) { v->gt = s; return; }   /* (a skipped voice stays where it is) */
  const uint64_t total = v->gcounter + (uint64_t)v->gpitch * (uint32_t)(s - v->gt);
  v->w.n += (uint32_t)(total >> 16);
  v->gcounter = (uint16_t)total;
  v->gt = s;
}
/* The walk's n-th block (from 1). */
static uint16_t walk_block(const DspFeWalk *w, uint32_t n) {
  if (n <= w->leg) return (uint16_t)(w->base + 9 * (n - 1));
  return (uint16_t)(w->loop + 9 * ((n - w->leg - 1) % w->len));
}
/* The sample at which the voice passes the end of its sample next: on the
 * first block of its loop, the first time or again. */
static void ghost_plan(DspFrontEnd *fe, int i) {
  DspFeVoice *v = &fe->v[i];
  v->gend = UINT32_MAX;
  if (!v->walk) return;   /* (a skipped voice passes no end) */
  if ((!v->leaves && ((fe->endx >> i) & 1)) || !v->gpitch) return;
  uint32_t n = v->w.leg + 1u;
  if (v->w.n >= n) n += ((v->w.n - n) / v->w.len + 1) * v->w.len;
  /* that block is decoded on the sample whose step takes the counter past
   * (n - w.n) * 65536 */
  const uint64_t need = (uint64_t)(n - v->w.n) * 65536u - v->gcounter;
  const uint64_t d = (need + v->gpitch - 1) / v->gpitch;
  if (d < 0x7fffffffu) v->gend = v->gt - 1 + (uint32_t)d;
}
static void walks_bit(DspFrontEnd *fe, int i) {
  const DspFeVoice *v = &fe->v[i];
  if (v->walk || v->owes) fe->walks |= (uint8_t)(1u << i); else fe->walks &= (uint8_t)~(1u << i);
}
static bool walk_in_page1(uint16_t from, uint32_t bytes) {   /* does [from, from + bytes) (mod 64K) meet $0100-$01FF? */
  return (uint16_t)(from - 0x100) < 0x100 || (uint16_t)(0x100 - from) < bytes;
}
#ifndef SNESRECOMP_FE_WALK_DROPS
#define SNESRECOMP_FE_WALK_DROPS 1   /* 0: a page never counts as such (tests: walks dropped by stores all the time) */
#endif
/* SNESRECOMP_FE_VAR_PAGES=1: the build gives the pages of the driver's
 * variables, a bit a page. A wrong bit costs time, never a wrong value: a
 * voice not parked is stepped. */
#ifndef SNESRECOMP_FE_VAR_PAGES
#define SNESRECOMP_FE_VAR_PAGES 0
#endif
#if SNESRECOMP_FE_VAR_PAGES
extern SPC_VARS_CONST uint8_t g_spc_var_pages[32];
#endif
#if SNESRECOMP_FE_VAR_PAGES && SNESRECOMP_FE_SKIP
extern SPC_VARS_CONST uint16_t g_spc_vars[];   /* the variables' addresses, in order */
extern SPC_VARS_CONST uint32_t g_spc_vars_n;
static bool var_page(uint16_t adr) { return g_spc_var_pages[adr >> 11] >> ((adr >> 8) & 7) & 1; }
static bool is_var(uint16_t adr) {
  if (!var_page(adr)) return false;
  uint32_t lo = 0, hi = g_spc_vars_n;
  while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (g_spc_vars[m] < adr) lo = m + 1; else hi = m; }
  return lo < g_spc_vars_n && g_spc_vars[lo] == adr;
}
/* Is one of the block headers from here to the end of the voice's sample a
 * variable, and one round its loop too? The headers say where a sample
 * ends: then all its ends come whenever the driver's values happen to say
 * so. (Both: a real sample's end comes when it should, whatever its loop
 * address is, and so do a real loop's. Not by pages: a page may hold
 * variables and a sample.) */
static bool walk_ends_by_vars(const DspFrontEnd *fe, const DspFeVoice *v) {
  const uint16_t p = (uint16_t)(fe->dir + 4 * v->srcn);
  const uint16_t loop = (uint16_t)(fe->aram[(uint16_t)(p + 2)] | fe->aram[(uint16_t)(p + 3)] << 8);
  for (int k = v->prev_flags & 1; k < 2; k++) {
    uint16_t at = k ? loop : v->offset;
    for (uint32_t n = 0; ; n++, at = (uint16_t)(at + 9)) {
      if (SNESRECOMP_PLANT == 38 ? var_page(at) : is_var(at)) break;
      if ((fe->aram[at] & 1) || n == 4096) { if (SNESRECOMP_PLANT == 39 && !k) break; return false; }
    }
  }
  return true;
}
#endif
/* Has [from, from + bytes) a page that holds the driver's variables, or one
 * whose stores keep dropping walks? */
static bool walk_busy_page(const DspFrontEnd *fe, uint16_t from, uint32_t bytes) {
#if SNESRECOMP_FE_VAR_PAGES
  for (uint32_t p = from >> 8, last = ((uint32_t)from + bytes - 1u) >> 8; p <= last; p++)
    if (g_spc_var_pages[(p & 255) >> 3] >> (p & 7) & 1) return true;
#endif
  if (!SNESRECOMP_FE_WALK_DROPS) return false;
  for (uint32_t p = from >> 8, last = ((uint32_t)from + bytes - 1u) >> 8; p <= last; p++)
    if ((fe->drops[0][(p & 255) >> 3] & fe->drops[1][(p & 255) >> 3]) >> (p & 7) & 1) return true;
  return false;
}
static void walk_note_drop(DspFrontEnd *fe, uint16_t adr) {
  if (fe->drops_at != fe->now >> 17) { fe->drops_at = fe->now >> 17; memset(fe->drops, 0, sizeof fe->drops); }
  uint8_t *const lo = &fe->drops[0][adr >> 11], *const hi = &fe->drops[1][adr >> 11], bit = (uint8_t)(1u << ((adr >> 8) & 7));
  if (!(*lo & bit)) *lo |= bit;                       /* 0 -> 1, 2 -> 3 */
  else if (!(*hi & bit)) { *hi |= bit; *lo &= (uint8_t)~bit; }   /* 1 -> 2; 3 stays */
}
/* The walk of the voice from v->offset, the block it decodes next. */
static void walk_make(DspFrontEnd *fe, int i) {
  DspFeVoice *v = &fe->v[i];
  DspFeWalk *w = &v->w;
  const uint8_t *ram = fe->aram;
  const uint16_t p = (uint16_t)(fe->dir + 4 * v->srcn);
  enum { kLeg = 4096, kLoop = 4096 };
  fe->moved = true;
  uint32_t n, far = 0, most = 0, first = 0, last = 0, fresh = 0;
  uint16_t at = v->offset;
  /* The same note again: the walk holds as it is, for a store into it would
   * have dropped it (dsp_fe_touch). (Planted error 36: also when its loop
   * is another now.) */
  if (v->walk && fe->may_park && w->base == at &&
      (SNESRECOMP_PLANT == 36 || w->loop == (uint16_t)(ram[(uint16_t)(p + 2)] | ram[(uint16_t)(p + 3)] << 8))) {
    v->leaves = false; w->n = 0;
    if (w->entry != p) { w->entry = p; fe->new_walks = true; }
    g_dsp_fe_walks_kept++;
    return;
  }
  v->walk = v->leaves = false; w->n = 0;
  v->vars = SNESRECOMP_FE_SKIP;   /* (perhaps: looked at when it is silent) */
  if (!fe->may_park) return;
  if (fe->drops_at != fe->now >> 17) { fe->drops_at = fe->now >> 17; memset(fe->drops, 0, sizeof fe->drops); }
  if (walk_busy_page(fe, at, 9)) { v->stay = true; g_dsp_fe_walks_refused++; fe->new_walks = true; return; }   /* (before all is read) */
  w->base = at; w->entry = p;
  for (n = 1; n <= kLeg; n++, at = (uint16_t)(at + 9)) {
    const uint8_t h = ram[at];
    if (!(h & 0xc)) { if (!first) first = n; last = n; far = 0; }
    else if (first && ++far > most) most = far;
    if (h & 1) break;
  }
  w->leg = (uint16_t)n;
  w->loop = at = (uint16_t)(ram[(uint16_t)(p + 2)] | ram[(uint16_t)(p + 3)] << 8);
  bool ok = n <= kLeg;
  for (n = 1; ok && n <= kLoop; n++, at = (uint16_t)(at + 9)) {   /* (fresh: its first block with filter 0) */
    const uint8_t h = ram[at];
    if (!(h & 0xc)) { if (!fresh) fresh = n; far = 0; }
    else if (++far > most) most = far;
    if (h & 1) break;
  }
  if (fresh && far + fresh - 1 > most) most = far + fresh - 1;   /* (round to its start again) */
  w->len = (uint16_t)n;
  w->first = (uint16_t)first; w->last = (uint16_t)last; w->fresh = fresh != 0;
#if SNESRECOMP_PLANT == 33
  if (!first) w->first = w->last = first = 1;
#endif
  /* (Nor one through page 1: the lifted driver's stack pushes are plain
   * stores that ask nothing, spc_hle.h, PUSH.) */
  if (ok && n <= kLoop && (walk_in_page1(w->base, 9u * w->leg) || walk_in_page1(w->loop, 9u * w->len) ||
                          walk_busy_page(fe, w->base, 9u * w->leg) || walk_busy_page(fe, w->loop, 9u * w->len))) ok = false;
  v->walk = ok && n <= kLoop && first && most <= DSP_FE_WALK_FAR;
  if (v->walk) v->vars = false;
  if (!v->walk) { v->stay = true; g_dsp_fe_walks_refused++; }
  fe->new_walks = true;
}
/* The voice is at its loop's first block, without a walk from here on. */
static void walk_loop(DspFrontEnd *fe, int i) {
  DspFeVoice *v = &fe->v[i];
  v->walk = v->leaves = false;
#if SNESRECOMP_FE_PARK
  if (v->state == 4 && !v->stay) walk_make(fe, i);
#endif
  walks_bit(fe, i);
}
/* The decoder's last two samples after the walk's block n (>= first). */
static void walk_history(const uint8_t *ram, const DspFeWalk *w, int16_t *old, int16_t *older) {
  uint32_t n = w->n;
  g_dsp_fe_walk_histories++;
  *old = *older = 0;   /* (the first block made has filter 0) */
  if (n > w->leg && !w->fresh) {
    /* The loop has none: from the last one before it, then round and round
     * until a round starts as an earlier one did, and only what is left
     * from there. (It settles in a few dozen blocks.) */
    int16_t mark_old = 0, mark_older = 0;
    uint32_t rounds = 0, mark = 0;
    for (n = w->last; n <= w->leg; n++) dsp_brrHistory(ram, walk_block(w, n), old, older);
    uint32_t left = w->n - w->leg;
    while (left >= w->len) {
      if (rounds && *old == mark_old && *older == mark_older) { left %= (rounds - mark) * w->len; if (left < w->len) break; }
      if (!(rounds & (rounds - 1))) { mark = rounds; mark_old = *old; mark_older = *older; }
      for (n = 0; n < w->len; n++) dsp_brrHistory(ram, (uint16_t)(w->loop + 9 * n), old, older);
      rounds++;
      left -= w->len;
    }
    for (n = 0; n < left; n++) dsp_brrHistory(ram, (uint16_t)(w->loop + 9 * n), old, older);
    return;
  }
  while (n > w->first && (ram[walk_block(w, n)] & 0xc)) n--;
  for (; n <= w->n; n++) dsp_brrHistory(ram, walk_block(w, n), old, older);
}
static void history_send(DspFrontEnd *fe, int i, uint32_t s, const DspFeWalk *w) {
  int16_t old, older;
  walk_history(fe->aram, w, &old, &older);
#if SNESRECOMP_PLANT != 31
  fe->on_state(fe->ctx, i, s, DSP_FE_OLD, (uint16_t)old);
  fe->on_state(fe->ctx, i, s, DSP_FE_OLDER, (uint16_t)older);
#endif
}
static void walk_paid(DspFrontEnd *fe, int i) { fe->v[i].owes = false; walks_bit(fe, i); }
/* What the voice owes is needed after all, at the start of sample s. */
static void walk_pay(DspFrontEnd *fe, int i, uint32_t s) {
  history_send(fe, i, s, &fe->v[i].owed);
  walk_paid(fe, i);
}
/* Park the voice from sample `from`. */
static void voice_park(DspFrontEnd *fe, int i, uint32_t from) {
  DspFeVoice *v = &fe->v[i];
  v->parked = true;
  fe->parked |= (uint8_t)(1u << i);
  v->gpitch = v->pitch; v->gcounter = v->counter; v->gt = from; v->gpark = v->w.n;
  v->pitch = 0;
  g_dsp_fe_parks++;
  ghost_plan(fe, i);
  fe->on_park(fe->ctx, i, from, true, 0);
}
/* The park ends at the start of sample `from`; keyon: a key on is taken on
 * that very sample (then the voice's step there, which may be a decode, is
 * made here, and only the decoder's samples outlast it). */
static void voice_unpark(DspFrontEnd *fe, int i, uint32_t from, bool keyon) {
  DspFeVoice *v = &fe->v[i];
  ghost_now(v, keyon ? from + 1 : from);
  v->t = from;
  v->parked = false;
  fe->moved = true;
  fe->parked &= (uint8_t)~(1u << i);
  v->pitch = v->gpitch;
  v->gend = UINT32_MAX;
  v->counter = keyon ? 0 : v->gcounter;
  fe->on_park(fe->ctx, i, from, false, v->pitch);
  fe->on_state(fe->ctx, i, from, DSP_FE_COUNTER, v->counter);
  if (v->w.n == v->gpark) return;   /* (no block passed: the rest is as the back end has it) */
  if (keyon) {   /* (history_send, unless the new note's first block has filter 0: voice_sample) */
    v->owed = v->w;
    v->owes = true;
    return;
  }
  const uint16_t last = walk_block(&v->w, v->w.n);
  v->offset = (uint16_t)(last + 9);
  v->prev_flags = fe->aram[last] & 3;
  fe->on_state(fe->ctx, i, from, DSP_FE_OFFSET, v->offset);
  fe->on_state(fe->ctx, i, from, DSP_FE_FLAGS, v->prev_flags);
  history_send(fe, i, from, &v->w);
}
/* The voice's walk no longer holds, from fe->now on. */
static void walk_drop(DspFrontEnd *fe, int i) {
  DspFeVoice *v = &fe->v[i];
  if (v->owes) walk_pay(fe, i, fe->now);
  if (v->parked) {
    voice_unpark(fe, i, fe->now, false);
    fe->vnext[i] = voice_next(fe, v, fe->now);
  }
  v->walk = v->leaves = false;
  walks_bit(fe, i);
}
/* Another source or directory at fe->now (already set): the voice's next loop. */
static void walk_leave(DspFrontEnd *fe, int i) {
  DspFeVoice *v = &fe->v[i];
  if (!v->walk) {   /* (skipped, or it may be: looked at again, with the loop it has now) */
#if SNESRECOMP_FE_VAR_PAGES && SNESRECOMP_FE_SKIP
    if (v->parked && !walk_ends_by_vars(fe, v)) walk_drop(fe, i);   /* (else it stays: Pitfall gives such voices another source all the time) */
#endif
    v->vars = SNESRECOMP_FE_SKIP;
    if (!v->parked || v->key_on) fe->moved = true;   /* (one that stays skipped reads nothing wherever it is led) */
    return;
  }
  fe->moved = true;
  v->leaves = true;
  if (!v->parked) return;
  ghost_now(v, fe->now);
  ghost_plan(fe, i);
  fe->vnext[i] = voice_next(fe, v, fe->now);
}
static bool walk_uses(const DspFeWalk *w, uint16_t adr) {
  return (uint16_t)(adr - w->loop) < 9u * w->len || (dsp_fe_leg_used(w) && (uint16_t)(adr - w->base) < 9u * w->leg);
}
bool dsp_fe_touch(DspFrontEnd *fe, uint16_t adr) {
  bool any = false;
#if SNESRECOMP_PLANT != 32
  for (int i = 0; i < 8; i++) {
    DspFeVoice *v = &fe->v[i];
    if (v->owes && (adr == v->offset || walk_uses(&v->owed, adr))) { walk_pay(fe, i, fe->now); any = true; }
    if (!v->walk || !(walk_uses(&v->w, adr) || (!v->leaves && (uint16_t)(adr - fe->dir - 4 * v->srcn - 2) < 2u))) continue;
    if (walk_uses(&v->w, adr)) walk_note_drop(fe, adr);
    walk_drop(fe, i);
    v->stay = true;
    fe->new_walks = true;   /* (fewer bytes to pass on) */
    g_dsp_fe_walk_stores++;
    any = true;
  }
  if (any) refresh_next(fe);
#endif
  return any;
}
void dsp_fe_unpark_all(DspFrontEnd *fe) {
  for (int i = 0; i < 8; i++) if (fe->v[i].walk || fe->v[i].owes || fe->v[i].parked) walk_drop(fe, i);
  refresh_next(fe);
}
void dsp_fe_unwalk_all(DspFrontEnd *fe) {
  for (int i = 0; i < 8; i++) if (fe->v[i].walk || fe->v[i].owes) walk_drop(fe, i);
  refresh_next(fe);
}
/* A parked voice's pitch registers written at fe->now. */
static void ghost_pitch(DspFrontEnd *fe, int i, uint16_t pitch) {
  DspFeVoice *v = &fe->v[i];
  ghost_now(v, fe->now);
  v->gpitch = pitch;
  ghost_plan(fe, i);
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
  if (v->parked && v->gend == s) {   /* (it passes the end of its sample) */
    if (v->leaves) {   /* (from here its loop is another: it goes on by itself) */
      voice_unpark(fe, i, s, false);   /* (and decodes that loop's first block now: walk_loop) */
    } else {
      fe->endx |= (uint8_t)(1u << i);
      v->gend = UINT32_MAX;
      g_dsp_fe_ghost_ends++;
    }
  }
  /* A key on taken on this sample ends the park first: the voice has its
   * own pitch again for this sample, since the key on sets the counter
   * from it. */
  if (v->parked && v->key_on && !v->key_off && even_at(fe, s)) voice_unpark(fe, i, s, true);
#ifdef N64_FE_PROF
  /* (block decodes: all; by a voice released at envelope 0; of those, with its ENDX bit set already) */
  if ((uint32_t)v->counter + v->pitch > 0xffff) {
    g_fe_park[0]++;
    if (v->state == 4 && !v->gain) { g_fe_park[1]++; if (fe->endx >> i & 1) g_fe_park[2]++; }
  }
#endif
  const uint32_t nc = (uint32_t)v->counter + v->pitch;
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
      fe->moved = true;
      if (fe->on_read) fe->on_read(fe->ctx, i, s, p, 2);
      if (SNESRECOMP_FE_PARK) {
        v->stay = false;
        walk_make(fe, i);
        if (v->owes && (fe->aram[v->offset] & 0xc)) walk_pay(fe, i, s);
        walks_bit(fe, i);
      }
      if (fe->on_keyon) fe->on_keyon(fe->ctx, i, s, v->offset);
      v->gain = 0;
      v->state = 0;
      v->counter = dsp_konCounter(v->pitch);   /* (the voice restarts, and its ENDX bit is cleared: dsp.h) */
      fe->endx &= (uint8_t)~(1u << i);
    }
  }
  if (env_now) {
    if (fe->reset) { v->state = 4; v->gain = 0; }
    env_tick(v);
    v->te = s + 1;
  }
  v->t = s + 1;
  if (SNESRECOMP_FE_PARK && v->walk && v->state == 4 && !v->gain && !v->parked && v->pitch && v->w.n >= v->w.first &&
      !(v->key_on && !v->key_off) && !fe->reset)
    voice_park(fe, i, s + 1);
#if SNESRECOMP_FE_PARK && SNESRECOMP_FE_VAR_PAGES && SNESRECOMP_FE_SKIP
  if (v->vars && !v->walk && v->state == 4 && !v->gain && !v->parked && v->pitch && (fe->may_park || fe->may_skip) && !v->pmod && !v->owes &&
      !(v->key_on && !v->key_off) && !fe->reset) {
    if (walk_ends_by_vars(fe, v)) { voice_park(fe, i, s + 1); g_dsp_fe_skips++; }   /* (no new watch for it: the old one asks more, not less) */
    else v->vars = false;
  }
#endif
}

void dsp_fe_run(DspFrontEnd *fe, uint32_t target) {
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

void dsp_fe_write(DspFrontEnd *fe, uint8_t adr, uint8_t val) {
  const int ch = adr >> 4;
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
        const bool other = fe->v[ch].srcn != val;
        fe->v[ch].srcn = val;   /* read at the next loop or key on */
        if (other) {
          fe->v[ch].stay = false;
          if (fe->v[ch].walk || SNESRECOMP_FE_SKIP) walk_leave(fe, ch);
          else fe->moved = true;
        }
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
        if (fe->v[i].key_on != (((val >> i) & 1) != 0)) { VOICE_CHANGE(i, v_->key_on = (val >> i) & 1); fe->moved = true; }
      break;
    case 0x5c:
      for (int i = 0; i < 8; i++)
        if (fe->v[i].key_off != (((val >> i) & 1) != 0)) VOICE_CHANGE(i, v_->key_off = (val >> i) & 1);
      break;
    case 0x7c:
      fe->endx = 0;   /* any write clears ENDX */
      /* (a parked voice sets its bit again where it next passes a sample's end) */
      for (int i = 0; i < 8; i++)
        if (fe->v[i].parked) VOICE_CHANGE(i, (ghost_now(v_, fe->now), ghost_plan(fe, i)));
#ifdef N64_FE_PROF
      g_fe_park[3]++;
#endif
      break;
    case 0x2d:
      for (int i = 1; i < 8; i++)
        if (((val >> i) & 1) && !fe->v[i].pmod) {
          if (fe->v[i].walk || fe->v[i].owes || fe->v[i].parked) walk_drop(fe, i);   /* (the back end reads its samples itself from here) */
          VOICE_CHANGE(i, v_->pmod = true);
          fe->untracked |= (uint8_t)(1u << i);
          fe->moved = true;
        }
      /* Clearing PMON does not resume tracking: the counter is unknown. */
      break;
    case 0x5d:
      if (fe->dir != (uint16_t)(val << 8)) {
        fe->dir = (uint16_t)(val << 8);
        for (int i = 0; i < 8; i++) if (fe->v[i].walk || SNESRECOMP_FE_SKIP) walk_leave(fe, i);
        fe->moved = true;
      }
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
