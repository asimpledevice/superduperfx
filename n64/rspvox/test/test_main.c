/* The voices microcode (rsp_snesvox.S) against its C model
 * (runner/src/snes/dsp_voices.c): random runs of rounds (voice states,
 * register writes, sound RAM, ledger entries) through both; every record
 * and the state after each run must be equal. Then its time on rounds
 * like a game's. Reports over the debug log. */
#include <libdragon.h>
#include <malloc.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "dsp_voices.h"
#include "snesvox_ops.h"
#include "snesvox_rsp_layout.h"
#include "snesvox_state.h"
#include "snesvoxcmd_ref.h"

DEFINE_RSP_UCODE(rsp_snesvox);
DEFINE_RSP_UCODE(rsp_snesvoxcmd);

#ifndef RSPVOX_TESTS
#define RSPVOX_TESTS 400
#endif

static const int kRV[32] = {0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
                            64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1};
const int *dsp_rate_values(void) { return kRV; }

static uint32_t s_rng = 0x51D3A7u;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }

#define pack snesvox_pack

/* A random state, sound RAM, run. */
static uint8_t *s_aram;                 /* 64 KB and its bytes 0-15 again */
static void random_aram(void) {
  for (int i = 0; i < 0x10000; i++) s_aram[i] = (uint8_t)rnd();
  /* samples at $2000-$7fff: blocks whose headers end or loop now and then;
   * directory at $1000: 16 entries into them */
  for (uint32_t a = 0x2000; a < 0x8000; a += 9) {
    const uint32_t r = rnd() % 16;
    s_aram[a] = (uint8_t)((rnd() % 13) << 4 | (rnd() % 4) << 2 | (r == 0 ? 1 : r == 1 ? 3 : 0));
  }
  for (int e = 0; e < 16; e++) {
    const uint16_t st = (uint16_t)(0x2000 + 9 * (rnd() % 2600)), lp = (uint16_t)(0x2000 + 9 * (rnd() % 2600));
    s_aram[0x1000 + 4 * e] = (uint8_t)st; s_aram[0x1001 + 4 * e] = (uint8_t)(st >> 8);
    s_aram[0x1002 + 4 * e] = (uint8_t)lp; s_aram[0x1003 + 4 * e] = (uint8_t)(lp >> 8);
  }
  memcpy(s_aram + 0x10000, s_aram, 16);
}
static void random_state(DvState *st) {
  memset(st, 0, sizeof *st);
  for (int i = 0; i < 8; i++) {
    DvVoice *v = &st->v[i];
    v->pitch = (uint16_t)(rnd() % 8 == 0 ? 0 : rnd() % 4 ? 0x400 + rnd() % 0x1800 : rnd() & 0x3fff);
    v->counter = (uint16_t)rnd();
    v->offset = (uint16_t)(rnd() % 32 ? 0x2000 + 9 * (rnd() % 2600) : rnd());   /* (some in page 0 and anywhere) */
    v->gain = (uint16_t)(rnd() % 0x800);
    for (int k = 0; k < 4; k++) v->rates[k] = (uint16_t)kRV[rnd() % 32];
    v->rate_counter = (uint16_t)(rnd() % 2048);
    v->sustain = (uint16_t)((rnd() % 8 + 1) * 0x100);
    v->gain_value = (uint16_t)((rnd() % 128) * 16);
    v->srcn = (uint8_t)(rnd() % 16);
    v->prev_flags = (uint8_t)(rnd() % 4);
    v->state = (uint8_t)(rnd() % 5);
    v->gain_mode = (uint8_t)(rnd() % 4);
    v->key_on = rnd() % 8 == 0; v->key_off = rnd() % 8 == 0;
    v->use_gain = rnd() & 1; v->direct_gain = rnd() & 1;
    v->pmod = i > 0 && rnd() % 32 == 0;
  }
  st->dir = 0x1000; st->endx = (uint8_t)rnd(); st->reset = rnd() % 32 == 0; st->odd = rnd() & 1;
  st->kon_next = (uint8_t)(rnd() % 8 == 0 ? rnd() : 0);
}
static DvWrite random_write(int n) {
  DvWrite w = {(uint8_t)(rnd() % (unsigned)n), 0, (uint8_t)rnd(), 0};
  const uint32_t r = rnd() % 16;
  const unsigned v = rnd() % 8;
  if (r < 8) w.reg = (uint8_t)(v << 4 | (2 + rnd() % 6));
  else if (r < 11) { w.reg = 0x4c; w.val = (uint8_t)(1u << v); }
  else if (r < 12) w.reg = 0x5c;
  else if (r < 13) w.reg = 0x7c;
  else if (r < 14) { w.reg = 0x5d; w.val = 0x10; }
  else if (r < 15) { w.reg = 0x6c; w.val = (uint8_t)(rnd() % 8 ? rnd() & 0x7f : rnd()); }
  else { w.reg = 0x2d; w.val = (uint8_t)(rnd() % 4 ? 0 : rnd()); }
  if ((w.reg & 0xf) == 3 && w.reg < 0x80) w.val &= 0x3f;
  return w;
}

enum { kMaxRounds = 8, kLed = 1024 };
static VParams s_par __attribute__((aligned(16)));
static VState s_st __attribute__((aligned(16)));
static uint16_t s_wridx[72];   /* the writes of each round, for the C model */
static DvWrite s_w[17 * 16];
/* For the RSP: each voice's operations, round by round (snesvox_ops). */
static uint16_t s_ridx[8 * SNESVOX_RIDX_STRIDE] __attribute__((aligned(16)));
static SnesVoxOp s_ops[8 * 17 * SNESVOX_MAX_OPS] __attribute__((aligned(16)));
static bool make_ops(int nr) {
  static SnesVoxOp per[17][8][SNESVOX_MAX_OPS];
  static int cnt[17][8];
  for (int r = 0; r < nr; r++)
    if (snesvox_ops(&s_w[s_wridx[r]], s_wridx[r + 1] - s_wridx[r], per[r], cnt[r])) return false;
  int k = 0;
  for (int i = 0; i < 8; i++) {
    for (int r = 0; r < nr; r++) {
      s_ridx[i * SNESVOX_RIDX_STRIDE + r] = (uint16_t)k;
      for (int q = 0; q < cnt[r][i]; q++) s_ops[k++] = per[r][i][q];
    }
    s_ridx[i * SNESVOX_RIDX_STRIDE + nr] = (uint16_t)k;
  }
  data_cache_hit_writeback_invalidate(s_ridx, sizeof s_ridx);
  data_cache_hit_writeback_invalidate(s_ops, sizeof s_ops);
  return true;
}
static uint8_t s_out[17 * 8 * SNESVOX_REC_STRIDE] __attribute__((aligned(16)));   /* (the timing runs are 17 rounds) */
static DvLedgerEntry s_led[kLed + 16] __attribute__((aligned(16)));   /* (the ring's first 16 entries again after it) */
static uint32_t s_newest[8192] __attribute__((aligned(16)));   /* (pairs by line: the newest entry's sample, the tail after it) */
static uint32_t s_id;

/* Stretch k of a record against the C model's: its fields, its blocks'
 * addresses (from *adr on), and their bytes: a copy's where the record has
 * one, else sound RAM's as it is now (which must then be what the chip
 * read: the page did not change after). */
static const char *same_seg(const DspFeSeg *a, const uint8_t *rec, int k, int *adr) {
  VSeg b;
  memcpy(&b, rec + SNESVOX_R_SEG + SNESVOX_S_SIZE * k, sizeof b);
  if (a->from != b.from || a->to != b.to || a->key_on != b.key_on || a->nblocks != b.nblocks || a->u0 != b.u0 ||
      a->u_end != b.u_end || a->g0 != b.g0 || a->g1 != b.g1) return "a stretch";
  const int nadr = rec[SNESVOX_R_NADR], ncopy = rec[SNESVOX_R_NCOPY];
  const uint8_t *copies = rec + SNESVOX_R_COPY;
  for (int q = 0; q < a->nblocks && q < SNESVOX_BLOCKS; q++, (*adr)++) {
    if (*adr >= nadr) return "the addresses";
    const uint16_t at = (uint16_t)(rec[SNESVOX_R_ADR + 2 * *adr] << 8 | rec[SNESVOX_R_ADR + 2 * *adr + 1]);
    if (at != a->blocks[q]) return "a block's address";
    const uint8_t *bytes = NULL;
    if (*adr < ncopy) bytes = copies + SNESVOX_COPY_SIZE * *adr;
    uint8_t now[9];
    for (int x = 0; x < 9; x++) now[x] = s_aram[(uint16_t)(at + x)];
    if (memcmp(bytes ? bytes : now, a->data[q], 9)) return bytes ? "a block's copy" : "a block not copied whose page changed";
  }
  return NULL;
}

/* The converter (rsp_snesvoxcmd.S) on a run's records (s_out), against
 * its C reference: random registers, header fields and output blocks. */
static uint32_t s_cid;
static uint32_t s_conv_rounds, s_conv_fails, s_conv_cmds;
static uint8_t s_info[16][SNESVOXCMD_INFO_SIZE] __attribute__((aligned(16)));
static uint8_t s_slotbuf[16][1120] __attribute__((aligned(16)));
static uint32_t s_slots[16] __attribute__((aligned(16))), s_vst[8] __attribute__((aligned(16)));
static struct { uint32_t rec, slots, vstate, rounds; uint16_t nr, pad; uint32_t pad2[3]; } s_cp __attribute__((aligned(16)));
static void conv_test(int t, int nr) {
  for (int q = 0; q < nr; q++) {
    for (int k = 0; k < SNESVOXCMD_INFO_SIZE; k++) s_info[q][k] = (uint8_t)rnd();
    s_slots[q] = PhysicalAddr(s_slotbuf[q]);
  }
  for (int i = 0; i < 8; i++) s_vst[i] = rnd();
  memset(s_slotbuf, 0xee, sizeof s_slotbuf);
  data_cache_hit_writeback_invalidate(s_slotbuf, sizeof s_slotbuf);
  s_cp.rec = PhysicalAddr(s_out); s_cp.slots = PhysicalAddr(s_slots); s_cp.vstate = PhysicalAddr(s_vst);
  s_cp.rounds = PhysicalAddr(s_info); s_cp.nr = (uint16_t)nr;
  data_cache_hit_writeback(s_info, sizeof s_info); data_cache_hit_writeback(s_slots, sizeof s_slots);
  data_cache_hit_writeback(s_vst, sizeof s_vst); data_cache_hit_writeback(&s_cp, sizeof s_cp);
  rspq_write(s_cid, 0, PhysicalAddr(&s_cp), 0);
  rspq_wait();
  static uint8_t ref[1120];
  for (int q = 0; q < nr; q++) {
    const uint32_t off = (uint32_t)q * 8 * SNESVOX_REC_STRIDE;
    const uint32_t len = snesvoxcmd_ref((const uint8_t *)UncachedAddr(s_out) + off, PhysicalAddr(s_out) + off, s_vst, s_info[q], ref);
    const uint8_t *got = UncachedAddr(s_slotbuf[q]);
    s_conv_rounds++; s_conv_cmds += ref[SNESMIX_R_VOICES];
    if (memcmp(ref, got, len)) {
      if (s_conv_fails++ < 6) {
        unsigned o = 0; while (ref[o] == got[o]) o++;
        debugf("  converter: test %d round %d differs at byte %u of %lu (%u voice blocks): %02x, RSP %02x\n", t, q, o,
               (unsigned long)len, ref[SNESMIX_R_VOICES], ref[o], got[o]);
      }
    }
  }
}

int main(void) {
  debug_init_isviewer();
  rspq_init();
  s_id = rspq_overlay_register(&rsp_snesvox);
  s_cid = rspq_overlay_register(&rsp_snesvoxcmd);
  s_aram = memalign(16, 0x10000 + 32);
  int fails = 0;
  static DvState st, ref;
  static DspFeVoiceRound c[8];
  uint64_t rounds = 0, blocks = 0, kons = 0, led_used = 0, copies = 0;
  for (int t = 0; t < RSPVOX_TESTS; t++) {
    random_aram();
    random_state(&st);
    const int nr = 1 + (int)(rnd() % kMaxRounds), lastn = 1 + (int)(rnd() % SNESVOX_ROUND);
    const uint32_t s0 = rnd() & 0xffffff;
    /* writes, round by round, in order of sample */
    int nw = 0;
    for (int r = 0; r < nr; r++) {
      s_wridx[r] = (uint16_t)nw;
      const int n = r == nr - 1 ? lastn : SNESVOX_ROUND, k = (int)(rnd() % 9);
      DvWrite tmp[16];
      for (int q = 0; q < k; q++) tmp[q] = random_write(n);
      for (int a = 0; a < k; a++) for (int b = a + 1; b < k; b++) if (tmp[b].s < tmp[a].s) { DvWrite x = tmp[a]; tmp[a] = tmp[b]; tmp[b] = x; }
      for (int q = 0; q < k; q++) s_w[nw++] = tmp[q];
    }
    s_wridx[nr] = (uint16_t)nw;
    make_ops(nr);
    /* the ledger: stores into sound RAM during the run (sound RAM holds the newest) */
    memset(s_newest, 0, sizeof s_newest);
    int nl = 0;
    const bool led = rnd() % 4 != 0;
    if (led) {
      const uint32_t span = (uint32_t)(SNESVOX_ROUND * (nr - 1) + lastn);
      const int k = (int)(rnd() % 200);
      uint32_t when = s0;
      for (int q = 0; q < k && nl < kLed; q++) {
        when += rnd() % (span / 8 + 2);
        const uint16_t a = (uint16_t)(rnd() % 4 ? 0x1000 + rnd() % 0x7000 : rnd());
        s_led[nl].s = when; s_led[nl].adr = a; s_led[nl].old = s_aram[a]; s_led[nl].pad = 0;
        s_aram[a] = (uint8_t)rnd();
        s_newest[2 * (a >> 4)] = when; s_newest[2 * (a >> 4) + 1] = (uint32_t)nl + 1;
        nl++;
      }
      memcpy(s_aram + 0x10000, s_aram, 16);
    }
    led_used += (uint64_t)nl;
    /* the C model */
    ref = st;
    static DspFeVoiceRound cr[kMaxRounds][8];
    static uint8_t envx[kMaxRounds][8], endx[kMaxRounds];
    const DvMem m = {s_aram, nl ? s_led : NULL, 0, (uint32_t)nl, kLed - 1, s_newest};
    for (int r = 0; r < nr; r++) {
      const int n = r == nr - 1 ? lastn : SNESVOX_ROUND;
      dv_round(&ref, &m, s0 + (uint32_t)(SNESVOX_ROUND * r), &s_w[s_wridx[r]], s_wridx[r + 1] - s_wridx[r], n, cr[r]);
      for (int i = 0; i < 8; i++) envx[r][i] = dv_envx(&ref, i);
      endx[r] = dv_endx(&ref);
    }
    /* the RSP */
    pack(&st, &s_st);
    memset(&s_par, 0, sizeof s_par);
    s_par.state = PhysicalAddr(&s_st); s_par.aram = PhysicalAddr(s_aram);
    s_par.led = PhysicalAddr(s_led); s_par.lhead = 0; s_par.done = 0; s_par.lmask = kLed - 1;
    s_par.newest = PhysicalAddr(s_newest); s_par.ops = PhysicalAddr(s_ops); s_par.ridx = PhysicalAddr(s_ridx);
    s_par.out = PhysicalAddr(s_out); s_par.s0 = s0; s_par.nrounds = (uint16_t)nr; s_par.lastn = (uint16_t)lastn;
    data_cache_hit_writeback_invalidate(s_aram, 0x10000 + 32);
    data_cache_hit_writeback_invalidate(&s_par, sizeof s_par);
    data_cache_hit_writeback_invalidate(&s_st, sizeof s_st);
    data_cache_hit_writeback_invalidate(s_led, sizeof s_led);
    data_cache_hit_writeback_invalidate(s_newest, sizeof s_newest);
    data_cache_hit_writeback_invalidate(s_out, sizeof s_out);
    rspq_write(s_id, 0, PhysicalAddr(&s_par), 0);
    rspq_wait();
    /* compare */
    int bad = 0;
    const uint8_t *out = (const uint8_t *)UncachedAddr(s_out);
    for (int r = 0; r < nr && !bad; r++)
      for (int i = 0; i < 8 && !bad; i++) {
        const DspFeVoiceRound *a = &cr[r][i];
        const uint8_t *rec = out + SNESVOX_REC_STRIDE * (r * 8 + i);
        rounds++;
        blocks += a->seg[0].nblocks;
        kons += a->nseg > 1;
        copies += rec[SNESVOX_R_NCOPY];
        const char *what = NULL;
        if (a->nseg != rec[SNESVOX_R_NSEG] || a->over != rec[SNESVOX_R_OVER] || a->untracked != rec[SNESVOX_R_UNTRACKED]) what = "stretches";
        int adr = 0;
        for (int k = 0; k < a->nseg && !what; k++) what = same_seg(&a->seg[k], rec, k, &adr);
        if (!what && envx[r][i] != rec[SNESVOX_R_ENVX]) what = "ENVX";
        if (!what && ((endx[r] >> i) & 1) != rec[SNESVOX_R_ENDX]) what = "ENDX";
        if (!what && !a->over) {   /* (the executor's reading of the record: snesvox_record) */
          static DspFeVoiceRound got;
          snesvox_record(rec, &got);
          if (got.nseg != a->nseg || got.over || got.untracked != a->untracked) what = "the record as read";
          for (int k = 0; k < a->nseg && !what; k++) {
            const DspFeSeg *x = &a->seg[k], *y = &got.seg[k];
            if (x->from != y->from || x->to != y->to || x->key_on != y->key_on || x->nblocks != y->nblocks ||
                x->u0 != y->u0 || x->u_end != y->u_end || x->g0 != y->g0 || x->g1 != y->g1) what = "a stretch as read";
            for (int q = 0; q < x->nblocks && !what; q++)
              if (x->blocks[q] != y->blocks[q] || memcmp(x->data[q], y->data[q], 9)) what = "a block as read";
          }
        }
        if (what) {
          bad = 1;
          if (fails < 6) {
            debugf("  test %d, round %d of %d, voice %d: %s differs (nseg %d/%d", t, r, nr, i, what, a->nseg, rec[SNESVOX_R_NSEG]);
            for (int k = 0; k < a->nseg && k < rec[SNESVOX_R_NSEG]; k++) {
              VSeg b;
              memcpy(&b, rec + SNESVOX_R_SEG + SNESVOX_S_SIZE * k, sizeof b);
              debugf("; [%d,%d)/[%d,%d) kon %d/%d u %lu..%lu/%lu..%lu g %u..%u/%u..%u nb %d/%d", a->seg[k].from, a->seg[k].to,
                     b.from, b.to, a->seg[k].key_on, b.key_on, (unsigned long)a->seg[k].u0, (unsigned long)a->seg[k].u_end,
                     (unsigned long)b.u0, (unsigned long)b.u_end, a->seg[k].g0, a->seg[k].g1, b.g0, b.g1, a->seg[k].nblocks, b.nblocks);
            }
            debugf("; envx %u/%u endx %d/%d, over %d/%d)\n", envx[r][i], rec[SNESVOX_R_ENVX], (endx[r] >> i) & 1, rec[SNESVOX_R_ENDX],
                   a->over, rec[SNESVOX_R_OVER]);
          }
        }
      }
    if (!bad) {
      VState want;
      pack(&ref, &want);
      const VState *got = (const VState *)UncachedAddr(&s_st);
      /* (the microcode's own working copies of DIR and the reset bit) */
      memcpy((uint8_t *)&want + SNESVOX_G_LDIR, (const uint8_t *)got + SNESVOX_G_LDIR, 4);
      { /* (the executor's reading of the state: snesvox_unpack) */
        static DvState back;
        back = ref;
        memset(back.v, 0x55, sizeof back.v);
        snesvox_unpack(got, &back);
        bool same = back.dir == ref.dir && back.endx == ref.endx && back.odd == ref.odd;
        for (int i = 0; i < 8; i++) {
          const DvVoice *x = &ref.v[i], *y = &back.v[i];
#define F(f) same = same && x->f == y->f;
          F(pitch) F(counter) F(offset) F(gain) F(rate_counter) F(sustain) F(gain_value) F(rates[0]) F(rates[1])
          F(rates[2]) F(rates[3]) F(srcn) F(prev_flags) F(state) F(gain_mode) F(key_on) F(key_off) F(use_gain)
          F(direct_gain) F(pmod)
#undef F
        }
        if (!same) {
          bad = 1;
          if (fails < 6) debugf("  test %d: the state as read differs\n", t);
        }
      }
      if (memcmp(&want, got, sizeof want)) {
        bad = 1;
        if (fails < 6)
          for (unsigned o = 0; o < sizeof want; o++)
            if (((const uint8_t *)&want)[o] != ((const uint8_t *)got)[o]) {
              debugf("  test %d: the state after the run differs at byte %u (voice %u, field offset %u): %02x, RSP %02x\n", t, o, o / 32,
                     o % 32, ((const uint8_t *)&want)[o], ((const uint8_t *)got)[o]);
              break;
            }
      }
    }
    conv_test(t, nr);
    if (bad && fails++ < 6) debugf("FAIL test %d (%d rounds, %d writes, %d ledger entries)\n", t, nr, nw, nl);
  }
  /* Its time: runs of 17 rounds of 32 (about a frame), the ledger empty,
   * in five kinds, to tell the costs apart:
   *   0: one round, every voice at pitch 0 and silent (the run's own cost)
   *   1: 17 rounds, every voice at pitch 0 and silent (a voice-round's fixed cost)
   *   2: 17 rounds, pitches like music's, every voice released at 0 (+ stepping and blocks)
   *   3: as 2, 3 voices sounding in sustain (+ their envelopes), as SMW's rounds have
   *   4: as 2, all 8 sounding and a key on every 4 rounds */
  static const char *const kKind[5] = {"1 round, pitch 0, silent", "pitch 0, silent", "pitches, all released",
                                       "pitches, 3 sounding", "pitches, 8 sounding, key ons"};
  for (int w = 0; w < 5; w++) {
    random_aram();
    random_state(&st);
    for (int i = 0; i < 8; i++) {
      DvVoice *v = &st.v[i];
      v->pitch = w < 2 ? 0 : (uint16_t)(0x600 + rnd() % 0xc00); v->pmod = false; v->key_on = v->key_off = false;
      v->offset = (uint16_t)(0x2000 + 9 * (rnd() % 2600)); v->prev_flags = 0;
      const bool sounding = w == 4 || (w == 3 && i < 3);
      if (!sounding) { v->state = 4; v->gain = 0; }
      else { v->state = 2; v->gain = 0x500; v->use_gain = false; v->rates[2] = 1024; }
    }
    st.reset = false;
    const int nr = w == 0 ? 1 : 17;
    int nw = 0;
    for (int r = 0; r < nr; r++) {
      s_wridx[r] = (uint16_t)nw;
      if (w == 4 && r % 4 == 0) { s_w[nw].s = 4; s_w[nw].reg = 0x4c; s_w[nw].val = (uint8_t)(1u << (r % 8)); s_w[nw].pad = 0; nw++; }
    }
    s_wridx[nr] = (uint16_t)nw;
    make_ops(nr);
    pack(&st, &s_st);
    s_par.done = s_par.lhead = 0; s_par.nrounds = (uint16_t)nr; s_par.lastn = SNESVOX_ROUND;
    memset(s_newest, 0, sizeof s_newest);   /* (the ledger empty: no page changed) */
    data_cache_hit_writeback_invalidate(s_newest, sizeof s_newest);
    data_cache_hit_writeback_invalidate(s_aram, 0x10000 + 32);
    data_cache_hit_writeback_invalidate(&s_par, sizeof s_par);

    enum { kTimes = 30 };
    uint32_t total = 0;
#ifdef RSPVOX_PROF
    rspq_wait();
    uint32_t prof0[16];
    memcpy(prof0, UncachedAddr(s_out), sizeof prof0);
#endif
    for (int k = 0; k < kTimes; k++) {
      pack(&st, &s_st);
      data_cache_hit_writeback_invalidate(&s_st, sizeof s_st);
      rspq_wait();
      const uint32_t t0 = TICKS_READ();
      rspq_write(s_id, 0, PhysicalAddr(&s_par), 0);
      rspq_wait();
      total += TICKS_READ() - t0;
    }
    const uint32_t cyc = (uint32_t)((uint64_t)total * 4 / 3 / kTimes);   /* (RSP cycles: the CPU's ticks are 3/4 of the RSP's clock) */
    debugf("timing %d (%s): %lu RSP cycles a run, %lu a voice-round\n", w, kKind[w], (unsigned long)cyc,
           (unsigned long)(cyc / (8u * (unsigned)nr)));
#ifdef RSPVOX_PROF
    {
      /* RCP clocks a voice-round in each timed region (rsp_snesvox.S PSTART/PSTOP) */
      static const char *const kReg[16] = {"", "round setup", "", "event search", "Env_advance", "Vox_sample",
                                           "Vox_decode", "Vox_read", "", "window DMA", "", "", "record DMA"};
      const uint32_t *p1 = (const uint32_t *)UncachedAddr(s_out);
      for (int k = 0; k < 16; k++)
        if (kReg[k] && kReg[k][0])
          debugf("  prof %-13s %5lu\n", kReg[k], (unsigned long)(((p1[k] - prof0[k]) & 0xffffff) / (kTimes * 8u * (unsigned)nr)));
    }
#endif
  }
  debugf("RSPVOX_TEST %s: %d/%d runs equal to the C model (%llu voice-rounds, %llu blocks, %llu of them copied, %llu key ons, %llu ledger entries)\n",
         fails || s_conv_fails ? "FAIL" : "PASS", RSPVOX_TESTS - fails, RSPVOX_TESTS, (unsigned long long)rounds, (unsigned long long)blocks,
         (unsigned long long)copies, (unsigned long long)kons, (unsigned long long)led_used);
  debugf("RSPVOX_CONV %s: %lu/%lu rounds equal to the C reference (%lu voice blocks)\n", s_conv_fails ? "FAIL" : "PASS",
         (unsigned long)(s_conv_rounds - s_conv_fails), (unsigned long)s_conv_rounds, (unsigned long)s_conv_cmds);
  for (;;) {}
}
