/* The S-DSP's voices, stepped a voice and a round at a time: the C model of
 * what the RSP does before it mixes (docs/n64/YELLOW_MIXER.md, "Voices on
 * the RSP"). It is exact, as the earless DSP is (dsp_frontend.c), and its
 * description of each round must equal the earless DSP's
 * (dsp_fe_rounds), field by field and block byte by block byte; the
 * microcode must equal it.
 *
 * Its shape is the RSP's, not the CPU's: a fixed state block, each voice
 * taken through the whole round before the next (the voices meet only
 * through the register writes, which each voice reads from the round's
 * log), and from event to event: a register write that concerns the
 * voice, the sample a block is decoded on, a key on's even sample. Between
 * events the position is linear and the envelope jumps from step to step.
 * None of the earless DSP's CPU shortcuts (parked voices, the lazy
 * envelope): they save the CPU work the RSP does not mind.
 *
 * Not tracked, as in the earless DSP: a voice under pitch modulation (its
 * rounds say `untracked`). */
#ifndef SNES_DSP_VOICES_H
#define SNES_DSP_VOICES_H

#include <stdbool.h>
#include <stdint.h>
#include "dsp_frontend.h"

struct Dsp;

/* A register write, made before sample `s` of the round. */
typedef struct { uint8_t s, reg, val, pad; } DvWrite;

typedef struct {
  uint16_t pitch, counter, offset;
  uint16_t gain, rate_counter, sustain, gain_value;
  uint16_t rates[4];        /* attack, decay, sustain, gain (dsp.c adsrRates) */
  uint8_t srcn, prev_flags, state, gain_mode;
  bool key_on, key_off, use_gain, direct_gain, pmod;
} DvVoice;

typedef struct {
  DvVoice v[8];
  uint8_t reg[128];         /* the registers as written */
  uint16_t dir;
  uint8_t endx;
  bool reset;               /* FLG bit 7 */
  uint8_t odd;              /* 1: the next round's first sample is odd */
  uint8_t kon_next;         /* voices whose key on fell on a round's last sample */
} DvState;

/* Sound RAM as the voices read it (docs/n64/YELLOW_MIXER.md, "Voices on
 * the RSP": the selective undo ledger). `aram` is sound RAM now, ahead of
 * the voices; a store into a watched page since keeps its old byte in the
 * ledger, with the sample it was made before. A read at sample t takes the
 * old byte of the oldest entry for the address with a sample after t, or
 * sound RAM if there is none: what the chip read at t. `newest` is each
 * page's newest entry's sample: a page whose newest entry is not after t
 * needs no look; with it, the ledger's tail just after that entry (pairs:
newest[2 * line], newest[2 * line + 1], by 16-byte line: a hot page, such
as the direct page, need not make every read look; the microcode reads both after
the bytes, the C model scans to `tail`). (Entries in order of sample, a
ring of mask + 1.) */
typedef struct { uint32_t s; uint16_t adr; uint8_t old, pad; } DvLedgerEntry;
typedef struct {
  const uint8_t *aram;
  const DvLedgerEntry *led;
  uint32_t head, tail, mask;
  const uint32_t *newest;   /* [4096][2] */
} DvMem;
static inline uint8_t dv_read(const DvMem *m, uint16_t adr, uint32_t t) {
  if (m->led && (int32_t)(m->newest[2 * (adr >> 4)] - t) > 0) {
    /* (from the newest down: only the entries after t; the last match is the oldest) */
    int v = -1;
    for (uint32_t k = m->tail; k != m->head;) {
      const DvLedgerEntry *e = &m->led[--k & m->mask];
      if ((int32_t)(e->s - t) <= 0) break;
      if (e->adr == adr) v = e->old;
    }
    if (v >= 0) return (uint8_t)v;
  }
  return m->aram[adr];
}

/* From a Dsp current at the round's start. */
void dv_init(DvState *st, const struct Dsp *d);
/* One round of n samples (1 to 64) from sample s0, with its writes, in
 * order of sample: the round described in out[8], as dsp_fe_rounds
 * describes it. */
void dv_round(DvState *st, const DvMem *m, uint32_t s0, const DvWrite *w, int nw, int n, DspFeVoiceRound out[8]);
/* The pages the voices may read in the next `samples` samples, from where
 * they are and at their pitch, with their loop targets and their
 * directory entries (bits in pages[32]; or'ed in). Voices not tracked are
 * left out. And those a key on of voice i would read (dv_watch_keyon,
 * from the registers as they are: the CPU's at a KON write). */
void dv_watch(const DvState *st, const uint8_t *aram, uint32_t samples, uint8_t pages[32]);
void dv_watch_keyon(const uint8_t *aram, uint16_t dir, uint8_t srcn, uint16_t pitch, uint32_t samples, uint8_t pages[32]);
/* ENVX of a voice and ENDX, at the end of the last round. */
static inline uint8_t dv_envx(const DvState *st, int i) { return (uint8_t)(st->v[i].gain >> 4); }
static inline uint8_t dv_endx(const DvState *st) { return st->endx; }

#endif
