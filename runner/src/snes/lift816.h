/* lift816: the lifting translator's IR and lifter (docs/n64/LIFTING_TRANSLATOR.md).
 *
 * 65816 machine code is lifted, one region at a time, to a flat array of
 * operations in SSA form: every operation's result is a value named by its
 * index, flags are separate 0/1 values, and the guest's registers exist only
 * as the values recorded at instruction boundaries (snapshots).
 *
 * Stage 1: native mode, straight-line regions (a region ends at the first
 * instruction the lifter does not take, after a branch, or at a width change
 * it cannot follow). No optimizing passes. The semantics are those of
 * interp816.c (the LLE reference), operation for operation: the same data
 * accesses in the same order and the same cycle count. lift816_eval runs the
 * IR on the host; tools/n64/lift/lift_test.c checks it against interp816.
 *
 * Plain C, no N64 dependencies: it is built for the console (the JIT) and for
 * the host (the recomper and the tests). */
#ifndef LIFT816_H
#define LIFT816_H

#include <stdint.h>
#include <stdbool.h>

/* Guest registers as the IR sees them (one value each in a snapshot). */
enum {
  LR_A, LR_X, LR_Y, LR_S, LR_D, LR_DB,
  LR_N, LR_V, LR_MF, LR_XF, LR_DF, LR_I, LR_Z, LR_C,   /* P, one value a bit (0 or 1) */
  LR_COUNT
};

enum {
  LO_NOP,
  LO_CONST,   /* k */
  LO_IN,      /* k = register: its value at the region's entry */
  LO_ADD, LO_SUB, LO_AND, LO_OR, LO_XOR,   /* a, b */
  LO_SHL, LO_SHR,                          /* a, k (constant shift) */
  LO_EQ0,     /* a == 0 */
  LO_NE0,     /* a != 0 */
  LO_GEU,     /* a >= b, unsigned */
  LO_SEL,     /* c ? a : b */
  LO_LD8,     /* a = 24-bit address: a data read */
  LO_ST8,     /* a = address, b = byte: a data write */
  LO_CYC,     /* a: CPU cycles to add */
  LO_SYNC,    /* end of an instruction: k = next pc (16 bits), c = snapshot */
  LO_EXITIF,  /* a: leave the region if nonzero (the instruction is finished); k = target pc, c = snapshot */
  LO_GUARD,   /* a: must be nonzero, else leave before this instruction; k = its pc, c = snapshot */
  LO_END,     /* the region's end: k = next pc, c = snapshot */
  LO_JUMP,    /* a control transfer (kLiftCtl), the instruction finished: a = the
               * 24-bit target (PB:pc), c = snapshot; f = kLiftOpCall/kLiftOpRet */
  LO_COUNT
};

/* LiftOp.f: a data access (LD8, ST8) proved to be plain work RAM: any
 * bank's mirror of the first 8 KB ($00-$3F, $80-$BF) or $7E-$7F. The
 * lifter's own marks (kLiftAssumeDense) are always the bank-0 mirror or
 * $7E/$7F, which the JIT relies on; Tier 1's passes (t1opt) use any. */
enum { kLiftOpWram = 1 };
/* LiftOp.f on LO_JUMP: a call (JSR, JSL: the return address was pushed) or
 * a return (RTS, RTL: the target was pulled); kLiftOpLong with them: JSL, RTL */
enum { kLiftOpCall = 2, kLiftOpRet = 4, kLiftOpLong = 0x40 };
/* LiftOp.f on LD8 and ST8: the two halves of one word access, as
 * interp816's readWord and writeWord (not a read-modify-write's write-back,
 * whose halves go high byte first): kLiftOpWord on the low byte's, and
 * kLiftOpWordHi on the high byte's, the next operation. The bus may take
 * such a pair as one access (interp_bridge.c, bridge_hw_word), which is not
 * the same as two byte accesses for the device registers. */
enum { kLiftOpWord = 0x20, kLiftOpWordHi = 0x80 };

typedef struct {
  uint8_t op;
  uint8_t f;
  uint16_t a, b, c;   /* operand values (indices), or a snapshot index in c */
  uint32_t k;
} LiftOp;

typedef struct {
  uint16_t r[LR_COUNT];   /* the value of each register */
} LiftSnap;

enum { kLiftMaxOps = 4096, kLiftMaxSnaps = 256, kLiftMaxInsns = 128 };

typedef uint8_t (*LiftFetch)(void *ctx, uint32_t adr24);   /* a code byte (no side effects) */

typedef struct {
  LiftOp op[kLiftMaxOps];
  uint32_t n;
  LiftSnap snap[kLiftMaxSnaps];
  uint32_t nsnap;
  uint32_t ninsn;          /* instructions lifted */
  uint32_t pc0;            /* the region's first instruction (24 bits) */
  uint32_t insn_pc[kLiftMaxInsns];   /* each instruction's pc24, and its length in bits 24-27 */
  /* lifting state */
  uint16_t cur[LR_COUNT];
  uint8_t pb;
  uint32_t pc;             /* the next instruction (16 bits) */
  bool overflow;
  /* The value N and Z were last set from (0: set some other way, or not
   * set), and its width: what the JIT's lazy N/Z register is made from. */
  uint16_t nzv;
  bool nzbyte;
  uint32_t assume;         /* kLiftAssume* */
  uint16_t db_in;          /* DB's value at the entry (kLiftAssumeDense holds while DB is it) */
  bool wram;               /* the instruction's data accesses are plain WRAM (kLiftOpWram) */
} LiftRegion;

/* What the lifter may take as known at the region's entry (lift816_region_at). */
enum { kLiftAssumeBinary = 1,     /* D (decimal) is 0: no guard before ADC/SBC */
       /* The JIT's dense context: the direct page register is 0 and the data
        * bank shows WRAM's first 8 KB ($00-$3F, $80-$BF or $7E). Data
        * accesses proved to be plain WRAM while those hold are marked
        * kLiftOpWram, the first 8 KB at their bank-0 address. */
       kLiftAssumeDense = 2,
       /* Not an assumption: also lift control transfers (JSR, JSL, RTS, RTL,
        * JMP, JML, BRA, BRL and the indirect jumps) as LO_JUMP, which ends
        * the region. The recomper's Tier 1 uses it; the JIT does not. */
       kLiftCtl = 4 };

/* Lift from pc24 for the given widths (native mode, E = 0). Returns the number
 * of instructions lifted (0: the first is not taken). maxinsns bounds it. */
uint32_t lift816_region(LiftRegion *r, uint32_t pc24, bool mf, bool xf,
                        LiftFetch fetch, void *ctx, uint32_t maxinsns);
/* The same with assumptions (kLiftAssume*). */
uint32_t lift816_region_at(LiftRegion *r, uint32_t pc24, bool mf, bool xf,
                           LiftFetch fetch, void *ctx, uint32_t maxinsns, uint32_t assume);

/* Operand bytes after the opcode, for the given widths. */
int lift816_oplen(uint8_t op, bool mf, bool xf);

/* Host evaluator. */
typedef struct {
  uint16_t a, x, y, s, d;
  uint8_t db, pb;
  bool n, v, mf, xf, df, i, z, c;
  uint16_t pc;
} LiftCpu;

typedef uint8_t (*LiftRead)(void *ctx, uint32_t adr);
typedef void (*LiftWrite)(void *ctx, uint32_t adr, uint8_t v);

/* (lift816_eval writes pb only at a LO_JUMP) */
typedef struct {
  uint32_t insns;     /* instructions finished */
  uint32_t cycles;    /* CPU cycles, as interp816_runOpcode returns them, summed */
  int how;            /* 0 end, 1 a taken exit, 2 a failed guard */
  uint32_t wram_bad;  /* accesses marked kLiftOpWram whose address is not WRAM (a lifter error) */
  uint32_t at;        /* the op it left at */
} LiftEvalResult;

LiftEvalResult lift816_eval(const LiftRegion *r, LiftCpu *cpu, LiftRead rd, LiftWrite wr, void *ctx);

/* Debug: print the IR. */
void lift816_dump(const LiftRegion *r, void (*out)(const char *line, void *ctx), void *ctx);

/* SNESRECOMP_PLANT-style deliberate errors for the host test (never in a real
 * build): 0 none, 1 ADC's carry from bit 7 in 16-bit mode, 2 STA 16-bit
 * written high byte first, 3 a page crossing's extra cycle dropped, 4 an
 * absolute access marked WRAM up to $20FF (kLiftAssumeDense), 5 RTS returns
 * to the pulled address without the +1 (kLiftCtl). */
extern int g_lift816_plant;

#endif
