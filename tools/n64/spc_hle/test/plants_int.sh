#!/bin/bash
# Deliberate errors in the sound driver's interpreter, one at a time: the
# test (run_int_test.sh) must catch each.
H="$(cd "$(dirname "$0")" && pwd)"; W=$(mktemp -d "${TMPDIR:-/tmp}/spcplants.XXXXXX")
M=('s/^\tMOVR 0x7d, rA, rX/\tMOVR 0x7d, rA, rY/'                 # a wrong register
   's/xori  cy, cy, 1$/nop/'                                      # CMP's carry
   's/^\tblez  left, stslow/\tbltz  left, stslow/'                # a store exactly at the mark
   's/^\tbnez  at, stslow/\tnop/'                                 # variables not plain memory now
   's/sltiu at, a0, 0xf0$/sltiu at, a0, 0xf1/'                    # $F0 taken for memory
   's/sltiu at, a0, 0xef/sltiu at, a0, 0xf0/'                     # a word that ends in $F0
   's/^\tbnez  v1, ldslow$/\tnop/'                                   # a page the echo is near
   's/^\tblez  left, gen/\tnop/'                                  # a push at the end of a catch-up
   's/STDR 0xdb, rX, rY, 5/STDR 0xdb, rX, rY, 4/'                 # a cycle count
   's/addiu left, left, -2$/addiu left, left, -1/'                # a branch taken
   's/sltu  at, zero, at$/nop/'                                   # Z of a word
   's/^\tor    chg, chg, t1/\tnop/'                               # whether anything changed
   's/^\tmove  a2, v1$/\tli a2, 1/'                             # a register read that is not made
   's/^\tlw    v1, F_V1(sp)$/\tnop/'                             # what a register read must keep
   's/case 0x9e: hle_div/case 0x9e: hle_mul/'                     # (the C)
   's/if (HLE_IO(adr)) { if (dummy) IORD(adr);/if (HLE_IO(adr)) {/')
n=${#M[@]}; missed=0
for ((i = 0; i < n; i++)); do
  ( OUT="$W/$i" MUTATE="${M[$i]}" timeout 20 bash "$H/run_int_test.sh" "${1:-20000}" 3 > "$W/$i.txt" 2>&1; echo $? > "$W/$i.rc" ) &
  (( (i + 1) % 4 )) || wait
done; wait
for ((i = 0; i < n; i++)); do
  r=$(cat "$W/$i.rc"); if [ "$r" = 0 ] || [ "$r" = 3 ]; then echo "NOT caught: ${M[$i]} ($(tail -1 "$W/$i.txt"))"; missed=1; fi
done
rm -rf "$W"; [ $missed = 0 ] && echo "all $n planted errors caught"; exit $missed
