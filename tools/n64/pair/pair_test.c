/* Both CPUs in one small loop (runner/src/snes/apu_pair.inc) against the plain
 * way: interp816 an instruction at a time, and at each port access the SPC700
 * brought to that instant a cycle at a time. On the host, with no game's
 * code: run.sh [N] [SEED].
 *
 * Two kinds of test, in turns:
 * - uploads: a sender and a receiver of several shapes (SHAPES), from a random
 *   phase, with events at random;
 * - made-up code on both sides, most of it of the instructions the loop
 *   knows, entered anywhere.
 * A child process goes the new way (and, outside the loop, by the run loop,
 * apu_runCycles_native), its parent the plain one for as many
 * 65816 instructions. Compared: both CPUs' registers and flags, the clock and
 * the refresh phase, WRAM, the sound RAM, the ports, the SPC700's clock and
 * the rest of its instruction, timers, samples made, the S-DSP's registers,
 * the anchors of guest time, and the SPC time owed since the last port read. */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#define APU_NATIVE_PLAIN plain_spc
#include "snes/apu.c"
#include "snes/interp816.h"
#include "snes/spc_hle.h"
/* The reference: a cycle at a time, every instruction spc_runOpcode's, no wait skipped. */
static bool s_plain;
static bool plain_spc(Apu *apu, uint32_t clocks) {
  if (!s_plain) return false;
  for (; clocks; clocks--) {
    apu_drainPortQueue(apu);
    if (!apu->cpuCyclesLeft) apu->cpuCyclesLeft = (uint8_t)spc_runOpcode(apu->spc);
    if (!(apu->cycles & 31u)) apu_dspEdge(apu);
    apu->cpuCyclesLeft--; apu->cycles++; apu->portClock++;
  }
  apu_native_timers_sync(apu);
  return true;
}
uint64_t g_apu_timer0_total_ticks; int snes_frame_counter;
void RtlApuLock(void) {} void RtlApuUnlock(void) {}
void apu_echo_cache_drop(const void *p, uint32_t n) {} uint8_t apu_echo_read_uncached(const uint8_t *p) { return *p; }
int interp816_opcode_hook(uint32_t a) { return 0; }
extern const uint8_t cyclesPerOpcode[256];

static uint32_t s_rnd; static uint32_t rnd(void) { s_rnd = s_rnd * 1664525u + 1013904223u; uint32_t x = s_rnd ^ s_rnd >> 15; x *= 0x85EBCA77u; return x ^ x >> 13; }
static uint32_t upto(uint32_t n) { return rnd() % n; }
static uint8_t wram[0x20000], rom[0x20000]; static const uint8_t *pages[2048];
static Apu *apu; static Interp816 *C;
static uint32_t t, phase, fast, mst, cyc, owed; static uint64_t base;
static uint64_t n_ports, n_rebase;
static uint32_t speed(uint32_t adr) {
  const uint32_t b = adr >> 16, a = adr & 0xffff;
  if (b >= 0x40 && b <= 0x7f) return 8;
  if (b >= 0xc0) return fast;
  if (a >= 0x8000) return b <= 0x3f ? 8 : fast;
  return a < 0x2000 ? 8 : a < 0x4000 ? 6 : a < 0x4200 ? 12 : a < 0x6000 ? 6 : 8;
}
static uint64_t guest(void) { return base + (uint64_t)t * 2136u / 44671u; }
static bool port(uint32_t a) { return (a & 0x40ffc0) == 0x2140; }
static uint8_t *ram_at(uint32_t a) { return a >> 17 == 0x3f ? wram + (a & 0x1ffff) : !(a & 0x400000) && (a & 0xffff) < 0x2000 ? wram + (a & 0x1fff) : NULL; }
/* (the SPC700 itself, always: the driver's interpreter would learn a made-up program) */
static void to_now(void) { uint64_t at; s_hle.tries = 0; if (!apu_guestTarget(apu, guest(), &at) || !apu_runToTarget(apu, at, 1u << 24)) abort(); owed = 0; n_ports++; }
static uint8_t rd(void *m, uint32_t a) {
  a &= 0xffffff; mst += speed(a); cyc++;
  const uint8_t *r = ram_at(a); if (r) return *r;
  if (pages[a >> 13]) return pages[a >> 13][a & 0x1fff];
  if (port(a)) { to_now(); return apu->outPorts[a & 3]; }
  return 0;
}
static void wr(void *m, uint32_t a, uint8_t v) {
  a &= 0xffffff; mst += speed(a); cyc++;
  uint8_t *r = ram_at(a); if (r) { *r = v; return; }
  if (port(a)) { if (apu_portQueueDepth(apu) > 256) { const uint32_t o = owed; to_now(); owed = o; } const uint64_t was = apu->portGuestAnchor; apu_schedulePortWrite(apu, a & 3, v, guest()); n_rebase += was != apu->portGuestAnchor; n_ports++; }
}
/* (a word at the ports is one access) */
static bool rdw(void *m, uint32_t lo, uint32_t hi, uint16_t *o) {
  lo &= 0xffffff; hi &= 0xffffff; if (!port(lo) || !port(hi)) return false;
  to_now(); *o = (uint16_t)(apu->outPorts[lo & 3] | apu->outPorts[hi & 3] << 8); mst += 12; cyc += 2; return true;
}
static bool wrw(void *m, uint32_t lo, uint32_t hi, uint16_t v, bool rev) {
  lo &= 0xffffff; hi &= 0xffffff; if (!port(lo) || !port(hi)) return false;
  wr(m, hi, (uint8_t)(v >> 8)); wr(m, lo, (uint8_t)v); return true;
}
static void plain(void) {
  mst = cyc = 0; owed += 0;
  const uint32_t o = owed; owed = 1u << 30;
  int cy = interp816_runOpcode(C); if (cy <= 0) cy = 1;
  const uint32_t cost = mst + ((uint32_t)cy > cyc ? (uint32_t)cy - cyc : 0) * 6u;
  owed = (owed >> 30 ? o : 0) + cost;
  t += cost; phase += cost; if (phase >= 1364) { phase -= 1364; t += 40; }
}
/* the new way from here; the instructions it ran */
static uint32_t pair(uint32_t room) {
  if (C->d || C->e || C->stopped || C->waiting || !apu_pairReady(apu)) return 0;
  uint64_t at; if (!apu_guestTarget(apu, guest(), &at) || at < apu->portLastTarget) return 0;
  if (at < apu->portLastTarget || guest() < apu->portLastGuest) return 0;
  ApuPair p = { .pc = (uint32_t)C->k << 16 | C->pc, .a = C->a, .x = C->x, .y = C->y, .nz = (C->n ? 0x10000u : 0) | !C->z, .c = C->c, .v = C->v,
    .d = C->dp, .db = C->db, .mx = (uint32_t)C->mf << 1 | C->xf, .t = t, .phase = phase, .event = t + room,
    .target0 = base + apu->portTargetAnchor - apu->portGuestAnchor, .page = pages, .wram = wram, .cycles = cyclesPerOpcode, .fast = fast };
  apu_pairRun(apu, &p);
  if (!p.n) return 0;
  C->k = (uint8_t)(p.pc >> 16); C->pc = (uint16_t)p.pc; C->a = (uint16_t)p.a; C->x = (uint16_t)p.x; C->y = (uint16_t)p.y;
  C->z = !(p.nz & 0xffff); C->n = p.nz >= 0x8000; C->c = p.c; C->mf = p.mx >> 1; C->xf = p.mx & 1;
  owed = p.reads ? p.unread : owed + p.unread; t = p.t; phase = p.phase;
  return p.n;
}

/* receivers, as bytes at an address */
static const uint8_t r_abs[] = { 0xec,0xf4,0x00, 0xd0,0xfb, 0x5e,0xf4,0x00, 0xd0,0x0f, 0xe5,0xf5,0x00, 0xcc,0xf4,0x00, 0xd7,0x00, 0xfc, 0xd0,0xf0, 0xab,0x01, 0x2f,0xec, 0x10,0xea, 0x2f,0xfe };
static const uint8_t r_twice[] = { /* x: the number expected; port 0 read until two reads agree */
  0xcd,0x00, 0xfa,0xf4,0xe0, 0x69,0xf4,0xe0, 0xd0,0xf8, 0x3e,0xe0, 0xd0,0xf4, 0xe4,0xf5, 0xd5,0x00,0x07, 0xd8,0xf4, 0x3d, 0xd0,0xea, 0xab,0x12, 0x2f,0xe6 };
static const uint8_t r_three[] = { /* three bytes a handshake, [$40] counted by INCW */
  0xe8,0x00, 0x8d,0x00, 0x68,0xff, 0x1e,0xf4,0x00, 0xd0,0xfb, 0xe5,0xf5,0x00, 0xd7,0x40, 0x3a,0x40, 0xe5,0xf6,0x00, 0xd7,0x40, 0x3a,0x40,
  0xe5,0xf7,0x00, 0xd7,0x40, 0x3a,0x40, 0xc9,0xf4,0x00, 0x3d, 0x2f,0xdd };
static uint32_t put(uint32_t at, const uint8_t *b, uint32_t n) { memcpy(rom + at, b, n); return at + n; }
#define PUT(...) do { const uint8_t b_[] = { __VA_ARGS__ }; at = put(at, b_, sizeof b_); } while (0)
enum { SHAPES = 4 };
static void upload_setup(int shape) {
  uint32_t at = upto(0x1000);
  const uint32_t pc = 0x8000 + at;
  for (int i = 0x8000; i < 0x20000; i++) rom[i] = (uint8_t)rnd();
  wram[0x10] = (uint8_t)rnd(); wram[0x11] = (uint8_t)(0x80 | rnd()); wram[0x12] = (uint8_t)(upto(3) + 1 + (rnd() & 1 ? 0x80 : 0));
  C->pc = (uint16_t)pc; C->k = rnd() & 1 ? 0x80 : 0; C->db = C->k; C->y = (uint16_t)upto(0x3000); C->mf = true; C->xf = false; C->dp = rnd() & 1 ? 0 : (uint16_t)upto(0x900);
  if (C->dp) memcpy(wram + C->dp + 0x10, wram + 0x10, 3);
  apu->spc->p = false; apu->spc->stopped = false;
  if (shape == 3) {   /* three bytes, then the number */
    memcpy(apu->ram + 0x500, r_three, sizeof r_three); apu->spc->pc = 0x500; apu->ram[0x40] = (uint8_t)rnd(); apu->ram[0x41] = (uint8_t)(0x10 + upto(0x60));
    PUT(0xa9,0x00, 0xeb);
    const uint32_t loop = at;
    PUT(0xb7,0x10, 0x8d,0x41,0x21, 0xc8, 0xb7,0x10, 0x8d,0x42,0x21, 0xc8, 0xb7,0x10, 0x8f,0x43,0x21,0x00, 0xc8, 0xeb, 0x8d,0x40,0x21, 0xcd,0x40,0x21, 0xd0,0xfb, 0x1a, 0xeb, 0xe0,0x00,0x00);
    PUT(0x80, (uint8_t)(loop - at - 2));
    return;
  }
  const uint8_t first = shape == 2 ? 0 : 0;
  if (shape == 0) {
    apu->romReadable = true; apu->spc->pc = 0xffda; apu->spc->y = 0;
  } else if (shape == 1) { memcpy(apu->ram + 0x1300, r_abs, sizeof r_abs); apu->spc->pc = 0x1305; apu->spc->y = 0; }
  else { memcpy(apu->ram + 0x30, r_twice, sizeof r_twice); apu->spc->pc = 0x30; }
  if (shape != 2) { apu->ram[0] = (uint8_t)rnd(); apu->ram[1] = (uint8_t)(3 + upto(0x50)); }
  /* the number in B, as the common sender has it */
  PUT(0xa9,first, 0xeb, 0xb7,0x10, 0xc8, 0xeb);
  const uint32_t start = at; (void)start;
  PUT(0xc2,0x20, 0x8d,0x40,0x21, 0xe2,0x20);
  const uint32_t loop = at;
  PUT(0xeb, 0xb7,0x10, 0xc8);
  if (rnd() & 1) PUT(0xd0,0x05, 0xe6,0x12, 0xa0,0x00,0x80);
  PUT(0xeb);
  const uint32_t poll = at;
  if (rnd() & 1) PUT(0xcd,0x40,0x21); else PUT(0xcf,0x40,0x21,0x80);
  PUT(0xd0, (uint8_t)(poll - at - 2));
  PUT(0x1a, 0xc2,0x20, 0x8d,0x40,0x21, 0xe2,0x20, 0xca);
  PUT(0x80, (uint8_t)(loop - at - 2));
}
static void made_up_setup(void) {
  static const uint8_t f[] = { 0xe4,0xe5,0xe8,0xf4,0xeb,0xec,0x8d,0xf8,0xe9,0xcd,0x64,0x65,0x68,0x3e,0x1e,0xc8,0x7e,0x5e,0xad,0x78,0x69,0xc4,0xcb,0xd8,0xc5,0xcc,0xc9,0xd5,0xd6,0xd7,
    0x8f,0xfa,0xaf,0xab,0x8b,0x3a,0x1a,0xfc,0xdc,0x3d,0x1d,0xbc,0x9c,0x5d,0xfd,0x7d,0xdd,0x2e,0xd0,0xf0,0x10,0x30,0x90,0xb0,0x2f,0x5f, 0x40,0x20 };
  const uint32_t where = upto(6), code = where > 1 ? 0x200 + upto(0xf000) : where ? 0xa0 + upto(0x50) : upto(0x200);
  for (uint32_t i = 0; i < 0x200; i++) apu->ram[i] = (uint8_t[]){ 0, 0xff, 1, (uint8_t)rnd() }[upto(4)];
  for (uint32_t i = 0; i < 400; ) {   /* (an instruction, its operands mostly low in the page or the ports; now and then any byte) */
    uint8_t op = upto(12) ? f[upto(sizeof f)] : (uint8_t)rnd(), b[3];
    if (op == 0xff || op == 0xef) op = 0;
    b[0] = op;
    for (int k = 1; k < 3; k++) { const uint32_t r = upto(16); b[k] = (uint8_t)(r < 6 ? upto(6) : r < 12 ? 0xf4 + upto(4) : r < 14 ? 0xf0 + upto(16) : rnd()); }
    const uint32_t lo = op & 0xf, n = (op & 0x1f) == 0x10 || op == 0x2f ? 2 : op == 0x2e || op == 0x78 || op == 0x69 || op == 0x8f || op == 0xfa || lo == 5 || op == 0xec || op == 0xe9 || op == 0x1e || op == 0x5e || op == 0xcc || op == 0xc9 || op == 0xd6 || op == 0x5f ? 3
      : (lo == 0xc && op != 0xec && op != 0xcc) || op == 0x3d || op == 0x1d || op == 0x5d || op == 0xfd || op == 0x7d || op == 0xdd || op == 0xaf || op == 0x40 || op == 0x20 ? 1 : 2;
    if ((op & 0x1f) == 0x10 || op == 0x2f) b[1] = (uint8_t)(upto(3) ? upto(10) : 0u - upto(24)); else if (op == 0x2e) b[2] = (uint8_t)upto(6);
    else if (n == 3 && lo != 0xa && op != 0x8f && op != 0x78 && op != 0x69 && upto(8)) b[2] = op == 0x5f ? (uint8_t)(code >> 8) : 0;
    for (uint32_t k = 0; k < n; k++) apu->ram[(uint16_t)(code + i++)] = b[k];
  }
  Spc *s = apu->spc;
  s->pc = (uint16_t)code; s->p = !upto(6); s->sp = (uint8_t)rnd(); apu->romReadable = rnd() & 1;
  static const uint8_t g[] = { 0xa9,0xa2,0xa0,0xc9,0xe0,0xc0,0x29,0x09,0x49, 0xa5,0xa6,0xa4,0xc5,0x25,0x05,0x45,0xe4,0xc4, 0xad,0xae,0xac,0xcd,0xec,0xcc,0x2d,0x0d,0x4d, 0xaf,0xcf,
    0xb7,0xa7,0xb1,0xd1,0xd7,0xbf,0xbd,0xb9, 0x85,0x86,0x84,0x64,0x8d,0x8e,0x8c,0x9c,0x8f,0x97,0x91,0x9d,0x99,0x9f, 0xe6,0xc6, 0xe8,0xca,0xc8,0x88,0xaa,0xa8,0x8a,0x98,0x1a,0x3a,0xeb,0x18,0x38,0xea,
    0xc2,0xe2, 0xd0,0xf0,0x10,0x30,0x90,0xb0,0x50,0x80, 0xcd,0xad,0x8d,0xcd,0xad,0x8d,0xae,0xcf, 0x69, 0x48, 0x68 };
  for (uint32_t at = 0; at < 0x7e00;) {
    const uint8_t op = g[upto(sizeof g)]; uint8_t *b = rom + at;
    b[0] = op; b[1] = (uint8_t)rnd(); b[2] = (uint8_t)rnd(); b[3] = (uint8_t)rnd();
    uint32_t n = 2;
    const uint32_t lo = op & 0x1f;
    if (lo == 0x10 || op == 0x80) b[1] = (uint8_t)(upto(3) ? upto(8) : 0u - 2u - upto(8));
    else if (op == 0xc2 || op == 0xe2) b[1] &= 0x31;
    else if (lo == 9 && op != 0x89) n = 2 + (rnd() & 1);
    else if (op == 0xa2 || op == 0xa0 || op == 0xe0 || op == 0xc0) n = 2 + (rnd() & 1);
    else if (lo >= 0x0c && lo <= 0x0f) {
      const uint32_t k = upto(4);
      if (k) { b[1] = (uint8_t)(0x40 + upto(8)); b[2] = 0x21; b[3] = rnd() & 1 ? 0 : 0x80; } else { b[2] &= 0x9f; b[3] = rnd() & 1 ? 0x7e : 1; if (!upto(4)) b[1] = 0xff, b[2] |= 0x1f; }
      n = lo == 0x0f ? 4 : 3;
      if (rnd() & 1) { at += n; b = rom + at; b[0] = (uint8_t)(upto(8) << 5 | 0x10); b[1] = (uint8_t)(0u - n - 2u); n = 2; }   /* (a wait) */
    } else if (lo == 0x19 || lo == 0x1d) { b[2] &= 0x1f; n = 3; }
    else if (lo == 0x1f) { b[2] &= 0x1f; b[3] = rnd() & 1 ? 0x7e : 0; n = 4; }
    else if ((lo & 7) == 2 || (lo & 0xf) == 8 || (lo & 0xf) == 0xa || lo == 0xb) n = 1;
    at += n;
  }
  for (uint32_t i = 0; i < 0x200; i += 3) { wram[i] = (uint8_t)rnd(); wram[i + 1] = (uint8_t)(rnd() & 3 ? upto(0x1f) : rnd()); wram[i + 2] = (uint8_t[]){ 0, 0x80, 0x7e, 0x7f, 1, 0x81 }[upto(6)]; }
  if (rnd() & 1) { wram[0x20] = 0x40; wram[0x21] = 0x21; wram[0x22] = 0; }
  C->pc = (uint16_t)(0x8000 + upto(0x100)); C->k = rnd() & 1 ? 0x80 : 0; C->db = rnd() & 3 ? C->k : 0x7e;
  C->mf = rnd() & 1; C->xf = rnd() & 1; C->a = (uint16_t)rnd(); C->x = (uint16_t)rnd(); C->y = (uint16_t)rnd(); if (C->xf) C->x &= 255, C->y &= 255;
  C->dp = upto(3) ? 0 : (uint16_t)upto(0x1f8);
}
typedef struct { uint32_t n, by_pair, calls; uint32_t f[64]; uint8_t ram[0x10000], wram[0x20000], regs[0x80]; } Out;
static const char *const names[] = { "65816 pc", "A", "X", "Y", "N/Z", "C", "M/X", "S", "clock", "refresh phase", "owed", "SPC pc", "SPC A", "SPC X", "SPC Y", "SPC flags", "SPC S", "stopped", "SPC cycles", "SPC clock",
  "rest of instruction", "in 0/1", "in 2/3", "out 0/1", "out 2/3", "timer 0", "timer 1", "timer 2", "samples", "samples pending", "guest anchor", "target anchor", "last guest", "last target", "queue", "S-DSP address", "ROM shown" };
enum { NF = sizeof names / sizeof *names };
static void out_of(Out *o, uint64_t clock) {
  /* (the SPC700 may be ahead on one side: both to the same place) */
  s_hle.tries = 0;
  if (!apu_runToTarget(apu, clock, 1u << 24)) abort();
  const Spc *s = apu->spc; uint32_t i = 0;
#define F(v) o->f[i++] = (uint32_t)(v)
  F((uint32_t)C->k << 16 | C->pc); F(C->a); F(C->x); F(C->y); F(C->n << 1 | C->z); F(C->c); F(C->mf << 1 | C->xf); F(C->sp); F(t); F(phase); F(owed);
  F(s->pc); F(s->a); F(s->x); F(s->y); F(s->c | s->z << 1 | s->n << 2 | s->v << 3 | s->h << 4 | s->p << 5 | s->i << 6 | s->b << 7); F(s->sp); F(s->stopped); F(apu->cycles); F(apu->portClock); F(apu->cpuCyclesLeft);
  F(apu->inPorts[0] | apu->inPorts[1] << 8); F(apu->inPorts[2] | apu->inPorts[3] << 8 | apu->inPorts[4] << 16 | apu->inPorts[5] << 24); F(apu->outPorts[0] | apu->outPorts[1] << 8); F(apu->outPorts[2] | apu->outPorts[3] << 8);
  for (int k = 0; k < 3; k++) F(apu->timer[k].cycles | apu->timer[k].divider << 8 | apu->timer[k].target << 16 | apu->timer[k].counter << 24 | apu->timer[k].enabled << 31);
  F(apu->dspEdges); F(apu->dspPending); F(apu->portGuestAnchor); F(apu->portTargetAnchor); F(apu->portLastGuest); F(apu->portLastTarget); F(apu->portQTail - apu->portQHead); F(apu->dspAdr); F(apu->romReadable);
  if (i != NF) abort();
  memcpy(o->ram, apu->ram, sizeof o->ram); memcpy(o->wram, wram, sizeof wram); memcpy(o->regs, apu->dspRegs, sizeof o->regs);
}
int main(int argc, char **argv) {
  const int N = argc > 1 ? atoi(argv[1]) : 2000; const uint32_t seed = argc > 2 ? (uint32_t)atoi(argv[2]) : 1;
  typedef struct { Out o; uint64_t clock, rebase; } Shared;
  Shared *const sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  static Out mine;
  apu = apu_init(); C = interp816_init(NULL, rd, wr); C->read_word = rdw; C->write_word = wrw; C->e = false; C->brkHookEnabled = false;
  for (uint32_t b = 0; b < 256; b++) for (uint32_t k = 0; k < 8; k++) {
    const uint32_t a = b << 16 | k << 13; const uint8_t *r = ram_at(a);
    pages[a >> 13] = r ? r : k >= 4 ? rom + ((b & 3) << 15 | (k & 3) << 13) : NULL;
  }
  int bad = 0; uint64_t total = 0, by_pair = 0, calls = 0, ports = 0, rebase = 0, up_total = 0, up_pair = 0;
  for (int i = 0; i < N && bad < 10; i++) {
    fflush(stdout);
    const pid_t w = fork();   /* (each test from the same start; its own child goes the new way) */
    if (!w) {
      s_rnd = seed * 7919u + (uint32_t)i; rnd();
      const int kind = i % 2 ? SHAPES : i / 2 % SHAPES;
      apu_reset(apu); s_hle.fell = true; s_hle.active = false; s_hle.seek = 0; s_hle_drv.wait = 0xfff0;
      apu->romReadable = false;
      for (uint32_t k = 0; k < sizeof wram; k += 1 + upto(40)) wram[k] = (uint8_t)rnd();
      if (kind == SHAPES && upto(2)) for (uint32_t k = 0; k < 0x80; k++) if (k != 0x6c || upto(2)) { apu_cpuWrite(apu, 0xf2, (uint8_t)k); apu_cpuWrite(apu, 0xf3, k == 0x6c ? (uint8_t)(rnd() & 0x1f) : k == 0x6d || k == 0x5d ? (uint8_t)upto(4) : (uint8_t)rnd()); }
      for (int k = 0; k < 3; k++) apu_cpuWrite(apu, 0xfa + k, (uint8_t)rnd());
      apu_cpuWrite(apu, 0xf1, (uint8_t)(rnd() & 7));
      fast = rnd() & 1 ? 6 : 8; base = 1000000 + rnd() % 1000000; t = upto(4) ? upto(1000000) : 1900000 + upto(90000); phase = upto(1364); owed = upto(1000);
      if (kind < SHAPES) upload_setup(kind); else made_up_setup();
      { const uint32_t to = upto(3000); apu_runCycles_native(apu, 1 + (kind < SHAPES ? to % 60 : to)); }
      for (int k = 0; k < 4; k++) if (kind == SHAPES) apu->inPorts[k] = (uint8_t)upto(4);
      apu_schedulePortWrite(apu, 3, 0, guest()); { uint64_t at; if (!apu_guestTarget(apu, guest(), &at) || !apu_runToTarget(apu, at, 1000000)) abort(); }
      const uint32_t want = kind < SHAPES ? 500 + upto(6000) : 50 + upto(800), often = 1 + upto(kind < SHAPES ? 12 : 40), seed2 = rnd();
      n_ports = n_rebase = 0;
      const pid_t c = fork();
      if (!c) {
        s_rnd = seed2; Out *const o = &sh->o; o->n = o->by_pair = o->calls = 0;
        while (o->n < want) {
          uint32_t k = 0;
          if (upto(often) == 0) k = pair(upto(5) ? 250 + upto(60000) : 200 + upto(3000));
          if (k) { o->by_pair += k; o->calls++; } else { plain(); k = 1; }
          o->n += k;
        }
        sh->clock = apu->portClock; sh->rebase = n_rebase;
        out_of(o, sh->clock + 2000);
        _exit(0);
      }
      int st; waitpid(c, &st, 0);
      if (st) { printf("test %d: the child ended with %x\n", i, st); fflush(stdout); _exit(1); }
      s_plain = true;
      for (uint32_t k = 0; k < sh->o.n; k++) plain();
      out_of(&mine, sh->clock + 2000);
      const Out *const o = &sh->o; const char *why = NULL;
      for (int k = NF - 1; k >= 0; k--) if (mine.f[k] != o->f[k]) why = names[k];
      if (!why && memcmp(mine.ram, o->ram, sizeof mine.ram)) why = "sound RAM";
      if (!why && memcmp(mine.wram, o->wram, sizeof mine.wram)) why = "WRAM";
      if (!why && memcmp(mine.regs, o->regs, sizeof mine.regs)) why = "S-DSP registers";
      if (why) {
        printf("test %d (%s %d), %u instructions, %u the new way in %u calls: %s\n", i, kind < SHAPES ? "upload" : "made up", kind, o->n, o->by_pair, o->calls, why);
        for (int k = 0; k < NF; k++) if (mine.f[k] != o->f[k]) printf("    %-20s %08x, plain %08x\n", names[k], o->f[k], mine.f[k]);
        for (int k = 0, m = 0; k < 0x10000 && m < 4; k++) if (mine.ram[k] != o->ram[k]) m++, printf("    sound RAM %04x: %02x, plain %02x\n", k, o->ram[k], mine.ram[k]);
        fflush(stdout); _exit(1);
      }
      sh->clock = n_ports; sh->rebase = n_rebase;
      _exit(0);
    }
    int st; waitpid(w, &st, 0);
    if (st) { bad++; continue; }
    total += sh->o.n; by_pair += sh->o.by_pair; calls += sh->o.calls; ports += sh->clock; rebase += sh->rebase;
    if (!(i % 2)) { up_total += sh->o.n; up_pair += sh->o.by_pair; }
  }
  printf("%d tests, %d failures; %llu instructions, %llu the new way in %llu calls (uploads: %llu of %llu), %llu port accesses, %llu new anchors\n", N, bad, (unsigned long long)total,
         (unsigned long long)by_pair, (unsigned long long)calls, (unsigned long long)up_pair, (unsigned long long)up_total, (unsigned long long)ports, (unsigned long long)rebase);
  return bad != 0;
}
