/* A small interpreter for the sound driver (SNESRECOMP_SPC_HLE, SPCDRV=1):
 * what the host (spc_hle.inc) runs in place of the SPC700.
 *
 * The driver's own bytes are read from sound RAM, an instruction at a time.
 * Time, suspension, the ports, the S-DSP and the hand-over are the host's:
 * g_spc_hle_left counts an instruction's cycles after its accesses, a plain
 * store waits as HLE_ST and WMV say (spc_hle.h).
 *
 * This file has every instruction once, in C (spci_step). On the N64 the
 * common ones are assembly (spc_int_core.S), whose handlers come here,
 * before they have changed anything, for whatever is not plain: an I/O
 * register, a page the echo is near, the end of a catch-up.
 *
 * The same C is also the SPC700 itself, an instruction at a time
 * (spc_runOpcode), for whoever keeps its time outside: the boot ROM, a
 * driver's start until its main loop is found, a transfer (apu_native.inc,
 * apu_pair.inc). `one` says which it is. There an access is made at once, by
 * the way that asks the echo and the boot ROM, and the flags are all kept;
 * in a pass H, I and B are not, so what needs them is left to that way
 * (PUSH PSW, POP PSW, DAA, DAS, RETI, BRK), as are SLEEP, STOP and code in
 * the boot ROM's place. Tested by tools/n64/spc_hle/test/run_int_test.sh,
 * against an interpreter of its own (spc700_ref.c). */
#include <stddef.h>
#include <string.h>
#define SPC_HLE_CODE 1
#include "spc_hle.h"
#include "machine_static.h"

MACHINE_STATIC(Spc, machine_spc)
Spc* spc_init(Apu* apu) {
  Spc* spc = machine_spc_new();
  spc->apu = apu;
  return spc;
}
void spc_free(Spc* spc) { machine_spc_delete(spc); }
void spc_reset(Spc* spc) {
  memset(&spc->a, 0, sizeof(Spc) - offsetof(Spc, a));
  spc->pc = (uint16_t)(apu_cpuRead(spc->apu, 0xfffe) | apu_cpuRead(spc->apu, 0xffff) << 8);
}
void spc_saveload(Spc *spc, SaveLoadInfo *sli) {
  sli->func(sli, &spc->a, offsetof(Spc, cyclesUsed) - offsetof(Spc, a));
}
#if SNESRECOMP_SPC_PLAIN
__attribute__((noinline)) void apu_spcWriteRam(Apu* apu, uint16_t adr, uint8_t val) { apu_spcWriteRamHere(apu, adr, val); }
#endif

SpcHleRegs g_spc_hle_regs;
Apu *g_spc_hle_apu;
#if SNESRECOMP_SPC_HLE
static bool one;                /* an instruction by itself (spc_runOpcode), not a pass */
#else
enum { one = 1 };
#endif
static uint32_t s_one_cyc;      /* (and what it took) */

uint32_t g_spci_p;              /* the direct page: 0 or 0x100 */
#if SNESRECOMP_SPC_HLE
/* A bit for each address of sound RAM: one of the driver's variables. */
uint8_t g_spci_vars[0x2000];
uint16_t g_spci_wait, g_spci_iter;   /* the main loop's wait, and where a turn starts (spc_hle_look) */

#endif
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
/* An access of an instruction by itself. */
static __attribute__((noinline)) uint8_t one_ld(uint16_t adr) {
  if ((adr & 0xfff0) != 0x00f0 && adr < 0xffc0) return apu_spcReadRam(g_spc_hle_apu, adr);
  return apu_cpuRead(g_spc_hle_apu, adr);
}
static __attribute__((noinline)) void one_st(uint16_t adr, uint8_t v, bool dummy) {
  if (dummy) (void)one_ld(adr);
  if ((adr & 0xfff0) != 0x00f0) apu_spcWriteRam(g_spc_hle_apu, adr, v);
  else apu_cpuWrite(g_spc_hle_apu, adr, v);
}
#if SNESRECOMP_SPC_HLE

/* The driver's variables, learned: an address that a store names in the
 * instruction itself (d or !a). Once seen it is
 * one, and it comes by here no more for not being known. The list says only which stores may be plain while nothing can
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
/* A store to any address; `dummy`: the instruction reads it first. */
static __attribute__((noinline)) void st(uint16_t adr, uint8_t v, bool dummy) {
  if (one) { one_st(adr, v, dummy); return; }
  if (HLE_IO(adr)) { if (dummy) IORD(adr); IOW(adr, v); return; }
  if (g_spci_vars[adr >> 3] >> (adr & 7) & 1) { WMV(adr, v); return; }
  HLE_ST();
  WMF(adr, v);     /* (the code may be stored to: it is read as it is) */
  learn(adr);
}
/* A pass that has read the ports this often is a transfer from the 65816:
 * the SPC700 goes on with it (spc_hle_lle, which has fast ways through one),
 * and is relieved when it is back at the main loop. */
#ifndef SPCI_PORTS
#define SPCI_PORTS 1024
#endif
int32_t g_spci_ports;
static __attribute__((noinline)) uint8_t ld(uint16_t adr) {
  if (one) return one_ld(adr);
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
void spci_store(uint32_t adr, uint32_t v, uint32_t dummy, uint32_t op) { s_op = (uint8_t)op; g_spci_io.port_min = INT32_MAX; st((uint16_t)adr, (uint8_t)v, dummy != 0); }
void spci_storew(uint32_t adr, uint32_t lo, uint32_t hi) {
  s_op = 0xda;   /* (each such names it) */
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
static void push(uint8_t v) {
  if (one) { one_st((uint16_t)(0x100 | SP--), v, false); return; }
  HLE_STP(); PUSH(v);
}
static uint8_t pop(void) { return one ? one_ld((uint16_t)(0x100 | ++SP)) : POP(); }
#else
#define st one_st
#define ld one_ld
static void push(uint8_t v) { one_st((uint16_t)(0x100 | SP--), v, false); }
static uint8_t pop(void) { return one_ld((uint16_t)(0x100 | ++SP)); }
#endif
/* (H is for DAA and DAS, and the PSW as a byte.) */
#define SPC (g_spc_hle_apu->spc)
#define HALF(h_) do { if (one) SPC->h = (h_); } while (0)
static uint8_t psw(void) {
  return (uint8_t)((fN & 0x80) | (fV != 0) << 6 | (g_spci_p != 0) << 5 | SPC->b << 4 | SPC->h << 3 | SPC->i << 2 | !fZ << 1 | (fC != 0));
}
static void set_psw(uint8_t v) {
  fN = v & 0x80; fV = v >> 6 & 1; g_spci_p = (uint32_t)(v >> 5 & 1) << 8; fZ = !(v & 2); fC = v & 1;
  SPC->b = v & 0x10; SPC->h = v & 8; SPC->i = v & 4;
}
#define NZ(v) (fZ = fN = (uint8_t)(v))
#define NZ16(v) do { const uint16_t w_ = (uint16_t)(v); fN = (uint8_t)(w_ >> 8); fZ = w_ != 0; } while (0)

enum { M_DP, M_ABS, M_IND, M_IDX, M_DPX, M_ABX, M_ABY, M_IDY, M_DPY };
/* The operand's address, of the instruction at q; *len: its bytes. */
static uint16_t ea(const uint8_t *q, unsigned mode, unsigned *len) {
  const uint8_t d = q[1];
  const uint16_t P = (uint16_t)g_spci_p;
  uint16_t p;
  *len = 2;
  switch (mode) {
    case M_DP: return P | d;
    case M_IND: *len = 1; return P | X;
    case M_IDX: p = ld(P | (uint8_t)(d + X)); return (uint16_t)(p | ld(P | (uint8_t)(d + X + 1)) << 8);
    case M_DPX: return P | (uint8_t)(d + X);
    case M_DPY: return P | (uint8_t)(d + Y);
    case M_IDY: p = ld(P | d); return (uint16_t)((p | ld(P | (uint8_t)(d + 1)) << 8) + Y);
    default:
      *len = 3;
      p = (uint16_t)(d | q[2] << 8);
      return (uint16_t)(p + (mode == M_ABX ? X : mode == M_ABY ? Y : 0));
  }
}
static uint8_t adc(uint8_t a, uint8_t v) {
  const unsigned r = a + v + (fC != 0);
  fV = ((a ^ r) & (v ^ r) & 0x80) != 0;
  HALF((a & 0xf) + (v & 0xf) + (fC != 0) > 0xf);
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
#if SNESRECOMP_SPC_HLE
#define TAKE(n) do { if (one) s_one_cyc = (n); else HLE_CYC(n); } while (0)
#else
#define TAKE(n) (s_one_cyc = (n))
#endif
/* Code in a page the S-DSP may write is not read as it lies. */
#if SNESRECOMP_APU_DEFER_DSP
#define APU_PAGE_SYNCS(pc_) (SPC->dspWatchSync[(pc_) >> 11] >> ((pc_) >> 8 & 7u) & 1u)
#else
#define APU_PAGE_SYNCS(pc_) 0
#endif
/* The bytes of the instruction at pc, for spc_runOpcode: in the boot ROM, or
 * where a byte of it may be the echo's or a register's. Only its own are
 * read (reading a register can change it). */
static __attribute__((noinline)) const uint8_t *fetch(uint32_t pc) {
  static const uint32_t k_len[16] = {   /* (two bits an opcode) */
    0x77be9ee5u, 0xf5a7bee6u, 0xb7be9ee5u, 0xe5a7bee6u, 0xb7be9ee5u, 0xf5a7bee6u, 0x77be9ee5u, 0x65a7bee6u,
    0xdbbe9ee5u, 0x55a7bee6u, 0x5bbe9ee5u, 0x55a7bee6u, 0x5bbe9ee5u, 0x75aabee6u, 0x57be9ee5u, 0x65babee6u
  };
  static uint8_t b[3];
  b[0] = one_ld((uint16_t)pc);
  const unsigned n = k_len[b[0] >> 4] >> 2 * (b[0] & 15) & 3u;
  for (unsigned i = 1; i < n; i++) b[i] = one_ld((uint16_t)(pc + i));
  return b;
}
/* The instruction at pc; gives back where to go on. */
uint32_t spci_step(uint32_t pc) {
  const uint32_t P = g_spci_p;
  const uint8_t *q = RAM + pc;
  if (one && (pc >= 0xffbeu || (pc < 0x100u && pc >= 0xeeu) || (pc & 0xffu) > 0xfdu || APU_PAGE_SYNCS(pc))) q = fetch(pc);
  const unsigned op = q[0], hi = op >> 5, col = op & 31;
  unsigned len = 1;
  uint32_t cyc = k_cyc[op], to = 0;
  bool go = false;             /* a branch taken, by the last operand byte */
  uint16_t a, b; uint8_t v;
#if SNESRECOMP_SPC_HLE
  g_spci_io.port_min = INT32_MAX;
  s_op = (uint8_t)op;
  if (!one && (pc >= 0xffc0u || g_spci_ports <= 0)) HLE_LOST(pc | P << 8);
#endif
  if (col == 1 || col == 17) {                                   /* TCALL */
    push((uint8_t)((pc + 1) >> 8)); push((uint8_t)(pc + 1));
    a = (uint16_t)(0xffde - 2 * (op >> 4));
    to = ld(a); to |= (uint32_t)ld((uint16_t)(a + 1)) << 8;
    goto jump;
  }
  if (col == 2 || col == 18) {                                   /* SET1 CLR1 */
    a = ea(q, M_DP, &len); v = ld(a);
    st(a, col == 2 ? v | 1u << hi : v & ~(1u << hi), false);
    goto done;
  }
  if (col == 3 || col == 19) {                                   /* BBS BBC */
    v = ld(ea(q, M_DP, &len)); len = 3;
    go = (v >> hi & 1) == (col == 3);
    goto branch;
  }
  if (col == 16) {
    const bool f = hi < 2 ? (fN & 0x80) != 0 : hi < 4 ? fV != 0 : hi < 6 ? fC != 0 : fZ == 0;
    len = 2; go = f == (hi & 1);
    goto branch;
  }
  if (((col >= 4 && col <= 8) || (col >= 20 && col <= 23))) {    /* the accumulator's column */
    static const uint8_t m[24] = { [4] = M_DP, M_ABS, M_IND, M_IDX, [20] = M_DPX, M_ABX, M_ABY, M_IDY };
    if (op == 0xc8) { cmp(X, q[1]); len = 2; goto done; }
    if (col == 8) { a = 0; len = 2; } else a = ea(q, m[col], &len);
    if (hi == 6) { st(a, A, true); goto done; }
    v = col == 8 ? q[1] : ld(a);
    if (hi == 7) NZ(A = v); else A = alu(hi, A, v);
    goto done;
  }
  if (hi < 6 && (col == 9 || col == 24 || col == 25)) {          /* memory, memory */
    if (col == 25) { a = P | X; v = ld(P | Y); }
    else { v = col == 9 ? ld(P | q[1]) : q[1]; a = P | q[2]; len = 3; }
    v = alu(hi, ld(a), v);
    if (hi != 3) st(a, v, false);
    goto done;
  }
  if (hi < 6 && (col == 11 || col == 12 || col == 27)) {         /* shifts, DEC, INC in memory */
    a = ea(q, col == 11 ? M_DP : col == 12 ? M_ABS : M_DPX, &len);
    v = rmw(hi, ld(a));
    st(a, v, false);
    goto done;
  }
  switch (op) {
    case 0x00: break;
    case 0xa0: case 0xc0: if (one) SPC->i = op == 0xa0; break;   /* EI DI */
    case 0x20: g_spci_p = 0; break;
    case 0x40: g_spci_p = 0x100; break;
    case 0x60: fC = 0; break;
    case 0x80: fC = 1; break;
    case 0xe0: fV = 0; HALF(0); break;
    case 0xed: fC = !fC; break;
    case 0x0a: case 0x2a: case 0x4a: case 0x6a: case 0x8a: case 0xaa: case 0xca: case 0xea: {
      const uint16_t w = (uint16_t)(q[1] | q[2] << 8);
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
      a = ea(q, M_ABS, &len); v = ld(a);
      NZ(A - v);
      st(a, op == 0x0e ? v | A : v & ~A, false);
      break;
    case 0x1a: case 0x3a: {                                      /* DECW INCW */
      a = P | q[1]; b = P | (uint8_t)(q[1] + 1); len = 2;
      uint16_t w = ld(a); w |= (uint16_t)(ld(b) << 8);
      w = (uint16_t)(op == 0x1a ? w - 1 : w + 1);
      NZ16(w);
      st(a, (uint8_t)w, false); st(b, (uint8_t)(w >> 8), false);
      break;
    }
    case 0x5a: case 0x7a: case 0x9a: case 0xba: {                /* CMPW ADDW SUBW MOVW YA,d */
      a = P | q[1]; b = P | (uint8_t)(q[1] + 1); len = 2;
      uint32_t w = ld(a); w |= (uint32_t)ld(b) << 8;
      const uint32_t ya = A | (uint32_t)Y << 8;
      uint32_t r = w;
      if (op != 0xba) {
        if (op != 0x7a) w ^= 0xffff;
        r = ya + w + (op != 0x7a);
        if (op != 0x5a) HALF((ya & 0xfff) + (w & 0xfff) + 1 > 0xfff);
        if (op != 0x5a) fV = ((ya ^ r) & (w ^ r) & 0x8000) != 0;
        fC = r > 0xffff;
      }
      NZ16(r);
      if (op != 0x5a) { A = (uint8_t)r; Y = (uint8_t)(r >> 8); }
      break;
    }
    case 0xda:                                                   /* MOVW d,YA */
      a = P | q[1]; b = P | (uint8_t)(q[1] + 1); len = 2;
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
    case 0x1e: cmp(X, ld(ea(q, M_ABS, &len))); break;
    case 0x3e: cmp(X, ld(ea(q, M_DP, &len))); break;
    case 0x5e: cmp(Y, ld(ea(q, M_ABS, &len))); break;
    case 0x7e: cmp(Y, ld(ea(q, M_DP, &len))); break;
    case 0xad: cmp(Y, q[1]); len = 2; break;
    case 0x8d: NZ(Y = q[1]); len = 2; break;
    case 0xcd: NZ(X = q[1]); len = 2; break;
    case 0xe9: NZ(X = ld(ea(q, M_ABS, &len))); break;
    case 0xf8: NZ(X = ld(ea(q, M_DP, &len))); break;
    case 0xf9: NZ(X = ld(ea(q, M_DPY, &len))); break;
    case 0xeb: NZ(Y = ld(ea(q, M_DP, &len))); break;
    case 0xec: NZ(Y = ld(ea(q, M_ABS, &len))); break;
    case 0xfb: NZ(Y = ld(ea(q, M_DPX, &len))); break;
    case 0xc9: st(ea(q, M_ABS, &len), X, true); break;
    case 0xd8: st(ea(q, M_DP, &len), X, true); break;
    case 0xd9: st(ea(q, M_DPY, &len), X, true); break;
    case 0xcb: st(ea(q, M_DP, &len), Y, true); break;
    case 0xcc: st(ea(q, M_ABS, &len), Y, true); break;
    case 0xdb: st(ea(q, M_DPX, &len), Y, true); break;
    case 0x8f: st((uint16_t)(P | q[2]), q[1], true); len = 3; break;
    case 0xfa: v = ld((uint16_t)(P | q[1])); st((uint16_t)(P | q[2]), v, false); len = 3; break;
    case 0xaf: st((uint16_t)(P | X), A, false); X++; break;
    case 0xbf: NZ(A = ld((uint16_t)(P | X))); X++; break;
    case 0x9e: HALF((X & 0xf) <= (Y & 0xf)); hle_div(); break;
    case 0xcf: hle_mul(); break;
    case 0x9f: NZ(A = (uint8_t)(A >> 4 | A << 4)); break;
    case 0x2d: push(A); break;
    case 0x4d: push(X); break;
    case 0x6d: push(Y); break;
    case 0xae: A = pop(); break;
    case 0xce: X = pop(); break;
    case 0xee: Y = pop(); break;
    case 0x2f: len = 2; go = true; cyc -= 2; goto branch;        /* BRA */
    case 0x2e: go = A != ld(ea(q, M_DP, &len)); len = 3; goto branch;    /* CBNE */
    case 0xde: go = A != ld(ea(q, M_DPX, &len)); len = 3; goto branch;
    case 0x6e: a = ea(q, M_DP, &len); v = (uint8_t)(ld(a) - 1); st(a, v, false); go = v != 0; len = 3; goto branch;   /* DBNZ */
    case 0xfe: go = --Y != 0; len = 2; goto branch;
    case 0x1f: a = (uint16_t)((q[1] | q[2] << 8) + X); to = ld(a); to |= (uint32_t)ld((uint16_t)(a + 1)) << 8; goto jump;
    case 0x3f: push((uint8_t)((pc + 3) >> 8)); push((uint8_t)(pc + 3)); to = q[1] | (uint32_t)q[2] << 8; goto jump;
    case 0x4f: push((uint8_t)((pc + 2) >> 8)); push((uint8_t)(pc + 2)); to = 0xff00u | q[1]; goto jump;
    case 0x5f: to = q[1] | (uint32_t)q[2] << 8; goto jump;
    case 0x6f: to = pop(); to |= (uint32_t)pop() << 8; goto jump;
    default:
#if SNESRECOMP_SPC_HLE
      if (!one) HLE_LOST(pc | P << 8);
#endif
      switch (op) {
        case 0x0d: push(psw()); break;
        case 0x8e: set_psw(pop()); break;
        case 0xdf:                                               /* DAA */
          if (A > 0x99 || fC) { A = (uint8_t)(A + 0x60); fC = 1; }
          if ((A & 0xf) > 9 || SPC->h) A = (uint8_t)(A + 6);
          NZ(A);
          break;
        case 0xbe:                                               /* DAS */
          if (A > 0x99 || !fC) { A = (uint8_t)(A - 0x60); fC = 0; }
          if ((A & 0xf) > 9 || !SPC->h) A = (uint8_t)(A - 6);
          NZ(A);
          break;
        case 0x7f: set_psw(pop()); to = pop(); to |= (uint32_t)pop() << 8; goto jump;   /* RETI */
        case 0x0f:                                               /* BRK */
          push((uint8_t)((pc + 1) >> 8)); push((uint8_t)(pc + 1)); push(psw());
          SPC->i = false; SPC->b = true;
          to = ld(0xffde); to |= (uint32_t)ld(0xffdf) << 8;
          goto jump;
        default: SPC->stopped = true; break;                     /* SLEEP, STOP: no interrupt ends either */
      }
  }
done:
  TAKE(cyc);
  return (uint16_t)(pc + len);
branch:
  TAKE(cyc + (go ? 2 : 0));
  return (uint16_t)(pc + len + (go ? (int8_t)q[len - 1] : 0));
jump:
  TAKE(cyc);
  return to;
}

/* One instruction of the SPC700's, at once; its cycles. */
int spc_runOpcode(Spc *spc) {
  if (spc->stopped) return 1;
#if SNESRECOMP_SPC_HLE
  one = true;
#endif
  g_spc_hle_apu = spc->apu;
  memcpy(&g_spc_hle_regs, &spc->a, 4);   /* (A, X, Y, SP) */
  fC = spc->c; fZ = !spc->z; fN = spc->n ? 0x80 : 0; fV = spc->v;
  g_spci_p = (uint32_t)spc->p << 8;
  spc->pc = (uint16_t)spci_step(spc->pc);
  memcpy(&spc->a, &g_spc_hle_regs, 4);
  spc->c = fC; spc->z = !fZ; spc->n = fN >> 7; spc->v = fV; spc->p = g_spci_p != 0;
  return (int)s_one_cyc;
}
_Static_assert(offsetof(Spc, x) == offsetof(Spc, a) + 1 && offsetof(Spc, y) == offsetof(Spc, a) + 2 && offsetof(Spc, sp) == offsetof(Spc, a) + 3 &&
               offsetof(SpcHleRegs, a) == 0 && offsetof(SpcHleRegs, x) == 1 && offsetof(SpcHleRegs, y) == 2 && offsetof(SpcHleRegs, sp) == 3, "spc_runOpcode");

#if SNESRECOMP_SPC_HLE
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
  one = false;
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
#endif
