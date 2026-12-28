/* The compact interpreter (SNESRECOMP_COMPACT=1, n64 COMPACT=1;
 * docs/n64/CODE_SIZE.md, structure B): 65816 code as lists of 8-byte
 * entries, run by handlers that stay in the instruction cache. A whole-game
 * form: it stands where translated code and Tier 1 stand, and neither is
 * called.
 *
 * A list is made the first time its first instruction is reached. An entry
 * is the handler, the instruction's clocks and its operand, with whatever is
 * known then worked out: length, widths, the data bank (and D when it is 0)
 * are part of a list's key, so a fixed address in WRAM or ROM is a host
 * pointer. Handlers exist for the plain cases only. Anything else -- a
 * hardware register, an address that turns out not to be plain, a rare
 * instruction -- is one step of the reference interpreter (c8_step), whole,
 * with nothing of the instruction done before: such a case can be slow, not
 * different.
 *
 * Exactness is translated code's (jit816.inc), with Tier 1's rules at a
 * transfer (t1_bind.inc): it leaves after the instruction that uses up the
 * time before the event; a transfer that is not forward asks the lean loop's
 * progress rule; a return past the run's limit is not made; the last pc is
 * left as they leave it.
 *
 * Compiled also on the host (tools/n64/compact/cp_test.c), which gives the
 * C8_* names below its own meanings. */
#ifndef C8_HOST
#define C8_RAM g_ram
#define C8_PAGE(a) (g_cpu_fast_read_page[(a) >> kCpuFastMapPageShift])
#define C8_SPEED(a) cpu_region_speed_inline(a)
#define C8_FAST() g_memsel
#define C8_K(p) ((uint32_t)(uintptr_t)(p))
#define C8_P(k) ((uint8_t *)(uintptr_t)(k))
#define C8_OK(p) ((uint32_t)(uintptr_t)(p))
#define C8_OP(k) ((C8Op *)(uintptr_t)(k))
#define C8_EPOCH(n) (g_interp_bridge_write_epoch += (n))
#define C8_BACK(t, a, x, y) c8_back(t, a, x, y)
#define C8_RET_LIMIT s_jit_ret_limit
#define C8_SET_NZ(v) c8_set_nz(v)
#define C8_STEP_PC() s_jit_in->pc
#define C8_FN __attribute__((section(".text.compact")))
#define C8_STEP_FN __attribute__((section(".text.compact.step")))   /* (beside the handlers) */
#define C8_BSS
#define C8_HIT(h) ((void)0)
static int64_t s_c8_left;
#endif

/* A hardware register's access made without the reference interpreter's step:
 * c8_step's bookkeeping round the access itself. fetch: the instruction's
 * clocks before it. k: the entry's operand (C8_REG_*). */
enum { C8_REG_WR = 1u << 31, C8_REG_WORD = 1 << 30, C8_REG_LONG = 1 << 29, C8_REG_OP = 26 };   /* bits 26-28: what it moves, from here; 0: a step */
enum { C8_R_NONE, C8_R_A, C8_R_X, C8_R_Y, C8_R_Z };

/* The handlers: assembly (compact816_core.S, with the c8h_* functions below)
 * or, on the host, C (c8_core). */
#ifndef C8_ASM
#define C8_ASM 1
#endif
#if C8_ASM
#define C8_SHARED
#else
#define C8_SHARED static
#endif
#ifndef C8_HOST
typedef uint16_t C8H;   /* a handler: its offset (the host's code is larger than 16 bits hold) */
#endif
typedef struct { C8H h; uint16_t clk; uint32_t k; } C8Op;
/* clk: time is charged a run at a time. A run is the entries from where
 * control comes in to the next transfer, or to the entry before one that
 * needs the clock (a single step). clk is the most this entry and the rest of
 * its run can take; an instruction that takes less gives the rest back.
 * Coming in charges the run's clk: if time is left then, it is left after
 * each of the run's instructions, and none has to ask. If not, the run goes
 * by a copy (c8_slow) with a check between its instructions. A form that
 * turns out not to be plain takes its clk back before it single-steps. */
/* The lists: entries, each entry's key (its address and context: never read
 * on the way through, only where a run leaves or looks something up), and a
 * hash from a key to its entry. Full: all lists go, between runs. */
#ifndef SNESRECOMP_COMPACT_OPS
#define SNESRECOMP_COMPACT_OPS 32768
#endif
enum { kC8Ops = SNESRECOMP_COMPACT_OPS, kC8Hash = 65536, kC8Ret = 1024 /* compact816_core.S has it too */, kC8List = 48, kC8Room = kC8List + 8, kC8Run = 4096, kC8Loop = 96,
       kC8Depth = 4, kC8Slow = 2 * kC8List + 8, kC8Lists = kC8Ops - 2 * kC8Depth * kC8Slow };   /* (the last entries: c8_slow's copies, two for each run inside another's step) */
C8_SHARED C8Op s_c8_ops[kC8Ops] C8_BSS __attribute__((aligned(16)));
C8_SHARED uint32_t s_c8_key[kC8Ops] C8_BSS;
static uint16_t s_c8_hash[kC8Hash] C8_BSS;   /* (0: empty; entry 0 is not used) */
typedef struct { uint32_t key, op; } C8Ret;
C8_SHARED C8Ret s_c8_ret[kC8Ret] C8_BSS;
/* A context, in the key's top byte: M, X, D's kind (0: D is 0; 1: its low
 * byte is 0; 2: it is not) and the data bank. */
typedef struct { uint8_t mx, dk, db; } C8Ctx;
static C8Ctx s_c8_ctx[256];
static uint32_t s_c8_nctx, s_c8_n;
C8_SHARED uint8_t s_c8_memsel;
static bool s_c8_full;
static uint32_t s_c8_depth;   /* runs going on (one inside another's step) */
uint32_t g_c8_stats[8];   /* lists, entries, flushes, runs, instructions, single steps, contexts made, lookups that missed the return table */

/* operations (CO_*), forms of an operand (CM_*) and the other handlers (CH_*) */
#define C8_LIST(i) }; enum {
#define C8_ID(name) name,
#define C8_IDS(name, n) name, name##_LAST = name + (n) - 1,
enum { C8_NO_ID,
#include "compact816_ids.h"
};
static C8H s_c8_hop[CO_N][2][CM_N];   /* the handlers' offsets, by operation, width (0: 16 bits), form; 0: none (single step) */
C8_SHARED C8H s_c8_hx[CH_N];

#ifndef C8_HOST
/* (through the empty asm the other registers' stores use: t1_bind.inc, t1_set_nz) */
static inline __attribute__((always_inline)) void c8_set_nz(uint32_t v) { __asm__("" : "+r"(v)); cpu_set_nz(v); }
/* a computed jump the lean loop would make itself: to ROM */
static C8_FN __attribute__((noinline)) bool c8_ind_ok(uint32_t pc24, uint8_t op) {
    if (!bridge_lean_ind_op(op)) return false;
    const uint32_t t = bridge_lean_ind_target(s_jit_in, pc24, C8_PAGE(pc24), op);
    return t != 0xFFFFFFFFu && jit_xfer_ok(t);
}
#define C8_IND_OK(pc24, op) c8_ind_ok(pc24, (uint8_t)(op))
/* the lean loop's progress rule at a transfer that is not forward (as Tier 1's t1_backv) */
static C8_STEP_FN __attribute__((noinline)) int c8_back(uint32_t t, uint32_t a, uint32_t x, uint32_t y) {
#if SNESRECOMP_LEAN_BACK_LAPS > 0
#if SNESRECOMP_PORT_POLL_REPLAY
    if ((s_port_head_mask >> (t & 31u)) & 1u) return 0;
#endif
    const uint32_t fp = (t * 0x9E3779B1u) ^ (uint32_t)(uint16_t)a ^ ((uint32_t)(uint16_t)x << 8) ^ ((uint32_t)(uint16_t)y << 16);
    BridgeLeanBack *const sl = &s_lean_back[(t ^ (t >> 4)) & 15u];
    if (sl->fp != fp) { sl->fp = fp; sl->n = 0; return 1; }
    if (sl->n < (uint32_t)SNESRECOMP_LEAN_BACK_LAPS) { sl->n++; return 1; }
#endif
    return 0;
}
#define C8_EVENT (SNESRECOMP_JIT_LAZY_REFRESH ? s_jit_event : s_lean_event)
/* One instruction by the reference interpreter: the lean loop's step, inside
 * translated code's bookkeeping for a bus function (jit_rd8's). The registers
 * are in their homes; the clock is taken from s_c8_left and put back. adr:
 * the register it reaches when that is known (jit_io_quiet), else ~0. */
static C8_STEP_FN __attribute__((noinline)) void c8_step(uint32_t pc24, uint32_t adr, int wr) {
    { const uint64_t now = C8_EVENT - (uint64_t)s_c8_left, d = now - g_master_cycles;
      g_master_cycles = now; g_coprocessor_master_cycles = now; s_apu_pending_master += d; }
    JIT_IO_BEGIN();
    s_jit_in->pc = (uint16_t)pc24;
    g_interp_wlog_pc24 = pc24;
    s_interp_bus_master = 0; s_interp_bus_cycles = 0;   /* (bus timing is on, as in the lean loop) */
    int cyc = interp816_runOpcode(s_jit_in);
    if (cyc <= 0) cyc = 1;
    { const unsigned in = (unsigned)cyc > s_interp_bus_cycles ? (unsigned)cyc - s_interp_bus_cycles : 0;
      const uint64_t m = s_interp_bus_master + (uint64_t)in * 6u;
      g_master_cycles += m; s_apu_pending_master += m; }
    bridge_jit_line_charge();   /* (the step's own pauses, before the event is worked out from the clock) */
    JIT_IO_END(adr != ~0u && jit_io_quiet(adr, wr));
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
}
static C8_STEP_FN __attribute__((noinline)) uint32_t c8_reg(uint32_t k, uint32_t v, uint32_t fetch, uint32_t latch) {
    const uint32_t adr = k & 0xffffffu, wr = k >> 31;
    { const uint64_t now = C8_EVENT - (uint64_t)s_c8_left, d = now - g_master_cycles;
      g_master_cycles = now; g_coprocessor_master_cycles = now; s_apu_pending_master += d; }
    JIT_IO_BEGIN();
    s_interp_bus_master = fetch; s_interp_bus_cycles = 0;
    g_open_bus = (uint8_t)latch; g_snes->cart->cpuBusAddress = latch >> 8;
    if (k & C8_REG_WORD) {
        uint16_t w;
        if (wr) { if (!bridge_bus_write_word(s_jit_cpu, adr, adr + 1u, (uint16_t)v, false)) { bridge_bus_write(s_jit_cpu, adr, (uint8_t)v); bridge_bus_write(s_jit_cpu, adr + 1u, (uint8_t)(v >> 8)); } }
        else if (bridge_bus_read_word(s_jit_cpu, adr, adr + 1u, &w)) v = w;
        else { v = bridge_bus_read(s_jit_cpu, adr); v |= (uint32_t)bridge_bus_read(s_jit_cpu, adr + 1u) << 8; }
    } else if (wr) bridge_reg_write(s_jit_cpu, adr, (uint8_t)v);
    else v = bridge_reg_read(s_jit_cpu, adr);
    { const uint64_t m = s_interp_bus_master; g_master_cycles += m; s_apu_pending_master += m; }
    bridge_jit_line_charge();
    JIT_IO_END(jit_io_quiet(adr, (int)wr) && (!(k & C8_REG_WORD) || jit_io_quiet(adr + 1u, (int)wr)));
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
    return v;
}
#endif

static uint32_t s_c8_resume;   /* the entry the last run left before; 0: none */
/* the entry for pc24 with the registers as they are; 0: no room */
static uint32_t c8_get(uint32_t key);
static uint32_t c8_ctx_of(uint32_t mx, uint32_t d, uint32_t db);
static C8_STEP_FN uint32_t c8_start(uint32_t pc24) {
    const uint32_t i = s_c8_resume, d = cpu_D(), k = s_c8_key[i];
    if (i && !((k ^ pc24) & 0xffffffu)) {
        const C8Ctx c = s_c8_ctx[k >> 24];
        if (c.mx == cpu_mx() && c.db == cpu_DB() && c.dk == (!d ? 0 : (d & 0xffu) ? 2 : 1)) return i;
    }
    const uint32_t cx = c8_ctx_of(cpu_mx(), d, cpu_DB());
    return cx == ~0u ? 0 : c8_get(cx | (pc24 & 0xffffffu));
}
static C8_FN void c8_flush(void) {
    memset(s_c8_hash, 0, sizeof s_c8_hash);
    memset(s_c8_ret, 0, sizeof s_c8_ret);
    s_c8_ret[0].key = 1;   /* (an empty slot's key, 0, is a return to $00:0000: that one looks here, and 1 does not) */
    s_c8_n = 1; s_c8_nctx = 0; s_c8_full = false; s_c8_resume = 0;
    s_c8_memsel = (uint8_t)C8_FAST();
    g_c8_stats[2]++;
}
/* the context's key bits, or ~0 when there is no room for another */
static C8_FN uint32_t c8_ctx_of(uint32_t mx, uint32_t d, uint32_t db) {
    const uint32_t dk = !d ? 0 : (d & 0xffu) ? 2 : 1;
    uint32_t i = 0;
    for (; i < s_c8_nctx; i++) if (s_c8_ctx[i].db == db && s_c8_ctx[i].mx == mx && s_c8_ctx[i].dk == dk) return i << 24;
    if (i == 256) { s_c8_full = true; return ~0u; }
    s_c8_ctx[i] = (C8Ctx){ (uint8_t)mx, (uint8_t)dk, (uint8_t)db }; s_c8_nctx++; g_c8_stats[6]++;
    return i << 24;
}
#define C8_HASH(k) (((k) * 0x9E3779B1u) >> 16)
static inline uint32_t c8_find(uint32_t key) {
    for (uint32_t h = C8_HASH(key);; h = (h + 1) & (kC8Hash - 1)) {
        const uint32_t i = s_c8_hash[h];
        if (!i || s_c8_key[i] == key) return i;
    }
}
static C8_FN void c8_emit(uint32_t h, uint32_t clk, uint32_t k, uint32_t key, bool named) {
    const uint32_t i = s_c8_n++;
    s_c8_ops[i] = (C8Op){ (C8H)h, (uint16_t)clk, k };
    s_c8_key[i] = key;
    if (named) {
        uint32_t s = C8_HASH(key);
        while (s_c8_hash[s]) s = (s + 1) & (kC8Hash - 1);
        s_c8_hash[s] = (uint16_t)i;
    }
}
static inline bool c8_rom(uint32_t pc24) {
    const uint32_t bank = pc24 >> 16 & 0xffu;
    return bank != 0x7E && bank != 0x7F && (pc24 & 0xffffu) >= 0x8000u && C8_PAGE(pc24 & 0xffffffu);
}
static inline uint32_t c8_byte(uint32_t a) { const uint8_t *const p = C8_PAGE(a & 0xffffffu); return p ? p[a & 0x1fffu] : 0; }
/* WRAM's offset for an address, or ~0 */
static inline uint32_t c8_wram(uint32_t a) {
    if (a >= 0x7E0000u && a < 0x800000u) return a - 0x7E0000u;
    return !(a & 0x400000u) && (a & 0xffffu) < 0x2000u ? a & 0x1fffu : ~0u;
}
/* the operation of a data instruction (CO_*), or CO_N */
static C8_FN int c8_data_op(int jo) {
    switch (jo) {
    case JO_LDA: return CO_LDA; case JO_AND: return CO_AND; case JO_ORA: return CO_ORA; case JO_EOR: return CO_EOR;
    case JO_ADC: return CO_ADC; case JO_SBC: return CO_SBC; case JO_CMP: return CO_CMP; case JO_BIT: return CO_BIT;
    case JO_LDX: return CO_LDX; case JO_LDY: return CO_LDY; case JO_CPX: return CO_CPX; case JO_CPY: return CO_CPY;
    case JO_STA: return CO_STA; case JO_STX: return CO_STX; case JO_STY: return CO_STY; case JO_STZ: return CO_STZ;
    case JO_INC: return CO_INC; case JO_DEC: return CO_DEC; case JO_ASL: return CO_ASL; case JO_LSR: return CO_LSR;
    case JO_ROL: return CO_ROL; case JO_ROR: return CO_ROR; case JO_TSB: return CO_TSB; case JO_TRB: return CO_TRB;
    default: return CO_N;
    }
}
static C8_FN int c8_len(JitOp o, bool byte) {
    switch (o.mode) {
    case JM_NONE: return 1;
    case JM_IMM: return byte ? 2 : 3;
    case JM_ABS: case JM_ABX: case JM_ABY: case JM_XABS: return 3;
    case JM_ALX: case JM_AL: case JM_XLONG: return 4;
    default: return 2;
    }
}
/* where a branch, jump or call at pc24 goes (its target is in the code) */
static C8_FN uint32_t c8_target(uint32_t pc24) {
    const uint32_t bank = pc24 & 0xff0000u, at = pc24, op = c8_byte(pc24);
#define C8B(n) c8_byte(bank | ((at + (n)) & 0xffffu))
    const uint32_t b1 = C8B(1);
    if (op == 0x80 || (op & 0x1f) == 0x10) return bank | ((pc24 + 2u + (uint32_t)(int32_t)(int8_t)b1) & 0xffffu);
    const uint32_t w = b1 | C8B(2) << 8;
    if (op == 0x82) return bank | ((pc24 + 3u + w) & 0xffffu);
    return ((op == 0x5c || op == 0x22) ? C8B(3) << 16 : bank) | w;
}
static inline bool c8_backward(uint32_t from, uint32_t to) { return ((from ^ to) & 0xff0000u) || (to & 0xffffu) <= (from & 0xffffu); }

/* the list from key on; its first entry, or 0 */
static C8_FN __attribute__((noinline)) uint32_t c8_make(uint32_t key) {
    if (!c8_rom(key)) return 0;
    if (s_c8_n + kC8Room > kC8Lists) { s_c8_full = true; return 0; }
    const uint32_t first = s_c8_n, bank = key & 0xff0000u;
    uint32_t cx = key & 0xff000000u, pc = key & 0xffffu;
    C8Ctx c = s_c8_ctx[key >> 24];
    g_c8_stats[0]++;
    enum { IN_RUN, ENDS_RUN, APART };   /* an entry in a run; its last; one outside any (it needs the clock, or is no instruction) */
    uint8_t part[kC8Room];
    for (int n = 0;; n++) {
        const uint32_t a = bank | pc, k = cx | a;
        if (n && (n >= kC8List || !c8_rom(a) || c8_find(k))) {   /* another list goes on */
            part[s_c8_n - first] = APART; c8_emit(c8_rom(a) ? s_c8_hx[CH_LINK] : s_c8_hx[CH_EXIT], 0, 1, k, false);
            break;
        }
        const bool mf = c.mx & 2, xf = c.mx & 1;
        const uint32_t opc = c8_byte(a);
        JitOp o = jit_decode((uint8_t)opc);
        const bool byte = jit_op_x(o.op) ? xf : mf;
        const uint32_t len = (uint32_t)c8_len(o, byte);
#define C8E(h, clk, v) (part[s_c8_n - first] = IN_RUN, c8_emit(h, clk, v, k, true))
#define C8X(h, clk, v) (part[s_c8_n - first] = (h) <= CH_EXIT ? APART : (h) == CH_LINK || (h) == CH_RET || (h) == CH_RTL || (h) == CH_PLB ? ENDS_RUN : IN_RUN, c8_emit(s_c8_hx[h], clk, v, k, true))
        if (!c8_rom(bank | ((pc + len - 1u) & 0xffffu))) { C8X(CH_EXIT, 0, 0); break; }   /* (it runs past the end of its bank) */
        if (o.op == JO_NONE) {
            /* (no form here: an instruction the lean loop runs is a single step, the rest is its or the big loop's) */
            if (opc == 0x82 && c8_rom(c8_target(a))) { C8X(CH_LINK, C8_SPEED(a) * 3u + 6u, 0); break; }
            if (opc == 0xd4 || opc == 0xf4 || opc == 0x62) { C8X(CH_GEN, 0, ~0u); pc = (pc + (opc == 0xd4 ? 2u : 3u)) & 0xffffu; continue; }
            if (opc == 0xfc || opc == 0x7c || opc == 0x6c || opc == 0xdc) { C8X(CH_GENX, 0, 1); break; }
            C8X(CH_EXIT, 0, 0); break;
        }
        const uint32_t at = pc, b1 = C8B(1), b2 = C8B(2), b3 = C8B(3);
        uint32_t fetch = 0;
        for (uint32_t b = 0; b < len; b++) fetch += C8_SPEED(bank | ((pc + b) & 0xffffu));
        uint32_t cyc = cyclesPerOpcode[opc];
        const int d = c8_data_op(o.op);
        if (d != CO_N) {
            const bool rmw = d >= CO_INC, st = d >= CO_STA && !rmw;
            const uint32_t w = byte ? 1u : 2u;
            if (o.mode == JM_IMM) {
                if (!byte) cyc++;
                C8E(s_c8_hop[d][byte][CM_IMM], fetch + (cyc > len ? (cyc - len) * 6u : 0u), byte ? b1 : b1 | b2 << 8);
                pc = (pc + len) & 0xffffu; continue;
            }
            if (!byte) cyc += rmw ? 2 : 1;
            uint32_t acc = rmw ? 2u * w : w, ptr = 0, v = 0, bus = 0;
            int m = CM_GEN;
            const uint32_t dba = (uint32_t)c.db << 16, abs = b1 | b2 << 8;
            const bool dp = o.mode == JM_DP || o.mode == JM_DPX || o.mode == JM_DPY;
            uint32_t reg = ~0u;   /* the hardware register it reaches, when that is known */
            if (o.mode == JM_ABS || o.mode == JM_AL || (o.mode == JM_DP && !c.dk)) {
                const uint32_t ad = o.mode == JM_DP ? b1 : o.mode == JM_AL ? abs | b3 << 16 : dba | abs;
                const uint32_t wo = c8_wram(ad);
                const bool same = w == 1 || (ad & 0x1fffu) != 0x1fffu;
                if (wo != ~0u && same) { m = CM_S; v = C8_K(C8_RAM + wo); bus = 8u * acc; }
                else if (wo == ~0u && same && !st && !rmw && C8_PAGE(ad)) { m = CM_S; v = C8_K(C8_PAGE(ad) + (ad & 0x1fffu)); bus = C8_SPEED(ad) * acc; }
                else if (wo == ~0u && !rmw && (byte || C8_ASM)) {
                    reg = ad;
#if C8_ASM
                    /* (cyclesPerOpcode counts nothing but the bus for these) */
                    const uint32_t r = d == CO_STA || d == CO_LDA ? C8_R_A : d == CO_STX || d == CO_LDX ? C8_R_X : d == CO_STY || d == CO_LDY ? C8_R_Y : d == CO_STZ ? C8_R_Z : C8_R_NONE;
                    const bool hw = !(ad & 0x400000u) && (ad & 0xffffu) >= 0x2100u && (ad & 0xffffu) + w <= 0x6000u;
                    if (r && hw) reg |= r << C8_REG_OP | (byte ? 0 : C8_REG_WORD) | (o.mode == JM_AL ? C8_REG_LONG : 0);
                    else if (!byte) reg = ~0u;
#endif
                }
            } else if (o.mode == JM_DP) { m = CM_D; v = b1; bus = 8u * acc; if (c.dk == 2) cyc++, ptr = 0; }
            else if (o.mode == JM_ABX || o.mode == JM_ABY || o.mode == JM_ALX || (!c.dk && dp)) {
                const uint32_t ad = dp ? b1 : o.mode == JM_ALX ? abs | b3 << 16 : dba | abs;
                const bool y = o.mode == JM_ABY || o.mode == JM_DPY, ab = o.mode == JM_ABX || o.mode == JM_ABY;
                const bool cr = ab && !st && !rmw;   /* the read penalty: a page crossed, or a 16-bit index */
                const uint32_t wo = c8_wram(ad);
                if (wo != ~0u) { m = (ad >= 0x7E0000u && ad < 0x800000u) ? CM_XHX : CM_XLX; v = wo; bus = 8u * acc; }
                else if (!st && !rmw && c8_rom(ad)) { m = CM_XRX; v = ad; bus = C8_SPEED(ad) * acc; }
                if (m != CM_GEN) {
                    if (y) m++;
                    if (cr) { if (xf) m += CM_XLXC - CM_XLX; cyc++; }
                }
            } else if (!c.dk && !rmw) {
                const bool idy = o.mode == JM_IDY;
                m = idy ? CM_IDY : o.mode == JM_ILY ? CM_ILY : o.mode == JM_IDL ? CM_IDL : o.mode == JM_IDP ? CM_IDP : CM_GEN;
                ptr = (m == CM_ILY || m == CM_IDL) ? 3 : 2;
                v = b1 | (uint32_t)c.db << 16; bus = 8u * (acc + ptr);
                if (idy && !st) { if (xf) m = CM_IDYC; cyc++; }
            }
            const uint32_t h = s_c8_hop[d][byte][m];
            const uint32_t ac = len + acc + ptr;
            if (m == CM_GEN || !h) C8X(CH_GEN, 0, st && reg != ~0u ? reg | 1u << 31 : reg);
            else C8E(h, fetch + bus + (cyc > ac ? (cyc - ac) * 6u : 0u), v);
            pc = (pc + len) & 0xffffu; continue;
        }
        const uint32_t in = cyc > len ? (cyc - len) * 6u : 0u;   /* (an instruction without data accesses) */
#define C8W(h) ((h) + (byte ? 0 : 1))
#define C8I(h) ((h) + (xf ? 0 : 1))
        int h = -1; uint32_t v = 0, clk = fetch + in;
        switch (o.op) {
        case JO_BR: case JO_BRA: C8X(c8_rom(c8_target(a)) ? CH_LINK : CH_EXIT, clk, 0); break;
        case JO_JMP: case JO_JML: C8X(c8_rom(c8_target(a)) ? CH_LINK : CH_EXIT, clk, 0); goto done;
        case JO_JSR: case JO_JSL: {
            if (!c8_rom(c8_target(a))) { C8X(CH_EXIT, 0, 0); goto done; }
            const uint32_t np = o.op == JO_JSL ? 3u : 2u;
            C8X(CH_LINK, fetch + 8u * np + (cyc > len + np ? (cyc - len - np) * 6u : 0u), 0);
            part[s_c8_n - first] = APART; c8_emit(0, 0, bank | ((pc + len - 1u) & 0xffffu), ~0u, false);   /* (the return address: the call's second entry) */
            goto done; }
        case JO_RTS: case JO_RTL: {
            const uint32_t np = o.op == JO_RTL ? 3u : 2u;
            C8X(np == 3u ? CH_RTL : CH_RET, fetch + 8u * np + (cyc > len + np ? (cyc - len - np) * 6u : 0u), np - 2u);
            goto done; }
        case JO_SEP: case JO_REP: {
            const bool sep = o.op == JO_SEP;
            if (sep && (b1 & 8u)) { C8X(CH_EXIT, 0, 0); goto done; }
            if (b1 & 0x82u) { C8X(CH_GENX, 0, 0); goto done; }
            const uint32_t bits = b1 >> 4 & 3u, mx = sep ? c.mx | bits : c.mx & ~bits;
            uint32_t nc = cx;
            if (mx != c.mx) {
                nc = c8_ctx_of(mx, !c.dk ? 0 : c.dk == 1 ? 0x100u : 1u, c.db);
                if (nc == ~0u) { C8X(CH_EXIT, 0, 0); goto done; }
            }
            C8X(sep ? CH_SEP : CH_REP, clk, nc | b1);
            cx = nc; c = s_c8_ctx[nc >> 24];
            break; }
        case JO_CLC: h = CH_CLC; break; case JO_SEC: h = CH_SEC; break; case JO_CLV: h = CH_CLV; break;
        case JO_CLI: h = CH_CLI; break; case JO_SEI: h = CH_SEI; break;
        case JO_CLD: case JO_NOP: h = CH_NOP; break;       /* (D is clear in here) */
        case JO_INX: h = C8I(CH_INX8); break; case JO_INY: h = C8I(CH_INY8); break;
        case JO_DEX: h = C8I(CH_DEX8); break; case JO_DEY: h = C8I(CH_DEY8); break;
        case JO_TAX: h = C8I(CH_TAX8); break; case JO_TAY: h = C8I(CH_TAY8); break;
        case JO_TXY: h = C8I(CH_TXY8); break; case JO_TYX: h = C8I(CH_TYX8); break; case JO_TSX: h = C8I(CH_TSX8); break;
        case JO_TXA: h = C8W(CH_TXA8); break; case JO_TYA: h = C8W(CH_TYA8); break;
        case JO_INCA: h = C8W(CH_INCA8); break; case JO_DECA: h = C8W(CH_DECA8); break;
        case JO_ASLA: h = C8W(CH_ASLA8); break; case JO_LSRA: h = C8W(CH_LSRA8); break;
        case JO_ROLA: h = C8W(CH_ROLA8); break; case JO_RORA: h = C8W(CH_RORA8); break;
        case JO_XBA: h = CH_XBA; break; case JO_TXS: h = CH_TXS; break; case JO_TCS: h = CH_TCS; break;
        case JO_TSC: h = CH_TSC; break; case JO_TDC: h = CH_TDC; break;
        case JO_PHA: case JO_PHX: case JO_PHY: case JO_PLA: case JO_PLX: case JO_PLY: {
            const uint32_t w = byte ? 1u : 2u; if (!byte) cyc++;
            clk = fetch + 8u * w + (cyc > len + w ? (cyc - len - w) * 6u : 0u);
            h = C8W(o.op == JO_PHA ? CH_PHA8 : o.op == JO_PHX ? CH_PHX8 : o.op == JO_PHY ? CH_PHY8 :
                    o.op == JO_PLA ? CH_PLA8 : o.op == JO_PLX ? CH_PLX8 : CH_PLY8);
            break; }
        case JO_PHK: case JO_PHB: case JO_PHP: case JO_PLB:
            clk = fetch + 8u + (cyc > len + 1u ? (cyc - len - 1u) * 6u : 0u);
            if (o.op == JO_PLB) { C8X(CH_PLB, clk, 0); goto done; }
            h = o.op == JO_PHP ? CH_PHP : CH_PHK; v = o.op == JO_PHK ? bank >> 16 : c.db; break;
        case JO_PHD: clk = fetch + 16u + (cyc > len + 2u ? (cyc - len - 2u) * 6u : 0u); h = CH_PHD; break;
        case JO_PLP: case JO_PLD: case JO_TCD: C8X(CH_GENX, 0, 0); goto done;   /* (the context after it is not known) */
        default: C8X(CH_EXIT, 0, 0); goto done;                                /* (SED) */
        }
        if (h >= 0) C8X(h, clk, v);
        pc = (pc + len) & 0xffffu;
        if (o.op == JO_BRA) break;
        continue;
    done: break;
    }
#undef C8E
#undef C8X
#undef C8W
#undef C8I
    for (uint32_t i = s_c8_n, sum = 0; i-- > first;) {
        const int pt = part[i - first];
        sum = pt == APART ? 0 : pt == ENDS_RUN ? s_c8_ops[i].clk : sum + s_c8_ops[i].clk;
        s_c8_ops[i].clk = (uint16_t)sum;
    }
    g_c8_stats[1] += s_c8_n - first;
    return first;
}
static C8_FN uint32_t c8_get(uint32_t key) {
    const uint32_t i = c8_find(key);
    return i ? i : c8_make(key);
}
/* A link entry's first time: the entry it goes to is found or made, and it
 * becomes the branch, jump or call it stands for. False: no room (the run
 * leaves before it). */
static C8_FN __attribute__((noinline)) bool c8_link(C8Op *op) {
    const uint32_t key = s_c8_key[op - s_c8_ops], cx = key & 0xff000000u, a = key & 0xffffffu;
    if (op->k == 1) {   /* the list goes on in another */
        const uint32_t t = c8_get(key);
        if (!t) return false;
        op->k = C8_OK(&s_c8_ops[t]); op->h = s_c8_hx[CH_CONT];
        return true;
    }
    const uint32_t opc = c8_byte(a), to = c8_target(a), t = c8_get(cx | to);
    if (!t) return false;
    op->k = C8_OK(&s_c8_ops[t]);
    const bool back = c8_backward(a, to);
    /* A branch back a short way, at a run's start, goes on without asking the
     * progress rule: the run began inside the loop, after a read of a sound
     * port made the one before leave. The next leaves after the read again,
     * where the port-poll learner looks for it. (Asked there, the rule sends
     * the loop to the big loop at its head, where nothing replays it.) Any
     * other loop asks each lap, so that a wait for an interrupt is found. */
    const bool loop = back && (opc == 0x80 || (opc & 0x1f) == 0x10) && !((a ^ to) & 0xff0000u) && a - to <= kC8Loop;
    if (opc == 0x20) op->h = s_c8_hx[CH_JSR];
    else if (opc == 0x22) op->h = s_c8_hx[CH_JSL];
    else if (opc == 0x80 || opc == 0x82 || opc == 0x4c || opc == 0x5c) op->h = s_c8_hx[loop ? CH_JMPL : back ? CH_JMPB : CH_JMPF];
    else op->h = s_c8_hx[(loop ? CH_BRL : back ? CH_BRB : CH_BRF) + (opc >> 5)];
    return true;
}
/* the entry for a return's or a computed jump's target, noted in the return table */
static C8_FN __attribute__((noinline)) C8Op *c8_look(uint32_t key) {
    const uint32_t i = c8_get(key);
    g_c8_stats[7]++;
    if (!i) return NULL;
    C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
    r->key = key; r->op = C8_OK(&s_c8_ops[i]);
    return &s_c8_ops[i];
}

/* an instruction that ends a run (c8_make's ENDS_RUN) */
static inline bool c8_ends(uint32_t opc) {
    return (opc & 0x1fu) == 0x10u || opc == 0x80u || opc == 0x82u || opc == 0x4cu || opc == 0x5cu || opc == 0x20u || opc == 0x22u || opc == 0x60u || opc == 0x6bu || opc == 0xabu;
}
/* The run from op on, copied to be run up to the event: before each
 * instruction an entry that leaves if no time is left and charges that
 * instruction alone (the first is charged here). from: the transfer it came
 * by, which can be in the last such copy: that one is left alone. */
static uint32_t s_c8_slowof[2 * kC8Depth];   /* the first entry each copy was made from */
static C8_FN __attribute__((noinline)) const C8Op *c8_slow(const C8Op *op, const C8Op *from) {
    C8Op *to = &s_c8_ops[kC8Lists + ((s_c8_depth - 1u) & (kC8Depth - 1u)) * 2u * kC8Slow];
    if (from >= to && from < to + kC8Slow) to += kC8Slow;
    C8Op *o = to;
    s_c8_slowof[(uint32_t)(to - s_c8_ops - kC8Lists) / kC8Slow] = (uint32_t)(op - s_c8_ops);
    for (;; op++) {
        const uint32_t key = s_c8_key[op - s_c8_ops];
        if (!op->clk) break;                                    /* (the run ended before this entry) */
        const bool ends = c8_ends(c8_byte(key));
        const uint32_t own = ends ? op->clk : op->clk - op[1].clk;
        if (o == to) s_c8_left -= own;
        else { *o = (C8Op){ s_c8_hx[CH_PRE], 0, own }; s_c8_key[o - s_c8_ops] = s_c8_key[o - 1 - s_c8_ops]; o++; }
        *o = (C8Op){ op->h, (uint16_t)own, op->k }; s_c8_key[o - s_c8_ops] = key; o++;
        if (!ends) continue;
        op++;
        if (s_c8_key[op - s_c8_ops] == ~0u) { *o = *op; s_c8_key[o - s_c8_ops] = ~0u; o++; return to; }   /* (a call, with its return address) */
        break;
    }
    *o = (C8Op){ s_c8_hx[CH_CONT], 0, C8_OK(op) }; s_c8_key[o - s_c8_ops] = s_c8_key[op - s_c8_ops];
    return to;
}

#if C8_ASM
/* The assembly's side. The registers are in their homes; the rest of a run's
 * state is here. ip points past the entry being run (CUR). Each c8h_*
 * function does one rare thing whole and says how to go on. */
typedef struct {
    int64_t left;
    const C8Op *ip, *seg, *lxp;   /* seg: where control last came in; lxp: the transfer it came by, NULL a call or return */
    uint32_t n8, cx, wrote, limit;   /* n8: the instructions before seg, times 8; wrote: writes not yet in the epoch */
    uint32_t pc, last;            /* (when it is done) */
} C8Frame;
_Static_assert(offsetof(C8Frame, ip) == 8 && offsetof(C8Frame, cx) == 24 && offsetof(C8Frame, limit) == 32, "compact816_core.S");
enum { C8_ENTER, C8_GO, C8_DONE };   /* into the run at ip, charging it; on at ip; the run is over */
extern void c8a_run(C8Frame *f);
extern const char c8a_base[];
typedef struct { int16_t at, w, m, pad; const char *l; } C8Tab;
extern const C8Tab c8a_tab[];
#define C8H_FN __attribute__((section(".text.compact.step"), used))
#define KEY(o) (s_c8_key[(o) - s_c8_ops])
#define CUR (f->ip - 1)
/* the instructions since control came in are counted, and it comes in at t */
static inline void c8h_take(C8Frame *f, const C8Op *t, const C8Op *by) {
    f->n8 += (uint32_t)((const char *)f->ip - (const char *)f->seg);
    f->lxp = by; f->ip = f->seg = t;
}
static inline void c8h_begin(C8Frame *f) { C8_EPOCH(f->wrote); f->wrote = 0; }
static inline int c8h_done(C8Frame *f, uint32_t pc, uint32_t last) { f->pc = pc; f->last = last; return C8_DONE; }
/* the end before entry ip */
C8H_FN int c8h_leave(C8Frame *f) {
    c8h_begin(f);
    const uint32_t k = KEY(f->ip);
    const uint32_t l = f->ip != f->seg ? KEY(f->ip - 1) : f->lxp ? KEY(f->lxp) : (k & 0xff0000u) | ((k - 1u) & 0xffffu);
    f->n8 += (uint32_t)((const char *)f->ip - (const char *)f->seg);
    /* where the next run most likely begins (in a slow copy: an instruction, the entry before the next, ...) */
    uint32_t i = (uint32_t)(f->ip - s_c8_ops);
    if (i >= kC8Lists) { i -= kC8Lists; i = s_c8_slowof[i / kC8Slow] + (i % kC8Slow + 1u) / 2u; }
    s_c8_resume = i;
    return c8h_done(f, k & 0xffffffu, l & 0xffffffu);
}
C8H_FN int c8h_before(C8Frame *f) { f->ip--; f->left += f->ip->clk; return c8h_leave(f); }
/* the event falls in this run, or before it */
C8H_FN int c8h_slow(C8Frame *f) {
    c8h_begin(f);
    f->left += f->ip->clk;
    if (f->left <= 0) return c8h_leave(f);
    s_c8_left = f->left;
    f->n8 += (uint32_t)((const char *)f->ip - (const char *)f->seg);
    if (f->ip != f->seg) f->lxp = CUR;
    f->ip = f->seg = c8_slow(f->ip, f->lxp);
    f->left = s_c8_left;
    return C8_GO;
}
C8H_FN int c8h_link(C8Frame *f) {
    c8h_begin(f);
    f->ip--;
    if (c8_link((C8Op *)f->ip)) return C8_GO;
    f->left += f->ip->clk;
    return c8h_leave(f);
}
/* An indexed read with 16-bit X or Y was given a form for the region its
 * base is in, and went outside it: from now on, a form for any address. */
static C8_FN void c8h_widen(const C8Op *op, uint32_t k) {
    const JitOp o = jit_decode((uint8_t)c8_byte(k));
    const C8Ctx c = s_c8_ctx[k >> 24];
    if ((c.mx & 1) || (o.mode != JM_ABX && o.mode != JM_ABY && o.mode != JM_ALX)) return;
    const int d = c8_data_op(o.op);
    if (d == CO_N) return;
    const C8H *const h = s_c8_hop[d][jit_op_x(o.op) ? 0 : c.mx >> 1];
    const C8H to = h[o.mode == JM_ABY ? CM_AY : CM_AX];
    if (!to || (op->h != h[CM_XLX] && op->h != h[CM_XLY] && op->h != h[CM_XHX] && op->h != h[CM_XHY])) return;   /* (those have this form's price) */
    const uint32_t a = k & 0xffffffu, bank = a & 0xff0000u, i = c8_find(k);   /* (op can be in a slow copy) */
    if (!i) return;
    const uint32_t abs = c8_byte(bank | ((a + 1u) & 0xffffu)) | c8_byte(bank | ((a + 2u) & 0xffffu)) << 8;
    s_c8_ops[i].k = abs | (o.mode == JM_ALX ? c8_byte(bank | ((a + 3u) & 0xffffu)) : c.db) << 16;
    s_c8_ops[i].h = to;
}
/* One step by the reference interpreter: an entry without a form of its own,
 * or one whose address is not plain this time. */
C8H_FN int c8h_gen(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t k = KEY(op), adr = op->h == s_c8_hx[CH_GEN] ? op->k : ~0u;
    s_c8_left = f->left + op->clk;
    const uint32_t r = adr == ~0u ? C8_R_NONE : adr >> C8_REG_OP & 7u;
    if (r) {
        const uint32_t n = adr & C8_REG_LONG ? 4u : 3u, bank = k & 0xff0000u;
        uint32_t v = r == C8_R_A ? cpu_A() : r == C8_R_X ? cpu_X() : r == C8_R_Y ? cpu_Y() : 0;
        const uint32_t v0 = v, lb = bank | ((k + n - 1u) & 0xffffu);
        v = c8_reg(adr, v, n * C8_SPEED(k & 0xffffffu), lb << 8 | (n == 4u ? adr >> 16 & 0xffu : adr >> 8 & 0xffu));
        if (!(adr & C8_REG_WR)) {
            const uint32_t w = adr & C8_REG_WORD;
            C8_SET_NZ(w ? v & 0xffffu : (v & 0xffu) << 8);
            if (r == C8_R_X) cpu_set_X((uint16_t)v); else if (r == C8_R_Y) cpu_set_Y((uint16_t)v);
            else cpu_set_A((uint16_t)(w ? v : (v0 & 0xff00u) | (v & 0xffu)));
        }
    } else {
        if (op->h != s_c8_hx[CH_GEN]) c8h_widen(op, k);
        c8_step(k & 0xffffffu, adr == ~0u ? adr : adr & 0xffffffu, (int)(adr >> 31));
        g_c8_stats[5]++;
    }
    f->left = s_c8_left;
    if (f->left <= 0 || C8_FAST() != s_c8_memsel) {   /* (the ROM's speed changed: every entry's clocks) */
        if (f->ip->h == s_c8_hx[CH_PRE]) { f->ip++; f->n8 -= 8u; }
        return c8h_leave(f);
    }
    return C8_ENTER;
}
/* one step; then wherever it stands, in whatever context */
C8H_FN int c8h_genx(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t from = KEY(op) & 0xffffffu, opc = c8_byte(from);
    if ((opc == 0xfcu || opc == 0x7cu || opc == 0x6cu || opc == 0xdcu) && !C8_IND_OK(from, opc)) return c8h_before(f);   /* (its target is not ROM: the big loop's) */
    s_c8_left = f->left + op->clk;
    c8_step(from, ~0u, 0);
    g_c8_stats[5]++;
    f->left = s_c8_left;
    const bool call = opc == 0x20u || opc == 0x22u || opc == 0xfcu || opc == 0x60u || opc == 0x6bu;
    const uint32_t to = (uint32_t)cpu_PB() << 16 | C8_STEP_PC(), last = call ? (to & 0xff0000u) | ((to - 1u) & 0xffffu) : from;
    const C8Op *t = NULL;
    if (f->left > 0 && !cpu_flag_D() && C8_FAST() == s_c8_memsel && (f->cx = c8_ctx_of(cpu_mx(), cpu_D(), cpu_DB())) != ~0u) t = c8_look(f->cx | to);
    c8h_take(f, t, call ? NULL : op);
    if (!t) return c8h_done(f, to, last);
    const uint32_t n = f->n8 >> 3;
    if (n > 4u * kC8Run || (!call && c8_backward(from, to) && (n > kC8Run || !C8_BACK(to, cpu_A(), cpu_X(), cpu_Y())))) return c8h_leave(f);
    return C8_ENTER;
}
/* A branch or jump back, taken; the branch's own clocks are off left. (A
 * short one at the run's start is not asked about: c8_link.) */
C8H_FN int c8h_back(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t n0 = f->n8 >> 3;
    c8h_take(f, C8_OP(op->k), op);
    const uint32_t to = KEY(f->ip) & 0xffffffu, from = KEY(op) & 0xffffffu;
    cpu_set_PB((uint8_t)(to >> 16));
    if (n0 < 8 && from - to <= kC8Loop && !((from ^ to) & 0xff0000u)) {
        const uint32_t opc = c8_byte(from);
        if (opc == 0x80u || (opc & 0x1fu) == 0x10u) return C8_ENTER;
    }
    if (f->left <= 0) return c8h_leave(f);
    const uint32_t n = f->n8 >> 3;
    if (n > kC8Run || !C8_BACK(to, cpu_A(), cpu_X(), cpu_Y())) return c8h_leave(f);
    return C8_ENTER;
}
C8H_FN int c8h_ret(C8Frame *f) {
    c8h_begin(f);
    const uint32_t s = cpu_S(), lng = CUR->k;
    if (((s + 2u + lng) & 0xffffu) > f->limit) return c8h_before(f);
    if (s >= 0x2000u - 3u) return c8h_genx(f);
    const uint32_t pb = lng ? C8_RAM[s + 3] : cpu_PB();
    const uint32_t to = (((C8_RAM[s + 1] | (uint32_t)C8_RAM[s + 2] << 8) + 1u) & 0xffffu) | pb << 16, key = f->cx | to;
    cpu_set_S((uint16_t)(s + 2u + lng)); cpu_set_PB((uint8_t)pb);
    const C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
    const C8Op *const t = r->key == key ? C8_OP(r->op) : c8_look(key);
    c8h_take(f, t, NULL);
    if (!t) return c8h_done(f, to, (to & 0xff0000u) | ((to - 1u) & 0xffffu));
    return f->n8 >> 3 > 4u * kC8Run ? c8h_leave(f) : C8_ENTER;
}
C8H_FN int c8h_plb(C8Frame *f) {   /* (the context after it: looked up) */
    c8h_begin(f);
    const uint32_t s = cpu_S();
    if (s >= 0x2000u - 1u) return c8h_genx(f);
    const C8Op *const op = CUR;
    const uint32_t v = C8_RAM[s + 1], from = KEY(op) & 0xffffffu, to = (from & 0xff0000u) | ((from + 1u) & 0xffffu);
    cpu_set_S((uint16_t)(s + 1u)); cpu_set_DB((uint8_t)v); C8_SET_NZ((v & 0xffu) << 8);
    f->cx = c8_ctx_of(s_c8_ctx[KEY(op) >> 24].mx, cpu_D(), v);
    const C8Op *t = NULL;
    if (f->cx != ~0u) {
        const uint32_t key = f->cx | to;
        const C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
        t = r->key == key ? C8_OP(r->op) : c8_look(key);
    }
    c8h_take(f, t, op);
    return t ? C8_ENTER : c8h_done(f, to, from);
}
#undef KEY
#undef CUR
static C8_FN uint32_t c8_core(uint32_t start, uint32_t *out_pc, uint32_t *out_last) {
    if (!start) {   /* the first call: the handlers' places */
        for (const C8Tab *t = c8a_tab; t->at >= 0; t++) {
            const uint32_t o = (uint32_t)(t->l - c8a_base);
            if (!o || o > 0xffffu) { fprintf(stderr, "[compact] a handler lies %lu bytes from the base\n", (unsigned long)o); abort(); }
            if (t->w < 0) s_c8_hx[t->at] = (C8H)o; else s_c8_hop[t->at][t->w][t->m] = (C8H)o;
        }
        return 0;
    }
    const C8Op *const op = &s_c8_ops[start];
    C8Frame f = { .left = s_c8_left, .ip = op, .seg = op, .lxp = op, .cx = s_c8_key[start] & 0xff000000u, .limit = C8_RET_LIMIT };
    c8a_run(&f);
    s_c8_left = f.left; *out_pc = f.pc; *out_last = f.last;
    return f.n8 >> 3;
}
#else
typedef struct { int16_t at, w, m; int32_t off; } C8Lab;   /* a handler: s_c8_hx[at] (w < 0) or s_c8_hop[at][w][m] */
static const void *s_c8_base;   /* the first handler: entries hold offsets from it */
static C8_FN void c8_labels(const C8Lab *l, uint32_t n, const char *from) {
    int32_t lo = 0, hi = 0;
    for (uint32_t i = 0; i < n; i++) { if (l[i].off < lo) lo = l[i].off; if (l[i].off > hi) hi = l[i].off; }
    if ((uint32_t)(hi - lo) >= (C8H)~0u) {   /* (an offset does not fit) */
        fprintf(stderr, "[compact] the handlers span %ld bytes: too many for an entry's offset\n", (long)(hi - lo)); abort(); }
    s_c8_base = from + lo - 1;                /* (so that no offset is 0, "none") */
    for (uint32_t i = 0; i < n; i++)
        if (l[i].w < 0) s_c8_hx[l[i].at] = (C8H)(l[i].off - lo + 1);
        else s_c8_hop[l[i].at][l[i].w][l[i].m] = (C8H)(l[i].off - lo + 1);
}
/* The run. start: the first entry; 0 with s_c8_hx filled in, the first call.
 * Returns the instructions run; *out_pc and *out_last: where it stands and
 * the lean loop's last pc. */
static C8_FN __attribute__((hot, noinline, noclone, optimize("no-gcse", "no-crossjumping", "no-tree-tail-merge", "no-align-labels", "no-align-jumps")))
uint32_t c8_core(uint32_t start, uint32_t *out_pc, uint32_t *out_last) {
#define X(h, l) { h, -1, 0, (int32_t)((char *)&&l - (char *)&&leave) }
    static const C8Lab k_lab[] = {
        X(CH_GEN, gen), X(CH_GENX, genx), X(CH_EXIT, before), X(CH_LINK, link), X(CH_CONT, cont),
        X(CH_BRF + 0, bplf), X(CH_BRF + 1, bmif), X(CH_BRF + 2, bvcf), X(CH_BRF + 3, bvsf), X(CH_BRF + 4, bccf), X(CH_BRF + 5, bcsf), X(CH_BRF + 6, bnef), X(CH_BRF + 7, beqf),
        X(CH_BRB + 0, bplb), X(CH_BRB + 1, bmib), X(CH_BRB + 2, bvcb), X(CH_BRB + 3, bvsb), X(CH_BRB + 4, bccb), X(CH_BRB + 5, bcsb), X(CH_BRB + 6, bneb), X(CH_BRB + 7, beqb),
        X(CH_BRL + 0, bpll), X(CH_BRL + 1, bmil), X(CH_BRL + 2, bvcl), X(CH_BRL + 3, bvsl), X(CH_BRL + 4, bccl), X(CH_BRL + 5, bcsl), X(CH_BRL + 6, bnel), X(CH_BRL + 7, beql),
        X(CH_JMPF, jmpf), X(CH_JMPB, jmpb), X(CH_JMPL, jmpl), X(CH_JSR, jsr), X(CH_JSL, jsl), X(CH_RET, ret), X(CH_RTL, ret), X(CH_SEP, sep), X(CH_REP, rep),
        X(CH_NOP, nop), X(CH_CLC, clc), X(CH_SEC, sec), X(CH_CLV, clv), X(CH_CLI, cli), X(CH_SEI, sei),
#define X2(H, l) X(CH_##H##8, l##8), X(CH_##H##16, l##16)
        X2(INX, inx), X2(INY, iny), X2(DEX, dex), X2(DEY, dey), X2(TAX, tax), X2(TAY, tay), X2(TXA, txa), X2(TYA, tya), X2(TXY, txy), X2(TYX, tyx),
        X2(INCA, inca), X2(DECA, deca), X2(ASLA, asla), X2(LSRA, lsra), X2(ROLA, rola), X2(RORA, rora), X2(TSX, tsx),
        X(CH_XBA, xba), X(CH_TXS, txs), X(CH_TCS, tcs), X(CH_TSC, tsc), X(CH_TDC, tdc),
        X2(PHA, pha), X2(PHX, phx), X2(PHY, phy), X2(PLA, pla), X2(PLX, plx), X2(PLY, ply), X(CH_PHK, phk), X(CH_PHD, phd), X(CH_PHP, php), X(CH_PLB, plb), X(CH_PRE, pre),
#define T1(O, M) { CO_##O, 1, CM_##M, (int32_t)((char *)&&O##8_##M - (char *)&&leave) }, { CO_##O, 0, CM_##M, (int32_t)((char *)&&O##16_##M - (char *)&&leave) },
#define FORMS_A(F, O) F(O, S) F(O, D) F(O, XLX) F(O, XLY) F(O, XHX) F(O, XHY) F(O, XRX) F(O, XRY) \
                      F(O, XLXC) F(O, XLYC) F(O, XHXC) F(O, XHYC) F(O, XRXC) F(O, XRYC) F(O, IDY) F(O, IDYC) F(O, ILY) F(O, IDL) F(O, IDP)
/* (without the page-crossing forms outside WRAM's first 8 KB, for the operations that hardly use them) */
#define FORMS_B(F, O) F(O, S) F(O, D) F(O, XLX) F(O, XLY) F(O, XHX) F(O, XHY) F(O, XRX) F(O, XRY) \
                      F(O, XLXC) F(O, XLYC) F(O, IDY) F(O, IDYC) F(O, ILY) F(O, IDL) F(O, IDP)
#define FORMS_Y(F, O) F(O, S) F(O, D) F(O, XLY) F(O, XHY) F(O, XRY) F(O, XLYC) F(O, XHYC) F(O, XRYC)
#define FORMS_X(F, O) F(O, S) F(O, D) F(O, XLX) F(O, XHX) F(O, XRX) F(O, XLXC) F(O, XHXC) F(O, XRXC)
#define FORMS_ST(F, O) F(O, S) F(O, D) F(O, XLX) F(O, XLY) F(O, XHX) F(O, XHY) F(O, IDY) F(O, ILY) F(O, IDL) F(O, IDP)
#define FORMS_RMW(F, O) F(O, S) F(O, D) F(O, XLX) F(O, XHX)
#define T1I(O) T1(O, IMM)
        FORMS_A(T1, LDA) FORMS_B(T1, AND) FORMS_B(T1, ORA) FORMS_B(T1, EOR) FORMS_B(T1, ADC) FORMS_B(T1, SBC) FORMS_A(T1, CMP)
        T1I(LDA) T1I(AND) T1I(ORA) T1I(EOR) T1I(ADC) T1I(SBC) T1I(CMP) T1I(BIT) T1I(LDX) T1I(LDY) T1I(CPX) T1I(CPY)
        FORMS_X(T1, BIT) FORMS_Y(T1, LDX) FORMS_X(T1, LDY) T1(CPX, S) T1(CPX, D) T1(CPY, S) T1(CPY, D)
        FORMS_ST(T1, STA) T1(STX, S) T1(STX, D) T1(STX, XLY) T1(STY, S) T1(STY, D) T1(STY, XLX)
        T1(STZ, S) T1(STZ, D) T1(STZ, XLX) T1(STZ, XHX)
        FORMS_RMW(T1, INC) FORMS_RMW(T1, DEC) FORMS_RMW(T1, ASL) FORMS_RMW(T1, LSR) FORMS_RMW(T1, ROL) FORMS_RMW(T1, ROR)
        T1(TSB, S) T1(TSB, D) T1(TRB, S) T1(TRB, D)
    };
#undef T1
#undef X
    if (!start) { c8_labels(k_lab, sizeof k_lab / sizeof k_lab[0], (const char *)&&leave); return 0; }
    const char *const hb = s_c8_base;
    uint8_t *const ram = C8_RAM;
    const C8Op *ip = &s_c8_ops[start], *seg = ip, *lxp = ip;   /* (seg: where control last came in; lxp: the transfer it came by, NULL a call or return) */
    uint32_t a, x, y, s, nz, c, n = 0, cx = s_c8_key[start] & 0xff000000u;
    int64_t left = s_c8_left;
#define IN() do { a = cpu_A(); x = cpu_X(); y = cpu_Y(); s = cpu_S(); nz = cpu_nz(); c = cpu_flag_C(); } while (0)
#define OUT() do { cpu_set_A((uint16_t)a); cpu_set_X((uint16_t)x); cpu_set_Y((uint16_t)y); cpu_set_S((uint16_t)s); C8_SET_NZ(nz); cpu_set_flag_C((uint8_t)c); } while (0)
#define KEY(o) (s_c8_key[(o) - s_c8_ops])
#define CUR (ip - 1)
#define GO() do { const uint32_t h_ = ip->h; C8_HIT(h_); ip++; goto *(const void *)(hb + h_); } while (0)
#define DUE() __builtin_expect(left <= 0, 0)
#define NEXT() GO()
/* into the run at ip (its first instructions' time was left before) */
#define ENTER() do { left -= ip->clk; if (DUE()) goto slow; GO(); } while (0)
    IN();
    ENTER();
leave: {   /* before entry ip */
        const uint32_t k = KEY(ip);
        n += (uint32_t)(ip - seg);
        const uint32_t l = ip != seg ? KEY(ip - 1) : lxp ? KEY(lxp) : (k & 0xff0000u) | ((k - 1u) & 0xffffu);
        *out_pc = k & 0xffffffu; *out_last = l & 0xffffffu;
        OUT(); s_c8_left = left;
        return n;
    }
before: ip--; left += ip->clk; goto leave;
slow:   /* the event falls in this run, or before it */
        left += ip->clk;
        if (left <= 0) goto leave;
        s_c8_left = left;
        n += (uint32_t)(ip - seg);
        if (ip != seg) lxp = CUR;
        ip = seg = c8_slow(ip, lxp);
        left = s_c8_left;
        GO();
pre:    /* (in a slow copy; no instruction) */
        n--;
        if (DUE()) goto leave;
        left -= CUR->k;
        GO();
link: ip--; if (!c8_link((C8Op *)ip)) { left += ip->clk; goto leave; } GO();
cont:   /* (no instruction: the count and the last pc are the entry's before) */
        n += (uint32_t)(CUR - seg);
        if (CUR != seg) lxp = ip - 2;
        ip = seg = C8_OP(CUR->k);
        ENTER();
    uint32_t adr;
gen1: adr = ~0u; goto step;   /* (an entry with a form of its own whose address is not plain) */
gen: adr = CUR->k;     /* one step; the next instruction follows in the list */
step: {
        const uint32_t k = KEY(CUR);
        left += CUR->clk;
        OUT(); s_c8_left = left;
        c8_step(k & 0xffffffu, adr == ~0u ? adr : adr & 0xffffffu, (int)(adr >> 31));
        g_c8_stats[5]++;
        IN(); left = s_c8_left;
        if (DUE() || C8_FAST() != s_c8_memsel) {   /* (the ROM's speed changed: every entry's clocks) */
            if (ip->h == s_c8_hx[CH_PRE]) { ip++; n--; }
            goto leave;
        }
        ENTER();
    }
genj:   /* (a call or return that is not plain) */
genx: {   /* one step; then wherever it stands, in whatever context */
        const uint32_t from = KEY(CUR) & 0xffffffu, opc = c8_byte(from);
        if (opc == 0xfcu || opc == 0x7cu || opc == 0x6cu || opc == 0xdcu) {
            OUT();
            if (!C8_IND_OK(from, opc)) goto before;     /* (its target is not ROM: the big loop's) */
        }
        left += CUR->clk;
        OUT(); s_c8_left = left;
        c8_step(from, ~0u, 0);
        g_c8_stats[5]++;
        IN(); left = s_c8_left;
        n += (uint32_t)(ip - seg);
        const bool call = opc == 0x20u || opc == 0x22u || opc == 0xfcu || opc == 0x60u || opc == 0x6bu;
        const uint32_t to = (uint32_t)cpu_PB() << 16 | C8_STEP_PC();
        *out_pc = to; *out_last = call ? (to & 0xff0000u) | ((to - 1u) & 0xffffu) : from;
        if (DUE() || cpu_flag_D() || C8_FAST() != s_c8_memsel) goto out;
        cx = c8_ctx_of(cpu_mx(), cpu_D(), cpu_DB());
        if (cx == ~0u) goto out;
        const C8Op *const t = c8_look(cx | to);
        if (!t) goto out;
        lxp = call ? NULL : CUR; ip = seg = t;
        if (!call && c8_backward(from, to) && (n > kC8Run || !C8_BACK(to, a, x, y))) goto leave;
        if (n > 4u * kC8Run) goto leave;
        ENTER();
    }
out:    OUT(); s_c8_left = left; return n;

/* transfers */
#define TAKE(t_, l_) do { n += (uint32_t)(ip - seg); lxp = (l_); ip = seg = (t_); } while (0)
#define FWD(extra) do { left -= (extra); TAKE(C8_OP(CUR->k), CUR); ENTER(); } while (0)
#define BCK(extra) do { left -= (extra); TAKE(C8_OP(CUR->k), CUR); goto back; } while (0)
#define LOOP(extra) do { left -= (extra); const bool first_ = n < 8; TAKE(C8_OP(CUR->k), CUR); if (!first_) goto back; ENTER(); } while (0)
back:   if (DUE() || n > kC8Run || !C8_BACK(KEY(ip) & 0xffffffu, a, x, y)) goto leave;
        ENTER();
#define BR(b_, cond) b_##f: if (cond) FWD(6); ENTER(); b_##b: if (cond) BCK(6); ENTER(); b_##l: if (cond) LOOP(6); ENTER();
BR(bpl, nz < 0x8000u) BR(bmi, nz >= 0x8000u) BR(bvc, !cpu_flag_V()) BR(bvs, cpu_flag_V())
BR(bcc, !c) BR(bcs, c) BR(bne, nz & 0xffffu) BR(beq, !(nz & 0xffffu))
jmpl: LOOP(0);
jmpf: if (cpu_PB() != (KEY(C8_OP(CUR->k)) >> 16 & 0xffu)) cpu_set_PB((uint8_t)(KEY(C8_OP(CUR->k)) >> 16)); FWD(0);
jmpb: if (cpu_PB() != (KEY(C8_OP(CUR->k)) >> 16 & 0xffu)) cpu_set_PB((uint8_t)(KEY(C8_OP(CUR->k)) >> 16)); BCK(0);
#define PLAIN_S(lo, hi) ((uint32_t)(s - (lo)) < 0x2000u - (lo) - (hi))   /* s - lo .. s + hi in WRAM's first 8 KB */
jsr: {
        if (__builtin_expect(!PLAIN_S(1u, 0u), 0)) goto genj;
        const uint32_t r = ip->k;
        ram[s] = (uint8_t)(r >> 8); ram[s - 1] = (uint8_t)r; s -= 2; C8_EPOCH(2);
    FWDC: TAKE(C8_OP(CUR->k), NULL); ENTER();
    }
jsl: {
        if (__builtin_expect(!PLAIN_S(2u, 0u), 0)) goto genj;
        const uint32_t r = ip->k;
        ram[s] = (uint8_t)(r >> 16); ram[s - 1] = (uint8_t)(r >> 8); ram[s - 2] = (uint8_t)r; s -= 3; C8_EPOCH(3);
        cpu_set_PB((uint8_t)(KEY(C8_OP(CUR->k)) >> 16));
        goto FWDC;
    }
ret: {   /* RTS, RTL */
        const uint32_t lng = CUR->k;
        if (((s + 2u + lng) & 0xffffu) > C8_RET_LIMIT) goto before;
        if (__builtin_expect(!PLAIN_S(0u, 3u), 0)) goto genj;
        uint32_t to = ((ram[s + 1] | (uint32_t)ram[s + 2] << 8) + 1u) & 0xffffu;
        uint32_t pb;
        if (lng) { pb = ram[s + 3]; cpu_set_PB((uint8_t)pb); } else pb = cpu_PB();
        s += 2u + lng;
        to |= pb << 16;
        const uint32_t key = cx | to;
        const C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
        const C8Op *t = C8_OP(r->op);
        if (r->key != key && !(t = c8_look(key))) {
            n += (uint32_t)(ip - seg);
            *out_pc = to; *out_last = (to & 0xff0000u) | ((to - 1u) & 0xffffu);
            goto out;
        }
        TAKE(t, NULL);
        if (n > 4u * kC8Run) goto leave;
        ENTER();
    }

/* flags and widths */
sep: {
        const uint32_t k = CUR->k;
        cpu_set_P_mxid(cpu_P_mxid() | (k & 0x3cu));
        if (k & 0x10u) { x &= 0xffu; y &= 0xffu; }
        if (k & 0x40u) cpu_set_flag_V(1);
        if (k & 1u) c = 1;
        cx = k & 0xff000000u; NEXT(); }
rep: {
        const uint32_t k = CUR->k;
        cpu_set_P_mxid(cpu_P_mxid() & ~(k & 0x3cu));
        if (k & 0x40u) cpu_set_flag_V(0);
        if (k & 1u) c = 0;
        cx = k & 0xff000000u; NEXT(); }
nop: NEXT();
clc: c = 0; NEXT();
sec: c = 1; NEXT();
clv: cpu_set_flag_V(0); NEXT();
cli: cpu_set_P_mxid(cpu_P_mxid() & ~4u); NEXT();
sei: cpu_set_P_mxid(cpu_P_mxid() | 4u); NEXT();

/* registers (NZ: the lazy form, cpu_regs.h) */
#define NZ8(v) (nz = ((v) & 0xffu) << 8)
#define NZ16(v) (nz = (v) & 0xffffu)
#define A8(v) (a = (a & 0xff00u) | ((v) & 0xffu))
#define A16(v) (a = (v) & 0xffffu)
#define IDX(l, r, d) l##8: r = (r + (d)) & 0xffu; NZ8(r); NEXT(); l##16: r = (r + (d)) & 0xffffu; NZ16(r); NEXT();
IDX(inx, x, 1u) IDX(iny, y, 1u) IDX(dex, x, ~0u) IDX(dey, y, ~0u)
#define MOV(l, d, e) l##8: d = (e) & 0xffu; NZ8(d); NEXT(); l##16: d = (e) & 0xffffu; NZ16(d); NEXT();
MOV(tax, x, a) MOV(tay, y, a) MOV(txy, y, x) MOV(tyx, x, y) MOV(tsx, x, s)
#define TOA(l, e) l##8: { const uint32_t v = (e); A8(v); NZ8(v); NEXT(); } l##16: { const uint32_t v = (e); A16(v); NZ16(v); NEXT(); }
TOA(txa, x) TOA(tya, y) TOA(inca, a + 1u) TOA(deca, a - 1u)
asla8: { const uint32_t v = (a & 0xffu) << 1; c = v >> 8; A8(v); NZ8(v); NEXT(); }
asla16: { const uint32_t v = a << 1; c = v >> 16 & 1u; A16(v); NZ16(v); NEXT(); }
lsra8: { const uint32_t v = (a & 0xffu) >> 1; c = a & 1u; A8(v); NZ8(v); NEXT(); }
lsra16: { c = a & 1u; a = (a & 0xffffu) >> 1; NZ16(a); NEXT(); }
rola8: { const uint32_t v = (a & 0xffu) << 1 | c; c = v >> 8; A8(v); NZ8(v); NEXT(); }
rola16: { const uint32_t v = a << 1 | c; c = v >> 16 & 1u; A16(v); NZ16(v); NEXT(); }
rora8: { const uint32_t v = (a & 0xffu) >> 1 | c << 7; c = a & 1u; A8(v); NZ8(v); NEXT(); }
rora16: { const uint32_t v = (a & 0xffffu) >> 1 | c << 15; c = a & 1u; A16(v); NZ16(v); NEXT(); }
xba: a = (a >> 8 & 0xffu) | (a & 0xffu) << 8; NZ8(a); NEXT();
txs: s = x; NEXT();
tcs: s = a; NEXT();
tsc: a = s; NZ16(a); NEXT();
tdc: a = cpu_D(); NZ16(a); NEXT();

/* the stack */
#define PUSH1(v) do { if (__builtin_expect(s >= 0x2000u || !s, 0)) goto gen1; ram[s] = (uint8_t)(v); s--; C8_EPOCH(1); NEXT(); } while (0)
#define PUSH2(v) do { if (__builtin_expect(!PLAIN_S(2u, 0u), 0)) goto gen1; const uint32_t v_ = (v); ram[s] = (uint8_t)(v_ >> 8); ram[s - 1] = (uint8_t)v_; s -= 2; C8_EPOCH(2); NEXT(); } while (0)
pha8: PUSH1(a); pha16: PUSH2(a); phx8: PUSH1(x); phx16: PUSH2(x); phy8: PUSH1(y); phy16: PUSH2(y);
phk: PUSH1(CUR->k); phd: PUSH2(cpu_D());
php: PUSH1(cpu_P_mxid() | (nz >= 0x8000u ? 0x80u : 0u) | (uint32_t)cpu_flag_V() << 6 | ((nz & 0xffffu) ? 0u : 2u) | c);
#define PULL1(v) do { if (__builtin_expect(!PLAIN_S(0u, 1u), 0)) goto gen1; v = ram[s + 1]; s++; } while (0)
#define PULL2(v) do { if (__builtin_expect(!PLAIN_S(0u, 2u), 0)) goto gen1; v = ram[s + 1] | (uint32_t)ram[s + 2] << 8; s += 2; } while (0)
pla8: { uint32_t v; PULL1(v); A8(v); NZ8(v); NEXT(); }
pla16: PULL2(a); NZ16(a); NEXT();
plx8: PULL1(x); NZ8(x); NEXT();
plx16: PULL2(x); NZ16(x); NEXT();
ply8: PULL1(y); NZ8(y); NEXT();
ply16: PULL2(y); NZ16(y); NEXT();
plb: {   /* (the context after it: looked up) */
        if (__builtin_expect(!PLAIN_S(0u, 1u), 0)) goto genx;
        const uint32_t v = ram[s + 1], from = KEY(CUR) & 0xffffffu, to = (from & 0xff0000u) | ((from + 1u) & 0xffffu);
        s++; cpu_set_DB((uint8_t)v); NZ8(v);
        cx = c8_ctx_of(s_c8_ctx[KEY(CUR) >> 24].mx, cpu_D(), v);
        const C8Op *t = NULL;
        if (cx != ~0u) {
            const uint32_t key = cx | to;
            const C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
            t = r->key == key ? C8_OP(r->op) : c8_look(key);
        }
        if (!t) { n += (uint32_t)(ip - seg); *out_pc = to; *out_last = from; goto out; }
        TAKE(t, CUR);
        ENTER();
    }

/* Data. A form sets p, the operand's host address, or goes to gen1 with
 * nothing done; e is an address or an offset, W the width in bytes. */
#define EA_S(W) p = C8_P(CUR->k);
#define EA_D(W) { const uint32_t e = (cpu_D() + CUR->k) & 0xffffu; if (e + (W) > 0x2000u) goto gen1; p = ram + e; }
#define EA_XL_(W, r) { const uint32_t e = CUR->k + r; if (e + (W) > 0x2000u) goto gen1; p = ram + e; }
#define EA_XH_(W, r) { const uint32_t e = CUR->k + r; if (e + (W) > 0x20000u) goto gen1; p = ram + e; }
#define EA_XR_(W, r) { const uint32_t k_ = CUR->k, e = k_ + r; if ((e ^ k_) >> 16 || ((W) == 2 && (e & 0x1fffu) == 0x1fffu)) goto gen1; \
                       p = (uint8_t *)C8_PAGE(e); if (!p) goto gen1; p += e & 0x1fffu; }
#define CROSS(r) if (!(((CUR->k & 0xffu) + r) & 0x100u)) left += 6;
#define EA_XLX(W) EA_XL_(W, x)
#define EA_XLY(W) EA_XL_(W, y)
#define EA_XHX(W) EA_XH_(W, x)
#define EA_XHY(W) EA_XH_(W, y)
#define EA_XRX(W) EA_XR_(W, x)
#define EA_XRY(W) EA_XR_(W, y)
#define EA_XLXC(W) EA_XL_(W, x) CROSS(x)
#define EA_XLYC(W) EA_XL_(W, y) CROSS(y)
#define EA_XHXC(W) EA_XH_(W, x) CROSS(x)
#define EA_XHYC(W) EA_XH_(W, y) CROSS(y)
#define EA_XRXC(W) EA_XR_(W, x) CROSS(x)
#define EA_XRYC(W) EA_XR_(W, y) CROSS(y)
/* a pointer's address: plain RAM or ROM; fast ROM costs 2 clocks less a byte than the entry's price */
#define ANY(W, e) { if ((W) == 2 && ((e) & 0x1fffu) == 0x1fffu) goto gen1; p = (uint8_t *)C8_PAGE(e); if (!p) goto gen1; p += (e) & 0x1fffu; \
                    if (((e) & 0x800000u) && ((e) >= 0xC00000u || ((e) & 0x8000u)) && C8_FAST()) left += 2 * (W); }
#define PTR16 const uint32_t k_ = CUR->k; const uint8_t *const q = ram + (k_ & 0xffu); const uint32_t w_ = q[0] | (uint32_t)q[1] << 8;
#define PTR24 const uint8_t *const q = ram + (CUR->k & 0xffu); const uint32_t w_ = q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16;
#define EA_IDY(W) { PTR16 const uint32_t e = ((k_ & 0xff0000u) + w_ + y) & 0xffffffu; ANY(W, e) }
#define EA_IDYC(W) { PTR16 const uint32_t e = ((k_ & 0xff0000u) + w_ + y) & 0xffffffu; ANY(W, e) if (!(((w_ & 0xffu) + y) & 0x100u)) left += 6; }
#define EA_IDP(W) { PTR16 const uint32_t e = (k_ & 0xff0000u) + w_; ANY(W, e) }
#define EA_ILY(W) { PTR24 const uint32_t e = (w_ + y) & 0xffffffu; ANY(W, e) }
#define EA_IDL(W) { PTR24 ANY(W, w_) }
/* the same for a store: WRAM only */
#define SA_S EA_S
#define SA_D EA_D
#define SA_XLX EA_XLX
#define SA_XLY EA_XLY
#define SA_XHX EA_XHX
#define SA_XHY EA_XHY
#define ANYW(W, e) { const uint32_t e_ = (e), o_ = (e_ >> 17) == 0x3fu ? e_ - 0x7E0000u : (!(e_ & 0x400000u) && (e_ & 0xffffu) < 0x2000u) ? e_ & 0x1fffu : ~0u; \
                     if (o_ == ~0u || ((W) == 2 && (e_ & 0x1fffu) == 0x1fffu)) goto gen1; p = ram + o_; }
#define SA_IDY(W) { PTR16 ANYW(W, ((k_ & 0xff0000u) + w_ + y) & 0xffffffu) }
#define SA_IDP(W) { PTR16 ANYW(W, (k_ & 0xff0000u) + w_) }
#define SA_ILY(W) { PTR24 ANYW(W, (w_ + y) & 0xffffffu) }
#define SA_IDL(W) { PTR24 ANYW(W, w_) }

#define RD(O, M) O##8_##M: { const uint8_t *p; EA_##M(1) const uint32_t v = p[0]; DO8_##O(v); NEXT(); } \
                 O##16_##M: { const uint8_t *p; EA_##M(2) const uint32_t v = p[0] | (uint32_t)p[1] << 8; DO16_##O(v); NEXT(); }
#define RDI(O) O##8_IMM: { const uint32_t v = CUR->k; DO8_##O(v); NEXT(); } O##16_IMM: { const uint32_t v = CUR->k; DO16_##O(v); NEXT(); }
#define DO8_LDA(v) A8(v); NZ8(v)
#define DO16_LDA(v) a = v; NZ16(v)
#define DO8_LDX(v) x = v; NZ8(v)
#define DO16_LDX(v) x = v; NZ16(v)
#define DO8_LDY(v) y = v; NZ8(v)
#define DO16_LDY(v) y = v; NZ16(v)
#define DO8_AND(v) const uint32_t r = a & v; A8(r); NZ8(r)
#define DO16_AND(v) a &= v; NZ16(a)
#define DO8_ORA(v) a |= v; NZ8(a)
#define DO16_ORA(v) a |= v; NZ16(a)
#define DO8_EOR(v) a ^= v; NZ8(a)
#define DO16_EOR(v) a ^= v; NZ16(a)
#define ADD8(w) const uint32_t w1 = (w), r = (a & 0xffu) + w1 + c; cpu_set_flag_V((uint8_t)((~(a ^ w1) & (a ^ r)) >> 7 & 1u)); c = r >> 8; A8(r); NZ8(r)
#define ADD16(w) const uint32_t w1 = (w), r = a + w1 + c; cpu_set_flag_V((uint8_t)((~(a ^ w1) & (a ^ r)) >> 15 & 1u)); c = r >> 16; A16(r); NZ16(r)
#define DO8_ADC(v) ADD8(v)
#define DO16_ADC(v) ADD16(v)
#define DO8_SBC(v) ADD8(v ^ 0xffu)
#define DO16_SBC(v) ADD16(v ^ 0xffffu)
#define CMP8(q, v) const uint32_t q1 = (q) & 0xffu, r = q1 - v; c = q1 >= v; NZ8(r)
#define CMP16(q, v) const uint32_t q1 = (q), r = q1 - v; c = q1 >= v; NZ16(r)
#define DO8_CMP(v) CMP8(a, v)
#define DO16_CMP(v) CMP16(a, v)
#define DO8_CPX(v) CMP8(x, v)
#define DO16_CPX(v) CMP16(x, v)
#define DO8_CPY(v) CMP8(y, v)
#define DO16_CPY(v) CMP16(y, v)
#define ZN(z, nn) (nz = ((nn) ? 0x10000u : 0u) | ((z) ? 0u : 1u))
#define DO8_BIT(v) cpu_set_flag_V((uint8_t)(v >> 6 & 1u)); ZN(!(a & v), v & 0x80u)
#define DO16_BIT(v) cpu_set_flag_V((uint8_t)(v >> 14 & 1u)); ZN(!(a & v), v & 0x8000u)
FORMS_A(RD, LDA) FORMS_B(RD, AND) FORMS_B(RD, ORA) FORMS_B(RD, EOR) FORMS_B(RD, ADC) FORMS_B(RD, SBC) FORMS_A(RD, CMP)
RDI(LDA) RDI(AND) RDI(ORA) RDI(EOR) RDI(ADC) RDI(SBC) RDI(CMP) RDI(LDX) RDI(LDY) RDI(CPX) RDI(CPY)
BIT8_IMM: BIT16_IMM: ZN(!(a & CUR->k), nz >= 0x8000u); NEXT();   /* (Z alone) */
FORMS_X(RD, BIT) FORMS_Y(RD, LDX) FORMS_X(RD, LDY) RD(CPX, S) RD(CPX, D) RD(CPY, S) RD(CPY, D)

#define ST(O, M) O##8_##M: { uint8_t *p; SA_##M(1) p[0] = (uint8_t)V_##O; C8_EPOCH(1); NEXT(); } \
                 O##16_##M: { uint8_t *p; SA_##M(2) const uint32_t v = V_##O; p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); C8_EPOCH(2); NEXT(); }
#define V_STA a
#define V_STX x
#define V_STY y
#define V_STZ 0u
FORMS_ST(ST, STA) ST(STX, S) ST(STX, D) ST(STX, XLY) ST(STY, S) ST(STY, D) ST(STY, XLX) ST(STZ, S) ST(STZ, D) ST(STZ, XLX) ST(STZ, XHX)

#define RMW(O, M) O##8_##M: { uint8_t *p; SA_##M(1) const uint32_t v = p[0]; uint32_t r; OP8_##O; p[0] = (uint8_t)r; C8_EPOCH(1); NEXT(); } \
                  O##16_##M: { uint8_t *p; SA_##M(2) const uint32_t v = p[0] | (uint32_t)p[1] << 8; uint32_t r; OP16_##O; p[0] = (uint8_t)r; p[1] = (uint8_t)(r >> 8); C8_EPOCH(2); NEXT(); }
#define OP8_INC r = v + 1u; NZ8(r)
#define OP16_INC r = v + 1u; NZ16(r)
#define OP8_DEC r = v - 1u; NZ8(r)
#define OP16_DEC r = v - 1u; NZ16(r)
#define OP8_ASL r = v << 1; c = r >> 8; NZ8(r)
#define OP16_ASL r = v << 1; c = r >> 16; NZ16(r)
#define OP8_LSR r = v >> 1; c = v & 1u; NZ8(r)
#define OP16_LSR r = v >> 1; c = v & 1u; NZ16(r)
#define OP8_ROL r = v << 1 | c; c = r >> 8; NZ8(r)
#define OP16_ROL r = v << 1 | c; c = r >> 16; NZ16(r)
#define OP8_ROR r = v >> 1 | c << 7; c = v & 1u; NZ8(r)
#define OP16_ROR r = v >> 1 | c << 15; c = v & 1u; NZ16(r)
#define OP8_TSB r = v | a; ZN(!(a & v), nz >= 0x8000u)
#define OP16_TSB r = v | a; ZN(!(a & v), nz >= 0x8000u)
#define OP8_TRB r = v & ~a; ZN(!(a & v), nz >= 0x8000u)
#define OP16_TRB r = v & ~a; ZN(!(a & v), nz >= 0x8000u)
FORMS_RMW(RMW, INC) FORMS_RMW(RMW, DEC) FORMS_RMW(RMW, ASL) FORMS_RMW(RMW, LSR) FORMS_RMW(RMW, ROL) FORMS_RMW(RMW, ROR)
RMW(TSB, S) RMW(TSB, D) RMW(TRB, S) RMW(TRB, D)
}

#endif   /* C8_ASM */

#ifndef C8_HOST
/* Where the lean loop would call jit816_run, with its contract: the
 * instructions run (0: none, interpret one step), pc and g_jit816_prev set. */
static C8_STEP_FN __attribute__((noinline)) uint32_t c8_run(CpuState *cpu, Interp816 *in, uint32_t pc24, long room) {
    s_jit_cpu = cpu; s_jit_in = in;
    if (s_c8_depth == kC8Depth) return 0;
    if (room <= 8 * kC8Run || cpu_flag_D() || !cpu_wram_store_plain()) return 0;
    if (!s_c8_n) { uint32_t u; c8_core(0, &u, &u); s_c8_full = true; }
    if (s_c8_full || C8_FAST() != s_c8_memsel) {
        if (s_c8_depth) return 0;   /* (a run inside another's step: its lists are in use) */
        c8_flush();
    }
    bridge_jit_event_update();
    if (C8_EVENT <= g_master_cycles) return 0;
    const uint32_t i = c8_start(pc24);
    if (!i) return 0;
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
    uint32_t to, last;
    s_c8_depth++;
    const uint32_t n = c8_core(i, &to, &last);
    s_c8_depth--;
    if (!n) return 0;
    { const uint64_t now = C8_EVENT - (uint64_t)s_c8_left, d = now - g_master_cycles;
      g_master_cycles = now; g_coprocessor_master_cycles = now; s_apu_pending_master += d; }
    in->pc = (uint16_t)to; g_jit816_prev = last;
    g_c8_stats[3]++; g_c8_stats[4] += n;
    return n;
}
#endif
