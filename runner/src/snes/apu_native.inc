/* Native APU time service. Included by apu.c after its private queue helper.
 *
 * The SPC core already executes an instruction atomically at its first clock.
 * Between instruction starts, DSP sample edges and queued CPU port writes,
 * timer advancement is the only work. The timers advance lazily: only when
 * the SPC touches a timer register, and once at the end of each run.
 * Preserve the reference order at an edge: ports, SPC, DSP, then timers.
 * All state stays in Apu; no cached host pointer or unfinished job is saved.
 */
/* Advance one timer by `clocks` APU cycles in closed form. Equivalent to the
 * reference per-cycle step: when the prescaler reaches 0 it reloads with
 * `period` and, if enabled, ticks the divider; the 4-bit counter increments
 * when the 8-bit divider equals target (target 0 means every 256 ticks). */
static void apu_native_timer(Timer *timer, uint32_t clocks, unsigned period_shift,
                             int first_timer) {
  if (clocks <= timer->cycles) {
    timer->cycles -= (uint8_t)clocks;
    return;
  }
  const uint32_t period = 1u << period_shift;
  const uint32_t rest = clocks - timer->cycles;
  const uint32_t ticks = ((rest - 1u) >> period_shift) + 1u;
  timer->cycles = (uint8_t)(ticks * period - rest);
  if (!timer->enabled) return;
  const uint32_t first = ((uint32_t)(timer->target - timer->divider - 1u) & 0xffu) + 1u;
  if (ticks < first) {
    timer->divider = (uint8_t)(timer->divider + ticks);
    return;
  }
  const uint32_t every = timer->target ? timer->target : 256u;
  const uint32_t after = ticks - first;
  const uint32_t fires = 1u + after / every;
  timer->divider = (uint8_t)(after % every);
  timer->counter = (uint8_t)((timer->counter + fires) & 15u);
  if (first_timer) {
    extern uint64_t g_apu_timer0_total_ticks;
    g_apu_timer0_total_ticks += fires;
  }
}

/* Bring the timers up to date with apu->cycles. Called before any SPC access
 * to a timer register and at the end of every native run, so the timers are
 * exact wherever the SPC or the host can observe them. */
static inline void apu_native_timers_sync(Apu *apu) {
  const uint32_t clocks = apu->cycles - apu->timerSyncCycle;
  if (!clocks) return;
  apu->timerSyncCycle = apu->cycles;
  apu_native_timer(&apu->timer[0], clocks, 7, 1);
  apu_native_timer(&apu->timer[1], clocks, 7, 0);
  apu_native_timer(&apu->timer[2], clocks, 4, 0);
}

/* SNESRECOMP_DSP_CYCLE_HOOK names a host function to call in place of
 * dsp_cycle (for example, to time it). It must leave the same state as one
 * dsp_cycle call. */
#ifdef SNESRECOMP_DSP_CYCLE_HOOK
void SNESRECOMP_DSP_CYCLE_HOOK(Dsp *dsp);
#define APU_NATIVE_DSP_CYCLE SNESRECOMP_DSP_CYCLE_HOOK
#else
#define APU_NATIVE_DSP_CYCLE dsp_cycle
#endif

/* Wait loops. Sound drivers spend much of their time in loops of one read
 * of a value that cannot change on its own, then branches back:
 *     loop: MOV reg, Tn-OUT   ; $FD-$FF: a timer counter, reads 0 until it ticks
 *           BEQ loop
 *     loop: CMP X, !$00F4     ; $F4-$F7: a CPU port, changes only when a
 *           BNE loop          ;   queued CPU write lands
 * (MOV A/X/Y or CMP A/X/Y from dp or !abs, or CMP dp,#imm as the IPL ROM's
 * handshake does; then up to three branches, BRA included, that lead back
 * to the read.) Every pass reads the same value, so every pass leaves the
 * same registers and flags; the reads of a timer counter that is 0 leave it
 * 0. Passes are skipped in closed form: for a timer, up to the first pass
 * whose read sees the next increment (which runs normally); for a port, up
 * to the next queued CPU write. A skip never crosses a queued CPU write or
 * the end of the run, and sends the DSP the sample edges the skipped cycles
 * contain, in order, so the result is identical to running every pass
 * (SNESRECOMP_SPC_WAIT_SKIP=0 runs them). Returns the cycles skipped (0: not
 * at such a loop, or nothing to skip). */
#ifndef SNESRECOMP_SPC_WAIT_SKIP
#define SNESRECOMP_SPC_WAIT_SKIP (!SNESRECOMP_SPC_DIAGNOSTICS)
#endif
#if SNESRECOMP_SPC_WAIT_SKIP
/* A code byte as the SPC fetches it (the IPL ROM overlays $FFC0-$FFFF). */
static inline uint8_t apu_native_fetch(const Apu *apu, uint16_t adr) {
  return apu->romReadable && adr >= 0xffc0 ? bootRom[adr - 0xffc0] : apu->ram[adr];
}
#if SNESRECOMP_APU_DEFER_DSP
/* Code in a page the DSP may write would sync it at the fetch. */
#define APU_NATIVE_FETCH_SYNCS(apu, adr) \
  (!((apu)->romReadable && (adr) >= 0xffc0) && APU_DSP_PAGE_BIT((apu)->spc->dspWatchSync, (adr)))
#else
#define APU_NATIVE_FETCH_SYNCS(apu, adr) 0
#endif
/* The reads a wait loop can start with, by where their address is: 1 dp at
 * pc + 1, 2 !abs at pc + 1, 3 dp at pc + 2 (CMP dp,#imm). The run loop
 * checks the opcode and the address inline and calls apu_native_waitSkip
 * only for a read of a port or timer counter: other instructions pay a table
 * load, common reads (MOV A,dp, ...) a few more. */
#if SNESRECOMP_SPC_IDLE_SKIP
#define kApuWaitRead kApuIdleRead   /* (one table: apu.h) */
#else
static const uint8_t kApuWaitRead[256] = {
  [0xe4] = 1, [0xf8] = 1, [0xeb] = 1, [0x64] = 1, [0x3e] = 1, [0x7e] = 1,
  [0xe5] = 2, [0xe9] = 2, [0xec] = 2, [0x65] = 2, [0x1e] = 2, [0x5e] = 2,
  [0x78] = 3,
};
#endif
static inline bool apu_native_waitCandidate(const Apu *apu) {
  const uint16_t pc = apu->spc->pc;
  const unsigned form = kApuWaitRead[apu_native_fetch(apu, pc)];
  if (!form) return false;
  uint16_t adr;
  if (form == 2) {
    if (apu_native_fetch(apu, (uint16_t)(pc + 2))) return false;   /* not page 0 */
    adr = apu_native_fetch(apu, (uint16_t)(pc + 1));
  } else {
    if (apu->spc->p) return false;                                 /* dp in page 1 */
    adr = apu_native_fetch(apu, (uint16_t)(pc + (form == 3 ? 2 : 1)));
  }
  return adr >= 0xf4 && adr != 0xf8 && adr != 0xf9 && adr != 0xfa && adr != 0xfb && adr != 0xfc;
}
/* Out of line: the run loop stays the size its I-cache slot was planned for
 * (n64/icache_order.ld). */
#if SNESRECOMP_SPC_IDLE_SKIP   /* (apu_native_waitSkip follows the idle passes: it looks for one too) */
static inline __attribute__((always_inline)) uint32_t apu_native_waitSkipLoop(Apu *apu, uint32_t clocks) {
#else
static __attribute__((noinline)) uint32_t apu_native_waitSkip(Apu *apu, uint32_t clocks) {
#endif
  Spc *spc = apu->spc;
  const uint16_t pc = spc->pc;
  const uint8_t op = apu_native_fetch(apu, pc);
  /* The read: register (0 A, 1 X, 2 Y, 3 memory vs immediate), MOV or CMP,
   * address, length and cycles (spc.c's cyclesPerOpcode). */
  unsigned reg, len, cyc;
  bool cmp;
  uint16_t adr;
  uint8_t imm = 0;
  switch (op) {
    case 0xe4: reg = 0; cmp = false; len = 2; cyc = 3; break;   /* MOV A, dp */
    case 0xf8: reg = 1; cmp = false; len = 2; cyc = 3; break;   /* MOV X, dp */
    case 0xeb: reg = 2; cmp = false; len = 2; cyc = 3; break;   /* MOV Y, dp */
    case 0xe5: reg = 0; cmp = false; len = 3; cyc = 4; break;   /* MOV A, !abs */
    case 0xe9: reg = 1; cmp = false; len = 3; cyc = 4; break;   /* MOV X, !abs */
    case 0xec: reg = 2; cmp = false; len = 3; cyc = 4; break;   /* MOV Y, !abs */
    case 0x64: reg = 0; cmp = true;  len = 2; cyc = 3; break;   /* CMP A, dp */
    case 0x3e: reg = 1; cmp = true;  len = 2; cyc = 3; break;   /* CMP X, dp */
    case 0x7e: reg = 2; cmp = true;  len = 2; cyc = 3; break;   /* CMP Y, dp */
    case 0x65: reg = 0; cmp = true;  len = 3; cyc = 4; break;   /* CMP A, !abs */
    case 0x1e: reg = 1; cmp = true;  len = 3; cyc = 4; break;   /* CMP X, !abs */
    case 0x5e: reg = 2; cmp = true;  len = 3; cyc = 4; break;   /* CMP Y, !abs */
    case 0x78: reg = 3; cmp = true;  len = 3; cyc = 5; break;   /* CMP dp, #imm */
    default: return 0;
  }
  if (APU_NATIVE_FETCH_SYNCS(apu, pc)) return 0;
  if (op == 0x78) {
    if (spc->p) return 0;
    imm = apu_native_fetch(apu, (uint16_t)(pc + 1));
    adr = apu_native_fetch(apu, (uint16_t)(pc + 2));
  } else if (len == 2) {
    if (spc->p) return 0;                     /* dp is page 1: not the I/O page */
    adr = apu_native_fetch(apu, (uint16_t)(pc + 1));
  } else {
    adr = (uint16_t)(apu_native_fetch(apu, (uint16_t)(pc + 1)) |
                     apu_native_fetch(apu, (uint16_t)(pc + 2)) << 8);
  }
  const bool timer = adr >= 0xfd && adr <= 0xff;
  if (!timer && (adr < 0xf4 || adr > 0xf7)) return 0;
  /* The value every pass reads, and the state a pass leaves. */
  uint8_t v;
  if (timer) {
    apu_native_timers_sync(apu);
    if (apu->timer[adr - 0xfd].counter) return 0;   /* this read sees a count */
#if SNESRECOMP_HLE_DRAFT
    apu_draftTimeWait(apu);
    if (g_apu_draft_stop) return 0;
#endif
    v = 0;
  } else {
#if SNESRECOMP_HLE_DRAFT
    apu_draftLook(apu, (uint8_t)(adr - 0xf4));
#endif
    v = apu->inPorts[adr - 0xf4];
  }
  uint8_t r8 = spc->a, nz;
  bool c = spc->c;
  if (reg == 1) r8 = spc->x;
  else if (reg == 2) r8 = spc->y;
  if (!cmp) {
    nz = v;
  } else {
    const int result = reg == 3 ? v + (imm ^ 0xff) + 1 : r8 + (v ^ 0xff) + 1;
    c = result > 0xff;
    nz = (uint8_t)result;
  }
  const bool z = nz == 0, n = (nz & 0x80) != 0;
  /* The branches: they must lead back to the read. */
  uint32_t pass = cyc;
  uint16_t at = (uint16_t)(pc + len);
  int k;
  for (k = 0; k < 3; k++) {
    const uint8_t b = apu_native_fetch(apu, at);
    if (APU_NATIVE_FETCH_SYNCS(apu, at) || APU_NATIVE_FETCH_SYNCS(apu, (uint16_t)(at + 1)))
      return 0;
    const int8_t rel = (int8_t)apu_native_fetch(apu, (uint16_t)(at + 1));
    bool taken;
    if (b == 0x2f) {
      taken = true;                           /* BRA: 4 cycles */
      pass += 4;
    } else if ((b & 0x1f) == 0x10) {          /* BPL BMI BVC BVS BCC BCS BNE BEQ */
      const unsigned sel = b >> 6;
      const bool flag = sel == 0 ? n : sel == 1 ? spc->v : sel == 2 ? c : z;
      taken = flag == ((b >> 5) & 1);
      pass += taken ? 4u : 2u;
    } else {
      return 0;
    }
    at = taken ? (uint16_t)(at + 2 + rel) : (uint16_t)(at + 2);
    if (at == pc) break;
  }
  if (k == 3) return 0;
  /* Passes that read the same value. */
  uint64_t passes = UINT64_MAX;
  if (timer) {
    const Timer *t = &apu->timer[adr - 0xfd];
    if (t->enabled) {
      /* The counter first increments `fire` cycles from now (the inverse of
       * apu_native_timer): tick n comes when cycles + (n - 1) * period + 1
       * clocks have passed, and the first increment is tick `first`. */
      const uint32_t shift = adr == 0xff ? 4u : 7u;
      const uint32_t first = ((uint32_t)(t->target - t->divider - 1u) & 0xffu) + 1u;
      const uint64_t fire = (uint64_t)t->cycles + ((uint64_t)(first - 1u) << shift) + 1u;
      passes = (fire + pass - 1u) / pass;     /* reads at j * pass < fire */
    }
  }
  uint64_t room = clocks;
  if (apu->portQHead != apu->portQTail) {
    const ApuPortWrite *write = &apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)];
    const uint64_t distance = write->target_cycle - apu->portClock;
    if (distance < room) room = distance;
  }
  if (passes > room / pass) passes = room / pass;
  if (!passes) return 0;
#if SNESRECOMP_HLE_DRAFT
  /* (a run that ends at "polling again": one pass shows it, and the rest
   * of the run's room is not time that has to go by) */
  if (g_apu_draft_arm && !timer) passes = 1;
#endif
  const uint32_t skip = (uint32_t)passes * pass;
#if SNESRECOMP_HLE_DRAFT
  if (!timer) apu_draftRest();   /* a wait loop on a port: it is polling */
#endif
  if (!cmp) {
    if (reg == 0) spc->a = v;
    else if (reg == 1) spc->x = v;
    else spc->y = v;
  } else {
    spc->c = c;
  }
  spc->z = z;
  spc->n = n;
  /* The sample edges at the multiples of 32 in [cycles, cycles + skip). */
  const uint32_t to_edge = (32u - (apu->cycles & 31u)) & 31u;
  if (skip > to_edge) {
    for (uint32_t e = (skip - 1u - to_edge) / 32u + 1u; e; --e) {
#if SNESRECOMP_APU_DEFER_DSP
      apu_dspEdge(apu);
#else
      APU_NATIVE_DSP_CYCLE(apu->dsp);
      APU_FE_EDGE(apu);
#endif
    }
  }
  apu->cycles += skip;
  apu->portClock += skip;
  return skip;
}
#endif

#if SNESRECOMP_SPC_IDLE_SKIP
/* Idle passes. A driver's main loop that has nothing to do still runs from
 * one read of a timer counter round to it again: poll the ports, compare a
 * table with the S-DSP's registers, return. Such a pass is a function of
 * what it read. One pass is recorded while the interpreter runs it (the SPC
 * core reports every read and write): the registers at the read, the
 * memory cells it read before writing them and their values, the cells it
 * wrote first and the last values, the ports, S-DSP registers (those the
 * S-DSP does not change) and $F2 it read, and the timer counters it read,
 * each with its cycle. The pass is idle if it comes back to the read with
 * the registers it left with and stored nothing but what was there (cells
 * it wrote first aside: their old values did not matter). Then, at the
 * read, with those registers and those values in place, the next pass is
 * the same pass as long as its timer reads return what the recorded ones
 * did (worked out from the timers in closed form, read by read), and it is
 * skipped: time moves by its length, the cells it writes first get their
 * values, the timers the state its reads leave. A pass that came out the
 * same with other counter values adds them to the record. Like the wait
 * skip, a skip never crosses a queued CPU write or the end of the run and
 * gives the S-DSP its sample edges. Nothing is assumed about the code: a
 * pass that would differ reads something that differs.
 *
 * When to record is a matter of cost only (a recording runs the pass in
 * the interpreter): not from a read inside another read's recorded pass,
 * not while a timer every known pass read as 0 has a count, not with
 * counters zero and nonzero as when a recording failed, and after a
 * failure with no record to go by, only after a growing number of
 * arrivals. Most arrivals end in apu_native_waitSkip's few lines or in
 * apu_native_idleQuick.
 *
 * The run loop itself is as it was (its size is planned: n64/
 * icache_order.ld). It comes here from the wait skip's call, which it makes
 * at a read of a port or timer reached by a backward transfer, at the start
 * of a run, or where translated code left (it leaves before every such
 * read of a timer). A recording is driven by the SPC core alone: its reads
 * and writes, and each instruction's start (apu_idleInsn), which ends it;
 * translated code does not run meanwhile (spc_dbt_run). */
enum { kIdleHeads = 5, kIdleMemos = 6, kIdleChk = 384, kIdleEv = 6, kIdleTup = 4, kIdleIo = 40,
       kIdleMinLen = 24, kIdleMaxLen = 4000, kIdleMaxAccess = 6000, kIdleHash = 1024, kIdleRetry = 2048, kIdleInner = 4 };
const uint8_t kApuIdleRead[256] = {   /* (the wait skip's reads: 1 dp, 2 !abs, 3 CMP dp,#imm) */
  [0xe4] = 1, [0xf8] = 1, [0xeb] = 1, [0x64] = 1, [0x3e] = 1, [0x7e] = 1,
  [0xe5] = 2, [0xe9] = 2, [0xec] = 2, [0x65] = 2, [0x1e] = 2, [0x5e] = 2,
  [0x78] = 3,
};
typedef struct {
  uint16_t pc, len, nchk;
  uint8_t nev, nio;
  uint8_t reg[6];                          /* a x y sp flags, 0 */
  uint16_t ev_off[kIdleEv];                /* timer reads: cycle in the pass, timer */
  uint8_t ev_t[kIdleEv];
  uint8_t io_kind[kIdleIo], io_idx[kIdleIo], io_val[kIdleIo];   /* 0 port in, 1 S-DSP register, 2 $F2, 3 port out */
  uint8_t rpages[32], wpages[32];          /* pages of the cells read first, written first */
  uint16_t chk_adr[kIdleChk];
  uint8_t chk_val[kIdleChk], chk_wr[kIdleChk];
} IdleBody;
typedef struct {
  uint8_t ntup, tup_next;
  uint16_t blocked;                        /* arrivals `tried` turned away (it is forgotten after kIdleRetry) */
  uint64_t tried;                          /* zero/nonzero patterns of values a recording started from here failed with */
  uint8_t tup[kIdleTup][kIdleEv];          /* counter values the pass is known to be this pass with */
  IdleBody b;
} IdleMemo;
static IdleMemo s_idle_memo[kIdleMemos];
static uint16_t s_idle_memo_pc[kIdleMemos + 2] = { 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff };   /* (0xffff: none) */
/* The reads: one 16-byte line of addresses, one line each of state. */
enum { kIdleInnerRead = 1, kIdleHasMemo = 2, kIdleQuiet = 4 };
static struct {
  uint16_t pc[kIdleHeads];
  uint8_t dorm;                            /* a bit per read: left alone for its `wait` arrivals (frames if kIdleQuiet) */
  uint8_t next, recording;
  uint8_t pad[3];
} s_idle_q = { { 0xffff, 0xffff, 0xffff, 0xffff, 0xffff }, 0, 0, 0, { 0, 0, 0 } };
static struct {
  uint8_t flags, fail, zmask, esc;
  uint8_t reg[5];                          /* the registers of its latest record */
  uint8_t stale;                           /* arrivals with other registers since its records last skipped a pass */
  uint16_t wait;                           /* arrivals before the next look (dorm) or the next recording with no record */
  uint32_t hold;                           /* nothing more to skip at this cycle */
} s_idle_head[kIdleHeads];
_Static_assert(sizeof s_idle_q == 16 && sizeof s_idle_head[0] == 16, "one D-cache line each");
static uint8_t s_idle_memo_next;
static struct {
  uint8_t abort, nomemo, ninner;
  uint16_t naccess;
  uint32_t start;
  Spc *spc;
  uint8_t tupv[kIdleEv];
  uint8_t pat[kIdleMemos];                 /* the pattern each valid record saw at the start (0xff none) */
  uint16_t inner[kIdleInner];              /* other reads the pass came by */
  uint16_t hash[kIdleHash];                /* cell index + 1 by address */
  IdleMemo m;
} s_idle_rec;
/* Statistics: [0] cycles skipped, [1] skips, [2] recordings, [3] recordings
 * that failed, [4] passes skipped, [5] arrivals, [6] arrivals that went past
 * the quick look, [7] CPU count ticks in this code (N64_SPC_IDLE_STATS);
 * and why recordings stopped ([1..12] the numbered places
 * below, [13] the registers or the length at the end, [14] started with no
 * record that held, [15] with one). */
uint32_t g_spc_idle_stats[8], g_spc_idle_why[16];

/* What translated code does at a read (apu_idleReadKind, asked when a
 * block is made). At a read with a record (2) a block ends, and the block
 * that starts there is marked (g_spc_dbt_wait): links to it go through C,
 * so the run loop sees every arrival. At any other read nothing ends: a
 * block that happens to start there is marked (1) and the read is found
 * that way, or not at all. A read that keeps leading nowhere is left alone
 * for longer and longer; from kIdleQuietFail on, by frames and without its
 * mark (kIdleQuiet, 0), so translated code runs through it as if this
 * mechanism were not there. apu_idleFrame puts the mark back when the time
 * is up. Ending blocks at every read, or asking C at every one, costs more
 * than idle passes give in a driver that has none. */
enum { kIdleQuietFail = 6, kIdleMaxFail = 18 };
static void apu_idleMark(uint16_t pc, bool on) {
#if SNESRECOMP_SPC_DBT
  if (on) {
    g_spc_dbt_wait[pc >> 3] |= (uint8_t)(1u << (pc & 7));
    g_spc_dbt_epoch += 2;                  /* links into it go back through C */
  } else {
    g_spc_dbt_wait[pc >> 3] &= (uint8_t)~(1u << (pc & 7));
  }
#else
  (void)pc; (void)on;
#endif
}
int apu_idleReadKind(uint16_t pc) {
  for (int i = 0; i < kIdleHeads; i++)
    if (s_idle_q.pc[i] == pc)
      return (s_idle_head[i].flags & kIdleQuiet) ? 0 : (s_idle_head[i].flags & kIdleHasMemo) ? 2 : 1;
  return 1;
}
/* The read in place h is left alone: for `wait` arrivals, or quiet. */
static void apu_idleSleep(int h) {
  const unsigned fail = s_idle_head[h].fail;
  s_idle_q.dorm |= (uint8_t)(1u << h);
#ifndef SPC_IDLE_NO_QUIET
  if (fail >= kIdleQuietFail) {
    s_idle_head[h].flags |= kIdleQuiet;
    s_idle_head[h].wait = (uint16_t)(1u << (fail - 3));
    apu_idleMark(s_idle_q.pc[h], false);
  }
#endif
}
#ifdef N64_SPC_IDLE_STATS
/* (Diagnostic: the reads, as pc, flags, fail, wait, dormant.) */
void apu_idleDump(uint32_t out[kIdleHeads][5]) {
  for (int h = 0; h < kIdleHeads; h++) {
    out[h][0] = s_idle_q.pc[h]; out[h][1] = s_idle_head[h].flags; out[h][2] = s_idle_head[h].fail;
    out[h][3] = s_idle_head[h].wait; out[h][4] = s_idle_q.dorm >> h & 1;
  }
}
#endif
void apu_idleFrame(void) {
  if (!s_idle_q.dorm) return;
  for (int h = 0; h < kIdleHeads; h++)
    if ((s_idle_q.dorm >> h & 1) && (s_idle_head[h].flags & kIdleQuiet) && !--s_idle_head[h].wait) {
      s_idle_q.dorm &= (uint8_t)~(1u << h);
      s_idle_head[h].flags &= (uint8_t)~kIdleQuiet;
      apu_idleMark(s_idle_q.pc[h], true);
    }
}
static int apu_idleHeadFind(uint16_t pc, bool add) {
  for (int i = 0; i < kIdleHeads; i++)
    if (s_idle_q.pc[i] == pc) return i;
  if (!add) return -1;
  const int i = s_idle_q.next;
  s_idle_q.next = (uint8_t)((s_idle_q.next + 1) % kIdleHeads);
  memset(&s_idle_head[i], 0, sizeof s_idle_head[i]);
  s_idle_q.dorm &= (uint8_t)~(1u << i);
  s_idle_q.pc[i] = pc;
  return i;
}
/* What the quick look goes by, from the records of the read at pc. */
static void apu_idleHeadRefresh(uint16_t pc, const uint8_t *reg) {
  const int h = apu_idleHeadFind(pc, false);
  if (h < 0) return;
  unsigned seen = 0, nonzero = 0;
  bool has = false;
  for (int i = 0; i < kIdleMemos; i++) {
    if (s_idle_memo_pc[i] != pc) continue;
    const IdleMemo *const m = &s_idle_memo[i];
    has = true;
    for (unsigned e = 0; e < m->b.nev; e++) {
      seen |= 1u << m->b.ev_t[e];
      for (unsigned k = 0; k < m->ntup; k++)
        if (m->tup[k][e]) nonzero |= 1u << m->b.ev_t[e];
    }
  }
  s_idle_head[h].flags = (uint8_t)((s_idle_head[h].flags & ~kIdleHasMemo) | (has ? kIdleHasMemo : 0));
  s_idle_head[h].zmask = (uint8_t)(seen & ~nonzero);
  if (reg) memcpy(s_idle_head[h].reg, reg, 5);
}
static void apu_idleAbort(int why) {
  g_spc_idle_why[why]++;
  s_idle_rec.abort = 1;
  if (s_idle_rec.spc) s_idle_rec.spc->idleRec = 0;
}
void apu_idleCancel(void) {
  if (s_idle_rec.spc) s_idle_rec.spc->idleRec = 0;
  s_idle_q.recording = 0;
  for (int i = 0; i < kIdleMemos; i++) s_idle_memo_pc[i] = 0xffff;
  for (int i = 0; i < kIdleHeads; i++) {
    s_idle_head[i].flags = 0;
    s_idle_q.pc[i] = 0xffff;
  }
  s_idle_q.dorm = 0;
}
static void apu_idleIo(unsigned kind, unsigned idx, uint8_t val) {
  IdleBody *const b = &s_idle_rec.m.b;
  for (unsigned i = 0; i < b->nio; i++)
    if (b->io_kind[i] == kind && b->io_idx[i] == idx) {
      if (b->io_val[i] != val) apu_idleAbort(1);   /* it changed during the pass */
      return;
    }
  if (b->nio == kIdleIo) { apu_idleAbort(2); return; }
  b->io_kind[b->nio] = (uint8_t)kind;
  b->io_idx[b->nio] = (uint8_t)idx;
  b->io_val[b->nio++] = val;
}
/* A memory cell read (its value) or written (the value stored). */
static void apu_idleCell(Apu *apu, uint16_t adr, uint8_t val, bool write) {
  IdleBody *const b = &s_idle_rec.m.b;
  unsigned h = (adr * 0x9e37u >> 4) & (kIdleHash - 1);
  for (;; h = (h + 1) & (kIdleHash - 1)) {
    const unsigned e = s_idle_rec.hash[h];
    if (!e) break;
    if (b->chk_adr[e - 1] != adr) continue;
    if (!write) return;
    if (b->chk_wr[e - 1]) b->chk_val[e - 1] = val;
    else if (b->chk_val[e - 1] != val) apu_idleAbort(3);   /* the pass changes a cell it read */
    return;
  }
  if (b->nchk == kIdleChk) { apu_idleAbort(4); return; }
  if (!write) {
#if SNESRECOMP_APU_DEFER_DSP
    if (APU_DSP_PAGE_BIT(apu->spc->dspWatchSync, adr)) { apu_idleAbort(5); return; }   /* the S-DSP may write it */
#endif
    b->rpages[adr >> 11] |= (uint8_t)(1u << ((adr >> 8) & 7));
  } else {
    b->wpages[adr >> 11] |= (uint8_t)(1u << ((adr >> 8) & 7));
  }
  (void)apu;
  b->chk_adr[b->nchk] = adr;
  b->chk_val[b->nchk] = val;
  b->chk_wr[b->nchk] = write;
  s_idle_rec.hash[h] = (uint16_t)(++b->nchk);
}
void apu_idleRead(Apu *apu, uint16_t adr, uint8_t val) {
  IdleBody *const b = &s_idle_rec.m.b;
  if (++s_idle_rec.naccess > kIdleMaxAccess) { apu_idleAbort(6); return; }   /* too long */
  if ((adr & 0xfff0) == 0x00f0) {
    switch (adr) {
      case 0xf0: case 0xf1: case 0xfa: case 0xfb: case 0xfc: return;   /* read as 0 */
      case 0xf2: {
        for (unsigned i = 0; i < b->nchk; i++)
          if (b->chk_adr[i] == 0xf2) return;                           /* the pass's own value */
        apu_idleIo(2, 0, val);
        return;
      }
      case 0xf3: {
#if SNESRECOMP_APU_DEFER_DSP
        const unsigned r = apu->dspAdr & 0x7f;
        if ((r & 0xf) == 8 || (r & 0xf) == 9 || r == 0x7c) apu_idleAbort(7);   /* the S-DSP changes these */
        else apu_idleIo(1, r, val);
#else
        apu_idleAbort(7);
#endif
        return;
      }
      case 0xf4: case 0xf5: case 0xf6: case 0xf7: apu_idleIo(0, adr - 0xf4u, val); return;
      case 0xfd: case 0xfe: case 0xff: {
        const uint32_t off = apu->cycles - s_idle_rec.start;
        if (b->nev == kIdleEv || off > kIdleMaxLen) { apu_idleAbort(8); return; }
        b->ev_off[b->nev] = (uint16_t)off;
        b->ev_t[b->nev] = (uint8_t)(adr - 0xfd);
        s_idle_rec.tupv[b->nev++] = val;
        return;
      }
      default: apu_idleAbort(9); return;
    }
  }
  if (adr >= 0xffc0) { apu_idleAbort(10); return; }   /* (the IPL ROM may be there) */
  apu_idleCell(apu, adr, val, false);
}
void apu_idleWrite(Apu *apu, uint16_t adr, uint8_t val) {
  if ((adr & 0xfff0) == 0x00f0) {
    if (adr == 0xf2) {
      apu_idleCell(apu, adr, val, true);
    } else if (adr >= 0xf4 && adr <= 0xf7 && apu->outPorts[adr - 0xf4] == val && apu->ram[adr] == val) {
      apu_idleIo(3, adr - 0xf4u, val);
      apu_idleCell(apu, adr, val, false);
    } else {
      apu_idleAbort(11);
    }
    return;
  }
  if (adr >= 0xffc0) { apu_idleAbort(12); return; }
  apu_idleCell(apu, adr, val, true);
}
static inline void apu_idleRegs(const Spc *spc, uint8_t reg[6]) {
  reg[0] = spc->a; reg[1] = spc->x; reg[2] = spc->y; reg[3] = spc->sp;
  reg[4] = (uint8_t)(spc->c | spc->z << 1 | spc->v << 2 | spc->n << 3 | spc->i << 4 | spc->h << 5 | spc->p << 6 |
                     spc->b << 7);
  reg[5] = 0;
}
/* Whether what the record's pass read is in place. */
static bool apu_idleValid(const Apu *apu, const IdleMemo *m) {
  const IdleBody *const b = &m->b;
#if SNESRECOMP_APU_DEFER_DSP
  for (int i = 0; i < 32; i++)
    if ((b->rpages[i] & apu->spc->dspWatchSync[i]) | (b->wpages[i] & apu->spc->dspWatchLog[i])) return false;
#endif
  const uint8_t *const ram = apu->ram;
  for (unsigned i = 0; i < b->nchk; i++)
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 16   /* (a deliberate error, never in a real build: every third cell unchecked) */
    if (i % 3 == 0) continue; else
#endif
    if (!b->chk_wr[i] && ram[b->chk_adr[i]] != b->chk_val[i]) return false;
  for (unsigned i = 0; i < b->nio; i++) {
    uint8_t now;
    switch (b->io_kind[i]) {
      case 0: now = apu->inPorts[b->io_idx[i]]; break;
#if SNESRECOMP_APU_DEFER_DSP
      case 1: now = apu->dspRegs[b->io_idx[i]]; break;
#endif
      case 2: now = apu->dspAdr; break;
      default: now = apu->outPorts[b->io_idx[i]]; break;
    }
    if (now != b->io_val[i]) return false;
  }
  return true;
}
/* The record's pass from timers t (current at its start): the values its
 * reads return, and the timers after it. */
static void apu_idleSim(const IdleBody *b, Timer t[3], uint8_t v[kIdleEv]) {
  uint32_t pos = 0;
  for (unsigned e = 0; e <= b->nev; e++) {
    const uint32_t off = e < b->nev ? b->ev_off[e] : b->len;
    if (off != pos) {
      apu_native_timer(&t[0], off - pos, 7, 1);
      apu_native_timer(&t[1], off - pos, 7, 0);
      apu_native_timer(&t[2], off - pos, 4, 0);
      pos = off;
    }
    if (e < b->nev) {
      v[e] = t[b->ev_t[e]].counter;
      t[b->ev_t[e]].counter = 0;
    }
  }
}
static unsigned apu_idlePattern(const IdleBody *b, const uint8_t v[kIdleEv]) {
  unsigned pat = 0;
  for (unsigned e = 0; e < b->nev; e++) pat |= (unsigned)(v[e] != 0) << e;
  return pat;
}
/* The recording ends: at its read again (done), or given up. */
static void apu_idleEnd(Apu *apu, bool done) {
  IdleMemo *const m = &s_idle_rec.m;
  IdleBody *const b = &m->b;
  bool ok = done && !s_idle_rec.abort;
  s_idle_q.recording = 0;
  apu->spc->idleRec = 0;
  if (ok) {
    uint8_t reg[6];
    apu_idleRegs(apu->spc, reg);
    const uint32_t len = apu->cycles - s_idle_rec.start;
    /* (a pass of a few cycles is a wait loop: the wait skip's) */
    ok = len >= kIdleMinLen && len <= kIdleMaxLen && !memcmp(reg, b->reg, 6);
    if (!ok) g_spc_idle_why[13]++;
    b->len = (uint16_t)len;
    /* $F2 read before the pass wrote it: the pass must leave what it found. */
    for (unsigned i = 0; ok && i < b->nio; i++)
      if (b->io_kind[i] == 2)
        for (unsigned k = 0; k < b->nchk; k++)
          if (b->chk_adr[k] == 0xf2 && b->chk_val[k] != b->io_val[i]) ok = false;
  }
  const int h = apu_idleHeadFind(b->pc, false);
  if (!ok) {
    g_spc_idle_stats[3]++;
    for (int i = 0; i < kIdleMemos; i++)
      if (s_idle_rec.pat[i] != 0xff) s_idle_memo[i].tried |= 1ull << s_idle_rec.pat[i];
    if (s_idle_rec.nomemo && h >= 0) {
      if (s_idle_head[h].fail < kIdleMaxFail) s_idle_head[h].fail++;
      s_idle_head[h].wait = (uint16_t)((1u << (s_idle_head[h].fail < 12 ? s_idle_head[h].fail : 12)) - 1u);
    }
    return;
  }
  if (h >= 0) s_idle_head[h].fail = s_idle_head[h].wait = 0;
  /* The reads the pass came by are inside it: nothing starts from them. */
  for (unsigned i = 0; i < s_idle_rec.ninner; i++) {
    const int o = apu_idleHeadFind(s_idle_rec.inner[i], false);
    if (o >= 0 && o != h) s_idle_head[o].flags |= kIdleInnerRead;
  }
  if (h >= 0) s_idle_head[h].flags &= (uint8_t)~kIdleInnerRead;
  /* The same pass with other counter values: one more row. */
  for (int i = 0; i < kIdleMemos; i++) {
    IdleMemo *const o = &s_idle_memo[i];
    if (s_idle_memo_pc[i] != b->pc || memcmp(&o->b, b, sizeof *b)) continue;
    bool have = false;
    for (unsigned k = 0; k < o->ntup && !have; k++) have = !memcmp(o->tup[k], s_idle_rec.tupv, kIdleEv);
    if (!have) {
      unsigned k = o->ntup;
      if (k == kIdleTup) { k = o->tup_next; o->tup_next = (uint8_t)((o->tup_next + 1) % kIdleTup); }
      else o->ntup++;
      memcpy(o->tup[k], s_idle_rec.tupv, kIdleEv);
    }
    apu_idleHeadRefresh(b->pc, b->reg);
    return;
  }
  /* A new record: over one for this read that no longer holds, or a free
   * one, or the next in turn. */
  int at = -1;
  for (int i = 0; i < kIdleMemos && at < 0; i++)
    if (s_idle_memo_pc[i] == b->pc && !apu_idleValid(apu, &s_idle_memo[i])) at = i;
  for (int i = 0; i < kIdleMemos && at < 0; i++)
    if (s_idle_memo_pc[i] == 0xffff) at = i;
  if (at < 0) { at = s_idle_memo_next; s_idle_memo_next = (uint8_t)((s_idle_memo_next + 1) % kIdleMemos); }
  IdleMemo *const o = &s_idle_memo[at];
  const uint16_t was = s_idle_memo_pc[at];
  /* Over a record of the same read with the same timer reads: what failed
   * from that one (a pass with work to do, as a rule) is not tried again. */
  if (!(was == b->pc && o->b.nev == b->nev && !memcmp(o->b.ev_off, b->ev_off, sizeof b->ev_off) &&
        !memcmp(o->b.ev_t, b->ev_t, sizeof b->ev_t))) {
    o->tried = 0;
    o->blocked = 0;
  }
  memcpy(&o->b, b, sizeof *b);
  s_idle_memo_pc[at] = b->pc;
  o->ntup = 1;
  o->tup_next = 0;
  memcpy(o->tup[0], s_idle_rec.tupv, kIdleEv);
  if (was != 0xffff && was != b->pc) apu_idleHeadRefresh(was, NULL);
  apu_idleHeadRefresh(b->pc, b->reg);
}
/* An instruction is about to start while a pass is recorded (the SPC core,
 * with apu->cycles at its start): back at the read, the recording is done. */
void apu_idleInsn(Apu *apu) {
  const uint16_t pc = apu->spc->pc;
  const uint32_t len = apu->cycles - s_idle_rec.start;
  if (pc == s_idle_rec.m.b.pc) {
    if (len) apu_idleEnd(apu, true);
  } else if (len > kIdleMaxLen) {
    apu_idleAbort(6);
  } else if (apu_idleReadAt(apu->ram, pc, apu->spc->p)) {   /* another read inside the pass */
    unsigned i = 0;
    while (i < s_idle_rec.ninner && s_idle_rec.inner[i] != pc) i++;
    if (i == s_idle_rec.ninner && i < kIdleInner) s_idle_rec.inner[s_idle_rec.ninner++] = pc;
  }
}
/* At a read of a timer counter, between instructions: the cycles skipped
 * (0: none). Out of line, as the wait skip is. */
static __attribute__((noinline)) uint32_t apu_native_idle(Apu *apu, uint32_t clocks) {
  Spc *const spc = apu->spc;
  const uint16_t pc = spc->pc;
#ifdef SPC_IDLE_START_OFF   /* (bisection: built in but never used) */
  return 0;
#endif
  g_spc_idle_stats[6]++;
  if (apu->romReadable && pc >= 0xff00) return 0;
  if (s_idle_q.recording) {
    if (!s_idle_rec.abort) return 0;        /* (a read inside the pass: apu_idleInsn noted it) */
    apu_idleEnd(apu, false);
  }
  const int h = apu_idleHeadFind(pc, true);
  if (s_idle_head[h].flags & kIdleInnerRead) return 0;
  uint8_t reg[6];
  apu_idleRegs(spc, reg);

  uint64_t room = clocks;
  if (apu->portQHead != apu->portQTail) {
    const ApuPortWrite *write = &apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)];
    const uint64_t distance = write->target_cycle - apu->portClock;
    if (distance < room) room = distance;
  }
  apu_native_timers_sync(apu);
  extern uint64_t g_apu_timer0_total_ticks;
  Timer base[3];
  memcpy(base, apu->timer, sizeof base);
  uint8_t state[kIdleMemos];               /* 0 not looked at, 1 holds, 2 does not, 3 holds and its writes are made */
  uint8_t pat[kIdleMemos];
  memset(state, 0, sizeof state);
  memset(pat, 0xff, sizeof pat);
  uint32_t total = 0, passes = 0;
  bool want = false, any = false, tight = false, blocked = false, more = false;
  for (;;) {
    bool went = false;
    for (int i = 0; i < kIdleMemos && !went; i++) {
      if (s_idle_memo_pc[i] != pc) continue;
      IdleMemo *const m = &s_idle_memo[i];
      if (state[i] == 2 || memcmp(m->b.reg, reg, 6)) continue;
      if (m->b.len > room - total) { tight = true; continue; }
      Timer t[3];
      uint8_t v[kIdleEv];
      memset(v, 0, sizeof v);
      memcpy(t, base, sizeof t);
      const uint64_t ticks = g_apu_timer0_total_ticks;
      apu_idleSim(&m->b, t, v);
      bool known = false;
      for (unsigned k = 0; k < m->ntup && !known; k++) known = !memcmp(m->tup[k], v, kIdleEv);
      const unsigned p = apu_idlePattern(&m->b, v);
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 17   /* (a deliberate error, never in a real build: any counter values will do) */
      known = true;
#endif
      if (!known) {
        g_apu_timer0_total_ticks = ticks;
        /* Worth recording with these values? Not if a recording from here
         * failed with counters zero and nonzero as now. */
        if (m->tried >> p & 1) {
          if (!total) {
            blocked = true;
            if (++m->blocked == kIdleRetry) { m->tried = 0; m->blocked = 0; }
          }
          continue;
        }
        if (total) { more = true; continue; }   /* (the next arrival decides) */
        if (!state[i]) state[i] = apu_idleValid(apu, m) ? 1 : 2;
        if (state[i] == 1) { any = true; want = true; pat[i] = (uint8_t)p; }
        continue;
      }
      if (!state[i]) state[i] = apu_idleValid(apu, m) ? 1 : 2;
      if (state[i] == 2) { g_apu_timer0_total_ticks = ticks; continue; }
      any = true;
      /* The pass is skipped. Its first skip stores what it writes first. */
      if (state[i] == 1) {
        for (unsigned k = 0; k < m->b.nchk; k++) {
          if (!m->b.chk_wr[k]) continue;
          const uint16_t adr = m->b.chk_adr[k];
          if (adr == 0xf2) apu_cpuWrite(apu, adr, m->b.chk_val[k]);
          else if (apu->ram[adr] != m->b.chk_val[k]) apu_spcWriteRam(apu, adr, m->b.chk_val[k]);
        }
        for (int o = 0; o < kIdleMemos; o++)
          if (o != i && state[o] == 1) state[o] = 0;   /* (they may have read those cells) */
        state[i] = 3;
      }
      memcpy(base, t, sizeof base);
      total += m->b.len;
      passes++;
      went = true;
    }
    if (!went) break;
  }
  if (total) {
    memcpy(apu->timer, base, sizeof base);
    /* The sample edges at the multiples of 32 in [cycles, cycles + total). */
    const uint32_t to_edge = (32u - (apu->cycles & 31u)) & 31u;
    if (total > to_edge) {
      for (uint32_t e = (total - 1u - to_edge) / 32u + 1u; e; --e) {
#if SNESRECOMP_APU_DEFER_DSP
        apu_dspEdge(apu);
#else
        APU_NATIVE_DSP_CYCLE(apu->dsp);
        APU_FE_EDGE(apu);
#endif
      }
    }
    apu->cycles += total;
    apu->portClock += total;
    apu->timerSyncCycle = apu->cycles;
    /* The pass after these is not one to skip (unless time ran out, or it
     * may be worth a recording): the run loop comes straight back here. */
    if (!tight && !more) s_idle_head[h].hold = apu->cycles;
    s_idle_head[h].stale = 0;
#if SNESRECOMP_HLE_DRAFT
    apu_draftRest();               /* a whole pass that found nothing new */
#endif
    g_spc_idle_stats[0] += total;
    g_spc_idle_stats[1]++;
    g_spc_idle_stats[4] += passes;
    return total;
  }
  /* Nothing skipped: record the pass from here? */
  if (tight && !want) return 0;
  if (!any) {
    if (blocked) return 0;
    if (s_idle_head[h].wait) { s_idle_head[h].wait--; return 0; }
  } else if (!want) {
    return 0;
  }
  memset(&s_idle_rec, 0, sizeof s_idle_rec);
  memcpy(s_idle_rec.pat, pat, sizeof pat);
  s_idle_rec.nomemo = !any;
  g_spc_idle_why[any ? 15 : 14]++;
  s_idle_rec.start = apu->cycles;
  s_idle_rec.spc = spc;
  s_idle_rec.m.b.pc = pc;
  memcpy(s_idle_rec.m.b.reg, reg, 6);
  s_idle_q.recording = 1;
  spc->idleRec = 1;
  g_spc_idle_stats[2]++;
  return 0;
}
/* The quick look at an arrival (h: the read's place, kIdleHeads if it has
 * none yet): most have nothing to skip and nothing worth recording, and
 * end here on two lines of data. */
static __attribute__((noinline)) uint32_t apu_native_idleQuick(Apu *apu, uint32_t clocks, int h) {
  const Spc *const spc = apu->spc;
  const uint16_t pc = spc->pc;
  g_spc_idle_stats[5]++;
  if (h == kIdleHeads || s_idle_q.recording) return apu_native_idle(apu, clocks);
  const unsigned flags = s_idle_head[h].flags;
  if (flags & kIdleInnerRead) {            /* (left alone) */
    if (s_idle_head[h].fail < 9) s_idle_head[h].fail = 9;
    else if (s_idle_head[h].fail < kIdleMaxFail) s_idle_head[h].fail++;
    s_idle_head[h].wait = 4095;
    apu_idleSleep(h);
    return 0;
  }
  if (s_idle_head[h].hold == apu->cycles) return 0;
  if (flags & kIdleHasMemo) {
    uint8_t reg[6];
    apu_idleRegs(spc, reg);
    if (!memcmp(reg, s_idle_head[h].reg, 5)) {
      /* A timer every known pass read as 0 already has a count: a pass
       * with work to do (now and then it is looked at all the same). */
      const unsigned z = s_idle_head[h].zmask;
      if (z) {
        apu_native_timers_sync(apu);
        if (((z & 1) && apu->timer[0].counter) || ((z & 2) && apu->timer[1].counter) ||
            ((z & 4) && apu->timer[2].counter)) {
          if (++s_idle_head[h].esc) return 0;
        }
      }
      return apu_native_idle(apu, clocks);
    }
    /* Records nothing has matched for 255 arrivals are dropped (a state the
     * driver has left): the read may then be left alone. */
    if (!++s_idle_head[h].stale) {
      for (int i = 0; i < kIdleMemos; i++)
        if (s_idle_memo_pc[i] == pc) s_idle_memo_pc[i] = 0xffff;
      s_idle_head[h].flags &= (uint8_t)~kIdleHasMemo;
    }
  }
  if (s_idle_head[h].wait) {
    if (flags & kIdleHasMemo) s_idle_head[h].wait--;
    else apu_idleSleep(h);   /* apu_native_waitSkip or apu_idleFrame counts down */
    return 0;
  }
  return apu_native_idle(apu, clocks);
}
#if SNESRECOMP_SPC_WAIT_SKIP
/* The run loop's call at a read of a port or timer counter: a wait loop's
 * passes, or idle passes from a read of a timer. */
static __attribute__((noinline)) uint32_t apu_native_waitSkip(Apu *apu, uint32_t clocks) {
  const uint32_t skipped = apu_native_waitSkipLoop(apu, clocks);
  if (skipped) return skipped;
  const uint16_t pc = apu->spc->pc;
  if (!apu_idleReadAt(apu->ram, pc, apu->spc->p)) return 0;
#if SNESRECOMP_HLE_DRAFT
  if (apu_draftQueued()) return 0;   /* a message waits: the pass is run, and its reads bring it in */
#endif
  int h = 0;
  while (h < kIdleHeads && s_idle_q.pc[h] != pc) h++;
  if (h < kIdleHeads && (s_idle_q.dorm >> h & 1)) {   /* a read that leads nowhere: left alone for a while */
#ifdef N64_SPC_IDLE_STATS
    g_spc_idle_why[0]++;                   /* (arrivals at a read left alone) */
#endif
    if (!(s_idle_head[h].flags & kIdleQuiet) && !--s_idle_head[h].wait) s_idle_q.dorm &= (uint8_t)~(1u << h);
    return 0;
  }
#ifdef N64_SPC_IDLE_STATS
  uint32_t t0; __asm__ volatile("mfc0 %0,$9" : "=r"(t0));
  const uint32_t r = apu_native_idleQuick(apu, clocks, h);
  uint32_t t1; __asm__ volatile("mfc0 %0,$9" : "=r"(t1));
  g_spc_idle_stats[7] += t1 - t0;          /* (CPU count ticks in the idle-pass code) */
  return r;
#else
  return apu_native_idleQuick(apu, clocks, h);
#endif
}
#endif
#endif

#ifdef SNESRECOMP_SPC_PC_PROFILE
/* Profiling builds: SPC cycles executed by instruction address, and cycles
 * the wait skip fast-forwarded (n64 dumps the busiest addresses). */
uint32_t g_spc_pc_cycles[0x10000];
uint32_t g_spc_skip_cycles, g_spc_skip_count, g_spc_run_cycles;
/* With the translator on, the interpreter's instructions by why they were
 * not translated code, and by opcode: [why][op] = { count, cycles }.
 * 0 no block can start here (marked), 1 not a block start (reached by
 * stepping), 2 the block did not fit in the time left, 3 the block was
 * refused or not made, 4 outside the translator's range, 5 translated
 * code left before it. */
uint32_t g_spc_why[6][256][2];
int g_spc_why_now;
#endif

#if SNESRECOMP_SPC_DBT
/* The runtime's side of the SPC translator (apu.h). */
uint32_t g_spc_dbt_edges;   /* edges run by translated code (self-check) */
uint8_t g_spc_dbt_wait[8192];   /* pcs where the wait skip fast-forwarded a loop */
int spc_dbt_edge(Apu *apu, uint32_t cycle) {
  apu->cycles = cycle;
  g_spc_dbt_edges++;
#if SNESRECOMP_APU_DEFER_DSP
  const uint32_t pending = apu->dspPending;
  apu_dspEdge(apu);
  return (pending == 0 || apu->dspPending != pending + 1)
#ifdef SNESRECOMP_FE_EDGE_FLAG   /* bit 1: the front end has a sample to process before a store */
         | ((!apu->feValid || (apu->feLag ? APU_FE_BEHIND(apu) : APU_FE_DUE(apu))) ? 2 : 0)
#endif
         ;
#else
  APU_NATIVE_DSP_CYCLE(apu->dsp);
  APU_FE_EDGE(apu);
  return 0;
#endif
}
void spc_dbt_fe(Apu *apu) {
  APU_FE_BEFORE_ARAM_WRITE(apu);
#if SNESRECOMP_DSP_STREAM
  /* A voice is untracked (the front end may just have found it so): every
   * store goes in the ledger, which translated code leaves to the slow
   * path. The exact test keeps these bits while it lasts. */
  if (apu->fe.untracked) memset(apu->spc->dspWatchLog, 0xff, sizeof apu->spc->dspWatchLog);
#endif
}
void spc_dbt_slow_write(Apu *apu, uint32_t adr, uint32_t val, uint32_t cycle) {
  /* A store to a page the deferred S-DSP watches: apu_spcWriteRam's slow
   * path (the front end has been caught up). */
  apu->cycles = cycle;
#if SNESRECOMP_DSP_STREAM
  /* The audio split: the page's bit says "maybe". (apu_spcWriteRam after
   * its front-end and code-line steps, which translated code has made.) */
  if (apu_streamWriteIsSlow(apu, adr >> 8)) {
    apu_dspWriteSlow(apu, (uint16_t)adr, (uint8_t)val);
  } else {
    if (apu->fe.untracked) apu_streamLedger(apu, (uint16_t)adr);
    apu->ram[adr] = (uint8_t)val;
  }
#else
  apu_dspWriteSlow(apu, (uint16_t)adr, (uint8_t)val);
#endif
}
uint32_t spc_dbt_read_any(Apu *apu, uint32_t adr, uint32_t cycle) {
  apu->cycles = cycle;   /* a read of a page the S-DSP may write: it syncs */
  return apu_spcReadRam(apu, (uint16_t)adr);
}
uint32_t spc_dbt_io_read(Apu *apu, uint32_t adr, uint32_t cycle) {
  apu->cycles = cycle;   /* (a sync it causes starts a new epoch itself) */
#if SNESRECOMP_HLE_DRAFT
  /* (translated code does not keep the SPC's pc: the call's place stands for it) */
  g_apu_draft_site = (uint32_t)(uintptr_t)__builtin_return_address(0);
  const uint32_t v = apu_cpuRead(apu, (uint16_t)adr);
  g_apu_draft_site = 0;
  return v;
#else
  return apu_cpuRead(apu, (uint16_t)adr);
#endif
}
void spc_dbt_io_write(Apu *apu, uint32_t adr, uint32_t val, uint32_t cycle) {
  apu->cycles = cycle;
  apu_cpuWrite(apu, (uint16_t)adr, (uint8_t)val);
}
uint32_t g_spc_dbt_total;   /* SPC cycles run (statistics) */
/* Whether the run loop should hand the instruction at pc to the
 * translator: a block is there, or nobody has tried yet and pc is where a
 * block may start, a control-flow target (reached by a jump, branch, call
 * or return, or where translated code left at a block boundary). A pc the
 * interpreter reached by stepping through straight-line code (a block that
 * did not fit in the time left, say) gets no block of its own: every
 * suffix of a block would. */
#ifdef SPC_DBT_START_OFF
bool g_spc_dbt_enabled = false;   /* (bisection: the translator built in but never used) */
#else
bool g_spc_dbt_enabled = true;
#endif   /* (the translator's self-test runs a reference with it off) */
static inline bool apu_native_dbtWants(uint16_t pc, bool at_target) {
  if (__builtin_expect(!g_spc_dbt_enabled, 0)) return false;
  void **const pg = g_spc_dbt_map[pc >> 8];
  if (!pg) return at_target;
  void *const e = pg[pc & 255];
  return e ? e != (void *)1 : at_target;
}
/* After the interpreter ran the instruction at ppc: whether pc may start a
 * block: ppc transferred control (SPC instructions are 1-3 bytes long), or
 * ppc is one the translator does not cover (marked (void *)1), so a block
 * stopped before it. */
static inline bool apu_native_dbtTransfer(uint16_t ppc, uint16_t pc) {
  if ((uint16_t)(pc - ppc) > 3u) return true;
  void **const pg = g_spc_dbt_map[ppc >> 8];
  return pg && pg[ppc & 255] == (void *)1;
}
#endif

#if defined(SNESRECOMP_SPC_PC_PROFILE) && SNESRECOMP_SPC_DBT
static int apu_native_why(uint16_t pc) {
  if (pc < 0x200 || pc >= 0xff00) return 4;
  void **const pg = g_spc_dbt_map[pc >> 8];
  return pg && pg[pc & 255] == (void *)1 ? 0 : 1;
}
#define SPC_WHY(pc, w, cyc) do { const uint8_t op_ = apu->ram[pc]; g_spc_why[w][op_][0]++; g_spc_why[w][op_][1] += (cyc); } while (0)
#else
#define SPC_WHY(pc, w, cyc) ((void)0)
#endif
#ifdef N64_SPCHLE_LOG   /* (interpreted SPC700 instructions: [0] with the driver's C on, [1] handed over or without it) */
uint32_t g_spc_ops_by[2];
bool spc_hle_active(void);
#define SPC_OPS_NOTE() (g_spc_ops_by[!spc_hle_active()]++)
#else
#define SPC_OPS_NOTE() ((void)0)
#endif
static void apu_runCycles_native(Apu *apu, uint32_t clocks) {
#if SNESRECOMP_SPC_DBT
  g_spc_dbt_total += clocks;
#endif
#if SNESRECOMP_SPC_WAIT_SKIP
  /* A wait loop's read is reached at the start of a run (a catch-up that
   * stopped inside the loop) or by a taken branch back to it: only then is
   * it looked for, and only with room for a pass (at least 7 cycles). */
  bool wait_check = true;
#endif
#if SNESRECOMP_SPC_DBT
  bool at_target = false;   /* (a catch-up starts wherever the last one stopped) */
#ifdef SNESRECOMP_SPC_PC_PROFILE
  int why_tried = -1;
#endif
#endif
  while (clocks) {
#if SNESRECOMP_HLE_DRAFT
    if (g_apu_draft_stop) break;   /* what the 65816 side waited for has happened */
#endif
    apu_drainPortQueue(apu);
#if SNESRECOMP_SPC_WAIT_SKIP
    if (wait_check && !apu->cpuCyclesLeft && clocks >= 7 && apu_native_waitCandidate(apu) &&
        !apu->spc->stopped) {
      const uint32_t skipped = apu_native_waitSkip(apu, clocks);
      if (skipped) {
#if SNESRECOMP_SPC_DBT
        /* A wait loop the skip handles: translated code leaves before it
         * (spc_dbt_may_run), so the skip gets to fast-forward it. */
        const uint16_t wpc = apu->spc->pc;
#ifndef SPC_DBT_NO_WAITMARK
        if (!(g_spc_dbt_wait[wpc >> 3] & (1u << (wpc & 7)))) {
          g_spc_dbt_wait[wpc >> 3] |= (uint8_t)(1u << (wpc & 7));
          g_spc_dbt_epoch += 2;   /* links into it go back through C */
        }
#endif
        at_target = true;      /* (the loop's pc: a branch target) */
#endif
#ifdef SNESRECOMP_SPC_PC_PROFILE
        g_spc_skip_cycles += skipped;
        g_spc_skip_count++;
#endif
        clocks -= skipped;
        continue;
      }
    }
#endif
#if SNESRECOMP_SPC_DBT
    /* A translated block: it runs to its end or an exit, handling the sample
     * edges inside it itself, but never past a queued CPU write or the end
     * of the run. */
    if (!apu->cpuCyclesLeft && !apu->spc->stopped && apu_native_dbtWants(apu->spc->pc, at_target)) {
      uint32_t limit = clocks;
      if (apu->portQHead != apu->portQTail) {
        const ApuPortWrite *write =
            &apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)];
        const uint64_t distance = write->target_cycle - apu->portClock;
        if (limit > distance) limit = (uint32_t)distance;
      }
      const uint16_t bpc = apu->spc->pc;
      const uint32_t c0 = apu->cycles;
#ifdef SNESRECOMP_SPC_PC_PROFILE
      extern uint32_t g_spc_dbt_stats[8];
      const uint32_t nofit0 = g_spc_dbt_stats[5];
#endif
      const uint32_t ran = spc_dbt_run(apu, limit);
#ifdef SNESRECOMP_SPC_PC_PROFILE
      why_tried = ran ? (g_spc_dbt_exit_o ? 5 : -1) :
                  g_spc_dbt_stats[5] != nofit0 ? 2 : bpc < 0x200 || bpc >= 0xff00 ? 4 :
                  (g_spc_dbt_map[bpc >> 8] && g_spc_dbt_map[bpc >> 8][bpc & 255] == (void *)1) ? 0 : 3;
#endif
      at_target = g_spc_dbt_exit_o == 0;   /* left at a block boundary */
      if (ran) {
        apu->cycles = c0 + ran;
        apu->portClock += ran;
        clocks -= ran;
#if SNESRECOMP_SPC_WAIT_SKIP
        { /* (or it stopped before a wait loop the skip handled before) */
          const uint16_t npc = apu->spc->pc;
          wait_check = npc <= bpc || (g_spc_dbt_wait[npc >> 3] & (1u << (npc & 7)));
        }
#endif
        continue;
      }
      apu->cycles = c0;
    }
#endif
    if (!apu->cpuCyclesLeft) {
#if SNESRECOMP_SPC_DIAGNOSTICS
      g_spc_pc_histogram[apu->spc->pc]++;
      if (apu->spc->pc > g_spc_pc_max_seen)
        g_spc_pc_max_seen = apu->spc->pc;
#endif
      const uint16_t ppc = apu->spc->pc;
      SPC_OPS_NOTE();
      apu->cpuCyclesLeft = spc_runOpcode(apu->spc);
#if SNESRECOMP_SPC_WAIT_SKIP
      wait_check = apu->spc->pc < ppc;
#endif
#if SNESRECOMP_SPC_DBT
      /* (or translated code left ppc to the interpreter: it goes on after it) */
      at_target = apu_native_dbtTransfer(ppc, apu->spc->pc) || g_spc_dbt_bailed;
      g_spc_dbt_bailed = false;
#endif
#ifdef SNESRECOMP_SPC_PC_PROFILE
      g_spc_pc_cycles[ppc] += apu->cpuCyclesLeft;
      g_spc_run_cycles += apu->cpuCyclesLeft;
#if SNESRECOMP_SPC_DBT
      SPC_WHY(ppc, why_tried >= 0 ? why_tried : apu_native_why(ppc), apu->cpuCyclesLeft);
      why_tried = -1;
#endif
#endif
    }
    unsigned sample_phase = apu->cycles & 31u;
#if SNESRECOMP_APU_DEFER_DSP
    if (!sample_phase) apu_dspEdge(apu);
#else
    if (!sample_phase) { APU_NATIVE_DSP_CYCLE(apu->dsp); APU_FE_EDGE(apu); }
#endif
    /* The window to the next event: the next sample edge, the next queued
     * CPU port write, or the end of the run. Inside it nothing but the SPC
     * itself happens, so the instructions that start in it run back to back
     * here, each with apu->cycles at its own start, as the loop above would
     * run them one iteration at a time. */
    uint32_t win = 32u - sample_phase;
    if (win > clocks) win = clocks;
    if (apu->portQHead != apu->portQTail) {
      const ApuPortWrite *write =
          &apu->portQueue[apu->portQHead & (APU_PORT_QUEUE_LEN - 1u)];
      uint64_t distance = write->target_cycle - apu->portClock;
      if (win > distance) win = (uint32_t)distance;
    }
    uint32_t left = apu->cpuCyclesLeft;
    uint32_t used = left < win ? left : win;
    left -= used;
#if !SNESRECOMP_SPC_DIAGNOSTICS
    if (!left && used < win) {
      const uint32_t c0 = apu->cycles;
      Spc *const spc = apu->spc;
      do {
#if SNESRECOMP_SPC_WAIT_SKIP
        /* A possible wait loop: back to the loop above, which looks for a
         * skip (or runs the instruction). */
        if (wait_check && apu_native_waitCandidate(apu)) break;
#endif
#if SNESRECOMP_SPC_DBT
        if (apu_native_dbtWants(spc->pc, at_target)) break;   /* a translated block, or one to try */
#endif
        apu->cycles = c0 + used;
        const uint16_t ppc = spc->pc;
        SPC_OPS_NOTE();
        left = (uint32_t)spc_runOpcode(spc);
#if SNESRECOMP_SPC_WAIT_SKIP
        wait_check = spc->pc < ppc;
#endif
#if SNESRECOMP_SPC_DBT
        at_target = apu_native_dbtTransfer(ppc, spc->pc);
#endif
#ifdef SNESRECOMP_SPC_PC_PROFILE
        g_spc_pc_cycles[ppc] += left;
        g_spc_run_cycles += left;
#if SNESRECOMP_SPC_DBT
        SPC_WHY(ppc, apu_native_why(ppc), left);
#endif
#else
        (void)ppc;
#endif
        const uint32_t room = win - used;
        const uint32_t step = left < room ? left : room;
        left -= step;
        used += step;
      } while (!left && used < win);
      apu->cycles = c0;
    }
#endif
    apu->cpuCyclesLeft = (uint8_t)left;
    apu->cycles += used;
    apu->portClock += used;
    clocks -= used;
  }
  apu_native_timers_sync(apu);
}
