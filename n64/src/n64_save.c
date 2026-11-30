/* Save RAM on the N64 cartridge's SRAM (owner decision 2026-11-30: SRAM
 * only, 32 KB; a cartridge that declares more does not build with SAVE=1).
 *
 * The SNES cartridge's battery-backed RAM is a block of RDRAM (cart->ram)
 * that the game writes a byte at a time, whenever it likes, through several
 * paths (the bus, compiled code's direct pointers). So nothing hooks the
 * writes: a slice of the RAM is hashed each frame, round robin, and a slice
 * whose hash changed is written to the SRAM at once. SRAM has no wear, and
 * a power-off loses at most the slices not yet visited: 256 bytes a frame,
 * so a 2 KB save is current within 8 frames and a 32 KB one within about
 * two seconds.
 *
 * Images smaller than 32 KB carry a tag at the end of the SRAM, so a blank
 * or foreign SRAM is told apart from a save; a 32 KB image fills the SRAM
 * and is taken as it is. */
#include <stdint.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>
/* libdragon's sram.h, declared here: libdragon.h and the SNES headers both
 * define dma_read and dma_write. */
void sram_init(void);
int sram_detect(void);
int sram_read(void *dst, size_t offset, size_t len);
int sram_write(const void *src, size_t offset, size_t len);
#include "snes/snes.h"
#include "snes/cart.h"

void n64_platform_log(const char *fmt, ...);
extern Snes *g_snes;

enum { kSlice = 256, kSramSize = 0x8000, kTagAt = kSramSize - 16 };
static const char kMagic[8] = { 'S', 'D', 'F', 'X', 'S', 'A', 'V', '1' };

static uint8_t *s_ram;
static uint32_t s_size, s_slices, s_next;
static uint32_t s_hash[kSramSize / kSlice];
static uint8_t s_buf[kSlice] __attribute__((aligned(16)));
uint32_t g_n64_save_writes;   /* slices written back (statistics) */

static uint32_t slice_hash(uint32_t i) {
  const uint8_t *p = s_ram + i * kSlice;
  uint32_t n = s_size - i * kSlice;
  if (n > kSlice) n = kSlice;
  uint32_t h = 2166136261u;
  for (uint32_t k = 0; k < n; k++) h = (h ^ p[k]) * 16777619u;
  return h;
}
static void slice_write(uint32_t i) {
  uint32_t n = s_size - i * kSlice;
  if (n > kSlice) n = kSlice;
  memcpy(s_buf, s_ram + i * kSlice, n);
  sram_write(s_buf, i * kSlice, n);
  g_n64_save_writes++;
}
static void tag_write(void) {
  memset(s_buf, 0, 16);
  memcpy(s_buf, kMagic, 8);
  s_buf[8] = (uint8_t)(s_size >> 8);
  s_buf[9] = (uint8_t)(s_size >> 16);
  sram_write(s_buf, kTagAt, 16);
}

void n64_save_init(void) {
  Cart *const cart = g_snes ? g_snes->cart : NULL;
  if (!cart || !cart->ram || !cart->ramSize) {
    n64_platform_log("[save] this cartridge has no save RAM\n");
    return;
  }
  if (cart->ramSize > kSramSize) {
    n64_platform_log("[save] %lu bytes of save RAM do not fit the 32 KB SRAM: not saved\n", (unsigned long)cart->ramSize);
    return;
  }
  sram_init();
  if (sram_detect() <= 0) {
    n64_platform_log("[save] no SRAM answers on this cartridge: not saved\n");
    return;
  }
  s_ram = cart->ram;
  s_size = (uint32_t)cart->ramSize;
  s_slices = (s_size + kSlice - 1) / kSlice;
  bool have = s_size == kSramSize;
  if (!have) {
    sram_read(s_buf, kTagAt, 16);
    have = !memcmp(s_buf, kMagic, 8) && s_buf[8] == (uint8_t)(s_size >> 8) && s_buf[9] == (uint8_t)(s_size >> 16);
  }
  if (have) {
    for (uint32_t i = 0; i < s_slices; i++) {
      uint32_t n = s_size - i * kSlice;
      if (n > kSlice) n = kSlice;
      sram_read(s_buf, i * kSlice, n);
      memcpy(s_ram + i * kSlice, s_buf, n);
    }
    n64_platform_log("[save] loaded %lu bytes from SRAM\n", (unsigned long)s_size);
  } else {
    for (uint32_t i = 0; i < s_slices; i++) slice_write(i);
    tag_write();
    n64_platform_log("[save] SRAM had no save: started one of %lu bytes\n", (unsigned long)s_size);
  }
  for (uint32_t i = 0; i < s_slices; i++) s_hash[i] = slice_hash(i);
}

/* Once a frame: one slice looked at, written back if it changed. */
void n64_save_frame(void) {
  if (!s_ram) return;
#ifdef N64_SAVE_SELFTEST   /* a byte that counts boots, to see a save survive a restart */
  { static int done; if (!done) { done = 1; s_ram[0x10]++; n64_platform_log("[save] selftest: boot count %u\n", s_ram[0x10]); } }
#endif
  const uint32_t i = s_next;
  s_next = i + 1 < s_slices ? i + 1 : 0;
  const uint32_t h = slice_hash(i);
  if (h == s_hash[i]) return;
  s_hash[i] = h;
  slice_write(i);
}
