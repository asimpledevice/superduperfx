#!/bin/bash
# Host check of the Terrific Audio Driver as C against the SPC700: both are
# given the same recorded port traffic, and every S-DSP write and port reply
# must come out the same, at the same SPC cycle.
#   check.sh WORKDIR TRACE      (WORKDIR from build_rom.sh; PLANT=19 must fail)
# TRACE: the PW lines of an N64 build of WORKDIR/tad.sfc made with
# EXTRA_CFLAGS=-DSNESRECOMP_APU_PORT_TRACE (and -DN64_INPUT_LIST=... for
# input; see README.md), run in ares:  grep -a '^PW ' isviewer.log > TRACE
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$HERE/../../../.."
W="$(cd "$1" && pwd)"; TRACE="$2"
python3 "$HERE/../spc2c.py" "$W/tad.sfc" "$W/tad.json" "$W/tad_drv.c"
SRC="$HERE/../harness.c $ROOT/runner/src/snes/spc.c $ROOT/runner/src/snes/dsp.c $ROOT/runner/src/snes/dsp_shadow.c $ROOT/runner/src/snes/audio_shadow.c $ROOT/runner/src/audio_trace.c"
CC="gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $ROOT/runner/src/snes -DSNESRECOMP_APU_NATIVE=1"
$CC $SRC -lm -o "$W/harness_spc"
$CC -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_HLE_DRIVER=spc_hle_tad ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} $SRC "$W/tad_drv.c" -lm -o "$W/harness_c"
"$W/harness_spc" "$W/tad.sfc" "$TRACE" --log "$W/spc.log"
"$W/harness_c" "$W/tad.sfc" "$TRACE" --log "$W/c.log"
grep '^[DO] ' "$W/spc.log" > "$W/spc.ev"; grep '^[DO] ' "$W/c.log" | sed 's/^\(O [0-9a-f]* \)[0-9a-f]* /\1/' > "$W/c.ev.tmp"
sed 's/^\(O [0-9a-f]* \)[0-9a-f]* /\1/' "$W/spc.ev" > "$W/spc.ev.tmp"     # (the pc of a port reply is not the C's to give)
if cmp -s "$W/spc.ev.tmp" "$W/c.ev.tmp"; then echo "same: $(wc -l < "$W/spc.ev.tmp") S-DSP writes and port replies, each at the same SPC cycle"
else echo "DIFFERENT (first lines):"; diff "$W/spc.ev.tmp" "$W/c.ev.tmp" | head -8; exit 1; fi
