########################################################################
# The S-DSP as a mixer: the voice kernel (docs/n64/YELLOW_MIXER.md, step 2)
#
# One command mixes one voice for one round, as runner/src/snes/dsp_mix.c
# does, which it must equal sample for sample:
#
#   - fetch the voice's 48 bytes of state from RDRAM: the last two samples
#     it decoded, and the 19 samples its window starts with (doubled, as
#     the interpolation takes them);
#   - fetch the round's BRR blocks from sound RAM itself, in up to two
#     runs (a loop splits them), and decode them after the 19 samples,
#     sample by sample as the S-DSP does (the loop is rsp_snesdsp.S's);
#   - interpolate the round's samples at pos0 + (k + 1) * step with the
#     S-DSP's Gaussian taps (rsp_snesdsp.S's phase B, the vector's lanes
#     holding two samples' taps instead of two voices');
#   - multiply by the envelope, walked by an increment, and by the two
#     volumes, and add into the round's two buffers, saturating;
#   - store the state back.
#
# A second command writes the round's buffers out and clears them.
#
# This is the kernel to be timed, not the mixer: no echo, no noise, no
# output ring. The buffers are in .bss, so a round's commands must not be
# split by another overlay.
########################################################################

#include <rsp_queue.inc>
#include "snesmix_rsp_layout.h"

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand MixCmd_Voice, 8
    RSPQ_DefineCommand MixCmd_Flush, 8
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
    .align 3
SAVED_UNUSED: .ds.b 8               # rspq needs a non-empty saved state
RSPQ_EndSavedState

#include "../rspdsp/rsp_snesdsp_tables.inc"

    .align 4
MIX_K:      .half 0, 1, 2, 3, 4, 5, 6, 7
# e0: high-nibble mask; e1: offset * 4 mask; e2: 1; e3: 8; e4: 32
MIX_C:      .half 0xf000, 0x03fc, 1, 8, 32, 0, 0, 0

    .bss
    .align 4
PARAMS:     .ds.b SNESMIX_PARAMS_SIZE
    .align 3
BLK:        .ds.b 9 * SNESMIX_MAX_BLOCKS + 16
    .align 4
STG_A:      .ds.b 32                # a block's residuals: even samples, odd samples
STG_ADR:    .ds.b 48                # a group's tap, coefficient and mirrored-coefficient addresses
STG_RAW:    .ds.b 16                # a group's interpolated samples
VPAR:       .ds.b 32                # the group loop's operands (below)
    .align 4
ACC_L:      .ds.b 2 * SNESMIX_ROUND
ACC_R:      .ds.b 2 * SNESMIX_ROUND
    .align 3
WSTATE:     .ds.b 4                 # older, old
WIN:        .ds.b 2 * (19 + 16 * SNESMIX_MAX_BLOCKS) + 12
    .align 2
SAVE_RA:    .ds.b 4
SAVE_RA2:   .ds.b 4

# VPAR, first vector: step * 8 (hi, lo), envelope increment * 8 (hi, lo),
# from, to, WIN's address, GAUSSP's address.
#define VP_STEP8_HI  0
#define VP_STEP8_LO  2
#define VP_DG8_HI    4
#define VP_DG8_LO    6
#define VP_FROM      8
#define VP_TO        10
#define VP_WIN       12
#define VP_GAUSS     14
# second vector: the volumes (u/c halves, left and right), pos0 (hi, lo),
# the step (hi, lo); third use below.
#define VP_VOL       16
#define VP_POS_HI    24
#define VP_POS_LO    26
#define VP_STEP_HI   28
#define VP_STEP_LO   30

    .text

########################################################################
# a0: RDRAM address of the round's parameters for this voice
########################################################################
MixCmd_Voice:
    sw ra, %lo(SAVE_RA)
    li t0, 0xffffff
    and s0, a0, t0                  # top byte of a0 is the command id
    li s4, %lo(PARAMS)
    jal DMAIn
    li t0, DMA_SIZE(SNESMIX_PARAMS_SIZE, 1)
    lw s0, %lo(PARAMS + SNESMIX_P_STATE)
    li s4, %lo(WSTATE)
    jal DMAIn
    li t0, DMA_SIZE(SNESMIX_STATE_SIZE, 1)

    # A key on: the window is cleared; the last two samples are not.
    lbu t1, %lo(PARAMS + SNESMIX_P_FLAGS)
    andi t1, t1, SNESMIX_F_KEYON
    beqz t1, 2f
    li t6, %lo(WIN)
    li t7, 19
1:  sh zero, 0(t6)
    addiu t7, t7, -1
    bnez t7, 1b
    addiu t6, t6, 2
2:
    # The round's blocks, after the 19 samples.
    li s6, %lo(WIN + 38)
    lw a0, %lo(PARAMS + SNESMIX_P_BLK0)
    jal Mix_Run
    lbu a1, %lo(PARAMS + SNESMIX_P_N0)
    lw a0, %lo(PARAMS + SNESMIX_P_BLK1)
    jal Mix_Run
    lbu a1, %lo(PARAMS + SNESMIX_P_N1)

    # ---- the samples from..to-1 -------------------------------------
    lbu t1, %lo(PARAMS + SNESMIX_P_FROM)
    lbu t3, %lo(PARAMS + SNESMIX_P_TO)
    sltu t5, t1, t3
    beqz t5, Mix_save               # none
    andi s5, t1, 0xfff8             # j0: the group the first sample is in
    subu s2, t3, s5
    addiu s2, s2, 7
    srl s2, s2, 3                   # groups
    # VPAR
    li t9, %lo(VPAR)
    sh t1, VP_FROM(t9)
    sh t3, VP_TO(t9)
    lw t5, %lo(PARAMS + SNESMIX_P_STEP)
    sll t6, t5, 3
    sh t6, VP_STEP8_LO(t9)
    srl t6, t6, 16
    sh t6, VP_STEP8_HI(t9)
    sh t5, VP_STEP_LO(t9)
    srl t6, t5, 16
    sh t6, VP_STEP_HI(t9)
    lw t5, %lo(PARAMS + SNESMIX_P_DG)
    sll t6, t5, 3
    sh t6, VP_DG8_LO(t9)
    sra t6, t6, 16
    sh t6, VP_DG8_HI(t9)
    li t6, %lo(WIN)
    sh t6, VP_WIN(t9)
    li t6, %lo(GAUSSP)
    sh t6, VP_GAUSS(t9)
    lw t6, %lo(PARAMS + SNESMIX_P_POS)
    sh t6, VP_POS_LO(t9)
    srl t6, t6, 16
    sh t6, VP_POS_HI(t9)
    lw t6, %lo(PARAMS + SNESMIX_P_VOL)
    sw t6, VP_VOL(t9)
    lw t6, %lo(PARAMS + SNESMIX_P_VOL + 4)
    sw t6, VP_VOL + 4(t9)
    lqv $v25, 0x00, t9
    lqv $v26, 0x10, t9
    li t6, %lo(MIX_K)
    lqv $v27, 0x00, t6              # 0..7
    lqv $v28, 0x10, t6              # MIX_C
    # The lanes' sample numbers j = j0 + 0..7, and k = j - from (below 0 in
    # lanes before `from`, which are masked out).
    subu t6, s5, t1                 # j0 - from
    mtc2 s5, $v19.e0
    mtc2 t6, $v19.e1
    lw t6, %lo(PARAMS + SNESMIX_P_DG)
    mtc2 t6, $v19.e3                # the increment's low half
    sra t6, t6, 16
    mtc2 t6, $v19.e2                # and high
    lh t6, %lo(PARAMS + SNESMIX_P_G0)
    mtc2 t6, $v19.e4
    vaddc $v24, $v27, $v19, e(0)    # j
    vaddc $v10, $v27, $v19, e(1)    # k
    vaddc $v11, $v10, $v28, e(2)    # k + 1
    # positions: pos0 + (k + 1) * step, 16.16 across two vectors
    vmudm $v01, $v11, $v26, e(7)    # (k + 1) * step low
    vmadh $v01, $v11, $v26, e(6)    #         + step high << 16
    vsar $v21, COP2_ACC_LO
    vsar $v20, COP2_ACC_MD
    vaddc $v21, $v21, $v26, e(5)
    vadd $v20, $v20, $v26, e(4)
    # envelope: g0 + (k * dg >> 16), the fraction kept
    vmudm $v01, $v10, $v19, e(3)
    vmadh $v01, $v10, $v19, e(2)
    vsar $v23, COP2_ACC_LO
    vsar $v22, COP2_ACC_MD
    ctc2 zero, COP2_CTRL_VCO
    vadd $v22, $v22, $v19, e(4)
    sll t6, s5, 1
    addiu s1, t6, %lo(ACC_L)        # the group's place in the buffers

Mix_group:
    # Addresses of each sample's taps and coefficients (phase B's).
    li t9, %lo(STG_ADR)
    vaddc $v16, $v20, $v20          # sample index * 2
    vmudl $v17, $v21, K1024         # fraction >> 6
    vand $v17, $v17, $v28, e(1)     # offset * 4
    vxor $v18, $v17, $v28, e(1)     # (0xff - offset) * 4
    vaddc $v16, $v16, $v25, e(6)
    vaddc $v17, $v17, $v25, e(7)
    vaddc $v18, $v18, $v25, e(7)
    sqv $v16, 0x00, t9
    sqv $v17, 0x10, t9
    sqv $v18, 0x20, t9
    li t8, %lo(STG_RAW)
    li t7, 2
    lhu t1, 0x00(t9)
    lhu t2, 0x10(t9)
    lhu t3, 0x20(t9)
Mix_quad:
    lhu t4, 0x02(t9)
    lhu t5, 0x12(t9)
    lhu t6, 0x22(t9)
    ldv $v01, 0, 0, t1
    llv $v05, 0, 0, t3
    lsv $v05, 4, 2, t2
    lsv $v05, 6, 0, t2
    lhu t1, 0x04(t9)
    ldv $v01, 8, 0, t4
    lhu t2, 0x14(t9)
    llv $v05, 8, 0, t6
    lhu t3, 0x24(t9)
    lsv $v05, 12, 2, t5
    lsv $v05, 14, 0, t5
    lhu t4, 0x06(t9)
    lhu t5, 0x16(t9)
    vmudm $v09, $v01, $v05          # floor(2s * 32g / 65536) = (g*s) >> 10
    lhu t6, 0x26(t9)
    ldv $v02, 0, 0, t1
    llv $v06, 0, 0, t3
    vaddc $v10, $v09, $v09, e(1q)   # p0 + p1 (wrapping)
    lsv $v06, 4, 2, t2
    lsv $v06, 6, 0, t2
    ldv $v02, 8, 0, t4
    llv $v06, 8, 0, t6
    vaddc $v10, $v10, $v09, e(2h)   # + p2
    lsv $v06, 12, 2, t5
    lsv $v06, 14, 0, t5
    ctc2 zero, COP2_CTRL_VCO
    vadd $v10, $v10, $v09, e(3h)    # + p3, saturating
    addiu t9, t9, 8
    vmudm $v11, $v02, $v06
    lhu t1, 0x00(t9)
    lhu t2, 0x10(t9)
    lhu t3, 0x20(t9)
    ssv $v10, 0, 0, t8
    vaddc $v12, $v11, $v11, e(1q)
    ssv $v10, 8, 2, t8
    addiu t7, t7, -1
    vaddc $v12, $v12, $v11, e(2h)
    ctc2 zero, COP2_CTRL_VCO
    vadd $v12, $v12, $v11, e(3h)
    ssv $v12, 0, 4, t8
    ssv $v12, 8, 6, t8
    bnez t7, Mix_quad
    addiu t8, t8, 8

    li t1, %lo(STG_RAW)
    lqv $v13, 0x00, t1
    vmudm $v13, $v13, $v31, e(0)    # * 0x8000 >> 16: >> 1 (arithmetic)
    vmudn $v14, $v22, $v28, e(4)    # envelope << 5
    vmudm $v03, $v13, $v14          # (sample * envelope) >> 11
    # (out * volume) >> 6, the volume << 10 in an unsigned and a signed half
    vmudm $v11, $v03, $v26, e(0)
    vmadh $v11, $v03, $v26, e(1)
    vmudm $v12, $v03, $v26, e(2)
    vmadh $v12, $v03, $v26, e(3)
    # only the samples from..to-1
    ctc2 zero, COP2_CTRL_VCO
    vlt $v15, $v24, $v25, e(5)
    vmrg $v11, $v11, vzero
    vmrg $v12, $v12, vzero
    vge $v15, $v24, $v25, e(4)
    vmrg $v11, $v11, vzero
    vmrg $v12, $v12, vzero
    lqv $v15, 0x00, s1
    lqv $v16, 2 * SNESMIX_ROUND, s1
    vadd $v15, $v15, $v11
    vadd $v16, $v16, $v12
    sqv $v15, 0x00, s1
    sqv $v16, 2 * SNESMIX_ROUND, s1
    # the next group
    vaddc $v21, $v21, $v25, e(1)
    vadd $v20, $v20, $v25, e(0)
    vaddc $v23, $v23, $v25, e(3)
    vadd $v22, $v22, $v25, e(2)
    vadd $v24, $v24, $v28, e(3)
    addiu s2, s2, -1
    bnez s2, Mix_group
    addiu s1, s1, 16

Mix_save:
    # The state: the window's last 19 samples, the last two decoded before them.
    lbu t1, %lo(PARAMS + SNESMIX_P_N0)
    lbu t3, %lo(PARAMS + SNESMIX_P_N1)
    addu t1, t1, t3
    sll t1, t1, 5
    addiu s4, t1, %lo(WSTATE)
    lh t3, %lo(WSTATE + 0)
    lh t5, %lo(WSTATE + 2)
    sh t3, 0(s4)
    sh t5, 2(s4)
    lw s0, %lo(PARAMS + SNESMIX_P_STATE)
    jal DMAOut
    li t0, DMA_SIZE(SNESMIX_STATE_SIZE, 1)
    lw ra, %lo(SAVE_RA)
    jr ra
    nop

########################################################################
# Decode a1 blocks from RDRAM a0 to s6 (advanced), doubled.
########################################################################
Mix_Run:
    beqz a1, Mix_run_none
    sw ra, %lo(SAVE_RA2)
    andi t3, a0, 7
    subu s0, a0, t3                 # 8-byte aligned
    sll t0, a1, 3
    addu t0, t0, a1                 # 9 a block
    addu t0, t0, t3
    addiu t0, t0, 7
    srl t0, t0, 3
    sll t0, t0, 3
    addiu t0, t0, -1
    addiu s1, t3, %lo(BLK)          # the first block in DMEM
    move s2, a1
    li s4, %lo(BLK)
    jal DMAIn
    nop
    li t3, %lo(MIX_C)
    lqv $v04, 0x00, t3
Mix_block:
    lbu t1, 0(s1)                   # header
    addiu t5, s1, 1
    lpv $v03, 0, 0, t5              # data bytes << 8
    # All 16 nibbles shifted at once: n * 4096 (high nibbles masked, low
    # ones moved up), then (n << shift) >> 1 = VMUDM(n * 4096,
    # 2^(shift + 3)); invalid shifts (13-15) keep the sign, times 2048.
    srl a1, t1, 4
    addiu a1, a1, 3
    li t3, 1
    sllv a1, t3, a1
    sltiu t5, t1, 0xd0
    bnez t5, 1f
    li a0, 1
    li a1, 1
    li a0, 2048
1:  mtc2 a1, $v05.e0
    mtc2 a0, $v05.e1
    vand $v06, $v03, $v04, e(0)     # high nibbles * 4096 (& 0xf000)
    vmudn $v07, $v03, $v30, e(3)    # low nibbles * 4096 (byte << 12, wrapped)
    srl t3, t1, 2
    andi a3, t3, 3                  # the filter
    vmudm $v06, $v06, $v05, e(0)
    vmudm $v07, $v07, $v05, e(0)
    vmudn $v06, $v06, $v05, e(1)    # (x 1, or x 2048 for invalid shifts)
    vmudn $v07, $v07, $v05, e(1)
    lh t8, %lo(WSTATE + 2)          # old
    lh t9, %lo(WSTATE + 0)          # older
    li v0, %lo(STG_A)
    sqv $v06, 0x00, v0              # samples 0, 2, 4, ...
    sqv $v07, 0x10, v0              # samples 1, 3, 5, ...
    # The quick way first: the filter's arithmetic with no clamp, two
    # samples a turn (the second with the two registers' roles swapped).
    # It is the S-DSP's as long as every sample stays inside 15 bits; k0
    # gathers the bits that say one did not, and such a block is decoded
    # again the careful way (Mix_brr), from the same two samples.
    move t6, s6
    addiu t7, t6, 32                # end
    move k0, zero
    beqz a3, Mix_f0
    addiu t3, a3, -1
    beqz t3, Mix_f1
    addiu t3, a3, -2
    beqz t3, Mix_f2
    nop
    b Mix_f3
    nop

.macro MIX_OUT new, off
    addiu t3, \new, 16384
    or k0, k0, t3
    sll t3, \new, 1
    sh t3, \off(t6)
.endm
.macro MIX_P1 new, old, in
    lh s0, \in(v0)
    subu t3, zero, \old
    sra t3, t3, 4
    addu t3, t3, \old               # old + (-old >> 4)
    addu \new, s0, t3
.endm
.macro MIX_P2 new, old, older, in
    lh s0, \in(v0)
    subu t3, zero, \old
    sll s4, \old, 1
    sll t5, t3, 1
    subu s4, s4, \older             # 2 * old - older
    addu t5, t5, t3
    sra a2, \older, 4
    sra t5, t5, 5                   # (3 * -old) >> 5
    addu s0, s0, s4
    addu t5, t5, a2
    addu \new, s0, t5
.endm
.macro MIX_P3 new, old, older, in
    lh s0, \in(v0)
    subu t3, zero, \old
    sll s4, \old, 1
    sll t5, t3, 3
    sll a2, t3, 2
    subu s4, s4, \older             # 2 * old - older
    addu t5, t5, a2
    addu t5, t5, t3
    sll a2, \older, 1
    sra t5, t5, 6                   # (13 * -old) >> 6
    addu a2, a2, \older
    sra a2, a2, 4                   # (3 * older) >> 4
    addu s0, s0, s4
    addu t5, t5, a2
    addu \new, s0, t5
.endm
Mix_f0:
    lh t9, 0x00(v0)
    lh t8, 0x10(v0)
    sll t3, t9, 1
    sh t3, 0(t6)
    sll t3, t8, 1
    sh t3, 2(t6)
    addiu t6, t6, 4
    bne t6, t7, Mix_f0
    addiu v0, v0, 2
    b Mix_fdone
    nop
Mix_f1:
    MIX_P1 t9, t8, 0x00
    MIX_OUT t9, 0
    MIX_P1 t8, t9, 0x10
    MIX_OUT t8, 2
    addiu t6, t6, 4
    bne t6, t7, Mix_f1
    addiu v0, v0, 2
    b Mix_fdone
    nop
Mix_f2:
    MIX_P2 t9, t8, t9, 0x00
    MIX_OUT t9, 0
    MIX_P2 t8, t9, t8, 0x10
    MIX_OUT t8, 2
    addiu t6, t6, 4
    bne t6, t7, Mix_f2
    addiu v0, v0, 2
    b Mix_fdone
    nop
Mix_f3:
    MIX_P3 t9, t8, t9, 0x00
    MIX_OUT t9, 0
    MIX_P3 t8, t9, t8, 0x10
    MIX_OUT t8, 2
    addiu t6, t6, 4
    bne t6, t7, Mix_f3
    addiu v0, v0, 2
Mix_fdone:
    srl k0, k0, 15
    beqz k0, Mix_block_done         # every sample inside 15 bits: done
    nop
    # the careful way
    lh t8, %lo(WSTATE + 2)
    lh t9, %lo(WSTATE + 0)
    li v0, %lo(STG_A)
    move t6, s6
    li a1, 16                       # input steps: +16, -14, +16, ...
    li a0, 2
# s = nibble + prediction from old t8, older t9; clamp to 16 bits, clip to
# 15, store doubled (rsp_snesdsp.S, the one loop for the four filters).
Mix_brr:
    lh s0, 0(v0)
    beqz a3, Mix_brr_t              # filter 0: no prediction
    subu t3, zero, t8               # -old
    li t5, 1
    bne a3, t5, 2f
    nop
    sra t3, t3, 4                   # 1: old + (-old >> 4)
    b Mix_brr_a
    addu t3, t3, t8
2:  sll s4, t8, 1                   # 2, 3: 2 * old - older + ...
    li t5, 2
    bne a3, t5, 3f
    subu s4, s4, t9
    sll t5, t3, 1                   # 2: ((3 * -old) >> 5) + (older >> 4)
    addu t5, t5, t3
    sra t5, t5, 5
    sra a2, t9, 4
    b 4f
    addu t5, t5, a2
3:  sll t5, t3, 3                   # 3: ((13 * -old) >> 6) + ((3 * older) >> 4)
    sll a2, t3, 2
    addu t5, t5, a2
    addu t5, t5, t3
    sra t5, t5, 6
    sll a2, t9, 1
    addu a2, a2, t9
    sra a2, a2, 4
    addu t5, t5, a2
4:  addu t3, t5, s4
Mix_brr_a:
    addu s0, s0, t3
Mix_brr_t:
    sra t3, s0, 15
    sra t5, s0, 31
    beq t3, t5, 1f
    move t9, t8
    li s0, 32767
    xor s0, s0, t5
1:  sll s0, s0, 17
    sra s0, s0, 17
    sll t3, s0, 1
    move t8, s0
    sh t3, 0(t6)
    addiu t6, t6, 2
    addu v0, v0, a1
    bne t6, t7, Mix_brr
    subu a1, a0, a1
Mix_block_done:
    sh t8, %lo(WSTATE + 2)
    sh t9, %lo(WSTATE + 0)
    addiu s6, s6, 32
    addiu s2, s2, -1
    bnez s2, Mix_block
    addiu s1, s1, 9
    lw ra, %lo(SAVE_RA2)
Mix_run_none:
    jr ra
    nop

########################################################################
# a0: RDRAM address for the round's two buffers (left, then right); they
# are cleared after.
########################################################################
MixCmd_Flush:
    sw ra, %lo(SAVE_RA)
    li t0, 0xffffff
    and s0, a0, t0
    li s4, %lo(ACC_L)
    jal DMAOut
    li t0, DMA_SIZE(4 * SNESMIX_ROUND, 1)
    li t1, %lo(ACC_L)
    li t3, 4 * SNESMIX_ROUND / 16
1:  sqv vzero, 0x00, t1
    addiu t3, t3, -1
    bnez t3, 1b
    addiu t1, t1, 16
    lw ra, %lo(SAVE_RA)
    jr ra
    nop
