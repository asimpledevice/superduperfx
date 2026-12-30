#!/bin/bash
# Run an N64 ROM headless in ares (built by the environment setup script)
# under Xvfb. Captures libdragon debugf output (IS-Viewer, mirrored to stderr
# by a local ares patch) and screenshots of the virtual screen.
#
#   n64/profile/ares_run.sh ROM OUTDIR "10 30 60"   # screenshot times in seconds
#
# Env: ARES (binary path), XDISP (X display number, default 77),
# ARES_ARGS (extra ares arguments, e.g. "--setting General/ForceInterpreter=true").
# The run ends after the last screenshot time.
#
# Timing: the console-calibrated CPU clock (ares-console-timing.patch,
# docs/n64/ARES_TIMING.md) is on by default. ARES_STOCK_TIMING=1 gives ares's
# own clock, which overstates CPU time by 7 to 11 per cent. With the console's
# clock the instruction cache is looked at wherever a block is entered (since
# 2026-12-30; ARES_TIMING.md, "Misses ares does not count"): ARES_ICACHE_ENTRY=0
# gives the figures from before.
set -u
ROM="$1"; OUT="$2"; TIMES="$3"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ARES="${ARES:-$HERE/../../../ares/build/rundir/bin/ares}"
[ -x "$ARES" ] || { echo "ares not found at $ARES (set ARES=...)" >&2; exit 1; }
mkdir -p "$OUT"
if [ "${ARES_STOCK_TIMING:-0}" = 1 ]; then
  unset ARES_CONSOLE_TIMING; echo "timing: stock ares" | tee "$OUT/timing.txt" >&2
elif grep -q ARES_CONSOLE_TIMING "$ARES"; then
  export ARES_CONSOLE_TIMING=1
  if ! grep -q ARES_ICACHE_ENTRY "$ARES"; then
    echo "WARNING: this ares has an ares-console-timing.patch from before 2026-12-30; timing: console, without the instruction-cache check at block entries (figures too low)" | tee "$OUT/timing.txt" >&2
  elif [ "${ARES_ICACHE_ENTRY:-1}" = 0 ]; then
    echo "timing: console, without the instruction-cache check at block entries" | tee "$OUT/timing.txt" >&2
  else
    echo "timing: console" > "$OUT/timing.txt"
  fi
else
  echo "WARNING: this ares lacks ares-console-timing.patch; timing: stock ares" | tee "$OUT/timing.txt" >&2
fi
export LD_LIBRARY_PATH=/opt/sdl3/lib SDL_AUDIODRIVER=dummy DISPLAY=":${XDISP:-77}"
Xvfb "$DISPLAY" -screen 0 1024x768x24 >/dev/null 2>&1 &
XPID=$!
for _ in $(seq 1 50); do xdpyinfo >/dev/null 2>&1 && break; sleep 0.1; done
"$ARES" --system "Nintendo 64" --no-file-prompt \
  --setting Audio/Mute=true --setting Audio/Blocking=false \
  --setting Input/Defocus=Allow --setting Nintendo64/ExpansionPak=true ${ARES_ARGS:-} \
  "$ROM" > "$OUT/stdout.log" 2> "$OUT/isviewer.log" &
APID=$!
start=$(date +%s)
for t in $TIMES; do
  while [ $(( $(date +%s) - start )) -lt "$t" ]; do sleep 1; done
  import -window root "$OUT/shot_${t}s.png" 2>/dev/null
done
kill $APID 2>/dev/null; wait $APID 2>/dev/null
kill $XPID 2>/dev/null
echo "logs and screenshots in $OUT"
