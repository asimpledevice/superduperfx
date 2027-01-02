/* The compact interpreter (SNESRECOMP_COMPACT=1, n64 COMPACT=1;
 * docs/n64/CODE_SIZE.md, structure B): 65816 code as lists of 4-byte
 * entries, run by handlers that stay in the instruction cache. It runs
 * the whole game.
 *
 * A list is made the first time its first instruction is reached. An entry
 * is the handler, the instruction's clocks and its operand, with whatever is
 * known then worked out: length, widths, the data bank (and D when it is 0)
 * are part of a list's key, so a fixed address in WRAM is an offset, and one
 * in ROM a host pointer. The handlers are assembly (compact816_core.S) and exist for
 * the plain cases only; a hardware register known in advance is one access
 * (c8_reg). Anything else -- an address that turns out not to be plain, a
 * rare instruction -- is one step of the reference interpreter (c8_step), whole,
 * with nothing of the instruction done before: such a case can be slow, not
 * different.
 *
 * What keeps it exact: it leaves after the instruction that uses up the
 * time before the event; a transfer that is not forward asks the lean loop's
 * progress rule; a return past the run's limit is not made; the last pc is
 * left in g_c8_prev.
 *
 * Compiled also for a test (tools/n64/compact/cp_test.c), which gives the
 * C8_* names below its own meanings. */
#define C8_PORT_FN(name) __attribute__((section(".text." #name), noinline))   /* (placed by icache_pos_compact_spcint.txt) */
#define C8_WAIT_FN(name) __attribute__((section(".text.compact." #name), noinline))   /* (compact_order.ld has their places) */
#define C8_LATE_FN __attribute__((section(".text.compact.end"), noinline))   /* (what has no place of its own) */
#define C8_RAM_FN(name) __attribute__((section(".text.c8ram." #name)))   /* (not among the handlers: their places would move) */
#ifndef C8_HOST
#define C8_RAM g_ram
#define C8_PAGE(a) (g_cpu_fast_read_page[(a) >> kCpuFastMapPageShift])
#define C8_SPEED(a) cpu_region_speed_inline(a)
#define C8_FAST() g_memsel
#define C8_K(p) ((uint32_t)(uintptr_t)(p))
#define C8_P(k) ((uint8_t *)(uintptr_t)(k))
#define C8_EPOCH(n) (g_interp_bridge_write_epoch += (n))
#define C8_BACK(t, a, x, y) c8_back(t, a, x, y)
#define C8_RET_LIMIT s_c8_ret_limit
#define C8_SET_NZ(v) c8_set_nz(v)
#define C8_STEP_PC() s_c8_in->pc
#define C8_WAITED(f, k, n) ((void)0)
#define C8_NOT_AHEAD() (BRIDGE_LEAN_EVENT_RESET(), bridge_c8_event_update(), s_c8_left = (int64_t)(C8_EVENT - g_master_cycles))
#define C8_PORT_HEAD(pc, to) c8_port_head(pc, to)
#define C8_PORT_RD(k, fetch, latch) c8_port_rd(k, fetch, latch)
#define C8_PORT_WR(k, v, fetch, latch) c8_port_wr(k, v, fetch, latch)
#define C8_REG_PUT(k, v, fetch, key) c8_reg_put(k, v, fetch, key)
#define C8_PAIR(f, br) c8h_pair(f, br)
#define C8_POLLED() (s_step_port_mask = 0)   /* (the run goes on: nothing for the port-poll learner) */
#define C8_FN __attribute__((section(".text.compact")))
#define C8_REG_FN C8_WAIT_FN(reg)
#define C8_STEP_FN __attribute__((section(".text.compact.step")))   /* (beside the handlers) */
#define C8_BSS
static int64_t s_c8_left;
#endif

/* A hardware register's access made without the reference interpreter's step:
 * c8_step's bookkeeping round the access itself. fetch: the instruction's
 * clocks before it. k: the entry's operand (C8_REG_*). */
enum { C8_REG_WR = 1u << 31, C8_REG_WORD = 1 << 30, C8_REG_LONG = 1 << 29, C8_REG_OP = 26 };   /* bits 26-28: what it moves, from here; 0: a step */
#define C8_REG_Y C8_REG_LONG   /* (c8h_regx's entries, which are never long: the index is Y) */
enum { C8_R_NONE, C8_R_A, C8_R_X, C8_R_Y, C8_R_Z };

/* The handlers are assembly (compact816_core.S), with the c8h_* functions below. */
#ifndef C8_HOST
typedef uint16_t C8H;   /* a handler: its offset (the host's code is larger than 16 bits hold) */
#endif
/* An entry: the handler and 16 bits of operand. Where that is not enough a
 * second word follows, whose key is ~0: 32 more bits of operand (c8_lit), or
 * for a transfer, whose k is the way to its target in entries from the one
 * after it, the clocks of the run there in the upper half and, in the lower,
 * those of the run that follows a branch not taken, or a call's return
 * address less 1. So going into a run touches nothing but the entry left and
 * the entry come to. (The lists
 * miss the data cache more than anything else here.) */
typedef struct { C8H h; uint16_t k; } C8Op;
/* s_c8_clk: time is charged a run at a time. A run is the entries from where
 * control comes in to the next transfer, or to the entry before one that
 * needs the clock (a single step). clk is the most this entry and the rest of
 * its run can take; an instruction that takes less gives the rest back.
 * Coming in charges the run's clk: if time is left then, it is left after
 * each of the run's instructions, and none has to ask. If not, the run goes
 * by a copy (c8_slow) with a check between its instructions. A form that
 * turns out not to be plain takes its clk back before it single-steps. */
/* The lists: entries, each entry's key (its address and context) and clocks
 * (these two never read on the way through, only where a run leaves or looks
 * something up; in one object, so that one is found from another), and a
 * hash from a key to its entry. Full: all lists go, between runs. */
#ifndef SNESRECOMP_COMPACT_OPS
#define SNESRECOMP_COMPACT_OPS 32768   /* (no more: a transfer's way is 16 bits with a sign; compact816_core.S has it too) */
#endif
enum { kC8Ops = SNESRECOMP_COMPACT_OPS, kC8Hash = 65536, kC8Ret = 1024 /* compact816_core.S has it too */, kC8List = 48, kC8Room = 2 * kC8List + 8, kC8Run = 4096, kC8Loop = 96,
       kC8Depth = 4, kC8Slow = 3 * kC8List + 8, kC8Lists = kC8Ops - 2 * kC8Depth * kC8Slow };   /* (the last entries: c8_slow's copies, two for each run inside another's step) */
/* (the gaps: an entry, its key and its clocks are not to share a line of the 8 KB data cache) */
struct { C8Op ops[kC8Ops]; uint8_t gap1[4096]; uint32_t key[kC8Ops]; uint8_t gap2[2048]; uint32_t clk[kC8Ops]; } s_c8_l C8_BSS __attribute__((aligned(16)));
#define s_c8_ops s_c8_l.ops
#define s_c8_key s_c8_l.key
#define s_c8_clk s_c8_l.clk
/* an entry's key and clocks: as far from it as from the first */
enum { kC8Keys = 4 * kC8Ops + 4096, kC8Clks = 8 * kC8Ops + 6144 };   /* (compact816_core.S has them too) */
#define KEY(o) (*(uint32_t *)((char *)(uintptr_t)(o) + kC8Keys))
#define CLK(o) (*(uint32_t *)((char *)(uintptr_t)(o) + kC8Clks))
_Static_assert(sizeof(C8Op) == 4 && __builtin_offsetof(__typeof__(s_c8_l), key) == kC8Keys && __builtin_offsetof(__typeof__(s_c8_l), clk) == kC8Clks, "as its key and its clocks");
static inline uint32_t c8_lit(const C8Op *o) { return (uint32_t)o[1].h << 16 | o[1].k; }
static inline void c8_set_lit(C8Op *o, uint32_t v) { o[1] = (C8Op){ (C8H)(v >> 16), (uint16_t)v }; }
static inline const C8Op *c8_rel(const C8Op *o) { return o + 1 + (int16_t)o->k; }
/* o goes to t from now on */
static inline void c8_set_rel(C8Op *o, const C8Op *t) { o->k = (uint16_t)(t - o - 1); o[1].h = (C8H)CLK(t); }
/* A second word's key: no instruction's (c8_ctx_of gives out 255 contexts), and the clocks of the run from
 * the entry after it, when there is one (0: not known). C that runs an instruction reads its key anyway:
 * going on behind it then asks for no line of s_c8_clk, which would seldom be cached (compact816_core.S, c8a_in). */
#define C8_KEY2 0xffff0000u
#define C8_IS2(key) ((key) >= C8_KEY2)
static inline uint32_t c8_words(const C8Op *o) { return C8_IS2(KEY(o + 1)) ? 2u : 1u; }
static uint16_t s_c8_hash[kC8Hash] C8_BSS;   /* (0: empty; entry 0 is not used) */
typedef struct { uint32_t key; uint16_t op, clk; } C8Ret;   /* (the entry's number, and its run's clocks) */
C8Ret s_c8_ret[kC8Ret] C8_BSS;
/* A context, in the key's top byte: M, X, D's kind (0: D is 0; 1: its low
 * byte is 0; 2: it is not) and the data bank. */
typedef struct { uint8_t mx, dk, db; } C8Ctx;
C8Ctx s_c8_ctx[256];   /* (compact816_core.S reads it) */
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
/* (the empty asm: v's value goes through a general register, as the other registers' stores) */
static inline __attribute__((always_inline)) void c8_set_nz(uint32_t v) { __asm__("" : "+r"(v)); cpu_set_nz(v); }
/* a computed jump the lean loop would make itself: to ROM */
static C8_WAIT_FN(wait) bool c8_ind_ok(uint32_t pc24, uint8_t op) {
    if (!bridge_lean_ind_op(op)) return false;
    const uint32_t t = bridge_lean_ind_target(s_c8_in, pc24, C8_PAGE(pc24), op);
    return t != 0xFFFFFFFFu && op816_rom_target(t);
}
#define C8_IND_OK(pc24, op) c8_ind_ok(pc24, (uint8_t)(op))
/* the lean loop's progress rule at a transfer that is not forward */
static __attribute__((section(".text.compact.last"), noinline)) bool c8_is_head(uint32_t t) { for (unsigned i = 0; i < 8; i++) if (s_port_heads[i] == t) return true; return false; }
static C8_STEP_FN __attribute__((noinline)) int c8_back(uint32_t t, uint32_t a, uint32_t x, uint32_t y) {
    /* (the masks are of an address's low twelve bits: another loop can share them) */
    if (((s_port_head_mask[0] >> (t & 63u)) & 1u) && c8_is_head(t)) return 0;
    const uint32_t fp = (t * 0x9E3779B1u) ^ (uint32_t)(uint16_t)a ^ ((uint32_t)(uint16_t)x << 8) ^ ((uint32_t)(uint16_t)y << 16);
    BridgeLeanBack *const sl = &s_lean_back[(t ^ (t >> 4)) & 15u];
    if (sl->fp != fp) { sl->fp = fp; sl->n = 0; return 1; }
    if (sl->n < (uint32_t)kLeanBackLaps) { sl->n++; return 1; }
    return 0;
}
/* An access outside RAM and ROM walks the
 * beam to now and drops the cached event times (bridge_beam_catchup), so
 * the run would leave after the instruction and the loop settle and
 * work them out again. For a register that cannot move an event the times
 * are still right after the access: they are kept, and the run goes on.
 * Kept only when all of this holds:
 *   - both times were known before the access and are unknown after it;
 *   - the register is on the list below (c8_io_quiet);
 *   - no IRQ is latched, and the walk to now has not reached the beam's
 *     event (the same two tests as bridge_wait_replay's).
 * A time kept too early is harmless (the settle tests each thing that may
 * be due for itself); one kept too late would not be, which is why the
 * list names what is known not to move anything and leaves the rest out:
 *   the PPU's $2100-$213F but $2133 (overscan moves the blank's first line),
 *   writes to the sound ports (reads leave: the port-poll learner counts on
 *   a run leaving after one), the WRAM port, the multiplier and divider,
 *   reads of $4212 and $4214-$421F, and the DMA channels' registers.
 * Not on it: $4016/$4017, $4200, $4201, $4207-$420D, $4210, $4211, and
 * everything outside $2100-$437F (cartridge RAM, coprocessors). */
static inline int c8_io_quiet(uint32_t adr, int write) {
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 6   /* (a deliberate error, never in a real build: every register taken as quiet) */
    (void)adr; (void)write; return 1;
#endif
    const uint32_t bank = (adr >> 16) & 0xffu, a = adr & 0xffffu;
    if (!(bank < 0x40u || (bank >= 0x80u && bank < 0xC0u))) return 0;
    if (a >= 0x2100u && a <= 0x213Fu) return a != 0x2133u;
    if (a >= 0x2140u && a <= 0x217Fu) return write;
    if (a >= 0x2180u && a <= 0x2183u) return 1;
    if (a >= 0x4202u && a <= 0x4206u) return 1;
    if (a == 0x4212u || (a >= 0x4214u && a <= 0x421Fu)) return !write;
    if (a >= 0x4300u && a <= 0x437Fu) return 1;
    return 0;
}
#define C8_IO_BEGIN() bridge_line_charge(); const uint64_t be_ = s_beam_next_event, le_ = s_lean_event
#define C8_IO_END(quiet_) do { \
        if (!s_lean_event && !s_beam_next_event && be_ && le_ && (quiet_) && !g_snes->inIrq && g_master_cycles < be_) { \
            s_beam_next_event = be_; s_lean_event = le_; } \
        bridge_c8_event_update(); } while (0)
static bool s_c8_poll;   /* the step is a poll c8h_port knows: a sound port's read does not end the slice */
#define C8_EVENT s_c8_event
/* One instruction by the reference interpreter: the lean loop's step, inside
 * the bookkeeping for a bus function (C8_IO_BEGIN, C8_IO_END). The registers
 * are in their homes; the clock is taken from s_c8_left and put back. adr:
 * the register it reaches when that is known (c8_io_quiet), else ~0. */
static C8_STEP_FN __attribute__((noinline)) void c8_step(uint32_t pc24, uint32_t adr, int wr) {
    { const uint64_t now = C8_EVENT - (uint64_t)s_c8_left, d = now - g_master_cycles;
      g_master_cycles = now; g_coprocessor_master_cycles = now; s_apu_pending_master += d; }
    C8_IO_BEGIN();
    s_c8_in->pc = (uint16_t)pc24;
    g_interp_wlog_pc24 = pc24;
    s_interp_bus_master = 0; s_interp_bus_cycles = 0;   /* (bus timing is on, as in the lean loop) */
    int cyc = interp816_runOpcode(s_c8_in);
    if (cyc <= 0) cyc = 1;
    { const unsigned in = (unsigned)cyc > s_interp_bus_cycles ? (unsigned)cyc - s_interp_bus_cycles : 0;
      const uint64_t m = s_interp_bus_master + (uint64_t)in * 6u;
      g_master_cycles += m; s_apu_pending_master += m; }
    bridge_line_charge();   /* (the step's own pauses, before the event is worked out from the clock) */
    /* (a port's read, which does not walk the beam (bridge_bus_read_slow_body),
     * drops the lean loop's event alone: kept, as C8_IO_END keeps the two) */
    if (s_c8_poll && !s_lean_event && be_ && s_beam_next_event == be_ && !g_snes->inIrq && g_master_cycles < be_) s_lean_event = le_;
    C8_IO_END(s_c8_poll || (adr != ~0u && c8_io_quiet(adr, wr)));
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
}
static C8_STEP_FN __attribute__((noinline)) uint32_t c8_reg(uint32_t k, uint32_t v, uint32_t fetch, uint32_t latch) {
    const uint32_t adr = k & 0xffffffu, wr = k >> 31;
    { const uint64_t now = C8_EVENT - (uint64_t)s_c8_left, d = now - g_master_cycles;
      g_master_cycles = now; g_coprocessor_master_cycles = now; s_apu_pending_master += d; }
    C8_IO_BEGIN();
    s_interp_bus_master = fetch; s_interp_bus_cycles = 0;
    g_open_bus = (uint8_t)latch; g_snes->cart->cpuBusAddress = latch >> 8;
    if (k & C8_REG_WORD) {
        uint16_t w;
        if (wr) { if (!bridge_bus_write_word(s_c8_cpu, adr, adr + 1u, (uint16_t)v, false)) { bridge_bus_write(s_c8_cpu, adr, (uint8_t)v); bridge_bus_write(s_c8_cpu, adr + 1u, (uint8_t)(v >> 8)); } }
        else if (bridge_bus_read_word(s_c8_cpu, adr, adr + 1u, &w)) v = w;
        else { v = bridge_bus_read(s_c8_cpu, adr); v |= (uint32_t)bridge_bus_read(s_c8_cpu, adr + 1u) << 8; }
    } else if (wr) bridge_reg_write(s_c8_cpu, adr, (uint8_t)v);
    else v = bridge_reg_read(s_c8_cpu, adr);
    { const uint64_t m = s_interp_bus_master; g_master_cycles += m; s_apu_pending_master += m; }
    bridge_line_charge();
    /* (a port's read, which does not walk the beam (bridge_bus_read_slow_body),
     * drops the lean loop's event alone: kept, as C8_IO_END keeps the two) */
    if (s_c8_poll && !s_lean_event && be_ && s_beam_next_event == be_ && !g_snes->inIrq && g_master_cycles < be_) s_lean_event = le_;
    C8_IO_END(s_c8_poll || (c8_io_quiet(adr, (int)wr) && (!(k & C8_REG_WORD) || c8_io_quiet(adr + 1u, (int)wr))));
    if (!s_lean_event) { bridge_lean_settle_here(s_c8_cpu); bridge_c8_event_update(); }
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
    return v;
}
/* A sound port's read in a wait (c8h_poll), and a write to one: c8_reg's
 * bookkeeping and the bus's, without the way through them. An upload makes
 * three such accesses a byte and little else.
 *
 * The clock is brought to the access and the pauses owed are charged
 * (c8_port_at). The beam is not walked: nothing here looks at it, and its
 * next event is still to come, which is asked. The two events stay as they
 * are, so the work left to them is what it was less the access, and
 * s_c8_event moves only when a pause went into the clock. Where any of
 * this does not hold, c8_reg does it from the clock as it stands. */
static inline __attribute__((always_inline)) void c8_port_charge(void) {
    const uint64_t c = g_master_cycles;
    bridge_line_charge();
    if (g_master_cycles != c) bridge_c8_event_update();
}
static inline __attribute__((always_inline)) bool c8_port_at(void) {
    { const uint64_t now = C8_EVENT - (uint64_t)s_c8_left, d = now - g_master_cycles;
      g_master_cycles = now; g_coprocessor_master_cycles = now; s_apu_pending_master += d; }
    c8_port_charge();
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
    return s_lean_event && s_beam_next_event && !g_snes->inIrq && g_master_cycles < s_beam_next_event;
}
static inline __attribute__((always_inline)) void c8_port_done(uint32_t m) {
    g_master_cycles += m; s_apu_pending_master += m;
    c8_port_charge();
    if (g_master_cycles >= s_beam_next_event) {   /* (an event has come due: as after any other access) */
        BRIDGE_LEAN_EVENT_RESET();
        bridge_lean_settle_here(s_c8_cpu); bridge_c8_event_update();
    }
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
}
static inline __attribute__((always_inline)) void c8_port_seen(uint32_t adr, uint8_t v) {
    BridgeDynamicValue *const d = &s_bridge_dynamic_values[(adr ^ (adr >> 8) ^ (adr >> 16)) & 63u];
    if (!d->valid || d->address != adr || d->value != v) { d->valid = 1; d->address = adr; d->value = v; s_interp_dynamic_progress_epoch++; }
}
static C8_PORT_FN(c8_port_rd) uint32_t c8_port_rd(uint32_t k, uint32_t fetch, uint32_t latch) {
    extern const uint8_t *rtl_apu_port_now(void);
    const uint32_t adr = k & 0xffffffu, w = k & C8_REG_WORD;
    const uint8_t *out;
    if (!c8_port_at() || !(out = rtl_apu_port_now())) return c8_reg(k, 0, fetch, latch);
    uint32_t v = out[adr & 3u];
    s_apu_pending_master = 0;
    s_interp_volatile_read_epoch++; s_interp_continuous_read_epoch++;
    s_port_reads++; s_port_vol++; s_port_cont++;
    /* (for the port-poll replay, which takes the waits that c8h_port leaves to it) */
    s_step_port_mask |= (uint8_t)(1u << (adr & 3u)); s_step_port_val[adr & 3u] = (uint8_t)v;
    c8_port_seen(adr, (uint8_t)v);
    if (w) { const uint8_t hi = out[(adr + 1u) & 3u]; c8_port_seen(adr + 1u, hi); g_open_bus = hi;
        s_step_port_mask |= (uint8_t)(1u << ((adr + 1u) & 3u)); s_step_port_val[(adr + 1u) & 3u] = hi;
        v |= (uint32_t)hi << 8; }
    else { if (!s_idle_poll_now) s_interp_idle_live_epoch++; g_open_bus = (uint8_t)v; }
    g_snes->cart->cpuBusAddress = adr;
    c8_port_done(fetch + (w ? 12u : 6u));
    return v;
}
static C8_PORT_FN(c8_port_wr) void c8_port_wr(uint32_t k, uint32_t v, uint32_t fetch, uint32_t latch) {
    extern bool rtl_apu_port_put(uint32_t port, uint32_t v, bool word);
    const uint32_t w = k & C8_REG_WORD;
    if (!c8_port_at() || !rtl_apu_port_put(k & 3u, v, w != 0)) { c8_reg(k, v, fetch, latch); return; }
    g_interp_bridge_write_epoch++;
    g_open_bus = (uint8_t)(w ? v >> 8 : v);
    g_snes->cart->cpuBusAddress = k & 0xffffffu;
    c8_port_done(fetch + (w ? 12u : 6u));
}
/* A write to a register that cannot move an event (c8_reg_still), the same
 * way; fetch: the instruction's own bytes' clocks, key: its address. The beam
 * is walked to now: the PPU's journal notes the line. (What is seldom run is
 * out of line: each line of code here costs more than what it does.) */
static __attribute__((section(".text.compact.last"), noinline)) void c8_reg_charge(void) { c8_port_charge(); }
static C8_REG_FN void c8_reg_far(uint32_t k, uint32_t v, uint32_t fetch, uint32_t key) {
    const uint32_t last = (key & 0xff0000u) | ((key + (k & C8_REG_LONG ? 3u : 2u)) & 0xffffu);
    c8_reg(k, v, fetch, last << 8 | C8_PAGE(last)[last & 0x1fffu]);
}
static __attribute__((section(".text.compact.last"), noinline)) void c8_reg_settle(void) { BRIDGE_LEAN_EVENT_RESET(); bridge_lean_settle_here(s_c8_cpu); bridge_c8_event_update(); }
static C8_REG_FN void c8_reg_put(uint32_t k, uint32_t v, uint32_t fetch, uint32_t key) {
    const uint32_t a = k & 0xffffu, w = k & C8_REG_WORD;
    { const uint64_t now = C8_EVENT - (uint64_t)s_c8_left, d = now - g_master_cycles;
      g_master_cycles = now; g_coprocessor_master_cycles = now; s_apu_pending_master += d; }
    c8_reg_charge();
    if (!s_lean_event || !s_beam_next_event || g_snes->inIrq || g_master_cycles >= s_beam_next_event) {
        s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
        c8_reg_far(k, v, fetch, key); return;
    }
    g_interp_bridge_write_epoch++;
    g_snes->cart->cpuBusAddress = k & 0xffffffu;
#if !(defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 61)   /* (a deliberate error, never in a real build: the journal notes an old line) */
    if (g_master_cycles != g_snes->beamMasterLast) snes_sync_master_clock(g_snes, g_master_cycles);
#endif
    if (a < 0x2140u && !(a == 0x2118u && w)) {
        ppu_write(g_ppu, (uint8_t)a, (uint8_t)v);
        if (w) ppu_write(g_ppu, (uint8_t)(a + 1u), (uint8_t)(v >> 8));
    } else if (w) WriteRegWord((uint16_t)a, (uint16_t)v);
    else WriteReg((uint16_t)a, (uint8_t)v);
    g_open_bus = (uint8_t)(w ? v >> 8 : v);
    { const uint32_t m = fetch + (w ? 12u : 6u); g_master_cycles += m; s_apu_pending_master += m; }
    c8_reg_charge();
    if (g_master_cycles >= s_beam_next_event) c8_reg_settle();   /* (an event has come due: as after any other access) */
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
}
#define C8_DMA_CH(i) (&g_dma->channel[i])
/* How long $4212's bits in mask surely stay as they were just read: the least
 * work (s_c8_left's clocks) after which the beam, walked to that point, can
 * show another value. The beam stands where that read found it. */
static C8_WAIT_FN(wait) uint32_t c8_hv_work(uint32_t mask) {
    const Snes *const s = g_snes;
    const uint32_t h = s->hPos, v = s->vPos;
    uint32_t t = ~0u, d;
    if (mask & 0x80u) { d = snes_master_clocks_until_line(s, v >= 225u ? 0u : 225u); if (d < t) t = d; }
    if (mask & 0x40u) { d = (h < 1024u ? 1024u : 1364u) - h; if (d < t) t = d; }
    if (mask & 1u) { d = s->autoJoyTimer ? s->autoJoyTimer : snes_master_clocks_until_line(s, 225u); if (d < t) t = d; }
    if (t == ~0u) return 0;
    const uint64_t e = s->beamMasterLast + t, c = g_master_cycles;
    if (e <= c) return 0;
    const uint64_t w = bridge_c8_event_calc(e, c);
    return w > c ? (uint32_t)(w - c) : 0;
}
/* A wait for the sound CPU is known by its branch: the port-poll replay is
 * told, for when no run can be made here (an interrupt latched and masked).
 * Its learner would not find it: it goes by runs that leave after the read.
 * And the laps that asked the progress rule at the read (to) do not count:
 * the lean loop has to make one itself to come to the branch. */
static C8_FN __attribute__((noinline)) void c8_port_head(uint32_t pc, uint32_t to) {
    s_lean_back[(to ^ (to >> 4)) & 15u].n = 0;
    for (unsigned i = 0; i < 8; i++) if (s_port_heads[i] == pc) return;
    bridge_port_head_set(s_port_head_next++ & 7u, pc);
}
/* A poll of the sound ports in mask was just made. The sound CPU runs ahead
 * while the 65816 does nothing but poll, to its first change of one of them
 * or to the lean loop's next event: the least work before a poll can find
 * another value, or ~0: it cannot run ahead now. */
static C8_WAIT_FN(wait) uint32_t c8_port_work(uint32_t mask) {
    extern bool rtl_apu_run_ahead(uint64_t bound, uint8_t mask, const uint8_t val[4], uint64_t *quiet);
    extern int rtl_apu_ports_peek(uint8_t out[4]);
    const uint64_t c = g_master_cycles, bound = s_lean_event;
    uint8_t val[4];
    uint64_t quiet = 0;
    if (bound <= c || g_snes->inIrq || !rtl_apu_ports_peek(val)) return ~0u;
    for (uint64_t q; quiet < bound && rtl_apu_run_ahead(bound, (uint8_t)mask, val, &q) && q > quiet;) quiet = q;   /* (at most 4,096 SPC cycles a call) */
    if (!quiet) return ~0u;
    if (quiet <= c) return 0;
    const uint64_t w = bridge_c8_event_calc(quiet, c);
    return w > c ? (uint32_t)(w - c) : 0;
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
    if (i == 255) { s_c8_full = true; return ~0u; }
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
static C8_LATE_FN void c8_emit(uint32_t h, uint32_t clk, uint32_t k, uint32_t key, bool named) {
    const uint32_t i = s_c8_n++;
    s_c8_ops[i] = (C8Op){ (C8H)h, (uint16_t)k };
    s_c8_key[i] = key; s_c8_clk[i] = clk;
    s_c8_key[i + 1u] = 0;   /* (no second word, until there is one: c8_words) */
    if (named) {
        uint32_t s = C8_HASH(key);
        while (s_c8_hash[s]) s = (s + 1) & (kC8Hash - 1);
        s_c8_hash[s] = (uint16_t)i;
    }
}
/* the second word of the entry just made */
static C8_LATE_FN void c8_second(uint32_t v) {
    const uint32_t i = s_c8_n++;
    c8_set_lit(&s_c8_ops[i - 1u], v);
    s_c8_key[i] = C8_KEY2; s_c8_key[i + 1u] = 0; s_c8_clk[i] = 0;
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
    case OP_LDA: return CO_LDA; case OP_AND: return CO_AND; case OP_ORA: return CO_ORA; case OP_EOR: return CO_EOR;
    case OP_ADC: return CO_ADC; case OP_SBC: return CO_SBC; case OP_CMP: return CO_CMP; case OP_BIT: return CO_BIT;
    case OP_LDX: return CO_LDX; case OP_LDY: return CO_LDY; case OP_CPX: return CO_CPX; case OP_CPY: return CO_CPY;
    case OP_STA: return CO_STA; case OP_STX: return CO_STX; case OP_STY: return CO_STY; case OP_STZ: return CO_STZ;
    case OP_INC: return CO_INC; case OP_DEC: return CO_DEC; case OP_ASL: return CO_ASL; case OP_LSR: return CO_LSR;
    case OP_ROL: return CO_ROL; case OP_ROR: return CO_ROR; case OP_TSB: return CO_TSB; case OP_TRB: return CO_TRB;
    default: return CO_N;
    }
}
static C8_LATE_FN int c8_len(Op816 o, bool byte) {
    switch (o.mode) {
    case OM_NONE: return 1;
    case OM_IMM: return byte ? 2 : 3;
    case OM_ABS: case OM_ABX: case OM_ABY: case OM_XABS: return 3;
    case OM_ALX: case OM_AL: case OM_XLONG: return 4;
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
/* Is a fixed store of w bytes, to WRAM's offset t, one that could reach the
 * list made from key on? */
static inline bool c8_ram_near(uint32_t key, uint32_t t, uint32_t w) {
    const uint32_t a = c8_wram(key & 0xffffffu);
    return t + w > a && t < a + 4u * kC8List + 4u;
}
/* (one more caller for the clocks of an access, not four: with four, GCC puts
 * them into bridge_reg_read and bridge_bus_write another way, 180 bytes more,
 * and Pitfall's uploads took 6 ms more) */
static C8_RAM_FN(speed) __attribute__((noinline)) uint32_t c8_ram_speed(uint32_t a) { return C8_SPEED(a); }
/* Single steps that name a register, with a form of their own: STA and STZ
 * indexed from one (c8h_regx: it looks where the index leads), and what
 * tests or compares one (c8h_regr). */
static __attribute__((section(".text.compact.last"), noinline)) void c8_reg_form(C8Op *o, uint32_t key) {
    const C8Ctx c = s_c8_ctx[key >> 24];
    const uint32_t a = key & 0xffffffu, bank = a & 0xff0000u, opc = c8_byte(a);
    uint32_t h = CH_REGR, byte = c.mx & 2u, k = 0;
    switch (opc) {
    case 0x9du: h = CH_REGX; k = C8_REG_WR | C8_R_A << C8_REG_OP; break;
    case 0x99u: h = CH_REGX; k = C8_REG_WR | C8_R_A << C8_REG_OP | C8_REG_Y; break;
    case 0x9eu: h = CH_REGX; k = C8_REG_WR | C8_R_Z << C8_REG_OP; break;
    case 0xecu: case 0xccu: byte = c.mx & 1u; break;
    case 0x2cu: case 0xcdu: case 0x2du: case 0x0du: case 0x4du: break;
    default: return;
    }
    const uint32_t abs = c8_byte(bank | ((a + 1u) & 0xffffu)) | c8_byte(bank | ((a + 2u) & 0xffffu)) << 8;
    if ((c.db & 0x40u) || abs < 0x2100u || abs + (byte ? 1u : 2u) > 0x6000u) return;
    /* (A sound port that is tested stays a step: the run ends after it, which
     * is how the port-poll replay finds a wait and takes its laps at once.
     * With a form here Pitfall's ran them all, 0.06 ms a frame.) */
    if (h == CH_REGR && abs + (byte ? 0u : 1u) >= 0x2140u && abs < 0x2180u) return;
    c8_set_lit(o, k | (byte ? 0 : C8_REG_WORD) | (uint32_t)c.db << 16 | abs);
    o->h = s_c8_hx[h];
}
/* an instruction that ends a run (c8_make's ENDS_RUN) */
static inline bool c8_ends(uint32_t opc) {
    return (opc & 0x1fu) == 0x10u || opc == 0x80u || opc == 0x82u || opc == 0x4cu || opc == 0x5cu || opc == 0x20u || opc == 0x22u || opc == 0x60u || opc == 0x6bu || opc == 0xabu || opc == 0xfcu || opc == 0x28u || opc == 0x6cu || opc == 0x7cu || opc == 0xdcu;
}
/* the clocks of an instruction's n bytes, at key */
#define C8_FETCH(key, n) ((n) * (((key) & 0x808000u) == 0x808000u && s_c8_memsel ? 6u : 8u))
/* Is ad (and the next, for a word) a register a write to which cannot move an
 * event? (c8_io_quiet's list, without the sound ports.) */
static __attribute__((section(".text.compact.last"), noinline)) bool c8_reg_still(uint32_t ad, uint32_t word) {
    const uint32_t a = ad & 0xffffu, z = a + (word ? 1u : 0);
    if (ad & 0x400000u) return false;
    return (a >= 0x2100u && z < 0x2140u && a != 0x2133u && z != 0x2133u) || (a >= 0x2180u && z < 0x2184u) ||
           (a >= 0x4202u && z < 0x4207u) || (a >= 0x4300u && z < 0x4380u);
}
/* Where a DMA channel's register $43xx (or two of them, for a word) keeps its
 * value, or NULL: it takes more than a store. */
static __attribute__((section(".text.compact.last"), noinline)) void *c8_dma_field(uint32_t a, uint32_t word) {
    DmaChannel *const ch = C8_DMA_CH(a >> 4 & 7u);
    switch ((a & 15u) | (word ? 16u : 0)) {
    case 0x1: return &ch->bAdr;
    case 0x2: return (uint8_t *)&ch->aAdr + 1;   /* (the host is big-endian) */
    case 0x3: case 0x12: return &ch->aAdr;
    case 0x4: return &ch->aBank;
    case 0x5: return (uint8_t *)&ch->size + 1;
    case 0x6: case 0x15: return &ch->size;
    case 0x7: return &ch->indBank;
    case 0x8: return (uint8_t *)&ch->tableAdr + 1;
    case 0x9: case 0x18: return &ch->tableAdr;
    case 0xa: return &ch->repCount;
    default: return NULL;
    }
}
/* A new list's stores to registers that move no event. One that only keeps
 * its value, a DMA channel's, is a store as any other: nothing looks at it
 * before the run's event (HDMA run by the beam is one), so it needs neither
 * the clock nor the beam, and becomes part of the run it stands in. The rest
 * are entries for c8h_regw. */
static C8_LATE_FN uint32_t c8_regs(uint32_t first) {
    for (uint32_t i = first; i < s_c8_n; i++) {
        C8Op *const o = &s_c8_ops[i];
        if (o->h != s_c8_hx[CH_GEN] || C8_IS2(s_c8_key[i])) continue;
        const uint32_t k = c8_lit(o), r = k >> C8_REG_OP & 7u, w = k & C8_REG_WORD, key = s_c8_key[i];
        if (k == ~0u || !(k & C8_REG_WR) || !r || !c8_reg_still(k, w)) continue;
        void *const p = (k & 0xffffu) >= 0x4300u && c8_rom(key & 0xffffffu) ? c8_dma_field(k, w) : NULL;
        if (!p) { o->h = s_c8_hx[CH_REGW]; continue; }
        o->h = s_c8_hop[r == C8_R_A ? CO_STA : r == C8_R_X ? CO_STX : r == C8_R_Y ? CO_STY : CO_STZ][!w][w ? CM_IMM : CM_SL];
        c8_set_lit(o, C8_K(p));
        /* its clocks, and those of the run after it, into the entries of the run before it (c8_make_in's sum) */
        uint32_t clk = C8_FETCH(key, k & C8_REG_LONG ? 4u : 3u) + (w ? 12u : 6u);
        if (i + 2u < s_c8_n) clk += s_c8_clk[i + 2u];
        s_c8_clk[i] = clk;
        for (uint32_t j = i; j-- > first;) {
            if (C8_IS2(s_c8_key[j])) continue;   /* (an entry's second word) */
            if (!s_c8_clk[j] || c8_ends(c8_byte(s_c8_key[j] & 0xffffffu))) break;
            s_c8_clk[j] += clk;
        }
    }
    for (uint32_t i = first; i + 1u < s_c8_n; i++) if (C8_IS2(s_c8_key[i])) s_c8_key[i] = C8_KEY2 | s_c8_clk[i + 1u];
    return first;
}
/* A new list's stores to sound ports: entries for c8h_portw. (Not in
 * c8_make_in: larger, it would move what lies after it.) */
static C8_PORT_FN(c8_ports) uint32_t c8_ports(uint32_t first) {
    for (uint32_t i = first; i < s_c8_n; i++) {
        C8Op *const o = &s_c8_ops[i];
        if (o->h != s_c8_hx[CH_GEN] || C8_IS2(s_c8_key[i])) continue;
        const uint32_t k = c8_lit(o);
        if ((k & (C8_REG_WR | 0x40ffc0u)) == (C8_REG_WR | 0x2140u) && k >> C8_REG_OP & 7u &&
            (!(k & C8_REG_WORD) || (k & 0x3fu) != 0x3fu)) o->h = s_c8_hx[CH_PORTW];
        else c8_reg_form(o, s_c8_key[i]);
    }
    return c8_regs(first);
}
#define C8_MAY(x) (stop |= ram && (x))
#define C8_STOP (ram && stop)
static inline __attribute__((always_inline)) uint32_t c8_make_in(uint32_t key, const bool ram) {
#define C8_COST(a) (ram ? c8_ram_speed(a) : C8_SPEED(a))
#define C8_CODE(a) (ram ? c8_wram(a) != ~0u && ((a) & 0xffffu) >= (key & 0xffffu) : c8_rom(a))
#define C8_NAMED !ram
    bool stop = false;   /* (the code after this instruction may not be what it was: the list ends) */
    if (!C8_CODE(key)) return 0;
    if (s_c8_n + kC8Room > kC8Lists) { s_c8_full = true; return 0; }
    const uint32_t first = s_c8_n, bank = key & 0xff0000u;
    uint32_t cx = key & 0xff000000u, pc = key & 0xffffu;
    C8Ctx c = s_c8_ctx[key >> 24];
    g_c8_stats[0]++;
    enum { IN_RUN, ENDS_RUN, APART };   /* an entry in a run; its last; one outside any (it needs the clock, or is no instruction) */
#define C8LIT(v) c8_second(v)
    uint8_t part[kC8Room];
    for (int n = 0;; n++) {
        const uint32_t a = bank | pc, k = cx | a;
        if (n && (n >= kC8List || !C8_CODE(a) || C8_STOP || (C8_NAMED && c8_find(k)))) {   /* another list goes on */
            part[s_c8_n - first] = APART; c8_emit(c8_rom(a) ? s_c8_hx[CH_LINK] : s_c8_hx[CH_EXIT], 0, 1, k, false);
            if (c8_rom(a)) C8LIT(0u);
            break;
        }
        const bool mf = c.mx & 2, xf = c.mx & 1;
        const uint32_t opc = c8_byte(a);
        Op816 o = op816_decode((uint8_t)opc);
        const bool byte = op816_x(o.op) ? xf : mf;
        const uint32_t len = (uint32_t)c8_len(o, byte);
#define C8E(h, clk, v) (part[s_c8_n - first] = IN_RUN, c8_emit(h, clk, v, k, C8_NAMED))
#define C8X(h, clk, v) (part[s_c8_n - first] = (h) <= CH_EXIT ? APART : (h) == CH_LINK || (h) == CH_RET || (h) == CH_RTL || (h) == CH_PLB || (h) == CH_PLP || (h) == CH_JSRX || (h) == CH_JMPI ? ENDS_RUN : IN_RUN, c8_emit(s_c8_hx[h], clk, v, k, C8_NAMED))
        if (!C8_CODE(bank | ((pc + len - 1u) & 0xffffu))) { C8X(CH_EXIT, 0, 0); break; }   /* (it runs past the end of its bank) */
        if (o.op == OP_NONE) {
            /* (no form here: an instruction the lean loop runs is a single step, the rest is its or the big loop's) */
            if (opc == 0x82 && c8_rom(c8_target(a))) { C8X(CH_LINK, C8_COST(a) * 3u + 6u, 0); C8LIT(0u); break; }
            if ((opc == 0x44 || opc == 0x54) && c8_rom(bank | ((pc + 2u) & 0xffffu))) { C8X(CH_MOVE, 0, c8_byte(bank | ((pc + 1u) & 0xffffu)) | c8_byte(bank | ((pc + 2u) & 0xffffu)) << 8); break; }
            if (opc == 0xd4 || opc == 0xf4 || opc == 0x62) { C8X(CH_GEN, 0, 0); C8LIT(~0u); C8_MAY(true); pc = (pc + (opc == 0xd4 ? 2u : 3u)) & 0xffffu; continue; }
            if (opc == 0xfc && !ram && pc < 0xfffeu) { C8X(CH_JSRX, C8_SPEED(a) * 3u + 2u * 8u + 6u, c8_byte(a + 1u) | c8_byte(a + 2u) << 8); break; }   /* (its two reads of the table are charged as it runs) */
            if (opc != 0xfc && !ram && pc < 0xfffeu && (opc == 0x7c || opc == 0x6c || opc == 0xdc)) { C8X(CH_JMPI, C8_SPEED(a) * 3u + (opc == 0x7c ? 6u : 0u), c8_byte(a + 1u) | c8_byte(a + 2u) << 8); break; }   /* (and its reads) */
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
            if (o.mode == OM_IMM) {
                if (!byte) cyc++;
                C8E(s_c8_hop[d][byte][CM_IMM], fetch + (cyc > len ? (cyc - len) * 6u : 0u), byte ? b1 : b1 | b2 << 8);
                pc = (pc + len) & 0xffffu; continue;
            }
            if (!byte) cyc += rmw ? 2 : 1;
            uint32_t acc = rmw ? 2u * w : w, ptr = 0, v = 0, lit = 0, bus = 0, fix = ~0u;   /* (fix: the WRAM it reaches, when that is known) */
            int m = CM_GEN;
            const uint32_t dba = (uint32_t)c.db << 16, abs = b1 | b2 << 8;
            const bool dp = o.mode == OM_DP || o.mode == OM_DPX || o.mode == OM_DPY;
            uint32_t reg = ~0u;   /* the hardware register it reaches, when that is known */
            if (o.mode == OM_ABS || o.mode == OM_AL || (o.mode == OM_DP && !c.dk)) {
                const uint32_t ad = o.mode == OM_DP ? b1 : o.mode == OM_AL ? abs | b3 << 16 : dba | abs;
                const uint32_t wo = c8_wram(ad);
                const bool same = w == 1 || (ad & 0x1fffu) != 0x1fffu;
                if (wo != ~0u && same) { fix = wo; if (wo < 0x10000u) { m = CM_S; v = wo; } else { m = CM_SL; lit = C8_K(C8_RAM + wo); } bus = 8u * acc; }
                else if (wo == ~0u && same && !st && !rmw && C8_PAGE(ad)) { m = CM_SL; lit = C8_K(C8_PAGE(ad) + (ad & 0x1fffu)); bus = C8_COST(ad) * acc; }
                else if (wo == ~0u && !rmw) {
                    reg = ad;
                    /* (cyclesPerOpcode counts nothing but the bus for these) */
                    const uint32_t r = d == CO_STA || d == CO_LDA ? C8_R_A : d == CO_STX || d == CO_LDX ? C8_R_X : d == CO_STY || d == CO_LDY ? C8_R_Y : d == CO_STZ ? C8_R_Z : C8_R_NONE;
                    const bool hw = !(ad & 0x400000u) && (ad & 0xffffu) >= 0x2100u && (ad & 0xffffu) + w <= 0x6000u;
                    if (r && hw) reg |= r << C8_REG_OP | (byte ? 0 : C8_REG_WORD) | (o.mode == OM_AL ? C8_REG_LONG : 0);
                    else if (!byte) reg = ~0u;
                }
            } else if (o.mode == OM_DP) { m = CM_D; v = b1; bus = 8u * acc; if (c.dk == 2) cyc++, ptr = 0; }
            else if (o.mode == OM_ABX || o.mode == OM_ABY || o.mode == OM_ALX || (!c.dk && dp)) {
                const uint32_t ad = dp ? b1 : o.mode == OM_ALX ? abs | b3 << 16 : dba | abs;
                const bool y = o.mode == OM_ABY || o.mode == OM_DPY, ab = o.mode == OM_ABX || o.mode == OM_ABY;
                const bool cr = ab && !st && !rmw;   /* the read penalty: a page crossed, or a 16-bit index */
                const uint32_t wo = c8_wram(ad);
                const bool rd = !st && !rmw, al = o.mode == OM_ALX;
                /* (a form that looks the address up, CM_LX, has the price of slow memory, and gives back what fast ROM saves) */
                if (rd && al && ((wo != ~0u && wo >= (xf ? 0x2000u : 0) && (ad >> 16) != 0x7Eu) || (wo == ~0u && c8_rom(ad)))) { m = CM_LX; lit = ad; bus = 8u * acc; }
                else if (wo != ~0u && wo >= 0x10000u) { bus = 8u * acc; if (rd) { m = CM_XRX; v = abs; } else { m = CM_LX; lit = ad; } }
                else if (wo != ~0u) { m = (ad >> 16) == 0x7Eu ? CM_XHX : CM_XLX; v = wo; bus = 8u * acc; }
                else if (rd && c8_rom(ad)) { m = CM_XRX; v = abs; bus = C8_COST(ad) * acc; }
                if (m != CM_GEN) {
                    if (y) m++;
                    if (cr) { if (xf) m += CM_XLXC - CM_XLX; cyc++; }
                }
            } else if (!c.dk && !rmw) {
                const bool idy = o.mode == OM_IDY;
                m = idy ? CM_IDY : o.mode == OM_ILY ? CM_ILY : o.mode == OM_IDL ? CM_IDL : o.mode == OM_IDP ? CM_IDP : CM_GEN;
                ptr = (m == CM_ILY || m == CM_IDL) ? 3 : 2;
                v = b1; bus = 8u * (acc + ptr);
                if (idy && !st) { if (xf) m = CM_IDYC; cyc++; }
            }
            if (!st && !rmw && (o.mode == OM_ABS || o.mode == OM_AL)) {   /* a wait for the sound CPU: a port's read and a branch back to it */
                const uint32_t ad = o.mode == OM_AL ? abs | b3 << 16 : dba | abs, br = bank | ((pc + len) & 0xffffu);
                if (!(ad & 0x400000u) && (ad & 0xffffu) >= 0x2140u && (ad & 0xffffu) < 0x2180u && (ad & 3u) + w <= 4u &&
                    c8_rom(br) && c8_rom(br + 1u) && (c8_byte(br) & 0x1fu) == 0x10u && c8_target(br) == a) {
                    C8X(CH_PORT, 0, (w == 1 ? 1u : 3u) << (ad & 3u) | (fetch + 6u * w) << 8);
                    pc = (pc + len) & 0xffffu; continue;
                }
            }
            const uint32_t h = s_c8_hop[d][byte][m];
            const uint32_t ac = len + acc + ptr;
            C8_MAY(m == CM_GEN || !h || ((st || rmw) && (fix == ~0u || c8_ram_near(key, fix, w))));
            if (m == CM_GEN || !h) { C8X(CH_GEN, 0, 0); C8LIT(st && reg != ~0u ? reg | 1u << 31 : reg); }
            else { C8E(h, fetch + bus + (cyc > ac ? (cyc - ac) * 6u : 0u), v); if (m >= CM_SL) C8LIT(lit); }
            pc = (pc + len) & 0xffffu; continue;
        }
        const uint32_t in = cyc > len ? (cyc - len) * 6u : 0u;   /* (an instruction without data accesses) */
#define C8W(h) ((h) + (byte ? 0 : 1))
#define C8I(h) ((h) + (xf ? 0 : 1))
        int h = -1; uint32_t v = 0, clk = fetch + in;
        switch (o.op) {
        case OP_BR: case OP_BRA: case OP_JMP: case OP_JML:
            if (c8_rom(c8_target(a))) { C8X(CH_LINK, clk, 0); C8LIT(0u); } else C8X(CH_EXIT, clk, 0);
            if (o.op == OP_JMP || o.op == OP_JML) goto done;
            break;
        case OP_JSR: case OP_JSL: {
            if (!c8_rom(c8_target(a))) { C8X(CH_EXIT, 0, 0); goto done; }
            const uint32_t np = o.op == OP_JSL ? 3u : 2u;
            C8X(CH_LINK, fetch + 8u * np + (cyc > len + np ? (cyc - len - np) * 6u : 0u), 0);
            C8LIT((pc + len - 1u) & 0xffffu);   /* (the return address, in this bank) */
            goto done; }
        case OP_RTS: case OP_RTL: {
            const uint32_t np = o.op == OP_RTL ? 3u : 2u;
            C8X(np == 3u ? CH_RTL : CH_RET, fetch + 8u * np + (cyc > len + np ? (cyc - len - np) * 6u : 0u), np - 2u);
            goto done; }
        case OP_SEP: case OP_REP: {
            const bool sep = o.op == OP_SEP;
            if (sep && (b1 & 8u)) { C8X(CH_EXIT, 0, 0); goto done; }
            if (b1 & 0x82u) { C8X(CH_GENX, 0, 0); goto done; }
            const uint32_t bits = b1 >> 4 & 3u, mx = sep ? c.mx | bits : c.mx & ~bits;
            uint32_t nc = cx;
            if (mx != c.mx) {
                nc = c8_ctx_of(mx, !c.dk ? 0 : c.dk == 1 ? 0x100u : 1u, c.db);
                if (nc == ~0u) { C8X(CH_EXIT, 0, 0); goto done; }
            }
            C8X(sep ? CH_SEP : CH_REP, clk, nc >> 16 | b1);
            cx = nc; c = s_c8_ctx[nc >> 24];
            break; }
        case OP_CLC: h = CH_CLC; break; case OP_SEC: h = CH_SEC; break; case OP_CLV: h = CH_CLV; break;
        case OP_CLI: h = CH_CLI; break; case OP_SEI: h = CH_SEI; break;
        case OP_CLD: case OP_NOP: h = CH_NOP; break;       /* (D is clear in here) */
        case OP_INX: h = C8I(CH_INX8); break; case OP_INY: h = C8I(CH_INY8); break;
        case OP_DEX: h = C8I(CH_DEX8); break; case OP_DEY: h = C8I(CH_DEY8); break;
        case OP_TAX: h = C8I(CH_TAX8); break; case OP_TAY: h = C8I(CH_TAY8); break;
        case OP_TXY: h = C8I(CH_TXY8); break; case OP_TYX: h = C8I(CH_TYX8); break; case OP_TSX: h = C8I(CH_TSX8); break;
        case OP_TXA: h = C8W(CH_TXA8); break; case OP_TYA: h = C8W(CH_TYA8); break;
        case OP_INCA: h = C8W(CH_INCA8); break; case OP_DECA: h = C8W(CH_DECA8); break;
        case OP_ASLA: h = C8W(CH_ASLA8); break; case OP_LSRA: h = C8W(CH_LSRA8); break;
        case OP_ROLA: h = C8W(CH_ROLA8); break; case OP_RORA: h = C8W(CH_RORA8); break;
        case OP_XBA: h = CH_XBA; break; case OP_TXS: h = CH_TXS; break; case OP_TCS: h = CH_TCS; break;
        case OP_TSC: h = CH_TSC; break; case OP_TDC: h = CH_TDC; break;
        case OP_PHA: case OP_PHX: case OP_PHY: case OP_PLA: case OP_PLX: case OP_PLY: {
            const uint32_t w = byte ? 1u : 2u; if (!byte) cyc++;
            clk = fetch + 8u * w + (cyc > len + w ? (cyc - len - w) * 6u : 0u);
            h = C8W(o.op == OP_PHA ? CH_PHA8 : o.op == OP_PHX ? CH_PHX8 : o.op == OP_PHY ? CH_PHY8 :
                    o.op == OP_PLA ? CH_PLA8 : o.op == OP_PLX ? CH_PLX8 : CH_PLY8);
            break; }
        case OP_PHK: case OP_PHB: case OP_PHP: case OP_PLB:
            clk = fetch + 8u + (cyc > len + 1u ? (cyc - len - 1u) * 6u : 0u);
            if (o.op == OP_PLB) { C8X(CH_PLB, clk, 0); C8LIT(0u); goto done; }
            h = o.op == OP_PHP ? CH_PHP : CH_PHK; v = o.op == OP_PHK ? bank >> 16 : c.db; break;
        case OP_PHD: clk = fetch + 16u + (cyc > len + 2u ? (cyc - len - 2u) * 6u : 0u); h = CH_PHD; break;
        case OP_PLP: C8X(CH_PLP, fetch + 8u + 12u, 0); C8LIT(0u); goto done;
        case OP_PLD: case OP_TCD: C8X(CH_GENX, 0, 0); goto done;   /* (the context after it is not known) */
        default: C8X(CH_EXIT, 0, 0); goto done;                                /* (SED) */
        }
        if (h >= 0) C8X(h, clk, v);
        C8_MAY((h == CH_PHP || h == CH_PHK || h == CH_PHD || (h >= CH_PHA8 && h <= CH_PHY8 + 1)) && c8_wram(key) < 0x2000u);
        pc = (pc + len) & 0xffffu;
        if (o.op == OP_BRA) break;
        continue;
    done: break;
    }
#undef C8E
#undef C8LIT
#undef C8X
#undef C8W
#undef C8I
    for (uint32_t i = s_c8_n, sum = 0; i-- > first;) {
        const int pt = part[i - first];
        if (C8_IS2(s_c8_key[i])) continue;   /* (an entry's second word) */
        sum = pt == APART ? 0 : pt == ENDS_RUN ? s_c8_clk[i] : sum + s_c8_clk[i];
        s_c8_clk[i] = sum;
    }
    g_c8_stats[1] += s_c8_n - first;
    return c8_ports(first);
}
static C8_WAIT_FN(make) uint32_t c8_make(uint32_t key) { return c8_make_in(key, false); }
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
static C8_LATE_FN bool c8_link(C8Op *op) {
    const uint32_t key = s_c8_key[op - s_c8_ops], cx = key & 0xff000000u, a = key & 0xffffffu;
    if (op->k == 1) {   /* the list goes on in another */
        const uint32_t t = c8_get(key);
        if (!t) return false;
        c8_set_rel(op, &s_c8_ops[t]); op->h = s_c8_hx[CH_CONT];
        return true;
    }
    const uint32_t opc = c8_byte(a), to = c8_target(a), t = c8_get(cx | to);
    if (!t) return false;
    c8_set_rel(op, &s_c8_ops[t]);
    if ((opc & 0x1f) == 0x10) op[1].k = (uint16_t)CLK(op + 2);   /* (and the run after it) */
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
static C8_WAIT_FN(look) C8Op *c8_look(uint32_t key) {
    const uint32_t i = c8_get(key);
    g_c8_stats[7]++;
    if (!i) return NULL;
    C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
    r->key = key; r->op = (uint16_t)i; r->clk = (uint16_t)s_c8_clk[i];
    return &s_c8_ops[i];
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
    for (uint32_t last = 0;;) {
        const uint32_t key = KEY(op);
        if (!CLK(op)) break;                                    /* (the run ended before this entry) */
        const uint32_t opc = c8_byte(key), w = c8_words(op);
        const bool ends = c8_ends(opc);
        const uint32_t own = ends ? CLK(op) : CLK(op) - CLK(op + w);
        if (o == to) s_c8_left -= own;
        else { *o = (C8Op){ s_c8_hx[CH_PRE], (uint16_t)own }; KEY(o) = last; CLK(o) = 0; o++; }
        C8Op *const c = o;
        *o = *op; KEY(o) = last = key; CLK(o) = own; o++;
        if (w == 2u) { *o = op[1]; KEY(o) = C8_KEY2; CLK(o) = 0; o++; }
        if (ends && w == 2u && op->h != s_c8_hx[CH_LINK] && op->k) c->k = (uint16_t)(c8_rel(op) - c - 1);   /* (a transfer: to where it went) */
        if (ends && (opc & 0x1fu) == 0x10u) c[1].k = 0;         /* (not taken: to the entry below, which has no clocks) */
        op += w;
        if (!ends) continue;
        if (opc == 0x20u || opc == 0x22u) return to;
        break;
    }
    *o = (C8Op){ s_c8_hx[CH_CONT], 0 }; KEY(o) = KEY(op); CLK(o) = 0; KEY(o + 1) = C8_KEY2; CLK(o + 1) = 0; c8_set_lit(o, 0);
    c8_set_rel(o, op);
    return to;
}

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
    while (last > 1 && (C8_IS2(s_c8_key[i + last - 1u]) || (!s_c8_clk[i + last - 1u] && s_c8_ops[i + last - 1u].k == 1u && s_c8_ops[i + last - 1u].h == s_c8_hx[CH_EXIT]))) last--;
    const uint32_t a = key & 0xffffffu, z = s_c8_key[i + last - 1u];
    const Op816 o = op816_decode((uint8_t)c8_byte(z & 0xffffffu));
    const uint32_t mx = s_c8_ctx[z >> 24].mx;
    uint32_t len = (z - a & 0xffffu) + (o.op == OP_NONE ? 4u : (uint32_t)c8_len(o, op816_x(o.op) ? mx & 1u : mx & 2u));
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
            s_c8_key[s_c8_n - 1u] = 0;   /* (from before a flush it could be a second word's, and what comes next would take its clocks) */
        } else { s_c8_ram.last = s_c8_ram.next; s_c8_ram.next = (s_c8_ram.next + 1u) % kC8Rams; r = &s_c8_rams[s_c8_ram.last]; }
        s_c8_ram.stats[1]++;
    }
    return c8_ram_make(r, key) ? r->first : 0;
}

/* The assembly's side. The registers are in their homes; the rest of a run's
 * state is here. ip points past the entry being run (CUR). Each c8h_*
 * function does one rare thing whole and says how to go on. */
typedef struct {
    int64_t left;
    const C8Op *ip, *seg, *lxp;   /* seg: where control last came in; lxp: the transfer it came by, NULL a call or return */
    uint32_t n4, cx, wrote, limit;   /* n4: the words before seg, times 4 (near enough to the instructions: what stops a run that goes on too long); wrote: writes not yet in the epoch */
    uint32_t pc, last;            /* (when it is done) */
} C8Frame;
_Static_assert(offsetof(C8Frame, ip) == 8 && offsetof(C8Frame, cx) == 24 && offsetof(C8Frame, limit) == 32, "compact816_core.S");
enum { C8_ENTER, C8_GO, C8_DONE };   /* into the run at ip, charging it; on at ip; the run is over */
extern void c8a_run(C8Frame *f);
extern const char c8a_base[];
typedef struct { int16_t at, w, m, pad; const char *l; } C8Tab;
extern const C8Tab c8a_tab[];
#define C8H_FN __attribute__((section(".text.compact.step"), used))
#define CUR (f->ip - 1)
/* the instructions since control came in are counted, and it comes in at t */
static inline void c8h_take(C8Frame *f, const C8Op *t, const C8Op *by) {
    f->n4 += (uint32_t)((const char *)f->ip - (const char *)f->seg);
    f->lxp = by; f->ip = f->seg = t;
}
/* past CUR's second word, if it has one */
static inline void c8h_next(C8Frame *f) { if (C8_IS2(KEY(f->ip))) f->ip++; }
/* the key of the entry that o, the word before some entry, is of */
static inline uint32_t c8h_key(const C8Op *o) { const uint32_t k = KEY(o); return C8_IS2(k) ? KEY(o - 1) : k; }
static inline void c8h_begin(C8Frame *f) { C8_EPOCH(f->wrote); f->wrote = 0; }
static inline int c8h_done(C8Frame *f, uint32_t pc, uint32_t last) { f->pc = pc; f->last = last; return C8_DONE; }
/* entry i is in a slow copy: the one it was made from, whose key is k */
static C8_LATE_FN uint32_t c8h_unslow(uint32_t i, uint32_t k) {
    uint32_t n = kC8Room;
    for (i = s_c8_slowof[(i - kC8Lists) / kC8Slow]; s_c8_key[i] != k; i++) if (!--n) return 0;
    return i;
}
/* the end before entry ip */
C8H_FN int c8h_leave(C8Frame *f) {
    c8h_begin(f);
    const uint32_t k = KEY(f->ip);
    const uint32_t l = f->ip != f->seg ? c8h_key(f->ip - 1) : f->lxp ? c8h_key(f->lxp) : (k & 0xff0000u) | ((k - 1u) & 0xffffu);
    f->n4 += (uint32_t)((const char *)f->ip - (const char *)f->seg);
    /* where the next run most likely begins (in a slow copy: that instruction in the list it was made from) */
    uint32_t i = (uint32_t)(f->ip - s_c8_ops);
    if (i >= kC8Lists) i = c8h_unslow(i, k);
    s_c8_resume = i;
    return c8h_done(f, k & 0xffffffu, l & 0xffffffu);
}
C8H_FN int c8h_before(C8Frame *f) { f->ip--; f->left += CLK(f->ip); return c8h_leave(f); }
/* the event falls in this run, or before it */
C8H_FN int c8h_slow(C8Frame *f) {
    c8h_begin(f);
    f->left += CLK(f->ip);
    if (f->left <= 0) return c8h_leave(f);
    s_c8_left = f->left;
    f->n4 += (uint32_t)((const char *)f->ip - (const char *)f->seg);
    if (f->ip != f->seg) f->lxp = CUR;
    f->ip = f->seg = c8_slow(f->ip, f->lxp);
    f->left = s_c8_left;
    return C8_GO;
}
C8_LATE_FN __attribute__((used)) int c8h_link(C8Frame *f) {
    c8h_begin(f);
    f->ip--;
    if (c8_link((C8Op *)f->ip)) return C8_GO;
    f->left += CLK(f->ip);
    return c8h_leave(f);
}
/* An indexed read with 16-bit X or Y was given a form for the region its
 * base is in, and went outside it: from now on, a form for any address. */
static C8_FN void c8h_widen(const C8Op *op, uint32_t k) {
    const Op816 o = op816_decode((uint8_t)c8_byte(k));
    const C8Ctx c = s_c8_ctx[k >> 24];
    if ((c.mx & 1) || (o.mode != OM_ABX && o.mode != OM_ABY)) return;   /* (a long address has such a form from the start) */
    const int d = c8_data_op(o.op);
    if (d == CO_N) return;
    const C8H *const h = s_c8_hop[d][op816_x(o.op) ? 0 : c.mx >> 1];
    const C8H to = h[o.mode == OM_ABY ? CM_AY : CM_AX];
    if (!to || (op->h != h[CM_XLX] && op->h != h[CM_XLY] && op->h != h[CM_XHX] && op->h != h[CM_XHY])) return;   /* (those have this form's price) */
    const uint32_t a = k & 0xffffffu, bank = a & 0xff0000u, i = c8_find(k);   /* (op can be in a slow copy) */
    if (!i) return;
    const uint32_t abs = c8_byte(bank | ((a + 1u) & 0xffffu)) | c8_byte(bank | ((a + 2u) & 0xffffu)) << 8;
    s_c8_ops[i].k = (uint16_t)abs;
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
    const C8Op *const br = op + 1 + n;   /* (the LDA has two words) */
    if (!CLK(br) || (KEY(br) & 0xffffffu) != pc) return false;   /* (another list goes on in between) */
    const uint32_t lap = c + CLK(op + 2) + 6u;   /* (6: the branch taken) */
    if (s_c8_left <= (int64_t)(lap - c)) return false;
    const uint32_t w = c8_hv_work(mask);
    const int64_t by_left = (s_c8_left + c - 1) / lap; const uint32_t by_bits = (w + c - 1u) / lap + 1u;
    const uint32_t k = by_left < by_bits ? (uint32_t)by_left : by_bits;
    if (cmask) cpu_set_flag_C(v & 1u);   /* (the LSRs: bit 0 is watched too) */
    C8_WAITED(f, k, n + 1u);
    s_c8_left -= (int64_t)k * lap - c;
    f->n4 += 4u * k * (n + 1u);
    return true;
}
/* One step by the reference interpreter: an entry without a form of its own,
 * or one whose address is not plain this time. */
C8_WAIT_FN(step2) __attribute__((used)) int c8h_gen(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t k = KEY(op), adr = op->h == s_c8_hx[CH_GEN] ? c8_lit(op) : ~0u;
    s_c8_left = f->left + CLK(op);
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
    c8h_next(f);
    if (f->left <= 0 || C8_FAST() != s_c8_memsel) {   /* (the ROM's speed changed: every entry's clocks) */
        if (f->ip->h == s_c8_hx[CH_PRE]) { f->ip++; f->n4 -= 4u; }
        return c8h_leave(f);
    }
    return C8_ENTER;
}
/* one step; then wherever it stands, in whatever context */
C8_WAIT_FN(step2) __attribute__((used)) int c8h_genx(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t from = KEY(op) & 0xffffffu, opc = c8_byte(from);
    if ((opc == 0xfcu || opc == 0x7cu || opc == 0x6cu || opc == 0xdcu) && !C8_IND_OK(from, opc)) return c8h_before(f);   /* (its target is not ROM: the big loop's) */
    s_c8_left = f->left + CLK(op);
    c8_step(from, ~0u, 0);
    g_c8_stats[5]++;
    f->left = s_c8_left;
    const bool call = opc == 0x20u || opc == 0x22u || opc == 0xfcu || opc == 0x60u || opc == 0x6bu;
    const uint32_t to = (uint32_t)cpu_PB() << 16 | C8_STEP_PC(), last = call ? (to & 0xff0000u) | ((to - 1u) & 0xffffu) : from;
    const C8Op *t = NULL;
    if (f->left > 0 && !cpu_flag_D() && C8_FAST() == s_c8_memsel && (f->cx = c8_ctx_of(cpu_mx(), cpu_D(), cpu_DB())) != ~0u) t = c8_look(f->cx | to);
    c8h_take(f, t, call ? NULL : op);
    if (!t) return c8h_done(f, to, last);
    const uint32_t n = f->n4 >> 2;
    if (n > 4u * kC8Run || (!call && c8_backward(from, to) && (n > kC8Run || !C8_BACK(to, cpu_A(), cpu_X(), cpu_Y())))) return c8h_leave(f);
    return C8_ENTER;
}
/* A branch or jump back, taken; the branch's own clocks are off left. (A
 * short one at the run's start is not asked about: c8_link.) */
C8_WAIT_FN(step2) __attribute__((used)) int c8h_back(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t n0 = f->n4 >> 2;
    c8h_take(f, c8_rel(op), op);
    const uint32_t to = KEY(f->ip) & 0xffffffu, from = KEY(op) & 0xffffffu;
    cpu_set_PB((uint8_t)(to >> 16));
    if (n0 < 11 && from - to <= kC8Loop && !((from ^ to) & 0xff0000u)) {
        const uint32_t opc = c8_byte(from);
        if (opc == 0x80u || (opc & 0x1fu) == 0x10u) return C8_ENTER;
    }
    if (f->left <= 0) return c8h_leave(f);
    const uint32_t n = f->n4 >> 2;
    if (n > kC8Run || !C8_BACK(to, cpu_A(), cpu_X(), cpu_Y())) return c8h_leave(f);
    return C8_ENTER;
}
C8_WAIT_FN(step2) __attribute__((used)) int c8h_ret(C8Frame *f) {
    c8h_begin(f);
    const uint32_t s = cpu_S(), lng = CUR->k;
    if (((s + 2u + lng) & 0xffffu) > f->limit) return c8h_before(f);
    if (s >= 0x2000u - 3u) return c8h_genx(f);
    const uint32_t pb = lng ? C8_RAM[s + 3] : cpu_PB();
    const uint32_t to = (((C8_RAM[s + 1] | (uint32_t)C8_RAM[s + 2] << 8) + 1u) & 0xffffu) | pb << 16, key = f->cx | to;
    cpu_set_S((uint16_t)(s + 2u + lng)); cpu_set_PB((uint8_t)pb);
    const C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
    const C8Op *const t = r->key == key ? &s_c8_ops[r->op] : c8_look(key);
    c8h_take(f, t, NULL);
    if (!t) return c8h_done(f, to, (to & 0xff0000u) | ((to - 1u) & 0xffffu));
    return f->n4 >> 2 > 4u * kC8Run ? c8h_leave(f) : C8_ENTER;
}
C8_WAIT_FN(step2) __attribute__((used)) int c8h_plb(C8Frame *f) {   /* (the context after it: looked up) */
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
        t = r->key == key ? &s_c8_ops[r->op] : c8_look(key);
    }
    if (t) c8_set_rel((C8Op *)op, t);   /* (for the next time: compact816_core.S's MEMO) */
    c8h_take(f, t, op);
    return t ? C8_ENTER : c8h_done(f, to, from);
}
/* STA, STX, STY, STZ to a sound port known in advance: c8h_gen's case, without
 * the rest of it. */
__attribute__((used)) C8_PORT_FN(c8h_portw) int c8h_portw(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t k = KEY(op), adr = c8_lit(op), r = adr >> C8_REG_OP & 7u, n = adr & C8_REG_LONG ? 4u : 3u;
    s_c8_left = f->left + CLK(op);
    const uint32_t v = r == C8_R_A ? cpu_A() : r == C8_R_X ? cpu_X() : r == C8_R_Y ? cpu_Y() : 0;
    C8_PORT_WR(adr, v, n * C8_SPEED(k & 0xffffffu), ((k & 0xff0000u) | ((k + n - 1u) & 0xffffu)) << 8 | (n == 4u ? adr >> 16 & 0xffu : adr >> 8 & 0xffu));
    f->left = s_c8_left;
    c8h_next(f);
    if (f->left > 0) return C8_ENTER;
    if (f->ip->h == s_c8_hx[CH_PRE]) { f->ip++; f->n4 -= 4u; }
    return c8h_leave(f);
}
/* JSR (a,X): the table in plain memory, the stack in the first 8 KB. (The
 * context stays; as after any call, the progress rule is not asked.) */
C8_WAIT_FN(jsrx) __attribute__((used)) int c8h_jsrx(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t from = KEY(op) & 0xffffffu, bank = from & 0xff0000u, s = cpu_S();
    const uint32_t a0 = bank | ((op->k + cpu_X()) & 0xffffu), a1 = bank | ((a0 + 1u) & 0xffffu);
    const uint8_t *const p0 = C8_PAGE(a0), *const p1 = C8_PAGE(a1);
    if (s - 2u >= 0x1ffeu || !p0 || !p1) return c8h_genx(f);
    const uint32_t to = bank | p0[a0 & 0x1fffu] | (uint32_t)p1[a1 & 0x1fffu] << 8, ret = from + 2u, key = f->cx | to;
    if (!c8_rom(to)) return c8h_before(f);   /* (the big loop's) */
    C8_RAM[s] = (uint8_t)(ret >> 8); C8_RAM[s - 1u] = (uint8_t)ret;
    cpu_set_S((uint16_t)(s - 2u));
    C8_EPOCH(2);
    f->left -= C8_SPEED(a0) + C8_SPEED(a1);
    const C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
    const C8Op *const t = r->key == key ? &s_c8_ops[r->op] : c8_look(key);
    c8h_take(f, t, NULL);
    if (!t) return c8h_done(f, to, bank | ((to - 1u) & 0xffffu));
    return f->n4 >> 2 > 4u * kC8Run ? c8h_leave(f) : C8_ENTER;
}
/* PLP: as PLB, the context after it is looked up. (A set D flag is a step's.) */
C8_LATE_FN __attribute__((used)) int c8h_plp(C8Frame *f) {
    c8h_begin(f);
    const uint32_t s = cpu_S();
    if (s >= 0x2000u - 1u || (C8_RAM[s + 1] & 8u)) return c8h_genx(f);
    const C8Op *const op = CUR;
    const uint32_t v = C8_RAM[s + 1], from = KEY(op) & 0xffffffu, to = (from & 0xff0000u) | ((from + 1u) & 0xffffu);
    cpu_set_S((uint16_t)(s + 1u)); cpu_set_P_mxid((uint8_t)(v & 0x34u));
    cpu_set_flag_C(v & 1u); cpu_set_flag_V(v >> 6 & 1u); C8_SET_NZ((v & 0x80u) << 9 | (~v >> 1 & 1u));
    if (v & 0x10u) { cpu_set_X(cpu_X() & 0xffu); cpu_set_Y(cpu_Y() & 0xffu); }
    f->cx = c8_ctx_of(v >> 4 & 3u, cpu_D(), cpu_DB());
    const C8Op *t = NULL;
    if (f->cx != ~0u) {
        const uint32_t key = f->cx | to;
        const C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
        t = r->key == key ? &s_c8_ops[r->op] : c8_look(key);
    }
    if (t) c8_set_rel((C8Op *)op, t);   /* (for the next time: compact816_core.S's MEMO) */
    c8h_take(f, t, op);
    return t ? C8_ENTER : c8h_done(f, to, from);
}
/* JMP (a), JMP (a,X), JML [a]: the pointer in plain memory, its target in ROM. */
C8_WAIT_FN(jmpi) __attribute__((used)) int c8h_jmpi(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t from = KEY(op) & 0xffffffu, bank = from & 0xff0000u, opc = c8_byte(from), in = opc == 0x7cu ? bank : 0;
    uint32_t a = op->k + (opc == 0x7cu ? cpu_X() : 0), to = 0, clk = 0;
    for (uint32_t i = 0, n = opc == 0xdcu ? 3u : 2u; i < n; i++, a++) {
        const uint32_t at = in | (a & 0xffffu);
        const uint8_t *const p = C8_PAGE(at);
        if (!p) return c8h_genx(f);
        to |= (uint32_t)p[at & 0x1fffu] << 8 * i; clk += C8_SPEED(at);
    }
    if (opc != 0xdcu) to |= bank;
    if (!c8_rom(to)) return c8h_before(f);   /* (the big loop's) */
    cpu_set_PB((uint8_t)(to >> 16));
    f->left -= clk;
    const uint32_t key = f->cx | to;
    const C8Ret *const r = &s_c8_ret[(key ^ key >> 8) & (kC8Ret - 1)];
    const C8Op *const t = r->key == key ? &s_c8_ops[r->op] : c8_look(key);
    c8h_take(f, t, op);
    if (!t) return c8h_done(f, to, from);
    const uint32_t n = f->n4;   /* (words times 4) */
    if (n > 16u * kC8Run || (c8_backward(from, to) && (f->left <= 0 || n > 4u * kC8Run || !C8_BACK(to, cpu_A(), cpu_X(), cpu_Y())))) return c8h_leave(f);
    return C8_ENTER;
}
/* the end of an entry that made an access by c8_reg */
static inline int c8h_reg_end(C8Frame *f) {
    f->left = s_c8_left;
    c8h_next(f);
    if (f->left > 0 && C8_FAST() == s_c8_memsel) return C8_ENTER;
    if (f->ip->h == s_c8_hx[CH_PRE]) { f->ip++; f->n4 -= 4u; }
    return c8h_leave(f);
}
/* STA, STX, STY, STZ to a register named in advance that moves no event */
C8_WAIT_FN(regw) __attribute__((used)) int c8h_regw(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t key = KEY(op), k = c8_lit(op), r = k >> C8_REG_OP & 7u;
    s_c8_left = f->left;
    C8_REG_PUT(k, r == C8_R_A ? cpu_A() : r == C8_R_X ? cpu_X() : r == C8_R_Y ? cpu_Y() : 0, C8_FETCH(key, k & C8_REG_LONG ? 4u : 3u), key);
    return c8h_reg_end(f);
}
/* STA a,X; STA a,Y; STZ a,X from a register's address on */
C8_WAIT_FN(regw) __attribute__((used)) int c8h_regx(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t key = KEY(op), k = c8_lit(op), bank = key & 0xff0000u, ad = (k & 0xffffffu) + (k & C8_REG_Y ? cpu_Y() : cpu_X());
    if (((ad ^ k) & 0xff0000u) || (ad & 0xffffu) + (k & C8_REG_WORD ? 2u : 1u) > 0x6000u) return c8h_gen(f);
    s_c8_left = f->left;
    const uint32_t to = (k & 0xff000000u) | ad, v = (k >> C8_REG_OP & 7u) == C8_R_A ? cpu_A() : 0;
    if (c8_reg_still(ad, k & C8_REG_WORD)) C8_REG_PUT(to, v, C8_FETCH(key, 3u), key);
    else c8_reg(to, v, 3u * C8_SPEED(key & 0xffffffu), (bank | ((key + 2u) & 0xffffu)) << 8 | (k >> 8 & 0xffu));
    s_c8_left -= 6;   /* (the cycle the index takes) */
    return c8h_reg_end(f);
}
/* BIT, CMP, CPX, CPY, AND, ORA, EOR a: a register */
C8_WAIT_FN(regw) __attribute__((used)) int c8h_regr(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t key = KEY(op), k = c8_lit(op), bank = key & 0xff0000u, opc = c8_byte(key & 0xffffffu), w = k & C8_REG_WORD, m = w ? 0xffffu : 0xffu;
    s_c8_left = f->left;
    const uint32_t v = c8_reg(k, 0, 3u * C8_SPEED(key & 0xffffffu), (bank | ((key + 2u) & 0xffffu)) << 8 | (k >> 8 & 0xffu)) & m;
    const uint32_t a = cpu_A();
    uint32_t r;
    if (opc == 0x2cu) {
        const uint32_t hi = w ? v : v << 8;
        cpu_set_flag_V(hi >> 14 & 1u); C8_SET_NZ((hi & 0x8000u) << 1 | ((a & v) != 0));
        return c8h_reg_end(f);
    }
    if (opc & 0x80u) {
        const uint32_t x = (opc == 0xcdu ? a : opc == 0xecu ? cpu_X() : cpu_Y()) & m;
        cpu_set_flag_C(x >= v); r = (x - v) & m;
    } else {
        r = (opc == 0x2du ? a & v : opc == 0x0du ? a | v : a ^ v) & m;
        cpu_set_A((uint16_t)((a & ~m) | r));
    }
    C8_SET_NZ(w ? r : r << 8);
    return c8h_reg_end(f);
}
/* The read at address at of such a wait, c clocks long, whole. */
static C8_WAIT_FN(wait) void c8h_poll(uint32_t at, uint32_t ports, uint32_t c) {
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
    uint32_t v = C8_PORT_RD(adr | (w ? C8_REG_WORD : 0), c - 6u * (w + 1u), last << 8 | c8_byte(last)) & m;
    if (opc == 0xcdu || opc == 0xcfu || opc == 0xecu || opc == 0xccu) { cpu_set_flag_C((reg & m) >= v); v = (reg - v) & m; }
    else if (opc == 0xaeu) cpu_set_X((uint16_t)v);
    else if (opc == 0xacu) cpu_set_Y((uint16_t)v);
    else cpu_set_A((uint16_t)(w ? v : (reg & 0xff00u) | v));
    C8_SET_NZ(w ? v : v << 8);
}
#ifndef C8_HOST
/* In such a wait, its read made and its branch (at br) about to go back: both
 * CPUs in one small loop (apu_pair.inc), for as long as the 65816 does only
 * what that knows, which is a sound upload. 0: not so, nothing done. 1: it is
 * at br again, in the same wait. 2: elsewhere, and the run goes on there. */
static C8_PORT_FN(c8h_pair) int c8h_pair(C8Frame *f, uint32_t br) {
    extern bool rtl_apu_pair(ApuPair *p, uint64_t event);
    const uint32_t mx = cpu_mx();
    ApuPair p;
    if (!s_lean_event || !s_beam_next_event || g_snes->inIrq || g_refresh_charged_upto != g_master_cycles || cpu_flag_D()) return 0;
    p.pc = br; p.a = cpu_A(); p.x = cpu_X(); p.y = cpu_Y(); p.nz = cpu_nz(); p.c = cpu_flag_C(); p.v = cpu_flag_V();
    p.d = cpu_D(); p.db = cpu_DB(); p.mx = mx; p.phase = (uint32_t)g_refresh_phase; p.fast = g_memsel ? 6u : 8u;
    p.page = (const uint8_t *const *)g_cpu_fast_read_page; p.wram = C8_RAM; p.cycles = cyclesPerOpcode; p.bus_adr = ~0u;
    if (!rtl_apu_pair(&p, s_lean_event < s_beam_next_event ? s_lean_event : s_beam_next_event)) return 0;
    cpu_set_A((uint16_t)p.a); cpu_set_X((uint16_t)p.x); cpu_set_Y((uint16_t)p.y); cpu_set_flag_C((uint8_t)p.c); C8_SET_NZ(p.nz);
    if (p.mx != mx) cpu_set_P_mxid((uint8_t)((cpu_P_mxid() & ~0x30u) | p.mx << 4));
    /* the clock, and what the accesses leave (c8_port_rd, c8_port_wr) */
    g_coprocessor_master_cycles = g_refresh_charged_upto = g_master_cycles; g_refresh_phase = p.phase;
    bridge_c8_event_update();
    s_c8_left = (int64_t)(C8_EVENT - g_master_cycles);
    s_apu_pending_master = (p.reads ? 0 : s_apu_pending_master) + p.unread;
    s_interp_volatile_read_epoch += p.reads; s_interp_continuous_read_epoch += p.reads; s_interp_idle_live_epoch += p.reads;
    s_port_reads += p.reads; s_port_vol += p.reads; s_port_cont += p.reads;
    g_interp_bridge_write_epoch += p.writes;
    for (uint32_t i = 0; i < 4; i++) if (p.seen >> i & 1u) {
        const uint8_t v = g_snes->apu->outPorts[i];
        s_step_port_mask |= (uint8_t)(1u << i); s_step_port_val[i] = v; c8_port_seen(0x2140u + i, v);
    }
    if (p.bus_adr != ~0u) { g_open_bus = (uint8_t)p.bus; g_snes->cart->cpuBusAddress = p.bus_adr; }
    f->n4 += 4u * p.n;
    if (p.pc == br && p.mx == mx) return 1;
    f->left = s_c8_left;
    f->cx = c8_ctx_of(cpu_mx(), cpu_D(), cpu_DB());
    const C8Op *const t = f->cx == ~0u ? NULL : c8_look(f->cx | p.pc);
    c8h_take(f, t, NULL);
    if (!t) c8h_done(f, p.pc, p.last);
    return 2;
}
#endif
/* A wait for the sound CPU: a read of a port and a branch back to it. The
 * read is made. If the branch would go back, the laps that would find the
 * same are taken at once (c8_port_work) and the read after them is made. k:
 * the ports read, and from bit 8 the read's clocks. */
C8_WAIT_FN(port) __attribute__((used)) int c8h_port(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t a = KEY(op) & 0xffffffu, c = op->k >> 8;
    s_c8_left = f->left;
    s_c8_poll = true;
    c8h_poll(a, op->k & 0xffu, c);
    const uint32_t br = KEY(op + 1) & 0xffffffu, b = c8_byte(br);
    if (CLK(op + 1) && (b & 0x1fu) == 0x10u && c8_target(br) == a && s_c8_left > 0) {
        const uint32_t sel = b >> 6, z = !(cpu_nz() & 0xffffu), n = cpu_nz() >= 0x8000u;
        const uint32_t lap = c + CLK(op + 1) + 6u;   /* (6: the branch taken) */
        if ((sel == 0 ? n : sel == 1 ? cpu_flag_V() : sel == 2 ? cpu_flag_C() : z) == (b >> 5 & 1u) && s_c8_left > (int64_t)(lap - c)) {
            if (C8_PAIR(f, br) == 2) { s_c8_poll = false; if (!f->ip) return C8_DONE; goto on; }
            C8_PORT_HEAD(br, a);
            const uint32_t w = c8_port_work(op->k & 0xffu);
            /* (left cut short: laps not taken now are taken at the next poll) */
            const uint32_t left = s_c8_left < 1 << 30 ? (uint32_t)s_c8_left : 1u << 30;
            const uint32_t by_left = (left + c - 1u) / lap, by_port = (w + c - 1u) / lap + 1u;
            if (w == ~0u) {   /* the wait is the port-poll replay's (interp_bridge.c): as any other port's read, it ends the run */
                s_c8_poll = false; g_c8_stats[5]++;
                C8_NOT_AHEAD();
                f->left = s_c8_left;
                return c8h_leave(f);
            }
            const uint32_t k = by_left < by_port ? by_left : by_port;
            if (k) {
                C8_WAITED(f, k, 2u);
                s_c8_left -= (int64_t)k * lap - c;
                f->n4 += 8u * k;
                c8h_poll(a, op->k & 0xffu, c);
            }
        }
    }
    s_c8_poll = false;
    g_c8_stats[5]++;
    f->left = s_c8_left;
on:
    if (f->left <= 0 || f->n4 >> 2 > 4u * kC8Run) return c8h_leave(f);
    C8_POLLED();
    return C8_ENTER;
}
/* MVP, MVN: bytes from plain memory to WRAM, as many as there is time for,
 * each an instruction of its own that repeats itself. k: the bank it writes,
 * and above bit 8 the bank it reads. Anything else is left to the lean
 * loop. A repeat does not ask the progress rule: A is new each time. */
C8_WAIT_FN(port) __attribute__((used)) int c8h_move(C8Frame *f) {
    c8h_begin(f);
    const C8Op *const op = CUR;
    const uint32_t from = KEY(op) & 0xffffffu, bank = from & 0xff0000u, opc = c8_byte(from), db = op->k & 0xffu, sb = (op->k & 0xff00u) << 8;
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
    f->n4 += 4u * (done - 1u);
    const uint32_t to = a == 0xffffu ? bank | ((from + 3u) & 0xffffu) : from;
    const C8Op *t = NULL;
    if (a == 0xffffu && f->left > 0 && (f->cx = c8_ctx_of(cpu_mx(), cpu_D(), db)) != ~0u) t = c8_look(f->cx | to);
    c8h_take(f, t, op);
    if (!t) return c8h_done(f, to, from);
    return f->n4 >> 2 > 4u * kC8Run ? c8h_leave(f) : C8_ENTER;
}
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
    return f.n4 >> 2;
}

#ifndef C8_HOST
static __attribute__((cold, noinline)) void c8_first(void) { uint32_t u; c8_core(0, &u, &u); s_c8_full = true; }
/* One run, for the loops round it (c8_loop, bridge_lean_run): the
 * instructions run (0: none, interpret one step), pc and g_c8_prev set. */
static C8_STEP_FN __attribute__((noinline)) uint32_t c8_run(CpuState *cpu, Interp816 *in, uint32_t pc24, long room) {
    s_c8_cpu = cpu; s_c8_in = in;
    if (s_c8_depth == kC8Depth) return 0;
    if (room <= 8 * kC8Run || cpu_flag_D() || !cpu_wram_store_plain()) return 0;
    if (!s_c8_n) c8_first();
    if (s_c8_full || C8_FAST() != s_c8_memsel) {
        if (s_c8_depth) return 0;   /* (a run inside another's step: its lists are in use) */
        c8_flush();
    }
    bridge_c8_event_update();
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
    in->pc = (uint16_t)to; g_c8_prev = last;
    g_c8_stats[3]++; g_c8_stats[4] += n;
    return n;
}
#endif
