/* The sound driver's interpreter, three ways on made-up code and memory
 * (run_int_test.sh runs it in a MIPS emulator): the assembly
 * (spc_int_core.S), the C it falls back on (spc_int.c, spci_step) and the
 * SPC700 (spc.c). The two interpreters must do the same down to each call
 * they make of the host and the clock at it; against the SPC700 the
 * registers, the flags the driver's C keeps, memory, the I/O accesses
 * and the cycles must agree. */
#include <setjmp.h>
#include <stdarg.h>
#include "snes/apu.h"
#include "snes/spc.h"
#include "snes/dsp.h"
#define SPC_HLE_GENERATED 1
#include "snes/spc_hle.h"
#include "snes/apu_dsp_watch.h"

uint32_t spci_step(uint32_t pc);
#undef spci_core
void spci_core(uint32_t pc, uint32_t wait, uint8_t *ram, const uint8_t *watch);
extern uint8_t g_spci_vars[0x2000]; extern uint32_t g_spci_p; extern int32_t g_spci_ports; extern SpciIo g_spci_io;

SpcHleRegs g_spc_hle_regs; Apu *g_spc_hle_apu; int32_t g_spc_hle_left; uint8_t g_spc_hle_changed;
uint8_t g_apu_vars_plain; uint16_t g_spc_hle_ret; uint8_t g_spc_hle_dirty; const uint8_t *g_spc_hle_lines;
#if SNESRECOMP_SPC_LEARN
extern uint16_t g_spc_vars[]; extern uint32_t g_spc_vars_n;
#else
const uint16_t g_spc_vars[1] = {0}; const uint32_t g_spc_vars_n = 0;
#endif

static uint32_t rs = 1;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static uint32_t seed;            /* this case's: what registers read, how far the clock is put back */
static uint32_t lg[400], nl; static int who;
static jmp_buf out; static uint32_t lost_at;
static void note(uint32_t a, uint32_t b, uint32_t c) { if (nl < 390) { lg[nl++] = a; lg[nl++] = b; lg[nl++] = c; } }
static uint8_t io(uint16_t a) { uint32_t h = (seed ^ a) * 2654435761u; return (uint8_t)(h >> 24); }
static int32_t more(int32_t left) { return left + (int32_t)(seed >> 7 & 63) - 8; }
/* The host's rules for the registers the assembly answers itself. A port:
 * read again it is the same, without a word to the host, down to a mark
 * (pmin) and until the host is called for anything else; then it may have
 * changed (in the cases where `vary`: the SPC700 is not compared there). */
static Apu M; static int32_t pmin; static uint8_t pseen, pval[4]; static uint32_t nslow; static bool vary;
static bool own(void) { const uint8_t r = M.dspAdr & 0x7f; return M.feValid && (r & 0xf) != 8 && (r & 0xf) != 9 && r != 0x7c; }
void spc_hle_int_io(SpciIo *io) { io->port_min = INT32_MAX; io->dsp_adr = &M.dspAdr; io->dsp_regs = M.dspRegs; io->fe = (uint8_t *)&M.feValid; }
int32_t spc_hle_ports_min(void) { return pmin; }
static uint8_t port_read(unsigned a) {
  const unsigned k = a - 0xf4;
  if (g_spc_hle_left > pmin) {
    if (pseen >> k & 1) return pval[k];
  } else {
    g_spc_hle_left = more(g_spc_hle_left); pseen = 0; nslow++;
    pmin = g_spc_hle_left - (int32_t)((seed >> 5) + nslow * 11 & 31);
  }
  note('p', a, (uint32_t)g_spc_hle_left);
  pseen |= (uint8_t)(1u << k);
  return pval[k] = (uint8_t)(io((uint16_t)a) + (vary ? nslow : 0));
}
uint8_t spc_hle_io_read(unsigned a) {
  if (a - 0xf4 < 4) return port_read(a);
  if (a == 0xf2) return M.dspAdr;
  if (a == 0xf3 && own()) { g_spc_hle_changed = 1; return M.dspRegs[M.dspAdr & 0x7f]; }
  pmin = INT32_MAX;
  note('r', a, (uint32_t)g_spc_hle_left); g_spc_hle_left = more(g_spc_hle_left); return io(a); }
void spc_hle_io_write(unsigned a, uint8_t v) {
  if (a == 0xf2) { M.dspAdr = M.ram[0xf2] = v; g_spc_hle_changed = 1; if (g_apu_vars_plain == 1 && g_spc_hle_left > 0) return; }
  pmin = INT32_MAX; note('w', a << 8 | v, (uint32_t)g_spc_hle_left); g_apu_vars_plain ^= seed >> 13 & 1; }
static uint32_t nfar;          /* (the assembly's calls of spci_far, which show nothing else) */
uint32_t __real_spci_far(uint32_t pc);
uint32_t __wrap_spci_far(uint32_t pc) { nfar++; return __real_spci_far(pc); }
int32_t spc_hle_due(int32_t left) { if (left < -32000) return left;  pmin = INT32_MAX; note('d', 0, (uint32_t)left); return more(left); }
int32_t spc_hle_edge(int32_t left) { pmin = INT32_MAX; note('e', 0, (uint32_t)left); return more(left); }
int32_t spc_hle_var_store(int32_t left, uint16_t a, uint8_t v) {
  pmin = INT32_MAX; note('v', a << 8 | v, (uint32_t)left); g_spc_hle_changed |= g_spc_hle_apu->ram[a] ^ v; g_spc_hle_apu->ram[a] = v; return more(left); }
void spc_hle_lost(unsigned pc) { lost_at = pc; longjmp(out, 1); }
void spc_hle_yield(int c) { abort(); }
void spc_hle_code_store(unsigned a) { abort(); }
/* the reference's way to memory and registers, and the echo's */
uint8_t apu_cpuRead(Apu *apu, uint16_t a) { if (a == 0xf2) return M.dspAdr; if (a == 0xf3 && own()) return M.dspRegs[M.dspAdr & 0x7f]; if (a >= 0xf0 && a < 0x100) note('r', a, 0); return a >= 0xf0 && a < 0x100 ? io(a) : apu->ram[a]; }
void apu_cpuWrite(Apu *apu, uint16_t a, uint8_t v) { if (a == 0xf2) M.dspAdr = apu->ram[a] = v; else if (a >= 0xf0 && a < 0x100) note('w', a << 8 | v, 0); else apu->ram[a] = v; }
void apu_dspWriteSlow(Apu *apu, uint16_t a, uint8_t v) { if (who < 2) note('W', a, v); apu->ram[a] = v; }
uint8_t apu_dspReadSlow(Apu *apu, uint16_t a) { if (who < 2) note('R', a, 0); return apu->ram[a]; }
bool apu_streamWriteSlowNow(Apu *apu, uint32_t p) { return true; }
bool apu_streamReadSlowNow(Apu *apu, uint32_t p) { return true; }

void apu_feStore(Apu *apu, uint16_t a) {}
void apu_streamLedger(Apu *apu, uint16_t a) {}
uint16_t g_apu_vars_dir; uint32_t g_apu_vars_entry[8];

static Spc S; static Dsp D;
static uint8_t base[0x10000], got[3][0x10000];
static struct { SpcHleRegs r; int32_t left; uint32_t p, lost, nl, lg[400]; uint8_t changed, adr; uint32_t nslow; int32_t ports; } res[3];
static uint32_t runs[256], fell[256];
static uint8_t known[0x2000];                            /* (the variables, as a case starts) */
static struct { uint32_t n; uint16_t a[16]; } lrn[2];    /* what each learned */

int main(int argc, char **argv) {
  const uint32_t n = argc > 1 ? (uint32_t)atoi(argv[1]) : 20000;
  rs = argc > 2 ? (uint32_t)atoi(argv[2]) * 7919u + 1u : 1u;
  M.spc = &S; M.dsp = &D; S.apu = &M; g_spc_hle_apu = &M;
  uint32_t done = 0, lost = 0, over = 0, learned = 0;
  for (uint32_t t = 0; done < n; t++) {
    if ((t & 63) == 0) for (uint32_t i = 0; i < 0x10000; i += 4) { const uint32_t v = rnd(); memcpy(base + i, &v, 4); }
    for (int i = 0; i < 8; i++) base[rnd() & 0x1ff] = (uint8_t)rnd();
    seed = rnd();
    for (uint32_t i = 0; i < 0x2000; i++) g_spci_vars[i] = (uint8_t)(seed & 1 ? 0xff : (i * 167u + seed) >> 3);
    memcpy(known, g_spci_vars, sizeof known);
    vary = seed >> 11 & 1;
    for (int i = 0; i < 0x80; i++) M.dspRegs[i] = (uint8_t)rnd();
    M.feValid = (seed >> 14 & 7) != 0;
    const uint8_t adr0 = rnd() & 7 ? (uint8_t)rnd() : 0x7c;
    for (int i = 0; i < 32; i++) S.dspWatchSync[i] = S.dspWatchLog[i] = (uint8_t)(seed & 6 ? 0 : rnd() & rnd());
    S.dspWatchSync[0] &= 0xfc; S.dspWatchLog[0] &= 0xfc;
    SpcHleRegs r = { .a = (uint8_t)rnd(), .x = (uint8_t)rnd(), .y = (uint8_t)rnd(), .sp = (uint8_t)rnd(),
                     .c = rnd() & 1, .z = rnd() & 1, .n = (uint8_t)rnd(), .v = rnd() & 1 };
    const bool regs = (seed >> 17 & 7) == 0;   /* (nothing but accesses to registers) */
    const uint32_t p0 = regs && (seed & 0x80) ? 0 : rnd() & 0x100, len = 1 + rnd() % 5;
    const uint16_t pc0 = (uint16_t)(0x300 + rnd() % 0xf800);
    const int32_t left0 = (int32_t)(rnd() % 60) - ((seed >> 21 & 15) ? 6 : 32030);   /* (or far past the mark: spci_far) */
    const uint8_t plain = rnd() % 5 ? 1 : (uint8_t)(rnd() % 3);
    if (seed >> 20 & 1) {      /* registers, more often than chance has them */
      base[(uint16_t)(pc0 + 1)] = (uint8_t)(0xe8 + rnd() % 24);
      if (rnd() & 1) base[(uint16_t)(pc0 + 2)] = (uint8_t)(rnd() & 1 ? 0 : 0xf0 + rnd() % 16);
    }
    if (regs) for (uint32_t i = 0, a = pc0; i < len; i++) {
      static const uint8_t two[12] = { 0xe4, 0xeb, 0xf8, 0x64, 0x3e, 0x7e, 0xc4, 0xcb, 0xd8, 0x24, 0x84, 0xab };
      const uint32_t k = rnd() % 14;
      const uint8_t d = (uint8_t)(rnd() % 12 ? 0xf2 + rnd() % 6 : 0xf9 + rnd() % 5);
      if (k < 12) { base[(uint16_t)a++] = two[k]; base[(uint16_t)a++] = d; }
      else {                   /* MOV $F2,#i, often of a register that is not the driver's own */
        static const uint8_t odd[4] = { 0x7c, 0xfc, 0x38, 0x59 };
        base[(uint16_t)a++] = 0x8f; base[(uint16_t)a++] = (uint8_t)(rnd() & 1 ? odd[rnd() & 3] : rnd()); base[(uint16_t)a++] = 0xf2;
      }
    }
    /* the SPC700: `len` instructions; then a jump to the wait is put where it is */
    uint16_t at = 0, wait = 0; uint32_t cyc = 0; uint8_t ops[8] = {0};
    bool ok = true; uint8_t keep[3];
    const bool fall = (seed >> 9 & 3) == 0;   /* (the wait is the next instruction, a timer's read) */
    for (int pass = 0; pass < 2 && ok; pass++) {
      memcpy(M.ram, base, 0x10000); M.dspAdr = adr0;
      S.a = r.a; S.x = r.x; S.y = r.y; S.sp = r.sp; S.pc = pc0; S.c = r.c; S.z = r.z == 0; S.n = r.n >> 7; S.v = r.v;
      S.p = p0 != 0; S.h = S.i = S.b = S.stopped = false;
      who = 2; nl = 0; cyc = 0;
      for (uint32_t i = 0; i < len + (uint32_t)(pass && !fall); i++) {
        if (i < len) {
          const uint8_t op = M.ram[S.pc]; ops[i] = op;
          if (S.pc >= 0xffb0 || S.pc < 0x300) { ok = false; break; }
          if (op == 0x0d || op == 0x8e || op == 0xdf || op == 0xbe || op == 0x7f || op == 0x0f || op == 0xef || op == 0xff) { if (i || pass) { ok = false; break; } }
          if (op == 0x0d || op == 0x8e || op == 0xdf || op == 0xbe || op == 0x7f || op == 0x0f || op == 0xef || op == 0xff) goto unlifted;
        }
        cyc += (uint32_t)spc_runOpcode(&S);
        if (pass && i < len - fall && S.pc == wait) { ok = false; break; }
      }
      if (!ok) break;
      if (!pass) {
        at = S.pc;
        if (at < 0x300 || at >= 0xffb0) { ok = false; break; }
        do wait = (uint16_t)(0x300 + rnd() % 0xf800); while ((uint16_t)(wait - at + 8) < 16 || (uint16_t)(wait - pc0 + 32) < 64);
        memcpy(keep, base + at, 3);
        if (fall) {
          if (at == pc0) { ok = false; break; }   /* (a turn from the wait: its first instruction is the C's, run()) */
          static const uint8_t rd[6] = { 0xec, 0xe5, 0xe9, 0xeb, 0xe4, 0xf8 };
          const uint32_t k = rnd() % (S.p ? 3 : 6);
          wait = at; base[at] = rd[k]; base[at + 1] = (uint8_t)(0xfd + rnd() % 3); if (k < 3) base[at + 2] = 0;
          continue;
        }
        base[at] = 0x5f; base[at + 1] = (uint8_t)wait; base[at + 2] = (uint8_t)(wait >> 8);
        if (rnd() % 3 == 0) {   /* or a branch there, which counts where it is taken */
          static const uint8_t br[] = { 0x2f, 0xf0, 0xd0, 0x90, 0xb0, 0x10, 0x30, 0x50, 0x70, 0xfe, 0x6e, 0x2e, 0xde, 0x03, 0x13 };
          const uint32_t k = rnd() % sizeof br, n = k < 10 ? 2 : 3;
          uint16_t to; int32_t rel;
          do { rel = (int32_t)(rnd() & 0xff) - 128; to = (uint16_t)(at + (int32_t)n + rel); } while (to < 0x300 || to >= 0xffb0 || (uint16_t)(to - at + 8) < 16);
          if ((uint16_t)(to - pc0 + 32) >= 64) {
            wait = to; base[at] = (uint8_t)(br[k] | (k > 12 ? (rnd() & 7) << 5 : 0)); base[at + 1] = (uint8_t)rnd(); base[at + n - 1] = (uint8_t)rel;
          }
        }
      } else if (S.pc != wait || (fall && memcmp(M.ram + at, base + at, 3))) ok = false;   /* (or the wait was written over: no timer's read now, and gone past) */
    }
    if (0) {
  unlifted:
      wait = 0x200; at = 0; memcpy(keep, base, 3); goto both;
    }
    if (!ok) { if (at) memcpy(base + at, keep, 3); continue; }
    res[2].r = (SpcHleRegs){ .a = S.a, .x = S.x, .y = S.y, .sp = S.sp, .c = S.c, .z = !S.z, .n = S.n, .v = S.v };
    res[2].p = S.p ? 0x100 : 0; memcpy(got[2], M.ram, 0x10000); res[2].adr = M.dspAdr; res[2].nl = nl; memcpy(res[2].lg, lg, sizeof lg);
  both:;
    /* The ports read for too long: the assembly hands over. C goes on from
     * there, and all must be as if it had not. (An instruction that reads
     * twice may start again after its first read, which only a port's can
     * be: that is seen here, and not by the driver.) */
    bool handed = false, astray = false, few = seed >> 27 < 8;
    for (uint32_t i = 0; i < len; i++) if (ops[i] == 0x69 || ops[i] == 0x1f) few = false;
    for (who = 1; who >= 0; who--) {
      memcpy(M.ram, base, 0x10000); M.dspAdr = adr0; pmin = INT32_MAX; pseen = 0; nslow = 0;
#if SNESRECOMP_SPC_LEARN
      memcpy(g_spci_vars, known, sizeof known); g_spc_vars_n = 0; memset(lrn[who].a, 0, sizeof lrn[who].a);
#endif
      memset(&g_spci_io, 0x55, sizeof g_spci_io); spc_hle_int_io(&g_spci_io);
      g_spc_hle_regs = r; g_spci_p = p0; g_spci_ports = who || !few ? 1000 : (int32_t)(seed >> 25 & 3); g_spc_hle_left = left0; g_apu_vars_plain = plain; g_spc_hle_changed = 0; nl = 0; lost_at = 0;
      if (!who && vary && res[1].lost >> 31) { astray = true; break; }   /* (a port that changed took it elsewhere) */
      if (argc > 3 && who == 0) { printf("case %u:", (unsigned)t); for (int i = 0; i < 14; i++) printf(" %02x", base[(uint16_t)(pc0 + i)]); printf("\n"); fflush(stdout); }   /* (for a crash) */
      if (!setjmp(out)) {
        if (who == 0) spci_core(pc0, wait, M.ram, S.dspWatchSync);
        else {
          uint32_t pc = pc0, k = 0;
          do pc = spci_step(pc); while (pc != wait && ++k <= len);
          if (pc != wait) lost_at = pc | 0x80000000u;   /* (gone astray) */
        }
      }
      if (!who && at && lost_at && few && g_spci_ports <= 0) {
        uint32_t pc = lost_at & 0xffff, k = 0;
        g_spci_ports = 1000; lost_at = 0; over++; handed = true;   /* (the host asks what changed only of a pass that came to its end) */
        do pc = spci_step(pc); while (pc != wait && ++k <= len);
      }
      res[who].r = g_spc_hle_regs; res[who].left = g_spc_hle_left; res[who].p = g_spci_p; res[who].lost = lost_at;
      res[who].nl = nl; memcpy(res[who].lg, lg, sizeof lg); res[who].changed = g_spc_hle_changed; memcpy(got[who], M.ram, 0x10000); res[who].adr = M.dspAdr; res[who].nslow = nslow; res[who].ports = g_spci_ports;
#if SNESRECOMP_SPC_LEARN
      lrn[who].n = g_spc_vars_n; memcpy(lrn[who].a, g_spc_vars, 2 * (g_spc_vars_n < 16 ? g_spc_vars_n : 16));
      if (who) learned += g_spc_vars_n;
#endif
    }
    if (astray) { memcpy(base + at, keep, 3); continue; }
    const char *bad = NULL;
#define SAME(i, j, f) (res[i].r.f == res[j].r.f)
#define ZN(i, j) (!res[i].r.z == !res[j].r.z && (i == 2 || j == 2 ? (res[i].r.n >> 7 & 1) == res[j].r.n : ((res[i].r.n ^ res[j].r.n) & 0x80) == 0))
#define REGS(i, j) (SAME(i, j, a) && SAME(i, j, x) && SAME(i, j, y) && SAME(i, j, sp) && !res[i].r.c == !res[j].r.c && !res[i].r.v == !res[j].r.v && ZN(i, j) && res[i].p == res[j].p)
    if (!REGS(0, 1)) bad = "the assembly and the C: registers";
    else if (res[0].left != res[1].left) bad = "the assembly and the C: cycles";
    else if (res[0].lost != res[1].lost) bad = "the assembly and the C: where the SPC700 takes over";
    else if (res[0].nl != res[1].nl || memcmp(res[0].lg, res[1].lg, 4 * res[0].nl)) bad = "the assembly and the C: calls of the host";
    else if (!few && res[0].ports != res[1].ports) bad = "the assembly and the C: port reads counted";
    else if (res[0].adr != res[1].adr) bad = "the assembly and the C: $F2";
    else if (memcmp(got[0], got[1], 0x10000)) bad = "the assembly and the C: memory";
    else if (memcmp(&lrn[0], &lrn[1], sizeof lrn[0])) bad = "the assembly and the C: the variables learned";
    else if (!res[0].lost && !handed && !res[0].changed != !res[1].changed) bad = "the assembly and the C: whether memory changed";
    else if (!at) { if (res[0].lost != (pc0 | p0 << 8)) bad = "not left to the SPC700"; lost++; }
    else if (!vary) {
      uint32_t w[2][200], nw[2] = {0, 0};
      int32_t put = (int32_t)res[1].nslow * more(0);      /* what the host's calls put back on the clock */
      for (int k = 0; k < 2; k++) for (uint32_t i = 0; i < res[k + 1].nl; i += 3) {
        const uint32_t c = res[k + 1].lg[i];
        /* (the read an instruction makes of $F2-$F7 before it writes them is left out: SPCIO=1) */
        if (c == 'w' && res[k + 1].lg[i + 1] >> 8 == 0xf2) continue;
        if (c == 'w' || (c == 'r' && res[k + 1].lg[i + 1] - 0xf2 >= 6)) w[k][nw[k]++] = res[k + 1].lg[i + 1];
        if (!k && (c == 'r' || c == 'd' || c == 'e' || c == 'v')) put += more(0);
      }
      if (!REGS(1, 2)) bad = "the C and the SPC700: registers";
      else if (res[1].adr != res[2].adr) bad = "the C and the SPC700: $F2";
      else if (memcmp(got[1], got[2], 0x10000)) bad = "the C and the SPC700: memory";
      else if (nw[0] != nw[1] || memcmp(w[0], w[1], 4 * nw[0])) bad = "the C and the SPC700: register accesses";
      else if (left0 + put - (int32_t)cyc != res[1].left) bad = "the C and the SPC700: cycles";
    }
    if (bad) {
      printf("DIFFERENT, case %u: %s\n  from $%04x to %04x:", (unsigned)t, bad, pc0, wait);
      for (int i = 0; i < 14; i++) printf(" %02x", base[(uint16_t)(pc0 + i)]);
      for (int i = 0; i < 3; i++) printf("\n  a %02x x %02x y %02x sp %02x c %d z %d n %d v %d p %03x left %d lost %x", res[i].r.a, res[i].r.x, res[i].r.y, res[i].r.sp,
                                       res[i].r.c, res[i].r.z, res[i].r.n, res[i].r.v, (unsigned)res[i].p, (int)res[i].left, (unsigned)res[i].lost);
      for (int i = 0; i < 2; i++) { printf("\n  %s:", i ? "C       " : "assembly"); for (uint32_t k = 0; k < res[i].nl; k += 3) printf(" %c %x@%d", (int)res[i].lg[k], (unsigned)res[i].lg[k + 1], (int)res[i].lg[k + 2]); }
      printf("\n");
      return 1;
    }
    if (at) { memcpy(base + at, keep, 3); for (uint32_t i = 0; i < len; i++) runs[ops[i]]++; }
    done++;
  }
  int never = 0;
  for (int i = 0; i < 256; i++) if (!runs[i] && !(i == 0x0d || i == 0x8e || i == 0xdf || i == 0xbe || i == 0x7f || i == 0x0f || i == 0xef || i == 0xff)) { n >= 20000 && printf("opcode %02x never ran\n", i); never++; }
  printf("same: %u cases, %u left to the SPC700, %u at the end of the port reads, %u far past the mark, %u variables learned\n", (unsigned)done, (unsigned)lost, (unsigned)over, (unsigned)nfar, (unsigned)learned);
  return never != 0 || !nfar || (SNESRECOMP_SPC_LEARN && !learned);
}
