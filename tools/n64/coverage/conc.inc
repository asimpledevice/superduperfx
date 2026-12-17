/* The concolic frontier (M_FCONC; docs/n64/COVERAGE_RECOVERY.md, "Solving
 * branches"). Included by cov.c.
 *
 * A traced run goes from a branch's snapshot as any run does, interp816
 * executing; beside it each instruction is lifted (lift816, one instruction,
 * kLiftCtl) and its IR evaluated over pairs (the concrete value, an
 * expression), the values read and written taken from the bus's log of the
 * instruction's data accesses, in order (the lifter makes them in
 * interp816's order). Inputs: a WRAM byte read before the run wrote it (its
 * value in the snapshot). Everything else is concrete: hardware registers,
 * DMA's reads, an instruction the lifter does not take (the registers then
 * lose their expressions; its WRAM writes theirs). A mismatch between the IR
 * and the bus log ends the tracing.
 *
 * At the frontier branch the condition's expression is solved for the way
 * not yet seen: up to kConcMaxIn input bytes by trying every value. The run
 * then starts again from the snapshot with those bytes written, untraced,
 * and is marked as a perturbed one. */
#include "lift816.h"
static uint8_t peek(uint32_t a);
static bool g_conc_quiet;   /* (DMA: its accesses are not the instruction's) */

/* kConcMaxIn: bytes tried by every value; kConcMaxInZ3: with Z3 (COV_Z3) */
/* X_HW: a hardware register's value as read (k the value, hw the register):
 * a constant to the solver, but its register is carried up (Ex.hw) */
/* X_ROM: a ROM byte read at an address that depends on the inputs (a: the
 * address's expression, k: the address it had): ROM does not change, so its
 * value is the ROM byte at the address's value */
/* X_WRAM: a WRAM byte read at an address that depends on the inputs (a: the
 * address's expression, k: the address it had, b: its window of cells in
 * g_wcell, kWin either side of k, each as it stood at the read: an
 * expression, or a value) */
enum { X_IN = LO_COUNT, X_K, X_HW, X_ROM, X_WRAM, kExMax = 1 << 20, kConcMaxIn = 3, kConcMaxInZ3 = 32, kConcMaxNodes = 1 << 14, kConcMaxSize = 64 };   /* (kConcMaxSize: an expression's depth) */
/* (hw: where a value the solver takes as constant came from: a hardware
 * register $2100-$5FFF, kTagDma a DMA write, kTagWmdata a write through
 * $2180, kTagOp + opcode a register after an instruction the lifter does
 * not take; 0 none) */
enum { kWin = 32, kWCells = 1 << 22 };
typedef struct { uint32_t e; uint8_t v; } WCell;
static WCell *g_wcell; static uint32_t g_wcelln;
/* (COV_CONC_TAGS=1, a diagnosis: constants carry where they came from, at
 * the cost of a node each; else they are plain constants, 0) */
static int g_conc_tags;
enum { kTagDma = 0x6000, kTagWmdata = 0x6001, kTagCap = 0x6002, kTagAddr = 0x6003, kTagOp = 0x7000 };
typedef struct { uint8_t op; uint16_t size /* (its depth) */, hw; uint32_t a, b, c, k; } Ex;   /* (a LiftOp's fields; X_IN: k = the WRAM byte, X_K: k = the value) */
static Ex *g_ex; static uint32_t g_exn;
static uint32_t *g_shw;        /* WRAM's shadow: an expression, 0 concrete */
static uint8_t *g_shwr;        /* the run wrote the byte: its shadow says what it is; else it is the snapshot's (an input) */
static uint32_t g_shr[LR_COUNT];
static uint32_t g_cj_e, g_cj_v;   /* (the last instruction's LO_JUMP: its target's expression and value) */
/* The pad: each frame's two bytes ($4218, $4219) are inputs, k 0x20000 +
 * (frame from the run's start, 10 bits) << 1 | byte, their values as the
 * traced run read them; a solution overrides that frame's reads in the run
 * that follows (g_joyov, cov.c's io_read). */
enum { kJoyKeys = 2048 };
static uint32_t g_joyin[kJoyKeys]; static uint8_t g_joyval[kJoyKeys];
static uint32_t g_conc_f0;
static struct { uint32_t key; uint8_t v; } g_joyov[kConcMaxInZ3 + 1]; static int g_joyovn;
static bool g_conc;            /* tracing */
typedef struct { uint32_t a; uint8_t v, w; } CAcc;
static CAcc g_cacc[64]; static int g_caccn; static bool g_caccov;
static LiftRegion *g_creg;
/* why tracing was lost (statistics): 0 out of room, 1 a read the IR does not
 * make, 2 a write it does not make, 3 a guard (decimal mode) */
static uint64_t g_closs[4];
#define CONC_LOSE(k) do { g_closs[k]++; g_conc = false; } while (0)
/* (statistics, per process: summed by the parent through SH) */
enum { CS_JOBS, CS_REACHED, CS_SYMBOLIC, CS_SOLVED, CS_WIDE, CS_UNSAT, CS_LOST, CS_FLIPPED, CS_CONCRETE, CS_HWONLY, CS_N };
static const char *kConcStat[CS_N] = { "jobs", "branch reached", "condition symbolic", "solved", "too many inputs", "no solution", "tracing lost", "branch flipped", "condition not from RAM", "condition from hardware registers only" };

static void conc_init(void) {
  if (g_ex) return;
  g_ex = malloc(sizeof(Ex) * kExMax);
  g_shw = calloc(0x20000, sizeof *g_shw);
  g_shwr = calloc(0x20000, 1);
  g_creg = malloc(sizeof *g_creg);
  g_wcell = malloc(sizeof(WCell) * kWCells);
}
static void conc_start(void) {
  conc_init();
  g_exn = 1;   /* (0: concrete) */
  g_ex[0].op = X_K; g_ex[0].size = 0; g_ex[0].hw = 0;
  g_wcelln = 0;
  g_conc_tags = getenv("COV_CONC_TAGS") && atoi(getenv("COV_CONC_TAGS"));
  memset(g_shw, 0, 0x20000 * sizeof *g_shw);
  memset(g_shwr, 0, 0x20000);
  memset(g_shr, 0, sizeof g_shr);
  memset(g_joyin, 0, sizeof g_joyin);
  g_caccn = 0; g_caccov = false;
  g_conc = true;
}
/* An expression grown deeper than kConcMaxSize is taken at its value, g_exval,
 * which the caller sets (tagged kTagCap): the solver's answers are checked
 * by the run that follows anyway. */
static uint32_t g_exval;
static uint32_t ex_new(uint8_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t k) {
  if (g_exn >= kExMax) { CONC_LOSE(0); return 0; }   /* (out of room: tracing ends) */
  uint32_t sz = 1;
  uint16_t hw = 0;
  if (op != X_IN && op != X_K && op != X_HW) {
    hw = g_ex[a].hw ? g_ex[a].hw : op == X_WRAM ? 0 : g_ex[b].hw ? g_ex[b].hw : g_ex[c].hw;
    /* (depth, not size: shared parts would count again at each use, and
     * a word made of two bytes that share their history doubles) */
    uint32_t d = g_ex[a].size;
    if (op == X_WRAM) { for (uint32_t q = 0; q <= 2 * kWin; q++) { const uint32_t ce = g_wcell[b + q].e; if (g_ex[ce].size > d) d = g_ex[ce].size; if (!hw && g_ex[ce].hw) hw = g_ex[ce].hw; } }
    else if (op != LO_SHL && op != LO_SHR && op != LO_EQ0 && op != LO_NE0 && op != X_ROM && g_ex[b].size > d) d = g_ex[b].size;
    if (op == LO_SEL && g_ex[c].size > d) d = g_ex[c].size;
    sz += d;
    if (sz > kConcMaxSize) {
      if (!g_conc_tags) return 0;
      if (getenv("CONC_DBG")) { static int nd; if (nd++ < 40) { const Ex *A_ = &g_ex[a], *B_ = &g_ex[b];
        fprintf(stderr, "[cap] op %u (a op %u size %u, b op %u size %u k %x)\n", op, A_->op, A_->size, B_->op, B_->size, B_->k); } }
      if (g_exn >= kExMax) return 0;
      Ex *t = &g_ex[g_exn]; t->op = X_HW; t->size = 1; t->hw = kTagCap; t->a = t->b = t->c = 0; t->k = g_exval;
      return g_exn++;
    }
  }
  Ex *e = &g_ex[g_exn]; e->op = op; e->size = (uint16_t)sz; e->hw = hw; e->a = a; e->b = b; e->c = c; e->k = k;
  return g_exn++;
}
/* the nodes a node is made from: its operands, and for X_WRAM its window's
 * cells' expressions; f is called on each (0 for none) */
#define EX_KIDS(n_, f_) do { const Ex *ek_ = &g_ex[n_]; \
    if (ek_->op == X_IN || ek_->op == X_K || ek_->op == X_HW) break; \
    f_(ek_->a); \
    if (ek_->op == X_WRAM) { for (uint32_t q_ = 0; q_ <= 2 * kWin; q_++) f_(g_wcell[ek_->b + q_].e); break; } \
    if (ek_->op != LO_SHL && ek_->op != LO_SHR && ek_->op != LO_EQ0 && ek_->op != LO_NE0 && ek_->op != X_ROM) f_(ek_->b); \
    if (ek_->op == LO_SEL) f_(ek_->c); } while (0)
/* ex_new with exact simplifications, so that a counter or a loop variable
 * does not grow a node or two each time round: x + 0 = x; (x + a) + b =
 * x + (a + b); x - k = x + -k; (x & a) & b = x & (a & b); and for low-bit
 * masks m, m2 with m2 covering m, ((y & m2) + z) & m = (y + z) & m (sums
 * modulo a power of two do not need the inner mask). */
static inline bool ex_isk(uint32_t n) { return g_ex[n].op == X_K; }
static inline bool ex_lowmask(uint32_t m) { return m && !(m & (m + 1)); }
static uint32_t ex_mk(uint8_t op, uint32_t a, uint32_t b) {
  if (!a && !b) return 0;
  if (op == LO_SUB && ex_isk(b)) { g_exval = g_exval; return ex_mk(LO_ADD, a, ex_new(X_K, 0, 0, 0, 0u - g_ex[b].k)); }
  if ((op == LO_ADD || op == LO_AND || op == LO_OR || op == LO_XOR) && ex_isk(a) && !ex_isk(b)) { const uint32_t t = a; a = b; b = t; }
  if (op == LO_ADD && ex_isk(b)) {
    if (g_ex[b].k == 0) return a;
    if (g_ex[a].op == LO_ADD && ex_isk(g_ex[a].b)) return ex_mk(LO_ADD, g_ex[a].a, ex_new(X_K, 0, 0, 0, g_ex[a].b ? g_ex[g_ex[a].b].k + g_ex[b].k : g_ex[b].k));
  }
  if (op == LO_AND && ex_isk(b)) {
    const uint32_t m = g_ex[b].k;
    if (m == 0xFFFFFFFFu) return a;
    if (g_ex[a].op == LO_AND && ex_isk(g_ex[a].b)) return ex_mk(LO_AND, g_ex[a].a, ex_new(X_K, 0, 0, 0, m & g_ex[g_ex[a].b].k));
    if (ex_lowmask(m) && (g_ex[a].op == LO_ADD || g_ex[a].op == LO_SUB)) {
      uint32_t p = g_ex[a].a, q = g_ex[a].b; bool changed = false;
      if (g_ex[p].op == LO_AND && ex_isk(g_ex[p].b) && ex_lowmask(g_ex[g_ex[p].b].k) && (g_ex[g_ex[p].b].k & m) == m) { p = g_ex[p].a; changed = true; }
      if (g_ex[q].op == LO_AND && ex_isk(g_ex[q].b) && ex_lowmask(g_ex[g_ex[q].b].k) && (g_ex[g_ex[q].b].k & m) == m) { q = g_ex[q].a; changed = true; }
      if (changed) return ex_new(LO_AND, ex_mk(g_ex[a].op, p, q), b, 0, 0);
    }
  }
  return ex_new(op, a, b, 0, 0);
}
/* Compaction: only nodes a register or a WRAM byte still refers to are kept,
 * in their order (children come first), the references renumbered. Between
 * instructions, when the arena is three quarters full. */
static void conc_compact(void) {
  static uint8_t *mark; static uint32_t *nw, *stack;
  if (!mark) { mark = malloc(kExMax); nw = malloc(sizeof(uint32_t) * kExMax); stack = malloc(sizeof(uint32_t) * (kExMax * 4u + 0x20000 + LR_COUNT)); }
  memset(mark, 0, g_exn);
  uint32_t sp = 0;
  for (uint32_t i = 0; i < 0x20000; i++) if (g_shw[i]) stack[sp++] = g_shw[i];
  for (int k = 0; k < LR_COUNT; k++) if (g_shr[k]) stack[sp++] = g_shr[k];
  for (int k = 0; k < kJoyKeys; k++) if (g_joyin[k]) stack[sp++] = g_joyin[k];
  while (sp) {
    const uint32_t n = stack[--sp];
    if (!n || mark[n]) continue;
    mark[n] = 1;
#define PUSH_(x_) do { if ((x_) && !mark[(x_)]) stack[sp++] = (x_); } while (0)
    EX_KIDS(n, PUSH_);
#undef PUSH_
  }
  uint32_t m = 1; nw[0] = 0;
  for (uint32_t i = 1; i < g_exn; i++) {
    if (!mark[i]) { nw[i] = 0; continue; }
    Ex e = g_ex[i];
    if (e.op == X_WRAM) { e.a = nw[e.a]; for (uint32_t q = 0; q <= 2 * kWin; q++) g_wcell[e.b + q].e = nw[g_wcell[e.b + q].e]; }
    else if (e.op != X_IN && e.op != X_K && e.op != X_HW) { e.a = nw[e.a]; e.b = nw[e.b]; e.c = nw[e.c]; }
    nw[i] = m; g_ex[m++] = e;
  }
  for (uint32_t i = 0; i < 0x20000; i++) g_shw[i] = nw[g_shw[i]];
  for (int k = 0; k < LR_COUNT; k++) g_shr[k] = nw[g_shr[k]];
  for (int k = 0; k < kJoyKeys; k++) g_joyin[k] = nw[g_joyin[k]];
  g_exn = m;
}
/* WRAM's index for a bus address, or -1 */
static int32_t conc_wram(uint32_t a) {
  a &= 0xFFFFFF;
  const uint32_t b = a >> 16, o = a & 0xFFFF;
  if ((b & 0x7F) < 0x40 && o < 0x2000) return (int32_t)o;
  if (b == 0x7E || b == 0x7F) return (int32_t)(a & 0x1FFFF);
  return -1;
}
/* (bus hooks) a write to WRAM by anything: the byte is the run's, concrete
 * until the evaluator says otherwise */
static uint32_t ex_new(uint8_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t k);
static inline uint32_t ex_tag(uint32_t v, uint16_t tag) {
  if (!g_conc_tags) return 0;
  const uint32_t x = ex_new(X_HW, 0, 0, 0, v); if (x) g_ex[x].hw = tag; return x;
}
static inline void conc_wram_written(uint32_t idx, uint8_t v, uint16_t tag) {
  if (g_conc) { g_shwr[idx] = 1; g_shw[idx] = tag ? ex_tag(v, tag) : 0; }
}
static inline void conc_log(uint32_t a, uint8_t v, uint8_t w) {
  if (!g_conc || g_conc_quiet) return;
  if (g_caccn < 64) { g_cacc[g_caccn].a = a & 0xFFFFFF; g_cacc[g_caccn].v = v; g_cacc[g_caccn].w = w; g_caccn++; }
  else g_caccov = true;
}
static uint8_t conc_fetch(void *ctx, uint32_t a) { (void)ctx; return peek(a); }

/* The lifted form of an instruction, by (pc24, M, X): lifted once and kept
 * (ROM code only: code in RAM may change), so a traced run does not lift
 * each instruction again each time it runs. ops, snaps: its operations and
 * snapshots in the pools; len its length; ok 0 when the lifter does not take
 * it. COV_LIFTCACHE=0 turns it off (a check). */
enum { kLcSlots = 1 << 17, kLcOps = 1 << 21, kLcSnaps = 1 << 18 };
typedef struct { uint32_t key, ops, snaps; uint16_t nops; uint8_t len, ok; } LcEnt;
static LcEnt *g_lc; static LiftOp *g_lcop; static LiftSnap *g_lcsn; static uint32_t g_lcopn, g_lcsnn;
static int g_lc_on = -1;
static bool conc_lift(uint32_t pc24, bool mf, bool xf, const LiftOp **ops, uint32_t *nops, const LiftSnap **snaps, uint32_t *len) {
  if (g_lc_on < 0) g_lc_on = !getenv("COV_LIFTCACHE") || atoi(getenv("COV_LIFTCACHE"));
  const bool rom = g_lc_on && rom_off(pc24) >= 0;
  const uint32_t key = (pc24 & 0xFFFFFFu) | (uint32_t)mf << 24 | (uint32_t)xf << 25 | 1u << 26;
  uint32_t h = 0;
  if (rom) {
    if (!g_lc) { g_lc = calloc(kLcSlots, sizeof *g_lc); g_lcop = malloc(sizeof(LiftOp) * kLcOps); g_lcsn = malloc(sizeof(LiftSnap) * kLcSnaps); }
    h = (key * 2654435761u) >> 15;
    for (;; h = (h + 1) & (kLcSlots - 1)) {
      const LcEnt *c = &g_lc[h];
      if (!c->key) break;
      if (c->key == key) {
        if (!c->ok) return false;
        *ops = g_lcop + c->ops; *nops = c->nops; *snaps = g_lcsn + c->snaps; *len = c->len;
        return true;
      }
    }
  }
  LiftRegion *R = g_creg;
  const bool ok = lift816_region_at(R, pc24, mf, xf, conc_fetch, NULL, 1, kLiftCtl) && !R->overflow;
  if (rom && g_lcopn + R->n <= kLcOps && g_lcsnn + R->nsnap <= kLcSnaps) {
    LcEnt *c = &g_lc[h];
    c->key = key; c->ok = ok;
    if (ok) {
      c->ops = g_lcopn; c->nops = (uint16_t)R->n; c->snaps = g_lcsnn; c->len = (uint8_t)((R->insn_pc[0] >> 24) & 0xfu);
      memcpy(g_lcop + g_lcopn, R->op, sizeof(LiftOp) * R->n); g_lcopn += R->n;
      memcpy(g_lcsn + g_lcsnn, R->snap, sizeof(LiftSnap) * R->nsnap); g_lcsnn += R->nsnap;
    }
  }
  if (!ok) return false;
  *ops = R->op; *nops = R->n; *snaps = R->snap; *len = (R->insn_pc[0] >> 24) & 0xfu;
  return true;
}
/* An instruction interp816 has just run, from the registers in *pre: its
 * expressions. *cond: the expression of an EXITIF's condition (a branch's
 * "taken"), and *condv its value; 0 if none. */
static void conc_step(const Interp816 *pre, uint32_t pc24, uint32_t *cond, uint32_t *condv) {
  *cond = 0; *condv = 0; g_cj_e = 0; g_cj_v = 0;
  if (!g_conc) return;
  if (g_exn > kExMax / 4 * 3) conc_compact();
  const int nacc = g_caccn; const bool ov = g_caccov;
  g_caccn = 0; g_caccov = false;
  const LiftOp *OPS; const LiftSnap *SNAPS; uint32_t NOPS, LEN;
  if (pre->e || ov || !conc_lift(pc24, pre->mf, pre->xf, &OPS, &NOPS, &SNAPS, &LEN)) {
    /* (not lifted: the registers are constants tagged with its opcode; its WRAM writes were made constant by the hook) */
    const uint32_t post[LR_COUNT] = { C->a, C->x, C->y, C->sp, C->dp, C->db, C->n, C->v, C->mf, C->xf, C->d, C->i, C->z, C->c };
    const uint16_t tag = (uint16_t)(kTagOp | peek(pc24));
    for (int k = 0; k < LR_COUNT; k++) g_shr[k] = ex_tag(post[k], tag);
    return;
  }
  /* the instruction's fetches: its first reads, its length's bytes from pc in order */
  int ai = 0;
  { const uint32_t len = LEN;
    for (uint32_t b = 0; b < len; b++) {
      const uint32_t fa = (pc24 & 0xFF0000u) | ((pc24 + b) & 0xFFFFu);
      if (ai < nacc && !g_cacc[ai].w && g_cacc[ai].a == fa) ai++;
      else { CONC_LOSE(1); return; }
    } }
  const int afetch = ai;
  static uint32_t v[kLiftMaxOps], e[kLiftMaxOps];
  const uint32_t in[LR_COUNT] = { pre->a, pre->x, pre->y, pre->sp, pre->dp, pre->db,
    pre->n, pre->v, pre->mf, pre->xf, pre->d, pre->i, pre->z, pre->c };
  const LiftSnap *last = NULL;
#define K_(x) ex_new(X_K, 0, 0, 0, (x))
#define EX2(op_, i_) do { const uint32_t ea_ = e[o->a], eb_ = e[o->b]; g_exval = x; \
    e[i_] = (ea_ || eb_) ? ex_mk((op_), ea_ ? ea_ : K_(v[o->a]), eb_ ? eb_ : K_(v[o->b])) : 0; } while (0)
  for (uint32_t i = 0; i < NOPS; i++) {
    const LiftOp *o = &OPS[i];
    uint32_t x = 0, xe = 0;
    switch (o->op) {
      case LO_NOP: case LO_CYC: break;
      case LO_CONST: x = o->k; break;
      case LO_IN: x = in[o->k]; xe = g_shr[o->k]; break;
      case LO_ADD: x = v[o->a] + v[o->b]; EX2(LO_ADD, i); xe = e[i]; break;
      case LO_SUB: x = v[o->a] - v[o->b]; EX2(LO_SUB, i); xe = e[i]; break;
      case LO_AND: x = v[o->a] & v[o->b]; EX2(LO_AND, i); xe = e[i]; break;
      case LO_OR: x = v[o->a] | v[o->b]; EX2(LO_OR, i); xe = e[i]; break;
      case LO_XOR: x = v[o->a] ^ v[o->b]; EX2(LO_XOR, i); xe = e[i]; break;
      case LO_GEU: x = v[o->a] >= v[o->b]; EX2(LO_GEU, i); xe = e[i]; break;
      case LO_SHL: x = v[o->a] << o->k; g_exval = x; xe = e[o->a] ? ex_new(LO_SHL, e[o->a], 0, 0, o->k) : 0; break;
      case LO_SHR: x = v[o->a] >> o->k; g_exval = x; xe = e[o->a] ? ex_new(LO_SHR, e[o->a], 0, 0, o->k) : 0; break;
      case LO_EQ0: x = v[o->a] == 0; g_exval = x; xe = e[o->a] ? ex_new(LO_EQ0, e[o->a], 0, 0, 0) : 0; break;
      case LO_NE0: x = v[o->a] != 0; g_exval = x; xe = e[o->a] ? ex_new(LO_NE0, e[o->a], 0, 0, 0) : 0; break;
      case LO_SEL: {
        x = v[o->c] ? v[o->a] : v[o->b]; g_exval = x;
        if (e[o->c]) xe = ex_new(LO_SEL, e[o->a] ? e[o->a] : K_(v[o->a]), e[o->b] ? e[o->b] : K_(v[o->b]), e[o->c], 0);
        else xe = v[o->c] ? e[o->a] : e[o->b];
        break;
      }
      case LO_LD8: {
        const uint32_t a = v[o->a] & 0xFFFFFF;   /* (a symbolic address is taken at its value) */
        while (ai < nacc && g_cacc[ai].w) ai++;   /* (the instruction's writes come in their own order) */
        if (ai >= nacc || g_cacc[ai].a != a) {
          if (getenv("CONC_DBG")) { static int n; if (n++ < 12) { fprintf(stderr, "[conc] read mismatch at %06x op %02x m%d x%d: IR %06x, log", pc24, peek(pc24), pre->mf, pre->xf, a);
            for (int q = 0; q < nacc; q++) fprintf(stderr, " %c%06x", g_cacc[q].w ? 'W' : 'R', g_cacc[q].a); fprintf(stderr, "\n"); } }
          CONC_LOSE(1); return; }
        x = g_cacc[ai++].v;
        const int32_t w = conc_wram(a);
        const uint32_t ab = (a >> 16) & 0x7F, ao = a & 0xFFFF;
        if (ab < 0x40 && (ao == 0x4218 || ao == 0x4219) && S.frame - g_conc_f0 < 1024u) {   /* a frame's pad byte: an input */
          const uint32_t key = ((S.frame - g_conc_f0) & 0x3FFu) << 1 | (ao & 1u);
          if (!g_joyin[key]) { g_joyin[key] = ex_new(X_IN, 0, 0, 0, 0x20000u + key); g_joyval[key] = (uint8_t)x; }
          xe = g_joyin[key];
        } else if (ab < 0x40 && ao >= 0x2100 && ao < 0x6000) {   /* a hardware register: its value, tagged */
          xe = ex_tag(x, (uint16_t)ao);
        } else if (w >= 0) {
          if (g_shwr[w]) xe = g_shw[w];
          else { if (!g_shw[w]) g_shw[w] = ex_new(X_IN, 0, 0, 0, (uint32_t)w); xe = g_shw[w]; }
        }
        if (e[o->a] && rom_off(a) >= 0) { g_exval = x; xe = ex_new(X_ROM, e[o->a], 0, 0, a); }   /* (ROM at an address from the inputs) */
        else if (e[o->a] && w >= 0 && g_wcelln + 2 * kWin + 1 <= kWCells) {   /* (WRAM at an address from the inputs: its window as it is) */
          const uint32_t base = g_wcelln;
          for (int q = -kWin; q <= kWin; q++) {
            const uint32_t ca = (a & 0xFF0000u) | ((a + (uint32_t)q) & 0xFFFFu);
            const int32_t cw = conc_wram(ca);
            WCell *cl = &g_wcell[g_wcelln++];
            cl->e = 0; cl->v = 0;
            if (cw < 0) continue;
            if (cw == w) { cl->e = xe; cl->v = (uint8_t)x; continue; }
            cl->v = S.wram[cw];
            if (g_shwr[cw] || g_shw[cw]) cl->e = g_shw[cw];   /* (written: its expression; or an input already) */
          }
          g_exval = x;
          const uint32_t n = ex_new(X_WRAM, e[o->a], base, 0, a);
          if (n && g_ex[n].op == X_WRAM) xe = n; else if (!n) g_wcelln = base;
        }
        else if (!xe && e[o->a]) xe = ex_tag(x, kTagAddr);   /* (a constant read from an address that depends on the inputs) */
        break;
      }
      case LO_ST8: break;   /* (below, after the loads: the log's writes are matched in their order) */
      case LO_GUARD: if (!v[o->a]) { CONC_LOSE(3); return; } break;
      case LO_EXITIF: if (v[o->a]) last = &SNAPS[o->c]; *cond = e[o->a]; *condv = v[o->a]; break;
      case LO_JUMP: g_cj_e = e[o->a]; g_cj_v = v[o->a] & 0xFFFFFF; last = &SNAPS[o->c]; break;
      case LO_SYNC: case LO_END: last = &SNAPS[o->c]; break;
    }
    if (o->op != LO_ADD && o->op != LO_SUB && o->op != LO_AND && o->op != LO_OR && o->op != LO_XOR && o->op != LO_GEU) e[i] = xe;
    v[i] = x;
    if (!g_conc) return;
    if ((o->op == LO_EXITIF && v[o->a]) || o->op == LO_END || o->op == LO_JUMP) break;
  }
  /* the writes, in order, against the log's */
  int wi = afetch;
  for (uint32_t i = 0; i < NOPS; i++) {
    const LiftOp *o = &OPS[i];
    if (o->op != LO_ST8) continue;
    while (wi < nacc && !g_cacc[wi].w) wi++;
    const uint32_t a = v[o->a] & 0xFFFFFF;
    if (wi >= nacc || g_cacc[wi].a != a || g_cacc[wi].v != (uint8_t)v[o->b]) { CONC_LOSE(2); return; }
    wi++;
    const int32_t w = conc_wram(a);
    if (w >= 0) { g_shwr[w] = 1; g_exval = v[o->b] & 0xFF; g_shw[w] = e[o->b] ? ex_mk(LO_AND, e[o->b], K_(0xFF)) : 0; }
    if (!g_conc) return;
  }
  if (last) {
    for (int k = 0; k < LR_COUNT; k++) {
      const uint32_t s = last->r[k], m = k <= LR_D ? 0xFFFF : k == LR_DB ? 0xFF : 1;
      if (OPS[s].op == LO_IN && OPS[s].k == (uint32_t)k) continue;   /* (unchanged: its expression stays) */
      g_exval = v[s] & m;
      g_shr[k] = e[s] ? ex_mk(LO_AND, e[s], K_(m)) : 0;
    }
  }
#undef K_
#undef EX2
}

/* The value of expression x with the inputs at (adr[i], val[i]) and every
 * other input at its snapshot value (wram). Nodes come before the nodes that
 * use them, so the reachable ones are evaluated in order. */
static uint32_t g_reach[kConcMaxNodes]; static uint32_t g_nreach;
static uint16_t g_reach_hw;   /* (a hardware register among the condition's leaves, or 0) */
static bool conc_collect(uint32_t x, uint32_t *adr, int *nin, int maxin) {
  /* (an iterative walk, marking with a generation in the node's spare op bits is not possible: a small visited set) */
  static uint32_t stack[kConcMaxNodes]; uint32_t sp = 0;
  static uint32_t seen_gen[kExMax / 32 + 1]; memset(seen_gen, 0, sizeof seen_gen);
  g_nreach = 0; *nin = 0; g_reach_hw = 0;
  stack[sp++] = x;
  while (sp) {
    const uint32_t n = stack[--sp];
    if (!n || (seen_gen[n >> 5] >> (n & 31) & 1)) continue;
    seen_gen[n >> 5] |= 1u << (n & 31);
    if (g_nreach >= kConcMaxNodes) return false;
    g_reach[g_nreach++] = n;
    const Ex *e = &g_ex[n];
    if (e->op == X_IN) {
      int k; for (k = 0; k < *nin; k++) if (adr[k] == e->k) break;
      if (k == *nin) { if (*nin >= maxin) { *nin = maxin + 1; return false; } adr[(*nin)++] = e->k; }
      continue;
    }
    if (e->op == X_K || e->op == X_HW) { if (e->op == X_HW && !g_reach_hw) g_reach_hw = e->hw; continue; }
    if (sp + 2 * kWin + 4 >= kConcMaxNodes) return false;
#define PUSH_(x_) do { if (x_) stack[sp++] = (x_); } while (0)
    EX_KIDS(n, PUSH_);
#undef PUSH_
  }
  /* (in index order: children first) */
  for (uint32_t i = 1; i < g_nreach; i++) { const uint32_t t = g_reach[i]; uint32_t j = i; while (j && g_reach[j - 1] > t) { g_reach[j] = g_reach[j - 1]; j--; } g_reach[j] = t; }
  return true;
}
static uint32_t conc_eval(uint32_t x, const uint32_t *adr, const uint8_t *val, int nin, const uint8_t *wram) {
  static uint32_t r[kExMax];   /* (only the reached nodes' slots are used) */
  for (uint32_t i = 0; i < g_nreach; i++) {
    const uint32_t n = g_reach[i]; const Ex *e = &g_ex[n];
    uint32_t y = 0;
    switch (e->op) {
      case X_IN: { y = e->k < 0x20000 ? wram[e->k] : g_joyval[(e->k - 0x20000u) & (kJoyKeys - 1)]; for (int k = 0; k < nin; k++) if (adr[k] == e->k) y = val[k]; break; }
      case X_K: case X_HW: y = e->k; break;
      case X_ROM: { const uint32_t ad = r[e->a] & 0xFFFFFF; y = rom_off(ad) >= 0 ? peek(ad) : 0; break; }
      case X_WRAM: {
        const uint32_t ad = r[e->a] & 0xFFFFFF;
        const int32_t q = (int32_t)(int16_t)(uint16_t)((ad & 0xFFFFu) - (e->k & 0xFFFFu));
        if ((ad >> 16) != (e->k >> 16) || q < -kWin || q > kWin) { y = 0; break; }
        const WCell *cl = &g_wcell[e->b + (uint32_t)(q + kWin)];
        y = cl->e ? (r[cl->e] & 0xFF) : cl->v;
        break;
      }
      case LO_ADD: y = r[e->a] + r[e->b]; break;
      case LO_SUB: y = r[e->a] - r[e->b]; break;
      case LO_AND: y = r[e->a] & r[e->b]; break;
      case LO_OR: y = r[e->a] | r[e->b]; break;
      case LO_XOR: y = r[e->a] ^ r[e->b]; break;
      case LO_GEU: y = r[e->a] >= r[e->b]; break;
      case LO_SHL: y = r[e->a] << e->k; break;
      case LO_SHR: y = r[e->a] >> e->k; break;
      case LO_EQ0: y = r[e->a] == 0; break;
      case LO_NE0: y = r[e->a] != 0; break;
      case LO_SEL: y = r[e->c] ? r[e->a] : r[e->b]; break;
    }
    r[n] = y;
  }
  return r[x];
}
#ifdef COV_Z3
#include "z3.h"
/* Z3 (third_party/z3, built with COV_Z3 and its static library): the
 * condition as 32-bit bit-vectors over 8-bit input variables, in the
 * reached nodes' order; a query has kZ3Ms milliseconds. */
enum { kZ3Ms = 200 };
static Z3_context g_z3;
static uint64_t g_z3_calls, g_z3_sat;
static Z3_ast g_z3_extra[64]; static int g_z3_nextra;   /* (the ROM windows' address bounds) */
static int conc_z3(uint32_t x, uint32_t want, const uint32_t *adr, int nin, uint8_t *val) {
  if (!g_z3) {
    Z3_config cfg = Z3_mk_config();
    Z3_set_param_value(cfg, "model", "true");
    g_z3 = Z3_mk_context(cfg);
    Z3_del_config(cfg);
  }
  Z3_context c = g_z3;
  g_z3_calls++;
  Z3_sort s32 = Z3_mk_bv_sort(c, 32), s8 = Z3_mk_bv_sort(c, 8);
  g_z3_nextra = 0;
  static Z3_ast t[kExMax];   /* (only the reached nodes' slots are used) */
  Z3_ast var[kConcMaxInZ3];
  for (int k = 0; k < nin; k++) {
    char nm[24]; snprintf(nm, sizeof nm, "i%u", adr[k]);
    var[k] = Z3_mk_const(c, Z3_mk_string_symbol(c, nm), s8);
  }
  const Z3_ast zero = Z3_mk_unsigned_int(c, 0, s32), one = Z3_mk_unsigned_int(c, 1, s32);
  for (uint32_t i = 0; i < g_nreach; i++) {
    const uint32_t n = g_reach[i]; const Ex *e = &g_ex[n];
    Z3_ast y = zero;
    switch (e->op) {
      case X_IN: { int k; for (k = 0; k < nin; k++) if (adr[k] == e->k) break; y = Z3_mk_zero_ext(c, 24, var[k]); break; }
      case X_K: case X_HW: y = Z3_mk_unsigned_int(c, e->k, s32); break;
      case X_ROM: {   /* (the ROM around the address it had: the address kept inside that window) */
        Z3_sort s24 = Z3_mk_bv_sort(c, 24);
        Z3_ast arr = Z3_mk_const_array(c, s24, Z3_mk_unsigned_int(c, 0, s8));
        const uint32_t lo = e->k > 255 ? e->k - 255 : 0, hi = e->k + 255;
        for (uint32_t ad = lo; ad <= hi; ad++)
          if (rom_off(ad) >= 0) arr = Z3_mk_store(c, arr, Z3_mk_unsigned_int(c, ad, s24), Z3_mk_unsigned_int(c, peek(ad), s8));
        const Z3_ast ad24 = Z3_mk_extract(c, 23, 0, t[e->a]);
        g_z3_extra[g_z3_nextra++ % 64] = Z3_mk_and(c, 2, (Z3_ast[]){ Z3_mk_bvuge(c, ad24, Z3_mk_unsigned_int(c, lo, s24)), Z3_mk_bvule(c, ad24, Z3_mk_unsigned_int(c, hi, s24)) });
        y = Z3_mk_zero_ext(c, 24, Z3_mk_select(c, arr, ad24));
        break;
      }
      case X_WRAM: {   /* (its window as an array of the cells' terms: the address kept inside it) */
        Z3_sort s24 = Z3_mk_bv_sort(c, 24);
        Z3_ast arr = Z3_mk_const_array(c, s24, Z3_mk_unsigned_int(c, 0, s8));
        for (int q = -kWin; q <= kWin; q++) {
          const WCell *cl = &g_wcell[e->b + (uint32_t)(q + kWin)];
          const uint32_t ca = (e->k & 0xFF0000u) | ((e->k + (uint32_t)q) & 0xFFFFu);
          const Z3_ast val8 = cl->e ? Z3_mk_extract(c, 7, 0, t[cl->e]) : Z3_mk_unsigned_int(c, cl->v, s8);
          arr = Z3_mk_store(c, arr, Z3_mk_unsigned_int(c, ca, s24), val8);
        }
        const Z3_ast ad24 = Z3_mk_extract(c, 23, 0, t[e->a]);
        const uint32_t lo = (e->k & 0xFF0000u) | ((e->k - kWin) & 0xFFFFu), hi = (e->k & 0xFF0000u) | ((e->k + kWin) & 0xFFFFu);
        if (lo <= hi) g_z3_extra[g_z3_nextra++ % 64] = Z3_mk_and(c, 2, (Z3_ast[]){ Z3_mk_bvuge(c, ad24, Z3_mk_unsigned_int(c, lo, s24)), Z3_mk_bvule(c, ad24, Z3_mk_unsigned_int(c, hi, s24)) });
        y = Z3_mk_zero_ext(c, 24, Z3_mk_select(c, arr, ad24));
        break;
      }
      case LO_ADD: y = Z3_mk_bvadd(c, t[e->a], t[e->b]); break;
      case LO_SUB: y = Z3_mk_bvsub(c, t[e->a], t[e->b]); break;
      case LO_AND: y = Z3_mk_bvand(c, t[e->a], t[e->b]); break;
      case LO_OR: y = Z3_mk_bvor(c, t[e->a], t[e->b]); break;
      case LO_XOR: y = Z3_mk_bvxor(c, t[e->a], t[e->b]); break;
      case LO_GEU: y = Z3_mk_ite(c, Z3_mk_bvuge(c, t[e->a], t[e->b]), one, zero); break;
      case LO_SHL: y = e->k >= 32 ? zero : Z3_mk_bvshl(c, t[e->a], Z3_mk_unsigned_int(c, e->k, s32)); break;
      case LO_SHR: y = e->k >= 32 ? zero : Z3_mk_bvlshr(c, t[e->a], Z3_mk_unsigned_int(c, e->k, s32)); break;
      case LO_EQ0: y = Z3_mk_ite(c, Z3_mk_eq(c, t[e->a], zero), one, zero); break;
      case LO_NE0: y = Z3_mk_ite(c, Z3_mk_eq(c, t[e->a], zero), zero, one); break;
      case LO_SEL: y = Z3_mk_ite(c, Z3_mk_eq(c, t[e->c], zero), t[e->b], t[e->a]); break;
    }
    t[n] = y;
  }
  Z3_solver sv = Z3_mk_solver(c); Z3_solver_inc_ref(c, sv);
  Z3_params pr = Z3_mk_params(c); Z3_params_inc_ref(c, pr);
  Z3_params_set_uint(c, pr, Z3_mk_string_symbol(c, "timeout"), kZ3Ms);
  Z3_solver_set_params(c, sv, pr);
  const Z3_ast is0 = Z3_mk_eq(c, t[x], zero);
  Z3_solver_assert(c, sv, want ? Z3_mk_not(c, is0) : is0);
  for (int k = 0; k < g_z3_nextra && k < 64; k++) Z3_solver_assert(c, sv, g_z3_extra[k]);
  int r = -1;
  if (Z3_solver_check(c, sv) == Z3_L_TRUE) {
    Z3_model m = Z3_solver_get_model(c, sv); Z3_model_inc_ref(c, m);
    r = nin;
    for (int k = 0; k < nin; k++) {
      Z3_ast out; unsigned u = 0;
      if (!Z3_model_eval(c, m, var[k], true, &out) || !Z3_get_numeral_uint(c, out, &u)) { r = -1; break; }
      val[k] = (uint8_t)u;
    }
    Z3_model_dec_ref(c, m);
    if (r >= 0) g_z3_sat++;
  }
  Z3_params_dec_ref(c, pr);
  Z3_solver_dec_ref(c, sv);
  return r;
}
#endif
/* inputs that make condition x equal want (true): up to kConcMaxIn bytes by
 * trying every value; with Z3, more (up to kConcMaxInZ3). Only inputs the
 * condition reads are set; the rest keep the snapshot's values. */
static int conc_solve(uint32_t x, uint32_t want, const uint8_t *wram, uint32_t *adr, uint8_t *val, int *st) {
  int nin;
#ifdef COV_Z3
  const int maxin = kConcMaxInZ3;
#else
  const int maxin = kConcMaxIn;
#endif
  if (!conc_collect(x, adr, &nin, maxin)) { *st = CS_WIDE; return -1; }
  if (!nin) { *st = g_reach_hw ? CS_HWONLY : CS_CONCRETE; return -1; }
#ifdef COV_Z3
  if (nin > kConcMaxIn) {
    const int r = conc_z3(x, want, adr, nin, val);
    if (r < 0) *st = CS_UNSAT;
    return r;
  }
#endif
  const uint32_t total = 1u << (8 * nin);
  for (uint32_t t = 0; t < total; t++) {
    for (int k = 0; k < nin; k++) val[k] = (uint8_t)(t >> (8 * k));
    if ((conc_eval(x, adr, val, nin, wram) != 0) == (want != 0)) return nin;
  }
  *st = CS_UNSAT;
  return -1;
}
