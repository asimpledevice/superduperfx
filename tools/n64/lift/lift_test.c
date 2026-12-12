/* lift_test: differential test of the lifter (runner/src/snes/lift816.c)
 * against interp816 (the LLE reference), on the host.
 *
 * Random native-mode programs (no game code or data) start at $C0:8000 with
 * random registers and widths. The program is lifted, the IR is run by
 * lift816_eval, and interp816 runs the same number of instructions from the
 * same state. Registers, flags, pc, every data access in order (read or
 * write, address, value) and the summed cycle count must all be equal.
 *
 *   lift_test [TESTS] [SEED] [PLANT] [DENSE] [CTL]
 * CTL=1 lifts control transfers too (kLiftCtl) and generates them.
 * PLANT (1..5) builds a deliberate error into the lifter; the test must then
 * fail, which shows it can see that kind of error. DENSE=1: half the tests
 * start in the JIT's dense context (D = 0, a data bank that shows WRAM's
 * first 8 KB) and are lifted with kLiftAssumeDense; memory mirrors that
 * 8 KB as the SNES does, accesses compare at their WRAM address, and every
 * access the lifter marked WRAM must be WRAM. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "interp816.h"
#include "lift816.h"

enum { CODE_BANK = 0xC0, CODE_PC = 0x8000, MAXLOG = 4096, HT = 1 << 14 };

typedef struct { uint32_t adr; uint8_t v; uint8_t w; } Acc;
typedef struct {
  uint32_t key[HT]; uint8_t val[HT]; uint8_t used[HT];
  Acc log[MAXLOG]; uint32_t nlog;
} Mem;

static uint8_t code[0x10000];
static uint64_t g_seed;
static uint32_t hash32(uint32_t x) { x ^= (uint32_t)g_seed; x *= 0x9E3779B1u; x ^= x >> 15; x *= 0x85EBCA77u; x ^= x >> 13; return x; }

/* WRAM's first 8 KB in banks $00-$3F and $80-$BF is $7E:0000-$1FFF */
static uint32_t mirror(uint32_t a) {
  return (!(a & 0x400000u) && (a & 0xffffu) < 0x2000u) ? 0x7E0000u | (a & 0x1fffu) : a;
}
static uint8_t mem_get(Mem *m, uint32_t a) {
  if ((a >> 16) == CODE_BANK) return code[a & 0xffff];
  uint32_t h = (a * 2654435761u) & (HT - 1);
  while (m->used[h]) { if (m->key[h] == a) return m->val[h]; h = (h + 1) & (HT - 1); }
  return (uint8_t)hash32(a);
}
static void mem_put(Mem *m, uint32_t a, uint8_t v) {
  if ((a >> 16) == CODE_BANK) return;   /* ROM */
  uint32_t h = (a * 2654435761u) & (HT - 1);
  while (m->used[h] && m->key[h] != a) h = (h + 1) & (HT - 1);
  m->used[h] = 1; m->key[h] = a; m->val[h] = v;
}
static void logacc(Mem *m, uint32_t a, uint8_t v, uint8_t w) {
  if (m->nlog < MAXLOG) { m->log[m->nlog].adr = a; m->log[m->nlog].v = v; m->log[m->nlog].w = w; }
  m->nlog++;
}
static uint8_t rd(void *ctx, uint32_t a) {
  Mem *m = ctx; a = mirror(a & 0xffffff);
  uint8_t v = mem_get(m, a);
  /* (reads of the program's bytes are not compared on either side: the
   * reference's instruction fetches come here too, and a data read can hit them) */
  if (!(a >= ((uint32_t)CODE_BANK << 16 | CODE_PC) && a < ((uint32_t)CODE_BANK << 16 | (CODE_PC + 0x100)))) logacc(m, a, v, 0);
  return v;
}
static void wr(void *ctx, uint32_t a, uint8_t v) {
  Mem *m = ctx; a = mirror(a & 0xffffff);
  logacc(m, a, v, 1);
  mem_put(m, a, v);
}
static uint8_t fetch(void *ctx, uint32_t a) { (void)ctx; return code[a & 0xffff]; }

static uint64_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 11); }

/* opcodes the generator uses: everything except control transfers that are
 * not branches, interrupts, block moves, mode switches and halts */
static int ctl;
static bool usable(uint8_t op) {
  switch (op) {
    case 0x00: case 0x02: case 0x40: case 0x44: case 0x54: case 0xcb: case 0xdb: case 0xfb:
      return false;
    case 0x20: case 0x22: case 0x4c: case 0x5c: case 0x6c: case 0x7c: case 0xdc: case 0xfc:
    case 0x60: case 0x6b: case 0x80: case 0x82:
      return ctl;
    default: return true;
  }
}

static Mem mi, me;
static long seen[256][2][2];
static int verbose;

static void outline(const char *l, void *ctx) { (void)ctx; fprintf(stderr, "%s\n", l); }

int main(int argc, char **argv) {
  const int tests = argc > 1 ? atoi(argv[1]) : 20000;
  const uint64_t seed = argc > 2 ? strtoull(argv[2], 0, 0) : 1;
  g_lift816_plant = argc > 3 ? atoi(argv[3]) : 0;
  const int dense_mode = argc > 4 ? atoi(argv[4]) : 0;
  ctl = argc > 5 ? atoi(argv[5]) : 0;
  long dense_tests = 0, wram_marked = 0;
  verbose = getenv("LIFT_VERBOSE") != NULL;
  rs = seed * 0x9E3779B97F4A7C15ull + 1;
  static uint8_t ops[256]; int nops = 0;
  for (int i = 0; i < 256; i++) if (usable((uint8_t)i)) ops[nops++] = (uint8_t)i;
  static LiftRegion R;
  Interp816 *cpu = interp816_init(&mi, rd, wr);
  cpu->brkHookEnabled = false;
  long fails = 0, lifted = 0, insns = 0, guards = 0, exits = 0;
  for (int t = 0; t < tests; t++) {
    g_seed = seed * 1000003u + (uint64_t)t;
    /* program: random instructions, then STP */
    memset(code, 0xdb, sizeof code);
    const int len = 1 + rnd() % 40;
    const bool mf0 = rnd() & 1, xf0 = rnd() & 1;
    bool gm = mf0, gx = xf0;
    uint32_t p = CODE_PC;
    for (int i = 0; i < len; i++) {
      uint8_t op = ops[rnd() % nops];
      /* fewer decimal-mode switches (SED), so programs run on */
      if (op == 0xf8 && rnd() % 4) op = 0xea;
      const int n = lift816_oplen(op, gm, gx);
      code[p++] = op;
      for (int k = 0; k < n; k++) code[p++] = (uint8_t)rnd();
      if (op == 0xc2) { if (code[p - 1] & 0x20) gm = false; if (code[p - 1] & 0x10) gx = false; }
      if (op == 0xe2) { if (code[p - 1] & 0x20) gm = true; if (code[p - 1] & 0x10) gx = true; }
      if (op == 0x28) break;   /* PLP: widths unknown from here */
    }
    /* state */
    LiftCpu L;
    memset(&L, 0, sizeof L);
    L.mf = mf0; L.xf = xf0;
    L.a = (uint16_t)rnd(); L.x = (uint16_t)rnd(); L.y = (uint16_t)rnd();
    if (L.xf) { L.x &= 0xff; L.y &= 0xff; }
    L.s = (uint16_t)(0x0100 + rnd() % 0x1e00);
    L.d = (rnd() & 1) ? (uint16_t)(rnd() & 0xff00) : (uint16_t)rnd();
    L.db = (uint8_t)(rnd() % 0x7e); L.pb = CODE_BANK;
    const bool dense = dense_mode && (rnd() & 1);
    if (dense) {   /* $00-$3F, $80-$BF or $7E */
      const uint32_t k = rnd() % 129;
      L.d = 0; L.db = (uint8_t)(k == 128 ? 0x7e : (k & 0x3f) | (k & 0x40 ? 0x80 : 0));
      dense_tests++;
    }
    L.n = rnd() & 1; L.v = rnd() & 1; L.df = (rnd() % 8) == 0; L.i = rnd() & 1; L.z = rnd() & 1; L.c = rnd() & 1;
    L.pc = CODE_PC;

    uint32_t n = lift816_region_at(&R, (uint32_t)CODE_BANK << 16 | CODE_PC, L.mf, L.xf, fetch, NULL, 128,
                                   (dense ? kLiftAssumeDense : 0) | (ctl ? kLiftCtl : 0));
    if (!n) continue;
    for (uint32_t i = 0; i < R.n; i++) if (R.op[i].f & kLiftOpWram) wram_marked++;
    lifted++;
    /* the IR */
    memset(&me, 0, sizeof me);
    LiftCpu E = L;
    LiftEvalResult er = lift816_eval(&R, &E, rd, wr, &me);
    if (er.how == 2) guards++;
    if (er.how == 1) exits++;
    /* the reference */
    memset(&mi, 0, sizeof mi);
    cpu->a = L.a; cpu->x = L.x; cpu->y = L.y; cpu->sp = L.s; cpu->dp = L.d; cpu->db = L.db; cpu->k = L.pb;
    cpu->pc = L.pc; cpu->e = false;
    cpu->n = L.n; cpu->v = L.v; cpu->mf = L.mf; cpu->xf = L.xf; cpu->d = L.df; cpu->i = L.i; cpu->z = L.z; cpu->c = L.c;
    cpu->nmiWanted = cpu->irqWanted = cpu->waiting = cpu->stopped = false;
    uint32_t cyc = 0;
    for (uint32_t i = 0; i < er.insns; i++) {
      cyc += (uint32_t)interp816_runOpcode(cpu);
    }
    insns += er.insns;
    { bool m = L.mf, x = L.xf;   /* coverage by opcode and widths (widths followed through REP/SEP) */
      for (uint32_t i = 0; i < er.insns && i < R.ninsn; i++) { uint8_t o = code[R.insn_pc[i] & 0xffff], b = code[(R.insn_pc[i] + 1) & 0xffff];
        seen[o][m][x]++; if (o == 0xc2) { if (b & 0x20) m = 0; if (b & 0x10) x = 0; } if (o == 0xe2) { if (b & 0x20) m = 1; if (b & 0x10) x = 1; } } }
    /* compare */
    char why[160] = "";
    if (cpu->a != E.a || cpu->x != E.x || cpu->y != E.y || cpu->sp != E.s || cpu->dp != E.d || cpu->db != E.db)
      snprintf(why, sizeof why, "regs: A %04x/%04x X %04x/%04x Y %04x/%04x S %04x/%04x D %04x/%04x DB %02x/%02x",
               cpu->a, E.a, cpu->x, E.x, cpu->y, E.y, cpu->sp, E.s, cpu->dp, E.d, cpu->db, E.db);
    else if (cpu->n != E.n || cpu->v != E.v || cpu->mf != E.mf || cpu->xf != E.xf || cpu->d != E.df || cpu->i != E.i || cpu->z != E.z || cpu->c != E.c)
      snprintf(why, sizeof why, "flags: NVMXDIZC %d%d%d%d%d%d%d%d / %d%d%d%d%d%d%d%d",
               cpu->n, cpu->v, cpu->mf, cpu->xf, cpu->d, cpu->i, cpu->z, cpu->c, E.n, E.v, E.mf, E.xf, E.df, E.i, E.z, E.c);
    else if (er.wram_bad) snprintf(why, sizeof why, "%u accesses marked WRAM are not", er.wram_bad);
    else if (cpu->pc != E.pc || cpu->k != E.pb) snprintf(why, sizeof why, "pc %02x:%04x/%02x:%04x", cpu->k, cpu->pc, E.pb, E.pc);
    else if (cyc != er.cycles) snprintf(why, sizeof why, "cycles %u/%u", cyc, er.cycles);
    else if (mi.nlog != me.nlog) snprintf(why, sizeof why, "accesses %u/%u", mi.nlog, me.nlog);
    else for (uint32_t i = 0; i < mi.nlog && i < MAXLOG; i++)
      if (mi.log[i].adr != me.log[i].adr || mi.log[i].v != me.log[i].v || mi.log[i].w != me.log[i].w) {
        snprintf(why, sizeof why, "access %u: %c %06x=%02x / %c %06x=%02x", i,
                 mi.log[i].w ? 'W' : 'R', mi.log[i].adr, mi.log[i].v, me.log[i].w ? 'W' : 'R', me.log[i].adr, me.log[i].v);
        break;
      }
    if (why[0]) {
      if (fails < 5) {
        fprintf(stderr, "FAIL test %d (%u insns, how %d): %s\n  start M%d X%d D=%04x; insns:", t, er.insns, er.how, why, L.mf, L.xf, L.d);
        for (uint32_t i = 0; i < R.ninsn && i < 40; i++) fprintf(stderr, " %02x@%04x", code[R.insn_pc[i] & 0xffff], R.insn_pc[i] & 0xffff);
        fprintf(stderr, "\n");
        if (verbose) {
          lift816_dump(&R, outline, NULL);
          for (uint32_t i = 0; i < mi.nlog || i < me.nlog; i++)
            fprintf(stderr, "  %3u %c %06x=%02x | %c %06x=%02x\n", i, i < mi.nlog && mi.log[i].w ? 'W' : 'R', i < mi.nlog ? mi.log[i].adr : 0, i < mi.nlog ? mi.log[i].v : 0,
                    i < me.nlog && me.log[i].w ? 'W' : 'R', i < me.nlog ? me.log[i].adr : 0, i < me.nlog ? me.log[i].v : 0);
        }
      }
      fails++;
    }
  }
  { int miss = 0; for (int o = 0; o < 256; o++) if (usable((uint8_t)o)) for (int m = 0; m < 2; m++) for (int x = 0; x < 2; x++)
      if (!seen[o][m][x]) { if (miss < 20) printf("never compared: %02x M%d X%d\n", o, m, x); miss++; }
    printf("opcode/width combinations never compared: %d\n", miss); }
  if (dense_mode) printf("dense: %ld tests, %ld accesses marked WRAM\n", dense_tests, wram_marked);
  printf("tests %d, lifted %ld, instructions compared %ld, guard exits %ld, branch exits %ld, failures %ld\n",
         tests, lifted, insns, guards, exits, fails);
  return fails ? 1 : 0;
}
