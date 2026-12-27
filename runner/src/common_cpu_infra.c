#include "common_cpu_infra.h"
#include "cpu_fast_map.h"
#include "audio_trace.h"
#include "framedump.h"
#include "types.h"
#include "common_rtl.h"
#include "recomp_hw.h"
#include "snes/cpu.h"
#include "snes/snes.h"
#include "snes/msu1.h"
#include "snes/interp_bridge.h"
#include "util.h"
#include "cpu_trace.h"
#include "debug_server.h"
#include "cpu_state.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

Snes *g_snes;
Cpu *g_snes_cpu;

bool g_fail;
const RtlGameInfo *g_rtl_game_info;

/* Registered game title, or "unknown" before registration. */
const char *rtl_game_title(void) {
  return (g_rtl_game_info && g_rtl_game_info->title) ? g_rtl_game_info->title
                                                     : "unknown";
}

static void rtl_snes_charge_master_cycles(Snes *snes, uint64_t clocks) {
  g_master_cycles += clocks;
  snes_sync_master_clock(snes, g_master_cycles);
}

void RtlRegisterGame(const RtlGameInfo *info) {
  g_rtl_game_info = info;
  RtlSetStateExtraBound(NULL);
  /* Arm MSU-1 from the environment for every game, with no per-game
   * wiring. Inert (default-OFF) unless SNESRECOMP_MSU1 is set. A game's
   * main.c may additionally call msu1_set_rom_path() to enable the
   * "auto" base-from-ROM-name mode. */
  msu1_init();

}

/* The audio trace's port ring stamps each event with the beam position. */
/* Coprocessors catch up to the CPU's clock; it lives in a register
 * (cpu_regs.h), so the cartridge reads it through this function. */
static uint64_t cpu_coprocessor_clock(void) {
  return g_coprocessor_master_cycles;
}

static void snes_beam_probe_for_audio_trace(uint16_t *vpos, uint16_t *hpos) {
  *vpos = g_snes ? g_snes->vPos : 0;
  *hpos = g_snes ? g_snes->hPos : 0;
}

uint8_t *SnesRomPtr(uint32 v) {
  return (uint8 *)RomPtr(v);
}

// Apply the native-mode CPU state the real ROM's reset vector would
// have established. See header comment.
void SnesEnterNativeMode(void) {
  g_snes_cpu->e = false;
  g_snes_cpu->sp = 0x01FF;
  g_snes_cpu->dp = 0;
  g_snes_cpu->mf = false;
  g_snes_cpu->xf = false;
  g_snes_cpu->d = false;
  g_snes_cpu->i = true;
}

// Resolve a 16-bit-indirect-through-DP pointer using the current
// data bank register. See comment in common_rtl.h for why this
// matters for `(dp)`, `(dp),Y`, `(dp,X)` addressing modes.
uint8_t *IndirPtrDB(uint8 dp_addr, uint16 offs) {
  LongPtr p = MAKE_LONG((uint16)g_ram[dp_addr] | ((uint16)g_ram[dp_addr + 1] << 8),
                        g_snes_cpu->db);
  return IndirPtr(p, offs);
}

/* What the interpreter is running, for diagnostics: one entry per nested
 * bridge run (interp_bridge.c names it by its entry PC). */
#define RECOMP_STACK_DEPTH 64
const char *g_last_recomp_func = "(none)";
const char *g_recomp_stack[RECOMP_STACK_DEPTH];
int g_recomp_stack_top = 0;

void cpu_guest_scope_unwind(void) { g_recomp_stack_top = 0; }

void RecompStackPush(const char *name) {
  if (g_recomp_stack_top < RECOMP_STACK_DEPTH) g_recomp_stack[g_recomp_stack_top++] = name;
  g_last_recomp_func = name;
  debug_server_profile_push(name);
  boundary_audit_record_entry(name);   /* (after the push: its depth is post-push) */
}

void RecompStackPop(void) {
  if (g_recomp_stack_top > 0) {
    boundary_audit_record_exit(g_recomp_stack[g_recomp_stack_top - 1]);
    g_recomp_stack_top--;
  }
  g_last_recomp_func = g_recomp_stack_top > 0 ? g_recomp_stack[g_recomp_stack_top - 1] : "(none)";
}

/* ── DRAM refresh ──
 * Hardware stalls the CPU ~40 master clocks once per scanline, vblank
 * included — a ~2.9% tax on execution this runtime never paid. Unpaid, a
 * scene load completes its lag blocks early (measured 33/46/32 frames vs
 * Mesen's 36/47/35 before this and the DMA-time charge), shifting the parity
 * of the pass that spawns objects; the sprite hover (gated on the pass
 * counter) then pairs with the wrong animation phase and publishes sprite
 * tables hardware never shows.
 *
 * The interpreter charges from its per-opcode advance.
 * The park path (idle-spin skip) exempts its own jumps — parked time
 * displaces no work, and taxing it would drift IRQ latch points. A jump of
 * more than 4096 lines is treated as a teleport (boot, savestate load) and
 * exempted rather than charged. */
uint64_t g_refresh_charged_upto;
uint64_t g_refresh_phase;
#define s_refresh_phase g_refresh_phase
void snes_refresh_exempt(void) { g_refresh_charged_upto = g_master_cycles; }
void snes_refresh_charge(void) {
  uint64_t m = g_master_cycles;
  if (g_refresh_charged_upto == 0 || m < g_refresh_charged_upto) {
    g_refresh_charged_upto = m;
    return;
  }
  uint64_t delta = m - g_refresh_charged_upto;
  s_refresh_phase += delta;
  /* Almost always under one line: skip the 64-bit divide (expensive on
   * in-order CPUs such as the N64's VR4300). Same result either way. */
  uint64_t lines = s_refresh_phase < 1364u ? 0 : s_refresh_phase / 1364u;
  if (lines > 4096u) {            /* teleport, not execution */
    s_refresh_phase = 0;
    g_refresh_charged_upto = m;
    return;
  }
  if (lines) {
    s_refresh_phase -= lines * 1364u;
    g_master_cycles += 40u * lines;
  }
  g_refresh_charged_upto = g_master_cycles;
}

/*
 * Rollback accessors. s_refresh_phase is the sub-scanline remainder and
 * g_refresh_charged_upto the high-water mark; together they decide how much
 * refresh tax the next block pays. Neither is in snes_saveload — they are host
 * accounting, not guest memory — so a rewind used to leave them holding the
 * discarded timeline's phase and the replayed frame was charged a different
 * number of cycles than the frame it replaced. Measured as hPos,
 * apuCatchupCycles and autoJoyTimer diverging on the first replayed tick with
 * guest memory byte-identical, both offline and across a real Linux/Windows
 * match (RB POST FORK on episode #1, same digests every run).
 */
void snes_refresh_state_get(uint64_t *phase, uint64_t *charged_upto) {
  if (phase) *phase = s_refresh_phase;
  if (charged_upto) *charged_upto = g_refresh_charged_upto;
}

void snes_refresh_state_set(uint64_t phase, uint64_t charged_upto) {
  s_refresh_phase = phase;
  g_refresh_charged_upto = charged_upto;
}

Snes *SnesInit(const uint8 *data, int data_size) {
  g_snes = snes_init(g_ram);
  snes_set_master_clock_charge_hook(rtl_snes_charge_master_cycles);
  snes_set_wram_write_log_hook(wlog_addr_note_direct);
  /* The CPU's reset state, before snes_reset(). A port's own cpu_state_init()
   * in its initialize hook, below, is harmless: same call, same moment. */
  cpu_state_init(&g_cpu);
  cart_set_master_clock_source(g_snes->cart, cpu_coprocessor_clock);
  g_snes_cpu = g_snes->cpu;
  g_dma = g_snes->dma;
  g_ppu = g_snes->ppu;
  audio_trace_set_beam_probe(snes_beam_probe_for_audio_trace);

  if (data_size != 0) {
    bool loaded = snes_loadRom(g_snes, data, data_size);
    if (!loaded) {
      return NULL;
    }
    g_rom = g_snes->cart->rom;
    cpu_fast_map_rebuild();
    assert(g_rtl_game_info && "RtlRegisterGame must be called before SnesInit");

    if (g_rtl_game_info->initialize)
      g_rtl_game_info->initialize();
    snes_reset(g_snes, true); // reset after loading
    /* The machine is new; the HOST-SIDE pacing that drives it must be too.
     *
     * snes_reset clears the guest (WRAM included). It does not touch the frame
     * counter or the APU pacing anchors, which live in the runtime and outlive
     * any one Snes -- so a rematch re-entered through SnesInit inherited the
     * previous session's counter and anchors. The APU was then caught up by a
     * different number of cycles than on a first boot, the CPU read different
     * values from its ports while booting, and the two peers' WRAM and APU
     * digests came out different at tick 0 -- a rematch that could never start
     * even with nobody touching anything.
     *
     * RtlReset (the soft-reset path) has always done this. SnesInit is the
     * other way into a fresh machine and has to agree with it: two entry
     * points must not disagree about what "cold boot" means. */
    rtl_reset_host_pacing();
    g_snes->beamMasterLast = g_master_cycles;
    SnesEnterNativeMode();
  } else {
    g_snes->cart->ramSize = 2048;
    g_snes->cart->ram = calloc(1, 2048);
    assert(g_rtl_game_info && "RtlRegisterGame must be called before SnesInit");
    if (g_rtl_game_info->initialize)
      g_rtl_game_info->initialize();
    ppu_reset(g_snes->ppu);
    dma_reset(g_snes->dma);
  }

  g_sram = g_snes->cart->ram;
  g_sram_size = g_snes->cart->ramSize;
  return g_snes;
}
