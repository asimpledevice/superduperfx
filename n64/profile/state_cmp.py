#!/usr/bin/env python3
"""Compare two ares runs' state hashes (built with -DN64_STATE_HASH).

  n64/profile/state_cmp.py RUN_A RUN_B

Reads "[state] frame N wram .. aram .. dsp-out .. (S samples)" from each
run's isviewer.log, with the other hashes logged beside it ("[ppumem]": video
memory and the data ports; "[journal]": the PPU's registers as written, each
with its line) where both runs have them, and reports the frames both
reached, how many differ, and the first that does."""
import re, sys

KINDS = ("state", "ppumem", "journal")

def read(run):
    d = {k: {} for k in KINDS}
    for line in open(run + '/isviewer.log', errors='replace'):
        m = re.match(r'\[(\w+)\] frame (\d+) (.*)', line)
        if m and m.group(1) in d:
            d[m.group(1)][int(m.group(2))] = m.group(3).strip()
    return d

a, b = read(sys.argv[1]), read(sys.argv[2])
for kind in KINDS:
    x, y = a[kind], b[kind]
    common = sorted(set(x) & set(y))
    if not common:
        print("no common frames: did both runs build with N64_STATE_HASH?" if kind == "state"
              else f"{kind}: not in both logs, not compared")
        continue
    bad = [f for f in common if x[f] != y[f]]
    print(f"{kind}: {len(common)} frames both reached, {len(bad)} differ")
    if bad:
        f = bad[0]
        print(f"first: frame {f}\n  A {x[f]}\n  B {y[f]}")
