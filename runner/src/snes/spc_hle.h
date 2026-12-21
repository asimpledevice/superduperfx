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
/* Time in the driver's code (cheap turn-taking, part 1: docs/n64/SPC_LIFT_IR.md):
 * g_spc_hle_left counts down the SPC cycles before the pass has to look at
 * the runtime (a plain store at or past it stops: spc_hle_stop_check), and
 * g_spc_hle_mark is the pass's cycle at which it reaches 0. The cycles the
 * driver's code has taken since the host cleared them: spc_hle_cyc(). */
extern int32_t g_spc_hle_left;
extern uint32_t g_spc_hle_mark;
static inline uint32_t spc_hle_cyc(void) { return g_spc_hle_mark - (uint32_t)g_spc_hle_left; }

/* A plain store at the cycle the pass has reached: the SPC700 makes it in a
 * catch-up only if its instruction starts before the catch-up's end, and
 * after the sample edges before its cycle. g_spc_hle_left at or below 0: the
 * pass stops here (spc_hle_stop_check), and the store is made after. (Sound
 * per frame and the atomic passes keep no clock inside a pass: nothing.)
 * Planted error 25: a store exactly at the mark not looked at. */
void spc_hle_stop_check(void);
#if SNESRECOMP_SND_FRAME || SNESRECOMP_SPC_HLE_ATOMIC
#define HLE_ST() ((void)0)
#elif defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 25
#define HLE_ST() do { if (__builtin_expect(g_spc_hle_left < 0, 0)) spc_hle_stop_check(); } while (0)
#else
#define HLE_ST() do { if (__builtin_expect(g_spc_hle_left <= 0, 0)) spc_hle_stop_check(); } while (0)
#endif
uint8_t spc_hle_io_read(unsigned adr);              /* $F0-$FF */
void spc_hle_io_write(unsigned adr, uint8_t val);
void spc_hle_yield(int code) __attribute__((noreturn));   /* leaves the driver's code: 0 its main loop's wait, else a hook */
/* The driver's code cannot go on as C from here (a jump to somewhere the
 * generator did not know, a return to somewhere else than its call, a
 * store into the driver's own code): the SPC700 goes on at pc (bit 16: the
 * P flag) with the registers as they are. Does not return. */
void spc_hle_lost(unsigned pc_p) __attribute__((noreturn));
extern uint16_t g_spc_hle_ret;       /* where the last RET returned to (the address it took off the stack) */
extern uint8_t g_spc_hle_dirty;      /* a store has changed the driver's code */
extern const uint8_t *g_spc_hle_lines;   /* a bit for each 32-byte line of sound RAM that holds driver code */
void spc_hle_code_store(unsigned adr);   /* a store to such a line */

/* One driver, as generated: NAME_boot, NAME_iter, ... and its description. */
typedef struct SpcHleDriver {
  const char *name;
  void (*boot)(void);            /* from the entry to the main loop's wait */
  void (*iter)(void);            /* one pass of the main loop; y = the timer's count */
  void (*after_transfer)(void);  /* what follows the driver's own block transfer, to its return */
  void (*iter_rest)(void);       /* the rest of the pass the transfer was called from */
  const uint16_t (*(*code_runs)(unsigned *n, uint32_t *hash))[2];
  const uint8_t *code_lines;     /* 256 bytes: g_spc_hle_lines */
  uint16_t entry;                /* where the boot upload starts the driver */
  uint16_t wait;                 /* the main loop's timer read: where the C takes over again */
  uint16_t after_pc, rest_pc;    /* after_transfer's and iter_rest's addresses */
  uint8_t timer;                 /* the timer the main loop waits for */
  uint8_t xfer_ptr;              /* the transfer routine's pointer (direct page) */
  uint8_t xfer_control;          /* what it writes to $F1 when it ends */
  /* A main loop that polls (the ports, several timers) instead of waiting
   * for one timer: `iter` is one turn of it from `wait` round to `wait`,
   * and `timers` a bit for each timer counter it reads. */
  uint8_t poll, timers;
} SpcHleDriver;
/* (Polling loops.) Whether the turn of the loop being run has changed
 * anything: a byte of sound RAM, an I/O register. */
extern uint8_t g_spc_hle_changed;
extern uint8_t g_spc_hle_host_transfer;   /* the host does the driver's block transfers (spc_hle.inc) */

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
/* A store: WMF where the generator knows the line holds no code. */
#ifdef SPC_HLE_POLL
#define HLE_NOTE(a, v) (g_spc_hle_changed |= (uint8_t)(RAM[a] ^ (v)))
#else
#define HLE_NOTE(a, v) ((void)0)
#endif
static inline void spc_hle_wmf(uint16_t a, uint8_t v) {
  HLE_NOTE(a, v);
  apu_spcWriteRam(g_spc_hle_apu, a, v);
}
#define WMF(a, v) spc_hle_wmf((uint16_t)(a), (uint8_t)(v))
static inline void spc_hle_wm(uint16_t a, uint8_t v) {
  if (__builtin_expect(g_spc_hle_lines[a >> 8] & (1u << ((a >> 5) & 7)), 0)) spc_hle_code_store(a);
  HLE_NOTE(a, v);
  apu_spcWriteRam(g_spc_hle_apu, a, v);
}
#define WM(a, v) spc_hle_wm((uint16_t)(a), (uint8_t)(v))
static inline uint8_t spc_hle_rd(uint16_t a) {
  if ((unsigned)(a - 0xf0u) < 0x10u) return spc_hle_io_read(a);
  /* (The boot ROM, while $F1 has it mapped: Pitfall reads its last byte
   * through a pointer of $FFFD.) */
  if (__builtin_expect(a >= 0xffc0u, 0)) return apu_cpuRead(g_spc_hle_apu, a);
  return apu_spcReadRam(g_spc_hle_apu, a);
}
static inline void spc_hle_wr(uint16_t a, uint8_t v) {
  if ((unsigned)(a - 0xf0u) < 0x10u) spc_hle_io_write(a, v);
  else { HLE_ST(); spc_hle_wm(a, v); }
}
#define RD(e) spc_hle_rd((uint16_t)(e))
#define WR(e, v) spc_hle_wr((uint16_t)(e), (uint8_t)(v))
/* A store whose instruction reads its destination first (MOV mem,reg and
 * the like): an I/O register is read, then written. */
static inline void spc_hle_wrd(uint16_t a, uint8_t v) {
  if ((unsigned)(a - 0xf0u) < 0x10u) { (void)spc_hle_io_read(a); spc_hle_io_write(a, v); }
  else { HLE_ST(); spc_hle_wm(a, v); }
}
#define WRD(e, v) spc_hle_wrd((uint16_t)(e), (uint8_t)(v))
#define RD16(lo, hi) ((uint16_t)(RAM[lo] | RAM[hi] << 8))
#define RD16w(a) ((uint16_t)(RAM[(uint16_t)(a)] | RAM[(uint16_t)((a) + 1)] << 8))
#define PUSH(v) (RAM[0x100 | SP--] = (v))
#define POP() (RAM[0x100 | ++SP])
#if SNESRECOMP_SND_FRAME
#define HLE_CYC(n) ((void)0)   /* (sound per frame: no clock inside a pass) */
#else
#define HLE_CYC(n) (g_spc_hle_left -= (int32_t)(n))
#endif
#define HLE_YIELD() spc_hle_yield(0)
#define HLE_HOOK(code) spc_hle_yield(code)
#define HLE_LOST(pc) spc_hle_lost(pc)
/* CALL and RET keep the SPC's stack as the SPC700 does, so that the SPC700
 * can go on from anywhere; a routine that returns somewhere else than
 * after its call (it has changed the stack) hands over there. */
#define HLE_CALL(f, ret) \
  do { PUSH((uint8_t)((ret) >> 8)); PUSH((uint8_t)(ret)); f(); \
       if (__builtin_expect(g_spc_hle_ret != (ret), 0)) spc_hle_lost(g_spc_hle_ret); } while (0)
#define HLE_RET() do { g_spc_hle_ret = POP(); g_spc_hle_ret |= (uint16_t)(POP() << 8); return; } while (0)
/* After an instruction that stored where code may be: on from the next
 * instruction on the SPC700 if it changed code. */
#define HLE_CODECHK(pc) do { if (__builtin_expect(g_spc_hle_dirty, 0)) spc_hle_lost(pc); } while (0)
/* MUL YA (tools/n64/spc_hle/spcir.c's output calls it; spc2c.py's has it inline). */
static inline void hle_mul(void) {
  const uint32_t r = (uint32_t)Y * A;
  A = (uint8_t)r; Y = (uint8_t)(r >> 8);
  fZ = fN = Y;
}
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
