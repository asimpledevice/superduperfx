/* lift816: see lift816.h. Semantics follow interp816.c line by line; where
 * an expression looks odd (an unmasked sum, PEA $C2AE) it is because the
 * reference does the same. */
#include "lift816.h"
#include <stdio.h>
#include <string.h>

extern const uint8_t cyclesPerOpcode[256];   /* interp816.c */

int g_lift816_plant = 0;

/* ---------------------------------------------------------------- building */

static uint16_t emit(LiftRegion *r, uint8_t op, uint16_t a, uint16_t b, uint16_t c, uint32_t k) {
  if (r->n >= kLiftMaxOps) { r->overflow = true; return 0; }
  LiftOp *o = &r->op[r->n];
  o->op = op; o->f = 0; o->a = a; o->b = b; o->c = c; o->k = k;
  return (uint16_t)r->n++;
}
static bool is_const(const LiftRegion *r, uint16_t v, uint32_t *k) {
  if (r->op[v].op != LO_CONST) return false;
  if (k) *k = r->op[v].k;
  return true;
}
static uint16_t K(LiftRegion *r, uint32_t k) { return emit(r, LO_CONST, 0, 0, 0, k); }
static uint16_t B2(LiftRegion *r, uint8_t op, uint16_t a, uint16_t b) { return emit(r, op, a, b, 0, 0); }
static uint16_t ADD(LiftRegion *r, uint16_t a, uint16_t b) { return B2(r, LO_ADD, a, b); }
static uint16_t ADDK(LiftRegion *r, uint16_t a, uint32_t k) { return k ? ADD(r, a, K(r, k)) : a; }
static uint16_t SUB(LiftRegion *r, uint16_t a, uint16_t b) { return B2(r, LO_SUB, a, b); }
static uint16_t AND(LiftRegion *r, uint16_t a, uint16_t b) { return B2(r, LO_AND, a, b); }
static uint16_t ANDK(LiftRegion *r, uint16_t a, uint32_t k) { return AND(r, a, K(r, k)); }
static uint16_t OR(LiftRegion *r, uint16_t a, uint16_t b) { return B2(r, LO_OR, a, b); }
static uint16_t XOR(LiftRegion *r, uint16_t a, uint16_t b) { return B2(r, LO_XOR, a, b); }
static uint16_t XORK(LiftRegion *r, uint16_t a, uint32_t k) { return XOR(r, a, K(r, k)); }
static uint16_t SHL(LiftRegion *r, uint16_t a, uint32_t k) { return emit(r, LO_SHL, a, 0, 0, k); }
static uint16_t SHR(LiftRegion *r, uint16_t a, uint32_t k) { return emit(r, LO_SHR, a, 0, 0, k); }
static uint16_t EQ0(LiftRegion *r, uint16_t a) { return emit(r, LO_EQ0, a, 0, 0, 0); }
static uint16_t NE0(LiftRegion *r, uint16_t a) { return emit(r, LO_NE0, a, 0, 0, 0); }
static uint16_t GEU(LiftRegion *r, uint16_t a, uint16_t b) { return B2(r, LO_GEU, a, b); }
static uint16_t SEL(LiftRegion *r, uint16_t c, uint16_t a, uint16_t b) { return emit(r, LO_SEL, a, b, c, 0); }
static uint16_t BIT(LiftRegion *r, uint16_t a, uint32_t n) { return ANDK(r, SHR(r, a, n), 1); }
static uint16_t LD8(LiftRegion *r, uint16_t adr) {
  const uint16_t v = emit(r, LO_LD8, adr, 0, 0, 0);
  if (r->wram && v) r->op[v].f = kLiftOpWram;
  return v;
}
static void ST8(LiftRegion *r, uint16_t adr, uint16_t v) {
  const uint16_t i = emit(r, LO_ST8, adr, v, 0, 0);
  if (r->wram && i) r->op[i].f = kLiftOpWram;
}
static void CYC(LiftRegion *r, uint16_t v) { emit(r, LO_CYC, v, 0, 0, 0); }

static uint16_t snap(LiftRegion *r) {
  if (r->nsnap >= kLiftMaxSnaps) { r->overflow = true; return 0; }
  memcpy(r->snap[r->nsnap].r, r->cur, sizeof r->cur);
  return (uint16_t)r->nsnap++;
}

/* Guest state helpers */
#define CUR(reg) (r->cur[reg])
static uint16_t rd16(LiftRegion *r, uint16_t lo, uint16_t hi) {
  uint16_t l = LD8(r, lo);
  uint16_t h = LD8(r, hi);
  if (l && h) { r->op[l].f |= kLiftOpWord; r->op[h].f |= kLiftOpWordHi; }
  return OR(r, l, SHL(r, h, 8));
}
static void wr16(LiftRegion *r, uint16_t lo, uint16_t hi, uint16_t v, bool reversed) {
  uint16_t l = ANDK(r, v, 0xff), h = ANDK(r, SHR(r, v, 8), 0xff);
  if (g_lift816_plant == 2 && !reversed) reversed = true;
  if (reversed) { ST8(r, hi, h); ST8(r, lo, l); }
  else {
    ST8(r, lo, l);
    const uint32_t i = r->n;
    ST8(r, hi, h);
    if (i && r->n == i + 1 && !r->overflow) { r->op[i - 1].f |= kLiftOpWord; r->op[i].f |= kLiftOpWordHi; }
  }
}
static void setzn(LiftRegion *r, uint16_t v, bool byte) {
  CUR(LR_Z) = EQ0(r, ANDK(r, v, byte ? 0xff : 0xffff));
  CUR(LR_N) = BIT(r, v, byte ? 7 : 15);
  r->nzv = v; r->nzbyte = byte;
}
/* S as the push/pull helpers leave it (native mode: 16 bits) */
static void push8(LiftRegion *r, uint16_t v) {
  ST8(r, CUR(LR_S), ANDK(r, v, 0xff));
  CUR(LR_S) = ANDK(r, ADDK(r, CUR(LR_S), 0xffff), 0xffff);   /* S - 1 */
}
static void push16(LiftRegion *r, uint16_t v) {
  push8(r, SHR(r, v, 8));
  push8(r, v);
}
static uint16_t pull8(LiftRegion *r) {
  CUR(LR_S) = ANDK(r, ADDK(r, CUR(LR_S), 1), 0xffff);
  return LD8(r, CUR(LR_S));
}
static uint16_t pull16(LiftRegion *r) {
  uint16_t l = pull8(r);
  uint16_t h = pull8(r);
  return OR(r, l, SHL(r, h, 8));
}
static uint16_t getflags(LiftRegion *r) {
  static const uint8_t bit[8] = { LR_C, LR_Z, LR_I, LR_DF, LR_XF, LR_MF, LR_V, LR_N };
  uint16_t p = CUR(LR_C);
  for (int i = 1; i < 8; i++) p = OR(r, p, SHL(r, CUR(bit[i]), (uint32_t)i));
  return p;
}
static void setflags(LiftRegion *r, uint16_t p) {
  CUR(LR_N) = BIT(r, p, 7); CUR(LR_V) = BIT(r, p, 6); r->nzv = 0;
  CUR(LR_MF) = BIT(r, p, 5); CUR(LR_XF) = BIT(r, p, 4);
  CUR(LR_DF) = BIT(r, p, 3); CUR(LR_I) = BIT(r, p, 2);
  CUR(LR_Z) = BIT(r, p, 1); CUR(LR_C) = BIT(r, p, 0);
  /* E = 0: no forcing; X and Y lose their high bytes when X becomes 8-bit */
  uint32_t xf;
  if (is_const(r, CUR(LR_XF), &xf)) {
    if (xf) { CUR(LR_X) = ANDK(r, CUR(LR_X), 0xff); CUR(LR_Y) = ANDK(r, CUR(LR_Y), 0xff); }
  } else {
    uint16_t m = SEL(r, CUR(LR_XF), K(r, 0xff), K(r, 0xffff));
    CUR(LR_X) = AND(r, CUR(LR_X), m); CUR(LR_Y) = AND(r, CUR(LR_Y), m);
  }
}

/* --------------------------------------------------------------- addressing */

enum { M_NONE, M_IDX, M_SR, M_DP, M_IDL, M_IMMM, M_ABS, M_ABL, M_IDY, M_IDP, M_ISY, M_DPX, M_ILY,
       M_ABY, M_ABX, M_ALX, M_DPY, M_IMMX };
/* modes of the mode+operation opcodes (k_i816_mode, folding the write variants) */
static uint8_t mode_of(uint8_t op) {
  extern const uint8_t k_i816_mode[256];
  switch (k_i816_mode[op]) {
    case 1: return M_IDX; case 2: return M_SR; case 3: return M_DP; case 4: return M_IDL;
    case 5: return M_IMMM; case 6: return M_ABS; case 7: return M_ABL; case 8: case 17: return M_IDY;
    case 9: return M_IDP; case 10: return M_ISY; case 11: return M_DPX; case 12: return M_ILY;
    case 13: case 19: return M_ABY; case 14: case 15: return M_ABX; case 16: return M_ALX;
    case 18: return M_DPY; case 20: return M_IMMX;
    default: return M_NONE;
  }
}

typedef struct { uint16_t lo, hi; uint32_t imm; bool is_imm; } Adr;

/* Returns the addresses; adds the mode's extra cycles to *cyc (a value). The
 * operand bytes are at pc+1.. (pc16 of the opcode). write: a store or
 * read-modify-write (no page-crossing cycle). */
static Adr address(LiftRegion *r, uint8_t mode, const uint8_t *ob, bool write, bool wide, uint16_t *cyc) {
  Adr A = {0, 0, 0, false};
  const uint32_t b1 = ob[0], w = ob[0] | (uint32_t)ob[1] << 8, l = w | (uint32_t)ob[2] << 16;
  uint16_t dbb = SHL(r, CUR(LR_DB), 16);
  bool dpmode = mode == M_DP || mode == M_DPX || mode == M_DPY || mode == M_IDP || mode == M_IDX ||
                mode == M_IDY || mode == M_IDL || mode == M_ILY;
  if (dpmode) *cyc = ADD(r, *cyc, NE0(r, ANDK(r, CUR(LR_D), 0xff)));
  /* Plain WRAM under the dense context (the JIT's dense forms' rules): the
   * first 8 KB at its bank-0 mirror, or $7E/$7F long; with an index only
   * while X is 8 bits (its high byte 0), the base and 255 more in WRAM.
   * The page-crossing cycle below is as the general form's. */
  if (r->assume & kLiftAssumeDense) {
    uint32_t d, xfk;
    const bool d0 = is_const(r, CUR(LR_D), &d) && d == 0;
    const bool db_in = CUR(LR_DB) == r->db_in;
    const bool x8 = is_const(r, CUR(LR_XF), &xfk) && xfk;
    const uint32_t nb = wide ? 2u : 1u;
    const uint32_t lim = g_lift816_plant == 4 ? 0x2100u : 0x2000u;
    uint32_t base = 0xFFFFFFFFu; uint16_t ix = 0;
    if (mode == M_DP && d0) base = b1;
    else if ((mode == M_DPX || mode == M_DPY) && d0 && x8) { base = b1; ix = CUR(mode == M_DPX ? LR_X : LR_Y); }
    else if (mode == M_ABS && db_in && w + nb <= lim) base = w;
    else if ((mode == M_ABX || mode == M_ABY) && db_in && x8 && w + 255u + nb <= 0x2000u) { base = w; ix = CUR(mode == M_ABX ? LR_X : LR_Y); }
    else if (mode == M_ABL && (l >> 17) == 0x3f && l + nb <= 0x800000u) base = l;
    else if (mode == M_ALX && (l >> 17) == 0x3f && x8 && l + 255u + nb <= 0x800000u) { base = l; ix = CUR(LR_X); }
    if (base != 0xFFFFFFFFu) {
      if ((mode == M_ABX || mode == M_ABY) && !write) {   /* (the cycle count as below) */
        uint16_t crossed = NE0(r, XORK(r, SHR(r, ADDK(r, ix, w), 8), w >> 8));
        if (g_lift816_plant == 3) crossed = K(r, 0);
        *cyc = ADD(r, *cyc, crossed);
      }
      A.lo = ix ? ADDK(r, ix, base) : K(r, base);
      A.hi = ix ? ADDK(r, ix, base + 1) : K(r, base + 1);
      r->wram = true;
      return A;
    }
  }
  switch (mode) {
    case M_IMMM: case M_IMMX:
      A.is_imm = true; A.imm = wide ? w : b1; break;
    case M_DP: {
      A.lo = ANDK(r, ADDK(r, CUR(LR_D), b1), 0xffff);
      A.hi = ANDK(r, ADDK(r, CUR(LR_D), b1 + 1), 0xffff);
      break;
    }
    case M_DPX: case M_DPY: {
      uint16_t s = ADD(r, ADDK(r, CUR(LR_D), b1), CUR(mode == M_DPX ? LR_X : LR_Y));
      A.lo = ANDK(r, s, 0xffff); A.hi = ANDK(r, ADDK(r, s, 1), 0xffff);
      break;
    }
    case M_IDP: case M_IDX: {
      uint16_t s = ADDK(r, CUR(LR_D), b1);
      if (mode == M_IDX) s = ADD(r, s, CUR(LR_X));
      uint16_t p = rd16(r, ANDK(r, s, 0xffff), ANDK(r, ADDK(r, s, 1), 0xffff));
      A.lo = ADD(r, dbb, p);
      A.hi = ANDK(r, ADDK(r, A.lo, 1), 0xffffff);
      break;
    }
    case M_IDY: {
      uint16_t s = ADDK(r, CUR(LR_D), b1);
      uint16_t p = rd16(r, ANDK(r, s, 0xffff), ANDK(r, ADDK(r, s, 1), 0xffff));
      if (!write) {
        uint32_t xf;
        if (is_const(r, CUR(LR_XF), &xf) && !xf) *cyc = ADDK(r, *cyc, 1);
        else {
          uint16_t crossed = NE0(r, XOR(r, SHR(r, p, 8), SHR(r, ADD(r, p, CUR(LR_Y)), 8)));
          if (g_lift816_plant == 3) crossed = K(r, 0);
          *cyc = ADD(r, *cyc, crossed);
        }
      }
      uint16_t t = ADD(r, ADD(r, dbb, p), CUR(LR_Y));
      A.lo = ANDK(r, t, 0xffffff); A.hi = ANDK(r, ADDK(r, t, 1), 0xffffff);
      break;
    }
    case M_IDL: case M_ILY: {
      uint16_t s = ADDK(r, CUR(LR_D), b1);
      uint16_t p = rd16(r, ANDK(r, s, 0xffff), ANDK(r, ADDK(r, s, 1), 0xffff));
      p = OR(r, p, SHL(r, LD8(r, ANDK(r, ADDK(r, s, 2), 0xffff)), 16));
      if (mode == M_ILY) p = ADD(r, p, CUR(LR_Y));
      A.lo = mode == M_ILY ? ANDK(r, p, 0xffffff) : p;
      A.hi = ANDK(r, ADDK(r, p, 1), 0xffffff);
      break;
    }
    case M_SR: {
      uint16_t s = ADDK(r, CUR(LR_S), b1);
      A.lo = ANDK(r, s, 0xffff); A.hi = ANDK(r, ADDK(r, s, 1), 0xffff);
      break;
    }
    case M_ISY: {
      uint16_t s = ADDK(r, CUR(LR_S), b1);
      uint16_t p = rd16(r, ANDK(r, s, 0xffff), ANDK(r, ADDK(r, s, 1), 0xffff));
      uint16_t t = ADD(r, ADD(r, dbb, p), CUR(LR_Y));
      A.lo = ANDK(r, t, 0xffffff); A.hi = ANDK(r, ADDK(r, t, 1), 0xffffff);
      break;
    }
    case M_ABS: {
      A.lo = ADDK(r, dbb, w);
      A.hi = ANDK(r, ADDK(r, A.lo, 1), 0xffffff);
      break;
    }
    case M_ABX: case M_ABY: {
      uint16_t ix = CUR(mode == M_ABX ? LR_X : LR_Y);
      if (!write) {
        uint32_t xf;
        if (is_const(r, CUR(LR_XF), &xf) && !xf) *cyc = ADDK(r, *cyc, 1);
        else {
          uint16_t crossed = NE0(r, XORK(r, SHR(r, ADDK(r, ix, w), 8), w >> 8));
          if (g_lift816_plant == 3) crossed = K(r, 0);
          *cyc = ADD(r, *cyc, crossed);
        }
      }
      uint16_t t = ADD(r, ADDK(r, dbb, w), ix);
      A.lo = ANDK(r, t, 0xffffff); A.hi = ANDK(r, ADDK(r, t, 1), 0xffffff);
      break;
    }
    case M_ABL:
      A.lo = K(r, l); A.hi = K(r, (l + 1) & 0xffffff); break;
    case M_ALX: {
      uint16_t t = ADDK(r, CUR(LR_X), l);
      A.lo = ANDK(r, t, 0xffffff); A.hi = ANDK(r, ADDK(r, t, 1), 0xffffff);
      break;
    }
    default: break;
  }
  return A;
}

/* operand length of each opcode after the opcode byte, for the given widths */
static int oplen(uint8_t op, bool mf, bool xf) {
  extern const uint8_t k_i816_mode[256];
  switch (mode_of(op)) {
    case M_IMMM: return mf ? 1 : 2;
    case M_IMMX: return xf ? 1 : 2;
    case M_ABS: case M_ABX: case M_ABY: return 2;
    case M_ABL: case M_ALX: return 3;
    case M_NONE: break;
    default: return 1;
  }
  (void)k_i816_mode;
  switch (op) {
    case 0x89: return mf ? 1 : 2;   /* BIT # */
    case 0xf4: case 0x62: case 0x82: case 0x20: case 0x4c: case 0x6c: case 0x7c: case 0xfc: case 0xdc: case 0x44: case 0x54: return 2;
    case 0x22: case 0x5c: return 3;
    case 0xd4: case 0xc2: case 0xe2: case 0x42: case 0x02: case 0x00: return 1;
    case 0x10: case 0x30: case 0x50: case 0x70: case 0x80: case 0x90: case 0xb0: case 0xd0: case 0xf0: return 1;
    default: return 0;
  }
}

int lift816_oplen(uint8_t op, bool mf, bool xf) { return oplen(op, mf, xf); }

/* ------------------------------------------------------------------- lifter */

static uint16_t merge_a(LiftRegion *r, bool byte, uint16_t v) {   /* A with v in its low byte (8-bit) or v */
  if (!byte) return ANDK(r, v, 0xffff);
  return OR(r, ANDK(r, CUR(LR_A), 0xff00), ANDK(r, v, 0xff));
}

/* One instruction at r->pc. Returns false (nothing emitted) when it is not taken. */
static bool lift_one(LiftRegion *r, LiftFetch fetch, void *ctx, bool *ends) {
  uint32_t mfk, xfk;
  if (!is_const(r, CUR(LR_MF), &mfk) || !is_const(r, CUR(LR_XF), &xfk)) return false;
  const bool mf = mfk != 0, xf = xfk != 0;
  const uint32_t pc = r->pc;
  const uint8_t op = fetch(ctx, (uint32_t)r->pb << 16 | pc);
  const int n = oplen(op, mf, xf);
  uint8_t ob[3] = {0, 0, 0};
  for (int i = 0; i < n; i++) ob[i] = fetch(ctx, (uint32_t)r->pb << 16 | ((pc + 1 + i) & 0xffff));
  const uint32_t next = (pc + 1 + n) & 0xffff;
  const uint32_t save_n = r->n, save_ns = r->nsnap;
  uint16_t save_cur[LR_COUNT];
  memcpy(save_cur, r->cur, sizeof save_cur);
  *ends = false;
  r->wram = false;
  uint16_t cyc = K(r, cyclesPerOpcode[op]);
  extern const uint8_t k_i816_op[256];
  const uint8_t mode = mode_of(op);
  const uint8_t opn = k_i816_op[op];

  if (mode != M_NONE && opn) {
    enum { ORA = 1, TSB, ASL, TRB, AND_, BIT_, ROL, EOR, LSR, ADC, STZ, ROR, STA, STY, STX, LDY, LDA, LDX, CPY, CMP, DEC, CPX, SBC, INC };
    const bool xop = opn == CPX || opn == CPY || opn == LDX || opn == LDY || opn == STX || opn == STY;
    const bool byte = xop ? xf : mf;
    const bool write = opn == STA || opn == STX || opn == STY || opn == STZ ||
                       opn == ASL || opn == LSR || opn == ROL || opn == ROR || opn == INC || opn == DEC || opn == TSB || opn == TRB;
    /* (the write variants of abs,X / abs,Y / (dp),Y are the stores' and RMWs' opcodes) */
    if ((opn == ADC || opn == SBC)) {
      uint32_t df;
      if (!(is_const(r, CUR(LR_DF), &df) && df == 0)) {
        uint16_t s = snap(r);
        emit(r, LO_GUARD, EQ0(r, CUR(LR_DF)), 0, s, pc);
      }
    }
    Adr A = address(r, mode, ob, write, !byte, &cyc);
    const uint32_t m = byte ? 0xff : 0xffff;
    uint16_t value = 0;
    switch (opn) {
      case STA: case STX: case STY: case STZ: {
        uint16_t v = opn == STA ? CUR(LR_A) : opn == STX ? CUR(LR_X) : opn == STY ? CUR(LR_Y) : K(r, 0);
        if (byte) ST8(r, A.lo, ANDK(r, v, 0xff));
        else { cyc = ADDK(r, cyc, 1); wr16(r, A.lo, A.hi, v, false); }
        break;
      }
      case ASL: case LSR: case ROL: case ROR: case INC: case DEC: case TSB: case TRB: {
        if (byte) value = LD8(r, A.lo);
        else { cyc = ADDK(r, cyc, 2); value = rd16(r, A.lo, A.hi); }
        uint16_t res;
        bool flags = true;
        const uint32_t top = byte ? 7 : 15;
        switch (opn) {
          case ASL: res = SHL(r, value, 1); CUR(LR_C) = BIT(r, res, top + 1); break;
          case ROL: res = OR(r, SHL(r, value, 1), CUR(LR_C)); CUR(LR_C) = BIT(r, res, top + 1); break;
          case LSR: CUR(LR_C) = ANDK(r, value, 1); res = SHR(r, value, 1); break;
          case ROR: { uint16_t c0 = ANDK(r, value, 1);
            res = OR(r, SHR(r, value, 1), SHL(r, CUR(LR_C), top));
            res = ANDK(r, res, m);
            if (byte) ST8(r, A.lo, res); else wr16(r, A.lo, A.hi, res, true);
            setzn(r, res, byte); CUR(LR_C) = c0; flags = false; goto rmw_done; }
          case INC: res = ADDK(r, value, 1); break;
          case DEC: res = SUB(r, value, K(r, 1)); break;
          case TSB: r->nzv = 0; CUR(LR_Z) = EQ0(r, AND(r, ANDK(r, CUR(LR_A), m), value));
            res = OR(r, value, ANDK(r, CUR(LR_A), m)); flags = false; break;
          default: r->nzv = 0; CUR(LR_Z) = EQ0(r, AND(r, ANDK(r, CUR(LR_A), m), value));
            res = AND(r, value, XORK(r, ANDK(r, CUR(LR_A), m), 0xffffffffu)); flags = false; break;
        }
        res = ANDK(r, res, m);
        if (byte) ST8(r, A.lo, res); else wr16(r, A.lo, A.hi, res, true);
        if (flags) setzn(r, res, byte);
      rmw_done:
        break;
      }
      default: {
        if (A.is_imm) value = K(r, A.imm);
        else if (byte) value = LD8(r, A.lo);
        else value = rd16(r, A.lo, A.hi);
        if (!byte) cyc = ADDK(r, cyc, 1);
        switch (opn) {
          case AND_: CUR(LR_A) = merge_a(r, byte, AND(r, CUR(LR_A), value)); setzn(r, CUR(LR_A), byte); break;
          case ORA: CUR(LR_A) = merge_a(r, byte, OR(r, CUR(LR_A), value)); setzn(r, CUR(LR_A), byte); break;
          case EOR: CUR(LR_A) = merge_a(r, byte, XOR(r, CUR(LR_A), value)); setzn(r, CUR(LR_A), byte); break;
          case LDA: CUR(LR_A) = merge_a(r, byte, value); setzn(r, CUR(LR_A), byte); break;
          case LDX: CUR(LR_X) = value; setzn(r, value, byte); break;
          case LDY: CUR(LR_Y) = value; setzn(r, value, byte); break;
          case BIT_:
            r->nzv = 0;
            CUR(LR_Z) = EQ0(r, AND(r, ANDK(r, CUR(LR_A), m), value));
            CUR(LR_N) = BIT(r, value, byte ? 7 : 15);
            CUR(LR_V) = BIT(r, value, byte ? 6 : 14);
            break;
          case CPX: case CPY: case CMP: {
            uint16_t reg = opn == CPX ? CUR(LR_X) : opn == CPY ? CUR(LR_Y) : CUR(LR_A);
            /* (the reference's (reg & m) + (value ^ m) + 1, its carry out of the
             * width, is reg >= value: value is within the width; its low bits
             * are the difference's) */
            uint16_t a = ANDK(r, reg, m);
            CUR(LR_C) = GEU(r, a, value);
            setzn(r, SUB(r, a, value), byte);
            break;
          }
          case ADC: case SBC: {
            uint16_t val = opn == SBC ? XORK(r, value, m) : value;
            uint16_t a = ANDK(r, CUR(LR_A), m);
            uint16_t res = ADD(r, ADD(r, a, val), CUR(LR_C));
            uint32_t top = byte ? 7 : 15;
            CUR(LR_V) = BIT(r, AND(r, XOR(r, a, res), XOR(r, val, res)), top);
            CUR(LR_C) = BIT(r, res, (g_lift816_plant == 1 && !byte) ? 8 : top + 1);
            CUR(LR_A) = merge_a(r, byte, res);
            setzn(r, CUR(LR_A), byte);
            break;
          }
          default: goto not_taken;
        }
      }
    }
  } else {
    switch (op) {
      case 0x0a: case 0x2a: case 0x4a: case 0x6a: {   /* ASL ROL LSR ROR A */
        const uint32_t m = mf ? 0xff : 0xffff, top = mf ? 7 : 15;
        uint16_t a = ANDK(r, CUR(LR_A), m), res;
        if (op == 0x0a) { res = SHL(r, a, 1); CUR(LR_C) = BIT(r, a, top); }
        else if (op == 0x2a) { res = OR(r, SHL(r, a, 1), CUR(LR_C)); CUR(LR_C) = BIT(r, res, top + 1); }
        else if (op == 0x4a) { CUR(LR_C) = ANDK(r, a, 1); res = SHR(r, a, 1); }
        else { uint16_t c0 = ANDK(r, a, 1); res = OR(r, SHR(r, a, 1), SHL(r, CUR(LR_C), top)); CUR(LR_C) = c0; }
        CUR(LR_A) = merge_a(r, mf, res);
        setzn(r, CUR(LR_A), mf);
        break;
      }
      case 0x1a: case 0x3a: case 0x8a: case 0x98: {   /* INC A, DEC A, TXA, TYA */
        uint16_t v = op == 0x8a ? CUR(LR_X) : op == 0x98 ? CUR(LR_Y) :
                     op == 0x1a ? ADDK(r, CUR(LR_A), 1) : SUB(r, CUR(LR_A), K(r, 1));
        CUR(LR_A) = merge_a(r, mf, v);
        setzn(r, CUR(LR_A), mf);
        break;
      }
      case 0xa8: case 0xaa: case 0x9b: case 0xbb: case 0xba: {   /* TAY TAX TXY TYX TSX */
        uint16_t src = op == 0xba ? CUR(LR_S) : op == 0x9b ? CUR(LR_X) : op == 0xbb ? CUR(LR_Y) : CUR(LR_A);
        uint16_t dst = ANDK(r, src, xf ? 0xff : 0xffff);
        if (op == 0xa8 || op == 0x9b) CUR(LR_Y) = dst; else CUR(LR_X) = dst;
        setzn(r, dst, xf);
        break;
      }
      case 0xe8: case 0xc8: case 0xca: case 0x88: {   /* INX INY DEX DEY */
        const bool isx = op == 0xe8 || op == 0xca;
        uint16_t r0 = CUR(isx ? LR_X : LR_Y);
        uint16_t v = (op == 0xe8 || op == 0xc8) ? ADDK(r, r0, 1) : SUB(r, r0, K(r, 1));
        v = ANDK(r, v, xf ? 0xff : 0xffff);
        CUR(isx ? LR_X : LR_Y) = v;
        setzn(r, v, xf);
        break;
      }
      case 0x1b: CUR(LR_S) = CUR(LR_A); break;                                  /* TCS */
      case 0x9a: CUR(LR_S) = CUR(LR_X); break;                                  /* TXS */
      case 0x3b: CUR(LR_A) = CUR(LR_S); setzn(r, CUR(LR_A), false); break;      /* TSC */
      case 0x5b: CUR(LR_D) = CUR(LR_A); setzn(r, CUR(LR_D), false); break;      /* TCD */
      case 0x7b: CUR(LR_A) = CUR(LR_D); setzn(r, CUR(LR_A), false); break;      /* TDC */
      case 0xeb: {                                                              /* XBA */
        uint16_t lo = ANDK(r, CUR(LR_A), 0xff), hi = SHR(r, CUR(LR_A), 8);
        CUR(LR_A) = OR(r, SHL(r, lo, 8), hi);
        setzn(r, hi, true);
        break;
      }
      case 0x18: case 0x38: case 0x58: case 0x78: case 0xb8: case 0xd8: case 0xf8: {
        const uint32_t f = (op & 0x20) && op != 0xb8;
        uint8_t reg = op < 0x40 ? LR_C : op < 0x80 ? LR_I : op < 0xc0 ? LR_V : LR_DF;
        CUR(reg) = K(r, f);
        break;
      }
      case 0xc2: case 0xe2: {   /* REP SEP: the widths stay constants */
        static const uint8_t bit[8] = { LR_C, LR_Z, LR_I, LR_DF, LR_XF, LR_MF, LR_V, LR_N };
        for (int i = 0; i < 8; i++) if (ob[0] & (1 << i)) CUR(bit[i]) = K(r, op == 0xe2);
        if (ob[0] & 0x82) r->nzv = 0;
        if (op == 0xe2 && (ob[0] & 0x10)) { CUR(LR_X) = ANDK(r, CUR(LR_X), 0xff); CUR(LR_Y) = ANDK(r, CUR(LR_Y), 0xff); }
        break;
      }
      case 0x48: case 0xda: case 0x5a: {   /* PHA PHX PHY */
        const bool byte = op == 0x48 ? mf : xf;
        uint16_t v = op == 0x48 ? CUR(LR_A) : op == 0xda ? CUR(LR_X) : CUR(LR_Y);
        if (byte) push8(r, v); else { cyc = ADDK(r, cyc, 1); push16(r, v); }
        break;
      }
      case 0x68: case 0xfa: case 0x7a: {   /* PLA PLX PLY */
        const bool byte = op == 0x68 ? mf : xf;
        uint16_t v;
        if (byte) {
          v = pull8(r);
          if (op == 0x68) v = OR(r, ANDK(r, CUR(LR_A), 0xff00), v);
        } else { cyc = ADDK(r, cyc, 1); v = pull16(r); }
        if (op == 0x68) CUR(LR_A) = v; else if (op == 0xfa) CUR(LR_X) = v; else CUR(LR_Y) = v;
        setzn(r, v, byte);
        break;
      }
      case 0x08: push8(r, getflags(r)); break;          /* PHP */
      case 0x4b: push8(r, K(r, r->pb)); break;          /* PHK */
      case 0x8b: push8(r, CUR(LR_DB)); break;           /* PHB */
      case 0x0b: push16(r, CUR(LR_D)); break;           /* PHD */
      case 0x28: setflags(r, pull8(r)); *ends = true; break;   /* PLP: widths from memory */
      case 0xab: CUR(LR_DB) = pull8(r); setzn(r, CUR(LR_DB), true); break;   /* PLB */
      case 0x2b: CUR(LR_D) = pull16(r); setzn(r, CUR(LR_D), false); break;   /* PLD */
      case 0xf4: {   /* PEA */
        const uint32_t w = ob[0] | (uint32_t)ob[1] << 8;
        if (w == 0xC2AE) CUR(LR_Y) = K(r, 0);   /* (as interp816) */
        push16(r, K(r, w));
        break;
      }
      case 0x62: {   /* PER */
        const uint32_t w = ob[0] | (uint32_t)ob[1] << 8;
        push16(r, K(r, (next + (uint32_t)(int16_t)w) & 0xffff));
        break;
      }
      case 0xd4: {   /* PEI dp */
        cyc = ADD(r, cyc, NE0(r, ANDK(r, CUR(LR_D), 0xff)));
        uint16_t lo = ANDK(r, ADDK(r, CUR(LR_D), ob[0]), 0xffff);
        uint16_t hi = ANDK(r, ADDK(r, CUR(LR_D), ob[0] + 1u), 0xffff);
        push16(r, rd16(r, lo, hi));
        break;
      }
      case 0x89: {   /* BIT # */
        r->nzv = 0;
        if (mf) CUR(LR_Z) = EQ0(r, ANDK(r, ANDK(r, CUR(LR_A), 0xff), ob[0]));
        else { cyc = ADDK(r, cyc, 1); CUR(LR_Z) = EQ0(r, ANDK(r, CUR(LR_A), ob[0] | (uint32_t)ob[1] << 8)); }
        break;
      }
      case 0xea: case 0x42: break;   /* NOP WDM */
      case 0x4c: case 0x80: case 0x82: case 0x5c: case 0x20: case 0x22: case 0x60: case 0x6b:
      case 0x6c: case 0x7c: case 0xdc: case 0xfc: {   /* control transfers (kLiftCtl) */
        if (!(r->assume & kLiftCtl)) goto not_taken;
        const uint32_t w = ob[0] | (uint32_t)ob[1] << 8, pb = (uint32_t)r->pb << 16;
        uint16_t tgt;
        uint8_t kind = 0;
        switch (op) {
          case 0x4c: tgt = K(r, pb | w); break;                                              /* JMP abs */
          case 0x80: tgt = K(r, pb | ((next + (uint32_t)(int8_t)ob[0]) & 0xffff)); break;     /* BRA */
          case 0x82: tgt = K(r, pb | ((next + (uint32_t)(int16_t)w) & 0xffff)); break;       /* BRL */
          case 0x5c: tgt = K(r, (uint32_t)ob[2] << 16 | w); break;                           /* JML abl */
          case 0x20:                                                                         /* JSR abs */
            push16(r, K(r, (next - 1) & 0xffff)); tgt = K(r, pb | w); kind = kLiftOpCall; break;
          case 0x22:                                                                         /* JSL abl */
            push8(r, K(r, r->pb)); push16(r, K(r, (next - 1) & 0xffff));
            tgt = K(r, (uint32_t)ob[2] << 16 | w); kind = kLiftOpCall | kLiftOpLong; break;
          case 0x60: {                                                                       /* RTS */
            uint16_t v = pull16(r);
            tgt = OR(r, K(r, pb), ANDK(r, ADDK(r, v, g_lift816_plant == 5 ? 0 : 1), 0xffff)); kind = kLiftOpRet; break;
          }
          case 0x6b: {                                                                       /* RTL */
            uint16_t v = pull16(r);
            uint16_t b = pull8(r);
            tgt = OR(r, SHL(r, b, 16), ANDK(r, ADDK(r, v, 1), 0xffff)); kind = kLiftOpRet | kLiftOpLong; break;
          }
          case 0x6c:                                                                         /* JMP (abs): bank 0 */
            tgt = OR(r, K(r, pb), rd16(r, K(r, w), K(r, (w + 1) & 0xffff))); break;
          case 0xdc: {                                                                       /* JML [abs]: bank 0 */
            uint16_t v = rd16(r, K(r, w), K(r, (w + 1) & 0xffff));
            tgt = OR(r, SHL(r, LD8(r, K(r, (w + 2) & 0xffff)), 16), v); break;
          }
          default: {                                                                         /* JMP, JSR (abs,X) */
            uint16_t ax = ADDK(r, CUR(LR_X), w);
            uint16_t v = rd16(r, OR(r, K(r, pb), ANDK(r, ax, 0xffff)), OR(r, K(r, pb), ANDK(r, ADDK(r, ax, 1), 0xffff)));
            if (op == 0xfc) { push16(r, K(r, (next - 1) & 0xffff)); kind = kLiftOpCall; }
            tgt = OR(r, K(r, pb), v); break;
          }
        }
        CYC(r, cyc);
        uint16_t s = snap(r);
        const uint16_t j = emit(r, LO_JUMP, tgt, 0, s, 0);
        if (r->overflow) goto not_taken;
        r->op[j].f = kind;
        r->pc = next;   /* (the END after it is never reached) */
        *ends = true;
        return true;
      }
      case 0x10: case 0x30: case 0x50: case 0x70: case 0x90: case 0xb0: case 0xd0: case 0xf0: {
        const uint8_t sel = op >> 6;
        uint16_t f = CUR(sel == 0 ? LR_N : sel == 1 ? LR_V : sel == 2 ? LR_C : LR_Z);
        uint16_t taken = (op >> 5) & 1 ? NE0(r, f) : EQ0(r, f);
        CYC(r, ADD(r, cyc, taken));
        uint16_t s = snap(r);
        emit(r, LO_EXITIF, taken, 0, s, (next + (uint32_t)(int8_t)ob[0]) & 0xffff);
        goto finished;   /* (cycles already added) */
      }
      default: goto not_taken;
    }
  }
  CYC(r, cyc);
finished:
  if (r->overflow) goto not_taken;
  {
    uint16_t s = snap(r);
    emit(r, LO_SYNC, 0, 0, s, next);
  }
  if (r->overflow) goto not_taken;
  r->pc = next;
  return true;
not_taken:
  r->n = save_n; r->nsnap = save_ns; r->overflow = false;
  memcpy(r->cur, save_cur, sizeof save_cur);
  return false;
}

uint32_t lift816_region(LiftRegion *r, uint32_t pc24, bool mf, bool xf,
                        LiftFetch fetch, void *ctx, uint32_t maxinsns) {
  return lift816_region_at(r, pc24, mf, xf, fetch, ctx, maxinsns, 0);
}
uint32_t lift816_region_at(LiftRegion *r, uint32_t pc24, bool mf, bool xf,
                           LiftFetch fetch, void *ctx, uint32_t maxinsns, uint32_t assume) {
  r->n = 0; r->nsnap = 0; r->ninsn = 0; r->overflow = false; r->nzv = 0; r->nzbyte = false;
  r->pc0 = pc24 & 0xffffff; r->pb = (uint8_t)(pc24 >> 16); r->pc = pc24 & 0xffff;
  emit(r, LO_NOP, 0, 0, 0, 0);   /* value 0: never a real value */
  for (int i = 0; i < LR_COUNT; i++) r->cur[i] = emit(r, LO_IN, 0, 0, 0, (uint32_t)i);
  r->cur[LR_MF] = K(r, mf); r->cur[LR_XF] = K(r, xf);
  if (assume & kLiftAssumeBinary) r->cur[LR_DF] = K(r, 0);
  r->assume = assume; r->db_in = r->cur[LR_DB]; r->wram = false;
  if (assume & kLiftAssumeDense) r->cur[LR_D] = K(r, 0);
  if (maxinsns > kLiftMaxInsns) maxinsns = kLiftMaxInsns;
  while (r->ninsn < maxinsns) {
    bool ends;
    const uint32_t pc = r->pc;
    if (!lift_one(r, fetch, ctx, &ends)) break;
    r->insn_pc[r->ninsn++] = (uint32_t)r->pb << 16 | pc | ((r->pc - pc) & 0xfu) << 24;   /* (its length in bits 24-27) */
    if (ends) break;
  }
  uint16_t s = snap(r);
  emit(r, LO_END, 0, 0, s, r->pc);
  return r->ninsn;
}

/* ---------------------------------------------------------------- evaluator */

LiftEvalResult lift816_eval(const LiftRegion *r, LiftCpu *cpu, LiftRead rd, LiftWrite wr, void *ctx) {
  static uint32_t v[kLiftMaxOps];
  LiftEvalResult res = {0, 0, 0, 0, 0};
  const uint32_t in[LR_COUNT] = { cpu->a, cpu->x, cpu->y, cpu->s, cpu->d, cpu->db,
    cpu->n, cpu->v, cpu->mf, cpu->xf, cpu->df, cpu->i, cpu->z, cpu->c };
  const LiftSnap *last = NULL;
  uint32_t lastpc = cpu->pc;
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    res.at = i;
    uint32_t x = 0;
    switch (o->op) {
      case LO_NOP: break;
      case LO_CONST: x = o->k; break;
      case LO_IN: x = in[o->k]; break;
      case LO_ADD: x = v[o->a] + v[o->b]; break;
      case LO_SUB: x = v[o->a] - v[o->b]; break;
      case LO_AND: x = v[o->a] & v[o->b]; break;
      case LO_OR: x = v[o->a] | v[o->b]; break;
      case LO_XOR: x = v[o->a] ^ v[o->b]; break;
      case LO_SHL: x = v[o->a] << o->k; break;
      case LO_SHR: x = v[o->a] >> o->k; break;
      case LO_EQ0: x = v[o->a] == 0; break;
      case LO_NE0: x = v[o->a] != 0; break;
      case LO_GEU: x = v[o->a] >= v[o->b]; break;
      case LO_SEL: x = v[o->c] ? v[o->a] : v[o->b]; break;
      case LO_LD8: case LO_ST8:
        if (o->f & kLiftOpWram) {
          const uint32_t a = v[o->a];
          /* WRAM: any bank's mirror of the first 8 KB ($00-$3F, $80-$BF), or $7E-$7F */
          if (!((a < 0x1000000u && !(a & 0x400000u) && (a & 0xffffu) < 0x2000u) || (a >= 0x7E0000u && a < 0x800000u))) res.wram_bad++;
        }
        if (o->op == LO_LD8) x = rd(ctx, v[o->a] & 0xffffff); else wr(ctx, v[o->a] & 0xffffff, (uint8_t)v[o->b]);
        break;
      case LO_CYC: res.cycles += v[o->a]; break;
      case LO_SYNC: res.insns++; last = &r->snap[o->c]; lastpc = o->k; break;
      case LO_EXITIF:
        if (v[o->a]) { res.insns++; last = &r->snap[o->c]; lastpc = o->k; res.how = 1; goto out; }
        break;
      case LO_GUARD:
        if (!v[o->a]) { last = &r->snap[o->c]; lastpc = o->k; res.how = 2; goto out; }
        break;
      case LO_END: last = &r->snap[o->c]; lastpc = o->k; goto out;
      case LO_JUMP: res.insns++; last = &r->snap[o->c]; lastpc = v[o->a] & 0xffff; cpu->pb = (uint8_t)(v[o->a] >> 16); goto out;
    }
    v[i] = x;
  }
out:
  if (last) {
    cpu->a = (uint16_t)v[last->r[LR_A]]; cpu->x = (uint16_t)v[last->r[LR_X]]; cpu->y = (uint16_t)v[last->r[LR_Y]];
    cpu->s = (uint16_t)v[last->r[LR_S]]; cpu->d = (uint16_t)v[last->r[LR_D]]; cpu->db = (uint8_t)v[last->r[LR_DB]];
    cpu->n = v[last->r[LR_N]] & 1; cpu->v = v[last->r[LR_V]] & 1; cpu->mf = v[last->r[LR_MF]] & 1;
    cpu->xf = v[last->r[LR_XF]] & 1; cpu->df = v[last->r[LR_DF]] & 1; cpu->i = v[last->r[LR_I]] & 1;
    cpu->z = v[last->r[LR_Z]] & 1; cpu->c = v[last->r[LR_C]] & 1;
  }
  cpu->pc = (uint16_t)lastpc;
  return res;
}

/* ---------------------------------------------------------------------- dump */

void lift816_dump(const LiftRegion *r, void (*out)(const char *line, void *ctx), void *ctx) {
  static const char *nm[LO_COUNT] = { "nop", "const", "in", "add", "sub", "and", "or", "xor", "shl", "shr",
    "eq0", "ne0", "geu", "sel", "ld8", "st8", "cyc", "sync", "exitif", "guard", "end", "jump" };
  char line[128];
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    snprintf(line, sizeof line, "%4u %-6s a=%u b=%u c=%u k=%x", i, nm[o->op], o->a, o->b, o->c, (unsigned)o->k);
    out(line, ctx);
  }
}
