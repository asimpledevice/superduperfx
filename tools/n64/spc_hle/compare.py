#!/usr/bin/env python3
"""How a driver run as C on its own clock differs from the emulated driver.

  compare.py EMULATED.log HLE.log

Both logs are harness logs of the same recorded run (S-DSP writes "D cycle
register value"). With its own clock the C driver's writes are not the
emulated driver's writes one for one (it never runs late, so it steps its
slides more often), so this compares what the S-DSP was told over time:
key-ons and key-offs in order with their distance in time, and the
register file sampled every 2048 SPC cycles (2 ms).
"""
import sys
def load(path):
    out = []
    for l in open(path):
        if l[0] == 'D':
            c, r, v = l.split()[1:4]   # (then the sample edges made so far)
            out.append((int(c, 16), int(r, 16), int(v, 16)))
    return out
def events(log, reg):
    return [(c, v) for c, r, v in log if r == reg and v]
def grid(log, step, end):
    regs = [0] * 128; out = []; i = 0
    for t in range(step, end, step):
        while i < len(log) and log[i][0] < t:
            regs[log[i][1]] = log[i][2]; i += 1
        out.append(bytes(regs))
    return out
a, b = load(sys.argv[1]), load(sys.argv[2])
print(f'S-DSP writes: emulated {len(a)}, as C {len(b)}')
for name, reg in (('key-on', 0x4c), ('key-off', 0x5c)):
    ea, eb = events(a, reg), events(b, reg)
    n = min(len(ea), len(eb))
    same = sum(1 for i in range(n) if ea[i][1] == eb[i][1])
    d = sorted(abs(ea[i][0] - eb[i][0]) for i in range(n) if ea[i][1] == eb[i][1])
    ms = lambda c: c / 1024.0
    print(f'{name}: emulated {len(ea)}, as C {len(eb)}; same voices in order {same} of {n}' +
          (f'; apart by median {ms(d[len(d)//2]):.2f} ms, 95% within {ms(d[int(len(d)*.95)]):.2f} ms, at most {ms(d[-1]):.2f} ms' if d else ''))
end = min(a[-1][0], b[-1][0])
ga, gb = grid(a, 2048, end), grid(b, 2048, end)
tot = diff = 0; by = {}
for x, y in zip(ga, gb):
    for r in range(128):
        if r & 0xf in (8, 9) or r == 0x7c: continue     # the S-DSP's own
        tot += 1
        if x[r] != y[r]: diff += 1; by[r & 0xf if r & 0xf < 8 else r] = by.get(r & 0xf if r & 0xf < 8 else r, 0) + 1
print(f'register file every 2 ms: {diff} of {tot} values differ ({100.0 * diff / tot:.2f}%)')
names = {0: 'VOL L', 1: 'VOL R', 2: 'pitch low', 3: 'pitch high', 4: 'source', 5: 'ADSR1', 6: 'ADSR2', 7: 'GAIN'}
for r, n in sorted(by.items(), key=lambda kv: -kv[1])[:8]:
    print(f'  {names.get(r, "register $%02x" % r)}: {n}')
