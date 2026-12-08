# Loop timing on the RSP (see main.c). DMEM word 0: turns; word 1: which loop.
#include <rsp.inc>

    .set noreorder
    .set at

    .data
PARAMS:  .long 0, 0
         .align 4
SCRATCH: .fill 128, 1, 3

    .text
    .globl _start
_start:
    lw t0, 0(zero)
    lw t1, 4(zero)
    li s0, %lo(SCRATCH)
    lqv $v10, 0x00, s0
    lqv $v11, 0x10, s0
    li t2, 5
    li t3, 7
    .irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12
    beqz t1, L\n
    addiu t1, t1, -1
    .endr
    break
    nop

.macro tail lab
    addiu t0, t0, -1
    bnez t0, \lab
    nop
    break
    nop
.endm

L0: tail L0
L1: addu t4, t2, t3      # 8 adds, no result used
    addu t5, t2, t3
    addu t6, t2, t3
    addu t7, t2, t3
    addu t4, t2, t3
    addu t5, t2, t3
    addu t6, t2, t3
    addu t7, t2, t3
    tail L1
L2: addu t4, t4, t3      # 8 adds, each using the one before
    addu t4, t4, t3
    addu t4, t4, t3
    addu t4, t4, t3
    addu t4, t4, t3
    addu t4, t4, t3
    addu t4, t4, t3
    addu t4, t4, t3
    tail L2
L3: vadd $v01, $v10, $v11   # 8 vector adds, no result used
    vadd $v02, $v10, $v11
    vadd $v03, $v10, $v11
    vadd $v04, $v10, $v11
    vadd $v05, $v10, $v11
    vadd $v06, $v10, $v11
    vadd $v07, $v10, $v11
    vadd $v08, $v10, $v11
    tail L3
L4: vadd $v01, $v01, $v11   # 8 vector adds, each using the one before
    vadd $v01, $v01, $v11
    vadd $v01, $v01, $v11
    vadd $v01, $v01, $v11
    vadd $v01, $v01, $v11
    vadd $v01, $v01, $v11
    vadd $v01, $v01, $v11
    vadd $v01, $v01, $v11
    tail L4
L5: vmulf $v01, $v10, $v11
    vmacf $v02, $v10, $v11
    vmulf $v03, $v10, $v11
    vmacf $v04, $v10, $v11
    vmulf $v05, $v10, $v11
    vmacf $v06, $v10, $v11
    vmulf $v07, $v10, $v11
    vmacf $v08, $v10, $v11
    tail L5
L6: lw t4, 0(s0)
    lw t4, 4(s0)
    lw t4, 8(s0)
    lw t4, 12(s0)
    lw t4, 16(s0)
    lw t4, 20(s0)
    lw t4, 24(s0)
    lw t4, 28(s0)
    tail L6
L7: lw t4, 0(s0)            # 4 x (load, use it)
    addu t5, t5, t4
    lw t4, 4(s0)
    addu t5, t5, t4
    lw t4, 8(s0)
    addu t5, t5, t4
    lw t4, 12(s0)
    addu t5, t5, t4
    tail L7
L8: lqv $v01, 0x00, s0
    lqv $v02, 0x10, s0
    lqv $v03, 0x20, s0
    lqv $v04, 0x30, s0
    lqv $v05, 0x00, s0
    lqv $v06, 0x10, s0
    lqv $v07, 0x20, s0
    lqv $v08, 0x30, s0
    tail L8
L9: sqv $v10, 0x40, s0
    sqv $v11, 0x50, s0
    sqv $v10, 0x60, s0
    sqv $v11, 0x70, s0
    sqv $v10, 0x40, s0
    sqv $v11, 0x50, s0
    sqv $v10, 0x60, s0
    sqv $v11, 0x70, s0
    tail L9
L10: lqv $v01, 0x00, s0     # 4 x (vector load, use it)
    vadd $v02, $v01, $v11
    lqv $v01, 0x10, s0
    vadd $v02, $v01, $v11
    lqv $v01, 0x20, s0
    vadd $v02, $v01, $v11
    lqv $v01, 0x30, s0
    vadd $v02, $v01, $v11
    tail L10
L11: b 1f                   # 4 taken branches
    nop
1:  b 1f
    nop
1:  b 1f
    nop
1:  b 1f
    nop
1:  tail L11
L12: vadd $v01, $v10, $v11  # 4 x (vector add, scalar add): one of each a cycle?
    addu t4, t2, t3
    vadd $v02, $v10, $v11
    addu t5, t2, t3
    vadd $v03, $v10, $v11
    addu t6, t2, t3
    vadd $v04, $v10, $v11
    addu t7, t2, t3
    tail L12
