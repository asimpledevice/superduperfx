#pragma once

#include "types.h"
#include <stdio.h>


typedef struct Snes Snes;
typedef struct Cpu Cpu;

extern Snes *g_snes;
extern Cpu *g_snes_cpu;
extern bool g_fail;

Snes *SnesInit(const uint8 *data, int data_size);
uint8_t *SnesRomPtr(uint32 v);

// Apply the native-mode CPU state the real ROM's reset vector would
// have established (CLC;XCE / REP #$38 / TCD / TCS / SEI). The recomp
// path never executes those opcodes, so RtlReset and SnesInit invoke
// this after snes_reset to pick up where the ROM would be at $8028.
void SnesEnterNativeMode(void);

typedef void CpuInfraInitializeFunc(void);
typedef void RunOneFrameOfGameFunc(void);

typedef enum RtlEnhancedRenderResult {
  kRtlEnhancedRender_NotHandled = 0,
  kRtlEnhancedRender_Handled = 1,
} RtlEnhancedRenderResult;

typedef struct RtlEnhancedRendererFrame {
  uint8 *pixels;
  size_t pitch;
  int width;
  int height;
  uint32 render_flags;
  uint16 widescreen_extra;
  int default_renderer_done;
} RtlEnhancedRendererFrame;

typedef RtlEnhancedRenderResult RtlEnhancedRenderFrameFunc(
    RtlEnhancedRendererFrame *frame);

void snes_refresh_charge(void);   /* DRAM refresh tax; see common_cpu_infra.c */
/* Inline form of snes_refresh_charge for per-instruction callers: the
 * common case (no line boundary crossed since the last charge) only updates
 * the watermark and phase; anything else takes the full function. Same
 * result as snes_refresh_charge in every case. */
extern uint64_t g_refresh_charged_upto, g_refresh_phase;
/* (forced inline in INTERPREGS builds: there GCC otherwise leaves the
 * per-instruction helpers out of line; forcing it in the default build made
 * the interpreter loop 296 bytes larger and Pitfall slower) */
#ifndef SDFX_HOT_INLINE
#if defined(SNESRECOMP_INTERP_REGS) && SNESRECOMP_INTERP_REGS
#define SDFX_HOT_INLINE static inline __attribute__((always_inline))
#else
#define SDFX_HOT_INLINE static inline
#endif
#endif
SDFX_HOT_INLINE void snes_refresh_charge_inline(uint64_t master_cycles) {
  const uint64_t upto = g_refresh_charged_upto;
  if (upto != 0 && master_cycles >= upto &&
      g_refresh_phase + (master_cycles - upto) < 1364u) {
    g_refresh_phase += master_cycles - upto;
    g_refresh_charged_upto = master_cycles;
    return;
  }
  snes_refresh_charge();
}
void snes_refresh_exempt(void);   /* mark a master-clock teleport (park, load) */
/* Rollback: the refresh tax carries a sub-scanline remainder and a high-water
 * mark across frames, and both decide how many cycles the NEXT block is
 * charged. A rewind that leaves them on the discarded timeline replays the
 * same code for a different number of master cycles. See common_cpu_infra.c. */
void snes_refresh_state_get(uint64_t *phase, uint64_t *charged_upto);
void snes_refresh_state_set(uint64_t phase, uint64_t charged_upto);
/* Diagnostics: the name of the running interpreter entry (common_cpu_infra.c). */
extern const char *g_last_recomp_func;
extern int g_recomp_stack_top;
void RecompStackPush(const char *name);
void RecompStackPop(void);
/* Discard host frames after an isolated guest budget abort. Caller must have
 * entered the scope with no guest/interrupt frames on its own host stack. */
void cpu_guest_scope_unwind(void);

struct SaveLoadInfo;

typedef struct RtlGameInfo {
  const char *title;
  CpuInfraInitializeFunc *initialize;
  RunOneFrameOfGameFunc *run_frame;
  RunOneFrameOfGameFunc *draw_ppu_frame;
  /* Optional title-owned native/enhanced presentation hook. Hosts must keep
   * this opt-in and leave draw_ppu_frame as the default console renderer. */
  RtlEnhancedRenderFrameFunc *enhanced_render_frame;
  // Filename prefix used by RtlSaveLoad, e.g. "save" produces
  // "saves/save%d.sav". If NULL, framework uses "%s_save" with title.
  const char *save_name_prefix;
  /* Optional save-state extension hooks — all NULL-safe (SMW/Zelda leave
   * them unset). state_save_extra streams a game-specific chunk appended
   * after the snes_saveload blob (format v5+); state_load_extra reads it
   * back (only called when the file carries one). on_state_loaded fires
   * after EVERY successful load, with the file's format version, so the
   * game can reconcile host-side execution state that the guest snapshot
   * cannot capture (e.g. MMX tears down and rebuilds its task fibers). */
  void (*state_save_extra)(struct SaveLoadInfo *sli);
  void (*state_load_extra)(struct SaveLoadInfo *sli, uint32_t version);
  void (*on_state_loaded)(uint32_t version);
  /* Optional soft-return rematch hook — NULL-safe. Called from
   * snes_host_session_reset() before SnesInit on lobby rematch so
   * process-lifetime LLE / frame gates do not survive snes_free.
   * Per-title sticky state belongs here (not scattered in main.c). */
  void (*session_reset)(void);
  /* Optional console-reset hook -- NULL-safe. RtlReset (the Reset hotkey)
   * resets the machine underneath a live session; a title that gates its boot
   * on host-side state (a "did I_RESET run" latch, task fibers, LLE resume
   * points) must drop that state here or it resumes its main loop against
   * freshly reset hardware, which is a black screen. Distinct from
   * session_reset, which also restores process-lifetime settings a reset must
   * keep, and from the desktop host's on_reset, which fires after every state
   * jump (loads, rewind), not only a reset. */
  void (*hardware_reset)(void);
  /* Zero uses the framework minimum. A title can reject formats which
   * predate required coprocessor or execution-state data before loading. */
  uint32_t minimum_state_version;

  /* ── Rewindable execution position (rollback snapshots only) ───────────
   *
   * A guest snapshot holds the machine; it does not hold WHERE THE GAME IS
   * in its own code. For a title whose frame model runs the guest on a host
   * fiber, that position is the fiber's C call chain, and rewinding the
   * machine without it leaves the two out of step -- the frame after the
   * rewind resumes where the speculation left off while the RAM says
   * otherwise. Measured on Super Metroid: 21 frames in 1,200 ended in a
   * state they would not otherwise have been in.
   *
   * These hooks let such a title put that position into a ROLLBACK snapshot
   * (in-process, in-memory, this build only -- never a file, never a wire
   * payload; see RtlRollbackSaveToMemory). A title whose execution position
   * already rides in the savestate chunk, or that has none to speak of,
   * leaves them NULL.
   *
   * exec_state_bound is an upper bound for sizing; exec_state_save returns
   * the bytes written, or 0 to abandon the snapshot. */
  size_t (*exec_state_bound)(void);
  size_t (*exec_state_save)(void *out, size_t capacity);
  int    (*exec_state_load)(const void *in, size_t size);
  /* Optional mode/schema identity for checksummed snapshots. A non-NULL
   * identity requires a matching integrity envelope before any guest writes.
   * Unmodified games retain their original RTLS output. */
  const char *(*snapshot_guard_identity)(void);
  /* Validate/stage title-owned payloads from the unwrapped RTLS stream before
   * guest restoration. Must not mutate live gameplay state. False aborts load. */
  bool (*snapshot_preflight)(const void *data, size_t size);
  /* Optional session gate, checked by every file/memory save and load path. */
  bool (*snapshot_allowed)(void);
  /* Optional frame recording/playback at the complete simulation boundary.
   * Called for every execution, including rollback and speculative frames.
   * A recorder returns inputs unchanged; a replay can restore its checkpoint
   * and supply recorded inputs. Rendering/IRQ work remains owned by the host
   * and happens after frame_end. Return false to stop before executing a
   * frame (end of playback or invalid input). NULL preserves ordinary input. */
  bool (*frame_begin)(uint32_t *inputs);
  void (*frame_end)(void);
} RtlGameInfo;

extern const RtlGameInfo *g_rtl_game_info;

// Called by the game-layer before SnesInit so the framework knows
// which game it's running. Framework itself names no specific game.
void RtlRegisterGame(const RtlGameInfo *info);
