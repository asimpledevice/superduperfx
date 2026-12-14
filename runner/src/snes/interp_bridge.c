/*
 * interp_bridge.c — interp816 <-> AOT bridge. See interp_bridge.h and
 * docs/MULTI_TIER.md.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../time_cats.h"
#include "interp_bridge.h"
#include "../blue_thread.h"
#include "cpu_fast_map.h"
#include "cpu_plain_rom_read.h"
#include "interp816.h"
#include "tier2_capture.h"
#include "snes.h"   /* Snes, apuCatchupCycles, snes_catchupApu */
#include "apu.h"
#include "superfx.h"
#include "cx4.h"
#include "sa1.h"
#include "sdd1.h"
#include "debug_server.h"
#include "common_rtl.h"
#include "common_cpu_infra.h"  /* cpu_take_tailcall_return_context — swallow a stale
                                * tail-armed context on the LLE yield unwind */
#include "ppu_dma_trace.h"      /* ppudma_note_interrupt — per-frame tally */

/* Guest-time-anchored APU (Rockman X JP gate #3 / audio pacing): the interp
 * tier advances the SPC per interpreted opcode by guest master cycles, exactly
 * like the faithful reference (cosim/ref_driver.c). Cold-boot handshakes that
 * poll an APU port ($2140 == $AABB) can only complete once the SPC has actually
 * run; the recomp's compiled steady-state paces the SPC on APU-port touches +
 * the wall-clock audio thread, but interpreted boot code hits neither before the
 * poll, so the SPC stayed frozen (co-sim: A outPorts=0000 vs B outPorts=AABB).
 * Scoped to the interp tier — the compiled path never enters here. */
extern Snes *g_snes;
extern uint64_t g_apu_last_sync_master;   /* common_rtl.c — keep synced so a bounce's accurate-mode delta excludes interp opcodes */
extern int g_interp_apu_driving;          /* common_rtl.c — suppresses the per-touch synthetic catch-up while set */
void RtlApuLock(void);                    /* real mutex in the windowed runner (audio thread also cycles the SPC); no-op in headless/cosim */
void RtlApuUnlock(void);

/* Batched guest-time APU advance. v1 advanced the SPC per interpreted opcode:
 * RtlApuLock + snes_catchupApu once per opcode. In the windowed build that
 * mutex is contended by the audio thread's bulk SPC bursts, and the per-opcode
 * acquire/catchup collapsed interp-heavy frames ~250x (USA rich-cfg LLE live:
 * 0.25 fps vs 63 fps with audio off — the "chug"). Batch instead: accumulate
 * master cycles locally and convert at (a) any APU-port bus access — BEFORE
 * the access, so every port read/write still sees the SPC exactly as current
 * as the per-opcode scheme gave it, (b) every ~4096 master cycles (~190 SPC
 * cycles, well under one output sample quantum), (c) every bridge exit and
 * AOT bounce. Game-thread only (like the interp itself); nesting shares the
 * accumulator safely because flushing early is always correct. */
static uint64_t s_apu_pending_master = 0;
/* Master-cycle threshold below which the pre-AOT-bounce flush is skipped (see
 * the bounce site). 4096 (~1 output sample of SPC time) matches the periodic
 * batch-flush threshold. Env override SNESRECOMP_LLE_APU_FLUSH_THRESH is a
 * diagnostic lever: 0 restores the old flush-EVERY-bounce behavior. Cached
 * once. */
/* Build options for the bridge's SPC catch-up (both off/unchanged by default):
 * SNESRECOMP_LLE_APU_GUEST_TARGET=1 catches up to guest time only (see
 * bridge_apu_flush); SNESRECOMP_LLE_APU_PROGRESS_FLUSH=0 then drops the
 * catch-up at every progress checkpoint once the frame timeline runs, so
 * the SPC runs in fewer, longer batches. Port accesses, the threshold,
 * bridge exits and frame boundaries still catch it up. */
#ifndef SNESRECOMP_LLE_APU_GUEST_TARGET
#define SNESRECOMP_LLE_APU_GUEST_TARGET 0
#endif
#ifndef SNESRECOMP_LLE_APU_PROGRESS_FLUSH
#define SNESRECOMP_LLE_APU_PROGRESS_FLUSH 1
#endif
/* 1: an interrupt handler that has a compiled body is entered compiled (see
 * _interp_run_core); 0: its own instructions are interpreted, the reference. */
#ifndef SNESRECOMP_INTERRUPT_AOT_ENTRY
#define SNESRECOMP_INTERRUPT_AOT_ENTRY 0
#endif
/* 1: the interpreter's call records (tail_frames) survive helpers that pull
 * their own return address and compiled bodies that hand control back, so a
 * jump to a compiled routine still runs it compiled; 0: the reference. */
#ifndef SNESRECOMP_TAIL_FRAMES_KEEP
#define SNESRECOMP_TAIL_FRAMES_KEEP 0
#endif
/* 1: the stable-wait detector counts a repeat from the matching visit that
 * has counted furthest (see the detector); 0: from the oldest in its ring. */
#ifndef SNESRECOMP_QUIESCENT_BEST_MATCH
#define SNESRECOMP_QUIESCENT_BEST_MATCH 0
#endif
/* 1: a stable wait the detector finds is replayed to the next event at its
 * measured cost (bridge_wait_replay), leaving where spinning would have;
 * 0: the detector yields and the scheduler parks the CPU, which takes the
 * event at the loop head whatever instruction spinning would have reached. */
#ifndef SNESRECOMP_WAIT_REPLAY
#define SNESRECOMP_WAIT_REPLAY 0
#endif
/* 1 (needs SNESRECOMP_WAIT_REPLAY): a loop that polls a sound port
 * ($2140-$217F) and otherwise only reads RAM and ROM is replayed like a
 * stable wait while the port keeps its value. One lap is stepped and
 * recorded; then, a lap at a time, each step's cost is applied as the
 * replay does, and at the step that read the port the SPC is caught up to
 * that instant and the port looked at: unchanged, the lap goes on; changed,
 * the replay leaves before that step, which then runs as usual. The SPC is
 * caught up at exactly the instants the stepped reads would catch it up
 * (the clock of the reading instruction's start), to a target that depends
 * on guest time alone (SNESRECOMP_LLE_APU_GUEST_TARGET), so it does what it
 * would have done; what is not done is the 65816's side of each poll.
 * 0: every poll is stepped (the reference). */
#ifndef SNESRECOMP_PORT_POLL_REPLAY
#define SNESRECOMP_PORT_POLL_REPLAY 0
#endif
#if SNESRECOMP_PORT_POLL_REPLAY && !SNESRECOMP_WAIT_REPLAY
#error SNESRECOMP_PORT_POLL_REPLAY needs SNESRECOMP_WAIT_REPLAY
#endif
#if SNESRECOMP_PORT_POLL_REPLAY
/* Sound-port reads through the bridge: how many, and how many times each of
 * the read epochs was bumped for one (a lap's other reads are what is left
 * of an epoch's move); the ports the step being interpreted has read and
 * what they returned. */
static uint64_t s_port_reads, s_port_cont, s_port_vol;
static uint8_t s_step_port_mask, s_step_port_val[4];
/* Loop heads where a port poll has been replayed: arrivals there go to the
 * big loop at once (bridge_lean_back_ok), which records a lap right away. */
static uint32_t s_port_heads[8];
static unsigned s_port_head_next;
static uint32_t s_port_head_mask;   /* a bit a head, by its low five bits (never cleared: heads only replace heads) */
/* Learning one: the lean loop notes where the run stands after a step that
 * read a port (a translated block leaves at once after such a step); the
 * third time in a row at the same pc it hands the run to the big loop to
 * try a lap from there (s_port_try_pc). A pc whose lap did not close is not
 * tried again for a while (s_port_bad). */
static uint32_t s_port_try_pc, s_port_cand_pc, s_port_bad[4];
static uint8_t s_port_cand_n, s_port_bad_next;
static int bridge_port_poll_at(uint32_t pc) {
    for (unsigned i = 0; i < 8; i++) if (s_port_heads[i] == pc) return 1;
    if (pc != s_port_cand_pc) { s_port_cand_pc = pc; s_port_cand_n = 1; return 0; }
    if (++s_port_cand_n < 3) return 0;
    s_port_cand_n = 0;
    for (unsigned i = 0; i < 4; i++) if (s_port_bad[i] == pc) return 0;
    s_port_try_pc = pc;
    return 1;
}
static void bridge_port_poll_failed(uint32_t pc) {
    for (unsigned i = 0; i < 8; i++) if (s_port_heads[i] == pc) return;   /* (it has closed before) */
    s_port_bad[s_port_bad_next++ & 3u] = pc;
}
uint32_t g_port_replay_stat[5];   /* laps recorded, of them replayed, steps replayed, left for a changed port, left otherwise */
#endif
/* 1: straight-line instructions after an interpreted step run in a small
 * loop with the same per-step effects (see the burst in _interp_run_core);
 * 0: every instruction goes round the full loop. */
/* SNESRECOMP_INTERP_REGS=1: the main CPU's interpreter core keeps A, X, Y,
 * S, D, DB, PB and the flags in the reserved FPU registers (interp816_main.c)
 * and so does this file: BIN_R/BIN_W (on `in`) and BINP_R/BINP_W (on a
 * pointer to it) are every access to them here. */
#ifndef SNESRECOMP_INTERP_REGS
#define SNESRECOMP_INTERP_REGS 0
#endif
#if SNESRECOMP_INTERP_REGS
#include "interp816_regs.h"
int interp816m_runOpcode(Interp816 *cpu);
#define interp816_runOpcode interp816m_runOpcode
#define BIN_R(f) I816_R(f)
#define BIN_W(f, v) I816_W(f, v)
#define BINP_R(f) I816_R(f)
#define BINP_W(f, v) I816_W(f, v)
#else
#define BIN_R(f) (in.f)
#define BIN_W(f, v) (in.f = (v))
#define BINP_R(f) (in->f)
#define BINP_W(f, v) (in->f = (v))
#endif
#ifndef SNESRECOMP_INTERP_BURST
#define SNESRECOMP_INTERP_BURST 0
#endif
/* 0: the detector never yields a stable wait; the loop is interpreted to the
 * deadline or the IRQ. Slow, and the reference the two above are checked
 * against. */
#ifndef SNESRECOMP_PORT_REPLAY_KEEP_EVENT   /* (see bridge_wait_replay; 0 is the reference) */
#define SNESRECOMP_PORT_REPLAY_KEEP_EVENT 0
#endif
#ifndef SNESRECOMP_QUIESCENT_YIELD
#define SNESRECOMP_QUIESCENT_YIELD 1
#endif
/* Guest time exists for the SPC: the frame timeline runs and the APU's port
 * clock is anchored to it. Before that (boot), catch-up is relative. */
SDFX_HOT_INLINE bool bridge_apu_guest_time_ready(void) {
#if SNESRECOMP_HLE_DRAFT
    return rtl_apu_frame_timeline_active();   /* (the SPC700 is not on the 65816's clock: bridge_apu_flush) */
#endif
    return rtl_apu_frame_timeline_active() && g_snes && g_snes->apu &&
           g_snes->apu->portTimeValid;
}
/* The periodic SPC catch-up while interpreting. Every excursion into the SPC
 * core evicts the interpreter's code and data from the 16 KB caches, and at
 * the base threshold (1024 master clocks) that is every 30-40 instructions.
 * With guest time the catch-up runs to an absolute target, so how often it
 * happens does not change where the SPC stands at any port access, IRQ or
 * frame end (each of those catches it up by itself); only the relative
 * catch-up before guest time is established needs the short interval (its
 * cap, snes_catchupApu). SNESRECOMP_LLE_APU_FLUSH_READY is the interval once
 * guest time is ready; 0 keeps the base threshold throughout. */
#ifndef SNESRECOMP_LLE_APU_FLUSH_READY
#define SNESRECOMP_LLE_APU_FLUSH_READY 0
#endif
#if SNESRECOMP_LLE_APU_FLUSH_READY
#define BRIDGE_APU_FLUSH_DUE(thresh) \
    (s_apu_pending_master >= (thresh) && \
     (s_apu_pending_master >= (uint64_t)(SNESRECOMP_LLE_APU_FLUSH_READY) || !bridge_apu_guest_time_ready()))
#else
#define BRIDGE_APU_FLUSH_DUE(thresh) (s_apu_pending_master >= (thresh))
#endif
static uint64_t bridge_bounce_flush_thresh(void) {
    static int64_t s_t = -1;
    if (s_t < 0) {
        const char *e = getenv("SNESRECOMP_LLE_APU_FLUSH_THRESH");
        s_t = (e && e[0]) ? (int64_t)strtoll(e, NULL, 0) : 1024;
        if (s_t < 0) s_t = 0;
    }
    return (uint64_t)s_t;
}
#ifdef SNESRECOMP_INTERP_PROFILE
#include <time.h>
uint64_t apu_prof_calls = 0;
double apu_prof_ms = 0.0;
uint64_t bridgeq_prof_calls = 0;
double bridgeq_prof_ms = 0.0;
#endif
/* SNESRECOMP_HLE_DRAFT=1 (docs/n64/HLE_DRAFT.md): the CPU's work costs no
 * clock. Device time (the beam) moves only when the frame driver moves it,
 * when a parked game is taken to its deadline, and a little each time the
 * game looks at a timed register -- so a loop waiting on one always ends.
 * The SPC700 is not on this clock at all. 0 is the exact reference. */
#ifndef SNESRECOMP_HLE_DRAFT
#define SNESRECOMP_HLE_DRAFT 0
#endif
/* The one place the draft's 65816 does cost clock: inside a line interrupt's
 * handler (g_hle_draft_handler_time, set by the frame driver around it). A
 * handler may reach the line it wants by spending instructions, not by
 * polling; its writes must be filed under the line it got to. Its
 * instructions are then interpreted, with their clocks: translated code
 * keeps no time in the draft. -DSNESRECOMP_HLE_DRAFT_HANDLER_TIME=0: off. */
#ifndef SNESRECOMP_HLE_DRAFT_HANDLER_TIME
#define SNESRECOMP_HLE_DRAFT_HANDLER_TIME 1
#endif
int g_hle_draft_handler_time;
uint32_t g_hle_draft_handler_steps;   /* (statistics) instructions run with their clocks */
#define BRIDGE_DRAFT_FREE() (SNESRECOMP_HLE_DRAFT && !(SNESRECOMP_HLE_DRAFT_HANDLER_TIME && g_hle_draft_handler_time))
#define BRIDGE_CPU_CLOCKS(x_) (BRIDGE_DRAFT_FREE() ? (uint64_t)0 : (uint64_t)(x_))
#ifndef SNESRECOMP_HLE_DRAFT_HEDGE
#define SNESRECOMP_HLE_DRAFT_HEDGE 1   /* a read of $4212 lands on the next change of its bits (0: a tenth of a line, as the others) */
#endif
enum { kDraftPollClocks = 136 };   /* a tenth of a line, shorter than an H-blank */
uint32_t g_hle_draft_polls;        /* (statistics) timed-register reads that moved device time */
static inline void bridge_draft_advance(uint64_t clocks) {
    g_master_cycles += clocks;
    g_refresh_charged_upto = g_master_cycles;
    g_coprocessor_master_cycles = g_master_cycles;
}
enum { kDraftTimeSpin = 16 };
static void bridge_draft_sound_wait(void);
static inline void bridge_draft_poll(uint32_t adr) {
    if (!SNESRECOMP_HLE_DRAFT) return;
    const uint32_t a = adr & 0xFFFFu;
    if (a == 0x4212u && SNESRECOMP_HLE_DRAFT_HEDGE) {
        /* HVBJOY: its bits change where a line begins (H-blank off, and
         * V-blank and the pad read by the line) and where H-blank begins.
         * The read lands just past the next of those, so a loop waiting on
         * any of its bits makes two reads a line and not ten. */
        /* The first look is answered where the beam stands; it is the look
         * after one that moves it. (Moving first cost a line: a handler
         * that asks "out of H-blank?" while it is, was taken into H-blank
         * and had to wait for the next line.) */
        static uint64_t s_looked_at = ~(uint64_t)0;
        if (s_looked_at == g_master_cycles) {
            const uint32_t h = (uint32_t)((g_snes->hPos + (g_master_cycles - g_snes->beamMasterLast)) % 1364u);
            const uint32_t to = (h < 1024u ? 1024u - h : 1364u - h) + 4u;
            bridge_draft_advance(to); g_hle_draft_polls++;
        }
        s_looked_at = g_master_cycles;
    } else if (a == 0x4210u || a == 0x4211u || a == 0x4212u || a == 0x2137u || a == 0x213Cu || a == 0x213Du || a == 0x213Fu) {
        bridge_draft_advance(kDraftPollClocks); g_hle_draft_polls++;
    } else if (a >= 0x2140u && a <= 0x217Fu) {
        /* A sound port, and the reads before found the SPC700 waiting for
         * time with the frame's share of it used (common_rtl.c). A run of
         * those is the game waiting on the sound chip: parked, as on a
         * vblank wait, and the frame ends. */
        extern uint32_t g_hle_draft_timeblocked;
        if (g_hle_draft_timeblocked >= kDraftTimeSpin) { g_hle_draft_timeblocked = 0; bridge_draft_sound_wait(); }
    }
}
static void bridge_apu_flush(CpuState *cpu) {
#if SNESRECOMP_HLE_DRAFT
    /* The HLE draft: the 65816's clock does not move the SPC700. It runs at
     * port accesses and at the frame's end (common_rtl.c). */
    (void)cpu; s_apu_pending_master = 0; return;
#endif
    /* SNESRECOMP_INTERP_NOAPU=1: skip the bridge's APU catch-up entirely.
     * Bisection aid for hosts that drive the SPC themselves -- if a run that
     * hangs inside a single interpreted step completes with this set, the APU
     * path is the hang and the two sides are both trying to own the clock. */
    { static int noapu = -1;
      if (noapu < 0) noapu = getenv("SNESRECOMP_INTERP_NOAPU") ? 1 : 0;
      if (noapu) { s_apu_pending_master = 0; return; } }
    if (!s_apu_pending_master) return;
#ifdef N64_APU_PORTSTAT
    { extern uint32_t g_apu_portstat[6]; g_apu_portstat[3]++; g_apu_portstat[4] += (uint32_t)s_apu_pending_master; }
#endif
#ifdef SNESRECOMP_INTERP_PROFILE
    { extern uint64_t apu_prof_calls; extern double apu_prof_ms;
      apu_prof_calls++; }
    clock_t _t0 = clock();
#endif
    if (interp_bridge_use_absolute_apu_timeline(
            rtl_apu_frame_timeline_active(),
            g_snes && cart_has_sa1(g_snes->cart),
            rtl_apu_extended_frame_timing() &&
            g_snes && g_snes->apu && g_snes->apu->portTimeValid)) {
        /* Skip snes_catchupApu (legacy relative catch-up) to avoid
         * double-counting with the absolute guest-clock sync below.
         * But we MUST still call rtl_sync_apu_to_cpu_locked() to advance
         * the SPC to the current guest time — otherwise port writes queued
         * by RtlApuWrite are never drained and the SPC never processes them.
         * Star Ocean's name-entry music transfer writes data to $2140-$2143
         * and polls for a response; without this sync the SPC is frozen. */
        RtlApuLock();
        g_apu_last_sync_master = g_master_cycles;
        rtl_sync_apu_to_cpu_locked();
        RtlApuUnlock();
        s_apu_pending_master = 0;
        return;
    }
#if SNESRECOMP_LLE_APU_GUEST_TARGET
    /* Build option: catch up to a target that depends only on guest time
     * (no relative delta stacked on the absolute sync), so how often the
     * bridge flushes no longer changes what the SPC does. */
    { static bool s_was_ready;
      if (bridge_apu_guest_time_ready()) {
        RtlApuLock();
        g_apu_last_sync_master = g_master_cycles;
        rtl_sync_apu_to_cpu_locked();
        RtlApuUnlock();
        s_apu_pending_master = 0;
        s_was_ready = true;
        return;
      }
      /* Guest time was lost since the last catch-up (an APU reset): time
       * owed from before it is not relative time; drop it, so the SPC's
       * position at the re-anchor does not depend on when that was. */
      if (s_was_ready) { s_was_ready = false; s_apu_pending_master = 0; return; } }
#endif
    RtlApuLock();
    g_snes->apuCatchupCycles += (int64_t)s_apu_pending_master * SNES_APU_CATCHUP_PER_GUEST_MASTER;
    g_apu_last_sync_master = g_master_cycles;
    snes_catchupApu(g_snes);
    /* After the relative catch-up, resync the SPC to the absolute guest clock.
     * snes_catchupApu advances portClock proportionally to master cycles, but
     * when the bridge runs the CPU faster than real-time (interpreted mode),
     * portClock can overshoot the guest-time target computed by
     * apu_runToGuestCycle.  Calling rtl_sync_apu_to_cpu_locked re-anchors the
     * SPC to the correct absolute position so port writes scheduled by the
     * CPU are visible when the CPU reads them back. */
    rtl_sync_apu_to_cpu_locked();
    RtlApuUnlock();
    s_apu_pending_master = 0;
#ifdef SNESRECOMP_INTERP_PROFILE
    { extern uint64_t apu_prof_calls; extern double apu_prof_ms;
      apu_prof_ms += 1000.0 * ((double)(clock() - _t0)) / CLOCKS_PER_SEC; }
#endif
}

/* Frame boundaries and SPC uploads (common_rtl.c): with
 * SNESRECOMP_LLE_APU_GUEST_TARGET, catch up SPC time the bridge still owes,
 * so the SPC's position there depends only on guest time, not on how often
 * the bridge flushed. */
void interp_bridge_flush_apu_pending(void) {
#if SNESRECOMP_HLE_DRAFT
    s_apu_pending_master = 0; return;
#endif
#if SNESRECOMP_LLE_APU_GUEST_TARGET
    if (bridge_apu_guest_time_ready()) {
        /* Also when nothing is pending: compiled code may have run since the
         * last catch-up, and the SPC must stand at guest time here. */
        RtlApuLock();
        g_apu_last_sync_master = g_master_cycles;
        rtl_sync_apu_to_cpu_locked();
        RtlApuUnlock();
        s_apu_pending_master = 0;
    } else if (s_apu_pending_master) {
        bridge_apu_flush(&g_cpu);
    }
#endif
}
static int bridge_is_apu_port(uint32_t adr) {
    uint16_t a = (uint16_t)(adr & 0xFFFF);
    if (a < 0x2140 || a > 0x217F) return 0;
    uint8_t bank = (uint8_t)((adr >> 16) & 0xFF);
    return bank <= 0x3F || (bank >= 0x80 && bank <= 0xBF);
}

static int bridge_apu_port_diag_enabled(void) {
    static int enabled = -1;
    if (enabled < 0)
        enabled = getenv("SNESRECOMP_APU_PORT_DIAG") != NULL;
    return enabled;
}

/* ── memory bus shim ───────────────────────────────────────────────────────
 * The interpreter's `mem` is the CpuState*; route every access through the
 * same AOT HLE bus the compiled code uses, so the interpreter sees identical
 * WRAM / MMIO / SRAM / ROM. One memory map, zero divergence. */
uint64_t g_interp_bridge_write_epoch;
static uint64_t s_interp_continuous_read_epoch;
/* Like s_interp_continuous_read_epoch, except that a declared poll's reads
 * leave it alone. Only the idle-poll replay keys on it; the
 * quiescent detector keeps the full epoch, so declaring a poll never changes
 * what that detector decides. */
static uint64_t s_interp_idle_live_epoch;
static uint64_t s_interp_dynamic_progress_epoch;
/* Bumped by every read whose value can change while the CPU only reads: MMIO,
 * coprocessor windows, cartridge RAM a coprocessor shares, open bus. A read of
 * WRAM or ROM leaves it alone -- those change only through a CPU write, an
 * interrupt handler, or DMA. The stable-poll detector keys on it. */
static uint64_t s_interp_volatile_read_epoch;
static uint64_t s_interp_bus_master;
static unsigned s_interp_bus_cycles;
static int s_interp_bus_timing_active;
typedef struct BridgeDynamicValue { uint32_t address; uint8_t value, valid; } BridgeDynamicValue;
static BridgeDynamicValue s_bridge_dynamic_values[64];

void interp_bridge_reset_dynamic_cache(void) {
    memset(s_bridge_dynamic_values, 0, sizeof(s_bridge_dynamic_values));
    s_interp_continuous_read_epoch = 0;
    s_interp_idle_live_epoch = 0;
    s_interp_dynamic_progress_epoch = 0;
    s_interp_volatile_read_epoch = 0;
    g_interp_bridge_write_epoch = 0;
}

/* Match Recompiler/snes_cycles.py::region_speed. During an interpreted
 * instruction the callbacks see every real bus transfer (opcode/operand
 * fetches, data, stack and vectors), so charging those addresses directly and
 * the remaining internal cycles at 6 master clocks is both more faithful and
 * less tier-divergent than the old blanket `cpu_cycles * 8` estimate. */
static unsigned bridge_region_speed(uint32_t adr) {
    /* Single C implementation shared with the AOT paced accessors
     * (cpu_state.c cpu_region_speed) so both tiers price transfers
     * identically. */
    return (unsigned)cpu_region_speed_inline(adr);
}

/* Index of the lowest set bit; v must be non-zero. */
static inline unsigned bridge_ctz64(uint64_t v) {
    return (unsigned)__builtin_ctzll(v);
}

static void bridge_timing_bus(uint32_t adr) {
    if (!s_interp_bus_timing_active) return;
    s_interp_bus_cycles++;
    s_interp_bus_master+=bridge_region_speed(adr);
}

/* interp_bridge_set_idle_poll: the opcodes declared as a pure interrupt
 * wait's poll, and whether the one executing now is one of them. Host
 * configuration, not guest state: it lasts until cleared and is not saved. */
enum { kInterpIdlePollSlots = 8 };
static uint32_t s_idle_poll_pcs[kInterpIdlePollSlots];
static int s_idle_poll_count;
static int s_idle_poll_now;

bool interp_bridge_set_idle_poll(uint32_t pc24) {
    const uint32_t key = pc24 & 0x7FFFFFu;
    for (int i = 0; i < s_idle_poll_count; i++)
        if (s_idle_poll_pcs[i] == key) return true;
    if (s_idle_poll_count >= kInterpIdlePollSlots) return false;
    s_idle_poll_pcs[s_idle_poll_count++] = key;
    return true;
}

void interp_bridge_clear_idle_polls(void) {
    s_idle_poll_count = 0;
    s_idle_poll_now = 0;
}

static int bridge_is_idle_poll(uint32_t pc24) {
    const uint32_t key = pc24 & 0x7FFFFFu;
    for (int i = 0; i < s_idle_poll_count; i++)
        if (s_idle_poll_pcs[i] == key) return 1;
    return 0;
}

/* Can a stable cycle of `period` steps be replayed to the master deadline
 * without skipping an event the interpreted run would meet? Under a deadline
 * the bridge samples one kind of event between instructions: an IRQ. The
 * replay syncs the beam only at APU flushes and at the end, so no IRQ may be
 * able to fire: either I is set (stable across the cycle), or no H/V timer
 * is armed. Coprocessors that run their own programs and assert IRQ are not
 * replayed at all, and neither is a frame whose HDMA writes the WRAM data
 * port: that is the one device that can change the polled byte without the
 * CPU, and interpreted, the poll would see it. */
static int bridge_idle_replay_allowed(const Interp816 *in, long period) {
    if (period <= 0 || period > 32 || !g_snes)
        return 0;
    if (!BINP_R(i) && (g_snes->hIrqEnabled || g_snes->vIrqEnabled)) return 0;
    if (g_snes->cart && (g_snes->cart->superfx || g_snes->cart->cx4 ||
                         g_snes->cart->sa1))
        return 0;
    if (g_snes->dma) {
        for (int c = 0; c < 8; c++) {
            const DmaChannel *ch = &g_snes->dma->channel[c];
            if (ch->hdmaActive && !ch->terminated &&
                ch->bAdr >= 0x7D && ch->bAdr <= 0x83)
                return 0;
        }
    }
    return 1;
}

static int bridge_continuous_read(uint32_t adr) {
    uint8_t bank=(uint8_t)(adr>>16); uint16_t a=(uint16_t)adr;
    if (!(bank<=0x3f || (bank>=0x80 && bank<=0xbf))) {
        /* Banks $C0-$FF in S-DD1 carts: the MMC window returns data that
         * changes as the decompression engine advances its source pointer.
         * Marking these as dynamic prevents the quiescent detector from
         * mistaking the S-DD1 decompression inner loop for a stable spin. */
        if (g_snes && g_snes->cart && g_snes->cart->type == CART_SDD1)
            return 1;
        return 0;
    }
    /* Devices in these windows advance from CPU/master time or from the read
     * protocol itself. Repeating CPU registers around such a read is not a
     * quiescent interrupt wait: keep executing so the device can answer. */
    /* Zero-page and direct-page reads are used by S-DD1 decompression
     * loops and other game logic that must not be mistaken for quiescent
     * polling.  Mark them dynamic so the epoch advances. */
    if (a < 0x2000) return 1;
    if (a>=0x2134 && a<0x2180) return 1;       /* PPU counters + APU ports */
    if (a>=0x3000 && a<0x3300) return 1;       /* GSU registers/cache */
    if (a==0x4016 || a==0x4017 || a==0x4212) return 1;
    return 0;
}

/* Can the byte at `adr` change while the CPU does nothing but read? WRAM
 * (banks $7E/$7F and the low-8K mirror) and ROM cannot: only a CPU write, an
 * interrupt handler or DMA moves them. Everything else -- MMIO, expansion,
 * cartridge RAM (which SA-1 / Super FX share), coprocessor windows, the S-DD1
 * decompression window -- is volatile. */
static int bridge_read_is_stable(uint32_t adr) {
    const uint8_t bank = (uint8_t)(adr >> 16);
    const uint16_t a = (uint16_t)adr;
    if (bank == 0x7E || bank == 0x7F) return 1;
    const int system = bank < 0x40 || (bank >= 0x80 && bank < 0xC0);
    if (system && a < 0x2000) return 1;
    if (system && a < 0x8000) return 0;
    if (!g_snes || !g_snes->cart) return 0;
    if (g_snes->cart->type == CART_SDD1 && bank >= 0xC0) return 0;
    return cart_getRomPtr(g_snes->cart, bank, a) != NULL;
}

#ifndef SNESRECOMP_INTERP_FUSED_ROM_READ
#define SNESRECOMP_INTERP_FUSED_ROM_READ 0
#endif

/* SNESRECOMP_LAZY_BEAM=1: walk the beam only when the guest clock reaches
 * the next beam event (snes_master_clocks_to_next_beam_event), before any bus
 * access that is not plain WRAM/ROM, and when the bridge returns. The beam is
 * then never observed stale, so results match the per-instruction walk. */
#ifndef SNESRECOMP_LAZY_BEAM
#define SNESRECOMP_LAZY_BEAM 0
#endif
/* SNESRECOMP_INTERP_EDGE_TRACE=0 drops the per-instruction diagnostic
 * history (recent-PC ring and control-flow edge ring). */
#ifndef SNESRECOMP_INTERP_EDGE_TRACE
#define SNESRECOMP_INTERP_EDGE_TRACE 1
#endif
#ifndef SNESRECOMP_WRAM_POLL_QUIESCENT
#define SNESRECOMP_WRAM_POLL_QUIESCENT 0
#endif
/* Absolute guest master clock of the next beam event, cached between steps.
 * Invalidated (0) whenever the bridge touches anything that can move or
 * reconfigure the beam: any non-WRAM/ROM access and every bridge entry. */
static uint64_t s_beam_next_event;
/* SNESRECOMP_INTERP_BURST=2 (the lean loop in _interp_run_core): the guest
 * master clock up to which a plain instruction needs nothing but its own
 * clock advance -- no beam event, refresh charge, deadline or SPC catch-up
 * falls due before it. 0 = not known; set to 0 with the beam's cached event,
 * i.e. by every access outside plain RAM and ROM and every bridge entry. */
#if SNESRECOMP_INTERP_BURST == 2
static uint64_t s_lean_event;
#define BRIDGE_LEAN_EVENT_RESET() (s_lean_event = 0)
/* SNESRECOMP_JIT_LAZY_REFRESH=1 (docs/n64/CPU_REDESIGN.md step 1b, the
 * first part): the refresh pause is not an event for translated code. The
 * pause is 40 clocks for every 1,364 clocks of CPU work, a function of the
 * work done and nothing else, so it need only be in the clock when the
 * clock is looked at: before a C bus function (jit816.inc's wrappers) and
 * when a block's run comes back to the lean loop. What a block counts down
 * to is then s_jit_event: the event's time less the pauses that fall before
 * it, i.e. the clock without them at which the true clock reaches the
 * event (bridge_jit_event_update) -- so the block still leaves after the
 * very instruction the reference would. The lean loop's own event
 * (s_lean_event, the true clock) no longer includes the next line; the
 * steps it interprets charge the pause as the big loop does, each step.
 * 0 is the reference: the next line is an event, 262 a frame. */
#ifndef SNESRECOMP_JIT_LAZY_REFRESH
#define SNESRECOMP_JIT_LAZY_REFRESH 1
#endif
static uint64_t s_jit_event;
/* SNESRECOMP_JIT_EVENT_MEMO=1: bridge_jit_event_update keeps the inputs it
 * last worked from (the lean loop's event, the clock, the refresh state) and
 * does nothing when they are the same -- s_jit_event is a function of them
 * alone. It runs at every block entry and after every C bus function, and in
 * the HLE draft the clock seldom moves between two of those. 0 is the
 * reference (worked out every time). */
#ifndef SNESRECOMP_JIT_EVENT_MEMO
#define SNESRECOMP_JIT_EVENT_MEMO 0
#endif
#if SNESRECOMP_JIT_EVENT_MEMO
static uint64_t s_jev_E = 1, s_jev_c, s_jev_upto;   /* (s_jev_E 1 and the clock 0: never a state seen) */
static uint64_t s_jev_ph;
#endif
/* s_jit_event's value for the lean loop's event E and the clock c (and the
 * refresh state): a function of these alone. */
static uint64_t bridge_jit_event_calc(const uint64_t E, const uint64_t c) {
    if (!SNESRECOMP_JIT_LAZY_REFRESH || !E || E <= c) return E;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 7   /* (a deliberate error, never in a real build: the pauses before the event forgotten) */
    return E;
#endif
    const uint64_t upto = g_refresh_charged_upto;
    if (!upto || c < upto) return 0;                               /* (the refresh state is not known: every step settles) */
    const uint64_t ph = g_refresh_phase + (c - upto);              /* the work since the last pause */
    if (ph >= 1364u) return c;                                     /* (a pause is owed now: back to the loop) */
    const uint64_t T = E - c, first = 1364u - ph;                  /* the true time to the event; the work to the next pause */
    uint64_t w;                                                    /* the least work after which the true clock is at the event */
    if (T <= first) w = T;
    else if (T <= first + 40u) w = first;                          /* (the pause itself takes the clock there) */
    else {
        const uint64_t t1 = T - first - 40u, lines = t1 / 1404u, rem = t1 - lines * 1404u;
        w = first + lines * 1364u + (rem <= 1364u ? rem : 1364u);
    }
    return c + w;
}
/* SNESRECOMP_JIT_EVENT_MEMO_CHECK (a check build): at each time the memo
 * answers, the value is worked out as well and a difference counted
 * (g_jit_event_memo_check: answers, differences; reported every 60 frames). */
#ifdef SNESRECOMP_JIT_EVENT_MEMO_CHECK
uint32_t g_jit_event_memo_check[2];
#endif
static void bridge_jit_event_update(void) {
    const uint64_t E = s_lean_event, c = g_master_cycles;
#if SNESRECOMP_JIT_EVENT_MEMO
    if ((E == s_jev_E && c == s_jev_c && g_refresh_charged_upto == s_jev_upto && g_refresh_phase == s_jev_ph)
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 22   /* (a deliberate error, never in a real build: only the clock matched, not the event or the refresh state) */
        || c == s_jev_c
#endif
        ) {
#ifdef SNESRECOMP_JIT_EVENT_MEMO_CHECK
        g_jit_event_memo_check[0]++;
        if (bridge_jit_event_calc(E, c) != s_jit_event) g_jit_event_memo_check[1]++;
#endif
        return;
    }
    s_jev_E = E; s_jev_c = c; s_jev_upto = g_refresh_charged_upto; s_jev_ph = g_refresh_phase;
#endif
    s_jit_event = bridge_jit_event_calc(E, c);
}
/* The pauses owed up to now, into the clock (where it is about to be looked at). */
static inline void bridge_jit_line_charge(void) {
    if (!SNESRECOMP_JIT_LAZY_REFRESH) return;
    snes_refresh_charge_inline(g_master_cycles);
    g_coprocessor_master_cycles = g_master_cycles;
}
#else
#define BRIDGE_LEAN_EVENT_RESET() ((void)0)
#endif
static inline void bridge_beam_catchup(const CpuState *cpu) {
#if SNESRECOMP_LAZY_BEAM
    s_beam_next_event = 0;
    BRIDGE_LEAN_EVENT_RESET();
    if (g_snes && g_master_cycles != g_snes->beamMasterLast)
        snes_sync_master_clock(g_snes, g_master_cycles);
#else
    (void)cpu;
#endif
}
/* SNESRECOMP_PORT_READ_NO_WALK=1: reads of the sound ports do not walk the
 * beam to now first (bridge_bus_read_slow_body, bridge_wait_replay); 0 is
 * the reference. bridge_beam_event_ahead: the beam's next event is known
 * and still to come, and no IRQ is latched -- nothing the walk would do
 * before it can be seen by anything but the beam's own registers. */
#ifndef SNESRECOMP_PORT_READ_NO_WALK
#define SNESRECOMP_PORT_READ_NO_WALK 0
#endif
static inline int bridge_beam_event_ahead(void) {
#if SNESRECOMP_LAZY_BEAM
    return g_snes && s_beam_next_event && !g_snes->inIrq && g_master_cycles < s_beam_next_event;
#else
    return 0;
#endif
}
SDFX_HOT_INLINE void bridge_beam_after_step(const CpuState *cpu) {
    if (!g_snes) return;
#if SNESRECOMP_LAZY_BEAM
    if (g_master_cycles < s_beam_next_event) return;
    snes_sync_master_clock(g_snes, g_master_cycles);
    s_beam_next_event = g_snes->beamMasterLast +
                        snes_master_clocks_to_next_beam_event(g_snes);
#else
    snes_sync_master_clock(g_snes, g_master_cycles);
#endif
}

/* The general path, out of line: the fast path below stays a small leaf
 * function, without the register saves this one needs. */
#ifdef N64_JIT_REPORT
static uint8_t s_jr_slow;   /* the current opcode made an access outside plain RAM/ROM */
#endif
static uint8_t bridge_bus_read_slow(CpuState *cpu, uint32_t adr) __attribute__((noinline));
static uint8_t bridge_bus_read(void *mem, uint32_t adr) {
    CpuState *cpu = (CpuState *)mem;
    bridge_timing_bus(adr);
#if SNESRECOMP_FAST_READ_MAP
    {
        uint8_t value;
        /* Plain WRAM / ROM page (cpu_fast_map.h). Same observable effects as
         * the general path below for these pages: stable (no volatile-epoch
         * bump), not an APU port, cpu_read8's bus note and open-bus latch, and
         * the continuous-read bookkeeping that the low-WRAM mirror in system
         * banks gets ($0000-$1FFF counts as continuous). */
        const uint8_t *page = cpu_fast_map_page(adr);
        if (page) {
            value = page[adr & 0x1FFFu];
            if (g_snes && g_snes->cart)
                g_snes->cart->cpuBusAddress = adr & 0xFFFFFFu;
            g_open_bus = value;
            /* SNESRECOMP_WRAM_POLL_QUIESCENT=1: a read of the low-WRAM mirror
             * is not "continuous". On the plain carts the fast map covers,
             * WRAM changes only through a CPU write (write epoch), an
             * interrupt handler, or DMA/HDMA (bridge_idle_replay_allowed and
             * the scheduler own those), so a loop that only reads WRAM and
             * repeats its whole state is a genuine wait for an interrupt --
             * e.g. "LDA $10 / BEQ -" waiting for the NMI handler -- and the
             * stable-wait detector may yield it to the scheduler. */
            if (!SNESRECOMP_WRAM_POLL_QUIESCENT &&
                g_cpu_fast_page_kind[(adr & 0xFFFFFFu) >> kCpuFastMapPageShift] ==
                kCpuFastMapWramLow) {
                s_interp_continuous_read_epoch++;
                if (!s_idle_poll_now) s_interp_idle_live_epoch++;
                BridgeDynamicValue *d=&s_bridge_dynamic_values[(adr^(adr>>8)^(adr>>16))&63];
                if (!d->valid || d->address!=adr || d->value!=value) {
                    d->valid=1; d->address=adr; d->value=value;
                    s_interp_dynamic_progress_epoch++;
                }
            }
            return value;
        }
    }
#endif
    return bridge_bus_read_slow(cpu, adr);
}

/* known: what the caller has already found the address to be. 0 nothing (the
 * general path); 1 a hardware register that is not a sound port; 2 a sound
 * port. With 1 or 2 the tests whose answers follow from that are not made
 * (SNESRECOMP_JIT_REG_DIRECT): a register is not ROM, is not stable, and is
 * read by cpu_read8's register branch. One body, so the two cannot drift. */
static inline __attribute__((always_inline)) uint8_t bridge_bus_read_slow_body(CpuState *cpu, uint32_t adr, const int known) {
#ifdef N64_JIT_REPORT
    s_jr_slow = 1;
#endif
    uint8_t value;
    int stable_rom = 0;
    const int is_port = known ? known == 2 : bridge_is_apu_port(adr);
    /* A sound port's read does not look at the beam, and the walk to now
     * passes no event while now is before the cached next one: with
     * SNESRECOMP_PORT_READ_NO_WALK the walk is left to whoever next needs
     * the beam (another register, or bridge_beam_after_step when the event
     * is due). The lean loop's own event time is still dropped, so a
     * translated block leaves after the read as before. */
    bridge_draft_poll(adr);
    if (SNESRECOMP_PORT_READ_NO_WALK && is_port && bridge_beam_event_ahead()) BRIDGE_LEAN_EVENT_RESET();
    else bridge_beam_catchup(cpu);
#if SNESRECOMP_INTERP_FUSED_ROM_READ
    if (!known)
    /* A ROM fetch used to decode the same mapping twice: once to establish
     * stable-poll eligibility, then again inside cpu_read8 -> RomPtr. Claim
     * the immutable plain-cart case once. Device and invalid reads retain the
     * reference classifier/bus, including synchronization and diagnostics. */
    if ((uint16_t)adr >= 0x8000)
        stable_rom = cpu_read8_plain_rom(cpu, (uint8_t)(adr >> 16),
                                         (uint16_t)adr, &value);
#endif
    if (known || (!stable_rom && !bridge_read_is_stable(adr))) s_interp_volatile_read_epoch++;
    int continuous=bridge_continuous_read(adr);
    if (continuous) {
        s_interp_continuous_read_epoch++;
        /* A declared idle poll's read changes only when an interrupt handler
         * runs: not live for the replay. A declared PC that reads a device
         * instead (MMIO, an APU port) still bumps the volatile epoch, and the
         * replay requires that one unchanged too. */
        if (!s_idle_poll_now) s_interp_idle_live_epoch++;
    }
    if (is_port) bridge_apu_flush(cpu);
    if (known)
        value=cpu_read8_hwreg(cpu,(uint8)((adr>>16)&0xff),(uint16)adr);
    else if (!stable_rom)
        value=cpu_read8(cpu,(uint8)((adr>>16)&0xff),(uint16)adr);
#if SNESRECOMP_PORT_POLL_REPLAY
    if (is_port) {   /* (volatile and continuous: each epoch moved once above) */
        s_port_reads++; s_port_vol++; s_port_cont++;
        s_step_port_mask |= (uint8_t)(1u << (adr & 3));
        s_step_port_val[adr & 3] = value;
    }
#endif
    if (continuous) {
        BridgeDynamicValue *d=&s_bridge_dynamic_values[(adr^(adr>>8)^(adr>>16))&63];
        if (!d->valid || d->address!=adr || d->value!=value) {
            d->valid=1; d->address=adr; d->value=value;
            s_interp_dynamic_progress_epoch++;
        }
    }
    return value;
}
static uint8_t bridge_bus_read_slow(CpuState *cpu, uint32_t adr) { return bridge_bus_read_slow_body(cpu, adr, 0); }
/* The bridge's own look at instruction bytes (poll-shape recognition), not a
 * guest access: it must not count as a volatile read, or a shape check that
 * peeks below a bank's ROM window would disqualify the loop it is looking at. */
static uint8_t bridge_peek8(CpuState *cpu, uint32_t adr) {
    const uint64_t volatile_epoch = s_interp_volatile_read_epoch;
    const uint8_t v = bridge_bus_read(cpu, adr);
    s_interp_volatile_read_epoch = volatile_epoch;
    return v;
}
/* Diagnostic env gates, read once.
 *
 * These four sites sit on the interpreter's memory bus and in its step loop,
 * so an uncached getenv is a linear scan of the whole environment per guest
 * memory access. That is invisible in a mostly-AOT port and expensive in one
 * that runs mostly interpreted: profiling Endless Duel (whose compiled tier is
 * 31 bank-$00 entries, so effectively all execution is LLE) put getenv at 2.1%
 * of frame time, ahead of the SPC and the DSP. Every other env read in this
 * file already caches in a static; these did not.
 *
 * Kept as the FIRST operand of each guard so the almost-always-false load
 * short-circuits the port comparison behind it. */
static int bridge_yield_diag(void) {
    static int v = -1;
    if (v < 0) v = getenv("SNESRECOMP_YIELD_DIAG") ? 1 : 0;
    return v;
}
static inline __attribute__((always_inline)) void bridge_bus_write_body(void *mem, uint32_t adr, uint8_t val, const int known) {   /* (known: as bridge_bus_read_slow_body's) */
    /* SNESRECOMP_REGWRITE_DIAG=1: announce every hardware-register write
     * BEFORE it is issued. For a bus access that does not return, the last
     * line printed names the register that blocked. */
    { static int rwd = -1;
      if (rwd < 0) rwd = getenv("SNESRECOMP_REGWRITE_DIAG") ? 1 : 0;
      if (rwd) { uint16_t a16 = (uint16_t)(adr & 0xFFFF);
        if (a16 >= 0x2100 && a16 <= 0x43FF)
          fprintf(stderr, "[regwrite] -> $%04X = %02X\n", (unsigned)a16,
                  (unsigned)val); } }
    bridge_timing_bus(adr);
    g_interp_bridge_write_epoch++;
    CpuState *cpu = (CpuState *)mem;
    if (known) {
        bridge_beam_catchup(cpu);
#ifdef N64_JIT_REPORT
        s_jr_slow = 1;
#endif
    } else {
        const uint8_t k = g_cpu_fast_page_kind[(adr & 0xFFFFFFu) >> kCpuFastMapPageShift];
        if (k != kCpuFastMapWram && k != kCpuFastMapWramLow) bridge_beam_catchup(cpu);
#ifdef N64_JIT_REPORT
        if (k != kCpuFastMapWram && k != kCpuFastMapWramLow) s_jr_slow = 1;
#endif
    }
    const int is_apu_port = known ? known == 2 : bridge_is_apu_port(adr);
    if (is_apu_port && bridge_apu_port_diag_enabled()) {
        static unsigned reports;
        if(reports++<131072) fprintf(stderr,"[apu_port] write $%04X=%02X master=%llu\n",
          (unsigned)(uint16_t)adr,val,(unsigned long long)g_master_cycles);
    }
    if (is_apu_port) bridge_apu_flush(cpu);
    if (known) cpu_write8_hwreg(cpu, (uint8)((adr >> 16) & 0xFF), (uint16)(adr & 0xFFFF), val);
    else cpu_write8(cpu, (uint8)((adr >> 16) & 0xFF), (uint16)(adr & 0xFFFF), val);
    /* Re-sync the SPC after the port write so it can see the new data.
     * bridge_apu_flush above consumed s_apu_pending_master, so calling it
     * again would be a no-op.  Instead advance the SPC directly so the
     * IPL loop can read the just-written port value (Star Ocean SPC700
     * upload handshake: writes to $2140-$2143, polls $2140 for $6B). */
    /* (Not in the HLE draft: there this sync is a read of the game's, and
     * runs the SPC700 until it answers -- on half of a message, when the
     * game is writing several ports.) */
    if (!SNESRECOMP_HLE_DRAFT && is_apu_port && g_snes && g_snes->apu) {
        RtlApuLock();
        rtl_sync_apu_to_cpu_locked();
        RtlApuUnlock();
    }
    { static int rwd2 = -1;
      if (rwd2 < 0) rwd2 = getenv("SNESRECOMP_REGWRITE_DIAG") ? 1 : 0;
      if (rwd2) { uint16_t a16 = (uint16_t)(adr & 0xFFFF);
        if (a16 >= 0x2100 && a16 <= 0x43FF)
          fprintf(stderr, "[regwrite]    $%04X done\n", (unsigned)a16); } }
}

static void bridge_bus_write(void *mem, uint32_t adr, uint8_t val) { bridge_bus_write_body(mem, adr, val, 0); }
/* SNESRECOMP_JIT_REG_DIRECT=1 (docs/n64/CPU_REDESIGN.md step 3): a byte
 * access from a translated block that reaches C is outside plain RAM and
 * ROM already; when its address is a hardware register ($2100-$5FFF in a
 * system bank) these do what bridge_bus_read and bridge_bus_write do for
 * it, without the tests that sort registers from everything else: the page
 * lookups, ROM and stable-memory classification, and cpu_read8/cpu_write8's
 * decode. A sound port and any other register each have their own, so that
 * test is not made either. 0 is the reference. */
#ifndef SNESRECOMP_JIT_REG_DIRECT
#define SNESRECOMP_JIT_REG_DIRECT 0
#endif
#if SNESRECOMP_JIT_REG_DIRECT
static inline int bridge_adr_is_reg(uint32_t adr) {
    return ((adr & 0xFFFFu) - 0x2100u) < 0x3F00u && !(adr & 0x400000u);   /* $2100-$5FFF; banks $00-$3F, $80-$BF */
}
static __attribute__((noinline)) uint8_t bridge_reg_read(CpuState *cpu, uint32_t adr) {
    bridge_timing_bus(adr);
    if (((adr & 0xFFFFu) - 0x2140u) < 0x40u) return bridge_bus_read_slow_body(cpu, adr, 2);
    return bridge_bus_read_slow_body(cpu, adr, 1);
}
static __attribute__((noinline)) void bridge_reg_write(CpuState *cpu, uint32_t adr, uint8_t val) {
    if (((adr & 0xFFFFu) - 0x2140u) < 0x40u) bridge_bus_write_body(cpu, adr, val, 2);
    else bridge_bus_write_body(cpu, adr, val, 1);
}
#endif
/* Word bus (interp816 read_word/write_word): claim a CONTIGUOUS pair that
 * lands in the HW-register window and perform it through the same
 * width-preserving AOT bus the compiled code uses (cpu_read16/cpu_write16 →
 * ReadRegWord/WriteRegWord). Root cause this closes: a guest 16-bit store to
 * $2140 (kick lo, data hi) executed as two byte writes releases the APU lock
 * between the bytes, so the audio thread can run the SPC hundreds of samples
 * with the kick applied but the data stale — the driver latches garbage and
 * the upload/command handshake wedges (the USA rich-cfg LLE live wedge/garble;
 * nondeterministic because it races the callback). On silicon the two bus
 * cycles sit inside one SPC cycle — atomic. WriteRegWord's hi-then-lo APU
 * order restores that atomicity; ReadRegWord's snapshot likewise fixes torn
 * 16-bit $2140 polls. Non-HW / wrapping / RMW-reversed pairs fall back to the
 * exact byte-pair behavior. */
__attribute__((used, retain))   /* (kept, through the link's garbage collection too, under its name for the Tier 1 units linked to it: t1_bind.inc, T1_KEPT) */
static int bridge_hw_word(uint32_t adrl, uint32_t adrh) {
    if (adrh != adrl + 1) return 0;               /* contiguous, no wrap */
    uint16_t a = (uint16_t)(adrl & 0xFFFF);
    if (a < 0x2000 || a + 1 >= 0x6000) return 0;  /* both bytes in HW window */
    uint8_t bank = (uint8_t)((adrl >> 16) & 0xFF);
    return bank <= 0x3F || (bank >= 0x80 && bank <= 0xBF);
}
static bool bridge_bus_read_word(void *mem, uint32_t adrl, uint32_t adrh,
                                 uint16_t *out) {
    if (!bridge_hw_word(adrl, adrh)) return false;
    bridge_draft_poll(adrl);
    bridge_beam_catchup((const CpuState *)mem);
    bridge_timing_bus(adrl);
    bridge_timing_bus(adrh);
    s_interp_volatile_read_epoch++;  /* a claimed word is always MMIO */
    if (bridge_continuous_read(adrl) || bridge_continuous_read(adrh))
        s_interp_continuous_read_epoch++;
    CpuState *cpu = (CpuState *)mem;
    const int is_apu_port = bridge_is_apu_port(adrl);
    if (is_apu_port) bridge_apu_flush(cpu);
    *out = cpu_read16(cpu, (uint8)((adrl >> 16) & 0xFF), (uint16)(adrl & 0xFFFF));
#if SNESRECOMP_PORT_POLL_REPLAY
    if (is_apu_port && bridge_is_apu_port(adrh)) {   /* (both bytes ports: the epochs moved once each above) */
        s_port_reads++; s_port_vol++; s_port_cont++;
        s_step_port_mask |= (uint8_t)(1u << (adrl & 3) | 1u << (adrh & 3));
        s_step_port_val[adrl & 3] = (uint8_t)*out;
        s_step_port_val[adrh & 3] = (uint8_t)(*out >> 8);
    }
#endif
    if ((uint16_t)adrl == 0x2140 && bridge_apu_port_diag_enabled()) {
        static uint16_t last=0xffff; static unsigned reports;
        if (*out!=last && reports++<256) {
            fprintf(stderr,"[apu_port] read $2140=%04X pc-master=%llu pending=%llu\n",
                    *out,(unsigned long long)g_master_cycles,
                    (unsigned long long)s_apu_pending_master);
            last=*out;
        }
    }
    /* Byte callbacks are bypassed for a claimed word. Treat any changed byte
     * as device progress so long productive transfers do not hit the wedge cap. */
    if (bridge_continuous_read(adrl) || bridge_continuous_read(adrh)) {
        uint8_t lo=(uint8_t)*out, hi=(uint8_t)(*out>>8);
        BridgeDynamicValue *dl=&s_bridge_dynamic_values[(adrl^(adrl>>8)^(adrl>>16))&63];
        BridgeDynamicValue *dh=&s_bridge_dynamic_values[(adrh^(adrh>>8)^(adrh>>16))&63];
        if(!dl->valid||dl->address!=adrl||dl->value!=lo){dl->valid=1;dl->address=adrl;dl->value=lo;s_interp_dynamic_progress_epoch++;}
        if(!dh->valid||dh->address!=adrh||dh->value!=hi){dh->valid=1;dh->address=adrh;dh->value=hi;s_interp_dynamic_progress_epoch++;}
    }
    return true;
}
static bool bridge_bus_write_word(void *mem, uint32_t adrl, uint32_t adrh,
                                  uint16_t val, bool reversed) {
    /* reversed = RMW write-back (high byte first on hardware); keep those on
     * the faithful byte path — WriteRegWord would flip non-APU order. */
    if (reversed || !bridge_hw_word(adrl, adrh)) return false;
    bridge_beam_catchup((const CpuState *)mem);
    bridge_timing_bus(adrl);
    bridge_timing_bus(adrh);
    g_interp_bridge_write_epoch++;
    CpuState *cpu = (CpuState *)mem;
    const int is_apu_port = bridge_is_apu_port(adrl);
    if (is_apu_port && bridge_apu_port_diag_enabled()) {
        static unsigned reports;
        if(reports++<131072) fprintf(stderr,"[apu_port] writew $%04X=%04X master=%llu\n",
          (unsigned)(uint16_t)adrl,val,(unsigned long long)g_master_cycles);
    }
    if (is_apu_port) bridge_apu_flush(cpu);
    cpu_write16(cpu, (uint8)((adrl >> 16) & 0xFF), (uint16)(adrl & 0xFFFF), val);
    /* Re-sync SPC after port write so it can see the new data (same as
     * bridge_bus_write byte path). */
    /* (Not in the HLE draft: there this sync is a read of the game's, and
     * runs the SPC700 until it answers -- on half of a message, when the
     * game is writing several ports.) */
    if (!SNESRECOMP_HLE_DRAFT && is_apu_port && g_snes && g_snes->apu) {
        RtlApuLock();
        rtl_sync_apu_to_cpu_locked();
        RtlApuUnlock();
    }
    return true;
}

#ifdef SNESRECOMP_APU_PORT_DIAG_TEST
void interp_bridge_test_apu_port_diag_probe(CpuState *cpu, int apu_port) {
    uint16_t value;
    const uint32_t lo = apu_port ? 0x002140u : 0x002100u;
    s_apu_pending_master = 1364;
    bridge_bus_write(cpu, lo, 0x12);
    (void)bridge_bus_read_word(cpu, lo, lo + 1, &value);
    (void)bridge_bus_write_word(cpu, lo, lo + 1, 0x3456, false);
}
#endif

/* ── register/flag sync ────────────────────────────────────────────────────
 * interp816 carries flags as discrete bools + an `e` (emulation) bit; the CPU
 * state carries P in parts (cpu_regs.h). Map both directions.
 * PC has no CpuState home (control flow is host-C calls) — it is interp-only
 * and set explicitly by the run loop, never synced. */
#if SNESRECOMP_INTERP_REGS
/* The interpreter core's registers are the CPU state's (interp816_main.c):
 * nothing to copy. */
static inline void sync_cpu_to_interp(const CpuState *c, Interp816 *in) { (void)c; (void)in; }
static inline void sync_interp_to_cpu(const Interp816 *in, CpuState *c) { (void)c; (void)in; }
#else
static void sync_cpu_to_interp(const CpuState *c, Interp816 *in) {
    BINP_W(a, cpu_A());  BINP_W(x, cpu_X());  BINP_W(y, cpu_Y());
    BINP_W(sp, cpu_S());  BINP_W(dp, cpu_D()); BINP_W(db, cpu_DB()); BINP_W(k, cpu_PB());
    (void)c;
    BINP_W(c, cpu_flag_C()); BINP_W(z, cpu_flag_Z()); BINP_W(v, cpu_flag_V());
    BINP_W(n, cpu_flag_N()); BINP_W(i, cpu_flag_I()); BINP_W(d, cpu_flag_D());
    BINP_W(mf, cpu_m_flag());  BINP_W(xf, cpu_x_flag()); BINP_W(e, cpu_emulation());
}
static void sync_interp_to_cpu(const Interp816 *in, CpuState *c) {
    cpu_set_A(BINP_R(a));  cpu_set_X(BINP_R(x));  cpu_set_Y(BINP_R(y));
    cpu_set_S(BINP_R(sp)); cpu_set_D(BINP_R(dp)); cpu_set_DB(BINP_R(db)); cpu_set_PB(BINP_R(k));
    (void)c;
    cpu_set_flag_C(BINP_R(c)); cpu_set_flags_nz(BINP_R(n), BINP_R(z)); cpu_set_flag_V(BINP_R(v));
    cpu_set_P_mxid((BINP_R(mf) ? 0x20u : 0u) | (BINP_R(xf) ? 0x10u : 0u) |
                   (BINP_R(d) ? 0x08u : 0u) | (BINP_R(i) ? 0x04u : 0u));
    cpu_set_emulation(BINP_R(e));
}
#endif

/* Multi-PC pre-opcode hooks (Metal Warriors DMA widen + sprite draw-window
 * sites use 16). Callbacks may mutate CpuState and live DMA/PPU MMIO mirrors;
 * changes to CpuState are copied back into the interpreter before the opcode
 * runs. */
/* MW widescreen + H2H vert-widen registers ~125 unique PCs. MMX co-op,
 * weapon hooks and Boss Rush together need more than the former 192 slots. */
enum { kInterpPreOpcodeHookSlots = 256 };
static struct {
    uint32_t pc24;
    InterpPreOpcodeHook hook;
} s_pre_opcode_hooks[kInterpPreOpcodeHookSlots];
static int s_pre_opcode_hook_count;
static int s_pre_opcode_redirect_valid;
static uint32_t s_pre_opcode_redirect_pc24;

bool interp_bridge_add_pre_opcode_hook(uint32_t pc24, InterpPreOpcodeHook hook) {
    if (!hook) return false;
    const uint32_t key=pc24 & 0x7FFFFFu;
    for (int i=0;i<s_pre_opcode_hook_count;++i)
        if (s_pre_opcode_hooks[i].pc24==key && s_pre_opcode_hooks[i].hook==hook)
            return true;
    if (s_pre_opcode_hook_count>=kInterpPreOpcodeHookSlots) return false;
    s_pre_opcode_hooks[s_pre_opcode_hook_count].pc24=key;
    s_pre_opcode_hooks[s_pre_opcode_hook_count].hook=hook;
    ++s_pre_opcode_hook_count;
    return true;
}

void interp_bridge_set_pre_opcode_hook(uint32_t pc24,
                                       InterpPreOpcodeHook hook) {
    if (!hook) {
        s_pre_opcode_hook_count = 0;
        return;
    }
    const uint32_t key = pc24 & 0x7FFFFFu;
    for (int i = 0; i < s_pre_opcode_hook_count; i++) {
        if (s_pre_opcode_hooks[i].pc24 == key) {
            s_pre_opcode_hooks[i].hook = hook;
            return;
        }
    }
    if (s_pre_opcode_hook_count < kInterpPreOpcodeHookSlots) {
        s_pre_opcode_hooks[s_pre_opcode_hook_count].pc24 = key;
        s_pre_opcode_hooks[s_pre_opcode_hook_count].hook = hook;
        s_pre_opcode_hook_count++;
    } else {
        static int warned;
        if (!warned) {
            warned = 1;
            fprintf(stderr,
                    "[interp_bridge] pre-opcode hook table full (%d); "
                    "pc=$%06X ignored\n",
                    kInterpPreOpcodeHookSlots, (unsigned)pc24);
        }
    }
}

void interp_bridge_pre_opcode_redirect(uint32_t pc24) {
    s_pre_opcode_redirect_pc24 = pc24 & 0xFFFFFFu;
    s_pre_opcode_redirect_valid = 1;
}

/* BRK bridge seam. The bounce is via explicit JSR/JSL interception below, not
 * via planted BRKs, so an interpreted BRK is treated as a no-op continue.
 * (Production hardening may route an unexpected BRK to a contained stop.) */
int interp816_opcode_hook(uint32_t addr) { (void)addr; return 0; }

/* ── Fiber-free LLE yield unwind (docs/LLE_SCHEDULER.md) ───────────────────
 * The guest yield primitives of a cooperative scheduler are coroutine
 * switches: they consume the caller's return frame and BRA back into the
 * scheduler loop without ever returning. A compiled task body bounced from
 * the scheduler frame that reaches one cannot host-return through the
 * paired-call chain. The game's LLE-aware yield stub arms this pending
 * unwind instead and returns the LLE sentinel; every emitted callsite
 * propagates it (`return _r - 1`) until the scheduler frame's bounce site
 * consumes it and resumes INTERPRETING at the primitive's real ROM entry —
 * the interpreter then executes the actual coroutine switch byte-exact.
 * Nested non-scheduler bridge frames (tier-2 gap runs) end on the unwind and
 * their tier helpers re-emit the sentinel, so the unwind crosses interleaved
 * compiled/interpreted frames of any depth.
 *
 * s_lle_sched_depth counts scheduler-mode (yield_pc != 0) frames on the host
 * stack; >0 is the "LLE context" the stubs test to pick unwind over fibers. */
static int      s_lle_sched_depth   = 0;
/* The yield contract (PC + handshake flag) of the innermost SCHEDULER frame on
 * the host stack. A NESTED gap frame runs with yield_pc == 0 and so has no
 * contract of its own, but it can still walk into the program's cooperative
 * block point -- and there it must hand the block outward rather than spin on
 * a flag only the scheduler frame can clear. Saved/restored per scheduler
 * frame in interp_bridge_run_ex2. */
static uint32_t s_sched_yield_pc         = 0;
static uint16_t s_sched_yield_flag_addr  = 0;
static uint8_t  s_sched_yield_flag_value = 0;
static int      s_lle_unwind_active = 0;
static uint32_t s_lle_unwind_pc24   = 0;
static int      s_lle_unwind_owner_depth = 0;
/* Why a pending unwind was raised. A yield primitive (vblank wait, task
 * switch) wants the interpreter to resume at the primitive's ROM entry and
 * carry on. A master-deadline expiry wants the opposite: the host asked for
 * a time bound, so control has to leave the bridge entirely, or the host can
 * never re-arm and the bound fires forever on every subsequent bounce. Both
 * arrive through the same interp_bridge_lle_yield_unwind() sentinel, so the
 * cause has to be recorded where it is known. */
static int      s_lle_unwind_is_deadline = 0;
static int      s_lle_next_unwind_is_deadline = 0;
static uint32_t s_lle_resume_pc24   = 0;
/* SNESRECOMP_INTERP_DIAG=0 compiles out the run loop's env-gated
 * diagnostics (traces, watches, the pc hook, tier-2 coverage capture), for
 * builds that never arm them (the N64). They only observe, so execution is
 * identical either way; with 1 (default) they stay switchable at run time. */
#ifndef SNESRECOMP_INTERP_DIAG
#define SNESRECOMP_INTERP_DIAG 1
#endif
static int      s_interp_pctrace    = 0;
static int      s_lle_wai_yield     = 0;
static int      s_lle_quiescent_yield = 0;
static uint64_t s_lle_master_deadline = 0;
/* Depth of nested interpreter runs and the run that owns the current paired
 * AOT bounce. A rewritten/non-local return from that AOT root must resume the
 * owning interpreter's guest call chain. */
static int      s_interp_bridge_depth = 0;
static int      s_interp_bounce_owner_depth = 0;
/* Count of AOT bodies entered through the paired ABI. Exposed so a host
 * can tell a genuinely-compiled run from one that quietly interpreted
 * everything -- without it, a wall-clock tier comparison is unreadable. */
unsigned long long g_interp_bridge_bounces = 0;
/* Opcodes the bridge INTERPRETED. Together with the bounce count this says
 * how much of a run the AOT tier is actually carrying. */
unsigned long long g_interp_bridge_steps = 0;

/* Optional host coverage hooks. Both are NULL by default and cost one
 * predictable branch when unset.
 *
 * A host that drives the guest through run_loop cannot see executed PCs the
 * way a per-opcode host can, so any executed-PC bitmap it keeps is empty --
 * which silently invalidates every coverage tool built on one.
 *
 * The two hooks are deliberately NOT interchangeable:
 *
 *   pc_hook     fires once per INTERPRETED opcode, with the architectural PC
 *               and the live widths. Exact.
 *   bounce_hook fires once per compiled body ENTERED, with its entry PC and
 *               entry widths. This is an entry, not an extent: a compiled body
 *               executes an unknown number of opcodes without reporting them.
 *
 * A host must not treat a bounce as coverage of the body interior. Manifest
 * min_pc24/max_pc24 will not fill that gap either -- those bounds swallow
 * nested routines and stop short of a truncated one, so expanding them
 * manufactures coverage that was never executed. Report entered variants
 * separately and join them by key instead. */
void (*g_interp_bridge_pc_hook)(uint32_t pc24, int m_flag, int x_flag) = 0;
void (*g_interp_bridge_bounce_hook)(uint32_t pc24, int m_flag, int x_flag) = 0;
/* Architectural stack boundary of the currently active interpreter frame.
 * A rewritten AOT return that has already popped above this boundary belongs
 * to a compiled ancestor, not to this interpreter's guest call chain. */
static uint16_t s_interp_owner_exit_s = 0;
static int      s_interp_owner_exit_valid = 0;
/* ...but a SCHEDULER / whole-program frame (yield_pc != 0) has no such
 * boundary. It entered at whatever S the previous frame yielded from --
 * typically deep inside a wait-for-vblank routine -- and its guest program
 * legitimately runs and returns ABOVE that S on every frame. Its s_exit is a
 * resume point, not a compiled-ancestor boundary, so "S crossed above the
 * watermark" proves nothing there. The RTS return-past-entry watermark was
 * already disabled for yield_pc mode for exactly this reason; these three
 * owner-crossing tests were not, which is the bug.
 *
 * Super Metroid, pressing Start at the title: FileSelectMenu_0_FadeOutConfigGfx
 * ($81:944E) reaches WaitForNMI through a JSR, so the frame resumes at
 * S=$1FEC; LoadInitialMenuTiles then JSLs SetupDmaTransfer ($80:91A9) at
 * S=$1FF0, whose compiled body rewrites its return (+8 inline bytes). The
 * rewrite was read as a compiled ancestor's, run in a nested tier frame, and
 * surfaced as SKIP_1 that abandoned the live scheduler frame -- the next host
 * frame then injected NMI at a stale PC over a half-unwound stack and ran
 * garbage into InvalidInterrupt_Crash ($80:8573). */
static int      s_interp_owner_is_scheduler = 0;

/* Has a post-return S crossed above the owning interpreter frame's exit
 * watermark, into a compiled ancestor? Never true for a scheduler owner.
 * One predicate, three call sites: they must agree, and when they were
 * spelled out separately they did not. */
static int interp_owner_crossed(uint16_t post_s) {
    if (!s_interp_owner_exit_valid || s_interp_owner_is_scheduler)
        return 0;
    const uint16_t d = (uint16_t)(post_s - s_interp_owner_exit_s);
    return d != 0 && d < 0x8000u;
}
/* Recomp-stack depth immediately before any interpreter frame bounces into a
 * paired AOT root. A rewritten return in that root belongs directly to the
 * interpreter; one reached below that root belongs to a compiled ancestor
 * and must first finish/skip that ancestor in the ordinary nested tier path.
 * Saved/restored around each bounce because bridge runs nest. */
static int      s_interp_bounce_recomp_base = -1;
/* PC of the opcode the interpreter is executing, published immediately before
 * it executes; 0 while compiled code runs (cleared at every bounce into an
 * AOT body and when a bridge frame returns to its compiled caller). Write-site
 * attribution reads it: the WRAM-watch recorder (cpu_trace.c), the address
 * write-log (cpu_state.c) and the off-rails report (common_rtl.c). Compiled
 * code keeps no per-instruction PC, so 0 there means "attribute to the block",
 * never a stale interpreter PC. Always published -- one store per step, next
 * to the step ring's -- so attribution never depends on what was armed. */
uint32_t g_interp_wlog_pc24 = 0;
static uint32_t s_lle_bounce_exclusions[16];
static size_t   s_lle_bounce_exclusion_count;

bool interp_bridge_guest_scope_idle(void) {
    return !s_interp_bridge_depth && !s_lle_sched_depth &&
           !s_interp_bounce_owner_depth && !s_lle_unwind_active;
}
void interp_bridge_guest_scope_unwind(void) {
    s_interp_bridge_depth = s_lle_sched_depth = 0;
    s_interp_bounce_owner_depth = 0;
    s_interp_bounce_recomp_base = -1;
    s_interp_owner_exit_s = 0;
    s_interp_owner_exit_valid = s_interp_owner_is_scheduler = 0;
    s_sched_yield_pc = s_sched_yield_flag_addr = s_sched_yield_flag_value = 0;
    s_lle_unwind_active = s_lle_unwind_owner_depth = 0;
    s_lle_unwind_pc24 = 0;
    s_lle_unwind_is_deadline = s_lle_next_unwind_is_deadline = 0;
    g_interp_wlog_pc24 = 0;
}

/* Debug lever (SNESRECOMP_LLE_INTERP_TARGET_FILE): a file of hex PC24s, one per
 * line, each forced to the byte interpreter instead of its AOT body. Unbounded
 * (unlike the 16-slot programmatic list) so a whole seeded root set can be
 * disabled at once for structural-vs-execution bisection, editable between runs
 * with no rebuild. Sorted for bsearch; masked to 24 bits. */
static uint32_t *s_interp_file_targets;
static size_t    s_interp_file_count;
static int interp_file_target_cmp(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
/* Lazy-load the SNESRECOMP_LLE_INTERP_TARGET_FILE set (idempotent). Shared by
 * the interp->AOT bounce gate and the AOT body-entry guard (rtl_aot_node_denied),
 * so the set is populated no matter which fires first. */
static void ensure_interp_file_targets_loaded(void) {
    static int s_loaded;
    if (s_loaded) return;
    s_loaded = 1;
    const char *fp = getenv("SNESRECOMP_LLE_INTERP_TARGET_FILE");
    if (!fp || !*fp) return;
    FILE *f = fopen(fp, "r");
    if (!f) return;
    size_t cap = 256, n = 0;
    uint32_t *arr = (uint32_t *)malloc(cap * sizeof *arr);
    char line[64];
    while (arr && fgets(line, sizeof line, f)) {
        char *end = NULL;
        unsigned long pc = strtoul(line, &end, 16);
        if (end == line) continue;
        if (n == cap) {
            cap *= 2;
            uint32_t *g = (uint32_t *)realloc(arr, cap * sizeof *arr);
            if (!g) break;
            arr = g;
        }
        arr[n++] = (uint32_t)(pc & 0xFFFFFFu);
    }
    fclose(f);
    if (arr && n) {
        qsort(arr, n, sizeof *arr, interp_file_target_cmp);
        s_interp_file_targets = arr;
        s_interp_file_count = n;
    } else {
        free(arr);
    }
}

/* AOT body-entry guard: generated variant bodies (when emitted with the
 * SNESRECOMP_EMIT_AOT_DENY_GATE codegen flag) call this at the prologue and
 * tier down to the interpreter if their PC is in the deny set. Unlike the
 * interp->AOT bounce gate, this fires for EVERY entry path (direct call, tail,
 * dispatch, alias), so a subset can be soundly disabled for bisection. */
int rtl_aot_node_denied(uint32 pc24) {
    ensure_interp_file_targets_loaded();
    if (!s_interp_file_count) return 0;
    uint32_t key = (uint32_t)pc24 & 0xFFFFFFu;
    return bsearch(&key, s_interp_file_targets, s_interp_file_count,
                   sizeof key, interp_file_target_cmp) != NULL;
}

/* ── Always-on LLE resume-PC ring ──────────────────────────────────────
 * There is ONE resume PC (s_lle_resume_pc24) and one pending unwind PC
 * (s_lle_unwind_pc24), and more than a dozen sites that write them. When a
 * poll deep inside a routine yields, the PC it records can be overwritten by
 * a later yield on the way out (the scheduler's own WaitForNMI, say), and the
 * guest then resumes somewhere that never finishes the abandoned routine --
 * anything that routine held behind a PHP is lost. Telling "the inner PC was
 * never recorded" from "it was recorded and then clobbered" needs the history
 * of every assignment, old -> new, with the site that made it.
 *
 * Every write goes through lle_resume_set()/lle_unwind_arm() and lands here,
 * continuously, in every build: a late observer reads it backward (debug
 * server `resume_ring`, or the interp dump at a halt/trap) instead of
 * deciding before the run which assignments to print. */
#define INTERP_RESUME_RING_LEN 1024
static InterpResumeEvent g_resume_ring[INTERP_RESUME_RING_LEN];
static uint64_t g_resume_ring_n = 0;

static const char *const k_resume_site_names[INTERP_RESUME_SITE_COUNT] = {
    [INTERP_RESUME_SITE_IRQ_PENDING]     = "irq_pending",
    [INTERP_RESUME_SITE_DEADLINE]        = "deadline",
    [INTERP_RESUME_SITE_D9_IRQ]          = "d9_irq",
    [INTERP_RESUME_SITE_D9_DEADLINE]     = "d9_deadline",
    [INTERP_RESUME_SITE_QUIESCENT]       = "quiescent",
    [INTERP_RESUME_SITE_STABLE_POLL]     = "stable_poll",
    [INTERP_RESUME_SITE_JOYPAD_WAIT]     = "joypad_wait",
    [INTERP_RESUME_SITE_NESTED_HANDOFF]  = "nested_handoff",
    [INTERP_RESUME_SITE_YIELD_FLAG]      = "yield_flag",
    [INTERP_RESUME_SITE_WAI]             = "wai",
    [INTERP_RESUME_SITE_DEADLINE_UNWIND] = "deadline_unwind",
    [INTERP_RESUME_SITE_YIELD_UNWIND]    = "yield_unwind",
    [INTERP_RESUME_SITE_YIELD_PRIMITIVE] = "yield_primitive",
    [INTERP_RESUME_SITE_STEP_CAP]        = "step_cap",
    [INTERP_RESUME_SITE_EXTERNAL]        = "external",
    [INTERP_RESUME_SITE_ROLLBACK]        = "rollback",
};
static const char *const k_resume_kind_names[] = {
    "set", "unwind_arm", "unwind_consume", "restore",
};

const char *interp_bridge_resume_site_name(int site) {
    return (site >= 0 && site < INTERP_RESUME_SITE_COUNT &&
            k_resume_site_names[site]) ? k_resume_site_names[site] : "?";
}
const char *interp_bridge_resume_kind_name(int kind) {
    return (kind >= 0 &&
            kind < (int)(sizeof k_resume_kind_names / sizeof *k_resume_kind_names))
               ? k_resume_kind_names[kind] : "?";
}

static void resume_ring_note(int site, int kind, uint32_t old_pc24,
                             uint32_t new_pc24, uint16_t sp) {
    extern int snes_frame_counter;
    InterpResumeEvent *e =
        &g_resume_ring[g_resume_ring_n++ & (INTERP_RESUME_RING_LEN - 1)];
    e->old_pc24 = old_pc24 & 0xFFFFFFu;
    e->new_pc24 = new_pc24 & 0xFFFFFFu;
    e->frame = snes_frame_counter;
    e->sp = sp;
    e->site = (uint8_t)site;
    e->kind = (uint8_t)kind;
    e->bridge_depth = (int8_t)s_interp_bridge_depth;
    e->sched_depth = (int8_t)s_lle_sched_depth;
}

uint64_t interp_bridge_resume_total(void) { return g_resume_ring_n; }
int interp_bridge_resume_capacity(void) { return INTERP_RESUME_RING_LEN; }
int interp_bridge_resume_get(uint64_t seq, InterpResumeEvent *out) {
    if (!out || seq >= g_resume_ring_n ||
        g_resume_ring_n - seq > INTERP_RESUME_RING_LEN)
        return 0;
    *out = g_resume_ring[seq & (INTERP_RESUME_RING_LEN - 1)];
    return 1;
}

void interp_bridge_dump_resume_ring(int n, FILE *out) {
    if (!out) out = stderr;
    const uint64_t have = g_resume_ring_n < INTERP_RESUME_RING_LEN
                              ? g_resume_ring_n : INTERP_RESUME_RING_LEN;
    if (n <= 0 || (uint64_t)n > have) n = (int)have;
    fprintf(out, "[interp_resume] last %d resume-PC writes (of %llu total):\n",
            n, (unsigned long long)g_resume_ring_n);
    for (uint64_t seq = g_resume_ring_n - (uint64_t)n; seq < g_resume_ring_n; seq++) {
        const InterpResumeEvent *e =
            &g_resume_ring[seq & (INTERP_RESUME_RING_LEN - 1)];
        fprintf(out, "  f%-6d %-15s %-14s $%06X -> $%06X sp=%04X depth=%d sched=%d\n",
                e->frame, interp_bridge_resume_site_name(e->site),
                interp_bridge_resume_kind_name(e->kind),
                (unsigned)e->old_pc24, (unsigned)e->new_pc24, (unsigned)e->sp,
                (int)e->bridge_depth, (int)e->sched_depth);
    }
}

/* Publish the PC the owning scheduler resumes at. */
static void lle_resume_set(uint32_t pc24, int site, uint16_t sp) {
    resume_ring_note(site, INTERP_RESUME_KIND_SET, s_lle_resume_pc24, pc24, sp);
    s_lle_resume_pc24 = pc24;
}

/* Arm a yield unwind that an outer frame consumes (resumes at pc24). */
static void lle_unwind_arm(uint32_t pc24, int owner_depth, int is_deadline,
                           int site, uint16_t sp) {
    resume_ring_note(site, INTERP_RESUME_KIND_UNWIND_ARM,
                     s_lle_unwind_active ? s_lle_unwind_pc24 : 0, pc24, sp);
    s_lle_unwind_active = 1;
    s_lle_unwind_pc24 = pc24 & 0xFFFFFFu;
    s_lle_unwind_owner_depth = owner_depth;
    s_lle_unwind_is_deadline = is_deadline;
}

int interp_bridge_in_lle_scheduler(void) { return s_lle_sched_depth > 0; }
/* A hardware wait can be reached inside an AOT body's nested fallback, not
 * just in the outer scheduler. Preserve the guest continuation and hand it
 * outward through the existing paired-call unwind until the host can run. */
static int bridge_cooperative_yield(CpuState *cpu, const Interp816 *in,
                                    uint32_t pc24, uint32_t yield_pc,
                                    int site) {
    if (yield_pc) {
        lle_resume_set(pc24, site, BINP_R(sp));
    } else {
        lle_unwind_arm(pc24, s_interp_bridge_depth - 1, 0, site, BINP_R(sp));
    }
    sync_interp_to_cpu(in, cpu);
    bridge_apu_flush(cpu);
    return 1;
}
uint32 interp_bridge_lle_resume_pc(void) { return s_lle_resume_pc24; }
int interp_bridge_lle_unwind_pending(void) { return s_lle_unwind_active; }
void interp_bridge_set_lle_resume_pc(uint32_t pc) {
    lle_resume_set(pc, INTERP_RESUME_SITE_EXTERNAL, 0);
}

/* ── rollback state (see interp_bridge.h) ─────────────────────────────── */

typedef struct {
    uint32_t magic;
    uint64_t apu_pending_master;
    uint64_t write_epoch;
    uint64_t continuous_read_epoch;
    uint64_t dynamic_progress_epoch;
    uint64_t bus_master;
    unsigned bus_cycles;
    int      bus_timing_active;
    uint32_t lle_resume_pc24;
    int      lle_wai_yield;
    uint64_t lle_master_deadline;
    BridgeDynamicValue dynamic_values[64];
} InterpBridgeRbState;

#define INTERP_BRIDGE_RB_MAGIC 0x49425253u /* 'IBRS' */
_Static_assert(sizeof(InterpBridgeRbState) <= INTERP_BRIDGE_STATE_CAPACITY,
               "increase the public bridge state capacity");

bool interp_bridge_rb_state_valid(const void *in, size_t size) {
    if (!in || size != sizeof(InterpBridgeRbState)) return false;
    InterpBridgeRbState state;
    memcpy(&state, in, sizeof state);
    if (state.magic != INTERP_BRIDGE_RB_MAGIC ||
        state.apu_pending_master > UINT32_MAX ||
        state.bus_cycles > UINT16_MAX ||
        (state.bus_timing_active != 0 && state.bus_timing_active != 1) ||
        (state.lle_wai_yield != 0 && state.lle_wai_yield != 1) ||
        state.lle_resume_pc24 > 0xffffffu) return false;
    for (unsigned i = 0; i < 64; ++i)
        if (state.dynamic_values[i].valid > 1 ||
            (state.dynamic_values[i].valid &&
             state.dynamic_values[i].address > 0xffffffu)) return false;
    return true;
}

size_t interp_bridge_rb_state_size(void) { return sizeof(InterpBridgeRbState); }

void interp_bridge_rb_state_save(void *out) {
    InterpBridgeRbState *s = (InterpBridgeRbState *)out;
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->magic                  = INTERP_BRIDGE_RB_MAGIC;
    s->apu_pending_master     = s_apu_pending_master;
    s->write_epoch            = g_interp_bridge_write_epoch;
    s->continuous_read_epoch  = s_interp_continuous_read_epoch;
    s->dynamic_progress_epoch = s_interp_dynamic_progress_epoch;
    s->bus_master             = s_interp_bus_master;
    s->bus_cycles             = s_interp_bus_cycles;
    s->bus_timing_active      = s_interp_bus_timing_active;
    s->lle_resume_pc24        = s_lle_resume_pc24;
    s->lle_wai_yield          = s_lle_wai_yield;
    s->lle_master_deadline    = s_lle_master_deadline;
    memcpy(s->dynamic_values, s_bridge_dynamic_values,
           sizeof(s->dynamic_values));
}

void interp_bridge_rb_state_load(const void *in) {
    const InterpBridgeRbState *s = (const InterpBridgeRbState *)in;
    if (!s || s->magic != INTERP_BRIDGE_RB_MAGIC)
        return;
    s_apu_pending_master          = s->apu_pending_master;
    g_interp_bridge_write_epoch   = s->write_epoch;
    s_interp_continuous_read_epoch = s->continuous_read_epoch;
    s_interp_dynamic_progress_epoch = s->dynamic_progress_epoch;
    s_interp_bus_master           = s->bus_master;
    s_interp_bus_cycles           = s->bus_cycles;
    s_interp_bus_timing_active    = s->bus_timing_active;
    /* Rollback loads can run many times a frame under netplay; only a load
     * that actually moves the resume PC is worth a slot. */
    if (s->lle_resume_pc24 != s_lle_resume_pc24)
        resume_ring_note(INTERP_RESUME_SITE_ROLLBACK, INTERP_RESUME_KIND_RESTORE,
                         s_lle_resume_pc24, s->lle_resume_pc24, 0);
    s_lle_resume_pc24             = s->lle_resume_pc24;
    s_lle_wai_yield               = s->lle_wai_yield;
    s_lle_master_deadline         = s->lle_master_deadline;
    memcpy(s_bridge_dynamic_values, s->dynamic_values,
           sizeof(s_bridge_dynamic_values));
}

/* Set when a run ends in a stable wait replayed to the deadline (the game
 * has parked on its wait for an interrupt); the caller clears it. */
int g_interp_bridge_parked;
static void bridge_draft_sound_wait(void) {
    /* (as the park in bridge_wait_replay: to the deadline, or to where the
     * H/V comparator latches if that is sooner) */
    if (!SNESRECOMP_HLE_DRAFT || !s_lle_master_deadline) return;
    uint64_t bound = s_lle_master_deadline;
    if (g_snes->hIrqEnabled || g_snes->vIrqEnabled) {
        const uint32_t to = snes_master_clocks_until_irq(g_snes);
        if (to && g_snes->beamMasterLast + to < bound) bound = g_snes->beamMasterLast + to;
    }
    if (bound <= g_master_cycles) bound = s_lle_master_deadline;
    if (bound > g_master_cycles) bridge_draft_advance(bound - g_master_cycles);
    if (g_master_cycles >= s_lle_master_deadline) g_interp_bridge_parked = 1;
    g_hle_draft_polls++;
}
int interp_bridge_lle_took_wai(void) {
    const int v = s_lle_wai_yield;
    s_lle_wai_yield = 0;
    return v;
}
/* The last yield was a quiescent read-only spin (stable CPU/memory state)
 * rather than a WAI. Whole-program LLE games that block on NMI by polling
 * $4210 (Star Ocean's $00:F6F5 wait) yield this way; the frame driver needs
 * to distinguish it from IRQ/deadline returns so it can deliver the vblank
 * NMI to a blocked game the same way it does after a WAI. */
int interp_bridge_lle_took_quiescent(void) {
    const int v = s_lle_quiescent_yield;
    s_lle_quiescent_yield = 0;
    return v;
}
void interp_bridge_set_master_deadline(uint64_t master_clock) {
    s_lle_master_deadline = master_clock;
}

int interp_bridge_lle_master_deadline_reached(const CpuState *cpu) {
    /* SNESRECOMP_DEADLINE_DIAG=1: report why the bound is not firing.
     *
     * Every generated block polls this, so a host that arms a deadline and
     * still hangs cannot tell whether the deadline was never reached or one of
     * the two depth guards is zero -- the guards are file-static and invisible
     * from outside. Rate-limited to a handful of lines. */
    if (cpu && s_lle_master_deadline != 0 &&
        g_master_cycles >= s_lle_master_deadline &&
        !(s_lle_sched_depth > 0 && s_interp_bounce_owner_depth > 0)) {
        static int diag_n = -1;
        if (diag_n < 0) diag_n = getenv("SNESRECOMP_DEADLINE_DIAG") ? 0 : 1000;
        if (diag_n < 8) {
            diag_n++;
            fprintf(stderr,
                    "[deadline_diag] past deadline but suppressed: "
                    "sched_depth=%d bounce_owner_depth=%d master=%llu "
                    "deadline=%llu\n",
                    s_lle_sched_depth, s_interp_bounce_owner_depth,
                    (unsigned long long)g_master_cycles,
                    (unsigned long long)s_lle_master_deadline);
        }
    }
    const int reached =
        cpu && s_lle_sched_depth > 0 && s_interp_bounce_owner_depth > 0 &&
        s_lle_master_deadline != 0 &&
        g_master_cycles >= s_lle_master_deadline;
    if (reached) {
        s_lle_next_unwind_is_deadline = 1;
        static int fired = -1;
        if (fired < 0) fired = getenv("SNESRECOMP_DEADLINE_DIAG") ? 0 : 1000;
        if (fired < 4) {
            fired++;
            fprintf(stderr, "[deadline_diag] FIRED master=%llu deadline=%llu "
                    "sched=%d bounce=%d S=%04X X=%04X Y=%04X "
                    "DB=%02X D=%04X PB=%02X m=%u x=%u\n",
                    (unsigned long long)g_master_cycles,
                    (unsigned long long)s_lle_master_deadline,
                    s_lle_sched_depth, s_interp_bounce_owner_depth,
                    (unsigned)cpu_S(), (unsigned)cpu_X(), (unsigned)cpu_Y(),
                    (unsigned)cpu_DB(), (unsigned)cpu_D(), (unsigned)cpu_PB(),
                    (unsigned)cpu_m_flag(), (unsigned)cpu_x_flag());
        }
    }
    return reached;
}

/* ── the Blue thread (blue_thread.c) ─────────────────────────────────────── */

/* The bridge's host nesting state: which interpreter/scheduler frames and
 * paired bounces are live on the host stack. A paused Blue thread keeps its
 * own while the driver runs interrupts on the run-start state. */
typedef struct {
    int sched_depth, unwind_active, unwind_owner_depth, unwind_is_deadline;
    int next_unwind_is_deadline, bridge_depth, bounce_owner_depth;
    int owner_exit_valid, owner_is_scheduler, bounce_recomp_base;
    int apu_driving, idle_poll_now, bus_timing_active;
    uint32_t sched_yield_pc, unwind_pc24, wlog_pc24;
    uint16_t sched_flag_addr, owner_exit_s;
    uint8_t sched_flag_value;
} InterpBridgeNest;

size_t interp_bridge_nest_size(void) { return sizeof(InterpBridgeNest); }

void interp_bridge_nest_save(void *out) {
    InterpBridgeNest *n = (InterpBridgeNest *)out;
    n->sched_depth = s_lle_sched_depth;
    n->unwind_active = s_lle_unwind_active;
    n->unwind_owner_depth = s_lle_unwind_owner_depth;
    n->unwind_is_deadline = s_lle_unwind_is_deadline;
    n->next_unwind_is_deadline = s_lle_next_unwind_is_deadline;
    n->bridge_depth = s_interp_bridge_depth;
    n->bounce_owner_depth = s_interp_bounce_owner_depth;
    n->owner_exit_valid = s_interp_owner_exit_valid;
    n->owner_is_scheduler = s_interp_owner_is_scheduler;
    n->bounce_recomp_base = s_interp_bounce_recomp_base;
    n->apu_driving = g_interp_apu_driving;
    n->idle_poll_now = s_idle_poll_now;
    n->bus_timing_active = s_interp_bus_timing_active;
    n->sched_yield_pc = s_sched_yield_pc;
    n->unwind_pc24 = s_lle_unwind_pc24;
    n->wlog_pc24 = g_interp_wlog_pc24;
    n->sched_flag_addr = s_sched_yield_flag_addr;
    n->owner_exit_s = s_interp_owner_exit_s;
    n->sched_flag_value = s_sched_yield_flag_value;
}

void interp_bridge_nest_load(const void *in) {
    const InterpBridgeNest *n = (const InterpBridgeNest *)in;
    s_lle_sched_depth = n->sched_depth;
    s_lle_unwind_active = n->unwind_active;
    s_lle_unwind_owner_depth = n->unwind_owner_depth;
    s_lle_unwind_is_deadline = n->unwind_is_deadline;
    s_lle_next_unwind_is_deadline = n->next_unwind_is_deadline;
    s_interp_bridge_depth = n->bridge_depth;
    s_interp_bounce_owner_depth = n->bounce_owner_depth;
    s_interp_owner_exit_valid = n->owner_exit_valid;
    s_interp_owner_is_scheduler = n->owner_is_scheduler;
    s_interp_bounce_recomp_base = n->bounce_recomp_base;
    g_interp_apu_driving = n->apu_driving;
    s_idle_poll_now = n->idle_poll_now;
    s_interp_bus_timing_active = n->bus_timing_active;
    s_sched_yield_pc = n->sched_yield_pc;
    s_lle_unwind_pc24 = n->unwind_pc24;
    g_interp_wlog_pc24 = n->wlog_pc24;
    s_sched_yield_flag_addr = n->sched_flag_addr;
    s_interp_owner_exit_s = n->owner_exit_s;
    s_sched_yield_flag_value = n->sched_flag_value;
}

/* Generated code's deadline check (every block and function entry). Without
 * a Blue thread this is interp_bridge_lle_master_deadline_reached: 1 sends the
 * code down its yield-unwind path. On a Blue thread the code pauses here
 * instead, leaving what the unwind would leave for the driver (the resume
 * PC, the APU flush, a current beam), and continues (0) when the driver
 * resumes this PC. */
int interp_bridge_lle_deadline_pause(CpuState *cpu, uint32_t resume_pc24) {
#if SNESRECOMP_BLUE_THREAD
    /* A block entry is Blue's safe point: honour a switch request (Red's
     * doorbell sets the run flag) by yielding to Green, which runs its
     * service and hands the CPU straight back (blue_thread.h). */
    if (__builtin_expect(run_flags() & RUN_FLAG_WANT_GREEN, 0) && blue_is_current()) blue_yield();
#endif
    if (!interp_bridge_lle_master_deadline_reached(cpu)) return 0;
#if SNESRECOMP_BLUE_THREAD
    if (blue_is_current()) {
        s_lle_next_unwind_is_deadline = 0;
        lle_resume_set(resume_pc24 & 0xFFFFFFu, INTERP_RESUME_SITE_DEADLINE_UNWIND, cpu_S());
        bridge_apu_flush(cpu);
        bridge_beam_catchup(cpu);
        if (blue_pause(resume_pc24 & 0xFFFFFFu, cpu_S())) {
            /* As a fresh run would: the driver moved the beam and may have
             * changed the cartridge mapping. */
#if SNESRECOMP_LAZY_BEAM
            s_beam_next_event = 0;
            BRIDGE_LEAN_EVENT_RESET();
#endif
            cpu_fast_map_validate();
            return 0;
        }
        s_lle_next_unwind_is_deadline = 1;   /* the driver wants the unwind */
    }
#endif
    return 1;
}

RecompReturn interp_bridge_lle_yield_unwind(CpuState *cpu, uint32 resume_pc24) {
    /* DIAGNOSTIC (SNESRECOMP_TRAP_YIELD=<lo>-<hi> hex pc24 range): print every
     * LLE yield unwind whose resume PC falls in the range, with the live guest
     * S and the function that yielded. A yield mid-body returns the unwind
     * sentinel, which every caller propagates as `return _r - 1` — so a yield
     * deep in a call chain makes each ancestor exit without its epilogue. This
     * names the originating block. Env-gated, zero cost when unset. */
    {
        static int s_ty_init = 0;
        static unsigned long s_ty_lo = 0, s_ty_hi = 0;
        if (!s_ty_init) {
            s_ty_init = 1;
            const char *e = getenv("SNESRECOMP_TRAP_YIELD");
            if (!e || sscanf(e, "%lx-%lx", &s_ty_lo, &s_ty_hi) != 2) {
                s_ty_lo = 1; s_ty_hi = 0;   /* empty range = disabled */
            }
        }
        if (s_ty_lo <= s_ty_hi &&
            (unsigned long)(resume_pc24 & 0xFFFFFFu) >= s_ty_lo &&
            (unsigned long)(resume_pc24 & 0xFFFFFFu) <= s_ty_hi) {
            extern int snes_frame_counter;
            extern const char *g_last_recomp_func;
            fprintf(stderr,
                "[trap-yield] f%d resume=$%06X S=$%04X func=%s deadline=%d depth=%d\n",
                snes_frame_counter, (unsigned)(resume_pc24 & 0xFFFFFFu),
                (unsigned)cpu_S(),
                g_last_recomp_func ? g_last_recomp_func : "?",
                (int)s_lle_next_unwind_is_deadline,
                (int)s_interp_bounce_owner_depth);
            fflush(stderr);
        }
    }
    (void)cpu;
    /* A JMP-reached primitive (task-die / scheduler-dispatch) arrives via a
     * gen tail-call that armed a tailcall return context for a callee that
     * never takes it (the hle wrapper has no prologue). Swallow it here so
     * the NEXT emitted function entered (the next bounce) can't adopt a
     * stale _entry_s/_hrv. */
    cpu_take_tailcall_return_context(NULL, NULL);
    lle_unwind_arm(resume_pc24, s_interp_bounce_owner_depth,
                   s_lle_next_unwind_is_deadline,
                   INTERP_RESUME_SITE_YIELD_PRIMITIVE, cpu ? cpu_S() : 0);
    s_lle_next_unwind_is_deadline = 0;
    return (RecompReturn)RECOMP_RETURN_LLE_UNWIND_BASE;
}

int interp_bridge_has_direct_paired_bounce(void) {
    if (s_interp_bounce_owner_depth <= 0)
        return 0;
    if (s_interp_bounce_recomp_base < 0 ||
        g_recomp_stack_top <= s_interp_bounce_recomp_base + 1)
        return 1;

    /* A generated root may reach its terminal return through one or more
     * architectural tail transfers. Those transfers add host frames, but
     * every callee inherits the root's _entry_s watermark; semantically they
     * are still the direct paired bounce owned by the active interpreter.
     *
     * A real nested JSR/JSL has a lower entry S and therefore fails this
     * test. Its rewritten return continues to use the compiled-ancestor
     * SKIP path, while a pure tail chain is handed back to the interpreter. */
    const int base = s_interp_bounce_recomp_base;
    const uint16_t root_entry_s = g_cpu_entry_s[base];
    for (int i = base + 1; i < g_recomp_stack_top; i++) {
        if (g_cpu_entry_s[i] != root_entry_s)
            return 0;
    }
    return 1;
}

int interp_bridge_return_targets_owner(uint16 ret_s, uint16 post_s) {
    if (s_interp_bounce_owner_depth <= 0 ||
        s_interp_bounce_recomp_base < 0 ||
        !s_interp_owner_exit_valid)
        return 0;

    const int base = s_interp_bounce_recomp_base;
    if (base >= g_recomp_stack_top)
        return 0;

    /* A generated child can manually discard enough guest-stack data that its
     * final RTS/RTL returns past the generated bounce root and into a caller
     * that is currently being interpreted. That caller has no entry in
     * g_cpu_entry_s[], so the ordinary compiled-ancestor lookup cannot name
     * it. The real continuation is the PC just popped by the return; the
     * caller uses this predicate to arm the existing LLE unwind sentinel and
     * hand that PC back to the owning interpreter.
     *
     * Require both boundaries:
     *   1. ret_s is shallower than the generated bounce root, proving that the
     *      popped frame is not owned by any frame in this bounce; and
     *   2. post_s has not crossed above the interpreter run's exit watermark,
     *      proving the continuation still belongs to this interpreter rather
     *      than to a compiled ancestor outside it.
     *
     * The 65816 stack grows downward; a small positive unsigned delta means
     * "shallower", while zero/large deltas remain at or below the watermark. */
    const uint16 root_delta = (uint16)(ret_s - g_cpu_entry_s[base]);
    if (root_delta == 0 || root_delta >= 0x8000u)
        return 0;

    return !interp_owner_crossed(post_s);
}

void interp_bridge_set_lle_bounce_exclusions(const uint32 *targets,
                                              size_t count) {
    if (count > sizeof(s_lle_bounce_exclusions) /
                    sizeof(s_lle_bounce_exclusions[0]))
        count = sizeof(s_lle_bounce_exclusions) /
                sizeof(s_lle_bounce_exclusions[0]);
    s_lle_bounce_exclusion_count = count;
    for (size_t i = 0; i < count; i++)
        s_lle_bounce_exclusions[i] = targets[i] & 0xFFFFFFu;
}

/* Yield-mode bounce switch. Env SNESRECOMP_LLE_BOUNCE overrides; the build
 * default comes from SNESRECOMP_LLE_BOUNCE_DEFAULT so an immature variant
 * can ship interpret-everything while its cfg is enriched (Rockman X JP:
 * its auto-discovered compiled bodies have never passed a fixes pass, and
 * the bounced-vs-interpreted differential splits wholesale at cp2 — bounce
 * stays off there until the tier-2 loop matures the cfg). Rich validated
 * cfgs default ON — compiled task bodies are the point. The env is also the
 * co-sim differential lever: bounced (=1) vs interpreted (=0) must be
 * guest-state bit-exact; any persistent split is a recompiler bug. */
#ifndef SNESRECOMP_LLE_BOUNCE_DEFAULT
#define SNESRECOMP_LLE_BOUNCE_DEFAULT 1
#endif
static int s_scheduler_aot_policy = -1;
void interp_bridge_set_scheduler_aot_policy(int enabled) {
    s_scheduler_aot_policy = enabled < 0 ? -1 : enabled != 0;
}
static int lle_yield_bounce_enabled(void) {
    if (s_scheduler_aot_policy >= 0) return s_scheduler_aot_policy;
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("SNESRECOMP_LLE_BOUNCE");
        v = (e && e[0]) ? (e[0] != '0') : SNESRECOMP_LLE_BOUNCE_DEFAULT;
    }
    return v;
}

/* Target-scoped LLE differential: keep the rich scheduler/AOT bounce enabled
 * globally while forcing one suspect call through the byte interpreter.
 * Value is a hex PC24 (LoROM mirrors compare equal). */
static int lle_bounce_target_excluded(uint32_t target_pc24) {
    static int s_init;
    static uint32_t s_target = 0xFFFFFFFFu;
    if (!s_init) {
        const char *v = getenv("SNESRECOMP_LLE_INTERP_TARGET");
        if (v && *v)
            s_target = (uint32_t)strtoul(v, NULL, 16) & 0xFFFFFFu;
        ensure_interp_file_targets_loaded();
        s_init = 1;
    }
    if (s_target != 0xFFFFFFFFu &&
        (target_pc24 & 0x7FFFFFu) == (s_target & 0x7FFFFFu))
        return 1;
    for (size_t i = 0; i < s_lle_bounce_exclusion_count; i++) {
        if ((target_pc24 & 0x7FFFFFu) ==
            (s_lle_bounce_exclusions[i] & 0x7FFFFFu))
            return 1;
    }
    if (s_interp_file_count) {
        uint32_t key = target_pc24 & 0xFFFFFFu;
        if (bsearch(&key, s_interp_file_targets, s_interp_file_count,
                    sizeof key, interp_file_target_cmp))
            return 1;
    }
    return 0;
}

/* Safety cap: a coverage gap must never wedge the host in an unbounded loop.
 * A real self-contained routine is thousands–tens-of-thousands of steps; a
 * bail means the interpreted routine didn't terminate (an infinite loop —
 * e.g. a garbage indirect target from upstream-corrupted state, as the
 * $0FE8B7 / JMP ($0012)=$FFFF investigation showed). Default 2M is well clear
 * of any real routine while keeping a bail's freeze short; tunable via
 * SNESRECOMP_INTERP_STEP_CAP. (A proper fix detects the tight repeating-PC
 * loop and bails early — future work.) */
static long interp_step_cap(void) {
    static long v = 0;
    if (v == 0) {
        const char *e = getenv("SNESRECOMP_INTERP_STEP_CAP");
        v = e ? atol(e) : 2000000L;
        if (v < 1000) v = 1000;
    }
    return v;
}

/* Opt-in diagnostic (SNESRECOMP_INTERP_TRACE=1): on a step-cap BAIL, dump the
 * entry path + the loop the interpreter was stuck in, so we can classify a
 * bail as hardware-wait spin vs wrong-target vs mis-decode. Off by default. */
typedef struct { uint32_t pc; uint8_t op; } ITraceEnt;
static int itrace_enabled(void) {
    static int v = -1;
    if (v < 0) v = getenv("SNESRECOMP_INTERP_TRACE") ? 1 : 0;
    return v;
}
static void itrace_dump(uint32_t entry, const ITraceEnt *head, int nhead,
                        const ITraceEnt *ring, long total) {
    fprintf(stderr, "[interp_trace] BAIL entry=$%06X total_steps=%ld\n",
            entry, total);
    fprintf(stderr, "[interp_trace] entry path:\n");
    for (int i = 0; i < nhead; i++)
        fprintf(stderr, "    [%d] $%06X op=$%02X\n", i, head[i].pc, head[i].op);
    /* Last 48 steps = the loop it is stuck in. */
    long start = total > 48 ? total - 48 : 0;
    fprintf(stderr, "[interp_trace] last %ld steps (the spin):\n", total - start);
    for (long i = start; i < total; i++) {
        const ITraceEnt *e = &ring[i & 255];
        fprintf(stderr, "    $%06X op=$%02X\n", e->pc, e->op);
    }
}

/* ── Always-on global interp step ring ─────────────────────────────────
 * The per-run head[]/ring[] above are stack locals — invisible to a
 * post-mortem or halt fired mid-run. This ring records EVERY interpreted
 * step (pc, op, sp, frame) continuously so a late observer can read the
 * interpreter's recent control flow backward (ring-buffer doctrine: no
 * arm-then-capture). 8192 entries ≈ several frames of pure-interp code. */
#ifndef ITRACE_RECENT_LEN
#define ITRACE_RECENT_LEN 8192
#endif
typedef struct { uint32_t pc; int32_t frame; uint16_t sp; uint8_t op; uint8_t pad; } ITraceRecentEnt;
static ITraceRecentEnt g_itrace_recent[ITRACE_RECENT_LEN];
static uint64_t g_itrace_recent_n = 0;

void interp_bridge_dump_recent_steps(int n, FILE *out) {
    if (!out) out = stderr;
    if (n <= 0 || (uint64_t)n > g_itrace_recent_n) n = (int)(g_itrace_recent_n < ITRACE_RECENT_LEN
                                                            ? g_itrace_recent_n : ITRACE_RECENT_LEN);
    if ((uint64_t)n > g_itrace_recent_n) n = (int)g_itrace_recent_n;
    fprintf(out, "[interp_recent] last %d interp steps (of %llu total):\n",
            n, (unsigned long long)g_itrace_recent_n);
    for (int i = n; i >= 1; i--) {
        const ITraceRecentEnt *e =
            &g_itrace_recent[(g_itrace_recent_n - (uint64_t)i) & (ITRACE_RECENT_LEN - 1)];
        fprintf(out, "  f%-6d $%06X op=%02X sp=%04X\n", e->frame, e->pc, e->op, e->sp);
    }
}

/* ── Always-on interpreter control-flow edge ring ──────────────────────
 * The step ring above answers "what ran last", which stops being useful the
 * moment the guest spins: 8192 steps of a two-instruction poll leave nothing
 * of the path that reached it, and a bail or halt reports only the spin.
 * This ring records control transfers instead -- a taken branch, a jump, a
 * call, a return, a BRK/COP vector, an interrupt or resume landing, a bounce
 * into compiled code, an entry into the bridge -- and folds a transfer that
 * repeats one of the last INTERP_EDGE_FOLD records into that record's count.
 * A spin costs one record per distinct transfer in its loop however long it
 * runs, so the arrival stays readable after the fact.
 *
 * Questions previously answered by arming a catch before the run (dump the
 * ring at the first / nth arrival at a PC; dump it when execution first
 * fetches from register or open-bus space) are queries over this ring: an
 * arrival is an edge whose to_pc24 is that PC. Debug-server `interp_edges`
 * filters it; halts and traps dump its tail.
 *
 * Detection is by discontinuity, so it needs no per-opcode hooks: each step
 * knows where the previous opcode would have fallen through to, and a PC
 * anywhere else is an edge from that opcode. */
#ifndef INTERP_EDGE_RING_LEN
#define INTERP_EDGE_RING_LEN 16384
#endif
#define INTERP_EDGE_FOLD 8
static InterpEdge g_interp_edges[INTERP_EDGE_RING_LEN];
static uint64_t g_interp_edges_n = 0;

/* 65816 instruction length at M=1/X=1; the eight accumulator immediates grow
 * by one when M=0 and the four index immediates when X=0. Generated from
 * recompiler/snes65816.py's opcode table. */
static const uint8_t k_interp_op_len[256] = {
    2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4,  /* 0_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,  /* 1_ */
    3, 2, 4, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4,  /* 2_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,  /* 3_ */
    1, 2, 2, 2, 3, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4,  /* 4_ */
    2, 2, 2, 2, 3, 2, 2, 2, 1, 3, 1, 1, 4, 3, 3, 4,  /* 5_ */
    1, 2, 3, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4,  /* 6_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,  /* 7_ */
    2, 2, 3, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4,  /* 8_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,  /* 9_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4,  /* A_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,  /* B_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4,  /* C_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,  /* D_ */
    2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4,  /* E_ */
    2, 2, 2, 2, 3, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,  /* F_ */
};

static unsigned interp_op_len(uint8_t op, int mf, int xf) {
    unsigned len = k_interp_op_len[op];
    if (!mf && (op & 0x1F) == 0x09) len++;          /* ORA/AND/EOR/ADC/BIT/LDA/CMP/SBC #imm */
    if (!xf && (op == 0xA0 || op == 0xA2 || op == 0xC0 || op == 0xE0)) len++;
    return len;
}

/* Where an opcode that does not transfer control falls through to. Program
 * counter increments wrap within the bank on the 65816. */
static uint32_t interp_fallthrough_pc(uint32_t pc24, uint8_t op, int mf, int xf) {
    return (pc24 & 0xFF0000u) |
           (uint16_t)((uint16_t)pc24 + interp_op_len(op, mf, xf));
}

static uint8_t interp_edge_kind_for_op(uint8_t op) {
    switch (op) {
    case 0x10: case 0x30: case 0x50: case 0x70: case 0x90: case 0xB0:
    case 0xD0: case 0xF0: case 0x80: case 0x82: return INTERP_EDGE_BRANCH;
    case 0x4C: case 0x5C: case 0x6C: case 0x7C: case 0xDC: return INTERP_EDGE_JUMP;
    case 0x20: case 0x22: case 0xFC: return INTERP_EDGE_CALL;
    case 0x60: case 0x6B: case 0x40: return INTERP_EDGE_RETURN;
    case 0x00: case 0x02: return INTERP_EDGE_VECTOR;
    default: return INTERP_EDGE_EXTERNAL;
    }
}

static void interp_edge_note(uint32_t from_pc24, uint32_t to_pc24,
                             uint8_t kind, uint8_t op, uint16_t sp) {
    extern int snes_frame_counter;
    from_pc24 &= 0xFFFFFFu;
    to_pc24 &= 0xFFFFFFu;
    const uint64_t n = g_interp_edges_n;
    const uint64_t back = n < INTERP_EDGE_FOLD ? n : INTERP_EDGE_FOLD;
    for (uint64_t i = 1; i <= back; i++) {
        InterpEdge *e = &g_interp_edges[(n - i) & (INTERP_EDGE_RING_LEN - 1)];
        if (e->to_pc24 == to_pc24 && e->from_pc24 == from_pc24 &&
            e->kind == kind) {
            e->count++;
            e->last_frame = snes_frame_counter;
            return;
        }
    }
    InterpEdge *e = &g_interp_edges[n & (INTERP_EDGE_RING_LEN - 1)];
    e->from_pc24 = from_pc24;
    e->to_pc24 = to_pc24;
    e->first_frame = e->last_frame = snes_frame_counter;
    e->count = 1;
    e->sp = sp;
    e->kind = kind;
    e->op = op;
    g_interp_edges_n = n + 1;
}

uint64_t interp_bridge_edge_total(void) { return g_interp_edges_n; }
int interp_bridge_edge_capacity(void) { return INTERP_EDGE_RING_LEN; }
int interp_bridge_edge_get(uint64_t seq, InterpEdge *out) {
    if (!out || seq >= g_interp_edges_n ||
        g_interp_edges_n - seq > INTERP_EDGE_RING_LEN)
        return 0;
    *out = g_interp_edges[seq & (INTERP_EDGE_RING_LEN - 1)];
    return 1;
}

const char *interp_bridge_edge_kind_name(int kind) {
    static const char *const names[INTERP_EDGE_KIND_COUNT] = {
        "?", "branch", "jump", "call", "return", "vector", "external",
        "aot_call", "entry",
    };
    return (kind > 0 && kind < INTERP_EDGE_KIND_COUNT) ? names[kind] : "?";
}

void interp_bridge_dump_recent_edges(int n, FILE *out) {
    if (!out) out = stderr;
    const uint64_t have = g_interp_edges_n < INTERP_EDGE_RING_LEN
                              ? g_interp_edges_n : INTERP_EDGE_RING_LEN;
    if (n <= 0 || (uint64_t)n > have) n = (int)have;
    fprintf(out, "[interp_edges] last %d control transfers (of %llu recorded):\n",
            n, (unsigned long long)g_interp_edges_n);
    for (uint64_t seq = g_interp_edges_n - (uint64_t)n; seq < g_interp_edges_n; seq++) {
        const InterpEdge *e = &g_interp_edges[seq & (INTERP_EDGE_RING_LEN - 1)];
        fprintf(out, "  f%-6d..%-6d %-8s $%06X -> $%06X op=%02X sp=%04X x%u\n",
                e->first_frame, e->last_frame,
                interp_bridge_edge_kind_name(e->kind),
                (unsigned)e->from_pc24, (unsigned)e->to_pc24, e->op,
                (unsigned)e->sp, (unsigned)e->count);
    }
}

void interp_bridge_dump_recent(int n, FILE *out) {
    interp_bridge_dump_recent_steps(n, out);
    interp_bridge_dump_recent_edges(n / 4 > 0 ? n / 4 : n, out);
    interp_bridge_dump_resume_ring(64, out);
}

/* Install the ring dump as cpu_state.c's halt-path hook (explicit hook, not
 * a PE weak symbol — see cpu_state.c). Runs at image load.
 *
 * __attribute__((constructor)) is a GCC/Clang extension; MSVC rejects it
 * outright ("syntax error: missing ')' before '('"), which broke every target
 * that compiles this file. MSVC's equivalent is a function pointer placed in
 * the .CRT$XCU section, which the CRT walks before main(). */
static void itrace_install_dump_hook(void);
__attribute__((constructor))
static void itrace_install_dump_hook(void)
{
    g_interp_recent_dump_hook = interp_bridge_dump_recent;
}

/* Tier-2 coverage table (definitions below, § gap manifest): shared by the
 * tier-down entries AND the in-bridge gap recorders in the core loop. */
enum { TIER2_KIND_DISPATCH = 0, TIER2_KIND_INDIRECT_GOTO = 1,
       TIER2_KIND_BANK_MISS = 2,
       /* In-bridge sightings (recorded as observations — they are observations,
        * not bounded runs): a JSR/JSL/JSR(abs,X) whose target has no compiled
        * variant for the live (m,x) (the interp runs it inline), and an
        * indirect JMP/JML landing with no compiled variant (JMP arrivals are
        * never bounced). Together these are the cfg-enrichment worklist for
        * minimal-cfg variants (Rockman X JP): tools/tier2_ingest.py folds
        * their targets into `func` directives, the next regen compiles them,
        * and the bridge then bounces instead of interpreting. */
       TIER2_KIND_CALL_GAP = 3, TIER2_KIND_GOTO_GAP = 4 };
static void tier2_record(uint32_t site, uint32_t target, uint8_t mx,
                         uint8_t kind, int clean);
static uint8_t tier2_entry_mx(const CpuState *cpu);

/* Core: interpret from entry_pc24 until an RTS/RTL leaves cpu->S strictly
 * above `s_exit` (the routine returned to its caller). `s_exit` is the FRAME
 * BASE to unwind to — for a tail-dispatch / PEA+JMP re-interpret it is the
 * enclosing function's _entry_s, NOT the current cpu->S (a PEA may have pushed
 * a return below entry, and the target's RTS-to-PEA must NOT end the bridge). */
/* yield_pc != 0 selects "cooperative-loop" mode: the interpreted routine is an
 * infinite loop (e.g. MMX's $8099 task scheduler) that never returns — it only
 * yields when it reaches yield_pc with the vblank flag at yield_flag_addr
 * cleared (0), i.e. it is about to block waiting for the next NMI. In this mode
 * the return-past-entry watermark exit is DISABLED, because such loops reset
 * their own stack (MMX: LDX #$02FF; TXS at $8099), which would otherwise trip
 * the is_ret watermark on the first task RTS. */
#ifdef N64_INTERP_REPORT
/* Measurement builds (n64 EXTRA_CFLAGS=-DN64_INTERP_REPORT): interpreted
 * CPU cycles by guest PC and by the routine the interpreter was entered for
 * (with M/X), dumped by interp_report_dump (the n64 host, every 300
 * frames): which code runs interpreted, and from which entries. */
typedef struct { uint32_t key; uint32_t cycles; } InterpRepEnt;
enum { kInterpRepPc = 16384, kInterpRepEntry = 4096 };
static InterpRepEnt s_rep_pc[kInterpRepPc], s_rep_entry[kInterpRepEntry];
static uint32_t s_rep_total, s_rep_lost, s_rep_insns, s_rep_calls;
static uint64_t s_rep_ticks;
static void interp_rep_add(InterpRepEnt *t, uint32_t cap, uint32_t key, uint32_t cyc) {
    uint32_t h = (key * 2654435761u) & (cap - 1);
    for (uint32_t i = 0; i < 64; i++) {
        InterpRepEnt *e = &t[(h + i) & (cap - 1)];
        if (e->key == key + 1) { e->cycles += cyc; return; }
        if (!e->key) { e->key = key + 1; e->cycles = cyc; return; }
    }
    s_rep_lost += cyc;
}
static void interp_rep_top(const char *what, InterpRepEnt *t, uint32_t cap, int n) {
    extern void n64_platform_log(const char *fmt, ...);
    for (int k = 0; k < n; k++) {
        uint32_t best = 0, bi = 0;
        for (uint32_t i = 0; i < cap; i++) if (t[i].cycles > best) { best = t[i].cycles; bi = i; }
        if (!best) break;
        const uint32_t key = t[bi].key - 1;
        n64_platform_log("[interp-%s] %06lx m%u x%u %lu cycles (%lu.%lu%%)\n", what,
                         (unsigned long)(key & 0xffffff), (unsigned)(key >> 25) & 1, (unsigned)(key >> 24) & 1,
                         (unsigned long)best, (unsigned long)((uint64_t)best * 100 / s_rep_total),
                         (unsigned long)((uint64_t)best * 1000 / s_rep_total % 10));
        t[bi].cycles = 0;
    }
}
void interp_report_dump(void) {
    extern void n64_platform_log(const char *fmt, ...);
    if (!s_rep_total) return;
    n64_platform_log("[interp-total] %lu cycles interpreted, %lu not tabled; %lu instructions, %lu entries, "
                     "%lu us inside (nested compiled bodies included)\n", (unsigned long)s_rep_total,
                     (unsigned long)s_rep_lost, (unsigned long)s_rep_insns, (unsigned long)s_rep_calls,
                     (unsigned long)(s_rep_ticks * 8 / 375));
    s_rep_insns = s_rep_calls = 0; s_rep_ticks = 0;
    interp_rep_top("entry", s_rep_entry, kInterpRepEntry, 60);
    interp_rep_top("pc", s_rep_pc, kInterpRepPc, 80);
    memset(s_rep_pc, 0, sizeof s_rep_pc);
    memset(s_rep_entry, 0, sizeof s_rep_entry);
    s_rep_total = s_rep_lost = 0;
}
#endif

#ifdef N64_JIT_REPORT
/* Measurement builds (-DN64_JIT_REPORT, with N64_INTERP_REPORT): what a
 * 65816 translator inside this loop would get to work with. The interpreted
 * instruction stream is cut into the straight-line runs a block could hold:
 * a run ends after an instruction that transfers control or changes the
 * register widths, and before one that touches anything but plain RAM/ROM
 * (that instruction stays interpreted). Reported every 300 frames: the
 * share of instructions by run length, how many distinct run starts cover
 * the stream, and the opcode mix. */
enum { kJrBlocks = 8192 };
static InterpRepEnt s_jr_block[kJrBlocks];
static uint32_t s_jr_op[256], s_jr_len[6], s_jr_runs, s_jr_insns, s_jr_slow_ops, s_jr_lost;
static uint32_t s_jr_start, s_jr_cur;
static const uint8_t k_jr_ends[256] = {
    [0x00] = 1, [0x02] = 1, [0x10] = 1, [0x30] = 1, [0x50] = 1, [0x70] = 1, [0x80] = 1, [0x82] = 1,
    [0x90] = 1, [0xB0] = 1, [0xD0] = 1, [0xF0] = 1, [0x20] = 1, [0x22] = 1, [0xFC] = 1, [0x60] = 1,
    [0x6B] = 1, [0x40] = 1, [0x4C] = 1, [0x5C] = 1, [0x6C] = 1, [0x7C] = 1, [0xDC] = 1, [0xC2] = 1,
    [0xE2] = 1, [0x28] = 1, [0xFB] = 1, [0xCB] = 1, [0xDB] = 1, [0x44] = 1, [0x54] = 1,
};
static void jr_close(void) {
    if (!s_jr_cur) return;
    const uint32_t n = s_jr_cur;
    s_jr_len[n == 1 ? 0 : n < 4 ? 1 : n < 8 ? 2 : n < 16 ? 3 : n < 32 ? 4 : 5] += n;
    s_jr_runs++;
    uint32_t h = (s_jr_start * 2654435761u) & (kJrBlocks - 1), i;
    for (i = 0; i < 64; i++) {
        InterpRepEnt *e = &s_jr_block[(h + i) & (kJrBlocks - 1)];
        if (e->key == s_jr_start + 1) { e->cycles += n; break; }
        if (!e->key) { e->key = s_jr_start + 1; e->cycles = n; break; }
    }
    if (i == 64) s_jr_lost += n;
    s_jr_cur = 0;
}
static void jr_step(uint32_t key, uint8_t op, int first) {
    s_jr_insns++;
    s_jr_op[op]++;
    if (first) jr_close();
    if (s_jr_slow) {            /* stays interpreted; cuts the run before it */
        s_jr_slow = 0;
        s_jr_slow_ops++;
        jr_close();
        return;
    }
    if (!s_jr_cur) s_jr_start = key;
    s_jr_cur++;
    if (k_jr_ends[op]) jr_close();
}
static int jr_cmp(const void *a, const void *b) {
    const uint32_t x = ((const InterpRepEnt *)a)->cycles, y = ((const InterpRepEnt *)b)->cycles;
    return x < y ? 1 : x > y ? -1 : 0;
}
void jit_report_dump(void) {
    extern void n64_platform_log(const char *fmt, ...);
    static const char *const names[6] = { "1", "2-3", "4-7", "8-15", "16-31", "32+" };
    if (!s_jr_insns) return;
    jr_close();
    n64_platform_log("[jit] %lu instructions, %lu runs (%lu.%lu per run); %lu.%lu%% touch I/O and stay interpreted\n",
                     (unsigned long)s_jr_insns, (unsigned long)s_jr_runs,
                     (unsigned long)((s_jr_insns - s_jr_slow_ops) / (s_jr_runs ? s_jr_runs : 1)),
                     (unsigned long)((uint64_t)(s_jr_insns - s_jr_slow_ops) * 10 / (s_jr_runs ? s_jr_runs : 1) % 10),
                     (unsigned long)((uint64_t)s_jr_slow_ops * 100 / s_jr_insns),
                     (unsigned long)((uint64_t)s_jr_slow_ops * 1000 / s_jr_insns % 10));
    for (int k = 0; k < 6; k++)
        n64_platform_log("[jit] runs of %s instructions: %lu.%lu%% of instructions\n", names[k],
                         (unsigned long)((uint64_t)s_jr_len[k] * 100 / s_jr_insns),
                         (unsigned long)((uint64_t)s_jr_len[k] * 1000 / s_jr_insns % 10));
    qsort(s_jr_block, kJrBlocks, sizeof s_jr_block[0], jr_cmp);
    {
        uint32_t starts = 0, acc = 0, n50 = 0, n90 = 0, n99 = 0;
        const uint32_t tot = s_jr_insns - s_jr_slow_ops;
        for (uint32_t i = 0; i < kJrBlocks && s_jr_block[i].cycles; i++) {
            starts++;
            acc += s_jr_block[i].cycles;
            if (!n50 && (uint64_t)acc * 100 >= (uint64_t)tot * 50) n50 = starts;
            if (!n90 && (uint64_t)acc * 100 >= (uint64_t)tot * 90) n90 = starts;
            if (!n99 && (uint64_t)acc * 100 >= (uint64_t)tot * 99) n99 = starts;
        }
        n64_platform_log("[jit] %lu distinct run starts (%lu instructions not tabled); 50%% of instructions in %lu, "
                         "90%% in %lu, 99%% in %lu\n", (unsigned long)starts, (unsigned long)s_jr_lost,
                         (unsigned long)n50, (unsigned long)n90, (unsigned long)n99);
        for (int i = 0; i < 12 && s_jr_block[i].cycles; i++)
            n64_platform_log("[jit-run] %06lx m%u x%u %lu instructions\n",
                             (unsigned long)((s_jr_block[i].key - 1) & 0xffffff),
                             (unsigned)((s_jr_block[i].key - 1) >> 25) & 1, (unsigned)((s_jr_block[i].key - 1) >> 24) & 1,
                             (unsigned long)s_jr_block[i].cycles);
    }
    for (int k = 0; k < 24; k++) {
        int b = 0;
        for (int i = 1; i < 256; i++) if (s_jr_op[i] > s_jr_op[b]) b = i;
        if (!s_jr_op[b]) break;
        n64_platform_log("[jit-op] %02x %lu.%lu%%\n", b, (unsigned long)((uint64_t)s_jr_op[b] * 100 / s_jr_insns),
                         (unsigned long)((uint64_t)s_jr_op[b] * 1000 / s_jr_insns % 10));
        s_jr_op[b] = 0;
    }
    memset(s_jr_block, 0, sizeof s_jr_block);
    memset(s_jr_op, 0, sizeof s_jr_op);
    memset(s_jr_len, 0, sizeof s_jr_len);
    s_jr_runs = s_jr_insns = s_jr_slow_ops = s_jr_lost = 0;
}
#endif

#ifdef SNESRECOMP_INTERP_PROFILE
/* Dev-only per-PC histogram of interpreted steps. Compiled ONLY when the
 * cosim toolchain passes -DSNESRECOMP_INTERP_PROFILE; production builds
 * (2.Beta / 1.Release) never define it, so they are byte-identical in
 * behavior. Dumps the top PCs to stderr at exit. */
#define PROFILE_HIST_CAP 65536
uint64_t g_interp_total_steps = 0;
typedef struct { uint32_t pc24; uint64_t n; double ms; } InterpHistEnt;
static InterpHistEnt s_interp_hist[PROFILE_HIST_CAP];
static long s_interp_prof_start = -1;
static long s_interp_prof_end = -1;
static long s_interp_ppu_start_frame = -1;   /* bracket for per-frame PPU split */
static void interp_hist_add(uint32_t pc24) {
    uint32_t h = (pc24 * 2654435761u) & (PROFILE_HIST_CAP - 1);
    for (unsigned i = 0; i < PROFILE_HIST_CAP; i++) {
        uint32_t idx = (h + i) & (PROFILE_HIST_CAP - 1);
        if (s_interp_hist[idx].pc24 == pc24) { s_interp_hist[idx].n++; return; }
        if (s_interp_hist[idx].pc24 == 0 && s_interp_hist[idx].n == 0) {
            s_interp_hist[idx].pc24 = pc24; s_interp_hist[idx].n = 1; return;
        }
    }
}
static void interp_hist_time(uint32_t pc24, double dms) {
    if (dms <= 0.0) return;
    uint32_t h = (pc24 * 2654435761u) & (PROFILE_HIST_CAP - 1);
    for (unsigned i = 0; i < PROFILE_HIST_CAP; i++) {
        uint32_t idx = (h + i) & (PROFILE_HIST_CAP - 1);
        if (s_interp_hist[idx].pc24 == pc24) { s_interp_hist[idx].ms += dms; return; }
        if (s_interp_hist[idx].pc24 == 0 && s_interp_hist[idx].n == 0) {
            s_interp_hist[idx].pc24 = pc24; s_interp_hist[idx].ms = dms; return;
        }
    }
}
static int _hist_cmp(const void *a, const void *b) {
    const double na = ((const InterpHistEnt *)a)->ms;
    const double nb = ((const InterpHistEnt *)b)->ms;
    return na < nb ? 1 : (na > nb ? -1 : 0);
}
static void interp_hist_dump(void) {
    unsigned count = 0;
    for (unsigned i = 0; i < PROFILE_HIST_CAP; i++)
        if (s_interp_hist[i].n) count++;
    fprintf(stderr, "\n[interp_profile] %u distinct PCs, top 60 by host-ms (n = steps):\n", count);
    qsort(s_interp_hist, PROFILE_HIST_CAP, sizeof s_interp_hist[0], _hist_cmp);
    double total_ms = 0.0;
    uint64_t total = 0;
    for (unsigned i = 0; i < PROFILE_HIST_CAP; i++) { total += s_interp_hist[i].n; total_ms += s_interp_hist[i].ms; }
    for (unsigned i = 0; i < 60 && i < PROFILE_HIST_CAP && s_interp_hist[i].n; i++)
        fprintf(stderr, "  $%06X  %10.1f ms  %12llu  (%5.2f%% ms)\n",
                (unsigned)s_interp_hist[i].pc24,
                s_interp_hist[i].ms,
                (unsigned long long)s_interp_hist[i].n,
                total_ms > 0.0 ? 100.0 * s_interp_hist[i].ms / total_ms : 0.0);
    extern int snes_frame_counter;
    extern void ppu_sec_read(double*, double*, double*, double*, double*, double*);
    double ev = 0, ln = 0, bg = 0, sp = 0, cp = 0, hd = 0;
    ppu_sec_read(&ev, &ln, &bg, &sp, &cp, &hd);
    long nframes = snes_frame_counter - s_interp_ppu_start_frame;
    if (nframes <= 0) nframes = 1;
    /* Per-bank LLE coverage: distinct PCs and steps per ROM bank. AOT'd
     * blocks are not interpreted, so they never appear here; complement
     * with the VFF/AOT logs when judging candidates. */
    unsigned bank_pcs[256] = {0};
    unsigned long long bank_steps[256] = {0};
    for (unsigned i = 0; i < PROFILE_HIST_CAP; i++)
        if (s_interp_hist[i].n) {
            unsigned b = (s_interp_hist[i].pc24 >> 16) & 0xff;
            bank_pcs[b]++;
            bank_steps[b] += s_interp_hist[i].n;
        }
    fprintf(stderr, "\n[coverage] per-bank LLE (distinct PCs / steps):\n");
    for (unsigned b = 0; b < 256; b++)
        if (bank_pcs[b])
            fprintf(stderr, "  $%02X  %5u PCs  %12llu steps\n", b, bank_pcs[b],
                    (unsigned long long)bank_steps[b]);
    fprintf(stderr,
        "\n[ppu_split] frames=%ld facade=%.1fms => phases per frame:\n",
        nframes, (ln + hd) / nframes);
    fprintf(stderr,
        "  eval(sprites-oam) %8.3f ms/f  %6.1f%%\n"
        "  bg(main+sub)      %8.3f ms/f  %6.1f%%   <- BG1/BG2/BG3 tile blit\n"
        "  sprites(draw)     %8.3f ms/f  %6.1f%%\n"
        "  compose/colormath %8.3f ms/f  %6.1f%%   <- window+color math mix\n"
        "  hdma              %8.3f ms/f  %6.1f%%\n",
        ev / nframes, ev / (ln + hd) * 100.0,
        bg / nframes, bg / (ln + hd) * 100.0,
        sp / nframes, sp / (ln + hd) * 100.0,
        cp / nframes, cp / (ln + hd) * 100.0,
        hd / nframes, hd / (ln + hd) * 100.0);
}
static void interp_hist_init(void) {
    static int _done = 0;
    if (!_done) {
        _done = 1;
        const char *s = getenv("SNESRECOMP_INTERP_PROFILE_START");
        const char *e = getenv("SNESRECOMP_INTERP_PROFILE_END");
        if (s && *s) s_interp_prof_start = strtol(s, NULL, 0);
        if (e && *e) s_interp_prof_end = strtol(e, NULL, 0);
        atexit(interp_hist_dump);
    }
}
#endif

/* Opcode classes the run loop tests on every step. */
enum { BRIDGE_OP_CALL = 1, BRIDGE_OP_RET = 2, BRIDGE_OP_JMP_INDIRECT = 4, BRIDGE_OP_JMP_DIRECT = 8 };
#ifndef SNESRECOMP_LEAN_MOVES
#define SNESRECOMP_LEAN_MOVES 1
#endif
#if SNESRECOMP_INTERP_BURST
/* Opcodes a burst stops before: those the big loop handles specially (calls,
 * returns, jumps, RTI) or that halt, vector or repeat themselves. */
static const uint8_t k_burst_stop[256] = {
    [0x00] = 1, [0x02] = 1, [0x20] = 1, [0x22] = 1, [0xFC] = 1, [0x60] = 1, [0x6B] = 1, [0x40] = 1,
    [0x4C] = 1, [0x5C] = 1, [0x6C] = 1, [0x7C] = 1, [0xDC] = 1, [0xCB] = 1, [0xDB] = 1,
#if !(defined(SNESRECOMP_JIT816) && SNESRECOMP_JIT816) || !SNESRECOMP_LEAN_MOVES
    /* (The block moves repeat themselves: with the JIT's lean loop each
     * byte's step stays there while A, X and Y change -- they always do.) */
    [0x44] = 1, [0x54] = 1,
#endif
};
#endif
static const uint8_t k_bridge_op_class[256] = {
    [0x20] = BRIDGE_OP_CALL, [0x22] = BRIDGE_OP_CALL, [0xFC] = BRIDGE_OP_CALL,  /* JSR, JSL, JSR (a,X) */
    [0x60] = BRIDGE_OP_RET, [0x6B] = BRIDGE_OP_RET,                             /* RTS, RTL */
    [0x6C] = BRIDGE_OP_JMP_INDIRECT, [0x7C] = BRIDGE_OP_JMP_INDIRECT,           /* JMP (a), (a,X) */
    [0xDC] = BRIDGE_OP_JMP_INDIRECT,                                            /* JML [a] */
    [0x4C] = BRIDGE_OP_JMP_DIRECT, [0x5C] = BRIDGE_OP_JMP_DIRECT,               /* JMP a, JML al */
};

/* _interp_run_core's rare paths -- diagnostics, title-specific fast paths,
 * idle-poll replay, nested hand-offs -- live in these out-of-line functions, so
 * its per-instruction loop is compact: the N64 build keeps that loop in the
 * I-cache (docs/n64/BRINGUP_NOTES.md, "Interpreter kernel"). GCC also places
 * cold functions in .text.unlikely.* sections. */
#if defined(__GNUC__)
#define BRIDGE_COLD __attribute__((noinline, cold))
#else
#define BRIDGE_COLD
#endif
enum { BRIDGE_COLD_FALL, BRIDGE_COLD_CONTINUE, BRIDGE_COLD_RETURN_1, BRIDGE_COLD_STEP_CAP };

/* The quiescent detector's per-step state, the stable-poll detector's loop-head
 * state and the per-step cost record (_interp_run_core). */
typedef struct BridgeQState {
    uint32_t pc;
    uint16_t a, x, y, sp, dp;
    uint8_t db, k, c, z, v, n, i, d, mf, xf, e;
    uint64_t write_epoch;
    uint64_t continuous_read_epoch;
    uint64_t idle_live_epoch, volatile_read_epoch;
    long step;
    unsigned repeats, idle_repeats;
    uint64_t port_cont, port_vol;   /* (SNESRECOMP_PORT_POLL_REPLAY: s_port_cont, s_port_vol then) */
} BridgeQState;
typedef struct BridgePollHead {
    uint32_t pc;
    uint16_t a, x, y, sp, dp;
    uint8_t db, c, z, v, n, i, d, mf, xf, e;
    uint64_t write_epoch;
    uint64_t volatile_read_epoch;
    long step;
} BridgePollHead;
typedef struct { uint64_t master; uint8_t cyc, open_bus; uint8_t port_mask, port_val[4]; } BridgeIdleCost;   /* port_*: the sound ports the step read (bits 0-3) and their values */

/* Star Ocean battle $00D9 work-wait (see the call site): runs the LDA $00D9 /
 * BEQ loop natively. BRIDGE_COLD_FALL: not this loop (interpret it);
 * BRIDGE_COLD_CONTINUE: done, next step; BRIDGE_COLD_RETURN_1: end the run. */
static BRIDGE_COLD int bridge_so_d9_wait(CpuState *cpu, Interp816 *in, int auto_quiescent) {
    static int s_d9_bytes_ok = -1;
    if (s_d9_bytes_ok < 0) {
        s_d9_bytes_ok =
            bridge_bus_read(cpu, 0xC084B2u) == 0xA5u &&
            bridge_bus_read(cpu, 0xC084B3u) == 0xD9u &&
            bridge_bus_read(cpu, 0xC084B4u) == 0xF0u &&
            bridge_bus_read(cpu, 0xC084B5u) == 0xFCu;
    }
    if (s_d9_bytes_ok) {
        for (;;) {
            if (auto_quiescent && !BINP_R(i) && g_snes && g_snes->inIrq) {
                lle_resume_set(((uint32_t)BINP_R(k) << 16) | in->pc, INTERP_RESUME_SITE_D9_IRQ, BINP_R(sp));
                sync_interp_to_cpu(in, cpu);
                bridge_apu_flush(cpu);
                return BRIDGE_COLD_RETURN_1;
            }
            if (auto_quiescent && s_lle_master_deadline &&
                g_master_cycles >= s_lle_master_deadline) {
                lle_resume_set(((uint32_t)BINP_R(k) << 16) | in->pc, INTERP_RESUME_SITE_D9_DEADLINE, BINP_R(sp));
                sync_interp_to_cpu(in, cpu);
                bridge_apu_flush(cpu);
                return BRIDGE_COLD_RETURN_1;
            }
            if (in->pc == 0x84B4u) {
                if (BINP_R(z)) {
                    g_master_cycles += 18u;
                    in->pc = 0x84B2u;
                } else {
                    g_master_cycles += 12u;
                    in->pc = 0x84B5u;
                }
                if (g_snes) snes_sync_master_clock(g_snes, g_master_cycles);
                if (g_snes && g_snes->cart)
                    cart_sync_coprocessors(g_snes->cart, g_master_cycles);
                g_coprocessor_master_cycles = g_master_cycles;
                if (in->pc == 0x84B5u) break;
                continue;
            }

            g_master_cycles += 18u;
            {
                const uint8_t v = (uint8_t)g_ram[0x00D9u];
                BINP_W(a, (uint16_t)((BINP_R(a) & 0xFF00u) | v));
                BINP_W(z, (v == 0));
                BINP_W(n, (v & 0x80u) != 0);
            }
            if (g_snes) snes_sync_master_clock(g_snes, g_master_cycles);
            if (g_snes && g_snes->cart)
                cart_sync_coprocessors(g_snes->cart, g_master_cycles);
            g_coprocessor_master_cycles = g_master_cycles;
            if (auto_quiescent && !BINP_R(i) && g_snes && g_snes->inIrq) {
                lle_resume_set(0xC084B4u, INTERP_RESUME_SITE_D9_IRQ, BINP_R(sp));
                sync_interp_to_cpu(in, cpu);
                bridge_apu_flush(cpu);
                return BRIDGE_COLD_RETURN_1;
            }
            if (auto_quiescent && s_lle_master_deadline &&
                g_master_cycles >= s_lle_master_deadline) {
                lle_resume_set(0xC084B4u, INTERP_RESUME_SITE_D9_DEADLINE, BINP_R(sp));
                sync_interp_to_cpu(in, cpu);
                bridge_apu_flush(cpu);
                return BRIDGE_COLD_RETURN_1;
            }
            if (BINP_R(z)) {
                g_master_cycles += 18u;
                if (g_snes) snes_sync_master_clock(g_snes, g_master_cycles);
                if (g_snes && g_snes->cart)
                    cart_sync_coprocessors(g_snes->cart, g_master_cycles);
                g_coprocessor_master_cycles = g_master_cycles;
            } else {
                g_master_cycles += 12u;
                in->pc = 0x84B5u;
                if (g_snes) snes_sync_master_clock(g_snes, g_master_cycles);
                if (g_snes && g_snes->cart)
                    cart_sync_coprocessors(g_snes->cart, g_master_cycles);
                g_coprocessor_master_cycles = g_master_cycles;
                break;
            }
        }
        return BRIDGE_COLD_CONTINUE;
    }
    return BRIDGE_COLD_FALL;
}

/* Star Ocean beam-wait spins (see the call site): their PCs. */
static BRIDGE_COLD int bridge_vff_pc(uint32_t pc_before) {
    return ((pc_before == 0xC8F425u || pc_before == 0xC8F42Au ||
              pc_before == 0xC8F40Fu || pc_before == 0xC8F414u ||
              pc_before == 0xCC0538u || pc_before == 0xCC053Du ||
              pc_before == 0xCC054Eu || pc_before == 0xCC0553u
              /* C2 text-screen vblank spin DB39/DB3E: byte-verified pure
               * (LDA $4212; BMI-BPL), no per-iter work. Added 20260828+
               * per FASE 2b so the spin FF-aligns the beam to the 42-mpq
               * boundary while the dump (DB43+) runs AOT. Distinguish from
               * $CA/$C2:0B51/$C6 which DO carry real work and stay out. */
              || pc_before == 0xC2DB39u || pc_before == 0xC2DB3Eu
              /* FASE 2b step 2 (20260828): title wait $CA:6D13/18 tried
               * individually — validate A/B before keeping. */
              || pc_before == 0xCA6D13u || pc_before == 0xCA6D18u
              /* FASE 2b step 3 (20260828): text-zone $C6:18D1/D6 tried
               * individually (intro $C2:0B51/57 REVERTED — diverges f284:
               * its vblank spin is pure but NOT frame-last; FF from mid-
               * field (v=138) shifts the phase of the title task's real
               * work (writewatch: $01E5 writers ca6d13->ca6d16, ca6430->
               * ca642f). Left LLE; see HANDOFF §4.8). */
              || pc_before == 0xC618D1u || pc_before == 0xC618D6u
              /* Intro $C2:0B51/57 (LDA-long 0xAF) — validated 20260828 (§4.9):
               * its spin iteration costs 48 master cycles, not the 42 of the
               * LDA-abs spins, so it needs the step=48 target rounding below.
               * A/B 3050 frames bit-exact. */
              || pc_before == 0xC20B51u || pc_before == 0xC20B57u
              /* Field copy of the vblank wait at $C2:0B82/87 (LDA abs
               * $4212; BMI/BPL, step 42 — same family as C8/CC/DB/6D/18).
               * Added 20260830: game ground-truth profile showed this spin
               * at ~57% of the field's interpreted opcodes (PC-watch:
               * $C20B87/$C20B8A), with NO guard covering it. */
              || pc_before == 0xC20B82u || pc_before == 0xC20B87u
              || pc_before == 0xC0849Eu || pc_before == 0xC084A1u
              || pc_before == 0xC084A3u || pc_before == 0xC084A6u));
}

/* Star Ocean vblank-spin fast-forward (see the call site). */
static BRIDGE_COLD void bridge_vblank_ff(CpuState *cpu, uint32_t pc_before) {
    static int s_vff_ok = -1;
    static int s_vff_log = -1;
    if (s_vff_ok < 0) {
        const char *_e = getenv("SNESRECOMP_NO_VBLANK_FF");
        s_vff_ok = (_e && _e[0] && _e[0] != '0') ? 0 : 1;
        const char *_l = getenv("SNESRECOMP_VFF_LOG");
        s_vff_log = (_l && _l[0] && _l[0] != '0') ? 1 : 0;
    }
    extern int snes_frame_counter;
    if (s_vff_log) {
        fprintf(stderr, "[VFF] entry f=%d pc=%06X m=%llu intra=%llu v=%u h=%u beamML=%llu apu_pend=%llu\n",
                snes_frame_counter, (unsigned)pc_before,
                (unsigned long long)g_master_cycles,
                (unsigned long long)(g_master_cycles % 357368u),
                g_snes->vPos, g_snes->hPos,
                (unsigned long long)g_snes->beamMasterLast,
                (unsigned long long)s_apu_pending_master);
    }
    if (s_vff_ok) {
        extern int snes_frame_counter;
        if (snes_frame_counter > 10 && !g_snes->hIrqEnabled) {
            const uint8_t op = bridge_bus_read(cpu, pc_before);
            const uint8_t lo = bridge_bus_read(cpu, pc_before + 1);
            const uint8_t hi = bridge_bus_read(cpu, pc_before + 2);
            /* Both LDA abs (0xAD, branch at pc+3) and LDA long
             * (0xAF, branch at pc+4) read $4212. Detect variant
             * and locate the branch opcode accordingly. */
            int is_abs = (op == 0xAD && lo == 0x12 && hi == 0x42);
            int is_long = (op == 0xAF && lo == 0x12 && hi == 0x42);
            if (is_abs || is_long) {
                const int br_off = is_long ? 4 : 3;
                const uint8_t br = bridge_bus_read(cpu, pc_before + br_off);
                const int is_bmi = (br == 0x30);
                const int is_bpl = (br == 0x10);
                const uint32_t v = g_snes->vPos;
                /* Step of the spin loop's repeated iteration in
                 * master cycles: LDA abs $4212 + branch costs 42
                 * (measured: validated spins C8/CC/DB/6D/18 all
                 * bit-exact with mpq-42); the LDA LONG $4212 + branch
                 * variant (0xAF, intro C2:0B51/57) costs 48 per
                 * iteration (measured 20260828 f284: LLE reads at
                 * intra 306894->306942 = +48; FF rounded to 42
                 * landed 30 cycles early and shifted the phase of
                 * the title task's real work). Use the variant's
                 * real step so the FF lands on the same read the
                 * LLE makes when it detects the vblank edge. */
                const uint64_t step = is_long ? 48u : 42u;
                uint64_t target = 0;
                if (is_bpl && v >= 1u && v < 225u) {
                    if (!(g_snes->vIrqEnabled && g_snes->vTimer > v &&
                          g_snes->vTimer <= 224u)) {
                        const uint64_t d = 225u * 1364u -
                            (g_master_cycles % 357368u);
                        if (d >= step)
                            target = g_master_cycles +
                                     step * ((d + step - 1u) / step);
                    } else {
                        const uint64_t trig =
                            (uint64_t)g_snes->vTimer * 1364u;
                        const uint64_t pos =
                            g_master_cycles % 357368u;
                        if (trig > pos) {
                            const uint64_t d = trig - pos;
                            const uint64_t k = (d - 1u) / step;
                            if (k >= 1u)
                                target = g_master_cycles + step * k;
                        }
                    }
                } else if (is_bmi && v >= 225u && v <= 261u) {
                    if (!(g_snes->vIrqEnabled && g_snes->vTimer >= v &&
                          g_snes->vTimer <= 261u)) {
                        const uint64_t d = 357368u -
                            (g_master_cycles % 357368u);
                        if (d >= step)
                            target = g_master_cycles +
                                     step * (d / step);
                    }
                }
                if (target > g_master_cycles) {
                    const uint64_t skip = target - g_master_cycles;
                    if (s_vff_log) {
                        fprintf(stderr, "[VFF] fire f=%d pc=%06X m=%llu v=%u h=%u d=%llu target=%llu skip=%llu\n",
                                snes_frame_counter, (unsigned)pc_before,
                                (unsigned long long)g_master_cycles,
                                g_snes->vPos, g_snes->hPos,
                                (unsigned long long)(target - g_master_cycles),
                                (unsigned long long)target,
                                (unsigned long long)skip);
                    }
                    /* CRITICAL: flush SPC BEFORE jumping master.
                     * bridge_apu_flush -> rtl_sync_apu_to_cpu_locked
                     * re-anchors SPC to current master. If master
                     * is already at target, the first chunk pulls
                     * portClock to full-skip and subsequent chunks
                     * advance AGAIN (double count). Flushing
                     * pre-jump anchors to pre-skip guest time
                     * (no-op re-anchor), catchup adds exactly
                     * skip * 2136/44671 SPC cycles. */
                    s_apu_pending_master += skip;
                    for (int _g = 0; s_apu_pending_master && _g < 64;
                         _g++) {
                        const uint64_t _max_feed =
                            (uint64_t)9000 * 44671 / 2136;   /* 9000 SPC cycles */
                        uint64_t _chunk = s_apu_pending_master;
                        if (_chunk > _max_feed) _chunk = _max_feed;
                        uint64_t _rest = s_apu_pending_master - _chunk;
                        s_apu_pending_master = _chunk;
                        bridge_apu_flush(cpu);
                        s_apu_pending_master += _rest;
                        if (!_chunk) break;
                    }
                    g_master_cycles = target;
                    snes_sync_master_clock(g_snes, target);
                }
            }
        }
    }
}

/* Replay of a declared idle poll's cycle to the deadline (docs/IDLE_POLL.md;
 * see the call site). BRIDGE_COLD_FALL: not replayed; BRIDGE_COLD_RETURN_1:
 * end the run; BRIDGE_COLD_STEP_CAP: the step cap was reached. */
static BRIDGE_COLD int bridge_idle_replay(CpuState *cpu, Interp816 *in,
                                          const BridgeQState *old, BridgeQState *now,
                                          const BridgeQState *qring,
                                          const BridgeIdleCost *idle_cost,
                                          long steps, long step_cap) {
    now->idle_repeats=old->idle_repeats+1;
    if (now->idle_repeats>=2 && s_lle_master_deadline &&
        bridge_idle_replay_allowed(in, steps - old->step)) {
        const long first = old->step;
        const long period = steps - old->step;
        int idle = 0, irq_unmasked = 0;
        for (long j = 0; j < period; j++) {
            const BridgeQState *state = &qring[(first + j) & 63];
            idle |= bridge_is_idle_poll(state->pc);
            irq_unmasked |= !state->i;
        }
        /* Equal endpoint flags do not prove I stayed set:
         * SEI / poll / CLI can recur at a masked phase while
         * an armed timer is observable elsewhere in the cycle. */
        if (idle && !(irq_unmasked &&
            (g_snes->hIrqEnabled || g_snes->vIrqEnabled))) {
            const int apu_pending =
                rtl_apu_extended_frame_timing() ||
                !interp_bridge_use_absolute_apu_timeline(
                    rtl_apu_frame_timeline_active(),
                    cart_has_sa1(g_snes->cart), false);
            const BridgeQState *at = &qring[first & 63];
            int capped = 0;
            for (long j = 0;; j++) {
                const long e = (first + j % period) & 63;
                at = &qring[e];
                /* The checks the interpreted loop makes before
                 * each step, in its order: the step cap, then
                 * the deadline. */
                if (steps + j >= step_cap) { capped = 1; break; }
                if (g_master_cycles >= s_lle_master_deadline)
                    break;
                g_interp_bridge_steps++;
                g_master_cycles += idle_cost[e].master;
                snes_refresh_charge();
                g_open_bus = idle_cost[e].open_bus;
                if (apu_pending) {
                    s_apu_pending_master += idle_cost[e].master;
                    if (s_apu_pending_master >= bridge_bounce_flush_thresh()) {
                        g_coprocessor_master_cycles = g_master_cycles;
                        snes_sync_master_clock(g_snes, g_master_cycles);
                        bridge_apu_flush(cpu);
                    }
                }
            }
            BINP_W(k, at->k); in->pc = (uint16_t)at->pc;
            BINP_W(a, at->a); BINP_W(x, at->x); BINP_W(y, at->y);
            BINP_W(sp, at->sp); BINP_W(dp, at->dp); BINP_W(db, at->db);
            BINP_W(c, at->c); BINP_W(z, at->z); BINP_W(v, at->v); BINP_W(n, at->n);
            BINP_W(i, at->i); BINP_W(d, at->d); BINP_W(mf, at->mf);
            BINP_W(xf, at->xf); BINP_W(e, at->e);
            g_coprocessor_master_cycles = g_master_cycles;
            snes_sync_master_clock(g_snes, g_master_cycles);
            if (g_snes->cart)
                cart_sync_coprocessors(g_snes->cart, g_master_cycles);
            if (capped)
                return BRIDGE_COLD_STEP_CAP;
            lle_resume_set(at->pc, INTERP_RESUME_SITE_DEADLINE, BINP_R(sp));
            sync_interp_to_cpu(in, cpu);
            bridge_apu_flush(cpu);
            return BRIDGE_COLD_RETURN_1;
        }
    }
    return BRIDGE_COLD_FALL;
}

#if SNESRECOMP_WAIT_REPLAY
/* Carts and frames a detected wait may be replayed on: nothing but an
 * interrupt can change what the loop reads (the same devices the declared
 * replay refuses, plus the coprocessors this loop would have to keep in
 * step). An armed H/V comparator is fine: the replay walks the beam as the
 * interpreted steps do and leaves at the latch. */
static int bridge_wait_replay_allowed(void) {
    if (!g_snes || !g_snes->cart) return 0;
    if (g_snes->cart->superfx || g_snes->cart->cx4 || g_snes->cart->sa1 ||
        g_snes->cart->dsp1 || g_snes->cart->sdd1)
        return 0;
    if (g_snes->dma) {
        for (int c = 0; c < 8; c++) {
            const DmaChannel *ch = &g_snes->dma->channel[c];
            if (ch->hdmaActive && !ch->terminated && ch->bAdr >= 0x7D && ch->bAdr <= 0x83)
                return 0;
        }
    }
    return 1;
}
static int bridge_wait_same(const BridgeQState *p, const BridgeQState *q) {
    return p->pc == q->pc && p->a == q->a && p->x == q->x && p->y == q->y && p->sp == q->sp &&
           p->dp == q->dp && p->db == q->db && p->k == q->k && p->c == q->c && p->z == q->z &&
           p->v == q->v && p->n == q->n && p->i == q->i && p->d == q->d && p->mf == q->mf &&
           p->xf == q->xf && p->e == q->e;
}
/* Replay one learned lap of a stable wait (lap[0..n), its steps' costs in
 * idle_cost from step `first`) until the run would leave: for each step, in
 * the interpreted loop's order, the step cap, a pending IRQ, the deadline;
 * then that step's clocks, the refresh tax, open bus, the beam and the
 * APU's pending time. Leaves with the state and resume site of the step it
 * stopped before. */
static BRIDGE_COLD int bridge_wait_replay(CpuState *cpu, Interp816 *in, const BridgeQState *lap,
                                          int n, const BridgeIdleCost *idle_cost, long first,
                                          long steps, long step_cap, uint64_t apu_flush_thresh,
                                          int apu_batch, int port_lap, long *done) {
    const BridgeQState *at = &lap[0];
    int capped = 0, site = INTERP_RESUME_SITE_DEADLINE;
    int port_changed = 0;
    (void)port_lap; (void)done;
    uint64_t lap_master = 0;
    for (int e = 0; e < n; e++) lap_master += idle_cost[(first + e) & 63].master;
    long j = 0;
    for (;; j++) {
        const int e = (int)(j % n);
        const BridgeIdleCost *cost = &idle_cost[(first + e) & 63];
        at = &lap[e];
        if (steps + j >= step_cap) { capped = 1; break; }
        if (!at->i && g_snes->inIrq) { site = INTERP_RESUME_SITE_IRQ_PENDING; break; }
        if (g_master_cycles >= s_lle_master_deadline) break;
#if SNESRECOMP_PORT_POLL_REPLAY
        if (cost->port_mask) {
            /* The step's read: the SPC to this instant, as the read does
             * (bridge_bus_read_slow, snes_readBBus), then the ports. */
            extern int rtl_apu_ports_peek(uint8_t out[4]);   /* common_rtl.c */
            uint8_t now[4];
#if SNESRECOMP_PORT_REPLAY_KEEP_EVENT
            /* The walk drops the beam's cached next event, for what an
             * access may do to it; a sound port's read does nothing to it,
             * and the walk to now has passed no event while now is before
             * it. Kept, the step's bridge_beam_after_step has nothing to
             * work out again (9,300 times a frame in Pitfall's loading). */
            if (!(SNESRECOMP_PORT_READ_NO_WALK && bridge_beam_event_ahead()))   /* (not walked at all: see SNESRECOMP_PORT_READ_NO_WALK) */
            { const uint64_t beam_ev = s_beam_next_event;
              bridge_beam_catchup(cpu);
              if (!g_snes->inIrq && g_master_cycles < beam_ev) s_beam_next_event = beam_ev; }
#else
            bridge_beam_catchup(cpu);   /* (a read outside RAM and ROM walks the beam to now first) */
#endif
            bridge_apu_flush(cpu);
            if (!bridge_apu_guest_time_ready() || !rtl_apu_ports_peek(now)) { port_changed = 1; break; }
            for (int p = 0; p < 4; p++)
                if ((cost->port_mask >> p & 1) && now[p] != cost->port_val[p]) port_changed = 1;
            if (port_changed) break;
        }
#endif
#if SNESRECOMP_HLE_DRAFT
        /* The HLE draft: laps cost no clock. A stable wait is the game
         * parked: device time goes straight to the deadline, or to where
         * the H/V comparator latches if that is sooner. */
        if (e == 0 && !port_lap) {
            bridge_beam_catchup(cpu);
            if (!at->i && g_snes->inIrq) { site = INTERP_RESUME_SITE_IRQ_PENDING; break; }
            uint64_t bound = s_lle_master_deadline;
            if (g_snes->hIrqEnabled || g_snes->vIrqEnabled) {
                const uint32_t to = snes_master_clocks_until_irq(g_snes);
                if (to && g_snes->beamMasterLast + to < bound) bound = g_snes->beamMasterLast + to;
            }
            if (bound <= g_master_cycles) bound = s_lle_master_deadline;
            if (bound > g_master_cycles) bridge_draft_advance(bound - g_master_cycles);
            bridge_beam_catchup(cpu);
            j += n - 1;
            continue;
        }
#endif
#if SNESRECOMP_LAZY_BEAM
        /* Whole laps in one go, as many as end before the deadline and
         * before the H/V comparator can latch; stepping them one by one
         * would leave the same state:
         * - the beam is walked to here first, and nothing during the wait
         *   can observe it before the latch, so one walk afterwards equals
         *   the per-step walks;
         * - the refresh tax is 40 clocks each time its phase passes a
         *   scanline, which every step would charge at the same phase;
         * - with guest time the SPC catches up to an absolute target,
         *   however the pending time was sliced (see below for without). */
        if (e == 0 && lap_master && !port_lap) {   /* (a port lap looks at its port every lap) */
            bridge_beam_catchup(cpu);
            /* (The steps before a lap boundary have walked the beam past
             * every event up to now, so this walk cannot latch; if it ever
             * does, leave as the next step's check would.) */
            if (!at->i && g_snes->inIrq) { site = INTERP_RESUME_SITE_IRQ_PENDING; break; }
            uint64_t bound = s_lle_master_deadline;
            if (g_snes->hIrqEnabled || g_snes->vIrqEnabled) {
                const uint32_t to = snes_master_clocks_until_irq(g_snes);
                if (to && g_snes->beamMasterLast + to - 1 < bound)
                    bound = g_snes->beamMasterLast + to - 1;
            }
            const uint64_t upto = g_refresh_charged_upto;
            if (upto && g_master_cycles == upto && bound > g_master_cycles) {
                /* 1364 clocks of work cost 1404 with the tax: an estimate,
                 * then the exact cost of that many laps, backed off until
                 * it fits. */
                uint64_t k = (bound - g_master_cycles) * 1364u / (1404u * lap_master), lines = 0;
                const uint64_t cap_k = (uint64_t)(step_cap - steps - j - 1) / (uint64_t)n;
                if (k > cap_k) k = cap_k;
                /* Before the SPC has guest time (boot, after an APU reset)
                 * its catch-up is relative and capped at 10000 cycles a
                 * call (snes_catchupApu), so pending time taken in one piece
                 * is lost: Joe & Mac 2's SPC ran 58,000 cycles short over
                 * its first 60 frames. There the jump stops at the flush
                 * threshold as the steps do. With guest time the catch-up
                 * runs to an absolute target, however it is sliced. */
                if (apu_batch && !bridge_apu_guest_time_ready()) {
                    const uint64_t lim = s_apu_pending_master < apu_flush_thresh
                        ? (apu_flush_thresh - 1 - s_apu_pending_master) / lap_master : 0;
                    if (k > lim) k = lim;
                }
                for (; k; k--) {
                    lines = (g_refresh_phase + k * lap_master) / 1364u;
                    if (g_master_cycles + k * lap_master + 40u * lines <= bound) break;
                }
#ifdef N64_RUNLOG_FROM
                if (snes_frame_counter >= N64_RUNLOG_FROM && snes_frame_counter <= N64_RUNLOG_TO) {
                    extern void n64_platform_log(const char *fmt, ...);
                    n64_platform_log("[jump] f %d master %llu bound %llu deadline %llu beam %llu v %u h %u vt %u ht %u "
                                     "irq h%d v%d pending %d i %d laps %llu lap %llu\n", snes_frame_counter,
                                     (unsigned long long)g_master_cycles, (unsigned long long)bound,
                                     (unsigned long long)s_lle_master_deadline,
                                     (unsigned long long)g_snes->beamMasterLast, g_snes->vPos, g_snes->hPos,
                                     g_snes->vTimer, g_snes->hTimer, g_snes->hIrqEnabled, g_snes->vIrqEnabled,
                                     g_snes->inIrq, at->i, (unsigned long long)k, (unsigned long long)lap_master);
                }
#endif
                if (k > 1) {
                    g_interp_bridge_steps += k * (uint64_t)n;
                    g_refresh_phase = g_refresh_phase + k * lap_master - lines * 1364u;
                    g_master_cycles += k * lap_master + 40u * lines;
                    g_refresh_charged_upto = g_master_cycles;
                    g_open_bus = idle_cost[(first + n - 1) & 63].open_bus;
                    g_coprocessor_master_cycles = g_master_cycles;
                    if (apu_batch) s_apu_pending_master += k * lap_master;   /* (the tax is not SPC time, as per step) */
                    j += (long)(k * (uint64_t)n) - 1;
                    continue;
                }
            }
        }
#endif
        g_interp_bridge_steps++;
        g_master_cycles += cost->master;
        snes_refresh_charge_inline(g_master_cycles);
        g_open_bus = cost->open_bus;
        g_coprocessor_master_cycles = g_master_cycles;
        bridge_beam_after_step(cpu);
        if (apu_batch) {
            s_apu_pending_master += cost->master;
            if (BRIDGE_APU_FLUSH_DUE(apu_flush_thresh)) bridge_apu_flush(cpu);
        }
    }
    BINP_W(k, at->k); in->pc = (uint16_t)at->pc;
    BINP_W(a, at->a); BINP_W(x, at->x); BINP_W(y, at->y);
    BINP_W(sp, at->sp); BINP_W(dp, at->dp); BINP_W(db, at->db);
    BINP_W(c, at->c); BINP_W(z, at->z); BINP_W(v, at->v); BINP_W(n, at->n);
    BINP_W(i, at->i); BINP_W(d, at->d); BINP_W(mf, at->mf);
    BINP_W(xf, at->xf); BINP_W(e, at->e);
#if SNESRECOMP_PORT_POLL_REPLAY
    if (port_lap) {
        g_port_replay_stat[2] += (uint32_t)j;
        g_port_replay_stat[port_changed ? 3 : 4]++;
    }
    if (done) *done = j;
    if (port_changed && !capped) {
        /* The port has changed (or cannot be looked at this way): the run
         * goes on at this step, the state as the steps before left it. */
        return BRIDGE_COLD_CONTINUE;
    }
#endif
    if (capped)
        return BRIDGE_COLD_STEP_CAP;
    /* (The HLE draft's frame driver: the game is waiting, not out of time.) */
    if (site == INTERP_RESUME_SITE_DEADLINE && !port_lap) g_interp_bridge_parked = 1;
    lle_resume_set(at->pc, site, BINP_R(sp));
    sync_interp_to_cpu(in, cpu);
    bridge_apu_flush(cpu);
    return BRIDGE_COLD_RETURN_1;
}
#endif

/* Stable-poll detector at a short backward transfer (see the call site):
 * returns 1 with *ret set when the run must end with that value. */
static BRIDGE_COLD int bridge_stable_poll(CpuState *cpu, Interp816 *in, uint32_t pc_before,
                                          long steps, BridgePollHead *poll_heads,
                                          unsigned *poll_head_next, uint32_t yield_pc,
                                          int *ret) {
    BridgePollHead now;
    memset(&now, 0, sizeof now);
    now.pc = pc_before; now.a = BINP_R(a); now.x = BINP_R(x); now.y = BINP_R(y);
    now.sp = BINP_R(sp); now.dp = BINP_R(dp); now.db = BINP_R(db);
    now.c = BINP_R(c); now.z = BINP_R(z); now.v = BINP_R(v); now.n = BINP_R(n);
    now.i = BINP_R(i); now.d = BINP_R(d); now.mf = BINP_R(mf); now.xf = BINP_R(xf);
    now.e = BINP_R(e);
    now.write_epoch = g_interp_bridge_write_epoch;
    now.volatile_read_epoch = s_interp_volatile_read_epoch;
    now.step = steps;
    BridgePollHead *slot = NULL;
    for (unsigned hi = 0; hi < 4; hi++)
        if (poll_heads[hi].step && poll_heads[hi].pc == now.pc)
            slot = &poll_heads[hi];
    if (slot && now.step - slot->step <= 256 &&
        slot->a == now.a && slot->x == now.x && slot->y == now.y &&
        slot->sp == now.sp && slot->dp == now.dp &&
        slot->db == now.db && slot->c == now.c && slot->z == now.z &&
        slot->v == now.v && slot->n == now.n && slot->i == now.i &&
        slot->d == now.d && slot->mf == now.mf &&
        slot->xf == now.xf && slot->e == now.e &&
        slot->write_epoch == now.write_epoch &&
        slot->volatile_read_epoch == now.volatile_read_epoch) {
        *ret = bridge_cooperative_yield(cpu, in, pc_before, yield_pc,
                                        INTERP_RESUME_SITE_STABLE_POLL);
        return 1;
    }
    if (!slot) slot = &poll_heads[(*poll_head_next)++ & 3];
    *slot = now;
    return 0;
}

/* A nested frame reached the scheduler's yield PC (see the call site):
 * returns 1 when the block was handed outward and the run must end. */
static BRIDGE_COLD int bridge_nested_handoff(CpuState *cpu, Interp816 *in,
                                             uint32_t pc_before, int ibrw) {
    const uint8_t _sched_flag =
        bridge_bus_read(cpu, s_sched_yield_flag_addr);
    const int _blocked = _sched_flag == s_sched_yield_flag_value;
    if (_blocked) {
        lle_unwind_arm(pc_before, s_interp_bridge_depth - 1, 0,
                       INTERP_RESUME_SITE_NESTED_HANDOFF, BINP_R(sp));
        if (ibrw)
            fprintf(stderr,
                    "[ibr] nested yield hand-off -> $%06X sp=$%04X "
                    "flag=$%02X owner_depth=%d\n",
                    (unsigned)s_lle_unwind_pc24, (unsigned)BINP_R(sp),
                    _sched_flag, s_interp_bridge_depth - 1);
        sync_interp_to_cpu(in, cpu);
        bridge_apu_flush(cpu);
        return 1;
    }
    return 0;
}

/* A bounced compiled call returned past this interpreter frame (see the call
 * site): the value the run returns. */
static BRIDGE_COLD int bridge_nlr_exit(CpuState *cpu, Interp816 *in, uint32_t yield_pc,
                                       RecompReturn air, uint32_t target, uint32_t pc_before,
                                       uint16_t sp_pre, uint16_t s_enter) {
    if (yield_pc) {
        /* Nothing outside a scheduler frame can consume a
         * multi-level skip: it IS the outermost guest
         * program. Reporting the frame complete resumes
         * the next one at a stale PC over a half-unwound
         * stack. Bail contained instead, so the host sees
         * a failed frame rather than a wrong one. */
        static int s_ynlr_logged = 0;
        if (s_ynlr_logged < 8) {
            s_ynlr_logged++;
            fprintf(stderr, "[interp_bridge] yield-mode NLR "
                    "exit (non-unwind) _air=%d target=$%06X "
                    "frame=%d site=$%06X sp_pre=$%04X "
                    "sp=$%04X s_enter=$%04X - contained bail\n",
                    (int)air, (unsigned)target,
                    snes_frame_counter, (unsigned)pc_before,
                    (unsigned)sp_pre, (unsigned)BINP_R(sp),
                    (unsigned)s_enter);
        }
        sync_interp_to_cpu(in, cpu);
        bridge_apu_flush(cpu);
        return 0;
    }
    sync_interp_to_cpu(in, cpu);
    /* A nested non-scheduler tier run belongs to a compiled
     * caller. Preserve SKIP_N so that caller can unwind the
     * host frame whose guest epilogue was already consumed.
     * Top-level scheduler runs retain their contained boolean
     * completion contract. */
    if (!yield_pc && s_interp_bridge_depth > 1)
        return (int)air + 2;
    return 1;
}

/* Step cap hit: report the first 32 (see the call site). */
static BRIDGE_COLD void bridge_cap_report(CpuState *cpu, const Interp816 *in, uint32_t entry_pc24,
                                          uint32_t yield_pc, uint16_t yield_flag_addr,
                                          const ITraceEnt *head, long itn) {
    static int s_cap_reports;
    if (s_cap_reports < 32) {
        const uint32_t last_pc = ((uint32_t)BINP_R(k) << 16) | in->pc;
        s_cap_reports++;
        fprintf(stderr,
                "[interp_cap] entry=$%06X last=$%06X op=$%02X "
                "m=%u x=%u db=$%02X sp=$%04X a=$%04X flag=$%02X\n",
                (unsigned)entry_pc24, (unsigned)last_pc,
                bridge_bus_read(cpu, last_pc), BINP_R(mf), BINP_R(xf), BINP_R(db),
                BINP_R(sp), BINP_R(a),
                yield_pc ? bridge_bus_read(cpu, yield_flag_addr) : 0);
        fprintf(stderr,                    "[interp_cap] head:");
        for (int hi = 0; hi < 8 && hi < itn; hi++)
            fprintf(stderr, " $%06X/%02X", (unsigned)head[hi].pc,
                    head[hi].op);
        fputc('\n', stderr);
        /* The step ring holds only the spin by now; the folded edge
         * ring still holds the transfers that led into it. */
        fprintf(stderr, "[interp_cap] edges:");
        for (uint64_t ei = g_interp_edges_n > 8 ? g_interp_edges_n - 8 : 0;
             ei < g_interp_edges_n; ei++) {
            const InterpEdge *e =
                &g_interp_edges[ei & (INTERP_EDGE_RING_LEN - 1)];
            fprintf(stderr, " $%06X>$%06X(%s x%u)",
                    (unsigned)e->from_pc24, (unsigned)e->to_pc24,
                    interp_bridge_edge_kind_name(e->kind),
                    (unsigned)e->count);
        }
        fputc('\n', stderr);

    }
}

/* Step cap hit: decode the instruction it stopped at (see the call site). */
static BRIDGE_COLD void bridge_cap_diag(CpuState *cpu, const Interp816 *in) {
    static uint32_t s_last_diag_pc;
    uint32_t pc24 = ((uint32_t)BINP_R(k) << 16) | in->pc;
    if (pc24 != s_last_diag_pc) {
        s_last_diag_pc = pc24;
        uint8_t op = bridge_bus_read(cpu, pc24);
        fprintf(stderr, "[diag] PC=$%06X op=$%02X m=%u x=%u db=$%02X a=$%04X x16=$%04X y16=$%04X sp=$%04X\n",
                (unsigned)pc24, (unsigned)op, (unsigned)BINP_R(mf), (unsigned)BINP_R(xf),
                (unsigned)BINP_R(db), (unsigned)BINP_R(a), (unsigned)BINP_R(x), (unsigned)BINP_R(y), (unsigned)BINP_R(sp));
        if (op == 0xCD) { /* CMP abs */
            uint8_t lo = bridge_bus_read(cpu, pc24 + 1);
            uint8_t hi8 = bridge_bus_read(cpu, pc24 + 2);
            uint16_t addr16 = (uint16_t)lo | ((uint16_t)hi8 << 8);
            uint8_t memval = cpu_read8(cpu, BINP_R(db), addr16);
            fprintf(stderr, "  -> CMP $%04X mem=$%02X\n",
                    (unsigned)addr16, (unsigned)memval);
        }
    }
}

/* Canonical automatic-joypad wait at its final taken BEQ (see the call site):
 * returns 1 with *ret set when the run yields. */
static BRIDGE_COLD int bridge_joypad_wait(CpuState *cpu, Interp816 *in, uint32_t pc_before,
                                          uint32_t yield_pc, int *ret) {
    if (!(bridge_peek8(cpu, pc_before - 8) == 0xAD &&
          bridge_peek8(cpu, pc_before - 7) == 0x18 &&
          bridge_peek8(cpu, pc_before - 6) == 0x42 &&
          bridge_peek8(cpu, pc_before - 5) == 0xD0 &&
          bridge_peek8(cpu, pc_before - 4) == 0x05 &&
          bridge_peek8(cpu, pc_before - 3) == 0xAD &&
          bridge_peek8(cpu, pc_before - 2) == 0x19 &&
          bridge_peek8(cpu, pc_before - 1) == 0x42))
        return 0;
    const int8_t _rel = (int8_t)bridge_peek8(cpu, pc_before + 1);
    if (_rel < 0) {
        const uint32_t resume = (pc_before & 0xFF0000u) |
            (uint16_t)(pc_before + 2 + _rel);
        *ret = bridge_cooperative_yield(cpu, in, resume, yield_pc,
                                        INTERP_RESUME_SITE_JOYPAD_WAIT);
        return 1;
    }
    return 0;
}

/* The run reached its cooperative yield point (see the call site): returns 1
 * when the run must end. */
static BRIDGE_COLD int bridge_yield_point(CpuState *cpu, Interp816 *in, uint32_t pc_before,
                                          uint16_t yield_flag_addr, uint8_t yield_flag_value,
                                          long steps) {
    const uint8_t _yield_flag = bridge_bus_read(cpu, yield_flag_addr);
    /* Canonical byte wait loop: LDA <flag>; BNE -5.  A synthetic
     * scheduler resume can arrive with DB/M inherited from a compiled
     * coroutine rather than the PHK/PLB + SEP prologue that precedes
     * this loop in ROM.  When the real low flag is clear, repair the
     * instruction-local state before executing LDA; otherwise a
     * 16-bit or foreign-bank read can see an adjacent nonzero byte and
     * spin to the step cap.  Match the bytes and operand so this is a
     * reusable loop contract, not a game/address special case. */
    const int _canonical_wait_loop =
        bridge_bus_read(cpu, pc_before) == 0xAD &&
        bridge_bus_read(cpu, pc_before + 1) ==
            (uint8_t)yield_flag_addr &&
        bridge_bus_read(cpu, pc_before + 2) ==
            (uint8_t)(yield_flag_addr >> 8) &&
        bridge_bus_read(cpu, pc_before + 3) == 0xD0 &&
        bridge_bus_read(cpu, pc_before + 4) == 0xFB;
    if (_yield_flag != yield_flag_value && _canonical_wait_loop) {
        BINP_W(mf, 1);
        BINP_W(db, BINP_R(k));
    }
    if (bridge_yield_diag() &&
        _yield_flag != yield_flag_value && steps > 16) {
        static int _yield_diag_n;
        if (_yield_diag_n < 64) {
            _yield_diag_n++;
            fprintf(stderr,
                    "[yield_diag] pc=$%06X flag=$%02X want=$%02X "
                    "m=%u x=%u db=$%02X sp=$%04X a=$%04X z=%u\n",
                    (unsigned)pc_before, _yield_flag,
                    yield_flag_value, BINP_R(mf), BINP_R(xf), BINP_R(db), BINP_R(sp),
                    BINP_R(a), BINP_R(z));
        }
    }
    if (_yield_flag == yield_flag_value) {
        lle_resume_set(pc_before, INTERP_RESUME_SITE_YIELD_FLAG, BINP_R(sp));
        sync_interp_to_cpu(in, cpu);
        bridge_apu_flush(cpu);
        return 1;
    }
    /* If the validated wait loop recurs after normal execution had a
     * chance to leave it, treat that recurrence as the cooperative
     * block point.  This contains a stale/corrupt flag without a
     * multi-million-instruction spin; the next host frame injects NMI
     * and resumes through the same architectural contract. */
    if (_canonical_wait_loop && steps > 16) {
        sync_interp_to_cpu(in, cpu);
        bridge_apu_flush(cpu);
        return 1;
    }
    return 0;
}

/* Stop-PC intercept (see the call site): returns 1 when the run must end. */
static BRIDGE_COLD int bridge_stop_pc(CpuState *cpu, Interp816 *in, uint32_t pc_before,
                                      const uint32_t *stop_pcs, int n_stop) {
    const uint32_t pc_norm = pc_before & 0x7FFFFF;
    for (int si = 0; si < n_stop; si++) {
        if ((stop_pcs[si] & 0x7FFFFF) == pc_norm) {
            sync_interp_to_cpu(in, cpu);
            bridge_apu_flush(cpu);
            if (cpu_dispatch_has_entry(cpu, pc_before))
                cpu_dispatch_pc_paired(cpu, pc_before, 0);
            return 1;
        }
    }
    return 0;
}

/* Pre-opcode hooks at this PC (see the call site): returns 1 when a hook
 * redirected execution and decoding must restart at the new PC. */
static BRIDGE_COLD int bridge_pre_opcode_hooks(CpuState *cpu, Interp816 *in, uint32_t pc_before) {
    const uint32_t key = pc_before & 0x7FFFFFu;
    bool redirected = false;
    for (int hi = 0; hi < s_pre_opcode_hook_count; hi++) {
        if (s_pre_opcode_hooks[hi].pc24 == key) {
            sync_interp_to_cpu(in, cpu);
            s_pre_opcode_redirect_valid = 0;
            s_pre_opcode_hooks[hi].hook(cpu, pc_before);
            sync_cpu_to_interp(cpu, in);
            if (s_pre_opcode_redirect_valid) {
                BINP_W(k, (uint8_t)((s_pre_opcode_redirect_pc24 >> 16) & 0xFF));
                in->pc = (uint16_t)(s_pre_opcode_redirect_pc24 & 0xFFFF);
                s_pre_opcode_redirect_valid = 0;
                redirected = true;
                break;
            }
        }
    }
    /* Restart opcode decoding at the destination, including
     * call/return bookkeeping. A redirect completes handling for the
     * original PC (later hooks composed on it do not run). Continuing
     * with the old pc_before would execute one opcode and classify
     * another, and could miss a terminal RTS. */
    return redirected;
}

/* SNESRECOMP_TRAP_BADPB: a step into a program bank the cartridge does not
 * have (see the call site). */
static BRIDGE_COLD void bridge_trap_badpb(uint32_t pc_before, uint8_t op, uint16_t sp,
                                          uint32_t entry_pc24, const ITraceEnt *head,
                                          long itn, const ITraceEnt *ring, int trace) {
    uint8_t _pbnk = (uint8_t)((pc_before >> 16) & 0xFF);
    int _valid = (_pbnk <= 0x3F) ||
                 (_pbnk >= 0x80 && _pbnk <= 0xBF) ||
                 (_pbnk == 0x7E || _pbnk == 0x7F);
    if (!_valid) {
        extern int snes_frame_counter;
        fprintf(stderr,
            "[trap-badpb] interp entered PB=$%02X at pc=$%06X "
            "op=$%02X frame=%d sp=$%04X — corrupted control transfer\n",
            _pbnk, (unsigned)pc_before, op, snes_frame_counter,
            (unsigned)sp);
        /* Step history at the trap: this run's entry path
         * (`head`, always recorded; the 256-entry `ring` only
         * fills under SNESRECOMP_ITRACE, so total=0 when
         * untraced), then the always-on global ring, which
         * spans runs and needs no arming. */
        itrace_dump(entry_pc24, head, (int)(itn < 8 ? itn : 8),
                    ring, trace ? itn : 0);
        interp_bridge_dump_recent(512, stderr);
        fflush(stderr);
        exit(43);
    }
}

/* SNESRECOMP_IBRWATCH: whether this run is in the watched range (see the
 * call site). */
static BRIDGE_COLD int bridge_ibrwatch_enter(CpuState *cpu, uint32_t entry_pc24, uint16_t s_exit) {
    int ibrw = 0;
    extern int snes_frame_counter;
    static int _iw_init = 0;
    static int _iw_has_range = 0;
    static unsigned long _iw_lo = 0, _iw_hi = 0;
    static long _iw_frame = -1;
    if (!_iw_init) { _iw_init = 1;
        const char *_e = getenv("SNESRECOMP_IBRWATCH");
        const char *_f = getenv("SNESRECOMP_IBRWATCH_FRAME");
        if (_e) _iw_has_range = sscanf(_e, "%lx-%lx", &_iw_lo, &_iw_hi) == 2;
        if (_f && *_f) _iw_frame = strtol(_f, NULL, 0);
    }
    if (SNESRECOMP_INTERP_DIAG && _iw_has_range && (unsigned long)entry_pc24 >= _iw_lo &&
        (unsigned long)entry_pc24 <= _iw_hi &&
        (_iw_frame < 0 || snes_frame_counter == _iw_frame)) {
        ibrw = 1;
        fprintf(stderr,
                "[ibr] ENTER frame=%d pc=$%06X s_exit=$%04X cpu->S=$%04X\n",
                snes_frame_counter, (unsigned)entry_pc24,
                (unsigned)s_exit, (unsigned)cpu_S());
    }
    return ibrw;
}

/* A run's large working arrays, kept out of _interp_run_core's stack frame
 * (SNESRECOMP_BRIDGE_SCRATCH). With them the frame was 9.3 KB: larger than
 * the 8 KB direct-mapped data cache, with the registers at its top and the
 * frames of everything the loop calls 9 KB below, so the loop's own hot
 * data could not be kept from colliding with itself or with the hot statics
 * (the 2026-11-19 profile: 14 data-cache misses per interpreted
 * instruction on four such pairs). A run takes a slot for its lifetime; a
 * run paused on the Blue thread keeps its slot. With no slot free the
 * arrays go on the stack as before. */
#ifndef SNESRECOMP_BRIDGE_SCRATCH
#define SNESRECOMP_BRIDGE_SCRATCH 0
#endif
typedef struct BridgeRunScratch {
    BridgeQState qring[64];
    BridgeQState wr_lap[32];
    BridgeIdleCost idle_cost[64];
    uint64_t qbucket[64];
    ITraceEnt ring[256];
    uint8_t qslot_bucket[64];
    uint8_t in_use;
} BridgeRunScratch;
#if SNESRECOMP_BRIDGE_SCRATCH
enum { kBridgeScratchSlots = 4 };
static BridgeRunScratch s_bridge_scratch[kBridgeScratchSlots];
#endif

/* A call a run interpreted (see tail_frames in _interp_run_core). */
typedef struct BridgeTailFrame { uint16_t s_after; uint8_t size; uint32_t ret_pc24; } BridgeTailFrame;
enum { kBridgeTailFrames = 16 };
#if SNESRECOMP_INTERP_BURST == 2
/* The lean loop. As the burst below, with the per-step questions
 * about time -- refresh line crossed, beam event reached, deadline
 * passed, SPC catch-up due -- asked as one: has the clock reached
 * s_lean_event, the earliest of them? Until it has, a step is the
 * opcode and its clock advance. When it has, the step ends with
 * exactly what the big loop (_interp_run_core) does after every step (refresh charge,
 * beam, SPC catch-up, in that order), the next step starts with the
 * big loop's IRQ and deadline checks, and the event is worked out
 * again. An IRQ that is pending but masked keeps the event at 0, so
 * every step is checked until it is taken. The per-step cost record
 * is not kept: only the replays read it, a lap is recorded by the
 * big loop, and declared polls keep the run out of here. */
/* A function of its own, so that it and the opcode core are the code an
 * interpreted run occupies in the instruction cache, and so that
 * _interp_run_core keeps its size and the layout its positions
 * (n64/icache_order.ld). */
#ifndef SNESRECOMP_JIT816
#define SNESRECOMP_JIT816 0
#endif
/* (bridge_lean_back_ok's table, below: translated code keeps it too) */
#ifndef SNESRECOMP_LEAN_BACK_LAPS
#define SNESRECOMP_LEAN_BACK_LAPS 4
#endif
typedef struct { uint32_t fp, n; } BridgeLeanBack;
static BridgeLeanBack s_lean_back[16];
#if SNESRECOMP_JIT816
#if !SNESRECOMP_INTERP_REGS
#error "SNESRECOMP_JIT816 needs SNESRECOMP_INTERP_REGS=1 (the registers translated code uses)"
#endif
#include "jit816.inc"
#endif
/* SNESRECOMP_TIER1=1 (n64 TIER1=1; docs/n64/TIER1_C.md step 2): the game's
 * Tier 1, C made from its ROM at build time, runs where translated code
 * would, before it. 0 is the reference. */
#ifndef SNESRECOMP_TIER1
#define SNESRECOMP_TIER1 0
#endif
#if SNESRECOMP_TIER1
#include "t1_bind.inc"
#endif
#ifdef N64_JIT_EXITS
uint32_t g_big_count[2];   /* entries into _interp_run_core's loop, its iterations */
uint32_t g_lean_settle[7];
/* Why the lean loop hands back to the big loop: 0 not forward (a loop head
 * or a transfer back), 1 another bank, 2 the step cap, 3 no plain page,
 * 4 an opcode the big loop handles (g_lean_break_op), 5 IRQ or deadline;
 * and the instructions each loop interpreted: [6] big, [7] lean. */
uint32_t g_lean_break[8], g_lean_break_op[256], g_lean_interp_op[256];
#endif
#if SNESRECOMP_JIT816
/* A transfer that is not forward (a loop head, a call's or return's target)
 * need not go round the big loop while the run makes progress there: A, X
 * or Y differ from the last time control came to that address this way.
 * Once they repeat (SNESRECOMP_LEAN_BACK_LAPS times in a row) every further
 * arrival is handed to the big loop until they change, so its wait detector
 * sees each lap of a wait as before. 0 = always hand over. */
static inline int bridge_lean_back_ok(const Interp816 *in, uint32_t bpc) {
    (void)in;
#if SNESRECOMP_PORT_POLL_REPLAY
    for (unsigned i = 0; i < 8; i++) if (s_port_heads[i] == bpc) return 0;   /* a port poll's head: the big loop's */
#endif
    const uint32_t fp = (bpc * 0x9E3779B1u) ^ (uint32_t)BINP_R(a) ^ ((uint32_t)BINP_R(x) << 8) ^
                        ((uint32_t)BINP_R(y) << 16);
    BridgeLeanBack *const sl = &s_lean_back[(bpc ^ (bpc >> 4)) & 15u];
    if (sl->fp != fp) { sl->fp = fp; sl->n = 0; return SNESRECOMP_LEAN_BACK_LAPS > 0; }
    if (sl->n < (uint32_t)(SNESRECOMP_LEAN_BACK_LAPS)) { sl->n++; return 1; }
    return 0;
}
#endif
#if SNESRECOMP_JIT816
/* JSR (a,X), JMP (a), JMP (a,X) and JML [a] in the lean loop: interpreted
 * there when the target, read ahead without touching the bus, is ROM with
 * no compiled body (what the big loop would do with one is its own to do:
 * run it in place of the call, or under a recorded call's return). */
#ifndef SNESRECOMP_LEAN_INDIRECT
#define SNESRECOMP_LEAN_INDIRECT 1
#endif
static inline int bridge_lean_ind_op(uint8_t op) {
    return SNESRECOMP_LEAN_INDIRECT && (op == 0xFC || op == 0x6C || op == 0x7C || op == 0xDC);
}
/* The target, or 0xFFFFFFFF when it cannot be read ahead. */
static uint32_t bridge_lean_ind_target(const Interp816 *in, uint32_t bpc, const uint8_t *pg, uint8_t op) {
    (void)in;
    if ((bpc & 0x1FFFu) > 0x1FFDu) return 0xFFFFFFFFu;
    const uint32_t adr = pg[(bpc + 1) & 0x1FFFu] | (uint32_t)pg[(bpc + 2) & 0x1FFFu] << 8;
    const uint32_t k = bpc & 0xFF0000u;
    const int idx = op == 0xFC || op == 0x7C;
    const uint32_t base = idx ? k : 0u;
    const uint32_t a0 = idx ? adr + (uint32_t)BINP_R(x) : adr;
    uint32_t b[3];
    for (unsigned j = 0; j < (op == 0xDC ? 3u : 2u); j++) {
        const uint32_t at = base | ((a0 + j) & 0xFFFFu);
        const uint8_t *const p = cpu_fast_map_page(at);
        if (!p) return 0xFFFFFFFFu;
        b[j] = p[at & 0x1FFFu];
    }
    return (op == 0xDC ? b[2] << 16 : k) | b[0] | b[1] << 8;
}
#endif
typedef struct BridgeLeanArgs {
    uint32_t pc_before, entry_pc24, q_prev_pc;
    int auto_quiescent;
    long steps, step_cap;
    uint64_t apu_flush_thresh, progress_write_epoch, progress_dynamic_epoch;
    uint32_t *out_landing;
    uint32_t ret_limit;   /* a return leaving S above this ends the run (0xFFFFFFFF: none) */
    BridgeTailFrame *tail_frames;   /* the run's call records, kept by translated calls and returns too */
    int *tail_n;
} BridgeLeanArgs;
static __attribute__((noinline)) void bridge_lean_run(CpuState *cpu, Interp816 *in, BridgeLeanArgs *a) {
    long steps = a->steps;
    uint32_t q_prev_pc = a->q_prev_pc;
    uint64_t progress_write_epoch = a->progress_write_epoch;
    uint64_t progress_dynamic_epoch = a->progress_dynamic_epoch;
    extern bool s_guest_scope_active;   /* common_rtl.c */
    uint32_t prev = a->pc_before;
    int check = 1;
    int presettled = 0;   /* (SNESRECOMP_JIT_BLOCK_TIME) the settle before this instruction has been made */
#if SNESRECOMP_PORT_POLL_REPLAY
    int port_break = 0;
#endif
    /* (the big loop's steps since the last event was worked out can
     * only have moved it later, except by raising an IRQ) */
#ifndef SNESRECOMP_PLANT
#define SNESRECOMP_PLANT 0
#endif
    if (SNESRECOMP_PLANT != 3 && g_snes->inIrq) s_lean_event = 0;   /* (plant 3: a latched IRQ not noticed here) */
    s_interp_bus_timing_active = 1;
    for (;;) {
        const uint32_t bpc = ((uint32_t)BINP_R(k) << 16) | in->pc;
#if SNESRECOMP_JIT816
        /* SNESRECOMP_JIT_BLOCK_TIME: a block is not entered without knowing
         * how long there is, and here the event time has been dropped (the
         * big loop's step before this run, an access outside RAM and ROM).
         * Settle first -- what the step's end would do, done at this
         * instruction boundary instead of the next -- so that the block is
         * entered and not interpreted an instruction at a time. Not when the
         * step before read a sound port: where the run stands after the
         * next step is what the port-poll learner goes by. (presettled: 2
         * while that settle is made, 1 once it has been for this address.) */
        if (SNESRECOMP_JIT_BLOCK_TIME && !s_lean_event && !presettled
#if SNESRECOMP_PORT_POLL_REPLAY
            && !s_step_port_mask
#endif
            ) {
            presettled = 2;
            goto lean_after_step;
        }
        presettled = 0;
#endif
#ifdef N64_JIT_EXITS
        if ((bpc ^ prev) >> 16) g_lean_break[1]++;
        else if (bpc <= prev) g_lean_break[0]++;
        else if (steps + 1 >= a->step_cap) g_lean_break[2]++;
#endif
        if (steps + 1 >= a->step_cap) break;
#if SNESRECOMP_PORT_POLL_REPLAY
        if (port_break) break;   /* (a port poll: the big loop records and replays its lap) */
#endif
        if (bpc <= prev || ((bpc ^ prev) >> 16)) {
#if SNESRECOMP_JIT816
            if (BINP_R(e) || !bridge_lean_back_ok(in, bpc)) break;
#ifdef N64_JIT_EXITS
            if ((bpc ^ prev) >> 16) g_lean_break[1]--; else g_lean_break[0]--;   /* (not handed over) */
#endif
#else
            break;
#endif
        }
        const uint8_t *const pg = cpu_fast_map_page(bpc);
#ifdef N64_JIT_EXITS
        if (!pg) g_lean_break[3]++;
#if !SNESRECOMP_JIT816
        else if (k_burst_stop[pg[bpc & 0x1FFFu]]) { g_lean_break[4]++; g_lean_break_op[pg[bpc & 0x1FFFu]]++; }
#endif
#endif
#if SNESRECOMP_JIT816
        /* (a block may begin with a call, return or jump: asked below) */
        const int stop_op = pg ? k_burst_stop[pg[bpc & 0x1FFFu]] : 1;
        if (!pg) break;
        if (stop_op && !bridge_lean_ind_op(pg[bpc & 0x1FFFu]) && !jit_op_xfer(jit_decode(pg[bpc & 0x1FFFu]).op)) {
#ifdef N64_JIT_EXITS
            g_lean_break[4]++; g_lean_break_op[pg[bpc & 0x1FFFu]]++;
#endif
            break;
        }
#else
        if (!pg || k_burst_stop[pg[bpc & 0x1FFFu]]) break;
#endif
#ifdef N64_STATE_AT_PC
        if (bpc == (uint32_t)(N64_STATE_AT_PC)) break;
#endif
        if (check && a->auto_quiescent) {
#ifdef N64_JIT_EXITS
            if ((!BINP_R(i) && g_snes->inIrq) || (s_lle_master_deadline && g_master_cycles >= s_lle_master_deadline)) g_lean_break[5]++;
#endif
            if (!BINP_R(i) && g_snes->inIrq && !(SNESRECOMP_PLANT == 5 && (steps & 1))) break;   /* (plant 5: a latched IRQ taken a block late, half the time) */
            if (s_lle_master_deadline && g_master_cycles >= s_lle_master_deadline) break;
        }
        uint32_t last = bpc;
#if SNESRECOMP_JIT816
        /* Translated code for the instructions from here, if there is any
         * and nothing asks for the per-step forms: the SPC has guest time
         * (so a write needs no catch-up of its own), native mode, no guest
         * scope budget. What it leaves behind is what the steps below do. */
        if (!s_guest_scope_active && !BINP_R(e) && bridge_apu_guest_time_ready() &&
            !(SNESRECOMP_HLE_DRAFT && !BRIDGE_DRAFT_FREE())) {   /* (the draft: a handler's instructions keep time, so are interpreted) */
            const uint32_t jtcat = tcat_enter(TCAT_OPCODE);
            /* (set for each run: a run nested in a settle -- an interrupt
             * handler's -- has its own) */
            s_jit_ret_limit = a->ret_limit;
            s_jit_tail = a->tail_frames; s_jit_tail_n = a->tail_n;
#if SNESRECOMP_TIER1
            /* (t1_run is not inlined, and jit816_run is as without Tier 1: the
             * lean loop, whose place in the caches is pinned, grows by a call
             * and the test for a key known to have no entry) */
            uint32_t jn = t1_no(bpc) ? 0 : t1_run(cpu, in, bpc, a->step_cap - steps - 1);
            if (!jn) jn = jit816_run(cpu, in, bpc, pg, a->step_cap - steps - 1);
#else
            const uint32_t jn = jit816_run(cpu, in, bpc, pg, a->step_cap - steps - 1);
#endif
            tcat_leave(jtcat);
            if (jn) {
                steps += (long)jn;
                g_interp_bridge_steps += jn;
#ifdef N64_TIME_CATS
                g_tcat_iters += jn; g_tcat_ops += jn;
#endif
#ifdef N64_INTERP_REPORT
                s_rep_insns += jn;
#endif
                last = g_jit816_prev;
                if (a->auto_quiescent) q_prev_pc = last;
                goto lean_after_step;
            }
        }
        uint32_t ind_target = 0xFFFFFFFFu;
        if (stop_op) {
            const uint8_t sop = pg[bpc & 0x1FFFu];
            if (bridge_lean_ind_op(sop)) {
                ind_target = bridge_lean_ind_target(in, bpc, pg, sop);
                s_jit_cpu = cpu;
                if (ind_target != 0xFFFFFFFFu && !jit_xfer_ok(ind_target)) ind_target = 0xFFFFFFFFu;
            }
            if (ind_target == 0xFFFFFFFFu) {   /* the big loop's */
#ifdef N64_JIT_EXITS
                g_lean_break[4]++; g_lean_break_op[sop]++;
#endif
                break;
            }
        }
#endif
        steps++;
#ifdef N64_JIT_EXITS
        g_lean_break[7]++;
        g_lean_interp_op[pg[bpc & 0x1FFFu]]++;
#endif
#ifdef N64_TIME_CATS
        g_tcat_iters++;
#endif
        if (s_guest_scope_active) RtlGuestScopeCheckpoint();
        if (a->auto_quiescent) q_prev_pc = bpc;   /* (forward: never a loop head) */
        s_interp_bus_master = 0;
        s_interp_bus_cycles = 0;
        g_interp_wlog_pc24 = bpc & 0xFFFFFFu;
        g_coprocessor_master_cycles = g_master_cycles;
#ifdef N64_INTERP_REPORT
        const uint32_t brep_mx = (uint32_t)(BINP_R(mf) ? 1u << 25 : 0) | (BINP_R(xf) ? 1u << 24 : 0);
#endif
#ifdef N64_JIT_REPORT
        s_jr_slow = 0;
#endif
        const uint32_t btcat = tcat_enter(TCAT_OPCODE);
        int bcyc = interp816_runOpcode(in);
        tcat_leave(btcat);
#ifdef N64_TIME_CATS
        g_tcat_ops++;
#endif
#ifdef N64_INTERP_REPORT
        s_rep_total += (uint32_t)bcyc;
        s_rep_insns++;
        interp_rep_add(s_rep_pc, kInterpRepPc, (bpc & 0xffffff) | brep_mx, (uint32_t)bcyc);
        interp_rep_add(s_rep_entry, kInterpRepEntry, (a->entry_pc24 & 0xffffff) | brep_mx, (uint32_t)bcyc);
#endif
#ifdef N64_JIT_REPORT
        jr_step((bpc & 0xffffff) | brep_mx, pg[bpc & 0x1FFFu], 0);
#endif
        if (bcyc <= 0) bcyc = 1;
        {
            const unsigned internal = (unsigned)bcyc > s_interp_bus_cycles
                                          ? (unsigned)bcyc - s_interp_bus_cycles : 0;
            const uint64_t master = BRIDGE_CPU_CLOCKS(s_interp_bus_master + (uint64_t)internal * 6u);
            g_interp_bridge_steps++;
            g_master_cycles += master;
            s_apu_pending_master += master;
            if (SNESRECOMP_HLE_DRAFT && master) g_hle_draft_handler_steps++;
        }
#if SNESRECOMP_JIT816
        if (ind_target != 0xFFFFFFFFu && pg[bpc & 0x1FFFu] == 0xFC) {
            /* A call: its record, as the big loop makes it, and the loop
             * goes on at the target (not a loop head). */
            const uint32_t landed = ((uint32_t)BINP_R(k) << 16) | in->pc;
            s_jit_tail = a->tail_frames; s_jit_tail_n = a->tail_n;
            jit_tail_call(BINP_R(sp), cpu_dispatch_inline_arg_bytes(landed) ? 0 : 2, (bpc + 3u) & 0xFFFFFFu);
            last = (landed & 0xFF0000u) | ((landed - 1u) & 0xFFFFu);
        }
    lean_after_step:
#endif
        check = 0;
        bridge_jit_line_charge();   /* (SNESRECOMP_JIT_LAZY_REFRESH: the step's, or the block's, pauses) */
        if (g_master_cycles >= s_lean_event) {
#ifdef N64_JIT_EXITS
            /* Why the lean loop settles: 0 the event time had been dropped
             * (an access outside plain RAM and ROM, or the run's start);
             * then what the next event is: 1 none (IRQ pending), 2 none
             * (refresh state), 3 the beam's, 4 a refresh line, 5 the
             * deadline, 6 the SPC catch-up. */
            extern uint32_t g_lean_settle[7];
            if (!s_lean_event) g_lean_settle[0]++;
            int settle_kind = 3;
#endif
            s_interp_bus_timing_active = 0;
            snes_refresh_charge_inline(g_master_cycles);
            g_coprocessor_master_cycles = g_master_cycles;
            bridge_beam_after_step(cpu);
            if (BRIDGE_APU_FLUSH_DUE(a->apu_flush_thresh)) bridge_apu_flush(cpu);
            /* The next event: the beam's (just renewed), the next
             * refresh line, the deadline, and the clock before
             * which the SPC's pending time cannot reach its
             * threshold (it grows no faster than the clock). */
            uint64_t ev = s_beam_next_event;
            if ((SNESRECOMP_PLANT != 4 && g_snes->inIrq) || !g_refresh_charged_upto || g_refresh_phase >= 1364u) {   /* (plant 4: a latched IRQ does not cut the next event short) */
                ev = 0;
#ifdef N64_JIT_EXITS
                settle_kind = g_snes->inIrq ? 1 : 2;
#endif
            } else {
                const uint64_t line = g_refresh_charged_upto + (1364u - g_refresh_phase);
#ifdef N64_JIT_EXITS
                if (line < ev) settle_kind = 4;
                if (a->auto_quiescent && s_lle_master_deadline && s_lle_master_deadline < (line < ev ? line : ev)) settle_kind = 5;
#endif
                if (!SNESRECOMP_JIT_LAZY_REFRESH && line < ev) ev = line;
                if (a->auto_quiescent && s_lle_master_deadline && s_lle_master_deadline < ev)
                    ev = s_lle_master_deadline;
                /* (the interval that applies: SNESRECOMP_LLE_APU_FLUSH_READY's once the SPC has guest time) */
                uint64_t spc_at = a->apu_flush_thresh;
#if SNESRECOMP_LLE_APU_FLUSH_READY
                if ((uint64_t)(SNESRECOMP_LLE_APU_FLUSH_READY) > spc_at && bridge_apu_guest_time_ready())
                    spc_at = (uint64_t)(SNESRECOMP_LLE_APU_FLUSH_READY);
#endif
                const uint64_t spc = s_apu_pending_master >= spc_at ? 0
                    : g_master_cycles + (spc_at - s_apu_pending_master);
#ifdef N64_JIT_EXITS
                if (spc < ev) settle_kind = 6;
#endif
                if (spc < ev) ev = spc;
            }
#ifdef N64_JIT_EXITS
            g_lean_settle[settle_kind]++;
#endif
            s_lean_event = ev;
            check = 1;
            s_interp_bus_timing_active = 1;
#if SNESRECOMP_PORT_POLL_REPLAY
            if (s_step_port_mask) {   /* the step read a sound port */
                s_step_port_mask = 0;
                if (a->auto_quiescent && s_lle_master_deadline &&
                    bridge_port_poll_at(((uint32_t)BINP_R(k) << 16) | in->pc))
                    port_break = 1;
            }
#endif
        } else {
            g_coprocessor_master_cycles = g_master_cycles;
        }
        if (a->auto_quiescent &&
            (progress_write_epoch != g_interp_bridge_write_epoch ||
             progress_dynamic_epoch != s_interp_dynamic_progress_epoch)) {
            progress_write_epoch = g_interp_bridge_write_epoch;
            progress_dynamic_epoch = s_interp_dynamic_progress_epoch;
#if !SNESRECOMP_LLE_APU_PROGRESS_FLUSH
            if (!bridge_apu_guest_time_ready())
#endif
            {
                s_interp_bus_timing_active = 0;
                bridge_apu_flush(cpu);
                s_interp_bus_timing_active = 1;
            }
            steps = 0;
        }
        if (steps == 0 && a->out_landing)
            *a->out_landing = ((uint32_t)BINP_R(k) << 16) | in->pc;
        if (presettled == 2) presettled = 1;   /* (no step was made: the last address stays) */
        else prev = last;
    }
    s_interp_bus_timing_active = 0;
    a->steps = steps;
    a->q_prev_pc = q_prev_pc;
    a->progress_write_epoch = progress_write_epoch;
    a->progress_dynamic_epoch = progress_dynamic_epoch;
}
#endif

static int _interp_run_core(CpuState *cpu, uint32_t entry_pc24,
                                 uint16_t s_exit, uint32_t *out_landing,
                                 uint32_t *out_return_pc,
                                 uint32_t yield_pc, uint16_t yield_flag_addr,
                                 uint8_t yield_flag_value,
                                 int reset_cap_on_bounce,
                                 const uint32_t *stop_pcs, int n_stop,
                                 int stop_on_rti, BridgeRunScratch *const sc) {
    const int auto_quiescent = yield_pc == 0xFFFFFFFEu;
    cpu_fast_map_validate();
#if SNESRECOMP_LAZY_BEAM
    s_beam_next_event = 0;   /* the scheduler may have moved the beam */
    BRIDGE_LEAN_EVENT_RESET();
#endif
    /* Fixed for the run: whether the cart has a coprocessor to keep in step,
     * and the APU batch threshold. */
    const int has_coprocessor = g_snes && g_snes->cart &&
        (g_snes->cart->superfx || g_snes->cart->cx4 || g_snes->cart->dsp1 ||
         g_snes->cart->sdd1 || g_snes->cart->sa1);
    const uint64_t apu_flush_thresh = bridge_bounce_flush_thresh();
    /* The per-step APU batching test below is always true without an SA-1
     * (the absolute timeline is only used for SA-1 or mapped extended frames). */
    const int apu_batch_always = !(g_snes && cart_has_sa1(g_snes->cart));
    /* Local interpreter context → nesting (an AOT bounce that itself traps and
     * re-enters the bridge) gets its own frame; no shared mutable interp. */
    Interp816 in;
    memset(&in, 0, sizeof in);
    in.mem = cpu;
    in.read = bridge_bus_read;
    in.write = bridge_bus_write;
    in.read_word = bridge_bus_read_word;
    in.write_word = bridge_bus_write_word;
    in.brkHookEnabled = true;
    const int wlog_state_sync = SNESRECOMP_INTERP_DIAG && getenv("SNESRECOMP_WLOG_STATE") != NULL;

    sync_cpu_to_interp(cpu, &in);
    BIN_W(k, (uint8)((entry_pc24 >> 16) & 0xFF));
    in.pc = (uint16)(entry_pc24 & 0xFFFF);

    /* Frame base: the routine has returned to its caller when an RTS/RTL pops
     * cpu->S strictly above this. */
    const uint16_t s_enter = s_exit;

    /* Focused bridge trace: SNESRECOMP_IBRWATCH="lo-hi" (hex pc24). When the
     * bridge entry_pc24 is in range, log every call/ret with sp + the AOT-bounce
     * return value, to localize a tail-dispatch over-pop step by step.
     * SNESRECOMP_IBRWATCH_FRAME optionally restricts it to one host frame. */
    const int _ibrw = bridge_ibrwatch_enter(cpu, entry_pc24, s_exit);

    const int trace = SNESRECOMP_INTERP_DIAG && itrace_enabled();
    static int dtrace = -1;
    if (SNESRECOMP_INTERP_DIAG && dtrace < 0)
        dtrace = getenv("SNESRECOMP_INTERP_DTRACE") ? 1 : 0;
    ITraceEnt head[8];
    ITraceEnt *const ring = sc->ring;
    long itn = 0;
    /* Edge-ring cursor: the opcode last executed by THIS frame and where it
     * falls through to. A nested frame keeps its own, so a bounce never
     * looks like a transfer in the frame that made it. */
    uint32_t edge_from = 0, edge_expect = entry_pc24 & 0xFFFFFFu;
    uint8_t edge_op = 0;
    interp_edge_note(0, entry_pc24, INTERP_EDGE_ENTRY, 0, (uint16_t)cpu_S());

    /* Not cleared: a slot is read only through qbucket (set when the slot is
     * written), and the idle replay reads the slots of steps from `old` on,
     * each recorded in this run (dense recording writes every step). The
     * interpreter is entered ~100 times a frame, often for a few
     * instructions, and on the N64 this 4.6 KB clear alone cost ~5 ms of an
     * 80 ms emulation stage. */
    BridgeQState *const qring = sc->qring;
    /* What each step cost, parallel to qring, for replaying a declared idle
     * poll's cycle (interp_bridge_set_idle_poll). Recorded on every step, so
     * a poll declared while a run is live never replays a stale entry. */
    BridgeIdleCost *const idle_cost = sc->idle_cost;
    /* The quiescent detector's candidates, bucketed by a hash of every field
     * both matchers compare (PC, registers, flags, widths, write epoch and
     * idle-live read epoch). The ordinary matcher still compares its full
     * continuous-read epoch; the idle matcher also compares volatile reads.
     * An entry
     * that matches has the same hash, so it is in now's bucket: qbucket[b]
     * has bit s set while ring slot s holds a state hashing to b, and
     * qslot_bucket[s] says which bucket that is (0xFF: slot still empty).
     * Every slot in the bucket is a candidate, not just the latest visit to
     * the PC -- a loop whose state at a PC alternates matches only an older
     * one -- and they are compared in full in ascending slot order, so the
     * entry chosen, and with it the repeat count, is the one the full
     * 64-entry scan chooses. A collision only costs a compare. */
    uint64_t *const qbucket = sc->qbucket;
    uint8_t *const qslot_bucket = sc->qslot_bucket;
    if (auto_quiescent) {   /* the detector's only users */
        memset(qbucket, 0, sizeof sc->qbucket);
        memset(qslot_bucket, 0xFF, sizeof sc->qslot_bucket);
    }
    /* SNESRECOMP_QUIESCENT_BACKEDGE=1: record detector states only where
     * control flow went backwards or changed bank, i.e. at loop heads,
     * instead of on every step. A loop whose whole state repeats passes
     * through its head, so the stable-wait yield still fires, at most one
     * iteration later and at the head. Declared idle polls replay a dense
     * per-step history, so a run that starts with any declared keeps the
     * per-step recording. */
#ifndef SNESRECOMP_QUIESCENT_BACKEDGE
#define SNESRECOMP_QUIESCENT_BACKEDGE 0
#endif
    const int q_sparse = SNESRECOMP_QUIESCENT_BACKEDGE && !s_idle_poll_count;
    uint32_t q_prev_pc = 0xFFFFFFFFu;
    unsigned q_next_slot = 0;
#ifndef SNESRECOMP_QUIESCENT_FILTER
#define SNESRECOMP_QUIESCENT_FILTER 0
#endif
#if SNESRECOMP_QUIESCENT_FILTER
    uint32_t qfp[16] = { 0 };
    unsigned qfp_next = 0;
#endif
    /* Stable-poll detector state: the architectural state at the last few
     * loop heads this frame branched back to (see the detector below). */
    BridgePollHead poll_heads[4];
    for (unsigned hi = 0; hi < 4; hi++)
        poll_heads[hi].step = 0;   /* empty; only read once step is set */
    unsigned poll_head_next = 0;

    const long step_cap = interp_step_cap();
    long steps = 0;
    uint64_t progress_write_epoch=g_interp_bridge_write_epoch;
    uint64_t progress_dynamic_epoch=s_interp_dynamic_progress_epoch;
    /* The pre-opcode poll-shape recognition below reads instruction bytes
     * only under an explicit cooperative scheduler, including its nested
     * fallbacks. Auto-quiescent schedulers use their own state-cycle detector.
     * SNESRECOMP_NO_POLLGATE=1 disables the shape recognizers for diagnostics.
     * The reads happen outside
     * the bus-timing window (s_interp_bus_timing_active), so they never
     * contributed to master_cycles. */
    static int s_poll_gate = -1;
    static int s_d9ff = -1;
    if (s_d9ff < 0) {
        const char *_e = getenv("SNESRECOMP_NO_D9FF");
        s_d9ff = (_e && _e[0] && _e[0] != '0') ? 0 : 1;
    }
    if (s_poll_gate < 0) {
        const char *_e = getenv("SNESRECOMP_NO_POLLGATE");
        s_poll_gate = (_e && _e[0] && _e[0] != '0') ? 0 : 1;
    }
    /* Calls this run interpreted, innermost last: S after the return frame
     * was pushed, its size (0: not usable, e.g. inline arguments) and the
     * return PC. A jump that lands on a compiled routine while S is exactly
     * where the innermost call left it runs that routine compiled under the
     * call's return contract (tail jump). Cleared whenever the stack is not
     * balanced the way these entries say. */
    BridgeTailFrame tail_frames[kBridgeTailFrames];
    int tail_n = 0;
#if SNESRECOMP_INTERP_BURST
    /* (See the burst at the end of the loop.) Only where the big loop does
     * nothing per step that the burst leaves out: the sparse detector, no
     * scheduler yield PC, stop PCs, hooks, declared polls, coprocessor,
     * traces; and not in the banks with per-PC special cases. */
    const int burst_ok =
        (auto_quiescent ? q_sparse : !yield_pc) && !s_sched_yield_pc && !n_stop &&
        !s_pre_opcode_hook_count && !s_idle_poll_count && !has_coprocessor && !trace &&
        !_ibrw && !wlog_state_sync && g_snes && ((entry_pc24 >> 16) & 0xFFu) < 0xC0u;
#endif
#if SNESRECOMP_WAIT_REPLAY
    /* A wait the detector found, while one lap of it is recorded for the
     * replay: its steps' states, and the step number of the first. */
    BridgeQState *const wr_lap = sc->wr_lap;
    int wr_n = 0, wr_begin = 0;
#if SNESRECOMP_PORT_POLL_REPLAY
    int wr_port = 0;
#endif
    long wr_first = 0;
#endif
#if SNESRECOMP_INTERRUPT_AOT_ENTRY
    /* An interrupt handler with a compiled body for the live (m,x) runs
     * compiled from its first instruction: its RTI pops the interrupt frame
     * and host-returns, which is this run's exit (stop_on_rti). Without this
     * the handler's own instructions are interpreted and only the routines it
     * calls run compiled. Same bookkeeping as the call bounce in the loop. */
    if (stop_on_rti && cpu_dispatch_has_entry(cpu, entry_pc24) &&
        !lle_bounce_target_excluded(entry_pc24)) {
        sync_interp_to_cpu(&in, cpu);          /* PB = the vector's bank */
        if (s_apu_pending_master >= bridge_bounce_flush_thresh())
            bridge_apu_flush(cpu);
        const int _apu_drv = g_interp_apu_driving;
        g_interp_apu_driving = 0;
        const int _saved_bounce_base = s_interp_bounce_recomp_base;
        const int _saved_bounce_owner = s_interp_bounce_owner_depth;
        s_interp_bounce_recomp_base = g_recomp_stack_top;
        s_interp_bounce_owner_depth = s_interp_bridge_depth;
        g_interp_bridge_bounces++;
        if (g_interp_bridge_bounce_hook)
            g_interp_bridge_bounce_hook(entry_pc24 & 0xFFFFFFu,
                                        cpu_m_flag() ? 1 : 0, cpu_x_flag() ? 1 : 0);
        s_lle_next_unwind_is_deadline = 0;
        interp_edge_note(0, entry_pc24, INTERP_EDGE_AOT_CALL, 0, (uint16_t)cpu_S());
        g_interp_wlog_pc24 = 0;
        const RecompReturn _air = cpu_dispatch_pc_paired(cpu, entry_pc24, 0);
        s_interp_bounce_owner_depth = _saved_bounce_owner;
        s_interp_bounce_recomp_base = _saved_bounce_base;
        g_interp_apu_driving = _apu_drv;
        sync_cpu_to_interp(cpu, &in);
        if (_air == RECOMP_RETURN_NORMAL) {    /* the handler's RTI */
            bridge_apu_flush(cpu);
            return 1;
        }
        if (s_lle_unwind_active && !s_lle_unwind_is_deadline &&
            s_lle_unwind_owner_depth == s_interp_bridge_depth) {
            /* The body handed a continuation back (a yield primitive or a
             * rewritten return): interpret from there to the RTI. */
            resume_ring_note(INTERP_RESUME_SITE_YIELD_UNWIND,
                             INTERP_RESUME_KIND_UNWIND_CONSUME,
                             entry_pc24, s_lle_unwind_pc24, cpu_S());
            s_lle_unwind_active = 0;
            s_lle_unwind_owner_depth = 0;
            BIN_W(k, (uint8)((s_lle_unwind_pc24 >> 16) & 0xFF));
            in.pc = (uint16)(s_lle_unwind_pc24 & 0xFFFF);
            edge_expect = s_lle_unwind_pc24 & 0xFFFFFFu;
        } else {
            /* Anything else leaves through the same exit the call bounce
             * uses for a return it does not own. */
            if (s_lle_unwind_active) {
                sync_interp_to_cpu(&in, cpu);
                bridge_apu_flush(cpu);
                return 1;
            }
            return bridge_nlr_exit(cpu, &in, yield_pc, _air, entry_pc24, entry_pc24,
                                   BIN_R(sp), s_enter);
        }
    }
#endif
#ifdef N64_JIT_EXITS
    { extern uint32_t g_big_count[2]; g_big_count[0]++; }
#endif
    for (; steps < step_cap; steps++) {
#ifdef N64_JIT_EXITS
        { extern uint32_t g_big_count[2]; g_big_count[1]++; }
#endif
#ifdef N64_TIME_CATS
        g_tcat_iters++;
#endif
        RtlGuestScopeCheckpoint();
        const uint32_t pc_before = ((uint32_t)BIN_R(k) << 16) | in.pc;
#ifdef N64_STATE_AT_PC
        if (pc_before == (uint32_t)(N64_STATE_AT_PC)) {
            extern void n64_state_at_pc(void);   /* n64_host.c */
            sync_interp_to_cpu(&in, cpu);
            n64_state_at_pc();
        }
#endif
        /* Settle the DRAM refresh tax owed by clocks generated code charged
         * after its last per-block settlement: the interpreter settles after
         * each of its own opcodes, so without this the first interpreted step
         * after a compiled body samples the deadline and IRQs 40 master
         * clocks early per owed line. A no-op when the previous step was
         * interpreted. */
        snes_refresh_charge_inline(g_master_cycles);
#ifdef SNESRECOMP_INTERP_PROFILE
        g_interp_total_steps++;
        interp_hist_init();
        if ((steps & 255u) == 0) {
            static int _it_on = -1;
            if (_it_on < 0) { const char *_e = getenv("SNESRECOMP_INTERP_MS_PROF");
                              _it_on = (_e && _e[0] && _e[0] != '0') ? 1 : 0; }
            if (_it_on == 1) {
                static clock_t _it_last = 0;
                static uint32_t _it_pc = 0;
                clock_t _now = clock();
                if (_it_last) interp_hist_time(_it_pc,
                    1000.0 * (double)(_now - _it_last) / CLOCKS_PER_SEC);
                _it_last = _now;
                _it_pc = pc_before;
            }
        }
        if ((s_interp_prof_start < 0 || snes_frame_counter >= s_interp_prof_start) &&
            (s_interp_prof_end < 0 || snes_frame_counter <= s_interp_prof_end)) {
            if (s_interp_prof_start >= 0 && s_interp_ppu_start_frame < 0) {
                extern void ppu_sec_reset(void);
                s_interp_ppu_start_frame = snes_frame_counter;
                ppu_sec_reset();   /* PPU phase-ms split covers window only */
            }
            interp_hist_add(pc_before);
        }
#endif
        /* SNESRECOMP_INTERP_PCTRACE=N: print the PC every N steps. For the case
         * the bail-time trace cannot reach -- a run that never bails and never
         * returns, where the question is simply "where is it". */
        { static long pct = -1;
          if (SNESRECOMP_INTERP_DIAG && pct < 0) { const char *e = getenv("SNESRECOMP_INTERP_PCTRACE");
                         pct = e ? atol(e) : 0; if (pct < 0) pct = 0;
                         s_interp_pctrace = pct != 0; }
          if (SNESRECOMP_INTERP_DIAG && pct && (steps % pct) == 0)
            fprintf(stderr, "[pctrace] step=%ld pc=%06X op=%02X\n", steps,
                    (unsigned)pc_before, bridge_bus_read(cpu, pc_before)); }
#if SNESRECOMP_REVERSE_DEBUG
        /* The reverse debugger must observe whichever execution tier owns the
         * next guest instruction. AOT blocks arrive through cpu_trace_block;
         * interpreted instructions arrive here. Synchronize the live bridge
         * registers so breakpoint-time TCP snapshots report the state the
         * interpreter will execute, then accept debugger register edits before
         * continuing. This is compiled out of production builds. */
        sync_interp_to_cpu(&in, cpu);
        debug_on_block_enter(pc_before, BIN_R(a), BIN_R(x), BIN_R(y));
        sync_cpu_to_interp(cpu, &in);
#endif
        /* IRQs are sampled between instructions.  An auto-quiescent whole-
         * program run must return to its owning scheduler as soon as either
         * the CPU H/V comparator or a coprocessor asserts IRQ; otherwise a
         * perfectly live hardware-poll loop can monopolize the bridge and
         * starve the handler forever. */
        if (auto_quiescent && steps && !BIN_R(i) && g_snes &&
            (g_snes->inIrq || (has_coprocessor &&
             ((g_snes->cart && g_snes->cart->superfx &&
              g_snes->cart->superfx->irq_pending) ||
             /* The Cx4 asserts the CPU IRQ line when its program halts with
              * interrupts enabled ($7F51 bit 0 clear). Same shape as the GSU
              * line above; omitting it would starve the handler. */
             (g_snes->cart && g_snes->cart->cx4 &&
              cx4_irq_pending(g_snes->cart->cx4)) ||
             (g_snes->cart && g_snes->cart->sa1 &&
              sa1_cpu_irq_pending(g_snes->cart->sa1)))))) {
            lle_resume_set(pc_before, INTERP_RESUME_SITE_IRQ_PENDING, BIN_R(sp));
            sync_interp_to_cpu(&in,cpu);
            bridge_apu_flush(cpu);
            return 1;
        }
        if (auto_quiescent && s_lle_master_deadline &&
            g_master_cycles >= s_lle_master_deadline) {
            lle_resume_set(pc_before, INTERP_RESUME_SITE_DEADLINE, BIN_R(sp));
            sync_interp_to_cpu(&in,cpu);
            bridge_apu_flush(cpu);
            return 1;
        }
        /* Star Ocean battle $00D9 work-wait specialization. This does not skip
         * the wait; it executes the LDA $00D9 / BEQ loop with the same master
         * timing and IRQ/deadline sampling, but avoids the full interpreter bus
         * dispatch overhead in the battle vIRQ case. */
        if (BIN_R(k) == 0xC0u && (in.pc == 0x84B2u || in.pc == 0x84B4u) &&
            s_d9ff && auto_quiescent && g_snes && !BIN_R(i) &&
            !s_interp_bus_timing_active && BIN_R(mf) && !BIN_R(e) && !BIN_R(dp) &&
            g_snes->vIrqEnabled && g_snes->vTimer == 216u) {
            const int _d9 = bridge_so_d9_wait(cpu, &in, auto_quiescent);
            if (_d9 == BRIDGE_COLD_RETURN_1) return 1;
            if (_d9 == BRIDGE_COLD_CONTINUE) continue;
        }
        /* --- Star Ocean vblank-spin fast-forward ---
         * The game has several copies of the same beam-wait routine: the
         * main loop ($C8:F40F/F414/F425/F42A), battle engine ($CC:0538/3D/4E/53),
         * title screen ($CA:6D13/18), intro ($C2:0B51/57 � LDA-long 0xAF),
         * text screens ($C2:DB39/3E), and text zone ($C6:18D1/D6).
         * Each pair is LDA $4212 + branch: BMI = vblank-end wait (vPos 225..261),
         * BPL = vblank-start wait (vPos 1..224). The reads advance nothing
         * while g_interp_apu_driving=1, the SPC is batch-synced, and the
         * beam advance is path-independent (one big snes_sync_master_clock
         * equals the sum of per-opcode advances), so jumping the beam to
         * the natural exit point and flushing the skipped SPC time is
         * state-exact. Disabled with SNESRECOMP_NO_VBLANK_FF=1. */
        if (auto_quiescent && g_snes && !BIN_R(i) && !s_lle_master_deadline &&
            ((pc_before >> 16) & 0xF1u) == 0xC0u &&   /* banks $C0-$CE: the list's */
            bridge_vff_pc(pc_before))
            bridge_vblank_ff(cpu, pc_before);
#if SNESRECOMP_WAIT_REPLAY
        if (wr_n) {
            BridgeQState cur;
            cur.pc=pc_before; cur.a=BIN_R(a); cur.x=BIN_R(x); cur.y=BIN_R(y);
            cur.sp=BIN_R(sp); cur.dp=BIN_R(dp); cur.db=BIN_R(db); cur.k=BIN_R(k);
            cur.c=BIN_R(c); cur.z=BIN_R(z); cur.v=BIN_R(v); cur.n=BIN_R(n); cur.i=BIN_R(i);
            cur.d=BIN_R(d); cur.mf=BIN_R(mf); cur.xf=BIN_R(xf); cur.e=BIN_R(e);
#if SNESRECOMP_PORT_POLL_REPLAY
            /* A port lap: its port reads moved the read epochs; nothing else may have. */
            const uint64_t wr_pc = wr_port ? s_port_cont - wr_lap[0].port_cont : 0;
            const uint64_t wr_pv = wr_port ? s_port_vol - wr_lap[0].port_vol : 0;
            int wr_ports = 0;
            if (wr_port)
                for (int e = 0; e < wr_n; e++) wr_ports |= idle_cost[(wr_first + e) & 63].port_mask;
#else
            const uint64_t wr_pc = 0, wr_pv = 0;
            const int wr_port = 0, wr_ports = 0;
#endif
            if (wr_lap[0].write_epoch != g_interp_bridge_write_epoch ||
                wr_lap[0].continuous_read_epoch + wr_pc != s_interp_continuous_read_epoch ||
                wr_lap[0].volatile_read_epoch + wr_pv != s_interp_volatile_read_epoch ||
                steps != wr_first + wr_n) {
#if SNESRECOMP_PORT_POLL_REPLAY
                if (wr_port) bridge_port_poll_failed(wr_lap[0].pc);
#endif
                wr_n = 0;                      /* not the wait it looked like */
            } else if (bridge_wait_same(&cur, &wr_lap[0]) && wr_port && !wr_ports) {
#if SNESRECOMP_PORT_POLL_REPLAY
                bridge_port_poll_failed(wr_lap[0].pc);
#endif
                wr_n = 0;                      /* (a lap without a port read: the detector's to find) */
            } else if (bridge_wait_same(&cur, &wr_lap[0])) {
                long wr_done = 0;
#if SNESRECOMP_PORT_POLL_REPLAY
                if (wr_port) {
                    unsigned hi;
                    g_port_replay_stat[1]++;
                    for (hi = 0; hi < 8; hi++) if (s_port_heads[hi] == pc_before) break;
                    if (hi == 8) { s_port_heads[s_port_head_next++ & 7u] = pc_before; s_port_head_mask |= 1u << (pc_before & 31u); }
                }
#endif
                const uint32_t tcat_wr = tcat_enter(TCAT_REPLAY);
                const int _wr = bridge_wait_replay(
                    cpu, &in, wr_lap, wr_n, idle_cost, wr_first, steps, step_cap, apu_flush_thresh,
                    apu_batch_always || rtl_apu_extended_frame_timing() ||
                    !interp_bridge_use_absolute_apu_timeline(
                        rtl_apu_frame_timeline_active(),
                        g_snes && cart_has_sa1(g_snes->cart), false), wr_port, &wr_done);
                tcat_leave(tcat_wr);
                if (_wr == BRIDGE_COLD_RETURN_1) return 1;
#if SNESRECOMP_PORT_POLL_REPLAY
                if (_wr == BRIDGE_COLD_CONTINUE) {
                    /* The port changed: on from the step the replay stopped before. */
                    steps += wr_done;
                    wr_n = 0;
                    s_step_port_mask = 0;
                    continue;
                }
#endif
                steps = step_cap;
                goto idle_replay_step_cap;
            } else if (wr_n == (int)(sizeof sc->wr_lap / sizeof sc->wr_lap[0])) {
#if SNESRECOMP_PORT_POLL_REPLAY
                if (wr_port) bridge_port_poll_failed(wr_lap[0].pc);
#endif
                wr_n = 0;
            } else {
                wr_lap[wr_n++] = cur;
            }
        }
#if SNESRECOMP_PORT_POLL_REPLAY
        /* A lap of a port poll, recorded on trust: at a pc where a port
         * poll was replayed before, or one the lean loop handed over for a
         * try (bridge_port_poll_at). If the lap does not come back to this
         * state with nothing but port reads in between, the record is
         * dropped (above) and nothing else has changed: the steps ran as
         * steps. */
        if (auto_quiescent && !wr_n && s_lle_master_deadline && !has_coprocessor) {
            int known = 0;
            for (unsigned hi = 0; hi < 8; hi++) known |= s_port_heads[hi] == pc_before;
            const int again = pc_before == s_port_try_pc;
            s_port_try_pc = 0;
            extern int rtl_apu_ports_peek(uint8_t out[4]);
            if ((known || again) && bridge_apu_guest_time_ready() && bridge_wait_replay_allowed() &&
                rtl_apu_ports_peek(NULL) &&
                (apu_batch_always || rtl_apu_extended_frame_timing() ||
                 !interp_bridge_use_absolute_apu_timeline(rtl_apu_frame_timeline_active(),
                                                          g_snes && cart_has_sa1(g_snes->cart), false))) {
                BridgeQState *const w = &wr_lap[0];
                memset(w, 0, sizeof *w);
                w->pc=pc_before; w->a=BIN_R(a); w->x=BIN_R(x); w->y=BIN_R(y);
                w->sp=BIN_R(sp); w->dp=BIN_R(dp); w->db=BIN_R(db); w->k=BIN_R(k);
                w->c=BIN_R(c); w->z=BIN_R(z); w->v=BIN_R(v); w->n=BIN_R(n); w->i=BIN_R(i);
                w->d=BIN_R(d); w->mf=BIN_R(mf); w->xf=BIN_R(xf); w->e=BIN_R(e);
                w->write_epoch=g_interp_bridge_write_epoch; w->step=steps;
                w->continuous_read_epoch=s_interp_continuous_read_epoch;
                w->volatile_read_epoch=s_interp_volatile_read_epoch;
                w->port_cont=s_port_cont; w->port_vol=s_port_vol;
                wr_n = 1; wr_first = steps; wr_port = 1;
                s_step_port_mask = 0;
                g_port_replay_stat[0]++;
            }
        }
#endif
        int q_record = auto_quiescent && !wr_n;
#else
        int q_record = auto_quiescent;
#endif
        if (q_record && q_sparse) {
            /* Loop head: first step, a backward move, or a bank change. */
            q_record = pc_before <= q_prev_pc ||
                       (pc_before >> 16) != (q_prev_pc >> 16);
            q_prev_pc = pc_before;
        }
#if SNESRECOMP_QUIESCENT_FILTER
        /* Most loop heads are reached with a state not seen before (a loop
         * doing work), and recording each in the 4.6 KB ring was the largest
         * source of data-cache misses in Pitfall. So a head's state is first
         * reduced to one word and looked up among the last sixteen: only a
         * state whose word was seen goes on to the detector proper. Equal
         * states give equal words, so a wait is still found, one visit
         * later; a cycle through more than sixteen heads is not (it runs to
         * its interrupt, as any undetected wait does). */
        if (q_record && q_sparse) {
            uint32_t fp = pc_before ^ ((uint32_t)BIN_R(a) << 8) ^ ((uint32_t)BIN_R(x) << 15) ^
                          ((uint32_t)BIN_R(y) << 3) ^ ((uint32_t)BIN_R(sp) << 12) ^ ((uint32_t)BIN_R(dp) << 5) ^
                          ((uint32_t)BIN_R(db) << 24) ^
                          ((uint32_t)BIN_R(c) | (uint32_t)BIN_R(z) << 1 | (uint32_t)BIN_R(v) << 2 |
                           (uint32_t)BIN_R(n) << 3 | (uint32_t)BIN_R(i) << 4 | (uint32_t)BIN_R(d) << 5 |
                           (uint32_t)BIN_R(mf) << 6 | (uint32_t)BIN_R(xf) << 7 | (uint32_t)BIN_R(e) << 28) ^
                          ((uint32_t)g_interp_bridge_write_epoch * 0x9E3779B1u);
            fp |= 0x80000000u;   /* (never 0, the empty slot) */
            int seen = 0;
            for (unsigned fi = 0; fi < 16; fi++) if (qfp[fi] == fp) { seen = 1; break; }
            if (!seen) { qfp[qfp_next++ & 15u] = fp; q_record = 0; }
        }
#endif
        if (q_record) {
            BridgeQState now;
            memset(&now, 0, sizeof now);
            now.pc=pc_before; now.a=BIN_R(a); now.x=BIN_R(x); now.y=BIN_R(y);
            now.sp=BIN_R(sp); now.dp=BIN_R(dp); now.db=BIN_R(db); now.k=BIN_R(k);
            now.c=BIN_R(c); now.z=BIN_R(z); now.v=BIN_R(v); now.n=BIN_R(n); now.i=BIN_R(i);
            now.d=BIN_R(d); now.mf=BIN_R(mf); now.xf=BIN_R(xf); now.e=BIN_R(e);
            now.write_epoch=g_interp_bridge_write_epoch; now.step=steps;
            now.continuous_read_epoch=s_interp_continuous_read_epoch;
            now.idle_live_epoch=s_interp_idle_live_epoch;
            now.volatile_read_epoch=s_interp_volatile_read_epoch;
            int idle_seen = 0;
            unsigned qb;
            {
                const uint64_t k = 0x9E3779B97F4A7C15ull;
                uint64_t h = now.pc;
                h = h * k ^ ((uint64_t)now.a << 32 | (uint64_t)now.x << 16 | now.y);
                h = h * k ^ ((uint64_t)now.sp << 32 | (uint64_t)now.dp << 16 |
                             (uint64_t)now.db << 8 | now.k);
                h = h * k ^ ((uint64_t)now.c | (uint64_t)now.z << 8 |
                             (uint64_t)now.v << 16 | (uint64_t)now.n << 24 |
                             (uint64_t)now.i << 32 | (uint64_t)now.d << 40 |
                             (uint64_t)now.mf << 48 | (uint64_t)now.xf << 56);
                h = h * k ^ now.e;
                h = h * k ^ now.write_epoch;
                h = h * k ^ now.idle_live_epoch;
                h *= k;
                qb = (unsigned)(h >> 58);
            }
            for (uint64_t qm = qbucket[qb]; qm; qm &= qm - 1) {
                BridgeQState *old=&qring[bridge_ctz64(qm)];
                if (!(old->step && steps-old->step<=256 &&
                      old->pc==now.pc && old->a==now.a && old->x==now.x &&
                      old->y==now.y && old->sp==now.sp && old->dp==now.dp &&
                      old->db==now.db && old->k==now.k && old->c==now.c &&
                      old->z==now.z && old->v==now.v && old->n==now.n &&
                      old->i==now.i && old->d==now.d && old->mf==now.mf &&
                      old->xf==now.xf && old->e==now.e &&
                      old->write_epoch==now.write_epoch))
                    continue;
                /* A declared idle poll's cycle: same state, no write, no
                 * volatile read, and no live read but the declared poll's.
                 * Replay it to the deadline (docs/IDLE_POLL.md). Every guard
                 * that fails leaves the run to the detector below, exactly
                 * as if nothing were declared. */
                if (s_idle_poll_count && !q_sparse && !idle_seen &&
                    old->idle_live_epoch==now.idle_live_epoch &&
                    old->volatile_read_epoch==now.volatile_read_epoch) {
                    idle_seen = 1;
                    const int _ir = bridge_idle_replay(cpu, &in, old, &now, qring,
                                                       idle_cost, steps, step_cap);
                    if (_ir == BRIDGE_COLD_RETURN_1) return 1;
                    if (_ir == BRIDGE_COLD_STEP_CAP) {
                        steps = step_cap;
                        goto idle_replay_step_cap;
                    }
                }
                if (old->continuous_read_epoch==now.continuous_read_epoch) {
#if SNESRECOMP_QUIESCENT_BEST_MATCH || SNESRECOMP_WAIT_REPLAY
                    if (old->repeats + 1 > now.repeats)
#endif
                    now.repeats=old->repeats+1;
#if !SNESRECOMP_QUIESCENT_YIELD
                    if (0) {
#elif SNESRECOMP_WAIT_REPLAY
                    if (now.repeats>=2 && s_lle_master_deadline && bridge_wait_replay_allowed()) {
                        wr_begin = 1;          /* record one lap, then replay it */
                        break;
                    }
                    if (now.repeats>=2) {
#else
                    if (now.repeats>=2) {
#endif
                        /* Stable CPU/memory state is a genuine cooperative
                         * wait.  The owning scheduler advances idle hardware
                         * to the next timer comparator or vblank and resumes
                         * here after servicing that event.  Burning the poll
                         * inside the interpreter until any enabled timer fired
                         * made a single host frame consume many guest frames
                         * and could starve rendering.  Live MMIO polls are not
                         * mistaken for this path: continuous_read_epoch changes
                         * on every such read. */
                        lle_resume_set(pc_before,
                                       INTERP_RESUME_SITE_QUIESCENT, BIN_R(sp));
                        s_lle_quiescent_yield = 1;
                        /* Flush accumulated SPC time BEFORE yielding so the
                         * SPC700 processes any pending port writes (Star Ocean
                         * boot handshake: CPU writes to $2140-$2143 and polls
                         * $2140 for response; without this flush the SPC stays
                         * frozen and the game hangs at $C8F425). */
                        bridge_apu_flush(cpu);
                        sync_interp_to_cpu(&in,cpu);
                        return 1;
                    }
#if SNESRECOMP_QUIESCENT_BEST_MATCH || SNESRECOMP_WAIT_REPLAY
                    /* Every earlier visit with this state is in the bucket,
                     * lowest slot first. The lowest is the oldest still in
                     * the ring, the first visit with a count of 0, so taking
                     * it alone never counts past 1 until the ring wraps and
                     * overwrites it: a two-instruction wait then spins some
                     * thirty times before it is recognised. Count from the
                     * visit that has counted furthest instead. */
                    continue;
#else
                    break;
#endif
                }
            }
            const unsigned qs = q_sparse ? (q_next_slot++ & 63u) : (unsigned)(steps & 63);
            if (qslot_bucket[qs] != 0xFF)
                qbucket[qslot_bucket[qs]] &= ~(1ull << qs);
            qbucket[qb] |= 1ull << qs;
            qslot_bucket[qs] = (uint8_t)qb;
            qring[qs]=now;
#if SNESRECOMP_WAIT_REPLAY
            if (wr_begin) {
                wr_begin = 0;
                wr_lap[0] = now;
                wr_n = 1;
                wr_first = steps;
#if SNESRECOMP_PORT_POLL_REPLAY
                wr_port = 0;
#endif
            }
#endif
        }
        if (s_pre_opcode_hook_count > 0 && bridge_pre_opcode_hooks(cpu, &in, pc_before))
            continue;
        /* Opt-in control-flow tripwire: game code normally executes from the
         * LoROM $8000-$FFFF half of a bank.  If a return/jump crosses from ROM
         * into the low I/O/RAM half, capture the transition and a substantial
         * predecessor window immediately; continuing through zero-filled I/O
         * space would otherwise erase the causal tail before a later COP/cap. */
        if (trace && itn > 0 && (pc_before & 0xFFFFu) < 0x8000u) {
            const ITraceEnt *_prev = &ring[(itn - 1) & 255];
            if ((_prev->pc & 0xFFFFu) >= 0x8000u) {
                static int s_low_exec_reports;
                if (s_low_exec_reports < 8) {
                    s_low_exec_reports++;
                    fprintf(stderr,
                            "[interp_low_exec] from=$%06X/%02X to=$%06X "
                            "m=%u x=%u db=$%02X sp=$%04X a=$%04X prior:",
                            (unsigned)_prev->pc, _prev->op,
                            (unsigned)pc_before, BIN_R(mf), BIN_R(xf), BIN_R(db),
                            BIN_R(sp), BIN_R(a));
                    long _low_start = itn > 64 ? itn - 64 : 0;
                    for (long _li = _low_start; _li < itn; _li++) {
                        const ITraceEnt *_le = &ring[_li & 255];
                        fprintf(stderr, " $%06X/%02X",
                                (unsigned)_le->pc, _le->op);
                    }
                    fputc('\n', stderr);
                }
            }
        }
        /* Cooperative-loop yield: stop when the loop reaches its wait point with
         * the vblank flag cleared (one frame's dispatch complete). Checked BEFORE
         * executing so we don't re-enter the spin.
         *
         * Compared bank-mirrored (& 0x7FFFFF), like the stop-PC intercept below:
         * a LoROM scheduler loop re-enters $8099 in whichever of the $00/$80
         * mirror banks the last transfer left in K. MMX's boot walk lands the
         * loop back in bank $00 while yield_pc is given as $80:80A1, so an exact
         * compare never matches — the interp spins the vblank wait to the step
         * cap and bails (JP boot froze here at Task0 state=3). */
        const int _cooperative_poll = s_poll_gate &&
            ((yield_pc && !auto_quiescent) ||
             (!yield_pc && s_lle_sched_depth > 0 &&
              s_sched_yield_pc && s_sched_yield_pc != 0xFFFFFFFEu &&
              s_interp_bridge_depth > 1));
        const uint8_t _poll_op =
            _cooperative_poll
                ? bridge_peek8(cpu, pc_before) : 0;
        /* Stable-state poll: the general form of an interrupt wait.
         *
         * A loop that branches back to its head with the CPU in exactly the
         * state it had there last time -- every register, every flag, the
         * stack -- having written nothing and read only WRAM and ROM in
         * between, will do so forever: the machine is deterministic and none
         * of its inputs can change until an interrupt handler or DMA writes
         * memory. That is the definition of waiting for an interrupt, whatever
         * the instructions are (`LDA v; CMP v; BEQ`, `LDA flag; BMI`, `BIT
         * flag; BPL`, `LDA dp; AND #mask; BNE`, an indexed or long read ...),
         * so it needs no opcode pattern and no game address.
         *
         * In a frame that owns a yield contract the scheduler resumes here
         * after delivering the interrupt. A NESTED frame (no contract of its
         * own) can never see the interrupt -- the host is below it on the
         * stack -- so bridge_cooperative_yield hands the block outward to the
         * frame that can. Resuming at the loop head is exact: it is the PC
         * whose state just repeated.
         *
         * MMIO and coprocessor reads (s_interp_volatile_read_epoch) and any
         * write (g_interp_bridge_write_epoch) disqualify a lap, so device
         * polls ($4212, APU ports, SA-1 / Super FX status) keep running here
         * where time advances. Only short backward transfers are loop heads;
         * the check is a handful of compares per taken back-branch. */
        if (_cooperative_poll &&
            ((pc_before ^ edge_from) & 0xFF0000u) == 0 &&
            (uint16_t)pc_before < (uint16_t)edge_from &&
            (uint16_t)((uint16_t)edge_from - (uint16_t)pc_before) <= 64u) {
            int _sp_ret;
            if (bridge_stable_poll(cpu, &in, pc_before, steps, poll_heads,
                                   &poll_head_next, yield_pc, &_sp_ret))
                return _sp_ret;
        }
        /* Canonical automatic-joypad wait used by synchronous message boxes:
         *
         *   loop: LDA $4212      ; wait for auto-read to finish
         *         BIT #$01
         *         BNE loop
         *         LDA $4218      ; controller 1 low byte/word
         *         BNE done
         *         LDA $4219
         *         BEQ loop
         *
         * With no button held this is intentionally an input-owned blocking
         * loop.  A single-threaded scheduler cannot let it spin atomically:
         * the host must process input and advance a frame before the register
         * can change.  Recognise the register/opcode shape (not a game PC) at
         * the final taken BEQ, yield to the owning LLE scheduler, and resume at
         * the backward target so $4212/$4218/$4219 are sampled again. */
        if (_cooperative_poll && _poll_op == 0xF0 && BIN_R(z)) {
            int _jw_ret;
            if (bridge_joypad_wait(cpu, &in, pc_before, yield_pc, &_jw_ret))
                return _jw_ret;
        }
        /* A NESTED frame (yield_pc == 0) standing on the active scheduler's
         * yield PC. It has no yield contract of its own: the handshake flag is
         * cleared by the NMI the host delivers between scheduler frames, and
         * this frame is below the scheduler on the host stack, so the host
         * cannot run until it returns. Interpreting the wait loop here spins to
         * the step cap, and the cap is a BAIL -- interp_tier_dispatch_balanced
         * then abandons the site with its handler's side effects skipped, which
         * is silent state corruption rather than a stall.
         *
         * Measured (Super Metroid, Ceres entrance, frame 2619, deterministic
         * from boot with no input): StartGameplay_Async $80:A07B and
         * InitAndLoadGameData_Async $82:8000 each reach an unresolved dispatch
         * that opens a nested frame ($80:A0A7 / $82:8063). Inside it a bounce
         * into the WaitForNMI HLE arms the LLE yield unwind; this frame -- not
         * the scheduler -- consumed it and resumed interpreting $80:8338, whose
         * loop at $80:8343 it can never satisfy. 32k steps later: two abandons,
         * then ppu_read's `assert(0)` on the state they left behind.
         *
         * Hand the block OUTWARD instead: arm the unwind at this PC for the
         * next frame out and end this one. The tier helper re-emits the
         * sentinel into its compiled caller, every emitted callsite propagates
         * it, and the frame that owns the yield contract resumes interpreting
         * here -- where the wait loop is the contract's own block point and is
         * serviced normally. A frame between here and the scheduler that also
         * cannot yield re-arms one level further out, so this walks outward to
         * the scheduler from any depth. */
        /* A nested frame on any OTHER interrupt wait -- a stable-value poll
         * that is not the scheduler's own yield PC (Super Metroid's message
         * box waits a frame at $85:813C, reached through a PLM dispatch) --
         * is the same block point, and the stable-poll detector above hands
         * it outward through the same unwind. */
        if (!yield_pc && s_lle_sched_depth > 0 && s_sched_yield_pc &&
            s_interp_bridge_depth > 1 &&
            (pc_before & 0x7FFFFF) == (s_sched_yield_pc & 0x7FFFFF)) {
            if (bridge_nested_handoff(cpu, &in, pc_before, _ibrw)) return 1;
        }
        if (yield_pc && !auto_quiescent &&
            (pc_before & 0x7FFFFF) == (yield_pc & 0x7FFFFF)) {
            if (bridge_yield_point(cpu, &in, pc_before, yield_flag_addr, yield_flag_value, steps))
                return 1;
        }
        /* Stop-PC intercept (task-resume mode): JMP/BRA arrival at a PC whose
         * real asm is incompatible with interpretation (fiber-HLE'd machinery
         * like MMX's task-die $80F8). Run its registered HLE body instead and
         * treat the task frame as ended. JSR arrivals never get here — they
         * bounce via the paired-call path below. Compared bank-mirrored. */
        if (n_stop && bridge_stop_pc(cpu, &in, pc_before, stop_pcs, n_stop))
            return 1;
        const uint8_t  op = bridge_bus_read(cpu, pc_before);
#ifdef SNESRECOMP_INTERP_PROFILE
        if ((steps & 8191u) == 0) {
            static clock_t _rl_last = 0;
            static uint32_t _rl_start_step = 0;
            static int _rl_on = -1;
            if (_rl_on < 0) _rl_on = getenv("SNESRECOMP_INTERP_RATE_LOG") ? 1 : 0;
            if (_rl_on == 1) {
                clock_t _now = clock();
                if (_rl_last) {
                    double _ms = 1000.0 * (double)(_now - _rl_last) / CLOCKS_PER_SEC;
                    fprintf(stderr, "[rate] step=%ld pc=$%06X m=%llu 8192 steps in %.1f ms (%.0f ns/step)\n",
                            (long)steps, (unsigned)pc_before,
                            (unsigned long long)g_master_cycles, _ms,
                            _ms * 1e6 / 8192.0);
                }
                _rl_last = _now;
                _rl_start_step = (long)steps;
            }
        }
#endif
        /* A COP reached by interpreted game code vectors to the ROM's invalid-
         * interrupt crash loop.  When the opt-in instruction trace is active,
         * report the first few COP arrivals with their immediate predecessor
         * path before that crash loop erases the useful tail of the ring. */
        if (trace && op == 0x02) {
            static int s_cop_reports;
            if (s_cop_reports < 8) {
                s_cop_reports++;
                fprintf(stderr,
                        "[interp_cop] pc=$%06X m=%u x=%u db=$%02X "
                        "sp=$%04X a=$%04X prior:",
                        (unsigned)pc_before, BIN_R(mf), BIN_R(xf), BIN_R(db),
                        BIN_R(sp), BIN_R(a));
                long _cop_start = itn > 16 ? itn - 16 : 0;
                for (long _ci = _cop_start; _ci < itn; _ci++) {
                    const ITraceEnt *_ce = &ring[_ci & 255];
                    fprintf(stderr, " $%06X/%02X",
                            (unsigned)_ce->pc, _ce->op);
                }
                fputc('\n', stderr);
            }
        }
        /* Focused mode-switch trace (SNESRECOMP_XCE_TRACE=1): every interpreted
         * XCE with pc/frame/e-before — localizes which guest routine leaves the
         * frame in emulation mode when an A/B run splits on the E flag. */
        {
            static int _xt = -1;
            if (SNESRECOMP_INTERP_DIAG && _xt < 0) _xt = getenv("SNESRECOMP_XCE_TRACE") ? 1 : 0;
            if (SNESRECOMP_INTERP_DIAG && _xt && op == 0xFB) {
                extern int snes_frame_counter;
                /* post-XCE e = pre-XCE carry */
                fprintf(stderr, "[xce] f=%d pc=$%06X e=%d->%d sp=$%04X\n",
                        snes_frame_counter, (unsigned)pc_before,
                        (int)BIN_R(e), (int)BIN_R(c), (unsigned)BIN_R(sp));
            }
        }
        {
            ITraceEnt _e = { pc_before, op };
            if (itn < 8) head[itn] = _e;
            if (trace) ring[itn & 255] = _e;
            itn++;
#if SNESRECOMP_INTERP_EDGE_TRACE
            extern int snes_frame_counter;
            ITraceRecentEnt *_g =
                &g_itrace_recent[g_itrace_recent_n++ & (ITRACE_RECENT_LEN - 1)];
            _g->pc = pc_before; _g->frame = snes_frame_counter;
            _g->sp = BIN_R(sp); _g->op = op; _g->pad = 0;
            if ((pc_before & 0xFFFFFFu) != edge_expect && itn > 1)
                interp_edge_note(edge_from, pc_before,
                                 interp_edge_kind_for_op(edge_op), edge_op,
                                 BIN_R(sp));
            edge_op = op;
            edge_expect = interp_fallthrough_pc(pc_before, op, BIN_R(mf), BIN_R(xf));
#endif
            edge_from = pc_before & 0xFFFFFFu;
        }
        /* Env-gated diagnostic (SNESRECOMP_C2WATCH=1): log every interpreted
         * opcode in the menu-blit range $C2:FC40-$C2:FF00 with the live mode
         * bits and the instruction bytes AS THE RECOMP FETCHES THEM through
         * the runtime mapping (cpu_read8). Decisive for the C2 AOT: runtime
         * bytes vs static ROM at addr&0xFFFFF (SDD1 MMC) vs classic LoROM
         * ((bank-0xC0)<<15 | (pc16-0x8000)), and the real entry/mx. Capped
         * at 3000 entries; off by default, zero cost when off. Reads happen
         * outside the bus-timing window (pre-runOpcode), so no cycle effect. */
        static int s_c2w = -1;
        if (SNESRECOMP_INTERP_DIAG && s_c2w < 0) s_c2w = getenv("SNESRECOMP_C2WATCH") ? 1 : 0;
        if (SNESRECOMP_INTERP_DIAG && s_c2w) {
            static int s_c2w_n = 0;
            if (s_c2w_n < 3000 && pc_before >= 0xC2FC40u &&
                pc_before <= 0xC2FF00u) {
                s_c2w_n++;
                extern int snes_frame_counter;
                uint8_t _r4804 = 0xFF, _r4805 = 0xFF, _r4806 = 0xFF,
                        _r4807 = 0xFF;
                if (g_snes && g_snes->cart && g_snes->cart->sdd1) {
                    _r4804 = sdd1_read(g_snes->cart->sdd1, 0x4804);
                    _r4805 = sdd1_read(g_snes->cart->sdd1, 0x4805);
                    _r4806 = sdd1_read(g_snes->cart->sdd1, 0x4806);
                    _r4807 = sdd1_read(g_snes->cart->sdd1, 0x4807);
                }
                fprintf(stderr,
                        "[c2w] f=%d pc=$%06X m=%u x=%u e=%u db=$%02X "
                        "sp=$%04X a=$%04X b=%02X %02X %02X %02X "
                        "r4804=%02X r4805=%02X r4806=%02X r4807=%02X\n",
                        snes_frame_counter, (unsigned)pc_before,
                        BIN_R(mf), BIN_R(xf), BIN_R(e), BIN_R(db), BIN_R(sp), BIN_R(a), op,
                        (unsigned)cpu_read8(cpu, BIN_R(k),
                                            (uint16)(pc_before + 1)),
                        (unsigned)cpu_read8(cpu, BIN_R(k),
                                            (uint16)(pc_before + 2)),
                        (unsigned)cpu_read8(cpu, BIN_R(k),
                                            (uint16)(pc_before + 3)),
                        _r4804, _r4805, _r4806, _r4807);
            }
        }

        /* DIAGNOSTIC (SNESRECOMP_TRAP_BADPB=1): the interpreter must never
         * step into a program bank this cartridge does not have. For a LoROM
         * image the valid exec banks are $00-$3F, their $80-$BF mirrors, and
         * WRAM $7E/$7F; a PB in $40-$7D or $C0-$FF means a control transfer
         * handed us a corrupted target (e.g. an RTL that popped a garbage
         * return-frame bank byte). Trap the FIRST such step and dump the
         * recent ring — the transfer that produced it is the last few lines.
         * Env-gated so it costs nothing in normal runs. */
        {
            static int _tbp = -1;
            if (_tbp < 0) _tbp = getenv("SNESRECOMP_TRAP_BADPB") ? 1 : 0;
            if (_tbp)
                bridge_trap_badpb(pc_before, op, BIN_R(sp), entry_pc24, head, itn, ring, trace);
        }

        /* Subroutine calls: JSR abs (0x20, 3B), JSL (0x22, 4B),
         * JSR (abs,X) (0xFC, 3B). RTS (0x60) / RTL (0x6B) are returns. */
        const uint8_t op_class = k_bridge_op_class[op];
        const int is_call  = op_class & BRIDGE_OP_CALL;
        const int call_len = (op == 0x22) ? 4 : 3;
        const int is_ret   = op_class & BRIDGE_OP_RET;

        const uint8_t coverage_mx = (uint8_t)((BIN_R(mf) << 1) | BIN_R(xf));
        const uint8_t coverage_e = BIN_R(e);
        const uint16_t dp_before = BIN_R(dp);
        const uint16_t sp_before = BIN_R(sp);
        s_interp_bus_master=0;
        s_interp_bus_cycles=0;
        s_interp_bus_timing_active=1;
        /* Optional first-divergence observability: bus callbacks receive only
         * CpuState, while the live interpreter registers normally stay in the
         * local Interp816 struct until a bridge boundary.  Publish the pre-op
         * state so an address write-log can compare the exact store-site
         * registers against AOT.  Completely inert unless explicitly armed. */
        g_interp_wlog_pc24 = pc_before & 0xFFFFFFu;
        if (wlog_state_sync)
            sync_interp_to_cpu(&in, cpu);
        g_coprocessor_master_cycles = g_master_cycles;
        if (SNESRECOMP_INTERP_DIAG && s_interp_pctrace && steps < 4)
            fprintf(stderr, "[pctrace] step=%ld pre-runOpcode pc=%06X\n",
                    steps, (unsigned)pc_before);
        if (SNESRECOMP_INTERP_DIAG && g_interp_bridge_pc_hook)
            g_interp_bridge_pc_hook(pc_before & 0xFFFFFFu,
                                    BIN_R(mf) ? 1 : 0, BIN_R(xf) ? 1 : 0);
        if (s_idle_poll_count) s_idle_poll_now = bridge_is_idle_poll(pc_before);
#ifdef N64_INTERP_REPORT
        const uint32_t rep_mx = (uint32_t)(BIN_R(mf) ? 1u << 25 : 0) | (BIN_R(xf) ? 1u << 24 : 0);
#endif
#ifdef N64_JIT_REPORT
        s_jr_slow = 0;   /* (the opcode fetch above is not this instruction's access) */
#endif
#ifdef N64_JIT_EXITS
        { extern uint32_t g_lean_break[8]; g_lean_break[6]++; }
#endif
        const uint32_t tcat_op = tcat_enter(TCAT_OPCODE);
        int _cyc = interp816_runOpcode(&in);   /* executes the opcode; pushes/pops frames */
        tcat_leave(tcat_op);
#ifdef N64_TIME_CATS
        g_tcat_ops++;
#endif
#ifdef N64_INTERP_REPORT
        s_rep_total += (uint32_t)_cyc;
        s_rep_insns++;
        interp_rep_add(s_rep_pc, kInterpRepPc, (pc_before & 0xffffff) | rep_mx, (uint32_t)_cyc);
        interp_rep_add(s_rep_entry, kInterpRepEntry, (entry_pc24 & 0xffffff) | rep_mx, (uint32_t)_cyc);
#endif
#ifdef N64_JIT_REPORT
        jr_step((pc_before & 0xffffff) | rep_mx, op, steps == 0);
#endif
        s_idle_poll_now = 0;
        if (SNESRECOMP_INTERP_DIAG && s_interp_pctrace && steps < 4)
            fprintf(stderr, "[pctrace] step=%ld post-runOpcode cyc=%d pc=%02X:%04X\n",
                    steps, _cyc, BIN_R(k), in.pc);
        s_interp_bus_timing_active=0;
        if (SNESRECOMP_INTERP_DIAG && dtrace && BIN_R(dp) != dp_before) {
            extern int snes_frame_counter;
            fprintf(stderr,
                    "[interp_d] f=%d pc=$%06X op=$%02X D=$%04X->$%04X "
                    "S=$%04X->$%04X\n",
                    snes_frame_counter, (unsigned)pc_before, (unsigned)op,
                    (unsigned)dp_before, (unsigned)BIN_R(dp),
                    (unsigned)sp_before, (unsigned)BIN_R(sp));
        }

        /* Guest-time-anchored APU: advance the guest clock + SPC by this opcode's
         * cycles, so the SPC runs continuously during interpreted code (its IPL
         * reaches the $AABB handshake write before the CPU polls it). Mirrors the
         * ref oracle (master = cyc*8 slowROM approx, SPC at the true ratio). Keep
         * g_apu_last_sync_master current so a later AOT bounce's accurate-mode
         * catch-up delta excludes what we already advanced here. */
        if (_cyc <= 0) _cyc = 1;
        if (SNESRECOMP_INTERP_DIAG && g_tier2_capture_active) {
            tier2_capture_instruction(pc_before, coverage_mx, coverage_e, (unsigned)_cyc);
            static unsigned checkpoint_opcodes;
            if (!(++checkpoint_opcodes & 16383u)) Tier2CoverageTick(snes_frame_counter);
        }
        {
            unsigned _internal = (unsigned)_cyc > s_interp_bus_cycles
                               ? (unsigned)_cyc - s_interp_bus_cycles : 0;
            uint64_t _master = BRIDGE_CPU_CLOCKS(s_interp_bus_master + (uint64_t)_internal * 6u);
            g_interp_bridge_steps++;
            g_master_cycles += _master;
            /* DRAM refresh tax — shared watermark with the AOT tier's
             * WatchdogCheck charge; see common_cpu_infra.c. */
            snes_refresh_charge_inline(g_master_cycles);
            g_coprocessor_master_cycles = g_master_cycles;
            bridge_beam_after_step(cpu);
            if (has_coprocessor)
                cart_sync_coprocessors(g_snes->cart, g_master_cycles);
            {
                /* Guest-time APU, batched (see bridge_apu_flush): accumulate;
                 * convert on APU-port access / ~4096 master / exits. */
                if (apu_batch_always || rtl_apu_extended_frame_timing() ||
                    !interp_bridge_use_absolute_apu_timeline(
                        rtl_apu_frame_timeline_active(),
                        g_snes && cart_has_sa1(g_snes->cart), false)) {
                    s_apu_pending_master += _master;
                    if (BRIDGE_APU_FLUSH_DUE(apu_flush_thresh)) bridge_apu_flush(cpu);
                }
            }
            idle_cost[steps & 63].master = _master;
            idle_cost[steps & 63].cyc = (uint8_t)_cyc;
            idle_cost[steps & 63].open_bus = g_open_bus;
#if SNESRECOMP_PORT_POLL_REPLAY
            idle_cost[steps & 63].port_mask = s_step_port_mask;
            memcpy(idle_cost[steps & 63].port_val, s_step_port_val, 4);
            s_step_port_mask = 0;
#else
            idle_cost[steps & 63].port_mask = 0;
#endif
        }

        /* Env-gated per-instruction cycle watch (SNESRECOMP_CYC_WATCH="lo-hi"
         * hex pc24): log the LLE charge components for each interpreted
         * opcode in range, to diff against the AOT block charges and isolate
         * cycle-accounting mismatches (e.g. the C2 blit AOT drift). */
        static int s_cycw = -1;
        static unsigned long s_cycw_lo = 0, s_cycw_hi = 0;
        if (SNESRECOMP_INTERP_DIAG && s_cycw < 0) {
            const char *_e = getenv("SNESRECOMP_CYC_WATCH");
            s_cycw = (_e && _e[0] &&
                      sscanf(_e, "%lx-%lx", &s_cycw_lo, &s_cycw_hi) == 2) ? 1 : 0;
        }
        if (SNESRECOMP_INTERP_DIAG && s_cycw && pc_before >= s_cycw_lo && pc_before <= s_cycw_hi) {
            extern int snes_frame_counter;
            fprintf(stderr,
                    "[cyc] f=%d pc=$%06X op=$%02X cyc=%d bus_xfers=%u "
                    "bus_master=%llu internal=%u master_delta=%llu\n",
                    snes_frame_counter, (unsigned)pc_before, (unsigned)op,
                    _cyc, s_interp_bus_cycles,
                    (unsigned long long)s_interp_bus_master,
                    (unsigned)((unsigned)_cyc > s_interp_bus_cycles
                                   ? (unsigned)_cyc - s_interp_bus_cycles : 0),
                    (unsigned long long)(s_interp_bus_master +
                        (uint64_t)((unsigned)_cyc > s_interp_bus_cycles
                                       ? (unsigned)_cyc - s_interp_bus_cycles
                                       : 0) * 6u));
        }

        if (auto_quiescent &&
            (progress_write_epoch != g_interp_bridge_write_epoch ||
             progress_dynamic_epoch != s_interp_dynamic_progress_epoch)) {
            progress_write_epoch=g_interp_bridge_write_epoch;
            progress_dynamic_epoch=s_interp_dynamic_progress_epoch;
            /* Flush accumulated SPC time on every progress checkpoint so the
             * SPC700 keeps pace during boot handshakes (Star Ocean: SPC700
             * upload → poll $2140 for response).  Without this the SPC only
             * advances at port accesses and threshold crossings, which may
             * leave it frozen during long code sequences. */
#if !SNESRECOMP_LLE_APU_PROGRESS_FLUSH
            /* Until the SPC has guest time (boot, after an APU reset), keep
             * this catch-up: pacing there is relative and depends on it. */
            if (!bridge_apu_guest_time_ready())
#endif
            bridge_apu_flush(cpu);
            steps=0;
        }

        /* WAI: halt until the host delivers NMI/IRQ. Without this yield the
         * next opcode runs immediately (waiting is never consulted), so games
         * that STZ $4200 / install a temp NMI hook / STA $4200=$81 / WAI
         * restore the old hook before the custom NMI can run (Metal Warriors
         * LucasArts logo at $00:B7A3). Resume PC is the instruction after WAI.
         * Only yield from scheduler/quiescent runs — never from a host
         * interrupt handler (stop_on_rti), where nested delivery isn't set up. */
        if (in.waiting) {
            in.waiting = false;
            if (auto_quiescent || yield_pc) {
                lle_resume_set(((uint32_t)BIN_R(k) << 16) | in.pc, INTERP_RESUME_SITE_WAI, BIN_R(sp));
                s_lle_wai_yield = 1;
                sync_interp_to_cpu(&in, cpu);
                bridge_apu_flush(cpu);
                return 1;
            }
        }

        /* A host-invoked architectural interrupt handler is paired with the
         * real interrupt frame pushed by cpu_push_interrupt_frame(). Its RTI
         * is the host boundary, just as RTS/RTL crossing the entry watermark
         * is for an ordinary subroutine. The interpreter has already popped
         * P/PC/PB here; host control flow deliberately discards guest PC/PB.
         * Do not continue interpreting at the placeholder return address. */
        if (stop_on_rti && op == 0x40) {
            sync_interp_to_cpu(&in, cpu);
            bridge_apu_flush(cpu);
            return 1;
        }

        /* Resolved-landing capture (Phase 2 manifest): the PC reached after
         * the FIRST opcode. When entered at an indirect JMP/JML (the
         * unresolved-IndirectGoto tier-down), this is the dynamically resolved
         * target — the actual entry to record, not the JMP site. For a direct
         * dispatch target the caller already knows the entry and ignores it. */
        if (steps == 0 && out_landing)
            *out_landing = ((uint32_t)BIN_R(k) << 16) | in.pc;

        /* In-bridge goto-gap sighting: an indirect JMP/JML's dynamically
         * resolved landing with no compiled variant — task entry points and
         * jump-table targets a minimal cfg hasn't named yet. JMP arrivals are
         * never bounced (no return-frame contract), so without this record
         * they leave no trail at all. JMP (abs)=$6C, JMP (abs,X)=$7C,
         * JML [abs]=$DC. */
        if (op_class & BRIDGE_OP_JMP_INDIRECT) {
            const uint32_t landing = ((uint32_t)BIN_R(k) << 16) | in.pc;
            sync_interp_to_cpu(&in, cpu);   /* live (m,x) for the probe */
            if (!cpu_dispatch_has_entry(cpu, landing))
                tier2_record(pc_before, landing, tier2_entry_mx(cpu),
                             TIER2_KIND_GOTO_GAP, 2);
        }

        /* Tail jump into a compiled routine: the innermost recorded call
         * whose frame is the live top of stack, holding exactly that call's
         * return address (frames above it were consumed, e.g. PLA PLA to
         * take inline arguments). See tail_frames. */
        int tail_j = -1;
        if ((op_class & (BRIDGE_OP_JMP_DIRECT | BRIDGE_OP_JMP_INDIRECT)) && tail_n > 0 &&
            (uint32_t)BIN_R(sp) + 3u < 0x2000u) {
            for (int j = tail_n - 1; j >= 0; --j) {
                if (tail_frames[j].s_after != BIN_R(sp)) continue;
                const uint8_t fs = tail_frames[j].size;
                const uint32_t r = tail_frames[j].ret_pc24;
                const uint16_t pushed = (uint16_t)((r & 0xFFFFu) - 1u);
                const uint8_t *st = g_ram + BIN_R(sp) + 1u;   /* bank 0 stack page in WRAM */
                if (fs && st[0] == (uint8_t)pushed && st[1] == (uint8_t)(pushed >> 8) &&
                    (fs == 2 || st[2] == (uint8_t)(r >> 16)))
                    tail_j = j;
                break;
            }
        }
        const int tail_ok = tail_j >= 0;
        int tail_bounced = 0;
        if (is_call || tail_ok) {
            /* The interp just pushed the real hardware return frame (return-1)
             * and set pc to the target. If the target has a compiled body for
             * the current (m,x), run it compiled. */
            sync_interp_to_cpu(&in, cpu);          /* expose (m,x) + frame to AOT */
            const uint32_t target = ((uint32_t)BIN_R(k) << 16) | in.pc;
            /* Cooperative-scheduler (yield_pc) mode bounces too (fiber-free
             * rich-LLE, docs/LLE_SCHEDULER.md): a bounced body that reaches a
             * yield primitive no longer corrupts the paired-call stack — its
             * LLE-aware hle stub arms the yield unwind and the sentinel below
             * brings control back here, where we resume interpreting the real
             * coroutine switch. SNESRECOMP_LLE_BOUNCE=0 restores the
             * interpret-everything behavior (A/B differential lever). */
            const int bounce_ok =
                (!yield_pc || lle_yield_bounce_enabled()) &&
                !lle_bounce_target_excluded(target);
            const int has_body  = cpu_dispatch_has_entry(cpu, target);
            if (bounce_ok && has_body) {
                tail_bounced = tail_ok;
                /* Paired-call ABI: the interp already pushed the return frame, so
                 * run the target with hrv=frame_size and let its RTS/RTL
                 * HOST-RETURN to us (frame popped, S restored to pre-call). We
                 * then resume interpreting at the return address. Using the
                 * dispatch ABI (cpu_dispatch_pc, hrv=0) instead would re-dispatch
                 * on the popped return addr — and over-pop whenever that addr is
                 * itself a registered function entry (e.g. $90:EB55 sub_90EB55
                 * right after HandleChargingBeamGfxAudio's JSR), the Samus-draw
                 * +2 leak. frame: JSL(0x22)=3, JSR/JSR(abs,X)=2. */
                const uint8_t _fs = tail_ok ? tail_frames[tail_j].size : (op == 0x22) ? 3 : 2;
                uint16_t _sp_pre = BIN_R(sp);
                /* Compiled body paces its own APU (RtlApuRead/Write); un-suppress
                 * the per-touch catch-up for its duration, then restore the
                 * PRE-CALL value (not literal 1 — under the co-sim shared APU
                 * clock the flag is 0 for the whole bridge run and must stay 0). */
                /* Optimization (NOT the turbo-wedge fix — that is the raster-IRQ
                 * decoupling in the game main loop): bring the SPC roughly current
                 * for the compiled body without taking the APU lock on every
                 * bounce. Yield-mode rich-LLE bounces fire thousands of times per
                 * frame (scheduler tick → compiled task body → yield → repeat); an
                 * unconditional flush here is RtlApuLock + a real snes_catchupApu
                 * against the audio thread EVERY bounce — redundant lock traffic in
                 * the same contention class as the fixed per-opcode-lock crawl.
                 * Flush only once the interp has banked ~one output sample of
                 * pending SPC time (>= 4096 master, the same threshold the periodic
                 * batch flush at the accumulate site uses); below that the
                 * staleness the body sees is < 1 sample and its own first port
                 * touch (rtl_accumulate_apu_catchup) closes it. Interp APU-port
                 * accesses still flush unconditionally (bridge_bus_*), so the
                 * correctness-critical upload/handshake reads stay exact. The
                 * pending is a static that persists across the bounce, so no SPC
                 * time is dropped — only deferred to the next real flush. (No-op
                 * under SNES_COSIM_APU_SHARED: pending never accumulates there, so
                 * the co-sim gates are unaffected.) */
                if (s_apu_pending_master >= bridge_bounce_flush_thresh())
                    bridge_apu_flush(cpu);
                int _apu_drv = g_interp_apu_driving;
                g_interp_apu_driving = 0;
                int _saved_bounce_base = s_interp_bounce_recomp_base;
                int _saved_bounce_owner = s_interp_bounce_owner_depth;
                s_interp_bounce_recomp_base = g_recomp_stack_top;
                s_interp_bounce_owner_depth = s_interp_bridge_depth;
                g_interp_bridge_bounces++;
                if (g_interp_bridge_bounce_hook)
                    g_interp_bridge_bounce_hook(target & 0xFFFFFFu,
                                                cpu_m_flag() ? 1 : 0,
                                                cpu_x_flag() ? 1 : 0);
                s_lle_next_unwind_is_deadline = 0;
                interp_edge_note(pc_before, target, INTERP_EDGE_AOT_CALL, op,
                                 (uint16_t)_sp_pre);
                g_interp_wlog_pc24 = 0;
                RecompReturn _air = cpu_dispatch_pc_paired(cpu, target, _fs);
                /* A non-NORMAL return: the records are re-established below
                 * where the callee's frame is known to be still on the stack
                 * (the yield unwind this frame consumes), dropped otherwise. */
                const int _tail_keep = tail_ok ? tail_j + 1 : tail_n;
                if (_air != RECOMP_RETURN_NORMAL) tail_n = 0;   /* stack no longer as recorded */
                s_interp_bounce_owner_depth = _saved_bounce_owner;
                s_interp_bounce_recomp_base = _saved_bounce_base;
                g_interp_apu_driving = _apu_drv;
                sync_cpu_to_interp(cpu, &in);
                if (_ibrw)
                    fprintf(stderr, "[ibr] call op=$%02X pc=$%06X -> $%06X "
                            "sp_pre=$%04X aot_ret=%d sp_post=$%04X\n",
                            op, (unsigned)pc_before, (unsigned)target,
                            (unsigned)_sp_pre, (int)_air, (unsigned)BIN_R(sp));
                const uint32_t ret = tail_ok ? tail_frames[tail_j].ret_pc24 :
                    (pc_before + (uint32_t)call_len +
                     (uint32_t)cpu_dispatch_inline_arg_bytes(target)) & 0xFFFFFF;
                edge_expect = ret;
                if (_air != RECOMP_RETURN_NORMAL) {
                    if (s_lle_unwind_active) {
                        if (s_lle_unwind_is_deadline) {
                            /* A deadline returns to the scheduler host, not
                             * the immediate bounce owner. Clearing it in a
                             * nested gap lets its compiled caller continue
                             * with inner guest frames still on the stack.
                             * Preserve the sentinel through every gap; only
                             * the scheduler publishes the suspended PC. */
                            if (yield_pc) {
                                lle_resume_set(s_lle_unwind_pc24,
                                               INTERP_RESUME_SITE_DEADLINE_UNWIND,
                                               BIN_R(sp));
                                s_lle_unwind_active = 0;
                                s_lle_unwind_owner_depth = 0;
                                s_lle_unwind_is_deadline = 0;
                            }
                            sync_interp_to_cpu(&in, cpu);
                            bridge_apu_flush(cpu);
                            return 1;
                        }
                        if (s_lle_unwind_owner_depth == s_interp_bridge_depth) {
                            if (getenv("SNESRECOMP_YIELD_STACK_DIAG") &&
                                snes_frame_counter >= 5390) {
                                fprintf(stderr,
                                        "[yield_stack] frame=%d bounce=$%06X "
                                        "sp_pre=$%04X sp_unwind=$%04X "
                                        "resume=$%06X\n",
                                        snes_frame_counter, (unsigned)target,
                                        (unsigned)_sp_pre, (unsigned)BIN_R(sp),
                                        (unsigned)s_lle_unwind_pc24);
                            }
                            /* Fiber-free yield: the bounced body reached a
                             * yield primitive; its stub unwound the host
                             * stack to here. Consume the request and resume
                             * interpreting at the primitive's REAL ROM entry
                             * — cpu is exactly as the compiled callsite left
                             * it (JSR frame pushed for JSR-reached
                             * primitives), so the interpreted coroutine
                             * switch runs byte-exact. */
                            resume_ring_note(INTERP_RESUME_SITE_YIELD_UNWIND,
                                             INTERP_RESUME_KIND_UNWIND_CONSUME,
                                             pc_before, s_lle_unwind_pc24,
                                             cpu_S());
                            s_lle_unwind_active = 0;
                            s_lle_unwind_owner_depth = 0;
                            s_lle_unwind_is_deadline = 0;
                            sync_cpu_to_interp(cpu, &in);
                            BIN_W(k, (uint8)((s_lle_unwind_pc24 >> 16) & 0xFF));
                            in.pc = (uint16)(s_lle_unwind_pc24 & 0xFFFF);
                            interp_edge_note(pc_before, s_lle_unwind_pc24,
                                             INTERP_EDGE_EXTERNAL, op, BIN_R(sp));
                            edge_expect = s_lle_unwind_pc24 & 0xFFFFFFu;
#if SNESRECOMP_TAIL_FRAMES_KEEP
                            /* The compiled body handed control back from
                             * inside the call: its return frame is still on
                             * the stack, with the frames recorded before it.
                             * Keep them, and record this call's own, so a
                             * later jump to a compiled routine can still run
                             * it under that return (each record is checked
                             * against S and the stack bytes when used). */
                            tail_n = _tail_keep;
                            if (!tail_ok && is_call && BIN_R(sp) <= _sp_pre) {
                                while (tail_n > 0 && tail_frames[tail_n - 1].s_after <= _sp_pre)
                                    tail_n--;
                                if (tail_n == (int)(sizeof tail_frames / sizeof tail_frames[0])) {
                                    memmove(&tail_frames[0], &tail_frames[1],
                                            sizeof tail_frames - sizeof tail_frames[0]);
                                    tail_n--;
                                }
                                tail_frames[tail_n].s_after = _sp_pre;
                                tail_frames[tail_n].size =
                                    cpu_dispatch_inline_arg_bytes(target) ? 0 : _fs;
                                tail_frames[tail_n].ret_pc24 =
                                    (pc_before + (uint32_t)call_len) & 0xFFFFFF;
                                tail_n++;
                            }
#endif
                            if (_ibrw)
                                fprintf(stderr, "[ibr] yield-unwind -> $%06X "
                                        "sp=$%04X yield_pc=$%06X sched=%d "
                                        "depth=%d\n",
                                        (unsigned)s_lle_unwind_pc24,
                                        (unsigned)BIN_R(sp),
                                        (unsigned)yield_pc,
                                        s_lle_sched_depth,
                                        s_interp_bridge_depth);
                            continue;
                        }
                        /* Nested non-scheduler frame during an active yield
                         * unwind: end this frame; the tier helper that owns
                         * it re-emits the sentinel into its compiled caller
                         * so the unwind keeps propagating. */
                        sync_interp_to_cpu(&in, cpu);
                        return 1;
                    }
                    /* SKIP_1 normally means the bounced AOT root's guest
                     * return frame was already consumed. When S remains at or
                     * below this interpreter's entry watermark, the
                     * interpreter is that root's caller: consume the single
                     * host-frame skip and resume at the post-call
                     * continuation. This is the mixed-tier equivalent of a
                     * generated caller receiving SKIP_1 and returning NORMAL
                     * after skipping its body.
                     *
                     * SKIP_2+, or even SKIP_1 after S crossed above this
                     * interpreter's watermark, belongs to an ancestor outside
                     * this interpreter frame. Preserve that non-local return
                     * instead of resuming at ret. */
                    const int _skip_crossed_owner =
                        interp_owner_crossed(BIN_R(sp));
                    if (_air != RECOMP_RETURN_SKIP_1 ||
                        _skip_crossed_owner) {
                        return bridge_nlr_exit(cpu, &in, yield_pc, _air, target, pc_before,
                                               _sp_pre, s_enter);
                    }
                }
                BIN_W(k, (uint8)((ret >> 16) & 0xFF));
                in.pc = (uint16)(ret & 0xFFFF);
                if (tail_ok) tail_n = tail_j;   /* that call (and any inside it) has returned */
                /* Resume-task mode: a successful bounce is forward progress
                 * (incl. a bounced yield that just slept a frame on its fiber);
                 * the cap should only catch interp-side wedges, not bound the
                 * resumed task's lifetime. */
                if (reset_cap_on_bounce) steps = 0;
            } else if (is_call) {
                /* Interpreted call: record its frame for tail jumps. */
#if SNESRECOMP_TAIL_FRAMES_KEEP
                /* Records at or below this frame's position are of frames the
                 * stack has since unwound past (a helper that pulls its own
                 * return address never reaches the RTS that would pop its
                 * record). Left in, sixteen of them push out the record of
                 * the frame a later tail jump needs. */
                while (tail_n > 0 && tail_frames[tail_n - 1].s_after <= BIN_R(sp))
                    tail_n--;
#endif
                if (tail_n == (int)(sizeof tail_frames / sizeof tail_frames[0])) {
                    memmove(&tail_frames[0], &tail_frames[1], sizeof tail_frames - sizeof tail_frames[0]);
                    tail_n--;
                }
                tail_frames[tail_n].s_after = BIN_R(sp);
                tail_frames[tail_n].size = cpu_dispatch_inline_arg_bytes(target) ? 0
                                           : (op == 0x22) ? 3 : 2;
                tail_frames[tail_n].ret_pc24 = (pc_before + (uint32_t)call_len) & 0xFFFFFF;
                tail_n++;
                /* No compiled variant for the live (m,x) → keep interpreting
                 * into the target (coverage-gap path). Recorded independent
                 * of bounce POLICY (a bounce-off harvest soak must still see
                 * gaps) but only for genuine gaps — never for targets that
                 * have a body and merely weren't bounced. */
                if (!has_body)
                    tier2_record(pc_before, target, tier2_entry_mx(cpu),
                                 TIER2_KIND_CALL_GAP, 2);
                if (_ibrw)
                    fprintf(stderr, "[ibr] call op=$%02X pc=$%06X -> $%06X "
                            "(interp into target) sp=$%04X\n",
                            op, (unsigned)pc_before, (unsigned)target, (unsigned)BIN_R(sp));
            }
            /* A jump that was not run compiled carries on through the rest
             * of the step like any other instruction. */
            if (is_call || tail_bounced) continue;
        }

        /* Host-invoked interrupt handlers (stop_on_rti) must NOT use the
         * RTS/RTL-past-s_enter watermark. Games commonly switch to a private
         * NMI/IRQ stack (TCS to a higher S) and JSR helpers there; the first
         * RTS on that stack would look like "returned past entry" and abort
         * the handler mid-flight — leaving re-entrancy guards stuck (Metal
         * Warriors: TSB $12=#$8000, never TRB) and DMA queues unserviced.
         * Interrupt runs exit only on the architectural RTI below. */
        if (is_ret) {   /* pop the matching interpreted call, or forget them all */
            if (tail_n > 0 && tail_frames[tail_n - 1].s_after == sp_before &&
                tail_frames[tail_n - 1].size == (op == 0x6B ? 3 : 2))
                tail_n--;
            else
                tail_n = 0;
        }
        if (is_ret && !yield_pc && !stop_on_rti) {
            if (_ibrw)
                fprintf(stderr, "[ibr] ret  op=$%02X pc=$%06X sp=$%04X "
                        "(s_enter=$%04X exit=%d)\n",
                        op, (unsigned)pc_before, (unsigned)BIN_R(sp),
                        (unsigned)s_enter, (int)((uint16_t)BIN_R(sp) > s_enter));
            if ((uint16_t)BIN_R(sp) > s_enter) {
                /* The interpreted routine returned past its entry depth. */
                if (out_return_pc)
                    *out_return_pc = ((uint32_t)BIN_R(k) << 16) | in.pc;
                sync_interp_to_cpu(&in, cpu);
                bridge_apu_flush(cpu);
                return 1;
            }
        }
#if SNESRECOMP_INTERP_BURST
        /* Burst: the instructions that follow in a straight line (forward,
         * same bank, not a call, return, jump or halt) run in this small
         * loop instead of going round the big one. Each does what a step of
         * the big loop does for such an instruction -- the same checks
         * before it, the same clock, refresh, beam and APU accounting after
         * it, in the same order -- and anything the big loop would treat
         * specially ends the burst before that instruction, untouched. What
         * is left out is the code a plain instruction never needs (the
         * detector away from loop heads, call and tail-jump handling, the
         * diagnostics), which is most of the loop's size.
         *
         * This is also the contract a translated block has to meet; the
         * interpreter core stands in for generated code here. */
#if SNESRECOMP_INTERP_BURST == 2
        if (burst_ok && apu_batch_always && SNESRECOMP_LAZY_BEAM
#if SNESRECOMP_WAIT_REPLAY
            && !wr_n
#endif
            ) {
            BridgeLeanArgs la;
            la.pc_before = pc_before; la.entry_pc24 = entry_pc24; la.q_prev_pc = q_prev_pc;
            la.auto_quiescent = auto_quiescent; la.steps = steps; la.step_cap = step_cap;
            la.apu_flush_thresh = apu_flush_thresh;
            la.progress_write_epoch = progress_write_epoch;
            la.progress_dynamic_epoch = progress_dynamic_epoch;
            la.out_landing = out_landing;
            la.ret_limit = (yield_pc || stop_on_rti) ? 0xFFFFFFFFu : (uint32_t)s_enter;
            la.tail_frames = tail_frames; la.tail_n = &tail_n;
            { const uint32_t tcat_ln = tcat_enter(TCAT_LEAN);
              bridge_lean_run(cpu, &in, &la);
              tcat_leave(tcat_ln); }
            steps = la.steps; q_prev_pc = la.q_prev_pc;
            progress_write_epoch = la.progress_write_epoch;
            progress_dynamic_epoch = la.progress_dynamic_epoch;
        }
#else
#if SNESRECOMP_WAIT_REPLAY
        if (burst_ok && !wr_n) {       /* (a lap being recorded is stepped) */
#else
        if (burst_ok) {
#endif
            uint32_t prev = pc_before;
            for (;;) {
                const uint32_t bpc = ((uint32_t)BIN_R(k) << 16) | in.pc;
                if (bpc <= prev || ((bpc ^ prev) >> 16) || steps + 1 >= step_cap) break;
                const uint8_t *const pg = cpu_fast_map_page(bpc);
                if (!pg || k_burst_stop[pg[bpc & 0x1FFFu]]) break;
#ifdef N64_STATE_AT_PC
                if (bpc == (uint32_t)(N64_STATE_AT_PC)) break;
#endif
                if (auto_quiescent) {
                    if (!BIN_R(i) && g_snes->inIrq) break;
                    if (s_lle_master_deadline && g_master_cycles >= s_lle_master_deadline) break;
                }
                steps++;
#ifdef N64_TIME_CATS
                g_tcat_iters++;
#endif
                RtlGuestScopeCheckpoint();
                snes_refresh_charge_inline(g_master_cycles);
                if (auto_quiescent) q_prev_pc = bpc;   /* (forward: never a loop head) */
                s_interp_bus_master = 0;
                s_interp_bus_cycles = 0;
                s_interp_bus_timing_active = 1;
                g_interp_wlog_pc24 = bpc & 0xFFFFFFu;
                g_coprocessor_master_cycles = g_master_cycles;
#ifdef N64_INTERP_REPORT
                const uint32_t brep_mx = (uint32_t)(BIN_R(mf) ? 1u << 25 : 0) | (BIN_R(xf) ? 1u << 24 : 0);
#endif
#ifdef N64_JIT_REPORT
                s_jr_slow = 0;
#endif
                const uint32_t btcat = tcat_enter(TCAT_OPCODE);
                int bcyc = interp816_runOpcode(&in);
                tcat_leave(btcat);
#ifdef N64_TIME_CATS
                g_tcat_ops++;
#endif
#ifdef N64_INTERP_REPORT
                s_rep_total += (uint32_t)bcyc;
                s_rep_insns++;
                interp_rep_add(s_rep_pc, kInterpRepPc, (bpc & 0xffffff) | brep_mx, (uint32_t)bcyc);
                interp_rep_add(s_rep_entry, kInterpRepEntry, (entry_pc24 & 0xffffff) | brep_mx, (uint32_t)bcyc);
#endif
#ifdef N64_JIT_REPORT
                jr_step((bpc & 0xffffff) | brep_mx, pg[bpc & 0x1FFFu], 0);
#endif
                s_interp_bus_timing_active = 0;
                if (bcyc <= 0) bcyc = 1;
                {
                    const unsigned internal = (unsigned)bcyc > s_interp_bus_cycles
                                                  ? (unsigned)bcyc - s_interp_bus_cycles : 0;
                    const uint64_t master = BRIDGE_CPU_CLOCKS(s_interp_bus_master + (uint64_t)internal * 6u);
                    g_interp_bridge_steps++;
                    g_master_cycles += master;
                    snes_refresh_charge_inline(g_master_cycles);
                    g_coprocessor_master_cycles = g_master_cycles;
                    bridge_beam_after_step(cpu);
                    if (apu_batch_always || rtl_apu_extended_frame_timing() ||
                        !interp_bridge_use_absolute_apu_timeline(
                            rtl_apu_frame_timeline_active(),
                            g_snes && cart_has_sa1(g_snes->cart), false)) {
                        s_apu_pending_master += master;
                        if (BRIDGE_APU_FLUSH_DUE(apu_flush_thresh)) bridge_apu_flush(cpu);
                    }
                    idle_cost[steps & 63].master = master;
                    idle_cost[steps & 63].cyc = (uint8_t)bcyc;
                    idle_cost[steps & 63].open_bus = g_open_bus;
                    idle_cost[steps & 63].port_mask = 0;
                }
                if (auto_quiescent &&
                    (progress_write_epoch != g_interp_bridge_write_epoch ||
                     progress_dynamic_epoch != s_interp_dynamic_progress_epoch)) {
                    progress_write_epoch = g_interp_bridge_write_epoch;
                    progress_dynamic_epoch = s_interp_dynamic_progress_epoch;
#if !SNESRECOMP_LLE_APU_PROGRESS_FLUSH
                    if (!bridge_apu_guest_time_ready())
#endif
                    bridge_apu_flush(cpu);
                    steps = 0;
                }
                if (steps == 0 && out_landing)
                    *out_landing = ((uint32_t)BIN_R(k) << 16) | in.pc;
                prev = bpc;
            }
        }
#endif   /* SNESRECOMP_INTERP_BURST == 2 */
#endif
    }

    /* Step cap hit — contained bail. Sync so observable state is consistent;
     * the caller treats a 0 return as "gap not cleanly resolved". */
    bridge_cap_report(cpu, &in, entry_pc24, yield_pc, yield_flag_addr, head, itn);
idle_replay_step_cap:
    if (trace) {
        itrace_dump(entry_pc24, head, (int)(itn < 8 ? itn : 8), ring, itn);
        interp_bridge_dump_recent_edges(64, stderr);
        interp_bridge_dump_resume_ring(32, stderr);
    }
    /* Save the current PC so the frame driver can resume from where the
     * interpreter left off, rather than restarting at the RESET vector.
     * Without this, a step-cap bail during a vblank-poll or SPC-handshake
     * loop causes the game to re-enter boot code every frame, stalling
     * at $C8F425/$C085CD forever.
     *
     * CRITICAL: skip this for interrupt handlers (stop_on_rti). If an NMI
     * or IRQ handler hits the step cap mid-execution, saving its PC as the
     * resume point causes the main bridge to resume INSIDE the handler on
     * the next frame — creating an infinite loop of NMI→step-cap→NMI.
     * Interrupt handlers must complete (RTI) or be discarded entirely;
     * the caller (so_rtl.c) saves/restores the CPU stack to handle bail. */
    if (!stop_on_rti)
        lle_resume_set(((uint32_t)BIN_R(k) << 16) | in.pc, INTERP_RESUME_SITE_STEP_CAP, BIN_R(sp));
    sync_interp_to_cpu(&in, cpu);
    bridge_apu_flush(cpu);
    /* Post-sync diagnostic: decode the instruction at step-cap PC */
    bridge_cap_diag(cpu, &in);
#ifdef SNESRECOMP_INTERP_PROFILE
    { extern uint64_t g_interp_total_steps;
      g_interp_total_steps += (uint64_t)(steps > 0 ? steps : 0); }
#endif
    return 0;
}


/* (BridgeRunScratch) A run with its arrays on the stack: the default, and the
 * fallback when every slot is taken. */
static __attribute__((noinline)) int bridge_run_core_stack(
    CpuState *cpu, uint32_t entry_pc24, uint16_t s_exit, uint32_t *out_landing,
    uint32_t *out_return_pc, uint32_t yield_pc, uint16_t yield_flag_addr,
    uint8_t yield_flag_value, int reset_cap_on_bounce, const uint32_t *stop_pcs, int n_stop,
    int stop_on_rti) {
    BridgeRunScratch local;
    return _interp_run_core(cpu, entry_pc24, s_exit, out_landing, out_return_pc, yield_pc,
                            yield_flag_addr, yield_flag_value, reset_cap_on_bounce, stop_pcs,
                            n_stop, stop_on_rti, &local);
}

/* ── interpreter attribution scope ────────────────────────────────────────
 *
 * Every bridge run pushes a synthesized name (interp@$XXXXXX, the entry PC)
 * onto the recomp call stack and installs it as g_last_recomp_func for the
 * run's duration. The debug server's write rings (VramTraceEntry.func/stack,
 * OamWriteEntry.func) copy those at write time, so without this an
 * interpreted write is attributed to the stale enclosing AOT frame — or, in
 * a whole-program-LLE port, to nothing at all. The entry PC is the useful
 * identity: it is the exact guest continuation being interpreted, which may
 * be inside a function. This scope is not a compiled return target. Nested
 * calls that bounce to compiled
 * bodies push their own names over this one, so only still-interpreted
 * depth stays attributed to the bridge entry.
 *
 * Names are interned in a fixed open-addressed table: RecompStackPush keeps
 * the pointer, not a copy, so it must outlive the run. On table overflow a
 * shared static name is returned rather than evicting — attribution degrades
 * to "some interpreted code", never to a dangling pointer.
 */
extern const char *g_last_recomp_func; /* common_cpu_infra.c */

#ifndef INTERP_SCOPE_NAMES
#define INTERP_SCOPE_NAMES 4096u /* power of two; ~1400 tier sites seen in MMX */
#endif
static char s_interp_scope_names[INTERP_SCOPE_NAMES][20];
static uint32_t s_interp_scope_pc[INTERP_SCOPE_NAMES];
static uint8_t s_interp_scope_used[INTERP_SCOPE_NAMES];

static const char *interp_scope_name(uint32_t pc24) {
    pc24 &= 0xFFFFFFu;
    uint32_t h = (pc24 * 2654435761u) & (INTERP_SCOPE_NAMES - 1u);
    for (uint32_t probe = 0; probe < INTERP_SCOPE_NAMES; probe++) {
        uint32_t slot = (h + probe) & (INTERP_SCOPE_NAMES - 1u);
        if (!s_interp_scope_used[slot]) {
            s_interp_scope_used[slot] = 1;
            s_interp_scope_pc[slot] = pc24;
            snprintf(s_interp_scope_names[slot],
                     sizeof(s_interp_scope_names[slot]),
                     "interp@$%06X", (unsigned)pc24);
            return s_interp_scope_names[slot];
        }
        if (s_interp_scope_pc[slot] == pc24)
            return s_interp_scope_names[slot];
    }
    return "interp@(table full)";
}

/* Wrapper: mark the interp tier as APU-driving for the whole run (nesting-safe
 * save/restore) so rtl_accumulate_apu_catchup skips the per-touch synthetic
 * estimate — the core advances the SPC per opcode instead. */
static int interp_bridge_run_ex2(CpuState *cpu, uint32_t entry_pc24,
                                 uint16_t s_exit, uint32_t *out_landing,
                                 uint32_t *out_return_pc,
                                 uint32_t yield_pc, uint16_t yield_flag_addr,
                                 uint8_t yield_flag_value,
                                 int reset_cap_on_bounce,
                                 const uint32_t *stop_pcs, int n_stop,
                                 int stop_on_rti) {
    int _saved = g_interp_apu_driving;
    g_interp_apu_driving = 1;
    if (yield_pc) s_lle_sched_depth++;
    const uint32_t _saved_sched_yield_pc    = s_sched_yield_pc;
    const uint16_t _saved_sched_flag_addr   = s_sched_yield_flag_addr;
    const uint8_t  _saved_sched_flag_value  = s_sched_yield_flag_value;
    if (yield_pc && yield_pc != 0xFFFFFFFEu) {
        s_sched_yield_pc         = yield_pc;
        s_sched_yield_flag_addr  = yield_flag_addr;
        s_sched_yield_flag_value = yield_flag_value;
    }
    const uint16_t _saved_owner_exit_s = s_interp_owner_exit_s;
    const int _saved_owner_exit_valid = s_interp_owner_exit_valid;
    const int _saved_owner_is_scheduler = s_interp_owner_is_scheduler;
    s_interp_owner_exit_s = s_exit;
    s_interp_owner_exit_valid = 1;
    s_interp_owner_is_scheduler = yield_pc != 0;
    s_interp_bridge_depth++;
    /* Attribution scope (see interp_scope_name above). Saved/restored rather
     * than assumed clean: a bounce chain re-enters this wrapper with an AOT
     * name installed, and that name must come back on our exit. */
    const char *_saved_func = g_last_recomp_func;
    const char *_scope_name = interp_scope_name(entry_pc24);
    g_last_recomp_func = _scope_name;
    RecompStackPushInterpreter(_scope_name);
#ifdef N64_INTERP_REPORT
    extern uint32_t snesrecomp_apu_ticks(void);
    const uint32_t rep_t0 = snesrecomp_apu_ticks();
#endif
    const uint32_t tcat_prev = tcat_enter(TCAT_INTERP);
    int _r;
    {
        BridgeRunScratch *sc = NULL;
#if SNESRECOMP_BRIDGE_SCRATCH
        for (int i = 0; i < kBridgeScratchSlots; i++)
            if (!s_bridge_scratch[i].in_use) { sc = &s_bridge_scratch[i]; break; }
#endif
        if (sc) {
            sc->in_use = 1;
            _r = _interp_run_core(cpu, entry_pc24, s_exit, out_landing, out_return_pc, yield_pc,
                                  yield_flag_addr, yield_flag_value, reset_cap_on_bounce,
                                  stop_pcs, n_stop, stop_on_rti, sc);
            sc->in_use = 0;
        } else {
            _r = bridge_run_core_stack(cpu, entry_pc24, s_exit, out_landing, out_return_pc,
                                       yield_pc, yield_flag_addr, yield_flag_value,
                                       reset_cap_on_bounce, stop_pcs, n_stop, stop_on_rti);
        }
    }
    tcat_leave(tcat_prev);
#ifdef N64_RUNLOG_FROM
    /* Check builds: where each interpreter run in a frame window started and
     * left, and at what clock (-DN64_RUNLOG_FROM=a -DN64_RUNLOG_TO=b). */
    if (snes_frame_counter >= N64_RUNLOG_FROM && snes_frame_counter <= N64_RUNLOG_TO) {
        extern void n64_platform_log(const char *fmt, ...);
        n64_platform_log("[run] f %d entry %06lx%s -> resume %06lx master %llu steps %llu s %04x\n",
                         snes_frame_counter, (unsigned long)(entry_pc24 & 0xffffff),
                         stop_on_rti ? " (interrupt)" : "", (unsigned long)s_lle_resume_pc24,
                         (unsigned long long)g_master_cycles, (unsigned long long)g_interp_bridge_steps,
                         (unsigned)cpu_S());
    }
#endif
#ifdef N64_INTERP_REPORT
    s_rep_ticks += snesrecomp_apu_ticks() - rep_t0;
    s_rep_calls++;
#endif
    bridge_beam_catchup(cpu);  /* lazy beam: hand back a beam that is current */
    g_interp_wlog_pc24 = 0;  /* control returns to compiled code */
    RecompStackPop();
    g_last_recomp_func = _saved_func;
    s_interp_bridge_depth--;
    s_interp_owner_exit_s = _saved_owner_exit_s;
    s_interp_owner_exit_valid = _saved_owner_exit_valid;
    s_interp_owner_is_scheduler = _saved_owner_is_scheduler;
    s_sched_yield_pc         = _saved_sched_yield_pc;
    s_sched_yield_flag_addr  = _saved_sched_flag_addr;
    s_sched_yield_flag_value = _saved_sched_flag_value;
    if (yield_pc) {
        s_lle_sched_depth--;
        /* A pending yield unwind must have been consumed by this frame's
         * bounce site; anything still armed here would mis-fire on a later
         * unrelated non-NORMAL return. Contained: clear + log. */
        if (s_lle_unwind_active) {
            s_lle_unwind_active = 0;
            s_lle_unwind_owner_depth = 0;
            s_lle_unwind_is_deadline = 0;
            s_lle_next_unwind_is_deadline = 0;
            fprintf(stderr, "[interp_bridge] stale LLE yield unwind cleared "
                    "at scheduler exit (pc=$%06X)\n",
                    (unsigned)s_lle_unwind_pc24);
        }
    }
    g_interp_apu_driving = _saved;
    return _r;
}

/* Public entry: exit watermark = the current stack depth (the routine is
 * entered balanced at cpu->S). */
int interp_bridge_run(CpuState *cpu, uint32_t entry_pc24) {
    return interp_bridge_run_ex2(cpu, entry_pc24, cpu_S(), NULL, NULL,
                                 0, 0, 0, 0, NULL, 0, 0);
}

/* Save-state task resume: interpret a suspended task from its recorded yield
 * return address (an arbitrary mid-function guest PC) with a caller-supplied
 * base-stack watermark. Calls bounce to compiled bodies via the paired ABI —
 * including the yield HLEs, which suspend the hosting fiber exactly like the
 * compiled path. Returns 1 when the task's top-level RTS unwinds past
 * task_base_s (task finished), 0 on a step-cap wedge bail. The cap resets on
 * every successful bounce, so it bounds interp-side wedges, not task life. */
int interp_bridge_resume_task(CpuState *cpu, uint32_t resume_pc24,
                              uint16_t task_base_s,
                              const uint32_t *stop_pcs, int n_stop) {
    return interp_bridge_run_ex2(cpu, resume_pc24, task_base_s, NULL, NULL,
                                 0, 0, 0, 1, stop_pcs, n_stop, 0);
}

/* Faithful LLE of an infinite cooperative-scheduler loop: run the real guest
 * scheduler under interp816 from entry_pc24, dispatching its tasks (which bounce
 * to compiled bodies via the paired ABI), and yield after one frame's slot walk
 * — when the loop reaches yield_pc (its vblank-wait spin) with the flag at
 * flag_addr cleared. Replaces a hand-written C scheduler HLE with the actual
 * ROM code. Returns 1 on clean yield, 0 on step-cap bail. */
int interp_bridge_run_scheduler(CpuState *cpu, uint32_t entry_pc24,
                                uint32_t yield_pc, uint16_t flag_addr) {
    return interp_bridge_run_loop(cpu, entry_pc24, yield_pc, flag_addr, 0);
}

int interp_bridge_run_loop(CpuState *cpu, uint32_t entry_pc24,
                           uint32_t yield_pc, uint16_t flag_addr,
                           uint8_t flag_value) {
    return interp_bridge_run_ex2(cpu, entry_pc24, cpu_S(), NULL, NULL, yield_pc,
                                 flag_addr, flag_value, 0, NULL, 0, 0);
}

#ifdef SNESRECOMP_INTERP_PROFILE
extern uint64_t bridgeq_prof_calls;
extern double bridgeq_prof_ms;
#endif
int interp_bridge_run_until_quiescent(CpuState *cpu, uint32_t entry_pc24) {
#ifdef SNESRECOMP_INTERP_PROFILE
    { clock_t _t0 = clock();
      bridgeq_prof_calls++;
      int _r = interp_bridge_run_ex2(cpu, entry_pc24, cpu_S(), NULL, NULL,
                                     0xFFFFFFFEu, 0, 0, 0, NULL, 0, 0);
      bridgeq_prof_ms += 1000.0 * ((double)(clock() - _t0)) / CLOCKS_PER_SEC;
      return _r; }
#endif
    return interp_bridge_run_ex2(cpu, entry_pc24, cpu_S(), NULL, NULL,
                                 0xFFFFFFFEu, 0, 0, 0, NULL, 0, 0);
}

int interp_bridge_run_interrupt(CpuState *cpu, uint32_t entry_pc24) {
    /* Always-on per-frame tally. This is the single choke point every host
     * runs an architectural interrupt handler through, so counting here
     * cannot miss a delivery the way a per-host hook would. */
    ppudma_note_interrupt(g_snes && g_snes->inNmi);
    return interp_bridge_run_ex2(cpu, entry_pc24, cpu_S(), NULL, NULL,
                                 0, 0, 0, 0, NULL, 0, 1);
}

/* ── tier-down entry (called from generated indirect-dispatch defaults) ───── */

extern int snes_frame_counter;

static long s_tier_hits = 0;
long interp_tier_hit_count(void) { return s_tier_hits; }

/* Aggregate tier-2 coverage stats for the interp_stats TCP command. */
void interp_tier2_stats(int *sites, unsigned long long *clean,
                        unsigned long long *bail);

/* Count each coverage-gap tier-down. The value is exposed through structured
 * coverage manifests and tests; runtime execution does not print per-hit
 * diagnostics. */
static void interp_tier_note(uint32_t target_pc24) {
    (void)target_pc24;
    ++s_tier_hits;
}

/* Optional bounded coverage observations. Completion is evidence about this
 * invocation, never proof that an address is a function or safe to compile.
 * Counters are cumulative within an identity-bound capture session. */
typedef struct {
    uint32_t site_pc24;
    uint32_t target_pc24;
    uint8_t  mx;    /* ((m_flag&1)<<1)|(x_flag&1): 0=M0X0 1=M0X1 2=M1X0 3=M1X1 */
    uint8_t  kind;  /* TIER2_KIND_* */
    uint64_t clean_hits; /* completed bounded invocations only */
    uint64_t observed_hits, yielded_hits, pending_hits, sequence;
    unsigned journaled_outcomes;
    const char *fallback_reason;
    uint64_t bail_hits;
    int32_t  first_frame;
    int32_t  last_frame;
} Tier2CovSite;
static Tier2CovSite *g_tier2_cov;
static int          g_tier2_cov_count;
static int          g_tier2_cov_capacity;
static uint64_t     g_tier2_cov_overflow;
static uint64_t     g_tier2_journal_failures;
static uint32_t *g_tier2_lookup; /* 2x maximum tuple count, allocated only when enabled */
static void tier2_emit_row(FILE *f, const Tier2CovSite *s);
static void tier2_journal_row(Tier2CovSite *s);
static int tier2_outcome(int ok) {
    return (s_lle_unwind_active || s_lle_wai_yield) ? 3 : (ok ? 1 : 0);
}

void interp_tier2_stats(int *sites, unsigned long long *clean,
                        unsigned long long *bail) {
    unsigned long long c = 0, b = 0;
    for (int i = 0; i < g_tier2_cov_count; i++) {
        c += g_tier2_cov[i].clean_hits;
        b += g_tier2_cov[i].bail_hits;
    }
    if (sites) *sites = g_tier2_cov_count;
    if (clean) *clean = c;
    if (bail)  *bail  = b;
}

static const char *tier2_mx_str(uint8_t mx);
static const char *tier2_kind_str(uint8_t k);

/* ── RAM-resident routine discovery (static-coverage burn-down) ────────────
 * A tier-2 target in a RAM bank ($7E/$7F) is code the game built/copied into
 * RAM at runtime — it is not in ROM, so the static analyzer never sees it and
 * it can only run via the interpreter. We snapshot every such routine here so
 * an offline pass can declare it per-game and AOT-compile the *actual bytes*
 * (faithful literal recompilation of RAM code, guarded by a runtime byte-match;
 * NOT a semantic HLE reimplementation). Deduped by entry PC.
 *
 * Faithfulness gate: on the first sightings we re-hash the live bytes; any
 * change flags the routine `nondeterministic` — meaning a snapshot is NOT safe
 * to hardcode and it must stay on the interpreter. A deterministic routine
 * (e.g. SMW OAMResetRoutine, an unrolled OAM clear built from constants) is
 * safe to promote. Always-on and bounded; an overflow counter never lies. */
#define RAM_ROUTINE_MAX      64
#define RAM_ROUTINE_SNAP     512   /* bytes captured from the entry PC */
#define RAM_ROUTINE_VERIFY   64    /* first N sightings, then every 256 hits */
typedef struct {
    uint32_t entry_pc24;
    uint32_t first_caller;      /* site of the first dispatch we saw */
    uint8_t  mx;                /* entry (m,x) at first sighting */
    uint8_t  nondeterministic;  /* live bytes changed between sightings */
    uint16_t likely_len;        /* entry..first RTL/RTS/RTI (<=SNAP); 0 = none */
    uint32_t hash;              /* FNV-1a over [entry, likely_len) */
    uint64_t hits;
    int32_t  first_frame;
    uint8_t  snap[RAM_ROUTINE_SNAP];
} RamRoutine;
static RamRoutine g_ram_routines[RAM_ROUTINE_MAX];
static int        g_ram_routine_count;
static uint64_t   g_ram_routine_overflow;

static uint32_t ram_routine_hash(const uint8_t *b, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

/* Preserve the full bounded snapshot. Offline decoding, with its entry mode,
 * establishes extent; a return-shaped operand must never truncate code. */
static void ram_routine_snapshot(uint32_t entry, uint8_t *snap,
                                 uint16_t *likely_len) {
    extern CpuState g_cpu;
    uint8_t  bank = (uint8_t)((entry >> 16) & 0xFF);
    uint16_t addr = (uint16_t)(entry & 0xFFFF);
    uint16_t term = 0; /* extent deliberately unknown until decoded offline */
    for (uint32_t i = 0; i < RAM_ROUTINE_SNAP; i++) {
        uint8_t v = cpu_read8(&g_cpu, bank, (uint16_t)(addr + i));
        snap[i] = v;
        /* Return opcode bytes in operands are not instruction boundaries. */
    }
    *likely_len = term;
}

/* Record a RAM-bank dispatch target. No-op for ROM targets. Called from the
 * tier-2 recorder chokepoint so it dedups with the gap table. */
static void ram_routine_note(uint32_t target, uint32_t site, uint8_t mx) {
    extern int snes_frame_counter;
    uint8_t bank = (uint8_t)(target >> 16);
    /* A numeric target above $7E:0000 is not necessarily RAM: SA-1 LoROM
     * maps ordinary cartridge ROM into $C0-$FF. Only the dedicated $7E/$7F
     * WRAM banks satisfy this recorder's contract. */
    if (bank != 0x7E && bank != 0x7F) return;
    int i;
    for (i = 0; i < g_ram_routine_count; i++)
        if (g_ram_routines[i].entry_pc24 == target && g_ram_routines[i].mx == mx) break;
    if (i == g_ram_routine_count) {
        if (i >= RAM_ROUTINE_MAX) { g_ram_routine_overflow++; return; }
        g_ram_routine_count++;
        RamRoutine *r = &g_ram_routines[i];
        r->entry_pc24       = target;
        r->first_caller     = site;
        r->mx               = mx;
        r->nondeterministic = 0;
        r->hits             = 0;
        r->first_frame      = snes_frame_counter;
        ram_routine_snapshot(target, r->snap, &r->likely_len);
        r->hash = ram_routine_hash(r->snap,
                    r->likely_len ? r->likely_len : RAM_ROUTINE_SNAP);
    } else {
        RamRoutine *r = &g_ram_routines[i];
        /* Bounded determinism re-check: enough to catch a routine that varies,
         * without re-hashing 512 bytes on every hit of a hot path. */
        if (!r->nondeterministic && (r->hits < RAM_ROUTINE_VERIFY || !(r->hits & 255u))) {
            uint8_t  cur[RAM_ROUTINE_SNAP];
            uint16_t ll;
            ram_routine_snapshot(target, cur, &ll);
            uint32_t h = ram_routine_hash(cur, ll ? ll : RAM_ROUTINE_SNAP);
            if (h != r->hash || ll != r->likely_len) r->nondeterministic = 1;
        }
    }
    g_ram_routines[i].hits++;
}

extern const char *rtl_game_title(void);

/* Find or add a tuple and journal its first sighting. outcome is -1 when the
 * target has not run yet, 0 for a contained bail, and 1 for a clean return. */
static int tier2_discover(uint32_t site, uint32_t target, uint8_t mx,
                          uint8_t kind, int outcome) {
    if (!tier2_capture_enabled()) return -1;
    /* Preserve guest addresses. Mapper-aware aliases are an offline view. */
    if (!g_tier2_lookup) {
        g_tier2_lookup = (uint32_t *)calloc(131072, sizeof(uint32_t));
        if (!g_tier2_lookup) { g_tier2_cov_overflow++; return -1; }
    }
    uint32_t h = (site ^ (target * 2654435761u) ^
                  ((uint32_t)mx << 8) ^ kind) & 131071u;
    int i;
    for (;;) {
        if (!g_tier2_lookup[h]) { i = g_tier2_cov_count; break; }
        i = (int)g_tier2_lookup[h] - 1;
        if (g_tier2_cov[i].site_pc24 == site &&
            g_tier2_cov[i].target_pc24 == target &&
            g_tier2_cov[i].mx == mx && g_tier2_cov[i].kind == kind) break;
        h = (h + 1) & 131071u;
    }
    {
        if (i == g_tier2_cov_count) {
            if (i == g_tier2_cov_capacity) {
                if (g_tier2_cov_capacity >= 65536) { g_tier2_cov_overflow++; return -1; }
                int next = g_tier2_cov_capacity ? g_tier2_cov_capacity * 2 : 256;
                Tier2CovSite *grown = (Tier2CovSite *)realloc(
                    g_tier2_cov, (size_t)next * sizeof(*g_tier2_cov));
                if (!grown) { g_tier2_cov_overflow++; return -1; }
                g_tier2_cov = grown;
                g_tier2_cov_capacity = next;
            }
            g_tier2_cov_count++;
            memset(&g_tier2_cov[i], 0, sizeof g_tier2_cov[i]);
            g_tier2_cov[i].site_pc24   = site;
            g_tier2_cov[i].target_pc24 = target;
            g_tier2_cov[i].mx          = mx;
            g_tier2_cov[i].kind        = kind;
            g_tier2_cov[i].fallback_reason = tier2_capture_entry_reason(target, mx);
            g_tier2_cov[i].clean_hits  = 0;
            g_tier2_cov[i].bail_hits   = 0;
            g_tier2_cov[i].first_frame = snes_frame_counter;
            g_tier2_cov[i].last_frame  = snes_frame_counter;

        }
        g_tier2_lookup[h] = (uint32_t)(i + 1);
    }
    if (outcome < 0) {
        g_tier2_cov[i].pending_hits++;
        g_tier2_cov[i].sequence = tier2_capture_next_sequence();
        if (!(g_tier2_cov[i].journaled_outcomes & 1u)) {
            g_tier2_cov[i].journaled_outcomes |= 1u;
            tier2_journal_row(&g_tier2_cov[i]);
        }
    }
    return i;
}

/* Gap tuples remain in a growable structured set for manifest consumers. The
 * first sighting is buffered before target execution. Periodic flush bounds
 * crash loss without putting file I/O on every transfer. */
static void tier2_record(uint32_t site, uint32_t target, uint8_t mx,
                         uint8_t kind, int clean) {
    int i = tier2_discover(site, target, mx, kind, clean ? 1 : 0);
    if (i < 0) return;
    Tier2CovSite *row = &g_tier2_cov[i];
    if (clean == 2) row->observed_hits++;
    else {
        if (row->pending_hits) row->pending_hits--;
        if (clean == 3) row->yielded_hits++;
        else if (clean) row->clean_hits++;
        else row->bail_hits++;
    }
    row->sequence = tier2_capture_next_sequence();
    g_tier2_cov[i].last_frame = snes_frame_counter;
    /* RAM-bank targets are runtime-built code the static pass can't see; snapshot
     * them for the offline AOT-declaration pass. No-op for ROM targets. */
    ram_routine_note(target, site, mx);
    unsigned flag = 1u << (clean + 1);
    if (!(row->journaled_outcomes & flag)) {
        row->journaled_outcomes |= flag;
        tier2_journal_row(row);
    }
}

#ifdef SNESRECOMP_TIER2_TEST
void Tier2CoverageTestRecord(uint32_t site, uint32_t target, uint8_t mx,
                             uint8_t kind, int clean) {
    tier2_record(site, target, mx, kind, clean);
}
#endif

static uint8_t tier2_entry_mx(const CpuState *cpu) {
    return (uint8_t)(((cpu_emulation() & 1) << 2) | ((cpu_m_flag() & 1) << 1) | (cpu_x_flag() & 1));
}

static int interp_run_propagated_return(int result, RecompReturn *out) {
    if (result <= 1) return 0;
    if (out) *out = (RecompReturn)(result - 2);
    return 1;
}

RecompReturn interp_tier_dispatch(CpuState *cpu, uint32_t target_pc24) {
    interp_tier_note(target_pc24);
    const uint8_t mx = tier2_entry_mx(cpu);
    tier2_discover(target_pc24 & 0xFFFFFF, target_pc24 & 0xFFFFFF, mx,
                   TIER2_KIND_DISPATCH, -1);
    /* Interpret the routine the static pass couldn't resolve. It shares cpu's
     * stack, so its RTS/RTL pops the inherited caller frame and the bridge
     * exits past entry; control then unwinds to the dispatcher's caller, same
     * as an AOT tail-dispatch would. (Bail -> still NORMAL: contained, the
     * caller continues; a wedged gap is a bug to surface, not to hang on.) */
    int ok = interp_bridge_run(cpu, target_pc24 & 0xFFFFFF);
    /* No site PC at this absolute-indirect default entry; record site==target
     * so the worklist still names the discovered entry. */
    tier2_record(target_pc24 & 0xFFFFFF, target_pc24 & 0xFFFFFF, mx,
                 TIER2_KIND_DISPATCH, tier2_outcome(ok));
    if (s_lle_unwind_active)   /* yield unwound through this nested frame */
        return (RecompReturn)RECOMP_RETURN_LLE_UNWIND_BASE;
    RecompReturn propagated;
    if (interp_run_propagated_return(ok, &propagated))
        return propagated;
    return RECOMP_RETURN_NORMAL;
}

RecompReturn interp_tier_dispatch_interrupt(CpuState *cpu,
                                            uint32_t target_pc24) {
    cpu_interrupt_context_enter();
    interp_tier_note(target_pc24);
    const uint8_t mx = tier2_entry_mx(cpu);
    tier2_discover(target_pc24 & 0xFFFFFF, target_pc24 & 0xFFFFFF, mx,
                   TIER2_KIND_DISPATCH, -1);
    int ok = interp_bridge_run_ex2(
        cpu, target_pc24 & 0xFFFFFF, cpu_S(), NULL, NULL,
        0, 0, 0, 0, NULL, 0, 1);
    tier2_record(target_pc24 & 0xFFFFFF, target_pc24 & 0xFFFFFF, mx,
                 TIER2_KIND_DISPATCH, tier2_outcome(ok));
    RecompReturn result = s_lle_unwind_active
        ? (RecompReturn)RECOMP_RETURN_LLE_UNWIND_BASE
        : RECOMP_RETURN_NORMAL;
    (void)interp_run_propagated_return(ok, &result);
    cpu_interrupt_context_leave();
    return result;
}

RecompReturn interp_tier_dispatch_tail(CpuState *cpu, uint32_t target_pc24,
                                       uint32_t site_pc24, uint16_t entry_s,
                                       uint8_t hrv) {
    return interp_tier_dispatch_tail_ex(cpu, target_pc24, site_pc24,
                                       entry_s, hrv, false);
}

RecompReturn interp_tier_dispatch_tail_ex(CpuState *cpu, uint32_t target_pc24,
    uint32_t site_pc24, uint16_t entry_s, uint8_t hrv, bool from_indirect) {
    /* This tail transfer abandons every compiled guest frame beneath the AOT
     * root that the active interpreter bounced into.  Starting a new nested
     * interpreter here leaves those host frames live; if the guest continuation
     * loops back through another compiled call (DKC2's sprite dispatcher is one
     * example), each iteration recursively nests another AOT/LLE pair until the
     * host stack overflows.  Use the existing arbitrary-depth control-transfer
     * sentinel to unwind to the owning interpreter and resume there at the tail
     * target.  The guest S/register state is untouched, and ordinary top-level
     * AOT tail fallbacks retain the balanced nested-interpreter path below. */
    if (s_interp_bounce_owner_depth > 0)
        return interp_bridge_lle_yield_unwind(cpu, target_pc24);
    /* A subroutine called inside NMI/IRQ still returns with RTS/RTL. Let an
     * owning interpreter resume first; a nested interrupt interpreter would
     * consume its continuation and RTI before returning to a live AOT caller.
     * Only a tail with no paired subroutine return frame is an interrupt root. */
    if (cpu_interrupt_context_active() && hrv == 0)
        return interp_tier_dispatch_interrupt(cpu, target_pc24);
    return interp_tier_dispatch_balanced(cpu, target_pc24, site_pc24,
                                            entry_s, hrv, from_indirect);
}

/* Upgrade of an unresolved tail-dispatch site (one that would otherwise call
 * cpu_unresolved_abandon_balanced): run the target instead of dropping it. On
 * a clean return the routine's RTS/RTL has balanced the stack; on a bail fall
 * back to the stack-safe abandon so we are never worse than the drop path. */
/* callee_tail < 0: the caller's frame is on top (the routine is interpreted
 * in its place); otherwise the routine's own frame was popped and a return
 * past it resolves as if it were still on top (cpu_resolve_callee_post_return_skip). */
static RecompReturn dispatch_balanced_core(CpuState *cpu, uint32_t target_pc24,
    uint32_t site_pc24, uint16_t entry_s, uint8_t hrv, bool from_indirect,
    int callee_tail) {
    interp_tier_note(target_pc24);
    const uint8_t mx = tier2_entry_mx(cpu);
    const uint8_t kind = from_indirect ? TIER2_KIND_INDIRECT_GOTO
                                      : TIER2_KIND_DISPATCH;
    /* Capture the live guest jump PC, not the canonical generated mirror. */
    if (from_indirect) site_pc24 = target_pc24;
    if (kind == TIER2_KIND_DISPATCH)
        tier2_discover(site_pc24 & 0xFFFFFF, target_pc24 & 0xFFFFFF, mx,
                       kind, -1);
    uint32_t landing = target_pc24 & 0xFFFFFF;
    /* Write-log scope: capture the interp's write sequence for a targeted node
     * so it can be first-divergence-diffed against the AOT body. Gated to the
     * function under investigation; a leaf runs exactly its own writes here. */
    static int wlog_target_init = 0;
    static uint32_t wlog_target_pc24 = 0xBB8CB5u;
    if (!wlog_target_init) {
        const char *wlog_target_env = getenv("SNESRECOMP_WLOG_INTERP_TARGET");
        if (wlog_target_env && *wlog_target_env)
            wlog_target_pc24 = (uint32_t)strtoul(
                wlog_target_env, NULL, 16) & 0xFFFFFFu;
        wlog_target_init = 1;
    }
    const int wlog_this = (
        (target_pc24 & 0xFFFFFFu) == wlog_target_pc24);
    if (wlog_this) wlog_scope_enter("interp:scoped_target");
    /* Unwind watermark is the enclosing function's entry_s (NOT the current S:
     * a PEA+JMP idiom may have pushed a return below entry). Exit when the
     * function RTS/RTLs past entry_s. */
    int ok = interp_bridge_run_ex2(cpu, target_pc24 & 0xFFFFFF, entry_s,
                                   &landing, NULL, 0, 0, 0, 0, NULL, 0, 0);
    if (wlog_this) wlog_scope_exit();
    /* For an indirect goto the recorded target is where the JMP actually
     * resolved (the dynamically computed entry); for a dispatch default the
     * passed target already IS the entry. */
    uint32_t rec_target = (kind == TIER2_KIND_INDIRECT_GOTO)
                          ? (landing & 0xFFFFFF) : (target_pc24 & 0xFFFFFF);
    tier2_record(site_pc24 & 0xFFFFFF, rec_target, mx, kind, tier2_outcome(ok));
    if (s_lle_unwind_active)   /* yield unwound through this nested frame */
        return (RecompReturn)RECOMP_RETURN_LLE_UNWIND_BASE;
    RecompReturn propagated;
    if (interp_run_propagated_return(ok, &propagated))
        return propagated;
    if (ok) {
        /* A shared suffix may perform a guest non-local return (for example,
         * PLA; PLA; RTS) after an AOT function tails into LLE past its static
         * ownership boundary.  The interpreter has then consumed not only
         * this function's return frame, but one or more compiled ancestors'
         * frames as well.  Resuming the immediate C caller would execute code
         * that the guest already returned past.
         *
         * The generated RTS path resolves the same condition from its
         * pre-RTS S.  A completed interpreter run exposes post-RTS S instead,
         * so use the post-return resolver to translate that architectural
         * stack position into the existing SKIP_N host-unwind contract.  A
         * normal tail return cannot match an ancestor's post-return S and
         * remains NORMAL. */
        const uint16_t expected_post_s = (uint16_t)(entry_s + hrv);
        if (cpu_S() != expected_post_s) {
            int skip = callee_tail < 0
                ? cpu_resolve_post_return_skip(cpu_S())
                : cpu_resolve_callee_post_return_skip(cpu_S(), callee_tail);
            if (skip > 0)
                return (RecompReturn)skip;
        }
        return RECOMP_RETURN_NORMAL;
    }
    return cpu_unresolved_abandon_balanced(cpu, site_pc24, entry_s, hrv);
}

RecompReturn interp_tier_dispatch_balanced(CpuState *cpu, uint32_t target_pc24,
    uint32_t site_pc24, uint16_t entry_s, uint8_t hrv, bool from_indirect) {
    return dispatch_balanced_core(cpu, target_pc24, site_pc24, entry_s, hrv,
                                  from_indirect, -1);
}

RecompReturn interp_tier_dispatch_routine(CpuState *cpu, uint32_t target_pc24,
    uint32_t site_pc24, uint16_t entry_s, uint8_t hrv, int tail_entered) {
    return dispatch_balanced_core(cpu, target_pc24, site_pc24, entry_s, hrv,
                                  false, tail_entered ? 1 : 0);
}

RecompReturn interp_tier_dispatch_popped_return(CpuState *cpu,
                                                uint32_t target_pc24,
                                                uint32_t site_pc24,
                                                uint16_t miss_restore_s) {
    target_pc24 &= 0xFFFFFFu;
    site_pc24 &= 0xFFFFFFu;
    interp_tier_note(target_pc24);
    const uint8_t mx = tier2_entry_mx(cpu);
    tier2_discover(site_pc24, target_pc24, mx, TIER2_KIND_DISPATCH, -1);

    /* cpu_dispatch_pc_from is entered after the previous compiled routine has
     * already popped the RTS/RTL that selected target_pc24.  The target thus
     * inherits the next guest return frame.  Starting from the current S and
     * stopping when its RTS/RTL moves above it exactly matches an hrv=0 AOT
     * tail dispatch; using the enclosing routine's entry_s would conflate two
     * distinct stack frames. */
    const uint16_t target_entry_s = cpu_S();
    uint32_t landing = target_pc24;
    int ok = interp_bridge_run_ex2(cpu, target_pc24, target_entry_s, &landing,
                                   NULL, 0, 0, 0, 0, NULL, 0, 0);
    tier2_record(site_pc24, target_pc24, mx, TIER2_KIND_DISPATCH, tier2_outcome(ok));
    if (s_lle_unwind_active)
        return (RecompReturn)RECOMP_RETURN_LLE_UNWIND_BASE;
    RecompReturn propagated;
    if (interp_run_propagated_return(ok, &propagated))
        return propagated;
    if (!ok)
        cpu_set_S(miss_restore_s);
    return RECOMP_RETURN_NORMAL;
}

RecompReturn interp_tier_dispatch_rewritten_return(CpuState *cpu,
                                                    uint32_t target_pc24,
                                                    uint32_t site_pc24) {
    target_pc24 &= 0xFFFFFFu;
    site_pc24 &= 0xFFFFFFu;

    /* A paired AOT body bounced from an LLE interpreter frame has no compiled
     * guest caller to skip.  If that body deliberately rewrites and pops its
     * return frame (inline arguments are the common case), hand the rewritten
     * continuation back to the already-active interpreter.  The existing LLE
     * unwind sentinel crosses any compiled frames nested inside the bounce;
     * the owning scheduler bridge consumes it and resumes byte interpretation
     * at target_pc24 with the post-return S/register state intact.
     *
     * Interpreting the continuation in a new nested tier frame would run until
     * the interpreted caller itself returned, then manufacture SKIP_N for a
     * host caller that does not exist.  In Super Metroid that abandoned the
     * live scheduler after SpawnHardcodedPlm skipped its four inline bytes and
     * immediately corrupted S.  This branch is context/ABI based, not tied to
     * that function or address. */
    if (interp_bridge_has_direct_paired_bounce()) {
        /* If S crossed above this interpreter's entry watermark, the rewrite
         * landed in a compiled ancestor. Let the nested tier below consume
         * that ancestor continuation and return the matching SKIP_N. */
        const int crossed_into_compiled_ancestor =
            s_interp_bounce_recomp_base > 0 &&
            interp_owner_crossed(cpu_S());
        if (!crossed_into_compiled_ancestor)
            return interp_bridge_lle_yield_unwind(cpu, target_pc24);
    }

    interp_tier_note(target_pc24);
    const uint8_t mx = tier2_entry_mx(cpu);
    tier2_discover(site_pc24, target_pc24, mx, TIER2_KIND_DISPATCH, -1);
    const uint16_t post_pop_s = cpu_S();
    uint32_t landing = target_pc24;
    int ok = interp_bridge_run_ex2(cpu, target_pc24, post_pop_s, &landing,
                                   NULL, 0, 0, 0, 0, NULL, 0, 0);
    tier2_record(site_pc24, target_pc24, mx, TIER2_KIND_DISPATCH, tier2_outcome(ok));
    if (s_lle_unwind_active)
        return (RecompReturn)RECOMP_RETURN_LLE_UNWIND_BASE;
    RecompReturn propagated;
    if (interp_run_propagated_return(ok, &propagated))
        return propagated;
    if (!ok) {
        cpu_set_S(post_pop_s);
        return RECOMP_RETURN_NORMAL;
    }

    /* Starting at an internal return PC means the interpreter ran inside the
     * paired host caller.  It exits only after an RTS/RTL moves S above the
     * entry watermark, so at least that immediate caller has already returned
     * in guest control flow.  Propagate SKIP_N instead of resuming its C body
     * and executing the epilogue twice.  The stack model normally identifies
     * the exact (possibly deeper) ancestor; SKIP_1 is the conservative minimum
     * for this dedicated rewritten-return path. */
    int skip = cpu_resolve_post_return_skip(cpu_S());
    if (skip < 1) skip = 1;
    return (RecompReturn)skip;
}

/* Interpreter-tier fallback for a runtime-pointer JSR (abs,X) call whose
 * loaded target has no AOT body for the live (m,x). cpu_dispatch_call_pc has
 * ALREADY pushed the 2-byte JSR return frame, so:
 *   - watermark = current S (post-push): the target's own RTS pops that
 *     frame and lifts S strictly above the watermark, exiting the bridge.
 *   - post_call = S + frame_size: balanced S after the frame is consumed.
 * On a normal clean return the target's RTS already left S == post_call. A
 * clean return past post_call is a guest non-local return (for example, a
 * 16-bit PLA followed by RTL consumes this JSR frame and an outer JSL frame);
 * translate that post-return S into the existing SKIP_N host-unwind contract.
 * On a bail (step cap) restore post_call ourselves so the unconsumed frame is
 * discarded and the caller still falls through balanced. Recorded in the
 * tier-2 gap manifest (kind=dispatch) for the worklist. */
RecompReturn interp_tier_run_call_frame(CpuState *cpu, uint32_t target_pc24,
                                        uint32_t source_pc24,
                                        uint8_t frame_size,
                                        uint32_t *return_pc24) {
    target_pc24 &= 0xFFFFFF;
    source_pc24 &= 0xFFFFFF;
    interp_tier_note(target_pc24);
    const uint8_t mx = tier2_entry_mx(cpu);
    tier2_discover(source_pc24, target_pc24, mx, TIER2_KIND_DISPATCH, -1);
    const uint16_t watermark = cpu_S();
    const uint16_t post_call = (uint16_t)(cpu_S() + frame_size);
    uint32_t landing = target_pc24;
    int ok = interp_bridge_run_ex2(cpu, target_pc24, watermark, &landing,
                                   return_pc24, 0, 0, 0, 0, NULL, 0, 0);
    tier2_record(source_pc24, target_pc24, mx, TIER2_KIND_DISPATCH, tier2_outcome(ok));
    if (s_lle_unwind_active)   /* yield unwound through this nested frame */
        return (RecompReturn)RECOMP_RETURN_LLE_UNWIND_BASE;
    RecompReturn propagated;
    if (interp_run_propagated_return(ok, &propagated))
        return propagated;
    if (!ok) {
        cpu_set_S(post_call);  /* bail: discard the unconsumed JSR frame */
        return RECOMP_RETURN_NORMAL;
    }
    if (cpu_S() != post_call) {
        int skip = cpu_resolve_post_return_skip(cpu_S());
        if (skip < 1) skip = 1;
        return (RecompReturn)skip;
    }
    return RECOMP_RETURN_NORMAL;
}

RecompReturn interp_tier_run_call(CpuState *cpu, uint32_t target_pc24,
                                  uint32_t source_pc24) {
    return interp_tier_run_call_frame(cpu, target_pc24, source_pc24, 2, NULL);
}

/* Phase-4 bank-miss tier-down (opt-in). The generated stub for an untranslated
 * cross-ROM-bank function calls this instead of the no-op trap; we run the
 * real bytes at addr_pc24 (site == target == the function entry). On a bail
 * fall back to the same stack-safe abandon the no-op stub used, so it is never
 * worse than the drop path. Recorded distinctly as kind=bank_miss. */
RecompReturn interp_tier_dispatch_bank_miss(CpuState *cpu, uint32_t addr_pc24,
                                             uint16_t entry_s, uint8_t hrv) {
    addr_pc24 &= 0xFFFFFF;
    interp_tier_note(addr_pc24);
    const uint8_t mx = tier2_entry_mx(cpu);
    tier2_discover(addr_pc24, addr_pc24, mx, TIER2_KIND_BANK_MISS, -1);
    uint32_t landing = addr_pc24;
    int ok = interp_bridge_run_ex2(cpu, addr_pc24, entry_s, &landing, NULL,
                                   0, 0, 0, 0, NULL, 0, 0);
    tier2_record(addr_pc24, addr_pc24, mx, TIER2_KIND_BANK_MISS, tier2_outcome(ok));
    if (s_lle_unwind_active)   /* yield unwound through this nested frame */
        return (RecompReturn)RECOMP_RETURN_LLE_UNWIND_BASE;
    RecompReturn propagated;
    if (interp_run_propagated_return(ok, &propagated))
        return propagated;
    if (ok)
        return RECOMP_RETURN_NORMAL;
    return cpu_unresolved_abandon_balanced(cpu, addr_pc24, entry_s, hrv);
}

/* ── manifest serializers ──────────────────────────────────────────────────*/

static const char *tier2_mx_str(uint8_t mx) {
    switch (mx & 3) {
        case 0:  return "M0X0";
        case 1:  return "M0X1";
        case 2:  return "M1X0";
        default: return "M1X1";
    }
}
static const char *tier2_kind_str(uint8_t k) {
    switch (k) {
        case TIER2_KIND_INDIRECT_GOTO: return "indirect_goto";
        case TIER2_KIND_BANK_MISS:     return "bank_miss";
        case TIER2_KIND_CALL_GAP:      return "call_gap";
        case TIER2_KIND_GOTO_GAP:      return "goto_gap";
        default:                       return "indirect_dispatch";
    }
}

static int tier2_verbose(void) {
    static int checked;
    static int verbose;
    if (!checked) {
        const char *value = getenv("SNESRECOMP_TIER2_VERBOSE");
        verbose = value && *value && *value != '0';
        checked = 1;
    }
    return verbose;
}

/* Each row is a cumulative snapshot. Sequence orders journal/checkpoint copies. */
static void tier2_emit_row(FILE *f, const Tier2CovSite *s) {
    fprintf(f, "{\"site_pc24\":\"0x%06X\",\"target_pc24\":\"0x%06X\","
        "\"entry_mx\":\"%s\",\"emulation\":%u,\"site_kind\":\"%s\","
        "\"fallback_reason\":\"%s\","
        "\"observed_hits\":%llu,\"completed_hits\":%llu,\"yielded_hits\":%llu,"
        "\"pending_hits\":%llu,\"bail_hits\":%llu,\"sequence\":%llu,"
        "\"first_frame\":%d,\"last_frame\":%d}",
        s->site_pc24, s->target_pc24, tier2_mx_str(s->mx), (s->mx >> 2) & 1,
        tier2_kind_str(s->kind), s->fallback_reason, (unsigned long long)s->observed_hits,
        (unsigned long long)s->clean_hits, (unsigned long long)s->yielded_hits,
        (unsigned long long)s->pending_hits, (unsigned long long)s->bail_hits,
        (unsigned long long)s->sequence, s->first_frame, s->last_frame);
}
static void tier2_journal_row(Tier2CovSite *s) {
    FILE *f = tier2_capture_journal(rtl_game_title());
    if (!f) { g_tier2_journal_failures++; return; }
    tier2_capture_write_header(f, rtl_game_title(), 1);
    fputs("\"row\":", f);
    tier2_emit_row(f, s);
    fputs("}\n", f);
    if (ferror(f)) g_tier2_journal_failures++;
}
static void tier2_emit_discoveries(FILE *f, const char *indent) {
    for (int i = 0; i < g_tier2_cov_count; ++i) {
        fprintf(f, "%s%s", i ? ",\n" : "\n", indent);
        tier2_emit_row(f, &g_tier2_cov[i]);
    }
}

void InterpExecutionShareGet(InterpExecutionShare *out) {
    extern CpuState g_cpu;
    extern int snes_frame_counter;
    out->interp_insns = interp816_insns_total();
    out->interp_cycles = interp816_cycles_total();
    out->master_cycles = g_master_cycles;
    out->frame = snes_frame_counter;
}

void InterpExecutionShareDumpJson(FILE *f) {
    InterpExecutionShare s;
    InterpExecutionShareGet(&s);
    fprintf(f, "  \"execution_share\": {\"frame\": %d, \"interp_insns\": %llu, "
               "\"interp_cycles\": %llu, \"master_cycles\": %llu},\n",
            s.frame, (unsigned long long)s.interp_insns,
            (unsigned long long)s.interp_cycles,
            (unsigned long long)s.master_cycles);
}

void Tier2CoverageDumpJson(FILE *f) {
    fprintf(f, "  \"tier2_coverage\": {\n"
               "    \"total_tier_hits\": %ld,\n"
               "    \"distinct_sites\": %d,\n"
               "    \"overflowed_tuples\": %llu,\n"
               "    \"journal_write_failures\": %llu,\n"
               "    \"discoveries\": [",
            interp_tier_hit_count(), g_tier2_cov_count,
            (unsigned long long)g_tier2_cov_overflow,
            (unsigned long long)(g_tier2_journal_failures + tier2_capture_journal_failed()));
    tier2_emit_discoveries(f, "      ");
    fprintf(f, "\n    ]\n  },\n");
}

/* Emit the discovered RAM-resident routines (runtime-built/copied code the
 * static analyzer can't see). `bytes` is the hex-encoded snapshot up to the
 * likely terminator; the offline pass decodes it, confirms determinism, and
 * declares it per-game for AOT. */
static void ram_routines_emit(FILE *f, const char *indent) {
    for (int i = 0; i < g_ram_routine_count; i++) {
        RamRoutine *r = &g_ram_routines[i];
        uint32_t n = r->likely_len ? r->likely_len : RAM_ROUTINE_SNAP;
        fprintf(f,
            "%s%s{\"entry_pc24\":\"0x%06X\",\"likely_len\":%u,"
            "\"terminated\":%s,\"hash\":\"0x%08X\",\"hits\":%llu,"
            "\"first_frame\":%d,\"first_caller\":\"0x%06X\",\"entry_mx\":\"%s\","
            "\"emulation\":%u,\"nondeterministic\":%s,\"bytes\":\"",
            (i ? ",\n" : "\n"), indent,
            r->entry_pc24, (unsigned)n, r->likely_len ? "true" : "false",
            r->hash, (unsigned long long)r->hits, r->first_frame,
            r->first_caller, tier2_mx_str(r->mx),
            (r->mx >> 2) & 1, r->nondeterministic ? "true" : "false");
        for (uint32_t b = 0; b < n; b++) fprintf(f, "%02X", r->snap[b]);
        fprintf(f, "\"}");
    }
}

void Tier2CoverageWriteManifest(const char *path, const char *rom_title) {
    if (!tier2_capture_enabled() || !path || !*path) return;
    char temp[1100];
    if (snprintf(temp, sizeof temp, "%s.tmp", path) >= (int)sizeof temp) return;
    FILE *f = fopen(temp, "w");
    if (!f) {
        fprintf(stderr, "[coverage] cannot write checkpoint: %s\n", temp);
        return;
    }
    tier2_capture_next_sequence();
    tier2_capture_write_header(f, rom_title, 0);
    fprintf(f, "\"total_tier_hits\":%ld,\"distinct_sites\":%d,"
        "\"overflowed_tuples\":%llu,\"journal_write_failures\":%llu,\"discoveries\":[",
        interp_tier_hit_count(), g_tier2_cov_count,
        (unsigned long long)g_tier2_cov_overflow,
        (unsigned long long)(g_tier2_journal_failures + tier2_capture_journal_failed()));
    tier2_emit_discoveries(f, "  ");
    fprintf(f, "],\"ram_routines_overflow\":%llu,\"ram_routines\":[",
            (unsigned long long)g_ram_routine_overflow);
    ram_routines_emit(f, "  ");
    fputs("],", f);
    tier2_capture_write_costs(f);
    fputs("\"checkpoint_complete\":true}\n", f);
    int failed = ferror(f);
    if (fclose(f)) failed = 1;
    if (failed || !tier2_capture_replace(temp, path))
        fprintf(stderr, "[coverage] checkpoint failed; previous export retained: %s\n", path);
    tier2_capture_flush();
}

/* Wall-clock checkpoint every five seconds and journal flush every second.
 * Also called by the interpreter so a stalled guest still exports evidence. */
void Tier2CoverageTick(int frame) {
    (void)frame;
    static time_t flushed, checkpointed;
    if (!g_tier2_capture_active) return;
    time_t now = time(NULL);
    if (!checkpointed) checkpointed = now;
    if (now != flushed) { tier2_capture_flush(); flushed = now; }
    if (now - checkpointed >= 5) {
        Tier2CoverageWriteDefaultManifest(rtl_game_title());
        checkpointed = now;
    }
}

void Tier2CoverageReset(void) {
    if (tier2_capture_has_identity()) Tier2CoverageWriteDefaultManifest(rtl_game_title());
    free(g_tier2_cov);
    free(g_tier2_lookup); g_tier2_lookup = NULL;
    g_tier2_cov = NULL;
    g_tier2_cov_count = g_tier2_cov_capacity = 0;
    g_tier2_cov_overflow = g_tier2_journal_failures = 0;
    g_ram_routine_count = 0;
    g_ram_routine_overflow = 0;
    s_tier_hits = 0;
}

void Tier2CoverageWriteDefaultManifest(const char *rom_title) {
    if (!tier2_capture_enabled() || !tier2_capture_has_identity()) return;
    const char *path = tier2_capture_manifest_path(rom_title);
    Tier2CoverageWriteManifest(path, rom_title);
    if (tier2_verbose())
        fprintf(stderr, "[tier2] per-run coverage manifest: %s\n", path);
}
