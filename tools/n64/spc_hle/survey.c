/* Host tool: what a recorded run shows about a game's sound program.
 * Replays the port writes of a -DSNESRECOMP_APU_PORT_TRACE run into the
 * emulated SPC700 and writes, for survey.py:
 *   OUT.txt   events: E (the boot ROM left to an address), B (a range of
 *             sound RAM changed while the boot ROM ran: an upload block),
 *             M (an instruction ran whose bytes differ from when it first
 *             ran), T (pcs run most), end
 *   OUT.first 65536 x u32: the SPC cycle >> 10 at which each pc first ran
 *             (0xffffffff never)
 *   OUT.entry sound RAM when the boot ROM first left; OUT.end at the end
 * Everything written derives from a ROM: keep it outside the repository.
 *
 *   survey ROM TRACE OUT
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

static Apu *s_apu;
static FILE *s_out;
static uint32_t s_first[0x10000];
static uint32_t s_count[0x10000];
static uint8_t s_seen[0x10000][3], s_told[0x10000];
static uint8_t s_snap[0x10000];
static bool s_in_ipl = true, s_have_entry;
static const char *s_base;

static void dump(const char *ext) {
  char n[1024]; snprintf(n, sizeof n, "%s.%s", s_base, ext);
  FILE *o = fopen(n, "wb"); fwrite(s_apu->ram, 1, 0x10000, o); fclose(o);
}
static void step(void) {
  Apu *a = s_apu;
  if (!a->cpuCyclesLeft) {
    const unsigned pc = a->spc->pc;
    const bool ipl = pc >= 0xffc0 && a->romReadable;
    if (ipl && !s_in_ipl) memcpy(s_snap, a->ram, sizeof s_snap);
    if (!ipl && s_in_ipl) {
      /* (The boot ROM has jumped out: what it changed is what was uploaded.) */
      unsigned i = 0;
      while (i < 0xffc0) {
        if (a->ram[i] == s_snap[i]) { i++; continue; }
        unsigned e = i, last = i;
        while (e < 0xffc0 && e - last <= 16) { if (a->ram[e] != s_snap[e]) last = e; e++; }
        fprintf(s_out, "B %llx %04x %04x\n", (unsigned long long)a->cycles, i, last - i + 1);
        i = last + 1;
      }
      fprintf(s_out, "E %llx %04x\n", (unsigned long long)a->cycles, pc);
      if (!s_have_entry) { dump("entry"); s_have_entry = true; }
    }
    s_in_ipl = ipl;
    if (!ipl) {
      if (s_first[pc] == 0xffffffffu) {
        s_first[pc] = (uint32_t)(a->cycles >> 10);
        for (int k = 0; k < 3; k++) s_seen[pc][k] = a->ram[(pc + k) & 0xffff];
      } else {
        for (int k = 0; k < 3; k++) {
          const uint8_t v = a->ram[(pc + k) & 0xffff];
          if (v != s_seen[pc][k] && !(s_told[pc] >> k & 1)) {
            s_told[pc] |= (uint8_t)(1 << k);
            fprintf(s_out, "M %llx %04x %d %02x %02x\n", (unsigned long long)a->cycles, pc, k, s_seen[pc][k], v);
          }
        }
      }
      s_count[pc]++;
    }
  }
  apu_cycle(a);
}

int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "usage: survey ROM TRACE OUT\n"); return 2; }
  s_base = argv[3];
  char n[1024]; snprintf(n, sizeof n, "%s.txt", s_base); s_out = fopen(n, "w");
  memset(s_first, 0xff, sizeof s_first);
  s_apu = apu_init();
  apu_reset(s_apu);
  memcpy(s_snap, s_apu->ram, sizeof s_snap);
  FILE *t = fopen(argv[2], "r");
  if (!t) { perror(argv[2]); return 1; }
  char line[256];
  while (fgets(line, sizeof line, t)) {
    unsigned long long cyc; unsigned a, b;
    if (sscanf(line, "PW %llx %x %x", &cyc, &a, &b) == 3) {
      while (apu_portQueueDepth(s_apu) >= APU_PORT_QUEUE_LEN) step();
      ApuPortWrite *w = &s_apu->portQueue[s_apu->portQTail & (APU_PORT_QUEUE_LEN - 1)];
      w->target_cycle = cyc; w->port = (uint8_t)a; w->val = (uint8_t)b;
      s_apu->portQTail++;
    } else if (!strncmp(line, "UP", 2)) {
      fprintf(stderr, "the trace has host uploads (UP lines): record it from a build without them\n"); return 1;
    }
  }
  while (s_apu->portQHead != s_apu->portQTail) step();
  for (int k = 0; k < 12; k++) {
    unsigned best = 0;
    for (unsigned i = 1; i < 0x10000; i++) if (s_count[i] > s_count[best]) best = i;
    if (!s_count[best]) break;
    fprintf(s_out, "T %04x %u\n", best, s_count[best]); s_count[best] = 0;
  }
  fprintf(s_out, "end %llx\n", (unsigned long long)s_apu->cycles);
  fclose(s_out);
  snprintf(n, sizeof n, "%s.first", s_base);
  FILE *o = fopen(n, "wb"); fwrite(s_first, 4, 0x10000, o); fclose(o);
  dump("end");
  return 0;
}
