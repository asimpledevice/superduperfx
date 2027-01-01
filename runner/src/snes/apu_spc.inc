/* The SPC700's loop (included by apu_native.inc): instructions back to back
 * from the live bytes, from one moment to another. The common ones are here,
 * with the registers in the host's; any other is spc_runOpcode's. Both the
 * run loop (apu_runCycles_native) and the one that runs both CPUs
 * (apu_pair.inc) are made with it. An instruction runs whole at its first
 * cycle; a sample edge (a multiple of 32) comes after the instruction that
 * starts at it. Nothing of the 65816's may land on the way. */
/* (for size: docs/n64/CODE_SIZE.md, "Sound uploads") */
#pragma GCC push_options
#pragma GCC optimize ("Os")
/* (apu_cpuRead's and apu_cpuWrite's hooks: tests and host tools, not the N64's build) */
#if SNESRECOMP_AUDIO_TRACE_HOOKS
#define SPC_TRACE(what, port, val) (spc->pc = (uint16_t)pc, audio_trace_on_spc_port_##what((uint8_t)(port), (uint8_t)(val)))
#else
#define SPC_TRACE(what, port, val) ((void)0)
#endif
#define APU_PAIR_FN(name) __attribute__((section(".text." #name), noinline))
/* Measurement builds: cycles by address (SNESRECOMP_SPC_PC_PROFILE), and the
 * instructions run ([0] with the driver's interpreter on, [1] not). */
#if defined(SNESRECOMP_SPC_PC_PROFILE)
uint32_t g_spc_pc_cycles[0x10000];
uint32_t g_spc_skip_cycles, g_spc_skip_count, g_spc_run_cycles;
static uint32_t s_spc_note_pc = ~0u, s_spc_note_at;
#define SPC_NOTE(pc_, at_) do { \
    if (s_spc_note_pc != ~0u) { g_spc_pc_cycles[s_spc_note_pc] += (at_) - s_spc_note_at; g_spc_run_cycles += (at_) - s_spc_note_at; } \
    s_spc_note_pc = (pc_); s_spc_note_at = (at_); } while (0)
#elif defined(N64_SPCHLE_LOG)
uint32_t g_spc_ops_by[2];
bool spc_hle_active(void);
#define SPC_NOTE(pc_, at_) (g_spc_ops_by[!spc_hle_active()] += (pc_) != ~0u)
#elif SNESRECOMP_SPC_DIAGNOSTICS
#define SPC_NOTE(pc_, at_) do { if ((pc_) != ~0u) { g_spc_pc_histogram[pc_]++; if ((int)(pc_) > g_spc_pc_max_seen) g_spc_pc_max_seen = (int)(pc_); } } while (0)
#else
#define SPC_NOTE(pc_, at_) ((void)0)
#endif

typedef struct {
  uint32_t next;    /* the cycle (Apu.cycles) the next instruction starts at */
  uint32_t edge;    /* the next sample edge to make */
  uint32_t done;    /* the SPC700's time */
  bool stop;        /* it has changed a polled port */
  const uint8_t *waits;   /* kApuWaitRead: also stop where a wait may begin (apu_native_waitSkip); NULL: do not */
} ApuPairSpc;

static APU_PAIR_FN(apu_pairEdges) uint32_t apu_pairEdges(Apu *apu, uint32_t edge, uint32_t to) {
  do {
    apu->cycles = edge;
#if SNESRECOMP_APU_DEFER_DSP
    apu_dspEdge(apu);
#else
    APU_NATIVE_DSP_CYCLE(apu->dsp); APU_FE_EDGE(apu);
#endif
    edge += 32;
  } while ((int32_t)(to - edge) > 0);
  return edge;
}

/* The SPC700 up to cycle `to`, or to its first change of a port in mask: then
 * up to the cycle after that instruction's first. */
static APU_PAIR_FN(apu_pairSpc) void apu_pairSpc(Apu *apu, ApuPairSpc *s, uint32_t to, uint32_t mask) {
  Spc *const spc = apu->spc;
  uint8_t *const ram = apu->ram;
  uint32_t at = s->next, edge = s->edge;
  if ((int32_t)(to - at) > 0) {
    uint32_t a = spc->a, x = spc->x, y = spc->y, pc = spc->pc, c = spc->c, dp = (uint32_t)spc->p << 8;
    uint32_t nz = (uint32_t)spc->n << 8 | !spc->z;   /* Z: the low byte is 0; N: bit 7 or 8 */
    uint32_t page = ~0u;
    const uint8_t *code = NULL;
    do {
      if ((int32_t)(at - edge) > 0) { edge = apu_pairEdges(apu, edge, at); page = ~0u; }   /* (an edge can start a batch: new page marks) */
      if (pc >> 6 != page) {
        /* the code's page: RAM the S-DSP has nothing to write in, or the boot ROM */
        page = pc >> 6;
        code = ram + (pc & 0xff00u);
        if (pc >= 0xff00u && apu->romReadable) code = page == 0x3ffu && !spc->stopped ? bootRom - 0xc0 : NULL;
        else if (page == 3u || spc->stopped) code = NULL;   /* ($00C0's end is the I/O registers) */
#if SNESRECOMP_APU_DEFER_DSP
        else if (spc->dspWatchSync[pc >> 11] >> (pc >> 8 & 7u) & 1u) code = NULL;
#endif
      }
      const uint32_t from = at;
      const uint8_t *const q = code + (pc & 0xffu);
      uint32_t adr, v, r;
      apu->cycles = at;
      SPC_NOTE(pc, at);
      if (!code || (pc & 0xffu) > 0xfcu) goto other;
#define PLAIN(ad) ((((ad) & 0xfff0u) != 0xf0u) && (ad) < 0xffc0u)
#define PORT(ad) (((ad) & 0xfffcu) == 0xf4u)
#define RD(ad) do { const uint32_t ad_ = (ad); if (PLAIN(ad_)) v = apu_spcReadRam(apu, (uint16_t)ad_); else if (PORT(ad_)) { v = apu->inPorts[ad_ & 3u]; SPC_TRACE(read, ad_ & 3u, v); } else goto other; } while (0)
#define ABS() (q[1] | (uint32_t)q[2] << 8)
      /* (at least 86 opcodes are here: with fewer, GCC's -Os takes them for too
       * sparse for one table of addresses, and every instruction goes through
       * a tree of compares) */
      switch (q[0]) {
        case 0xe4: RD(q[1] | dp); pc += 2; at += 3; goto lda;
        case 0xe5: RD(ABS()); pc += 3; at += 4; goto lda;
        case 0xe8: v = q[1]; pc += 2; at += 2; goto lda;
        case 0xf4: RD(((q[1] + x) & 0xffu) | dp); pc += 2; at += 4; goto lda;
        case 0xf5: adr = ABS() + x; goto lda_at;
        case 0xf6: adr = ABS() + y;
        lda_at: adr &= 0xffffu; if (!PLAIN(adr)) goto other; v = apu_spcReadRam(apu, (uint16_t)adr); pc += 3; at += 5; goto lda;
        case 0xf7: {
          const uint32_t lo = q[1] | dp, hi = ((q[1] + 1u) & 0xffu) | dp;
          if (!PLAIN(lo) || !PLAIN(hi)) goto other;
          adr = apu_spcReadRam(apu, (uint16_t)lo);
          adr = ((adr | (uint32_t)apu_spcReadRam(apu, (uint16_t)hi) << 8) + y) & 0xffffu;
          if (!PLAIN(adr)) goto other;
          v = apu_spcReadRam(apu, (uint16_t)adr); pc += 2; at += 6; goto lda; }
        case 0xeb: RD(q[1] | dp); pc += 2; at += 3; goto ldy;
        case 0xec: RD(ABS()); pc += 3; at += 4; goto ldy;
        case 0x8d: v = q[1]; pc += 2; at += 2; goto ldy;
        case 0xf8: RD(q[1] | dp); pc += 2; at += 3; goto ldx;
        case 0xe9: RD(ABS()); pc += 3; at += 4; goto ldx;
        case 0xcd: v = q[1]; pc += 2; at += 2; goto ldx;
        case 0x64: RD(q[1] | dp); pc += 2; at += 3; r = a; goto cmp;
        case 0x65: RD(ABS()); pc += 3; at += 4; r = a; goto cmp;
        case 0x68: v = q[1]; pc += 2; at += 2; r = a; goto cmp;
        case 0x3e: RD(q[1] | dp); pc += 2; at += 3; r = x; goto cmp;
        case 0x1e: RD(ABS()); pc += 3; at += 4; r = x; goto cmp;
        case 0xc8: v = q[1]; pc += 2; at += 2; r = x; goto cmp;
        case 0x7e: RD(q[1] | dp); pc += 2; at += 3; r = y; goto cmp;
        case 0x5e: RD(ABS()); pc += 3; at += 4; r = y; goto cmp;
        case 0xad: v = q[1]; pc += 2; at += 2; r = y; goto cmp;
        case 0x78: RD(q[2] | dp); r = v; v = q[1]; pc += 3; at += 5; goto cmp;
        case 0x69: RD(q[2] | dp); r = v; RD(q[1] | dp); pc += 3; at += 6; goto cmp;
        case 0xc4: adr = q[1] | dp; v = a; pc += 2; at += 4; goto store_read;
        case 0xcb: adr = q[1] | dp; v = y; pc += 2; at += 4; goto store_read;
        case 0xd8: adr = q[1] | dp; v = x; pc += 2; at += 4; goto store_read;
        case 0xc5: adr = ABS(); v = a; pc += 3; at += 5; goto store_read;
        case 0xcc: adr = ABS(); v = y; pc += 3; at += 5; goto store_read;
        case 0xc9: adr = ABS(); v = x; pc += 3; at += 5; goto store_read;
        case 0xd5: adr = (ABS() + x) & 0xffffu; v = a; pc += 3; at += 6; goto store_read;
        case 0xd6: adr = (ABS() + y) & 0xffffu; v = a; pc += 3; at += 6; goto store_read;
        case 0xd7: {
          const uint32_t lo = q[1] | dp, hi = ((q[1] + 1u) & 0xffu) | dp;
          if (!PLAIN(lo) || !PLAIN(hi)) goto other;
          adr = apu_spcReadRam(apu, (uint16_t)lo);
          adr = ((adr | (uint32_t)apu_spcReadRam(apu, (uint16_t)hi) << 8) + y) & 0xffffu;
          v = a; pc += 2; at += 7; goto store_read; }
        case 0x8f: adr = q[2] | dp; v = q[1]; pc += 3; at += 5; goto store_read;
        case 0xfa: adr = q[2] | dp; if (!PLAIN(adr) && !PORT(adr)) goto other; RD(q[1] | dp); pc += 3; at += 5; goto store;
        case 0xaf: adr = x | dp; if (!PLAIN(adr) && !PORT(adr)) goto other; x = (x + 1u) & 0xffu; v = a; pc += 1; at += 4; goto store;
        case 0xab: case 0x8b:   /* INC dp, DEC dp */
          adr = q[1] | dp;
          if (!PLAIN(adr)) goto other;
          v = (apu_spcReadRam(apu, (uint16_t)adr) + (q[0] == 0xabu ? 1u : 0xffu)) & 0xffu;
          nz = v; pc += 2; at += 4; goto store;
        case 0x3a: case 0x1a: {   /* INCW dp, DECW dp */
          const uint32_t lo = q[1] | dp, hi = ((q[1] + 1u) & 0xffu) | dp;
          if (!PLAIN(lo) || !PLAIN(hi)) goto other;
          v = apu_spcReadRam(apu, (uint16_t)lo);
          v = ((v | (uint32_t)apu_spcReadRam(apu, (uint16_t)hi) << 8) + (q[0] == 0x3au ? 1u : 0xffffu)) & 0xffffu;
          nz = (v != 0) | (v >> 15) << 8;
          apu_spcWriteRam(apu, (uint16_t)lo, (uint8_t)v);
          apu_spcWriteRam(apu, (uint16_t)hi, (uint8_t)(v >> 8));
          page = ~0u; pc += 2; at += 6; continue; }
        case 0xfc: y = (y + 1u) & 0xffu; nz = y; pc += 1; at += 2; continue;
        case 0xdc: y = (y - 1u) & 0xffu; nz = y; pc += 1; at += 2; continue;
        case 0x3d: x = (x + 1u) & 0xffu; nz = x; pc += 1; at += 2; continue;
        case 0x1d: x = (x - 1u) & 0xffu; nz = x; pc += 1; at += 2; continue;
        case 0xbc: a = (a + 1u) & 0xffu; nz = a; pc += 1; at += 2; continue;
        case 0x9c: a = (a - 1u) & 0xffu; nz = a; pc += 1; at += 2; continue;
        case 0x5d: x = a; nz = a; pc += 1; at += 2; continue;
        case 0xfd: y = a; nz = a; pc += 1; at += 2; continue;
        case 0x7d: a = x; nz = a; pc += 1; at += 2; continue;
        case 0xdd: a = y; nz = a; pc += 1; at += 2; continue;
        case 0x28: v = a & q[1]; pc += 2; at += 2; goto lda;
        case 0x08: v = a | q[1]; pc += 2; at += 2; goto lda;
        case 0x48: v = a ^ q[1]; pc += 2; at += 2; goto lda;
        case 0x24: RD(q[1] | dp); v &= a; pc += 2; at += 3; goto lda;
        case 0x04: RD(q[1] | dp); v |= a; pc += 2; at += 3; goto lda;
        case 0x44: RD(q[1] | dp); v ^= a; pc += 2; at += 3; goto lda;
        case 0x00: pc += 1; at += 2; continue;
        case 0x20: dp = 0; spc->p = false; pc += 1; at += 2; continue;
        case 0x40: dp = 0x100u; spc->p = true; pc += 1; at += 2; continue;
        case 0x60: c = 0; pc += 1; at += 2; continue;
        case 0x80: c = 1; pc += 1; at += 2; continue;
        case 0x3f:   /* CALL */
          r = spc->sp; v = pc + 3u;
          apu_spcWriteRam(apu, (uint16_t)(0x100u | r), (uint8_t)(v >> 8));
          apu_spcWriteRam(apu, (uint16_t)(0x100u | ((r - 1u) & 0xffu)), (uint8_t)v);
          spc->sp = (uint8_t)(r - 2u);
          pc = ABS(); at += 8; page = ~0u; continue;
        case 0x6f:   /* RET */
          r = spc->sp; spc->sp = (uint8_t)(r + 2u);
          v = apu_spcReadRam(apu, (uint16_t)(0x100u | ((r + 1u) & 0xffu)));
          pc = v | (uint32_t)apu_spcReadRam(apu, (uint16_t)(0x100u | ((r + 2u) & 0xffu))) << 8; at += 5; continue;
        case 0x03: case 0x23: case 0x43: case 0x63: case 0x83: case 0xa3: case 0xc3: case 0xe3:   /* BBS, BBC */
        case 0x13: case 0x33: case 0x53: case 0x73: case 0x93: case 0xb3: case 0xd3: case 0xf3:
          RD(q[1] | dp);
          v = (v >> (q[0] >> 5) ^ q[0] >> 4) & 1u;
          at += 5; pc += 3; if (v) { pc += (uint32_t)(int8_t)q[2]; at += 2; } pc &= 0xffffu; continue;
        case 0xfe: y = (y - 1u) & 0xffu; v = y != 0; at += 2; goto branch;   /* DBNZ Y */
        case 0x2e: RD(q[1] | dp); at += 5; pc += 3; if (v != a) { pc += (uint32_t)(int8_t)q[2]; at += 2; } pc &= 0xffffu; continue;   /* CBNE dp */
        case 0xd0: v = (nz & 0xffu) != 0; goto branch;
        case 0xf0: v = (nz & 0xffu) == 0; goto branch;
        case 0x10: v = (nz & 0x180u) == 0; goto branch;
        case 0x30: v = (nz & 0x180u) != 0; goto branch;
        case 0x90: v = !c; goto branch;
        case 0xb0: v = c; goto branch;
        case 0x2f: pc = (pc + 2u + (uint32_t)(int8_t)q[1]) & 0xffffu; at += 4; if (q[1] & 0x80u) goto back; continue;
        case 0x5f: pc = ABS(); at += 3; continue;
        default: goto other;
      }
    lda: a = nz = v; continue;
    ldx: x = nz = v; continue;
    ldy: y = nz = v; continue;
    cmp: c = r >= v; nz = (r - v) & 0xffu; continue;
    branch: pc += 2; at += 2; if (!v) { pc &= 0xffffu; continue; } pc = (pc + (uint32_t)(int8_t)q[1]) & 0xffffu; at += 2; if (!(q[1] & 0x80u)) continue;
    back:   /* (gone back: to a read of a port or a timer, which may be a wait?) */
      if (s->waits && pc >> 6 == page && (pc & 0xffu) <= 0xfcu) {
        r = s->waits[code[pc & 0xffu]];
        if (r && code[(pc & 0xffu) + (r == 3u ? 2u : 1u)] >= 0xf4u && (int32_t)(to - at) > 0) to = at;
      }
      continue;
    store_read:   /* (these read the address first: a read that counts only for what other() is for) */
      if (PLAIN(adr)) (void)apu_spcReadRam(apu, (uint16_t)adr);
      else if (!PORT(adr)) { at = from; goto other_again; }
    store:
      if (PORT(adr)) {
        r = adr & 3u;
        SPC_TRACE(write, r, v);
        if (mask >> r & 1u && apu->outPorts[r] != v) { s->stop = true; to = from + 1u; }
        apu->outPorts[r] = (uint8_t)v;   /* (and into the RAM under it, as apu_cpuWrite) */
      }
      apu_spcWriteRam(apu, (uint16_t)adr, (uint8_t)v);
      page = ~0u;   /* (a store can bring the front end up to date, and that mark pages) */
      continue;
    other_again:
      pc = (uint32_t)(q - code) | (page << 6 & 0xff00u);
    other:
      spc->a = (uint8_t)a; spc->x = (uint8_t)x; spc->y = (uint8_t)y; spc->pc = (uint16_t)pc;
      spc->c = c; spc->z = !(nz & 0xffu); spc->n = (nz & 0x180u) != 0;
      g_apu_ahead_mask = (uint8_t)mask;
      at += (uint32_t)spc_runOpcode(spc);
      g_apu_ahead_mask = 0;
      if (g_apu_ahead_stop) { g_apu_ahead_stop = false; s->stop = true; to = from + 1u; }
      a = spc->a; x = spc->x; y = spc->y; pc = spc->pc; c = spc->c; dp = (uint32_t)spc->p << 8;
      nz = (uint32_t)spc->n << 8 | !spc->z;
      page = ~0u;
    } while ((int32_t)(to - at) > 0);
    spc->a = (uint8_t)a; spc->x = (uint8_t)x; spc->y = (uint8_t)y; spc->pc = (uint16_t)pc;
    spc->c = c; spc->z = !(nz & 0xffu); spc->n = (nz & 0x180u) != 0;
    SPC_NOTE(~0u, at);
#undef RD
#undef ABS
#undef PORT
#undef PLAIN
  }
  if ((int32_t)(to - edge) > 0) edge = apu_pairEdges(apu, edge, to);
  if ((int32_t)(to - s->done) > 0) s->done = to;
  s->next = at; s->edge = edge;
}
#pragma GCC pop_options
