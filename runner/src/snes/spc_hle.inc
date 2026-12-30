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
 * cycle count as it goes (spc_hle_cyc(): g_spc_hle_left, g_spc_hle_mark), so a pass takes the SPC time it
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
 * A pass that is not done when a catch-up ends stops there, at its next
 * access to an I/O register, and goes on in the next catch-up: the driver's
 * code runs on a small stack of its own for that (spc_hle_co_*). So every
 * I/O access is made at its SPC cycle. Plain stores to sound RAM between
 * two I/O accesses are all made at the first.
 *
 * A main loop that polls (SpcHleDriver.poll: the ports and several timers
 * each turn, no wait) is run a turn at a time; a turn that changed nothing
 * is not run again until a timer it reads counts or a port it reads is
 * written (spc_hle_poll_due).
 *
 * SNESRECOMP_SPC_HLE_ATOMIC (with sound by real time): only a pass's reads
 * of a port or a timer's counter move SPC time to them (a loop may be
 * waiting on one); its accesses to the S-DSP's registers, the control
 * registers and its writes are at the SPC time it is at, which is earlier
 * than their cycle by what ran since its last such read. A key on can so
 * come up to a pass's length early; the cost of keeping time at each
 * access (spc_hle_sync: a third of Pitfall's sound time, the S-DSP's
 * registers most of it) is gone for most of them.
 *
 * SNESRECOMP_SND_FRAME (sound per frame, docs/n64/SOUND_PER_FRAME.md): no
 * clock runs inside a pass. SPC time moves only between passes, from one
 * event of the timers the driver reads to the next (a polling loop's turn
 * also when a port it read has changed), the sample edges in one step; a
 * pass's I/O is at the time it started, except that a read of a port or a
 * timer's counter takes kHleSpin cycles (a wait loop inside a pass, such as
 * the driver's own block transfer, gets on that way), and a pass whose
 * catch-up has ended stops at such a read and goes on in the next. Only the
 * SPC700, when it has the driver, keeps its clock.
 *
 * What differs from the reference (SNESRECOMP_SPC_HLE = 0, the SPC700):
 * the timer wait of a driver that waits takes the turns kHleSpin says, not
 * the driver's own; the H flag is not kept (the SPC700 has it as it was
 * when the C last took over); a polling loop's turn in which a port write
 * lands between two reads of that port is taken for a quiet one.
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
#if SNESRECOMP_SPC_INT
/* The interpreter (spc_int.c, SPCINT=1) runs whatever is in sound RAM, so its
 * "driver" is only where the main loop waits, found while the SPC700 has it
 * (spc_hle_watch) and looked at each time it is come to (spc_hle_look). */
static SpcHleDriver s_hle_drv;                 /* (wait 0: not known) */
static uint8_t s_hle_spin = 8, s_hle_read = 6; /* a turn of a timer wait; the read that ends it and the branch */
extern uint16_t g_spci_wait, g_spci_iter;
extern int32_t g_spci_ports;
void spci_forget(void);
#define HLE_DRV (&s_hle_drv)
#define HLE_SPIN s_hle_spin
#define HLE_READ s_hle_read
#define HLE_TIMERS(d) (s_hle.timer_seen)
#else
extern const SpcHleDriver SNESRECOMP_SPC_HLE_DRIVER;
#define HLE_DRV (&SNESRECOMP_SPC_HLE_DRIVER)
#define HLE_SPIN kHleSpin
#define HLE_READ kHleRead
#define HLE_TIMERS(d) ((d)->timers)
#endif
SpcHleRegs g_spc_hle_regs;
Apu *g_spc_hle_apu;
int32_t g_spc_hle_left;
uint32_t g_spc_hle_mark;
uint16_t g_spc_hle_ret;
uint8_t g_spc_hle_dirty;
uint8_t g_spc_hle_echo;
/* (A generator that does not say, spc2c.py's own: pages 0 and 1.) */
#if SNESRECOMP_SPC_INT   /* (the direct pages and the stack; the wait's page is added. Any other the interpreter asks about) */
uint8_t g_spc_hle_pages[32] = { 3 };
#else
__attribute__((weak)) const uint8_t g_spc_hle_pages[32] = { 3 };
#endif
uint8_t g_spc_hle_changed;
static const uint8_t s_hle_no_lines[256];
const uint8_t *g_spc_hle_lines = s_hle_no_lines;
/* Hosts that run the SPC to absolute cycles (the test harness) set this:
 * time a pass or the start-up ran ahead is then not taken off later runs. */
bool g_spc_hle_absolute;
static struct {
  bool active, fell, in_transfer, in_pass;
  uint64_t ready;              /* the cycle the main loop is back at its timer read */
  uint64_t base;               /* the cycle spc_hle_cyc() counts from */
  uint64_t run_end;            /* the catch-up's end: SPC time does not pass it */
  uint32_t debt;               /* cycles SPC time is ahead of what it was asked to run */
  uint32_t tries;
  /* A polling loop (SpcHleDriver.poll): the last turn changed nothing
   * (`quiet`), took `period` cycles and read these port values; a turn
   * like it is not run again until something it reads has changed. */
  bool quiet;
  uint64_t echo_until;   /* no take-over before this cycle (spc_hle_echo_near) */
  uint8_t port_seen, port_val[4];   /* (a bit for each port the turn read) */
  uint32_t port_first[4];           /* (how far into the turn it first read each) */
#if SNESRECOMP_SPC_INT
  uint8_t timer_seen;               /* (a bit for each timer counter the turn read) */
  bool strayed;                     /* the pass has not come back to the wait in kHleLong cycles */
#endif
  uint64_t base_at;                 /* a turn that is started after its start: where it started (0: now) */
  uint32_t period;
  uint32_t seek;               /* cycles the SPC700 is still stepped an instruction at a time, to stop at `wait` */
  /* The driver's code runs on a stack of its own (below), so that a pass
   * can stop where SPC time runs out and go on in the next catch-up. */
  bool co_ready, suspended, job_done;
  uint8_t job_kind;
  int job_r;
  void (*job_fn)(void), (*job_then)(void);
  uint16_t job_then_pc;
  SpcHleRegs before;
  jmp_buf out;
} s_hle;
enum { kJobPlain, kJobTimerPass, kJobPollTurn };

/* ---- The driver's own stack -------------------------------------------- */
#ifndef SPC_HLE_STACK_SIZE
#define SPC_HLE_STACK_SIZE (32 * 1024)
#endif
static void spc_hle_co_main(void);
#if defined(__mips__)
/* The side not running keeps s0-s8 and ra in a frame on its stack, and its
 * sp in g_spc_hle_co_sp; the same call goes either way (as the Blue
 * thread's switch, runner/src/blue_thread.c). The frame is written below
 * the stack pointer it is found by, so an interrupt at any point finds a
 * valid stack. */
uintptr_t g_spc_hle_co_sp;
void spc_hle_co_swap(void);
__asm__(
    ".text\n"
    ".set push\n.set noreorder\n.set noat\n"
    ".globl spc_hle_co_swap\n.type spc_hle_co_swap, @function\n"
    "spc_hle_co_swap:\n"
    "  daddiu $29, $29, -80\n"
    "  sd $16, 0($29)\n  sd $17, 8($29)\n  sd $18, 16($29)\n  sd $19, 24($29)\n"
    "  sd $20, 32($29)\n  sd $21, 40($29)\n  sd $22, 48($29)\n  sd $23, 56($29)\n"
    "  sd $30, 64($29)\n  sd $31, 72($29)\n"
    "  lui $8, %hi(g_spc_hle_co_sp)\n"
    "  lw $9, %lo(g_spc_hle_co_sp)($8)\n"
    "  sw $29, %lo(g_spc_hle_co_sp)($8)\n"
    "  or $29, $9, $0\n"
    "  ld $16, 0($29)\n  ld $17, 8($29)\n  ld $18, 16($29)\n  ld $19, 24($29)\n"
    "  ld $20, 32($29)\n  ld $21, 40($29)\n  ld $22, 48($29)\n  ld $23, 56($29)\n"
    "  ld $30, 64($29)\n  ld $31, 72($29)\n"
    "  jr $31\n"
    "  daddiu $29, $29, 80\n"
    ".size spc_hle_co_swap, .-spc_hle_co_swap\n"
    ".set pop\n");
static uint64_t s_hle_stack[SPC_HLE_STACK_SIZE / 8];
static void spc_hle_co_init(void) {
  uint64_t *f = &s_hle_stack[SPC_HLE_STACK_SIZE / 8 - 8 /* argument space */ - 10];
  memset(f, 0, 80);
  f[9] = (uint64_t)(int64_t)(int32_t)(uintptr_t)spc_hle_co_main;   /* ra */
  g_spc_hle_co_sp = (uintptr_t)f;
}
#define spc_hle_co_enter() spc_hle_co_swap()
#define spc_hle_co_leave() spc_hle_co_swap()
#else
#include <ucontext.h>
static ucontext_t s_hle_uc_main, s_hle_uc_co;
static uint64_t s_hle_stack[4 * SPC_HLE_STACK_SIZE / 8];
static void spc_hle_co_init(void) {
  getcontext(&s_hle_uc_co);
  s_hle_uc_co.uc_stack.ss_sp = s_hle_stack;
  s_hle_uc_co.uc_stack.ss_size = sizeof s_hle_stack;
  s_hle_uc_co.uc_link = NULL;
  makecontext(&s_hle_uc_co, spc_hle_co_main, 0);
}
#define spc_hle_co_enter() swapcontext(&s_hle_uc_main, &s_hle_uc_co)
#define spc_hle_co_leave() swapcontext(&s_hle_uc_co, &s_hle_uc_main)
#endif

/* [0] passes, [1] transfers, [2] counts above 1 (a polling loop: quiet turns not
 * run), [3] hand-overs to the
 * SPC700, [4] times the C took over again, [5] stores into driver code. */
uint32_t g_spc_hle_stats[6];
/* Set once the host has done a boot upload for the driver (spc_hle_boot):
 * it then does the driver's later block transfers too, and a description's
 * hook may stand in for the driver's transfer routine. In a build where the
 * game's own upload code runs against the SPC, the routine has to run. */
uint8_t g_spc_hle_host_transfer;
enum { kHleSpin = 8, kHleRead = 6 };   /* a turn of the timer wait; the read that ends it and the branch */
/* After a hand-over the SPC700 is stepped an instruction at a time for this
 * many cycles, so that it is caught at the main loop's `wait`; after that
 * only one catch-up in eight is stepped. */
enum { kHleSeek = 40000 };

static void spc_hle_advance(Apu *apu, uint32_t n);
#ifdef SNESRECOMP_APU_TIME
/* Measurement builds (APUTIME=1): ticks inside the driver's code (a pass,
 * from its start or resumption to where it stops), and of those the ticks
 * in spc_hle_advance (the S-DSP's sample edges, the front end). */
uint32_t snesrecomp_apu_ticks(void);
uint64_t g_spc_hle_ticks[2];
#define HLE_T0() const uint32_t hle_t0 = snesrecomp_apu_ticks()
#define HLE_T1(k) (g_spc_hle_ticks[k] += (uint32_t)(snesrecomp_apu_ticks() - hle_t0))
#else
#define HLE_T0() ((void)0)
#define HLE_T1(k) ((void)0)
#endif
/* SPC time up to the instruction the driver's code is at (not past the
 * catch-up's end), with the CPU's port writes that land on the way. */
/* (g_spc_hle_left and g_spc_hle_mark for the pass's start, the catch-up's end and the next
 * sample edge: a store at a cycle past an edge not yet made waits for it,
 * since the S-DSP's front end reads sound RAM there, as on the SPC700 an
 * instruction runs after the edges before its cycle. Planted error 22: the
 * edges not looked at.) */
/* The cycle up to which a store may go without the edges after c: the one
 * after the next edge, or with SNESRECOMP_SPC_RUN and the variables plain
 * the one after the edge that posts the batch (apu_dspEdge: the front end
 * runs there, and "plain" was found for one batch's reach). */
static inline uint64_t spc_hle_edge_end(const Apu *apu, uint64_t c) {
  uint64_t edge = (c + 31u) & ~(uint64_t)31u;   /* (an edge at c itself is not made yet) */
#if SNESRECOMP_SPC_RUN
  if (g_apu_vars_plain == 1) {
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 52   /* (planted error 52: the batch's end not looked at) */
    return UINT64_MAX;
#else
    uint32_t k = APU_DSP_MAX_PENDING - apu->dspPending;
#if SNESRECOMP_DSP_STREAM
    const uint32_t r = APU_STREAM_RING - (apu->dspEdges & (APU_STREAM_RING - 1));
    if (r < k) k = r;
#endif
    edge += (uint64_t)(k - 1u) * 32u;
#endif
  }
#endif
  return edge + 1u;
}
static void spc_hle_set_stop(void) {
  uint64_t end = s_hle.run_end;
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 22)
  if (g_spc_hle_apu) {
    const uint64_t e = spc_hle_edge_end(g_spc_hle_apu, g_spc_hle_apu->cycles);
    if (e < end) end = e;
  }
#endif
  const uint64_t d = end > s_hle.base ? end - s_hle.base : 0;
  const uint32_t cyc = spc_hle_cyc();
  const uint64_t far = (uint64_t)cyc + 0x7fffffffu;   /* (left is 32 bits, signed) */
  g_spc_hle_mark = (uint32_t)(d < far ? d : far);
  g_spc_hle_left = (int32_t)(g_spc_hle_mark - cyc);
}
static void spc_hle_sync(void) {
  Apu *apu = g_spc_hle_apu;
  if (!s_hle.in_pass) return;
  const uint64_t to = s_hle.base + spc_hle_cyc();
  for (;;) {
    const uint64_t lim = to < s_hle.run_end ? to : s_hle.run_end;
    while (apu->cycles < lim) {
      uint64_t n = lim - apu->cycles;
      if (apu->portQHead != apu->portQTail) {
        const ApuPortWrite *write = &apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)];
        if (write->target_cycle <= apu->portClock) { apu_drainPortQueue(apu); continue; }
        const uint64_t distance = write->target_cycle - apu->portClock;
        if (distance < n) n = distance;
      }
      spc_hle_advance(apu, (uint32_t)n);
    }
    apu_drainPortQueue(apu);
    /* (An instruction runs in a catch-up if it starts before its end, as the
     * SPC700's run loop has it: one that starts at the end runs in the next,
     * so the CPU does not see its port write until then.) */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 21   /* (the boundary as it was: an I/O at the end's cycle made now) */
    if (to <= s_hle.run_end) { spc_hle_set_stop(); return; }
#else
    if (to < s_hle.run_end) { spc_hle_set_stop(); return; }
#endif
    /* The catch-up ends at or before the instruction: the pass stops here
     * and goes on in a later one (spc_hle_run). */
    s_hle.suspended = true;
    spc_hle_co_leave();
    spc_hle_set_stop();   /* (a later catch-up's end) */
  }
}
/* A plain store past the mark (the generated code's countdown, left, at or
 * below 0; the new countdown is given back). Most often only a sample edge
 * lies between SPC time and the store (no port write lands there, and the
 * catch-up goes on past it): then the edges, and the next mark (the next
 * edge after the store, or the catch-up's end), and nothing else; set_stop
 * inline. Else the full sync. Planted error 26: the lean path also where a
 * port write lands on the way. */
int32_t spc_hle_due(int32_t left) {
  Apu *apu = g_spc_hle_apu;
  const uint32_t cyc = g_spc_hle_mark - (uint32_t)left;
  const uint64_t to = s_hle.base + cyc;
  g_spc_hle_left = left;
  if (s_hle.in_pass && to < s_hle.run_end && apu->cycles < to) {
    const uint64_t n = to - apu->cycles;
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 26)
    if (apu->portQHead != apu->portQTail &&
        apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)].target_cycle <= apu->portClock + n) {
      spc_hle_sync();
      return g_spc_hle_left;
    }
#endif
    spc_hle_advance(apu, (uint32_t)n);
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 22)
    uint64_t end = spc_hle_edge_end(apu, to);   /* (apu->cycles is now `to`: as set_stop) */
    if (s_hle.run_end < end) end = s_hle.run_end;
    left = (int32_t)(end - to);
    g_spc_hle_mark = cyc + (uint32_t)left;
    g_spc_hle_left = left;
#else
    spc_hle_set_stop();
#endif
    return g_spc_hle_left;
  }
  spc_hle_sync();
  return g_spc_hle_left;
}
#if SNESRECOMP_SPC_RUN
static inline bool spc_hle_edge_owed(uint64_t to) { return to > ((g_spc_hle_apu->cycles + 31u) & ~(uint64_t)31u); }
/* A store that something may look at: the edges before it first. */
int32_t spc_hle_edge(int32_t left) {
  if (left > 0 && !spc_hle_edge_owed(s_hle.base + (g_spc_hle_mark - (uint32_t)left))) return left;
  return spc_hle_due(left);
}
/* A store to a variable at the end of the catch-up or the batch, or while the
 * variables are not known to be plain memory (then the edges first, too). */
int32_t spc_hle_var_store(int32_t left, uint16_t adr, uint8_t val) {
  Apu *apu = g_spc_hle_apu;
  if (left <= 0) left = spc_hle_due(left);
  if (g_apu_vars_plain != 1) left = spc_hle_edge(left);
  g_spc_hle_changed |= (uint8_t)(apu->ram[adr] ^ val);   /* (a polling loop's turn) */
  if (g_apu_vars_plain != 1) { apu_varsStore(apu, adr, val); return left; }
#if SNESRECOMP_SPC_PLAIN == 2
  apu_varsCheck(apu, adr);
#endif
  apu->ram[adr] = val;
  return left;
}
#endif
bool spc_hle_active(void) { return s_hle.active; }
bool spc_hle_fell(void) { return s_hle.fell; }
#if SNESRECOMP_SND_FRAME
/* A read of a port or a timer's counter is a wait loop's turn: kHleSpin
 * cycles, and the pass stops there if the catch-up has ended (it goes on in
 * the next). Nothing else in a pass takes time. */
#define HLE_SYNC_READ(adr) do { if ((unsigned)((adr) - 0xf4u) < 4u || (adr) >= 0xfdu) { g_spc_hle_left -= kHleSpin; spc_hle_sync(); } } while (0)
#define HLE_SYNC_WRITE(adr) ((void)(adr))
#elif SNESRECOMP_SPC_HLE_ATOMIC
/* Only a read of a port or a timer's counter moves SPC time (a loop may be
 * waiting on it); the S-DSP's registers, the control registers and every
 * write are at the SPC time the pass is at. */
#define HLE_SYNC_READ(adr) do { if ((unsigned)((adr) - 0xf4u) < 4u || (adr) >= 0xfdu) spc_hle_sync(); } while (0)
#define HLE_SYNC_WRITE(adr) ((void)(adr))
#else
#define HLE_SYNC_READ(adr) spc_hle_sync()
#define HLE_SYNC_WRITE(adr) spc_hle_sync()
#endif
#ifndef HLE_IO_LEAN
#error "spc_hle.h must say whether accesses may do without the clock"
#endif
#if HLE_IO_LEAN
/* Can this access do without SPC time brought up to it? (SPCIO=1; $F2-$F7
 * only, the timers and $F1 always need it.)
 * A write: when no sample edge is owed before it and the catch-up goes on
 * past it, which is what a countdown above 0 says (spc_hle_set_stop). The
 * S-DSP's log, the ports and the byte of sound RAM under the register want
 * no more than that.
 * A read: $F2 is the driver's own. $F3 is too, except ENVX, OUTX and ENDX.
 * A port, when the catch-up goes on past the read and none of the CPU's
 * writes lands before it.
 * Planted errors: 30, a write with edges owed; 31, a port read before the
 * CPU's write; 32, ENVX, OUTX and ENDX taken for the driver's own. */
#ifndef SNESRECOMP_PLANT
#define HLE_IO_PLANT(n) 0
#else
#define HLE_IO_PLANT(n) (SNESRECOMP_PLANT == (n))
#endif
static inline bool spc_hle_write_free(unsigned adr) {
#if SNESRECOMP_SPC_RUN
  return adr - 0xf2u < 6u && s_hle.in_pass && g_spc_hle_left > 0 && !spc_hle_edge_owed(s_hle.base + spc_hle_cyc());
#else
  return adr - 0xf2u < 6u && s_hle.in_pass && (HLE_IO_PLANT(30) || g_spc_hle_left > 0);
#endif
}
static inline bool spc_hle_read_free(unsigned adr) {
  const Apu *apu = g_spc_hle_apu;
  if (adr - 0xf2u >= 6u || !s_hle.in_pass) return false;
  if (adr == 0xf2) return true;
  if (adr == 0xf3) {
    const unsigned r = apu->dspAdr & 0x7f;
#if SNESRECOMP_DSP_FRONTEND
    if (!apu->feValid) return false;   /* (the read is to start the front end, at its time) */
#endif
    return HLE_IO_PLANT(32) || !((r & 0xf) == 8 || (r & 0xf) == 9 || r == 0x7c);
  }
  const uint64_t to = s_hle.base + spc_hle_cyc();
  if (to >= s_hle.run_end || to < apu->cycles) return false;
  return HLE_IO_PLANT(31) || apu->portQHead == apu->portQTail ||
         apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)].target_cycle > apu->portClock + (to - apu->cycles);
}
#else
#define spc_hle_write_free(adr) false
#define spc_hle_read_free(adr) false
#endif
/* The SPC cycle the driver is at, brought up to date or not (the host's log). */
uint64_t spc_hle_now(const Apu *apu) { return s_hle.in_pass ? s_hle.base + spc_hle_cyc() : apu->cycles; }
#if SNESRECOMP_SPC_INT
/* For the interpreter's own ways to the registers (spc_int_core.S). */
void spc_hle_int_io(SpciIo *io) {
  static const uint8_t none = 0;
  Apu *apu = g_spc_hle_apu;
  io->port_min = INT32_MAX;
  io->dsp_adr = &apu->dspAdr; io->dsp_regs = NULL; io->fe = &none;   /* (0: the registers are not asked) */
#if HLE_IO_LEAN && SNESRECOMP_DSP_FRONTEND && SNESRECOMP_DSP_STREAM && SNESRECOMP_FE_DEFER && !SNESRECOMP_DSP_FRONTEND_CHECK
  io->dsp_regs = apu->dspRegs; io->fe = (const uint8_t *)&apu->feValid;
#endif
}
/* spc_hle_read_free's answer for a port, as a countdown: with
 * g_spc_hle_left above it, and no call of the host in between, it is yes. */
int32_t spc_hle_ports_min(void) {
#if HLE_IO_LEAN
  const Apu *apu = g_spc_hle_apu;
  if (!s_hle.in_pass || s_hle.base + spc_hle_cyc() < apu->cycles) return INT32_MAX;
  uint64_t end = s_hle.run_end;
  if (apu->portQHead != apu->portQTail) {
    const uint64_t t = apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)].target_cycle;
    if (t <= apu->portClock) return INT32_MAX;
    if (t - apu->portClock < end - apu->cycles) end = apu->cycles + (t - apu->portClock);
  }
  /* (to < end, with to = base + mark - left) */
  const int64_t m = (int64_t)(s_hle.base + g_spc_hle_mark - end);
  return m < INT32_MIN ? INT32_MIN : m > INT32_MAX ? INT32_MAX : (int32_t)m;
#else
  return INT32_MAX;
#endif
}
#endif
uint8_t spc_hle_io_read(unsigned adr) {
  if (!spc_hle_read_free(adr)) HLE_SYNC_READ(adr);
  const uint8_t v = apu_cpuRead(g_spc_hle_apu, (uint16_t)adr);
  /* (A polling loop's turn: a count read from a timer or a register of the
   * S-DSP's is a change; a port's value is kept to compare.) */
  if (adr >= 0xfd) {
    g_spc_hle_changed |= v;
#if SNESRECOMP_SPC_INT
    s_hle.timer_seen |= (uint8_t)(1u << (adr - 0xfd));
#endif
  }
  else if (adr == 0xf3) g_spc_hle_changed = 1;
  else if (adr >= 0xf4 && adr <= 0xf7) {
    const unsigned i = adr - 0xf4;
    if ((s_hle.port_seen >> i & 1) && s_hle.port_val[i] != v) g_spc_hle_changed = 1;   /* it changed during the turn */
    if (!(s_hle.port_seen >> i & 1)) s_hle.port_first[i] = spc_hle_cyc();
    s_hle.port_seen |= (uint8_t)(1u << i);
    s_hle.port_val[i] = v;
  }
  return v;
}
void spc_hle_io_write(unsigned adr, uint8_t val) {
#if SNESRECOMP_SPC_RUN
  /* $F2 says which register is next, which nothing but the driver sees; the
   * byte of sound RAM under it is stored too, and is as plain as a variable
   * (apu_varsAhead counts it as one). */
  if (adr == 0xf2 && g_apu_vars_plain == 1 && s_hle.in_pass && g_spc_hle_left > 0) {
    Apu *const apu = g_spc_hle_apu;
#if SNESRECOMP_SPC_PLAIN == 2
    apu_varsCheck(apu, 0xf2);
#endif
    g_spc_hle_changed = 1;
    apu->dspAdr = apu->ram[0xf2] = val;
    return;
  }
#endif
  if (!spc_hle_write_free(adr)) HLE_SYNC_WRITE(adr);
  g_spc_hle_changed = 1;
  apu_cpuWrite(g_spc_hle_apu, (uint16_t)adr, val);
}
void spc_hle_yield(int code) { longjmp(s_hle.out, code + 1); }
#if SNESRECOMP_SPC_INT
static bool spc_hle_code_ok(const Apu *apu) { (void)apu; return true; }   /* (the bytes are read as they are) */
void spc_hle_code_store(unsigned adr) { (void)adr; }
enum { kHleLong = 200000, kHleTurn = 1000 };   /* (a fifth of a second; a millisecond) */
/* Come to the main loop's wait: what is it now? The read of a timer's count
 * into Y and a BEQ back to it need not be run at all; anything else is a loop
 * that polls, and is run a turn at a time. Looked at each time, as the
 * driver may have stored there, or another have been loaded. */
static void spc_hle_look(const Apu *apu) {
  SpcHleDriver *const d = &s_hle_drv;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 55   /* (planted error 55: only the first time) */
  static uint16_t was;
  if (was == d->wait) return;
  was = d->wait;
#endif
  const uint8_t *const p = &apu->ram[d->wait];
  const bool abs = p[0] == 0xec && p[2] == 0 && p[3] == 0xf0 && p[4] == 0xfb;   /* MOV Y,!$00FD ; BEQ */
  const bool dir = p[0] == 0xeb && p[2] == 0xf0 && p[3] == 0xfc;                /* MOV Y,$FD ; BEQ */
  g_spci_iter = d->wait;
  if (!(abs || dir) || p[1] < 0xfd) {
    if (!d->poll) s_hle.quiet = false;
    d->poll = 1;
    return;
  }
  d->poll = 0;
  d->timer = (uint8_t)(p[1] - 0xfd);
  s_hle_spin = abs ? 8 : 7;
  s_hle_read = abs ? 6 : 5;
  g_spci_iter = (uint16_t)(d->wait + (abs ? 5 : 4));
}
/* The SPC700 has made the instruction at pc0. Where is the main loop's wait?
 * It is a place come back to by a branch with every register as it was the
 * last time, not long ago (kHleTurn), and a timer's counter read as 0 in
 * between: what is waited for is a count, and until it comes nothing changes.
 * (Not long ago: Joe & Mac 2's driver searches a table once a tick, and the
 * first turn of one search is often the last of the one before.) (A loop that waits for a port
 * and no timer is the middle of a transfer: not taken, since the SPC700 has
 * faster ways through one.) Were it the wrong loop, nothing would be wrong:
 * a pass goes from there until it comes back there, whatever it does, and one
 * that does not come back is given up (spc_hle_run, kHleLong). */
static struct { uint16_t at; uint8_t r[8]; uint32_t counts, cycle; } s_hle_heads[4];
static uint32_t s_hle_counts, s_hle_head_n;
static __attribute__((noinline)) void spc_hle_watch(Apu *apu, uint16_t pc0) {
  const Spc *const spc = apu->spc;
  const uint8_t *const ram = apu->ram, op = ram[pc0];
  const uint16_t pc = spc->pc;
  switch (op) {
    case 0xe4: case 0xeb: case 0xf8:   /* a timer's counter read: d */
      if (!spc->z) return;             /* (it has counted) */
      /* fall through */
    case 0x64: case 0x3e: case 0x7e:   /* (compared) */
      if (!spc->p && ram[(uint16_t)(pc0 + 1)] >= 0xfd) s_hle_counts++;
      return;
    case 0xe5: case 0xec: case 0xe9:   /* !a */
      if (!spc->z) return;
      /* fall through */
    case 0x65: case 0x1e: case 0x5e:
      if (!ram[(uint16_t)(pc0 + 2)] && ram[(uint16_t)(pc0 + 1)] >= 0xfd) s_hle_counts++;
      return;
    case 0x2f: case 0x5f: case 0x2e: case 0xde: case 0x6e: case 0xfe: break;
    default: if ((op & 0x1f) != 0x10 && (op & 0x0f) != 0x03) return;
  }
  if (pc > pc0 || spc->p || pc < 0x200 || pc >= 0xffb0) return;
  const uint8_t r[8] = { spc->a, spc->x, spc->y, spc->sp, spc->c, spc->z, spc->n, spc->v };
  uint32_t i = 0;
  while (i < 4 && s_hle_heads[i].at != pc) i++;
  if (i == 4) i = s_hle_head_n++ & 3;
  else if (s_hle_heads[i].counts != s_hle_counts && (uint32_t)apu->cycles - s_hle_heads[i].cycle < kHleTurn && !memcmp(s_hle_heads[i].r, r, sizeof r)) {
#if SNESRECOMP_SPC_LEARN
    if (pc != g_spci_wait) spci_forget();   /* (back at the same place: the same driver, or nothing lost) */
#endif
    s_hle_drv.wait = g_spci_wait = pc;
    memset(g_spc_hle_pages, 0, sizeof g_spc_hle_pages);
    g_spc_hle_pages[0] = 3;
    g_spc_hle_pages[pc >> 11] |= (uint8_t)(1u << ((pc >> 8) & 7));
    return;
  }
  s_hle_heads[i].at = pc;
  memcpy(s_hle_heads[i].r, r, sizeof r);
  s_hle_heads[i].counts = s_hle_counts;
  s_hle_heads[i].cycle = (uint32_t)apu->cycles;
}
/* One instruction of the SPC700's, watched (while a known wait may still be
 * come to, no other is looked for). */
static void spc_hle_step(Apu *apu) {
  const bool watch = !apu->cpuCyclesLeft && (!s_hle_drv.wait || !s_hle.seek);
  const uint16_t pc0 = apu->spc->pc;
  const uint64_t was = apu->cycles;
  apu_runCycles_native(apu, 1);
  if (watch && apu->cycles != was) spc_hle_watch(apu, pc0);
}
#else
#define spc_hle_step(apu) apu_runCycles_native(apu, 1)
static bool spc_hle_code_ok(const Apu *apu) {
  const SpcHleDriver *d = HLE_DRV;
  unsigned n; uint32_t want, h = 2166136261u;
  const uint16_t (*runs)[2] = d->code_runs(&n, &want);
  for (unsigned r = 0; r < n; r++)
    for (unsigned a = runs[r][0]; a < runs[r][1]; a++) h = (h ^ apu->ram[a]) * 16777619u;
  return h == want;
}
void spc_hle_code_store(unsigned adr) {
  const SpcHleDriver *d = HLE_DRV;
  unsigned n; uint32_t want;
  const uint16_t (*runs)[2] = d->code_runs(&n, &want);
  for (unsigned r = 0; r < n; r++)
    if (adr >= runs[r][0] && adr < runs[r][1]) { g_spc_hle_dirty = 1; g_spc_hle_stats[5]++; return; }
}
#endif
#ifdef N64_SPCHLE_LOG   /* (a measurement build's: each hand-over and take-back, and the SPC cycles the SPC700 ran between) */
extern void n64_platform_log(const char *fmt, ...);
static uint64_t s_hle_fell_at;
static unsigned s_hle_logged;
uint64_t g_spc_hle_fell_cycles;
#endif
/* The SPC700 goes on at pc_p (pc, and P in bit 16) from the driver's state
 * as the C has it, at the SPC time the C's cycles come to. */
static void spc_hle_handover(unsigned pc_p) {
  Apu *apu = g_spc_hle_apu;
  Spc *spc = apu->spc;
  g_spc_hle_stats[3]++;
  spc_hle_sync();
#ifdef N64_SPCHLE_LOG
  s_hle_fell_at = apu->cycles;
  if (s_hle_logged < 80) { s_hle_logged++; n64_platform_log("[spchle] handed over at %04x (p %u), cycle %llu, in a %s\n", pc_p & 0xffffu, (pc_p >> 16) & 1u,
                                            (unsigned long long)apu->cycles, s_hle.in_transfer ? "transfer" : s_hle.in_pass ? "pass" : "start"); }
#endif
  spc->a = g_spc_hle_regs.a; spc->x = g_spc_hle_regs.x; spc->y = g_spc_hle_regs.y; spc->sp = g_spc_hle_regs.sp;
  spc->c = g_spc_hle_regs.c != 0; spc->z = g_spc_hle_regs.z == 0; spc->n = (g_spc_hle_regs.n & 0x80) != 0;
  spc->v = g_spc_hle_regs.v != 0;
  spc->p = (pc_p >> 16) & 1;
  spc->pc = (uint16_t)pc_p;
  apu->cpuCyclesLeft = 0;
#if SNESRECOMP_SPC_INT
  if (s_hle.strayed) { s_hle_drv.wait = 0; s_hle.strayed = false; }   /* (it was not the main loop's, or no longer is) */
#endif
  s_hle.active = s_hle.in_pass = s_hle.in_transfer = false;
  s_hle.fell = true;
  s_hle.tries = 0;
  s_hle.seek = kHleSeek;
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
  s_hle.co_ready = s_hle.suspended = false;   /* (a pass that was stopped is dropped with its stack) */
  s_hle.debt = 0;
  s_hle.quiet = false;
  s_hle.seek = 0;
  s_hle.echo_until = 0;
  g_spc_hle_echo = 0;
  g_spc_hle_dirty = 0;
  g_spc_hle_lines = s_hle_no_lines;
#if SNESRECOMP_SPC_INT
  s_hle.strayed = false;
  s_hle_drv.wait = 0;
  s_hle_drv.iter = spci_iter;
  memset(s_hle_heads, 0, sizeof s_hle_heads);
#if SNESRECOMP_SPC_LEARN
  spci_forget();
#endif
#endif
  /* The driver starts on the SPC700 (the boot loader, a loader of its own,
   * its start-up) and is taken over at its main loop, unless spc_hle_boot
   * is called for it first: only an upload done by the host calls that, and
   * an emulated boot (the game's own upload code running against the IPL
   * ROM) never does. */
  s_hle.fell = true;
}
/* Cycles SPC time is ahead, off a run that is asked for (apu_runCycles). */
uint32_t spc_hle_owed(uint32_t clocks) {
  const uint32_t d = s_hle.debt < clocks ? s_hle.debt : clocks;
  s_hle.debt -= d;
  return clocks - d;
}
/* May the C have the driver? It uses its variables and its stack straight
 * from sound RAM. Near the echo that is not where the newest byte is: a store
 * there may still be the S-DSP's to make (apu_echoDivert), and the SPC700's
 * reads wait for it, the C's do not. Pitfall's start-up sets a flag as its
 * last instruction before the main loop, while the echo's address is still
 * page 0: the C read the flag as it was, stored the byte again for another
 * flag of it, and the first was lost. So not while a page it uses is owed a
 * byte, or is the echo's to write.
 * (No page and no stamp: the S-DSP is run in place, nothing is owed.) */
static bool spc_hle_echo_near(Apu *apu) {
#if SNESRECOMP_DSP_STREAM && !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 44)   /* (a deliberate error, never in a real build: not asked) */
  if (!apu->feValid) return true;
  apu_echoNow(apu);
  for (uint32_t p = 0; p < 256; p++)
    if (((g_spc_hle_pages[p >> 3] & apu->spc->dspWatchSync[p >> 3]) >> (p & 7) & 1) && apu_streamReadSlowNow(apu, p)) return true;
#endif
  g_spc_hle_echo = 0;
  return false;
}
/* The SPC700 has the driver (after a hand-over): if it is at the main
 * loop's timer read with the code the C was made from, the C has it again. */
void spc_hle_rejoin(Apu *apu) {
  const SpcHleDriver *d = HLE_DRV;
  const Spc *spc = apu->spc;
  if (!s_hle.fell || apu->cpuCyclesLeft || spc->pc != d->wait || spc->p || spc->stopped) return;
#if SNESRECOMP_SPC_INT
  if (!d->wait) return;
#endif
  /* The SPC700 may have changed the driver's code meanwhile: it must be
   * the code the C was made from. (Once it is known not to be, it is
   * looked at again only now and then.) */
  if (g_spc_hle_dirty && (s_hle.tries++ & 63u)) return;
  if (s_hle.echo_until > apu->cycles) return;
  if (spc_hle_echo_near(apu)) { s_hle.echo_until = apu->cycles + 1024u; return; }   /* (asked again a millisecond on) */
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 18)   /* (a deliberate error, never in a real build: no look) */
  if (!spc_hle_code_ok(apu)) { g_spc_hle_dirty = 1; return; }
#endif
  g_spc_hle_dirty = 0;
  g_spc_hle_apu = apu;
#if SNESRECOMP_SPC_INT
  spc_hle_look(apu);
#else
  g_spc_hle_lines = d->code_lines;
#endif
  s_hle.quiet = false;
  g_spc_hle_regs.a = spc->a; g_spc_hle_regs.x = spc->x; g_spc_hle_regs.y = spc->y; g_spc_hle_regs.sp = spc->sp;
  g_spc_hle_regs.c = spc->c; g_spc_hle_regs.z = !spc->z; g_spc_hle_regs.n = spc->n ? 0x80 : 0; g_spc_hle_regs.v = spc->v;
  s_hle.fell = false;
  s_hle.active = true;
  s_hle.ready = apu->cycles;
  g_spc_hle_stats[4]++;
#ifdef N64_SPCHLE_LOG
  g_spc_hle_fell_cycles += apu->cycles - s_hle_fell_at;
  if (s_hle_logged < 80) n64_platform_log("[spchle] taken back at cycle %llu, after %llu cycles on the SPC700\n",
                                          (unsigned long long)apu->cycles, (unsigned long long)(apu->cycles - s_hle_fell_at));
#endif
}
/* SPC time forward by n cycles: the sample edges at the multiples of 32 in
 * [cycles, cycles + n), as the wait skip gives them. */
static void spc_hle_advance(Apu *apu, uint32_t n) {
#ifdef SNESRECOMP_APU_TIME
  const bool hle_timed = s_hle.in_pass && !s_hle.suspended;
  HLE_T0();
#endif
  const uint32_t to_edge = (32u - (apu->cycles & 31u)) & 31u;
  if (n > to_edge) {
#if SNESRECOMP_SND_FRAME && SNESRECOMP_APU_DEFER_DSP
    apu_dspEdges(apu, (n - 1u - to_edge) / 32u + 1u);
#else
    for (uint32_t e = (n - 1u - to_edge) / 32u + 1u; e; --e) {
#if SNESRECOMP_APU_DEFER_DSP
      apu_dspEdge(apu);
#else
      dsp_cycle(apu->dsp);
      APU_FE_EDGE(apu);
#endif
    }
#endif
  }
  apu->cycles += n;
  apu->portClock += n;
#ifdef SNESRECOMP_APU_TIME
  if (hle_timed) HLE_T1(1);
#endif
}
/* The driver's stack: one stretch of its code after another. */
static void spc_hle_co_main(void) {
  for (;;) {
    int r = spc_hle_call(s_hle.job_fn);
    if (!r && s_hle.job_then) {
      if (g_spc_hle_ret != s_hle.job_then_pc) { spc_hle_handover(g_spc_hle_ret); r = 99; }
      else r = spc_hle_call(s_hle.job_then);
    }
    s_hle.job_r = r;
    s_hle.job_done = true;
    spc_hle_co_leave();
  }
}
/* A stretch has come to its end (99: handed over, the SPC700 has it). */
static void spc_hle_pass_done(Apu *apu) {
  const int r = s_hle.job_r;
  s_hle.job_done = false;
  if (r == 99) return;
  s_hle.in_pass = false;
  s_hle.ready = s_hle.base + spc_hle_cyc();
#if SNESRECOMP_SPC_INT
  s_hle.strayed = false;
  spc_hle_look(apu);
#endif
  if (r == 1) {                  /* the driver's block transfer: ready */
    apu->outPorts[0] = 0xaa;
    apu->outPorts[1] = 0xbb;
    s_hle.in_transfer = true;
  }
  if (s_hle.job_kind == kJobPollTurn) {
    s_hle.period = (uint32_t)(s_hle.ready - s_hle.base);
    s_hle.quiet = !g_spc_hle_changed && !memcmp(&s_hle.before, &g_spc_hle_regs, sizeof s_hle.before) && s_hle.period;
  }
}
/* A stretch of the driver's code with its cycles counted from here: fn,
 * and then `then` if fn returned to then_pc. It runs as far as SPC time
 * goes in this catch-up (s_hle.suspended: the rest later). */
static void spc_hle_pass(Apu *apu, void (*fn)(void), void (*then)(void), uint16_t then_pc, int kind) {
  s_hle.base = s_hle.base_at ? s_hle.base_at : apu->cycles;
  s_hle.base_at = 0;
  g_spc_hle_mark = 0; g_spc_hle_left = 0;   /* (no cycles yet) */
  spc_hle_set_stop();
  s_hle.in_pass = true;
  s_hle.job_fn = fn; s_hle.job_then = then; s_hle.job_then_pc = then_pc; s_hle.job_kind = (uint8_t)kind;
  s_hle.job_done = false;
  s_hle.before = g_spc_hle_regs;
  if (!s_hle.co_ready) { spc_hle_co_init(); s_hle.co_ready = true; }
  { HLE_T0(); spc_hle_co_enter(); HLE_T1(0); }
  if (s_hle.job_done) spc_hle_pass_done(apu);
}
/* The boot upload has put a driver in sound RAM and would start the SPC at
 * `entry`: if it is the driver the C was generated from, the C runs it from
 * here on. Its start-up code runs now, with its cycles: SPC time is ahead
 * by them afterwards, and the catch-ups that follow are shorter by as much. */
bool spc_hle_boot(Apu *apu, uint16_t entry) {
  const SpcHleDriver *d = HLE_DRV;
  spc_hle_reset();
#if SNESRECOMP_SPC_INT
  if (!d->boot) return false;   /* (always: the start-up is the SPC700's) */
#endif
  if (entry != d->entry || !spc_hle_code_ok(apu)) return false;
  g_spc_hle_apu = apu;
  g_spc_hle_lines = d->code_lines;
  memset(&g_spc_hle_regs, 0, sizeof g_spc_hle_regs);
  g_spc_hle_regs.sp = apu->spc->sp;
  g_spc_hle_regs.z = 1;
  s_hle.active = true;
  s_hle.fell = false;
  g_spc_hle_host_transfer = 1;
  s_hle.run_end = UINT64_MAX;
  const uint64_t c0 = apu->cycles;
  spc_hle_pass(apu, d->boot, NULL, 0, kJobPlain);   /* (run_end: all of it now) */
  if (s_hle.active) {
    s_hle.in_pass = true; spc_hle_sync(); s_hle.in_pass = false;   /* SPC time to the main loop's first timer read */
  }
  if (!g_spc_hle_absolute) s_hle.debt += (uint32_t)(apu->cycles - c0);
  apu_native_timers_sync(apu);
  return s_hle.active;
}
/* The cycle at which the driver's timer next has a count for the loop's
 * read (now, if it has one); false: never, as things are. */
static bool spc_hle_fire(Apu *apu, uint64_t *at) {
  const SpcHleDriver *d = HLE_DRV;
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
/* The SPC700 has the driver: it runs to the catch-up's end, or (stepped,
 * while that is worth its cost) until it is at the main loop's `wait` and
 * the C can take over. */
static void spc_hle_lle(Apu *apu) {
  const SpcHleDriver *d = HLE_DRV;
  if (apu->cycles >= s_hle.run_end) return;
  const uint32_t left = (uint32_t)(s_hle.run_end - apu->cycles);
  if (!s_hle.seek && (++s_hle.tries & 7u)) { apu_runCycles_native(apu, left); return; }
  s_hle.seek = s_hle.seek > left ? s_hle.seek - left : 0;
  while (apu->cycles < s_hle.run_end) {
    const uint64_t was = apu->cycles;
    spc_hle_step(apu);
    /* (The HLE draft: the run stops where the 65816 side's wait is over,
     * g_apu_draft_stop, and takes no time until that is cleared.) */
    if (apu->cycles == was) return;
    if (apu->spc->pc == d->wait && !apu->cpuCyclesLeft) {
      spc_hle_rejoin(apu);
      if (s_hle.active) return;
    }
  }
}
/* Has the SPC700 this whole catch-up, with nothing to look for? What
 * apu_runCycles asks first: a loading screen's catch-ups are an instruction
 * long, thousands a frame, and the way through spc_hle_run to the same
 * answer cost Pitfall's a tenth of the frame. (Yes: exactly where
 * spc_hle_rejoin does nothing and spc_hle_lle makes the one plain run.) */
#if SNESRECOMP_PORT_POLL_AHEAD
/* (The same question without the eighths, for apu_runAhead, which is no
 * catch-up of its own: those are still made, and counted, where a wait ends.) */
static inline bool spc_hle_lle_now(const Apu *apu) {
#if SNESRECOMP_SND_FRAME
  return false;
#endif
  return s_hle.fell && !s_hle.debt && !s_hle.seek && apu->spc->pc != HLE_DRV->wait;
}
#endif
#if SNESRECOMP_PORT_POLL_AHEAD
static inline bool spc_hle_at_wait(const Apu *apu) {
  return apu->spc->pc == HLE_DRV->wait && !apu->cpuCyclesLeft;
}
/* The SPC700 has the driver and is watched for its wait, and is not there. */
static inline bool spc_hle_seeking(const Apu *apu) {
#if SNESRECOMP_SND_FRAME
  return false;
#endif
  return s_hle.fell && !s_hle.active && !s_hle.debt && s_hle.seek && apu->spc->pc != HLE_DRV->wait;
}
static inline void spc_hle_sought(uint32_t n) { s_hle.seek = s_hle.seek > n ? s_hle.seek - n : 1; }   /* (0 would count tries) */
#endif
static inline bool spc_hle_lle_only(const Apu *apu) {
#if SNESRECOMP_SND_FRAME
  return false;
#endif
  if (!s_hle.fell || s_hle.debt || s_hle.seek || apu->spc->pc == HLE_DRV->wait || !((s_hle.tries + 1u) & 7u)) return false;
  s_hle.tries++;   /* (counted here only if it is yes: every eighth is stepped, in spc_hle_lle, which counts it) */
  return true;
}
/* A polling loop's turns. One is run when it is due (the loop is back at
 * `wait`) unless the last one was quiet and what it read is as it was:
 * then the turns that follow are that same turn, until the one in which a
 * timer counts or that reads a port the CPU has written. That turn is run
 * from where it started, which may be some cycles ago: what it reads up to
 * now is what the quiet turn read. (Only a port write that lands between
 * two of a turn's reads of that port is not followed: the next turn sees
 * it, as if that one had been quiet.)
 * 0: asleep (*wake: the next count); 1: due; 2: due, a port has changed. */
static int spc_hle_poll_due(Apu *apu, uint64_t *wake) {
  const SpcHleDriver *d = HLE_DRV;
  *wake = UINT64_MAX;
  if (!s_hle.quiet) return 1;
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 19)   /* (a deliberate error, never in a real build: the ports are not looked at) */
  for (unsigned i = 0; i < 4; i++)
    if ((s_hle.port_seen >> i & 1) && apu->inPorts[i] != s_hle.port_val[i]) return 2;
#endif
  apu_native_timers_sync(apu);
  for (unsigned i = 0; i < 3; i++) {
    if (!(HLE_TIMERS(d) >> i & 1)) continue;
    const Timer *t = &apu->timer[i];
    if (t->counter) return 1;
    if (!t->enabled) continue;
    const uint32_t first = ((uint32_t)(t->target - t->divider - 1u) & 0xffu) + 1u;
    const uint64_t at = apu->cycles + (uint64_t)t->cycles + 1u + ((uint64_t)(first - 1u) << (i == 2 ? 4 : 7));
    if (at < *wake) *wake = at;
  }
  return 0;
}
#if SNESRECOMP_PORT_POLL_AHEAD
static bool spc_hle_fire(Apu *apu, uint64_t *at);
/* Is the driver's C at rest, with nothing to do before cycle *at (UINT64_MAX:
 * before the 65816 writes a port), as spc_hle_run would find it? */
static bool spc_hle_asleep(Apu *apu, uint64_t *at) {
  const SpcHleDriver *d = HLE_DRV;
#if SNESRECOMP_SND_FRAME
  return false;
#endif
  if (!s_hle.active || s_hle.suspended || s_hle.debt || s_hle.in_transfer || g_spc_hle_echo || apu->portQHead != apu->portQTail) return false;
  if (d->poll) {
    if (apu->cycles < s_hle.ready) { *at = s_hle.ready; return true; }
    if (spc_hle_poll_due(apu, at)) return false;
    if (*at != UINT64_MAX) *at = s_hle.ready + (*at - s_hle.ready) / s_hle.period * s_hle.period;
  } else {
    if (!spc_hle_fire(apu, at)) { *at = UINT64_MAX; return true; }
    if (*at < s_hle.ready) *at = s_hle.ready;
    else *at = s_hle.ready + (*at - s_hle.ready + HLE_SPIN - 1u) / HLE_SPIN * HLE_SPIN;
  }
  return *at > apu->cycles;
}
#endif
static void spc_hle_poll_turn(Apu *apu) {
  const SpcHleDriver *d = HLE_DRV;
  g_spc_hle_changed = 0;
  s_hle.port_seen = 0;
#if SNESRECOMP_SPC_INT
  s_hle.timer_seen = 0;
#endif
  s_hle.quiet = false;
  g_spc_hle_stats[0]++;
  spc_hle_pass(apu, d->iter, NULL, 0, kJobPollTurn);
}
/* The end of the driver's transfer routine (the 65816 has sent $CC): the
 * address it was sent goes to its pointer, port 0 is answered, the control
 * register is written, and it returns into the pass it was called from. */
static void spc_hle_transfer_end(Apu *apu) {
  const SpcHleDriver *d = HLE_DRV;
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
  if (!spc_hle_code_ok(apu)) { g_spc_hle_dirty = 1; spc_hle_handover(ret); return; }
  if (ret != d->after_pc) { spc_hle_handover(ret); return; }
  spc_hle_pass(apu, d->after_transfer, d->iter_rest, d->rest_pc, kJobPlain);
}
#if SNESRECOMP_SND_FRAME
/* The cycle of timer i's next count after the ones it has (UINT64_MAX:
 * it is stopped). */
static uint64_t spc_hle_timer_next(const Apu *apu, unsigned i) {
  const Timer *t = &apu->timer[i];
  if (!t->enabled) return UINT64_MAX;
  const uint32_t first = ((uint32_t)(t->target - t->divider - 1u) & 0xffu) + 1u;
  return apu->cycles + (uint64_t)t->cycles + 1u + ((uint64_t)(first - 1u) << (i == 2 ? 4 : 7));
}
/* Sound per frame: SPC time to `clocks` on, from one event to the next.
 * An event is a count of the driver's timer (a waiting loop: a pass), or
 * for a polling loop a count of a timer it reads or a change of a port it
 * read (a turn). Passes take no time. */
static void spc_hle_run_frame(Apu *apu, uint32_t clocks) {
  const SpcHleDriver *d = HLE_DRV;
  s_hle.run_end = apu->cycles + clocks;
  for (;;) {
    if (!s_hle.active) {
      spc_hle_lle(apu);   /* (the SPC700 keeps its clock) */
      if (!s_hle.active) return;
    }
    if (s_hle.suspended) {   /* (a pass stopped in a wait at the last catch-up's end) */
      s_hle.suspended = false;
      { HLE_T0(); spc_hle_co_enter(); HLE_T1(0); }
      if (s_hle.job_done) spc_hle_pass_done(apu);
      if (s_hle.suspended) return;
      continue;
    }
    apu_drainPortQueue(apu);
    uint64_t next = s_hle.run_end;
    if (s_hle.in_transfer) {
      if (apu->inPorts[0] == 0xcc) { spc_hle_transfer_end(apu); s_hle.quiet = false; if (s_hle.suspended) return;
        continue; }
    } else if (d->poll) {
      apu_native_timers_sync(apu);
      bool due = !s_hle.quiet;
      for (unsigned i = 0; i < 4 && !due; i++)
        if ((s_hle.port_seen >> i & 1) && apu->inPorts[i] != s_hle.port_val[i]) due = true;
      for (unsigned i = 0; i < 3; i++) {
        if (!(HLE_TIMERS(d) >> i & 1)) continue;
        /* (A count left from before the last turn, which did not read it,
         * waits for the next.) */
        if (apu->timer[i].counter && apu->cycles > s_hle.ready) due = true;
        const uint64_t at = spc_hle_timer_next(apu, i);
        if (at < next) next = at;
      }
      if (due) {
        s_hle.ready = apu->cycles;
        spc_hle_poll_turn(apu);
        s_hle.quiet = true;
        if (s_hle.suspended) return;
        continue;
      }
    } else {
      apu_native_timers_sync(apu);
      if (apu->timer[d->timer].counter) {
        const uint8_t count = apu_cpuRead(apu, (uint16_t)(0xfd + d->timer));
        if (count > 1) g_spc_hle_stats[2]++;
        g_spc_hle_regs.y = g_spc_hle_regs.z = g_spc_hle_regs.n = count;
        g_spc_hle_stats[0]++;
        spc_hle_pass(apu, d->iter, NULL, 0, kJobTimerPass);
        if (s_hle.suspended) return;
        continue;
      }
      const uint64_t at = spc_hle_timer_next(apu, d->timer);
      if (at < next) next = at;
    }
#ifdef HLE_DRAFT_DBG
    { static uint32_t s_it; if (!(++s_it & 0x3ffffu)) { extern void n64_platform_log(const char *fmt, ...); const Timer *t = &apu->timer[d->timer];
        n64_platform_log("[sndframe] it %lu cycles %llu next %llu end %llu passes %lu poll %u xfer %u timer %u en %u ctr %u div %u tgt %u tcyc %lu pend %lu\n",
                         (unsigned long)s_it, (unsigned long long)apu->cycles, (unsigned long long)next, (unsigned long long)s_hle.run_end,
                         (unsigned long)g_spc_hle_stats[0], d->poll, s_hle.in_transfer, d->timer, t->enabled, t->counter, t->divider, t->target,
                         (unsigned long)t->cycles, (unsigned long)apu->dspPending); } }
#endif
    if (apu->cycles >= s_hle.run_end) return;
    if (next > s_hle.run_end) next = s_hle.run_end;
    if (next <= apu->cycles) next = apu->cycles + 1u;
    uint64_t n = next - apu->cycles;
    if (apu->portQHead != apu->portQTail) {
      const ApuPortWrite *write = &apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)];
      const uint64_t distance = write->target_cycle > apu->portClock ? write->target_cycle - apu->portClock : 1u;
      if (distance < n) n = distance;
    }
    spc_hle_advance(apu, (uint32_t)n);
  }
}
#endif
void spc_hle_run(Apu *apu, uint32_t clocks) {
  const SpcHleDriver *d = HLE_DRV;
#if SNESRECOMP_SND_FRAME
  spc_hle_run_frame(apu, clocks); return;
#endif
  s_hle.run_end = apu->cycles + clocks;
  for (;;) {
    if (!s_hle.active) {
      /* Handed over: the SPC700 runs what is left of this catch-up. */
      spc_hle_lle(apu);
      if (!s_hle.active) return;
    }
    if (s_hle.suspended) {
      /* A pass stopped at the end of the last catch-up: on with it. */
      s_hle.suspended = false;
#if SNESRECOMP_SPC_INT
      /* (Long gone from the wait: the interpreter gives it up at its next slow
       * read or turn, spci_step, and the SPC700 is watched for another.) */
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 56)   /* (planted error 56: never given up) */
      if (apu->cycles > s_hle.base + kHleLong) { s_hle.strayed = true; g_spci_ports = 0; }
#endif
#endif
      { HLE_T0(); spc_hle_co_enter(); HLE_T1(0); }
      if (s_hle.job_done) spc_hle_pass_done(apu);
      if (s_hle.suspended) return;       /* (it used all of this one too) */
      continue;
    }
    apu_drainPortQueue(apu);
    uint64_t next = s_hle.run_end, at;
    if (s_hle.in_transfer) {
      if (apu->inPorts[0] == 0xcc) {
        spc_hle_transfer_end(apu);
        if (s_hle.suspended) return;
        continue;
      }
    } else if (__builtin_expect(g_spc_hle_echo, 0)) {
      /* The echo has begun to write a page the C uses (spc_hle_echo_near):
       * the SPC700 goes on, from the main loop's next turn. */
      const uint32_t turn = !d->poll ? HLE_SPIN : s_hle.quiet ? s_hle.period : 0;
      if (turn && s_hle.ready < apu->cycles) s_hle.ready += (apu->cycles - s_hle.ready + turn - 1u) / turn * turn;
      s_hle.quiet = false;
      if (apu->cycles >= s_hle.ready) { spc_hle_handover(d->wait); continue; }
      if (s_hle.ready < next) next = s_hle.ready;
    } else if (d->poll) {
      if (apu->cycles >= s_hle.ready) {
        const int due = spc_hle_poll_due(apu, &at);
        if (due) {
          if (s_hle.quiet) {
            /* Quiet turns went by meanwhile. The one running now: */
            const uint64_t k = (apu->cycles - s_hle.ready) / s_hle.period;
            const uint64_t start = s_hle.ready + k * s_hle.period;
            const uint32_t off = (uint32_t)(apu->cycles - start);
            bool from_start = due == 2;
            for (unsigned i = 0; i < 4 && from_start; i++)
              if ((s_hle.port_seen >> i & 1) && apu->inPorts[i] != s_hle.port_val[i] && s_hle.port_first[i] < off) from_start = false;
            s_hle.quiet = false;
            if (from_start || !off) {
              g_spc_hle_stats[2] += (uint32_t)k;
              s_hle.ready = start;
              s_hle.base_at = start;
            } else {
              /* (It has read what it reads: the next one.) */
              g_spc_hle_stats[2] += (uint32_t)k + 1u;
              s_hle.ready = start + s_hle.period;
              if (s_hle.ready < next) next = s_hle.ready;
              goto advance;
            }
          }
          spc_hle_poll_turn(apu);
          if (s_hle.suspended) return;
          continue;
        }
        /* Asleep until the turn a timer's count falls in. */
        if (at != UINT64_MAX) {
          at = s_hle.ready + (at - s_hle.ready) / s_hle.period * s_hle.period;
          if (at <= apu->cycles) {
            g_spc_hle_stats[2] += (uint32_t)((at - s_hle.ready) / s_hle.period);
            s_hle.ready = at;
            s_hle.base_at = at;
            spc_hle_poll_turn(apu);
            if (s_hle.suspended) return;
            continue;
          }
          if (at < next) next = at;
        }
      } else if (s_hle.ready < next) next = s_hle.ready;
    } else if (spc_hle_fire(apu, &at)) {
      /* The timer read that finds a count: the first of the loop's reads
       * (one every HLE_SPIN cycles from `ready`) at or after the count. */
      if (at < s_hle.ready) at = s_hle.ready;
      else at = s_hle.ready + (at - s_hle.ready + HLE_SPIN - 1u) / HLE_SPIN * HLE_SPIN;
      if (apu->cycles >= at) {
        const uint8_t count = apu_cpuRead(apu, (uint16_t)(0xfd + d->timer));
        if (!count) { s_hle.ready = at + HLE_SPIN; continue; }
        if (count > 1) g_spc_hle_stats[2]++;
        g_spc_hle_regs.y = g_spc_hle_regs.z = g_spc_hle_regs.n = count;
        g_spc_hle_stats[0]++;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 20   /* (a deliberate error, never in a real build: the pass dated at the read) */
        s_hle.base_at = at;
#else
        s_hle.base_at = at + HLE_READ;   /* the pass starts after the read and its branch */
#endif
        spc_hle_pass(apu, d->iter, NULL, 0, kJobTimerPass);
        if (s_hle.suspended) return;
        continue;
      }
      if (at < next) next = at;
    }
  advance:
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
