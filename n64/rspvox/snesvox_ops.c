/* Register writes as the voices microcode's operations (snesvox_ops.h). */
#include <stddef.h>
#include "snesvox_ops.h"

static const uint16_t kRV[32] = {0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
                                 64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1};

static int put(SnesVoxOp *ops, int *n, uint8_t s, int byte, unsigned off, unsigned and_, unsigned or_) {
  if (*n == SNESVOX_MAX_OPS) return -1;
  SnesVoxOp *o = &ops[(*n)++];
  if (byte) {   /* (as a half: the microcode's state is big-endian) */
    if (off & 1) { off -= 1; and_ = 0xff00u | (and_ & 0xffu); or_ &= 0xffu; }
    else { and_ = (and_ & 0xffu) << 8 | 0xffu; or_ = (or_ & 0xffu) << 8; }
  }
  o->s = s; o->byte = 0; o->off = (uint16_t)off; o->and_ = (uint16_t)and_; o->or_ = (uint16_t)or_;
  return 0;
}

int snesvox_ops(const DvWrite *w, int nw, SnesVoxOp ops[8][SNESVOX_MAX_OPS], int n[8]) {
  for (int i = 0; i < 8; i++) n[i] = 0;
  int bad = 0;
  for (int k = 0; k < nw; k++) {
    const uint8_t s = w[k].s, adr = w[k].reg, val = w[k].val;
    if (adr >= 0x80) continue;
    const int c = adr >> 4;
    const unsigned v = (unsigned)SNESVOX_V_SIZE * (unsigned)c;   /* the voice's own fields */
    SnesVoxOp *o = ops[c];
    int *nc = &n[c];
    switch (adr & 0xf) {
      case 2: bad |= put(o, nc, s, 0, v + SNESVOX_V_PITCH, 0x3f00, val); break;
      case 3: bad |= put(o, nc, s, 0, v + SNESVOX_V_PITCH, 0x00ff, (val & 0x3fu) << 8); break;
      case 4: bad |= put(o, nc, s, 1, v + SNESVOX_V_SRCN, 0, val); break;
      case 5:
        bad |= put(o, nc, s, 0, v + SNESVOX_V_RATES + 0, 0, kRV[(val & 0xf) * 2 + 1]);
        bad |= put(o, nc, s, 0, v + SNESVOX_V_RATES + 2, 0, kRV[((val & 0x70) >> 4) * 2 + 16]);
        bad |= put(o, nc, s, 1, v + SNESVOX_V_FLAGS, 0xff & ~SNESVOX_VF_USEGAIN, (val & 0x80) ? 0 : SNESVOX_VF_USEGAIN);
        break;
      case 6:
        bad |= put(o, nc, s, 0, v + SNESVOX_V_RATES + 4, 0, kRV[val & 0x1f]);
        bad |= put(o, nc, s, 0, v + SNESVOX_V_SUSTAIN, 0, (((val & 0xe0u) >> 5) + 1) * 0x100);
        break;
      case 7:
        bad |= put(o, nc, s, 1, v + SNESVOX_V_FLAGS, 0xff & ~SNESVOX_VF_DIRECT, (val & 0x80) ? 0 : SNESVOX_VF_DIRECT);
        if (val & 0x80) {
          bad |= put(o, nc, s, 1, v + SNESVOX_V_GAINMODE, 0, (val & 0x60u) >> 5);
          bad |= put(o, nc, s, 0, v + SNESVOX_V_RATES + 6, 0, kRV[val & 0x1f]);
        } else {
          bad |= put(o, nc, s, 0, v + SNESVOX_V_GAINVAL, 0, (val & 0x7fu) * 16);
        }
        break;
      default: break;
    }
    for (int i = 0; i < 8; i++) {
      const unsigned vi = (unsigned)SNESVOX_V_SIZE * (unsigned)i, bit = (val >> i) & 1u;
      switch (adr) {
        case 0x4c: bad |= put(ops[i], &n[i], s, 1, vi + SNESVOX_V_FLAGS, 0xff & ~SNESVOX_VF_KEYON, bit ? SNESVOX_VF_KEYON : 0); break;
        case 0x5c: bad |= put(ops[i], &n[i], s, 1, vi + SNESVOX_V_FLAGS, 0xff & ~SNESVOX_VF_KEYOFF, bit ? SNESVOX_VF_KEYOFF : 0); break;
        case 0x7c: bad |= put(ops[i], &n[i], s, 1, SNESVOX_G_ENDX, 0xff & ~(1u << i), 0); break;   /* (each voice its own bit) */
        case 0x2d: if (i > 0 && bit) bad |= put(ops[i], &n[i], s, 1, vi + SNESVOX_V_FLAGS, 0xff, SNESVOX_VF_PMOD); break;
        case 0x5d: bad |= put(ops[i], &n[i], s, 0, SNESVOX_G_LDIR, 0, (unsigned)val << 8); break;
        case 0x6c: bad |= put(ops[i], &n[i], s, 1, SNESVOX_G_LRESET, 0, val >> 7); break;
        default: break;
      }
    }
  }
  return bad ? -1 : 0;
}
