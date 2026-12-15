/* A silent S-DSP back end (SNESRECOMP_YELLOW_NULL), for measuring: it takes
 * the runner's posts and makes no sound, so that what the CPU spends on
 * the rest of sound (the driver, the log, the earless DSP) can be timed
 * without a back end's own work (docs/n64/YELLOW_MIXER.md, "Voices on the
 * RSP"). Not a build to play: the output is silence, the echo ring is
 * never written, and the state handed back at a stop is the registers
 * and, if it is awake, the earless DSP's voices. */
#include <string.h>

#include "apu.h"
#include "dsp.h"
#include "apu_dsp_batch.h"

#if SNESRECOMP_DSP_STREAM && SNESRECOMP_YELLOW_NULL

static struct {
  bool running;
  Dsp shadow;
  uint8_t *aram;
  uint32_t progress;
  ApuYellowRegs regs;
} y;
static int16_t s_ring[APU_STREAM_RING * 4];
uint32_t g_ynull_posts, g_ynull_regs;

void apu_yellow_start(const Dsp *dsp, uint8_t *aram, uint32_t at, uint8_t untracked, uint8_t conflict) {
  (void)untracked; (void)conflict;
  y.aram = aram;
  memcpy(&y.shadow, dsp, offsetof(Dsp, sampleBuffer));
  y.progress = at;
  y.running = true;
}
void apu_yellow_post(const ApuDspLogEntry *log, uint32_t n, uint32_t samples) {
  for (uint32_t i = 0; i < n; i++)
    if (log[i].isReg == 1) dsp_write(&y.shadow, (uint8_t)log[i].adr, log[i].val);
    else if (log[i].isReg == 3) {   /* (the SPC's stores diverted to the S-DSP: the echo ring's lines) */
      /* Through the cache, then the line to memory and out of the cache:
       * a read of the line goes to memory (apu_echo_read_uncached), and
       * the CPU may have fetched the line again meanwhile (the SPC700 can
       * be running code in it), so neither copy may keep the old byte. */
      y.aram[log[i].adr] = log[i].val;
      apu_echo_cache_drop(&y.aram[log[i].adr & ~15u], 16);
    }
  y.progress += samples;
  g_ynull_posts++;
}
uint32_t apu_yellow_progress(void) { return y.progress; }
void apu_yellow_wait(uint32_t sample) { (void)sample; }
const ApuYellowRegs *apu_yellow_regs(void) {
  g_ynull_regs++;
  memset(&y.regs, 0, sizeof y.regs); y.regs.at = y.progress; return &y.regs;
}
void apu_yellow_stop(Dsp *dsp) {
  if (!y.running) return;
  memcpy(dsp->ram, y.shadow.ram, offsetof(Dsp, sampleBuffer) - offsetof(Dsp, ram));
  y.running = false;
}
void apu_yellow_discard(void) { y.running = false; }
bool apu_yellow_running(void) { return y.running; }
const int16_t *apu_yellow_ring(uint32_t *mask) { *mask = APU_STREAM_RING - 1; return s_ring; }
uint32_t apu_yellow_publish(void) { return y.progress; }
#ifndef N64_RSPDSP
void *apu_host_uncached(void *p) { return p; }   /* (host builds; the N64's is snesdsp_rsp.c's) */
#endif

#endif
