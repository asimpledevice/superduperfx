#!/bin/bash
# Build the lifter's host tests against interp816:
#   lift_test   the lifter and IR evaluator against interp816
#   build.sh [OUTDIR]   (default: this directory)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$HERE/../../../runner/src
OUT=${1:-$HERE}
gcc -O2 -g -Wall -I"$R/snes" -I"$R" -o "$OUT/lift_test" "$HERE/lift_test.c" "$R/snes/lift816.c" "$R/snes/interp816.c"
