#!/usr/bin/env python3
"""Do two builds put their common symbols at the same cache positions?

  n64/profile/map_colour.py A.map B.map

Compares the addresses of symbols both link maps have: how many sit at the
same address, and how many at the same position modulo 16 KB (the
instruction cache; the 8 KB data cache follows). Different positions mean a
timing difference may be layout, not the change being measured."""
import re, sys

def syms(path):
    d = {}
    for line in open(path):
        m = re.match(r'\s+0x([0-9a-f]{8,16})\s+([A-Za-z_][\w.]*)\s*$', line)
        if m:
            d[m.group(2)] = int(m.group(1), 16)
    return d

a, b = syms(sys.argv[1]), syms(sys.argv[2])
com = [k for k in a if k in b]
same = sum(1 for k in com if a[k] == b[k])
col = sum(1 for k in com if (a[k] - b[k]) % 0x4000 == 0)
print(f"{len(com)} common symbols; same address {same}; same 16 KB position {col}")
moved = [(k, hex(a[k]), hex(b[k])) for k in com if (a[k] - b[k]) % 0x4000]
for k, x, y in moved[:10]:
    print(f"  moved: {k} {x} -> {y}")
