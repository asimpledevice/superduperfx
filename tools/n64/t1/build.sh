#!/bin/bash
# Build the Tier 1 back end's host test (c_test: t1c's C against lift816_eval
# and interp816). It runs gcc itself on the C it writes.
#   build.sh [OUTDIR]   (default: this directory)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$HERE/../../../runner/src
OUT=${1:-$HERE}
gcc -O2 -g -Wall -I"$R/snes" -I"$R" -I"$HERE" -o "$OUT/c_test" "$HERE/c_test.c" "$HERE/t1c.c" \
  "$R/snes/lift816.c" "$R/snes/interp816.c" -ldl -rdynamic
