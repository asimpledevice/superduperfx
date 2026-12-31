# The finished sound at the output's rate: linear interpolation of the S-DSP's
# samples, exactly as n64_rsm_ref (rsm_rsp.c) and rtl_render_native
# (runner/src/common_rtl.c) do it on the CPU:
#   out = (s0 * (65536 - f) + s1 * f) >> 16,  f the position's fraction, 16 bits.
# The position runs on with 32 bits of fraction.
#
# RsmCmd_Run: one buffer of the output; word 0 the address of its parameters
# (rsm_layout.h). Two words: it goes through Red's command ring, as the S-DSP's
# batches do, so that it need not wait for the picture's commands.
# 640 frames take some 0.16 ms.

#include <rsp_queue.inc>
#include "rsm_layout.h"

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand RsmCmd_Run, 8
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
    .align 3
SAVED_UNUSED: .ds.b 8               # rspq needs a non-empty saved state
RSPQ_EndSavedState

    .bss
    .align 4
IN:     .ds.b 8 * RSM_SPAN
    .align 4
OUT:    .ds.b 4 * RSM_CHUNK
DONE:   .ds.b 8
PRM:    .ds.b RSM_P_SIZE

    .text

# s3 return address   s1 place in the ring   s2 fraction   s5 the ratio's
# s7 its whole part * 8   s6 output   fp frames left   v1 ring
# DMA helpers clobber t0, t2, at, s0, s4.

# Frame \j of four: its two samples and its fraction into lanes 2j, 2j + 1;
# on to the next position.
.macro frame a, b, f
    llv \a, 0, t4
    llv \b, 8, t4
    srl t7, s2, 16
    mtc2 t7, \f
    addu s2, s2, s5
    sltu t8, s2, s5
    sll t8, t8, 3
    addu t4, t4, s7
    addu t4, t4, t8
.endm

RsmCmd_Run:
    move s3, ra
    li t0, 0xffffff
    and s0, a0, t0
    li s4, %lo(PRM)
    jal DMAIn
    li t0, DMA_SIZE(RSM_P_SIZE, 1)
    lw s1, %lo(PRM) + RSM_P_AT
    lw s2, %lo(PRM) + RSM_P_FRAC
    lw s5, %lo(PRM) + RSM_P_RATIO
    lw s6, %lo(PRM) + RSM_P_OUT
    lhu s7, %lo(PRM) + RSM_P_WHOLE
    lhu fp, %lo(PRM) + RSM_P_FRAMES
    lw v1, %lo(PRM) + RSM_P_RING
    sll s7, s7, 3

Chunk:
    sll t3, s1, 3
    addu s0, v1, t3
    li s4, %lo(IN)
    jal DMAIn
    li t0, DMA_SIZE(8 * RSM_SPAN, 1)
    addiu t3, s1, RSM_SPAN - RSM_RING   # what lies past the ring's end is at its start
    blez t3, 1f
    li t4, RSM_SPAN
    subu t4, t4, t3
    sll t4, t4, 3
    addiu s4, t4, %lo(IN)
    move s0, v1
    sll t0, t3, 3
    jal DMAIn
    addiu t0, t0, -1
1:
    li v0, RSM_CHUNK
    slt t3, fp, v0
    beqz t3, 2f
    li t4, %lo(IN)
    move v0, fp
2:  sll v0, v0, 2                   # bytes of output
    li t5, %lo(OUT)
    addiu t6, v0, %lo(OUT)
3:
    frame $v01.e0, $v02.e0, $v03.e0
    frame $v01.e2, $v02.e2, $v03.e2
    frame $v01.e4, $v02.e4, $v03.e4
    frame $v01.e6, $v02.e6, $v03.e6
    vnor $v04, $v03, vzero          # 65535 - f
    vmudm $v05, $v01, $v04.q0
    vmadm $v05, $v02, $v03.q0
    vmadm $v05, $v01, vshift, e(7)  # and s0 once more
    addiu t5, t5, 16
    sltu t3, t5, t6
    bnez t3, 3b
    sqv $v05, -0x10, t5

    li t3, %lo(IN)
    subu t4, t4, t3
    srl t4, t4, 3
    addu s1, s1, t4
    andi s1, s1, RSM_RING - 1
    move s0, s6
    addu s6, s6, v0
    li s4, %lo(OUT)
    jal DMAOut
    addiu t0, v0, -1
    srl v0, v0, 2
    subu fp, fp, v0
    bgtz fp, Chunk
    nop

    lw t3, %lo(PRM) + RSM_P_SEQ
    lw s0, %lo(PRM) + RSM_P_DONE
    sw t3, %lo(DONE)
    sw t3, %lo(DONE) + 4
    li s4, %lo(DONE)
    move ra, s3
    j DMAOut
    li t0, DMA_SIZE(8, 1)
