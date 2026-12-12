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
} T1Src;

typedef struct {
  T1Reg *reg; uint32_t nreg;               /* sorted by key word */
  uint32_t *fn_reg, *fn_first, *fn_n; uint32_t nfn;
  uint32_t leaders, lifted_insns;
  T1OptStats st;
  uint32_t with_facts;
  uint32_t opt;
} T1Prog;

int t1p_build(T1Prog *p, const T1Src *src);
int t1p_find(const T1Prog *p, uint32_t kw);   /* region index, or -1 */
/* the functions and, unless no_table, the table t1_table / t1_ntable */
int t1p_emit(const T1Prog *p, FILE *f);
void t1p_free(T1Prog *p);

#endif
