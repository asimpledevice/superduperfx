/* The Tier 1 program's inputs on the host, shared by p_test and t1gen
 * (docs/n64/TIER1_C.md): the ROM (LoROM), the coverage runs' cov.bin (the
 * keys), facts.bin and sites.txt (the explorer's), and the T1Src callbacks
 * over them. Included once, in a tool's main file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "t1prog.h"

static uint8_t *g_rom, *g_cov; static uint32_t g_romsize, g_rommask;

static int32_t rom_off(uint32_t a) {
  const uint32_t b = (a >> 16) & 0xff, o = a & 0xffff, bb = b & 0x7f;
  if (b == 0x7e || b == 0x7f || o < 0x8000 || bb >= 0x70) return -1;
  return (int32_t)((((bb << 15) | (o & 0x7fff)) & g_rommask) % g_romsize);
}
static bool tier1(uint32_t pc24, bool m, bool x) {
  return rom_off(pc24) >= 0 && (g_cov[pc24 & 0xffffff] >> ((m ? 2 : 0) | (x ? 1 : 0)) & 1);
}

static uint8_t fetch(void *ctx, uint32_t a) { (void)ctx; const int32_t o = rom_off(a); return o >= 0 ? g_rom[o] : 0xdb; }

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

static uint8_t *load(const char *path, long *size) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(2); }
  fseek(f, 0, SEEK_END); *size = ftell(f); fseek(f, 0, SEEK_SET);
  uint8_t *b = malloc((size_t)*size);
  if (fread(b, 1, (size_t)*size, f) != (size_t)*size) { perror(path); exit(2); }
  fclose(f);
  return b;
}

/* Load the inputs (facts and sites may be NULL) and fill *src for
 * t1p_build. Exits on a bad input. */
static void t1src_open(const char *rom, const char *cov, const char *facts, const char *sites, uint32_t opt, T1Src *src) {
  static const T1Map map = { map_cls, map_rom, NULL };
  static uint32_t keys[1 << 18]; uint32_t nkeys = 0;
  long sz, csz;
  uint8_t *raw = load(rom, &sz);
  g_rom = raw + sz % 1024; g_romsize = (uint32_t)(sz - sz % 1024);
  g_rommask = 1; while (g_rommask < g_romsize) g_rommask <<= 1; g_rommask--;
  g_cov = load(cov, &csz);
  if (csz != 1 << 24) { fprintf(stderr, "cov.bin: wrong size\n"); exit(2); }
  for (uint32_t st = 0; st < 4; st++)   /* (sorted: st is the key word's top) */
    for (uint32_t a = 0; a < 1u << 24; a++)
      if (tier1(a, st & 2, st & 1) && nkeys < (1u << 18)) keys[nkeys++] = a | st << 24;
  if (facts) { long fsz; g_facts = load(facts, &fsz); g_nfacts = (uint32_t)(fsz / 16); }
  if (sites) {
    FILE *sf = fopen(sites, "r");
    if (!sf) { perror(sites); exit(2); }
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
  const T1Src s = { fetch, NULL, keys, nkeys, 0, 0, opt, g_facts ? get_facts : NULL, &map, g_nsites ? get_targets : NULL, g_facts ? get_hits : NULL };
  *src = s;
}
