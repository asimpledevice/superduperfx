#!/usr/bin/env python3
"""Search the cache positions of the runtime's hot functions, or variables, from
even samples of whole runs (docs/n64/WORKLOG_2026-11.md, "The layout searched
once more").

  layout_search.py code|data OUT_DIR --icopt BIN --game NAME DIR TRACE [--game ...]
                   [--top N] [--seeds N] [--jobs N] [--pos TODAY.txt]

DIR: a build_run.sh result (game.map). TRACE: from that game.z64 in an ares with
ares-icache-profiler.patch (ares-dcache-profiler.patch), power-on to about frame
1900, no pad:

  ARES_ICPROF=x ARES_ICPROF_FROM=0 ARES_ICPROF_TO=1920 \\
  ARES_ICTRACE=TRACE ARES_ICTRACE_MAX=400000000 ARES_ICTRACE_EVERY=900000
  (data: ARES_DC..., ARES_DCTRACE_EVERY=2000000)

BIN: gcc -O3 -march=native -pthread -o BIN icsim/icopt.c

Each run is cut into boot (to frame 120), start (to 480), loading (windows with
far more than the usual work) and play. Every second sample is searched, the
others only scored: the best list is the one that misses least on those. Some
searches start anywhere, the last half from the best so far with some moved.
Writes OUT_DIR/pos.txt (for icache_pos_*.txt or dcache_pos.txt). Then: frame
times on every window, against the list before.
"""
import argparse
import bisect
import collections
import concurrent.futures
import os
import random
import re
import subprocess

import numpy as np

KIND = {"code": (r"\.text", 70000, 0x7FFFE0, 31), "data": (r"\.(?:bss|rodata)", 100000, 0x7FFFF0, 15)}
# where they are for another reason: guest memory, pools, the stacks (src/n64_host.c)
STAY = {".bss.g_ram", ".bss.s_slot", ".bss.s_ring", ".bss.s_shadow"}


def sections(path, kind):
    """[(address, size, section, object)] of a linker map."""
    lines = open(path, errors="replace").read().split("\n")
    out = []
    for i in range(next(i for i, l in enumerate(lines) if l.startswith("Linker script and memory map")), len(lines) - 1):
        m = re.match(r" (%s\S*)\s*(.*)$" % kind, lines[i])
        q = m and re.match(r"\s*0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)", m[2] or lines[i + 1])
        if q and int(q[2], 16) and int(q[1], 16) >= 0x80000000:
            out.append((int(q[1], 16) & 0x7FFFFF, int(q[2], 16), m[1], q[3].split("/")[-1]))
    return sorted(out)


def key_of(sec, obj, count, code):
    """The name layout_pack.py and data_pack.py know it by, or None."""
    lib = re.match(r"libc\.a\((libc_a-\w+\.o)\)", obj)
    if lib:
        return lib[1] + ":.text" if sec == ".text" else None
    if sec.startswith(".text.compact") or sec.count(".") < 2 or "str1" in sec or sec.endswith("_stack") or \
            obj.startswith("lib") and not (code and obj.startswith("libdragon")):
        return None
    return sec if count[sec] == 1 else obj + ":" + sec


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("kind", choices=KIND)
    ap.add_argument("out")
    ap.add_argument("--icopt", required=True)
    ap.add_argument("--game", nargs=3, action="append", required=True)
    ap.add_argument("--top", type=int, default=300)
    ap.add_argument("--seeds", type=int, default=8)
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--pos", help="today's list: its variables take part, hot or not")
    a = ap.parse_args()
    code = a.kind == "code"
    kind, burst, mask, reach = KIND[a.kind]
    icopt = os.path.abspath(a.icopt)
    os.makedirs(a.out, exist_ok=True)
    maps = {g: sections(d + "/game.map", kind) for g, d, _ in a.game}
    today = {l.split()[0] for l in open(a.pos) if l[0] not in "#@"} if a.pos else set()
    heat, built, cfg = collections.Counter(), {}, []
    for g, _, trace in a.game:
        count = collections.Counter(x[2] for x in maps[g])
        units = [(at, size, key_of(sec, obj, count, code)) for at, size, sec, obj in maps[g]]
        with open("%s/%s.u" % (a.out, g), "w") as f:
            for at, size, key in units:
                if key:
                    f.write("%x %x %s\n" % (at & ~reach, at + size, key))
                    built.setdefault(key, (at // (reach + 1)) & 511)
        tr = np.memmap(trace, dtype=np.uint32, mode="r")
        marks = [tuple(map(int, l.split())) for l in open(trace + ".marks")]
        marks = [(at, frame // 60 * 60) for at, frame in marks if at + burst <= len(tr)]
        work = collections.Counter(w for _, w in marks)
        usual = np.median([n for w, n in work.items() if w >= 480] or [1])
        phase = collections.defaultdict(list)
        for at, w in marks:
            phase["boot" if w < 120 else "start" if w < 480 else "load" if work[w] > 1.6 * usual else "play"].append(at)
        starts = [u[0] for u in units]
        for ph, all_of in phase.items():
            for half, of in (("s", all_of[::2]), ("h", all_of[1::2])):
                n = min(len(of), 32)
                if not n:
                    continue
                name = "%s_%s_%s.t" % (g, ph, half)
                np.concatenate([tr[of[i * len(of) // n]:][:burst] for i in range(n)]).tofile(a.out + "/" + name)
                cfg.append(((1.5 if ph == "play" else 1) if half == "s" else 0, name, g))
            seen, n = np.unique(np.concatenate([tr[at:at + burst] for at in all_of]) & mask, return_counts=True)
            for x, v in zip(seen.tolist(), n.tolist()):
                i = bisect.bisect_right(starts, x + reach) - 1
                if i >= 0 and x < units[i][0] + units[i][1] and units[i][2]:
                    heat[units[i][2]] += v / n.sum()
    hot = [k for k, _ in heat.most_common(a.top) if k not in STAY]
    if not code:
        hot = [k for k in hot if heat[k] > 0.0004 or k in today]
    movable = set(hot)
    traces = ("" if code else "data\n") + "".join("trace %s %s %s.u\n" % (w, t, g) for w, t, g in cfg)
    base = {}

    def run(seed, start):
        with open("%s/cfg%d" % (a.out, seed), "w") as f:
            f.write(traces + "".join("start %s %d\n%s" % (k, start[k], "" if k in movable else "fix %s\n" % k)
                                     for k in sorted(built)) + "seed %d\nrounds 6\n" % seed)
        log = subprocess.run([icopt, "cfg%d" % seed, "out%d" % seed], cwd=a.out, capture_output=True, text=True, check=True).stdout
        rows = [[int(n) for n in re.findall(r"(\d+) \([-+]", l)] for l in log.strip().split("\n")]
        # the samples not searched, against the build traced
        s = [((1.5 if "_play_" in t else 1), now / was, t) for (w, t, _), was, now in zip(cfg, rows[0], rows[-1]) if not w]
        score = sum(w * r for w, r, _ in s) / sum(w for w, _, _ in s)
        base[seed] = score
        print("search %d: %.4f  " % (seed, score) + " ".join("%s %+.0f%%" % (t[:-4], 100 * r - 100) for _, r, t in s), flush=True)
        return {l.split()[0]: int(l.split()[1]) for l in open("%s/out%d" % (a.out, seed))}

    found = {}
    first = (a.seeds + 1) // 2
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        def anywhere(seed):
            r = random.Random(seed)
            found[seed] = run(seed, {k: r.randrange(512) if k in movable or code else built[k] for k in sorted(built)})
        list(pool.map(anywhere, range(1, first + 1)))
        best = found[min(base, key=base.get)]

        def again(seed):
            r = random.Random(seed)
            found[seed] = run(seed, {k: r.randrange(512) if k in movable and r.random() < 0.15 else best[k] for k in sorted(built)})
        list(pool.map(again, range(first + 1, a.seeds + 1)))
    won = min(base, key=base.get)
    with open(a.out + "/pos.txt", "w") as f:
        order = hot if code else sorted(hot + [k for k in STAY if k in built], key=lambda k: k.split(":")[-1])
        f.write("".join("%s %d\n" % (k, found[won][k]) for k in order) + ("@end 228\n" if code else ""))
    print("best: search %d (%.4f), %d positions in %s/pos.txt" % (won, base[won], len(order), a.out))


if __name__ == "__main__":
    main()
