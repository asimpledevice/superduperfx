#!/usr/bin/env python3
"""Put functions that became hot since the layout was trained into the gaps
of icache_order.ld, without moving anything it places.

A function the ordering file does not name lies wherever the link puts it,
so each change moves it, now and then onto hot code. This gives such
functions a fixed place at the cost of a few minutes and no RAM; for a new
layout as a whole there is icache_sweep.py.

  icache_fill.py ORDER.ld --build ELF MAP TRACE [--build ...] --list
  icache_fill.py ORDER.ld --build ELF MAP TRACE [--build ...] -o ORDER.ld
      --place FUNCTION [FUNCTION ...] [--held ELF MAP TRACE ...]

--list: the unplaced functions found in every build, by the I-cache misses
they take part in (their own and those of the code they throw out). --place:
each in turn goes to the free position with the fewest simulated misses over
the --build traces (each weighted equally; --light ones, start-up and
loading, at a quarter), twice over; --held builds are only reported. A slot is the function's largest size and 12%, as
icache_sweep.py leaves. TRACE: a code-line trace from ares ($ARES_ICTRACE).
Needs icsim/icpos (cc -O3 -o icsim/icpos icsim/icpos.c).
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from icache_order import read_symbols, read_map_sections  # noqa: E402

TEXT = 0x80000400
ENTRY = re.compile(r"\. = MAX\(\., (0x[0-9a-f]+)\);\n  \*\((\.text[^)]*)\)")
ICPOS = os.path.join(HERE, "icsim", "icpos")


def slot(size):
    return (size + min(1024, max(32, size * 12 // 100)) + 31) & ~31


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("order")
    ap.add_argument("--build", nargs=3, action="append", required=True, metavar=("ELF", "MAP", "TRACE"))
    ap.add_argument("--light", nargs=3, action="append", default=[], metavar=("ELF", "MAP", "TRACE"),
                    help="as --build, at a quarter of the weight (a start-up or loading screen)")
    ap.add_argument("--held", nargs=3, action="append", default=[], metavar=("ELF", "MAP", "TRACE"))
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--top", type=int, default=40, help="how many --list prints")
    ap.add_argument("--place", nargs="+", default=[])
    ap.add_argument("-o", "--out")
    ap.add_argument("--nm", default="mips64-elf-nm")
    a = ap.parse_args()

    text = open(a.order).read()
    placed = [(TEXT + int(m[1], 16), m[2]) for m in ENTRY.finditer(text)]
    if len(placed) != text.count("MAX("):
        sys.exit("%s is not as icache_trg.py writes it" % a.order)
    builds = a.build + a.light + a.held
    weight = [1.0] * len(a.build) + [0.25] * len(a.light)
    size, where = {}, []      # section -> largest size; per build: section -> (address, size)
    for elf, mp, _ in builds:
        syms = {s[0]: s[1] for s in read_symbols(elf, a.nm)}
        w = {}
        for adr, (name, n, _) in read_map_sections(mp).items():
            size[name] = max(size.get(name, 0), n)
            if adr in syms:
                w[name] = (adr & 0x7fffff, n)
        where.append(w)
    known = {n for _, n in placed}
    td = tempfile.mkdtemp()

    def units(names):
        for b, w in enumerate(where):
            with open(os.path.join(td, str(b)), "w") as f:
                for n in names:
                    f.write("%x %x %s\n" % (w[n][0], w[n][0] + w[n][1], n))

    def icpos(i, pos, env=None):
        def one(b):
            out = subprocess.run([ICPOS, builds[b][2], os.path.join(td, str(b)), str(i)] + [str(p) for p in pos],
                                 capture_output=True, text=True, check=True, env=dict(os.environ, **(env or {}))).stdout
            return [tuple(map(int, l.split())) for l in out.splitlines()]
        with ThreadPoolExecutor(3) as ex:
            return list(ex.map(one, range(len(builds))))

    if a.list:
        names = [n for n in where[0] if n not in known and n.startswith(".text.") and all(n in w for w in where)]
        units(names)
        r = icpos(-1, [], {"ICPOS_OWN": "1"})
        for k in sorted(range(len(names)), key=lambda k: -sum(sum(x[k][1:]) for x in r))[:a.top]:
            print("%-44s %6d bytes  %s" % (names[k], size[names[k]], "  ".join("%7d+%7d" % x[k][1:] for x in r)))
        return

    names = []
    for f in a.place:
        n = next((s for s in (".text." + f, ".text.unlikely." + f) if all(s in w for w in where)), None)
        if n is None or n in known:
            sys.exit("%s: %s" % (f, "placed already" if n else "no section of its own in every build"))
        names.append(n)
    units(names)
    free0 = []
    for k, (adr, n) in enumerate(placed):
        end = adr + slot(size.get(n, 0))
        # (after the last: up to the next 16 KB, where compact_order.ld goes on)
        nxt = placed[k + 1][0] if k + 1 < len(placed) else (end + 0x3fff) & ~0x3fff
        if nxt > end:
            free0.append((end, nxt))
    pos, at = [-1] * len(names), {}
    base = [r[0][1] for r in icpos(-1, pos)]
    print("simulated misses, as built: %s" % " ".join(map(str, base)))
    for _ in range(2):
        for i, n in enumerate(names):
            at.pop(n, None)
            r = icpos(i, pos)
            cost = [sum(g * r[b][p][1] / base[b] for b, g in enumerate(weight)) for p in range(512)]
            free = free0
            for m, x in at.items():
                free = [z for lo, hi in free for z in ([(lo, x), (x + slot(size[m]), hi)] if lo <= x < hi else [(lo, hi)])]
            fits = [(cost[(x >> 5) & 511], x) for lo, hi in free
                    for x in range((lo + 31) & ~31, hi - slot(size[n]) + 1, 32)]
            if not fits:
                sys.exit("%s: no gap of %d bytes" % (n, slot(size[n])))
            at[n] = min(fits)[1]
            pos[i] = (at[n] >> 5) & 511
            now = [r[b][pos[i]][1] for b in range(len(builds))]
    print("               placed: %s" % " ".join("%d (%+.1f%%)" % (x, 100 * (x / y - 1)) for x, y in zip(now, base)) +
          ("   (the last %d held out)" % len(a.held) if a.held else ""))
    for n in names:
        print("  %-40s 0x%x" % (n, at[n]))
    if a.out:
        entries = sorted([(x - TEXT, n) for x, n in placed] + [(x - TEXT, n) for n, x in at.items()])
        head = text[:text.index("  . = MAX(")]
        with open(a.out, "w") as f:
            f.write(head + "".join("  . = MAX(., 0x%x);\n  *(%s)\n" % e for e in entries) + "}\n")


if __name__ == "__main__":
    main()
