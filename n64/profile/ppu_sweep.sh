#!/bin/bash
# ppu_sweep.sh WORKDIR SECS ROM.sfc...
#
# Runs each SNES ROM (a PPU test ROM, usually) in ares with both renderers
# (RENDER=2: the RDP renderer's picture is compared with the software PPU's on
# every frame) and prints one line per ROM: how many lines the RDP drew, how
# many fell back to software and why (N64PPU_WHY_* bits), and how many frames
# differed. A differing frame is a renderer bug. No differing frame says the
# two renderers agree, not that either matches a real SNES.
#
# The ROMs are not part of this repository; see docs/n64/PPU_DESIGN.md.
set -u
W=$1; SECS=$2; shift 2
HERE=$(cd "$(dirname "$0")/.." && pwd)
export N64_INST=${N64_INST:-/opt/libdragon}
mkdir -p "$W"
for R in "$@"; do
  N=$(basename "$R" .sfc)
  cp "$R" "$W/cur.sfc"
  if ! make -C "$HERE" -j8 JIT816=1 SCENE=1 RENDER=2 "EXTRA_CFLAGS=-DN64_RDP_LOG_ALL" ROM="$W/cur.sfc" > "$W/mk.log" 2>&1; then
    echo "$N: build failed (see $W/mk.log)"; continue
  fi
  cp "$HERE/snesrecomp_interp.z64" "$W/cur.z64"
  bash "$HERE/profile/ares_run.sh" "$W/cur.z64" "$W/run_$N" "$SECS" > /dev/null 2>&1
  python3 - "$W/run_$N/isviewer.log" "$N" <<'PY'
import re, sys
rows = []
for l in open(sys.argv[1], errors='replace'):
    m = re.match(r'\[rdp\] frame (\d+): rdp (\d+) sw (\d+) black (\d+) lines, why (\w+), diff (-?\d+) px(?:, composed (\d+))?', l)
    if m:
        rows.append((int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5), 16),
                     int(m.group(6)), int(m.group(7) or 0)))
pic = [r for r in rows if r[2] < 224]
if not pic:
    print('%-40s frames %4d  NO PICTURE' % (sys.argv[2], len(rows))); sys.exit()
n = len(pic); why = 0
for r in pic: why |= r[3]
bad = [r for r in pic if r[4] > 0]
print('%-40s frames %4d  rdp %5.1f sw %5.1f composed %5.1f why %4x  differ %4d frames, max %6d px' % (
    sys.argv[2], n, sum(r[0] for r in pic) / n, sum(r[1] for r in pic) / n, sum(r[5] for r in pic) / n,
    why, len(bad), max([r[4] for r in bad], default=0)))
PY
done
