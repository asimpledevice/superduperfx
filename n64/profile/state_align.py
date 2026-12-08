#!/usr/bin/env python3
"""state_align.py EXACT.log DRAFT.log (builds with -DN64_STATE_HASH -DN64_STATE_HASH_PERIOD=1) : do the draft's per-frame game-RAM hashes appear, in order, among the exact build's?"""
import sys, re
def seq(p):
    out=[]
    for l in open(p, errors='replace'):
        m=re.match(r'\[state\] frame (\d+) wram (\w+)', l)
        if m: out.append((int(m.group(1)), m.group(2)))
    return out
E_, D = seq(sys.argv[1]), seq(sys.argv[2])
j=0; matched=0; first_miss=None; skipped=0; last=(None,None)
for f,h in D:
    k=j
    while k < len(E_) and k < j+120 and E_[k][1]!=h: k+=1
    if k < len(E_) and k < j+120:
        skipped += k-j; j=k+1; matched+=1; last=(f,E_[k][0])
    elif first_miss is None: first_miss=(f, E_[j][0] if j < len(E_) else None)
print(f'exact {len(E_)} frames, draft {len(D)} frames: {matched} draft frames found in order in the exact run '
      f'({skipped} exact frames passed over); last match draft frame {last[0]} = exact frame {last[1]}; '
      f'first draft frame not found: {first_miss}')
