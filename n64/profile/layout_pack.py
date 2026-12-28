#!/usr/bin/env python3
"""The code's layout for one build: each hot function at its instruction-cache
position, with cold code in between.

What matters for the VR4300's direct-mapped instruction cache is where a
function lies modulo 16 KB. icache_pos.txt holds that for the runtime's hot
functions (from traces of several games: icsim/icopt). This makes the
ordering file for the linker (--section-ordering-file) from it and the sizes
the functions have in this very build: hot functions one after another, the
next being the one whose position comes soonest, and functions that are not
hot in the gaps. So a function that grows moves nothing off its position,
and the gaps cost next to no RAM.

  layout_pack.py icache_pos.txt -o ORDER.ld OBJECT [OBJECT ...]

icache_pos.txt: lines "SECTION LINE" (0-511, in 32-byte lines from an address
that is 0 modulo 16 KB; SECTION as in the object, "FILE.o:SECTION" where
several objects have one of the name). A section the build does not have is
left out. "libc_a-memset.o:.text" is a library's member that has no section of
its own name (given by --member-lib). "FILE.o:* LINE": the object's functions that
have no line of their own, one after another from that line, each on a cache
line (the game's sound driver: its functions' names are the game's, and as
fillers they would lie somewhere else in every build). "@end LINE": where what follows begins (Tier 1's code, then the
rest), which the positions were found with.
"""
import argparse
import bisect
import re
import subprocess
import sys

CACHE = 0x4000


def sections(objs, objdump, kind=".text"):
    """{key: (size, align, pattern)} of the .text.* sections (or another kind's)."""
    out = subprocess.run([objdump, "-h"] + objs, capture_output=True, text=True, check=True).stdout
    found, obj = {}, None
    for l in out.splitlines():
        m = re.match(r"(?:.*/)?([^/]+\.o):\s+file format", l)
        if m:
            obj = m[1]
            continue
        m = re.match(r"\s*\d+ (%s\.\S+)\s+([0-9a-f]+)\s+\S+\s+\S+\s+\S+\s+2\*\*(\d+)" % re.escape(kind), l)
        if m and int(m[2], 16):
            found.setdefault(m[1], []).append((obj, int(m[2], 16), 1 << int(m[3])))
    secs = {}
    for name, l in found.items():
        for obj, size, align in l:
            key = name if len(l) == 1 else "%s:%s" % (obj, name)
            if key in secs:      # (two objects of one name: not told apart, left where the link puts them)
                secs[key] = None
            else:
                secs[key] = (size, align, "*(%s)" % name if len(l) == 1 else "*%s(%s)" % (obj, name))
    return {k: v for k, v in secs.items() if v}


def library(path, objdump, have, kind=".text"):
    """The same of a library, by name only: which of its members are linked
    is not known, so these are placed where hot and never fill a gap."""
    secs = {}
    for k, (size, align, pat) in sections([path], objdump, kind).items():
        name = k.split(":")[-1]
        if name not in have:
            old = secs.get(name, (0, 1))
            secs[name] = (max(size, old[0]), max(align, old[1]), "*(%s)" % name)
    return secs


def members(path, objdump, wanted):
    """{"MEMBER.o:.text": (size, align, pattern)} of the wanted members of a library."""
    out = subprocess.run([objdump, "-h", path], capture_output=True, text=True, check=True).stdout
    secs, obj = {}, None
    for l in out.splitlines():
        m = re.match(r"(\S+\.o):\s+file format", l)
        if m:
            obj = m[1]
            continue
        m = re.match(r"\s*\d+ \.text\s+([0-9a-f]+)\s+\S+\s+\S+\s+\S+\s+2\*\*(\d+)", l)
        key = "%s:.text" % obj
        if m and int(m[1], 16) and key in wanted:
            secs[key] = (int(m[1], 16), 1 << int(m[2]), "*%s:%s(.text)" % (path.split("/")[-1], obj))
    return secs


def block(path, objdump, taken):
    """[(offset, pattern)] and the size of an object's functions laid out together, in its order."""
    out = subprocess.run([objdump, "-h", path], capture_output=True, text=True, check=True).stdout
    name, at, l = path.split("/")[-1], 0, []
    for m in re.finditer(r"^\s*\d+ (\.text\.\S+)\s+([0-9a-f]+)\s", out, re.M):
        if int(m[2], 16) and m[1] not in taken and "%s:%s" % (name, m[1]) not in taken:
            l.append((at, "*%s(%s)" % (name, m[1])))
            at += (int(m[2], 16) + 31) & ~31
    return l, at


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pos")
    ap.add_argument("objs", nargs="+")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--more", action="append", default=[], help="another file of positions (the game's own functions)")
    ap.add_argument("--lib", action="append", default=[], help="a library (libdragon.a)")
    ap.add_argument("--member-lib", action="append", default=[], help="a library whose members are placed by name (libc.a)")
    ap.add_argument("--objdump", default="mips64-elf-objdump")
    ap.add_argument("--text", type=lambda s: int(s, 0), default=0x80000400, help="address of .text (n64.ld)")
    ap.add_argument("--base", type=lambda s: int(s, 0), default=0x80004000, help="address of the first placed function (after .boot)")
    a = ap.parse_args()

    secs = sections(a.objs, a.objdump)
    lib = {}
    for path in a.lib:
        lib.update(library(path, a.objdump, {k.split(":")[-1] for k in secs}))
    wanted = {l.split()[0] for p in [a.pos] + a.more for l in open(p) if l.split()}
    for path in a.member_lib:
        lib.update(members(path, a.objdump, wanted))
    secs.update(lib)
    pos, end, blocks, parts = {}, None, {}, {}
    for path in [a.pos] + a.more:
        for l in open(path):
            p = l.split("#")[0].split()
            if len(p) >= 2 and p[0] == "@end":
                end = int(p[1]) * 32
            elif len(p) >= 2 and p[0].endswith(".o:*"):
                blocks.update({o: int(p[1]) * 32 for o in a.objs if o.split("/")[-1] == p[0][:-2]})
            elif len(p) >= 2 and p[0] in secs:
                pos[p[0]] = int(p[1]) * 32
            elif len(p) >= 2 and any(k.endswith(".o:" + p[0]) for k in secs):
                print("layout: warning: several objects have %s, so it has no place (%s)"
                      % (p[0], ", ".join(k.split(":")[0] for k in secs if k.endswith(".o:" + p[0]))), file=sys.stderr)
    for o, x in blocks.items():
        parts[o], size = block(o, a.objdump, pos)
        for _, pat in parts[o]:      # (no fillers)
            sec = pat[pat.index("(") + 1:-1]
            secs.pop(sec if sec in secs else "%s:%s" % (o.split("/")[-1], sec), None)
        if size:
            secs[o], pos[o] = (size, 32, None), x
    hot = sorted((x, k) for k, x in pos.items())
    # Fillers by size, largest first out: any function that is not hot.
    # (Tier 1's code and the compact interpreter's have places of their own: tier1_order.ld, compact_order.ld.)
    fill = sorted((v[0], k) for k, v in secs.items() if k not in pos and k not in lib and not k.endswith(".text.tier1") and ".text.compact" not in k)
    entries, at, waste, hot_bytes = [], a.base, 0, 0
    while hot or end is not None:
        here = at % CACHE
        i = bisect.bisect_left(hot, (here, ""))
        if hot:
            x, k = hot.pop(i if i < len(hot) else 0)
        else:
            x, k, end = end, None, None
        to = at + (x - here) % CACHE
        # the gap, with the largest fillers that fit
        while fill:
            j = bisect.bisect_right(fill, (to - at, "\x7f")) - 1
            placed = False
            while j >= 0:
                size, f = fill[j]
                start = -(-at // secs[f][1]) * secs[f][1]
                if start + size <= to:
                    entries.append((None, secs[f][2]))
                    at, placed = start + size, True
                    fill.pop(j)
                    break
                j -= 1
            if not placed:
                break
        waste += to - at
        if k is None:
            entries.append((to - a.text, None))
            break
        entries += [(to - a.text + o, pat) for o, pat in parts.get(k, [(0, secs[k][2])])]
        at = to + secs[k][0]
        hot_bytes += secs[k][0]
    with open(a.out, "w") as f:
        f.write("/* Generated by n64/profile/layout_pack.py for this build. */\n.text : {\n  *(.boot)\n  . = ALIGN(16);\n")
        for off, pat in entries:
            f.write(("  . = MAX(., 0x%x);\n" % off if off is not None else "") + ("  %s\n" % pat if pat else ""))
        f.write("}\n")
    print("layout: %d hot functions, %d KB, at their cache positions; %d others in between; %.1f KB empty"
          % (len(pos), hot_bytes >> 10, sum(e[0] is None for e in entries), waste / 1024))


if __name__ == "__main__":
    main()
