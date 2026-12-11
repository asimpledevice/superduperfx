/* jit816_lift.inc: SNESRECOMP_JIT_LIFT, the lifting translator's stage 1b
 * (docs/n64/LIFTING_TRANSLATOR.md). Included from jit816.inc, whose emitter
 * it uses (jput and the J_* words, jli, J_MFC1/J_MTC1 with the register
 * copies, jit_set_nz, the carry's helpers).
 *
 * A run of two or more register and immediate instructions that cannot
 * leave the block (jit_flag_pure: no bus access, no time test, no branch,
 * no branch target after its first instruction) is lifted to the IR
 * (lift816.c) and lowered as one piece: the values stay in temporary
 * registers, and A, X, Y, the carry, V and the lazy N/Z register are written
 * back once, at the run's end, each only if the run changed it and (for the
 * flags) something after the run can read it. The instructions after the
 * run's first are not entries: anything that comes to one of them gets a
 * block of its own when it does.
 *
 * What it assumes, as the templates do: the widths are the block's, D
 * (decimal) is 0 (a block with ADC or SBC is not entered with D set), the
 * homes hold valid guest values at the run's start (it is an entry), and
 * temporaries hold nothing there.
 *
 * Rules applied to a copy of the IR (the region itself stays as lifted, so
 * the host test's evaluator checks the rules too): constants fold; a
 * constant right operand becomes an immediate; immediates of one operation
 * on one value combine (x + k1 + k2, x & k1 & k2, (x & k1) | (x & k2), the
 * last being an 8-bit A's merge of its high byte); a mask that keeps every
 * bit its operand can have goes; an operation that repeats an earlier one
 * is that one. A, X and Y's final values are computed in their registers
 * when nothing reads the old value after. Planted errors: 31, 32, 33.
 *
 * jit_lift_run emits nothing and returns false when it cannot lower the run
 * (an operation it does not know, too many live values); the templates then
 * translate the run as before.
 *
 * Host test: tools/n64/lift/lower_test.c (it includes this file with its own
 * emitter and runs the words on a small MIPS interpreter). */

#include "lift816.h"

uint32_t g_jit816_lift[8];   /* (statistics, blocks made) runs lowered, their instructions, runs refused, words emitted, branches fused;
                                with N64_LIFT_DUMP: blocks made at an instruction inside a lowered run, such instructions, blocks made */

static LiftRegion s_jl_r;
static uint8_t jl_fetch(void *ctx, uint32_t a) { return ((const uint8_t *)ctx)[a & 0x1FFFu]; }
static uint32_t jl_fill(uint32_t x) { x |= x >> 1; x |= x >> 2; x |= x >> 4; x |= x >> 8; x |= x >> 16; return x; }

enum { kJlPool = 14 };
static const uint8_t k_jl_pool[kJlPool] = { JT0, JT1, JT2, JT3, JT4, JT6, JT7, JT8, JT9, JV0, JV1, JA0, JA1, JA2 };

typedef struct { uint8_t op, imm; uint16_t a, b, c; uint32_t k; } JlOp;   /* an operation as lowered (imm: b is k) */
enum { kJlCse = 2048 };
/* A value's facts, together: the N64's data cache is 8 KB, direct-mapped,
 * with 16-byte lines, and arrays of each fact apart evicted one another. */
typedef struct {
    JlOp o;
    uint32_t hi;       /* bits it may have set */
    uint32_t kv;       /* its value, if constant */
    uint32_t mk;       /* a memory access's constant part of its address (jl_host) */
    int16_t reg;       /* the value's register (-1: none yet) */
    uint16_t last;     /* the last operation that reads it (kLiftMaxOps: an output) */
    uint16_t alias;    /* the value it equals (itself if none) */
    uint16_t mix;      /* a memory access's 8-bit index value (0: none) */
    bool isk, need, owned;
} JlVal;
typedef struct {
    JlVal *v;                      /* (kLiftMaxOps of them; placed for each run, jl_place) */
    uint16_t *cse;                 /* (kJlCse; open addressing: value indices, 0 empty; the first cmask + 1 in use) */
    uint32_t cmask;                /* (a power of two less one, at least twice the run's operations: cleared each run) */
    bool busy[32];
} JlState;
static JlState s_jl;
/* The records and the hash table, placed for each run where the data cache
 * (8 KB, direct-mapped) puts them just below the lifted operations: a run's
 * operations, records and table then share no line of the cache. (Fixed
 * arrays fell where they would: in one build the records and the lifted
 * operations were 40 bytes apart in the cache, and each evicted the other
 * all through the lowering.) */
enum { kJlCacheBytes = 8192 };
static uint8_t s_jl_pool[kLiftMaxOps * sizeof(JlVal) + kJlCse * sizeof(uint16_t) + kJlCacheBytes + 64] __attribute__((aligned(16)));
static void jl_place(const LiftRegion *r, uint32_t nops, uint32_t cse_n) {
    const uintptr_t ops = (uintptr_t)&r->op[0];
    const uintptr_t need = ((uintptr_t)nops * sizeof(JlVal) + (uintptr_t)cse_n * sizeof(uint16_t) + 15u) & ~(uintptr_t)15u;
    const uintptr_t pool = ((uintptr_t)s_jl_pool + 15u) & ~(uintptr_t)15u;
    /* the lowest address at or above the pool whose cache index is the operations' less `need` */
    const uintptr_t want = (ops - need) & (kJlCacheBytes - 1u);
    const uintptr_t base = pool + ((want - pool) & (kJlCacheBytes - 1u));
    s_jl.cse = (uint16_t *)base;
    s_jl.v = (JlVal *)(base + (((uintptr_t)cse_n * sizeof(uint16_t) + 15u) & ~(uintptr_t)15u));
}

static int jl_alloc(void) {
    for (int i = 0; i < kJlPool; i++)
        if (!s_jl.busy[k_jl_pool[i]]) { s_jl.busy[k_jl_pool[i]] = true; return k_jl_pool[i]; }
    return -1;
}
static void jl_free(int r) { if (r > 0) s_jl.busy[r] = false; }
/* An earlier value that is this operation, or 0 (the hash as built). */
static uint16_t jl_find(uint8_t op, uint16_t a, uint16_t b, uint16_t c, uint32_t k, uint8_t imm) {
    uint32_t h = ((uint32_t)op * 31u + a) * 31u + b;
    h = ((h * 31u + c) * 31u + k) * 2654435761u + imm;
    for (uint32_t i = h >> 21 & s_jl.cmask;; i = (i + 1) & s_jl.cmask) {
        const uint16_t e = s_jl.cse[i];
        if (!e) return 0;
        const JlOp *p = &s_jl.v[e].o;
        if (p->op == op && p->a == a && p->b == b && p->c == c && p->k == k && p->imm == imm) return e;
    }
}
static uint16_t jl_res(uint16_t v) { while (s_jl.v[v].alias != v) v = s_jl.v[v].alias; return v; }
static bool jl_in(const LiftRegion *r, uint16_t v, int reg) { return r->op[v].op == LO_IN && r->op[v].k == (uint32_t)reg; }

/* The register holding value v (a constant goes into a fresh temporary,
 * *tmp, which the caller frees; 0 itself is $zero). -1: none free. */
static int jl_get(uint16_t v, int *tmp) {
    v = jl_res(v);
    if (s_jl.v[v].isk) {
        if (!s_jl.v[v].kv) return JZERO;
        const int t = jl_alloc();
        if (t < 0) return -1;
        jli(t, s_jl.v[v].kv);
        *tmp = t;
        return t;
    }
    return s_jl.v[v].reg;
}

/* A flag to write home: from a register (masked to 1 bit, or to N/Z's
 * width, if mask) or a constant. jl_put emits the write; scratch: at, t5. */
typedef struct { uint8_t kind; int8_t reg; bool isk; uint32_t k; bool mask, byte; } JlPend;
static JlPend s_jl_pend[3];
static int s_jl_npend;
enum { kJlKindC = 3, kJlKindV = 4, kJlKindNZ = 5 };   /* (as kOutC, kOutV, kOutNZ) */
static void jl_put(const JlPend *p) {
    if (p->kind == kJlKindNZ) {   /* the lazy register as jit_set_nz makes it: (v & 0xff) << 8, or v & 0xffff */
        const uint32_t m = p->byte ? 0xffu : 0xffffu;
        const int dst = (SNESRECOMP_JIT_NZ_REG && s_jit_cache) ? JCNZ : JT5;
        if (p->isk) jli(dst, p->byte ? (p->k & m) << 8 : p->k & m);
        else {
            int rv = p->reg;
            if (p->mask) { J_ANDI(dst, rv, (int)m); rv = dst; }
            if (p->byte) J_SLL(dst, rv, 8); else if (rv != dst) J_MOVE(dst, rv);
        }
        if (dst == JT5) J_MTC1(JT5, FNZ);
        return;
    }
    const int fs = p->kind == kJlKindC ? FC : FV;
    const int home = s_jit_cache ? jit_creg(fs) : -1;
    int rv;
    if (p->isk) {
        if (home >= 0) { J_ORI(home, JZERO, (int)(p->k & 1u)); return; }
        rv = JZERO;
        if (p->k & 1u) { J_ORI(JAT, JZERO, 1); rv = JAT; }
    } else {
        rv = p->reg;
        if (p->mask) { J_ANDI(JAT, rv, 1); rv = JAT; }
    }
    if (home >= 0) J_MOVE(home, rv); else J_MTC1_RAW(rv, fs);
}
/* The flags kept for the way out of the last lowered run, written (before
 * the branch's exit, after any loop test). */
static void jit_lift_pending(void) {
    for (int i = 0; i < s_jl_npend; i++) jl_put(&s_jl_pend[i]);
    s_jl_npend = 0;
}
static int jl_alloc_safe(void) {   /* (a register the loop's lap test does not use: not t0-t5) */
    for (int i = 0; i < kJlPool; i++) {
        const int r = k_jl_pool[i];
        if (r >= JT0 && r <= JT5) continue;
        if (!s_jl.busy[r]) { s_jl.busy[r] = true; return r; }
    }
    return -1;
}

/* bsel >= 0: the run is followed by a conditional branch on that flag
 * (the opcode's top two bits: N, V, C, Z), which reads it from *breg
 * (nonzero: set) with its sense turned round when *bxor is 1. The flag must
 * be one the run computes (false otherwise: the caller lowers the run
 * without the branch). */
/* A read-modify-write of memory (its write log entry: the instruction's address) */
static bool jl_rmw_op(uint8_t op) {
    switch (op) {
    case 0x06: case 0x0e: case 0x16: case 0x1e: case 0x26: case 0x2e: case 0x36: case 0x3e:
    case 0x46: case 0x4e: case 0x56: case 0x5e: case 0x66: case 0x6e: case 0x76: case 0x7e:
    case 0xe6: case 0xee: case 0xf6: case 0xfe: case 0xc6: case 0xce: case 0xd6: case 0xde:
    case 0x04: case 0x0c: case 0x14: case 0x1c: return true;
    default: return false;
    }
}
/* WRAM's host address for a marked access's address value k (+ an 8-bit
 * index): the first 8 KB at their bank-0 mirror, else $7E/$7F. */
static uint32_t jl_host(uint32_t k) { return JL_RAM_HOST() + (k >= 0x7E0000u ? k - 0x7E0000u : k); }

/* N64_LIFT_AB (measurement): the same binary with lifting on (0) or off
 * (1) as it runs, so two builds differ in one word of data and nothing of
 * their layout. (ares times a binary the same each run, and a change of
 * layout moves other code's time by more than lifting's own.) */
#ifdef N64_LIFT_AB
volatile int g_jl_off __attribute__((section(".data"))) = N64_LIFT_AB;
#endif
#if defined(N64_JIT_REPORT) && defined(__mips__)
uint32_t g_jl_tick[8];   /* (N64_JIT_REPORT) lowerings tried, host ticks in all, of them lifting; then by phase: checks, rewrite, needs, operations, write-back */
#define JL_TICK(t_) __asm__ volatile("mfc0 %0, $9" : "=r"(t_))
static uint32_t s_jl_t;
#define JL_PHASE(k_) do { uint32_t t_; JL_TICK(t_); g_jl_tick[3 + (k_)] += t_ - s_jl_t; s_jl_t = t_; } while (0)
#else
#define JL_TICK(t_) ((void)0)
#define JL_PHASE(k_) ((void)0)
#endif
static bool jit_lift_run_(uint32_t pc24, int nins, const uint8_t *pg, bool mf, bool xf, uint8_t live,
                          int bsel, int *breg, int *bxor, uint8_t xlive, bool safe_pend, bool dense);
static bool jit_lift_run(uint32_t pc24, int nins, const uint8_t *pg, bool mf, bool xf, uint8_t live,
                         int bsel, int *breg, int *bxor, uint8_t xlive, bool safe_pend, bool dense) {
#if defined(N64_JIT_REPORT) && defined(__mips__)
    uint32_t t0; JL_TICK(t0);
    const bool ok = jit_lift_run_(pc24, nins, pg, mf, xf, live, bsel, breg, bxor, xlive, safe_pend, dense);
    uint32_t t1; JL_TICK(t1); g_jl_tick[0]++; g_jl_tick[1] += t1 - t0;
    return ok;
#else
    return jit_lift_run_(pc24, nins, pg, mf, xf, live, bsel, breg, bxor, xlive, safe_pend, dense);
#endif
}
static bool jit_lift_run_(uint32_t pc24, int nins, const uint8_t *pg, bool mf, bool xf, uint8_t live,
                          int bsel, int *breg, int *bxor, uint8_t xlive, bool safe_pend, bool dense) {
    LiftRegion *r = &s_jl_r;
    s_jl_npend = 0;
#ifdef N64_LIFT_AB
    if (g_jl_off) return false;
#endif
#if defined(N64_JIT_REPORT) && defined(__mips__)
    uint32_t tl0; JL_TICK(tl0);
#endif
    const int got = (int)lift816_region_at(r, pc24, mf, xf, jl_fetch, (void *)pg, (uint32_t)nins,
                                           kLiftAssumeBinary | (dense ? kLiftAssumeDense : 0));
#if defined(N64_JIT_REPORT) && defined(__mips__)
    { uint32_t tl1; JL_TICK(tl1); g_jl_tick[2] += tl1 - tl0; s_jl_t = tl1; }
#endif
    if (got != nins || r->overflow || r->op[r->n - 1].op != LO_END)
        return false;
    const uint32_t nops = r->n;
    const LiftSnap *f = &r->snap[r->op[nops - 1].c];

    /* The outputs: what the run changed that is read after it. */
    enum { kOutA, kOutX, kOutY, kOutC, kOutV, kOutNZ, kOuts };
    uint16_t outv[kOuts];
    bool out[kOuts];
    out[kOutA] = !jl_in(r, f->r[LR_A], LR_A); outv[kOutA] = f->r[LR_A];
    out[kOutX] = !jl_in(r, f->r[LR_X], LR_X); outv[kOutX] = f->r[LR_X];
    out[kOutY] = !jl_in(r, f->r[LR_Y], LR_Y); outv[kOutY] = f->r[LR_Y];
    out[kOutC] = (live & kJitFlagC) && !jl_in(r, f->r[LR_C], LR_C); outv[kOutC] = f->r[LR_C];
    out[kOutV] = (live & kJitFlagV) && !jl_in(r, f->r[LR_V], LR_V); outv[kOutV] = f->r[LR_V];
    out[kOutNZ] = (live & kJitFlagNZ) && (!jl_in(r, f->r[LR_N], LR_N) || !jl_in(r, f->r[LR_Z], LR_Z));
    outv[kOutNZ] = r->nzv;
    if (out[kOutNZ] && !r->nzv) return false;   /* (N/Z not from one value: not in a pure run) */
    /* Flags read only where the block is left (xlive): kept for the way out. */
    bool pend[kOuts] = { false };
    pend[kOutC] = !out[kOutC] && (xlive & kJitFlagC) && !jl_in(r, f->r[LR_C], LR_C);
    pend[kOutV] = !out[kOutV] && (xlive & kJitFlagV) && !jl_in(r, f->r[LR_V], LR_V);
    pend[kOutNZ] = !out[kOutNZ] && (xlive & kJitFlagNZ) && (!jl_in(r, f->r[LR_N], LR_N) || !jl_in(r, f->r[LR_Z], LR_Z));
    if (pend[kOutNZ] && !r->nzv) return false;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 34   /* (a deliberate error, never in a real build: flags kept for the way out not written there) */
    pend[kOutC] = pend[kOutV] = pend[kOutNZ] = false;
#endif
    static const uint8_t k_bflag[4] = { LR_N, LR_V, LR_C, LR_Z };
    if (bsel >= 0 && jl_in(r, f->r[k_bflag[bsel]], k_bflag[bsel])) return false;   /* (a flag from before the run) */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 31   /* (a deliberate error, never in a real build: the carry a run leaves not written back) */
    out[kOutC] = false;
#endif

    JL_PHASE(0);
    /* Constants folded, copies found, each value's bits bounded, and the
     * operations rewritten (s_jl.v[].o, a copy: the region stays as lifted):
     * a constant right operand becomes an immediate (a subtraction an
     * addition of its negation), immediates of the same operation on one
     * value combine (x + k1 + k2, x & k1 & k2, (x & k1) | (x & k2)), a mask
     * that keeps every bit its operand can have goes, and an operation that
     * repeats an earlier one is that one. */
    s_jl.cmask = 63u;
    while (s_jl.cmask + 1u < 2u * nops && s_jl.cmask + 1u < kJlCse) s_jl.cmask = s_jl.cmask * 2u + 1u;
    jl_place(r, nops, s_jl.cmask + 1u);
    memset(s_jl.cse, 0, (s_jl.cmask + 1u) * sizeof s_jl.cse[0]);
    /* WRAM bytes the run knows (stored or loaded, with nothing since that may
     * have changed them): a load of one is that value. An address is its
     * WRAM offset and index value; a store through an index may reach any
     * byte, one at a fixed address any indexed one. */
    struct { uint32_t off; uint16_t ix, val; } known[16];
    int nknown = 0;
    for (uint32_t v = 0; v < nops; v++) {
        const LiftOp *o = &r->op[v];
        JlOp *q = &s_jl.v[v].o;
        q->op = o->op; q->imm = 0; q->a = q->b = q->c = 0; q->k = o->k;
        s_jl.v[v].alias = (uint16_t)v; s_jl.v[v].isk = false; s_jl.v[v].kv = 0; s_jl.v[v].hi = 0xffffffffu;
        s_jl.v[v].reg = -1; s_jl.v[v].need = false; s_jl.v[v].owned = false; s_jl.v[v].last = 0;
        switch (o->op) {
        case LO_NOP: case LO_CYC: case LO_SYNC: case LO_END: continue;
        case LO_CONST: s_jl.v[v].isk = true; s_jl.v[v].kv = o->k; s_jl.v[v].hi = o->k; continue;
        case LO_IN:
            s_jl.v[v].hi = ((o->k == LR_X || o->k == LR_Y) && xf) ? 0xffu :   /* (8-bit index registers: their high bytes are 0) */
                         (o->k == LR_A || o->k == LR_X || o->k == LR_Y || o->k == LR_S || o->k == LR_D) ? 0xffffu :
                         o->k == LR_DB ? 0xffu : 1u;
            continue;
        case LO_ADD: case LO_SUB: case LO_AND: case LO_OR: case LO_XOR: case LO_GEU: case LO_SEL:
            q->b = jl_res(o->b); /* fall through */
        case LO_SHL: case LO_SHR: case LO_EQ0: case LO_NE0:
            q->a = jl_res(o->a);
            if (o->op == LO_SEL) q->c = jl_res(o->c);
            break;
        case LO_LD8: case LO_ST8:   /* plain WRAM only (marked by the lifter under kLiftAssumeDense) */
            if (!(o->f & kLiftOpWram)) return false;
            q->a = jl_res(o->a);
            if (o->op == LO_ST8) {   /* (a byte store needs no mask to 8 bits) */
                uint16_t b = jl_res(o->b);
                const JlOp *p = &s_jl.v[b].o;
                if (!s_jl.v[b].isk && p->op == LO_AND && p->imm && (p->k & 0xffu) == 0xffu) b = p->a;
                q->b = b;
            }
            {   /* the address: a constant, or a constant and an index below 256 */
                const uint16_t a = q->a;
                const JlOp *p = &s_jl.v[a].o;
                if (s_jl.v[a].isk) { s_jl.v[v].mk = s_jl.v[a].kv; s_jl.v[v].mix = 0; }
                else if (p->op == LO_ADD && p->imm && s_jl.v[p->a].hi <= 0xffu) { s_jl.v[v].mk = p->k; s_jl.v[v].mix = p->a; }
                else if (s_jl.v[a].hi <= 0xffu) { s_jl.v[v].mk = 0; s_jl.v[v].mix = a; }
                else return false;
                const uint32_t k = s_jl.v[v].mk;
                if (!(k < 0x2000u || (k >= 0x7E0000u && k < 0x800000u))) return false;
            }
            {
                const uint32_t off = s_jl.v[v].mk >= 0x7E0000u ? s_jl.v[v].mk - 0x7E0000u : s_jl.v[v].mk;
                const uint16_t ix = s_jl.v[v].mix;
                if (o->op == LO_LD8) {
                    s_jl.v[v].hi = 0xffu;
                    int f = -1;
                    for (int i = 0; i < nknown; i++) if (known[i].off == off && known[i].ix == ix) f = i;
                    if (f >= 0) { s_jl.v[v].alias = known[f].val; continue; }
                    if (nknown < 16) { known[nknown].off = off; known[nknown].ix = ix; known[nknown].val = (uint16_t)v; nknown++; }
                } else {
                    int k2 = 0;
                    for (int i = 0; i < nknown; i++) {
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 37   /* (a deliberate error, never in a real build: an indexed store taken to reach only its own address) */
                        const bool keep = known[i].off != off || known[i].ix != ix;
#else
                        const bool keep = ix == 0 && known[i].ix == 0 && known[i].off != off;
#endif
                        if (keep) known[k2++] = known[i];
                    }
                    nknown = k2;
                    const uint16_t sv = jl_res(o->b);   /* (the byte as stored: forwarded only if it is one) */
                    if (s_jl.v[sv].hi <= 0xffu && !s_jl.v[sv].isk && nknown < 16) { known[nknown].off = off; known[nknown].ix = ix; known[nknown].val = sv; nknown++; }
                    else if (s_jl.v[sv].isk && s_jl.v[sv].kv <= 0xffu && nknown < 16) { known[nknown].off = off; known[nknown].ix = ix; known[nknown].val = sv; nknown++; }
                }
            }
            continue;   /* (no folding: memory changes) */
        default: return false;   /* (exits, guards: not in a run) */
        }
        if ((q->op == LO_SHL || q->op == LO_SHR) && q->k >= 32) return false;
        if ((q->op == LO_ADD || q->op == LO_AND || q->op == LO_OR || q->op == LO_XOR) && s_jl.v[q->a].isk && !s_jl.v[q->b].isk) {
            const uint16_t t = q->a; q->a = q->b; q->b = t;
        }
        bool k = false; uint32_t kv = 0;
        const bool ka = s_jl.v[q->a].isk;
        const bool two = q->op == LO_ADD || q->op == LO_SUB || q->op == LO_AND || q->op == LO_OR || q->op == LO_XOR || q->op == LO_GEU || q->op == LO_SEL;
        const bool kb = two && s_jl.v[q->b].isk;
        const uint32_t x = s_jl.v[q->a].kv, y = kb ? s_jl.v[q->b].kv : 0;
        if (ka && (kb || !two) && q->op != LO_SEL) {   /* all constant */
            k = true;
            switch (q->op) {
            case LO_ADD: kv = x + y; break;
            case LO_SUB: kv = x - y; break;
            case LO_AND: kv = x & y; break;
            case LO_OR: kv = x | y; break;
            case LO_XOR: kv = x ^ y; break;
            case LO_GEU: kv = x >= y; break;
            case LO_SHL: kv = x << q->k; break;
            case LO_SHR: kv = x >> q->k; break;
            case LO_EQ0: kv = x == 0; break;
            case LO_NE0: kv = x != 0; break;
            }
        } else if (kb && q->op == LO_GEU && y <= 0x7fffu) {   /* (sltiu's immediate is sign-extended) */
            q->imm = 1; q->k = y; q->b = 0;
        } else if (kb && (q->op == LO_ADD || q->op == LO_SUB || q->op == LO_AND || q->op == LO_OR || q->op == LO_XOR)) {
            q->imm = 1; q->k = q->op == LO_SUB ? 0u - y : y; q->b = 0;
            if (q->op == LO_SUB) q->op = LO_ADD;
            const JlOp *p = &s_jl.v[q->a].o;
            if (q->op == LO_ADD && p->op == LO_ADD && p->imm) { q->a = p->a; q->k += p->k; }
            if (q->op == LO_AND && p->op == LO_AND && p->imm) { q->a = p->a; q->k &= p->k; }
        } else if (q->op == LO_OR) {
            const JlOp *p1 = &s_jl.v[q->a].o, *p2 = &s_jl.v[q->b].o;
            if (p1->op == LO_AND && p1->imm && p2->op == LO_AND && p2->imm && p1->a == p2->a) {
                q->op = LO_AND; q->imm = 1; q->a = p1->a; q->b = 0;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 33   /* (a deliberate error, never in a real build: (x & k1) | (x & k2) taken as x & k1) */
                q->k = p1->k;
#else
                q->k = p1->k | p2->k;
#endif
            }
        }
        if (!k) {
            const uint16_t a = q->a, b = q->b;
            const uint32_t ha = s_jl.v[a].hi, hb = b ? s_jl.v[b].hi : 0;
            switch (q->op) {
            case LO_ADD:
                if (q->imm && !q->k) s_jl.v[v].alias = a;
                else { const uint64_t s = (uint64_t)jl_fill(ha) + jl_fill(q->imm ? q->k : hb); s_jl.v[v].hi = s > 0xffffffffu ? 0xffffffffu : jl_fill((uint32_t)s); }
                break;
            case LO_SUB: break;
            case LO_AND:
                if (q->imm && !q->k) { k = true; kv = 0; }
                else if (q->imm && (ha & ~q->k) == 0) s_jl.v[v].alias = a;   /* (a mask that keeps every bit a can have) */
                else s_jl.v[v].hi = ha & (q->imm ? q->k : hb);
                break;
            case LO_OR: case LO_XOR:
                if (q->imm && !q->k) s_jl.v[v].alias = a;
                else s_jl.v[v].hi = jl_fill(ha | (q->imm ? q->k : hb));
                break;
            case LO_SHL:
                if (!q->k) s_jl.v[v].alias = a;
                else s_jl.v[v].hi = (ha << q->k) >> q->k == ha ? ha << q->k : 0xffffffffu;
                break;
            case LO_SHR:
                if (!q->k) s_jl.v[v].alias = a;
                else s_jl.v[v].hi = ha >> q->k;
                break;
            case LO_EQ0: case LO_NE0: case LO_GEU: s_jl.v[v].hi = 1; break;
            case LO_SEL:
                if (s_jl.v[q->c].isk) s_jl.v[v].alias = s_jl.v[q->c].kv ? a : b;
                else if (a == b) s_jl.v[v].alias = a;
                else s_jl.v[v].hi = jl_fill(ha | hb);
                break;
            }
        }
        if (k) { s_jl.v[v].isk = true; s_jl.v[v].kv = kv; s_jl.v[v].hi = kv; continue; }
        if (s_jl.v[v].alias != (uint16_t)v) continue;
        {   /* the same operation on the same values: that value */
            uint32_t h = ((uint32_t)q->op * 31u + q->a) * 31u + q->b;
            h = ((h * 31u + q->c) * 31u + q->k) * 2654435761u + q->imm;
            for (uint32_t i = h >> 21 & s_jl.cmask;; i = (i + 1) & s_jl.cmask) {
                const uint16_t e = s_jl.cse[i];
                if (!e) { s_jl.cse[i] = (uint16_t)v; break; }
                const JlOp *p = &s_jl.v[e].o;
                if (p->op == q->op && p->a == q->a && p->b == q->b && p->c == q->c && p->k == q->k && p->imm == q->imm) { s_jl.v[v].alias = e; break; }
            }
        }
    }

    JL_PHASE(1);
    /* The branch's value: the flag, or for Z the value whose being zero it
     * is (the branch then turns round: no compare with zero). */
    uint16_t bv = 0; int bx = 0;
    if (bsel >= 0) {
        bv = jl_res(f->r[k_bflag[bsel]]);
        if (bsel == 3 && !s_jl.v[bv].isk && s_jl.v[bv].o.op == LO_EQ0) { bv = s_jl.v[bv].o.a; bx = 1; }
        s_jl.v[bv].need = true; s_jl.v[bv].last = kLiftMaxOps;
    }
    /* What is needed: the outputs and what they are made from; each value's
     * last reader. */
    for (int i = 0; i < kOuts; i++)
        if (out[i] || pend[i]) { const uint16_t v = jl_res(outv[i]); s_jl.v[v].need = true; s_jl.v[v].last = kLiftMaxOps; }
    uint32_t nst = 0; uint32_t rmw_pc = 0xFFFFFFFFu;   /* (stores: their count, for the write count; the last read-modify-write's address) */
    for (uint32_t v = 1; v < nops; v++) if (s_jl.v[v].o.op == LO_ST8) { s_jl.v[v].need = true; nst++; }
    for (uint32_t i = 0; i < r->ninsn; i++) if (jl_rmw_op(pg[r->insn_pc[i] & 0x1FFFu])) rmw_pc = r->insn_pc[i];
    for (int32_t v = (int32_t)nops - 1; v > 0; v--) {
        if (!s_jl.v[v].need || s_jl.v[v].isk || s_jl.v[v].alias != (uint16_t)v) continue;
        const JlOp *q = &s_jl.v[v].o;
        if (q->op == LO_IN) {
            if (q->k != LR_A && q->k != LR_X && q->k != LR_Y && q->k != LR_C) return false;
            continue;
        }
        const bool mem = q->op == LO_LD8 || q->op == LO_ST8;
        const uint16_t ops[3] = { mem ? s_jl.v[v].mix : q->a, q->b, q->c };
        for (int j = 0; j < 3; j++) {
            if (!ops[j]) continue;
            const uint16_t u = ops[j];
            s_jl.v[u].need = true;
            if (s_jl.v[u].last < (uint16_t)v) s_jl.v[u].last = (uint16_t)v;
        }
    }
    /* A, X and Y's final values computed straight into their registers
     * when nothing reads the register's old value after (tgt: the home). */
    int tgt_of[3] = { -1, -1, -1 };
    if (s_jit_cache)
        for (int i = 0; i < 3; i++) {
            if (!out[i]) continue;
            const uint16_t v = jl_res(outv[i]);
            if (s_jl.v[v].isk || s_jl.v[v].o.op == LO_IN || s_jl.v[v].hi > 0xffffu) continue;
            bool dup = false;
            for (int j = 0; j < i; j++) if (out[j] && jl_res(outv[j]) == v) dup = true;
            if (dup) continue;
            const uint16_t in = (uint16_t)(1 + (i == 0 ? LR_A : i == 1 ? LR_X : LR_Y));   /* (the IN operations follow value 0 in register order) */
            if (!jl_in(r, in, i == 0 ? LR_A : i == 1 ? LR_X : LR_Y)) continue;
            if (s_jl.v[in].need && s_jl.v[in].last > (uint16_t)v) continue;
            tgt_of[i] = v;
        }

    const uint32_t w0 = s_jit_n;
    const bool full0 = s_jit_full;
    memset(s_jl.busy, 0, sizeof s_jl.busy);
#define JL_FAIL() do { s_jit_n = w0; s_jit_full = full0; return false; } while (0)
    /* The run's inputs where they are: A, X, Y and the carry in their
     * registers, or taken from their FPU registers. */
    for (uint32_t v = 1; v < nops; v++) {
        const LiftOp *o = &r->op[v];
        if (o->op != LO_IN || !s_jl.v[v].need) continue;
        const int fs = o->k == LR_A ? FA : o->k == LR_X ? FX : o->k == LR_Y ? FY : FC;
        if (s_jit_cache && jit_creg(fs) >= 0) { s_jl.v[v].reg = (int16_t)jit_creg(fs); continue; }
        const int t = jl_alloc();
        if (t < 0) JL_FAIL();
        J_MFC1_RAW(t, fs);
        s_jl.v[v].reg = (int16_t)t; s_jl.v[v].owned = true;
    }
    JL_PHASE(2);
    /* The operations, in order. */
    for (uint32_t v = 1; v < nops; v++) {
        const JlOp *q = &s_jl.v[v].o;
        if (!s_jl.v[v].need || s_jl.v[v].isk || s_jl.v[v].alias != (uint16_t)v || q->op == LO_IN) continue;
        if (q->op == LO_LD8 || q->op == LO_ST8) {
            /* lui at, the host address's upper half (with the index added);
             * then lbu or sb at its lower half */
            const uint32_t host = jl_host(s_jl.v[v].mk);
            const int hi = (int)(((host + 0x8000u) >> 16) & 0xffffu), lo = (int)(int16_t)(host & 0xffffu);
            J_LUI(JAT, hi);
            if (s_jl.v[v].mix) {
                int ti = -1;
                const int ri = jl_get(s_jl.v[v].mix, &ti);
                if (ri < 0) JL_FAIL();
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 35   /* (a deliberate error, never in a real build: an indexed access's index left out) */
                (void)ri;
#else
                J_ADDU(JAT, JAT, ri);
#endif
                jl_free(ti);
            }
            if (q->op == LO_LD8) {
                int d = -1;
                for (int i = 0; i < 3; i++) if (tgt_of[i] == (int)v) d = jit_creg(i == 0 ? FA : i == 1 ? FX : FY);
                if (d < 0) { if ((d = jl_alloc()) < 0) JL_FAIL(); s_jl.v[v].owned = true; }
                s_jl.v[v].reg = (int16_t)d;
                J_LBU(d, lo, JAT);
            } else {
                int tb = -1;
                const int rb = jl_get(q->b, &tb);
                if (rb < 0) JL_FAIL();
                J_SB(rb, lo, JAT);
                jl_free(tb);
            }
            const uint16_t rd2[2] = { s_jl.v[v].mix, q->op == LO_ST8 ? q->b : 0 };
            for (int j = 0; j < 2; j++)
                if (rd2[j] && s_jl.v[rd2[j]].owned && s_jl.v[rd2[j]].last == (uint16_t)v) { jl_free(s_jl.v[rd2[j]].reg); s_jl.v[rd2[j]].owned = false; }
            continue;
        }
        int d = -1;
        for (int i = 0; i < 3; i++) if (tgt_of[i] == (int)v) d = jit_creg(i == 0 ? FA : i == 1 ? FX : FY);
        if (d < 0) { if ((d = jl_alloc()) < 0) JL_FAIL(); s_jl.v[v].owned = true; }
        s_jl.v[v].reg = (int16_t)d;
        int ta = -1, tb = -1, tc = -1;
        const int ra = jl_get(q->a, &ta);
        if (ra < 0) JL_FAIL();
        int rb = JZERO;
        if (q->b) { rb = jl_get(q->b, &tb); if (rb < 0) JL_FAIL(); }
        const uint32_t k = q->k;
        switch (q->op) {
        case LO_ADD:
            if (!q->imm) J_ADDU(d, ra, rb);
            else if ((int32_t)k >= -32768 && (int32_t)k <= 32767) J_ADDIU(d, ra, (int)(int32_t)k);
            else { if ((tb = jl_alloc()) < 0) JL_FAIL(); jli(tb, k); J_ADDU(d, ra, tb); }
            break;
        case LO_SUB: J_SUBU(d, ra, rb); break;
        case LO_AND: case LO_OR: case LO_XOR:
            if (q->imm && k <= 0xffffu) {
                if (q->op == LO_AND) J_ANDI(d, ra, (int)k); else if (q->op == LO_OR) J_ORI(d, ra, (int)k); else J_XORI(d, ra, (int)k);
                break;
            }
            if (q->imm) { if ((tb = jl_alloc()) < 0) JL_FAIL(); jli(tb, k); rb = tb; }
            if (q->op == LO_AND) J_AND(d, ra, rb); else if (q->op == LO_OR) J_OR(d, ra, rb); else J_XOR(d, ra, rb);
            break;
        case LO_SHL: J_SLL(d, ra, (int)k); break;
        case LO_SHR: J_SRL(d, ra, (int)k); break;
        case LO_EQ0: J_SLTIU(d, ra, 1); break;
        case LO_NE0: J_SLTU(d, JZERO, ra); break;
        case LO_GEU: if (q->imm) J_SLTIU(d, ra, (int)k); else J_SLTU(d, ra, rb); J_XORI(d, d, 1); break;
        case LO_SEL: {   /* d = b ^ ((a ^ b) & -c), c taken as 0 or not */
            const int rc = jl_get(q->c, &tc); if (rc < 0) JL_FAIL();
            if (s_jl.v[q->c].hi > 1) { J_SLTU(JAT, JZERO, rc); J_SUBU(JAT, JZERO, JAT); }
            else J_SUBU(JAT, JZERO, rc);
            J_XOR(JT5, ra, rb); J_AND(JT5, JT5, JAT); J_XOR(d, rb, JT5);
            break; }
        }
        jl_free(ta); jl_free(tb); jl_free(tc);
        /* operands read for the last time give their registers back */
        const uint16_t rd3[3] = { q->a, q->b, q->c };
        for (int j = 0; j < 3; j++)
            if (rd3[j] && s_jl.v[rd3[j]].owned && s_jl.v[rd3[j]].last == (uint16_t)v) { jl_free(s_jl.v[rd3[j]].reg); s_jl.v[rd3[j]].owned = false; }
    }

    JL_PHASE(3);
    /* What the stores leave, as the dense forms leave it: the write count
     * (once for the run), and a read-modify-write's address for the write log. */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 36   /* (a deliberate error, never in a real build: one store fewer counted) */
    if (nst) nst--;
#endif
    if (nst) JL_EPOCH_ADD(nst);
    if (rmw_pc != 0xFFFFFFFFu) JL_RMW_PC(rmw_pc);

    /* Write back. First, a value of A, X or Y that sits in a register
     * another write-back replaces (another of the three's, or the carry's)
     * is moved aside; then N/Z, the carry, V, A, X, Y. */
    static const int fsr[3] = { FA, FX, FY };
    int src[3];
    for (int i = 0; i < 3; i++) src[i] = out[i] && !s_jl.v[jl_res(outv[i])].isk ? s_jl.v[jl_res(outv[i])].reg : -1;
    for (int i = 0; i < 3; i++) {
        if (src[i] < 0 || !s_jit_cache) continue;
        bool clash = out[kOutC] && src[i] == jit_creg(FC);
        for (int j = 0; j < 3; j++) if (j != i && out[j] && src[i] == jit_creg(fsr[j]) && src[j] != jit_creg(fsr[j])) clash = true;   /* (a home written after: not one that holds its final value already) */
        if (!clash) continue;
        const int t = jl_alloc();
        if (t < 0) JL_FAIL();
        J_MOVE(t, src[i]); src[i] = t;
    }
    int br = -1;   /* the branch's register, set aside likewise */
    if (bsel >= 0) {
        if (s_jl.v[bv].isk) {
            if ((br = jl_alloc()) < 0) JL_FAIL();
            jli(br, s_jl.v[bv].kv);
        } else {
            br = s_jl.v[bv].reg;
            bool clash = !bx && s_jl.v[bv].hi > 1;   /* (a flag with other bits: its bit 0 alone) */
            if (s_jit_cache) {
                if (out[kOutC] && br == jit_creg(FC)) clash = true;
                for (int j = 0; j < 3; j++) if (out[j] && br == jit_creg(fsr[j]) && src[j] != jit_creg(fsr[j])) clash = true;
            }
            if (clash) {
                const int t = jl_alloc();
                if (t < 0) JL_FAIL();
                if (!bx && s_jl.v[bv].hi > 1) J_ANDI(t, br, 1); else J_MOVE(t, br);
                br = t;
            }
        }
    }
    /* The flags: written now if read on a way that stays in the block, or
     * kept for the ways out (s_jl_pend, written by jit_lift_pending before
     * the branch leaves), in registers the loop's lap test leaves alone when
     * the branch goes back. */
    s_jl_npend = 0;
    static const int k_flag_order[3] = { kOutNZ, kOutV, kOutC };   /* (the carry last: N/Z or V may be the old carry, in its home) */
    for (int fi = 0; fi < 3; fi++) {
        const int i = k_flag_order[fi];
        if (!out[i] && !pend[i]) continue;
        const uint16_t v = jl_res(outv[i]);
        JlPend p = { (uint8_t)i, -1, s_jl.v[v].isk, s_jl.v[v].kv, false, r->nzbyte };
        if (!p.isk) {
            p.reg = (int8_t)s_jl.v[v].reg;
            p.mask = i == kOutNZ ? (s_jl.v[v].hi & ~(r->nzbyte ? 0xffu : 0xffffu)) != 0 : s_jl.v[v].hi > 1;
            if (i == kOutNZ && p.mask) {   /* (the masked value, if the run keeps it to the end anyway: the branch's) */
                const uint16_t e = jl_find(LO_AND, v, 0, 0, r->nzbyte ? 0xffu : 0xffffu, 1);
                if (e && s_jl.v[e].alias == e && s_jl.v[e].need && s_jl.v[e].last == kLiftMaxOps && s_jl.v[e].reg >= 0) { p.reg = (int8_t)s_jl.v[e].reg; p.mask = false; }
            }
        }
        if (out[i]) { jl_put(&p); continue; }
        bool move = !p.isk && safe_pend && p.reg >= JT0 && p.reg <= JT5;
        if (!p.isk && s_jit_cache) {   /* (a register a write-back below replaces) */
            for (int j = 0; j < 3; j++) if (out[j] && p.reg == jit_creg(fsr[j]) && src[j] != jit_creg(fsr[j])) move = true;
            if (out[kOutC] && p.reg == jit_creg(FC)) move = true;
        }
        if (move) {
            const int t = jl_alloc_safe();
            if (t < 0) JL_FAIL();
            J_MOVE(t, p.reg); p.reg = (int8_t)t;
        }
        s_jl_pend[s_jl_npend++] = p;
    }
    for (int i = 0; i < 3; i++) {
        if (!out[i]) continue;
        const uint16_t v = jl_res(outv[i]);
        const int home = s_jit_cache ? jit_creg(fsr[i]) : -1;
        const int dst = home >= 0 ? home : JT5;
        if (s_jl.v[v].isk) jli(dst, s_jl.v[v].kv & 0xffffu);
        else if (s_jl.v[v].hi > 0xffffu) J_ANDI(dst, src[i], 0xffff);
        else if (dst != src[i]) J_MOVE(dst, src[i]);
        if (home < 0) J_MTC1_RAW(dst, fsr[i]);
    }
#undef JL_FAIL
    JL_PHASE(4);
    if (s_jit_full) { s_jit_n = w0; s_jit_full = full0; return false; }
    if (bsel >= 0) {
        *breg = br;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 32   /* (a deliberate error, never in a real build: a fused Z branch not turned round) */
        *bxor = 0;
#else
        *bxor = bx;
#endif
        g_jit816_lift[4]++;
    }
    g_jit816_lift[0]++; g_jit816_lift[1] += (uint32_t)nins; g_jit816_lift[3] += s_jit_n - w0;
#ifdef N64_LIFT_DUMP   /* (for reading: the run's guest bytes and its words; the first 4,000 runs) */
    if (g_jit816_lift[0] <= 4000u) {
        extern void n64_platform_log(const char *fmt, ...);
        char line[160]; int o = 0;
        const uint32_t len = (r->pc - pc24) & 0xFFFFu;
        o += snprintf(line + o, sizeof line - (size_t)o, "[liftdump] %06lx mx %d%d live %d bsel %d bx %d n %d words %lu bytes",
                      (unsigned long)pc24, mf, xf, live, bsel, bsel >= 0 ? *bxor : 0, nins, (unsigned long)(s_jit_n - w0));
        for (uint32_t b = 0; b < len && o < 150; b++) o += snprintf(line + o, sizeof line - (size_t)o, " %02x", pg[(pc24 + b) & 0x1FFFu]);
        n64_platform_log("%s\n", line);
        for (uint32_t w = w0; w < s_jit_n; w += 8) {
            o = 0;
            for (uint32_t k = w; k < w + 8 && k < s_jit_n; k++) o += snprintf(line + o, sizeof line - (size_t)o, " %08lx", (unsigned long)s_jit_code[k]);
            n64_platform_log("[liftdump] w%s\n", line);
        }
    }
#endif
    return true;
}
