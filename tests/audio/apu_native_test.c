/* Exercise the native job against the maintained clock-by-clock executor.
 * Include the production translation unit so both run the real private port
 * scheduler. Test memory contains SPC programs, never retail audio data.
 */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <time.h>
#ifndef SNESRECOMP_APU_NATIVE
#define SNESRECOMP_APU_NATIVE 1
#endif
#include "../../runner/src/snes/apu.c"

uint64_t g_apu_timer0_total_ticks;
int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

static uint32_t rng = 0x98ac6311u;
static uint32_t random32(void) {
  rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
  return rng;
}

static void equal(const void *a, const void *b, size_t n, const char *what) {
  if (!memcmp(a, b, n)) return;
  size_t i = 0;
  while (i < n && ((const uint8_t *)a)[i] == ((const uint8_t *)b)[i]) i++;
  fprintf(stderr, "%s differs at byte %zu: %u != %u\n", what, i,
      ((const uint8_t *)a)[i], ((const uint8_t *)b)[i]);
  exit(1);
}

static void same(Apu *reference, Apu *native) {
  apu_dspSync(native);  /* a deferred DSP catches up before comparison */
  equal(reference->ram, native->ram,
      offsetof(Apu, pad) + 6u - offsetof(Apu, ram), "APU RAM/ports/timers");
  equal(&reference->spc->a, &native->spc->a,
      sizeof(Spc) - offsetof(Spc, a), "SPC execution");
  equal(reference->dsp->ram, native->dsp->ram,
      sizeof(Dsp) - offsetof(Dsp, ram), "DSP state and PCM");
  /* Port scheduler scalars, timer sync point and queue; host-only
   * deferred-DSP state (when built) follows the queue. */
  equal(&reference->portQHead, &native->portQHead,
      offsetof(Apu, portQueue) + sizeof(native->portQueue) -
      offsetof(Apu, portQHead), "port queue and clock");
}

static void init(Apu *apu, unsigned mode) {
  apu_reset(apu);
  if (mode == 0) return; /* Real built-in IPL, waiting for CPU transfer. */
  if (mode >= 3) {
    /* Wait loops the native core skips in closed form (apu_native_waitSkip),
     * each followed by a little work that changes state and ports:
     * 3: mov y,!$00fd; beq back (timer 0, as N-SPC drivers wait)
     * 4: mov y,$fe; beq back (timer 1, dp form)
     * 5: cmp x,!$00f4; bne back (wait for the CPU to write port 0 = X)
     * then inc x; mov $f5,x; mov a,$fd; mov $f6,a; bra to the loop. */
    static const uint8_t code3[] = {0xec,0xfd,0x00, 0xf0,0xfb, 0x3d, 0xd8,0xf5, 0xe4,0xfd, 0xc4,0xf6, 0x2f,0xf3};
    static const uint8_t code4[] = {0xeb,0xfe, 0xf0,0xfc, 0x3d, 0xd8,0xf5, 0xe4,0xfd, 0xc4,0xf6, 0x2f,0xf4};
    static const uint8_t code5[] = {0x1e,0xf4,0x00, 0xd0,0xfb, 0x3d, 0xd8,0xf5, 0xe4,0xfd, 0xc4,0xf6, 0x2f,0xf3};
    const uint8_t *code = mode == 3 ? code3 : mode == 4 ? code4 : code5;
    memcpy(apu->ram + 0x200, code, mode == 4 ? sizeof code4 : sizeof code3);
    apu->romReadable = false;
    apu->spc->pc = 0x200;
    apu->cpuCyclesLeft = 0;
    apu_cpuWrite(apu, 0xf1, 3);   /* timers 0 and 1 */
    apu_cpuWrite(apu, 0xfa, 16);
    apu_cpuWrite(apu, 0xfb, 3);
    dsp_write(apu->dsp, 0x6c, 0x20);
    dsp_write(apu->dsp, 0x0c, 100);
    dsp_write(apu->dsp, 0x07, 127);
    dsp_write(apu->dsp, 0x3d, 1);
    dsp_write(apu->dsp, 0x4c, 1);
    return;
  }
  /* A live program reads all timers, exchanges ports and changes timer
   * targets. Conditional branch adds variable instruction durations.
   * mov a,$fd; mov $f4,a; inc a; mov $fa,a; mov a,$f4;
   * cmp a,#$55; bne back; bra back. */
  static const uint8_t code[] = {
    0xe4,0xfd, 0xc4,0xf4, 0xbc, 0xc4,0xfa, 0xe4,0xf4,
    0x68,0x55, 0xd0,0xf3, 0x2f,0xf1
  };
  memcpy(apu->ram + 0x200, code, sizeof(code));
  apu->romReadable = false;
  apu->spc->pc = 0x200;
  apu->cpuCyclesLeft = 0;
  apu_cpuWrite(apu, 0xf1, 7);
  apu_cpuWrite(apu, 0xfa, 0); /* target 0 means divider wrap at 256 */
  apu_cpuWrite(apu, 0xfb, 1);
  apu_cpuWrite(apu, 0xfc, 255);
  dsp_write(apu->dsp, 0x6c, 0x20);
  dsp_write(apu->dsp, 0x0c, 100);
  dsp_write(apu->dsp, 0x1c, 100);
  dsp_write(apu->dsp, 0x00, 100);
  dsp_write(apu->dsp, 0x01, 100);
  dsp_write(apu->dsp, 0x07, 127);
  dsp_write(apu->dsp, 0x3d, 1); /* audible noise voice */
  dsp_write(apu->dsp, 0x4c, 1);
}

int main(int argc, char **argv) {
#if SNESRECOMP_PORT_POLL_AHEAD
  unsigned ahead[2] = {0, 0};
#endif
  Apu *reference = apu_init(), *native = apu_init();
  for (unsigned mode = 0; mode < 6; mode++) {
    init(reference, mode); init(native, mode);
    if (mode == 2) {
      reference->cycles = native->cycles = UINT32_MAX - 100u;
      reference->timerSyncCycle = native->timerSyncCycle = UINT32_MAX - 100u;
      reference->timer[0].divider = native->timer[0].divider = 253;
    }
    for (unsigned step = 0; step < 4096; step++) {
      if (!(step & 7u)) {
        unsigned port = random32() & 3u, value = random32() & 255u;
        uint64_t when = reference->portClock + (random32() & 127u);
        assert(apu_schedulePortWrite(reference, port, value, when));
        assert(apu_schedulePortWrite(native, port, value, when));
      }
      if (!(step & 15u) && mode < 3) {
        unsigned reg = 0xfa + random32() % 3, val = random32() & 255u;
        apu_cpuWrite(reference, reg, val); apu_cpuWrite(native, reg, val);
      }
      uint32_t clocks = random32() % 257u;
      uint64_t ticks = g_apu_timer0_total_ticks;
      for (uint32_t i = 0; i < clocks; i++) apu_cycle_reference(reference);
      uint64_t expected_ticks = g_apu_timer0_total_ticks;
      g_apu_timer0_total_ticks = ticks;
      apu_runCycles(native, clocks);
      assert(g_apu_timer0_total_ticks == expected_ticks);
      same(reference, native);
#if SNESRECOMP_PORT_POLL_AHEAD
      /* Ahead to the first change of a port of the mask, as the clock-by-clock
       * executor finds it: the same clock, the same state there. */
      if (random32() & 1u) {
        const uint8_t mask = (uint8_t)(random32() & 15u);
        const uint64_t target = reference->portClock + random32() % 600u;
        uint8_t was[4];
        memcpy(was, reference->outPorts, 4);
        bool expected = false, changed;
        while (!expected && reference->portClock < target) {
          apu_cycle_reference(reference);
          for (int p = 0; p < 4; p++)
            if ((mask >> p & 1) && reference->outPorts[p] != was[p]) expected = true;
        }
        assert(apu_runAhead(native, target, mask, &changed));
        assert(changed == expected);
        assert(!g_apu_ahead_mask && !g_apu_ahead_stop);
        same(reference, native);
        ahead[expected]++;
      }
#endif
    }
  }
  if (argc > 1) {
    const uint32_t clocks = 32040000;
    init(reference, 1); init(native, 1);
    clock_t begin = clock();
    for (uint32_t i = 0; i < clocks; i++) apu_cycle_reference(reference);
    double scalar = (double)(clock()-begin) / CLOCKS_PER_SEC;
    begin = clock(); apu_runCycles(native, clocks);
    double batch = (double)(clock()-begin) / CLOCKS_PER_SEC;
    same(reference, native);
    printf("APU component: scalar %.6f native %.6f ratio %.4f\n", scalar, batch, scalar/batch);
  }
  apu_free(reference); apu_free(native);
#ifdef SNESRECOMP_SPC_PC_PROFILE
  printf("wait skips: %lu (%lu cycles)\n", (unsigned long)g_spc_skip_count, (unsigned long)g_spc_skip_cycles);
#endif
#if SNESRECOMP_PORT_POLL_AHEAD
  printf("runs ahead: %u to a changed port, %u to the end\n", ahead[1], ahead[0]);
  assert(ahead[0] > 100 && ahead[1] > 100);
#endif
  puts("APU NATIVE CONTRACT PASSED");
  return 0;
}
