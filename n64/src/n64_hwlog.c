/* HWLOG=1: a run's numbers written to the flash cart's SD card as text, for the
 * console, where nothing else reports (docs/n64/MEASURING.md, "The log on the
 * SD card"; read by n64/profile/hwlog.py). One line for every 60 frames and
 * one for every change of the pad, kept in RAM and written when Start is
 * pressed (a pause hides it) and otherwise every 1800 frames. The time a write
 * takes is measured and left out of the frame's. */
#include <libdragon.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { kWindow = 60, kWriteEvery = 1800, kWriteApart = 300, kShow = 300, kText = 48 * 1024 };

static char s_text[kText];
static uint32_t s_len, s_lost;            /* bytes waiting; lines that did not fit */
static char s_path[48], s_error[32];
static uint32_t s_wrote_frame, s_write_us;
static uint32_t s_idle_spins, s_idle_ticks;   /* the RSP with nothing to do: turns in so many ticks */

static void text(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void text(const char *fmt, ...) {
  char line[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if (n >= (int)sizeof line) n = sizeof line - 1;
  if (n < 0 || s_len + (uint32_t)n > kText) { s_lost++; return; }
  memcpy(s_text + s_len, line, (size_t)n);
  s_len += (uint32_t)n;
#ifdef N64_HWLOG_RAMDISK
  debugf("%s", line);
#endif
}

#ifdef N64_HWLOG_RAMDISK
/* For ares, which has no SD card: an empty 512 KB FAT12 disk in RAM. After each
 * write the whole file is read back and compared with all that was written. */
static uint8_t s_disk[1024 * 512] __attribute__((aligned(16)));
static uint32_t s_sum = 2166136261u, s_size;
static int rd_zero(void) { return 0; }
static int rd_read(uint8_t *b, int64_t s, int n) { memcpy(b, s_disk + s * 512, (size_t)n * 512); return 0; }
static int rd_write(const uint8_t *b, int64_t s, int n) { memcpy(s_disk + s * 512, b, (size_t)n * 512); return 0; }
static int rd_ioctl(uint8_t c, void *b) { (void)b; return c ? 4 : 0; }
static fat_disk_t s_ramdisk = { .disk_initialize = rd_zero, .disk_status = rd_zero, .disk_read = rd_read,
                                .disk_write = rd_write, .disk_ioctl = rd_ioctl };
static bool card_mount(void) {
  static const uint8_t boot[] = { 0xEB, 0x3C, 0x90, 'M','S','D','O','S','5','.','0', 0, 2, 1, 1, 0, 1, 64, 0,
                                  0, 4, 0xF8, 3, 0, 32, 0, 2, 0 };   /* 1024 sectors, 1 a cluster, a FAT of 3, 64 entries */
  memcpy(s_disk, boot, sizeof boot);
  s_disk[38] = 0x29; memcpy(s_disk + 54, "FAT12   ", 8);
  s_disk[510] = 0x55; s_disk[511] = 0xAA;
  s_disk[512] = 0xF8; s_disk[513] = s_disk[514] = 0xFF;
  return fat_mount("sd:/", &s_ramdisk, 0) >= 0;
}
static uint32_t sum(uint32_t h, const char *p, int n) { while (n-- > 0) h = (h ^ (uint8_t)*p++) * 16777619u; return h; }
static void card_check(void) {
  static char b[4096];
  s_sum = sum(s_sum, s_text, (int)s_len); s_size += s_len;
  uint32_t h = 2166136261u, size = 0;
  const int f = open(s_path, O_RDONLY);
  for (int n; f >= 0 && (n = (int)read(f, b, sizeof b)) > 0; size += (uint32_t)n) h = sum(h, b, n);
  if (f >= 0) close(f);
  debugf("[hwlog] read back %lu bytes: %s\n", (unsigned long)size, h == s_sum && size == s_size ? "the same" : "DIFFERENT");
}
#else
static bool card_mount(void) { return debug_init_sdfs("sd:/", -1); }
#endif

/* What is waiting goes to the end of the file, which is closed each time: a
 * console switched off loses only what came after. */
static void write_out(uint32_t frame) {
  if (s_error[0] || !s_len) return;
  const uint32_t t0 = TICKS_READ();
  const char *bad = NULL;
  const int f = open(s_path, O_WRONLY | O_CREAT | O_APPEND);
  if (f < 0) bad = "cannot open";
  else {
    if (write(f, s_text, s_len) != (ssize_t)s_len) bad = "cannot write";
    if (close(f) && !bad) bad = "cannot close";
  }
  if (bad) { snprintf(s_error, sizeof s_error, "%s", bad); debugf("[hwlog] %s %s\n", bad, s_path); return; }
#ifdef N64_HWLOG_RAMDISK
  card_check();
#endif
  const uint32_t bytes = s_len, us = (uint32_t)TICKS_TO_US((uint64_t)(uint32_t)(TICKS_READ() - t0));
  s_len = 0;
  s_wrote_frame = frame;
  s_write_us += us;
  text("W %lu %lu %lu\n", (unsigned long)frame, (unsigned long)us, (unsigned long)bytes);
  if (s_lost) { text("L %lu\n", (unsigned long)s_lost); s_lost = 0; }
}

#ifndef N64_BUILD_ID
#define N64_BUILD_ID "unknown"
#endif
/* `title`: 21 bytes from the SNES cartridge's header. */
void n64_hwlog_init(const uint8_t *title) {
  char name[22];
  int n = 0;
  for (int i = 0; i < 21; i++) {
    const uint8_t c = title[i];
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (ok) name[n++] = (char)c;
    else if (n && name[n - 1] != '_') name[n++] = '_';
  }
  while (n && name[n - 1] == '_') n--;
  name[n] = 0;
  snprintf(s_path, sizeof s_path, "sd:/sdfx_%s.txt", n ? name : "game");
  if (!card_mount()) snprintf(s_error, sizeof s_error, "no SD card");
  rspq_wait();
  const uint32_t s0 = rspq_idle_spins(), t0 = TICKS_READ();
  while (TICKS_READ() - t0 < TICKS_FROM_MS(4)) {}
  s_idle_spins = rspq_idle_spins() - s0;
  s_idle_ticks = TICKS_READ() - t0;
  text("# sdfx log 1, %s, build %s, %s, %d picture buffers\n", name, N64_BUILD_ID,
       get_tv_type() == TV_PAL ? "PAL" : get_tv_type() == TV_MPAL ? "MPAL" : "NTSC", N64_PICTURE_BUFFERS);
  text("# F first_frame frames us worst_us worst_frame worst_cpu worst_ppu worst_wait over17 over34 "
       "cpu ppu present wait_buffer wait_rdp sound rdp_pipe rdp_cmd rdp_tmem rsp_idle_permille rom_pages sound_dry\n");
  text("# P frame pad (until the next); W frame us bytes: written to the card\n");
  write_out(0);
  s_write_us = 0;
}

/* The bottom line: the file's name at the start, or what went wrong, for good. */
void n64_hwlog_line(char *line, size_t size, uint32_t frame) {
  if (s_error[0]) snprintf(line, size, "LOG FAILED: %s", s_error);
  else if (frame < kShow) snprintf(line, size, "log %s", s_path + 4);
  else line[0] = 0;
}

typedef struct { uint32_t cpu, ppu, present, wait_buffer, wait_rdp, sound, rdp[3]; } Part;

/* At the end of a turn of the main loop: its frame's times in us. A frame's
 * whole time is known when the next begins. */
void n64_hwlog_frame(uint32_t frame, uint32_t pad, uint64_t start, uint32_t run, uint32_t ppu,
                     uint32_t present, uint32_t sound) {
  extern uint32_t g_present_sync_us, g_hw_get_us, g_rtl_audio_dry;
  extern uint32_t n64_platform_rom_window_misses(void);
  static uint64_t last_start;
  static uint32_t last_pad, sync0, get0, spins0, ticks0, pages0, dry0;
  static Part last, all, worst;
  static uint32_t first, n, us, worst_us, worst_frame, over17, over34;

  if (frame) {   /* the frame before is complete */
    const uint32_t t = (uint32_t)(start - last_start) - s_write_us;
    if (!n) first = frame - 1;
    n++; us += t; over17 += t > 17200; over34 += t > 34000;   /* (a refresh is 16.7 ms) */
    if (t > worst_us) { worst_us = t; worst_frame = frame - 1; worst = last; }
    const uint32_t *const from = (const uint32_t *)&last;
    uint32_t *const to = (uint32_t *)&all;
    for (unsigned i = 0; i < sizeof all / 4; i++) to[i] += from[i];
    if (n == kWindow) {
      const uint32_t sp = rspq_idle_spins(), tk = TICKS_READ(), pages = n64_platform_rom_window_misses();
      const uint64_t full = (uint64_t)(tk - ticks0) * s_idle_spins;
      const uint32_t idle = full ? (uint32_t)((uint64_t)(sp - spins0) * s_idle_ticks * 1000u / full) : 0;
#define U(x) (unsigned long)(x)
      text("F %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu\n",
           U(first), U(n), U(us / n), U(worst_us), U(worst_frame), U(worst.cpu), U(worst.ppu),
           U(worst.wait_buffer + worst.wait_rdp), U(over17), U(over34), U(all.cpu / n), U(all.ppu / n), U(all.present / n),
           U(all.wait_buffer / n), U(all.wait_rdp / n), U(all.sound / n), U(all.rdp[0] / n), U(all.rdp[1] / n),
           U(all.rdp[2] / n), U(idle), U(pages - pages0), U(g_rtl_audio_dry - dry0));
      memset(&all, 0, sizeof all);
      n = us = worst_us = over17 = over34 = 0;
      spins0 = sp; ticks0 = tk; pages0 = pages; dry0 = g_rtl_audio_dry;
    }
  } else { spins0 = rspq_idle_spins(); ticks0 = TICKS_READ(); }
  s_write_us = 0;

  const uint32_t sy = g_present_sync_us, sync = sy >= sync0 ? sy - sync0 : sy;   /* (set to 0 now and then) */
  volatile uint32_t *const dpc = (volatile uint32_t *)0xA4100000;
  last.cpu = run;
  last.ppu = ppu > sync ? ppu - sync : 0;
  last.wait_rdp = sync;
  last.wait_buffer = g_hw_get_us - get0;
  last.present = present > last.wait_buffer ? present - last.wait_buffer : 0;   /* sending the picture's commands */
  last.sound = sound;
  /* DPC_PIPEBUSY, BUFBUSY, TMEM: 62.5 MHz, back to 0 through DPC_STATUS (0 in ares) */
  last.rdp[0] = (dpc[6] & 0xffffff) * 2 / 125;
  last.rdp[1] = (dpc[5] & 0xffffff) * 2 / 125;
  last.rdp[2] = (dpc[7] & 0xffffff) * 2 / 125;
  dpc[3] = 7u << 6;
  sync0 = sy; get0 = g_hw_get_us;
  last_start = start;

  const bool start_pressed = (pad & ~last_pad) >> 3 & 1;
  if (pad != last_pad) { text("P %lu %lx\n", U(frame), U(pad)); last_pad = pad; }
  const uint32_t since = frame - s_wrote_frame;
  if (since >= kWriteEvery || (start_pressed && since >= kWriteApart)) write_out(frame);
}
