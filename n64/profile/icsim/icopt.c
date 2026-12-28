/* icopt CONFIG OUT: I-cache positions for a set of functions, all together,
 * from code-line traces (icsim's format), by descent: each function in turn
 * goes to the line of the 512 where the traces miss least, the others held,
 * until a round gains nothing to speak of. Only the position modulo the
 * cache's 16 KB is chosen; the addresses are the packer's.
 *
 * CONFIG, a line each:
 *   trace WEIGHT FILE UNITS   UNITS: lines "lo hi name" (hex, physical), where
 *                             the functions were in that build; WEIGHT 0: held
 *                             out, only reported
 *   start NAME LINE           where to begin (otherwise where the first trace
 *                             that has the function had it)
 *   fix NAME                  not moved
 *   data                      the data cache instead (16-byte lines, 8 KB): traces
 *                             as dcache_sim.c's, units variables. Before the traces
 *   rounds N | seed N         (seed: the order of the functions, shuffled)
 * OUT: lines "name line". */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LINES (1u << 19)
static int g_shift = 5;   /* a line's bytes, log 2 */
#define PHYS(a) ((a) & 0x7fffffu)
#define MAXU 8192
#define MAXT 32
typedef struct { uint32_t set_or_off; int16_t unit; } Acc;   /* unit -1: fixed code, its set; else the line in the unit */
typedef struct { double w; char file[256], units[256]; Acc *a; uint32_t *line; size_t n; uint64_t base, now; uint32_t *uses; } Trace;
static Trace T[MAXT]; static int nt;
static char *name[MAXU]; static int pos[MAXU], len[MAXU], fixed[MAXU]; static int nu;
static int find(const char *s, int make) {
  static int16_t h[65536]; static int init;
  if (!init) { init = 1; memset(h, 0xff, sizeof h); }
  uint32_t x = 2166136261u;
  for (const char *p = s; *p; p++) x = (x ^ (uint8_t)*p) * 16777619u;
  for (x &= 65535; h[x] >= 0; x = (x + 1) & 65535) if (!strcmp(name[h[x]], s)) return h[x];
  if (!make) return -1;
  name[nu] = strdup(s); pos[nu] = -1; h[x] = (int16_t)nu;
  return nu++;
}
static void load(Trace *t) {
  FILE *u = fopen(t->units, "r"), *f = fopen(t->file, "rb");
  if (!u || !f) { fprintf(stderr, "icopt: %s or %s\n", t->units, t->file); exit(1); }
  int16_t *un = malloc(LINES * 2); uint32_t *first = malloc(MAXU * 4); memset(un, 0xff, LINES * 2);
  unsigned lo, hi; char s[256]; const int sh = g_shift;
  while (fscanf(u, "%x %x %255s", &lo, &hi, s) == 3) {
    const int k = find(s, 1);
    first[k] = PHYS(lo) >> sh;
    const int n = (int)((PHYS(hi - 1) >> sh) - (PHYS(lo) >> sh)) + 1;
    if (n > len[k]) len[k] = n;
    if (pos[k] < 0) pos[k] = (int)((PHYS(lo) >> sh) & 511);
    for (uint32_t l = PHYS(lo) >> sh; l <= PHYS(hi - 1) >> sh; l++) un[l & (LINES - 1)] = (int16_t)k;
  }
  fseek(f, 0, SEEK_END); const size_t n = (size_t)ftell(f) / 4; rewind(f);
  uint32_t *w = malloc(n * 4); if (fread(w, 4, n, f) != n) exit(1);
  t->a = malloc(n * sizeof *t->a); t->line = malloc(n * 4); t->uses = calloc(MAXU, 4);
  uint32_t last = ~0u;
  for (size_t i = 0; i < n; i++) {
    const uint32_t l = PHYS(w[i]) >> sh;
    if (l == last) continue;   /* (the same line again: a hit wherever it is) */
    last = l;
    const int k = un[l];
    t->a[t->n] = (Acc){ k < 0 ? l & 511 : l - first[k], (int16_t)k };
    t->line[t->n++] = l;
    if (k >= 0) t->uses[k]++;
  }
  free(w); free(un); free(first); fclose(u); fclose(f);
}
/* The misses of a trace with unit ui at each position (ui -1: as they are, in cost[0]). */
typedef struct { uint32_t lo, hi; uint16_t set, cost; } Gap;
static void eval(const Trace *t, int ui, uint64_t cost[512]) {
  memset(cost, 0, 512 * sizeof *cost);
  uint32_t tag[512], last_n[512] = {0}, nown = 0; memset(tag, 0xff, sizeof tag);
  uint32_t *own = NULL; Gap *gap = NULL; size_t ng = 0; uint64_t base = 0;
  if (ui >= 0) { own = malloc((t->uses[ui] + 1) * 4); gap = malloc(((size_t)t->uses[ui] * 512 < t->n ? (size_t)t->uses[ui] * 512 + 1024 : t->n + 1024) * sizeof *gap); }
  for (size_t i = 0; i < t->n; i++) {
    const Acc a = t->a[i];
    if (a.unit == ui && ui >= 0) { own[nown++] = a.set_or_off; continue; }
    const uint32_t s = a.unit < 0 ? a.set_or_off : ((uint32_t)pos[a.unit] + a.set_or_off) & 511;
    if (ui >= 0 && last_n[s] != nown) { gap[ng++] = (Gap){ last_n[s], nown, (uint16_t)s, (uint16_t)(tag[s] == t->line[i] ? 2 : 1) }; last_n[s] = nown; }
    if (tag[s] != t->line[i]) { tag[s] = t->line[i]; base++; }
  }
  if (ui < 0) { cost[0] = base; return; }
  for (uint32_t s = 0; s < 512; s++) if (last_n[s] != nown) gap[ng++] = (Gap){ last_n[s], nown, (uint16_t)s, 1 };
  uint32_t *next = malloc((nown + 1) * 4);
  for (uint32_t j = 0; j < (uint32_t)len[ui]; j++) {
    uint64_t c[512] = {0}; uint32_t any = 0;
    next[nown] = nown;
    for (uint32_t e = nown; e-- > 0;) { if (own[e] == j) any = 1, next[e] = e; else next[e] = next[e + 1]; }
    if (!any) continue;
    for (size_t g = 0; g < ng; g++) if (next[gap[g].lo] < gap[g].hi) c[gap[g].set] += gap[g].cost;
    for (uint32_t s = 0; s < 512; s++) cost[(s - j) & 511] += c[s];
  }
  for (int p = 0; p < 512; p++) cost[p] += base;
  free(next); free(own); free(gap);
}
static int g_ui; static uint64_t g_cost[MAXT][512];
static void *work(void *x) { const int k = (int)(intptr_t)x; if (g_ui < 0 || T[k].uses[g_ui]) eval(&T[k], g_ui, g_cost[k]); else for (int p = 0; p < 512; p++) g_cost[k][p] = T[k].now; return NULL; }
static void all(int ui) {
  pthread_t th[MAXT]; g_ui = ui;
  for (int at = 0; at < nt; at += 4) {
    for (int k = at; k < nt && k < at + 4; k++) pthread_create(&th[k], NULL, work, (void *)(intptr_t)k);
    for (int k = at; k < nt && k < at + 4; k++) pthread_join(th[k], NULL);
  }
}
static double score(void) { double s = 0, w = 0; for (int k = 0; k < nt; k++) { s += T[k].w * (double)T[k].now / (double)T[k].base; w += T[k].w; } return s / w; }
static void report(const char *what) {
  printf("%-10s %.4f ", what, score());
  for (int k = 0; k < nt; k++) printf(" %llu (%+.1f%%)%s", (unsigned long long)T[k].now, 100. * ((double)T[k].now / (double)T[k].base - 1), T[k].w ? "" : "*");
  printf("\n"); fflush(stdout);
}
static double weight_of(int k) { double s = 0; for (int i = 0; i < nt; i++) s += T[i].w * T[i].uses[k] / (double)T[i].n; return s; }
static double g_wt[MAXU];
static int by_w(const void *a, const void *b) { const double x = g_wt[*(const int *)a], y = g_wt[*(const int *)b]; return x < y ? 1 : x > y ? -1 : 0; }
int main(int argc, char **argv) {
  if (argc < 3) return 2;
  FILE *c = fopen(argv[1], "r"); if (!c) return 1;
  char l[1024], s[256], s2[256]; int rounds = 6, x; double w; unsigned seed = 0;
  static struct { char n[256]; int at; } st[MAXU]; int ns = 0;
  while (fgets(l, sizeof l, c)) {
    if (sscanf(l, "trace %lf %255s %255s", &w, s, s2) == 3) { T[nt].w = w; strcpy(T[nt].file, s); strcpy(T[nt].units, s2); nt++; }
    else if (sscanf(l, "start %255s %d", s, &x) == 2) { strcpy(st[ns].n, s); st[ns++].at = x; }
    else if (sscanf(l, "fix %255s", s) == 1) { strcpy(st[ns].n, s); st[ns++].at = -1; }
    else if (!strncmp(l, "data", 4)) g_shift = 4;
    else if (sscanf(l, "rounds %d", &x) == 1) rounds = x;
    else if (sscanf(l, "seed %u", &seed) == 1) {}
  }
  for (int k = 0; k < nt; k++) load(&T[k]);
  all(-1);
  for (int k = 0; k < nt; k++) T[k].base = T[k].now = g_cost[k][0];
  report("built");
  for (int i = 0; i < ns; i++) { const int k = find(st[i].n, 0); if (k < 0) continue; if (st[i].at < 0) fixed[k] = 1; else pos[k] = st[i].at; }
  all(-1); for (int k = 0; k < nt; k++) T[k].now = g_cost[k][0];
  report("start");
  int *ord = malloc(nu * sizeof *ord), no = 0;
  srand(seed);
  for (int k = 0; k < nu; k++) { g_wt[k] = weight_of(k); if (seed) g_wt[k] *= 0.5 + (double)rand() / RAND_MAX; if (g_wt[k] > 0 && !fixed[k] && len[k] <= 8192) ord[no++] = k; }
  qsort(ord, no, sizeof *ord, by_w);
  for (int r = 0; r < rounds; r++) {
    const double was = score();
    for (int i = 0; i < no; i++) {
      const int k = ord[i];
      all(k);
      double best = 1e300; int at = pos[k];
      for (int q = 0; q < 512; q++) {
        const int p = (pos[k] + q) & 511;   /* (where it is, if nothing is better) */
        double v = 0; for (int j = 0; j < nt; j++) v += T[j].w * (double)g_cost[j][p] / (double)T[j].base;
        if (v < best - 1e-9) { best = v; at = p; }
      }
      pos[k] = at;
      for (int j = 0; j < nt; j++) T[j].now = g_cost[j][at];
    }
    /* (a unit longer than the cache lies on itself, which eval only estimates: count again) */
    all(-1); for (int j = 0; j < nt; j++) T[j].now = g_cost[j][0];
    char b[32]; snprintf(b, sizeof b, "round %d", r + 1); report(b);
    if (was - score() < 0.001) break;
  }
  FILE *o = fopen(argv[2], "w");
  for (int k = 0; k < nu; k++) fprintf(o, "%s %d %d\n", name[k], pos[k], len[k]);
  fclose(o);
  return 0;
}
