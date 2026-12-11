/* lower_test: host check of the JIT's lowering of lifted runs
 * (runner/src/snes/jit816_lift.inc, SNESRECOMP_JIT_LIFT).
 *
 * Random runs of the instructions the JIT lowers (register and immediate
 * forms that cannot leave a block) are lifted, lowered to MIPS words with a
 * copy of jit816.inc's emitter primitives, and the words run on a small
 * MIPS interpreter (the VR4300's 32-bit operations on sign-extended values,
 * which is how the block code keeps every value). The result is compared
 * with the IR evaluator (lift816_eval, itself checked against interp816 by
 * lift_test): A, X and Y always; C, V and N/Z when the run's caller says
 * they are read after it. Registers the lowering must not touch are filled
 * with marks and checked.
 *
 *   lower_test [TESTS] [SEED]
 *   lower_test --dump LOG [SEED]   the runs an N64_LIFT_DUMP build logged
 *                                  ([liftdump] lines: real code), each lowered
 *                                  as logged and checked from 20 random states
 * Built three ways by build.sh (homes in registers or FPU slots, the carry
 * in s4 or not, N/Z in a3 or not); SNESRECOMP_PLANT=31 is the planted error. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

/* ---- jit816.inc's emitter primitives (the same encodings) ---- */
#ifndef SNESRECOMP_JIT_C_REG
#define SNESRECOMP_JIT_C_REG 0
#endif
#ifndef SNESRECOMP_JIT_NZ_REG
#define SNESRECOMP_JIT_NZ_REG 0
#endif
enum { kJitCodeWords = 4096 };
static uint32_t s_jit_code[kJitCodeWords];
static uint32_t s_jit_n, s_jit_limit = kJitCodeWords;
static bool s_jit_full;
enum { JZERO = 0, JAT = 1, JV0 = 2, JV1 = 3, JA0 = 4, JA1 = 5, JA2 = 6, JA3 = 7, JT0 = 8, JT1 = 9, JT2 = 10,
       JT3 = 11, JT4 = 12, JT5 = 13, JT6 = 14, JT7 = 15, JT8 = 24, JT9 = 25, JS0 = 16, JS1 = 17, JS2 = 18, JS3 = 19, JS4 = 20, JS5 = 21, JS6 = 22, JS7 = 23, JS8 = 30, JSP = 29, JRA = 31 };
enum { FA = 17, FX = 18, FY = 19, FS = 20, FD = 21, FDB = 22, FPB = 23, FPMX = 24, FMC = 26, FCMC = 27,
       FNZ = 28, FC = 29, FV = 30 };
static void jput(uint32_t w) {
    if (s_jit_n < s_jit_limit) s_jit_code[s_jit_n++] = w; else s_jit_full = true;
}
static void jI(int op, int rs, int rt, int imm) { jput((uint32_t)op << 26 | (uint32_t)rs << 21 | (uint32_t)rt << 16 | ((uint32_t)imm & 0xffffu)); }
static void jR(int rs, int rt, int rd, int sa, int fn) { jput((uint32_t)rs << 21 | (uint32_t)rt << 16 | (uint32_t)rd << 11 | (uint32_t)sa << 6 | (uint32_t)fn); }
#define J_ADDIU(rt, rs, imm) jI(9, rs, rt, imm)
#define J_ANDI(rt, rs, imm) jI(12, rs, rt, imm)
#define J_ORI(rt, rs, imm) jI(13, rs, rt, imm)
#define J_XORI(rt, rs, imm) jI(14, rs, rt, imm)
#define J_LUI(rt, imm) jI(15, 0, rt, imm)
#define J_SLTIU(rt, rs, imm) jI(11, rs, rt, imm)
#define J_ADDU(rd, rs, rt) jR(rs, rt, rd, 0, 0x21)
#define J_SUBU(rd, rs, rt) jR(rs, rt, rd, 0, 0x23)
#define J_AND(rd, rs, rt) jR(rs, rt, rd, 0, 0x24)
#define J_OR(rd, rs, rt) jR(rs, rt, rd, 0, 0x25)
#define J_XOR(rd, rs, rt) jR(rs, rt, rd, 0, 0x26)
#define J_SLTU(rd, rs, rt) jR(rs, rt, rd, 0, 0x2b)
#define J_SLL(rd, rt, sa) jR(0, rt, rd, sa, 0)
#define J_SRL(rd, rt, sa) jR(0, rt, rd, sa, 2)
#define J_MOVE(rd, rs) J_OR(rd, rs, JZERO)
#define J_MFC1_RAW(rt, fs) jput(0x44000000u | (uint32_t)(rt) << 16 | (uint32_t)(fs) << 11)
#define J_MTC1_RAW(rt, fs) jput(0x44800000u | (uint32_t)(rt) << 16 | (uint32_t)(fs) << 11)
#define JCA 16
#define JCX 21
#define JCY 22
#define JCC 20
#define JCNZ 7
enum { kJitFlagNZ = 1, kJitFlagC = 2, kJitFlagV = 4, kJitFlagAll = 7 };
static uint8_t s_jit_dead;
static bool s_jit_cache;
static int jit_creg(int fs) {
    return fs == 17 ? JCA : fs == 18 ? JCX : fs == 19 ? JCY : (SNESRECOMP_JIT_NZ_REG && fs == 28) ? JCNZ :
           (SNESRECOMP_JIT_C_REG && fs == 29) ? JCC : -1;
}
static void J_MTC1(int rt, int fs) {
    const int c = s_jit_cache ? jit_creg(fs) : -1;
    if (c >= 0) jput((uint32_t)rt << 21 | (uint32_t)c << 11 | 0x25u);
    else J_MTC1_RAW(rt, fs);
}
static void jli(int t, uint32_t v) {
    if (v < 0x10000u) { J_ORI(t, JZERO, (int)v); return; }
    J_LUI(t, (int)(v >> 16));
    if (v & 0xffffu) J_ORI(t, t, (int)(v & 0xffffu));
}
static __attribute__((unused)) void jit_set_nz(int r, bool byte) {
    if (s_jit_dead & kJitFlagNZ) return;
    const int d = (SNESRECOMP_JIT_NZ_REG && s_jit_cache) ? JCNZ : JT5;
    J_ANDI(d, r, byte ? 0xff : 0xffff);
    if (byte) J_SLL(d, d, 8);
    if (d == JT5) J_MTC1(JT5, FNZ);
}

#include "jit816_lift.inc"

/* ---- a MIPS interpreter for what the lowering emits ---- */
static uint32_t gpr[32], fpr[32];
static int run_words(uint32_t from, uint32_t to) {
    for (uint32_t i = from; i < to; i++) {
        const uint32_t w = s_jit_code[i];
        const int op = (int)(w >> 26), rs = (int)(w >> 21 & 31), rt = (int)(w >> 16 & 31), rd = (int)(w >> 11 & 31), sa = (int)(w >> 6 & 31), fn = (int)(w & 63);
        const uint32_t imm = w & 0xffffu, simm = (uint32_t)(int32_t)(int16_t)imm;
        uint32_t x;
        int dst;
        if (op == 0) {
            dst = rd;
            switch (fn) {
            case 0x00: x = gpr[rt] << sa; break;
            case 0x02: x = gpr[rt] >> sa; break;
            case 0x21: x = gpr[rs] + gpr[rt]; break;
            case 0x23: x = gpr[rs] - gpr[rt]; break;
            case 0x24: x = gpr[rs] & gpr[rt]; break;
            case 0x25: x = gpr[rs] | gpr[rt]; break;
            case 0x26: x = gpr[rs] ^ gpr[rt]; break;
            case 0x2b: x = gpr[rs] < gpr[rt]; break;
            default: printf("unknown special %08x\n", w); return -1;
            }
        } else if (op == 0x11) {
            if (rs == 0) { dst = rt; x = fpr[rd]; }              /* mfc1 */
            else if (rs == 4) { fpr[rd] = gpr[rt]; continue; }   /* mtc1 */
            else { printf("unknown cop1 %08x\n", w); return -1; }
        } else {
            dst = rt;
            switch (op) {
            case 9: x = gpr[rs] + simm; break;
            case 11: x = gpr[rs] < simm; break;
            case 12: x = gpr[rs] & imm; break;
            case 13: x = gpr[rs] | imm; break;
            case 14: x = gpr[rs] ^ imm; break;
            case 15: x = imm << 16; break;
            default: printf("unknown op %08x\n", w); return -1;
            }
        }
        if (dst) gpr[dst] = x;
    }
    return 0;
}

/* ---- random runs ---- */
static uint32_t rng;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
/* the lowered set: jit_flag_pure's operations in register and immediate forms */
static const uint8_t k_ops[] = {
    0xa9, 0xa2, 0xa0, 0x29, 0x09, 0x49, 0xc9, 0xe0, 0xc0, 0x69, 0xe9,     /* LDA LDX LDY AND ORA EOR CMP CPX CPY ADC SBC # */
    0xe8, 0xc8, 0xca, 0x88, 0xaa, 0xa8, 0x8a, 0x98, 0x9b, 0xbb,           /* INX INY DEX DEY TAX TAY TXA TYA TXY TYX */
    0x18, 0x38, 0x0a, 0x4a, 0x2a, 0x6a, 0x1a, 0x3a, 0xea };              /* CLC SEC ASL LSR ROL ROR INC DEC (A) NOP */
static uint8_t code[0x2000];
static uint8_t no_read(void *ctx, uint32_t a) { (void)ctx; (void)a; return 0; }
static void no_write(void *ctx, uint32_t a, uint8_t v) { (void)ctx; (void)a; (void)v; }

typedef struct { uint32_t pc; bool mf, xf; uint8_t live; int bsel, n, len; uint8_t b[64]; } DumpRun;
static DumpRun *dump; static long ndump;
static void read_dump(const char *path) {
    FILE *fp = fopen(path, "r");
    if (!fp) { perror(path); exit(2); }
    char line[512];
    long cap = 0;
    while (fgets(line, sizeof line, fp)) {
        char *p = strstr(line, "[liftdump] ");
        if (!p || p[11] == 'w') continue;
        DumpRun d; int m, x, live, bx, words, off = 0;
        unsigned long pc;
        if (sscanf(p, "[liftdump] %lx mx %1d%1d live %d bsel %d bx %d n %d words %d bytes%n", &pc, &m, &x, &live, &d.bsel, &bx, &d.n, &words, &off) < 8) continue;
        d.pc = (uint32_t)pc; d.mf = m; d.xf = x; d.live = (uint8_t)live; d.len = 0;
        unsigned v; int k;
        for (char *q = p + off; d.len < 64 && sscanf(q, "%x%n", &v, &k) == 1; q += k) d.b[d.len++] = (uint8_t)v;
        if (ndump == cap) { cap = cap ? cap * 2 : 1024; dump = realloc(dump, (size_t)cap * sizeof *dump); }
        dump[ndump++] = d;
    }
    fclose(fp);
}
int main(int argc, char **argv) {
    const bool from_dump = argc > 2 && !strcmp(argv[1], "--dump");
    if (from_dump) read_dump(argv[2]);
    const long tests = from_dump ? ndump * 20 : argc > 1 ? atol(argv[1]) : 100000;
    rng = argc > (from_dump ? 3 : 2) ? (uint32_t)atol(argv[from_dump ? 3 : 2]) * 2654435761u + 1u : 1u;
    long fails = 0, refused = 0, fused = 0, lowered = 0, words = 0, insns = 0;
    for (long t = 0; t < tests; t++) {
        bool mf = rnd() & 1, xf = rnd() & 1;
        int n = 1 + (int)(rnd() % 25);
        uint32_t pc = 0x8000;
        const DumpRun *dr = from_dump ? &dump[t / 20] : NULL;
        if (dr) {
            mf = dr->mf; xf = dr->xf; n = dr->n;
            for (int i = 0; i < dr->len; i++) code[(pc + (uint32_t)i) & 0x1fff] = dr->b[i];
            pc += (uint32_t)dr->len;
        } else
        for (int i = 0; i < n; i++) {
            const uint8_t op = k_ops[rnd() % sizeof k_ops];
            const int len = 1 + lift816_oplen(op, mf, xf);
            code[pc & 0x1fff] = op;
            for (int b = 1; b < len; b++) code[(pc + (uint32_t)b) & 0x1fff] = (uint8_t)(rnd() % 4 == 0 ? (rnd() & 1 ? 0 : 0xff) : rnd());
            pc += (uint32_t)len;
        }
        uint8_t live = dr ? dr->live : (uint8_t)(rnd() % 4 == 0 ? kJitFlagAll : rnd() & 7);
        s_jit_cache = dr || SNESRECOMP_JIT_C_REG || SNESRECOMP_JIT_NZ_REG ? true : (rnd() & 1);   /* (a logged run: as the draft builds it) */
        s_jit_dead = (uint8_t)(rnd() & 7);   /* (the run's first instruction's: the lowering must not depend on it) */
        s_jit_n = 0; s_jit_full = false;
        int bsel = dr ? dr->bsel : (int)(rnd() % 6) - 2, breg = -1, bxor = 0;   /* (-2, -1: no branch) */
        if (bsel < 0) bsel = -1;
        /* the flags read only where the branch leaves (a test at random: none
         * without a branch, as the translator), written there by the pending
         * words; with a loop, kept clear of t0-t5 (the lap test's) */
        uint8_t xlive = bsel >= 0 && !dr ? (uint8_t)(rnd() & 7 & ~live) : 0;
        const bool safe = rnd() & 1;
        if (!jit_lift_run(0xC08000u, n, code, mf, xf, live, bsel, &breg, &bxor, xlive, safe)) {
            if (bsel < 0) { refused++; continue; }
            bsel = -1;   /* (the branch's flag is not the run's: as the translator, the run alone) */
            live |= xlive; xlive = 0;   /* (and everything written in the run) */
            s_jit_n = 0;
            if (!jit_lift_run(0xC08000u, n, code, mf, xf, live, -1, NULL, NULL, 0, false)) { refused++; continue; }
        }
        if (bsel >= 0) fused++;
        if (dr && t % 20 == 0 && getenv("SHOW")) {   /* (as an N64_LIFT_DUMP log: for liftdis) */
            printf("[liftdump] %06lx mx %d%d live %d bsel %d bx %d n %d words %lu bytes", (unsigned long)dr->pc, mf, xf, live, bsel, bxor, n, (unsigned long)s_jit_n);
            for (int i = 0; i < dr->len; i++) printf(" %02x", dr->b[i]);
            printf("\n");
            for (uint32_t w = 0; w < s_jit_n; w += 8) {
                printf("[liftdump] w");
                for (uint32_t k = w; k < w + 8 && k < s_jit_n; k++) printf(" %08x", s_jit_code[k]);
                printf("\n");
            }
        }
        lowered++; words += s_jit_n; insns += n;

        /* state in */
        LiftCpu c = {0};
        c.a = (uint16_t)rnd(); c.x = (uint16_t)rnd(); c.y = (uint16_t)rnd();
        if (xf) { c.x &= 0xff; c.y &= 0xff; }
        c.s = 0x1ff; c.db = 0x7e; c.pb = 0xc0; c.mf = mf; c.xf = xf; c.c = rnd() & 1; c.v = rnd() & 1; c.pc = 0x8000;
        uint32_t nz = rnd() & 0xffff;
        if (rnd() % 8 == 0) nz = 0;
        c.n = (nz >> 15) & 1; c.z = (nz & 0xffff) == 0;
        for (int i = 0; i < 32; i++) { gpr[i] = 0xdead0000u + (uint32_t)i; fpr[i] = 0xbeef0000u + (uint32_t)i; }
        gpr[0] = 0;
        if (s_jit_cache) { gpr[JCA] = c.a; gpr[JCX] = c.x; gpr[JCY] = c.y; }
        fpr[FA] = c.a; fpr[FX] = c.x; fpr[FY] = c.y;
        if (SNESRECOMP_JIT_C_REG && s_jit_cache) gpr[JCC] = c.c; else fpr[FC] = c.c;
        if (SNESRECOMP_JIT_NZ_REG && s_jit_cache) gpr[JCNZ] = nz; else fpr[FNZ] = nz;
        fpr[FV] = c.v;
        uint32_t g0[32], f0[32];
        memcpy(g0, gpr, sizeof g0); memcpy(f0, fpr, sizeof f0);
        const uint32_t nrun = s_jit_n;
        if (run_words(0, nrun)) { fails++; continue; }
        uint32_t g1[32];
        memcpy(g1, gpr, sizeof g1);
        const uint32_t cc1 = (SNESRECOMP_JIT_C_REG && s_jit_cache) ? gpr[JCC] : fpr[FC];
        const uint32_t nz1 = (SNESRECOMP_JIT_NZ_REG && s_jit_cache) ? gpr[JCNZ] : fpr[FNZ], v1 = fpr[FV];
        if (safe) for (int i = JT0; i <= JT5; i++) gpr[i] = 0x5afe0000u + (uint32_t)i;   /* (the lap test's) */
        jit_lift_pending();
        words += s_jit_n - nrun;
        if (run_words(nrun, s_jit_n)) { fails++; continue; }

        LiftCpu e = c;
        lift816_eval(&s_jl_r, &e, no_read, no_write, NULL);

        const uint32_t a = s_jit_cache ? gpr[JCA] : fpr[FA], x = s_jit_cache ? gpr[JCX] : fpr[FX], y = s_jit_cache ? gpr[JCY] : fpr[FY];
        const uint32_t cc = (SNESRECOMP_JIT_C_REG && s_jit_cache) ? gpr[JCC] : fpr[FC];
        const uint32_t nz2 = (SNESRECOMP_JIT_NZ_REG && s_jit_cache) ? gpr[JCNZ] : fpr[FNZ];
        bool bad = a != e.a || x != e.x || y != e.y;
        /* where the branch stays: after the run; where it leaves: after the pending words too */
        if ((live & kJitFlagC) && cc1 != e.c) bad = true;
        if ((live & kJitFlagV) && v1 != e.v) bad = true;
        if ((live & kJitFlagNZ) && (((nz1 >> 15) != 0) != e.n || ((nz1 & 0xffff) == 0) != e.z)) bad = true;
        const uint8_t all = (uint8_t)(live | xlive);
        if ((all & kJitFlagC) && cc != e.c) bad = true;
        if ((all & kJitFlagV) && fpr[FV] != e.v) bad = true;
        if ((all & kJitFlagNZ) && (((nz2 >> 15) != 0) != e.n || ((nz2 & 0xffff) == 0) != e.z)) bad = true;
        if (bsel >= 0) {   /* the branch's register: nonzero when the flag is set, turned round with bxor */
            const bool flag = bsel == 0 ? e.n : bsel == 1 ? e.v : bsel == 2 ? e.c : e.z;
            if (((g1[breg] != 0) ^ (bxor != 0)) != flag) { bad = true; printf("  branch sel %d reg %d (%08x) xor %d, flag %d\n", bsel, breg, g1[breg], bxor, flag); }
            if (breg == JAT || breg == JT5) { bad = true; printf("  branch register %d\n", breg); }
        }
        /* registers the lowering may use: the pool, at, t5, and the homes */
        for (int i = 0; i < 32; i++) {
            bool may = i == JAT || i == JT5;
            for (int k = 0; k < kJlPool; k++) if (k_jl_pool[k] == i) may = true;
            if (s_jit_cache && (i == JCA || i == JCX || i == JCY)) may = true;
            if (SNESRECOMP_JIT_C_REG && s_jit_cache && i == JCC) may = true;
            if (SNESRECOMP_JIT_NZ_REG && s_jit_cache && i == JCNZ) may = true;
            if (safe && i >= JT0 && i <= JT5) may = true;
            if (!may && gpr[i] != g0[i]) { bad = true; printf("  gpr %d touched\n", i); }
            const bool fmay = i == FA || i == FX || i == FY || i == FC || i == FV || i == FNZ;
            if (!fmay && fpr[i] != f0[i]) { bad = true; printf("  fpr %d touched\n", i); }
        }
        if (bad) {
            if (++fails <= 5) {
                printf("FAIL test %ld mf %d xf %d live %d xlive %d safe %d cache %d:", t, mf, xf, live, xlive, safe, s_jit_cache);
                for (uint32_t p = 0x8000; p < pc; p++) printf(" %02x", code[p & 0x1fff]);
                printf("\n  in  A %04x X %04x Y %04x C %d V %d nz %05x\n", c.a, c.x, c.y, c.c, c.v, nz);
                printf("  ref A %04x X %04x Y %04x C %d V %d N %d Z %d\n", e.a, e.x, e.y, e.c, e.v, e.n, e.z);
                printf("  got A %04x X %04x Y %04x C %u V %u nz %05x\n", a, x, y, cc, fpr[FV], nz2);
            }
        }
    }
    printf("lower_test: %ld tests, %ld lowered (%ld instructions, %.2f words each), %ld with a branch, %ld refused, %ld failures\n",
           tests, lowered, insns, insns ? (double)words / (double)insns : 0.0, fused, refused, fails);
    return fails ? 1 : 0;
}
