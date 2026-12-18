/* liftspc: see liftspc.h. */
#include "liftspc.h"
#include <string.h>

int g_liftspc_plant = 0;

typedef struct {
  LiftRegion *r;
  const SpcLiftSrc *s;
  uint32_t p;              /* the P flag from here on */
  bool chk;                /* the instruction stored where code may be */
  bool dum;                /* the next store reads its destination first (kSpcDummy) */
  bool bad;                /* the instruction is not taken */
  uint32_t used[4], nused; /* live operand bytes the instruction read from sound RAM */
  /* SP as a value and the pushes and pulls since (mod 256): a pull after
   * a push then names the same address as the push, for the passes */
  uint16_t sp_base; uint32_t sp_delta;
} L;

/* ---------------------------------------------------------------- building */
static uint16_t emit(LiftRegion *r, uint8_t op, uint16_t a, uint16_t b, uint16_t c, uint32_t k) {
  if (r->n >= kLiftMaxOps) { r->overflow = true; return 0; }
  LiftOp *o = &r->op[r->n];
  o->op = op; o->f = 0; o->a = a; o->b = b; o->c = c; o->k = k;
  return (uint16_t)r->n++;
}
#define R (l->r)
#define CUR(reg) (R->cur[reg])
static uint16_t K(L *l, uint32_t k) { return emit(R, LO_CONST, 0, 0, 0, k); }
static uint16_t B2(L *l, uint8_t op, uint16_t a, uint16_t b) { return emit(R, op, a, b, 0, 0); }
static uint16_t ADD(L *l, uint16_t a, uint16_t b) { return B2(l, LO_ADD, a, b); }
static uint16_t ADDK(L *l, uint16_t a, uint32_t k) { return ADD(l, a, K(l, k)); }
static uint16_t AND(L *l, uint16_t a, uint16_t b) { return B2(l, LO_AND, a, b); }
static uint16_t ANDK(L *l, uint16_t a, uint32_t k) { return AND(l, a, K(l, k)); }
static uint16_t OR(L *l, uint16_t a, uint16_t b) { return B2(l, LO_OR, a, b); }
static uint16_t ORK(L *l, uint16_t a, uint32_t k) { return k ? OR(l, a, K(l, k)) : a; }
static uint16_t XOR(L *l, uint16_t a, uint16_t b) { return B2(l, LO_XOR, a, b); }
static uint16_t XORK(L *l, uint16_t a, uint32_t k) { return XOR(l, a, K(l, k)); }
static uint16_t SHL(L *l, uint16_t a, uint32_t k) { return emit(R, LO_SHL, a, 0, 0, k); }
static uint16_t SHR(L *l, uint16_t a, uint32_t k) { return emit(R, LO_SHR, a, 0, 0, k); }
static uint16_t EQ0(L *l, uint16_t a) { return emit(R, LO_EQ0, a, 0, 0, 0); }
static uint16_t NE0(L *l, uint16_t a) { return emit(R, LO_NE0, a, 0, 0, 0); }
static uint16_t GEUK(L *l, uint16_t a, uint32_t k) { return B2(l, LO_GEU, a, K(l, k)); }
static uint16_t BIT(L *l, uint16_t a, uint32_t n) { return ANDK(l, SHR(l, a, n), 1); }
static uint16_t B8(L *l, uint16_t a) { return ANDK(l, a, 0xff); }
static uint16_t snap(L *l) {
  if (R->nsnap >= kLiftMaxSnaps) { R->overflow = true; return 0; }
  memcpy(R->snap[R->nsnap].r, R->cur, sizeof R->cur);
  return (uint16_t)R->nsnap++;
}

/* ------------------------------------------------------------------ memory */
static uint8_t mb(const L *l, uint32_t a) { return l->s->mem[a & 0xffff]; }
static uint32_t mw(const L *l, uint32_t a) { return mb(l, a) | (uint32_t)mb(l, a + 1) << 8; }
static bool is_io(uint32_t a) { return a >= 0xf0 && a <= 0xff; }
static uint16_t ld(L *l, uint16_t adr, uint8_t f) {
  const uint16_t v = emit(R, LO_LD8, adr, 0, 0, 0);
  if (v) R->op[v].f = f;
  return v;
}
static void st(L *l, uint16_t adr, uint16_t v, uint8_t f) {
  if (l->dum) { f |= kSpcDummy; l->dum = false; }
  const uint16_t i = emit(R, LO_ST8, adr, v, 0, 0);
  if (i) R->op[i].f = f;
}
/* sound RAM as it is (RAM[a]) */
static uint16_t ldraw(L *l, uint16_t adr) { return ld(l, adr, kLiftOpWram | kSpcRaw); }
/* a fixed address */
static uint16_t ldc(L *l, uint32_t a) {
  a &= 0xffff;
  return ld(l, K(l, a), is_io(a) || a >= 0xffc0 ? 0 : (kLiftOpWram | kSpcRaw));
}
static void stc(L *l, uint32_t a, uint16_t v) {
  a &= 0xffff;
  if (is_io(a)) { st(l, K(l, a), v, 0); return; }
  l->s->const_store[a] = 1;
  const bool nocode = l->s->live[a] || !(l->s->lines[a >> 8] & (1u << ((a >> 5) & 7)));
  st(l, K(l, a), v, (uint8_t)(kLiftOpWram | (nocode ? kSpcNoCode : 0)));
  if (!nocode) l->chk = true;
}
/* An address or a value for one. */
typedef struct { bool k; uint32_t a; uint16_t v; } Ea;
static uint16_t rdE(L *l, Ea e) { return e.k ? ldc(l, e.a) : ld(l, e.v, 0); }
static void wrE(L *l, Ea e, uint16_t v) {
  if (e.k) { stc(l, e.a, v); return; }
  st(l, e.v, v, 0);
  l->chk = true;
}
/* An immediate operand: the byte, or sound RAM there if the driver changes it. */
static uint16_t imm(L *l, uint32_t a) {
  a &= 0xffff;
  if (l->s->live[a]) { if (l->nused < 4) l->used[l->nused++] = a; return ldraw(l, K(l, a)); }
  return K(l, mb(l, a));
}
static Ea absw(L *l, uint32_t a) {
  Ea e = { true, 0, 0 };
  a &= 0xffff;
  if (l->s->live[a] || l->s->live[(a + 1) & 0xffff]) {
    if (l->nused < 3) { l->used[l->nused++] = a; l->used[l->nused++] = (a + 1) & 0xffff; }
    e.k = false;
    const uint16_t lo = ldraw(l, K(l, a)), hi = ldraw(l, K(l, (a + 1) & 0xffff));
    e.v = OR(l, lo, SHL(l, hi, 8));
  } else e.a = mw(l, a);
  return e;
}
static uint32_t dp(const L *l, uint32_t d) { return (d & 0xff) | (l->p ? 0x100 : 0); }
enum { M_D, M_DX, M_DY, M_ABS, M_ABX, M_ABY, M_IX, M_IY, M_IDX, M_IDY, M_IMM };
/* The address for a mode whose operand starts at pc; *n: its operand bytes. */
static Ea ea(L *l, int mode, uint32_t pc, uint32_t *n) {
  Ea e = { false, 0, 0 };
  const uint32_t d = mb(l, pc), page = l->p ? 0x100 : 0;
  *n = 1;
  switch (mode) {
    case M_D: e.k = true; e.a = dp(l, d); break;
    case M_DX: e.v = ORK(l, B8(l, ADD(l, K(l, d), CUR(SR_X))), page); break;
    case M_DY: e.v = ORK(l, B8(l, ADD(l, K(l, d), CUR(SR_Y))), page); break;
    case M_ABS: e = absw(l, pc); *n = 2; break;
    case M_ABX: case M_ABY: {
      const Ea b = absw(l, pc);
      *n = 2;
      e.v = ANDK(l, ADD(l, b.k ? K(l, b.a) : b.v, CUR(mode == M_ABX ? SR_X : SR_Y)), 0xffff);
      break;
    }
    case M_IX: e.v = ORK(l, CUR(SR_X), page); *n = 0; break;
    case M_IY: e.v = ORK(l, CUR(SR_Y), page); *n = 0; break;
    case M_IDX: {
      const uint16_t lo = ldraw(l, ORK(l, B8(l, ADD(l, K(l, d), CUR(SR_X))), page));
      const uint16_t hi = ldraw(l, ORK(l, B8(l, ADD(l, K(l, d + 1), CUR(SR_X))), page));
      e.v = OR(l, lo, SHL(l, hi, 8));
      break;
    }
    case M_IDY: {
      const uint16_t lo = ldraw(l, K(l, dp(l, d))), hi = ldraw(l, K(l, dp(l, d + 1)));
      e.v = ANDK(l, ADD(l, OR(l, lo, SHL(l, hi, 8)), CUR(SR_Y)), 0xffff);
      break;
    }
    default: l->bad = true; break;
  }
  return e;
}
static void setzn(L *l, uint16_t v) {   /* v: a byte value */
  CUR(SR_Z) = EQ0(l, B8(l, v));
  CUR(SR_N) = BIT(l, v, 7);
}
static void sp_move(L *l, uint32_t by) {
  l->sp_delta = (l->sp_delta + by) & 0xff;
  CUR(SR_SP) = l->sp_delta ? B8(l, ADDK(l, l->sp_base, l->sp_delta)) : l->sp_base;
}
static void push(L *l, uint16_t v) {
  st(l, ORK(l, CUR(SR_SP), 0x100), v, kLiftOpWram | kSpcRaw | kSpcNoCode);
  if (g_liftspc_plant != 3) sp_move(l, 0xff);
}
static uint16_t pop(L *l) {
  sp_move(l, 1);
  return ldraw(l, ORK(l, CUR(SR_SP), 0x100));
}
/* dst n= val (n: OR AND EOR CMP ADC SBC); the result, or 0 for CMP */
static uint16_t alu(L *l, uint32_t n, uint16_t dst, uint16_t val) {
  uint16_t t;
  switch (n) {
    case 0: t = OR(l, dst, val); setzn(l, t); return t;
    case 1: t = AND(l, dst, val); setzn(l, t); return t;
    case 2: t = XOR(l, dst, val); setzn(l, t); return t;
    case 3: {
      const uint16_t r = ADDK(l, ADD(l, dst, XORK(l, val, 0xff)), 1);
      CUR(SR_C) = GEUK(l, r, 0x100);
      setzn(l, B8(l, r));
      return 0;
    }
    default: {
      const uint16_t u = n == 4 ? val : XORK(l, val, 0xff);
      const uint16_t r = g_liftspc_plant == 1 && n == 4 ? ADD(l, dst, u) : ADD(l, ADD(l, dst, u), CUR(SR_C));
      CUR(SR_V) = BIT(l, AND(l, XOR(l, dst, r), XOR(l, u, r)), 7);
      CUR(SR_C) = GEUK(l, r, 0x100);
      t = B8(l, r);
      setzn(l, t);
      return t;
    }
  }
}
static uint16_t shift(L *l, uint32_t k, uint16_t v) {
  uint16_t t;
  switch (k) {
    case 0: t = B8(l, SHL(l, v, 1)); CUR(SR_C) = BIT(l, v, 7); break;
    case 1: t = B8(l, OR(l, SHL(l, v, 1), CUR(SR_C))); CUR(SR_C) = BIT(l, v, 7); break;
    case 2: t = SHR(l, v, 1); CUR(SR_C) = ANDK(l, v, 1); break;
    default: t = OR(l, SHR(l, v, 1), SHL(l, CUR(SR_C), 7)); CUR(SR_C) = ANDK(l, v, 1); break;
  }
  setzn(l, t);
  return t;
}
static uint32_t rel(const L *l, uint32_t at) {
  const uint32_t v = mb(l, at);
  return (at + 1 + (v > 127 ? v - 256 : v)) & 0xffff;
}

/* ---------------------------------------------------------- one instruction */
/* What ends an instruction that is not plain. */
typedef struct { int kind; uint16_t cond; uint32_t target; uint16_t val; } Ctl;
enum { C_NONE, C_BR, C_JMP, C_CALL, C_RET, C_TAB };

static int mode_alu(uint32_t lo5) {
  switch (lo5) {
    case 0x04: return M_D; case 0x05: return M_ABS; case 0x06: return M_IX; case 0x07: return M_IDX;
    case 0x08: return M_IMM; case 0x14: return M_DX; case 0x15: return M_ABX; case 0x16: return M_ABY;
    case 0x17: return M_IDY; default: return -1;
  }
}
/* MOV reg,mem / MOV mem,reg: the register and the mode, or false */
static bool mode_mov(uint32_t o, bool *store, int *reg, int *mode) {
  static const struct { uint8_t o, st, reg, mode; } t[] = {
    {0xe4, 0, SR_A, M_D}, {0xe5, 0, SR_A, M_ABS}, {0xe6, 0, SR_A, M_IX}, {0xe7, 0, SR_A, M_IDX}, {0xf4, 0, SR_A, M_DX},
    {0xf5, 0, SR_A, M_ABX}, {0xf6, 0, SR_A, M_ABY}, {0xf7, 0, SR_A, M_IDY},
    {0xf8, 0, SR_X, M_D}, {0xe9, 0, SR_X, M_ABS}, {0xf9, 0, SR_X, M_DY},
    {0xeb, 0, SR_Y, M_D}, {0xec, 0, SR_Y, M_ABS}, {0xfb, 0, SR_Y, M_DX},
    {0xc4, 1, SR_A, M_D}, {0xc5, 1, SR_A, M_ABS}, {0xc6, 1, SR_A, M_IX}, {0xc7, 1, SR_A, M_IDX}, {0xd4, 1, SR_A, M_DX},
    {0xd5, 1, SR_A, M_ABX}, {0xd6, 1, SR_A, M_ABY}, {0xd7, 1, SR_A, M_IDY},
    {0xd8, 1, SR_X, M_D}, {0xc9, 1, SR_X, M_ABS}, {0xd9, 1, SR_X, M_DY},
    {0xcb, 1, SR_Y, M_D}, {0xcc, 1, SR_Y, M_ABS}, {0xdb, 1, SR_Y, M_DX} };
  for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
    if (t[i].o == o) { *store = t[i].st; *reg = t[i].reg; *mode = t[i].mode; return true; }
  return false;
}

/* Returns the instruction's length; l->bad if it is not taken. */
static uint32_t insn(L *l, uint32_t pc, Ctl *ctl) {
  const uint32_t o = mb(l, pc), hi = o >> 4, lo = o & 15, lo5 = o & 0x1f, page = l->p ? 0x100 : 0;
  uint32_t n;
  ctl->kind = C_NONE;
  /* the ALU families */
  if (mode_alu(lo5) >= 0 && (o >> 5) < 6) {
    const int mode = mode_alu(lo5);
    uint16_t val;
    if (mode == M_IMM) { val = imm(l, pc + 1); n = 1; }
    else { const Ea e = ea(l, mode, pc + 1, &n); val = rdE(l, e); }
    const uint16_t t = alu(l, o >> 5, CUR(SR_A), val);
    if (t) CUR(SR_A) = t;
    return 1 + n;
  }
  if ((lo5 == 0x09 || lo5 == 0x18 || lo5 == 0x19) && (o >> 5) < 6) {
    Ea d, s = { true, 0, 0 };
    uint32_t len = 3;
    uint16_t dv, sv;
    if (lo5 == 0x09) { s.a = dp(l, mb(l, pc + 1)); d.k = true; d.a = dp(l, mb(l, pc + 2)); d.v = 0; dv = rdE(l, d); sv = rdE(l, s); }
    else if (lo5 == 0x18) { d.k = true; d.a = dp(l, mb(l, pc + 2)); d.v = 0; dv = rdE(l, d); sv = imm(l, pc + 1); }
    else { d = ea(l, M_IX, pc, &n); s = ea(l, M_IY, pc, &n); dv = rdE(l, d); sv = rdE(l, s); len = 1; }
    const uint16_t t = alu(l, o >> 5, dv, sv);
    if (t) wrE(l, d, t);
    return len;
  }
  /* shifts */
  if (((o & 0x9f) == 0x0b || (o & 0x9f) == 0x0c || (o & 0x9f) == 0x1b || (o & 0x9f) == 0x1c) && o < 0x80) {
    if (lo5 == 0x1c) { CUR(SR_A) = shift(l, o >> 5, CUR(SR_A)); return 1; }
    const Ea e = ea(l, lo5 == 0x0b ? M_D : lo5 == 0x0c ? M_ABS : M_DX, pc + 1, &n);
    wrE(l, e, shift(l, o >> 5, rdE(l, e)));
    return 1 + n;
  }
  if (lo == 2) {   /* SET1, CLR1 */
    const uint32_t a = dp(l, mb(l, pc + 1)), bit = 1u << (hi >> 1);
    const uint16_t v = ldc(l, a);
    stc(l, a, hi & 1 ? ANDK(l, v, bit ^ 0xff) : ORK(l, v, bit));
    return 2;
  }
  if (lo == 3) {   /* BBS, BBC */
    const uint16_t b = BIT(l, ldc(l, dp(l, mb(l, pc + 1))), hi >> 1);
    ctl->kind = C_BR; ctl->cond = hi & 1 ? XORK(l, b, 1) : b; ctl->target = rel(l, pc + 2);
    return 3;
  }
  if (lo == 0 && (hi & 1)) {   /* BPL BMI BVC BVS BCC BCS BNE BEQ */
    static const uint8_t reg[4] = { SR_N, SR_V, SR_C, SR_Z };
    const uint16_t f = CUR(reg[hi >> 2]);
    const bool want = (hi >> 1) & 1;   /* BMI, BVS, BCS, BEQ */
    ctl->kind = C_BR; ctl->cond = want ? f : XORK(l, f, 1); ctl->target = rel(l, pc + 1);
    return 2;
  }
  uint32_t bit, wd, a;
  int reg, mode; bool store;
  if (mode_mov(o, &store, &reg, &mode)) {
    const Ea e = ea(l, mode, pc + 1, &n);
    if (store) { l->dum = true; wrE(l, e, CUR(reg)); }
    else { CUR(reg) = rdE(l, e); setzn(l, CUR(reg)); }
    return 1 + n;
  }
  switch (o) {
    case 0x2f: ctl->kind = C_JMP; ctl->target = rel(l, pc + 1); return 2;
    case 0x5f: ctl->kind = C_JMP; ctl->target = mw(l, pc + 1); return 3;
    case 0x3f:
      push(l, K(l, ((pc + 3) >> 8) & 0xff)); push(l, K(l, (pc + 3) & 0xff));
      ctl->kind = C_CALL; ctl->target = mw(l, pc + 1);
      return 3;
    case 0x6f: {
      const uint16_t pl = pop(l), ph = pop(l);
      ctl->kind = C_RET; ctl->val = OR(l, pl, SHL(l, ph, 8));
      return 1;
    }
    case 0x1f: {
      const uint32_t base = mw(l, pc + 1);
      const uint16_t pl = ldraw(l, ANDK(l, ADD(l, K(l, base), CUR(SR_X)), 0xffff));
      const uint16_t ph = ldraw(l, ANDK(l, ADD(l, K(l, base + 1), CUR(SR_X)), 0xffff));
      ctl->kind = C_TAB; ctl->val = OR(l, pl, SHL(l, ph, 8));
      return 3;
    }
    case 0x00: case 0xa0: case 0xc0: return 1;
    case 0x20: l->p = 0; return 1;
    case 0x40: l->p = 1; return 1;
    case 0x60: CUR(SR_C) = K(l, 0); return 1;
    case 0x80: CUR(SR_C) = K(l, 1); return 1;
    case 0xed: CUR(SR_C) = XORK(l, CUR(SR_C), 1); return 1;
    case 0xe0: CUR(SR_V) = K(l, 0); return 1;
    case 0x1d: case 0x3d: case 0xdc: case 0xfc: case 0x9c: case 0xbc: {
      reg = o == 0x1d || o == 0x3d ? SR_X : o == 0xdc || o == 0xfc ? SR_Y : SR_A;
      CUR(reg) = B8(l, ADDK(l, CUR(reg), o == 0x3d || o == 0xfc || o == 0xbc ? 1 : 0xff));
      setzn(l, CUR(reg));
      return 1;
    }
    case 0x5d: CUR(SR_X) = CUR(SR_A); setzn(l, CUR(SR_X)); return 1;
    case 0x7d: CUR(SR_A) = CUR(SR_X); setzn(l, CUR(SR_A)); return 1;
    case 0xdd: CUR(SR_A) = CUR(SR_Y); setzn(l, CUR(SR_A)); return 1;
    case 0xfd: CUR(SR_Y) = CUR(SR_A); setzn(l, CUR(SR_Y)); return 1;
    case 0x9d: CUR(SR_X) = CUR(SR_SP); setzn(l, CUR(SR_X)); return 1;
    case 0xbd: CUR(SR_SP) = l->sp_base = CUR(SR_X); l->sp_delta = 0; return 1;
    case 0x2d: push(l, CUR(SR_A)); return 1;
    case 0x4d: push(l, CUR(SR_X)); return 1;
    case 0x6d: push(l, CUR(SR_Y)); return 1;
    case 0xae: CUR(SR_A) = pop(l); return 1;
    case 0xce: CUR(SR_X) = pop(l); return 1;
    case 0xee: CUR(SR_Y) = pop(l); return 1;
    case 0xcf: case 0x9e: {   /* MUL YA; DIV YA,X: helpers on the registers */
      const uint16_t i = emit(R, LO_SYNC, 0, 0, snap(l), 0);
      if (i) R->op[i].f = o == 0xcf ? kSpcMul : kSpcDiv;
      CUR(SR_A) = emit(R, LO_IN, 0, 0, 0, SR_A); CUR(SR_Y) = emit(R, LO_IN, 0, 0, 0, SR_Y);
      CUR(SR_Z) = emit(R, LO_IN, 0, 0, 0, SR_Z); CUR(SR_N) = emit(R, LO_IN, 0, 0, 0, SR_N);
      if (o == 0x9e) CUR(SR_V) = emit(R, LO_IN, 0, 0, 0, SR_V);
      return 1;
    }
    case 0x9f: CUR(SR_A) = B8(l, OR(l, SHR(l, CUR(SR_A), 4), SHL(l, CUR(SR_A), 4))); setzn(l, CUR(SR_A)); return 1;
    case 0xe8: CUR(SR_A) = imm(l, pc + 1); setzn(l, CUR(SR_A)); return 2;
    case 0xcd: CUR(SR_X) = imm(l, pc + 1); setzn(l, CUR(SR_X)); return 2;
    case 0x8d: CUR(SR_Y) = imm(l, pc + 1); setzn(l, CUR(SR_Y)); return 2;
    case 0xc8: alu(l, 3, CUR(SR_X), imm(l, pc + 1)); return 2;
    case 0xad: alu(l, 3, CUR(SR_Y), imm(l, pc + 1)); return 2;
    case 0x3e: case 0x1e: case 0x7e: case 0x5e: {
      const Ea e = ea(l, o == 0x3e || o == 0x7e ? M_D : M_ABS, pc + 1, &n);
      alu(l, 3, CUR(o == 0x3e || o == 0x1e ? SR_X : SR_Y), rdE(l, e));
      return 1 + n;
    }
    case 0xfa: stc(l, dp(l, mb(l, pc + 2)), ldc(l, dp(l, mb(l, pc + 1)))); return 3;
    case 0x8f: { const uint16_t v = imm(l, pc + 1); l->dum = true; stc(l, dp(l, mb(l, pc + 2)), v); return 3; }
    case 0xaf: {
      Ea e = { false, 0, ORK(l, CUR(SR_X), page) };
      wrE(l, e, CUR(SR_A));
      CUR(SR_X) = B8(l, ADDK(l, CUR(SR_X), 1));
      return 1;
    }
    case 0xbf: {
      Ea e = { false, 0, ORK(l, CUR(SR_X), page) };
      CUR(SR_A) = rdE(l, e);
      CUR(SR_X) = B8(l, ADDK(l, CUR(SR_X), 1));
      setzn(l, CUR(SR_A));
      return 1;
    }
    case 0xab: case 0xac: case 0xbb: case 0x8b: case 0x8c: case 0x9b: {
      const Ea e = ea(l, (o & 15) == 0xc ? M_ABS : o == 0xbb || o == 0x9b ? M_DX : M_D, pc + 1, &n);
      const uint16_t t = B8(l, ADDK(l, rdE(l, e), o >= 0xab ? 1 : 0xff));
      setzn(l, t);
      wrE(l, e, t);
      return 1 + n;
    }
    case 0x2e: case 0xde: {   /* CBNE */
      const Ea e = ea(l, o == 0x2e ? M_D : M_DX, pc + 1, &n);
      ctl->kind = C_BR; ctl->cond = NE0(l, XOR(l, CUR(SR_A), rdE(l, e))); ctl->target = rel(l, pc + 2);
      return 3;
    }
    case 0x6e: {   /* DBNZ d */
      a = dp(l, mb(l, pc + 1));
      const uint16_t t = B8(l, ADDK(l, ldc(l, a), 0xff));
      stc(l, a, t);
      ctl->kind = C_BR; ctl->cond = NE0(l, t); ctl->target = rel(l, pc + 2);
      return 3;
    }
    case 0xfe:
      CUR(SR_Y) = B8(l, ADDK(l, CUR(SR_Y), 0xff));
      ctl->kind = C_BR; ctl->cond = NE0(l, CUR(SR_Y)); ctl->target = rel(l, pc + 1);
      return 2;
    case 0x0e: case 0x4e: {   /* TSET1, TCLR1 */
      a = mw(l, pc + 1);
      const uint16_t t = ldc(l, a);
      setzn(l, B8(l, ADDK(l, ADD(l, CUR(SR_A), XORK(l, t, 0xff)), 1)));
      stc(l, a, o == 0x0e ? OR(l, t, CUR(SR_A)) : AND(l, t, XORK(l, CUR(SR_A), 0xff)));
      return 3;
    }
    case 0xba: case 0xda: case 0x3a: case 0x1a: case 0x7a: case 0x9a: case 0x5a: {
      const uint32_t la = dp(l, mb(l, pc + 1)), ha = dp(l, mb(l, pc + 1) + 1);
      if (o == 0xda) { l->dum = true; stc(l, la, CUR(SR_A)); stc(l, ha, CUR(SR_Y)); return 2; }
      const uint16_t vl = ldc(l, la), vh = ldc(l, ha);
      if (o == 0xba) {
        CUR(SR_A) = vl; CUR(SR_Y) = vh;
        CUR(SR_N) = BIT(l, vh, 7); CUR(SR_Z) = EQ0(l, OR(l, vl, vh));
        return 2;
      }
      const uint16_t w = OR(l, vl, SHL(l, vh, 8));
      if (o == 0x3a || o == 0x1a) {
        const uint16_t r = ANDK(l, ADDK(l, w, o == 0x3a ? 1 : 0xffff), 0xffff);
        stc(l, la, B8(l, r)); stc(l, ha, SHR(l, r, 8));
        CUR(SR_N) = BIT(l, r, 15); CUR(SR_Z) = EQ0(l, r);
        return 2;
      }
      const uint16_t ya = OR(l, CUR(SR_A), SHL(l, CUR(SR_Y), 8));
      if (o == 0x5a) {
        const uint16_t r = ADDK(l, ADD(l, ya, XORK(l, w, 0xffff)), 1);
        CUR(SR_C) = GEUK(l, r, 0x10000);
        CUR(SR_N) = BIT(l, r, 15); CUR(SR_Z) = EQ0(l, ANDK(l, r, 0xffff));
        return 2;
      }
      const uint16_t u = o == 0x7a ? w : XORK(l, w, 0xffff);
      const uint16_t r = o == 0x7a ? ADD(l, ya, u) : ADDK(l, ADD(l, ya, u), 1);
      CUR(SR_V) = BIT(l, AND(l, XOR(l, ya, r), XOR(l, u, r)), 15);
      CUR(SR_C) = GEUK(l, r, 0x10000);
      CUR(SR_A) = B8(l, r); CUR(SR_Y) = B8(l, SHR(l, r, 8));
      CUR(SR_N) = BIT(l, CUR(SR_Y), 7); CUR(SR_Z) = EQ0(l, OR(l, CUR(SR_A), CUR(SR_Y)));
      return 2;
    }
    case 0x0a: case 0x2a: case 0x4a: case 0x6a: case 0x8a: case 0xaa: case 0xca: case 0xea: {
      wd = mw(l, pc + 1); a = wd & 0x1fff; bit = wd >> 13;
      const uint16_t m = ldc(l, a);
      if (o == 0xca) { stc(l, a, OR(l, ANDK(l, m, (1u << bit) ^ 0xff), SHL(l, CUR(SR_C), bit))); return 3; }
      if (o == 0xea) { stc(l, a, XORK(l, m, 1u << bit)); return 3; }
      const uint16_t v = BIT(l, m, bit), nv = XORK(l, v, 1);
      CUR(SR_C) = o == 0x0a ? OR(l, CUR(SR_C), v) : o == 0x2a ? OR(l, CUR(SR_C), nv) : o == 0x4a ? AND(l, CUR(SR_C), v) :
                  o == 0x6a ? AND(l, CUR(SR_C), nv) : o == 0x8a ? XOR(l, CUR(SR_C), v) : v;
      return 3;
    }
    default: break;
  }
  l->bad = true;
  return 1;
}

uint32_t liftspc_region(LiftRegion *r, uint32_t key, const SpcLiftSrc *s) {
  L ls, *l = &ls;
  memset(l, 0, sizeof *l);
  l->r = r; l->s = s;
  r->n = r->nsnap = r->ninsn = 0; r->overflow = false;
  r->pc0 = key;
  emit(r, LO_NOP, 0, 0, 0, 0);   /* (value 0 is no value) */
  for (int k = 0; k < LR_COUNT; k++) r->cur[k] = emit(r, kSpcRegs >> k & 1 ? LO_IN : LO_CONST, 0, 0, 0, kSpcRegs >> k & 1 ? (uint32_t)k : 0);
  uint32_t pc = key & 0xffff;
  l->p = key >> 16 & 1;
  l->sp_base = r->cur[SR_SP];
  for (;;) {
    const uint32_t k = pc | l->p << 16;
    if (r->ninsn && (s->stop[k] || r->ninsn >= s->maxinsns || r->ninsn >= kLiftMaxInsns ||
                     r->n + 200 > kLiftMaxOps || r->nsnap + 8 > kLiftMaxSnaps)) {
      emit(r, LO_END, 0, 0, snap(l), k);
      break;
    }
    /* the state before the instruction, to go back to if it is not taken */
    const uint32_t n0 = r->n, s0 = r->nsnap, p0 = l->p, d0 = l->sp_delta;
    const uint16_t b0 = l->sp_base;
    uint16_t cur0[LR_COUNT];
    memcpy(cur0, r->cur, sizeof cur0);
    Ctl ctl = { C_NONE, 0, 0, 0 };
    l->chk = l->bad = false; l->nused = 0;
    uint32_t len = 0;
    if (s->lenient_low && pc < 0x200) l->bad = true;
    else len = insn(l, pc, &ctl);
    /* an operand byte the driver changes, read as a constant: not taken */
    for (uint32_t i = 1; i < len && !l->bad; i++) {
      const uint32_t a = (pc + i) & 0xffff;
      bool used = false;
      for (uint32_t u = 0; u < l->nused; u++) used |= l->used[u] == a;
      if (s->live[a] && !used) l->bad = true;
    }
    if (l->bad || r->overflow) {
      r->n = n0; r->nsnap = s0; l->p = p0; r->overflow = false;
      l->sp_base = b0; l->sp_delta = d0;
      memcpy(r->cur, cur0, sizeof cur0);
      const uint16_t e = emit(r, LO_END, 0, 0, snap(l), k);
      r->op[e].f = kSpcLost;
      break;
    }
    for (uint32_t i = 0; i < len; i++) s->code[(pc + i) & 0xffff] = 1;
    s->starts[pc] = 1;
    r->insn_pc[r->ninsn++] = k;
    const uint32_t next = ((pc + len) & 0xffff) | l->p << 16, pbit = l->p << 16;
    const uint32_t cyc = s->cycles[mb(l, pc)];
    if (ctl.kind == C_TAB) {
      const uint16_t j = emit(r, LO_JUMP, ctl.val, 0, 0, k);
      r->op[j].b = (uint16_t)cyc;
      /* (the snapshot is the state before the jump: it has changed nothing) */
      r->op[j].c = snap(l);
      break;
    }
    emit(r, LO_CYC, K(l, cyc), 0, 0, 0);
    if (l->chk) {
      /* A store that may have changed the driver's code: the SPC700 goes
       * on after the instruction (at the branch's target if it is taken). */
      const uint16_t d = emit(r, LO_IN, 0, 0, 0, SR_DIRTY);
      if (ctl.kind == C_BR) {
        const uint16_t x = emit(r, LO_EXITIF, AND(l, d, ctl.cond), 2, 0, ctl.target | pbit);
        r->op[x].c = snap(l); r->op[x].f = kSpcLost;
      }
      const uint16_t x = emit(r, LO_EXITIF, d, 0, 0, ctl.kind == C_JMP ? (ctl.target | pbit) : next);
      r->op[x].c = snap(l); r->op[x].f = kSpcLost;
    }
    if (ctl.kind == C_BR) {
      const uint16_t x = emit(r, LO_EXITIF, ctl.cond, g_liftspc_plant == 2 ? 0 : 2, 0, ctl.target | pbit);
      r->op[x].c = snap(l);
    } else if (ctl.kind == C_JMP) {
      emit(r, LO_END, 0, 0, snap(l), ctl.target | pbit);
      break;
    } else if (ctl.kind == C_CALL) {
      const uint16_t j = emit(r, LO_JUMP, K(l, ctl.target | pbit), 0, 0, next);
      r->op[j].f = kLiftOpCall; r->op[j].c = snap(l);
      break;
    } else if (ctl.kind == C_RET) {
      const uint16_t j = emit(r, LO_JUMP, ctl.val, 0, 0, k);
      r->op[j].f = kLiftOpRet; r->op[j].c = snap(l);
      break;
    }
    pc = next & 0xffff;
  }
  return r->ninsn;
}
