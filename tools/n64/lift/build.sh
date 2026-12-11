#!/bin/bash
# Build the lifter's host differential test (lift_test) against interp816.
#   build.sh [OUT]   (default: ./lift_test)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$HERE/../../../runner/src
OUT=${1:-$HERE/lift_test}
gcc -O2 -g -Wall -I"$R/snes" -I"$R" -o "$OUT" "$HERE/lift_test.c" "$R/snes/lift816.c" "$R/snes/interp816.c"
