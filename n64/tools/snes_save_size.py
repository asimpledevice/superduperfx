#!/usr/bin/env python3
"""Print the battery-backed save RAM size, in bytes, that a SNES ROM's header
declares (0: none). Host-side build tool: the N64 Makefile uses it to pick the
ROM's save type (SAVE=1). The header copy whose checksum and complement agree
wins; with neither, the one whose map byte fits its location."""
import sys

def header(rom, at):
    if at + 0x30 > len(rom):
        return None
    h = rom[at:at + 0x30]
    comp, csum = h[0x1c] | h[0x1d] << 8, h[0x1e] | h[0x1f] << 8
    score = 0
    if (comp ^ csum) == 0xffff:
        score += 4
    mapping = h[0x15] & 0x0f
    if (at == 0x7fc0 and mapping in (0, 2, 3)) or (at == 0xffc0 and mapping in (1, 5)):
        score += 2
    if all(0x20 <= c < 0x7f for c in h[0:0x15]):
        score += 1
    return score, h

def main():
    rom = open(sys.argv[1], 'rb').read()
    if len(rom) % 0x8000 == 0x200:      # a copier header
        rom = rom[0x200:]
    best = None
    for at in (0x7fc0, 0xffc0):
        r = header(rom, at)
        if r and (best is None or r[0] > best[0]):
            best = r
    if best is None:
        print(0)
        return
    n = best[1][0x18]
    size = 0x400 << n if 0 < n <= 12 else 0
    print(size)

main()
