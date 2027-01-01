/* A DMA to the PPU's data ports as one run (ppu_dmaRun) against the same
 * bytes written one at a time (ppu_write): the whole PPU and the registers'
 * stamps must come out the same, from any state, length, step and mode. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snes/ppu.h"
#include "snes/snes.h"

extern uint32_t g_ppu_reg_writes, g_ppu_reg_stamp[0x40];

/* (What ppu.c asks of the machine, unused here.) */
Snes *g_snes;
int snes_frame_counter;
unsigned char g_snesrecomp_last_hdmaen;
static uint8_t s_src[0x10000];
uint8_t cart_read(Cart *cart, uint8_t bank, uint16_t adr) { (void)cart; (void)bank; return s_src[adr]; }

static uint32_t s_seed = 1;
static uint32_t rnd(uint32_t n) {
  s_seed = s_seed * 1664525u + 1013904223u;
  return (s_seed >> 8) % n;
}

int main(void) {
  static const uint8_t kOff[8][4] = { {0,0,0,0}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1}, {0,1,2,3}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1} };
  static const uint8_t kPort[4] = { 0x04, 0x18, 0x19, 0x22 };
  static const uint8_t kVmain[6] = { 0x80, 0x80, 0x80, 0x81, 0x00, 0x84 };
  Ppu *a = ppu_init(), *b = ppu_init();
  if (!a || !b) return 2;
  if (a == b) {   /* (one machine only: the second is a copy of its bytes) */
    b = malloc(sizeof *b);
    if (!b) return 2;
  }
  ppu_reset(a);
  for (unsigned i = 0; i < sizeof s_src; i++) s_src[i] = (uint8_t)rnd(256);
  int ran[4] = { 0 }, bad = 0;
  for (int t = 0; t < 40000 && !bad; t++) {
    const int which = (int)rnd(4);
    const uint8_t port = kPort[which], mode = (uint8_t)rnd(8);
    if (!ppu_dmaRunOk(port, mode)) continue;
    ppu_write(a, 0x15, kVmain[rnd(6)]);
    a->vramPointer = rnd(4) ? (uint16_t)rnd(0x10000) : (uint16_t)(0xffe0 + rnd(32));
    a->oamAdr = (uint8_t)(rnd(3) ? rnd(256) : 0);
    a->oamInHigh = rnd(4) == 0;
    a->oamSecondWrite = rnd(5) == 0;
    a->cgramPointer = (uint8_t)(rnd(3) ? rnd(256) : 0);
    a->cgramSecondWrite = rnd(5) == 0;
    a->oamBuffer = (uint8_t)rnd(256);
    a->cgramBuffer = (uint8_t)rnd(256);
    memset(a->vramDirty, 0, sizeof a->vramDirty);
    memcpy(b, a, sizeof *a);
    const int step = (int)rnd(3) - 1;
    const uint32_t n = rnd(4) ? 1 + rnd(700) : 1 + rnd(5);
    const uint32_t at = step < 0 ? n - 1 + rnd(0x10000 - n + 1) : step ? rnd(0x10000 - n + 1) : rnd(0x10000);
    const unsigned off = rnd(4) ? 0 : rnd(4);
    const uint32_t w0 = g_ppu_reg_writes;
    uint32_t stamp0[0x40], stamp1[0x40];
    memcpy(stamp0, g_ppu_reg_stamp, sizeof stamp0);
    for (uint32_t k = 0; k < n; k++)
      ppu_write(a, (uint8_t)(port + kOff[mode][(off + k) & 3]), s_src[(at + (uint32_t)step * k) & 0xffff]);
    const uint32_t w1 = g_ppu_reg_writes;
    memcpy(stamp1, g_ppu_reg_stamp, sizeof stamp1);
    g_ppu_reg_writes = w0;
    memcpy(g_ppu_reg_stamp, stamp0, sizeof stamp0);
    ppu_dmaRun(b, port, mode, off, rnd(8) ? s_src : NULL, NULL, 0, at, step, n);
    bad = memcmp(a, b, sizeof *a) != 0 || g_ppu_reg_writes != w1 || memcmp(g_ppu_reg_stamp, stamp1, sizeof stamp1) != 0;
    if (bad) printf("ppu_dma_run_test: run %d differs: $21%02x mode %u, %u bytes, step %d, offset %u\n", t, port, mode, (unsigned)n, step, off);
    ran[which]++;
  }
  if (!bad) printf("ppu_dma_run_test: PASS ($2104 %d, $2118 %d, $2119 %d, $2122 %d runs)\n", ran[0], ran[1], ran[2], ran[3]);
  return bad;
}
