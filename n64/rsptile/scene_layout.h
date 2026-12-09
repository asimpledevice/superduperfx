/* Scene builder job block (SceneCmd_Bg, rsp_scene.S; scene_rsp.c),
 * big-endian, 32 bytes: one background layer, one priority, a run of rows
 * and one span. */
#ifndef N64_SCENE_LAYOUT_H
#define N64_SCENE_LAYOUT_H

#define SCJ_VRAM     0   /* u32 RDRAM address of the VRAM image (2-aligned) */
#define SCJ_CACHE    4   /* u32 tile cache (C4 for 4bpp layers, C2 for 2bpp) */
#define SCJ_HS       8   /* u16 */
#define SCJ_VS      10   /* u16 */
#define SCJ_XSC     12   /* u8 BGnSC */
#define SCJ_WSH     13   /* u8 log2 of the tile's VRAM words: 4 (4bpp) or 3 (2bpp) */
#define SCJ_TILEADR 14   /* u16 character base (VRAM word address) */
#define SCJ_R0      16   /* u8 first screen row */
#define SCJ_R1      17   /* u8 end row (exclusive) */
#define SCJ_PRIO    18   /* u8 0 or 1 */
#define SCJ_BIG     19   /* u8 1: 16x16 tiles */
#define SCJ_SX0     20   /* u16 span [sx0, sx1) */
#define SCJ_SX1     22
#define SCJ_OX      24   /* u16 screen position of SNES x 0 */
#define SCJ_OY      26   /* u16 screen position of row 0 */
#define SCJ_RESULT  28   /* u32 written by the RSP: rectangles emitted */
#define SCJ_EMPTY   32   /* u32 the cache's empty-tile bitmap (512 bytes read), 0: none */
#define SCJ_SIZE    48

/* Tile list job (SceneCmd_Tiles), in the same 48-byte job slots: draw a
 * list of tile records (below) from one tile cache. */
#define STJ_LIST     0   /* u32 RDRAM address of the records (8-aligned) */
#define STJ_CACHE    4   /* u32 tile cache (C4) */
#define STJ_N        8   /* u16 records, at most SCENE_TILES_MAX */
#define STJ_OX      10   /* u16 screen position of SNES x 0 */
#define STJ_OY      12   /* u16 screen position of row 0 */
#define STJ_EMPTY   16   /* u32 the cache's empty-tile bitmap (256 bytes read), 0: none */
#define STJ_RESULT  28   /* u32 written by the RSP: rectangles emitted (= SCJ_RESULT) */

/* Sprite job (SceneCmd_Obj), in the same job slots: the sprites of one
 * priority on rows [r0, r1) (at most 32) and one span, read from a sprite
 * table image (the closed frame's: 512 bytes of OAM then the 32 of the high
 * table, 8-aligned) and drawn back to front in the rotation's order, as
 * SceneCmd_Tiles draws the records the CPU would have made of them. Cache,
 * OX, OY, EMPTY and RESULT are where the tile list job has them. */
#define SOJ_OAM      0   /* u32 RDRAM address of the sprite table image */
#define SOJ_ADR1    20   /* u16 character base of name table 0 (VRAM word address) */
#define SOJ_ADR2    22   /* u16 character base of name table 1 */
#define SOJ_R0      24   /* u8 first screen row */
#define SOJ_R1      25   /* u8 end row (exclusive) */
#define SOJ_PRIO    26   /* u8 0-3 */
#define SOJ_FIRST   27   /* u8 the rotation's first sprite */
#define SOJ_SX0     32   /* u16 span [sx0, sx1) */
#define SOJ_SX1     34
#define SOJ_SIZES   36   /* u8 x 2: the small and the large sprite's size in pixels */

/* A tile record (8 bytes), already clipped to its span and rows:
 *   u16 tile    cache index
 *   u8  x0      first screen x (0-255)
 *   u8  x1      last screen x, inclusive
 *   u8  r0      first row
 *   u8  r1      last row, inclusive
 *   u8  s       texture s at x0 (0-15: the flipped half from 8) | 0x80: vertical flip
 *   u8  t       texture row at r0 (0-7) | palette << 4 */
#define ST_REC       8
#define ST_VFLIP  0x80
#define SCENE_TILES_MAX 256   /* records per command: 56 bytes each, under SCENE_RDP_ROOM */

/* RDP buffer room a scene command requires before it starts (rsp_scene.S):
 * every command emits less than this (the CPU limits a command to 32 rows),
 * so once started it never waits for the RDP. */
#define SCENE_RDP_ROOM 0x4400

#endif
