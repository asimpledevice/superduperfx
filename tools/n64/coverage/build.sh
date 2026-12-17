#!/bin/bash
# Build the host-side coverage explorer against the runner's 65816 and SPC700 cores.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$HERE/../../../runner/src
CF="-O2 -g -Wall -Wno-unused-function -Wno-misleading-indentation -I$R/snes -I$R"
gcc $CF -c -o "$HERE/interp816.o" "$R/snes/interp816.c"
gcc $CF -c -o "$HERE/spc.o" "$R/snes/spc.c"
gcc $CF -w -c -o "$HERE/dsp.o" "$R/snes/dsp.c"
# Z3_LIB=<libz3.a> (third_party/z3, built as its SUPERDUPERFX.md says): the
# concolic frontier solves conditions wider than three bytes with it.
Z3F=; Z3L=
if [ -n "${Z3_LIB:-}" ]; then Z3F="-DCOV_Z3 -I$HERE/../../../third_party/z3/src/api"; Z3L="$Z3_LIB -lstdc++ -lpthread"; fi
gcc $CF $Z3F -o "$HERE/cov" "$HERE/cov.c" "$HERE/interp816.o" "$HERE/spc.o" "$HERE/dsp.o" "$R/snes/lift816.c" \
  "$R/snes/dsp_shadow.c" "$R/snes/audio_shadow.c" "$R/audio_trace.c" -lm $Z3L
gcc -std=gnu11 -O2 -w -I"$R" -I"$R/snes" -o "$HERE/spc_check" "$HERE/spc_check.c" "$R/snes/spc.c" "$R/snes/dsp.c" \
  "$R/snes/dsp_shadow.c" "$R/snes/audio_shadow.c" "$R/audio_trace.c" -lm
