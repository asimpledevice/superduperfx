#!/bin/bash
# Build the lifter's host tests against interp816:
#   lift_test   the lifter and IR evaluator against interp816
#   lower_test* the JIT's lowering (jit816_lift.inc) on a small MIPS
#               interpreter against the evaluator, in its configurations:
#               lower_test (homes in registers or FPU slots), lower_test_c
#               (the carry in s4), lower_test_nz (N/Z in a3), and
#               lower_test_p31, _p32 to _p37 (planted errors, which must fail)
#   build.sh [OUTDIR]   (default: this directory)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$HERE/../../../runner/src
OUT=${1:-$HERE}
gcc -O2 -g -Wall -I"$R/snes" -I"$R" -o "$OUT/lift_test" "$HERE/lift_test.c" "$R/snes/lift816.c" "$R/snes/interp816.c"
L="$HERE/lower_test.c $R/snes/lift816.c $R/snes/interp816.c"
F="-O2 -g -Wall -DLIFT816_SMALL -I$R/snes -I$R"
gcc $F -o "$OUT/lower_test" $L
gcc $F -DSNESRECOMP_JIT_C_REG=1 -o "$OUT/lower_test_c" $L
gcc $F -DSNESRECOMP_JIT_NZ_REG=1 -o "$OUT/lower_test_nz" $L
gcc $F -DSNESRECOMP_PLANT=31 -o "$OUT/lower_test_p31" $L
gcc $F -DSNESRECOMP_PLANT=32 -o "$OUT/lower_test_p32" $L
gcc $F -DSNESRECOMP_PLANT=33 -o "$OUT/lower_test_p33" $L
gcc $F -DSNESRECOMP_PLANT=34 -o "$OUT/lower_test_p34" $L
gcc $F -DSNESRECOMP_PLANT=35 -o "$OUT/lower_test_p35" $L
gcc $F -DSNESRECOMP_PLANT=36 -o "$OUT/lower_test_p36" $L
gcc $F -DSNESRECOMP_PLANT=37 -o "$OUT/lower_test_p37" $L
