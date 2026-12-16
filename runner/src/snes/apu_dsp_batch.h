/* Deferred S-DSP batches: the log entry type and the optional host hook
 * that runs a batch elsewhere (the N64 build runs it on the RSP). Plain C;
 * included by apu.h and by host code that cannot include the full runtime
 * headers. */
#ifndef APU_DSP_BATCH_H
#define APU_DSP_BATCH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct Dsp Dsp;

typedef struct ApuDspLogEntry {
  uint16_t adr;   /* ARAM address, or DSP register for a register write */
  uint8_t val;
  uint8_t old;    /* ARAM value before the write (ARAM entries) */
  uint16_t tag;   /* samples owed when written */
  uint8_t isReg;  /* 1 register write, 0 ARAM write (2: verify builds;
                     3: diverted, SNESRECOMP_ECHO_IN_PLACE) */
} ApuDspLogEntry;

/* SNESRECOMP_DSP_BATCH_HOOK names a host function that runs a batch:
 * `samples` DSP samples with `log` applied at its tags (writes tagged k
 * before sample k; then writes tagged `samples`), reading and writing `aram`
 * (64 KB, already returned to its state at the start of the batch), with the
 * same results as the C DSP, output samples included. It returns false,
 * having changed nothing, to leave the batch to the C DSP. aramEndReachable
 * says the DSP may read ARAM page $FF during the batch (a BRR block could
 * wrap past $FFFF). */
#ifdef SNESRECOMP_DSP_BATCH_HOOK
bool SNESRECOMP_DSP_BATCH_HOOK(Dsp *dsp, uint8_t *aram, const ApuDspLogEntry *log,
                               uint32_t n, uint32_t samples, bool aramEndReachable);
#endif

/* Asynchronous variant: SNESRECOMP_DSP_LAUNCH_HOOK starts a batch and
 * returns at once (or returns false, having changed nothing, for the C DSP).
 * Unlike the synchronous hook it gets ARAM as it is now, with `log` holding
 * the values each logged write replaced; pageMarks (32 bytes, bit per page)
 * are the pages the batch can read. viewFresh (32 bytes) is the host's to
 * keep: it sets a page's bit when its own copy of the page equals ARAM, and
 * the runtime clears the bit whenever ARAM's page changes otherwise. Until SNESRECOMP_DSP_JOIN_HOOK returns,
 * the Dsp still shows the batch's start state; the runtime joins before
 * anything can observe the DSP or the echo bytes it writes back. */
/* SNESRECOMP_DSP_FRONTEND: the batch being launched also comes with the
 * records the S-DSP front end produced for it (runner/src/snes/
 * dsp_frontend.c): each decoded block (16 bytes: big-endian start address,
 * the 9 bytes as read at that sample, 5 pad) and each key on's start
 * address, in the order the S-DSP consumes them (sample by sample, voices
 * 0-7). `valid` is false when they cannot stand for ARAM: the front end was
 * not tracking every voice (pitch modulation), a read touched an echo
 * window while echo writes were on, or a buffer filled. The arrays stay
 * unchanged until the next launch's batch completes. */
typedef struct ApuDspRecords {
  const void *blocks;
  uint32_t nblocks;
  const uint16_t *keyons;
  uint32_t nkeyons;
  bool valid;
  /* SNESRECOMP_ECHO_IN_PLACE: the 16-byte lines of ARAM whose echo slots the
   * batch reads or writes, as runs of lines (wrapping at 4096). The host
   * writes them back and drops them from its data cache before the batch
   * starts; nruns > 16 means: the whole ARAM. Log entries with isReg 3 are
   * SPC writes diverted to the S-DSP: ARAM does not hold them; the batch
   * applies them at their tags. Other ARAM entries are already in ARAM. */
  uint16_t run_line[16], run_count[16];
  uint32_t nruns;
} ApuDspRecords;
#if SNESRECOMP_DSP_STREAM
/* The audio split (docs/n64/RED_DESIGN.md "The audio split"): the S-DSP
 * ("Yellow") owns its state and runs behind the SPC from batches Blue posts
 * and never joins. A back end implements these: the microcode on Red
 * (n64/rspdsp/snesdsp_rsp.c) or the C model (runner/src/snes/dsp_yellow_c.c).
 *
 * start: take over the S-DSP state (`dsp`, current at sample `at`); ARAM is
 *   the one, live ARAM; `untracked`: the voices Blue's front end does not
 *   track (see the ledger below), `conflict` those of them it stopped
 *   tracking for a read of echo bytes (isReg 4; the rest by PMON writes). post: queue `samples` samples with the log's
 *   register writes (isReg 1) and diverted SPC writes (isReg 3) at their
 *   tags, and the records in g_apu_dsp_records; returns at once (it may
 *   wait only for a free slot). progress: samples Yellow has run. wait:
 *   until progress reaches `sample` (posted already). regs: OUTX, ENVX and
 *   ENDX as of progress (after a wait to sample t: as of t, when the posts
 *   end at t). stop: run everything posted and hand the state back into
 *   `dsp` (saves, a front-end rebuild). discard: drop everything (reset). */
typedef struct ApuYellowRegs {
  uint8_t outx[8], envx[8], endx;
  uint32_t at;
} ApuYellowRegs;
void apu_yellow_start(const Dsp *dsp, uint8_t *aram, uint32_t at, uint8_t untracked,
                      uint8_t conflict);
void apu_yellow_post(const ApuDspLogEntry *log, uint32_t n, uint32_t samples);
uint32_t apu_yellow_progress(void);
void apu_yellow_wait(uint32_t sample);
const ApuYellowRegs *apu_yellow_regs(void);
void apu_yellow_stop(Dsp *dsp);
void apu_yellow_discard(void);
bool apu_yellow_running(void);
/* Output: sample s (absolute, counted like progress) is at
 * ring[(s & mask) * 4] (L, R, two unused), valid below progress. publish:
 * the progress, with the new samples made readable to the caller (the N64
 * back end drops their lines from the CPU's cache). Batches never cross
 * the ring's end (Blue posts at multiples of APU_STREAM_RING). */
#define APU_STREAM_RING 8192u
/* The most log entries in one post (the microcode back end decodes each
 * into at most 10 operations of its 4096). */
#define APU_STREAM_LOG_MAX 320u
/* Voices the front end does not track (pitch modulation, or a read of echo
 * bytes the S-DSP had still to write): the S-DSP reads their directory
 * entries and blocks from ARAM at its own sample. ARAM is ahead in time, so
 * while any voice is untracked Blue keeps the undo ledger: every SPC write
 * to ARAM as (time, address, old value), time being the sample before which
 * it happened. A read of address a at sample t takes the old value of the
 * oldest entry for a with time > t, else ARAM. Entries are in time order in
 * a ring [head, tail); Blue drops those the S-DSP has passed. A voice stops
 * being tracked by a PMON write (the S-DSP sees the register) or by a log
 * entry with isReg 4 (adr: the voices) at its tag; tracking resumes only
 * when the S-DSP hands its state back (apu_yellow_stop/start). */
typedef struct ApuLedgerEntry {
  uint32_t time;
  uint16_t adr;
  uint8_t old, pad;
} ApuLedgerEntry;
#define APU_LEDGER_LEN 4096u
extern ApuLedgerEntry g_apu_ledger[APU_LEDGER_LEN + 16];   /* (+16: the voices' chunked reads) */
extern uint32_t g_apu_ledger_head, g_apu_ledger_tail;
/* For a back end on another processor (the voice-major microcode): entries
 * are written through apu_host_uncached (an entry reaches RDRAM before the
 * data it covers can), the tail is published the same way (in a cache line
 * nothing else shares: an eviction must not write a stale copy), and per ARAM
 * page the time of its newest entry: a read at sample t of a page whose
 * time is not after t needs no scan. The CPU only writes these. */
extern uint32_t g_apu_ledger_tail_pub[4];   /* [0]; alone in its cache line */
extern uint32_t g_apu_ledger_page[256];
/* For the voices on the RSP (SNESRECOMP_YELLOW_VOX): per 16-byte line, its newest
 * entry's time and the tail just after that entry, written (uncached)
 * before the store itself can reach memory; and the ring's first 16
 * entries again after its end (the microcode reads entries in chunks). */
extern uint32_t g_apu_ledger_line[8192];
/* And sound RAM's 16-byte lines stored into since the executor last wrote
 * them to memory (a bit each; the executor clears them). */
extern uint32_t g_apu_vox_dirty[128];
void *apu_host_uncached(void *p);   /* the back end's: identity on the host */
const int16_t *apu_yellow_ring(uint32_t *mask);
uint32_t apu_yellow_publish(void);
#endif
#if SNESRECOMP_ECHO_IN_PLACE
/* Host cache hooks (the N64 build: n64/rspdsp/snesdsp_rsp.c): write back
 * and drop `len` bytes at `p` from the CPU's data cache; read one byte past
 * the cache. */
void apu_echo_cache_drop(const void *p, uint32_t len);
uint8_t apu_echo_read_uncached(const uint8_t *p);
#endif
extern ApuDspRecords g_apu_dsp_records;

#ifdef SNESRECOMP_DSP_LAUNCH_HOOK
bool SNESRECOMP_DSP_LAUNCH_HOOK(Dsp *dsp, uint8_t *aram, const ApuDspLogEntry *log,
                                uint32_t n, uint32_t samples, const uint8_t *pageMarks,
                                uint8_t *viewFresh);
void SNESRECOMP_DSP_JOIN_HOOK(void);
#endif

#endif
