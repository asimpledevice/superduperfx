/* t1c: the IR-to-C back end (t1c.h). */
#include "t1c.h"

int g_t1c_plant;

static const char *const kField[LR_COUNT] = { "a", "x", "y", "s", "d", "db",
  "n", "v", "mf", "xf", "df", "i", "z", "c" };

/* The guest state lives in *cpu. A region reads its entry values from it
 * (LO_IN, before anything is written), and an exit stores the registers the
 * region changed, masked as lift816_eval masks them, then pc, the counts and
 * the budget; a transfer to another region of the set goes through *cpu too. */
static void put_snap(FILE *f, const LiftRegion *r, const T1Key *key, const LiftSnap *s) {
  for (int k = 0; k < LR_COUNT; k++) {
    const uint16_t v = s->r[k];
    if (r->op[v].op == LO_IN && r->op[v].k == (uint32_t)k) continue;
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

/* leave region ri for pc24 with how (0 or 1): a goto to the set's region
 * for the key, else a return. jv: a jump's target value (pc and PB from it;
 * pc24 is its constant, or ~0 when it has none), else 0. */
static void put_exit(FILE *f, const LiftRegion *const *reg, uint32_t ri, const LiftSnap *s, uint32_t pc24, int how,
                     uint32_t insns, const T1Key *key, uint32_t n, bool budget, uint32_t jv) {
  fprintf(f, "{");
  put_snap(f, reg[ri], &key[ri], s);
  if (jv) {
    fprintf(f, " cpu->pc = (uint16_t)v%u;", jv);
    if (pc24 == ~0u || (pc24 >> 16) != (key[ri].pc24 >> 16)) fprintf(f, " cpu->pb = (uint8_t)(v%u >> 16);", jv);
  } else fprintf(f, " cpu->pc = 0x%04x;", pc24 & 0xffff);
  fprintf(f, " cpu->insns += %u; cpu->cycles += cyc;", insns);
  for (uint32_t j = 0; j < n; j++) {
    if (key[j].pc24 != pc24) continue;
    if (g_t1c_plant == 4) fprintf(f, " if ((v%u & 1) == %u)", s->r[LR_MF], key[j].mf);
    else fprintf(f, " if ((v%u & 1) == %u && (v%u & 1) == %u)", s->r[LR_MF], key[j].mf, s->r[LR_XF], key[j].xf);
    fprintf(f, " { if (--budget < %d) { cpu->budget = budget; return 3; } goto L%u; }", g_t1c_plant == 3 ? -1 : 0, j);
  }
  fprintf(f, "%s return %d; }\n", budget ? " cpu->budget = budget;" : "", how);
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
  return t1c_function(f, name, reg, key, n, false);
}

int t1c_function(FILE *f, const char *name, const LiftRegion *const *reg, const T1Key *key, uint32_t n, bool entries) {
  bool budget = false;
  for (uint32_t ri = 0; ri < n; ri++) {
    const LiftRegion *r = reg[ri];
    if (check(r)) return -1;
    for (uint32_t i = 0; i < r->n; i++)
      if ((r->op[i].op == LO_EXITIF || r->op[i].op == LO_END || r->op[i].op == LO_JUMP) && targets(key, n, exit_pc24(r, &key[ri], &r->op[i])))
        budget = true;
  }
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
    fprintf(f, "L%u: { /* %06x M%u X%u */\n  uint32_t cyc = 0;\n", ri, (unsigned)key[ri].pc24, key[ri].mf, key[ri].xf);
    uint32_t syncs = 0;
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
          else fprintf(f, "  const uint32_t v%u = T1_RD(v%u & 0xffffffu);\n", i, o->a);
          break;
        case LO_ST8:
          if (o->f & kLiftOpWram) fprintf(f, "  T1_WRW(v%u, (uint8_t)v%u);\n", o->a, o->b);
          else fprintf(f, "  T1_WR(v%u & 0xffffffu, (uint8_t)v%u);\n", o->a, o->b);
          break;
        case LO_CYC: fprintf(f, "  cyc += v%u;\n", o->a); break;
        case LO_SYNC: syncs++; break;
        case LO_EXITIF:
          fprintf(f, "  if (v%u) ", o->a);
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 1, syncs + (g_t1c_plant == 1 ? 0 : 1), key, n, budget, 0);
          break;
        case LO_GUARD:
          fprintf(f, "  if (!v%u) {", o->a);
          put_snap(f, r, &key[ri], &r->snap[o->c]);
          fprintf(f, " cpu->pc = 0x%04x; cpu->insns += %u; cpu->cycles += cyc;%s return 2; }\n",
                  (unsigned)o->k & 0xffff, syncs, budget ? " cpu->budget = budget;" : "");
          break;
        case LO_END:
          fprintf(f, "  ");
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 0, syncs, key, n, budget, 0);
          break;
        case LO_JUMP:
          fprintf(f, "  ");
          put_exit(f, reg, ri, &r->snap[o->c], exit_pc24(r, &key[ri], o), 0, syncs + 1, key, n, budget, o->a);
          i = r->n;   /* (what follows is never reached) */
          break;
      }
    }
    fprintf(f, "}\n");
  }
  fprintf(f, "}\n");
  return 0;
}
