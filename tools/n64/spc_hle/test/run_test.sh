#!/bin/bash
# The C driver's hand-over to the SPC700 and back, on the host, with a
# made-up driver (make_test.py): the S-DSP writes and port replies of the
# driver run as C (with the SPC700 taking over where the C cannot go on)
# must be those of the SPC700 running it alone, in order.
#   run_test.sh [WORKDIR]      (a planted error must fail: PLANT=18 run_test.sh)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$HERE/../../../.."
W="${1:-$(mktemp -d)}"; mkdir -p "$W"
python3 "$HERE/make_test.py" "$W"
python3 "$HERE/../spc2c.py" "$W/test.sfc" "$W/test.json" "$W/test_drv.c"
SRC="$HERE/../harness.c $ROOT/runner/src/snes/spc.c $ROOT/runner/src/snes/dsp.c $ROOT/runner/src/snes/dsp_shadow.c $ROOT/runner/src/snes/audio_shadow.c $ROOT/runner/src/audio_trace.c"
CC="gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $ROOT/runner/src/snes"
$CC $SRC -o "$W/harness_ref"
$CC -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_HLE_DRIVER=spc_hle_test ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} \
    $SRC "$W/test_drv.c" -o "$W/harness_c"
"$W/harness_ref" "$W/test.sfc" "$W/test.trace" --log "$W/ref.log"
"$W/harness_c" "$W/test.sfc" "$W/test.trace" --log "$W/c.log"
# (In order, not at the same time: without the cycle, and without the count of
# samples at the end of a D line, which is a time too.)
seq_of() { grep '^[DO] ' "$1" | awk '$1 == "D" { print $1, $3, $4; next } { $2 = $3 = ""; print }'; }
seq_of "$W/ref.log" > "$W/ref.seq"
seq_of "$W/c.log" > "$W/c.seq"
if cmp -s "$W/ref.seq" "$W/c.seq"; then echo "same: $(wc -l < "$W/ref.seq") S-DSP writes and port replies"
else echo "DIFFERENT (first lines):"; diff "$W/ref.seq" "$W/c.seq" | head -8; exit 1; fi
