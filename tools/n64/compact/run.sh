#!/bin/bash
# The compact interpreter's host test (cp_test.c): run.sh ROM cov.bin [N] [SEED].
# MUTATE='s/a/b/': a deliberate error, put by sed into a copy of the source;
# the test must then fail (plants.sh runs a set of them).
set -eu
H="$(cd "$(dirname "$0")" && pwd)"; S="$H/../../../runner/src/snes"
O=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/compact.XXXXXX")}; mkdir -p "$O"
# the instruction table, from the translator's own source
{ echo '#define SNESRECOMP_JIT_XFER 1'; echo '#define SNESRECOMP_JIT_INDIRECT 0'
  sed -n '/^enum { JM_NONE/,/^static bool jit_op_xfer/p' "$S/jit816.inc"; } > "$O/jit_decode.gen.inc"
sed "${MUTATE:-}" "$S/compact816.inc" > "$O/compact816.inc"
[ -z "${MUTATE:-}" ] || ! cmp -s "$O/compact816.inc" "$S/compact816.inc" || { echo "MUTATE changes nothing"; exit 3; }
${CC:-gcc} -std=gnu2x -Os -g -w -I"$O" -I"$S" -I"$S/.." "$H/cp_test.c" "$S/interp816.c" -o "$O/cp_test"
"$O/cp_test" "$@"
