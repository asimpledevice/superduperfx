#!/usr/bin/env python3
"""Made-up sound drivers loaded one over the other, for testing that the
interpreter (SPCINT=1) finds each one's main loop itself. No game's data.

  make_swap_test.py OUTDIR  ->  swap.sfc, swapN.trace

Each counts its passes, answers with that count and with the last command,
and takes a command from port 0: $F0 loads the next driver (256 bytes through
ports 1 and 2) over the one before the last and jumps to it. Their waits:
A  $0500  MOV Y,$FD ; BEQ, after a start-up that waits 96 counts in a loop
          of the same kind (taken for the main loop at first, and given up)
B  $0800  a loop that polls port 0 and timer 1's counter (MOV Y)
C  $0500  MOV A,$FF ; BEQ, elsewhere on A's page
D  $0800  MOV Y,!$00FD ; BEQ. Command $E0 changes its operand to timer 1's
          counter and $E1 back; $D0 stops the driver in a loop with no end"""
import os, sys
from make_echo_test import B, L, dsp, assemble
def w(a): return bytes([a & 255, a >> 8])
def start(n):   # the timers: 0 and 1 at 125 us steps, 2 at 16
    return [B([0x8f, 0x07 + n, 0xfa, 0x8f, 0x0b, 0xfb, 0x8f, 0x61, 0xfc, 0x8f, 0x07, 0xf1])]
def body(dst, back, patch):
    p = [L('body'), B([0xab, 0x02, 0xe4, 0x02, 0xc4, 0xf6]),                   # INC $02 ; MOV A,$02 ; MOV $F6,A
         B([0x28, 0x1f, 0xfd, 0xfc]), L('dly'), B([0xab, 0x03, 0xfe]), ('rel', 'dly'),   # AND A,#$1F ; MOV Y,A ; INC Y ; INC $03 ; DBNZ Y
         B([0x8f, 0x10, 0xf2, 0xfa, 0x03, 0xf3]),                              # MOV $F2,#$10 ; MOV $F3,$03
         B([0xe4, 0xf4, 0xc4, 0xf7, 0x64, 0x10, 0xf0]), ('rel', 'none'),       # MOV A,$F4 ; MOV $F7,A ; CMP A,$10 ; BEQ none
         B([0xc4, 0x10, 0x68, 0xf0, 0xf0]), ('rel', 'load')]                   # MOV $10,A ; CMP A,#$F0 ; BEQ load
    if patch:
        p += [B([0x68, 0xd0, 0xf0]), ('rel', 'stop'),
              B([0x68, 0xe0, 0x90]), ('rel', 'none'), B([0x28, 0x01, 0x48, 0x01, 0x60, 0x88, 0xfd, 0xc5]), ('abs', 'wait1')]   # CMP A,#$E0 ; BCC none ; AND A,#1 ; EOR A,#1 ; CLRC ; ADC A,#$FD ; MOV !wait+1,A
    p += [L('none'), B([0x5f]), ('abs', back),
          L('load'), B([0x8d, 0x00]),                                         # MOV Y,#0
          L('l1'), B([0xe4, 0xf5, 0x64, 0x11, 0xf0]), ('rel', 'l1'),            # MOV A,$F5 ; CMP A,$11 ; BEQ l1
          B([0xc4, 0x11, 0xe4, 0xf6, 0xd6]), w(dst), B([0xe4, 0x11, 0xc4, 0xf5, 0xfc, 0xd0]), ('rel', 'l1'),   # MOV $11,A ; MOV A,$F6 ; MOV !dst+Y,A ; MOV A,$11 ; MOV $F5,A ; INC Y ; BNE l1
          B([0x5f]), w(dst)]
    if patch: p += [L('stop'), B([0x2f, 0xfe])]                                # BRA stop
    return p
A = [B([0xcd, 0xef, 0xbd, 0xe8, 0x00, 0xc4, 0x02, 0xc4, 0x03, 0xc4, 0x10, 0xc4, 0x11]), dsp(0x6c, 0x20), dsp(0x6d, 0x80)] + start(9) + [
    B([0xcd, 0x60]), L('s'), B([0xeb, 0xfd, 0xf0]), ('rel', 's'), B([0x1d, 0xd0]), ('rel', 's'),   # MOV X,#96 ; s: MOV Y,$FD ; BEQ s ; DEC X ; BNE s
    L('wait'), B([0xeb, 0xfd, 0xf0]), ('rel', 'wait')] + body(0x800, 'wait', False)
Bd = start(3) + [L('wait'), B([0xe4, 0xf4, 0x64, 0x10, 0xd0]), ('rel', 'body'), B([0xeb, 0xfe, 0xf0]), ('rel', 'wait')] + body(0x500, 'wait', False)
C = [B([0x00] * 37)] + start(5) + [L('wait'), B([0xe4, 0xff, 0xf0]), ('rel', 'wait')] + body(0x800, 'wait', False)
D = start(1) + [L('wait'), B([0xec]), L('wait1'), B([0xfd, 0x00, 0xf0]), ('rel', 'wait')] + body(0x500, 'wait', True)
code = []
for org, p in ((0x500, A), (0x800, Bd), (0x500, C), (0x800, D)):
    c, _ = assemble(org, p)
    assert len(c) <= 256, len(c)
    code.append(bytes(c) + bytes(256 - len(c)))
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
rom = bytearray(0x8000)
stream = w(256) + w(0x500) + code[0] + w(0) + w(0x500)
rom[:len(stream)] = stream
open(os.path.join(out, 'swap.sfc'), 'wb').write(rom)
for n in range(8):
    t = ['UP0 64f 64f 00:8000 1 0', 'UP1 64f 64f 0500 0500']; cyc = 0x3000; idx = 0; rnd = n * 7919 + 1
    def pw(port, val, wait):
        global cyc, rnd
        rnd = (rnd * 1664525 + 1013904223) & 0xffffffff
        t.append('PW %x %d %x' % (cyc, port, val)); cyc += wait + (rnd >> 16) % (wait // 2)
    def play(cmds):
        for c in cmds: pw(0, c, 40000)
    for k in (1, 2, 3):
        play([(k * 16 + i) & 0x7f for i in range(20)])
        pw(0, 0xf0, 4000)
        for b in code[k]:
            idx = (idx + 1) & 255
            pw(2, b, 4); pw(1, idx, 300)
        cyc += 3000
    play([0x41, 0x42, 0xe0, 0x43, 0x44, 0x45, 0xe1, 0x46, 0x47, 0xe0, 0x48, 0x49, 0x4a, 0xd0, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f, 0x50])
    open(os.path.join(out, 'swap%d.trace' % n), 'w').write('\n'.join(t) + '\n')
