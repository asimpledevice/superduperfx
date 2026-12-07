/* A sound driver run as C (SNESRECOMP_SPC_HLE): what the code that
 * tools/n64/spc_hle/spc2c.py writes from a driver is compiled against.
 *
 * The generated routines do what the driver's SPC700 routines do, on the
 * same sound RAM: the SPC's registers and flags are the variables below,
 * stores go through the S-DSP front end's store path like the SPC's, and
 * the I/O registers through spc_hle_io_read / spc_hle_io_write. What is
 * gone is the SPC700 itself: no instruction decoding, no cycle counts. The
 * host (spc_hle.c, or tools/n64/spc_hle/harness.c) calls a driver's `iter`
 * once for each time its main loop would have found its timer counted.
 */
#ifndef SNES_SPC_HLE_H
#define SNES_SPC_HLE_H
#include <stdint.h>
#include <stdbool.h>
#include "apu.h"
#include "spc.h"
#include "apu_dsp_watch.h"

typedef struct SpcHleRegs {
  uint8_t a, x, y, sp;
  uint8_t c, z, n, v;        /* z: zero when Z is set; n: bit 7 is N */
} SpcHleRegs;
extern SpcHleRegs g_spc_hle_regs;
extern Apu *g_spc_hle_apu;
extern uint32_t g_spc_hle_cyc;   /* the SPC cycles the driver's code has taken since the host cleared it */

uint8_t spc_hle_io_read(unsigned adr);              /* $F0-$FF */
void spc_hle_io_write(unsigned adr, uint8_t val);
void spc_hle_yield(int code) __attribute__((noreturn));   /* leaves the driver's code: 0 its main loop's wait, else a hook */
void spc_hle_lost(unsigned pc);                     /* a jump the generator did not know */

/* One driver, as generated: NAME_boot, NAME_iter, ... and its description. */
typedef struct SpcHleDriver {
  const char *name;
  void (*boot)(void);            /* from the entry to the main loop's wait */
  void (*iter)(void);            /* one pass of the main loop; y = the timer's count */
  void (*after_transfer)(void);  /* what follows the driver's own block transfer, to its return */
  void (*iter_rest)(void);       /* the rest of the pass the transfer was called from */
  const uint16_t (*(*code_runs)(unsigned *n, uint32_t *hash))[2];
  uint16_t entry;                /* where the boot upload starts the driver */
  uint8_t timer;                 /* the timer the main loop waits for */
  uint8_t xfer_ptr;              /* the transfer routine's pointer (direct page) */
  uint8_t xfer_control;          /* what it writes to $F1 when it ends */
} SpcHleDriver;

#ifdef SPC_HLE_GENERATED
#define A g_spc_hle_regs.a
#define X g_spc_hle_regs.x
#define Y g_spc_hle_regs.y
#define SP g_spc_hle_regs.sp
#define fC g_spc_hle_regs.c
#define fZ g_spc_hle_regs.z
#define fN g_spc_hle_regs.n
#define fV g_spc_hle_regs.v
#define RAM (g_spc_hle_apu->ram)
#define IOR(a) spc_hle_io_read(a)
#define IOW(a, v) spc_hle_io_write(a, (uint8_t)(v))
#define WM(a, v) apu_spcWriteRam(g_spc_hle_apu, (uint16_t)(a), (uint8_t)(v))
static inline uint8_t spc_hle_rd(uint16_t a) {
  if ((unsigned)(a - 0xf0u) < 0x10u) return spc_hle_io_read(a);
  return apu_spcReadRam(g_spc_hle_apu, a);
}
static inline void spc_hle_wr(uint16_t a, uint8_t v) {
  if ((unsigned)(a - 0xf0u) < 0x10u) spc_hle_io_write(a, v);
  else apu_spcWriteRam(g_spc_hle_apu, a, v);
}
#define RD(e) spc_hle_rd((uint16_t)(e))
#define WR(e, v) spc_hle_wr((uint16_t)(e), (uint8_t)(v))
#define RD16(lo, hi) ((uint16_t)(RAM[lo] | RAM[hi] << 8))
#define RD16w(a) ((uint16_t)(RAM[(uint16_t)(a)] | RAM[(uint16_t)((a) + 1)] << 8))
#define PUSH(v) (RAM[0x100 | SP--] = (v))
#define POP() (RAM[0x100 | ++SP])
#define HLE_CYC(n) (g_spc_hle_cyc += (n))
#define HLE_YIELD() spc_hle_yield(0)
#define HLE_HOOK(code) spc_hle_yield(code)
#define HLE_LOST(pc) spc_hle_lost(pc)
/* DIV YA,X as runner/src/snes/spc.c has it. */
static inline void hle_div(void) {
  const uint16_t value = (uint16_t)(A | Y << 8);
  int result = 0xffff, mod = A;
  if (X != 0) { result = value / X; mod = value % X; }
  fV = result > 0xff;
  A = (uint8_t)result;
  Y = (uint8_t)mod;
  fZ = fN = A;
}
#endif
#endif
