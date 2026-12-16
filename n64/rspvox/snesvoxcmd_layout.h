/* The converter (rsp_snesvoxcmd.S): the voices' records of a run made into
 * the mixer's rounds (n64/rspmix/snesmix_rsp_layout.h, MixCmd_Round), on
 * the RSP. What the CPU used to do (dsp_yellow_mix.c make_round, with a
 * stretch as one command: dsp_mix_command_whole). Its C reference is
 * snesvoxcmd_ref (snesvoxcmd_ref.h); the test ROM compares them. */
#ifndef SNESVOXCMD_LAYOUT_H
#define SNESVOXCMD_LAYOUT_H

#include "snesvox_rsp_layout.h"

/* A run (the command's argument: RDRAM address of this block). */
#define SNESVOXCMD_P_REC      0      /* RDRAM: the run's records (SNESVOX_REC_STRIDE each, round by round, voices 0-7) */
#define SNESVOXCMD_P_SLOTS    4      /* RDRAM: for each round, the RDRAM address of its mixer slot (words) */
#define SNESVOXCMD_P_VSTATE   8      /* RDRAM: the mixer's 8 voice states' RDRAM addresses (words) */
#define SNESVOXCMD_P_ROUNDS   12     /* RDRAM: for each round, what the CPU gives (below) */
#define SNESVOXCMD_P_NROUNDS  16     /* (half) */
#define SNESVOXCMD_PARAMS_SIZE 24

/* A round, from the CPU: the registers as the mixer needs them, the
 * header's other fields, and the round's output block as it goes. */
#define SNESVOXCMD_I_VOLL     0      /* 8 bytes: each voice's VOL (L) */
#define SNESVOXCMD_I_VOLR     8      /* 8 bytes: VOL (R) */
#define SNESVOXCMD_I_ECHO     16     /* (byte) EON */
#define SNESVOXCMD_I_NOISE    17     /* (byte) NON */
#define SNESVOXCMD_I_COUNT    18     /* (byte) the header's SNESMIX_R_COUNT */
#define SNESVOXCMD_I_POKEB    19     /* (byte) the header's SNESMIX_R_POKES (the stores themselves are put in the slot by the CPU) */
#define SNESVOXCMD_I_NOISEARG 20     /* (word) the header's SNESMIX_R_NOISE_ARG */
#define SNESVOXCMD_I_OUT      24     /* the output block (SNESMIX_OUT_SIZE) */
#define SNESVOXCMD_INFO_SIZE  176

/* The limits the CPU's rounds have (dsp_yellow_mix.h kYmixCmds, kYmixBlocks). */
#define SNESVOXCMD_MAX_CMDS   24
#define SNESVOXCMD_MAX_BLOCKS 80
/* The mixer's blocks a command, at most (SNESMIX_MAX_BLOCKS). */
#define SNESVOXCMD_CMD_BLOCKS 10

#endif
