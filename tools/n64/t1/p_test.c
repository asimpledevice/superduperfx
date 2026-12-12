/* p_test: all of a game's Tier 1 as C (t1prog), run as a program and
 * compared with interp816.
 *
 *   T1_ROM=rom.sfc T1_COV=cov.bin p_test [TESTS] [SEED] [INSNS] [BUDGET]
 *
 * The program is built from the coverage map's Tier 1 keys, written as one
 * C file, compiled with gcc into a shared object and loaded. Each test
 * starts at a random Tier 1 key with random registers; memory is the
 * game's ROM and random RAM and I/O (the same on both sides). The system
 * under test is a dispatcher: at a key with an entry in the table it runs
 * the C function (budget BUDGET transfers), otherwise interp816 runs one
 * instruction. It runs until INSNS instructions or more have finished; the
 * reference, interp816 alone, then runs as many. Registers, flags, PB, pc,
 * E, cycles and every data access in order must be equal.
 *
 * T1_PLANT=n builds an emitter plant (t1c.h) into the program; the test
 * must then fail. The temporary C is the game's code; it is deleted. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>
#include "interp816.h"
#include "lift816.h"
#include "t1prog.h"
#include "t1_abi.h"

enum { MAXLOG = 1 << 15, HT = 1 << 16 };

typedef struct { uint32_t adr; uint8_t v; uint8_t w; } Acc;
typedef struct {
  uint32_t key[HT]; uint8_t val[HT]; uint8_t used[HT];
  Acc log[MAXLOG]; uint32_t nlog; uint32_t wram_bad;
} Mem;

static uint8_t *g_rom, *g_cov; static uint32_t g_romsize, g_rommask;
static uint64_t g_seed;
static uint32_t hash32(uint32_t x) { x ^= (uint32_t)g_seed; x *= 0x9E3779B1u; x ^= x >> 15; x *= 0x85EBCA77u; x ^= x >> 13; return x; }
static int32_t rom_off(uint32_t a) {
  const uint32_t b = (a >> 16) & 0xff, o = a & 0xffff, bb = b & 0x7f;
  if (b == 0x7e || b == 0x7f || o < 0x8000 || bb >= 0x70) return -1;
  return (int32_t)((((bb << 15) | (o & 0x7fff)) & g_rommask) % g_romsize);
}
static bool tier1(uint32_t pc24, bool m, bool x) {
  return rom_off(pc24) >= 0 && (g_cov[pc24 & 0xffffff] >> ((m ? 2 : 0) | (x ? 1 : 0)) & 1);
}
static uint32_t mirror(uint32_t a) {
  return (!(a & 0x400000u) && (a & 0xffffu) < 0x2000u) ? 0x7E0000u | (a & 0x1fffu) : a;
}
static uint8_t mem_get(Mem *m, uint32_t a) {
  const int32_t o = rom_off(a);
  if (o >= 0) return g_rom[o];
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
  if (rom_off(a) < 0) logacc(m, a, v, 0);   /* (ROM reads, the fetches among them, are not compared) */
  return v;
}
static void wr(void *ctx, uint32_t a, uint8_t v) {
  Mem *m = ctx; a = mirror(a & 0xffffff);
  logacc(m, a, v, 1);
  mem_put(m, a, v);
}
static uint8_t fetch(void *ctx, uint32_t a) { (void)ctx; const int32_t o = rom_off(a); return o >= 0 ? g_rom[o] : 0xdb; }

static Mem *g_cm;
uint8_t t1_host_rd(uint32_t a) { return rd(g_cm, a); }
void t1_host_wr(uint32_t a, uint8_t v) { wr(g_cm, a, v); }
void t1_host_wram_bad(uint32_t a) { (void)a; g_cm->wram_bad++; }

static uint64_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 11); }

static uint8_t *load(const char *path, long *size) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(2); }
  fseek(f, 0, SEEK_END); *size = ftell(f); fseek(f, 0, SEEK_SET);
  uint8_t *b = malloc((size_t)*size);
  if (fread(b, 1, (size_t)*size, f) != (size_t)*size) { perror(path); exit(2); }
  fclose(f);
  return b;
}

static void to_t1(const Interp816 *c, T1Cpu *t) {
  t->a = c->a; t->x = c->x; t->y = c->y; t->s = c->sp; t->d = c->dp; t->db = c->db; t->pb = c->k;
  t->n = c->n; t->v = c->v; t->mf = c->mf; t->xf = c->xf; t->df = c->d; t->i = c->i; t->z = c->z; t->c = c->c; t->pc = c->pc;
}
static void from_t1(Interp816 *c, const T1Cpu *t) {
  c->a = t->a; c->x = t->x; c->y = t->y; c->sp = t->s; c->dp = t->d; c->db = t->db; c->k = t->pb;
  c->n = t->n; c->v = t->v; c->mf = t->mf; c->xf = t->xf; c->d = t->df; c->i = t->i; c->z = t->z; c->c = t->c; c->pc = t->pc;
}

static Mem ms, mr;

int main(int argc, char **argv) {
  const int ntests = argc > 1 ? atoi(argv[1]) : 200;
  const uint64_t seed = argc > 2 ? strtoull(argv[2], 0, 0) : 1;
  const uint32_t ninsns = argc > 3 ? (uint32_t)atoi(argv[3]) : 3000;
  const int budget0 = argc > 4 ? atoi(argv[4]) : 64;
  const char *tmp = getenv("T1_TMP") ? getenv("T1_TMP") : "/tmp";
  const char *inc = getenv("T1_INC");
  const char *cc = getenv("T1_CC") ? getenv("T1_CC") : "gcc -O1";
  g_t1c_plant = getenv("T1_PLANT") ? atoi(getenv("T1_PLANT")) : 0;
  if (!getenv("T1_ROM") || !getenv("T1_COV")) { fprintf(stderr, "T1_ROM and T1_COV are needed\n"); return 2; }
  long sz, csz;
  uint8_t *raw = load(getenv("T1_ROM"), &sz);
  g_rom = raw + sz % 1024; g_romsize = (uint32_t)(sz - sz % 1024);
  g_rommask = 1; while (g_rommask < g_romsize) g_rommask <<= 1; g_rommask--;
  g_cov = load(getenv("T1_COV"), &csz);
  if (csz != 1 << 24) { fprintf(stderr, "cov.bin: wrong size\n"); return 2; }
  static uint32_t keys[1 << 18]; uint32_t nkeys = 0;
  for (uint32_t st = 0; st < 4; st++)   /* (sorted: st is the key word's top) */
    for (uint32_t a = 0; a < 1u << 24; a++)
      if (tier1(a, st & 2, st & 1) && nkeys < (1u << 18)) keys[nkeys++] = a | st << 24;
  /* the program */
  T1Prog P;
  T1Src src = { fetch, NULL, keys, nkeys, 0, 0 };
  if (t1p_build(&P, &src)) { fprintf(stderr, "build failed\n"); return 2; }
  char cpath[512], sopath[512], cmd[2048];
  snprintf(cpath, sizeof cpath, "%s/p_test_%d.c", tmp, (int)getpid());
  snprintf(sopath, sizeof sopath, "%s/p_test_%d.so", tmp, (int)getpid());
  FILE *f = fopen(cpath, "w");
  if (!f || t1p_emit(&P, f)) { fprintf(stderr, "emit failed\n"); return 2; }
  const long cbytes = ftell(f);
  fclose(f);
  printf("Tier 1 keys %u, leaders %u, regions %u, functions %u, instructions lifted %u, C bytes %ld\n",
         nkeys, P.leaders, P.nreg, P.nfn, P.lifted_insns, cbytes);
  fflush(stdout);
  snprintf(cmd, sizeof cmd, "%s -w -shared -fPIC %s%s -o %s %s", cc, inc ? "-I" : "", inc ? inc : "", sopath, cpath);
  if (system(cmd)) { fprintf(stderr, "compile failed: %s\n", cmd); return 2; }
  void *so = dlopen(sopath, RTLD_NOW);
  if (!so) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
  const T1Entry *table = dlsym(so, "t1_table");
  const unsigned ntable = *(const unsigned *)dlsym(so, "t1_ntable");
  if (!getenv("T1_KEEP")) unlink(cpath);
  unlink(sopath);

  Interp816 *sys = interp816_init(&ms, rd, wr), *ref = interp816_init(&mr, rd, wr);
  sys->brkHookEnabled = ref->brkHookEnabled = false;
  rs = seed * 0x9E3779B97F4A7C15ull + 1;
  long fails = 0, in_c = 0, in_interp = 0, calls = 0, hows[5] = {0};
  for (int t = 0; t < ntests; t++) {
    g_seed = seed * 1000003u + (uint64_t)t;
    const uint32_t k = keys[rnd() % nkeys];
    Interp816 st;
    memset(&st, 0, sizeof st);
    st.mf = k >> 25 & 1; st.xf = k >> 24 & 1;
    st.a = (uint16_t)rnd(); st.x = (uint16_t)rnd(); st.y = (uint16_t)rnd();
    if (st.xf) { st.x &= 0xff; st.y &= 0xff; }
    st.sp = (uint16_t)(0x0100 + rnd() % 0x1e00);
    st.dp = (rnd() & 1) ? 0 : (uint16_t)rnd();
    st.db = (uint8_t)(rnd() & 1 ? (k >> 16) & 0xff : rnd() % 0x7e); st.k = (uint8_t)(k >> 16);
    st.n = rnd() & 1; st.v = rnd() & 1; st.d = (rnd() % 8) == 0; st.i = rnd() & 1; st.z = rnd() & 1; st.c = rnd() & 1;
    st.pc = (uint16_t)k;
    /* the system */
    memset(&ms, 0, sizeof ms); g_cm = &ms;
    { void *m = sys->mem; Interp816ReadHandler r = sys->read; Interp816WriteHandler w = sys->write;
      *sys = st; sys->mem = m; sys->read = r; sys->write = w; sys->brkHookEnabled = false; }
    uint32_t done = 0, cyc = 0;
    while (done < ninsns) {
      int e = -1;
      if (!sys->e && !sys->stopped && !sys->waiting) {
        const uint32_t kw = t1_kw((uint32_t)sys->k << 16 | sys->pc, sys->mf, sys->xf);
        uint32_t lo = 0, hi = ntable;
        while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (table[m].key < kw) lo = m + 1; else hi = m; }
        if (lo < ntable && table[lo].key == kw) e = (int)lo;
      }
      if (e >= 0) {
        T1Cpu C; memset(&C, 0, sizeof C);
        to_t1(sys, &C); C.budget = budget0;
        const int how = table[e].fn(&C, table[e].entry);
        from_t1(sys, &C);
        calls++; if (how >= 0 && how < 4) hows[how]++; else hows[4]++;
        done += C.insns; cyc += C.cycles; in_c += C.insns;
        if (how == 2 || C.insns == 0) { cyc += (uint32_t)interp816_runOpcode(sys); done++; in_interp++; }
      } else { cyc += (uint32_t)interp816_runOpcode(sys); done++; in_interp++; }
    }
    /* the reference */
    memset(&mr, 0, sizeof mr);
    { void *m = ref->mem; Interp816ReadHandler r = ref->read; Interp816WriteHandler w = ref->write;
      *ref = st; ref->mem = m; ref->read = r; ref->write = w; ref->brkHookEnabled = false; }
    uint32_t rcyc = 0;
    for (uint32_t i = 0; i < done; i++) rcyc += (uint32_t)interp816_runOpcode(ref);
    char why[200] = "";
    if (sys->a != ref->a || sys->x != ref->x || sys->y != ref->y || sys->sp != ref->sp || sys->dp != ref->dp || sys->db != ref->db)
      snprintf(why, sizeof why, "regs: A %04x/%04x X %04x/%04x Y %04x/%04x S %04x/%04x D %04x/%04x DB %02x/%02x",
               sys->a, ref->a, sys->x, ref->x, sys->y, ref->y, sys->sp, ref->sp, sys->dp, ref->dp, sys->db, ref->db);
    else if (sys->n != ref->n || sys->v != ref->v || sys->mf != ref->mf || sys->xf != ref->xf || sys->d != ref->d ||
             sys->i != ref->i || sys->z != ref->z || sys->c != ref->c || sys->e != ref->e)
      snprintf(why, sizeof why, "flags");
    else if (sys->pc != ref->pc || sys->k != ref->k) snprintf(why, sizeof why, "pc %02x:%04x / %02x:%04x", sys->k, sys->pc, ref->k, ref->pc);
    else if (cyc != rcyc) snprintf(why, sizeof why, "cycles %u/%u", cyc, rcyc);
    else if (ms.nlog != mr.nlog) snprintf(why, sizeof why, "accesses %u/%u", ms.nlog, mr.nlog);
    else for (uint32_t i = 0; i < ms.nlog && i < MAXLOG; i++)
      if (ms.log[i].adr != mr.log[i].adr || ms.log[i].v != mr.log[i].v || ms.log[i].w != mr.log[i].w) {
        snprintf(why, sizeof why, "access %u: %c %06x=%02x / %c %06x=%02x", i, ms.log[i].w ? 'W' : 'R', ms.log[i].adr, ms.log[i].v,
                 mr.log[i].w ? 'W' : 'R', mr.log[i].adr, mr.log[i].v);
        break;
      }
    if (!why[0] && ms.wram_bad) snprintf(why, sizeof why, "%u accesses marked WRAM are not", ms.wram_bad);
    if (why[0]) {
      if (fails < 5) fprintf(stderr, "FAIL test %d (start %06x st %u, %u insns): %s\n", t, k & 0xffffff, k >> 24, done, why);
      fails++;
    }
  }
  printf("tests %d, instructions in C %ld (%.1f%%), interpreted %ld, C calls %ld (end %ld exit %ld guard %ld budget %ld other %ld), failures %ld\n",
         ntests, in_c, 100.0 * in_c / (double)(in_c + in_interp), in_interp, calls, hows[0], hows[1], hows[2], hows[3], hows[4], fails);
  return fails ? 1 : 0;
}
