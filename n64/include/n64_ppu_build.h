/* RDP backend, runtime half (see n64_ppu_rdp.h). Only for files that also
 * see the SNES runtime headers. */
#ifndef SNESRECOMP_N64_PPU_BUILD_H
#define SNESRECOMP_N64_PPU_BUILD_H

#include <stdbool.h>
#include <stdint.h>

#include "n64_ppu_rdp.h"

struct Ppu;

/* One frame description, with its plane buffers. */
N64PpuFrame *n64_ppu_build_frame_alloc(void);

/* Start a frame. sw_rows: the software PPU's 256-wide XRGB8888 output, used
 * for lines that fall back (and for comparison). */
void n64_ppu_build_begin(N64PpuFrame *frame, const uint32_t *sw_rows);

/* Expand visible line 1..224 from the PPU's current (per-line) state.
 * Returns false when the line needs the software PPU. */
/* same_regs: the line's registers and CGRAM equal the previous line's
 * (n64_ppu_desc_line). */
bool n64_ppu_build_line(const struct Ppu *ppu, int line, bool same_regs);
/* The rest of a band (lines line0..line1) after its first line; returns the
 * lines done (n64_ppu_build.c). */
int n64_ppu_build_same_lines(const struct Ppu *ppu, int line0, int line1);

/* End the frame's lines: expand (or queue on the RSP) the background runs
 * still deferred. */
void n64_ppu_build_end(struct Ppu *ppu);
/* Scene builds: the VRAM blocks (Ppu.vramDirty form) stored to up to the
 * last frame's snapshot that no caller has taken yet; clears them. */
void n64_ppu_build_take_vram_dirty(uint32_t out[8]);
/* Complete the frame description: wait for the RSP's background rows and
 * merge their row flags. Call before drawing the frame. */
void n64_ppu_build_finish(void);
/* A N64PPU_LINE_COMPOSE row r (0-based) of a finished frame, as 256
 * RGBA5551 pixels. */
void n64_ppu_compose_line(const N64PpuFrame *f, int r, uint16_t *out);
/* Before VRAM may change again (the next frame's emulation): wait until
 * the RSP has its snapshot of it. */
void n64_ppu_build_release_vram(void);
/* Whether a sprite of priority prio is in range on one of the rows [r0, r1). */
bool n64_ppu_build_obj_rows(int prio, int r0, int r1);
/* The HLE draft's hand-over: copy the VRAM blocks stored to since the last
 * call into the drawing copy and return it (for Ppu.renderVram). */
const uint16_t *n64_ppu_build_close_vram(struct Ppu *ppu);

/* Scene builder palettes (N64PPU_SCENE builds; see n64_ppu_build.c). */
enum { N64PPU_SCENE_TL_PLAIN, N64PPU_SCENE_TL_BLACK, N64PPU_SCENE_TL_MATH, N64PPU_SCENE_TL_MATH_CLIP,
       N64PPU_SCENE_TL_FIXED, N64PPU_SCENE_TL_FIXED_CLIP };
void n64_ppu_scene_tlut(const uint16_t *cgram, const struct Ppu *regs, unsigned kind, unsigned base,
                        unsigned mode, uint16_t *out);

#endif
