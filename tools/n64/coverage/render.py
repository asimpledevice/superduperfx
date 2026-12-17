#!/usr/bin/env python3
# Rough SNES screen from a cov.dbg DUMP: BG modes 0/1 (+ simple mode 3), sprites.
# Ignores priority bits, windows, color math and HDMA. For identifying screens only.
import sys, struct
from PIL import Image
d = open(sys.argv[1], 'rb').read()
vram = d[0:0x10000]; cg = d[0x10000:0x10200]; oam = d[0x10200:0x10420]
preg = d[0x10420:0x10460]; scr = struct.unpack('<8H', d[0x10460:0x10470])
def color(i):
    v = cg[i * 2] | cg[i * 2 + 1] << 8
    return ((v & 31) << 3, (v >> 5 & 31) << 3, (v >> 10 & 31) << 3)
def tile_px(base, t, bpp, x, y):
    a = (base + t * 8 * bpp) & 0xFFFF
    p = 0
    for plane in range(bpp):
        b = vram[(a + (plane // 2) * 16 + y * 2 + (plane & 1)) & 0xFFFF]
        p |= ((b >> (7 - x)) & 1) << plane
    return p
mode = preg[5] & 7
bpps = {0: (2, 2, 2, 2), 1: (4, 4, 2, 0), 2: (4, 4, 0, 0), 3: (8, 4, 0, 0), 4: (8, 2, 0, 0), 5: (4, 2, 0, 0), 6: (4, 0, 0, 0)}.get(mode, (0, 0, 0, 0))
tm = preg[0x2C] | preg[0x2D]
img = Image.new('RGB', (256, 224), color(0))
px = img.load()
for bg in (2, 1, 0) if mode != 0 else (3, 2, 1, 0):
    bpp = bpps[bg]
    if not bpp or not (tm >> bg & 1): continue
    sc = preg[7 + bg]; mapbase = (sc & 0xFC) << 9; size = sc & 3
    nib = (preg[0x0B] >> (4 * bg)) & 15 if bg < 2 else (preg[0x0C] >> (4 * (bg - 2))) & 15
    chrbase = nib << 13
    hs, vs = scr[bg * 2] & 0x3FF, scr[bg * 2 + 1] & 0x3FF
    palbase = bg * 32 if mode == 0 else 0
    for sy in range(224):
        for sx in range(256):
            X, Y = (sx + hs) & 0x3FF, (sy + vs + 1) & 0x3FF
            tx, ty = (X >> 3) & 63, (Y >> 3) & 63
            q = 0
            if tx >= 32 and size & 1: q += 1
            if ty >= 32 and size & 2: q += 2 if size == 3 else 1
            e = mapbase + q * 2048 + ((ty & 31) * 32 + (tx & 31)) * 2
            ent = vram[e & 0xFFFF] | vram[(e + 1) & 0xFFFF] << 8
            t = ent & 0x3FF; pal = ent >> 10 & 7
            x, y = X & 7, Y & 7
            if ent & 0x4000: x = 7 - x
            if ent & 0x8000: y = 7 - y
            p = tile_px(chrbase, t, bpp, x, y)
            if p:
                px[sx, sy] = color(palbase + (p if bpp == 8 else pal * (1 << bpp) + p))
# sprites
if tm & 0x10:
    obsel = preg[1]; base = (obsel & 7) << 14; gap = ((obsel >> 3) & 3 + 1) << 13
    sizes = [(8, 16), (8, 32), (8, 64), (16, 32), (16, 64), (32, 64), (16, 32), (16, 32)][obsel >> 5]
    for i in range(127, -1, -1):
        x, y, t, at = oam[i * 4:i * 4 + 4]
        hi = oam[512 + i // 4] >> ((i & 3) * 2)
        x |= (hi & 1) << 8
        if x >= 256: x -= 512
        sz = sizes[(hi >> 1) & 1]
        t |= (at & 1) << 8; pal = (at >> 1) & 7
        for yy in range(sz):
            sy = (y + yy) & 0xFF
            if sy >= 224: continue
            for xx in range(sz):
                sx = x + xx
                if sx < 0 or sx >= 256: continue
                cx = sz - 1 - xx if at & 0x40 else xx
                cy = sz - 1 - yy if at & 0x80 else yy
                tt = (t & 0x10F & ~0xF) | (((t & 15) + (cx >> 3)) & 15)
                tt = (tt & 0x10F) + (((t >> 4) + (cy >> 3)) & 15) * 16 if True else tt
                tt = ((t & 0x100) | (((t >> 4 & 15) + (cy >> 3)) & 15) << 4 | (((t & 15) + (cx >> 3)) & 15))
                b = base + (gap if tt & 0x100 else 0)
                p = tile_px(b, tt & 0xFF, 4, cx & 7, cy & 7)
                if p: px[sx, sy] = color(128 + pal * 16 + p)
bright = preg[0] & 15
if preg[0] & 0x80: bright = 0
img = img.point(lambda v: v * bright // 15)
img = img.resize((512, 448), Image.NEAREST)
img.save(sys.argv[2])
print(f'mode {mode} tm {tm:02X} inidisp {preg[0]:02X} bg1sc {preg[7]:02X} bg12nba {preg[0x0B]:02X} obsel {preg[1]:02X}')
