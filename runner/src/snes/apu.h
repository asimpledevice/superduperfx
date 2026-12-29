#ifndef APU_H
#define APU_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct Apu Apu;

#include "snes.h"
#include "spc.h"
#include "dsp.h"
#if SNESRECOMP_DSP_FRONTEND
#include "dsp_frontend.h"
#endif

typedef struct Timer {
  uint8_t cycles;
  uint8_t divider;
  uint8_t target;
  uint8_t counter;
  bool enabled;
} Timer;

/* CPU->APU bus events are timestamped in guest APU cycles. The audio callback
 * may execute the SPC ahead of or behind the CPU thread, but it must not turn
 * two writes from different emulated frames into back-to-back host mutations.
 * A power-of-two queue preserves global CPU bus order. If it ever fills, the
 * caller advances the SPC until space exists; no event is overwritten or
 * force-applied before its guest timestamp. */
#define APU_PORT_QUEUE_LEN 1024u

/* SNESRECOMP_APU_DEFER_DSP (native APU runner only, default 0): the S-DSP
 * runs in batches behind the SPC instead of at every sample edge. SPC writes
 * to ARAM and DSP registers during a batch are logged with the number of
 * samples then owed; apu_dspSync() unwinds the ARAM writes and replays the
 * owed samples with the log reapplied in order, so the DSP sees exactly the
 * memory and registers it would have. A sync is forced wherever the SPC or
 * the host could observe the difference: SPC reads of DSP registers or of
 * the echo window, writes to FLG/ESA/EDL, a full log or batch, save/load,
 * and the host's audio and frame boundaries. */
#ifndef SNESRECOMP_APU_DEFER_DSP
#define SNESRECOMP_APU_DEFER_DSP 0
#endif
#if SNESRECOMP_APU_DEFER_DSP && !SNESRECOMP_APU_NATIVE
#error SNESRECOMP_APU_DEFER_DSP requires SNESRECOMP_APU_NATIVE
#endif
#define APU_DSP_LOG_LEN 2048u
/* SNESRECOMP_APU_DEFER_DSP_VERIFY (debug): log every SPC write, replay each
 * batch both from the full log and the way page-watch tracking would, and
 * report any difference (g_apu_dsp_verify_mismatches). */
#ifndef SNESRECOMP_APU_DEFER_DSP_VERIFY
#define SNESRECOMP_APU_DEFER_DSP_VERIFY 0
#endif
#define APU_DSP_WATCH_LOG 1u
#define APU_DSP_WATCH_SYNC 2u
/* APU_DSP_SYNC_ECHO_REG is no longer used (FLG/ESA/EDL/DIR writes are
 * logged); it keeps the other reasons' numbers. */
enum { APU_DSP_SYNC_HOST, APU_DSP_SYNC_REG_READ, APU_DSP_SYNC_ECHO_READ,
       APU_DSP_SYNC_ECHO_REG, APU_DSP_SYNC_LOG_FULL, APU_DSP_SYNC_FULL_BATCH,
       APU_DSP_SYNC_FRAME, APU_DSP_SYNC_REASONS };
#define APU_DSP_MAX_PENDING 256u

#include "apu_dsp_batch.h"

typedef struct ApuPortWrite {
  uint64_t target_cycle; /* apply when portClock reaches this APU cycle */
  uint8_t port;          /* 0-3 */
  uint8_t val;
} ApuPortWrite;

struct Apu {
  Spc* spc;
  Dsp* dsp;
  uint8_t ram[0x10000];
  /* Host-only, never serialized. The RAM is eight data caches long (8 KB,
   * direct-mapped), and so are the port queue and the DSP log below: without
   * this, every hot field after the RAM -- the cycle counter, ports and
   * timers, the DSP registers, the front end -- sat on the cache lines of
   * SPC addresses $0000-$02AF, the zero page and the stack page, and the two
   * evicted each other on every instruction (900 to 1,600 misses a frame in
   * three games). With it they share lines with $1D20-$1FCF (and every 8 KB
   * from there), which the profiles show cold. On the N64 the struct starts
   * at cache position 0x1998 (N64_HEAP_COLOR), which puts these fields at
   * 0x16c0-0x196f: above the two stacks' hot frames (up to 0x1690), below
   * the SPC's zero page, and off the pinned statics (data_order.ld, 0 to
   * 0x1000). A pad of 0x800 put them on those statics: Pitfall's loading
   * scene, where the CPU waits on the APU, took 20,000 more misses a frame. */
  uint8_t cachePad[0x1d20];
  bool romReadable;
  uint8_t dspAdr;
  uint32_t cycles;
  uint8_t inPorts[6]; // includes 2 bytes of ram
  uint8_t outPorts[4];
  Timer timer[3];
  uint8_t cpuCyclesLeft;
  uint8_t pad[6];
  /* Port event state must stay after pad: apu_saveload snapshots [ram,pad+6),
   * and that savestate layout is frozen. Callback lead is host state, so the
   * queue and its mapping are deliberately reset rather than serialized.
   * The scalars precede the 16 KB queue so they share cache lines with the
   * fields above; after it they would sit exactly 16 KB from those fields and
   * evict them on every SPC instruction in an 8 KB direct-mapped cache. */
  uint32_t portQHead;
  uint32_t portQTail;
  uint64_t portClock;        /* APU cycles executed since reset */
  uint64_t portGuestAnchor;  /* guest-cycle origin for current mapping */
  uint64_t portTargetAnchor; /* matching portClock origin */
  uint64_t portLastGuest;
  uint64_t portLastTarget;
  bool portTimeValid;
  /* Native APU builds advance the timers lazily: they are current through
   * cycle timerSyncCycle - 1. Host state, re-derived on load and reset. */
  uint32_t timerSyncCycle;
  ApuPortWrite portQueue[APU_PORT_QUEUE_LEN];
#if SNESRECOMP_APU_DEFER_DSP
  /* Deferred DSP (host state; empty after every sync, save and reset). */
  uint32_t dspPending;
  uint32_t dspLogN;
  ApuDspLogEntry dspLog[APU_DSP_LOG_LEN] __attribute__((aligned(8)));   /* RSP DMA (n64/rspdsp) */
  /* The last value written to each DSP register. Registers other than
   * ENVX, OUTX and ENDX change only by writes, so reads of them are answered
   * here without catching up a deferred (or in-flight) DSP. */
  uint8_t dspRegs[0x80];
  /* A batch running elsewhere (SNESRECOMP_DSP_LAUNCH_HOOK), and the pages
   * it may write (its echo windows, a bit per page), which the SPC must not
   * touch unjoined. */
  bool dspInFlight;
  uint8_t dspFlightWrite[32];
#endif
#if SNESRECOMP_DSP_FRONTEND
  /* The S-DSP front end (dsp_frontend.h), inline with the SPC: host state,
   * rebuilt from the Dsp after a reset or a load (feValid). dspEdges counts
   * the S-DSP samples run (sample edges), the front end's clock. */
  uint32_t dspEdges;
  bool feValid;
  /* The front end run late (SNESRECOMP_FE_DEFER, apu.c "The front end run
   * late"): feLag, it may be behind the SPC; feLogDone, the entries of
   * dspLog it has taken (the rest are register writes it has still to
   * make, at their samples); feWatch, a bit for each 16-byte line of sound
   * RAM a voice may read before it is next brought up to date. */
  bool feLag, feWatchOld;
  uint8_t feAsked;         /* (stores that had to bring it up to date since the watch went old: apu_feStore) */
  uint32_t feWatchBatch;   /* (the batch the watch was made in: its first sample, dspEdges - dspPending) */
  uint16_t feWatchDir[8];  /* (each voice's directory entry the watch was made from: a store into one moves where it reads) */
  uint32_t feLogDone;
  uint32_t feWatch[128];
  DspFrontEnd fe;
#endif
#if SNESRECOMP_ECHO_IN_PLACE
  /* Echo in place (the S-DSP owns the echo ring inside this ARAM; see
   * docs/n64/RED_DESIGN.md): the window is the samples [dspAt, dspEdges)
   * the S-DSP has still to run. Per 16-byte line of ARAM, the end of the
   * last front-end catch-up in which the S-DSP touches the line (reads or
   * writes an echo slot there) and the last in which it writes it (echo
   * writes, or a diverted SPC write it has still to apply). A line is in
   * the window while its stamp is past dspAt. */
  uint32_t dspAt;            /* the sample the Dsp's state is at */
  uint32_t dspFlightEnd;     /* the in-flight batch's end sample */
  uint32_t echoTouch[0x10000 / 16];
  uint32_t echoDirty[0x10000 / 16];
  uint32_t echoDirtyMax;   /* the latest stamp in echoDirty: while it is not late, no line is */
  /* Lines the pending batch touches, as runs (handed over at launch, so
   * the host can write them back and drop them from its cache). */
  uint16_t echoRunLine[16], echoRunCount[16];
  uint32_t echoRuns;         /* > 16: too many, take the whole ring */
#endif
#if SNESRECOMP_DSP_STREAM
  /* The audio split: per ARAM page, the latest line stamps (the SPC's fast
   * path checks pages); the pages of the echo ring in use (a bit per page:
   * the S-DSP will touch them whatever the stamps say yet); and, per DSP
   * register, the sample edge count + 1 of the SPC's last write (a read in
   * the same sample returns the written value). */
  uint32_t echoPageTouch[256];
  uint32_t echoPageDirty[256];
  uint8_t echoRegion[32];
  /* (Spc.dspWatchLog and dspWatchSync hold a bit per page here: set
   * wherever the SPC's store, or read, there may have to leave the fast
   * path -- the page is in echoRegion, one of its stamps was set, or a
   * voice is untracked -- and cleared when the exact test finds it need
   * not (apu_streamWriteSlowNow / apu_streamReadSlowNow). The same tables
   * the batches' marks use, so the SPC translator's checks serve both.) */
  uint32_t dspRegAt[0x80];
  uint8_t dspUntracked;      /* the front end's untracked voices at dspAt (the Dsp's time) */
  uint8_t dspConflict;       /* those of them untracked by an echo conflict */
#endif
  /* (host-only) the rest of 8 KB with cachePad, so the struct is as long
   * modulo the data cache as it was and what is allocated after it keeps
   * its cache lines: the pad moves the fields above, nothing else. (Less
   * part of what the front end has grown by since: 145,832 bytes in all on
   * N64, where the PPU's state, next in the heap, measured best.) */
#if SNESRECOMP_DSP_FRONTEND
  uint8_t feWalkPage[32];  /* (the 256-byte pages the voices' walks cover: apu_feWalkPages) */
  uint8_t cachePadEnd[0x2000 - 0x1d20 - 64];
#else
  uint8_t cachePadEnd[0x2000 - 0x1d20];
#endif
};
#if SNESRECOMP_DSP_STREAM && !(SNESRECOMP_ECHO_IN_PLACE && SNESRECOMP_DSP_RECORDS)
#error "SNESRECOMP_DSP_STREAM needs SNESRECOMP_ECHO_IN_PLACE and SNESRECOMP_DSP_RECORDS"
#endif
#if SNESRECOMP_DSP_STREAM && (defined(SNESRECOMP_DSP_LAUNCH_HOOK) || defined(SNESRECOMP_DSP_BATCH_HOOK))
#error "SNESRECOMP_DSP_STREAM replaces the launch and batch hooks"
#endif

#if SNESRECOMP_DSP_FRONTEND
/* An S-DSP sample edge (after the sample): the front end's clock. */
#define APU_FE_EDGE(apu) ((apu)->dspEdges++)
/* Before an SPC write to ARAM: the front end reads blocks at their sample,
 * so it must have processed every sample before this write. */
#ifndef SNESRECOMP_FE_LAG
#define SNESRECOMP_FE_LAG 0
#endif
#define APU_FE_DUE(apu) \
  ((apu)->fe.next < (apu)->dspEdges && (apu)->dspEdges - (apu)->fe.next > (uint32_t)SNESRECOMP_FE_LAG)
/* (While the front end runs late, feLag: only a store to a line a voice
 * may read brings it up to date, whatever is due. Without an address, any
 * store does.) */
void apu_feCatchUp(Apu* apu);
#ifndef APU_FE_WATCHED   /* (a test may define it away, to see that it is caught) */
#define APU_FE_WATCHED(apu, adr) (((apu)->feWatch[(uint16_t)(adr) >> 9] >> (((uint16_t)(adr) >> 4) & 31)) & 1u)
#endif
/* (Late, it has something to do if an event is due or a logged write is
 * not made yet; with neither it is where it would be, and what it watches
 * stands.) */
#define APU_FE_BEHIND(apu) (APU_FE_DUE(apu) || (apu)->feLogDone != (apu)->dspLogN)
/* (feWatchOld: the watch is to be made again before it is asked: once,
 * at the first store after the front end was brought up to date, however
 * many times that was.) */
void apu_feStore(Apu* apu, uint16_t adr);
/* SNESRECOMP_SPC_PLAIN (SPCPLAIN=1): the lifted driver's stores to its own
 * variables (g_spc_vars, fixed addresses) as plain memory writes while the
 * checks of apu_spcWriteRam would all say no for every one of them:
 * g_apu_vars_plain == 1 (docs/n64/DSP_FRONT_END.md, "Plain stores for
 * variables"); 0: not known, and the next such store finds out
 * (apu_varsStore); 2: no, until the next batch or change. A yes stands for
 * as long as nothing happens that could end it, over any number of
 * batches: a voice led elsewhere or out of its room (DspFrontEnd.moved), a
 * store to a directory entry in use, a still voice's first pitch, the echo
 * come to a page of variables, newly translated code, a run of translated
 * code (whose stores say nothing), a voice untracked, a new front end.
 * SNESRECOMP_SPC_PLAIN=2: every plain store asks all the same, and
 * g_apu_vars_bad counts those that should not have been plain. */
#ifndef SNESRECOMP_SPC_PLAIN
#define SNESRECOMP_SPC_PLAIN 0
#endif
#if SNESRECOMP_SPC_PLAIN
extern uint8_t g_apu_vars_plain;
extern uint32_t g_apu_vars_bad, g_apu_vars_stat[5];
extern uint16_t g_apu_vars_dir;       /* with a yes: the directory, */
extern uint32_t g_apu_vars_entry[8];  /* and which of its entries are in use, a bit each */
#if SNESRECOMP_SPC_PLAIN == 2         /* (what ended a yes) */
enum { kVarsVoice, kVarsEntry, kVarsPitch, kVarsEcho, kVarsCode, kVarsRun, kVarsOther, kVarsEnds };
extern uint32_t g_apu_vars_end[kVarsEnds];
#define APU_VARS_END(k) (g_apu_vars_end[k] += g_apu_vars_plain == 1)
#else
#define APU_VARS_END(k) ((void)0)
#endif
void apu_varsStore(Apu* apu, uint16_t adr, uint8_t val);
void apu_varsCheck(Apu* apu, uint16_t adr);
/* (NEW: whatever the answer was, it is to be asked again. RETRY: a no is.) */
#define APU_VARS_NEW(k) ((void)(APU_VARS_END(k), g_apu_vars_plain = 0))
#define APU_VARS_RETRY() ((void)(g_apu_vars_plain &= 1))
/* (A store to a directory entry in use leads its voice elsewhere. Planted
 * error 42: not seen.) */
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 42)
#define APU_VARS_ENTRY(adr) \
  do { if (g_apu_vars_plain == 1) { const uint32_t en_ = (uint16_t)((adr) - g_apu_vars_dir); \
         if (en_ < 0x400u && ((g_apu_vars_entry[en_ >> 7] >> (en_ >> 2 & 31)) & 1)) APU_VARS_NEW(kVarsEntry); } } while (0)
#else
#define APU_VARS_ENTRY(adr) ((void)0)
#endif
#else
#define APU_VARS_NEW(k) ((void)0)
#define APU_VARS_RETRY() ((void)0)
#define APU_VARS_ENTRY(adr) ((void)0)
#endif
#define APU_FE_WATCH_OLD(apu) ((void)((apu)->feWatchOld = true))
#define APU_FE_BEFORE_ARAM_WRITE_AT(apu, adr) \
  do { if ((apu)->feValid && ((apu)->feLag ? (apu)->feWatchOld || APU_FE_WATCHED(apu, adr) \
                                           : APU_FE_DUE(apu))) apu_feStore(apu, adr); \
       APU_VARS_ENTRY(adr); } while (0)
#define APU_FE_BEFORE_ARAM_WRITE(apu) \
  do { if ((apu)->feValid && ((apu)->feLag ? APU_FE_BEHIND(apu) : APU_FE_DUE(apu))) apu_feCatchUp(apu); } while (0)
#if SNESRECOMP_ECHO_LOG
/* Host diagnostic: SPC accesses to bytes the echo has written or the ring
 * region in use (apu.c). */
void apu_feEchoLog(Apu* apu, uint16_t adr, int isWrite);
#define APU_FE_ECHO_LOG(apu, adr, w) apu_feEchoLog(apu, adr, w)
#else
#define APU_FE_ECHO_LOG(apu, adr, w) ((void)0)
#endif
#else
#define APU_FE_ECHO_LOG(apu, adr, w) ((void)0)
#define APU_FE_EDGE(apu) ((void)0)
#define APU_FE_BEFORE_ARAM_WRITE(apu) ((void)0)
#define APU_FE_BEFORE_ARAM_WRITE_AT(apu, adr) ((void)0)
#endif
#ifndef APU_VARS_NEW
#define APU_VARS_NEW(k) ((void)0)
#endif

/*
 * CPU->APU port-write scheduler state, for rollback snapshots.
 *
 * apu_saveload deliberately stops at `pad` and leaves this out: for an
 * ordinary savestate the queue is host lead that is better reset than
 * restored. Rollback cannot accept that. The queue schedules guest-visible
 * port writes against `portClock`, a monotonic APU-cycle count that a
 * snapshot load does not rewind — so after a rewind the mapping from guest
 * cycles to APU cycles no longer matches the SPC/DSP state the snapshot put
 * back. Two peers rewinding at different ticks then drift apart in APU
 * handshake timing, which is a desync with no visible cause. Rollback
 * snapshots carry this alongside the guest blob.
 */
typedef struct ApuPortSched {
  ApuPortWrite queue[APU_PORT_QUEUE_LEN];
  uint32_t qHead;
  uint32_t qTail;
  uint64_t clock;
  uint64_t guestAnchor;
  uint64_t targetAnchor;
  uint64_t lastGuest;
  uint64_t lastTarget;
  bool     timeValid;
} ApuPortSched;

void apu_port_sched_save(const Apu *apu, ApuPortSched *out);
void apu_port_sched_restore(Apu *apu, const ApuPortSched *in);

/* Bring a deferred DSP up to date (no-op without SNESRECOMP_APU_DEFER_DSP).
 * Call before host code reads DSP output or writes ARAM directly. */
void apu_dspSync(Apu* apu);
/* Frame boundaries. Normally apu_dspSync. With SNESRECOMP_DSP_HOST_ASYNC
 * (a host whose frame-boundary code reads no DSP state, e.g. the N64) the
 * owed samples are started on the batch hook without waiting (or, while a
 * batch is still running, left owed for the next one); the output reaches
 * the ring when the batch is joined. Emulation is unaffected: the
 * SPC only sees DSP results through syncs and joins. */
#ifndef SNESRECOMP_DSP_HOST_ASYNC
#define SNESRECOMP_DSP_HOST_ASYNC 0
#endif
void apu_dspFrameSync(Apu* apu);
#if SNESRECOMP_DSP_STREAM
/* The audio split: before reading output samples, the consumer moves the
 * Dsp's sampleWrite to the S-DSP back end's progress. */
void apu_dspOutput(Apu* apu);
#endif
/* ARAM changed outside the SPC's writes: no page of the batch view is
 * current (no-op without an asynchronous batch host). */
void apu_dspViewStale(Apu* apu);
#if SNESRECOMP_APU_DEFER_DSP
void apu_dspLogRam(Apu* apu, uint16_t adr, uint8_t val);
/* The slow path of an SPC ARAM write (apu_dsp_watch.h). */
void apu_dspWriteSlow(Apu* apu, uint16_t adr, uint8_t val);
void apu_dspEchoRead(Apu* apu);
extern uint32_t g_apu_dsp_verify_mismatches;
extern uint32_t g_apu_dsp_sync_count[APU_DSP_SYNC_REASONS];
extern uint32_t g_apu_dsp_sync_samples[APU_DSP_SYNC_REASONS];
#endif

Apu* apu_init();
void apu_free(Apu* apu);
void apu_reset(Apu* apu);
void apu_cycle(Apu* apu);
/* Advance one bounded job. The build selects scalar clocks or native event
 * spans; both preserve port order, SPC/timer state and DSP sample edges. */
void apu_runCycles(Apu* apu, uint32_t clocks);
const char *apu_time_implementation(void);
uint8_t apu_cpuRead(Apu* apu, uint16_t adr);
void apu_cpuWrite(Apu* apu, uint16_t adr, uint8_t val);

/* The game's sound driver run as C in place of the SPC700 (spc_hle.h,
 * spc_hle.inc; n64: SPCHLE=<driver description>). 0 is the reference, the
 * SPC700. */
#ifndef SNESRECOMP_SPC_HLE
#define SNESRECOMP_SPC_HLE 0
#endif
#if SNESRECOMP_SPC_HLE
bool spc_hle_active(void);
bool spc_hle_fell(void);                /* the SPC700 has the driver for now */
bool spc_hle_boot(Apu* apu, uint16_t entry);
void spc_hle_reset(void);
void spc_hle_run(Apu* apu, uint32_t clocks);
void spc_hle_rejoin(Apu* apu);          /* the C takes the driver over again, if it can here */
uint32_t spc_hle_owed(uint32_t clocks); /* `clocks` less what SPC time is ahead by */
#endif

/* Idle passes (SNESRECOMP_SPC_IDLE_SKIP, apu_native.inc): a sound driver's
 * main loop, run from one read of a timer counter back to it, that changed
 * nothing is not run again while what it read stays the same. The SPC core
 * reports its reads and writes while one pass is being recorded
 * (Spc.idleRec); translated code leaves before the reads (apu_idleReadAt
 * says where they are). 0 runs every pass. */
#ifndef SNESRECOMP_SPC_IDLE_SKIP
#define SNESRECOMP_SPC_IDLE_SKIP 0
#endif
#if SNESRECOMP_SPC_IDLE_SKIP
extern const uint8_t kApuIdleRead[256];
void apu_idleRead(Apu* apu, uint16_t adr, uint8_t val);
void apu_idleWrite(Apu* apu, uint16_t adr, uint8_t val);
void apu_idleInsn(Apu* apu);
void apu_idleCancel(void);
void apu_idleFrame(void);          /* once a frame */
int apu_idleReadKind(uint16_t pc);  /* for the translator: 0 nothing, 1 mark a block that starts there, 2 end the block and mark */
/* Whether the instruction at pc is a MOV or CMP of A, X or Y with a timer
 * counter ($FD-$FF) by dp (direct page 0) or !abs. */
static inline bool apu_idleReadAt(const uint8_t* ram, uint16_t pc, bool p) {
  const unsigned form = kApuIdleRead[ram[pc]];
  if (form - 1u > 1u || pc >= 0xffbd) return false;   /* (3: the wait skip's CMP dp,#imm) */
  if (ram[pc + 1] < 0xfd) return false;
  return form == 1 ? !p : !ram[pc + 2];
}
#endif

/* SPC700 dynamic translation (SNESRECOMP_SPC_DBT, the N64 host's
 * n64/src/spc_dbt.c): the runtime's side. The translator runs blocks of SPC
 * code compiled to MIPS from apu_runCycles_native, and they call back here
 * for what only the runtime may do, with apu->cycles set as the interpreter
 * would have it: a sample edge (returns nonzero when it started or synced a
 * deferred S-DSP batch, so the page marks may have changed), the S-DSP front
 * end's catch-up before an ARAM write, and I/O-page accesses. */
#ifndef SNESRECOMP_SPC_DBT
#define SNESRECOMP_SPC_DBT 0
#endif
#if SNESRECOMP_SPC_DBT
int spc_dbt_edge(Apu* apu, uint32_t cycle);
void spc_dbt_fe(Apu* apu);
void spc_dbt_slow_write(Apu* apu, uint32_t adr, uint32_t val, uint32_t cycle);
uint32_t spc_dbt_io_read(Apu* apu, uint32_t adr, uint32_t cycle);
uint32_t spc_dbt_read_any(Apu* apu, uint32_t adr, uint32_t cycle);
void spc_dbt_io_write(Apu* apu, uint32_t adr, uint32_t val, uint32_t cycle);
/* The translator's side: run a block at the SPC's pc if one fits in
 * `limit` cycles (returns the cycles it ran, 0: none ran); forget every
 * block; an SPC store hit translated code. */
uint32_t spc_dbt_run(Apu* apu, uint32_t limit);
/* The offset (cycles into its block) of the instruction the last run
 * stopped before: 0 when it left at a block boundary. */
extern uint32_t g_spc_dbt_exit_o;
extern bool g_spc_dbt_bailed;
/* Bits by pc: a wait loop the run loop's wait skip handles starts there. */
extern uint8_t g_spc_dbt_wait[8192];
extern bool g_spc_dbt_enabled;   /* run-time switch (spc_dbt_test.c) */
/* Page bits (as Spc.dspWatchSync): some translated block reads the page. */
extern uint8_t g_spc_dbt_rpages[32];
void spc_dbt_flush(void);
void spc_dbt_code_written(uint16_t adr);
bool spc_dbt_store_free(uint16_t adr);   /* no translated code changes by a store there */
void spc_dbt_code_page_written(uint16_t adr);
void spc_dbt_page_marked(uint32_t page);   /* a new sync mark on a page some block reads */
void spc_dbt_reset_volatile(void);
/* Bit (adr >> 5) & 7 of byte adr >> 8: a 32-byte line holds translated
 * code. g_spc_dbt_map[page][offset]: NULL not tried yet, (void *)1 not
 * translatable, else a block. */
extern uint8_t g_spc_dbt_code[256];
/* Translated blocks' validity epoch: += 2 when page marks, code lines or
 * wait loops change; bit 0 flips with the direct page (P), so a block
 * validated under one P is current again when P flips back. */
extern uint32_t g_spc_dbt_epoch;
extern void **g_spc_dbt_map[256];
#endif
void apu_saveload(Apu *apu, SaveLoadInfo *sli);

/* Immediate visibility is reserved for boot and synchronous protocol code
 * which advances the SPC itself. Caller holds RtlApuLock. */
void apu_writePortNow(Apu* apu, uint8_t port, uint8_t val);
/* Map a monotonic guest APU-cycle timestamp onto the live SPC timeline and
 * enqueue the write. False means the caller must advance the APU and retry. */
bool apu_schedulePortWrite(Apu* apu, uint8_t port, uint8_t val,
                           uint64_t guest_cycle);
uint32_t apu_portQueueDepth(const Apu* apu);
/* Advance real SPC execution until every queued bus event has landed. */
bool apu_runUntilPortQueueEmpty(Apu* apu, uint32_t max_cycles);
/* Advance the live SPC to a guest timestamp using the same mapping as queued
 * CPU writes. This is the fast-forward coupling point: game frames and SPC
 * state advance together even when the host audio device cannot play them. */
/* The SPC cycle (portClock time) that guest cycle `guest_cycle` maps to;
 * false if guest time is not anchored yet. */
bool apu_guestTarget(const Apu* apu, uint64_t guest_cycle, uint64_t *target);
bool apu_runToGuestCycle(Apu* apu, uint64_t guest_cycle,
                         uint32_t max_cycles);
/* HLE for a declared live transfer protocol: wait for the driver-ready AA/BB
 * pair, then deliver the standard CC terminator and wait for its echo. */
bool apu_waitForTransferReady(Apu* apu, uint8_t request_port,
                              uint8_t request_value, uint32_t max_cycles);
bool apu_finishHleTransfer(Apu* apu, uint16_t final_pc,
                           uint32_t max_cycles);
/* SNESRECOMP_PORT_POLL_AHEAD=1 (needs SNESRECOMP_PORT_POLL_REPLAY and the
 * native SPC loop): while the 65816 does nothing but poll sound ports, the
 * SPC runs ahead of it, in one go, until it changes a port that is polled.
 * It cannot tell: what it reads from the 65816 changes only at queued port
 * writes, and a polling 65816 makes none. 0: it is caught up at every poll
 * (the reference). */
#ifndef SNESRECOMP_PORT_POLL_AHEAD
#define SNESRECOMP_PORT_POLL_AHEAD 0
#endif
#if SNESRECOMP_PORT_POLL_AHEAD
/* Run to portClock `target`, or to one cycle after the start of the
 * instruction that makes an output port of `mask` differ from what it is now:
 * where a catch-up to the first instant that sees the change stops, so the
 * state is that catch-up's. *changed says which. False (nothing run): the
 * SPC cannot be stopped there now (the driver's C has it). */
bool apu_runAhead(Apu* apu, uint64_t target, uint8_t mask, bool *changed);
#if SNESRECOMP_SPC_HLE
/* The driver as C has the SPC (and is not in an upload, whose waits are too
 * short to ask about); it is at rest until SPC time *wake (portClock's scale). */
bool apu_driver_active(void);
bool apu_asleep(Apu* apu, uint64_t *wake);
#endif
extern uint8_t g_apu_ahead_mask;   /* not 0 while it does: translated code leaves port writes to the interpreter */
extern bool g_apu_ahead_stop;
#endif
/* Drop pending events and reset the guest-to-SPC mapping. */
void apu_clearPortQueue(Apu* apu);

#endif
