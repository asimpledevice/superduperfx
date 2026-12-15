/* The mixer's voice kernel: random rounds through the C model
 * (runner/src/snes/dsp_mix.c, what the microcode must equal) and through
 * the microcode (rsp_snesmix.S); compares every voice's state after its
 * round and the round's two buffers; then whole rounds with the noise and
 * the output command. Then times the microcode on rounds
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
#ifndef RSPMIX_OUT_TESTS
#define RSPMIX_OUT_TESTS 2000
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

/* RSPMIX_RING=1: the commands go through Red's command ring, as the game
 * sends them (n64/rspmix/snesmix_rsp.c), not through the RDRAM queue. */
#ifndef RSPMIX_RING
#define RSPMIX_RING 0
#endif
#if RSPMIX_RING
static void ring_cmd(uint32_t id, unsigned k, uint32_t a0, uint32_t a1) {
  (void)a1;
  const uint32_t w[2] = {(id + ((uint32_t)k << 24)) | a0, 0};
  rspq_ring_write(w, 2);
}
#undef rspq_write
#define rspq_write(id, k, a0, a1) ring_cmd(id, k, a0, a1)
#define rspq_wait() rspq_ring_wait()
#endif
static void rsp_voice(int v) { rspq_write(s_id, 0, PhysicalAddr(&s_par[v]), 0); }
static void rsp_flush(void) { rspq_write(s_id, 1, PhysicalAddr(s_out), 0); }

/* The round's output command (SNESMIX_O_*). */
typedef struct {
  uint32_t out, ring0, ring1;
  uint8_t n0, n1, flags, pad;
  int16_t fb[16], mv[16], ev[16], fir[16];
  uint32_t done, pad2;
} OutParams;
_Static_assert(sizeof(OutParams) == SNESMIX_OUT_SIZE, "the microcode's output block");
static OutParams s_opar __attribute__((aligned(16)));
static int16_t s_out2[2 * SNESMIX_ROUND] __attribute__((aligned(16)));
static uint8_t *s_ring;                                       /* the C model's echo ring: its own 64 KB */
/* A whole round as one command (MixCmd_Round): header, voice blocks, output block. */
static uint8_t s_rnd[SNESMIX_R_SIZE + 8 * SNESMIX_PARAMS_SIZE + SNESMIX_OUT_SIZE] __attribute__((aligned(16)));
static void rsp_round(int nv, bool noise, int period, int n) {
  memset(s_rnd, 0, SNESMIX_R_SIZE);
  s_rnd[SNESMIX_R_VOICES] = (uint8_t)nv; s_rnd[SNESMIX_R_NOISE] = noise; s_rnd[SNESMIX_R_COUNT] = 1;
  const uint32_t arg = (uint32_t)period | (uint32_t)n << 16;
  memcpy(s_rnd + SNESMIX_R_NOISE_ARG, &arg, 4);
  for (int v = 0; v < nv; v++) memcpy(s_rnd + SNESMIX_R_SIZE + v * SNESMIX_PARAMS_SIZE, &s_par[v], SNESMIX_PARAMS_SIZE);
  memcpy(s_rnd + SNESMIX_R_SIZE + nv * SNESMIX_PARAMS_SIZE, &s_opar, SNESMIX_OUT_SIZE);
  data_cache_hit_writeback_invalidate(s_rnd, sizeof s_rnd);
  rspq_write(s_id, 6, PhysicalAddr(s_rnd), 0);
}
static void rsp_noise(int period, int n) { rspq_write(s_id, 2, (uint32_t)period | (uint32_t)n << 16, 0); }
static void rsp_output(void) { rspq_write(s_id, 3, PhysicalAddr(&s_opar), 0); }
static void out_to_rsp(const DspMixOutCmd *c) {
  OutParams *p = &s_opar;
  memset(p, 0, sizeof *p);
  p->out = PhysicalAddr(s_out2);
  p->n0 = (uint8_t)(c->remain < c->n ? c->remain : c->n); p->n1 = (uint8_t)(c->n - p->n0);
  p->ring0 = PhysicalAddr(s_aram) + c->esa + 4u * c->index;
  p->ring1 = PhysicalAddr(s_aram) + c->esa;
  p->flags = (uint8_t)((c->echo_writes ? SNESMIX_OF_WRITES : 0) | (c->mute ? SNESMIX_OF_MUTE : 0));
  for (int k = 0; k < 8; k++) {
    const int32_t fb = c->feedback * 512, mv = (k & 1 ? c->mvol_r : c->mvol_l) * 512, ev = (k & 1 ? c->evol_r : c->evol_l) * 512,
                  fir = c->fir[k] * 1024;
    p->fb[k] = (int16_t)(fb & 0xffff); p->fb[8 + k] = (int16_t)(fb >> 16);
    p->mv[k] = (int16_t)(mv & 0xffff); p->mv[8 + k] = (int16_t)(mv >> 16);
    p->ev[k] = (int16_t)(ev & 0xffff); p->ev[8 + k] = (int16_t)(ev >> 16);
    p->fir[k] = (int16_t)(fir & 0xffff); p->fir[8 + k] = (int16_t)(fir >> 16);
  }
  data_cache_hit_writeback_invalidate(p, sizeof *p);
}

/* A voice's round: `pitchy` for a game's kind (the whole round, one or two
 * blocks), otherwise anything the command allows. */
typedef struct {
  DspMixVoice mv;
  uint16_t blocks[SNESMIX_MAX_BLOCKS]; int n0, n1;
  uint32_t pos, step; int from, to, g0, vl, vr; int32_t dg; bool keyon, echo, noise;
} Round;

static void random_round(Round *r, bool pitchy) {
  for (int i = 0; i < 19; i++) r->mv.w[i] = (int16_t)((int32_t)(rnd() << 17) >> 17);   /* 15 bits */
  r->mv.old = (int16_t)((int32_t)(rnd() << 17) >> 17);
  r->mv.older = (int16_t)((int32_t)(rnd() << 17) >> 17);
  r->keyon = !pitchy && rnd() % 8 == 0;
  r->echo = r->noise = false;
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
  p->flags = (uint8_t)((r->keyon ? SNESMIX_F_KEYON : 0) | (r->echo ? SNESMIX_F_ECHO : 0) | (r->noise ? SNESMIX_F_NOISE : 0));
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
  s_aram = UncachedAddr(s_aram);     /* (the RSP writes the echo ring into it) */
  s_ring = malloc(0x10000);
  memcpy(s_ring, s_aram, 0x10000);
  data_cache_hit_writeback_invalidate(s_out2, sizeof s_out2);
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

  /* Whole rounds: voices with echo and noise among them, the round's
   * noise, and the output command (echo ring, filter, volumes), against
   * dsp_mix_noise / dsp_mix_add / dsp_mix_output. The noise generator and
   * the filter's history carry from round to round on both sides. */
  int ofails = 0;
  {
    static DspMixBus mb;
    static int16_t bus[4][kDspMixRoundMax], noise[kDspMixRoundMax], mo[2 * SNESMIX_ROUND];
    dsp_mix_bus_reset(&mb);
    for (int t = 0; t < RSPMIX_OUT_TESTS; t++) {
      const int nv = (int)(rnd() % 9);
      const int flg = rnd() % 4 ? (int)(rnd() % 32) : 0;
      const int len = rnd() % 4 ? SNESMIX_ROUND : 1 + (int)(rnd() % SNESMIX_ROUND);   /* (some short rounds) */
      memset(bus, 0, sizeof bus);
      dsp_mix_noise(&mb, flg, len, noise);
      const bool as_round = t & 1;   /* (every other one as a single MixCmd_Round) */
      if (!as_round) rsp_noise(dsp_mix_noise_period(flg), len);
      for (int v = 0; v < nv; v++) {
        Round *r = &rd[v];
        random_round(r, false);
        r->echo = rnd() & 1; r->noise = rnd() % 4 == 0;
        if (r->to > len) r->to = len;
        if (r->from > r->to) r->from = r->to;
        if (rnd() % 4) { r->vl /= 4; r->vr /= 4; }          /* (so that the buses do not sit at the clamp) */
        to_rsp(v, r);
        DspMixVoice mv = r->mv;
        if (r->keyon) dsp_mix_key_on(&mv);
        dsp_mix_decode(&mv, s_aram, r->blocks, r->n0 + r->n1, win, true);
        memset(cl, 0, sizeof cl); memset(cr, 0, sizeof cr);
        if (r->noise) dsp_mix_voice_noise(noise, r->from, r->to, r->g0, r->dg, r->vl, r->vr, cl, cr);
        else dsp_mix_voice(win, r->pos, r->step, r->from, r->to, r->g0, r->dg, r->vl, r->vr, cl, cr);
        dsp_mix_add(bus, cl, cr, 0, SNESMIX_ROUND, r->echo);
        if (!as_round) rsp_voice(v);
      }
      DspMixOutCmd c;
      memset(&c, 0, sizeof c);
      c.n = (uint8_t)len;
      c.echo_writes = rnd() % 4 != 0; c.mute = rnd() % 16 == 0;
      const int small = rnd() % 4;
      c.mvol_l = (int8_t)rnd(); c.mvol_r = (int8_t)rnd(); c.evol_l = (int8_t)rnd(); c.evol_r = (int8_t)rnd();
      c.feedback = (int8_t)rnd();
      for (int i = 0; i < 8; i++) c.fir[i] = small ? (int8_t)((int)(rnd() % 64) - 32) : (int8_t)rnd();
      c.delay = (uint16_t)(512 * (1 + rnd() % 4));
      c.esa = (uint16_t)((rnd() % 0xc0) << 8);
      c.index = (uint16_t)(rnd() % 3 ? rnd() % c.delay : c.delay - 1 - rnd() % 40);
      c.remain = (uint16_t)(c.delay - c.index);
      dsp_mix_output(&mb, s_ring, &c, bus, mo);
      out_to_rsp(&c);
      if (as_round) rsp_round(nv, true, dsp_mix_noise_period(flg), len);
      else rsp_output();
      rspq_wait();
      int bad = 0;
      const int16_t *o = (const int16_t *)UncachedAddr(s_out2);
      for (int j = 0; j < 2 * len && !bad; j++)
        if (o[j] != mo[j]) {
          if (ofails < 4) debugf("  output %d (%s): %d, C %d (%d voices, ring index %d of %d, flags %d)\n", j / 2, j & 1 ? "right" : "left", o[j], mo[j],
                                 nv, c.index, c.delay, s_opar.flags);
          bad = 1;
        }
      uint32_t index = c.index, remain = c.remain;
      for (int j = 0; j < len; j++) {
        const uint16_t a = (uint16_t)(c.esa + index * 4);
        if (memcmp(s_aram + a, s_ring + a, 4) && !bad) {
          if (ofails < 4) debugf("  ring slot of sample %d at %04x: %02x%02x %02x%02x, C %02x%02x %02x%02x (index %d of %d)\n", j, a, s_aram[a], s_aram[a + 1],
                                 s_aram[a + 2], s_aram[a + 3], s_ring[a], s_ring[a + 1], s_ring[a + 2], s_ring[a + 3], c.index, c.delay);
          bad = 1;
        }
        index++;
        if (--remain == 0) { remain = c.delay; index = 0; }
      }
      if (t % 64 == 63) {   /* the state, out and back in */
        static int16_t st[SNESMIX_ST_SIZE / 2] __attribute__((aligned(16)));
        data_cache_hit_writeback_invalidate(st, sizeof st);
        rspq_write(s_id, 5, PhysicalAddr(st), 0);
        rspq_wait();
        const int16_t *u = (const int16_t *)UncachedAddr(st);
        if (u[SNESMIX_ST_NOISE / 2] != mb.noise || (uint16_t)u[SNESMIX_ST_COUNT / 2] != mb.noise_count) bad = 1;
        for (int i = 0; i < 7; i++)
          if (u[SNESMIX_ST_FIR / 2 + 2 * i] != mb.fir_l[i] || u[SNESMIX_ST_FIR / 2 + 2 * i + 1] != mb.fir_r[i]) bad = 1;
        if (bad && ofails < 4) debugf("  the state read back differs (noise %d count %d, C %d %d)\n", u[0], (uint16_t)u[1], mb.noise, mb.noise_count);
        rspq_write(s_id, 4, PhysicalAddr(st), 0);
      }
      if (bad) {
        if (ofails++ < 4) debugf("FAIL whole round %d\n", t);
        memcpy(s_ring, s_aram, 0x10000);   /* (go on from the microcode's ring) */
      }
    }
    /* nothing but the ring's slots may have changed in sound RAM */
    if (memcmp(s_aram, s_ring, 0x10000)) { debugf("FAIL: sound RAM differs from the C model's outside the compared slots\n"); ofails++; }
    /* its time: the noise and the output command alone */
    DspMixOutCmd c;
    memset(&c, 0, sizeof c);
    c.n = SNESMIX_ROUND; c.echo_writes = true; c.delay = 2048; c.esa = 0x4000; c.index = 64; c.remain = 2048 - 64;
    c.mvol_l = c.mvol_r = 100; c.evol_l = c.evol_r = 40; c.feedback = 60; c.fir[7] = 127;
    out_to_rsp(&c);
    rspq_wait();
    for (int w = 0; w < 2; w++) {
      const uint32_t t0 = TICKS_READ();
      for (int k = 0; k < 200; k++) { if (w) rsp_noise(8, SNESMIX_ROUND); rsp_output(); }
      rspq_wait();
      const uint32_t cy = (uint32_t)((uint64_t)(TICKS_READ() - t0) * 4 / 3 / 200);
      debugf("timing, the output command%s: %lu RSP cycles a round, %lu.%lu a sample\n", w ? " and the noise" : "", (unsigned long)cy,
             (unsigned long)(cy / SNESMIX_ROUND), (unsigned long)(cy * 10 / SNESMIX_ROUND % 10));
    }
    memcpy(s_ring, s_aram, 0x10000);
  }
  debugf("RSPMIX_OUT_TEST %s: %d/%d whole rounds equal to the C model\n", ofails ? "FAIL" : "PASS", RSPMIX_OUT_TESTS - ofails, RSPMIX_OUT_TESTS);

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
#ifdef RSPMIX_SWITCH
  /* What an overlay switch costs: a tiny mixer command (the noise of one
   * sample, the generator standing) alternated with one of rdpq's, against
   * the same commands in two blocks (two switches in all). */
  {
    rdpq_init();
    enum { kN = 400 };
    uint32_t t[2];
    for (int w = 0; w < 2; w++) {
      rspq_wait();
      const uint32_t t0 = TICKS_READ();
      if (w == 0)
        for (int k = 0; k < kN; k++) { rspq_write(s_id, 2, 1u << 16, 0); rdpq_set_prim_color(RGBA32(k, 0, 0, 0)); }
      else {
        for (int k = 0; k < kN; k++) rspq_write(s_id, 2, 1u << 16, 0);
        for (int k = 0; k < kN; k++) rdpq_set_prim_color(RGBA32(k, 0, 0, 0));
      }
      rspq_wait();
      t[w] = (uint32_t)((uint64_t)(TICKS_READ() - t0) * 4 / 3);
    }
    debugf("overlay switch: %lu RSP cycles each (alternating %lu, in two blocks %lu, %d pairs); the mixer's text %lu bytes\n",
           (unsigned long)((t[0] - t[1]) / (2 * kN)), (unsigned long)t[0], (unsigned long)t[1], kN,
           (unsigned long)((uint8_t *)rsp_snesmix.code_end - rsp_snesmix.code));
  }
#endif
  debugf("RSPMIX_TEST %s: %d/%d rounds equal to the C model\n", fails ? "FAIL" : "PASS", RSPMIX_TESTS - fails, RSPMIX_TESTS);
  for (;;) {}
}
