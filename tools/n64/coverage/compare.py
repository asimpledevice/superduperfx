#!/usr/bin/env python3
import re, sys, bisect
from collections import Counter
# usage: compare.py ROM SMWDISX_DIR MAP_DIR RUN_DIR
#   MAP_DIR holds disx_class.bin/disx_starts.bin from disx_map.py;
#   RUN_DIR holds classes.bin/cov.bin from cov.
import os
HERE = os.path.dirname(os.path.abspath(__file__))
ROMP, DISX, MAPD, RUND = sys.argv[1:5]
rom = open(ROMP, 'rb').read()
if len(rom) % 1024 == 512: rom = rom[512:]
N = len(rom)
dc = open(os.path.join(MAPD, 'disx_class.bin'), 'rb').read()
ds = open(os.path.join(MAPD, 'disx_starts.bin'), 'rb').read()
oc = open(os.path.join(RUND, 'classes.bin'), 'rb').read()[:N]
cov = open(os.path.join(RUND, 'cov.bin'), 'rb').read()
tab = open(os.path.join(HERE, 'tables.h')).read()
kLen = list(map(int, re.search(r'kLen\[256\]=\{([^}]*)\}', tab).group(1).split(',')))
kImm = list(map(int, re.search(r'kImm\[256\]=\{([^}]*)\}', tab).group(1).split(',')))

# 1. map self-check: opcode length vs distance to next start
ok = bad = 0
starts = [i for i in range(N) if ds[i]]
for a, b in zip(starts, starts[1:]):
    if dc[b] != 1 or any(dc[j] != 1 for j in range(a, b)): continue
    L = kLen[rom[a]]; d = b - a
    if d == L or (kImm[rom[a]] and d == L + 1): ok += 1
    else: bad += 1
print(f'map self-check: {ok} instructions agree with ROM opcode lengths, {bad} disagree')

# ROM offset -> executed start (any state), from address-indexed COV
ran_start = bytearray(N)
for bank in list(range(0x00, 0x7E)) + list(range(0x80, 0x100)):
    base = bank << 16
    for lo in (0x8000,):
        seg = cov[base + lo: base + 0x10000]
        o0 = ((bank & 0x7F) << 15)
        if o0 >= N: continue
        for i, v in enumerate(seg):
            if v: ran_start[o0 + i] = 1

name = {0: 'unknown', 1: 'code', 2: 'data', 3: 'padding', 4: 'spc/reloc'}
oname = {0: 'unknown', 1: 'ran', 2: 'static', 3: 'data', 4: 'padding'}
print('\nDisassembly class  ->  our class (bytes, % of row)')
print(f'{"":12s}' + ''.join(f'{oname[k]:>17s}' for k in range(5)))
for k in range(5):
    c = Counter(oc[i] for i in range(N) if dc[i] == k)
    tot = sum(c.values())
    print(f'{name[k]:12s}' + ''.join(f'{c[j]:9d} {100*c[j]/max(tot,1):5.1f}%' for j in range(5)) + f'   total {tot}')

dcode = sum(1 for i in range(N) if dc[i] == 1)
ddata = sum(1 for i in range(N) if dc[i] in (2, 3, 4))
we_code = [i for i in range(N) if oc[i] in (1, 2)]
tp = sum(1 for i in we_code if dc[i] == 1)
fp = sum(1 for i in we_code if dc[i] in (2, 3, 4))
print(f'\nDisassembly code bytes: {dcode} ({100*dcode/N:.1f}% of ROM)')
for k, nm in ((1, 'ran'), (2, 'static')):
    t = sum(1 for i in range(N) if dc[i] == 1 and oc[i] == k)
    f = sum(1 for i in range(N) if dc[i] in (2, 3, 4) and oc[i] == k)
    tot = t + f
    print(f'  we said {nm:6s}: {tot:7d} bytes, {t} real code, {f} disassembly-data -> precision {100*t/max(tot,1):.2f}%, recall {100*t/dcode:.1f}%')
print(f'  ran+static: precision {100*tp/max(tp+fp,1):.2f}%, recall {100*tp/dcode:.1f}%')

# instruction starts
rs = [i for i in range(N) if ran_start[i]]
aligned = sum(1 for i in rs if ds[i])
incode_mis = sum(1 for i in rs if not ds[i] and dc[i] == 1)
indata = sum(1 for i in rs if dc[i] in (2, 3, 4))
nd = sum(ds)
print(f'\nExecuted instruction starts: {len(rs)}; on a disassembly start {aligned} ({100*aligned/len(rs):.2f}%), '
      f'mid-instruction {incode_mis}, in disassembly data {indata}, unknown {len(rs)-aligned-incode_mis-indata}')
print(f'Disassembly instructions: {nd}; executed by us {aligned} ({100*aligned/nd:.1f}%)')

# where our code lands in disassembly data: group into runs, name nearest label
sym = []
for ln in open(os.path.join(DISX, 'SMW_U.sym'), errors='replace'):
    m = re.match(r'^([0-9A-Fa-f]{8})\s+([^:\s]\S*)', ln)
    if m:
        a = int(m.group(1), 16)
        if (a & 0xFFFF) >= 0x8000 and (a >> 16) < 0x40:
            sym.append((((a >> 16) & 0x7F) << 15 | (a & 0x7FFF), m.group(2)))
sym.sort(); soffs = [s for s, _ in sym]
def label(o):
    j = bisect.bisect_right(soffs, o) - 1
    return f'{sym[j][1]}+{o - sym[j][0]:X}' if j >= 0 else '?'
for k, nm in ((1, 'ran'), (2, 'static')):
    runs, i = [], 0
    while i < N:
        if oc[i] == k and dc[i] in (2, 3, 4):
            j = i
            while j < N and oc[j] == k and dc[j] in (2, 3, 4): j += 1
            runs.append((j - i, i, dc[i])); i = j
        else: i += 1
    runs.sort(reverse=True)
    print(f'\nLargest "{nm}" runs inside disassembly data ({len(runs)} runs):')
    for n, o, d in runs[:12]:
        print(f'  {n:5d} bytes at ROM {o:06X} ({label(o)}), disassembly says {name[d]}')

# missed code: largest disassembly code runs we called data/padding/unknown
runs, i = [], 0
while i < N:
    if dc[i] == 1 and oc[i] not in (1, 2):
        j = i
        while j < N and dc[j] == 1 and oc[j] not in (1, 2): j += 1
        runs.append((j - i, i)); i = j
    else: i += 1
runs.sort(reverse=True)
miss = Counter()
for n, o in runs: miss[Counter(oc[o:o+n]).most_common(1)[0][0]] += n
print(f'\nMissed disassembly code: {sum(n for n,_ in runs)} bytes in {len(runs)} runs; we called it ' + ', '.join(f'{oname[k]} {v}' for k, v in miss.items()))
for n, o in runs[:15]:
    print(f'  {n:5d} bytes at ROM {o:06X} ({label(o)})')
