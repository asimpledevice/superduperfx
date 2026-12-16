/* libdragon side of the N64 host. See n64_platform.h. */
#include <libdragon.h>
#include "red.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <malloc.h>

#include "n64_platform.h"
#ifdef N64_RSPDSP
#include "snesdsp_rsp.h"
#endif

/* ---- Sampling profiler ------------------------------------------------
 * A continuous timer interrupt records COP0 EPC, the PC the CPU was
 * executing when the interrupt fired, with the frame stage in its two low
 * bits (instructions are 4-aligned). Samples are dumped over the debug log
 * as "PROF <pc> <stage>" lines; map them to functions offline with the ELF
 * (n64/profile/symbolize.py, icache_order.py). */
#ifndef N64_PROFILE_MAX
#define N64_PROFILE_MAX 131072
#endif
enum { kProfMax = N64_PROFILE_MAX };
static uint32_t s_prof_pc[kProfMax];
#ifdef N64_PROFILE_RA
/* -DN64_PROFILE_RA: also the interrupted ra -- the caller, for a sample in
 * a leaf function (memset, memcpy, ...): "PROF <pc> <stage> <ra>". */
static uint32_t s_prof_ra[kProfMax];
#endif
static volatile unsigned s_prof_n;
static timer_link_t *s_prof_timer;

#ifdef N64_PHASE0
/* Red sizing (docs/n64/RED_DESIGN.md, phase 0). RSP idle time: Red spins
 * instead of halting and counts the turns (rspq_idle_spins); the rate with
 * nothing queued, measured at start, is 100% idle. */
static uint32_t s_p0_full_spins, s_p0_full_ticks;   /* the 100% rate */
static uint32_t s_p0_spins_last, s_p0_ticks_last;
static void p0_calibrate(void) {
  rspq_wait();
  const uint32_t s0 = rspq_idle_spins(), t0 = TICKS_READ();
  while (TICKS_READ() - t0 < TICKS_FROM_MS(4)) {}
  s_p0_full_spins = rspq_idle_spins() - s0;
  s_p0_full_ticks = TICKS_READ() - t0;
  s_p0_spins_last = rspq_idle_spins();
  s_p0_ticks_last = TICKS_READ();
  debugf("[phase0] Red idle spin: %lu turns in %lu ticks\n",
         (unsigned long)s_p0_full_spins, (unsigned long)s_p0_full_ticks);
}
void n64_phase0_take(uint32_t *idle_pct, uint32_t *words, uint32_t *wait_ticks) {
  static uint32_t s_words_last;
  const uint32_t sp = rspq_idle_spins(), tk = TICKS_READ();
  const uint64_t ds = sp - s_p0_spins_last, dt = tk - s_p0_ticks_last;
  s_p0_spins_last = sp; s_p0_ticks_last = tk;
  *idle_pct = (dt && s_p0_full_spins)
      ? (uint32_t)(ds * s_p0_full_ticks * 100u / (dt * s_p0_full_spins)) : 0;
  const uint32_t w = rspq_words_written();
  *words = w - s_words_last;
  s_words_last = w;
  *wait_ticks = rspq_buffer_wait_ticks;
  rspq_buffer_wait_ticks = 0;
}
#endif
volatile uint8_t g_n64_profile_phase;
void n64_platform_set_phase(uint8_t phase) {
  g_n64_profile_phase = phase;
  data_cache_hit_writeback((const void *)&g_n64_profile_phase, 1);
}

static void prof_tick(int ovfl) {
  (void)ovfl;
  if (s_prof_n < kProfMax) {
#ifdef N64_PROFILE_RA
    extern void *interrupt_exception_frame;
    /* libdragon saves the interrupted registers 32 bytes above it. */
    const reg_block_t *f = interrupt_exception_frame
        ? (const reg_block_t *)((char *)interrupt_exception_frame + 32) : NULL;
    s_prof_ra[s_prof_n] = f ? (uint32_t)f->ra : 0;
#endif
    s_prof_pc[s_prof_n++] = ((uint32_t)C0_EPC() & ~3u) | (g_n64_profile_phase & 3u);
#ifdef N64_PROFILE_DUMP_FULL
    /* (for a hang: the frame count that ends a profile is never reached,
     * so the buffer is dumped from here when it fills, once) */
    if (s_prof_n == kProfMax) {
      extern void n64_platform_profile_stop_and_dump(void);
      n64_platform_profile_stop_and_dump();
    }
#endif
  }
}

void n64_platform_profile_start(unsigned interval_us) {
  s_prof_n = 0;
  if (!s_prof_timer)
    s_prof_timer = new_timer(TICKS_FROM_US(interval_us), TF_CONTINUOUS, prof_tick);
}

void n64_platform_profile_stop_and_dump(void) {
#ifdef N64_PROFILE_DUMP_FULL
  static bool s_dumped;
  if (s_dumped) return;
  s_dumped = true;
  if (s_prof_timer) stop_timer(s_prof_timer);   /* (from the timer's own interrupt: not deleted there) */
#else
  if (s_prof_timer) { delete_timer(s_prof_timer); s_prof_timer = NULL; }
#endif
  unsigned n = s_prof_n;
  debugf("PROF_BEGIN %u\n", n);
  for (unsigned i = 0; i < n; ++i)
#ifdef N64_PROFILE_RA
    debugf("PROF %08lx %lu %08lx\n", (unsigned long)(s_prof_pc[i] & ~3u),
           (unsigned long)(s_prof_pc[i] & 3u), (unsigned long)s_prof_ra[i]);
#else
    debugf("PROF %08lx %lu\n", (unsigned long)(s_prof_pc[i] & ~3u), (unsigned long)(s_prof_pc[i] & 3u));
#endif
  debugf("PROF_END\n");
}

#if SNESRECOMP_BLUE_THREAD && defined(N64_YIELD_TEST)
#include "run_flags.h"
/* Test source of switch requests: every vertical blank asks Blue to yield,
 * at a wall-clock moment as Red's doorbell will. Yields must leave the
 * state hashes unchanged. */
static void yield_test_vi(void) { run_flags_set_in_interrupt(RUN_FLAG_WANT_GREEN); }
#endif

/* Real time for sound by real time (SNESRECOMP_SND_REALTIME): the CPU's
 * counter, widened past its wrap (called at least once a frame). */
uint64_t snesrecomp_real_ns(void) {
  static uint32_t last;
  static uint64_t acc;
  const uint32_t now = (uint32_t)get_ticks();
  acc += (uint32_t)(now - last);
  last = now;
  return acc * 1000000u / (TICKS_PER_SECOND / 1000u);   /* (46,875 ticks a millisecond: exact) */
}

void n64_platform_init(void) {
#if SNESRECOMP_BLUE_THREAD && defined(N64_YIELD_TEST)
  register_VI_handler(yield_test_vi);
#endif
  debug_init_isviewer();
  debug_init_usblog();
  display_init(RESOLUTION_320x240, DEPTH_16_BPP, 2, GAMMA_NONE, FILTERS_DISABLED);
  joypad_init();
  rdpq_init();
  red_init();   /* Red's mailbox messages (rspq is up) */
#ifdef N64_RSPDSP
  snesdsp_rsp_init();
#endif
#ifdef N64PPU_RDP_VALIDATE
  rdpq_debug_start();
#endif
  timer_init();
#ifdef N64_HANG_PROBE
  { extern void hang_probe_start(void); hang_probe_start(); }
#endif
#ifdef N64_PHASE0
  p0_calibrate();
#endif
  dfs_init(DFS_DEFAULT_LOCATION);
  debugf("[n64] snesrecomp interpreter-only host, expansion pak: %s\n",
         is_memory_expanded() ? "yes" : "no");
}

int n64_platform_has_expansion_pak(void) { return is_memory_expanded() ? 1 : 0; }

void n64_platform_log(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  debugf("%s", buf);
}

void n64_platform_fatal(const char *message) {
  debugf("[n64] fatal: %s\n", message);
  console_init();
  console_set_render_mode(RENDER_MANUAL);
  console_clear();
  printf("snesrecomp fatal error:\n\n%s\n", message);
  console_render();
  for (;;) {}
}

uint64_t n64_platform_time_us(void) { return get_ticks_us(); }

int n64_platform_audio_init(int rate) {
  audio_init(rate, 4);
  return audio_get_frequency();
}

void n64_platform_audio_pump(void (*render)(int16_t *stereo, int frames)) {
  while (audio_can_write()) {
    short *buf = audio_write_begin();
    render(buf, audio_get_buffer_length());
    audio_write_end();
  }
}

uint32_t n64_platform_read_pad(void) {
#ifdef N64_INPUT_LIST
  /* Scripted input for unattended runs (ares), a list: N64_INPUT_LIST is
   * {frame, buttons}, ... ; each entry is held for 3 frames from its frame. */
  { static const struct { uint32_t frame, mask; } list[] = { N64_INPUT_LIST };
    static uint32_t s_frame;
    const uint32_t f = s_frame++;
    for (unsigned i = 0; i < sizeof list / sizeof list[0]; i++)
      if (f >= list[i].frame && f < list[i].frame + 3) return list[i].mask;
    return 0; }
#endif
#ifdef N64_INPUT_SCRIPT
  /* Scripted input for unattended runs (ares): press N64_INPUT_SCRIPT_MASK
   * (default Start) for 3 frames every N64_INPUT_SCRIPT_PERIOD frames
   * between N64_INPUT_SCRIPT_FROM and N64_INPUT_SCRIPT_TO; nothing else. */
#ifndef N64_INPUT_SCRIPT_MASK
#define N64_INPUT_SCRIPT_MASK (1u << 3)
#endif
#ifndef N64_INPUT_SCRIPT_FROM
#define N64_INPUT_SCRIPT_FROM 250
#endif
#ifndef N64_INPUT_SCRIPT_TO
#define N64_INPUT_SCRIPT_TO 600
#endif
#ifndef N64_INPUT_SCRIPT_PERIOD
#define N64_INPUT_SCRIPT_PERIOD 64
#endif
  { static uint32_t s_frame;
    const uint32_t f = s_frame++;
    if (f >= N64_INPUT_SCRIPT_FROM && f < N64_INPUT_SCRIPT_TO &&
        (f - N64_INPUT_SCRIPT_FROM) % N64_INPUT_SCRIPT_PERIOD < 3)
      return N64_INPUT_SCRIPT_MASK;
    return 0; }
#endif
  joypad_poll();
  joypad_buttons_t b = joypad_get_buttons(JOYPAD_PORT_1);
  joypad_inputs_t in = joypad_get_inputs(JOYPAD_PORT_1);
  const int dz = 32;
  uint32_t w = 0;
  if (b.a) w |= 1u << 0;         /* N64 A   -> SNES B */
  if (b.b) w |= 1u << 1;         /* N64 B   -> SNES Y */
  if (b.z) w |= 1u << 2;         /* Z       -> Select */
  if (b.start) w |= 1u << 3;
  if (b.d_up || in.stick_y > dz) w |= 1u << 4;
  if (b.d_down || in.stick_y < -dz) w |= 1u << 5;
  if (b.d_left || in.stick_x < -dz) w |= 1u << 6;
  if (b.d_right || in.stick_x > dz) w |= 1u << 7;
  if (b.c_right) w |= 1u << 8;   /* C-right -> SNES A */
  if (b.c_up) w |= 1u << 9;      /* C-up    -> SNES X */
  if (b.l) w |= 1u << 10;
  if (b.r) w |= 1u << 11;
  return w;
}

void n64_platform_present(const uint32_t *pixels, int width, int height,
                          const char *status) {
  surface_t *fb = display_get();
  const int ox = (fb->width - width) / 2, oy = (fb->height - height) / 2;
  for (int y = 0; y < height; ++y) {
    const uint32_t *src = pixels + (size_t)y * width;
    uint16_t *dst = (uint16_t *)((uint8_t *)fb->buffer + (size_t)(y + oy) * fb->stride) + ox;
    for (int x = 0; x < width; ++x) {
      uint32_t p = src[x];
      dst[x] = (uint16_t)((((p >> 19) & 31) << 11) | (((p >> 11) & 31) << 6) |
                          (((p >> 3) & 31) << 1) | 1);
    }
  }
  if (status && status[0]) {
    graphics_draw_box(fb, 16, N64_STATUS_Y - 2, fb->width - 32, 12, graphics_make_color(0, 0, 0, 255));
    graphics_set_color(graphics_make_color(255, 255, 0, 255), 0);
    graphics_draw_text(fb, 24, N64_STATUS_Y, status);
  }
  display_show(fb);
}

/* ---- ROM paging (n64_platform_rom_window) ---------------------------- */

/* The window lives in kseg2, which the VR4300 always translates through the
 * TLB in kernel mode. Each slot is one 8 KB-aligned RAM block mapped by one
 * TLB entry (an even/odd pair of 4 KB pages), entry i for slot i; libdragon
 * itself uses no TLB entries. Window pages are 8 KB-aligned too, so a window
 * address and its slot's kseg0 address share data-cache index bits 12:4 and
 * invalidating the slot through kseg0 clears whatever the previous page
 * left in the cache. */
#define ROM_WIN_VA 0xC0000000u
static uint8_t *s_rom_slots;            /* kseg0, N64_ROM_PAGE_BYTES-aligned */
static int s_rom_nslots, s_rom_next;
static pi_addr_t s_rom_pi;              /* PI address of the image's first byte */
static uint32_t s_rom_bytes, s_rom_misses;
static exception_handler_t s_rom_prev_handler;

static void rom_page_in(uint32_t page) {
  const int k = s_rom_next;
  s_rom_next = (s_rom_next + 1) % s_rom_nslots;
  uint8_t *slot = s_rom_slots + (size_t)k * N64_ROM_PAGE_BYTES;
  const uint32_t off = page * N64_ROM_PAGE_BYTES;
  uint32_t len = s_rom_bytes - off;
  if (len > N64_ROM_PAGE_BYTES) len = N64_ROM_PAGE_BYTES;
  /* Drop the previous page's lines (same physical tag and cache index). */
  data_cache_hit_invalidate(slot, N64_ROM_PAGE_BYTES);
  dma_read(slot, s_rom_pi + off, len);
  if (len < N64_ROM_PAGE_BYTES) {
    memset(slot + len, 0, N64_ROM_PAGE_BYTES - len);
    data_cache_hit_writeback(slot + len, N64_ROM_PAGE_BYTES - len);
  }
  const uint32_t pfn = PhysicalAddr(slot) >> 12;
  /* EntryLo: PFN, cacheable non-coherent (3), not writable (D = 0), valid,
   * global. */
  const uint32_t lo = (3u << 3) | (1u << 1) | 1u;
  C0_WRITE_INDEX(k);
  C0_WRITE_PAGEMASK(0);
  C0_WRITE_ENTRYHI(ROM_WIN_VA + off);
  C0_WRITE_ENTRYLO0((pfn << 6) | lo);
  C0_WRITE_ENTRYLO1(((pfn + 1) << 6) | lo);
  C0_TLBWI();
  s_rom_misses++;
}

static void rom_exception_handler(exception_t *ex) {
  if (ex->code == EXCEPTION_CODE_TLB_LOAD_I_MISS) {
    const uint32_t bva = (uint32_t)C0_BADVADDR();
    if (bva - ROM_WIN_VA < s_rom_bytes) {
      rom_page_in((bva - ROM_WIN_VA) / N64_ROM_PAGE_BYTES);
      return;   /* libdragon returns to the faulting instruction */
    }
  }
  if (s_rom_prev_handler) s_rom_prev_handler(ex);
}

uint8_t *n64_platform_rom_window(const char *path, int *size_out, int slots) {
  if (slots < 2 || slots > N64_ROM_PAGE_MAX_SLOTS) return NULL;
  const char *name = strncmp(path, "rom:/", 5) == 0 ? path + 5 : path;
  pi_addr_t pi = dfs_rom_addr(name);
  int size = pi ? dfs_rom_size(name) : -1;
  if (!pi || size <= 0) return NULL;
  if ((size & 0x3ff) == 0x200) { pi += 0x200; size -= 0x200; }  /* copier header */
  s_rom_slots = memalign(N64_ROM_PAGE_BYTES, (size_t)slots * N64_ROM_PAGE_BYTES);
  if (!s_rom_slots) return NULL;
  s_rom_nslots = slots;
  s_rom_next = 0;
  s_rom_pi = pi;
  s_rom_bytes = (uint32_t)size;
  /* Every entry invalid and distinct: kseg0 addresses never go through the
   * TLB, so these never match (two matching entries would shut it down). */
  for (int i = 0; i < 32; i++) {
    C0_WRITE_INDEX(i);
    C0_WRITE_PAGEMASK(0);
    C0_WRITE_ENTRYHI(0x80000000u + (uint32_t)i * N64_ROM_PAGE_BYTES);
    C0_WRITE_ENTRYLO0(0);
    C0_WRITE_ENTRYLO1(0);
    C0_TLBWI();
  }
  s_rom_prev_handler = register_exception_handler(rom_exception_handler);
  *size_out = size;
  return (uint8_t *)(uintptr_t)ROM_WIN_VA;
}

uint32_t n64_platform_rom_window_misses(void) { return s_rom_misses; }

/* ---- Reads from a cartridge file, for the Tier 1 code cache ----------- */

uint32_t n64_platform_rom_file(const char *path) {
  const char *name = strncmp(path, "rom:/", 5) == 0 ? path + 5 : path;
  return (uint32_t)dfs_rom_addr(name);
}

void n64_platform_rom_read(void *dst, uint32_t pi, uint32_t len) {
  data_cache_hit_writeback_invalidate(dst, len);
  dma_read(dst, pi, len);
}

/* One read in flight at a time: dst and len in whole cache lines. */
static uint64_t s_rr_ticket;
void n64_platform_rom_read_begin(void *dst, uint32_t pi, uint32_t len) {
  data_cache_hit_writeback_invalidate(dst, len);
  s_rr_ticket = dma_read_async(dst, pi, len);
}
int n64_platform_rom_read_done(int wait) {
  if (wait) dma_wait_finished(s_rr_ticket);
  return dma_finished(s_rr_ticket);
}
/* Code written at p (after a read: the lines touched while it ran must not
 * hide the new bytes; the caller then relocates) becomes executable. */
void n64_platform_rom_read_settle(void *p, uint32_t len) { data_cache_hit_invalidate(p, len); }
void n64_platform_code_ready(void *p, uint32_t len) {
  data_cache_hit_writeback(p, len);
  inst_cache_hit_invalidate(p, len);
}
void *n64_platform_code_alloc(uint32_t len) { return memalign(32, len); }

/* ---- Code-cache pack (tools/n64/pack_code_cache.py) ------------------ */

typedef struct { uint32_t data, image, mem, entry, relocs, nrelocs; } CodePackEntry;
#define CODEPACK_BASE 0x80000000u   /* the modules' link base (n64/cc_module.ld) */
static pi_addr_t s_cp_pi;
static uint32_t s_cp_count, s_cp_max_relocs;
static uint32_t *s_cp_relocs;       /* scratch for one module's relocations */

static void codepack_read(void *dst, uint32_t off, uint32_t len) {
  data_cache_hit_writeback_invalidate(dst, len);
  dma_read(dst, s_cp_pi + off, len);
}

int n64_platform_codepack_open(const char *path, void (*size_cb)(uint32_t id, uint32_t bytes)) {
  const char *name = strncmp(path, "rom:/", 5) == 0 ? path + 5 : path;
  s_cp_pi = dfs_rom_addr(name);
  if (!s_cp_pi) return -1;
  uint32_t head[4] __attribute__((aligned(16)));
  codepack_read(head, 0, sizeof head);
  if (head[0] != 0x52434D31u) return -1;   /* 'RCM1' */
  s_cp_count = head[1];
  s_cp_max_relocs = head[2];
  s_cp_relocs = memalign(16, (s_cp_max_relocs ? s_cp_max_relocs : 1) * 8);
  const uint32_t index_bytes = s_cp_count * sizeof(CodePackEntry);
  CodePackEntry *index = memalign(16, index_bytes);
  if (!s_cp_relocs || !index) return -1;
  codepack_read(index, 16, index_bytes);
  for (uint32_t i = 0; i < s_cp_count; i++) size_cb(i, index[i].mem);
  free(index);
  return (int)s_cp_count;
}

/* The load in flight (one at a time): its image arrives by DMA; finishing
 * zeroes its bss, relocates it and makes it executable. */
static struct {
  int active;
  uint8_t *base;
  uint64_t ticket;
  CodePackEntry e;
} s_cp_pending;

void *n64_platform_codepack_begin(uint32_t id, void **base_out) {
  CodePackEntry e __attribute__((aligned(16)));
  codepack_read(&e, 16 + id * sizeof e, sizeof e);
  /* Whole cache lines, so invalidating the image never touches a neighbour. */
  uint8_t *base = memalign(16, (e.mem + 15u) & ~15u);
  *base_out = base;
  if (!base) return NULL;
  if (e.nrelocs) codepack_read(s_cp_relocs, e.relocs, e.nrelocs * 8);
  data_cache_hit_writeback_invalidate(base, (e.mem + 15u) & ~15u);
  s_cp_pending.ticket = dma_read_async(base, s_cp_pi + e.data, e.image);
  s_cp_pending.base = base;
  s_cp_pending.e = e;
  s_cp_pending.active = 1;
  return base;
}

void *n64_platform_codepack_finish(int wait) {
  if (!s_cp_pending.active) return NULL;
  if (!wait && !dma_finished(s_cp_pending.ticket)) return NULL;
  dma_wait_finished(s_cp_pending.ticket);
  s_cp_pending.active = 0;
  uint8_t *base = s_cp_pending.base;
  const CodePackEntry e = s_cp_pending.e;
  /* Lines touched while the DMA ran must not hide the new bytes. */
  data_cache_hit_invalidate(base, (e.image + 15u) & ~15u);
  if (e.mem > e.image) memset(base + e.image, 0, e.mem - e.image);
  /* Move the module from its link base to base: add the difference at each
   * internal relocation (imports were resolved when it was packed). */
  const uint32_t delta = (uint32_t)(uintptr_t)base - CODEPACK_BASE;
  for (uint32_t i = 0; i < e.nrelocs; i++) {
    const uint32_t r = s_cp_relocs[2 * i], extra = s_cp_relocs[2 * i + 1];
    uint32_t *p = (uint32_t *)(base + (r & 0x0FFFFFFFu));
    switch (r >> 28) {
    case 2: *p += delta; break;                                         /* R_MIPS_32 */
    case 4: *p = (*p & 0xFC000000u) | ((*p + (delta >> 2)) & 0x03FFFFFFu); break;  /* 26 */
    case 5: {                                                            /* HI16 */
      const uint32_t full = ((*p & 0xFFFFu) << 16) + extra + delta;
      *p = (*p & 0xFFFF0000u) | (((full + 0x8000u) >> 16) & 0xFFFFu);
      break;
    }
    case 6: *p = (*p & 0xFFFF0000u) | ((*p + delta) & 0xFFFFu); break;   /* LO16 */
    }
  }
  data_cache_hit_writeback(base, e.mem);
  inst_cache_hit_invalidate(base, e.mem);
  return base + e.entry;
}

void *n64_platform_codepack_load(uint32_t id, void **base_out) {
  if (!n64_platform_codepack_begin(id, base_out)) return NULL;
  return n64_platform_codepack_finish(1);
}

void n64_platform_codepack_free(void *base) { free(base); }

#ifdef N64_HANG_PROBE
/* Hang probe for hardware runs: a timer samples the interrupted CPU address
 * four times a second; when the host's frame counter has not moved for two
 * seconds it writes what it knows onto the last shown framebuffer (no log
 * on hardware without USB): recent CPU addresses, the host stage marker,
 * RSP and RDP status, Red's resident DMEM words, the S-DSP batch state. */
#include "red.h"
volatile uint32_t g_hang_where, g_hang_frame;
surface_t *volatile g_hang_fb;
static unsigned s_hang_last, s_hang_stuck;
static uint32_t s_hang_spins;
#ifdef N64_RSPDSP
void snesdsp_rsp_probe(uint32_t out[8]);
#endif
static void hang_line(surface_t *fb, int row, const char *text) {
  graphics_draw_text(fb, 16, 20 + row * 10, text);
}
#define DMEM32(off) (*(const volatile uint32_t *)(0xA4000000 + (off)))
#define DMEM16(off) (*(const volatile uint16_t *)(0xA4000000 + (off)))
static void hang_tick(int ovfl) {
  (void)ovfl;
  const uint32_t spins = DMEM32(0x44);
  const uint32_t dspins = spins - s_hang_spins;
  s_hang_spins = spins;
  if (g_hang_frame != s_hang_last) { s_hang_last = g_hang_frame; s_hang_stuck = 0; return; }
  if (++s_hang_stuck < 8) return;
  surface_t *fb = g_hang_fb;
  if (!fb) return;
  /* The RSP's PC, sampled many times: a loop shows as a small range. */
  uint16_t pcs[6]; int npc = 0; uint16_t lo = 0xffff, hi = 0;
  for (int i = 0; i < 400; i++) {
    const uint16_t pc = (uint16_t)(*(volatile uint32_t *)0xA4080000 & 0xfff);
    if (pc < lo) lo = pc;
    if (pc > hi) hi = pc;
    int k = 0;
    while (k < npc && pcs[k] != pc) k++;
    if (k == npc && npc < 6) pcs[npc++] = pc;
  }
  char t[48];
  graphics_draw_box(fb, 4, 4, fb->width - 8, 172, graphics_make_color(0, 0, 0, 255));
  graphics_set_color(graphics_make_color(255, 80, 80, 255), 0);
  snprintf(t, sizeof t, "HANG2 f%lu w%02lx s%u", (unsigned long)g_hang_frame,
           (unsigned long)g_hang_where, s_hang_stuck / 4);
  hang_line(fb, 0, t);
  snprintf(t, sizeof t, "SP %04lx PC %03x-%03x n%d", (unsigned long)(*(volatile uint32_t *)0xA4040010 & 0xffff),
           lo, hi, npc);
  hang_line(fb, 1, t);
  snprintf(t, sizeof t, "%03x %03x %03x %03x %03x %03x", npc > 0 ? pcs[0] : 0, npc > 1 ? pcs[1] : 0,
           npc > 2 ? pcs[2] : 0, npc > 3 ? pcs[3] : 0, npc > 4 ? pcs[4] : 0, npc > 5 ? pcs[5] : 0);
  hang_line(fb, 2, t);
  snprintf(t, sizeof t, "DP %04lx C%06lx E%06lx",
           (unsigned long)(*(volatile uint32_t *)0xA410000C & 0xffff),
           (unsigned long)(*(volatile uint32_t *)0xA4100008 & 0xffffff),
           (unsigned long)(*(volatile uint32_t *)0xA4100004 & 0xffffff));
  hang_line(fb, 3, t);
  snprintf(t, sizeof t, "R %08lx %08lx %08lx", (unsigned long)DMEM32(0x18), (unsigned long)DMEM32(0x1c),
           (unsigned long)DMEM32(0x20));
  hang_line(fb, 4, t);
  snprintf(t, sizeof t, "R %08lx %08lx %08lx", (unsigned long)DMEM32(0x24), (unsigned long)DMEM32(0x28),
           (unsigned long)DMEM32(0x2c));
  hang_line(fb, 5, t);
  snprintf(t, sizeof t, "R %08lx %08lx H%02lx T%02lx", (unsigned long)DMEM32(0x30), (unsigned long)DMEM32(0x34),
           (unsigned long)DMEM32(0x38), (unsigned long)DMEM32(0x3c));
  hang_line(fb, 6, t);
  {
    extern uint32_t rspq_ring_shadow[8], rspq_ring_readback_bad, rspq_ring_commands;
    /* Ring words that differ from what the CPU wrote: bit i = word i. */
    unsigned diff = 0;
    for (int i = 0; i < 8; i++)
      if (DMEM32(0x18 + 4 * i) != rspq_ring_shadow[i]) diff |= 1u << i;
    snprintf(t, sizeof t, "RB%lu X%02x C%lu S%08lx", (unsigned long)rspq_ring_readback_bad, diff,
             (unsigned long)rspq_ring_commands, (unsigned long)rspq_ring_shadow[6]);
    hang_line(fb, 14, t);
  }
  snprintf(t, sizeof t, "MB %08lx %08lx G%04lx", (unsigned long)DMEM32(0x08), (unsigned long)DMEM32(0x0c),
           (unsigned long)(DMEM32(0x40) & 0xffff));
  hang_line(fb, 7, t);
  snprintf(t, sizeof t, "IS %08lx d%lu", (unsigned long)spins, (unsigned long)dspins);
  hang_line(fb, 8, t);
  snprintf(t, sizeof t, "OV %08lx %08lx", (unsigned long)DMEM32(0x238), (unsigned long)DMEM32(0x23c));
  hang_line(fb, 9, t);
  snprintf(t, sizeof t, "DS n%u l%u L%lu P%lx", DMEM16(0x5f2), DMEM16(0x5f4), (unsigned long)DMEM32(0xdd8),
           (unsigned long)DMEM32(0xdd4));
  hang_line(fb, 10, t);
  snprintf(t, sizeof t, "A%06lx L%06lx O%06lx", (unsigned long)(DMEM32(0x5f8) & 0xffffff),
           (unsigned long)(DMEM32(0x5fc) & 0xffffff), (unsigned long)(DMEM32(0x600) & 0xffffff));
  hang_line(fb, 11, t);
  uint32_t fl[8] = {0};
#ifdef N64_RSPDSP
  snesdsp_rsp_probe(fl);
#endif
  snprintf(t, sizeof t, "F%lu %06lx %06lx D%06lx", (unsigned long)fl[0], (unsigned long)fl[1],
           (unsigned long)fl[2], (unsigned long)(g_red_dsp_done & 0xffffff));
  hang_line(fb, 12, t);
  snprintf(t, sizeof t, "CB n%lu l%lu R%lu/%lu M%08lx", (unsigned long)fl[3], (unsigned long)fl[4],
           (unsigned long)fl[5], (unsigned long)fl[6], (unsigned long)fl[7]);
  hang_line(fb, 13, t);
}
void hang_probe_start(void) {
  new_timer(TICKS_FROM_US(250000), TF_CONTINUOUS, hang_tick);
}
#endif

#ifdef SNESRECOMP_APU_TIME
/* runner/src/snes/apu.c's measurement builds: time in SPC catch-ups. */
uint64_t g_apu_time_ticks;
uint32_t snesrecomp_apu_ticks(void) { return TICKS_READ(); }
uint32_t n64_platform_apu_us(void) { return (uint32_t)TICKS_TO_US(g_apu_time_ticks); }
uint32_t n64_platform_ticks_us(uint64_t t) { return (uint32_t)TICKS_TO_US(t); }
#endif
