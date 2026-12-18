/* t1prog: see t1prog.h. */
#include "t1prog.h"
#include <stdlib.h>
#include <string.h>

static int kfind(const uint32_t *keys, uint32_t n, uint32_t kw) {
  uint32_t lo = 0, hi = n;
  while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (keys[m] < kw) lo = m + 1; else hi = m; }
  return lo < n && keys[lo] == kw ? (int)lo : -1;
}

/* the widths a snapshot holds, if both are constants */
static bool snap_widths(const LiftRegion *r, const LiftSnap *s, bool *m, bool *x) {
  const LiftOp *a = &r->op[s->r[LR_MF]], *b = &r->op[s->r[LR_XF]];
  if (a->op != LO_CONST || b->op != LO_CONST) return false;
  *m = a->k & 1; *x = b->k & 1;
  return true;
}

/* the key word an exit op goes to, or ~0 */
static uint32_t exit_kw(const LiftRegion *r, uint32_t pc24, const LiftOp *o) {
  bool m, x;
  if (!snap_widths(r, &r->snap[o->c], &m, &x)) return ~0u;
  if (o->op == LO_JUMP) {
    if (r->op[o->a].op != LO_CONST) return ~0u;
    return t1_kw(r->op[o->a].k, m, x);
  }
  return t1_kw((pc24 & 0xff0000u) | (o->k & 0xffff), m, x);
}

/* the next pc of a region that ends at a jump (its END's k), with its bank */
static uint32_t after_jump(const LiftRegion *r) { return (uint32_t)r->pb << 16 | (r->op[r->n - 1].k & 0xffff); }

/* OPT_INLINE: the region a call ending q goes to, when it is a small leaf
 * (its one region ends at a return) in q's bank and the splice fits */
static int leaf_callee(const T1Prog *p, const LiftRegion *q, uint32_t pc24) {
  if (q->n < 2) return -1;
  const LiftOp *j = &q->op[q->n - 2];
  if (j->op != LO_JUMP || !(j->f & kLiftOpCall)) return -1;
  const int t = t1p_find(p, exit_kw(q, pc24, j));
  if (t < 0) return -1;
  const LiftRegion *c = p->reg[t].r;
  if (c->n < 2 || c->op[c->n - 2].op != LO_JUMP || !(c->op[c->n - 2].f & kLiftOpRet) || c->ninsn > 24) return -1;
  if ((c->pc0 >> 16) != (pc24 >> 16)) return -1;   /* (exits take the region's bank) */
  if (q->n + c->n > kLiftMaxOps || q->nsnap + c->nsnap > kLiftMaxSnaps || q->ninsn + c->ninsn > kLiftMaxInsns) return -1;
  return t;
}

/* splice callee c into q at the call that ends q: the call becomes an
 * instruction's end (a SYNC to c's entry) and c's inputs are q's values at
 * the call; q then ends as c does */
static void splice(LiftRegion *q, const LiftRegion *c) {
  static uint16_t map[kLiftMaxOps];
  LiftOp *j = &q->op[q->n - 2];
  const LiftSnap at = q->snap[j->c];
  /* (the SYNC keeps the call's flags: the emitter makes the call's record there) */
  j->op = g_t1o_plant == 61 ? LO_NOP : LO_SYNC; j->k = c->pc0 & 0xffff; j->a = j->b = 0;
  j->f = (uint8_t)(j->f & (kLiftOpCall | kLiftOpLong));
  q->n--;   /* (the END) */
  const uint32_t s0 = q->nsnap;
  map[0] = 0;
  for (uint32_t i = 1; i < c->n; i++) {
    const LiftOp *o = &c->op[i];
    if (o->op == LO_IN) { map[i] = at.r[o->k]; continue; }
    LiftOp n = *o;
    n.a = map[o->a]; n.b = map[o->b];
    if (o->op == LO_SEL) n.c = map[o->c];
    else if (o->op == LO_SYNC || o->op == LO_EXITIF || o->op == LO_GUARD || o->op == LO_END || o->op == LO_JUMP) n.c = (uint16_t)(o->c + s0);
    map[i] = (uint16_t)q->n;
    q->op[q->n++] = n;
  }
  for (uint32_t s = 0; s < c->nsnap; s++)
    for (int k = 0; k < LR_COUNT; k++) q->snap[s0 + s].r[k] = map[c->snap[s].r[k]];
  q->nsnap += c->nsnap;
  for (uint32_t i = 0; i < c->ninsn; i++) q->insn_pc[q->ninsn++] = c->insn_pc[i];
}

/* OPT_LAYOUT: renumber the functions by their regions' entries, hottest
 * first, so they are written (and placed) in that order */
static uint64_t *s_heat;
static int by_heat(const void *a, const void *b) {
  const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  if (s_heat[x] != s_heat[y]) return s_heat[x] > s_heat[y] ? -1 : 1;
  return x < y ? -1 : x > y;
}
static void layout(T1Prog *p) {
  const uint32_t nf = p->nfn;
  uint64_t *heat = calloc(nf, sizeof *heat), total = 0;
  uint32_t *order = malloc(nf * sizeof *order), *newid = malloc(nf * sizeof *newid);
  uint32_t *first = malloc(nf * sizeof *first), *cnt = malloc(nf * sizeof *cnt);
  for (uint32_t i = 0; i < p->nreg; i++) { heat[p->reg[i].fn] += p->reg[i].hits; total += p->reg[i].hits; }
  for (uint32_t f = 0; f < nf; f++) order[f] = f;
  s_heat = heat; qsort(order, nf, sizeof *order, by_heat);
  uint64_t run = 0;
  for (uint32_t i = 0; i < nf; i++) {
    newid[order[i]] = i; first[i] = p->fn_first[order[i]]; cnt[i] = p->fn_n[order[i]];
    if (run * 10 < total * 9) p->nhot = i + 1;
    run += heat[order[i]];
    if (!heat[order[i]] && p->cold_from == nf) p->cold_from = i;
  }
  memcpy(p->fn_first, first, nf * sizeof *first); memcpy(p->fn_n, cnt, nf * sizeof *cnt);
  if (g_t1o_plant != 81) for (uint32_t i = 0; i < p->nreg; i++) p->reg[i].fn = newid[p->reg[i].fn];
  free(heat); free(order); free(newid); free(first); free(cnt);
}

static void dbg_line(const char *l, void *c) { (void)c; fprintf(stderr, "%s\n", l); }
int t1p_build(T1Prog *p, const T1Src *src) {
  memset(p, 0, sizeof *p);
  const uint32_t nk = src->nkeys, assume = src->assume | kLiftCtl, maxfn = src->maxfn ? src->maxfn : 64;
  p->opt = src->opt; p->targets = src->targets; p->ctx = src->ctx; p->fetch = src->fetch; p->fctx = src->ctx;
  uint8_t *lead = calloc(nk, 1), *ok = calloc(nk, 1);
  uint32_t *ftin = calloc(nk, sizeof *ftin);
  LiftRegion *r = malloc(sizeof *r);
  if (!lead || !ok || !ftin || !r) return -1;
  /* one instruction at each key: its successors */
  for (uint32_t i = 0; i < nk; i++) {
    const uint32_t kw = src->keys[i], pc24 = kw & 0xffffff;
    if (!lift816_region_at(r, pc24, kw >> 25 & 1, kw >> 24 & 1, src->fetch, src->ctx, 1, assume)) continue;
    ok[i] = 1;
    bool jumped = false;
    for (uint32_t j = 0; j < r->n; j++) {
      const LiftOp *o = &r->op[j];
      if (o->op == LO_EXITIF || (o->op == LO_JUMP)) {
        const int t = kfind(src->keys, nk, exit_kw(r, pc24, o));
        if (t >= 0) lead[t] = 1;
        if (o->op == LO_JUMP) {
          jumped = true;
          if (o->f & kLiftOpCall) {   /* the return site, at any width */
            const uint32_t ret = after_jump(r);
            for (int st = 0; st < 4; st++) { const int k = kfind(src->keys, nk, ret | (uint32_t)st << 24); if (k >= 0) lead[k] = 1; }
          }
          break;
        }
      } else if (o->op == LO_END && !jumped) {
        const int t = kfind(src->keys, nk, exit_kw(r, pc24, o));
        if (t >= 0) ftin[t]++;
      }
    }
  }
  for (uint32_t i = 0; i < nk; i++) if (!ftin[i]) lead[i] = 1;
  /* regions at the liftable leaders, cut at the next leader */
  p->reg = calloc(nk, sizeof *p->reg);
  for (uint32_t i = 0; i < nk; i++) {
    if (!lead[i] || !ok[i]) continue;
    p->leaders++;
    const uint32_t kw = src->keys[i], pc24 = kw & 0xffffff;
    const bool m = kw >> 25 & 1, x = kw >> 24 & 1;
    lift816_region_at(r, pc24, m, x, src->fetch, src->ctx, 128, assume);
    uint32_t cut = 0, syncs = 0;
    for (uint32_t j = 0; j < r->n && !cut; j++) {
      const LiftOp *o = &r->op[j];
      if (o->op != LO_SYNC) continue;
      syncs++;
      const int t = kfind(src->keys, nk, exit_kw(r, pc24, o));
      if (t >= 0 && lead[t] && syncs < r->ninsn) cut = syncs;
    }
    LiftRegion *q = malloc(sizeof *q);
    lift816_region_at(q, pc24, m, x, src->fetch, src->ctx, cut ? cut : 128, assume);
    T1Reg *g = &p->reg[p->nreg++];
    g->key.pc24 = pc24; g->key.mf = m; g->key.xf = x; g->r = q; g->fn = ~0u;
    p->lifted_insns += q->ninsn;
    memset(&g->facts, 0, sizeof g->facts);
    if ((src->opt & OPT_STATE_FACTS) && src->facts && src->facts(src->ctx, pc24, &g->facts) && g->facts.known) p->with_facts++;
    g->hits = src->hits ? src->hits(src->ctx, pc24) : 0;
  }
  /* OPT_INLINE: small leaf callees spliced into their callers (all regions
   * are still as lifted: a callee is a leaf, so never spliced itself) */
  if (src->opt & OPT_INLINE) {
    LiftRegion *t = malloc(sizeof *t), *u = malloc(sizeof *u);
    for (uint32_t i = 0; i < p->nreg; i++) {
      LiftRegion *q = p->reg[i].r;
      const int c = leaf_callee(p, q, p->reg[i].key.pc24);
      if (c < 0) continue;
      p->inline_tried++;
      memcpy(t, q, sizeof *t);
      splice(t, p->reg[c].r);
      memcpy(u, t, sizeof *u);
      T1OptStats dummy;
      t1o_region(u, src->opt, &p->reg[i].facts, src->map, &dummy);
      /* kept when the return's target is then known: a goto, not a return to the dispatcher */
      if (u->op[u->op[u->n - 2].a].op == LO_CONST) { memcpy(q, t, sizeof *q); p->inlined++; }
      else if (getenv("T1_DBG_INLINE") && p->inline_tried < 4) { fprintf(stderr, "== %06x facts %x S %x-%x\n", p->reg[i].key.pc24, p->reg[i].facts.known, p->reg[i].facts.smin, p->reg[i].facts.smax); lift816_dump(u, dbg_line, NULL); }
    }
    free(t); free(u);
  }
  for (uint32_t i = 0; i < p->nreg; i++) t1o_region(p->reg[i].r, src->opt, &p->reg[i].facts, src->map, &p->st);
  /* functions: call targets first, then the other regions, in key order */
  uint8_t *callee = calloc(p->nreg, 1);
  for (uint32_t i = 0; i < p->nreg; i++) {
    const LiftRegion *q = p->reg[i].r;
    for (uint32_t j = 0; j < q->n; j++)
      if (q->op[j].op == LO_JUMP && (q->op[j].f & kLiftOpCall)) {
        const int t = t1p_find(p, exit_kw(q, p->reg[i].key.pc24, &q->op[j]));
        if (t >= 0) callee[t] = 1;
      }
  }
  p->fn_reg = malloc(p->nreg * sizeof *p->fn_reg);
  p->fn_first = malloc(p->nreg * sizeof *p->fn_first);
  p->fn_n = malloc(p->nreg * sizeof *p->fn_n);
  uint32_t nfr = 0;
  for (int pass = 0; pass < 2; pass++)
    for (uint32_t e = 0; e < p->nreg; e++) {
      if (p->reg[e].fn != ~0u || (pass == 0 && !callee[e])) continue;
      const uint32_t fn = p->nfn++, first = nfr;
      p->fn_first[fn] = first;
      p->reg[e].fn = fn; p->reg[e].label = 0; p->fn_reg[nfr++] = e;
      for (uint32_t w = first; w < nfr && nfr - first < maxfn; w++) {   /* (breadth first) */
        const T1Reg *g = &p->reg[p->fn_reg[w]];
        const LiftRegion *q = g->r;
        for (uint32_t j = 0; j < q->n && nfr - first < maxfn; j++) {
          const LiftOp *o = &q->op[j];
          int t = -1;
          if (o->op == LO_EXITIF || o->op == LO_END) t = t1p_find(p, exit_kw(q, g->key.pc24, o));
          else if (o->op == LO_JUMP) {
            if (o->f & kLiftOpCall) {   /* not the callee: the return sites */
              const uint32_t ret = after_jump(q);
              for (int st = 0; st < 4 && nfr - first < maxfn; st++) {
                const int k = t1p_find(p, ret | (uint32_t)st << 24);
                if (k >= 0 && p->reg[k].fn == ~0u && !callee[k]) { p->reg[k].fn = fn; p->reg[k].label = nfr - first; p->fn_reg[nfr++] = (uint32_t)k; }
              }
            } else t = t1p_find(p, exit_kw(q, g->key.pc24, o));   /* (a return only when its target is known) */
            j = q->n;
          }
          if (t >= 0 && p->reg[t].fn == ~0u && !callee[t]) { p->reg[t].fn = fn; p->reg[t].label = nfr - first; p->fn_reg[nfr++] = (uint32_t)t; }
        }
      }
      p->fn_n[fn] = nfr - first;
    }
  p->nhot = 0; p->cold_from = p->nfn; p->nemit = p->nfn;
  if ((src->opt & OPT_LAYOUT) && src->hits) layout(p);
  free(callee); free(lead); free(ok); free(ftin); free(r);
  return 0;
}

int t1p_find(const T1Prog *p, uint32_t kw) {
  if (kw == ~0u) return -1;
  uint32_t lo = 0, hi = p->nreg;
  while (lo < hi) {
    const uint32_t m = (lo + hi) / 2;
    const uint32_t k = t1_kw(p->reg[m].key.pc24, p->reg[m].key.mf, p->reg[m].key.xf);
    if (k < kw) lo = m + 1; else hi = m;
  }
  if (lo < p->nreg && t1_kw(p->reg[lo].key.pc24, p->reg[lo].key.mf, p->reg[lo].key.xf) == kw) return (int)lo;
  return -1;
}

uint32_t t1p_keep(T1Prog *p, uint32_t permille) {
  uint64_t *heat = calloc(p->nfn ? p->nfn : 1, sizeof *heat), total = 0, run = 0;
  for (uint32_t i = 0; i < p->nreg; i++) { heat[p->reg[i].fn] += p->reg[i].hits; total += p->reg[i].hits; }
  uint32_t k = 0;
  while (k < p->nfn && heat[k] && (permille >= 1000 || run * 1000 < total * permille)) run += heat[k++];
  free(heat);
  return p->nemit = k;
}

static bool where(void *ctx, uint32_t kw, uint32_t *fn, uint32_t *label) {
  const T1Prog *p = ctx;
  const int i = t1p_find(p, kw);
  if (i < 0 || p->reg[i].fn >= p->nemit) return false;
  *fn = p->reg[i].fn; *label = p->reg[i].label;
  return true;
}

static uint32_t tg(void *ctx, uint32_t site, uint32_t *out, uint32_t max) {
  const T1Prog *p = ctx;
  return p->targets ? p->targets(p->ctx, site, out, max) : 0;
}

/* The functions t1p_keep left out, in load units (t1p_emit_cold): one of
 * them reaches the kept functions and its own unit's as C calls and gotos,
 * and any other unit's through the dispatcher, as a key with no function.
 * So a unit refers to itself and the program only, and can be loaded and
 * dropped alone. */
typedef struct { const T1Prog *p; const uint32_t *unit; uint32_t cur; } UnitCtx;

static bool where_unit(void *ctx, uint32_t kw, uint32_t *fn, uint32_t *label) {
  const UnitCtx *u = ctx;
  const T1Prog *p = u->p;
  const int i = t1p_find(p, kw);
  if (i < 0) return false;
  if (p->reg[i].fn >= p->nemit && u->unit[p->reg[i].fn - p->nemit] != u->cur) return false;
  *fn = p->reg[i].fn; *label = p->reg[i].label;
  return true;
}

static bool far_any(void *ctx, uint32_t kw) { return t1p_find(ctx, kw) >= 0; }
static bool far_unit(void *ctx, uint32_t kw) { return t1p_find(((const UnitCtx *)ctx)->p, kw) >= 0; }

static uint32_t tg_unit(void *ctx, uint32_t site, uint32_t *out, uint32_t max) { return tg((void *)((const UnitCtx *)ctx)->p, site, out, max); }

/* functions [from, to) and the table of their regions' keys, named tab;
 * unit: NULL for the kept functions, or the left-out functions' units */
static int emit_part(const T1Prog *p, FILE *f, uint32_t from, uint32_t to, const uint32_t *unit, const char *tab) {
  for (uint32_t fn = unit ? 0 : from; fn < to; fn++) fprintf(f, "int t1f_%u(T1Cpu *cpu, int entry);\n", fn);
  UnitCtx uc = { p, unit, 0 };
  T1Link link = { p->opt, where, (void *)p, 0, 16, tg, NULL, p->fetch, p->fctx };
  if (unit) { link.where = where_unit; link.ctx = &uc; link.targets = tg_unit; }
  if (p->far) link.far = unit ? far_unit : far_any;
  const LiftRegion **rs = malloc(p->nreg * sizeof *rs);
  T1Key *ks = malloc(p->nreg * sizeof *ks);
  T1Facts *fs = malloc(p->nreg * sizeof *fs);
  for (uint32_t fn = from; fn < to; fn++) {
    for (uint32_t i = 0; i < p->fn_n[fn]; i++) {
      const T1Reg *g = &p->reg[p->fn_reg[p->fn_first[fn] + i]];
      rs[i] = g->r; ks[i] = g->key; fs[i] = g->facts;
    }
    char name[32]; snprintf(name, sizeof name, "t1f_%u", fn);
    char at[96];
    link.self = fn;
    link.attr = fn < p->nhot ? "__attribute__((hot))\n" : fn >= p->cold_from ? "__attribute__((cold))\n" : NULL;
    if (unit) {   /* (a section for each unit: the build cuts the units out of the object by it) */
      uc.cur = unit[fn - from];
      snprintf(at, sizeof at, "__attribute__((cold, section(\".text.t1c.%u\")))\n", uc.cur);
      link.attr = at;
    }
    if (t1c_function(f, name, rs, ks, p->fn_n[fn], true, fs, &link)) { free(rs); free(ks); free(fs); return -1; }
  }
  fprintf(f, "T1_TABLE const T1Entry %s_table[] = {\n", tab);
  uint32_t nt = 0;
  for (uint32_t i = 0; i < p->nreg; i++) {
    const T1Reg *g = &p->reg[i];
    if (g->fn < from || g->fn >= to) continue;
    fprintf(f, " {0x%08xu, t1f_%u, %u},\n", t1_kw(g->key.pc24, g->key.mf, g->key.xf), g->fn, g->label);
    nt++;
  }
  if (!nt) fprintf(f, " {0, 0, 0},\n");
  fprintf(f, "};\nconst unsigned %s_ntable = %u;\n", tab, nt);
  free(rs); free(ks); free(fs);
  return 0;
}

int t1p_emit(const T1Prog *p, FILE *f) {
  fprintf(f, "#ifndef T1_BOUND   /* (the N64 build binds the macros itself: runner/src/snes/t1_bind.inc) */\n#include \"t1_abi.h\"\n#endif\n");
  fprintf(f, "#ifndef T1_FN   /* (where the build places the functions and the table) */\n#define T1_FN\n#endif\n#ifndef T1_TABLE\n#define T1_TABLE\n#endif\n");
  return emit_part(p, f, 0, p->nemit, NULL, "t1");
}

static const T1Prog *s_by_pc;
static int by_pc(const void *a, const void *b) {
  const T1Prog *p = s_by_pc;
  const uint32_t fa = *(const uint32_t *)a, fb = *(const uint32_t *)b;
  const uint32_t pa = p->reg[p->fn_reg[p->fn_first[fa]]].key.pc24, pb = p->reg[p->fn_reg[p->fn_first[fb]]].key.pc24;
  return pa < pb ? -1 : pa > pb ? 1 : fa < fb ? -1 : fa > fb;
}

int t1p_emit_cold(const T1Prog *p, FILE *f, uint32_t unit_insns, uint32_t *nunits) {
  /* Units: the left-out functions in the order of their first regions'
   * addresses (neighbours in the ROM are the nearest thing to a module the
   * record shows), cut where a unit would pass unit_insns instructions. */
  const uint32_t n = p->nfn - p->nemit;
  uint32_t *ord = malloc((n ? n : 1) * sizeof *ord), *unit = malloc((n ? n : 1) * sizeof *unit), nu = 0, sum = 0;
  for (uint32_t i = 0; i < n; i++) ord[i] = p->nemit + i;
  s_by_pc = p;
  qsort(ord, n, sizeof *ord, by_pc);
  for (uint32_t i = 0; i < n; i++) {
    uint32_t ins = 0;
    for (uint32_t j = 0; j < p->fn_n[ord[i]]; j++) ins += p->reg[p->fn_reg[p->fn_first[ord[i]] + j]].r->ninsn;
    if (sum && unit_insns && sum + ins > unit_insns) { nu++; sum = 0; }
    unit[ord[i] - p->nemit] = nu; sum += ins;
  }
  if (n) nu++;
  if (nunits) *nunits = nu;
  fprintf(f, "/* The functions t1p_keep left out, in %u load units (a section each):\n * read with T1_FN empty and T1_TABLE set for their table. */\n", nu);
  const int rc = emit_part(p, f, p->nemit, p->nfn, unit, "t1c");
  free(ord); free(unit);
  return rc;
}

void t1p_free(T1Prog *p) {
  for (uint32_t i = 0; i < p->nreg; i++) free(p->reg[i].r);
  free(p->reg); free(p->fn_reg); free(p->fn_first); free(p->fn_n);
  memset(p, 0, sizeof *p);
}
