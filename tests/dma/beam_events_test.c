/* Real beam/register implementation; reuse the peripheral-only HDMA stubs. */
#define main hdma_harness_main
#include "hdma_timing_test.c"
#undef main
#include <assert.h>

int main(void) {
  Snes s = {0};
  Dma dma = {0};
  s.dma = &dma;
  s.hdmaBeamOff = true;
  /* Legacy block-clocked polling still supplies its compatibility tick. */
  g_interp_apu_driving = 0;
  s.hPos = 960; s.vPos = 12;
  assert(snes_readReg(&s, 0x4212) == 0x40 && s.hPos == 1024);
  /* An interpreter run advances the beam from its own clocks: a read sees
   * that clock, with no extra 64 clocks. */
  g_interp_apu_driving = 1;
  s.hPos = 960; s.vPos = 12; s.beamMasterLast = 100;
  snes_sync_master_clock(&s, 112);
  assert(snes_readReg(&s, 0x4212) == 0 && s.hPos == 972);
  snes_sync_master_clock(&s, 164);
  assert(snes_readReg(&s, 0x4212) == 0x40 && s.hPos == 1024);
  s.hPos = 1352; s.vPos = 224; s.beamMasterLast = 100;
  s.autoJoyRead = true;
  snes_sync_master_clock(&s, 120);
  assert(snes_readReg(&s, 0x4212) == 0x81);
  assert(s.hPos == 8 && s.vPos == 225 && s.autoJoyTimer == 4216);
  s.autoJoyRead = false; s.autoJoyTimer = 0; s.inVblank = false;
  g_interp_apu_driving = 1;
  /* Every possible intermediate master-clock read remains observable, even
   * though a frame-model host owns the HDMA transfer at HBlank. */
  for (unsigned h = 0; h < 1364; ++h) {
    s.hPos = 0; s.vPos = 12; s.beamMasterLast = 100;
    snes_sync_master_clock(&s, 100 + h);
    assert(s.hPos == h && s.vPos == 12);
    assert((snes_readReg(&s, 0x4212) & 0xc0) == (h >= 1024 ? 0x40 : 0));
    s.hPos = h; s.vPos = 12; s.beamMasterLast = 100;
    snes_sync_master_clock(&s, 100 + 1364 - h + 37);
    assert(s.hPos == 37 && s.vPos == 13);
    assert(s.beamMasterLast == 100 + 1364 - h + 37);
  }
  /* A comparator on either side of HBlank still preempts one clock after
   * the match. The pending master time resumes after the IRQ is disabled. */
  for (unsigned timer = 0; timer < 341; ++timer) {
    s.hPos = 0; s.vPos = 12; s.beamMasterLast = 100;
    s.hIrqEnabled = true; s.hTimer = timer; s.inIrq = false;
    snes_sync_master_clock(&s, 100 + 1400);
    assert(s.hPos == 4 * timer + 1 && s.vPos == 12 && s.inIrq);
    assert(s.beamMasterLast == 100 + 4 * timer + 1);
    assert(snes_readReg(&s, 0x4211) == 0x80 && !s.inIrq);
    s.hIrqEnabled = false;
    snes_sync_master_clock(&s, 100 + 1400);
    assert(s.hPos == 36 && s.vPos == 13);
  }
  /* Keep the existing timer charge when an IRQ consumes a partial span.
   * At h=100 the original HBlank span is 924, not the full 1264 clocks. */
  s.hPos = 100; s.vPos = 12; s.beamMasterLast = 0;
  s.hIrqEnabled = true; s.hTimer = 100; s.autoJoyTimer = 4000;
  snes_advance_master_cycles(&s, 2000);
  assert(s.hPos == 401 && s.vPos == 12 && s.autoJoyTimer == 3076);
  s.hIrqEnabled = false; s.autoJoyTimer = 0;
  s.hPos = 1360; s.vPos = 224; s.autoJoyRead = true;
  snes_advance_master_cycles(&s, 12);
  assert(s.hPos == 8 && s.vPos == 225 && s.inVblank);
  assert(s.rdnmiPending && s.autoJoyTimer == 4216);
  assert((snes_readReg(&s, 0x4212) & 0x81) == 0x81);
  s.autoJoyRead = false;
  s.hPos = 1360; s.vPos = 261;
  snes_advance_master_cycles(&s, 12);
  assert(s.hPos == 8 && s.vPos == 0 && !s.inVblank && !s.rdnmiPending);
  /* One long walk, which steps over lines on which nothing happens, against
   * the same clocks walked a few at a time: every field comes out the same,
   * with any comparator, and with the beam's HDMA on and off. */
  unsigned seed = 7, latched = 0, far = 0;
  #define RND(n) ((seed = seed * 1664525u + 1013904223u) >> 8) % (n)
  for (int t = 0; t < 3000; ++t) {
    Snes a = {0};
    a.dma = &dma;
    a.hPos = RND(1364); a.vPos = RND(262);
    if (RND(5) == 0) a.hPos = 0;
    if (RND(9) == 0) a.vPos = 225;
    a.hdmaBeamOff = RND(4) != 0;
    a.inVblank = a.vPos >= 225;
    a.autoJoyRead = RND(2);
    a.autoJoyTimer = RND(3) ? 0 : RND(4225);
    a.hIrqEnabled = RND(3) == 0; a.vIrqEnabled = RND(2);
    a.hTimer = RND(360); a.vTimer = RND(3) ? RND(262) : (a.vPos + RND(4)) % 262;
    Snes b = a;
    const uint32_t n = RND(3) ? 1 + RND(1364 * 300) : 1 + RND(3000);
    snes_sync_master_clock(&a, n);
    for (uint32_t at = 0; at < n && !b.inIrq;) {
      at += 1 + RND(60);
      if (at > n) at = n;
      snes_sync_master_clock(&b, at);
    }
    assert(a.hPos == b.hPos && a.vPos == b.vPos && a.beamMasterLast == b.beamMasterLast);
    assert(a.inIrq == b.inIrq && a.inVblank == b.inVblank && a.rdnmiPending == b.rdnmiPending);
    assert(a.dbgIrqLatches == b.dbgIrqLatches);
    assert(a.inIrq || a.autoJoyTimer == b.autoJoyTimer);   /* (a latch keeps the charge of its whole span: above) */
    assert(a.dbgIrqMissed == b.dbgIrqMissed && a.dbgIrqOvershot == b.dbgIrqOvershot);
    latched += a.inIrq; far += n > 2 * 1364;
  }
  #undef RND
  assert(latched > 300 && far > 1000);
  puts("beam events: mid-span clocks, HBlank-side IRQs/resume, joypad timer and field latches PASS");
  return 0;
}
