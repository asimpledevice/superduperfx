/*
 * cpu_state.c — implementations for the v2 runtime CpuState.
 *
 * Address routing for the byte/word memory helpers:
 *   $00-$3F:0000-$1FFF / $7E:0000-$1FFF       -> g_ram (low WRAM mirror)
 *   $7E:0000-$FFFF                            -> g_ram[0x00000-0x0FFFF]
 *   $7F:0000-$FFFF                            -> g_ram[0x10000-0x1FFFF]
 *   $00-$3F:2000-$5FFF / $80-$BF:2000-$5FFF   -> SNES hardware regs
 *                                                (PPU, APU, joypad, DMA)
 *                                                routed via WriteReg/ReadReg
 *   $70-$7D:0000-$7FFF / $F0-$FD:0000-$7FFF   -> LoROM battery SRAM
 *                                                (cart->ram via g_sram)
 *   $00-$3F:6000-$7FFF / $80-$BF:6000-$7FFF   -> HiROM battery SRAM
 *                                                (cart->ram via g_sram)
 *   $00-$7D:8000-$FFFF / $80-$FF:8000-$FFFF   -> ROM (reads via RomPtr;
 *                                                writes are NOPs)
 *
 * The hardware-register routing is what unblocks boot: every PPU/APU/DMA
 * register write the recompiled code emits goes through WriteReg, so
 * INIDISP / NMITIMEN / OBSEL / DMA setup actually take effect. Without
 * it, $2100 stays at the snes9x default (forced-blank ON) and the
 * screen never lights up.
 *
 * The SRAM routing is what unblocks save/menu: every read against the
 * cart's battery RAM (SMW's VerifySaveFile, save data writes, password
 * tables, etc.) goes through g_sram so save data lives in cart->ram
 * instead of tripping RomPtr-invalid.
 */

#include "cpu_state.h"
#include "cpu_plain_rom_read.h"
#include "common_rtl.h"
#include "cpu_trace.h"
#include "snes/snes.h"
#include "snes/cart.h"
#include "snes/cx4.h"

#ifndef SNESRECOMP_CPU_HW_DIAGNOSTICS
#define SNESRECOMP_CPU_HW_DIAGNOSTICS 0
#endif

extern Snes *g_snes;

/* SNESRECOMP_HOT_BSS (default empty) lets a host place the hottest
 * zero-initialised state, e.g. in the small-data section next to the other
 * hot runtime counters, so it does not alias them in a small direct-mapped
 * data cache (the N64 build sets it; see n64/Makefile). */
#ifndef SNESRECOMP_HOT_BSS
#define SNESRECOMP_HOT_BSS
#endif
SNESRECOMP_HOT_BSS CpuState g_cpu;
uint8 g_open_bus;   /* the CPU data bus latch (cpu_state.h) */
static CpuStageWindowStoreHook g_stage_window_store_hook;

void cpu_set_stage_window_store_hook(CpuStageWindowStoreHook hook) {
    g_stage_window_store_hook = hook;
}

/* ── Address-range write logger ───────────────────────────────────────────
 * Logs every write made through cpu_write8/16 whose 16-bit address falls in
 * [lo,hi], tagged with the frame and the interpreter entry running. Env:
 * SNESRECOMP_WLOG_ADDR="LO:HI:PATH" (hex LO/HI). When unset, the hot path
 * settles to one integer branch after the first probe. */
static FILE  *g_wlog_addr_fp = NULL;
static uint16 g_wlog_addr_lo = 0xFFFF, g_wlog_addr_hi = 0x0000;
static long   g_wlog_addr_n = 0, g_wlog_addr_cap = 2000000;
static int    g_wlog_addr_state = 0;
/* Optional halt-on-write: SNESRECOMP_WLOG_ADDR_HALT="OFF:MINVAL" (hex).
 * When a logged write lands a byte with value >= MINVAL at g_ram offset
 * OFF, print a loud line and exit(42) so the game's atexit post-mortem
 * dumps the trace rings ending exactly at the offending write. */
static long   g_wlog_halt_off = -1;
static unsigned g_wlog_halt_min = 0;
/* Interp step-ring dump, installed by interp_bridge.c's constructor when
 * that TU is linked (small C-test binaries link cpu_state.c alone -- a
 * direct extern call would break their link; PE weak symbols are a known
 * trap here, so use an explicit hook). */
void (*g_interp_recent_dump_hook)(int n, FILE *out) = NULL;
static int    g_wlog_addr_enabled = -1;  /* -1 unknown, 0 off, 1 configured */

static void wlog_addr_lazy(void) {
    g_wlog_addr_enabled = 0;
    const char *p = getenv("SNESRECOMP_WLOG_ADDR");
    if (!p || !p[0]) return;
    unsigned lo = 0, hi = 0; char path[512] = {0};
    /* "LO:HI:PATH" */
    if (sscanf(p, "%x:%x:%511[^\n]", &lo, &hi, path) >= 3 && path[0]) {
        g_wlog_addr_lo = (uint16)lo; g_wlog_addr_hi = (uint16)hi;
        g_wlog_addr_fp = fopen(path, "w");
        /* Unbuffered: writes to a narrow addr range are rare, and probes
         * commonly force-kill the process (no atexit flush) after a free-run
         * capture. On Windows/MSVCRT _IOLBF degrades to full buffering, so use
         * _IONBF to make the log durable across force-kill and readable while
         * the game is still running. */
        if (g_wlog_addr_fp) setvbuf(g_wlog_addr_fp, NULL, _IONBF, 0);
    }
    g_wlog_addr_enabled = g_wlog_addr_fp != NULL ? 1 : 0;
    const char *c = getenv("SNESRECOMP_WLOG_ADDR_CAP");
    if (c && c[0]) g_wlog_addr_cap = strtol(c, NULL, 0);
    g_wlog_addr_state = getenv("SNESRECOMP_WLOG_STATE") != NULL;
    const char *h = getenv("SNESRECOMP_WLOG_ADDR_HALT");
    if (h && h[0]) {
        unsigned hoff = 0, hmin = 0;
        if (sscanf(h, "%x:%x", &hoff, &hmin) == 2) {
            g_wlog_halt_off = (long)hoff;
            g_wlog_halt_min = hmin;
        }
    }
}

static void wlog_addr_note_via(uint8 bank, uint16 addr, uint16 v, int width,
                               const char *via) {
    if (addr < g_wlog_addr_lo || addr > g_wlog_addr_hi) return;
    if (g_wlog_addr_n++ >= g_wlog_addr_cap) return;
    extern int snes_frame_counter;
    extern const char *g_last_recomp_func;
    fprintf(g_wlog_addr_fp, "f%-6d %02X:%04X=%0*X w%d %s%s%s",
            snes_frame_counter, bank, addr, width * 2,
            (unsigned)(v & (width == 1 ? 0xFF : 0xFFFF)), width,
            g_last_recomp_func ? g_last_recomp_func : "?",
            via ? " via=" : "", via ? via : "");
    if (g_wlog_addr_state)
        {
        extern uint32_t g_interp_wlog_pc24;
        fprintf(g_wlog_addr_fp,
                " A=%04X X=%04X Y=%04X S=%04X D=%04X DB=%02X M=%u Xf=%u"
                " IPC=%06X"
                " p34=%02X%04X p38=%04X p3C=%04X p3E=%04X"
                " p42=%02X p46=%02X p4A=%02X p4E=%02X"
                " p52=%02X p53=%02X p54=%04X p56=%02X p57=%02X",
                cpu_A(), cpu_X(), cpu_Y(), cpu_S(), cpu_D(), cpu_DB(),
                (unsigned)(cpu_m_flag() & 1), (unsigned)(cpu_x_flag() & 1),
                (unsigned)(g_interp_wlog_pc24 & 0xFFFFFFu),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x36)),
                cpu_read16(&g_cpu, 0x00, (uint16)(cpu_D() + 0x34)),
                cpu_read16(&g_cpu, 0x00, (uint16)(cpu_D() + 0x38)),
                cpu_read16(&g_cpu, 0x00, (uint16)(cpu_D() + 0x3C)),
                cpu_read16(&g_cpu, 0x00, (uint16)(cpu_D() + 0x3E)),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x42)),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x46)),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x4A)),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x4E)),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x52)),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x53)),
                cpu_read16(&g_cpu, 0x00, (uint16)(cpu_D() + 0x54)),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x56)),
                cpu_read8(&g_cpu, 0x00, (uint16)(cpu_D() + 0x57)));
        }
    fputc('\n', g_wlog_addr_fp);
    if (g_wlog_halt_off >= 0) {
        int32_t off = cpu_wram_offset(bank, addr);
        if (off >= 0) {
            unsigned hit = 0, hv = 0;
            if ((long)off == g_wlog_halt_off) { hv = (unsigned)(v & 0xFF); hit = 1; }
            else if (width == 2 && (long)off + 1 == g_wlog_halt_off) { hv = (unsigned)((v >> 8) & 0xFF); hit = 1; }
            if (hit && hv >= g_wlog_halt_min) {
                extern uint32_t g_interp_wlog_pc24;
                fprintf(stderr,
                        "[wlog_addr] HALT: write of %02X to g_ram[%04lX] at frame=%d "
                        "func=%s IPC=%06X -- exiting for post-mortem\n",
                        hv, (unsigned long)g_wlog_halt_off, snes_frame_counter,
                        g_last_recomp_func ? g_last_recomp_func : "?",
                        (unsigned)(g_interp_wlog_pc24 & 0xFFFFFFu));
                if (g_interp_recent_dump_hook)
                    g_interp_recent_dump_hook(512, stderr);
                fflush(NULL);
                exit(42);
            }
        }
    }
}

static inline void wlog_addr_note(uint8 bank, uint16 addr, uint16 v, int width) {
    wlog_addr_note_via(bank, addr, v, width, NULL);
}

/* Direct-WRAM-store variant for the write paths that bypass cpu_write8/16:
 * snes_write's two WRAM stores (DMA A-bus writes land there) and the WMDATA
 * ($2180) B-bus store. Same env gate / addr filter / output as the bus hook,
 * tagged with `via` so the log distinguishes DMA-engine writes from CPU bus
 * writes. `wa` is the g_ram offset (0..0x1FFFF). */
void wlog_addr_note_direct(uint32 wa, uint8 v, const char *via) {
    uint8  bank = (wa >= 0x10000u) ? 0x7F : 0x7E;
    uint16 addr = (uint16)(wa & 0xFFFFu);
    wlog_addr_note_via(bank, addr, v, 1, via);
}

/* True when (bank, addr) addresses an SNES hardware register that should
 * be routed through the framework's WriteReg/ReadReg dispatch. The HW
 * register window is $2000-$5FFF in low banks ($00-$3F, $80-$BF). */
static int is_hw_reg(uint8 bank, uint16 addr) {
    if (addr < 0x2000 || addr >= 0x6000) return 0;
    if (bank <= 0x3F) return 1;
    if (bank >= 0x80 && bank <= 0xBF) return 1;
    return 0;
}

/* Map a 24-bit logical address onto a g_sram offset for cart battery
 * RAM. Returns -1 if (bank, addr) is NOT SRAM. Mirrors snes9x's
 * cart_readLorom and cart_readHirom SRAM mappings so save-data
 * accesses route to cart->ram instead of falling through to RomPtr
 * (which would trip the RomPtr-invalid off-rails detector). */
static int cpu_sram_offset(uint8 bank, uint16 addr) {
    if (g_sram_size == 0 || g_sram == NULL) return -1;
    int cart_type = g_snes && g_snes->cart ? g_snes->cart->type : 0;
    /* LoROM SRAM: banks $70-$7D + $F0-$FD, addr $0000-$7FFF. */
    if (cart_type == CART_LOROM &&
        ((bank >= 0x70 && bank < 0x7E) || (bank >= 0xF0 && bank < 0xFE))
        && addr < 0x8000) {
        return (int)((((bank & 0xF) << 15) | addr) & (g_sram_size - 1));
    }
    /* Super Mario Kart's SHVC-1K1X SRAM window. */
    if (g_snes && cart_is_dsp1_sram_window(g_snes->cart, bank, addr)) {
        return (int)((addr & 0x1FFF) & (g_sram_size - 1));
    }
    /* HiROM SRAM: banks $00-$3F + $80-$BF, addr $6000-$7FFF. */
    if (cart_type == CART_HIROM &&
        (bank < 0x40 || (bank >= 0x80 && bank < 0xC0))
        && addr >= 0x6000 && addr < 0x8000) {
        return (int)((((bank & 0x3F) << 13) | (addr & 0x1FFF))
                     & (g_sram_size - 1));
    }
    return -1;
}

/* APU pacing: every HW-register touch advances the main-CPU cycle
 * estimate. v1 did this in `debug_on_block_enter` (RDB_BLOCK_HOOK); v2
 * doesn't emit those, so without this bump g_main_cpu_cycles_estimate
 * stays at 0, snes_catchupApu never advances the SPC, and SMW's
 * "wait for $2140 == $BBAA" poll loop spins forever waiting for a
 * response that the APU can't produce.
 *
 * Per-touch granularity is overshooting reality (real CPU does ~6
 * cycles per insn, far less than 24 per touch) but the SPC handshake
 * doesn't care about precise timing — it just needs *some* cycles to
 * elapse so the IPL ROM runs to the point of writing $BBAA. */
#include <stdio.h>
#include <stdlib.h>   /* getenv/strtol for the SNES_COSIM write watchpoint */
/* APU pacing: every HW-register touch advances the main-CPU cycle
 * estimate. v1 did this in `debug_on_block_enter`; v2 doesn't emit
 * those, so without this bump the SPC never advances and SMW's
 * "wait for $2140 == $BBAA" handshake spins forever.
 *
 * The 256-cycle increment is tuned to roughly match v1's per-block
 * pacing amortised over the recomp's tight CPU read loops. The
 * minimum-cycle floor in snes_catchupApu (snes.c) ensures the SPC
 * actually progresses on each call.
 *
 * Only APU-port touches ($2140-$217F) feed the APU catch-up counter
 * (issue #4): general HW touches massively over-count during load-heavy
 * phases ($2118 decompression spam) and used to convert into SPC-cycle
 * bursts that overflowed the DSP output ring at scene transitions,
 * audibly skipping the music. Handshake loops poll the ports themselves,
 * so APU touches alone keep every upload/ack protocol self-pacing. The
 * all-touch estimate stays for trace timestamps and diagnostics. */
static inline void cpu_pace_cycles(uint16 addr) {
    g_main_cpu_cycles_estimate += 256;
    if (addr >= 0x2140 && addr <= 0x217F)
        g_apu_pace_cycles_estimate += 256;
}

/* Word-access HW touch: ONE credit per 16-bit access, same as a byte access.
 * Touch parity across execution tiers holds because the interp tier routes
 * HW word accesses through cpu_read16/cpu_write16 too (interp_bridge word-bus
 * hooks), so both models see the identical credit sequence — the property the
 * co-sim shared APU clock (SNES_COSIM_APU_SHARED) relies on. */
static inline void cpu_pace_cycles_word(uint16 addr) {
    cpu_pace_cycles(addr);
}

/* Master clocks for ONE bus access at a 24-bit address (region speed).
 * The one implementation, shared with the interpreter
 * (interp_bridge.c bridge_region_speed). */
uint32_t cpu_region_speed(uint32_t adr) { return cpu_region_speed_inline(adr); }

/* Optional debug — disabled in release. Set BUILD_CPU_HW_LOG=1 in the
 * build to enable verbose per-touch logging. */
#define BUILD_CPU_HW_LOG 0
#if BUILD_CPU_HW_LOG || SNESRECOMP_CPU_HW_DIAGNOSTICS
static uint64_t s_hw_touch_count = 0;
static uint16 s_last_hw_addr = 0;
static int s_last_hw_was_read = 0;
static int s_apu_writes_logged = 0;
#endif

/* Logger reachable from generated code. Disabled at release. */
void cpu_dbg_funcname(const char *name) {
    (void)name;
#if BUILD_CPU_HW_LOG
    static int n = 0;
    if (n++ < 50) {
        fprintf(stderr, "[func#%d] %s (touch=%llu)\n",
                n, name, (unsigned long long)s_hw_touch_count);
        fflush(stderr);
    }
#endif
}
#if BUILD_CPU_HW_LOG || SNESRECOMP_CPU_HW_DIAGNOSTICS
static void cpu_hw_log(uint16 addr, int is_read, uint16 val) {
    s_last_hw_addr = addr;
    s_last_hw_was_read = is_read;
    if (!is_read && addr >= 0x2140 && addr <= 0x2143) {
        s_apu_writes_logged++;
    }
    s_hw_touch_count++;
#if BUILD_CPU_HW_LOG
    (void)val;
    if (s_hw_touch_count % 1000000 == 0) {
        fprintf(stderr, "[hw-pace] touches=%llu\n", (unsigned long long)s_hw_touch_count);
        fflush(stderr);
    }
#else
    (void)val;
#endif
}
#else
#define cpu_hw_log(addr, is_read, val) ((void)0)
#endif

static uint8 cpu_latch_read8(CpuState *cpu, uint8 value) {
    g_open_bus = value;
    return value;
}

static uint16 cpu_latch_read16(CpuState *cpu, uint16 value) {
    g_open_bus = (uint8)(value >> 8);
    return value;
}

bool cpu_read8_plain_rom(CpuState *cpu, uint8 bank, uint16 addr, uint8 *out) {
    Cart *cart = g_snes ? g_snes->cart : NULL;
    /* Restrict to the high ROM window. Below $8000, SRAM/WRAM and MMIO take
     * precedence over ROM-shaped mappings; coprocessors can own even vectors.
     * Always resolve the live mapping: no retained pointer/invalidation state. */
    if (addr < 0x8000 || !cart ||
        (cart->type != CART_LOROM && cart->type != CART_HIROM)) return false;
    uint8 *p = cart_getRomPtr(cart, bank, addr);
    if (!p) return false; /* Preserve RomPtr's invalid-pointer diagnostics. */
    cart_note_cpu_bus(cart, bank, addr);
    *out = cpu_latch_read8(cpu, *p);
    return true;
}

#include "time_cats.h"

uint8 cpu_read8(CpuState *cpu, uint32 bank_arg, uint32 addr_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg;
    if (g_snes && g_snes->cart)
        cart_note_cpu_bus(g_snes->cart, bank, addr);
    int off = cpu_wram_offset(bank, addr);
    if (off >= 0) return cpu_latch_read8(cpu, g_ram[off]);
    if (is_hw_reg(bank, addr)) {
        cpu_pace_cycles(addr);
        cpu_hw_log(addr, 1, 0);
        return cpu_latch_read8(cpu, ReadRegOpenBus(addr, g_open_bus));
    }
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_SUPERFX)
        return cpu_latch_read8(cpu, cart_read(g_snes->cart, bank, addr));
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_SA1)
        return cpu_latch_read8(cpu, cart_read(g_snes->cart, bank, addr));
    /* Cx4 coprocessor window ($00-$3F/$80-$BF:$6000-$7FFF). is_hw_reg stops at
     * $6000 and there is no SRAM here, so without this the read would fall
     * through to RomPtr and trip the off-rails detector. */
    if (g_snes && cart_is_cx4_window(g_snes->cart, bank, addr))
        return cpu_latch_read8(cpu, cart_read(g_snes->cart, bank, addr));
    if (g_snes && cart_is_dsp1_window(g_snes->cart, bank, addr))
        return cpu_latch_read8(cpu, cart_read(g_snes->cart, bank, addr));
    int sram = cpu_sram_offset(bank, addr);
    if (sram >= 0) return cpu_latch_read8(cpu, g_sram[sram]);
    /* Plain LoROM leaves $00-$3F/$80-$BF:$6000-$7FFF unmapped. Data
     * reads there observe open bus; they are not invalid ROM pointers.
     * BS Deluxe's absent Practice rival ($FF) reaches this window while
     * fetching unused vehicle graphics. Keep RomPtr's pointer guard intact. */
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_LOROM &&
        (bank & 0x7f) < 0x40 && addr >= 0x6000 && addr < 0x8000)
        return g_open_bus;
    /* ROM read. RomPtr requires the global g_rom pointer to be live. */
    return cpu_latch_read8(cpu, *RomPtr(((uint32)bank << 16) | addr));
}

/* cpu_read8 and cpu_write8 for an address the caller has already found to
 * be a hardware register (is_hw_reg: $2000-$5FFF in banks $00-$3F and
 * $80-$BF, which is never WRAM): the same steps without the decode
 * (interp_bridge.c, SNESRECOMP_JIT_REG_DIRECT). */
uint8 cpu_read8_hwreg(CpuState *cpu, uint32 bank_arg, uint32 addr_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg;
    if (g_snes && g_snes->cart)
        cart_note_cpu_bus(g_snes->cart, bank, addr);
    cpu_pace_cycles(addr);
    cpu_hw_log(addr, 1, 0);
    return cpu_latch_read8(cpu, ReadRegOpenBus(addr, g_open_bus));
}
void cpu_write8_hwreg(CpuState *cpu, uint32 bank_arg, uint32 addr_arg, uint32 v_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg; uint8 v = (uint8)v_arg;
    (void)cpu;
    if (g_snes && g_snes->cart)
        cart_note_cpu_bus(g_snes->cart, bank, addr);
    g_open_bus = v;
    if (g_wlog_addr_enabled) {
        if (g_wlog_addr_enabled < 0) wlog_addr_lazy();
        if (g_wlog_addr_enabled > 0) wlog_addr_note(bank, addr, v, 1);
    }
    cpu_pace_cycles(addr); cpu_hw_log(addr, 0, v); WriteReg(addr, v);
}

uint16 cpu_read16(CpuState *cpu, uint32 bank_arg, uint32 addr_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg;
    if (g_snes && g_snes->cart)
        cart_note_cpu_bus(g_snes->cart, bank, addr);
    int off = cpu_wram_offset(bank, addr);
    if (off >= 0) {
        /* A 16-bit guest access wraps its high-byte address within the same
         * bank. The corresponding host WRAM offsets are not necessarily
         * contiguous: $7F:FFFF -> $7F:0000 maps $1FFFF -> $10000, while
         * $00:1FFF -> $00:2000 crosses from WRAM into an I/O register. */
        uint16 hi_addr = (uint16)(addr + 1);
        int hi_off = cpu_wram_offset(bank, hi_addr);
        uint8 lo = g_ram[off];
        g_open_bus = lo;
        uint8 hi = (hi_off >= 0)
            ? g_ram[hi_off]
            : cpu_read8(cpu, bank, hi_addr);
        return cpu_latch_read16(cpu, (uint16)lo | ((uint16)hi << 8));
    }
    if (is_hw_reg(bank, addr)) {
        uint8 lo;
        uint8 hi;
        cpu_pace_cycles_word(addr);
        cpu_hw_log(addr, 1, 0);
        if (addr >= 0x2140 && addr <= 0x217F)
            return cpu_latch_read16(cpu, ReadRegWord(addr));
        lo = ReadRegOpenBus(addr, g_open_bus);
        g_open_bus = lo;
        hi = ReadRegOpenBus((uint16)(addr + 1), g_open_bus);
        return cpu_latch_read16(cpu, (uint16)lo | ((uint16)hi << 8));
    }
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_SUPERFX) {
        uint8 lo = cart_read(g_snes->cart, bank, addr);
        g_open_bus = lo;
        uint8 hi = cart_read(g_snes->cart, bank, (uint16)(addr + 1));
        return cpu_latch_read16(cpu, (uint16)lo | ((uint16)hi << 8));
    }
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_SA1) {
        uint8 lo = cart_read(g_snes->cart, bank, addr);
        g_open_bus = lo;
        uint8 hi = cart_read(g_snes->cart, bank, (uint16)(addr + 1));
        return cpu_latch_read16(cpu, (uint16)lo | ((uint16)hi << 8));
    }
    /* Cx4 window. Compose from two byte reads; if the high byte leaves the
     * window (word read at $7FFF) route it through cpu_read8 so the boundary
     * uses the same logic as everything else. */
    if (g_snes && cart_is_cx4_window(g_snes->cart, bank, addr)) {
        uint16 hi_addr = (uint16)(addr + 1);
        uint8 lo = cart_read(g_snes->cart, bank, addr);
        g_open_bus = lo;
        uint8 hi = cart_is_cx4_window(g_snes->cart, bank, hi_addr)
            ? cart_read(g_snes->cart, bank, hi_addr)
            : cpu_read8(cpu, bank, hi_addr);
        return cpu_latch_read16(cpu, (uint16)lo | ((uint16)hi << 8));
    }
    if (g_snes && cart_is_dsp1_window(g_snes->cart, bank, addr)) {
        uint16 hi_addr = (uint16)(addr + 1);
        uint8 lo = cart_read(g_snes->cart, bank, addr);
        g_open_bus = lo;
        uint8 hi = cart_is_dsp1_window(g_snes->cart, bank, hi_addr)
            ? cart_read(g_snes->cart, bank, hi_addr)
            : cpu_read8(cpu, bank, hi_addr);
        return cpu_latch_read16(cpu, (uint16)lo | ((uint16)hi << 8));
    }
    int sram_lo = cpu_sram_offset(bank, addr);
    if (sram_lo >= 0) {
        /* Compose word from two byte fetches. If the high byte crosses
         * out of SRAM (e.g. word read at $70:$7FFF), fall through to
         * cpu_read8 for that byte so the boundary is handled by the
         * same routing logic. */
        int sram_hi = cpu_sram_offset(bank, (uint16)(addr + 1));
        uint8 lo = g_sram[sram_lo];
        g_open_bus = lo;
        uint8 hi = (sram_hi >= 0)
            ? g_sram[sram_hi]
            : cpu_read8(cpu, bank, (uint16)(addr + 1));
        return cpu_latch_read16(cpu, (uint16)lo | ((uint16)hi << 8));
    }
    /* Split an unmapped LoROM word (including the $7FFF/$8000 boundary)
     * through the byte bus so the second fetch observes the first latch. */
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_LOROM &&
        (bank & 0x7f) < 0x40 && addr >= 0x6000 && addr < 0x8000) {
        uint8 lo = cpu_read8(cpu, bank, addr);
        uint8 hi = cpu_read8(cpu, bank, (uint16)(addr + 1));
        return cpu_latch_read16(cpu, (uint16)lo | ((uint16)hi << 8));
    }
    /* ROM word read. */
    const uint8 *p = RomPtr(((uint32)bank << 16) | addr);
    return cpu_latch_read16(cpu, (uint16)p[0] | ((uint16)p[1] << 8));
}

void cpu_write8(CpuState *cpu, uint32 bank_arg, uint32 addr_arg, uint32 v_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg; uint8 v = (uint8)v_arg;
    if (g_snes && g_snes->cart)
        cart_note_cpu_bus(g_snes->cart, bank, addr);
    g_open_bus = v;
    if (g_wlog_addr_enabled) {
        if (g_wlog_addr_enabled < 0) wlog_addr_lazy();
        if (g_wlog_addr_enabled > 0) wlog_addr_note(bank, addr, v, 1);
    }
    int off = cpu_wram_offset(bank, addr);
    if (off >= 0) {
        uint8 old = g_ram[off];
        g_ram[off] = v;
        /* Optional title hook for game-specific stage-window tracking. */
        if (g_stage_window_store_hook) {
            if (off >= 0x1E72 && off <= 0x1E79)
                g_stage_window_store_hook((uint32_t)off, g_interp816_cur_pc);
        }
        cpu_trace_wram_write_check(cpu, bank, addr, off,
                                   (uint16)old, (uint16)v, 1);
        /* Also route through the dedicated 1M-entry WRAM-only ring so
         * writes survive when the main cpu_trace ring gets buried by
         * unrelated events (e.g. a BCS-self-loop block firing millions
         * of BLOCK events). IndirWriteByte/Word (common_rtl.h) already
         * does this for indirect stores; mirror it here for the
         * cpu_write8/16 path. */
#if SNESRECOMP_REVERSE_DEBUG
        extern void debug_on_wram_write_byte(uint32_t, uint8_t, uint8_t);
        debug_on_wram_write_byte((uint32_t)off, old, v);
#endif
        return;
    }
    if (is_hw_reg(bank, addr)) { cpu_pace_cycles(addr); cpu_hw_log(addr, 0, v); WriteReg(addr, v); return; }
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_SUPERFX) {
        cart_write(g_snes->cart, bank, addr, v); return;
    }
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_SA1) {
        cart_write(g_snes->cart, bank, addr, v); return;
    }
    /* Cx4 coprocessor window. Must run BEFORE the drop-through below, or the
     * command register write that triggers every Cx4 operation is silently
     * discarded and the game spins on the status register forever. */
    if (g_snes && cart_is_cx4_window(g_snes->cart, bank, addr)) {
        cart_write(g_snes->cart, bank, addr, v); return;
    }
    if (g_snes && cart_is_dsp1_window(g_snes->cart, bank, addr)) {
        cart_write(g_snes->cart, bank, addr, v); return;
    }
    int sram = cpu_sram_offset(bank, addr);
    if (sram >= 0) { g_sram[sram] = v; return; }
    /* ROM / unmapped write: drop. */
}

/* Whether a byte store to WRAM is, in cpu_write8, nothing but the store
 * (and the open-bus and bus-address notes): no write log, no title hook, no
 * trace or reverse-debug build. For code that makes such stores itself (the
 * 65816 JIT's fast store path). */
int cpu_wram_store_plain(void) {
#if SNESRECOMP_TRACE || SNESRECOMP_REVERSE_DEBUG
    return 0;
#else
    return g_wlog_addr_enabled == 0 && !g_stage_window_store_hook;
#endif
}

void cpu_write16(CpuState *cpu, uint32 bank_arg, uint32 addr_arg, uint32 v_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg; uint16 v = (uint16)v_arg;
    if (g_snes && g_snes->cart)
        cart_note_cpu_bus(g_snes->cart, bank, addr);
    g_open_bus = (uint8)v;
    if (g_wlog_addr_enabled) {
        if (g_wlog_addr_enabled < 0) wlog_addr_lazy();
        if (g_wlog_addr_enabled > 0) wlog_addr_note(bank, addr, v, 2);
    }
    int off = cpu_wram_offset(bank, addr);
    if (off >= 0) {
        uint16 hi_addr = (uint16)(addr + 1);
        int hi_off = cpu_wram_offset(bank, hi_addr);
        if (hi_off != off + 1) {
            /* Same boundary class as cpu_read16 above. Route each byte
             * through the authoritative byte bus so WRAM wrap and WRAM->I/O
             * crossings preserve their distinct mappings and side effects. */
            cpu_write8(cpu, bank, addr, (uint8)(v & 0xFF));
            cpu_write8(cpu, bank, hi_addr, (uint8)(v >> 8));
            return;
        }
    }
    if (off >= 0 && off + 1 < 0x20000) {
        uint16 old = (uint16)g_ram[off]
                   | ((uint16)g_ram[off + 1] << 8);
        g_ram[off]     = (uint8)(v & 0xFF);
        g_ram[off + 1] = (uint8)(v >> 8);
        g_open_bus = (uint8)(v >> 8);
        if (g_stage_window_store_hook) {
            if ((off >= 0x1E72 && off <= 0x1E79) ||
                (off + 1 >= 0x1E72 && off + 1 <= 0x1E79)) {
                /* Word store: tip = odd byte so the hook's hi-byte gate fires. */
                uint32_t tip = (uint32_t)off;
                if (off == 0x1E74 || off == 0x1E78)
                    tip = (uint32_t)off + 1u;
                g_stage_window_store_hook(tip, g_interp816_cur_pc);
            }
        }
        cpu_trace_wram_write_check(cpu, bank, addr, off, old, v, 2);
#if SNESRECOMP_REVERSE_DEBUG
        extern void debug_on_wram_write_word(uint32_t, uint16_t, uint16_t);
        debug_on_wram_write_word((uint32_t)off, old, v);
#endif
        return;
    }
    if (is_hw_reg(bank, addr)) {
        cpu_pace_cycles_word(addr);
        cpu_hw_log(addr, 0, v);
        WriteRegWord(addr, v);
        g_open_bus = (uint8)(v >> 8);
        return;
    }
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_SUPERFX) {
        cart_write(g_snes->cart, bank, addr, (uint8)v);
        cart_write(g_snes->cart, bank, (uint16)(addr + 1), (uint8)(v >> 8));
        g_open_bus = (uint8)(v >> 8);
        return;
    }
    if (g_snes && g_snes->cart && g_snes->cart->type == CART_SA1) {
        cart_write(g_snes->cart, bank, addr, (uint8)v);
        cart_write(g_snes->cart, bank, (uint16)(addr + 1), (uint8)(v >> 8));
        g_open_bus = (uint8)(v >> 8);
        return;
    }
    /* Cx4 window. Low byte then high byte, matching the guest's bus order —
     * both games set up a 16-bit operand then poke the command register with a
     * separate 8-bit store, so ordering here is observable. */
    if (g_snes && cart_is_cx4_window(g_snes->cart, bank, addr)) {
        cart_write(g_snes->cart, bank, addr, (uint8)v);
        uint16 hi_addr = (uint16)(addr + 1);
        if (cart_is_cx4_window(g_snes->cart, bank, hi_addr))
            cart_write(g_snes->cart, bank, hi_addr, (uint8)(v >> 8));
        else
            cpu_write8(cpu, bank, hi_addr, (uint8)(v >> 8));
        g_open_bus = (uint8)(v >> 8);
        return;
    }
    if (g_snes && cart_is_dsp1_window(g_snes->cart, bank, addr)) {
        cart_write(g_snes->cart, bank, addr, (uint8)v);
        uint16 hi_addr = (uint16)(addr + 1);
        if (cart_is_dsp1_window(g_snes->cart, bank, hi_addr))
            cart_write(g_snes->cart, bank, hi_addr, (uint8)(v >> 8));
        else
            cpu_write8(cpu, bank, hi_addr, (uint8)(v >> 8));
        g_open_bus = (uint8)(v >> 8);
        return;
    }
    int sram_lo = cpu_sram_offset(bank, addr);
    if (sram_lo >= 0) {
        g_sram[sram_lo] = (uint8)(v & 0xFF);
        int sram_hi = cpu_sram_offset(bank, (uint16)(addr + 1));
        if (sram_hi >= 0) g_sram[sram_hi] = (uint8)(v >> 8);
        else cpu_write8(cpu, bank, (uint16)(addr + 1), (uint8)(v >> 8));
        g_open_bus = (uint8)(v >> 8);
        return;
    }
    /* ROM / unmapped write: drop. */
    g_open_bus = (uint8)(v >> 8);
}

void cpu_state_init(CpuState *cpu) {
    cpu_set_A(0);
    /* No cpu->B init — B is derived from (A >> 8) and has no separate state. */
    cpu_set_X(0);
    cpu_set_Y(0);
    cpu_set_S(0x01FF);
    cpu_set_D(0);
    cpu_set_DB(0);
    cpu_set_PB(0);
    /* Reset state per 65816 spec: emulation=1, M=X=I=1 (P=0x34). */
    cpu_set_P(CPU_P_M | CPU_P_X | CPU_P_I);
    cpu_set_emulation(1);
    g_open_bus = 0;
    g_master_cycles = 0;
    g_coprocessor_master_cycles = 0;
}

#ifdef N64_TIME_CATS
uint32_t g_tcat_cur, g_tcat_t;
uint64_t g_tcat_acc[TCAT_N];
#ifdef N64_TIME_SWITCHES
uint32_t g_tcat_sw[TCAT_N][TCAT_N];
#endif
uint32_t g_tcat_iters, g_tcat_ops;
#endif
