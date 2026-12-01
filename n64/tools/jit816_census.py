#!/usr/bin/env python3
"""The 65816 translator's census: every way control leaves translated code,
counted per frame from a report build's log.

  n64/tools/jit816_census.py LOG [FIRST_FRAME LAST_FRAME] [--require]

LOG is the isviewer.log of a build made with JIT816=1 APUTIME=1 and
  EXTRA_CFLAGS="-DN64_TIME_CATS -DN64_INTERP_REPORT -DN64_JIT_REPORT -DN64_JIT_EXITS"
(the report prints its counters every 60 frames once it has started, and
its first print covers everything since power-on; the window is the reports
whose frame number falls in FIRST..LAST, default the whole log, and the
counts are divided by the frames those reports cover).

The classes, from the inside out:

  between blocks   a block's exit, and whether the next block was entered
                   from translated code (chained) or by way of the lean
                   loop, with the reason
  lean loop out    the lean loop handing the run to the big loop
  not translated   instructions the two loops interpreted

A class a run never reaches is marked "not reached": with --require the
script then exits 1 (the torture ROM is meant to reach every class a
translator change can touch; a game's window need not). Counts come from an
instrumented build: they are counts, not costs.
"""
import re
import sys

CLASSES = [
    # (section, label, counter key, required by --require)
    ("between blocks", "blocks entered from a block (chained)", "chained", True),
    ("between blocks", "left for a real event", "nc0", True),
    ("between blocks", "not forward, left to the lean loop", "nc1", True),
    ("between blocks", "time due at the exit", "nc2", True),
    ("between blocks", "step cap near", "nc3", False),
    ("between blocks", "target not in the chain table", "nc4", True),
    ("between blocks", "target's page mapped elsewhere", "nc5", False),
    ("between blocks", "decimal mode before ADC/SBC", "nc6", False),
    ("lean loop out", "not forward, the progress rule said no", "lb0", True),
    ("lean loop out", "another bank, the rule said no", "lb1", False),
    ("lean loop out", "step cap", "lb2", False),
    ("lean loop out", "address with no plain page", "lb3", False),
    ("lean loop out", "an opcode only the big loop handles", "lb4", True),
    ("lean loop out", "IRQ or deadline", "lb5", True),
    ("not translated", "instructions interpreted by the big loop", "lb6", True),
    ("not translated", "instructions interpreted by the lean loop", "lb7", True),
]

PATTERNS = [
    (r"\[jit816-chain\] blocks entered from a block since the last report: (\d+)", ["chained"]),
    (r"\[jit816-chain\] not chained: the event (\d+), not forward (\d+), time due (\d+), the cap (\d+), "
     r"no entry in the table (\d+), the page (\d+), decimal (\d+)", ["nc%d" % i for i in range(7)]),
    (r"\[lean-break\] not forward (\d+), bank (\d+), step cap (\d+), no page (\d+), big-loop opcode (\d+), "
     r"irq/deadline (\d+); interpreted: big (\d+), lean (\d+)", ["lb%d" % i for i in range(8)]),
    (r"\[jit816-exit\] event (\d+), branch out (\d+), block end (\d+)", ["x0", "x1", "x2"]),
    (r"\[jit816-make\] since the last report: (\d+) blocks made or refused, (\d+) us", ["made", "make_us"]),
    (r"\[jit816-make\] of it, us: translating (\d+), finding room (\d+), copy and entries (\d+), cache writes (\d+)",
     ["mk0", "mk1", "mk2", "mk3"]),
]


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    require = "--require" in sys.argv
    if not args:
        sys.exit(__doc__)
    lo, hi = (int(args[1]), int(args[2])) if len(args) >= 3 else (0, 1 << 30)
    acc, ops, frames, frame, prev_runs = {}, {"lean-break-op": {}, "jit816-end": {}}, 0, 0, (0, 0)
    runs = instr = 0
    last_report = 0
    for line in open(args[0], errors="replace"):
        m = re.match(r"\[n64\] frames (\d+):", line)
        if m:
            frame = int(m.group(1))
            continue
        m = re.match(r"\[jit816\] blocks.*runs (\d+), instructions run (\d+)", line)
        if m:
            cur = (int(m.group(1)), int(m.group(2)))
            if lo <= frame < hi:
                runs += cur[0] - prev_runs[0]
                instr += cur[1] - prev_runs[1]
                frames += frame - last_report
            prev_runs = cur
            last_report = frame
            continue
        if not lo <= frame < hi:
            continue
        for pat, keys in PATTERNS:
            m = re.match(pat, line)
            if m:
                for k, v in zip(keys, m.groups()):
                    acc[k] = acc.get(k, 0) + int(v)
        for tag in ops:
            m = re.match(r"\[" + tag + r"\] (\w\w) (\d+)", line)
            if m:
                ops[tag][m.group(1)] = ops[tag].get(m.group(1), 0) + int(m.group(2))
    if not frames:
        sys.exit("no report in that window (is this a report build's log?)")
    per = lambda k: acc.get(k, 0) / frames
    print("frames %d; per frame: %.0f instructions in translated code, %.0f entries from C" % (frames, instr / frames, runs / frames))
    missing, section = [], None
    for sec, label, key, req in CLASSES:
        if sec != section:
            section = sec
            print("%s" % sec)
        n = acc.get(key, 0)
        print("  %-46s %9.1f%s" % (label, n / frames, "" if n else "   not reached"))
        if req and not n:
            missing.append(label)
    for tag, title in (("lean-break-op", "opcodes handed to the big loop"), ("jit816-end", "opcodes a translation stopped at (blocks made)")):
        top = sorted(ops[tag].items(), key=lambda x: -x[1])[:8]
        if top:
            print("%s: %s" % (title, ", ".join("%s %.1f" % (o, n / frames) for o, n in top)))
    if acc.get("made"):
        print("blocks made or refused: %.2f a frame, %.0f us each (translating %.0f%%, finding room %.0f%%, copy and entries %.0f%%, cache writes %.0f%%)"
              % (per("made"), acc["make_us"] / acc["made"], *[100.0 * acc.get("mk%d" % i, 0) / max(acc["make_us"], 1) for i in range(4)]))
    if require and missing:
        print("NOT REACHED: " + "; ".join(missing))
        sys.exit(1)


if __name__ == "__main__":
    main()
