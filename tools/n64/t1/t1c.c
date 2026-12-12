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

static const char *const kField[LR_COUNT] = { "a", "x", "y", "s", "d", "db",
  "n", "v", "mf", "xf", "df", "i", "z", "c" };

/* The guest state lives in *cpu. A region reads its entry values from it
 * (LO_IN, before anything is written), and an exit stores the registers the
 * region changed, masked as lift816_eval masks them, then pc, the counts and
 * the budget; a transfer to another region of the set goes through *cpu too. */
static void put_snap(FILE *f, const LiftRegion *r, uint32_t ri, const T1Key *key, const LiftSnap *s, uint32_t dead) {
  for (int k = 0; k < LR_COUNT; k++) {
    const uint16_t v = s->r[k];
    if (r->op[v].op == LO_IN && r->op[v].k == (uint32_t)k) continue;
    if (dead >> k & 1) { g_t1c_stats.stores_skipped++; continue; }
    if (fact_const(r, ri, k, v)) continue;
    /* M and X as they were at the entry (the key's: the caller's contract) */
    if (r->op[v].op == LO_CONST && ((k == LR_MF && r->op[v].k == key->mf) || (k == LR_XF && r->op[v].k == key->xf))) continue;
    if (k <= LR_D) fprintf(f, " cpu->%s = (uint16_t)v%u;", kField[k], v);
    else if (k == LR_DB) fprintf(f, " cpu->%s = (uint8_t)v%u;", kField[k], v);
    else fprintf(f, " cpu->%s = v%u & 1;", kField[k], v);
  }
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

/* OPT_IPA_FLAGS: the region an exit op of region ri always goes on to (a
 * forward goto, which has no budget check, into a region whose entry guard
 * it proves or that has none), or -1 */
static int sure_next(const LiftRegion *const *reg, uint32_t ri, const LiftOp *o, const T1Key *key, uint32_t n) {
  if (!s_link || !(s_link->opt & OPT_IPA_FLAGS)) return -1;
  if (o->op != LO_EXITIF && o->op != LO_END && o->op != LO_JUMP) return -1;
  const LiftRegion *r = reg[ri];
  const LiftSnap *s = &r->snap[o->c];
  const LiftOp *mo = &r->op[s->r[LR_MF]], *xo = &r->op[s->r[LR_XF]];
  const uint32_t pc24 = exit_pc24(r, &key[ri], o);
  if (pc24 == ~0u || mo->op != LO_CONST || xo->op != LO_CONST) return -1;
  for (uint32_t j = ri + 1; j < n; j++)
    if (key[j].pc24 == pc24 && key[j].mf == (mo->k & 1) && key[j].xf == (xo->k & 1))
      return s_facts && s_facts[j].known && !proves(r, ri, s, j) ? -1 : (int)j;
  return -1;
}

/* OPT_IPA_FLAGS: the registers region ri reads before writing them, given
 * what its successors read (s_live): operands that are entry values, and
 * entry values passed through an exit whose continuation reads them */
static uint32_t reads(const LiftRegion *const *reg, uint32_t ri, const T1Key *key, uint32_t n) {
  const LiftRegion *r = reg[ri];
  uint32_t live = 0;
#define USE(v) do { const LiftOp *u_ = &r->op[v]; if (u_->op == LO_IN && !(g_t1c_plant == 37 && u_->k == LR_C)) live |= 1u << u_->k; } while (0)
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    switch (o->op) {
      case LO_NOP: case LO_CONST: case LO_IN: case LO_SYNC: break;
      default: USE(o->a); USE(o->b); if (o->op == LO_SEL) USE(o->c); break;
    }
    if (o->op == LO_EXITIF || o->op == LO_END || o->op == LO_JUMP || o->op == LO_GUARD) {
      const LiftSnap *s = &r->snap[o->c];
      const int j = o->op == LO_GUARD ? -1 : sure_next(reg, ri, o, key, n);
      const uint32_t after = j < 0 ? kAllRegs : s_live[j] | (kAllRegs & ~kIpaRegs);
      for (int k = 0; k < LR_COUNT; k++) {
        const LiftOp *v = &r->op[s->r[k]];
        if (v->op != LO_IN) continue;
        if (v->k != (uint32_t)k) live |= 1u << v->k;   /* (stored from another register's entry value) */
        else if (after >> k & 1) live |= 1u << k;
      }
      if (o->op == LO_JUMP) break;
    }
  }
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

static void put_go(FILE *f, const LiftRegion *const *reg, uint32_t ri, const LiftSnap *s, uint32_t pc24,
                   const T1Key *key, uint32_t n, const LiftOp *xo, uint32_t lastpc) {
  for (uint32_t j = 0; j < n; j++) {
    if (key[j].pc24 != pc24) continue;
    const bool pv = s_facts && s_facts[j].known && proves(reg[ri], ri, s, j);
    if (g_t1c_plant == 4) fprintf(f, " if ((v%u & 1) == %u)", s->r[LR_MF], key[j].mf);
    else fprintf(f, " if ((v%u & 1) == %u && (v%u & 1) == %u)", s->r[LR_MF], key[j].mf, s->r[LR_XF], key[j].xf);
    if (s_link && (s_link->opt & OPT_IPA_FLAGS) && j > ri) { fprintf(f, " {"); g_t1c_stats.budget_checks_dropped++; }   /* (forward: no budget check) */
    else fprintf(f, " { if (--budget < %d) { cpu->last = 0x%06xu; cpu->budget = budget; return 3; }", g_t1c_plant == 3 ? -1 : 0, lastpc);
    if (early_fail(reg, j, pv) && g_t1c_plant != 92) fprintf(f, " cpu->last = 0x%06xu;", lastpc);
    fprintf(f, " goto L%u%s; }", j, pv ? "_in" : "");
  }
  /* OPT_NATIVE_CALL: a call or jump to another function's region is a C call */
  const LiftRegion *r = reg[ri];
  const LiftOp *mo = &r->op[s->r[LR_MF]], *xop = &r->op[s->r[LR_XF]];
  uint32_t tf, tl;
  if (s_link && (s_link->opt & OPT_NATIVE_CALL) && pc24 != ~0u && mo->op == LO_CONST && xop->op == LO_CONST &&
      s_link->where(s_link->ctx, (pc24 & 0xffffff) | ((mo->k & 1) << 25) | ((xop->k & 1) << 24), &tf, &tl)) {
    const bool call = xo->op == LO_JUMP && (xo->f & kLiftOpCall);
    if (call || tf != s_link->self) {
      /* (the last instruction is this one if the budget is out, or if the
       * callee fails its entry guard before running anything) */
      fprintf(f, " if (cpu->depth < %u) {", s_link->maxdepth);
      if (g_t1c_plant != 92) fprintf(f, " cpu->last = 0x%06xu;", lastpc);
      fprintf(f, " if (--budget < 0) { cpu->budget = budget; return 3; }");
      fprintf(f, " cpu->budget = budget; cpu->depth++; int h = t1f_%u(cpu, %u); cpu->depth--; budget = cpu->budget;", tf, tl);
      if (call) {
        const uint32_t ret = (uint32_t)r->pb << 16 | (r->op[r->n - 1].k & 0xffff);
        fprintf(f, " if (h > 1) return h;");
        if (g_t1c_plant == 41) fprintf(f, " if (1) {");
        else fprintf(f, " if (cpu->pc == 0x%04x && cpu->pb == 0x%02x) {", ret & 0xffff, ret >> 16);
        for (uint32_t j = 0; j < n; j++)
          if (key[j].pc24 == ret) fprintf(f, " if (cpu->mf == %u && cpu->xf == %u) goto L%u;", key[j].mf, key[j].xf, j);
        fprintf(f, " } return h; }");
      } else fprintf(f, " return h; }");
    }
  }
}

/* leave region ri for pc24 with how (0 or 1): a goto to the set's region
 * for the key, else a return. jv: a jump's target value (pc and PB from it;
 * pc24 is its constant, or ~0 when it has none), else 0. */
static void put_exit(FILE *f, const LiftRegion *const *reg, uint32_t ri, const LiftSnap *s, uint32_t pc24, int how,
                     uint32_t insns, const T1Key *key, uint32_t n, bool budget, uint32_t jv, const LiftOp *xo, bool due) {
  const uint32_t lastpc = insns ? reg[ri]->insn_pc[insns - 1] & 0xffffff : 0;
  fprintf(f, "{");
  const int sn = s_live ? sure_next(reg, ri, xo, key, n) : -1;
  put_snap(f, reg[ri], ri, &key[ri], s, sn < 0 ? 0 : kIpaRegs & ~s_live[sn]);
  if (jv) {
    fprintf(f, " cpu->pc = (uint16_t)v%u;", jv);
    if (pc24 == ~0u || (pc24 >> 16) != (key[ri].pc24 >> 16)) fprintf(f, " cpu->pb = (uint8_t)(v%u >> 16);", jv);
  } else fprintf(f, " cpu->pc = 0x%04x;", pc24 & 0xffff);
  fprintf(f, " cpu->insns += %u; cpu->cycles += cyc;", insns);
  /* (the instruction that ends here made a general access: the event test) */
  if (due && g_t1c_plant != 91) fprintf(f, " if (T1_DUE()) { cpu->last = 0x%06xu;%s return 4; }", lastpc, budget ? " cpu->budget = budget;" : "");
  put_go(f, reg, ri, s, pc24, key, n, xo, lastpc);
  /* OPT_DISPATCH: a computed jump (not a return) to the targets seen there */
  if (jv && pc24 == ~0u && s_link && (s_link->opt & OPT_DISPATCH) && s_link->targets && !(xo->f & kLiftOpRet)) {
    uint32_t t[16];
    const LiftRegion *r = reg[ri];
    const uint32_t nt = s_link->targets(s_link->ctx, r->insn_pc[r->ninsn - 1], t, 16);
    for (uint32_t i = 0; i < nt; i++) {
      if (g_t1c_plant == 51 && i == 0) fprintf(f, " if (1) {");
      else fprintf(f, " if (v%u == 0x%06xu) {", jv, t[i]);
      put_go(f, reg, ri, s, t[i], key, n, xo, lastpc);
      fprintf(f, " }");
    }
  }
  fprintf(f, " cpu->last = 0x%06xu;%s return %d; }\n", lastpc, budget ? " cpu->budget = budget;" : "", how);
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

int t1c_function(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n, bool entries,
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
  if (lay && link->attr) fprintf(f, "%s", link->attr);
  if (entries) {
    fprintf(f, "int %s(T1Cpu *cpu, int entry) {\n", name);
    if (budget) fprintf(f, "  int32_t budget = cpu->budget;\n");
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
    if (facts && facts[ri].known) {   /* the entry facts' guard (OPT_STATE_FACTS) */
      const T1Facts *g = &facts[ri];
      fprintf(f, "  if (%s0", ex0);
      if (g->known & T1K_D) fprintf(f, " || cpu->d != 0x%x", g->d);
      if ((g->known & T1K_DB) && g_t1o_plant != 11) fprintf(f, " || cpu->db != 0x%x", g->db);
      if (g->known & T1K_BIN) fprintf(f, " || cpu->df");
      if (g->known & T1K_S) fprintf(f, " || (uint16_t)(cpu->s - 0x%x) > 0x%x", g->smin, (unsigned)(g->smax - g->smin));
      fprintf(f, "%s) {%s return 2; }\n", ex1, budget ? " cpu->budget = budget;" : "");
      fprintf(f, "L%u_in:;\n", ri);
    }
    fprintf(f, "  uint32_t cyc = 0;\n");
    uint32_t syncs = 0;
    bool gen = false;   /* a general access (T1_RD, T1_WR) since the last instruction's end */
    for (uint32_t i = 0; i < r->n; i++) {
      const LiftOp *o = &r->op[i];
      switch (o->op) {
        case LO_NOP: break;
        case LO_CONST: fprintf(f, "  const uint32_t v%u = 0x%xu;\n", i, (unsigned)o->k); break;
        case LO_IN: fprintf(f, "  const uint32_t v%u = cpu->%s;\n", i, kField[o->k]); break;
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
          if (o->f & kLiftOpWram) fprintf(f, "  const uint32_t v%u = T1_RDW(v%u);\n", i, o->a);
          else if (o->f & T1F_ROM) fprintf(f, "  const uint32_t v%u = T1_RDR(v%u & 0xffffffu);\n", i, o->a);
          else { fprintf(f, "  const uint32_t v%u = T1_RD(v%u & 0xffffffu);\n", i, o->a); gen = true; }
          break;
        case LO_ST8:
          if (o->f & kLiftOpWram) fprintf(f, "  T1_WRW(v%u, (uint8_t)v%u);\n", o->a, o->b);
          else { fprintf(f, "  T1_WR(v%u & 0xffffffu, (uint8_t)v%u);\n", o->a, o->b); gen = true; }
          break;
        case LO_CYC: fprintf(f, "  cyc += v%u;\n", o->a); break;
        case LO_SYNC:
          syncs++;
          /* An instruction that made a general access ends: if the event
           * fell due in it, leave here (how 4), as translated code does. */
          if (gen && g_t1c_plant != 91) {
            fprintf(f, "  if (%sT1_DUE()%s) {", ex0, ex1);
            put_snap(f, r, ri, &key[ri], &r->snap[o->c], 0);
            fprintf(f, " cpu->pc = 0x%04x; cpu->insns += %u; cpu->cycles += cyc; cpu->last = 0x%06xu;%s return 4; }\n",
                    (unsigned)o->k & 0xffff, syncs, (unsigned)(r->insn_pc[syncs - 1] & 0xffffff), budget ? " cpu->budget = budget;" : "");
          }
          gen = false;
          break;
        case LO_EXITIF:
          fprintf(f, "  if (v%u) ", o->a);
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 1, syncs + (g_t1c_plant == 1 ? 0 : 1), key, n, budget, 0, o, false);
          break;
        case LO_GUARD:
          fprintf(f, "  if (%s!v%u%s) {", ex0, o->a, ex1);
          put_snap(f, r, ri, &key[ri], &r->snap[o->c], 0);
          fprintf(f, " cpu->pc = 0x%04x; cpu->insns += %u; cpu->cycles += cyc;", (unsigned)o->k & 0xffff, syncs);
          if (syncs) fprintf(f, " cpu->last = 0x%06xu;", (unsigned)(r->insn_pc[syncs - 1] & 0xffffff));
          fprintf(f, "%s return 2; }\n", budget ? " cpu->budget = budget;" : "");
          break;
        case LO_END:
          fprintf(f, "  ");
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 0, syncs, key, n, budget, 0, o, gen);
          break;
        case LO_JUMP:
          fprintf(f, "  ");
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 0, syncs + 1, key, n, budget, o->a, o, gen);
          i = r->n;   /* (what follows is never reached) */
          break;
      }
    }
    fprintf(f, "}\n");
  }
  fprintf(f, "}\n");
  free(s_live); s_live = NULL;
  return 0;
}
