#!/bin/bash
# The loop that runs both CPUs during a sound upload (runner/src/snes/apu_pair.inc, apu_spc.inc)
# against the plain way, on the host: run.sh [N] [SEED]; the test is pair_test.c.
# MUTATE='s/a/b/': a deliberate error, put by sed into copies of them; the test
# must then fail (plants.sh runs a set of them).
set -eu
H="$(cd "$(dirname "$0")" && pwd)"; R="$H/../../../runner/src"; S="$R/snes"
O=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/pair.XXXXXX")}; mkdir -p "$O/snes"
cp "$S/apu.c" "$O/snes/"; for f in apu_pair apu_spc apu_native; do sed "${MUTATE:-}" "$S/$f.inc" > "$O/snes/$f.inc"; done
sed -i 's|"\.\./|"|' "$O/snes/apu.c"
if [ -n "${MUTATE:-}" ] && cat "$S"/apu_{pair,spc,native}.inc | cmp -s - <(cat "$O"/snes/apu_{pair,spc,native}.inc); then echo "MUTATE changes nothing"; exit 3; fi
gcc -std=gnu11 -O2 -w -I "$O" -I "$O/snes" -I "$R" -I "$S" -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 \
  -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_FE_DEFER=1 \
  -DSNESRECOMP_SPC_PLAIN=1 -DSNESRECOMP_FE_VAR_PAGES=1 "$H/pair_test.c" "$S/dsp.c" "$S/dsp_shadow.c" "$S/audio_shadow.c" \
  "$R/audio_trace.c" "$S/dsp_frontend.c" "$S/dsp_yellow_c.c" "$S/spc_int.c" "$S/interp816.c" ${CF:-} -o "$O/pair_test"
exec "$O/pair_test" "$@"
