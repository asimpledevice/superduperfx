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

/* SNESRECOMP_SPC_LEARN (SPCLEARN=1): the sound driver's variables are found by
 * its interpreter as it runs (spc_int.c, learn). 0: the build's list of them. */
#ifndef SNESRECOMP_SPC_LEARN
#define SNESRECOMP_SPC_LEARN 0
#endif
#if SNESRECOMP_SPC_LEARN
#define SPC_VARS_CONST
#else
#define SPC_VARS_CONST const
#endif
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
/* With the end of a park: where the voice would be by then, for the back
 * end to take over at the start of `sample`. */
enum { DSP_FE_COUNTER, DSP_FE_OFFSET, DSP_FE_FLAGS, DSP_FE_OLD, DSP_FE_OLDER };
typedef void DspFeStateFn(void *ctx, int voice, uint32_t sample, int field, uint16_t value);
/* Echo slots the S-DSP touches: `count` 4-byte units from unit `unit`
 * (wrapping at 16384), read each sample and also written when `writes`, at
 * samples before `s_end`. Called for every run, echo writes on or off. */
typedef void DspFeEchoFn(void *ctx, uint32_t unit, uint32_t count, uint32_t s_end, bool writes);

/* A note's walk (below, "Parked voices"): the blocks it passes, counted from
 * its key on, or from the loop it was looked up at. leg of them from base on, up to and with the one that ends
 * the sample; then len from loop on, over and over. n: passed so far.
 * first, last: the first and the last block with filter 0 among the leg;
 * fresh: the loop has one. entry: the directory entry it was made from. */
typedef struct DspFeWalk {
  uint16_t base, loop, leg, len, first, last, entry;
  bool fresh;
  uint32_t n;
} DspFeWalk;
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
  /* The note's walk, if known (w.n counts in any case). leaves: it holds
   * only up to the next end of the sample. stay: none is to be made before
   * the next key on or source. */
  bool walk, leaves, stay;
  bool vars;   /* without a walk, and it may be among the driver's variables ("Skipped voices"); parked without a walk: skipped */
  DspFeWalk w;
  /* Parked: its own pitch; its counter at the start of sample gt (w.n is as
   * of then); w.n when the park began; the sample of the decode that will
   * set its ENDX bit or at which the walk ends (UINT32_MAX: none). */
  bool parked;
  uint16_t gpitch, gcounter;
  uint32_t gpark, gt, gend;
  /* Keyed on out of a park, the new note's first block not decoded yet: the
   * walk of the note before. */
  bool owes;
  DspFeWalk owed;
} DspFeVoice;
/* A voice's room (DspFrontEnd.rooms, set by the host): it may be at up to
 * `room` bytes after `at`, and from its loop, now at loop_at, up to
 * loop_room after that; then the host is to look again (moved). (Not in the
 * voice's record: what lies behind the records would move in the data
 * cache, which cost Pitfall 0.7 ms a frame.) */
typedef struct DspFeRoom { uint16_t at, loop_at; uint32_t room, loop_room; } DspFeRoom;
extern DspFeRoom g_dsp_fe_room[8];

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
  /* Echo position, as of the start of sample echo_t. */
  uint32_t echo_t;
  uint16_t esa, delay, echo_index, echo_remain;
  bool echo_writes;
  uint32_t echo_owned[0x10000 / 4 / 32];   /* bit per 4-byte unit of ARAM */
  DspFeBlockFn *on_block;
  DspFeKeyOnFn *on_keyon;   /* optional */
  DspFeReadFn *on_read;     /* optional; called after the bytes are read */
  /* Parked voices (SNESRECOMP_FE_PARK, with on_park and on_state set,
   * while may_park). A voice in release whose envelope has reached 0 is
   * silent until its next key on, and the S-DSP still steps it through its
   * sample for ever. Here it is parked: its pitch counts as 0 on both
   * sides (no decodes, no block records; the back end is told through
   * on_park, as if the pitch registers had been written), and where it
   * would be is arithmetic.
   *
   * That rests on the note's walk: at its key on the blocks it will pass
   * are looked up, the sample to its end and then its loop, by their
   * headers. From the walk and a count of samples follow the voice's place,
   * the decode that sets its ENDX bit, and the decoder's last two samples,
   * which after a block with filter 0 are that block's own: they are made
   * again from the last such block on, when asked for. A sample starts with
   * one; a walk without one, or with too long a way from it
   * (DSP_FE_WALK_FAR), is not used, and its voice is never parked.
   *
   * A walk holds while its blocks and the loop's address stay as they are,
   * so the host allows walks (may_park) only while it passes on every store
   * to a byte one uses (dsp_fe_touch, before the store). Such a store,
   * pitch modulation or the host's word (dsp_fe_unpark_all) drops the walk.
   * If the voice is parked, that ends: the back end gets it as it would be
   * (on_state) and goes on with it. Another source or directory matters
   * where the voice next passes the end of its sample, so the walk holds up
   * to there.
   *
   * A voice in release without a walk gets one where it next passes the end
   * of its sample, counted from there: its loop, over and over. (Not if a
   * store dropped the last one: the driver uses those bytes.)
   *
   * A key on ends a park too. It sets all of the voice but the decoder's
   * last two samples, and a first block with filter 0 replaces those. So
   * for such a note they are only made if a store comes between the key on
   * and that block's decode and touches it or what they are made from
   * (owes); for another they are made at the key on. */
  /* Skipped voices (SNESRECOMP_FE_SKIP=1; not exact, owner decision
   * 2026-12-24). A silent voice may be left "playing" the driver's own
   * variables. Its sample ends when a header it passes has bit 0 set, and
   * where one is a variable (g_spc_vars, from the driver's code), both on
   * the way to its next end and round its loop, that is whenever the
   * driver's values happen to say so: no driver can mean anything by it.
   * Such a voice is parked where it is and not read
   * any more, until its next key on or another source or directory: it
   * passes no block, sets no ENDX bit, and no store is watched for it.
   * What differs from the S-DSP: that voice's ENDX bit (and what the
   * driver keeps of it in sound RAM), and the decoder's last two samples
   * if its next note does not begin with filter 0. A silent voice on a
   * real sample is not such a voice: its end comes when it should, for a
   * driver that uses it as a timer. */
  /* Where the next block record goes, if the host gives a place (then
   * on_block is not called): up to rec_end; rec_full if one did not fit. */
  DspFeBlockRec *rec, *rec_end;
  bool rec_full;
  DspFeParkFn *on_park;     /* optional */
  DspFeStateFn *on_state;   /* optional */
  uint8_t parked, walks;    /* voices parked; voices with a walk or that owe */
  bool may_park;
  bool may_skip;            /* (a voice may be skipped, whether or not it may be parked: no store is watched for it) */
  bool new_walks;           /* (set here, cleared by the host: other bytes to pass stores on for) */
  /* Pages whose stores keep dropping walks: a driver's variables, which a
   * voice it does not use may "play" (Pitfall's do). A park there ends at
   * once, and every store there would have to be passed on. The build finds
   * most of them in the driver's code (SNESRECOMP_FE_VAR_PAGES,
   * g_spc_var_pages: tools/n64/spc_hle/spcir.c). For what it does not know
   * (another driver, stores through pointers) they are counted: the fourth
   * drop within some 4 s (2^17 samples) is the last: no walk through that
   * page until those are over. drops: two bits a page (low, high). */
  uint8_t drops[2][32];
  /* What a voice may read next has changed by other than going on through
   * its sample and round its loop, or it has left its room: a key on
   * latched or taken, another source or directory, a walk made, dropped or
   * left, a park's end, a voice no longer tracked. Set here; the host
   * clears it (apu.c, apu_varsFree). rooms: g_dsp_fe_room is set. */
  bool moved, rooms;
  uint32_t drops_at;
  DspFeEchoFn *on_echo;     /* optional */
  void *ctx;
} DspFrontEnd;

/* Start from the S-DSP's current state (at sample `now`). */
void dsp_fe_init(DspFrontEnd *fe, const struct Dsp *dsp, const uint8_t *aram, uint32_t now,
                 DspFeBlockFn *on_block, void *ctx);
/* Process every sample before `sample` (no-op unless an event is due). */
void dsp_fe_run(DspFrontEnd *fe, uint32_t sample);
static inline void dsp_fe_advance(DspFrontEnd *fe, uint32_t sample) {
  if (fe->next < sample) dsp_fe_run(fe, sample);
  else fe->now = sample;
}
/* Stop tracking a voice (as pitch modulation does): no more of its blocks,
 * key ons or ENVX here; the S-DSP reads its samples itself. Callable from
 * the callbacks (for the voice being decoded). */
static inline void dsp_fe_untrack(DspFrontEnd *fe, int voice) {
  fe->v[voice].pmod = true;
  fe->untracked |= (uint8_t)(1u << voice);
  fe->conflict |= (uint8_t)(1u << voice);
  fe->moved = true;
}
/* A register write at sample fe->now (call dsp_fe_advance first). */
void dsp_fe_write(DspFrontEnd *fe, uint8_t adr, uint8_t val);
/* State queries at sample fe->now. */
uint16_t dsp_fe_counter(const DspFrontEnd *fe, int voice);
static inline uint8_t dsp_fe_endx(const DspFrontEnd *fe) { return fe->endx; }
static inline bool dsp_fe_parked(const DspFrontEnd *fe, int voice) { return fe->v[voice].parked; }
/* A store to adr is about to be made, at sample fe->now: the walks it would
 * upset are dropped, their parks end. True if there were any. */
bool dsp_fe_touch(DspFrontEnd *fe, uint16_t adr);
/* Every walk is dropped and every park ends, at sample fe->now. */
void dsp_fe_unpark_all(DspFrontEnd *fe);
/* The same for all that have a walk or owe; a skipped voice stays skipped. */
void dsp_fe_unwalk_all(DspFrontEnd *fe);
/* May the first leg blocks of a walk still be needed? (To go on, or for the
 * decoder's last two samples.) */
enum { DSP_FE_WALK_FAR = 1024 };
static inline bool dsp_fe_leg_used(const DspFeWalk *w) {
  return !w->fresh || w->n <= w->leg + (uint32_t)DSP_FE_WALK_FAR;
}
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
