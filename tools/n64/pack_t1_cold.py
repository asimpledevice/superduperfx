#!/usr/bin/env python3
"""Pack the Tier 1 code left out of RAM for the code cache.

  pack_t1_cold.py MAIN.elf COLD.o OUT.pack

COLD.o is interp_bridge.c compiled with T1_COLD_UNIT (n64/Makefile): each
load unit's functions lie in a section .text.t1c.N and the table of their
keys (t1c_table) in .rodata.tier1c. The object is not linked. This tool is
the link: every reference a unit makes is resolved here, against MAIN.elf,
by the name of the symbol it means:

  - a global symbol: MAIN.elf's of that name;
  - a static of interp_bridge.c (the object holds its own copy of each, and
    the reference names that copy's section): MAIN.elf's local symbol of
    that name from interp_bridge.c;
  - the unit itself (a call between its functions): left relative, and
    listed for the loader, which adds where the unit lies.

Anything else stops the build with the reference named: a name MAIN.elf
does not have, a clone of a function (name.constprop.N and the like: the
two compilations need not have made the same one), another unit, data of
the object without a name (a jump table, a string), a relocation type not
handled.

The pack (big-endian words; docs/n64/TIER1_C.md, "The code cache"):

  0   'T1C1', keys, units, the largest unit's bytes (whole 32s),
      the bytes up to the first unit's code, MAIN.elf's t1_table, 0, 0
  32  keys: { key, unit << 21 | entry << 15 | the function's word in the
      unit }, sorted by key
      units: { code's offset, bytes, relocations' offset, their count }
      relocations: for each unit, the word index (16 bits) of each jal into
      the unit itself
      the units' code, each at a multiple of 32

The pack is the game's code: it stays in the build directory.
"""
import struct
import sys

SHT_SYMTAB, SHT_REL, SHT_RELA = 2, 9, 4
R_32, R_26, R_HI16, R_LO16, R_GPREL16 = 2, 4, 5, 6, 7
RNAME = {2: 'R_MIPS_32', 4: 'R_MIPS_26', 5: 'R_MIPS_HI16', 6: 'R_MIPS_LO16', 7: 'R_MIPS_GPREL16'}


def die(msg):
    sys.exit('pack_t1_cold: ' + msg)


class Elf:
    def __init__(self, path):
        self.path = path
        d = self.d = open(path, 'rb').read()
        if d[:6] != b'\x7fELF\x01\x02':
            die('%s: not a 32-bit big-endian ELF' % path)
        shoff, = struct.unpack_from('>I', d, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from('>HHH', d, 0x2e)
        self.sec = []
        for i in range(shnum):
            name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from('>10I', d, shoff + i * shentsize)
            self.sec.append(dict(name=name, type=typ, addr=addr, off=off, size=size, link=link, info=info, align=align))
        strs = self.sec[shstrndx]
        for s in self.sec:
            s['name'] = self.cstr(strs['off'] + s['name'])
        self.syms = []
        for s in self.sec:
            if s['type'] != SHT_SYMTAB:
                continue
            st = self.sec[s['link']]
            f = None
            for i in range(s['size'] // 16):
                name, value, size, info, other, shndx = struct.unpack_from('>IIIBBH', d, s['off'] + i * 16)
                sym = dict(name=self.cstr(st['off'] + name), value=value, size=size, bind=info >> 4, type=info & 15, shndx=shndx, file=f)
                if sym['type'] == 4:     # STT_FILE
                    f = sym['name']
                    sym['file'] = f
                if sym['bind']:
                    sym['file'] = None
                self.syms.append(sym)

    def cstr(self, off):
        return self.d[off:self.d.index(b'\0', off)].decode()

    def data(self, s):
        return bytearray(self.d[s['off']:s['off'] + s['size']])

    def rels(self, idx):
        """the relocations of section idx, in the object's order"""
        out = []
        for s in self.sec:
            if s['info'] != idx or s['type'] not in (SHT_REL, SHT_RELA):
                continue
            if s['type'] == SHT_RELA:
                die('%s: %s: RELA relocations are not handled' % (self.path, s['name']))
            for i in range(s['size'] // 8):
                off, info = struct.unpack_from('>II', self.d, s['off'] + i * 8)
                out.append((off, info >> 8, info & 0xff))
        return out


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main_elf, obj = Elf(sys.argv[1]), Elf(sys.argv[2])

    # MAIN.elf's names
    glob, loc_tu, loc_all = {}, {}, {}
    for s in main_elf.syms:
        if not s['name'] or s['type'] in (3, 4) or s['shndx'] == 0:
            continue
        if s['bind']:
            glob[s['name']] = s
        else:
            if s['file'] and s['file'].endswith('interp_bridge.c'):
                loc_tu.setdefault(s['name'], []).append(s)
            loc_all.setdefault(s['name'], []).append(s)
    if '_gp' not in glob or 't1_table' not in glob:
        die('%s: no _gp or no t1_table' % main_elf.path)
    gp = glob['_gp']['value']

    # the object's named symbols by section, for references that name a section
    named = {}
    for s in obj.syms:
        if s['name'] and s['type'] in (0, 1, 2) and 0 < s['shndx'] < 0xff00:
            named.setdefault(s['shndx'], []).append(s)

    units = {}     # unit number -> section index
    for i, s in enumerate(obj.sec):
        if s['name'].startswith('.text.t1c.') and s['type'] == 1:
            units[int(s['name'][10:])] = i
    unit_of = {v: k for k, v in units.items()}
    errors = {}

    def err(msg):
        errors[msg] = errors.get(msg, 0) + 1

    def outside(shndx, off, what):
        """the address in MAIN.elf of what the object has at shndx + off"""
        sname = obj.sec[shndx]['name']
        for c in named.get(shndx, ()):
            if c['value'] <= off < c['value'] + max(c['size'], 1):
                break
        else:
            err('%s: %s+%#x has no name in the object' % (what, sname, off))
            return None
        name = c['name']
        if c['bind']:
            m = [glob[name]] if name in glob else []
        else:
            m = loc_tu.get(name) or loc_all.get(name, [])
        if '.' in name:
            err("%s: '%s' is a clone or a numbered static: the program's need not be the same" % (what, name))
            return None
        if len(m) != 1:
            err("%s: '%s' (%s) is %s in the program" % (what, name, sname, 'not' if not m else 'there %d times' % len(m)))
            return None
        if c['type'] == 2 and off != c['value']:
            err("%s: into the middle of function '%s'" % (what, name))
            return None
        if c['type'] == 1 and m[0]['size'] != c['size']:
            err("%s: '%s' is %d bytes here and %d in the program" % (what, name, c['size'], m[0]['size']))
            return None
        return m[0]['value'] + off - c['value']

    def target(u, symi, addend, what):
        """('unit', offset) or ('abs', address) or None"""
        s = obj.syms[symi]
        if s['shndx'] == 0:
            if s['name'] not in glob:
                err("%s: '%s' is not in the program" % (what, s['name']))
                return None
            return ('abs', (glob[s['name']]['value'] + addend) & 0xffffffff)
        if s['shndx'] >= 0xff00:
            err("%s: '%s' has no section" % (what, s['name']))
            return None
        off = (s['value'] + addend) & 0xffffffff
        if s['shndx'] == units[u]:
            return ('unit', off)
        if s['shndx'] in unit_of:
            err('%s: unit %d refers to unit %d' % (what, u, unit_of[s['shndx']]))
            return None
        a = outside(s['shndx'], off, what)
        return None if a is None else ('abs', a)

    images, relocs = {}, {}
    for u in sorted(units):
        si = units[u]
        img = obj.data(obj.sec[si])
        if len(img) & 3:
            die('unit %d: %d bytes' % (u, len(img)))
        rl = obj.rels(si)
        jal, hi_of = [], {}   # (hi_of: the addend's high half for the LO16s that follow a HI16)
        for n, (off, symi, typ) in enumerate(rl):
            what = RNAME.get(typ, 'relocation type %d' % typ)
            w, = struct.unpack_from('>I', img, off)
            if typ == R_26:
                t = target(u, symi, (w & 0x03ffffff) << 2, what)
                if not t:
                    continue
                if t[0] == 'unit':
                    jal.append(off >> 2)
                elif t[1] >> 28 != 8:
                    err('%s: target %#x is outside kseg0' % (what, t[1]))
                w = (w & 0xfc000000) | (t[1] >> 2 & 0x03ffffff)
            elif typ == R_HI16:
                # (the addend's low half is in the next LO16 of the same symbol)
                lo = next((x for x in rl[n + 1:] if x[2] == R_LO16 and x[1] == symi), None)
                if lo is None:
                    err('%s: no LO16 follows' % what)
                    continue
                lw, = struct.unpack_from('>I', img, lo[0])
                hi_of[symi] = (w & 0xffff) << 16
                ahl = hi_of[symi] + ((lw & 0xffff) ^ 0x8000) - 0x8000
                t = target(u, symi, ahl, what)
                if not t:
                    continue
                if t[0] == 'unit':
                    err('%s: the address of something in the unit itself' % what)
                    continue
                w = (w & 0xffff0000) | ((t[1] + 0x8000) >> 16 & 0xffff)
            elif typ == R_LO16:
                ahl = hi_of.get(symi, 0) + ((w & 0xffff) ^ 0x8000) - 0x8000
                t = target(u, symi, ahl, what)
                if not t:
                    continue
                if t[0] == 'unit':
                    err('%s: the address of something in the unit itself' % what)
                    continue
                w = (w & 0xffff0000) | (t[1] & 0xffff)
            elif typ == R_GPREL16:
                t = target(u, symi, ((w & 0xffff) ^ 0x8000) - 0x8000, what)
                if not t:
                    continue
                d = t[1] - gp if t[0] == 'abs' else None
                if d is None or not -0x8000 <= d < 0x8000:
                    err("%s: '%s' is not in reach of the program's $gp" % (what, obj.syms[symi]['name'] or obj.sec[obj.syms[symi]['shndx']]['name']))
                    continue
                w = (w & 0xffff0000) | (d & 0xffff)
            else:
                err('%s at unit %d + %#x is not handled' % (what, u, off))
                continue
            struct.pack_into('>I', img, off, w)
        if jal and max(jal) > 0xffff:
            die('unit %d: %d bytes is too large for 16-bit relocations' % (u, len(img)))
        images[u], relocs[u] = img, jal

    # the table of keys
    tsec = [i for i, s in enumerate(obj.sec) if s['name'] == '.rodata.tier1c' and s['type'] == 1]
    ntab = [s for s in obj.syms if s['name'] == 't1c_ntable' and s['shndx'] and s['shndx'] < 0xff00]
    tab = [s for s in obj.syms if s['name'] == 't1c_table']
    if len(tsec) != 1 or len(tab) != 1 or len(ntab) != 1:
        die('%s: no t1c_table' % obj.path)
    ns = obj.sec[ntab[0]['shndx']]
    count, = struct.unpack_from('>I', obj.d, ns['off'] + ntab[0]['value'])
    tdata = obj.data(obj.sec[tsec[0]])
    trel = {off: (symi, typ) for off, symi, typ in obj.rels(tsec[0])}
    keys = []
    for i in range(count):
        o = tab[0]['value'] + i * 12
        key, fn, entry = struct.unpack_from('>III', tdata, o)
        if o + 4 not in trel or trel[o + 4][1] != R_32:
            die('t1c_table[%d]: no function' % i)
        s = obj.syms[trel[o + 4][0]]
        if s['shndx'] not in unit_of:
            die("t1c_table[%d]: '%s' is in no unit" % (i, s['name']))
        u, off = unit_of[s['shndx']], s['value'] + fn
        if entry > 63 or off & 3 or off >> 2 > 0x7fff or u > 0x7ff:
            die('t1c_table[%d]: unit %d, entry %d, offset %#x do not fit the table' % (i, u, entry, off))
        keys.append((key, u << 21 | entry << 15 | off >> 2))
    keys.sort()

    if errors:
        for m, n in sorted(errors.items(), key=lambda x: -x[1]):
            sys.stderr.write('pack_t1_cold: %s (%d)\n' % (m, n))
        die('%d references not resolved' % sum(errors.values()))

    nu = max(units) + 1 if units else 0
    if sorted(units) != list(range(nu)):
        die('units are not numbered 0..%d' % (nu - 1))
    head = 32 + len(keys) * 8 + nu * 16
    rel_at, at = {}, head
    for u in range(nu):
        rel_at[u] = at
        at += len(relocs[u]) * 2
    code0 = (at + 31) & ~31
    data_at, at = {}, code0
    for u in range(nu):
        data_at[u] = at
        at = (at + len(images[u]) + 31) & ~31
    largest = max(((len(images[u]) + 31) & ~31 for u in range(nu)), default=0)
    out = bytearray(at)
    struct.pack_into('>8I', out, 0, 0x54314331, len(keys), nu, largest, code0, glob['t1_table']['value'], 0, 0)
    for i, (k, l) in enumerate(keys):
        struct.pack_into('>II', out, 32 + i * 8, k, l)
    for u in range(nu):
        struct.pack_into('>4I', out, 32 + len(keys) * 8 + u * 16, data_at[u], len(images[u]), rel_at[u], len(relocs[u]))
        for i, r in enumerate(relocs[u]):
            struct.pack_into('>H', out, rel_at[u] + i * 2, r)
        out[data_at[u]:data_at[u] + len(images[u])] = images[u]
    open(sys.argv[3], 'wb').write(out)
    sizes = sorted(len(images[u]) for u in range(nu))
    print('    [T1PACK] %d keys in %d units: %d bytes of code (a unit: median %d, largest %d), %d bytes of tables, %d calls inside units'
          % (len(keys), nu, sum(sizes), sizes[len(sizes) // 2] if sizes else 0, largest, code0, sum(len(r) for r in relocs.values())))


if __name__ == '__main__':
    main()
