#!/bin/bash
# The C driver beside a late S-DSP, its stores racing the voices
# (make_edge_test.py): the port replies, with their times, must be those of
# the SPC700 and an S-DSP run in step.
#   run_edge_test.sh [WORKDIR]   (RUN=0: SPCRUN=0. With RUN=1, the default,
#   planted errors must fail: PLANT=52 a pass runs on over a batch's end, 53 a
#   store a voice may see does not wait for the sample edges before it, 54 the
#   byte of sound RAM under $F2 not looked at. INT=1: the driver interpreted (with
#   LEARN=1 its variables learned; with GEN=make_learn_test.py too, planted
#   error 58, one taken as plain without asking, must fail),
#   SPCINT=1, by the C half: the assembly is run_int_test.sh's.)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$HERE/../../../.."; S="$ROOT/runner/src/snes"; T="$HERE/.."
W="${1:-$(mktemp -d)}"; mkdir -p "$W"
PYTHONDONTWRITEBYTECODE=1 python3 "$HERE/${GEN:-make_edge_test.py}" "$W"
CC="gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $S"
$CC -I "$ROOT/tools/n64/t1" "$T/spcir.c" "$T/liftspc.c" "$ROOT/tools/n64/t1/t1opt.c" -o "$W/spcir"
[ -n "${INT:-}" ] || SPCIR_TOOL="$W/spcir" python3 "$T/spc2c.py" --ir=15 "$W/edge.bin" "$W/edge.json" "$W/edge_drv.c" > "$W/lift.txt" 2>&1
[ -n "${LEARN:-}" ] || SPCIR_TOOL="$W/spcir" python3 "$T/spc2c.py" --ir=pages "$W/edge.bin" "$W/edge.json" "$W/edge_vars.c" >> "$W/lift.txt" 2>&1
printf '#include <stdint.h>\nvoid apu_echo_cache_drop(const void *p, uint32_t n) {}\nuint8_t apu_echo_read_uncached(const uint8_t *p) { return *p; }\n' > "$W/cache.c"
SRC="$T/harness.c $S/spc.c $S/dsp.c $S/dsp_shadow.c $S/audio_shadow.c $ROOT/runner/src/audio_trace.c"
$CC $SRC -o "$W/edge_ref" &
$CC -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 -DSNESRECOMP_ECHO_IN_PLACE=1 \
    -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_HLE_DRIVER=spc_edge_test \
    -DSNESRECOMP_SPC_IO=1 -DSNESRECOMP_FE_DEFER=1 -DSNESRECOMP_SPC_PLAIN=1 -DSNESRECOMP_FE_VAR_PAGES=1 -DSNESRECOMP_SPC_RUN=${RUN:-1} \
    -DHARNESS_CATCHUP=40000u ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} ${INT:+-DSNESRECOMP_SPC_INT=1} $SRC "$S/dsp_frontend.c" "$S/dsp_yellow_c.c" "$W/cache.c" $([ -n "${INT:-}" ] && echo "$S/spc_int.c" || echo "$W/edge_drv.c") $([ -n "${LEARN:-}" ] && echo -DSNESRECOMP_SPC_LEARN=1 || echo "$W/edge_vars.c") -o "$W/edge_c"
wait
bad=0; total=0; ends=0
for n in 0 1 2 3 4 5 6 7; do
  for h in ref c; do
    "$W/edge_$h" "$W/edge.sfc" "$W/edge$n.trace" --log "$W/$h$n.log" 2> "$W/$h$n.err"
    grep '^O ' "$W/$h$n.log" | awk '{ print $2, $4, $5 }' > "$W/$h$n.seq"
  done
  total=$((total + $(wc -l < "$W/ref$n.seq")))
  cmp -s "$W/ref$n.seq" "$W/c$n.seq" || { bad=$((bad + 1)); [ $bad -gt 1 ] || { echo "DIFFERENT (start $n, first lines):"; diff "$W/ref$n.seq" "$W/c$n.seq" | head -6 || true; }; }
done
[ $bad = 0 ] || { echo "$bad of 8 starts differ"; exit 1; }
passes=$(grep -h "driver as C" "$W"/c?.err | awk '{ p += $5 } END { print p }')
[ "$passes" -gt 1000 ] || { echo "the C hardly ran: $passes passes"; exit 1; }
[ "$(awk '{ print $3 }' "$W"/ref?.seq | sort -u | wc -l)" -ge 3 ] || { echo "the race is always won by the same side"; exit 1; }
echo "same: $total port replies; the C made $passes passes"
