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

/* Timing (RSPVOX_PROF): RCP clocks spent in regions, accumulated in PROF
 * (24-bit clock: the test takes differences mod 2^24) and written to the
 * run's first record at its end. Uses sp and fp. */
#ifdef RSPVOX_PROF
#define PSTART(k) mfc0 sp, COP0_DP_CLOCK; sw sp, %lo(PROF + 64 + 4 * (k));
#define PSTOP(k) mfc0 sp, COP0_DP_CLOCK; lw fp, %lo(PROF + 64 + 4 * (k)); subu sp, sp, fp; lw fp, %lo(PROF + 4 * (k)); addu fp, fp, sp; sw fp, %lo(PROF + 4 * (k));
#else
#define PSTART(k)
#define PSTOP(k)
#endif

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


    .bss
    .align 4
PARAMS:     .ds.b SNESVOX_PARAMS_SIZE
    .align 4
STATE:      .ds.b SNESVOX_STATE_SIZE
    .align 4
RIDX:       .ds.b 144
    .align 4
WBUF:       .ds.b SNESVOX_OP_SIZE * SNESVOX_MAX_OPS + 16
    .align 4
REC:        .ds.b SNESVOX_R_COPY + SNESVOX_COPY_SIZE * SNESVOX_MAX_COPY
    .align 4
    .align 3
#define RBUF_WIN 64
RBUF:       .ds.b RBUF_WIN
ROUT:       .ds.b 16
    .align 3
NBUF:       .ds.b 16
    .align 3
LBUF:       .ds.b 128
    .align 2
#ifdef RSPVOX_PROF
    .align 3
PROF:       .ds.b 128
#endif
L_I:        .ds.b 4     # the voice
L_R:        .ds.b 4     # the round
L_KON:      .ds.b 4     # a key on fell on the round's last sample: the next round starts with it
L_G0T:      .ds.b 4     # the first stretch's g0 taken
L_SREF:     .ds.b 4     # the counter L_CREF at sample L_SREF of the round (step: Vox_step)
L_CREF:     .ds.b 4
L_NW:       .ds.b 4     # the next block boundary's sample (from the round's start, maybe past it), the counter at it
L_CW:       .ds.b 4
L_OP:       .ds.b 4     # the step before a sample's writes
L_F:        .ds.b 4     # floor($FFFF / the step) (0: not known for it), and the step times it
L_PF:       .ds.b 4
L_CB:       .ds.b 4     # Vox_sample: the counter before the sample, the gain before, the new counter
L_GB:       .ds.b 4
L_NC:       .ds.b 4
L_KONF:     .ds.b 4
L_PAGE:     .ds.b 4     # Vox_read: the page whose newest sample is in L_NEW (-1: none)
L_NEW:      .ds.b 4
L_WIN:      .ds.b 4     # Vox_read: where in sound RAM the window starts (-0x10000: none)
L_WRAPS:    .ds.b 4     # the stretch's blocks decoded by the counter's wrap
L_NADR:     .ds.b 4     # the record's addresses and copies so far
L_NCOPY:    .ds.b 4
RA_RUN:     .ds.b 4
RA_SAMPLE:  .ds.b 4
RA_DECODE:  .ds.b 4
RA_READ:    .ds.b 4
RA_ADV:     .ds.b 4
RA_GAFTER:  .ds.b 4
RA_PG:      .ds.b 4
RA_CHG:     .ds.b 4
RA_SEEK:    .ds.b 4
RA_DIR:     .ds.b 4
L_OUTV:     .ds.b 4     # the next voice's first record, the next record
L_OUTP:     .ds.b 4
L_DST:      .ds.b 4     # Vox_read: where the bytes go
L_PTAIL:    .ds.b 4     # Pg_new: the ledger's tail after the page's newest entry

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
    lw t3, %lo(PARAMS + SNESVOX_P_OUT)
    sw t3, %lo(L_OUTV)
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
    sh t4, %lo(STATE + SNESVOX_G_LDIR)
    lbu t4, %lo(STATE + SNESVOX_G_RESET)
    sb t4, %lo(STATE + SNESVOX_G_LRESET)
    # The voice's operations' indexes, round by round (t3: the voice).
    lw s0, %lo(PARAMS + SNESVOX_P_RIDX)
    sll t5, t3, 7
    sll t6, t3, 4
    addu t5, t5, t6                 # i * 144 (2 * SNESVOX_RIDX_STRIDE)
    addu s0, s0, t5
    li s4, %lo(RIDX)
    jal DMAIn
    li t0, DMA_SIZE(2 * SNESVOX_RIDX_STRIDE, 1)
    lbu s7, %lo(STATE + SNESVOX_G_ODD)
    lbu t4, %lo(STATE + SNESVOX_G_KONNEXT)
    and t4, t4, a3
    sltu t4, zero, t4
    sw t4, %lo(L_KON)
    sw zero, %lo(L_R)
    lw t4, %lo(L_OUTV)              # (its records: round by round, 8 apart)
    sw t4, %lo(L_OUTP)
    addiu t4, t4, SNESVOX_REC_STRIDE
    sw t4, %lo(L_OUTV)
    lhu t5, SNESVOX_V_COUNTER(k0)
    jal Next_from
    move a0, zero

Vox_round:
    # (PSTART(1): no room)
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
    # This voice's operations for the round.
    sll t5, t3, 1
    lhu t6, %lo(RIDX)(t5)
    lhu t7, %lo(RIDX + 2)(t5)
    subu t7, t7, t6
    li s3, %lo(WBUF)
    beqz t7, 2f
    move s5, s3
    sll t6, t6, 3
    lw s0, %lo(PARAMS + SNESVOX_P_OPS)
    addu s0, s0, t6
    sll t7, t7, 3                   # (8 bytes each: s0 stays 8-aligned)
    addiu t0, t7, -1
    jal DMAIn
    li s4, %lo(WBUF)
    addu s5, s3, t7
2:
    # The record: one stretch, from the round's start (once the last one is out).
    jal DMAWaitIdle
    li k1, %lo(REC + SNESVOX_R_SEG)
    sw zero, %lo(L_NADR)
    sw zero, %lo(L_NCOPY)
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
    # A quiet round (no writes, no key on or key off to come, no
    # modulation, no reset): the chip's work only, by Vq.
    bne s3, s5, Vox_loop
    lbu t3, SNESVOX_S_KEYON(k1)
    bnez t3, Vox_loop
    lbu t3, %lo(STATE + SNESVOX_G_LRESET)
    bnez t3, Vox_loop
    lbu t3, SNESVOX_V_FLAGS(k0)
    andi t4, t3, SNESVOX_VF_PMOD | SNESVOX_VF_KEYON
    bnez t4, Vox_loop
    andi t4, t3, SNESVOX_VF_KEYOFF
    beqz t4, Vq
    lbu t4, SNESVOX_V_STATE(k0)
    li t5, 4
    beq t4, t5, Vq
    nop

    # (PSTOP(1))
Vox_loop:
    # The first stretch's envelope is the voice's after sample 0 (before
    # any write at sample 1).
    lw t3, %lo(L_G0T)
    bnez t3, 1f
    li t4, 1
    bne s1, t4, 1f
    nop
    sw t4, %lo(L_G0T)
    lbu t3, SNESVOX_V_FLAGS(k0)
    andi t3, t3, SNESVOX_VF_PMOD
    bnez t3, 0f
    move t4, zero
    lhu t4, SNESVOX_V_GAIN(k0)
0:  sh t4, %lo(REC + SNESVOX_R_SEG + SNESVOX_S_G0)
    # The writes before sample s1. If they change the counter's step (the
    # pitch, or modulation), the counter at s1 by the old step, and the
    # next block boundary by the new.
1:  beq s3, s5, 2f
    lbu t3, 0(s3)
    bne t3, s1, 2f
    nop
    jal Vox_step
    nop
    sw t6, %lo(L_OP)
11: lhu t4, SNESVOX_O_OFF(s3)       # (the operation: the half at STATE + OFF becomes (it & AND) | OR)
    lhu t5, SNESVOX_O_AND(s3)
    lhu t7, %lo(STATE)(t4)
    lhu t6, SNESVOX_O_OR(s3)
    and t7, t7, t5
    or t7, t7, t6
    sh t7, %lo(STATE)(t4)
    addiu s3, s3, SNESVOX_OP_SIZE
    beq s3, s5, 12f
    lbu t3, 0(s3)
    beq t3, s1, 11b
    nop
12: jal Vox_step
    lw t7, %lo(L_OP)
    beq t6, t7, 2f
    nop
    lw t3, %lo(L_NW)
    lw t5, %lo(L_CW)
    beq t3, s1, 13f
    move t6, t7
    jal Cnow
    move a0, s1
13: sh t5, SNESVOX_V_COUNTER(k0)
    jal Next_from
    move a0, s1
2:  beq s1, s2, Vox_round_end
    # The next event: the round's end, a write, a key on's sample, the
    # next block boundary (L_NW), sample 1 (for the first
    # stretch's envelope).
    move t8, s2
    lw t3, %lo(L_G0T)
    bnez t3, 21f
    nop
    li t8, 1                        # (s1 is 0)
21: beq s3, s5, 3f
    lbu t3, 0(s3)
    sltu t4, t3, t8
    beqz t4, 3f
    nop
    move t8, t3
3:  lbu t3, SNESVOX_V_FLAGS(k0)
    andi t4, t3, SNESVOX_VF_PMOD | SNESVOX_VF_KEYON | SNESVOX_VF_KEYOFF
    li t6, SNESVOX_VF_KEYON
    bne t4, t6, 4f
    nop
    move t8, s1                     # (a key on to come: sample by sample to its even one)
4:  lw t3, %lo(L_NW)
    sltu t4, t3, t8
    beqz t4, 5f
    nop
    move t8, t3
5:  beq t8, s1, 9f                 # (the event is on s1: a boundary or a key on's)
    move a0, s1
    move a1, k0
    jal Env_advance                 # the envelope to the event, then its sample at the loop's top
    move a2, t8
    b Vox_loop
    move s1, t8
9:  # Sample s1 is a block boundary or a key on's: step it (never modulated).
    lw t3, %lo(L_NW)
    lw t5, %lo(L_CW)
    beq t3, s1, 91f
    lhu t6, SNESVOX_V_PITCH(k0)     # (the step: not modulated)
    jal Cnow
    move a0, s1
91: jal Vox_sample
    sh t5, SNESVOX_V_COUNTER(k0)
    lw t3, %lo(L_KONF)
    beqz t3, 92f
    lw t3, %lo(L_NW)
    addiu a0, s1, 1                 # a key on: the counter restarts
    jal Next_from
    lhu t5, SNESVOX_V_COUNTER(k0)
    b Vox_loop
    addiu s1, s1, 1
92: bne t3, s1, Vox_loop
    addiu s1, s1, 1
    j Wrap_next
    li ra, %lo(Vox_loop)            # (it returns to the loop)

########################################################################
# A quiet round: blocks on their boundaries, the envelope between.
########################################################################
Vq:
    lw t3, %lo(L_NW)
    bnez t3, Vq_g0
    nop
Vq_dec:                             # the block on s1
    jal Vox_decode
    nop
    jal Wrap_next
    nop
    bnez s1, Vq_loop
Vq_g0:                              # (s1 is 0) sample 0, then the first stretch's envelope
    move a0, zero
    move a1, k0
    jal Env_advance
    li a2, 1
    lhu t4, SNESVOX_V_GAIN(k0)
    sh t4, %lo(REC + SNESVOX_R_SEG + SNESVOX_S_G0)
    li s1, 1
Vq_loop:
    lw t8, %lo(L_NW)
    sltu t3, t8, s2
    bnez t3, 2f
    move a0, s1
    move t8, s2
2:  move a1, k0
    jal Env_advance
    move a2, t8
    beq t8, s2, Vox_round_end
    move s1, t8
    b Vq_dec
    nop

# The counter's step (t6): the pitch, or 0 if modulated (not tracked). Uses t3.
Vox_step:
    lbu t3, SNESVOX_V_FLAGS(k0)
    andi t3, t3, SNESVOX_VF_PMOD
    bnez t3, 1f
    move t6, zero
    lhu t6, SNESVOX_V_PITCH(k0)
1:  jr ra
    nop

# The counter at sample a0 (t5), by step t6, from L_CREF at L_SREF (a0 is
# no later than L_NW): step * (a0 - L_SREF) by shifts and adds (the RSP has
# no multiply; at most 32). Uses t3, t7, a0.
Cnow:
    lw t3, %lo(L_SREF)
    lw t5, %lo(L_CREF)
    beqz t6, 3f
    subu a0, a0, t3
    move t7, t6
1:  beqz a0, 3f
    andi t3, a0, 1
    beqz t3, 2f
    srl a0, a0, 1
    addu t5, t5, t7
2:  b 1b
    sll t7, t7, 1
3:  jr ra
    nop

# From counter t5, by step t6: t9, the most steps with counter + step * t9
# <= $FFFF (16 bits by halves: the RSP has no divide), and t5, the counter
# after them. Uses t3, t4, t7, v0.
Search16:
    li t9, 0
    li t4, 0x8000
    sll t7, t6, 15
1:  addu v0, t5, t7
    srl t3, v0, 16
    bnez t3, 2f
    nop
    move t5, v0
    addu t9, t9, t4
2:  srl t4, t4, 1
    bnez t4, 1b
    srl t7, t7, 1
    jr ra
    nop

# The next block boundary from counter t5 at sample a0: L_SREF, L_CREF,
# L_NW, L_CW. (A step of 0 puts it $FFFF samples on: past any run.)
Next_from:
    PSTART(3)
    sw ra, %lo(RA_SEEK)
    sw a0, %lo(L_SREF)
    jal Vox_step
    sw t5, %lo(L_CREF)
    jal Search16
    nop
    sw t5, %lo(L_CW)
    lw t3, %lo(L_SREF)
    addu t9, t9, t3
    sw t9, %lo(L_NW)
    jal Search16                    # floor($FFFF / step), and step times it
    move t5, zero
    sw t9, %lo(L_F)
    sw t5, %lo(L_PF)
    PSTOP(3)
    lw ra, %lo(RA_SEEK)
    jr ra
    nop

# After the block boundary L_NW (its step wrapped the counter, no key on):
# the next. The counter after it is below the step, so the steps to the
# next are floor($FFFF / step) (L_F, from Next_from) or one less. Uses t4-t8.
Wrap_next:
    lhu t6, SNESVOX_V_PITCH(k0)
    lw t5, %lo(L_CW)
    lw t8, %lo(L_NW)
    addu t5, t5, t6
    andi t5, t5, 0xffff             # the counter after the boundary's step
    addiu t8, t8, 1
    sw t8, %lo(L_SREF)
    lw t7, %lo(L_F)
    sw t5, %lo(L_CREF)
    lw t4, %lo(L_PF)
    addu t4, t5, t4
    srl t9, t4, 16                  # (past $FFFF: one less)
    beqz t9, 2f
    subu t7, t7, t9
    subu t4, t4, t6
2:  sw t4, %lo(L_CW)
    addu t8, t8, t7
    jr ra
    sw t8, %lo(L_NW)

Vox_round_end:
    jal Vox_step
    nop
    jal Cnow
    move a0, s2
    sh t5, SNESVOX_V_COUNTER(k0)
    sw zero, %lo(L_SREF)            # (the next round's start)
    sw t5, %lo(L_CREF)
    lw t3, %lo(L_NW)
    subu t3, t3, s2
    sw t3, %lo(L_NW)
    lbu t6, SNESVOX_V_FLAGS(k0)
    andi t6, t6, SNESVOX_VF_PMOD
    lw t3, %lo(L_KON)
    bnez t3, 1f
    nop
    sb s2, SNESVOX_S_TO(k1)
    lw t3, %lo(L_WRAPS)
    sll t3, t3, 16
    addu t3, t3, t5
    sw t3, SNESVOX_S_UEND(k1)
    lhu t4, SNESVOX_V_GAIN(k0)
    bnez t6, 1f
    sh zero, SNESVOX_S_G1(k1)
    sh t4, SNESVOX_S_G1(k1)
1:  sltu t6, zero, t6
    sb t6, %lo(REC + SNESVOX_R_UNTRACKED)
    lhu t4, SNESVOX_V_GAIN(k0)
    srl t4, t4, 4
    sb t4, %lo(REC + SNESVOX_R_ENVX)
    lbu t4, %lo(STATE + SNESVOX_G_ENDX)
    and t4, t4, a3
    sltu t4, zero, t4
    sb t4, %lo(REC + SNESVOX_R_ENDX)
    # The record out, as far as it is used, at (round * 8 + voice) * SNESVOX_REC_STRIDE:
    # to the copies' end if there are any, else to the addresses' end.
    lw t3, %lo(L_NADR)
    sb t3, %lo(REC + SNESVOX_R_NADR)
    sll t0, t3, 1
    addiu t0, t0, SNESVOX_R_ADR - 1
    lw t4, %lo(L_NCOPY)
    beqz t4, 2f
    sb t4, %lo(REC + SNESVOX_R_NCOPY)
    sll t4, t4, 4
    addiu t0, t4, SNESVOX_R_COPY - 1   # (16 a copy)
2:  ori t0, t0, 7                   # (the length less 1, to 8 bytes)
    lw s0, %lo(L_OUTP)
    addiu t3, s0, 8 * SNESVOX_REC_STRIDE
    sw t3, %lo(L_OUTP)
    PSTART(12)
#ifndef RSPVOX_PROF_NOREC               /* (timing: the record not written) */
    jal DMAOutAsync                 # (waited for when the next round writes its record)
#endif
    li s4, %lo(REC)
    PSTOP(12)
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
    subu t3, zero, t3
    and t3, t3, a3
    or t4, t4, t3
    sb t4, %lo(STATE + SNESVOX_G_KONNEXT)
    lw t3, %lo(L_I)
    addiu t3, t3, 1
    sw t3, %lo(L_I)
    li t4, 8
    bne t3, t4, Vox_voice
    # The run's DIR, FLG reset and parity (the last voice's: the same for every voice).
    lhu t3, %lo(STATE + SNESVOX_G_LDIR)
    sh t3, %lo(STATE + SNESVOX_G_DIR)
    lbu t3, %lo(STATE + SNESVOX_G_LRESET)
    sb t3, %lo(STATE + SNESVOX_G_RESET)
    sb s7, %lo(STATE + SNESVOX_G_ODD)
    lw s0, %lo(PARAMS + SNESVOX_P_STATE)
    li s4, %lo(STATE)
    jal DMAOut
    li t0, DMA_SIZE(SNESVOX_STATE_SIZE, 1)
#ifdef RSPVOX_PROF
    lw s0, %lo(PARAMS + SNESVOX_P_OUT)
    li s4, %lo(PROF)
    jal DMAOut
    li t0, DMA_SIZE(64, 1)
#endif
    # Tell the CPU, if it asked (the word it chose; 0: nothing).
    lw t1, %lo(PARAMS + SNESVOX_P_DONE)
    beqz t1, 1f
    lw ra, %lo(RA_RUN)
    RSPQ_MailboxPost t1, t0
1:  lw ra, %lo(RA_RUN)
    jr ra
    nop

# The stretch at k1, cleared.
Seg_clear:
    sw zero, 0(k1)                  # from, to, key on, blocks
    sw zero, SNESVOX_S_U0(k1)
    sw zero, SNESVOX_S_UEND(k1)
    sw zero, SNESVOX_S_G0(k1)       # g0, g1
    jr ra
    sw zero, %lo(L_WRAPS)

########################################################################
# Sample s1 of the voice (dsp_voices.c sample).
########################################################################
Vox_sample:
    PSTART(5)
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
    jal Dir_read
    li a0, 0
    sh zero, SNESVOX_V_GAIN(k0)
    sb zero, SNESVOX_V_STATE(k0)
    lhu t3, SNESVOX_V_PITCH(k0)
    sll t3, t3, 2
    subu t3, zero, t3
    sh t3, SNESVOX_V_COUNTER(k0)
    # The stretch ends before this sample.
    lw t3, %lo(L_WRAPS)
    lw t4, %lo(L_NC)
    srl t4, t4, 16                  # (it wrapped on this sample)
    sltu t5, zero, t3
    and t5, t5, t4
    subu t3, t3, t5
    sw t3, %lo(L_WRAPS)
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
    move a1, k0                     # the sample's envelope (and FLG's reset)
    move a0, s1
    jal Env_advance
    addiu a2, s1, 1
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
    jal Gain_after                  # (its g0)
    addiu a0, s1, 1
Vs_done:
    PSTOP(5)
    lw ra, %lo(RA_SAMPLE)
    jr ra
    nop

########################################################################
# The block decoded on sample s1 (dsp_voices.c decode).
########################################################################
Vox_decode:
    PSTART(6)
    sw ra, %lo(RA_DECODE)
    lbu t3, SNESVOX_V_PREVFLAGS(k0)
    andi t4, t3, 1
    beqz t4, 1f                     # (1 or 3: the loop)
    nop
    jal Dir_read
    li a0, 2
    lbu t3, SNESVOX_V_PREVFLAGS(k0)
    li t4, 1
    bne t3, t4, 2f
    li t4, 4
    sb t4, SNESVOX_V_STATE(k0)      # end without a loop: release, gain 0
    sh zero, SNESVOX_V_GAIN(k0)
2:  lbu t3, %lo(STATE + SNESVOX_G_ENDX)
    or t3, t3, a3
    sb t3, %lo(STATE + SNESVOX_G_ENDX)
1:  # The block: its 9 bytes as the chip read them, into the record's next
    # copy (the record's reader never reads sound RAM itself).
    lbu t3, SNESVOX_S_NBLOCKS(k1)
    lw t4, %lo(L_NCOPY)
    sltiu t5, t3, SNESVOX_BLOCKS
    beqz t5, 8f
    sltiu t5, t4, SNESVOX_MAX_COPY
    beqz t5, 8f
    addiu t3, t3, 1
    sb t3, SNESVOX_S_NBLOCKS(k1)
    addiu t5, t4, 1
    sw t5, %lo(L_NCOPY)
    lw t3, %lo(L_WRAPS)
    addiu t3, t3, 1
    sw t3, %lo(L_WRAPS)
    lw t3, %lo(L_NADR)              # the address
    sll t5, t3, 1
    lhu t6, SNESVOX_V_OFFSET(k0)
    sh t6, %lo(REC + SNESVOX_R_ADR)(t5)
    addiu t5, t3, 1
    sw t5, %lo(L_NADR)
    sll t4, t4, 4
    addiu t4, t4, %lo(REC + SNESVOX_R_COPY)   # + 16 * copy
    sb t3, 0(t4)                    # the block's index among the addresses
    b 9f
    addiu t4, t4, 1                 # (its bytes after it)
8:  li t3, 1                        # (more than the record holds: read, not kept)
    sb t3, %lo(REC + SNESVOX_R_OVER)
    li t4, %lo(ROUT)
9:  sw t4, %lo(L_DST)
    lhu a0, SNESVOX_V_OFFSET(k0)
    li a1, 9
    jal Vox_read
    addu a2, s6, s1
    lw t3, %lo(L_DST)
    lbu t3, 0(t3)                   # (its header)
    andi t3, t3, 3
    sb t3, SNESVOX_V_PREVFLAGS(k0)
    lhu t3, SNESVOX_V_OFFSET(k0)
    addiu t3, t3, 9
    sh t3, SNESVOX_V_OFFSET(k0)
    PSTOP(6)
    lw ra, %lo(RA_DECODE)
    jr ra
    nop

# The voice's offset from its directory entry, the half at a0 (0: the
# start, 2: the loop), as read at sample s1.
Dir_read:
    sw ra, %lo(RA_DIR)
    lbu t4, SNESVOX_V_SRCN(k0)
    lhu t3, %lo(STATE + SNESVOX_G_LDIR)
    sll t4, t4, 2
    addu a0, a0, t4
    addu a0, a0, t3
    andi a0, a0, 0xffff
    li a1, 2
    li t3, %lo(ROUT)
    sw t3, %lo(L_DST)
    jal Vox_read
    addu a2, s6, s1
    lbu t3, %lo(ROUT + 0)
    lbu t4, %lo(ROUT + 1)
    sll t4, t4, 8
    or t3, t3, t4
    lw ra, %lo(RA_DIR)
    jr ra
    sh t3, SNESVOX_V_OFFSET(k0)

########################################################################
# Sound RAM as the chip read it at sample a2: a1 bytes (up to 9) from
# a0 to ROUT. By DMA (sound RAM is followed by its bytes 0-15 again),
# then, if the ledger holds anything, each byte whose page changed after
# a2 through the ledger. Keeps a0-a2.
########################################################################
Vox_read:
    # (PSTART(7): no room)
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
    PSTART(9)
    li s4, %lo(RBUF)
    jal DMAIn
    li t0, DMA_SIZE(RBUF_WIN, 1)
    PSTOP(9)
    li t3, -1                       # (the pages' newest stores are read again: after these bytes)
    sw t3, %lo(L_PAGE)
    lw t3, %lo(L_WIN)
    subu t3, a0, t3
2:  addiu t3, t3, %lo(RBUF)
    lw t4, %lo(L_DST)
    lw t5, 0(t3)                    # (9 bytes whatever a1 is: the RSP's scalar loads and
    lw t6, 4(t3)                    #  stores need no alignment; ROUT and a copy have room)
    lbu t7, 8(t3)
    sw t5, 0(t4)
    sw t6, 4(t4)
    sb t7, 8(t4)
    # Then the ledger, read after the bytes (the CPU writes an entry, and
    # its page's newest store, before the byte can reach memory).
    jal Vox_changed
    li v1, 0                        # the byte
#if RSPVOX_PLANT == 2                 /* (a deliberate error for the test: the ledger not read) */
    move v0, zero
#endif
    beqz v0, Vr_done
    nop
Vr_byte:
    addu t8, a0, v1
    andi t8, t8, 0xffff             # its address
    jal Pg_new
    srl t9, t8, 4                   # its line
    blez t3, 3f                     # not changed after a2
    nop
    jal Vox_scan
    nop
    bltz v0, 3f
    lw t3, %lo(L_DST)
    addu t3, t3, v1
    sb v0, 0(t3)
3:  addiu v1, v1, 1
    bne v1, a1, Vr_byte
    nop
Vr_done:
    # (PSTOP(7))
    lw ra, %lo(RA_READ)
    jr ra
    nop

# Page t9's newest ledger entry's sample less a2 (t3; above 0: the page
# changed after a2). Uses t0-t3, s0, s4. Keeps the rest.
Pg_new:
    lw t3, %lo(L_PAGE)
    beq t3, t9, 1f
    sw t9, %lo(L_PAGE)
    sw ra, %lo(RA_PG)
    lw s0, %lo(PARAMS + SNESVOX_P_NEWEST)
    sll t3, t9, 3
    addu s0, s0, t3
    li s4, %lo(NBUF)
    jal DMAIn
    li t0, DMA_SIZE(8, 1)
    lw t3, 4(s4)
    sw t3, %lo(L_PTAIL)
    lw t3, 0(s4)
    sw t3, %lo(L_NEW)
    lw ra, %lo(RA_PG)
1:  lw t3, %lo(L_NEW)
    jr ra
    subu t3, t3, a2

# Did a line of the block at a0 change after sample a2 (v0: 1 or 0)?
Vox_changed:
    sw ra, %lo(RA_CHG)
    jal Pg_new
    srl t9, a0, 4
    move v0, t3
    addiu t9, a0, 8
    andi t9, t9, 0xffff
    jal Pg_new
    srl t9, t9, 4
    slt t4, zero, t3
    slt v0, zero, v0
    or v0, v0, t4                   # (either above 0)
    lw ra, %lo(RA_CHG)
    jr ra
    nop

# The old byte of the oldest ledger entry for address t8 with a sample
# after a2, or -1 (v0). Keeps a0-a2, v1, t8.
Vox_scan:
#ifdef RSPVOX_PROF                   /* (no room: the timing runs have no ledger) */
    jr ra
    li v0, -1
#else
    # From the line's newest entry down, in chunks of up to 16: only the
    # entries after a2 (the first one not after it ends the scan); the last
    # match is the oldest.
    move t9, ra
    lw t3, %lo(L_PTAIL)
    li v0, -1
Vsc_chunk:
    lw t4, %lo(PARAMS + SNESVOX_P_LHEAD)
    beq t3, t4, Vsc_done
    subu t5, t3, t4                 # entries left below
    sltiu t6, t5, 17
    bnez t6, 2f
    nop
    li t5, 16
2:  subu t3, t3, t5                 # this chunk: [t3, t3 + t5) (the ring's first 16 again after its end)
    lw t6, %lo(PARAMS + SNESVOX_P_LMASK)
    and t7, t3, t6
    lw s0, %lo(PARAMS + SNESVOX_P_LED)
    sll t7, t7, 3
    addu s0, s0, t7
    sll t0, t5, 3
    addiu t0, t0, -1
    jal DMAIn
    li s4, %lo(LBUF)
    sll t6, t5, 3
    addiu t6, t6, %lo(LBUF) - 8     # its newest
3:  lw t7, 0(t6)
    subu t7, t7, a2
    blez t7, Vsc_done               # not after a2: nor is any older one
    lhu t7, 4(t6)
    bne t7, t8, 4f
    addiu t5, t5, -1
    lbu v0, 6(t6)                   # (an older match overrides it)
4:  bnez t5, 3b
    addiu t6, t6, -8
    b Vsc_chunk
    nop
Vsc_done:
    jr t9
    nop
#endif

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

# Samples [a0, a2) of the envelope (env_advance). Keeps a1, a2; a0 moves.
Env_advance:
    PSTART(4)
    lbu t3, SNESVOX_V_FLAGS(a1)
    andi t3, t3, SNESVOX_VF_PMOD
    bnez t3, Ea_ret
    sw ra, %lo(RA_ADV)
    lhu t3, SNESVOX_V_GAIN(a1)
    bnez t3, Ea_loop
    lbu t3, SNESVOX_V_STATE(a1)
    li t4, 4
    beq t3, t4, Ea_ret              # (released at 0: nothing changes it; the delay slot is Ea_loop's first)
Ea_loop:
    sltu t3, a0, a2
Ea_loop1:
    beqz t3, Ea_ret0
    move v1, a2                     # (this pass's end)
    lbu t3, %lo(STATE + SNESVOX_G_LRESET)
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
    bnez t3, 2f
    addiu v1, a0, 1                 # (odd: one sample)
    sb t5, SNESVOX_V_STATE(a1)      # (even: release)
    move v1, a2
    lbu t4, SNESVOX_V_STATE(a1)
2:  li t5, 4
    bne t4, t5, 3f
    lhu t5, SNESVOX_V_GAIN(a1)
    beqz t5, Ea_done                # release at 0
    subu t6, v1, a0                 # n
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
8:  subu t4, v1, a0                 # n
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
    b Ea_loop1
    sltu t3, a0, a2
Ea_done:
    sltu t3, v1, a2                 # (a held key off's sample: on)
    bnez t3, Ea_loop
    move a0, v1
Ea_ret0:
    lw ra, %lo(RA_ADV)
Ea_ret:
    PSTOP(4)
    jr ra
    nop

# The envelope after sample a0's step, from here (gain_after), to the
# stretch at k1's g0 (the stretch after a key on; never modulated).
Gain_after:
#ifdef RSPVOX_PROF                   /* (no room: timing only) */
    jr ra
    nop
#else
    sw ra, %lo(RA_GAFTER)
    lhu t8, SNESVOX_V_GAIN(k0)      # (the fields the envelope changes, kept)
    lhu t9, SNESVOX_V_RATECTR(k0)
    lbu v0, SNESVOX_V_STATE(k0)
    move a1, k0
    jal Env_advance
    addiu a2, a0, 1
    lhu t3, SNESVOX_V_GAIN(k0)
    sh t3, SNESVOX_S_G0(k1)
    sh t8, SNESVOX_V_GAIN(k0)
    sh t9, SNESVOX_V_RATECTR(k0)
    sb v0, SNESVOX_V_STATE(k0)
    lw ra, %lo(RA_GAFTER)
    jr ra
    nop
#endif
