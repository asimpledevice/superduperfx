/* The voices on the RSP: the executor behind dsp_yellow_mix.c's runs
 * (dsp_yellow_mix.h yvox_x_*; docs/n64/YELLOW_MIXER.md, "Integration").
 * A run is one command of rsp_snesvox.S on libdragon's high-priority
 * queue, in the mixer's order (its done message takes the next of the
 * mixer's sequence numbers: snesmix_rsp.c ymix_x_seq_reserve).
 *
 * Sound RAM: the microcode reads it from memory while the CPU goes on
 * storing into it. Every store is in the ledger (apu.c), written with its
 * page's newest entry before the store can reach memory, and the
 * microcode reads those after the bytes. What it must see are the stores
 * made before the run: their lines go to memory before the run is posted
 * (the ledger says which), with bytes 0-15 again after $FFFF. */
#include <libdragon.h>
#include <string.h>

#include "../src/red.h"
#include "apu_dsp_batch.h"
#include "dsp_yellow_mix.h"
#include "snesvox_rsp_layout.h"
#include "snesvox_state.h"
#include "snesvox_ops.h"

#if SNESRECOMP_YELLOW_VOX

_Static_assert(SNESVOX_ROUND == kDspMixRound, "the voices' rounds are the mixer's");
_Static_assert(kYvoxRunRounds <= SNESVOX_MAX_ROUNDS, "a run's rounds");

DEFINE_RSP_UCODE(rsp_snesvox);
DEFINE_RSP_UCODE(rsp_snesvoxcmd);

uint32_t ymix_x_seq_reserve(void);
void ymix_x_wait_seq(uint32_t seq);

enum { kOps = 1024 };   /* (a run: 16 rounds of 8 voices, a few operations each) */
static VState s_st __attribute__((aligned(16)));
static VParams s_par[kYvoxSlots] __attribute__((aligned(16)));
static uint16_t s_ridx[kYvoxSlots][8 * SNESVOX_RIDX_STRIDE] __attribute__((aligned(16)));
static SnesVoxOp s_ops[kYvoxSlots][kOps] __attribute__((aligned(16)));
static uint8_t s_out[kYvoxSlots][kYvoxRunRounds * 8 * SNESVOX_REC_STRIDE] __attribute__((aligned(16)));
static uint32_t s_seq[kYvoxSlots];
static uint8_t s_nr[kYvoxSlots];
static uint8_t *s_aram;
static uint32_t s_id, s_cid;
/* The converter's input, a run's rounds a slot, and its argument. */
static uint8_t s_info[kYvoxSlots][kYvoxRunRounds][SNESVOXCMD_INFO_SIZE] __attribute__((aligned(16)));
static uint32_t s_slots[kYvoxSlots][16] __attribute__((aligned(16)));
static uint32_t s_vst[8] __attribute__((aligned(16)));
static struct { uint32_t rec, slots, vstate, rounds; uint16_t nr, pad; uint32_t pad2[3]; } s_cp[kYvoxSlots] __attribute__((aligned(16)));
uint64_t g_yvox_convert_ticks;
static bool s_registered;
uint32_t g_yvox_ops_over, g_yvox_lines, g_yvox_waits;
uint64_t g_yvox_wait_ticks, g_yvox_submit_ticks;
#ifdef N64_YVOX_LOG
static int s_vlog;
#define VLOG(...) do { if (s_vlog < 4000) { s_vlog++; debugf("%lu ", (unsigned long)(get_ticks() / 46875)); debugf(__VA_ARGS__); } } while (0)
#else
#define VLOG(...) ((void)0)
#endif

/* Sound RAM's stores since the last run, to memory (and its first 16 bytes
 * again after its end). */
static void aram_out(void) {
  for (int w = 0; w < 128; w++) {
    uint32_t bits = g_apu_vox_dirty[w];
    if (!bits) continue;
    g_apu_vox_dirty[w] = 0;
    while (bits) {
      const int b = __builtin_ctz(bits);
      bits &= bits - 1;
      data_cache_hit_writeback(s_aram + ((uint32_t)w << 9) + ((uint32_t)b << 4), 16);
      g_yvox_lines++;
    }
  }
  memcpy(s_aram + 0x10000, s_aram, 16);
  data_cache_hit_writeback(s_aram + 0x10000, 16);
}

void yvox_x_start(const DvState *st, const uint8_t *aram) {
  if (!s_registered) {
    s_id = rspq_overlay_register(&rsp_snesvox);
    s_cid = rspq_overlay_register(&rsp_snesvoxcmd);
    s_registered = true;
  }
  ymix_x_vstates(s_vst);
  data_cache_hit_writeback(s_vst, sizeof s_vst);
  VLOG("[yvox] start: overlay %08lx\n", (unsigned long)s_id);
#ifdef N64_YVOX_PROF_HANG
  { extern void n64_platform_profile_start(unsigned); static bool once; if (!once) { once = true; n64_platform_profile_start(2000); } }
#endif
  rspq_highpri_sync();
  VLOG("[yvox] start: idle\n");
  s_aram = (uint8_t *)aram;
  snesvox_pack(st, &s_st);
  data_cache_hit_writeback_invalidate(&s_st, sizeof s_st);
  data_cache_hit_writeback_invalidate(s_out, sizeof s_out);
  data_cache_hit_writeback(s_aram, 0x10000);
  memset(g_apu_vox_dirty, 0, sizeof g_apu_vox_dirty);
  memcpy(s_aram + 0x10000, s_aram, 16);
  data_cache_hit_writeback(s_aram + 0x10000, 16);
  memset(s_nr, 0, sizeof s_nr);
}

void yvox_x_submit(int slot, const YvoxRun *r) {
  const uint32_t t0 = (uint32_t)get_ticks();
  /* The operations, voice by voice, round by round. */
  static SnesVoxOp per[8][SNESVOX_MAX_OPS];
  static int cnt[8];
  static uint16_t vstart[kYvoxRunRounds][8], vcount[kYvoxRunRounds][8];
  SnesVoxOp *ops = s_ops[slot];
  uint16_t *ridx = s_ridx[slot];
  /* First the counts, then place voice-major: two passes over the writes. */
  uint32_t total[8] = {0};
  for (int q = 0; q < r->nr; q++) {
    snesvox_ops(&r->w[r->widx[q]], r->widx[q + 1] - r->widx[q], per, cnt);
    for (int i = 0; i < 8; i++) { vcount[q][i] = (uint16_t)cnt[i]; total[i] += (uint32_t)cnt[i]; }
  }
  uint32_t at = 0;
  for (int i = 0; i < 8; i++) {
    uint32_t a = at;
    for (int q = 0; q < r->nr; q++) { vstart[q][i] = (uint16_t)a; a += vcount[q][i]; }
    at += total[i];
  }
  if (at > kOps) {   /* (too many: the run goes without its writes' operations past the room) */
    g_yvox_ops_over++;
  }
  for (int q = 0; q < r->nr; q++) {
    snesvox_ops(&r->w[r->widx[q]], r->widx[q + 1] - r->widx[q], per, cnt);
    for (int i = 0; i < 8; i++)
      for (int k = 0; k < cnt[i]; k++)
        if (vstart[q][i] + k < kOps) ops[vstart[q][i] + k] = per[i][k];
  }
  for (int i = 0; i < 8; i++) {
    for (int q = 0; q < r->nr; q++) ridx[i * SNESVOX_RIDX_STRIDE + q] = (uint16_t)(vstart[q][i] < kOps ? vstart[q][i] : kOps);
    const uint32_t end = r->nr ? vstart[r->nr - 1][i] + vcount[r->nr - 1][i] : 0;
    ridx[i * SNESVOX_RIDX_STRIDE + r->nr] = (uint16_t)(end < kOps ? end : kOps);
  }
  aram_out();
  VParams *p = &s_par[slot];
  p->state = PhysicalAddr(&s_st); p->aram = PhysicalAddr(s_aram);
  p->led = PhysicalAddr(g_apu_ledger); p->lhead = g_apu_ledger_head; p->lmask = APU_LEDGER_LEN - 1;
  p->newest = PhysicalAddr(g_apu_ledger_line);
  p->ops = PhysicalAddr(ops); p->ridx = PhysicalAddr(ridx); p->out = PhysicalAddr(s_out[slot]);
  p->s0 = r->s0; p->nrounds = (uint16_t)r->nr; p->lastn = r->len[r->nr - 1];
  s_seq[slot] = ymix_x_seq_reserve();
  p->done = RED_MSG(RED_MSG_DSP_DONE, s_seq[slot]);
  s_nr[slot] = (uint8_t)r->nr;
  data_cache_hit_writeback(p, sizeof *p);
  data_cache_hit_writeback(ridx, sizeof s_ridx[0]);
  data_cache_hit_writeback(ops, sizeof(SnesVoxOp) * (at < kOps ? at : kOps) + 16);
  VLOG("[yvox] run slot %d: s0 %lu, %d rounds, %lu ops, seq %lu\n", slot, (unsigned long)r->s0, r->nr, (unsigned long)at, (unsigned long)s_seq[slot]);
  rspq_highpri_begin();
  rspq_write(s_id, 0, PhysicalAddr(p), 0);
  rspq_highpri_end();
  g_yvox_submit_ticks += (uint32_t)get_ticks() - t0;
#ifdef N64_YVOX_SYNC
  { const uint32_t w0 = (uint32_t)get_ticks();
    while (!red_dsp_done(s_seq[slot]) && (uint32_t)get_ticks() - w0 < TICKS_FROM_MS(100)) {}
    VLOG("[yvox] run %lu %s\n", (unsigned long)s_seq[slot], red_dsp_done(s_seq[slot]) ? "done" : "NOT DONE in 100 ms");
    if (!red_dsp_done(s_seq[slot])) {
      const VParams *q = UncachedAddr(p);
      debugf("[yvox] params: s0 %lu nrounds %u lastn %u lhead %lu ops %lu\n", (unsigned long)q->s0, q->nrounds, q->lastn, (unsigned long)q->lhead, (unsigned long)at);
      for (int i = 0; i < 8; i++) { const VVoice *v = &((const VState *)UncachedAddr(&s_st))->v[i];
        debugf("  v%d pitch %04x ctr %04x off %04x gain %u st %u flags %02x srcn %u pf %u\n", i, v->pitch, v->counter, v->offset, v->gain, v->state, v->flags, v->srcn, v->prev_flags); }
      for (int q2 = 0; q2 < r->nr; q2++) debugf("  round %d len %u writes %u\n", q2, r->len[q2], r->widx[q2 + 1] - r->widx[q2]);
    }
  }
#endif
}

bool yvox_x_done(int slot) { return red_dsp_done(s_seq[slot]); }
void yvox_x_wait(int slot) {
  if (red_dsp_done(s_seq[slot])) return;
  const uint32_t t0 = (uint32_t)get_ticks();
  g_yvox_waits++;
  VLOG("[yvox] wait slot %d seq %lu (done %lu)\n", slot, (unsigned long)s_seq[slot], (unsigned long)g_red_dsp_done);
  ymix_x_wait_seq(s_seq[slot]);
  VLOG("[yvox] waited: done %lu\n", (unsigned long)g_red_dsp_done);
  g_yvox_wait_ticks += (uint32_t)get_ticks() - t0;
}
void yvox_x_round(int slot, int q, DspFeVoiceRound out[8]) {
  const uint8_t *base = (const uint8_t *)UncachedAddr(s_out[slot]);
  static uint64_t rec[SNESVOX_REC_STRIDE / 8];
  for (int i = 0; i < 8; i++) {
    /* (out of memory in double words, as far as it is used: uncached byte
     * reads would cost a memory access each) */
    const uint64_t *src = (const uint64_t *)(base + (size_t)(q * 8 + i) * SNESVOX_REC_STRIDE);
    rec[0] = src[0];
    const unsigned ncopy = ((const uint8_t *)rec)[SNESVOX_R_NCOPY];
    const unsigned len = SNESVOX_R_COPY + SNESVOX_COPY_SIZE * (ncopy < SNESVOX_MAX_COPY ? ncopy : SNESVOX_MAX_COPY);
    for (unsigned k = 1; k < (len + 7) / 8; k++) rec[k] = src[k];
    snesvox_record((const uint8_t *)rec, &out[i]);
  }
#ifdef N64_YVOX_LOG
  for (int i = 0; i < 8; i++)
    if (out[i].nseg != 1 || out[i].seg[0].nblocks || out[i].over || out[i].seg[0].g0 || out[i].seg[0].g1)
      VLOG("[yvox] round %d v%d: at %04x nseg %u over %d nb %u kon %d [%u,%u) u %lu..%lu g %u..%u\n", q, i, out[i].seg[0].blocks[0], out[i].nseg, out[i].over,
           out[i].seg[0].nblocks, out[i].seg[0].key_on, out[i].seg[0].from, out[i].seg[0].to, (unsigned long)out[i].seg[0].u0,
           (unsigned long)out[i].seg[0].u_end, out[i].seg[0].g0, out[i].seg[0].g1);
#endif
}
void yvox_x_state(DvState *st) {   /* (every run done: the caller waited) */
  VLOG("[yvox] state\n");
  snesvox_unpack((const VState *)UncachedAddr(&s_st), st);
}

uint8_t *yvox_x_info(int slot, int q) { return s_info[slot][q]; }
uint32_t *yvox_x_slot(int slot, int q) { return &s_slots[slot][q]; }
/* The run's records into the mixer's rounds, on the RSP (after its voices
 * command, before the mixer's). */
void yvox_x_convert(int slot, int nr) {
  const uint32_t t0 = (uint32_t)get_ticks();
  s_cp[slot].rec = PhysicalAddr(s_out[slot]); s_cp[slot].slots = PhysicalAddr(s_slots[slot]);
  s_cp[slot].vstate = PhysicalAddr(s_vst); s_cp[slot].rounds = PhysicalAddr(s_info[slot]);
  s_cp[slot].nr = (uint16_t)nr;
  data_cache_hit_writeback(s_info[slot], (uint32_t)nr * SNESVOXCMD_INFO_SIZE);
  data_cache_hit_writeback(s_slots[slot], sizeof s_slots[0]);
  data_cache_hit_writeback(&s_cp[slot], sizeof s_cp[0]);
  rspq_highpri_begin();
  rspq_write(s_cid, 0, PhysicalAddr(&s_cp[slot]), 0);
  rspq_highpri_end();
  g_yvox_convert_ticks += (uint32_t)get_ticks() - t0;
}

#endif
