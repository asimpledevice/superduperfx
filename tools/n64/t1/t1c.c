/* t1c: the IR-to-C back end (t1c.h). */
#include "t1c.h"
#include "t1opt.h"
#include <stdlib.h>

int g_t1c_plant;
T1cStats g_t1c_stats;

/* the function being written: its regions' entry facts (or NULL) */
static const T1Facts *s_facts;
static const T1Link *s_link;
/* OPT_IPA_FLAGS: the registers each region of the function reads before
 * writing them (LR_* bits), and the ones an exit's stores may skip */
static uint32_t *s_live;
enum { kIpaRegs = 1u << LR_A | 1u << LR_X | 1u << LR_Y | 1u << LR_N | 1u << LR_V | 1u << LR_Z | 1u << LR_C,
       kAllRegs = (1u << LR_COUNT) - 1 };

/* whether value v is a constant equal to the region's fact for register k
 * (so equal to the entry's value, which the region's guard checked) */
static bool fact_const(const LiftRegion *r, uint32_t ri, int k, uint16_t v) {
  if (!s_facts || r->op[v].op != LO_CONST) return false;
  const T1Facts *f = &s_facts[ri];
  if (k == LR_D) return (f->known & T1K_D) && r->op[v].k == f->d;
  if (k == LR_DB) return (f->known & T1K_DB) && r->op[v].k == f->db;
  if (k == LR_DF) return (f->known & T1K_BIN) && r->op[v].k == 0;
  return false;
}
/* the range [lo, hi] of value v of region ri when it is the entry S (its
 * stack fact) moved by constant adds and 16-bit masks; false: not known */
static bool s_range(const LiftRegion *r, uint32_t ri, uint16_t v, uint32_t *lo, uint32_t *hi, int depth) {
  const LiftOp *o = &r->op[v];
  if (depth > 16) return false;
  if (o->op == LO_CONST) { *lo = *hi = o->k; return true; }
  if (o->op == LO_IN && o->k == LR_S) {
    if (!s_facts || !(s_facts[ri].known & T1K_S)) return false;
    *lo = s_facts[ri].smin; *hi = s_facts[ri].smax;
    return true;
  }
  if (o->op != LO_ADD && o->op != LO_AND) return false;
  const bool bk = r->op[o->b].op == LO_CONST;
  if (!bk && r->op[o->a].op != LO_CONST) return false;
  const uint32_t K = r->op[bk ? o->b : o->a].k;
  if (!s_range(r, ri, bk ? o->a : o->b, lo, hi, depth + 1)) return false;
  if (o->op == LO_ADD) {
    if (*hi > 0xffffffu || K > 0xffffffu) return false;
    *lo += K; *hi += K;
    return true;
  }
  if (K != 0xffffu || (*lo & ~K) != (*hi & ~K)) return false;   /* (a mask that does not split the range) */
  *lo &= K; *hi &= K;
  return true;
}
/* whether an exit of region ri with snapshot s proves region j's facts */
static bool proves(const LiftRegion *r, uint32_t ri, const LiftSnap *s, uint32_t j) {
  const T1Facts *f = &s_facts[j];
  if ((f->known & T1K_D) && !(r->op[s->r[LR_D]].op == LO_CONST && r->op[s->r[LR_D]].k == f->d)) return false;
  if ((f->known & T1K_DB) && !(r->op[s->r[LR_DB]].op == LO_CONST && r->op[s->r[LR_DB]].k == f->db)) return false;
  if ((f->known & T1K_BIN) && !(r->op[s->r[LR_DF]].op == LO_CONST && r->op[s->r[LR_DF]].k == 0)) return false;
  if (f->known & T1K_S) {
    uint32_t lo, hi;
    if (!s_range(r, ri, s->r[LR_S], &lo, &hi, 0) || lo < f->smin || hi > f->smax) return false;
  }
  return true;
}

/* One time test a run (g_t1c_run, with main's clock; docs/n64/CODE_SIZE.md).
 * A run is a stretch of instructions entered only with more time left than
 * the most it can cost, so no event falls due inside it and it needs no
 * test. It ends before an instruction that may reach the bus outside WRAM
 * and ROM (or whose cost has no bound here), where the clock must be right:
 * that instruction is tested at its end, for the event it may have made due
 * and for the next run in one comparison. It also ends where it would cost
 * more than g_t1c_run. Leaving early is exact: the JIT goes up to the event.
 * For region ri's instruction k (s_plan[ri]): what the run after it costs
 * (after[k], -1: no test there), and whether t1_left is brought up to date
 * there; first: the run the region begins with. */
typedef struct { int32_t first; int32_t *after; uint8_t *settle; } T1Plan;
static T1Plan *s_plan;
static uint32_t s_wmax;   /* the function's largest first: its entry test */

static const char *const kField[LR_COUNT] = { "a", "x", "y", "s", "d", "db",
  "n", "v", "mf", "xf", "df", "i", "z", "c" };

/* OPT_LOCALS: the registers in C locals for the whole function (l_a, ...,
 * l_nz in the runtime's lazy N/Z form, l_mf/l_xf/l_df/l_i, l_pb), filled
 * from their homes when the function is entered and after a native call,
 * written back only where the C leaves. A goto between regions then moves
 * nothing through the homes, and stores neither pc nor the instruction
 * count (l_ins). What may differ from the homes on the way into each region
 * (s_din, by groups: a register's LR bit, N and Z on LR_N, M/X/D/I on
 * LR_MF, PB on M_PB) comes from a first, silent pass over the function that
 * records its gotos (s_edge), and a fixed point over them. */
enum { M_PB = 1u << LR_COUNT };
static bool s_loc;
static uint32_t *s_din;          /* per region: groups that may differ from the homes on entry */
static uint32_t s_cur;           /* the region being written: its s_din */
static uint32_t s_ri;            /* (its index) */
typedef struct { uint32_t from, to, mask; bool fresh; } T1Edge;
static T1Edge *s_edge;
static uint32_t s_nedge, s_cedge;
static bool s_record;            /* the first pass: record gotos */
/* a goto to region to, with the groups the exit wrote (fresh: after a fill) */
static void edge(uint32_t to, uint32_t mask, bool fresh) {
  if (!s_record) return;
  if (s_nedge == s_cedge) { s_cedge = s_cedge ? 2 * s_cedge : 64; s_edge = realloc(s_edge, s_cedge * sizeof *s_edge); }
  s_edge[s_nedge++] = (T1Edge){ s_ri, to, mask, fresh };
}
/* a register's value on entry to the region, as a C expression */
static const char *in_x(int k, char *b, size_t nb) {
  if (!s_loc) snprintf(b, nb, "T1_IN_%s()", kField[k]);
  else if (k == LR_N) snprintf(b, nb, "(l_nz >= 0x8000u)");
  else if (k == LR_Z) snprintf(b, nb, "((l_nz & 0xffffu) == 0u)");
  else snprintf(b, nb, "l_%s", kField[k]);
  return b;
}
/* the groups in mask written back to their homes */
static void spill(FILE *f, uint32_t mask) {
  for (int k = LR_A; k <= LR_DB; k++) if (mask >> k & 1) fprintf(f, " T1_OUT_%s(l_%s);", kField[k], kField[k]);
  if (mask >> LR_V & 1) fprintf(f, " T1_OUT_v(l_v);");
  if (mask >> LR_C & 1) fprintf(f, " T1_OUT_c(l_c);");
  if (mask >> LR_N & 1) fprintf(f, " T1_OUT_NZRAW(l_nz);");
  if (mask >> LR_MF & 1) fprintf(f, " T1_OUT_P(l_mf, l_xf, l_df, l_i);");
  if (mask & M_PB) fprintf(f, " T1_OUT_pb(l_pb);");
}
/* every local from its home (GCC drops the ones not read after) */
static void fill(FILE *f) {
  for (int k = LR_A; k <= LR_DB; k++) fprintf(f, " l_%s = T1_IN_%s();", kField[k], kField[k]);
  fprintf(f, " l_pb = T1_IN_pb(); l_nz = T1_IN_NZRAW(); l_v = T1_IN_v(); l_c = T1_IN_c();"
             " l_mf = T1_IN_mf(); l_xf = T1_IN_xf(); l_df = T1_IN_df(); l_i = T1_IN_i();");
}
/* leaving the function (locals): the homes brought up to date, pc and the
 * instruction count stored (pcx: pc as an expression, NULL: already set) */
static void leave(FILE *f, uint32_t mask, const char *pcx, uint32_t insns) {
  spill(f, mask);
  if (pcx) fprintf(f, " cpu->pc = %s;", pcx);
  fprintf(f, " cpu->insns += l_ins + %uu;", insns);
}

/* The guest registers are reached through the build's macros (t1_abi.h):
 * T1_IN_<r>() reads one as it was at the region's entry (nothing is written
 * back before an exit), T1_OUT_<r>(v) writes one. N and Z go together
 * (T1_OUT_NZ8/16 from a result, T1_OUT_NZ from the two flags), as do M, X,
 * D and I (T1_OUT_P): the runtime keeps them so. An exit stores the
 * registers the region changed, masked as lift816_eval masks them. */
int g_t1c_notime;   /* (t1c.h) */
int g_t1c_master;   /* (t1c.h) */
int g_t1c_run;      /* (t1c.h) */

/* a flag's value at an exit: its own entry value (T1_IN), a constant, or v & 1 */
static void flag_expr(char *b, size_t nb, const LiftRegion *r, int k, uint16_t v) {
  if (r->op[v].op == LO_IN && r->op[v].k == (uint32_t)k) in_x(k, b, nb);
  else if (r->op[v].op == LO_CONST) snprintf(b, nb, "%uu", (unsigned)(r->op[v].k & 1));
  else snprintf(b, nb, "(v%u & 1)", v);
}
/* N and Z set from one result x, as the lifter's setzn makes them: N = bit
 * 7 or 15 of x, Z = x masked to the width is 0. Then T1_OUT_NZ8/16(x)
 * stores them (the runtime's own form). */
static bool is_k(const LiftRegion *r, uint16_t v, uint32_t k) { return r->op[v].op == LO_CONST && r->op[v].k == k; }
static int nz_source(const LiftRegion *r, uint16_t vn, uint16_t vz, uint16_t *x) {
  const LiftOp *n = &r->op[vn], *z = &r->op[vz];
  if (n->op != LO_AND || z->op != LO_EQ0) return 0;
  const uint16_t sh = is_k(r, n->b, 1) ? n->a : is_k(r, n->a, 1) ? n->b : 0;
  if (!sh || r->op[sh].op != LO_SHR || (r->op[sh].k != 7 && r->op[sh].k != 15)) return 0;
  const int w = r->op[sh].k == 7 ? 8 : 16;
  const uint32_t m = w == 8 ? 0xffu : 0xffffu;
  *x = r->op[sh].a;
  const LiftOp *zo = &r->op[z->a];
  if (zo->op == LO_AND && ((zo->a == *x && is_k(r, zo->b, m)) || (zo->b == *x && is_k(r, zo->a, m)))) return w;
  if (z->a == *x) {   /* (x itself masked to the width, or a byte load) */
    const LiftOp *xo = &r->op[*x];
    if (xo->op == LO_AND && (is_k(r, xo->a, m) || is_k(r, xo->b, m))) return w;
    if (xo->op == LO_LD8 && w == 8) return w;
  }
  return 0;
}
/* the stores of an exit's snapshot; returns the groups written (OPT_LOCALS:
 * to the locals, which then differ from the homes) */
static uint32_t put_snap(FILE *f, const LiftRegion *r, uint32_t ri, const T1Key *key, const LiftSnap *s, uint32_t dead) {
  bool nz = false, p = false;
  uint32_t m = 0;
  const char *pre = s_loc ? "l_" : "T1_OUT_";
  for (int k = 0; k < LR_COUNT; k++) {
    const uint16_t v = s->r[k];
    if (r->op[v].op == LO_IN && r->op[v].k == (uint32_t)k) continue;
    if (dead >> k & 1) { g_t1c_stats.stores_skipped++; continue; }
    if (fact_const(r, ri, k, v)) continue;
    /* M and X as they were at the entry (the key's: the caller's contract) */
    if (r->op[v].op == LO_CONST && ((k == LR_MF && r->op[v].k == key->mf) || (k == LR_XF && r->op[v].k == key->xf))) continue;
    if (k == LR_N || k == LR_Z) { nz = true; continue; }
    if (k == LR_MF || k == LR_XF || k == LR_DF || k == LR_I) { p = true; continue; }
    m |= 1u << k;
    const char *cast = k <= LR_D ? "(uint16_t)" : k == LR_DB ? "(uint8_t)" : "";
    const char *mask = k <= LR_DB ? "" : " & 1";
    if (s_loc) fprintf(f, " l_%s = %sv%u%s;", kField[k], cast, v, mask);
    else fprintf(f, " %s%s(%sv%u%s);", pre, kField[k], cast, v, mask);
  }
  /* A group store writes all its flags: a dead one (its value here may be
   * unreliable) keeps its entry value. */
#define GROUP_FLAG(b, k) do { if (dead >> (k) & 1) in_x(k, b, sizeof b); \
                              else flag_expr(b, sizeof b, r, k, s->r[k]); } while (0)
  if (nz) {
    m |= 1u << LR_N;
    uint16_t x; int w = (dead >> LR_N & 1) || (dead >> LR_Z & 1) ? 0 : nz_source(r, s->r[LR_N], s->r[LR_Z], &x);
    if (w && g_t1c_plant == 95) w = 24 - w;   /* (the other width) */
    if (w && s_loc) fprintf(f, w == 8 ? " l_nz = (uint32_t)(uint8_t)v%u << 8;" : " l_nz = (uint32_t)(uint16_t)v%u;", x);
    else if (w) fprintf(f, " T1_OUT_NZ%d(v%u);", w, x);
    else {
      char bn[40], bz[40];
      GROUP_FLAG(bn, LR_N); GROUP_FLAG(bz, LR_Z);
      if (s_loc) fprintf(f, " l_nz = ((%s) & 1u ? 0x10000u : 0u) | ((%s) & 1u ? 0u : 1u);", bn, bz);
      else fprintf(f, " T1_OUT_NZ(%s, %s);", bn, bz);
    }
  }
  if (p) {
    m |= 1u << LR_MF;
    char b[4][40];
    const int ks[4] = { LR_MF, LR_XF, LR_DF, LR_I };
    for (int j = 0; j < 4; j++) GROUP_FLAG(b[j], ks[j]);
    if (s_loc) {   /* (read all four before writing any) */
      fprintf(f, " { const uint32_t p0_ = %s, p1_ = %s, p2_ = %s, p3_ = %s; l_mf = p0_ & 1u; l_xf = p1_ & 1u; l_df = p2_ & 1u; l_i = p3_ & 1u; }",
              b[0], b[1], b[2], b[3]);
    } else fprintf(f, " T1_OUT_P(%s, %s, %s, %s);", b[0], b[1], b[2], b[3]);
  }
#undef GROUP_FLAG
  return m;
}

/* the target pc24 of an exit op (~0: not known) */
static uint32_t exit_pc24(const LiftRegion *r, const T1Key *k, const LiftOp *o) {
  if (o->op == LO_JUMP) return r->op[o->a].op == LO_CONST ? r->op[o->a].k & 0xffffff : ~0u;
  return (k->pc24 & 0xff0000u) | (o->k & 0xffff);
}
/* whether the set has a region for pc24 */
static bool targets(const T1Key *key, uint32_t n, uint32_t pc24) {
  for (uint32_t j = 0; j < n; j++) if (key[j].pc24 == pc24) return true;
  return false;
}

/* whether the instruction that ends at exit op o (an END or a JUMP) made a
 * general access (a T1_RD or T1_WR, not WRAM or ROM): the exit then has the
 * event test, and may return instead of going on */
static bool exit_due(const LiftRegion *r, const LiftOp *o) {
  if (o->op != LO_END && o->op != LO_JUMP) return false;
  for (const LiftOp *p = o - 1; p >= r->op && p->op != LO_SYNC; p--)
    if ((p->op == LO_LD8 && !(p->f & (kLiftOpWram | T1F_ROM))) || (p->op == LO_ST8 && !(p->f & kLiftOpWram))) return true;
  return false;
}

/* A transfer that is not forward goes on only if the lean loop's progress
 * rule lets it (T1_BACK, after the registers are stored), as translated
 * code's chaining does: else the C leaves with the target as pc. Forward:
 * a call or a return, or a jump or branch within its bank to a higher
 * address (from: the transferring instruction's pc). */
static bool backward(const LiftOp *xo, uint32_t from, uint32_t to) {
  if (xo->op == LO_JUMP && (xo->f & (kLiftOpCall | kLiftOpRet))) return false;
  return ((from ^ to) & 0xff0000u) || (to & 0xffffu) <= (from & 0xffffu);
}
/* OPT_IPA_FLAGS: the region an exit op of region ri always goes on to (a
 * forward goto, which has no budget check, into a region whose entry guard
 * it proves or that has none; not an exit with the event test), or -1 */
static int sure_next(const LiftRegion *const *reg, uint32_t ri, const LiftOp *o, const T1Key *key, uint32_t n) {
  if (!s_link || !(s_link->opt & OPT_IPA_FLAGS)) return -1;
  if (o->op != LO_EXITIF && o->op != LO_END && o->op != LO_JUMP) return -1;
  const LiftRegion *r = reg[ri];
  if (exit_due(r, o) && g_t1c_plant != 97) return -1;
  const LiftSnap *s = &r->snap[o->c];
  const LiftOp *mo = &r->op[s->r[LR_MF]], *xo = &r->op[s->r[LR_XF]];
  const uint32_t pc24 = exit_pc24(r, &key[ri], o);
  if (pc24 == ~0u || mo->op != LO_CONST || xo->op != LO_CONST) return -1;
  /* (not a transfer back: the progress rule may stop it) */
  uint32_t in = 0;
  for (const LiftOp *p = r->op; p < o; p++) in += p->op == LO_SYNC;
  if (o->op == LO_END && in) in--;
  if (in < r->ninsn && backward(o, r->insn_pc[in] & 0xffffffu, pc24) && g_t1c_plant != 102) return -1;
  for (uint32_t j = ri + 1; j < n; j++)
    if (key[j].pc24 == pc24 && key[j].mf == (mo->k & 1) && key[j].xf == (xo->k & 1))
      return s_facts && s_facts[j].known && !proves(r, ri, s, j) ? -1 : (int)j;
  return -1;
}

/* OPT_IPA_FLAGS: the registers region ri reads before writing them, given
 * what its successors read (s_live): operands that are entry values, and
 * entry values passed through an exit whose continuation reads them. The
 * exits at an instruction's end count, to code not known: the event test's
 * after a general access (with main's clock, after every instruction), and the return limit's before a return (the
 * last SYNC's snapshot, or the entry values if it has none). */
static uint32_t reads(const LiftRegion *const *reg, uint32_t ri, const T1Key *key, uint32_t n) {
  const LiftRegion *r = reg[ri];
  uint32_t live = 0;
#define USE(v) do { const LiftOp *u_ = &r->op[v]; if (u_->op == LO_IN && !(g_t1c_plant == 37 && u_->k == LR_C)) live |= 1u << u_->k; } while (0)
#define PASS(s, after) do { for (int k = 0; k < LR_COUNT; k++) { const LiftOp *v = &r->op[(s)->r[k]]; \
    if (v->op != LO_IN) continue; \
    if (v->k != (uint32_t)k) live |= 1u << v->k;   /* (stored from another register's entry value) */ \
    else if ((after) >> k & 1) live |= 1u << k; } } while (0)
  /* the last SYNC before a return (its index + 1; 0: none) */
  uint32_t ret_sync = ~0u;
  if (r->n >= 2 && r->op[r->n - 2].op == LO_JUMP && (r->op[r->n - 2].f & kLiftOpRet)) {
    ret_sync = 0;
    for (uint32_t i = 0; i < r->n - 2; i++) if (r->op[i].op == LO_SYNC) ret_sync = i + 1;
    if (!ret_sync && g_t1c_plant != 98) live |= kAllRegs;
  }
  bool gen = false;
  uint32_t insn = 0;
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    switch (o->op) {
      case LO_NOP: case LO_CONST: case LO_IN: case LO_SYNC: break;
      default: USE(o->a); USE(o->b); if (o->op == LO_SEL) USE(o->c); break;
    }
    if ((o->op == LO_LD8 && !(o->f & (kLiftOpWram | T1F_ROM))) || (o->op == LO_ST8 && !(o->f & kLiftOpWram))) gen = true;
    if (o->op == LO_SYNC) {
      const bool test = s_plan ? s_plan[ri].after[insn] >= 0 : g_t1c_master;
      if ((gen || test || ret_sync == i + 1) && g_t1c_plant != 98) PASS(&r->snap[o->c], kAllRegs);
      gen = false; insn++;
    }
    if (o->op == LO_EXITIF || o->op == LO_END || o->op == LO_JUMP || o->op == LO_GUARD) {
      const int j = o->op == LO_GUARD ? -1 : sure_next(reg, ri, o, key, n);
      /* (with the clock, any exit may leave at the event: what the region did
       * not write itself must be right there; what it did, put_exit stores) */
      PASS(&r->snap[o->c], j < 0 || g_t1c_master ? kAllRegs : s_live[j] | (kAllRegs & ~kIpaRegs));
      if (o->op == LO_JUMP) break;
    }
  }
#undef PASS
#undef USE
  return live;
}

/* the ways on from an exit of region ri to pc24 (its snapshot s): gotos to
 * the function's regions for the key, and (OPT_NATIVE_CALL) a C call into
 * another function's region; what falls through returns */
/* whether region j can leave (how 2) before its first instruction ends: an
 * entry facts guard the way in does not prove, or a guard before its first
 * SYNC. The last instruction's pc is then stored before the goto (it is
 * otherwise stored only where the C returns). */
static bool early_fail(const LiftRegion *const *reg, uint32_t j, bool proven) {
  if (s_facts && s_facts[j].known && !proven) return true;
  const LiftRegion *r = reg[j];
  for (uint32_t i = 0; i < r->n; i++) {
    if (r->op[i].op == LO_SYNC) return false;
    if (r->op[i].op == LO_GUARD) return true;
  }
  return false;
}

static void put_back(FILE *f, const LiftOp *xo, uint32_t from, uint32_t to) {
  if (backward(xo, from, to) && g_t1c_plant != 100) {
    /* (asked once for the transfer, however many ways on are tried: t1_bk) */
    if (s_loc) fprintf(f, " && (t1_bk < 0 ? (t1_bk = T1_BACKV(0x%06xu, l_a, l_x, l_y)) : t1_bk)", to & 0xffffffu);   /* (the registers as stored: the locals) */
    else fprintf(f, " && (t1_bk < 0 ? (t1_bk = T1_BACK(0x%06xu)) : t1_bk)", to & 0xffffffu);
  }
}

/* OPT_LOCALS: how an exit leaves the function, for its returns: the groups
 * that may differ from the homes, pc (an expression) and the instructions */
typedef struct { uint32_t mask; const char *pcx; uint32_t insns; } T1Leave;

static void put_go(FILE *f, const LiftRegion *const *reg, uint32_t ri, const LiftSnap *s, uint32_t pc24,
                   const T1Key *key, uint32_t n, const LiftOp *xo, const char *lastx, uint32_t from, const T1Leave *lv) {
  for (uint32_t j = 0; j < n; j++) {
    if (key[j].pc24 != pc24) continue;
    const bool pv = s_facts && s_facts[j].known && proves(reg[ri], ri, s, j);
    if (g_t1c_plant == 4) fprintf(f, " if ((v%u & 1) == %u", s->r[LR_MF], key[j].mf);
    else fprintf(f, " if ((v%u & 1) == %u && (v%u & 1) == %u", s->r[LR_MF], key[j].mf, s->r[LR_XF], key[j].xf);
    put_back(f, xo, from, pc24);
    fprintf(f, ")");
    if (s_link && (s_link->opt & OPT_IPA_FLAGS) && j > ri) { fprintf(f, " {"); g_t1c_stats.budget_checks_dropped++; }   /* (forward: no budget check) */
    else if (s_loc) {
      fprintf(f, " { if (--budget < %d) { cpu->last = %s;", g_t1c_plant == 3 ? -1 : 0, lastx);
      leave(f, lv->mask, lv->pcx, lv->insns);
      fprintf(f, " cpu->budget = budget; return 3; }");
    }
    else fprintf(f, " { if (--budget < %d) { cpu->last = %s; cpu->budget = budget; return 3; }", g_t1c_plant == 3 ? -1 : 0, lastx);
    if (early_fail(reg, j, pv) && g_t1c_plant != 92) fprintf(f, " cpu->last = %s;", lastx);
    if (s_loc) { fprintf(f, " l_ins += %uu;", lv->insns); edge(j, lv->mask, false); }
    fprintf(f, " goto L%u%s; }", j, pv ? "_in" : "");
  }
  /* OPT_NATIVE_CALL: a call or jump to another function's region is a C call */
  const LiftRegion *r = reg[ri];
  const LiftOp *mo = &r->op[s->r[LR_MF]], *xop = &r->op[s->r[LR_XF]];
  uint32_t tf = 0, tl = 0;
  const bool ok = s_link && (s_link->opt & OPT_NATIVE_CALL) && pc24 != ~0u && mo->op == LO_CONST && xop->op == LO_CONST;
  const uint32_t kw = (pc24 & 0xffffff) | ((mo->k & 1) << 25) | ((xop->k & 1) << 24);
  const bool native = ok && s_link->where(s_link->ctx, kw, &tf, &tl);
  /* (T1FAR) a function not written beside this one (left out of RAM, or in
   * another load unit): found at run time, and called if it is in RAM;
   * otherwise the transfer leaves as before */
  const bool far = ok && !native && s_link->far && s_link->far(s_link->ctx, kw);
  if (native || far) {
    const bool call = xo->op == LO_JUMP && (xo->f & kLiftOpCall);
    if (far || call || tf != s_link->self) {
      /* (the last instruction is this one if the budget is out, or if the
       * callee fails its entry guard before running anything) */
      if (far) fprintf(f, " { int t1_fe = 0; T1Fn t1_ff;");
      fprintf(f, " if (cpu->depth < %u", s_link->maxdepth);
      put_back(f, xo, from, pc24);
      if (far) fprintf(f, " && (t1_ff = T1_FAR(0x%08xu, &t1_fe)) != 0", kw);
      fprintf(f, ") {");
      if (g_t1c_plant != 92) fprintf(f, " cpu->last = %s;", lastx);
      if (s_loc) {   /* (the callee reads and writes the homes, pc and the count) */
        fprintf(f, " if (--budget < 0) {");
        leave(f, lv->mask, lv->pcx, lv->insns);
        fprintf(f, " cpu->budget = budget; return 3; }");
        leave(f, lv->mask, lv->pcx, lv->insns);
        fprintf(f, " l_ins = 0;");
      } else fprintf(f, " if (--budget < 0) { cpu->budget = budget; return 3; }");
      if (far) fprintf(f, " cpu->budget = budget; cpu->depth++; int h = t1_ff(cpu, t1_fe); cpu->depth--; budget = cpu->budget;");
      else fprintf(f, " cpu->budget = budget; cpu->depth++; int h = t1f_%u(cpu, %u); cpu->depth--; budget = cpu->budget;", tf, tl);
      if (call) {
        const uint32_t ret = (uint32_t)r->pb << 16 | (r->op[r->n - 1].k & 0xffff);
        fprintf(f, " if (h > 1) return h;");
        if (g_t1c_plant == 41) fprintf(f, " if (1) {");
        else fprintf(f, " if (cpu->pc == 0x%04x && T1_IN_pb() == 0x%02x) {", ret & 0xffff, ret >> 16);
        for (uint32_t j = 0; j < n; j++)
          if (key[j].pc24 == ret) {
            if (s_loc) {   /* (the locals equal the homes again) */
              fprintf(f, " if (T1_IN_mf() == %u && T1_IN_xf() == %u) {", key[j].mf, key[j].xf);
              fill(f); edge(j, 0, true);
              fprintf(f, " goto L%u; }", j);
            } else if (s_plan) fprintf(f, " if (T1_IN_mf() == %u && T1_IN_xf() == %u) { if (t1_left <= %d) return 4; goto L%u; }", key[j].mf, key[j].xf, (int)s_plan[j].first, j);
            else fprintf(f, " if (T1_IN_mf() == %u && T1_IN_xf() == %u) goto L%u;", key[j].mf, key[j].xf, j);
          }
        fprintf(f, " } return h; }");
      } else fprintf(f, " return h; }");
      if (far) fprintf(f, " }");
    }
  }
}

/* The lean loop's "last pc" (cpu->last) as translated code gives it: for a
 * call or a return, just below its target (they are not loop heads); for
 * anything else, the last instruction run. lastx: it as a C expression. */
static void last_target(char *b, size_t nb, const char *t) {   /* (t: the target, an expression) */
  snprintf(b, nb, "((%s & 0xff0000u) | ((%s - 1u) & 0xffffu))", t, t);
}
/* after the instruction whose end is SYNC o (or, o NULL, instruction insns of region r) */
static void last_after(char *b, size_t nb, const LiftRegion *r, const LiftOp *o, uint32_t insns) {
  if (o && (o->f & kLiftOpCall) && g_t1c_plant != 96) {   /* (an inlined call: its target is the SYNC's next pc) */
    char t[24]; snprintf(t, sizeof t, "0x%06xu", (unsigned)((uint32_t)r->pb << 16 | (o->k & 0xffff)));
    last_target(b, nb, t);
  } else snprintf(b, nb, "0x%06xu", insns ? (unsigned)(r->insn_pc[insns - 1] & 0xffffff) : 0u);
}

static bool reg_adr(const LiftRegion *r, uint16_t a);
/* the largest value v can have, or ~0 */
static uint32_t most(const LiftRegion *r, uint32_t v, int depth) {
  const LiftOp *o = &r->op[v];
  if (o->op == LO_CONST) return o->k;
  if (depth > 12) return ~0u;
  uint32_t a, b;
  switch (o->op) {
    case LO_EQ0: case LO_NE0: case LO_GEU: return 1;
    case LO_ADD: case LO_OR:   /* (a | b <= a + b) */
      a = most(r, o->a, depth + 1); b = most(r, o->b, depth + 1);
      return a > 0xffff || b > 0xffff ? ~0u : a + b;
    case LO_AND: a = most(r, o->a, depth + 1); b = most(r, o->b, depth + 1); return a < b ? a : b;
    case LO_SEL: a = most(r, o->a, depth + 1); b = most(r, o->b, depth + 1); return a > b ? a : b;
    default: return ~0u;
  }
}
static void plan(const LiftRegion *r, T1Plan *p) {
  const uint32_t n = r->ninsn;
  p->after = malloc((n + 1) * sizeof *p->after); p->settle = calloc(n + 1, 1);
  uint32_t *cost = calloc(n + 1, sizeof *cost);   /* (~0: tested by itself) */
  for (uint32_t k = 0; k <= n; k++) { p->after[k] = -1; if (k < n) cost[k] = 2u * (r->insn_pc[k] >> 24 & 0xfu); }
  uint32_t k = 0;
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    if (o->op == LO_SYNC) { if (k < n) k++; continue; }
    if (cost[k] == ~0u) continue;
    if (o->op == LO_CYC) { const uint32_t c = most(r, o->a, 0); if (c > 0xffff) cost[k] = ~0u; else cost[k] += 6u * c; }
    else if (o->op == LO_LD8 || o->op == LO_ST8) {
      if (o->f & kLiftOpWram || (o->op == LO_LD8 && (o->f & T1F_ROM))) cost[k] += 2u;
      else cost[k] = g_t1c_plant == 118 ? cost[k] : ~0u;   /* (118: a general access inside a run) */
    }
    if (o->op == LO_JUMP || o->op == LO_END) break;
  }
  int32_t *w = &p->first;
  *w = 0;
  for (k = 0; k < n; k++) {
    if (cost[k] == ~0u || cost[k] > (uint32_t)g_t1c_run) {
      if (k) p->settle[k - 1] = 1;
      w = &p->after[k]; *w = 0;
    } else {
      if (k && *w + cost[k] > (uint32_t)g_t1c_run) { w = &p->after[k - 1]; *w = 0; }
      *w += (int32_t)cost[k];
    }
  }
  if (g_t1c_plant == 117) p->first = p->first * 3 / 4;   /* (a run let in with too little time) */
  free(cost);
}
/* the most a goto to pc24 begins with, over the set's regions there (-1: none) */
static int32_t first_at(const T1Key *key, uint32_t n, uint32_t pc24) {
  int32_t w = -1;
  for (uint32_t j = 0; j < n; j++) if (key[j].pc24 == pc24 && s_plan[j].first > w) w = s_plan[j].first;
  return w;
}
/* (master) the event test's text: the time before the event is gone */
#define DUE_X (g_t1c_master ? "t1_left <= 0" : "T1_DUE()")
/* (master) instruction insn's fetched bytes' surcharge, added to t1_mc */
static void put_fetch(FILE *f, const LiftRegion *r, uint32_t insn) {
  if (insn >= r->ninsn || g_t1c_plant == 112) return;
  const uint32_t pc = r->insn_pc[insn] & 0xffffffu, len = (r->insn_pc[insn] >> 24) & 0xfu;
  fprintf(f, "  t1_mc +=");
  for (uint32_t b = 0; b < len; b++) fprintf(f, "%s T1_SUR(0x%06xu)", b ? " +" : "", (unsigned)((pc & 0xff0000u) | ((pc + b) & 0xffffu)));
  fprintf(f, "%s;\n", len ? "" : " 0");
}
/* (master) a data access's surcharge: 2 for WRAM (speed 8), else the
 * address's */
static void put_sur(FILE *f, const LiftRegion *r, const LiftOp *o) {
  if (!g_t1c_master || g_t1c_plant == 113) return;
  if (g_t1c_plant == 115 && !(o->f & kLiftOpWram)) fprintf(f, "  t1_left -= (int64_t)t1_mc; t1_mc = 0;\n");   /* (a deliberate error: the clock moved before a general access) */
  if (o->f & kLiftOpWram) fprintf(f, "  t1_mc += 2u;\n");
  else if (reg_adr(r, o->a)) fprintf(f, "  t1_mc += T1_SUR(0x%06xu);\n", (unsigned)(r->op[o->a].k & 0xffffffu));
  else fprintf(f, "  t1_mc += T1_SUR(v%u & 0xffffffu);\n", o->a);
}
/* leave region ri for pc24 with how (0 or 1): a goto to the set's region
 * for the key, else a return. jv: a jump's target value (pc and PB from it;
 * pc24 is its constant, or ~0 when it has none), else 0. lastsync: the
 * region's last SYNC before the exit (its "last pc", for an END). */
static void put_exit(FILE *f, const LiftRegion *const *reg, uint32_t ri, const LiftSnap *s, uint32_t pc24, int how,
                     uint32_t insns, const T1Key *key, uint32_t n, bool budget, uint32_t jv, const LiftOp *xo, bool due,
                     const LiftOp *lastsync) {
  char lastx[96];
  if (xo->op == LO_JUMP && (xo->f & (kLiftOpCall | kLiftOpRet)) && g_t1c_plant != 96) {
    char t[24]; snprintf(t, sizeof t, "v%u", jv);
    last_target(lastx, sizeof lastx, t);
  } else last_after(lastx, sizeof lastx, reg[ri], xo->op == LO_END ? lastsync : NULL, insns);
  fprintf(f, "{");
  fprintf(f, " int t1_bk = -1; (void)t1_bk;");   /* (the progress rule's answer, asked once: put_back) */
  char duex[40] = "";
  if (s_plan) {   /* (one test for the run the target begins with; none where the C returns, or calls: the callee's own) */
    fprintf(f, " t1_left -= (int64_t)(t1_acc%s);", xo->op != LO_END ? " + t1_mc" : "");
    int32_t w = pc24 == ~0u ? -1 : first_at(key, n, pc24);
    if (jv && pc24 == ~0u && s_link && (s_link->opt & OPT_DISPATCH) && s_link->targets && !(xo->f & kLiftOpRet)) {
      uint32_t t[16];
      const uint32_t nt = s_link->targets(s_link->ctx, reg[ri]->insn_pc[reg[ri]->ninsn - 1] & 0xffffffu, t, 16);
      for (uint32_t i = 0; i < nt; i++) { const int32_t v = first_at(key, n, t[i]); if (v > w) w = v; }
    }
    due = w >= 0 && g_t1c_plant != 111;
    snprintf(duex, sizeof duex, "t1_left <= %d", (int)w);
  } else if (g_t1c_master && xo->op != LO_END) { fprintf(f, " t1_left -= (int64_t)t1_mc;"); due = g_t1c_plant != 111; }   /* (its instruction has finished) */
  if (!duex[0]) snprintf(duex, sizeof duex, "%s", DUE_X);
  const int sn = s_live ? sure_next(reg, ri, xo, key, n) : -1;
  const uint32_t skip = sn < 0 ? 0 : kIpaRegs & ~s_live[sn];
  uint32_t m = put_snap(f, reg[ri], ri, &key[ri], s, skip);
  char pcx[24];
  if (jv) snprintf(pcx, sizeof pcx, "(uint16_t)v%u", jv); else snprintf(pcx, sizeof pcx, "0x%04x", pc24 & 0xffff);
  if (s_loc) {   /* (pc and the count only where the C leaves) */
    if (jv && (pc24 == ~0u || (pc24 >> 16) != (key[ri].pc24 >> 16))) { fprintf(f, " l_pb = (uint8_t)(v%u >> 16);", jv); m |= M_PB; }
  } else {
    fprintf(f, " cpu->pc = %s;", pcx);
    if (jv && (pc24 == ~0u || (pc24 >> 16) != (key[ri].pc24 >> 16))) fprintf(f, " T1_OUT_pb((uint8_t)(v%u >> 16));", jv);
    fprintf(f, " cpu->insns += %u;%s", insns, g_t1c_notime || g_t1c_master ? "" : " cpu->cycles += cyc;");
  }
  const T1Leave lv = { s_cur | m, pcx, insns };
  /* (the instruction that ends here made a general access: the event test) */
  if (due && g_t1c_plant != 91) {
    if (s_loc) {
      fprintf(f, " if (%s) { cpu->last = %s;", duex, lastx);
      leave(f, lv.mask, pcx, insns);
      fprintf(f, "%s return 4; }", budget ? " cpu->budget = budget;" : "");
    } else {
      fprintf(f, " if (%s) {", duex);
      if (skip && g_t1c_plant != 116) put_snap(f, reg[ri], ri, &key[ri], s, kAllRegs & ~skip);   /* (what the goto leaves out) */
      fprintf(f, " cpu->last = %s;%s return 4; }", lastx, budget ? " cpu->budget = budget;" : "");
    }
  }
  const uint32_t from = insns ? reg[ri]->insn_pc[insns - 1] & 0xffffffu : key[ri].pc24;
  put_go(f, reg, ri, s, pc24, key, n, xo, lastx, from, &lv);
  /* OPT_DISPATCH: a computed jump (not a return) to the targets seen there */
  if (jv && pc24 == ~0u && s_link && (s_link->opt & OPT_DISPATCH) && s_link->targets && !(xo->f & kLiftOpRet)) {
    uint32_t t[16];
    const LiftRegion *r = reg[ri];
    const uint32_t nt = s_link->targets(s_link->ctx, r->insn_pc[r->ninsn - 1] & 0xffffffu, t, 16);
    for (uint32_t i = 0; i < nt; i++) {
      if (g_t1c_plant == 51 && i == 0) fprintf(f, " if (1) {");
      else fprintf(f, " if (v%u == 0x%06xu) {", jv, t[i]);
      put_go(f, reg, ri, s, t[i], key, n, xo, lastx, from, &lv);
      fprintf(f, " }");
    }
  }
  fprintf(f, " cpu->last = %s;", lastx);
  if (s_loc) leave(f, lv.mask, pcx, insns);
  fprintf(f, "%s return %d; }\n", budget ? " cpu->budget = budget;" : "", how);
}

/* a general access at a constant address in the hardware registers
 * ($2100-$5FFF of a system bank): the build's direct register call
 * (T1_RD_REG, T1_WR_REG), its device chosen when the C is compiled */
/* the open-bus latch a general read in instruction insn finds, as
 * translated code sets it before a slow read: the instruction's last byte,
 * (its address << 8 | the byte). (An instruction that makes a data access
 * has no immediate operand, so its length does not depend on M or X.) */
static uint32_t read_latch(const LiftRegion *r, uint32_t insn) {
  if (!s_link || !s_link->fetch || insn >= r->ninsn) return 0;
  const uint32_t pc = r->insn_pc[insn] & 0xffffff;
  const int len = lift816_oplen(s_link->fetch(s_link->fctx, pc), true, true);
  const uint32_t a = (pc & 0xff0000u) | ((pc + (uint32_t)len - 1u + (g_t1c_plant == 99 ? 1u : 0u)) & 0xffffu);
  return a << 8 | s_link->fetch(s_link->fctx, a);
}

static bool reg_adr(const LiftRegion *r, uint16_t a) {
  if (r->op[a].op != LO_CONST) return false;
  const uint32_t v = r->op[a].k & 0xffffff, o = v & 0xffff;
  return !(v & 0x400000u) && o >= 0x2100u && o < 0x6000u;
}

/* op i and the next: the halves of one word access (kLiftOpWord) that may
 * reach the bus (neither proved WRAM or ROM): T1_RD16 or T1_WR16 makes it,
 * which on N64 is one access where the bus takes the pair as one
 * (bridge_hw_word) -- the hardware registers, where two byte accesses differ
 * (each sound port read, for one, gives the sound CPU its time). */
static bool word_pair(const LiftRegion *r, uint32_t i) {
  if (g_t1c_plant == 101 || i + 1 >= r->n) return false;
  const LiftOp *a = &r->op[i], *b = &r->op[i + 1];
  const uint8_t no = kLiftOpWram | T1F_ROM;
  return (a->op == LO_LD8 || a->op == LO_ST8) && b->op == a->op && (a->f & kLiftOpWord) && (b->f & kLiftOpWordHi) &&
         !(a->f & no) && !(b->f & no);
}

static int check(const LiftRegion *r) {
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    if (o->op >= LO_COUNT) return -1;
    if ((o->op == LO_SHL || o->op == LO_SHR) && o->k >= 32) return -1;
    if (o->op == LO_SYNC || o->op == LO_EXITIF || o->op == LO_GUARD || o->op == LO_END || o->op == LO_JUMP) {
      if (o->c >= r->nsnap) return -1;
    }
  }
  return r->n && r->op[r->n - 1].op == LO_END ? 0 : -1;
}

int t1c_routine(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n) {
  return t1c_function(f, name, reg, key, n, false, NULL, NULL);
}

static int function_body(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n, bool entries,
                         const T1Facts *facts, const T1Link *link);

int t1c_function(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n, bool entries,
                 const T1Facts *facts, const T1Link *link) {
  s_loc = entries && link && (link->opt & OPT_LOCALS) && g_t1c_notime;
  if (!s_loc) return function_body(f, name, reg, key, n, entries, facts, link);
  /* OPT_LOCALS: a silent first pass records the gotos; the fixed point gives
   * what may differ from the homes on the way into each region */
  s_din = calloc(n ? n : 1, sizeof *s_din);
  s_nedge = 0;
  FILE *nul = tmpfile();
  if (!nul) { free(s_din); s_din = NULL; return -1; }
  const T1cStats keep = g_t1c_stats;
  s_record = true;
  int rc = function_body(nul, name, reg, key, n, entries, facts, link);
  s_record = false;
  fclose(nul);
  g_t1c_stats = keep;
  if (!rc) {
    /* (a recorded mask is the exit's own stores: s_din was 0 in the first
     * pass; the region's s_din is added here, except after a fill) */
    for (bool changed = true; changed;) {
      changed = false;
      for (uint32_t e = 0; e < s_nedge; e++) {
        const T1Edge *g = &s_edge[e];
        const uint32_t add = g->fresh ? 0 : g->mask | s_din[g->from];
        if ((s_din[g->to] | add) != s_din[g->to]) { s_din[g->to] |= add; changed = true; }
      }
    }
    if (g_t1c_plant == 103) for (uint32_t j = 0; j < n; j++) s_din[j] = 0;   /* (nothing written back that came in changed) */
    rc = function_body(f, name, reg, key, n, entries, facts, link);
  }
  free(s_din); s_din = NULL;
  s_loc = false;
  return rc;
}

static int function_body(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n, bool entries,
                         const T1Facts *facts, const T1Link *link) {
  s_facts = facts; s_link = link;
  bool budget = link && (link->opt & OPT_NATIVE_CALL);
  for (uint32_t ri = 0; ri < n; ri++) {
    const LiftRegion *r = reg[ri];
    if (check(r)) return -1;
    for (uint32_t i = 0; i < r->n; i++)
      if ((r->op[i].op == LO_EXITIF || r->op[i].op == LO_END || r->op[i].op == LO_JUMP) && targets(key, n, exit_pc24(r, &key[ri], &r->op[i])))
        budget = true;
  }
  s_plan = NULL; s_wmax = 0;
  if (g_t1c_master && g_t1c_run > 0) {
    s_plan = calloc(n ? n : 1, sizeof *s_plan);
    for (uint32_t ri = 0; ri < n; ri++) { plan(reg[ri], &s_plan[ri]); if ((uint32_t)s_plan[ri].first > s_wmax) s_wmax = (uint32_t)s_plan[ri].first; }
  }
  s_live = NULL;
  if (link && (link->opt & OPT_IPA_FLAGS)) {   /* (least fixed point: start from nothing read) */
    s_live = calloc(n ? n : 1, sizeof *s_live);
    for (bool changed = true; changed;) {
      changed = false;
      for (uint32_t ri = n; ri-- > 0;) {
        const uint32_t l = reads(reg, ri, key, n);
        if (l != s_live[ri]) { s_live[ri] = l; changed = true; }
      }
    }
  }
  const bool lay = link && (link->opt & OPT_LAYOUT);   /* (guard exits are unlikely) */
  const char *ex0 = lay ? "__builtin_expect(" : "", *ex1 = lay ? ", 0)" : "";
  if (link && link->attr) fprintf(f, "%s", link->attr);
  if (entries) {
    fprintf(f, "T1_FN int %s(T1Cpu *cpu, int entry) {\n", name);   /* (T1_FN: the build's placement) */
    if (budget) fprintf(f, "  int32_t budget = cpu->budget;\n");
    if (s_loc) {
      fprintf(f, "  uint32_t l_a, l_x, l_y, l_s, l_d, l_db, l_pb, l_nz, l_v, l_c, l_mf, l_xf, l_df, l_i, l_ins = 0;\n ");
      fill(f);
      fprintf(f, "\n");
    }
    if (s_plan) fprintf(f, "  if (t1_left <= %u) return 4;\n", s_wmax);   /* (nothing run: whoever called stored pc and the last pc) */
    fprintf(f, "  switch (entry) {");
    for (uint32_t ri = 0; ri < n; ri++) fprintf(f, " case %u: goto L%u;", ri, ri);
    fprintf(f, " default: return -1; }\n");
  } else {
    fprintf(f, "int %s(T1Cpu *cpu) {\n", name);
    if (budget) fprintf(f, "  int32_t budget = cpu->budget;\n");
  }
  for (uint32_t ri = 0; ri < n; ri++) {
    const LiftRegion *r = reg[ri];
    fprintf(f, "L%u: { /* %06x M%u X%u */\n", ri, (unsigned)key[ri].pc24, key[ri].mf, key[ri].xf);
    s_ri = ri; s_cur = s_din ? s_din[ri] : 0;
    char ib[40];
    if (facts && facts[ri].known) {   /* the entry facts' guard (OPT_STATE_FACTS) */
      const T1Facts *g = &facts[ri];
      fprintf(f, "  if (%s0", ex0);
      if (g->known & T1K_D) fprintf(f, " || %s != 0x%x", in_x(LR_D, ib, sizeof ib), g->d);
      if ((g->known & T1K_DB) && g_t1o_plant != 11) fprintf(f, " || %s != 0x%x", in_x(LR_DB, ib, sizeof ib), g->db);
      if (g->known & T1K_BIN) fprintf(f, " || %s", in_x(LR_DF, ib, sizeof ib));
      if (g->known & T1K_S) fprintf(f, " || (uint16_t)(%s - 0x%x) > 0x%x", in_x(LR_S, ib, sizeof ib), g->smin, (unsigned)(g->smax - g->smin));
      fprintf(f, "%s) {", ex1);
      if (s_loc) { char px[8]; snprintf(px, sizeof px, "0x%04x", key[ri].pc24 & 0xffff); leave(f, s_cur, px, 0); }
      fprintf(f, "%s return 2; }\n", budget ? " cpu->budget = budget;" : "");
      fprintf(f, "L%u_in:;\n", ri);
    }
    if (g_t1c_master) { fprintf(f, "  uint32_t t1_mc = 0;\n%s", s_plan ? "  uint32_t t1_acc = 0;\n" : ""); put_fetch(f, r, 0); }
    else if (!g_t1c_notime) fprintf(f, "  uint32_t cyc = 0;\n");
    const char *cycs = g_t1c_notime || g_t1c_master ? "" : " cpu->cycles += cyc;";
    uint32_t syncs = 0;
    bool gen = false;   /* a general access (T1_RD, T1_WR) since the last instruction's end */
    const LiftOp *lastsync = NULL;
    /* a return (RTS, RTL) ends the region: where its instruction begins, the
     * test translated code makes before it does anything (the run's return
     * limit, T1_RET_STOP) */
    uint32_t ret_at = ~0u;
    const LiftOp *jo = r->n >= 2 && r->op[r->n - 2].op == LO_JUMP ? &r->op[r->n - 2] : NULL;
    if (jo && (jo->f & kLiftOpRet)) {
      ret_at = 0;
      for (uint32_t i = 0; i < r->n - 2; i++) if (r->op[i].op == LO_SYNC) ret_at = i + 1;
    }
    for (uint32_t i = 0; i < r->n; i++) {
      const LiftOp *o = &r->op[i];
      if (i == ret_at) {
        const bool lng = jo->f & kLiftOpLong;
        char sx[24];
        if (lastsync) snprintf(sx, sizeof sx, "v%u", r->snap[lastsync->c].r[LR_S]); else in_x(LR_S, sx, sizeof sx);
        const uint32_t rpc = r->insn_pc[syncs] & 0xffffff;
        if (g_t1c_plant != 93) {
          fprintf(f, "  if (%sT1_RET_STOP(%s, %u)%s) {", ex0, sx, lng, ex1);
          if (s_plan) fprintf(f, " t1_left -= (int64_t)t1_acc;");
          const uint32_t m = lastsync ? put_snap(f, r, ri, &key[ri], &r->snap[lastsync->c], 0) : 0;
          if (s_loc) {
            char px[8]; snprintf(px, sizeof px, "0x%04x", rpc & 0xffff);
            leave(f, s_cur | m, px, syncs);
            fprintf(f, " cpu->last = 0x%06xu;%s return 0; }\n", rpc, budget ? " cpu->budget = budget;" : "");
          } else
            fprintf(f, " cpu->pc = 0x%04x; cpu->insns += %u;%s cpu->last = 0x%06xu;%s return 0; }\n",
                    rpc & 0xffff, syncs, cycs, rpc, budget ? " cpu->budget = budget;" : "");
        }
      }
      switch (o->op) {
        case LO_NOP: break;
        case LO_CONST: fprintf(f, "  const uint32_t v%u = 0x%xu;\n", i, (unsigned)o->k); break;
        case LO_IN: fprintf(f, "  const uint32_t v%u = %s;\n", i, in_x((int)o->k, ib, sizeof ib)); break;
        case LO_ADD: fprintf(f, "  const uint32_t v%u = v%u + v%u;\n", i, o->a, o->b); break;
        case LO_SUB: fprintf(f, "  const uint32_t v%u = v%u - v%u;\n", i, o->a, o->b); break;
        case LO_AND: fprintf(f, "  const uint32_t v%u = v%u & v%u;\n", i, o->a, o->b); break;
        case LO_OR: fprintf(f, "  const uint32_t v%u = v%u | v%u;\n", i, o->a, o->b); break;
        case LO_XOR: fprintf(f, "  const uint32_t v%u = v%u ^ v%u;\n", i, o->a, o->b); break;
        case LO_SHL: fprintf(f, "  const uint32_t v%u = v%u << %u;\n", i, o->a, (unsigned)o->k); break;
        case LO_SHR: fprintf(f, "  const uint32_t v%u = v%u >> %u;\n", i, o->a, (unsigned)o->k); break;
        case LO_EQ0: fprintf(f, "  const uint32_t v%u = v%u == 0;\n", i, o->a); break;
        case LO_NE0: fprintf(f, "  const uint32_t v%u = v%u != 0;\n", i, o->a); break;
        case LO_GEU: fprintf(f, "  const uint32_t v%u = v%u >= v%u;\n", i, o->a, o->b); break;
        case LO_SEL:
          if (g_t1c_plant == 2) fprintf(f, "  const uint32_t v%u = v%u ? v%u : v%u;\n", i, o->c, o->b, o->a);
          else fprintf(f, "  const uint32_t v%u = v%u ? v%u : v%u;\n", i, o->c, o->a, o->b);
          break;
        case LO_LD8:
          put_sur(f, r, o);
          if (word_pair(r, i)) {
            put_sur(f, r, &r->op[i + 1]);   /* a word access: one read where the bus takes the pair as one */
            fprintf(f, "  const uint32_t w%u = T1_RD16(v%u & 0xffffffu, v%u & 0xffffffu, 0x%08xu);\n", i, o->a, r->op[i + 1].a, read_latch(r, syncs));
            fprintf(f, "  const uint32_t v%u = w%u & 0xffu;\n  const uint32_t v%u = w%u >> 8;\n", i, i, i + 1, i);
            gen = true; i++;
          }
          else if (o->f & kLiftOpWram) fprintf(f, "  const uint32_t v%u = T1_RDW(v%u);\n", i, o->a);
          else if (o->f & T1F_ROM) fprintf(f, "  const uint32_t v%u = T1_RDR(v%u & 0xffffffu);\n", i, o->a);
          else if (reg_adr(r, o->a)) { fprintf(f, "  const uint32_t v%u = T1_RD_REG(0x%06xu, 0x%08xu);\n", i, (unsigned)r->op[o->a].k, read_latch(r, syncs)); gen = true; }
          else { fprintf(f, "  const uint32_t v%u = T1_RD(v%u & 0xffffffu, 0x%08xu);\n", i, o->a, read_latch(r, syncs)); gen = true; }
          break;
        case LO_ST8:
          put_sur(f, r, o);
          if (word_pair(r, i)) {
            put_sur(f, r, &r->op[i + 1]);
            fprintf(f, "  T1_WR16(v%u & 0xffffffu, v%u & 0xffffffu, (v%u & 0xffu) | (v%u & 0xffu) << 8);\n", o->a, r->op[i + 1].a, o->b, r->op[i + 1].b);
            gen = true; i++;
          }
          else if (o->f & kLiftOpWram) fprintf(f, "  T1_WRW(v%u, (uint8_t)v%u);\n", o->a, o->b);
          else if (reg_adr(r, o->a)) { fprintf(f, "  T1_WR_REG(0x%06xu, (uint8_t)v%u);\n", (unsigned)r->op[o->a].k, o->b); gen = true; }
          else { fprintf(f, "  T1_WR(v%u & 0xffffffu, (uint8_t)v%u);\n", o->a, o->b); gen = true; }
          break;
        case LO_CYC:
          if (g_t1c_master) fprintf(f, "  t1_mc += 6u * v%u;\n", o->a);
          else if (!g_t1c_notime) fprintf(f, "  cyc += v%u;\n", o->a);
          break;
        case LO_SYNC: {
          syncs++;
          /* An instruction that made a general access ends: if the event
           * fell due in it, leave here (how 4), as translated code does. */
          char duex[40]; snprintf(duex, sizeof duex, "%s", DUE_X);
          bool test = g_t1c_master && g_t1c_plant != 114;
          if (s_plan) {
            const T1Plan *p = &s_plan[ri];
            const bool last = i + 1 < r->n && r->op[i + 1].op == LO_END;   /* (the exit's own test) */
            test = p->after[syncs - 1] >= 0 && !last;
            if (test || p->settle[syncs - 1]) fprintf(f, "  t1_left -= (int64_t)(t1_acc + t1_mc); t1_acc = 0; t1_mc = 0;\n");
            else fprintf(f, "  t1_acc += t1_mc; t1_mc = 0;\n");
            if (test) snprintf(duex, sizeof duex, "t1_left <= %d", (int)p->after[syncs - 1]);
            gen = false; test = test && g_t1c_plant != 114;
          } else if (g_t1c_master) fprintf(f, "  t1_left -= (int64_t)t1_mc; t1_mc = 0;\n");
          if ((gen || test) && g_t1c_plant != 91) {
            char lx[96]; last_after(lx, sizeof lx, r, o, syncs);
            fprintf(f, "  if (%s%s%s) {", ex0, duex, ex1);
            const uint32_t m = put_snap(f, r, ri, &key[ri], &r->snap[o->c], 0);
            if (s_loc) {
              char px[8]; snprintf(px, sizeof px, "0x%04x", (unsigned)o->k & 0xffff);
              leave(f, s_cur | m, px, syncs);
              fprintf(f, " cpu->last = %s;%s return 4; }\n", lx, budget ? " cpu->budget = budget;" : "");
            } else
              fprintf(f, " cpu->pc = 0x%04x; cpu->insns += %u;%s cpu->last = %s;%s return 4; }\n",
                      (unsigned)o->k & 0xffff, syncs, cycs, lx, budget ? " cpu->budget = budget;" : "");
          }
          gen = false;
          lastsync = o;
          if (g_t1c_master) put_fetch(f, r, syncs);   /* (the next instruction's bytes) */
          break;
        }
        case LO_EXITIF:
          fprintf(f, "  if (v%u) ", o->a);
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 1, syncs + (g_t1c_plant == 1 ? 0 : 1), key, n, budget, 0, o, false, lastsync);
          break;
        case LO_GUARD:
          fprintf(f, "  if (%s!v%u%s) {", ex0, o->a, ex1);
          if (s_plan) fprintf(f, " t1_left -= (int64_t)t1_acc;");
          {
            const uint32_t m = put_snap(f, r, ri, &key[ri], &r->snap[o->c], 0);
            if (s_loc) { char px[8]; snprintf(px, sizeof px, "0x%04x", (unsigned)o->k & 0xffff); leave(f, s_cur | m, px, syncs); }
            else fprintf(f, " cpu->pc = 0x%04x; cpu->insns += %u;%s", (unsigned)o->k & 0xffff, syncs, cycs);
          }
          if (syncs) { char lx[96]; last_after(lx, sizeof lx, r, lastsync, syncs); fprintf(f, " cpu->last = %s;", lx); }
          fprintf(f, "%s return 2; }\n", budget ? " cpu->budget = budget;" : "");
          break;
        case LO_END:
          fprintf(f, "  ");
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 0, syncs, key, n, budget, 0, o, gen, lastsync);
          break;
        case LO_JUMP:
          fprintf(f, "  ");
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 0, syncs + 1, key, n, budget, o->a, o, gen, lastsync);
          i = r->n;   /* (what follows is never reached) */
          break;
      }
    }
    fprintf(f, "}\n");
  }
  fprintf(f, "}\n");
  free(s_live); s_live = NULL;
  if (s_plan) { for (uint32_t ri = 0; ri < n; ri++) { free(s_plan[ri].after); free(s_plan[ri].settle); } free(s_plan); s_plan = NULL; }
  return 0;
}
