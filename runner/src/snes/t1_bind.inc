/* Tier 1 on the N64 (docs/n64/TIER1_C.md, step 2): the game's Tier 1 C
 * (tools/n64/t1/t1gen, written into the build directory at build time and
 * never committed) bound to the runtime, and t1_run, which the lean loop
 * calls where it would call jit816_run.
 *
 * Included into interp_bridge.c after jit816.inc (SNESRECOMP_TIER1), so the
 * generated C sees the bus functions and state translated code uses, and
 * the compiler can inline them. Tier 1 stands where translated code stands
 * (the contract: docs/n64/TIER1_C.md, "The N64 contract"):
 * - the registers stay in their FPU homes: T1_IN reads one, T1_OUT writes
 *   one at an exit (N and Z in the lazy nz form, M/X/D/I in P_mxid);
 * - in the HLE draft no clock (the 65816's work costs none); else main's
 *   clock (t1c.h, g_t1c_master): t1_left is the JIT's JR, the clock is
 *   written out before a C bus function and the time taken again after,
 *   and the open-bus latch follows plain RAM and ROM accesses as
 *   translated code keeps it (JIT_LATCH);
 * - WRAM the lifter proved is g_ram itself; other reads go through the
 *   fast page map, then the JIT's bus functions (jit_rd8, jit_wr8);
 * - a hardware register at a constant address calls the register-only bus
 *   function for its class (sound port or not), and keeps or drops the
 *   event times by jit_io_quiet, both chosen when the C is compiled;
 * - the event test, return limit, call records and last pc are the JIT's. */
#if !SNESRECOMP_JIT816 || !SNESRECOMP_JIT_REG_DIRECT
#error "SNESRECOMP_TIER1 stands in for the JIT: it needs SNESRECOMP_JIT816 and SNESRECOMP_JIT_REG_DIRECT"
#endif

#define T1_BOUND 1
/* 1: the generated functions are compiled for size (-Os); 0, the reference:
 * as the rest (docs/n64/CODE_SIZE.md). */
#ifndef SNESRECOMP_T1_OS
#define SNESRECOMP_T1_OS 0
#endif
/* Tier 1's code, data and table in sections of their own, which the link
 * puts after the pinned runtime code, in blocks of whole 16 KB
 * (n64/tier1_order.ld): the rest of the program keeps its places in the
 * caches, as in a build without Tier 1. */
#define T1_FN __attribute__((section(".text.tier1")))
#define T1_DATA __attribute__((section("tier1.data")))
#define T1_TABLE __attribute__((section(".rodata.tier1")))
/* A function the generated code calls: never inlined, and kept under its
 * own name even where the program's every caller got a clone or a copy
 * inlined, since the left-out code's units (below) are linked to it by
 * that name. */
#define T1_KEPT __attribute__((noinline, used))
typedef struct T1Cpu {
    uint16_t pc;
    uint32_t insns, cycles;   /* (cycles: not counted; main's clock is t1_left) */
    int32_t budget;
    uint32_t depth;           /* native calls in progress */
    uint32_t last;            /* the lean loop's last pc (g_jit816_prev) */
} T1Cpu;
typedef int (*T1Fn)(T1Cpu *cpu, int entry);
typedef struct { uint32_t key; T1Fn fn; int entry; } T1Entry;

/* the registers */
#define T1_IN_a() cpu_A()
#define T1_IN_x() cpu_X()
#define T1_IN_y() cpu_Y()
#define T1_IN_s() cpu_S()
#define T1_IN_d() cpu_D()
#define T1_IN_db() cpu_DB()
#define T1_IN_pb() cpu_PB()
#define T1_IN_n() cpu_flag_N()
#define T1_IN_v() cpu_flag_V()
#define T1_IN_mf() cpu_m_flag()
#define T1_IN_xf() cpu_x_flag()
#define T1_IN_df() cpu_flag_D()
#define T1_IN_i() cpu_flag_I()
#define T1_IN_z() cpu_flag_Z()
#define T1_IN_c() cpu_flag_C()
#define T1_OUT_a(v) cpu_set_A(v)
#define T1_OUT_x(v) cpu_set_X(v)
#define T1_OUT_y(v) cpu_set_Y(v)
#define T1_OUT_s(v) cpu_set_S(v)
#define T1_OUT_d(v) cpu_set_D(v)
#define T1_OUT_db(v) cpu_set_DB(v)
#define T1_OUT_pb(v) cpu_set_PB(v)
#define T1_OUT_v(v) cpu_set_flag_V((v) & 1u)
#define T1_OUT_c(v) cpu_set_flag_C((v) & 1u)
/* (nz through the empty asm the other registers' stores use: without it
 * GCC 16 can fold a byte load into the FPU store and fail, as cpu_regs.h
 * describes; seen with Tier 1's N and Z from a loaded byte) */
static inline __attribute__((always_inline)) void t1_set_nz(uint32_t v) { __asm__("" : "+r"(v)); cpu_set_nz(v); }
#define T1_OUT_NZ(n, z) t1_set_nz(((n) & 1u ? 0x10000u : 0u) | ((z) & 1u ? 0u : 1u))
#define T1_OUT_NZ8(x) t1_set_nz((uint32_t)(uint8_t)(x) << 8)
#define T1_OUT_NZ16(x) t1_set_nz((uint16_t)(x))
/* N and Z in the lazy form itself (OPT_LOCALS) */
#define T1_IN_NZRAW() cpu_nz()
#define T1_OUT_NZRAW(r) t1_set_nz(r)
#define T1_OUT_P(m, x, d, i) cpu_set_P_mxid(((m) & 1u) << 5 | ((x) & 1u) << 4 | ((d) & 1u) << 3 | ((i) & 1u) << 2)

/* main's clock (not in the HLE draft; docs/n64/TIER1_C.md, "Tier 1 on
 * main"): t1_left is the time before what translated code counts down to
 * (its JR), lowered by the C at each instruction's end. Around a C bus
 * function the clock is written out from it and it is taken again after
 * (jit_syncout_body, jit_syncin): DMA moves the clock, a register the
 * event. T1_SUR: an access's speed over 6, as bridge_timing_bus charges
 * it. T1_LV: the open-bus latch after a plain access (JIT_LATCH). */
#if !SNESRECOMP_HLE_DRAFT
#ifdef T1_COLD_UNIT
extern T1_DATA int64_t t1_left;   /* (its section, so a unit reaches it by its address, not by $gp) */
#else
T1_DATA int64_t t1_left;   /* (64 bits, as JR: the event may be dropped to 0, far below the clock) */
#endif
#define T1_EVENT (SNESRECOMP_JIT_LAZY_REFRESH ? s_jit_event : s_lean_event)
static inline __attribute__((always_inline)) void t1_clk_out(void) {
    const uint64_t now = T1_EVENT - (uint64_t)t1_left;
    const uint64_t d = now - g_master_cycles;
    g_master_cycles = now;
    g_coprocessor_master_cycles = now;
    s_apu_pending_master += d;
}
static inline __attribute__((always_inline)) void t1_clk_in(void) {
    t1_left = (int64_t)(T1_EVENT - g_master_cycles);
}
#define T1_SUR(a) (cpu_region_speed_inline(a) - 6u)
#define T1_LV(v) (g_open_bus = (uint8_t)(v))
#else
static inline __attribute__((always_inline)) void t1_clk_out(void) {}
static inline __attribute__((always_inline)) void t1_clk_in(void) {}
#define T1_LV(v) ((void)0)
#endif

/* memory */
#define T1_PAGE(a) ((a) >> kCpuFastMapPageShift)
/* the open-bus latch a slow read finds (l: the instruction's last byte's
 * address << 8 | the byte), as translated code sets it */
static inline __attribute__((always_inline)) void t1_latch(uint32_t l) {
    g_open_bus = (uint8_t)l;
    g_snes->cart->cpuBusAddress = l >> 8;
}
static T1_FN T1_KEPT uint32_t t1_rd_slow(uint32_t a, uint32_t l) { t1_latch(l); t1_clk_out(); const uint32_t v = jit_rd8(a); t1_clk_in(); return v; }
static inline __attribute__((always_inline)) uint32_t t1_rd(uint32_t a, uint32_t l) {
    const uint8_t *const p = g_cpu_fast_read_page[T1_PAGE(a)];
    if (__builtin_expect(p != NULL, 1)) { const uint32_t v = p[a & 0x1fffu]; T1_LV(v); return v; }
    return t1_rd_slow(a, l);
}
static inline __attribute__((always_inline)) uint32_t t1_rdr(uint32_t a) {   /* (a read t1opt classed ROM) */
    const uint8_t *const p = g_cpu_fast_read_page[T1_PAGE(a)];
    if (__builtin_expect(p != NULL, 1)) { const uint32_t v = p[a & 0x1fffu]; T1_LV(v); return v; }
    t1_clk_out(); const uint32_t v = jit_rd8(a); t1_clk_in(); return v;
}
static T1_FN T1_KEPT void t1_wr_slow(uint32_t a, uint32_t v) { t1_clk_out(); jit_wr8(a, v); t1_clk_in(); }
static inline __attribute__((always_inline)) void t1_wr(uint32_t a, uint32_t v) {
    if ((uint32_t)(g_cpu_fast_page_kind[T1_PAGE(a)] - kCpuFastMapWram) < 2u) {   /* WRAM or its low mirror (stores are plain: t1_run) */
        ((uint8_t *)g_cpu_fast_read_page[T1_PAGE(a)])[a & 0x1fffu] = (uint8_t)v;
        T1_LV(v);
        g_interp_bridge_write_epoch++;
        return;
    }
    t1_wr_slow(a, v);
}
/* WRAM the lifter proved: the first 8 KB of a system bank, or $7E-$7F */
#define T1_WRAM(a) g_ram[((a) & 0x400000u) ? (a) - 0x7E0000u : ((a) & 0x1fffu)]
#if SNESRECOMP_T1_OOL
/* T1OOL=1 (a trial): a general access is a call to one shared copy of the
 * fast path, not the path inlined at each access: less code on the way
 * through a function, for a call more at each access. */
static T1_FN T1_KEPT uint32_t t1_rd_o(uint32_t a, uint32_t l) { return t1_rd(a, l); }
static T1_FN T1_KEPT uint32_t t1_rdr_o(uint32_t a) { return t1_rdr(a); }
static T1_FN T1_KEPT void t1_wr_o(uint32_t a, uint32_t v) { t1_wr(a, v); }
#define T1_RD(a, l) t1_rd_o(a, l)
#define T1_RDR(a) t1_rdr_o(a)
#define T1_WR(a, v) t1_wr_o(a, v)
#else
#define T1_RD(a, l) t1_rd(a, l)
#define T1_RDR(a) t1_rdr(a)
#define T1_WR(a, v) t1_wr(a, v)
#endif
#if SNESRECOMP_HLE_DRAFT
#define T1_RDW(a) ((uint32_t)T1_WRAM(a))
#else
static inline __attribute__((always_inline)) uint32_t t1_rdw(uint32_t a) { const uint32_t v = T1_WRAM(a); T1_LV(v); return v; }
#define T1_RDW(a) t1_rdw(a)
#endif
/* the halves of a word access (kLiftOpWord): one access where the bus takes
 * the pair as one (bridge_hw_word: the hardware registers), as interp816's
 * readWord and writeWord and translated code make it; else two bytes, low
 * first. (With constant addresses the choice is made when the C is compiled.) */
static T1_FN T1_KEPT uint32_t t1_rd16_hw(uint32_t lo, uint32_t hi, uint32_t l) { t1_latch(l); t1_clk_out(); const uint32_t v = jit_rd16(lo, hi); t1_clk_in(); return v; }
static inline __attribute__((always_inline)) uint32_t t1_rd16(uint32_t lo, uint32_t hi, uint32_t l) {
    if (bridge_hw_word(lo, hi)) return t1_rd16_hw(lo, hi, l);
    const uint32_t b = t1_rd(lo, l);
    return b | t1_rd(hi, l) << 8;
}
static inline __attribute__((always_inline)) void t1_wr16(uint32_t lo, uint32_t hi, uint32_t v) {
    if (bridge_hw_word(lo, hi)) { t1_clk_out(); jit_wr16(lo, hi, v); t1_clk_in(); return; }
    t1_wr(lo, v & 0xffu);
    t1_wr(hi, (v >> 8) & 0xffu);
}
#if SNESRECOMP_T1_OOL
static T1_FN T1_KEPT uint32_t t1_rd16_o(uint32_t lo, uint32_t hi, uint32_t l) { return t1_rd16(lo, hi, l); }
static T1_FN T1_KEPT void t1_wr16_o(uint32_t lo, uint32_t hi, uint32_t v) { t1_wr16(lo, hi, v); }
#define T1_RD16(lo, hi, l) t1_rd16_o(lo, hi, l)
#define T1_WR16(lo, hi, v) t1_wr16_o(lo, hi, v)
#else
#define T1_RD16(lo, hi, l) t1_rd16(lo, hi, l)
#define T1_WR16(lo, hi, v) t1_wr16(lo, hi, v)
#endif
#define T1_WRW(a, v) do { T1_WRAM(a) = (uint8_t)(v); T1_LV(v); g_interp_bridge_write_epoch++; } while (0)

/* A hardware register at a constant address: bridge_reg_read/write's work
 * for its class, inside jit_rd8/jit_wr8's event bookkeeping. One function
 * per class and quiet-or-not; the address picks it when the C is compiled. */
#define T1_REG_RD(name_, known_, quiet_) \
    static T1_FN T1_KEPT uint32_t name_(uint32_t a, uint32_t l) { \
        t1_latch(l); \
        t1_clk_out(); \
        JIT_IO_BEGIN(); \
        bridge_timing_bus(a); \
        const uint32_t v = bridge_bus_read_slow_body(s_jit_cpu, a, known_); \
        JIT_IO_END(quiet_); \
        t1_clk_in(); \
        return v; \
    }
#define T1_REG_WR(name_, known_, quiet_) \
    static T1_FN T1_KEPT void name_(uint32_t a, uint32_t v) { \
        t1_clk_out(); \
        JIT_IO_BEGIN(); \
        bridge_bus_write_body(s_jit_cpu, a, (uint8_t)v, known_); \
        JIT_IO_END(quiet_); \
        t1_clk_in(); \
    }
T1_REG_RD(t1_rr, 1, 0) T1_REG_RD(t1_rr_q, 1, 1) T1_REG_RD(t1_rr_p, 2, 0) T1_REG_RD(t1_rr_pq, 2, 1)
T1_REG_WR(t1_rw, 1, 0) T1_REG_WR(t1_rw_q, 1, 1) T1_REG_WR(t1_rw_p, 2, 0) T1_REG_WR(t1_rw_pq, 2, 1)
#undef T1_REG_RD
#undef T1_REG_WR
#define T1_IS_PORT(a) ((((a) & 0xffffu) - 0x2140u) < 0x40u)
#define T1_RD_REG(a, l) (T1_IS_PORT(a) ? (jit_io_quiet(a, 0) ? t1_rr_pq(a, l) : t1_rr_p(a, l)) \
                                       : (jit_io_quiet(a, 0) ? t1_rr_q(a, l) : t1_rr(a, l)))
#define T1_WR_REG(a, v) (T1_IS_PORT(a) ? (jit_io_quiet(a, 1) ? t1_rw_pq(a, v) : t1_rw_p(a, v)) \
                                       : (jit_io_quiet(a, 1) ? t1_rw_q(a, v) : t1_rw(a, v)))

/* the event: due when the time translated code counts down to is reached
 * (0: due), tested after an instruction that made a general access */
#define T1_DUE() ((int64_t)((SNESRECOMP_JIT_LAZY_REFRESH ? s_jit_event : s_lean_event) - g_master_cycles) <= 0)
/* the run's return limit */
#define T1_RET_STOP(s, lng) ((((uint32_t)(s) + 2u + (lng)) & 0xffffu) > s_jit_ret_limit)

/* A transfer that is not forward goes on only as translated code's chaining
 * lets it (jit_emit_chain, SNESRECOMP_JIT_CHAIN_BACK; bridge_lean_back_ok's
 * rule on the same table): not to a port poll's head, and not when A, X and
 * Y have come back to it the same SNESRECOMP_LEAN_BACK_LAPS times in a row.
 * No: the C leaves with the target as pc, and the lean loop decides. */
static inline __attribute__((always_inline)) int t1_backv(uint32_t t, uint32_t a, uint32_t x, uint32_t y) {
#if SNESRECOMP_JIT_CHAIN_BACK && SNESRECOMP_LEAN_BACK_LAPS > 0
#if SNESRECOMP_PORT_POLL_REPLAY
    if ((s_port_head_mask >> (t & 31u)) & 1u) return 0;
#endif
    const uint32_t fp = (t * 0x9E3779B1u) ^ (uint32_t)(uint16_t)a ^ ((uint32_t)(uint16_t)x << 8) ^ ((uint32_t)(uint16_t)y << 16);
    BridgeLeanBack *const sl = &s_lean_back[(t ^ (t >> 4)) & 15u];
    if (sl->fp != fp) { sl->fp = fp; sl->n = 0; return 1; }
    if (sl->n < (uint32_t)SNESRECOMP_LEAN_BACK_LAPS) { sl->n++; return 1; }
    return 0;
#else
    (void)t; (void)a; (void)x; (void)y; return 0;
#endif
}
#define T1_BACK(t) t1_backv(t, cpu_A(), cpu_X(), cpu_Y())
#define T1_BACKV(t, a, x, y) t1_backv(t, a, x, y)   /* (OPT_LOCALS: the registers not stored yet) */

/* T1FAR (n64 T1FAR=1, t1gen T1_FAR=1): a call or jump from compiled code to
 * a function not written beside it (left out of RAM, or in another load
 * unit) asks for it here: its function and entry if it is in RAM, else NULL
 * and the transfer leaves as without T1FAR. It never starts a load: a load
 * drops the units it overwrites, and one of them may be running further up
 * (t1_run starts loads, with no compiled code running). */
static T1_FN T1_KEPT T1Fn t1_far(uint32_t kw, int *entry);
#define T1_FAR(kw, e) t1_far((kw), (e))

#ifdef T1_COLD_UNIT   /* (the left-out code's unit refers to the program's kept functions, and has none of its own) */
extern const T1Entry t1_table[];
extern const unsigned t1_ntable;
#else
#if SNESRECOMP_T1_OS
#pragma GCC push_options
#pragma GCC optimize ("Os")
#endif
#include "t1_game.c"   /* (the build directory's: t1gen's output) */
#if SNESRECOMP_T1_OS
#pragma GCC pop_options
#endif
#endif

/* (N64_T1_REPORT) runs, instructions, entries refused for the event, not
 * found; [4..8] runs by how they left (t1_abi.h: 0 a region's end, 1 a
 * taken branch, 2 a failed guard, 3 the budget, 4 the event); [9..13] runs
 * by instructions run: none, 1-4, 5-16, 17-64, more */
#ifdef N64_T1_REPORT
T1_DATA uint32_t g_t1_stats[14];
#define T1_STAT(x) (x)   /* (what only the report reads) */
#else
#define T1_STAT(x) ((void)0)
#endif
enum { kT1Memo = 64 };
typedef struct { uint32_t key, at; } T1Memo;   /* (at: the entry, ~0 none) */
/* The table search's answer for a recent key, an entry or none: the table
 * does not change, and the lean loop asks again and again for a few keys
 * (JM2's boot: 2600 keys a frame that have no entry). One D-cache line
 * instead of a search across the table's; and t1_no, inlined in the lean
 * loop, skips the call to t1_run for a key known to have no entry. */
static T1_DATA T1Memo s_t1_memo[kT1Memo] = { [0 ... kT1Memo - 1] = { 0xffffffffu, 0 } };   /* (key ~0: empty; no key has it, M|X is 2 bits) */
#define T1_KEY(pc24) (((pc24) & 0xffffffu) | cpu_mx() << 24)
#define T1_MEMO(kw) (&s_t1_memo[((kw) ^ (kw) >> 6 ^ (kw) >> 12) & (kT1Memo - 1u)])
static inline __attribute__((always_inline)) bool t1_no(uint32_t pc24) {
    const uint32_t kw = T1_KEY(pc24);
    const T1Memo *const mo = T1_MEMO(kw);
    return mo->key == kw && mo->at == ~0u;
}
/* SNESRECOMP_T1_CACHE (n64 T1CACHE, in KB; 0: none): the code cache for the
 * functions T1KEEP left out (owner decision 2026-12-14; docs/n64/TIER1_C.md,
 * "The code cache"). rom:/t1c.pack (tools/n64/pack_t1_cold.py) holds them in
 * load units, each linked against this program, with the table of their
 * keys. A unit refers to itself and to the program only, so it is loaded
 * and dropped alone: it comes by DMA into a ring in RAM, the oldest units
 * giving way, and until it has arrived the key has no Tier 1 and the JIT
 * runs the code. A unit's code runs only inside t1_run, so none is in use
 * when one is dropped. */
#ifndef SNESRECOMP_T1_CACHE
#define SNESRECOMP_T1_CACHE 0
#endif
#ifndef SNESRECOMP_T1_CACHE_WAIT   /* (1: wait for a unit instead of going to the JIT; a test's) */
#define SNESRECOMP_T1_CACHE_WAIT 0
#endif
/* loads, keys asked while their unit was not there, units dropped, runs,
 * instructions */
#ifdef N64_T1_REPORT
T1_DATA uint32_t g_t1c_stats[5];
#endif
#if SNESRECOMP_T1_CACHE
typedef struct { uint32_t key, loc; } T1cKey;   /* (loc: unit << 21 | entry << 15 | the function's word in the unit) */
typedef struct { uint32_t data, bytes, relocs, nrelocs; } T1cUnit;
extern uint32_t n64_platform_rom_file(const char *path);
extern void n64_platform_rom_read(void *dst, uint32_t pi, uint32_t len);
extern void n64_platform_rom_read_begin(void *dst, uint32_t pi, uint32_t len);
extern int n64_platform_rom_read_done(int wait);
extern void n64_platform_rom_read_settle(void *p, uint32_t len);
extern void n64_platform_code_ready(void *p, uint32_t len);
extern void *n64_platform_code_alloc(uint32_t len);
static T1_DATA struct {
    int8_t on;              /* (-1: not opened yet) */
    uint32_t pi;
    uint8_t *index;         /* the pack up to the units' code */
    const T1cKey *keys; uint32_t nkeys;
    const T1cUnit *units; uint32_t nunits;
    uint8_t **at;           /* where each unit is, NULL: not in RAM */
    uint8_t *ring; uint32_t size, head;
    int32_t loading; uint8_t *load_at;   /* the unit on its way (-1: none) */
} s_t1c = { .on = -1, .loading = -1 };
#define T1C_LEN(u) ((s_t1c.units[u].bytes + 31u) & ~31u)   /* (whole I-cache lines) */

static T1_FN __attribute__((noinline, cold)) bool t1c_open(void) {
    /* (bridge_hw_word: the left-out code's units call it, and where the
     * program inlined its every call, only a reference from live code keeps
     * it in the link) */
    __asm__ volatile("" : : "r"(&bridge_hw_word));
    s_t1c.on = 0;
    s_t1c.pi = n64_platform_rom_file("rom:/t1c.pack");
    if (!s_t1c.pi) return false;
    uint32_t head[8] __attribute__((aligned(16)));
    n64_platform_rom_read(head, s_t1c.pi, sizeof head);
    /* (head[5]: where the pack's link found t1_table; another program's pack is not used) */
    if (head[0] != 0x54314331u || !head[1] || !head[2] || head[5] != (uint32_t)(uintptr_t)t1_table) return false;
    s_t1c.nkeys = head[1]; s_t1c.nunits = head[2];
    s_t1c.size = (uint32_t)SNESRECOMP_T1_CACHE * 1024u;
    if (s_t1c.size < head[3]) s_t1c.size = head[3];   /* (the largest unit fits) */
    s_t1c.index = n64_platform_code_alloc(head[4]);
    s_t1c.at = calloc(s_t1c.nunits, sizeof *s_t1c.at);
    s_t1c.ring = n64_platform_code_alloc(s_t1c.size);
    if (!s_t1c.index || !s_t1c.at || !s_t1c.ring) { free(s_t1c.index); free(s_t1c.at); free(s_t1c.ring); return false; }
    n64_platform_rom_read(s_t1c.index, s_t1c.pi, head[4]);
    s_t1c.keys = (const T1cKey *)(s_t1c.index + 32);
    s_t1c.units = (const T1cUnit *)(s_t1c.keys + s_t1c.nkeys);
    s_t1c.on = 1;
    { extern void n64_platform_log(const char *fmt, ...);
      n64_platform_log("[tier1] code cache: %lu KB for %lu units of %lu keys, %lu KB of tables\n", (unsigned long)(s_t1c.size >> 10),
                       (unsigned long)s_t1c.nunits, (unsigned long)s_t1c.nkeys, (unsigned long)(head[4] >> 10)); }
    return true;
}
/* the key's place in the pack's table, or ~0 */
static T1_FN uint32_t t1c_find(uint32_t kw) {
    if (s_t1c.on <= 0 && (s_t1c.on == 0 || !t1c_open())) return ~0u;
    uint32_t lo = 0, hi = s_t1c.nkeys;
    while (lo < hi) { const uint32_t m = (lo + hi) >> 1; if (s_t1c.keys[m].key < kw) lo = m + 1; else hi = m; }
    return lo < s_t1c.nkeys && s_t1c.keys[lo].key == kw ? lo : ~0u;
}
/* The unit on its way, once it has arrived: its calls into itself moved to
 * where it lies (the pack's link resolved the rest), then made executable. */
static T1_FN void t1c_poll(bool wait) {
    if (!n64_platform_rom_read_done(wait)) return;
    const uint32_t u = (uint32_t)s_t1c.loading;
    uint32_t *const w = (uint32_t *)(void *)s_t1c.load_at;
    s_t1c.loading = -1;
    n64_platform_rom_read_settle(w, T1C_LEN(u));
    const uint16_t *const r = (const uint16_t *)(s_t1c.index + s_t1c.units[u].relocs);
    const uint32_t add = (uint32_t)(uintptr_t)w >> 2;
    for (uint32_t i = 0; i < s_t1c.units[u].nrelocs; i++)
        w[r[i]] = (w[r[i]] & 0xfc000000u) | ((w[r[i]] + add) & 0x03ffffffu);
    n64_platform_code_ready(w, T1C_LEN(u));
    s_t1c.at[u] = s_t1c.load_at;
    T1_STAT(g_t1c_stats[0]++);
}
static T1_FN void t1c_load(uint32_t u) {
    const uint32_t len = T1C_LEN(u);
    if (s_t1c.head + len > s_t1c.size) s_t1c.head = 0;
    uint8_t *const lo = s_t1c.ring + s_t1c.head, *const hi = lo + len;
    for (uint32_t v = 0; v < s_t1c.nunits; v++)
        if (s_t1c.at[v] && s_t1c.at[v] < hi && s_t1c.at[v] + T1C_LEN(v) > lo) { s_t1c.at[v] = NULL; T1_STAT(g_t1c_stats[2]++); }
    n64_platform_rom_read_begin(lo, s_t1c.pi + s_t1c.units[u].data, len);
    s_t1c.loading = (int32_t)u; s_t1c.load_at = lo; s_t1c.head += len;
}
/* the function of the pack's key i, or NULL while its unit is not in RAM
 * (asked for then, if no other is on its way) */
static T1_FN __attribute__((noinline)) T1Fn t1c_fn(uint32_t i, int *entry) {
    const uint32_t loc = s_t1c.keys[i].loc, u = loc >> 21;
    if (s_t1c.loading >= 0) t1c_poll(false);
    if (!s_t1c.at[u]) {
        T1_STAT(g_t1c_stats[1]++);
        if (s_t1c.loading < 0) t1c_load(u);
        if (!SNESRECOMP_T1_CACHE_WAIT) return NULL;
        t1c_poll(true);
        if (!s_t1c.at[u]) { t1c_load(u); t1c_poll(true); }   /* (another was on its way) */
    }
    *entry = (int)(loc >> 15 & 63u);
    return (T1Fn)(void *)(s_t1c.at[u] + ((loc & 0x7fffu) << 2));
}
#endif

/* (T1FAR) how far calls went: found in the kept table, found in the code
 * cache, their unit away, no function */
#ifdef N64_T1_REPORT
T1_DATA uint32_t g_t1_far[4];
#endif
static T1_FN T1_KEPT T1Fn t1_far(uint32_t kw, int *entry) {
    T1Memo *const mo = T1_MEMO(kw);
    uint32_t lo;
    if (mo->key == kw) lo = mo->at;
    else {
        uint32_t hi = t1_ntable; lo = 0;
        while (lo < hi) { const uint32_t m = (lo + hi) >> 1; if (t1_table[m].key < kw) lo = m + 1; else hi = m; }
        if (lo >= t1_ntable || t1_table[lo].key != kw) lo = ~0u;
#if SNESRECOMP_T1_CACHE
        if (lo == ~0u && (lo = t1c_find(kw)) != ~0u) lo |= 0x80000000u;
#endif
        mo->key = kw; mo->at = lo;
    }
    if (lo == ~0u) { T1_STAT(g_t1_far[3]++); return NULL; }
#if SNESRECOMP_T1_CACHE
    if (lo & 0x80000000u) {
        const uint32_t loc = s_t1c.keys[lo & 0x7fffffffu].loc, u = loc >> 21;
        if (s_t1c.loading >= 0) t1c_poll(false);   /* (an arrival drops nothing: what it overwrites was dropped when it began) */
        if (!s_t1c.at[u]) { T1_STAT(g_t1_far[2]++); return NULL; }
        T1_STAT(g_t1_far[1]++);
        *entry = (int)(loc >> 15 & 63u);
        return (T1Fn)(void *)(s_t1c.at[u] + ((loc & 0x7fffu) << 2));
    }
#endif
    T1_STAT(g_t1_far[0]++);
    *entry = t1_table[lo].entry;
    return t1_table[lo].fn;
}

/* Run the game's Tier 1 from pc24 if it has the key (pc24, M, X); the
 * lean loop's other entry tests are made by the caller. Returns the
 * instructions run (0: none, the caller goes on to the JIT), with in->pc,
 * the registers and g_jit816_prev as translated code leaves them. */
static T1_FN __attribute__((noinline)) uint32_t t1_run(CpuState *cpu, Interp816 *in, uint32_t pc24, long room) {
    /* (room: the steps left before the lean loop's stuck-run cap. Near it,
     * as jit816_run, the interpreter takes the steps one at a time, so the
     * cap falls where it does without Tier 1.) */
    if (room <= (long)kJitRunMax + 2 * kJitMaxInsns || !cpu_wram_store_plain()) return 0;
    const uint32_t kw = T1_KEY(pc24);
    T1Memo *const mo = T1_MEMO(kw);
    uint32_t lo;
#if defined(SNESRECOMP_PLANT) && SNESRECOMP_PLANT == 103   /* (a deliberate error, never in a real build: a slot's entry taken for any key) */
    if (mo->key == kw || (mo->key != ~0u && mo->at != ~0u)) lo = mo->at;
#else
    if (mo->key == kw) lo = mo->at;
#endif
    else {
        uint32_t hi = t1_ntable; lo = 0;
        while (lo < hi) { const uint32_t m = (lo + hi) >> 1; if (t1_table[m].key < kw) lo = m + 1; else hi = m; }
        if (lo >= t1_ntable || t1_table[lo].key != kw) lo = ~0u;
#if SNESRECOMP_T1_CACHE
        if (lo == ~0u && (lo = t1c_find(kw)) != ~0u) lo |= 0x80000000u;   /* (a left-out function's key: its place in the pack's table) */
#endif
        if (!g_snes->cart || cart_has_sa1(g_snes->cart)) lo = ~0u;   /* (no Tier 1 with an SA-1. The cartridge does not change, so the memo keeps this answer too) */
        mo->key = kw; mo->at = lo;
    }
    if (lo == ~0u) {
#ifdef N64_T1_REPORT
        g_t1_stats[3]++;
#endif
        return 0;
    }
    T1Fn fn; int entry;
#if SNESRECOMP_T1_CACHE
    if (lo & 0x80000000u) { if (!(fn = t1c_fn(lo & 0x7fffffffu, &entry))) return 0; }
    else
#endif
    { fn = t1_table[lo].fn; entry = t1_table[lo].entry; }
    s_jit_cpu = cpu; s_jit_in = in;
    bridge_jit_event_update();
    if (SNESRECOMP_JIT_BLOCK_TIME && T1_DUE()) {   /* (as jit816_run: not when the event is already due) */
#ifdef N64_T1_REPORT
        g_t1_stats[2]++;
#endif
        return 0;
    }
    T1Cpu C;
    C.pc = (uint16_t)pc24; C.insns = 0; C.cycles = 0; C.depth = 0; C.last = pc24;
    C.budget = room / 128 - 2 < 512 ? (int32_t)(room / 128 - 2) : 512;   /* (transfers; a region runs 128 instructions at most) */
    /* (the C has each access's time itself: the interpreter's sum of them,
     * cleared before its next step, has no reader) */
    const int timing = s_interp_bus_timing_active;
    s_interp_bus_timing_active = 0;
    t1_clk_in();   /* (main's clock: the time before the event) */
#ifdef N64_T1_REPORT
    { const int how = fn(&C, entry);
      if ((unsigned)how < 5u) g_t1_stats[4 + how]++;
      g_t1_stats[!C.insns ? 9 : C.insns <= 4 ? 10 : C.insns <= 16 ? 11 : C.insns <= 64 ? 12 : 13]++; }
#else
    (void)fn(&C, entry);
#endif
    t1_clk_out();   /* (main's clock: the instructions' time) */
    s_interp_bus_timing_active = timing;
    if (!C.insns) return 0;
    in->pc = C.pc;
    g_jit816_prev = C.last;
#ifdef N64_T1_REPORT
#if SNESRECOMP_T1_CACHE
    if (lo & 0x80000000u) { g_t1c_stats[3]++; g_t1c_stats[4] += C.insns; }
#endif
    g_t1_stats[0]++; g_t1_stats[1] += C.insns;
#endif
    return C.insns;
}

/* T1_COLD_UNIT (n64/Makefile, T1COLD=1): the covered code t1gen's KEEP left
 * out of RAM, compiled with the same binding: each load unit's functions
 * in a section of its own (.text.t1c.N, named by t1gen) and their table
 * (t1c_table) in .rodata.tier1c. This unit is compiled for that only, a
 * second time, and is not linked: tools/n64/pack_t1_cold.py cuts the units
 * out of the object and links each against the program, for the code cache
 * above. */
#ifdef T1_COLD_UNIT
#undef T1_FN
#undef T1_TABLE
#define T1_FN
#define T1_TABLE __attribute__((section(".rodata.tier1c")))
#if SNESRECOMP_T1_OS
#pragma GCC optimize ("Os")
#endif
#include "t1_cold.c"   /* (the build directory's: t1gen's COLD output) */
#endif
