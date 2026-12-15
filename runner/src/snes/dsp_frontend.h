/* S-DSP front end: the control half of the S-DSP (docs/n64/RED_DESIGN.md,
 * "ARAM between the SPC and the S-DSP: the agreed design").
 *
 * It runs beside the SPC, in the SPC's time, and tracks exactly what the C
 * S-DSP (dsp.c dsp_cycle) does with positions: each voice's pitch counter,
 * the BRR block it decodes when the counter passes $FFFF (with the previous
 * block's loop / end flags, the directory's loop address and ENDX), and key
 * on (polled on even samples, after the decode; KOF held keeps a key on
 * latched). At each block decode it reads the 9-byte block from ARAM at
 * that sample, the moment the S-DSP would, and reports it (on_block), so a
 * back end that only synthesises (Red) never needs the SPC's ARAM.
 *
 * Event-driven: it keeps the next sample at which anything can happen (the
 * earliest block decode over the voices, a pending key on) and does nothing
 * until then; a voice's decode sample follows from its counter and pitch.
 * Callers advance it to the current sample before every S-DSP register
 * write and ARAM write (dsp_fe_advance), then pass register writes on
 * (dsp_fe_write).
 *
 * Not predictable here: pitch modulation (a voice's pitch depends on the
 * previous voice's output). Such voices are dropped from tracking
 * (dsp_fe_tracked) and need the S-DSP itself.
 *
 * Echo position: the echo ring's position (ESA + index * 4, wrapping when
 * `remain` runs out, a new EDL taking effect at the wrap) is tracked
 * lazily, and with echo writes on (FLG bit 5 clear) every 4-byte unit the
 * S-DSP rewrites is marked in echo_owned: those bytes hold the S-DSP's own
 * output, which this ARAM (the SPC's) does not have. Nothing is unmarked
 * here; a host that gets the S-DSP's bytes back clears them
 * (dsp_fe_echo_clear). Query with dsp_fe_echo_owned.
 *
 * Envelopes are lazy: a voice's envelope (gain, stage, rate counter) is
 * stepped, exactly as dsp_cycleChannel does, only when something needs it:
 * an ENVX read (dsp_fe_envx), a block ending without a loop, a key on, a
 * write to the voice's ADSR/GAIN registers, KOF or FLG (key off and reset
 * act on every sample while set). */
#ifndef SNESRECOMP_DSP_FRONTEND_H
#define SNESRECOMP_DSP_FRONTEND_H

#include <stdbool.h>
#include <stdint.h>

struct Dsp;

/* A block record, as the S-DSP's microcode takes it: the block's address
 * and its 9 bytes as read at its sample. */
typedef struct { uint16_t start; uint8_t b[9]; uint8_t pad[5]; } DspFeBlockRec;
typedef void DspFeBlockFn(void *ctx, int voice, uint32_t sample, uint16_t start,
                          const uint8_t bytes[9]);
/* A key on's start address (read from the directory at that sample). */
typedef void DspFeKeyOnFn(void *ctx, int voice, uint32_t sample, uint16_t start);
/* Every ARAM range the front end reads: directory entries and blocks. */
typedef void DspFeReadFn(void *ctx, int voice, uint32_t sample, uint16_t adr, unsigned len);
/* A voice is parked, or leaves the park, from `sample` on (see "Parked
 * voices" below): the back end is to take its pitch as `pitch` from that
 * sample (0 while parked, the voice's own again after). */
typedef void DspFeParkFn(void *ctx, int voice, uint32_t sample, bool parked, uint16_t pitch);
/* Echo slots the S-DSP touches: `count` 4-byte units from unit `unit`
 * (wrapping at 16384), read each sample and also written when `writes`, at
 * samples before `s_end`. Called for every run, echo writes on or off. */
typedef void DspFeEchoFn(void *ctx, uint32_t unit, uint32_t count, uint32_t s_end, bool writes);

typedef struct DspFeVoice {
  uint32_t t;          /* the counter is as of the start of sample t */
  uint16_t pitch, counter, offset;
  uint8_t srcn, prev_flags;
  bool key_on, key_off, pmod;
  /* Envelope, as of the start of sample te. */
  uint32_t te;
  uint16_t gain, rate_counter, sustain, gain_value;
  uint16_t rates[4];   /* attack, decay, sustain, gain (dsp.c adsrRates) */
  uint8_t state, gain_mode;
  bool use_gain, direct_gain;
  /* Parked (below): the walk the voice would be on, not made block by
   * block. Its own pitch; the counter at the start of sample gt; the next
   * block's address and the last one's flags, behind by gowed decodes; the
   * sample of the decode that will set its ENDX bit (UINT32_MAX: none
   * planned). */
  bool parked;
  uint8_t gflags;
  uint16_t gpitch, gcounter, goffset;
  uint32_t gt, gowed, gend;
} DspFeVoice;

/* ---- Rounds, for the S-DSP as a mixer (docs/n64/YELLOW_MIXER.md) ---------
 * With round_n set, the front end describes each round of round_n samples
 * to on_round as the mixer takes it: for every voice, the stretches of
 * samples between key ons, each with where the voice is before its first
 * sample and after its last (1/4096 of a sample from the start of the
 * block it is playing), the blocks it decodes meanwhile, and the envelope
 * after its first sample's step and after its last's. The volumes and the
 * noise and echo flags are the registers' at the round's end. A round is
 * fe->round_len samples: round_n, or fewer for one cut short by
 * dsp_fe_round_flush. */
enum { kDspFeRoundSegs = 3, kDspFeRoundBlocks = 14 };
typedef struct DspFeSeg {
  uint8_t from, to;          /* samples [from, to) of the round */
  bool key_on;               /* it starts at a key on: the mixer clears the voice's window first */
  uint8_t nblocks, wraps;    /* (wraps: the blocks decoded by the counter's wrap; one more may follow, decoded on a key on's sample) */
  uint32_t u0, u_end;
  uint16_t g0, g1;
  uint16_t blocks[kDspFeRoundBlocks];
  uint8_t data[kDspFeRoundBlocks][9];   /* their bytes, as read at the sample each was decoded */
} DspFeSeg;
typedef struct {
  DspFeSeg seg[kDspFeRoundSegs];
  uint8_t nseg;
  bool over;                 /* more stretches or blocks than fit: the round is not described */
  bool untracked;            /* pitch modulation: the front end does not have the voice */
  bool noise, echo;
  int8_t vol_l, vol_r;
} DspFeVoiceRound;
typedef void DspFeRoundFn(void *ctx, uint32_t first_sample, const DspFeVoiceRound round[8]);

typedef struct DspFrontEnd {
  /* What every call reads, together: on the N64 the front end runs a few
   * hundred times a frame between stretches of SPC code, its data out of
   * the 8 KB data cache each time, and a voice's own record is 40 bytes. */
  const uint8_t *aram;
  uint32_t now;        /* samples processed (the next sample's index) */
  uint32_t next;       /* earliest event over the voices */
  uint32_t even_base;  /* a sample index that was an even sample */
  uint32_t vnext[8];   /* each voice's next sample with an event (UINT32_MAX: none) */
  uint32_t events;     /* statistics: samples on which work was done */
  uint32_t runs;       /* statistics: dsp_fe_run calls */
  DspFeVoice v[8];
  uint16_t dir;
  uint8_t endx;
  uint8_t untracked;   /* voices not tracked (pitch modulation, or conflict below) */
  uint8_t conflict;    /* voices untracked by dsp_fe_untrack (a read of echo bytes) */
  bool reset;          /* FLG bit 7 */
  /* Asleep (docs/n64/YELLOW_MIXER.md, "Voices on the RSP"): the voices are
   * not stepped and writes to them are not made; the registers (reg[])
   * and the echo's position still are. What it says about a voice is then
   * not the chip's: it is woken from an exact state before it is asked. */
  bool asleep;
  /* Echo position, as of the start of sample echo_t. */
  uint32_t echo_t;
  uint16_t esa, delay, echo_index, echo_remain;
  bool echo_writes;
  uint32_t echo_owned[0x10000 / 4 / 32];   /* bit per 4-byte unit of ARAM */
  DspFeBlockFn *on_block;
  DspFeKeyOnFn *on_keyon;   /* optional */
  DspFeReadFn *on_read;     /* optional; called after the bytes are read */
  /* Parked voices (SNESRECOMP_FE_PARK, with on_park set). A voice in
   * release whose envelope has reached 0 is silent until its next key on,
   * and the S-DSP still steps it through its sample for ever. Here it is
   * parked instead: from then on its pitch counts as 0 on both sides (no
   * decodes, no block records; the back end is told through on_park, as
   * if the pitch registers had been written), and only its ENDX bit is
   * kept right, by reading ahead to the block that ends the sample and
   * computing the sample at which the voice would have passed it. A key on
   * ends the park at the sample that takes it. What differs from the
   * S-DSP: the pitch counter stands still meanwhile, so after the key on
   * the voice's blocks fall up to one block's time apart from where they
   * would; and block headers a parked voice passes are read when they are
   * needed, not at their samples, which only differs if they change. */
  /* Where the next block record goes, if the host gives a place (then
   * on_block is not called): up to rec_end; rec_full if one did not fit. */
  DspFeBlockRec *rec, *rec_end;
  bool rec_full;
  DspFeParkFn *on_park;     /* optional */
  /* Rounds (above). stop: the sample at which dsp_fe_advance must go
   * through dsp_fe_run for them (UINT32_MAX: no rounds). */
  DspFeRoundFn *on_round;
  uint32_t round_n, round_s0, stop;
  uint32_t round_len;        /* the samples of the round being described to on_round */
  uint16_t round_echo_index, round_echo_remain;   /* the echo ring's position at the round's first sample */
  bool round_g0_due;         /* the envelopes after the round's first sample are still to be taken */
  uint8_t round_kon;         /* voices whose key on fell on a round's last sample */
  DspFeVoiceRound round[8];
  uint8_t reg[128];          /* the registers as written, at fe->now */
  uint8_t parked;           /* voices parked */
  DspFeEchoFn *on_echo;     /* optional */
  void *ctx;
} DspFrontEnd;

/* Start from the S-DSP's current state (at sample `now`). */
void dsp_fe_init(DspFrontEnd *fe, const struct Dsp *dsp, const uint8_t *aram, uint32_t now,
                 DspFeBlockFn *on_block, void *ctx);
/* Process every sample before `sample` (no-op unless an event is due). */
void dsp_fe_run(DspFrontEnd *fe, uint32_t sample);
static inline void dsp_fe_advance(DspFrontEnd *fe, uint32_t sample) {
  if (fe->next < sample || fe->stop <= sample) dsp_fe_run(fe, sample);
  else fe->now = sample;
}
/* Stop tracking a voice (as pitch modulation does): no more of its blocks,
 * key ons or ENVX here; the S-DSP reads its samples itself. Callable from
 * the callbacks (for the voice being decoded). */
static inline void dsp_fe_untrack(DspFrontEnd *fe, int voice) {
  fe->v[voice].pmod = true;
  fe->untracked |= (uint8_t)(1u << voice);
  fe->conflict |= (uint8_t)(1u << voice);
}
/* Start describing rounds of n samples to fn, from the round fe->now is in
 * (rounds start at multiples of n). */
void dsp_fe_rounds(DspFrontEnd *fe, uint32_t n, DspFeRoundFn *fn);
/* The same, with the first round starting at fe->now (and so every round a
 * multiple of n after it). */
void dsp_fe_rounds_from(DspFrontEnd *fe, uint32_t n, DspFeRoundFn *fn);
/* End the round in the making at fe->now (every sample before it is
 * processed): it is described as a short round, if it has any sample, and
 * the next one starts here. */
void dsp_fe_round_flush(DspFrontEnd *fe);
/* The state the front end tracks, written into a Dsp as of fe->now: each
 * tracked voice's position, flags, latches and envelope (with its ENVX
 * register), ENDX, the echo ring's position, and which samples are even.
 * What it does not track is left as it is: registers and what they
 * decode to, decode buffers, outputs, the filter's history, the noise. */
struct Dsp;
void dsp_fe_export(DspFrontEnd *fe, struct Dsp *d);
/* Put the voices to sleep (see asleep). */
void dsp_fe_sleep(DspFrontEnd *fe);
/* A register write at sample fe->now (call dsp_fe_advance first). */
void dsp_fe_write(DspFrontEnd *fe, uint8_t adr, uint8_t val);
/* State queries at sample fe->now. */
uint16_t dsp_fe_counter(const DspFrontEnd *fe, int voice);
static inline uint8_t dsp_fe_endx(const DspFrontEnd *fe) { return fe->endx; }
static inline bool dsp_fe_parked(const DspFrontEnd *fe, int voice) { return fe->v[voice].parked; }
/* After dsp_fe_init from a state in which the back end has voice `voice`
 * parked (its pitch there is 0): park it here too, with its own pitch. */
void dsp_fe_repark(DspFrontEnd *fe, int voice, uint16_t pitch);
/* ENVX at sample fe->now (gain >> 4): steps the voice's envelope up to now. */
uint8_t dsp_fe_envx(DspFrontEnd *fe, int voice);
/* Has the S-DSP's echo rewritten any byte of [adr, adr + len) (mod 64K)?
 * As of the echo position's time: inside on_read, the sample being read
 * (its own echo write comes after); elsewhere call dsp_fe_echo_sync first. */
bool dsp_fe_echo_owned(const DspFrontEnd *fe, uint16_t adr, unsigned len);
/* Bring the echo position (and echo_owned) up to fe->now. */
void dsp_fe_echo_sync(DspFrontEnd *fe);
/* The host has ARAM's copy of [adr, adr + len) from the S-DSP again. */
void dsp_fe_echo_clear(DspFrontEnd *fe, uint16_t adr, unsigned len);
/* Echo position at fe->now (index into the ring, samples left before it wraps). */
void dsp_fe_echo_position(DspFrontEnd *fe, uint16_t *index, uint16_t *remain);
/* Step a voice's envelope up to fe->now (dsp_fe_envx does this). */
void dsp_fe_env_sync(DspFrontEnd *fe, int voice);
static inline bool dsp_fe_tracked(const DspFrontEnd *fe, int voice) {
  return !((fe->untracked >> voice) & 1);
}

#endif
