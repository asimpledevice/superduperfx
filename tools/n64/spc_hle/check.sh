#!/bin/bash
# check.sh ROM JSON DRIVERNAME TRACE WORK
# The driver as C against the SPC700 on a recorded port trace (host).
# TRACE: the "PW " lines of a run built with -DSNESRECOMP_APU_PORT_TRACE.
# WORK holds generated C and logs derived from the ROM: keep it outside the
# repository. PLANT=n builds the C side with a planted error; it must differ.
# IMAGE=file: the C is made from that sound RAM image (auto.py), not the ROM.
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd); ROM=$1; JSON=$2; NAME=$3; TRACE=$4; W=$5; mkdir -p $W
python3 $H/spc2c.py ${IMAGE:-$ROM} $JSON $W/drv.c
SRC="$H/harness.c $ROOT/runner/src/snes/spc.c $ROOT/runner/src/snes/dsp.c $ROOT/runner/src/snes/dsp_shadow.c $ROOT/runner/src/snes/audio_shadow.c $ROOT/runner/src/audio_trace.c"
CC="gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $ROOT/runner/src/snes -DSNESRECOMP_APU_NATIVE=1"
$CC $SRC -lm -o $W/harness_spc
$CC -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_HLE_DRIVER=$NAME ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} $SRC $W/drv.c -lm -o $W/harness_c
$W/harness_spc $ROM $TRACE --log $W/spc.log | tail -1
$W/harness_c $ROM $TRACE --log $W/c.log | tail -2
for f in spc c; do grep '^[DO] ' $W/$f.log | sed 's/^\(O [0-9a-f]* \)[0-9a-f]* /\1/' > $W/$f.ev; done
if cmp -s $W/spc.ev $W/c.ev; then echo "same: $(wc -l < $W/spc.ev) S-DSP writes and port replies, each at the same SPC cycle"
else echo "DIFFERENT: $(wc -l < $W/spc.ev) vs $(wc -l < $W/c.ev) events; first differences:"; diff $W/spc.ev $W/c.ev | head -12; fi
