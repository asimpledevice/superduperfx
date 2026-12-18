/* t1prog: all of a game's Tier 1 as one program (docs/n64/TIER1_C.md).
 *
 * From the Tier 1 keys (pc24, M, X) and the ROM:
 *   leaders: keys some other code enters other than by falling through
 *     (branch and jump targets, return sites, keys without a Tier 1
 *     instruction falling into them); each is a region's start;
 *   regions: lifted with kLiftCtl from each leader, cut at the next leader;
 *   functions: call targets and the other leaders, each taking the regions
 *     it reaches by branches and jumps (not calls) and its return sites.
 * t1p_emit writes every function as C (t1c_function) and a table from key
 * to (function, entry) for a dispatcher. Generated C from a game's ROM is
 * the game's code: it stays out of the repository. */
#ifndef T1PROG_H
#define T1PROG_H

#include <stdio.h>
#include "t1c.h"

/* a key as one word: pc24 | (M << 1 | X) << 24 */
static inline uint32_t t1_kw(uint32_t pc24, bool m, bool x) { return (pc24 & 0xffffff) | (uint32_t)((m ? 2 : 0) | (x ? 1 : 0)) << 24; }

typedef struct {
  T1Key key;
  LiftRegion *r;
  uint32_t fn, label;
  T1Facts facts;    /* entry facts used (OPT_STATE_FACTS) */
  uint32_t hits;    /* times the coverage runs entered it (OPT_LAYOUT) */
} T1Reg;

typedef struct {
  LiftFetch fetch; void *ctx;
  const uint32_t *keys; uint32_t nkeys;   /* Tier 1 keys (t1_kw), sorted */
  uint32_t assume;                        /* added to kLiftCtl */
  uint32_t maxfn;                         /* regions per function at most (0: 64) */
  uint32_t opt;                           /* OPT_* (t1opt.h) */
  /* the observed facts at a pc (OPT_STATE_FACTS); false: none */
  bool (*facts)(void *ctx, uint32_t pc24, T1Facts *out);
  const T1Map *map;                       /* the address map (OPT_MEM_CLASS) */
  /* the targets seen at a computed jump, hottest first (OPT_DISPATCH) */
  uint32_t (*targets)(void *ctx, uint32_t site_pc24, uint32_t *out, uint32_t max);
  /* the times the coverage runs entered pc (OPT_LAYOUT) */
  uint32_t (*hits)(void *ctx, uint32_t pc24);
} T1Src;

typedef struct {
  T1Reg *reg; uint32_t nreg;               /* sorted by key word */
  uint32_t *fn_reg, *fn_first, *fn_n; uint32_t nfn;
  uint32_t leaders, lifted_insns;
  T1OptStats st;
  uint32_t with_facts;
  uint32_t inline_tried, inlined;          /* OPT_INLINE: calls of small leaves, spliced */
  /* OPT_LAYOUT: functions are numbered (and written) hottest first;
   * 0 .. nhot-1 take 90% of the entries (hot), cold_from .. none (cold) */
  uint32_t nhot, cold_from;
  uint32_t nemit;                          /* functions written (t1p_keep; all by default) */
  bool far;                                /* (T1FAR) calls to functions not written beside the caller as far calls */
  uint32_t opt;
  uint32_t (*targets)(void *ctx, uint32_t site_pc24, uint32_t *out, uint32_t max);
  void *ctx;
  LiftFetch fetch; void *fctx;             /* the code bytes (the open-bus latch) */
} T1Prog;

int t1p_build(T1Prog *p, const T1Src *src);
int t1p_find(const T1Prog *p, uint32_t kw);   /* region index, or -1 */
/* Write only the hottest functions (OPT_LAYOUT's order) that take permille
 * thousandths of the coverage runs' region entries: 1000 keeps every
 * function entered at least once. The others and their keys are left out
 * (code that reaches them goes to the JIT); returns the functions kept. */
uint32_t t1p_keep(T1Prog *p, uint32_t permille);
/* the functions and, unless no_table, the table t1_table / t1_ntable */
int t1p_emit(const T1Prog *p, FILE *f);
/* The functions t1p_keep left out, as C to be read after t1p_emit's: the
 * same code, placed by the same macros, with a table of its own
 * (t1c_table, t1c_ntable). Its transfers and calls go straight to any
 * function, kept or not; a kept function still leaves for one that is not. */
/* the functions t1p_keep left out, in load units of unit_insns instructions
 * at most (0: one unit), a function alone where it is larger */
int t1p_emit_cold(const T1Prog *p, FILE *f, uint32_t unit_insns, uint32_t *nunits);
void t1p_free(T1Prog *p);

#endif
