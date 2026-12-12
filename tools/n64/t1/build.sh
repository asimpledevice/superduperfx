#!/bin/bash
# Build the Tier 1 back end's host tests: c_test (t1c's C against lift816_eval
# and interp816) and p_test (a whole program against interp816), which run
# gcc themselves on the C they write; and t1gen, which writes a game's Tier 1
# for the N64 build.
#   build.sh [OUTDIR]   (default: this directory)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$HERE/../../../runner/src
OUT=${1:-$HERE}
gcc -O2 -g -Wall -I"$R/snes" -I"$R" -I"$HERE" -o "$OUT/c_test" "$HERE/c_test.c" "$HERE/t1c.c" "$HERE/t1opt.c" \
  "$R/snes/lift816.c" "$R/snes/interp816.c" -ldl -rdynamic
gcc -O2 -g -Wall -I"$R/snes" -I"$R" -I"$HERE" -o "$OUT/p_test" "$HERE/p_test.c" "$HERE/t1prog.c" "$HERE/t1c.c" "$HERE/t1opt.c" \
  "$R/snes/lift816.c" "$R/snes/interp816.c" -ldl -rdynamic
gcc -O2 -g -Wall -I"$R/snes" -I"$R" -I"$HERE" -o "$OUT/t1gen" "$HERE/t1gen.c" "$HERE/t1prog.c" "$HERE/t1c.c" "$HERE/t1opt.c" \
  "$R/snes/lift816.c" "$R/snes/interp816.c"
gcc -O2 -g -Wall -I"$R/snes" -I"$R" -I"$HERE" -o "$OUT/o_test" "$HERE/o_test.c" "$HERE/t1opt.c" "$R/snes/lift816.c" "$R/snes/interp816.c"
gcc -O2 -Wall -o "$OUT/cache_sim" "$HERE/cache_sim.c"
