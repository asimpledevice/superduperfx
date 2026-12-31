/* The resampler on the RSP: the libdragon half. See rsm_rsp.h. */
#include "rsm_rsp.h"

#include <libdragon.h>
#include <stddef.h>

#include "rsm_layout.h"

DEFINE_RSP_UCODE(rsp_rsm);

static uint32_t s_ovl, s_seq;
static uint32_t s_done[4] __attribute__((aligned(16)));   /* written by the RSP: [0] the last run's number */
typedef struct {
  uint32_t at, frac, ratio;
  uint16_t whole, frames;
  uint32_t out, ring, done, seq;
} RsmParams;
_Static_assert(sizeof(RsmParams) == RSM_P_SIZE && offsetof(RsmParams, frames) == RSM_P_FRAMES &&
               offsetof(RsmParams, out) == RSM_P_OUT && offsetof(RsmParams, seq) == RSM_P_SEQ, "rsm_layout.h");
static RsmParams s_prm __attribute__((aligned(16)));      /* through the uncached alias only */
uint32_t g_rsm_runs, g_rsm_waits, g_rsm_wait_ticks, g_rsm_bad;

/* The highest ratio RSM_SPAN is enough for: the last frame of a pass reads
 * the samples (1 + 127 * ratio) and the one after. */
#define RSM_MAX_RATIO (((uint64_t)(RSM_SPAN - 3) << 32) / (RSM_CHUNK - 1))

void n64_rsm_init(void) {
  s_ovl = rspq_overlay_register(&rsp_rsm);
  data_cache_hit_writeback_invalidate(s_done, sizeof s_done);
  data_cache_hit_writeback_invalidate(&s_prm, sizeof s_prm);
}

void n64_rsm_ref(const int16_t *ring, uint32_t mask, uint32_t at, uint32_t frac,
                 uint64_t ratio, int16_t *out, int frames) {
  uint64_t pos = frac;
  for (int i = 0; i < frames; i++, pos += ratio) {
    const int16_t *const p0 = ring + ((at + (uint32_t)(pos >> 32)) & mask) * 4;
    const int16_t *const p1 = ring + ((at + (uint32_t)(pos >> 32) + 1) & mask) * 4;
    const int64_t f = (uint32_t)pos >> 16;
    for (int c = 0; c < 2; c++) out[i * 2 + c] = (int16_t)(p0[c] + (((p1[c] - p0[c]) * f) >> 16));
  }
}

#ifdef N64_RSM_CHECK
/* Check build: each run is made again on the CPU, when it is posted, and
 * compared once the RSP is done. */
static int16_t s_want[2 * 2048];
static const int16_t *s_out;
static int s_frames;
static void check(void) {
  if (!s_out) return;
  for (int i = 0; i < s_frames * 2; i++) if (s_out[i] != s_want[i]) { g_rsm_bad++; break; }
  s_out = NULL;
  if (g_rsm_runs % 32 == 0)
    debugf("[rsm] %lu runs, %lu bad, %lu waits\n", (unsigned long)g_rsm_runs,
           (unsigned long)g_rsm_bad, (unsigned long)g_rsm_waits);
}
#endif

bool n64_rsm_busy(void) { return *(volatile uint32_t *)UncachedAddr(s_done) != s_seq; }

void n64_rsm_wait(void) {
  if (n64_rsm_busy()) {
    const uint32_t t0 = get_ticks();
    g_rsm_waits++;
    while (n64_rsm_busy()) {}
    g_rsm_wait_ticks += get_ticks() - t0;
  }
#ifdef N64_RSM_CHECK
  check();
#endif
}

bool n64_rsm_post(const int16_t *ring, uint32_t mask, uint32_t at, uint32_t frac,
                  uint64_t ratio, int16_t *out, int frames) {
  if (mask != RSM_RING - 1 || ratio > RSM_MAX_RATIO || ((uint32_t)out & 7) || (frames & 1) || frames <= 0)
    return false;
  n64_rsm_wait();   /* one at a time (the one before is long done) */
#ifdef N64_RSM_CHECK
  if (frames <= 2048) { n64_rsm_ref(ring, mask, at, frac, ratio, s_want, frames); s_out = out; s_frames = frames; }
#endif
  g_rsm_runs++;
  *(volatile RsmParams *)UncachedAddr(&s_prm) = (RsmParams){
    .at = at & mask, .frac = frac, .ratio = (uint32_t)ratio, .whole = (uint16_t)(ratio >> 32),
    .frames = (uint16_t)frames, .out = PhysicalAddr(out), .ring = PhysicalAddr(ring),
    .done = PhysicalAddr(s_done), .seq = ++s_seq };
  const uint32_t cmd[2] = {s_ovl | PhysicalAddr(&s_prm), 0};
  rspq_ring_write(cmd, 2);
  return true;
}
