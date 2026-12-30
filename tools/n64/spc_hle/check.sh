#!/bin/bash
# The sound driver's interpreter (its C half) against the SPC700, on the host:
# both are given the same recorded port writes, and every port reply must come
# out the same, at the same SPC cycle.
#   check.sh ROM TRACE WORKDIR      (PLANT=n: a planted error)
# TRACE: the PW lines of an N64 build of ROM made with
# EXTRA_CFLAGS=-DSNESRECOMP_APU_PORT_TRACE, run in ares:
#   grep -a '^PW ' isviewer.log > TRACE
# (made from the game: not for the repository).
set -e
[ $# = 3 ] || { sed -n 5p "$0"; exit 1; }
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$HERE/../../.."; S="$ROOT/runner/src/snes"
ROM="$1"; TRACE="$2"; W="$3"; mkdir -p "$W"
SRC="$HERE/harness.c $S/spc.c $S/dsp.c $S/dsp_shadow.c $S/audio_shadow.c $ROOT/runner/src/audio_trace.c"
CC="gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $S"
$CC $SRC -o "$W/harness_ref"
printf '#include <stdint.h>\nvoid apu_echo_cache_drop(const void *p, uint32_t n) {}\nuint8_t apu_echo_read_uncached(const uint8_t *p) { return *p; }\n' > "$W/cache.c"
$CC -DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 -DSNESRECOMP_ECHO_IN_PLACE=1 \
    -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_IO=1 \
    -DSNESRECOMP_FE_DEFER=1 -DSNESRECOMP_SPC_PLAIN=1 -DSNESRECOMP_FE_VAR_PAGES=1 -DSNESRECOMP_SPC_RUN=1 \
    ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} $SRC "$S/dsp_frontend.c" "$S/dsp_yellow_c.c" "$S/spc_int.c" "$W/cache.c" -o "$W/harness_i"
"$W/harness_ref" "$ROM" "$TRACE" --log "$W/ref.log"
"$W/harness_i" "$ROM" "$TRACE" --log "$W/i.log" 2> "$W/i.err"; cat "$W/i.err" >&2
seq_of() { grep '^O ' "$1" | awk '{ print $2, $4, $5 }'; }   # (without the pc, which is the SPC700's)
seq_of "$W/ref.log" > "$W/ref.seq"
seq_of "$W/i.log" > "$W/i.seq"
if cmp -s "$W/ref.seq" "$W/i.seq"; then echo "same: $(wc -l < "$W/ref.seq") port replies"
else echo "DIFFERENT (first lines):"; diff "$W/ref.seq" "$W/i.seq" | head -8; exit 1; fi
