/* The resampler's sizes, for the microcode (rsp_rsm.S) and its C half. */
#ifndef RSM_LAYOUT_H
#define RSM_LAYOUT_H
#define RSM_RING  8192   /* samples in the S-DSP's output ring (APU_STREAM_RING), 8 bytes each: L, R, - */
#define RSM_CHUNK 128    /* output frames a pass */
#define RSM_SPAN  136    /* samples a pass reads: enough for a ratio up to RSM_MAX_RATIO */
/* A run's parameters, 32 bytes in RDRAM. */
#define RSM_P_AT     0    /* the first sample's place in the ring */
#define RSM_P_FRAC   4    /* its fraction, 32 bits */
#define RSM_P_RATIO  8    /* samples an output frame: the fraction, 32 bits */
#define RSM_P_WHOLE  12   /* halfword: the whole part */
#define RSM_P_FRAMES 14   /* halfword: output frames, even */
#define RSM_P_OUT    16   /* where the output goes, 8-byte aligned */
#define RSM_P_RING   20   /* the ring */
#define RSM_P_DONE   24   /* the address of 8 bytes written when the output is there */
#define RSM_P_SEQ    28   /* the word to put in both halves */
#define RSM_P_SIZE   32
#endif
