
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <assert.h>

#include "dma.h"
#include "machine_static.h"
#ifndef SNESRECOMP_HDMA_DIRECT
#define SNESRECOMP_HDMA_DIRECT 1   /* 0: every HDMA byte through dma_transferByte (the reference) */
#endif
#include "snes.h"
#include "ppu.h"
#include "sdd1.h"
#include "../debug_server.h"

extern Ppu *g_ppu;
static DmaVramNotifyHook g_vram_notify_hook;

/* Debug logging gate: set SNESRECOMP_DMA_DEBUG=1 to enable the DMA config /
 * CGRAM / S-DD1 arm trace. Off by default — the trace fires for every DMA
 * the game starts and slows real runs down. */
static int dma_debug_enabled(void) {
    static int v = -1;
    if (v < 0) v = getenv("SNESRECOMP_DMA_DEBUG") ? 1 : 0;
    return v;
}

void dma_set_vram_notify_hook(DmaVramNotifyHook hook) {
  g_vram_notify_hook = hook;
}

static const int bAdrOffsets[8][4] = {
  {0, 0, 0, 0},
  {0, 1, 0, 1},
  {0, 0, 0, 0},
  {0, 0, 1, 1},
  {0, 1, 2, 3},
  {0, 1, 0, 1},
  {0, 0, 0, 0},
  {0, 0, 1, 1}
};

static const int transferLength[8] = {
  1, 2, 2, 4, 4, 4, 2, 4
};

static void dma_transferByte(Dma* dma, uint16_t aAdr, uint8_t aBank, uint8_t bAdr, bool fromB, int channel);

MACHINE_STATIC(Dma, machine_dma)

Dma* dma_init(Snes* snes) {
  /* calloc (not malloc): dma_saveload hashes the raw struct region incl.
   * DmaChannel padding bytes; leaving them uninitialized makes save-states
   * (and the co-sim state hash) nondeterministic run-to-run. */
  Dma* dma = machine_dma_new();
  dma->snes = snes;
  return dma;
}

void dma_free(Dma* dma) {
  machine_dma_delete(dma);
}

void dma_reset(Dma* dma) {
  dma->hdmaPendingInit = 0;
  for(int i = 0; i < 8; i++) {
    dma->channel[i].bAdr = 0xff;
    dma->channel[i].aAdr = 0xffff;
    dma->channel[i].aBank = 0xff;
    dma->channel[i].size = 0xffff;
    dma->channel[i].indBank = 0xff;
    dma->channel[i].tableAdr = 0xffff;
    dma->channel[i].repCount = 0xff;
    dma->channel[i].unusedByte = 0xff;
    dma->channel[i].dmaActive = false;
    dma->channel[i].hdmaActive = false;
    dma->channel[i].mode = 7;
    dma->channel[i].fixed = true;
    dma->channel[i].decrement = true;
    dma->channel[i].indirect = true;
    dma->channel[i].fromB = true;
    dma->channel[i].unusedBit = true;
    dma->channel[i].doTransfer = false;
    dma->channel[i].terminated = false;
    dma->channel[i].offIndex = 0;
  }
  dma->dmaTimer = 0;
  dma->dmaBusy = false;
}

void dma_saveload(Dma *dma, SaveLoadInfo *sli) {
  /* hdmaPendingInit moved channel from offset 8 to 10, adding two bytes
   * before dmaTimer and four more tail bytes to the old 216-byte snapshot.
   * Both layouts shipped as RTLS v7. The following PPU header identifies
   * the old layout without guessing from guest data. Write the newer layout
   * explicitly so future host struct alignment cannot change the wire again. */
  _Static_assert(sizeof(dma->channel) == 208, "DMA channel snapshot layout");
  uint8_t wire[222] = {0};
  uint32_t next[2] = {0};
  bool legacy = sli->peek && sli->peek(sli, 216, next, sizeof(next)) &&
      next[0] == 0x30555050u &&
      next[1] == PPU_SAVESTATE_REGS_SIZE + PPU_SAVESTATE_MEM_SIZE;
  size_t timer = legacy ? 208 : 210;
  memcpy(wire, dma->channel, sizeof(dma->channel));
  memcpy(wire + timer, &dma->dmaTimer, sizeof(dma->dmaTimer));
  memcpy(wire + timer + 4, &dma->dmaBusy, sizeof(dma->dmaBusy));
  sli->func(sli, wire, legacy ? 216 : sizeof(wire));
  memcpy(dma->channel, wire, sizeof(dma->channel));
  memcpy(&dma->dmaTimer, wire + timer, sizeof(dma->dmaTimer));
  memcpy(&dma->dmaBusy, wire + timer + 4, sizeof(dma->dmaBusy));
}

uint8_t dma_read(Dma* dma, uint16_t adr) {
  uint8_t c = (adr & 0x70) >> 4;
  switch(adr & 0xf) {
    case 0x0: {
      uint8_t val = dma->channel[c].mode;
      val |= dma->channel[c].fixed << 3;
      val |= dma->channel[c].decrement << 4;
      val |= dma->channel[c].unusedBit << 5;
      val |= dma->channel[c].indirect << 6;
      val |= dma->channel[c].fromB << 7;
      return val;
    }
    case 0x1: {
      return dma->channel[c].bAdr;
    }
    case 0x2: {
      return dma->channel[c].aAdr & 0xff;
    }
    case 0x3: {
      return dma->channel[c].aAdr >> 8;
    }
    case 0x4: {
      return dma->channel[c].aBank;
    }
    case 0x5: {
      return dma->channel[c].size & 0xff;
    }
    case 0x6: {
      return dma->channel[c].size >> 8;
    }
    case 0x7: {
      return dma->channel[c].indBank;
    }
    case 0x8: {
      return dma->channel[c].tableAdr & 0xff;
    }
    case 0x9: {
      return dma->channel[c].tableAdr >> 8;
    }
    case 0xa: {
      return dma->channel[c].repCount;
    }
    case 0xb:
    case 0xf: {
      return dma->channel[c].unusedByte;
    }
    default: {
      /* Soft for v2 boot: data-as-code reads occasionally hit invalid
       * DMA register offsets (e.g. \$430C/\$430E that don't exist).
       * Real fix is upstream — for now return 0 so boot continues. */
      return 0;
    }
  }
}

void dma_write(Dma* dma, uint16_t adr, uint8_t val) {
#if defined(SNESRECOMP_TRACE) && SNESRECOMP_TRACE
  if (dma_debug_enabled())
    fprintf(stderr, "[dma] write $43%02x=%02x (ch=%d)\n", adr & 0xff, val,
            (adr & 0x70) >> 4);
#endif
  uint8_t c = (adr & 0x70) >> 4;
  switch(adr & 0xf) {
    case 0x0: {
      dma->channel[c].mode = val & 0x7;
      dma->channel[c].fixed = val & 0x8;
      dma->channel[c].decrement = val & 0x10;
      dma->channel[c].unusedBit = val & 0x20;
      dma->channel[c].indirect = val & 0x40;
      dma->channel[c].fromB = val & 0x80;
      break;
    }
    case 0x1: {
      dma->channel[c].bAdr = val;
      break;
    }
    case 0x2: {
      dma->channel[c].aAdr = (dma->channel[c].aAdr & 0xff00) | val;
      if (dma_debug_enabled()) {
        static int dma_cfg2_log = 0;
        if (dma_cfg2_log < 40) {
          fprintf(stderr, "[DMA_CFG] ch%d $43%01X(aAdr_lo)=$%02X -> aAdr=$%04X\n",
                  c, adr & 0xf, val, dma->channel[c].aAdr);
          dma_cfg2_log++;
        }
      }
      break;
    }
    case 0x3: {
      dma->channel[c].aAdr = (dma->channel[c].aAdr & 0xff) | (val << 8);
      if (dma_debug_enabled()) {
        static int dma_cfg3_log = 0;
        if (dma_cfg3_log < 40) {
          fprintf(stderr, "[DMA_CFG] ch%d $43%01X(aAdr_hi)=$%02X -> aAdr=$%04X\n",
                  c, adr & 0xf, val, dma->channel[c].aAdr);
          dma_cfg3_log++;
        }
      }
      break;
    }
    case 0x4: {
      dma->channel[c].aBank = val;
      if (dma_debug_enabled()) {
        static int dma_cfg_log = 0;
        if (dma_cfg_log < 40) {
          fprintf(stderr, "[DMA_CFG] ch%d $43%01X(bank)=$%02X (was $%02X) src=$%02X:%04X\n",
                  c, adr & 0xf, val, dma->channel[c].aBank, val, dma->channel[c].aAdr);
          dma_cfg_log++;
        }
      }
      break;
    }
    case 0x5: {
      dma->channel[c].size = (dma->channel[c].size & 0xff00) | val;
      break;
    }
    case 0x6: {
      dma->channel[c].size = (dma->channel[c].size & 0xff) | (val << 8);
      break;
    }
    case 0x7: {
      dma->channel[c].indBank = val;
      break;
    }
    case 0x8: {
      dma->channel[c].tableAdr = (dma->channel[c].tableAdr & 0xff00) | val;
      break;
    }
    case 0x9: {
      dma->channel[c].tableAdr = (dma->channel[c].tableAdr & 0xff) | (val << 8);
      break;
    }
    case 0xa: {
      dma->channel[c].repCount = val;
      break;
    }
    case 0xb:
    case 0xf: {
      dma->channel[c].unusedByte = val;
      break;
    }
    default: {
      break;
    }
  }
}

void dma_doDma(Dma* dma) {
  if(dma->dmaTimer > 0) {
    dma->dmaTimer -= 2;
    return;
  }
  // figure out first channel that is active
  int i = 0;
  for(i = 0; i < 8; i++) {
    if(dma->channel[i].dmaActive) {
      break;
    }
  }
  if(i == 8) {
    // no active channels
    dma->dmaBusy = false;
    return;
  }

  // do channel i
  g_ppu_wlog_src = kPpuWlogDma;
  dma_transferByte(
    dma, dma->channel[i].aAdr, dma->channel[i].aBank,
    dma->channel[i].bAdr + bAdrOffsets[dma->channel[i].mode][dma->channel[i].offIndex++], dma->channel[i].fromB, i
  );
  g_ppu_wlog_src = kPpuWlogCpu;
  dma->channel[i].offIndex &= 3;
  dma->dmaTimer += 6; // 8 cycles for each byte taken, -2 for this cycle
  if(!dma->channel[i].fixed) {
    dma->channel[i].aAdr += dma->channel[i].decrement ? -1 : 1;
  }
  dma->channel[i].size--;
  if(dma->channel[i].size == 0) {
    dma->channel[i].offIndex = 0; // reset offset index
    dma->channel[i].dmaActive = false;
    dma->dmaTimer += 8; // 8 cycle overhead per channel
  }
}

#ifdef SNESRECOMP_INTERP_PROFILE
#include <time.h>
uint64_t dma_prof_bytes = 0;
double dma_prof_ms = 0.0;
#endif
static void dma_transferByte(Dma* dma, uint16_t aAdr, uint8_t aBank, uint8_t bAdr, bool fromB, int channel) {
#ifdef SNESRECOMP_INTERP_PROFILE
  clock_t _t0 = clock();
  { extern uint64_t dma_prof_bytes; extern double dma_prof_ms;
    dma_prof_bytes++; }
#endif
  if (fromB) {
    snes_write(dma->snes, (aBank << 16) | aAdr, snes_readBBus(dma->snes, bAdr));
  } else {
    uint8_t val;
    Cart* cart = dma->snes->cart;
    if (cart && cart->type == CART_SDD1 && cart->sdd1 && channel >= 0 && channel < 8) {
      if (sdd1_dma_active(cart->sdd1, channel)) {
        val = sdd1_dma_get_byte(cart->sdd1, channel);
        if (dma_debug_enabled()) {
          static int sdd1_vram_log = 0;
          if (sdd1_vram_log < 30) {
            fprintf(stderr, "[SDD1_DMA] ch%d bAdr=$%02X val=$%02X\n",
                    channel, bAdr, val);
            sdd1_vram_log++;
          }
        }
        debug_server_on_reg_write((uint16_t)(0x2100u + bAdr), val);
        snes_writeBBus(dma->snes, bAdr, val);
        return;
      }
    }
    val = snes_read(dma->snes, (aBank << 16) | aAdr);
    if (dma_debug_enabled() && (bAdr == 0x21 || bAdr == 0x22)) {
      static int cgram_dma_log = 0;
      if (cgram_dma_log < 30) {
        fprintf(stderr, "[DMA_CGRAM] ch%d bAdr=$%02X val=$%02X src=%02X:%04X fullAddr=%06X\n",
                channel, bAdr, val, aBank, aAdr, (aBank << 16) | aAdr);
        cgram_dma_log++;
      }
    }
    debug_server_on_reg_write((uint16_t)(0x2100u + bAdr), val);
    snes_writeBBus(dma->snes, bAdr, val);
  }
#ifdef SNESRECOMP_INTERP_PROFILE
  { extern uint64_t dma_prof_bytes; extern double dma_prof_ms;
    dma_prof_ms += 1000.0 * ((double)(clock() - _t0)) / CLOCKS_PER_SEC;
  }
#endif
}

/* HDMA uses a table descriptor per active channel. It is separate from the
 * regular-DMA cycle engine because the host invokes it at scanline edges. */
uint64_t dma_hdmaMasterEstimate(Dma* dma) {
  static const uint8_t bytesPerUnit[8] = {1, 2, 2, 4, 4, 4, 2, 4};
  uint64_t perLine = 0;
  bool any = false;
  for (int i = 0; i < 8; i++) {
    DmaChannel* ch = &dma->channel[i];
    if (!ch->hdmaActive) continue;
    any = true;
    perLine += 8u + 8u * bytesPerUnit[ch->mode & 7];
    if (ch->indirect) perLine += 16u;
  }
  return any ? (18u + perLine) * 224u + 128u : 0;
}

extern uint32_t g_hdma_prof[4];
static void dma_hdmaLoadDescriptor(Dma* dma, DmaChannel* ch) {
  g_hdma_prof[2]++;
  ch->repCount = snes_read(dma->snes, (ch->aBank << 16) | ch->tableAdr++);
  ch->terminated = ch->repCount == 0;
  if (ch->indirect && !ch->terminated) {
    ch->size = snes_read(dma->snes, (ch->aBank << 16) | ch->tableAdr++);
    ch->size |= snes_read(dma->snes, (ch->aBank << 16) | ch->tableAdr++) << 8;
  }
  ch->doTransfer = !ch->terminated;
}

void dma_initHdma(Dma* dma) {
  for (int i = 0; i < 8; i++) {
    DmaChannel* ch = &dma->channel[i];
    if (!ch->hdmaActive) continue;
    dma->hdmaPendingInit &= (uint8_t)~(1u << i);
    ch->tableAdr = ch->aAdr;
    dma_hdmaLoadDescriptor(dma, ch);
    ch->offIndex = 0;
  }
}

void dma_primeHdmaFirstLine(Dma* dma) {
  for (int i = 0; i < 8; i++) {
    DmaChannel* ch = &dma->channel[i];
    if (!ch->hdmaActive || ch->terminated || !ch->doTransfer) continue;
    DmaChannel save = *ch;
    int len = transferLength[ch->mode & 7];
    for (int j = 0; j < len; j++) {
      uint8_t bAdr = (uint8_t)(ch->bAdr + bAdrOffsets[ch->mode & 7][j]);
      g_ppu_wlog_src = kPpuWlogHdma;
      if (ch->indirect)
        dma_transferByte(dma, ch->size++, ch->indBank, bAdr, false, i);
      else
        dma_transferByte(dma, ch->tableAdr++, ch->aBank, bAdr, false, i);
      g_ppu_wlog_src = kPpuWlogCpu;
    }
    *ch = save;
  }
}

/* HDMA counters for a profile: bytes moved, channel-lines with a transfer,
 * table entries loaded, bytes that took the general path. */
uint32_t g_hdma_prof[4];

extern uint32_t g_ppu_reg_stamp[0x40];
#if SNESRECOMP_HDMA_DIRECT
typedef struct { uint8_t len, b0, mode, val[4]; uint32_t stamp[4]; } HdmaLast;
static HdmaLast s_hdma_last[8];   /* (len 0: none yet) */
#endif

/* The host's bytes for [adr, adr + len) of a bank when that is plain work
 * RAM with no wrap inside it; NULL otherwise (ROM, registers, a mapper). */
static const uint8_t *hdma_ram(Snes *snes, uint8_t bank, uint16_t adr, int len) {
  if (bank == 0x7e || bank == 0x7f)
    return (uint32_t)adr + (uint32_t)len <= 0x10000u ? &snes->ram[((uint32_t)(bank & 1) << 16) | adr] : NULL;
  if ((bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) && (uint32_t)adr + (uint32_t)len <= 0x2000u)
    return &snes->ram[adr];
  return NULL;
}

/* The next calls of dma_doHdma, up to n, that would only count lines down
 * on every channel: does them, and returns how many. */
int dma_hdmaCountDown(Dma* dma, int n) {
  for (int i = 0; i < 8; i++) {
    const DmaChannel* ch = &dma->channel[i];
    if (!ch->hdmaActive) continue;
    if (dma->hdmaPendingInit & (1u << i)) return 0;
    if (ch->terminated) continue;
    if (ch->doTransfer || (ch->repCount & 0x80) || ch->repCount <= 1) return 0;
    if (ch->repCount - 1 < n) n = ch->repCount - 1;   /* (the last one loads the next entry) */
  }
  for (int i = 0; i < 8; i++) {
    DmaChannel* ch = &dma->channel[i];
    if (ch->hdmaActive && !ch->terminated) ch->repCount = (uint8_t)(ch->repCount - n);
  }
  return n;
}

void dma_doHdma(Dma* dma) {
  for (int i = 0; i < 8; i++) {
    DmaChannel* ch = &dma->channel[i];
    if (!ch->hdmaActive) continue;
    /* A channel switched on part-way through a frame spends its first HDMA
     * slot loading the table header, and only transfers from the slot after.
     * Measured against Mesen on Gundam Wing's pre-fight screen, which enables
     * $420C at line 21 and whose first HDMA write of $212C lands on line 23. */
    if (dma->hdmaPendingInit & (1u << i)) {
      dma->hdmaPendingInit &= (uint8_t)~(1u << i);
      ch->tableAdr = ch->aAdr;
      dma_hdmaLoadDescriptor(dma, ch);
      ch->offIndex = 0;
      continue;
    }
    if (ch->terminated) continue;

    if (ch->doTransfer) {
      int len = transferLength[ch->mode & 7];
      g_hdma_prof[0] += (uint32_t)len;
      g_hdma_prof[1]++;
#if SNESRECOMP_HDMA_DIRECT
      /* The usual case, without the bus: a table (or its indirect data) in
       * work RAM, written to PPU registers. dma_transferByte's other cases
       * (S-DD1, a source that is not RAM, a B address beyond the PPU's)
       * keep the general path below. */
      { uint16_t *const ap = ch->indirect ? &ch->size : &ch->tableAdr;
        const uint8_t *src = hdma_ram(dma->snes, ch->indirect ? ch->indBank : ch->aBank, *ap, len);
        const Cart *cart = dma->snes->cart;
        const uint8_t b0 = ch->bAdr;
        if (src && !(cart && cart->type == CART_SDD1) && b0 < 0x40 - 3) {
          const int *off = bAdrOffsets[ch->mode & 7];
          /* The same bytes to the same registers as this channel's last
           * transfer, and nothing has written those registers since: for
           * registers whose write only stores the value (not the
           * write-twice scrolls and matrix, not the OAM, VRAM and CGRAM
           * ports, not MOSAIC, which restarts its line count) the PPU is
           * already as the write would leave it. Most HDMA is this: a
           * window or a colour held over many lines. */
          HdmaLast *m = &s_hdma_last[i];
          bool again = m->len == len && m->b0 == b0 && m->mode == (ch->mode & 7);
          for (int j = 0; again && j < len; j++) {
            const unsigned r = (unsigned)b0 + (unsigned)off[j];
            again = m->val[j] == src[j] && g_ppu_reg_stamp[r] == m->stamp[j] &&
                    (r == 0x05 || (r >= 0x07 && r <= 0x0c) || (r >= 0x23 && r <= 0x33));
          }
          if (!again) {
            g_ppu_wlog_src = kPpuWlogHdma;
            for (int j = 0; j < len; j++) {
              debug_server_on_reg_write((uint16_t)(0x2100u + b0 + off[j]), src[j]);
              ppu_write(g_ppu, (uint8_t)(b0 + off[j]), src[j]);
            }
            g_ppu_wlog_src = kPpuWlogCpu;
            m->len = (uint8_t)len; m->b0 = b0; m->mode = (uint8_t)(ch->mode & 7);
            for (int j = 0; j < len; j++) {   /* (after all of them: a register written twice has its last stamp) */
              m->val[j] = src[j];
              m->stamp[j] = g_ppu_reg_stamp[(b0 + off[j]) & 0x3f];
            }
          } else g_hdma_prof[3] += (uint32_t)len;
          *ap = (uint16_t)(*ap + len);
          len = 0;
        }
      }
#endif
      for (int j = 0; j < len; j++) {
        uint8_t bAdr = (uint8_t)(ch->bAdr + bAdrOffsets[ch->mode & 7][j]);
        g_ppu_wlog_src = kPpuWlogHdma;
        if (ch->indirect)
          dma_transferByte(dma, ch->size++, ch->indBank, bAdr, false, i);
        else
          dma_transferByte(dma, ch->tableAdr++, ch->aBank, bAdr, false, i);
        g_ppu_wlog_src = kPpuWlogCpu;
      }
    }

    ch->repCount--;
    ch->doTransfer = (ch->repCount & 0x80) != 0;
    if ((ch->repCount & 0x7f) == 0)
      dma_hdmaLoadDescriptor(dma, ch);
  }
}

/* ── HDMA ────────────────────────────────────────────────────────────────
 *
 * dma_startDma(..., hdma=true) has always set channel[i].hdmaActive from
 * $420C, and DmaChannel has carried tableAdr / repCount / doTransfer /
 * terminated / indBank since forever — but nothing ever consumed any of it.
 * There was no HDMA transfer engine in the tree at all, so a game's per-
 * scanline register stream simply never happened.
 *
 * Measured on Gundam Wing Endless Duel: through the intro cutscene, channel 1
 * is HDMA-active onto $212C (TM, main-screen layer enable), rewriting which
 * BG layers are on per scanline. That is the letterbox — BG off on the top
 * and bottom bands, on in the middle, with OBJ left enabled so the characters
 * still draw over the bars. Without the engine every line got one TM value
 * and the whole effect was lost.
 *
 * Standard algorithm: dma_initHdma() reloads each enabled channel's table
 * pointer at the top of the field; dma_doHdma() runs once per scanline.
 * `size` doubles as the indirect address, as the struct comment notes. */

/* Estimated master clocks one frame of HDMA steals from the CPU.
 *
 * Hardware pauses the CPU during every active channel's per-line transfer:
 * ~18 clocks of per-line overhead when any channel is live, plus per channel
 * 8 clocks of address work and 8 per byte moved (1/2/2/4/4/4/2/4 bytes for
 * modes 0-7), plus 16 more when the channel reloads an indirect address.
 * With the six-channel gradient/scroll setup this title runs on its menu and
 * VS screens that is ~170 clocks x 224 lines = ~10.7%% of the frame -- more
 * than DRAM refresh -- and it was never charged: measured, our menu lag
 * blocks ran one frame short of Mesen's (7 vs 8) while the HDMA-off loading
 * screens matched exactly. The phase error that mispairs the sprite-table
 * and tile-art updates at scene entry rides on exactly that deficit.
 *
 * An estimate from the live channel state at frame start; terminated-early
 * tables overcharge slightly, which is the conservative side. */




uint8_t dma_hdma_pending_init_get(const Dma* dma) {
  return dma ? dma->hdmaPendingInit : 0u;
}

void dma_hdma_pending_init_set(Dma* dma, uint8_t mask) {
  if(dma) dma->hdmaPendingInit = mask;
}

/* General DMA to the PPU's data ports (VRAM, OAM, CGRAM) from work RAM or a
 * plain cartridge, and from its ROM to work RAM's port ($2180), a channel at a time as runs of bytes instead of four
 * dma_cycle calls, a bus read and a register write a byte. Called after
 * dma_startDma; channels it does not take (and every channel from the
 * first such on, to keep their order) are left active for dma_cycle. The
 * transfer's guest time is charged by the caller before either path. */
uint32_t g_dma_bulk_why[8];   /* why a channel was left: B bus, cartridge, registers, wrap, source */
uint32_t g_dma_bulk_stat[2];   /* channels taken, channels left to dma_cycle */
static bool dma_bulkChannel(Dma* dma, DmaChannel* c) {
  Snes *const snes = dma->snes;
  Cart *const cart = snes->cart;
  if (c->fromB || !cart || dma_debug_enabled()) { g_dma_bulk_why[0]++; return false; }
  if (cart->type != CART_LOROM && cart->type != CART_HIROM) { g_dma_bulk_why[1]++; return false; }
  const bool wmdata = c->bAdr == 0x80 && (c->mode == 0 || c->mode == 2 || c->mode == 6);   /* ($2180 alone) */
  if (!wmdata && !ppu_dmaRunOk(c->bAdr, c->mode)) { g_dma_bulk_why[2]++; return false; }
  const uint32_t n = c->size ? c->size : 0x10000u;
  /* The source's addresses, which must not wrap in the bank and must all
   * be work RAM, or all the cartridge's (reads without side effects). */
  const uint32_t first = c->aAdr;
  const int step = c->fixed ? 0 : c->decrement ? -1 : 1;
  const int64_t last = (int64_t)first + (int64_t)step * (int64_t)(n - 1);
  if (last < 0 || last > 0xffff) { g_dma_bulk_why[3]++; return false; }
  const uint32_t lo = step < 0 ? (uint32_t)last : first, hi = step < 0 ? first : (uint32_t)last;
  const uint8_t bank = c->aBank;
  const uint8_t *src = NULL;   /* the source's bank, where it lies in one piece */
  if (bank == 0x7e || bank == 0x7f) {
    src = snes->ram + ((uint32_t)(bank & 1) << 16);
  } else if (bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) {
    if (hi < 0x2000) src = snes->ram;
    else if (lo < 0x8000) { g_dma_bulk_why[4]++; return false; }   /* registers, or a mix */
  }
  const bool from_cart = !src;
  if (from_cart) {
    /* ROM: its place is worked out once, not for each byte. (Not in one
     * piece, or not ROM: cart_read, a byte at a time, in ppu_dmaRun.) */
    const uint8_t *const p = cart_getRomPtr(cart, bank, (uint16_t)lo), *const q = cart_getRomPtr(cart, bank, (uint16_t)hi);
    if (p && q && q - p == (ptrdiff_t)(hi - lo)) src = p - lo;
  }
  if (wmdata) {
    /* (work RAM to work RAM is not a transfer the machine makes: the byte path's) */
    if (!from_cart || !src || !snes_wmdataRun(snes, src, first, step, n)) { g_dma_bulk_why[2]++; return false; }
  } else {
    ppu_dmaRun(g_ppu, c->bAdr, c->mode, c->offIndex, src, cart, bank, first, step, n);
  }
  c->aAdr = (uint16_t)(first + (uint32_t)step * n);
  c->size = 0;
  c->offIndex = 0;
  c->dmaActive = false;
  return true;
}
void dma_bulk(Dma* dma) {
  for (int i = 0; i < 8; i++) {
    DmaChannel *c = &dma->channel[i];
    if (!c->dmaActive) continue;
    if (!dma_bulkChannel(dma, c)) { g_dma_bulk_stat[1]++; return; }
    g_dma_bulk_stat[0]++;
  }
}

bool dma_cycle(Dma* dma) {
  if(dma->dmaBusy) {
    dma_doDma(dma);
    return true;
  }
  return false;
}

/* Does this A-bus DMA source look like a wild pointer rather than data?
 *
 * A LoROM cartridge maps ROM at $8000-$FFFF of each bank, so a source in a
 * $80+ bank BELOW $8000 is the system-area mirror -- WRAM and registers --
 * which a graphics upload has no business reading. HiROM maps $C0-$FF across
 * the whole address range, so sources such as DKC2's $F8:0FA6 are ordinary
 * cartridge data and the question does not apply.
 *
 * Pure, and separate from the reporting, so the policy can be tested without
 * a machine: see tests/dma/hdma_timing_test.c.
 */
bool dma_source_is_offmap(int cart_type, bool from_b, uint8_t a_bank,
                          uint16_t a_adr) {
  if (from_b) return false;                 /* PPU -> CPU; no A-bus source */
  if (cart_type != CART_LOROM && cart_type != CART_DSP1) return false;
  return (a_bank & 0x80) != 0 && (a_adr & 0x8000) == 0;
}

void dma_startDma(Dma* dma, uint8_t val, bool hdma) {
  /* Checked HERE, when the channel is armed, and not once per transferred
   * byte as it used to be.
   *
   * A DMA's source address wraps within its bank: a transfer that starts in
   * ROM and runs off the end of the bank spends its tail at $xx:0000, which
   * is the mirror region and trips the test above. Super Metroid does exactly
   * that every time it uploads 16 KB from $9A:D200 -- the record is ROM data
   * at $82:8319, and hardware wraps the same way -- so the per-byte check
   * reported an authentic transfer as a fault, on stdout, where it landed in
   * a different place in the log from the host's own breadcrumbs. Judging the
   * source once, as the game programmed it, tells a wild pointer apart from a
   * legal wrap.
   *
   * It also no longer sets g_fail. That latch gates the off-rails ROM-pointer
   * report, so one false positive here used to silence a real diagnostic for
   * the rest of the session. */
  if (!hdma && dma->snes && dma->snes->cart) {
    static bool s_reported;
    for (int i = 0; i < 8 && !s_reported; i++) {
      if (!(val & (1 << i))) continue;
      if (!dma_source_is_offmap(dma->snes->cart->type, dma->channel[i].fromB,
                                dma->channel[i].aBank, dma->channel[i].aAdr))
        continue;
      fprintf(stderr,
              "[dma] channel %d armed from $%02X:%04X, which is not ROM on "
              "this cartridge (%u bytes to $21%02X)\n",
              i, dma->channel[i].aBank, dma->channel[i].aAdr,
              (unsigned)dma->channel[i].size, dma->channel[i].bAdr);
      s_reported = true;
    }
  }
  for(int i = 0; i < 8; i++) {
    if(hdma) {
      /* Only a channel going from off to on owes an initialization; rewriting
       * $420C with a channel already running must not restart its table. */
      bool now_on = (val & (1 << i)) != 0;
      if(now_on && !dma->channel[i].hdmaActive)
        dma->hdmaPendingInit |= (uint8_t)(1u << i);
      else if(!now_on)
        dma->hdmaPendingInit &= (uint8_t)~(1u << i);
      dma->channel[i].hdmaActive = now_on;
    } else {
      dma->channel[i].dmaActive = val & (1 << i);
    }
  }
  if(!hdma) {
    dma->dmaBusy = val;
    dma->dmaTimer += dma->dmaBusy ? 16 : 0; // 12-24 cycle overhead for entire dma transfer
    /* Diagnostic: log ALL DMA triggers with source addresses */
    if (dma_debug_enabled() && dma->snes && dma->snes->cart &&
        dma->snes->cart->type == CART_SDD1) {
      static int dma_sdd1_log = 0;
      if (dma_sdd1_log < 20) {
        for (int j = 0; j < 8; j++) {
          if (val & (1 << j)) {
            const DmaChannel *ch = &dma->channel[j];
            fprintf(stderr, "[DMA_SDD1_ARM] ch%d mode=%d bAdr=$%02X src=%02X:%04X size=$%04X r4800=$%02X r4801=$%02X\n",
                    j, ch->mode, ch->bAdr, ch->aBank, ch->aAdr, ch->size,
                    dma->snes->cart->sdd1->r4800, dma->snes->cart->sdd1->r4801);
            dma_sdd1_log++;
          }
        }
      }
    }
    /* S-DD1: arm a decompression session for every channel that is DMAing
     * from the chip's C0-FF MMC window with both hard ($4800) and soft
     * ($4801) enable set for that channel. The session produces the
     * decompressed bytes in dma_transferByte. */
    if (dma->snes && dma->snes->cart &&
        dma->snes->cart->type == CART_SDD1 && dma->snes->cart->sdd1) {
      for (int i = 0; i < 8; i++) {
        if (!(val & (1 << i)))
          continue;
        const DmaChannel *ch = &dma->channel[i];
        if (ch->fromB)
          continue;
        if ((ch->aBank & 0xFF) < 0xC0)
          continue;
        sdd1_dma_init(dma->snes->cart->sdd1, i,
                      ((uint32_t)ch->aBank << 16) | ch->aAdr, ch->size);
#if defined(SNESRECOMP_TRACE) && SNESRECOMP_TRACE
        if (dma_debug_enabled() && sdd1_dma_active(dma->snes->cart->sdd1, i)) {
          fprintf(stderr, "[sdd1] DMA session armed ch=%d src=%06x size=%u\n",
                  i, ((uint32_t)ch->aBank << 16) | ch->aAdr, ch->size);
        } else if (dma_debug_enabled()) {
          fprintf(stderr, "[sdd1] DMA arm REJECTED ch=%d src=%06x size=%u\n",
                  i, ((uint32_t)ch->aBank << 16) | ch->aAdr, ch->size);
        }
#endif
      }
    }
    if (val && g_ppu) {
      for (int i = 0; i < 8; i++) {
        if (!(val & (1 << i)))
          continue;
        const DmaChannel *ch = &dma->channel[i];
        if (ch->bAdr == 0x18 || ch->bAdr == 0x19) {
          if (g_vram_notify_hook)
            g_vram_notify_hook(ch->aBank, ch->aAdr, g_ppu->vramPointer, ch->size);
        }
        /* Log ALL CGRAM DMA and VRAM DMA */
        if (dma_debug_enabled() && (ch->bAdr == 0x18 || ch->bAdr == 0x19 ||
            ch->bAdr == 0x21 || ch->bAdr == 0x22)) {
          static int dma_all_log = 0;
          if (dma_all_log < 50) {
            fprintf(stderr, "[DMA_CH%d] mode=%d bAdr=$%02X src=%02X:%04X size=$%04X vmadd=$%04X fixed=%d dec=%d fromB=%d\n",
                    i, ch->mode, ch->bAdr, ch->aBank, ch->aAdr, ch->size,
                    g_ppu->vramPointer, ch->fixed, ch->decrement, ch->fromB);
            dma_all_log++;
          }
        }
      }
    }
  }
}
