#!/usr/bin/env python3
"""Compare two ares runs' state hashes (built with -DN64_STATE_HASH).

  n64/profile/state_cmp.py RUN_A RUN_B

Reads "[state] frame N wram .. aram .. dsp-out .. (S samples)" from each
run's isviewer.log and reports the frames both reached, how many differ, and
the first that does."""
import re, sys

def read(run):
    d = {}
    for line in open(run + '/isviewer.log', errors='replace'):
        m = re.match(r'\[state\] frame (\d+) (.*)', line)
        if m:
            d[int(m.group(1))] = m.group(2).strip()
    return d

a, b = read(sys.argv[1]), read(sys.argv[2])
common = sorted(set(a) & set(b))
bad = [f for f in common if a[f] != b[f]]
print(f"{len(common)} frames both reached, {len(bad)} differ")
if bad:
    f = bad[0]
    print(f"first: frame {f}\n  A {a[f]}\n  B {b[f]}")
if not common:
    print("no common frames: did both runs build with N64_STATE_HASH?")
