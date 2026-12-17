/* o_test: differential test of the IR passes (t1opt.c).
 *
 * A region is lifted (kLiftCtl), copied, and the copy optimized with the
 * passes in OPT (t1opt.h bits). Both run in lift816_eval from the same
 * state, on separate copies of the same memory. Registers, flags, PB, pc,
 * how it left, instruction and cycle counts, every write in order and every
 * read that is not WRAM or ROM (I/O keeps its exact order) must be equal,
 * and no access the passes marked WRAM may be outside WRAM. WRAM reads are
 * not compared: reusing a load removes one, and a WRAM read has no side
 * effect; its value shows in the registers and writes.
 * Entry facts (OPT_STATE_FACTS) are drawn from the starting state, so they
 * hold (the guard that checks them is t1prog's, tested by p_test).
 *
 *   o_test [TESTS] [SEED] [OPT] [PLANT]          random programs
 *   T1_ROM=rom.sfc T1_COV=cov.bin o_test ...      regions at Tier 1 keys
 * PLANT: g_t1o_plant (21, 71) or g_lift816_plant; must fail. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lift816.h"
#include "t1opt.h"

enum { CODE_BANK = 0xC0, CODE_PC = 0x8000, MAXLOG = 8192, HT = 1 << 14 };

typedef struct { uint32_t adr; uint8_t v; uint8_t w; } Acc;
typedef struct {
  uint32_t key[HT]; uint8_t val[HT]; uint8_t used[HT];
  Acc log[MAXLOG]; uint32_t nlog;
} Mem;

static uint8_t code[0x10000];
static uint8_t *g_rom, *g_cov; static uint32_t g_romsize, g_rommask;
static uint64_t g_seed;
static uint32_t hash32(uint32_t x) { x ^= (uint32_t)g_seed; x *= 0x9E3779B1u; x ^= x >> 15; x *= 0x85EBCA77u; x ^= x >> 13; return x; }
static int32_t rom_off(uint32_t a) {
  const uint32_t b = (a >> 16) & 0xff, o = a & 0xffff, bb = b & 0x7f;
  if (!g_rom) return b == CODE_BANK && o >= 0x8000 ? (int32_t)o : -1;
  if (b == 0x7e || b == 0x7f || o < 0x8000 || bb >= 0x70) return -1;
  return (int32_t)((((bb << 15) | (o & 0x7fff)) & g_rommask) % g_romsize);
}
static uint8_t rom_byte(int32_t off) { return g_rom ? g_rom[off] : code[off]; }
static uint32_t mirror(uint32_t a) {
  return (!(a & 0x400000u) && (a & 0xffffu) < 0x2000u) ? 0x7E0000u | (a & 0x1fffu) : a;
}
static uint8_t mem_get(Mem *m, uint32_t a) {
  const int32_t o = rom_off(a);
  if (o >= 0) return rom_byte(o);
  uint32_t h = (a * 2654435761u) & (HT - 1);
  while (m->used[h]) { if (m->key[h] == a) return m->val[h]; h = (h + 1) & (HT - 1); }
  return (uint8_t)hash32(a);
}
static void mem_put(Mem *m, uint32_t a, uint8_t v) {
  if (rom_off(a) >= 0) return;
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
  const uint8_t v = mem_get(m, a);
  if (rom_off(a) < 0 && !(a >= 0x7E0000u && a < 0x800000u)) logacc(m, a, v, 0);
  return v;
}
static void wr(void *ctx, uint32_t a, uint8_t v) {
  Mem *m = ctx; a = mirror(a & 0xffffff);
  logacc(m, a, v, 1);
  mem_put(m, a, v);
}
static uint8_t fetch(void *ctx, uint32_t a) { (void)ctx; const int32_t o = rom_off(a); return o >= 0 ? rom_byte(o) : 0xdb; }

/* the address map */
static int map_cls(void *ctx, uint32_t lo, uint32_t hi) {
  (void)ctx;
  if ((lo >> 16) == (hi >> 16) && rom_off(lo) >= 0 && rom_off(hi) >= 0) return T1F_ROM;
  return T1F_IO;
}
static uint8_t map_rom(void *ctx, uint32_t a) { (void)ctx; return rom_byte(rom_off(a)); }

static uint64_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 11); }
static bool usable(uint8_t op) {
  switch (op) {
    case 0x00: case 0x02: case 0x40: case 0x44: case 0x54: case 0xcb: case 0xdb: case 0xfb: return false;
    default: return true;
  }
}
static uint8_t *load(const char *path, long *size) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(2); }
  fseek(f, 0, SEEK_END); *size = ftell(f); fseek(f, 0, SEEK_SET);
  uint8_t *b = malloc((size_t)*size);
  if (fread(b, 1, (size_t)*size, f) != (size_t)*size) { perror(path); exit(2); }
  fclose(f);
  return b;
}

static Mem m0, m1;
static LiftRegion R0, R1;

int main(int argc, char **argv) {
  const int tests = argc > 1 ? atoi(argv[1]) : 100000;
  const uint64_t seed = argc > 2 ? strtoull(argv[2], 0, 0) : 1;
  const uint32_t opt = argc > 3 ? (uint32_t)strtoul(argv[3], 0, 0) : (OPT_STATE_FACTS | OPT_MEM_CLASS | OPT_GVN);
  const int plant = argc > 4 ? atoi(argv[4]) : 0;
  if (plant >= 10) g_t1o_plant = plant; else g_lift816_plant = plant;
  static uint32_t keys[1 << 18]; uint32_t nkeys = 0;
  if (getenv("T1_ROM")) {
    long sz, csz;
    uint8_t *raw = load(getenv("T1_ROM"), &sz);
    g_rom = raw + sz % 1024; g_romsize = (uint32_t)(sz - sz % 1024);
    g_rommask = 1; while (g_rommask < g_romsize) g_rommask <<= 1; g_rommask--;
    g_cov = load(getenv("T1_COV"), &csz);
    for (uint32_t a = 0; a < 1u << 24; a++)
      for (uint32_t st = 0; st < 4; st++)
        if (rom_off(a) >= 0 && (g_cov[a] >> st & 1) && nkeys < (1u << 18)) keys[nkeys++] = a | st << 24;
  }
  const T1Map map = { map_cls, map_rom, NULL };
  rs = seed * 0x9E3779B97F4A7C15ull + 1;
  static uint8_t ops[256]; int nops = 0;
  for (int i = 0; i < 256; i++) if (usable((uint8_t)i)) ops[nops++] = (uint8_t)i;
  long fails = 0, lifted = 0, insns = 0, opsb = 0, opsa = 0;
  T1OptStats S; memset(&S, 0, sizeof S);
  for (int t = 0; t < tests; t++) {
    g_seed = seed * 1000003u + (uint64_t)t;
    LiftCpu L; memset(&L, 0, sizeof L);
    uint32_t pc24;
    if (g_rom) {
      const uint32_t k = keys[rnd() % nkeys];
      pc24 = k & 0xffffff; L.mf = k >> 25 & 1; L.xf = k >> 24 & 1;
    } else {
      memset(code, 0xdb, sizeof code);
      const int len = 1 + rnd() % 40;
      L.mf = rnd() & 1; L.xf = rnd() & 1;
      /* a quarter: loads and stores of a few cells in several forms
       * (dp, abs, long, dp,X, abs,X, abs,Y, (dp)), so forms that differ meet */
      static const uint8_t voc[] = { 0xa5, 0xad, 0xaf, 0xb5, 0xbd, 0xb9, 0xb2, 0x85, 0x8d, 0x8f, 0x95, 0x9d, 0x99, 0x92,
                                     0xe6, 0xee, 0x1a, 0xe8, 0xca, 0x64, 0x9c };
      const bool vocab = !g_rom && rnd() % 4 == 0;
      bool gm = L.mf, gx = L.xf;
      uint32_t p = CODE_PC;
      for (int i = 0; i < len; i++) {
        uint8_t op = vocab ? voc[rnd() % sizeof voc] : ops[rnd() % nops];
        if (op == 0xf8 && rnd() % 4) op = 0xea;
        const int n = lift816_oplen(op, gm, gx);
        code[p++] = op;
        for (int k = 0; k < n; k++) code[p++] = (uint8_t)rnd();
        if (vocab && n) { code[p - n] = (uint8_t)(rnd() % 6); for (int k = 1; k < n; k++) code[p - n + k] = k == 2 ? 0x7e : 0; }
        /* addresses near each other, so loads and stores meet */
        if (n >= 2 && rnd() % 2) { code[p - n] = (uint8_t)(rnd() % 8); code[p - n + 1] = (uint8_t)(rnd() % 2 ? 0x00 : 0x7e); }
        if (op == 0xc2) { if (code[p - 1] & 0x20) gm = false; if (code[p - 1] & 0x10) gx = false; }
        if (op == 0xe2) { if (code[p - 1] & 0x20) gm = true; if (code[p - 1] & 0x10) gx = true; }
        if (op == 0x28) break;
      }
      pc24 = (uint32_t)CODE_BANK << 16 | CODE_PC;
    }
    L.a = (uint16_t)rnd(); L.x = (uint16_t)rnd(); L.y = (uint16_t)rnd();
    if (rnd() & 1) { L.x = (uint16_t)(rnd() % 16); L.y = (uint16_t)(rnd() % 16); }   /* (indexed and plain addresses meet) */
    if (L.xf) { L.x &= 0xff; L.y &= 0xff; }
    L.s = (uint16_t)(0x0100 + rnd() % 0x2000);
    L.d = (rnd() & 1) ? 0 : (uint16_t)rnd();
    if (!g_rom && code[CODE_PC] != 0xdb && rnd() % 2) { L.d = 0; L.db = 0; }
    if (!(L.d == 0 && L.db == 0)) L.db = (uint8_t)(rnd() % 3 == 0 ? 0x7e : rnd() % 2 ? 0 : rnd() % 0x80);
    L.pb = (uint8_t)(pc24 >> 16);
    L.n = rnd() & 1; L.v = rnd() & 1; L.df = (rnd() % 8) == 0; L.i = rnd() & 1; L.z = rnd() & 1; L.c = rnd() & 1;
    L.pc = (uint16_t)pc24;
    if (!lift816_region_at(&R0, pc24, L.mf, L.xf, fetch, NULL, 128, kLiftCtl)) continue;
    lifted++;
    memcpy(&R1, &R0, sizeof R0);
    T1Facts F; memset(&F, 0, sizeof F);
    if (rnd() & 1) { F.known |= T1K_D; F.d = L.d; }
    if (rnd() & 1) { F.known |= T1K_DB; F.db = L.db; }
    if (!L.df && (rnd() & 1)) F.known |= T1K_BIN;
    if (rnd() & 1) { F.known |= T1K_S; const uint32_t a = rnd() % 64, b = rnd() % 64;
      F.smin = (uint16_t)(L.s >= a ? L.s - a : 0); F.smax = (uint16_t)(L.s + b > 0xffff ? 0xffff : L.s + b); }
    t1o_region(&R1, opt, &F, &map, &S);
    for (uint32_t i = 0; i < R0.n; i++) if (R0.op[i].op != LO_NOP) opsb++;
    for (uint32_t i = 0; i < R1.n; i++) if (R1.op[i].op != LO_NOP) opsa++;
    memset(&m0, 0, sizeof m0); memset(&m1, 0, sizeof m1);
    LiftCpu E0 = L, E1 = L;
    const LiftEvalResult r0 = lift816_eval(&R0, &E0, rd, wr, &m0);
    const LiftEvalResult r1 = lift816_eval(&R1, &E1, rd, wr, &m1);
    insns += r0.insns;
    char why[200] = "";
    if (memcmp(&E0, &E1, sizeof E0)) snprintf(why, sizeof why, "state: A %04x/%04x X %04x/%04x Y %04x/%04x S %04x/%04x pc %02x:%04x/%02x:%04x",
                                              E0.a, E1.a, E0.x, E1.x, E0.y, E1.y, E0.s, E1.s, E0.pb, E0.pc, E1.pb, E1.pc);
    else if (r0.how != r1.how || r0.insns != r1.insns || r0.cycles != r1.cycles)
      snprintf(why, sizeof why, "how %d/%d insns %u/%u cycles %u/%u", r0.how, r1.how, r0.insns, r1.insns, r0.cycles, r1.cycles);
    else if (r1.wram_bad) snprintf(why, sizeof why, "%u accesses marked WRAM are not", r1.wram_bad);
    else if (m0.nlog != m1.nlog) snprintf(why, sizeof why, "accesses %u/%u", m0.nlog, m1.nlog);
    else if (memcmp(m0.log, m1.log, sizeof(Acc) * (m0.nlog < MAXLOG ? m0.nlog : MAXLOG))) snprintf(why, sizeof why, "an access differs");
    if (why[0]) {
      if (fails < 5) fprintf(stderr, "FAIL test %d (%06x M%d X%d, %u insns): %s\n", t, pc24, L.mf, L.xf, r0.insns, why);
      fails++;
    }
  }
  printf("opt %#x: tests %d, lifted %ld, instructions %ld, ops %ld -> %ld (%.1f%%), folded %u, renamed %u, loads reused %u, stores forwarded %u, ROM folded %u, guards removed %u, accesses WRAM %u ROM %u other %u, failures %ld\n",
         opt, tests, lifted, insns, opsb, opsa, opsb ? 100.0 * (double)opsa / (double)opsb : 0.0, S.folded, S.nops, S.loads_reused,
         S.stores_forwarded, S.rom_folded, S.guards_removed, S.wram, S.rom, S.other, fails);
  return fails ? 1 : 0;
}
