#!/usr/bin/env python3
"""A made-up sound driver for testing the interpreter's hand-over to the SPC700
and back (runner/src/snes/spc_hle.inc, spc_int.c). No game's data.

  make_test.py OUTDIR   ->  OUTDIR/test.sfc   a 32 KB "ROM": the driver's upload stream at 00:8000
                            OUTDIR/test.trace port writes for harness.c

The driver waits for timer 0. Each pass it stores the count, takes a new
byte from port 0 as a command (echoed to port 0; its low three bits pick a
routine through a jump table) and calls `tick`, which writes a running sum
to S-DSP register $10. What it writes to the S-DSP it reads back and shows in
ports 1 (the sum) and 3 (the rest). The commands:
  0, 1  write an S-DSP register
  2     calls a routine that returns somewhere else
  3     stores into the driver's code (tick's operand)
  4     PUSH PSW, which the interpreter does not have (the SPC700 goes on
        there, with every register and flag, to the end of the pass)
  5     puts tick's operand back
"""
import os, sys

def assemble(org, prog):
    """prog: list of ('label', name) | bytes | ('abs', name[, offset]) | ('rel', name)"""
    for final in (False, True):
        labels_now = {}; out = bytearray(); pc = org
        for it in prog:
            if isinstance(it, (bytes, bytearray)): out += it; pc += len(it)
            elif it[0] == 'label': labels_now[it[1]] = pc
            elif it[0] == 'abs':
                a = (labels.get(it[1], 0) + (it[2] if len(it) > 2 else 0)) if final else 0
                out += bytes([a & 255, a >> 8]); pc += 2
            elif it[0] == 'rel':
                d = (labels[it[1]] - (pc + 1)) if final else 0
                assert -128 <= d <= 127
                out += bytes([d & 255]); pc += 1
        labels = labels_now
    return bytes(out), labels

B = bytes
def L(n): return ('label', n)
def dsp(reg, val): return B([0x8f, reg, 0xf2, 0x8f, val, 0xf3, 0xfa, 0xf3, 0xf7])   # MOV $F2,#reg ; MOV $F3,#val ; MOV $F7,$F3
prog = [
    L('boot'), B([0xcd, 0xef, 0xbd]),            # MOV X,#$EF ; MOV SP,X
    B([0xe8, 0x00, 0xc4, 0x10, 0xc4, 0x12]),     # MOV A,#0 ; MOV $10,A ; MOV $12,A
    B([0x8f, 0x10, 0xfa, 0x8f, 0x01, 0xf1]),     # MOV $FA,#$10 ; MOV $F1,#$01
    L('wait'), B([0xeb, 0xfd]), B([0xf0]), ('rel', 'wait'),   # MOV Y,$FD ; BEQ wait
    L('iter'), B([0xcb, 0x11]),                  # MOV $11,Y
    B([0xe4, 0xf4, 0x64, 0x10, 0xf0]), ('rel', 'done'),       # MOV A,$F4 ; CMP A,$10 ; BEQ done
    B([0xc4, 0x10, 0xc4, 0xf4]),                 # MOV $10,A ; MOV $F4,A
    B([0x28, 0x07, 0x1c, 0x5d]),                 # AND A,#7 ; ASL A ; MOV X,A
    L('jump'), B([0x1f]), ('abs', 'table'),      # JMP [table+X]
    L('done'), B([0x3f]), ('abs', 'tick'), B([0x5f]), ('abs', 'wait'),   # CALL tick ; JMP wait
    L('h0'), dsp(0x00, 0x11), B([0x5f]), ('abs', 'done'),
    L('h1'), B([0x8f, 0x01, 0xf2, 0xe4, 0x11, 0xc4, 0xf3, 0xc4, 0xf7, 0x5f]), ('abs', 'done'),   # $01 = the count
    L('h2'), B([0x3f]), ('abs', 'trick'), dsp(0x02, 0x20), B([0x5f]), ('abs', 'done'),
    L('alt'), dsp(0x02, 0x22), B([0x5f]), ('abs', 'done'),
    # trick: throws its return address away and returns to alt (MOV A,#hi ; PUSH A ; MOV A,#lo ; PUSH A ; RET:
    # the two operands are filled in after assembly)
    L('trick'), B([0xae, 0xae]), L('trick_hi'), B([0xe8, 0x00, 0x2d]), L('trick_lo'), B([0xe8, 0x00, 0x2d, 0x6f]),
    L('h3'), B([0xe4, 0x10, 0xcd, 0x00, 0xd5]), ('abs', 'patch', 1), B([0x5f]), ('abs', 'done'),   # MOV A,$10 ; MOV X,#0 ; MOV !patch+1+X,A
    # h4: MOV A,#$22 ; MOV X,#$44 ; MOV Y,#$66 ; SETC ; PUSH PSW ; POP PSW ; ADC A,#1 (the carry) ; the three to the S-DSP
    L('h4'), B([0xe8, 0x22, 0xcd, 0x44, 0x8d, 0x66, 0x80, 0x0d, 0x8e, 0x88, 0x01]),
    *[x for r, op in ((0x04, 0xc4), (0x14, 0xd8), (0x24, 0xcb)) for x in (B([0x8f, r, 0xf2, op, 0xf3, op, 0xf7]),)], B([0x5f]), ('abs', 'done'),
    L('h5'), B([0xe8, 0x00, 0xc5]), ('abs', 'patch', 1), dsp(0x05, 0x55), B([0x5f]), ('abs', 'done'),
    # tick: $12 += count + (operand); S-DSP $10 = $12
    L('tick'), L('patch'), B([0xe8, 0x00]),      # MOV A,#0  (h3 and h5 store its operand)
    B([0x60, 0x84, 0x11, 0x60, 0x84, 0x12, 0xc4, 0x12]),   # CLRC ; ADC A,$11 ; CLRC ; ADC A,$12 ; MOV $12,A
    B([0x8f, 0x10, 0xf2, 0xc4, 0xf3, 0xfa, 0xf3, 0xf5, 0x6f]),     # MOV $F2,#$10 ; MOV $F3,A ; MOV $F5,$F3 ; RET
    L('table'), ('abs', 'h0'), ('abs', 'h1'), ('abs', 'h2'), ('abs', 'h3'), ('abs', 'h4'), ('abs', 'h5'),
    ('abs', 'h0'), ('abs', 'h0'),
]
ORG = 0x0500
code, lab = assemble(ORG, prog)
code = bytearray(code)
code[lab['trick_hi'] + 1 - ORG] = lab['alt'] >> 8
code[lab['trick_lo'] + 1 - ORG] = lab['alt'] & 255

out = sys.argv[1]; os.makedirs(out, exist_ok=True)
rom = bytearray(0x8000)
stream = bytes([len(code) & 255, len(code) >> 8, ORG & 255, ORG >> 8]) + bytes(code) + bytes([0, 0, ORG & 255, ORG >> 8])
rom[:len(stream)] = stream
open(os.path.join(out, 'test.sfc'), 'wb').write(rom)
# Port writes: a command every 9,000 to 23,000 SPC cycles (the high bits change so that each is new).
cmds = [0, 1, 2, 0, 4, 1, 2, 4, 4, 0, 3, 0, 1, 2, 4, 1, 5, 0, 1, 2, 4, 3, 2, 5, 5, 0, 4, 2, 1, 0]
t = ['UP0 64f 64f 00:8000 1 0', 'UP1 64f 64f %04x %04x' % (ORG, ORG)]
cyc = 0x8000
for k, c in enumerate(cmds * 4):
    cyc += 9000 + (k * 7919) % 14000
    t.append('PW %x 0 %x' % (cyc, ((k + 1) * 8 + c) & 255))
t.append('PW %x 1 0' % (cyc + 60000))
open(os.path.join(out, 'test.trace'), 'w').write('\n'.join(t) + '\n')
print('test driver: %d bytes at $%04x; %d commands' % (len(code), ORG, len(cmds) * 4), file=sys.stderr)
