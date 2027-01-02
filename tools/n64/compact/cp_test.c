/* The compact interpreter against the reference, on the host: the same
 * source the N64 build compiles (runner/src/snes/compact816.inc), run on a
 * game's own code, from random registers and memory, and
 * compared with interp816 run for as many instructions.
 *
 *   cp_test ROM [N] [SEED]
 *
 * The code is what a walk from the ROM's vectors reaches (find_code): calls,
 * branches and jumps to fixed addresses, and the tables of JMP and JSR (a,X).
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

static uint8_t *g_rom; static uint32_t g_romsize; static uint8_t *g_cov;   /* by address: bit m, code there with M and X as m's bits 1 and 0 */
uint8_t g_ram[0x20000 + 0x600000];
#define arena g_ram      /* WRAM, then the ROM */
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
/* $4212 by the clock at the instruction's start: three bits, each with a
 * period of its own; not logged, since a wait's laps can be skipped */
static uint32_t hv_change(uint32_t bit, int64_t t) { const int64_t p = bit == 7 ? 700 + mix(71) % 6000 : bit == 6 ? 340 + mix(61) % 700 : 200 + mix(1) % 3000, o = t + mix(bit + 99) % 5000; return (uint32_t)(p - o % p); }
static uint32_t hv_bit(uint32_t bit, int64_t t) { const int64_t p = bit == 7 ? 700 + mix(71) % 6000 : bit == 6 ? 340 + mix(61) % 700 : 200 + mix(1) % 3000, o = t + mix(bit + 99) % 5000; return (uint32_t)(o / p & 1); }
/* a sound port's value by the clock: one of a few, for a while each; not logged */
static uint8_t g_pv[4][4];
static uint32_t port_per(uint32_t p) { return 60 + mix(p + 200) % 4000; }
static uint32_t port_off(uint32_t p) { return mix(p + 300) % 5000; }
static uint8_t port_val(uint32_t p, int64_t t) { return g_pv[p][mix((uint32_t)((t + port_off(p)) / port_per(p)) * 7 + p + 400) & 3]; }
static bool is_port(uint32_t a) { return !(a & 0x400000) && (a & 0xffff) >= 0x2140 && (a & 0xffff) < 0x2180; }
/* registers a write to which moves no event, said again in the test's own words */
static bool c8_io_still(uint32_t a) { const uint32_t o = a & 0xffff; return !(a & 0x400000) && ((o >> 8 == 0x21 && o != 0x2133 && (o & 0xc0) != 0x40 && o < 0x2184) || (o >= 0x4202 && o <= 0x4206) || (o >> 7 == 0x86)); }
static bool is_hv(uint32_t a) { return !(a & 0x400000) && (a & 0xffff) == 0x4212; }
static void logacc(Side *s, uint32_t a, uint32_t v) { if (s->n < MAXLOG) s->log[s->n] = (Acc){ a, v, s->t }; s->n++; }
static uint32_t a_now(const Side *s);
/* A DMA channel's registers that only keep a value, for each side: written by
 * the test's own list here, by the code through a pointer (c8_dma_field); not
 * logged, compared at the end. */
typedef struct { uint8_t bAdr; uint16_t aAdr; uint8_t aBank; uint16_t size; uint8_t indBank; uint16_t tableAdr; uint8_t repCount; } DmaChannel;
static DmaChannel dma_c[8], dma_r[8];
static bool is_dma(uint32_t a) { return !(a & 0x400000) && (a & 0xff80) == 0x4300 && (a & 15) >= 1 && (a & 15) <= 10; }
static void dma_put(DmaChannel *d, uint32_t a, uint8_t v) {
  d += a >> 4 & 7;
#define LO(f) d->f = (uint16_t)((d->f & 0xff00) | v)
#define HI(f) d->f = (uint16_t)((d->f & 0xff) | v << 8)
  switch (a & 15) { case 1: d->bAdr = v; break; case 2: LO(aAdr); break; case 3: HI(aAdr); break; case 4: d->aBank = v; break; case 5: LO(size); break; case 6: HI(size); break;
                    case 7: d->indBank = v; break; case 8: LO(tableAdr); break; case 9: HI(tableAdr); break; case 10: d->repCount = v; break; }
}
static uint8_t rd(void *ctx, uint32_t a) {
  Side *s = ctx; a &= 0xffffff; s->cyc++; s->master += speed(a, *s->fast);
  const int32_t w = wram_off(a), r = rom_off(a);
  if (w >= 0) return s->ram[w];
  if (r >= 0) return g_rom[r];
  if (is_hv(a)) return (uint8_t)(hv_bit(7, s->t) << 7 | hv_bit(6, s->t) << 6 | hv_bit(0, s->t));
  if (is_port(a)) return port_val(a & 3, s->t);
  const uint32_t m = mix(a * 31 + s->n); const uint8_t v = m >> 8 & 3 ? (uint8_t)m : (uint8_t)(a_now(s) >> (a & 1) * 8);   /* (at times what A has, for the compares) */
  logacc(s, a, v | 0x100u); return v;
}
static void wr(void *ctx, uint32_t a, uint8_t v) {
  Side *s = ctx; a &= 0xffffff; s->cyc++; s->master += speed(a, *s->fast);
  const int32_t w = wram_off(a);
  if (w >= 0) { s->ram[w] = v; s->epoch++; return; }
  if (is_dma(a)) { dma_put(s->ram == ram_c ? dma_c : dma_r, a, v); s->epoch++; return; }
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
typedef uint16_t C8H;
typedef struct { uint16_t a, x, y, s, d, pc; uint8_t db, pb, mxid, v, c; uint32_t nz; } Regs;
static Regs R;
/* the registers in the FPU registers the assembly has them in (fpu_slots.h); R: a copy */
#define FR(name, slot) register uint32_t f_##name __asm__(slot); static uint32_t cpu_##name(void) { uint32_t v = f_##name; __asm__("" : "+r"(v)); return v; } \
  static void cpu_set_##name(uint32_t v) { __asm__("" : "+r"(v)); f_##name = v; }
#include "fpu_slots.h"
FR(A, FPU_CPU_A) FR(X, FPU_CPU_X) FR(Y, FPU_CPU_Y) FR(S, FPU_CPU_S) FR(D, FPU_CPU_D) FR(DB, FPU_CPU_DB) FR(PB, FPU_CPU_PB) FR(P_mxid, FPU_CPU_P_MXID)
FR(nz, FPU_CPU_NZ) FR(flag_C, FPU_CPU_C) FR(flag_V, FPU_CPU_V)
static uint32_t cpu_flag_D(void) { return cpu_P_mxid() >> 3 & 1; } static uint32_t cpu_mx(void) { return cpu_P_mxid() >> 4 & 3; }
static void PULL(void) { R.a = cpu_A(); R.x = cpu_X(); R.y = cpu_Y(); R.s = cpu_S(); R.d = cpu_D(); R.db = cpu_DB(); R.pb = cpu_PB(); R.mxid = cpu_P_mxid(); R.nz = cpu_nz(); R.c = cpu_flag_C(); R.v = cpu_flag_V(); }
static void PUSH(void) { cpu_set_A(R.a); cpu_set_X(R.x); cpu_set_Y(R.y); cpu_set_S(R.s); cpu_set_D(R.d); cpu_set_DB(R.db); cpu_set_PB(R.pb); cpu_set_P_mxid(R.mxid); cpu_set_nz(R.nz); cpu_set_flag_C(R.c); cpu_set_flag_V(R.v); }
#define C8_SET_NZ(v) cpu_set_nz(v)
#define C8_STEP_PC() R.pc
#define C8_RAM ram_c
#define C8_PAGE(a) (pages[(a) >> 13])
#define C8_SPEED(a) speed(a, g_memsel)
#define C8_FAST() g_memsel
#define C8_K(p) ((uint32_t)(uintptr_t)(p))
#define C8_P(k) ((uint8_t *)(uintptr_t)(k))
#define C8_EPOCH(n) (SC.epoch += (n))
static uint32_t c8_back(uint32_t t, uint32_t a, uint32_t x, uint32_t y);
#define C8_BACK(t, a, x, y) (g_backn[g_nback & 0xffff] = (uint32_t)f->left, c8_back(t, a, x, y))   /* (when: by the time left. Every instruction takes some, so that tells them apart) */
static uint32_t g_quiet_bad, g_resume_bad; uint32_t g_nback, g_backlog[1 << 16], g_backn[1 << 16]; static uint32_t g_nreg;
static uint32_t c8_reg(uint32_t k, uint32_t v, uint32_t fetch, uint32_t latch);
static void c8_regput(uint32_t k, uint32_t v, uint32_t fetch, uint32_t key);
/* the laps taken at once: the time left before and after them */
static uint32_t g_nwait; static int64_t g_waitat[4096], g_waitto[4096]; static uint64_t g_laps;
#define C8_WAITED(f, k, n) do { g_waitat[g_nwait & 4095] = s_c8_left; g_waitto[g_nwait++ & 4095] = s_c8_left - (int64_t)(k) * lap; g_laps += (k); } while (0)
static uint32_t c8_hv_work(uint32_t mask);
static uint32_t c8_port_work(uint32_t mask);
static bool s_c8_poll;
#define C8_PORT_HEAD(pc, to) ((void)0)
#define C8_PORT_RD(k, fetch, latch) c8_reg(k, 0, fetch, latch)
#define C8_PORT_WR(k, v, fetch, latch) c8_reg(k, v, fetch, latch)
#define C8_REG_PUT(k, v, fetch, key) c8_regput(k, v, fetch, key)
#define C8_DMA_CH(i) (&dma_c[i])
#define C8_POLLED() ((void)0)
#define C8_PAIR(f, br) 0   /* (tools/n64/pair tests it) */
#define C8_NOT_AHEAD() ((void)0)
static uint32_t g_ret_limit;
#define C8_RET_LIMIT g_ret_limit
#define C8_IND_OK(pc24, op) c8_ind_ok(pc24, op)
static uint32_t g_hit[1 << 20];
#define C8_FN
#define C8_STEP_FN
#define C8_BSS
static int64_t s_c8_left, g_budget;
static int c8_ind_ok(uint32_t pc24, uint32_t op);
static void c8_step(uint32_t pc24, uint32_t adr, int w);
extern const uint8_t cyclesPerOpcode[256];
#include "opcodes816.inc"
#include "compact816.inc"

/* the progress rule, with a table for each side */
typedef struct { uint32_t fp, n; } BackLap;
__attribute__((aligned(16))) uint64_t s_port_head_mask[2]; __attribute__((aligned(16))) BackLap s_lean_back[16]; static BackLap back_r[16];
static uint32_t rule(BackLap *tab, uint32_t t, uint32_t a, uint32_t x, uint32_t y) {
  if (s_port_head_mask[0] >> (t & 63) & s_port_head_mask[1] >> (t >> 6 & 63) & 1) return 0;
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
  if ((adr & 0x400000) || (adr & 0xffff) < 0x2100 || (adr & 0xffff) + w >= 0x6000) g_quiet_bad++;   /* (registers only: the N64's c8_reg knows nothing else) */
  if (k >> 31) { wr(&SC, adr, (uint8_t)v); if (w) wr(&SC, adr + 1, (uint8_t)(v >> 8)); }
  else { v = rd(&SC, adr); if (w) v |= (uint32_t)rd(&SC, adr + 1) << 8; }
  s_c8_left -= SC.master; g_nreg++; return v;
}
static void c8_regput(uint32_t k, uint32_t v, uint32_t fetch, uint32_t key) {   /* (writes only, and none that can move an event) */
  const uint32_t w = k >> 30 & 1;
  if (!(k >> 31) || is_port(k) || !c8_io_still(k) || !c8_io_still(k + w)) g_quiet_bad++;
  { const uint32_t at = (key & 0xff0000) | ((key + 2) & 0xffff); c8_reg(k, v, fetch, at << 8 | c8_byte(at)); }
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
static uint32_t a_now(const Side *s) { return s == &SR ? CR->a : cpu_A(); }   /* (a step's A is still in its home as it reads) */
static void to_interp(Interp816 *c, const Regs *r) {
  c->a = r->a; c->x = r->x; c->y = r->y; c->sp = r->s; c->dp = r->d; c->db = r->db; c->k = r->pb; c->pc = r->pc;
  c->mf = r->mxid >> 5 & 1; c->xf = r->mxid >> 4 & 1; c->d = r->mxid >> 3 & 1; c->i = r->mxid >> 2 & 1; c->e = false;
  c->v = r->v; c->c = r->c; c->n = r->nz >= 0x8000; c->z = !(r->nz & 0xffff);
}
static void from_interp(Regs *r, const Interp816 *c) {
  *r = (Regs){ c->a, c->x, c->y, c->sp, c->dp, c->pc, c->db, c->k,
               (uint8_t)(c->mf << 5 | c->xf << 4 | c->d << 3 | c->i << 2), c->v, c->c, (c->n ? 0x10000u : 0) | (c->z ? 0 : 1) };
}
static uint32_t c8_hv_work(uint32_t mask) {
  uint32_t t = ~0u;   /* from the read's instruction's start; then from its end, now */
  for (uint32_t b = 0; b < 8; b++) if (mask >> b & 1 && (b == 0 || b >= 6)) { const uint32_t d = hv_change(b, SC.t); if (d < t) t = d; }
  const int64_t w = t == ~0u ? 0 : SC.t + t - (g_budget - s_c8_left); return w > 0 ? (uint32_t)w : 0;
}
static uint32_t c8_port_work(uint32_t mask) {   /* (at times short of the change, as a run ahead is) */
  int64_t e = -1;
  for (uint32_t p = 0; p < 4; p++) if (mask >> p & 1) { const uint8_t v = port_val(p, SC.t); int64_t t = SC.t; int i = 0;
    do t += port_per(p) - (t + port_off(p)) % port_per(p); while (++i < 40 && port_val(p, t) == v); if (e < 0 || t < e) e = t; }
  const int64_t w = e - (g_budget - s_c8_left); if (mix((uint32_t)w + 5) % 8 == 0) return ~0u; if (w <= 0) return 0;
  return mix((uint32_t)w) % 4 ? (uint32_t)w : (uint32_t)w / 3;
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
  if (adr != ~0u && !is_hv(adr) && !(w && is_dma(adr)) && !(is_port(adr) && !w) && (SC.n != n0 + 1 || SC.log[n0].a != adr || !(SC.log[n0].v >> 8) != !!w)) g_quiet_bad++;
}

#define RND() mix(0x51ED270Bu * ++q)
/* Code in RAM that changes under itself: made-up code, most of whose stores,
 * pushes and block moves aim at the instructions just ahead, run by lists
 * (c8_ram_start) where there is one and by steps where not, and compared with
 * the reference after each run. Between runs a byte is changed now and then,
 * as DMA or an interrupt's handler would. */
static uint32_t ram_test(int N, uint32_t seed0) {
  static const uint8_t ops[] = {
    0x8d,0x8d,0x8d,0x8f,0x8f,0x9d,0x99,0x9f,0x85,0x95,0x91,0x92,0x87,0x97,0x81,0x83,0x93,0x9c,0x9e,0x64,0x74,0x8e,0x8c,0x86,0x84,0x96,0x94,   /* stores */
    0xee,0xce,0xfe,0xde,0xe6,0xc6,0xf6,0xd6,0x0e,0x4e,0x2e,0x6e,0x1e,0x5e,0x3e,0x7e,0x06,0x46,0x0c,0x1c,0x04,0x14,
    0x48,0xda,0x5a,0x08,0x4b,0x8b,0x0b,0x68,0xfa,0x7a,0xab,0xf4,0xd4,0x62,0x54,0x44,
    0xa9,0xa9,0xa2,0xa0,0x69,0xe9,0x29,0x09,0x49,0xc9,0xad,0xaf,0xbd,0xb9,0xa5,0xb1,0xb7,0x6d,0xcd,0xae,0xac,
    0xea,0xea,0xe8,0xc8,0xca,0x88,0x1a,0x3a,0x0a,0x4a,0xaa,0xa8,0x8a,0x98,0x18,0x38,0xeb,0xc2,0xe2,0xba,
    0xd0,0xf0,0x90,0xb0,0x10,0x80,0x4c,0x20,0x60 };
  uint32_t bad = 0; uint64_t by_list = 0, by_step = 0, pokes = 0; s_port_head_mask[0] = s_port_head_mask[1] = 0;
  for (int t = 0; t < N; t++) {
    memcpy(dma_r, dma_c, sizeof dma_r); g_seed = seed0 * 7919u + (uint32_t)t + 0x5a000000u; uint32_t q = 0;
    const uint32_t place = RND() % 4, off = place == 0 ? RND() % 0x1d00 : place == 1 ? 0x2000 + RND() % 0xd000 : place == 2 ? 0x10000 + RND() % 0xf000 : 0x100 + RND() % 0x200;
    const uint32_t bank = place == 0 || place == 3 ? (RND() & 1 ? 0 : 0x7e0000) : off >= 0x10000 ? 0x7f0000 : 0x7e0000, at = bank | (off & 0xffff);
    for (uint32_t i = 0; i < 0x20000; i += t % 32 ? 0x20000 : 4) { const uint32_t v = mix(i + 0x40000000u); memcpy(ram_c + i, &v, 4); }
    for (uint32_t i = 0; i < 0xfd; i += 3) { const uint32_t v = at + RND() % 100; ram_c[i] = (uint8_t)v; ram_c[i + 1] = (uint8_t)(v >> 8); ram_c[i + 2] = (uint8_t)(v >> 16); }
    Regs r0 = { .a = (uint16_t)RND(), .x = (uint16_t)(RND() % 24), .y = (uint16_t)(RND() % 24), .s = (uint16_t)(off < 0x1f00 && RND() & 1 ? off + 8 + RND() % 90 : 0x140 + RND() % 0x80), .pc = (uint16_t)at,
                .pb = (uint8_t)(at >> 16), .db = (uint8_t)(at >> 16), .mxid = (uint8_t)(RND() % 4 << 4), .v = RND() & 1, .c = RND() & 1, .d = RND() & 3 ? 0 : off < 0x1f00 ? (uint16_t)off : 0x40 };
    if (RND() & 1) r0.a &= 0x1f;
    for (uint32_t k = 0; k < 150;) {
      uint8_t op = ops[RND() % sizeof ops]; if ((op == 0x54 || op == 0x44) && RND() & 7) op = 0x8d;   /* (a move repeats itself: few) */
      const uint32_t aim = at + k + RND() % 28, w = (RND() & 3) ? aim - (((op & 0x1f) == 0x1d || (op & 0x1f) == 0x1e || (op & 0x1f) == 0x19 || (op & 0x1f) == 0x1f) ? r0.x : 0) : bank | (0x300 + RND() % 0x1000);
      uint8_t *const c = ram_c + off + k; const Op816 o = op816_decode(op);
      c[0] = op; c[1] = (uint8_t)w; c[2] = (uint8_t)(w >> 8); c[3] = (uint8_t)(w >> 16);
      if (o.mode == OM_IMM) c[1] = (uint8_t)(RND() & 1 ? ops[RND() % sizeof ops] : RND()), c[2] = ops[RND() % sizeof ops];   /* (what is stored is code) */
      if (op == 0x8f || ((op == 0x8d || op == 0x8e || op == 0x8c || op == 0x9c) && !(bank & 0x400000)))
        if (RND() % 8 == 0) { const uint32_t g = RND() & 1 ? 0x2100 + RND() % 0x40 : 0x4300 + RND() % 0x80; c[1] = (uint8_t)g; c[2] = (uint8_t)(g >> 8); c[3] = 0; }   /* (a register) */
      if (op == 0xc2 || op == 0xe2) c[1] = (uint8_t)(RND() & 0x31);
      if ((op & 0x1f) == 0x10 || op == 0x80) c[1] = (uint8_t)(RND() % 12);
      if (op == 0x54 || op == 0x44) c[1] = c[2] = (uint8_t)(bank >> 16);
      k += op == 0x54 || op == 0x44 || op == 0xf4 || op == 0x62 ? 3u : op == 0xd4 || op == 0xc2 || op == 0xe2 ? 2u : (uint32_t)c8_len(o, r0.mxid >> 5 & 1);
    }
    r0.nz = RND() & 1; R = r0;
    memcpy(ram_r, ram_c, sizeof ram_r);
    g_memsel = memsel_r = 0;
    if (s_c8_full || g_memsel != s_c8_memsel) c8_flush();
    SC.n = SR.n = SC.epoch = SR.epoch = 0; g_ret_limit = 0xffffffffu; memcpy(back_r, s_lean_back, sizeof back_r);
    to_interp(CR, &r0); PUSH();
    uint32_t pc = at; const char *why = NULL; int64_t clk = 0, clkr = 0; int rounds = 0; uint32_t n = 0;
    for (; rounds < 60 && !why; rounds++) {
      if (c8_wram(pc) == ~0u || cpu_flag_D()) break;
      if (RND() % 8 == 0) { const uint32_t p = c8_wram(pc) + RND() % 40; if (p < 0x20000) { ram_c[p] = ram_r[p] = RND() & 1 ? ops[RND() % sizeof ops] : (uint8_t)RND(); pokes++; } }
      const uint8_t op = c8_byte(pc);
      if (op == 0 || op == 2 || op == 0x28 || op == 0x40 || op == 0x42 || op == 0xcb || op == 0xdb || op == 0xf8 || op == 0xfb) break;   /* (left to the loops round it: BRK, COP, PLP, RTI, WDM, WAI, STP, SED, XCE) */
      if (s_c8_full) c8_flush();
      if (t & 7) s_c8_ram.debt = 0;   /* (else few lists would be made here) */
      const uint32_t i = c8_ram_start(pc); uint32_t to = pc, last; n = 0;
      if (i) { g_budget = s_c8_left = RND() & 1 ? 1 + RND() % 200 : 4000; g_nback = g_nwait = 0; n = c8_core(i, &to, &last); s_c8_resume = 0; PULL(); clk += g_budget - s_c8_left; }
      if (!n) { PULL(); R.pc = (uint16_t)pc; to_interp(CI, &R); SC.t = 0; clk += step(CI, &SC); from_interp(&R, CI); PUSH(); to = (uint32_t)R.pb << 16 | R.pc; by_step++; }
      const int64_t c0 = clkr;   /* (a run's clock starts at 0) */
      do { SR.t = clkr - c0; clkr += step(CR, &SR); by_list += n != 0; } while (clkr < clk);   /* (as many instructions as took that time) */
      Regs e; from_interp(&e, CR); PULL();
      if (((uint32_t)e.pb << 16 | e.pc) != to) why = "pc"; else if (e.a != R.a) why = "A"; else if (e.x != R.x) why = "X"; else if (e.y != R.y) why = "Y"; else if (e.s != R.s) why = "S"; else if (e.d != R.d) why = "D";
      else if (e.db != R.db) why = "DB"; else if (e.mxid != R.mxid) why = "M/X/D/I"; else if (e.v != R.v || e.c != R.c) why = "V or C"; else if ((e.nz >= 0x8000) != (R.nz >= 0x8000) || !(e.nz & 0xffff) != !(R.nz & 0xffff)) why = "N or Z";
      else if (clk != clkr) why = "clock"; else if (SC.epoch != SR.epoch) why = "write count"; else if (memcmp(ram_c, ram_r, sizeof ram_r)) why = "WRAM"; else if (SC.n != SR.n || g_memsel != memsel_r) why = "hardware accesses"; else if (memcmp(dma_c, dma_r, sizeof dma_r)) why = "a DMA channel's register";
      if (g_memsel) break;
      pc = to;
    }
    if (why && bad++ < 12) printf("RAM test %d: code at $%06X, round %d, %u by list, now at $%06X: %s\n", t, at, rounds, n, pc, why);
  }
  printf("code in RAM: %d tests, %u failures; %llu instructions by list, %llu by step, %llu bytes changed between runs; lists entered %u, made %u, made again %u, left to steps %u\n",
         N, bad, (unsigned long long)by_list, (unsigned long long)by_step, (unsigned long long)pokes, s_c8_ram.stats[0], s_c8_ram.stats[1], s_c8_ram.stats[2], s_c8_ram.stats[3]);
  return bad;
}

/* The ROM's code as far as fixed addresses lead. The widths are followed
 * through SEP and REP and taken to be the same after a call, PLP or XCE:
 * where that is wrong the walk reads bytes that are not code, which are as
 * good to test on. What only tables beside the code lead to is not found; a
 * quarter of the tests start anywhere in the ROM. */
static uint32_t rb(uint32_t a) { const int32_t o = rom_off(a); return o < 0 ? 0 : g_rom[o]; }
static uint32_t rnext(uint32_t a, uint32_t n) { return (a & 0xff0000) | ((a + n) & 0xffff); }
static uint32_t rw16(uint32_t a) { return rb(a) | rb(rnext(a, 1)) << 8; }
static uint32_t *g_todo, g_ntodo;
static void found(uint32_t a, uint32_t mx) {
  a &= 0xffffff;
  if (rom_off(a) < 0 || g_cov[a] >> mx & 1) return;
  g_cov[a] |= (uint8_t)(1u << mx); g_todo[g_ntodo++] = mx << 24 | a;
}
static void find_code(void) {
  static const uint16_t vec[] = { 0xfffc, 0xffea, 0xffee, 0xffe4, 0xffe6, 0xfffa, 0xfffe };
  g_todo = malloc(sizeof(uint32_t) << 23);   /* (at most: each ROM address under each width) */
  for (unsigned i = 0; i < sizeof vec / sizeof *vec; i++) found(rw16(vec[i]), 3);
  while (g_ntodo) {
    const uint32_t k = g_todo[--g_ntodo], a = k & 0xffffff, op = rb(a), pb = a & 0xff0000; uint32_t mx = k >> 24;
    const Op816 o = op816_decode((uint8_t)op);
    const uint32_t len = o.op == OP_NONE ? (op == 0x44 || op == 0x54 || op == 0x82 || op == 0x6c || op == 0x7c || op == 0xdc || op == 0xfc || op == 0x62 || op == 0xf4 ? 3 :
                                            op == 0x00 || op == 0x02 || op == 0x42 || op == 0xd4 ? 2 : 1)
                                         : c8_len(o, op816_x(o.op) ? mx & 1 : mx & 2);
    const uint32_t next = rnext(a, len), opd = rw16(rnext(a, 1));
    if (op == 0xe2) mx |= opd >> 4 & 3; else if (op == 0xc2) mx &= ~(opd >> 4 & 3);
    if (op == 0x00 || op == 0x02 || op == 0x40 || op == 0xdb || op == 0x60 || op == 0x6b || op == 0x6c || op == 0xdc) continue;
    if (op == 0x7c || op == 0xfc) for (uint32_t i = 0; i < 128; i++) {   /* (the table: until an entry is no ROM address) */
      const uint32_t t = rw16(pb | ((opd + 2 * i) & 0xffff)); if (opd < 0x8000 || t < 0x8000) break; found(pb | t, mx); }
    if (o.op == OP_BR || o.op == OP_BRA) found(rnext(next, (uint32_t)(int8_t)opd), mx);
    if (op == 0x82) found(rnext(next, opd), mx);
    if (op == 0x20 || op == 0x4c) found(pb | opd, mx);
    if (op == 0x22 || op == 0x5c) found(rb(rnext(a, 3)) << 16 | opd, mx);
    if (op == 0x80 || op == 0x82 || op == 0x4c || op == 0x5c || op == 0x7c) continue;
    found(next, mx);
  }
  free(g_todo);
}
int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: cp_test ROM [N] [SEED]\n"); return 2; }
  const int N = argc > 2 ? atoi(argv[2]) : 20000; const uint32_t seed0 = argc > 3 ? (uint32_t)atoi(argv[3]) : 1;
  FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 2; }
  fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, sz % 1024 == 512 ? 512 : 0, SEEK_SET); if (sz % 1024 == 512) sz -= 512;
  g_rom = arena + 0x20000; if (sz > 0x600000) return 2;
  g_romsize = (uint32_t)fread(g_rom, 1, (size_t)sz, f); fclose(f);
  g_cov = calloc(1, 1 << 24); find_code();
  for (uint32_t p = 0; p < 2048; p++) {
    const uint32_t a = p << 13; const int32_t w = wram_off(a), r = rom_off(a);
    pages[p] = w >= 0 ? ram_c + w : r >= 0 ? g_rom + r : NULL;
  }
  uint32_t nk = 0, *keys = malloc(sizeof(uint32_t) << 22);
  for (uint32_t a = 0; a < 1u << 24; a++) for (uint32_t m = 0; m < 4; m++) if (g_cov[a] >> m & 1 && rom_off(a) >= 0) keys[nk++] = m << 24 | a;
  uint32_t nwk = 0, *wkeys = malloc(sizeof(uint32_t) << 12);
  for (uint32_t i = 0; i < nk && nwk < 4096; i++) { const uint32_t a = keys[i] & 0xffffff; if (keys[i] >> 25 & 1 && (c8_byte(a) == 0xad || c8_byte(a) == 0xaf) && c8_byte(a + 1) == 0x12 && c8_byte(a + 2) == 0x42) wkeys[nwk++] = keys[i]; }
  uint32_t npk = 0, *pkeys = malloc(sizeof(uint32_t) << 12);
  for (uint32_t i = 0; i < nk && npk < 4096; i++) { const uint32_t a = keys[i] & 0xffffff, op = c8_byte(a); if ((op == 0xad || op == 0xcd || op == 0xae || op == 0xac || op == 0xec || op == 0xcc || op == 0x2c) && (c8_byte(a + 1) & 0xc0) == 0x40 && c8_byte(a + 2) == 0x21 && c8_byte(a + 3) % 32 == 16) pkeys[npk++] = keys[i]; }
  uint32_t nmk = 0, *mkeys = malloc(sizeof(uint32_t) << 12);
  for (uint32_t i = 0; i < nk && nmk < 4096; i++) { const uint32_t a = keys[i] & 0xffffff; if (c8_byte(a) == 0x44 || c8_byte(a) == 0x54) mkeys[nmk++] = keys[i]; }
  /* what remembers where it went the last time, or asks the table of returns: PLB, PLP, JSR (a,X) (too few: from any ROM byte) */
  static const uint8_t memo[3] = { 0xab, 0x28, 0xfc }; uint32_t ngk[3] = { 0 }, *gkeys[3];
  for (uint32_t m = 0; m < 3; m++) {
    gkeys[m] = malloc(sizeof(uint32_t) << 10);
    for (uint32_t i = 0; i < nk && ngk[m] < 1024; i++) if (c8_byte(keys[i] & 0xffffff) == memo[m]) gkeys[m][ngk[m]++] = keys[i];
    for (uint32_t o = 0; o < g_romsize && ngk[m] < 64; o++) if (g_rom[o] == memo[m]) gkeys[m][ngk[m]++] = (o & 3) << 24 | (o >> 15) << 16 | 0x8000 | (o & 0x7fff);
  }
  if (!nk) { fprintf(stderr, "no code found from the vectors\n"); return 2; }
  CI = interp816_init(&SC, rd, wr); CR = interp816_init(&SR, rd, wr);
  { uint32_t u; c8_core(0, &u, &u); } c8_flush();
  const bool one = getenv("CP_ONE") != NULL;
  uint32_t bad = 0; uint64_t nasked = 0, insns = 0, empty = 0, byleft = 0; static uint8_t opseen[256], opcore[256];
  for (int t = getenv("CP_FROM") ? atoi(getenv("CP_FROM")) & ~63 : 0; t < N; t++) {   /* (memory is filled anew each 64) */
    if (getenv("CP_SAY")) fprintf(stderr, "%d\n", t);
    g_seed = seed0 * 1000003u + (uint32_t)t; uint32_t q = 0;
    const bool wait = nwk && RND() % 16 == 0;   /* (from a wait on $4212, if the game has one) */
    const bool port = !wait && npk && RND() % 16 == 0;   /* (from a wait for the sound CPU) */
    const bool move = !wait && !port && nmk && RND() % 32 == 0;   /* (from a block move, the same) */
    uint32_t key = wait ? wkeys[RND() % nwk] : port ? pkeys[RND() % npk] : move ? mkeys[RND() % nmk] | (RND() & 1) << 24 :   /* (and with 8-bit X and Y, which the games' moves never have) */
                         RND() % 4 ? keys[RND() % nk] :   /* (else from any ROM byte: code the walk did not find, or no code) */
                         (RND() & 3) << 24 | (RND() % (g_romsize >> 15)) << 16 | 0x8000 | (RND() & 0x7fff);
    const uint32_t again = !wait && !port && !move && RND() % 8 == 0 ? 1 + RND() % 3 : 0;   /* (from one of those, the second time round) */
    if (again) { if (!ngk[again - 1]) continue; key = gkeys[again - 1][RND() % ngk[again - 1]]; }
    if (RND() % 4 == 0 && rom_off((key ^ 0x800000) & 0xffffff) == rom_off(key & 0xffffff)) key ^= 0x800000;   /* (the same code in the banks that can be fast) */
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
    if (move && RND() & 3) r0.a &= 0x7f;
    if (r0.mxid & 0x10) { r0.x &= 0xff; r0.y &= 0xff; }
    const uint32_t dk = RND() % 8; r0.d = dk < 5 ? 0 : dk == 5 ? (uint16_t)(RND() & 0x1f00) : dk == 6 ? (uint16_t)(RND() & 0x1fff) : (uint16_t)RND();
    static const uint8_t dbs[8] = { 0, 0x7e, 0x7f, 0x80, 0, 2, 0x70, 0x40 }; r0.db = RND() & 3 ? dbs[RND() & 7] : r0.pb; if (wait || port) r0.db &= 0x80;
    for (uint32_t p = 0; p < 4; p++) { g_pv[p][0] = p & 1 ? r0.a >> 8 : (uint8_t)r0.a; g_pv[p][1] = 0; g_pv[p][2] = (uint8_t)(p & 1 ? r0.a >> 8 : r0.a); g_pv[p][3] = (uint8_t)RND(); }
    if (again == 3 && RND() % 8) r0.x = (uint16_t)(RND() % 16 * 2);
    if (again && r0.s < 0x1fff && RND() % 4) ram_c[r0.s + 1] = ram_r[r0.s + 1] = again == 1 ? dbs[RND() & 7] : (uint8_t)(RND() & 0xf7);
    r0.nz = (RND() & 1) << 16 | (RND() & 1); R = r0;
    g_ret_limit = RND() & 3 ? 0xffffffffu : 0x150 + RND() % 0x60;
    g_budget = s_c8_left = RND() & 1 ? 1 + RND() % 300 : 1 + RND() % 6000;
    if (one) g_budget = s_c8_left = 1 + RND() % 40;   /* (CP_ONE=1: an instruction or two, so that a failure names its own) */
    SC.n = SR.n = SC.epoch = SR.epoch = 0; g_nback = g_nwait = 0; memcpy(dma_r, dma_c, sizeof dma_r);
    s_port_head_mask[0] = RND() & 3 ? 0 : 1ull << (RND() & 63); s_port_head_mask[1] = RND() & 1 ? ~0ull : mix(q + 7) * 0x100000001ull; memcpy(back_r, s_lean_back, sizeof back_r);
    if (again) {   /* the first time: then all but the lists is put back. Sometimes with another value on the stack */
      if (r0.s < 0x1fff && RND() % 4 == 0) ram_c[r0.s + 1] = again == 1 ? dbs[RND() & 7] : (uint8_t)RND();
      uint8_t pv[sizeof g_pv]; memcpy(pv, g_pv, sizeof pv); const int64_t b = g_budget;
      PUSH(); const uint32_t cx1 = c8_ctx_of(cpu_mx(), R.d, R.db), i1 = cx1 == ~0u ? 0 : c8_get(cx1 | (key & 0xffffff)); uint32_t u;
      if (i1) { c8_core(i1, &u, &u); PULL(); }
      memcpy(ram_c, ram_r, sizeof ram_r); memcpy(dma_c, dma_r, sizeof dma_r); memcpy(s_lean_back, back_r, sizeof back_r); memcpy(g_pv, pv, sizeof pv);
      g_memsel = memsel_r; R = r0; g_budget = s_c8_left = b; SC.n = SC.epoch = 0; g_nback = g_nwait = 0;
      if (s_c8_full || g_memsel != s_c8_memsel) c8_flush();
    }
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
    to_interp(CR, &r0); int64_t clk = 0; uint32_t rl = 0, nb = 0, nw = 0; const char *why = NULL; bool across = false;
    if (!n && s_c8_left != g_budget) why = "clock moved in an empty run";
    const int64_t used = g_budget - s_c8_left; uint32_t j = 0;
    for (; n && clk < used && !why; j++) {   /* (n counts the lists' words; each instruction takes time) */
      const int64_t before = g_budget - clk;
      const uint32_t pc = (uint32_t)CR->k << 16 | CR->pc; const uint8_t op = c8_byte(pc);
      if (clk >= g_budget) { why = "ran on past the event"; break; }
      if ((pc & 0xffff) >= 0xfffd) { const Op816 o = op816_decode(op); across |= (pc & 0xffff) + (o.op == OP_NONE ? op == 0x82 || op == 0xfc || op == 0x7c || op == 0x44 || op == 0x54 || op == 0x62 || op == 0xf4 || op == 0x6c || op == 0xdc ? 3 : 2 : c8_len(o, op816_x(o.op) ? CR->xf : CR->mf)) > 0x10000; }   /* (an instruction across the bank's end: below) */
      if ((op == 0x60 || op == 0x6b) && ((CR->sp + 2u + (op == 0x6b)) & 0xffff) > g_ret_limit) { why = "return past the limit"; break; }
      if (getenv("CP_TRACE") && atoi(getenv("CP_TRACE")) == t) printf("  $%06X op %02X %02X %02X mxid %02X A %04x X %04x Y %04x S %04x D %04x DB %02x fast %d clk %lld\n", pc, op, c8_byte(pc + 1), c8_byte(pc + 2), CR->mf << 5 | CR->xf << 4 | CR->d << 3, CR->a, CR->x, CR->y, CR->sp, CR->dp, CR->db, memsel_r, (long long)clk);
      { const uint32_t cx_ = c8_ctx_of((uint32_t)CR->mf << 1 | CR->xf, CR->dp, CR->db), e_ = cx_ == ~0u ? 0 : c8_find(cx_ | pc); if (e_) g_hit[s_c8_ops[e_].h]++; }
      SR.t = clk; opseen[op] = 1; clk += step(CR, &SR);
      const uint32_t np = (uint32_t)CR->k << 16 | CR->pc;
      const bool call = op == 0x20 || op == 0x22 || op == 0xfc || op == 0x60 || op == 0x6b;
      rl = call ? (np & 0xff0000) | ((np - 1) & 0xffff) : pc;
      /* (a short loop at a run's start need not ask) */
      const bool loop = (op == 0x80 || (op & 0x1f) == 0x10) && !((pc ^ np) & 0xff0000) && pc - np <= kC8Loop && j < 64;
      while (nw < g_nwait && before <= g_waitto[nw & 4095]) nw++;
      const bool skipped = nw < g_nwait && before <= g_waitat[nw & 4095];
      if (!skipped && !call && !((op == 0x44 || op == 0x54) && np == pc) && is_back(pc, np) && clk < g_budget && !(loop && (nb >= g_nback || g_backn[nb & 0xffff] != (uint32_t)(g_budget - clk)))) { if (nb >= g_nback && clk >= used && (s_c8_full || !c8_rom(np))) continue;   /* (no room for the target's list, or it is not ROM: left there, for the lean loop to ask) */
        if (nb >= g_nback || g_backlog[nb & 0xffff] != np || g_backn[nb & 0xffff] != (uint32_t)(g_budget - clk)) { why = "progress rule not asked"; break; } nb++;
        if (!rule(back_r, np, CR->a, CR->x, CR->y) && clk < used && !g_nwait)   /* (laps not run are not in the table) */ { why = "went on against the progress rule"; break; } nasked++; }
    }
    Regs e; from_interp(&e, CR);
    if (across) { memcpy(ram_c, ram_r, sizeof ram_r); continue; }   /* (its last bytes are WRAM's, which a list takes as ROM's, at ROM's speed: docs/n64/TODO.md; no game's code) */
    if (!why && n) {
      if (e.a != R.a) why = "A"; else if (e.x != R.x) why = "X"; else if (e.y != R.y) why = "Y"; else if (e.s != R.s) why = "S"; else if (e.d != R.d) why = "D";
      else if (e.db != R.db) why = "DB"; else if (e.pb != R.pb || (to >> 16) != e.pb) why = "PB"; else if (e.pc != (to & 0xffff)) why = "pc"; else if (e.mxid != R.mxid) why = "M/X/D/I";
      else if (e.v != R.v) why = "V"; else if (e.c != R.c) why = "C"; else if ((e.nz >= 0x8000) != (R.nz >= 0x8000)) why = "N"; else if (!(e.nz & 0xffff) != !(R.nz & 0xffff)) why = "Z";
      else if (clk != g_budget - s_c8_left) why = "clock"; else if (rl != last) why = "last pc"; else if (nb != g_nback) why = "progress rule asked more"; else if (!g_nwait && memcmp(back_r, s_lean_back, sizeof back_r)) why = "progress rule's table";
      else if (SC.epoch != SR.epoch) why = "write count";
      else if (g_memsel != memsel_r) why = "ROM speed"; else if (memcmp(dma_c, dma_r, sizeof dma_r)) why = "a DMA channel's register"; else if (memcmp(ram_c, ram_r, sizeof ram_r)) why = "WRAM";
      else if (SC.n != SR.n) why = "hardware accesses' number";
      else for (uint32_t k = 0; k < SC.n && k < MAXLOG; k++) if (memcmp(&SC.log[k], &SR.log[k], sizeof(Acc))) { why = "a hardware access"; break; }
      if (!why && g_resume_bad) why = "the remembered entry";
      if (!why && g_quiet_bad) why = "a register named wrongly";
    }
    if (clk >= g_budget) byleft++;
    insns += j;
    for (uint32_t j = i; j < i + 1; j++) opcore[c8_byte(key)] |= n != 0;
    if (why) { if (bad++ < 12 || one) printf("test %d: $%06X op %02X mx %u: %s after %u (A %04x/%04x left %lld clk %lld)\n", t, key & 0xffffff, c8_byte(key & 0xffffff), key >> 24, why, j, R.a, e.a, (long long)s_c8_left, (long long)clk); g_quiet_bad = g_resume_bad = 0; memcpy(ram_r, ram_c, sizeof ram_r); }
  }
  uint32_t ops = 0; for (int i = 0; i < 256; i++) ops += opseen[i];
  printf("%d tests, %u failures; %llu instructions, %u by single step, %u register accesses direct, %llu loops asked, %llu laps of waits skipped, %u opcodes; %llu runs empty, %llu left at the event; %u lists, %u flushes\n",
         N, bad, (unsigned long long)insns, g_c8_stats[5], g_nreg, (unsigned long long)nasked, (unsigned long long)g_laps, ops, (unsigned long long)empty, (unsigned long long)byleft, g_c8_stats[0], g_c8_stats[2]);
  uint32_t none = 0, all = 0;
  for (int i = 0; i < CH_N; i++) if (s_c8_hx[i]) { all++; if (!g_hit[s_c8_hx[i]]) { none++; printf(" x%d", i); } }
  for (int i = 0; i < CO_N; i++) for (int w = 0; w < 2; w++) for (int m = 0; m < CM_N; m++) if (s_c8_hop[i][w][m]) { all++; if (!g_hit[s_c8_hop[i][w][m]]) { none++; printf(" %d.%d.%d", i, w, m); } }
  printf("%s%u of %u handlers not reached\n", none ? "\n" : "", none, all);
  bad += ram_test(N, seed0);
  return bad != 0;
}
