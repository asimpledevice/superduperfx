/* Echo in place (SNESRECOMP_ECHO_IN_PLACE): the deferred S-DSP owns its echo
 * ring inside ARAM and runs behind the SPC; SPC writes into lines it has
 * still to touch are diverted to it, reads of lines it has still to write
 * wait for it.
 *
 * Built twice by tests/run_c_tests.sh with the same random script: once
 * with the S-DSP in lockstep (the reference) and once deferred with echo in
 * place, where a stand-in for the RSP runs each launched batch at its join,
 * on the live ARAM, applying only register writes and diverted writes, as
 * the microcode does. Joining as late as possible is the hardest case for
 * the rules. Both print a hash of every SPC read, and of ARAM and the S-DSP
 * (state and output) at checkpoints; the script compares the outputs.
 *
 * The SPC itself runs an idle loop; the script's writes and reads go
 * through the SPC's own bus (apu_cpuWrite/apu_cpuRead) between run slices,
 * which is where SPC accesses happen. The script moves the echo ring
 * (ESA, EDL), turns echo writes on and off, clears and pokes the ring and
 * reads it, while voices with echo enabled play. Sample data and the
 * directory stay outside every ring. Test memory holds no retail data. */
#include <stddef.h>
#include <stdio.h>
#ifndef SNESRECOMP_APU_NATIVE
#define SNESRECOMP_APU_NATIVE 1
#endif

#if SNESRECOMP_ECHO_IN_PLACE && !SNESRECOMP_DSP_STREAM
#define SNESRECOMP_DSP_LAUNCH_HOOK test_launch
#define SNESRECOMP_DSP_JOIN_HOOK test_join
#endif
#include "../../runner/src/snes/apu.c"
#ifndef EIP_LATE
#define EIP_LATE 0     /* 1: the program for the front end run late (below) */
#endif
#ifndef EIP_NORING
#define EIP_NORING 0   /* 1: no voice plays from the echo ring (no echo conflicts) */
#endif
#ifdef N64_SPLITTEST
/* The same script on the N64 with the microcode back end
 * (n64/rspdsp/splittest): its output is compared with the host reference. */
#include <debug.h>   /* (not libdragon.h: its dma.h clashes with the SNES one) */
void rspq_init(void);
void red_init(void);
void snesdsp_rsp_init(void);
#define printf(...) debugf(__VA_ARGS__)
#endif

#ifndef EIP_MORE
/* 1 (with EIP_LATE): most voices stand still (pitch 0) most of the time;
 * echo writes go on and off and the ring moves; a second lot of samples, out
 * of the first's reach; several stores after each step, to memory nothing
 * reads, some way past the first samples (where a voice comes that runs on
 * because a store took its sample's end away), the samples, the ring and the
 * directory. */
#define EIP_MORE 0
#endif
#if SNESRECOMP_SPC_PLAIN
/* The program's stores to the addresses of g_spc_vars are made as the
 * driver's interpreter makes them (spc_hle.h, WMV). */
static uint8_t s_isvar[0x10000];
static void eip_write(Apu *apu, uint16_t adr, uint8_t val) {
  static bool made;
  if (!made) { made = true; for (uint32_t i = 0; i < g_spc_vars_n; i++) s_isvar[g_spc_vars[i]] = 1; }
  if (!s_isvar[adr]) { apu_cpuWrite(apu, adr, val); return; }
  if (g_apu_vars_plain != 1) { apu_varsStore(apu, adr, val); return; }
  apu_varsCheck(apu, adr);
  apu->ram[adr] = val;
}
#define apu_cpuWrite eip_write
#endif

uint64_t g_apu_timer0_total_ticks;
int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

static uint32_t rng = 0x1234567u;
static uint32_t rnd(void) {
  rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
  return rng;
}

#if SNESRECOMP_ECHO_IN_PLACE && !SNESRECOMP_DSP_STREAM
/* The RSP stand-in. */
static ApuDspLogEntry s_log[APU_DSP_LOG_LEN];
static uint32_t s_n, s_samples, s_launches, s_rejects, s_diverted;
static Dsp *s_dsp;
static uint8_t *s_aram;
static uint32_t s_reject_rng = 0x9e3779b9u;
bool test_launch(Dsp *dsp, uint8_t *aram, const ApuDspLogEntry *log, uint32_t n, uint32_t samples,
                 const uint8_t *marks, uint8_t *fresh) {
  (void)marks; (void)fresh;
  s_reject_rng ^= s_reject_rng << 13; s_reject_rng ^= s_reject_rng >> 17; s_reject_rng ^= s_reject_rng << 5;
  /* The microcode takes its blocks from the records; this stand-in reads
   * ARAM, which the script keeps unchanged where samples live. */
  if (!g_apu_dsp_records.valid || (s_reject_rng & 3) == 0) { s_rejects++; return false; }
  s_n = 0;
  for (uint32_t i = 0; i < n; i++)
    if (log[i].isReg == 1 || log[i].isReg == 3) {
      s_log[s_n++] = log[i];
      s_diverted += log[i].isReg == 3;
    }
  s_dsp = dsp; s_aram = aram; s_samples = samples;
  s_launches++;
  return true;
}
void test_join(void) {
  uint32_t i = 0;
  for (uint32_t k = 0; k <= s_samples; k++) {
    for (; i < s_n && s_log[i].tag == k; i++) {
      if (s_log[i].isReg == 1) dsp_write(s_dsp, (uint8_t)s_log[i].adr, s_log[i].val);
      else s_aram[s_log[i].adr] = s_log[i].val;
    }
    if (k < s_samples) dsp_cycle(s_dsp);
  }
}
#endif
#if SNESRECOMP_ECHO_IN_PLACE && !defined(N64_SPLITTEST)
void apu_echo_cache_drop(const void *p, uint32_t len) { (void)p; (void)len; }
uint8_t apu_echo_read_uncached(const uint8_t *p) { return *p; }
#endif

static uint32_t h = 2166136261u;
static void mix(const void *p, size_t n) {
  for (size_t i = 0; i < n; i++) { h ^= ((const uint8_t *)p)[i]; h *= 16777619u; }
}

static void dspw(Apu *apu, uint8_t r, uint8_t v) {
  apu_cpuWrite(apu, 0xf2, r);
  apu_cpuWrite(apu, 0xf3, v);
}

/* The output samples, in order (each build drains what it has). */
static uint32_t ho = 2166136261u, nout;
static void drain(Apu *apu) {
#if SNESRECOMP_DSP_STREAM
  apu_dspOutput(apu);
#endif
  int16_t buf[2 * 512];
  for (;;) {
    const uint32_t n = dsp_getSamples(apu->dsp, buf, 512);
    if (!n) break;
    for (uint32_t i = 0; i < 2 * n; i++) { ho ^= (uint16_t)buf[i]; ho *= 16777619u; }
    nout += n;
  }
}

static void checkpoint(Apu *apu, unsigned step) {
#if SNESRECOMP_APU_DEFER_DSP
  apu_dspSync(apu);
#endif
#if defined(EIP_SETTLE) && SNESRECOMP_DSP_STREAM   /* (parked voices back in the S-DSP first: then all of its state compares) */
  apu_feSettle(apu);
#endif
  drain(apu);
  uint32_t hr = 2166136261u, hd = 2166136261u;
  for (int i = 0; i < 0x10000; i++) { hr ^= apu->ram[i]; hr *= 16777619u; }
  /* The S-DSP's state, field by field (portable across byte orders; its
   * output ring is hashed as drained). */
  const Dsp *x = apu->dsp;
#define HV(v) do { uint32_t v_ = (uint32_t)(v); for (int b_ = 0; b_ < 4; b_++) { hd ^= (v_ >> (8 * b_)) & 0xff; hd *= 16777619u; } } while (0)
  for (int i = 0; i < 0x80; i++) HV(x->ram[i]);
  for (int c = 0; c < 8; c++) {
    const DspChannel *ch = &x->channel[c];
    HV(ch->pitch); HV(ch->pitchCounter); HV(ch->pitchModulation);
#ifdef EIP_SETTLE   /* (nor what a silent voice last decoded, which its next key on clears) */
    if (ch->gain || ch->adsrState != 4)
#endif
    for (int i = 0; i < 19; i++) HV(ch->decodeBuffer[i]);
    HV(ch->srcn); HV(ch->decodeOffset); HV(ch->previousFlags); HV(ch->old); HV(ch->older); HV(ch->useNoise);
    for (int i = 0; i < 4; i++) HV(ch->adsrRates[i]);
    HV(ch->rateCounter); HV(ch->adsrState); HV(ch->sustainLevel); HV(ch->useGain); HV(ch->gainMode);
    HV(ch->directGain); HV(ch->gainValue); HV(ch->gain); HV(ch->keyOn); HV(ch->keyOff); HV(ch->sampleOut);
    HV(ch->volumeL); HV(ch->volumeR); HV(ch->echoEnable);
  }
  HV(x->dirPage); HV(x->evenCycle); HV(x->mute); HV(x->reset); HV(x->masterVolumeL); HV(x->masterVolumeR);
  HV(x->noiseSample); HV(x->noiseRate); HV(x->noiseCounter); HV(x->echoWrites); HV(x->echoVolumeL);
  HV(x->echoVolumeR); HV(x->feedbackVolume); HV(x->echoBufferAdr); HV(x->echoDelay); HV(x->echoRemain);
  HV(x->echoBufferIndex); HV(x->firBufferIndex);
  for (int i = 0; i < 8; i++) { HV(x->firValues[i]); HV(x->firBufferL[i]); HV(x->firBufferR[i]); }
#undef HV
  printf("step %u: reads %08x ram %08x dsp %08x out %08x (%u)\n", step, h, hr, hd, ho, nout);
#ifdef EIP_PAGEHASH   /* (debugging) per-page ARAM hashes, then the voices */
  if (step == EIP_PAGEHASH) {
    for (int p = 0; p < 256; p++) {
      uint32_t hp = 2166136261u;
      for (int i = 0; i < 256; i++) { hp ^= apu->ram[p * 256 + i]; hp *= 16777619u; }
      printf("page %02x %08x\n", p, hp);
    }
    for (int c = 0; c < 8; c++) {
      const DspChannel *ch = &x->channel[c];
      printf("voice %d: ctr %04x off %04x pf %u gain %u st %u out %d old %d older %d pitch %04x kon %d\n", c,
             ch->pitchCounter, ch->decodeOffset, ch->previousFlags, ch->gain, ch->adsrState, ch->sampleOut,
             ch->old, ch->older, ch->pitch, ch->keyOn);
    }
    printf("echo idx %u rem %u endx %02x\n", x->echoBufferIndex, x->echoRemain, x->ram[0x7c]);
  }
#endif
  if (getenv("EIP_RAW") && step == (unsigned)atoi(getenv("EIP_RAW"))) {
    FILE *f = fopen(getenv("EIP_RAWF"), "wb");
    fwrite(apu->dsp, sizeof(Dsp), 1, f); fclose(f);
  }
  if (getenv("EIP_DUMP")) {
    const Dsp *x = apu->dsp;
    printf("  idx %u rem %u fi %u firL", x->echoBufferIndex, x->echoRemain, x->firBufferIndex);
    for (int i = 0; i < 8; i++) printf(" %d", x->firBufferL[i]);
    printf(" firR");
    for (int i = 0; i < 8; i++) printf(" %d", x->firBufferR[i]);
    printf(" ram0 %02x %02x %02x %02x\n", apu->ram[0], apu->ram[1], apu->ram[2], apu->ram[3]);
  }
}

int main(int argc, char **argv) {
#ifdef N64_SPLITTEST
  (void)argc; (void)argv;
  debug_init_isviewer();
#ifdef EIP_WATCHDOG
  { extern void eip_watchdog_start(void); eip_watchdog_start(); }
#endif
  rspq_init();
  red_init();
  snesdsp_rsp_init();
  const unsigned steps = EIP_STEPS, every = EIP_EVERY;
#else
  const unsigned steps = argc > 1 ? (unsigned)atoi(argv[1]) : 6000;
  const unsigned every = argc > 2 ? (unsigned)atoi(argv[2]) : 500;
#endif
  Apu *apu = apu_init();
  apu_reset(apu);
  /* Idle loop at $0400: bra $0400. */
  apu->ram[0x400] = 0x2f; apu->ram[0x401] = 0xfe;
  apu->romReadable = false;
  apu->spc->pc = 0x400;
  apu->cpuCyclesLeft = 0;
  /* Sample data at $2000: 16 looping blocks of random BRR; directory at
   * $1000 (DIR $10), 4 entries, all start $2000, loop at $2000 + 9k. */
  for (int b = 0; b < 16; b++) {
    uint8_t *p = apu->ram + 0x2000 + 9 * b;
    p[0] = (uint8_t)((rnd() % 12) << 4 | (rnd() % 4) << 2 | (b == 15 ? 3 : 0));
    for (int k = 1; k < 9; k++) p[k] = (uint8_t)rnd();
  }
  if (EIP_MORE)
    for (int k = 0; k < 9 * 16; k++) apu->ram[0x2c00 + k] = (uint8_t)(apu->ram[0x2000 + k] ^ (k % 9 ? rnd() : 0));
  for (int e = 0; e < 4; e++) {
    const uint16_t loop = (uint16_t)(0x2000 + 9 * (e * 3));
    apu->ram[0x1000 + 4 * e] = 0x00; apu->ram[0x1001 + 4 * e] = 0x20;
    apu->ram[0x1002 + 4 * e] = (uint8_t)loop; apu->ram[0x1003 + 4 * e] = (uint8_t)(loop >> 8);
  }
  dspw(apu, 0x6c, 0x20);                    /* echo writes off, unmuted */
  dspw(apu, 0x5d, 0x10);
  dspw(apu, 0x0c, 0x50); dspw(apu, 0x1c, 0x50);
  for (int v = 0; v < 4; v++) {
    dspw(apu, (uint8_t)(v * 16 + 0), 0x40); dspw(apu, (uint8_t)(v * 16 + 1), 0x40);
    dspw(apu, (uint8_t)(v * 16 + 2), (uint8_t)rnd()); dspw(apu, (uint8_t)(v * 16 + 3), (uint8_t)(rnd() & 0x1f));
    dspw(apu, (uint8_t)(v * 16 + 4), (uint8_t)v);
    dspw(apu, (uint8_t)(v * 16 + 5), 0x8f); dspw(apu, (uint8_t)(v * 16 + 6), 0xe0);
  }
  dspw(apu, 0x4d, 0x0f);                    /* EON */
  dspw(apu, 0x0d, 0x50);                    /* EFB */
  dspw(apu, 0x2c, 0x30); dspw(apu, 0x3c, 0x30);
  for (int c = 0; c < 8; c++) dspw(apu, (uint8_t)(c * 16 + 15), (uint8_t)(rnd() % 64 - 32));
  dspw(apu, 0x6d, 0x60); dspw(apu, 0x7d, 0x01);
  dspw(apu, 0x4c, 0x0f);                    /* key on */

  uint8_t esa = 0x60, edl = 1, flg = 0x20;
  for (unsigned step = 0; step < steps; step++) {
    apu_runCycles(apu, rnd() % 1500);
    const uint32_t r = rnd() % 100;
    if (getenv("EIP_TRACE") && step + 3 >= (unsigned)atoi(getenv("EIP_TRACE")) && step <= (unsigned)atoi(getenv("EIP_TRACE")))
      fprintf(stderr, "step %u: r %u esa %02x edl %u flg %02x cycles %u\n", step + 1, r, esa, edl, flg, apu->cycles);
#if EIP_LATE
    /* The front end run late (apu.c): echo writes stay off and no voice is
     * modulated, so it is; and the program is what that has to survive:
     * register writes of every kind, stores into the sample data the
     * voices are playing and into their directory entries, stores
     * elsewhere, and reads of what the front end answers. */
    {
      const uint8_t v = (uint8_t)(rnd() % 8);
      if (EIP_MORE && r < 22) {    /* a voice stands still, or goes on */
        const bool still = rnd() % 5 != 0;
        dspw(apu, (uint8_t)(v * 16 + 2), still ? 0 : (uint8_t)rnd());
        if (rnd() & 1) apu_runCycles(apu, rnd() % 100);
        dspw(apu, (uint8_t)(v * 16 + 3), still ? 0 : (uint8_t)(rnd() & 0x3f));
      } else if (r < 22) {         /* pitch */
        if (rnd() & 1) dspw(apu, (uint8_t)(v * 16 + 2), (uint8_t)rnd());
        else dspw(apu, (uint8_t)(v * 16 + 3), (uint8_t)(rnd() & (rnd() % 4 ? 0x0f : 0x3f)));
      } else if (r < 32) {         /* ADSR, GAIN */
        dspw(apu, (uint8_t)(v * 16 + 5 + rnd() % 3), (uint8_t)rnd());
      } else if (r < 39) {         /* key off */
        dspw(apu, 0x5c, (uint8_t)(rnd() & rnd()));
      } else if (r < 48) {         /* key on */
        dspw(apu, 0x4c, (uint8_t)(1u << v));
      } else if (r < 53) {         /* source */
        dspw(apu, (uint8_t)(v * 16 + 4), (uint8_t)(rnd() % 4));
      } else if (r < 60) {         /* a directory entry rewritten */
        const uint16_t e = (uint16_t)(0x1000 + 4 * (rnd() % 4)), to = (uint16_t)(0x2000 + 9 * (rnd() % 16) + (EIP_MORE && (rnd() & 1) ? 0xc00 : 0));
        const unsigned half = rnd() & 2;
        apu_cpuWrite(apu, (uint16_t)(e + half), (uint8_t)to);
        if (rnd() % 4) apu_runCycles(apu, rnd() % 200);
        apu_cpuWrite(apu, (uint16_t)(e + half + 1), (uint8_t)(to >> 8));
      } else if (r < 74) {         /* a store into the sample data */
        apu_cpuWrite(apu, (uint16_t)(0x2000 + rnd() % (9 * 16)), (uint8_t)rnd());
      } else if (r < 84) {         /* a store elsewhere */
        apu_cpuWrite(apu, (uint16_t)(0x3000 + rnd() % 0xc000), (uint8_t)rnd());
      } else if (r < 92) {         /* read ENVX, OUTX or ENDX */
        const uint32_t k = rnd() % 17;
        const uint8_t reg = k == 16 ? 0x7c : (uint8_t)((k >> 1) * 16 + 8 + (k & 1));
        apu_cpuWrite(apu, 0xf2, reg);
        const uint8_t got = apu_cpuRead(apu, 0xf3);
        mix(&got, 1);
      } else if (r < 95) {         /* clear ENDX */
        dspw(apu, 0x7c, 0);
      } else if (EIP_MORE && r < 97) {   /* echo writes on/off, or the ring moved (no sample in it) */
        if (rnd() & 1) dspw(apu, 0x6c, flg ^= 0x20);
        else dspw(apu, 0x6d, esa ^= 0x10);
      } else {                     /* volume */
        dspw(apu, (uint8_t)(v * 16 + (rnd() & 1)), (uint8_t)rnd());
      }
      if (EIP_MORE)
        for (uint32_t k = rnd() % 12; k; k--) {
          const uint32_t w = rnd() % 32, at = rnd();
          if (rnd() % 16 == 0)   /* (a loop from one lot of samples to the other, by one store) */
            apu_cpuWrite(apu, (uint16_t)(0x1003 + 4 * (at % 4)), at & 64 ? 0x2c : 0x20);
          apu_cpuWrite(apu, (uint16_t)(w < 14 ? 0x0200 + at % 16 : w < 24 ? 0x2300 + at % 64 : w < 28 ? 0x2c00 + at % 144 : w < 30 ? 0x2000 + at % 144 :
                                       w < 31 ? 0x6000 + at % 0x1800 : 0x3000 + at % 0xc000), (uint8_t)rnd());
          if (rnd() & 1) apu_runCycles(apu, rnd() % 80);
        }
      drain(apu);
      if (step % every == every - 1) checkpoint(apu, step + 1);
      continue;
    }
#endif
    const uint16_t ring = (uint16_t)(esa << 8), len = edl ? (uint16_t)(edl * 2048) : 4;
    if (r < 3) {                 /* move the ring (pages $30-$d0; rings stay clear of
                                    $0000-$2fff, the code and the stand-in's samples) */
      esa = (uint8_t)(0x30 + rnd() % 0xa1);
      dspw(apu, 0x6d, esa);
    } else if (r < 6) {
      edl = (uint8_t)(rnd() % 5);
      dspw(apu, 0x7d, edl);
    } else if (r < 14) {         /* echo writes on/off */
      flg ^= 0x20;
      dspw(apu, 0x6c, flg);
    } else if (r < 18) {         /* clear part of the ring */
      const uint16_t at = (uint16_t)(ring + (rnd() % len & ~3u));
      const unsigned n = 4 + rnd() % 64;
      for (unsigned k = 0; k < n; k++) {
        apu_cpuWrite(apu, (uint16_t)(at + k), 0);
        if (k % 8 == 7) apu_runCycles(apu, rnd() % 40);
      }
    } else if (r < 45) {         /* poke the ring, often near where the S-DSP is */
      uint16_t at = (uint16_t)(ring + rnd() % len);
      if (rnd() & 1) at = (uint16_t)(ring + ((apu->cycles / 32u * 4u + rnd() % 64) % len));
      if (at >= 0x0400 && at < 0x3000) at = (uint16_t)(0x3000 + (at & 0xff));
      apu_cpuWrite(apu, at, (uint8_t)rnd());
    } else if (r < 80) {         /* read the ring */
      uint16_t at = (uint16_t)(ring + rnd() % len);
      if (rnd() & 1) at = (uint16_t)(ring + ((apu->cycles / 32u * 4u + rnd() % 64) % len));
      const uint8_t v = apu_cpuRead(apu, at);
      mix(&v, 1);
    } else if (r < 83) {
      dspw(apu, 0x4c, (uint8_t)(1u << (rnd() % 4)));
    } else if (r < 85) {
      dspw(apu, 0x0d, (uint8_t)rnd());
    } else if (r < 93) {         /* read ENVX, OUTX or ENDX */
      const uint32_t k = rnd() % 17;
      const uint8_t reg = k == 16 ? 0x7c : (uint8_t)((k >> 1) * 16 + 8 + (k & 1));
      apu_cpuWrite(apu, 0xf2, reg);
      const uint8_t v = apu_cpuRead(apu, 0xf3);
      mix(&v, 1);
      if (rnd() % 4 == 0) { const uint8_t v2 = apu_cpuRead(apu, 0xf3); mix(&v2, 1); }
    } else if (r < 95) {         /* clear ENDX, or write ENVX/OUTX */
      const uint8_t reg = (rnd() & 1) ? 0x7c : (uint8_t)((rnd() % 8) * 16 + 8 + (rnd() & 1));
      dspw(apu, reg, (uint8_t)rnd());
      apu_cpuWrite(apu, 0xf2, reg);
      const uint8_t v = apu_cpuRead(apu, 0xf3);
      mix(&v, 1);
#if !EIP_BASIC   /* (the audio split's own cases: the echo-in-place stand-in reads samples from ARAM) */
    } else if (r < 97) {         /* pitch modulation on voices 1-3 */
      dspw(apu, 0x2d, (uint8_t)(rnd() & 0x0e));
#if !EIP_NORING
    } else if (r < 98) {         /* a voice plays sample data inside the echo ring */
      const uint16_t at = (uint16_t)(ring + (rnd() % len) / 9 * 9);
      apu_cpuWrite(apu, 0x1010, (uint8_t)at); apu_cpuWrite(apu, 0x1011, (uint8_t)(at >> 8));
      apu_cpuWrite(apu, 0x1012, (uint8_t)at); apu_cpuWrite(apu, 0x1013, (uint8_t)(at >> 8));
      const uint8_t v = (uint8_t)(rnd() % 4);
      dspw(apu, (uint8_t)(v * 16 + 4), 4);
      dspw(apu, 0x4c, (uint8_t)(1u << v));
    } else if (r < 99) {         /* back to its own sample */
      const uint8_t v = (uint8_t)(rnd() % 4);
      dspw(apu, (uint8_t)(v * 16 + 4), v);
#endif
#endif
    }
    drain(apu);
    if (step % every == every - 1) checkpoint(apu, step + 1);
  }
  checkpoint(apu, steps);
#if SNESRECOMP_DSP_STREAM
#ifdef N64_SPLITTEST
  { extern uint32_t g_apu_stream_posts, g_apu_stream_waits, g_apu_stream_unsupported, g_snesdsp_rsp_stream_slot_waits;
    extern uint32_t g_snesdsp_rsp_fallbacks;
#if RSPDSP_VM
    extern uint32_t g_snesdsp_rsp_vm_batches;
    const uint32_t vm = g_snesdsp_rsp_vm_batches;
#else
    const uint32_t vm = 0;
#endif
    printf("stream: %u posts (%u voice-major), %u register waits, %u unsupported, %u slot waits, %u echo conflicts, %u wait fallbacks\n",
           g_apu_stream_posts, vm, g_apu_stream_waits, g_apu_stream_unsupported, g_snesdsp_rsp_stream_slot_waits,
           g_dsp_fe_echo_conflicts, g_snesdsp_rsp_fallbacks); }
#else
  { extern uint32_t g_apu_stream_posts, g_apu_stream_waits, g_apu_stream_unsupported, g_dsp_yellow_c_missing;
    fprintf(stderr, "stream: %u posts, %u register waits, %u unsupported, %u missing records, %u echo conflicts\n",
            g_apu_stream_posts, g_apu_stream_waits, g_apu_stream_unsupported, g_dsp_yellow_c_missing,
            g_dsp_fe_echo_conflicts); }
  { extern uint32_t g_apu_fe_lag_stat[3];
    fprintf(stderr, "front end run late: %u register writes left to the log, %u runs\n", g_apu_fe_lag_stat[0], g_apu_fe_lag_stat[1]); }
#if SNESRECOMP_SPC_PLAIN
  fprintf(stderr, "plain stores: %u, %u of them wrong; others to variables: %u, %u, %u\n", g_apu_vars_stat[0], g_apu_vars_bad,
          g_apu_vars_stat[1], g_apu_vars_stat[2], g_apu_vars_stat[3]);
#endif
#endif
#elif SNESRECOMP_ECHO_IN_PLACE
  fprintf(stderr, "echo in place: %u batches launched, %u left to C, %u diverted writes, %u echo conflicts\n",
          s_launches, s_rejects, s_diverted, g_dsp_fe_echo_conflicts);
#endif
  apu_free(apu);
#ifdef N64_SPLITTEST
  debugf("SPLITTEST DONE\n");
  for (;;) {}
#endif
  return 0;
}
