#!/usr/bin/env python3
"""survey.py ROM BASE : report on what survey.c recorded (BASE.txt, .first, .entry, .end)
and on what the ROM itself shows. Prints addresses and counts only."""
import sys, struct, re
LEN = [int(c) for c in (
 "1123231223323131" "2123233231221133" "1123231223323132" "2123233231221123"
 "1123231223323132" "2123233231221133" "1123231223323131" "2123233231221121"
 "1123231223323213" "2123233231221111" "1123231223323211" "2123233231221111"
 "1123231223323211" "2123233222221131" "1123231223323111" "2123233222321121")]
rom = open(sys.argv[1], 'rb').read(); rom = rom[len(rom) & 0x7fff:]
base = sys.argv[2]
ev = [l.split() for l in open(base + '.txt')]
first = struct.unpack('<65536I', open(base + '.first', 'rb').read())
entry = open(base + '.entry', 'rb').read(); end = open(base + '.end', 'rb').read()
HZ = 1024000.0
def t(c): return int(c, 16) / HZ
endc = [e for e in ev if e[0] == 'end'][0][1]
print(f'run: {t(endc):.1f} s of sound time, no input')

# uploads through the boot ROM
leaves = [e for e in ev if e[0] == 'E']
blocks = [(int(e[2], 16), int(e[3], 16), e[1]) for e in ev if e[0] == 'B']
for i, e in enumerate(leaves):
    bl = [b for b in blocks if b[2] == e[1]]
    big = [b for b in bl if b[1] >= 32]
    print(f'boot-ROM upload {i + 1}: done at {t(e[1]):.2f} s (frame {int(t(e[1]) * 60)}), enters {e[2]}; '
          f'{len(big)} blocks, {sum(b[1] for b in big)} bytes: ' + ', '.join(f'{b[0]:04x}+{b[1]:x}' for b in big))
first_blocks = [b for b in blocks if leaves and b[2] == leaves[0][1] and b[1] >= 32]

def in_rom(mem, a, n):
    """how much of mem[a:a+n] lies in the ROM as it is: (found whole at, fraction of 24-byte pieces found)"""
    p = rom.find(mem[a:a + n])
    if p >= 0: return p, 1.0
    hit = tot = 0
    for o in range(0, n - 24, 24):
        piece = mem[a + o:a + o + 24]
        if len(set(piece)) < 4: continue
        tot += 1; hit += rom.find(piece) >= 0
    return -1, (hit / tot if tot else 0.0)
romspans = []
for a, n, _ in first_blocks:
    p, fr = in_rom(entry, a, n)
    if p >= 0: romspans.append((p, p + n))
    print(f'  block {a:04x}+{n:x}: ' + (f'in the ROM as it is, at file offset {p:x}' if p >= 0 else f'not in the ROM whole; {fr * 100:.0f} % of its 24-byte pieces are'))

# the code that ran
ran = [pc for pc in range(0x10000) if first[pc] != 0xffffffff]
cov = set()
for pc in ran:
    for k in range(LEN[entry[pc]]): cov.add((pc + k) & 0xffff)
def inblk(pc): return any(a <= pc < a + n for a, n, _ in blocks if n >= 32)
out = [pc for pc in ran if not inblk(pc)]
print(f'code that ran: {len(ran)} instructions, {len(cov)} bytes, from {min(ran):04x} to {max(ran):04x}; '
      f'{len(out)} of them outside every boot-ROM block' + (f' (first: {out[0]:04x})' if out else ''))
step = 10
tl = {}
for pc in ran: tl[int(first[pc] * 1024 / HZ) // step] = tl.get(int(first[pc] * 1024 / HZ) // step, 0) + 1
print('  new instructions per %d s: ' % step + ' '.join(str(tl.get(i, 0)) for i in range(int(t(endc)) // step + 1)))

# code that changed
mod = [e for e in ev if e[0] == 'M']
opc = sorted({e[2] for e in mod if e[3] == '0'})
opd = sorted({e[2] for e in mod if e[3] != '0' and int(e[3]) < LEN[end[int(e[2], 16)]]})
print(f'instructions that ran again with other bytes: {len(opc)} with another opcode' + (f' ({", ".join(opc[:8])})' if opc else '') +
      f', {len(opd)} with another operand' + (f' ({", ".join(opd[:8])})' if opd else ''))
if mod: print(f'  those changes were seen from {min(t(e[1]) for e in mod):.2f} s to {max(t(e[1]) for e in mod):.2f} s')
last_new = max(first[pc] for pc in ran) * 1024 / HZ
print(f'  last new instruction first ran at {last_new:.2f} s')
# is the code that ran, as it stands at the end, in the ROM?
cs = sorted(cov); runs = []; i = 0
while i < len(cs):
    j = i
    while j + 1 < len(cs) and cs[j + 1] - cs[j] <= 4: j += 1
    runs.append((cs[i], cs[j] - cs[i] + 1)); i = j + 1
hit = tot = 0
for a, n in runs:
    for o in range(0, n - 12, 12):
        tot += 1; hit += rom.find(end[a + o:a + o + 12]) >= 0
print(f'  the code that ran, as sound RAM holds it at the end: {hit} of {tot} 12-byte pieces are in the ROM as they are')
chg = [a for a in sorted(cov) if entry[a] != end[a]]
print(f'bytes of code that ran which differ between the first entry and the end: {len(chg)}' + (f' ({", ".join("%04x" % a for a in chg[:8])})' if chg else ''))

# what changed later (the driver's own loader, and its working memory)
i = 0; later = []
while i < 0x10000:
    if entry[i] == end[i]: i += 1; continue
    e = last = i
    while e < 0x10000 and e - last <= 16:
        if entry[e] != end[e]: last = e
        e += 1
    if last - i + 1 >= 64: later.append((i, last - i + 1))
    i = last + 1
print(f'sound RAM changed after the first entry, runs of 64 bytes or more: {len(later)}, {sum(n for _, n in later)} bytes')
for a, n in later[:12]:
    p, fr = in_rom(end, a, n)
    codeb = sum(1 for x in range(a, a + n) if x in cov)
    print(f'  {a:04x}+{n:x}: ' + (f'in the ROM as it is ({p:x})' if p >= 0 else f'{fr * 100:.0f} % of pieces in the ROM') + (f'; {codeb} bytes of it ran as code' if codeb else ''))

# where it waits
tops = [(e[1], int(e[2])) for e in ev if e[0] == 'T']
def what(pc):
    o = end[pc]; n = LEN[o]; arg = end[pc + 1] if n > 1 else None
    io = {0xfd: 'timer 0', 0xfe: 'timer 1', 0xff: 'timer 2', 0xf4: 'port 0', 0xf5: 'port 1', 0xf6: 'port 2', 0xf7: 'port 3'}
    if n == 2 and arg in io: return ' (names ' + io[arg] + ')'
    if n == 3 and end[pc + 2] == 0 and arg in io: return ' (names ' + io[arg] + ')'
    return ''
print('instructions run most: ' + ', '.join(f'{pc} x{n}{what(int(pc, 16))}' for pc, n in tops[:6]))

# the ROM by itself: places whose calls agree on one load address.
# A call (3f lo hi) names an address; a routine most often begins right after
# a ret, a jmp or a bra. In real SPC700 code many calls agree on one
# "address minus file offset"; in other bytes hardly any do.
W = 4096; H = 2048; res = []
after = bytes((0x6f, 0x5f, 0x2f, 0x7f))
for w in range(0, len(rom) - W, H):
    seg = rom[w:w + W]
    calls = [(i, seg[i + 1] | seg[i + 2] << 8) for i in range(W - 2) if seg[i] == 0x3f]
    if len(calls) < 6: continue
    starts = [i + 1 for i in range(W - 1) if seg[i] in after]
    votes = {}
    tg = {}
    for _, tgt in calls: tg[tgt] = tg.get(tgt, 0) + 1
    for tgt in tg:
        for q in starts:
            b = (tgt - q) & 0xffff; votes[b] = votes.get(b, 0) + 1
    if not votes: continue
    b, v = max(votes.items(), key=lambda kv: kv[1])
    res.append((v, w, b, len(tg)))
res.sort(reverse=True)
vs = sorted(r[0] for r in res)
print(f'ROM scan (4 KB windows; distinct call targets that agree on one load address): median {vs[len(vs) // 2] if vs else 0}, 99th percentile {vs[int(len(vs) * 0.99)] if vs else 0}')
shown = []
for v, w, b, n in res:
    if v < 10 or len(shown) >= 10: break
    if any(abs(w - x) < W for x in shown): continue
    shown.append(w)
    cover = any(p < w + W and w < q for p, q in romspans)
    print(f'  {w:06x}: {v} of {n} targets agree, loaded at {(b + w) & 0xffff:04x} for file offset {w:x}' + (' (an uploaded block)' if cover else ' (not explained by the upload)'))
if not shown: print('  nothing stands out')
