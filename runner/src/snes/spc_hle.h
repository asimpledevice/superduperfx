/* The sound driver run by an interpreter of its own (SNESRECOMP_SPC_HLE,
 * SPCDRV=1): what spc_int.c, the interpreter, is written against.
 *
 * It does what the driver's SPC700 routines do, on the same sound RAM: the
 * SPC's registers and flags are the variables below, stores go through the
 * S-DSP front end's store path like the SPC's, and the I/O registers
 * through spc_hle_io_read / spc_hle_io_write. The host (spc_hle.inc) runs a
 * pass of the driver's main loop each time it would have found something to
 * do.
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
/* Time in the driver's code:
 * g_spc_hle_left counts down the SPC cycles before the pass has to look at
 * the runtime (a plain store at or past it stops: spc_hle_due), and
 * g_spc_hle_mark is the pass's cycle at which it reaches 0. The cycles the
 * driver's code has taken since the host cleared them: spc_hle_cyc(). */
extern int32_t g_spc_hle_left;
extern uint32_t g_spc_hle_mark;
static inline uint32_t spc_hle_cyc(void) { return g_spc_hle_mark - (uint32_t)g_spc_hle_left; }

/* A plain store at the cycle the pass has reached: the SPC700 makes it in a
 * catch-up only if its instruction starts before the catch-up's end, and
 * after the sample edges before its cycle. The countdown at or below 0:
 * the pass stops here (spc_hle_due takes the countdown and gives back the
 * new one), and the store is made after. */
int32_t spc_hle_due(int32_t left);
uint8_t spc_hle_io_read(unsigned adr);              /* $F0-$FF */
void spc_hle_io_write(unsigned adr, uint8_t val);
/* The interpreter does not go on from here (an instruction that is not one
 * of its own, a transfer): the SPC700 does, at pc (bit 16: the P flag), with
 * the registers as they are. Does not return. */
void spc_hle_lost(unsigned pc_p) __attribute__((noreturn));
/* The pages used straight from sound RAM (the direct pages, the stack, the
 * main loop's wait): the S-DSP must owe them nothing while the interpreter
 * has the driver. g_spc_hle_echo: the echo has begun to write one of them. */
extern uint8_t g_spc_hle_pages[32];
void spci_iter(void);   /* the interpreter, from g_spci_iter to g_spci_wait */
extern uint8_t g_spc_hle_echo;

/* The registers the interpreter's assembly answers itself. */
typedef struct SpciIo {
  int32_t port_min;            /* seen ports read as val while g_spc_hle_left is above this */
  uint8_t val[4], seen[4];     /* the ports $F4-$F7 */
  uint8_t *dsp_adr;            /* $F2 */
  const uint8_t *dsp_regs;     /* $F3, but for ENVX, OUTX and ENDX... */
  const uint8_t *fe;           /* ...while this byte is not 0 */
} SpciIo;
void spc_hle_int_io(SpciIo *io);
int32_t spc_hle_ports_min(void);

/* The driver: where its main loop waits, and how. */
typedef struct SpcHleDriver {
  uint16_t wait;                 /* 0: not known */
  uint8_t timer;                 /* the timer the main loop waits for */
  /* A main loop that polls (the ports, several timers) instead of waiting
   * for one timer: a pass is one turn of it from `wait` round to `wait`. */
  uint8_t poll;
} SpcHleDriver;
/* (Polling loops.) Whether the turn of the loop being run has changed
 * anything: a byte of sound RAM, an I/O register. */
extern uint8_t g_spc_hle_changed;

/* SNESRECOMP_SPC_IO (SPCIO=1): an access to $F2-$F7 brings SPC time up to
 * date only where it can tell (spc_hle.inc, spc_hle_write_free, spc_hle_read_free), and the read
 * an instruction makes of $F2-$F7 before it writes them is left out: it
 * gives nothing back and changes nothing. 0: every access does, the
 * reference. */
#ifndef SNESRECOMP_SPC_IO
#define SNESRECOMP_SPC_IO 0
#endif
#if SNESRECOMP_SPC_IO
#define HLE_IO_LEAN 1
#define HLE_DUMMY_FREE(a) ((unsigned)((a) - 0xf2u) < 6u)
#else
#define HLE_IO_LEAN 0
#define HLE_DUMMY_FREE(a) 0
#endif
#ifdef SPC_HLE_CODE   /* (for spc_int.c only: short names) */
#define A g_spc_hle_regs.a
#define X g_spc_hle_regs.x
#define Y g_spc_hle_regs.y
#define SP g_spc_hle_regs.sp
#define fC g_spc_hle_regs.c
#define fZ g_spc_hle_regs.z
#define fN g_spc_hle_regs.n
#define fV g_spc_hle_regs.v
#define RAM (g_spc_hle_apu->ram)
/* SNESRECOMP_SPC_RUN (SPCRUN=1): a pass does not stop at each sample edge.
 * While the driver's variables are plain memory (g_apu_vars_plain == 1: no
 * voice and no echo can come to one before the next batch is posted), a store
 * to one waits only for the end of the catch-up or the batch, whichever is
 * first; the edges that went by are made at the next access that can tell: any
 * other store (spc_hle_edge), a register. 0: every store waits for the
 * edges before it, the reference. */
#ifndef SNESRECOMP_SPC_RUN
#define SNESRECOMP_SPC_RUN 0
#endif
#if SNESRECOMP_SPC_RUN && !SNESRECOMP_SPC_PLAIN
#error "SNESRECOMP_SPC_RUN needs SNESRECOMP_SPC_PLAIN and the emulated clock"
#endif
#if SNESRECOMP_SPC_RUN
int32_t spc_hle_edge(int32_t left);
int32_t spc_hle_var_store(int32_t left, uint16_t adr, uint8_t val);
#define HLE_STP() do { if (__builtin_expect(g_spc_hle_left <= 0, 0)) g_spc_hle_left = spc_hle_due(g_spc_hle_left); } while (0)
#define HLE_STV() ((void)0)   /* (WMV asks) */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 53   /* (planted error 53: other stores do not wait for the edges either) */
#define HLE_ST() HLE_STP()
#else
#define HLE_ST() (g_spc_hle_left = spc_hle_edge(g_spc_hle_left))
#endif
#else
#define HLE_STP() HLE_ST()
#define HLE_STV() HLE_ST()
#if   defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 25   /* (a store exactly at the mark not looked at) */
#define HLE_ST() do { if (__builtin_expect(g_spc_hle_left < 0, 0)) g_spc_hle_left = spc_hle_due(g_spc_hle_left); } while (0)
#else
#define HLE_ST() do { if (__builtin_expect(g_spc_hle_left <= 0, 0)) g_spc_hle_left = spc_hle_due(g_spc_hle_left); } while (0)
#endif
#endif
#define IOR(a) ({ const uint8_t hle_iv = spc_hle_io_read(a); hle_iv; })
#define IOW(a, v) do { const uint8_t hle_ov = (uint8_t)(v); spc_hle_io_write(a, hle_ov); } while (0)
#define IORD(a) do { if (!HLE_DUMMY_FREE(a)) (void)IOR(a); } while (0)   /* (such a read) */
/* A plain store (the code may be stored to: it is read as it is). */
#define HLE_NOTE(a, v) (g_spc_hle_changed |= (uint8_t)(RAM[a] ^ (v)))
static inline void spc_hle_wmf(uint16_t a, uint8_t v) {
  HLE_NOTE(a, v);
  apu_spcWriteRam(g_spc_hle_apu, a, v);
}
#define WMF(a, v) spc_hle_wmf((uint16_t)(a), (uint8_t)(v))
/* A store to a variable (g_spc_vars): apu.h, SNESRECOMP_SPC_PLAIN. */
#if SNESRECOMP_SPC_PLAIN
static inline void spc_hle_wmv(uint16_t a, uint8_t v) {
  HLE_NOTE(a, v);
  if (__builtin_expect(g_apu_vars_plain != 1, 0)) { apu_varsStore(g_spc_hle_apu, a, v); return; }
#if SNESRECOMP_SPC_PLAIN == 2
  apu_varsCheck(g_spc_hle_apu, a);
#endif
  RAM[a] = v;
}
#if SNESRECOMP_SPC_RUN
#define WMV(a, v) do { const uint8_t hle_vv = (uint8_t)(v); \
    if (__builtin_expect(g_spc_hle_left <= 0 || g_apu_vars_plain != 1 || SNESRECOMP_SPC_PLAIN == 2, 0)) g_spc_hle_left = spc_hle_var_store(g_spc_hle_left, (uint16_t)(a), hle_vv); \
    else { HLE_NOTE(a, hle_vv); RAM[a] = hle_vv; } } while (0)
#else
#define WMV(a, v) spc_hle_wmv((uint16_t)(a), (uint8_t)(v))
#endif
#else
#define WMV(a, v) WMF(a, v)
#endif
static inline uint8_t spc_hle_rdm(uint16_t a) {
  /* (The boot ROM, while $F1 has it mapped: Pitfall reads its last byte
   * through a pointer of $FFFD.) */
  if (__builtin_expect(a >= 0xffc0u, 0)) return apu_cpuRead(g_spc_hle_apu, a);
  return apu_spcReadRam(g_spc_hle_apu, a);
}
#define HLE_IO(a) ((unsigned)((a) - 0xf0u) < 0x10u)
#define RD(e) ({ const uint16_t hle_ra = (uint16_t)(e); uint8_t hle_rv; \
  if (HLE_IO(hle_ra)) { hle_rv = spc_hle_io_read(hle_ra); } else hle_rv = spc_hle_rdm(hle_ra); hle_rv; })
#define PUSH(v) (RAM[0x100 | SP--] = (v))
#define POP() (RAM[0x100 | ++SP])
#define HLE_CYC(n) (g_spc_hle_left -= (int32_t)(n))
#define HLE_LOST(pc) spc_hle_lost(pc)
/* MUL YA. */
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
