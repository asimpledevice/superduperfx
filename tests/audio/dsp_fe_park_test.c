/* The S-DSP front end's parked voices (runner/src/snes/dsp_frontend.h,
 * "Parked voices") against the C S-DSP, twice over:
 *
 *   A, the S-DSP itself: it gets every register write. The front end must
 *   agree with it on every tracked voice's ENDX bit at every sample, parked
 *   or not, and on the counter, block address and flags of every voice
 *   that is not parked.
 *
 *   B, the back end as the front end drives it: it gets the register
 *   writes less the pitch writes of parked voices, plus what on_park and
 *   on_state ask for at their samples. It must decode exactly the blocks
 *   the front end reports, that is what keeps the block records in step;
 *   its output must be A's, sample for sample; and so must the place and
 *   the decoder's last two samples of every voice that is not parked (the
 *   latter, just after a key on, only once its first block is decoded).
 *
 * Sound RAM is random, and stores are made into it while it plays (each
 * announced by dsp_fe_touch, as the host does), many of them into the
 * blocks and directory entries of parked voices. The host's permission to
 * park comes and goes. Echo writes are off: the host allows no parks with
 * them on. Exits non-zero on any difference. */
#ifndef SNESRECOMP_FE_SKIP
#define SNESRECOMP_FE_SKIP 0
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dsp.h"
#include "dsp_frontend.h"

int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
extern uint32_t g_dsp_fe_walks_kept, g_dsp_fe_parks, g_dsp_fe_ghost_ends, g_dsp_fe_walk_stores, g_dsp_fe_walks_refused;

static uint32_t s_rng = 0x1D872B41u;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }

static uint8_t s_aram[0x10000];
static struct { int voice; uint32_t sample; } s_blk[64];
static int s_nblk;
static void on_block(void *ctx, int voice, uint32_t sample, uint16_t start, const uint8_t b[9]) {
  (void)ctx; (void)start; (void)b;
  if (s_nblk < 64) { s_blk[s_nblk].voice = voice; s_blk[s_nblk].sample = sample; }
  s_nblk++;
}
/* What on_park and on_state ask for, for B at their samples (field -1: the pitch). */
static struct { uint32_t sample; int voice, field; uint16_t value; } s_q[256];
static int s_nq;
static uint32_t s_unparks, s_handed;
static void queue(int voice, uint32_t sample, int field, uint16_t value) {
  if (s_nq < 256) { s_q[s_nq].sample = sample; s_q[s_nq].voice = voice; s_q[s_nq].field = field; s_q[s_nq].value = value; s_nq++; }
}
static void on_park(void *ctx, int voice, uint32_t sample, bool parked, uint16_t pitch) {
  (void)ctx;
  queue(voice, sample, -1, pitch);
  if (!parked) s_unparks++;
}
static void on_state(void *ctx, int voice, uint32_t sample, int field, uint16_t value) {
  (void)ctx;
  queue(voice, sample, field, value);
  if (field == DSP_FE_OLD) s_handed++;
}
static int flush(Dsp *b, uint32_t upto) {
  int late = 0, keep = 0;
  for (int i = 0; i < s_nq; i++) {
    if (s_q[i].sample > upto) { s_q[keep++] = s_q[i]; continue; }
    if (s_q[i].sample != upto) late++;
    DspChannel *c = &b->channel[s_q[i].voice];
    const uint16_t v = s_q[i].value;
    switch (s_q[i].field) {
      case -1:
        dsp_write(b, (uint8_t)(s_q[i].voice << 4 | 2), (uint8_t)v);
        dsp_write(b, (uint8_t)(s_q[i].voice << 4 | 3), (uint8_t)(v >> 8));
        break;
      case DSP_FE_COUNTER: c->pitchCounter = v; break;
      case DSP_FE_OFFSET: c->decodeOffset = v; break;
      case DSP_FE_FLAGS: c->previousFlags = (uint8_t)v; break;
      case DSP_FE_OLD: c->old = (int16_t)v; break;
      case DSP_FE_OLDER: c->older = (int16_t)v; break;
    }
  }
  s_nq = keep;
  return late;
}

static void random_state(Dsp *d) {
  memset(d, 0, sizeof *d);
  d->apu_ram = s_aram;
  dsp_reset(d);
  d->apu_ram = s_aram;
  for (int r = 0; r < 0x80; r++) {
    uint8_t v = (uint8_t)rnd();
    if (r == 0x2d) v = (rnd() % 8 == 0) ? v : 0;
    if (r == 0x4c) v &= (uint8_t)rnd();
    if (r == 0x5c) v |= (uint8_t)rnd();               /* most voices keyed off: they fall silent */
    if (r == 0x6c) v = (uint8_t)((v & 0x7f) | 0x20);   /* (echo writes off) */
    dsp_write(d, (uint8_t)r, v);
  }
  for (int c = 0; c < 8; c++) {
    DspChannel *ch = &d->channel[c];
    ch->pitchCounter = (uint16_t)rnd();
    ch->decodeOffset = (uint16_t)rnd();
    ch->previousFlags = rnd() & 3;
    ch->old = (int16_t)((int16_t)rnd() >> 1);
    ch->older = (int16_t)((int16_t)rnd() >> 1);
    if (rnd() % 4 == 0) ch->pitch = (uint16_t)(rnd() & 0x3fff);
    if (rnd() % 16 == 0) ch->pitch = 0;
  }
  d->evenCycle = rnd() & 1;
}

#define FAIL(...) do { if (fails < 5) printf(__VA_ARGS__); fails++; } while (0)

#if SNESRECOMP_FE_SKIP
/* Skipped voices (dsp_frontend.h): a made-up table of variables, a quarter
 * of the bytes of pages $00-$3F. */
uint8_t g_spc_var_pages[32];
uint16_t g_spc_vars[0x4000];
uint32_t g_spc_vars_n;
static uint8_t s_isvar[0x10000];
static void make_vars(void) {
  for (uint32_t a = 0; a < 0x4000; a++)
    if (rnd() % 4 == 0) { g_spc_vars[g_spc_vars_n++] = (uint16_t)a; s_isvar[a] = 1; g_spc_var_pages[a >> 11] |= (uint8_t)(1u << (a >> 8 & 7)); }
}
/* Do the voice's way to its sample's end and the way round its loop both pass a header that is a variable? */
static bool ends_by_vars(const Dsp *d, int c) {
  uint16_t at = d->channel[c].decodeOffset;
  const uint16_t p = (uint16_t)(d->dirPage + 4 * d->channel[c].srcn);
  bool end = d->channel[c].previousFlags & 1;
  bool seen = false;
  for (int left = end ? 1 : 2, n = 0; n < 20000; n++) {
    if (end) { at = (uint16_t)(s_aram[(uint16_t)(p + 2)] | s_aram[(uint16_t)(p + 3)] << 8); end = false; }
    if (s_isvar[at]) seen = true;
    if (seen || (s_aram[at] & 1)) { if (!seen) return false; if (!--left) return true; seen = false; end = true; }
    at = (uint16_t)(at + 9);
  }
  return false;
}
#endif

int main(void) {
  static Dsp a, b;
  static DspFrontEnd fe;
  int fails = 0;
  uint32_t skipped_samples = 0, off_endx = 0;
#if SNESRECOMP_FE_SKIP
  make_vars();
#endif
  uint32_t samples_total = 0, blocks_total = 0, endx_checks = 0, parked_samples = 0, endx_parked_set = 0, stores = 0;
  for (int t = 0; t < 3000 && fails < 5; t++) {
    /* Sound RAM: random, with end flags as rare as in samples in some runs
     * (long walks to the end) and as common as chance in others. */
    const int rare = t % 3;
    for (int i = 0; i < 0x10000; i++) {
      s_aram[i] = (uint8_t)rnd();
      if (rare && (rnd() % (rare == 1 ? 8 : 64))) s_aram[i] &= 0xfe;
    }
    const int storing = t % 5;   /* (0: no stores) */
    random_state(&a);
    if (t & 1) {   /* a directory of few starts and loops, in any pairing: the same note keyed on again, and one like it */
      uint16_t at[5];
      for (int k = 0; k < 5; k++) at[k] = (uint16_t)rnd();
      for (int e = 0; e < 256; e++) {
        const uint16_t p = (uint16_t)(a.dirPage + 4 * e), st = at[rnd() % 2], lo = at[2 + rnd() % 3];
        s_aram[p] = (uint8_t)st; s_aram[(uint16_t)(p + 1)] = (uint8_t)(st >> 8);
        s_aram[(uint16_t)(p + 2)] = (uint8_t)lo; s_aram[(uint16_t)(p + 3)] = (uint8_t)(lo >> 8);
      }
    }
    b = a;
    bool skip[8] = {0}, off[8] = {0}, hist[8] = {0};   /* skipped; not where the S-DSP has it since; its history still owed */
    const uint32_t base = rnd() % 1000;
    dsp_fe_init(&fe, &a, s_aram, base, on_block, NULL);
    fe.on_park = on_park;
    fe.on_state = on_state;
    fe.may_park = true;
    fe.may_skip = t & 1;   /* (every other test: skipped voices outlast the host's no to parks) */
    s_nq = 0;
    const uint32_t n = 600 + rnd() % 3000;
    for (uint32_t k = 0; k < n && fails < 5; k++) {
      const uint32_t s = base + k;
      const int writes = rnd() % 16 == 0 ? 1 + rnd() % 3 : 0;
      for (int w = 0; w < writes; w++) {
        dsp_fe_advance(&fe, s);
        static const uint8_t timing[] = {0x02, 0x03, 0x02, 0x03, 0x04, 0x4c, 0x4c, 0x5c, 0x7c, 0x7c, 0x5d, 0x2d,
                                         0x05, 0x06, 0x07, 0x6c};
        uint8_t r = timing[rnd() % sizeof timing];
        if (r < 0x0c) r = (uint8_t)(r | (rnd() % 8) << 4);
        uint8_t v = (uint8_t)rnd();
        if (r == 0x2d) v &= (rnd() % 8 == 0) ? 0xff : 0;
        if (r == 0x4c) v &= (uint8_t)rnd();
        if (r == 0x5c) v |= (uint8_t)rnd();
        if (r == 0x6c && (rnd() & 7)) v &= 0x7f;
        if (r == 0x6c) v |= 0x20;
        if (r == 0x5d && (rnd() & 3)) continue;        /* (the directory seldom moves) */
        dsp_write(&a, r, v);
        dsp_fe_write(&fe, r, v);
        if (flush(&b, s)) FAIL("test %d sample %u: a park's write came late\n", t, k);
        if (!(r < 0x80 && ((r & 0xf) == 2 || (r & 0xf) == 3) && dsp_fe_parked(&fe, r >> 4))) dsp_write(&b, r, v);
      }
      if (storing && rnd() % 64 == 0) {   /* a store: anywhere, or where some voice is or will be */
        dsp_fe_advance(&fe, s);
        const DspFeVoice *v = &fe.v[rnd() % 8];
        uint16_t adr = (uint16_t)rnd();
        const uint32_t kind = rnd() % 8;
        if (kind < 2) adr = (uint16_t)(fe.dir + 4 * v->srcn + rnd() % 4);
        else if (kind < 7 && v->walk)
          adr = (uint16_t)((rnd() & 1 && v->w.leg ? v->w.base + 9 * (rnd() % v->w.leg) : v->w.loop + 9 * (rnd() % v->w.len)) +
                           (rnd() & 1 ? rnd() % 9 : 0));
        else if (kind < 7) adr = (uint16_t)(v->offset + rnd() % 64);
        dsp_fe_touch(&fe, adr);
        if (flush(&b, s)) FAIL("test %d sample %u: a park's write came late\n", t, k);
        s_aram[adr] = (uint8_t)rnd();
        stores++;
      }
      if (rnd() % 512 == 0) {   /* the host's word */
        dsp_fe_advance(&fe, s);
        fe.may_park = !fe.may_park || rnd() % 2;
        if (!fe.may_park) { if (fe.may_skip) dsp_fe_unwalk_all(&fe); else dsp_fe_unpark_all(&fe); }
      }
      bool dec[8];
      s_nblk = 0;
      dsp_fe_advance(&fe, s + 1);
      /* (a park ends at the sample of its key on, s: before B runs it; a
       * park starts after the sample, s + 1) */
      if (flush(&b, s)) FAIL("test %d sample %u: a park's write came late\n", t, k);
      for (int c = 0; c < 8; c++) dec[c] = (uint32_t)b.channel[c].pitchCounter + b.channel[c].pitch > 0xffff;
      dsp_cycle(&a);
      dsp_cycle(&b);
      if (flush(&b, s + 1)) FAIL("test %d sample %u: a park's write came late\n", t, k);
      samples_total++;
      /* B: the sound, and the blocks. */
      { const uint32_t w = (a.sampleWrite - 1) & (DSP_SAMPLE_RING - 1), x = (b.sampleWrite - 1) & (DSP_SAMPLE_RING - 1);
        if (a.sampleBuffer[w * 2] != b.sampleBuffer[x * 2] || a.sampleBuffer[w * 2 + 1] != b.sampleBuffer[x * 2 + 1])
          FAIL("test %d sample %u: output %d %d, the S-DSP's %d %d\n", t, k, b.sampleBuffer[x * 2], b.sampleBuffer[x * 2 + 1],
               a.sampleBuffer[w * 2], a.sampleBuffer[w * 2 + 1]);
        a.sampleRead = a.sampleWrite; b.sampleRead = b.sampleWrite; }
      int want = 0, got = 0;
      for (int c = 0; c < 8; c++) want += dec[c] && dsp_fe_tracked(&fe, c);
      for (int i = 0; i < s_nblk && i < 64; i++) {
        if (!dsp_fe_tracked(&fe, s_blk[i].voice)) continue;
        got++;
        if (s_blk[i].sample != s || !dec[s_blk[i].voice])
          FAIL("test %d sample %u voice %d: a block the back end does not decode\n", t, k, s_blk[i].voice);
      }
      if (got != want) FAIL("test %d sample %u: %d blocks, the back end decodes %d\n", t, k, got, want);
      blocks_total += (uint32_t)got;
      for (int c = 0; c < 8; c++) {
        const DspChannel *ca = &a.channel[c], *cb = &b.channel[c];
        const DspFeVoice *v = &fe.v[c];
#if SNESRECOMP_FE_SKIP
        {
          DspChannel *const cw = &b.channel[c];
          const bool now = v->parked && !v->walk;
          if (now && !skip[c] && !off[c] && !ends_by_vars(&a, c)) FAIL("test %d sample %u voice %d: skipped, but its sample's end is no variable\n", t, k, c);
          skip[c] = now;
          if (now) { off[c] = true; skipped_samples++; }
          if (hist[c]) { cw->old = ca->old; cw->older = ca->older; hist[c] = v->owes; }   /* (paid after the key on: as below) */
          if (off[c]) {
            /* (the decoder's last two samples of a voice not read: another
             * difference there may be, not to spread into the next note here) */
            cw->old = ca->old; cw->older = ca->older;
            if (!v->parked && ca->decodeOffset == cb->decodeOffset && ca->pitchCounter == cb->pitchCounter && ca->previousFlags == cb->previousFlags &&
                (!dsp_fe_tracked(&fe, c) || (fe.endx >> c & 1) == (a.ram[0x7c] >> c & 1))) { off[c] = false; hist[c] = v->owes; }
            else {   /* silent on both sides, and the front end is with the back end */
              if (ca->gain || ca->adsrState != 4 || cb->gain || v->gain) FAIL("test %d sample %u voice %d: heard, and not in its place\n", t, k, c);
              if (!now && dsp_fe_tracked(&fe, c) && (dsp_fe_counter(&fe, c) != cb->pitchCounter || v->offset != cb->decodeOffset || v->prev_flags != cb->previousFlags))
                FAIL("test %d sample %u voice %d: after a skip, the front end (%04x %04x %u) and the back end (%04x %04x %u) differ\n", t, k, c,
                     dsp_fe_counter(&fe, c), v->offset, v->prev_flags, cb->pitchCounter, cb->decodeOffset, cb->previousFlags);
              off_endx += (fe.endx >> c & 1) != (a.ram[0x7c] >> c & 1);
              continue;
            }
          }
        }
#endif
        if (v->parked) {
          parked_samples++;
          if (cb->pitch || ca->gain || ca->adsrState != 4)
            FAIL("test %d sample %u voice %d: parked with pitch %04x gain %03x state %u\n", t, k, c, cb->pitch, ca->gain, ca->adsrState);
        } else if (ca->pitchCounter != cb->pitchCounter || ca->decodeOffset != cb->decodeOffset ||
                   ca->previousFlags != cb->previousFlags ||
                   (!v->owes && (ca->old != cb->old || ca->older != cb->older)) || ca->pitch != cb->pitch) {
          FAIL("test %d sample %u voice %d: counter %04x offset %04x flags %u old %d older %d, the S-DSP's %04x %04x %u %d %d\n",
               t, k, c, cb->pitchCounter, cb->decodeOffset, cb->previousFlags, cb->old, cb->older, ca->pitchCounter,
               ca->decodeOffset, ca->previousFlags, ca->old, ca->older);
        }
        if (!dsp_fe_tracked(&fe, c)) continue;
        dsp_fe_env_sync(&fe, c);
        if ((!v->parked && (dsp_fe_counter(&fe, c) != ca->pitchCounter || v->offset != ca->decodeOffset ||
                            v->prev_flags != ca->previousFlags || v->pitch != ca->pitch)) ||
            v->key_on != ca->keyOn || v->gain != ca->gain || v->state != ca->adsrState)
          FAIL("test %d sample %u voice %d%s: front end counter %04x offset %04x flags %u gain %03x state %u, the S-DSP's %04x %04x %u %03x %u\n",
               t, k, c, v->parked ? " (parked)" : "", dsp_fe_counter(&fe, c), v->offset, v->prev_flags, v->gain, v->state,
               ca->pitchCounter, ca->decodeOffset, ca->previousFlags, ca->gain, ca->adsrState);
        endx_checks++;
        if (v->parked && (fe.endx >> c & 1)) endx_parked_set++;
        if ((fe.endx >> c & 1) != (a.ram[0x7c] >> c & 1))
          FAIL("test %d sample %u voice %d%s: ENDX %u, the S-DSP's %u\n", t, k, c,
               v->parked ? " (parked)" : "", fe.endx >> c & 1, a.ram[0x7c] >> c & 1);
      }
    }
  }
  printf("parked voices: %u samples, %u blocks, %u stores, %u parks, %u walks not used, %u dropped by a store; %u parks ended (%u with the decoder's samples); "
         "%u voice-samples parked, %u walks kept over a key on\n", samples_total, blocks_total, stores, g_dsp_fe_parks, g_dsp_fe_walks_refused,
         g_dsp_fe_walk_stores, s_unparks, s_handed, parked_samples, g_dsp_fe_walks_kept);
  printf("ENDX against the S-DSP: %u checks (%u of a parked voice with the bit set), %u bits set by the walk\n",
         endx_checks, endx_parked_set, g_dsp_fe_ghost_ends);
  if (SNESRECOMP_FE_SKIP) {
    printf("skipped voices: %u voice-samples, %u with another ENDX bit\n", skipped_samples, off_endx);
    if (!skipped_samples || !off_endx) FAIL("no voice was skipped, or none passed an end\n");
  }
  printf("%s\n", fails ? "FAIL" : "PASS");
  return fails ? 1 : 0;
}
