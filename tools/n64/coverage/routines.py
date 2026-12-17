#!/usr/bin/env python3
"""routines.py ROM COVDIR: what routines the covered 65816 code forms.

A prototype for routine-sized Tier 1 units (docs/n64/TIER1_C.md, "Routines
from the coverage record"). It builds nothing: it counts.

From the coverage explorer's record (cov.bin: one byte an address, bit
M<<1|X set where an instruction ran in that width state; sites.txt: the
targets seen at computed transfers) and the ROM, every covered instruction
(address, state) is a node. Its edges are decoded from the ROM:
  fall     to the next instruction
  branch   a conditional branch's target
  jump     JMP, JML, BRA, BRL
  ijump    a computed jump's recorded targets (sites.txt)
  call     JSR, JSL and the recorded targets of JSR (a,X): not followed
  retsite  from a call to the instruction after it
Routines are the weakly connected components of the graph without the call
edges (Nucleus: Andriesse et al., EuroS&P 2017; research/LIFTING_PRIOR_WORK.md),
in two forms:
  merged   every other edge joins
  split    a jump or a fall into a node that some call targets does not
           join (a jump used as a call): that node starts its own routine
  cut      as split, and no computed jump joins: each recorded target is
           an entry of the routine it is in (a shared jump-table
           dispatcher otherwise joins everything it reaches)
A routine's entries are its nodes that something outside it reaches: call
targets, nodes nothing covered leads to (interrupt handlers, the targets of
altered returns), targets of jumps from other routines, and, counted apart,
recorded computed-jump targets (they need a run-time dispatch even inside
the routine).

Prints counts only; no game code or data leaves the tool.
"""
import sys, os, statistics as st

IMM_M = {0x09, 0x29, 0x49, 0x69, 0x89, 0xa9, 0xc9, 0xe9}
IMM_X = {0xa2, 0xa0, 0xe0, 0xc0}
LEN1 = {0x0a, 0x2a, 0x4a, 0x6a, 0x3a, 0x1a, 0x60, 0x6b, 0x40, 0x18, 0x38, 0x58, 0x78, 0xb8, 0xd8, 0xf8, 0xea, 0xfb,
        0xaa, 0xa8, 0x8a, 0x98, 0x9a, 0xba, 0x9b, 0xbb, 0x5b, 0x7b, 0x1b, 0x3b, 0xeb, 0xca, 0x88, 0xe8, 0xc8,
        0x48, 0x68, 0xda, 0xfa, 0x5a, 0x7a, 0x08, 0x28, 0x8b, 0xab, 0x4b, 0x0b, 0x2b, 0xdb, 0xcb}
LEN4 = {0x5c, 0x22} | {b + 0x0f for b in range(0, 0x100, 0x20)} | {b + 0x1f for b in range(0, 0x100, 0x20)}
LEN3 = {0x4c, 0x6c, 0x7c, 0xdc, 0x20, 0xfc, 0xf4, 0x82, 0x62, 0x54, 0x44,
        0x0c, 0x1c, 0x2c, 0x3c, 0x9c, 0x9e, 0x8e, 0x8c, 0xae, 0xac, 0xbe, 0xbc, 0xec, 0xcc,
        0x0e, 0x1e, 0x2e, 0x3e, 0x4e, 0x5e, 0x6e, 0x7e, 0xce, 0xde, 0xee, 0xfe} | \
       {b + o for b in range(0, 0x100, 0x20) for o in (0x0d, 0x19, 0x1d)}
BRANCH = {0x10, 0x30, 0x50, 0x70, 0x90, 0xb0, 0xd0, 0xf0}


def ilen(op, s):
    if op in IMM_M: return 2 if s & 2 else 3
    if op in IMM_X: return 2 if s & 1 else 3
    if op in LEN1: return 1
    if op in LEN4: return 4
    if op in LEN3: return 3
    return 2


class UF:
    def __init__(self, n): self.p = list(range(n))
    def find(self, a):
        while self.p[a] != a:
            self.p[a] = self.p[self.p[a]]; a = self.p[a]
        return a
    def join(self, a, b): self.p[self.find(a)] = self.find(b)


def main():
    rom = open(sys.argv[1], 'rb').read()
    if len(rom) % 0x8000 == 512: rom = rom[512:]
    d = sys.argv[2]
    cov = open(os.path.join(d, 'cov.bin'), 'rb').read()
    ent = open(os.path.join(d, 'ent.bin'), 'rb').read()
    sites = {}
    alt_ret = set()
    for line in open(os.path.join(d, 'sites.txt')):
        f = line.split()
        if len(f) < 3: continue
        site, tgt, op = int(f[0], 16), int(f[1], 16), int(f[2], 16)
        if op in (0x60, 0x6b, 0x40): alt_ret.add(tgt)
        else: sites.setdefault(site, set()).add(tgt)
    romsize = len(rom)

    def rb(a):   # LoROM
        return rom[((((a >> 16) & 0x7f) << 15) | (a & 0x7fff)) % romsize]

    nodes = [(a, s) for a in range(1 << 24) if cov[a] for s in range(4) if cov[a] >> s & 1]
    idx = {n: i for i, n in enumerate(nodes)}
    N = len(nodes)

    def at(a, s):   # the node at a in state s; else every covered state there
        if (a, s) in idx: return [idx[(a, s)]]
        return [idx[(a, t)] for t in range(4) if (a, t) in idx]

    E = {k: [] for k in ('fall', 'branch', 'jump', 'ijump', 'call', 'retsite')}
    for i, (a, s) in enumerate(nodes):
        op = rb(a); L = ilen(op, s)
        bank = a & 0xff0000
        nxt = bank | ((a + L) & 0xffff)
        b1 = rb(bank | ((a + 1) & 0xffff)); b2 = rb(bank | ((a + 2) & 0xffff)); b3 = rb(bank | ((a + 3) & 0xffff))
        s2 = s
        if op == 0xc2: s2 = s & ~((b1 >> 4) & 3)
        elif op == 0xe2: s2 = s | ((b1 >> 4) & 3)
        anystate = op in (0x28, 0xfb)   # PLP, XCE: the state after is the stack's or the mode's
        def to(kind, t, st_=None):
            for j in (at(t, s2 if st_ is None else st_) if not anystate else [idx[(t, u)] for u in range(4) if (t, u) in idx]):
                E[kind].append((i, j))
        if op in BRANCH:
            to('branch', bank | ((a + 2 + (b1 - 256 if b1 > 127 else b1)) & 0xffff)); to('fall', nxt)
        elif op == 0x80: to('jump', bank | ((a + 2 + (b1 - 256 if b1 > 127 else b1)) & 0xffff))
        elif op == 0x82:
            v = b1 | b2 << 8; to('jump', bank | ((a + 3 + (v - 65536 if v > 32767 else v)) & 0xffff))
        elif op == 0x4c: to('jump', bank | b1 | b2 << 8)
        elif op == 0x5c: to('jump', b1 | b2 << 8 | b3 << 16)
        elif op in (0x6c, 0x7c, 0xdc):
            for t in sites.get(a, ()): to('ijump', t)
        elif op in (0x20, 0x22, 0xfc):
            if op == 0x20: to('call', bank | b1 | b2 << 8)
            elif op == 0x22: to('call', b1 | b2 << 8 | b3 << 16)
            else:
                for t in sites.get(a, ()): to('call', t)
            for j in [idx[(nxt, u)] for u in range(4) if (nxt, u) in idx]: E['retsite'].append((i, j))   # (the callee may change the widths)
        elif op in (0x60, 0x6b, 0x40, 0xdb): pass
        elif op in (0x00, 0x02): pass   # BRK, COP: by the vector
        else: to('fall', nxt)

    called = {j for _, j in E['call']}
    pred = [0] * N
    for k in ('fall', 'branch', 'jump', 'ijump', 'retsite', 'call'):
        for _, j in E[k]: pred[j] += 1
    ijt = {j for _, j in E['ijump']}
    is_ent = [bool(ent[a] >> s & 1) for a, s in nodes]
    mirror = sum(1 for a, s in nodes if not (a & 0x800000) and ((a | 0x800000), s) in idx)

    print(f'covered instructions (address, widths): {N}; entered by a transfer in the record (today\'s region starts, about): {sum(is_ent)}')
    print(f'  the same ROM place covered in a bank and in its mirror 80 banks up: {mirror}')
    print('edges: ' + ', '.join(f'{k} {len(v)}' for k, v in E.items()))
    print(f'call targets: {len(called)}; computed-jump targets: {len(ijt)}; altered-return targets: {sum(1 for a, s in nodes if a in alt_ret)}')

    for form in ('merged', 'split', 'cut'):
        uf = UF(N)
        tail = []
        for k in ('fall', 'branch', 'jump', 'ijump', 'retsite'):
            for i, j in E[k]:
                if form != 'merged' and k in ('jump', 'fall', 'ijump') and j in called: tail.append((i, j)); continue
                if form == 'cut' and k == 'ijump': tail.append((i, j)); continue
                uf.join(i, j)
        comp = {}
        for i in range(N): comp.setdefault(uf.find(i), []).append(i)
        sizes = sorted(len(v) for v in comp.values())
        entries = {}; ij_in = {}
        for r, v in comp.items():
            e = set()
            for i in v:
                if i in called or pred[i] == 0 or nodes[i][0] in alt_ret: e.add(i)
            entries[r] = e; ij_in[r] = sum(1 for i in v if i in ijt)
        for i, j in tail:
            if uf.find(i) != uf.find(j): entries[uf.find(j)].add(j)
        ne = sorted(len(e) for e in entries.values())
        tot_e = sum(ne)
        # instructions, weighted: the routine size an average instruction sits in
        wmean = sum(s * s for s in sizes) / N
        def pct(xs, p): return xs[min(len(xs) - 1, int(len(xs) * p))]
        print(f'\n{form}: routines {len(comp)}')
        print(f'  instructions a routine: mean {N / len(comp):.1f}, median {st.median(sizes)}, 90% under {pct(sizes, .9)}, largest {sizes[-1]}; the routine an average instruction is in has {wmean:.0f}')
        for lim in (8, 32, 128, 512):
            print(f'    routines of up to {lim} instructions: {sum(1 for s in sizes if s <= lim)} holding {100 * sum(s for s in sizes if s <= lim) / N:.1f}% of instructions')
        print(f'  entries: {tot_e} in all ({100 * tot_e / max(1, sum(is_ent)):.1f}% of today\'s region starts); a routine: mean {tot_e / len(comp):.2f}, with one {sum(1 for x in ne if x == 1)}, with none {sum(1 for x in ne if x == 0)}, most {ne[-1]}')
        print(f'  computed-jump targets inside routines (a dispatch in place, not an entry): {sum(ij_in.values())}')
        if form != 'merged': print(f'  jumps and falls kept as transfers between routines: {len(tail)}')
        big = sorted(comp.values(), key=len, reverse=True)[:3]
        print('  the three largest: ' + '; '.join(f'{len(v)} instructions, {len(entries[uf.find(v[0])])} entries, {len({nodes[i][0] >> 16 for i in v})} banks' for v in big))


if __name__ == '__main__':
    main()
