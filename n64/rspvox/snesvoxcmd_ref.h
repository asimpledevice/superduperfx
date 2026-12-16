/* The converter's C reference (snesvoxcmd_layout.h): a round's 8 records
 * into the mixer's round (header, voice blocks, output block), byte for
 * byte as rsp_snesvoxcmd.S writes it. The rules are dsp_yellow_mix.c
 * make_round's with a stretch as one command (dsp_mix_command_whole). */
#ifndef SNESVOXCMD_REF_H
#define SNESVOXCMD_REF_H

#include <stdint.h>
#include <string.h>
#include "snesvoxcmd_layout.h"
#include "../rspmix/snesmix_rsp_layout.h"

static inline void svc_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline void svc_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline uint32_t svc_get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* recs: the round's 8 records; rec_rdram: the RDRAM address of the first;
 * info: the CPU's block for the round. Returns the bytes written to out. */
static inline uint32_t snesvoxcmd_ref(const uint8_t *recs, uint32_t rec_rdram, const uint32_t vstate[8],
                                      const uint8_t *info, uint8_t *out) {
  int nv = 0, nblk = 0, noise = 0;
  uint8_t *vp = out + SNESMIX_R_SIZE;
  for (int i = 0; i < 8; i++) {
    const uint8_t *rec = recs + SNESVOX_REC_STRIDE * i;
    if (rec[SNESVOX_R_UNTRACKED] || rec[SNESVOX_R_OVER]) continue;
    const int nseg = rec[SNESVOX_R_NSEG];
    const uint8_t *s0 = rec + SNESVOX_R_SEG;
    if (nseg == 1 && !s0[3] && !s0[2] && !s0[12] && !s0[13] && !s0[14] && !s0[15]) continue;
    int adr = 0;
    for (int k = 0; k < nseg; k++) {
      const uint8_t *s = rec + SNESVOX_R_SEG + SNESVOX_S_SIZE * k;
      const int from = s[0], to = s[1], kon = s[2], nb = s[3];
      const int n = to - from;
      const uint16_t g0 = (uint16_t)(s[12] << 8 | s[13]), g1 = (uint16_t)(s[14] << 8 | s[15]);
      if (n <= 0 && !nb && !kon) { adr += nb; continue; }
      if (nb > SNESVOXCMD_CMD_BLOCKS) break;
      const int silent = !g0 && !g1, mixes = !silent && to > from;
      if (!mixes && !nb && !kon) { adr += nb; continue; }
      if (nv == SNESVOXCMD_MAX_CMDS || nblk + nb > SNESVOXCMD_MAX_BLOCKS) { adr += nb; continue; }
      const uint32_t u0 = svc_get32(s + 4), u1 = svc_get32(s + 8);
      const uint32_t step = n > 0 ? (uint32_t)((((uint64_t)(u1 - u0)) << 4) / (uint32_t)n) : 0;
      const int32_t dg = n > 1 ? (int32_t)(((int64_t)((int)g1 - (int)g0) << 16) / (n - 1)) : 0;
      const uint32_t blk = rec_rdram + SNESVOX_REC_STRIDE * (uint32_t)i + SNESVOX_R_COPY + SNESVOX_COPY_SIZE * (uint32_t)adr;
      svc_put32(vp + SNESMIX_P_STATE, vstate[i]);
      svc_put32(vp + SNESMIX_P_BLK0, blk); svc_put32(vp + SNESMIX_P_BLK1, blk);
      vp[SNESMIX_P_N0] = (uint8_t)nb; vp[SNESMIX_P_N1] = 0;
      vp[SNESMIX_P_FROM] = (uint8_t)from; vp[SNESMIX_P_TO] = (uint8_t)(mixes ? to : from);
      svc_put32(vp + SNESMIX_P_POS, u0 << 4); svc_put32(vp + SNESMIX_P_STEP, step); svc_put32(vp + SNESMIX_P_DG, (uint32_t)dg);
      svc_put16(vp + SNESMIX_P_G0, g0);
      const int echo = (info[SNESVOXCMD_I_ECHO] >> i) & 1, nz = (info[SNESVOXCMD_I_NOISE] >> i) & 1;
      vp[SNESMIX_P_FLAGS] = (uint8_t)((kon ? SNESMIX_F_KEYON : 0) | (echo ? SNESMIX_F_ECHO : 0) | (nz ? SNESMIX_F_NOISE : 0));
      vp[SNESMIX_P_FLAGS + 1] = 0;
      const int32_t vl = (int8_t)info[SNESVOXCMD_I_VOLL + i] * 1024, vr = (int8_t)info[SNESVOXCMD_I_VOLR + i] * 1024;
      svc_put16(vp + SNESMIX_P_VOL + 0, (uint16_t)(vl & 0xffff)); svc_put16(vp + SNESMIX_P_VOL + 2, (uint16_t)(vl >> 16));
      svc_put16(vp + SNESMIX_P_VOL + 4, (uint16_t)(vr & 0xffff)); svc_put16(vp + SNESMIX_P_VOL + 6, (uint16_t)(vr >> 16));
      vp += SNESMIX_PARAMS_SIZE; nv++; nblk += nb;
      if (mixes && nz) noise = 1;
      adr += nb;
    }
  }
  out[SNESMIX_R_VOICES] = (uint8_t)nv; out[SNESMIX_R_NOISE] = (uint8_t)noise;
  out[SNESMIX_R_COUNT] = info[SNESVOXCMD_I_COUNT]; out[3] = info[SNESVOXCMD_I_POKEB];
  memcpy(out + SNESMIX_R_NOISE_ARG, info + SNESVOXCMD_I_NOISEARG, 4);
  memcpy(vp, info + SNESVOXCMD_I_OUT, SNESMIX_OUT_SIZE);
  return (uint32_t)(SNESMIX_R_SIZE + nv * SNESMIX_PARAMS_SIZE + SNESMIX_OUT_SIZE);
}

#endif
