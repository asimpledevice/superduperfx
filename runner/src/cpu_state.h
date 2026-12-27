#pragma once

/*
 * snesrecomp v2 runtime: the 65816 CPU state.
 *
 * There is one CPU, g_cpu. Its registers and flags are reached through the
 * accessors in cpu_regs.h (cpu_A(), cpu_set_A(v), cpu_flag_C(),
 * cpu_set_nz8(v), ...), which decide where each one lives: in reserved FPU
 * registers on N64 (CPUFPU=1), in g_cpu's reg_* fields otherwise. A CpuState
 * record also serves as a saved copy of the whole state (cpu_regs_store /
 * cpu_regs_load).
 *
 * WRAM is g_ram; the data bus latch is g_open_bus.
 */

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional game hook for title-specific WRAM window tracking. The interpreter
 * updates g_interp816_cur_pc before each opcode. */
typedef void (*CpuStageWindowStoreHook)(uint32_t ram_off, uint32_t pc24);
extern uint32_t g_interp816_cur_pc;
void cpu_set_stage_window_store_hook(CpuStageWindowStoreHook hook);

/* Canonical flat g_ram offset for full WRAM and its low-bank mirrors.
 * Returns -1 when the address is not WRAM. Keep every runtime observer on
 * this helper so tracing and memory access cannot disagree about aliases. */
static inline int32_t cpu_wram_offset(uint8 bank, uint16 addr) {
    if (bank == 0x7E) return (int32_t)addr;
    if (bank == 0x7F) return 0x10000 + (int32_t)addr;
    if (addr < 0x2000 &&
        (bank <= 0x3F || (bank >= 0x80 && bank <= 0xBF))) {
        return (int32_t)addr;
    }
    return -1;
}

/*
 * Is pc24 a plausible place to RESUME execution?
 *
 * A frame-model host keeps its own guest execution cursor between frames, and
 * that cursor is host state no guest snapshot carries. When it is lost — a
 * state load that skipped the game's extra chunk, a rollback restore before
 * the residue carried it — the host resumes on whatever was left behind, and
 * the guest wedges somewhere unrelated with no error. Measured in this port
 * as a netplay follower sitting at reset PPU state (inidisp=$80) while its
 * sim tick kept advancing. psxrecomp guards the same cursor with
 * rb_resume_pc_ok(); this is the SNES shape of that test.
 *
 * Deliberately permissive: it rejects what CANNOT be code, not everything
 * unusual. A false reject would refuse a legitimate resume, which is worse
 * than the miss it is trying to catch.
 */
static inline int cpu_pc24_resumable(uint32_t pc24) {
    uint8 bank = (uint8)((pc24 >> 16) & 0xFF);
    uint16 addr = (uint16)(pc24 & 0xFFFF);
    if (pc24 == 0)
        return 0;                       /* the "never booted" sentinel */
    if (cpu_wram_offset(bank, addr) >= 0)
        return 1;                       /* WRAM and its low-bank mirrors */
    /* MMIO / expansion window is readable but is not code. */
    if (addr >= 0x2000 && addr < 0x6000 &&
        (bank <= 0x3F || (bank >= 0x80 && bank <= 0xBF)))
        return 0;
    /* The vector table itself is data; resuming there means executing it. */
    if ((bank == 0x00 || bank == 0x80) && addr >= 0xFFE0)
        return 0;
    return 1;                           /* ROM window, SRAM window, HiROM */
}

/* ── Register / flag state ─────────────────────────────────────────────── */

typedef struct CpuState {
    /* Accumulator and index registers. Stored as 16-bit always; the
     * M / X flags govern semantic width when codegen reads/writes them.
     * In M=1 mode only the low byte is semantically live, but the high
     * byte is preserved verbatim across 8-bit ops — it's still part of
     * the 16-bit accumulator and surfaces under XBA / TDC / PHA-16.
     *
     * NOTE: there is no separate `B` field. The byte the 65816 calls B
     * is by definition `(A >> 8) & 0xFF`. A previous shadow `B` field
     * went stale on every 16-bit LDA and produced silent XBA bugs
     * (Layer-3 stripe corruption — see TROUBLESHOOTING.md). Reads of
     * "B" route through the cpu_read_b() helper below or `(A >> 8)`
     * inline; nothing ever writes B as separate state. */
    uint16 reg_A;
    uint16 reg_X;
    uint16 reg_Y;

    /* Stack and direct-page pointers, bank registers. */
    uint16 reg_S;
    uint16 reg_D;
    uint8  reg_DB;
    uint8  reg_PB;

    /* The status register in parts (cpu_regs.h): M, X, I and D in place;
     * the last N/Z result; C and V. cpu_P() assembles the byte. */
    uint8  reg_P_mxid;
    uint32_t reg_nz;
    uint8  reg_flag_C;
    uint8  reg_flag_V;

    /* The E flag. */
    uint8  reg_emulation;

    /* A saved copy's whole status byte (cpu_regs_store); its N and Z bits
     * agree with reg_nz. */
    uint8  reg_P;

    /* Saved copies, for code that keeps a CpuState record (the rollback
     * residue): cpu_regs_store/cpu_regs_load fill them. The live values are
     * g_open_bus (the data bus latch: unmapped reads return it, every byte
     * read or written replaces it), g_master_cycles (elapsed SNES master
     * clocks, charged per block at the code region's speed; it paces the
     * SPC700) and g_coprocessor_master_cycles (the master clock a cartridge
     * coprocessor sees during the current block, latched before the block's
     * charge). See cpu_regs.h. WRAM is g_ram. */
    uint8  reg_open_bus;
    uint64_t reg_master_cycles;
    uint64_t reg_coprocessor_master_cycles;
} CpuState;

/* The 65816 registers (A..PB, P and its m/x/E bits) are reached only through
 * these accessors (cpu_regs.h), never as fields: there is one CPU state,
 * g_cpu, and the accessors decide where its registers live. The fields are
 * named reg_* so that a direct access fails to compile; a saved copy of the
 * state (rollback) is the one place they are named. */
extern struct CpuState g_cpu;
extern uint8 g_ram[0x20000];   /* WRAM (common_rtl.c) */
extern uint8 g_open_bus;       /* the CPU data bus latch (cpu_state.c) */
#include "cpu_regs.h"

/* P-bit positions (matches 65816 hardware). */
#define CPU_P_C  0x01u  /* Carry */
#define CPU_P_Z  0x02u  /* Zero */
#define CPU_P_I  0x04u  /* IRQ disable */
#define CPU_P_D  0x08u  /* Decimal */
#define CPU_P_X  0x10u  /* Index width (1=8-bit) */
#define CPU_P_M  0x20u  /* Memory/A width (1=8-bit) */
#define CPU_P_V  0x40u  /* Overflow */
#define CPU_P_N  0x80u  /* Negative */


/* ── Memory access ──────────────────────────────────────────────────────── */

/*
 * Memory helpers map a 24-bit logical address (bank << 16 | abs) onto
 * g_ram, the cartridge and the I/O registers. Width: 1 or 2 bytes (LE).
 */

uint8  cpu_read8 (CpuState *cpu, uint32 bank, uint32 addr);
uint8  cpu_read8_hwreg(CpuState *cpu, uint32 bank, uint32 addr);   /* (the address is known to be a hardware register) */
void   cpu_write8_hwreg(CpuState *cpu, uint32 bank, uint32 addr, uint32 v);
uint16 cpu_read16(CpuState *cpu, uint32 bank, uint32 addr);
void   cpu_write8 (CpuState *cpu, uint32 bank, uint32 addr, uint32 v);
void   cpu_write16(CpuState *cpu, uint32 bank, uint32 addr, uint32 v);
/* Master clocks for one bus transfer at adr (FastROM per $420D). Inline for
 * the interpreter's per-transfer timing; cpu_region_speed is the same. */
extern uint8_t g_memsel;
static inline uint32_t cpu_region_speed_inline(uint32_t adr) {
    uint8_t bank = (uint8_t)(adr >> 16);
    uint16_t a = (uint16_t)adr;
    if (bank >= 0x40 && bank <= 0x7f) return 8;
    if (bank >= 0xc0) return g_memsel ? 6 : 8;
    if (a >= 0x8000) {
        if (bank <= 0x3f) return 8;
        return g_memsel ? 6 : 8;
    }
    if (a < 0x2000) return 8;
    if (a < 0x4000) return 6;
    if (a < 0x4200) return 12;
    if (a < 0x6000) return 6;
    return 8;
}
uint32_t  cpu_region_speed(uint32_t adr);
/* SNESRECOMP_WLOG_ADDR hook for direct-WRAM stores that bypass cpu_write8/16
 * (DMA A-bus writes in snes_write, WMDATA $2180). wa = g_ram offset. */
void wlog_addr_note_direct(uint32_t wa, uint8_t v, const char *via);
/* Optional interp step-ring dump used by the WLOG_ADDR_HALT path; installed
 * by interp_bridge.c at load when that TU is linked, NULL otherwise. */
#include <stdio.h>
extern void (*g_interp_recent_dump_hook)(int n, FILE *out);
/* ── Interrupt-frame ABI (Option-1 cpu->S model) ────────────────────────── */

/* Model the 65816 hardware interrupt-entry push. Hardware pushes, in order
 * (S decreasing): native = PB, PCH, PCL, P (4 bytes); emulation = PCH, PCL,
 * P (3 bytes). pc24 is the PC RTI resumes at. */
static inline void cpu_push_interrupt_frame_at(CpuState *cpu, uint32 pc24) {
    if (!cpu_emulation()) {
        cpu_write8(cpu, 0x00, cpu_S(), (uint8)(pc24 >> 16)); cpu_set_S((uint16)(cpu_S() - 1));
    }
    cpu_write8(cpu, 0x00, cpu_S(), (uint8)(pc24 >> 8)); cpu_set_S((uint16)(cpu_S() - 1));  /* PCH */
    cpu_write8(cpu, 0x00, cpu_S(), (uint8)pc24); cpu_set_S((uint16)(cpu_S() - 1));  /* PCL */
    cpu_write8(cpu, 0x00, cpu_S(), cpu_P()); cpu_set_S((uint16)(cpu_S() - 1));
    /* Preserve the interrupted flags in the frame, then enter the handler
     * with IRQ masked and binary arithmetic. RTI restores the saved P. */
    cpu_set_flag_I(1);
    cpu_set_flag_D(0);
}

/* A JSR's 2-byte return frame ($0000), for a host that starts a routine: its
 * final RTS pops it. */
static inline void cpu_push_jsr_return_frame(CpuState *cpu) {
    cpu_write8(cpu, 0x00, cpu_S(), 0x00); cpu_set_S((uint16)(cpu_S() - 1));  /* PCH */
    cpu_write8(cpu, 0x00, cpu_S(), 0x00); cpu_set_S((uint16)(cpu_S() - 1));  /* PCL */
}

/* ── Initialisation ─────────────────────────────────────────────────────── */

/* Initialise `cpu` to a 65816 reset state: emulation=1, P=0x34
 * (M=X=I=1, others clear), S=0x01FF, D=0, DB=PB=0, A/B/X/Y zero, and
 * the clocks and open bus to zero. WRAM is g_ram. */
void cpu_state_init(CpuState *cpu);

/* The singleton runtime CpuState. Defined alongside g_ram in
 * common_rtl.c. */
extern CpuState g_cpu;

int cpu_wram_store_plain(void);   /* cpu_state.c */

/* Live $420D FastROM (MEMSEL) bit, tracked in common_rtl.c WriteReg. */
extern uint8_t g_memsel;


#ifdef __cplusplus
}
#endif
