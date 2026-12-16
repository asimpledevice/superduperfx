########################################################################
# The converter (snesvoxcmd_layout.h): a run's voice records into the
# mixer's rounds, which the mixer then runs as they are (MixCmd_Round).
# What dsp_yellow_mix.c make_round does on the CPU, a stretch as one
# command (its blocks lie one after another in the record); its C
# reference is snesvoxcmd_ref.h, which it must equal byte for byte.
#
# A round: for each voice, its record's header and stretches are read;
# each stretch that mixes, decodes blocks or keys on becomes a voice
# block (position, step and envelope slope by division: the RSP has
# none, so by shifts and subtractions); then the header and the CPU's
# output block; then all of it to the round's slot.
########################################################################

#include <rsp_queue.inc>
#include "snesvoxcmd_layout.h"
#include "../rspmix/snesmix_rsp_layout.h"

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand ConvCmd_Run, 8
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
    .align 3
SAVED_UNUSED: .ds.b 8
RSPQ_EndSavedState

    .bss
    .align 4
PARAMS:     .ds.b 32
    .align 4
VSTATE:     .ds.b 32
    .align 4
SLOTS:      .ds.b 4 * 16
    .align 4
INFO:       .ds.b SNESVOXCMD_INFO_SIZE
    .align 4
RH:         .ds.b SNESVOX_R_ADR    # a record's header and stretches
    .align 4
OUT:        .ds.b SNESMIX_R_SIZE + SNESVOXCMD_MAX_CMDS * SNESMIX_PARAMS_SIZE + SNESMIX_OUT_SIZE
    .align 2
L_Q:        .ds.b 4     # the round
L_RECQ:     .ds.b 4     # the RDRAM address of its first record
L_I:        .ds.b 4     # the voice
RA_RUN:     .ds.b 4

    .text

# Registers through a round: s2 the voice blocks so far, s3 their blocks,
# s6 the round's noise flag, k1 where the next voice block goes; through
# a voice: k0 its stretch, t8 its blocks so far (the stretch's first
# block's index), t9 its stretches left, s7 the voice.
ConvCmd_Run:
    sw ra, %lo(RA_RUN)
    li t0, 0xffffff
    and s0, a0, t0
    li s4, %lo(PARAMS)
    jal DMAIn
    li t0, DMA_SIZE(32, 1)
    lw s0, %lo(PARAMS + SNESVOXCMD_P_VSTATE)
    li s4, %lo(VSTATE)
    jal DMAIn
    li t0, DMA_SIZE(32, 1)
    lw s0, %lo(PARAMS + SNESVOXCMD_P_SLOTS)
    li s4, %lo(SLOTS)
    jal DMAIn
    li t0, DMA_SIZE(4 * 16, 1)
    lw t3, %lo(PARAMS + SNESVOXCMD_P_REC)
    sw t3, %lo(L_RECQ)
    sw zero, %lo(L_Q)

Cv_round:
    lw t3, %lo(L_Q)
    lhu t4, %lo(PARAMS + SNESVOXCMD_P_NROUNDS)
    beq t3, t4, Cv_done
    li t4, SNESVOXCMD_INFO_SIZE
    # (t3 * 176 = t3 * 128 + t3 * 32 + t3 * 16)
    sll t5, t3, 7
    sll t6, t3, 5
    addu t5, t5, t6
    sll t6, t3, 4
    addu t5, t5, t6
    lw s0, %lo(PARAMS + SNESVOXCMD_P_ROUNDS)
    addu s0, s0, t5
    li s4, %lo(INFO)
    jal DMAIn
    li t0, DMA_SIZE(SNESVOXCMD_INFO_SIZE, 1)
    move s2, zero
    move s3, zero
    move s6, zero
    li k1, %lo(OUT + SNESMIX_R_SIZE)
    sw zero, %lo(L_I)

Cv_voice:
    lw s7, %lo(L_I)
    # its record: (round's first) + voice * SNESVOX_REC_STRIDE (288 = 256 + 32)
    sll t3, s7, 8
    sll t4, s7, 5
    addu t3, t3, t4
    lw s0, %lo(L_RECQ)
    addu s0, s0, t3
    li s4, %lo(RH)
    jal DMAIn
    li t0, DMA_SIZE(SNESVOX_R_ADR, 1)
    lbu t3, %lo(RH + SNESVOX_R_UNTRACKED)
    lbu t4, %lo(RH + SNESVOX_R_OVER)
    or t3, t3, t4
    bnez t3, Cv_vnext
    lbu t9, %lo(RH + SNESVOX_R_NSEG)
    # one stretch with nothing in it: nothing to do
    li t3, 1
    bne t9, t3, 1f
    lhu t3, %lo(RH + SNESVOX_R_SEG + 2)       # key on, blocks
    lw t4, %lo(RH + SNESVOX_R_SEG + 12)       # g0, g1
    or t3, t3, t4
    beqz t3, Cv_vnext
1:  li k0, %lo(RH + SNESVOX_R_SEG)
    move t8, zero

Cv_seg:
    beqz t9, Cv_vnext
    addiu t9, t9, -1
    lbu t3, 0(k0)                   # from
    lbu t4, 1(k0)                   # to
    lbu t5, 2(k0)                   # key on
    lbu t6, 3(k0)                   # blocks
    subu t7, t4, t3                 # n
    bgtz t7, 2f
    or v0, t6, t5
    beqz v0, Cv_snext               # no samples, blocks or key on: no command
2:  sltiu v0, t6, SNESVOXCMD_CMD_BLOCKS + 1
    beqz v0, Cv_vnext               # (more blocks than a command takes: the voice's rest is left out)
    lw v1, 12(k0)                   # g0, g1
    sltu a2, zero, v1               # not silent
    sltu a3, t3, t4                 # samples (to > from)
    and a2, a2, a3                  # mixes
    or v0, t6, t5
    or v0, v0, a2
    beqz v0, Cv_snext
    li v0, SNESVOXCMD_MAX_CMDS
    beq s2, v0, Cv_snext
    addu v0, s3, t6
    sltiu v0, v0, SNESVOXCMD_MAX_BLOCKS + 1
    beqz v0, Cv_snext
    nop
    # The voice block. Its blocks: in the record, from the stretch's first.
    lw v0, %lo(L_RECQ)
    sll v1, s7, 8
    addu v0, v0, v1
    sll v1, s7, 5
    addu v0, v0, v1
    sll v1, t8, 3
    addu v1, v1, t8
    addu v0, v0, v1
    addiu v0, v0, SNESVOX_R_COPY
    sw v0, SNESMIX_P_BLK0(k1)
    sw v0, SNESMIX_P_BLK1(k1)
    sll v0, s7, 2
    lw v0, %lo(VSTATE)(v0)
    sw v0, SNESMIX_P_STATE(k1)
    sb t6, SNESMIX_P_N0(k1)
    sb zero, SNESMIX_P_N1(k1)
    sb t3, SNESMIX_P_FROM(k1)
    bnez a2, 3f
    sb t4, SNESMIX_P_TO(k1)
    sb t3, SNESMIX_P_TO(k1)          # (not mixing: from)
3:  lw v0, 4(k0)                    # u0
    sll v1, v0, 4
    sw v1, SNESMIX_P_POS(k1)
    # step: n > 0 ? ((u_end - u0) << 4) / n : 0
    blez t7, 4f
    move v1, zero
    lw a0, 8(k0)
    subu a0, a0, v0
    sll a0, a0, 4
    jal Divu
    move a1, t7
4:  sw v1, SNESMIX_P_STEP(k1)
    # dg: n > 1 ? ((g1 - g0) << 16) / (n - 1), toward 0 : 0
    lhu v0, 12(k0)
    sh v0, SNESMIX_P_G0(k1)
    slti a0, t7, 2
    bnez a0, 6f
    move v1, zero
    lhu a0, 14(k0)
    subu a0, a0, v0
    addiu a1, t7, -1
    bgez a0, 5f
    sll a0, a0, 16
    subu a0, zero, a0
    jal Divu
    nop
    b 6f
    subu v1, zero, v1
5:  jal Divu
    nop
6:  sw v1, SNESMIX_P_DG(k1)
    # flags: key on, echo (EON), noise (NON)
    sltu v0, zero, t5
    lbu v1, %lo(INFO + SNESVOXCMD_I_ECHO)
    srlv v1, v1, s7
    andi v1, v1, 1
    sll v1, v1, 1
    or v0, v0, v1
    lbu v1, %lo(INFO + SNESVOXCMD_I_NOISE)
    srlv v1, v1, s7
    andi v1, v1, 1
    and a3, v1, a2                  # (a noise voice that mixes: the round makes noise)
    or s6, s6, a3
    sll v1, v1, 2
    or v0, v0, v1
    sb v0, SNESMIX_P_FLAGS(k1)
    sb zero, SNESMIX_P_FLAGS + 1(k1)
    # volumes << 10: low half, high half
    lb v0, %lo(INFO + SNESVOXCMD_I_VOLL)(s7)
    sll v0, v0, 10
    sh v0, SNESMIX_P_VOL + 0(k1)
    sra v0, v0, 16
    sh v0, SNESMIX_P_VOL + 2(k1)
    lb v0, %lo(INFO + SNESVOXCMD_I_VOLR)(s7)
    sll v0, v0, 10
    sh v0, SNESMIX_P_VOL + 4(k1)
    sra v0, v0, 16
    sh v0, SNESMIX_P_VOL + 6(k1)
    addiu k1, k1, SNESMIX_PARAMS_SIZE
    addiu s2, s2, 1
    addu s3, s3, t6
Cv_snext:
    addu t8, t8, t6
    b Cv_seg
    addiu k0, k0, SNESVOX_S_SIZE

Cv_vnext:
    lw t3, %lo(L_I)
    addiu t3, t3, 1
    sltiu t4, t3, 8
    bnez t4, Cv_voice
    sw t3, %lo(L_I)
    # The header, the output block, and all of it to the slot.
    sb s2, %lo(OUT + SNESMIX_R_VOICES)
    sb s6, %lo(OUT + SNESMIX_R_NOISE)
    lbu t3, %lo(INFO + SNESVOXCMD_I_COUNT)
    sb t3, %lo(OUT + SNESMIX_R_COUNT)
    lbu t3, %lo(INFO + SNESVOXCMD_I_POKEB)
    sb t3, %lo(OUT + 3)
    lw t3, %lo(INFO + SNESVOXCMD_I_NOISEARG)
    sw t3, %lo(OUT + SNESMIX_R_NOISE_ARG)
    li t3, %lo(INFO + SNESVOXCMD_I_OUT)
    li t5, SNESMIX_OUT_SIZE / 4
7:  lw t4, 0(t3)
    sw t4, 0(k1)
    addiu t3, t3, 4
    addiu t5, t5, -1
    bnez t5, 7b
    addiu k1, k1, 4
    lw t3, %lo(L_Q)
    sll t4, t3, 2
    lw s0, %lo(SLOTS)(t4)
    li s4, %lo(OUT)
    li t0, %lo(OUT) + 1
    subu t0, k1, t0                 # (the length less 1: a multiple of 8 less 1)
    jal DMAOut
    nop
    lw t3, %lo(L_Q)
    addiu t3, t3, 1
    sw t3, %lo(L_Q)
    # the next round's records: 8 further on
    lw t4, %lo(L_RECQ)
    addiu t4, t4, 8 * SNESVOX_REC_STRIDE
    b Cv_round
    sw t4, %lo(L_RECQ)

Cv_done:
    lw ra, %lo(RA_RUN)
    jr ra
    nop

# v1 = a0 / a1 (unsigned; a1 from 1 to 63, a0 below 2^28). Uses t0-t2.
Divu:
    move v1, zero
    move t0, a1                     # the divisor, shifted up past a0
    li t1, 1
1:  sltu t2, a0, t0
    bnez t2, 2f
    nop
    sll t0, t0, 1
    b 1b
    sll t1, t1, 1
2:  srl t0, t0, 1                   # then down, bit by bit
    srl t1, t1, 1
    beqz t1, 3f
    sltu t2, a0, t0
    bnez t2, 2b
    nop
    subu a0, a0, t0
    b 2b
    or v1, v1, t1
3:  jr ra
    nop
