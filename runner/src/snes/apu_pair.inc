/* Both CPUs in one small loop (included by apu.c).
 *
 * A sound upload is a handshake a byte: the 65816 writes a byte and its
 * number, polls until the SPC700 has echoed the number, and so on, some
 * twenty instructions on each side. Going from one CPU to the other through
 * the interpreters, the bus and the queue cost many times those
 * instructions, most of it in the instruction cache. Here both are run by two
 * small functions, for as long as the 65816 does nothing but this.
 *
 * It knows no game's loop. The instructions are read from the live bytes of
 * both sides, one by one, and each is charged what it costs:
 * - the SPC700's: the common ones here, any other by spc_runOpcode, so any
 *   receiver will do;
 * - the 65816's: loads, stores, compares, counting and short branches, in
 *   plain memory and at the sound ports. At anything else, and when an event
 *   is near, the loop is left before that instruction, with both CPUs whole.
 *
 * What keeps it exact (the plain way is c8h_port and apu_runCycles_native):
 * - An access to a port is made at its instruction's start, in guest time
 *   converted as rtl_apu_guest_at does, refresh pauses paid up to there.
 * - The SPC700's instruction runs whole at its first cycle; a port write lands
 *   before the instruction that starts in its cycle; a sample edge (a
 *   multiple of 32) comes after the instruction that starts at it, and only
 *   once the SPC700's time has passed it.
 * - Where a write would move the anchor of guest time (apu_schedulePortWrite),
 *   the loop is left before it.
 * - A wait, a port's read with a branch back to it, lets the SPC700 run ahead
 *   to its first change of that port, as apu_runAhead does; the laps up to
 *   the first read that sees it are charged, not run. */
#include "apu_pair.h"
/* (for size: the two functions and what they call have to be in the
 * instruction cache together, docs/n64/CODE_SIZE.md, "Sound uploads") */
#pragma GCC push_options
#pragma GCC optimize ("Os")
#define APU_PAIR_FN(name) __attribute__((section(".text." #name), noinline))

typedef struct {
  uint32_t next;    /* the cycle (Apu.cycles) the next instruction starts at */
  uint32_t edge;    /* the next sample edge to make */
  uint32_t done;    /* the SPC700's time */
  bool stop;        /* it has changed a polled port */
} ApuPairSpc;

static APU_PAIR_FN(apu_pairEdges) uint32_t apu_pairEdges(Apu *apu, uint32_t edge, uint32_t to) {
  do {
    apu->cycles = edge;
    apu_dspEdge(apu);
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
        else if (spc->dspWatchSync[pc >> 11] >> (pc >> 8 & 7u) & 1u) code = NULL;
      }
      const uint32_t from = at;
      const uint8_t *const q = code + (pc & 0xffu);
      uint32_t adr, v, r;
      apu->cycles = at;
      if (!code || (pc & 0xffu) > 0xfcu) goto other;
#define PLAIN(ad) ((((ad) & 0xfff0u) != 0xf0u) && (ad) < 0xffc0u)
#define PORT(ad) (((ad) & 0xfffcu) == 0xf4u)
#define RD(ad) do { const uint32_t ad_ = (ad); if (PLAIN(ad_)) v = apu_spcReadRam(apu, (uint16_t)ad_); else if (PORT(ad_)) v = apu->inPorts[ad_ & 3u]; else goto other; } while (0)
#define ABS() (q[1] | (uint32_t)q[2] << 8)
      switch (q[0]) {
        case 0xe4: RD(q[1] | dp); pc += 2; at += 3; goto lda;
        case 0xe5: RD(ABS()); pc += 3; at += 4; goto lda;
        case 0xe8: v = q[1]; pc += 2; at += 2; goto lda;
        case 0xf4: RD(((q[1] + x) & 0xffu) | dp); pc += 2; at += 4; goto lda;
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
        case 0x2e: RD(q[1] | dp); at += 5; pc += 3; if (v != a) { pc += (uint32_t)(int8_t)q[2]; at += 2; } pc &= 0xffffu; continue;   /* CBNE dp */
        case 0xd0: v = (nz & 0xffu) != 0; goto branch;
        case 0xf0: v = (nz & 0xffu) == 0; goto branch;
        case 0x10: v = (nz & 0x180u) == 0; goto branch;
        case 0x30: v = (nz & 0x180u) != 0; goto branch;
        case 0x90: v = !c; goto branch;
        case 0xb0: v = c; goto branch;
        case 0x2f: pc = (pc + 2u + (uint32_t)(int8_t)q[1]) & 0xffffu; at += 4; continue;
        case 0x5f: pc = ABS(); at += 3; continue;
        default: goto other;
      }
    lda: a = nz = v; continue;
    ldx: x = nz = v; continue;
    ldy: y = nz = v; continue;
    cmp: c = r >= v; nz = (r - v) & 0xffu; continue;
    branch: pc += 2; at += 2; if (v) { pc += (uint32_t)(int8_t)q[1]; at += 2; } pc &= 0xffffu; continue;
    store_read:   /* (these read the address first: a read that counts only for what other() is for) */
      if (PLAIN(adr)) (void)apu_spcReadRam(apu, (uint16_t)adr);
      else if (!PORT(adr)) { at = from; goto other_again; }
    store:
      if (PORT(adr)) {
        r = adr & 3u;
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
#undef RD
#undef ABS
#undef PORT
#undef PLAIN
  }
  if ((int32_t)(to - edge) > 0) edge = apu_pairEdges(apu, edge, to);
  if ((int32_t)(to - s->done) > 0) s->done = to;
  s->next = at; s->edge = edge;
}

bool apu_pairReady(const Apu *apu) {
#if SNESRECOMP_SPC_HLE
  if (!spc_hle_lle_now(apu)) return false;
#endif
  return apu->portTimeValid && apu->portQHead == apu->portQTail;
}

/* (rtl_apu_guest_at's two numbers, and how far they are good for) */
enum { kPairK = 2136, kPairD = 44671, kPairSpan = 2000000, kPairAhead = 512, kPairMargin = 200 };

/* cpu_region_speed, for plain memory */
static inline uint32_t apu_pairSpeed(uint32_t adr, uint32_t fast) {
  return (adr & 0x800000u) && (adr & 0x408000u) ? fast : 8u;
}

/* The 65816 from p->pc on, and the SPC700 with it. The caller has asked
 * apu_pairReady, and that the SPC700's clock for p->t is no earlier than the
 * last port write's. */
APU_PAIR_FN(apu_pairRun) void apu_pairRun(Apu *apu, ApuPair *p) {
  ApuPairSpc s;
  const uint32_t cyc0 = apu->cycles;
  s.done = cyc0; s.next = cyc0 + apu->cpuCyclesLeft; s.edge = (cyc0 + 31u) & ~31u;
  s.stop = false;
  /* the SPC's cycle for guest time 0 */
  const uint32_t zero = cyc0 + (uint32_t)(p->target0 - apu->portClock);
#define CYCLE(t_) (zero + (uint32_t)(((uint64_t)(t_) * 0x187b5f54full) >> 37))
  uint32_t a = p->a, x = p->x, y = p->y, nz = p->nz, c = p->c, pc = p->pc, t = p->t, phase = p->phase, n = 0;
  uint32_t m8 = p->mx >> 1 & 1u, x8 = p->mx & 1u;
  uint32_t page = ~0u, speed = 0, dpage = ~0u, dspeed = 0;
  uint32_t pauses = 0, read_pauses = 0, lands = 0;
  const uint8_t *code = NULL;
  const uint32_t dl = (p->d & 0xffu) != 0;
  const uint32_t limit = (p->event < kPairSpan ? p->event : kPairSpan) - kPairMargin;
  p->reads = p->writes = 0; p->read_t = t; p->seen = 0; p->write_t = ~0u; p->last = pc;
  while ((int32_t)(limit - t) > 0) {
    if (pc >> 13 != page) {
      page = pc >> 13;
      code = p->page[page];
      if (!code || !(pc & 0x8000u) || (pc >> 17) == 0x3fu) break;   /* (ROM only) */
      speed = apu_pairSpeed(pc, p->fast);
    }
    const uint32_t o = pc & 0x1fffu;
    if (o > 0x1ffcu) break;
    const uint8_t *const q = code + o;
    const uint32_t op = q[0];
    uint32_t len, cyc = p->cycles[op], adr, v, r, acc = 1, bus, wide, mask = 0;
#define ABS() (q[1] | (uint32_t)q[2] << 8)
#define DP() do { adr = (p->d + q[1]) & 0xffffu; if (adr >= 0x1ffcu) goto out; len = 2; cyc += dl; } while (0)
#define PTR(k) (p->wram[adr + (k)])
    if (op & 1u) {
      if ((op & 0x60u) == 0x60u && op != 0xebu) goto out;   /* (ADC, SBC) */
      wide = !m8;
      switch (op & 0x1fu) {
        case 0x05: DP(); break;
        case 0x0d: adr = p->db << 16 | ABS(); len = 3; break;
        case 0x0f: adr = (uint32_t)q[3] << 16 | ABS(); len = 4; break;
        case 0x09: if (op == 0x89u) goto out; adr = ~0u; len = 2u + wide; cyc += wide; acc = 0; bus = 0; v = wide ? ABS() : q[1]; goto have;
        case 0x17: case 0x07:
          DP(); v = PTR(0) | (uint32_t)PTR(1) << 8 | (uint32_t)PTR(2) << 16;
          adr = (v + (op & 0x10u ? y : 0u)) & 0xffffffu; acc = 4; break;
        case 0x11:
          DP(); v = PTR(0) | (uint32_t)PTR(1) << 8;
          adr = ((p->db << 16 | v) + y) & 0xffffffu; acc = 3;
          if (op != 0x91u && (!x8 || ((v + y) ^ v) >> 8)) cyc++;
          break;
        case 0x1f: adr = (((uint32_t)q[3] << 16 | ABS()) + x) & 0xffffffu; len = 4; break;
        case 0x1d: case 0x19:
          r = (op & 4u) ? x : y; v = ABS();
          adr = ((p->db << 16 | v) + r) & 0xffffffu; len = 3;
          if (op >> 5 != 4u && (!x8 || ((v + r) ^ v) >> 8)) cyc++;
          break;
        case 0x0b:
          if (op != 0xebu) goto out;   /* XBA */
          a = (a >> 8 | a << 8) & 0xffffu; nz = (a & 0xffu) << 8; goto one;
        default: goto out;
      }
      bus = (acc - 1u) * 8u;
      if (op >> 5 == 4u) { v = a; goto store; }
      goto load;
    }
    switch (op) {
      case 0xa2: case 0xa0: case 0xe0: case 0xc0:
        wide = !x8; adr = ~0u; len = 2u + wide; cyc += wide; acc = 0; bus = 0; v = wide ? ABS() : q[1]; goto have;
      case 0xa6: case 0xa4: case 0xe4: case 0xc4: wide = !x8; DP(); bus = 0; goto load;
      case 0xae: case 0xac: case 0xec: case 0xcc: wide = !x8; adr = p->db << 16 | ABS(); len = 3; bus = 0; goto load;
      case 0x86: wide = !x8; v = x; DP(); bus = 0; goto store;
      case 0x84: wide = !x8; v = y; DP(); bus = 0; goto store;
      case 0x64: wide = !m8; v = 0; DP(); bus = 0; goto store;
      case 0x8e: wide = !x8; v = x; adr = p->db << 16 | ABS(); len = 3; bus = 0; goto store;
      case 0x8c: wide = !x8; v = y; adr = p->db << 16 | ABS(); len = 3; bus = 0; goto store;
      case 0x9c: wide = !m8; v = 0; adr = p->db << 16 | ABS(); len = 3; bus = 0; goto store;
      case 0xe6: case 0xc6: {   /* INC dp, DEC dp */
        DP();
        wide = !m8; cyc += 2u * wide; acc = 2u + 2u * wide; bus = acc * 8u;
        v = PTR(0) | (wide ? (uint32_t)PTR(1) << 8 : 0u);
        v += op == 0xe6u ? 1u : ~0u;
        p->wram[adr] = (uint8_t)v; if (wide) p->wram[adr + 1u] = (uint8_t)(v >> 8);
        p->writes += 1u + wide;
        nz = wide ? v & 0xffffu : (v & 0xffu) << 8;
        goto charge; }
      case 0xe8: x = (x + 1u) & (x8 ? 0xffu : 0xffffu); r = x; goto index;
      case 0xca: x = (x - 1u) & (x8 ? 0xffu : 0xffffu); r = x; goto index;
      case 0xc8: y = (y + 1u) & (x8 ? 0xffu : 0xffffu); r = y; goto index;
      case 0x88: y = (y - 1u) & (x8 ? 0xffu : 0xffffu); r = y; goto index;
      case 0xaa: x = a & (x8 ? 0xffu : 0xffffu); r = x; goto index;
      case 0xa8: y = a & (x8 ? 0xffu : 0xffffu); r = y; goto index;
      index: nz = x8 ? r << 8 : r; goto one;
      case 0x1a: r = a + 1u; goto acc;
      case 0x3a: r = a - 1u; goto acc;
      case 0x8a: r = x; goto acc;
      case 0x98: r = y; goto acc;
      acc:
        if (m8) { a = (a & 0xff00u) | (r & 0xffu); nz = (r & 0xffu) << 8; }
        else a = nz = r & 0xffffu;
        goto one;
      case 0x18: c = 0; goto one;
      case 0x38: c = 1; goto one;
      case 0xea:
      one: len = 1; acc = 0; bus = 0; goto charge;
      case 0xc2: case 0xe2:
        r = q[1];
        if (r & 0xceu) goto out;   /* (M, X and C only) */
        v = op == 0xe2u;
        if (r & 0x20u) m8 = v;
        if (r & 0x10u) { x8 = v; if (v) { x &= 0xffu; y &= 0xffu; } }
        if (r & 1u) c = v;
        len = 2; acc = 0; bus = 0; goto charge;
      case 0xd0: v = (nz & 0xffffu) != 0; goto branch;
      case 0xf0: v = (nz & 0xffffu) == 0; goto branch;
      case 0x10: v = nz < 0x8000u; goto branch;
      case 0x30: v = nz >= 0x8000u; goto branch;
      case 0x90: v = !c; goto branch;
      case 0xb0: v = c; goto branch;
      case 0x80: v = 1; cyc--; goto branch;   /* (BRA's cycles have the one a taken branch adds) */
      branch:
        cyc += v; acc = 0; bus = 0; len = 2;
        if (v) { p->last = pc; n++; pc = (pc & 0xff0000u) | ((pc + 2u + (uint32_t)(int8_t)q[1]) & 0xffffu); goto charged; }
        goto charge;
      default: goto out;
    }
  load:
    /* (a word's second byte: in the same page, or left) */
    acc += wide; cyc += wide;
    if (wide && (adr & 0x1fffu) == 0x1fffu) goto out;
    {
      const uint8_t *const m = p->page[adr >> 13];
      if (m) {
        if (adr >> 13 != dpage) { dpage = adr >> 13; dspeed = apu_pairSpeed(adr, p->fast); }
        v = m[adr & 0x1fffu] | (wide ? (uint32_t)m[(adr & 0x1fffu) + 1u] << 8 : 0u);
        bus += dspeed << wide;
      } else {
        if ((adr & 0x40ffc0u) != 0x2140u || (wide && (adr & 0x3fu) == 0x3fu)) goto out;
        const uint32_t cy = CYCLE(t);
        if ((int32_t)(cy - s.done) > 0) apu_pairSpc(apu, &s, cy, 0);
        r = adr & 3u;
        v = apu->outPorts[r]; mask = 1u << r;
        if (wide) { r = (r + 1u) & 3u; v |= (uint32_t)apu->outPorts[r] << 8; mask |= 1u << r; }
        bus += 6u << wide;
        p->seen |= (uint8_t)mask; p->reads++; p->read_t = t; read_pauses = pauses;
        p->bus = wide ? v >> 8 : v; p->bus_adr = adr;
      }
    }
  have:
    {
      const uint32_t all = wide ? 0xffffu : 0xffu;
      if (op & 1u) {
        switch (op >> 5) {
          case 5: a = wide ? v : (a & 0xff00u) | v; break;
          case 0: v |= a & all; a |= v; break;
          case 1: v &= a; a = wide ? v : (a & 0xff00u) | v; break;
          case 2: v ^= a & all; a = wide ? v : (a & 0xff00u) | v; mask = 0; break;   /* (each lap another A: no wait) */
          default: r = a & all; c = r >= v; v = (r - v) & all; break;
        }
      } else if ((op & 0xf0u) == 0xa0u) { if (op & 2u) x = v; else y = v; }
      else { r = op & 0x20u ? x : y; c = r >= v; v = (r - v) & all; }
      nz = wide ? v : v << 8;
    }
    if (!mask) goto charge;
    /* A port's read. If a branch back to it follows and is taken, it is a wait. */
    {
      const uint32_t cost = len * speed + bus + (cyc > len + acc ? (cyc - len - acc) * 6u : 0u);
      p->last = pc; pc += len; n++;
      t += cost; phase += cost;
      if (phase >= 1364u) { phase -= 1364u; t += 40u; pauses++; }
      const uint8_t *const b = q + len;
      if (o + len > 0x1ffeu || (b[0] & 0x1fu) != 0x10u || (uint8_t)(b[1] + len + 2u)) continue;
      r = b[0] >> 6;
      r = r == 0 ? nz >= 0x8000u : r == 1 ? p->v : r == 2 ? c : (nz & 0xffffu) == 0;
      if (r != (uint32_t)(b[0] >> 5 & 1u)) continue;
      const uint32_t lap = cost + 2u * speed + 6u;
      /* (so that the read that sees it is made in here: until then the port
       * shows too early what it will be) */
      if ((int32_t)(limit - t) <= (int32_t)(lap + 42u)) break;
      const uint32_t end = CYCLE(limit - lap - 42u);
      uint32_t to = s.done + kPairAhead;
      if ((int32_t)(to - end) > 0) to = end;
      if ((int32_t)(to - s.done) <= 0) break;
      s.stop = false;
      apu_pairSpc(apu, &s, to, mask);
      if (!s.stop) break;   /* (a longer wait: c8h_port's) */
      /* the first clock whose guest time has the change */
      const uint32_t sees = ((s.done - zero) * kPairD + kPairK - 1u) / kPairK;
      pc -= len; t -= cost; n--;
      p->reads--;
      /* (back to that read, its cost in the lap; a pause it paid stays paid) */
      phase -= cost;   /* (may pass below 0: the lap's sum is what is looked at) */
      do {
        t += lap; phase += lap; n += 2u; p->reads++;
        if ((int32_t)phase >= 1364) { phase -= 1364u; t += 40u; pauses++; }
      } while (t < sees);
      p->last = pc + len;
      continue;
    }
  store:
    acc += wide; cyc += wide;
    if (wide && (adr & 0x1fffu) == 0x1fffu) goto out;
    if ((adr >> 17) == 0x3fu || (!(adr & 0x400000u) && (adr & 0xffffu) < 0x2000u)) {
      uint8_t *const m = p->wram + ((adr >> 17) == 0x3fu ? adr & 0x1ffffu : adr & 0x1fffu);
      m[0] = (uint8_t)v; if (wide) m[1] = (uint8_t)(v >> 8);
      bus += 8u << wide;
    } else {
      if ((adr & 0x40ffc0u) != 0x2140u || (wide && (adr & 0x3fu) == 0x3fu)) goto out;
      const uint32_t cy = CYCLE(t);
      if ((int32_t)(cy - s.done) < 0) goto out;   /* (the anchor would move) */
      apu_pairSpc(apu, &s, cy, 0);
      r = adr & 3u;
      if (wide) { apu->inPorts[(r + 1u) & 3u] = (uint8_t)(v >> 8); p->bus = v >> 8; } else p->bus = v;
      apu->inPorts[r] = (uint8_t)v;
      p->write_t = t; lands = cy; p->bus_adr = adr;
      bus += 6u << wide;
    }
    p->writes += 1u + wide;
  charge:
    p->last = pc; pc += len; n++;
  charged:
    {
      const uint32_t cost = len * speed + bus + (cyc > len + acc ? (cyc - len - acc) * 6u : 0u);
      t += cost; phase += cost;
      if (phase >= 1364u) { phase -= 1364u; t += 40u; pauses++; }
    }
  }
out:
#undef ABS
#undef DP
#undef PTR
  p->n = n;
  if (!n) { if (s.done == cyc0) return; }
  p->a = a; p->x = x; p->y = y; p->nz = nz; p->c = c; p->pc = pc; p->mx = m8 << 1 | x8;
  p->t = t; p->phase = phase;
  p->unread = t - p->read_t - 40u * (pauses - read_pauses);
  apu->cycles = s.done;
  apu->cpuCyclesLeft = (uint8_t)((int32_t)(s.next - s.done) > 0 ? s.next - s.done : 0);
  const uint64_t clock = apu->portClock;
  apu->portClock = clock + (s.done - cyc0);
  if (p->write_t != ~0u) {
    apu->portLastTarget = clock + (lands - cyc0);
    apu->portLastGuest = apu->portGuestAnchor + (apu->portLastTarget - apu->portTargetAnchor);
  }
  apu_native_timers_sync(apu);
#undef CYCLE
}
#pragma GCC pop_options
