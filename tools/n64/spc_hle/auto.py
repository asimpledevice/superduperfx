#!/usr/bin/env python3
"""A sound driver's description from the coverage explorer's record (host tool).

Reads what tools/n64/coverage/cov wrote about the sound CPU (spc_cov.bin,
spc_sites.txt, summary.txt and the settled sound RAM image) and writes the
description spc2c.py takes, with no per-game knowledge:

- the main loop: among the code that no call leads to, the loop that ran
  most. With a read of a timer counter and a BEQ back to it, it waits for
  that timer ("yield", "roots.iter" after the branch); otherwise it polls
  ("poll") and a turn is from its head round to its head.
- jump tables: at each JMP [!a+X] that ran, the words from the first entry
  seen to the last, and on both ways while the words could be routines.

What the description does not cover is the fallback's: the SPC700 goes on
(docs/n64/SPC_DRIVER_HLE.md). The description derives from a ROM: keep it
outside the repository.

  auto.py COVDIR NAME OUT.json      prints the settled image's path
"""
import json, os, re, struct, sys

def records(d):
    raw = open(os.path.join(d, 'spc_cov.bin'), 'rb').read()
    out = []
    for i in range(0, len(raw), 16):
        pc, ln, fl, b0, b1, b2, _, hits, clean = struct.unpack('<HBB3BBII', raw[i:i + 16])
        out.append((pc, bytes([b0, b1, b2][:ln]), hits, fl))
    return out

def counter_read(b):
    """The timer whose counter an instruction reads, or None."""
    op = b[0]
    if op in (0xe4, 0xeb, 0xf8, 0x64, 0x3e, 0x7e) and b[1] >= 0xfd: return b[1] - 0xfd
    if op in (0xe5, 0xec, 0xe9, 0x65, 0x1e, 0x5e) and b[2] == 0 and b[1] >= 0xfd: return b[1] - 0xfd
    return None

def main():
    d, name, out_path = sys.argv[1:4]
    m = re.search(r'(spc_image_\d+\.bin).*<- the settled image', open(os.path.join(d, 'summary.txt')).read())
    if not m: raise SystemExit('no settled image in summary.txt')
    image = os.path.join(d, m.group(1))
    mem = open(image, 'rb').read()
    recs = [r for r in records(d) if mem[r[0]:r[0] + len(r[1])] == r[1]]   # as they stand in the image
    starts = {r[0] for r in recs}
    covered = {r[0] + k for r in recs for k in range(len(r[1]))}   # bytes of instructions seen
    lo, hi = min(starts), max(covered) + 1
    seen = {}
    for line in open(os.path.join(d, 'spc_sites.txt')):
        f = line.split()
        if len(f) >= 2: seen.setdefault(int(f[0], 16), set()).add(int(f[1], 16))
    hits = {r[0]: r[2] for r in recs}; code = {r[0]: r[1] for r in recs}
    # The flow between the instructions seen, calls stepped over.
    def rel(pc, b): return (pc + len(b) + (b[-1] ^ 0x80) - 0x80) & 0xffff
    succ = {}; called = set()
    for pc, b in code.items():
        op = b[0]; out = []
        if op in (0x3f,): called.add(b[1] | b[2] << 8)
        if op == 0x4f: called.add(0xff00 | b[1])
        if op & 0x0f == 0x01: called.add(mem[0xffde - 2 * (op >> 4)] | mem[0xffdf - 2 * (op >> 4)] << 8)
        if op == 0x5f: out = [b[1] | b[2] << 8]
        elif op == 0x1f: out = sorted(seen.get(pc, ()))
        elif op in (0x6f, 0x7f, 0xef, 0xff, 0x0f): out = []
        elif op == 0x2f: out = [rel(pc, b)]
        else:
            out = [pc + len(b)]
            if op & 0x1f == 0x10 or op & 0x0f == 0x03 or op in (0x2e, 0xde, 0x6e, 0xfe): out.append(rel(pc, b))
        succ[pc] = [t for t in out if t in code]
    def flood(roots):
        got = set(); work = [r for r in roots if r in code]
        while work:
            k = work.pop()
            if k in got: continue
            got.add(k); work += succ[k]
        return got
    # The main loop: among the code no call leads to, the loop (a set of
    # instructions each reachable from each other) that ran most.
    top = set(code) - flood(called)
    best = None
    for pc in sorted(top, key=lambda k: -hits[k]):
        if best and pc in best[1]: continue
        fwd = flood(succ[pc]) & top
        if pc not in fwd: continue
        loop = {k for k in fwd if pc in flood(succ[k])}
        total = sum(hits[k] for k in loop)
        if not best or total > best[0]: best = (total, loop)
    if not best: raise SystemExit('no loop outside the routines: no main loop found')
    loop = best[1]
    desc = {'name': name, 'comment': 'made by auto.py from the coverage explorer\'s record', 'lenient': True}
    waits = sorted((k for k in loop if counter_read(code[k]) is not None and mem[k + len(code[k])] == 0xf0
                    and rel(k + len(code[k]), mem[k + len(code[k]):k + len(code[k]) + 2]) == k), key=lambda k: -hits[k])
    if waits:
        # a timer wait: the read of a counter and a BEQ back to it
        wpc = waits[0]
        desc['roots'] = {'iter': f'{wpc + len(code[wpc]) + 2:04x}'}
        desc['timer'] = counter_read(code[wpc])
    else:
        # a loop that polls: a turn is from its head round to its head
        heads = {t for k in loop for t in succ[k] if t in loop and t <= k}
        wpc = min(heads)
        desc['roots'] = {'iter': f'{wpc:04x}'}
        desc['poll'] = {'timers': sorted({counter_read(b) for b in code.values() if counter_read(b) is not None})}
    desc['yield'] = [f'{wpc:04x}']
    tables = {}
    for site, targets in sorted(seen.items()):
        if mem[site] != 0x1f: continue
        base = mem[site + 1] | mem[site + 2] << 8
        word = lambda i: mem[base + 2 * i] | mem[base + 2 * i + 1] << 8
        # The entries run from the first seen taken to the last (X need not
        # start at 0; a target's place is its last one in the table), and
        # on both ways while the next word is 0 (no routine) or a place near
        # the routines seen that is not the middle of an instruction seen.
        # A long record holds strays (a jump taken once through an index
        # far past the table, into data): an entry seen taken more than 8
        # places from the others is left out, because a data word taken for
        # a routine makes that data count as the driver's code, whose hash
        # then never matches, and the C never runs. (A word taken for an
        # entry wrongly but inside the code costs only C that is never run.)
        counts = {}
        for line in open(os.path.join(d, 'spc_sites.txt')):
            f = line.split()
            if len(f) >= 3 and int(f[0], 16) == site: counts[int(f[1], 16)] = int(f[2])
        place = {t: max(i for i in range(256) if word(i) == t) for t in targets if t >= 0x200 and any(word(i) == t for i in range(256))}
        if not place: continue
        top = max(place, key=lambda t: counts.get(t, 0))
        first = last = place[top]
        for grown in range(256):
            more = [i for i in place.values() if first - 8 <= i < first or last < i <= last + 8]
            if not more: break
            first, last = min(first, *more), max(last, *more)
        kept = [t for t, i in place.items() if first <= i <= last]
        tlo, thi = min(kept) - 0x80, max(kept) + 0x80
        def entry(i):
            if base + 2 * i in covered or base + 2 * i + 1 in covered: return False
            return word(i) == 0 or (tlo <= word(i) < thi and (word(i) in starts or word(i) not in covered))
        n = last + 1
        while n < 256 and entry(n): n += 1
        while first > 0 and entry(first - 1): first -= 1
        tables[f'{site:04x}'] = [f'{base + 2 * first:04x}', n - first]
    if tables: desc['tables'] = tables
    json.dump(desc, open(out_path, 'w'), indent=2)
    print(image)

if __name__ == '__main__': main()
