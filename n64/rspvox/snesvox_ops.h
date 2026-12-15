/* Register writes as the voices microcode's operations (snesvox_rsp_layout.h,
 * "An operation"): what runner/src/snes/dsp_voices.c's write does to a
 * voice, said as field updates, so that the RSP only applies them. */
#ifndef SNESVOX_OPS_H
#define SNESVOX_OPS_H

#include <stdint.h>
#include "dsp_voices.h"
#include "snesvox_rsp_layout.h"

typedef struct { uint8_t s, byte; uint16_t off, and_, or_; } SnesVoxOp;
_Static_assert(sizeof(SnesVoxOp) == SNESVOX_OP_SIZE, "operation layout");

/* A round's writes (in order of sample) as each voice's operations:
 * ops[voice][0 .. n[voice]). Returns 0, or -1 if a voice would have more
 * than max. */
int snesvox_ops(const DvWrite *w, int nw, SnesVoxOp ops[8][SNESVOX_MAX_OPS], int n[8]);

#endif
