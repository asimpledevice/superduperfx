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

int t1p_build(T1Prog *p, const T1Src *src) {
  memset(p, 0, sizeof *p);
  const uint32_t nk = src->nkeys, assume = src->assume | kLiftCtl, maxfn = src->maxfn ? src->maxfn : 64;
  p->opt = src->opt;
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
    t1o_region(q, src->opt, &g->facts, src->map, &p->st);
  }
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
            } else if (!(o->f & kLiftOpRet)) t = t1p_find(p, exit_kw(q, g->key.pc24, o));
            j = q->n;
          }
          if (t >= 0 && p->reg[t].fn == ~0u && !callee[t]) { p->reg[t].fn = fn; p->reg[t].label = nfr - first; p->fn_reg[nfr++] = (uint32_t)t; }
        }
      }
      p->fn_n[fn] = nfr - first;
    }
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

static bool where(void *ctx, uint32_t kw, uint32_t *fn, uint32_t *label) {
  const T1Prog *p = ctx;
  const int i = t1p_find(p, kw);
  if (i < 0) return false;
  *fn = p->reg[i].fn; *label = p->reg[i].label;
  return true;
}

int t1p_emit(const T1Prog *p, FILE *f) {
  fprintf(f, "#include \"t1_abi.h\"\n");
  for (uint32_t fn = 0; fn < p->nfn; fn++) fprintf(f, "int t1f_%u(T1Cpu *cpu, int entry);\n", fn);
  T1Link link = { p->opt, where, (void *)p, 0, 16 };
  const LiftRegion **rs = malloc(p->nreg * sizeof *rs);
  T1Key *ks = malloc(p->nreg * sizeof *ks);
  T1Facts *fs = malloc(p->nreg * sizeof *fs);
  for (uint32_t fn = 0; fn < p->nfn; fn++) {
    for (uint32_t i = 0; i < p->fn_n[fn]; i++) {
      const T1Reg *g = &p->reg[p->fn_reg[p->fn_first[fn] + i]];
      rs[i] = g->r; ks[i] = g->key; fs[i] = g->facts;
    }
    char name[32]; snprintf(name, sizeof name, "t1f_%u", fn);
    link.self = fn;
    if (t1c_function(f, name, rs, ks, p->fn_n[fn], true, fs, &link)) { free(rs); free(ks); free(fs); return -1; }
  }
  fprintf(f, "const T1Entry t1_table[] = {\n");
  for (uint32_t i = 0; i < p->nreg; i++) {
    const T1Reg *g = &p->reg[i];
    fprintf(f, " {0x%08xu, t1f_%u, %u},\n", t1_kw(g->key.pc24, g->key.mf, g->key.xf), g->fn, g->label);
  }
  fprintf(f, "};\nconst unsigned t1_ntable = %u;\n", p->nreg);
  free(rs); free(ks); free(fs);
  return 0;
}

void t1p_free(T1Prog *p) {
  for (uint32_t i = 0; i < p->nreg; i++) free(p->reg[i].r);
  free(p->reg); free(p->fn_reg); free(p->fn_first); free(p->fn_n);
  memset(p, 0, sizeof *p);
}
