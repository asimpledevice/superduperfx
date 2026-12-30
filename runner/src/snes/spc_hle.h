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
 * the runtime (a plain store at or past it stops: spc_hle_due), and
 * g_spc_hle_mark is the pass's cycle at which it reaches 0. The cycles the
 * driver's code has taken since the host cleared them: spc_hle_cyc(). In the
 * generated code the countdown is a local (hle_left, below), written here
 * only around calls. */
extern int32_t g_spc_hle_left;
extern uint32_t g_spc_hle_mark;
static inline uint32_t spc_hle_cyc(void) { return g_spc_hle_mark - (uint32_t)g_spc_hle_left; }

/* A plain store at the cycle the pass has reached: the SPC700 makes it in a
 * catch-up only if its instruction starts before the catch-up's end, and
 * after the sample edges before its cycle. The countdown at or below 0:
 * the pass stops here (spc_hle_due takes the countdown and gives back the
 * new one), and the store is made after. (Sound per frame and the atomic
 * passes keep no clock inside a pass: nothing.) */
int32_t spc_hle_due(int32_t left);
uint8_t spc_hle_io_read(unsigned adr);              /* $F0-$FF */
void spc_hle_io_write(unsigned adr, uint8_t val);
void spc_hle_yield(int code) __attribute__((noreturn));   /* leaves the driver's code: 0 its main loop's wait, else a hook */
/* The driver's code cannot go on as C from here (a jump to somewhere the
 * generator did not know, a return to somewhere else than its call, a
 * store into the driver's own code): the SPC700 goes on at pc (bit 16: the
 * P flag) with the registers as they are. Does not return. */
void spc_hle_lost(unsigned pc_p) __attribute__((noreturn));
extern uint16_t g_spc_hle_ret;       /* where the last RET returned to (the address it took off the stack) */
/* The pages the C uses straight from sound RAM (spcir lists them): the S-DSP
 * must owe them nothing while it has the driver. g_spc_hle_echo: the echo
 * has begun to write one of them. */
#ifndef SNESRECOMP_SPC_INT
#define SNESRECOMP_SPC_INT 0
#endif
#if SNESRECOMP_SPC_INT
extern uint8_t g_spc_hle_pages[32];
void spci_iter(void);   /* the interpreter, from g_spci_iter to g_spci_wait */
#else
extern const uint8_t g_spc_hle_pages[32];
#endif
extern uint8_t g_spc_hle_echo;
extern uint8_t g_spc_hle_dirty;      /* a store has changed the driver's code */
extern const uint8_t *g_spc_hle_lines;   /* a bit for each 32-byte line of sound RAM that holds driver code */
void spc_hle_code_store(unsigned adr);   /* a store to such a line */

/* SPCINT=1 (spc_int.c): the registers its assembly answers itself. */
typedef struct SpciIo {
  int32_t port_min;            /* seen ports read as val while g_spc_hle_left is above this */
  uint8_t val[4], seen[4];     /* the ports $F4-$F7 */
  uint8_t *dsp_adr;            /* $F2 */
  const uint8_t *dsp_regs;     /* $F3, but for ENVX, OUTX and ENDX... */
  const uint8_t *fe;           /* ...while this byte is not 0 */
} SpciIo;
void spc_hle_int_io(SpciIo *io);
int32_t spc_hle_ports_min(void);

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

/* SNESRECOMP_SPC_IO (SPCIO=1): an access to $F2-$F7 brings SPC time up to
 * date only where it can tell (spc_hle.inc, spc_hle_write_free, spc_hle_read_free), and the read
 * an instruction makes of $F2-$F7 before it writes them is left out: it
 * gives nothing back and changes nothing. 0: every access does, the
 * reference. */
#ifndef SNESRECOMP_SPC_IO
#define SNESRECOMP_SPC_IO 0
#endif
#if SNESRECOMP_SPC_IO && !SNESRECOMP_SND_FRAME && !SNESRECOMP_SPC_HLE_ATOMIC
#define HLE_IO_LEAN 1
#define HLE_DUMMY_FREE(a) ((unsigned)((a) - 0xf2u) < 6u)
#else
#define HLE_IO_LEAN 0
#define HLE_DUMMY_FREE(a) 0
#endif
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
/* The countdown in the driver's code (part 1): a local of each generated
 * routine, hle_left, so that stores through RAM do not make the compiler
 * load and store it again; g_spc_hle_left holds it across every call that
 * can look at the clock or call other generated code (HLE_PUT before,
 * HLE_GET after). spc2c.py's own output (SPC_HLE_GLOBAL_CLOCK) keeps the
 * global. */
#ifndef SPC_HLE_GLOBAL_CLOCK
#define HLE_ENTER() int32_t hle_left __attribute__((unused)) = g_spc_hle_left
#define HLE_PUT() ((void)(g_spc_hle_left = hle_left))
#define HLE_GET() ((void)(hle_left = g_spc_hle_left))
#else
#define HLE_ENTER() ((void)0)
#define hle_left g_spc_hle_left
#define HLE_PUT() ((void)0)
#define HLE_GET() ((void)0)
#endif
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
#if SNESRECOMP_SPC_RUN && (!SNESRECOMP_SPC_PLAIN || SNESRECOMP_SND_FRAME || SNESRECOMP_SPC_HLE_ATOMIC)
#error "SNESRECOMP_SPC_RUN needs SNESRECOMP_SPC_PLAIN and the emulated clock"
#endif
#if SNESRECOMP_SPC_RUN
int32_t spc_hle_edge(int32_t left);
int32_t spc_hle_var_store(int32_t left, uint16_t adr, uint8_t val);
#define HLE_STP() do { if (__builtin_expect(hle_left <= 0, 0)) hle_left = spc_hle_due(hle_left); } while (0)
#define HLE_STV() ((void)0)   /* (WMV asks) */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 53   /* (planted error 53: other stores do not wait for the edges either) */
#define HLE_ST() HLE_STP()
#else
#define HLE_ST() (hle_left = spc_hle_edge(hle_left))
#endif
#else
#define HLE_STP() HLE_ST()
#define HLE_STV() HLE_ST()
#if SNESRECOMP_SND_FRAME || SNESRECOMP_SPC_HLE_ATOMIC
#define HLE_ST() ((void)0)
#elif defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 25   /* (a store exactly at the mark not looked at) */
#define HLE_ST() do { if (__builtin_expect(hle_left < 0, 0)) hle_left = spc_hle_due(hle_left); } while (0)
#else
#define HLE_ST() do { if (__builtin_expect(hle_left <= 0, 0)) hle_left = spc_hle_due(hle_left); } while (0)
#endif
#endif
#define IOR(a) ({ HLE_PUT(); const uint8_t hle_iv = spc_hle_io_read(a); HLE_GET(); hle_iv; })
#define IOW(a, v) do { const uint8_t hle_ov = (uint8_t)(v); HLE_PUT(); spc_hle_io_write(a, hle_ov); HLE_GET(); } while (0)
#define IORD(a) do { if (!HLE_DUMMY_FREE(a)) (void)IOR(a); } while (0)   /* (such a read) */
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
/* A store to a variable (g_spc_vars, which spcir lists): apu.h, SNESRECOMP_SPC_PLAIN. */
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
/* (Both questions in one place out of line: the driver has hundreds of these.) */
#define WMV(a, v) do { const uint8_t hle_vv = (uint8_t)(v); \
    if (__builtin_expect(hle_left <= 0 || g_apu_vars_plain != 1 || SNESRECOMP_SPC_PLAIN == 2, 0)) hle_left = spc_hle_var_store(hle_left, (uint16_t)(a), hle_vv); \
    else { HLE_NOTE(a, hle_vv); RAM[a] = hle_vv; } } while (0)
#else
#define WMV(a, v) spc_hle_wmv((uint16_t)(a), (uint8_t)(v))
#endif
#else
#define WMV(a, v) WMF(a, v)
#endif
static inline void spc_hle_wm(uint16_t a, uint8_t v) {
  if (__builtin_expect(g_spc_hle_lines[a >> 8] & (1u << ((a >> 5) & 7)), 0)) spc_hle_code_store(a);
  HLE_NOTE(a, v);
  apu_spcWriteRam(g_spc_hle_apu, a, v);
}
#define WM(a, v) spc_hle_wm((uint16_t)(a), (uint8_t)(v))
static inline uint8_t spc_hle_rdm(uint16_t a) {
  /* (The boot ROM, while $F1 has it mapped: Pitfall reads its last byte
   * through a pointer of $FFFD.) */
  if (__builtin_expect(a >= 0xffc0u, 0)) return apu_cpuRead(g_spc_hle_apu, a);
  return apu_spcReadRam(g_spc_hle_apu, a);
}
#define HLE_IO(a) ((unsigned)((a) - 0xf0u) < 0x10u)
#define RD(e) ({ const uint16_t hle_ra = (uint16_t)(e); uint8_t hle_rv; \
  if (HLE_IO(hle_ra)) { HLE_PUT(); hle_rv = spc_hle_io_read(hle_ra); HLE_GET(); } else hle_rv = spc_hle_rdm(hle_ra); hle_rv; })
#define WR(e, v) do { const uint16_t hle_wa = (uint16_t)(e); const uint8_t hle_wv = (uint8_t)(v); \
  if (HLE_IO(hle_wa)) { HLE_PUT(); spc_hle_io_write(hle_wa, hle_wv); HLE_GET(); } \
  else { HLE_ST(); spc_hle_wm(hle_wa, hle_wv); } } while (0)
/* A store whose instruction reads its destination first (MOV mem,reg and
 * the like): an I/O register is read, then written. */
#define WRD(e, v) do { const uint16_t hle_wa = (uint16_t)(e); const uint8_t hle_wv = (uint8_t)(v); \
  if (HLE_IO(hle_wa)) { HLE_PUT(); if (!HLE_DUMMY_FREE(hle_wa)) (void)spc_hle_io_read(hle_wa); spc_hle_io_write(hle_wa, hle_wv); HLE_GET(); } \
  else { HLE_ST(); spc_hle_wm(hle_wa, hle_wv); } } while (0)
#define RD16(lo, hi) ((uint16_t)(RAM[lo] | RAM[hi] << 8))
#define RD16w(a) ((uint16_t)(RAM[(uint16_t)(a)] | RAM[(uint16_t)((a) + 1)] << 8))
#define PUSH(v) (RAM[0x100 | SP--] = (v))
#define POP() (RAM[0x100 | ++SP])
#if SNESRECOMP_SND_FRAME
#define HLE_CYC(n) ((void)0)   /* (sound per frame: no clock inside a pass) */
#else
#define HLE_CYC(n) (hle_left -= (int32_t)(n))
#endif
#define HLE_YIELD() (HLE_PUT(), spc_hle_yield(0))
#define HLE_HOOK(code) (HLE_PUT(), spc_hle_yield(code))
#define HLE_LOST(pc) (HLE_PUT(), spc_hle_lost(pc))
/* CALL and RET keep the SPC's stack as the SPC700 does, so that the SPC700
 * can go on from anywhere; a routine that returns somewhere else than
 * after its call (it has changed the stack) hands over there. */
#define HLE_CALL(f, ret) \
  do { PUSH((uint8_t)((ret) >> 8)); PUSH((uint8_t)(ret)); HLE_PUT(); f(); HLE_GET(); \
       if (__builtin_expect(g_spc_hle_ret != (ret), 0)) HLE_LOST(g_spc_hle_ret); } while (0)
#define HLE_RET() do { g_spc_hle_ret = POP(); g_spc_hle_ret |= (uint16_t)(POP() << 8); HLE_PUT(); return; } while (0)
/* After an instruction that stored where code may be: on from the next
 * instruction on the SPC700 if it changed code. */
#define HLE_CODECHK(pc) do { if (__builtin_expect(g_spc_hle_dirty, 0)) HLE_LOST(pc); } while (0)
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
