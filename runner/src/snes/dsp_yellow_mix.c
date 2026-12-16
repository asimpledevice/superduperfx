/* The S-DSP as a mixer behind apu_yellow_* (dsp_yellow_mix.h). */
#include <string.h>

#include "apu.h"
#include "dsp.h"
#include "dsp_frontend.h"
#include "apu_dsp_batch.h"
#include "dsp_yellow_mix.h"
#if SNESRECOMP_YELLOW_VOX
#include "dsp_voices.h"
#endif

#if SNESRECOMP_DSP_STREAM && SNESRECOMP_YELLOW_MIX

#ifndef SNESRECOMP_YMIX_ROUND
#define SNESRECOMP_YMIX_ROUND kDspMixRound
#endif

uint32_t g_ymix_rounds, g_ymix_short_rounds, g_ymix_cmds, g_ymix_blocks, g_ymix_starts;
uint64_t g_ymix_round_ticks;
uint32_t g_ymix_untracked_rounds, g_ymix_over, g_ymix_outx_reads, g_ymix_pokes, g_ymix_filler;

enum { kEnds = 256 };   /* rounds whose end sample is remembered (more than an executor queues) */
static struct {
  bool running;
  DspFrontEnd *fe;
  Dsp *dsp;                  /* the runner's: current at the last stop (or at the attach) */
  uint8_t *aram;
  Dsp shadow;                /* the registers, with every posted write (for the stop) */
  uint32_t sent, reaped;     /* rounds queued; rounds whose output is in the ring */
  uint32_t end[kEnds];       /* a round's end sample */
  uint8_t len[kEnds];
  uint32_t progress;         /* samples in the ring */
  uint32_t covered;          /* the end of the last round queued */
  ApuYellowRegs regs;
  struct { uint32_t sample; uint16_t adr; uint8_t val; } poke[kYmixPokes];
  uint32_t npoke;
  int16_t ring[APU_STREAM_RING * 4];
} y;
static YmixRound s_round;

static void reap(void) {
  const uint32_t done = ymix_x_done();
  while (y.reaped != done) {
    const uint32_t k = y.reaped % kEnds;
    const int16_t *o = ymix_x_out(y.reaped);
    uint32_t s = y.end[k] - y.len[k];
    for (uint32_t j = 0; j < y.len[k]; j++, s++) {
      int16_t *p = &y.ring[4u * (s & (APU_STREAM_RING - 1))];
      p[0] = o[2 * j]; p[1] = o[2 * j + 1];
    }
    y.progress = y.end[k];
    y.reaped++;
  }
  ymix_x_release(y.reaped);
}

void ymix_reap(void) { reap(); }

/* Take the state over from the Dsp, which is current at sample `at`. */
static void mix_start(uint32_t at) {
  const Dsp *d = y.dsp;
  DspMixVoice v[8];
  DspMixBus bus;
  memcpy(&y.shadow, d, offsetof(Dsp, sampleBuffer));
  for (int c = 0; c < 8; c++) {
    const DspChannel *ch = &d->channel[c];
    for (int i = 0; i < 19; i++) v[c].w[i] = ch->decodeBuffer[i];
    v[c].old = ch->old; v[c].older = ch->older;
  }
  dsp_mix_bus_reset(&bus);
  for (int i = 0; i < 7; i++) {   /* (the taps of the next sample, oldest first: dsp_handleEcho) */
    bus.fir_l[i] = d->firBufferL[(d->firBufferIndex + 1 + i) & 7];
    bus.fir_r[i] = d->firBufferR[(d->firBufferIndex + 1 + i) & 7];
  }
  bus.noise = d->noiseSample; bus.noise_count = d->noiseCounter;
  ymix_x_start(v, &bus, y.aram);
  y.sent = y.reaped = 0;
  y.progress = y.covered = at;
  /* (pokes are kept: a stop applies every one it has, so any here were
   * made while stopped, for samples after `at`) */
  y.running = true;
  g_ymix_starts++;
}

/* What a round's output needs besides its voices: the registers at its
 * end and the echo ring's position at its start. */
typedef struct {
  const uint8_t *reg;
  bool echo_writes;
  uint16_t esa, delay, index, remain;
  bool whole;              /* a stretch is one command (its blocks kept one after another) */
} RoundCtx;
static void make_round(uint32_t first, uint32_t len, const DspFeVoiceRound round[8], const RoundCtx *cx, uint8_t *info, uint32_t *slot);

/* The round the front end has just described (fe->now is its end). */
static void on_round(void *ctx, uint32_t first, const DspFeVoiceRound round[8]) {
  (void)ctx;
  DspFrontEnd *fe = y.fe;
  if (!y.running) mix_start(first);
  const RoundCtx cx = {fe->reg, fe->echo_writes, fe->esa, fe->delay, fe->round_echo_index, fe->round_echo_remain, false};
  make_round(first, fe->round_len, round, &cx, NULL, NULL);
}

/* A round to the executor. Without `round` (the voices on the RSP: its
 * converter makes the voice blocks, YVOX_EXEC_EXTERNAL), only the output
 * and the stores, for the converter's block `info`; its slot's RDRAM
 * address to `slot` (ymix_x_conv_round). */
static void make_round(uint32_t first, uint32_t len, const DspFeVoiceRound round[8], const RoundCtx *cx, uint8_t *info, uint32_t *slot) {
  const uint32_t t_in = ymix_x_ticks();
  YmixRound *r = &s_round;
  r->s0 = first; r->len = (uint8_t)len;
  r->ncmd = r->nblk = 0; r->noise = false; r->flg = cx->reg[0x6c];
  bool skipped = false;
  for (int c = 0; round && c < 8; c++) {
    const DspFeVoiceRound *vr = &round[c];
    if (vr->untracked) { skipped = true; continue; }
    if (vr->over) { g_ymix_over++; continue; }
    /* (most voices most rounds: nothing decoded, no key on, no envelope) */
    if (vr->nseg == 1 && !vr->seg[0].nblocks && !vr->seg[0].key_on && !vr->seg[0].g0 && !vr->seg[0].g1) continue;
    for (int k = 0; k < vr->nseg; k++) {
      const DspFeSeg *g = &vr->seg[k];
      DspMixCmd mc[8];
      const int n = cx->whole ? dsp_mix_command_whole(g, mc) : dsp_mix_commands(g, mc, 8);
      if (n < 0) { g_ymix_over++; break; }
      int bi = 0;
      /* An envelope at 0 at both ends is 0 between: nothing to mix. */
      const bool silent = !g->g0 && !g->g1;
      for (int q = 0; q < n; q++) {
        const int nb = mc[q].n0 + mc[q].n1;
        const bool mixes = !silent && mc[q].to > mc[q].from;
        if (!mixes && !nb && !mc[q].key_on) continue;
        if (r->ncmd == kYmixCmds || r->nblk + nb > kYmixBlocks) { g_ymix_over++; bi += nb; continue; }
        YmixCmd *o = &r->cmd[r->ncmd++];
        o->voice = (uint8_t)c; o->from = mc[q].from; o->to = mixes ? mc[q].to : mc[q].from;
        o->nblocks = (uint8_t)nb; o->blk = r->nblk;
        o->key_on = mc[q].key_on; o->echo = vr->echo; o->noise = vr->noise;
        o->pos = mc[q].pos; o->step = mc[q].step; o->dg = mc[q].dg; o->g0 = mc[q].g0;
        o->vol_l = vr->vol_l; o->vol_r = vr->vol_r;
        memcpy(r->blocks[r->nblk], g->data[bi], 9u * (unsigned)nb);
        r->nblk = (uint8_t)(r->nblk + nb); bi += nb;
        if (mixes && vr->noise) r->noise = true;
      }
    }
  }
  if (skipped) g_ymix_untracked_rounds++;
  /* The output command, from the registers at the round's end. */
  DspMixOutCmd *o = &r->out;
  const uint8_t *reg = cx->reg;
  memset(o, 0, sizeof *o);
  o->n = (uint8_t)len;
  o->echo_writes = cx->echo_writes; o->mute = (reg[0x6c] & 0x40) != 0;
  o->mvol_l = (int8_t)reg[0x0c]; o->mvol_r = (int8_t)reg[0x1c];
  o->evol_l = (int8_t)reg[0x2c]; o->evol_r = (int8_t)reg[0x3c];
  o->feedback = (int8_t)reg[0x0d];
  for (int i = 0; i < 8; i++) o->fir[i] = (int8_t)reg[0x0f + 0x10 * i];
  o->esa = cx->esa; o->delay = cx->delay;
  o->index = cx->index; o->remain = cx->remain;
  if (o->delay < kDspMixRound) {
    /* EDL 0, a ring of one sample: not handled (step 6). No echo at all,
     * whatever the round's length. */
    o->echo_writes = false; o->evol_l = o->evol_r = 0;
    memset(o->fir, 0, sizeof o->fir);
  }
  /* The SPC's stores into the ring made before this round's end: before
   * the round if the S-DSP takes that slot at or after the store's
   * sample (or not in this round), after it otherwise. */
  r->npoke_before = r->npoke = 0;
  uint32_t keep = 0;
  for (int pass = 0; pass < 2; pass++) {
    for (uint32_t i = 0; i < y.npoke; i++) {
      /* (made during sample `sample`: due before the next one) */
      const uint32_t due = y.poke[i].sample + 1;
      if ((int32_t)(due - (first + len)) > 0) { if (pass) y.poke[keep++] = y.poke[i]; continue; }
      const uint32_t slot = ((uint32_t)(uint16_t)(y.poke[i].adr - o->esa) >> 2);
      uint32_t turn = UINT32_MAX;   /* the sample of the round that takes the slot */
      if (slot >= o->index && slot - o->index < o->remain) turn = slot - o->index;
      else if (slot < o->delay && o->remain + slot < len) turn = o->remain + slot;
      const bool before = turn >= len || (int32_t)(first + turn - due) >= 0;
      if (before != (pass == 0) || r->npoke == kYmixPokes) continue;
      r->poke[r->npoke].adr = y.poke[i].adr; r->poke[r->npoke].val = y.poke[i].val; r->npoke++;
      if (!pass) r->npoke_before++;
    }
  }
  y.npoke = keep;
  y.end[y.sent % kEnds] = first + len; y.len[y.sent % kEnds] = (uint8_t)len;
  y.covered = first + len;
  g_ymix_rounds++; g_ymix_cmds += r->ncmd; g_ymix_blocks += r->nblk;
  if (len != SNESRECOMP_YMIX_ROUND) g_ymix_short_rounds++;
  /* (No more rounds outstanding than end samples are kept.) */
  if (y.sent - y.reaped >= kEnds - 1) { ymix_x_wait(y.sent - kEnds / 2); reap(); }
#if SNESRECOMP_YELLOW_VOX && defined(YVOX_EXEC_EXTERNAL)
  if (info) *slot = ymix_x_conv_round(r, info);
  else
#endif
  ymix_x_round(r);
  (void)info; (void)slot;
  y.sent++;
  g_ymix_round_ticks += (uint32_t)(ymix_x_ticks() - t_in);
}


#if SNESRECOMP_YELLOW_VOX
/* ---- The voices from the posted log (SNESRECOMP_YELLOW_VOX) ------------
 * The rounds come from the voices (dsp_voices.h), run on the register
 * writes the runner posts, not from the earless DSP (which sleeps:
 * docs/n64/YELLOW_MIXER.md, "Voices on the RSP", "Integration"). Rounds
 * are made here, with what the mixer needs of the registers and the echo
 * ring's position (followed here as the front end follows it), and go to
 * the voices' executor in runs: the C model, or the microcode on the RSP
 * (n64/rspvox/snesvox_x.c). A run's records become the mixer's rounds
 * when it is done. Sound RAM is read as the chip read it through the
 * runner's undo ledger. */
enum { kVoxWrites = 1024, kVoxRunWrites = 1024, kVoxBatch = 16 };
typedef struct {
  uint16_t index, remain, esa, delay;
  bool echo_writes;
  uint8_t reg[128];              /* the registers at the round's end */
} VoxRoundInfo;
typedef struct {
  YvoxRun r;
  DvWrite w[kVoxRunWrites];
  uint8_t len[kYvoxRunRounds];
  uint16_t widx[kYvoxRunRounds + 1];
  VoxRoundInfo info[kYvoxRunRounds];
} VoxRun;
static VoxRun s_vrun[kYvoxSlots];
static struct {
  uint8_t reg[128];              /* the registers, as the rounds made so far leave them */
  struct { uint32_t t; uint8_t reg, val; } w[kVoxWrites];   /* writes not yet in a round, before sample t */
  uint32_t nw;
  uint32_t r0;          /* the next round's first sample */
  uint32_t posted;      /* samples posted, to here */
  uint16_t esa, delay, index, remain;
  bool echo_writes;
  uint32_t filling;     /* the run being filled (runs [done, filling) are with the executor) */
  uint32_t done;
  DvState st;           /* the voices, when fetched (vox_sync) */
} vx;
uint32_t g_yvox_rounds, g_yvox_short, g_yvox_writes_full, g_yvox_runs, g_yvox_syncs;
uint32_t g_yvox_wakes, g_yvox_shadow_reads;
static DvMem vox_mem(void) {
  const DvMem m = {y.aram, (const DvLedgerEntry *)apu_host_uncached(g_apu_ledger), g_apu_ledger_head,
                   g_apu_ledger_tail, APU_LEDGER_LEN - 1, (const uint32_t *)apu_host_uncached(g_apu_ledger_line)};
  return m;
}

static void vox_echo_advance(uint32_t n) {
  while (n) {
    const uint32_t step = n < vx.remain ? n : vx.remain;
    vx.index = (uint16_t)(vx.index + step); vx.remain = (uint16_t)(vx.remain - step); n -= step;
    if (!vx.remain) { vx.index = 0; vx.remain = vx.delay; }
  }
}
static void vox_echo_reg(uint8_t reg, uint8_t val) {
  switch (reg) {
    case 0x6c: vx.echo_writes = (val & 0x20) == 0; break;
    case 0x6d: vx.esa = (uint16_t)(val << 8); break;
    case 0x7d: vx.delay = (uint16_t)((val & 0xf) * 512); if (!vx.delay) vx.delay = 1; break;
    default: break;
  }
}
/* The rounds of done runs, in order, to the mixer. */
static void vox_collect(bool wait) {
  static DspFeVoiceRound round[8];
  while (vx.done != vx.filling) {
    const uint32_t k = vx.done % kYvoxSlots;
    if (!yvox_x_done(k)) { if (!wait) return; yvox_x_wait(k); }
#ifdef YVOX_EXEC_EXTERNAL
    vx.done++;   /* (its rounds were made at its submission, on the RSP) */
    continue;
#endif
    VoxRun *run = &s_vrun[k];
    uint32_t s0 = run->r.s0;
    for (int q = 0; q < run->r.nr; q++) {
      const VoxRoundInfo *in = &run->info[q];
      yvox_x_round(k, q, round);
      for (int i = 0; i < 8; i++) {
        round[i].vol_l = (int8_t)in->reg[i << 4]; round[i].vol_r = (int8_t)in->reg[i << 4 | 1];
        round[i].noise = (in->reg[0x3d] >> i) & 1; round[i].echo = (in->reg[0x4d] >> i) & 1;
      }
      const RoundCtx cx = {in->reg, in->echo_writes, in->esa, in->delay, in->index, in->remain, true};
      make_round(s0, run->len[q], round, &cx, NULL, NULL);
      s0 += run->len[q];
    }
    vx.done++;
  }
}
/* The run being filled, to the executor. */
static void vox_submit(void) {
  VoxRun *run = &s_vrun[vx.filling % kYvoxSlots];
  if (!run->r.nr) return;
  const int slot = (int)(vx.filling % kYvoxSlots);
  yvox_x_submit(slot, &run->r);
#ifdef YVOX_EXEC_EXTERNAL
  /* The run's rounds, now: the output and the stores here, the voice
   * blocks by the converter from the run's records; then the mixer runs
   * them (all on the RSP, in that order). */
  {
    uint32_t s0 = run->r.s0;
    for (int q = 0; q < run->r.nr; q++) {
      const VoxRoundInfo *in = &run->info[q];
      const RoundCtx cx = {in->reg, in->echo_writes, in->esa, in->delay, in->index, in->remain, true};
      uint8_t *info = yvox_x_info(slot, q);
      for (int i = 0; i < 8; i++) {
        info[SNESVOXCMD_I_VOLL + i] = in->reg[i << 4]; info[SNESVOXCMD_I_VOLR + i] = in->reg[i << 4 | 1];
      }
      info[SNESVOXCMD_I_ECHO] = in->reg[0x4d]; info[SNESVOXCMD_I_NOISE] = in->reg[0x3d];
      make_round(s0, run->len[q], NULL, &cx, info, yvox_x_slot(slot, q));
      s0 += run->len[q];
    }
    ymix_x_conv_close();
    yvox_x_convert(slot, run->r.nr);
    ymix_x_conv_end();
  }
#endif
  g_yvox_runs++;
  vx.filling++;
  /* (a free run for the next: the oldest's rounds out first) */
  if (vx.filling - vx.done == kYvoxSlots) vox_collect(true);
  VoxRun *next = &s_vrun[vx.filling % kYvoxSlots];
  next->r.nr = 0; next->widx[0] = 0;
}
/* The next round, of n samples (its writes are those before r0 + n). */
static void vox_round(uint32_t n) {
  VoxRun *run = &s_vrun[vx.filling % kYvoxSlots];
  uint32_t k = 0;
  while (k < vx.nw && (int32_t)(vx.w[k].t - (vx.r0 + n)) < 0) k++;
  /* (a run's rounds are whole but its last: the microcode's rule) */
  const bool short_last = run->r.nr && run->len[run->r.nr - 1] != SNESRECOMP_YMIX_ROUND;
  if (run->r.nr == kYvoxRunRounds || run->widx[run->r.nr] + k > kVoxRunWrites || short_last) {
    vox_submit();
    run = &s_vrun[vx.filling % kYvoxSlots];
  }
  if (!run->r.nr) {
    run->r.s0 = vx.r0; run->r.w = run->w; run->r.len = run->len; run->r.widx = run->widx; run->widx[0] = 0;
  }
  const int q = run->r.nr;
  VoxRoundInfo *in = &run->info[q];
  in->index = vx.index; in->remain = vx.remain;
  uint32_t at = 0, o = run->widx[q];
  for (uint32_t m = 0; m < k; m++, o++) {
    const uint32_t s = vx.w[m].t - vx.r0;
    run->w[o].s = (uint8_t)s; run->w[o].reg = vx.w[m].reg; run->w[o].val = vx.w[m].val; run->w[o].pad = 0;
    vox_echo_advance(s - at); at = s;
    vox_echo_reg(vx.w[m].reg, vx.w[m].val);
    if (vx.w[m].reg < 0x80) vx.reg[vx.w[m].reg] = vx.w[m].val;
  }
  vox_echo_advance(n - at);
  in->esa = vx.esa; in->delay = vx.delay; in->echo_writes = vx.echo_writes;
  memcpy(in->reg, vx.reg, sizeof in->reg);
  run->len[q] = (uint8_t)n;
  run->widx[q + 1] = (uint16_t)o;
  run->r.nr = q + 1;

  memmove(&vx.w[0], &vx.w[k], sizeof vx.w[0] * (vx.nw - k));
  vx.nw -= k;
  vx.r0 += n;
  g_yvox_rounds++;
  if (n != SNESRECOMP_YMIX_ROUND) g_yvox_short++;
}
/* Every posted sample into rounds (the last one short if it must be). */
static void vox_flush(void) {
  while (vx.posted != vx.r0) {
    const uint32_t left = vx.posted - vx.r0;
    vox_round(left < SNESRECOMP_YMIX_ROUND ? left : SNESRECOMP_YMIX_ROUND);
  }
}
/* The voices brought to every posted sample, their rounds to the mixer. */
static void vox_drain(void) {
  vox_flush();
  vox_submit();
  vox_collect(true);
}
/* And the voices fetched (vx.st). */
static void vox_sync(void) {
  vox_drain();
  yvox_x_state(&vx.st);
  memcpy(vx.st.reg, vx.reg, sizeof vx.reg);
  g_yvox_syncs++;
}
/* At a stop: the writes made at the last posted sample too (a round of no
 * samples, on the fetched state: they change it, nothing is mixed). */
static void vox_settle(void) {
  vox_sync();
  if (!vx.nw) return;
  static DvWrite dw[kVoxWrites];
  static DspFeVoiceRound round[8];
  for (uint32_t k = 0; k < vx.nw; k++) {
    dw[k].s = 0; dw[k].reg = vx.w[k].reg; dw[k].val = vx.w[k].val; dw[k].pad = 0;
    vox_echo_reg(vx.w[k].reg, vx.w[k].val);
    if (vx.w[k].reg < 0x80) vx.reg[vx.w[k].reg] = vx.w[k].val;
  }
  const DvMem m = {y.aram, NULL, 0, 0, 0, NULL};
  dv_round(&vx.st, &m, vx.r0, dw, (int)vx.nw, 0, round);
  vx.nw = 0;
}
static void vox_start(const Dsp *d, uint32_t at) {
  DvState st;
  dv_init(&st, d);
  memcpy(vx.reg, st.reg, sizeof vx.reg);
  vx.nw = 0; vx.r0 = vx.posted = at;
  vx.esa = d->echoBufferAdr; vx.delay = d->echoDelay;
  vx.index = d->echoBufferIndex; vx.remain = d->echoRemain;
  vx.echo_writes = (d->ram[0x6c] & 0x20) == 0;
  vx.filling = vx.done = 0;
  s_vrun[0].r.nr = 0; s_vrun[0].widx[0] = 0;
  yvox_x_start(&st, y.aram);
}
static void vox_post(const ApuDspLogEntry *log, uint32_t n, uint32_t samples) {
  const uint32_t base = vx.posted;
  for (uint32_t i = 0; i < n; i++) {
    if (log[i].isReg != 1) continue;
    if (vx.nw == kVoxWrites) {   /* (full: what is posted goes into rounds) */
      g_yvox_writes_full++;
      vx.posted = base + log[i].tag;
      vox_flush();
    }
    vx.w[vx.nw].t = base + log[i].tag; vx.w[vx.nw].reg = (uint8_t)log[i].adr; vx.w[vx.nw].val = log[i].val;
    vx.nw++;
  }
  vx.posted = base + samples;
  while (vx.posted - vx.r0 >= SNESRECOMP_YMIX_ROUND) vox_round(SNESRECOMP_YMIX_ROUND);
  if (s_vrun[vx.filling % kYvoxSlots].r.nr >= kVoxBatch) vox_submit();
  vox_collect(false);
}
/* The S-DSP as it is at the last posted sample, every write posted made,
 * into `d` (the registers and what they decode to, the voices, the echo
 * ring's position): for the earless DSP to start from when a read wakes
 * it (apu.c). The voices come from the executor's state at the end of
 * the runs posted (a wait for those runs, not for the mixer), stepped
 * through the rest by the model, through the ledger. */
static void vox_export(Dsp *d);
void apu_yellow_vox_dsp_now(Dsp *d) {
  vox_submit();
  vox_collect(true);
  static DvState c;
  yvox_x_state(&c);
  memcpy(c.reg, vx.reg, sizeof vx.reg);
  const uint16_t esa = vx.esa, delay = vx.delay, index = vx.index, remain = vx.remain;
  const bool ew = vx.echo_writes;
  const uint32_t n = vx.posted - vx.r0;
  static DvWrite dw[kVoxWrites];
  static DspFeVoiceRound tmp[8];
  uint32_t k = 0, at = 0;
  for (; k < vx.nw && (int32_t)(vx.w[k].t - vx.posted) <= 0; k++) {
    const uint32_t s = vx.w[k].t - vx.r0;
    dw[k].s = (uint8_t)s; dw[k].reg = vx.w[k].reg; dw[k].val = vx.w[k].val; dw[k].pad = 0;
    vox_echo_advance(s - at); at = s;
    vox_echo_reg(vx.w[k].reg, vx.w[k].val);
  }
  vox_echo_advance(n - at);
  const DvMem m = vox_mem();
  dv_round(&c, &m, vx.r0, dw, (int)k, (int)n, tmp);
  memcpy(d, &y.shadow, offsetof(Dsp, sampleBuffer));
  const DvState keep = vx.st;
  vx.st = c;
  vox_export(d);   /* (the voices, ENDX, the parity and the echo ring's position just reached) */
  vx.st = keep;
  vx.esa = esa; vx.delay = delay; vx.index = index; vx.remain = remain; vx.echo_writes = ew;
  g_yvox_wakes++;
}

/* The voices' state into the Dsp (as dsp_fe_export does the front end's). */
static void vox_export(Dsp *d) {
  d->evenCycle = !vx.st.odd;
  d->echoBufferIndex = vx.index; d->echoRemain = vx.remain;
  uint8_t pmod = 0;
  for (int i = 0; i < 8; i++) {
    const DvVoice *v = &vx.st.v[i];
    DspChannel *c = &d->channel[i];
    if (v->pmod) { pmod |= (uint8_t)(1u << i); continue; }
    c->pitchCounter = v->counter; c->decodeOffset = v->offset; c->previousFlags = v->prev_flags;
    c->keyOn = v->key_on; c->keyOff = v->key_off;
    c->gain = v->gain; c->rateCounter = v->rate_counter; c->adsrState = v->state;
    d->ram[i << 4 | 8] = (uint8_t)(v->gain >> 4);
  }
  d->ram[0x7c] = (uint8_t)((d->ram[0x7c] & pmod) | (vx.st.endx & ~pmod));
}

#ifndef YVOX_EXEC_EXTERNAL
/* ---- The voices' executor in C: the model, run at once ------------------ */
static struct {
  DvState st;
  const uint8_t *aram;
  DspFeVoiceRound out[kYvoxSlots][kYvoxRunRounds][8];
} xv;
void yvox_x_start(const DvState *st, const uint8_t *aram) { xv.st = *st; xv.aram = aram; }
void yvox_x_submit(int slot, const YvoxRun *r) {
  const DvMem m = {xv.aram, (const DvLedgerEntry *)apu_host_uncached(g_apu_ledger), g_apu_ledger_head,
                   g_apu_ledger_tail, APU_LEDGER_LEN - 1, (const uint32_t *)apu_host_uncached(g_apu_ledger_line)};
  uint32_t s0 = r->s0;
  for (int q = 0; q < r->nr; q++) {
    dv_round(&xv.st, &m, s0, &r->w[r->widx[q]], r->widx[q + 1] - r->widx[q], r->len[q], xv.out[slot][q]);
    s0 += r->len[q];
  }
}
bool yvox_x_done(int slot) { (void)slot; return true; }
void yvox_x_wait(int slot) { (void)slot; }
void yvox_x_round(int slot, int q, DspFeVoiceRound out[8]) { memcpy(out, xv.out[slot][q], sizeof xv.out[0][0]); }
void yvox_x_state(DvState *st) { *st = xv.st; }
#endif
#endif

void apu_yellow_mix_attach(DspFrontEnd *fe, Dsp *dsp, uint8_t *aram) {
#if SNESRECOMP_YELLOW_VOX
  (void)fe; (void)on_round;   /* (the rounds are the back end's own) */
  if (!y.running) { y.dsp = dsp; y.aram = aram; }
#else
  y.fe = fe; y.dsp = dsp; y.aram = aram;
  dsp_fe_rounds_from(fe, SNESRECOMP_YMIX_ROUND, on_round);
#endif
}

void apu_yellow_mix_poke(uint32_t sample, uint16_t adr, uint8_t val) {
  g_ymix_pokes++;
  if (y.npoke == kYmixPokes) {
    /* Full: bring the mixer to the oldest one's sample if the front end
     * is there, so that it goes in in order; else it goes in early. */
    apu_yellow_wait(y.poke[0].sample);
    if (y.npoke == kYmixPokes) {
      g_ymix_over++;
      ymix_x_wait(y.sent);
      ymix_x_poke(y.poke[0].adr, y.poke[0].val);
      memmove(&y.poke[0], &y.poke[1], sizeof y.poke[0] * (kYmixPokes - 1));
      y.npoke--;
    }
  }
  y.poke[y.npoke].sample = sample; y.poke[y.npoke].adr = adr; y.poke[y.npoke].val = val;
  y.npoke++;
}

void apu_yellow_start(const Dsp *dsp, uint8_t *aram, uint32_t at, uint8_t untracked, uint8_t conflict) {
  (void)untracked; (void)conflict;
  y.dsp = (Dsp *)dsp; y.aram = aram;
  mix_start(at);
#if SNESRECOMP_YELLOW_VOX
  vox_start(dsp, at);
#endif
}

void apu_yellow_post(const ApuDspLogEntry *log, uint32_t n, uint32_t samples) {
  (void)samples;
  for (uint32_t i = 0; i < n; i++)
    if (log[i].isReg == 1) dsp_write(&y.shadow, (uint8_t)log[i].adr, log[i].val);
#if SNESRECOMP_YELLOW_VOX
  vox_post(log, n, samples);
#endif
  reap();
}

uint32_t apu_yellow_progress(void) { if (y.running) reap(); return y.progress; }

/* Every sample before `sample` in the ring: the round in the making is
 * ended short if the front end has those samples. */
/* The SPC's stores that no round has taken, made before `sample` or at
 * it: every round up to them is done, so they go in now. */
static void pokes_now(uint32_t sample) {
  uint32_t keep = 0;
  for (uint32_t i = 0; i < y.npoke; i++) {
    if ((int32_t)(y.poke[i].sample - sample) > 0) y.poke[keep++] = y.poke[i];
    else ymix_x_poke(y.poke[i].adr, y.poke[i].val);
  }
  y.npoke = keep;
}
void apu_yellow_wait(uint32_t sample) {
  if (!y.running) return;
#if SNESRECOMP_YELLOW_VOX
  if ((int32_t)(sample - y.covered) > 0) vox_drain();
#else
  if ((int32_t)(sample - y.covered) > 0 && y.fe && (int32_t)(y.fe->now - y.covered) > 0) dsp_fe_round_flush(y.fe);
#endif
  ymix_x_wait(y.sent);
  reap();
  if (y.npoke && (int32_t)(sample - y.covered) >= 0) pokes_now(sample);
}

const ApuYellowRegs *apu_yellow_regs(void) {
  /* (ENVX and ENDX of a tracked voice are the front end's, which the
   * runner asks itself; OUTX is not kept: 0.) */
  g_ymix_outx_reads++;
  memset(&y.regs, 0, sizeof y.regs);
#if SNESRECOMP_YELLOW_VOX
  /* (as of the rounds made: every posted sample, after a wait) */
  vox_sync();
  for (int i = 0; i < 8; i++) y.regs.envx[i] = dv_envx(&vx.st, i);
  y.regs.endx = dv_endx(&vx.st);
#else
  if (y.fe) y.regs.endx = y.fe->endx;
#endif
  y.regs.at = y.progress;
  return &y.regs;
}

void apu_yellow_stop(Dsp *dsp) {
  if (!y.running) return;
  DspFrontEnd *fe = y.fe;
#if SNESRECOMP_YELLOW_VOX
  vox_settle();
#endif
  if (fe) dsp_fe_round_flush(fe);
  ymix_x_wait(y.sent);
  reap();
  if (y.npoke) pokes_now(y.covered + 0x40000000u);   /* (all of them) */
  DspMixVoice v[8];
  DspMixBus bus;
  ymix_x_stop(v, &bus);
  /* The registers and what they decode to; then what the front end
   * tracks; then the mixer's own. */
  memcpy(dsp->ram, y.shadow.ram, offsetof(Dsp, sampleBuffer) - offsetof(Dsp, ram));
#if SNESRECOMP_YELLOW_VOX
  vox_export(dsp);
#else
  if (fe) dsp_fe_export(fe, dsp);
#endif
  for (int c = 0; c < 8; c++) {
    DspChannel *ch = &dsp->channel[c];
    for (int i = 0; i < 19; i++) ch->decodeBuffer[i] = v[c].w[i];
    ch->old = v[c].old; ch->older = v[c].older;
    ch->sampleOut = 0;
    dsp->ram[c << 4 | 9] = 0;
  }
  dsp->firBufferIndex = 0;
  dsp->firBufferL[0] = dsp->firBufferR[0] = 0;
  for (int i = 0; i < 7; i++) { dsp->firBufferL[1 + i] = bus.fir_l[i]; dsp->firBufferR[1 + i] = bus.fir_r[i]; }
  dsp->noiseSample = bus.noise; dsp->noiseCounter = bus.noise_count;
  y.dsp = dsp;
  y.running = false;
}

void apu_yellow_discard(void) {
  if (y.running) { ymix_x_wait(y.sent); DspMixVoice v[8]; DspMixBus b; ymix_x_stop(v, &b); }
  y.running = false; y.npoke = 0;
}

bool apu_yellow_running(void) { return y.running; }

const int16_t *apu_yellow_ring(uint32_t *mask) { *mask = APU_STREAM_RING - 1; return y.ring; }

uint32_t apu_yellow_publish(void) { if (y.running) reap(); return y.progress; }

#ifndef YMIX_EXEC_EXTERNAL
/* ---- The executor in C: the model, run as late as it may ---------------- */
void *apu_host_uncached(void *p) { return p; }

enum { kQueue = 8 };
static struct {
  DspMixVoice v[8];
  DspMixBus bus;
  uint8_t *aram;
  YmixRound q[kQueue];
  int16_t out[kQueue][2 * kDspMixRoundMax];
  uint32_t queued, done, released;
} x;

static void x_run_one(void) {
  const YmixRound *r = &x.q[x.done % kQueue];
  static int16_t bus[4][kDspMixRoundMax], noise[kDspMixRoundMax], win[kDspMixWindow];
  static int32_t cl[kDspMixRoundMax], cr[kDspMixRoundMax];
  for (int i = 0; i < r->npoke_before; i++) x.aram[r->poke[i].adr] = r->poke[i].val;
  memset(bus, 0, sizeof bus);
  if (r->noise) dsp_mix_noise(&x.bus, r->flg, r->len, noise);
  for (int k = 0; k < r->ncmd; k++) {
    const YmixCmd *c = &r->cmd[k];
    DspMixVoice *v = &x.v[c->voice];
    uint16_t at[kDspMixMaxBlocks];
    for (int b = 0; b < c->nblocks; b++) at[b] = (uint16_t)(9 * b);
    if (c->key_on) dsp_mix_key_on(v);
    dsp_mix_decode(v, r->blocks[c->blk], at, c->nblocks, win, true);
    if (c->to > c->from) {
      if (c->noise) dsp_mix_voice_noise(noise, c->from, c->to, c->g0, c->dg, c->vol_l, c->vol_r, cl, cr);
      else dsp_mix_voice(win, c->pos, c->step, c->from, c->to, c->g0, c->dg, c->vol_l, c->vol_r, cl, cr);
      dsp_mix_add(bus, cl, cr, c->from, c->to, c->echo);
    }
    dsp_mix_keep(v, win, c->nblocks);
  }
  dsp_mix_output(&x.bus, x.aram, &r->out, bus, x.out[x.done % kQueue]);
  for (int i = r->npoke_before; i < r->npoke; i++) x.aram[r->poke[i].adr] = r->poke[i].val;
  x.done++;
}

void ymix_x_start(const DspMixVoice v[8], const DspMixBus *bus, uint8_t *aram) {
  memcpy(x.v, v, sizeof x.v); x.bus = *bus; x.aram = aram;
  x.queued = x.done = x.released = 0;
}
void ymix_x_round(const YmixRound *r) {
  /* (a slot is free once its round is done and its output taken) */
  while (x.queued - x.released == kQueue) {
    if (x.done == x.released) x_run_one();
    reap();
  }
  x.q[x.queued % kQueue] = *r;
  x.queued++;
}
uint32_t ymix_x_done(void) { return x.done; }
void ymix_x_wait(uint32_t rounds) { while ((int32_t)(rounds - x.done) > 0 && x.done != x.queued) x_run_one(); }
const int16_t *ymix_x_out(uint32_t round) { return x.out[round % kQueue]; }
void ymix_x_release(uint32_t rounds) { x.released = rounds; }
void ymix_x_stop(DspMixVoice v[8], DspMixBus *bus) { memcpy(v, x.v, sizeof x.v); *bus = x.bus; }
void ymix_x_poke(uint16_t adr, uint8_t val) { x.aram[adr] = val; }
uint32_t ymix_x_ticks(void) { return 0; }
#endif

#endif
