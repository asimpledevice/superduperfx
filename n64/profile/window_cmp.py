#!/usr/bin/env python3
"""Compare two ares runs' frame times, 60-frame window by window.

  n64/profile/window_cmp.py A/stdout.log B/stdout.log [FROM]

Reads the "[n64] frames N: avg/frame run R us, ppu P us, present Q us" lines.
Prints run and frame (run + ppu + present) for each window both runs reached,
B against A, and a summary of the windows after frame FROM (default 180).
ares's console timing is deterministic, so only windows both runs reached
compare; how many frames a run reaches is not a speed measure."""
import re, sys

def read(path):
    d = {}
    for line in open(path, errors='replace'):
        m = re.match(r'\[n64\] frames (\d+): avg/frame run (\d+) us, ppu (\d+) us, present (\d+) us', line)
        if m:
            f, r, p, q = map(int, m.groups())
            d[f] = (r, p, q)
    return d

a, b = read(sys.argv[1]), read(sys.argv[2])
start = int(sys.argv[3]) if len(sys.argv) > 3 else 180
sr = so = tr = to = n = 0
for f in sorted(set(a) & set(b)):
    (r0, p0, q0), (r1, p1, q1) = a[f], b[f]
    t0, t1 = r0 + p0 + q0, r1 + p1 + q1
    print(f"{f:5d} run {r0:7d} -> {r1:7d} ({100*(r1-r0)/max(r0,1):+6.1f}%)  "
          f"frame {t0:7d} -> {t1:7d} ({100*(t1-t0)/max(t0,1):+6.1f}%)")
    if f > start:
        sr += r0; tr += r1; so += t0; to += t1; n += 1
if n:
    print(f"after frame {start}, {n} windows: run {100*(tr-sr)/sr:+.1f}%, frame {100*(to-so)/so:+.1f}%")
