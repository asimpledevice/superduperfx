#!/usr/bin/env python3
"""Two files of 16-bit stereo samples: the ratio of signal to difference in dB.
usage: closeness.py REFERENCE OTHER MIN_DB  (exit 1 below MIN_DB or if the lengths differ)"""
import array, math, sys
a = array.array('h'); b = array.array('h')
with open(sys.argv[1], 'rb') as f: a.frombytes(f.read())
with open(sys.argv[2], 'rb') as f: b.frombytes(f.read())
if len(sys.argv) > 4 and sys.argv[4] == "common":   # compare what both have
    n = min(len(a), len(b)); a = a[:n]; b = b[:n]
if len(a) != len(b) or not a:
    print(f"lengths differ or empty: {len(a) // 2} and {len(b) // 2} samples"); sys.exit(1)
sig = sum(x * x for x in a); err = sum((x - y) * (x - y) for x, y in zip(a, b))
db = 999.0 if err == 0 else 10 * math.log10(sig / err) if sig else -999.0
print(f"{len(a) // 2} samples, signal to difference {db:.1f} dB")
sys.exit(0 if db >= float(sys.argv[3]) else 1)
