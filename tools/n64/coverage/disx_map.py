#!/usr/bin/env python3
# Build a per-byte code/data map of SMW (US) from the SMWDisX source, read as
# data only. Output: disx_class.bin (0 unknown, 1 code, 2 data, 3 padding,
# 4 relocated/SPC data) and disx_starts.bin (1 = instruction start).
import os, re, sys

SRC = sys.argv[1]
OUT = sys.argv[2]
ROMSZ = 512 * 1024

VER = dict(japanese=False, english=True, hires=False, lores=True, pal=False,
           ntsc=True, arcade=False, console=True, english_console=True)
HAS = dict(rev_gfx=False)

sym = {}
for ln in open(os.path.join(SRC, 'SMW_U.sym'), errors='replace'):
    m = re.match(r'^([0-9A-Fa-f]{8})\s+(\S+)', ln)
    if m:
        a = int(m.group(1), 16)
        if (a & 0xFFFF) >= 0x8000 and (a >> 16) < 0x40:
            sym.setdefault(m.group(2), a)

def off(a):
    return ((a >> 16) & 0x7F) << 15 | (a & 0x7FFF)

cls = bytearray(ROMSZ)
starts = bytearray(ROMSZ)
stats = dict(sync_ok=0, sync_bad=0, bad_bytes=0, lost_fill=0, unk_lines=0)

IMPLIED = set('CLC CLD CLI CLV DEX DEY INX INY NOP PHA PHB PHD PHK PHP PHX PHY PLA PLB PLD PLP PLX PLY RTI RTL RTS SEC SED SEI STP TAX TAY TCD TCS TDC TSC TSX TXA TXS TXY TYA TYX WAI XBA XCE'.split())
ACC = set('ASL LSR ROL ROR INC DEC'.split())
BR = set('BCC BCS BEQ BMI BNE BPL BRA BVC BVS'.split())
ALLMN = IMPLIED | ACC | BR | set('ADC AND BIT CMP CPX CPY EOR LDA LDX LDY ORA SBC STA STX STY STZ TRB TSB JMP JML JSR JSL BRL PER PEA PEI REP SEP BRK COP WDM MVN MVP'.split())

def strip_comment(s):
    out, q = [], None
    for ch in s:
        if q:
            out.append(ch)
            if ch == q: q = None
        elif ch in '"\'':
            q = ch; out.append(ch)
        elif ch == ';':
            break
        else:
            out.append(ch)
    return ''.join(out).rstrip()

def split_top(s):
    items, cur, depth, q = [], [], 0, None
    for ch in s:
        if q:
            cur.append(ch)
            if ch == q: q = None
            continue
        if ch in '"': q = ch; cur.append(ch); continue
        if ch in '([': depth += 1
        if ch in ')]': depth -= 1
        if ch == ',' and depth == 0:
            items.append(''.join(cur).strip()); cur = []
        else:
            cur.append(ch)
    if cur or items: items.append(''.join(cur).strip())
    return items

def eval_cond(c):
    e = c
    e = re.sub(r'ver_is_(\w+)\(!_VER\)', lambda m: str(VER.get(m.group(1), None)), e)
    e = re.sub(r'ver_has_(\w+)\(!_VER\)', lambda m: str(HAS.get(m.group(1), None)), e)
    e = e.replace('&&', ' and ').replace('||', ' or ')
    e = re.sub(r'!(?!=)', ' not ', e)
    if not re.fullmatch(r'[\sA-Za-z()]*', e) or not set(re.findall(r'[A-Za-z]+', e)) <= {'True', 'False', 'and', 'or', 'not'}:
        return None
    return bool(eval(e, {'__builtins__': {}}, {}))

class St:
    pc = None          # SNES address
    lostkind = 4
    lost = None        # pc unknown since this physical point (set after base/arch)
    reloc = False
    spc = False
    block = []         # pending writes since last sync: (off, len, kind, is_start)
    blockstart = None

st = St()

def emit(n, kind, start=False):
    if st.pc is None or st.lost is not None:
        return
    if (st.pc & 0xFFFF) < 0x8000 or (st.pc >> 16) >= 0x40:
        st.pc += n; return
    room = 0x10000 - (st.pc & 0xFFFF)
    if n > room and (st.pc >> 16) < 0x40:
        st.block.append((st.pc, room, kind, start))
        st.pc = (st.pc & 0xFF0000) + 0x18000
        emit(n - room, kind); return
    st.block.append((st.pc, n, kind, start))
    st.pc += n

def commit(ok):
    if not st.block: return
    if ok:
        for a, n, k, s in st.block:
            o = off(a)
            for i in range(n):
                if o + i < ROMSZ: cls[o + i] = k
            if s and o < ROMSZ: starts[o] = 1
    else:
        kinds = {k for _, _, k, _ in st.block if k}
        k = kinds.pop() if len(kinds) == 1 else 0
        for a, n, _, _ in st.block:
            o = off(a)
            for i in range(n):
                if o + i < ROMSZ: cls[o + i] = k
        stats['bad_bytes'] += sum(n for _, n, _, _ in st.block)
    st.block = []

def sync(label):
    if label not in sym or st.reloc:
        return
    a = sym[label]
    if st.lost is not None:
        lo, hi = off(st.lost), off(a)
        if 0 <= hi - lo < 0x10000:
            for i in range(lo, hi): cls[i] = st.lostkind
            stats['lost_fill'] += hi - lo
            stats['lost_%d' % st.lostkind] = stats.get('lost_%d' % st.lostkind, 0) + hi - lo
        st.lost = None
        st.block = []
        st.pc = a
        return
    if st.pc == a:
        stats['sync_ok'] += 1; commit(True)
    else:
        stats['sync_bad'] += 1
        if stats['sync_bad'] <= 25: print('BAD', label, hex(a), hex(st.pc), st.pc - a, st.block[-3:] if st.block else None)
        commit(False)
    st.pc = a

def data_len(directive, args):
    w = dict(db=1, dw=2, dl=3, dd=4)[directive]
    n = 0
    for it in split_top(args):
        m = re.fullmatch(r'"(.*)"', it)
        if m and directive == 'db': n += len(m.group(1))
        elif it: n += w
    return n

def instr_len(mn, sfx, opnd):
    opnd = opnd.strip()
    if sfx: return 1 + dict(B=1, W=2, L=3)[sfx]
    if mn in IMPLIED or (mn in ACC and opnd in ('', 'A')):
        m = re.fullmatch(r'#(\d+)', opnd)
        return int(m.group(1)) if m else 1
    if mn in ACC:
        m = re.fullmatch(r'A\s*#(\d+)', opnd)
        if m: return int(m.group(1))
    if mn in BR: return 2
    if mn in ('BRL', 'PER', 'PEA', 'MVN', 'MVP'): return 3
    if mn in ('REP', 'SEP', 'BRK', 'COP', 'WDM', 'PEI'): return 2
    if mn in ('JSL',): return 4
    if mn == 'JML': return 3 if opnd.startswith('[') else 4
    if mn in ('JSR', 'JMP'): return 3
    return None

def handle_stmt(s, path):
    s = s.strip()
    if not s: return
    m = re.match(r'^([A-Za-z_][A-Za-z0-9_]*):\s*(.*)$', s)
    if m:
        sync(m.group(1)); handle_stmt(m.group(2), path); return
    m = re.match(r'^\.[A-Za-z0-9_]+:?\s*(.*)$', s)
    if m: handle_stmt(m.group(1), path); return
    m = re.match(r'^[+\-]+(\s+(.*))?$', s)
    if m: handle_stmt(m.group(2) or '', path); return
    low = s.lower()
    tok = low.split()[0]
    if tok == 'org':
        commit(True)
        st.pc = int(s.split()[1].lstrip('$'), 16); st.lost = None; return
    if tok == 'base':
        if low.split()[1] == 'off':
            st.reloc = False
        else:
            st.reloc = True
            if st.lost is None and st.pc is not None: st.lost = st.pc; st.lostkind = 4
        return
    if tok == 'arch':
        st.spc = 'spc700' in low
        if st.spc and st.lost is None and st.pc is not None: st.lost = st.pc; st.lostkind = 4
        return
    if st.spc or st.reloc:
        return
    if tok == 'skip':
        if st.pc is not None and st.lost is None:
            try: st.pc += eval_num(s.split()[1])
            except ValueError:
                if (st.pc & 0xFFFF) >= 0x8000: st.lost = st.pc; st.lostkind = 0
        return
    if tok in ('db', 'dw', 'dl', 'dd'):
        emit(data_len(tok, s[2:]), 2); return
    if tok == 'incbin':
        fn = re.search(r'"([^"]+)"', s).group(1)
        emit(os.path.getsize(os.path.join(SRC, fn)), 2); return
    if tok.startswith('%'):
        mm = re.match(r'%(\w+)\((.*)\)\s*$', s)
        name, args = mm.group(1), split_top(mm.group(2))
        if name in ('BorW', 'LorW', 'LorW_X'): emit(3, 1, True); return
        if name in ('WorB',): emit(2, 1, True); return
        if name in ('WorL_X',): emit(4, 1, True); return
        if name == 'insert_empty':
            emit(int(eval_num(args[1])), 3); return
        if name == 'DMASettings': emit(7, 2); return
        if name == 'HDMASettings': emit(5, 2); return
        if name == 'incpal':
            fn = args[0].strip('"')
            emit(os.path.getsize(os.path.join(SRC, fn)) // 3 * 2, 2); return
        if name == 'Ptr16_Table_Entry':
            emit(1, 2); return  # high byte here; low byte lands elsewhere
        stats['unk_lines'] += 1
        if st.lost is None: commit(True); st.lost = st.pc; st.lostkind = 2 if '/lvl/' in path else 0
        return
    mm = re.match(r'^([A-Za-z]{3})(?:\.([BWLbwl]))?\b\s*(.*)$', s)
    if mm and mm.group(1).upper() in ALLMN:
        n = instr_len(mm.group(1).upper(), (mm.group(2) or '').upper(), mm.group(3))
        if n is None:
            stats['unk_lines'] += 1; 
            if st.lost is None: st.lost = st.pc; st.lostkind = 0
            return
        emit(n, 1, True)
        # repeat count: each repeated op is its own instruction start
        if n > 1 and mm.group(3).strip().startswith('#') and mm.group(1).upper() in IMPLIED | ACC and not mm.group(2):
            a0 = st.pc - n
            st.block[-1] = (a0, 1, 1, True)
            for i in range(1, n): st.block.append((a0 + i, 1, 1, True))
        return
    if '=' in s or tok.startswith('!') or tok in ('function', 'print', 'assert', 'warnpc', 'namespace', 'check', 'pushpc', 'pullpc', 'lorom', 'asar', 'fillbyte', 'padbyte', 'cleartable', 'table'):
        return
    stats['unk_lines'] += 1
    if st.lost is None and st.pc is not None and (st.pc & 0xFFFF) >= 0x8000:
        commit(True); st.lost = st.pc; st.lostkind = 2 if '/lvl/' in path else 0
    if '/lvl/' not in path and stats['unk_lines'] < 60: print('UNK', path, s[:80])

def eval_num(t):
    t = t.strip()
    if t.startswith('$'): return int(t[1:], 16)
    return int(t)

def process(path):
    stack = []   # (active, taken)
    inmacro = False
    for raw in open(path, errors='replace'):
        s = strip_comment(raw).strip()
        if not s: continue
        low = s.lower()
        if inmacro:
            if low.startswith('endmacro'): inmacro = False
            continue
        if low.startswith('macro '): inmacro = True; continue
        active = all(a for a, _ in stack)
        if low.startswith('if ') or low == 'if':
            c = eval_cond(s[3:]) if active else False
            if c is None: print('COND?', s); c = False
            stack.append((c, c)); continue
        if low.startswith('elseif'):
            a, taken = stack[-1]
            outer = all(x for x, _ in stack[:-1])
            c = (not taken) and outer and eval_cond(s[7:])
            stack[-1] = (bool(c), taken or bool(c)); continue
        if low == 'else':
            a, taken = stack[-1]
            stack[-1] = (not taken, True); continue
        if low == 'endif':
            stack.pop(); continue
        if not active: continue
        if low.startswith('incsrc'):
            fn = re.search(r'"([^"]+)"', s).group(1)
            process(os.path.join(os.path.dirname(path), fn)); continue
        for part in re.split(r'\s:\s', s):   # "rep n : x" style chaining
            handle_stmt(part, path)

process(os.path.join(SRC, 'smw.asm'))
commit(True)
open(os.path.join(OUT, 'disx_class.bin'), 'wb').write(cls)
open(os.path.join(OUT, 'disx_starts.bin'), 'wb').write(starts)
from collections import Counter
c = Counter(cls)
print(stats)
for k, name in [(0, 'unknown'), (1, 'code'), (2, 'data'), (3, 'padding'), (4, 'reloc/spc')]:
    print(f'{name:10s} {c[k]:7d} {100*c[k]/ROMSZ:6.2f}%')
