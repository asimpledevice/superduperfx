/* The frame description's layout for RSP code (include/n64_ppu_desc.h;
 * big-endian). n64_ppu_desc.c asserts these against the C structures. The
 * closed frame (the HLE draft) only. */
#ifndef N64_PPU_DESC_LAYOUT_H
#define N64_PPU_DESC_LAYOUT_H

#define PPD_NBANDS        0       /* s32 bands */
#define PPD_BAND          4       /* the bands, PPB_SIZE each, in line order */
#define PPD_NCGRAM        15236   /* s32 CGRAM versions */
#define PPD_CGRAM         15240   /* the versions, 512 bytes each (256 x u16) */
#define PPD_FLAGS         31636   /* u32 N64PPU_DESC_* */
#define PPD_VRAM_PHYS     31640   /* u32 RDRAM address of the frame's VRAM (64 KB) */
#define PPD_OAM           31648   /* 256 x u16: the low table (8-aligned) */
#define PPD_HIGH_OAM      32160   /* 32 x u8: the high table */

#define PPB_Y0            0       /* u8 first line (1-based) */
#define PPB_Y1            1       /* u8 last line */
#define PPB_CGRAM         2       /* u8 CGRAM version */
#define PPB_MOSAIC_START  3       /* u8 */
#define PPB_REGS          4       /* the PPU register block (ppu_register_fields.inc), 64 bytes */
#define PPB_SIZE          68

#endif
