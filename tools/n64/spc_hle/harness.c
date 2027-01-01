/* Host tool: replays a recorded run's CPU-side sound traffic (the lines a
 * -DSNESRECOMP_APU_PORT_TRACE build logs: PW port writes with their SPC
 * cycle, UP0/UP1 driver uploads) into the emulated SPC700 (the reference)
 * and logs what the driver does: S-DSP register writes and port replies,
 * each with its SPC cycle. The driver's interpreter is checked against that
 * log. Reads the game ROM for the upload data; nothing from a ROM is
 * written out except on request (--aram, for study, never committed).
 *
 *   harness ROM TRACE --log OUT [--pc ADDR] [--skip LO-HI] [--aram FILE@CYCLE]
 *   harness ROM TRACE --ordered N    the trace's times are ignored: a write
 *                                    goes in at once, except that a write to
 *                                    a port already written first lets the
 *                                    SPC700 run until it is polling again
 *                                    (a port read repeated at the same
 *                                    place; N cycles at most). With
 *                                    --frame C the SPC700 is also brought
 *                                    up to C cycles per frame at each frame
 *                                    boundary of the trace. A trial of delivering
 *                                    port writes by order, not by time
 *                                    (docs/n64/HLE_DRAFT.md on the hle-draft branch).
 * Built with -DSNESRECOMP_SPC_HLE=1 and spc_int.c, the first form runs the
 * runtime's interpreter for the driver (spc_hle.inc) on the trace.
 */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include "../../../runner/src/snes/dsp.h"
#include "../../../runner/src/audio_trace.h"
static void harness_dsp_write(Dsp *dsp, uint8_t adr, uint8_t val);
static void harness_port_read(uint8_t port, uint8_t val);
static void harness_port_write(uint8_t port, uint8_t val);
#define dsp_write(d, a, v) harness_dsp_write(d, a, v)
#undef audio_trace_on_spc_port_read
#undef audio_trace_on_spc_port_write
#define audio_trace_on_spc_port_read(p, v) harness_port_read(p, v)
#define audio_trace_on_spc_port_write(p, v) harness_port_write(p, v)
/* (Sample edges made, for the log: a register write or a read of ENVX, OUTX
 * or ENDX is at the right sample or it is not.) */
static unsigned long s_edges;
static uint8_t harness_dsp_read(Dsp *dsp, uint8_t adr);
#define dsp_cycle(d) (s_edges++, dsp_cycle(d))
#define dsp_read(d, a) harness_dsp_read(d, a)
#include "../../../runner/src/snes/apu.c"
#undef dsp_write
#undef dsp_cycle
#undef dsp_read
#include "../../../runner/src/snes/spc_hle.h"

uint64_t g_apu_timer0_total_ticks;
int snes_frame_counter;
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}

static Apu *s_apu;
/* (The interpreter makes an access without bringing the clock to
 * it: its cycle is then the pass's.) */
#if SNESRECOMP_SPC_HLE
uint64_t spc_hle_now(const Apu *apu);
#define H_NOW() spc_hle_now(s_apu)
#else
#define H_NOW() (s_apu->cycles)
#endif
static FILE *s_log;
static uint64_t s_ndsp, s_nout;
/* The driver's own block transfer (--skip LO-HI, the pcs after its
 * instructions): the host does that work, so its port traffic is logged in
 * lower case and not compared. */
static unsigned s_skip_lo = 1, s_skip_hi = 0;
static bool skipped(void) { const unsigned pc = s_apu->spc->pc; return pc >= s_skip_lo && pc <= s_skip_hi; }
static void harness_dsp_write(Dsp *dsp, uint8_t adr, uint8_t val) {
  if (s_log) fprintf(s_log, "D %llx %02x %02x %lx\n", (unsigned long long)H_NOW(), adr, val, s_edges);
  s_ndsp++;
  dsp_write(dsp, adr, val);
}
static uint8_t harness_dsp_read(Dsp *dsp, uint8_t adr) {
  const uint8_t v = dsp_read(dsp, adr);
  if (s_log && ((adr & 0xf) == 8 || (adr & 0xf) == 9 || adr == 0x7c))
    fprintf(s_log, "E %llx %02x %02x %lx\n", (unsigned long long)H_NOW(), adr, v, s_edges);
  return v;
}
static uint32_t s_seen[64]; static int s_seen_n;
static uint64_t s_frame;
static uint8_t s_unread;   /* --ordered: ports written and not read since */
static uint64_t s_held[3]; /* writes held; cycles spent holding; holds that ran out */
static void harness_port_read(uint8_t port, uint8_t val) {
  /* --ordered: the SPC700 has taken in what was written once it is back at
   * a port read it has already made since the last write went in: it is
   * polling again. One read is not enough: the boot ROM reads port 0 three
   * times before it acts on a block's end. */
  {
    const uint32_t key = (uint32_t)s_apu->spc->pc << 2 | (port & 3u);
    int i;
    for (i = 0; i < s_seen_n; i++) if (s_seen[i] == key) break;
    if (i < s_seen_n) s_unread = 0;
    else if (s_seen_n < 64) s_seen[s_seen_n++] = key;
  }
  if (s_log) fprintf(s_log, "%c %llx %04x %d %02x\n", skipped() ? 'r' : 'R', (unsigned long long)H_NOW(),
                     s_apu->spc->pc, port, val);
}
static uint8_t s_poll; static uint64_t s_poll_at;   /* ports polled, and when one first changed (catch_up) */
static void harness_port_write(uint8_t port, uint8_t val) {
  if (s_poll >> (port & 3) & 1 && !s_poll_at && s_apu->outPorts[port & 3] != val) s_poll_at = H_NOW();
  if (s_log) fprintf(s_log, "%c %llx %04x %d %02x\n", skipped() ? 'o' : 'O', (unsigned long long)H_NOW(),
                     s_apu->spc->pc, port, val);
  s_nout++;
}
static int s_watch_pc = -1;
static void step(void) {
  /* (--pc: the registers each time an instruction starts there.) */
  if (s_watch_pc >= 0 && s_apu->spc->pc == s_watch_pc && !s_apu->cpuCyclesLeft && s_log)
    fprintf(s_log, "P %llx %02x %02x %02x\n", (unsigned long long)s_apu->cycles, s_apu->spc->a, s_apu->spc->x, s_apu->spc->y);
  apu_cycle(s_apu);
}
#if SNESRECOMP_SPC_HLE
#ifndef HARNESS_CATCHUP
#define HARNESS_CATCHUP 4096u   /* the longest catch-up, in SPC cycles (a frame is some 17,000) */
#endif
/* A catch-up; about one in two by way of apu_runAhead (the 65816 polls some
 * of the ports), which must stop a cycle after the first change of one of
 * them, and at no other place before its end. */
static unsigned long s_ahead[2];
static void catch_up(uint32_t n, bool hle) {
  static uint32_t rnd = 7;
  rnd = rnd * 1664525u + 1013904223u;
  const uint8_t mask = (uint8_t)(rnd >> 20 & 15u);
  if (rnd >> 28 & 1 && mask) {
    uint8_t was[4]; bool changed;
    memcpy(was, s_apu->outPorts, 4);
    const uint64_t from = s_apu->cycles;
    s_poll = mask; s_poll_at = 0;
    const bool ran = apu_runAhead(s_apu, s_apu->portClock + n, mask, &changed);
    s_poll = 0;
    if (ran) {
      const bool is = s_poll_at != 0;
      if (changed != is || (is && s_apu->cycles != s_poll_at + 1u) || s_apu->cycles > from + n) {
        fprintf(stderr, "a run ahead from %llx, %u cycles, ports %x: %s at %llx, a port changed at %llx\n", (unsigned long long)from, n, mask,
                changed ? "a change" : "none", (unsigned long long)s_apu->cycles, (unsigned long long)s_poll_at);
        exit(1);
      }
      s_ahead[is]++;
      return;
    }
  }
  if (hle) spc_hle_run(s_apu, n); else apu_runCycles(s_apu, n);
}
/* (The driver interpreted: in catch-ups like the runtime's, not a cycle at a time.) */
static void run_to(uint64_t cycle) {
  while (s_apu->cycles < cycle) {
    uint64_t n = cycle - s_apu->cycles;
    if (!spc_hle_active()) { catch_up(n > 61 ? 61 : (uint32_t)n, false); continue; }
    catch_up(n > HARNESS_CATCHUP ? HARNESS_CATCHUP : (uint32_t)n, true);
  }
}
/* On towards the last queued port write, in catch-ups of many lengths: one
 * cycle at a time every access would be at a catch-up's end, and what the
 * runtime does inside one would not be tested. */
static void run_queue(void) {
  static uint32_t rnd = 1;
  const uint64_t last = s_apu->portQueue[(s_apu->portQTail - 1u) & (APU_PORT_QUEUE_LEN - 1)].target_cycle;
  const uint64_t to = last > s_apu->portClock ? last - s_apu->portClock : 0;
  if (!spc_hle_active() || to < 2) {   /* (the interpreter: watched for the main loop, which takes more than a cycle here and there) */
    if (to >= 2) catch_up(to > 61 ? 61 : (uint32_t)to, false); else step();
    return;
  }
  rnd = rnd * 1664525u + 1013904223u;
  const uint32_t n = 1u + (rnd >> 16) % ((rnd >> 8 & 3) ? HARNESS_CATCHUP : 64u);
  catch_up(n < to ? n : (uint32_t)to, true);
}
#else
static void run_queue(void) { step(); }
static void run_to(uint64_t cycle) { while (s_apu->cycles < cycle) step(); }
#endif

static uint8_t *s_rom;
static size_t s_rom_size;
static const uint8_t *rom_ptr(unsigned bank, unsigned adr) {   /* LoROM */
  const size_t off = ((size_t)(bank & 0x7f) << 15) | (adr & 0x7fff);
  if (off >= s_rom_size) { fprintf(stderr, "ROM address %02x:%04x out of range\n", bank, adr); exit(1); }
  return s_rom + off;
}

/* As RtlUploadSpcImageFromDpInternal (runner/src/common_rtl.c). */
static void upload(unsigned bank, unsigned adr, int live, uint64_t end_cycle, unsigned end_pc) {
  Apu *apu = s_apu;
  const uint8_t *p = rom_ptr(bank, adr);
  const bool ipl_phase = apu->romReadable;
  uint16_t final_pc = 0;
  while (apu->portQHead != apu->portQTail) step();
  const uint8_t request = apu->inPorts[1];
  if (live && !ipl_phase) {
    for (;;) {
      if (apu->outPorts[0] == 0xaa && apu->outPorts[1] == 0xbb) break;
      if (apu->inPorts[1] != request) apu_writePortNow(apu, 1, request);
      step();
    }
  }
  apu_clearPortQueue(apu);
  unsigned blocks = 0, bytes = 0;
  for (;;) {
    const uint16_t n = (uint16_t)(p[0] | p[1] << 8), target = (uint16_t)(p[2] | p[3] << 8);
    p += 4;
    if (!n) { final_pc = target; break; }
    for (unsigned i = 0; i < n; i++) apu->ram[(uint16_t)(target + i)] = p[i];
    if (s_log) fprintf(s_log, "U %llx %04x %04x %lx\n", (unsigned long long)apu->cycles, target, n, (unsigned long)(p - s_rom));
    p += n; blocks++; bytes += n;
  }
  if (ipl_phase) {
    memset(apu->inPorts, 0, 4);
    memset(apu->outPorts, 0, sizeof apu->outPorts);
    apu->romReadable = false;
    apu->cpuCyclesLeft = 0;
    if (final_pc) {
      apu->spc->a = apu->spc->x = apu->spc->y = 0;
      if (apu->spc->sp == 0) apu->spc->sp = 0xef;
      apu->spc->pc = final_pc;
#if SNESRECOMP_SPC_HLE
      spc_hle_reset();   /* (as common_rtl.c) */
#endif
    }
  } else if (live) {
    apu_writePortNow(apu, 2, (uint8_t)final_pc);
    apu_writePortNow(apu, 3, (uint8_t)(final_pc >> 8));
    apu_writePortNow(apu, 1, 0);
    apu_writePortNow(apu, 0, 0xcc);
    while (apu->outPorts[0] != 0xcc) step();
    memset(apu->inPorts, 0, 4);
  } else {
    memset(apu->inPorts, 0, 4);
    memset(apu->outPorts, 0, sizeof apu->outPorts);
  }
  if (s_log) fprintf(s_log, "X %llx %d %04x %02x %02x %02x %02x\n", (unsigned long long)apu->cycles, (int)ipl_phase, final_pc,
                     apu->outPorts[0], apu->outPorts[1], apu->outPorts[2], apu->outPorts[3]);
  fprintf(stderr, "upload %02x:%04x: %u blocks, %u bytes, ends at cycle %llx (recorded %llx), pc %04x (recorded %04x)\n",
          bank, adr, blocks, bytes, (unsigned long long)apu->cycles, (unsigned long long)end_cycle,
          apu->spc->pc, end_pc);
}

int main(int argc, char **argv) {
  if (argc < 3) { fprintf(stderr, "usage: harness ROM TRACE [--log OUT] [--aram FILE@CYCLE] [--pc ADDR]\n"); return 2; }
  const char *aram_file = NULL; uint64_t aram_cycle = 0; long ordered = 0; uint64_t frame_cycles = 0;
  for (int i = 3; i + 1 < argc; i += 2) {
    if (!strcmp(argv[i], "--log")) s_log = fopen(argv[i + 1], "w");
    else if (!strcmp(argv[i], "--pc")) s_watch_pc = (int)strtol(argv[i + 1], NULL, 16);
    else if (!strcmp(argv[i], "--skip")) sscanf(argv[i + 1], "%x-%x", &s_skip_lo, &s_skip_hi);
    else if (!strcmp(argv[i], "--ordered")) ordered = strtol(argv[i + 1], NULL, 0);
    else if (!strcmp(argv[i], "--frame")) frame_cycles = strtoull(argv[i + 1], NULL, 0);
    else if (!strcmp(argv[i], "--aram")) {
      char *at = strchr(argv[i + 1], '@');
      if (!at) return 2;
      *at = 0; aram_file = argv[i + 1]; aram_cycle = strtoull(at + 1, NULL, 16);
    }
  }
  FILE *f = fopen(argv[1], "rb");
  if (!f) { perror(argv[1]); return 1; }
  fseek(f, 0, SEEK_END); s_rom_size = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
  const size_t skip = s_rom_size & 0x7fff;   /* (a copier header) */
  s_rom = malloc(s_rom_size);
  if (fread(s_rom, 1, s_rom_size, f) != s_rom_size) return 1;
  fclose(f);
  s_rom += skip; s_rom_size -= skip;

  s_apu = apu_init();
  apu_reset(s_apu);
#if SNESRECOMP_SPC_HLE
#endif
  FILE *t = fopen(argv[2], "r");
  if (!t) { perror(argv[2]); return 1; }
  char line[256];
  unsigned up_bank = 0, up_adr = 0; int up_live = 0;
  bool dumped = false;
  while (fgets(line, sizeof line, t)) {
    unsigned long long cyc, clk; unsigned a, b, c, d;
    if (aram_file && !dumped && s_apu->cycles >= aram_cycle) {
      FILE *o = fopen(aram_file, "wb"); fwrite(s_apu->ram, 1, 0x10000, o); fclose(o); dumped = true;
    }
    if (ordered && sscanf(line, "PW %llx %x %x", &cyc, &a, &b) == 3) {
      /* Running time comes from frames only: at each frame's end the SPC700
       * is brought up to that frame's share. Within a frame the trace's
       * times are not used. */
      if (frame_cycles && cyc / frame_cycles > s_frame) {
        s_frame = cyc / frame_cycles;
        while (s_apu->cycles < s_frame * frame_cycles) step();
      }
      if (s_unread >> (a & 3) & 1) {
        const uint64_t from = s_apu->cycles;
        while ((s_unread >> (a & 3) & 1) && s_apu->cycles - from < (uint64_t)ordered) step();
        s_held[0]++; s_held[1] += s_apu->cycles - from;
        if (s_unread >> (a & 3) & 1) s_held[2]++;
      }
      apu_writePortNow(s_apu, (uint8_t)a, (uint8_t)b);
      s_unread |= (uint8_t)(1u << (a & 3)); s_seen_n = 0;
    } else if (sscanf(line, "PW %llx %x %x", &cyc, &a, &b) == 3) {
      /* (Queued with its recorded target, as the run had it.) */
      while (apu_portQueueDepth(s_apu) >= APU_PORT_QUEUE_LEN) run_queue();
      ApuPortWrite *w = &s_apu->portQueue[s_apu->portQTail & (APU_PORT_QUEUE_LEN - 1)];
      w->target_cycle = cyc; w->port = (uint8_t)a; w->val = (uint8_t)b;
      s_apu->portQTail++;
    } else if (sscanf(line, "UP0 %llx %llx %x:%x %u %u", &cyc, &clk, &a, &b, &c, &d) == 6) {
      run_to(cyc);
      up_bank = a; up_adr = b; up_live = (int)d;
    } else if (sscanf(line, "UP1 %llx %llx %x %x", &cyc, &clk, &a, &b) == 4) {
      upload(up_bank, up_adr, up_live, cyc, b);
    }
  }
  while (s_apu->portQHead != s_apu->portQTail) run_queue();
  if (ordered) {
    const uint64_t from = s_apu->cycles;
    while (s_apu->cycles - from < 200000u) step();   /* (time for an answer to the last write) */
    fprintf(stderr, "ordered: %llu writes held for a read, %llu SPC cycles in all, %llu not read in time\n",
            (unsigned long long)s_held[0], (unsigned long long)s_held[1], (unsigned long long)s_held[2]);
  }
  if (aram_file && !dumped) { FILE *o = fopen(aram_file, "wb"); fwrite(s_apu->ram, 1, 0x10000, o); fclose(o); }
  fprintf(stderr, "ran to cycle %llx: %llu S-DSP writes, %llu port replies\n",
          (unsigned long long)s_apu->cycles, (unsigned long long)s_ndsp, (unsigned long long)s_nout);
#if SNESRECOMP_SPC_HLE
  fprintf(stderr, "the interpreter: %u passes, %u counts above 1 (a polling loop: quiet turns not run), %u hand-overs to the SPC700, %u taken back\n",
          g_spc_hle_stats[0], g_spc_hle_stats[1], g_spc_hle_stats[2], g_spc_hle_stats[3]);
  fprintf(stderr, "runs ahead: %lu to a changed port, %lu to their end\n", s_ahead[1], s_ahead[0]);
#endif
  return 0;
}
