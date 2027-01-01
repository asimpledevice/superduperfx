#!/bin/bash
# survey.sh ROM TRACE WORK : what a recorded run and the ROM show about a
# game's sound program (docs/n64/SPC_DRIVER_SURVEY.md).
# TRACE: the "PW " lines of a -DSNESRECOMP_APU_PORT_TRACE run without host
# uploads. WORK holds sound RAM dumps derived from the ROM: keep it outside
# the repository.
set -e
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/../../.." && pwd); mkdir -p "$3"
gcc -std=gnu11 -O2 -w -I $ROOT/runner/src -I $ROOT/runner/src/snes -DSNESRECOMP_APU_NATIVE=1 $H/survey.c \
  $ROOT/runner/src/snes/spc_int.c $ROOT/runner/src/snes/dsp.c $ROOT/runner/src/snes/dsp_shadow.c \
  $ROOT/runner/src/snes/audio_shadow.c $ROOT/runner/src/audio_trace.c -lm -o "$3/survey"
"$3/survey" "$1" "$2" "$3/s"
python3 $H/survey.py "$1" "$3/s"
