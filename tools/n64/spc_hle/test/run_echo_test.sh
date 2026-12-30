#!/bin/bash
# The sound driver's interpreter (its C half) beside a late S-DSP (the audio stream's C model, which runs
# its samples as late as it can), with the echo near the driver's variables
# (make_echo_test.py): the port replies, with their times, must be those of
# the SPC700 and an S-DSP run in step.
#   run_echo_test.sh [WORKDIR]   (planted errors must fail: PLANT=44 taken
#   over while a byte is owed, 45 a store left to the S-DSP while the
#   interpreter has the driver, 46 the echo's writes over the variables not noticed, 47 a
#   byte stored and read back in one sample). Then the same with the SPC700
#   alone beside the late S-DSP.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$HERE/../../../.."; S="$ROOT/runner/src/snes"; T="$HERE/.."
W="${1:-$(mktemp -d)}"; mkdir -p "$W"
python3 "$HERE/make_echo_test.py" "$W"
CC="gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $S"
printf '#include <stdint.h>\nvoid apu_echo_cache_drop(const void *p, uint32_t n) {}\nuint8_t apu_echo_read_uncached(const uint8_t *p) { return *p; }\n' > "$W/cache.c"
SRC="$T/harness.c $S/spc.c $S/dsp.c $S/dsp_shadow.c $S/audio_shadow.c $ROOT/runner/src/audio_trace.c"
$CC $SRC -o "$W/echo_ref" &
$CC -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 -DSNESRECOMP_ECHO_IN_PLACE=1 \
    -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_SPC_HLE=1 \
    -DSNESRECOMP_SPC_IO=1 -DSNESRECOMP_FE_DEFER=1 -DSNESRECOMP_SPC_PLAIN=1 -DSNESRECOMP_FE_VAR_PAGES=1 -DSNESRECOMP_SPC_RUN=1 ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} $SRC "$S/dsp_frontend.c" "$S/dsp_yellow_c.c" "$W/cache.c" "$S/spc_int.c" -o "$W/echo_c"
$CC -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 -DSNESRECOMP_ECHO_IN_PLACE=1 \
    -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} $SRC "$S/dsp_frontend.c" "$S/dsp_yellow_c.c" "$W/cache.c" -o "$W/echo_spc" &
wait
bad=0; total=0
for n in 0 1 2 3 4 5 6 7; do
  for h in ref spc c; do
    "$W/echo_$h" "$W/echo.sfc" "$W/echo$n.trace" --log "$W/$h$n.log" 2> "$W/$h$n.err"
    grep '^O ' "$W/$h$n.log" | awk '{ print $2, $4, $5 }' > "$W/$h$n.seq"
  done
  total=$((total + $(wc -l < "$W/ref$n.seq")))
  cmp -s "$W/ref$n.seq" "$W/spc$n.seq" || { echo "start $n: the SPC700 alone differs"; exit 1; }
  cmp -s "$W/ref$n.seq" "$W/c$n.seq" || { bad=$((bad + 1)); [ $bad -gt 1 ] || { echo "DIFFERENT (start $n, first lines):"; diff "$W/ref$n.seq" "$W/c$n.seq" | head -6 || true; }; }
done
[ $bad = 0 ] || { echo "$bad of 8 starts differ"; exit 1; }
passes=$(grep -h "the interpreter:" "$W"/c?.err | awk '{ p += $3 } END { print p }')
back=$(grep -h "the interpreter:" "$W"/c?.err | grep -o '[0-9]* taken back' | awk '{ p += $1 } END { print p }')
[ "$passes" -gt 1000 ] || { echo "the interpreter hardly ran: $passes passes"; exit 1; }
# (Seldom given up: with 45 it is right all the same, for each read asks, but loses the driver at every turn.)
[ "$back" -lt 200 ] || { echo "the driver was lost and taken over $back times: differs"; exit 1; }
echo "same: $total port replies; the interpreter made $passes passes and took the driver over $back times"
