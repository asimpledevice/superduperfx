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

#if SNESRECOMP_YELLOW_VOX
/* The voices' executor (SNESRECOMP_YELLOW_VOX): the C model in
 * dsp_yellow_mix.c, or the microcode (n64/rspvox/snesvox_x.c, with
 * YVOX_EXEC_EXTERNAL). A run is up to kYvoxRunRounds rounds, each with its
 * writes (w[widx[q]] to w[widx[q + 1]], their samples from the round's
 * start), in one of kYvoxSlots slots; its rounds are read (round) once it
 * is done, before the slot takes another. state: every run done, the
 * voices (all but the registers, which are the CPU's). */
#include "dsp_voices.h"
enum { kYvoxSlots = 2, kYvoxRunRounds = 16 };
typedef struct {
  uint32_t s0;
  int nr;
  const uint8_t *len;
  const DvWrite *w;
  const uint16_t *widx;
} YvoxRun;
void yvox_x_start(const DvState *st, const uint8_t *aram);
void yvox_x_submit(int slot, const YvoxRun *r);
bool yvox_x_done(int slot);
void yvox_x_wait(int slot);
void yvox_x_round(int slot, int q, DspFeVoiceRound out[8]);
void yvox_x_state(DvState *st);
#ifdef YVOX_EXEC_EXTERNAL
/* The RSP makes the mixer's voice blocks from the records (the converter,
 * n64/rspvox/rsp_snesvoxcmd.S): per round of a run in a slot, its block for
 * the converter (snesvoxcmd_layout.h) and its mixer slot's address; then
 * convert, after the run's voices command. ymix_x_conv_round: the round's
 * output, header fields and stores to its block and slot (the mixer
 * applies the stores itself); conv_end: the mixer to run the rounds since
 * the last (they wait until then). */
#include "snesvoxcmd_layout.h"
uint8_t *yvox_x_info(int slot, int q);
uint32_t *yvox_x_slot(int slot, int q);
void yvox_x_convert(int slot, int nr);
uint32_t ymix_x_conv_round(const YmixRound *r, uint8_t *info);
void ymix_x_conv_close(void);   /* (the rounds' counts and done messages into their blocks: before convert) */
void ymix_x_conv_end(void);
void ymix_x_vstates(uint32_t out[8]);
#endif
/* The runner's side: the S-DSP at the last posted sample, for the earless
 * DSP to wake from (dsp_yellow_mix.c). */
void apu_yellow_vox_dsp_now(struct Dsp *d);
extern uint32_t g_yvox_rounds, g_yvox_short, g_yvox_writes_full, g_yvox_runs, g_yvox_syncs, g_yvox_wakes, g_yvox_shadow_reads;
#endif

uint32_t ymix_x_ticks(void);                 /* a clock for the report (0 where there is none) */
/* Counters (a build's report). */
extern uint32_t g_ymix_rounds, g_ymix_short_rounds, g_ymix_cmds, g_ymix_blocks, g_ymix_starts;
extern uint64_t g_ymix_round_ticks;   /* in the round's making and queueing, all of it */
extern uint32_t g_ymix_untracked_rounds, g_ymix_over, g_ymix_outx_reads, g_ymix_pokes, g_ymix_filler;

#endif
