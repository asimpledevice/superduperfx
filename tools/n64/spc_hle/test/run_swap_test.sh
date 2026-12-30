#!/bin/bash
# The interpreter (SPCINT=1; its C half: the assembly is run_int_test.sh's)
# with drivers no build knows, loaded one over the other (make_swap_test.py):
# the port replies, with their times, must be the SPC700's, and the
# interpreter must have had each driver.
#   run_swap_test.sh [WORKDIR]   (planted errors must fail: PLANT=55 the wait
#   is not looked at again, 56 a loop that is not the main loop's is kept,
#   57 a loop with no end is not stopped at the catch-up's end)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$HERE/../../../.."; S="$ROOT/runner/src/snes"; T="$HERE/.."
W="${1:-$(mktemp -d)}"; mkdir -p "$W"
PYTHONDONTWRITEBYTECODE=1 python3 "$HERE/make_swap_test.py" "$W"
CC="gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $S"
printf '#include <stdint.h>\nvoid apu_echo_cache_drop(const void *p, uint32_t n) {}\nuint8_t apu_echo_read_uncached(const uint8_t *p) { return *p; }\n' > "$W/cache.c"
printf '#include <stdint.h>\nconst uint8_t g_spc_var_pages[32] = { 0 };\nconst uint16_t g_spc_vars[1] = { 0 };\nconst uint32_t g_spc_vars_n = 0;\n' > "$W/vars.c"
SRC="$T/harness.c $S/spc.c $S/dsp.c $S/dsp_shadow.c $S/audio_shadow.c $ROOT/runner/src/audio_trace.c"
$CC $SRC -o "$W/swap_ref" &
$CC -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 -DSNESRECOMP_ECHO_IN_PLACE=1 \
    -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_INT=1 \
    -DSNESRECOMP_SPC_IO=1 -DSNESRECOMP_FE_DEFER=1 -DSNESRECOMP_SPC_PLAIN=1 -DSNESRECOMP_FE_VAR_PAGES=1 -DSNESRECOMP_SPC_RUN=1 -DSNESRECOMP_SPC_LEARN=${LEARN:-1} \
    -DHARNESS_CATCHUP=40000u ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} $SRC "$S/dsp_frontend.c" "$S/dsp_yellow_c.c" "$S/spc_int.c" "$W/cache.c" $([ "${LEARN:-1}" = 1 ] || echo "$W/vars.c") -o "$W/swap_c"
wait
bad=0; total=0
for n in 0 1 2 3 4 5 6 7; do
  "$W/swap_ref" "$W/swap.sfc" "$W/swap$n.trace" --log "$W/ref$n.log" 2> "$W/ref$n.err"
  timeout ${SWAP_LIMIT:-60} "$W/swap_c" "$W/swap.sfc" "$W/swap$n.trace" --log "$W/c$n.log" 2> "$W/c$n.err" || { echo "start $n: did not come to its end"; exit 1; }
  for h in ref c; do grep '^O ' "$W/$h$n.log" | awk '{ print $2, $4, $5 }' > "$W/$h$n.seq"; done
  total=$((total + $(wc -l < "$W/ref$n.seq")))
  cmp -s "$W/ref$n.seq" "$W/c$n.seq" || { bad=$((bad + 1)); [ $bad -gt 1 ] || { echo "DIFFERENT (start $n, first lines):"; diff "$W/ref$n.seq" "$W/c$n.seq" | head -6 || true; }; }
  # (Taken over at least five times: A's start-up loop, A, B, C and D.)
  back=$(awk '/driver as C/ { for (i = 1; i < NF; i++) if ($(i + 1) == "taken") print $i }' "$W/c$n.err")
  passes=$(awk '/driver as C/ { print $5 }' "$W/c$n.err")
  [ "$back" -ge 5 ] && [ "$passes" -gt 2000 ] || { echo "start $n: the interpreter had the drivers $back times, $passes passes"; bad=$((bad + 1)); }
done
[ $bad = 0 ] || { echo "$bad differ"; exit 1; }
echo "same: $total port replies; the last run: $back taken over, $passes passes"
