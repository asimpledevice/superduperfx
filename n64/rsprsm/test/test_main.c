/* Resampler test ROM. Each run: random place in the ring (often across its
 * end), fraction, ratio (0 to the most the microcode takes, often near 1) and
 * length; samples random, with many at the limits. The RSP's output must equal
 * the reference's, and the words round it stay as they were. */
#include <libdragon.h>
#include <string.h>

#include "rsm_layout.h"
#include "rsm_rsp.h"

enum { kRuns = 3000, kMax = 1280, kGuard = 8 };
static uint32_t s_rng = 0x13579bdu;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }
static int16_t s_ring[RSM_RING * 4 + 8] __attribute__((aligned(16)));
static int16_t s_out[2 * kMax + 2 * kGuard] __attribute__((aligned(16)));
static int16_t s_want[2 * kMax];

int main(void) {
  debug_init_isviewer();
  rspq_init();
  n64_rsm_init();
  for (unsigned i = 0; i < sizeof s_ring / 2; i++) {
    const uint32_t r = rnd();
    s_ring[i] = (r & 7) == 0 ? 32767 : (r & 7) == 1 ? -32768 : (int16_t)(r >> 16);
  }
  data_cache_hit_writeback(s_ring, sizeof s_ring);
  int16_t *const out = UncachedAddr(s_out);
  data_cache_hit_writeback_invalidate(s_out, sizeof s_out);
  int bad = 0;
  uint32_t ticks = 0;
  for (int k = 0; k < kRuns; k++) {
    const uint32_t at = rnd() % 3 ? rnd() % RSM_RING : RSM_RING - 1 - rnd() % 300;
    const uint32_t frac = rnd() % 8 ? rnd() : rnd() % 2 ? 0 : 0xffffffffu;
    const uint64_t ratio = rnd() % 4 ? (1ull << 32) + (int32_t)(rnd() % 80000000) - 40000000
                                     : ((uint64_t)rnd() * 1047) / 1000;   /* 0 to 1.047 */
    const int n = rnd() % 4 ? 2 * (1 + (int)(rnd() % (kMax / 2))) : kMax, off = 2 * (int)(rnd() % 3);
    for (int i = 0; i < (int)(sizeof s_out / 2); i++) out[i] = 0x5a5a;
    const uint32_t t0 = get_ticks();
    if (!n64_rsm_post(s_ring, RSM_RING - 1, at, frac, ratio, out + 2 * off, n)) { bad++; continue; }
    n64_rsm_wait();
    if (n == kMax) ticks = get_ticks() - t0;
    n64_rsm_ref(s_ring, RSM_RING - 1, at, frac, ratio, s_want, n);
    bool ok = true;
    for (int i = 0; i < 2 * n; i++) ok &= out[2 * off + i] == s_want[i];
    for (int i = 0; i < 2 * off; i++) ok &= out[i] == 0x5a5a;
    for (int i = 2 * (off + n); i < (int)(sizeof s_out / 2); i++) ok &= out[i] == 0x5a5a;
    if (!ok && bad++ < 5)
      debugf("[rsmtest] run %d differs: at %lu frac %08lx ratio %016llx n %d\n", k, (unsigned long)at,
             (unsigned long)frac, (unsigned long long)ratio, n);
  }
  debugf("[rsmtest] %d of %d runs differ; 1280 frames: %lu us\n", bad, kRuns, (unsigned long)TICKS_TO_US(ticks));
  console_init();
  printf("resampler: %d of %d runs differ\n", bad, kRuns);
  console_render();
  for (;;) {}
}
