/* The S-DSP as a mixer behind the runner's S-DSP interface
 * (docs/n64/YELLOW_MIXER.md, step 5; apu_dsp_batch.h's apu_yellow_*).
 *
 * dsp_yellow_mix.c is the part every build shares: it takes each round
 * as the front end describes it, makes the mixer's commands, and keeps
 * what the interface asks for (progress, the output ring, the state at a
 * start and at a stop). What runs the commands is an executor: the
 * microcode on the RSP (n64/rspmix/snesmix_rsp.c) or the C model
 * (dsp_yellow_mix.c itself, when YMIX_EXEC_EXTERNAL is not defined: host
 * builds and tests). */
#ifndef SNES_DSP_YELLOW_MIX_H
#define SNES_DSP_YELLOW_MIX_H

#include <stdbool.h>
#include <stdint.h>
#include "dsp_mix.h"

struct DspFrontEnd;
struct Dsp;

/* The runner's side (apu.c). attach: after the front end is built from a
 * Dsp that is current at the front end's sample; rounds are counted from
 * there. poke: a store by the SPC into a line of the echo ring that the
 * S-DSP owns, made before sample `sample`. */
void apu_yellow_mix_attach(struct DspFrontEnd *fe, struct Dsp *dsp, uint8_t *aram);
void apu_yellow_mix_poke(uint32_t sample, uint16_t adr, uint8_t val);

/* One round for an executor. A command's blocks are nblocks of the
 * round's, from blk on, in the order the voice decodes them. */
enum { kYmixCmds = 24, kYmixBlocks = 80, kYmixPokes = 16 };
typedef struct {
  uint8_t voice, from, to, nblocks;
  bool key_on, echo, noise;
  uint8_t blk;
  uint32_t pos, step;
  int32_t dg;
  int16_t g0;
  int8_t vol_l, vol_r;
} YmixCmd;
typedef struct {
  uint32_t s0;
  uint8_t len, ncmd, nblk;
  bool noise;                 /* a noise voice sounds: the round's noise is made first */
  uint8_t flg;
  uint8_t npoke_before, npoke;   /* pokes [0, npoke_before) come before the round, the rest after */
  struct { uint16_t adr; uint8_t val; } poke[kYmixPokes];
  YmixCmd cmd[kYmixCmds];
  uint8_t blocks[kYmixBlocks][9];
  DspMixOutCmd out;
} YmixRound;

/* The executor. Rounds are numbered from 0 at each start, in order. */
void ymix_x_start(const DspMixVoice v[8], const DspMixBus *bus, uint8_t *aram);
void ymix_x_round(const YmixRound *r);       /* queue it (may wait for room) */
uint32_t ymix_x_done(void);                  /* rounds done since the start */
void ymix_x_wait(uint32_t rounds);           /* until done >= rounds (all of them queued already) */
const int16_t *ymix_x_out(uint32_t round);   /* a done round's samples: left, right, ...; until released */
void ymix_x_release(uint32_t rounds);        /* the outputs of rounds below this are taken */
void ymix_x_stop(DspMixVoice v[8], DspMixBus *bus);   /* every round done: the state back */
void ymix_x_poke(uint16_t adr, uint8_t val);  /* every round done: a byte of sound RAM */

/* For an executor that needs room: the done rounds' outputs into the ring. */
void ymix_reap(void);

uint32_t ymix_x_ticks(void);                 /* a clock for the report (0 where there is none) */
/* Counters (a build's report). */
extern uint32_t g_ymix_rounds, g_ymix_short_rounds, g_ymix_cmds, g_ymix_blocks, g_ymix_starts;
extern uint64_t g_ymix_round_ticks;   /* in the round's making and queueing, all of it */
extern uint32_t g_ymix_untracked_rounds, g_ymix_over, g_ymix_outx_reads, g_ymix_pokes, g_ymix_filler;

#endif
