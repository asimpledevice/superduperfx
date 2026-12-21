/* Inline SPC-side checks for the deferred S-DSP (see apu.h). Included by
 * spc.c and apu.c once both Apu and Spc are complete types. */
#ifndef APU_DSP_WATCH_H
#define APU_DSP_WATCH_H

#include "apu.h"
#include "spc.h"
/* The sound RAM paths below are inlined into every caller; the lifted
 * driver's generated C (spc_hle.h) asks for it to be forced, since GCC
 * otherwise leaves them as calls in that file. */
#ifndef APU_RAM_INLINE
#define APU_RAM_INLINE inline
#endif

#if SNESRECOMP_ECHO_IN_PLACE && !(SNESRECOMP_APU_DEFER_DSP && SNESRECOMP_DSP_FRONTEND)
#error "SNESRECOMP_ECHO_IN_PLACE needs SNESRECOMP_APU_DEFER_DSP and SNESRECOMP_DSP_FRONTEND"
#endif
/* An SPC store to a 32-byte line holding translated code (the SPC
 * translator, SNESRECOMP_SPC_DBT) drops the translations: every variant
 * below checks it. */
#if SNESRECOMP_SPC_DBT
#define APU_DBT_BEFORE_ARAM_WRITE(adr) \
  do { if (__builtin_expect(g_spc_dbt_code[(adr) >> 8] & (1u << (((adr) >> 5) & 7)), 0)) \
         spc_dbt_code_written(adr); } while (0)
#else
#define APU_DBT_BEFORE_ARAM_WRITE(adr) ((void)0)
#endif
#if SNESRECOMP_DSP_STREAM
/* The audio split: the SPC's ARAM accesses leave the fast path only on
 * pages where the S-DSP may still touch an echo line (its ring in use, or a
 * line stamped past its progress). apu.c decides exactly per line. */
#define APU_DSP_PAGE_BIT(marks, adr) ((marks)[(adr) >> 11] & (1u << (((adr) >> 8) & 7)))
void apu_dspWriteSlow(Apu* apu, uint16_t adr, uint8_t val);
uint8_t apu_dspReadSlow(Apu* apu, uint16_t adr);
static APU_RAM_INLINE bool apu_streamLate(const Apu* apu, uint32_t stamp) {
  return (int32_t)(stamp - apu->dspAt) > 0;
}
void apu_streamLedger(Apu* apu, uint16_t adr);
#ifndef SNESRECOMP_STREAM_SLOW_BITS
#define SNESRECOMP_STREAM_SLOW_BITS 1   /* 0: test the stamps on every access; 2: both, compared */
#endif
extern uint32_t g_apu_stream_slow_bad;
/* (An untracked voice: every store goes in the ledger, which the slow path
 * keeps. The fast path keeps it too, but translated code's does not.) */
static APU_RAM_INLINE bool apu_streamWriteExact(const Apu* apu, uint32_t p) {
  return ((apu->echoRegion[p >> 3] >> (p & 7)) & 1) || apu_streamLate(apu, apu->echoPageTouch[p]) ||
         apu_streamLate(apu, apu->echoPageDirty[p]) || (SNESRECOMP_SPC_DBT && apu->fe.untracked);
}
static APU_RAM_INLINE bool apu_streamReadExact(const Apu* apu, uint32_t p) {
  return (apu->fe.echo_writes && ((apu->echoRegion[p >> 3] >> (p & 7)) & 1)) ||
         apu_streamLate(apu, apu->echoPageDirty[p]);
}
bool apu_streamWriteSlowNow(Apu* apu, uint32_t p);
bool apu_streamReadSlowNow(Apu* apu, uint32_t p);
static APU_RAM_INLINE bool apu_streamWriteIsSlow(Apu* apu, uint32_t p) {
#if SNESRECOMP_STREAM_SLOW_BITS == 0
  return apu_streamWriteExact(apu, p);
#else
  const bool bit = (apu->spc->dspWatchLog[p >> 3] >> (p & 7)) & 1;
#if SNESRECOMP_STREAM_SLOW_BITS == 2
  if (!bit && apu_streamWriteExact(apu, p)) { g_apu_stream_slow_bad++; return true; }
#endif
  return __builtin_expect(bit, 0) && apu_streamWriteSlowNow(apu, p);
#endif
}
static APU_RAM_INLINE bool apu_streamReadIsSlow(Apu* apu, uint32_t p) {
#if SNESRECOMP_STREAM_SLOW_BITS == 0
  return apu_streamReadExact(apu, p);
#else
  const bool bit = (apu->spc->dspWatchSync[p >> 3] >> (p & 7)) & 1;
#if SNESRECOMP_STREAM_SLOW_BITS == 2
  if (!bit && apu_streamReadExact(apu, p)) { g_apu_stream_slow_bad++; return true; }
#endif
  return __builtin_expect(bit, 0) && apu_streamReadSlowNow(apu, p);
#endif
}
#ifdef N64_FE_PROF_LINES
/* (With N64_FE_PROF.) Does the driver store into sample data a voice plays? g_fe_line_at: the
 * sample at which the front end last read each 16-byte line of sound RAM
 * for a voice (a block, a directory entry), plus 1. g_fe_stores: SPC stores
 * to a line read in the last second, and those that change the byte; the
 * same for a line read at any time before. */
extern uint32_t g_fe_line_at[4096], g_fe_stores[4];
#define APU_FE_STORE_NOTE(apu, adr, val) do { \
    const uint32_t fe_at_ = g_fe_line_at[(adr) >> 4]; \
    if (__builtin_expect(fe_at_ != 0, 0)) { \
      const int fe_old_ = (apu)->dspEdges + 1u - fe_at_ > 32000u; \
      g_fe_stores[2 * fe_old_]++; \
      if ((apu)->ram[adr] != (val)) g_fe_stores[2 * fe_old_ + 1]++; \
    } } while (0)
#else
#define APU_FE_STORE_NOTE(apu, adr, val) ((void)0)
#endif
#ifdef N64_FE_PROF_PAGES
extern uint8_t g_fe_pages[32];
extern uint32_t g_fe_pagestat[6], g_fe_pagehit[256];
#define APU_FE_PAGE_NOTE(apu, adr, val) do { g_fe_pagestat[0]++; \
    if ((g_fe_pages[(adr) >> 11] >> (((adr) >> 8) & 7)) & 1) { g_fe_pagestat[1]++; g_fe_pagehit[(adr) >> 8]++; if ((apu)->ram[adr] != (val)) g_fe_pagestat[2]++; } } while (0)
#else
#define APU_FE_PAGE_NOTE(apu, adr, val) ((void)0)
#endif
static APU_RAM_INLINE void apu_spcWriteRam(Apu* apu, uint16_t adr, uint8_t val) {
  APU_FE_PAGE_NOTE(apu, adr, val);
  APU_FE_BEFORE_ARAM_WRITE_AT(apu, adr);
  APU_DBT_BEFORE_ARAM_WRITE(adr);
  APU_FE_ECHO_LOG(apu, adr, 1);
  APU_FE_STORE_NOTE(apu, adr, val);
  const uint32_t p = adr >> 8;
  if (__builtin_expect(apu_streamWriteIsSlow(apu, p), 0)) {
    apu_dspWriteSlow(apu, adr, val);   /* (keeps the ledger if it stores) */
  } else {
    if (__builtin_expect(apu->fe.untracked != 0, 0)) apu_streamLedger(apu, adr);
    apu->ram[adr] = val;
  }
}
static APU_RAM_INLINE uint8_t apu_spcReadRam(Apu* apu, uint16_t adr) {
  APU_FE_ECHO_LOG(apu, adr, 0);
  const uint32_t p = adr >> 8;
  if (__builtin_expect(apu_streamReadIsSlow(apu, p), 0))
    return apu_dspReadSlow(apu, adr);
  return apu->ram[adr];
}
#elif SNESRECOMP_APU_DEFER_DSP
/* Page marks during a batch (bits in Spc.dspWatchLog/dspWatchSync): LOG =
 * the DSP may read the page, so SPC writes there are logged; SYNC = the DSP
 * may write it (echo), so SPC reads there sync first. All clear between
 * batches. */
#define APU_DSP_PAGE_BIT(marks, adr) ((marks)[(adr) >> 11] & (1u << (((adr) >> 8) & 7)))
/* Writes that leave the inline path: to a page the batch may read, or one
 * whose copy in the batch host's view is current. */
#ifdef SNESRECOMP_DSP_LAUNCH_HOOK
#define APU_DSP_WRITE_SLOW(spc, adr) \
  (((spc)->dspWatchLog[(adr) >> 11] | (spc)->dspViewFresh[(adr) >> 11]) & (1u << (((adr) >> 8) & 7)))
#else
#define APU_DSP_WRITE_SLOW(spc, adr) APU_DSP_PAGE_BIT((spc)->dspWatchLog, adr)
#endif
/* An SPC write to plain ARAM. The check stays small because it is inlined
 * into every SPC store; logging is out of line. */
static APU_RAM_INLINE void apu_spcWriteRam(Apu* apu, uint16_t adr, uint8_t val) {
  APU_FE_BEFORE_ARAM_WRITE_AT(apu, adr);
  APU_FE_ECHO_LOG(apu, adr, 1);
  APU_DBT_BEFORE_ARAM_WRITE(adr);
#if SNESRECOMP_APU_DEFER_DSP_VERIFY
  if (apu->dspPending) { apu_dspLogRam(apu, adr, val); return; }
#endif
  if (__builtin_expect(APU_DSP_WRITE_SLOW(apu->spc, adr), 0))
    apu_dspWriteSlow(apu, adr, val);
  else
    apu->ram[adr] = val;
}
/* An SPC read of plain ARAM: pages the DSP writes (echo) may hold owed data. */
#if SNESRECOMP_ECHO_IN_PLACE
uint8_t apu_dspReadSlow(Apu* apu, uint16_t adr);
#endif
static APU_RAM_INLINE uint8_t apu_spcReadRam(Apu* apu, uint16_t adr) {
  APU_FE_ECHO_LOG(apu, adr, 0);
  if (__builtin_expect(APU_DSP_PAGE_BIT(apu->spc->dspWatchSync, adr), 0)) {
#if SNESRECOMP_ECHO_IN_PLACE
    return apu_dspReadSlow(apu, adr);
#else
    apu_dspEchoRead(apu);
#endif
  }
  return apu->ram[adr];
}
#else
static APU_RAM_INLINE void apu_spcWriteRam(Apu* apu, uint16_t adr, uint8_t val) {
  APU_FE_BEFORE_ARAM_WRITE_AT(apu, adr);
  APU_FE_ECHO_LOG(apu, adr, 1);
  APU_DBT_BEFORE_ARAM_WRITE(adr);
  apu->ram[adr] = val;
}
static APU_RAM_INLINE uint8_t apu_spcReadRam(Apu* apu, uint16_t adr) {
  APU_FE_ECHO_LOG(apu, adr, 0);
  return apu->ram[adr];
}
#endif

#endif
