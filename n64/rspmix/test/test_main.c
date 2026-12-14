/* The mixer's voice kernel: random rounds through the C model
 * (runner/src/snes/dsp_mix.c, what the microcode must equal) and through
 * the microcode (rsp_snesmix.S); compares every voice's state after its
 * round and the round's two buffers. Then times the microcode on rounds
 * like a game's: every sample of the round, a pitch near 1. Reports over
 * the debug log. */
#include <libdragon.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "dsp_mix.h"
#include "snesmix_rsp_layout.h"

DEFINE_RSP_UCODE(rsp_snesmix);

static uint32_t s_rng = 0x2F6E2B1u;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }

#ifndef RSPMIX_TESTS
#define RSPMIX_TESTS 3000
#endif

typedef struct {
  uint32_t state, blk0, blk1;
  uint8_t n0, n1, from, to;
  uint32_t pos, step;
  int32_t dg;
  int16_t g0;
  uint8_t flags, pad;
  int16_t vol[4];
} Params;
_Static_assert(sizeof(Params) == SNESMIX_PARAMS_SIZE, "the microcode's parameter block");

static uint8_t *s_aram;                                       /* 64 KB + a margin */
static Params s_par[8] __attribute__((aligned(16)));
static int16_t s_state[8][SNESMIX_STATE_SIZE / 2] __attribute__((aligned(16)));
static int16_t s_out[2 * SNESMIX_ROUND] __attribute__((aligned(16)));
static uint32_t s_id;

static void rsp_voice(int v) { rspq_write(s_id, 0, PhysicalAddr(&s_par[v]), 0); }
static void rsp_flush(void) { rspq_write(s_id, 1, PhysicalAddr(s_out), 0); }

/* A voice's round: `pitchy` for a game's kind (the whole round, one or two
 * blocks), otherwise anything the command allows. */
typedef struct {
  DspMixVoice mv;
  uint16_t blocks[SNESMIX_MAX_BLOCKS]; int n0, n1;
  uint32_t pos, step; int from, to, g0, vl, vr; int32_t dg; bool keyon;
} Round;

static void random_round(Round *r, bool pitchy) {
  for (int i = 0; i < 19; i++) r->mv.w[i] = (int16_t)((int32_t)(rnd() << 17) >> 17);   /* 15 bits */
  r->mv.old = (int16_t)((int32_t)(rnd() << 17) >> 17);
  r->mv.older = (int16_t)((int32_t)(rnd() << 17) >> 17);
  r->keyon = !pitchy && rnd() % 8 == 0;
  r->from = pitchy ? 0 : (int)(rnd() % SNESMIX_ROUND);
  r->to = pitchy ? SNESMIX_ROUND : r->from + (int)(rnd() % (SNESMIX_ROUND - r->from + 1));
  const int n = r->to - r->from;
  int nb = pitchy ? 2 : (int)(rnd() % (SNESMIX_MAX_BLOCKS + 1));
  r->n0 = (int)(rnd() % (nb + 1)); r->n1 = nb - r->n0;
  const uint16_t a0 = (uint16_t)(rnd() % (0x10000 - 9 * SNESMIX_MAX_BLOCKS)), a1 = (uint16_t)(rnd() % (0x10000 - 9 * SNESMIX_MAX_BLOCKS));
  for (int k = 0; k < nb; k++) r->blocks[k] = k < r->n0 ? (uint16_t)(a0 + 9 * k) : (uint16_t)(a1 + 9 * (k - r->n0));
  /* positions: the last sample's taps (at, at + 3) inside the window of 19 + 16 nb */
  const uint32_t room = (uint32_t)(16 * (nb + 1)) << 16;        /* at <= 16 nb + 15 */
  r->pos = pitchy ? rnd() % (16u << 16) : rnd() % room;
  r->step = n ? (room - 1 - r->pos) / (uint32_t)n : 0;
  if (r->step > (4u << 16)) r->step = 4u << 16;
  if (!pitchy && (rnd() & 1) && r->step) r->step = rnd() % r->step;
  if (pitchy) r->step = (uint32_t)(((uint64_t)(16u * (unsigned)nb) << 16) / SNESMIX_ROUND) - (rnd() & 0xfff);
  r->g0 = (int)(rnd() % 0x800);
  { const int g1 = (int)(rnd() % 0x800);
    r->dg = (rnd() & 1) ? 0 : dsp_mix_dg(r->g0, g1, n); }
  r->vl = (int8_t)rnd(); r->vr = (int8_t)rnd();
}

static void to_rsp(int v, const Round *r) {
  int16_t *s = s_state[v];
  memset(s, 0, SNESMIX_STATE_SIZE);
  s[0] = r->mv.older; s[1] = r->mv.old;
  for (int i = 0; i < 19; i++) s[2 + i] = (int16_t)(r->mv.w[i] * 2);
  data_cache_hit_writeback_invalidate(s, SNESMIX_STATE_SIZE);
  Params *p = &s_par[v];
  memset(p, 0, sizeof *p);
  p->state = PhysicalAddr(s);
  p->blk0 = PhysicalAddr(s_aram) + r->blocks[0];
  p->blk1 = PhysicalAddr(s_aram) + r->blocks[r->n0 < r->n0 + r->n1 ? r->n0 : 0];
  p->n0 = (uint8_t)r->n0; p->n1 = (uint8_t)r->n1; p->from = (uint8_t)r->from; p->to = (uint8_t)r->to;
  p->pos = r->pos; p->step = r->step; p->dg = r->dg; p->g0 = (int16_t)r->g0;
  p->flags = r->keyon ? SNESMIX_F_KEYON : 0;
  const int32_t l = r->vl * 1024, rr = r->vr * 1024;
  p->vol[0] = (int16_t)(l & 0xffff); p->vol[1] = (int16_t)(l >> 16);
  p->vol[2] = (int16_t)(rr & 0xffff); p->vol[3] = (int16_t)(rr >> 16);
  data_cache_hit_writeback_invalidate(p, sizeof *p);
}

static inline int clamp16(int x) { return x < -0x8000 ? -0x8000 : x > 0x7fff ? 0x7fff : x; }

int main(void) {
  debug_init_isviewer();
  rspq_init();
  s_id = rspq_overlay_register(&rsp_snesmix);
  s_aram = memalign(16, 0x10000 + 256);
  for (int i = 0; i < 0x10000 + 256; i++) s_aram[i] = (uint8_t)rnd();
  data_cache_hit_writeback_invalidate(s_aram, 0x10000 + 256);
  data_cache_hit_writeback_invalidate(s_out, sizeof s_out);
  rsp_flush(); rspq_wait();          /* (the buffers start clear) */

  static Round rd[8];
  static int16_t win[kDspMixWindow];
  static int32_t cl[SNESMIX_ROUND], cr[SNESMIX_ROUND];
  int fails = 0;
  for (int t = 0; t < RSPMIX_TESTS; t++) {
    const int nv = 1 + (int)(rnd() % 8);
    int32_t acc_l[SNESMIX_ROUND] = {0}, acc_r[SNESMIX_ROUND] = {0};
    DspMixVoice after[8];
    for (int v = 0; v < nv; v++) {
      Round *r = &rd[v];
      random_round(r, false);
      to_rsp(v, r);
      /* the C model */
      DspMixVoice mv = r->mv;
      if (r->keyon) dsp_mix_key_on(&mv);
      dsp_mix_decode(&mv, s_aram, r->blocks, r->n0 + r->n1, win, true);
      memset(cl, 0, sizeof cl); memset(cr, 0, sizeof cr);
      dsp_mix_voice(win, r->pos, r->step, r->from, r->to, r->g0, r->dg, r->vl, r->vr, cl, cr);
      for (int j = 0; j < SNESMIX_ROUND; j++) {
        acc_l[j] = clamp16(acc_l[j] + clamp16(cl[j]));
        acc_r[j] = clamp16(acc_r[j] + clamp16(cr[j]));
      }
      dsp_mix_keep(&mv, win, r->n0 + r->n1);
      after[v] = mv;
      rsp_voice(v);
    }
    rsp_flush();
    rspq_wait();
    int bad = 0;
    for (int v = 0; v < nv && !bad; v++) {
      const int16_t *s = (const int16_t *)UncachedAddr(s_state[v]);
      if (s[0] != after[v].older || s[1] != after[v].old) {
        if (fails < 4) debugf("  voice %d: old %d %d, C %d %d\n", v, s[1], s[0], after[v].old, after[v].older);
        bad = 1;
      }
      for (int i = 0; i < 19 && !bad; i++)
        if (s[2 + i] != (int16_t)(after[v].w[i] * 2)) {
          if (fails < 4) debugf("  voice %d: window sample %d: %d, C %d (blocks %d + %d)\n", v, i, s[2 + i], after[v].w[i] * 2, rd[v].n0, rd[v].n1);
          bad = 1;
        }
    }
    const int16_t *o = (const int16_t *)UncachedAddr(s_out);
    for (int j = 0; j < SNESMIX_ROUND && !bad; j++)
      if (o[j] != acc_l[j] || o[SNESMIX_ROUND + j] != acc_r[j]) {
        if (fails < 4) debugf("  sample %d: %d %d, C %ld %ld (%d voices; voice 0: from %d to %d pos %lx step %lx g0 %d dg %ld)\n", j, o[j],
                              o[SNESMIX_ROUND + j], (long)acc_l[j], (long)acc_r[j], nv, rd[0].from, rd[0].to,
                              (unsigned long)rd[0].pos, (unsigned long)rd[0].step, rd[0].g0, (long)rd[0].dg);
        bad = 1;
      }
    if (bad && fails++ < 4) debugf("FAIL test %d\n", t);
  }

  /* Timing: rounds of 8 voices, every sample, two blocks each (a pitch
   * near 1); then the same with nothing decoded, with nothing mixed, and
   * with neither (the fetches, the queue and the flush alone). */
  enum { kTimed = 200 };
  static const char *const what[4] = {"decode and mix", "mix alone", "decode alone", "neither"};
  uint32_t cyc[4];
  /* (Blocks as samples have them: no sample leaves 15 bits. Random bytes
   * overflow in almost every block, which is the decode's slow way. From
   * $8000, 64 blocks of each filter, small shifts.) */
  for (int f = 0; f < 4; f++)
    for (int b = 0; b < 64; b++) {
      uint8_t *p = s_aram + 0x8000 + 0x400 * f + 9 * b;
      p[0] = (uint8_t)((rnd() % 6) << 4 | f << 2);
      for (int k = 1; k < 9; k++) p[k] = (uint8_t)rnd();
    }
  data_cache_hit_writeback_invalidate(s_aram + 0x8000, 0x1000);
  for (int tf = 0; tf < 5; tf++) {   /* the filters in turn, then mixed */
  for (int v = 0; v < 8; v++) {
    random_round(&rd[v], true);
    const int f = tf < 4 ? tf : v & 3;
    for (int i = 0; i < 19; i++) rd[v].mv.w[i] /= 16;
    rd[v].mv.old /= 16; rd[v].mv.older /= 16;
    rd[v].n0 = 2; rd[v].n1 = 0;
    rd[v].blocks[0] = (uint16_t)(0x8000 + 0x400 * f + 9 * (rnd() % 60)); rd[v].blocks[1] = (uint16_t)(rd[v].blocks[0] + 9);
  }
  for (int w = 0; w < 4; w++) {
    for (int v = 0; v < 8; v++) {
      to_rsp(v, &rd[v]);
      if (w & 1) s_par[v].n0 = s_par[v].n1 = 0;
      if (w & 2) s_par[v].to = s_par[v].from;
      data_cache_hit_writeback_invalidate(&s_par[v], sizeof s_par[v]);
    }
    rspq_wait();
    const uint32_t t0 = TICKS_READ();
    for (int k = 0; k < kTimed; k++) {
      for (int v = 0; v < 8; v++) rsp_voice(v);
      rsp_flush();
    }
    rspq_wait();
    cyc[w] = (uint32_t)((uint64_t)(TICKS_READ() - t0) * 4 / 3 / kTimed);
  }
  debugf("timing, 8 voices of %d samples and 2 blocks, filter %s: RSP cycles a voice-sample:", SNESMIX_ROUND,
         tf == 0 ? "0" : tf == 1 ? "1" : tf == 2 ? "2" : tf == 3 ? "3" : "0-3");
  for (int w = 0; w < 4; w++)
    debugf(" %s %lu.%lu%s", what[w], (unsigned long)(cyc[w] / (8 * SNESMIX_ROUND)),
           (unsigned long)(cyc[w] * 10 / (8 * SNESMIX_ROUND) % 10), w < 3 ? "," : "\n");
  }
  debugf("RSPMIX_TEST %s: %d/%d rounds equal to the C model\n", fails ? "FAIL" : "PASS", RSPMIX_TESTS - fails, RSPMIX_TESTS);
  for (;;) {}
}
