#!/usr/bin/env python3
"""A made-up sound driver for testing that a variable learned as the driver
runs (SPCLEARN=1) is not taken as plain memory while a voice can read it. No
game's data.   make_learn_test.py OUTDIR  ->  edge.sfc, edgeN.trace (for
run_edge_test.sh, GEN=make_learn_test.py)

Twelve samples, 2 KB apart, each with a variable that is known by then behind
its end, on its last page: so no walk is made of it (dsp_frontend.c,
walk_busy_page), which would see the stores by itself. In turn: voice 0 is keyed on with the next sample,
the driver counts in its direct page until the voice is on its way, and reads a
register so that the S-DSP is brought up to there and those stores are plain; then it counts, for the first time and by an address in the
instruction, in the header of a block the voice is still to come to. Whether the
sample ends there (bit 0) says which count the voice read; the answer in port 1
holds it."""
import os, sys
from make_echo_test import B, L, dsp, assemble
def w(a): return bytes([a & 255, a >> 8])
N, BLOCK, BLOCKS, KNOWN = 12, 90, 200, 0x7f0
REGION = [0x2000 + 0x800 * i for i in range(N)]
prog = [B([0xcd, 0xef, 0xbd, 0xe8, 0x00, 0xc4, 0x02, 0xc4, 0x03, 0xc4, 0x04]),
        dsp(0x6c, 0x20), dsp(0x6d, 0x80), dsp(0x7d, 0x00), dsp(0x5d, 0x10), dsp(0x5c, 0x00),
        dsp(0x2d, 0x00), dsp(0x3d, 0x00), dsp(0x4d, 0x00), dsp(0x0c, 0x7f), dsp(0x1c, 0x7f),
        dsp(0x00, 64), dsp(0x01, 64), dsp(0x02, 0xff), dsp(0x03, 0x3f), dsp(0x05, 0x8f), dsp(0x06, 0xe0),
        L('start'), B([0xe4, 0xf5, 0xf0]), ('rel', 'start'), B([0x8f, 0x10, 0xfa, 0x8f, 0x01, 0xf1]),
        L('wait'), B([0xeb, 0xfd, 0xf0]), ('rel', 'wait')]
for i in range(N):
    nxt = 't%d' % (i + 1) if i + 1 < N else 'end'
    prog += [L('t%d' % i), B([0xe4, 0x04, 0x68, i, 0xf0, 3, 0x5f]), ('abs', nxt),               # MOV A,$04 ; CMP A,#i ; BEQ +3 ; JMP the next
             B([0xac]), w(REGION[i] + KNOWN), dsp(0x04, i), dsp(0x4c, 0x01), B([0x8d, 0xa0]), L('d%d' % i), B([0xab, 0x03, 0xfe]), ('rel', 'd%d' % i),   # MOV Y,#160 ; INC $03 ; DBNZ Y
             B([0x8f, 0x7c, 0xf2, 0xe4, 0xf3, 0xab, 0x03, 0xab, 0x03]),                         # ENDX read: the S-DSP brought up to date ; INC $03, twice
             B([0xcd, 0x04, 0x8d, 0x00]), L('c%d' % i), B([0xac]), w(REGION[i] + 9 * BLOCK), B([0xfe]), ('rel', 'c%d' % i),   # INC !the header ; DBNZ Y
             B([0x1d, 0xd0]), ('rel', 'c%d' % i), B([0x5f]), ('abs', 'end')]                    # DEC X ; BNE
prog += [L('end'), B([0x8f, 0x7c, 0xf2, 0xe4, 0xf3, 0x28, 0x01, 0x1c, 0x1c, 0x1c, 0x1c, 0x04, 0x04, 0xc4, 0xf5]),   # MOV A,ENDX ; AND A,#1 ; ASL A (4) ; OR A,$04 ; MOV $F5,A
         B([0xab, 0x04, 0xe4, 0x04, 0x68, N, 0xd0]), ('rel', 'on'), B([0xe8, 0x00, 0xc4, 0x04]), L('on'), B([0x5f]), ('abs', 'wait')]
ORG = 0x0500
code, lab = assemble(ORG, prog)
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
stream = w(len(code)) + w(ORG) + code
direc = b''.join(w(r) * 2 for r in REGION)
stream += w(len(direc)) + w(0x1000) + direc
rom = bytearray(0x8000)
for r in REGION:                                   # blocks of silence, the last loops
    s = bytearray(9 * BLOCKS); s[9 * (BLOCKS - 1)] = 3
    stream += w(len(s)) + w(r) + bytes(s)
stream += w(0) + w(ORG)
rom[:len(stream)] = stream
open(os.path.join(out, 'edge.sfc'), 'wb').write(rom)
for n in range(8):
    t = ['UP0 64f 64f 00:8000 1 0', 'UP1 64f 64f %04x %04x' % (ORG, ORG), 'PW %x 1 1' % (0x3000 + 37 * n)]
    for k in range(1, 60): t.append('PW %x 2 %x' % (0x9000 + k * 100003 + n * 977, k))
    open(os.path.join(out, 'edge%d.trace' % n), 'w').write('\n'.join(t) + '\n')
