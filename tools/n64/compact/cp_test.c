/* The compact interpreter against the reference, on the host: the same
 * source the N64 build compiles (runner/src/snes/compact816.inc), run on a
 * game's own code from its coverage, from random registers and memory, and
 * compared with interp816 run for as many instructions.
 *
 *   cp_test ROM cov.bin [N] [SEED]
 *
 * Compared: registers, flags, pc, the last pc, the clock, every WRAM byte,
 * hardware accesses in order with the clock each instruction started at,
 * the write count, the answers asked of the progress rule, and that a run
 * leaves after exactly the instruction that uses up the time. It also says
 * which handlers no test reached. Nothing of the game is printed but
 * addresses. A tool: no output of it is committed. */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "interp816.h"
typedef uint8_t uint8; typedef uint16_t uint16;

static uint8_t *g_rom; static uint32_t g_romsize; static uint8_t *g_cov;
uint8_t g_ram[0x20000 + 0x600000];
#define arena g_ram      /* WRAM, then the ROM: the entries' 32-bit addresses are offsets here */
#define ram_c arena
static uint8_t ram_r[0x20000];
uint8_t *g_cpu_fast_read_page[2048];
#define pages g_cpu_fast_read_page
static uint8_t g_memsel, memsel_r;

static int32_t rom_off(uint32_t a) {           /* LoROM, as the test games */
  const uint32_t b = a >> 16 & 0xff, o = a & 0xffff;
  if (b == 0x7e || b == 0x7f || o < 0x8000 || (b & 0x7f) >= 0x70) return -1;
  return (int32_t)(((b & 0x7f) << 15 | (o & 0x7fff)) % g_romsize);
}
static int32_t wram_off(uint32_t a) {
  if (a >= 0x7e0000 && a < 0x800000) return (int32_t)(a - 0x7e0000);
  return !(a & 0x400000) && (a & 0xffff) < 0x2000 ? (int32_t)(a & 0x1fff) : -1;
}
static uint32_t speed(uint32_t adr, uint8_t fast) {   /* cpu_region_speed_inline */
  const uint8_t bank = (uint8_t)(adr >> 16); const uint16_t a = (uint16_t)adr;
  if (bank >= 0x40 && bank <= 0x7f) return 8;
  if (bank >= 0xc0) return fast ? 6 : 8;
  if (a >= 0x8000) return bank <= 0x3f ? 8 : fast ? 6 : 8;
  return a < 0x2000 ? 8 : a < 0x4000 ? 6 : a < 0x4200 ? 12 : a < 0x6000 ? 6 : 8;
}

/* hardware: a value from the address and the access's number; writes logged */
typedef struct { uint32_t a, v; int64_t t; } Acc;
enum { MAXLOG = 1 << 15 };
typedef struct { Acc log[MAXLOG]; uint32_t n; uint8_t *ram; uint8_t *fast; uint32_t cyc, master; int64_t t; uint32_t epoch; } Side;
static Side SC = { .ram = ram_c, .fast = &g_memsel }, SR = { .ram = ram_r, .fast = &memsel_r };
static uint32_t g_seed;
static uint32_t mix(uint32_t x) { x ^= g_seed; x *= 0x9E3779B1u; x ^= x >> 15; x *= 0x85EBCA77u; return x ^ x >> 13; }
static void logacc(Side *s, uint32_t a, uint32_t v) { if (s->n < MAXLOG) s->log[s->n] = (Acc){ a, v, s->t }; s->n++; }
static uint8_t rd(void *ctx, uint32_t a) {
  Side *s = ctx; a &= 0xffffff; s->cyc++; s->master += speed(a, *s->fast);
  const int32_t w = wram_off(a), r = rom_off(a);
  if (w >= 0) return s->ram[w];
  if (r >= 0) return g_rom[r];
  const uint8_t v = (uint8_t)mix(a * 31 + s->n); logacc(s, a, v | 0x100u); return v;
}
static void wr(void *ctx, uint32_t a, uint8_t v) {
  Side *s = ctx; a &= 0xffffff; s->cyc++; s->master += speed(a, *s->fast);
  const int32_t w = wram_off(a);
  if (w >= 0) { s->ram[w] = v; s->epoch++; return; }
  logacc(s, a, v);
  /* The ROM's speed: any write to $4200-$43FF sets it here, not only $420D,
   * which random addresses hardly ever name. */
  if (!(a & 0x400000) && (a & 0xfe00) == 0x4200) *s->fast = v & 1;
}
static int step(Interp816 *c, Side *s) {
  s->cyc = s->master = 0;
  int cy = interp816_runOpcode(c); if (cy <= 0) cy = 1;
  return (int)(s->master + ((unsigned)cy > s->cyc ? (unsigned)cy - s->cyc : 0) * 6u);
}

/* (the test's own, not the code's) */
static bool is_back(uint32_t from, uint32_t to) { return (from >> 16) != (to >> 16) || (to & 0xffff) <= (from & 0xffff); }

/* the names compact816.inc is written in */
#define C8_HOST 1
#ifndef C8_ASM
#define C8_ASM 0   /* 1: the assembly (asm.sh) */
#endif
#if !C8_ASM
typedef uint32_t C8H;
#else
typedef uint16_t C8H;
#endif
typedef struct { uint16_t a, x, y, s, d, pc; uint8_t db, pb, mxid, v, c; uint32_t nz; } Regs;
static Regs R;
#if !C8_ASM
static uint32_t cpu_A(void) { return R.a; } static uint32_t cpu_X(void) { return R.x; } static uint32_t cpu_Y(void) { return R.y; }
static uint32_t cpu_S(void) { return R.s; } static uint32_t cpu_D(void) { return R.d; } static uint32_t cpu_DB(void) { return R.db; }
static uint32_t cpu_PB(void) { return R.pb; } static uint32_t cpu_nz(void) { return R.nz; } static uint32_t cpu_P_mxid(void) { return R.mxid; }
static uint32_t cpu_flag_V(void) { return R.v; } static uint32_t cpu_flag_C(void) { return R.c; } static uint32_t cpu_flag_D(void) { return R.mxid >> 3 & 1; }
static uint32_t cpu_mx(void) { return R.mxid >> 4 & 3; }
static void cpu_set_A(uint16_t v) { R.a = v; } static void cpu_set_X(uint16_t v) { R.x = v; } static void cpu_set_Y(uint16_t v) { R.y = v; }
static void cpu_set_S(uint16_t v) { R.s = v; } static void cpu_set_DB(uint8_t v) { R.db = v; } static void cpu_set_PB(uint8_t v) { R.pb = v; }
static void cpu_set_flag_V(uint8_t v) { R.v = v; } static void cpu_set_flag_C(uint8_t v) { if (v > 1) { fprintf(stderr, "carry is %u\n", v); abort(); } R.c = v; }
static void cpu_set_P_mxid(uint32_t v) { R.mxid = (uint8_t)v; }
#define PULL() ((void)0)
#define PUSH() ((void)0)
#else   /* the registers in the FPU registers the assembly has them in (fpu_slots.h); R: a copy */
#define FR(name, slot) register uint32_t f_##name __asm__(slot); static uint32_t cpu_##name(void) { uint32_t v = f_##name; __asm__("" : "+r"(v)); return v; } \
  static void cpu_set_##name(uint32_t v) { __asm__("" : "+r"(v)); f_##name = v; }
#include "fpu_slots.h"
FR(A, FPU_CPU_A) FR(X, FPU_CPU_X) FR(Y, FPU_CPU_Y) FR(S, FPU_CPU_S) FR(D, FPU_CPU_D) FR(DB, FPU_CPU_DB) FR(PB, FPU_CPU_PB) FR(P_mxid, FPU_CPU_P_MXID)
FR(nz, FPU_CPU_NZ) FR(flag_C, FPU_CPU_C) FR(flag_V, FPU_CPU_V)
static uint32_t cpu_flag_D(void) { return cpu_P_mxid() >> 3 & 1; } static uint32_t cpu_mx(void) { return cpu_P_mxid() >> 4 & 3; }
static void PULL(void) { R.a = cpu_A(); R.x = cpu_X(); R.y = cpu_Y(); R.s = cpu_S(); R.d = cpu_D(); R.db = cpu_DB(); R.pb = cpu_PB(); R.mxid = cpu_P_mxid(); R.nz = cpu_nz(); R.c = cpu_flag_C(); R.v = cpu_flag_V(); }
static void PUSH(void) { cpu_set_A(R.a); cpu_set_X(R.x); cpu_set_Y(R.y); cpu_set_S(R.s); cpu_set_D(R.d); cpu_set_DB(R.db); cpu_set_PB(R.pb); cpu_set_P_mxid(R.mxid); cpu_set_nz(R.nz); cpu_set_flag_C(R.c); cpu_set_flag_V(R.v); }
#endif
#if C8_ASM
#define C8_SET_NZ(v) cpu_set_nz(v)
#else
#define C8_SET_NZ(v) (R.nz = (v))
#endif
#define C8_STEP_PC() R.pc
#define C8_RAM ram_c
#define C8_PAGE(a) (pages[(a) >> 13])
#define C8_SPEED(a) speed(a, g_memsel)
#define C8_FAST() g_memsel
#if C8_ASM
#define C8_K(p) ((uint32_t)(uintptr_t)(p))
#define C8_P(k) ((uint8_t *)(uintptr_t)(k))
#define C8_OK(p) ((uint32_t)(uintptr_t)(p))
#define C8_OP(k) ((C8Op *)(uintptr_t)(k))
#else
#define C8_K(p) ((uint32_t)((const uint8_t *)(p) - arena))
#define C8_P(k) (arena + (k))
#define C8_OK(p) ((uint32_t)((p) - s_c8_ops) + 16u)
#define C8_OP(k) (&s_c8_ops[(k) - 16u])
#endif
#define C8_EPOCH(n) (SC.epoch += (n))
static uint32_t c8_back(uint32_t t, uint32_t a, uint32_t x, uint32_t y);
#define C8_BACK(t, a, x, y) (g_backn[g_nback & 0xffff] = n, c8_back(t, a, x, y))   /* (n: the instructions run so far) */
static uint32_t g_quiet_bad, g_resume_bad; uint32_t g_nback, g_backlog[1 << 16], g_backn[1 << 16]; static uint32_t g_nreg;
static uint32_t c8_reg(uint32_t k, uint32_t v, uint32_t fetch, uint32_t latch);
static uint32_t g_ret_limit;
#define C8_RET_LIMIT g_ret_limit
#define C8_IND_OK(pc24, op) c8_ind_ok(pc24, op)
static uint32_t g_hit[1 << 20];
#define C8_HIT(h) (g_hit[h]++)
#define C8_FN
#define C8_STEP_FN
#define C8_BSS
static int64_t s_c8_left, g_budget;
static int c8_ind_ok(uint32_t pc24, uint32_t op);
static void c8_step(uint32_t pc24, uint32_t adr, int w);
extern const uint8_t cyclesPerOpcode[256];
#include "jit_decode.gen.inc"   /* (cut from jit816.inc by run.sh: one table for both) */
#include "compact816.inc"

/* the progress rule, with a table for each side */
typedef struct { uint32_t fp, n; } BackLap;
uint32_t s_port_head_mask; BackLap s_lean_back[16]; static BackLap back_r[16];
static uint32_t rule(BackLap *tab, uint32_t t, uint32_t a, uint32_t x, uint32_t y) {
  if (s_port_head_mask >> (t & 31) & 1) return 0;
  const uint32_t fp = t * 0x9E3779B1u ^ (a & 0xffff) ^ (x & 0xffff) << 8 ^ (y & 0xffff) << 16;
  BackLap *const l = &tab[(t ^ t >> 4) & 15];
  if (l->fp != fp) { l->fp = fp; l->n = 0; return 1; }
  if (l->n < 4) { l->n++; return 1; }
  return 0;
}
static uint32_t c8_back(uint32_t t, uint32_t a, uint32_t x, uint32_t y) { g_backlog[g_nback++ & 0xffff] = t; return rule(s_lean_back, t, a, x, y); }
static uint32_t c8_reg(uint32_t k, uint32_t v, uint32_t fetch, uint32_t latch) {
  const uint32_t adr = k & 0xffffff, w = k >> 30 & 1; const uint32_t pc = latch >> 8; (void)pc;
  SC.t = g_budget - s_c8_left; SC.cyc = 0; SC.master = fetch;
  if (c8_byte(latch >> 8) != (latch & 0xff)) g_quiet_bad++;   /* (the instruction's last byte) */
  if (k >> 31) { wr(&SC, adr, (uint8_t)v); if (w) wr(&SC, adr + 1, (uint8_t)(v >> 8)); }
  else { v = rd(&SC, adr); if (w) v |= (uint32_t)rd(&SC, adr + 1) << 8; }
  s_c8_left -= SC.master; g_nreg++; return v;
}
static int c8_ind_ok(uint32_t pc24, uint32_t op) {
  PULL();
  const uint32_t bank = pc24 & 0xff0000; uint32_t a = c8_byte(pc24 + 1) | c8_byte(pc24 + 2) << 8, b[3];
  if (op == 0xfc || op == 0x7c) a += R.x;
  for (uint32_t i = 0; i < 3; i++) {
    const uint32_t at = ((op == 0xfc || op == 0x7c) ? bank : 0) | ((a + i) & 0xffff);
    if (!C8_PAGE(at)) return 0;
    b[i] = C8_PAGE(at)[at & 0x1fff];
  }
  return c8_rom((op == 0xdc ? b[2] << 16 : bank) | b[0] | b[1] << 8);
}
static Interp816 *CI, *CR;
static void to_interp(Interp816 *c, const Regs *r) {
  c->a = r->a; c->x = r->x; c->y = r->y; c->sp = r->s; c->dp = r->d; c->db = r->db; c->k = r->pb; c->pc = r->pc;
  c->mf = r->mxid >> 5 & 1; c->xf = r->mxid >> 4 & 1; c->d = r->mxid >> 3 & 1; c->i = r->mxid >> 2 & 1; c->e = false;
  c->v = r->v; c->c = r->c; c->n = r->nz >= 0x8000; c->z = !(r->nz & 0xffff);
}
static void from_interp(Regs *r, const Interp816 *c) {
  *r = (Regs){ c->a, c->x, c->y, c->sp, c->dp, c->pc, c->db, c->k,
               (uint8_t)(c->mf << 5 | c->xf << 4 | c->d << 3 | c->i << 2), c->v, c->c, (c->n ? 0x10000u : 0) | (c->z ? 0 : 1) };
}
static void c8_step(uint32_t pc24, uint32_t adr, int w) {
  PULL();
  R.pc = (uint16_t)pc24; R.pb = (uint8_t)(pc24 >> 16) == R.pb ? R.pb : 0xEE;   /* (the bank must be right already) */
  to_interp(CI, &R);
  const uint32_t n0 = SC.n;
  SC.t = g_budget - s_c8_left;
  s_c8_left -= step(CI, &SC);
  from_interp(&R, CI); PUSH();
  /* (a register named in advance: the one access, and its direction) */
  if (adr != ~0u && (SC.n != n0 + 1 || SC.log[n0].a != adr || !(SC.log[n0].v >> 8) != !!w)) g_quiet_bad++;
}

int main(int argc, char **argv) {
  if (argc < 3) { fprintf(stderr, "usage: cp_test ROM cov.bin [N] [SEED]\n"); return 2; }
  const int N = argc > 3 ? atoi(argv[3]) : 20000; const uint32_t seed0 = argc > 4 ? (uint32_t)atoi(argv[4]) : 1;
  FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 2; }
  fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, sz % 1024 == 512 ? 512 : 0, SEEK_SET); if (sz % 1024 == 512) sz -= 512;
  g_rom = arena + 0x20000; if (sz > 0x600000) return 2;
  g_romsize = (uint32_t)fread(g_rom, 1, (size_t)sz, f); fclose(f);
  g_cov = calloc(1, 1 << 24); f = fopen(argv[2], "rb"); if (!f) { perror(argv[2]); return 2; }
  if (!fread(g_cov, 1, 1 << 24, f)) return 2; fclose(f);
  for (uint32_t p = 0; p < 2048; p++) {
    const uint32_t a = p << 13; const int32_t w = wram_off(a), r = rom_off(a);
    pages[p] = w >= 0 ? ram_c + w : r >= 0 ? g_rom + r : NULL;
  }
  uint32_t nk = 0, *keys = malloc(sizeof(uint32_t) << 22);
  for (uint32_t a = 0; a < 1u << 24; a++) for (uint32_t m = 0; m < 4; m++) if (g_cov[a] >> m & 1 && rom_off(a) >= 0) keys[nk++] = m << 24 | a;
  if (!nk) { fprintf(stderr, "no code in the coverage\n"); return 2; }
  CI = interp816_init(&SC, rd, wr); CR = interp816_init(&SR, rd, wr);
  { uint32_t u; c8_core(0, &u, &u); } c8_flush();
  const bool one = getenv("CP_ONE") != NULL;
  uint32_t bad = 0; uint64_t nasked = 0, insns = 0, empty = 0, byleft = 0; static uint8_t opseen[256], opcore[256];
  for (int t = getenv("CP_FROM") ? atoi(getenv("CP_FROM")) & ~63 : 0; t < N; t++) {   /* (memory is filled anew each 64) */
    if (getenv("CP_SAY")) fprintf(stderr, "%d\n", t);
    g_seed = seed0 * 1000003u + (uint32_t)t; uint32_t q = 0;
#define RND() mix(0x51ED270Bu * ++q)
    const uint32_t key = keys[RND() % nk];
    if (!(t % 64)) for (uint32_t i = 0; i < 0x20000; i += 4) { const uint32_t v = mix(i + 0x40000000u); memcpy(ram_c + i, &v, 4); }
    /* the stack holds returns into the code; pointers of the direct page often reach ROM or WRAM */
    for (uint32_t i = 0x100; i < 0x1f0; i += 2) { const uint32_t v = keys[RND() % nk]; ram_c[i] = (uint8_t)v; ram_c[i + 1] = (uint8_t)(v >> 8); }
    for (uint32_t i = 2; i < 0x100; i += 3) { static const uint8_t bk[8] = { 0, 0x7e, 0x7f, 0x80, 1, 5, 0x82, 0x70 }; if (RND() & 7) ram_c[i] = bk[RND() & 7]; if (RND() % 12 == 0) ram_c[i - 2] = ram_c[i - 1] = 0xff; }   /* (some at a bank's last byte) */
    memcpy(ram_r, ram_c, sizeof ram_r);
    g_memsel = memsel_r = RND() % 4 == 0;
    if (s_c8_full || g_memsel != s_c8_memsel) c8_flush();
    Regs r0 = { .a = (uint16_t)RND(), .x = (uint16_t)RND(), .y = (uint16_t)RND(), .s = (uint16_t)(RND() % 16 ? 0x140 + RND() % 0x80 : RND()), .pc = (uint16_t)key,
                .pb = (uint8_t)(key >> 16), .mxid = (uint8_t)(key >> 24 << 4 | (RND() & 1) << 2), .v = RND() & 1, .c = RND() & 1 };
    if (RND() & 1) { r0.x &= 0x1ff; r0.y &= 0x1ff; }
    if (r0.mxid & 0x10) { r0.x &= 0xff; r0.y &= 0xff; }
    const uint32_t dk = RND() % 8; r0.d = dk < 5 ? 0 : dk == 5 ? (uint16_t)(RND() & 0x1f00) : dk == 6 ? (uint16_t)(RND() & 0x1fff) : (uint16_t)RND();
    static const uint8_t dbs[8] = { 0, 0x7e, 0x7f, 0x80, 0, 2, 0x70, 0x40 }; r0.db = RND() & 3 ? dbs[RND() & 7] : r0.pb;
    r0.nz = (RND() & 1) << 16 | (RND() & 1); R = r0;
    g_ret_limit = RND() & 3 ? 0xffffffffu : 0x150 + RND() % 0x60;
    g_budget = s_c8_left = RND() & 1 ? 1 + RND() % 300 : 1 + RND() % 6000;
    if (one) g_budget = s_c8_left = 1 + RND() % 40;   /* (CP_ONE=1: an instruction or two, so that a failure names its own) */
    SC.n = SR.n = SC.epoch = SR.epoch = 0; g_nback = 0;
    s_port_head_mask = RND() & 3 ? 0 : 1u << (RND() & 31); memcpy(back_r, s_lean_back, sizeof back_r);
    PUSH();
    const uint32_t cx = c8_ctx_of(cpu_mx(), R.d, R.db); if (cx == ~0u) { continue; }
    const uint32_t i = c8_get(cx | (key & 0xffffff)); if (!i) continue;
    uint32_t to = 0, last = 0; const uint32_t steps0 = g_c8_stats[5];
    s_c8_resume = 0;
    const uint32_t n = c8_core(i, &to, &last); PULL();
    /* (the entry remembered for the next run is the one a look-up finds) */
    if (s_c8_resume && (s_c8_resume >= kC8Lists || s_c8_resume != c8_start(to) || (s_c8_key[s_c8_resume] & 0xffffff) != to || s_c8_key[s_c8_resume] >> 24 != c8_ctx_of(cpu_mx(), cpu_D(), cpu_DB()) >> 24)) g_resume_bad++;
    (void)steps0;
    if (!n) empty++;
    /* the reference: as many instructions */
    to_interp(CR, &r0); int64_t clk = 0; uint32_t rl = 0, nb = 0; const char *why = NULL;
    if (!n && s_c8_left != g_budget) why = "clock moved in an empty run";
    for (uint32_t j = 0; j < n && !why; j++) {
      const uint32_t pc = (uint32_t)CR->k << 16 | CR->pc; const uint8_t op = c8_byte(pc);
      if (clk >= g_budget) { why = "ran on past the event"; break; }
      if ((op == 0x60 || op == 0x6b) && ((CR->sp + 2u + (op == 0x6b)) & 0xffff) > g_ret_limit) { why = "return past the limit"; break; }
      if (getenv("CP_TRACE") && atoi(getenv("CP_TRACE")) == t) printf("  $%06X op %02X %02X %02X mxid %02X A %04x X %04x Y %04x S %04x D %04x DB %02x fast %d clk %lld\n", pc, op, c8_byte(pc + 1), c8_byte(pc + 2), CR->mf << 5 | CR->xf << 4 | CR->d << 3, CR->a, CR->x, CR->y, CR->sp, CR->dp, CR->db, memsel_r, (long long)clk);
#if C8_ASM
      { const uint32_t cx_ = c8_ctx_of((uint32_t)CR->mf << 1 | CR->xf, CR->dp, CR->db), e_ = cx_ == ~0u ? 0 : c8_find(cx_ | pc); if (e_) g_hit[s_c8_ops[e_].h]++; }
#endif
      SR.t = clk; opseen[op] = 1; clk += step(CR, &SR);
      const uint32_t np = (uint32_t)CR->k << 16 | CR->pc;
      const bool call = op == 0x20 || op == 0x22 || op == 0xfc || op == 0x60 || op == 0x6b;
      rl = call ? (np & 0xff0000) | ((np - 1) & 0xffff) : pc;
      /* (a short loop at a run's start need not ask) */
      const bool loop = (op == 0x80 || (op & 0x1f) == 0x10) && !((pc ^ np) & 0xff0000) && pc - np <= kC8Loop && j < 64;
      if (!call && is_back(pc, np) && clk < g_budget && !(loop && (nb >= g_nback || g_backn[nb & 0xffff] != (uint32_t)j + 1))) { if (nb >= g_nback && j + 1 == n && (s_c8_full || !c8_rom(np))) continue;   /* (no room for the target's list, or it is not ROM: left there, for the lean loop to ask) */
        if (nb >= g_nback || g_backlog[nb & 0xffff] != np || g_backn[nb & 0xffff] != (uint32_t)j + 1) { why = "progress rule not asked"; break; } nb++;
        if (!rule(back_r, np, CR->a, CR->x, CR->y) && j + 1 < n) { why = "went on against the progress rule"; break; } nasked++; }
    }
    Regs e; from_interp(&e, CR);
    if (!why && n) {
      if (e.a != R.a) why = "A"; else if (e.x != R.x) why = "X"; else if (e.y != R.y) why = "Y"; else if (e.s != R.s) why = "S"; else if (e.d != R.d) why = "D";
      else if (e.db != R.db) why = "DB"; else if (e.pb != R.pb || (to >> 16) != e.pb) why = "PB"; else if (e.pc != (to & 0xffff)) why = "pc"; else if (e.mxid != R.mxid) why = "M/X/D/I";
      else if (e.v != R.v) why = "V"; else if (e.c != R.c) why = "C"; else if ((e.nz >= 0x8000) != (R.nz >= 0x8000)) why = "N"; else if (!(e.nz & 0xffff) != !(R.nz & 0xffff)) why = "Z";
      else if (clk != g_budget - s_c8_left) why = "clock"; else if (rl != last) why = "last pc"; else if (nb != g_nback) why = "progress rule asked more"; else if (memcmp(back_r, s_lean_back, sizeof back_r)) why = "progress rule's table";
      else if (SC.epoch != SR.epoch) why = "write count";
      else if (g_memsel != memsel_r) why = "ROM speed"; else if (memcmp(ram_c, ram_r, sizeof ram_r)) why = "WRAM";
      else if (SC.n != SR.n) why = "hardware accesses' number";
      else for (uint32_t k = 0; k < SC.n && k < MAXLOG; k++) if (memcmp(&SC.log[k], &SR.log[k], sizeof(Acc))) { why = "a hardware access"; break; }
      if (!why && g_resume_bad) why = "the remembered entry";
      if (!why && g_quiet_bad) why = "a register named wrongly";
    }
    if (clk >= g_budget) byleft++;
    insns += n;
    for (uint32_t j = i; j < i + 1; j++) opcore[c8_byte(key)] |= n != 0;
    if (why) { if (bad++ < 12 || one) printf("test %d: $%06X op %02X mx %u: %s after %u (A %04x/%04x left %lld clk %lld)\n", t, key & 0xffffff, c8_byte(key & 0xffffff), key >> 24, why, n, R.a, e.a, (long long)s_c8_left, (long long)clk); g_quiet_bad = g_resume_bad = 0; memcpy(ram_r, ram_c, sizeof ram_r); }
  }
  uint32_t ops = 0; for (int i = 0; i < 256; i++) ops += opseen[i];
  printf("%d tests, %u failures; %llu instructions, %u by single step, %u register accesses direct, %llu loops asked, %u opcodes; %llu runs empty, %llu left at the event; %u lists, %u flushes\n",
         N, bad, (unsigned long long)insns, g_c8_stats[5], g_nreg, (unsigned long long)nasked, ops, (unsigned long long)empty, (unsigned long long)byleft, g_c8_stats[0], g_c8_stats[2]);
  uint32_t none = 0, all = 0;
  for (int i = 0; i < CH_N; i++) if (s_c8_hx[i]) { all++; if (!g_hit[s_c8_hx[i]]) { none++; printf(" x%d", i); } }
  for (int i = 0; i < CO_N; i++) for (int w = 0; w < 2; w++) for (int m = 0; m < CM_N; m++) if (s_c8_hop[i][w][m]) { all++; if (!g_hit[s_c8_hop[i][w][m]]) { none++; printf(" %d.%d.%d", i, w, m); } }
  printf("%s%u of %u handlers not reached\n", none ? "\n" : "", none, all);
  return bad != 0;
}
