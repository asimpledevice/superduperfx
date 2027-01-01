#!/bin/bash
# The sound driver's interpreter (runner/src/snes/spc_int.c, spc_int_core.S)
# against a second SPC700 (spc700_ref.c), built for MIPS and run in an emulator (Debian and
# Ubuntu: qemu-user-static): int_test.c.   run_int_test.sh [CASES] [SEED]
# MUTATE='s/a/b/': a deliberate error, put by sed into copies of the two
# files; the test must then fail.
set -eu
H="$(cd "$(dirname "$0")" && pwd)"; R="$H/../../../../runner/src"; T="${N64_INST:-/opt/libdragon}/bin/mips64-elf"; C="$H/../../compact"
O=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/spcint.XXXXXX")}; mkdir -p "$O"
same=1
for f in spc_int.c spc_int_core.S; do sed "${MUTATE:-}" "$R/snes/$f" > "$O/$f"; cmp -s "$R/snes/$f" "$O/$f" || same=0; done
[ -z "${MUTATE:-}" ] || [ $same = 0 ] || { echo "MUTATE changes nothing"; exit 3; }
D="-DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1
 -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_FE_DEFER=1 -DSNESRECOMP_SPC_PLAIN=1 -DSNESRECOMP_FE_VAR_PAGES=1"
F="-march=vr4300 -mtune=vr4300 -mabi=o64 -mno-abicalls -G0 -w $D -I$R -I$R/snes"
REF="-Dspc_runOpcode=ref_runOpcode -Dspc_init=ref_init -Dspc_free=ref_free -Dspc_reset=ref_reset -Dspc_saveload=ref_saveload -Dapu_spcWriteRam=ref_spcWriteRam"
$T-gcc $F -c "$O/spc_int_core.S" -o "$O/core.o"
$T-gcc $F -std=gnu2x -O2 -c "$O/spc_int.c" -o "$O/spc_int.o"
$T-gcc $F -std=gnu2x -O1 -g -c "$H/int_test.c" -o "$O/int_test.o"
$T-gcc $F -std=gnu2x -O2 -ffunction-sections $REF -c "$H/spc700_ref.c" -o "$O/spc.o"
$T-gcc $F -std=gnu2x -O1 -c "$C/mips_crt.c" -o "$O/crt.o"
$T-gcc $F -nostartfiles -Wl,--wrap=spci_far -Wl,--gc-sections -Wl,-Ttext=0x410000 -Wl,-e,__start -Wl,-Map="$O/map" "$O/crt.o" "$O/int_test.o" "$O/spc_int.o" "$O/core.o" "$O/spc.o" -Wl,--start-group -lc -lgcc -Wl,--end-group -o "$O/int_test"
python3 -I -c 'import sys; f=open(sys.argv[1],"r+b"); f.seek(39); b=f.read(1)[0]|0x20; f.seek(39); f.write(bytes([b]))' "$O/int_test"
qemu-mipsn32-static -cpu "${QCPU:-MIPS64R2-generic}" "$O/int_test" "$@"
