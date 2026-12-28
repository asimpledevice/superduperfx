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
#include "t1opt.h"

typedef struct { uint32_t pc24; uint8_t mf, xf; } T1Key;

/* what the emitter's own passes did (OPT_IPA_FLAGS) */
typedef struct { uint32_t stores_skipped, budget_checks_dropped; } T1cStats;
extern T1cStats g_t1c_stats;

/* reg[i] was lifted at key[i]; region 0 is the function's entry. The regions
 * must have been lifted without assumptions (assume 0), since a goto does not
 * check them. Returns 0, or -1 if the IR has something the emitter does not
 * take (it then writes nothing). */
int t1c_routine(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n);
/* The same as int name(T1Cpu *cpu, int entry), entered at region entry. The
 * regions may hold control transfers (kLiftCtl): a jump with a constant
 * target in the set is a goto, any other leaves with how 0 and pc, PB set. */
/* facts: each region's entry facts (t1opt.h, OPT_STATE_FACTS), checked at
 * its label unless the way in proves them; NULL for none */
/* the program around a function (t1prog), for OPT_NATIVE_CALL */
typedef struct {
  uint32_t opt;
  /* the function and entry for a key word (t1prog.h's t1_kw); false: none */
  bool (*where)(void *ctx, uint32_t kw, uint32_t *fn, uint32_t *label);
  void *ctx;
  uint32_t self;   /* this function's number; functions are named t1f_<n> */
  uint32_t maxdepth;
  /* OPT_DISPATCH: the targets (pc24) seen at a computed jump's pc, hottest first */
  uint32_t (*targets)(void *ctx, uint32_t site_pc24, uint32_t *out, uint32_t max);
  /* OPT_LAYOUT: written before the function (a GCC attribute), or NULL */
  const char *attr;
  /* the code bytes, for the open-bus latch a general read finds (NULL: 0) */
  LiftFetch fetch; void *fctx;
  /* (T1FAR) whether the program has a function for a key word that where
   * does not give: a call or jump there is written as a far call
   * (T1_FAR: found at run time, through the table and the code cache);
   * NULL: none, the transfer leaves */
  bool (*far)(void *ctx, uint32_t kw);
} T1Link;
int t1c_function(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n, bool entries,
                 const T1Facts *facts, const T1Link *link);

/* Deliberate errors for the host test (never in a real build): 0 none,
 * 1 a taken exit does not count its instruction, 2 SEL's operands swapped,
 * 3 the budget runs out one transfer late, 4 a transfer ignores X,
 * 41 a native call's return is not checked against the return address,
 * 51 a computed jump takes its first known target without comparing,
 * 91 no event test after a general access, 92 a goto into a region that
 * may fail before its first instruction does not store the last pc,
 * 93 no return-limit test, (94 gone), 95 N and Z stored from a
 * result at the other width, 96 the last pc of a call or return is the
 * instruction's own, 97 OPT_IPA_FLAGS drops stores at an exit with the
 * event test (which may return instead of going on), 98 OPT_IPA_FLAGS
 * does not count the exits at an instruction's end (event, return limit),
 * 99 a general read's latch is the byte after the instruction's last,
 * 100 a transfer that is not forward does not ask T1_BACK,
 * 101 the halves of a word access are made as two byte accesses,
 * 102 a transfer that is not forward counts as a sure goto (OPT_IPA_FLAGS),
 * 103 OPT_LOCALS writes back only what the region's own exit changed, not
 * what came into the region changed. */
extern int g_t1c_plant;
/* 1: no cycle counts (the HLE draft, where the 65816's work costs no clock) */
extern int g_t1c_notime;
/* main's clock (docs/n64/TIER1_C.md, "Tier 1 on main"): each instruction
 * costs 6 x its cycles plus each access's surcharge over 6 (T1_SUR), fetched
 * bytes included, in master clocks; t1_left (the time before the event,
 * the binding's) falls by that at the instruction's end, and the C leaves
 * there (how 4) when it reaches 0. Not with g_t1c_notime. */
extern int g_t1c_master;
/* with main's clock: 0, a time test at every instruction's end; else one a
 * run of instructions (t1c.c, T1Plan), a run costing this many master clocks
 * at most. The C may then leave (how 4) before the time is gone, or return
 * without running anything when it does not cover the first run. */
extern int g_t1c_run;
/* (plants for it: 111 no event test where a finished instruction leaves
 * the region, 112 no fetch surcharge, 113 no data access surcharge, 114 no
 * test at an instruction's end, 115 the clock moved before a general
 * access, 116 an exit at the event without the stores the goto leaves
 * out, 117 a region's first run let in with too little time, 118 a general
 * access inside a run) */

#endif
