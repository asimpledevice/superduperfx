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

enum { kXSlots = 24 };
/* A round is one command (MixCmd_Round: Red's ring holds three): a
 * header, its voice blocks, its output block, one after another. */
typedef struct {
  uint8_t rnd[SNESMIX_R_SIZE + kYmixCmds * SNESMIX_PARAMS_SIZE + SNESMIX_OUT_SIZE] __attribute__((aligned(16)));
  uint8_t blocks[kYmixBlocks * 9 + 16] __attribute__((aligned(16)));
  int16_t out[2 * SNESMIX_ROUND] __attribute__((aligned(16)));   /* (lines of its own: the RSP writes it) */
  uint32_t seq __attribute__((aligned(16)));
  uint8_t pad[SNESMIX_SLOT - 1984 - 4];
} Slot;
_Static_assert(sizeof(Slot) == SNESMIX_SLOT, "the microcode's slot stride");
static Slot s_slot[kXSlots] __attribute__((aligned(16)));
/* Rounds are queued in their slots and handed to the RSP in runs: one
 * command for the consecutive slots ready, with one done message from
 * the last. At most two commands are out at a time, so the ring (three
 * entries) always has room and the CPU never waits on it. */
static uint32_t s_sent;            /* rounds handed to the RSP (of s_queued) */
static uint32_t s_run_last[2];     /* the last round's sequence number of each command out */
static uint32_t s_runs_out;
uint32_t g_snesmix_runs;
static int16_t s_vstate[8][SNESMIX_STATE_SIZE / 2] __attribute__((aligned(16)));
static int16_t s_st[SNESMIX_ST_SIZE / 2 + 8] __attribute__((aligned(16)));
static uint8_t *s_aram;
static uint32_t s_id, s_seq, s_queued, s_done, s_released;
/* Rounds whose voice blocks the converter makes (ymix_x_conv_round): the
 * last s_held queued, not handed over until ymix_x_conv_end; their blocks
 * for the converter, to give each group of consecutive slots its count and
 * its last round its done message. */
static uint32_t s_held;
static uint8_t *s_held_info[kXSlots];
static bool s_registered;
uint32_t g_snesmix_slot_waits, g_snesmix_poke_waits, g_snesmix_fallbacks, g_snesmix_ring_split;
uint64_t g_snesmix_wait_ticks, g_snesmix_round_ticks;

#ifdef N64_YMIX_LOG
#define YLOG(...) do { if (s_ylog < 400) { s_ylog++; debugf(__VA_ARGS__); } } while (0)
static int s_ylog;
#else
#define YLOG(...) ((void)0)
#endif
/* SNESMIX_RING=1: the commands go through Red's command ring (three
 * entries in the RSP's data memory, ahead of the queue), and rounds are
 * handed over in runs so that the CPU never waits on it. 0: libdragon's
 * own high-priority queue, handed over the same way (the plain queue puts a
 * round behind the frame's display commands: measured, 9 ms a frame of
 * waiting in SMW). */
#ifndef SNESMIX_RING
#define SNESMIX_RING 0
#endif
#if SNESMIX_RING
#define RSP_IDLE() rspq_ring_wait()
static void cmd(unsigned k, uint32_t arg) {
  const uint32_t w[2] = {(s_id + ((uint32_t)k << 24)) | arg, 0};
  rspq_ring_write(w, 2);
}
#else
#define RSP_IDLE() rspq_highpri_sync()
static void cmd(unsigned k, uint32_t arg) {
  rspq_highpri_begin();
  rspq_write(s_id, k, arg, 0);
  rspq_highpri_end();
}
#endif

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
    RSP_IDLE();
    if (!red_dsp_done(seq)) g_red_dsp_done = seq;   /* (everything handed over has run) */
  }
  g_snesmix_wait_ticks += (uint32_t)get_ticks() - t0;
}

/* Hand the rounds queued to the RSP, if a command is free. */
static void kick(void) {
  while (s_runs_out && red_dsp_done(s_run_last[0])) { s_run_last[0] = s_run_last[1]; s_runs_out--; }
#if SNESMIX_RING
  while (s_sent != s_queued && s_runs_out < 2) {
#else
  /* (the queue takes any number: a run's last round is all that is kept) */
  if (s_runs_out == 2) { s_run_last[0] = s_run_last[1]; s_runs_out = 1; }
  while (s_sent != s_queued - s_held) {
    if (s_runs_out == 2) s_runs_out = 1;
#endif
    const uint32_t first = s_sent % kXSlots;
    uint32_t n = s_queued - s_held - s_sent;
    if (n > kXSlots - first) n = kXSlots - first;   /* (consecutive slots) */
    Slot *sl = &s_slot[first], *last = &s_slot[first + n - 1];
    sl->rnd[SNESMIX_R_COUNT] = (uint8_t)n;
    /* (the done message: the last round's output block carries it) */
    OPar *lo = (OPar *)(last->rnd + SNESMIX_R_SIZE + last->rnd[SNESMIX_R_VOICES] * SNESMIX_PARAMS_SIZE);
    lo->done = RED_MSG(RED_MSG_DSP_DONE, last->seq);
    data_cache_hit_writeback(sl->rnd, 16);
    data_cache_hit_writeback(&lo->done, 8);
    s_run_last[s_runs_out++] = last->seq;
    s_sent += n;
    g_snesmix_runs++;
    cmd(6, PhysicalAddr(sl->rnd));
  }
}
/* A sequence number for another overlay's command that posts a done
 * message (the voices, n64/rspvox/snesvox_x.c): every round queued goes to
 * the RSP first, so that done messages come in the order of their numbers
 * (the mailbox keeps only the latest). */
uint32_t ymix_x_seq_reserve(void) {
  kick();
  while (s_sent != s_queued - s_held) { wait_seq(s_slot[(s_sent - 1) % kXSlots].seq); kick(); }
  s_seq = (s_seq + 1) & 0xffffffu;
  return s_seq;
}
void ymix_x_wait_seq(uint32_t seq) { wait_seq(seq); }
uint32_t ymix_x_done(void) {
  kick();
  /* (a done message covers every round before its own) */
  while (s_done != s_sent && red_dsp_done(s_slot[s_done % kXSlots].seq)) s_done++;
  if (s_done != s_queued) kick();
  return s_done;
}
void ymix_x_wait(uint32_t rounds) {
  while ((int32_t)(rounds - ymix_x_done()) > 0) wait_seq(s_slot[(s_sent - 1) % kXSlots].seq);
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
  RSP_IDLE();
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
  s_queued = s_done = s_released = s_sent = 0; s_runs_out = 0;
}

void ymix_x_stop(DspMixVoice v[8], DspMixBus *bus) {
  YLOG("[ymix] stop: queued %lu done %lu\n", (unsigned long)s_queued, (unsigned long)s_done);
  RSP_IDLE();
  data_cache_hit_writeback_invalidate(s_st, sizeof s_st);
  cmd(5, PhysicalAddr(s_st));
  RSP_IDLE();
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

/* A store to sound RAM made for the S-DSP: through the cache, then the
 * line to memory and out of the cache (the CPU may have fetched the line
 * again since it was diverted; the RSP and an uncached read see memory). */
static void aram_store(uint16_t adr, uint8_t val) {
  s_aram[adr] = val;
  data_cache_hit_writeback_invalidate(s_aram + (adr & ~15u), 16);
}
void ymix_x_poke(uint16_t adr, uint8_t val) { aram_store(adr, val); }
static void pokes(const YmixRound *r, int from, int to) {
  for (int i = from; i < to; i++) aram_store(r->poke[i].adr, r->poke[i].val);
}
uint32_t ymix_x_ticks(void) { return (uint32_t)get_ticks(); }
static inline void split(int32_t m, int shift, int16_t *lo, int16_t *hi) {
  const int32_t x = m * (1 << shift);
  *lo = (int16_t)(x & 0xffff); *hi = (int16_t)(x >> 16);
}

/* A round's output block, and its ring's lines and its output out of the
 * CPU's cache (the RSP writes them). */
static void out_block(const YmixRound *r, Slot *sl, OPar *p) {
  const DspMixOutCmd *o = &r->out;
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
  if (o->delay >= kDspMixRound) {   /* (a ring in use: its lines to RDRAM and out of the cache) */
    const uint32_t l0 = a0 & ~15u, e0 = (a0 + 4 * n0 + 15) & ~15u;
    data_cache_hit_writeback_invalidate(s_aram + l0, e0 - l0);
    if (n1) data_cache_hit_writeback_invalidate(s_aram + (a1 & ~15u), (4 * n1 + 15 + (a1 & 15u)) & ~15u);
  }
  data_cache_hit_writeback_invalidate(sl->out, sizeof sl->out);
}

void ymix_x_round(const YmixRound *r) {
  const uint32_t t_in = get_ticks();
  const uint64_t w_in = g_snesmix_wait_ticks;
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
  VPar *const vp = (VPar *)(sl->rnd + SNESMIX_R_SIZE);
  for (int k = 0; k < r->ncmd; k++) {
    const YmixCmd *c = &r->cmd[k];
    VPar *p = &vp[k];
    p->state = PhysicalAddr(s_vstate[c->voice]);
    p->blk0 = p->blk1 = PhysicalAddr(sl->blocks) + 9u * c->blk;
    p->n0 = c->nblocks; p->n1 = 0; p->from = c->from; p->to = c->to;
    p->pos = c->pos; p->step = c->step; p->dg = c->dg; p->g0 = c->g0;
    p->flags = (uint8_t)((c->key_on ? SNESMIX_F_KEYON : 0) | (c->echo ? SNESMIX_F_ECHO : 0) | (c->noise ? SNESMIX_F_NOISE : 0));
    p->pad = 0;
    split(c->vol_l, 10, &p->vol[0], &p->vol[1]);
    split(c->vol_r, 10, &p->vol[2], &p->vol[3]);
  }
  OPar *p = (OPar *)&vp[r->ncmd];
  out_block(r, sl, p);
  s_seq = (s_seq + 1) & 0xffffffu;
  sl->seq = s_seq;
  p->done = 0; p->pad2 = 0;          /* (kick sets it in a run's last round) */
  memset(sl->rnd, 0, SNESMIX_R_SIZE);
  sl->rnd[SNESMIX_R_VOICES] = r->ncmd; sl->rnd[SNESMIX_R_NOISE] = r->noise; sl->rnd[SNESMIX_R_COUNT] = 1;
  { const uint32_t arg = (uint32_t)dsp_mix_noise_period(r->flg) | (uint32_t)r->len << 16;
    memcpy(sl->rnd + SNESMIX_R_NOISE_ARG, &arg, 4); }
  data_cache_hit_writeback(sl->rnd, SNESMIX_R_SIZE + r->ncmd * SNESMIX_PARAMS_SIZE + SNESMIX_OUT_SIZE);
  if (r->nblk) data_cache_hit_writeback(sl->blocks, 9u * r->nblk);
  s_queued++;
  if (r->npoke > r->npoke_before) {
    g_snesmix_poke_waits++;
    ymix_x_wait(s_queued);
    pokes(r, r->npoke_before, r->npoke);
  }
  g_snesmix_round_ticks += (uint32_t)get_ticks() - t_in - (g_snesmix_wait_ticks - w_in);
}

#if SNESRECOMP_YELLOW_VOX
/* ---- Rounds whose voice blocks the RSP makes (dsp_yellow_mix.h) -------- */
#include "snesvoxcmd_layout.h"
static inline void put32be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
_Static_assert(offsetof(Slot, blocks) == SNESMIX_POKES, "the stores' place in a slot");
uint32_t g_snesmix_conv_pokes;

uint32_t ymix_x_conv_round(const YmixRound *r, uint8_t *info) {
  while (s_queued - s_released == kXSlots) {
    g_snesmix_slot_waits++;
    ymix_x_wait(s_released + 1);
    ymix_reap();
  }
  Slot *sl = &s_slot[s_queued % kXSlots];
  OPar *p = (OPar *)(info + SNESVOXCMD_I_OUT);
  out_block(r, sl, p);
  s_seq = (s_seq + 1) & 0xffffffu;
  sl->seq = s_seq;
  p->done = 0; p->pad2 = 0;
  put32be(info + SNESVOXCMD_I_NOISEARG, (uint32_t)dsp_mix_noise_period(r->flg) | (uint32_t)r->len << 16);
  info[SNESVOXCMD_I_COUNT] = 1;
  info[SNESVOXCMD_I_POKEB] = r->npoke;
  /* The SPC's stores into the ring with the round: the mixer applies them
   * (those before the round first). Its lines are out of the CPU's cache
   * (apu.c diverts such stores and drops the line). */
  if (r->npoke) {
    uint8_t *pk = sl->blocks;
    memset(pk, 0, 8);
    pk[0] = r->npoke_before;
    for (int i = 0; i < r->npoke; i++) {
      uint8_t *e = pk + 8 + 8 * i;
      put32be(e, PhysicalAddr(s_aram) + (r->poke[i].adr & ~7u));
      e[4] = (uint8_t)(r->poke[i].adr & 7); e[5] = r->poke[i].val; e[6] = e[7] = 0;
    }
    data_cache_hit_writeback(pk, 8 + 8u * r->npoke);
    g_snesmix_conv_pokes += r->npoke;
  }
  s_held_info[s_held++] = info;
  s_queued++;
  return PhysicalAddr(sl->rnd);
}

/* The held rounds' counts and done messages, into their blocks (before
 * the converter reads them). */
void ymix_x_conv_close(void) {
  uint32_t k = s_queued - s_held, i = 0;
  while (i < s_held) {
    const uint32_t first = k % kXSlots;
    uint32_t n = s_held - i;
    if (n > kXSlots - first) n = kXSlots - first;
    s_held_info[i][SNESVOXCMD_I_COUNT] = (uint8_t)n;
    const Slot *last = &s_slot[first + n - 1];
    put32be(s_held_info[i + n - 1] + SNESVOXCMD_I_OUT + SNESMIX_O_DONE, RED_MSG(RED_MSG_DSP_DONE, last->seq));
    i += n; k += n;
  }
}

/* The held rounds to the RSP (after the converter's command). */
void ymix_x_conv_end(void) {
  while (s_held) {
    const uint32_t first = s_sent % kXSlots;
    uint32_t n = s_held;
    if (n > kXSlots - first) n = kXSlots - first;
    if (s_runs_out == 2) { s_run_last[0] = s_run_last[1]; s_runs_out = 1; }
    s_run_last[s_runs_out++] = s_slot[first + n - 1].seq;
    s_sent += n; s_held -= n;
    g_snesmix_runs++;
    cmd(6, PhysicalAddr(s_slot[first].rnd));
  }
}
void ymix_x_vstates(uint32_t out[8]) { for (int c = 0; c < 8; c++) out[c] = PhysicalAddr(s_vstate[c]); }
#endif

#endif
