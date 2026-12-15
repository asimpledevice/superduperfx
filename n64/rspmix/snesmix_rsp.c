/* The S-DSP as a mixer: the executor on the RSP (dsp_yellow_mix.h,
 * docs/n64/YELLOW_MIXER.md step 5). It turns a round into the microcode's
 * commands (rsp_snesmix.S) on Red's command ring and waits on the done
 * message of each round's output command.
 *
 * Cache rules. What the CPU writes for the RSP (a slot's parameters and
 * blocks) is written back before its commands go. What the RSP writes
 * (a slot's output, the voices' states, the echo ring's lines) must not
 * sit in the CPU's cache: those lines are dropped before the commands go,
 * and read through the uncached alias after. */
#include <libdragon.h>
#include <stddef.h>
#include <string.h>

#include "blue_thread.h"
#include "../src/red.h"
#include "dsp_yellow_mix.h"
#include "snesmix_rsp_layout.h"

#if SNESRECOMP_YELLOW_MIX

DEFINE_RSP_UCODE(rsp_snesmix);

typedef struct {
  uint32_t state, blk0, blk1;
  uint8_t n0, n1, from, to;
  uint32_t pos, step;
  int32_t dg;
  int16_t g0;
  uint8_t flags, pad;
  int16_t vol[4];
} VPar;
_Static_assert(sizeof(VPar) == SNESMIX_PARAMS_SIZE, "the microcode's voice block");
typedef struct {
  uint32_t out, ring0, ring1;
  uint8_t n0, n1, flags, pad;
  int16_t fb[16], mv[16], ev[16], fir[16];
  uint32_t done, pad2;
} OPar;
_Static_assert(sizeof(OPar) == SNESMIX_OUT_SIZE, "the microcode's output block");

enum { kXSlots = 8 };
typedef struct {
  VPar vp[kYmixCmds] __attribute__((aligned(16)));
  OPar op __attribute__((aligned(16)));
  uint8_t blocks[kYmixBlocks * 9 + 16] __attribute__((aligned(16)));
  int16_t out[2 * SNESMIX_ROUND] __attribute__((aligned(16)));   /* (lines of its own: the RSP writes it) */
  uint32_t seq __attribute__((aligned(16)));
} Slot;
static Slot s_slot[kXSlots] __attribute__((aligned(16)));
static int16_t s_vstate[8][SNESMIX_STATE_SIZE / 2] __attribute__((aligned(16)));
static int16_t s_st[SNESMIX_ST_SIZE / 2 + 8] __attribute__((aligned(16)));
static uint8_t *s_aram;
static uint32_t s_id, s_seq, s_queued, s_done, s_released;
static bool s_registered;
uint32_t g_snesmix_slot_waits, g_snesmix_poke_waits, g_snesmix_fallbacks, g_snesmix_ring_split;
uint64_t g_snesmix_wait_ticks;

#ifdef N64_YMIX_LOG
#define YLOG(...) do { if (s_ylog < 400) { s_ylog++; debugf(__VA_ARGS__); } } while (0)
static int s_ylog;
#else
#define YLOG(...) ((void)0)
#endif
static void cmd(unsigned k, uint32_t arg) {
  const uint32_t w[2] = {(s_id + ((uint32_t)k << 24)) | arg, 0};
  rspq_ring_write(w, 2);
}

static void wait_seq(uint32_t seq) {
  if (red_dsp_done(seq)) return;

  const uint32_t t0 = get_ticks();
#if SNESRECOMP_BLUE_THREAD
  if (blue_is_current()) {
    g_red_blue_waits = seq | 0x80000000u;
    while (!red_dsp_done(seq) && (uint32_t)get_ticks() - t0 < TICKS_FROM_MS(50)) blue_yield();
    g_red_blue_waits = 0;
  }
#endif
  while (!red_dsp_done(seq) && (uint32_t)get_ticks() - t0 < TICKS_FROM_MS(50)) {}
  if (!red_dsp_done(seq)) {
    g_snesmix_fallbacks++;
    YLOG("[ymix] no done message for %lu in 50 ms (last %lu)\n", (unsigned long)seq, (unsigned long)g_red_dsp_done);
    rspq_ring_wait();
    if (!red_dsp_done(seq)) g_red_dsp_done = s_seq;   /* (everything posted has run) */
  }
  g_snesmix_wait_ticks += (uint32_t)get_ticks() - t0;
}

uint32_t ymix_x_done(void) {
  while (s_done != s_queued && red_dsp_done(s_slot[s_done % kXSlots].seq)) s_done++;
  return s_done;
}
void ymix_x_wait(uint32_t rounds) {
  while ((int32_t)(rounds - ymix_x_done()) > 0) wait_seq(s_slot[s_done % kXSlots].seq);
}
const int16_t *ymix_x_out(uint32_t round) { return (const int16_t *)UncachedAddr(s_slot[round % kXSlots].out); }
void ymix_x_release(uint32_t rounds) { s_released = rounds; }

void ymix_x_start(const DspMixVoice v[8], const DspMixBus *bus, uint8_t *aram) {
  if (!s_registered) {
    s_id = rspq_overlay_register(&rsp_snesmix);
    s_registered = true;
    data_cache_hit_writeback_invalidate(s_slot, sizeof s_slot);
  }
  YLOG("[ymix] start: overlay %08lx, aram %p\n", (unsigned long)s_id, aram);
  rspq_ring_wait();
  YLOG("[ymix] start: ring idle\n");
  s_aram = aram;
  for (int c = 0; c < 8; c++) {
    int16_t *s = s_vstate[c];
    memset(s, 0, SNESMIX_STATE_SIZE);
    s[SNESMIX_S_OLDER / 2] = v[c].older; s[SNESMIX_S_OLD / 2] = v[c].old;
    for (int i = 0; i < 19; i++) s[SNESMIX_S_WIN / 2 + i] = (int16_t)(v[c].w[i] * 2);
  }
  data_cache_hit_writeback_invalidate(s_vstate, sizeof s_vstate);
  memset(s_st, 0, sizeof s_st);
  s_st[SNESMIX_ST_NOISE / 2] = bus->noise; s_st[SNESMIX_ST_COUNT / 2] = (int16_t)bus->noise_count;
  for (int i = 0; i < 7; i++) {
    s_st[SNESMIX_ST_FIR / 2 + 2 * i] = bus->fir_l[i]; s_st[SNESMIX_ST_FIR / 2 + 2 * i + 1] = bus->fir_r[i];
  }
  data_cache_hit_writeback_invalidate(s_st, sizeof s_st);
  cmd(4, PhysicalAddr(s_st));
  YLOG("[ymix] start: state sent\n");
  s_queued = s_done = s_released = 0;
}

void ymix_x_stop(DspMixVoice v[8], DspMixBus *bus) {
  YLOG("[ymix] stop: queued %lu done %lu\n", (unsigned long)s_queued, (unsigned long)s_done);
  rspq_ring_wait();
  data_cache_hit_writeback_invalidate(s_st, sizeof s_st);
  cmd(5, PhysicalAddr(s_st));
  rspq_ring_wait();
  const int16_t *st = (const int16_t *)UncachedAddr(s_st);
  memset(bus, 0, sizeof *bus);
  bus->noise = st[SNESMIX_ST_NOISE / 2]; bus->noise_count = (uint16_t)st[SNESMIX_ST_COUNT / 2];
  for (int i = 0; i < 7; i++) {
    bus->fir_l[i] = st[SNESMIX_ST_FIR / 2 + 2 * i]; bus->fir_r[i] = st[SNESMIX_ST_FIR / 2 + 2 * i + 1];
  }
  for (int c = 0; c < 8; c++) {
    const int16_t *s = (const int16_t *)UncachedAddr(s_vstate[c]);
    v[c].older = s[SNESMIX_S_OLDER / 2]; v[c].old = s[SNESMIX_S_OLD / 2];
    for (int i = 0; i < 19; i++) v[c].w[i] = (int16_t)(s[SNESMIX_S_WIN / 2 + i] / 2);
  }
}

static void pokes(const YmixRound *r, int from, int to) {
  for (int i = from; i < to; i++) *(volatile uint8_t *)UncachedAddr(s_aram + r->poke[i].adr) = r->poke[i].val;
}
void ymix_x_poke(uint16_t adr, uint8_t val) { *(volatile uint8_t *)UncachedAddr(s_aram + adr) = val; }
static inline void split(int32_t m, int shift, int16_t *lo, int16_t *hi) {
  const int32_t x = m * (1 << shift);
  *lo = (int16_t)(x & 0xffff); *hi = (int16_t)(x >> 16);
}

void ymix_x_round(const YmixRound *r) {
  while (s_queued - s_released == kXSlots) {
    g_snesmix_slot_waits++;
    ymix_x_wait(s_released + 1);
    ymix_reap();
  }
  if (r->npoke_before) {   /* (the RSP must be past every round before this one) */
    g_snesmix_poke_waits++;
    ymix_x_wait(s_queued);
    pokes(r, 0, r->npoke_before);
  }
  Slot *sl = &s_slot[s_queued % kXSlots];
  if (r->s0 % 4096 < 32 || r->npoke) YLOG("[ymix] round %lu: s0 %lu len %u, %u commands, %u blocks, done %lu, pokes %u\n", (unsigned long)s_queued, (unsigned long)r->s0, r->len, r->ncmd, r->nblk, (unsigned long)s_done, r->npoke);
  memcpy(sl->blocks, r->blocks, 9u * r->nblk);
  for (int k = 0; k < r->ncmd; k++) {
    const YmixCmd *c = &r->cmd[k];
    VPar *p = &sl->vp[k];
    p->state = PhysicalAddr(s_vstate[c->voice]);
    p->blk0 = p->blk1 = PhysicalAddr(sl->blocks) + 9u * c->blk;
    p->n0 = c->nblocks; p->n1 = 0; p->from = c->from; p->to = c->to;
    p->pos = c->pos; p->step = c->step; p->dg = c->dg; p->g0 = c->g0;
    p->flags = (uint8_t)((c->key_on ? SNESMIX_F_KEYON : 0) | (c->echo ? SNESMIX_F_ECHO : 0) | (c->noise ? SNESMIX_F_NOISE : 0));
    p->pad = 0;
    split(c->vol_l, 10, &p->vol[0], &p->vol[1]);
    split(c->vol_r, 10, &p->vol[2], &p->vol[3]);
  }
  const DspMixOutCmd *o = &r->out;
  OPar *p = &sl->op;
  uint32_t flags = (o->echo_writes ? SNESMIX_OF_WRITES : 0) | (o->mute ? SNESMIX_OF_MUTE : 0);
  /* The ring's slots for the round: up to the ring's wrap, or to the end
   * of sound RAM, then the rest. (Both in one round: no write-back.) */
  const uint32_t a0 = (uint16_t)(o->esa + 4u * o->index);
  uint32_t n0 = o->remain < o->n ? o->remain : o->n, a1 = o->esa;
  if (a0 + 4 * n0 > 0x10000) {
    if (n0 < o->n) { flags &= ~(uint32_t)SNESMIX_OF_WRITES; g_snesmix_ring_split++; }
    n0 = (0x10000 - a0) / 4; a1 = 0;
  }
  const uint32_t n1 = o->n - n0;
  p->out = PhysicalAddr(sl->out);
  p->ring0 = PhysicalAddr(s_aram) + a0; p->ring1 = PhysicalAddr(s_aram) + a1;
  p->n0 = (uint8_t)n0; p->n1 = (uint8_t)n1; p->flags = (uint8_t)flags; p->pad = 0;
  for (int k = 0; k < 8; k++) {
    split(o->feedback, 9, &p->fb[k], &p->fb[8 + k]);
    split(k & 1 ? o->mvol_r : o->mvol_l, 9, &p->mv[k], &p->mv[8 + k]);
    split(k & 1 ? o->evol_r : o->evol_l, 9, &p->ev[k], &p->ev[8 + k]);
    split(o->fir[k], 10, &p->fir[k], &p->fir[8 + k]);
  }
  s_seq = (s_seq + 1) & 0xffffffu;
  sl->seq = s_seq;
  p->done = RED_MSG(RED_MSG_DSP_DONE, s_seq); p->pad2 = 0;
  data_cache_hit_writeback(sl, offsetof(Slot, out));
  data_cache_hit_writeback_invalidate(sl->out, sizeof sl->out);
  if (o->delay >= kDspMixRound) {   /* (a ring in use: its lines to RDRAM and out of the cache) */
    const uint32_t l0 = a0 & ~15u, e0 = (a0 + 4 * n0 + 15) & ~15u;
    data_cache_hit_writeback_invalidate(s_aram + l0, e0 - l0);
    if (n1) data_cache_hit_writeback_invalidate(s_aram + (a1 & ~15u), (4 * n1 + 15 + (a1 & 15u)) & ~15u);
  }
  if (r->noise) cmd(2, (uint32_t)dsp_mix_noise_period(r->flg) | (uint32_t)r->len << 16);
  for (int k = 0; k < r->ncmd; k++) cmd(0, PhysicalAddr(&sl->vp[k]));
  cmd(3, PhysicalAddr(p));
  s_queued++;
  if (r->npoke > r->npoke_before) {
    g_snesmix_poke_waits++;
    ymix_x_wait(s_queued);
    pokes(r, r->npoke_before, r->npoke);
  }
}

#endif
