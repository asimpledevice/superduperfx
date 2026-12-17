/* c_test: differential test of the IR-to-C back end (t1c.c).
 *
 * Random native-mode programs (no game code or data; short branches, so
 * routines loop and join) start at $C0:8000. A routine is gathered from the
 * entry: every region exit whose target key (pc, M, X) is known is lifted and
 * added, up to 32 regions. t1c writes each routine as a C function; a batch
 * of them is compiled with gcc into a shared object and loaded. Each routine
 * then runs three ways from the same state and memory:
 *   the C function; the stepping driver over lift816_eval (t1_abi.h);
 *   interp816 for as many instructions as the driver finished.
 * Registers, flags, pc, how it left, instructions, cycles, every data access
 * in order and the WRAM checks must all be equal.
 *
 *   c_test [TESTS] [SEED] [PLANT] [BUDGET]
 * PLANT 1..4 builds a deliberate error into the emitter (t1c.h); the test
 * must then fail.
 *
 * Game mode (T1_ROM=rom.sfc T1_COV=cov.bin, a LoROM game and its coverage
 * map from tools/n64/coverage): routines start at random Tier 1 keys (ROM
 * instructions that ran, at a width they ran with) and gather only Tier 1
 * keys; registers and RAM are random, the ROM is the game's. Nothing from
 * the game is written anywhere but the temporary C, which is deleted.
 * T1_STATS=1 instead lifts every Tier 1 key once and prints counts.
 * T1_ALL=out.c instead writes all of Tier 1 as C, for size measurements:
 * a region for each key no earlier region runs into, one function each (no
 * gotos between functions). The file is the game's code: keep it out of the
 * repository. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>
#include "interp816.h"
#include "lift816.h"
#include "t1c.h"
#include "t1_abi.h"

enum { CODE_BANK = 0xC0, CODE_PC = 0x8000, WIN0 = 0x7f00, WIN1 = 0x8200, MAXLOG = 8192, HT = 1 << 15,
       MAXREG = 32, BATCH = 400 };

typedef struct { uint32_t adr; uint8_t v; uint8_t w; } Acc;
typedef struct {
  uint32_t key[HT]; uint8_t val[HT]; uint8_t used[HT];
  Acc log[MAXLOG]; uint32_t nlog; uint32_t wram_bad;
} Mem;

static uint8_t code[0x10000];
/* game mode */
static uint8_t *g_rom, *g_cov; static uint32_t g_romsize, g_rommask;
static int32_t rom_off(uint32_t a) {
  const uint32_t b = (a >> 16) & 0xff, o = a & 0xffff, bb = b & 0x7f;
  if (b == 0x7e || b == 0x7f || o < 0x8000 || bb >= 0x70) return -1;   /* (LoROM; SRAM and its banks excluded) */
  return (int32_t)((((bb << 15) | (o & 0x7fff)) & g_rommask) % g_romsize);
}
static bool tier1(uint32_t pc24, bool m, bool x) {
  return g_cov && rom_off(pc24) >= 0 && (g_cov[pc24 & 0xffffff] >> ((m ? 2 : 0) | (x ? 1 : 0)) & 1);
}
static uint64_t g_seed;
static uint32_t hash32(uint32_t x) { x ^= (uint32_t)g_seed; x *= 0x9E3779B1u; x ^= x >> 15; x *= 0x85EBCA77u; x ^= x >> 13; return x; }
static uint32_t mirror(uint32_t a) {
  return (!(a & 0x400000u) && (a & 0xffffu) < 0x2000u) ? 0x7E0000u | (a & 0x1fffu) : a;
}
static uint8_t mem_get(Mem *m, uint32_t a) {
  if (g_rom) { const int32_t o = rom_off(a); if (o >= 0) return g_rom[o]; }
  else if ((a >> 16) == CODE_BANK) return code[a & 0xffff];
  uint32_t h = (a * 2654435761u) & (HT - 1);
  while (m->used[h]) { if (m->key[h] == a) return m->val[h]; h = (h + 1) & (HT - 1); }
  return (uint8_t)hash32(a);
}
static void mem_put(Mem *m, uint32_t a, uint8_t v) {
  if (g_rom ? rom_off(a) >= 0 : (a >> 16) == CODE_BANK) return;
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
  /* (the program's bytes are not compared: the reference's fetches come here too) */
  if (g_rom ? rom_off(a) < 0 : !(a >= ((uint32_t)CODE_BANK << 16 | WIN0) && a < ((uint32_t)CODE_BANK << 16 | WIN1))) logacc(m, a, v, 0);
  return v;
}
static void wr(void *ctx, uint32_t a, uint8_t v) {
  Mem *m = ctx; a = mirror(a & 0xffffff);
  logacc(m, a, v, 1);
  mem_put(m, a, v);
}
static uint8_t fetch(void *ctx, uint32_t a) {
  (void)ctx;
  if (g_rom) { const int32_t o = rom_off(a); return o >= 0 ? g_rom[o] : 0xdb; }
  return code[a & 0xffff];
}

/* the C side's memory */
static Mem *g_cm;
uint8_t t1_host_rd(uint32_t a) { return rd(g_cm, a); }
void t1_host_wr(uint32_t a, uint8_t v) { wr(g_cm, a, v); }
void t1_host_wram_bad(uint32_t a) { (void)a; g_cm->wram_bad++; }
int t1_host_due(void) { return 0; }
uint32_t t1_host_latch;
void t1_host_word(uint32_t lo, uint32_t hi) { (void)lo; (void)hi; }
int t1_host_back(uint32_t t, uint16_t a, uint16_t x, uint16_t y) { (void)t; (void)a; (void)x; (void)y; return 1; }
void t1_host_call(uint32_t s, int lng, uint32_t ret, uint32_t tgt) { (void)s; (void)lng; (void)ret; (void)tgt; }
void t1_host_ret(uint32_t s, int lng) { (void)s; (void)lng; }
int t1_host_ret_stop(uint32_t s, int lng) { (void)s; (void)lng; return 0; }
uint8_t t1_host_rdr(uint32_t a) { return rd(g_cm, a); }

static uint64_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 11); }

static uint32_t g_assume;   /* T1_CTL=1: kLiftCtl */
static bool usable(uint8_t op) {
  switch (op) {
    case 0x00: case 0x02: case 0x40: case 0x44: case 0x54: case 0xcb: case 0xdb: case 0xfb:
      return false;
    case 0x20: case 0x22: case 0x4c: case 0x5c: case 0x6c: case 0x7c: case 0xdc: case 0xfc:
    case 0x60: case 0x6b: case 0x80: case 0x82:
      return (g_assume & kLiftCtl) != 0;
    default: return true;
  }
}
static bool is_branch(uint8_t op) { return (op & 0x1f) == 0x10; }

typedef struct {
  uint8_t win[WIN1 - WIN0];
  LiftCpu st;
  T1Key key[MAXREG];
  uint32_t n;
  bool skip;
} Test;

static LiftRegion R[MAXREG];
static const LiftRegion *RP[MAXREG];

/* the target key of an exit, if its widths are known */
static bool exit_key(const LiftRegion *r, const T1Key *k0, const LiftOp *o, T1Key *out) {
  const LiftSnap *s = &r->snap[o->c];
  const LiftOp *m = &r->op[s->r[LR_MF]], *x = &r->op[s->r[LR_XF]];
  if (m->op != LO_CONST || x->op != LO_CONST) return false;
  if (o->op == LO_JUMP) {
    if (r->op[o->a].op != LO_CONST) return false;
    out->pc24 = r->op[o->a].k & 0xffffff;
  } else out->pc24 = (k0->pc24 & 0xff0000u) | (o->k & 0xffff); out->mf = m->k & 1; out->xf = x->k & 1;
  return true;
}
static int find(const Test *t, const T1Key *k) {
  for (uint32_t j = 0; j < t->n; j++)
    if (t->key[j].pc24 == k->pc24 && t->key[j].mf == k->mf && t->key[j].xf == k->xf) return (int)j;
  return -1;
}
/* gather the routine from the entry; lifts into R */
static void gather(Test *t) {
  t->n = 1;
  for (uint32_t i = 0; i < t->n; i++) {
    const uint32_t got = lift816_region_at(&R[i], t->key[i].pc24, t->key[i].mf, t->key[i].xf, fetch, NULL, 128, g_assume);
    if (!got) { if (i == 0) { t->skip = true; return; } t->n = i; break; }
    for (uint32_t j = 0; j < R[i].n && t->n < MAXREG; j++) {
      const LiftOp *o = &R[i].op[j];
      if (o->op != LO_EXITIF && o->op != LO_END && o->op != LO_JUMP) continue;
      T1Key k;
      if (!exit_key(&R[i], &t->key[i], o, &k) || find(t, &k) >= 0) continue;
      if (g_rom && !tier1(k.pc24, k.mf, k.xf)) continue;
      /* only keys whose first instruction lifts */
      static LiftRegion probe;
      if (!lift816_region_at(&probe, k.pc24, k.mf, k.xf, fetch, NULL, 1, g_assume)) continue;
      t->key[t->n++] = k;
    }
  }
}
static void lift_all(const Test *t) {
  for (uint32_t i = 0; i < t->n; i++) {
    lift816_region_at(&R[i], t->key[i].pc24, t->key[i].mf, t->key[i].xf, fetch, NULL, 128, g_assume);
    RP[i] = &R[i];
  }
}
static void put_code(const Test *t) { if (g_rom) return; memset(code, 0xdb, sizeof code); memcpy(code + WIN0, t->win, sizeof t->win); }

static Test tests[BATCH];

static uint8_t *load(const char *path, long *size) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(2); }
  fseek(f, 0, SEEK_END); *size = ftell(f); fseek(f, 0, SEEK_SET);
  uint8_t *b = malloc((size_t)*size);
  if (fread(b, 1, (size_t)*size, f) != (size_t)*size) { perror(path); exit(2); }
  fclose(f);
  return b;
}
static Mem mi, me, mc;

int main(int argc, char **argv) {
  const int ntests = argc > 1 ? atoi(argv[1]) : 4000;
  const uint64_t seed = argc > 2 ? strtoull(argv[2], 0, 0) : 1;
  g_t1c_plant = argc > 3 ? atoi(argv[3]) : 0;
  const int budget0 = argc > 4 ? atoi(argv[4]) : 40;
  const char *tmp = getenv("T1_TMP") ? getenv("T1_TMP") : "/tmp";
  const char *inc = getenv("T1_INC");   /* -I for t1_abi.h */
  if (getenv("T1_CTL") && atoi(getenv("T1_CTL"))) g_assume |= kLiftCtl;
  rs = seed * 0x9E3779B97F4A7C15ull + 1;
  static uint8_t ops[256]; int nops = 0;
  for (int i = 0; i < 256; i++) if (usable((uint8_t)i)) ops[nops++] = (uint8_t)i;
  static uint32_t keys[1 << 18]; uint32_t nkeys = 0;   /* Tier 1 keys: pc24 | st << 24 */
  if (getenv("T1_ROM")) {
    long sz, csz;
    uint8_t *raw = load(getenv("T1_ROM"), &sz);
    g_rom = raw + sz % 1024; g_romsize = (uint32_t)(sz - sz % 1024);
    g_rommask = 1; while (g_rommask < g_romsize) g_rommask <<= 1; g_rommask--;
    g_cov = load(getenv("T1_COV"), &csz);
    if (csz != 1 << 24) { fprintf(stderr, "cov.bin: wrong size\n"); return 2; }
    for (uint32_t a = 0; a < 1u << 24; a++)
      for (int st = 0; st < 4; st++)
        if (tier1(a, st & 2, st & 1) && nkeys < (1u << 18)) keys[nkeys++] = a | (uint32_t)st << 24;
    printf("Tier 1 keys: %u\n", nkeys);
    if (getenv("T1_STATS")) {
      long lifted = 0, ins = 0, ops = 0, full = 0;
      static uint32_t hist[8];
      for (uint32_t i = 0; i < nkeys; i++) {
        const uint32_t n = lift816_region_at(&R[0], keys[i] & 0xffffff, keys[i] >> 25 & 1, keys[i] >> 24 & 1, fetch, NULL, 128, g_assume);
        if (!n) continue;
        lifted++; ins += n; ops += R[0].n; if (n == 128) full++;
        hist[n < 2 ? 0 : n < 4 ? 1 : n < 8 ? 2 : n < 16 ? 3 : n < 32 ? 4 : n < 64 ? 5 : n < 128 ? 6 : 7]++;
      }
      printf("keys whose first instruction lifts %ld (%.1f%%), instructions per region %.1f, ops %.1f, at the 128 limit %ld\n",
             lifted, 100.0 * lifted / nkeys, (double)ins / lifted, (double)ops / lifted, full);
      printf("instructions per region: 1 %u, 2-3 %u, 4-7 %u, 8-15 %u, 16-31 %u, 32-63 %u, 64-127 %u, 128 %u\n",
             hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7]);
      return 0;
    }
    if (getenv("T1_ALL")) {
      FILE *f = fopen(getenv("T1_ALL"), "w");
      if (!f) { perror(getenv("T1_ALL")); return 2; }
      fprintf(f, "#include \"t1_abi.h\"\n");
      static uint8_t covered[1 << 24];
      long nreg = 0, ins = 0, ops = 0;
      for (uint32_t i = 0; i < nkeys; i++) {
        const uint32_t a = keys[i] & 0xffffff, st = keys[i] >> 24;
        if (covered[a] >> st & 1) continue;
        T1Key k = { a, (uint8_t)(st >> 1 & 1), (uint8_t)(st & 1) };
        const uint32_t n = lift816_region_at(&R[0], a, k.mf, k.xf, fetch, NULL, 128, g_assume);
        if (!n) continue;
        /* the instructions it runs into at the same widths (until a REP, SEP or PLP) */
        for (uint32_t j = 0; j < R[0].ninsn; j++) {
          const uint32_t ip = R[0].insn_pc[j] & 0xffffff;
          covered[ip] |= (uint8_t)(1u << st);
          const uint8_t op = fetch(NULL, ip);
          if (op == 0xc2 || op == 0xe2 || op == 0x28) break;
        }
        RP[0] = &R[0];
        char name[32]; snprintf(name, sizeof name, "t1_%06x_%u", a, st);
        if (t1c_routine(f, name, RP, &k, 1)) { fprintf(stderr, "emitter refused %06x\n", a); continue; }
        nreg++; ins += n; ops += R[0].n;
      }
      printf("regions %ld, instructions %ld, ops %ld, C bytes %ld\n", nreg, ins, ops, ftell(f));
      fclose(f);
      return 0;
    }
  }
  Interp816 *cpu = interp816_init(&mi, rd, wr);
  cpu->brkHookEnabled = false;
  long fails = 0, run = 0, regions = 0, transfers = 0, insns = 0, hows[4] = {0, 0, 0, 0}, lines = 0;
  char cpath[512], sopath[512], cmd[2048];
  snprintf(cpath, sizeof cpath, "%s/c_test_%d.c", tmp, (int)getpid());
  snprintf(sopath, sizeof sopath, "%s/c_test_%d.so", tmp, (int)getpid());
  for (int b0 = 0; b0 < ntests; b0 += BATCH) {
    const int nb = ntests - b0 < BATCH ? ntests - b0 : BATCH;
    FILE *f = fopen(cpath, "w");
    if (!f) { perror(cpath); return 2; }
    fprintf(f, "#include \"t1_abi.h\"\n");
    for (int ti = 0; ti < nb; ti++) {
      Test *t = &tests[ti];
      memset(t, 0, sizeof *t);
      if (g_rom) {
        const uint32_t k = keys[rnd() % nkeys];
        LiftCpu *L = &t->st;
        L->mf = k >> 25 & 1; L->xf = k >> 24 & 1;
        L->a = (uint16_t)rnd(); L->x = (uint16_t)rnd(); L->y = (uint16_t)rnd();
        if (L->xf) { L->x &= 0xff; L->y &= 0xff; }
        L->s = (uint16_t)(0x0100 + rnd() % 0x1e00);
        L->d = (rnd() & 1) ? (uint16_t)(rnd() & 0xff00) : (uint16_t)rnd();
        L->db = (uint8_t)(rnd() & 1 ? (k >> 16) & 0xff : rnd() % 0x7e); L->pb = (uint8_t)(k >> 16);
        L->n = rnd() & 1; L->v = rnd() & 1; L->df = (rnd() % 8) == 0; L->i = rnd() & 1; L->z = rnd() & 1; L->c = rnd() & 1;
        L->pc = (uint16_t)k;
        t->key[0].pc24 = k & 0xffffff; t->key[0].mf = L->mf; t->key[0].xf = L->xf;
        gather(t);
        if (t->skip) continue;
        lift_all(t);
        char name[32]; snprintf(name, sizeof name, "t%d", ti);
        if (t1c_routine(f, name, RP, t->key, t->n)) { fprintf(stderr, "emitter refused test %d\n", b0 + ti); fails++; t->skip = true; }
        continue;
      }
      memset(code, 0xdb, sizeof code);
      const int len = 1 + rnd() % 60;
      const bool mf0 = rnd() & 1, xf0 = rnd() & 1;
      bool gm = mf0, gx = xf0;
      uint32_t p = CODE_PC, starts[64];
      for (int i = 0; i < len; i++) {
        const uint32_t p0 = p;
        uint8_t op = ops[rnd() % nops];
        if (op == 0xf8 && rnd() % 4) op = 0xea;
        /* more width changes, so loops meet one pc with two widths */
        if (rnd() % 8 == 0) op = (rnd() & 1) ? 0xc2 : 0xe2;
        const int n = lift816_oplen(op, gm, gx);
        code[p++] = op;
        for (int k = 0; k < n; k++) code[p++] = (uint8_t)rnd();
        if (is_branch(op)) code[p - 1] = (uint8_t)(int8_t)((int)(rnd() % 97) - 48);
        /* half the absolute jumps and calls go to an earlier instruction */
        if ((op == 0x4c || op == 0x20 || op == 0x5c || op == 0x22) && i && rnd() % 2) {
          const uint32_t to = starts[rnd() % (uint32_t)i];
          code[p0 + 1] = (uint8_t)to; code[p0 + 2] = (uint8_t)(to >> 8);
          if (op == 0x5c || op == 0x22) code[p0 + 3] = CODE_BANK;
        }
        if ((op == 0xc2 || op == 0xe2) && rnd() % 2) code[p - 1] = (uint8_t)(0x10 << (rnd() % 2));
        /* half the branches go back to an earlier instruction (loops) */
        if (is_branch(op) && i && rnd() % 2) {
          const uint32_t to = starts[rnd() % (uint32_t)i];
          if (p - to <= 128) code[p - 1] = (uint8_t)(int8_t)-(int)(p - to);
        }
        starts[i] = p0;
        if (op == 0xc2) { if (code[p - 1] & 0x20) gm = false; if (code[p - 1] & 0x10) gx = false; }
        if (op == 0xe2) { if (code[p - 1] & 0x20) gm = true; if (code[p - 1] & 0x10) gx = true; }
        if (op == 0x28) break;
      }
      memcpy(t->win, code + WIN0, sizeof t->win);
      LiftCpu *L = &t->st;
      L->mf = mf0; L->xf = xf0;
      L->a = (uint16_t)rnd(); L->x = (uint16_t)rnd(); L->y = (uint16_t)rnd();
      if (L->xf) { L->x &= 0xff; L->y &= 0xff; }
      L->s = (uint16_t)(0x0100 + rnd() % 0x1e00);
      L->d = (rnd() & 1) ? (uint16_t)(rnd() & 0xff00) : (uint16_t)rnd();
      L->db = (uint8_t)(rnd() % 0x7e); L->pb = CODE_BANK;
      L->n = rnd() & 1; L->v = rnd() & 1; L->df = (rnd() % 8) == 0; L->i = rnd() & 1; L->z = rnd() & 1; L->c = rnd() & 1;
      L->pc = CODE_PC;
      t->key[0].pc24 = (uint32_t)CODE_BANK << 16 | CODE_PC; t->key[0].mf = mf0; t->key[0].xf = xf0;
      gather(t);
      if (t->skip) continue;
      lift_all(t);
      char name[32]; snprintf(name, sizeof name, "t%d", ti);
      if (t1c_routine(f, name, RP, t->key, t->n)) { fprintf(stderr, "emitter refused test %d\n", b0 + ti); fails++; t->skip = true; }
    }
    lines += ftell(f);
    fclose(f);
    snprintf(cmd, sizeof cmd, "gcc -O2 -w -shared -fPIC %s%s -o %s %s", inc ? "-I" : "", inc ? inc : "", sopath, cpath);
    if (system(cmd)) { fprintf(stderr, "gcc failed: %s\n", cmd); return 2; }
    void *so = dlopen(sopath, RTLD_NOW);
    if (!so) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
    for (int ti = 0; ti < nb; ti++) {
      Test *t = &tests[ti];
      if (t->skip) continue;
      char name[32]; snprintf(name, sizeof name, "t%d", ti);
      int (*fn)(T1Cpu *) = (int (*)(T1Cpu *))dlsym(so, name);
      if (!fn) { fprintf(stderr, "no %s\n", name); return 2; }
      put_code(t);
      lift_all(t);
      g_seed = seed * 1000003u + (uint64_t)(b0 + ti);
      run++; regions += t->n;
      /* the driver over the evaluator */
      memset(&me, 0, sizeof me);
      LiftCpu E = t->st;
      uint32_t ei = 0, ecyc = 0, eins = 0, ewb = 0; int ehow; int32_t eb = budget0;
      for (uint32_t cur = 0;;) {
        LiftEvalResult er = lift816_eval(&R[cur], &E, rd, wr, &me);
        eins += er.insns; ecyc += er.cycles; ewb += er.wram_bad;
        if (er.how == 2) { ehow = 2; break; }
        /* (a jump goes on only to a constant target) */
        if (R[cur].op[er.at].op == LO_JUMP && R[cur].op[R[cur].op[er.at].a].op != LO_CONST) { ehow = er.how; break; }
        T1Key k = { (uint32_t)E.pb << 16 | E.pc, E.mf, E.xf };
        const int j = find(t, &k);
        if (j < 0) { ehow = er.how; break; }
        if (--eb < 0) { ehow = 3; break; }
        cur = (uint32_t)j; ei++;
      }
      transfers += ei; hows[ehow]++; insns += eins;
      /* the C */
      memset(&mc, 0, sizeof mc); g_cm = &mc;
      T1Cpu C = { t->st.a, t->st.x, t->st.y, t->st.s, t->st.d, t->st.db, t->st.pb,
                  t->st.n, t->st.v, t->st.mf, t->st.xf, t->st.df, t->st.i, t->st.z, t->st.c, t->st.pc, 0, 0, budget0 };
      const int chow = fn(&C);
      /* the reference */
      memset(&mi, 0, sizeof mi);
      const LiftCpu *L = &t->st;
      cpu->a = L->a; cpu->x = L->x; cpu->y = L->y; cpu->sp = L->s; cpu->dp = L->d; cpu->db = L->db; cpu->k = L->pb;
      cpu->pc = L->pc; cpu->e = false;
      cpu->n = L->n; cpu->v = L->v; cpu->mf = L->mf; cpu->xf = L->xf; cpu->d = L->df; cpu->i = L->i; cpu->z = L->z; cpu->c = L->c;
      cpu->nmiWanted = cpu->irqWanted = cpu->waiting = cpu->stopped = false;
      uint32_t icyc = 0;
      for (uint32_t i = 0; i < eins; i++) icyc += (uint32_t)interp816_runOpcode(cpu);
      char why[200] = "";
      if (chow != ehow) snprintf(why, sizeof why, "how C %d / eval %d", chow, ehow);
      else if (C.a != E.a || C.x != E.x || C.y != E.y || C.s != E.s || C.d != E.d || C.db != E.db)
        snprintf(why, sizeof why, "regs C/eval: A %04x/%04x X %04x/%04x Y %04x/%04x S %04x/%04x D %04x/%04x DB %02x/%02x",
                 C.a, E.a, C.x, E.x, C.y, E.y, C.s, E.s, C.d, E.d, C.db, E.db);
      else if (C.n != E.n || C.v != E.v || C.mf != E.mf || C.xf != E.xf || C.df != E.df || C.i != E.i || C.z != E.z || C.c != E.c)
        snprintf(why, sizeof why, "flags C/eval");
      else if (C.pc != E.pc || C.pb != E.pb) snprintf(why, sizeof why, "pc C %02x:%04x / eval %02x:%04x", C.pb, C.pc, E.pb, E.pc);
      else if (C.insns != eins || C.cycles != ecyc) snprintf(why, sizeof why, "insns %u/%u cycles %u/%u", C.insns, eins, C.cycles, ecyc);
      else if (C.budget != eb && ehow == 3) snprintf(why, sizeof why, "budget %d/%d", C.budget, eb);
      else if (mc.wram_bad != ewb) snprintf(why, sizeof why, "wram %u/%u", mc.wram_bad, ewb);
      else if (mc.nlog != me.nlog) snprintf(why, sizeof why, "accesses C %u / eval %u", mc.nlog, me.nlog);
      else if (memcmp(mc.log, me.log, sizeof(Acc) * (mc.nlog < MAXLOG ? mc.nlog : MAXLOG)))
        snprintf(why, sizeof why, "an access differs (C/eval)");
      /* the evaluator against the reference */
      else if (cpu->a != E.a || cpu->x != E.x || cpu->y != E.y || cpu->sp != E.s || cpu->dp != E.d || cpu->db != E.db ||
               cpu->n != E.n || cpu->v != E.v || cpu->mf != E.mf || cpu->xf != E.xf || cpu->d != E.df || cpu->i != E.i ||
               cpu->z != E.z || cpu->c != E.c || cpu->pc != E.pc || cpu->k != E.pb)
        snprintf(why, sizeof why, "eval/interp state");
      else if (icyc != ecyc) snprintf(why, sizeof why, "cycles interp %u / eval %u", icyc, ecyc);
      else if (mi.nlog != me.nlog || memcmp(mi.log, me.log, sizeof(Acc) * (mi.nlog < MAXLOG ? mi.nlog : MAXLOG)))
        snprintf(why, sizeof why, "accesses interp/eval");
      if (why[0]) {
        if (fails < 5) fprintf(stderr, "FAIL test %d (%u regions, %u transfers, how %d): %s\n", b0 + ti, t->n, ei, ehow, why);
        fails++;
      }
    }
    dlclose(so);
  }
  unlink(cpath); unlink(sopath);
  printf("routines %ld, regions %ld (%.1f each), transfers %ld, instructions %ld, left by end %ld exit %ld guard %ld budget %ld, C bytes %ld, failures %ld\n",
         run, regions, run ? (double)regions / run : 0.0, transfers, insns, hows[0], hows[1], hows[2], hows[3], lines, fails);
  return fails ? 1 : 0;
}
