#!/bin/bash
# Build the host-side coverage explorer against the runner's 65816 and SPC700 cores.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$HERE/../../../runner/src
CF="-O2 -g -Wall -Wno-unused-function -Wno-misleading-indentation -I$R/snes -I$R"
gcc $CF -c -o "$HERE/interp816.o" "$R/snes/interp816.c"
gcc $CF -c -o "$HERE/spc.o" "$R/snes/spc.c"
gcc $CF -o "$HERE/cov" "$HERE/cov.c" "$HERE/interp816.o" "$HERE/spc.o" -lm
