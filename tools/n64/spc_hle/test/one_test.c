/* spc_runOpcode (runner/src/snes/spc_int.c), the SPC700 an instruction at a
 * time, against a second one (spc700_ref.c) on made-up code, on the host:
 * the registers, every flag, memory, the cycles, and every access to a
 * register or to a page the echo is near, in order.
 *   one_test [CASES] [SEED]   (run_one_test.sh) */
#include <setjmp.h>
#include "apu.h"
#include "spc.h"
#include "dsp.h"
#include "spc_hle.h"
int ref_runOpcode(Spc *spc);

static uint32_t rs = 1, seed;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static Apu M; static Spc S; static Dsp D;
static uint32_t lg[2][64], nl[2]; static int who;
static void note(uint32_t k, uint32_t a, uint32_t v) { if (nl[who] < 64) lg[who][nl[who]++] = k << 24 | a << 8 | v; }
/* (a register reads as something else each time, as a timer's count does) */
static uint32_t times(uint32_t a) { uint32_t n = 0; for (uint32_t i = 0; i < nl[who]; i++) n += (lg[who][i] >> 24 | 0x20) == 'r' && (lg[who][i] >> 8 & 0xffff) == a; return n; }
/* The accesses in order, but the reads in the instruction's own bytes after the others and sorted: all its
 * bytes are fetched at one cycle, and the two do not take them in the same order. */
static void arrange(uint16_t pc) {
  uint32_t o[64], f[64], no = 0, nf = 0;
  for (uint32_t i = 0; i < nl[who]; i++) {
    const uint32_t e = lg[who][i], k = e >> 24;
    if ((k == 'r' || k == 'R') && (uint16_t)((e >> 8) - pc) < 3) { uint32_t j = nf++; for (; j && f[j - 1] > e; j--) f[j] = f[j - 1]; f[j] = e; }
    else o[no++] = e;
  }
  memcpy(o + no, f, 4 * nf); memcpy(lg[who], o, 4 * nl[who]);
}
static uint8_t boot(uint16_t a) { return (uint8_t)((a * 167u + seed) >> 3); }
uint8_t apu_dspReadSlow(Apu *apu, uint16_t a) { note('R', a, 0); return apu->ram[a] ^ 0x55; }   /* (what is newest is not what lies there) */
void apu_dspWriteSlow(Apu *apu, uint16_t a, uint8_t v) { note('W', a, v); apu->ram[a] = v ^ 0x55; }
uint8_t apu_cpuRead(Apu *apu, uint16_t a) {
  if (a >= 0xf0 && a < 0x100) { const uint8_t v = (uint8_t)(((seed ^ a ^ times(a) << 8) * 2654435761u) >> 24); note('r', a, v); return v; }
  if (apu->romReadable && a >= 0xffc0) return boot(a);
  return ((S.dspWatchSync[a >> 11] >> (a >> 8 & 7) & 1) ? apu_dspReadSlow(apu, a) : apu->ram[a]);
}
void apu_cpuWrite(Apu *apu, uint16_t a, uint8_t v) { note('w', a, v); apu->ram[a] = v; }
bool apu_streamWriteSlowNow(Apu *apu, uint32_t p) { return true; }
bool apu_streamReadSlowNow(Apu *apu, uint32_t p) { return true; }
void apu_feStore(Apu *apu, uint16_t a) {}
void apu_streamLedger(Apu *apu, uint16_t a) {}
#if SNESRECOMP_SPC_HLE   /* (the host's, which an instruction by itself must not call) */
uint16_t g_apu_vars_dir; uint32_t g_apu_vars_entry[8]; uint8_t g_apu_vars_plain;
int32_t g_spc_hle_left; uint32_t g_spc_hle_mark; uint8_t g_spc_hle_changed;
static int host;
int32_t spc_hle_due(int32_t l) { host++; return l; }
int32_t spc_hle_edge(int32_t l) { host++; return l; }
int32_t spc_hle_var_store(int32_t l, uint16_t a, uint8_t v) { host++; return l; }
uint8_t spc_hle_io_read(unsigned a) { host++; return 0; }
void spc_hle_io_write(unsigned a, uint8_t v) { host++; }
void spc_hle_int_io(SpciIo *io) { host++; }
int32_t spc_hle_ports_min(void) { host++; return 0; }
void spc_hle_lost(unsigned pc) { printf("handed over at %x\n", pc); exit(1); }
extern uint32_t g_spc_vars_n;
#else
enum { host = 0 }; static uint32_t g_spc_vars_n;
#endif

static uint8_t base[0x10000], got[0x10000];
int main(int argc, char **argv) {
  const uint32_t n = argc > 1 ? (uint32_t)atoi(argv[1]) : 2000000;
  rs = argc > 2 ? (uint32_t)atoi(argv[2]) * 7919u + 1u : 1u;
  static uint32_t runs[256], rom, io, slow;
  M.spc = &S; M.dsp = &D; S.apu = &M;
  for (uint32_t i = 0; i < 0x10000; i++) base[i] = (uint8_t)rnd();
  memcpy(M.ram, base, sizeof base);
  for (uint32_t t = 0; t < n; t++) {
    seed = rnd();
    for (int i = 0; i < 32; i++) { S.dspWatchSync[i] = (uint8_t)(seed & 3 ? 0 : rnd() & rnd()); S.dspWatchLog[i] = (uint8_t)(seed & 3 ? 0 : rnd() & rnd()); }
    M.romReadable = seed >> 2 & 1;
    Spc r = S;
    r.a = (uint8_t)rnd(); r.x = (uint8_t)rnd(); r.y = (uint8_t)rnd(); r.sp = (uint8_t)rnd();
    const uint32_t f = rnd();
    r.c = f & 1; r.z = f >> 1 & 1; r.v = f >> 2 & 1; r.n = f >> 3 & 1; r.i = f >> 4 & 1; r.h = f >> 5 & 1; r.p = f >> 6 & 1; r.b = f >> 7 & 1;
    r.stopped = (f >> 8 & 255) == 0; r.cyclesUsed = 0;
    if (f >> 16 & 1) r.a = r.x;                                  /* (equal operands, and the smallest) */
    if ((f >> 17 & 15) == 0) r.x = r.y = 0;
    const uint32_t at = f >> 21 & 15;                            /* the boot ROM, the registers and the page's end among the rest */
    r.pc = (uint16_t)(at == 0 ? 0xffbc + rnd() % 0x44 : at == 1 ? 0xec + rnd() % 0x16 : at == 2 ? rnd() | 0xfc : rnd());
    uint8_t c[3]; for (int i = 0; i < 3; i++) { const uint16_t a = (uint16_t)(r.pc + i); c[i] = (uint8_t)rnd(); if (i && !(rnd() & 3)) c[i] = (uint8_t)(0xee + rnd() % 18); if (i == 2 && !(rnd() & 3)) c[i] = 0; base[a] = M.ram[a] = c[i]; }
    Spc after[2]; int cyc[2];
    for (who = 0; who < 2; who++) {
      memcpy(M.ram, base, sizeof base);
      S = r; nl[who] = 0;
      cyc[who] = who ? ref_runOpcode(&S) : spc_runOpcode(&S);
      after[who] = S;
      arrange(r.pc);
      if (!who) memcpy(got, M.ram, sizeof got);
    }
    const Spc *const a = &after[0], *const b = &after[1];
    const char *bad = NULL;
    if (cyc[0] != cyc[1]) bad = "cycles";
    else if (memcmp(&a->a, &b->a, offsetof(Spc, cyclesUsed) - offsetof(Spc, a))) bad = "registers";
    else if (memcmp(got, M.ram, sizeof got)) bad = "memory";
    else if (nl[0] != nl[1] || memcmp(lg[0], lg[1], 4 * nl[0])) bad = "accesses";
    else if (host || g_spc_vars_n) bad = "a pass's ways used";
    if (bad) {
      printf("DIFFERENT, case %u: %s, at %04x: %02x %02x %02x\n", t, bad, r.pc, c[0], c[1], c[2]);
      for (int i = 0; i < 2; i++) { const Spc *s = &after[i];
        printf("  %s a %02x x %02x y %02x sp %02x pc %04x c%d z%d v%d n%d i%d h%d p%d b%d st%d cyc %d:", i ? "ref" : "new", s->a, s->x, s->y, s->sp, s->pc, s->c, s->z, s->v, s->n, s->i, s->h, s->p, s->b, s->stopped, cyc[i]);
        for (uint32_t k = 0; k < nl[i]; k++) printf(" %c%06x", lg[i][k] >> 24, lg[i][k] & 0xffffff); printf("\n"); }
      return 1;
    }
    if (!r.stopped) { const uint8_t op = M.romReadable && r.pc >= 0xffc0 ? boot(r.pc) : c[0]; runs[op]++; }
    rom += M.romReadable && r.pc >= 0xffc0; io += nl[0] && (lg[0][0] >> 24 == 'r' || lg[0][0] >> 24 == 'w'); slow += nl[0] && (lg[0][0] >> 24 == 'R' || lg[0][0] >> 24 == 'W');
  }
  int never = 0; for (int i = 0; i < 256; i++) never += !runs[i];
  printf("same: %u instructions, %u in the boot ROM, %u at registers, %u near the echo, %d opcodes never ran\n", n, rom, io, slow, never);
  return never || !rom || !io || !slow;
}
