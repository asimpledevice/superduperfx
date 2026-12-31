/* The finished sound at the output's rate, on the RSP (rsp_rsm.S). Called by
 * the delivery (rtl_render_native, runner/src/common_rtl.c); the output's
 * buffer is handed on once n64_rsm_busy is false (n64_platform.c). */
#ifndef RSM_RSP_H
#define RSM_RSP_H
#include <stdbool.h>
#include <stdint.h>

void n64_rsm_init(void);
/* `frames` (even) output frames from the ring's sample `at` (+ frac / 2^32) on,
 * `ratio` (32.32) samples apart, to `out`. False: not for the RSP; nothing done. */
bool n64_rsm_post(const int16_t *ring, uint32_t mask, uint32_t at, uint32_t frac,
                  uint64_t ratio, int16_t *out, int frames);
bool n64_rsm_busy(void);   /* the last output posted is not all written */
void n64_rsm_wait(void);
/* The same on the CPU: the reference. */
void n64_rsm_ref(const int16_t *ring, uint32_t mask, uint32_t at, uint32_t frac,
                 uint64_t ratio, int16_t *out, int frames);
#endif
