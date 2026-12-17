/* t1opt: Tier 1's IR optimization passes (docs/n64/TIER1_C.md, the
 * whole-program passes of docs/n64/LIFTING_TRANSLATOR.md).
 *
 * Each pass has a build-time switch (a bit of the opt word); off gives the
 * plain translation. Region-level passes rewrite a LiftRegion in place: an
 * operation replaced by another value becomes LO_NOP and every use (operands
 * and snapshots) is renamed, so the SSA order is kept and nothing is added.
 *
 *   OPT_STATE_FACTS  D, DB, D (decimal) = 0 and the stack range as entry
 *                    facts from what the coverage runs observed; the region
 *                    checks them at its entry (a guard) unless the way in
 *                    proves them
 *   OPT_MEM_CLASS    every access's address range classed WRAM, ROM or
 *                    other (I/O, SRAM, unknown); ROM reads at constant
 *                    addresses fold to the byte; with OPT_GVN, WRAM and ROM
 *                    loads are reused and WRAM stores forwarded to loads
 *   OPT_GVN          value numbering, constant folding, simplification,
 *                    guards and exits decided at recomp time
 * Program-level passes are in t1prog.c (native calls, dispatch, inlining,
 * flag liveness, layout). */
#ifndef T1OPT_H
#define T1OPT_H

#include <stdint.h>
#include <stdbool.h>
#include "lift816.h"

enum {
  OPT_STATE_FACTS = 1, OPT_MEM_CLASS = 2, OPT_IPA_FLAGS = 4, OPT_NATIVE_CALL = 8,
  OPT_DISPATCH = 16, OPT_INLINE = 32, OPT_GVN = 64, OPT_LAYOUT = 128,
  OPT_ALL = 255,  /* the default (owner direction 2026-12-12: all eight on, size included) */
  /* the registers in C locals across a function's gotos (t1c; trial, not in
   * OPT_ALL until measured: docs/n64/TIER1_C.md, "Registers in locals") */
  OPT_LOCALS = 256
};

/* LiftOp.f on LD8/ST8 beside kLiftOpWram: a ROM read, an access of any
 * other class (kept as it is) */
enum { T1F_ROM = 0x08, T1F_IO = 0x10 };

/* entry facts */
enum { T1K_D = 1, T1K_DB = 2, T1K_BIN = 4, T1K_S = 8 };
typedef struct {
  uint32_t known;          /* T1K_* */
  uint16_t d; uint8_t db;
  uint16_t smin, smax;     /* S in [smin, smax] */
} T1Facts;

/* the address map: the class of every address in [lo, hi] (24 bits), or
 * T1F_IO when they differ or are not known; and a ROM byte */
typedef struct {
  int (*cls)(void *ctx, uint32_t lo, uint32_t hi);
  uint8_t (*rom)(void *ctx, uint32_t adr);
  void *ctx;
  /* Another machine than the 65816 (the SPC700: tools/n64/spc_hle/spcir.c).
   * flat: the address space has no WRAM mirrors: cls alone classes it
   * (kLiftOpWram: plain memory). in_hi: the greatest value of each LO_IN
   * register (16 entries), in place of the 65816's. */
  bool flat;
  const uint32_t *in_hi;
} T1Map;
/* the standard class test for WRAM (any bank's mirror of the first 8 KB, or
 * $7E-$7F); a map's cls uses it before its ROM test */
bool t1o_wram(uint32_t lo, uint32_t hi);

typedef struct {
  uint32_t folded, nops, loads_reused, stores_forwarded, rom_folded, guards_removed;
  uint32_t wram, rom, other;   /* accesses by class */
} T1OptStats;

/* the region-level passes in opt; facts may be NULL */
void t1o_region(LiftRegion *r, uint32_t opt, const T1Facts *facts, const T1Map *map, T1OptStats *st);

/* 0 none; 11 the DB fact used without its guard (t1c), 21 two WRAM
 * addresses with different bases never alias, 61 an inlined call's own
 * instruction is not counted (t1prog), 71 value numbering ignores a shift's
 * amount, 81 the layout's new function numbers are not given to the
 * regions (t1prog) */
extern int g_t1o_plant;

/* main's clock (t1c.h, g_t1c_master): every access is kept, for its
 * price (no ROM folding, no load reused, no store forwarded) */
extern int g_t1o_timed;

#endif
