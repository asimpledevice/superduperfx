/* liftspc: SPC700 code (a game's sound driver) lifted to Tier 1's IR
 * (runner/src/snes/lift816.h: LiftOp, LiftSnap, LiftRegion), so that Tier
 * 1's passes (tools/n64/t1/t1opt.c) run on it: docs/n64/SPC_LIFT_IR.md.
 * Host tool code; spcir.c is its user.
 *
 * What an instruction does is what tools/n64/spc_hle/spc2c.py writes for
 * it (the reference for both is runner/src/snes/spc.c): the same accesses
 * in the same order, the same instructions taken and left to the SPC700.
 *
 * Registers: A, X, Y, SP one byte value each; N, V, Z, C one 0/1 value
 * each. The P flag (direct page) is not a value: it is known at every
 * instruction, and part of its key (pc | P << 16). H is not kept (nothing
 * taken reads it). */
#ifndef LIFTSPC_H
#define LIFTSPC_H
#include "lift816.h"

enum { SR_A = LR_A, SR_X = LR_X, SR_Y = LR_Y, SR_SP = LR_S, SR_N = LR_N, SR_V = LR_V, SR_Z = LR_Z, SR_C = LR_C,
       /* Not a register: LO_IN of it reads, where it stands, whether a
        * store has changed the driver's code (g_spc_hle_dirty). */
       SR_DIRTY = 14 };
/* which LR_* slots are SPC registers */
enum { kSpcRegs = 1u << SR_A | 1u << SR_X | 1u << SR_Y | 1u << SR_SP | 1u << SR_N | 1u << SR_V | 1u << SR_Z | 1u << SR_C };

/* LiftOp.f, beside kLiftOpWram (plain sound RAM for certain) and t1opt's
 * T1F_IO:
 *   LD8, ST8  kSpcRaw: straight to sound RAM, no store path (the stack,
 *             reads at fixed addresses); kSpcNoCode (ST8): a fixed address
 *             on a line that holds no driver code
 *   EXITIF, END  kSpcLost: the SPC700 goes on at k
 *   SYNC      kSpcMul, kSpcDiv: the registers in snapshot c are written
 *             back, the helper runs on them, and the LO_INs that follow
 *             read its results
 * Other uses of the IR's fields:
 *   EXITIF  b = the cycles the taken branch adds
 *   JUMP    f = kLiftOpCall: a = the routine's key (a constant), k = the
 *           key it returns to; kLiftOpRet: a = the address pulled, k = the
 *           RET's own key; 0 (JMP [!a+X]): a = the word read, k = the
 *           jump's own key, b = its cycles (not yet counted: the snapshot
 *           is the state before it) */
/* kSpcDummy (ST8): the instruction reads its destination before it writes
 * it, as the SPC700's MOV mem,reg, MOV dp,#imm and MOVW dp,YA do. Only an
 * I/O register's read can matter (a timer's counter is cleared by it). */
enum { kSpcRaw = 2, kSpcNoCode = 4, kSpcLost = 2, kSpcMul = 1, kSpcDiv = 2, kSpcDummy = 0x40 };

typedef struct {
  const uint8_t *mem;      /* sound RAM with the driver in it (64 KB) */
  const uint8_t *cycles;   /* by opcode (256) */
  const uint8_t *stop;     /* by key (128 KB): a region ends before such an instruction (not its first) */
  const uint8_t *live;     /* by address: an operand byte the driver's own code stores into */
  const uint8_t *lines;    /* 256 bytes, a bit a 32-byte line: it holds driver code */
  bool lenient_low;        /* instructions below $0200 are not taken */
  uint32_t maxinsns;
  /* marks the lifter leaves (64 KB each): bytes of instructions taken,
   * their first bytes, fixed addresses stored to */
  uint8_t *code, *starts, *const_store;
} SpcLiftSrc;

/* Lifts from key until a control transfer, a stop or maxinsns. The region
 * always ends in LO_END or LO_JUMP. Returns the instructions taken (0: the
 * first is left to the SPC700, and the region is its LO_END). */
uint32_t liftspc_region(LiftRegion *r, uint32_t key, const SpcLiftSrc *s);

/* Deliberate errors for the checks (never in a real build): 0 none, 1 ADC
 * without its carry in, 2 a taken branch's two cycles not counted, 3 a
 * push that does not move SP. */
extern int g_liftspc_plant;
#endif
