/* Host tool: check the explorer's SPC700 record against the full sound
 * emulation. The explorer (cov.c) runs the SPC700 with no S-DSP: a DSP
 * register reads back what was written. This replays one explorer run's
 * port writes into the runner's APU (spc.c with the real dsp.c) and
 * compares what ran, instruction by instruction, and the sound RAM at the
 * end.
 *
 *   SPCPW=DIR/pw.txt cov ROM DIR 0 MODE FRAMES     one plain run, records in DIR
 *   spc_check DIR                                  the comparison
 *
 * Everything in DIR derives from a ROM: keep it outside the repository.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../runner/src/snes/dsp.h"
#include "../../../runner/src/audio_trace.h"
#include "../../../runner/src/snes/apu.c"
uint64_t g_apu_timer0_total_ticks;
int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

typedef struct { uint16_t pc; uint8_t len, flags, b[3], pad; uint32_t hits, clean; } Rec;
static Rec *s_rec; static uint32_t s_n, *s_full, *s_next;
static int32_t s_head[0x10000];
static Apu *s_apu;
static uint64_t s_miss, s_ran, s_first_miss_cycle;
static uint32_t s_miss_pc[0x10000];
static uint64_t s_dspdiff[0x80], s_dspreads;

static void step(void) {
  Apu *a = s_apu;
  if (!a->cpuCyclesLeft) {
    const unsigned pc = a->spc->pc;
    if (!(pc >= 0xffc0 && a->romReadable)) {
      int32_t i = s_head[pc];
      for (; i >= 0; i = (int32_t)s_next[i]) {
        const Rec *r = &s_rec[i]; int k = 0;
        while (k < r->len && a->ram[(pc + k) & 0xffff] == r->b[k]) k++;
        if (k == r->len) break;
      }
      s_ran++;
      if (i >= 0) s_full[i]++;
      else { if (!s_miss) s_first_miss_cycle = a->cycles; s_miss++; s_miss_pc[pc]++; }
      /* (A read of the DSP data register. Only ENVX ($x8), OUTX ($x9) and
       * ENDX ($7C) change as the DSP runs: the explorer, which gives back
       * the value last written, can be wrong for those alone.) */
      const uint8_t op = a->ram[pc], d = a->ram[(pc + 1) & 0xffff];
      if (d == 0xf3 && (op == 0xe4 || op == 0x64 || op == 0xf8 || op == 0xeb || op == 0x3e || op == 0x7e)) {
        const uint8_t reg = a->dspAdr & 0x7f;
        s_dspreads++;
        if ((reg & 0xf) == 8 || (reg & 0xf) == 9 || reg == 0x7c) s_dspdiff[reg]++;
      }
    }
  }
  apu_cycle(a);
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: spc_check DIR\n"); return 2; }
  char n[1024];
  snprintf(n, sizeof n, "%s/spc_cov.bin", argv[1]);
  FILE *f = fopen(n, "rb"); if (!f) { perror(n); return 1; }
  fseek(f, 0, SEEK_END); s_n = (uint32_t)(ftell(f) / 16); fseek(f, 0, SEEK_SET);
  s_rec = malloc(16 * (size_t)s_n + 16); s_full = calloc(s_n + 1, 4); s_next = calloc(s_n + 1, 4);
  if (fread(s_rec, 16, s_n, f) != s_n) return 1;
  fclose(f);
  memset(s_head, 0xff, sizeof s_head);
  for (uint32_t i = 0; i < s_n; i++) { s_next[i] = (uint32_t)s_head[s_rec[i].pc]; s_head[s_rec[i].pc] = (int32_t)i; }

  s_apu = apu_init(); apu_reset(s_apu);
  s_apu->cpuCyclesLeft = 0;   /* (the explorer's SPC700 starts its first instruction at cycle 0) */
  snprintf(n, sizeof n, "%s/pw.txt", argv[1]);
  f = fopen(n, "r"); if (!f) { perror(n); return 1; }
  char line[256]; unsigned long long end = 0, writes = 0;
  while (fgets(line, sizeof line, f)) {
    unsigned long long cyc; unsigned a, b;
    if (sscanf(line, "PW %llx %x %x", &cyc, &a, &b) == 3) {
      /* (The explorer applies a write after the instruction that reaches
       * the cycle: so does this.) */
      while (s_apu->portClock < cyc || s_apu->cpuCyclesLeft) step();
      s_apu->inPorts[a & 3] = (uint8_t)b; writes++;
    } else if (sscanf(line, "END %llx", &cyc) == 1) end = cyc;
  }
  fclose(f);
  while (s_apu->portClock < end || s_apu->cpuCyclesLeft) step();

  uint32_t same = 0, differ = 0, never = 0; uint64_t exp_runs = 0;
  for (uint32_t i = 0; i < s_n; i++) {
    exp_runs += s_rec[i].hits;
    if (s_full[i] == s_rec[i].hits) same++; else if (!s_full[i]) never++; else differ++;
  }
  printf("port writes replayed %llu, to SPC cycle %llx\n", writes, end);
  printf("instructions run: explorer %llu, full emulation %llu\n", (unsigned long long)exp_runs, (unsigned long long)s_ran);
  printf("explorer records %u: same run count %u, other count %u, never run in the full emulation %u\n", s_n, same, differ, never);
  printf("full emulation ran %llu instructions the explorer has no record of", (unsigned long long)s_miss);
  if (s_miss) printf(" (first at cycle %llx)", (unsigned long long)s_first_miss_cycle);
  printf("\n");
  for (int k = 0; k < 8 && s_miss; k++) {
    unsigned best = 0; for (unsigned i = 1; i < 0x10000; i++) if (s_miss_pc[i] > s_miss_pc[best]) best = i;
    if (!s_miss_pc[best]) break;
    printf("  %04x  %u runs\n", best, s_miss_pc[best]); s_miss_pc[best] = 0;
  }
  uint64_t dd = 0; for (int r = 0; r < 0x80; r++) dd += s_dspdiff[r];
  printf("reads of the DSP data register (direct-page forms) %llu; of a register the DSP itself changes (ENVX, OUTX, ENDX) %llu\n",
         (unsigned long long)s_dspreads, (unsigned long long)dd);
  for (int r = 0; r < 0x80; r++) if (s_dspdiff[r]) printf("  register %02x  %llu reads\n", r, (unsigned long long)s_dspdiff[r]);

  /* sound RAM at the end against the explorer's last image */
  int last = -1; uint8_t img[0x10000];
  for (int i = 0; i < 16; i++) { snprintf(n, sizeof n, "%s/spc_image_%d.bin", argv[1], i); f = fopen(n, "rb"); if (!f) break; fclose(f); last = i; }
  if (last >= 0) {
    snprintf(n, sizeof n, "%s/spc_image_%d.bin", argv[1], last); f = fopen(n, "rb");
    if (fread(img, 1, 0x10000, f) != 0x10000) return 1;
    fclose(f);
    unsigned d = 0, first = 0;
    for (unsigned i = 0; i < 0x10000; i++) if ((i < 0xf0 || i > 0xff) && img[i] != s_apu->ram[i]) { if (!d) first = i; d++; }
    printf("sound RAM at the end against spc_image_%d.bin: %u bytes differ outside $F0-$FF", last, d);
    if (d) printf(" (first at %04x)", first);
    printf("\n");
  }
  return s_miss || differ || never ? 1 : 0;
}
