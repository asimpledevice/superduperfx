#ifndef PPU_H
#define PPU_H

#include "../types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "saveload.h"
#include "ppu_registers.h"
#include "ppu_brightness.h"

typedef struct Ppu Ppu;

typedef struct BgLayer {
  uint16_t xhScroll;
  uint16_t xvScroll;
  bool xtilemapWider;
  bool xtilemapHigher;
  uint16_t xtilemapAdr;
  uint16_t xtileAdr;
  bool xxbigTiles;
  bool xxmosaicEnabled;
} BgLayer;

enum {
  kPpuXPixels = 256,
};

typedef uint16_t PpuZbufType;

/* Optional host objects composed at the OBJ stage, with normal background
 * priority, windows, brightness and color math. Pixels are RGB15; bit 15 marks
 * opacity (including opaque black). No guest palette/VRAM/OAM is replaced.
 * The caller owns the array and pixels until the next setter/reset. These are
 * presentation data, excluded from the generic guest snapshot; a title must
 * restore or regenerate them with its own state. */
typedef struct PpuExtraObject {
  int32_t x, y;
  uint16_t width, height, stride;
  uint8_t priority, math, oamSlot;
  uint32_t order; /* stable tie within oamSlot; zero is reserved for native OAM */
  const uint16_t *pixels;
} PpuExtraObject;

#define PPU_ALIGN8_PRE
#define PPU_ALIGN8_POST __attribute__((aligned(8)))
typedef PPU_ALIGN8_PRE struct PpuPixelPrioBufs {
  // This holds the prio in the upper 8 bits and the color in the lower 8 bits.
  //
  // 8-aligned because ClearBackdrop fills this through a uint64 pointer.
  // The array itself only needs 2, so any member landing on a 4-mod-8
  // offset aborts on ARM -- and which ones do shifts whenever a field
  // above them grows.
  PpuZbufType data[kPpuXPixels];
} PPU_ALIGN8_POST PpuPixelPrioBufs;
#undef PPU_ALIGN8_PRE
#undef PPU_ALIGN8_POST

/* Renderer-neutral host-overlay extraction. BG source values deliberately
 * match the PPU layer indices; OBJ is the fifth screen layer. Each source can
 * own one screen-space capture rectangle and one full-frame ARGB destination
 * surface. A caller can crop several independently placed graphics from one
 * captured bounding rectangle after scanout. */
typedef enum PpuOverlaySource {
  kPpuOverlaySource_Bg1 = 0,
  kPpuOverlaySource_Bg2 = 1,
  kPpuOverlaySource_Bg3 = 2,
  kPpuOverlaySource_Bg4 = 3,
  kPpuOverlaySource_Obj = 4,
  kPpuOverlaySource_Count = 5,
} PpuOverlaySource;

enum {
  /* Do not merge captured pixels back into either main or subscreen. The host
   * can then reinsert them without a duplicate remaining in renderBuffer. */
  kPpuOverlayFlag_RemoveFromGame = 1,
};

typedef struct PpuOverlayCapture {
  /* SNES screen coordinates after scroll/window/mosaic processing. Endpoints are
   * exclusive. y uses visible output coordinates (0 is the first scanline). */
  int16_t x0, x1;
  int16_t y0, y1;
  uint8_t flags;
  /* OBJ-only selector. Arming selects all objects for compatibility. Titles
   * can select a semantic slot range explicitly; count zero selects none. */
  uint8_t oamFirst, oamCount;
} PpuOverlayCapture;

enum {
  kPpuRenderFlags_NewRenderer = 1,
  // Preserve the established bit value for config/save compatibility.
  kPpuRenderFlags_NoSpriteLimits = 8,
};

typedef struct Layer {
  bool xmainScreenEnabled;
  bool xsubScreenEnabled;
  bool xmainScreenWindowed;
  bool xsubScreenWindowed;
} Layer;

typedef struct WindowLayer {
  bool xwindow1enabled;
  bool xwindow2enabled;
  bool xwindow1inversed;
  bool xwindow2inversed;
  uint8_t xmaskLogic;
} WindowLayer;

#define PPU_SAVESTATE_REGS_SIZE 0x40
#define PPU_SAVESTATE_MEM_SIZE 0x10420

struct Ppu {
  // Snes registers. Saved to snapshot. Need to be stable
  // -- START OF SNAPSHOT, 0x40 bytes
#define SNESRECOMP_PPU_REGISTER(type, name, array) type name array;
#include "ppu_register_fields.inc"
#undef SNESRECOMP_PPU_REGISTER
  // -- END OF SNAPSHOT

  // vram access
  uint16_t vramPointer;
  bool vramIncrementOnHigh;
  uint8_t vramRemapMode;
  uint8_t vramIncrement;
  uint16_t vramReadBuffer;
  // cgram access
  uint8_t cgramPointer;
  bool cgramSecondWrite;
  uint8_t cgramBuffer;
  // oam access
  uint8_t oamAdr;
  bool oamInHigh;
  bool oamSecondWrite;
  uint8_t oamBuffer;
  bool timeOver;
  bool rangeOver;
  uint8_t scrollPrev;
  uint8_t scrollPrev2;
  uint8_t mosaicStartLine;
  uint8_t m7prev;
  // mode 7 internal
  int32_t m7startX;
  int32_t m7startY;
  // settings
  bool evenFrame;
  bool frameOverscan; // if we are overscanning this frame (determined at 0,225)
  bool frameInterlace; // if we are interlacing this frame (determined at start vblank)
  // latching
  uint16_t hCount;
  uint16_t vCount;
  bool hCountSecond;
  bool vCountSecond;
  bool countersLatched;
  uint8_t lastMosaicModulo;
  uint8_t lastBrightnessMult;
  bool lineHasSprites;
  // Active kPpuRenderFlags_* set by PpuBeginDrawing. Kept outside the stable
  // snapshot region because it is host rendering policy, not emulated state.
  uint32_t renderFlags;
  PpuPixelPrioBufs bgBuffers[2];
  PpuPixelPrioBufs objBuffer;
  const PpuExtraObject *extraObjects;
  size_t extraObjectCount;
  uint16_t objectColors[kPpuXPixels];
  uint64_t objectOrder[kPpuXPixels];
  /* Per-source isolated priority pixels for generic host-overlay captures. */
  PpuPixelPrioBufs overlayBuffers[kPpuOverlaySource_Count];
  PpuOverlayCapture overlayCaptures[kPpuOverlaySource_Count];
  uint32_t renderPitch;
  uint8_t *renderBuffer;
  /* Optional host picture memory. Drawing only: CPU ports and save states
   * always use vram. The caller owns 32768 words until unbound. */
  const uint16_t *renderVram;
  uint32_t overlayRenderPitch[kPpuOverlaySource_Count];
  uint8_t *overlayRenderBuffer[kPpuOverlaySource_Count];
  uint8_t brightnessMult[32 + 31];
  uint8_t brightnessMultHalf[32 * 2];
  uint8_t mosaicModulo[kPpuXPixels];

  /* Host-only: bumped on every VRAM store (the $2118/$2119 ports, the 16-bit
   * fast path, and a save-state load). A frame-model host that snapshots the
   * picture per raster line compares it to tell whether VRAM changed since
   * its last copy -- a title that uploads character data in a mid-frame
   * forced blank (Yoshi's Island, line 217) otherwise gets one frame's OAM
   * drawn with the next frame's tiles. Not guest state; never serialized. */
  uint32_t vramWriteCount;
  /* Host-only, with vramWriteCount: bit (b & 31) of word b >> 5 is set when
   * a store reached 256-byte VRAM block b (word address >> 7), so a host
   * that mirrors VRAM can revisit only those blocks; the host clears bits
   * it has consumed. All set on reset and on a save-state load that
   * changed VRAM. Not guest state; never serialized. (Beside the counter:
   * a VRAM store writes both, and at the end of the struct these words
   * shared data-cache lines with the DMA channels that do the storing.) */
  uint32_t vramDirty[8];
  /* Host-only, same rule, for OAM ($2104, and a save-state load). Tells a
   * host WHEN the sprite table it is drawing was uploaded, so it can pair it
   * with whatever produced it. */
  uint32_t oamWriteCount;
  uint32_t cgramWriteCount; /* host-side change counter, like vram/oam above */

  // -- START OF SNAPSHOT, 0x10420 bytes
  uint16_t cgram[0x100];
  uint16_t oam[0x100];
  uint8_t highOam[0x20];
  uint16_t vram[0x8000];
  // -- END OF SNAPSHOT
};

/* Record a store to VRAM word address adr (Ppu.vramDirty). */
static inline void ppu_markVramDirty(Ppu *ppu, unsigned adr) {
  ppu->vramDirty[(adr >> 12) & 7] |= 1u << ((adr >> 7) & 31);
}

/* Both C and C++ consumers verify every field and the following device state.
 * The capture/serializer layout does not change with the compact interface. */
#ifdef __cplusplus
#define SNESRECOMP_PPU_LAYOUT_ASSERT(condition, message) static_assert(condition, message)
#else
#define SNESRECOMP_PPU_LAYOUT_ASSERT(condition, message) _Static_assert(condition, message)
#endif
#define SNESRECOMP_PPU_REGISTER(type, name, array) \
  SNESRECOMP_PPU_LAYOUT_ASSERT(offsetof(Ppu, name) == offsetof(SnesRenderRegisters, name), "PPU register offset: " #name);
#include "ppu_register_fields.inc"
#undef SNESRECOMP_PPU_REGISTER
SNESRECOMP_PPU_LAYOUT_ASSERT(offsetof(Ppu, vramPointer) == sizeof(SnesRenderRegisters), "PPU register prefix size");
SNESRECOMP_PPU_LAYOUT_ASSERT(PPU_SAVESTATE_REGS_SIZE == sizeof(SnesRenderRegisters), "serialized PPU register size");
#undef SNESRECOMP_PPU_LAYOUT_ASSERT

#define SPRITE_PRIO_TO_PRIO(prio, level6) (((prio) * 4 + 2) * 16 + 4 + (level6 ? 2 : 0))
#define SPRITE_PRIO_TO_PRIO_HI(prio) ((prio) * 4 + 2)

void PpuSetExtraObjects(Ppu *ppu, const PpuExtraObject *objects, size_t count);
/* Shared by the PPU and title renderers. Existing native objects must publish
 * order=(((slot-first_slot)&127)<<32), transparent pixels UINT64_MAX, and colors=0. x0 is the
 * screen coordinate of array element zero. Returns whether a pixel was added. */
bool PpuComposeExtraObjects(const PpuExtraObject *objects, size_t count,
    int y, int x0, size_t width, unsigned first_slot,
    uint16_t *depth, uint16_t *colors, uint64_t *order);
static inline uint16_t PpuPixelColor(const Ppu *ppu, uint16_t pixel, size_t x) {
  unsigned layer=(pixel>>8)&15;
  if (ppu->extraObjectCount && (layer==4 || layer==6) &&
      (ppu->objectColors[x]&0x8000)) return ppu->objectColors[x]&0x7fff;
  return ppu->cgram[pixel&255];
}

// Host-only debug render filter (SNESRECOMP_LAYER_MASK env; ppu.c). Guest
// state and savestates are untouched — this only gates final composition.
static inline const uint16_t *PpuRenderVram(const Ppu *ppu) {
  return ppu->renderVram ? ppu->renderVram : ppu->vram;
}
extern uint8_t g_snes_ppu_dbg_layer_mask;
#define IS_SCREEN_ENABLED(ppu, sub, layer) \
  (ppu->screenEnabled[sub] & g_snes_ppu_dbg_layer_mask & (1 << layer))
#define IS_SCREEN_WINDOWED(ppu, sub, layer) (ppu->screenWindowed[sub] & (1 << layer))
#define GET_WINDOW_FLAGS(ppu, layer) (ppu->windowsel >> (layer * 4))

#define PPU_brightness(ppu) (ppu->inidisp & 0xf)
#define PPU_forcedBlank(ppu) (ppu->inidisp & 0x80)

#define PPU_objSize(ppu) (ppu->obsel >> 5)
#define PPU_objTileAdr1(ppu) ((ppu->obsel & 7) << 13)
#define PPU_objTileAdr2(ppu) (PPU_objTileAdr1(ppu) + (((ppu->obsel & 0x18) + 8) << 9))

#define PPU_objPriority(ppu) (ppu->oamaddh & 0x80)

#define PPU_mode(ppu) (ppu->bgmode & 7)
#define PPU_bg3priority(ppu) (ppu->bgmode & 0x8)
#define PPU_bigTiles(ppu, layer) (ppu->bgmode >> layer & 0x10)

#define PPU_mosaicEnabled(ppu, layer) (ppu->mosaic & (1 << layer))
#define PPU_mosaicSize(ppu) ((ppu->mosaic >> 4) + 1)

#define PPU_bgTilemapWider(ppu, layer) (ppu->bgXsc[layer] & 0x1)
#define PPU_bgTilemapHigher(ppu, layer) (ppu->bgXsc[layer] & 0x2)
#define PPU_bgTilemapAdr(ppu, layer) ((ppu->bgXsc[layer] & 0xfc) << 8)
#define PPU_bgTileAdr(ppu, layer) ((ppu->bgTileAdr >> (layer * 4) & 0xf) << 12)

#define PPU_m7xFlip(ppu) (ppu->m7sel & 0x1)
#define PPU_m7yFlip(ppu) (ppu->m7sel & 0x2)
#define PPU_m7charFill(ppu) (ppu->m7sel & 0x40)
#define PPU_m7largeField(ppu) (ppu->m7sel & 0x80)

#define PPU_directColor(ppu) ((ppu->cgwsel & 0x1) != 0)
#define PPU_addSubscreen(ppu) ((ppu->cgwsel & 0x2) != 0)
#define PPU_preventMathMode(ppu) (ppu->cgwsel >> 4 & 0x3)
#define PPU_clipMode(ppu) (ppu->cgwsel >> 6 & 0x3)

#define PPU_mathEnabled(ppu) (ppu->cgadsub & 0x3f)
#define PPU_halfColor(ppu) ((ppu->cgadsub & 0x40) != 0)
#define PPU_subtractColor(ppu) ((ppu->cgadsub & 0x80) != 0)

#define PPU_fixedColorR(ppu) (ppu->fixedColor & 0x1f)
#define PPU_fixedColorG(ppu) (ppu->fixedColor >> 5 & 0x1f)
#define PPU_fixedColorB(ppu) (ppu->fixedColor >> 10 & 0x1f)

#define PPU_interlace(ppu) ((ppu->setini & 0x1) != 0)
#define PPU_objInterlace(ppu) ((ppu->setini & 0x2) != 0)
#define PPU_overscan(ppu) ((ppu->setini & 0x4) != 0)
#define PPU_pseudoHires(ppu) ((ppu->setini & 0x8) != 0)
#define PPU_m7extBg(ppu) ((ppu->setini & 0x40) != 0)

enum {
  kWindow1Inversed = 1,
  kWindow1Enabled = 2,
  kWindow2Inversed = 4,
  kWindow2Enabled = 8,
};

Ppu* ppu_init(void);
void ppu_free(Ppu* ppu);
void ppu_reset(Ppu* ppu);
bool ppu_checkOverscan(Ppu* ppu);
void ppu_handleVblank(Ppu* ppu);
void ppu_runLine(Ppu* ppu, int line);
/* Native image producers still need the live PPU's line/status work. Omit
 * color rasterization only when the caller owns that line's final pixels. */
void ppu_runLineState(Ppu* ppu, int line);
/* Opt-in for a host whose PPU's OAM changes only through ppu_write ($2104
 * and DMA to it) and ppu_saveload, which bump oamWriteCount: per-line sprite
 * evaluation without pixels then validates its cached line table by that
 * counter instead of comparing all of OAM on every line. Do not call it for a
 * PPU whose OAM is written directly (tests, debuggers, raster replays). One
 * PPU at a time; NULL turns it off. */
void ppu_set_oam_write_tracking(const Ppu *ppu);
/* Render an immutable caller-owned PPU copy, without recording another live
 * hardware line. Used for explicit reference-image/readback requests. */
void ppu_drawCapturedLine(Ppu* ppu, int line, bool pixels);

/* Render a private picture using the ordinary pixel algorithms, without
 * publishing live scanout/debug/write-journal or status effects.
 * line0 prepares mosaic only; lines1..240 write output row(line-1). The caller
 * owns a detached Ppu and all bound output/overlay storage, which must not
 * alias the live machine. Existing field parity is used as supplied.
 * Invalid lines, NULL and the live machine's Ppu are ignored. This is picture
 * drawing only: it does not replay register writes or advance the console. */
void PpuDrawDetachedLine(Ppu *ppu, int line);

void ppu_sec_reset(void);
void ppu_sec_read(double *eval, double *line, double *bg, double *spr,
                  double *compose, double *hdma);
uint8_t ppu_read(Ppu* ppu, uint8_t adr);
void ppu_write(Ppu* ppu, uint8_t adr, uint8_t val);
/* A DMA to the data ports as one run (ppu.c). */
bool ppu_dmaRunOk(uint8_t bAdr, uint8_t mode);
struct Cart;
void ppu_dmaRun(Ppu* ppu, uint8_t bAdr, uint8_t mode, unsigned offIndex,
                const uint8_t *src, struct Cart *cart, uint8_t bank, uint32_t a, int step, uint32_t n);
#ifdef N64_TIME_CATS
uint8_t ppu_read_raw(Ppu* ppu, uint8_t adr);
void ppu_write_raw(Ppu* ppu, uint8_t adr, uint8_t val);
#endif
/* Notified on every CPU write to VRAM through $2118/$2119, with the BYTE
 * address written and the value. Mirrors snes_set_wram_write_log_hook():
 * a host can name the instruction responsible, which the AOT-side
 * watchpoints cannot do on the interp816 path. Unset by default. */
typedef void (*PpuVramWriteLogHook)(uint32_t byte_addr, uint8_t value);
void ppu_set_vram_write_log_hook(PpuVramWriteLogHook hook);

/* Raster journal — per-line replay of mid-field PPU register writes for
 * frame-model hosts. See the block comment in ppu.c. The beam cuts it into
 * fields at V=225 (ppu_rasterFieldBoundary); ppu_write records every display
 * register write with the beam line. A host arms it with ppu_rasterBegin and
 * brackets its render loop with RenderBegin / ApplyLine per line / RenderEnd. */
void ppu_rasterBegin(Ppu *ppu);
/* Isolated native loaders may change registers/beam time on a scratch
 * timeline. Keep those writes out of the live field replay and write log. */
void ppu_setGuestScope(bool active);
void ppu_rasterRenderBegin(Ppu *ppu);
void ppu_rasterRenderEnd(Ppu *ppu);
int  ppu_rasterTakeHdmaen(uint8_t *out);
void ppu_rasterRecord(uint16_t reg, uint16_t line, uint8_t val);
void ppu_rasterApplyLine(Ppu *ppu, int line);
int  ppu_rasterQuietTo(int line, int last);
void ppu_linesRepeated(int line);
bool ppu_lineStateKnown(Ppu *ppu, int line, bool has_sprites);
/* Called by the beam walk when it reaches V=225. */
void ppu_rasterFieldBoundary(void);
/* Disarm, for a machine rebuild (session reset). */
void ppu_rasterReset(void);
/* Build-specific journal context, captured between CPU/render passes. */
size_t ppu_rasterStateSize(void);
bool ppu_rasterStateSave(SaveLoadInfo *sli);
bool ppu_rasterStateLoad(SaveLoadInfo *sli);
bool ppu_rasterStateValid(const void *data, size_t size);

/* Scanout latch bypass — set by the debug server around render_inject so an
 * injected OAM/CGRAM state is rendered as given. A frame-model host that
 * latches OAM/CGRAM at the frame's start (hardware scans out the state as of
 * line 0; a mid-frame DMA below the sprites belongs to the NEXT scanout)
 * must honor this flag in its draw_ppu_frame and render the LIVE state when
 * it is set. Default 0. */
extern int g_ppu_scanout_latch_bypass;
int  ppu_rasterDebugDump(char *out, int cap);

int  ppu_rasterDebugDump(char *out, int cap);
/* Always-on PPU register write journal (every build, Release included).
 *
 * Every $2100-$2133 write except the bulk data ports ($2104 OAMDATA, $2118/
 * $2119 VMDATA, $2122 CGDATA) lands in a fixed ring, tagged with the frame
 * counter, the raster line it takes effect on, and who wrote it. It is the
 * recomp half of the per-line register diff against the oracle (snesref's
 * `<tag>.ppuw.tsv`): a layer that is wrong on some lines is a register whose
 * per-line value differs, and a write journal says which one and who wrote it.
 * Probes query it; nothing arms it.
 *
 * Line attribution: a write made before ppu_runLine(L) of the frame being
 * rasterized belongs to line L. Writes made after the raster walk ends (the
 * next frame's CPU half) carry line kPpuWlogPreRaster and the frame counter of
 * the frame just drawn -- ppu_wlog_collect() files them under the following
 * frame, which is the one they affect. */
enum {
  kPpuWlogCpu = 0, kPpuWlogDma = 1, kPpuWlogHdma = 2, kPpuWlogReplay = 3,
};
enum { kPpuWlogPreRaster = 225 };
typedef struct PpuWlogEntry {
  uint32_t frame;
  int16_t line;     /* 0..224, or -1 in collect() output = before the raster */
  uint16_t reg;     /* CPU address: $21xx, or $420C */
  uint8_t val;
  uint8_t src;      /* kPpuWlog* */
} PpuWlogEntry;
extern uint8_t g_ppu_wlog_src;
/* Writes that affected drawn frame `frame`, oldest first. Returns the count
 * copied (<= cap); *lost is set when the ring has already evicted part of that
 * frame. */
int ppu_wlog_collect(uint32_t frame, PpuWlogEntry *out, int cap, int *lost);
/* HDMAEN is not a PPU register but decides which lines HDMA touches, so the
 * $420C write path journals itself too. */
void ppu_wlog_note_reg(uint16_t reg, uint8_t val);
/* The frame counter and raster line a write made NOW is attributed to, by the
 * same rule as the journal. Lets other always-on rings (the DMA ring) file
 * their events on the line they affect. */
void ppu_wlog_position(uint32_t *frame, int16_t *line);

void ppu_saveload(Ppu *ppu, SaveLoadInfo *sli);
void PpuBeginDrawing(Ppu *ppu, uint8_t *pixels, size_t pitch, uint32_t render_flags);

/* Rollback seam for PPU state that lives WITHIN a frame.
 *
 * ppu_saveload serializes the register window inidisp..cgwsel and the
 * cgram/oam/vram memories. Everything below sits outside it, correctly so for
 * a SAVESTATE: it is taken at a frame boundary, where ppu_handleVblank has
 * just reloaded the OAM write port from oamaddl/oamaddh.
 *
 * A ROLLBACK snapshot is taken MID-frame -- run-ahead and netplay resim both
 * snapshot after the CPU half of the frame and before the render half that
 * calls ppu_handleVblank -- so this state is live across exactly the boundary
 * being rewound. Leaving it out let a speculative frame's $2104 writes walk
 * oamAdr forward and kept that walk after the restore, so the real frame then
 * wrote sprite attributes to the wrong OAM slots. */
typedef struct PpuRollbackResidue {
  /* Whole-program hosts can yield in the middle of a VRAM/CGRAM upload or
   * a write-twice/latch read. These ports lie outside the device blob. */
  uint16_t vramPointer, vramReadBuffer;
  uint8_t vramIncrementOnHigh, vramRemapMode, vramIncrement;
  uint8_t cgramPointer, cgramSecondWrite, cgramBuffer;
  uint8_t scrollPrev, scrollPrev2, m7prev, mosaicStartLine;
  int32_t m7startX, m7startY;
  uint16_t hCount, vCount;
  uint8_t hCountSecond, vCountSecond, countersLatched;
  uint8_t timeOver, rangeOver, evenFrame, frameOverscan, frameInterlace;
  uint8_t  oamAdr;
  uint8_t  oamInHigh;
  uint8_t  oamSecondWrite;
  uint8_t  oamBuffer;
} PpuRollbackResidue;

void ppu_rb_residue_get(const Ppu *ppu, PpuRollbackResidue *out);
void ppu_rb_residue_set(Ppu *ppu, const PpuRollbackResidue *in);

// Renderer-neutral host-overlay extraction (opt-in; see
// docs/HOST_OVERLAY_EXTRACTION.md). Default behavior is unchanged: with no
// surface bound and no capture rectangle set, every source is a deterministic
// no-op and the layer stays composited into renderBuffer exactly as before.

// Clear/bind persistent transparent ARGB host-overlay surfaces. Bindings survive
// ppu_reset; capture rectangles do not and are configured by game policy each
// frame. Surfaces are 256 pixels wide and use the same full-frame
// coordinate system as renderBuffer.
// Passing NULL disables extraction for that source. Call ClearBindings once
// after PPU creation so a frontend can explicitly own all optional surfaces.
void PpuClearOverlayBindings(Ppu *ppu);
bool PpuBindOverlaySurface(Ppu *ppu, PpuOverlaySource source,
                           uint8_t *pixels, size_t pitch);

// Clear per-frame capture policy, then configure an arbitrary screen-space
// rectangle from BG1-BG4 or OBJ. With RemoveFromGame, pixels inside the rect
// are omitted from both main and subscreen while still exported with palette,
// transparency, windows, mosaic, and master brightness resolved. Coverage:
// Mode 1 BG1/BG2 (4bpp) and BG3 (2bpp), and Mode 7 BG1; other modes/layers
// leave the source inactive.
void PpuClearOverlayCaptures(Ppu *ppu);
bool PpuSetOverlayCapture(Ppu *ppu, PpuOverlaySource source,
                          int x, int y, int width, int height, uint8_t flags);

// Select a contiguous OAM slot range for an already configured OBJ capture.
// The game remains responsible for validating what those slots represent.
bool PpuSetOverlayOamRange(Ppu *ppu, uint8_t first, uint8_t count);

#endif
