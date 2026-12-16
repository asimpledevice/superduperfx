/* The voices microcode's state, parameters and records as C (big-endian,
 * as on the N64), and the state to and from the voices model's
 * (dsp_voices.h). Shared by the test ROM and the executor. */
#ifndef SNESVOX_STATE_H
#define SNESVOX_STATE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "dsp_voices.h"
#include "snesvox_rsp_layout.h"

typedef struct {
  uint16_t pitch, counter, offset, gain, rate_counter, sustain, gain_value, rates[4];
  uint8_t srcn, prev_flags, state, gain_mode, flags, pad[5];
} VVoice;
_Static_assert(sizeof(VVoice) == SNESVOX_V_SIZE && offsetof(VVoice, flags) == SNESVOX_V_FLAGS, "voice layout");
typedef struct {
  VVoice v[8];
  uint16_t dir; uint8_t endx, reset, odd, kon_next, pad[10];
} VState;
_Static_assert(sizeof(VState) == SNESVOX_STATE_SIZE && offsetof(VState, kon_next) == SNESVOX_G_KONNEXT, "state layout");
typedef struct {
  uint32_t state, aram, led, lhead, done, lmask, newest, ops, ridx, out, s0;
  uint16_t nrounds, lastn;
} VParams;
_Static_assert(sizeof(VParams) == SNESVOX_PARAMS_SIZE && offsetof(VParams, done) == SNESVOX_P_DONE, "params layout");
/* A record's stretch (SNESVOX_R_SEG + SNESVOX_S_SIZE * k). */
typedef struct { uint8_t from, to, key_on, nblocks; uint32_t u0, u_end; uint16_t g0, g1; } VSeg;
_Static_assert(sizeof(VSeg) == SNESVOX_S_SIZE, "stretch layout");

static inline void snesvox_pack(const DvState *st, VState *s) {
  memset(s, 0, sizeof *s);
  for (int i = 0; i < 8; i++) {
    const DvVoice *v = &st->v[i];
    VVoice *o = &s->v[i];
    o->pitch = v->pitch; o->counter = v->counter; o->offset = v->offset; o->gain = v->gain;
    o->rate_counter = v->rate_counter; o->sustain = v->sustain; o->gain_value = v->gain_value;
    for (int k = 0; k < 4; k++) o->rates[k] = v->rates[k];
    o->srcn = v->srcn; o->prev_flags = v->prev_flags; o->state = v->state; o->gain_mode = v->gain_mode;
    o->flags = (uint8_t)((v->key_on ? SNESVOX_VF_KEYON : 0) | (v->key_off ? SNESVOX_VF_KEYOFF : 0) |
                         (v->use_gain ? SNESVOX_VF_USEGAIN : 0) | (v->direct_gain ? SNESVOX_VF_DIRECT : 0) |
                         (v->pmod ? SNESVOX_VF_PMOD : 0));
  }
  s->dir = st->dir; s->endx = st->endx; s->reset = st->reset; s->odd = st->odd; s->kon_next = st->kon_next;
}
/* (The registers, st->reg, are not the microcode's: left as they are.) */
static inline void snesvox_unpack(const VState *s, DvState *st) {
  for (int i = 0; i < 8; i++) {
    const VVoice *o = &s->v[i];
    DvVoice *v = &st->v[i];
    v->pitch = o->pitch; v->counter = o->counter; v->offset = o->offset; v->gain = o->gain;
    v->rate_counter = o->rate_counter; v->sustain = o->sustain; v->gain_value = o->gain_value;
    for (int k = 0; k < 4; k++) v->rates[k] = o->rates[k];
    v->srcn = o->srcn; v->prev_flags = o->prev_flags; v->state = o->state; v->gain_mode = o->gain_mode;
    v->key_on = (o->flags & SNESVOX_VF_KEYON) != 0; v->key_off = (o->flags & SNESVOX_VF_KEYOFF) != 0;
    v->use_gain = (o->flags & SNESVOX_VF_USEGAIN) != 0; v->direct_gain = (o->flags & SNESVOX_VF_DIRECT) != 0;
    v->pmod = (o->flags & SNESVOX_VF_PMOD) != 0;
  }
  st->dir = s->dir; st->endx = s->endx; st->reset = s->reset != 0; st->odd = s->odd; st->kon_next = s->kon_next;
}
/* A voice-round's record (at `rec`) as the voices model describes it; its
 * vol, noise and echo are the caller's. Every block's bytes are in the
 * record (copies in the order of its addresses). */
static inline void snesvox_record(const uint8_t *rec, DspFeVoiceRound *out) {
  out->nseg = rec[SNESVOX_R_NSEG]; out->over = rec[SNESVOX_R_OVER] != 0; out->untracked = rec[SNESVOX_R_UNTRACKED] != 0;
  const int ncopy = rec[SNESVOX_R_NCOPY];
  int adr = 0;
  for (int k = 0; k < out->nseg && k < kDspFeRoundSegs; k++) {
    VSeg b;
    memcpy(&b, rec + SNESVOX_R_SEG + SNESVOX_S_SIZE * k, sizeof b);
    DspFeSeg *g = &out->seg[k];
    g->from = b.from; g->to = b.to; g->key_on = b.key_on != 0; g->nblocks = b.nblocks; g->wraps = 0;
    g->u0 = b.u0; g->u_end = b.u_end; g->g0 = b.g0; g->g1 = b.g1;
    for (int q = 0; q < b.nblocks && q < kDspFeRoundBlocks; q++, adr++) {
      g->blocks[q] = (uint16_t)(rec[SNESVOX_R_ADR + 2 * adr] << 8 | rec[SNESVOX_R_ADR + 2 * adr + 1]);
      const uint8_t *c = rec + SNESVOX_R_COPY + SNESVOX_COPY_SIZE * adr;
      if (adr < ncopy && c[0] == adr) memcpy(g->data[q], c + 1, 9);
      else out->over = true;   /* (not kept: the round is not described) */
    }
  }
}

#endif
