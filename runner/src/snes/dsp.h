
#ifndef DSP_H
#define DSP_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "saveload.h"

typedef struct Dsp Dsp;

typedef struct Apu Apu;

// Output-sample ring capacity (stereo pairs). Must be a power of two so
// the monotonic write/read counters can index with a mask and survive
// uint32 wraparound. 8192 samples ≈ 256 ms at 32 kHz — far larger than
// any single-frame APU catch-up burst, while typical fill stays ~534
// (one block), so playback latency is unchanged. See the sampleBuffer
// comment in struct Dsp and the music-tick post-mortem in MMX ISSUES.md.
#define DSP_SAMPLE_RING 8192

/* The pitch counter a key on leaves (2026-12-14, owner decision: as the
 * S-DSP, where a key on restarts the voice: blargg's SPC_DSP, voice V3c,
 * kon_delay). There the voice takes five samples to start, its counter at
 * 0 when it does. Here: the counter that wraps, and so decodes the sample's
 * first block, on the fourth sample after the key on's, and stands at 0
 * then (four steps of any pitch stay under one wrap; two samples sooner
 * than the S-DSP, for every voice alike). Voices keyed on together start
 * in step, whatever their counters were. The sample that takes the key on
 * is silent, and so are the three after it (the decode buffer is cleared);
 * the envelope itself is not held at 0 for them as on the S-DSP. */
static inline uint16_t dsp_konCounter(uint16_t pitch) { return (uint16_t)(0u - 4u * pitch); }

typedef struct DspChannel {
  // pitch
  uint16_t pitch;
  uint16_t pitchCounter;
  bool pitchModulation;
  // brr decoding
  int16_t decodeBuffer[19]; // 16 samples per brr-block, +3 for interpolation
  uint8_t srcn;
  uint16_t decodeOffset;
  uint8_t previousFlags; // from last sample
  int16_t old;
  int16_t older;
  bool useNoise;
  // adsr, envelope, gain
  uint16_t adsrRates[4]; // attack, decay, sustain, gain
  uint16_t rateCounter;
  uint8_t adsrState; // 0: attack, 1: decay, 2: sustain, 3: gain, 4: release
  uint16_t sustainLevel;
  bool useGain;
  uint8_t gainMode;
  bool directGain;
  uint16_t gainValue; // for direct gain
  uint16_t gain;
  // keyon/off
  bool keyOn;
  bool keyOff;
  // output
  int16_t sampleOut; // final sample, to be multiplied by channel volume
  int8_t volumeL;
  int8_t volumeR;
  bool echoEnable;
} DspChannel;

#if SNESRECOMP_DSP_RECORDS
/* The S-DSP's sample data from the front end's records (dsp_frontend.c), as
 * the microcode takes it, for a C S-DSP that runs behind the SPC: each
 * decode takes the next block record (16 bytes: start address, the 9 bytes
 * as read at that sample) and each key on the next start address, in the
 * order they are consumed. A decode or key on with no record left sets
 * `missing`. Host state, outside the saveload region. */
typedef struct DspRecords {
  const uint8_t *blocks;
  uint32_t nblocks, iblock;
  const uint16_t *keyons;
  uint32_t nkeyons, ikeyon;
  bool missing;
  /* Voices the front end does not track (pitch modulation, a read of echo
   * bytes it could not have): their directory entries and blocks are read
   * through `read` (ARAM as at this sample: the undo ledger applied). */
  uint8_t untracked;
  uint8_t (*read)(void *ctx, uint16_t adr);
  void *ctx;
} DspRecords;
#endif
struct Dsp {
  uint8_t *apu_ram;
#if SNESRECOMP_DSP_RECORDS
  DspRecords *records;   /* non-NULL: blocks and key-on starts from records */
#endif
#if SNESRECOMP_DSP_STREAM
  /* The audio split: when set, the output samples are the S-DSP back end's
   * ring (apu_dsp_batch.h: sample s at outRing[(s & outMask) * 4], L then
   * R), and sampleRead/sampleWrite count absolute samples (the consumer
   * moves sampleWrite to the back end's progress). Host state. */
  const int16_t *outRing;
  uint32_t outMask;
#endif
  // Host publication policy, outside the guest snapshot. Speculation still
  // executes every DSP cycle but must never enter the live consumer queue.
  bool suppressOutput;
  // MP2K-style verified-enhancement shadow mixer (opt-in; default off).
  // Placed BEFORE `ram` so it lies outside the dsp_saveload region
  // (which serializes from `ram` to end) — savestate layout is unchanged.
  // void* to keep dsp.h free of the shadow header; dsp.c owns the type.
  void *shadow;
  // Host voice/echo routing, outside the serialized simulation like shadow.
  void *output_filter;
  // mirror ram
  uint8_t ram[0x80];
  // 8 channels
  DspChannel channel[8];
  // overarching
  uint16_t dirPage;
  bool evenCycle;
  bool mute;
  bool reset;
  int8_t masterVolumeL;
  int8_t masterVolumeR;
  // noise
  int16_t noiseSample;
  uint16_t noiseRate;
  uint16_t noiseCounter;
  // echo
  bool echoWrites;
  int8_t echoVolumeL;
  int8_t echoVolumeR;
  int8_t feedbackVolume;
  uint16_t echoBufferAdr;
  uint16_t echoDelay;
  uint16_t echoRemain;
  uint16_t echoBufferIndex;
  uint8_t firBufferIndex;
  int8_t firValues[8];
  int16_t firBufferL[8];
  int16_t firBufferR[8];
  // Output-sample ring. Two producers feed it (serialized by RtlApuLock):
  // the audio thread (RtlRenderAudio) and the CPU thread (snes_catchupApu,
  // on APU-port access). The old fixed 534-sample buffer dropped every
  // sample produced past 534, so a catch-up burst between audio callbacks
  // lost samples → music-rate ticks + timing jitter. The ring buffers the
  // burst instead; the audio thread consumes the oldest 534 per block at
  // the steady output rate, smoothing bursty production. (1 native block
  // = 534 samples @ ~32 kHz; *2 for stereo.)
  int16_t sampleBuffer[DSP_SAMPLE_RING * 2];
  uint32_t sampleWrite; // total samples produced (monotonic; index = & mask)
  uint32_t sampleRead;  // total samples consumed (monotonic; index = & mask)
};


Dsp *dsp_init(uint8_t *ram);
void dsp_free(Dsp* dsp);
void dsp_reset(Dsp* dsp);
void dsp_cycle(Dsp* dsp);
/* Presentation only. Select dry voices AND their native echo at the DAC;
 * every canonical voice, echo RAM write and clock still runs unchanged.
 * 0xff restores ordinary output (the default). Caller holds the APU lock.
 * False means allocation failed; ordinary output remains available. */
bool dsp_set_output_voices(Dsp *dsp, uint8_t voices);
/* Preserve the presentation echo during a discarded rollback replay. The
 * canonical mixer still runs; its temporary output will be discarded. */
void dsp_suspend_output_filter(Dsp *dsp, bool suspended);
/* Call under the APU lock. This gates host PCM publication, not synthesis. */
void dsp_set_output_suppressed(Dsp *dsp, bool suppressed);
uint8_t dsp_read(Dsp* dsp, uint8_t adr);
void dsp_write(Dsp* dsp, uint8_t adr, uint8_t val);
/* Native-rate output-ring access. The consumer (RtlRenderAudio) reconciles the
 * guest production clock against the host device clock, which needs to read the
 * ring at a fractional offset and retire a count it computes itself — so the
 * ring is exposed directly rather than through a fixed-block accessor.
 *
 * dsp_available  natives currently queued (sampleWrite - sampleRead).
 * dsp_peek       sample at `offset` natives past the read cursor. The caller
 *                must have checked offset < dsp_available().
 * dsp_advance    retire `natives` from the read cursor and record the consume
 *                event. Clamped to what is available.
 */
uint32_t dsp_available(const Dsp* dsp);
void dsp_peek(const Dsp* dsp, uint32_t offset, int16_t* l, int16_t* r);
/* The same samples for a loop over many of them: the one at `offset` is
 * samples[((first + offset) & mask) * stride], L then R. */
typedef struct { const int16_t *samples; uint32_t first, mask, stride; } DspRing;
static inline DspRing dsp_ring(const Dsp *dsp) {
#if SNESRECOMP_DSP_STREAM
  if (dsp->outRing) return (DspRing){dsp->outRing, dsp->sampleRead, dsp->outMask, 4u};
#endif
  return (DspRing){dsp->sampleBuffer, dsp->sampleRead, DSP_SAMPLE_RING - 1u, 2u};
}
void dsp_advance(Dsp* dsp, uint32_t natives);
/* Exact-consume block read at the native rate: copies `frames` natives 1:1 and
 * retires exactly `frames`. Returns the count actually copied (< frames when
 * the ring is short; the tail is left untouched for the caller to fill).
 *
 * This replaces a fixed-534-block sample-and-hold resampler inherited from
 * upstream LakeSnes, which retired 534 natives per call regardless of how many
 * frames were requested. Any caller not asking for exactly 534 therefore put
 * the ring permanently out of balance: measured on Super Mario Kart at 33
 * calls/s x 534 = 17.8 k natives/s consumed against 32.04 k/s produced, which
 * pinned the ring at its 8192 cap and destroyed 43% of all samples (384 k of
 * them carrying audible music) inside 33 s. */
uint32_t dsp_getSamples(Dsp* dsp, int16_t* sampleData, int frames);
/* Drop queued host-output samples without rewinding SPC/DSP state. Used only
 * when leaving fast-forward, where buffered samples describe obsolete guest
 * time and retaining them would create persistent A/V latency. */
uint32_t dsp_trimSamples(Dsp* dsp, uint32_t samples_to_keep);
/* Per-voice Gaussian-interpolated sample (canon hardware math). Exposed for the
 * dev-only in-process faithful reference (dsp_shadow) to diff against blargg's
 * reference Gaussian. Pure: reads channel[ch].decodeBuffer[sampleNum..+3], no
 * state change. */
int16_t dsp_getSample(Dsp* dsp, int ch, int sampleNum, int offset);
/* Canonical SNES Gaussian table (byte-identical to blargg's snes9x/bsnes
 * gauss[512]); exposed so the dev faithful reference can apply blargg's exact
 * integer algorithm to it. */
extern const uint16_t gaussValues[512];
/*
 * Output-ring save/restore for rollback.
 *
 * The ring lies inside the frozen dsp_saveload blob, but it is not guest
 * state: the read cursor is advanced by the host audio thread at the audio
 * device's rate. A rollback load must therefore restore the SIMULATION and
 * leave the ring where the live consumer left it — rewinding sampleRead
 * would replay already-played audio, and rewinding sampleWrite below a
 * cursor the audio thread has already passed makes dsp_available() wrap to
 * ~4 billion. Callers capture the ring before the guest blob goes in and
 * put it back afterwards.
 *
 * Rewinding sampleWrite alone (with the buffer left as-is) is also how a
 * resim discards the audio it re-produced for ticks the player already
 * heard. Hold RtlApuLock across both calls.
 */
typedef struct DspOutputRing {
  int16_t  samples[DSP_SAMPLE_RING * 2];
  uint32_t write;
  uint32_t read;
} DspOutputRing;

void dsp_output_ring_save(const Dsp *dsp, DspOutputRing *out);
void dsp_output_ring_restore(Dsp *dsp, const DspOutputRing *in);
/* Cursor-only rewind: drop everything produced past `write`. */
void dsp_output_ring_set_write(Dsp *dsp, uint32_t write);
uint32_t dsp_output_ring_write(const Dsp *dsp);
/* Exact-consume block read at the native rate: copies `frames` natives 1:1 and
 * retires exactly `frames`. Returns the count actually copied (< frames when
 * the ring is short; the tail is left untouched for the caller to fill).
 *
 * This replaces a fixed-534-block sample-and-hold resampler inherited from
 * upstream LakeSnes, which retired 534 natives per call regardless of how many
 * frames were requested. Any caller not asking for exactly 534 therefore put
 * the ring permanently out of balance: measured on Super Mario Kart at 33
 * calls/s x 534 = 17.8 k natives/s consumed against 32.04 k/s produced, which
 * pinned the ring at its 8192 cap and destroyed 43% of all samples (384 k of
 * them carrying audible music) inside 33 s. */
uint32_t dsp_getSamples(Dsp* dsp, int16_t* sampleData, int frames);
/* Drop queued host-output samples without rewinding SPC/DSP state. Used only
 * when leaving fast-forward, where buffered samples describe obsolete guest
 * time and retaining them would create persistent A/V latency. */
uint32_t dsp_trimSamples(Dsp* dsp, uint32_t samples_to_keep);
/* Per-voice Gaussian-interpolated sample (canon hardware math). Exposed for the
 * dev-only in-process faithful reference (dsp_shadow) to diff against blargg's
 * reference Gaussian. Pure: reads channel[ch].decodeBuffer[sampleNum..+3], no
 * state change. */
int16_t dsp_getSample(Dsp* dsp, int ch, int sampleNum, int offset);
/* Canonical SNES Gaussian table (byte-identical to blargg's snes9x/bsnes
 * gauss[512]); exposed so the dev faithful reference can apply blargg's exact
 * integer algorithm to it. */
extern const uint16_t gaussValues[512];
void dsp_saveload(Dsp *dsp, SaveLoadInfo *sli);

#endif
