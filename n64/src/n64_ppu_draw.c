/* RDP backend, libdragon half: composite a built frame. See n64_ppu_rdp.h. */
#include <libdragon.h>
#include <string.h>

#include "n64_ppu_rdp.h"
#include "n64_ppu_build.h"   /* (n64_ppu_compose_line: also without the scene) */
#include "n64_platform.h"
#include "n64_memeq.h"

enum { kOx = 32, kOy = 8 };   /* SNES picture position in the 320x240 display */

#ifdef N64_PRESENT_PROF
/* Present's RDP-command phase split (ticks): 0 scene BG passes, 1 scene
 * sprite passes, 2 plane and software-line uploads, 3 rdpq_detach_wait,
 * 4 CPU waiting for a free RSP queue buffer during the phase (inside the
 * others). With N64_PRESENT_RSPSPLIT, the RSP is drained after each part
 * (g_present_rspw: 0 work queued before the phase, 1 BG, 2 sprites,
 * 3 planes and the rest), so each wait is that part's RSP time, plus any
 * audio work Red runs meanwhile. Measurement only. */
uint32_t g_present_split[5], g_present_rspw[4];
#define SPLIT_T() TICKS_READ()
#define SPLIT_ADD(i, t) (g_present_split[i] += TICKS_READ() - (t))
#ifdef N64_PRESENT_RSPSPLIT
#define RSPW(i) do { const uint32_t t_ = TICKS_READ(); rspq_wait(); g_present_rspw[i] += TICKS_READ() - t_; } while (0)
#else
#define RSPW(i) ((void)0)
#endif
#else
#define SPLIT_T() 0u
#define SPLIT_ADD(i, t) ((void)(t))
#define RSPW(i) ((void)0)
#endif

static bool rows_any(const uint32_t *bits, int a, int b) {
  for (int r = a; r < b; ++r)
    if (bits[r >> 5] & (1u << (r & 31))) return true;
  return false;
}

static uint16_t s_sw16[N64PPU_LINES * 256] __attribute__((aligned(16)));
/* -DN64_COMPOSE_RSPTIME: the time of a composed line, us, [0] on the RSP
 * (waited for) and [1] on the CPU, [][0] the last band of 100 lines or more
 * and [][1] the slowest such band. With COMPOSE_RSP=1 the frames alternate
 * between the two, so one ROM measures both (and RENDER=2 checks both). */
uint32_t g_compose_us[2][2];
static uint32_t s_draw_frames;
static void compose_time(int who, uint32_t ticks, int lines) {
  if (lines < 100) return;
  const uint32_t us = (uint32_t)(TICKS_TO_US((uint64_t)ticks) / (uint32_t)lines);
  g_compose_us[who][0] = us;
  if (us > g_compose_us[who][1]) g_compose_us[who][1] = us;
}
#if N64_COMPOSE_RSP
#include "cmp_rsp.h"
#endif

#ifdef N64_SCENE_LOADSTAT
static bool s_ls_dirty = true;
#define LS_DIRTY() (s_ls_dirty = true)
#else
#define LS_DIRTY() ((void)0)
#endif

static void draw_rows16(int a, int b);
static void draw_software_lines(const N64PpuFrame *f, int a, int b) {
  for (int r = a; r < b; ++r) {
    const uint32_t *src = f->sw_rows + (size_t)r * 256;
    uint16_t *dst = s_sw16 + (size_t)r * 256;
    for (int x = 0; x < 256; ++x) {
      const uint32_t p = src[x];
      dst[x] = (uint16_t)((((p >> 19) & 31) << 11) | (((p >> 11) & 31) << 6) |
                          (((p >> 3) & 31) << 1) | 1);
    }
  }
  draw_rows16(a, b);
}

/* Rows [a, b) of s_sw16 as they are (software and composed lines). */
static void draw_rows16(int a, int b) {
  data_cache_hit_writeback(s_sw16 + (size_t)a * 256, (size_t)(b - a) * 512);
  surface_t s = surface_make(s_sw16, FMT_RGBA16, 256, N64PPU_LINES, 512);
  rdpq_set_scissor(0, 0, 320, 240);
  rdpq_set_mode_copy(false);
  for (int y = a; y < b; y += 8) {
    const int y1 = y + 8 < b ? y + 8 : b;
    rdpq_tex_upload_sub(TILE0, &s, NULL, 0, y, 256, y1); LS_DIRTY();
    rdpq_texture_rectangle(TILE0, kOx, kOy + y, kOx + 256, kOy + y1, 0, y);
  }
}

/* Draws one plane's rows [a, b) with palette tl (TLUT already loaded). */
int g_n64ppu_strips[N64PPU_PLANES];
/* Draws rows [a, b) of a plane in 8-row strips; rows selects which strips
 * hold pixels for this pass. */
static void draw_plane(const N64PpuFrame *f, int p, const uint32_t *rows, int a, int b) {
  surface_t s = surface_make(f->plane[p], FMT_CI8, N64PPU_STRIDE, N64PPU_LINES, N64PPU_STRIDE);
  for (int y = a & ~7; y < b; y += 8) {
    const int y0 = y < a ? a : y;
    const int y1 = y + 8 < b ? y + 8 : b;
    if (!rows_any(rows, y0, y1)) continue;
    g_n64ppu_strips[p]++;
    /* An 8-row window of the plane, uploaded whole and sampled from (0,0).
     * Write back exactly the rows the RDP is about to read. */
    data_cache_hit_writeback(f->plane[p] + (size_t)y * N64PPU_STRIDE, 8 * N64PPU_STRIDE);
    surface_t strip = surface_make_sub(&s, N64PPU_PAD, y, 256, 8);
    rdpq_tex_upload(TILE0, &strip, NULL); LS_DIRTY();
    rdpq_texture_rectangle(TILE0, kOx, kOy + y0, kOx + 256, kOy + y1, 0, y0 - y);
  }
}

static int s_loaded_tlut = -1;

static void use_tlut(const N64PpuFrame *f, int t) {
  if (t == s_loaded_tlut) return;
  rdpq_tex_upload_tlut((uint16_t *)f->tlut[t], 0, 256);
  s_loaded_tlut = t;
}

#if N64PPU_SCENE
/* Scene builder, step 4 (docs/n64/PPU_DESIGN.md): main-screen BG passes
 * drawn as copy-mode texture rectangles from the tile cache (n64/rsptile)
 * with quads from n64_ppu_scene.c, instead of the expanded planes. The
 * frame description supplies each line's BG registers and CGRAM; the VRAM
 * snapshot (rspbg) supplies the tilemaps and the tile cache's source.
 * Passes with a colour-window clip keep the planes. */
#include "bg_rsp.h"
#include "n64_ppu_build.h"
#include "n64_ppu_desc.h"
#include "n64_ppu_scene.h"
#include "snes/ppu.h"
#include "tile_cache.h"
#include "scene_layout.h"
#include "scene_rsp.h"

static bool s_scene_init;
static uint32_t s_scene_vram_count = ~0u;
static const uint16_t *s_scene_vram;
uint32_t g_scene_mode_passes[8];
uint32_t g_scene_sync_blocks;   /* VRAM blocks the tile cache revisited */   /* BG passes per N64PPU_SCENE_TL_* */
uint32_t g_scene_quads, g_scene_passes, g_scene_ticks, g_scene_tlut_ticks, g_scene_sync_ticks;
/* TLUTs for this frame: [cgram version][kind]: TC_TLUT_16 for 4bpp
 * layers, TC_TLUT_2BPP with the OBJ half for 2bpp (palette base in the low
 * half), keyed by brightness and base. */
#ifndef N64PPU_SCENE_TLUTS
#define N64PPU_SCENE_TLUTS 64
#endif
enum { kSceneTluts = N64PPU_SCENE_TLUTS };
uint32_t g_scene_tlut_recycles;   /* times a frame needed more TLUTs than there are slots */
static uint16_t s_scene_tlut[kSceneTluts][256] __attribute__((aligned(16)));
static struct { int cgram; uint8_t bright, kind, base, mode, mflags; uint16_t fixed; } s_scene_tkey[kSceneTluts];
static int s_scene_ntlut;
/* Per CGRAM version, the RSP's copy for this frame's TLUTs. */
static uint16_t s_scene_cgcopy[N64PPU_DESC_MAX_CGRAMS][256] __attribute__((aligned(16)));
static uint32_t s_scene_cgcopy_of[N64PPU_DESC_MAX_CGRAMS], s_scene_frame;

static void scene_frame_begin(void) {
  if (!s_scene_init) {
    n64_tile_cache_init(TC_FMT_2BPP | TC_FMT_4BPP);
    n64_scene_rsp_init();
    s_scene_init = true;
  }
  s_scene_ntlut = 0;
  s_scene_frame++;
  uint32_t count;
  const uint16_t *snap = n64_bgrsp_snapshot(&count);
  s_scene_vram = snap;
  if (!snap || count == s_scene_vram_count) return;
  s_scene_vram_count = count;
  /* The RDP may still be drawing from the caches: let it finish first. */
  const uint32_t t0 = TICKS_READ();
  rdpq_fence();
  /* Only the blocks stored to since the last sync (the first sync takes
   * everything: the caches start from zero VRAM). */
  static bool s_synced;
  uint32_t dirty[8];
  n64_ppu_build_take_vram_dirty(dirty);
  if (!s_synced) memset(dirty, 0xff, sizeof dirty);
  s_synced = true;
  g_scene_sync_blocks += n64_tile_cache_sync_dirty(snap, dirty); LS_DIRTY();
  data_cache_hit_invalidate((void *)((uintptr_t)snap & ~15u), 0x10000 + 16);
  g_scene_sync_ticks += TICKS_READ() - t0;
}

/* The TLUT for a band's CGRAM version and registers: tile cache
 * arrangement `kind` (palette base `base` for 2bpp) in colour mode `mode`
 * (N64PPU_SCENE_TL_*: plain, clipped to black, subscreen math, math with
 * the backdrop clipped). */
static const uint16_t *scene_tlut(const N64PpuBand *band, unsigned kind, unsigned base,
                                  unsigned mode) {
  const Ppu *regs = (const Ppu *)&band->regs;
  const int cgram = band->cgram;
  const unsigned bright = PPU_brightness(regs);
  unsigned mflags = mode >= N64PPU_SCENE_TL_MATH
      ? (PPU_subtractColor(regs) ? 1u : 0u) | (PPU_halfColor(regs) ? 2u : 0u) : 0u;
  const bool fix = mode >= N64PPU_SCENE_TL_FIXED;
  const unsigned fixed = fix ? regs->fixedColor : 0u;
  if (fix && PPU_addSubscreen(regs)) mflags |= 4u;
  for (int i = 0; i < s_scene_ntlut; ++i)
    if (s_scene_tkey[i].cgram == cgram && s_scene_tkey[i].bright == bright &&
        s_scene_tkey[i].kind == kind && s_scene_tkey[i].base == base &&
        s_scene_tkey[i].mode == mode && s_scene_tkey[i].mflags == mflags &&
        s_scene_tkey[i].fixed == fixed)
      return s_scene_tlut[i];
  if (s_scene_ntlut == kSceneTluts) {
    /* Every slot holds a TLUT that queued RSP or RDP work may still read.
     * Let all of it finish, then use the slots again. (Returning without a
     * TLUT here used to drop the layer: its plane rows are never built on a
     * line the scene draws.) Slow, and not expected: a frame has a few
     * CGRAM versions and brightness levels, not 64. */
    rdpq_fence();
    rspq_wait();
    s_scene_ntlut = 0;
    s_loaded_tlut = -1;
    g_scene_tlut_recycles++;
  }
  const int i = s_scene_ntlut++;
  s_scene_tkey[i].cgram = cgram;
  s_scene_tkey[i].bright = (uint8_t)bright;
  s_scene_tkey[i].kind = (uint8_t)kind;
  s_scene_tkey[i].base = (uint8_t)base;
  s_scene_tkey[i].mode = (uint8_t)mode;
  s_scene_tkey[i].mflags = (uint8_t)mflags;
  s_scene_tkey[i].fixed = (uint16_t)fixed;
  const uint32_t t0 = TICKS_READ();
  const uint16_t *cg = n64_ppu_desc()->cgram[cgram];
  if (mode == N64PPU_SCENE_TL_PLAIN) {
    /* On the RSP (TileCmd_Tlut), from this frame's own copy of the CGRAM
     * version: the description's copy is rewritten by the next frame's
     * replay, possibly before the RSP gets to it. The RSP writes the TLUT
     * before it runs the rdpq commands that load it. */
    if (s_scene_cgcopy_of[cgram] != s_scene_frame) {
      memcpy(s_scene_cgcopy[cgram], cg, 512);
      s_scene_cgcopy_of[cgram] = s_scene_frame;
    }
    n64_tile_cache_tlut(s_scene_cgcopy[cgram], bright, kind, base, 0x100, s_scene_tlut[i]);
  } else {
    /* Black and math palettes (subscreen, clipped spans) on the CPU. */
    n64_ppu_scene_tlut(cg, (const struct Ppu *)regs, kind, base, mode, s_scene_tlut[i]);
    data_cache_hit_writeback(s_scene_tlut[i], 512);
  }
  g_scene_tlut_ticks += TICKS_READ() - t0;
  return s_scene_tlut[i];
}

#ifdef N64_SCENE_LOADSTAT
/* Statistics only: the TMEM loads a command's tiles would need when tiles
 * are loaded in aligned groups of G and S groups are kept (least recently
 * used replaced), for the policies below. TMEM's lower half holds 32 CI4
 * tiles, so G * S <= 32. Policy 0 is today's: a load a tile. */
static const struct { uint8_t g, s; } kLsPol[] = {{1, 1}, {32, 1}, {16, 2}, {8, 4}, {4, 8}, {2, 16}, {8, 1}, {4, 1}};
#define LS_NPOL (sizeof kLsPol / sizeof kLsPol[0])
uint32_t g_ls_loads[2][LS_NPOL], g_ls_tiles[2], g_ls_cmds[2];
static struct { int32_t slot[16]; uint32_t age[16]; } s_ls[LS_NPOL];
static uint32_t s_ls_clock;
/* N64_SCENE_LOADSTAT=2: the groups stay loaded from one command to the next
 * until something else loads a texture or the cache changes (ls_dirty). */
static void ls_begin(int kind) {
  if (N64_SCENE_LOADSTAT + 0 < 2 || s_ls_dirty)
    for (unsigned p = 0; p < LS_NPOL; ++p)
      for (int i = 0; i < 16; ++i) s_ls[p].slot[i] = -1;
  s_ls_dirty = false;
  g_ls_cmds[kind]++;
}
static void ls_tile(int kind, unsigned tile) {
  g_ls_tiles[kind]++;
  ++s_ls_clock;
  for (unsigned p = 0; p < LS_NPOL; ++p) {
    const int32_t grp = (int32_t)(tile / kLsPol[p].g);
    int hit = -1, old = 0;
    for (int i = 0; i < kLsPol[p].s; ++i) {
      if (s_ls[p].slot[i] == grp) hit = i;
      if (s_ls[p].age[i] < s_ls[p].age[old] || s_ls[p].slot[i] < 0) old = s_ls[p].slot[old] < 0 ? old : i;
    }
    if (p == 0 || hit < 0) {
      g_ls_loads[kind][p]++;
      hit = old;
      s_ls[p].slot[hit] = grp;
    }
    s_ls[p].age[hit] = s_ls_clock;
  }
}
static bool ls_empty(const uint8_t *e, unsigned tile) { return e && (e[tile >> 3] >> (tile & 7) & 1); }
#endif

/* Draws BG layer `layer`'s tiles of priority `hi` over rows [a, b) (within
 * the current scissor). Returns false when it cannot (the caller draws the
 * plane). */
static bool scene_draw_bg_(int layer, bool hi, int a, int b, int sx0, int sx1, unsigned mode, bool blend);
static bool scene_draw_bg(int layer, bool hi, int a, int b, int sx0, int sx1, unsigned mode, bool blend) {
  const uint32_t t0 = TICKS_READ();
  const bool r = scene_draw_bg_(layer, hi, a, b, sx0, sx1, mode, blend);
  if (r) g_scene_mode_passes[mode & 7]++;
  else {
    static int n;
    if (n++ < 8) n64_platform_log("[scene] BG pass refused: layer %d mode %u rows %d-%d, tluts %d\n",
                                  layer, mode, a, b, s_scene_ntlut);
  }
  g_scene_ticks += TICKS_READ() - t0;
  return r;
}
static bool scene_draw_bg_(int layer, bool hi, int a, int b, int sx0, int sx1, unsigned tmode, bool blend) {
  if (!s_scene_vram) return false;
  const N64PpuDesc *d = n64_ppu_desc();
  static N64SceneQuad q[33 * 29];
  bool copy_mode = false;
  for (int k = 0; k < d->nbands; ++k) {
    const N64PpuBand *band = &d->band[k];
    const int r0 = band->y0 - 1 > a ? band->y0 - 1 : a;
    const int r1 = band->y1 < b ? band->y1 : b;   /* y1 inclusive line = row y1 - 1 */
    if (r0 >= r1) continue;
    const Ppu *regs = (const Ppu *)&band->regs;
    const int mode = PPU_mode(regs);
    if (mode > 1) return false;
    const int bpp = (mode == 0 || layer == 2) ? 2 : 4;
    const unsigned pal_base = mode == 0 ? 32u * (unsigned)layer : 0;
    const N64SceneBg bg = {.hs = regs->hScroll[layer], .vs = regs->vScroll[layer],
                           .xsc = regs->bgXsc[layer], .bpp = (uint8_t)bpp,
                           .tileadr = (uint16_t)PPU_bgTileAdr(regs, layer),
                           .big = PPU_bigTiles(regs, layer) ? 1 : 0};
    const uint16_t *tl = scene_tlut(band, bpp == 4 ? TC_TLUT_16 : TC_TLUT_2BPP, pal_base, tmode);
    if (!tl) return false;
    if (!copy_mode) {
      if (blend) {
        /* 50% over the framebuffer: alpha 128 where the texel is opaque. */
        rdpq_set_mode_standard();
        rdpq_mode_tlut(TLUT_RGBA16);
        rdpq_mode_filter(FILTER_POINT);
        rdpq_mode_alphacompare(1);
        rdpq_mode_combiner(RDPQ_COMBINER1((ZERO, ZERO, ZERO, TEX0), (TEX0, ZERO, PRIM, ZERO)));
        rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
        rdpq_set_prim_color(RGBA32(255, 255, 255, 128));
      } else {
        rdpq_set_mode_copy(true);
        rdpq_mode_tlut(TLUT_RGBA16);
      }
      copy_mode = true;
    }
    rdpq_tex_upload_tlut((uint16_t *)tl, 0, 256);
    s_loaded_tlut = -1;
    const uint8_t *cache = bpp == 4 ? n64_tile_cache_c4() : n64_tile_cache_c2();
    /* The RSP reads the tilemaps and emits the rectangles, at most 32 rows
     * a command: at most five tile rows of 33 tiles at 56 bytes, ~9.3 KB of
     * RDP commands, under RSPQ_RDP_ROOM, so a command never waits for the
     * RDP once Red has started it (docs/n64/PPU_DESIGN.md). */
#ifdef N64_SCENE_LOADSTAT
    for (int c0 = r0; c0 < r1; c0 += 32) {
      const uint8_t *em = (const uint8_t *)((uintptr_t)(bpp == 4 ? n64_tile_cache_empty4() : n64_tile_cache_empty2()) | 0xA0000000u);
      const int n = n64_scene_bg(&bg, s_scene_vram, c0, c0 + 32 < r1 ? c0 + 32 : r1, q, (int)(sizeof q / sizeof q[0]));
      ls_begin(0);
      for (int i = 0; i < n; ++i) {
        if (!(q[i].flags & N64SCENE_PRIO) != !hi) continue;
        if ((q[i].x0 > sx0 ? q[i].x0 : sx0) >= (q[i].x0 + 8 < sx1 ? q[i].x0 + 8 : sx1)) continue;
        if (ls_empty(em, q[i].tile)) continue;
        ls_tile(0, q[i].tile + (bpp == 4 ? 0 : 0x10000u));
      }
    }
#endif
    for (int c0 = r0; c0 < r1; c0 += 32)
      n64_scene_rsp_bg(s_scene_vram, cache,
                       bpp == 4 ? n64_tile_cache_empty4() : n64_tile_cache_empty2(), bg.hs, bg.vs,
                       bg.xsc, bpp, bg.big, bg.tileadr, c0, c0 + 32 < r1 ? c0 + 32 : r1, hi, sx0, sx1, kOx, kOy, blend);
    continue;
    const int n = n64_scene_bg(&bg, s_scene_vram, r0, r1, q, (int)(sizeof q / sizeof q[0]));
    for (int i = 0; i < n; ++i) {
      if (!(q[i].flags & N64SCENE_PRIO) != !hi) continue;
      surface_t t = surface_make((void *)(cache + (size_t)q[i].tile * TC_CI4_TILE), FMT_CI4, 16, 8, 8);
      rdpq_tex_upload(TILE0, &t, &(rdpq_texparms_t){.palette = q[i].pal});
      const int h = q[i].flags & N64SCENE_HFLIP, v = q[i].flags & N64SCENE_VFLIP;
      const int row = v ? 7 - q[i].row : q[i].row;
      /* Clip to the span here: a copy-mode rectangle cut by the scissor's
       * left edge does not start its texture at the cut (ares shows the
       * wrong texels), so the rectangle starts at the span with s advanced. */
      const int x0 = q[i].x0 > sx0 ? q[i].x0 : sx0;
      const int x1 = q[i].x0 + 8 < sx1 ? q[i].x0 + 8 : sx1;
      if (x0 >= x1) continue;
      __rdpq_texture_rectangle_raw_fx(TILE0, (kOx + x0) * 4, (kOy + q[i].r0) * 4,
                                      (kOx + x1) * 4, (kOy + q[i].r1) * 4,
                                      ((h ? 8 : 0) + x0 - q[i].x0) * 32, row * 32, 1024,
                                      v ? -1024 : 1024);
      g_scene_quads++;
    }
  }
  g_scene_passes++;
  /* Back to the plane state draw_rdp_band set up. */
  if (copy_mode) {
    rdpq_set_mode_standard();
    rdpq_mode_tlut(TLUT_RGBA16);
    rdpq_mode_alphacompare(1);
    rdpq_mode_combiner(RDPQ_COMBINER_TEX);
    rdpq_mode_filter(FILTER_POINT);
  }
  return true;
}

/* Sprites of priority `prio` over rows [a, b) of lines with obj_scene, in
 * the current span: each strip (N64PpuObjStrip, n64_ppu_build.c) clipped to
 * the rows and the span, back to front in OAM rotation order from `first`
 * (lower rotation index on top), as copy-mode rectangles from the 4bpp tile
 * cache with the OBJ palettes (8-15 of the 4bpp TLUT). */
#define kObjRecs 4096    /* ring of tile records (32 KB): several frames of sprites */
static uint8_t s_obj_rec[kObjRecs * 8 + 512] __attribute__((aligned(16)));
static unsigned s_obj_next;
uint32_t g_scene_obj_rects;

static void scene_obj_flush(uint8_t *recs, int n) {
#ifdef N64_SCENE_LOADSTAT
  { const uint8_t *em = (const uint8_t *)((uintptr_t)n64_tile_cache_empty4() | 0xA0000000u);
    ls_begin(1);
    for (int i = 0; i < n; ++i) {
      const unsigned tile = (unsigned)recs[8 * i] << 8 | recs[8 * i + 1];
      if (!ls_empty(em, tile)) ls_tile(1, tile);
    } }
#endif
  data_cache_hit_writeback(recs, (size_t)n * 8);
  n64_scene_rsp_tiles(recs, n, n64_tile_cache_c4(), n64_tile_cache_empty4(), kOx, kOy);
}

static bool scene_draw_obj(const N64PpuFrame *f, int prio, unsigned first, int a, int b,
                           int sx0, int sx1, unsigned mode) {
  if (!s_scene_vram) return false;
  const uint32_t t0 = TICKS_READ();
  const N64PpuDesc *d = n64_ppu_desc();
  bool copy_mode = false, ok = true;
  for (int k = 0; k < d->nbands && ok; ++k) {
    const N64PpuBand *band = &d->band[k];
    const int r0 = band->y0 - 1 > a ? band->y0 - 1 : a;
    const int r1 = band->y1 < b ? band->y1 : b;
    if (r0 >= r1) continue;
    const uint16_t *tl = scene_tlut(band, TC_TLUT_16, 0, mode);
    if (!tl) { ok = false; break; }
    int n = 0;
    uint8_t *recs = NULL;
    for (int i = 127; i >= 0; --i) {
      const unsigned spr = (first + (unsigned)i) & 127;
      if (f->obj_prio[spr] != prio) continue;
      for (unsigned j = f->obj_start[spr]; j < f->obj_start[spr + 1]; ++j) {
        const N64PpuObjStrip *st = &f->obj_strip[j];
        const int y0 = st->r0 > r0 ? st->r0 : r0;
        const int y1 = st->r1 < r1 ? st->r1 : r1;
        if (y0 >= y1) continue;
        const int x0 = st->x > sx0 ? st->x : sx0;
        const int x1 = st->x + 8 < sx1 ? st->x + 8 : sx1;
        if (x0 >= x1) continue;
        if (!copy_mode) {
          rdpq_set_mode_copy(true);
          rdpq_mode_tlut(TLUT_RGBA16);
          copy_mode = true;
        }
        if (!recs) {
          rdpq_tex_upload_tlut((uint16_t *)tl, 0, 256);
          s_loaded_tlut = -1;
          if (s_obj_next + SCENE_TILES_MAX > kObjRecs) s_obj_next = 0;
          recs = s_obj_rec + (size_t)s_obj_next * 8;
        }
        const int dr = st->d0 + (y0 - st->r0);   /* row within the tile, before flips */
        const bool vflip = (st->flags & N64PPU_OBJ_VFLIP) != 0;
        uint8_t *r = recs + 8 * n;
        r[0] = (uint8_t)(st->tile >> 8);
        r[1] = (uint8_t)st->tile;
        r[2] = (uint8_t)x0;
        r[3] = (uint8_t)(x1 - 1);
        r[4] = (uint8_t)y0;
        r[5] = (uint8_t)(y1 - 1);
        r[6] = (uint8_t)(((st->flags & N64PPU_OBJ_HFLIP) ? 8 : 0) + x0 - st->x) | (vflip ? 0x80 : 0);
        r[7] = (uint8_t)((vflip ? 7 - dr : dr) | (8 + (st->flags & 7)) << 4);
        g_scene_obj_rects++;
        if (++n == SCENE_TILES_MAX) {
          scene_obj_flush(recs, n);
          s_obj_next += (unsigned)n;
          if (s_obj_next + SCENE_TILES_MAX > kObjRecs) s_obj_next = 0;
          recs = s_obj_rec + (size_t)s_obj_next * 8;
          n = 0;
        }
      }
    }
    if (n) {
      scene_obj_flush(recs, n);
      s_obj_next += (unsigned)n;
    }
  }
  if (copy_mode) {
    rdpq_set_mode_standard();
    rdpq_mode_tlut(TLUT_RGBA16);
    rdpq_mode_alphacompare(1);
    rdpq_mode_combiner(RDPQ_COMBINER_TEX);
    rdpq_mode_filter(FILTER_POINT);
  }
  g_scene_ticks += TICKS_READ() - t0;
  return ok;
}
#endif

#if N64PPU_SCENE
/* The subscreen as it is, for a background that covers it to be blended over
 * (N64PPU_BLEND_COVERED). */
static __attribute__((noinline)) void draw_covered_sub(const N64PpuFrame *f, const N64PpuLine *L, const N64PpuSpan *sp,
                                                       int a, int b) {
  for (const int8_t *o = kN64PpuOrder[L->order]; *o >= 0; ++o) {
    const int p = *o & 0xf, layer = n64ppu_plane_layer(p);
    if (!(L->sub_layers & (1 << layer)) || (sp->hide_sub & (1 << layer))) continue;
    if (layer == 4) scene_draw_obj(f, p - N64PPU_OBJ0, L->obj_first, a, b, sp->x0, sp->x1, N64PPU_SCENE_TL_PLAIN);
    else scene_draw_bg(p, (*o & N64PPU_HI) != 0, a, b, sp->x0, sp->x1, N64PPU_SCENE_TL_PLAIN, false);
  }
}
#endif

static void draw_rdp_band(const N64PpuFrame *f, int a, int b) {
  const N64PpuLine *L = &f->line[f->ref[a]];
  for (int k = 0; k < L->nspans; ++k) {
    const N64PpuSpan *sp = &L->spans[k];
    rdpq_set_scissor(kOx + sp->x0, kOy + a, kOx + sp->x1, kOy + b);

    /* Backdrop, with fixed-colour math where it applies. A flat-colour
     * rectangle in standard mode: FILL mode needs 4-pixel-aligned scissors
     * and window spans start anywhere. */
    const uint16_t fill = (sp->math & 1) ? (sp->clip ? L->fill_math_clip : L->fill_math)
                                   : (sp->clip ? L->fill_clip : L->fill);
    rdpq_set_mode_standard();
    rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
    rdpq_set_prim_color(color_from_packed16(fill));
    rdpq_fill_rectangle(kOx + sp->x0, kOy + a, kOx + sp->x1, kOy + b);

    rdpq_mode_tlut(TLUT_RGBA16);
    rdpq_mode_alphacompare(1);
    rdpq_mode_combiner(RDPQ_COMBINER_TEX);
    rdpq_mode_filter(FILTER_POINT);
    s_loaded_tlut = -1;

    /* Subscreen under the main screen, through the backdrop-math palette. */
    if ((sp->math & 1) && L->sub_layers) {
      for (const int8_t *o = kN64PpuOrder[L->order]; *o >= 0; ++o) {
        if ((*o & 0xf) >= N64PPU_OBJ0) {
#if N64PPU_SCENE
          /* (on such a line the scene draws the sprites: sub_obj_scene, n64_ppu_build.c) */
          if ((L->sub_layers & 0x10) && !(sp->hide_sub & 0x10) && (*o & 0xf) <= N64PPU_OBJ3) {
            const uint32_t st = SPLIT_T();
            scene_draw_obj(f, (*o & 0xf) - N64PPU_OBJ0, L->obj_first, a, b, sp->x0, sp->x1,
                           sp->clip ? N64PPU_SCENE_TL_MATH_CLIP : N64PPU_SCENE_TL_MATH);
            SPLIT_ADD(1, st);
            RSPW(2);
          }
#endif
          continue;
        }
        const int p = (*o & 0xf) - N64PPU_BG1 + N64PPU_SUB_BG1;
        const int layer = n64ppu_plane_layer(p);
        if (!(L->sub_layers & (1 << layer)) || (sp->hide_sub & (1 << layer))) continue;
#if N64PPU_SCENE
        /* No plane was built for these either (n64_ppu_build_line). */
        if (L->scene_bg & 2) {
          const uint32_t st = SPLIT_T();
          const bool done = scene_draw_bg(layer, (*o & N64PPU_HI) != 0, a, b, sp->x0, sp->x1,
                                          sp->clip ? N64PPU_SCENE_TL_MATH_CLIP : N64PPU_SCENE_TL_MATH, false);
          SPLIT_ADD(0, st);
          RSPW(1);
          if (done) continue;
        }
#endif
        const uint32_t *rows = (*o & N64PPU_HI) ? f->rows_hi[p] : f->rows[p];
        if (!rows_any(rows, a, b)) continue;
        const int sel = n64ppu_entry_sel(L->order, *o);
        use_tlut(f, sp->clip ? L->tl_math_clip[sel] : L->tl_math[sel]);
        const uint32_t st = SPLIT_T();
        draw_plane(f, p, rows, a, b);
        SPLIT_ADD(2, st);
        RSPW(3);
      }
    }
#if N64PPU_SCENE
    /* The background this span blends at 50%: opaque first, so that where
     * nothing else is below it the blend is with itself (line_blend). */
    const int blend = (sp->math & N64PPU_SPAN_BLEND) ? (L->blend & 0xf) - 1 : -1;
    const bool covered = blend >= 0 && (L->blend & N64PPU_BLEND_COVERED);
    if (blend >= 0)
      for (int hi = 0; hi < 2; ++hi)
        if (!covered || hi == !!(L->blend & N64PPU_BLEND_HI))
          scene_draw_bg(blend, hi != 0, a, b, sp->x0, sp->x1, N64PPU_SCENE_TL_PLAIN, false);
    if (covered) draw_covered_sub(f, L, sp, a, b);
    bool below = covered;
#endif
    /* Main screen. */
    for (const int8_t *o = kN64PpuOrder[L->order]; *o >= 0; ++o) {
      const int p = *o & 0xf;
      const int layer = n64ppu_plane_layer(p);
#if N64PPU_SCENE
      /* (covered: nothing of the main screen below the blended background shows) */
      if (below) {
        if (p != blend || !(*o & N64PPU_HI) != !(L->blend & N64PPU_BLEND_HI)) continue;
        below = false;
      }
#endif
      if (!(L->main_layers & (1 << layer)) || (sp->hide & (1 << layer))) continue;
      /* Fixed-colour math on this layer, in this span: its palettes carry it. */
      const bool fx = (sp->math & 2) && (L->lmath & (1 << layer));
#if N64PPU_SCENE
      /* No plane was built for these (n64_ppu_build_line, same rule). */
      const unsigned mode = fx ? (sp->clip ? N64PPU_SCENE_TL_FIXED_CLIP : N64PPU_SCENE_TL_FIXED)
                               : (sp->clip ? N64PPU_SCENE_TL_BLACK : N64PPU_SCENE_TL_PLAIN);
      if (p <= N64PPU_BG4 && (L->scene_bg & 1)) {
        const uint32_t st = SPLIT_T();
        const bool done = scene_draw_bg(p, (*o & N64PPU_HI) != 0, a, b, sp->x0, sp->x1, mode, p == blend);
        SPLIT_ADD(0, st);
        RSPW(1);
        if (done) continue;
      }
      /* Sprites of lines with obj_scene: no plane rows either. */
      if (p >= N64PPU_OBJ0 && p <= N64PPU_OBJ3 && L->obj_scene) {
        const uint32_t st = SPLIT_T();
        const bool done = scene_draw_obj(f, p - N64PPU_OBJ0, L->obj_first, a, b, sp->x0, sp->x1, mode);
        SPLIT_ADD(1, st);
        RSPW(2);
        if (!done) {
          static int warned;
          if (!warned++) n64_platform_log("[scene] sprite pass without a palette slot\n");
        }
        continue;
      }
#endif
      const uint32_t *rows = (*o & N64PPU_HI) ? f->rows_hi[p] : f->rows[p];
      if (!rows_any(rows, a, b)) continue;
      const int sel = n64ppu_entry_sel(L->order, *o);
      const uint32_t st = SPLIT_T();
      use_tlut(f, fx ? (sp->clip ? L->tl_fix_clip[sel] : L->tl_fix[sel])
                     : (sp->clip ? N64PPU_TLUT_BLACK + sel : L->tl_main[sel]));
      draw_plane(f, p, rows, a, b);
      SPLIT_ADD(2, st);
      RSPW(3);
    }
  }
}

/* Out of line: only RENDER=2 runs it, and n64_ppu_draw_and_show must fit its
 * slot in icache_order.ld (profile/check_placement.py). */
static __attribute__((noinline)) int compare(const N64PpuFrame *f, const surface_t *fb) {
  int mismatches = 0, logged = 0;
  static int s_cmp_frame;
  const bool map = ++s_cmp_frame == 300;
  for (int r = 0; r < N64PPU_LINES; ++r) {
    if (f->line[f->ref[r]].kind != N64PPU_LINE_RDP && f->line[f->ref[r]].kind != N64PPU_LINE_COMPOSE) continue;
    const uint16_t *row = (const uint16_t *)((const uint8_t *)fb->buffer + (size_t)(r + kOy) * fb->stride) + kOx;
    if (map) {
      char m[257]; int bad = 0;
      for (int x = 0; x < 256; ++x) {
        const uint32_t p = f->sw_rows[(size_t)r * 256 + x];
        const uint16_t want = (uint16_t)((((p >> 19) & 31) << 10) | (((p >> 11) & 31) << 5) | ((p >> 3) & 31));
        const uint16_t got = row[x] >> 1;
        m[x] = got == want ? (want ? 'o' : '.') : (got ? 'X' : '#');
        bad |= got != want || want;
      }
      m[256] = 0;
      if (bad) n64_platform_log("[map] %3d %s\n", r + 1, m);
    }
    const uint32_t *ref = f->sw_rows + (size_t)r * 256;
    for (int x = 0; x < 256; ++x) {
      const uint16_t got = row[x] >> 1;
      const uint32_t p = ref[x];
      const uint16_t want = (uint16_t)((((p >> 19) & 31) << 10) | (((p >> 11) & 31) << 5) | ((p >> 3) & 31));
      if (got != want) {
        if (logged++ < 4)
          n64_platform_log("[rdp] diff line %d x %d: rdp %04x sw %04x\n", r + 1, x, got, want);
        mismatches++;
      }
    }
  }
  return mismatches;
}

#if defined(N64_PRESENT_PROF) || defined(N64_HW_LINE)
char g_present_line[48];   /* a second status line the host formats */
#endif
#if defined(N64_HW_LINE) || defined(N64_HW_LOG)
uint32_t g_hw_get_us;      /* waited for a free picture buffer */
#endif
#ifdef N64_PRESENT_PROF
/* Present's parts (ticks): 0 display_get, 1 issuing the frame's RDP
 * commands, 2 the status line, 3 waiting for the RDP (N64_PRESENT_RDPWAIT
 * builds only), 4 display_show. */
uint32_t g_present_prof[5];
#define PP_T() get_ticks()
/* RDP counters (RCP clocks, 62.5 MHz) over the frame's commands, read after
 * waiting for the RDP (N64_PRESENT_RDPWAIT): 0 pipeline busy, 1 TMEM busy,
 * 2 command buffer busy. */
uint32_t g_present_rdp[3];
#ifdef N64_COMPOSE_CHECK
uint32_t g_cmpcheck[5];
#endif
#ifdef N64_COMPOSE_POSTCHECK
uint32_t g_cmppost[8];
#endif
#define DPC_STATUS_REG (*(volatile uint32_t *)0xA410000C)
#define DPC_COUNTER(off) ((*(volatile uint32_t *)(0xA4100000 + (off))) & 0xffffff)
#define PP_ADD(i, t) (g_present_prof[i] += get_ticks() - (t))
#else
#define PP_T() 0u
#define PP_ADD(i, t) ((void)(t))
#endif
#ifdef N64_HANG_PROBE
extern volatile uint32_t g_hang_where;
extern surface_t *volatile g_hang_fb;
#define DRAW_WHERE(v) (g_hang_where = (v))
#else
#define DRAW_WHERE(v) ((void)0)
#endif
/* The frame handed to the RDP and not waited for (N64_PRESENT_ASYNC). */
static bool s_present_pending;
uint32_t g_present_sync_us;   /* waited in n64_ppu_present_sync */
/* Set by the frame's last RDP command having run (the callback of
 * rdpq_detach_cb, on the SP interrupt): its commands, and all they read,
 * are done with. Waiting for that alone leaves newer RSP work -- sound --
 * to go on. */
static volatile bool s_present_done;
static void present_done(void *fb) {
  display_show((surface_t *)fb);
  s_present_done = true;
}
void n64_ppu_present_sync(void) {
  if (!s_present_pending) return;
  const uint32_t t0 = TICKS_READ();
  while (!s_present_done) {}
  g_present_sync_us += (uint32_t)TICKS_TO_US((uint64_t)(TICKS_READ() - t0));
  s_present_pending = false;
}
static uint16_t s_status_px[288 * 24] __attribute__((aligned(16)));

int n64_ppu_draw_and_show(const N64PpuFrame *f, const char *status, int compare_with_software) {
  n64_ppu_present_sync();   /* (a caller that built the frame has made it already) */
  DRAW_WHERE(0x21);
  uint32_t pt = PP_T();
#if defined(N64_HW_LINE) || defined(N64_HW_LOG)
  const uint32_t hw0 = TICKS_READ();
#endif
  surface_t *fb = display_get();
#if defined(N64_HW_LINE) || defined(N64_HW_LOG)
  g_hw_get_us += (uint32_t)TICKS_TO_US((uint64_t)(uint32_t)(TICKS_READ() - hw0));
#endif
  DRAW_WHERE(0x22);
#if N64PPU_SCENE
  scene_frame_begin();
#endif
#if N64_COMPOSE_RSP
  { static bool s_cmp_init;
    if (!s_cmp_init) { n64_cmprsp_init(); s_cmp_init = true; }
    n64_cmprsp_frame_begin(); }
#endif
  s_draw_frames++;
  PP_ADD(0, pt); pt = PP_T();
  data_cache_hit_writeback((void *)f->tlut, sizeof(f->tlut[0]) * (size_t)f->tlut_count);

  rdpq_attach(fb, NULL);
#ifdef N64_PRESENT_PROF
  const uint32_t s_bufwait0 = rspq_buffer_wait_ticks;
#endif
  RSPW(0);
#if defined(N64_PRESENT_PROF) && defined(N64_PRESENT_RDPWAIT)
  DRAW_WHERE(0x23);
  rspq_wait();                     /* nothing else on the RDP while counting */
  DPC_STATUS_REG = 0x3c0;          /* clear the clock, command, pipe and TMEM counters */
#endif
  rdpq_set_mode_fill(RGBA32(0, 0, 0, 255));
  rdpq_fill_rectangle(0, 0, fb->width, fb->height);
  for (int a = 0; a < N64PPU_LINES;) {
    int b = a + 1;
    const N64PpuLine *L = &f->line[f->ref[a]];
    while (b < N64PPU_LINES &&
           (f->ref[b] == f->ref[a] || n64_mem_eq(&f->line[f->ref[b]], L, sizeof *L))) ++b;
    if (L->kind == N64PPU_LINE_SOFTWARE) {
      const uint32_t st = SPLIT_T();
      draw_software_lines(f, a, b);
      SPLIT_ADD(2, st);
    }
    else if (L->kind == N64PPU_LINE_RDP) draw_rdp_band(f, a, b);
    else if (L->kind == N64PPU_LINE_COMPOSE) {
      /* (the rows the RSP made are finished: n64_ppu_build_finish) */
      const uint32_t st = SPLIT_T();
#if N64_COMPOSE_RSP
      /* On the RSP (n64/rspcmp), ahead of the strips in the queue; a band it
       * cannot take is the CPU's. The RSP writes the rows: no line of them
       * may sit in the CPU's cache with other contents. */
      data_cache_hit_writeback_invalidate(s_sw16 + (size_t)a * 256, (size_t)(b - a) * 512);
#ifdef N64_COMPOSE_RSPTIME   /* measurement: the RSP's time for a band, the queue empty before it */
      rspq_wait();
      const uint32_t rt0 = TICKS_READ();
#endif
#ifdef N64_COMPOSE_RSPTIME
      bool took = !(s_draw_frames & 1) && n64_cmprsp_band(f, a, b, s_sw16);
#else
      bool took = n64_cmprsp_band(f, a, b, s_sw16);
#endif
#ifdef N64_COMPOSE_WAIT   /* (hardware experiment: nothing of the CPU's beside the RSP's composing) */
      if (took) rspq_wait();
#endif
#ifdef N64_COMPOSE_RSPTIME
      if (took) {
        static uint32_t s_ticks, s_lines, s_frames_logged;
        rspq_wait();
        compose_time(0, TICKS_READ() - rt0, b - a);
        s_ticks += TICKS_READ() - rt0;
        s_lines += (uint32_t)(b - a);
        if (s_lines >= 8000) {
          n64_platform_log("[cmprsp] %lu lines, %lu us a line on the RSP (waited for)\n", (unsigned long)s_lines,
                           (unsigned long)(TICKS_TO_US((uint64_t)s_ticks) / s_lines));
          s_ticks = s_lines = 0; (void)s_frames_logged;
        }
      }
#endif
#ifdef N64_COMPOSE_CHECK   /* the RSP's rows against the CPU's */
      if (took) {
        static int s_logged;
        static uint32_t s_rows, s_bad;
        extern uint32_t g_cmpcheck[5];   /* rows checked, rows differing; the last one: x, the RSP's and the CPU's pixel */
        rspq_wait();
        data_cache_hit_invalidate(s_sw16 + (size_t)a * 256, (size_t)(b - a) * 512);
        for (int r = a; r < b; ++r) {
          uint16_t want[256];
          n64_ppu_compose_line(f, r, want);
          const uint16_t *got = s_sw16 + (size_t)r * 256;
          int n = 0, first = -1;
          for (int x = 0; x < 256; ++x) if (got[x] != want[x]) { if (first < 0) first = x; ++n; }
          s_rows++;
          g_cmpcheck[0] = s_rows;
          if (n) {
            s_bad++;
            g_cmpcheck[1] = s_bad; g_cmpcheck[2] = (uint32_t)first; g_cmpcheck[3] = got[first]; g_cmpcheck[4] = want[first];
            if (s_logged++ < 12)
              n64_platform_log("[cmpcheck] row %d: %d differ, first x %d rsp %04x cpu %04x (order %d spans %d flags %x math %x)\n",
                               r, n, first, got[first], want[first], f->line[f->ref[r]].order,
                               f->line[f->ref[r]].nspans, f->line[f->ref[r]].c_flags, f->line[f->ref[r]].c_math);
          }
        }
        if ((s_rows & 0xfff) < (uint32_t)(b - a))
          n64_platform_log("[cmpcheck] %lu rows, %lu differ\n", (unsigned long)s_rows, (unsigned long)s_bad);
        data_cache_hit_invalidate(s_sw16 + (size_t)a * 256, (size_t)(b - a) * 512);
      }
#endif
      if (!took)
#endif
      {
#ifdef N64_COMPOSE_RSPTIME   /* (the CPU's time for the band, the same way) */
        const uint32_t ct0 = TICKS_READ();
#endif
        for (int r = a; r < b; ++r) n64_ppu_compose_line(f, r, s_sw16 + (size_t)r * 256);
#ifdef N64_COMPOSE_RSPTIME
        compose_time(1, TICKS_READ() - ct0, b - a);
#endif
      }
      draw_rows16(a, b);
      SPLIT_ADD(2, st);
    }
    /* N64PPU_LINE_BLACK: already black. */
    a = b;
  }
#ifdef N64PPU_DBG_PROBE
  {
    static uint8_t ci8[64 * 8] __attribute__((aligned(16)));
    static uint16_t rgba[64 * 8] __attribute__((aligned(16)));
    memset(ci8, 0x81, sizeof ci8);
    for (int i = 0; i < 64 * 8; ++i) rgba[i] = 0xF801;
    data_cache_hit_writeback(ci8, sizeof ci8);
    data_cache_hit_writeback(rgba, sizeof rgba);
    rdpq_set_scissor(0, 0, 320, 240);
    rdpq_set_mode_standard();
    rdpq_mode_combiner(RDPQ_COMBINER_TEX);
    rdpq_mode_tlut(TLUT_RGBA16);
    rdpq_tex_upload_tlut((uint16_t *)f->tlut[2], 0, 256);
    surface_t a = surface_make(ci8, FMT_CI8, 64, 8, 64);
    rdpq_tex_upload(TILE0, &a, NULL);
    rdpq_texture_rectangle(TILE0, 0, 0, 64, 8, 0, 0);
    rdpq_mode_tlut(TLUT_NONE);
    surface_t pl = surface_make(f->plane[N64PPU_OBJ3], FMT_CI8, N64PPU_STRIDE, N64PPU_LINES, N64PPU_STRIDE);
    surface_t sb = surface_make_sub(&pl, N64PPU_PAD, 112, 256, 8);
    rdpq_tex_upload(TILE0, &sb, NULL);
    rdpq_texture_rectangle(TILE0, 0, 10, 256, 18, 0, 0);
    surface_t c = surface_make(rgba, FMT_RGBA16, 64, 8, 128);
    rdpq_tex_upload(TILE0, &c, NULL);
    rdpq_texture_rectangle(TILE0, 0, 20, 64, 28, 0, 0);
  }
#endif
#if N64_PRESENT_ASYNC && !defined(N64_PRESENT_RDPWAIT) && !defined(N64PPU_DBG_PROBE)
  if (!compare_with_software) {
    /* The status line as the frame's last rectangles, then the frame is the
     * RDP's to finish and show. */
    int h = 0;
    surface_t st = surface_make(s_status_px, FMT_RGBA16, 288, 24, 288 * 2);
    if (status && status[0]) {
      graphics_draw_box(&st, 0, 0, 288, 12, graphics_make_color(0, 0, 0, 255));
      graphics_set_color(graphics_make_color(255, 255, 0, 255), 0);
      graphics_draw_text(&st, 8, 2, status);
      h = 12;
    }
#if defined(N64_PRESENT_PROF) || defined(N64_HW_LINE)
    if (h && g_present_line[0]) {
      graphics_draw_box(&st, 0, 12, 288, 12, graphics_make_color(0, 0, 0, 255));
      graphics_set_color(graphics_make_color(0, 255, 255, 255), 0);
      graphics_draw_text(&st, 8, 14, g_present_line);
      h = 24;
    }
#endif
    if (h) {
      data_cache_hit_writeback(s_status_px, sizeof s_status_px); LS_DIRTY();
      surface_t part = surface_make_sub(&st, 0, 0, 288, h);
      rdpq_set_scissor(0, 0, fb->width, fb->height);
      rdpq_set_mode_copy(false);
      rdpq_tex_blit(&part, 16, N64_STATUS_Y - 2, NULL);
    }
    s_present_done = false;
    rdpq_detach_cb(present_done, fb);
    rspq_flush();
    s_present_pending = true;
    PP_ADD(1, pt);
    {
      static int n;
      if (++n == 90 || n == 600) {
        char buf[160]; int o = 0;
        for (int p = 0; p < N64PPU_PLANES; ++p) o += snprintf(buf + o, sizeof buf - o, " %d", g_n64ppu_strips[p]);
        n64_platform_log("[rdp] strips per plane:%s\n", buf);
      }
      memset(g_n64ppu_strips, 0, sizeof g_n64ppu_strips);
    }
    DRAW_WHERE(0x26);
    return -1;
  }
#endif
  { const uint32_t st = SPLIT_T();
    rdpq_detach_wait();
    SPLIT_ADD(3, st); }
#ifdef N64_PRESENT_PROF
  g_present_split[4] += rspq_buffer_wait_ticks - s_bufwait0;
#endif
#ifdef N64PPU_DBG_PROBE
  {
    static int n;
    if (++n == 90) {
      const uint16_t *px = (const uint16_t *)fb->buffer;
      const int st = fb->stride / 2;
      n64_platform_log("[probe] A ci8+tlut %04x  B plane-noTLUT x103 %04x x0 %04x  C rgba %04x  tlut2[81]=%04x plane[81?]=%02x\n",
                       px[4 * st + 10], px[14 * st + 103], px[14 * st + 0], px[24 * st + 10],
                       f->tlut[2][0x81], f->plane[N64PPU_OBJ3][(size_t)112 * N64PPU_STRIDE + N64PPU_PAD + 103]);
    }
  }
#endif

  PP_ADD(1, pt); pt = PP_T();
#ifdef N64_PRESENT_RDPWAIT
  DRAW_WHERE(0x24);
  rspq_wait();   /* measurement only: the RDP's drawing time */
  PP_ADD(3, pt); pt = PP_T();
#ifdef N64_PRESENT_PROF
  g_present_rdp[0] += DPC_COUNTER(0x18);
  g_present_rdp[1] += DPC_COUNTER(0x1c);
  g_present_rdp[2] += DPC_COUNTER(0x14);
#endif
#endif
#ifdef N64_COMPOSE_POSTCHECK
  /* The RSP's composed rows against the CPU's once the frame is finished
   * (after the wait above: needs N64_PRESENT_RDPWAIT), so the comparison
   * changes nothing about what ran beside the RSP. 0 frames, 1 frames with
   * a differing row; of the last such frame: 2 first row, 3 rows, 4 x,
   * 5 the RSP's pixel, 6 the CPU's; 7 frames whose row 40 is not the
   * frame before's. */
  { extern uint32_t g_cmppost[8];
    static uint16_t s_prev40[256];
    int first = -1, rows = 0;
    for (int r = 0; r < N64PPU_LINES; ++r) {
      if (f->line[f->ref[r]].kind != N64PPU_LINE_COMPOSE) continue;
      uint16_t want[256];
      const uint16_t *got = s_sw16 + (size_t)r * 256;
      data_cache_hit_invalidate(s_sw16 + (size_t)r * 256, 512);
      n64_ppu_compose_line(f, r, want);
      for (int x = 0; x < 256; ++x)
        if (got[x] != want[x]) {
          if (first < 0) { first = r; g_cmppost[4] = (uint32_t)x; g_cmppost[5] = got[x]; g_cmppost[6] = want[x]; }
          ++rows;
          break;
        }
      if (r == 40) {
        if (memcmp(s_prev40, got, sizeof s_prev40)) g_cmppost[7]++;
        memcpy(s_prev40, got, sizeof s_prev40);
      }
      data_cache_hit_invalidate(s_sw16 + (size_t)r * 256, 512);
    }
    g_cmppost[0]++;
    if (first >= 0) { g_cmppost[1]++; g_cmppost[2] = (uint32_t)first; g_cmppost[3] = (uint32_t)rows; } }
#endif
  int mismatches = -1;
  if (compare_with_software) mismatches = compare(f, fb);
  {
    static int n;
    if (++n == 90 || n == 600) {
      char buf[160]; int o = 0;
      for (int p = 0; p < N64PPU_PLANES; ++p) o += snprintf(buf + o, sizeof buf - o, " %d", g_n64ppu_strips[p]);
      n64_platform_log("[rdp] strips per plane:%s\n", buf);
    }
    memset(g_n64ppu_strips, 0, sizeof g_n64ppu_strips);
  }
  pt = PP_T();
  if (status && status[0]) {
    graphics_draw_box(fb, 16, N64_STATUS_Y - 2, fb->width - 32, 12, graphics_make_color(0, 0, 0, 255));
    graphics_set_color(graphics_make_color(255, 255, 0, 255), 0);
    graphics_draw_text(fb, 24, N64_STATUS_Y, status);
  }
#ifdef N64_PRESENT_PROF
  if (g_present_line[0]) {
    graphics_draw_box(fb, 16, N64_STATUS_Y + 10, fb->width - 32, 12, graphics_make_color(0, 0, 0, 255));
    graphics_set_color(graphics_make_color(0, 255, 255, 255), 0);
    graphics_draw_text(fb, 24, N64_STATUS_Y + 12, g_present_line);
  }
#endif
  PP_ADD(2, pt); pt = PP_T();
  DRAW_WHERE(0x25);
#ifdef N64_HANG_PROBE
  g_hang_fb = fb;
#endif
  display_show(fb);
  DRAW_WHERE(0x26);
  PP_ADD(4, pt);
  return mismatches;
}
