/* The S-DSP front end's parked voices (runner/src/snes/dsp_frontend.h,
 * "Parked voices") against the C S-DSP, twice over:
 *
 *   B, the back end as the front end drives it: it gets the driver's
 *   register writes, less the pitch writes of parked voices, plus the pitch
 *   writes on_park asks for at their samples. The front end must agree with
 *   it on every tracked voice's counter, block address, flags, key-on latch
 *   and envelope at every sample, and report exactly the blocks it decodes:
 *   that is what keeps the block records in step.
 *
 *   A, the S-DSP itself: it gets every write. Every tracked voice's ENDX
 *   bit must be A's, parked or not: that is the read-ahead that stands in
 *   for the walk. And a voice that is not parked must be where A's is
 *   (counter, block address, flags): a key on restarts a voice's counter
 *   (dsp_konCounter), so a park leaves no trace once the voice plays again.
 *
 * Sound RAM does not change during a run here, so echo writes are off (the
 * read-ahead reads block headers when it needs them, not at their
 * samples). Exits non-zero on any difference. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dsp.h"
#include "dsp_frontend.h"

int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
extern uint32_t g_dsp_fe_parks, g_dsp_fe_ghost_ends, g_dsp_fe_ghost_blocks;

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
/* on_park's pitch writes, for B at their samples */
static struct { uint32_t sample; int voice; uint16_t pitch; } s_q[64];
static int s_nq;
static bool s_left[8];   /* the voice has left a park in this run */
static uint32_t s_unparks;
static void on_park(void *ctx, int voice, uint32_t sample, bool parked, uint16_t pitch) {
  (void)ctx;
  if (s_nq < 64) { s_q[s_nq].sample = sample; s_q[s_nq].voice = voice; s_q[s_nq].pitch = pitch; s_nq++; }
  if (!parked) { s_left[voice] = true; s_unparks++; }
}
static int flush(Dsp *b, uint32_t upto) {
  int late = 0, keep = 0;
  for (int i = 0; i < s_nq; i++) {
    if (s_q[i].sample > upto) { s_q[keep++] = s_q[i]; continue; }
    if (s_q[i].sample != upto) late++;
    dsp_write(b, (uint8_t)(s_q[i].voice << 4 | 2), (uint8_t)s_q[i].pitch);
    dsp_write(b, (uint8_t)(s_q[i].voice << 4 | 3), (uint8_t)(s_q[i].pitch >> 8));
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
    if (r == 0x6c) v = (uint8_t)((v & 0x7f) | 0x20);   /* (echo writes off: sound RAM stays as it is) */
    dsp_write(d, (uint8_t)r, v);
  }
  for (int c = 0; c < 8; c++) {
    DspChannel *ch = &d->channel[c];
    ch->pitchCounter = (uint16_t)rnd();
    ch->decodeOffset = (uint16_t)rnd();
    ch->previousFlags = rnd() & 3;
    if (rnd() % 4 == 0) ch->pitch = (uint16_t)(rnd() & 0x3fff);
    if (rnd() % 16 == 0) ch->pitch = 0;
  }
  d->evenCycle = rnd() & 1;
}

int main(void) {
  static Dsp a, b;
  static DspFrontEnd fe;
  int fails = 0;
  uint32_t samples_total = 0, blocks_total = 0, endx_checks = 0, parked_samples = 0, endx_parked_set = 0;
  for (int t = 0; t < 3000 && fails < 5; t++) {
    /* Sound RAM: random, with end flags as rare as in samples in some runs
     * (long walks to the end) and as common as chance in others. */
    const int rare = t % 3;
    for (int i = 0; i < 0x10000; i++) {
      s_aram[i] = (uint8_t)rnd();
      if (rare && (rnd() % (rare == 1 ? 8 : 64))) s_aram[i] &= 0xfe;
    }
    random_state(&a);
    b = a;
    const uint32_t base = rnd() % 1000;
    dsp_fe_init(&fe, &a, s_aram, base, on_block, NULL);
    fe.on_park = on_park;
    s_nq = 0;
    memset(s_left, 0, sizeof s_left);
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
        if (flush(&b, s)) { if (fails < 5) printf("test %d sample %u: a park's write came late\n", t, k); fails++; }
        if (!(r < 0x80 && ((r & 0xf) == 2 || (r & 0xf) == 3) && dsp_fe_parked(&fe, r >> 4))) dsp_write(&b, r, v);
      }
      bool dec[8];
      for (int c = 0; c < 8; c++) dec[c] = (uint32_t)b.channel[c].pitchCounter + b.channel[c].pitch > 0xffff;
      s_nblk = 0;
      dsp_fe_advance(&fe, s + 1);
      /* (a park ends at the sample of its key on, s: before B runs it; a
       * park starts after the sample, s + 1) */
      if (flush(&b, s)) { if (fails < 5) printf("test %d sample %u: a park's write came late\n", t, k); fails++; }
      for (int c = 0; c < 8; c++) dec[c] = (uint32_t)b.channel[c].pitchCounter + b.channel[c].pitch > 0xffff;
      dsp_cycle(&a);
      dsp_cycle(&b);
      if (flush(&b, s + 1)) { if (fails < 5) printf("test %d sample %u: a park's write came late\n", t, k); fails++; }
      samples_total++;
      /* B: every tracked voice, and the blocks. */
      for (int c = 0; c < 8; c++) {
        if (!dsp_fe_tracked(&fe, c)) continue;
        const DspChannel *ch = &b.channel[c];
        const DspFeVoice *v = &fe.v[c];
        dsp_fe_env_sync(&fe, c);
        if (dsp_fe_counter(&fe, c) != ch->pitchCounter || v->offset != ch->decodeOffset ||
            v->prev_flags != ch->previousFlags || v->key_on != ch->keyOn || v->pitch != ch->pitch ||
            v->gain != ch->gain || v->state != ch->adsrState) {
          if (fails < 5)
            printf("test %d sample %u voice %d%s: counter %04x/%04x offset %04x/%04x flags %u/%u kon %d/%d "
                   "pitch %04x/%04x gain %03x/%03x state %u/%u\n", t, k, c, v->parked ? " (parked)" : "",
                   dsp_fe_counter(&fe, c), ch->pitchCounter, v->offset, ch->decodeOffset, v->prev_flags,
                   ch->previousFlags, v->key_on, ch->keyOn, v->pitch, ch->pitch, v->gain, ch->gain, v->state,
                   ch->adsrState);
          fails++;
        }
        if (v->parked) {
          parked_samples++;
          if (ch->gain || ch->adsrState != 4) {
            if (fails < 5) printf("test %d sample %u voice %d: parked with gain %03x state %u\n", t, k, c, ch->gain, ch->adsrState);
            fails++;
          }
        }
      }
      int want = 0, got = 0;
      for (int c = 0; c < 8; c++) want += dec[c] && dsp_fe_tracked(&fe, c);
      for (int i = 0; i < s_nblk && i < 64; i++) {
        if (!dsp_fe_tracked(&fe, s_blk[i].voice)) continue;
        got++;
        if (s_blk[i].sample != s || !dec[s_blk[i].voice]) {
          if (fails < 5) printf("test %d sample %u voice %d: a block the back end does not decode\n", t, k, s_blk[i].voice);
          fails++;
        }
      }
      if (got != want) {
        if (fails < 5) printf("test %d sample %u: %d blocks, the back end decodes %d\n", t, k, got, want);
        fails++;
      }
      blocks_total += (uint32_t)got;
      /* A: ENDX, and where a voice that is not parked is. */
      for (int c = 0; c < 8; c++) {
        if (!dsp_fe_tracked(&fe, c)) continue;
        if (!fe.v[c].parked && (dsp_fe_counter(&fe, c) != a.channel[c].pitchCounter || fe.v[c].offset != a.channel[c].decodeOffset ||
                                fe.v[c].prev_flags != a.channel[c].previousFlags)) {
          if (fails < 5)
            printf("test %d sample %u voice %d%s: counter %04x offset %04x flags %u, the S-DSP's %04x %04x %u\n", t, k, c,
                   s_left[c] ? " (was parked)" : "", dsp_fe_counter(&fe, c), fe.v[c].offset, fe.v[c].prev_flags,
                   a.channel[c].pitchCounter, a.channel[c].decodeOffset, a.channel[c].previousFlags);
          fails++;
        }
        endx_checks++;
        if (fe.v[c].parked && (fe.endx >> c & 1)) endx_parked_set++;
        if ((fe.endx >> c & 1) != (a.ram[0x7c] >> c & 1)) {
          if (fails < 5)
            printf("test %d sample %u voice %d%s: ENDX %u, the S-DSP's %u\n", t, k, c,
                   fe.v[c].parked ? " (parked)" : "", fe.endx >> c & 1, a.ram[0x7c] >> c & 1);
          fails++;
        }
      }
    }
  }
  printf("parked voices: %u samples, %u blocks, %u parks, %u left a park; %u voice-samples parked\n",
         samples_total, blocks_total, g_dsp_fe_parks, s_unparks, parked_samples);
  printf("ENDX against the S-DSP: %u checks (%u of a parked voice with the bit set), %u bits set by the read-ahead, "
         "%u blocks walked by header\n", endx_checks, endx_parked_set, g_dsp_fe_ghost_ends, g_dsp_fe_ghost_blocks);
  printf("%s\n", fails ? "FAIL" : "PASS");
  return fails ? 1 : 0;
}
