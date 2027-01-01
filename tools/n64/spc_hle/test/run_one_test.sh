#!/bin/bash
# The SPC700 an instruction at a time (spc_runOpcode, runner/src/snes/spc_int.c)
# against a second one (spc700_ref.c), on the host: one_test.c, with the
# driver's interpreter in the build and without.   run_one_test.sh [CASES] [SEED]
# MUTATE='s/a/b/': a deliberate error, put by sed into a copy of spc_int.c;
# the test must then fail. PLANTS=1: a set of them, each of which must be caught.
set -eu
H="$(cd "$(dirname "$0")" && pwd)"; R="$H/../../../../runner/src"
if [ -n "${PLANTS:-}" ]; then
  M=('s/HALF((a \& 0xf)/HALF((a \& 0x1f)/' 's/HALF((ya \& 0xfff)/HALF((ya \& 0xff)/' 's/HALF((X \& 0xf) <=/HALF((X \& 0xf) </'
     's/fV = 0; HALF(0);/fV = 0;/' 's/SPC->i = op == 0xa0;/;/' 's/SPC->b << 4/0/' 's/!fZ << 1/fZ << 1/' 's/SPC->h = v \& 8;//'
     's/A > 0x99 || fC/A > 0x9a || fC/' 's/A = (uint8_t)(A - 6)/A = (uint8_t)(A - 5)/' 's/SPC->b = true;//' 's/SPC->stopped = true;//'
     's/pc >= 0xffbeu/pc >= 0xffc0u/' 's/pc >= 0xeeu/pc >= 0xf0u/' 's/(pc \& 0xffu) > 0xfdu/0/' 's/ || APU_PAGE_SYNCS(pc)//'
     's/for (unsigned i = 1; i < n; i++)/for (unsigned i = 1; i < 3; i++)/' 's/if (dummy) (void)one_ld(adr);//' 's/spc->p = g_spci_p != 0;//'
     's/one_st((uint16_t)(0x100 | SP--), v, false)/one_st((uint16_t)(0x100 | SP--), v, true)/' 's/if (spc->stopped) return 1;//')
  missed=0
  for m in "${M[@]}"; do rc=0; PLANTS= MUTATE="$m" bash "$0" "$@" > /dev/null 2>&1 || rc=$?; [ $rc = 1 ] || { echo "NOT caught ($rc): $m"; missed=1; }; done
  [ $missed = 0 ] && echo "all ${#M[@]} planted errors caught"; exit $missed
fi
O=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/spcone.XXXXXX")}; mkdir -p "$O"; trap '[ -n "${OUT:-}" ] || rm -rf "$O"' EXIT
sed "${MUTATE:-}" "$R/snes/spc_int.c" > "$O/spc_int.c"
if [ -n "${MUTATE:-}" ] && cmp -s "$R/snes/spc_int.c" "$O/spc_int.c"; then echo "MUTATE changes nothing"; exit 3; fi
D="-DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_FRONTEND=1 -DSNESRECOMP_ECHO_IN_PLACE=1 -DSNESRECOMP_DSP_RECORDS=1 -DSNESRECOMP_DSP_STREAM=1"
REF="-Dspc_runOpcode=ref_runOpcode -Dspc_init=ref_init -Dspc_free=ref_free -Dspc_reset=ref_reset -Dspc_saveload=ref_saveload -Dapu_spcWriteRam=ref_spcWriteRam"
for hle in "-DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_FE_DEFER=1 -DSNESRECOMP_SPC_PLAIN=1 -DSNESRECOMP_FE_VAR_PAGES=1" ""; do
  CC="gcc -std=gnu11 -O2 -w -ffunction-sections -fdata-sections -I $R -I $R/snes $D $hle"
  $CC $REF -c "$H/spc700_ref.c" -o "$O/ref.o" || exit 2
  $CC "$H/one_test.c" "$O/spc_int.c" "$O/ref.o" -Wl,--gc-sections -o "$O/one_test" || exit 2
  "$O/one_test" "${1:-60000}" "${2:-1}" || exit 1
done
