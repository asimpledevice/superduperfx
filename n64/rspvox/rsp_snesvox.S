########################################################################
# The S-DSP's voices on the RSP (docs/n64/YELLOW_MIXER.md, "Voices on the
# RSP"): runner/src/snes/dsp_voices.c in microcode, which it must equal.
#
# One command runs a run of rounds: each voice through every round of the
# run, then the next voice (the voices meet only through the register
# writes, which each reads from the round's list). Within a round a voice
# goes from event to event: a register write, the sample a block is
# decoded on (the pitch counter is stepped a sample at a time to find it:
# the RSP has no divide), a key on's even sample; the envelope jumps from
# step to step in between. Sound RAM is read by DMA, through the
# selective undo ledger where a page changed after the sample read at.
#
# For each round and voice a record goes to RDRAM (snesvox_rsp_layout.h);
# the state is read at the start and written back at the end.
#
# Built alone for now, with its own test ROM (n64/rspvox/test); it is to
# go into the mixer's overlay as a paging slot.
########################################################################

#include <rsp_queue.inc>
#include "snesvox_rsp_layout.h"

    .set noreorder
    .set at

    .data

RSPQ_BeginOverlayHeader
    RSPQ_DefineCommand VoxCmd_Run, 8
RSPQ_EndOverlayHeader

RSPQ_BeginSavedState
    .align 3
SAVED_UNUSED: .ds.b 8
RSPQ_EndSavedState

    .align 1
# dsp.c rateValues
RV: .half 0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80
    .half 64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1

    .align 1
# Vox_write: a voice's register (its low nibble) to its handler
JT_V: .half Vw_global - _start, Vw_global - _start, Vw_pl - _start, Vw_ph - _start
      .half Vw_srcn - _start, Vw_adsr1 - _start, Vw_adsr2 - _start, Vw_gain - _start
      .half Vw_global - _start, Vw_global - _start, Vw_global - _start, Vw_global - _start
      .half Vw_global - _start, Vw_global - _start, Vw_global - _start, Vw_global - _start

    .bss
    .align 4
PARAMS:     .ds.b SNESVOX_PARAMS_SIZE
    .align 4
STATE:      .ds.b SNESVOX_STATE_SIZE
    .align 4
RIDX:       .ds.b 144
    .align 4
WBUF:       .ds.b 4 * SNESVOX_MAX_WRITES + 16
    .align 4
REC:        .ds.b SNESVOX_REC_SIZE
    .align 4
TMPV:       .ds.b SNESVOX_V_SIZE
    .align 3
#define RBUF_WIN 64
RBUF:       .ds.b RBUF_WIN
ROUT:       .ds.b 16
    .align 3
NBUF:       .ds.b 16
    .align 3
LBUF:       .ds.b 128
    .align 2
L_I:        .ds.b 4     # the voice
L_R:        .ds.b 4     # the round
L_DIR:      .ds.b 4
L_RESET:    .ds.b 4
L_KON:      .ds.b 4     # a key on fell on the round's last sample: the next round starts with it
L_G0T:      .ds.b 4     # the first stretch's g0 taken
L_E:        .ds.b 4     # the next event's sample
L_C:        .ds.b 4     # the counter at it
L_CB:       .ds.b 4     # Vox_sample: the counter before the sample, the gain before, the new counter
L_GB:       .ds.b 4
L_NC:       .ds.b 4
L_KONF:     .ds.b 4
L_PAGE:     .ds.b 4     # Vox_read: the page whose newest sample is in L_NEW (-1: none)
L_NEW:      .ds.b 4
L_WIN:      .ds.b 4     # Vox_read: where in sound RAM the window starts (-0x10000: none)
RA_RUN:     .ds.b 4
RA_SAMPLE:  .ds.b 4
RA_DECODE:  .ds.b 4
RA_READ:    .ds.b 4
RA_ADV:     .ds.b 4
RA_GAFTER:  .ds.b 4

# The voice being run is at k0; the stretch being described at k1.
# s1: the sample of the round; s2: the round's samples; s3, s5: its
# writes still to make, and their end; s6: the round's first sample; s7:
# 1 if the round's first sample is odd; a3: the voice's bit.
# (DMAIn/DMAOut use t0-t2, at, s0, s4.)

    .text

########################################################################
# a0: RDRAM address of the run's parameters.
########################################################################
VoxCmd_Run:
    sw ra, %lo(RA_RUN)
    li t0, 0xffffff
    and s0, a0, t0
    li s4, %lo(PARAMS)
    jal DMAIn
    li t0, DMA_SIZE(SNESVOX_PARAMS_SIZE, 1)
    lw s0, %lo(PARAMS + SNESVOX_P_STATE)
    li s4, %lo(STATE)
    jal DMAIn
    li t0, DMA_SIZE(SNESVOX_STATE_SIZE, 1)
    lw s0, %lo(PARAMS + SNESVOX_P_RIDX)
    li s4, %lo(RIDX)
    jal DMAIn
    li t0, DMA_SIZE(144, 1)
    li t3, -1
    sw t3, %lo(L_PAGE)
    li t3, -0x10000
    sw t3, %lo(L_WIN)
    sw zero, %lo(L_I)

Vox_voice:
    lw t3, %lo(L_I)
    sll k0, t3, 5
    addiu k0, k0, %lo(STATE)
    li a3, 1
    sllv a3, a3, t3
    lhu t4, %lo(STATE + SNESVOX_G_DIR)
    sw t4, %lo(L_DIR)
    lbu t4, %lo(STATE + SNESVOX_G_RESET)
    sw t4, %lo(L_RESET)
    lbu s7, %lo(STATE + SNESVOX_G_ODD)
    lbu t4, %lo(STATE + SNESVOX_G_KONNEXT)
    and t4, t4, a3
    sltu t4, zero, t4
    sw t4, %lo(L_KON)
    sw zero, %lo(L_R)

Vox_round:
    # The round's samples and first sample.
    lw t3, %lo(L_R)
    lhu t4, %lo(PARAMS + SNESVOX_P_NROUNDS)
    addiu t4, t4, -1
    bne t3, t4, 1f
    li s2, SNESVOX_ROUND
    lhu s2, %lo(PARAMS + SNESVOX_P_LASTN)
1:  sll t5, t3, 5
    lw s6, %lo(PARAMS + SNESVOX_P_S0)
    addu s6, s6, t5
    # Its writes.
    sll t5, t3, 1
    lhu t6, %lo(RIDX)(t5)
    lhu t7, %lo(RIDX + 2)(t5)
    subu t7, t7, t6
    li s3, %lo(WBUF)
    beqz t7, 2f
    move s5, s3
    sll t6, t6, 2
    lw s0, %lo(PARAMS + SNESVOX_P_WRITES)
    addu s0, s0, t6
    sll t7, t7, 2
    sw t7, %lo(L_E)                 # (the bytes, for after the DMA)
    addiu t0, t7, 4 + 7
    srl t0, t0, 3
    sll t0, t0, 3
    addiu t0, t0, -1
    jal DMAIn
    li s4, %lo(WBUF)
    move s3, s4
    lw t7, %lo(L_E)
    addu s5, s3, t7
2:
    # The record: one stretch, from the round's start.
    li k1, %lo(REC + SNESVOX_R_SEG)
    li t3, 1
    sb t3, %lo(REC + SNESVOX_R_NSEG)
    sb zero, %lo(REC + SNESVOX_R_OVER)
    jal Seg_clear
    lw t3, %lo(L_KON)               # (Seg_clear keeps t3)
    sb t3, SNESVOX_S_KEYON(k1)
    sw zero, %lo(L_KON)
    lhu t3, SNESVOX_V_COUNTER(k0)
    sw t3, SNESVOX_S_U0(k1)
    sw zero, %lo(L_G0T)
    li s1, 0

Vox_loop:
    # The writes before sample s1.
1:  beq s3, s5, 2f
    lbu t3, 0(s3)
    bne t3, s1, 2f
    nop
    jal Vox_write
    nop
    b 1b
    addiu s3, s3, 4
2:  beq s1, s2, Vox_round_end
    # The next event: a write, a key on's even sample, the sample a block is decoded on.
    move t8, s2
    beq s3, s5, 3f
    lbu t3, 0(s3)
    sltu t4, t3, t8
    beqz t4, 3f
    nop
    move t8, t3
3:  lbu t3, SNESVOX_V_FLAGS(k0)
    andi t4, t3, SNESVOX_VF_PMOD
    bnez t4, 6f
    lhu t5, SNESVOX_V_COUNTER(k0)
    andi t4, t3, SNESVOX_VF_KEYON | SNESVOX_VF_KEYOFF
    li t6, SNESVOX_VF_KEYON
    bne t4, t6, 4f
    addu t6, s1, s7
    andi t6, t6, 1
    addu t6, s1, t6                 # the next even sample
    sltu t4, t6, t8
    beqz t4, 4f
    nop
    move t8, t6
4:  lhu t6, SNESVOX_V_PITCH(k0)
    beqz t6, 6f
    move t9, s1
    sll t7, t6, 3                   # 8 samples at a time while none of them wraps
54: addiu t4, t9, 8
    sltu t4, t8, t4
    bnez t4, 5f                     # (fewer than 8 to the event)
    addu t4, t5, t7
    srl t3, t4, 16
    bnez t3, 5f
    nop
    move t5, t4
    b 54b
    addiu t9, t9, 8
5:  sltu t4, t9, t8
    beqz t4, 6f
    addu t4, t5, t6
    srl t3, t4, 16
    bnez t3, 55f                    # it wraps on sample t9
    nop
    move t5, t4
    b 5b
    addiu t9, t9, 1
55: move t8, t9
6:  sw t8, %lo(L_E)
    sw t5, %lo(L_C)
    # The first stretch's envelope after sample 0, when sample 0 has no event.
    lw t3, %lo(L_G0T)
    or t3, t3, s1
    sltiu t4, t8, 1
    or t3, t3, t4                   # (taken, not at sample 0, or an event at 0)
    bnez t3, 7f
    nop
#ifndef RSPVOX_PROF_NOGAFTER            /* (timing: not taken) */
    jal Gain_after
#endif
    li a0, 0
    sh v0, %lo(REC + SNESVOX_R_SEG + SNESVOX_S_G0)
    li t3, 1
    sw t3, %lo(L_G0T)
7:  # Plainly to the event.
    lbu t3, SNESVOX_V_FLAGS(k0)
    andi t3, t3, SNESVOX_VF_PMOD
    bnez t3, 8f
    lw t5, %lo(L_C)
    sh t5, SNESVOX_V_COUNTER(k0)
8:  move a1, k0
    move a0, s1
    jal Env_advance
    lw a2, %lo(L_E)
    lw s1, %lo(L_E)
    beq s1, s2, Vox_loop
    nop
    beq s3, s5, 9f
    lbu t3, 0(s3)
    beq t3, s1, Vox_loop
    nop
9:  # Sample s1 has an event.
    lbu t3, SNESVOX_V_FLAGS(k0)
    andi t3, t3, SNESVOX_VF_PMOD
    bnez t3, 10f
    nop
    jal Vox_sample
    nop
10: addiu s1, s1, 1
    lw t3, %lo(L_G0T)
    bnez t3, Vox_loop
    li t4, 1
    bne s1, t4, Vox_loop
    nop
    sw t4, %lo(L_G0T)
    lbu t3, SNESVOX_V_FLAGS(k0)
    andi t3, t3, SNESVOX_VF_PMOD
    bnez t3, Vox_loop
    sh zero, %lo(REC + SNESVOX_R_SEG + SNESVOX_S_G0)
    lhu t3, SNESVOX_V_GAIN(k0)
    b Vox_loop
    sh t3, %lo(REC + SNESVOX_R_SEG + SNESVOX_S_G0)

Vox_round_end:
    lbu t5, SNESVOX_V_FLAGS(k0)
    andi t5, t5, SNESVOX_VF_PMOD
    lw t3, %lo(L_KON)
    bnez t3, 1f
    nop
    sb s2, SNESVOX_S_TO(k1)
    lbu t3, SNESVOX_S_WRAPS(k1)
    sll t3, t3, 16
    lhu t4, SNESVOX_V_COUNTER(k0)
    addu t3, t3, t4
    sw t3, SNESVOX_S_UEND(k1)
    lhu t4, SNESVOX_V_GAIN(k0)
    bnez t5, 1f
    sh zero, SNESVOX_S_G1(k1)
    sh t4, SNESVOX_S_G1(k1)
1:  sltu t5, zero, t5
    sb t5, %lo(REC + SNESVOX_R_UNTRACKED)
    lhu t4, SNESVOX_V_GAIN(k0)
    srl t4, t4, 4
    sb t4, %lo(REC + SNESVOX_R_ENVX)
    lbu t4, %lo(STATE + SNESVOX_G_ENDX)
    and t4, t4, a3
    sltu t4, zero, t4
    sb t4, %lo(REC + SNESVOX_R_ENDX)
    # The record out: (round * 8 + voice) * 528
    lw t3, %lo(L_R)
    lw t4, %lo(L_I)
    sll t3, t3, 3
    addu t3, t3, t4
    sll t4, t3, 9
    sll t3, t3, 4
    addu t3, t3, t4
    lw s0, %lo(PARAMS + SNESVOX_P_OUT)
    addu s0, s0, t3
    li s4, %lo(REC)
#ifndef RSPVOX_PROF_NOREC               /* (timing: the record not written) */
    jal DMAOut
#endif
    li t0, DMA_SIZE(SNESVOX_REC_SIZE, 1)
    andi t3, s2, 1
    xor s7, s7, t3
    lw t3, %lo(L_R)
    addiu t3, t3, 1
    sw t3, %lo(L_R)
    lhu t4, %lo(PARAMS + SNESVOX_P_NROUNDS)
    bne t3, t4, Vox_round
    # The voice is through the run: its key on for the next run.
    lbu t4, %lo(STATE + SNESVOX_G_KONNEXT)
    nor t5, a3, zero
    and t4, t4, t5
    lw t3, %lo(L_KON)
    beqz t3, 2f
    nop
    or t4, t4, a3
2:  sb t4, %lo(STATE + SNESVOX_G_KONNEXT)
    lw t3, %lo(L_I)
    addiu t3, t3, 1
    sw t3, %lo(L_I)
    li t4, 8
    bne t3, t4, Vox_voice
    # The run's DIR, FLG reset and parity (the last voice's: the same for every voice).
    lw t3, %lo(L_DIR)
    sh t3, %lo(STATE + SNESVOX_G_DIR)
    lw t3, %lo(L_RESET)
    sb t3, %lo(STATE + SNESVOX_G_RESET)
    sb s7, %lo(STATE + SNESVOX_G_ODD)
    lw s0, %lo(PARAMS + SNESVOX_P_STATE)
    li s4, %lo(STATE)
    jal DMAOut
    li t0, DMA_SIZE(SNESVOX_STATE_SIZE, 1)
    lw ra, %lo(RA_RUN)
    jr ra
    nop

# The stretch at k1, cleared.
Seg_clear:
    sw zero, 0(k1)                  # from, to, key on, blocks
    sw zero, SNESVOX_S_U0(k1)
    sw zero, SNESVOX_S_UEND(k1)
    sw zero, SNESVOX_S_G0(k1)       # g0, g1
    jr ra
    sb zero, SNESVOX_S_WRAPS(k1)

########################################################################
# The write at s3, as it concerns the voice (dsp_voices.c write).
########################################################################
Vox_write:
    lbu t3, 1(s3)                   # register
    lbu t4, 2(s3)                   # value
    lw t6, %lo(L_I)
    srl t5, t3, 4
    bne t5, t6, Vw_global
    andi t5, t3, 15
    sll t5, t5, 1
    lhu t5, %lo(JT_V)(t5)
    jr t5
    nop
Vw_pl:
    lhu t5, SNESVOX_V_PITCH(k0)
    andi t5, t5, 0x3f00
    or t5, t5, t4
    b Vw_global
    sh t5, SNESVOX_V_PITCH(k0)
Vw_ph:
    lhu t5, SNESVOX_V_PITCH(k0)
    andi t5, t5, 0x00ff
    sll t6, t4, 8
    or t5, t5, t6
    andi t5, t5, 0x3fff
    b Vw_global
    sh t5, SNESVOX_V_PITCH(k0)
Vw_srcn:
    b Vw_global
    sb t4, SNESVOX_V_SRCN(k0)
Vw_adsr1:
    andi t5, t4, 0xf
    sll t5, t5, 2
    lhu t5, %lo(RV + 2)(t5)         # rv[(val & 15) * 2 + 1]
    sh t5, SNESVOX_V_RATES + 0(k0)
    andi t5, t4, 0x70
    srl t5, t5, 2                   # ((val & 0x70) >> 4) * 2, in bytes * 2
    lhu t5, %lo(RV + 32)(t5)        # rv[... + 16]
    sh t5, SNESVOX_V_RATES + 2(k0)
    lbu t5, SNESVOX_V_FLAGS(k0)
    andi t5, t5, 0xff - SNESVOX_VF_USEGAIN
    andi t6, t4, 0x80
    bnez t6, 1f
    nop
    ori t5, t5, SNESVOX_VF_USEGAIN
1:  b Vw_global
    sb t5, SNESVOX_V_FLAGS(k0)
Vw_adsr2:
    andi t5, t4, 0x1f
    sll t5, t5, 1
    lhu t5, %lo(RV)(t5)
    sh t5, SNESVOX_V_RATES + 4(k0)
    srl t5, t4, 5
    addiu t5, t5, 1
    sll t5, t5, 8
    b Vw_global
    sh t5, SNESVOX_V_SUSTAIN(k0)
Vw_gain:
    lbu t5, SNESVOX_V_FLAGS(k0)
    andi t5, t5, 0xff - SNESVOX_VF_DIRECT
    andi t6, t4, 0x80
    bnez t6, 1f
    nop
    ori t5, t5, SNESVOX_VF_DIRECT
    sb t5, SNESVOX_V_FLAGS(k0)
    andi t5, t4, 0x7f
    sll t5, t5, 4
    b Vw_global
    sh t5, SNESVOX_V_GAINVAL(k0)
1:  sb t5, SNESVOX_V_FLAGS(k0)
    andi t5, t4, 0x60
    srl t5, t5, 5
    sb t5, SNESVOX_V_GAINMODE(k0)
    andi t5, t4, 0x1f
    sll t5, t5, 1
    lhu t5, %lo(RV)(t5)
    sh t5, SNESVOX_V_RATES + 6(k0)
Vw_global:
    lw t6, %lo(L_I)
    srlv t7, t4, t6
    andi t7, t7, 1                  # the voice's bit of the value
    li t5, 0x4c
    beq t3, t5, Vw_kon
    li t5, 0x5c
    beq t3, t5, Vw_kof
    li t5, 0x7c
    beq t3, t5, Vw_endx
    li t5, 0x2d
    beq t3, t5, Vw_pmon
    li t5, 0x5d
    beq t3, t5, Vw_dir
    li t5, 0x6c
    beq t3, t5, Vw_flg
    srl t5, t4, 7                   # (Vw_flg's)
    jr ra
    nop
Vw_kon:
    lbu t5, SNESVOX_V_FLAGS(k0)
    andi t5, t5, 0xff - SNESVOX_VF_KEYON
    or t5, t5, t7                   # (SNESVOX_VF_KEYON is 1)
    jr ra
    sb t5, SNESVOX_V_FLAGS(k0)
Vw_kof:
    lbu t5, SNESVOX_V_FLAGS(k0)
    andi t5, t5, 0xff - SNESVOX_VF_KEYOFF
    sll t7, t7, 1                   # (SNESVOX_VF_KEYOFF is 2)
    or t5, t5, t7
    jr ra
    sb t5, SNESVOX_V_FLAGS(k0)
Vw_endx:
    lbu t5, %lo(STATE + SNESVOX_G_ENDX)
    nor t6, a3, zero
    and t5, t5, t6
    jr ra
    sb t5, %lo(STATE + SNESVOX_G_ENDX)
Vw_pmon:
    sltu t5, zero, t6               # (not voice 0)
    and t5, t5, t7
    beqz t5, 1f
    lbu t5, SNESVOX_V_FLAGS(k0)
    ori t5, t5, SNESVOX_VF_PMOD
    sb t5, SNESVOX_V_FLAGS(k0)
1:  jr ra
    nop
Vw_dir:
    sll t5, t4, 8
    jr ra
    sw t5, %lo(L_DIR)
Vw_flg:
    jr ra
    sw t5, %lo(L_RESET)

########################################################################
# Sample s1 of the voice (dsp_voices.c sample).
########################################################################
Vox_sample:
    sw ra, %lo(RA_SAMPLE)
    lhu t3, SNESVOX_V_COUNTER(k0)
    lhu t4, SNESVOX_V_PITCH(k0)
    sw t3, %lo(L_CB)
    lhu t5, SNESVOX_V_GAIN(k0)
    sw t5, %lo(L_GB)
    addu t5, t3, t4
    sw t5, %lo(L_NC)
    sw zero, %lo(L_KONF)
    srl t5, t5, 16
    beqz t5, 1f
    nop
    jal Vox_decode
    nop
1:  lw t5, %lo(L_NC)
    sh t5, SNESVOX_V_COUNTER(k0)
    addu t3, s1, s7
    andi t3, t3, 1
    bnez t3, Vs_keys_done           # (odd)
    lbu t3, SNESVOX_V_FLAGS(k0)
    andi t4, t3, SNESVOX_VF_KEYOFF
    beqz t4, 2f
    andi t4, t3, SNESVOX_VF_KEYON
    li t4, 4
    b Vs_keys_done
    sb t4, SNESVOX_V_STATE(k0)
2:  beqz t4, Vs_keys_done
    # Key on.
    andi t3, t3, 0xff - SNESVOX_VF_KEYON
    sb t3, SNESVOX_V_FLAGS(k0)
    sb zero, SNESVOX_V_PREVFLAGS(k0)
    lbu t3, SNESVOX_V_SRCN(k0)
    sll t3, t3, 2
    lw a0, %lo(L_DIR)
    addu a0, a0, t3
    andi a0, a0, 0xffff
    li a1, 2
    jal Vox_read
    addu a2, s6, s1
    lbu t3, %lo(ROUT + 0)
    lbu t4, %lo(ROUT + 1)
    sll t4, t4, 8
    or t3, t3, t4
    sh t3, SNESVOX_V_OFFSET(k0)
    sh zero, SNESVOX_V_GAIN(k0)
    sb zero, SNESVOX_V_STATE(k0)
    lhu t3, SNESVOX_V_PITCH(k0)
    sll t3, t3, 2
    subu t3, zero, t3
    sh t3, SNESVOX_V_COUNTER(k0)
    # The stretch ends before this sample.
    lbu t3, SNESVOX_S_WRAPS(k1)
    lw t4, %lo(L_NC)
    srl t4, t4, 16                  # (it wrapped on this sample)
    sltu t5, zero, t3
    and t5, t5, t4
    subu t3, t3, t5
    sb t3, SNESVOX_S_WRAPS(k1)
    sb s1, SNESVOX_S_TO(k1)
    sll t3, t3, 16
    lw t4, %lo(L_CB)
    addu t3, t3, t4
    sw t3, SNESVOX_S_UEND(k1)
    lw t4, %lo(L_GB)
    sh t4, SNESVOX_S_G1(k1)
    li t3, 1
    sw t3, %lo(L_KONF)
    lbu t3, %lo(STATE + SNESVOX_G_ENDX)
    nor t4, a3, zero
    and t3, t3, t4
    sb t3, %lo(STATE + SNESVOX_G_ENDX)
Vs_keys_done:
    lw t3, %lo(L_RESET)
    beqz t3, 4f
    li t4, 4
    sb t4, SNESVOX_V_STATE(k0)
    sh zero, SNESVOX_V_GAIN(k0)
4:  jal Env_tick
    move a1, k0
    lw t3, %lo(L_KONF)
    beqz t3, Vs_done
    addiu t4, s1, 1
    sltu t5, t4, s2
    bnez t5, 5f
    lbu t5, %lo(REC + SNESVOX_R_NSEG)
    li t3, 1                        # on the round's last sample: the next round starts with it
    b Vs_done
    sw t3, %lo(L_KON)
5:  li t6, SNESVOX_SEGS
    bne t5, t6, 6f
    addiu t5, t5, 1
    li t3, 1
    b Vs_done
    sb t3, %lo(REC + SNESVOX_R_OVER)
6:  sb t5, %lo(REC + SNESVOX_R_NSEG)
    jal Seg_clear
    addiu k1, k1, SNESVOX_S_SIZE
    addiu t4, s1, 1
    sb t4, SNESVOX_S_FROM(k1)
    sb t4, SNESVOX_S_TO(k1)
    li t3, 1
    sb t3, SNESVOX_S_KEYON(k1)
    lhu t3, SNESVOX_V_COUNTER(k0)
    sw t3, SNESVOX_S_U0(k1)
    jal Gain_after
    addiu a0, s1, 1
    sh v0, SNESVOX_S_G0(k1)
Vs_done:
    lw ra, %lo(RA_SAMPLE)
    jr ra
    nop

########################################################################
# The block decoded on sample s1 (dsp_voices.c decode).
########################################################################
Vox_decode:
    sw ra, %lo(RA_DECODE)
    lbu t3, SNESVOX_V_PREVFLAGS(k0)
    andi t4, t3, 1
    beqz t4, 1f                     # (1 or 3: the loop)
    lbu t4, SNESVOX_V_SRCN(k0)
    sll t4, t4, 2
    lw a0, %lo(L_DIR)
    addu a0, a0, t4
    addiu a0, a0, 2
    andi a0, a0, 0xffff
    li a1, 2
    jal Vox_read
    addu a2, s6, s1
    lbu t3, %lo(ROUT + 0)
    lbu t4, %lo(ROUT + 1)
    sll t4, t4, 8
    or t3, t3, t4
    sh t3, SNESVOX_V_OFFSET(k0)
    lbu t3, SNESVOX_V_PREVFLAGS(k0)
    li t4, 1
    bne t3, t4, 2f
    li t4, 4
    sb t4, SNESVOX_V_STATE(k0)      # end without a loop: release, gain 0
    sh zero, SNESVOX_V_GAIN(k0)
2:  lbu t3, %lo(STATE + SNESVOX_G_ENDX)
    or t3, t3, a3
    sb t3, %lo(STATE + SNESVOX_G_ENDX)
1:  lhu a0, SNESVOX_V_OFFSET(k0)
    li a1, 9
    jal Vox_read
    addu a2, s6, s1
    lbu t3, SNESVOX_S_NBLOCKS(k1)
    sltiu t4, t3, SNESVOX_BLOCKS
    bnez t4, 3f
    sll t5, t3, 1
    li t4, 1
    b 5f
    sb t4, %lo(REC + SNESVOX_R_OVER)
3:  addu t4, t5, k1
    lhu t5, SNESVOX_V_OFFSET(k0)
    sh t5, SNESVOX_S_BLOCKS(t4)
    sll t4, t3, 3
    addu t4, t4, t3
    addu t4, t4, k1                 # + 9 * block
    li t5, %lo(ROUT)
#ifdef RSPVOX_PROF_NODATA              /* (timing: the bytes not copied) */
    li t6, 1
#else
    li t6, 9
#endif
4:  lbu t7, 0(t5)
    sb t7, SNESVOX_S_DATA(t4)
    addiu t5, t5, 1
    addiu t6, t6, -1
    bnez t6, 4b
    addiu t4, t4, 1
    addiu t3, t3, 1
    sb t3, SNESVOX_S_NBLOCKS(k1)
    lbu t3, SNESVOX_S_WRAPS(k1)
    addiu t3, t3, 1
    sb t3, SNESVOX_S_WRAPS(k1)
5:  lbu t3, %lo(ROUT + 0)
    andi t3, t3, 3
    sb t3, SNESVOX_V_PREVFLAGS(k0)
    lhu t3, SNESVOX_V_OFFSET(k0)
    addiu t3, t3, 9
    sh t3, SNESVOX_V_OFFSET(k0)
    lw ra, %lo(RA_DECODE)
    jr ra
    nop

########################################################################
# Sound RAM as the chip read it at sample a2: a1 bytes (up to 9) from
# a0 to ROUT. By DMA (sound RAM is followed by its bytes 0-15 again),
# then, if the ledger holds anything, each byte whose page changed after
# a2 through the ledger. Keeps a0-a2.
########################################################################
Vox_read:
#ifdef RSPVOX_PROF_NOREAD              /* (timing: nothing read) */
    jr ra
    nop
#endif
    sw ra, %lo(RA_READ)
    # From the window of sound RAM if it holds [a0, a0 + a1), else a new
    # window of 64 bytes from a0 rounded down to 8. (The window is the
    # memory as it is now; the ledger is looked at below in either case.)
    lw t3, %lo(L_WIN)
    subu t3, a0, t3                 # a0 - the window's start
    addu t4, t3, a1
    sltiu t4, t4, RBUF_WIN + 1
    beqz t4, 1f
    nop
    bgez t3, 2f
    nop
1:  srl t3, a0, 3
    sll t3, t3, 3
    sw t3, %lo(L_WIN)
    lw s0, %lo(PARAMS + SNESVOX_P_ARAM)
    addu s0, s0, t3
    li s4, %lo(RBUF)
    jal DMAIn
    li t0, DMA_SIZE(RBUF_WIN, 1)
    lw t3, %lo(L_WIN)
    subu t3, a0, t3
2:  addiu t3, t3, %lo(RBUF)
    li t4, %lo(ROUT)
    move t5, a1
3:  lbu t6, 0(t3)
    sb t6, 0(t4)
    addiu t3, t3, 1
    addiu t5, t5, -1
    bnez t5, 3b
    addiu t4, t4, 1
    lw t3, %lo(PARAMS + SNESVOX_P_LHEAD)
#if RSPVOX_PLANT == 2                 /* (a deliberate error for the test: the ledger not read) */
    move t4, t3
#else
    lw t4, %lo(PARAMS + SNESVOX_P_LTAIL)
#endif
    beq t3, t4, Vr_done
    li v1, 0                        # the byte
Vr_byte:
    addu t8, a0, v1
    andi t8, t8, 0xffff             # its address
    srl t9, t8, 8                   # its page
    lw t3, %lo(L_PAGE)
    beq t3, t9, 2f
    sw t9, %lo(L_PAGE)
    lw s0, %lo(PARAMS + SNESVOX_P_NEWEST)
    sll t3, t9, 2
    addu s0, s0, t3
    li s4, %lo(NBUF)
    jal DMAIn
    li t0, DMA_SIZE(8, 1)
    lw t3, 0(s4)
    sw t3, %lo(L_NEW)
2:  lw t3, %lo(L_NEW)
    subu t3, t3, a2
    blez t3, 3f                     # not changed after a2
    nop
    jal Vox_scan
    nop
    bltz v0, 3f
    li t3, %lo(ROUT)
    addu t3, t3, v1
    sb v0, 0(t3)
3:  addiu v1, v1, 1
    bne v1, a1, Vr_byte
    nop
Vr_done:
    lw ra, %lo(RA_READ)
    jr ra
    nop

# The old byte of the oldest ledger entry for address t8 with a sample
# after a2, or -1 (v0). Keeps a0-a2, v1, t8.
Vox_scan:
    move t9, ra
    lw t3, %lo(PARAMS + SNESVOX_P_LHEAD)
Vsc_chunk:
    lw t4, %lo(PARAMS + SNESVOX_P_LTAIL)
    beq t3, t4, Vsc_none
    subu t5, t4, t3                 # entries left
    lw t6, %lo(PARAMS + SNESVOX_P_LMASK)
    and t7, t3, t6                  # where in the ring
    addiu t6, t6, 1
    subu t6, t6, t7                 # to the ring's end
    sltu t4, t6, t5
    beqz t4, 1f
    nop
    move t5, t6
1:  sltiu t4, t5, 17
    bnez t4, 2f
    nop
    li t5, 16
2:  lw s0, %lo(PARAMS + SNESVOX_P_LED)
    sll t7, t7, 3
    addu s0, s0, t7
    sll t0, t5, 3
    addiu t0, t0, -1
    jal DMAIn
    li s4, %lo(LBUF)
    li t6, %lo(LBUF)
    addu t3, t3, t5                 # (past this chunk)
3:  lhu t7, 4(t6)
    bne t7, t8, 4f
    lw t7, 0(t6)
    subu t7, t7, a2
    blez t7, 4f
    lbu v0, 6(t6)
    jr t9
    nop
4:  addiu t5, t5, -1
    bnez t5, 3b
    addiu t6, t6, 8
    b Vsc_chunk
    nop
Vsc_none:
    jr t9
    li v0, -1

########################################################################
# The envelope (dsp_voices.c env_gain, env_tick, env_advance) of the
# voice at a1. Env_gain: t5 = live gain. They use t3-t7.
########################################################################
Env_gain:
    lbu t3, SNESVOX_V_STATE(a1)
    lhu t4, SNESVOX_V_GAIN(a1)
    li t6, 4
    bne t3, t6, 1f
    nop
    addiu t4, t4, -8                # release: 8 a step down to 0
    bgez t4, 2f
    nop
    li t4, 0
2:  jr ra
    sh t4, SNESVOX_V_GAIN(a1)
1:  beqz t5, Eg_adsr
    lbu t6, SNESVOX_V_GAINMODE(a1)
    beqz t6, Eg_dec
    li t7, 1
    beq t6, t7, Eg_exp
    li t7, 2
    beq t6, t7, Eg_inc
    sltiu t7, t4, 0x600             # bent line
    addiu t4, t4, 8
    beqz t7, Eg_clamp
    nop
    b Eg_clamp
    addiu t4, t4, 24
Eg_dec:
    addiu t4, t4, -32
    bgez t4, Eg_trans
    nop
    b Eg_trans
    li t4, 0
Eg_exp:
    addiu t7, t4, -1
    sra t7, t7, 8
    addiu t7, t7, 1
    b Eg_trans
    subu t4, t4, t7
Eg_inc:
    addiu t4, t4, 32
Eg_clamp:
    sltiu t7, t4, 0x800
    bnez t7, Eg_trans
    nop
    b Eg_trans
    li t4, 0x7ff
Eg_adsr:
    bnez t3, Eg_exp                 # decay, sustain
    lhu t7, SNESVOX_V_RATES + 0(a1)  # attack
    li t6, 1
    bne t7, t6, Eg_clamp
    addiu t4, t4, 32
    b Eg_clamp
    addiu t4, t4, 1024 - 32
Eg_trans:
    bnez t3, 4f
    sltiu t7, t4, 0x7e0
    bnez t7, 5f
    li t6, 1
    b 5f
    sb t6, SNESVOX_V_STATE(a1)      # attack ends (the gain is at most 0x7ff here)
4:  li t6, 1
    bne t3, t6, 5f
    lhu t7, SNESVOX_V_SUSTAIN(a1)
    sltu t7, t4, t7
    beqz t7, 5f
    li t6, 2
    sb t6, SNESVOX_V_STATE(a1)
5:  jr ra
    sh t4, SNESVOX_V_GAIN(a1)

Env_tick:
    lbu t3, SNESVOX_V_STATE(a1)
    li t4, 4
    beq t3, t4, Env_gain            # (releasing: t5 = 0 below, in the delay slot)
    li t5, 0
    lbu t7, SNESVOX_V_FLAGS(a1)
    andi t5, t7, SNESVOX_VF_USEGAIN
    sltu t5, zero, t5               # live gain
    beqz t5, 1f
    andi t6, t7, SNESVOX_VF_DIRECT
    beqz t6, 2f
    nop
    lhu t4, SNESVOX_V_GAINVAL(a1)   # direct gain
    jr ra
    sh t4, SNESVOX_V_GAIN(a1)
2:  b 3f
    lhu t6, SNESVOX_V_RATES + 6(a1)
1:  sltiu t6, t3, 3
    bnez t6, 4f
    move t6, t3
    li t6, 2
4:  sll t6, t6, 1
    addu t6, t6, a1
    lhu t6, SNESVOX_V_RATES(t6)
3:  beqz t6, 5f                     # rate 0: still
    lhu t4, SNESVOX_V_RATECTR(a1)
    addiu t4, t4, 1
    sltu t7, t4, t6
    bnez t7, 5f
    sh t4, SNESVOX_V_RATECTR(a1)    # (the rate not reached: the counter goes on)
    j Env_gain
    sh zero, SNESVOX_V_RATECTR(a1)
5:  jr ra
    nop

# Samples [a0, a2) of the envelope (env_advance). Keeps a1, a2; a0 moves.
Env_advance:
    lbu t3, SNESVOX_V_FLAGS(a1)
    andi t3, t3, SNESVOX_VF_PMOD
    bnez t3, Ea_ret
    sw ra, %lo(RA_ADV)
Ea_loop:
    sltu t3, a0, a2
    beqz t3, Ea_done
    lw t3, %lo(L_RESET)
    beqz t3, 1f
    li t4, 4
    sb t4, SNESVOX_V_STATE(a1)
    b Ea_done
    sh zero, SNESVOX_V_GAIN(a1)
1:  lbu t3, SNESVOX_V_FLAGS(a1)
    andi t3, t3, SNESVOX_VF_KEYOFF
    beqz t3, 2f
    lbu t4, SNESVOX_V_STATE(a1)
    li t5, 4
    beq t4, t5, 2f
    addu t3, a0, s7                 # key off held, not released yet: a sample at a time
    andi t3, t3, 1
    bnez t3, 11f
    nop
    sb t5, SNESVOX_V_STATE(a1)      # (an even sample: release)
11: jal Env_tick
    nop
    b Ea_loop
    addiu a0, a0, 1
2:  li t5, 4
    bne t4, t5, 3f
    lhu t5, SNESVOX_V_GAIN(a1)
    beqz t5, Ea_done                # release at 0
    subu t6, a2, a0                 # n
    addiu t7, t5, 7
    srl t7, t7, 3                   # the steps to 0
    sltu t3, t7, t6
    bnez t3, 12f
    nop
    move t7, t6
#if RSPVOX_PLANT == 1                 /* (a deliberate error for the test: release by 4 a sample) */
12: sll t3, t7, 2
#else
12: sll t3, t7, 3
#endif
    subu t5, t5, t3
    bgez t5, 13f
    nop
    li t5, 0
13: sh t5, SNESVOX_V_GAIN(a1)
    b Ea_loop
    addu a0, a0, t7
3:  lbu t3, SNESVOX_V_FLAGS(a1)
    andi t5, t3, SNESVOX_VF_USEGAIN
    beqz t5, 4f
    andi t6, t3, SNESVOX_VF_DIRECT
    beqz t6, 5f
    nop
    lhu t5, SNESVOX_V_GAINVAL(a1)   # direct gain
    b Ea_done
    sh t5, SNESVOX_V_GAIN(a1)
5:  b 6f
    lhu t6, SNESVOX_V_RATES + 6(a1)
4:  sltiu t6, t4, 3
    bnez t6, 7f
    move t6, t4
    li t6, 2
7:  sll t6, t6, 1
    addu t6, t6, a1
    lhu t6, SNESVOX_V_RATES(t6)
6:  beqz t6, Ea_done                # rate 0
    lhu t7, SNESVOX_V_RATECTR(a1)
    addiu t3, t7, 1
    sltu t3, t3, t6
    beqz t3, 8f                     # until = 1
    li t3, 1
    subu t3, t6, t7                 # until = rate - counter
8:  subu t4, a2, a0                 # n
    sltu t6, t4, t3
    beqz t6, 9f
    nop
    addu t7, t7, t4                 # not within the stretch: the counter moves on
    b Ea_done
    sh t7, SNESVOX_V_RATECTR(a1)
9:  sh zero, SNESVOX_V_RATECTR(a1)
    addu a0, a0, t3
    lbu t5, SNESVOX_V_FLAGS(a1)
    andi t5, t5, SNESVOX_VF_USEGAIN
    jal Env_gain
    sltu t5, zero, t5
    b Ea_loop
    nop
Ea_done:
    lw ra, %lo(RA_ADV)
Ea_ret:
    jr ra
    nop

# The envelope after sample a0's step, from here (gain_after): v0.
Gain_after:
    lbu t3, SNESVOX_V_FLAGS(k0)
    andi t3, t3, SNESVOX_VF_PMOD
    bnez t3, 2f
    li v0, 0
    sw ra, %lo(RA_GAFTER)
    li t3, 0
1:  addu t4, k0, t3
    lw t5, 0(t4)
    sw t5, %lo(TMPV)(t3)
    addiu t3, t3, 4
    sltiu t4, t3, SNESVOX_V_SIZE
    bnez t4, 1b
    li a1, %lo(TMPV)
    jal Env_advance
    addiu a2, a0, 1
    lhu v0, %lo(TMPV + SNESVOX_V_GAIN)
    lw ra, %lo(RA_GAFTER)
2:  jr ra
    nop
