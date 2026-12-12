/* The host ABI for C from t1c (tools/n64/t1/c_test.c builds against it).
 *
 * int fn(T1Cpu *cpu) runs from its entry region with the guest state in
 * *cpu and returns how it left: 0 a region's end, 1 a taken branch exit,
 * 2 a failed guard (pc is the instruction to run elsewhere), 3 the budget
 * ran out, 4 the event fell due (T1_DUE) in an instruction that made a
 * general access (T1_RD, T1_WR): the C leaves where that instruction ends,
 * as translated code does. pc, the registers and flags are written back;
 * insns and cycles are added to; last is the pc24 of the last instruction
 * run (when one was). The semantics are those of this driver over lift816_eval:
 *
 *   for (r = entry;;) {
 *     res = lift816_eval(r, ...);            (insns, cycles added)
 *     if (res.how == 2) return 2;
 *     if (it left at a jump whose target is not a constant) return 0;
 *     r = the set's region for (bank of r : pc, M, X), else return res.how;
 *     if (--budget < 0) return 3;
 *   }
 */
#ifndef T1_ABI_H
#define T1_ABI_H
#include <stdint.h>

typedef struct T1Cpu {
  uint16_t a, x, y, s, d;
  uint8_t db, pb;
  uint8_t n, v, mf, xf, df, i, z, c;   /* 0 or 1 */
  uint16_t pc;
  uint32_t insns, cycles;
  int32_t budget;
  uint32_t depth;   /* native calls in progress (OPT_NATIVE_CALL) */
  uint32_t last;    /* pc24 of the last instruction run (the lean loop's wait-loop detection) */
} T1Cpu;

/* a program's table (t1prog): key word (pc24 | (M << 1 | X) << 24), sorted */
typedef int (*T1Fn)(T1Cpu *cpu, int entry);
typedef struct { uint32_t key; T1Fn fn; int entry; } T1Entry;

uint8_t t1_host_rd(uint32_t adr24);
void t1_host_wr(uint32_t adr24, uint8_t v);
void t1_host_wram_bad(uint32_t adr);
uint8_t t1_host_rdr(uint32_t adr24);   /* a read t1opt classed ROM (the host checks it) */
int t1_host_due(void);                 /* the event is due (tested after an instruction with a general access) */

#define T1_RD(adr) t1_host_rd(adr)
#define T1_WR(adr, v) t1_host_wr(adr, v)
/* an access the lifter proved is WRAM (kLiftOpWram): the first 8 KB of any
 * bank $00-$3F or $80-$BF (a mirror of $7E:0000-$1FFF), or $7E-$7F; the
 * host only checks it */
#define T1_WRAM_OK(a) (((a) < 0x1000000u && !((a) & 0x400000u) && ((a) & 0xffffu) < 0x2000u) || ((a) >= 0x7E0000u && (a) < 0x800000u))
#define T1_RDW(a) (T1_WRAM_OK(a) ? 0 : (t1_host_wram_bad(a), 0), t1_host_rd((a) & 0xffffffu))
#define T1_RDR(adr) t1_host_rdr(adr)
#define T1_DUE() t1_host_due()
#define T1_WRW(a, v) do { if (!T1_WRAM_OK(a)) t1_host_wram_bad(a); t1_host_wr((a) & 0xffffffu, v); } while (0)

#endif
