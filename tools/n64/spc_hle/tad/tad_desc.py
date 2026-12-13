#!/usr/bin/env python3
"""Driver description for spc2c.py from a build of the Terrific Audio Driver
(https://github.com/undisbeliever/terrific-audio-driver, zlib licence): its
audio-driver.bin and audio-driver.mlb (the symbols), as `make` in its
audio-driver directory writes them. The addresses differ from version to
version, so the description is made from the build and not kept here.

  tad_desc.py audio-driver.bin audio-driver.mlb > tad.json
"""
import json, re, sys

CODE_ADDR = 0x200 + 116          # common-memmap.inc: LOADER_ADDR + LOADER_SIZE
LOADER_ADDR = 0x200

def main():
    code = open(sys.argv[1], 'rb').read()
    sym = {}
    for line in open(sys.argv[2]):
        m = re.match(r'SpcRam:([0-9A-F]{4})(?:-[0-9A-F]{4})?:(\S+)', line)
        if m: sym[m.group(2)] = int(m.group(1), 16)
    def at(a): return code[a - CODE_ADDR]
    def find(pat):
        p = code.find(pat)
        if p < 0 or code.find(pat, p + 1) >= 0: raise SystemExit(f'pattern {pat.hex()} not found once')
        return p + CODE_ADDR
    loop = sym['mainloop_Loop']
    # the commands: jmp [CommandFunctionTable+X]
    cft = sym['CommandFunctionTable']
    cjmp = find(bytes([0x1f, cft & 255, cft >> 8]))
    # the bytecode instructions: their addresses pushed from two byte tables, then RET
    tl, th = sym['BytecodeInstructionTable_l'], sym['BytecodeInstructionTable_h']
    n = sym['BytecodeInstructionTable_l_End'] - tl
    push = find(bytes([0xf6, th & 255, th >> 8, 0x2d, 0xf6, tl & 255, tl >> 8, 0x2d]))
    ret = push + 8
    # cmp Y,#  bcs  mov Y,#0  mov A,[dp]+Y  incw dp  ret
    for op in (0xad, 0xb0, 0x8d, 0xf7, 0x3a):
        if at(ret) != op: raise SystemExit(f'the bytecode dispatch at {ret:04x} is not as expected')
        ret += 2
    if at(ret) != 0x6f: raise SystemExit(f'no RET at {ret:04x}')
    desc = {
        'name': 'spc_hle_tad',
        'comment': 'Terrific Audio Driver. Its loader and start-up run on the SPC700; the C takes over at the '
                   'main loop (mainloop_Loop), which polls the ports and two timers.',
        'image': {'at': f'{CODE_ADDR:04x}', 'size': len(code), 'find': code[:32].hex()},
        'roots': {'iter': f'{loop:04x}'},
        'yield': [f'{loop:04x}'],
        'lost': [f'{LOADER_ADDR:04x}'],
        'tables': {
            f'{cjmp:04x}': [f'{cft:04x}', (sym['CommandFunctionTableEnd'] - cft) // 2],
            f'{ret:04x}': {'lo': f'{tl:04x}', 'hi': f'{th:04x}', 'n': n},
        },
        'poll': {'timers': [0, 1]},
    }
    json.dump(desc, sys.stdout, indent=2)
    print()

if __name__ == '__main__': main()
