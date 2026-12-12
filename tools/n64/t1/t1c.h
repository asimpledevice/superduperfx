/* t1c: Tier 1 code lowering, the IR-to-C back end (docs/n64/TIER1_C.md).
 *
 * A routine is a set of lifted regions (runner/src/snes/lift816.h), each the
 * entry to one (pc24, M, X) key. t1c_routine writes one C function for it:
 * every region becomes a label, and a region's exit whose target is another
 * key of the set is a goto instead of a return. The C has the semantics of
 * the stepping driver in t1_abi.h's comment, which runs lift816_eval region
 * by region; tools/n64/t1/c_test.c checks the two against each other.
 *
 * Host tool: the emitted C includes "t1_abi.h", which the build that
 * compiles it provides (the host test's, or later the N64 runtime's). */
#ifndef T1C_H
#define T1C_H

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "lift816.h"

typedef struct { uint32_t pc24; uint8_t mf, xf; } T1Key;

/* reg[i] was lifted at key[i]; region 0 is the function's entry. The regions
 * must have been lifted without assumptions (assume 0), since a goto does not
 * check them. Returns 0, or -1 if the IR has something the emitter does not
 * take (it then writes nothing). */
int t1c_routine(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n);
/* The same as int name(T1Cpu *cpu, int entry), entered at region entry. The
 * regions may hold control transfers (kLiftCtl): a jump with a constant
 * target in the set is a goto, any other leaves with how 0 and pc, PB set. */
int t1c_function(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n, bool entries);

/* Deliberate errors for the host test (never in a real build): 0 none,
 * 1 a taken exit does not count its instruction, 2 SEL's operands swapped,
 * 3 the budget runs out one transfer late, 4 a transfer ignores X. */
extern int g_t1c_plant;

#endif
