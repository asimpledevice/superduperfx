/* A sound driver run as C in place of the SPC700 (SNESRECOMP_SPC_HLE;
 * included by apu.c). spc_hle.h says what the generated driver is; this is
 * its host in the runtime.
 *
 * Time. The emulated SPC runs the driver's main loop round and round, and
 * most passes find the timer has not counted. Here nothing runs between
 * passes: spc_hle_run moves SPC time forward (the S-DSP gets its sample
 * edges, the CPU's queued port writes land at their cycles) to the cycle
 * at which the loop's read of the timer would have found a count, and
 * calls `iter` with that count. The generated code keeps the SPC700's
 * cycle count as it goes (g_spc_hle_cyc), so a pass takes the SPC time it
 * takes on the SPC700: before each access to an I/O register SPC time is
 * moved up to the instruction (spc_hle_sync), and the loop is back at its
 * timer read when the pass's cycles have gone by. A pass that is long
 * finds a count of 2 or more next time, as on the SPC700.
 *
 * What differs from the reference (SNESRECOMP_SPC_HLE = 0, the SPC700): a
 * pass is run to its end where it starts, so the part of it that lies
 * past the end of the catch-up it started in has its I/O at that end,
 * early by at most what was left of the pass; and cycles are charged a
 * straight run of instructions at a time, at its start.
 *
 * The driver's own block transfer is the host's (RtlUploadSpcImageFromDp
 * copies the blocks): the generated code leaves through a hook where the
 * routine starts, the two ports show the routine's ready values, and when
 * the CPU's end-of-transfer values are in the ports the routine's last
 * instructions are done here and the pass goes on.
 */
#if SNESRECOMP_SPC_HLE
#include <setjmp.h>
#include "spc_hle.h"
extern const SpcHleDriver SNESRECOMP_SPC_HLE_DRIVER;
SpcHleRegs g_spc_hle_regs;
Apu *g_spc_hle_apu;
uint32_t g_spc_hle_cyc;
static struct {
  bool active, in_transfer, lost, in_pass;
  uint64_t next_fire;          /* the SPC cycle of the timer's next count */
  uint64_t ready;              /* the cycle the main loop is back at its timer read */
  uint64_t base;               /* the cycle g_spc_hle_cyc counts from */
  uint64_t run_end;            /* the catch-up's end: SPC time does not pass it */
  jmp_buf out;
} s_hle;
/* [0] passes, [1] transfers, [2] counts above 1, [3] jumps not known. */
uint32_t g_spc_hle_stats[4];
enum { kHleSpin = 8, kHleRead = 6 };   /* a turn of the timer wait; the read that ends it and the branch */

static void spc_hle_advance(Apu *apu, uint32_t n);
/* SPC time up to the instruction the driver's code is at (not past the
 * catch-up's end), with the CPU's port writes that land on the way. */
static void spc_hle_sync(void) {
  Apu *apu = g_spc_hle_apu;
  if (!s_hle.in_pass) return;
  uint64_t to = s_hle.base + g_spc_hle_cyc;
  if (to > s_hle.run_end) to = s_hle.run_end;
  while (apu->cycles < to) {
    uint64_t n = to - apu->cycles;
    if (apu->portQHead != apu->portQTail) {
      const ApuPortWrite *write = &apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)];
      if (write->target_cycle <= apu->portClock) { apu_drainPortQueue(apu); continue; }
      const uint64_t distance = write->target_cycle - apu->portClock;
      if (distance < n) n = distance;
    }
    spc_hle_advance(apu, (uint32_t)n);
  }
  apu_drainPortQueue(apu);
}
bool spc_hle_active(void) { return s_hle.active; }
uint8_t spc_hle_io_read(unsigned adr) { spc_hle_sync(); return apu_cpuRead(g_spc_hle_apu, (uint16_t)adr); }
void spc_hle_io_write(unsigned adr, uint8_t val) { spc_hle_sync(); apu_cpuWrite(g_spc_hle_apu, (uint16_t)adr, val); }
void spc_hle_yield(int code) { longjmp(s_hle.out, code + 1); }
void spc_hle_lost(unsigned pc) {
  (void)pc;
  g_spc_hle_stats[3]++;
  s_hle.lost = true;           /* (no more passes: the driver's state is not known) */
  longjmp(s_hle.out, 100);
}
static int spc_hle_call(void (*fn)(void)) {
  const int r = setjmp(s_hle.out);
  if (r) return r - 1;
  fn();
  return 0;
}
static uint32_t spc_hle_period(const Apu *apu) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  const uint32_t target = apu->timer[d->timer].target ? apu->timer[d->timer].target : 256u;
  return target << (d->timer == 2 ? 4 : 7);
}
void spc_hle_reset(void) { s_hle.active = false; }
/* The boot upload has put a driver in sound RAM and would start the SPC at
 * `entry`: if it is the driver the C was generated from, the C runs it from
 * here on. */
bool spc_hle_boot(Apu *apu, uint16_t entry) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  s_hle.active = false;
  if (entry != d->entry) return false;
  unsigned n; uint32_t want, h = 2166136261u;
  const uint16_t (*runs)[2] = d->code_runs(&n, &want);
  for (unsigned r = 0; r < n; r++)
    for (unsigned a = runs[r][0]; a < runs[r][1]; a++) h = (h ^ apu->ram[a]) * 16777619u;
  if (h != want) return false;
  g_spc_hle_apu = apu;
  memset(&g_spc_hle_regs, 0, sizeof g_spc_hle_regs);
  g_spc_hle_regs.sp = apu->spc->sp;
  g_spc_hle_regs.z = 1;
  s_hle.in_transfer = s_hle.lost = s_hle.in_pass = false;
  s_hle.active = true;
  /* The start-up code, at this cycle (its S-DSP writes are not spread over
   * the time it takes); the timer starts when it is done. */
  g_spc_hle_cyc = 0;
  spc_hle_call(d->boot);
  s_hle.ready = apu->cycles + g_spc_hle_cyc;
  s_hle.next_fire = s_hle.ready + spc_hle_period(apu);
  return true;
}
/* SPC time forward by n cycles: the sample edges at the multiples of 32 in
 * [cycles, cycles + n), as the wait skip gives them. */
static void spc_hle_advance(Apu *apu, uint32_t n) {
  const uint32_t to_edge = (32u - (apu->cycles & 31u)) & 31u;
  if (n > to_edge) {
    for (uint32_t e = (n - 1u - to_edge) / 32u + 1u; e; --e) {
#if SNESRECOMP_APU_DEFER_DSP
      apu_dspEdge(apu);
#else
      dsp_cycle(apu->dsp);
      APU_FE_EDGE(apu);
#endif
    }
  }
  apu->cycles += n;
  apu->portClock += n;
}
static void spc_hle_pass(Apu *apu, void (*fn)(void), void (*then)(void)) {
  s_hle.base = apu->cycles;
  g_spc_hle_cyc = 0;
  s_hle.in_pass = true;
  int r = spc_hle_call(fn);
  if (!r && then) r = spc_hle_call(then);
  s_hle.in_pass = false;
  s_hle.ready = s_hle.base + g_spc_hle_cyc;
  if (r == 1) {                  /* the driver's block transfer: ready */
    apu->outPorts[0] = 0xaa;
    apu->outPorts[1] = 0xbb;
    s_hle.in_transfer = true;
  }
}
void spc_hle_run(Apu *apu, uint32_t clocks) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  s_hle.run_end = apu->cycles + clocks;
  for (;;) {
    apu_drainPortQueue(apu);
    uint64_t next = s_hle.run_end;
    if (s_hle.in_transfer) {
      if (apu->inPorts[0] == 0xcc) {
        /* The end of the driver's transfer routine: the address it was sent
         * goes to its pointer, port 0 is answered, the control register is
         * written, and the pass it was called from goes on. */
        apu->ram[d->xfer_ptr] = apu->inPorts[2];
        apu->ram[(uint8_t)(d->xfer_ptr + 1)] = apu->inPorts[3];
        apu->outPorts[0] = apu->inPorts[0];
        g_spc_hle_regs.x = d->xfer_control;
        apu_cpuWrite(apu, 0xf1, d->xfer_control);
        s_hle.in_transfer = false;
        g_spc_hle_stats[1]++;
        spc_hle_pass(apu, d->after_transfer, d->iter_rest);
        continue;
      }
    } else if (!s_hle.lost) {
      /* The timer read that finds a count: the first of the loop's reads
       * (one every kHleSpin cycles from `ready`) at or after the count. */
      uint64_t at = s_hle.ready;
      if (at < s_hle.next_fire) at += (s_hle.next_fire - at + kHleSpin - 1u) / kHleSpin * kHleSpin;
      if (apu->cycles >= at) {
        const uint32_t period = spc_hle_period(apu);
        uint32_t count = 1u + (uint32_t)((at - s_hle.next_fire) / period);
        s_hle.next_fire += (uint64_t)count * period;
        if (count > 1) g_spc_hle_stats[2]++;
        g_spc_hle_regs.y = (uint8_t)(count & 15u);
        g_spc_hle_stats[0]++;
        spc_hle_pass(apu, d->iter, NULL);
        s_hle.ready += kHleRead;
        continue;
      }
      if (at < next) next = at;
    }
    if (apu->cycles >= s_hle.run_end) return;
    uint64_t n = next - apu->cycles;
    if (apu->portQHead != apu->portQTail) {
      const ApuPortWrite *write = &apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)];
      const uint64_t distance = write->target_cycle - apu->portClock;
      if (distance < n) n = distance;
    }
    spc_hle_advance(apu, (uint32_t)n);
  }
}
#endif
