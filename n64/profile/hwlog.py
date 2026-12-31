#!/usr/bin/env python3
"""Read a log a HWLOG=1 ROM wrote to the SD card (n64/src/n64_hwlog.c).

  hwlog.py LOG                  every run in it: averages, stretches, slowest windows
  hwlog.py LOG --run N          only run N (the first is 1; default all)
  hwlog.py LOG --against LOG2   window by window against another log's last run
  hwlog.py LOG --run N --replay OUT.inc
                                the pad of run N, to play it again in ares: build with
                                EXTRA_CFLAGS='-DN64_INPUT_CHANGES=\\"/path/OUT.inc\\"'
LOG may be a file from the card or a debug log of ares with the lines in it."""
import argparse

NAMES = ('first frames us worst_us worst_frame worst_cpu worst_ppu worst_wait over17 over34 cpu ppu present '
         'wait_buffer wait_rdp sound rdp_pipe rdp_cmd rdp_tmem rsp_idle rom_pages dry').split()


def read(path):
    runs = []
    for line in open(path, errors='replace'):
        if line.startswith('# sdfx log'):
            runs.append({'head': line[2:].strip(), 'w': [], 'pad': [], 'writes': [], 'lost': 0})
        if not runs:
            continue
        t = line.split()
        if not t or t[0] not in ('F', 'P', 'W', 'L'):
            continue
        try:
            if t[0] == 'F' and len(t) == len(NAMES) + 1:
                runs[-1]['w'].append(dict(zip(NAMES, map(int, t[1:]))))
            elif t[0] == 'P' and len(t) == 3:
                runs[-1]['pad'].append((int(t[1]), int(t[2], 16)))
            elif t[0] == 'W' and len(t) == 4:
                runs[-1]['writes'].append(tuple(map(int, t[1:])))
            elif t[0] == 'L' and len(t) == 2:
                runs[-1]['lost'] += int(t[1])
        except ValueError:
            pass   # a line cut short
    return runs


def ms(us):
    return f'{us / 1000:6.2f}'


def row(label, ws):
    n = sum(w['frames'] for w in ws)
    a = lambda k: sum(w[k] * w['frames'] for w in ws) / n
    print(f"{label:>15} {n:6d} {ms(a('us'))} {1e6 / a('us'):5.1f} {ms(max(w['worst_us'] for w in ws))} "
          f"{100 * sum(w['over17'] for w in ws) / n:5.1f} {100 * sum(w['over34'] for w in ws) / n:5.1f} "
          f"{ms(a('cpu'))} {ms(a('ppu'))} {ms(a('present'))} {ms(a('wait_buffer'))} {ms(a('wait_rdp'))} {ms(a('sound'))} "
          f"{ms(a('rdp_pipe'))} {ms(a('rdp_cmd'))} {ms(a('rdp_tmem'))} {a('rsp_idle') / 10:5.1f} "
          f"{sum(w['rom_pages'] for w in ws) / n:6.2f} {sum(w['dry'] for w in ws):4d}")


HEAD = (f"{'frames':>15} {'n':>6} {'ms':>6} {'fps':>5} {'worst':>6} {'>17%':>5} {'>34%':>5} {'cpu':>6} {'ppu':>6} {'pres':>6} "
        f"{'w.buf':>6} {'w.rdp':>6} {'sound':>6} {'rdp':>6} {'rdpcmd':>6} {'tmem':>6} {'rsp0%':>5} {'pages':>6} {'dry':>4}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('log')
    ap.add_argument('--run', type=int)
    ap.add_argument('--against')
    ap.add_argument('--replay')
    ap.add_argument('--every', type=int, default=1800, help='frames a stretch (default 1800)')
    o = ap.parse_args()
    runs = read(o.log)
    if not runs:
        raise SystemExit('no log in ' + o.log)
    if o.run is not None and not 1 <= o.run <= len(runs):
        raise SystemExit(f'{o.log} has {len(runs)} runs')
    if o.replay:
        r = runs[(o.run or len(runs)) - 1]
        with open(o.replay, 'w') as f:
            f.write('{0, 0},\n' + ''.join(f'{{{a}, 0x{m:x}}},\n' for a, m in r['pad']))
        print(f"{len(r['pad'])} changes of the pad to {o.replay}")
        return
    if o.against:
        a = {w['first']: w for w in runs[(o.run or len(runs)) - 1]['w']}
        b = {w['first']: w for w in read(o.against)[-1]['w']}
        both = sorted(set(a) & set(b))
        print('(the same frames only if both had the same pad)\n' + HEAD)
        for f in both:
            row(f'{f} A', [a[f]]); row('B', [b[f]])
        if both:
            row('all A', [a[f] for f in both]); row('B', [b[f] for f in both])
        return
    for i, r in enumerate(runs, 1):
        if o.run not in (None, i):
            continue
        ws = r['w']
        print(f"\nrun {i}: {r['head']}\n  {len(ws)} windows, {len(r['pad'])} changes of the pad, "
              f"{r['lost']} lines lost; {len(r['writes'])} writes to the card"
              + (f", longest {ms(max(w[1] for w in r['writes'])).strip()} ms" if r['writes'] else ''))
        if not ws:
            continue
        print(HEAD)
        at = {}
        for w in ws:
            at.setdefault(w['first'] // o.every, []).append(w)
        for k, v in at.items():
            row(f"{v[0]['first']}-{v[-1]['first'] + v[-1]['frames'] - 1}", v)
        row('all', ws)
        late = [w for w in ws if w['first'] >= 480]
        if late:
            row('from 480', late)
        print('slowest windows:')
        for w in sorted(ws, key=lambda w: -w['us'])[:8]:
            row(f"{w['first']}-{w['first'] + w['frames'] - 1}", [w])
        print('slowest frames: ' + '; '.join(
            f"{w['worst_frame']}: {ms(w['worst_us']).strip()} (cpu {ms(w['worst_cpu']).strip()}, ppu "
            f"{ms(w['worst_ppu']).strip()}, waited {ms(w['worst_wait']).strip()})"
            for w in sorted(ws, key=lambda w: -w['worst_us'])[:6]))


if __name__ == '__main__':
    main()
