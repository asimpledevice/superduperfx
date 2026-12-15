/* The S-DSP's voices on the RSP (rsp_snesvox.S): what a run reads from and
 * writes to RDRAM. The microcode must equal runner/src/snes/dsp_voices.c
 * (docs/n64/YELLOW_MIXER.md, "Voices on the RSP"). Big-endian, as the C
 * structs on the N64 lay them out. */
#ifndef SNESVOX_RSP_LAYOUT_H
#define SNESVOX_RSP_LAYOUT_H

#define SNESVOX_ROUND        32     /* samples a round (the last of a run may be shorter) */
#define SNESVOX_MAX_ROUNDS   64     /* rounds a run */
#define SNESVOX_MAX_WRITES   64     /* register writes a round */

/* A voice (DvVoice). */
#define SNESVOX_V_SIZE       32
#define SNESVOX_V_PITCH      0
#define SNESVOX_V_COUNTER    2
#define SNESVOX_V_OFFSET     4
#define SNESVOX_V_GAIN       6
#define SNESVOX_V_RATECTR    8
#define SNESVOX_V_SUSTAIN    10
#define SNESVOX_V_GAINVAL    12
#define SNESVOX_V_RATES      14     /* 4 halves: attack, decay, sustain, gain */
#define SNESVOX_V_SRCN       22     /* (byte) */
#define SNESVOX_V_PREVFLAGS  23
#define SNESVOX_V_STATE      24
#define SNESVOX_V_GAINMODE   25
#define SNESVOX_V_FLAGS      26     /* (byte) the bits below */
#define SNESVOX_VF_KEYON     1
#define SNESVOX_VF_KEYOFF    2
#define SNESVOX_VF_USEGAIN   4
#define SNESVOX_VF_DIRECT    8
#define SNESVOX_VF_PMOD      16

/* The state: the 8 voices, then these. */
#define SNESVOX_G_DIR        256    /* (half) */
#define SNESVOX_G_ENDX       258    /* (byte) */
#define SNESVOX_G_RESET      259
#define SNESVOX_G_ODD        260    /* 1: the run's first sample is odd */
#define SNESVOX_G_KONNEXT    261    /* voices whose key on fell on a round's last sample */
#define SNESVOX_STATE_SIZE   272

/* A run. */
#define SNESVOX_P_STATE      0      /* RDRAM: the state, read and written back */
#define SNESVOX_P_ARAM       4      /* RDRAM: sound RAM, with bytes 0-15 again after it */
#define SNESVOX_P_LED        8      /* RDRAM: the ledger's entries (8 bytes each: sample, address, old byte) */
#define SNESVOX_P_LHEAD      12     /* its entries [head, tail), a ring of mask + 1 */
#define SNESVOX_P_LTAIL      16
#define SNESVOX_P_LMASK      20
#define SNESVOX_P_NEWEST     24     /* RDRAM: each page's newest entry's sample (256 words) */
#define SNESVOX_P_WRITES     28     /* RDRAM: the run's register writes (4 bytes each: sample of the round, register, value, 0) */
#define SNESVOX_P_RIDX       32     /* RDRAM: the first write of each round (halves, rounds + 1 of them) */
#define SNESVOX_P_OUT        36     /* RDRAM: a record for each round and voice, round by round */
#define SNESVOX_P_S0         40     /* the run's first sample */
#define SNESVOX_P_NROUNDS    44     /* (half) */
#define SNESVOX_P_LASTN      46     /* (half) the last round's samples */
#define SNESVOX_PARAMS_SIZE  48

/* A record: what a round does with a voice (DspFeVoiceRound, without the
 * volumes and the noise and echo bits), and the voice's ENVX and ENDX bit
 * at the round's end. */
#define SNESVOX_SEGS         3
#define SNESVOX_BLOCKS       14
#define SNESVOX_R_NSEG       0      /* (bytes) */
#define SNESVOX_R_OVER       1
#define SNESVOX_R_UNTRACKED  2
#define SNESVOX_R_ENVX       3
#define SNESVOX_R_ENDX       4      /* the voice's ENDX bit (0 or 1) */
#define SNESVOX_R_SEG        8
#define SNESVOX_S_FROM       0      /* (bytes) */
#define SNESVOX_S_TO         1
#define SNESVOX_S_KEYON      2
#define SNESVOX_S_NBLOCKS    3
#define SNESVOX_S_U0         4      /* (words) */
#define SNESVOX_S_UEND       8
#define SNESVOX_S_G0         12     /* (halves) */
#define SNESVOX_S_G1         14
#define SNESVOX_S_BLOCKS     16     /* 14 halves */
#define SNESVOX_S_DATA       44     /* 14 x 9 bytes */
#define SNESVOX_S_WRAPS      170    /* (byte; the microcode's own count) */
#define SNESVOX_S_SIZE       172
#define SNESVOX_REC_SIZE     528    /* 8 + 3 x 172 = 524, to 16 */

#endif
