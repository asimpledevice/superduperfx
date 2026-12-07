#!/usr/bin/env python3
"""SPC700 sound driver -> C (host tool).

Reads an image of sound RAM with a driver in it and a small description of
that driver (where it starts, where its main loop waits for a timer, its
jump tables) and writes C that does what the driver's code does, routine by
routine, on the same memory: one C function per subroutine, the SPC's
registers and flags as variables, stores and I/O through the macros of
runner/src/snes/spc_hle.h. The output is derived from a game's ROM and is
never committed.

  spc2c.py ROM.sfc|ARAM.bin DRIVER.json OUT.c
"""
import json, re, sys

ALU = ['OR', 'AND', 'EOR', 'CMP', 'ADC', 'SBC']
def cycle_table():
    """The SPC700's cycles by opcode, from the reference (runner/src/snes/spc.c)."""
    import os, re
    src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../runner/src/snes/spc.c')).read()
    body = re.search(r'k_spc_cycles\[256\] = \{(.*?)\};', src, re.S).group(1)
    t = [int(x) for x in re.findall(r'\d+', body)]
    assert len(t) == 256
    return t
CYCLES = cycle_table()
COND = {0x10: '!(fN & 0x80)', 0x30: '(fN & 0x80)', 0x50: '!fV', 0x70: 'fV', 0x90: '!fC', 0xb0: 'fC',
        0xd0: 'fZ', 0xf0: '!fZ'}

class Gen:
    def __init__(self, mem, desc):
        self.m = mem
        self.yields = {int(k, 16) for k in desc.get('yield', [])}
        self.tables = {int(k, 16): (int(v[0], 16), v[1]) for k, v in desc.get('tables', {}).items()}
        self.hooks = {int(k, 16): v for k, v in desc.get('hooks', {}).items()}
        self.roots = {k: int(v, 16) for k, v in desc['roots'].items()}
        self.timer = desc.get('timer', 0)
        x = desc.get('transfer', {})
        self.xfer = (int(x.get('pointer', '0'), 16), int(x.get('control', '0'), 16))
        self.funcs = {}          # entry pc -> {pc: (len, text, succs, falls)}
        self.todo = []
        self.uses_v = False
        self.code_bytes = set()

    def b(self, a): return self.m[a & 0xffff]
    def w(self, a): return self.b(a) | self.b(a + 1) << 8

    # --- operand helpers: return C expressions -------------------------------
    def dp(self, d): return d | (0x100 if self.p else 0)
    def page(self): return '0x100 | ' if self.p else ''
    def rd_const(self, a):
        if 0xf0 <= a <= 0xff: return f'IOR(0x{a:02x})'
        return f'RAM[0x{a:04x}]'
    def wr_const(self, a, v):
        if 0xf0 <= a <= 0xff: return f'IOW(0x{a:02x}, {v});'
        return f'WM(0x{a:04x}, {v});'
    def rd(self, e): return f'RD({e})'
    def wr(self, e, v): return f'WR({e}, {v});'

    def ea(self, mode, pc):
        """(expr or const int, operand bytes) for an addressing mode at pc (first operand byte)."""
        d = self.b(pc)
        if mode == 'd': return self.dp(d), 1
        if mode == 'd+X': return f'({self.page()}(uint8_t)(0x{d:02x} + X))', 1
        if mode == 'd+Y': return f'({self.page()}(uint8_t)(0x{d:02x} + Y))', 1
        if mode == '!a': return self.w(pc), 2
        if mode == '!a+X': return f'(uint16_t)(0x{self.w(pc):04x} + X)', 2
        if mode == '!a+Y': return f'(uint16_t)(0x{self.w(pc):04x} + Y)', 2
        if mode == '(X)': return f'({self.page()}X)', 0
        if mode == '(Y)': return f'({self.page()}Y)', 0
        if mode == '[d+X]': return f'RD16({self.page()}(uint8_t)(0x{d:02x} + X), {self.page()}(uint8_t)(0x{d:02x} + X + 1))', 1
        if mode == '[d]+Y': return f'(uint16_t)(RD16(0x{self.dp(d):04x}, 0x{self.dp((d + 1) & 0xff):04x}) + Y)', 1
        raise ValueError(mode)
    def R(self, e): return self.rd_const(e) if isinstance(e, int) else self.rd(e)
    def W(self, e, v): return self.wr_const(e, v) if isinstance(e, int) else self.wr(e, v)

    def alu(self, n, dst, val, store):
        """C for `dst n= val`; dst is an lvalue-ish C expr already read into t."""
        if n == 'OR': return f't = {dst} | {val}; fZ = fN = t;', True
        if n == 'AND': return f't = {dst} & {val}; fZ = fN = t;', True
        if n == 'EOR': return f't = {dst} ^ {val}; fZ = fN = t;', True
        if n == 'CMP': return f'r = {dst} + (({val}) ^ 0xff) + 1; fC = r > 0xff; fZ = fN = (uint8_t)r;', False
        v = f'(uint8_t)({val})' if n == 'ADC' else f'(uint8_t)(({val}) ^ 0xff)'
        return (f'u = {v}; s = {dst}; r = s + u + fC; fV = ((s ^ r) & (u ^ r) & 0x80) != 0; fC = r > 0xff; '
                f't = (uint8_t)r; fZ = fN = t;'), True

    # --- one instruction -------------------------------------------------------
    def insn(self, pc):
        """-> (length, C text, branch targets, falls through, call target)"""
        o = self.b(pc); hi, lo = o >> 4, o & 15
        m = self
        def rel(at): 
            v = self.b(at); return (at + 1 + (v - 256 if v > 127 else v)) & 0xffff
        # ALU families
        if o & 0x1f in (0x04, 0x05, 0x06, 0x07, 0x08, 0x14, 0x15, 0x16, 0x17) and (o >> 5) < 6:
            n = ALU[o >> 5]
            mode = {0x04: 'd', 0x05: '!a', 0x06: '(X)', 0x07: '[d+X]', 0x08: '#', 0x14: 'd+X', 0x15: '!a+X',
                    0x16: '!a+Y', 0x17: '[d]+Y'}[o & 0x1f]
            if mode == '#': val, k = f'0x{self.b(pc + 1):02x}', 1
            else:
                e, k = self.ea(mode, pc + 1); val = self.R(e)
            c, st = self.alu(n, 'A', val, True)
            return 1 + k, c + (' A = t;' if st else ''), [], True, None
        if o & 0x1f == 0x09 and (o >> 5) < 6:      # op dd,ds
            n = ALU[o >> 5]; src = self.dp(self.b(pc + 1)); dst = self.dp(self.b(pc + 2))
            c, st = self.alu(n, self.rd_const(dst), self.rd_const(src), True)
            return 3, c + (' ' + self.wr_const(dst, 't') if st else ''), [], True, None
        if o & 0x1f == 0x18 and (o >> 5) < 6:      # op d,#i
            n = ALU[o >> 5]; dst = self.dp(self.b(pc + 2))
            c, st = self.alu(n, self.rd_const(dst), f'0x{self.b(pc + 1):02x}', True)
            return 3, c + (' ' + self.wr_const(dst, 't') if st else ''), [], True, None
        if o & 0x1f == 0x19 and (o >> 5) < 6:      # op (X),(Y)
            n = ALU[o >> 5]; ex, _ = self.ea('(X)', pc); ey, _ = self.ea('(Y)', pc)
            c, st = self.alu(n, self.rd(ex), self.rd(ey), True)
            return 1, c + (' ' + self.wr(ex, 't') if st else ''), [], True, None
        # shifts
        if o & 0x9f in (0x0b, 0x0c, 0x1b, 0x1c) and o < 0x80:
            k = o >> 5
            def sh(v):
                return [f'r = {v} << 1; fC = r > 0xff; t = (uint8_t)r;',
                        f'r = {v} << 1 | fC; fC = r > 0xff; t = (uint8_t)r;',
                        f's = {v}; t = s >> 1; fC = s & 1;',
                        f's = {v}; t = (uint8_t)(s >> 1 | fC << 7); fC = s & 1;'][k] + ' fZ = fN = t;'
            if o & 0x1f == 0x1c: return 1, sh('A') + ' A = t;', [], True, None
            mode = {0x0b: 'd', 0x0c: '!a', 0x1b: 'd+X'}[o & 0x1f]
            e, n = self.ea(mode, pc + 1)
            if isinstance(e, int): return 1 + n, sh(self.R(e)) + ' ' + self.W(e, 't'), [], True, None
            return 1 + n, f'ea = {e}; ' + sh(self.rd('ea')) + ' ' + self.wr('ea', 't'), [], True, None
        if lo == 2:                                # SET1 / CLR1
            a = self.dp(self.b(pc + 1)); bit = 1 << (hi >> 1)
            v = f'{self.rd_const(a)} | 0x{bit:02x}' if not hi & 1 else f'{self.rd_const(a)} & 0x{bit ^ 0xff:02x}'
            return 2, self.wr_const(a, v), [], True, None
        if lo == 3:                                # BBS / BBC
            a = self.dp(self.b(pc + 1)); bit = 1 << (hi >> 1); t = rel(pc + 2)
            neg = '!' if hi & 1 else ''
            return 3, f'if ({neg}({self.rd_const(a)} & 0x{bit:02x})) {{ HLE_CYC(2); goto L_{t:04x}; }}', [t], True, None
        if o in COND:
            t = rel(pc + 1)
            if o in (0x50, 0x70): self.uses_v = True
            return 2, f'if ({COND[o]}) {{ HLE_CYC(2); goto L_{t:04x}; }}', [t], True, None
        if o == 0x2f: t = rel(pc + 1); return 2, f'goto L_{t:04x};', [t], False, None
        if o == 0x5f: t = self.w(pc + 1); return 3, f'goto L_{t:04x};', [t], False, None
        if o == 0x3f: t = self.w(pc + 1); return 3, f'HLE_CALL(f_{t:04x}, 0x{(pc + 3) & 0xffff:04x});', [], True, t
        if o == 0x6f: return 1, 'HLE_RET();', [], False, None
        if o == 0x1f:
            if pc not in self.tables: raise SystemExit(f'jump table at {pc:04x} is not described')
            tab, n = self.tables[pc]      # (where its entries are, how many; 0 is no routine)
            base = self.w(pc + 1)
            ts = sorted({self.w(tab + 2 * i) for i in range(n)} - {0})
            sw = ' '.join(f'case 0x{t:04x}: goto L_{t:04x};' for t in ts)
            return 3, f'switch (RD16w((uint16_t)(0x{base:04x} + X))) {{ {sw} default: HLE_LOST(0x{pc | self.p << 16:05x}); }}', ts, False, None
        simple = {
            0x00: '', 0x20: None, 0x40: None, 0x60: 'fC = 0;', 0x80: 'fC = 1;', 0xed: 'fC ^= 1;', 0xe0: 'fV = 0;',
            0xa0: '', 0xc0: '',
            0x1d: 'X--; fZ = fN = X;', 0x3d: 'X++; fZ = fN = X;', 0xdc: 'Y--; fZ = fN = Y;', 0xfc: 'Y++; fZ = fN = Y;',
            0x9c: 'A--; fZ = fN = A;', 0xbc: 'A++; fZ = fN = A;',
            0x5d: 'X = A; fZ = fN = X;', 0x7d: 'A = X; fZ = fN = A;', 0xdd: 'A = Y; fZ = fN = A;', 0xfd: 'Y = A; fZ = fN = Y;',
            0x9d: 'X = SP; fZ = fN = X;', 0xbd: 'SP = X;',
            0x2d: 'PUSH(A);', 0x4d: 'PUSH(X);', 0x6d: 'PUSH(Y);', 0xae: 'A = POP();', 0xce: 'X = POP();', 0xee: 'Y = POP();',
            0xcf: 'r = Y * A; A = (uint8_t)r; Y = (uint8_t)(r >> 8); fZ = fN = Y;',
            0x9f: 'A = (uint8_t)(A >> 4 | A << 4); fZ = fN = A;',
            0x9e: 'hle_div();',
        }
        if o in simple:
            if o == 0x20: self.p = 0; return 1, '', [], True, None
            if o == 0x40: self.p = 1; return 1, '', [], True, None
            return 1, simple[o], [], True, None
        imm = {0xe8: 'A', 0xcd: 'X', 0x8d: 'Y'}
        if o in imm: return 2, f'{imm[o]} = 0x{self.b(pc + 1):02x}; fZ = fN = {imm[o]};', [], True, None
        cmpi = {0xc8: 'X', 0xad: 'Y'}
        if o in cmpi:
            return 2, f'r = {cmpi[o]} + 0x{self.b(pc + 1) ^ 0xff:02x} + 1; fC = r > 0xff; fZ = fN = (uint8_t)r;', [], True, None
        cmpm = {0x3e: ('X', 'd'), 0x1e: ('X', '!a'), 0x7e: ('Y', 'd'), 0x5e: ('Y', '!a')}
        if o in cmpm:
            reg, mode = cmpm[o]; e, n = self.ea(mode, pc + 1)
            return 1 + n, f'r = {reg} + ({self.R(e)} ^ 0xff) + 1; fC = r > 0xff; fZ = fN = (uint8_t)r;', [], True, None
        load = {0xe4: ('A', 'd'), 0xe5: ('A', '!a'), 0xe6: ('A', '(X)'), 0xe7: ('A', '[d+X]'), 0xf4: ('A', 'd+X'),
                0xf5: ('A', '!a+X'), 0xf6: ('A', '!a+Y'), 0xf7: ('A', '[d]+Y'),
                0xf8: ('X', 'd'), 0xe9: ('X', '!a'), 0xf9: ('X', 'd+Y'),
                0xeb: ('Y', 'd'), 0xec: ('Y', '!a'), 0xfb: ('Y', 'd+X')}
        if o in load:
            reg, mode = load[o]; e, n = self.ea(mode, pc + 1)
            return 1 + n, f'{reg} = {self.R(e)}; fZ = fN = {reg};', [], True, None
        store = {0xc4: ('A', 'd'), 0xc5: ('A', '!a'), 0xc6: ('A', '(X)'), 0xc7: ('A', '[d+X]'), 0xd4: ('A', 'd+X'),
                 0xd5: ('A', '!a+X'), 0xd6: ('A', '!a+Y'), 0xd7: ('A', '[d]+Y'),
                 0xd8: ('X', 'd'), 0xc9: ('X', '!a'), 0xd9: ('X', 'd+Y'),
                 0xcb: ('Y', 'd'), 0xcc: ('Y', '!a'), 0xdb: ('Y', 'd+X')}
        if o in store:
            reg, mode = store[o]; e, n = self.ea(mode, pc + 1)
            return 1 + n, self.W(e, reg), [], True, None
        if o == 0xfa:
            return 3, self.wr_const(self.dp(self.b(pc + 2)), self.rd_const(self.dp(self.b(pc + 1)))), [], True, None
        if o == 0x8f:
            return 3, self.wr_const(self.dp(self.b(pc + 2)), f'0x{self.b(pc + 1):02x}'), [], True, None
        if o == 0xaf: return 1, f'WR({self.page()}X, A); X++;', [], True, None
        if o == 0xbf: return 1, f'A = RD({self.page()}X); X++; fZ = fN = A;', [], True, None
        incdec = {0xab: ('d', 1), 0xac: ('!a', 1), 0xbb: ('d+X', 1), 0x8b: ('d', -1), 0x8c: ('!a', -1), 0x9b: ('d+X', -1)}
        if o in incdec:
            mode, dlt = incdec[o]; e, n = self.ea(mode, pc + 1)
            if isinstance(e, int):
                return 1 + n, f't = (uint8_t)({self.R(e)} + {dlt}); fZ = fN = t; {self.W(e, "t")}', [], True, None
            return 1 + n, f'ea = {e}; t = (uint8_t)(RD(ea) + {dlt}); fZ = fN = t; WR(ea, t);', [], True, None
        if o in (0x2e, 0xde):                      # CBNE
            e, n = self.ea('d' if o == 0x2e else 'd+X', pc + 1); t = rel(pc + 2)
            return 3, f'if (A != {self.R(e)}) {{ HLE_CYC(2); goto L_{t:04x}; }}', [t], True, None
        if o == 0x6e:
            a = self.dp(self.b(pc + 1)); t = rel(pc + 2)
            return 3, f't = (uint8_t)({self.rd_const(a)} - 1); {self.wr_const(a, "t")} if (t) {{ HLE_CYC(2); HLE_CODECHK(0x{t | self.p << 16:05x}); goto L_{t:04x}; }}', [t], True, None
        if o == 0xfe:
            t = rel(pc + 1); return 2, f'if (--Y) {{ HLE_CYC(2); goto L_{t:04x}; }}', [t], True, None
        if o in (0x0e, 0x4e):
            a = self.w(pc + 1)
            v = 't | A' if o == 0x0e else 't & ~A'
            return 3, f't = {self.rd_const(a)}; r = A + (t ^ 0xff) + 1; fZ = fN = (uint8_t)r; {self.wr_const(a, "(uint8_t)(" + v + ")")}', [], True, None
        if o in (0xba, 0xda, 0x3a, 0x1a, 0x7a, 0x9a, 0x5a):
            d = self.b(pc + 1); lo_a = self.dp(d); hi_a = self.dp((d + 1) & 0xff)
            rdw = f'({self.rd_const(lo_a)} | {self.rd_const(hi_a)} << 8)'
            if o == 0xba: return 2, f'A = {self.rd_const(lo_a)}; Y = {self.rd_const(hi_a)}; fN = Y; fZ = A | Y;', [], True, None
            if o == 0xda: return 2, f'{self.wr_const(lo_a, "A")} {self.wr_const(hi_a, "Y")}', [], True, None
            if o in (0x3a, 0x1a):
                dl = '+ 1' if o == 0x3a else '- 1'
                return 2, (f'r = (uint16_t)({rdw} {dl}); {self.wr_const(lo_a, "(uint8_t)r")} '
                           f'{self.wr_const(hi_a, "(uint8_t)(r >> 8)")} fN = (uint8_t)(r >> 8); fZ = (uint8_t)(r | r >> 8);'), [], True, None
            ya = '(A | Y << 8)'
            if o == 0x7a:
                return 2, (f'u16 = {rdw}; r = {ya} + u16; fV = (({ya} ^ r) & (u16 ^ r) & 0x8000) != 0; fC = r > 0xffff; '
                           f'A = (uint8_t)r; Y = (uint8_t)(r >> 8); fN = Y; fZ = A | Y;'), [], True, None
            if o == 0x9a:
                return 2, (f'u16 = {rdw} ^ 0xffff; r = {ya} + u16 + 1; fV = (({ya} ^ r) & (u16 ^ r) & 0x8000) != 0; fC = r > 0xffff; '
                           f'A = (uint8_t)r; Y = (uint8_t)(r >> 8); fN = Y; fZ = A | Y;'), [], True, None
            return 2, (f'r = {ya} + ({rdw} ^ 0xffff) + 1; fC = r > 0xffff; fN = (uint8_t)(r >> 8); '
                       f'fZ = (uint8_t)(r | r >> 8);'), [], True, None
        raise SystemExit(f'opcode {o:02x} at {pc:04x} is not handled')

    # --- routines -----------------------------------------------------------------
    def routine(self, entry, root):
        body = {}; work = [(entry, 0)]; pstate = {}
        calls = set()
        while work:
            pc, p = work.pop()
            while True:
                if pc in body:
                    if pstate[pc] != p: raise SystemExit(f'{pc:04x} reached with P=0 and P=1')
                    break
                if pc in self.yields and pc != entry or (pc in self.yields and body):
                    body[pc] = (0, 'HLE_YIELD();' if not root else 'return;', [], False); pstate[pc] = p
                    break
                if pc in self.hooks and (body or pc != entry or True) and self.hooks[pc].get('replace'):
                    body[pc] = (0, self.hooks[pc]['replace'], [], False); pstate[pc] = p
                    break
                if pc != entry and pc in self.funcs_wanted:
                    body[pc] = (0, f'f_{pc:04x}(); return;', [], False); pstate[pc] = p
                    break
                self.p = p
                n, text, succ, falls, call = self.insn(pc)
                for i in range(n): self.code_bytes.add(pc + i)
                pstate[pc] = p; p2 = self.p
                if 'WM(' in text or 'WR(' in text:
                    # a store that may change the driver's code: checked after the instruction
                    # (a branch taken after the store carries its own check: DBNZ dp)
                    if 'goto' in text and 'HLE_CODECHK' not in text:
                        raise SystemExit(f'store and branch at {pc:04x}: no code check for it')
                    text += f' HLE_CODECHK(0x{((pc + n) & 0xffff) | p2 << 16:05x});'
                body[pc] = (n, text, succ, falls)
                if call is not None:
                    calls.add(call)
                    if p2: raise SystemExit(f'CALL at {pc:04x} with P=1')
                for t in succ: work.append((t, p2))
                if not falls: break
                pc = (pc + n) & 0xffff; p = p2
        return body, calls

    def run(self):
        self.funcs_wanted = set(self.roots.values()) - self.yields
        # the main-loop entry is reached by jumps from itself: not a routine to call
        done = {}; pend = [(pc, True) for pc in self.roots.values()]
        self.funcs_wanted = set()
        # first pass to learn the call targets, then again with them as tail calls
        for _ in range(2):
            done = {}; pend = [(pc, True) for pc in self.roots.values()]
            found = set()
            while pend:
                pc, root = pend.pop()
                if pc in done: continue
                body, calls = self.routine(pc, root)
                done[pc] = (body, root)
                for c in calls:
                    found.add(c)
                    if c not in done: pend.append((c, False))
            self.funcs_wanted = found
        return done

def emit(gen, done, out, name):
    L = []
    L.append(f'/* Generated by tools/n64/spc_hle/spc2c.py from a game\'s sound driver. Not committed. */')
    L.append('#define SPC_HLE_GENERATED 1')
    L.append('#include "snes/spc_hle.h"')
    code = sorted(gen.code_bytes)
    # the bytes the C was made from: checked against sound RAM before it is used
    runs = []
    for a in code:
        if runs and runs[-1][1] == a: runs[-1][1] = a + 1
        else: runs.append([a, a + 1])
    h = 2166136261
    for a, b in runs:
        for i in range(a, b): h = ((h ^ gen.m[i]) * 16777619) & 0xffffffff
    L.append(f'static const uint16_t s_code_runs[][2] = {{ {", ".join(f"{{0x{a:04x}, 0x{b:04x}}}" for a, b in runs)} }};')
    L.append(f'#define CODE_HASH 0x{h:08x}u')
    if any(a < 0x200 for a in code): raise SystemExit('driver code below $0200 (the stack, the I/O page) is not handled')
    lines = bytearray(256)
    for a in code: lines[a >> 8] |= 1 << ((a >> 5) & 7)
    L.append(f'static const uint8_t s_code_lines[256] = {{ {", ".join(str(b) for b in lines)} }};')
    def fast_stores(text):
        # a store to a fixed address on a line without code needs no check
        def one(m):
            a = int(m.group(1), 16)
            return m.group(0) if lines[a >> 8] & (1 << ((a >> 5) & 7)) else 'WMF(0x' + m.group(1) + ','
        text = re.sub(r'\bWM\(0x([0-9a-f]{4}),', one, text)
        if 'WM(' not in text and 'WR(' not in text: text = re.sub(r' ?HLE_CODECHK\(0x[0-9a-f]+\);', '', text)
        return text
    for pc in sorted(done): L.append(f'static void f_{pc:04x}(void);')
    for pc in sorted(done):
        body, root = done[pc]
        L.append(f'static void f_{pc:04x}(void) {{')
        L.append('  uint8_t t, s, u; uint16_t ea, u16; uint32_t r; (void)t; (void)s; (void)u; (void)ea; (void)u16; (void)r;')
        L.append(f'  goto L_{pc:04x};')
        pcs = sorted(body)
        # The SPC's cycles, charged a straight run at a time (its first
        # instruction pays for all of it): a run ends at a branch, call or
        # return and before an instruction something jumps to.
        targets = {pc} | {t for _, _, succ, _ in body.values() for t in succ}
        charge = {}; head = None
        for i, a in enumerate(pcs):
            n, text, succ, falls = body[a]
            if n == 0: head = None; continue
            contiguous = i > 0 and pcs[i - 1] + body[pcs[i - 1]][0] == a
            if head is None or a in targets or not contiguous: head = a; charge[head] = 0
            charge[head] += CYCLES[gen.m[a]]
            if succ or not falls or 'f_' in text or 'HLE_' in text or 'switch' in text: head = None
        for i, a in enumerate(pcs):
            n, text, succ, falls = body[a]
            text = fast_stores(text)
            if a in charge: text = f'HLE_CYC({charge[a]}); ' + text
            line = f'  L_{a:04x}: {text if text else ";"}'
            if falls:
                nxt = (a + n) & 0xffff
                if i + 1 >= len(pcs) or pcs[i + 1] != nxt: line += f' goto L_{nxt:04x};'
            L.append(line)
        L.append('}')
    L.append(f'static const uint16_t (*code_runs(unsigned *n, uint32_t *hash))[2] {{ *n = sizeof s_code_runs / sizeof s_code_runs[0]; *hash = CODE_HASH; return s_code_runs; }}')
    r = gen.roots
    def fn(k): return f'f_{r[k]:04x}' if k in r else '0'
    L.append(f'const SpcHleDriver {name} = {{ "{name}", {fn("boot")}, {fn("iter")}, {fn("after_transfer")}, {fn("iter_rest")}, '
             f'code_runs, s_code_lines, 0x{r["boot"]:04x}, 0x{sorted(gen.yields)[0]:04x}, 0x{r.get("after_transfer", 0):04x}, '
             f'0x{r.get("iter_rest", 0):04x}, {gen.timer}, 0x{gen.xfer[0]:02x}, 0x{gen.xfer[1]:02x} }};')
    open(out, 'w').write('\n'.join(L) + '\n')
    return len(code), len(done)

def image_from_rom(rom, where):
    """Sound RAM as the boot upload leaves it: the blocks of the stream at bank:address (LoROM)."""
    rom = rom[len(rom) & 0x7fff:]
    bank, adr = (int(x, 16) for x in where.split(':'))
    p = (bank & 0x7f) << 15 | (adr & 0x7fff)
    mem = bytearray(0x10000)
    while True:
        n = rom[p] | rom[p + 1] << 8; target = rom[p + 2] | rom[p + 3] << 8; p += 4
        if not n: return bytes(mem), target
        mem[target:target + n] = rom[p:p + n]; p += n

if __name__ == '__main__':
    desc = json.load(open(sys.argv[2]))
    if sys.argv[1].endswith('.bin'):
        mem = open(sys.argv[1], 'rb').read()
    else:
        mem, entry = image_from_rom(open(sys.argv[1], 'rb').read(), desc['upload'])
        if entry != int(desc['roots']['boot'], 16): raise SystemExit(f'the upload starts the driver at {entry:04x}')
    g = Gen(mem, desc)
    done = g.run()
    nb, nf = emit(g, done, sys.argv[3], desc['name'])
    print(f'{desc["name"]}: {nf} routines from {nb} bytes of code', file=sys.stderr)
