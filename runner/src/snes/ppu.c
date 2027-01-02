#include "../time_cats.h"
#ifndef N64_TIME_CATS   /* (measurement builds wrap these at the end of the file) */
#define ppu_read_raw ppu_read
#define ppu_write_raw ppu_write
#endif
#include "ppu.h"
#include "machine_static.h"

extern unsigned char g_snesrecomp_last_hdmaen;
static bool s_guest_scope;
void ppu_setGuestScope(bool active) {s_guest_scope=active;}
#include "ppu_legacy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "snes.h"
#include "../debug_server.h"
#include "snes_regs.h"

#ifndef SNESRECOMP_PPU_8BPP_HLE
#define SNESRECOMP_PPU_8BPP_HLE 0
#endif
#if SNESRECOMP_PPU_8BPP_HLE != 0 && SNESRECOMP_PPU_8BPP_HLE != 1
#error SNESRECOMP_PPU_8BPP_HLE must be 0 or 1
#endif

extern Snes *g_snes;
extern unsigned char g_snesrecomp_last_hdmaen;

/* Detached pictures share the pixel algorithms, but must not publish live
 * machine diagnostics or consult callbacks owned by another picture. Keep
 * this render scope private and per thread; it is not emulated PPU state. */
static _Thread_local unsigned s_detached_line_depth;

#ifdef SNESRECOMP_INTERP_PROFILE
static double g_ppu_sec_eval_ms = 0;
static double g_ppu_sec_line_ms = 0;
static double g_ppu_sec_bg_ms = 0;
static double g_ppu_sec_spr_ms = 0;
double g_ppu_sec_hdma_ms = 0;
uint64_t g_ppu_sec_eval_n = 0, g_ppu_sec_line_n = 0;
static inline uint64_t ppu_sec_now(void) {
  extern uint64_t snesrecomp_host_now_ns(void);
  return snesrecomp_host_now_ns();
}
void ppu_sec_reset(void) {
  g_ppu_sec_eval_ms = 0;
  g_ppu_sec_line_ms = 0;
  g_ppu_sec_bg_ms = 0;
  g_ppu_sec_spr_ms = 0;
  g_ppu_sec_hdma_ms = 0;
  g_ppu_sec_eval_n = 0;
  g_ppu_sec_line_n = 0;
}
void ppu_sec_read(double *eval, double *line, double *bg, double *spr,
                  double *compose, double *hdma) {
  *eval = g_ppu_sec_eval_ms;
  *line = g_ppu_sec_line_ms;
  *bg = g_ppu_sec_bg_ms;
  *spr = g_ppu_sec_spr_ms;
  *compose = g_ppu_sec_line_ms - g_ppu_sec_bg_ms - g_ppu_sec_spr_ms;
  if (*compose < 0.0)
    *compose = 0.0;
  *hdma = g_ppu_sec_hdma_ms;
}
#define PPU_T0_DECL uint64_t _ppu_t = 0;
#define PPU_T0 do { if (!s_detached_line_depth) _ppu_t = ppu_sec_now(); } while (0)
#define PPU_ACC(V) do { if (!s_detached_line_depth) (V) += 1e-6 * (double)(ppu_sec_now() - _ppu_t); } while (0)
#else
#define PPU_T0_DECL
#define PPU_T0 do { } while (0)
#define PPU_ACC(V) do { } while (0)
#endif

static void PpuDrawWholeLine(Ppu *ppu, uint y);

static bool ppu_evaluateSprites(Ppu* ppu, int line, bool counts_only);
static uint16_t ppu_getVramRemap(Ppu* ppu);


/* The register block was replaced other than by ppu_write (a state load,
 * a reset, the raster replay's start): as if every register were written. */
extern uint32_t g_ppu_reg_writes, g_ppu_reg_stamp[0x40];
static void ppu_regs_replaced(void) {
  const uint32_t w = ++g_ppu_reg_writes;
  for (int i = 0; i < 0x40; i++) g_ppu_reg_stamp[i] = w;
}

MACHINE_STATIC(Ppu, machine_ppu)

Ppu* ppu_init(void) {
  return machine_ppu_new();
}

static void ppu_spr_lines_forget(const Ppu *ppu, bool freeing);
void ppu_free(Ppu* ppu) {
  ppu_spr_lines_forget(ppu, true);
  machine_ppu_delete(ppu);
}

void ppu_reset(Ppu* ppu) {
  ppu_spr_lines_forget(ppu, false);
  {
    size_t pitch = ppu->renderPitch;
    uint8_t *renderBuffer = ppu->renderBuffer;
    uint32_t renderFlags = ppu->renderFlags;
    uint32_t overlayPitch[kPpuOverlaySource_Count];
    uint8_t *overlayBuffer[kPpuOverlaySource_Count];
    memcpy(overlayPitch, ppu->overlayRenderPitch, sizeof(overlayPitch));
    memcpy(overlayBuffer, ppu->overlayRenderBuffer, sizeof(overlayBuffer));
    memset(ppu, 0, sizeof(*ppu));
    ppu_regs_replaced();
    ppu->renderBuffer = renderBuffer;
    ppu->renderPitch = (uint32_t)pitch;
    ppu->renderFlags = renderFlags;
    memcpy(ppu->overlayRenderPitch, overlayPitch, sizeof(overlayPitch));
    memcpy(ppu->overlayRenderBuffer, overlayBuffer, sizeof(overlayBuffer));
  }
  ppu->vramIncrement = 1;
  memset(ppu->vramDirty, 0xff, sizeof(ppu->vramDirty));   /* VRAM was cleared */
}

void ppu_saveload(Ppu *ppu, SaveLoadInfo *sli) {
  assert(offsetof(Ppu, cgwsel) + 1 - offsetof(Ppu, inidisp) == PPU_SAVESTATE_REGS_SIZE);
  assert(offsetof(Ppu, vram) + 0x10000 - offsetof(Ppu, cgram) == PPU_SAVESTATE_MEM_SIZE);
  uint32 version[2] = {'P' | 'P' << 8 | 'U' << 16 | '0' << 24, PPU_SAVESTATE_REGS_SIZE + PPU_SAVESTATE_MEM_SIZE};
  sli->func(sli, version, 8);
  sli->func(sli, &ppu->inidisp, PPU_SAVESTATE_REGS_SIZE);
  ppu_regs_replaced();   /* (a load replaces them; on a save this only costs the next lines their shortcuts) */
  /* The write counters must move on a load (it replaces VRAM and OAM
   * wholesale) and must NOT move on a save: rewind and run-ahead save every
   * few frames, and a host pairing "OAM was just uploaded" with what produced
   * it would take each snapshot for an upload. There is no direction flag,
   * so compare what the call left behind. */
  static uint16_t vram_before[0x8000], oam_before[0x100];
  static uint8_t high_before[0x20];
  static uint16_t cgram_before[0x100];
  memcpy(vram_before, ppu->vram, sizeof(vram_before));
  memcpy(cgram_before, ppu->cgram, sizeof(cgram_before));
  memcpy(oam_before, ppu->oam, sizeof(oam_before));
  memcpy(high_before, ppu->highOam, sizeof(high_before));
  sli->func(sli, &ppu->cgram, PPU_SAVESTATE_MEM_SIZE);
  if (memcmp(vram_before, ppu->vram, sizeof(vram_before)) != 0) {
    ppu->vramWriteCount++;
    memset(ppu->vramDirty, 0xff, sizeof(ppu->vramDirty));
  }
  if (memcmp(oam_before, ppu->oam, sizeof(oam_before)) != 0 ||
      memcmp(high_before, ppu->highOam, sizeof(high_before)) != 0)
    ppu->oamWriteCount++;
  /* CGRAM is part of the block: whatever is keyed by the counter is stale
   * after a load that changed it. Not on a save, nor on the validation walk
   * a snapshot load makes before it touches the machine (snapshot_check_guest
   * walks the live Ppu with a reader that stores nothing). */
  if (memcmp(cgram_before, ppu->cgram, sizeof(cgram_before)) != 0)
    ppu->cgramWriteCount++;
}

#define PPU_PORT_FIELDS(F) \
  F(vramPointer) F(vramReadBuffer) F(vramIncrementOnHigh) F(vramRemapMode) \
  F(vramIncrement) F(cgramPointer) F(cgramSecondWrite) F(cgramBuffer) \
  F(scrollPrev) F(scrollPrev2) F(m7prev) F(mosaicStartLine) \
  F(m7startX) F(m7startY) F(hCount) F(vCount) F(hCountSecond) \
  F(vCountSecond) F(countersLatched) F(timeOver) F(rangeOver) F(evenFrame) \
  F(frameOverscan) F(frameInterlace)

void ppu_rb_residue_get(const Ppu *ppu, PpuRollbackResidue *out) {
  if (!ppu || !out)
    return;
  memset(out, 0, sizeof(*out));
#define GET_PORT(field) out->field = ppu->field;
  PPU_PORT_FIELDS(GET_PORT)
#undef GET_PORT
  out->oamAdr = ppu->oamAdr;
  out->oamInHigh = ppu->oamInHigh ? 1u : 0u;
  out->oamSecondWrite = ppu->oamSecondWrite ? 1u : 0u;
  out->oamBuffer = ppu->oamBuffer;
}

void ppu_rb_residue_set(Ppu *ppu, const PpuRollbackResidue *in) {
  if (!ppu || !in)
    return;
#define SET_PORT(field) ppu->field = in->field;
  PPU_PORT_FIELDS(SET_PORT)
#undef SET_PORT
  ppu->oamAdr = in->oamAdr;
  ppu->oamInHigh = in->oamInHigh != 0u;
  ppu->oamSecondWrite = in->oamSecondWrite != 0u;
  ppu->oamBuffer = in->oamBuffer;
}
#undef PPU_PORT_FIELDS

// Debug layer isolation: SNESRECOMP_LAYER_MASK is a bitmask of layers to keep
// (bit0=BG1 .. bit3=BG4, bit4=OBJ). Host-only render filter — never serialized,
// never affects guest state. Unset/0xff = all layers (normal).
uint8_t g_snes_ppu_dbg_layer_mask = 0xff;

void PpuBeginDrawing(Ppu *ppu, uint8_t *pixels, size_t pitch, uint32_t render_flags) {
  static bool mask_init;
  if (!mask_init) {
    mask_init = true;
    const char *m = getenv("SNESRECOMP_LAYER_MASK");
    if (m && *m)
      g_snes_ppu_dbg_layer_mask = (uint8_t)strtoul(m, NULL, 0);
  }
  ppu->renderPitch = (uint)pitch;
  ppu->renderBuffer = pixels;
  ppu->renderFlags = render_flags;
}

void PpuClearOverlayCaptures(Ppu *ppu) {
  memset(ppu->overlayCaptures, 0, sizeof(ppu->overlayCaptures));
}

void PpuClearOverlayBindings(Ppu *ppu) {
  memset(ppu->overlayRenderBuffer, 0, sizeof(ppu->overlayRenderBuffer));
  memset(ppu->overlayRenderPitch, 0, sizeof(ppu->overlayRenderPitch));
  PpuClearOverlayCaptures(ppu);
}

bool PpuBindOverlaySurface(Ppu *ppu, PpuOverlaySource source,
                           uint8_t *pixels, size_t pitch) {
  if ((unsigned)source >= kPpuOverlaySource_Count ||
      (pixels && (!pitch || pitch % sizeof(uint32_t) != 0 ||
                  pitch / sizeof(uint32_t) != kPpuXPixels)))
    return false;
  ppu->overlayRenderBuffer[source] = pixels;
  ppu->overlayRenderPitch[source] = pixels ? (uint32_t)pitch : 0;
  if (!pixels)
    memset(&ppu->overlayCaptures[source], 0,
           sizeof(ppu->overlayCaptures[source]));
  return true;
}

bool PpuSetOverlayCapture(Ppu *ppu, PpuOverlaySource source,
                          int x, int y, int width, int height, uint8_t flags) {
  if ((unsigned)source >= kPpuOverlaySource_Count || width <= 0 || height <= 0)
    return false;
  int64_t requested_x1 = (int64_t)x + width;
  int64_t requested_y1 = (int64_t)y + height;
  int x0 = IntMax(x, 0);
  int x1 = requested_x1 < kPpuXPixels ? (int)requested_x1 : kPpuXPixels;
  int y0 = IntMax(y, 0);
  int y1 = requested_y1 < 240 ? (int)requested_y1 : 240;
  if (x1 <= x0 || y1 <= y0)
    return false;
  PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
  capture->x0 = (int16_t)x0;
  capture->x1 = (int16_t)x1;
  capture->y0 = (int16_t)y0;
  capture->y1 = (int16_t)y1;
  capture->flags = flags & kPpuOverlayFlag_RemoveFromGame;
  capture->oamFirst = 0;
  capture->oamCount = source == kPpuOverlaySource_Obj ? 128 : 0;
  return true;
}

bool PpuSetOverlayOamRange(Ppu *ppu, uint8_t first, uint8_t count) {
  PpuOverlayCapture *capture =
      &ppu->overlayCaptures[kPpuOverlaySource_Obj];
  if (first >= 128 || !count || count > 128 - first ||
      capture->x1 <= capture->x0 || capture->y1 <= capture->y0)
    return false;
  capture->oamFirst = first;
  capture->oamCount = count;
  return true;
}

bool ppu_checkOverscan(Ppu* ppu) {
  // called at (0,225)
  ppu->frameOverscan = PPU_overscan(ppu); // set if we have a overscan-frame
  return ppu->frameOverscan;
}

void ppu_handleVblank(Ppu* ppu) {
  // called either right after ppu_checkOverscan at (0,225), or at (0,240)
  if(!PPU_forcedBlank(ppu)) {
    ppu->oamAdr = ppu->oamaddl;
    ppu->oamInHigh = ppu->oamaddh & 1;
    ppu->oamSecondWrite = false;
  }
  ppu->frameInterlace = PPU_interlace(ppu); // set if we have a interlaced frame
}

static inline void ClearBackdrop(PpuPixelPrioBufs *buf) {
  for (size_t i = 0; i < kPpuXPixels; i += 4)
    *(uint64*)&buf->data[i] = 0x0500050005000500;
}

/* Frame of the last OAM ring snapshot; see the note in ppu_runLine. Debug
 * instrumentation only -- it never affects rendering. */
static int s_oam_snap_frame = -1;

/* PPU register write journal -- see ppu.h. */
#ifndef PPU_WLOG_CAP
#define PPU_WLOG_CAP (1u << 17)
#endif
static PpuWlogEntry s_wlog[PPU_WLOG_CAP];
static uint32_t s_wlog_head;          /* total entries ever written */
static int s_wlog_line = kPpuWlogPreRaster;
static uint32_t s_wlog_line_frame = 0xffffffffu;
uint8_t g_ppu_wlog_src = kPpuWlogCpu;

void ppu_wlog_note_reg(uint16_t reg, uint8_t val) {
  if(s_guest_scope)return;
  const uint32_t frame = (uint32_t)snes_frame_counter;
  PpuWlogEntry *e = &s_wlog[s_wlog_head++ & (PPU_WLOG_CAP - 1)];
  e->frame = frame;
  /* The line cursor belongs to the frame whose raster set it; the first
   * writes of a new frame's raster (HDMA for line 0) come before any
   * ppu_runLine of that frame. */
  e->line = (int16_t)(frame == s_wlog_line_frame ? s_wlog_line : 0);
  e->reg = reg;
  e->val = val;
  e->src = g_ppu_wlog_src;
}

void ppu_wlog_position(uint32_t *frame, int16_t *line) {
  const uint32_t f = (uint32_t)snes_frame_counter;
  if (frame) *frame = f;
  if (line) *line = (int16_t)(f == s_wlog_line_frame ? s_wlog_line : 0);
}

static void ppu_wlog_note(uint8_t adr, uint8_t val) {
  if (adr == 0x04 || adr == 0x18 || adr == 0x19 || adr == 0x22 || adr > 0x33)
    return;
  ppu_wlog_note_reg((uint16_t)(0x2100u + adr), val);
}

int ppu_wlog_collect(uint32_t frame, PpuWlogEntry *out, int cap, int *lost) {
  const uint32_t n = s_wlog_head < PPU_WLOG_CAP ? s_wlog_head : PPU_WLOG_CAP;
  const uint32_t first = s_wlog_head - n;
  int count = 0;
  if (lost) {
    /* The oldest surviving entry is already inside the requested window:
     * part of it may have been evicted. */
    const PpuWlogEntry *o = &s_wlog[first & (PPU_WLOG_CAP - 1)];
    *lost = n == PPU_WLOG_CAP &&
            (o->frame > frame - 1u ||
             (o->frame == frame - 1u && o->line >= kPpuWlogPreRaster) ||
             o->frame == frame);
  }
  for (uint32_t i = first; i != s_wlog_head && count < cap; i++) {
    const PpuWlogEntry *e = &s_wlog[i & (PPU_WLOG_CAP - 1)];
    if (e->frame == frame - 1u && e->line >= kPpuWlogPreRaster) {
      out[count] = *e;
      out[count].frame = frame;
      out[count].line = -1;
      count++;
    } else if (e->frame == frame && e->line < kPpuWlogPreRaster) {
      out[count++] = *e;
    }
  }
  return count;
}

/* BG modes the optimized line renderer implements. PpuDrawWholeLine knows
 * modes 0-3 and treats everything else as mode 7, so a mode 4/5/6 screen
 * (8bpp with offset-per-tile, and the two 512-pixel hi-res modes) came out
 * as mode-7 garbage (a mode 5 menu with hi-res text over a 4bpp background
 * showed up as vertical colour stripes). Those modes take the
 * compatibility renderer's scanline until the optimized one grows them;
 * it samples the main screen from the odd hi-res column, as it always did
 * with NewRenderer=0. Regression: tests/ppu/ppu_hires_mode_test.c. */
static bool PpuOptimizedRendererHandlesMode(uint mode) {
  return mode <= 3 || mode == 7;
}

static void PpuUpdateMosaicTable(Ppu *ppu) {
  if (PPU_mosaicSize(ppu) != ppu->lastMosaicModulo) {
    int mod = PPU_mosaicSize(ppu);
    ppu->lastMosaicModulo = mod;
    for (int i = 0, j = 0; i < countof(ppu->mosaicModulo); i++) {
      ppu->mosaicModulo[i] = i - j;
      j = (j + 1 == mod ? 0 : j + 1);
    }
  }
}

static void PpuPrepareMosaic(Ppu *ppu) {
  PpuUpdateMosaicTable(ppu);
  ppu->mosaicStartLine = 1;
}

static void PpuDrawVisibleLine(Ppu *ppu, int line, bool pixels, bool live) {
  PPU_T0_DECL
  /* Frame-model and detached callers can start directly on a visible line. */
  PpuUpdateMosaicTable(ppu);
  // Cache the brightness computation.
  if (PPU_brightness(ppu) != ppu->lastBrightnessMult) {
    uint8_t ppu_brightness = PPU_brightness(ppu);
    ppu->lastBrightnessMult = ppu_brightness;
    for (int i = 0; i < 32; i++)
      ppu->brightnessMultHalf[i * 2] = ppu->brightnessMultHalf[i * 2 + 1] = ppu->brightnessMult[i] =
      ppu_brightness_level((unsigned)i, ppu_brightness);
    memset(&ppu->brightnessMult[32], ppu->brightnessMult[31], 31);
  }

  /* A line evaluated without pixels (the RDP-drawn lines of a host that
   * renders sprites itself) needs only what the evaluation leaves in guest
   * state: the range/time-over flags and whether the line has sprites. The
   * sprite buffer is not read before the next line clears it, so skip
   * filling it -- unless a host overlay capture or extra objects read it. */
  const bool counts_only = !pixels && !ppu->overlayRenderBuffer[kPpuOverlaySource_Obj] &&
                           !ppu->extraObjectCount;
  if (!counts_only) ClearBackdrop(&ppu->objBuffer);
  if (ppu->overlayRenderBuffer[kPpuOverlaySource_Obj])
    memset(&ppu->overlayBuffers[kPpuOverlaySource_Obj], 0,
           sizeof(ppu->overlayBuffers[kPpuOverlaySource_Obj]));
  ppu->lineHasSprites = !PPU_forcedBlank(ppu) && ppu_evaluateSprites(ppu, line - 1, counts_only);

  if (!pixels) return;

  if ((ppu->renderFlags & kPpuRenderFlags_NewRenderer) &&
      !(PPU_mode(ppu) == 7 && (PPU_m7extBg(ppu) || PPU_directColor(ppu))) &&
      PpuOptimizedRendererHandlesMode(PPU_mode(ppu))) {
    if (live)
      debug_server_on_ppu_line_drawn(line, 1, ppu->bgmode);
    PPU_T0; PpuDrawWholeLine(ppu, line); PPU_ACC(g_ppu_sec_line_ms);
#ifdef SNESRECOMP_INTERP_PROFILE
    if (!s_detached_line_depth) g_ppu_sec_line_n++;
#endif
  } else {
    if (live)
      debug_server_on_ppu_line_drawn(line, 0, ppu->bgmode);
    ppu_draw_whole_line_legacy(ppu, line);
  }
}

void PpuDrawDetachedLine(Ppu *ppu, int line) {
  if (!ppu || (g_snes && ppu == g_snes->ppu) || line < 0 || line > 240)
    return;
  if (line == 0) {
    PpuPrepareMosaic(ppu);
    return;
  }
  if (!ppu->renderBuffer) return;
  const bool range_over = ppu->rangeOver, time_over = ppu->timeOver;
  ++s_detached_line_depth;
  PpuDrawVisibleLine(ppu, line, true, false);
  --s_detached_line_depth;
  ppu->rangeOver = range_over;
  ppu->timeOver = time_over;
}

static uint32_t s_line_state_frame = ~0u;   /* the frame PpuRunLineJob last ran a live line of */
static void PpuRunLineJob(Ppu* ppu, int line, bool pixels, bool live) {
  /* Writes from here to the next ppu_runLine land on line + 1; no register
   * write happens inside a line's render. */
  if (live) {
    s_line_state_frame = (uint32_t)snes_frame_counter;
    s_wlog_line = line + 1;
    s_wlog_line_frame = (uint32_t)snes_frame_counter;
    /* Per-line HDMA state must be captured here, not at end-of-frame: games can
     * rewrite windows and scroll registers before every scanline. */
    debug_server_on_ppu_line(line);
    /* Snapshot the OAM the scanline renderer is about to consume, once per
     * frame, on whichever line the host actually starts with.
     *
     * This used to sit inside the line == 0 block, which silently disabled it
     * for every frame-model host: those render the visible field as lines
     * 1..224 and never pass line 0 at all. The ring therefore stayed empty
     * forever and oam_render_get answered {"count":0,"snaps":[]} -- "no
     * sprites recorded" -- for a screen full of sprites. An instrument that
     * reports nothing is indistinguishable from a subsystem that did nothing,
     * which is the most expensive way for a probe to fail. */
    if (s_oam_snap_frame != snes_frame_counter) {
      s_oam_snap_frame = snes_frame_counter;
      debug_server_on_oam_render();
    }
  }
  /* Snapshot the OAM the scanline renderer is about to consume, once per
   * frame, on whichever line the host actually starts with.
   *
   * This used to sit inside the line == 0 block, which silently disabled it
   * for every frame-model host: those render the visible field as lines
   * 1..224 and never pass line 0 at all. The ring therefore stayed empty
   * forever and oam_render_get answered {"count":0,"snaps":[]} -- "no
   * sprites recorded" -- for a screen full of sprites. An instrument that
   * reports nothing is indistinguishable from a subsystem that did nothing,
   * which is the most expensive way for a probe to fail. */
  if (live && s_oam_snap_frame != snes_frame_counter) {
    s_oam_snap_frame = snes_frame_counter;
    debug_server_on_oam_render();
  }
  if(line == 0) {
    PpuPrepareMosaic(ppu);
    // pre-render line
    // TODO: this now happens halfway into the first line
    ppu->rangeOver = false;
    ppu->timeOver = false;
    ppu->evenFrame = !ppu->evenFrame;
  } else {
    PpuDrawVisibleLine(ppu, line, pixels, live);
  }
}

void ppu_runLine(Ppu* ppu, int line) {
  PpuRunLineJob(ppu, line, true, true);
}

#ifndef SNESRECOMP_LINE_STATE_FAST
#define SNESRECOMP_LINE_STATE_FAST 1   /* 0: every state-only line through PpuRunLineJob (the reference) */
#endif
static bool ppu_lineStateFast(Ppu *ppu, int line);
#ifdef SNESRECOMP_SPR_LINES_CHECK
extern unsigned long g_ppu_spr_lines_checked;
static bool ppu_evaluateSpritesSlow(Ppu* ppu, int line, bool counts_only);
#endif
void ppu_runLineState(Ppu* ppu, int line) {
#if SNESRECOMP_LINE_STATE_FAST
  if (ppu_lineStateFast(ppu, line)) return;
#endif
  PpuRunLineJob(ppu, line, false, true);
}

void ppu_drawCapturedLine(Ppu* ppu, int line, bool pixels) {
  PpuRunLineJob(ppu, line, pixels, false);
}

typedef struct PpuWindows {
  int16 edges[6];   // up to five spans
  uint8 nr;
  uint8 bits;
} PpuWindows;

static void PpuWindows_Clear(PpuWindows *win) {
  win->edges[0] = 0;
  win->edges[1] = 256;
  win->nr = 1;
  win->bits = 0;
}

static void PpuWindows_Calc(PpuWindows *win, Ppu *ppu, uint layer, int y) {
  // Evaluate which spans to render based on the window settings.
  // There are at most 5 windows.
  // Algorithm from Snes9x
  uint32 winflags = GET_WINDOW_FLAGS(ppu, layer);
  uint nr = 1;
  win->edges[0] = 0;
  win->edges[1] = 256;
  uint i, j;
  int t;
  int w1l = ppu->window1left, w1r = ppu->window1right;
  int w2l = ppu->window2left, w2r = ppu->window2right;
  bool w1_ena = (winflags & kWindow1Enabled) && w1l <= w1r;
  if (w1_ena) {
    if (w1l > win->edges[0]) {
      win->edges[nr] = w1l;
      win->edges[++nr] = 256;
    }
    if (w1r + 1 < 256) {
      win->edges[nr] = w1r + 1;
      win->edges[++nr] = 256;
    }
  }
  bool w2_ena = (winflags & kWindow2Enabled) && w2l <= w2r;
  if (w2_ena) {
    for (i = 0; i <= nr && (t = w2l) != win->edges[i]; i++) {
      if (t < win->edges[i]) {
        for (j = nr++; j >= i; j--)
          win->edges[j + 1] = win->edges[j];
        win->edges[i] = t;
        break;
      }
    }
    for (; i <= nr && (t = w2r + 1) != win->edges[i]; i++) {
      if (t < win->edges[i]) {
        for (j = nr++; j >= i; j--)
          win->edges[j + 1] = win->edges[j];
        win->edges[i] = t;
        break;
      }
    }
  }
  win->nr = nr;
  // get a bitmap of how regions map to windows
  uint8 w1_bits = 0, w2_bits = 0;
  if (w1_ena) {
    for (i = 0; win->edges[i] != w1l; i++);
    for (j = i; win->edges[j] != w1r + 1; j++);
    w1_bits = ((1 << (j - i)) - 1) << i;
  }
  if ((winflags & (kWindow1Enabled | kWindow1Inversed)) == (kWindow1Enabled | kWindow1Inversed))
    w1_bits = ~w1_bits;
  if (w2_ena) {
    for (i = 0; win->edges[i] != w2l; i++);
    for (j = i; win->edges[j] != w2r + 1; j++);
    w2_bits = ((1 << (j - i)) - 1) << i;
  }
  if ((winflags & (kWindow2Enabled | kWindow2Inversed)) == (kWindow2Enabled | kWindow2Inversed))
    w2_bits = ~w2_bits;
  if ((winflags & (kWindow1Enabled | kWindow2Enabled)) ==
      (kWindow1Enabled | kWindow2Enabled)) {
    switch ((ppu->wbgobjlog >> (layer * 2)) & 3) {
      case 0: win->bits = w1_bits | w2_bits; break;
      case 1: win->bits = w1_bits & w2_bits; break;
      case 2: win->bits = w1_bits ^ w2_bits; break;
      case 3: win->bits = (uint8)~(w1_bits ^ w2_bits); break;
    }
  } else {
    win->bits = w1_bits | w2_bits;
  }
  if (!s_detached_line_depth)
    debug_server_on_ppu_window(y, (int)layer, win->edges, win->nr, win->bits);
}

// Draw a whole line of a 4bpp background layer into bgBuffers
static void PpuDrawBackground_4bpp(Ppu *ppu, PpuPixelPrioBufs *dstbuf,
                                   uint y, bool sub, uint layer,
                                   PpuZbufType zhi, PpuZbufType zlo) {
#define DO_PIXEL(i) do { \
  pixel = (bits >> i) & 1 | (bits >> (7 + i)) & 2 | (bits >> (14 + i)) & 4 | (bits >> (21 + i)) & 8; \
  if ((bits & (0x01010101 << i)) && z > dstz[i]) dstz[i] = z + pixel; } while (0)
#define DO_PIXEL_HFLIP(i) do { \
  pixel = (bits >> (7 - i)) & 1 | (bits >> (14 - i)) & 2 | (bits >> (21 - i)) & 4 | (bits >> (28 - i)) & 8; \
  if ((bits & (0x80808080 >> i)) && z > dstz[i]) dstz[i] = z + pixel; } while (0)
#define READ_BITS(ta, tile) (addr = &PpuRenderVram(ppu)[((ta) + (tile) * 16) & 0x7fff], addr[0] | addr[8] << 16)
  enum { kPaletteShift = 6 };
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;  // layer is completely hidden
  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer) ? PpuWindows_Calc(&win, ppu, layer, y) : PpuWindows_Clear(&win);
  y += ppu->vScroll[layer];
  int sc_offs = PPU_bgTilemapAdr(ppu, layer) + (((y >> 3) & 0x1f) << 5);
  if ((y & 0x100) && PPU_bgTilemapHigher(ppu, layer))
    sc_offs += PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;
  const uint16 *tps[2] = {
    &PpuRenderVram(ppu)[sc_offs & 0x7fff],
    &PpuRenderVram(ppu)[sc_offs + (PPU_bgTilemapWider(ppu, layer) ? 0x400 : 0) & 0x7fff]
  };
  int tileadr = PPU_bgTileAdr(ppu, layer), pixel;
  int tileadr1 = tileadr + 7 - (y & 0x7), tileadr0 = tileadr + (y & 0x7);
  const uint16 *addr;
  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;  // layer is disabled for this window part
    uint x = win.edges[windex] + ppu->hScroll[layer];
    uint w = win.edges[windex + 1] - win.edges[windex];
    PpuZbufType *dstz = dstbuf->data + win.edges[windex];
    const uint16 *tp = tps[x >> 8 & 1] + ((x >> 3) & 0x1f);
    const uint16 *tp_last = tps[x >> 8 & 1] + 31;
    const uint16 *tp_next = tps[(x >> 8 & 1) ^ 1];
#define NEXT_TP() if (tp != tp_last) tp += 1; else tp = tp_next, tp_next = tp_last - 31, tp_last = tp + 31;
    // Handle clipped pixels on left side
    if (x & 7) {
      int curw = IntMin(8 - (x & 7), w);
      w -= curw;
      uint32 tile = *tp;
      NEXT_TP();
      int ta = (tile & 0x8000) ? tileadr1 : tileadr0;
      PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      uint32 bits = READ_BITS(ta, tile & 0x3ff);
      if (bits) {
        z += ((tile & 0x1c00) >> kPaletteShift);
        if (tile & 0x4000) {
          bits >>= (x & 7), x += curw;
          do DO_PIXEL(0); while (bits >>= 1, dstz++, --curw);
        } else {
          bits <<= (x & 7), x += curw;
          do DO_PIXEL_HFLIP(0); while (bits <<= 1, dstz++, --curw);
        }
      } else {
        dstz += curw;
      }
    }
    // Handle full tiles in the middle
    while (w >= 8) {
      uint32 tile = *tp;
      NEXT_TP();
      int ta = (tile & 0x8000) ? tileadr1 : tileadr0;
      PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      uint32 bits = READ_BITS(ta, tile & 0x3ff);
      if (bits) {
        z += ((tile & 0x1c00) >> kPaletteShift);
        if (tile & 0x4000) {
          DO_PIXEL(0); DO_PIXEL(1); DO_PIXEL(2); DO_PIXEL(3);
          DO_PIXEL(4); DO_PIXEL(5); DO_PIXEL(6); DO_PIXEL(7);
        } else {
          DO_PIXEL_HFLIP(0); DO_PIXEL_HFLIP(1); DO_PIXEL_HFLIP(2); DO_PIXEL_HFLIP(3);
          DO_PIXEL_HFLIP(4); DO_PIXEL_HFLIP(5); DO_PIXEL_HFLIP(6); DO_PIXEL_HFLIP(7);
        }
      }
      dstz += 8, w -= 8;
    }
    // Handle remaining clipped part
    if (w) {
      uint32 tile = *tp;
      int ta = (tile & 0x8000) ? tileadr1 : tileadr0;
      PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      uint32 bits = READ_BITS(ta, tile & 0x3ff);
      if (bits) {
        z += ((tile & 0x1c00) >> kPaletteShift);
        if (tile & 0x4000) {
          do DO_PIXEL(0); while (bits >>= 1, dstz++, --w);
        } else {
          do DO_PIXEL_HFLIP(0); while (bits <<= 1, dstz++, --w);
        }
      }
    }
  }
#undef READ_BITS
#undef DO_PIXEL
#undef DO_PIXEL_HFLIP
}

/* Draw an 8bpp tiled background (mode 3/4 BG1).  The original renderer only
 * implemented mode 1's 4bpp/2bpp layers and treated every other mode as mode
 * 7.  Super FX games commonly DMA their planar framebuffer into a mode-3 BG1,
 * so that fallback interpreted perfectly valid tile data as a mode-7 bitmap.
 * The default scalar implementation is the reference for 8x8/16x16 tiles.
 * The build-selected HLE resolves map/character/plane reads once per span
 * ending at an 8-pixel source boundary. All state is local to this call. */
static void PpuDrawBackground_8bpp(Ppu *ppu, uint y, bool sub, uint layer,
                                  PpuZbufType zhi, PpuZbufType zlo) {
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;

  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer)
      ? PpuWindows_Calc(&win, ppu, layer, y)
      : PpuWindows_Clear(&win);

  const bool big = PPU_bigTiles(ppu, layer) != 0;
  const unsigned tile_shift = big ? 4 : 3;
  const unsigned page_shift = tile_shift + 5;
  const unsigned tile_mask = (1u << tile_shift) - 1u;
  const int tileadr = PPU_bgTileAdr(ppu, layer);
  const int mapadr = PPU_bgTilemapAdr(ppu, layer);
  const int sy = (int)y + ppu->vScroll[layer];

  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;
    const int left = win.edges[windex];
    const int right = win.edges[windex + 1];
    PpuZbufType *dstz = ppu->bgBuffers[sub].data + left;

    for (int screen_x = left; screen_x < right;) {
      const int sx = screen_x + ppu->hScroll[layer];
      int sc = mapadr + (((sy >> tile_shift) & 31) << 5);
      if (((sy >> page_shift) & 1) && PPU_bgTilemapHigher(ppu, layer))
        sc += PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;
      if (((sx >> page_shift) & 1) && PPU_bgTilemapWider(ppu, layer))
        sc += 0x400;
      sc += (sx >> tile_shift) & 31;

      uint16 tile = PpuRenderVram(ppu)[sc & 0x7fff];
      unsigned px = (unsigned)sx & tile_mask;
      unsigned py = (unsigned)sy & tile_mask;
      if (tile & 0x4000) px = tile_mask - px;
      if (tile & 0x8000) py = tile_mask - py;

      unsigned character = tile & 0x3ff;
      if (big)
        character = (character + (px >> 3) + ((py >> 3) << 4)) & 0x3ff;
      const unsigned row = py & 7;
      const unsigned bit = 7 - (px & 7);
      const unsigned addr = (tileadr + character * 32 + row) & 0x7fff;
      const uint16 p01 = PpuRenderVram(ppu)[addr];
      const uint16 p23 = PpuRenderVram(ppu)[(addr + 8) & 0x7fff];
      const uint16 p45 = PpuRenderVram(ppu)[(addr + 16) & 0x7fff];
      const uint16 p67 = PpuRenderVram(ppu)[(addr + 24) & 0x7fff];
#if SNESRECOMP_PPU_8BPP_HLE
      /* A 16x16 tile can select a different character at its midpoint;
       * windows can clip either end. */
      unsigned width = 8 - ((unsigned)sx & 7);
      if (width > (unsigned)(right - screen_x))
        width = (unsigned)(right - screen_x);
      const PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      for (unsigned i = 0; i < width; i++) {
        const unsigned b = (tile & 0x4000) ? bit + i : bit - i;
        const unsigned pixel =
            ((p01 >> b) & 1) | (((p01 >> (b + 8)) & 1) << 1) |
            (((p23 >> b) & 1) << 2) | (((p23 >> (b + 8)) & 1) << 3) |
            (((p45 >> b) & 1) << 4) | (((p45 >> (b + 8)) & 1) << 5) |
            (((p67 >> b) & 1) << 6) | (((p67 >> (b + 8)) & 1) << 7);
        if (pixel && z > dstz[i])
          dstz[i] = z + pixel;
      }
      screen_x += (int)width;
      dstz += width;
#else
      const unsigned pixel =
          ((p01 >> bit) & 1) | (((p01 >> (bit + 8)) & 1) << 1) |
          (((p23 >> bit) & 1) << 2) | (((p23 >> (bit + 8)) & 1) << 3) |
          (((p45 >> bit) & 1) << 4) | (((p45 >> (bit + 8)) & 1) << 5) |
          (((p67 >> bit) & 1) << 6) | (((p67 >> (bit + 8)) & 1) << 7);
      const PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      if (pixel && z > *dstz)
        *dstz = z + pixel;
      screen_x++;
      dstz++;
#endif
    }
  }
}

/* Scalar renderer for 16x16-tile backgrounds (BGMODE bits 4-7). The fast
 * mode-1 renderers assume 8x8 tiles and sample big-tile layers at the wrong
 * stride (Metal Warriors arms $F1 — big tiles on every BG — for its intro,
 * title logo, and dialogue portraits). Handles 2bpp and 4bpp, with optional
 * mosaic; 256 scalar pixels per line is negligible next to the fast paths. */
static void PpuDrawBackgroundBig(Ppu *ppu, PpuPixelPrioBufs *dstbuf, uint y,
                                 bool sub, uint layer, int bpp,
                                 PpuZbufType zhi, PpuZbufType zlo,
                                 bool mosaic) {
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;
  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer) ? PpuWindows_Calc(&win, ppu, layer, y)
                                      : PpuWindows_Clear(&win);
  const int sy = (int)(mosaic ? ppu->mosaicModulo[y] : y) + ppu->vScroll[layer];
  const int tileadr = PPU_bgTileAdr(ppu, layer);
  const int words = (bpp == 4) ? 16 : 8;          /* vram words per 8x8 char */
  const unsigned pal_shift = (bpp == 4) ? 6 : 8;

  int sc_row = PPU_bgTilemapAdr(ppu, layer) + (((sy >> 4) & 31) << 5);
  if (((sy >> 9) & 1) && PPU_bgTilemapHigher(ppu, layer))
    sc_row += PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;

  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;
    const int left = win.edges[windex];
    const int right = win.edges[windex + 1];
    PpuZbufType *dstz = dstbuf->data + left;
    for (int screen_x = left; screen_x < right; screen_x++, dstz++) {
      const int mx = mosaic ? ppu->mosaicModulo[screen_x] : screen_x;
      const int sx = mx + ppu->hScroll[layer];
      int sc = sc_row;
      if (((sx >> 9) & 1) && PPU_bgTilemapWider(ppu, layer))
        sc += 0x400;
      sc += (sx >> 4) & 31;
      uint16 tile = PpuRenderVram(ppu)[sc & 0x7fff];
      unsigned px = (unsigned)sx & 15, py = (unsigned)sy & 15;
      if (tile & 0x4000) px = 15 - px;
      if (tile & 0x8000) py = 15 - py;
      const unsigned character =
          ((tile & 0x3ff) + (px >> 3) + ((py >> 3) << 4)) & 0x3ff;
      const unsigned addr = (tileadr + character * words + (py & 7)) & 0x7fff;
      const unsigned bit = 7 - (px & 7);
      const uint16 p01 = PpuRenderVram(ppu)[addr];
      unsigned pixel = ((p01 >> bit) & 1) | (((p01 >> (8 + bit)) & 1) << 1);
      if (bpp == 4) {
        const uint16 p23 = PpuRenderVram(ppu)[(addr + 8) & 0x7fff];
        pixel |= (((p23 >> bit) & 1) << 2) | (((p23 >> (8 + bit)) & 1) << 3);
      }
      const PpuZbufType z =
          ((tile & 0x2000) ? zhi : zlo) + ((tile & 0x1c00) >> pal_shift);
      if (pixel && z > *dstz)
        *dstz = z + (PpuZbufType)pixel;
    }
  }
}

static uint16 PpuReadTilemapEntry(Ppu *ppu, uint layer, int tx, int ty) {
  int addr = PPU_bgTilemapAdr(ppu, layer) + ((ty & 31) << 5) + (tx & 31);
  if (((ty >> 5) & 1) && PPU_bgTilemapHigher(ppu, layer))
    addr += PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;
  if (((tx >> 5) & 1) && PPU_bgTilemapWider(ppu, layer))
    addr += 0x400;
  return PpuRenderVram(ppu)[addr & 0x7fff];
}

/* Modes 2/4/6 use BG3's tilemap as per-column scroll overrides for the
 * displayed layers.  Mode 2 (the Star Fox attract/game perspective screens)
 * has separate horizontal and vertical rows: BG3VOFS-1 selects the horizontal
 * row and BG3VOFS+7 the vertical row.  Bit 13 enables BG1, bit 14 enables BG2.
 * The first visible tile column cannot be offset on hardware. */
static void PpuDrawBackground_4bpp_opt(Ppu *ppu, uint y, bool sub, uint layer,
                                      PpuZbufType zhi, PpuZbufType zlo) {
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;

  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer)
      ? PpuWindows_Calc(&win, ppu, layer, y)
      : PpuWindows_Clear(&win);

  const bool big = PPU_bigTiles(ppu, layer) != 0;
  const bool opt_big = PPU_bigTiles(ppu, 2) != 0;
  const unsigned tile_shift = big ? 4 : 3;
  const unsigned tile_mask = (1u << tile_shift) - 1u;
  const unsigned coord_mask = big ? 0x3ffu : 0x1ffu;
  const unsigned opt_shift = opt_big ? 4 : 3;
  const unsigned opt_coord_mask = opt_big ? 0x3ffu : 0x1ffu;
  const int tileadr = PPU_bgTileAdr(ppu, layer);
  const unsigned hscroll = ppu->hScroll[layer];
  const unsigned vscroll = ppu->vScroll[layer];
  const unsigned opt_hscroll = ppu->hScroll[2];
  const unsigned opt_vscroll = ppu->vScroll[2] - 1u;
  const int opt_hrow = (opt_vscroll & opt_coord_mask) >> opt_shift;
  const int opt_vrow = ((opt_vscroll + 8) & opt_coord_mask) >> opt_shift;
  const uint16 enable = (uint16)(0x2000u << layer);

  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;
    const int left = win.edges[windex];
    const int right = win.edges[windex + 1];
    PpuZbufType *dstz =
        ppu->bgBuffers[sub].data + left;
    /* OPT values apply to a rendered segment, not independently to every
     * screen pixel.  The selected horizontal offset determines where the
     * next eight-pixel source-tile boundary lies; only there does the PPU
     * fetch another BG3 offset-map entry. */
    for (int screen_x = left; screen_x < right;) {
      unsigned hoffset = hscroll;
      unsigned voffset = vscroll;
      if (screen_x < 8 - (int)(hscroll & 7)) {
        /* The SNES cannot apply OPT to the leftmost source-tile column. */
      } else {
        const unsigned opt_pos =
            (opt_hscroll + (unsigned)screen_x - 1) & opt_coord_mask;
        const int opt_x = opt_pos >> opt_shift;
        const uint16 hcell = PpuReadTilemapEntry(ppu, 2, opt_x, opt_hrow);
        const uint16 vcell = PpuReadTilemapEntry(ppu, 2, opt_x, opt_vrow);
        if (hcell & enable)
          hoffset = (hcell & ~7) | (hscroll & 7);
        if (vcell & enable)
          voffset = (uint16)(vcell + 1);
      }

      const unsigned sx =
          (hoffset + (unsigned)screen_x) & coord_mask;
      const unsigned sy = (voffset + y) & coord_mask;
      unsigned width = 8 - (sx & 7);
      if (width > (unsigned)(right - screen_x))
        width = right - screen_x;

      for (unsigned i = 0; i < width; i++, dstz++) {
        unsigned source_x = (sx + i) & coord_mask;
        uint16 tile = PpuReadTilemapEntry(
            ppu, layer, source_x >> tile_shift, sy >> tile_shift);
        unsigned px = source_x & tile_mask;
        unsigned py = sy & tile_mask;
        if (tile & 0x4000)
          px = tile_mask - px;
        if (tile & 0x8000)
          py = tile_mask - py;

        unsigned character = tile & 0x3ff;
        if (big)
          character =
              (character + (px >> 3) + ((py >> 3) << 4)) & 0x3ff;
        const unsigned addr =
            (tileadr + character * 16 + (py & 7)) & 0x7fff;
        const uint16 p01 = PpuRenderVram(ppu)[addr];
        const uint16 p23 = PpuRenderVram(ppu)[(addr + 8) & 0x7fff];
        const unsigned bit = 7 - (px & 7);
        const unsigned pixel =
            ((p01 >> bit) & 1) | (((p01 >> (bit + 8)) & 1) << 1) |
            (((p23 >> bit) & 1) << 2) |
            (((p23 >> (bit + 8)) & 1) << 3);
        const PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
        const uint8_t palette_pixel =
            pixel ? (uint8_t)(((tile & 0x1c00) >> 6) + pixel) : 0;
        if (palette_pixel && z > *dstz)
          *dstz = z + palette_pixel;
      }
      screen_x += width;
    }
  }
}

// Draw a whole line of a 2bpp background layer into bgBuffers
static void PpuDrawBackground_2bpp(Ppu *ppu, PpuPixelPrioBufs *dstbuf, uint y, bool sub, uint layer, PpuZbufType zhi, PpuZbufType zlo) {
#define DO_PIXEL(i) do { \
  pixel = (bits >> i) & 1 | (bits >> (7 + i)) & 2; \
  if (pixel && z > dstz[i]) dstz[i] = z + pixel; } while (0)
#define DO_PIXEL_HFLIP(i) do { \
  pixel = (bits >> (7 - i)) & 1 | (bits >> (14 - i)) & 2; \
  if (pixel && z > dstz[i]) dstz[i] = z + pixel; } while (0)
#define READ_BITS(ta, tile) (addr = &PpuRenderVram(ppu)[(ta) + (tile) * 8 & 0x7fff], addr[0])
  enum { kPaletteShift = 8 };
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;  // layer is completely hidden
  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer) ? PpuWindows_Calc(&win, ppu, layer, y) : PpuWindows_Clear(&win);
  y += ppu->vScroll[layer];
  int sc_offs = PPU_bgTilemapAdr(ppu, layer) + (((y >> 3) & 0x1f) << 5);
  if ((y & 0x100) && PPU_bgTilemapHigher(ppu, layer))
    sc_offs += PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;
  const uint16 *tps[2] = {
    &PpuRenderVram(ppu)[sc_offs & 0x7fff],
    &PpuRenderVram(ppu)[sc_offs + (PPU_bgTilemapWider(ppu, layer) ? 0x400 : 0) & 0x7fff]
  };
  int tileadr = PPU_bgTileAdr(ppu, layer), pixel;
  int tileadr1 = tileadr + 7 - (y & 0x7), tileadr0 = tileadr + (y & 0x7);

  const uint16 *addr;
  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;  // layer is disabled for this window part
    uint x = win.edges[windex] + ppu->hScroll[layer];
    uint w = win.edges[windex + 1] - win.edges[windex];
    PpuZbufType *dstz = dstbuf->data + win.edges[windex];
    const uint16 *tp = tps[x >> 8 & 1] + ((x >> 3) & 0x1f);
    const uint16 *tp_last = tps[x >> 8 & 1] + 31;
    const uint16 *tp_next = tps[(x >> 8 & 1) ^ 1];

#define NEXT_TP() if (tp != tp_last) tp += 1; else tp = tp_next, tp_next = tp_last - 31, tp_last = tp + 31;
    // Handle clipped pixels on left side
    if (x & 7) {
      int curw = IntMin(8 - (x & 7), w);
      w -= curw;
      uint32 tile = *tp;
      NEXT_TP();
      int ta = (tile & 0x8000) ? tileadr1 : tileadr0;
      PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      uint32 bits = READ_BITS(ta, tile & 0x3ff);
      if (bits) {
        z += ((tile & 0x1c00) >> kPaletteShift);
        if (tile & 0x4000) {
          bits >>= (x & 7), x += curw;
          do DO_PIXEL(0); while (bits >>= 1, dstz++, --curw);
        } else {
          bits <<= (x & 7), x += curw;
          do DO_PIXEL_HFLIP(0); while (bits <<= 1, dstz++, --curw);
        }
      } else {
        dstz += curw;
      }
    }
    // Handle full tiles in the middle
    while (w >= 8) {
      uint32 tile = *tp;
      NEXT_TP();
      int ta = (tile & 0x8000) ? tileadr1 : tileadr0;
      PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      uint32 bits = READ_BITS(ta, tile & 0x3ff);
      if (bits) {
        z += ((tile & 0x1c00) >> kPaletteShift);
        if (tile & 0x4000) {
          DO_PIXEL(0); DO_PIXEL(1); DO_PIXEL(2); DO_PIXEL(3);
          DO_PIXEL(4); DO_PIXEL(5); DO_PIXEL(6); DO_PIXEL(7);
        } else {
          DO_PIXEL_HFLIP(0); DO_PIXEL_HFLIP(1); DO_PIXEL_HFLIP(2); DO_PIXEL_HFLIP(3);
          DO_PIXEL_HFLIP(4); DO_PIXEL_HFLIP(5); DO_PIXEL_HFLIP(6); DO_PIXEL_HFLIP(7);
        }
      }
      dstz += 8, w -= 8;
    }
    // Handle remaining clipped part
    if (w) {
      uint32 tile = *tp;
      int ta = (tile & 0x8000) ? tileadr1 : tileadr0;
      PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      uint32 bits = READ_BITS(ta, tile & 0x3ff);
      if (bits) {
        z += ((tile & 0x1c00) >> kPaletteShift);
        if (tile & 0x4000) {
          do DO_PIXEL(0); while (bits >>= 1, dstz++, --w);
        } else {
          do DO_PIXEL_HFLIP(0); while (bits <<= 1, dstz++, --w);
        }
      }
    }
  }
#undef NEXT_TP
#undef READ_BITS
#undef DO_PIXEL
#undef DO_PIXEL_HFLIP
}


// Draw a whole line of a 4bpp background layer into bgBuffers, with mosaic applied
static void PpuDrawBackground_4bpp_mosaic(Ppu *ppu,
                                          PpuPixelPrioBufs *dstbuf, uint y,
                                          bool sub, uint layer,
                                          PpuZbufType zhi, PpuZbufType zlo) {
#define GET_PIXEL() pixel = (bits) & 1 | (bits >> 7) & 2 | (bits >> 14) & 4 | (bits >> 21) & 8
#define GET_PIXEL_HFLIP() pixel = (bits >> 7) & 1 | (bits >> 14) & 2 | (bits >> 21) & 4 | (bits >> 28) & 8
#define READ_BITS(ta, tile) (addr = &PpuRenderVram(ppu)[((ta) + (tile) * 16) & 0x7fff], addr[0] | addr[8] << 16)
  enum { kPaletteShift = 6 };
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;  // layer is completely hidden
  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer) ? PpuWindows_Calc(&win, ppu, layer, y) : PpuWindows_Clear(&win);
  y = ppu->mosaicModulo[y] + ppu->vScroll[layer];
  int sc_offs = PPU_bgTilemapAdr(ppu, layer) + (((y >> 3) & 0x1f) << 5);
  if ((y & 0x100) && PPU_bgTilemapHigher(ppu, layer))
    sc_offs += PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;
  const uint16 *tps[2] = {
    &PpuRenderVram(ppu)[sc_offs & 0x7fff],
    &PpuRenderVram(ppu)[sc_offs + (PPU_bgTilemapWider(ppu, layer) ? 0x400 : 0) & 0x7fff]
  };
  int tileadr = PPU_bgTileAdr(ppu, layer), pixel;
  int tileadr1 = tileadr + 7 - (y & 0x7), tileadr0 = tileadr + (y & 0x7);
  const uint16 *addr;
  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;  // layer is disabled for this window part
    int sx = win.edges[windex];
    if (win.edges[windex + 1] <= sx) continue;
    PpuZbufType *dstz = dstbuf->data + sx;
    PpuZbufType *dstz_end = dstbuf->data + win.edges[windex + 1];
    uint x = sx + ppu->hScroll[layer];
    const uint16 *tp = tps[x >> 8 & 1] + ((x >> 3) & 0x1f);
    const uint16 *tp_last = tps[x >> 8 & 1] + 31, *tp_next = tps[(x >> 8 & 1) ^ 1];
    x &= 7;
    int mosaic_size = PPU_mosaicSize(ppu);
    int w = mosaic_size - (sx - ppu->mosaicModulo[sx]);
    do {
      w = IntMin(w, dstz_end - dstz);
      uint32 tile = *tp;
      int ta = (tile & 0x8000) ? tileadr1 : tileadr0;
      PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      uint32 bits = READ_BITS(ta, tile & 0x3ff);
      if (tile & 0x4000) bits >>= x, GET_PIXEL(); else bits <<= x, GET_PIXEL_HFLIP();
      if (pixel) {
        pixel += ((tile & 0x1c00) >> kPaletteShift);
        int i = 0;
        do {
          if (z > dstz[i])
            dstz[i] = pixel + z;
        } while (++i != w);
      }
      dstz += w, x += w;
      for (; x >= 8; x -= 8)
        tp = (tp != tp_last) ? tp + 1 : tp_next;
      w = mosaic_size;
    } while (dstz_end - dstz != 0);
  }
#undef READ_BITS
#undef GET_PIXEL
#undef GET_PIXEL_HFLIP
}

static void PpuDrawBackground_4bpp_any(Ppu *ppu, PpuPixelPrioBufs *dstbuf,
                                          uint y, bool sub,
                                          uint layer, PpuZbufType zhi,
                                          PpuZbufType zlo, bool mosaic) {
  if (PPU_bigTiles(ppu, layer))
    PpuDrawBackgroundBig(ppu, dstbuf, y, sub, layer, 4, zhi, zlo, mosaic);
  else if (mosaic)
    PpuDrawBackground_4bpp_mosaic(ppu, dstbuf, y, sub,
                                  layer, zhi, zlo);
  else
    PpuDrawBackground_4bpp(ppu, dstbuf, y, sub, layer,
                           zhi, zlo);
}

static void PpuDrawBackground_2bpp_mosaic(Ppu *ppu, PpuPixelPrioBufs *dstbuf,
                                          int y, bool sub, uint layer,
                                          PpuZbufType zhi, PpuZbufType zlo);

static void PpuDrawBackground_2bpp_any(Ppu *ppu, PpuPixelPrioBufs *dstbuf,
                                          uint y, bool sub,
                                          uint layer, PpuZbufType zhi,
                                          PpuZbufType zlo, bool mosaic) {
  if (PPU_bigTiles(ppu, layer))
    PpuDrawBackgroundBig(ppu, dstbuf, y, sub, layer, 2, zhi, zlo, mosaic);
  else if (mosaic)
    PpuDrawBackground_2bpp_mosaic(ppu, dstbuf, y, sub, layer, zhi, zlo);
  else
    PpuDrawBackground_2bpp(ppu, dstbuf, y, sub, layer, zhi, zlo);
}

// Draw a whole line of a 2bpp background layer into bgBuffers, with mosaic applied
static void PpuDrawBackground_2bpp_mosaic(Ppu *ppu, PpuPixelPrioBufs *dstbuf, int y, bool sub, uint layer, PpuZbufType zhi, PpuZbufType zlo) {
#define GET_PIXEL() pixel = (bits) & 1 | (bits >> 7) & 2
#define GET_PIXEL_HFLIP() pixel = (bits >> 7) & 1 | (bits >> 14) & 2
#define READ_BITS(ta, tile) (addr = &PpuRenderVram(ppu)[((ta) + (tile) * 8) & 0x7fff], addr[0])
  enum { kPaletteShift = 8 };
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;  // layer is completely hidden
  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer) ? PpuWindows_Calc(&win, ppu, layer, y) : PpuWindows_Clear(&win);
  y = ppu->mosaicModulo[y] + ppu->vScroll[layer];
  int sc_offs = PPU_bgTilemapAdr(ppu, layer) + (((y >> 3) & 0x1f) << 5);
  if ((y & 0x100) && PPU_bgTilemapHigher(ppu, layer))
    sc_offs += PPU_bgTilemapWider(ppu, layer) ? 0x800 : 0x400;
  const uint16 *tps[2] = {
    &PpuRenderVram(ppu)[sc_offs & 0x7fff],
    &PpuRenderVram(ppu)[sc_offs + (PPU_bgTilemapWider(ppu, layer) ? 0x400 : 0) & 0x7fff]
  };
  int tileadr = PPU_bgTileAdr(ppu, layer), pixel;
  int tileadr1 = tileadr + 7 - (y & 0x7), tileadr0 = tileadr + (y & 0x7);
  const uint16 *addr;
  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;  // layer is disabled for this window part
    int sx = win.edges[windex];
    if (win.edges[windex + 1] <= sx) continue;
    PpuZbufType *dstz = dstbuf->data + sx;
    PpuZbufType *dstz_end = dstbuf->data + win.edges[windex + 1];
    uint x = sx + ppu->hScroll[layer];
    const uint16 *tp = tps[x >> 8 & 1] + ((x >> 3) & 0x1f);
    const uint16 *tp_last = tps[x >> 8 & 1] + 31, *tp_next = tps[(x >> 8 & 1) ^ 1];
    x &= 7;
    int mosaic_size = PPU_mosaicSize(ppu);
    int w = mosaic_size - (sx - ppu->mosaicModulo[sx]);
    do {
      w = IntMin(w, dstz_end - dstz);
      uint32 tile = *tp;
      int ta = (tile & 0x8000) ? tileadr1 : tileadr0;
      PpuZbufType z = (tile & 0x2000) ? zhi : zlo;
      uint32 bits = READ_BITS(ta, tile & 0x3ff);
      if (tile & 0x4000) bits >>= x, GET_PIXEL(); else bits <<= x, GET_PIXEL_HFLIP();
      if (pixel) {
        pixel += ((tile & 0x1c00) >> kPaletteShift);
        uint i = 0;
        do {
          if (z > dstz[i])
            dstz[i] = pixel + z;
        } while (++i != w);
      }
      dstz += w, x += w;
      for (; x >= 8; x -= 8)
        tp = (tp != tp_last) ? tp + 1 : tp_next;
      w = mosaic_size;
    } while (dstz_end - dstz != 0);
  }
#undef READ_BITS
#undef GET_PIXEL
#undef GET_PIXEL_HFLIP
}


// Assumes it's drawn on an empty backdrop
static void PpuDrawBackground_mode7(Ppu *ppu, PpuPixelPrioBufs *dstbuf, uint y, bool sub, PpuZbufType z) {
  int layer = 0;
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;  // layer is completely hidden
  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer) ? PpuWindows_Calc(&win, ppu, layer, y) : PpuWindows_Clear(&win);

  // expand 13-bit values to signed values
  int hScroll = ((int16_t)(ppu->m7matrix[6] << 3)) >> 3;
  int vScroll = ((int16_t)(ppu->m7matrix[7] << 3)) >> 3;
  int xCenter = ((int16_t)(ppu->m7matrix[4] << 3)) >> 3;
  int yCenter = ((int16_t)(ppu->m7matrix[5] << 3)) >> 3;
  int clippedH = hScroll - xCenter;
  int clippedV = vScroll - yCenter;
  clippedH = (clippedH & 0x2000) ? (clippedH | ~1023) : (clippedH & 1023);
  clippedV = (clippedV & 0x2000) ? (clippedV | ~1023) : (clippedV & 1023);
  uint8 mosaic_enabled = PPU_mosaicEnabled(ppu, 0);
  if (mosaic_enabled)
    y = ppu->mosaicModulo[y];
  uint32 ry = PPU_m7yFlip(ppu) ? 255 - y : y;
  uint32 m7startX = (ppu->m7matrix[0] * clippedH & ~63) + (ppu->m7matrix[1] * ry & ~63) +
    (ppu->m7matrix[1] * clippedV & ~63) + (xCenter << 8);
  uint32 m7startY = (ppu->m7matrix[2] * clippedH & ~63) + (ppu->m7matrix[3] * ry & ~63) +
    (ppu->m7matrix[3] * clippedV & ~63) + (yCenter << 8);
  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;  // layer is disabled for this window part
    int x = win.edges[windex], x2 = win.edges[windex + 1], tile;
    PpuZbufType *dstz = dstbuf->data + x;
    PpuZbufType *dstz_end = dstbuf->data + x2;
    uint32 rx = PPU_m7xFlip(ppu) ? 255 - x : x;
    uint32 xpos = m7startX + ppu->m7matrix[0] * rx;
    uint32 ypos = m7startY + ppu->m7matrix[2] * rx;
    uint32 dx = PPU_m7xFlip(ppu) ? -ppu->m7matrix[0] : ppu->m7matrix[0];
    uint32 dy = PPU_m7xFlip(ppu) ? -ppu->m7matrix[2] : ppu->m7matrix[2];
    uint32 outside_value = PPU_m7largeField(ppu) ? 0x3ffff : 0xffffffff;
    bool char_fill = PPU_m7charFill(ppu);
    if (mosaic_enabled) {
      int w = PPU_mosaicSize(ppu) - (x - ppu->mosaicModulo[x]);
      do {
        w = IntMin(w, dstz_end - dstz);
        if ((uint32)(xpos | ypos) > outside_value) {
          if (!char_fill)
            continue;
          tile = 0;
        } else {
          tile = PpuRenderVram(ppu)[(ypos >> 11 & 0x7f) * 128 + (xpos >> 11 & 0x7f)] & 0xff;
        }
        uint8 pixel = PpuRenderVram(ppu)[tile * 64 + (ypos >> 8 & 7) * 8 + (xpos >> 8 & 7)] >> 8;
        if (pixel) {
          int i = 0;
          do dstz[i] = pixel + z; while (++i != w);
        }
      } while (xpos += dx * w, ypos += dy * w, dstz += w, w = PPU_mosaicSize(ppu), dstz_end - dstz != 0);
    } else {
      do {
        if ((uint32)(xpos | ypos) > outside_value) {
          if (!char_fill)
            continue;
          tile = 0;
        } else {
          tile = PpuRenderVram(ppu)[(ypos >> 11 & 0x7f) * 128 + (xpos >> 11 & 0x7f)] & 0xff;
        }
        uint8 pixel = PpuRenderVram(ppu)[tile * 64 + (ypos >> 8 & 7) * 8 + (xpos >> 8 & 7)] >> 8;
        if (pixel)
          dstz[0] = pixel + z;
      } while (xpos += dx, ypos += dy, ++dstz != dstz_end);
    }
  }
}

static void PpuDrawSprites(Ppu *ppu, uint y, uint sub, bool clear_backdrop) {
  int layer = 4;
  if (!IS_SCREEN_ENABLED(ppu, sub, layer))
    return;  // layer is completely hidden
  PpuWindows win;
  IS_SCREEN_WINDOWED(ppu, sub, layer) ? PpuWindows_Calc(&win, ppu, layer, y) : PpuWindows_Clear(&win);
  for (size_t windex = 0; windex < win.nr; windex++) {
    if (win.bits & (1 << windex))
      continue;  // layer is disabled for this window part
    int left = win.edges[windex];
    int width = win.edges[windex + 1] - left;
    PpuZbufType *src = ppu->objBuffer.data + left;
    PpuZbufType *dst = ppu->bgBuffers[sub].data + left;
    if (clear_backdrop) {
      memcpy(dst, src, width * sizeof(uint16));
    } else {
      do {
        if (src[0] > dst[0])
          dst[0] = src[0];
      } while (src++, dst++, --width);
    }
  }
}

static bool PpuOverlayActiveOnLine(const Ppu *ppu, PpuOverlaySource source,
                                   int screen_y) {
  if ((unsigned)source >= kPpuOverlaySource_Count ||
      !ppu->overlayRenderBuffer[source] ||
      !ppu->overlayRenderPitch[source])
    return false;
  const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
  return capture->x1 > capture->x0 && capture->y1 > capture->y0 &&
         screen_y >= capture->y0 && screen_y < capture->y1;
}

static uint32 PpuOverlayColor(Ppu *ppu, PpuZbufType pixel) {
  /* Isolated layer buffers may contain the priority-only backdrop marker.
   * A zero palette index is still transparent for a captured BG/OBJ plane. */
  if (!(pixel & 0xff)) return 0;
  uint32 color = ppu->cgram[pixel & 0xff];
  return 0xff000000u |
      (uint32)ppu->brightnessMult[color & 0x1f] << 16 |
      (uint32)ppu->brightnessMult[(color >> 5) & 0x1f] << 8 |
      ppu->brightnessMult[(color >> 10) & 0x1f];
}

static void PpuClearOverlayRenderLine(Ppu *ppu, uint y) {
  if (y == 0) return;
  int screen_y = (int)y - 1;
  for (int source = 0; source < kPpuOverlaySource_Count; source++) {
    uint8_t *pixels = ppu->overlayRenderBuffer[source];
    uint32_t pitch = ppu->overlayRenderPitch[source];
    if (pixels && pitch)
      memset(pixels + (size_t)screen_y * pitch, 0, pitch);
  }
}

static void PpuWriteOverlayRenderLine(Ppu *ppu, PpuOverlaySource source,
                                      uint y) {
  if (y == 0) return;
  int screen_y = (int)y - 1;
  if (!PpuOverlayActiveOnLine(ppu, source, screen_y))
    return;

  uint32_t pitch = ppu->overlayRenderPitch[source];
  const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
  int x0 = capture->x0;
  int x1 = capture->x1;
  uint32 *dst = (uint32 *)(ppu->overlayRenderBuffer[source] +
                            (size_t)screen_y * pitch);
  const PpuZbufType *src = ppu->overlayBuffers[source].data;
  for (int x = x0; x < x1; x++)
    dst[x] = PpuOverlayColor(ppu, src[x]);
}

// Choose the destination priority buffer for a background layer. When the
// layer's overlay source is active on this line, draw it in isolation into a
// dedicated buffer (so it can be captured and optionally removed). Otherwise
// return the normal composition buffer, leaving the draw path byte-identical.
static PpuPixelPrioBufs *PpuBeginBackgroundOverlay(Ppu *ppu, uint y,
                                                   bool sub, uint layer) {
  int screen_y = (int)y - 1;
  PpuOverlaySource source = (PpuOverlaySource)layer;
  if (!PpuOverlayActiveOnLine(ppu, source, screen_y))
    return &ppu->bgBuffers[sub];
  memset(&ppu->overlayBuffers[source], 0,
         sizeof(ppu->overlayBuffers[source]));
  return &ppu->overlayBuffers[source];
}

// Merge an isolated overlay layer back into the composition buffer (skipping
// the captured rectangle when RemoveFromGame is set) and export the captured
// pixels to the bound host surface. A no-op when the layer was drawn straight
// into bgBuffers (overlay inactive).
static void PpuFinishBackgroundOverlay(Ppu *ppu, uint y, bool sub,
                                       uint layer,
                                       PpuPixelPrioBufs *layerbuf) {
  PpuOverlaySource source = (PpuOverlaySource)layer;
  if (layerbuf != &ppu->overlayBuffers[source])
    return;

  if (!sub)
    PpuWriteOverlayRenderLine(ppu, source, y);

  const PpuOverlayCapture *capture = &ppu->overlayCaptures[source];
  PpuZbufType *dst = ppu->bgBuffers[sub].data;
  const PpuZbufType *src = layerbuf->data;
  bool remove = (capture->flags & kPpuOverlayFlag_RemoveFromGame) != 0;
  for (int i = 0; i < kPpuXPixels; i++) {
    if (remove && i >= capture->x0 && i < capture->x1)
      continue;
    if (src[i] > dst[i])
      dst[i] = src[i];
  }
}

/* Modes 2 and 3 (and the hardware's 4-6) order the layers
 *   OBJ3, BG1.hi, OBJ2, BG2.hi, OBJ1, BG1.lo, OBJ0, BG2.lo
 * -- unlike mode 1, where BG1.hi/BG2.hi both sit above OBJ2 and BG1.lo/BG2.lo
 * both above OBJ1. With mode 1's bases a priority-1 sprite vanished behind a
 * low-priority BG1 tile. Sprite levels stay 14/10/6/2; the BG bases slot
 * between them. */
enum {
  kMode23Bg1Hi = 0xc000, kMode23Bg2Hi = 0x8100,
  kMode23Bg1Lo = 0x4000, kMode23Bg2Lo = 0x1100,
};

static void PpuDrawBackgrounds(Ppu *ppu, int y, bool sub) {
  PPU_T0_DECL
  // Top 4 bits contain the prio level, and bottom 4 bits the layer type.
  // SPRITE_PRIO_TO_PRIO can be used to convert from obj prio to this prio.
  //  15: BG3 tiles with priority 1 if bit 3 of $2105 is set
  //  14: Sprites with priority 3 (4 * sprite_prio + 2)
  //  12: BG1 tiles with priority 1
  //  11: BG2 tiles with priority 1
  //  10: Sprites with priority 2 (4 * sprite_prio + 2)
  //  8: BG1 tiles with priority 0
  //  7: BG2 tiles with priority 0
  //  6: Sprites with priority 1 (4 * sprite_prio + 2)
  //  3: BG3 tiles with priority 1 if bit 3 of $2105 is clear
  //  2: Sprites with priority 0 (4 * sprite_prio + 2)
  //  1: BG3 tiles with priority 0
  //  0: backdrop

  if (PPU_mode(ppu) == 0) {
    /* Mode 0: four 2bpp layers, each with its OWN palette group.
     *
     * This branch did not exist. Modes 1/2/3 were handled and everything else
     * fell through to the mode-7 path, so a mode-0 screen was rendered as
     * mode 7 and produced nothing. Gundam Wing's OPTION menu is mode 0: its
     * starfield (BG3) and menu text (BG2) decode perfectly from a captured
     * frame yet never reached the screen, and with colour math bypassed the
     * output was 100% black — the layers were contributing nothing at all.
     *
     * The palette split is what makes mode 0 more than "four 2bpp layers":
     * BG1 uses CGRAM 0-31, BG2 32-63, BG3 64-95, BG4 96-127. The 2bpp drawer
     * already folds the tile's palette field into the low bits of z
     * (`z += (tile & 0x1c00) >> kPaletteShift`), so the group is a constant
     * 32*layer added to that same field; the low byte of each z base is free.
     *
     * Priority order, front to back:
     *   OBJ3, BG1.hi, BG2.hi, OBJ2, BG1.lo, BG2.lo,
     *   OBJ1, BG3.hi, BG4.hi, OBJ0, BG3.lo, BG4.lo, backdrop
     * BG1/BG2 reuse mode 1's bases; BG3 keeps its mode-1 band and BG4 sits one
     * step below it at each priority. */
    static const PpuZbufType kMode0Hi[4] = { 0xc000, 0xb100, 0x3200, 0x3100 };
    static const PpuZbufType kMode0Lo[4] = { 0x8000, 0x7100, 0x1200, 0x1100 };
    bool mosaic_size0 = PPU_mosaicSize(ppu) > 1;
    uint layer0;
    if (ppu->lineHasSprites)
      PpuDrawSprites(ppu, y, sub, true);
    for (layer0 = 0; layer0 < 4; layer0++) {
      PpuPixelPrioBufs *lb = PpuBeginBackgroundOverlay(ppu, y, sub, layer0);
      PpuDrawBackground_2bpp_any(
          ppu, lb, y, sub, layer0,
          (PpuZbufType)(kMode0Hi[layer0] + 32u * layer0),
          (PpuZbufType)(kMode0Lo[layer0] + 32u * layer0),
          mosaic_size0 && PPU_mosaicEnabled(ppu, layer0));
      PpuFinishBackgroundOverlay(ppu, y, sub, layer0, lb);
    }
  } else if (PPU_mode(ppu) == 1) {
    if (ppu->lineHasSprites)
      PpuDrawSprites(ppu, y, sub, true);

    bool mosaic_size = PPU_mosaicSize(ppu) > 1;
    PpuPixelPrioBufs *layerbuf = PpuBeginBackgroundOverlay(ppu, y, sub, 0);
    PpuDrawBackground_4bpp_any(
        ppu, layerbuf, y, sub, 0, 0xc000, 0x8000,
        mosaic_size && PPU_mosaicEnabled(ppu, 0));
    PpuFinishBackgroundOverlay(ppu, y, sub, 0, layerbuf);

    layerbuf = PpuBeginBackgroundOverlay(ppu, y, sub, 1);
    PpuDrawBackground_4bpp_any(
        ppu, layerbuf, y, sub, 1, 0xb100, 0x7100,
        mosaic_size && PPU_mosaicEnabled(ppu, 1));
    PpuFinishBackgroundOverlay(ppu, y, sub, 1, layerbuf);

    uint bg3prio = PPU_bg3priority(ppu) ? 0xf200 : 0x3200;
    layerbuf = PpuBeginBackgroundOverlay(ppu, y, sub, 2);
    PpuDrawBackground_2bpp_any(
        ppu, layerbuf, y, sub, 2, bg3prio, 0x1200,
        mosaic_size && PPU_mosaicEnabled(ppu, 2));
    PpuFinishBackgroundOverlay(ppu, y, sub, 2, layerbuf);
  } else if (PPU_mode(ppu) == 2) {
    if (ppu->lineHasSprites)
      PpuDrawSprites(ppu, y, sub, true);
    PpuDrawBackground_4bpp_opt(ppu, y, sub, 0, kMode23Bg1Hi, kMode23Bg1Lo);
    PpuDrawBackground_4bpp_opt(ppu, y, sub, 1, kMode23Bg2Hi, kMode23Bg2Lo);
  } else if (PPU_mode(ppu) == 3) {
    if (ppu->lineHasSprites) { PPU_T0; PpuDrawSprites(ppu, y, sub, true); PPU_ACC(g_ppu_sec_spr_ms); }
    PpuDrawBackground_8bpp(ppu, y, sub, 0, kMode23Bg1Hi, kMode23Bg1Lo);
    if (PPU_bigTiles(ppu, 1))
      PpuDrawBackgroundBig(ppu, &ppu->bgBuffers[sub], y, sub, 1, 4,
                           kMode23Bg2Hi, kMode23Bg2Lo, false);
    else
      PpuDrawBackground_4bpp(ppu, &ppu->bgBuffers[sub], y, sub, 1,
                             kMode23Bg2Hi, kMode23Bg2Lo);
  } else {
    // mode 7
    PpuPixelPrioBufs *layerbuf = PpuBeginBackgroundOverlay(ppu, y, sub, 0);
    PpuDrawBackground_mode7(ppu, layerbuf, y, sub, 0x5000);
    PpuFinishBackgroundOverlay(ppu, y, sub, 0, layerbuf);
    if (ppu->lineHasSprites)
      PpuDrawSprites(ppu, y, sub, false);
  }
}

static NOINLINE void PpuDrawWholeLine(Ppu *ppu, uint y) {
  PpuClearOverlayRenderLine(ppu, y);
  if (PPU_forcedBlank(ppu)) {
    uint8 *dst = &ppu->renderBuffer[(y - 1) * ppu->renderPitch];
    memset(dst, 0, sizeof(uint32) * 256);
    return;
  }

  // Default background is backdrop
  ClearBackdrop(&ppu->bgBuffers[0]);

  // Render main screen
  PpuDrawBackgrounds(ppu, y, false);

  // Render also the subscreen?
  bool rendered_subscreen = false;
  if (PPU_preventMathMode(ppu) != 3 && PPU_addSubscreen(ppu) && PPU_mathEnabled(ppu)) {
    ClearBackdrop(&ppu->bgBuffers[1]);
    if (ppu->screenEnabled[1] != 0) {
      PpuDrawBackgrounds(ppu, y, true);
      rendered_subscreen = true;
    }
  }

  // Color window affects the drawing mode in each region
  PpuWindows cwin;
  PpuWindows_Calc(&cwin, ppu, 5, y);
  static const uint8 kCwBitsMod[8] = {
    0x00, 0xff, 0xff, 0x00,
    0xff, 0x00, 0xff, 0x00,
  };
  uint32 cw_clip_math = ((cwin.bits & kCwBitsMod[PPU_clipMode(ppu)]) ^ kCwBitsMod[PPU_clipMode(ppu) + 4]) |
    ((cwin.bits & kCwBitsMod[PPU_preventMathMode(ppu)]) ^ kCwBitsMod[PPU_preventMathMode(ppu) + 4]) << 8;

  uint32 *dst = (uint32*)&ppu->renderBuffer[(y - 1) * ppu->renderPitch];

  uint32 windex = 0;
  do {
    uint32 left = cwin.edges[windex], right = cwin.edges[windex + 1];
    // If clip is set, then zero out the rgb values from the main screen.
    uint32 clip_color_mask = (cw_clip_math & 1) ? 0x1f : 0;
    uint32 math_enabled_cur = PPU_mathEnabled(ppu) & ((cw_clip_math & 0x100) ? -1 : 0);
    uint32 fixed_color = ppu->fixedColor;
    if (math_enabled_cur == 0 || fixed_color == 0 && !PPU_halfColor(ppu) && !rendered_subscreen) {
      // Math is disabled (or has no effect), so can avoid the per-pixel maths check
      uint32 i = left;
      do {
        uint16 pixel = ppu->bgBuffers[0].data[i];
        uint32 color = PpuPixelColor(ppu,pixel,i);
        dst[0] = ppu->brightnessMult[color & clip_color_mask] << 16 |
          ppu->brightnessMult[(color >> 5) & clip_color_mask] << 8 |
          ppu->brightnessMult[(color >> 10) & clip_color_mask];
      } while (dst++, ++i < right);
    } else {
      uint8 *half_color_map = (PPU_halfColor(ppu) && clip_color_mask) ? ppu->brightnessMultHalf : ppu->brightnessMult;
      // Store this in locals
      math_enabled_cur |= PPU_addSubscreen(ppu) << 8 | PPU_subtractColor(ppu) << 9;
      // Need to check for each pixel whether to use math or not based on the main screen layer.
      uint32 i = left;
      do {
        uint16 pixel = ppu->bgBuffers[0].data[i];
        uint8 main_layer = (pixel >> 8) & 0xf;
        uint32 color = PpuPixelColor(ppu,pixel,i), color2;
        uint32 r = color & clip_color_mask;
        uint32 g = (color >> 5) & clip_color_mask;
        uint32 b = (color >> 10) & clip_color_mask;
        uint8 *color_map = ppu->brightnessMult;
        if (math_enabled_cur & (1 << main_layer)) {
          if (math_enabled_cur & 0x100) {  // addSubscreen ?
            if ((ppu->bgBuffers[1].data[i] & 0xff) != 0)
              color2 = PpuPixelColor(ppu,ppu->bgBuffers[1].data[i],i), color_map = half_color_map;
            else  // Don't halve if PPU_addSubscreen(ppu) && backdrop
              color2 = fixed_color;
          } else {
            color2 = fixed_color, color_map = half_color_map;
          }
          uint32 r2 = (color2 & 0x1f), g2 = ((color2 >> 5) & 0x1f), b2 = ((color2 >> 10) & 0x1f);
          if (math_enabled_cur & 0x200) {  // subtractColor?
            r = (r >= r2) ? r - r2 : 0;
            g = (g >= g2) ? g - g2 : 0;
            b = (b >= b2) ? b - b2 : 0;
          } else {
            r += r2;
            g += g2;
            b += b2;
          }
        }
        dst[0] = color_map[b] | color_map[g] << 8 | color_map[r] << 16;
      } while (dst++, ++i < right);
    }
  } while (cw_clip_math >>= 1, ++windex < cwin.nr);

  PpuWriteOverlayRenderLine(ppu, kPpuOverlaySource_Obj, y);
}

static int PpuDecodeOamX(Ppu *ppu, uint8_t index) {
  int x = ppu->oam[index] & 0xff;
  x |= ((ppu->highOam[index >> 3] >> (index & 7)) & 1) << 8;
  if (x >= 256) x -= 512;
  return x;
}

void PpuSetExtraObjects(Ppu *ppu,const PpuExtraObject *objects,size_t count) {
  ppu->extraObjects=objects;ppu->extraObjectCount=objects?count:0;
}

bool PpuComposeExtraObjects(const PpuExtraObject *objects,size_t count,
    int y,int x0,size_t width,unsigned first_slot,
    uint16_t *depth,uint16_t *colors,uint64_t *order) {
  bool added=false;
  for(size_t i=0;i<count;++i) {
    const PpuExtraObject *o=&objects[i];
    int64_t row=(int64_t)y-o->y, left=(int64_t)o->x-x0;
    if(!o->pixels || !o->order || o->priority>3 || o->oamSlot>127 ||
       o->stride<o->width || row<0 || row>=o->height) continue;
    int64_t begin=left<0?0:left, end=left+o->width;
    if(end>(int64_t)width)end=(int64_t)width;
    uint64_t rank=((uint64_t)((o->oamSlot-first_slot)&127)<<32)|o->order;
    uint16_t z=(uint16_t)(SPRITE_PRIO_TO_PRIO(o->priority,!o->math)<<8);
    /* Preserve the legacy renderer's palette-based OBJ math classification. */
    z|=o->math?0xc0:0x80;
    for(int64_t x=begin;x<end;++x) {
      uint16_t color=o->pixels[(size_t)row*o->stride+(size_t)(x-left)];
      if(!(color&0x8000) || rank>=order[x])continue;
      depth[x]=z;colors[x]=color;order[x]=rank;added=true;
    }
  }
  return added;
}

/* Counts-only evaluation from a per-line table.
 *
 * What a counts-only evaluation leaves behind
 * (range over, time over, whether the line has sprites) depends only on OAM,
 * the sprite size setting and interlace -- unless more than 32 sprites are in
 * range, when the rotation start decides which 32 count. So build, once per
 * OAM content, the number of in-range sprites and their visible 8-pixel
 * slivers for all 256 line values, and answer each line with a lookup.
 *
 * By default the table is validated against a copy of OAM, so every writer
 * (ports, save states, raster replays, debuggers, tests) is covered. A PPU
 * named by ppu_set_oam_write_tracking is validated by oamWriteCount instead,
 * which saves reading 544 bytes of OAM per line (on the N64 those are cache
 * misses: the line builder evicts them between lines). Either way a changed
 * OAM is rebuilt only once it has stayed the same for one more line, so OAM
 * rewritten on every line costs no more than before. Returns -1 when the
 * caller must run the full evaluation. SNESRECOMP_SPR_LINES=0 turns it off;
 * SNESRECOMP_SPR_LINES_CHECK runs both and aborts on any difference. */
#ifndef SNESRECOMP_SPR_LINES
#define SNESRECOMP_SPR_LINES 1
#endif
enum { s_spr_lines_off = !SNESRECOMP_SPR_LINES };
static struct {
  const Ppu *ppu;
  uint32_t *copy;             /* OAM then high OAM as of the table, 544 bytes */
  uint32_t oam_count;         /* oamWriteCount as of the table (tracked PPU) */
  uint8_t key, valid;
  uint8_t count[256];
  uint16_t tiles[256];
} s_spr_lines;
/* The copy, for a PPU that is not tracked (the tests'; the game's is). */
static uint32_t s_spr_copy[544 / 4];
/* A PPU whose OAM only changes through ppu_write and ppu_saveload, which
 * bump oamWriteCount: its table is validated by the counter instead of by
 * reading all of OAM on every line. */
static const Ppu *s_oam_tracked_ppu;
void ppu_set_oam_write_tracking(const Ppu *ppu) { s_oam_tracked_ppu = ppu; s_spr_lines.ppu = NULL; }
static void ppu_spr_lines_forget(const Ppu *ppu, bool freeing) {
  if (s_spr_lines.ppu == ppu) s_spr_lines.ppu = NULL;
  if (freeing && s_oam_tracked_ppu == ppu) s_oam_tracked_ppu = NULL;
}
static int ppu_evaluateSpritesFromLines(Ppu *ppu, int line) {
  static const uint8 spriteSizes[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32},
    {16, 64}, {32, 64}, {16, 32}, {16, 32}
  };
  const uint8_t key = (uint8_t)(PPU_objSize(ppu) | (PPU_objInterlace(ppu) ? 8 : 0) | 0x80);
  bool same = s_spr_lines.ppu == ppu && s_spr_lines.key == key;
  if (ppu == s_oam_tracked_ppu) {
    if (same && s_spr_lines.oam_count == ppu->oamWriteCount) goto table;
    s_spr_lines.ppu = ppu;
    s_spr_lines.key = key;
    s_spr_lines.valid = 0;
    s_spr_lines.copy = NULL;
    s_spr_lines.oam_count = ppu->oamWriteCount;
    return -1;
  }
  same = same && s_spr_lines.copy;
  const bool aligned = (((uintptr_t)ppu->oam | (uintptr_t)ppu->highOam) & 3) == 0 &&
                       (const uint8_t *)ppu->highOam == (const uint8_t *)ppu->oam + 512;
  if (same) {
    /* Word compare without early exit: newlib's memcmp is byte-wise on MIPS.
     * OAM is only 2-aligned by type, so check before using 32-bit loads. */
    const uint32_t *b = s_spr_lines.copy;
    if (aligned) {
      typedef uint32_t __attribute__((may_alias)) A32;
      const A32 *a = (const A32 *)ppu->oam;
      uint32_t diff = 0;
      for (int i = 0; i < 136; i += 4)
        diff |= (a[i] ^ b[i]) | (a[i + 1] ^ b[i + 1]) | (a[i + 2] ^ b[i + 2]) | (a[i + 3] ^ b[i + 3]);
      same = diff == 0;
    } else {
      same = memcmp(b, ppu->oam, 512) == 0 && memcmp((const uint8_t *)b + 512, ppu->highOam, 32) == 0;
    }
  }
  if (!same) {
    s_spr_lines.ppu = ppu;
    s_spr_lines.key = key;
    s_spr_lines.valid = 0;
    s_spr_lines.copy = s_spr_copy;
    memcpy(s_spr_lines.copy, ppu->oam, 512);
    memcpy((uint8_t *)s_spr_lines.copy + 512, ppu->highOam, 32);
    return -1;
  }
table:
  if (!s_spr_lines.valid) {
    memset(s_spr_lines.count, 0, sizeof s_spr_lines.count);
    memset(s_spr_lines.tiles, 0, sizeof s_spr_lines.tiles);
    const bool interlace = (key & 8) != 0;
    for (int index = 0; index < 256; index += 2) {
      const unsigned hi = ppu->highOam[index >> 3] >> (index & 7);
      const int size = spriteSizes[key & 7][(hi >> 1) & 1];
      int x = (ppu->oam[index] & 0xff) | (int)(hi & 1) << 8;
      if (x >= 256) x -= 512;
      if (x + size <= 0) continue;            /* entirely left of the screen */
      int slivers = 0;
      for (int col = 0; col < size; col += 8)
        if (col + x > -8 && col + x < 256) slivers++;
      const unsigned y = ppu->oam[index] >> 8;
      const int height = interlace ? size / 2 : size;
      for (int r = 0; r < height; r++) {
        const unsigned l = (y + (unsigned)r) & 255;
        s_spr_lines.count[l]++;
        s_spr_lines.tiles[l] += (uint16_t)slivers;
      }
    }
    s_spr_lines.valid = 1;
  }
  const unsigned l = (unsigned)line & 255;
  const unsigned count = s_spr_lines.count[l];
  const bool limits = !(ppu->renderFlags & kPpuRenderFlags_NoSpriteLimits);
  if (count > 32 && limits) return -1;
  if (limits && s_spr_lines.tiles[l] > 34) ppu->timeOver = true;
  return count != 0;
}

#if SNESRECOMP_LINE_STATE_FAST
static bool ppu_lineStateFast(Ppu *ppu, int line) {
  /* What PpuRunLineJob leaves behind for a line without pixels, when the
   * sprite table of ppu_evaluateSpritesFromLines is current (the tracked
   * PPU, by its OAM write count) and the frame's first line has been
   * through the job (its once-a-frame duties): the write log's line, the
   * time-over flag and whether the line has sprites. A line over the
   * 32-sprite limit, and anything unusual, takes the job. */
  if (line > 0 && s_line_state_frame == (uint32_t)snes_frame_counter && !s_spr_lines_off &&
      ppu == s_oam_tracked_ppu && s_spr_lines.ppu == ppu && s_spr_lines.valid &&
      s_spr_lines.oam_count == ppu->oamWriteCount &&
      s_spr_lines.key == (uint8_t)(PPU_objSize(ppu) | (PPU_objInterlace(ppu) ? 8 : 0) | 0x80) &&
      !ppu->overlayRenderBuffer[kPpuOverlaySource_Obj] && !ppu->extraObjectCount) {
    const unsigned l = (unsigned)(line - 1) & 255;
    const unsigned count = s_spr_lines.count[l];
    const bool limits = !(ppu->renderFlags & kPpuRenderFlags_NoSpriteLimits);
    if (!(count > 32 && limits)) {
      s_wlog_line = line + 1;
      s_wlog_line_frame = (uint32_t)snes_frame_counter;
      if (PPU_forcedBlank(ppu)) { ppu->lineHasSprites = false; return true; }
#ifdef SNESRECOMP_SPR_LINES_CHECK
      /* The table answers this line without ppu_evaluateSprites: check it
       * here too, against the full evaluation (as on line 870). */
      const bool chk_to = ppu->timeOver, chk_ro = ppu->rangeOver;
#endif
      if (limits && s_spr_lines.tiles[l] > 34) ppu->timeOver = true;
      ppu->lineHasSprites = count != 0;
#ifdef SNESRECOMP_SPR_LINES_CHECK
      const bool to = ppu->timeOver, ro = ppu->rangeOver;
      ppu->timeOver = chk_to; ppu->rangeOver = chk_ro;
      const bool slow = ppu_evaluateSpritesSlow(ppu, line - 1, true);
      if (slow != ppu->lineHasSprites || to != ppu->timeOver || ro != ppu->rangeOver) {
        fprintf(stderr, "[spr-lines] MISMATCH (line-state fast path) line %d fast %d/%d/%d slow %d/%d/%d\n",
                line, ppu->lineHasSprites, to, ro, slow, ppu->timeOver, ppu->rangeOver);
        abort();
      }
      g_ppu_spr_lines_checked++;
#endif
      return true;
    }
  }
  return false;
}
#endif

#ifdef SNESRECOMP_SPR_LINES_CHECK
unsigned long g_ppu_spr_lines_checked;   /* lines answered by the table */
static bool ppu_evaluateSpritesSlow(Ppu* ppu, int line, bool counts_only);
#endif
static bool ppu_evaluateSprites(Ppu* ppu, int line, bool counts_only) {
  if (counts_only && !ppu->extraObjectCount && !s_spr_lines_off) {
#ifdef SNESRECOMP_SPR_LINES_CHECK
    const bool s_spr_chk_to = ppu->timeOver, s_spr_chk_ro = ppu->rangeOver;
#endif
    const int r = ppu_evaluateSpritesFromLines(ppu, line);
#ifdef SNESRECOMP_SPR_LINES_CHECK
    if (r >= 0) {
      const bool to = ppu->timeOver, ro = ppu->rangeOver;
      ppu->timeOver = s_spr_chk_to; ppu->rangeOver = s_spr_chk_ro;
      const bool slow = ppu_evaluateSpritesSlow(ppu, line, true);
      if (slow != (r != 0) || to != ppu->timeOver || ro != ppu->rangeOver) {
        fprintf(stderr, "[spr-lines] MISMATCH line %d fast %d/%d/%d slow %d/%d/%d\n", line,
                r, to, ro, slow, ppu->timeOver, ppu->rangeOver);
        abort();
      }
      g_ppu_spr_lines_checked++;
      return slow;
    }
#else
    if (r >= 0) return r != 0;
#endif
  }
#ifdef SNESRECOMP_SPR_LINES_CHECK
  return ppu_evaluateSpritesSlow(ppu, line, counts_only);
}
static bool ppu_evaluateSpritesSlow(Ppu* ppu, int line, bool counts_only) {
#endif
  if(ppu->extraObjectCount) {
    memset(ppu->objectColors,0,sizeof(ppu->objectColors));
    memset(ppu->objectOrder,0xff,sizeof(ppu->objectOrder));
  }
  static const uint8 spriteSizes[8][2] = {
    {8, 16}, {8, 32}, {8, 64}, {16, 32},
    {16, 64}, {32, 64}, {16, 32}, {16, 32}
  };

  // TODO: rectangular sprites, wierdness with sprites at -256
  uint8_t index = PPU_objPriority(ppu) ? (ppu->oamaddl & 0xfe) : 0;
  unsigned first_slot=index>>1;
  int spritesFound = 0;
  int tilesFound = 0;
  uint8_t foundSprites[128];

  // Range evaluation walks OAM forward, but tile fetching walks the accepted
  // sprites backward. This is observable when the 34-sliver limit is reached.
  for(int i = 0; i < 128; i++) {
    uint8_t y = ppu->oam[index] >> 8;
    uint8_t row = line - y;
    int spriteSize = spriteSizes[PPU_objSize(ppu)][(ppu->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    int spriteHeight = PPU_objInterlace(ppu) ? spriteSize / 2 : spriteSize;
    if(row < spriteHeight) {
      int x = PpuDecodeOamX(ppu, index);
      if(x + spriteSize > 0) {
        spritesFound++;
        if(spritesFound > 32 &&
           !(ppu->renderFlags & kPpuRenderFlags_NoSpriteLimits)) {
          ppu->rangeOver = true;
          spritesFound = 32;
          break;
        }
        foundSprites[spritesFound - 1] = index;
      }
    }
    index += 2;
  }

  for(int i = spritesFound; i > 0; i--) {
    index = foundSprites[i - 1];
    uint8_t row = line - (ppu->oam[index] >> 8);
    int spriteSize = spriteSizes[PPU_objSize(ppu)][(ppu->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    int x = PpuDecodeOamX(ppu, index);
        if(PPU_objInterlace(ppu)) row = row * 2 + (ppu->evenFrame ? 0 : 1);
        int oam1 = ppu->oam[index + 1];
        int objAdr = (oam1 & 0x100) ? PPU_objTileAdr2(ppu) : PPU_objTileAdr1(ppu);
        if(oam1 & 0x8000) row = spriteSize - 1 - row;
        int paletteBase = 0x80 + 16 * ((oam1 & 0xe00) >> 9);
        int prio = SPRITE_PRIO_TO_PRIO((oam1 & 0x3000) >> 12, (oam1 & 0x800) == 0);
        PpuZbufType z = paletteBase + (prio << 8);

        for(int col = 0; col < spriteSize; col += 8) {
      if(col + x <= -8 || col + x >= 256)
        continue;
            tilesFound++;
            if(tilesFound > 34 &&
               !(ppu->renderFlags & kPpuRenderFlags_NoSpriteLimits)) {
              ppu->timeOver = true;
              break;
            }
            if (counts_only) continue;        /* flags only: no tile fetch */
            int usedCol = oam1 & 0x4000 ? spriteSize - 1 - col : col;
      int usedTile = ((((oam1 & 0xff) >> 4) + (row >> 3)) << 4) |
                     (((oam1 & 0xf) + (usedCol >> 3)) & 0xf);
            const uint16 *addr = &PpuRenderVram(ppu)[(objAdr + usedTile * 16 + (row & 0x7)) & 0x7fff];
            uint32 plane = addr[0] | addr[8] << 16;
            int px_left = IntMax(-(col + x), 0);
            int px_right = IntMin(256 - (col + x), 8);
            PpuZbufType *dst = ppu->objBuffer.data + col + x + px_left;
            int slot = index >> 1;
            PpuOverlayCapture *obj_capture =
                &ppu->overlayCaptures[kPpuOverlaySource_Obj];
            bool capture_slot = PpuOverlayActiveOnLine(
          ppu, kPpuOverlaySource_Obj, line) && obj_capture->oamCount &&
          slot >= obj_capture->oamFirst &&
                slot < obj_capture->oamFirst + obj_capture->oamCount;
            bool obj_remove = capture_slot &&
                (obj_capture->flags & kPpuOverlayFlag_RemoveFromGame) != 0;

            for (int px = px_left; px < px_right; px++, dst++) {
              int shift = oam1 & 0x4000 ? px : 7 - px;
              uint32 bits = plane >> shift;
        int pixel = (bits >> 0) & 1 | (bits >> 7) & 2 |
                    (bits >> 14) & 4 | (bits >> 21) & 8;
        if (pixel == 0) continue;
              if (capture_slot) {
                int screen_x = col + x + px;
                if (screen_x >= obj_capture->x0 && screen_x < obj_capture->x1) {
                  PpuZbufType *overlay =
                      &ppu->overlayBuffers[kPpuOverlaySource_Obj]
                           .data[dst - ppu->objBuffer.data];
                    *overlay = z + pixel;
            if (obj_remove) continue;
                }
              }
        // Lower OAM indices are processed later and overwrite higher ones.
                dst[0] = z + pixel;
                if(ppu->extraObjectCount)
                  ppu->objectOrder[dst-ppu->objBuffer.data]=(uint64_t)((slot-first_slot)&127)<<32;
            }
        }
        if(tilesFound > 34 &&
           !(ppu->renderFlags & kPpuRenderFlags_NoSpriteLimits))
      break;
  }
  bool extra=ppu->extraObjectCount && PpuComposeExtraObjects(
      ppu->extraObjects,ppu->extraObjectCount,line,0,
      kPpuXPixels,first_slot,ppu->objBuffer.data,ppu->objectColors,ppu->objectOrder);
  return tilesFound != 0 || extra;
}

static uint16_t ppu_getVramRemap(Ppu* ppu) {
  uint16_t adr = ppu->vramPointer;
  switch(ppu->vramRemapMode) {
    case 0: return adr;
    case 1: return (adr & 0xff00) | ((adr & 0xe0) >> 5) | ((adr & 0x1f) << 3);
    case 2: return (adr & 0xfe00) | ((adr & 0x1c0) >> 6) | ((adr & 0x3f) << 3);
    case 3: return (adr & 0xfc00) | ((adr & 0x380) >> 7) | ((adr & 0x7f) << 3);
  }
  return adr;
}

uint8_t ppu_read_raw(Ppu* ppu, uint8_t adr) {
  switch(adr) {
  case 0x34:
  case 0x35:
  case 0x36: {
    int result = ppu->m7matrix[0] * (ppu->m7matrix[1] >> 8);
    return (result >> (8 * (adr - 0x34))) & 0xff;
  }
    case 0x37: {
      /* SLHV latches the live beam. LLE advances Snes::hPos/vPos from the
       * shared master-clock timeline; hard-coding a convenient scanline made
       * games waiting for any other line loop forever. */
      ppu->hCount = g_snes->hPos / 4;
      ppu->vCount = g_snes->vPos;
      ppu->hCountSecond = false;
      ppu->vCountSecond = false;
      ppu->countersLatched = true;
      return 0;
    }
    case 0x38: {
      uint8_t ret = 0;
      if(ppu->oamInHigh) {
        ret = ppu->highOam[((ppu->oamAdr & 0xf) << 1) | ppu->oamSecondWrite];
        if(ppu->oamSecondWrite) {
          ppu->oamAdr++;
          if(ppu->oamAdr == 0) ppu->oamInHigh = false;
        }
      } else {
        if(!ppu->oamSecondWrite) {
          ret = ppu->oam[ppu->oamAdr] & 0xff;
        } else {
          ret = ppu->oam[ppu->oamAdr++] >> 8;
          if(ppu->oamAdr == 0) ppu->oamInHigh = true;
        }
      }
      ppu->oamSecondWrite = !ppu->oamSecondWrite;
      return ret;
    }
    case 0x39: {
      uint16_t val = ppu->vramReadBuffer;
      if(!ppu->vramIncrementOnHigh) {
        ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
        ppu->vramPointer += ppu->vramIncrement;
      }
      return val & 0xff;
    }
    case 0x3a: {
      uint16_t val = ppu->vramReadBuffer;
      if(ppu->vramIncrementOnHigh) {
        ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
        ppu->vramPointer += ppu->vramIncrement;
      }
      return val >> 8;
    }
    case 0x3b: {
      uint8_t ret = 0;
      if(!ppu->cgramSecondWrite) {
        ret = ppu->cgram[ppu->cgramPointer] & 0xff;
      } else {
        ret = ((ppu->cgram[ppu->cgramPointer++] >> 8) & 0x7f);
      }
      ppu->cgramSecondWrite = !ppu->cgramSecondWrite;
      return ret;
    }
    case 0x3c: {
      uint8_t val = 0;
      if(ppu->hCountSecond) {
        val = ((ppu->hCount >> 8) & 1);
      } else {
        val = ppu->hCount & 0xff;
      }
      ppu->hCountSecond = !ppu->hCountSecond;
      return val;
    }
    case 0x3d: {
      uint8_t val = 0;
      if(ppu->vCountSecond) {
        val = ((ppu->vCount >> 8) & 1);
      } else {
        val = ppu->vCount & 0xff;
      }
      ppu->vCountSecond = !ppu->vCountSecond;
      return val;
    }
    case 0x3e: {
      uint8_t val = 0x1; // ppu1 version (4 bit)
      val |= ppu->rangeOver << 6;
      val |= ppu->timeOver << 7;
      return val;
    }
    case 0x3f: {
      uint8_t val = 0x3; // ppu2 version (4 bit), bit 4: ntsc/pal
      val |= ppu->countersLatched << 6;
      val |= ppu->evenFrame << 7;
      ppu->countersLatched = false; // TODO: only when ppulatch is set
      ppu->hCountSecond = false;
      ppu->vCountSecond = false;
      return val;
    }
    default: {
      assert(0);
      return 0;
    }
  }
}

/* ── raster journal ────────────────────────────────────────────────────────
 * Per-line replay of mid-field PPU writes, for frame-model hosts.
 *
 * Such a host runs the frame's CPU work first and renders all 224 lines
 * afterwards, so the PPU register file at render time is the LAST-written
 * state. A raster-split game turns these registers into per-line waveforms.
 * Gundam Wing's IRQ chain (lines 21/23/71/72/215) writes INIDISP, BG1
 * scroll, TM, TMW and CGADSUB per band; Doom's (lines 23/199) writes INIDISP
 * and the window edges ($2126/$2127) that frame its 3D view. Rendering the
 * whole frame with the final state drew both black.
 *
 * Same defect class the HDMA engine solved (dma_initHdma/dma_doHdma): record
 * during CPU time, replay per line at render time.
 *
 * Fields, not host frames. The journal is cut by the BEAM: when it reaches
 * V=225 the field it was recording is complete, its register state at that
 * instant is the next field's baseline, and recording continues into a new
 * journal (ppu_rasterFieldBoundary, called from the beam walk). A host frame
 * may legitimately straddle that point -- Doom's bottom split DMAs the GSU
 * frame from line 199 through vblank into the next field's top border, so its
 * CPU half ends well past V=225 -- and when it was cut at the host's frame
 * start instead, the writes made after the crossing were filed under the
 * field that had just ended, at lines it had already drawn.
 *
 * Every display register is journaled: $2100-$2133 except the data ports and
 * their address registers (VRAM $2115-$2119, CGRAM $2121/$2122, OAMDATA
 * $2104), which are uploads rather than per-line display state, plus HDMAEN
 * ($420C), which is handed back to the host because HDMA lives in the DMA
 * unit. The set used to be the five registers one title's handlers wrote;
 * the next title wrote a sixth and drew black.
 *
 * Writes the render walk makes itself (its HDMA, and this replay) are not
 * journaled: they are the field being reconstructed, not new history. HDMA
 * the beam performs during the CPU half (a host that leaves beam HDMA on) is
 * history and is journaled.
 *
 * Host contract:
 *   ppu_rasterBegin(ppu)            arm (idempotent; hosts call it per frame)
 *   ppu_rasterRenderBegin(ppu)      before the render loop: restore the last
 *                                   completed field's baseline
 *   ppu_rasterApplyLine(ppu, line)  in the render loop, before ppu_runLine
 *   ppu_rasterRenderEnd(ppu)        after it: reapply the writes made since
 *                                   the field ended, so the guest resumes
 *                                   with the register file it last wrote */
int g_ppu_scanout_latch_bypass = 0;

static PpuVramWriteLogHook s_vram_write_log_hook;

void ppu_set_vram_write_log_hook(PpuVramWriteLogHook hook) {
  s_vram_write_log_hook = hook;
}

#define PPU_RASTER_MAX 4096
/* key: beam position within the field, monotonic from its start at V=225
 * (0) through vblank (36 = V=261) and the visible lines (37 = V=0 ...). */
typedef struct { uint16_t key; uint16_t reg; uint8_t val; } PpuRasterEntry;
typedef struct {
  uint8_t regs[PPU_SAVESTATE_REGS_SIZE];   /* inidisp..cgwsel at field start */
  uint8_t scrollPrev, scrollPrev2, m7prev;
  uint8_t hdmaen;
  int count;
  uint32_t dropped;
  PpuRasterEntry e[PPU_RASTER_MAX];
} PpuRasterField;
static PpuRasterField s_field[2];
static int s_raster_cur;             /* recording; the other is completed */
static int s_raster_armed;
static int s_raster_have_completed;
static int s_raster_rendering;
static const PpuRasterField *s_raster_render;
static int s_raster_next;
static uint8_t s_raster_hdmaen;
static int s_raster_hdmaen_pending;
static struct {
  uint8_t oamAdr, oamInHigh, oamSecondWrite, oamBuffer;
} s_raster_port;

/* Only the machine's PPU journals: the debug server and a few tools run
 * ppu_write on scratch copies. */
static Ppu *raster_machine_ppu(void) {
  return g_snes ? g_snes->ppu : NULL;
}

static uint16_t raster_key(uint16_t line) {
  return (uint16_t)(line >= 225 ? line - 225 : line + (262 - 225));
}

static int raster_reg_journaled(uint16_t reg) {
  if (reg == 0x420C)
    return 1;
  if (reg < 0x2100 || reg > 0x2133)
    return 0;
  switch (reg) {
    case 0x2104:                                       /* OAMDATA */
    case 0x2115: case 0x2116: case 0x2117:             /* VRAM port */
    case 0x2118: case 0x2119:
    case 0x2121: case 0x2122:                          /* CGRAM port */
      return 0;
    default:
      return 1;
  }
}

static void raster_snapshot(PpuRasterField *f, const Ppu *ppu) {
  memcpy(f->regs, &ppu->inidisp, PPU_SAVESTATE_REGS_SIZE);
  f->scrollPrev = ppu->scrollPrev;
  f->scrollPrev2 = ppu->scrollPrev2;
  f->m7prev = ppu->m7prev;
  f->hdmaen = g_snesrecomp_last_hdmaen;
  f->count = 0;
  f->dropped = 0;
}

void ppu_rasterBegin(Ppu *ppu) {
  if(s_guest_scope)return;
  /* A host that renders has finished with the previous field's replay. */
  s_raster_rendering = 0;
  if (s_raster_armed)
    return;
  s_raster_armed = 1;
  s_raster_cur = 0;
  s_raster_have_completed = 0;
  raster_snapshot(&s_field[0], ppu);
}

void ppu_rasterFieldBoundary(void) {
  if(s_guest_scope)return;
  Ppu *ppu = raster_machine_ppu();
  if (!s_raster_armed || !ppu)
    return;
  s_raster_rendering = 0;
  s_raster_cur ^= 1;
  s_raster_have_completed = 1;
  raster_snapshot(&s_field[s_raster_cur], ppu);
}

void ppu_rasterReset(void) {
  if(s_guest_scope)return;
  s_raster_armed = 0;
  s_raster_have_completed = 0;
  s_raster_rendering = 0;
  s_raster_render = NULL;
  s_raster_hdmaen_pending = 0;
}

#ifdef N64_STATE_HASH
uint32_t g_raster_hash = 2166136261u;   /* every write the journal is offered, with its line (n64_host.c's [journal]) */
#endif
void ppu_rasterRecord(uint16_t reg, uint16_t line, uint8_t val) {
#ifdef N64_STATE_HASH
  g_raster_hash = (((g_raster_hash ^ reg) * 16777619u ^ line) * 16777619u ^ val) * 16777619u;
#endif
  if(s_guest_scope)return;
  PpuRasterField *f;
  if (!s_raster_armed || s_raster_rendering || !raster_reg_journaled(reg))
    return;
  if (g_ppu_wlog_src == kPpuWlogReplay)
    return;
  f = &s_field[s_raster_cur];
  if (f->count >= PPU_RASTER_MAX) {
    f->dropped++;
    return;
  }
  f->e[f->count].key = raster_key(line);
  f->e[f->count].reg = reg;
  f->e[f->count].val = val;
  f->count++;
}

int ppu_rasterTakeHdmaen(uint8_t *out) {
  if (!s_raster_hdmaen_pending) return 0;
  s_raster_hdmaen_pending = 0;
  *out = s_raster_hdmaen;
  return 1;
}

/* Restore the baseline of the last completed field. Called BEFORE the render
 * loop -- i.e. before dma_initHdma and the first dma_doHdma -- never inside
 * line 1: HDMA writes the same registers per line, and a restore after line
 * 1's HDMA write would stomp it. */
void ppu_rasterRenderBegin(Ppu *ppu) {
  const PpuRasterField *f;
  if (!s_raster_armed) return;
  /* Before any field has completed (the first frame), the recording one is
   * all there is. */
  f = s_raster_have_completed ? &s_field[s_raster_cur ^ 1]
                              : &s_field[s_raster_cur];
  s_raster_port.oamAdr = ppu->oamAdr;
  s_raster_port.oamInHigh = ppu->oamInHigh;
  s_raster_port.oamSecondWrite = ppu->oamSecondWrite;
  s_raster_port.oamBuffer = ppu->oamBuffer;
  memcpy(&ppu->inidisp, f->regs, PPU_SAVESTATE_REGS_SIZE);
  ppu_regs_replaced();
  ppu->scrollPrev = f->scrollPrev;
  ppu->scrollPrev2 = f->scrollPrev2;
  ppu->m7prev = f->m7prev;
  s_raster_render = f;
  s_raster_next = 0;
  s_raster_hdmaen_pending = 0;
  s_raster_rendering = 1;
}

static void raster_replay(Ppu *ppu, uint16_t reg, uint8_t val) {
  const uint8_t saved_src = g_ppu_wlog_src;
  g_ppu_wlog_src = kPpuWlogReplay;
  ppu_write(ppu, (uint8_t)(reg & 0xFF), val);
  g_ppu_wlog_src = saved_src;
}

void ppu_rasterApplyLine(Ppu *ppu, int line) {
  const PpuRasterField *f = s_raster_render;
  uint16_t limit;
  if (!s_raster_armed || !f || line < 0) return;
  limit = raster_key((uint16_t)line);
  /* Entries are in beam order within a field, so a moving cursor is enough.
   * A write at line L lands mid-line on hardware; whole-line granularity
   * applies it from the line the host names on. Replaying through ppu_write
   * keeps the write-twice latch semantics: the latches were restored to the
   * field's start, and handlers write the two bytes in pairs. */
  while (s_raster_next < f->count && f->e[s_raster_next].key <= limit) {
    const uint16_t reg = f->e[s_raster_next].reg;
    const uint8_t val = f->e[s_raster_next].val;
    if (reg == 0x420C) {
      /* Not ours to apply — HDMA lives in the DMA unit and enabling a channel
       * mid-frame also has to (re)start its table. Hand it to the host, which
       * owns the render loop and calls dma_initHdma/dma_doHdma. */
      s_raster_hdmaen = val;
      s_raster_hdmaen_pending = 1;
    } else {
      raster_replay(ppu, reg, val);
    }
    s_raster_next++;
  }
}

/* After ppu_rasterApplyLine(ppu, line - 1): the last line, up to `last`, that
 * finds no further journal entry. */
int ppu_rasterQuietTo(int line, int last) {
  const PpuRasterField *f = s_raster_render;
  if (!s_raster_armed || !f || s_raster_next >= f->count) return last;
  const int to = (int)f->e[s_raster_next].key - (262 - 225);   /* the key of line `to` - 1 is the entry's less 1 */
  return to < line ? line : to < last ? to : last;
}

/* Lines up to `line` had the registers and the sprites of the line above
 * them, which ran: all their state (range and time over, whether there are
 * sprites) is that line's already, but the write log's line. */
void ppu_linesRepeated(int line) {
  s_wlog_line = line + 1;
  s_wlog_line_frame = (uint32_t)snes_frame_counter;
}

/* A line without pixels whose sprites the caller has evaluated: within both
 * limits (32 sprites, 34 tiles), so range and time over stay as they are.
 * What PpuRunLineJob would leave; false: not here, run the line. */
bool ppu_lineStateKnown(Ppu *ppu, int line, bool has_sprites) {
  if (ppu->overlayRenderBuffer[kPpuOverlaySource_Obj] || ppu->extraObjectCount) return false;
  ppu_linesRepeated(line);
  ppu->lineHasSprites = has_sprites;
  return true;
}

/* The render reconstructed the completed field. Writes the guest has made
 * since that field ended -- a CPU half that ran past V=225 -- are still in
 * the recording journal: put them back, so the guest resumes with the
 * register file it last wrote. The OAM port is the guest's, not display
 * state: an OAMADD replay must not move it. */
void ppu_rasterRenderEnd(Ppu *ppu) {
  const PpuRasterField *f;
  int i;
  if (!s_raster_armed || !s_raster_rendering) return;
  s_raster_rendering = 0;
  if (s_raster_have_completed) {
    f = &s_field[s_raster_cur];
    for (i = 0; i < f->count; i++)
      if (f->e[i].reg != 0x420C)
        raster_replay(ppu, f->e[i].reg, f->e[i].val);
  }
  ppu->oamAdr = s_raster_port.oamAdr;
  ppu->oamInHigh = s_raster_port.oamInHigh;
  ppu->oamSecondWrite = s_raster_port.oamSecondWrite;
  ppu->oamBuffer = s_raster_port.oamBuffer;
}

typedef struct {
  uint32_t magic, size, current, armed, completed;
  PpuRasterField field[2];
} PpuRasterState;
#define PPU_RASTER_STATE_MAGIC 0x31524a50u /* PJR1 */

size_t ppu_rasterStateSize(void) { return sizeof(PpuRasterState); }

bool ppu_rasterStateValid(const void *data, size_t size) {
  if (!data || size != sizeof(PpuRasterState)) return false;
  PpuRasterState state;
  memcpy(&state, data, sizeof state);
  if (state.magic != PPU_RASTER_STATE_MAGIC || state.size != sizeof state ||
      state.current > 1 || state.armed > 1 || state.completed > 1) return false;
  for (unsigned f = 0; f < 2; ++f) {
    const PpuRasterField *field = &state.field[f];
    if (field->count < 0 || field->count > PPU_RASTER_MAX) return false;
    for (int i = 0; i < field->count; ++i)
      if (field->e[i].key >= 262 || !raster_reg_journaled(field->e[i].reg))
        return false;
  }
  return true;
}

bool ppu_rasterStateSave(SaveLoadInfo *sli) {
  if (s_raster_rendering) return false;
  PpuRasterState state = {0};
  state.magic = PPU_RASTER_STATE_MAGIC;
  state.size = sizeof state;
  state.current = s_raster_armed ? s_raster_cur : 0;
  state.armed = s_raster_armed;
  state.completed = s_raster_armed ? s_raster_have_completed : 0;
  if (s_raster_armed) for (unsigned f = 0; f < 2; ++f) {
    if (!s_raster_have_completed && f != (unsigned)s_raster_cur) continue;
    state.field[f] = s_field[f];
    /* Unused entries belong to discarded fields, not this snapshot. */
    memset(state.field[f].e + state.field[f].count, 0,
           (PPU_RASTER_MAX - state.field[f].count) * sizeof(PpuRasterEntry));
  }
  sli->func(sli, &state, sizeof state);
  return true;
}

bool ppu_rasterStateLoad(SaveLoadInfo *sli) {
  PpuRasterState state;
  sli->func(sli, &state, sizeof state);
  if (!ppu_rasterStateValid(&state, sizeof state)) return false;
  memcpy(s_field, state.field, sizeof s_field);
  s_raster_cur = state.current;
  s_raster_armed = state.armed;
  s_raster_have_completed = state.completed;
  s_raster_rendering = s_raster_next = s_raster_hdmaen_pending = 0;
  s_raster_render = NULL;
  return true;
}

/* Snapshot of the journal as the renderer will consume it, for the debug
 * server. The journal is the difference between "what the game wrote" and
 * "what got drawn", so when a frame looks wrong this is the only place the two
 * can be compared. Lines are beam lines (225..261 = the vblank before the
 * field's line 0). */
static int raster_dump_field(char *out, int cap, const char *name,
                             const PpuRasterField *f) {
  int pos = 0;
  int i;
#define RJ_OFF(field) (offsetof(Ppu, field) - offsetof(Ppu, inidisp))
  uint16_t bg1h, bg1v;
  memcpy(&bg1h, f->regs + RJ_OFF(hScroll), sizeof(bg1h));
  memcpy(&bg1v, f->regs + RJ_OFF(vScroll), sizeof(bg1v));
  pos += snprintf(out + pos, cap - pos,
                  "\"%s\":{\"count\":%d,\"dropped\":%u,"
                  "\"base\":{\"inidisp\":\"0x%02X\",\"tm\":\"0x%02X\","
                  "\"tmw\":\"0x%02X\",\"cgadsub\":\"0x%02X\","
                  "\"bg1h\":%u,\"bg1v\":%u},\"entries\":[",
                  name, f->count, (unsigned)f->dropped,
                  f->regs[RJ_OFF(inidisp)], f->regs[RJ_OFF(screenEnabled)],
                  f->regs[RJ_OFF(screenWindowed)], f->regs[RJ_OFF(cgadsub)],
                  (unsigned)bg1h, (unsigned)bg1v);
#undef RJ_OFF
  for (i = 0; i < f->count && pos < cap - 64; i++) {
    const unsigned key = f->e[i].key;
    const unsigned line = key < (262 - 225) ? key + 225 : key - (262 - 225);
    pos += snprintf(out + pos, cap - pos,
                    "%s{\"l\":%u,\"r\":\"0x%04X\",\"v\":\"0x%02X\"}",
                    i ? "," : "", line, f->e[i].reg, f->e[i].val);
  }
  pos += snprintf(out + pos, cap - pos, "]}");
  return pos;
}

int ppu_rasterDebugDump(char *out, int cap) {
  int pos = snprintf(out, cap, "{\"armed\":%d,\"have_completed\":%d,",
                     s_raster_armed, s_raster_have_completed);
  /* Raw entries are ~45 bytes each; a field near the cap would not fit. */
  int half = (cap - pos - 8) / 2;
  if (half < 128) return pos;
  pos += raster_dump_field(out + pos, half, "completed",
                           &s_field[s_raster_cur ^ 1]);
  pos += snprintf(out + pos, cap - pos, ",");
  pos += raster_dump_field(out + pos, cap - pos - 2, "recording",
                           &s_field[s_raster_cur]);
  pos += snprintf(out + pos, cap - pos, "}");
  return pos;
}

/* Every PPU write, counted, and when each register was last written: the
 * register block (ppu_register_fields.inc) changes through nothing else,
 * so a host that saw the count stand still knows the block did, and one
 * that saw a register's stamp stand still knows nothing wrote it. */
uint32_t g_ppu_reg_writes = 1;
uint32_t g_ppu_reg_stamp[0x40];

/* The four data ports (OAMDATA, VMDATAL/H, CGDATA): what a write does to the
 * PPU, for ppu_write_raw and for a DMA run alike (ppu_dmaRun). */
static inline void ppu_writeData(Ppu* ppu, uint8_t adr, uint8_t val) {
  switch(adr) {
    case 0x04: {
      if(ppu->oamInHigh) {
        int hidx = ((ppu->oamAdr & 0xf) << 1) | ppu->oamSecondWrite;
        ppu->highOam[hidx] = val;
        ppu->oamWriteCount++;
        debug_server_on_oam_write(1, (uint16_t)hidx, (uint16_t)val);
        if(ppu->oamSecondWrite) {
          ppu->oamAdr++;
          if(ppu->oamAdr == 0) ppu->oamInHigh = false;
        }
      } else {
        if(!ppu->oamSecondWrite) {
          ppu->oamBuffer = val;
        } else {
          uint16_t widx = ppu->oamAdr;
          uint16_t word = (uint16_t)((val << 8) | ppu->oamBuffer);
          ppu->oam[ppu->oamAdr++] = word;
          ppu->oamWriteCount++;
          debug_server_on_oam_write(0, widx, word);
          if(ppu->oamAdr == 0) ppu->oamInHigh = true;
        }
      }
      ppu->oamSecondWrite = !ppu->oamSecondWrite;
      break;
    }
    case 0x18: {
      // TODO: vram access during rendering (also cgram and oam)
      uint16_t vramAdr = ppu_getVramRemap(ppu);
      ppu->vram[vramAdr & 0x7fff] = (ppu->vram[vramAdr & 0x7fff] & 0xff00) | val;
      ppu->vramWriteCount++;
      ppu_markVramDirty(ppu, vramAdr);
      // $2118 == low byte of word; byte_addr = word << 1.
      debug_server_on_vram_write(((uint32_t)(vramAdr & 0x7fff) << 1), val);
      if (s_vram_write_log_hook)
        s_vram_write_log_hook(((uint32_t)(vramAdr & 0x7fff) << 1), val);
      if(!ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
      break;
    }
    case 0x19: {
      uint16_t vramAdr = ppu_getVramRemap(ppu);
      ppu->vram[vramAdr & 0x7fff] = (ppu->vram[vramAdr & 0x7fff] & 0x00ff) | (val << 8);
      ppu->vramWriteCount++;
      ppu_markVramDirty(ppu, vramAdr);
      // $2119 == high byte of word; byte_addr = (word << 1) + 1.
      debug_server_on_vram_write(((uint32_t)(vramAdr & 0x7fff) << 1) + 1, val);
      if (s_vram_write_log_hook)
        s_vram_write_log_hook(((uint32_t)(vramAdr & 0x7fff) << 1) + 1, val);
      if(ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
      break;
    }
    case 0x22:
      if(!ppu->cgramSecondWrite) {
        ppu->cgramBuffer = val;
      } else {
        ppu->cgram[ppu->cgramPointer++] = (val << 8) | ppu->cgramBuffer;
        ppu->cgramWriteCount++;
      }
      ppu->cgramSecondWrite = !ppu->cgramSecondWrite;
      break;
  }
}

#ifndef SNESRECOMP_PLANT   /* a planted error, to see the torture test catch it (n64/tools/jit816_torture.sh, PLANT=n): never in a real build */
#define SNESRECOMP_PLANT 0
#endif
/* A general DMA whose B-bus registers are all data ports, as one run: the
 * same writes in the same order with the same stamps, without the bus, the
 * register switch and the journal's filter around each byte (none of these
 * registers is journaled or in the write log). dma.c asks ppu_dmaRunOk
 * first, and goes a byte at a time where it says no. */
bool ppu_dmaRunOk(uint8_t bAdr, uint8_t mode) {
  static const uint8_t kOff[8][4] = { {0,0,0,0}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1}, {0,1,2,3}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1} };
  if (s_vram_write_log_hook) return false;
  for (int k = 0; k < 4; k++) {
    const uint8_t r = (uint8_t)(bAdr + kOff[mode & 7][k]);
    if (r != 0x04 && r != 0x18 && r != 0x19 && r != 0x22) return false;
  }
  return true;
}
void ppu_dmaRun(Ppu* ppu, uint8_t bAdr, uint8_t mode, unsigned offIndex,
                const uint8_t *src, struct Cart *cart, uint8_t bank, uint32_t a, int step, uint32_t n) {
  /* The source is read where it is (by src, its bank, where that lies in one
   * piece, else through cart_read): a copy on the stack in between shared data-cache
   * lines with the PPU's own state and cost two misses a byte. The stamps
   * are those the writes one at a time leave: a register's is the count at
   * its last write, and only the last four bytes can be a last write. */
  static const uint8_t kOff[8][4] = { {0,0,0,0}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1}, {0,1,2,3}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1} };
  const uint8_t *const off = kOff[mode & 7];
  const uint32_t base = g_ppu_reg_writes;
#define DMA_SRC(x) (src ? src[(x) & 0xffff] : cart_read(cart, bank, (uint16_t)(x)))
  uint32_t k = 0;
  /* The shapes games use every frame, a word at a time: what the byte
   * writes below do to the same state, pair by pair, with the PPU's pointers
   * and counts in registers until the end (read and stored for each word,
   * as the compiler must, a word was some 80 cycles). Anything else, and what
   * is left of these, goes a byte at a time. */
  if (src && (a & ~0xffffu) == 0) {
    const uint8_t *sp = src + a;
    const ptrdiff_t st = step;
    if (bAdr == 0x18 && (mode & 7) == 1 && !(offIndex & 3) && ppu->vramRemapMode == 0 &&
        ppu->vramIncrementOnHigh) {
      /* VMDATAL then VMDATAH, stepping after the high byte, no remap. */
      uint16_t *const vram = ppu->vram;
      uint32_t p = ppu->vramPointer, marked = ~0u;
      const uint32_t inc = ppu->vramIncrement;
      for (; k + 2 <= n; k += 2, sp += 2 * st) {
        vram[p & 0x7fff] = (uint16_t)(sp[0] | sp[st] << 8);
#if SNESRECOMP_PLANT == 2   /* (plant 2: one word in 128 of a DMA to VRAM wrong) */
        if ((p & 0x7f) == 0x55) vram[p & 0x7fff] ^= 0x0100;
#endif
        if (p >> 7 != marked) { marked = p >> 7; ppu_markVramDirty(ppu, (uint16_t)p); }
        p = (p + inc) & 0xffff;
      }
      ppu->vramPointer = (uint16_t)p;
      ppu->vramWriteCount += k;
    } else if (!off[1] && !off[2] && !off[3]) {
      const uint32_t words = n >> 1;
      if (bAdr == 0x04 && !ppu->oamSecondWrite && words) {
        /* OAMDATA: whole words, of the low table and then of the high one. */
        uint32_t w = 0, adr = ppu->oamAdr;
        bool high = ppu->oamInHigh;
        uint8_t lo = ppu->oamBuffer;
        if (!high) {
          uint16_t *const oam = ppu->oam;
          for (; w < words && !high; ++w, sp += 2 * st) {
            lo = sp[0];
            oam[adr] = (uint16_t)(lo | sp[st] << 8);
            adr = (adr + 1) & 0xff;
            high = adr == 0;
          }
          ppu->oamWriteCount += w;
        }
        const uint32_t first = w;
        for (; w < words && high; ++w, sp += 2 * st) {
          uint8_t *const h = ppu->highOam + ((adr & 0xf) << 1);
          h[0] = sp[0];
          h[1] = sp[st];
          adr = (adr + 1) & 0xff;
          high = adr != 0;
        }
        ppu->oamWriteCount += 2 * (w - first);
        ppu->oamAdr = (uint8_t)adr;
        ppu->oamInHigh = high;
        ppu->oamBuffer = lo;
        k = 2 * w;
      } else if (bAdr == 0x22 && !ppu->cgramSecondWrite && words) {
        uint16_t *const cgram = ppu->cgram;
        uint32_t adr = ppu->cgramPointer;
        uint8_t lo = 0;
        for (uint32_t w = 0; w < words; ++w, sp += 2 * st) {
          lo = sp[0];
          cgram[adr] = (uint16_t)(lo | sp[st] << 8);
          adr = (adr + 1) & 0xff;
        }
        ppu->cgramPointer = (uint8_t)adr;
        ppu->cgramBuffer = lo;
        ppu->cgramWriteCount += words;
        k = 2 * words;
      }
    }
    a += k * (uint32_t)step;
  }
#ifdef N64_DMA_STAT   /* bytes a word at a time, bytes one at a time, and the first shapes that went one at a time */
  { extern uint32_t g_dma_bulk_why[8]; extern void n64_platform_log(const char *fmt, ...);
    static int shown;
    g_dma_bulk_why[5] += k; g_dma_bulk_why[6] += n - k; g_dma_bulk_why[7] += src ? 0 : n;
    if (n - k > 8 && shown < 12) { shown++;
      n64_platform_log("[dmastat] a byte at a time: %lu of %lu bytes to $21%02x mode %u (VMAIN high %d remap %u step %u; OAM high %d second %d) from %s\n",
                       (unsigned long)(n - k), (unsigned long)n, bAdr, mode & 7, ppu->vramIncrementOnHigh, ppu->vramRemapMode,
                       ppu->vramIncrement, ppu->oamInHigh, ppu->oamSecondWrite, src ? "one piece" : "cart_read"); } }
#endif
  for (; k < n; k++, a += (uint32_t)step) {
    const uint8_t adr = (uint8_t)(bAdr + off[(offIndex + k) & 3]);
    ppu_writeData(ppu, adr, DMA_SRC(a));
  }
#undef DMA_SRC
  for (uint32_t k = n > 4 ? n - 4 : 0; k < n; k++)
    g_ppu_reg_stamp[(uint8_t)(bAdr + off[(offIndex + k) & 3]) & 0x3f] = base + k + 1;
  g_ppu_reg_writes = base + n;
}

void ppu_write_raw(Ppu* ppu, uint8_t adr, uint8_t val) {
  g_ppu_reg_stamp[adr & 0x3f] = ++g_ppu_reg_writes;
  ppu_wlog_note(adr, val);
  /* Every path into the PPU -- CPU stores, DMA, beam HDMA -- is history the
   * raster journal must see; recording here rather than in one caller is
   * what makes that true. */
  if (ppu == raster_machine_ppu())
    ppu_rasterRecord((uint16_t)(0x2100u | adr), g_snes->vPos, val);
//  if (adr != 24 && adr != 25)
//    printf("ppu_write(%d, %d)\n", adr, val);
  switch(adr) {
    case INIDISP & 0xff:
      ppu->inidisp = val;
      break;
    case OBSEL & 0xff:
      ppu->obsel = val;
      break;
    case OAMADDL & 0xff:
      ppu->oamaddl = val;
      ppu->oamAdr = val;
      ppu->oamInHigh = ppu->oamaddh & 1;
      ppu->oamSecondWrite = false;
      break;
    case OAMADDH & 0xff:
      ppu->oamaddh = val;
      ppu->oamInHigh = val & 1;
      ppu->oamAdr = ppu->oamaddl;
      ppu->oamSecondWrite = false;
      break;
    case 0x04:
      ppu_writeData(ppu, adr, val);
      break;
    case BGMODE & 0xff:
      /* Bits 4-7: 16x16 tiles for BG1-BG4 (PPU_bigTiles). Joe & Mac 2 sets
       * them; this was an assert from before large tiles were supported. */
      ppu->bgmode = val;
      break;
    case MOSAIC & 0xff:
      ppu->mosaic = val;
      ppu->mosaicStartLine = 0;// ppu->snes->vPos;
      break;
    case BG1SC & 0xff:
    case BG2SC & 0xff:
    case BG3SC & 0xff:
    case BG4SC & 0xff:
      ppu->bgXsc[adr - 7] = val;
      break;
    case BG12NBA & 0xff:
      ppu->bgTileAdr = ppu->bgTileAdr & 0xff00 | val;
      break;
    case BG34NBA & 0xff:
      ppu->bgTileAdr = ppu->bgTileAdr & 0xff | val << 8;
      break;
    case 0x0d: {
      ppu->m7matrix[6] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      // fallthrough to normal layer BG-HOFS
    }
    case 0x0f:
    case 0x11:
    case 0x13: {
      ppu->hScroll[(adr - 0xd) / 2] = ((val << 8) | (ppu->scrollPrev & 0xf8) | (ppu->scrollPrev2 & 0x7)) & 0x3ff;
      ppu->scrollPrev = val;
      ppu->scrollPrev2 = val;
      break;
    }
    case 0x0e: {
      ppu->m7matrix[7] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      // fallthrough to normal layer BG-VOFS
    }
    case 0x10:
    case 0x12:
    case 0x14: {
      ppu->vScroll[(adr - 0xe) / 2] = ((val << 8) | ppu->scrollPrev) & 0x3ff;
      ppu->scrollPrev = val;
      break;
    }
    case 0x15: {
      if((val & 3) == 0) {
        ppu->vramIncrement = 1;
      } else if((val & 3) == 1) {
        ppu->vramIncrement = 32;
      } else {
        ppu->vramIncrement = 128;
      }
      ppu->vramRemapMode = (val & 0xc) >> 2;
      ppu->vramIncrementOnHigh = val & 0x80;
      break;
    }
    case 0x16: {
      ppu->vramPointer = (ppu->vramPointer & 0xff00) | val;
      ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
      break;
    }
    case 0x17: {
      ppu->vramPointer = (ppu->vramPointer & 0x00ff) | (val << 8);
      ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
      break;
    }
    case 0x18:
    case 0x19:
      ppu_writeData(ppu, adr, val);
      break;
    case M7SEL & 0xff:
      ppu->m7sel = val;
      break;
    case 0x1b:
    case 0x1c:
    case 0x1d:
    case 0x1e:
      ppu->m7matrix[adr - 0x1b] = (val << 8) | ppu->m7prev;
      ppu->m7prev = val;
      break;
    case 0x1f:
    case 0x20:
      ppu->m7matrix[adr - 0x1b] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      break;
    case 0x21:
      ppu->cgramPointer = val;
      ppu->cgramSecondWrite = false;
      break;
    case 0x22:
      ppu_writeData(ppu, adr, val);
      break;
    case 0x23:
      ppu->windowsel = (ppu->windowsel & ~0xff) | val;
      break;
    case 0x24:
      ppu->windowsel = (ppu->windowsel & ~0xff00) | (val << 8);
      break;
    case 0x25:
      ppu->windowsel = (ppu->windowsel & ~0xff0000) | (val << 16);
      break;
    case 0x26:
      ppu->window1left = val;
      break;
    case 0x27:
      ppu->window1right = val;
      break;
    case 0x28:
      ppu->window2left = val;
      break;
    case 0x29:
      ppu->window2right = val;
      break;
    case WBGLOG & 0xff:
      ppu->wbgobjlog = ppu->wbgobjlog & 0xff00 | val;
      break;
    case WOBJLOG & 0xff:
      ppu->wbgobjlog = ppu->wbgobjlog & 0xff | val << 8;
      break;
    case TM & 0xff:
      ppu->screenEnabled[0] = val;
      break;
    case TS & 0xff:
      ppu->screenEnabled[1] = val;
      break;
    case TMW & 0xff:
      ppu->screenWindowed[0] = val;
      break;
    case TSW & 0xff:
      ppu->screenWindowed[1] = val;
      break;
    case CGWSEL & 0xff:
      ppu->cgwsel = val;
      break;
    case CGADSUB & 0xff:
      ppu->cgadsub = val;
      break;
    case COLDATA & 0xff:
      if (val & 0x80) ppu->fixedColor = (ppu->fixedColor & ~(0x1f << 10)) | (val & 0x1f) << 10; // blue
      if (val & 0x40) ppu->fixedColor = (ppu->fixedColor & ~(0x1f <<  5)) | (val & 0x1f) << 5;  // green
      if (val & 0x20) ppu->fixedColor = (ppu->fixedColor & ~(0x1f <<  0)) | (val & 0x1f) << 0;  // red
      break;
    case SETINI & 0xff:
      ppu->setini = val;
      break;
    default:
      break;
  }
}

#ifdef N64_TIME_CATS
/* (Time categories, time_cats.h: PPU register accesses count as I/O.) */
uint8_t ppu_read(Ppu* ppu, uint8_t adr) {
  const uint32_t prev = tcat_enter(TCAT_IO);
  const uint8_t v = ppu_read_raw(ppu, adr);
  tcat_leave(prev);
  return v;
}
void ppu_write(Ppu* ppu, uint8_t adr, uint8_t val) {
  const uint32_t prev = tcat_enter(TCAT_IO);
  ppu_write_raw(ppu, adr, val);
  tcat_leave(prev);
}
#endif
