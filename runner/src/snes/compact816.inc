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
 * pointer. The handlers are assembly (compact816_core.S) and exist for
 * the plain cases only; a hardware register known in advance is one access
 * (c8_reg). Anything else -- an address that turns out not to be plain, a
 * rare instruction -- is one step of the reference interpreter (c8_step), whole,
 * with nothing of the instruction done before: such a case can be slow, not
 * different.
 *
 * Exactness is translated code's (jit816.inc), with Tier 1's rules at a
 * transfer (t1_bind.inc): it leaves after the instruction that uses up the
 * time before the event; a transfer that is not forward asks the lean loop's
 * progress rule; a return past the run's limit is not made; the last pc is
 * left as they leave it.
 *
 * Compiled also for a test (tools/n64/compact/cp_test.c), which gives the
 * C8_* names below its own meanings. */
#ifndef SNESRECOMP_COMPACT_RAM
#define SNESRECOMP_COMPACT_RAM 0   /* 1: lists for code in RAM too (with SNESRECOMP_COMPACT_LOOP) */
#endif
#ifndef SNESRECOMP_COMPACT_FILL
#define SNESRECOMP_COMPACT_FILL 0   /* 1: a loop that fills WRAM does its laps at once */
#endif
#define C8_RAM_FN(name) __attribute__((section(".text.c8ram." #name)))   /* (not among the handlers: their places would move) */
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
#define C8_WAITED(f, k, n) ((void)0)
#define C8_FILLED(f, k, n, kind) ((void)0)
#define C8_IS_HEAD(t) c8_is_head(t)
#define C8_NOT_AHEAD() (BRIDGE_LEAN_EVENT_RESET(), bridge_jit_event_update(), s_c8_left = (int64_t)(C8_EVENT - g_master_cycles))
#define C8_PORT_HEAD(pc, to) c8_port_head(pc, to)
#define C8_POLLED() (s_step_port_mask = 0)   /* (the run goes on: nothing for the port-poll learner) */
#define C8_FN __attribute__((section(".text.compact")))
#define C8_STEP_FN __attribute__((section(".text.compact.step")))   /* (beside the handlers) */
#define C8_BSS
static int64_t s_c8_left;
#endif

/* A hardware register's access made without the reference interpreter's step:
 * c8_step's bookkeeping round the access itself. fetch: the instruction's
 * clocks before it. k: the entry's operand (C8_REG_*). */
enum { C8_REG_WR = 1u << 31, C8_REG_WORD = 1 << 30, C8_REG_LONG = 1 << 29, C8_REG_OP = 26 };   /* bits 26-28: what it moves, from here; 0: a step */
enum { C8_R_NONE, C8_R_A, C8_R_X, C8_R_Y, C8_R_Z };

/* The handlers are assembly (compact816_core.S), with the c8h_* functions below. */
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
C8Op s_c8_ops[kC8Ops] C8_BSS __attribute__((aligned(16)));
uint32_t s_c8_key[kC8Ops] C8_BSS;
static uint16_t s_c8_hash[kC8Hash] C8_BSS;   /* (0: empty; entry 0 is not used) */
typedef struct { uint32_t key, op; } C8Ret;
C8Ret s_c8_ret[kC8Ret] C8_BSS;
/* A context, in the key's top byte: M, X, D's kind (0: D is 0; 1: its low
 * byte is 0; 2: it is not) and the data bank. */
typedef struct { uint8_t mx, dk, db; } C8Ctx;
static C8Ctx s_c8_ctx[256];
static uint32_t s_c8_nctx, s_c8_n;
uint8_t s_c8_memsel;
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
C8H s_c8_hx[CH_N];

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
    /* (the mask is of an address's low five bits: other loops share them) */
    if ((s_port_head_mask >> (t & 31u)) & 1u) for (unsigned i = 0; i < 8; i++) if (s_port_heads[i] == t) return 0;
#endif
    const uint32_t fp = (t * 0x9E3779B1u) ^ (uint32_t)(uint16_t)a ^ ((uint32_t)(uint16_t)x << 8) ^ ((uint32_t)(uint16_t)y << 16);
    BridgeLeanBack *const sl = &s_lean_back[(t ^ (t >> 4)) & 15u];
    if (sl->fp != fp) { sl->fp = fp; sl->n = 0; return 1; }
    if (sl->n < (uint32_t)SNESRECOMP_LEAN_BACK_LAPS) { sl->n++; return 1; }
#endif
    return 0;
}
static bool s_c8_poll;   /* the step is a poll c8h_port knows: a sound port's read does not end the slice */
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
#if SNESRECOMP_JIT_IO_KEEP_EVENT
    /* (a port's read that did not walk the beam, SNESRECOMP_PORT_READ_NO_WALK,
     * drops the lean loop's event alone: kept, as JIT_IO_END keeps the two) */
    if (s_c8_poll && !s_lean_event && be_ && s_beam_next_event == be_ && !g_snes->inIrq && g_master_cycles < be_) s_lean_event = le_;
#endif
    JIT_IO_END(s_c8_poll || (adr != ~0u && jit_io_quiet(adr, wr)));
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
#if SNESRECOMP_JIT_IO_KEEP_EVENT
    /* (a port's read that did not walk the beam, SNESRECOMP_PORT_READ_NO_WALK,
     * drops the lean loop's event alone: kept, as JIT_IO_END keeps the two) */
    if (s_c8_poll && !s_lean_event && be_ && s_beam_next_event == be_ && !g_snes->inIrq && g_master_cycles < be_) s_lean_event = le_;
#endif
    JIT_IO_END(s_c8_poll || (jit_io_quiet(adr, (int)wr) && (!(k & C8_REG_WORD) || jit_io_quiet(adr + 1u, (int)wr))));
    if (!s_lean_event) { bridge_lean_settle_here(s_jit_cpu); bridge_jit_event_update(); }
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
    return v;
}
/* How long $4212's bits in mask surely stay as they were just read: the least
 * work (s_c8_left's clocks) after which the beam, walked to that point, can
 * show another value. The beam stands where that read found it. */
static C8_FN __attribute__((noinline)) uint32_t c8_hv_work(uint32_t mask) {
    const Snes *const s = g_snes;
    const uint32_t h = s->hPos, v = s->vPos;
    uint32_t t = ~0u, d;
    if (mask & 0x80u) { d = snes_master_clocks_until_line(s, v >= 225u ? 0u : 225u); if (d < t) t = d; }
    if (mask & 0x40u) { d = (h < 1024u ? 1024u : 1364u) - h; if (d < t) t = d; }
    if (mask & 1u) { d = s->autoJoyTimer ? s->autoJoyTimer : snes_master_clocks_until_line(s, 225u); if (d < t) t = d; }
    if (t == ~0u) return 0;
    const uint64_t e = s->beamMasterLast + t, c = g_master_cycles;
    if (e <= c) return 0;
    const uint64_t w = bridge_jit_event_calc(e, c);
    return w > c ? (uint32_t)(w - c) : 0;
}
/* A wait for the sound CPU is known by its branch: the port-poll replay is
 * told, for when no run can be made here (an interrupt latched and masked).
 * Its learner would not find it: it goes by runs that leave after the read.
 * And the laps that asked the progress rule at the read (to) do not count:
 * the lean loop has to make one itself to come to the branch. */
static C8_FN __attribute__((noinline)) void c8_port_head(uint32_t pc, uint32_t to) {
#if SNESRECOMP_PORT_POLL_REPLAY
    s_lean_back[(to ^ (to >> 4)) & 15u].n = 0;
    for (unsigned i = 0; i < 8; i++) if (s_port_heads[i] == pc) return;
    bridge_port_poll_new(s_port_head_next & 7u);
    s_port_heads[s_port_head_next++ & 7u] = pc; s_port_head_mask |= 1u << (pc & 31u);
#else
    (void)pc; (void)to;
#endif
}
/* A poll of the sound ports in mask was just made. The sound CPU runs ahead
 * while the 65816 does nothing but poll, to its first change of one of them
 * or to the lean loop's next event: the least work before a poll can find
 * another value, or ~0: it cannot run ahead now. */
static C8_FN __attribute__((noinline)) uint32_t c8_port_work(uint32_t mask) {
#if SNESRECOMP_PORT_POLL_AHEAD
    extern bool rtl_apu_run_ahead(uint64_t bound, uint8_t mask, const uint8_t val[4], uint64_t *quiet);
    extern int rtl_apu_ports_peek(uint8_t out[4]);
    const uint64_t c = g_master_cycles, bound = s_lean_event;
    uint8_t val[4];
    uint64_t quiet = 0;
    if (bound <= c || g_snes->inIrq || !rtl_apu_ports_peek(val)) return ~0u;
    for (uint64_t q; quiet < bound && rtl_apu_run_ahead(bound, (uint8_t)mask, val, &q) && q > quiet;) quiet = q;   /* (at most 4,096 SPC cycles a call) */
    if (!quiet) return ~0u;
    if (quiet <= c) return 0;
    const uint64_t w = bridge_jit_event_calc(quiet, c);
    return w > c ? (uint32_t)(w - c) : 0;
#else
    (void)mask; return ~0u;
#endif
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
#if SNESRECOMP_COMPACT_RAM
/* Is a fixed store of w bytes, to WRAM at host address v, one that could
 * reach the list made from key on? */
static inline bool c8_ram_near(uint32_t key, uint32_t v, uint32_t w) {
    const uint32_t t = v - C8_K(C8_RAM), a = c8_wram(key & 0xffffffu);
    return t + w > a && t < a + 4u * kC8List + 4u;
}
/* (one more caller for the clocks of an access, not four: with four, GCC puts
 * them into bridge_reg_read and bridge_bus_write another way, 180 bytes more,
 * and Pitfall's uploads took 6 ms more) */
static C8_RAM_FN(speed) __attribute__((noinline)) uint32_t c8_ram_speed(uint32_t a) { return C8_SPEED(a); }
#define C8_MAY(x) (stop |= ram && (x))
#define C8_STOP (ram && stop)
#else
#define C8_MAY(x) ((void)0)
#define C8_STOP false
#endif
#if SNESRECOMP_COMPACT_RAM   /* (ram, a constant: a list of code in RAM, c8_ram_start's) */
static inline __attribute__((always_inline)) uint32_t c8_make_in(uint32_t key, const bool ram) {
#define C8_COST(a) (ram ? c8_ram_speed(a) : C8_SPEED(a))
#define C8_CODE(a) (ram ? c8_wram(a) != ~0u && ((a) & 0xffffu) >= (key & 0xffffu) : c8_rom(a))
#define C8_NAMED !ram
    bool stop = false;   /* (the code after this instruction may not be what it was: the list ends) */
#else
static C8_FN __attribute__((noinline)) uint32_t c8_make(uint32_t key) {
#define C8_COST(a) C8_SPEED(a)
#define C8_CODE(a) c8_rom(a)
#define C8_NAMED true
#endif
    if (!C8_CODE(key)) return 0;
    if (s_c8_n + kC8Room > kC8Lists) { s_c8_full = true; return 0; }
    const uint32_t first = s_c8_n, bank = key & 0xff0000u;
    uint32_t cx = key & 0xff000000u, pc = key & 0xffffu;
    C8Ctx c = s_c8_ctx[key >> 24];
    g_c8_stats[0]++;
    enum { IN_RUN, ENDS_RUN, APART };   /* an entry in a run; its last; one outside any (it needs the clock, or is no instruction) */
    uint8_t part[kC8Room];
    for (int n = 0;; n++) {
        const uint32_t a = bank | pc, k = cx | a;
        if (n && (n >= kC8List || !C8_CODE(a) || C8_STOP || (C8_NAMED && c8_find(k)))) {   /* another list goes on */
            part[s_c8_n - first] = APART; c8_emit(c8_rom(a) ? s_c8_hx[CH_LINK] : s_c8_hx[CH_EXIT], 0, 1, k, false);
            break;
        }
        const bool mf = c.mx & 2, xf = c.mx & 1;
        const uint32_t opc = c8_byte(a);
        JitOp o = jit_decode((uint8_t)opc);
        const bool byte = jit_op_x(o.op) ? xf : mf;
        const uint32_t len = (uint32_t)c8_len(o, byte);
#define C8E(h, clk, v) (part[s_c8_n - first] = IN_RUN, c8_emit(h, clk, v, k, C8_NAMED))
#define C8X(h, clk, v) (part[s_c8_n - first] = (h) <= CH_EXIT ? APART : (h) == CH_LINK || (h) == CH_RET || (h) == CH_RTL || (h) == CH_PLB ? ENDS_RUN : IN_RUN, c8_emit(s_c8_hx[h], clk, v, k, C8_NAMED))
        if (!C8_CODE(bank | ((pc + len - 1u) & 0xffffu))) { C8X(CH_EXIT, 0, 0); break; }   /* (it runs past the end of its bank) */
        if (o.op == JO_NONE) {
            /* (no form here: an instruction the lean loop runs is a single step, the rest is its or the big loop's) */
            if (opc == 0x82 && c8_rom(c8_target(a))) { C8X(CH_LINK, C8_COST(a) * 3u + 6u, 0); break; }
            if ((opc == 0x44 || opc == 0x54) && c8_rom(bank | ((pc + 2u) & 0xffffu))) { C8X(CH_MOVE, 0, c8_byte(bank | ((pc + 1u) & 0xffffu)) | c8_byte(bank | ((pc + 2u) & 0xffffu)) << 16); break; }
            if (opc == 0xd4 || opc == 0xf4 || opc == 0x62) { C8X(CH_GEN, 0, ~0u); C8_MAY(true); pc = (pc + (opc == 0xd4 ? 2u : 3u)) & 0xffffu; continue; }
            if (opc == 0xfc || opc == 0x7c || opc == 0x6c || opc == 0xdc) { C8X(CH_GENX, 0, 1); break; }
            C8X(CH_EXIT, 0, 0); break;
        }
        const uint32_t at = pc, b1 = C8B(1), b2 = C8B(2), b3 = C8B(3);
        uint32_t fetch = 0;
        for (uint32_t b = 0; b < len; b++) fetch += C8_COST(bank | ((pc + b) & 0xffffu));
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
                else if (wo == ~0u && same && !st && !rmw && C8_PAGE(ad)) { m = CM_S; v = C8_K(C8_PAGE(ad) + (ad & 0x1fffu)); bus = C8_COST(ad) * acc; }
                else if (wo == ~0u && !rmw) {
                    reg = ad;
                    /* (cyclesPerOpcode counts nothing but the bus for these) */
                    const uint32_t r = d == CO_STA || d == CO_LDA ? C8_R_A : d == CO_STX || d == CO_LDX ? C8_R_X : d == CO_STY || d == CO_LDY ? C8_R_Y : d == CO_STZ ? C8_R_Z : C8_R_NONE;
                    const bool hw = !(ad & 0x400000u) && (ad & 0xffffu) >= 0x2100u && (ad & 0xffffu) + w <= 0x6000u;
                    if (r && hw) reg |= r << C8_REG_OP | (byte ? 0 : C8_REG_WORD) | (o.mode == JM_AL ? C8_REG_LONG : 0);
                    else if (!byte) reg = ~0u;
                }
            } else if (o.mode == JM_DP) { m = CM_D; v = b1; bus = 8u * acc; if (c.dk == 2) cyc++, ptr = 0; }
            else if (o.mode == JM_ABX || o.mode == JM_ABY || o.mode == JM_ALX || (!c.dk && dp)) {
                const uint32_t ad = dp ? b1 : o.mode == JM_ALX ? abs | b3 << 16 : dba | abs;
                const bool y = o.mode == JM_ABY || o.mode == JM_DPY, ab = o.mode == JM_ABX || o.mode == JM_ABY;
                const bool cr = ab && !st && !rmw;   /* the read penalty: a page crossed, or a 16-bit index */
                const uint32_t wo = c8_wram(ad);
                if (wo != ~0u) { m = (ad >= 0x7E0000u && ad < 0x800000u) ? CM_XHX : CM_XLX; v = wo; bus = 8u * acc; }
                else if (!st && !rmw && c8_rom(ad)) { m = CM_XRX; v = ad; bus = C8_COST(ad) * acc; }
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
            if (!st && !rmw && (o.mode == JM_ABS || o.mode == JM_AL)) {   /* a wait for the sound CPU: a port's read and a branch back to it */
                const uint32_t ad = o.mode == JM_AL ? abs | b3 << 16 : dba | abs, br = bank | ((pc + len) & 0xffffu);
                if (!(ad & 0x400000u) && (ad & 0xffffu) >= 0x2140u && (ad & 0xffffu) < 0x2180u && (ad & 3u) + w <= 4u &&
                    c8_rom(br) && c8_rom(br + 1u) && (c8_byte(br) & 0x1fu) == 0x10u && c8_target(br) == a) {
                    C8X(CH_PORT, 0, (w == 1 ? 1u : 3u) << (ad & 3u) | (fetch + 6u * w) << 8);
                    pc = (pc + len) & 0xffffu; continue;
                }
            }
            const uint32_t h = s_c8_hop[d][byte][m];
            const uint32_t ac = len + acc + ptr;
            C8_MAY(m == CM_GEN || !h || ((st || rmw) && (m != CM_S || c8_ram_near(key, v, w))));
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
        C8_MAY((h == CH_PHP || h == CH_PHK || h == CH_PHD || (h >= CH_PHA8 && h <= CH_PHY8 + 1)) && c8_wram(key) < 0x2000u);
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
#if SNESRECOMP_COMPACT_RAM
static C8_FN __attribute__((noinline)) uint32_t c8_make(uint32_t key) { return c8_make_in(key, false); }
#endif
#undef C8_CODE
#undef C8_COST
#undef C8_NAMED
#undef C8_MAY
#undef C8_STOP
static C8_FN uint32_t c8_get(uint32_t key) {
    const uint32_t i = c8_find(key);
    return i ? i : c8_make(key);
}
/* A link entry's first time: the entry it goes to is found or made, and it
 * becomes the branch, jump or call it stands for. False: no room (the run
 * leaves before it). */
#if SNESRECOMP_COMPACT_FILL
static bool c8_fill_is(const C8Op *op);
#endif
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
#if SNESRECOMP_COMPACT_FILL
    if (loop && c8_fill_is(op)) op->h = s_c8_hx[CH_FILL];
#endif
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

#if SNESRECOMP_COMPACT_RAM
/* Code in RAM (docs/n64/CODE_SIZE.md, "Code in RAM"). Its lists are made as
 * ROM's, and the bytes a list was made from are kept beside it. Their entries
 * are in no hash and no return table, so control comes into one only here,
 * after those bytes, from where it comes in to the list's end, have been
 * compared with RAM. Within a list nothing changes them: it ends after an
 * instruction that might (c8_make_in's C8_MAY), and what else writes RAM does
 * it between runs. A transfer to code in RAM leaves the run. Making a list
 * costs many entries' worth of what it saves: at most one is made for each
 * kC8RamPrice times code in RAM is reached, after the first few (debt), so
 * that code which is different each time, or has too many places to come in,
 * is mostly stepped. */
enum { kC8Rams = 32, kC8RamPrice = 16, kC8RamDebt = 64 * kC8RamPrice };
typedef struct { uint32_t first, n, at, len; uint32_t was[kC8List + 2]; } C8Ram;   /* at: WRAM's offset; was: the bytes, as RAM has them within a word */
/* All its state, in one block of the data cache's size: what lies after it
 * keeps its place in the cache (moved, Pitfall's uploads took 2 ms more). */
static union {
    struct {
        uint32_t n, last, next, debt, flush, stats[4];   /* flush: the lists' count of flushes, plus 1; stats: entered, made, made again, left to steps */
        C8Ram r[kC8Rams];
    };
    uint8_t whole[8192];
} s_c8_ram;
_Static_assert(sizeof s_c8_ram == 8192, "the data cache's size");
#define s_c8_rams s_c8_ram.r
static inline bool c8_ram_same(const C8Ram *r, uint32_t from) {
    typedef uint32_t __attribute__((may_alias)) W;
    const uint8_t *p = C8_RAM + from, *q = (const uint8_t *)r->was + (r->at & 3u) + (from - r->at), *const e = C8_RAM + r->at + r->len;
    for (; ((uintptr_t)p & 3u) && p < e; p++, q++) if (*p != *q) return false;
    for (; e - p >= 4; p += 4, q += 4) if (*(const W *)p != *(const W *)q) return false;
    for (; p < e; p++, q++) if (*p != *q) return false;
    return true;
}
static C8_RAM_FN(make) __attribute__((noinline, cold)) bool c8_ram_make(C8Ram *r, uint32_t key) {
    const uint32_t end = s_c8_n;
    s_c8_n = r->first;   /* (in its own room) */
    const uint32_t i = c8_make_in(key, true), n = s_c8_n - r->first;
    s_c8_n = end;
    if (!i) { r->n = 0; return false; }
    /* the instructions: to the entry that only ends the list, or a call's second */
    uint32_t last = n;
    while (last > 1 && (s_c8_key[i + last - 1u] == ~0u || (!s_c8_ops[i + last - 1u].clk && s_c8_ops[i + last - 1u].k == 1u && s_c8_ops[i + last - 1u].h == s_c8_hx[CH_EXIT]))) last--;
    const uint32_t a = key & 0xffffffu, z = s_c8_key[i + last - 1u];
    const JitOp o = jit_decode((uint8_t)c8_byte(z & 0xffffffu));
    const uint32_t mx = s_c8_ctx[z >> 24].mx;
    uint32_t len = (z - a & 0xffffu) + (o.op == JO_NONE ? 4u : (uint32_t)c8_len(o, jit_op_x(o.op) ? mx & 1u : mx & 2u));
    r->n = last; r->at = c8_wram(a);
    if (r->at + len > 0x20000u) len = 0x20000u - r->at;
    r->len = len;
    memcpy((uint8_t *)r->was + (r->at & 3u), C8_RAM + r->at, len);
    return true;
}
static C8_RAM_FN(entry) uint32_t c8_ram_entry(uint32_t pc24);
/* Before c8_run at pc24, code in RAM: the entry for it, compared, is left
 * where c8_start looks first, so c8_run is the same as without this. 0: a
 * single step. (Not inside another run's step, whose list could be the one
 * made again. And if c8_run flushes the lists, it finds none, and steps.) */
static C8_RAM_FN(start) __attribute__((noinline)) uint32_t c8_ram_start(uint32_t pc24) {
    return s_c8_resume = s_c8_depth || !s_c8_n || s_c8_full || C8_FAST() != s_c8_memsel ? 0 : c8_ram_entry(pc24);
}
static uint32_t c8_ram_entry(uint32_t pc24) {
    if (s_c8_ram.flush != g_c8_stats[2] + 1u) { s_c8_ram.flush = g_c8_stats[2] + 1u; s_c8_ram.n = s_c8_ram.last = s_c8_ram.next = 0; }
    const uint32_t cx = c8_ctx_of(cpu_mx(), cpu_D(), cpu_DB()), a = pc24 & 0xffffffu, key = cx | a;
    if (cx == ~0u || c8_wram(a) == ~0u) return 0;
    if (s_c8_ram.debt) s_c8_ram.debt--;
    C8Ram *r = NULL;
    for (uint32_t c = 0, i = s_c8_ram.last; c < s_c8_ram.n; c++, i = i + 1u < s_c8_ram.n ? i + 1u : 0) {
        const C8Ram *const t = &s_c8_rams[i];
        if (!t->n) continue;
        const uint32_t d = a - (s_c8_key[t->first] & 0xffffffu);
        if (d >= t->len) continue;
        for (uint32_t e = t->first; e < t->first + t->n; e++) if (s_c8_key[e] == key) {
            s_c8_ram.last = i; r = &s_c8_rams[i];
            if (c8_ram_same(r, r->at + d)) { s_c8_ram.stats[0]++; return e; }
            break;
        }
        if (r) break;
    }
    if (s_c8_ram.debt > kC8RamDebt) { s_c8_ram.stats[3]++; return 0; }
    s_c8_ram.debt += kC8RamPrice;
    if (r) s_c8_ram.stats[2]++;   /* (changed since) */
    else {
        if (s_c8_ram.n < kC8Rams) {
            if (s_c8_n + kC8Room > kC8Lists) { s_c8_full = true; return 0; }
            s_c8_ram.last = s_c8_ram.n++; r = &s_c8_rams[s_c8_ram.last];
            r->first = s_c8_n; s_c8_n += kC8Room;
        } else { s_c8_ram.last = s_c8_ram.next; s_c8_ram.next = (s_c8_ram.next + 1u) % kC8Rams; r = &s_c8_rams[s_c8_ram.last]; }
        s_c8_ram.stats[1]++;
    }
    return c8_ram_make(r, key) ? r->first : 0;
}
#endif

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
/* A wait on $4212: LDA $4212, then a test of the byte (BIT or AND with a
 * constant, LSR, or none), then a branch back to the LDA. v is what the LDA
 * at op, c clocks long, has just read. A lap does nothing but take its
 * clocks, always as many, and only the bits tested decide whether there is
 * another. So the clock is taken at once to the start of the first LDA that
 * can find them changed, or of the last one before the event if that is
 * sooner; true: the caller makes that read, which sets A and the flags. (Not
 * past it: the loop can be left at its branch, and the bits that are not
 * tested must be right there too.) */
static C8_STEP_FN __attribute__((noinline)) bool c8h_wait(C8Frame *f, const C8Op *op, uint32_t v, uint32_t c, uint32_t len) {
    if ((uint32_t)(op - s_c8_ops) >= kC8Lists) return false;   /* (a slow copy: the event is near) */
    const uint32_t a = KEY(op) & 0xffffffu, bank = a & 0xff0000u;
    uint32_t pc = bank | ((a + len) & 0xffffu), mask = 0xffu, n = 1, nmask = 0x80u, cmask = 0;
    const uint32_t t = c8_byte(pc);
    if (t == 0x89u || t == 0x29u) {
        mask = c8_byte(bank | ((pc + 1u) & 0xffffu)); if (t == 0x29u) nmask = mask & 0x80u;
        pc = bank | ((pc + 2u) & 0xffffu); n = 2;
    } else if (t == 0x4au) { nmask = 0; cmask = 1; pc = bank | ((pc + 1u) & 0xffffu); n = 2; }
    const uint32_t b = c8_byte(pc);
    bool on;   /* does the branch go back? */
    if (b == 0xf0u || b == 0xd0u) on = !(v & mask & ~cmask) == (b == 0xf0u);
    else if (b == 0x10u) mask = nmask, on = !(v & mask); else if (b == 0x30u) mask = nmask, on = v & mask;
    else if ((b == 0x90u || b == 0xb0u) && cmask) mask = cmask, on = !(v & 1u) == (b == 0x90u);
    else return false;
    if (!on || c8_target(pc) != a) return false;
    const C8Op *const br = op + n;
    if (!br->clk || (KEY(br) & 0xffffffu) != pc) return false;   /* (another list goes on in between) */
    const uint32_t lap = c + op[1].clk + 6u;   /* (6: the branch taken) */
    if (s_c8_left <= (int64_t)(lap - c)) return false;
    const uint32_t w = c8_hv_work(mask);
    const int64_t by_left = (s_c8_left + c - 1) / lap; const uint32_t by_bits = (w + c - 1u) / lap + 1u;
    const uint32_t k = by_left < by_bits ? (uint32_t)by_left : by_bits;
    if (cmask) cpu_set_flag_C(v & 1u);   /* (the LSRs: bit 0 is watched too) */
    C8_WAITED(f, k, n + 1u);
    s_c8_left -= (int64_t)k * lap - c;
    f->n8 += 8u * k * (n + 1u);
    return true;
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
        const uint32_t fetch = n * C8_SPEED(k & 0xffffffu);
        const uint32_t latch = lb << 8 | (n == 4u ? adr >> 16 & 0xffu : adr >> 8 & 0xffu);
        v = c8_reg(adr, v, fetch, latch);
        if (r == C8_R_A && (adr & (C8_REG_WR | C8_REG_WORD | 0xffffu)) == 0x4212u && c8h_wait(f, op, v & 0xffu, fetch + 6u, n)) v = c8_reg(adr, v, fetch, latch);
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
#if SNESRECOMP_COMPACT_FILL
/* Fills (docs/n64/CODE_SIZE.md, "Fills as one entry"). A short loop that does
 * nothing but store one value at a fixed step is known by its closing branch
 * (c8_link): that entry gets CH_FILL, the others stay as they are. When the
 * branch is taken, c8h_fill does at once as many whole laps as surely go
 * round again, end before the event and write plain WRAM, all but one: that
 * one is run by its entries, so A, the flags and the way out are theirs. */
typedef struct {
    uint32_t len, lap, step, down, y, mask, lo, hi, test;   /* len: instructions; lap: clocks; step, down: the index's, a lap; lo to hi: the index's values, test after the lap's start, that go round again */
    uint32_t n; struct { uint32_t base, w, v; } st[4];   /* the stores: base: with the index at the lap's start; v: the value, or ~0: A */
} C8Fill;
/* Is op, a branch or jump back, linked, such a loop's end? */
static C8_RAM_FN(fill_look) __attribute__((noinline)) bool c8_fill_look(const C8Op *op, C8Fill *l) {
    enum { kMax = 16 };
    const C8Op *const t = C8_OP(op->k);
    const uint32_t key = s_c8_key[op - s_c8_ops], cx = key & 0xff000000u, bank = key & 0xff0000u;
    if (t >= op || op - t >= kMax || (uint32_t)(op - s_c8_ops) >= kC8Lists) return false;
    const C8Ctx c = s_c8_ctx[key >> 24];
    const uint32_t w = c.mx & 2 ? 1u : 2u, iw = c.mx & 1 ? 1u : 2u, mask = iw == 1 ? 0xffu : 0xffffu;
    uint32_t pc = s_c8_key[t - s_c8_ops] & 0xffffu, imm = ~0u, end = 0, tested = ~0u;
    int reg = -1, dir = 0, test = -1;   /* test: the branch that goes round again, whichever way it is written */
    uint32_t off = 0;                   /* the index's steps so far */
    enum { NO, STEP, CMP } last = NO, by = NO;   /* what set the flags last; and before the test */
    *l = (C8Fill){ .len = (uint32_t)(op - t) + 1u, .lap = t->clk, .mask = mask };
#define REG(r) do { if (reg >= 0 && reg != (r)) return false; reg = (r); } while (0)
    for (const C8Op *o = t;; o++) {
        if (s_c8_key[o - s_c8_ops] != (cx | bank | pc) || !o->clk || o->h == s_c8_hx[CH_GEN] || (o != op && o->h == s_c8_hx[CH_LINK])) return false;
        const uint32_t b = c8_byte(bank | pc), b1 = c8_byte(bank | ((pc + 1u) & 0xffffu)), b2 = c8_byte(bank | ((pc + 2u) & 0xffffu));
        uint32_t len = 1, base = ~0u; int ix = 0;
        if (o == op) {
            if (b == 0x80u) { if (test < 0) return false; }
            else if (test >= 0) return false;
            else { test = (int)b; tested = off; by = last; l->lap += 6u; }   /* (6: the branch taken) */
            break;
        }
        switch (b) {
        case 0xa9: if (l->n) return false; len = 1u + w; imm = w == 1 ? b1 : b1 | b2 << 8; last = NO; break;
        case 0xe0: case 0xc0: if (test >= 0) return false; REG(b == 0xc0u); end = iw == 1 ? b1 : b1 | b2 << 8; len = 1u + iw; last = CMP; break;
        case 0xe8: case 0xc8: case 0xca: case 0x88: {
            const int d = b == 0xe8u || b == 0xc8u ? 1 : -1;
            REG(b == 0xc8u || b == 0x88u);
            if (dir && dir != d) return false;
            dir = d; off++; if (test < 0) end = 0; last = STEP; break; }
        case 0x9d: case 0x9e: base = b1 | b2 << 8 | (uint32_t)c.db << 16; len = 3; break;
        case 0x99: base = b1 | b2 << 8 | (uint32_t)c.db << 16; len = 3; ix = 1; break;
        case 0x9f: base = b1 | b2 << 8 | c8_byte(bank | ((pc + 3u) & 0xffffu)) << 16; len = 4; break;
        case 0x95: case 0x74: if (c.dk) return false; base = b1; len = 2; break;
        case 0x90: case 0xb0: case 0xd0: case 0xf0: case 0x10: case 0x30:   /* the way out */
            if (test >= 0 || b1 >= 0x80u || pc + 2u + b1 <= (key & 0xffffu)) return false;
            test = (int)(b ^ 0x20u); tested = off; by = last; l->lap += o[1].clk; len = 2; last = NO;
            break;
        default: return false;
        }
        if (base != ~0u) {
            REG(ix);
            if (l->n == 4u) return false;
            l->st[l->n].base = base; l->st[l->n].w = off;   /* (the steps before it, until the direction is known) */
            l->st[l->n].v = b == 0x9eu || b == 0x74u ? 0 : imm; l->n++;
        }
        pc = (pc + len) & 0xffffu;
    }
#undef REG
    if (!l->n || !off || !dir) return false;
    for (uint32_t i = 0; i < l->n; i++) { l->st[i].base += dir > 0 ? l->st[i].w : 0u - l->st[i].w; l->st[i].w = w; }
    l->step = off; l->down = dir < 0; l->y = (uint32_t)reg; l->test = tested;
    const uint32_t half = (mask + 1u) >> 1;
    l->lo = 0; l->hi = mask;
    if (by != (test == 0xd0 ? by == NO ? CMP : by : test == 0x90 || test == 0xb0 ? CMP : STEP)) return false;
    switch (test) {
    case 0x90: if (!end) return false; l->hi = end - 1u; break;          /* below end */
    case 0xb0: l->lo = end; break;                                       /* end or above */
    case 0xd0: if (dir > 0) { if (end) l->hi = end - 1u; else l->lo = 1; } else { if (end == mask) return false; l->lo = end + 1u; } break;   /* not end: on the side it comes from */
    case 0x10: l->hi = half - 1u; break;
    case 0x30: l->lo = half; break;
    default: return false;
    }
    return true;
}
#ifndef C8_HOST
static inline bool c8_is_head(uint32_t t) {   /* (c8_back's first test) */
    if (s_port_head_mask >> (t & 31u) & 1u) for (unsigned i = 0; i < 8; i++) if (s_port_heads[i] == t) return true;
    return false;
}
#endif
static C8_RAM_FN(fill_is) __attribute__((noinline)) bool c8_fill_is(const C8Op *op) { C8Fill l; return c8_fill_look(op, &l); }
C8_RAM_FN(fill) __attribute__((used)) int c8h_fill(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    C8Fill l;
    const uint32_t b = c8_byte(KEY(op) & 0xffffffu);
    if ((b & 0x1fu) == 0x10u) {
        const uint32_t sel = b >> 6, z = !(cpu_nz() & 0xffffu), n = cpu_nz() >= 0x8000u;
        if ((sel == 0 ? n : sel == 1 ? cpu_flag_V() : sel == 2 ? cpu_flag_C() : z) != (b >> 5 & 1u)) return C8_ENTER;
        f->left -= 6;
    }
    const uint32_t to = KEY(C8_OP(op->k)) & 0xffffffu;
    if (f->left <= 0 || C8_IS_HEAD(to) || !c8_fill_look(op, &l)) return c8h_back(f);
    const uint32_t x = (l.y ? cpu_Y() : cpu_X()) & l.mask, done = (f->n8 + (uint32_t)((const char *)f->ip - (const char *)f->seg)) >> 3;
    /* the laps whose tests all go round again; all but one of them (so the index stays in its range, too) */
    uint32_t k;
    if (!l.down) {
        const uint32_t t = x + l.test;
        if (t < l.lo || t > l.hi) return c8h_back(f);
        k = (l.hi - t) / l.step + 1u;
    } else {
        if (x < l.test || x - l.test < l.lo || x - l.test > l.hi) return c8h_back(f);
        k = (x - l.test - l.lo) / l.step + 1u;
    }
    if (k) k--;
    /* (and time for the one after them, whole: until it has run, the flags are from before) */
    if ((uint64_t)(k + 1u) * l.lap >= (uint64_t)f->left) { k = (uint32_t)((f->left - 1) / l.lap); if (k) k--; }
    if (done >= kC8Run) return c8h_back(f);
    if (k * l.len > kC8Run - done) k = (kC8Run - done) / l.len;
    if (k * l.len < 16u) return c8h_back(f);   /* (not worth it; and c8h_back asks no progress rule for the first few) */
    const uint32_t run = (k - 1u) * l.step;
    uint8_t *p[4];
    for (uint32_t i = 0; i < l.n; i++) {
        const uint32_t a = l.st[i].base + x, lo = l.down ? a - run : a, wo = c8_wram(lo);
        if (wo == ~0u || c8_wram(lo + run + l.st[i].w - 1u) != wo + run + l.st[i].w - 1u) return c8h_back(f);
        p[i] = C8_RAM + c8_wram(a);
    }
    const int32_t s = l.down ? -(int32_t)l.step : (int32_t)l.step;
    const uint32_t w = l.st[0].w, ac = cpu_A();
    for (uint32_t i = 0; i < l.n; i++) if (l.st[i].v == ~0u) l.st[i].v = ac;
    if (l.n == 1) {
        uint8_t *d = p[0]; const uint8_t v0 = (uint8_t)l.st[0].v, v1 = (uint8_t)(l.st[0].v >> 8);
        if (w == 1) for (uint32_t j = k; j; j--, d += s) *d = v0;
        else for (uint32_t j = k; j; j--, d += s) d[0] = v0, d[1] = v1;
    } else for (uint32_t j = 0; j < k; j++) for (uint32_t i = 0; i < l.n; i++) {   /* (in the laps' order: they can overlap) */
        uint8_t *const d = p[i] + (int32_t)j * s;
        d[0] = (uint8_t)l.st[i].v; if (w == 2) d[1] = (uint8_t)(l.st[i].v >> 8);
    }
    C8_FILLED(f, k, l.len, l.down << 2 | l.y << 1 | (l.n > 1));
    C8_EPOCH(k * l.n * w);
    const uint32_t nx = l.down ? x - k * l.step : x + k * l.step;
    if (l.y) cpu_set_Y((uint16_t)nx); else cpu_set_X((uint16_t)nx);
    f->left -= (int64_t)k * l.lap;
    f->n8 += 8u * k * l.len;
    /* (the laps' questions to the progress rule are left out: the lap after
     * these asks again with another index, so no two in a row are the same) */
    return c8h_back(f);
}
#endif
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
/* The read at address at of such a wait, c clocks long, whole. */
static C8_FN void c8h_poll(uint32_t at, uint32_t ports, uint32_t c) {
    const uint32_t bank = at & 0xff0000u, opc = c8_byte(at), w = ports & (ports - 1u) ? 1u : 0u;
    const uint32_t lng = (opc & 0x1fu) == 0x0fu, n = 3u + lng, last = bank | ((at + n - 1u) & 0xffffu);
    const uint32_t adr = c8_byte(bank | ((at + 1u) & 0xffffu)) | c8_byte(bank | ((at + 2u) & 0xffffu)) << 8 | (lng ? c8_byte(last) : cpu_DB()) << 16;
    uint32_t reg;
    switch (opc) {
    case 0xad: case 0xaf: case 0xcd: case 0xcf: reg = cpu_A(); break;
    case 0xae: case 0xec: reg = cpu_X(); break;
    case 0xac: case 0xcc: reg = cpu_Y(); break;
    default: c8_step(at, ~0u, 0); return;
    }
    const uint32_t m = w ? 0xffffu : 0xffu;
    uint32_t v = c8_reg(adr | (w ? C8_REG_WORD : 0), 0, c - 6u * (w + 1u), last << 8 | c8_byte(last)) & m;
    if (opc == 0xcdu || opc == 0xcfu || opc == 0xecu || opc == 0xccu) { cpu_set_flag_C((reg & m) >= v); v = (reg - v) & m; }
    else if (opc == 0xaeu) cpu_set_X((uint16_t)v);
    else if (opc == 0xacu) cpu_set_Y((uint16_t)v);
    else cpu_set_A((uint16_t)(w ? v : (reg & 0xff00u) | v));
    C8_SET_NZ(w ? v : v << 8);
}
/* A wait for the sound CPU: a read of a port and a branch back to it. The
 * read is made. If the branch would go back, the laps that would find the
 * same are taken at once (c8_port_work) and the read after them is made. k:
 * the ports read, and from bit 8 the read's clocks. */
C8_FN __attribute__((used, noinline)) int c8h_port(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t a = KEY(op) & 0xffffffu, c = op->k >> 8;
    s_c8_left = f->left;
    s_c8_poll = true;
    c8h_poll(a, op->k & 0xffu, c);
    const uint32_t br = KEY(op + 1) & 0xffffffu, b = c8_byte(br);
    if (op[1].clk && (b & 0x1fu) == 0x10u && c8_target(br) == a && s_c8_left > 0) {
        const uint32_t sel = b >> 6, z = !(cpu_nz() & 0xffffu), n = cpu_nz() >= 0x8000u;
        const uint32_t lap = c + op[1].clk + 6u;   /* (6: the branch taken) */
        if ((sel == 0 ? n : sel == 1 ? cpu_flag_V() : sel == 2 ? cpu_flag_C() : z) == (b >> 5 & 1u) && s_c8_left > (int64_t)(lap - c)) {
            C8_PORT_HEAD(br, a);
            const uint32_t w = c8_port_work(op->k & 0xffu);
            const int64_t by_left = (s_c8_left + c - 1) / lap; const uint32_t by_port = (w + c - 1u) / lap + 1u;
            if (w == ~0u) {   /* the wait is the port-poll replay's (interp_bridge.c): as any other port's read, it ends the run */
                s_c8_poll = false; g_c8_stats[5]++;
                C8_NOT_AHEAD();
                f->left = s_c8_left;
                return c8h_leave(f);
            }
            const uint32_t k = by_left < by_port ? (uint32_t)by_left : by_port;
            if (k) {
                C8_WAITED(f, k, 2u);
                s_c8_left -= (int64_t)k * lap - c;
                f->n8 += 16u * k;
                c8h_poll(a, op->k & 0xffu, c);
            }
        }
    }
    s_c8_poll = false;
    g_c8_stats[5]++;
    f->left = s_c8_left;
    if (f->left <= 0 || f->n8 >> 3 > 4u * kC8Run) return c8h_leave(f);
    C8_POLLED();
    return C8_ENTER;
}
/* MVP, MVN: bytes from plain memory to WRAM, as many as there is time for,
 * each an instruction of its own that repeats itself. k: the bank it writes,
 * and above bit 16 the bank it reads. Anything else is left to the lean
 * loop. A repeat does not ask the progress rule: A is new each time. */
C8_FN __attribute__((used, noinline)) int c8h_move(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t from = KEY(op) & 0xffffffu, bank = from & 0xff0000u, opc = c8_byte(from), db = op->k & 0xffu, sb = op->k & 0xff0000u;
    const uint32_t im = cpu_mx() & 1u ? 0xffu : 0xffffu, down = opc == 0x44u;
    uint32_t a = cpu_A() & 0xffffu, x = cpu_X() & im, y = cpu_Y() & im, done = 0;
    uint32_t base = cyclesPerOpcode[opc] > 5u ? (cyclesPerOpcode[opc] - 5u) * 6u : 0u;
    for (uint32_t b = 0; b < 3; b++) base += C8_SPEED(bank | ((from + b) & 0xffffu));
    do {   /* a stretch: within a page of 8 KB on both sides, and the index's range */
        const uint32_t sa = sb | x, da = db << 16 | y, wo = c8_wram(da);
        const uint8_t *const sp = C8_PAGE(sa);
        if (wo == ~0u || !sp) break;
        const uint32_t c = base + C8_SPEED(sa) + C8_SPEED(da), pm = im & 0x1fffu;
        uint32_t n = a + 1u, r = down ? (x & pm) + 1u : pm + 1u - (x & pm);
        if (r < n) n = r;
        r = down ? (y & pm) + 1u : pm + 1u - (y & pm);
        if (r < n) n = r;
        if (n > kC8Run) n = kC8Run;
        if (f->left <= (int64_t)(n - 1u) * c) n = ((uint32_t)f->left + c - 1u) / c;   /* (the last begins before the event) */
        const uint8_t *s = sp + (sa & 0x1fffu); uint8_t *d = C8_RAM + wo;
        /* (a byte at a time and in order: a move onto itself fills) */
        if (down) { for (uint32_t i = n; i; i--) *d-- = *s--; x -= n; y -= n; }
        else { for (uint32_t i = n; i; i--) *d++ = *s++; x += n; y += n; }
        x &= im; y &= im; a = (a - n) & 0xffffu;
        f->left -= (int64_t)n * c; done += n;
    } while (a != 0xffffu && f->left > 0 && done < kC8Run);
    if (!done) return c8h_before(f);
    C8_EPOCH(done);
    cpu_set_A(a); cpu_set_X(x); cpu_set_Y(y); cpu_set_DB(db);
    f->n8 += 8u * (done - 1u);
    const uint32_t to = a == 0xffffu ? bank | ((from + 3u) & 0xffffu) : from;
    const C8Op *t = NULL;
    if (a == 0xffffu && f->left > 0 && (f->cx = c8_ctx_of(cpu_mx(), cpu_D(), db)) != ~0u) t = c8_look(f->cx | to);
    c8h_take(f, t, op);
    if (!t) return c8h_done(f, to, from);
    return f->n8 >> 3 > 4u * kC8Run ? c8h_leave(f) : C8_ENTER;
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

#ifndef C8_HOST
#if SNESRECOMP_COMPACT_LOOP   /* (out of c8_run; without that loop it stays, as the code's positions were found so) */
static __attribute__((cold, noinline)) void c8_first(void) { uint32_t u; c8_core(0, &u, &u); s_c8_full = true; }
#endif
/* Where the lean loop would call jit816_run, with its contract: the
 * instructions run (0: none, interpret one step), pc and g_jit816_prev set. */
static C8_STEP_FN __attribute__((noinline)) uint32_t c8_run(CpuState *cpu, Interp816 *in, uint32_t pc24, long room) {
    s_jit_cpu = cpu; s_jit_in = in;
    if (s_c8_depth == kC8Depth) return 0;
    if (room <= 8 * kC8Run || cpu_flag_D() || !cpu_wram_store_plain()) return 0;
#if SNESRECOMP_COMPACT_LOOP
    if (!s_c8_n) c8_first();
#else
    if (!s_c8_n) { uint32_t u; c8_core(0, &u, &u); s_c8_full = true; }
#endif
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
