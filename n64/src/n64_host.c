/*
 * Interpreter-only N64 host for snesrecomp.
 *
 * Boots a SNES ROM with no recompiled code: every guest instruction runs
 * through the interpreter tier. This is the bring-up baseline for the N64
 * port. It measures how fast the shared runtime (interpreter, PPU, APU)
 * runs on a VR4300 before any native code is added.
 *
 * The ROM is read from the cartridge filesystem at rom:/game.sfc. The
 * Makefile packs it there from ROM=path/to/game.sfc; no ROM is committed.
 *
 * Video: the shared software PPU renders 256x224 XRGB8888, which is
 * converted to a 16-bit 320x240 framebuffer on the CPU. That conversion is
 * a stopgap until an RDP backend exists.
 * Audio: not output yet. The APU still runs, because guest code talks to it.
 */

#include "time_cats.h"
#include "n64_platform.h"
#include "blue_thread.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "beam_frame_driver.h"
#include "common_cpu_infra.h"
#include "common_rtl.h"
#include "snes/ppu.h"
#include "snes/snes.h"
#include "snes/dma.h"
#include "snes/apu.h"
#include "n64_ppu_build.h"
#include "snes/cart.h"
#include "snes/spc.h"
#include "n64_ppu_rdp.h"

/* N64_RENDER: 0 = software PPU only, 1 = RDP backend (software PPU for
 * lines it cannot do), 2 = RDP backend plus the software PPU on every line,
 * comparing the two and logging differences (debug). */
#ifndef N64_RENDER
#define N64_RENDER 1
#endif
/* Draw each frame after the next frame's emulation, so the RSP expands its
 * backgrounds meanwhile (one frame more display latency; emulation is
 * unchanged). Default with the RSP background path. */
#ifndef N64_PIPELINE
#if N64_RENDER == 1 && N64_PRESENT_ASYNC && !defined(N64_PRESENT_RDPWAIT)
/* (the frame is drawn while the next one's emulation runs anyway:
 * n64_ppu_rdp.h, N64_PRESENT_ASYNC) */
#define N64_PIPELINE 0
#elif N64_RENDER && defined(N64_RSPBG)
#define N64_PIPELINE 1
#else
#define N64_PIPELINE 0
#endif
#endif
#ifdef N64_APU_PORTSTAT
uint32_t g_frame_clk[3];
uint32_t g_apu_portstat[6];
#endif
static N64PpuFrame *s_rdp_frame;
static uint32_t *s_pixels;  /* defined below: the software PPU output */

/* The frame description (n64_ppu_desc.c): bands of identical PPU state, the
 * contract for drawing on the RSP (docs/n64/PPU_DESIGN.md, step 1). Built
 * only with N64PPU_DESC=1 (or the check build) until something on the N64
 * consumes it. */
#if defined(N64PPU_DESC_CHECK) && !defined(N64PPU_DESC)
#define N64PPU_DESC 1
#endif
#if N64PPU_DESC
void n64_ppu_desc_begin(const struct Ppu *ppu);
bool n64_ppu_desc_line(const struct Ppu *ppu, int line);
void n64_ppu_desc_end(const struct Ppu *ppu);
#else
#define n64_ppu_desc_begin(ppu) ((void)0)
#define n64_ppu_desc_line(ppu, line) (false)
#define n64_ppu_desc_end(ppu) ((void)0)
#endif

/* The beam driver's raster replay (snes_beam_frame_driver_draw_ppu_frame),
 * with each line expanded for the RDP and the software PPU run only where
 * needed. */
#ifdef N64_PPUSTAGE_PROF
static inline uint32_t ps_count(void) { uint32_t v; __asm__ volatile("mfc0 %0, $9" : "=r"(v)); return v; }
#endif
#if SNESRECOMP_HLE_DRAFT && !N64PPU_DESC && !defined(N64_CLOSED_FRAME)
#define N64_CLOSED_FRAME 0   /* (the closed frame is the description: builds without one draw live) */
#endif
#ifndef N64_CLOSED_FRAME
#define N64_CLOSED_FRAME SNESRECOMP_HLE_DRAFT   /* 0: the draft draws from the live PPU, as the exact build does */
#endif
uint32_t g_close_us;   /* the hand-over's time, summed over the frames of a [timing] line */
#if N64_CLOSED_FRAME
#include "n64_ppu_desc.h"
/* The hand-over (docs/n64/HLE_DRAFT.md): the game's frame has ended. Walk
 * the field once on the live PPU, journal and HDMA line by line, as drawing
 * used to, with every register write noted under its line; copy the VRAM
 * that changed. After this the frame is drawn from what was taken here and
 * the game may run on. */
static const uint16_t *s_closed_vram;
static void close_frame(void) {
  snes_set_hdma_beam_enabled(g_snes, false);
  ppu_rasterRenderBegin(g_ppu);
  ppu_closeBegin(g_ppu);
  n64_ppu_desc_begin(g_ppu);
  dma_initHdma(g_snes->dma);
  dma_doHdma(g_snes->dma);
  for (int line = 1; line <= 224; line++) {
    uint8_t hdmaen;
    ppu_rasterApplyLine(g_ppu, line - 1);
    if (ppu_rasterTakeHdmaen(&hdmaen))
      dma_startDma(g_snes->dma, hdmaen, true);
    n64_ppu_desc_line(g_ppu, line);   /* this line's registers: a band goes on or begins */
    dma_doHdma(g_snes->dma);
  }
  n64_ppu_desc_end(g_ppu);
  ppu_rasterRenderEnd(g_ppu);
  s_closed_vram = n64_ppu_build_close_vram(g_ppu);
  n64_ppu_desc_set_vram(s_closed_vram, (uint32_t)((uintptr_t)s_closed_vram & 0x1fffffffu));
}
#endif
static void draw_frame_rdp(bool software_every_line) {
#if N64_CLOSED_FRAME
  ppu_closedDrawBegin(g_ppu);
  g_ppu->renderVram = s_closed_vram;
  const N64PpuDesc *const cd = n64_ppu_desc_take();
  int cb = 0;
#else
  snes_set_hdma_beam_enabled(g_snes, false);
  ppu_rasterRenderBegin(g_ppu);
  dma_initHdma(g_snes->dma);
  dma_doHdma(g_snes->dma);
#endif
  n64_ppu_build_begin(s_rdp_frame, s_pixels);
#ifdef N64PPU_DESC_CHECK
  { extern uint8_t *g_n64ppu_desc_live_pixels; extern size_t g_n64ppu_desc_live_pitch;
    g_n64ppu_desc_live_pixels = software_every_line ? g_ppu->renderBuffer : NULL;
    g_n64ppu_desc_live_pitch = g_ppu->renderPitch; }
#endif
#if !N64_CLOSED_FRAME
  n64_ppu_desc_begin(g_ppu);
#endif
#ifdef N64_PPUSTAGE_PROF   /* where the stage's time goes, a part: us a frame, logged every 60 frames */
#define PS_T() ps_count()
#define PS_ADD(i, t0) (s_ps[i] += ps_count() - (t0))
#define PS_US(t) ((unsigned long)((uint64_t)(t) * 64 / 3000 / 60))   /* Count: 46.875 MHz; a frame of 60 */
  static uint32_t s_ps[6], s_ps_frames, s_ps_same, s_ps_lines;
#else
#define PS_T() 0u
#define PS_ADD(i, t0) ((void)(t0))
#endif
  for (int line = 1; line <= 224; line++) {
    uint8_t hdmaen;
    uint32_t pt = PS_T();
#if N64_CLOSED_FRAME
    (void)hdmaen;
    bool same = true;
    if (cb < cd->nbands && cd->band[cb].y0 == line) {
      const N64PpuBand *const b = &cd->band[cb++];
      ppu_closedBand(g_ppu, &b->regs, sizeof b->regs, cd->cgram[b->cgram], b->cgram, b->mosaic_start);
      same = false;
#ifdef N64_CLOSED_FLAGS_CHECK   /* (the band's flags against the state-only line's, line by line) */
      { const bool t0 = g_ppu->timeOver, r0 = g_ppu->rangeOver;   /* (each pass from clear flags) */
        g_ppu->timeOver = g_ppu->rangeOver = false;
        ppu_closedSpriteFlags(g_ppu, b->y0, b->y1);
        const bool t1 = g_ppu->timeOver, r1 = g_ppu->rangeOver;
        g_ppu->timeOver = g_ppu->rangeOver = false;
        for (int l = b->y0; l <= b->y1; l++) ppu_runLineState(g_ppu, l);
        static uint32_t s_bands, s_set, s_bad;
        s_bands++;
        if (g_ppu->timeOver || g_ppu->rangeOver) s_set++;
        if (g_ppu->timeOver != t1 || g_ppu->rangeOver != r1) s_bad++;
        if (!(s_bands & 255)) n64_platform_log("[flags] %lu bands: %lu set a sprite-limit flag in the line-by-line pass, %lu differ from it\n",
                                               (unsigned long)s_bands, (unsigned long)s_set, (unsigned long)s_bad);
        g_ppu->timeOver = t0; g_ppu->rangeOver = r0; }
#endif
      ppu_closedSpriteFlags(g_ppu, b->y0, b->y1);
    }
#else
    ppu_rasterApplyLine(g_ppu, line - 1);
    if (ppu_rasterTakeHdmaen(&hdmaen))
      dma_startDma(g_snes->dma, hdmaen, true);
#endif
    PS_ADD(0, pt); pt = PS_T();
#if !N64_CLOSED_FRAME
    const bool same = n64_ppu_desc_line(g_ppu, line);
#endif
    PS_ADD(1, pt); pt = PS_T();
    const bool rdp_ok = n64_ppu_build_line(g_ppu, line, same);
#ifdef N64_PPUSTAGE_PROF
    if (!same) s_ps[5] += ps_count() - pt;   /* (the build's part on lines unlike the one above) */
#endif
    PS_ADD(2, pt); pt = PS_T();
    if (software_every_line || !rdp_ok) ppu_runLine(g_ppu, line);
#if N64_CLOSED_FRAME && !defined(N64_BAND_LINE_BY_LINE)
    /* The rest of the band in one call (the registers are the same). */
    if (!same && rdp_ok && cd->band[cb - 1].y1 > line) {
      const int n = n64_ppu_build_same_lines(g_ppu, line + 1, cd->band[cb - 1].y1);
      if (software_every_line)
        for (int l = line + 1; l <= line + n; l++) ppu_runLine(g_ppu, l);
#ifdef N64_PPUSTAGE_PROF
      s_ps_same += (uint32_t)n; s_ps_lines += (uint32_t)n;
#endif
      line += n;
    }
#endif
#if !N64_CLOSED_FRAME   /* (the closed frame: ppu_closedSpriteFlags, once a band) */
    else ppu_runLineState(g_ppu, line);
#endif
    PS_ADD(3, pt); pt = PS_T();
#if !N64_CLOSED_FRAME
    dma_doHdma(g_snes->dma);
#endif
    PS_ADD(4, pt);
#ifdef N64_PPUSTAGE_PROF
    s_ps_same += same; s_ps_lines++;
#endif
  }
#ifdef N64_PPUSTAGE_PROF
  if (++s_ps_frames == 60) {
    n64_platform_log("[ppustage] us a frame: replay %lu, description %lu, build %lu, line state %lu, HDMA %lu; lines like the one above %lu%% (the build on the others: %lu us, %lu lines a frame)\n",
                     PS_US(s_ps[0]), PS_US(s_ps[1]), PS_US(s_ps[2]), PS_US(s_ps[3]), PS_US(s_ps[4]), (unsigned long)(s_ps_same * 100 / (s_ps_lines ? s_ps_lines : 1)),
                     PS_US(s_ps[5]), (unsigned long)((s_ps_lines - s_ps_same) / 60));
    { extern uint32_t g_hdma_prof[4];
      n64_platform_log("[ppustage] HDMA a frame: %lu bytes in %lu channel-lines (%lu not written: as the last transfer), %lu table entries\n",
                       (unsigned long)(g_hdma_prof[0] / 60), (unsigned long)(g_hdma_prof[1] / 60),
                       (unsigned long)(g_hdma_prof[3] / 60), (unsigned long)(g_hdma_prof[2] / 60));
      memset(g_hdma_prof, 0, sizeof g_hdma_prof); }
    { extern uint32_t g_build_prof[6];
      n64_platform_log("[ppustage] lines built in full, us a frame: spans %lu, palettes %lu, layers %lu, sprite table %lu, sprite verdicts %lu, sprite rows %lu\n",
                       PS_US(g_build_prof[0]), PS_US(g_build_prof[1]), PS_US(g_build_prof[2]), PS_US(g_build_prof[3]),
                       PS_US(g_build_prof[4]), PS_US(g_build_prof[5]));
      memset(g_build_prof, 0, sizeof g_build_prof); }
    memset(s_ps, 0, sizeof s_ps); s_ps_frames = s_ps_same = s_ps_lines = 0;
  }
#endif
  n64_ppu_build_end(g_ppu);
#if !N64_CLOSED_FRAME
  n64_ppu_desc_end(g_ppu);
#endif
#if N64_CLOSED_FRAME
  g_ppu->renderVram = NULL;
  ppu_closedDrawEnd(g_ppu);
#else
  ppu_rasterRenderEnd(g_ppu);
#endif
}

#if defined(N64_PPUTEST_STATUS) || defined(N64_COMPOSE_RSPTIME)
static uint32_t s_ppt_bad, s_ppt_bad_frame, s_ppt_bad_px;
#endif
#if N64_RENDER
/* Finish a built frame (the RSP's background rows) and show it. */
#ifdef N64_PRESENT_PROF
static uint32_t s_pp_finish, s_pp_audio;
#endif
static void present_rdp_frame(uint32_t frame, const char *line) {
#ifdef N64_PRESENT_PROF
  const uint64_t pf = n64_platform_time_us();
  n64_ppu_build_finish();
  s_pp_finish += (uint32_t)(n64_platform_time_us() - pf);
#else
  n64_ppu_build_finish();
#endif
  const int diff = n64_ppu_draw_and_show(s_rdp_frame, line, N64_RENDER == 2);
#ifdef N64_WATCH_WRAM
  { /* -DN64_WATCH_WRAM=addr: log a WRAM byte whenever it changes (to tune a
     * scripted run: a game's mode or scene number). */
    static int s_last = -1;
    const int v = g_snes->ram[N64_WATCH_WRAM];
    if (v != s_last) {
      n64_platform_log("[watch] frame %lu: wram[%05x] = %02x\n", (unsigned long)frame, (unsigned)N64_WATCH_WRAM, v);
      s_last = v;
    }
  }
#endif
#ifdef N64PPU_WHY_LOG
  { /* Software-PPU lines per reason (bits of N64PPU_WHY_*), every 60 frames. */
    static uint32_t s_sw, s_rdp, s_why_or;
    s_sw += s_rdp_frame->software_lines; s_rdp += s_rdp_frame->rdp_lines;
    s_why_or |= s_rdp_frame->fallback_reasons;
    if (frame % 60 == 59) {
      /* (the registers as the frame ends, to tell the scenes apart) */
      n64_platform_log("[ppuwhy] 60 frames: rdp lines %lu, software lines %lu, reasons %03lx; "
                       "cgwsel %02x cgadsub %02x main %02x sub %02x mode %d\n",
                       (unsigned long)s_rdp, (unsigned long)s_sw, (unsigned long)s_why_or,
                       g_snes->ppu->cgwsel, g_snes->ppu->cgadsub, g_snes->ppu->screenEnabled[0],
                       g_snes->ppu->screenEnabled[1], g_snes->ppu->bgmode & 7);
      { extern uint32_t g_n64ppu_m7_rows;
        if (g_n64ppu_m7_rows) n64_platform_log("[ppuwhy] mode 7 rows built on the CPU: %lu; matrix now %d %d %d %d, m7sel %02x\n", (unsigned long)g_n64ppu_m7_rows,
                                               g_snes->ppu->m7matrix[0], g_snes->ppu->m7matrix[1], g_snes->ppu->m7matrix[2], g_snes->ppu->m7matrix[3], g_snes->ppu->m7sel);
        g_n64ppu_m7_rows = 0; }
      s_sw = s_rdp = s_why_or = 0;
    }
  }
#endif
  static uint32_t s_diff_frames;   /* frames that differed (RENDER=2) */
  if (diff > 0) s_diff_frames++;
#if defined(N64_PPUTEST_STATUS) || defined(N64_COMPOSE_RSPTIME)
  if (diff > 0) { s_ppt_bad++; s_ppt_bad_frame = frame; s_ppt_bad_px = (uint32_t)diff; }
#endif
#ifdef N64_RDP_LOG_ALL   /* (every frame: n64/tools/ppu_test.sh reads them by scene) */
  if (N64_RENDER == 2)
#else
  if (N64_RENDER == 2 && (frame < 8 || frame % 30 == 0 || diff > 0))
    if (frame < 600 || frame % 30 == 0 || s_diff_frames <= 20)
#endif
      n64_platform_log("[rdp] frame %lu: rdp %d sw %d black %d lines, why %02lx, diff %d px, composed %d\n",
                       (unsigned long)frame, s_rdp_frame->rdp_lines,
                       s_rdp_frame->software_lines, s_rdp_frame->black_lines,
                       (unsigned long)s_rdp_frame->fallback_reasons, diff, s_rdp_frame->compose_lines);
#ifdef N64_COMPOSE_PROF
  { extern uint32_t g_compose_prof[4];
    if (frame % 60 == 0 && g_compose_prof[3]) {
      const uint32_t n = g_compose_prof[3];
      n64_platform_log("[compose] %lu lines: top pixels %lu, pixel loop %lu, cache %lu ticks a line\n", (unsigned long)n,
                       (unsigned long)(g_compose_prof[0] / n), (unsigned long)(g_compose_prof[1] / n),
                       (unsigned long)(g_compose_prof[2] / n));
      g_compose_prof[0] = g_compose_prof[1] = g_compose_prof[2] = g_compose_prof[3] = 0;
    }
  }
#endif
#if N64PPU_SCENE
  { /* Scene sprites: lines drawn from strips / from planes, rectangles. */
    extern uint32_t g_scene_obj_lines, g_scene_obj_plane_lines, g_scene_obj_rects, g_scene_mode_passes[8];
    if (N64_RENDER == 2 && frame % 30 == 0) {
      extern uint32_t g_scene_sync_blocks, g_scene_tlut_recycles;
      n64_platform_log("[scene] BG passes: plain %lu, clipped %lu, subscreen %lu, subscreen clipped %lu; "
                       "VRAM blocks synced %lu; TLUT slot recycles so far %lu\n",
                       (unsigned long)g_scene_mode_passes[0], (unsigned long)g_scene_mode_passes[1],
                       (unsigned long)g_scene_mode_passes[2], (unsigned long)g_scene_mode_passes[3],
                       (unsigned long)g_scene_sync_blocks, (unsigned long)g_scene_tlut_recycles);
      g_scene_sync_blocks = 0;
      memset(g_scene_mode_passes, 0, sizeof g_scene_mode_passes);
    }
    if (N64_RENDER == 2 && frame % 30 == 0)
      n64_platform_log("[scene] obj lines: scene %lu, planes %lu, rects %lu (last 30 frames); "
                       "frames differing so far %lu\n",
                       (unsigned long)g_scene_obj_lines, (unsigned long)g_scene_obj_plane_lines,
                       (unsigned long)g_scene_obj_rects, (unsigned long)s_diff_frames);
    if (frame % 30 == 0) g_scene_obj_lines = g_scene_obj_plane_lines = g_scene_obj_rects = 0; }
#ifdef N64_SCENE_LOADSTAT
  if (frame % 60 == 0) {
    extern uint32_t g_ls_loads[2][8], g_ls_tiles[2], g_ls_cmds[2];
    for (int k = 0; k < 2; ++k) {
      n64_platform_log("[loadstat] frame %lu %s cmds %lu tiles %lu loads 1x1 %lu 32x1 %lu 16x2 %lu 8x4 %lu 4x8 %lu 2x16 %lu 8x1 %lu 4x1 %lu\n",
                       (unsigned long)frame, k ? "obj" : "bg", (unsigned long)g_ls_cmds[k], (unsigned long)g_ls_tiles[k],
                       (unsigned long)g_ls_loads[k][0], (unsigned long)g_ls_loads[k][1], (unsigned long)g_ls_loads[k][2],
                       (unsigned long)g_ls_loads[k][3], (unsigned long)g_ls_loads[k][4], (unsigned long)g_ls_loads[k][5],
                       (unsigned long)g_ls_loads[k][6], (unsigned long)g_ls_loads[k][7]);
      g_ls_tiles[k] = g_ls_cmds[k] = 0;
      for (int p = 0; p < 8; ++p) g_ls_loads[k][p] = 0;
    }
  }
#endif
#endif
}
#endif

/* N64_DSP_CLOCK (with -DSNESRECOMP_DSP_CYCLE_HOOK=n64_dsp_cycle_timed):
 * times each S-DSP sample twice with the CPU cycle counter, first as it
 * runs (cold cache), then again from a restored copy of its state (warm),
 * and shows both on the status line. State afterwards is as if dsp_cycle
 * ran once. */
#ifdef N64_DSP_CLOCK
#include <stddef.h>
#include "snes/dsp.h"
static uint32_t s_dsp_n, s_dsp_cold, s_dsp_warm, s_dsp_show_cold, s_dsp_show_warm;
static inline uint32_t cycle_count(void) {
  uint32_t c;
  __asm__ volatile("mfc0 %0, $9" : "=r"(c));
  return c * 2u;  /* COP0 Count runs at half the CPU clock */
}
void n64_dsp_cycle_timed(Dsp *d) {
  static uint8_t save[sizeof(Dsp)];
  const size_t off = offsetof(Dsp, ram);
  const size_t len = offsetof(Dsp, sampleBuffer) - offsetof(Dsp, ram);
  const uint16_t adr = d->echoBufferAdr + d->echoBufferIndex * 4;
  uint8_t echo[4];
  for (int i = 0; i < 4; ++i) echo[i] = d->apu_ram[(uint16_t)(adr + i)];
  memcpy(save, (uint8_t *)d + off, len);
  const uint32_t w = d->sampleWrite;
  uint32_t t0 = cycle_count(); dsp_cycle(d); uint32_t t1 = cycle_count();
  memcpy((uint8_t *)d + off, save, len);
  d->sampleWrite = w;
  for (int i = 0; i < 4; ++i) d->apu_ram[(uint16_t)(adr + i)] = echo[i];
  uint32_t t2 = cycle_count(); dsp_cycle(d); uint32_t t3 = cycle_count();
  s_dsp_n++; s_dsp_cold += t1 - t0; s_dsp_warm += t3 - t2;
  if (s_dsp_n == 4096) {
    s_dsp_show_cold = s_dsp_cold / s_dsp_n; s_dsp_show_warm = s_dsp_warm / s_dsp_n;
    n64_platform_log("[dsp] cycles per sample: cold %lu warm %lu\n",
                     (unsigned long)s_dsp_show_cold, (unsigned long)s_dsp_show_warm);
    s_dsp_n = s_dsp_cold = s_dsp_warm = 0;
  }
}
#endif

/* ---- Host contract (the hooks common_rtl.c calls) -------------------- */

struct SpcPlayer *g_spc_player;
bool g_new_ppu = true;
bool g_ws_active = false;
int g_ws_extra = 0;

void NORETURN Die(const char *error) {
  n64_platform_fatal(error ? error : "(null)");
}

/* Single-threaded host: the APU is only touched from the guest thread. */
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

void MkDir(const char *s) { (void)s; }
void ChangeWindowScale(int scale_step) { (void)scale_step; }

/* The N64 host presents from the PPU's own buffer (see present_frame), so
 * the desktop presentation path is unused. */
void RtlDrawPpuFrame(uint8 *pixel_buffer, size_t pitch, uint32 render_flags) {
  (void)pixel_buffer; (void)pitch; (void)render_flags;
}

/* Trace hooks: no-ops outside the trace build (same as host_contract.c in a
 * scaffolded desktop project). */
void debug_on_block_enter(uint32_t pc, uint32_t a, uint32_t x, uint32_t y) {
  (void)pc; (void)a; (void)x; (void)y;
}
void debug_on_wram_write_byte(uint32_t addr, uint8_t old_val, uint8_t new_val) {
  (void)addr; (void)old_val; (void)new_val;
}
void debug_on_wram_write_word(uint32_t addr, uint16_t old_val, uint16_t new_val) {
  (void)addr; (void)old_val; (void)new_val;
}

/* ---- Game glue: the framework's generic beam-aligned driver ---------- */

#if SNESRECOMP_HLE_DRAFT
/* The HLE draft (docs/n64/HLE_DRAFT.md): a frame of game logic, not a frame
 * of time. The engine's generic driver delivers NMI, runs the game until it
 * parks on its wait, and draws the field with HDMA by line. */
#include "generic_frame_driver.h"
static void n64_run_frame(void) { snes_generic_frame_driver_run_frame(); }
static void n64_draw_ppu_frame(void) { snes_generic_frame_driver_draw_ppu_frame(); }
static void n64_reset(void) { snes_generic_frame_driver_reset(); }
#else
static void n64_run_frame(void) { snes_beam_frame_driver_run_frame(); }
static void n64_draw_ppu_frame(void) { snes_beam_frame_driver_draw_ppu_frame(); }
static void n64_reset(void) { snes_beam_frame_driver_reset(); }
#endif

static const RtlGameInfo kN64GameInfo = {
    .title = "n64-interp",
    .initialize = NULL,
    .run_frame = &n64_run_frame,
    .draw_ppu_frame = &n64_draw_ppu_frame,
    .save_name_prefix = "save",
    .session_reset = &n64_reset,
    .hardware_reset = &n64_reset,
};

/* ---- Input ----------------------------------------------------------- */

/* ---- Video ----------------------------------------------------------- */

enum { kSnesW = 256, kSnesH = 224 };
static uint32_t *s_pixels;  /* PPU output, XRGB8888, kSnesW x kSnesH */

/* ---- Audio ----------------------------------------------------------- */

static void render_audio(int16_t *stereo, int frames) {
  RtlRenderAudio(stereo, frames, 2);
}

/* ---- Heap colour --------------------------------------------------------- */

/* The engine's large heap objects (PPU, APU, WRAM-side state, ...) come from
 * the top of the heap; small ones may fill earlier holes. Pad the heap top
 * to a fixed colour before SnesInit, so a change in what the host allocated
 * earlier (the RDP frame description, buffers) or in the program's size
 * cannot move them all to new cache conflicts. Measured 2026-11-09: a 3 KB
 * larger host allocation made the CPU stage 17% slower. The colour is modulo
 * 16 KB, the instruction cache's size and twice the data cache's: code-cache
 * modules are loaded from this heap too, and at modulo 8 KB a program 8 KB
 * larger put them all on other instruction-cache lines than the ones
 * icache_order.ld was trained against. N64_HEAP_COLOR -1 only logs the
 * colour the top has. */
#ifndef N64_HEAP_COLOR
#define N64_HEAP_COLOR 0x1998   /* SMW attract, trace sweep 2026-11-09 */
#endif
#if defined(__mips__)
#include <malloc.h>
#include <unistd.h>

#ifdef N64_STATE_AT_PC
/* Guest sync-point check: -DN64_STATE_AT_PC=0xBBAAAA. Each time the
 * interpreter is about to execute that PC, hash WRAM and the registers.
 * Unlike [state] (taken at host frame ends, where compiled code stops a
 * block later than interpreted code), this samples the guest at the same
 * point of its own program in every build, so two builds that run the same
 * guest computation print the same lines whatever is compiled. Pick a PC
 * the top-level loop passes once per game frame. */
void n64_state_at_pc(void) {
  static uint32_t s_hits;
  uint32_t h = 2166136261u;
  for (int i = 0; i < 0x20000; ++i) h = (h ^ g_snes->ram[i]) * 16777619u;
  n64_platform_log("[sync] %lu wram %08lx a %04x x %04x y %04x s %04x p %02x\n",
                   (unsigned long)s_hits++, (unsigned long)h, cpu_A(), cpu_X(), cpu_Y(), cpu_S(),
                   cpu_P());
#ifdef N64_SYNC_PAGES_FROM
  /* For hits in [N64_SYNC_PAGES_FROM, N64_SYNC_PAGES_TO]: a 16-bit hash of
   * every WRAM page, and pages 0 and 1 (direct page, stack) in full. */
  if (s_hits - 1 >= N64_SYNC_PAGES_FROM && s_hits - 1 <= N64_SYNC_PAGES_TO) {
    static const char hex[] = "0123456789abcdef";
    char line[64 * 4 + 1];
    for (int row = 0; row < 8; ++row) {
      for (int pg = 0; pg < 64; ++pg) {
        uint32_t ph = 2166136261u;
        const uint8_t *q = g_snes->ram + (row * 64 + pg) * 256;
        for (int i = 0; i < 256; ++i) ph = (ph ^ q[i]) * 16777619u;
        ph ^= ph >> 16;
        for (int k = 0; k < 4; ++k) line[pg * 4 + k] = hex[(ph >> (12 - 4 * k)) & 15];
      }
      line[64 * 4] = 0;
      n64_platform_log("[syncpages] %lu %d %s\n", (unsigned long)(s_hits - 1), row, line);
    }
    for (int row = 0; row < 16; ++row) {
      for (int i = 0; i < 32; ++i) {
        line[i * 2] = hex[g_snes->ram[row * 32 + i] >> 4];
        line[i * 2 + 1] = hex[g_snes->ram[row * 32 + i] & 15];
      }
      line[64] = 0;
      n64_platform_log("[syncram] %lu %04x %s\n", (unsigned long)(s_hits - 1), row * 32, line);
    }
  }
#endif
}
#endif
static void *volatile s_heap_pad;
/* Where the next block from the top of the heap starts: the top chunk is
 * the last mallinfo().keepcost bytes below the break, and a block's data
 * follows its 8-byte header. (A probe allocation would be served from any
 * large enough hole instead.) */
static uintptr_t heap_top(void) {
  const struct mallinfo mi = mallinfo();
  return (uintptr_t)sbrk(0) - (uintptr_t)mi.keepcost + 8;
}
enum { kHeapColours = 16384 };
static void heap_anchor(long color) {
  const uintptr_t top = heap_top();
  if (color >= 0) {
    uintptr_t d = ((uintptr_t)color - top) & (kHeapColours - 1);
    if (d && d < 32) d += kHeapColours;
    /* The pad must come from the top: a smaller free hole would serve a
     * small request. Grow it in 16 KB steps (same colour) until it does. */
    for (int k = 0; d && k < 32; ++k, d += kHeapColours) {
      void *p = malloc(d - 8);   /* chunk = request + header, 8-aligned */
      if ((uintptr_t)p == top) { s_heap_pad = p; break; }
      free(p);
    }
  }
  n64_platform_log("[heap] top colour %04lx -> %04lx (want %ld)\n", (unsigned long)(top & (kHeapColours - 1)),
                   (unsigned long)(heap_top() & (kHeapColours - 1)), color);
}
#endif

/* ---- ROM ------------------------------------------------------------- */

#ifndef N64_ROM_PATH
#define N64_ROM_PATH "rom:/game.sfc"
#endif

static uint8_t *load_rom(const char *path, int *size_out) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *data = malloc((size_t)size);
  if (data && fread(data, 1, (size_t)size, f) != (size_t)size) {
    free(data);
    data = NULL;
  }
  fclose(f);
  /* Strip a 512-byte copier header if present. */
  if (data && (size & 0x3ff) == 0x200) {
    memmove(data, data + 0x200, (size_t)size - 0x200);
    size -= 0x200;
  }
  *size_out = (int)size;
  return data;
}

/* ---- Main loop ------------------------------------------------------- */

/* The main loop runs on its own stack, placed so the stack's hot lines
 * fall in data-cache sets the rest of the runtime uses least. The VR4300
 * data cache is 8 KB and direct-mapped; libdragon's default stack top (the
 * end of RDRAM, 0 mod 8 KB) put the deepest hot frames on the same lines as
 * the PPU, sound and interpreter state. N64_STACK_COLOR is the stack top
 * modulo 8 KB, chosen from a data-cache miss profile (see the notes);
 * -1 keeps libdragon's stack. */
#ifndef N64_STACK_COLOR
#ifdef N64_RSPDSP
#define N64_STACK_COLOR 0x1820  /* trace sweep 2026-11-09 (with data_order.ld) */
#else
#define N64_STACK_COLOR 0x11e0
#endif
#endif
#ifdef N64_DCPROF
static volatile uint32_t s_dcprof_start = N64_DCPROF, s_dcprof_stop = N64_DCPROF + 60;
#else
static volatile uint32_t s_dcprof_start = 0xffffffffu, s_dcprof_stop = 0xffffffffu;
#endif
static int host_main(void);
/* Blue's stack top relative to the main stack's colour, in bytes (a multiple
 * of the 16-byte cache line). The interpreter's hot locals sit on Blue's
 * stack; see docs/n64 on the 2026-11-19 data-cache profile. */
#ifndef N64_BLUE_STACK_SHIFT
#define N64_BLUE_STACK_SHIFT 0
#endif
#if N64_STACK_COLOR >= 0 && defined(__mips__)
static uint8_t s_host_stack[256 * 1024] __attribute__((aligned(8192)));
#if SNESRECOMP_BLUE_THREAD
/* The guest runs on its own stack (blue_thread.h); its frames are the hot
 * ones, so it gets the placement the main stack was tuned for. */
static uint8_t s_blue_stack[256 * 1024] __attribute__((aligned(8192)));
#endif
#endif
int main(void) {
#if N64_STACK_COLOR >= 0 && defined(__mips__)
  /* host_main never returns. Leave a small argument area above sp. */
  uintptr_t top = (uintptr_t)s_host_stack + sizeof s_host_stack - 8192 + (N64_STACK_COLOR & 8191);
  __asm__ volatile("move $sp, %0\n\tjal %1\n\tnop" :: "r"(top - 64), "i"(host_main) : "memory");
  __builtin_unreachable();
#else
  return host_main();
#endif
}

/* Code cache (N64_CODE_CACHE=1, n64/Makefile CODECACHE=1): compiled routine
 * bodies are modules rom:/cc/<name>.dso, loaded on first call and unloaded
 * to stay within N64_CODE_CACHE_BYTES (runner/src/recomp_cache.h). */
#if N64_CODE_CACHE
#include "recomp_cache.h"
static uint64_t s_cc_load_us, s_cc_load_max_us;   /* time spent loading modules */
static void code_cache_load(RecompRoutine *rt) {
  const uint64_t t0 = n64_platform_time_us();
  void *base = NULL;
  /* No memory for it: other routines go, least recently used first, and
   * the cache's capacity becomes what fits (recomp_cache_make_room). The
   * budget is a guess made at build time; the translators' buffers and the
   * renderer's caches come out of the same RAM. */
  while (!(rt->fn = (RecompFn)n64_platform_codepack_load(rt->id, &base)))
    if (!recomp_cache_make_room(rt)) Die("Code cache: out of memory loading a routine.");
  rt->host = base;
  const uint64_t dt = n64_platform_time_us() - t0;
  s_cc_load_us += dt;
  if (dt > s_cc_load_max_us) s_cc_load_max_us = dt;
}
static void code_cache_unload(RecompRoutine *rt) {
  n64_platform_codepack_free(rt->host);
  rt->host = NULL;
}
/* Background loading (N64_CODE_CACHE_ASYNC, make CODECACHE_ASYNC=1,
 * experimental): a call to an absent routine starts its DMA and runs the
 * routine in the interpreter this time (recomp_cache_interp_fallback), so no
 * frame waits for the cartridge. */
#ifndef N64_CODE_CACHE_ASYNC
#define N64_CODE_CACHE_ASYNC 0
#endif
#if N64_CODE_CACHE_ASYNC
#define S_CC_BEGIN_US s_cc_begin_us
static uint64_t s_cc_begin_us, s_cc_begin_last_us;
static int code_cache_begin(RecompRoutine *rt) {
  if (g_recomp_fallback[rt->id].pc24 == 0xFFFFFFFFu) {   /* must load first */
    code_cache_load(rt);
    return 0;
  }
  const uint64_t t0 = n64_platform_time_us();
  void *base = NULL;
  while (!n64_platform_codepack_begin(rt->id, &base))
    if (!recomp_cache_make_room(rt)) Die("Code cache: out of memory loading a routine.");
  rt->host = base;
  s_cc_begin_last_us = n64_platform_time_us() - t0;
  s_cc_begin_us += s_cc_begin_last_us;
  return 1;
}
static int code_cache_finish(RecompRoutine *rt, int wait) {
  if (rt->fn) return 1;                 /* loaded synchronously in begin */
  const uint64_t t0 = n64_platform_time_us();
  void *entry = n64_platform_codepack_finish(wait);
  const uint64_t dt = n64_platform_time_us() - t0;
  s_cc_load_us += dt;
  if (!entry) return 0;
  if (dt + s_cc_begin_last_us > s_cc_load_max_us) s_cc_load_max_us = dt + s_cc_begin_last_us;
  rt->fn = (RecompFn)entry;
  return 1;
}
#else
#define S_CC_BEGIN_US 0
#endif
static void code_cache_size(uint32_t id, uint32_t bytes) {
  if (id < g_recomp_routine_count) g_recomp_routines[id]->size = bytes;
}
static void code_cache_init(void) {
  for (uint32_t i = 0; i < g_recomp_routine_count; i++) g_recomp_routines[i]->id = i;
  const int n = n64_platform_codepack_open("rom:/cc.pack", code_cache_size);
  if (n != (int)g_recomp_routine_count)
    Die("Code cache: rom:/cc.pack is missing or does not match this build.");
  recomp_cache_set_loader(code_cache_load, code_cache_unload);
#if N64_CODE_CACHE_ASYNC
  recomp_cache_set_async(code_cache_begin, code_cache_finish, recomp_cache_interp_fallback);
#endif
  recomp_cache_set_capacity(N64_CODE_CACHE_BYTES);
  n64_platform_log("[n64] code cache: %u routines, %u KB budget\n",
                   g_recomp_routine_count, (unsigned)(N64_CODE_CACHE_BYTES / 1024));
}
#endif

/* ROM paging (N64_ROM_PAGING=1): N64_ROM_PAGE_SLOTS slots of 8 KB. */
#ifndef N64_ROM_PAGING
#define N64_ROM_PAGING 0
#endif
#ifndef N64_ROM_PAGE_SLOTS
#define N64_ROM_PAGE_SLOTS 24
#endif
static uint8_t *s_rom_window;
#if N64_ROM_PAGING
static uint8_t *rom_window_provider(const uint8_t *data, int length) {
  (void)length;
  return data == s_rom_window ? s_rom_window : NULL;
}
#endif

#ifdef N64_PHASE0
static char s_p0_line[40];   /* Red sizing summary for the status line */
#endif

static int host_main(void) {
#if SNESRECOMP_BLUE_THREAD
  run_flags_reset();   /* before any interrupt can set a flag */
#endif
#if N64_STACK_COLOR >= 0 && defined(__mips__) && SNESRECOMP_BLUE_THREAD
  blue_set_stack(s_blue_stack, s_blue_stack + sizeof s_blue_stack - 8192 +
                                           ((N64_STACK_COLOR + N64_BLUE_STACK_SHIFT) & 8191) - 64);
#endif
  n64_platform_init();
  if (!n64_platform_has_expansion_pak())
    Die("This build needs the Expansion Pak (8 MB).");
#ifdef N64_SPC_DBT_TEST
  { extern void spc_dbt_test(void); spc_dbt_test(); }   /* (does not return) */
#endif

  int rom_size = 0;
  uint8_t *rom = NULL;
#if N64_ROM_PAGING
  /* ROM paging: the cartridge reads its ROM through a window that pages
   * from the cartridge on demand (n64_platform_rom_window), so no copy of
   * the ROM is kept in RAM. */
  rom = s_rom_window = n64_platform_rom_window(N64_ROM_PATH, &rom_size, N64_ROM_PAGE_SLOTS);
  if (rom) {
    cart_set_rom_provider(rom_window_provider);
    n64_platform_log("[n64] ROM paged: %d bytes, %d slots of %d KB\n", rom_size,
                     N64_ROM_PAGE_SLOTS, N64_ROM_PAGE_BYTES / 1024);
  }
#endif
  if (!rom) {
    rom = load_rom(N64_ROM_PATH, &rom_size);
    if (!rom) Die("Could not read rom:/game.sfc. Rebuild with ROM=path/to/game.sfc.");
    n64_platform_log("[n64] ROM loaded: %d bytes\n", rom_size);
  }

  s_pixels = calloc(kSnesW * kSnesH, sizeof(uint32_t));
  if (!s_pixels) Die("Out of memory for the PPU frame buffer.");
#if N64_RENDER
  s_rdp_frame = n64_ppu_build_frame_alloc();
  if (!s_rdp_frame) Die("Out of memory for the RDP frame planes.");
#endif

#if N64_CODE_CACHE
  code_cache_init();
#endif
  RtlSetAudioOutputRate(n64_platform_audio_init(32000));
  RtlRegisterGame(&kN64GameInfo);
#if defined(__mips__)
  /* Place the engine's heap objects at a fixed data-cache colour, so what
   * the host allocated before (frame description, buffers) cannot move
   * them. Measured 2026-11-09: a 3 KB larger host allocation made the CPU
   * stage 17% slower through new cache conflicts between them. */
  heap_anchor(N64_HEAP_COLOR);
#endif
  if (!SnesInit(rom, rom_size)) Die("SnesInit failed: unsupported or damaged ROM.");
  if (rom != s_rom_window) free(rom);  /* else the cartridge reads the window */
  n64_platform_log("[heap] snes %p ppu %p apu %p cart rom %p\n", (void *)g_snes, (void *)g_ppu,
                   (void *)g_snes->apu, (void *)g_snes->cart->rom);
  /* The RAM left above the heap's break once the machine is set up. What is
   * allocated later (and the stack) comes out of it; with none left a
   * malloc fails and the program stops without a word -- how a 768 KB JIT
   * buffer with a 32,768-entry table "hung before the first frame" in the
   * Super Mario World seed build: 484 KB left at this point, where about
   * 540 KB more is allocated by frame 300 (Joe & Mac 2: 1,940 KB here,
   * 1,400 at frame 300). Said at every start, and loudly when it is short. */
  { const unsigned long left = (unsigned long)((0x80000000u + (*(volatile uint32_t *)0x80000318) - (uintptr_t)sbrk(0)) / 1024);
    n64_platform_log("[mem] %lu KB of RAM left above the heap at start\n", left);
    if (left < 640) n64_platform_log("[mem] WARNING: under 640 KB left; about 540 KB more is allocated in the first frames, so this may stop without a word (a smaller JITKB, or less compiled code)\n"); }
  /* All OAM changes here go through the PPU ports or a save-state load. */
  ppu_set_oam_write_tracking(g_ppu);
#if N64_SAVE
  { extern void n64_save_init(void); n64_save_init(); }
#endif
  n64_platform_log("[n64] SNES initialized, entering main loop\n");

  uint32_t frame = 0;
  uint64_t acc_run = 0, acc_draw = 0, acc_present = 0;
#if N64_PIPELINE
  /* The frame built last iteration is drawn after this iteration's
   * emulation, so the RSP expands its backgrounds while the CPU runs. */
  bool pending = false;
  uint32_t pending_frame = 0;
  char pending_line[64] = "";
#endif
  for (;;) {
    uint32_t inputs = n64_platform_read_pad();
#if N64_SAVE
    { extern void n64_save_frame(void); n64_save_frame(); }
#endif

    uint64_t t0 = n64_platform_time_us();
    n64_platform_set_phase(N64_PHASE_CPU);
#ifdef N64_HANG_PROBE
    { extern volatile uint32_t g_hang_where, g_hang_frame; g_hang_frame = frame; g_hang_where = 0x01; }
#define HOST_WHERE(v) do { extern volatile uint32_t g_hang_where; g_hang_where = (v); } while (0)
#else
#define HOST_WHERE(v) ((void)0)
#endif
#if N64_RENDER
    n64_ppu_build_release_vram();   /* the RSP has its VRAM snapshot */
#endif
#if N64_CODE_CACHE
    recomp_cache_poll();   /* background code-cache load (nothing to do without one) */
#endif
#ifdef N64_APU_PORTSTAT
    { extern uint64_t g_master_cycles; extern uint32_t g_frame_clk[3];
      const uint64_t m0 = g_master_cycles, a0 = g_snes->apu->portClock;
      RtlRunFrame(inputs);
      g_frame_clk[0] += (uint32_t)(g_master_cycles - m0); g_frame_clk[1] += (uint32_t)(g_snes->apu->portClock - a0);
      g_frame_clk[2] += (uint32_t)(g_snes->vPos); }
#else
    RtlRunFrame(inputs);
#endif
    HOST_WHERE(0x02);
    uint64_t t1 = n64_platform_time_us();
    n64_platform_set_phase(N64_PHASE_PRESENT);
#if N64_PIPELINE
    if (pending) present_rdp_frame(pending_frame, pending_line);
#endif
    uint64_t t1p = n64_platform_time_us();
    HOST_WHERE(0x03);
    n64_platform_set_phase(N64_PHASE_PPU);
    PpuBeginDrawing(g_ppu, (uint8_t *)s_pixels, kSnesW * 4, kPpuRenderFlags_NewRenderer);
#if N64_RENDER
    n64_ppu_present_sync();   /* the last frame's commands read what this builds */
#if N64_CLOSED_FRAME && !defined(N64_CLOSED_DEFER)
    { const uint64_t c0 = n64_platform_time_us();
      close_frame();
      g_close_us += (uint32_t)(n64_platform_time_us() - c0); }
#endif
    draw_frame_rdp(N64_RENDER == 2);
#ifdef N64_PICTURE_HASH   /* (RENDER=2: the software PPU's picture of each frame, to compare builds) */
    { uint32_t h = 2166136261u;
      for (int i = 0; i < kSnesW * kSnesH; ++i) h = (h ^ (s_pixels[i] & 0xffffffu)) * 16777619u;
#ifdef N64_CLOSED_DEFER
      if (frame) n64_platform_log("[pic] %lu %08lx\n", (unsigned long)frame - 1, (unsigned long)h);
#else
      n64_platform_log("[pic] %lu %08lx\n", (unsigned long)frame, (unsigned long)h);
#endif
    }
#endif
#else
    n64_draw_ppu_frame();
#endif
    uint64_t t2 = n64_platform_time_us();
    HOST_WHERE(0x04);
    n64_platform_set_phase(N64_PHASE_PRESENT);

    char line[64];
    snprintf(line, sizeof line, "f%lu cpu %lums ppu %lums",
             (unsigned long)frame, (unsigned long)((t1 - t0) / 1000),
             (unsigned long)((t2 - t1p) / 1000));
#ifdef N64_PHASE0
    /* Red sizing on screen (the debug log needs a USB link on hardware):
     * q queue words, w CPU queue-buffer wait (us), i RSP idle %, p APU
     * port writes / most between SPC runs, per frame over the last 60. */
    if (s_p0_line[0]) snprintf(line, sizeof line, "%s f%lu", s_p0_line, (unsigned long)frame);
#endif
#ifdef N64_DSP_CLOCK
    snprintf(line, sizeof line, "f%lu cpu %lu ppu %lu dsp %lu/%lu",
             (unsigned long)frame, (unsigned long)((t1 - t0) / 1000),
             (unsigned long)((t2 - t1p) / 1000), (unsigned long)s_dsp_show_cold,
             (unsigned long)s_dsp_show_warm);
#endif
#ifdef N64_PPUTEST_STATUS
    /* The PPU test ROM on hardware (no debug log there): this frame's RDP,
     * composed and software lines, and with RENDER=2 the frames that have
     * differed so far and the last differing frame's number and pixels. */
    snprintf(line, sizeof line, "f%lu r%d c%d s%d bad%lu f%lu p%lu",
             (unsigned long)frame, s_rdp_frame->rdp_lines - s_rdp_frame->compose_lines,
             s_rdp_frame->compose_lines, s_rdp_frame->software_lines,
             (unsigned long)s_ppt_bad, (unsigned long)s_ppt_bad_frame, (unsigned long)s_ppt_bad_px);
#endif
#ifdef N64_COMPOSE_RSPTIME
    /* The PPU test ROM on hardware: software lines of this frame, frames
     * that have differed (RENDER=2), and a composed line's time in us on
     * the RSP and on the CPU, last/slowest band (n64_ppu_draw.c). */
    { extern uint32_t g_compose_us[2][2];
      snprintf(line, sizeof line, "f%lu s%d bad%lu R%lu/%lu C%lu/%lu",
               (unsigned long)frame, s_rdp_frame->software_lines, (unsigned long)s_ppt_bad,
               (unsigned long)g_compose_us[0][0], (unsigned long)g_compose_us[0][1],
               (unsigned long)g_compose_us[1][0], (unsigned long)g_compose_us[1][1]); }
#endif
#if N64_PIPELINE
    pending = true;
    pending_frame = frame;
    memcpy(pending_line, line, sizeof line);
#elif N64_RENDER
    present_rdp_frame(frame, line);
#else
    n64_platform_present(s_pixels, kSnesW, kSnesH, line);
#endif
#if N64_CLOSED_FRAME && defined(N64_CLOSED_DEFER)
    /* The check of the hand-over: this frame is closed here and drawn only
     * after the game has run its next frame (above, an iteration on). Equal
     * pictures then mean drawing reads nothing the game can change. Not a
     * way to run: the RSP is waited for, so nothing overlaps. */
    { extern void rspq_wait(void); rspq_wait(); }
    close_frame();
#endif
#ifdef N64_PRESENT_PROF
    { const uint64_t pa = n64_platform_time_us();
      n64_platform_audio_pump(render_audio);
      s_pp_audio += (uint32_t)(n64_platform_time_us() - pa); }
    if (frame % 60 == 59) {
      extern uint32_t g_present_prof[5];
      n64_platform_log("[present] per frame (us): RSP BG merge %lu, display_get %lu, RDP commands %lu, "
                       "status line %lu, RDP wait %lu, display_show %lu, audio pump %lu\n",
                       (unsigned long)(s_pp_finish / 60), (unsigned long)(g_present_prof[0] / 60 / 47),
                       (unsigned long)(g_present_prof[1] / 60 / 47), (unsigned long)(g_present_prof[2] / 60 / 47),
                       (unsigned long)(g_present_prof[3] / 60 / 47), (unsigned long)(g_present_prof[4] / 60 / 47),
                       (unsigned long)(s_pp_audio / 60));
      { extern uint32_t g_present_split[5], g_present_rspw[4];
        n64_platform_log("[present] RDP commands split (us): scene BG %lu, scene OBJ %lu, planes %lu, "
                         "detach wait %lu, RSP queue-buffer waits %lu; RSP drained: before %lu, BG %lu, "
                         "OBJ %lu, planes/rest %lu\n",
                         (unsigned long)(g_present_split[0] / 60 / 47), (unsigned long)(g_present_split[1] / 60 / 47),
                         (unsigned long)(g_present_split[2] / 60 / 47), (unsigned long)(g_present_split[3] / 60 / 47),
                         (unsigned long)(g_present_split[4] / 60 / 47), (unsigned long)(g_present_rspw[0] / 60 / 47),
                         (unsigned long)(g_present_rspw[1] / 60 / 47), (unsigned long)(g_present_rspw[2] / 60 / 47),
                         (unsigned long)(g_present_rspw[3] / 60 / 47));
        memset(g_present_split, 0, sizeof(uint32_t) * 5);
        memset(g_present_rspw, 0, sizeof(uint32_t) * 4); }
#if N64PPU_SCENE
      { extern uint32_t g_scene_ticks, g_scene_tlut_ticks, g_scene_sync_ticks, g_scene_passes;
#if N64PPU_SCENE_RSP
        extern uint32_t n64_scene_rsp_room_waits(void);
        n64_platform_log("[scene] scene commands retried for RDP room: %lu (total)\n",
                         (unsigned long)n64_scene_rsp_room_waits());
#endif
        n64_platform_log("[scene] per frame (us): passes %lu, scene_draw_bg %lu (TLUTs %lu), cache sync %lu\n",
                         (unsigned long)(g_scene_passes / 60), (unsigned long)(g_scene_ticks / 60 / 47),
                         (unsigned long)(g_scene_tlut_ticks / 60 / 47), (unsigned long)(g_scene_sync_ticks / 60 / 47));
        g_scene_ticks = g_scene_tlut_ticks = g_scene_sync_ticks = g_scene_passes = 0; }
#endif
      { /* On screen too (hardware has no log without USB), tenths of a ms:
         * c commands, b BG wait, a audio, p RDP pipe busy, t TMEM busy. */
        extern uint32_t g_present_rdp[3];
        extern char g_present_line[48];
        n64_platform_log("[present] RDP per frame (us): pipe busy %lu, TMEM busy %lu, command buffer busy %lu\n",
                         (unsigned long)(g_present_rdp[0] / 60 / 62), (unsigned long)(g_present_rdp[1] / 60 / 62),
                         (unsigned long)(g_present_rdp[2] / 60 / 62));
        int o = snprintf(g_present_line, 48, "c%lu b%lu a%lu p%lu t%lu",
                 (unsigned long)(g_present_prof[1] / 60 / 4700), (unsigned long)(s_pp_finish / 60 / 100),
                 (unsigned long)(s_pp_audio / 60 / 100), (unsigned long)(g_present_rdp[0] / 60 / 6250),
                 (unsigned long)(g_present_rdp[1] / 60 / 6250));
#ifdef N64_COMPOSE_CHECK
        { /* the RSP's composed rows against the CPU's, on hardware: rows
           * checked, rows differing, and the last differing row's first
           * pixel (x, RSP, CPU) */
          extern uint32_t g_cmpcheck[5];
          o = snprintf(g_present_line, 48, "K%lu bad%lu x%lu %04lx/%04lx", (unsigned long)g_cmpcheck[0],
                       (unsigned long)g_cmpcheck[1], (unsigned long)g_cmpcheck[2], (unsigned long)g_cmpcheck[3],
                       (unsigned long)g_cmpcheck[4]); }
#endif
#ifdef N64_COMPOSE_POSTCHECK
        { /* (n64_ppu_draw.c) bad frames/frames, first row+rows, x, RSP/CPU pixel, changes of row 40 */
          extern uint32_t g_cmppost[8];
          o = snprintf(g_present_line, 48, "P%lu/%lu r%lu+%lu x%lu %04lx/%04lx s%lu", (unsigned long)g_cmppost[1],
                       (unsigned long)g_cmppost[0], (unsigned long)g_cmppost[2], (unsigned long)g_cmppost[3],
                       (unsigned long)g_cmppost[4], (unsigned long)g_cmppost[5], (unsigned long)g_cmppost[6],
                       (unsigned long)g_cmppost[7]); }
#endif
#if N64PPU_DESC
        { /* the frame description (step 1): bands in the last frame */
          extern const struct N64PpuDesc *n64_ppu_desc(void);
          extern int n64_ppu_desc_bands(void);
          o += snprintf(g_present_line + o, 48 - o, " n%d", n64_ppu_desc_bands()); }
#endif
        { /* ring words rewritten after a failed read-back (rspq_ring_write) */
          /* r lost, D of them with an RSP DMA busy, S SP_STATUS before/after the
           * last one, B% of all stores made with a DMA busy (the baseline) */
          extern uint32_t rspq_ring_readback_bad, rspq_ring_lost_dma, rspq_ring_lost_status[2];
          extern uint32_t rspq_ring_stores, rspq_ring_stores_dma;
          #if N64PPU_SCENE_RSP
          { extern uint32_t n64_scene_rsp_room_waits(void);
            /* r lost DMEM stores, q scene commands retried for RDP room */
            snprintf(g_present_line + o, 48 - o, " r%lu q%lu", (unsigned long)rspq_ring_readback_bad,
                     (unsigned long)n64_scene_rsp_room_waits()); }
#else
          snprintf(g_present_line + o, 48 - o, " r%lu D%lu S%lx/%lx B%lu", (unsigned long)rspq_ring_readback_bad,
                   (unsigned long)rspq_ring_lost_dma, (unsigned long)(rspq_ring_lost_status[0] & 0x1f),
                   (unsigned long)(rspq_ring_lost_status[1] & 0x1f),
                   (unsigned long)(rspq_ring_stores ? (uint64_t)rspq_ring_stores_dma * 100 / rspq_ring_stores : 0));
#endif
        }
        for (int i = 0; i < 3; i++) g_present_rdp[i] = 0;
      }
      s_pp_finish = s_pp_audio = 0;
      for (int i = 0; i < 5; i++) g_present_prof[i] = 0;
    }
#else
    n64_platform_audio_pump(render_audio);
#endif
    uint64_t t3 = n64_platform_time_us() + (t1p - t1);   /* present: both parts */

#ifdef N64_TIME_CATS
    { /* Exclusive time by category over the frame (time_cats.h), in us. */
      extern uint64_t g_tcat_acc[];
      static uint64_t s_tc_sum[TCAT_N];
      static uint32_t s_tc_it, s_tc_op;
      static uint32_t s_tc_frames;
      (void)tcat_enter(TCAT_OTHER);
      for (int k = 0; k < TCAT_N; k++) { s_tc_sum[k] += g_tcat_acc[k]; g_tcat_acc[k] = 0; }
      s_tc_it += g_tcat_iters; s_tc_op += g_tcat_ops; g_tcat_iters = g_tcat_ops = 0;
      { extern unsigned long long g_interp_bridge_bounces; static unsigned long long s_b0;
        if (frame >= 360 && s_tc_frames == 59)
          n64_platform_log("[tcat] bounces into compiled bodies: %lu per frame\n",
                           (unsigned long)((g_interp_bridge_bounces - s_b0) / 60));
#if defined(SNESRECOMP_JIT816) && SNESRECOMP_JIT816
          if (frame >= 360 && s_tc_frames == 59) { extern uint32_t g_jit816_stats[8], g_jit816_nested;
            { extern uint32_t g_jit816_cls_n[26], g_jit816_cls_w[26];
              char b[400]; int o = 0;
              for (int k = 0; k < 26; k++)
                if (g_jit816_cls_n[k]) o += snprintf(b + o, sizeof b - (size_t)o, " %d:%lu/%lu", k, (unsigned long)g_jit816_cls_n[k], (unsigned long)g_jit816_cls_w[k]);
              n64_platform_log("[jit816-census] kind:instructions/words%s\n", b);
              { extern uint32_t g_jit816_dense[2];
                n64_platform_log("[jit816-dense] instructions %lu, words %lu\n", (unsigned long)g_jit816_dense[0], (unsigned long)g_jit816_dense[1]);
                { extern uint32_t g_jit816_dense_kind[7];
                  n64_platform_log("[jit816-dense] pointers read dense: %lu\n", (unsigned long)g_jit816_dense_kind[6]);
                  n64_platform_log("[jit816-dense] by kind: fixed address %lu, its read-modify-write %lu, indexed %lu, indexed read-modify-write %lu, push %lu, pull %lu\n",
                                   (unsigned long)g_jit816_dense_kind[0], (unsigned long)g_jit816_dense_kind[1], (unsigned long)g_jit816_dense_kind[2],
                                   (unsigned long)g_jit816_dense_kind[3], (unsigned long)g_jit816_dense_kind[4], (unsigned long)g_jit816_dense_kind[5]); }
                { extern uint32_t g_jit816_deadflags[4];
                  n64_platform_log("[jit816-dead] flag writes left out, blocks made: N/Z %lu, C %lu, V %lu; of %lu register and immediate instructions that write one\n",
                                   (unsigned long)g_jit816_deadflags[0], (unsigned long)g_jit816_deadflags[1], (unsigned long)g_jit816_deadflags[2], (unsigned long)g_jit816_deadflags[3]); }
                { extern uint32_t g_jit816_bothctx; n64_platform_log("[jit816-bothctx] blocks good for both contexts, made once: %lu\n", (unsigned long)g_jit816_bothctx); } } }
            { extern uint32_t g_jit816_words[6];
              n64_platform_log("[jit816-words] work %lu, step end %lu, exit stubs %lu, branches %lu, transfers %lu, tails %lu (all translations so far)\n",
                               (unsigned long)g_jit816_words[0], (unsigned long)g_jit816_words[1], (unsigned long)g_jit816_words[2],
                               (unsigned long)g_jit816_words[3], (unsigned long)g_jit816_words[4], (unsigned long)g_jit816_words[5]); }
            n64_platform_log("[jit816] blocks %lu (%lu instructions), runs %lu, instructions run %lu, flushes %lu, refused %lu\n",
                             (unsigned long)g_jit816_stats[0], (unsigned long)g_jit816_stats[1],
                             (unsigned long)g_jit816_stats[2], (unsigned long)g_jit816_stats[3],
                             (unsigned long)g_jit816_stats[4], (unsigned long)g_jit816_stats[5]);
            { extern void jit816_fpr_census(uint32_t from[32], uint32_t to[32], uint32_t *words, uint32_t *insns);
              static const char *const nm[32] = { [17] = "A", [18] = "X", [19] = "Y", [20] = "S", [21] = "D", [22] = "DB", [23] = "PB",
                                                  [24] = "P", [26] = "clock", [27] = "coprocessor clock", [28] = "NZ", [29] = "C", [30] = "V" };
              uint32_t from[32], to[32], words, insns; char b[400]; int o = 0;
              jit816_fpr_census(from, to, &words, &insns);
              for (int k = 0; k < 32; k++)
                if (from[k] | to[k]) o += snprintf(b + o, sizeof b - (size_t)o, " %s %lu/%lu", nm[k] ? nm[k] : "?", (unsigned long)from[k], (unsigned long)to[k]);
              n64_platform_log("[jit816-fpr] blocks in the buffer: %lu instructions, %lu words; moves from/to FPU registers:%s\n",
                               (unsigned long)insns, (unsigned long)words, b); }
            { extern uint32_t g_jit816_iokeep[2];
              n64_platform_log("[jit816-io] register accesses from a block since the last report: event times kept %lu, dropped %lu\n",
                               (unsigned long)g_jit816_iokeep[0], (unsigned long)g_jit816_iokeep[1]);
              g_jit816_iokeep[0] = g_jit816_iokeep[1] = 0; }
            { extern uint32_t g_jit816_chained;
              n64_platform_log("[jit816-chain] blocks entered from a block since the last report: %lu\n", (unsigned long)g_jit816_chained);
              { extern uint32_t g_jit816_nochain[7];
                n64_platform_log("[jit816-chain] not chained: the event %lu, not forward %lu, time due %lu, the cap %lu, no entry in the table %lu, the page %lu, decimal %lu\n",
                                 (unsigned long)g_jit816_nochain[0], (unsigned long)g_jit816_nochain[1], (unsigned long)g_jit816_nochain[2], (unsigned long)g_jit816_nochain[3],
                                 (unsigned long)g_jit816_nochain[4], (unsigned long)g_jit816_nochain[5], (unsigned long)g_jit816_nochain[6]);
                memset(g_jit816_nochain, 0, sizeof g_jit816_nochain); }
              g_jit816_chained = 0; }
            { extern uint32_t g_jit816_make[2];
              n64_platform_log("[jit816-make] since the last report: %lu blocks made or refused, %lu us in all, %lu us each\n",
                               (unsigned long)g_jit816_make[1], (unsigned long)((uint64_t)g_jit816_make[0] * 64 / 3000),
                               (unsigned long)(g_jit816_make[1] ? (uint64_t)g_jit816_make[0] * 64 / 3000 / g_jit816_make[1] : 0));
              { extern uint32_t g_jit816_make_part[4];
                n64_platform_log("[jit816-make] of it, us: translating %lu, finding room %lu, copy and entries %lu, cache writes %lu\n",
                                 (unsigned long)((uint64_t)g_jit816_make_part[0] * 64 / 3000), (unsigned long)((uint64_t)g_jit816_make_part[1] * 64 / 3000),
                                 (unsigned long)((uint64_t)g_jit816_make_part[2] * 64 / 3000), (unsigned long)((uint64_t)g_jit816_make_part[3] * 64 / 3000));
                g_jit816_make_part[0] = g_jit816_make_part[1] = g_jit816_make_part[2] = g_jit816_make_part[3] = 0; }
              { extern uint32_t g_jit816_room_max;
                n64_platform_log("[jit816-make] longest single search for room since the last report: %lu us\n", (unsigned long)((uint64_t)g_jit816_room_max * 64 / 3000));
                g_jit816_room_max = 0; }
              g_jit816_make[0] = g_jit816_make[1] = 0; }
            { extern uint32_t g_jit816_bt[4];
              n64_platform_log("[jit816-bt] entries from C turned away since the last report: no event known %lu, the event due %lu, within the bound %lu (bound 0: %lu)\n",
                               (unsigned long)g_jit816_bt[0], (unsigned long)g_jit816_bt[1], (unsigned long)g_jit816_bt[2], (unsigned long)g_jit816_bt[3]);
              g_jit816_bt[0] = g_jit816_bt[1] = g_jit816_bt[2] = g_jit816_bt[3] = 0; }
            { extern uint32_t g_jit816_ring[4];
              n64_platform_log("[jit816-ring] wraps %lu, blocks evicted %lu, stepped over %lu, found full %lu (in all)\n", (unsigned long)g_jit816_ring[0],
                               (unsigned long)g_jit816_ring[1], (unsigned long)g_jit816_ring[2], (unsigned long)g_jit816_ring[3]); }
            n64_platform_log("[jit816-buffer] collections: blocks dropped %lu, kept %lu (in all); asked for while one ran %lu\n",
                             (unsigned long)g_jit816_stats[6], (unsigned long)g_jit816_stats[7], (unsigned long)g_jit816_nested);
#ifdef N64_JIT_EXITS
            { extern uint32_t g_jit816_exit[3], g_jit816_exit_op[256];
              n64_platform_log("[jit816-exit] event %lu, branch out %lu, block end %lu\n", (unsigned long)g_jit816_exit[0],
                               (unsigned long)g_jit816_exit[1], (unsigned long)g_jit816_exit[2]);
              for (int t = 0; t < 10; t++) {
                int best = 0;
                for (int o = 1; o < 256; o++) if (g_jit816_exit_op[o] > g_jit816_exit_op[best]) best = o;
                if (!g_jit816_exit_op[best]) break;
                n64_platform_log("[jit816-exit-op] %02x %lu\n", best, (unsigned long)g_jit816_exit_op[best]);
                g_jit816_exit_op[best] = 0;
              }
              g_jit816_exit[0] = g_jit816_exit[1] = g_jit816_exit[2] = 0;
              { extern uint32_t g_big_count[2];
                n64_platform_log("[big-loop] entries %lu, iterations %lu\n", (unsigned long)g_big_count[0], (unsigned long)g_big_count[1]);
                g_big_count[0] = g_big_count[1] = 0; }
              { extern uint32_t g_jit816_why0[8];
                n64_platform_log("[jit816-why0] no block run: untranslatable %lu, first visit %lu, nested %lu, buffer held %lu, no room %lu, page or room %lu, decimal %lu, no time %lu\n",
                                 (unsigned long)g_jit816_why0[0], (unsigned long)g_jit816_why0[1], (unsigned long)g_jit816_why0[2], (unsigned long)g_jit816_why0[3],
                                 (unsigned long)g_jit816_why0[4], (unsigned long)g_jit816_why0[5], (unsigned long)g_jit816_why0[6], (unsigned long)g_jit816_why0[7]);
                memset(g_jit816_why0, 0, sizeof g_jit816_why0); }
              { extern uint32_t g_lean_break[8], g_lean_break_op[256];
                n64_platform_log("[lean-break] not forward %lu, bank %lu, step cap %lu, no page %lu, big-loop opcode %lu, irq/deadline %lu; interpreted: big %lu, lean %lu\n",
                                 (unsigned long)g_lean_break[0], (unsigned long)g_lean_break[1], (unsigned long)g_lean_break[2],
                                 (unsigned long)g_lean_break[3], (unsigned long)g_lean_break[4], (unsigned long)g_lean_break[5],
                                 (unsigned long)g_lean_break[6], (unsigned long)g_lean_break[7]);
                for (int t = 0; t < 10; t++) {
                  int best = 0;
                  for (int o = 1; o < 256; o++) if (g_lean_break_op[o] > g_lean_break_op[best]) best = o;
                  if (!g_lean_break_op[best]) break;
                  n64_platform_log("[lean-break-op] %02x %lu\n", best, (unsigned long)g_lean_break_op[best]);
                  g_lean_break_op[best] = 0;
                }
                { extern uint32_t g_lean_interp_op[256];
                  char line[200]; int ln = 0;
                  for (int t = 0; t < 16; t++) {
                    int best = 0;
                    for (int o = 1; o < 256; o++) if (g_lean_interp_op[o] > g_lean_interp_op[best]) best = o;
                    if (!g_lean_interp_op[best]) break;
                    ln += snprintf(line + ln, sizeof line - (size_t)ln, " %02x:%lu", best, (unsigned long)g_lean_interp_op[best]);
                    g_lean_interp_op[best] = 0;
                  }
                  for (int o = 0; o < 256; o++) g_lean_interp_op[o] = 0;
                  line[ln] = 0;
                  n64_platform_log("[lean-interp-op]%s\n", line); }
                for (int t = 0; t < 8; t++) g_lean_break[t] = 0; }
              extern uint32_t g_lean_settle[7];
              n64_platform_log("[lean-settle] event dropped %lu; next: none/irq %lu, none/refresh %lu, beam %lu, refresh line %lu, deadline %lu, spc %lu\n",
                               (unsigned long)g_lean_settle[0], (unsigned long)g_lean_settle[1], (unsigned long)g_lean_settle[2],
                               (unsigned long)g_lean_settle[3], (unsigned long)g_lean_settle[4], (unsigned long)g_lean_settle[5],
                               (unsigned long)g_lean_settle[6]);
              for (int t = 0; t < 7; t++) g_lean_settle[t] = 0; }
#endif
            /* The opcodes translation most often stopped at. */
            { extern uint8_t g_jit816_xlat[256];   /* the opcodes translated so far, as a 256-bit map */
              char line[80]; int ln = 0;
              for (int o = 0; o < 256; o += 8) {
                unsigned b = 0;
                for (int k = 0; k < 8; k++) b |= (unsigned)(g_jit816_xlat[o + k] & 1) << k;
                ln += snprintf(line + ln, sizeof line - (size_t)ln, "%02x", b);
              }
              n64_platform_log("[jit816-xlat] %s\n", line); }
            extern uint32_t g_jit816_ended[256];
            for (int t = 0; t < 12; t++) {
              int best = 0;
              for (int o = 1; o < 256; o++) if (g_jit816_ended[o] > g_jit816_ended[best]) best = o;
              if (!g_jit816_ended[best]) break;
              n64_platform_log("[jit816-end] %02x %lu\n", best, (unsigned long)g_jit816_ended[best]);
              g_jit816_ended[best] = 0;
            } }
#endif
        if (s_tc_frames == 59 || frame < 360) s_b0 = g_interp_bridge_bounces; }
      if (frame >= 360 && ++s_tc_frames == 60) {
        n64_platform_log("[tcat] frame %lu, per frame: interp %lu us, compiled %lu us, spc %lu us, io %lu us, "
                         "beam %lu us, other %lu us; opcodes %lu us (%lu ops, %lu loop iterations)\n", (unsigned long)frame,
                         (unsigned long)(s_tc_sum[1] * 8 / 375 / 60), (unsigned long)(s_tc_sum[2] * 8 / 375 / 60),
                         (unsigned long)(s_tc_sum[3] * 8 / 375 / 60), (unsigned long)(s_tc_sum[4] * 8 / 375 / 60),
                         (unsigned long)(s_tc_sum[5] * 8 / 375 / 60), (unsigned long)(s_tc_sum[0] * 8 / 375 / 60),
                         (unsigned long)(s_tc_sum[6] * 8 / 375 / 60), (unsigned long)(s_tc_op / 60),
                         (unsigned long)(s_tc_it / 60));
        n64_platform_log("[tcat2] frame %lu, per frame: big loop %lu us, wait replay %lu us, lean loop %lu us\n", (unsigned long)frame,
                         (unsigned long)(s_tc_sum[1] * 8 / 375 / 60), (unsigned long)(s_tc_sum[TCAT_REPLAY] * 8 / 375 / 60),
                         (unsigned long)(s_tc_sum[TCAT_LEAN] * 8 / 375 / 60));
#ifdef N64_TIME_SWITCHES
        { /* Moves between categories per frame (time_cats.h), most frequent first. */
          static const char *const nm[TCAT_N] = { "other", "interp", "compiled", "spc", "io", "beam", "opcode", "replay", "lean" };
          for (int n = 0; n < 12; n++) {
            int bf = 0, bt = 1;
            for (int f = 0; f < TCAT_N; f++)
              for (int t = 0; t < TCAT_N; t++)
                if (f != t && g_tcat_sw[f][t] > g_tcat_sw[bf][bt]) { bf = f; bt = t; }
            if (g_tcat_sw[bf][bt] < 60) break;
            n64_platform_log("[tcat-switch] %s -> %s: %lu per frame\n", nm[bf], nm[bt],
                             (unsigned long)(g_tcat_sw[bf][bt] / 60));
            g_tcat_sw[bf][bt] = 0;
          }
          memset(g_tcat_sw, 0, sizeof g_tcat_sw);
        }
#endif
        s_tc_frames = 0;
      }
      if (s_tc_frames == 0) { for (int k = 0; k < TCAT_N; k++) s_tc_sum[k] = 0; s_tc_it = s_tc_op = 0; }
    }
#endif
    if (frame < 8 || frame % 50 == 0)
      n64_platform_log("[n64] frame %lu: run %lu us, ppu %lu us\n", (unsigned long)frame,
                       (unsigned long)(t1 - t0), (unsigned long)(t2 - t1p));
#if SNESRECOMP_SPC_HLE
    if (frame % 300 == 299) {   /* the sound driver as C (spc_hle.inc) */
      extern uint32_t g_spc_hle_stats[6];
      n64_platform_log("[spchle] frame %lu: %s; %lu passes, %lu transfers, %lu counts above 1 (a polling loop: quiet turns not run), %lu hand-overs, %lu taken back, %lu code stores\n",
                       (unsigned long)frame, spc_hle_active() ? "on" : "off (the SPC700 runs)",
                       (unsigned long)g_spc_hle_stats[0], (unsigned long)g_spc_hle_stats[1],
                       (unsigned long)g_spc_hle_stats[2], (unsigned long)g_spc_hle_stats[3],
                       (unsigned long)g_spc_hle_stats[4], (unsigned long)g_spc_hle_stats[5]);
#ifdef N64_SPCHLE_LOG
      { extern uint64_t g_spc_hle_fell_cycles; static uint64_t s_fell;
        n64_platform_log("[spchle] last 300 frames: %lu SPC cycles a frame on the SPC700 between a hand-over and its take-back (a frame is about 17060)\n",
                         (unsigned long)((g_spc_hle_fell_cycles - s_fell) / 300));
        s_fell = g_spc_hle_fell_cycles; }
      { extern uint32_t g_spc_ops_by[2];
        n64_platform_log("[spchle] last 300 frames: %lu SPC700 instructions interpreted with the C on, %lu handed over\n",
                         (unsigned long)g_spc_ops_by[0], (unsigned long)g_spc_ops_by[1]);
        g_spc_ops_by[0] = g_spc_ops_by[1] = 0; }
#endif
#ifdef SNESRECOMP_APU_TIME
      { extern uint64_t g_spc_hle_ticks[2]; extern uint32_t n64_platform_ticks_us(uint64_t t); static uint64_t s_last[2];
        n64_platform_log("[spchle] time a frame, last 300: in the driver's code %lu us, of it S-DSP sample edges %lu us\n",
                         (unsigned long)(n64_platform_ticks_us(g_spc_hle_ticks[0] - s_last[0]) / 300), (unsigned long)(n64_platform_ticks_us(g_spc_hle_ticks[1] - s_last[1]) / 300));
        s_last[0] = g_spc_hle_ticks[0]; s_last[1] = g_spc_hle_ticks[1]; }
#endif
    }
#endif
#ifdef SNESRECOMP_APU_TIME
    { /* SPC catch-up time in this frame (APUTIME=1 builds). */
      extern uint32_t n64_platform_apu_us(void);
      static uint32_t s_apu_last;
      const uint32_t now = n64_platform_apu_us();
      if (frame % 50 == 0)
        n64_platform_log("[aputime] frame %lu: %lu us\n", (unsigned long)frame, (unsigned long)(now - s_apu_last));
      s_apu_last = now;
    }
#endif
    acc_run += t1 - t0;
    acc_draw += t2 - t1p;
    acc_present += t3 - t2;
#ifdef N64_PROFILE_FRAMES
    if (frame == N64_PROFILE_START) n64_platform_profile_start(N64_PROFILE_US);
    if (frame == N64_PROFILE_START + N64_PROFILE_FRAMES) {
      n64_platform_profile_stop_and_dump();
#if N64_CODE_CACHE
      /* Where the resident compiled routines are, so symbolize.py can name
       * samples in code-cache modules: "PROFMOD <base> <bytes> <name>". */
      for (unsigned i = 0; i < g_recomp_routine_count; ++i) {
        const RecompRoutine *rt = g_recomp_routines[i];
        if (rt->fn && rt->host)
          n64_platform_log("PROFMOD %08lx %lu %s\n", (unsigned long)(uintptr_t)rt->host,
                 (unsigned long)rt->size, rt->name);
      }
#endif
    }
#endif
    /* Data-cache miss profile window for ares's local profiler (see
     * n64/profile/dcache_report.py): heap objects first, then markers.
     * Always compiled in; N64_DCPROF=<frame> only changes the two data
     * words below, so a profiling build has the shipped memory layout. */
    if (frame == s_dcprof_start) {
      Snes *sn = g_snes;
      n64_platform_log("[heap] snes %08lx %lu\n", (unsigned long)(uintptr_t)sn, (unsigned long)sizeof(*sn));
      n64_platform_log("[heap] wram %08lx %lu\n", (unsigned long)(uintptr_t)sn->ram, 0x20000ul);
      n64_platform_log("[heap] apu %08lx %lu\n", (unsigned long)(uintptr_t)sn->apu, (unsigned long)sizeof(*sn->apu));
      n64_platform_log("[heap] dsp %08lx %lu\n", (unsigned long)(uintptr_t)sn->apu->dsp, (unsigned long)sizeof(*sn->apu->dsp));
      n64_platform_log("[heap] spc %08lx %lu\n", (unsigned long)(uintptr_t)sn->apu->spc, (unsigned long)sizeof(*sn->apu->spc));
      n64_platform_log("[heap] ppu %08lx %lu\n", (unsigned long)(uintptr_t)g_ppu, (unsigned long)sizeof(*g_ppu));
      n64_platform_log("[heap] cart_rom %08lx %lu\n", (unsigned long)(uintptr_t)sn->cart->rom, (unsigned long)sn->cart->romSize);
      if (sn->cart->ram)
        n64_platform_log("[heap] cart_sram %08lx %lu\n", (unsigned long)(uintptr_t)sn->cart->ram, (unsigned long)sn->cart->ramSize);
#if N64_RENDER
      n64_platform_log("[heap] rdp_frame %08lx %lu\n", (unsigned long)(uintptr_t)s_rdp_frame, (unsigned long)sizeof(*s_rdp_frame));
      for (int p = 0; p < N64PPU_PLANES; ++p)
        n64_platform_log("[heap] rdp_plane%d %08lx %lu\n", p, (unsigned long)(uintptr_t)s_rdp_frame->plane[p],
                         (unsigned long)N64PPU_STRIDE * N64PPU_LINES);
#endif
      n64_platform_log("[heap] sw_pixels %08lx %lu\n", (unsigned long)(uintptr_t)s_pixels, (unsigned long)(kSnesW * kSnesH * 4));
      n64_platform_log("DCPROF_START\n");
    }
    if (frame == s_dcprof_stop) n64_platform_log("DCPROF_STOP\n");
#ifdef N64_STATE_HASH
    {
      /* Every DSP output sample, as produced (the frame end has synced a
       * deferred DSP), so builds with different DSP paths compare. */
      static uint32_t s_out_hash = 2166136261u, s_out_pos;
      static uint32_t s_out_level, s_out_nonzero;   /* (this frame's samples: the sum of |left| + |right|, and how many are not 0) */
#if SNESRECOMP_DSP_STREAM
      /* The S-DSP's ring, to the SPC's time (hash builds only wait here). */
      apu_dspFrameSync(g_snes->apu);
      apu_yellow_wait(g_snes->apu->dspEdges);
      apu_dspOutput(g_snes->apu);
      const Dsp *d = g_snes->apu->dsp;
      for (; d->outRing && s_out_pos != d->sampleWrite; ++s_out_pos) {
        const int16_t *p = d->outRing + 4u * (s_out_pos & d->outMask);
        s_out_hash = (s_out_hash ^ (uint16_t)p[0]) * 16777619u;
        s_out_hash = (s_out_hash ^ (uint16_t)p[1]) * 16777619u;
        s_out_level += (uint32_t)(p[0] < 0 ? -p[0] : p[0]) + (uint32_t)(p[1] < 0 ? -p[1] : p[1]); s_out_nonzero += (p[0] | p[1]) != 0;
#ifdef N64_OUT_DUMP_FROM   /* (the output's samples in frames FROM..TO, 16 to a line: left and right as hex) */
        if (frame >= N64_OUT_DUMP_FROM && frame <= N64_OUT_DUMP_TO) {
          static char ol[16 * 8 + 1]; static int on;
          static const char hx[] = "0123456789abcdef";
          for (int q = 0; q < 2; q++) for (int k = 0; k < 4; k++) ol[on * 8 + q * 4 + k] = hx[((uint16_t)p[q] >> (12 - 4 * k)) & 15];
          if (++on == 16) { ol[128] = 0; n64_platform_log("[out] %lu %s\n", (unsigned long)(s_out_pos - 15), ol); on = 0; }
        }
#endif
        if (!((s_out_pos + 1) & 0xffff))   /* at fixed counts: independent of the SPC's lead */
          n64_platform_log("[dspmark] %lu %08lx\n", (unsigned long)(s_out_pos + 1), (unsigned long)s_out_hash);
      }
#else
      apu_dspSync(g_snes->apu);  /* all samples so far, also with async batches */
      const Dsp *d = g_snes->apu->dsp;
      for (; s_out_pos != d->sampleWrite; ++s_out_pos) {
        const uint32_t w = s_out_pos & (DSP_SAMPLE_RING - 1);
        s_out_hash = (s_out_hash ^ (uint16_t)d->sampleBuffer[w * 2]) * 16777619u;
        s_out_hash = (s_out_hash ^ (uint16_t)d->sampleBuffer[w * 2 + 1]) * 16777619u;
        if (!((s_out_pos + 1) & 0xffff))
          n64_platform_log("[dspmark] %lu %08lx\n", (unsigned long)(s_out_pos + 1), (unsigned long)s_out_hash);
      }
#endif
#ifndef N64_STATE_HASH_PERIOD
#define N64_STATE_HASH_PERIOD 60
#endif
#ifdef N64_STATE_PAGES_FROM
      /* Localise a difference between two builds: for each frame in the
       * window, a 16-bit hash of every 256-byte WRAM page (32 per line: the
       * log cuts a longer line) and
       * the registers. -DN64_STATE_PAGES_FROM=a -DN64_STATE_PAGES_TO=b. */
      if (frame >= N64_STATE_PAGES_FROM && frame <= N64_STATE_PAGES_TO) {
        static const char hex[] = "0123456789abcdef";
        char line[32 * 4 + 1];
        for (int row = 0; row < 16; ++row) {
          for (int pg = 0; pg < 32; ++pg) {
            uint32_t ph = 2166136261u;
            const uint8_t *p = g_snes->ram + (row * 32 + pg) * 256;
            for (int i = 0; i < 256; ++i) ph = (ph ^ p[i]) * 16777619u;
            ph ^= ph >> 16;
            for (int k = 0; k < 4; ++k) line[pg * 4 + k] = hex[(ph >> (12 - 4 * k)) & 15];
          }
          line[32 * 4] = 0;
          n64_platform_log("[pages] %lu %d %s\n", (unsigned long)frame, row, line);
        }
#ifdef N64_STATE_DUMP_PAGE   /* (the bytes of one page, 64 to a line) */
        for (int row = 0; row < 4; ++row) {
          char l2[129];
          const uint8_t *p = g_snes->ram + (N64_STATE_DUMP_PAGE) * 256 + row * 64;
          for (int i = 0; i < 64; ++i) { l2[i * 2] = hex[p[i] >> 4]; l2[i * 2 + 1] = hex[p[i] & 15]; }
          l2[128] = 0;
          n64_platform_log("[bytes] %lu %d %s\n", (unsigned long)frame, row, l2);
        }
#endif
        n64_platform_log("[regs] %lu a %04x x %04x y %04x s %04x d %04x db %02x p %02x master %llu\n",
                         (unsigned long)frame, cpu_A(), cpu_X(), cpu_Y(), cpu_S(), cpu_D(), cpu_DB(),
                         cpu_P(), (unsigned long long)g_master_cycles);
      }
#endif
#ifdef N64_SPCTIME_FROM
      if (frame >= N64_SPCTIME_FROM && frame <= N64_SPCTIME_TO) {
        extern uint32_t g_apu_rebase[3];
        n64_platform_log("[spcframe] %lu cycles %lu pc %04x anchors %lu %lu %lu master %llu\n", (unsigned long)frame,
                         (unsigned long)g_snes->apu->cycles, g_snes->apu->spc->pc, (unsigned long)g_apu_rebase[0],
                         (unsigned long)g_apu_rebase[1], (unsigned long)g_apu_rebase[2],
                         (unsigned long long)g_master_cycles);
      }
#endif
      if (frame % N64_STATE_HASH_PERIOD == 0) {
        uint32_t h = 2166136261u, ha = 2166136261u;
        for (int i = 0; i < 0x20000; ++i) h = (h ^ g_snes->ram[i]) * 16777619u;
        for (int i = 0; i < 0x10000; ++i) ha = (ha ^ g_snes->apu->ram[i]) * 16777619u;
        n64_platform_log("[state] frame %lu wram %08lx aram %08lx dsp-out %08lx (%lu samples)\n",
                         (unsigned long)frame, (unsigned long)h, (unsigned long)ha,
                         (unsigned long)s_out_hash, (unsigned long)s_out_pos);
        n64_platform_log("[level] frame %lu sum %lu nonzero %lu\n", (unsigned long)frame, (unsigned long)s_out_level, (unsigned long)s_out_nonzero);
        s_out_level = s_out_nonzero = 0;
#ifdef N64_STATE_STEPS   /* the 65816 steps the bridge has counted (its step cap and holds use them): equal in an exact change */
        { extern unsigned long long g_interp_bridge_steps;
          n64_platform_log("[steps] frame %lu %llu\n", (unsigned long)frame, g_interp_bridge_steps); }
#endif
#ifdef N64_TORTURE_COUNTS   /* the torture ROM's --io counters: NMIs and IRQs its handlers took, and their hashes */
        n64_platform_log("[torture] frame %lu nmi %u hash %04x irq %u hash %04x\n", (unsigned long)frame,
                         g_snes->ram[0x1fff8] | g_snes->ram[0x1fff9] << 8, g_snes->ram[0x1fff6] | g_snes->ram[0x1fff7] << 8,
                         g_snes->ram[0x1fffc] | g_snes->ram[0x1fffd] << 8, g_snes->ram[0x1fffa] | g_snes->ram[0x1fffb] << 8);
#endif
        { /* Video memory and the data ports' state: what a DMA leaves behind. */
          uint32_t hv = 2166136261u, ho = 2166136261u, hc = 2166136261u;
          const Ppu *const pp = g_ppu;
          for (int i = 0; i < 0x8000; ++i) hv = (hv ^ pp->vram[i]) * 16777619u;
          for (int i = 0; i < 0x100; ++i) ho = (ho ^ pp->oam[i]) * 16777619u;
          for (int i = 0; i < 0x20; ++i) ho = (ho ^ pp->highOam[i]) * 16777619u;
          for (int i = 0; i < 0x100; ++i) hc = (hc ^ pp->cgram[i]) * 16777619u;
          n64_platform_log("[ppumem] frame %lu vram %08lx oam %08lx cgram %08lx ports %04x %04x %02x%d%02x %02x%d%d%02x counts %lu %lu %lu\n",
                           (unsigned long)frame, (unsigned long)hv, (unsigned long)ho, (unsigned long)hc,
                           pp->vramPointer, pp->vramReadBuffer, pp->cgramPointer, pp->cgramSecondWrite, pp->cgramBuffer,
                           pp->oamAdr, pp->oamInHigh, pp->oamSecondWrite, pp->oamBuffer,
                           (unsigned long)pp->vramWriteCount, (unsigned long)pp->oamWriteCount, (unsigned long)pp->cgramWriteCount);
        }
        n64_platform_log("[spctime] frame %lu cycles %lu samples %lu pc %04x\n", (unsigned long)frame,
                         (unsigned long)g_snes->apu->cycles, (unsigned long)s_out_pos,
                         g_snes->apu->spc->pc);
        { extern uint32_t g_apu_rebase[3];
          n64_platform_log("[spcanchor] frame %lu re-anchors %lu (no anchor / time back), %lu (SPC ahead of the write), "
                           "%lu cycles ahead in total\n", (unsigned long)frame, (unsigned long)g_apu_rebase[0],
                           (unsigned long)g_apu_rebase[1], (unsigned long)g_apu_rebase[2]); }
#ifdef N64_RSPDSP
        { extern uint32_t g_snesdsp_rsp_ne_batches;
          n64_platform_log("[rspdsp] no-echo variant: %lu batches\n", (unsigned long)g_snesdsp_rsp_ne_batches); }
        { extern uint32_t g_snesdsp_rsp_samples, g_snesdsp_rsp_async, g_snesdsp_rsp_joins,
                          g_snesdsp_rsp_join_wait;
          n64_platform_log("[rspdsp] %lu of %lu samples ran on the RSP; %lu launches, %lu joins, "
                           "%lu us waiting\n", (unsigned long)g_snesdsp_rsp_samples,
                           (unsigned long)s_out_pos, (unsigned long)g_snesdsp_rsp_async,
                           (unsigned long)g_snesdsp_rsp_joins,
                           (unsigned long)(g_snesdsp_rsp_join_wait / 47));
          extern uint32_t g_apu_dsp_join_why[8];
          n64_platform_log("[rspdsp] joins by reason: host %lu regread %lu echoread %lu echoreg %lu "
                           "logfull %lu batch %lu frame/immediate %lu echowrite %lu\n",
                           (unsigned long)g_apu_dsp_join_why[0], (unsigned long)g_apu_dsp_join_why[1],
                           (unsigned long)g_apu_dsp_join_why[2], (unsigned long)g_apu_dsp_join_why[3],
                           (unsigned long)g_apu_dsp_join_why[4], (unsigned long)g_apu_dsp_join_why[5],
                           (unsigned long)g_apu_dsp_join_why[6], (unsigned long)g_apu_dsp_join_why[7]); }
#endif
      }
    }
#endif
#ifdef N64_MEM_REPORT
    if (frame == 299) {   /* RAM in use, once everything lazy is allocated */
      extern char end[];  /* end of the program's data and bss (an array: not gp-relative) */
      const struct mallinfo mi = mallinfo();
      n64_platform_log("[mem] RDRAM %lu KB; program image %lu KB; heap: break %lu KB above the image, "
                       "in use %lu KB, free inside %lu KB; above the break %lu KB\n",
                       (unsigned long)((*(volatile uint32_t *)0x80000318) / 1024),
                       (unsigned long)(((uintptr_t)end - 0x80000000u) / 1024),
                       (unsigned long)(((uintptr_t)sbrk(0) - (uintptr_t)end) / 1024),
                       (unsigned long)(mi.uordblks / 1024), (unsigned long)(mi.fordblks / 1024),
                       (unsigned long)((0x80000000u + (*(volatile uint32_t *)0x80000318) - (uintptr_t)sbrk(0)) / 1024));
    }
#endif
#if SNESRECOMP_APU_DEFER_DSP
    if (frame % 60 == 59) {
      static const char *const why[APU_DSP_SYNC_REASONS] = {"host", "regread", "echoread", "echoreg", "logfull", "batch", "frame"};
      char b[200]; int o = 0;
      for (int r = 0; r < APU_DSP_SYNC_REASONS; ++r) {
        o += snprintf(b + o, sizeof b - o, " %s %lu/%lu", why[r], (unsigned long)g_apu_dsp_sync_count[r],
                      (unsigned long)g_apu_dsp_sync_samples[r]);
        g_apu_dsp_sync_count[r] = g_apu_dsp_sync_samples[r] = 0;
      }
      n64_platform_log("[dspsync] 60 frames, syncs/samples:%s\n", b);
#if SNESRECOMP_DSP_FRONTEND
      { extern uint32_t g_dsp_fe_blocks;
        static uint32_t b0, r0, e0;
        const uint32_t fr = g_snes->apu->fe.runs, fev = g_snes->apu->fe.events;   /* (they start again when the front end is rebuilt) */
        n64_platform_log("[fe] 60 frames: blocks %lu, samples with work %lu, runs %lu\n", (unsigned long)(g_dsp_fe_blocks - b0),
                         (unsigned long)(fev - e0), (unsigned long)(fr - r0));
        b0 = g_dsp_fe_blocks; r0 = fr; e0 = fev; }
#if SNESRECOMP_DSP_STREAM
      { extern uint32_t g_apu_stream_slow_w, g_apu_stream_slow_r; extern uint16_t g_apu_stream_slow_adr;
        static uint32_t w0, rd0;
        const Apu *ap = g_snes->apu;
        n64_platform_log("[stream] 60 frames: SPC stores off the fast path %lu, reads %lu (last at %04x); ESA %02x EDL %x FLG %02x\n",
                         (unsigned long)(g_apu_stream_slow_w - w0), (unsigned long)(g_apu_stream_slow_r - rd0),
                         g_apu_stream_slow_adr, ap->dspRegs[0x6d], ap->dspRegs[0x7d] & 15, ap->dspRegs[0x6c]);
        w0 = g_apu_stream_slow_w; rd0 = g_apu_stream_slow_r; }
#endif
#if SNESRECOMP_YELLOW_NULL
      { extern uint32_t g_ynull_posts, g_ynull_regs, g_apu_fe_asleep_reads; static uint32_t p0;
        n64_platform_log("[ynull] 60 frames: %lu posts; so far %lu reads answered by the back end, %lu by an earless DSP asleep\n",
                         (unsigned long)(g_ynull_posts - p0), (unsigned long)g_ynull_regs, (unsigned long)g_apu_fe_asleep_reads);
        p0 = g_ynull_posts; }
#endif
#if SNESRECOMP_YELLOW_MIX
      { extern uint32_t g_ymix_rounds, g_ymix_short_rounds, g_ymix_cmds, g_ymix_blocks, g_ymix_starts, g_ymix_untracked_rounds,
                        g_ymix_over, g_ymix_outx_reads, g_ymix_pokes;
        extern uint32_t g_snesmix_slot_waits, g_snesmix_poke_waits, g_snesmix_fallbacks, g_snesmix_ring_split, g_red_messages;
        extern uint64_t g_snesmix_wait_ticks, g_snesmix_round_ticks;
        static uint32_t r0, s0, c0, b0, st0, sw0, pw0, m0;
        extern uint64_t g_ymix_round_ticks; static uint64_t ct0;
        static uint64_t wt0, rt0;
        extern uint32_t rspq_ring_wait_ticks; static uint32_t rw0;
        n64_platform_log("[ymix] 60 frames: %lu rounds (%lu short), %lu voice commands, %lu blocks, %lu starts; per frame: %lu us in the rounds' callback, of it %lu us making "
                         "and queueing rounds, %lu us waiting for the RSP; %lu waits for a slot, %lu for a store; %lu messages from the RSP, %lu us in the ring\n",
                         (unsigned long)(g_ymix_rounds - r0), (unsigned long)(g_ymix_short_rounds - s0), (unsigned long)(g_ymix_cmds - c0),
                         (unsigned long)(g_ymix_blocks - b0), (unsigned long)(g_ymix_starts - st0),
                         (unsigned long)((g_ymix_round_ticks - ct0) / 60 / 47),
                         (unsigned long)((g_snesmix_round_ticks - rt0) / 60 / 47), (unsigned long)((g_snesmix_wait_ticks - wt0) / 60 / 47),
                         (unsigned long)(g_snesmix_slot_waits - sw0), (unsigned long)(g_snesmix_poke_waits - pw0),
                         (unsigned long)(g_red_messages - m0), (unsigned long)((rspq_ring_wait_ticks - rw0) / 60 / 47));
        rw0 = rspq_ring_wait_ticks;
        ct0 = g_ymix_round_ticks;
        n64_platform_log("[ymix] so far: %lu rounds with an untracked voice, %lu over, %lu OUTX reads, %lu stores into the ring, "
                         "%lu waits without a done message, %lu rounds whose ring ran over two ends\n",
                         (unsigned long)g_ymix_untracked_rounds, (unsigned long)g_ymix_over, (unsigned long)g_ymix_outx_reads,
                         (unsigned long)g_ymix_pokes, (unsigned long)g_snesmix_fallbacks, (unsigned long)g_snesmix_ring_split);
        r0 = g_ymix_rounds; s0 = g_ymix_short_rounds; c0 = g_ymix_cmds; b0 = g_ymix_blocks; st0 = g_ymix_starts;
        sw0 = g_snesmix_slot_waits; pw0 = g_snesmix_poke_waits; m0 = g_red_messages; wt0 = g_snesmix_wait_ticks; rt0 = g_snesmix_round_ticks; }
#endif
#if SNESRECOMP_YELLOW_VOX
      { extern uint32_t g_yvox_rounds, g_yvox_short, g_yvox_runs, g_yvox_syncs, g_yvox_ops_over, g_yvox_lines, g_yvox_waits,
                        g_apu_ledger_head, g_apu_ledger_tail, g_yvox_shadow_reads, g_yvox_wakes;
        extern uint64_t g_yvox_wait_ticks, g_yvox_submit_ticks;
        static uint32_t r0, sh0, ru0, sy0, l0, w0, lt0; static uint64_t wt0, st0;
        n64_platform_log("[yvox] 60 frames: %lu rounds (%lu short) in %lu runs, %lu syncs; per frame: %lu us posting runs, %lu us waiting "
                         "for them (%lu waits); %lu lines of sound RAM written back, %lu ledger entries (%lu kept); %lu runs over their operations; "
                         "so far %lu reads by the earless DSP's copy, %lu wakes\n",
                         (unsigned long)(g_yvox_rounds - r0), (unsigned long)(g_yvox_short - sh0), (unsigned long)(g_yvox_runs - ru0),
                         (unsigned long)(g_yvox_syncs - sy0), (unsigned long)((g_yvox_submit_ticks - st0) / 60 / 47),
                         (unsigned long)((g_yvox_wait_ticks - wt0) / 60 / 47), (unsigned long)(g_yvox_waits - w0),
                         (unsigned long)(g_yvox_lines - l0), (unsigned long)(g_apu_ledger_tail - lt0),
                         (unsigned long)(g_apu_ledger_tail - g_apu_ledger_head), (unsigned long)g_yvox_ops_over,
                         (unsigned long)g_yvox_shadow_reads, (unsigned long)g_yvox_wakes);
        r0 = g_yvox_rounds; sh0 = g_yvox_short; ru0 = g_yvox_runs; sy0 = g_yvox_syncs; l0 = g_yvox_lines; w0 = g_yvox_waits;
        lt0 = g_apu_ledger_tail; wt0 = g_yvox_wait_ticks; st0 = g_yvox_submit_ticks; }
#endif
#endif
#if defined(SNESRECOMP_STREAM_SLOW_BITS) && SNESRECOMP_STREAM_SLOW_BITS == 2
      { extern uint32_t g_apu_stream_slow_bad;
        n64_platform_log("[stream-slow-check] bits clear where the exact test says slow: %lu\n", (unsigned long)g_apu_stream_slow_bad); }
#endif
#if defined(SNESRECOMP_FE_ENV_CHECK) && SNESRECOMP_FE_ENV_CHECK
      { extern uint32_t g_dsp_fe_env_mismatches;
        n64_platform_log("[fe-env-check] mismatches so far %lu\n", (unsigned long)g_dsp_fe_env_mismatches); }
#endif
    }
#endif
#ifdef SNESRECOMP_JIT_EVENT_MEMO_CHECK
    if (frame % 60 == 59) { extern uint32_t g_jit_event_memo_check[2];
      n64_platform_log("[jit-event-memo-check] answers from the memo so far %lu, different from the value worked out %lu\n",
                       (unsigned long)g_jit_event_memo_check[0], (unsigned long)g_jit_event_memo_check[1]); }
#endif
#ifdef N64_INTERP_REPORT
    if (frame % 300 == 299) { extern void interp_report_dump(void); interp_report_dump(); }
#ifdef N64_JIT_REPORT
    if (frame % 300 == 299) { extern void jit_report_dump(void); jit_report_dump(); }
#endif
#endif
#if SNESRECOMP_SPC_DBT
    if (frame % 60 == 59) {
      extern uint32_t g_spc_dbt_stats[8], g_spc_dbt_total;
      n64_platform_log("[spcdbt] 60 frames: SPC cycles %lu; blocks made %lu (%lu KB), flushes %lu, runs %lu, cycles %lu; "
                       "refused %lu, no room %lu, untranslatable %lu\n",
                       (unsigned long)g_spc_dbt_total,
                       (unsigned long)g_spc_dbt_stats[0], (unsigned long)(g_spc_dbt_stats[7] >> 10),
                       (unsigned long)g_spc_dbt_stats[1], (unsigned long)g_spc_dbt_stats[2],
                       (unsigned long)g_spc_dbt_stats[3], (unsigned long)g_spc_dbt_stats[4],
                       (unsigned long)g_spc_dbt_stats[5], (unsigned long)g_spc_dbt_stats[6]);
      if (frame % 600 == 599) {   /* (all so far) why the translations were dropped, and what translation emits */
        extern uint32_t g_spc_dbt_flush_why[7], g_spc_dbt_words[4], g_spc_dbt_stub_n[8], g_spc_dbt_stub_words[8];
        n64_platform_log("[spcdbt-flush] reset or memory replaced %lu, no block records %lu, no room %lu, store into code %lu, "
                         "S-DSP page with code %lu; held then, in all: %lu words, %lu blocks\n",
                         (unsigned long)g_spc_dbt_flush_why[0], (unsigned long)g_spc_dbt_flush_why[1],
                         (unsigned long)g_spc_dbt_flush_why[2], (unsigned long)g_spc_dbt_flush_why[3],
                         (unsigned long)g_spc_dbt_flush_why[4], (unsigned long)g_spc_dbt_flush_why[5],
                         (unsigned long)g_spc_dbt_flush_why[6]);
        n64_platform_log("[spcdbt-words] blocks %lu, SPC instructions %lu, main path words %lu, cold path words %lu\n",
                         (unsigned long)g_spc_dbt_words[3], (unsigned long)g_spc_dbt_words[0],
                         (unsigned long)g_spc_dbt_words[1], (unsigned long)g_spc_dbt_words[2]);
        { extern uint32_t g_spc_dbt_cat[11];
          n64_platform_log("[spcdbt-main] link stubs %lu, exit edge+budget %lu, back edges %lu, edge tests %lu, front-end tests %lu, "
                           "stores %lu, segment time %lu, Z and N %lu, nops (all) %lu; exits %lu, stores %lu\n",
                           (unsigned long)g_spc_dbt_cat[0], (unsigned long)g_spc_dbt_cat[1], (unsigned long)g_spc_dbt_cat[2],
                           (unsigned long)g_spc_dbt_cat[3], (unsigned long)g_spc_dbt_cat[4], (unsigned long)g_spc_dbt_cat[5],
                           (unsigned long)g_spc_dbt_cat[6], (unsigned long)g_spc_dbt_cat[7], (unsigned long)g_spc_dbt_cat[8],
                           (unsigned long)g_spc_dbt_cat[9], (unsigned long)g_spc_dbt_cat[10]); }
        n64_platform_log("[spcdbt-stubs] count/words by kind: leave %lu/%lu, edges %lu/%lu, watched store %lu/%lu, edges(4) %lu/%lu, "
                         "io read %lu/%lu, io write %lu/%lu, watched read %lu/%lu, other %lu/%lu\n",
                         (unsigned long)g_spc_dbt_stub_n[0], (unsigned long)g_spc_dbt_stub_words[0],
                         (unsigned long)g_spc_dbt_stub_n[1], (unsigned long)g_spc_dbt_stub_words[1],
                         (unsigned long)g_spc_dbt_stub_n[3], (unsigned long)g_spc_dbt_stub_words[3],
                         (unsigned long)g_spc_dbt_stub_n[4], (unsigned long)g_spc_dbt_stub_words[4],
                         (unsigned long)g_spc_dbt_stub_n[5], (unsigned long)g_spc_dbt_stub_words[5],
                         (unsigned long)g_spc_dbt_stub_n[6], (unsigned long)g_spc_dbt_stub_words[6],
                         (unsigned long)g_spc_dbt_stub_n[7], (unsigned long)g_spc_dbt_stub_words[7],
                         (unsigned long)g_spc_dbt_stub_n[2], (unsigned long)g_spc_dbt_stub_words[2]);
      }
      { static uint32_t s_epoch0;
        extern uint32_t g_spc_dbt_marked[2];
        n64_platform_log("[spcdbt]   epochs %lu; new sync marks on read pages %lu, blocks made stale %lu\n",
                         (unsigned long)(g_spc_dbt_epoch - s_epoch0), (unsigned long)g_spc_dbt_marked[0],
                         (unsigned long)g_spc_dbt_marked[1]);
        g_spc_dbt_marked[0] = g_spc_dbt_marked[1] = 0;
        s_epoch0 = g_spc_dbt_epoch; }
      { extern uint32_t g_spc_dbt_refused[4], g_spc_dbt_code_flushes;
        n64_platform_log("[spcdbt]   refused: direct page %lu, watched read %lu, watched write %lu, code %lu; "
                         "flushes by code stores %lu\n",
                         (unsigned long)g_spc_dbt_refused[0], (unsigned long)g_spc_dbt_refused[1],
                         (unsigned long)g_spc_dbt_refused[2], (unsigned long)g_spc_dbt_refused[3],
                         (unsigned long)g_spc_dbt_code_flushes);
        { extern uint16_t g_spc_dbt_code_adr[8];
          n64_platform_log("[spcdbt]   last code stores at %04x %04x %04x %04x %04x %04x %04x %04x\n", g_spc_dbt_code_adr[0],
                           g_spc_dbt_code_adr[1], g_spc_dbt_code_adr[2], g_spc_dbt_code_adr[3], g_spc_dbt_code_adr[4],
                           g_spc_dbt_code_adr[5], g_spc_dbt_code_adr[6], g_spc_dbt_code_adr[7]); }
        memset(g_spc_dbt_refused, 0, sizeof g_spc_dbt_refused);
        extern uint32_t g_spc_dbt_chainend[8];
        n64_platform_log("[spcdbt]   links (slow path): patched %lu, no block %lu, not valid %lu, no time %lu, "
                         "wait loop %lu, went on %lu\n",
                         (unsigned long)g_spc_dbt_chainend[0], (unsigned long)g_spc_dbt_chainend[1],
                         (unsigned long)g_spc_dbt_chainend[2], (unsigned long)g_spc_dbt_chainend[3],
                         (unsigned long)g_spc_dbt_chainend[4], (unsigned long)g_spc_dbt_chainend[5]);
        memset(g_spc_dbt_chainend, 0, sizeof g_spc_dbt_chainend);
        g_spc_dbt_code_flushes = 0; }
      memset(g_spc_dbt_stats, 0, sizeof g_spc_dbt_stats);
      g_spc_dbt_total = 0;
    }
#endif
#if SNESRECOMP_SPC_IDLE_SKIP && (defined(SNESRECOMP_SPC_PC_PROFILE) || defined(N64_SPC_IDLE_STATS))
    if (frame % 300 == 299) {   /* idle passes (apu_native.inc): what was skipped, recorded, and why recordings stopped */
      { extern uint32_t g_spc_idle_stats[8], g_spc_idle_why[16];
        n64_platform_log("[spcidle] 300 frames: %lu cycles in %lu passes skipped at %lu reads; %lu arrivals, %lu past the quick look; %lu recordings, %lu failed; %lu ticks\n",
                         (unsigned long)g_spc_idle_stats[0], (unsigned long)g_spc_idle_stats[4],
                         (unsigned long)g_spc_idle_stats[1], (unsigned long)g_spc_idle_stats[5],
                         (unsigned long)g_spc_idle_stats[6], (unsigned long)g_spc_idle_stats[2],
                         (unsigned long)g_spc_idle_stats[3], (unsigned long)g_spc_idle_stats[7]);
        n64_platform_log("[spcidle] why:");
        for (int i = 0; i < 16; i++) n64_platform_log(" %lu", (unsigned long)g_spc_idle_why[i]);
        n64_platform_log("\n");
#ifdef N64_SPC_IDLE_STATS
        { extern void apu_idleDump(uint32_t out[5][5]);
          uint32_t hd[5][5];
          apu_idleDump(hd);
          n64_platform_log("[spcidle] reads (pc flags fail wait dormant):");
          for (int i = 0; i < 5; i++)
            n64_platform_log(" %04lx %lu %lu %lu %lu;", (unsigned long)hd[i][0], (unsigned long)hd[i][1],
                             (unsigned long)hd[i][2], (unsigned long)hd[i][3], (unsigned long)hd[i][4]);
          n64_platform_log("\n"); }
#endif
        memset(g_spc_idle_why, 0, sizeof g_spc_idle_why);
        memset(g_spc_idle_stats, 0, sizeof g_spc_idle_stats); }
    }
#endif
#ifdef SNESRECOMP_SPC_PC_PROFILE
    if (frame % 300 == 299) {
      extern uint32_t g_spc_pc_cycles[0x10000]; extern uint32_t g_spc_skip_cycles, g_spc_skip_count, g_spc_run_cycles;
      n64_platform_log("[spcprof] 300 frames: %lu cycles executed, %lu skipped in %lu skips\n",
                       (unsigned long)g_spc_run_cycles, (unsigned long)g_spc_skip_cycles,
                       (unsigned long)g_spc_skip_count);
      const uint8_t *ram = g_snes->apu->ram;
      { /* Executed cycles by opcode (the opcode now at each address), with
         * the running share: which opcodes a translator must cover. */
        static uint64_t by_op[256];
        uint64_t total = 0;
        memset(by_op, 0, sizeof by_op);
        for (int pc = 0; pc < 0x10000; pc++) { by_op[ram[pc]] += g_spc_pc_cycles[pc]; total += g_spc_pc_cycles[pc]; }
        uint64_t run = 0;
        char line[200]; int o = 0;
        for (int k = 0; k < 256 && total; k++) {
          int best = 0;
          for (int op = 1; op < 256; op++) if (by_op[op] > by_op[best]) best = op;
          if (!by_op[best]) break;
          run += by_op[best];
          o += snprintf(line + o, sizeof line - o, " %02x:%lu", best, (unsigned long)(run * 100 / total));
          by_op[best] = 0;
          if (o > 150) { n64_platform_log("[spcops]%s\n", line); o = 0; }
        }
        if (o) n64_platform_log("[spcops]%s\n", line);
      }
#ifdef N64_SPC_IDX_REPORT
      { static int dumped;
        if (!dumped++) {
          n64_platform_log("[spcidx-code]");
          for (int a = 0x1490; a < 0x1500; a++) n64_platform_log(" %02x", ram[a]);
          n64_platform_log("\n");
        } }
      { /* [dp+X] / [dp]+Y instructions executed, with their bytes. */
        for (int pc = 0; pc < 0x10000; pc++) {
          const uint8_t o = ram[pc];
          if (g_spc_pc_cycles[pc] && ((o & 0x0f) == 0x07 && (o & 0x10) == 0x00 || (o & 0x1f) == 0x17))
            n64_platform_log("[spcidx] %04x %02x %02x  %lu cycles\n", pc, o, ram[(uint16_t)(pc + 1)],
                             (unsigned long)g_spc_pc_cycles[pc]);
        }
      }
#endif
      for (int k = 0; k < 44; k++) {
        uint32_t best = 0; int bpc = -1;
        for (int pc = 0; pc < 0x10000; pc++) if (g_spc_pc_cycles[pc] > best) { best = g_spc_pc_cycles[pc]; bpc = pc; }
        if (bpc < 0) break;
        n64_platform_log("[spcprof]   %04x %02x %02x %02x %02x  %lu cycles (%lu.%lu%%)\n", bpc,
                         ram[bpc], ram[(uint16_t)(bpc + 1)], ram[(uint16_t)(bpc + 2)], ram[(uint16_t)(bpc + 3)],
                         (unsigned long)best, (unsigned long)(best * 100ull / (g_spc_run_cycles ? g_spc_run_cycles : 1)),
                         (unsigned long)(best * 1000ull / (g_spc_run_cycles ? g_spc_run_cycles : 1) % 10));
        g_spc_pc_cycles[bpc] = 0;
      }
#if SNESRECOMP_SPC_DBT
      { extern uint32_t g_spc_why[6][256][2];
        static const char *const names[6] = { "no block can start here", "not a block start", "no time left",
                                              "refused or not made", "out of range", "translated code left before it" };
        for (int w = 0; w < 6; w++) {
          uint32_t n = 0, cyc = 0;
          for (int op = 0; op < 256; op++) { n += g_spc_why[w][op][0]; cyc += g_spc_why[w][op][1]; }
          n64_platform_log("[spcwhy] %s: %lu instructions, %lu cycles:", names[w], (unsigned long)n, (unsigned long)cyc);
          for (int k = 0; k < 14; k++) {
            int best = -1; uint32_t bn = 0;
            for (int op = 0; op < 256; op++) if (g_spc_why[w][op][0] > bn) { bn = g_spc_why[w][op][0]; best = op; }
            if (best < 0) break;
            n64_platform_log(" %02x:%lu", best, (unsigned long)bn);
            g_spc_why[w][best][0] = 0;
          }
          n64_platform_log("\n");
        }
        memset(g_spc_why, 0, sizeof g_spc_why); }
#endif
      memset(g_spc_pc_cycles, 0, sizeof g_spc_pc_cycles);
      g_spc_skip_cycles = g_spc_skip_count = g_spc_run_cycles = 0;
    }
#endif
#ifdef N64_PHASE0
    if (frame % 60 == 59) {
      extern void n64_phase0_take(uint32_t *, uint32_t *, uint32_t *);
      extern uint32_t g_bgrsp_cmds, g_apu_port_writes, g_apu_catchups, g_apu_port_burst_max;
      uint32_t idle, words, wait;
      n64_phase0_take(&idle, &words, &wait);
      snprintf(s_p0_line, sizeof s_p0_line, "q%lu w%lu i%lu p%lu/%lu",
               (unsigned long)(words / 60), (unsigned long)(wait / 60 / 47),
               (unsigned long)idle,
               (unsigned long)(g_apu_port_writes / 60), (unsigned long)g_apu_port_burst_max);
      n64_platform_log("[phase0] per frame: rspq %lu words, BG %lu cmds, CPU waited %lu us for a queue buffer; "
                       "RSP idle %lu%%; APU port writes %lu, SPC runs %lu, max writes between runs %lu (60 frames)\n",
                       (unsigned long)(words / 60), (unsigned long)(g_bgrsp_cmds / 60),
                       (unsigned long)(wait / 60 / 47), (unsigned long)idle,
                       (unsigned long)(g_apu_port_writes / 60), (unsigned long)(g_apu_catchups / 60),
                       (unsigned long)g_apu_port_burst_max);
      {
        extern uint32_t g_apu_port_reads, g_apu_port_read_same, g_apu_outport_changes, g_apu_port_read_gap[5];
        extern uint64_t g_apu_port_read_cycles;
        n64_platform_log("[phase0] SPC per frame: CPU port reads %lu (same value %lu), SPC cycles per read %lu, "
                         "runs <64:%lu <256:%lu <1k:%lu <4k:%lu more:%lu, SPC port changes %lu, CPU port writes %lu\n",
                         (unsigned long)(g_apu_port_reads / 60), (unsigned long)(g_apu_port_read_same / 60),
                         (unsigned long)(g_apu_port_reads ? g_apu_port_read_cycles / g_apu_port_reads : 0),
                         (unsigned long)(g_apu_port_read_gap[0] / 60), (unsigned long)(g_apu_port_read_gap[1] / 60),
                         (unsigned long)(g_apu_port_read_gap[2] / 60), (unsigned long)(g_apu_port_read_gap[3] / 60),
                         (unsigned long)(g_apu_port_read_gap[4] / 60), (unsigned long)(g_apu_outport_changes / 60),
                         (unsigned long)(g_apu_port_writes / 60));
        g_apu_port_reads = g_apu_port_read_same = g_apu_outport_changes = 0;
        g_apu_port_read_cycles = 0;
        for (int i = 0; i < 5; i++) g_apu_port_read_gap[i] = 0;
      }
      g_bgrsp_cmds = g_apu_port_writes = g_apu_catchups = g_apu_port_burst_max = 0;
    }
#endif
#if SNESRECOMP_BLUE_THREAD
    if (frame % 60 == 59) {
      n64_platform_log("[blue] %lu pauses, %lu resumed, %lu unwound, %lu yields\n",
                       (unsigned long)g_blue_pauses, (unsigned long)g_blue_resumes,
                       (unsigned long)g_blue_unwinds, (unsigned long)g_blue_yields);
    }
#endif
#if defined(N64_RSPDSP) && !defined(N64_STATE_HASH)
    if (frame % 60 == 59) {
      extern uint32_t g_snesdsp_rsp_launch_ticks, g_snesdsp_rsp_join_ticks, g_snesdsp_rsp_join_wait,
                      g_snesdsp_rsp_pages, g_snesdsp_rsp_async, g_snesdsp_rsp_join_wait_blue,
                      g_snesdsp_rsp_decode_ticks, g_snesdsp_rsp_log_entries,
                      g_snesdsp_rsp_view_ticks, g_snesdsp_rsp_pack_ticks, g_snesdsp_rsp_submit_ticks;
      extern uint32_t g_snesdsp_rsp_reject[5];
      n64_platform_log("[rspdsp] batches left in C (60 frames): echo wraps %lu, pitch modulation %lu, other state %lu, log %lu, "
                       "no records %lu\n",
                       (unsigned long)g_snesdsp_rsp_reject[0], (unsigned long)g_snesdsp_rsp_reject[1],
                       (unsigned long)g_snesdsp_rsp_reject[2], (unsigned long)g_snesdsp_rsp_reject[3],
                       (unsigned long)g_snesdsp_rsp_reject[4]);
      memset(g_snesdsp_rsp_reject, 0, sizeof g_snesdsp_rsp_reject);
      extern uint32_t g_snesdsp_rsp_blue_yields, g_snesdsp_rsp_fallbacks, g_red_messages;
      n64_platform_log("[red] 60 frames: %lu messages; S-DSP waits: %lu Blue yields, %lu fallbacks\n",
                       (unsigned long)g_red_messages, (unsigned long)g_snesdsp_rsp_blue_yields,
                       (unsigned long)g_snesdsp_rsp_fallbacks);
      g_red_messages = g_snesdsp_rsp_blue_yields = g_snesdsp_rsp_fallbacks = 0;
      n64_platform_log("[rspdsp] launch parts per frame: view %lu us, pack %lu us, submit %lu us\n",
                       (unsigned long)(g_snesdsp_rsp_view_ticks / 60 / 47),
                       (unsigned long)(g_snesdsp_rsp_pack_ticks / 60 / 47),
                       (unsigned long)(g_snesdsp_rsp_submit_ticks / 60 / 47));
      g_snesdsp_rsp_view_ticks = g_snesdsp_rsp_pack_ticks = g_snesdsp_rsp_submit_ticks = 0;
      n64_platform_log("[rspdsp] per frame: launch %lu us (decode %lu us, %lu log entries), join %lu us (waiting %lu us, %lu on Blue), %lu launches, %lu pages\n",
                       (unsigned long)(g_snesdsp_rsp_launch_ticks / 60 / 47),
                       (unsigned long)(g_snesdsp_rsp_decode_ticks / 60 / 47),
                       (unsigned long)(g_snesdsp_rsp_log_entries / 60),
                       (unsigned long)(g_snesdsp_rsp_join_ticks / 60 / 47),
                       (unsigned long)(g_snesdsp_rsp_join_wait / 60 / 47),
                       (unsigned long)(g_snesdsp_rsp_join_wait_blue / 60 / 47),
                       (unsigned long)(g_snesdsp_rsp_async / 60), (unsigned long)(g_snesdsp_rsp_pages / 60));
      g_snesdsp_rsp_launch_ticks = g_snesdsp_rsp_join_ticks = g_snesdsp_rsp_join_wait = 0;
      g_snesdsp_rsp_join_wait_blue = g_snesdsp_rsp_decode_ticks = g_snesdsp_rsp_log_entries = 0;
      g_snesdsp_rsp_pages = g_snesdsp_rsp_async = 0;
    }
#endif
    if (++frame % 60 == 0) {
#ifdef N64_FE_PROF
      { extern uint32_t g_fe_prof[8];
        #define FEUS(t) ((unsigned long)((uint64_t)(t) * 64 / 3000 / 60))
        n64_platform_log("[feprof] us a frame: dsp_fe_run %lu in all; echo catch-up %lu, the block's bytes %lu, on_read %lu, on_block %lu, envelope %lu, next event %lu; %lu decodes a frame\n",
                         FEUS(g_fe_prof[5]), FEUS(g_fe_prof[0]), FEUS(g_fe_prof[1]), FEUS(g_fe_prof[2]), FEUS(g_fe_prof[3]),
                         FEUS(g_fe_prof[4]), FEUS(g_fe_prof[6]), (unsigned long)(g_fe_prof[7] / 60));
        { extern uint32_t g_fe_reads[5];
          n64_platform_log("[feprof] the SPC's reads in 60 frames: ENDX %lu, ENVX of a tracked voice %lu, ENVX of an untracked voice %lu, OUTX %lu, of a register written that sample %lu\n",
                           (unsigned long)g_fe_reads[0], (unsigned long)g_fe_reads[1], (unsigned long)g_fe_reads[2], (unsigned long)g_fe_reads[3], (unsigned long)g_fe_reads[4]);
          memset(g_fe_reads, 0, sizeof g_fe_reads); }
        { extern uint32_t g_fe_stores[4];
          n64_platform_log("[feprof] the SPC's stores in 60 frames to lines a voice read in the last second: %lu (%lu change the byte); to lines read before that: %lu (%lu)\n",
                           (unsigned long)g_fe_stores[0], (unsigned long)g_fe_stores[1], (unsigned long)g_fe_stores[2], (unsigned long)g_fe_stores[3]);
          if (frame % 300 == 0) { extern void apu_fe_prof_dump(void); apu_fe_prof_dump(); }
          { extern uint32_t g_fe_park[4];
            n64_platform_log("[feprof] block decodes in 60 frames: %lu; by a voice released at envelope 0: %lu; of those with its ENDX bit set already: %lu; writes to ENDX: %lu\n",
                             (unsigned long)g_fe_park[0], (unsigned long)g_fe_park[1], (unsigned long)g_fe_park[2], (unsigned long)g_fe_park[3]);
            memset(g_fe_park, 0, sizeof g_fe_park); }
          { extern uint32_t g_apu_fe_lag_stat[3];
            n64_platform_log("[feprof] front end in 60 frames: %lu runs, %lu register writes left to the log\n",
                             (unsigned long)g_apu_fe_lag_stat[1], (unsigned long)g_apu_fe_lag_stat[0]);
            memset(g_apu_fe_lag_stat, 0, sizeof g_apu_fe_lag_stat); }
          { extern uint32_t g_dsp_fe_parks, g_dsp_fe_ghost_ends, g_dsp_fe_ghost_blocks;
            n64_platform_log("[feprof] parked voices in 60 frames: %lu parks, %lu ENDX bits set by the read-ahead, %lu blocks walked by header\n",
                             (unsigned long)g_dsp_fe_parks, (unsigned long)g_dsp_fe_ghost_ends, (unsigned long)g_dsp_fe_ghost_blocks);
            g_dsp_fe_parks = g_dsp_fe_ghost_ends = g_dsp_fe_ghost_blocks = 0; }
          { extern uint32_t g_fe_store_page[256], g_fe_read_page[256];
            for (int k = 0; k < 4; k++) {   /* (the four pages with the most such stores) */
              int b = 0;
              for (int q = 1; q < 256; q++) if (g_fe_store_page[q] > g_fe_store_page[b]) b = q;
              if (!g_fe_store_page[b]) break;
              n64_platform_log("[feprof] page %02x: %lu stores to lines read in the last second, %lu reads by voices\n", (unsigned)b,
                               (unsigned long)g_fe_store_page[b], (unsigned long)g_fe_read_page[b]);
              g_fe_store_page[b] = 0;
            }
            memset(g_fe_store_page, 0, sizeof g_fe_store_page); memset(g_fe_read_page, 0, sizeof g_fe_read_page); }
          memset(g_fe_stores, 0, sizeof g_fe_stores); }
        memset(g_fe_prof, 0, sizeof g_fe_prof); }
#endif
#ifdef N64_REG_STAT
      if (frame % 600 == 0) {   /* the registers that cost most, over the last 600 frames */
        extern uint32_t g_reg_stat_n[2][0x303], g_reg_stat_t[2][0x303];
        for (int w = 0; w < 2; w++) {
          uint64_t tn = 0, tt = 0;
          for (int i = 0; i < 0x303; i++) { tn += g_reg_stat_n[w][i]; tt += g_reg_stat_t[w][i]; }
          n64_platform_log("[regstat] frames %lu-%lu %s: %lu a frame, %lu us a frame\n", (unsigned long)(frame - 600), (unsigned long)frame,
                           w ? "writes" : "reads", (unsigned long)(tn / 600), (unsigned long)(tt * 64 / 3000 / 600));
          for (int k = 0; k < 16; k++) {
            int b = -1;
            for (int i = 0; i < 0x303; i++) if (g_reg_stat_n[w][i] && (b < 0 || g_reg_stat_t[w][i] > g_reg_stat_t[w][b])) b = i;
            if (b < 0) break;
            const unsigned reg = b < 0x100 ? 0x2100u + b : b < 0x300 ? 0x4200u + (b - 0x100) : b < 0x302 ? 0x4016u + (b - 0x300) : 0xffffu;
            n64_platform_log("[regstat]   %s $%04x: %lu.%02lu a frame, %lu us a frame, %lu ticks each\n", w ? "w" : "r", reg,
                             (unsigned long)(g_reg_stat_n[w][b] / 600), (unsigned long)(g_reg_stat_n[w][b] % 600 * 100 / 600),
                             (unsigned long)((uint64_t)g_reg_stat_t[w][b] * 64 / 3000 / 600),
                             (unsigned long)(g_reg_stat_t[w][b] / g_reg_stat_n[w][b]));
            g_reg_stat_n[w][b] = 0; g_reg_stat_t[w][b] = 0;
          }
        }
        memset(g_reg_stat_n, 0, sizeof g_reg_stat_n); memset(g_reg_stat_t, 0, sizeof g_reg_stat_t);
      }
#endif
#ifdef N64_DMA_STAT
      { extern uint32_t g_dma_stat[8];
        n64_platform_log("[dmastat] a frame: bytes to VRAM %lu, OAM %lu, CGRAM %lu, WRAM %lu, other %lu in %lu transfers; %lu us, and %lu us charging their guest time before\n",
                         (unsigned long)(g_dma_stat[0] / 60), (unsigned long)(g_dma_stat[1] / 60), (unsigned long)(g_dma_stat[2] / 60),
                         (unsigned long)(g_dma_stat[3] / 60), (unsigned long)(g_dma_stat[4] / 60), (unsigned long)(g_dma_stat[5] / 60),
                         (unsigned long)((uint64_t)g_dma_stat[6] * 1000000 / 46875000 / 60),
                         (unsigned long)((uint64_t)g_dma_stat[7] * 1000000 / 46875000 / 60));
#if SNESRECOMP_DMA_BULK
        { extern uint32_t g_dma_bulk_stat[2], g_dma_bulk_why[8];
          n64_platform_log("[dmastat] 60 frames: %lu channels as one run, %lu left to the byte loop (from the B bus %lu, cartridge type %lu, registers %lu, wraps %lu, source %lu)\n",
                           (unsigned long)g_dma_bulk_stat[0], (unsigned long)g_dma_bulk_stat[1], (unsigned long)g_dma_bulk_why[0],
                           (unsigned long)g_dma_bulk_why[1], (unsigned long)g_dma_bulk_why[2], (unsigned long)g_dma_bulk_why[3], (unsigned long)g_dma_bulk_why[4]);
          n64_platform_log("[dmastat] a frame: %lu bytes a word at a time, %lu a byte at a time; %lu read from the cartridge\n",
                           (unsigned long)(g_dma_bulk_why[5] / 60), (unsigned long)(g_dma_bulk_why[6] / 60), (unsigned long)(g_dma_bulk_why[7] / 60));
          g_dma_bulk_stat[0] = g_dma_bulk_stat[1] = 0; memset(g_dma_bulk_why, 0, sizeof g_dma_bulk_why); }
#endif
        memset(g_dma_stat, 0, sizeof g_dma_stat); }
#endif
#ifdef N64_APU_PORTSTAT
      { extern uint32_t g_apu_portstat[6];
        n64_platform_log("[portstat] 60 frames: SPC port reads %lu, writes %lu (%lu changing a port); catch-ups %lu, %lu master clocks each on average\n",
                         (unsigned long)g_apu_portstat[0], (unsigned long)g_apu_portstat[1], (unsigned long)g_apu_portstat[2],
                         (unsigned long)g_apu_portstat[3], (unsigned long)(g_apu_portstat[3] ? g_apu_portstat[4] / g_apu_portstat[3] : 0));
        memset(g_apu_portstat, 0, sizeof g_apu_portstat); }
      { extern uint32_t g_frame_clk[3];
        n64_platform_log("[frameclk] a frame: %lu master clocks (a field is 357368), %lu SPC cycles (17088)\n",
                         (unsigned long)(g_frame_clk[0] / 60), (unsigned long)(g_frame_clk[1] / 60));
        memset(g_frame_clk, 0, sizeof g_frame_clk); }
#if SNESRECOMP_PORT_POLL_REPLAY
      { extern uint32_t g_port_replay_stat[5];
        n64_platform_log("[portpoll] 60 frames: laps recorded %lu, replays begun %lu, steps replayed %lu, left for a changed port %lu, otherwise %lu\n",
                         (unsigned long)g_port_replay_stat[0], (unsigned long)g_port_replay_stat[1], (unsigned long)g_port_replay_stat[2],
                         (unsigned long)g_port_replay_stat[3], (unsigned long)g_port_replay_stat[4]);
        memset(g_port_replay_stat, 0, sizeof g_port_replay_stat); }
#endif
#endif
#if defined(N64_T1_REPORT) && defined(SNESRECOMP_TIER1) && SNESRECOMP_TIER1
      { extern uint32_t g_t1_stats[14]; extern unsigned long long g_interp_bridge_steps; static unsigned long long s_t1_steps0;
        n64_platform_log("[tier1] 60 frames: runs %lu, instructions %lu of %lu, refused for the event %lu, no key %lu\n",
                         (unsigned long)g_t1_stats[0], (unsigned long)g_t1_stats[1], (unsigned long)(g_interp_bridge_steps - s_t1_steps0),
                         (unsigned long)g_t1_stats[2], (unsigned long)g_t1_stats[3]);
        n64_platform_log("[tier1] left by: end %lu, branch %lu, guard %lu, budget %lu, event %lu; ran none %lu, 1-4 %lu, 5-16 %lu, 17-64 %lu, more %lu\n",
                         (unsigned long)g_t1_stats[4], (unsigned long)g_t1_stats[5], (unsigned long)g_t1_stats[6], (unsigned long)g_t1_stats[7],
                         (unsigned long)g_t1_stats[8], (unsigned long)g_t1_stats[9], (unsigned long)g_t1_stats[10], (unsigned long)g_t1_stats[11],
                         (unsigned long)g_t1_stats[12], (unsigned long)g_t1_stats[13]);
        { extern uint32_t g_t1c_stats[5];   /* (the code cache: all zero without one) */
          if (g_t1c_stats[0] | g_t1c_stats[1] | g_t1c_stats[3])
            n64_platform_log("[tier1] code cache: units loaded %lu, keys asked while their unit was away %lu, units dropped %lu, runs %lu, instructions %lu\n",
                             (unsigned long)g_t1c_stats[0], (unsigned long)g_t1c_stats[1], (unsigned long)g_t1c_stats[2],
                             (unsigned long)g_t1c_stats[3], (unsigned long)g_t1c_stats[4]);
          memset(g_t1c_stats, 0, sizeof g_t1c_stats); }
        memset(g_t1_stats, 0, sizeof g_t1_stats); s_t1_steps0 = g_interp_bridge_steps; }
#endif
#if defined(N64_JIT_BUFLOG) && SNESRECOMP_JIT816
      { extern uint32_t g_jit816_stats[8], g_jit816_nested;   /* the code buffer's turnover, without the reports' build */
        extern unsigned long long g_interp_bridge_steps;
        n64_platform_log("[jit816-buffer] blocks made %lu (%lu instructions), runs %lu (%lu instructions), flushes or collections %lu, none %lu, dropped %lu, kept %lu, nested %lu; 65816 instructions in all %lu\n",
                         (unsigned long)g_jit816_stats[0], (unsigned long)g_jit816_stats[1], (unsigned long)g_jit816_stats[2],
                         (unsigned long)g_jit816_stats[3], (unsigned long)g_jit816_stats[4], (unsigned long)g_jit816_stats[5],
                         (unsigned long)g_jit816_stats[6], (unsigned long)g_jit816_stats[7], (unsigned long)g_jit816_nested,
                         (unsigned long)g_interp_bridge_steps); }
#endif
#if N64_RENDER
      { extern uint32_t g_present_sync_us;   /* (inside the ppu figure) */
        n64_platform_log("[present] waited for the last frame's RSP and RDP work before building: %lu us a frame\n",
                         (unsigned long)(g_present_sync_us / 60));
        g_present_sync_us = 0; }
#endif
      n64_platform_log("[n64] frames %lu: avg/frame run %lu us, ppu %lu us, present %lu us\n",
                       (unsigned long)frame, (unsigned long)(acc_run / 60),
                       (unsigned long)(acc_draw / 60), (unsigned long)(acc_present / 60));
      acc_run = acc_draw = acc_present = 0;
#if N64_CLOSED_FRAME
      n64_platform_log("[n64] of the ppu figure, the hand-over: %lu us a frame\n", (unsigned long)(g_close_us / 60));
      g_close_us = 0;
#endif
#if N64_CODE_CACHE
      if (frame % 600 == 0) {
        RecompCacheStats st;
        recomp_cache_stats(&st);
        n64_platform_log("[n64] code cache: loads %u (%lu KB, %lu us avg, %lu us max on the CPU), "
                         "interpreted while loading %u, evictions %u (%u for memory), resident %u (%lu KB), over budget %u\n",
                         st.loads, (unsigned long)(st.load_bytes / 1024),
                         (unsigned long)(st.loads ? (s_cc_load_us + S_CC_BEGIN_US) / st.loads : 0),
                         (unsigned long)s_cc_load_max_us, st.fallbacks, st.evictions, st.memory_evictions, st.resident,
                         (unsigned long)(st.used_bytes / 1024), st.over_budget);
      }
#endif
#if N64_ROM_PAGING
      if (s_rom_window && frame % 600 == 0)
        n64_platform_log("[n64] ROM pages copied in: %lu\n",
                         (unsigned long)n64_platform_rom_window_misses());
#endif
    }
  }
}
