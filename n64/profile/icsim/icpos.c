/* icpos TRACE UNITS I [POS0 POS1 ...]: misses of a trace (icsim's format) with
 * the function I at each of the I-cache's 512 lines in turn. UNITS: lines
 * "lo hi name" (hex, physical), the functions to be placed; POSk: the cache
 * line at which unit k starts meanwhile (-1 or none: where it is). Prints
 * "line misses" 512 times; with I = -1, once, with nothing moved but by POSk.
 * With $ICPOS_OWN: instead, "k misses evictions" for each unit where it is
 * (its own misses, and lines of other code it threw out). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LINES (1u << 18)
#define MAXU 4096
int main(int argc, char **argv) {
  if (argc < 4) return 2;
  FILE *t = fopen(argv[1], "rb"), *f = fopen(argv[2], "r");
  if (!t || !f) return 1;
  fseek(t, 0, SEEK_END);
  const size_t n = (size_t)ftell(t) / 4;
  rewind(t);
  uint32_t *w = malloc(n * 4 + 4);
  if (fread(w, 4, n, t) != n) return 1;
  static uint32_t lo[MAXU], hi[MAXU];
  static uint16_t unit[LINES];   /* 0: none, else k + 1 */
  int nu = 0;
  char name[256];
  while (nu < MAXU && fscanf(f, "%x %x %255s", &lo[nu], &hi[nu], name) == 3) nu++;
  for (int k = 0; k < nu; k++)
    for (uint32_t l = lo[k] >> 5; l <= (hi[k] - 1) >> 5; l++) unit[l & (LINES - 1)] = (uint16_t)(k + 1);
  static uint32_t tag[512];
  memset(tag, 0xff, sizeof tag);
  if (getenv("ICPOS_OWN")) {
    static uint64_t miss[MAXU + 1], evict[MAXU + 1];
    static uint16_t owner[512];
    for (size_t i = 0; i < n; i++) {
      const uint32_t l = (w[i] >> 5) & (LINES - 1), s = l & 511;
      if (tag[s] == l) continue;
      miss[unit[l]]++;
      if (owner[s] != unit[l]) evict[owner[s]]++;
      tag[s] = l; owner[s] = unit[l];
    }
    for (int k = 0; k < nu; k++) printf("%d %llu %llu\n", k, (unsigned long long)miss[k + 1], (unsigned long long)evict[k + 1]);
    return 0;
  }
  const int unit_i = atoi(argv[3]);
  static int pos[MAXU];
  for (int k = 0; k < nu && 4 + k < argc; k++) pos[k] = atoi(argv[4 + k]);
  /* The rest of the code never moves, so the unit's lines are put into each
   * set's stream one at a time. Between two accesses of the rest to a set, a
   * line of the unit there costs a miss if it is used at all, and one more if
   * both accesses are to the same line, which would have stayed. Those gaps,
   * in terms of the unit's own accesses: from the lo-th up to before the
   * hi-th. */
  typedef struct { uint32_t lo, hi; uint16_t set; uint16_t cost; } Gap;
  uint32_t *own = malloc(n * 4 + 4), nown = 0, last_n[512];
  Gap *gap = malloc((n + 513) * sizeof *gap);
  size_t ng = 0;
  uint64_t base = 0;
  memset(last_n, 0, sizeof last_n);
  for (size_t i = 0; i < n; i++) {
    const uint32_t l = (w[i] >> 5) & (LINES - 1);
    const int k = (int)unit[l] - 1;
    uint32_t s = l & 511;
    if (k >= 0) {
      const uint32_t off = l - (lo[k] >> 5);
      const int at = 4 + k < argc ? pos[k] : -1;
      if (k == unit_i) { own[nown++] = off; continue; }
      if (at >= 0) s = ((uint32_t)at + off) & 511;
    }
    if (last_n[s] != nown) gap[ng++] = (Gap){ last_n[s], nown, (uint16_t)s, (uint16_t)(tag[s] == l ? 2 : 1) };
    if (tag[s] != l) { tag[s] = l; base++; }
    last_n[s] = nown;
  }
  if (unit_i < 0) { printf("0 %llu\n", (unsigned long long)base); return 0; }
  for (uint32_t s = 0; s < 512; s++) if (last_n[s] != nown) gap[ng++] = (Gap){ last_n[s], nown, (uint16_t)s, 1 };
  const uint32_t nl = ((hi[unit_i] - 1) >> 5) - (lo[unit_i] >> 5) + 1;
  if (nl > 512) { fprintf(stderr, "icpos: a unit larger than the cache\n"); return 1; }
  static uint64_t cost[512];
  uint32_t *next = malloc((nown + 1) * sizeof *next);
  for (uint32_t j = 0; j < nl; j++) {
    uint64_t c[512] = {0};
    next[nown] = nown;
    for (uint32_t e = nown; e-- > 0;) next[e] = own[e] == j ? e : next[e + 1];
    for (size_t g = 0; g < ng; g++) if (next[gap[g].lo] < gap[g].hi) c[gap[g].set] += gap[g].cost;
    for (uint32_t s = 0; s < 512; s++) cost[(s - j) & 511] += c[s];
  }
  for (int p = 0; p < 512; p++) printf("%d %llu\n", p, (unsigned long long)(base + cost[p]));
  return 0;
}
