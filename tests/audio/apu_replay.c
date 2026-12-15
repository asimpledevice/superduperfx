/* Host tool: a game's recorded port writes (pw.txt of a coverage run,
 * tools/n64/coverage; see tools/n64/mix/mix_check.c) replayed into the
 * runner's APU as this build has it: lockstep, or the audio split with a
 * back end. Prints, every EVERY port writes, a hash of everything the
 * 65816 has read back from the SPC's ports so far and of sound RAM below
 * $FF00 without the pages given as echo pages; and the sample count. Two
 * builds' outputs are compared (tests/run_c_tests.sh does not run this:
 * it needs a ROM's port writes, which stay outside the repository).
 *
 *   apu_replay DIR [EVERY] [OUT.raw] */
#include <stdio.h>
#include "../../runner/src/snes/apu.c"
uint64_t g_apu_timer0_total_ticks;
int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
#if SNESRECOMP_ECHO_IN_PLACE
void apu_echo_cache_drop(const void *p, uint32_t len) { (void)p; (void)len; }
uint8_t apu_echo_read_uncached(const uint8_t *p) { return *p; }
#endif

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: apu_replay DIR [EVERY] [OUT.raw]\n"); return 2; }
  const unsigned every = argc > 2 ? (unsigned)atoi(argv[2]) : 200;
  FILE *out = argc > 3 ? fopen(argv[3], "wb") : NULL;
  char n[1024];
  Apu *apu = apu_init(); apu_reset(apu);
  snprintf(n, sizeof n, "%s/pw.txt", argv[1]);
  FILE *f = fopen(n, "r"); if (!f) { perror(n); return 1; }
  char line[256];
  uint32_t h = 2166136261u, events = 0, samples = 0;
  while (fgets(line, sizeof line, f)) {
    unsigned long long cyc; unsigned a, b;
    if (sscanf(line, "PW %llx %x %x", &cyc, &a, &b) != 3) continue;
    while (apu->portClock < cyc || apu->cpuCyclesLeft) {
      apu_cycle(apu);
      if ((apu->cycles & 0xfff) == 0) {   /* (the lockstep S-DSP's own ring holds a quarter of a second) */
#if SNESRECOMP_DSP_STREAM
        apu_dspOutput(apu);
#endif
        int16_t buf[2 * 512];
        for (;;) {
          const uint32_t k = dsp_getSamples(apu->dsp, buf, 512);
          if (!k) break;
          if (out) fwrite(buf, 4, k, out);
          samples += k;
        }
      }
    }
    for (int p = 0; p < 4; p++) { h ^= apu->outPorts[p]; h *= 16777619u; }
    apu->inPorts[a & 3] = (uint8_t)b;
    ++events;
    {   /* (the output, drained at every event: the lockstep S-DSP's own ring holds a quarter of a second) */
#if SNESRECOMP_DSP_STREAM
      apu_dspOutput(apu);
#endif
      int16_t buf[2 * 512];
      for (;;) {
        const uint32_t k = dsp_getSamples(apu->dsp, buf, 512);
        if (!k) break;
        if (out) fwrite(buf, 4, k, out);
        samples += k;
      }
    }
    if (events % every == 0) {
      printf("event %u: ports %08x pc %04x cycles %llu\n", events, h, apu->spc->pc, (unsigned long long)apu->cycles);
      fflush(stdout);
    }
  }
  fclose(f);
#if SNESRECOMP_APU_DEFER_DSP
  apu_dspSync(apu);
#endif
#if SNESRECOMP_DSP_STREAM
  apu_dspOutput(apu);
#endif
  { int16_t buf[2 * 512];
    for (;;) {
      const uint32_t k = dsp_getSamples(apu->dsp, buf, 512);
      if (!k) break;
      if (out) fwrite(buf, 4, k, out);
      samples += k;
    } }
  if (out) fclose(out);
  fprintf(stderr, "%u events, %u samples\n", events, samples);
#if SNESRECOMP_YELLOW_MIX
  fprintf(stderr, "mixer: %u rounds (%u short), %u voice commands, %u blocks, %u starts; %u rounds with an untracked voice, "
          "%u over, %u OUTX reads, %u pokes\n", g_ymix_rounds, g_ymix_short_rounds, g_ymix_cmds, g_ymix_blocks, g_ymix_starts,
          g_ymix_untracked_rounds, g_ymix_over, g_ymix_outx_reads, g_ymix_pokes);
#endif
  return 0;
}
