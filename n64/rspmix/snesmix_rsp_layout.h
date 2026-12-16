/* The mixer's voice kernel (rsp_snesmix.S): what a command reads from RDRAM. */
#ifndef SNESMIX_RSP_LAYOUT_H
#define SNESMIX_RSP_LAYOUT_H

#define SNESMIX_ROUND        32     /* samples a round */
#define SNESMIX_MAX_BLOCKS   10     /* BRR blocks a voice decodes in a round, at most */

/* A voice's state: the last two samples it decoded (plain), then the 19
 * samples its window starts with (doubled); 6 bytes unused. */
#define SNESMIX_STATE_SIZE   48
#define SNESMIX_S_OLDER      0
#define SNESMIX_S_OLD        2
#define SNESMIX_S_WIN        4

/* A voice's round. */
#define SNESMIX_PARAMS_SIZE  40
#define SNESMIX_P_STATE      0      /* RDRAM address of the state */
#define SNESMIX_P_BLK0       4      /* RDRAM address of the first run of blocks */
#define SNESMIX_P_BLK1       8      /* and of the second (after a loop) */
#define SNESMIX_P_N0         12     /* blocks in each run (bytes) */
#define SNESMIX_P_N1         13
#define SNESMIX_P_FROM       14     /* the samples from..to-1 (bytes) */
#define SNESMIX_P_TO         15
#define SNESMIX_P_POS        16     /* position before sample `from`, 16.16 */
#define SNESMIX_P_STEP       20     /* step a sample, 16.16 */
#define SNESMIX_P_DG         24     /* the envelope's increment a sample, 16.16 */
#define SNESMIX_P_G0         28     /* the envelope at `from` */
#define SNESMIX_P_FLAGS      30     /* (byte) */
#define SNESMIX_P_VOL        32     /* left, right: volume << 10 as an unsigned low half and a signed high half */
#define SNESMIX_F_KEYON      1      /* the window is cleared first */
#define SNESMIX_F_ECHO       2      /* the voice goes into the echo buses too */
#define SNESMIX_F_NOISE      4      /* it plays the round's noise (MixCmd_Noise), not its sample */

/* The round's output (MixCmd_Output). The ring's slots for the round are
 * one run in sound RAM, or two where the ring wraps in the round (N1
 * samples at RING1). Sound RAM and the ring's two ends must be 8-byte
 * aligned in RDRAM. A multiplier m (8 bits, signed) is given as m << 9 in
 * two vectors of 8 lanes, the low half and the high half, lanes left,
 * right, left, ...; a filter tap as m << 10, a lane a tap. */
#define SNESMIX_OUT_SIZE     152
#define SNESMIX_O_OUT        0      /* RDRAM address for the round's samples: left, right, ... (8-byte aligned) */
#define SNESMIX_O_RING0      4      /* RDRAM address of the ring's slot at the round's first sample */
#define SNESMIX_O_RING1      8      /* and of the slot after the wrap */
#define SNESMIX_O_N0         12     /* samples in each run (bytes); N0 + N1 is the round, which may be short (1 to SNESMIX_ROUND) */
#define SNESMIX_O_N1         13
#define SNESMIX_O_FLAGS      14     /* (byte) */
#define SNESMIX_O_FB         16     /* feedback: low halves, high halves */
#define SNESMIX_O_MV         48     /* master volume */
#define SNESMIX_O_EV         80     /* echo volume */
#define SNESMIX_O_FIR        112    /* the 8 taps */
#define SNESMIX_O_DONE       144    /* a word for the CPU's mailbox when the round is done; 0: none */
#define SNESMIX_OF_WRITES    1      /* echo writes on: the ring is written back */
#define SNESMIX_OF_MUTE      2

/* A whole round (MixCmd_Round): a slot starts with this header, then the
 * round's voice blocks (SNESMIX_PARAMS_SIZE each), then its output block. */
#define SNESMIX_R_SIZE       8
#define SNESMIX_R_VOICES     0      /* (byte) voice blocks */
#define SNESMIX_R_NOISE      1      /* (byte) not 0: the round's noise is made first */
#define SNESMIX_R_COUNT      2      /* (byte) in the slot the command names: the rounds to run, in consecutive slots */
#define SNESMIX_R_POKES      3      /* (byte) the SPC's stores into the echo ring with the round (SNESMIX_POKES); 0: none */
#define SNESMIX_SLOT         2048   /* bytes from a slot to the next */
#define SNESMIX_R_NOISE_ARG  4      /* (word) MixCmd_Noise's argument: the period, the round's samples << 16 */
/* The stores (R_POKES of them), at this offset in the slot: a byte, how
 * many come before the round (the rest after its output); 7 unused; then
 * 8 bytes a store: the RDRAM address of the 8 bytes it falls in (word),
 * its place among them, its value, 2 unused. */
#define SNESMIX_POKES        1120
#define SNESMIX_MAX_POKES    16

/* What outlasts a round (MixCmd_StateIn, MixCmd_StateOut): the noise
 * generator, and the ring's last 7 samples (halved; left, right, oldest
 * first). */
#define SNESMIX_ST_SIZE      48
#define SNESMIX_ST_NOISE     0      /* (half) */
#define SNESMIX_ST_COUNT     2      /* (half) */
#define SNESMIX_ST_FIR       20     /* 14 halves */

#endif
