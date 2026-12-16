/* The S-DSP's voices on the RSP (rsp_snesvox.S): what a run reads from and
 * writes to RDRAM. The microcode must equal runner/src/snes/dsp_voices.c
 * (docs/n64/YELLOW_MIXER.md, "Voices on the RSP"). Big-endian, as the C
 * structs on the N64 lay them out. */
#ifndef SNESVOX_RSP_LAYOUT_H
#define SNESVOX_RSP_LAYOUT_H

#define SNESVOX_ROUND        32     /* samples a round (the last of a run may be shorter) */
#define SNESVOX_MAX_ROUNDS   64     /* rounds a run (SNESVOX_RIDX_STRIDE - 8, to keep room) */
#define SNESVOX_MAX_OPS      64     /* operations a voice and a round */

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
#define SNESVOX_G_LDIR       262    /* (half) DIR, and below FLG's reset, as the voice being run has them (operations write them) */
#define SNESVOX_G_LRESET     264    /* (byte) */
#define SNESVOX_STATE_SIZE   272

/* A run. */
#define SNESVOX_P_STATE      0      /* RDRAM: the state, read and written back */
#define SNESVOX_P_ARAM       4      /* RDRAM: sound RAM, with bytes 0-15 again after it */
#define SNESVOX_P_LED        8      /* RDRAM: the ledger's entries (8 bytes each: sample, address, old byte) */
#define SNESVOX_P_LHEAD      12     /* its entries from head, a ring of mask + 1 whose first 16 entries are again after its end (each page's end: P_NEWEST) */
#define SNESVOX_P_DONE       16     /* a word for the mailbox at the run's end (0: none; red.h) */
#define SNESVOX_P_LMASK      20
#define SNESVOX_P_NEWEST     24     /* RDRAM: each 16-byte line's newest entry's sample and the ledger's tail just after it (4096 pairs; read after the bytes) */
#define SNESVOX_P_OPS        28     /* RDRAM: the run's operations (below), voice by voice, round by round */
#define SNESVOX_P_RIDX       32     /* RDRAM: each voice's first operation of each round: halves, SNESVOX_RIDX_STRIDE a voice, rounds + 1 of them */
#define SNESVOX_P_OUT        36     /* RDRAM: a record for each round and voice, round by round */
#define SNESVOX_P_S0         40     /* the run's first sample */
#define SNESVOX_P_NROUNDS    44     /* (half) */
#define SNESVOX_P_LASTN      46     /* (half) the last round's samples */
#define SNESVOX_PARAMS_SIZE  48

/* An operation: a register write, as it concerns one voice (the CPU makes
 * them: snesvox_ops.c). Before sample S of the round, the half or byte at
 * STATE + OFF becomes (it & AND) | OR. */
#define SNESVOX_O_S          0      /* (byte) */
#define SNESVOX_O_BYTE       1      /* (byte) unused: 0 (snesvox_ops makes byte writes halves) */
#define SNESVOX_O_OFF        2      /* (half) */
#define SNESVOX_O_AND        4      /* (half) */
#define SNESVOX_O_OR         6      /* (half) */
#define SNESVOX_OP_SIZE      8
#define SNESVOX_RIDX_STRIDE  72     /* halves: SNESVOX_MAX_ROUNDS + 1, to 8 bytes */

/* A record: what a round does with a voice (DspFeVoiceRound, without the
 * volumes and the noise and echo bits, and with the blocks' addresses,
 * not their bytes), and the voice's ENVX and ENDX bit at the round's end.
 * In a slot of SNESVOX_REC_STRIDE bytes, written only as far as it is
 * used: the header and the three stretches (only the first nseg mean
 * anything), the blocks' addresses for all the stretches in order (each
 * stretch's nblocks of them), and, if there are any, the copies. A block is copied, with its 9 bytes,
 * only if the ledger says its page changed after the sample it was
 * decoded on: for the others, sound RAM holds its bytes. */
#define SNESVOX_SEGS         3
#define SNESVOX_BLOCKS       14     /* a stretch's, at most */
#define SNESVOX_R_NSEG       0      /* (bytes) */
#define SNESVOX_R_OVER       1
#define SNESVOX_R_UNTRACKED  2
#define SNESVOX_R_ENVX       3
#define SNESVOX_R_ENDX       4      /* the voice's ENDX bit (0 or 1) */
#define SNESVOX_R_NADR       5      /* the addresses that follow the stretches */
#define SNESVOX_R_NCOPY      6      /* the copies that follow them */
#define SNESVOX_R_SEG        8
#define SNESVOX_S_FROM       0      /* (bytes) */
#define SNESVOX_S_TO         1
#define SNESVOX_S_KEYON      2
#define SNESVOX_S_NBLOCKS    3
#define SNESVOX_S_U0         4      /* (words) */
#define SNESVOX_S_UEND       8
#define SNESVOX_S_G0         12     /* (halves) */
#define SNESVOX_S_G1         14
#define SNESVOX_S_SIZE       16
#define SNESVOX_R_ADR        56     /* halves, SNESVOX_R_NADR of them */
#define SNESVOX_MAX_ADR      (SNESVOX_SEGS * SNESVOX_BLOCKS)
#define SNESVOX_R_COPY       (SNESVOX_R_ADR + 2 * SNESVOX_MAX_ADR)   /* 140: the copies, SNESVOX_R_NCOPY of them */
#define SNESVOX_COPY_SIZE    9      /* a block's 9 bytes; copy k is address k's (the mixer reads a stretch's blocks from here, one after another) */
#define SNESVOX_MAX_COPY     16     /* more: R_OVER */
#define SNESVOX_REC_STRIDE   288    /* 140 + 144, to 16 (only what is used is written) */

#endif
