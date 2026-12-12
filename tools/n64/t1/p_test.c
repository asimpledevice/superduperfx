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
 * T1_OPT: the passes (t1opt.h bits, default all, OPT_ALL; 0 for none); T1_FACTS=facts.bin, the
 * explorer's observed facts (OPT_STATE_FACTS); T1_SITES=sites.txt, its
 * computed jumps' targets (OPT_DISPATCH); most starts then satisfy the
 * start pc's facts. WRAM reads are not compared, as passes may remove them
 * (they have no side effect; writes and other reads are compared in order).
 * T1_PLANT=n builds an emitter plant (t1c.h; 11, 21, 61, 71, 81: t1opt.h) into the
 * program; the test must then fail. The temporary C is the game's code; it
 * is deleted.
 *
 * The N64 contract (t1_abi.h): while C runs, a general access (not WRAM or
 * ROM) makes the event due one time in eight; the C must then leave where
 * that access's instruction ends (checked against the reference's
 * instruction count at each access). Each call's last pc must be what
 * translated code gives the lean loop: for a call or a return, just below
 * its target; for a return stopped by the return limit, that return; else
 * the instruction run last. Half the tests have a return limit (a little
 * above the start's S): C must stop before a return that leaves S above
 * it, and never run one. The call records C makes (T1_CALL, T1_RET) must
 * be the ones the reference's calls and returns make, in order.
 * T1_NOTIME=1: C without cycle counts (the HLE draft's); cycles are then
 * not compared. T1_NOLIMIT=1: no return limit. T1_DEBUG=1: names the first
 * C call after which the state differs from the reference's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>
#include "interp816.h"
#include "lift816.h"
#include "t1prog.h"
#include "t1_abi.h"
#include "t1opt.h"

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
/* the event (the N64 contract): made due by a general access while C runs */
static int g_in_c, g_due; static uint32_t g_due_at;
static void logacc(Mem *m, uint32_t a, uint8_t v, uint8_t w) {
  if (m->nlog < MAXLOG) { m->log[m->nlog].adr = a; m->log[m->nlog].v = v; m->log[m->nlog].w = w; }
  if (g_in_c && !g_due && rom_off(a) < 0 && !(a >= 0x7E0000u && a < 0x800000u) && (hash32(m->nlog * 0x2545F491u + 7u) & 7u) == 0) { g_due = 1; g_due_at = m->nlog; }
  m->nlog++;
}
static uint8_t rd(void *ctx, uint32_t a) {
  Mem *m = ctx; a = mirror(a & 0xffffff);
  const uint8_t v = mem_get(m, a);
  /* (ROM reads, the fetches among them, and WRAM reads are not compared) */
  if (rom_off(a) < 0 && !(a >= 0x7E0000u && a < 0x800000u)) logacc(m, a, v, 0);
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
int t1_host_due(void) { return g_due; }
/* the call records and the return limit */
typedef struct { uint8_t ret, lng; uint32_t s, rpc, tgt; } Rec;
enum { MAXRECS = 1 << 16 };
static Rec g_recs[MAXRECS]; static uint32_t g_nrecs, g_ret_limit = 0xffffffffu; static int g_stopped;
void t1_host_call(uint32_t sa, int lng, uint32_t ret, uint32_t tgt) {
  if (g_nrecs < MAXRECS) { Rec r = { 0, (uint8_t)lng, sa & 0xffff, ret & 0xffffff, tgt & 0xffffff }; g_recs[g_nrecs] = r; }
  g_nrecs++;
}
void t1_host_ret(uint32_t sb, int lng) {
  if (g_nrecs < MAXRECS) { Rec r = { 1, (uint8_t)lng, sb & 0xffff, 0, 0 }; g_recs[g_nrecs] = r; }
  g_nrecs++;
}
int t1_host_ret_stop(uint32_t sb, int lng) {
  const int st = ((sb + 2u + (lng ? 1u : 0u)) & 0xffffu) > g_ret_limit;
  if (st) g_stopped = 1;
  return st;
}
uint8_t t1_host_rdr(uint32_t a) { if (rom_off(a) < 0) g_cm->wram_bad++; return rd(g_cm, a); }

/* the address map */
static int map_cls(void *ctx, uint32_t lo, uint32_t hi) {
  (void)ctx;
  if ((lo >> 16) == (hi >> 16) && rom_off(lo) >= 0 && rom_off(hi) >= 0) return T1F_ROM;
  return T1F_IO;
}
static uint8_t map_rom(void *ctx, uint32_t a) { (void)ctx; return g_rom[rom_off(a)]; }

/* the explorer's facts.bin: 16-byte records, pc24 ascending */
static uint8_t *g_facts; static uint32_t g_nfacts;
static const uint8_t *fact_rec(uint32_t pc24) {
  uint32_t lo = 0, hi = g_nfacts;
  while (lo < hi) {
    const uint32_t m = (lo + hi) / 2; const uint8_t *r = g_facts + 16 * m;
    const uint32_t a = r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16;
    if (a < pc24) lo = m + 1; else if (a > pc24) hi = m; else return r;
  }
  return NULL;
}
/* the explorer's sites.txt: computed jumps' (site, target) */
typedef struct { uint32_t site, target, hits; } Site;
static Site *g_sites; static uint32_t g_nsites;
static int site_cmp(const void *a, const void *b) {
  const Site *x = a, *y = b;
  if (x->site != y->site) return x->site < y->site ? -1 : 1;
  return x->hits > y->hits ? -1 : x->hits < y->hits ? 1 : 0;
}
static uint32_t get_targets(void *ctx, uint32_t site, uint32_t *out, uint32_t max) {
  (void)ctx;
  uint32_t lo = 0, hi = g_nsites, n = 0;
  while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (g_sites[m].site < site) lo = m + 1; else hi = m; }
  for (; lo < g_nsites && g_sites[lo].site == site && n < max; lo++) out[n++] = g_sites[lo].target;
  return n;
}
static uint32_t get_hits(void *ctx, uint32_t pc24) {
  (void)ctx;
  const uint8_t *r = fact_rec(pc24);
  return r ? (uint32_t)r[12] | (uint32_t)r[13] << 8 | (uint32_t)r[14] << 16 | (uint32_t)r[15] << 24 : 0;
}
static bool get_facts(void *ctx, uint32_t pc24, T1Facts *f) {
  (void)ctx;
  const uint8_t *r = fact_rec(pc24);
  memset(f, 0, sizeof *f);
  if (!r) return false;
  const uint8_t fl = r[3];
  if (!(fl & 2)) { f->known |= T1K_D; f->d = (uint16_t)(r[4] | r[5] << 8); }
  if (!(fl & 4)) { f->known |= T1K_DB; f->db = r[6]; }
  if (!(fl & 8)) f->known |= T1K_BIN;
  const uint16_t smin = (uint16_t)(r[8] | r[9] << 8), smax = (uint16_t)(r[10] | r[11] << 8);
  if (smax < 0x1f00 && smin <= smax) { f->known |= T1K_S; f->smin = smin; f->smax = smax; }
  return true;
}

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
  g_t1c_notime = getenv("T1_NOTIME") ? atoi(getenv("T1_NOTIME")) : 0;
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
  const uint32_t opt = getenv("T1_OPT") ? (uint32_t)strtoul(getenv("T1_OPT"), 0, 0) : OPT_ALL;   /* (all eight by default; 0: none) */
  if (getenv("T1_FACTS")) { long fsz; g_facts = load(getenv("T1_FACTS"), &fsz); g_nfacts = (uint32_t)(fsz / 16); }
  if (g_t1c_plant == 11 || g_t1c_plant == 21 || g_t1c_plant == 61 || g_t1c_plant == 71 || g_t1c_plant == 81) { g_t1o_plant = g_t1c_plant; g_t1c_plant = 0; }
  static const T1Map map = { map_cls, map_rom, NULL };
  if (getenv("T1_SITES")) {
    FILE *sf = fopen(getenv("T1_SITES"), "r");
    if (!sf) { perror("T1_SITES"); return 2; }
    unsigned a, b, c; uint32_t cap = 1024;
    g_sites = malloc(cap * sizeof *g_sites);
    while (fscanf(sf, "%x %x %x", &a, &b, &c) == 3) {
      if (g_nsites == cap) { cap *= 2; g_sites = realloc(g_sites, cap * sizeof *g_sites); }
      const uint8_t *fr = g_facts ? fact_rec(b) : NULL;
      g_sites[g_nsites].site = a; g_sites[g_nsites].target = b;
      g_sites[g_nsites].hits = fr ? (uint32_t)(fr[12] | fr[13] << 8 | fr[14] << 16 | (uint32_t)fr[15] << 24) : 0;
      g_nsites++;
    }
    fclose(sf);
    qsort(g_sites, g_nsites, sizeof *g_sites, site_cmp);
  }
  T1Src src = { fetch, NULL, keys, nkeys, 0, 0, opt, g_facts ? get_facts : NULL, &map, g_nsites ? get_targets : NULL, g_facts ? get_hits : NULL };
  if (t1p_build(&P, &src)) { fprintf(stderr, "build failed\n"); return 2; }
  char cpath[512], sopath[512], cmd[2048];
  snprintf(cpath, sizeof cpath, "%s/p_test_%d.c", tmp, (int)getpid());
  snprintf(sopath, sizeof sopath, "%s/p_test_%d.so", tmp, (int)getpid());
  FILE *f = fopen(cpath, "w");
  if (!f || t1p_emit(&P, f)) { fprintf(stderr, "emit failed\n"); return 2; }
  const long cbytes = ftell(f);
  fclose(f);
  long ops = 0; for (uint32_t i = 0; i < P.nreg; i++) for (uint32_t j = 0; j < P.reg[i].r->n; j++) ops += P.reg[i].r->op[j].op != LO_NOP;
  printf("opt %#x: Tier 1 keys %u, leaders %u, regions %u (%u with facts), functions %u, instructions lifted %u, ops %ld, C bytes %ld\n",
         opt, nkeys, P.leaders, P.nreg, P.with_facts, P.nfn, P.lifted_insns, ops, cbytes);
  if (opt & OPT_IPA_FLAGS) printf("  flag liveness: exit stores skipped %u, budget checks dropped %u\n", g_t1c_stats.stores_skipped, g_t1c_stats.budget_checks_dropped);
  if (opt & OPT_LAYOUT) printf("  layout: %u hot functions (90%% of entries), %u cold\n", P.nhot, P.nfn - P.cold_from);
  if (opt & OPT_INLINE) printf("  calls of small leaves %u, inlined %u\n", P.inline_tried, P.inlined);
  printf("  folded %u, renamed %u, loads reused %u, stores forwarded %u, ROM folded %u, guards removed %u, accesses WRAM %u ROM %u other %u\n",
         P.st.folded, P.st.nops, P.st.loads_reused, P.st.stores_forwarded, P.st.rom_folded, P.st.guards_removed, P.st.wram, P.st.rom, P.st.other);
  fflush(stdout);
  snprintf(cmd, sizeof cmd, "%s -w -shared -fPIC %s%s -o %s %s", cc, inc ? "-I" : "", inc ? inc : "", sopath, cpath);
  if (system(cmd)) { fprintf(stderr, "compile failed: %s\n", cmd); return 2; }
  void *so = dlopen(sopath, RTLD_NOW);
  if (!so) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
  const T1Entry *table = dlsym(so, "t1_table");
  const unsigned ntable = *(const unsigned *)dlsym(so, "t1_ntable");
  if (!getenv("T1_KEEP")) unlink(cpath);
  if (getenv("T1_MAP")) {   /* each lifted pc24 and its function (uint32 pairs); a region's own pcs first */
    FILE *mf = fopen(getenv("T1_MAP"), "wb");
    uint8_t *set = calloc(1u << 24, 1);
    for (int pass = 0; mf && pass < 2; pass++)
      for (uint32_t i = 0; i < P.nreg; i++) {
        const LiftRegion *r = P.reg[i].r;
        for (uint32_t k = 0; k < r->ninsn; k++) {
          const uint32_t a = r->insn_pc[k] & 0xffffff, rec[2] = { a, P.reg[i].fn };
          if (set[a] || (pass == 0 && k)) continue;
          set[a] = 1; fwrite(rec, 4, 2, mf);
        }
      }
    if (mf) fclose(mf);
    free(set);
  }
  if (getenv("T1_HEAT")) {   /* each function's entries in the coverage runs: "t1f_<n> <entries>" */
    FILE *hf = fopen(getenv("T1_HEAT"), "w");
    uint64_t *heat = calloc(P.nfn, sizeof *heat);
    for (uint32_t i = 0; i < P.nreg; i++) heat[P.reg[i].fn] += P.reg[i].hits;
    for (uint32_t i = 0; hf && i < P.nfn; i++) fprintf(hf, "t1f_%u %llu\n", i, (unsigned long long)heat[i]);
    if (hf) fclose(hf);
    free(heat);
  }
  unlink(sopath);

  Interp816 *sys = interp816_init(&ms, rd, wr), *ref = interp816_init(&mr, rd, wr);
  sys->brkHookEnabled = ref->brkHookEnabled = false;
  rs = seed * 0x9E3779B97F4A7C15ull + 1;
  long fails = 0, in_c = 0, in_interp = 0, calls = 0, hows[6] = {0}, nlast = 0;
  /* the contract's records: (access, instructions done when C left) per
   * event, (instructions done, last pc) per call; the reference's pc of
   * each instruction and the instruction each access ended in */
  enum { MAXREC = 1 << 16 };
  static uint32_t due_acc[MAXREC], due_done[MAXREC], last_done[MAXREC], last_pc[MAXREC], acc_end[MAXLOG];
  static uint8_t last_stop[MAXREC];
  static uint32_t c_lo[MAXREC], c_hi[MAXREC];
  long nrecs_checked = 0, nstops = 0;
  const int dbg = getenv("T1_DEBUG") != NULL;   /* (the first C call after which the state differs) */
  static Interp816 dbg_st[MAXREC]; static uint32_t dbg_e[MAXREC];
  const size_t nrpc = (size_t)ninsns + ((size_t)budget0 + 64) * kLiftMaxInsns * 4;
  uint32_t *rpc = malloc((nrpc + 1) * sizeof *rpc);
  uint16_t *rsp = malloc((nrpc + 1) * sizeof *rsp);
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
    { T1Facts F;   /* most starts satisfy the start's facts */
      if (g_facts && get_facts(NULL, k & 0xffffff, &F)) {   /* (each one alone, so a guard's every check is met) */
        if ((F.known & T1K_D) && rnd() % 4) st.dp = F.d;
        if ((F.known & T1K_DB) && rnd() % 4) st.db = F.db;
        if ((F.known & T1K_BIN) && rnd() % 4) st.d = false;
        if ((F.known & T1K_S) && rnd() % 4) st.sp = (uint16_t)(F.smin + rnd() % (F.smax - F.smin + 1u));
      } }
    /* the system */
    memset(&ms, 0, sizeof ms); g_cm = &ms;
    { void *m = sys->mem; Interp816ReadHandler r = sys->read; Interp816WriteHandler w = sys->write;
      *sys = st; sys->mem = m; sys->read = r; sys->write = w; sys->brkHookEnabled = false; }
    uint32_t done = 0, cyc = 0, ndue = 0, nl = 0, nc = 0;
    g_ret_limit = (rnd() & 1) ? 0xffffffffu : (uint32_t)((st.sp + rnd() % 8u) & 0xffffu);
    if (getenv("T1_NOLIMIT")) g_ret_limit = 0xffffffffu;
    g_nrecs = 0;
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
        C.last = 0xffffffffu;
        g_due = 0; g_in_c = 1; g_stopped = 0;
        const uint32_t done0 = done;
        const int how = table[e].fn(&C, table[e].entry);
        g_in_c = 0;
        from_t1(sys, &C);
        calls++; if (how >= 0 && how < 5) hows[how]++; else hows[5]++;
        done += C.insns; cyc += C.cycles; in_c += C.insns;
        if (g_due && ndue < MAXREC) { due_acc[ndue] = g_due_at; due_done[ndue++] = done; }
        if (C.insns && nl < MAXREC) { last_done[nl] = done; last_stop[nl] = (uint8_t)g_stopped; last_pc[nl++] = C.last; }
        if (C.insns && nc < MAXREC) { c_lo[nc] = done0; c_hi[nc] = done; if (dbg) { dbg_st[nc] = *sys; dbg_e[nc] = (uint32_t)e | (uint32_t)how << 28; } nc++; }
        nstops += g_stopped;
        g_due = 0;
        if (how == 2 || C.insns == 0) { cyc += (uint32_t)interp816_runOpcode(sys); done++; in_interp++; }
      } else { cyc += (uint32_t)interp816_runOpcode(sys); done++; in_interp++; }
    }
    /* the reference */
    memset(&mr, 0, sizeof mr);
    { void *m = ref->mem; Interp816ReadHandler r = ref->read; Interp816WriteHandler w = ref->write;
      *ref = st; ref->mem = m; ref->read = r; ref->write = w; ref->brkHookEnabled = false; }
    uint32_t rcyc = 0;
    for (uint32_t i = 0, ci = 0; i < done; i++) {
      while (dbg && ci < nc && c_hi[ci] <= i) {
        const Interp816 *a = &dbg_st[ci];
        if (c_hi[ci] == i && (a->a != ref->a || a->x != ref->x || a->y != ref->y || a->sp != ref->sp || a->n != ref->n || a->z != ref->z ||
            a->c != ref->c || a->v != ref->v || a->mf != ref->mf || a->xf != ref->xf || a->pc != ref->pc || a->k != ref->k)) {
          printf("debug: C call %u (key %08x how %u, instructions %u-%u) leaves A %04x/%04x X %04x/%04x Y %04x/%04x S %04x/%04x NZCV %d%d%d%d/%d%d%d%d MX %d%d/%d%d pc %02x%04x/%02x%04x\n",
                 ci, table[dbg_e[ci] & 0xfffffff].key, dbg_e[ci] >> 28, c_lo[ci], c_hi[ci], a->a, ref->a, a->x, ref->x, a->y, ref->y, a->sp, ref->sp,
                 a->n, a->z, a->c, a->v, ref->n, ref->z, ref->c, ref->v, a->mf, a->xf, ref->mf, ref->xf, a->k, a->pc, ref->k, ref->pc);
          ci = nc; break;
        }
        ci++;
      }
      const uint32_t l0 = mr.nlog;
      if (i < nrpc) { rpc[i] = (uint32_t)ref->k << 16 | ref->pc; rsp[i] = ref->sp; }
      rcyc += (uint32_t)interp816_runOpcode(ref);
      for (uint32_t j = l0; j < mr.nlog && j < MAXLOG; j++) acc_end[j] = i + 1;
    }
    if (done <= nrpc) { rpc[done] = (uint32_t)ref->k << 16 | ref->pc; rsp[done] = ref->sp; }
    char why[200] = "";
    if (sys->a != ref->a || sys->x != ref->x || sys->y != ref->y || sys->sp != ref->sp || sys->dp != ref->dp || sys->db != ref->db)
      snprintf(why, sizeof why, "regs: A %04x/%04x X %04x/%04x Y %04x/%04x S %04x/%04x D %04x/%04x DB %02x/%02x",
               sys->a, ref->a, sys->x, ref->x, sys->y, ref->y, sys->sp, ref->sp, sys->dp, ref->dp, sys->db, ref->db);
    else if (sys->n != ref->n || sys->v != ref->v || sys->mf != ref->mf || sys->xf != ref->xf || sys->d != ref->d ||
             sys->i != ref->i || sys->z != ref->z || sys->c != ref->c || sys->e != ref->e)
      snprintf(why, sizeof why, "flags NVMXDIZCE %d%d%d%d%d%d%d%d%d / %d%d%d%d%d%d%d%d%d", sys->n, sys->v, sys->mf, sys->xf, sys->d, sys->i, sys->z, sys->c, sys->e,
               ref->n, ref->v, ref->mf, ref->xf, ref->d, ref->i, ref->z, ref->c, ref->e);
    else if (sys->pc != ref->pc || sys->k != ref->k) snprintf(why, sizeof why, "pc %02x:%04x / %02x:%04x", sys->k, sys->pc, ref->k, ref->pc);
    else if (!g_t1c_notime && cyc != rcyc) snprintf(why, sizeof why, "cycles %u/%u", cyc, rcyc);
    else if (ms.nlog != mr.nlog) snprintf(why, sizeof why, "accesses %u/%u", ms.nlog, mr.nlog);
    else for (uint32_t i = 0; i < ms.nlog && i < MAXLOG; i++)
      if (ms.log[i].adr != mr.log[i].adr || ms.log[i].v != mr.log[i].v || ms.log[i].w != mr.log[i].w) {
        snprintf(why, sizeof why, "access %u: %c %06x=%02x / %c %06x=%02x", i, ms.log[i].w ? 'W' : 'R', ms.log[i].adr, ms.log[i].v,
                 mr.log[i].w ? 'W' : 'R', mr.log[i].adr, mr.log[i].v);
        break;
      }
    if (!why[0] && ms.wram_bad) snprintf(why, sizeof why, "%u accesses marked WRAM are not", ms.wram_bad);
    for (uint32_t i = 0; !why[0] && i < ndue; i++)
      if (due_acc[i] < MAXLOG && acc_end[due_acc[i]] != due_done[i])
        snprintf(why, sizeof why, "event due at access %u (instruction %u) but C left after %u", due_acc[i], acc_end[due_acc[i]], due_done[i]);
#define OPC(pc24) fetch(NULL, pc24)
#define IS_CALL(o) ((o) == 0x20 || (o) == 0x22 || (o) == 0xfc)
#define IS_RET(o) ((o) == 0x60 || (o) == 0x6b)
#define CROSSES(i) (((rsp[i] + 2u + (OPC(rpc[i]) == 0x6b)) & 0xffffu) > g_ret_limit)
    for (uint32_t i = 0; !why[0] && i < nl; i++) {
      const uint32_t d = last_done[i];
      if (d > nrpc) continue;
      const uint8_t lop = OPC(rpc[d - 1]);
      uint32_t want = rpc[d - 1];
      if (last_stop[i]) {
        want = rpc[d];
        if (!IS_RET(OPC(rpc[d])) || !CROSSES(d))
          snprintf(why, sizeof why, "stopped at %06x after %u instructions, not a return past the limit %x", rpc[d], d, g_ret_limit);
      } else if (IS_CALL(lop) || IS_RET(lop)) want = (rpc[d] & 0xff0000u) | ((rpc[d] - 1u) & 0xffffu);
      if (!why[0] && last_pc[i] != want)
        snprintf(why, sizeof why, "last pc %06x after %u instructions, reference %06x", last_pc[i], d, want);
    }
    /* the instructions C ran: no return past the limit; the call records */
    uint32_t er = 0;
    for (uint32_t c = 0; !why[0] && c < nc; c++)
      for (uint32_t i = c_lo[c]; !why[0] && i < c_hi[c] && i < nrpc; i++) {
        const uint8_t op = OPC(rpc[i]);
        if (!IS_CALL(op) && !IS_RET(op)) continue;
        if (IS_RET(op) && CROSSES(i)) { snprintf(why, sizeof why, "C ran the return at %06x (instruction %u) past the limit %x", rpc[i], i, g_ret_limit); break; }
        Rec w = { (uint8_t)IS_RET(op), (uint8_t)(op == 0x22 || op == 0x6b), IS_RET(op) ? rsp[i] : rsp[i + 1], 0, 0 };
        if (!w.ret) { w.rpc = (rpc[i] & 0xff0000u) | ((rpc[i] + (op == 0x22 ? 4u : 3u)) & 0xffffu); w.tgt = rpc[i + 1]; }
        const Rec *g = er < g_nrecs && er < MAXRECS ? &g_recs[er] : NULL;
        if (!g || g->ret != w.ret || g->lng != w.lng || g->s != w.s || g->rpc != w.rpc || g->tgt != w.tgt)
          snprintf(why, sizeof why, "call record %u (instruction %u at %06x): %s", er, i, rpc[i], g ? "differs" : "missing");
        er++;
      }
    if (!why[0] && er != g_nrecs) snprintf(why, sizeof why, "call records: %u made, %u expected", g_nrecs, er);
    nrecs_checked += er;
    nlast += nl;
    if (why[0]) {
      if (fails < 5) fprintf(stderr, "FAIL test %d (start %06x st %u, %u insns): %s\n", t, k & 0xffffff, k >> 24, done, why);
      fails++;
    }
  }
  printf("tests %d, instructions in C %ld (%.1f%%), interpreted %ld, C calls %ld (end %ld exit %ld guard %ld budget %ld event %ld other %ld), last pcs checked %ld, call records %ld, return-limit stops %ld, failures %ld\n",
         ntests, in_c, 100.0 * in_c / (double)(in_c + in_interp), in_interp, calls, hows[0], hows[1], hows[2], hows[3], hows[4], hows[5], nlast, nrecs_checked, nstops, fails);
  return fails ? 1 : 0;
}
