#!/bin/bash
# The compact interpreter (runner/src/snes/compact816.inc, compact816_core.S)
# against interp816, built for MIPS and run in an emulator (Debian and Ubuntu:
# qemu-user-static): run.sh ROM cov.bin [N] [SEED]; the test is cp_test.c.
# MUTATE='s/a/b/': a deliberate error, put by sed into copies of the sources;
# the test must then fail (plants.sh runs a set of them).
# CP_FILL=1: with fills as one entry (C8FILL=1), and made-up loops among the tests.
# CP_RAM=1: with lists for code in RAM (C8RAM=1), and their own test after.
set -eu
H="$(cd "$(dirname "$0")" && pwd)"; S="$H/../../../runner/src/snes"; T="${N64_INST:-/opt/libdragon}/bin/mips64-elf"
O=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/compact.XXXXXX")}; mkdir -p "$O/snes"
{ echo '#define SNESRECOMP_JIT_XFER 1'; echo '#define SNESRECOMP_JIT_INDIRECT 0'
  sed -n '/^enum { JM_NONE/,/^static bool jit_op_xfer/p' "$S/jit816.inc"; } > "$O/snes/jit_decode.gen.inc"
same=1
for f in compact816.inc compact816_core.S compact816_hot.inc compact816_ids.h; do
  sed "${MUTATE:-}" "$S/$f" > "$O/snes/$f"; cmp -s "$S/$f" "$O/snes/$f" || same=0
done
[ -z "${MUTATE:-}" ] || [ $same = 0 ] || { echo "MUTATE changes nothing"; exit 3; }
F="-march=vr4300 -mtune=vr4300 -mabi=o64 -mno-abicalls -G0 -w"
$T-gcc $F -DC8A_LOG -DSNESRECOMP_COMPACT_FILL=${CP_FILL:-0} -c "$O/snes/compact816_core.S" -o "$O/core.o"
$T-gcc $F -std=gnu2x -O1 -g -DSNESRECOMP_COMPACT_RAM=${CP_RAM:-0} -DSNESRECOMP_COMPACT_FILL=${CP_FILL:-0} -I"$O/snes" -I"$S" -I"$S/.." -c "$H/cp_test.c" -o "$O/cp_test.o"
$T-gcc $F -std=gnu2x -O2 -DCLOCK_MONOTONIC=1 -Dclock_gettime\(a,b\)=0 -I"$S" -I"$S/.." -c "$S/interp816.c" -o "$O/interp816.o"
$T-gcc $F -std=gnu2x -O1 -c "$H/mips_crt.c" -o "$O/crt.o"
$T-gcc $F -nostartfiles -Wl,-Ttext=0x410000 -Wl,-e,__start -Wl,-Map="$O/map" "$O/crt.o" "$O/cp_test.o" "$O/interp816.o" "$O/core.o" -Wl,--start-group -lc -lgcc -Wl,--end-group -o "$O/cp_test_mips"
# (the emulator takes 64-bit registers only from a file marked N32: e_flags' bit 5)
python3 -I -c 'import sys; f=open(sys.argv[1],"r+b"); f.seek(39); b=f.read(1)[0]|0x20; f.seek(39); f.write(bytes([b]))' "$O/cp_test_mips"
qemu-mipsn32-static -cpu "${QCPU:-MIPS64R2-generic}" "$O/cp_test_mips" "$@"
