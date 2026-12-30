/* A small interpreter for the sound driver (SNESRECOMP_SPC_INT, SPCINT=1):
 * what the host (spc_hle.inc) runs in place of the routines spcir writes.
 *
 * The driver's own bytes are read from sound RAM, an instruction at a time.
 * Time, suspension, the ports, the S-DSP and the hand-over are the host's,
 * as for the lifted driver: g_spc_hle_left counts an instruction's cycles
 * after its accesses, a plain store waits as HLE_ST and WMV say (spc_hle.h).
 *
 * This file has every instruction once, in C (spci_step). On the N64 the
 * common ones are assembly (spc_int_core.S), whose handlers come here,
 * before they have changed anything, for whatever is not plain: an I/O
 * register, a page the echo is near, the end of a catch-up.
 *
 * Left to the SPC700, as the lifter does: what needs H or the PSW as a byte
 * (PUSH PSW, POP PSW, DAA, DAS, RETI, BRK), SLEEP and STOP, and code in the
 * boot ROM. Tested by tools/n64/spc_hle/test/run_int_test.sh. */
#include <string.h>
#define SPC_HLE_GENERATED 1
#define SPC_HLE_GLOBAL_CLOCK 1
#define SPC_HLE_POLL 1          /* (whether a turn changed anything: always noted) */
#include "snes/spc_hle.h"

extern SPC_VARS_CONST uint16_t g_spc_vars[];
extern SPC_VARS_CONST uint32_t g_spc_vars_n;
/* A bit for each address of sound RAM: one of the driver's variables. */
uint8_t g_spci_vars[0x2000];
uint32_t g_spci_p;              /* the direct page: 0 or 0x100 */
uint16_t g_spci_wait, g_spci_iter;   /* the main loop's wait, and where a turn starts (spc_hle_look) */

static const uint8_t k_cyc[256] = {
  2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 6, 8,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 4, 6,
  2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 5, 4,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 3, 8,
  2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 6, 6,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 4, 5, 2, 2, 4, 3,
  2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 5, 5,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 6,
  2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 2, 4, 5,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 12,5,
  2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 2, 4, 4,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 4,
  2, 8, 4, 5, 4, 5, 4, 7, 2, 5, 6, 4, 5, 2, 4, 9,  2, 8, 4, 5, 5, 6, 6, 7, 4, 5, 5, 5, 2, 2, 6, 3,
  2, 8, 4, 5, 3, 4, 3, 6, 2, 4, 5, 3, 4, 3, 4, 3,  2, 8, 4, 5, 4, 5, 5, 6, 3, 4, 5, 4, 2, 2, 4, 3
};

#if SNESRECOMP_SPC_LEARN
/* The driver's variables, learned: an address that a store names in the
 * instruction itself (d or !a, the build's rule: spcir.c). Once seen it is
 * one, and it comes by here no more for not being known. No list is made at
 * build time. The list says only which stores may be plain while nothing can
 * see them, and that is asked of all of it anew (g_apu_vars_plain): a wrong
 * one is slow, not wrong. */
enum { kVarsMax = 512 };
uint16_t g_spc_vars[kVarsMax];   /* in order of address */
uint32_t g_spc_vars_n;
uint8_t g_spc_var_pages[32];
static uint8_t s_op;             /* the opcode the store is of */
static __attribute__((noinline)) void learn(uint16_t adr) {
  static const uint32_t k_named[8] = { 0x05045a04u, 0x05041a04u, 0x01045a04u, 0x00045804u, 0x01049a04u, 0x01041a04u, 0x05041e34u, 0x04040404u };
  if (!(k_named[s_op >> 5] >> (s_op & 31) & 1) || g_spc_vars_n == kVarsMax) return;
  uint32_t i = g_spc_vars_n++;
  for (; i && g_spc_vars[i - 1] > adr; i--) g_spc_vars[i] = g_spc_vars[i - 1];
  g_spc_vars[i] = adr;
  g_spc_var_pages[adr >> 11] |= (uint8_t)(1u << (adr >> 8 & 7));
  g_spci_vars[adr >> 3] |= (uint8_t)(1u << (adr & 7));
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 58)   /* (planted error 58: taken as plain without asking) */
  APU_VARS_NEW(kVarsOther);
#endif
#ifdef N64_SPCVARS_LOG
  extern void n64_platform_log(const char *fmt, ...);
  n64_platform_log("[spcvar] %04x op %02x cycle %lu, %lu known\n", adr, s_op, (unsigned long)g_spc_hle_apu->cycles, (unsigned long)g_spc_vars_n);
#endif
}
/* Another driver, or none. */
void spci_forget(void) {
  g_spc_vars_n = 0;
  memset(g_spc_var_pages, 0, sizeof g_spc_var_pages);
  memset(g_spci_vars, 0, sizeof g_spci_vars);
  APU_VARS_NEW(kVarsOther);
}
#endif
/* A store to any address; `dummy`: the instruction reads it first. */
static __attribute__((noinline)) void st(uint16_t adr, uint8_t v, bool dummy) {
  if (HLE_IO(adr)) { if (dummy) IORD(adr); IOW(adr, v); return; }
  if (g_spci_vars[adr >> 3] >> (adr & 7) & 1) { HLE_STV(); WMV(adr, v); return; }
  HLE_ST();
  WMF(adr, v);     /* (the code may be stored to: it is read as it is) */
#if SNESRECOMP_SPC_LEARN
  learn(adr);
#endif
}
/* A pass that has read the ports this often is a transfer from the 65816:
 * the SPC700 goes on with it (spc_hle_lle, which has fast ways through one),
 * and is relieved when it is back at the main loop. */
#ifndef SPCI_PORTS
#define SPCI_PORTS 1024
#endif
int32_t g_spci_ports;
static __attribute__((noinline)) uint8_t ld(uint16_t adr) {
  if ((adr & 0xfffc) == 0xf4) g_spci_ports--;
  return RD(adr);
}
/* What the assembly needs to answer the commonest registers itself. A port
 * the turn has read reads the same again while g_spc_hle_left is above
 * port_min: the host says up to when nothing of the 65816's lands and the
 * catch-up goes on (spc_hle_ports_min), and whatever may move SPC time in
 * between takes that back. */
SpciIo g_spci_io;
_Static_assert(sizeof(void *) != 4 ||   /* (the edge test's is a 64-bit host, without the assembly) */
               (offsetof(SpciIo, val) == 4 && offsetof(SpciIo, seen) == 8 && offsetof(SpciIo, dsp_adr) == 12 &&
                offsetof(SpciIo, dsp_regs) == 16 && offsetof(SpciIo, fe) == 20), "spc_int_core.S, IO_*");
/* The assembly's: a store and a read its own paths do not make. */
#if SNESRECOMP_SPC_LEARN
#define OP_IS(op) (s_op = (uint8_t)(op))
#else
#define OP_IS(op) ((void)(op))
#endif
void spci_store(uint32_t adr, uint32_t v, uint32_t dummy, uint32_t op) { OP_IS(op); g_spci_io.port_min = INT32_MAX; st((uint16_t)adr, (uint8_t)v, dummy != 0); }
void spci_storew(uint32_t adr, uint32_t lo, uint32_t hi) {
  OP_IS(0xda);   /* (each such names it) */
  g_spci_io.port_min = INT32_MAX;
  st((uint16_t)adr, (uint8_t)lo, true);
  st((uint16_t)((adr & 0xff00) | ((adr + 1) & 0xff)), (uint8_t)hi, false);
}
uint32_t spci_load(uint32_t adr) {
  const unsigned k = adr - 0xf4u;
  const bool stands = g_spc_hle_left > g_spci_io.port_min;   /* (this read finds SPC time brought up to it) */
  g_spci_io.port_min = INT32_MAX;
  const uint8_t v = ld((uint16_t)adr);
  if (k < 4) {
    if (!stands) memset(g_spci_io.seen, 0, sizeof g_spci_io.seen);
    g_spci_io.seen[k] = 1; g_spci_io.val[k] = v;
    g_spci_io.port_min = spc_hle_ports_min();
  }
  return v;
}
static void push(uint8_t v) { HLE_STP(); PUSH(v); }
#define NZ(v) (fZ = fN = (uint8_t)(v))
#define NZ16(v) do { const uint16_t w_ = (uint16_t)(v); fN = (uint8_t)(w_ >> 8); fZ = w_ != 0; } while (0)

enum { M_DP, M_ABS, M_IND, M_IDX, M_IMM, M_DPX, M_ABX, M_ABY, M_IDY, M_DPY };
#define RB(a) RAM[(uint16_t)(a)]
/* The operand's address; *len: the instruction's bytes. */
static uint16_t ea(uint32_t pc, unsigned mode, unsigned *len) {
  const uint8_t d = RB(pc + 1);
  const uint16_t P = (uint16_t)g_spci_p;
  uint16_t p;
  *len = 2;
  switch (mode) {
    case M_DP: return P | d;
    case M_IND: *len = 1; return P | X;
    case M_IDX: p = ld(P | (uint8_t)(d + X)); return (uint16_t)(p | ld(P | (uint8_t)(d + X + 1)) << 8);
    case M_IMM: return (uint16_t)(pc + 1);
    case M_DPX: return P | (uint8_t)(d + X);
    case M_DPY: return P | (uint8_t)(d + Y);
    case M_IDY: p = ld(P | d); return (uint16_t)((p | ld(P | (uint8_t)(d + 1)) << 8) + Y);
    default:
      *len = 3;
      p = (uint16_t)(d | RB(pc + 2) << 8);
      return (uint16_t)(p + (mode == M_ABX ? X : mode == M_ABY ? Y : 0));
  }
}
static uint8_t adc(uint8_t a, uint8_t v) {
  const unsigned r = a + v + (fC != 0);
  fV = ((a ^ r) & (v ^ r) & 0x80) != 0;
  fC = r > 0xff;
  return (uint8_t)r;
}
static void cmp(uint8_t a, uint8_t v) { fC = a >= v; NZ(a - v); }
/* OR AND EOR CMP ADC SBC, by the opcode's top three bits. */
static uint8_t alu(unsigned k, uint8_t a, uint8_t v) {
  switch (k) {
    case 0: a |= v; break;
    case 1: a &= v; break;
    case 2: a ^= v; break;
    case 3: cmp(a, v); return a;
    case 4: a = adc(a, v); break;
    default: a = adc(a, (uint8_t)~v); break;
  }
  NZ(a);
  return a;
}
/* ASL ROL LSR ROR DEC INC. */
static uint8_t rmw(unsigned k, uint8_t v) {
  const uint8_t c = fC != 0;
  switch (k) {
    case 0: fC = v >> 7; v = (uint8_t)(v << 1); break;
    case 1: fC = v >> 7; v = (uint8_t)(v << 1 | c); break;
    case 2: fC = v & 1; v >>= 1; break;
    case 3: fC = v & 1; v = (uint8_t)(v >> 1 | c << 7); break;
    case 4: v--; break;
    default: v++; break;
  }
  NZ(v);
  return v;
}
/* The instruction at pc; gives back where to go on. */
uint32_t spci_step(uint32_t pc) {
  const uint32_t P = g_spci_p;
  const unsigned op = RB(pc), hi = op >> 5, col = op & 31;
  unsigned len = 1;
  uint32_t cyc = k_cyc[op], to = 0;
  bool go = false;             /* a branch taken, by the last operand byte */
  uint16_t a, b; uint8_t v;
  g_spci_io.port_min = INT32_MAX;
  OP_IS(op);
  if (pc >= 0xffc0u || g_spci_ports <= 0) HLE_LOST(pc | P << 8);
  if (col == 1 || col == 17) {                                   /* TCALL */
    push((uint8_t)((pc + 1) >> 8)); push((uint8_t)(pc + 1));
    a = (uint16_t)(0xffde - 2 * (op >> 4));
    to = ld(a); to |= (uint32_t)ld((uint16_t)(a + 1)) << 8;
    HLE_CYC(cyc);
    return to;
  }
  if (col == 2 || col == 18) {                                   /* SET1 CLR1 */
    a = ea(pc, M_DP, &len); v = ld(a);
    st(a, col == 2 ? v | 1u << hi : v & ~(1u << hi), false);
    goto done;
  }
  if (col == 3 || col == 19) {                                   /* BBS BBC */
    v = ld(ea(pc, M_DP, &len)); len = 3;
    go = (v >> hi & 1) == (col == 3);
    goto branch;
  }
  if (col == 16) {
    const bool f = hi < 2 ? (fN & 0x80) != 0 : hi < 4 ? fV != 0 : hi < 6 ? fC != 0 : fZ == 0;
    len = 2; go = f == (hi & 1);
    goto branch;
  }
  if (((col >= 4 && col <= 8) || (col >= 20 && col <= 23))) {    /* the accumulator's column */
    static const uint8_t m[24] = { [4] = M_DP, M_ABS, M_IND, M_IDX, M_IMM, [20] = M_DPX, M_ABX, M_ABY, M_IDY };
    if (op == 0xc8) { cmp(X, RB(pc + 1)); len = 2; goto done; }
    a = ea(pc, m[col], &len);
    if (hi == 6) { st(a, A, true); goto done; }
    v = col == 8 ? RB(a) : ld(a);
    if (hi == 7) NZ(A = v); else A = alu(hi, A, v);
    goto done;
  }
  if (hi < 6 && (col == 9 || col == 24 || col == 25)) {          /* memory, memory */
    if (col == 25) { a = P | X; v = ld(P | Y); }
    else { v = col == 9 ? ld(P | RB(pc + 1)) : RB(pc + 1); a = P | RB(pc + 2); len = 3; }
    v = alu(hi, ld(a), v);
    if (hi != 3) st(a, v, false);
    goto done;
  }
  if (hi < 6 && (col == 11 || col == 12 || col == 27)) {         /* shifts, DEC, INC in memory */
    a = ea(pc, col == 11 ? M_DP : col == 12 ? M_ABS : M_DPX, &len);
    v = rmw(hi, ld(a));
    st(a, v, false);
    goto done;
  }
  switch (op) {
    case 0x00: case 0xa0: case 0xc0: break;                      /* NOP EI DI */
    case 0x20: g_spci_p = 0; break;
    case 0x40: g_spci_p = 0x100; break;
    case 0x60: fC = 0; break;
    case 0x80: fC = 1; break;
    case 0xe0: fV = 0; break;
    case 0xed: fC = !fC; break;
    case 0x0a: case 0x2a: case 0x4a: case 0x6a: case 0x8a: case 0xaa: case 0xca: case 0xea: {
      const uint16_t w = (uint16_t)(RB(pc + 1) | RB(pc + 2) << 8);
      const unsigned bit = w >> 13;
      a = w & 0x1fff; v = ld(a); len = 3;
      const uint8_t on = v >> bit & 1, c = fC != 0;
      switch (hi) {
        case 0: fC = c | on; break;
        case 1: fC = c | !on; break;
        case 2: fC = c & on; break;
        case 3: fC = c & !on; break;
        case 4: fC = c ^ on; break;
        case 5: fC = on; break;
        case 6: st(a, (uint8_t)((v & ~(1u << bit)) | c << bit), false); break;
        default: st(a, (uint8_t)(v ^ 1u << bit), false); break;
      }
      break;
    }
    case 0x0e: case 0x4e:                                        /* TSET1 TCLR1 */
      a = ea(pc, M_ABS, &len); v = ld(a);
      NZ(A - v);
      st(a, op == 0x0e ? v | A : v & ~A, false);
      break;
    case 0x1a: case 0x3a: {                                      /* DECW INCW */
      a = P | RB(pc + 1); b = P | (uint8_t)(RB(pc + 1) + 1); len = 2;
      uint16_t w = ld(a); w |= (uint16_t)(ld(b) << 8);
      w = (uint16_t)(op == 0x1a ? w - 1 : w + 1);
      NZ16(w);
      st(a, (uint8_t)w, false); st(b, (uint8_t)(w >> 8), false);
      break;
    }
    case 0x5a: case 0x7a: case 0x9a: case 0xba: {                /* CMPW ADDW SUBW MOVW YA,d */
      a = P | RB(pc + 1); b = P | (uint8_t)(RB(pc + 1) + 1); len = 2;
      uint32_t w = ld(a); w |= (uint32_t)ld(b) << 8;
      const uint32_t ya = A | (uint32_t)Y << 8;
      uint32_t r = w;
      if (op != 0xba) {
        if (op != 0x7a) w ^= 0xffff;
        r = ya + w + (op != 0x7a);
        if (op != 0x5a) fV = ((ya ^ r) & (w ^ r) & 0x8000) != 0;
        fC = r > 0xffff;
      }
      NZ16(r);
      if (op != 0x5a) { A = (uint8_t)r; Y = (uint8_t)(r >> 8); }
      break;
    }
    case 0xda:                                                   /* MOVW d,YA */
      a = P | RB(pc + 1); b = P | (uint8_t)(RB(pc + 1) + 1); len = 2;
      st(a, A, true); st(b, Y, false);
      break;
    case 0x1c: case 0x3c: case 0x5c: case 0x7c: case 0x9c: case 0xbc: A = rmw(hi, A); break;
    case 0x1d: NZ(--X); break;
    case 0x3d: NZ(++X); break;
    case 0xdc: NZ(--Y); break;
    case 0xfc: NZ(++Y); break;
    case 0x5d: NZ(X = A); break;
    case 0x7d: NZ(A = X); break;
    case 0x9d: NZ(X = SP); break;
    case 0xbd: SP = X; break;
    case 0xdd: NZ(A = Y); break;
    case 0xfd: NZ(Y = A); break;
    case 0x1e: cmp(X, ld(ea(pc, M_ABS, &len))); break;
    case 0x3e: cmp(X, ld(ea(pc, M_DP, &len))); break;
    case 0x5e: cmp(Y, ld(ea(pc, M_ABS, &len))); break;
    case 0x7e: cmp(Y, ld(ea(pc, M_DP, &len))); break;
    case 0xad: cmp(Y, RB(pc + 1)); len = 2; break;
    case 0x8d: NZ(Y = RB(pc + 1)); len = 2; break;
    case 0xcd: NZ(X = RB(pc + 1)); len = 2; break;
    case 0xe9: NZ(X = ld(ea(pc, M_ABS, &len))); break;
    case 0xf8: NZ(X = ld(ea(pc, M_DP, &len))); break;
    case 0xf9: NZ(X = ld(ea(pc, M_DPY, &len))); break;
    case 0xeb: NZ(Y = ld(ea(pc, M_DP, &len))); break;
    case 0xec: NZ(Y = ld(ea(pc, M_ABS, &len))); break;
    case 0xfb: NZ(Y = ld(ea(pc, M_DPX, &len))); break;
    case 0xc9: st(ea(pc, M_ABS, &len), X, true); break;
    case 0xd8: st(ea(pc, M_DP, &len), X, true); break;
    case 0xd9: st(ea(pc, M_DPY, &len), X, true); break;
    case 0xcb: st(ea(pc, M_DP, &len), Y, true); break;
    case 0xcc: st(ea(pc, M_ABS, &len), Y, true); break;
    case 0xdb: st(ea(pc, M_DPX, &len), Y, true); break;
    case 0x8f: st((uint16_t)(P | RB(pc + 2)), RB(pc + 1), true); len = 3; break;
    case 0xfa: v = ld((uint16_t)(P | RB(pc + 1))); st((uint16_t)(P | RB(pc + 2)), v, false); len = 3; break;
    case 0xaf: st((uint16_t)(P | X), A, false); X++; break;
    case 0xbf: NZ(A = ld((uint16_t)(P | X))); X++; break;
    case 0x9e: hle_div(); break;
    case 0xcf: hle_mul(); break;
    case 0x9f: NZ(A = (uint8_t)(A >> 4 | A << 4)); break;
    case 0x2d: push(A); break;
    case 0x4d: push(X); break;
    case 0x6d: push(Y); break;
    case 0xae: A = POP(); break;
    case 0xce: X = POP(); break;
    case 0xee: Y = POP(); break;
    case 0x2f: len = 2; go = true; cyc -= 2; goto branch;        /* BRA */
    case 0x2e: go = A != ld(ea(pc, M_DP, &len)); len = 3; goto branch;    /* CBNE */
    case 0xde: go = A != ld(ea(pc, M_DPX, &len)); len = 3; goto branch;
    case 0x6e: a = ea(pc, M_DP, &len); v = (uint8_t)(ld(a) - 1); st(a, v, false); go = v != 0; len = 3; goto branch;   /* DBNZ */
    case 0xfe: go = --Y != 0; len = 2; goto branch;
    case 0x1f: a = (uint16_t)((RB(pc + 1) | RB(pc + 2) << 8) + X); to = ld(a); to |= (uint32_t)ld((uint16_t)(a + 1)) << 8; goto jump;
    case 0x3f: push((uint8_t)((pc + 3) >> 8)); push((uint8_t)(pc + 3)); to = RB(pc + 1) | (uint32_t)RB(pc + 2) << 8; goto jump;
    case 0x4f: push((uint8_t)((pc + 2) >> 8)); push((uint8_t)(pc + 2)); to = 0xff00u | RB(pc + 1); goto jump;
    case 0x5f: to = RB(pc + 1) | (uint32_t)RB(pc + 2) << 8; goto jump;
    case 0x6f: to = POP(); to |= (uint32_t)POP() << 8; goto jump;
    default: HLE_LOST(pc | P << 8);      /* PUSH PSW, POP PSW, DAA, DAS, RETI, BRK, SLEEP, STOP */
  }
done:
  HLE_CYC(cyc);
  return (uint16_t)(pc + len);
branch:
  HLE_CYC(cyc + (go ? 2 : 0));
  return (uint16_t)(pc + len + (go ? (int8_t)RB(pc + len - 1) : 0));
jump:
  HLE_CYC(cyc);
  return to;
}

/* A long way with neither an access that looks at the clock nor the wait: a
 * delay, or a loop that never ends (a driver that has stopped itself). The
 * catch-up's end is looked for here, so that it ends too. */
enum { kSpciFar = -32000 };   /* (spc_int_core.S, taken) */
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 57   /* (planted error 57) */
#define SPCI_FAR_NOW 0
#else
#define SPCI_FAR_NOW (g_spc_hle_left < kSpciFar)
#endif
uint32_t spci_far(uint32_t pc) {
  if (g_spci_ports <= 0) HLE_LOST(pc | g_spci_p << 8);
  g_spci_io.port_min = INT32_MAX;
  g_spc_hle_left = spc_hle_due(g_spc_hle_left);
  return pc;
}
/* From pc to where the main loop is back at its wait. */
#if defined(__mips__) && !defined(SPCI_C_ONLY)
void spci_core(uint32_t pc, uint32_t wait, uint8_t *ram, const uint8_t *watch);
#define spci_core(pc, wait) spci_core(pc, wait, RAM, g_spc_hle_apu->spc->dspWatchSync)
#else
static void spci_core(uint32_t pc, uint32_t wait) {
  do { pc = spci_step(pc); if (pc != wait && SPCI_FAR_NOW) pc = spci_far(pc); } while (pc != wait);
}
#endif
static void run(uint32_t pc) {
#if !SNESRECOMP_SPC_LEARN
  static bool made;
  if (!made) {
    made = true;
    for (uint32_t i = 0; i < g_spc_vars_n; i++) g_spci_vars[g_spc_vars[i] >> 3] |= (uint8_t)(1u << (g_spc_vars[i] & 7));
  }
#endif
  g_spci_ports = SPCI_PORTS;
  spc_hle_int_io(&g_spci_io);
  g_spci_p = 0;                /* (the host takes the driver over, and starts a turn, with P clear) */
  const uint32_t wait = g_spci_wait;
#if defined(__mips__) && !defined(SPCI_C_ONLY)
  pc = spci_step(pc);          /* (a polling loop's turn starts at its wait) */
  if (pc == wait) goto end;
#endif
  spci_core(pc, wait);
#if defined(__mips__) && !defined(SPCI_C_ONLY)
end:
#endif
  if (g_spci_p) HLE_LOST(wait | 0x10000u);
}
void spci_iter(void) { run(g_spci_iter); }
