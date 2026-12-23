#!/bin/bash
# check.sh ROM JSON DRIVERNAME TRACE WORK
# The driver as C against the SPC700 on a recorded port trace (host).
# TRACE: the "PW " lines of a run built with -DSNESRECOMP_APU_PORT_TRACE.
# WORK holds generated C and logs derived from the ROM: keep it outside the
# repository. PLANT=n builds the C side with a planted error; it must differ.
# SPCIO=1: as the build option of that name.
# IMAGE=file: the C is made from that sound RAM image (auto.py), not the ROM.
# IR=opt: the C is written by spcir through Tier 1's IR with those passes
# (0: none, 15: all; IR=opt,SPC_COV.bin gives the layout pass the explorer's
# record; SPCIR_PLANT=n: with a planted error in it).
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd); ROM=$1; JSON=$2; NAME=$3; TRACE=$4; W=$5; mkdir -p $W
if [ -n "${IR:-}" ]; then
  gcc -O2 -w -I $ROOT/runner/src/snes -I $ROOT/tools/n64/t1 -o $W/spcir $H/spcir.c $H/liftspc.c $ROOT/tools/n64/t1/t1opt.c
  SPCIR_TOOL=$W/spcir python3 $H/spc2c.py --ir=$IR ${IMAGE:-$ROM} $JSON $W/drv.c
else python3 $H/spc2c.py ${IMAGE:-$ROM} $JSON $W/drv.c; fi
SRC="$H/harness.c $ROOT/runner/src/snes/spc.c $ROOT/runner/src/snes/dsp.c $ROOT/runner/src/snes/dsp_shadow.c $ROOT/runner/src/snes/audio_shadow.c $ROOT/runner/src/audio_trace.c"
CC="gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $ROOT/runner/src/snes -DSNESRECOMP_APU_NATIVE=1"
$CC $SRC -lm -o $W/harness_spc
$CC -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_HLE_DRIVER=$NAME -DSNESRECOMP_SPC_IO=${SPCIO:-0} ${PLANT:+-DSNESRECOMP_PLANT=$PLANT} $SRC $W/drv.c -lm -o $W/harness_c
$W/harness_spc $ROM $TRACE --log $W/spc.log | tail -1
$W/harness_c $ROM $TRACE --log $W/c.log | tail -2
# (E: a read of ENVX, OUTX or ENDX. The one a write makes of its register
# first gives nothing back, and SPCIO=1 leaves it out: not an event.)
events() { grep '^[DOE] ' $1 | sed 's/^\(O [0-9a-f]* \)[0-9a-f]* /\1/' |
  awk '$1=="E"{if(h!="")print h; h=$0; c=$2; r=$3; next} {if(h!=""&&!($1=="D"&&$2==c&&$3==r))print h; h=""; print} END{if(h!="")print h}'; }
for f in spc c; do events $W/$f.log > $W/$f.ev; done
if cmp -s $W/spc.ev $W/c.ev; then echo "same: $(wc -l < $W/spc.ev) S-DSP writes and status reads and port replies, each at the same SPC cycle and sample"
else echo "DIFFERENT: $(wc -l < $W/spc.ev) vs $(wc -l < $W/c.ev) events; first differences:"; diff $W/spc.ev $W/c.ev | head -12; fi
