/* Host tool: how close is the S-DSP as a mixer (runner/src/snes/dsp_mix.c,
 * docs/n64/YELLOW_MIXER.md) to the S-DSP itself (dsp.c) on a game's own
 * sound?
 *
 *   mix_check DIR [ROUND]
 *   mix_check --self [ROUND]    (no game: see self_test; tests/run_c_tests.sh)
 *
 * DIR holds one coverage run's port writes (pw.txt; SPCPW=DIR/pw.txt cov
 * ROM DIR 0 2 FRAMES, tools/n64/coverage). They are replayed into the
 * runner's APU with the real S-DSP in step. Beside it, for every round of
 * ROUND samples (default 32) and every voice, the mixer gets what the
 * front end would give it (taken here from the S-DSP's own state, which
 * the front end equals): the blocks the voice decodes in the round, where
 * it is at the round's start and end, its gains at the two ends, a key on
 * if there is one. The voice's left and right contributions from the
 * mixer are compared with the S-DSP's, and so is their sum before echo
 * and master volume, as the ratio of signal to difference.
 *
 * The same is done with each of the mixer's approximations taken out in
 * turn, to say what each costs (the envelope at every sample; the position
 * at every sample), and with BRR decoded eight samples a step, which the
 * mixer does not do by default.
 *
 * Everything in DIR derives from a ROM: keep it outside the repository. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../runner/src/snes/dsp.h"
#include "../../../runner/src/snes/dsp_mix.h"
#include "../../../runner/src/snes/dsp_frontend.h"
#include "../../../runner/src/snes/dsp_voices.h"
#include "../../../runner/src/audio_trace.h"

static void mix_hook(Dsp *d);
static void mix_write(Dsp *d, uint8_t adr, uint8_t val);
#define dsp_cycle(d) mix_hook(d)
#define dsp_write(d, a, v) mix_write(d, a, v)
#include "../../../runner/src/snes/apu.c"
#undef dsp_cycle
#undef dsp_write
uint64_t g_apu_timer0_total_ticks;
int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

enum { kMaxRound = 64, kVariants = 5, kFromFe = 4 };
static const char *const kVariantName[kVariants] = {
  "the mixer", "with BRR decoded eight samples a step", "with the envelope of every sample", "with the position of every sample",
  "the mixer, its rounds described by the front end"};
static int s_round = 32;

/* A stretch of a voice's samples in a round between key ons. */
typedef struct {
  int from, to;              /* samples [from, to) */
  bool reset;                /* starts at a key on: the window is cleared */
  uint32_t u0, u_end;        /* 1/4096 samples from the playing block's start: before `from`, after `to - 1` */
  uint16_t blocks[kDspMixMaxBlocks + 4]; int nblocks;
} Seg;
typedef struct {
  Seg seg[4]; int nseg;
  int32_t ref_l[kMaxRound], ref_r[kMaxRound];
  int g[kMaxRound], vl[kMaxRound], vr[kMaxRound];   /* the envelope after the sample's step; the volumes */
  uint32_t u[kMaxRound];                  /* the position the S-DSP interpolated at */
  bool noise[kMaxRound], on[kMaxRound];
  bool overflow;
} VoiceRound;
static VoiceRound s_vr[8];
static int s_j;                           /* the sample of the round */
static DspMixVoice s_mv[kVariants][8];
static uint64_t s_samples, s_rounds, s_dropped_rounds, s_noise_samples, s_kon, s_pmod_samples;
/* what the mixer would be asked to do: voice-rounds with a command (a voice whose envelope is not 0
 * throughout), the samples in them, the blocks they decode by filter */
static uint64_t s_cmd_rounds, s_cmd_samples, s_cmd_blocks[4];
/* sums for the ratios: [variant][voice or 8 for the sum of voices] */
static double s_sig[kVariants][9], s_err[kVariants][9];
static uint64_t s_worst_n[kVariants];
static double s_round_sig[kVariants], s_round_err[kVariants];
static uint64_t s_bad_rounds[kVariants][3];   /* rounds whose difference is above -40, -30, -20 dB of the signal */
static uint64_t s_loud_rounds;

/* The front end beside the S-DSP (variant kFromFe): it gets the same
 * register writes at the same samples, and describes each round itself
 * (dsp_fe_rounds); its description is turned into the mixer's commands
 * (dsp_mix_commands) and mixed. */
static DspFrontEnd s_fe;
static bool s_fe_on;
static const uint8_t *s_fe_aram;
static int32_t s_fe_l[8][kMaxRound], s_fe_r[8][kMaxRound];
static bool s_fe_drop;
static uint64_t s_fe_cmds, s_fe_split;
/* The whole output: the buses, the noise, the echo and the output command
 * (dsp_mix_output) against the S-DSP's own output samples. The mixer's echo
 * ring is its own copy of sound RAM: a slot it has not written yet is
 * taken as the S-DSP read it. */
static DspMixBus s_bus;
static bool s_bus_on;
static uint8_t s_ring[0x10000];
static uint8_t s_owned[0x10000 / 4];
static uint8_t s_ring_pre[kMaxRound][4];
static uint16_t s_ring_adr[kMaxRound];
static int16_t s_out[2 * kMaxRound], s_ref_out[2 * kMaxRound];
static double s_out_sig, s_out_err;
static uint64_t s_out_diff, s_ring_adr_bad, s_echo_rounds;
/* The voices a round at a time (dsp_voices.c) beside the front end, run
 * DV_LAG rounds behind it (default 17, about a frame), as the RSP will be,
 * reading sound RAM through the selective undo ledger
 * (docs/n64/YELLOW_MIXER.md, "Voices on the RSP"): before each sample,
 * every byte that changed in a watched page goes into the ledger with the
 * sample. The watched pages are published from the model's own state every
 * 17 rounds (dv_watch, for the samples until the next publication is
 * caught up with), and added at a key-on, source or directory write
 * (dv_watch_keyon). Each round the model describes must equal the front
 * end's. DV_PLANT=1: page 0 is never watched; 2: no page is (deliberate
 * errors, which Pitfall, and the self-test with DV_POKE, must show). */
static DvState s_dv;
enum { kDvQ = 128, kDvW = 512, kLed = 1 << 16 };
typedef struct {
  uint32_t first; int n, nw;
  DspFeVoiceRound fe[8];
  DvWrite w[kDvW];
  uint8_t endx, envx[8], untracked;
} DvQueued;
static DvQueued s_dvq[kDvQ];
static uint32_t s_dvq_head, s_dvq_tail;
static int s_dv_lag = 17, s_dv_plant;
static DvWrite s_dvw[kDvW];
static int s_ndvw;
static uint64_t s_dv_rounds, s_dv_bad, s_dv_bad_regs, s_dv_bad_loud;
static DvLedgerEntry s_led[kLed];
static uint32_t s_led_head, s_led_tail, s_led_max;
static uint32_t s_newest[8192];   /* (pairs by line: newest, tail after it) */
static uint8_t s_prev[0x10000];
static uint8_t s_watch[32], s_cpu_watch[2][32];
static uint64_t s_watch_pages, s_watch_pubs, s_led_entries;
static inline bool watched(unsigned p) { return (s_watch[p >> 3] >> (p & 7)) & 1; }
/* Stores since the last sample, in the watched pages: into the ledger as made before sample t. */
static void dv_capture(uint32_t t) {
  if (!s_fe_aram) return;
  for (unsigned p = 0; p < 256; p++) {
    if (!watched(p)) continue;
    const uint8_t *a = s_fe_aram + 256 * p;
    uint8_t *b = s_prev + 256 * p;
    if (!memcmp(a, b, 256)) continue;
    for (unsigned k = 0; k < 256; k++)
      if (a[k] != b[k]) {
        if (s_led_tail - s_led_head < kLed) {
          DvLedgerEntry *e = &s_led[s_led_tail++ & (kLed - 1)];
          e->s = t; e->adr = (uint16_t)(256 * p + k); e->old = b[k]; e->pad = 0;
          s_newest[2 * ((256 * p + k) >> 4)] = t; s_led_entries++;
        }
        b[k] = a[k];
      }
  }
  if (s_led_tail - s_led_head > s_led_max) s_led_max = s_led_tail - s_led_head;
}
static void dv_set_watch(const uint8_t pages[32]) {
  for (unsigned p = 0; p < 256; p++) {
    const bool now = (pages[p >> 3] >> (p & 7)) & 1;
    if (now && !watched(p)) memcpy(s_prev + 256 * p, s_fe_aram + 256 * p, 256);   /* (from here on) */
  }
  memcpy(s_watch, pages, 32);
  if (s_dv_plant == 1) s_watch[0] &= (uint8_t)~1u;
  if (s_dv_plant == 2) memset(s_watch, 0, 32);
}
static uint32_t dv_window(void) { return (uint32_t)(2 * s_dv_lag + 17 + 1) * (uint32_t)s_round; }
static void dv_publish(void) {
  uint8_t pages[32] = {0};
  dv_watch(&s_dv, s_fe_aram, dv_window(), pages);
  for (int k = 0; k < 32; k++) pages[k] |= s_cpu_watch[0][k] | s_cpu_watch[1][k];
  memcpy(s_cpu_watch[1], s_cpu_watch[0], 32); memset(s_cpu_watch[0], 0, 32);
  for (int k = 0; k < 32; k++) s_watch_pages += (uint64_t)__builtin_popcount(pages[k]);
  s_watch_pubs++;
  dv_set_watch(pages);
}
/* A write the CPU sees: a key on, a source or the directory may send a voice to pages not watched yet. */
static void dv_cpu_write(uint8_t adr, uint8_t val) {
  if (!s_fe_aram) return;
  uint8_t add[32] = {0};
  const uint8_t *reg = s_fe.reg;
  for (int i = 0; i < 8; i++) {
    const bool hit = (adr == 0x4c && ((val >> i) & 1)) || adr == 0x5d || adr == (uint8_t)(i << 4 | 4);
    if (!hit) continue;
    const uint16_t dir = (uint16_t)((adr == 0x5d ? val : reg[0x5d]) << 8);
    const uint8_t srcn = adr == (uint8_t)(i << 4 | 4) ? val : reg[i << 4 | 4];
    const uint16_t pitch = (uint16_t)((reg[i << 4 | 2] | reg[i << 4 | 3] << 8) & 0x3fff);
    dv_watch_keyon(s_fe_aram, dir, srcn, pitch, dv_window(), add);
  }
  uint8_t pages[32];
  for (int k = 0; k < 32; k++) { s_cpu_watch[0][k] |= add[k]; pages[k] = s_watch[k] | add[k]; }
  dv_set_watch(pages);
}
static void dv_run_one(void) {
  DvQueued *q = &s_dvq[s_dvq_head++ % kDvQ];
  static DspFeVoiceRound dv[8];
  const DvMem m = {s_fe_aram, s_led, s_led_head, s_led_tail, kLed - 1, s_newest};
  dv_round(&s_dv, &m, q->first, q->w, q->nw, q->n, dv);
  /* (entries the voices have passed are not needed again) */
  while (s_led_head != s_led_tail && (int32_t)(s_led[s_led_head & (kLed - 1)].s - (q->first + (uint32_t)q->n)) <= 0) s_led_head++;
  s_dv_rounds++;
  const DspFeVoiceRound *fe = q->fe;
  bool bad = false;
  for (int c = 0; c < 8 && !bad; c++) {
    const DspFeVoiceRound *a = &fe[c], *b = &dv[c];
    if (a->nseg != b->nseg || a->over != b->over || a->untracked != b->untracked || a->noise != b->noise || a->echo != b->echo ||
        a->vol_l != b->vol_l || a->vol_r != b->vol_r) bad = true;
    for (int k = 0; k < a->nseg && !bad; k++) {
      const DspFeSeg *x = &a->seg[k], *y = &b->seg[k];
      if (x->from != y->from || x->to != y->to || x->key_on != y->key_on || x->nblocks != y->nblocks || x->u0 != y->u0 ||
          x->u_end != y->u_end || x->g0 != y->g0 || x->g1 != y->g1) bad = true;
      for (int k2 = 0; k2 < x->nblocks && k2 < kDspFeRoundBlocks && !bad; k2++)
        if (x->blocks[k2] != y->blocks[k2] || memcmp(x->data[k2], y->data[k2], 9)) bad = true;
    }
    if (bad && s_dv_bad < 4)
      printf("voices model: round at sample %u, voice %d differs (blocks at %04x/%04x)\n", q->first, c,
             a->seg[0].nblocks ? a->seg[0].blocks[0] : 0, b->seg[0].nblocks ? b->seg[0].blocks[0] : 0);
  }
  if (bad) {
    s_dv_bad++;
    for (int c = 0; c < 8; c++) {
      bool loud = false;
      for (int k = 0; k < fe[c].nseg; k++) loud |= fe[c].seg[k].g0 || fe[c].seg[k].g1;
      if (loud) { s_dv_bad_loud++; break; }
    }
  }
  bool regs = q->endx != dv_endx(&s_dv);
  for (int c = 0; c < 8; c++) if (!(q->untracked >> c & 1) && q->envx[c] != dv_envx(&s_dv, c)) regs = true;
  if (regs) s_dv_bad_regs++;
  if (s_dv_rounds % 17 == 0) dv_publish();
}
static void dv_compare(uint32_t first, int n, const DspFeVoiceRound fe[8]) {
  DvQueued *q = &s_dvq[s_dvq_tail++ % kDvQ];
  q->first = first; q->n = n; q->nw = 0;
  memcpy(q->fe, fe, sizeof q->fe);
  for (int k = 0; k < s_ndvw; k++) if (s_dvw[k].pad) { q->w[q->nw] = s_dvw[k]; q->w[q->nw].pad = 0; q->nw++; }
  s_ndvw = 0;
  q->endx = dsp_fe_endx(&s_fe); q->untracked = s_fe.untracked;
  for (int c = 0; c < 8; c++) q->envx[c] = dsp_fe_envx(&s_fe, c);
  while (s_dvq_tail - s_dvq_head > (uint32_t)s_dv_lag) dv_run_one();
}

static void fe_round(void *ctx, uint32_t first, const DspFeVoiceRound round[8]) {
  dv_compare(first, (int)s_fe.round_len, round);
  static int16_t win[kDspMixWindow];
  (void)ctx; (void)first;
  memset(s_fe_l, 0, sizeof s_fe_l); memset(s_fe_r, 0, sizeof s_fe_r);
  s_fe_drop = false;
  static int16_t bus[4][kDspMixRoundMax], noise[kDspMixRoundMax];
  static int32_t nl[kMaxRound], nr[kMaxRound];
  if (!s_bus_on) { dsp_mix_bus_reset(&s_bus); s_bus_on = true; }
  memset(bus, 0, sizeof bus);
  dsp_mix_noise(&s_bus, s_fe.reg[0x6c], s_round, noise);
  for (int c = 0; c <= 8; c++) {
    if (c > 0) {   /* the voice before: into the buses (a noise voice from the mixer's own noise) */
      const bool nz = round[c - 1].noise;
      dsp_mix_add(bus, nz ? nl : s_fe_l[c - 1], nz ? nr : s_fe_r[c - 1], 0, s_round, round[c - 1].echo);
    }
    if (c == 8) break;
    memset(nl, 0, sizeof nl); memset(nr, 0, sizeof nr);
    const DspFeVoiceRound *r = &round[c];
    if (r->over || r->untracked) { s_fe_drop = true; continue; }
    for (int k = 0; k < r->nseg; k++) {
      DspMixCmd cmd[8];
      const int n = dsp_mix_commands(&r->seg[k], cmd, 8);
      if (n < 0) { s_fe_drop = true; break; }
      if (n > 1) s_fe_split++;
      for (int q = 0; q < n; q++) {
        uint16_t blocks[kDspMixMaxBlocks];
        for (int b = 0; b < cmd[q].n0; b++) blocks[b] = (uint16_t)(cmd[q].blk0 + 9 * b);
        for (int b = 0; b < cmd[q].n1; b++) blocks[cmd[q].n0 + b] = (uint16_t)(cmd[q].blk1 + 9 * b);
        if (cmd[q].key_on) dsp_mix_key_on(&s_mv[kFromFe][c]);
        dsp_mix_decode(&s_mv[kFromFe][c], s_fe_aram, blocks, cmd[q].n0 + cmd[q].n1, win, true);
        dsp_mix_voice(win, cmd[q].pos, cmd[q].step, cmd[q].from, cmd[q].to, cmd[q].g0, cmd[q].dg, r->vol_l, r->vol_r, s_fe_l[c], s_fe_r[c]);
        if (r->noise) dsp_mix_voice_noise(noise, cmd[q].from, cmd[q].to, cmd[q].g0, cmd[q].dg, r->vol_l, r->vol_r, nl, nr);
        dsp_mix_keep(&s_mv[kFromFe][c], win, cmd[q].n0 + cmd[q].n1);
        s_fe_cmds++;
      }
    }
  }
  DspMixOutCmd o;
  memset(&o, 0, sizeof o);
  const uint8_t *reg = s_fe.reg;
  o.n = (uint8_t)s_round;
  o.echo_writes = !(reg[0x6c] & 0x20); o.mute = (reg[0x6c] & 0x40) != 0;
  o.mvol_l = (int8_t)reg[0x0c]; o.mvol_r = (int8_t)reg[0x1c]; o.evol_l = (int8_t)reg[0x2c]; o.evol_r = (int8_t)reg[0x3c];
  o.feedback = (int8_t)reg[0x0d];
  for (int i = 0; i < 8; i++) o.fir[i] = (int8_t)reg[0x0f + 0x10 * i];
  o.esa = s_fe.esa; o.delay = s_fe.delay; o.index = s_fe.round_echo_index; o.remain = s_fe.round_echo_remain;
  uint32_t index = o.index, remain = o.remain;
  for (int j = 0; j < s_round; j++) {
    const uint16_t a = (uint16_t)(o.esa + index * 4);
    if (a != s_ring_adr[j]) s_ring_adr_bad++;
    if (!s_owned[a >> 2]) memcpy(s_ring + a, s_ring_pre[j], 4);
    if (o.echo_writes) s_owned[a >> 2] = 1;
    index++;
    if (--remain == 0) { remain = o.delay; index = 0; }
  }
  if (o.echo_writes) s_echo_rounds++;
  dsp_mix_output(&s_bus, s_ring, &o, bus, s_out);
}
static void mix_write(Dsp *d, uint8_t adr, uint8_t val) {
  if (s_fe_on) {
    dsp_fe_advance(&s_fe, (uint32_t)s_samples); dsp_fe_write(&s_fe, adr, val);
    if (s_ndvw < kDvW && adr < 0x80) { DvWrite *w = &s_dvw[s_ndvw++]; w->s = (uint8_t)(s_samples - s_fe.round_s0); w->reg = adr; w->val = val; w->pad = 1; }
    if (adr == 0x4c || adr == 0x5d || (adr & 0x8f) == 4) dv_cpu_write(adr, val);
  }
  if (adr == 0x6d || adr == 0x7d) memset(s_owned, 0, sizeof s_owned);
  (dsp_write)(d, adr, val);
}

static uint64_t s_exports, s_export_bad, s_export_rate;
static void seg_open(VoiceRound *r, int from, bool reset, uint32_t u0) {
  if (r->nseg == 4) { r->overflow = true; return; }
  Seg *s = &r->seg[r->nseg++];
  s->from = from; s->to = from; s->reset = reset; s->u0 = u0; s->u_end = u0; s->nblocks = 0;
}

static void round_end(Dsp *d) {
  static int32_t mix_l[kVariants][8][kMaxRound], mix_r[kVariants][8][kMaxRound];
  static int16_t win[kDspMixWindow];
  memset(mix_l, 0, sizeof mix_l); memset(mix_r, 0, sizeof mix_r);
  bool dropped = false;
  for (int c = 0; c < 8; c++) {
    VoiceRound *r = &s_vr[c];
    if (r->overflow) dropped = true;
    for (int v = 0; v < kFromFe; v++) {
      for (int k = 0; k < r->nseg; k++) {
        const Seg *s = &r->seg[k];
        if (s->reset) dsp_mix_key_on(&s_mv[v][c]);
        if (s->nblocks > kDspMixMaxBlocks) { dropped = true; continue; }
        dsp_mix_decode(&s_mv[v][c], d->apu_ram, s->blocks, s->nblocks, win, v != 1);
        const int n = s->to - s->from;
        if (n > 0) {
          const uint32_t step = dsp_mix_step(s->u0, s->u_end, n);
          const int32_t dg = dsp_mix_dg(r->g[s->from], r->g[s->to - 1], n);
          const int vl = r->vl[s->to - 1], vr = r->vr[s->to - 1];
          if (v == 2 || v == 3) {
            /* a sample at a time: its own envelope, or its own position */
            for (int j = s->from; j < s->to; j++) {
              const int k = j - s->from;
              const uint32_t pos = v == 3 ? r->u[j] << 4 : (s->u0 << 4) + (uint32_t)(k + 1) * step;
              const int g = v == 2 ? r->g[j] : r->g[s->from] + (int)(((int64_t)k * dg) >> 16);
              /* (dsp_mix_voice interpolates at pos0 + step: a step of 0 gives pos0) */
              dsp_mix_voice(win, pos, 0, j, j + 1, g, 0, vl, vr, mix_l[v][c], mix_r[v][c]);
            }
          } else {
            dsp_mix_voice(win, s->u0 << 4, step, s->from, s->to, r->g[s->from], dg, vl, vr, mix_l[v][c], mix_r[v][c]);
          }
        }
        dsp_mix_keep(&s_mv[v][c], win, s->nblocks);
      }
    }
    for (int j = 0; j < s_round; j++) { mix_l[kFromFe][c][j] = s_fe_l[c][j]; mix_r[kFromFe][c][j] = s_fe_r[c][j]; }
    for (int v = 0; v < kVariants; v++) {
      /* a noise voice plays the S-DSP's noise, which the mixer is given: not compared */
      for (int j = 0; j < s_round; j++)
        if (r->noise[j] || !r->on[j]) { mix_l[v][c][j] = r->ref_l[j]; mix_r[v][c][j] = r->ref_r[j]; }
    }
  }
  for (int c = 0; c < 8; c++) {
    const VoiceRound *r = &s_vr[c];
    bool sounds = false;
    for (int j = 0; j < s_round; j++) sounds |= r->g[j] != 0;
    if (!sounds) continue;
    s_cmd_rounds++;
    for (int k = 0; k < r->nseg; k++) {
      s_cmd_samples += (uint64_t)(r->seg[k].to - r->seg[k].from);
      for (int b = 0; b < r->seg[k].nblocks && b < kDspMixMaxBlocks; b++) s_cmd_blocks[(d->apu_ram[r->seg[k].blocks[b]] >> 2) & 3]++;
    }
  }
  if (s_rounds % 499 == 498) {
    /* The front end's state written into a Dsp (dsp_fe_export) is the S-DSP's own. */
    static Dsp x;
    memcpy(&x, d, sizeof x);
    for (int c = 0; c < 8; c++) {
      DspChannel *ch = &x.channel[c];
      ch->pitchCounter ^= 0x5555; ch->decodeOffset ^= 0x1234; ch->previousFlags ^= 3; ch->keyOn ^= 1; ch->keyOff ^= 1;
      ch->gain ^= 0x155; ch->rateCounter ^= 0x99; ch->adsrState = (uint8_t)(ch->adsrState + 1); x.ram[c << 4 | 8] ^= 0x5a;
    }
    x.evenCycle ^= 1; x.echoBufferIndex ^= 0x33; x.echoRemain ^= 0x77; x.ram[0x7c] ^= 0xff;
    dsp_fe_advance(&s_fe, (uint32_t)s_samples);
    dsp_fe_export(&s_fe, &x);
    s_exports++;
    bool same = x.evenCycle == d->evenCycle && x.echoBufferIndex == d->echoBufferIndex && x.echoRemain == d->echoRemain && x.ram[0x7c] == d->ram[0x7c];
    for (int c = 0; c < 8; c++) {
      const DspChannel *a = &x.channel[c], *b = &d->channel[c];
      if (a->pitchCounter != b->pitchCounter || a->decodeOffset != b->decodeOffset || a->previousFlags != b->previousFlags ||
          a->keyOn != b->keyOn || a->keyOff != b->keyOff || a->gain != b->gain || a->adsrState != b->adsrState ||
          x.ram[c << 4 | 8] != d->ram[c << 4 | 8]) same = false;
      /* (the rate counter only where the envelope still moves by it) */
      if (a->rateCounter != b->rateCounter) s_export_rate++;
    }
    if (!same) s_export_bad++;
  }
  s_rounds++;
  if (dropped || s_fe_drop) { s_dropped_rounds++; return; }
  for (int j = 0; j < 2 * s_round; j++) {
    const double e = (double)s_ref_out[j] - s_out[j];
    s_out_sig += (double)s_ref_out[j] * s_ref_out[j]; s_out_err += e * e;
    if (e != 0) s_out_diff++;
  }
  for (int v = 0; v < kVariants; v++) {
    double rs = 0, re = 0;
    for (int j = 0; j < s_round; j++) {
      double tl = 0, tr = 0, ml = 0, mr = 0;
      for (int c = 0; c < 8; c++) {
        const VoiceRound *r = &s_vr[c];
        const double el = (double)r->ref_l[j] - mix_l[v][c][j], er = (double)r->ref_r[j] - mix_r[v][c][j];
        s_sig[v][c] += (double)r->ref_l[j] * r->ref_l[j] + (double)r->ref_r[j] * r->ref_r[j];
        s_err[v][c] += el * el + er * er;
        tl += r->ref_l[j]; tr += r->ref_r[j]; ml += mix_l[v][c][j]; mr += mix_r[v][c][j];
      }
      const double s2 = tl * tl + tr * tr, e2 = (tl - ml) * (tl - ml) + (tr - mr) * (tr - mr);
      s_sig[v][8] += s2; s_err[v][8] += e2;
      rs += s2; re += e2;
    }
    /* rounds loud enough to matter (a mean level above about -60 dB of full scale) */
    if (rs / (2.0 * s_round) > 32.0 * 32.0) {
      if (v == 0) s_loud_rounds++;
      if (re > rs * 1e-4) s_bad_rounds[v][0]++;
      if (re > rs * 1e-3) s_bad_rounds[v][1]++;
      if (re > rs * 1e-2) s_bad_rounds[v][2]++;
    }
    (void)s_round_sig; (void)s_round_err; (void)s_worst_n;
  }
}

static void mix_hook(Dsp *d) {
  struct { uint16_t counter, offset; bool kon; uint8_t flags; } pre[8];
  for (int c = 0; c < 8; c++) {
    pre[c].counter = d->channel[c].pitchCounter; pre[c].offset = d->channel[c].decodeOffset;
    pre[c].kon = d->channel[c].keyOn; pre[c].flags = d->channel[c].previousFlags;
  }
  if (!s_fe_on) {
    dsp_fe_init(&s_fe, d, d->apu_ram, (uint32_t)s_samples, NULL, NULL);
    dv_init(&s_dv, d);
    s_fe_aram = d->apu_ram;
    memcpy(s_prev, d->apu_ram, sizeof s_prev);
    if (getenv("DV_LAG")) s_dv_lag = atoi(getenv("DV_LAG"));
    s_dv_plant = getenv("DV_PLANT") ? atoi(getenv("DV_PLANT")) : 0;
    dv_publish();
    dsp_fe_rounds(&s_fe, (uint32_t)s_round, fe_round);
    s_fe_aram = d->apu_ram;
    s_fe_on = true;
  }
  dv_capture((uint32_t)s_samples);   /* (the stores made before this sample) */
  if (s_j == 0)
    for (int c = 0; c < 8; c++) {
      VoiceRound *r = &s_vr[c];
      r->nseg = 0; r->overflow = false;
      seg_open(r, 0, false, pre[c].counter);
    }
  { const uint16_t a = (uint16_t)(d->echoBufferAdr + d->echoBufferIndex * 4);
    s_ring_adr[s_j] = a;
    for (int k = 0; k < 4; k++) s_ring_pre[s_j][k] = d->apu_ram[(uint16_t)(a + k)]; }
  (dsp_cycle)(d);
  { const uint32_t w = (d->sampleWrite - 1) & (DSP_SAMPLE_RING - 1);
    s_ref_out[2 * s_j] = d->sampleBuffer[w * 2]; s_ref_out[2 * s_j + 1] = d->sampleBuffer[w * 2 + 1]; }
  d->sampleRead = d->sampleWrite;
  const int j = s_j;
  for (int c = 0; c < 8; c++) {
    const DspChannel *ch = &d->channel[c];
    VoiceRound *r = &s_vr[c];
    r->ref_l[j] = (ch->sampleOut * ch->volumeL) >> 6;
    r->ref_r[j] = (ch->sampleOut * ch->volumeR) >> 6;
    r->g[j] = ch->gain; r->vl[j] = ch->volumeL; r->vr[j] = ch->volumeR;
    r->noise[j] = ch->useNoise;
    if (ch->useNoise) s_noise_samples++;
    if (c > 0 && ch->pitchModulation) s_pmod_samples++;
    Seg *s = r->nseg ? &r->seg[r->nseg - 1] : NULL;
    if (pre[c].kon && !ch->keyOn) {
      /* the key on is taken on this sample, which is silent: the voice starts over after it */
      s_kon++;
      r->on[j] = false;
      /* (The S-DSP steps the voice before it takes the key on: a block it
       * decodes on this very sample is never heard, but it is the history
       * the new sample's first block is filtered from.) */
      if (s && !r->overflow && (uint32_t)pre[c].counter + ch->pitch > 0xffff && !(c > 0 && ch->pitchModulation)) {
        const uint16_t p = (uint16_t)(d->dirPage + 4 * ch->srcn);
        const uint16_t at = (pre[c].flags & 1) ? (uint16_t)(d->apu_ram[(uint16_t)(p + 2)] | d->apu_ram[(uint16_t)(p + 3)] << 8) : pre[c].offset;
        if (s->nblocks < kDspMixMaxBlocks + 4) s->blocks[s->nblocks++] = at; else r->overflow = true;
      }
      seg_open(r, j + 1, true, ch->pitchCounter);
      continue;
    }
    r->on[j] = true;
    if (!s || r->overflow) continue;
    const uint32_t pitch = (uint16_t)(ch->pitchCounter - pre[c].counter);
    if ((uint32_t)pre[c].counter + pitch > 0xffff) {
      if (s->nblocks < kDspMixMaxBlocks + 4) s->blocks[s->nblocks++] = (uint16_t)(ch->decodeOffset - 9);
      else r->overflow = true;
    }
    s->u_end += pitch;
    s->to = j + 1;
    r->u[j] = s->u_end;
  }
  s_samples++;
  dsp_fe_advance(&s_fe, (uint32_t)s_samples);   /* (to the next sample: a round's end describes it, fe_round) */
  if (++s_j == s_round) { round_end(d); s_j = 0; }
}

static double db(double sig, double err) { return err <= 0 ? 999.0 : 10.0 * log10(sig / err); }

/* mix_check --self: no game. Random looping samples, and register writes
 * (pitch, envelope by direct gain, volumes, key ons) that land only
 * between rounds. Nothing then changes inside a round, so the mixer must be
 * the S-DSP sample for sample: any difference is an error in the mixer or
 * in how a round is described to it. */
static uint32_t s_rng = 0x6C8E9CF5u;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }
static bool s_poke;
static int self_test(void) {
  s_poke = getenv("DV_POKE") != NULL;
  static Dsp d;
  static uint8_t aram[0x10000];
  memset(&d, 0, sizeof d);
  d.apu_ram = aram;
  dsp_reset(&d);
  d.apu_ram = aram;
  /* 8 samples of 4 to 40 blocks from $2000, the last block looping to a block of its own sample */
  uint16_t at = 0x2000;
  for (int e = 0; e < 8; e++) {
    const int n = 4 + rnd() % 37, loop = rnd() % n;
    aram[0x1000 + 4 * e] = (uint8_t)at; aram[0x1001 + 4 * e] = (uint8_t)(at >> 8);
    aram[0x1002 + 4 * e] = (uint8_t)(at + 9 * loop); aram[0x1003 + 4 * e] = (uint8_t)((at + 9 * loop) >> 8);
    for (int b = 0; b < n; b++, at += 9) {
      /* quiet enough residuals that few samples overflow, and some blocks that do */
      aram[at] = (uint8_t)((rnd() % (rnd() % 8 ? 9 : 13)) << 4 | (rnd() % 4) << 2 | (b == n - 1 ? 3 : 0));
      for (int k = 1; k < 9; k++) aram[at + k] = (uint8_t)rnd();
    }
  }
  mix_write(&d, 0x5d, 0x10);
  mix_write(&d, 0x6c, 0x1c);                       /* echo writes on, a noise rate */
  mix_write(&d, 0x6d, 0x80); mix_write(&d, 0x7d, 0x02);   /* the echo ring: $8000, 1024 samples */
  mix_write(&d, 0x2c, 0x50); mix_write(&d, 0x3c, 0xb0); mix_write(&d, 0x0d, 0x60);
  for (int i = 0; i < 8; i++) mix_write(&d, (uint8_t)(0x0f + 0x10 * i), (uint8_t)(rnd() % 64 - 32));
  mix_write(&d, 0x4d, 0x5a); mix_write(&d, 0x3d, 0x80);
  mix_write(&d, 0x0c, 0x7f); mix_write(&d, 0x1c, 0x7f);
  for (int v = 0; v < 8; v++) {
    mix_write(&d, (uint8_t)(v * 16 + 4), (uint8_t)v);
    mix_write(&d, (uint8_t)(v * 16 + 5), 0x00);                       /* GAIN, not ADSR */
    mix_write(&d, (uint8_t)(v * 16 + 7), (uint8_t)(rnd() & 0x7f));    /* direct: the envelope is the value */
    mix_write(&d, (uint8_t)(v * 16 + 2), (uint8_t)rnd()); mix_write(&d, (uint8_t)(v * 16 + 3), (uint8_t)(rnd() & 0x3f));
    mix_write(&d, (uint8_t)(v * 16 + 0), (uint8_t)rnd()); mix_write(&d, (uint8_t)(v * 16 + 1), (uint8_t)rnd());
  }
  mix_write(&d, 0x4c, 0xff);
  for (int round = 0; round < 60000; round++) {
    for (int w = rnd() % 4; w > 0; w--) {
      const uint8_t v = (uint8_t)(rnd() % 8);
      if (rnd() % 16 == 0) {   /* the buses' registers */
        switch (rnd() % 8) {
          case 0: mix_write(&d, rnd() & 1 ? 0x0c : 0x1c, (uint8_t)rnd()); break;
          case 1: mix_write(&d, rnd() & 1 ? 0x2c : 0x3c, (uint8_t)rnd()); break;
          case 2: mix_write(&d, 0x0d, (uint8_t)(rnd() % 160 - 80)); break;
          case 3: mix_write(&d, (uint8_t)(0x0f + 0x10 * (rnd() % 8)), (uint8_t)(rnd() % 96 - 48)); break;
          case 4: mix_write(&d, 0x4d, (uint8_t)rnd()); break;
          case 5: mix_write(&d, 0x3d, (uint8_t)(rnd() & rnd())); break;
          case 6: mix_write(&d, 0x6c, (uint8_t)((rnd() % 8 ? 0 : 0x20) | (rnd() % 16 ? 0 : 0x40) | (rnd() & 0x1f))); break;
          default: mix_write(&d, 0x7d, (uint8_t)(1 + rnd() % 3)); break;
        }
        continue;
      }
      switch (rnd() % 6) {
        case 0: mix_write(&d, (uint8_t)(v * 16 + 2), (uint8_t)rnd()); break;
        case 1: mix_write(&d, (uint8_t)(v * 16 + 3), (uint8_t)(rnd() & (rnd() % 4 ? 0x0f : 0x3f))); break;
        case 2: mix_write(&d, (uint8_t)(v * 16 + 7), (uint8_t)(rnd() & 0x7f)); break;
        case 3: mix_write(&d, (uint8_t)(v * 16 + (rnd() & 1)), (uint8_t)rnd()); break;
        case 4: mix_write(&d, 0x4c, (uint8_t)(1u << v)); break;
        default: mix_write(&d, (uint8_t)(v * 16 + 4), (uint8_t)(rnd() % 8)); break;
      }
    }
    for (int j = 0; j < s_round; j++) {
      /* DV_POKE: stores into the sample data the voices play, between
       * samples (the earless DSP reads them when the chip does; the
       * voices model, a frame behind, through the ledger) */
      if (s_poke && rnd() % 8 == 0) aram[0x2000 + rnd() % (unsigned)(at - 0x2000)] = (uint8_t)rnd();
      mix_hook(&d);
    }
  }
  double sig = 0;
  int bad = 0;
  int bad_fe = 0;
  for (int c = 0; c < 8; c++) { sig += s_sig[0][c]; if (s_err[0][c] != 0) bad++; if (s_err[kFromFe][c] != 0) bad_fe++; }
  printf("mixer self-test: %llu samples in rounds of %d, %llu key ons, %llu rounds not compared; "
         "voices that differ from the S-DSP: %d of 8\n", (unsigned long long)s_samples, s_round,
         (unsigned long long)s_kon, (unsigned long long)s_dropped_rounds, bad);
  printf("with its rounds described by the front end: voices that differ: %d of 8 (%llu commands, %llu stretches in more than one)\n",
         bad_fe, (unsigned long long)s_fe_cmds, (unsigned long long)s_fe_split);
  for (int c = 0; c < 8 && bad_fe; c++)
    if (s_err[kFromFe][c] != 0) printf("  voice %d: %.1f dB of signal to difference\n", c, 10.0 * log10(s_sig[kFromFe][c] / s_err[kFromFe][c]));
  printf("the whole output (buses, noise, echo, master volume): %llu samples differ from the S-DSP's; the echo ring's address differs at %llu; "
         "%llu rounds with echo writes on\n", (unsigned long long)s_out_diff, (unsigned long long)s_ring_adr_bad, (unsigned long long)s_echo_rounds);
  if (s_out_diff || s_ring_adr_bad || !s_echo_rounds || s_out_sig <= 0) bad_fe++;
  printf("the voices a round at a time (dsp_voices.c), %d rounds behind: %llu rounds, %llu described otherwise than the front end, %llu with ENVX or ENDX otherwise\n",
         s_dv_lag, (unsigned long long)s_dv_rounds, (unsigned long long)s_dv_bad, (unsigned long long)s_dv_bad_regs);
  if (!s_poke && (!s_dv_rounds || s_dv_bad || s_dv_bad_regs)) bad_fe++;
  if (s_poke) printf("  (DV_POKE: %llu ledger entries, %u at most held)\n", (unsigned long long)s_led_entries, s_led_max);
  printf("the front end's state written into a Dsp: %llu times, %llu differ from the S-DSP (rate counters that differ: %llu)\n",
         (unsigned long long)s_exports, (unsigned long long)s_export_bad, (unsigned long long)s_export_rate);
  if (!s_exports || s_export_bad) bad_fe++;
  bad += bad_fe;
  for (int c = 0; c < 8 && bad; c++)
    if (s_err[0][c] != 0) printf("  voice %d: %.1f dB of signal to difference\n", c, 10.0 * log10(s_sig[0][c] / s_err[0][c]));
  /* (with DV_POKE the sample data changes inside rounds: only the voices model is judged) */
  const bool ok = s_poke ? s_dv_rounds && !s_dv_bad && !s_dv_bad_regs : !bad && sig > 0 && s_dropped_rounds * 100 < s_rounds;
  printf("%s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: mix_check DIR [ROUND] | mix_check --self [ROUND]\n"); return 2; }
  if (!strcmp(argv[1], "--self")) { if (argc > 2) s_round = atoi(argv[2]); return self_test(); }
  if (argc > 2) s_round = atoi(argv[2]);
  if (s_round < 1 || s_round > kMaxRound) { fprintf(stderr, "ROUND: 2 to %d\n", kMaxRound); return 2; }
  char n[1024];
  Apu *apu = apu_init(); apu_reset(apu);
  snprintf(n, sizeof n, "%s/pw.txt", argv[1]);
  FILE *f = fopen(n, "r"); if (!f) { perror(n); return 1; }
  char line[256]; unsigned long long end = 0;
  while (fgets(line, sizeof line, f)) {
    unsigned long long cyc; unsigned a, b;
    if (sscanf(line, "PW %llx %x %x", &cyc, &a, &b) == 3) {
      while (apu->portClock < cyc || apu->cpuCyclesLeft) apu_cycle(apu);
      apu->inPorts[a & 3] = (uint8_t)b;
    } else if (sscanf(line, "END %llx", &cyc) == 1) end = cyc;
  }
  fclose(f);
  while (apu->portClock < end || apu->cpuCyclesLeft) apu_cycle(apu);

  printf("%llu samples in rounds of %d; %llu key ons; %llu voice-samples of noise (given to the mixer, not compared); "
         "%llu of pitch modulation\n", (unsigned long long)s_samples, s_round, (unsigned long long)s_kon,
         (unsigned long long)s_noise_samples, (unsigned long long)s_pmod_samples);
  printf("rounds %llu, of them not compared (more blocks or key ons than a round takes) %llu; loud enough to judge %llu\n",
         (unsigned long long)s_rounds, (unsigned long long)s_dropped_rounds, (unsigned long long)s_loud_rounds);
  printf("the mixer's work: %.2f voices a round with a command (envelope not 0), %.1f samples each; blocks decoded a round by filter: "
         "%.2f %.2f %.2f %.2f\n", (double)s_cmd_rounds / s_rounds, s_cmd_rounds ? (double)s_cmd_samples / s_cmd_rounds : 0.0,
         (double)s_cmd_blocks[0] / s_rounds, (double)s_cmd_blocks[1] / s_rounds, (double)s_cmd_blocks[2] / s_rounds, (double)s_cmd_blocks[3] / s_rounds);
  { extern uint32_t g_dsp_mix_halves, g_dsp_mix_slow_halves;
    printf("BRR halves decoded eight samples a step: %u; of them sample by sample because one overflowed 15 bits: %u (%.2f%%)\n",
           g_dsp_mix_halves, g_dsp_mix_slow_halves, g_dsp_mix_halves ? 100.0 * g_dsp_mix_slow_halves / g_dsp_mix_halves : 0.0); }
  printf("the whole output (buses, noise, echo, master volume), from the front end's description: %.1f dB; the echo ring's address differs at %llu samples; "
         "%llu rounds with echo writes on\n", db(s_out_sig, s_out_err), (unsigned long long)s_ring_adr_bad, (unsigned long long)s_echo_rounds);
  printf("the front end's state written into a Dsp: %llu times, %llu differ from the S-DSP (rate counters that differ: %llu)\n",
         (unsigned long long)s_exports, (unsigned long long)s_export_bad, (unsigned long long)s_export_rate);
  printf("the voices a round at a time (dsp_voices.c), %d rounds behind%s: %llu rounds, %llu described otherwise than the front end (%llu with a voice sounding), %llu with ENVX or ENDX otherwise\n",
         s_dv_lag, s_dv_plant ? ", page 0 never watched (planted)" : "", (unsigned long long)s_dv_rounds, (unsigned long long)s_dv_bad,
         (unsigned long long)s_dv_bad_loud, (unsigned long long)s_dv_bad_regs);
  printf("  the ledger: %llu entries (%.1f a frame), at most %u held; %.1f pages watched on average\n", (unsigned long long)s_led_entries,
         (double)s_led_entries / ((double)s_samples / 533.0), s_led_max, s_watch_pubs ? (double)s_watch_pages / (double)s_watch_pubs : 0.0);
  for (int v = 0; v < kVariants; v++) {
    printf("%s: the voices' sum %.1f dB; a voice", kVariantName[v], db(s_sig[v][8], s_err[v][8]));
    for (int c = 0; c < 8; c++) if (s_sig[v][c] > 0) printf(" %d: %.1f", c, db(s_sig[v][c], s_err[v][c])); else printf(" %d: -", c);
    printf(" dB\n   loud rounds with the difference above -40 dB of the signal %llu, above -30 dB %llu, above -20 dB %llu\n",
           (unsigned long long)s_bad_rounds[v][0], (unsigned long long)s_bad_rounds[v][1], (unsigned long long)s_bad_rounds[v][2]);
  }
  return 0;
}
