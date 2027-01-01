#ifndef APU_PAIR_H
#define APU_PAIR_H
/* Both CPUs in one small loop, while the 65816 hands bytes to the SPC700
 * (apu_pair.inc; docs/n64/CODE_SIZE.md, "Sound uploads"). */
#include <stdint.h>
#include <stdbool.h>
typedef struct ApuPair {
  /* The 65816: as cpu_regs.h has the registers. In and out. */
  uint32_t pc;                 /* bank and address */
  uint32_t a, x, y, nz, c, v;
  uint32_t d, db, mx;          /* mx: 2 M, 1 X; D clear (binary), native mode */
  /* Time, in master clocks since the origin of guest time. In and out. */
  uint32_t t;                  /* now, every refresh pause owed paid */
  uint32_t phase;              /* the work since the last pause */
  /* In. */
  uint32_t event;              /* when the 65816's loop has to look up, in t's unit */
  uint64_t target0;            /* the SPC's clock (Apu.portClock) for guest time 0 of that origin */
  const uint8_t *const *page;  /* the plain memory the 65816 reads, by 8 KB; NULL: not plain */
  uint8_t *wram;
  const uint8_t *cycles;       /* cyclesPerOpcode */
  uint32_t fast;               /* clocks an access to ROM in the upper banks takes: 6 or 8 */
  /* Out. */
  uint32_t last;               /* the last instruction's address */
  uint32_t n;                  /* 65816 instructions run (0: nothing done) */
  uint32_t reads, writes;      /* port reads; bytes written to ports and to RAM */
  uint32_t read_t, unread;     /* the last port read: when; the work since, without pauses */
  uint32_t write_t;            /* the last port write: when; ~0: none */
  uint32_t bus, bus_adr;       /* the last port access: the open bus after it, its address */
  uint8_t seen;                /* the ports read */
} ApuPair;
struct Apu;
bool apu_pairReady(const struct Apu *apu);   /* the SPC700 itself runs, and nothing is queued for it */
void apu_pairRun(struct Apu *apu, ApuPair *p);
#endif
