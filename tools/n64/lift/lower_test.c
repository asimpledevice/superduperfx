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
#define J_LBU(rt, off, rs) jI(36, rs, rt, off)
#define J_SB(rt, off, rs) jI(40, rs, rt, off)
#define J_SW(rt, off, rs) jI(43, rs, rt, off)
#define J_LD(rt, off, rs) jI(55, rs, rt, off)
#define J_SD(rt, off, rs) jI(63, rs, rt, off)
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

/* The host as the lowering sees it: WRAM at kTestRam, the write count (a
 * doubleword) and the write log's two addresses at kTestMisc. */
enum { kTestRam = 0x80400000u, kTestMisc = 0x80600000u };
#define JL_RAM_HOST() ((uint32_t)kTestRam)
#define JL_EPOCH_ADD(n) do { J_LUI(JAT, 0x8060); J_LD(JT5, 0, JAT); jI(25, JT5, JT5, (int)(n)); J_SD(JT5, 0, JAT); } while (0)
#define JL_RMW_PC(ia) do { jli(JT5, (ia)); J_LUI(JAT, 0x8060); J_SW(JT5, 8, JAT); J_SW(JT5, 12, JAT); } while (0)
#include "jit816_lift.inc"

/* ---- a MIPS interpreter for what the lowering emits ---- */
static uint32_t gpr[32], fpr[32];
static uint8_t mram[0x20000];          /* WRAM as the words see it */
static uint64_t mepoch; static uint32_t mlog[2];
static uint8_t *mbyte(uint32_t a) {
    if (a >= kTestRam && a < kTestRam + sizeof mram) return &mram[a - kTestRam];
    return NULL;
}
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
            case 25: x = gpr[rs] + simm; break;   /* daddiu (the write count: its low word) */
            case 36: { uint8_t *b = mbyte(gpr[rs] + simm); if (!b) { printf("lbu outside WRAM %08x\n", gpr[rs] + simm); return -1; } x = *b; break; }
            case 40: { uint8_t *b = mbyte(gpr[rs] + simm); if (!b) { printf("sb outside WRAM %08x\n", gpr[rs] + simm); return -1; } *b = (uint8_t)gpr[rt]; continue; }
            case 43: { const uint32_t a = gpr[rs] + simm; if (a != kTestMisc + 8 && a != kTestMisc + 12) { printf("sw at %08x\n", a); return -1; } mlog[(a - kTestMisc - 8) / 4] = gpr[rt]; continue; }
            case 55: if (gpr[rs] + simm != kTestMisc) { printf("ld at %08x\n", gpr[rs] + simm); return -1; } x = (uint32_t)mepoch; break;
            case 63: if (gpr[rs] + simm != kTestMisc) { printf("sd at %08x\n", gpr[rs] + simm); return -1; } mepoch = (mepoch & ~0xffffffffull) | gpr[rt]; continue;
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
/* With a dense context: WRAM loads, stores and read-modify-writes, mode by
 * mode (indexed ones only with 8-bit index registers), at addresses in a
 * small window so that modes meet at the same bytes ($00:0000-$001F and
 * $7E:0000-$001F are the same bytes). */
static const uint8_t k_mem_ops[] = {
    0xa5, 0xad, 0xaf, 0xa6, 0xae, 0xa4, 0xac, 0x85, 0x8d, 0x8f, 0x86, 0x8e, 0x84, 0x8c, 0x64, 0x9c,
    0x25, 0x2d, 0x2f, 0x05, 0x0d, 0x0f, 0x45, 0x4d, 0x4f, 0x65, 0x6d, 0x6f, 0xe5, 0xed, 0xef,
    0xc5, 0xcd, 0xcf, 0xe4, 0xec, 0xc4, 0xcc, 0xe6, 0xee, 0xc6, 0xce, 0x06, 0x0e, 0x46, 0x4e, 0x26, 0x2e, 0x66, 0x6e };
static const uint8_t k_mem_ix_ops[] = {   /* (X or Y indexed: 8-bit index registers only) */
    0xb5, 0xbd, 0xb9, 0xbf, 0xb6, 0xbe, 0xb4, 0xbc, 0x95, 0x9d, 0x99, 0x9f, 0x96, 0x94, 0x74, 0x9e,
    0x35, 0x3d, 0x39, 0x3f, 0x15, 0x1d, 0x19, 0x1f, 0x55, 0x5d, 0x59, 0x5f, 0x75, 0x7d, 0x79, 0x7f,
    0xf5, 0xfd, 0xf9, 0xff, 0xd5, 0xdd, 0xd9, 0xdf, 0xf6, 0xfe, 0xd6, 0xde, 0x16, 0x1e, 0x56, 0x5e, 0x36, 0x3e, 0x76, 0x7e };
static uint8_t code[0x2000];
static void outline(const char *l, void *ctx) { (void)ctx; printf("  %s\n", l); }
static uint8_t no_read(void *ctx, uint32_t a) { (void)ctx; (void)a; return 0; }
static void no_write(void *ctx, uint32_t a, uint8_t v) { (void)ctx; (void)a; (void)v; }
static uint8_t eram[0x20000];          /* WRAM as the evaluator sees it */
static long ewrites; static int ebad;
static uint8_t *ebyte(uint32_t a) {
    if (a < 0x2000u) return &eram[a];
    if (a >= 0x7E0000u && a < 0x800000u) return &eram[a - 0x7E0000u];
    ebad = 1; return &eram[0];
}
static uint8_t mem_read(void *ctx, uint32_t a) { (void)ctx; return *ebyte(a); }
static void mem_write(void *ctx, uint32_t a, uint8_t v) { (void)ctx; *ebyte(a) = v; ewrites++; }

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
    long dense_runs = 0;
    for (long t = 0; t < tests; t++) {
        bool mf = rnd() & 1, xf = rnd() & 1;
        const bool dense = from_dump || (rnd() & 1);   /* (a logged run: dense, as runs with WRAM accesses were made)  */
        int n = 1 + (int)(rnd() % 25);
        uint32_t pc = 0x8000;
        const DumpRun *dr = from_dump ? &dump[t / 20] : NULL;
        if (dr) {
            mf = dr->mf; xf = dr->xf; n = dr->n;
            for (int i = 0; i < dr->len; i++) code[(pc + (uint32_t)i) & 0x1fff] = dr->b[i];
            pc += (uint32_t)dr->len;
        } else
        for (int i = 0; i < n; i++) {
            const int pick = dense ? (int)(rnd() % 3) : 0;
            const uint8_t op = pick == 0 ? k_ops[rnd() % sizeof k_ops] :
                               (pick == 2 && xf) ? k_mem_ix_ops[rnd() % sizeof k_mem_ix_ops] : k_mem_ops[rnd() % sizeof k_mem_ops];
            const int len = 1 + lift816_oplen(op, mf, xf);
            code[pc & 0x1fff] = op;
            if (pick == 0)
                for (int b = 1; b < len; b++) code[(pc + (uint32_t)b) & 0x1fff] = (uint8_t)(rnd() % 4 == 0 ? (rnd() & 1 ? 0 : 0xff) : rnd());
            else {   /* an address in the window: low byte 0-$1F; a long one in $7E or $7F */
                code[(pc + 1) & 0x1fff] = (uint8_t)(rnd() % 0x20);
                if (len > 2) code[(pc + 2) & 0x1fff] = 0;
                if (len > 3) code[(pc + 3) & 0x1fff] = (uint8_t)(rnd() % 4 ? 0x7e : 0x7f);
            }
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
        if (!jit_lift_run(0xC08000u, n, code, mf, xf, live, bsel, &breg, &bxor, xlive, safe, dense)) {
            if (bsel < 0) { refused++; continue; }
            bsel = -1;   /* (the branch's flag is not the run's: as the translator, the run alone) */
            live |= xlive; xlive = 0;   /* (and everything written in the run) */
            s_jit_n = 0;
            if (!jit_lift_run(0xC08000u, n, code, mf, xf, live, -1, NULL, NULL, 0, false, dense)) { refused++; continue; }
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
        if (getenv("TEST") && atol(getenv("TEST")) == t) {   /* (one test's IR and words, for reading) */
            lift816_dump(&s_jl_r, outline, NULL);
            for (uint32_t w = 0; w < s_jit_n; w++) printf("  w %3u %08x\n", w, s_jit_code[w]);
        }
        if (dense) dense_runs++;
        for (int i = 0; i < 0x200; i++) { const uint8_t b = (uint8_t)rnd(); eram[i] = mram[i] = b; eram[0x10000 + i] = mram[0x10000 + i] = (uint8_t)(b ^ 0x5a); }   /* (the window, indexed: below $0200) */
        ewrites = 0; ebad = 0; mepoch = 0x100000000ull; mlog[0] = mlog[1] = 0xfeedu;
        uint32_t rmw_pc = 0xfeedu;   /* the last read-modify-write's address, as the write log is to find it */
        { uint32_t p = 0x8000; bool m2 = mf, x2 = xf;
          for (int i = 0; i < n; i++) { const uint8_t o = code[p & 0x1fff];
            if (jl_rmw_op(o)) rmw_pc = 0xC00000u | p;
            p += 1u + (uint32_t)lift816_oplen(o, m2, x2); } }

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
        lift816_eval(&s_jl_r, &e, dense ? mem_read : no_read, dense ? mem_write : no_write, NULL);

        const uint32_t a = s_jit_cache ? gpr[JCA] : fpr[FA], x = s_jit_cache ? gpr[JCX] : fpr[FX], y = s_jit_cache ? gpr[JCY] : fpr[FY];
        const uint32_t cc = (SNESRECOMP_JIT_C_REG && s_jit_cache) ? gpr[JCC] : fpr[FC];
        const uint32_t nz2 = (SNESRECOMP_JIT_NZ_REG && s_jit_cache) ? gpr[JCNZ] : fpr[FNZ];
        bool bad = a != e.a || x != e.x || y != e.y;
        if (ebad) { bad = true; printf("  the evaluator went outside WRAM\n"); }
        if (memcmp(eram, mram, sizeof eram)) { bad = true; printf("  WRAM differs\n"); }
        if (mepoch != 0x100000000ull + (uint64_t)ewrites) { bad = true; printf("  write count %+lld, stores %ld\n", (long long)(mepoch - 0x100000000ull), ewrites); }
        if (mlog[0] != rmw_pc || mlog[1] != rmw_pc) { bad = true; printf("  write log %06x %06x, wanted %06x\n", mlog[0], mlog[1], rmw_pc); }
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
    printf("lower_test: %ld lowered with WRAM accesses in reach (dense)\n", dense_runs);
    printf("lower_test: %ld tests, %ld lowered (%ld instructions, %.2f words each), %ld with a branch, %ld refused, %ld failures\n",
           tests, lowered, insns, insns ? (double)words / (double)insns : 0.0, fused, refused, fails);
    return fails ? 1 : 0;
}
