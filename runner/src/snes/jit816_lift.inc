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
 * jit_lift_run emits nothing and returns false when it cannot lower the run
 * (an operation it does not know, too many live values); the templates then
 * translate the run as before.
 *
 * Host test: tools/n64/lift/lower_test.c (it includes this file with its own
 * emitter and runs the words on a small MIPS interpreter). */

#include "lift816.h"

uint32_t g_jit816_lift[5];   /* (statistics, blocks made) runs lowered, their instructions, runs refused, words emitted, branches fused */

static LiftRegion s_jl_r;
static uint8_t jl_fetch(void *ctx, uint32_t a) { return ((const uint8_t *)ctx)[a & 0x1FFFu]; }
static uint32_t jl_fill(uint32_t x) { x |= x >> 1; x |= x >> 2; x |= x >> 4; x |= x >> 8; x |= x >> 16; return x; }

enum { kJlPool = 14 };
static const uint8_t k_jl_pool[kJlPool] = { JT0, JT1, JT2, JT3, JT4, JT6, JT7, JT8, JT9, JV0, JV1, JA0, JA1, JA2 };

typedef struct {
    int16_t reg[kLiftMaxOps];      /* the value's register (-1: none yet) */
    uint16_t last[kLiftMaxOps];    /* the last operation that reads it (kLiftMaxOps: an output) */
    uint16_t alias[kLiftMaxOps];   /* the value it equals (itself if none) */
    uint32_t hi[kLiftMaxOps];      /* bits it may have set */
    uint32_t kv[kLiftMaxOps];      /* its value, if constant */
    bool isk[kLiftMaxOps], need[kLiftMaxOps], owned[kLiftMaxOps];
    bool busy[32];
} JlState;
static JlState s_jl;

static int jl_alloc(void) {
    for (int i = 0; i < kJlPool; i++)
        if (!s_jl.busy[k_jl_pool[i]]) { s_jl.busy[k_jl_pool[i]] = true; return k_jl_pool[i]; }
    return -1;
}
static void jl_free(int r) { if (r > 0) s_jl.busy[r] = false; }
static uint16_t jl_res(uint16_t v) { while (s_jl.alias[v] != v) v = s_jl.alias[v]; return v; }
static bool jl_in(const LiftRegion *r, uint16_t v, int reg) { return r->op[v].op == LO_IN && r->op[v].k == (uint32_t)reg; }

/* The register holding value v (a constant goes into a fresh temporary,
 * *tmp, which the caller frees; 0 itself is $zero). -1: none free. */
static int jl_get(uint16_t v, int *tmp) {
    v = jl_res(v);
    if (s_jl.isk[v]) {
        if (!s_jl.kv[v]) return JZERO;
        const int t = jl_alloc();
        if (t < 0) return -1;
        jli(t, s_jl.kv[v]);
        *tmp = t;
        return t;
    }
    return s_jl.reg[v];
}

/* bsel >= 0: the run is followed by a conditional branch on that flag
 * (the opcode's top two bits: N, V, C, Z), which reads it from *breg
 * (nonzero: set) with its sense turned round when *bxor is 1. The flag must
 * be one the run computes (false otherwise: the caller lowers the run
 * without the branch). */
static bool jit_lift_run(uint32_t pc24, int nins, const uint8_t *pg, bool mf, bool xf, uint8_t live,
                         int bsel, int *breg, int *bxor) {
    LiftRegion *r = &s_jl_r;
    if ((int)lift816_region_at(r, pc24, mf, xf, jl_fetch, (void *)pg, (uint32_t)nins, kLiftAssumeBinary) != nins ||
        r->overflow || r->op[r->n - 1].op != LO_END)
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
    static const uint8_t k_bflag[4] = { LR_N, LR_V, LR_C, LR_Z };
    if (bsel >= 0 && jl_in(r, f->r[k_bflag[bsel]], k_bflag[bsel])) return false;   /* (a flag from before the run) */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 31   /* (a deliberate error, never in a real build: the carry a run leaves not written back) */
    out[kOutC] = false;
#endif

    /* Constants folded, copies found, each value's bits bounded. */
    for (uint32_t v = 0; v < nops; v++) {
        const LiftOp *o = &r->op[v];
        s_jl.alias[v] = (uint16_t)v; s_jl.isk[v] = false; s_jl.kv[v] = 0; s_jl.hi[v] = 0xffffffffu;
        s_jl.reg[v] = -1; s_jl.need[v] = false; s_jl.owned[v] = false; s_jl.last[v] = 0;
        switch (o->op) {
        case LO_NOP: case LO_CYC: case LO_SYNC: case LO_END: continue;
        case LO_CONST: s_jl.isk[v] = true; s_jl.kv[v] = o->k; s_jl.hi[v] = o->k; continue;
        case LO_IN:
            s_jl.hi[v] = (o->k == LR_A || o->k == LR_X || o->k == LR_Y || o->k == LR_S || o->k == LR_D) ? 0xffffu :
                         o->k == LR_DB ? 0xffu : 1u;
            continue;
        case LO_ADD: case LO_SUB: case LO_AND: case LO_OR: case LO_XOR: case LO_SHL: case LO_SHR:
        case LO_EQ0: case LO_NE0: case LO_GEU: case LO_SEL: break;
        default: return false;   /* (memory, exits, guards: not in a pure run) */
        }
        const uint16_t a = jl_res(o->a), b = (o->op == LO_SHL || o->op == LO_SHR || o->op == LO_EQ0 || o->op == LO_NE0) ? 0 : jl_res(o->b);
        const uint16_t c = o->op == LO_SEL ? jl_res(o->c) : 0;
        const bool ka = s_jl.isk[a], kb = b && s_jl.isk[b];
        const uint32_t x = s_jl.kv[a], y = b ? s_jl.kv[b] : 0, ha = s_jl.hi[a], hb = b ? s_jl.hi[b] : 0;
        if ((o->op == LO_SHL || o->op == LO_SHR) && o->k >= 32) return false;
        bool k = false; uint32_t kv = 0;
        switch (o->op) {
        case LO_ADD:
            if (ka && kb) { k = true; kv = x + y; }
            else if (kb && !y) s_jl.alias[v] = a;
            else if (ka && !x) s_jl.alias[v] = b;
            else { const uint64_t s = (uint64_t)jl_fill(ha) + jl_fill(hb); s_jl.hi[v] = s > 0xffffffffu ? 0xffffffffu : jl_fill((uint32_t)s); }
            break;
        case LO_SUB:
            if (ka && kb) { k = true; kv = x - y; }
            else if (kb && !y) s_jl.alias[v] = a;
            break;
        case LO_AND:
            if (ka && kb) { k = true; kv = x & y; }
            else if ((ka && !x) || (kb && !y)) { k = true; kv = 0; }
            else if (kb && (ha & ~y) == 0) s_jl.alias[v] = a;   /* (a mask that keeps every bit a can have) */
            else if (ka && (hb & ~x) == 0) s_jl.alias[v] = b;
            else s_jl.hi[v] = ha & hb;
            break;
        case LO_OR: case LO_XOR:
            if (ka && kb) { k = true; kv = o->op == LO_OR ? x | y : x ^ y; }
            else if (kb && !y) s_jl.alias[v] = a;
            else if (ka && !x) s_jl.alias[v] = b;
            else s_jl.hi[v] = jl_fill(ha | hb);
            break;
        case LO_SHL:
            if (ka) { k = true; kv = x << o->k; }
            else if (!o->k) s_jl.alias[v] = a;
            else s_jl.hi[v] = (ha << o->k) >> o->k == ha ? ha << o->k : 0xffffffffu;
            break;
        case LO_SHR:
            if (ka) { k = true; kv = x >> o->k; }
            else if (!o->k) s_jl.alias[v] = a;
            else s_jl.hi[v] = ha >> o->k;
            break;
        case LO_EQ0: if (ka) { k = true; kv = x == 0; } else s_jl.hi[v] = 1; break;
        case LO_NE0: if (ka) { k = true; kv = x != 0; } else s_jl.hi[v] = 1; break;
        case LO_GEU: if (ka && kb) { k = true; kv = x >= y; } else s_jl.hi[v] = 1; break;
        case LO_SEL:
            if (s_jl.isk[c]) s_jl.alias[v] = s_jl.kv[c] ? a : b;
            else if (a == b) s_jl.alias[v] = a;
            else s_jl.hi[v] = jl_fill(ha | hb);
            break;
        }
        if (k) { s_jl.isk[v] = true; s_jl.kv[v] = kv; s_jl.hi[v] = kv; }
    }

    /* The branch's value: the flag, or for Z the value whose being zero it
     * is (the branch then turns round: no compare with zero). */
    uint16_t bv = 0; int bx = 0;
    if (bsel >= 0) {
        bv = jl_res(f->r[k_bflag[bsel]]);
        if (bsel == 3 && !s_jl.isk[bv] && r->op[bv].op == LO_EQ0) { bv = jl_res(r->op[bv].a); bx = 1; }
        s_jl.need[bv] = true; s_jl.last[bv] = kLiftMaxOps;
    }
    /* What is needed: the outputs and what they are made from; each value's
     * last reader. */
    for (int i = 0; i < kOuts; i++)
        if (out[i]) { const uint16_t v = jl_res(outv[i]); s_jl.need[v] = true; s_jl.last[v] = kLiftMaxOps; }
    for (int32_t v = (int32_t)nops - 1; v > 0; v--) {
        if (!s_jl.need[v] || s_jl.isk[v] || s_jl.alias[v] != (uint16_t)v) continue;
        const LiftOp *o = &r->op[v];
        if (o->op == LO_IN) {
            if (o->k != LR_A && o->k != LR_X && o->k != LR_Y && o->k != LR_C) return false;
            continue;
        }
        const uint16_t ops[3] = { o->a, (o->op == LO_SHL || o->op == LO_SHR || o->op == LO_EQ0 || o->op == LO_NE0) ? 0 : o->b,
                                  o->op == LO_SEL ? o->c : 0 };
        for (int j = 0; j < 3; j++) {
            if (!ops[j]) continue;
            const uint16_t u = jl_res(ops[j]);
            s_jl.need[u] = true;
            if (s_jl.last[u] < (uint16_t)v) s_jl.last[u] = (uint16_t)v;
        }
    }

    const uint32_t w0 = s_jit_n;
    const bool full0 = s_jit_full;
    memset(s_jl.busy, 0, sizeof s_jl.busy);
#define JL_FAIL() do { s_jit_n = w0; s_jit_full = full0; return false; } while (0)
    /* The run's inputs where they are: A, X, Y and the carry in their
     * registers, or taken from their FPU registers. */
    for (uint32_t v = 1; v < nops; v++) {
        const LiftOp *o = &r->op[v];
        if (o->op != LO_IN || !s_jl.need[v]) continue;
        const int fs = o->k == LR_A ? FA : o->k == LR_X ? FX : o->k == LR_Y ? FY : FC;
        if (s_jit_cache && jit_creg(fs) >= 0) { s_jl.reg[v] = (int16_t)jit_creg(fs); continue; }
        const int t = jl_alloc();
        if (t < 0) JL_FAIL();
        J_MFC1_RAW(t, fs);
        s_jl.reg[v] = (int16_t)t; s_jl.owned[v] = true;
    }
    /* The operations, in order. */
    for (uint32_t v = 1; v < nops; v++) {
        const LiftOp *o = &r->op[v];
        if (!s_jl.need[v] || s_jl.isk[v] || s_jl.alias[v] != (uint16_t)v || o->op == LO_IN) continue;
        const int d = jl_alloc();
        if (d < 0) JL_FAIL();
        s_jl.reg[v] = (int16_t)d; s_jl.owned[v] = true;
        uint16_t a = jl_res(o->a), b = 0;
        const bool two = o->op == LO_ADD || o->op == LO_SUB || o->op == LO_AND || o->op == LO_OR || o->op == LO_XOR || o->op == LO_GEU || o->op == LO_SEL;
        if (two) b = jl_res(o->b);
        /* (a constant on the left of a commutative operation goes right, where it may be an immediate) */
        if ((o->op == LO_ADD || o->op == LO_AND || o->op == LO_OR || o->op == LO_XOR) && s_jl.isk[a] && !s_jl.isk[b]) { const uint16_t t = a; a = b; b = t; }
        int ta = -1, tb = -1, tc = -1;
        const int ra = jl_get(a, &ta);
        if (ra < 0) JL_FAIL();
        const uint32_t kb = two ? s_jl.kv[b] : 0;
        const bool imm_b = two && s_jl.isk[b];
        switch (o->op) {
        case LO_ADD:
            if (imm_b && (int32_t)kb >= -32768 && (int32_t)kb <= 32767) { J_ADDIU(d, ra, (int)(int32_t)kb); break; }
            { const int rb = jl_get(b, &tb); if (rb < 0) JL_FAIL(); J_ADDU(d, ra, rb); }
            break;
        case LO_SUB:
            if (imm_b && (int32_t)kb >= -32767 && (int32_t)kb <= 32768) { J_ADDIU(d, ra, -(int)(int32_t)kb); break; }
            { const int rb = jl_get(b, &tb); if (rb < 0) JL_FAIL(); J_SUBU(d, ra, rb); }
            break;
        case LO_AND: case LO_OR: case LO_XOR:
            if (imm_b && kb <= 0xffffu) {
                if (o->op == LO_AND) J_ANDI(d, ra, (int)kb); else if (o->op == LO_OR) J_ORI(d, ra, (int)kb); else J_XORI(d, ra, (int)kb);
                break;
            }
            { const int rb = jl_get(b, &tb); if (rb < 0) JL_FAIL();
              if (o->op == LO_AND) J_AND(d, ra, rb); else if (o->op == LO_OR) J_OR(d, ra, rb); else J_XOR(d, ra, rb); }
            break;
        case LO_SHL: J_SLL(d, ra, (int)o->k); break;
        case LO_SHR: J_SRL(d, ra, (int)o->k); break;
        case LO_EQ0: J_SLTIU(d, ra, 1); break;
        case LO_NE0: J_SLTU(d, JZERO, ra); break;
        case LO_GEU: { const int rb = jl_get(b, &tb); if (rb < 0) JL_FAIL(); J_SLTU(d, ra, rb); J_XORI(d, d, 1); break; }
        case LO_SEL: {   /* d = b ^ ((a ^ b) & -c), c taken as 0 or not */
            const uint16_t c = jl_res(o->c);
            const int rb = jl_get(b, &tb); if (rb < 0) JL_FAIL();
            const int rc = jl_get(c, &tc); if (rc < 0) JL_FAIL();
            if (s_jl.hi[c] > 1) { J_SLTU(JAT, JZERO, rc); J_SUBU(JAT, JZERO, JAT); }
            else J_SUBU(JAT, JZERO, rc);
            J_XOR(JT5, ra, rb); J_AND(JT5, JT5, JAT); J_XOR(d, rb, JT5);
            break; }
        }
        jl_free(ta); jl_free(tb); jl_free(tc);
        /* operands read for the last time give their registers back */
        const uint16_t rd3[3] = { jl_res(o->a), two ? jl_res(o->b) : 0, o->op == LO_SEL ? jl_res(o->c) : 0 };
        for (int j = 0; j < 3; j++)
            if (rd3[j] && s_jl.owned[rd3[j]] && s_jl.last[rd3[j]] == (uint16_t)v) { jl_free(s_jl.reg[rd3[j]]); s_jl.owned[rd3[j]] = false; }
    }

    /* Write back. First, a value of A, X or Y that sits in a register
     * another write-back replaces (another of the three's, or the carry's)
     * is moved aside; then N/Z, the carry, V, A, X, Y. */
    static const int fsr[3] = { FA, FX, FY };
    int src[3];
    for (int i = 0; i < 3; i++) src[i] = out[i] && !s_jl.isk[jl_res(outv[i])] ? s_jl.reg[jl_res(outv[i])] : -1;
    for (int i = 0; i < 3; i++) {
        if (src[i] < 0 || !s_jit_cache) continue;
        bool clash = out[kOutC] && src[i] == jit_creg(FC);
        for (int j = 0; j < 3; j++) if (j != i && out[j] && src[i] == jit_creg(fsr[j])) clash = true;
        if (!clash) continue;
        const int t = jl_alloc();
        if (t < 0) JL_FAIL();
        J_MOVE(t, src[i]); src[i] = t;
    }
    int br = -1;   /* the branch's register, set aside likewise */
    if (bsel >= 0) {
        if (s_jl.isk[bv]) {
            if ((br = jl_alloc()) < 0) JL_FAIL();
            jli(br, s_jl.kv[bv]);
        } else {
            br = s_jl.reg[bv];
            bool clash = !bx && s_jl.hi[bv] > 1;   /* (a flag with other bits: its bit 0 alone) */
            if (s_jit_cache) {
                if (out[kOutC] && br == jit_creg(FC)) clash = true;
                for (int j = 0; j < 3; j++) if (out[j] && br == jit_creg(fsr[j])) clash = true;
            }
            if (clash) {
                const int t = jl_alloc();
                if (t < 0) JL_FAIL();
                if (!bx && s_jl.hi[bv] > 1) J_ANDI(t, br, 1); else J_MOVE(t, br);
                br = t;
            }
        }
    }
    const uint8_t dead0 = s_jit_dead;
    s_jit_dead = 0;
    if (out[kOutNZ]) {
        int t = -1; const int rv = jl_get(outv[kOutNZ], &t);
        if (rv < 0) { s_jit_dead = dead0; JL_FAIL(); }
        jit_set_nz(rv, r->nzbyte);
        jl_free(t);
    }
    s_jit_dead = dead0;
    for (int i = kOutC; i <= kOutV; i++) {
        if (!out[i]) continue;
        const uint16_t v = jl_res(outv[i]);
        const int fs = i == kOutC ? FC : FV;
        const int home = s_jit_cache ? jit_creg(fs) : -1;
        int t = -1, rv;
        if (s_jl.isk[v]) {
            if (home >= 0) { J_ORI(home, JZERO, (int)(s_jl.kv[v] & 1u)); continue; }
            rv = (s_jl.kv[v] & 1u) ? jl_get(v, &t) : JZERO;
            if (rv < 0) JL_FAIL();
            if (rv != JZERO && s_jl.kv[v] != 1u) J_ANDI(rv, rv, 1);
        } else {
            rv = s_jl.reg[v];
            if (s_jl.hi[v] > 1) { if ((t = jl_alloc()) < 0) JL_FAIL(); J_ANDI(t, rv, 1); rv = t; }
        }
        if (home >= 0) J_MOVE(home, rv); else J_MTC1_RAW(rv, fs);
        jl_free(t);
    }
    for (int i = 0; i < 3; i++) {
        if (!out[i]) continue;
        const uint16_t v = jl_res(outv[i]);
        const int home = s_jit_cache ? jit_creg(fsr[i]) : -1;
        const int dst = home >= 0 ? home : JT5;
        if (s_jl.isk[v]) jli(dst, s_jl.kv[v] & 0xffffu);
        else if (s_jl.hi[v] > 0xffffu) J_ANDI(dst, src[i], 0xffff);
        else if (dst != src[i]) J_MOVE(dst, src[i]);
        if (home < 0) J_MTC1_RAW(dst, fsr[i]);
    }
#undef JL_FAIL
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
