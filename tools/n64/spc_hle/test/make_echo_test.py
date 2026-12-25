#!/usr/bin/env python3
"""A made-up sound driver whose variables the echo comes near, for testing
that the C driver and a late S-DSP agree about sound RAM (spc_hle.inc,
spc_hle_echo_near). No game's data.

  make_echo_test.py OUTDIR  ->  echo.bin (sound RAM with the driver in it),
                                echo.sfc (its upload stream), echo.json,
                                echoN.trace (the start at N moments)

The driver starts with the echo at page 0 (as at power on, echo writes
off), moves it away, and sets flag 3 of $08 in the last instruction before
its main loop (a polling one, so that the C's times are exact). Each turn
clears flag 1 of $08 (so it reads and stores that byte), does nothing more
if flag 3 is gone, and shows $02 in port 2; at a count of timer 0 it counts
in $02 and answers with that in port 1. Commands (port 0, answered there):
1 the echo to page 0, 2 away again, 3 echo writes on, 4 off, others
nothing. With 1 and 3 the echo writes over $00-$03, the count."""
import json, os, sys
B = bytes
def L(n): return ('label', n)
def dsp(reg, val): return B([0x8f, reg, 0xf2, 0x8f, val, 0xf3])   # MOV $F2,#reg ; MOV $F3,#val
def assemble(org, prog):
    labels = {}
    for final in (False, True):
        now = {}; out = bytearray(); pc = org
        for it in prog:
            if isinstance(it, bytes): out += it; pc += len(it); continue
            if it[0] == 'label': now[it[1]] = pc; continue
            a = labels.get(it[1], pc)
            if it[0] == 'abs': out += bytes([a & 255, a >> 8]); pc += 2
            else:
                d = a - (pc + 1) if final else 0
                assert -128 <= d <= 127, it
                out += bytes([d & 255]); pc += 1
        labels = now
    return bytes(out), labels
def command(n, reg, val): return [B([0x68, n, 0xd0]), ('rel', 'not%d' % n), dsp(reg, val), L('not%d' % n)]   # CMP A,#n ; BNE
prog = [
    L('boot'), B([0xcd, 0xef, 0xbd]),                              # MOV X,#$EF ; MOV SP,X
    B([0xe8, 0x00, 0xc4, 0x02, 0xc4, 0x08, 0xc4, 0x10]),           # MOV A,#0 ; to $02, $08, $10
    dsp(0x6c, 0x20), dsp(0x7d, 0x00),                              # FLG: echo writes off ; EDL 0
    L('start'), B([0xe4, 0xf5, 0xf0]), ('rel', 'start'),           # MOV A,$F5 ; BEQ start
    B([0x8f, 0x02, 0xfa, 0x8f, 0x01, 0xf1]),                       # MOV $FA,#2 ; MOV $F1,#$01
    dsp(0x6d, 0x40), B([0x62, 0x08]),                              # ESA $40 ; SET1 $08.3
    L('wait'), B([0x32, 0x08, 0x73, 0x08]), ('rel', 'dead'),       # CLR1 $08.1 ; BBC3 $08,dead
    B([0xe4, 0x02, 0xc4, 0xf6]),                                   # MOV A,$02 ; MOV $F6,A
    B([0xeb, 0xfd, 0xf0]), ('rel', 'wait'),                        # MOV Y,$FD ; BEQ wait
    # (a branch between the store and the read, so that the generator does not hand the value on)
    B([0xab, 0x02, 0xd0]), ('rel', 'some'), B([0x00]),             # INC $02 ; BNE some ; NOP
    L('some'), B([0xe4, 0x02, 0xc4, 0xf5]),                        # MOV A,$02 ; MOV $F5,A
    B([0xe4, 0xf4, 0x64, 0x10, 0xf0]), ('rel', 'dead'),            # MOV A,$F4 ; CMP A,$10 ; BEQ dead
    B([0xc4, 0x10, 0xc4, 0xf4, 0x28, 0x07]),                       # MOV $10,A ; MOV $F4,A ; AND A,#7
    *command(1, 0x6d, 0x00), *command(2, 0x6d, 0x40), *command(3, 0x6c, 0x00), *command(4, 0x6c, 0x20),
    L('dead'), B([0x5f]), ('abs', 'wait'),                         # JMP wait
]
ORG = 0x0500
code, lab = assemble(ORG, prog)
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
ram = bytearray(0x10000); ram[ORG:ORG + len(code)] = code
open(os.path.join(out, 'echo.bin'), 'wb').write(ram)
rom = bytearray(0x8000)
stream = bytes([len(code) & 255, len(code) >> 8, ORG & 255, ORG >> 8]) + code + bytes([0, 0, ORG & 255, ORG >> 8])
rom[:len(stream)] = stream
open(os.path.join(out, 'echo.sfc'), 'wb').write(rom)
json.dump({'name': 'spc_echo_test', 'roots': {'iter': '%04x' % lab['wait']}, 'yield': ['%04x' % lab['wait']], 'poll': {'timers': [0]},
           'lenient': True, 'comment': 'the test driver of tools/n64/spc_hle/test/make_echo_test.py'},
          open(os.path.join(out, 'echo.json'), 'w'))
cmds = [2, 1, 0, 2, 4, 1, 3, 0, 0, 4, 2, 3, 1, 5, 2, 4]
for n in range(8):
    t = ['UP0 64f 64f 00:8000 1 0', 'UP1 64f 64f %04x %04x' % (ORG, ORG), 'PW %x 1 1' % (0x3000 + 37 * n)]
    cyc = 0x9000
    for k, c in enumerate(cmds * 3):
        cyc += 9000 + ((k + n) * 7919) % 14000
        t.append('PW %x 0 %x' % (cyc, ((k + 1) * 8 + c) & 255))
    t.append('PW %x 2 0' % (cyc + 60000))
    open(os.path.join(out, 'echo%d.trace' % n), 'w').write('\n'.join(t) + '\n')
