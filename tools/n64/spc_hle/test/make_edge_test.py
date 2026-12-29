#!/usr/bin/env python3
"""A made-up sound driver whose stores race its voices, for testing that a
pass which does not stop at each sample edge (SPCRUN=1, spc_hle.h) still
stores everything a voice can see at its sample. No game's data.

  make_edge_test.py OUTDIR  ->  edge.bin, edge.sfc, edge.json, edgeN.trace

At a count of timer 0 it does one of three things in turn, then reads ENDX and
answers with it in port 1:
A  keys voice 0 on, passes a time that grows from turn to turn with stores to
   its variables only, and then sets the end flag in the header of the voice's
   fifth block (a store through X: not a variable). Before the voice is there,
   it ends; after, it does not.
B  keys voice 1 on and counts, for longer than a batch of the S-DSP and with
   no other store, in a variable that is the header of a block on the voice's
   way: whether it ends there says which count it read.
C  keys voice 2 on, on its way over $F2, passes a time that grows, and writes a
   register number with the end flag set to $F2: the byte of sound RAM under
   the register changes too, and the voice ends if it comes to it now."""
import json, os, sys
from make_echo_test import B, L, dsp, assemble
VAR = 0x4000 + 9 * 142
C_BLOCKS = 6   # voice 2's blocks before $F2
def w(a): return bytes([a & 255, a >> 8])
def turn(y): return [B([0xab, 0x03] * 5), B([0xfe]), ('rel', y)]   # INC $03, five times ; DBNZ Y
prog = [
    L('boot'), B([0xcd, 0xef, 0xbd]),                              # MOV X,#$EF ; MOV SP,X
    B([0xe8, 0x00, 0xc4, 0x02, 0xc4, 0x03]),
    dsp(0x6c, 0x20), dsp(0x6d, 0x80), dsp(0x7d, 0x00), dsp(0x5d, 0x10), dsp(0x5c, 0x00),
    dsp(0x2d, 0x00), dsp(0x3d, 0x00), dsp(0x4d, 0x00), B([0xe8, 0x00, 0xc4, 0x04, 0xcd, 0x3e]), L('clr'), B([0xaf, 0xc8, 0xe0, 0xd0]), ('rel', 'clr'), dsp(0x0c, 0x7f), dsp(0x1c, 0x7f),
    *[dsp(v << 4 | r, x) for v in (0, 1, 2) for r, x in ((0, 64), (1, 64), (2, 0xff), (3, 0x3f), (4, v), (5, 0x8f), (6, 0xe0))],
    L('start'), B([0xe4, 0xf5, 0xf0]), ('rel', 'start'),           # MOV A,$F5 ; BEQ start
    B([0x8f, 0x10, 0xfa, 0x8f, 0x01, 0xf1]),                       # MOV $FA,#16 ; MOV $F1,#$01
    L('wait'), B([0xeb, 0xfd, 0xf0]), ('rel', 'wait'),             # MOV Y,$FD ; BEQ wait
    B([0xab, 0x02, 0xab, 0x04, 0xe4, 0x04, 0x68, 0x01, 0xf0]), ('rel', 'a'),   # INC $02 ; INC $04 ; MOV A,$04 ; CMP A,#1 ; BEQ a
    B([0x68, 0x02, 0xd0]), ('rel', 'c'), B([0x5f]), ('abs', 'b'),  # CMP A,#2 ; BNE c ; JMP b
    L('c'), B([0xe8, 0x00, 0xc4, 0x04]), dsp(0x22, 0xff), dsp(0x23, 0x3f), dsp(0x4c, 0x04),   # voice 2's pitch, KON
    B([0xe4, 0x02, 0x28, 0x3e, 0xfd, 0xfc]), L('c1'), *turn('c1'),
    B([0x8f, 0x01, 0xf2, 0x8d, 0x10]), L('c2'), *turn('c2'),       # MOV $F2,#1 ; MOV Y,#16
    B([0x8f, 0x00, 0xf2, 0x8d, 0x40]), L('c3'), *turn('c3'),       # MOV $F2,#0 ; MOV Y,#64
    B([0x8f, 0x7c, 0xf2, 0xe4, 0xf3, 0xc4, 0xf5]),
    dsp(0x22, 0x00), dsp(0x23, 0x00),                              # (still from here on: it would keep the variables from being plain)
    B([0x5f]), ('abs', 'wait'),
    L('a'), dsp(0x4c, 0x01),                                       # KON voice 0
    B([0xe4, 0x02, 0x28, 0x3e, 0xfd, 0xfc]),                       # MOV A,$02 ; AND A,#$3E ; MOV Y,A ; INC Y
    L('a1'), *turn('a1'),
    B([0xcd, 0x24, 0xe8, 0x01, 0xd5]) + w(0x3000),                 # MOV X,#$24 ; MOV A,#1 ; MOV !$3000+X,A
    B([0x8d, 0x60]), L('a2'), *turn('a2'),
    B([0x8f, 0x7c, 0xf2, 0xe4, 0xf3, 0xc4, 0xf5]),                 # MOV $F2,#$7C ; MOV A,$F3 ; MOV $F5,A
    B([0xcd, 0x24, 0xe8, 0x00, 0xd5]) + w(0x3000),
    B([0x5f]), ('abs', 'wait'),
    L('b'), B([0xe8, 0x00, 0xc5]) + w(VAR), dsp(0x4c, 0x02),       # MOV A,#0 ; MOV !VAR,A ; KON voice 1
    B([0xe4, 0x02, 0x28, 0x0e, 0xfd, 0xfc, 0xcd, 0x0a]),           # Y: 1 to 15 ; MOV X,#10
    L('b1'), B([0xac]) + w(VAR), B([0xfe]), ('rel', 'b1'),         # INC !VAR ; DBNZ Y
    B([0x1d, 0xd0]), ('rel', 'b1'),                                # DEC X ; BNE b1 (Y is 0: 256 more)
    B([0x8f, 0x7c, 0xf2, 0xe4, 0xf3, 0xc4, 0xf5]),
    B([0x5f]), ('abs', 'wait'),
]
ORG = 0x0500
code, lab = assemble(ORG, prog)
direc = w(0x3000) * 2 + w(0x4000) * 2 + w(0xf2 - 9 * C_BLOCKS) * 2
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
ram = bytearray(0x10000); ram[ORG:ORG + len(code)] = code; ram[0x1000:0x1000 + len(direc)] = direc
open(os.path.join(out, 'edge.bin'), 'wb').write(ram)
rom = bytearray(0x8000)
stream = w(len(code)) + w(ORG) + code + w(len(direc)) + w(0x1000) + direc + w(0) + w(ORG)
rom[:len(stream)] = stream
open(os.path.join(out, 'edge.sfc'), 'wb').write(rom)
json.dump({'name': 'spc_edge_test', 'roots': {'iter': '%04x' % lab['wait']}, 'yield': ['%04x' % lab['wait']], 'poll': {'timers': [0]},
           'lenient': True, 'comment': 'the test driver of tools/n64/spc_hle/test/make_edge_test.py'},
          open(os.path.join(out, 'edge.json'), 'w'))
for n in range(8):
    t = ['UP0 64f 64f 00:8000 1 0', 'UP1 64f 64f %04x %04x' % (ORG, ORG), 'PW %x 1 1' % (0x3000 + 37 * n)]
    for k in range(1, 60): t.append('PW %x 2 %x' % (0x9000 + k * 100003 + n * 977, k))
    open(os.path.join(out, 'edge%d.trace' % n), 'w').write('\n'.join(t) + '\n')
