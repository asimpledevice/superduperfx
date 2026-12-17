/* cache_sim: a Tier 1 code cache, simulated on a traced run (host tool).
 *
 * Tier 1 functions live in the cartridge and are loaded into an LRU cache
 * of a fixed size in RDRAM when entered. Inputs:
 *   - a trace from the coverage runner (cov ... 0 MODE FRAMES with T1TRACE
 *     and T1TRACE_MAP): uint16 function numbers, 0xFFFF a new frame, 0xFFFE
 *     code outside Tier 1;
 *   - the functions' sizes: "t1f_<n> <bytes>" lines (from mips64-elf-nm -S
 *     of the build the map was written from).
 * For each cache size: loads and bytes in all, frames with a load, the worst
 * frame, and the time the loads take at the given cartridge rate. A load
 * does not have to stall (the JIT can run the function meanwhile); the time
 * is what the loads cost, wherever it is spent.
 *
 *   cache_sim TRACE SIZES SKIP_FRAMES KB...
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

enum { kMaxFn = 65534 };
static uint32_t size_[kMaxFn];
static uint32_t prev_[kMaxFn], next_[kMaxFn];   /* LRU list, most recent at head */
static uint8_t in_[kMaxFn];

int main(int argc, char **argv) {
  if (argc < 5) { fprintf(stderr, "cache_sim TRACE SIZES SKIP_FRAMES KB...\n"); return 2; }
  FILE *sf = fopen(argv[2], "r");
  if (!sf) { perror(argv[2]); return 2; }
  char name[64]; unsigned long sz; uint32_t nfn = 0; uint64_t all = 0;
  while (fscanf(sf, "%63s %lu", name, &sz) == 2) {
    unsigned n;
    if (sscanf(name, "t1f_%u", &n) != 1 || n >= kMaxFn) continue;
    size_[n] = (uint32_t)sz; all += sz;
    if (n + 1 > nfn) nfn = n + 1;
  }
  fclose(sf);
  FILE *tf = fopen(argv[1], "rb");
  if (!tf) { perror(argv[1]); return 2; }
  fseek(tf, 0, SEEK_END); const long tn = ftell(tf) / 2; fseek(tf, 0, SEEK_SET);
  uint16_t *t = malloc((size_t)tn * 2);
  if (!t || fread(t, 2, (size_t)tn, tf) != (size_t)tn) { fprintf(stderr, "read failed\n"); return 2; }
  fclose(tf);
  const uint32_t skip = (uint32_t)atoi(argv[3]);
  const double rate = 3.7e6;   /* cartridge DMA, bytes a second (ares, measured for the old code cache) */
  uint64_t frames = 0, entries = 0, outside = 0, used = 0;
  { static uint8_t seen[kMaxFn];
    for (long i = 0; i < tn; i++) {
      if (t[i] == 0xFFFF) { frames++; continue; }
      if (t[i] == 0xFFFE) { outside++; continue; }
      entries++;
      if (t[i] < kMaxFn && !seen[t[i]]) { seen[t[i]] = 1; used += size_[t[i]]; }
    } }
  printf("trace: %llu frames, %llu entries into Tier 1 functions (%.0f a frame), %llu leaving it;"
         " functions entered %llu KB of %llu KB\n",
         (unsigned long long)frames, (unsigned long long)entries, frames ? (double)entries / frames : 0.0,
         (unsigned long long)outside, (unsigned long long)(used / 1024), (unsigned long long)(all / 1024));
  printf("%8s %10s %12s %10s %14s %12s %12s   (from frame %u)\n", "cache KB", "loads", "loaded KB", "frames", "worst frame KB",
         "worst ms", "avg ms", skip);
  for (int a = 4; a < argc; a++) {
    const uint64_t cap = (uint64_t)atoi(argv[a]) * 1024;
    memset(in_, 0, sizeof in_);
    uint32_t head = ~0u, tail = ~0u; uint64_t fill = 0;
    uint64_t loads = 0, bytes = 0, lframes = 0, worst = 0, fb = 0, frame = 0, counted = 0;
    for (long i = 0; i <= tn; i++) {
      const uint16_t v = i < tn ? t[i] : 0xFFFF;
      if (v == 0xFFFF) {   /* a frame ends */
        if (frame >= skip) { counted++; if (fb) lframes++; if (fb > worst) worst = fb; }
        fb = 0; frame++;
        continue;
      }
      if (v == 0xFFFE || v >= nfn) continue;
      if (in_[v]) {   /* a hit: to the head */
        if (head == v) continue;
        next_[prev_[v]] = next_[v];
        if (tail == v) tail = prev_[v]; else prev_[next_[v]] = prev_[v];
      } else {   /* a miss: load it, evicting the least recent */
        while (fill + size_[v] > cap && tail != ~0u) {
          const uint32_t e = tail;
          in_[e] = 0; fill -= size_[e];
          tail = prev_[e];
          if (tail == ~0u) head = ~0u; else next_[tail] = ~0u;
        }
        in_[v] = 1; fill += size_[v];
        if (frame >= skip) { loads++; bytes += size_[v]; fb += size_[v]; }
      }
      prev_[v] = ~0u; next_[v] = head;
      if (head != ~0u) prev_[head] = v;
      head = v;
      if (tail == ~0u) tail = v;
    }
    printf("%8s %10llu %12llu %10llu %14.1f %12.2f %12.3f\n", argv[a], (unsigned long long)loads,
           (unsigned long long)(bytes / 1024), (unsigned long long)lframes, worst / 1024.0, worst / rate * 1e3,
           counted ? bytes / rate * 1e3 / counted : 0.0);
  }
  free(t);
  return 0;
}
