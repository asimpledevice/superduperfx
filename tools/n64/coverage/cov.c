/* cov.c - headless SNES coverage explorer (proof of concept, host tool).
 *
 * The runner's 65816 interpreter (interp816.c, the LLE reference) and SPC700
 * core (spc.c) on a minimal LoROM SNES: bus, DMA, NMI/IRQ timing, math and
 * status registers, SPC700 ports and timers. No picture, no S-DSP sound
 * (its registers read back what was written).
 *
 * Explores a ROM with: a plain run (no input), coverage-guided input
 * fuzzing from snapshots, dispatch-table enumeration, and frontier-branch
 * solving (write the RAM value the branch tests, or force the branch).
 * Then static tracing from what ran, and superset scoring of the rest.
 *
 * The sound CPU's instructions are recorded too ("SPC700 recording" below:
 * spc_cov.bin, spc_sites.txt, spc_image_N.bin), for lifting the sound driver.
 *
 *   cov ROM OUTDIR SECONDS
 *   cov ROM OUTDIR 0 MODE FRAMES    one plain run from reset (T1TRACE: below)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include "interp816.h"
#include "spc.h"
#include "dsp.h"
#include <stddef.h>
/* the S-DSP's simulation state: its registers up to the output ring (which is off) */
#define DSP_STATE (offsetof(Dsp, sampleBuffer) - offsetof(Dsp, ram))
#include "tables.h"

#define NW 4                 /* worker processes */
#define POOL_MAX 6000
#define SITE_CAP (1 << 16)
#define JOB_MAX 20000
#define NOTRIG 0xFFFFFFFFu
#define WIN_FRAMES 120

/* ---------------- ROM ---------------- */
static uint8_t *g_rom; static uint32_t g_romsize, g_rommask, g_sramsize;

static inline bool is_sram(uint32_t a) {
  uint32_t b = (a >> 16) & 0xFF, o = a & 0xFFFF;
  if (!g_sramsize || o >= 0x8000) return false;
  return (b >= 0x70 && b <= 0x7D) || b >= 0xF0;
}
static inline int32_t rom_off(uint32_t a) {
  uint32_t b = (a >> 16) & 0xFF, o = a & 0xFFFF, bb = b & 0x7F;
  if (b == 0x7E || b == 0x7F) return -1;
  if (bb < 0x40 && o < 0x8000) return -1;
  if (is_sram(a)) return -1;
  return (int32_t)(((bb << 15) | (o & 0x7FFF)) & g_rommask);
}
static inline uint32_t off_addr(uint32_t off) {   /* canonical LoROM address of a ROM offset */
  return ((off >> 15) << 16) | 0x8000 | (off & 0x7FFF);
}

/* ---------------- machine state ---------------- */
typedef struct {
  uint8_t wram[0x20000];
  uint8_t sram[0x8000];
  uint8_t vram[0x10000];
  uint8_t oam[544], cgram[512];
  uint8_t preg[0x40]; uint16_t scr[8]; uint8_t scrlatch;
  uint16_t vaddr; uint8_t vmain;
  uint16_t oamaddr; uint8_t cgaddr; bool cglow;
  int16_t m7a; uint8_t m7latch; int8_t m7b;
  uint32_t wmadd;
  uint8_t nmitimen, wrmpya; uint16_t wrdiv; uint16_t htime, vtime;
  uint16_t rddiv, rdmpy;
  bool nmiFlag, irqFlag, inVblank;
  uint16_t joyAuto, joyShift;
  uint8_t dma[0x80]; uint8_t hdmaen;
  uint8_t mdr;
  uint64_t master; uint32_t line, hpos, frame;
  uint64_t spcCycles;
  bool latched, hflip, vflip; uint16_t hlat, vlat;
  uint64_t rng; uint16_t pad, hold; uint8_t inputMode;
  bool tainted;   /* an action changed this state (or one it came from) */
} Sys;
typedef struct {
  uint8_t ram[0x10000]; bool romReadable; uint8_t dspAdr; uint8_t inPorts[6], outPorts[4];
  Timer timer[3];
  uint8_t dsp[DSP_STATE];
} ApuSnap;
typedef struct { Sys sys; Interp816 cpu; Spc spc; ApuSnap apu; } State;

/* (what dsp.c's host side links against; none of it runs here) */
int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
static Sys S; static Interp816 *C; static Apu *A; static Spc *P; static Dsp *D;

static void st_save(State *st) {
  st->sys = S; st->cpu = *C; st->spc = *P;
  memcpy(st->apu.ram, A->ram, 0x10000); st->apu.romReadable = A->romReadable; st->apu.dspAdr = A->dspAdr;
  memcpy(st->apu.inPorts, A->inPorts, 6); memcpy(st->apu.outPorts, A->outPorts, 4);
  memcpy(st->apu.timer, A->timer, sizeof A->timer);
  memcpy(st->apu.dsp, D->ram, DSP_STATE);
}
static void st_load(const State *st) {
  S = st->sys; *C = st->cpu; *P = st->spc;
  memcpy(A->ram, st->apu.ram, 0x10000); A->romReadable = st->apu.romReadable; A->dspAdr = st->apu.dspAdr;
  memcpy(A->inPorts, st->apu.inPorts, 6); memcpy(A->outPorts, st->apu.outPorts, 4);
  memcpy(A->timer, st->apu.timer, sizeof A->timer);
  memcpy(D->ram, st->apu.dsp, DSP_STATE);
}

/* ---------------- shared exploration state ---------------- */
typedef struct {
  uint32_t site, target; int32_t tab; uint8_t op, stride, used; uint16_t x;
} SiteRec;
enum { M_PLAIN, M_FUZZ, M_DISPATCH, M_FSOLVE, M_FFORCE, M_FCONC, M_DCONC, M_N };
static const char *kMethod[M_N] = { "plain run", "input fuzzing", "dispatch tables", "frontier: RAM solve", "frontier: forced branch", "frontier: concolic", "dispatch: concolic" };
enum { A_NONE, A_SETOPND, A_SETPC, A_SETX, A_SETPTR, A_SETSTK };
typedef struct {
  int snap; uint64_t seed; int frames, maxwait; uint32_t trig_pc;
  uint8_t action, method, reseed, mode, mode_after, width; uint32_t a1;
} Job;
typedef struct {
  int pool_n, job_next, job_n; double deadline; uint64_t derails[M_N], rolled[M_N];
  uint64_t newi[M_N], jobs[M_N], fired[M_N], frames;
  uint64_t conc[16];  /* (conc.inc's statistics, CS_*) */
  uint64_t dconc[16]; /* (the same for the jump tables' concolic jobs, M_DCONC) */
  uint64_t closs[4];  /* (why tracing was lost) */
  uint32_t hwreg[0x6000];   /* (conditions from tagged constants only, by tag - $2000: registers, DMA, $2180, unlifted opcodes) */
  Job job[JOB_MAX];
  uint64_t site_key[SITE_CAP]; SiteRec site[SITE_CAP];
} Shared;
static Shared *SH;
static State *POOL;
static uint8_t *COV, *CLEAN, *ENT, *BR, *ROMDATA, *TRIED;
static uint8_t *CRES;   /* (COV_CONC) a frontier branch's concolic job: 1 opened it, 2 failed */
static uint8_t *CRESD;  /* (COV_CONC) a jump table target's concolic job, by target: 1 reached it, 2 failed */ static uint32_t *ORIGIN;
/* Observed state per instruction (the recomper's guarded facts, saved as
 * facts.bin): D and DB as first seen and whether they varied, whether D
 * (decimal) was ever set, the stack pointer's range, and a run count.
 * Updated without locks: a race only weakens a hint the recomper guards. */
enum { F_SEEN = 1, F_DVAR = 2, F_DBVAR = 4, F_DEC = 8, F_EMU = 16 };
static uint16_t *FD, *FSMIN, *FSMAX; static uint8_t *FDB, *FF; static uint32_t *HIT;

static void *shmap(size_t n) {
  void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
  return p;
}

/* ---------------- per-process run state ---------------- */
static uint32_t g_fetch_lo, g_fetch_hi;
static int32_t g_ring[16]; static unsigned g_ringn;
static bool g_prev_valid, g_force_entry; static uint32_t g_prev_pc; static uint8_t g_prev_op, g_prev_len; static uint16_t g_prev_x;
static int g_method; static State *g_wbuf; static int g_win_snap; static uint32_t g_win_frame;
static uint64_t g_job_new;
/* rollback: bits this job set first, with the instruction count when set */
typedef struct { uint8_t *p; uint8_t bit; uint64_t at; } Ev;
#define EVN 65536
static Ev g_ev[EVN]; static uint64_t g_evn, g_icount; static bool g_fired, g_derailed;
static inline void ev_push(uint8_t *p, uint8_t bit) { Ev *e = &g_ev[g_evn++ & (EVN - 1)]; e->p = p; e->bit = bit; e->at = g_icount; }
static uint64_t ev_rollback(uint64_t window) {
  uint64_t n = 0;
  for (uint64_t k = 0; k < EVN && k < g_evn; k++) {
    Ev *e = &g_ev[(g_evn - 1 - k) & (EVN - 1)];
    if (g_icount - e->at > window) break;
    __atomic_fetch_and(e->p, (uint8_t)~e->bit, __ATOMIC_RELAXED);
    n++;
  }
  g_evn = 0;
  return n;
}

static int win_commit(void) {
  if (g_win_snap < 0) {
    int idx = __atomic_fetch_add(&SH->pool_n, 1, __ATOMIC_RELAXED);
    if (idx >= POOL_MAX) { g_win_snap = 0; return 0; }
    memcpy(&POOL[idx], g_wbuf, sizeof(State));
    g_win_snap = idx;
  }
  return g_win_snap;
}
static void win_start(void) { st_save(g_wbuf); g_win_snap = -1; g_win_frame = S.frame; }

/* ---------------- APU (SPC side I/O, for spc.c) ---------------- */
static const uint8_t kBootRom[0x40] = {
  0xcd, 0xef, 0xbd, 0xe8, 0x00, 0xc6, 0x1d, 0xd0, 0xfc, 0x8f, 0xaa, 0xf4, 0x8f, 0xbb, 0xf5, 0x78,
  0xcc, 0xf4, 0xd0, 0xfb, 0x2f, 0x19, 0xeb, 0xf4, 0xd0, 0xfc, 0x7e, 0xf4, 0xd0, 0x0b, 0xe4, 0xf5,
  0xcb, 0xf4, 0xd7, 0x00, 0xfc, 0xd0, 0xf3, 0xab, 0x01, 0x10, 0xef, 0x7e, 0xf4, 0x10, 0xeb, 0xba,
  0xf6, 0xda, 0x00, 0xba, 0xf4, 0xc4, 0xf4, 0xdd, 0x5d, 0xd0, 0xdb, 0x1f, 0x00, 0x00, 0xc0, 0xff
};
uint8_t apu_cpuRead(Apu *apu, uint16_t adr) {
  switch (adr) {
    case 0xf0: case 0xf1: case 0xfa: case 0xfb: case 0xfc: return 0;
    case 0xf2: return apu->dspAdr;
    case 0xf3: return dsp_read(D, apu->dspAdr & 0x7f);
    case 0xf4: case 0xf5: case 0xf6: case 0xf7: case 0xf8: case 0xf9: return apu->inPorts[adr - 0xf4];
    case 0xfd: case 0xfe: case 0xff: { uint8_t r = apu->timer[adr - 0xfd].counter; apu->timer[adr - 0xfd].counter = 0; return r; }
  }
  if (apu->romReadable && adr >= 0xffc0) return kBootRom[adr - 0xffc0];
  return apu->ram[adr];
}
void apu_cpuWrite(Apu *apu, uint16_t adr, uint8_t val) {
  switch (adr) {
    case 0xf1:
      for (int i = 0; i < 3; i++) {
        if (!apu->timer[i].enabled && (val & (1 << i))) { apu->timer[i].divider = 0; apu->timer[i].counter = 0; }
        apu->timer[i].enabled = val & (1 << i);
      }
      if (val & 0x10) { apu->inPorts[0] = 0; apu->inPorts[1] = 0; }
      if (val & 0x20) { apu->inPorts[2] = 0; apu->inPorts[3] = 0; }
      apu->romReadable = val & 0x80;
      break;
    case 0xf2: apu->dspAdr = val; break;
    case 0xf3: if (apu->dspAdr < 0x80) dsp_write(D, apu->dspAdr, val); break;
    case 0xf4: case 0xf5: case 0xf6: case 0xf7: apu->outPorts[adr - 0xf4] = val; break;
    case 0xf8: case 0xf9: apu->inPorts[adr - 0xf4] = val; break;
    case 0xfa: case 0xfb: case 0xfc: apu->timer[adr - 0xfa].target = val; break;
  }
  apu->ram[adr] = val;
}
/* ---------------- SPC700 recording ---------------- */
/* What the sound CPU ran, for lifting the sound driver at recompile time
 * (docs/n64/TODO.md section 4). Sound RAM is loaded and rewritten at run
 * time, so an instruction is a place and its bytes: (pc, length, bytes).
 * The same pc with other bytes (a loader, then the driver over it; a patched
 * operand) is another record. The boot ROM's own code is not recorded.
 *
 * spc_cov.bin   16-byte records: pc (2), length, flags (SF_*), the bytes
 *               (3, unused ones 0), 0, runs (4), runs in clean state (4)
 * spc_sites.txt the targets of JMP [!a+X]: site target runs
 * spc_image_N.bin  sound RAM (64 KB) when the boot ROM jumped to uploaded
 *               code, and at the end of each plain run (summary.txt lists
 *               them); the settled image is what a lift translates whole
 * Clean: before any exploration action changed the state (as CLEAN is for
 * the 65816). A derailed job's SPC records are not rolled back: use the
 * clean count to tell code the game itself reached. */
static const char kSpcLenStr[257] =
  "1123231223323131" "2123233231221133" "1123231223323132" "2123233231221123"
  "1123231223323132" "2123233231221133" "1123231223323131" "2123233231221121"
  "1123231223323213" "2123233231221111" "1123231223323211" "2123233231221111"
  "1123231223323211" "2123233222221131" "1123231223323111" "2123233222321121";
static inline uint8_t spc_len(uint8_t op) { return (uint8_t)(kSpcLenStr[op] - '0'); }
/* whether an opcode can go on anywhere but the next instruction: branches
 * (BPL..BEQ, BRA, BBS/BBC, CBNE, DBNZ), JMP, CALL, PCALL, TCALL, RET, RETI, BRK */
static inline bool spc_transfers(uint8_t op) {
  const uint8_t lo = op & 15;
  return (lo == 0 && (op & 0x10)) || lo == 1 || lo == 3 || op == 0x2f || op == 0x2e || op == 0xde || op == 0x6e || op == 0xfe ||
         op == 0x5f || op == 0x1f || op == 0x3f || op == 0x4f || op == 0x6f || op == 0x7f || op == 0x0f;
}
enum { SF_ENTERED = 1, SF_CLEAN = 2 };   /* reached other than by falling into it; ran in clean state */
typedef struct { uint16_t pc; uint8_t len, flags, b[3], pad; uint32_t hits, clean; } SpcRec;
enum { SPC_CAP = 1 << 16, SPC_SITE_CAP = 1 << 12, SPC_IMG_MAX = 16 };
enum { IMG_BOOT, IMG_PLAIN_END };
typedef struct { uint16_t entry; uint8_t kind, clean; uint32_t hash, frame; } SpcImgMeta;
typedef struct {
  uint64_t key[SPC_CAP]; SpcRec rec[SPC_CAP];
  uint64_t site_key[SPC_SITE_CAP]; uint32_t site_hits[SPC_SITE_CAP];
  uint32_t img_n, img_more, full, len_odd;
  SpcImgMeta img[SPC_IMG_MAX]; uint8_t ram[SPC_IMG_MAX][0x10000];
} SpcShared;
static SpcShared *SP;
static uint32_t g_spc_last[0x10000];     /* per process: pc -> its last record + 1 */
static bool g_spc_prev_valid, g_spc_prev_boot; static uint16_t g_spc_prev_pc; static uint8_t g_spc_prev_op, g_spc_prev_len;

static void spc_image(int kind, uint16_t entry) {
  uint32_t h = 2166136261u;
  for (uint32_t i = 0; i < 0x10000; i++) h = (h ^ A->ram[i]) * 16777619u;
  const uint32_t n = __atomic_load_n(&SP->img_n, __ATOMIC_RELAXED);
  for (uint32_t i = 0; i < n && i < SPC_IMG_MAX; i++)
    if (SP->img[i].hash == h && SP->img[i].kind == kind && SP->img[i].entry == entry) return;
  const uint32_t idx = __atomic_fetch_add(&SP->img_n, 1, __ATOMIC_RELAXED);
  if (idx >= SPC_IMG_MAX) { __atomic_fetch_add(&SP->img_more, 1, __ATOMIC_RELAXED); return; }
  memcpy(SP->ram[idx], A->ram, 0x10000);
  SP->img[idx] = (SpcImgMeta){ entry, (uint8_t)kind, !g_fired, h, S.frame };
}
static void spc_site(uint16_t site, uint16_t target) {
  const uint64_t key = ((uint64_t)site << 16 | target) + 1;
  uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 52);
  for (int probe = 0; probe < 64; probe++, h = (h + 1) & (SPC_SITE_CAP - 1)) {
    uint64_t cur = __atomic_load_n(&SP->site_key[h], __ATOMIC_RELAXED);
    if (cur == 0) {
      uint64_t z = 0;
      if (__atomic_compare_exchange_n(&SP->site_key[h], &z, key, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) cur = key;
      else cur = z;
    }
    if (cur == key) { __atomic_fetch_add(&SP->site_hits[h], 1, __ATOMIC_RELAXED); return; }
  }
}
/* the instruction the SPC700 is about to run */
static inline void spc_record(void) {
  const uint16_t pc = P->pc;
  const bool boot = A->romReadable && pc >= 0xffc0;
  if (boot) { g_spc_prev_valid = true; g_spc_prev_boot = true; g_spc_prev_pc = pc; g_spc_prev_op = kBootRom[pc - 0xffc0]; g_spc_prev_len = spc_len(g_spc_prev_op); return; }
  const uint8_t op = A->ram[pc], len = spc_len(op);
  const uint8_t b1 = len > 1 ? A->ram[(uint16_t)(pc + 1)] : 0, b2 = len > 2 ? A->ram[(uint16_t)(pc + 2)] : 0;
  bool entered = false;
  if (g_spc_prev_valid) {
    const uint16_t adv_ = (uint16_t)(pc - g_spc_prev_pc);
    entered = adv_ != g_spc_prev_len;
    if (entered && !g_spc_prev_boot && !spc_transfers(g_spc_prev_op)) SP->len_odd++;   /* (the length table is wrong for that opcode: see summary) */
    if (g_spc_prev_boot) spc_image(IMG_BOOT, pc);                              /* the boot ROM jumped to uploaded code */
    else if (g_spc_prev_op == 0x1f && entered) spc_site(g_spc_prev_pc, pc);    /* JMP [!a+X] */
  }
  g_spc_prev_valid = true; g_spc_prev_boot = false; g_spc_prev_pc = pc; g_spc_prev_op = op; g_spc_prev_len = len;
  SpcRec *r = NULL;
  const uint32_t l = g_spc_last[pc];
  if (l && SP->rec[l - 1].b[0] == op && SP->rec[l - 1].b[1] == b1 && SP->rec[l - 1].b[2] == b2) r = &SP->rec[l - 1];
  else {
    const uint64_t key = ((uint64_t)pc | (uint64_t)op << 16 | (uint64_t)b1 << 24 | (uint64_t)b2 << 32) + 1;
    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 48);
    for (int probe = 0; probe < 256 && !r; probe++, h = (h + 1) & (SPC_CAP - 1)) {
      uint64_t cur = __atomic_load_n(&SP->key[h], __ATOMIC_RELAXED);
      if (cur == 0) {
        uint64_t z = 0;
        if (__atomic_compare_exchange_n(&SP->key[h], &z, key, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
          SpcRec *n = &SP->rec[h];
          n->pc = pc; n->len = len; n->b[0] = op; n->b[1] = b1; n->b[2] = b2;
          cur = key;
        } else cur = z;
      }
      if (cur == key) { r = &SP->rec[h]; g_spc_last[pc] = h + 1; }
    }
    if (!r) { SP->full++; return; }
  }
  __atomic_fetch_add(&r->hits, 1, __ATOMIC_RELAXED);
  uint8_t f = r->flags | (entered ? SF_ENTERED : 0);
  if (!g_fired) { __atomic_fetch_add(&r->clean, 1, __ATOMIC_RELAXED); f |= SF_CLEAN; }
  if (f != r->flags) __atomic_fetch_or(&r->flags, f, __ATOMIC_RELAXED);
}

static FILE *g_spcpw;   /* SPCPW=file, one-job mode: the port writes with the SPC cycle each lands at (spc_check) */
/* c SPC cycles of the timers and the S-DSP, as runner/src/snes/apu.c steps
 * them (a driver can read ENVX, OUTX and ENDX, which only the DSP changes,
 * and the echo writes sound RAM). */
static void apu_tick(int c) {
  for (int k = 0; k < c; k++) {
    if (((S.spcCycles + (unsigned)k) & 0x1f) == 0) dsp_cycle(D);
    for (int i = 0; i < 3; i++) {
      Timer *t = &A->timer[i];
      if (t->cycles == 0) {
        t->cycles = i == 2 ? 16 : 128;
        if (t->enabled && ++t->divider == t->target) { t->divider = 0; t->counter = (t->counter + 1) & 0xf; }
      }
      t->cycles--;
    }
  }
  S.spcCycles += (unsigned)c;
}
static void apu_catchup(void) {
  const uint64_t target = (S.master * 1024000ull) / 21477272ull;
  while (S.spcCycles < target) {
    spc_record();
    int c = spc_runOpcode(P);
    if (c <= 0) c = 2;
    apu_tick(c);
  }
}

/* ---------------- timing ---------------- */
static void fire_irq(void) { S.irqFlag = true; C->irqWanted = true; }
static uint32_t g_histfrom;
static uint32_t *g_hist, g_r4016, g_r4218;
static void frame_input(void) {
  if (!S.inputMode) { S.pad = 0; return; }
  if (S.inputMode == 3 && S.frame >= 2400) S.inputMode = 1;
  if (S.inputMode == 5 && S.frame >= 2400) S.inputMode = 4;
  if (S.inputMode == 2 || S.inputMode == 3 || S.inputMode == 5) {   /* diagnostic script: Start, then A, every 120 frames */
    const uint32_t f = S.frame % 120;
    S.pad = f < 6 ? 0x1000 : (f >= 60 && f < 66) ? 0x0080 : 0; return;
  }
  if (S.hold == 0) {
    S.rng = S.rng * 6364136223846793005ull + 1442695040888963407ull;
    uint32_t r = (uint32_t)(S.rng >> 33);
    uint16_t p = 0;
    static const uint16_t dirs[9] = { 0, 0x0800, 0x0400, 0x0200, 0x0100, 0x0A00, 0x0900, 0x0600, 0x0500 };
    p |= dirs[r % 9]; r /= 9;
    if (r & 1) p |= 0x8000;          /* B */
    if (r & 2) p |= 0x4000;          /* Y */
    if (r & 4) p |= 0x0080;          /* A */
    if ((r & 0x18) == 0x18) p |= 0x0040;   /* X */
    if ((r & 0x60) == 0x60) p |= 0x0020;   /* L */
    if ((r & 0x180) == 0x180) p |= 0x0010; /* R */
    if ((r >> 9) % 25 == 0) p |= 0x1000;   /* Start */
    if ((r >> 9) % 97 == 1) p |= 0x2000;   /* Select */
    if (S.inputMode == 4) p &= ~0x3000;   /* no Start/Select */
    S.pad = p;
    S.hold = 4 + (r >> 16) % 40;
  }
  S.hold--;
}
static void new_line(void) {
  S.line++;
  if (S.line >= 262) { S.line = 0; S.frame++; S.inVblank = false; S.nmiFlag = false; }
  if (S.line == 225) {
    S.inVblank = true; S.nmiFlag = true;
    if (S.nmitimen & 0x80) C->nmiWanted = true;
    frame_input();
    if (S.nmitimen & 1) S.joyAuto = S.pad;
  }
  if (((S.nmitimen >> 4) & 3) == 2 && S.line == S.vtime) fire_irq();
  apu_catchup();
}
static void advance(uint32_t n) {
  while (n) {
    uint32_t step = n, to_end = 1364 - S.hpos;
    if (step > to_end) step = to_end;
    const uint32_t h0 = S.hpos;
    S.hpos += step; S.master += step; n -= step;
    const uint8_t mode = (S.nmitimen >> 4) & 3;
    if (mode == 1 || (mode == 3 && S.line == S.vtime)) {
      const uint32_t ht = (uint32_t)S.htime * 4;
      if (h0 <= ht && ht < S.hpos) fire_irq();
    }
    if (S.hpos >= 1364) { S.hpos = 0; new_line(); }
  }
}

/* ---------------- bus ---------------- */
static uint8_t io_read(uint16_t o);
static void io_write(uint16_t o, uint8_t v);
static inline uint8_t rom_read(uint32_t a) {
  const int32_t off = rom_off(a);
  if (a < g_fetch_lo || a >= g_fetch_hi) {
    const uint8_t want = g_fired ? 1 : 3;
    if ((ROMDATA[off] & want) != want) { const uint8_t nb = want & ~ROMDATA[off]; ROMDATA[off] |= want; ev_push(&ROMDATA[off], nb); }
    g_ring[g_ringn++ & 15] = off;
  }
  return g_rom[off];
}
#include "conc.inc"
static uint8_t bus_read(void *m, uint32_t a) {
  (void)m; a &= 0xFFFFFF;
  const uint32_t b = a >> 16, o = a & 0xFFFF;
  uint8_t v;
  if ((b & 0x7F) < 0x40) {
    if (o < 0x2000) v = S.wram[o];
    else if (o < 0x6000) v = io_read(o);
    else if (o < 0x8000) v = S.mdr;
    else v = rom_read(a);
  } else if (b == 0x7E || b == 0x7F) v = S.wram[a & 0x1FFFF];
  else if (is_sram(a)) v = S.sram[(((b & 0xF) << 15) | o) & (g_sramsize - 1)];
  else v = rom_read(a);
  S.mdr = v;
  if (g_conc) conc_log(a, v, 0);   /* (the instruction's own fetches too: conc_step skips them by its length) */
  return v;
}
static void bus_write(void *m, uint32_t a, uint8_t v) {
  (void)m; a &= 0xFFFFFF;
  const uint32_t b = a >> 16, o = a & 0xFFFF;
  S.mdr = v;
  if (g_conc) { conc_log(a, v, 1); const int32_t w = conc_wram(a); if (w >= 0) conc_wram_written((uint32_t)w, v, g_conc_quiet ? kTagDma : 0); }
  if ((b & 0x7F) < 0x40) {
    if (o < 0x2000) S.wram[o] = v;
    else if (o < 0x6000) io_write(o, v);
  } else if (b == 0x7E || b == 0x7F) S.wram[a & 0x1FFFF] = v;
  else if (is_sram(a)) S.sram[(((b & 0xF) << 15) | o) & (g_sramsize - 1)] = v;
}
static uint8_t peek(uint32_t a) {   /* no side effects, for decoding */
  a &= 0xFFFFFF;
  const uint32_t b = a >> 16, o = a & 0xFFFF;
  if ((b & 0x7F) < 0x40 && o < 0x2000) return S.wram[o];
  if (b == 0x7E || b == 0x7F) return S.wram[a & 0x1FFFF];
  const int32_t off = rom_off(a);
  return off >= 0 ? g_rom[off] : 0;
}
static void do_dma_(uint8_t mask);
static void do_dma(uint8_t mask) { const bool q = g_conc_quiet; g_conc_quiet = true; do_dma_(mask); g_conc_quiet = q; }
static void do_dma_(uint8_t mask) {
  static const uint8_t pat[8][4] = { {0,0,0,0},{0,1,0,1},{0,0,0,0},{0,0,1,1},{0,1,2,3},{0,1,0,1},{0,0,0,0},{0,0,1,1} };
  for (int ch = 0; ch < 8; ch++) {
    if (!(mask & (1 << ch))) continue;
    uint8_t *d = &S.dma[ch * 16];
    const uint8_t ctl = d[0], bad = d[1], abank = d[4];
    uint16_t aad = d[2] | d[3] << 8;
    uint32_t cnt = d[5] | d[6] << 8; if (!cnt) cnt = 0x10000;
    for (uint32_t i = 0; i < cnt; i++) {
      const uint16_t baddr = 0x2100 | (uint8_t)(bad + pat[ctl & 7][i & 3]);
      const uint32_t aaddr = ((uint32_t)abank << 16) | aad;
      if (ctl & 0x80) bus_write(NULL, aaddr, io_read(baddr));
      else io_write(baddr, bus_read(NULL, aaddr));
      if (!(ctl & 8)) aad += (ctl & 0x10) ? -1 : 1;
    }
    d[2] = aad & 0xFF; d[3] = aad >> 8; d[5] = d[6] = 0;
    advance(cnt * 8 + 8);
  }
}
static uint8_t io_read(uint16_t o) {
  switch (o) {
    case 0x2134: case 0x2135: case 0x2136: { int32_t r = (int32_t)S.m7a * S.m7b; return (uint8_t)(r >> (8 * (o - 0x2134))); }
    case 0x2137: S.latched = true; S.hlat = S.hpos / 4; S.vlat = S.line; return S.mdr;
    case 0x2138: { uint8_t v = S.oam[S.oamaddr % 544]; S.oamaddr++; return v; }
    case 0x2139: case 0x213A: {
      uint8_t v = S.vram[(S.vaddr * 2 + (o == 0x213A)) & 0xFFFF];
      static const uint16_t inc[4] = { 1, 32, 128, 128 };
      if ((o == 0x213A) == !!(S.vmain & 0x80)) S.vaddr += inc[S.vmain & 3];
      return v;
    }
    case 0x213B: { uint8_t v = S.cgram[(S.cgaddr * 2 + !S.cglow) & 511]; if (!S.cglow) S.cgaddr++; S.cglow = !S.cglow; return v; }
    case 0x213C: { uint8_t v = S.hflip ? (S.hlat >> 8) & 1 : S.hlat & 0xFF; S.hflip = !S.hflip; return v; }
    case 0x213D: { uint8_t v = S.vflip ? (S.vlat >> 8) & 1 : S.vlat & 0xFF; S.vflip = !S.vflip; return v; }
    case 0x213E: return 0x01;
    case 0x213F: { uint8_t v = (S.latched ? 0x40 : 0) | 0x03 | ((S.frame & 1) << 7); S.latched = false; S.hflip = S.vflip = false; return v; }
    case 0x2180: { uint8_t v = S.wram[S.wmadd]; S.wmadd = (S.wmadd + 1) & 0x1FFFF; return v; }
    case 0x4016: g_r4016++; { uint8_t v = (S.mdr & 0xFC) | ((S.joyShift >> 15) & 1); S.joyShift = (S.joyShift << 1) | 1; return v; }
    case 0x4017: return (S.mdr & 0xE0) | 0x1C;
    case 0x4210: { uint8_t v = (S.nmiFlag ? 0x80 : 0) | 0x02 | (S.mdr & 0x70); S.nmiFlag = false; return v; }
    case 0x4211: { uint8_t v = (S.irqFlag ? 0x80 : 0) | (S.mdr & 0x7F); S.irqFlag = false; C->irqWanted = false; return v; }
    case 0x4212: return (S.inVblank ? 0x80 : 0) | ((S.hpos >= 1096 || S.hpos < 4) ? 0x40 : 0) |
                        ((S.inVblank && S.line < 228 && (S.nmitimen & 1)) ? 1 : 0) | (S.mdr & 0x3E);
    case 0x4213: return 0xFF;
    case 0x4214: return S.rddiv & 0xFF; case 0x4215: return S.rddiv >> 8;
    case 0x4216: return S.rdmpy & 0xFF; case 0x4217: return S.rdmpy >> 8;
    case 0x4218: case 0x4219: {
      if (o == 0x4218) g_r4218++;
      uint8_t v = o == 0x4218 ? S.joyAuto & 0xFF : S.joyAuto >> 8;
      for (int k = 0; k < g_joyovn; k++) if (g_joyov[k].key == (((S.frame - g_conc_f0) & 0x3FFu) << 1 | (o & 1u))) v = g_joyov[k].v;   /* (the concolic frontier's solution) */
      return v; }
    case 0x421A: case 0x421B: case 0x421C: case 0x421D: case 0x421E: case 0x421F: return 0;
  }
  if (o >= 0x2140 && o < 0x2180) { apu_catchup(); return A->outPorts[o & 3]; }
  if (o >= 0x4300 && o < 0x4380) return S.dma[o & 0x7F];
  return S.mdr;
}
static void io_write(uint16_t o, uint8_t v) {
  if (o >= 0x2100 && o < 0x2140) {
    S.preg[o - 0x2100] = v;
    if (o >= 0x210D && o <= 0x2114) { const int k = o - 0x210D; S.scr[k] = (uint16_t)((v << 8) | S.scrlatch); S.scrlatch = v; }
  }
  static const uint16_t inc[4] = { 1, 32, 128, 128 };
  switch (o) {
    case 0x2102: S.oamaddr = (S.oamaddr & 0x200) | (v << 1); return;
    case 0x2103: S.oamaddr = (S.oamaddr & 0x1FE) | ((v & 1) << 9); return;
    case 0x2104: S.oam[S.oamaddr % 544] = v; S.oamaddr++; return;
    case 0x2115: S.vmain = v; return;
    case 0x2116: S.vaddr = (S.vaddr & 0xFF00) | v; return;
    case 0x2117: S.vaddr = (S.vaddr & 0x00FF) | (v << 8); return;
    case 0x2118: S.vram[(S.vaddr * 2) & 0xFFFF] = v; if (!(S.vmain & 0x80)) S.vaddr += inc[S.vmain & 3]; return;
    case 0x2119: S.vram[(S.vaddr * 2 + 1) & 0xFFFF] = v; if (S.vmain & 0x80) S.vaddr += inc[S.vmain & 3]; return;
    case 0x211B: S.m7a = (int16_t)((v << 8) | S.m7latch); S.m7latch = v; return;
    case 0x211C: S.m7b = (int8_t)v; S.m7latch = v; return;
    case 0x2121: S.cgaddr = v; S.cglow = true; return;
    case 0x2122: S.cgram[(S.cgaddr * 2 + !S.cglow) & 511] = v; if (!S.cglow) S.cgaddr++; S.cglow = !S.cglow; return;
    case 0x2180: conc_wram_written(S.wmadd, v, kTagWmdata); S.wram[S.wmadd] = v; S.wmadd = (S.wmadd + 1) & 0x1FFFF; return;
    case 0x2181: S.wmadd = (S.wmadd & 0x1FF00) | v; return;
    case 0x2182: S.wmadd = (S.wmadd & 0x100FF) | (v << 8); return;
    case 0x2183: S.wmadd = (S.wmadd & 0x0FFFF) | ((v & 1) << 16); return;
    case 0x4016: if (v & 1) S.joyShift = S.pad; return;
    case 0x4200: {
      const uint8_t old = S.nmitimen; S.nmitimen = v;
      if (!(v & 0x30)) { S.irqFlag = false; C->irqWanted = false; }
      if ((v & 0x80) && !(old & 0x80) && S.nmiFlag) C->nmiWanted = true;
      return;
    }
    case 0x4202: S.wrmpya = v; return;
    case 0x4203: S.rdmpy = (uint16_t)(S.wrmpya * v); S.rddiv = v; return;
    case 0x4204: S.wrdiv = (S.wrdiv & 0xFF00) | v; return;
    case 0x4205: S.wrdiv = (S.wrdiv & 0x00FF) | (v << 8); return;
    case 0x4206: if (!v) { S.rddiv = 0xFFFF; S.rdmpy = S.wrdiv; } else { S.rddiv = S.wrdiv / v; S.rdmpy = S.wrdiv % v; } return;
    case 0x4207: S.htime = (S.htime & 0x100) | v; return;
    case 0x4208: S.htime = (S.htime & 0xFF) | ((v & 1) << 8); return;
    case 0x4209: S.vtime = (S.vtime & 0x100) | v; return;
    case 0x420A: S.vtime = (S.vtime & 0xFF) | ((v & 1) << 8); return;
    case 0x420B: do_dma(v); return;
    case 0x420C: S.hdmaen = v; return;
  }
  if (o >= 0x2140 && o < 0x2180) {
    apu_catchup(); A->inPorts[o & 3] = v;
    if (g_spcpw) fprintf(g_spcpw, "PW %llx %x %x\n", (unsigned long long)S.spcCycles, o & 3, v);
    return;
  }
  if (o >= 0x4300 && o < 0x4380) { S.dma[o & 0x7F] = v; return; }
}

/* ---------------- decoding helpers ---------------- */
static inline int st_of(bool e, bool m, bool x) { return e ? 4 : ((m ? 2 : 0) | (x ? 1 : 0)); }
static inline uint8_t ilen(uint8_t op, int st) {
  uint8_t l = kLen[op];
  const int m = st == 4 || (st & 2), x = st == 4 || (st & 1);
  if (kImm[op] == 1 && !m) l++;
  else if (kImm[op] == 2 && !x) l++;
  return l;
}
static inline bool is_cbr(uint8_t op) { return (op & 0x1F) == 0x10; }
static inline uint32_t adv(uint32_t pc, int n) { return (pc & 0xFF0000) | ((pc + n) & 0xFFFF); }

/* ---------------- recording ---------------- */
static void site_record(uint32_t site, uint32_t target, uint8_t op, uint16_t x) {
  int32_t tab = -1; uint8_t stride = 0;
  if (op == 0x7C || op == 0xFC) {           /* table base in the program bank */
    const uint32_t base = (site & 0xFF0000) | (peek(site + 1) | peek(site + 2) << 8);
    tab = rom_off(base); stride = 2;
  } else {                                    /* pointer in RAM: was it just read from a ROM table? */
    for (int k = 0; k < 16 && tab < 0; k++) {
      const int32_t r = g_ring[(g_ringn - 1 - k) & 15];
      if (r < 0 || (uint32_t)r + 2 >= g_romsize) continue;
      const uint16_t t16 = (op == 0x60) ? (uint16_t)(target - 1) : (op == 0x6B ? (uint16_t)(target - 1) : (uint16_t)target);
      if (g_rom[r] == (t16 & 0xFF) && g_rom[r + 1] == (t16 >> 8)) {
        tab = r; stride = (op == 0xDC || op == 0x6B) && g_rom[r + 2] == (target >> 16) ? 3 : 2;
      }
    }
    if (tab < 0) return;
  }
  const uint64_t key = ((uint64_t)site << 32) | target;
  uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 48);
  for (int probe = 0; probe < 64; probe++, h = (h + 1) & (SITE_CAP - 1)) {
    uint64_t cur = __atomic_load_n(&SH->site_key[h], __ATOMIC_RELAXED);
    if (cur == key + 1) return;
    if (cur == 0) {
      uint64_t z = 0;
      if (__atomic_compare_exchange_n(&SH->site_key[h], &z, key + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        SiteRec *s = &SH->site[h];
        s->site = site; s->target = target; s->tab = tab; s->op = op; s->stride = stride; s->x = x; s->used = 1;
        return;
      }
      if (z == key + 1) return;
    }
  }
}
static inline void record_facts(uint32_t pc24) {
  uint8_t f = FF[pc24];
  if (!(f & F_SEEN)) { FD[pc24] = C->dp; FDB[pc24] = C->db; FSMIN[pc24] = FSMAX[pc24] = C->sp; f |= F_SEEN; }
  else {
    if (FD[pc24] != C->dp) f |= F_DVAR;
    if (FDB[pc24] != C->db) f |= F_DBVAR;
    if (C->sp < FSMIN[pc24]) FSMIN[pc24] = C->sp;
    if (C->sp > FSMAX[pc24]) FSMAX[pc24] = C->sp;
  }
  if (C->d) f |= F_DEC;
  if (C->e) f |= F_EMU;
  if (f != FF[pc24]) FF[pc24] = f;
  __atomic_fetch_add(&HIT[pc24], 1, __ATOMIC_RELAXED);
}
static inline void record(uint32_t pc24, uint8_t op, int st) {
  record_facts(pc24);
  if (g_prev_valid) {
    const uint32_t ft = adv(g_prev_pc, g_prev_len);
    const bool jumped = pc24 != ft;
    if (is_cbr(g_prev_op)) {
      const uint8_t bit = jumped ? 1 : 2;
      if (!(BR[g_prev_pc] & bit) && !(__atomic_fetch_or(&BR[g_prev_pc], bit, __ATOMIC_RELAXED) & bit)) { g_job_new++; ev_push(&BR[g_prev_pc], bit); }
    }
    if (jumped && !(ENT[pc24] & (1 << st))) __atomic_fetch_or(&ENT[pc24], (uint8_t)(1 << st), __ATOMIC_RELAXED);
    if (jumped && (g_prev_op == 0x6C || g_prev_op == 0x7C || g_prev_op == 0xDC || g_prev_op == 0xFC ||
                   g_prev_op == 0x60 || g_prev_op == 0x6B))
      site_record(g_prev_pc, pc24, g_prev_op, g_prev_x);
  } else if (g_force_entry) __atomic_fetch_or(&ENT[pc24], (uint8_t)(1 << st), __ATOMIC_RELAXED);
  g_force_entry = false;
  const uint8_t bit = 1 << st;
  if (!g_fired && !(CLEAN[pc24] & bit) && !(__atomic_fetch_or(&CLEAN[pc24], bit, __ATOMIC_RELAXED) & bit)) ev_push(&CLEAN[pc24], bit);
  if (!(COV[pc24] & bit) && !(__atomic_fetch_or(&COV[pc24], bit, __ATOMIC_RELAXED) & bit)) {
    g_job_new++; ev_push(&COV[pc24], bit);
    __atomic_fetch_add(&SH->newi[g_method], 1, __ATOMIC_RELAXED);
    uint32_t z = 0;
    __atomic_compare_exchange_n(&ORIGIN[pc24], &z, (uint32_t)win_commit() + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
  } else if (is_cbr(op) && g_job_new && g_win_snap < 0) {
    /* (a window with new branch directions keeps its snapshot too) */
    win_commit();
  }
}

/* effective address of an instruction's memory operand, or -1 */
static int64_t operand_addr(uint32_t pc) {
  const uint8_t op = peek(pc);
  const char *md = kMode[op];
  const uint32_t o8 = peek(pc + 1), o16 = o8 | peek(pc + 2) << 8, o24 = o16 | (uint32_t)peek(pc + 3) << 16;
  const uint32_t X = C->xf ? (C->x & 0xFF) : C->x, Y = C->xf ? (C->y & 0xFF) : C->y;
  if (!strcmp(md, "d")) return (C->dp + o8) & 0xFFFF;
  if (!strcmp(md, "d,X")) return (C->dp + o8 + X) & 0xFFFF;
  if (!strcmp(md, "d,Y")) return (C->dp + o8 + Y) & 0xFFFF;
  if (!strcmp(md, "a")) return ((uint32_t)C->db << 16) + o16;
  if (!strcmp(md, "a,X")) return (((uint32_t)C->db << 16) + o16 + X) & 0xFFFFFF;
  if (!strcmp(md, "a,Y")) return (((uint32_t)C->db << 16) + o16 + Y) & 0xFFFFFF;
  if (!strcmp(md, "l")) return o24;
  if (!strcmp(md, "l,X")) return (o24 + X) & 0xFFFFFF;
  if (!strcmp(md, "(a)") || !strcmp(md, "[a]")) return o16;   /* pointer location, bank 0 */
  return -1;
}
static bool writable(uint32_t a) {
  const uint32_t b = a >> 16, o = a & 0xFFFF;
  return ((b & 0x7F) < 0x40 && o < 0x2000) || b == 0x7E || b == 0x7F || is_sram(a);
}
static bool apply_action(const Job *j) {
  switch (j->action) {
    case A_SETOPND: case A_SETPTR: {
      const int64_t ea = operand_addr(C->k << 16 | C->pc);
      if (ea < 0) return false;
      const int w = j->action == A_SETPTR ? j->width : j->width;
      for (int k = 0; k < w; k++) {
        const uint32_t a = (uint32_t)((ea + k) & 0xFFFFFF);
        if (!writable(a)) return false;
        bus_write(NULL, a, (uint8_t)(j->a1 >> (8 * k)));
      }
      return true;
    }
    case A_SETPC: C->k = j->a1 >> 16; C->pc = j->a1 & 0xFFFF; return true;
    case A_SETX: C->x = j->a1; return true;
    case A_SETSTK: {
      for (int k = 0; k < j->width; k++) S.wram[(C->sp + 1 + k) & 0x1FFF] = (uint8_t)(j->a1 >> (8 * k));
      return true;
    }
  }
  return true;
}

/* ---------------- running ---------------- */
static double now_(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
/* T1TRACE=out with T1TRACE_MAP=map (p_test's T1_MAP: pc24, function as
 * uint32 pairs): each entry into a different Tier 1 function as a uint16
 * function number, 0xFFFF at each new frame, 0xFFFE on leaving Tier 1 */
static uint16_t *g_t1map; static FILE *g_t1trace; static uint32_t g_t1cur = 0xFFFF;
static void t1trace_open(void) {
  const char *m = getenv("T1TRACE_MAP"), *o = getenv("T1TRACE");
  if (!m || !o) return;
  FILE *f = fopen(m, "rb");
  if (!f) { perror(m); exit(2); }
  g_t1map = calloc(1u << 24, sizeof *g_t1map);
  uint32_t rec[2];
  while (fread(rec, 4, 2, f) == 2) g_t1map[rec[0] & 0xFFFFFF] = (uint16_t)(rec[1] + 1);
  fclose(f);
  g_t1trace = fopen(o, "wb");
}
static inline void t1trace_insn(uint32_t pc24) {
  const uint32_t v = g_t1map[pc24];
  const uint32_t fn = v ? v - 1 : 0xFFFE;
  if (fn == g_t1cur) return;
  g_t1cur = fn;
  const uint16_t w = (uint16_t)fn;
  fwrite(&w, 2, 1, g_t1trace);
}
static void run_job(const Job *j) {
  const double tj = now_();
  st_load(&POOL[j->snap]);
  g_method = j->method;
  if (j->reseed) { S.rng = j->seed * 0x9E3779B97F4A7C15ull + 1; S.inputMode = j->mode; S.hold = 0; }
  g_prev_valid = false; g_force_entry = false; g_job_new = 0;
  g_spc_prev_valid = false;   /* (the SPC700 goes on from the snapshot: its first instruction is not an entry) */
  g_fired = S.tainted; g_derailed = false; g_evn = 0; g_icount = 0;
  g_win_snap = j->snap; g_win_frame = S.frame;
  bool armed = j->trig_pc != NOTRIG;
  /* M_FCONC: phase 0 traces from the snapshot to the frontier branch
   * (trig_pc) and solves its condition for the way a1 says (1 taken); phase
   * 1 runs again from the snapshot with the solved bytes, and notes whether
   * the branch went that way */
  int cphase = -1;
  uint64_t *const cst = j->method == M_DCONC ? SH->dconc : SH->conc;
  uint8_t *const cres = j->method == M_DCONC ? CRESD : CRES;
  const uint32_t ckey = j->method == M_DCONC ? j->a1 & 0xFFFFFF : j->trig_pc;
  if (j->method == M_FCONC || j->method == M_DCONC) { cphase = 0; armed = false; conc_start(); g_conc_f0 = S.frame;
    __atomic_fetch_add(&cst[CS_JOBS], 1, __ATOMIC_RELAXED); }
  uint32_t f0 = S.frame, fend = f0 + j->frames;
  uint32_t lastf = S.frame;
  while (S.frame < fend) {
    if ((armed || cphase == 0) && S.frame - f0 > (uint32_t)j->maxwait) break;
    if (S.frame != lastf) {
      lastf = S.frame;
      if (g_t1trace) { const uint16_t w = 0xFFFF; fwrite(&w, 2, 1, g_t1trace); }
      if (now_() > SH->deadline) break;
      if (S.frame - g_win_frame >= WIN_FRAMES) win_start();
    }
    if (C->stopped) { advance(1364); continue; }
    const bool pend = C->nmiWanted || (C->irqWanted && !C->i);
    if (C->waiting && !pend) { advance(8); continue; }
    if (pend) {
      const int c = interp816_runOpcode(C);
      g_caccn = 0;   /* (an interrupt's pushes: not an instruction's accesses) */
      g_prev_valid = false; g_force_entry = true;
      advance((uint32_t)c * 7);
      continue;
    }
    const uint32_t pc24 = ((uint32_t)C->k << 16) | C->pc;
    if (armed && pc24 == j->trig_pc) {
      armed = false;
      if (apply_action(j)) __atomic_fetch_add(&SH->fired[j->method], 1, __ATOMIC_RELAXED);
      g_fired = true; S.tainted = true;
      if (j->mode_after) { S.inputMode = 1; S.rng = j->seed * 0x9E3779B97F4A7C15ull + 7; S.hold = 0; }
      win_start();
      g_prev_valid = false;
      continue;   /* (the action may have moved the PC) */
    }
    const uint8_t op = peek(pc24);
    const int st = st_of(C->e, C->mf, C->xf);
    /* off the rails: BRK/COP/STP/WDM, code in I/O or open bus, the stack out of low WRAM */
    if (op == 0x00 || op == 0x02 || op == 0xDB || op == 0x42 ||
        (((pc24 >> 16) & 0x7F) < 0x40 && (pc24 & 0xFFFF) >= 0x2000 && (pc24 & 0xFFFF) < 0x8000) ||
        (!C->e && C->sp > 0x1FFF) ||
        (g_fired && !CLEAN[pc24] && rom_off(pc24) >= 0 && (ROMDATA[rom_off(pc24)] & 2))) {
      if (getenv("DBG")) fprintf(stderr, "derail pc=%06X op=%02X sp=%04X e=%d fired=%d icount=%llu\n", pc24, op, C->sp, C->e, g_fired, (unsigned long long)g_icount);
      __atomic_fetch_add(&SH->derails[j->method], 1, __ATOMIC_RELAXED);
      __atomic_fetch_add(&SH->rolled[j->method], ev_rollback(20000), __ATOMIC_RELAXED);
      g_derailed = true;
      break;
    }
    g_icount++;
    if (g_t1trace) t1trace_insn(pc24);
    if (g_hist && S.frame >= g_histfrom) g_hist[pc24]++;
    record(pc24, op, st);
    g_fetch_lo = pc24; g_fetch_hi = pc24 + 4;
    g_prev_x = C->x;
    Interp816 pre;
    if (g_conc) { pre = *C; g_caccn = 0; g_caccov = false; }
    const int c = interp816_runOpcode(C);
    g_fetch_lo = g_fetch_hi = 0;
    if (cphase >= 0 && pc24 == j->trig_pc) {
      uint32_t cond = 0, condv = 0;
      if (cphase == 0) conc_step(&pre, pc24, &cond, &condv);
      const uint32_t landed = ((uint32_t)C->k << 16) | C->pc;
      /* (a branch: the way a1 says, 1 taken; a jump table's jump: to a1) */
      const bool hit = j->method == M_DCONC ? landed == (j->a1 & 0xFFFFFF) : (landed != adv(pc24, 2)) == (j->a1 != 0);
      uint32_t want = j->a1;
      if (j->method == M_DCONC && cphase == 0) {   /* (the condition: the target is a1) */
        cond = g_cj_e ? ex_new(LO_EQ0, ex_mk(LO_AND, ex_mk(LO_XOR, g_cj_e, ex_new(X_K, 0, 0, 0, j->a1 & 0xFFFFFF)), ex_new(X_K, 0, 0, 0, 0xFFFFFF)), 0, 0, 0) : 0;
        condv = g_cj_v == (j->a1 & 0xFFFFFF); want = 1;
      }
      if (cphase == 1) {   /* (the run with the solved bytes) */
        if (hit) { __atomic_fetch_add(&cst[CS_FLIPPED], 1, __ATOMIC_RELAXED); cres[ckey] = 1; }
        else cres[ckey] = 2;
        cphase = 2; g_joyovn = 0;
        if (j->mode_after) { S.inputMode = 1; S.rng = j->seed * 0x9E3779B97F4A7C15ull + 7; S.hold = 0; }
      } else if (cphase == 0) {
        __atomic_fetch_add(&cst[CS_REACHED], 1, __ATOMIC_RELAXED);
        if (hit) { cphase = 2; g_conc = false; cres[ckey] = 1; }   /* (it went the new way of itself) */
        else {
          int stat = CS_LOST, n = -1; uint32_t adr[kConcMaxInZ3 + 1]; uint8_t val[kConcMaxInZ3 + 1];
          if (g_conc && cond) { __atomic_fetch_add(&cst[CS_SYMBOLIC], 1, __ATOMIC_RELAXED); n = conc_solve(cond, want, POOL[j->snap].sys.wram, adr, val, &stat); }
          else if (g_conc) stat = CS_CONCRETE;
          g_conc = false;
          for (int k = 0; k < 4; k++) if (g_closs[k]) { __atomic_fetch_add(&SH->closs[k], g_closs[k], __ATOMIC_RELAXED); g_closs[k] = 0; }
          if (n < 0 && stat == CS_HWONLY) __atomic_fetch_add(&SH->hwreg[(g_reach_hw - 0x2000u) % 0x6000u], 1, __ATOMIC_RELAXED);
          if (n < 0) { __atomic_fetch_add(&cst[stat], 1, __ATOMIC_RELAXED); cres[ckey] = 2; break; }
          __atomic_fetch_add(&cst[CS_SOLVED], 1, __ATOMIC_RELAXED);
          st_load(&POOL[j->snap]);
          g_joyovn = 0;
          for (int k = 0; k < n; k++) {
            if (adr[k] < 0x20000) S.wram[adr[k]] = val[k];
            else { g_joyov[g_joyovn].key = adr[k] - 0x20000u; g_joyov[g_joyovn].v = val[k]; g_joyovn++; }   /* (a frame's pad byte, at its reads) */
          }
          g_conc_f0 = S.frame;
          S.tainted = true; g_fired = true; cphase = 1;   /* (the same input as the traced run until the branch: random after it) */
          __atomic_fetch_add(&SH->fired[j->method], 1, __ATOMIC_RELAXED);
          f0 = S.frame; fend = f0 + j->frames; lastf = S.frame;
          g_win_snap = j->snap; g_win_frame = S.frame; win_start();
          g_prev_valid = false;
          continue;
        }
      }
    } else if (g_conc) {
      uint32_t cond, condv;
      conc_step(&pre, pc24, &cond, &condv);
    }
    g_prev_pc = pc24; g_prev_op = op; g_prev_len = ilen(op, st); g_prev_valid = true;
    advance((uint32_t)c * 7);
  }
  if ((j->method == M_FCONC || j->method == M_DCONC) && cphase <= 1) cres[ckey] = 2;   /* (not reached, or the run with the solved bytes ended first) */
  g_conc = false; g_joyovn = 0;
  if (j->method == M_PLAIN && !g_derailed) spc_image(IMG_PLAIN_END, P->pc);   /* the sound RAM a plain run ends with */
  if (getenv("COV_DEBUG")) fprintf(stderr, "job m%d snap %d frames %u in %.2fs new %llu\n", j->method, j->snap, S.frame - f0, now_() - tj, (unsigned long long)g_job_new);
  __atomic_fetch_add(&SH->frames, S.frame - f0, __ATOMIC_RELAXED);
  __atomic_fetch_add(&SH->jobs[j->method], 1, __ATOMIC_RELAXED);
}
/* (COV_CONC) the parent lifts every ROM instruction the runs have met, at
 * each native width it ran with, into conc.inc's cache before the workers
 * fork: they inherit it, and keep what they add only for their batch */
static int g_conc_on;   /* (COV_CONC; defined with the frontier jobs below) */
static int g_dconc_made;   /* (jump tables' concolic jobs made) */
/* COV_DCONC=1: concolic jobs for jump tables' targets. Off by default: on
 * SMW 550 of 551 found the target constant (the index is a game variable the
 * run wrote from a constant, a branch's business), and none solved. */
static int g_dconc_on;
static void conc_prefill(void) {
  static uint8_t *done;
  if (!done) done = calloc(1u << 24, 1);
  const LiftOp *o; const LiftSnap *sn; uint32_t n, l;
  for (uint32_t pc = 0; pc < (1u << 24); pc++) {
    const uint8_t m = COV[pc] & 0x0F & ~done[pc];
    if (!m || rom_off(pc) < 0) continue;
    done[pc] |= m;
    for (int st = 0; st < 4; st++) if (m >> st & 1) conc_lift(pc, (st & 2) != 0, (st & 1) != 0, &o, &n, &sn, &l);
  }
}
static void run_batch(void) {
  if (g_conc_on) { conc_init(); conc_prefill(); }
  SH->job_next = 0;
  fflush(stdout);
  for (int w = 0; w < NW; w++) {
    if (fork() == 0) {
      g_wbuf = malloc(sizeof(State));
      for (;;) {
        if (now_() > SH->deadline) break;
        const int k = __atomic_fetch_add(&SH->job_next, 1, __ATOMIC_RELAXED);
        if (k >= SH->job_n) break;
        run_job(&SH->job[k]);
      }
      _exit(0);
    }
  }
  while (wait(NULL) > 0) {}
}

/* ---------------- analysis (master) ---------------- */
static uint64_t g_seed = 12345;
static uint64_t rnd(void) { g_seed = g_seed * 6364136223846793005ull + 1442695040888963407ull; return g_seed >> 17; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static int any_state(uint8_t mask) { for (int s = 0; s < 5; s++) if (mask & (1 << s)) return s; return -1; }
static bool valid_code_ptr(uint32_t t) {
  const int32_t off = rom_off(t);
  return off >= 0 && (t & 0xFFFF) >= 0x8000;
}
static bool plausible_target(uint32_t t) {
  if (!valid_code_ptr(t)) return false;
  const int32_t off = rom_off(t);
  const uint8_t op = g_rom[off];
  if (op == 0x00 || op == 0x02 || op == 0x42 || op == 0xDB || op == 0xFF) return false;
  if ((ROMDATA[off] & 2) && !CLEAN[t]) return false;   /* read as data by a clean run */
  return true;
}
static int add_job(Job j) { if (SH->job_n >= JOB_MAX) return -1; SH->job[SH->job_n] = j; return SH->job_n++; }

static int make_fuzz_jobs(int n, int frames) {
  int made = 0;
  const int pn = SH->pool_n < POOL_MAX ? SH->pool_n : POOL_MAX;
  for (int i = 0; i < n; i++) {
    int s;
    if (rnd() % 2) s = pn - 1 - (int)(rnd() % (unsigned)(pn < 64 ? pn : 64));   /* recent */
    else s = (int)(rnd() % (unsigned)pn);
    Job j = { .snap = s, .seed = rnd(), .frames = frames, .maxwait = 0, .trig_pc = NOTRIG,
              .action = A_NONE, .method = M_FUZZ, .reseed = 1, .mode = 1 };
    if (add_job(j) >= 0) made++;
  }
  return made;
}
static uint8_t *DISP_DONE;   /* per target address tried by dispatch */
static int make_dispatch_jobs(int cap) {
  int made = 0;
  for (int h = 0; h < SITE_CAP && made < cap; h++) {
    if (!SH->site_key[h]) continue;
    SiteRec *s = &SH->site[h];
    if (s->used != 1 && !(g_dconc_on && s->used == 2)) continue;   /* (COV_CONC: a site is looked at again, for the targets whose concolic job failed) */
    s->used = 2;
    const uint32_t org = ORIGIN[s->site];
    if (!org) continue;
    const int stride = s->stride;
    /* scan the table from the entry we saw, both ways */
    int32_t first = s->tab, last = s->tab;
    if (s->op == 0x7C || s->op == 0xFC) first = s->tab;   /* base is the table's start */
    for (int dir = -1; dir <= 1; dir += 2) {
      for (int k = (dir < 0 ? 1 : 0); k < 256; k++) {
        const int32_t e = s->tab + dir * k * stride;
        if (e < 0 || (uint32_t)e + stride > g_romsize) break;
        if ((s->op == 0x7C || s->op == 0xFC) && dir < 0) break;
        uint32_t t = g_rom[e] | g_rom[e + 1] << 8;
        if (s->op == 0x60) t = (t + 1) & 0xFFFF;
        uint32_t bank = stride == 3 ? g_rom[e + 2] : (s->target >> 16);
        if (s->op == 0x6B) t = ((t + 1) & 0xFFFF);
        const uint32_t tgt = (bank << 16) | t;
        if (!plausible_target(tgt)) break;
        if (dir < 0) first = e; else last = e;
        if (COV[tgt]) continue;
        if (g_dconc_on) {   /* (COV_DCONC=1: a target's first job is the concolic one; the forced one only once it has failed) */
          if (!DISP_DONE[tgt]) {
            DISP_DONE[tgt] = 2;
            Job c = { .snap = (int)org - 1, .seed = rnd(), .frames = 480, .maxwait = 200, .trig_pc = s->site,
                      .method = M_DCONC, .reseed = 0, .mode_after = 1, .a1 = tgt };
            if (add_job(c) >= 0) { made++; g_dconc_made++; }
            continue;
          }
          if (DISP_DONE[tgt] != 2 || CRESD[tgt] != 2) continue;
          DISP_DONE[tgt] = 3;
        } else {
          if (DISP_DONE[tgt]) continue;
          DISP_DONE[tgt] = 1;
        }
        Job j = { .snap = (int)org - 1, .seed = rnd(), .frames = 480, .maxwait = 200, .trig_pc = s->site,
                  .method = M_DISPATCH, .reseed = 0, .mode_after = 1 };
        if (s->op == 0x7C || s->op == 0xFC) { j.action = A_SETX; j.a1 = (uint32_t)((e - s->tab)); }
        else if (s->op == 0x6C) { j.action = A_SETPTR; j.width = 2; j.a1 = t; }
        else if (s->op == 0xDC) { j.action = A_SETPTR; j.width = 3; j.a1 = tgt; }
        else if (s->op == 0x60) { j.action = A_SETSTK; j.width = 2; j.a1 = (t - 1) & 0xFFFF; }
        else if (s->op == 0x6B) { j.action = A_SETSTK; j.width = 3; j.a1 = (bank << 16) | ((t - 1) & 0xFFFF); }
        if (add_job(j) >= 0) made++;
      }
    }
    (void)first; (void)last;
  }
  return made;
}

/* which flag a conditional branch tests, and its value when taken */
static void br_flag(uint8_t op, char *flag, int *taken_val) {
  switch (op) {
    case 0x10: *flag = 'N'; *taken_val = 0; break; case 0x30: *flag = 'N'; *taken_val = 1; break;
    case 0x50: *flag = 'V'; *taken_val = 0; break; case 0x70: *flag = 'V'; *taken_val = 1; break;
    case 0x90: *flag = 'C'; *taken_val = 0; break; case 0xB0: *flag = 'C'; *taken_val = 1; break;
    case 0xD0: *flag = 'Z'; *taken_val = 0; break; default: *flag = 'Z'; *taken_val = 1; break;
  }
}
static bool sets_flag(uint8_t op, char f) {
  const char *m = kMn[op];
  if (!strcmp(m, "PLP") || !strcmp(m, "REP") || !strcmp(m, "SEP") || !strcmp(m, "RTI")) return true;
  if (f == 'C') return !strcmp(m, "ADC") || !strcmp(m, "SBC") || !strcmp(m, "CMP") || !strcmp(m, "CPX") || !strcmp(m, "CPY") ||
                       !strcmp(m, "ASL") || !strcmp(m, "LSR") || !strcmp(m, "ROL") || !strcmp(m, "ROR") ||
                       !strcmp(m, "CLC") || !strcmp(m, "SEC") || !strcmp(m, "XCE");
  if (f == 'V') return !strcmp(m, "ADC") || !strcmp(m, "SBC") || !strcmp(m, "CLV") || (!strcmp(m, "BIT") && op != 0x89);
  static const char *nz[] = { "LDA","LDX","LDY","PLA","PLX","PLY","AND","ORA","EOR","ADC","SBC","CMP","CPX","CPY",
    "INC","DEC","INX","INY","DEX","DEY","ASL","LSR","ROL","ROR","TAX","TAY","TXA","TYA","TSX","TXY","TYX","TDC","TSC",
    "TCD","TCS"/*no*/,"BIT","TRB","TSB","XBA","PLB","PLD", NULL };
  for (int i = 0; nz[i]; i++) if (!strcmp(m, nz[i])) return strcmp(m, "TCS") != 0;
  return false;
}
static bool is_mem_mode(uint8_t op) {
  const char *md = kMode[op];
  return !strcmp(md, "d") || !strcmp(md, "d,X") || !strcmp(md, "d,Y") || !strcmp(md, "a") || !strcmp(md, "a,X") ||
         !strcmp(md, "a,Y") || !strcmp(md, "l") || !strcmp(md, "l,X");
}
/* the instruction straight before pc that ran, or NOTRIG */
static uint32_t prev_insn(uint32_t pc, int *st_out) {
  for (int l = 1; l <= 4; l++) {
    const uint32_t p = (pc & 0xFF0000) | ((pc - l) & 0xFFFF);
    const uint8_t mask = COV[p];
    if (!mask) continue;
    for (int s = 0; s < 5; s++)
      if ((mask & (1 << s)) && ilen(peek(p), s) == l) { *st_out = s; return p; }
  }
  return NOTRIG;
}
static int g_fsolve_made, g_fforce_made, g_fconc_made;
static int g_conc_on;   /* (COV_CONC=1) */
static int static_succ(uint32_t pc, int s, uint32_t *succ, int *sst);
/* How much code not run the static walk reaches from (pc24, state s), up to
 * lim instructions: a frontier branch's worth (COV_ORDER, the default). */
static uint32_t static_reach(uint32_t t, int st, uint32_t lim) {
  static uint8_t *seen; static uint32_t *wl, *touched;
  if (!seen) { seen = calloc(1u << 24, 1); wl = malloc(sizeof(uint32_t) * 65536); touched = malloc(sizeof(uint32_t) * 65536); }
  size_t n = 0, nt = 0; uint32_t cnt = 0;
  wl[n++] = t | (uint32_t)st << 24; seen[t] |= 1 << st; touched[nt++] = t;
  while (n && cnt < lim) {
    const uint32_t w = wl[--n], pc = w & 0xFFFFFF; const int s = w >> 24;
    if (COV[pc] & (1 << s)) continue;
    /* (a byte unperturbed runs read as data ends the walk: the walk decodes
     * anything, and a branch ranked by the data behind it led the frontier
     * into data) */
    { const int32_t o0 = rom_off(pc); bool data = false;
      if (o0 >= 0) { const int l0 = ilen(g_rom[o0], s); for (int q = 0; q < l0; q++) { const int32_t oq = rom_off(adv(pc, q)); if (oq >= 0 && (ROMDATA[oq] & 2)) data = true; } }
      if (data) continue; }
    cnt++;
    uint32_t succ[2]; int sst[2]; const int ns = static_succ(pc, s, succ, sst);
    for (int k = 0; k < ns; k++)
      if (rom_off(succ[k]) >= 0 && !(seen[succ[k]] & (1 << sst[k])) && n < 65534 && nt < 65534) {
        seen[succ[k]] |= 1 << sst[k]; wl[n++] = succ[k] | (uint32_t)sst[k] << 24; touched[nt++] = succ[k];
      }
  }
  for (size_t q = 0; q < nt; q++) seen[touched[q]] = 0;
  return cnt;
}
static int cmp_u64(const void *x, const void *y) { const uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y; return a < b ? -1 : a > b; }
static int g_order = -1;   /* (COV_ORDER: 1, the default, frontier branches by what is behind them; 0 by address) */
static int make_frontier_jobs_at(int cap, const uint32_t *pcs, int npc);
static int make_frontier_jobs(int cap) {
  if (g_order < 0) g_order = !getenv("COV_ORDER") || atoi(getenv("COV_ORDER"));
  /* the candidates, then by what is behind the unseen side (largest first) */
  static uint32_t *cand, *val; int nc = 0;
  if (!cand) { cand = malloc(sizeof(uint32_t) * (1u << 20)); val = malloc(sizeof(uint32_t) * (1u << 20)); }
  for (uint32_t pc = 0; pc < (1u << 24) && nc < (1 << 20); pc++) {
    const uint8_t b = BR[pc];
    if (!(b == 1 || b == 2)) continue;
    if (g_conc_on ? (TRIED[pc] == 2 || (TRIED[pc] == 1 && CRES[pc] != 2)) : TRIED[pc] != 0) continue;
    if (rom_off(pc) < 0) continue;
    cand[nc] = pc;
    if (g_order) {
      const int st = any_state(COV[pc]);
      const uint32_t tgt = b == 1 ? adv(pc, 2) : adv(pc, 2 + (int8_t)g_rom[rom_off(adv(pc, 1))]);
      val[nc] = (st >= 0 && st <= 3) ? static_reach(tgt & 0xFFFFFF, st, 4096) : 0;
    } else val[nc] = 0;
    nc++;
  }
  if (g_order) {   /* (a sort by value, largest first; address breaks ties) */
    uint64_t *kv = malloc(sizeof(uint64_t) * (size_t)(nc ? nc : 1));
    for (int i = 0; i < nc; i++) kv[i] = (uint64_t)(0xFFFFFFFFu - val[i]) << 32 | cand[i];
    qsort(kv, (size_t)nc, sizeof *kv, cmp_u64);
    for (int i = 0; i < nc; i++) cand[i] = (uint32_t)kv[i];
    free(kv);
  }
  return make_frontier_jobs_at(cap, cand, nc);
}
static int make_frontier_jobs_at(int cap, const uint32_t *pcs, int npc) {
  int made = 0;
  for (int ci = 0; ci < npc && made < cap; ci++) {
    const uint32_t pc = pcs[ci];
    const uint8_t b = BR[pc];
    if (!(b == 1 || b == 2)) continue;
    /* (COV_CONC: a branch's first job is the concolic one; the others only
     * once it has failed, CRES 2. TRIED 1: tried by it, 2: by them too.) */
    if (g_conc_on ? (TRIED[pc] == 2 || (TRIED[pc] == 1 && CRES[pc] != 2)) : TRIED[pc] != 0) continue;
    if (rom_off(pc) < 0) continue;
    const bool conc_first = g_conc_on && !TRIED[pc];
    TRIED[pc] = TRIED[pc] ? 2 : 1;
    const uint32_t org = ORIGIN[pc];
    if (!org) continue;
    const uint8_t op = peek(pc);
    char flag; int tv; br_flag(op, &flag, &tv);
    const bool want_taken = (b == 2);          /* only "not taken" seen */
    if (conc_first) {
      Job c = { .snap = (int)org - 1, .seed = rnd(), .frames = 480, .maxwait = 200, .trig_pc = pc,
                .method = M_FCONC, .reseed = 0, .mode_after = 1, .a1 = want_taken ? 1u : 0u };
      if (add_job(c) >= 0) { made++; g_fconc_made++; }
      continue;
    }
    const int want = want_taken ? tv : !tv;    /* flag value we need */
    Job j = { .snap = (int)org - 1, .seed = rnd(), .frames = 480, .maxwait = 200,
              .method = M_FSOLVE, .reseed = 0, .mode_after = 1 };
    bool solved = false;
    /* walk back to the flag's producer F, and the instruction before it */
    int stF = 0; uint32_t F = pc, L = NOTRIG; int stL = 0;
    for (int k = 0; k < 4; k++) {
      F = prev_insn(F, &stF);
      if (F == NOTRIG) break;
      if (sets_flag(peek(F), flag)) { L = prev_insn(F, &stL); break; }
    }
    if (F != NOTRIG && F != pc) {
      const uint8_t fo = peek(F); const char *fm = kMn[fo];
      const bool w16m = !(stF == 4 || (stF & 2)), w16x = !(stF == 4 || (stF & 1));
      const bool xreg = !strcmp(fm, "LDX") || !strcmp(fm, "LDY") || !strcmp(fm, "CPX") || !strcmp(fm, "CPY");
      const int width = (xreg ? w16x : w16m) ? 2 : 1;
      const uint32_t mask = width == 2 ? 0xFFFF : 0xFF, sign = width == 2 ? 0x8000 : 0x80;
      const uint32_t imm = peek(F + 1) | (width == 2 ? peek(F + 2) << 8 : 0);
      uint32_t val = 0; bool ok = false; uint32_t at = NOTRIG;
      if ((!strcmp(fm, "LDA") || !strcmp(fm, "LDX") || !strcmp(fm, "LDY")) && is_mem_mode(fo)) {
        if (flag == 'Z') { val = want ? 0 : 1; ok = true; }
        if (flag == 'N') { val = want ? sign : 0; ok = true; }
        at = F;
      } else if ((!strcmp(fm, "CMP") || !strcmp(fm, "CPX") || !strcmp(fm, "CPY")) && kImm[fo] && L != NOTRIG) {
        const uint8_t lo = peek(L); const char *lm = kMn[lo];
        const char *need = !strcmp(fm, "CMP") ? "LDA" : !strcmp(fm, "CPX") ? "LDX" : "LDY";
        if (!strcmp(lm, need) && is_mem_mode(lo)) {
          at = L;
          if (flag == 'Z') { val = want ? imm : (imm + 1) & mask; ok = true; }
          if (flag == 'C') { if (want) { val = imm; ok = true; } else if (imm) { val = imm - 1; ok = true; } }
          if (flag == 'N') { val = want ? (imm + sign) & mask : imm; ok = true; }
        }
      } else if ((!strcmp(fm, "CMP") || !strcmp(fm, "CPX") || !strcmp(fm, "CPY")) && is_mem_mode(fo) && L != NOTRIG &&
                 kImm[peek(L)] && (!strcmp(kMn[peek(L)], "LDA") || !strcmp(kMn[peek(L)], "LDX") || !strcmp(kMn[peek(L)], "LDY"))) {
        const uint32_t li = peek(L + 1) | (width == 2 ? peek(L + 2) << 8 : 0);
        at = F;
        if (flag == 'Z') { val = want ? li : (li + 1) & mask; ok = true; }
        if (flag == 'C') { if (want) { val = li; ok = true; } else if (li < mask) { val = li + 1; ok = true; } }
      } else if (!strcmp(fm, "AND") && kImm[fo] && L != NOTRIG && !strcmp(kMn[peek(L)], "LDA") && is_mem_mode(peek(L))) {
        at = L;
        if (flag == 'Z') { val = want ? 0 : imm; ok = imm != 0 || want; }
        if (flag == 'N') { val = want ? sign : 0; ok = !want || (imm & sign); }
      } else if (!strcmp(fm, "BIT") && is_mem_mode(fo) && (flag == 'N' || flag == 'V')) {
        at = F; val = want ? (flag == 'N' ? sign : sign >> 1) : 0; ok = true;
      } else if ((!strcmp(fm, "INC") || !strcmp(fm, "DEC")) && is_mem_mode(fo) && flag == 'Z') {
        at = F; val = want ? (!strcmp(fm, "DEC") ? 1 : mask) : 5; ok = true;
      } else if ((!strcmp(fm, "LSR") || !strcmp(fm, "ASL")) && flag == 'C') {
        const bool lsr = !strcmp(fm, "LSR");
        const uint32_t v1 = want ? (lsr ? 1 : sign) : 0;
        if (is_mem_mode(fo)) { at = F; val = v1; ok = true; }
        else if (fo == 0x4A || fo == 0x0A) {
          if (L != NOTRIG && !strcmp(kMn[peek(L)], "LDA") && is_mem_mode(peek(L))) { at = L; val = v1; ok = true; }
        }
      }
      if (ok && at != NOTRIG) {
        j.trig_pc = at; j.action = A_SETOPND; j.a1 = val; j.width = (uint8_t)width;
        solved = true;
      }
    }
    if (!solved) {
      const int8_t rel = (int8_t)peek(pc + 1);
      const uint32_t tgt = want_taken ? adv(pc, 2 + rel) : adv(pc, 2);
      j.trig_pc = pc; j.action = A_SETPC; j.a1 = tgt; j.method = M_FFORCE;
    }
    if (add_job(j) >= 0) { made++; if (solved) g_fsolve_made++; else g_fforce_made++; }
  }
  return made;
}

/* code bytes etc. */
typedef struct { uint64_t insn_rom, insn_ram, bytes_code, entries; } Census;
static uint8_t *CODEB;   /* per ROM byte: 1 = in an instruction that ran */
static Census census_of(const uint8_t *M) {
  Census c = { 0 };
  memset(CODEB, 0, g_romsize);
  for (uint32_t pc = 0; pc < (1u << 24); pc++) {
    const uint8_t m = M[pc];
    if (!m) continue;
    const int32_t off = rom_off(pc);
    for (int s = 0; s < 5; s++) {
      if (!(m & (1 << s))) continue;
      if (off < 0) { c.insn_ram++; continue; }
      c.insn_rom++;
      const int l = ilen(g_rom[off], s);
      for (int k = 0; k < l; k++) { const int32_t o2 = rom_off(adv(pc, k)); if (o2 >= 0) CODEB[o2] = 1; }
    }
    if (ENT[pc]) c.entries++;
  }
  for (uint32_t i = 0; i < g_romsize; i++) c.bytes_code += CODEB[i];
  return c;
}
static Census census(void) { Census cl = census_of(CLEAN); (void)cl; return census_of(COV); }

/* static tracing from everything that ran */
/* An instruction's static successors at width state s: up to 2, each with
 * its state (a call keeps the widths at its target). */
static int static_succ(uint32_t pc, int s, uint32_t *succ, int *sst) {
  const int32_t off = rom_off(pc);
  if (off < 0) return 0;
  const uint8_t op = g_rom[off];
  const int l = ilen(op, s);
  const char *m = kMn[op];
  int ns = 0; int s2 = s;
  if (!strcmp(m, "REP")) s2 = s & ~((g_rom[rom_off(adv(pc, 1))] >> 4) & 3);
  else if (!strcmp(m, "SEP")) s2 = s | ((g_rom[rom_off(adv(pc, 1))] >> 4) & 3);
  if (!strcmp(m, "RTS") || !strcmp(m, "RTL") || !strcmp(m, "RTI") || !strcmp(m, "BRK") || !strcmp(m, "COP") ||
      !strcmp(m, "STP") || !strcmp(m, "PLP") || !strcmp(m, "XCE") || op == 0x6C || op == 0x7C || op == 0xDC || op == 0xFC) ns = 0;
  else if (!strcmp(m, "JMP") && op == 0x4C) { succ[ns++] = (pc & 0xFF0000) | (g_rom[rom_off(adv(pc,1))] | g_rom[rom_off(adv(pc,2))] << 8); }
  else if (op == 0x5C) { succ[ns++] = g_rom[rom_off(adv(pc,1))] | g_rom[rom_off(adv(pc,2))] << 8 | (uint32_t)g_rom[rom_off(adv(pc,3))] << 16; }
  else if (op == 0x80) { succ[ns++] = adv(pc, 2 + (int8_t)g_rom[rom_off(adv(pc,1))]); }
  else if (op == 0x82) { succ[ns++] = adv(pc, 3 + (int16_t)(g_rom[rom_off(adv(pc,1))] | g_rom[rom_off(adv(pc,2))] << 8)); }
  else if (is_cbr(op)) { succ[ns++] = adv(pc, 2 + (int8_t)g_rom[rom_off(adv(pc,1))]); succ[ns++] = adv(pc, 2); }
  else if (op == 0x20) { succ[ns++] = (pc & 0xFF0000) | (g_rom[rom_off(adv(pc,1))] | g_rom[rom_off(adv(pc,2))] << 8); succ[ns++] = adv(pc, l); }
  else if (op == 0x22) { succ[ns++] = g_rom[rom_off(adv(pc,1))] | g_rom[rom_off(adv(pc,2))] << 8 | (uint32_t)g_rom[rom_off(adv(pc,3))] << 16; succ[ns++] = adv(pc, l); }
  else succ[ns++] = adv(pc, l);
  for (int k = 0; k < ns; k++) { succ[k] &= 0xFFFFFF; sst[k] = (k == 0 && (op == 0x20 || op == 0x22)) ? s : s2; }
  return ns;
}
static uint8_t *STAT;   /* per address: states reached statically */
static uint64_t static_trace(uint64_t *bytes_out) {
  uint32_t *wl = malloc(sizeof(uint32_t) * (1u << 24)); size_t n = 0;
  memset(STAT, 0, 1u << 24);
  for (uint32_t pc = 0; pc < (1u << 24); pc++) {
    if (!COV[pc] || rom_off(pc) < 0) continue;
    for (int s = 0; s < 4; s++) if (COV[pc] & (1 << s)) { STAT[pc] |= 1 << s; wl[n++] = pc | (uint32_t)s << 24; }
  }
  /* dispatch tables found are static targets too */
  for (int h = 0; h < SITE_CAP; h++) {
    if (!SH->site_key[h]) continue;
    SiteRec *s = &SH->site[h];
    const int st = any_state(COV[s->target]);
    if (st < 0 || st > 3) continue;
    for (int k = 0; k < 256; k++) {
      const int32_t e = s->tab + k * s->stride;
      if (e < 0 || (uint32_t)e + s->stride > g_romsize) break;
      uint32_t t = g_rom[e] | g_rom[e + 1] << 8;
      if (s->op == 0x60 || s->op == 0x6B) t = (t + 1) & 0xFFFF;
      const uint32_t bank = s->stride == 3 ? g_rom[e + 2] : (s->target >> 16);
      const uint32_t tgt = (bank << 16) | t;
      if (!valid_code_ptr(tgt)) break;
      if (!(STAT[tgt] & (1 << st))) { STAT[tgt] |= 1 << st; wl[n++] = tgt | (uint32_t)st << 24; }
    }
  }
  while (n) {
    const uint32_t w = wl[--n], pc = w & 0xFFFFFF; int s = w >> 24;
    uint32_t succ[2]; int sst[2];
    const int ns = static_succ(pc, s, succ, sst);
    for (int k = 0; k < ns; k++) {
      const uint32_t t = succ[k]; const int st = sst[k];
      if (rom_off(t) < 0) continue;
      if (!(STAT[t] & (1 << st))) { STAT[t] |= 1 << st; wl[n++] = t | (uint32_t)st << 24; }
    }
  }
  free(wl);
  uint8_t *sb = calloc(g_romsize, 1); uint64_t extra = 0, bytes = 0;
  for (uint32_t pc = 0; pc < (1u << 24); pc++) {
    const uint8_t m = STAT[pc] & ~COV[pc];
    if (!m) continue;
    const int32_t off = rom_off(pc);
    for (int s = 0; s < 4; s++) if (m & (1 << s)) {
      extra++;
      const int l = ilen(g_rom[off], s);
      for (int k = 0; k < l; k++) { const int32_t o2 = rom_off(adv(pc, k)); if (o2 >= 0 && !CODEB[o2]) sb[o2] = 1; }
    }
  }
  for (uint32_t i = 0; i < g_romsize; i++) bytes += sb[i];
  free(sb);
  *bytes_out = bytes;
  return extra;
}
/* Where the code reached statically and not run comes from: each such
 * instruction is credited to the first root that reaches it, the roots taken
 * in order of what they reach alone. Roots: the unseen side of a branch seen
 * going one way only (BR 1 or 2), and a dispatch table's entry not run. The
 * biggest roots are listed, to aim the frontier at them. */
static void static_roots_report(FILE *out) {
  typedef struct { uint32_t pc, tgt; int st; uint8_t kind; uint32_t reach; } Root;
  enum { kRoots = 1 << 16 };
  Root *rt = malloc(sizeof(Root) * kRoots); int nr = 0;
  for (uint32_t pc = 0; pc < (1u << 24) && nr < kRoots; pc++) {
    const uint8_t b = BR[pc];
    if (!(b == 1 || b == 2) || rom_off(pc) < 0) continue;
    const int st = any_state(COV[pc]); if (st < 0 || st > 3) continue;
    const uint32_t tgt = b == 1 ? adv(pc, 2) : adv(pc, 2 + (int8_t)g_rom[rom_off(adv(pc, 1))]);
    if (COV[tgt] & (1 << st)) continue;
    rt[nr++] = (Root){ pc, tgt & 0xFFFFFF, st, 0, 0 };
  }
  for (int h = 0; h < SITE_CAP && nr < kRoots; h++) {
    if (!SH->site_key[h]) continue;
    SiteRec *sr = &SH->site[h];
    const int st = any_state(COV[sr->target]); if (st < 0 || st > 3) continue;
    for (int k = 0; k < 256 && nr < kRoots; k++) {
      const int32_t e = sr->tab + k * sr->stride;
      if (e < 0 || (uint32_t)e + sr->stride > g_romsize) break;
      uint32_t t = g_rom[e] | g_rom[e + 1] << 8;
      if (sr->op == 0x60 || sr->op == 0x6B) t = (t + 1) & 0xFFFF;
      const uint32_t bank = sr->stride == 3 ? g_rom[e + 2] : (sr->target >> 16);
      const uint32_t tgt = (bank << 16) | t;
      if (!valid_code_ptr(tgt)) break;
      if (COV[tgt] & (1 << st)) continue;
      rt[nr++] = (Root){ sr->site, tgt, st, 1, 0 };
    }
  }
  uint8_t *seen = calloc(1u << 24, 1); uint32_t *wl = malloc(sizeof(uint32_t) * (1u << 22));
  /* what each root reaches alone (instructions not run) */
  uint32_t *touched = malloc(sizeof(uint32_t) * (1u << 22));
  for (int r = 0; r < nr; r++) {
    size_t n = 0, nt = 0; uint32_t cnt = 0;
    wl[n++] = rt[r].tgt | (uint32_t)rt[r].st << 24; seen[rt[r].tgt] |= 1 << rt[r].st; touched[nt++] = rt[r].tgt;
    while (n && n < (1u << 22) - 4) {
      const uint32_t w = wl[--n], pc = w & 0xFFFFFF; const int s = w >> 24;
      if (COV[pc] & (1 << s)) continue;   /* (into code that ran: it is the runs') */
      cnt++;
      uint32_t succ[2]; int sst[2]; const int ns = static_succ(pc, s, succ, sst);
      for (int k = 0; k < ns; k++) if (rom_off(succ[k]) >= 0 && !(seen[succ[k]] & (1 << sst[k]))) { seen[succ[k]] |= 1 << sst[k]; wl[n++] = succ[k] | (uint32_t)sst[k] << 24; if (nt < (1u << 22)) touched[nt++] = succ[k]; }
    }
    for (size_t q = 0; q < nt; q++) seen[touched[q]] = 0;
    rt[r].reach = cnt;
  }
  uint64_t tot[2] = {0, 0}, nk[2] = {0, 0};
  for (int r = 0; r < nr; r++) { tot[rt[r].kind] += rt[r].reach; nk[rt[r].kind] += rt[r].reach > 0; }
  fprintf(out, "\nRoots of the code reached statically and not run (instructions each reaches alone, overlaps counted in each):\n");
  int nb = 0; for (int r = 0; r < nr; r++) nb += !rt[r].kind;
  fprintf(out, "  one-sided branches: %d roots, %llu with code behind them, %llu instructions\n", nb, (unsigned long long)nk[0], (unsigned long long)tot[0]);
  fprintf(out, "  dispatch entries not run: %llu with code behind them, %llu instructions\n", (unsigned long long)nk[1], (unsigned long long)tot[1]);
  fprintf(out, "  biggest:\n");
  for (int t = 0; t < 25; t++) {
    int b = -1; for (int r = 0; r < nr; r++) if (rt[r].reach && (b < 0 || rt[r].reach > rt[b].reach)) b = r;
    if (b < 0) break;
    const char *why = rt[b].kind ? "dispatch entry" : (BR[rt[b].pc] == 1 ? "branch, fall-through unseen" : "branch, taken side unseen");
    fprintf(out, "    %06x -> %06x  %-28s %6u instructions; concolic: %s\n", rt[b].pc, rt[b].tgt, why, rt[b].reach,
            !CRES ? "-" : CRES[rt[b].pc] == 2 ? "failed" : CRES[rt[b].pc] == 1 ? "opened (since run past)" : "not tried");
    rt[b].reach = 0;
  }
  free(seen); free(wl); free(rt); free(touched);
}


/* superset scoring */
static double g_lr[256];
static double score_at(uint32_t off, int s) {
  uint32_t pc = off_addr(off);
  double sc = 0; uint8_t lastop = 0; int rep = 0;
  for (int k = 0; k < 12; k++) {
    const int32_t o = rom_off(pc);
    if (o < 0) return sc - 4;
    const uint8_t op = g_rom[o];
    sc += g_lr[op];
    if (op == 0x00 || op == 0x02 || op == 0xDB || op == 0x42) sc -= 6;
    if (op == lastop) { if (++rep >= 2) sc -= 3; } else rep = 0;
    lastop = op;
    const char *m = kMn[op];
    if ((op & 0x0F) == 0x0D || (op & 0x0F) == 0x0C || (op & 0x0F) == 0x0E) {   /* absolute operands */
      const uint32_t a = g_rom[rom_off(adv(pc,1))] | g_rom[rom_off(adv(pc,2))] << 8;
      const bool store = !strcmp(m, "STA") || !strcmp(m, "STX") || !strcmp(m, "STY") || !strcmp(m, "STZ");
      if (store && a >= 0x8000) sc -= 5;
      if ((a >= 0x2000 && a < 0x2100) || (a >= 0x2200 && a < 0x4000) || (a >= 0x4400 && a < 0x6000)) sc -= 3;
    }
    if (!strcmp(m, "RTS") || !strcmp(m, "RTL") || !strcmp(m, "RTI") || op == 0x4C || op == 0x5C || op == 0x80 || op == 0x82) return sc + 2;
    int ss = s;
    if (!strcmp(m, "REP")) ss = s & ~((g_rom[rom_off(adv(pc,1))] >> 4) & 3);
    if (!strcmp(m, "SEP")) ss = s | ((g_rom[rom_off(adv(pc,1))] >> 4) & 3);
    pc = adv(pc, ilen(op, s));
    s = ss;
    if ((pc & 0xFFFF) < 0x8000) return sc - 4;
  }
  return sc;
}
static int cmp_dbl(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static void report(FILE *f, const char *label, double t0) {
  Census cl = census_of(CLEAN);
  Census c = census();
  fprintf(f, "%-28s %5.0fs  insns %7llu (clean %7llu)  ram-insns %6llu  code bytes %7llu = %5.2f%% of ROM (clean %5.2f%%)  entries %6llu  snaps %d  jobs %llu\n",
          label, now() - t0, (unsigned long long)c.insn_rom, (unsigned long long)cl.insn_rom, (unsigned long long)c.insn_ram,
          (unsigned long long)c.bytes_code, 100.0 * c.bytes_code / g_romsize, 100.0 * cl.bytes_code / g_romsize, (unsigned long long)c.entries,
          SH->pool_n, (unsigned long long)(SH->jobs[0] + SH->jobs[1] + SH->jobs[2] + SH->jobs[3] + SH->jobs[4]));
  fflush(f);
}

/* ---------------- SPC700 report and files ---------------- */
static int cmp_spc_hits(const void *a, const void *b) {
  const SpcRec *x = *(SpcRec *const *)a, *y = *(SpcRec *const *)b;
  return x->hits < y->hits ? 1 : x->hits > y->hits ? -1 : (int)x->pc - (int)y->pc;
}
/* the timer counter or port an instruction reads to wait on ($F4-$F7,
 * $FD-$FF), as apu_native.inc's wait loops begin; -1: none */
static int spc_wait_reg(const SpcRec *r) {
  static const uint8_t dp1[] = { 0xe4, 0xf8, 0xeb, 0x64, 0x3e, 0x7e }, ab[] = { 0xe5, 0xe9, 0xec, 0x65, 0x1e, 0x5e };
  int adr = -1;
  for (unsigned i = 0; i < sizeof dp1; i++) if (r->b[0] == dp1[i]) adr = r->b[1];
  for (unsigned i = 0; i < sizeof ab; i++) if (r->b[0] == ab[i] && r->b[2] == 0) adr = r->b[1];
  if (r->b[0] == 0x78) adr = r->b[2];   /* CMP dp,#imm */
  return (adr >= 0xf4 && adr <= 0xf7) || adr >= 0xfd ? adr : -1;
}
static void spc_report(FILE *out, const char *dir) {
  static SpcRec *list[SPC_CAP];
  uint32_t n = 0, entered = 0, clean = 0; uint64_t runs = 0;
  for (uint32_t h = 0; h < SPC_CAP; h++) if (SP->key[h]) {
    SpcRec *r = &SP->rec[h]; list[n++] = r;
    entered += r->flags & SF_ENTERED ? 1 : 0; clean += r->flags & SF_CLEAN ? 1 : 0; runs += r->hits;
  }
  qsort(list, n, sizeof *list, cmp_spc_hits);
  /* the settled image: the first clean plain run's end, else the last boot image */
  const uint32_t ni = SP->img_n < SPC_IMG_MAX ? SP->img_n : SPC_IMG_MAX;
  int settled = -1;
  for (uint32_t i = 0; i < ni; i++) if (SP->img[i].kind == IMG_PLAIN_END && SP->img[i].clean && settled < 0) settled = (int)i;
  for (uint32_t i = 0; i < ni && settled < 0; i++) if (SP->img[i].kind == IMG_PLAIN_END) settled = (int)i;
  uint32_t in_img = 0, in_img_clean = 0, bytes = 0, versions = 0;
  static uint8_t seen[0x10000], code[0x10000];
  for (uint32_t k = 0; k < n; k++) {
    const SpcRec *r = list[k];
    if (seen[r->pc]++) versions++;
    bool same = settled >= 0;
    for (int b = 0; b < r->len && same; b++) same = SP->ram[settled][(uint16_t)(r->pc + b)] == r->b[b];
    if (same) { in_img++; if (r->flags & SF_CLEAN) in_img_clean++; for (int b = 0; b < r->len; b++) code[(uint16_t)(r->pc + b)] = 1; }
  }
  for (uint32_t a = 0; a < 0x10000; a++) bytes += code[a];
  uint32_t sites = 0, pairs = 0; static uint8_t site_seen[0x10000];
  for (uint32_t h = 0; h < SPC_SITE_CAP; h++) if (SP->site_key[h]) { pairs++; const uint16_t st = (uint16_t)((SP->site_key[h] - 1) >> 16); if (!site_seen[st]++) sites++; }

  fprintf(out, "\nSPC700 (the sound CPU; boot ROM code not counted):\n");
  fprintf(out, "  instructions recorded (place and bytes)   %u   (%u in clean state, %u entered by a transfer, %llu runs)\n",
          n, clean, entered, (unsigned long long)runs);
  fprintf(out, "  the same place with other bytes            %u\n", versions);
  fprintf(out, "  JMP [!a+X] sites / (site, target) pairs    %u / %u\n", sites, pairs);
  if (SP->full) fprintf(out, "  NOT RECORDED, table full                   %u runs\n", SP->full);
  fprintf(out, "  instructions that are no transfer and did not go on to the next (0 unless the length table is wrong, or sleep/stop ran): %u\n", SP->len_odd);
  fprintf(out, "  sound RAM images kept: %u%s\n", ni, SP->img_more ? " (more were seen and not kept)" : "");
  for (uint32_t i = 0; i < ni; i++)
    fprintf(out, "    spc_image_%u.bin  %s, pc %04x, frame %u, %s state, hash %08x%s\n", i,
            SP->img[i].kind == IMG_BOOT ? "boot ROM jumped to uploaded code" : "end of a plain run",
            SP->img[i].entry, SP->img[i].frame, SP->img[i].clean ? "clean" : "changed", SP->img[i].hash,
            (int)i == settled ? "  <- the settled image" : "");
  if (settled >= 0)
    fprintf(out, "  recorded instructions as they stand in the settled image: %u of %u (%u clean), %u code bytes; the rest ran from bytes since replaced\n",
            in_img, n, in_img_clean, bytes);
  else fprintf(out, "  no plain run ended: no settled image\n");
  fprintf(out, "  most run (the main loop's wait is normally first):\n");
  for (uint32_t k = 0; k < n && k < 8; k++) {
    const SpcRec *r = list[k];
    const int w = spc_wait_reg(r);
    fprintf(out, "    %04x  %02x", r->pc, r->b[0]);
    for (int b = 1; b < 3; b++) { if (b < r->len) fprintf(out, " %02x", r->b[b]); else fprintf(out, "   "); }
    fprintf(out, "  %10u runs", r->hits);
    if (w >= 0xfd) fprintf(out, "  reads timer %d's counter", w - 0xfd);
    else if (w >= 0) fprintf(out, "  reads port %d", w - 0xf4);
    fprintf(out, "\n");
  }

  char path[512];
  snprintf(path, sizeof path, "%s/spc_cov.bin", dir);
  FILE *f = fopen(path, "wb");
  for (uint32_t k = 0; k < n; k++) {
    const SpcRec *r = list[k];
    const uint8_t rec[16] = { (uint8_t)r->pc, (uint8_t)(r->pc >> 8), r->len, r->flags, r->b[0], r->b[1], r->b[2], 0,
      (uint8_t)r->hits, (uint8_t)(r->hits >> 8), (uint8_t)(r->hits >> 16), (uint8_t)(r->hits >> 24),
      (uint8_t)r->clean, (uint8_t)(r->clean >> 8), (uint8_t)(r->clean >> 16), (uint8_t)(r->clean >> 24) };
    fwrite(rec, 1, sizeof rec, f);
  }
  fclose(f);
  snprintf(path, sizeof path, "%s/spc_sites.txt", dir);
  f = fopen(path, "w");
  for (uint32_t h = 0; h < SPC_SITE_CAP; h++) if (SP->site_key[h])
    fprintf(f, "%04x %04x %u\n", (unsigned)((SP->site_key[h] - 1) >> 16), (unsigned)((SP->site_key[h] - 1) & 0xffff), SP->site_hits[h]);
  fclose(f);
  for (uint32_t i = 0; i < ni; i++) {
    snprintf(path, sizeof path, "%s/spc_image_%u.bin", dir, i);
    f = fopen(path, "wb"); fwrite(SP->ram[i], 1, 0x10000, f); fclose(f);
  }
}

int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "cov ROM OUTDIR SECONDS\n"); return 1; }
  FILE *rf = fopen(argv[1], "rb"); if (!rf) { perror("rom"); return 1; }
  fseek(rf, 0, SEEK_END); long sz = ftell(rf); fseek(rf, 0, SEEK_SET);
  uint8_t *raw = malloc(sz); if (fread(raw, 1, sz, rf) != (size_t)sz) return 1; fclose(rf);
  const long hdr = sz % 1024; g_rom = raw + hdr; g_romsize = (uint32_t)(sz - hdr);
  g_rommask = 1; while (g_rommask < g_romsize) g_rommask <<= 1; g_rommask--;
  const uint8_t srs = g_rom[0x7FD8]; g_sramsize = srs ? (1024u << srs) : 0; if (g_sramsize > 0x8000) g_sramsize = 0x8000;
  const double budget = atof(argv[3]);
  g_conc_on = getenv("COV_CONC") ? atoi(getenv("COV_CONC")) : 1;
  g_dconc_on = g_conc_on && getenv("COV_DCONC") && atoi(getenv("COV_DCONC"));   /* (the concolic frontier is the default: owner decision 2026-12-17; 0 the reference) */
  char path[512]; snprintf(path, sizeof path, "%s/summary.txt", argv[2]);
  FILE *out = fopen(path, "w"); if (!out) { perror("out"); return 1; }

  SH = shmap(sizeof(Shared));
  POOL = shmap(sizeof(State) * (size_t)POOL_MAX);
  COV = shmap(1u << 24); CLEAN = shmap(1u << 24); ENT = shmap(1u << 24); BR = shmap(1u << 24); TRIED = calloc(1u << 24, 1); CRES = shmap(1u << 24); CRESD = shmap(1u << 24);
  ORIGIN = shmap(sizeof(uint32_t) << 24); ROMDATA = shmap(g_romsize);
  FD = shmap(2u << 24); FSMIN = shmap(2u << 24); FSMAX = shmap(2u << 24); FDB = shmap(1u << 24); FF = shmap(1u << 24);
  HIT = shmap(4u << 24);
  SP = shmap(sizeof(SpcShared));
  DISP_DONE = calloc(1u << 24, 1); CODEB = calloc(g_romsize, 1); STAT = calloc(1u << 24, 1);

  /* machine */
  A = calloc(1, sizeof(Apu)); P = spc_init(A); A->spc = P; A->romReadable = true;
  D = dsp_init(A->ram); dsp_reset(D); dsp_set_output_suppressed(D, true); A->dsp = D;
  for (int i = 0; i < 3; i++) A->timer[i].cycles = 0;
  spc_reset(P);
  C = interp816_init(NULL, bus_read, bus_write); C->brkHookEnabled = false;
  memset(&S, 0, sizeof S);
  interp816_reset(C);
  apu_tick(7);   /* (the SPC700's reset, as apu_reset has it: S.spcCycles is the full emulation's cycle count) */
  C->sp = 0x1FF;   /* SL is undefined at reset; $01FF is the common value */
  st_save(&POOL[0]); SH->pool_n = 1;
  fprintf(out, "ROM %s: %u KB LoROM, SRAM %u bytes; budget %.0f s, %d workers\n\n", argv[1], g_romsize / 1024, g_sramsize, budget, NW);
  const double t0 = now();
  if (argc >= 6) {   /* speed test: one job in this process: cov ROM OUT 0 MODE FRAMES */
    g_wbuf = malloc(sizeof(State));
    SH->deadline = now() + 1e6;
    if (getenv("PCHIST")) { g_hist = calloc(1 << 24, 4); g_histfrom = (uint32_t)atoi(getenv("PCHIST")); }
    t1trace_open();
    if (getenv("SPCPW")) g_spcpw = fopen(getenv("SPCPW"), "w");
    SH->job_n = 0;
    add_job((Job){ .snap = 0, .seed = 3, .frames = atoi(argv[5]), .trig_pc = NOTRIG, .method = M_PLAIN, .reseed = 1, .mode = (uint8_t)atoi(argv[4]) });
    run_job(&SH->job[0]);
    if (g_t1trace) fclose(g_t1trace);
    if (g_spcpw) { fprintf(g_spcpw, "END %llx\n", (unsigned long long)S.spcCycles); fclose(g_spcpw); g_spcpw = NULL; spc_report(stdout, argv[2]); }
    if (argc >= 7) { SH->job_n = 0; add_job((Job){ .snap = atoi(argv[6]), .seed = 5, .frames = 600, .trig_pc = NOTRIG, .method = M_FUZZ, .reseed = 1, .mode = 1 });
      const double t1 = now(); run_job(&SH->job[0]); printf("fuzz from snap %s: 600 frames %.2fs\n", argv[6], now() - t1); }
    if (getenv("PCDUMP") && g_hist) { FILE *pf = fopen(getenv("PCDUMP"), "wb");
      for (uint32_t a = 0; a < (1u << 24); a++) if (g_hist[a]) { uint32_t rec[2] = { a, g_hist[a] }; fwrite(rec, 4, 2, pf); }
      fclose(pf); }
    if (getenv("DUMP")) { FILE *df = fopen(getenv("DUMP"), "wb"); fwrite(S.vram, 1, 0x10000, df); fwrite(S.cgram, 1, 512, df); fwrite(S.oam, 1, 544, df); fwrite(S.preg, 1, 0x40, df); fwrite(S.scr, 2, 8, df); fwrite(S.wram, 1, 0x20000, df); fclose(df); }
    if (g_hist) { for (int k = 0; k < 60; k++) { uint32_t bi = 0, bv = 0; for (uint32_t a = 0; a < (1u << 24); a++) if (g_hist[a] > bv) { bv = g_hist[a]; bi = a; }
        if (!bv) break; printf("  %06X %10u\n", bi, bv); g_hist[bi] = 0; }
      printf("frame %u nmitimen %02X reads4016 %u reads4218 %u\n", S.frame, S.nmitimen, g_r4016, g_r4218); }
    printf("mode %s: %d frames in %.2f s, %llu insns, snapshots %d\n", argv[4], atoi(argv[5]), now() - t0, (unsigned long long)SH->newi[0], SH->pool_n);
    return 0;
  }

  /* phase 1: plain run, no input */
  SH->job_n = 0;
  add_job((Job){ .snap = 0, .seed = 1, .frames = 5400, .trig_pc = NOTRIG, .method = M_PLAIN, .reseed = 1, .mode = 0 });
  /* menu presser: Start, then A, every 2 s (gets past title screens and menus) */
  add_job((Job){ .snap = 0, .seed = 2, .frames = 7200, .trig_pc = NOTRIG, .method = M_PLAIN, .reseed = 1, .mode = 2 });
  SH->deadline = now() + 1e6;
  run_batch();
  report(out, "1 plain + menu runs", t0);
  Census cplain = census();

  /* phase 2: input fuzzing */
  const double t2 = now() + budget * 0.25;
  SH->deadline = t2;
  while (now() < t2) { SH->job_n = 0; make_fuzz_jobs(32, 600); run_batch(); }
  report(out, "2 + input fuzzing", t0);

  /* phase 3: dispatch tables */
  const double t3 = now() + budget * 0.15;
  int nd = 0;
  SH->deadline = t3;
  while (now() < t3) { SH->job_n = 0; int k = make_dispatch_jobs(64); nd += k; if (!k) break; run_batch(); }
  report(out, "3 + dispatch tables", t0);

  /* phase 4: frontier branches */
  const double t4 = now() + budget * 0.25;
  int nf = 0;
  SH->deadline = t4;
  while (now() < t4) { SH->job_n = 0; int k = make_frontier_jobs(128); nf += k; if (!k) break; run_batch(); }
  report(out, "4 + frontier branches", t0);

  /* phase 5: all methods, mixed, until the budget */
  const double t5 = t0 + budget;
  SH->deadline = t5;
  while (now() < t5) {
    SH->job_n = 0;
    nd += make_dispatch_jobs(32); nf += make_frontier_jobs(64); make_fuzz_jobs(32, 600);
    run_batch();
  }
  report(out, "5 + mixed rounds", t0);

  fprintf(out, "\nNew (address, width) instructions found, by method:\n");
  for (int m = 0; m < M_N; m++)
    fprintf(out, "  %-26s %8llu   (jobs %llu, actions applied %llu, derailed %llu, bits rolled back %llu)\n", kMethod[m], (unsigned long long)SH->newi[m],
            (unsigned long long)SH->jobs[m], (unsigned long long)SH->fired[m], (unsigned long long)SH->derails[m], (unsigned long long)SH->rolled[m]);
  fprintf(out, "  dispatch jobs made %d, frontier jobs made %d (RAM solve %d, forced %d, concolic %d); frames emulated %llu\n",
          nd, nf, g_fsolve_made, g_fforce_made, g_fconc_made, (unsigned long long)SH->frames);
  if (g_conc_on) {
    fprintf(out, "  concolic:");
    for (int k = 0; k < CS_N; k++) fprintf(out, "%s %s %llu", k ? "," : "", kConcStat[k], (unsigned long long)SH->conc[k]);
    fprintf(out, "\n");
    { fprintf(out, "  concolic: conditions from tagged constants only, by where they came from:");
      static uint32_t h[0x6000]; memcpy(h, SH->hwreg, sizeof h);
      for (int t = 0; t < 16; t++) { int b = 0; for (int r = 1; r < 0x6000; r++) if (h[r] > h[b]) b = r; if (!h[b]) break;
        const unsigned g = 0x2000u + (unsigned)b;
        if (g == kTagDma) fprintf(out, " DMA %u", h[b]); else if (g == kTagWmdata) fprintf(out, " $2180 %u", h[b]); else if (g == kTagCap) fprintf(out, " size-cap %u", h[b]); else if (g == kTagAddr) fprintf(out, " read-at-symbolic-address %u", h[b]);
        else if (g >= kTagOp && g < kTagOp + 0x100) fprintf(out, " after-op-%02X %u", g - kTagOp, h[b]); else fprintf(out, " $%04X %u", g, h[b]);
        h[b] = 0; }
      fprintf(out, "\n"); }
    fprintf(out, "  dispatch concolic (jobs made %d):", g_dconc_made);
    for (int k = 0; k < CS_N; k++) fprintf(out, "%s %s %llu", k ? "," : "", kConcStat[k], (unsigned long long)SH->dconc[k]);
    fprintf(out, "\n");
    fprintf(out, "  concolic tracing lost: out of room %llu, a read the IR does not make %llu, a write %llu, a guard %llu\n",
            (unsigned long long)SH->closs[0], (unsigned long long)SH->closs[1], (unsigned long long)SH->closs[2], (unsigned long long)SH->closs[3]);
  }
  int nsites = 0; for (int h = 0; h < SITE_CAP; h++) if (SH->site_key[h]) nsites++;
  fprintf(out, "  dispatch (site, target) pairs recorded: %d\n", nsites);

  /* accounting */
  Census c = census();
  uint64_t sbytes = 0; const uint64_t sextra = static_trace(&sbytes);
  if (getenv("COV_ROOTS")) static_roots_report(out);
  uint64_t data = 0, pad = 0, unknown = 0;
  uint8_t *cls = calloc(g_romsize, 1);   /* 1 code ran, 2 static code, 3 data, 4 padding */
  for (uint32_t i = 0; i < g_romsize; i++) if (CODEB[i]) cls[i] = 1;
  for (uint32_t pc = 0; pc < (1u << 24); pc++) {
    const uint8_t m = STAT[pc] & ~COV[pc]; if (!m) continue;
    const int32_t off = rom_off(pc);
    for (int s = 0; s < 4; s++) if (m & (1 << s)) {
      const int l = ilen(g_rom[off], s);
      for (int k = 0; k < l; k++) { const int32_t o2 = rom_off(adv(pc, k)); if (o2 >= 0 && !cls[o2]) cls[o2] = 2; }
    }
  }
  for (uint32_t i = 0; i < g_romsize; i++) if (!cls[i] && ROMDATA[i]) cls[i] = 3;
  for (uint32_t i = 0; i < g_romsize; ) {
    uint32_t j = i; while (j < g_romsize && g_rom[j] == g_rom[i]) j++;
    if (j - i >= 32) for (uint32_t k = i; k < j; k++) if (!cls[k]) cls[k] = 4;
    i = j;
  }
  for (uint32_t i = 0; i < g_romsize; i++) { if (cls[i] == 3) data++; else if (cls[i] == 4) pad++; else if (!cls[i]) unknown++; }

  /* superset: train on the code clean runs ran (opcodes at starts) vs the
   * bytes clean runs read as data, so that what perturbed runs ran (data run
   * as code, it may be) does not move the model it is judged by */
  double pc_[256], pd_[256], nc = 256, nd2 = 256;
  for (int i = 0; i < 256; i++) pc_[i] = pd_[i] = 1;
  for (uint32_t pc = 0; pc < (1u << 24); pc++) if (CLEAN[pc] && rom_off(pc) >= 0) { pc_[g_rom[rom_off(pc)]]++; nc++; }
  for (uint32_t i = 0; i < g_romsize; i++) if (cls[i] == 3 && (ROMDATA[i] & 2)) { pd_[g_rom[i]]++; nd2++; }
  for (int i = 0; i < 256; i++) g_lr[i] = log((pc_[i] / nc) / (pd_[i] / nd2));
  double *sc = malloc(sizeof(double) * g_romsize);
  for (uint32_t i = 0; i < g_romsize; i++) { double b = -1e9; for (int s = 0; s < 4; s++) { double v = score_at(i, s); if (v > b) b = v; } sc[i] = b; }
  size_t nneg = 0, npos = 0; double *neg = malloc(sizeof(double) * g_romsize);
  for (uint32_t i = 0; i < g_romsize; i++) if (cls[i] == 3) neg[nneg++] = sc[i];
  qsort(neg, nneg, sizeof(double), cmp_dbl);
  const double thr = nneg ? neg[(size_t)(nneg * 0.99)] : 0;
  size_t tp = 0;
  for (uint32_t pc = 0; pc < (1u << 24); pc++) {
    if (!COV[pc]) continue; const int32_t off = rom_off(pc); if (off < 0) continue;
    npos++; if (sc[off] > thr) tp++;
  }
  {
    size_t n1 = 0, p1 = 0, n2 = 0, p2 = 0, n3 = 0, p3 = 0;
    for (uint32_t pc = 0; pc < (1u << 24); pc++) {
      const int32_t off = rom_off(pc); if (off < 0) continue;
      if (CLEAN[pc]) { n1++; if (sc[off] > thr) p1++; }
      else if (COV[pc]) { n2++; if (sc[off] > thr) p2++; }
      else if (STAT[pc]) { n3++; if (sc[off] > thr) p3++; }
    }
    fprintf(out, "  instruction starts passing, by tier: clean runs %.1f%% (%zu), perturbation only %.1f%% (%zu), static only %.1f%% (%zu); data bytes 1.0%% by construction\n",
            n1 ? 100.0 * p1 / n1 : 0, n1, n2 ? 100.0 * p2 / n2 : 0, n2, n3 ? 100.0 * p3 / n3 : 0, n3);
  }
  uint8_t *cand = calloc(g_romsize, 1); uint64_t cand_bytes = 0, cand_starts = 0;
  for (uint32_t i = 0; i < g_romsize; i++) {
    if (cls[i] || sc[i] <= thr) continue;
    cand_starts++;
    int bs = 0; double b = -1e9; for (int s = 0; s < 4; s++) { double v = score_at(i, s); if (v > b) { b = v; bs = s; } }
    uint32_t pc = off_addr(i); int s = bs;
    for (int k = 0; k < 12; k++) {
      const int32_t o = rom_off(pc); if (o < 0) break;
      const uint8_t op = g_rom[o]; const int l = ilen(op, s);
      for (int q = 0; q < l; q++) { const int32_t o2 = rom_off(adv(pc, q)); if (o2 >= 0 && !cls[o2]) cand[o2] = 1; }
      const char *m = kMn[op];
      if (!strcmp(m, "RTS") || !strcmp(m, "RTL") || !strcmp(m, "RTI") || op == 0x4C || op == 0x5C || op == 0x80) break;
      pc = adv(pc, l);
    }
  }
  for (uint32_t i = 0; i < g_romsize; i++) cand_bytes += cand[i];

  fprintf(out, "\nROM accounting (%u bytes):\n", g_romsize);
  fprintf(out, "  code that ran            %8llu  %6.2f%%\n", (unsigned long long)c.bytes_code, 100.0 * c.bytes_code / g_romsize);
  fprintf(out, "  code reached statically  %8llu  %6.2f%%   (%llu more instructions)\n", (unsigned long long)sbytes, 100.0 * sbytes / g_romsize, (unsigned long long)sextra);
  fprintf(out, "  data read by the game    %8llu  %6.2f%%\n", (unsigned long long)data, 100.0 * data / g_romsize);
  fprintf(out, "  padding (runs >= 32)     %8llu  %6.2f%%\n", (unsigned long long)pad, 100.0 * pad / g_romsize);
  fprintf(out, "  unknown                  %8llu  %6.2f%%\n", (unsigned long long)unknown, 100.0 * unknown / g_romsize);
  fprintf(out, "\nSuperset scoring (trained on the code clean runs ran vs the data they read):\n");
  fprintf(out, "  threshold at 1%% of data bytes passing: %.2f; ran instruction starts passing: %zu of %zu (%.1f%%)\n",
          thr, tp, npos, npos ? 100.0 * tp / npos : 0);
  fprintf(out, "  unknown bytes flagged as likely code: %llu (%.2f%% of ROM) from %llu candidate starts (unverified)\n",
          (unsigned long long)cand_bytes, 100.0 * cand_bytes / g_romsize, (unsigned long long)cand_starts);
  {
    Census cl = census_of(CLEAN); (void)cl;
    uint8_t *cb_clean = malloc(g_romsize); memcpy(cb_clean, CODEB, g_romsize);
    census_of(COV);
    uint64_t pert = 0, pert_data = 0, clean_b = 0, clean_data = 0;
    for (uint32_t i = 0; i < g_romsize; i++) {
      if (cb_clean[i]) { clean_b++; if (ROMDATA[i] & 2) clean_data++; }
      else if (CODEB[i]) { pert++; if (ROMDATA[i] & 2) pert_data++; }
    }
    fprintf(out, "\nContamination check: code bytes also read as data by clean runs: clean code %llu of %llu (%.2f%%), perturbation-only code %llu of %llu (%.2f%%)\n",
            (unsigned long long)clean_data, (unsigned long long)clean_b, clean_b ? 100.0 * clean_data / clean_b : 0,
            (unsigned long long)pert_data, (unsigned long long)pert, pert ? 100.0 * pert_data / pert : 0);
    uint64_t ent = 0, ins = 0;
    for (uint32_t pc = 0; pc < (1u << 24); pc++) if (COV[pc] && rom_off(pc) >= 0) { ins++; if (ENT[pc]) ent++; }
    fprintf(out, "Entries: %llu of %llu ROM instruction addresses were entered by a jump, branch, call, return or interrupt (%.1f%%)\n",
            (unsigned long long)ent, (unsigned long long)ins, ins ? 100.0 * ent / ins : 0);
    free(cb_clean);
  }
  fprintf(out, "\nPlain run alone: %llu code bytes, %llu instructions\n", (unsigned long long)cplain.bytes_code, (unsigned long long)cplain.insn_rom);
  spc_report(out, argv[2]);
  fclose(out);

  snprintf(path, sizeof path, "%s/classes.bin", argv[2]);
  FILE *cf = fopen(path, "wb"); fwrite(cls, 1, g_romsize, cf); fclose(cf);
  snprintf(path, sizeof path, "%s/cov.bin", argv[2]);
  cf = fopen(path, "wb"); fwrite(COV, 1, 1u << 24, cf); fclose(cf);
  /* for the recomper: entries (as cov.bin), facts, indirect jump targets */
  snprintf(path, sizeof path, "%s/ent.bin", argv[2]);
  cf = fopen(path, "wb"); fwrite(ENT, 1, 1u << 24, cf); fclose(cf);
  snprintf(path, sizeof path, "%s/facts.bin", argv[2]);   /* records: pc24 d db f smin smax hits (16 bytes) */
  cf = fopen(path, "wb");
  for (uint32_t a = 0; a < 1u << 24; a++) {
    if (!(FF[a] & F_SEEN)) continue;
    uint8_t rec[16];
    rec[0] = (uint8_t)a; rec[1] = (uint8_t)(a >> 8); rec[2] = (uint8_t)(a >> 16); rec[3] = FF[a];
    rec[4] = (uint8_t)FD[a]; rec[5] = (uint8_t)(FD[a] >> 8); rec[6] = FDB[a]; rec[7] = 0;
    rec[8] = (uint8_t)FSMIN[a]; rec[9] = (uint8_t)(FSMIN[a] >> 8); rec[10] = (uint8_t)FSMAX[a]; rec[11] = (uint8_t)(FSMAX[a] >> 8);
    rec[12] = (uint8_t)HIT[a]; rec[13] = (uint8_t)(HIT[a] >> 8); rec[14] = (uint8_t)(HIT[a] >> 16); rec[15] = (uint8_t)(HIT[a] >> 24);
    fwrite(rec, 1, sizeof rec, cf);
  }
  fclose(cf);
  snprintf(path, sizeof path, "%s/sites.txt", argv[2]);   /* site target opcode */
  cf = fopen(path, "w");
  for (int h = 0; h < SITE_CAP; h++) if (SH->site_key[h]) fprintf(cf, "%06x %06x %02x\n", SH->site[h].site, SH->site[h].target, SH->site[h].op);
  fclose(cf);
  return 0;
}
