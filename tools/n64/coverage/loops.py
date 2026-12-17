#!/usr/bin/env python3
# Loop census over executed 65816 code: back edges, body shape, pass counts.
# usage: loops.py ROM COV.bin COUNTS.bin
import re, struct, sys
from collections import Counter, defaultdict
import os
HERE = os.path.dirname(os.path.abspath(__file__))
rom = open(sys.argv[1], 'rb').read()
if len(rom) % 1024 == 512: rom = rom[512:]
cov = open(sys.argv[2], 'rb').read()
raw = open(sys.argv[3], 'rb').read()
cnt = {}
for i in range(0, len(raw), 8):
    a, c = struct.unpack_from('<II', raw, i); cnt[a] = c
tab = open(os.path.join(HERE, 'tables.h')).read()
kLen = list(map(int, re.search(r'kLen\[256\]=\{([^}]*)\}', tab).group(1).split(',')))
kImm = list(map(int, re.search(r'kImm\[256\]=\{([^}]*)\}', tab).group(1).split(',')))
kMn = re.findall(r'"([^"]*)"', re.search(r'kMn\[256\]=\{([^}]*)\}', tab).group(1))
kMode = re.findall(r'"([^"]*)"', re.search(r'kMode\[256\]=\{([^}]*)\}', tab).group(1))
mask = len(rom) - 1
def rb(a):
    b, o = a >> 16 & 0x7F, a & 0xFFFF
    if b >= 0x7E or o < 0x8000: return None
    return rom[((b << 15) | (o & 0x7FFF)) & mask]
def ilen(op, a):
    st = cov[a] if a < len(cov) else 0
    s = (st & -st).bit_length() - 1 if st else 3     # lowest state seen
    m = s == 4 or (s & 2); x = s == 4 or (s & 1)
    l = kLen[op]
    if kImm[op] == 1 and not m: l += 1
    elif kImm[op] == 2 and not x: l += 1
    return l
def insn(a):
    op = rb(a)
    if op is None: return None
    L = ilen(op, a)
    b = bytes(rb((a & 0xFF0000) | ((a + i) & 0xFFFF)) or 0 for i in range(L))
    return op, L, b
def target(a, op, b):
    if (op & 0x1F) == 0x10 or op == 0x80:
        return (a & 0xFF0000) | ((a + 2 + struct.unpack('b', b[1:2])[0]) & 0xFFFF)
    if op == 0x82:
        return (a & 0xFF0000) | ((a + 3 + struct.unpack('<h', b[1:3])[0]) & 0xFFFF)
    if op == 0x4C:
        return (a & 0xFF0000) | (b[1] | b[2] << 8)
    return None
ex = sorted(a for a in cnt if rb(a) is not None)
exset = set(ex)
total_dyn = sum(cnt[a] for a in ex)
loops = []
for a in ex:
    op, L, b = insn(a)
    t = target(a, op, b)
    if t is None or t > a or t not in exset: continue
    if (t & 0xFF0000) != (a & 0xFF0000) or a - t > 4096: continue
    # body: executed instructions from t to a inclusive
    body = []
    p = t
    while p <= a:
        r = insn(p)
        if r is None: break
        body.append((p,) + r); p += r[1]
    if not body or body[-1][0] != a: continue   # misaligned decode
    nxt = a + L
    cond = op not in (0x80, 0x82, 0x4C)
    taken = cnt[a] - cnt.get(nxt, 0) if cond else cnt[a]
    entries = max(cnt[t] - taken, 1)
    passes = cnt[t] / entries
    dyn = sum(cnt.get(q, 0) for q, *_ in body)
    mn = [kMn[o] for _, o, _, _ in body]
    calls = any(m in ('JSR', 'JSL') for m in mn)
    stores = [(q, o, bb) for q, o, _, bb in body if kMn[o] in ('STA', 'STX', 'STY', 'STZ')]
    hw = any(kMode[o] in ('a', 'a,X', 'a,Y', 'l', 'l,X') and 0x2100 <= (bb[1] | bb[2] << 8) < 0x4400 for q, o, bb in stores)
    loads_hw = any(kMn[o] in ('LDA', 'LDX', 'LDY', 'BIT', 'CMP') and kMode[o] in ('a', 'l') and 0x2100 <= (bb[1] | bb[2] << 8) < 0x4400 for _, o, _, bb in body)
    idx_step = any(m in ('INX', 'INY', 'DEX', 'DEY') for m in mn)
    n = len(body)
    # effective size: a run of INX/INY/DEX/DEY counts as one step (it lowers to one add)
    ne = sum(1 for i, m in enumerate(mn) if not (m in ('INX', 'INY', 'DEX', 'DEY') and i and mn[i-1] == m))
    if not stores and n <= 4: kind = 'poll'
    elif not calls and not hw and ne <= 8 and idx_step and len(stores) >= 1 and all(kMode[o] in ('a,X', 'a,Y', 'l,X', 'd,X', '[d],Y', '(d),Y') for _, o, _ in stores): kind = 'clear/copy'
    elif calls: kind = 'calls'
    elif hw: kind = 'hardware I/O'
    elif ne <= 8: kind = 'small'
    else: kind = 'other'
    loops.append(dict(t=t, a=a, n=n, ne=ne, bytes=a + L - t, entries=entries, passes=passes, dyn=dyn, kind=kind, calls=calls, hw=hw, loads_hw=loads_hw))
# keep innermost attribution for dynamic share
loops.sort(key=lambda l: l['bytes'])
claimed = set(); inner_dyn = Counter()
for l in loops:
    s = 0; p = l['t']
    while p <= l['a']:
        r = insn(p)
        if r is None: break
        if p not in claimed and p in exset: s += cnt[p]; claimed.add(p)
        p += r[1]
    l['own'] = s; inner_dyn[l['kind']] += s
print(f'executed instructions: {len(ex)}, dynamic instruction count: {total_dyn:,}')
print(f'loops (back edges): {len(loops)}; dynamic share inside any loop: {100*sum(inner_dyn.values())/total_dyn:.1f}%')
bykind = defaultdict(list)
for l in loops: bykind[l['kind']].append(l)
work = total_dyn - inner_dyn['poll']
print(f'work excluding polling/wait loops: {work:,} ({100*work/total_dyn:.1f}%); shares below are of that work')
print(f'\n{"kind":14s}{"loops":>6s}{"dyn share":>11s}{"median body":>13s}{"median passes":>15s}')
for k in ('poll', 'clear/copy', 'small', 'hardware I/O', 'calls', 'other'):
    ls = bykind.get(k, [])
    if not ls: continue
    nb = sorted(l['n'] for l in ls); ps = sorted(l['passes'] for l in ls)
    print(f'{k:14s}{len(ls):6d}{100*inner_dyn[k]/(total_dyn if k == "poll" else work):10.1f}%{nb[len(nb)//2]:10d} ins{ps[len(ps)//2]:13.1f}')
sizes = Counter()
for l in loops:
    sizes['<=8' if l['n'] <= 8 else '9-32' if l['n'] <= 32 else '33-128' if l['n'] <= 128 else '>128'] += 1
print('\nbody size (guest instructions):', dict(sizes))
unroll = [l for l in loops if l['kind'] in ('small', 'clear/copy') and l['ne'] <= 5 and l['passes'] >= 16]
print(f'unroll candidates (<=5 instructions, no calls/I/O, >=16 passes per entry): {len(unroll)}, share of work {100*sum(l["own"] for l in unroll)/work:.1f}%')
cc = [l for l in loops if l['kind'] == 'clear/copy']
print(f'clear/copy loops: {len(cc)}, share of work {100*sum(l["own"] for l in cc)/work:.1f}%')
print('\nTop loops by own dynamic count:')
for l in sorted(loops, key=lambda l: -l['own'])[:20]:
    print(f'  {l["t"]:06X}-{l["a"]:06X} {l["kind"]:13s} {l["n"]:4d} ins {l["bytes"]:5d} B  entries {l["entries"]:8d}  passes/entry {l["passes"]:8.1f}  share {100*l["own"]/(total_dyn if l["kind"] == "poll" else work):5.2f}%')
