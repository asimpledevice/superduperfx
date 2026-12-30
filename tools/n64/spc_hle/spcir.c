/* spcir: a sound driver's SPC700 code -> Tier 1's IR -> C (host tool;
 * docs/n64/SPC_LIFT_IR.md). The same job as spc2c.py's own generator, and
 * the same runtime (runner/src/snes/spc_hle.h), with passes between the
 * SPC700 code and the C:
 *
 *   SPO_CLASS  every access classed plain sound RAM or not (t1opt's
 *              OPT_MEM_CLASS with the SPC's address map)
 *   SPO_GVN    value numbering, folding, load reuse and store forwarding
 *              (t1opt's OPT_GVN)
 *   SPO_FLAGS  a register or flag is written back at an exit only if
 *              something after it can read it, routines included
 *   SPO_LAYOUT with the coverage explorer's record (spc_cov.bin): routines
 *              and regions in the order of how often they ran, what
 *              never ran marked cold and last
 * With none of them the C does what spc2c.py's does, an instruction at a
 * time. In every case: registers and flags are C locals inside a region
 * (a straight run of instructions) and are written back where it ends;
 * the SPC's cycles are added up to where time is looked at (an I/O
 * register, a call, a region's end).
 *
 *   spcir IMAGE.bin DESC.txt OUT.c [OPT [SPC_COV.bin]]
 *   spcir IMAGE.bin DESC.txt OUT.c pages
 * The second writes no driver, only g_spc_var_pages: a bit for each
 * 256-byte page the driver stores into at an address fixed in the
 * instruction, its variables (dsp_frontend.c parks no voice there), and
 * g_spc_vars, those addresses in order.
 * DESC.txt is written by spc2c.py --ir from a driver's description. The
 * output is made from a game's ROM and is never committed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "liftspc.h"
#include "t1opt.h"

enum { SPO_CLASS = 1, SPO_GVN = 2, SPO_FLAGS = 4, SPO_LAYOUT = 8, SPO_ALL = 15 };
/* Deliberate errors (never in a real build), beside liftspc's 1-3:
 * 11 a flag the next region reads is taken as not read (SPO_FLAGS),
 * 12 an I/O register is plain memory (SPO_CLASS),
 * 13 cycles are not brought up to date before an I/O access */
static int g_plant;

enum { NK = 0x20000, kAll = kSpcRegs };
static uint8_t mem[0x10000], cyc[256], stop[NK], live[0x10000], lines[256], code[0x10000], starts[0x10000], cstore[0x10000];
static uint8_t direct[32];
static bool g_only;   /* "int": the description and the tables alone, for the interpreter (spc_int.c) */
static uint8_t is_yield[0x10000], is_lost[0x10000], lostkey[NK], wanted[NK], reach[NK];
static char *hook[0x10000];
typedef struct { uint32_t pc, n, t[128]; } Table;
static Table tables[64]; static uint32_t ntables;
typedef struct { char name[32]; uint32_t pc; } Root;
static Root roots[8]; static uint32_t nroots;
static char g_name[64] = "driver";
static uint32_t g_lenient, g_poll, g_timers, g_timer, g_xfer_ptr, g_xfer_ctl, g_opt = 0;
static LiftRegion *reg[NK];
static uint32_t live_in[NK];
static uint32_t hits[0x10000];   /* times the explorer's runs ran the instruction at an address */
static bool g_hits;
static uint32_t *work; static uint32_t nwork;

static const Table *table_at(uint32_t pc) {
  for (uint32_t i = 0; i < ntables; i++) if (tables[i].pc == pc) return &tables[i];
  return NULL;
}
static bool terminal(uint32_t k) {
  const uint32_t pc = k & 0xffff;
  return is_yield[pc] || hook[pc] || is_lost[pc] || lostkey[k] || (g_lenient && pc < 0x200);
}
static bool is_root(uint32_t k) { for (uint32_t i = 0; i < nroots; i++) if (roots[i].pc == k) return true; return false; }
/* A root that starts at the main loop's wait (a polling loop's turn) is
 * converted from there; arriving there again ends the turn. */
static bool entry_ok(uint32_t k) {
  const uint32_t pc = k & 0xffff;
  return !terminal(k) || (is_root(k) && is_yield[pc] && !hook[pc] && !is_lost[pc] && !lostkey[k] && !(g_lenient && pc < 0x200));
}
static bool changed;
static void visit(uint32_t k) {
  if (terminal(k)) return;
  if (!stop[k]) { stop[k] = 1; changed = true; }
  if (!reach[k]) work[nwork++] = k;
}
/* the keys a region can go on to (not through a call's routine): fn for each */
static void successors(const LiftRegion *r, void (*fn)(uint32_t k, void *ctx), void *ctx, uint32_t *call) {
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    if ((o->op == LO_EXITIF || o->op == LO_END) && !(o->f & kSpcLost)) fn(o->k, ctx);
    if (o->op != LO_JUMP) continue;
    if (o->f & kLiftOpCall) { fn(o->k, ctx); if (call) *call = r->op[o->a].k; continue; }
    const Table *t = table_at(o->k & 0xffff);
    for (uint32_t j = 0; t && j < t->n; j++) fn(t->t[j] | (o->k & 0x10000), ctx);
  }
}
static void visit_fn(uint32_t k, void *ctx) { (void)ctx; visit(k); }

static void lift_all(void) {
  static uint8_t new_wanted[NK];
  SpcLiftSrc src = { mem, cyc, stop, live, lines, g_lenient != 0, 100, code, starts, cstore };
  for (uint32_t round = 0;; round++) {
    if (round > 200) { fprintf(stderr, "spcir: the driver's shape does not settle\n"); exit(1); }
    changed = false;
    memset(code, 0, sizeof code); memset(starts, 0, sizeof starts); memset(cstore, 0, sizeof cstore);
    memset(reach, 0, sizeof reach); memset(new_wanted, 0, sizeof new_wanted);
    nwork = 0;
    for (uint32_t i = 0; i < nroots; i++) {
      visit(roots[i].pc);
      if (terminal(roots[i].pc) && entry_ok(roots[i].pc)) { stop[roots[i].pc] = 1; work[nwork++] = roots[i].pc; }
    }
    while (nwork) {
      const uint32_t k = work[--nwork];
      if (reach[k]) continue;
      reach[k] = 1;
      if (!reg[k]) reg[k] = malloc(sizeof(LiftRegion));
      liftspc_region(reg[k], k, &src);
      uint32_t call = ~0u;
      successors(reg[k], visit_fn, NULL, &call);
      if (call != ~0u) { new_wanted[call] = 1; visit(call); }
    }
    if (memcmp(wanted, new_wanted, sizeof wanted)) { memcpy(wanted, new_wanted, sizeof wanted); changed = true; }
    /* operands the driver's own code stores into are read from sound RAM */
    for (uint32_t a = 0; a < 0x10000; a++)
      if (cstore[a] && code[a] && !starts[a] && !live[a]) { live[a] = 1; changed = true; }
    uint8_t nl[256] = {0};
    for (uint32_t a = 0; a < 0x10000; a++) if (code[a] && !live[a]) nl[a >> 8] |= (uint8_t)(1u << ((a >> 5) & 7));
    if (memcmp(nl, lines, sizeof nl)) { memcpy(lines, nl, sizeof nl); changed = true; }
    if (changed) continue;
    /* A RET under another P than its routine was called with: left to the
     * SPC700 (the C's P is fixed for each instruction). */
    for (uint32_t e = 0; e < NK; e++) {
      if (!(reach[e] && (wanted[e] || is_root(e)))) continue;
      static uint8_t seen[NK];
      memset(seen, 0, sizeof seen);
      nwork = 0; work[nwork++] = e;
      while (nwork) {
        const uint32_t k = work[--nwork];
        if (seen[k] || (terminal(k) && !(k == e && entry_ok(e))) || (k != e && wanted[k]) || !reg[k]) continue;
        seen[k] = 1;
        const LiftRegion *r = reg[k];
        for (uint32_t i = 0; i < r->n; i++) {
          const LiftOp *o = &r->op[i];
          if ((o->op == LO_EXITIF || o->op == LO_END) && !(o->f & kSpcLost)) work[nwork++] = o->k;
          if (o->op != LO_JUMP) continue;
          if (o->f & kLiftOpCall) { work[nwork++] = o->k; continue; }
          const Table *t = table_at(o->k & 0xffff);
          for (uint32_t j = 0; t && j < t->n; j++) work[nwork++] = t->t[j] | (o->k & 0x10000);
          if ((o->f & kLiftOpRet) && !t && (o->k >> 16) != (e >> 16) && !lostkey[o->k]) {
            if (!g_lenient) { fprintf(stderr, "spcir: RET at %04x under another P than its routine %04x\n", o->k & 0xffff, e & 0xffff); exit(1); }
            lostkey[o->k] = 1; stop[o->k] = 1; changed = true;
          }
        }
      }
    }
    if (!changed) return;
  }
}

/* ------------------------------------------------------------------ passes */
static int map_cls(void *ctx, uint32_t lo, uint32_t hi) {
  (void)ctx;
  if (hi > 0xffff || hi >= 0xffc0) return T1F_IO;                 /* (the boot ROM while it is mapped) */
  if (lo <= 0xff && hi >= 0xf0 && g_plant != 12) return T1F_IO;   /* the I/O registers */
  return kLiftOpWram;
}
static uint8_t map_rom(void *ctx, uint32_t a) { (void)ctx; (void)a; return 0; }
static const uint32_t k_in_hi[16] = { 0xff, 0xff, 0xff, 0xff, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 1, 0 };
static const T1Map k_map = { map_cls, map_rom, NULL, true, k_in_hi };

static bool has_effect(const LiftOp *o) {   /* a load that is not plain memory may be an I/O register's */
  return o->op == LO_LD8 && !(o->f & kLiftOpWram);
}
/* The registers an exit to k needs written back. */
static uint32_t exit_mask(uint32_t k, bool lost) {
  if (!(g_opt & SPO_FLAGS) || lost || terminal(k) || !reach[k]) return kAll;
  return live_in[k];
}
/* Marks the values a region needs (used[]); returns the registers it reads
 * as they are at its entry. */
static uint32_t mark(const LiftRegion *r, uint8_t *used) {
  /* What each register's variable holds at every exit (as the emitter
   * has it): a register whose value there is what the variable holds is
   * not written, and needs nothing of the region. */
  static uint16_t held[kLiftMaxSnaps][LR_COUNT];
  uint16_t hm[LR_COUNT];
  uint32_t in = 0;
  for (int k = 0; k < LR_COUNT; k++) hm[k] = (uint16_t)(1 + k);
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    if (o->op == LO_IN && o->k < LR_COUNT) hm[o->k] = (uint16_t)i;
    if (o->op == LO_END || o->op == LO_EXITIF || o->op == LO_JUMP || (o->op == LO_SYNC && o->f)) memcpy(held[o->c], hm, sizeof hm);
    if (o->op == LO_SYNC && o->f) {
      hm[SR_A] = r->snap[o->c].r[SR_A]; hm[SR_Y] = r->snap[o->c].r[SR_Y];
      if (o->f == kSpcDiv) hm[SR_X] = r->snap[o->c].r[SR_X];
    }
  }
  memset(used, 0, r->n);
#define USE(v) (used[v] = 1)
  for (uint32_t i = r->n; i-- > 0;) {
    const LiftOp *o = &r->op[i];
    uint32_t m = 0;
    switch (o->op) {
      case LO_END: m = exit_mask(o->k, o->f & kSpcLost); break;
      case LO_EXITIF: m = exit_mask(o->k, o->f & kSpcLost); USE(o->a); break;
      case LO_JUMP:
        USE(o->a);
        m = o->f & kLiftOpCall ? exit_mask(r->op[o->a].k, false) : kAll;
        break;
      case LO_SYNC:
        if (o->f) m = 1u << SR_A | 1u << SR_Y | (o->f == kSpcDiv ? 1u << SR_X : 0);
        break;
      case LO_ST8: USE(o->a); USE(o->b); break;
      case LO_LD8: if (used[i] || has_effect(o)) { used[i] = 1; USE(o->a); } break;
      case LO_SHL: case LO_SHR: case LO_EQ0: case LO_NE0: if (used[i]) USE(o->a); break;
      case LO_SEL: if (used[i]) { USE(o->a); USE(o->b); USE(o->c); } break;
      case LO_ADD: case LO_SUB: case LO_AND: case LO_OR: case LO_XOR: case LO_GEU: if (used[i]) { USE(o->a); USE(o->b); } break;
      default: break;
    }
    if (m) for (int k = 0; k < LR_COUNT; k++) {
      if (!(m >> k & 1)) continue;
      const uint16_t v = r->snap[o->c].r[k];
      if (v != held[o->c][k]) USE(v);
      else if (v == 1 + k) in |= 1u << k;   /* as it came in, and needed after */
    }
  }
#undef USE
  for (int k = 0; k < LR_COUNT; k++) if ((kSpcRegs >> k & 1) && used[1 + k]) in |= 1u << k;
  return in;
}
static void flag_liveness(void) {
  static uint8_t used[kLiftMaxOps];
  for (bool again = true; again;) {
    again = false;
    for (uint32_t k = 0; k < NK; k++) {
      if (!reach[k]) continue;
      uint32_t in = mark(reg[k], used) | live_in[k];
      if (g_plant == 11) in &= ~(1u << SR_Z);
      if (in != live_in[k]) { live_in[k] = in; again = true; }
    }
  }
}

/* ---------------------------------------------------------------- emitting */
static FILE *F;
static const LiftRegion *ER;
static uint16_t home[LR_COUNT];   /* the value each register's variable holds */
static uint32_t pend;             /* cycles not yet added */
static uint32_t e_entry; static bool e_root;
static struct { uint32_t regions, insns, ops, writes; } g_st;

static const char *nm(uint32_t k, char *b) { sprintf(b, "%04x%s", k & 0xffff, k >> 16 ? "p" : ""); return b; }
static const char *V(uint16_t v, char *b) {
  if (ER->op[v].op == LO_CONST) sprintf(b, "%uu", ER->op[v].k); else sprintf(b, "v%u", v);
  return b;
}
static void writeback(uint16_t snap, uint32_t mask, bool keep) {
  static const char *fmt[LR_COUNT] = { [SR_A] = "A = (uint8_t)%s; ", [SR_X] = "X = (uint8_t)%s; ", [SR_Y] = "Y = (uint8_t)%s; ",
    [SR_SP] = "SP = (uint8_t)%s; ", [SR_N] = "fN = (uint8_t)(%s << 7); ", [SR_V] = "fV = (uint8_t)%s; ",
    [SR_Z] = "fZ = !%s; ", [SR_C] = "fC = (uint8_t)%s; " };
  char b[16];
  for (int k = 0; k < LR_COUNT; k++) {
    const uint16_t v = ER->snap[snap].r[k];
    if (!(mask >> k & 1) || !fmt[k] || v == home[k]) continue;
    fprintf(F, fmt[k], V(v, b));
    g_st.writes++;
    if (keep) home[k] = v;
  }
}
static void cycles(uint32_t n) { if (n) fprintf(F, "HLE_CYC(%u); ", n); }
/* control goes to key t (the registers are written back, the cycles added) */
static void transfer(uint32_t t, bool lost) {
  char b[8];
  const uint32_t pc = t & 0xffff;
  if (lost) fprintf(F, "HLE_LOST(0x%05x);", t);
  else if (is_yield[pc]) fprintf(F, e_root ? "HLE_PUT(); return;" : "HLE_YIELD();");
  else if (hook[pc]) fprintf(F, "%s", hook[pc]);
  else if (terminal(t) || !reach[t]) fprintf(F, "HLE_LOST(0x%05x);", t);
  else if (wanted[t] && t != e_entry) fprintf(F, "HLE_PUT(); f_%s(); return;", nm(t, b));
  else fprintf(F, "goto L_%s;", nm(t, b));
}
static void emit_region(uint32_t key) {
  static uint8_t used[kLiftMaxOps];
  const LiftRegion *r = ER = reg[key];
  char b[8], x[16], y[16], z[16];
  mark(r, used);
  for (int k = 0; k < LR_COUNT; k++) home[k] = (uint16_t)(1 + k);
  pend = 0;
  g_st.regions++; g_st.insns += r->ninsn;
  fprintf(F, "  L_%s: %s{\n", nm(key, b), g_hits && (g_opt & SPO_LAYOUT) && !hits[key & 0xffff] ? "__attribute__((cold)); " : "");
  for (uint32_t i = 0; i < r->n; i++) {
    const LiftOp *o = &r->op[i];
    static const char *bin[] = { [LO_ADD] = "+", [LO_SUB] = "-", [LO_AND] = "&", [LO_OR] = "|", [LO_XOR] = "^", [LO_GEU] = ">=" };
    static const char *in[16] = { [SR_A] = "A", [SR_X] = "X", [SR_Y] = "Y", [SR_SP] = "SP", [SR_N] = "(uint32_t)(fN >> 7)",
      [SR_V] = "(fV != 0)", [SR_Z] = "(fZ == 0)", [SR_C] = "fC", [SR_DIRTY] = "g_spc_hle_dirty" };
    const bool kadr = r->op[o->a].op == LO_CONST;
    const uint32_t adr = r->op[o->a].k;
    switch (o->op) {
      case LO_IN:
        if (o->k < LR_COUNT) home[o->k] = (uint16_t)i;
        if (used[i]) fprintf(F, "    const uint32_t v%u = %s;\n", i, in[o->k & 15]);
        break;
      case LO_ADD: case LO_SUB: case LO_AND: case LO_OR: case LO_XOR: case LO_GEU:
        if (used[i]) fprintf(F, "    const uint32_t v%u = %s %s %s;\n", i, V(o->a, x), bin[o->op], V(o->b, y));
        break;
      case LO_SHL: case LO_SHR:
        if (used[i]) fprintf(F, "    const uint32_t v%u = %s %s %u;\n", i, V(o->a, x), o->op == LO_SHL ? "<<" : ">>", o->k);
        break;
      case LO_EQ0: case LO_NE0:
        if (used[i]) fprintf(F, "    const uint32_t v%u = %s %s 0;\n", i, V(o->a, x), o->op == LO_EQ0 ? "==" : "!=");
        break;
      case LO_SEL:
        if (used[i]) fprintf(F, "    const uint32_t v%u = %s ? %s : %s;\n", i, V(o->c, z), V(o->a, x), V(o->b, y));
        break;
      case LO_LD8:
        if (!used[i]) break;
        fprintf(F, "    ");
        if (o->f & kSpcRaw) {
          if (kadr) direct[adr >> 11] |= (uint8_t)(1u << ((adr >> 8) & 7));
          fprintf(F, "const uint32_t v%u = RAM[%s];\n", i, V(o->a, x)); break;
        }
        if (!(o->f & kLiftOpWram) && g_plant != 13) { cycles(pend); pend = 0; }
        if (kadr && adr >= 0xf0 && adr <= 0xff) fprintf(F, "const uint32_t v%u = IOR(0x%02x);\n", i, adr);
        else if (o->f & kLiftOpWram) fprintf(F, "const uint32_t v%u = apu_spcReadRam(g_spc_hle_apu, (uint16_t)%s);\n", i, V(o->a, x));
        else fprintf(F, "const uint32_t v%u = RD(%s);\n", i, V(o->a, x));
        break;
      case LO_ST8:
        fprintf(F, "    ");
        /* (A plain store: the clock up to it, and the pass stops there if
         * the catch-up has ended, HLE_ST; the SPC700 makes it in the next.
         * Planted error 14: no HLE_ST.) */
        if (o->f & (kSpcRaw | kLiftOpWram)) { cycles(pend); pend = 0; const bool var = !(o->f & kSpcRaw) && (o->f & kSpcNoCode) && kadr && cstore[adr];
          if (g_plant != 14) fprintf(F, "%s(); ", o->f & kSpcRaw ? "HLE_STP" : var ? "HLE_STV" : "HLE_ST"); }   /* (a push; a variable, WMV; any other) */
        if (o->f & kSpcRaw) { fprintf(F, "RAM[%s] = (uint8_t)%s;\n", V(o->a, x), V(o->b, y)); break; }
        if (!(o->f & kLiftOpWram) && g_plant != 13) { cycles(pend); pend = 0; }
        /* (kSpcDummy: the SPC700 reads an I/O register before it writes it;
         * planted error 15: not) */
        { const bool dum = (o->f & kSpcDummy) && g_plant != 15;
          if (kadr && adr >= 0xf0 && adr <= 0xff) {
            if (dum) fprintf(F, "IORD(0x%02x); ", adr);
            fprintf(F, "IOW(0x%02x, %s);\n", adr, V(o->b, y));
          }
          else fprintf(F, "%s(%s, %s);\n", !(o->f & kLiftOpWram) ? (dum ? "WRD" : "WR") : o->f & kSpcNoCode ? (kadr && cstore[adr] ? "WMV" : "WMF") : "WM", V(o->a, x), V(o->b, y)); }
        break;
      case LO_CYC: pend += r->op[o->a].k; break;
      case LO_SYNC:
        if (!o->f) break;
        fprintf(F, "    ");
        writeback(o->c, 1u << SR_A | 1u << SR_Y | (o->f == kSpcDiv ? 1u << SR_X : 0), true);
        fprintf(F, "%s\n", o->f == kSpcMul ? "hle_mul();" : "hle_div();");
        break;
      case LO_EXITIF:
        fprintf(F, "    if (%s%s%s) { ", o->f & kSpcLost ? "__builtin_expect(" : "", V(o->a, x), o->f & kSpcLost ? ", 0)" : "");
        writeback(o->c, exit_mask(o->k, o->f & kSpcLost), false);
        cycles(pend + o->b);
        transfer(o->k, o->f & kSpcLost);
        fprintf(F, " }\n");
        break;
      case LO_END:
        fprintf(F, "    ");
        writeback(o->c, exit_mask(o->k, o->f & kSpcLost), false);
        cycles(pend);
        transfer(o->k, o->f & kSpcLost);
        fprintf(F, "\n");
        break;
      case LO_JUMP: {
        const Table *t = table_at(o->k & 0xffff);
        fprintf(F, "    ");
        if (o->f & kLiftOpCall) {
          const uint32_t tgt = r->op[o->a].k;
          writeback(o->c, exit_mask(tgt, false), false);
          cycles(pend);
          /* (the countdown to the callee and back; planted error 27: not
           * back, so the callee's cycles are lost) */
          fprintf(F, "HLE_PUT(); f_%s(); %sif (__builtin_expect(g_spc_hle_ret != 0x%04x, 0)) HLE_LOST(g_spc_hle_ret);\n    ",
                  nm(tgt, b), g_plant == 27 ? "" : "HLE_GET(); ", o->k & 0xffff);
          transfer(o->k, false);
          fprintf(F, "\n");
          break;
        }
        writeback(o->c, kAll, false);
        if (!t) {
          cycles(pend);
          if (o->f & kLiftOpRet) fprintf(F, "g_spc_hle_ret = (uint16_t)%s; HLE_PUT(); return;\n", V(o->a, x));
          else fprintf(F, "HLE_LOST(0x%05x);\n", o->k);
          break;
        }
        /* a jump through a described table (JMP [!a+X], or a RET of a pushed entry) */
        if (o->f & kLiftOpRet) { cycles(pend); pend = 0; }
        fprintf(F, "switch (%s) {\n", V(o->a, x));
        for (uint32_t j = 0; j < t->n; j++) {
          fprintf(F, "      case 0x%04x: ", t->t[j]);
          cycles(pend + (o->f & kLiftOpRet ? 0 : o->b));
          transfer(t->t[j] | (o->k & 0x10000), false);
          fprintf(F, "\n");
        }
        fprintf(F, "      default: ");
        cycles(pend);
        if (o->f & kLiftOpRet) fprintf(F, "HLE_LOST(%s | 0x%05x);\n    }\n", V(o->a, x), o->k & 0x10000);
        else fprintf(F, "HLE_LOST(0x%05x);\n    }\n", o->k);
        break;
      }
      default: break;
    }
    if (used[i]) g_st.ops++;
  }
  fprintf(F, "  }\n");
}
static void emit_routine(uint32_t e) {
  static uint8_t seen[NK];
  char b[8];
  e_entry = e; e_root = is_root(e);
  fprintf(F, "%sstatic void f_%s(void) {\n", g_hits && (g_opt & SPO_LAYOUT) && !hits[e & 0xffff] ? "__attribute__((cold)) " : "", nm(e, b));
  fprintf(F, "  HLE_ENTER();\n");
  if (!entry_ok(e) || !reach[e]) {   /* a call of something left to the SPC700 */
    fprintf(F, "  "); transfer(e, false); fprintf(F, "\n}\n");
    return;
  }
  memset(seen, 0, sizeof seen);
  nwork = 0; work[nwork++] = e;
  while (nwork) {
    const uint32_t k = work[--nwork];
    if (seen[k] || (terminal(k) && k != e) || (k != e && wanted[k]) || !reach[k]) continue;
    seen[k] = 1;
    const LiftRegion *r = reg[k];
    for (uint32_t i = 0; i < r->n; i++) {
      const LiftOp *o = &r->op[i];
      if ((o->op == LO_EXITIF || o->op == LO_END) && !(o->f & kSpcLost)) work[nwork++] = o->k;
      if (o->op != LO_JUMP) continue;
      if (o->f & kLiftOpCall) { work[nwork++] = o->k; continue; }
      const Table *t = table_at(o->k & 0xffff);
      for (uint32_t j = 0; t && j < t->n; j++) work[nwork++] = t->t[j] | (o->k & 0x10000);
    }
  }
  emit_region(e);
  if (g_hits && (g_opt & SPO_LAYOUT)) {
    /* the regions that ran, most often first; then the others */
    for (;;) {
      uint32_t best = ~0u;
      for (uint32_t k = 0; k < NK; k++)
        if (seen[k] == 1 && k != e && hits[k & 0xffff] && (best == ~0u || hits[k & 0xffff] > hits[best & 0xffff])) best = k;
      if (best == ~0u) break;
      seen[best] = 2;
      emit_region(best);
    }
  }
  for (uint32_t k = 0; k < NK; k++) if (seen[k] == 1 && k != e) emit_region(k);
  fprintf(F, "}\n");
}

static void read_desc(const char *path) {
  FILE *f = fopen(path, "r");
  if (!f) { perror(path); exit(1); }
  static char line[1 << 16];
  while (fgets(line, sizeof line, f)) {
    char w[32]; int n = 0; unsigned a, b2;
    line[strcspn(line, "\n")] = 0;
    if (sscanf(line, "%31s%n", w, &n) != 1) continue;
    const char *rest = line + n;
    if (!strcmp(w, "name")) sscanf(rest, "%63s", g_name);
    else if (!strcmp(w, "lenient")) sscanf(rest, "%u", &g_lenient);
    else if (!strcmp(w, "poll")) sscanf(rest, "%u %u", &g_poll, &g_timers);
    else if (!strcmp(w, "timer")) sscanf(rest, "%u", &g_timer);
    else if (!strcmp(w, "xfer")) sscanf(rest, "%x %x", &g_xfer_ptr, &g_xfer_ctl);
    else if (!strcmp(w, "root") && nroots < 8) { sscanf(rest, "%31s %x", roots[nroots].name, &roots[nroots].pc); nroots++; }
    else if (!strcmp(w, "yield") && sscanf(rest, "%x", &a) == 1) is_yield[a & 0xffff] = 1;
    else if (!strcmp(w, "lost") && sscanf(rest, "%x", &a) == 1) is_lost[a & 0xffff] = 1;
    else if (!strcmp(w, "hook") && sscanf(rest, "%x%n", &a, &n) == 1) hook[a & 0xffff] = strdup(rest + n + 1);
    else if (!strcmp(w, "table") && ntables < 64 && sscanf(rest, "%x%n", &a, &n) == 1) {
      Table *t = &tables[ntables++];
      t->pc = a;
      for (rest += n; t->n < 128 && sscanf(rest, "%x%n", &b2, &n) == 1; rest += n) t->t[t->n++] = b2;
    } else if (!strcmp(w, "cycles")) {
      for (int i = 0; i < 256 && sscanf(rest, "%u%n", &a, &n) == 1; rest += n, i++) cyc[i] = (uint8_t)a;
    }
  }
  fclose(f);
}
static uint32_t root_pc(const char *name) {
  for (uint32_t i = 0; i < nroots; i++) if (!strcmp(roots[i].name, name)) return roots[i].pc;
  return ~0u;
}

/* The pages the C reads or writes in RAM[] itself, not through the runtime:
 * at a fixed address, and the stack (page 1). The runtime keeps the driver
 * on the SPC700 while the S-DSP owes them a byte (spc_hle.inc,
 * spc_hle_echo_near). */
static void write_direct(void) {
  direct[0] |= g_only ? 3 : 2;   /* (the interpreter reads the direct page so) */
  for (uint32_t a = 0; a < 0x10000; a++) if (cstore[a]) direct[a >> 11] |= (uint8_t)(1u << ((a >> 8) & 7));
  fprintf(F, "const uint8_t g_spc_hle_pages[32] = { ");
  for (int i = 0; i < 32; i++) fprintf(F, "0x%02x, ", direct[i]);
  fprintf(F, "};\n");
}
static int write_pages(const char *path) {
  uint8_t pages[32] = {0};
  uint32_t n = 0;
  for (uint32_t a = 0; a < 0x10000; a++) if (cstore[a]) pages[a >> 11] |= (uint8_t)(1u << ((a >> 8) & 7));
  F = fopen(path, "w");
  if (!F) { perror(path); return 1; }
  fprintf(F, "/* Generated by tools/n64/spc_hle/spcir from a game's sound driver. Not committed. */\n"
             "#include <stdint.h>\nconst uint8_t g_spc_var_pages[32] = { ");
  for (int i = 0; i < 32; i++) { fprintf(F, "0x%02x, ", pages[i]); n += (uint32_t)__builtin_popcount(pages[i]); }
  fprintf(F, "};\nconst uint16_t g_spc_vars[] = {");
  uint32_t vars = 0;
  for (uint32_t a = 0; a < 0x10000; a++) if (cstore[a]) fprintf(F, "%s0x%04x,", vars++ % 12 ? " " : "\n  ", a);
  if (!vars) fprintf(F, " 0 ");
  fprintf(F, "\n};\nconst uint32_t g_spc_vars_n = %u;\n", vars);
  fclose(F);
  fprintf(stderr, "%s: %u pages hold variables:", g_name, n);
  for (int p = 0; p < 256; p++) if (pages[p >> 3] >> (p & 7) & 1) fprintf(stderr, " %02x", p);
  fprintf(stderr, "\n");
  return 0;
}
int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "usage: spcir IMAGE.bin DESC.txt OUT.c [OPT]\n"); return 2; }
  FILE *f = fopen(argv[1], "rb");
  if (!f || fread(mem, 1, sizeof mem, f) != sizeof mem) { fprintf(stderr, "spcir: %s: not a 64 KB image\n", argv[1]); return 1; }
  fclose(f);
  read_desc(argv[2]);
  g_opt = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 0) : SPO_ALL;
  if (getenv("SPCIR_PLANT")) g_plant = atoi(getenv("SPCIR_PLANT"));
  if (argc > 5 && (f = fopen(argv[5], "rb"))) {
    /* spc_cov.bin: 16 bytes an instruction, its address first and its run count at byte 8 */
    uint8_t rec[16];
    while (fread(rec, 1, 16, f) == 16)
      hits[rec[0] | rec[1] << 8] += (uint32_t)rec[8] | (uint32_t)rec[9] << 8 | (uint32_t)rec[10] << 16 | (uint32_t)rec[11] << 24;
    fclose(f);
    g_hits = true;
  }
  if (g_plant >= 1 && g_plant <= 3) g_liftspc_plant = g_plant;
  work = malloc(sizeof(uint32_t) * (1u << 22));
  memset(lines, 0xff, sizeof lines);   /* (until the code is known: every line may hold some) */
  lift_all();
  if (argc > 4 && !strcmp(argv[4], "pages")) return write_pages(argv[3]);

  g_only = argc > 4 && !strcmp(argv[4], "int");
  T1OptStats st = {0};
  const uint32_t topt = (g_opt & SPO_CLASS ? OPT_MEM_CLASS : 0) | (g_opt & SPO_GVN ? OPT_GVN : 0);
  uint32_t ops_in = 0;
  for (uint32_t k = 0; k < NK; k++) {
    if (!reach[k]) continue;
    ops_in += reg[k]->n;
    if (topt) t1o_region(reg[k], topt, NULL, &k_map, &st);
  }
  if (g_opt & SPO_FLAGS) flag_liveness();

  F = fopen(argv[3], "w");
  if (!F) { perror(argv[3]); return 1; }
  fprintf(F, "/* Generated by tools/n64/spc_hle/spcir from a game's sound driver. Not committed. */\n");
  if (g_poll) fprintf(F, "#define SPC_HLE_POLL 1\n");
  fprintf(F, "#define SPC_HLE_GENERATED 1\n#include \"snes/spc_hle.h\"\n");
  /* the bytes the C was made from: checked against sound RAM before it is used */
  uint32_t h = 2166136261u, ncode = 0, nlive = 0, nfn = 0;
  fprintf(F, "static const uint16_t s_code_runs[][2] = { ");
  for (uint32_t a = 0; a < 0x10000; a++) {
    nlive += live[a] && code[a];
    if (!code[a] || live[a]) continue;
    if (a < 0x200) { fprintf(stderr, "spcir: driver code below $0200 is not handled\n"); return 1; }
    uint32_t e = a;
    while (e < 0x10000 && code[e] && !live[e]) { h = (h ^ mem[e]) * 16777619u; e++; ncode++; }
    fprintf(F, "{0x%04x, 0x%04x}, ", a, e);
    a = e;
  }
  fprintf(F, "};\n#define CODE_HASH 0x%08xu\nstatic const uint8_t s_code_lines[256] = { ", h);
  for (int i = 0; i < 256; i++) fprintf(F, "%u, ", lines[i]);
  fprintf(F, "};\n");
  char b[8];
  if (g_only) {
    fprintf(F, "void spci_iter_at(uint32_t pc);\n");
    for (uint32_t k = 0; k < NK; k++) if (is_root(k)) fprintf(F, "static void f_%s(void) { spci_iter_at(0x%04x); }\n", nm(k, b), k & 0xffff);
  } else
  for (uint32_t k = 0; k < NK; k++) if (wanted[k] || is_root(k)) { fprintf(F, "static void f_%s(void);\n", nm(k, b)); nfn++; }
  if (g_only) ;
  else if (g_hits && (g_opt & SPO_LAYOUT)) {
    /* the routines that ran, most often first; then the others */
    static uint8_t done[NK];
    for (;;) {
      uint32_t best = ~0u;
      for (uint32_t k = 0; k < NK; k++)
        if ((wanted[k] || is_root(k)) && !done[k] && (best == ~0u || hits[k & 0xffff] > hits[best & 0xffff])) best = k;
      if (best == ~0u) break;
      done[best] = 1;
      emit_routine(best);
    }
  } else
    for (uint32_t k = 0; k < NK; k++) if (wanted[k] || is_root(k)) emit_routine(k);
  fprintf(F, "static const uint16_t (*code_runs(unsigned *n, uint32_t *hash))[2] { *n = sizeof s_code_runs / sizeof s_code_runs[0]; "
             "*hash = CODE_HASH; return s_code_runs; }\n");
  write_direct();
  uint32_t wait = 0xffff;
  for (uint32_t a = 0x10000; a-- > 0;) if (is_yield[a]) wait = a;
  static const char *rn[4] = { "boot", "iter", "after_transfer", "iter_rest" };
  fprintf(F, "const SpcHleDriver %s = { \"%s\", ", g_name, g_name);
  for (int i = 0; i < 4; i++) { if (root_pc(rn[i]) == ~0u) fprintf(F, "0, "); else fprintf(F, "f_%s, ", nm(root_pc(rn[i]), b)); }
  fprintf(F, "code_runs, s_code_lines, 0x%04x, 0x%04x, 0x%04x, 0x%04x, %u, 0x%02x, 0x%02x, %u, %u };\n",
          root_pc("boot") == ~0u ? 0 : root_pc("boot") & 0xffff, wait, root_pc("after_transfer") == ~0u ? 0 : root_pc("after_transfer") & 0xffff,
          root_pc("iter_rest") == ~0u ? 0 : root_pc("iter_rest") & 0xffff, g_timer, g_xfer_ptr, g_xfer_ctl, g_poll ? 1 : 0, g_timers);
  fclose(F);
  fprintf(stderr, "%s: %u routines, %u regions (%u instructions) from %u bytes of code, %u operand bytes the driver changes; "
          "opt %u: %u operations lifted, %u written (%u register writes); %u folded, %u dropped, %u loads reused, %u stores forwarded\n",
          g_name, nfn, g_st.regions, g_st.insns, ncode, nlive, g_opt, ops_in, g_st.ops, g_st.writes,
          st.folded, st.nops, st.loads_reused, st.stores_forwarded);
  return 0;
}
