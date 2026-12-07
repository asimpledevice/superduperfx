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
 * The timer is the SPC's own (apu->timer): a pass starts with the read of
 * its counter that the loop would make, so the timer is in the state the
 * SPC700 would have it in.
 *
 * Handing over. The C is the driver only as far as the generator saw it.
 * It keeps everything the SPC700 would need to go on: the registers, the
 * stack with its return addresses, the timer, SPC time. When the code
 * comes to something the generator did not see -- a jump through a table
 * to an address not listed, a routine that returns somewhere else than
 * after its call, a store into the driver's own code, a block transfer
 * that changed it -- the SPC700 (the translator, the interpreter) goes on
 * from that instruction, in the middle of the pass (spc_hle_lost). When it
 * is next at the main loop's timer read, with the driver's code as the C
 * was made from, the C takes over again (spc_hle_rejoin).
 *
 * What differs from the reference (SNESRECOMP_SPC_HLE = 0, the SPC700): a
 * pass is run to its end where it starts, so the part of it that lies
 * past the end of the catch-up it started in has its I/O at that end,
 * early by at most what was left of the pass; cycles are charged a
 * straight run of instructions at a time, at its start (so a hand-over
 * inside a run is a few cycles late); and the H flag is not kept (the
 * SPC700 has it as it was when the C last took over).
 *
 * The driver's own block transfer (a hook in its description) is not run:
 * the runtime copies the blocks, as it does with the SPC700, and does the
 * routine's last steps here.
 */
#if SNESRECOMP_SPC_HLE
#if !SNESRECOMP_APU_NATIVE
#error "SNESRECOMP_SPC_HLE needs SNESRECOMP_APU_NATIVE (the timers in closed form)"
#endif
#include <setjmp.h>
#include "spc_hle.h"
extern const SpcHleDriver SNESRECOMP_SPC_HLE_DRIVER;
SpcHleRegs g_spc_hle_regs;
Apu *g_spc_hle_apu;
uint32_t g_spc_hle_cyc;
uint16_t g_spc_hle_ret;
uint8_t g_spc_hle_dirty;
static const uint8_t s_hle_no_lines[256];
const uint8_t *g_spc_hle_lines = s_hle_no_lines;
/* Hosts that run the SPC to absolute cycles (the test harness) set this:
 * time a pass or the start-up ran ahead is then not taken off later runs. */
bool g_spc_hle_absolute;
static struct {
  bool active, fell, in_transfer, in_pass;
  uint64_t ready;              /* the cycle the main loop is back at its timer read */
  uint64_t base;               /* the cycle g_spc_hle_cyc counts from */
  uint64_t run_end;            /* the catch-up's end: SPC time does not pass it */
  uint32_t debt;               /* cycles SPC time is ahead of what it was asked to run */
  uint32_t tries;
  jmp_buf out;
} s_hle;
/* [0] passes, [1] transfers, [2] counts above 1, [3] hand-overs to the
 * SPC700, [4] times the C took over again, [5] stores into driver code. */
uint32_t g_spc_hle_stats[6];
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
static bool spc_hle_code_ok(const Apu *apu) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  unsigned n; uint32_t want, h = 2166136261u;
  const uint16_t (*runs)[2] = d->code_runs(&n, &want);
  for (unsigned r = 0; r < n; r++)
    for (unsigned a = runs[r][0]; a < runs[r][1]; a++) h = (h ^ apu->ram[a]) * 16777619u;
  return h == want;
}
void spc_hle_code_store(unsigned adr) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  unsigned n; uint32_t want;
  const uint16_t (*runs)[2] = d->code_runs(&n, &want);
  for (unsigned r = 0; r < n; r++)
    if (adr >= runs[r][0] && adr < runs[r][1]) { g_spc_hle_dirty = 1; g_spc_hle_stats[5]++; return; }
}
/* The SPC700 goes on at pc_p (pc, and P in bit 16) from the driver's state
 * as the C has it. Time: all the cycles the C has taken, past the end of
 * the catch-up if they reach there (owed to the next ones). */
static void spc_hle_handover(unsigned pc_p) {
  Apu *apu = g_spc_hle_apu;
  Spc *spc = apu->spc;
  g_spc_hle_stats[3]++;
  if (s_hle.in_pass) {
    const uint64_t to = s_hle.base + g_spc_hle_cyc;
    if (to > s_hle.run_end) {
      if (!g_spc_hle_absolute) s_hle.debt += (uint32_t)(to - s_hle.run_end);
      s_hle.run_end = to;
    }
    spc_hle_sync();
  }
  spc->a = g_spc_hle_regs.a; spc->x = g_spc_hle_regs.x; spc->y = g_spc_hle_regs.y; spc->sp = g_spc_hle_regs.sp;
  spc->c = g_spc_hle_regs.c != 0; spc->z = g_spc_hle_regs.z == 0; spc->n = (g_spc_hle_regs.n & 0x80) != 0;
  spc->v = g_spc_hle_regs.v != 0;
  spc->p = (pc_p >> 16) & 1;
  spc->pc = (uint16_t)pc_p;
  apu->cpuCyclesLeft = 0;
  s_hle.active = s_hle.in_pass = s_hle.in_transfer = false;
  s_hle.fell = true;
  s_hle.tries = 0;
}
void spc_hle_lost(unsigned pc_p) {
  spc_hle_handover(pc_p);
  longjmp(s_hle.out, 100);
}
static int spc_hle_call(void (*fn)(void)) {
  const int r = setjmp(s_hle.out);
  if (r) return r - 1;
  fn();
  return 0;
}
void spc_hle_reset(void) {
  s_hle.active = s_hle.fell = s_hle.in_transfer = s_hle.in_pass = false;
  s_hle.debt = 0;
  g_spc_hle_dirty = 0;
  g_spc_hle_lines = s_hle_no_lines;
}
/* Cycles SPC time is ahead, off a run that is asked for (apu_runCycles). */
uint32_t spc_hle_owed(uint32_t clocks) {
  const uint32_t d = s_hle.debt < clocks ? s_hle.debt : clocks;
  s_hle.debt -= d;
  return clocks - d;
}
/* The SPC700 has the driver (after a hand-over): if it is at the main
 * loop's timer read with the code the C was made from, the C has it again. */
void spc_hle_rejoin(Apu *apu) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  const Spc *spc = apu->spc;
  if (!s_hle.fell || apu->cpuCyclesLeft || spc->pc != d->wait || spc->p || spc->stopped) return;
  /* The SPC700 may have changed the driver's code meanwhile: it must be
   * the code the C was made from. (Once it is known not to be, it is
   * looked at again only now and then.) */
  if (g_spc_hle_dirty && (s_hle.tries++ & 63u)) return;
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 18)   /* (a deliberate error, never in a real build: no look) */
  if (!spc_hle_code_ok(apu)) { g_spc_hle_dirty = 1; return; }
#endif
  g_spc_hle_dirty = 0;
  g_spc_hle_regs.a = spc->a; g_spc_hle_regs.x = spc->x; g_spc_hle_regs.y = spc->y; g_spc_hle_regs.sp = spc->sp;
  g_spc_hle_regs.c = spc->c; g_spc_hle_regs.z = !spc->z; g_spc_hle_regs.n = spc->n ? 0x80 : 0; g_spc_hle_regs.v = spc->v;
  s_hle.fell = false;
  s_hle.active = true;
  s_hle.ready = apu->cycles;
  g_spc_hle_stats[4]++;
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
/* A stretch of the driver's code with its cycles counted from here: fn,
 * and then `then` if fn returned to then_pc. 99: handed over. */
static int spc_hle_pass(Apu *apu, void (*fn)(void), void (*then)(void), uint16_t then_pc) {
  s_hle.base = apu->cycles;
  g_spc_hle_cyc = 0;
  s_hle.in_pass = true;
  int r = spc_hle_call(fn);
  if (!r && then) {
    if (g_spc_hle_ret != then_pc) { spc_hle_handover(g_spc_hle_ret); r = 99; }
    else r = spc_hle_call(then);
  }
  if (r == 99) return r;         /* (the SPC700 has it: spc_hle_handover) */
  s_hle.in_pass = false;
  s_hle.ready = s_hle.base + g_spc_hle_cyc;
  if (r == 1) {                  /* the driver's block transfer: ready */
    apu->outPorts[0] = 0xaa;
    apu->outPorts[1] = 0xbb;
    s_hle.in_transfer = true;
  }
  return r;
}
/* The boot upload has put a driver in sound RAM and would start the SPC at
 * `entry`: if it is the driver the C was generated from, the C runs it from
 * here on. Its start-up code runs now, with its cycles: SPC time is ahead
 * by them afterwards, and the catch-ups that follow are shorter by as much. */
bool spc_hle_boot(Apu *apu, uint16_t entry) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  spc_hle_reset();
  if (entry != d->entry || !spc_hle_code_ok(apu)) return false;
  g_spc_hle_apu = apu;
  g_spc_hle_lines = d->code_lines;
  memset(&g_spc_hle_regs, 0, sizeof g_spc_hle_regs);
  g_spc_hle_regs.sp = apu->spc->sp;
  g_spc_hle_regs.z = 1;
  s_hle.active = true;
  s_hle.run_end = UINT64_MAX;
  const uint64_t c0 = apu->cycles;
  if (spc_hle_pass(apu, d->boot, NULL, 0) != 99) {
    s_hle.in_pass = true; spc_hle_sync(); s_hle.in_pass = false;   /* SPC time to the main loop's first timer read */
  }
  if (!g_spc_hle_absolute) s_hle.debt += (uint32_t)(apu->cycles - c0);
  apu_native_timers_sync(apu);
  return s_hle.active;
}
/* The cycle at which the driver's timer next has a count for the loop's
 * read (now, if it has one); false: never, as things are. */
static bool spc_hle_fire(Apu *apu, uint64_t *at) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  apu_native_timers_sync(apu);
  const Timer *t = &apu->timer[d->timer];
  *at = apu->cycles;
  if (t->counter) return true;
  if (!t->enabled) return false;
  /* (apu_native_timer: the first tick comes cycles + 1 clocks on, a count
   * at the tick that brings the divider to the target.) */
  const uint32_t first = ((uint32_t)(t->target - t->divider - 1u) & 0xffu) + 1u;
  *at += (uint64_t)t->cycles + 1u + ((uint64_t)(first - 1u) << (d->timer == 2 ? 4 : 7));
  return true;
}
void spc_hle_run(Apu *apu, uint32_t clocks) {
  const SpcHleDriver *d = &SNESRECOMP_SPC_HLE_DRIVER;
  s_hle.run_end = apu->cycles + clocks;
  for (;;) {
    if (!s_hle.active) {
      /* Handed over: the SPC700 runs what is left of this catch-up. */
      if (apu->cycles < s_hle.run_end) apu_runCycles_native(apu, (uint32_t)(s_hle.run_end - apu->cycles));
      return;
    }
    apu_drainPortQueue(apu);
    uint64_t next = s_hle.run_end, at;
    if (s_hle.in_transfer) {
      if (apu->inPorts[0] == 0xcc) {
        /* The end of the driver's transfer routine: the address it was sent
         * goes to its pointer, port 0 is answered, the control register is
         * written, and it returns into the pass it was called from. */
        apu->ram[d->xfer_ptr] = apu->inPorts[2];
        apu->ram[(uint8_t)(d->xfer_ptr + 1)] = apu->inPorts[3];
        apu->outPorts[0] = apu->inPorts[0];
        g_spc_hle_regs.x = d->xfer_control;
        apu_cpuWrite(apu, 0xf1, d->xfer_control);
        s_hle.in_transfer = false;
        g_spc_hle_stats[1]++;
        uint16_t ret = apu->ram[0x100 | (uint8_t)(g_spc_hle_regs.sp + 1)];
        ret |= (uint16_t)(apu->ram[0x100 | (uint8_t)(g_spc_hle_regs.sp + 2)] << 8);
        g_spc_hle_regs.sp = (uint8_t)(g_spc_hle_regs.sp + 2);
        /* (The blocks may have replaced driver code: then it is not the
         * C's driver any more, until it is again.) */
        if (!spc_hle_code_ok(apu)) { g_spc_hle_dirty = 1; spc_hle_handover(ret); continue; }
        if (ret != d->after_pc) { spc_hle_handover(ret); continue; }
        spc_hle_pass(apu, d->after_transfer, d->iter_rest, d->rest_pc);
        continue;
      }
    } else if (spc_hle_fire(apu, &at)) {
      /* The timer read that finds a count: the first of the loop's reads
       * (one every kHleSpin cycles from `ready`) at or after the count. */
      if (at < s_hle.ready) at = s_hle.ready;
      else at = s_hle.ready + (at - s_hle.ready + kHleSpin - 1u) / kHleSpin * kHleSpin;
      if (apu->cycles >= at) {
        const uint8_t count = apu_cpuRead(apu, (uint16_t)(0xfd + d->timer));
        if (!count) { s_hle.ready = at + kHleSpin; continue; }
        if (count > 1) g_spc_hle_stats[2]++;
        g_spc_hle_regs.y = g_spc_hle_regs.z = g_spc_hle_regs.n = count;
        g_spc_hle_stats[0]++;
        if (spc_hle_pass(apu, d->iter, NULL, 0) != 99) s_hle.ready += kHleRead;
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
