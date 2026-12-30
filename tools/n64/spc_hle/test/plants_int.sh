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
   's/^\tslt   t1, t1, left$/\tli t1, 1/'                           # a port read after its mark
   's/^\tlbu   t1, IO_SEEN(t0)$/\tli t1, 1/'                        # a port the turn has not read
   's/^\taddiu at, at, -1$/\tnop/'                                 # a port read not counted
   's/^\txori  t0, t0, 8$/\tli t0, 1/'                              # ENVX, OUTX taken for the driver'"'"'s own
   's/^\txori  t0, t1, 0x7c$/\tli t0, 1/'                           # ENDX the same
   's/^\tlbu   t0, 0(t0)$/\tli t0, 1/'                              # the front end not started
   's/^\tbne   dp, ram, stslow$/\tnop/'                            # $01F2 taken for $F2
   's/^\tbne   dp, ram, 3f$/\tnop/'                                # $01F3 for $F3
   's/^\tbnez  t2, stslow$/\tnop/'                                 # $F2 while the variables are not plain
   's/^\t sb   a1, 0(t2)$/\t nop/'  # $F2 not told to the host
   's/^\tli    chg, 1$/\tnop/'                                     # a register is a change
   's/s_op = (uint8_t)op; g_spci_io.port_min = INT32_MAX; st(/s_op = (uint8_t)op; st(/'               # ports after a call of the host: a store,
   '/^uint32_t spci_step/,/HLE_LOST/s/g_spci_io.port_min = INT32_MAX;//'   # an instruction in C,
   '/^uint32_t spci_load/,/ld(/s/g_spci_io.port_min = INT32_MAX;//'        # another read
   's/if (!stands) memset/if (0) memset/'                         # the other ports, SPC time having moved
   's/^\txori  v1, v1, 0xff$/\tnop/'                               # SBC in memory adds
   's/^\tsb    t1, %lo(g_spc_hle_regs + R_V)(at)$/\tnop/'          # V not set
   's/^\txori  a2, at, 1$/\tli a2, 0/'                             # DIV: a quotient over 255
   's/^\tmfhi  rY$/\tnop/'                                         # and its remainder
   's/^\t li   a2, 7$/\t nop/'                                     # DBNZ: the clocks of the jump
   's/^\tbeq   t1, wt, gen$/\tnop/'                                # and one to the wait loop
   's/^\tbeq   at, wt, done  .*$/\tnop/'                            # the wait fallen into
   's/^\tbeq   ip, wt, done$/\tnop/'                                # and come to far past the mark
   's/^\tsrl   a3, a3, 5$/\tsrl a3, a3, 6/'                         # whose store a variable is learned from
   's/^\tslti  at, left, -32000 .*$/\tli at, 0/'                     # never far past it
   's/STDR 0xd9, rY, rX, 5/STDR 0xd9, rX, rX, 5/'                  # MOV d+Y,X by X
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
