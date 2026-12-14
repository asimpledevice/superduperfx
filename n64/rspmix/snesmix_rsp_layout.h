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

#endif
