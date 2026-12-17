/* t1opt: see t1opt.h. One forward walk over a region: entry facts, then per
 * operation value ranges, folding and value numbering (OPT_GVN), address
 * classes (OPT_MEM_CLASS) and, with both, reuse of loads and forwarding of
 * stores. Values are uint32 with the evaluator's arithmetic. */
#include "t1opt.h"
#include <string.h>

int g_t1o_plant;

typedef struct { uint32_t lo, hi; } Rng;
static const Rng kFull = { 0, 0xffffffffu };

static bool lowmask(uint32_t k) { return (k & (k + 1)) == 0; }   /* 2^n - 1 (and ~0) */
static uint32_t maskup(uint32_t v) { v |= v >> 1; v |= v >> 2; v |= v >> 4; v |= v >> 8; v |= v >> 16; return v; }

bool t1o_wram(uint32_t lo, uint32_t hi) {
  if (lo > hi || hi > 0xffffffu) return false;
  if (lo >= 0x7E0000u && hi <= 0x7FFFFFu) return true;
  return (lo >> 16) == (hi >> 16) && !((lo >> 16) & 0x40) && (hi & 0xffff) < 0x2000u;
}
/* the cells of WRAM a WRAM range covers (0 to $1FFFF) */
static Rng phys(uint32_t lo, uint32_t hi) {
  if (lo >= 0x7E0000u) { Rng r = { lo - 0x7E0000u, hi - 0x7E0000u }; return r; }
  Rng r = { lo & 0xffff, hi & 0xffff };
  return r;
}

/* an address as base + offset under a low mask: (x, k, m); x == 0 is no base
 * (a constant). pend: an add after the last mask, so the value is that only
 * once masked by m again. */
typedef struct { uint16_t x; uint32_t k, m; bool pend; } Bo;

typedef struct {
  LiftRegion *r;
  uint16_t *repl;
  Rng *rg;
} W;

static uint16_t R_(const W *w, uint16_t v) { return w->repl[v]; }

static Bo bo(const W *w, uint16_t v, int depth) {
  const LiftOp *o = &w->r->op[v];
  Bo self = { v, 0, 0xffffffffu, false };
  if (depth > 12) return self;
  if (o->op == LO_CONST) { Bo b = { 0, o->k, 0xffffffffu, false }; return b; }
  uint32_t K;
  if (o->op == LO_AND && (w->r->op[o->b].op == LO_CONST || w->r->op[o->a].op == LO_CONST)) {   /* (either side: value numbering orders operands) */
    const bool bk = w->r->op[o->b].op == LO_CONST;
    if (!lowmask(K = w->r->op[bk ? o->b : o->a].k)) return self;
    Bo t = bo(w, bk ? o->a : o->b, depth + 1);
    if ((t.m & K) != K) return self;
    t.m = K; t.pend = false; t.k &= K;
    return t;
  }
  if ((o->op == LO_ADD || o->op == LO_OR) && (w->r->op[o->b].op == LO_CONST || w->r->op[o->a].op == LO_CONST)) {
    const bool bk = w->r->op[o->b].op == LO_CONST;
    const uint16_t y = bk ? o->a : o->b;
    K = w->r->op[bk ? o->b : o->a].k;
    if (o->op == LO_OR) {   /* an OR that is an add: the constant's bits above y's */
      if (K & maskup(w->rg[y].hi)) return self;
    }
    Bo t = bo(w, y, depth + 1);
    t.k += K;
    if (t.m != 0xffffffffu) t.pend = true;
    return t;
  }
  return self;
}
/* the address key, normalized; false when it is not an address form */
static bool addr_key(const W *w, uint16_t v, Bo *out) {
  Bo b = bo(w, v, 0);
  /* an add after the mask: the same as masked again when the value is within the mask */
  if (b.pend && w->rg[v].hi <= b.m) b.pend = false;
  if (b.pend) { b.x = v; b.k = 0; b.m = 0xffffffffu; b.pend = false; }
  if (b.m != 0xffffffffu) {
    b.k &= b.m;
    if (b.x && b.k == 0 && w->rg[b.x].hi <= b.m) b.m = 0xffffffffu;   /* (the mask changes nothing) */
  }
  *out = b;
  return true;
}

typedef struct { Bo key; Rng ph; uint16_t val; bool store; uint8_t cls; } Cell;
enum { kCells = 256 };

static bool same_key(const Bo *a, const Bo *b) { return a->x == b->x && a->k == b->k && a->m == b->m; }
static bool may_alias(const Cell *c, const Bo *k, Rng ph) {
  if (c->key.x == k->x && c->key.m == k->m) {
    if (c->key.k == k->k) return true;
    const uint32_t d1 = (c->key.k - k->k) & c->key.m, d2 = (k->k - c->key.k) & c->key.m;
    if (d1 < 0x2000u || d2 < 0x2000u) return false;   /* (within 8 KB and different: different cells) */
  } else if (g_t1o_plant == 21) return false;
  return !(c->ph.hi < ph.lo || ph.hi < c->ph.lo);
}

/* value numbering table */
enum { kHash = 8192 };
typedef struct { uint32_t h; uint16_t v; } HSlot;

static uint32_t hkey(const LiftOp *o, uint32_t *h) {
  uint32_t k = o->op == LO_SHL || o->op == LO_SHR || o->op == LO_CONST ? o->k : 0;
  if (g_t1o_plant == 71 && (o->op == LO_SHL || o->op == LO_SHR)) k = 0;
  uint32_t x = (uint32_t)o->op * 0x9E3779B1u ^ (uint32_t)o->a * 0x85EBCA77u ^ (uint32_t)o->b * 0xC2B2AE3Du ^
               (o->op == LO_SEL ? (uint32_t)o->c * 0x27D4EB2Fu : 0) ^ k * 0x165667B1u;
  x ^= x >> 15;
  *h = x;
  return k;
}
static bool same_op(const LiftOp *a, const LiftOp *b) {
  if (a->op != b->op || a->a != b->a || a->b != b->b) return false;
  if (a->op == LO_SEL && a->c != b->c) return false;
  if (a->op == LO_SHL || a->op == LO_SHR) return g_t1o_plant == 71 || a->k == b->k;
  if (a->op == LO_CONST) return a->k == b->k;
  return true;
}

int g_t1o_timed;   /* (t1opt.h) */
void t1o_region(LiftRegion *r, uint32_t opt, const T1Facts *facts, const T1Map *map, T1OptStats *st) {
  static uint16_t repl[kLiftMaxOps];
  static Rng rg[kLiftMaxOps];
  static HSlot tab[kHash];
  static Cell cell[kCells];
  T1OptStats dummy; if (!st) st = &dummy;
  W w = { r, repl, rg };
  const bool gvn = opt & OPT_GVN, mc = (opt & OPT_MEM_CLASS) && map, fx = (opt & OPT_STATE_FACTS) && facts;
  memset(tab, 0, sizeof tab);
  uint32_t ncell = 0;
  /* the entry's X width: the lifter's constants after the inputs */
  uint32_t xmax = 0xffff;
  if (r->n > 16 && r->op[16].op == LO_CONST && r->op[15].op == LO_CONST && r->op[16].k) xmax = 0xff;
  for (uint32_t i = 0; i < r->n; i++) {
    LiftOp *o = &r->op[i];
    repl[i] = (uint16_t)i;
    rg[i] = kFull;
    switch (o->op) {
      case LO_NOP: rg[i].lo = rg[i].hi = 0; continue;
      case LO_SYNC: case LO_END: case LO_CYC: break;
      default: break;
    }
    /* operands */
    if (o->op >= LO_ADD && o->op <= LO_ST8) { o->a = R_(&w, o->a); if (o->op != LO_SHL && o->op != LO_SHR && o->op != LO_EQ0 && o->op != LO_NE0 && o->op != LO_LD8) o->b = R_(&w, o->b); }
    if (o->op == LO_SEL) o->c = R_(&w, o->c);
    if (o->op == LO_CYC || o->op == LO_EXITIF || o->op == LO_GUARD || o->op == LO_JUMP) o->a = R_(&w, o->a);
    const Rng A = rg[o->a], B = rg[o->b];
    const bool ak = r->op[o->a].op == LO_CONST, bk = r->op[o->b].op == LO_CONST;
    const uint32_t av = r->op[o->a].k, bv = r->op[o->b].k;
    bool fold = false; uint32_t fv = 0; int copy = -1;
    switch (o->op) {
      case LO_CONST: rg[i].lo = rg[i].hi = o->k; break;
      case LO_IN: {
        const uint32_t k = o->k;
        if (map && map->in_hi) { rg[i].lo = 0; rg[i].hi = map->in_hi[k & 15]; break; }
        if (fx && k == LR_D && (facts->known & T1K_D)) { o->op = LO_CONST; o->k = facts->d; rg[i].lo = rg[i].hi = o->k; break; }
        if (fx && k == LR_DB && (facts->known & T1K_DB)) { o->op = LO_CONST; o->k = facts->db; rg[i].lo = rg[i].hi = o->k; break; }
        if (fx && k == LR_DF && (facts->known & T1K_BIN)) { o->op = LO_CONST; o->k = 0; rg[i].lo = rg[i].hi = 0; break; }
        if (fx && k == LR_S && (facts->known & T1K_S)) { rg[i].lo = facts->smin; rg[i].hi = facts->smax; break; }
        rg[i].lo = 0;
        rg[i].hi = k == LR_X || k == LR_Y ? xmax : k <= LR_D ? 0xffff : k == LR_DB ? 0xff : 1;
        break;
      }
      case LO_ADD:
        if (ak && bk) { fold = true; fv = av + bv; break; }
        if (gvn && bk && bv == 0) { copy = o->a; break; }
        if (gvn && ak && av == 0) { copy = o->b; break; }
        if ((uint64_t)A.hi + B.hi <= 0xffffffffu) { rg[i].lo = A.lo + B.lo; rg[i].hi = A.hi + B.hi; }
        break;
      case LO_SUB:
        if (ak && bk) { fold = true; fv = av - bv; break; }
        if (gvn && bk && bv == 0) { copy = o->a; break; }
        if (gvn && o->a == o->b) { fold = true; fv = 0; break; }
        if (A.lo >= B.hi) { rg[i].lo = A.lo - B.hi; rg[i].hi = A.hi - B.lo; }
        break;
      case LO_AND: {
        if (ak && bk) { fold = true; fv = av & bv; break; }
        const bool kk = bk || ak; const uint32_t K = bk ? bv : av; const Rng X = bk ? A : B; const uint16_t xv = bk ? o->a : o->b;
        if (kk && K == 0) { fold = true; fv = 0; break; }
        if (gvn && kk && lowmask(K) && X.hi <= K) { copy = xv; break; }
        if (gvn && o->a == o->b) { copy = o->a; break; }
        if (kk && lowmask(K) && (X.lo & ~K) == (X.hi & ~K)) { rg[i].lo = X.lo & K; rg[i].hi = X.hi & K; }
        else { rg[i].lo = 0; rg[i].hi = (A.hi < B.hi ? A.hi : B.hi); if (kk && K < rg[i].hi) rg[i].hi = K; }
        break;
      }
      case LO_OR: case LO_XOR: {
        if (ak && bk) { fold = true; fv = o->op == LO_OR ? (av | bv) : (av ^ bv); break; }
        if (gvn && bk && bv == 0) { copy = o->a; break; }
        if (gvn && ak && av == 0) { copy = o->b; break; }
        if (gvn && o->a == o->b) { if (o->op == LO_OR) copy = o->a; else { fold = true; fv = 0; } break; }
        const bool kk = bk || ak; const uint32_t K = bk ? bv : av; const Rng X = bk ? A : B;
        if (o->op == LO_OR && kk && !(K & maskup(X.hi))) { rg[i].lo = X.lo | K; rg[i].hi = X.hi | K; }
        else { rg[i].lo = 0; rg[i].hi = maskup(A.hi | B.hi); }
        break;
      }
      case LO_SHL:
        if (ak) { fold = true; fv = av << o->k; break; }
        if (gvn && o->k == 0) { copy = o->a; break; }
        if (o->k < 32 && ((uint64_t)A.hi << o->k) <= 0xffffffffu) { rg[i].lo = A.lo << o->k; rg[i].hi = A.hi << o->k; }
        break;
      case LO_SHR:
        if (ak) { fold = true; fv = av >> o->k; break; }
        if (gvn && o->k == 0) { copy = o->a; break; }
        rg[i].lo = A.lo >> o->k; rg[i].hi = A.hi >> o->k;
        break;
      case LO_EQ0: case LO_NE0: {
        const bool eq = o->op == LO_EQ0;
        if (ak) { fold = true; fv = eq ? av == 0 : av != 0; break; }
        if (gvn && A.lo > 0) { fold = true; fv = eq ? 0 : 1; break; }
        if (gvn && A.hi == 0) { fold = true; fv = eq ? 1 : 0; break; }
        if (gvn && !eq && A.hi <= 1) { copy = o->a; break; }
        rg[i].lo = 0; rg[i].hi = 1;
        break;
      }
      case LO_GEU:
        if (ak && bk) { fold = true; fv = av >= bv; break; }
        if (gvn && A.lo >= B.hi) { fold = true; fv = 1; break; }
        if (gvn && A.hi < B.lo) { fold = true; fv = 0; break; }
        rg[i].lo = 0; rg[i].hi = 1;
        break;
      case LO_SEL: {
        const bool ck = r->op[o->c].op == LO_CONST;
        if (gvn && ck) { copy = r->op[o->c].k ? o->a : o->b; break; }
        if (gvn && o->a == o->b) { copy = o->a; break; }
        rg[i].lo = A.lo < B.lo ? A.lo : B.lo; rg[i].hi = A.hi > B.hi ? A.hi : B.hi;
        break;
      }
      case LO_LD8: case LO_ST8: {
        const bool ld = o->op == LO_LD8;
        rg[i].lo = 0; rg[i].hi = 0xff;
        if (!mc) break;
        int cls = T1F_IO;
        if (A.hi <= 0xffffffu) {
          if (!map->flat && t1o_wram(A.lo, A.hi)) cls = kLiftOpWram;
          else cls = map->cls(map->ctx, A.lo, A.hi);
        }
        o->f = (uint8_t)((o->f & ~(kLiftOpWram | T1F_ROM | T1F_IO)) | (uint8_t)cls);
        if (cls == kLiftOpWram) st->wram++; else if (cls == T1F_ROM) st->rom++; else st->other++;
        if (ld && cls == T1F_ROM && ak && !g_t1o_timed) { fold = true; fv = map->rom(map->ctx, av & 0xffffff); st->rom_folded++; break; }
        if (!gvn || g_t1o_timed) break;   /* (timed: every access stays, for its price) */
        if (cls == T1F_IO || (!ld && cls != kLiftOpWram)) { ncell = 0; break; }
        Bo key; addr_key(&w, o->a, &key);
        const Rng ph = cls == kLiftOpWram && !map->flat ? phys(A.lo, A.hi) : A;
        if (ld) {
          for (uint32_t c = 0; c < ncell; c++)
            if (same_key(&cell[c].key, &key) && cell[c].cls == cls) {
              copy = cell[c].val;
              if (cell[c].store) st->stores_forwarded++; else st->loads_reused++;
              break;
            }
          if (copy < 0 && ncell < kCells) { cell[ncell].key = key; cell[ncell].ph = ph; cell[ncell].val = (uint16_t)i; cell[ncell].store = false; cell[ncell].cls = (uint8_t)cls; ncell++; }
        } else {
          uint32_t keep = 0;
          for (uint32_t c = 0; c < ncell; c++)
            if (!(cell[c].cls == kLiftOpWram && may_alias(&cell[c], &key, ph))) cell[keep++] = cell[c];
          ncell = keep;
          if (B.hi <= 0xff && ncell < kCells) { cell[ncell].key = key; cell[ncell].ph = ph; cell[ncell].val = o->b; cell[ncell].store = true; cell[ncell].cls = (uint8_t)cls; ncell++; }
        }
        break;
      }
      case LO_GUARD:
        if (gvn && ak && av) { o->op = LO_NOP; st->guards_removed++; }
        break;
      case LO_EXITIF:
        if (gvn && ak && !av) { o->op = LO_NOP; }
        break;
      default: break;
    }
    if (fold && (gvn || o->op == LO_LD8)) {
      o->op = LO_CONST; o->k = fv; o->a = o->b = o->c = 0; o->f = 0;
      rg[i].lo = rg[i].hi = fv;
      st->folded++;
    } else if (copy >= 0) {
      repl[i] = (uint16_t)copy; rg[i] = rg[copy];
      o->op = LO_NOP; st->nops++;
      continue;
    }
    /* value numbering of pure operations */
    if (gvn && (o->op == LO_CONST || (o->op >= LO_ADD && o->op <= LO_SEL))) {
      if ((o->op == LO_ADD || o->op == LO_AND || o->op == LO_OR || o->op == LO_XOR) && o->a > o->b) { uint16_t t = o->a; o->a = o->b; o->b = t; }
      uint32_t h; hkey(o, &h);
      for (uint32_t s = h & (kHash - 1);; s = (s + 1) & (kHash - 1)) {
        if (!tab[s].h && !tab[s].v) { tab[s].h = h | 1; tab[s].v = (uint16_t)i; break; }
        if (tab[s].h == (h | 1) && same_op(&r->op[tab[s].v], o)) {
          repl[i] = tab[s].v; rg[i] = rg[tab[s].v];
          o->op = LO_NOP; st->nops++;
          break;
        }
      }
    }
  }
  for (uint32_t s = 0; s < r->nsnap; s++)
    for (int k = 0; k < LR_COUNT; k++) r->snap[s].r[k] = repl[r->snap[s].r[k]];
}
