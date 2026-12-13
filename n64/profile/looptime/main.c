/* Timing questions for a real N64, in one ROM. See docs/n64/ARES_TIMING.md.
 *
 * Everything runs once at start (about ten seconds), then the results are
 * shown in pages: A next page, B previous page, Z writes them to the flash
 * cart's SD card as looptime.txt. Each line is also sent to the IS-Viewer.
 *
 * A "loop" line is VR4300 cycles per loop turn; the loop itself is 3 cycles
 * (addiu, bnez, nop), and the bar of marks is the number with those 3 taken
 * off. Every number is followed by the same number in letters, because 0 and
 * 8 look alike on a photographed CRT:  0 X  1 I  2 Z  3 M  4 A  5 S  6 b
 * 7 T  8 H  9 P. */
#include <libdragon.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MAXLINES 160
#define PAGE 20
static char s_line[MAXLINES][64];
static int s_n;

static void put(const char *s) {
  if (s_n < MAXLINES) { snprintf(s_line[s_n], 64, "%.63s", s); s_n++; }
  debugf("[loop] %s\n", s);
}
static void section(const char *s) {
  char b[64]; snprintf(b, sizeof b, "-- %s", s); put(b);
  printf("%s...\n", s); console_render();
}
static void letters(char *out, double v) {
  static const char map[] = "XIZMASbTHP";
  char d[24]; snprintf(d, sizeof d, "%.2f", v);
  int k = 0;
  for (int i = 0; d[i] && k < 10; i++) out[k++] = (d[i] >= '0' && d[i] <= '9') ? map[d[i] - '0'] : d[i];
  out[k] = 0;
}
enum { kLoop, kNum };
static void rec(const char *name, double v, int kind, const char *unit) {
  char b[128], l[16], bar[40]; int k = 0;
  letters(l, v);
  if (kind == kLoop) {
    int n = (int)(v - 3.0 + 0.5);
    if (n > 0 && n <= 20)
      for (int i = 0; i < n; i++) { if (i && i % 5 == 0) bar[k++] = ' '; bar[k++] = '|'; }
  }
  bar[k] = 0;
  if (kind == kLoop) snprintf(b, sizeof b, "%-17s%8.2f %-7s %s", name, v, l, bar);
  else snprintf(b, sizeof b, "%-21s%10.2f %-9s %s", name, v, l, unit);
  put(b);
}

static uint32_t buf[256] __attribute__((aligned(32)));
static uint8_t dbuf[65536] __attribute__((aligned(32)));
static uint32_t code[16384] __attribute__((aligned(32)));   /* 64 KB of made-up code */

/* A timed loop written wholly in assembly, so the compiler cannot change its
 * shape: $9 counts the turns. %0 acc, %1 p, %2 q, %3 %4 floats, %5 %6
 * doubles, %7 turns. */
#define ASM(s) __asm__ volatile(".set push\n.set noreorder\n" s "\n.set pop" \
    : "+r"(acc) : "r"(p), "r"(q), "f"(fa), "f"(fb), "f"(da), "f"(db), "r"(turns) \
    : "$8", "$9", "$10", "$f0", "hi", "lo", "$31", "memory")
#define TN(name, n, body) do { \
    turns = (n); \
    disable_interrupts(); \
    uint32_t t0 = TICKS_READ(); \
    ASM("move $9,%7\n9:\n" body "\naddiu $9,$9,-1\nbnez $9,9b\nnop"); \
    uint32_t t1 = TICKS_READ(); \
    enable_interrupts(); \
    rec(name, (double)(t1 - t0) * 2.0 / (double)(n), kLoop, ""); } while (0)
#define T(name, body) TN(name, 100000, body)

#define R8(a) a ";" a ";" a ";" a ";" a ";" a ";" a ";" a
#define R4(a) a ";" a ";" a ";" a

static void cpu_tests(void) {
  register uint32_t acc = 0, q = 7, turns = 0;
  register uint32_t *p = buf;
  float fa = 1.5f, fb = 2.5f; double da = 1.5, db = 2.5;

  section("CPU: integer");
  T("empty", "");
  T("add x8", R8("addu %0,%0,%2"));
  T("nop x8", R8("nop"));
  T("sll x8", R8("sll $8,%2,3"));
  T("sllv x8", R8("sllv $8,%2,%2"));
  T("dsll x8", R8("dsll $8,%2,3"));
  T("dsllv x8", R8("dsllv $8,%2,%2"));
  T("daddu x8", R8("daddu $8,%2,%2"));
  T("slt x8", R8("slt $8,%2,%1"));
  T("multu", "multu %1,%2");
  T("mult,mflo", "mult %1,%2; mflo $8");
  T("dmultu", "dmultu %1,%2");
  T("divu", "divu $0,%1,%2");
  T("div,mflo", "div $0,%1,%2; mflo $8");
  T("ddivu", "ddivu $0,%1,%2");

  section("CPU: branches");
  T("b taken x4", "b 1f;nop;1: b 1f;nop;1: b 1f;nop;1: b 1f;nop;1:");
  T("bne untaken x4", R4("bne $0,$0,1f;nop") ";1:");
  T("bnel untaken x4", R4("bnel $0,$0,1f;nop") ";1:");
  T("beql taken x4", "beql $0,$0,1f;nop;1: beql $0,$0,1f;nop;1: beql $0,$0,1f;nop;1: beql $0,$0,1f;nop;1:");
  T("j x4", "j 1f;nop;1: j 1f;nop;1: j 1f;nop;1: j 1f;nop;1:");
  T("jal,jr,b x2", "jal 1f;nop;b 2f;nop;1: jr $31;nop;2: jal 1f;nop;b 2f;nop;1: jr $31;nop;2:");

  section("CPU: cached loads and stores");
  T("lw x8", "lw $8,0(%1);lw $8,4(%1);lw $8,8(%1);lw $8,12(%1);lw $8,16(%1);lw $8,20(%1);lw $8,24(%1);lw $8,28(%1)");
  T("lw,nop x4", R4("lw $8,0(%1);nop"));
  T("lw,nop2 x4", R4("lw $8,0(%1);nop;nop"));
  T("lw,lw,nop2 x2", "lw $8,0(%1);lw $8,4(%1);nop;nop;lw $8,8(%1);lw $8,12(%1);nop;nop");
  T("lw,add x4", R4("lw $8,0(%1);addu %0,%0,%2"));
  T("lw+use x4", R4("lw $8,0(%1);addu %0,%0,$8"));
  T("lw,nop,use x4", R4("lw $8,0(%1);nop;addu %0,%0,$8"));
  T("lw,lw,use2 x2", "lw $8,0(%1);lw $10,4(%1);addu %0,%0,$8;addu %0,%0,$10;lw $8,8(%1);lw $10,12(%1);addu %0,%0,$8;addu %0,%0,$10");
  buf[0] = (uint32_t)(uintptr_t)buf;
  T("lw chase x8", "lw $8,0(%1);lw $8,0($8);lw $8,0($8);lw $8,0($8);lw $8,0($8);lw $8,0($8);lw $8,0($8);lw $8,0($8)");
  T("lw,nop chase x4", "lw $8,0(%1);nop;lw $8,0($8);nop;lw $8,0($8);nop;lw $8,0($8);nop");
  T("lbu x8", "lbu $8,4(%1);lbu $8,5(%1);lbu $8,6(%1);lbu $8,7(%1);lbu $8,8(%1);lbu $8,9(%1);lbu $8,10(%1);lbu $8,11(%1)");
  T("lhu x8", R8("lhu $8,6(%1)"));
  T("ld x8", R8("ld $8,8(%1)"));
  T("lwl,lwr x4", R4("lwl $8,5(%1);lwr $8,8(%1)"));
  T("sw x8", "sw $0,64(%1);sw $0,68(%1);sw $0,72(%1);sw $0,76(%1);sw $0,80(%1);sw $0,84(%1);sw $0,88(%1);sw $0,92(%1)");
  T("sw,nop x4", R4("sw $0,64(%1);nop"));
  T("sw,add x4", R4("sw $0,64(%1);addu %0,%0,%2"));
  T("sb x8", R8("sb $0,65(%1)"));
  T("sd x8", R8("sd $0,72(%1)"));
  T("lw,sw x4", R4("lw $8,4(%1);sw $0,64(%1)"));
  T("lw,sw it x4", R4("lw $8,4(%1);sw $8,64(%1)"));
  T("sw,lw x4", R4("sw $0,64(%1);lw $8,4(%1)"));
  T("sw,lw same x4", R4("sw %2,64(%1);lw $8,64(%1)"));
  T("sw,nop,lw,nop x2", "sw $0,64(%1);nop;lw $8,4(%1);nop;sw $0,64(%1);nop;lw $8,4(%1);nop");
  T("lw,lw,sw,sw x2", "lw $8,4(%1);lw $10,8(%1);sw $8,64(%1);sw $10,68(%1);lw $8,4(%1);lw $10,8(%1);sw $8,64(%1);sw $10,68(%1)");

  section("CPU: floating point");
  T("add.s x4", R4("add.s $f0,%3,%4"));
  T("mul.s x4", R4("mul.s $f0,%3,%4"));
  TN("div.s x4", 20000, R4("div.s $f0,%3,%4"));
  TN("sqrt.s x4", 20000, R4("sqrt.s $f0,%3"));
  T("add.d x4", R4("add.d $f0,%5,%6"));
  T("mul.d x4", R4("mul.d $f0,%5,%6"));
  TN("div.d x4", 20000, R4("div.d $f0,%5,%6"));
  T("mov.s x8", R8("mov.s $f0,%3"));
  T("neg.s x8", R8("neg.s $f0,%3"));
  T("trunc.w.s x4", R4("trunc.w.s $f0,%3"));
  T("cvt.s.w x4", R4("cvt.s.w $f0,%3"));
  T("cvt.d.s x4", R4("cvt.d.s $f0,%3"));
  T("c.lt.s,bc1t x4", "c.lt.s %3,%4;bc1t 1f;nop;1: c.lt.s %3,%4;bc1t 1f;nop;1: c.lt.s %3,%4;bc1t 1f;nop;1: c.lt.s %3,%4;bc1t 1f;nop;1:");
  T("mtc1 x8", R8("mtc1 %2,$f0"));
  T("mfc1 x8", R8("mfc1 $8,%3"));
  T("mfc1+use x4", R4("mfc1 $8,%3;addu %0,%0,$8"));
  T("mtc1,mfc1 x4", R4("mtc1 %2,$f0;mfc1 $8,$f0"));
  T("dmtc1 x8", R8("dmtc1 %2,$f0"));
  T("dmfc1 x8", R8("dmfc1 $8,%5"));
  T("lwc1 x8", R8("lwc1 $f0,4(%1)"));
  T("swc1 x8", R8("swc1 %3,64(%1)"));
  T("lwc1+add.s x4", R4("lwc1 $f0,4(%1);add.s $f0,$f0,%4"));
  T("ldc1 x8", R8("ldc1 $f0,8(%1)"));

  section("CPU: uncached");
  p = (uint32_t *)(((uintptr_t)buf) | 0x20000000u);
  TN("lw kseg1 x1", 20000, "lw $8,0(%1)");
  TN("lw kseg1 x4", 20000, R4("lw $8,0(%1)"));
  TN("sw kseg1 x1", 20000, "sw $0,128(%1)");
  TN("sw kseg1 x4", 20000, R4("sw $0,128(%1)"));
  TN("sw kseg1 x8", 20000, R8("sw $0,128(%1)"));
  p = (uint32_t *)0xA4040010u;   /* SP_STATUS */
  TN("lw SP_STATUS x1", 20000, "lw $8,0(%1)");
  p = buf;
  (void)acc;
}

/* A walk over [a, e) a line (16 bytes) at a step: 4 instructions a line. */
static uint32_t walk_read(void *a, void *e) {
  register uint8_t *x = a, *end = e;
  uint32_t t0 = TICKS_READ();
  __asm__ volatile(".set push\n.set noreorder\n1: lw $8,0(%0)\naddiu %0,%0,16\nbne %0,%1,1b\nnop\n.set pop"
                   : "+r"(x) : "r"(end) : "$8", "memory");
  return TICKS_READ() - t0;
}
static uint32_t walk_write(void *a, void *e) {
  register uint8_t *x = a, *end = e;
  uint32_t t0 = TICKS_READ();
  __asm__ volatile(".set push\n.set noreorder\n1: sw $0,0(%0)\naddiu %0,%0,16\nbne %0,%1,1b\nnop\n.set pop"
                   : "+r"(x) : "r"(end) : "memory");
  return TICKS_READ() - t0;
}

static void chain(int lines) {   /* a jump from each 32-byte line to the next, then return */
  for (int i = 0; i < lines; i++) {
    uint32_t *w = &code[i * 8];
    const uint32_t next = (uint32_t)(uintptr_t)(w + 8);
    w[0] = (i == lines - 1) ? 0x03e00008u : (0x08000000u | ((next >> 2) & 0x03ffffffu));
    for (int k = 1; k < 8; k++) w[k] = 0;
  }
  data_cache_hit_writeback_invalidate(code, sizeof code);
  inst_cache_hit_invalidate(code, sizeof code);
}

static void cache_tests(void) {
  uint32_t dt;
  section("Caches (cycles a line)");
  uint8_t *other = (uint8_t *)code;

  disable_interrupts();
  walk_read(dbuf, dbuf + 4096);
  dt = 0; for (int i = 0; i < 64; i++) dt += walk_read(dbuf, dbuf + 4096);
  enable_interrupts();
  rec("d read, hit", dt * 2.0 / (64 * 256), kNum, "of 4 instr");

  data_cache_hit_writeback_invalidate(dbuf, sizeof dbuf);
  data_cache_hit_writeback_invalidate(other, sizeof code);
  disable_interrupts();
  walk_read(dbuf, dbuf + 65536);
  dt = 0; for (int i = 0; i < 4; i++) dt += walk_read(dbuf, dbuf + 65536);
  enable_interrupts();
  rec("d read, miss", dt * 2.0 / (4 * 4096), kNum, "clean victim");

  disable_interrupts();
  dt = 0;
  for (int i = 0; i < 16; i++) {
    walk_write(dbuf, dbuf + 8192);            /* the whole cache dirty */
    dt += walk_read(other, other + 8192);     /* 512 misses, each writes a line back */
  }
  enable_interrupts();
  rec("d read, miss", dt * 2.0 / (16 * 512), kNum, "dirty victim");

  disable_interrupts();
  walk_write(dbuf, dbuf + 4096);
  dt = 0; for (int i = 0; i < 64; i++) dt += walk_write(dbuf, dbuf + 4096);
  enable_interrupts();
  rec("d write, hit", dt * 2.0 / (64 * 256), kNum, "of 4 instr");

  disable_interrupts();
  walk_write(dbuf, dbuf + 65536);
  dt = 0; for (int i = 0; i < 4; i++) dt += walk_write(dbuf, dbuf + 65536);
  enable_interrupts();
  rec("d write, miss", dt * 2.0 / (4 * 4096), kNum, "dirty victim");

  chain(256);                                  /* 8 KB: stays in the 16 KB cache */
  void (*fn)(void) = (void (*)(void))(void *)code;
  disable_interrupts();
  fn();
  uint32_t t0 = TICKS_READ();
  for (int i = 0; i < 64; i++) fn();
  dt = TICKS_READ() - t0;
  enable_interrupts();
  rec("i jump chain, hit", dt * 2.0 / (64 * 256), kNum, "of j, nop");

  chain(2048);                                 /* 64 KB: every line misses */
  disable_interrupts();
  fn();
  t0 = TICKS_READ();
  for (int i = 0; i < 8; i++) fn();
  dt = TICKS_READ() - t0;
  enable_interrupts();
  rec("i jump chain, miss", dt * 2.0 / (8 * 2048), kNum, "of j, nop");

  /* Code overwritten without a flush. A console keeps running the old line. */
  section("Overwritten code");
  uint32_t *c = code;
  c[0] = 0x03e00008u; c[1] = 0x24020001u;      /* jr ra; li v0,1 */
  data_cache_hit_writeback_invalidate(c, 32);
  inst_cache_hit_invalidate(c, 32);
  int (*g)(void) = (int (*)(void))(void *)c;
  const int r0 = g();
  c[1] = 0x24020002u;                          /* li v0,2: in the data cache only */
  const int r1 = g();
  data_cache_hit_writeback(c, 32);             /* now in memory too */
  const int r2 = g();
  inst_cache_hit_invalidate(c, 32);
  const int r3 = g();
  char b[64];
  snprintf(b, sizeof b, "first %d  stored %d  written back %d  flushed %d", r0, r1, r2, r3);
  put(b);
  put("  (a console should say 1 1 1 2)");
}

static volatile uint32_t s_vi;
static void vi_cb(void) { s_vi++; }

static void bus_tests(void) {
  section("Memory and cartridge");
  uint32_t t0 = TICKS_READ();
  for (int i = 0; i < 16; i++) memcpy(code, dbuf, 65536);
  rec("memcpy 64 KB", (TICKS_READ() - t0) / 16.0 * 1e6 / TICKS_PER_SECOND, kNum, "us");
  t0 = TICKS_READ();
  for (int i = 0; i < 16; i++) memset(dbuf, 0, 65536);
  rec("memset 64 KB", (TICKS_READ() - t0) / 16.0 * 1e6 / TICKS_PER_SECOND, kNum, "us");
  data_cache_hit_writeback_invalidate(dbuf, sizeof dbuf);
  t0 = TICKS_READ();
  for (int i = 0; i < 4; i++) { dma_read_raw_async(dbuf, 0x10001000, 65536); dma_wait(); }
  rec("cart DMA 64 KB", (TICKS_READ() - t0) / 4.0 * 1e6 / TICKS_PER_SECOND, kNum, "us");
  t0 = TICKS_READ();
  for (int i = 0; i < 64; i++) { dma_read_raw_async(dbuf, 0x10001000 + i * 512, 512); dma_wait(); }
  rec("cart DMA 512 B", (TICKS_READ() - t0) / 64.0 * 1e6 / TICKS_PER_SECOND, kNum, "us");

  for (int i = 0; i < 4096; i += 16) dbuf[i] = 1;
  t0 = TICKS_READ();
  data_cache_hit_writeback(dbuf, 4096);
  rec("write back d 4 KB", (TICKS_READ() - t0) * 2.0 / 256, kNum, "cycles a line");
  t0 = TICKS_READ();
  inst_cache_hit_invalidate(code, 4096);
  rec("invalidate i 4 KB", (TICKS_READ() - t0) * 2.0 / 128, kNum, "cycles a line");

  register_VI_handler(vi_cb);
  uint32_t v = s_vi; const uint32_t lim = TICKS_READ();
  while (s_vi == v && TICKS_READ() - lim < TICKS_PER_SECOND) {}
  t0 = TICKS_READ(); v = s_vi;
  while (s_vi - v < 30 && TICKS_READ() - t0 < 2 * TICKS_PER_SECOND) {}
  if (s_vi - v >= 30) rec("one video frame", (TICKS_READ() - t0) / 30.0 * 1e6 / TICKS_PER_SECOND, kNum, "us");
  else put("one video frame: no interrupts seen");
  unregister_VI_handler(vi_cb);
}

DEFINE_RSP_UCODE(rsp_looptime);

static void rsp_tests(void) {
  static const char *name[] = {
    "empty", "add x8", "add chain x8", "vadd x8", "vadd chain x8", "vmul,vmac x4",
    "lw x8", "lw+use x4", "lqv x8", "sqv x8", "lqv+vadd x4", "b taken x4", "vadd,add x4" };
  section("RSP (RSP cycles a turn)");
  rsp_init();
  for (int k = 0; k < 13; k++) {
    const uint32_t n = 50000;
    static uint32_t par[4] __attribute__((aligned(16)));
    par[0] = n; par[1] = (uint32_t)k;
    data_cache_hit_writeback(par, sizeof par);
    rsp_load(&rsp_looptime);
    rsp_load_data(par, 8, 0);
    const uint32_t t0 = TICKS_READ();
    rsp_run_async();
    uint32_t dt;
    while (!(*SP_STATUS & SP_STATUS_HALTED) && (TICKS_READ() - t0) < TICKS_PER_SECOND / 2) {}
    dt = TICKS_READ() - t0;
    char nm[24]; snprintf(nm, sizeof nm, "rsp %s", name[k]);
    if (!(*SP_STATUS & SP_STATUS_HALTED)) {
      *SP_STATUS = SP_WSTATUS_SET_HALT;
      snprintf(nm, sizeof nm, "rsp %s: no end", name[k]); put(nm); continue;
    }
    /* (the RSP runs at two thirds of the CPU's 93.75 MHz) */
    rec(nm, (double)dt * 2.0 * (2.0 / 3.0) / n, kLoop, "");
  }
  data_cache_hit_writeback(dbuf, 4096);
  uint32_t t0 = TICKS_READ();
  for (int i = 0; i < 16; i++) rsp_load_data(dbuf, 4096, 0);
  rec("SP DMA 4 KB", (TICKS_READ() - t0) / 16.0 * 1e6 / TICKS_PER_SECOND, kNum, "us");
  t0 = TICKS_READ();
  for (int i = 0; i < 64; i++) rsp_load_data(dbuf, 64, 0);
  rec("SP DMA 64 B", (TICKS_READ() - t0) / 64.0 * 1e6 / TICKS_PER_SECOND, kNum, "us");
}

#define US(dt) ((double)(dt) * 1e6 / TICKS_PER_SECOND)
#define RDP(name, setup, draw) do { \
    uint32_t t0 = TICKS_READ(); \
    rdpq_attach(&fb, NULL); setup; draw; rdpq_detach_wait(); \
    rec(name, US(TICKS_READ() - t0), kNum, "us"); } while (0)
#define TILES(sz, body) for (int y = 0; y < 224; y += (sz)) for (int x = 0; x < 320; x += (sz)) { body; }

static void rdp_tests(void) {
  section("RDP (a 320x224 picture, microseconds)");
  surface_t fb = surface_alloc(FMT_RGBA16, 320, 240);
  surface_t t8 = surface_alloc(FMT_RGBA16, 8, 8), t32 = surface_alloc(FMT_RGBA16, 32, 32);
  for (int i = 0; i < 64; i++) ((uint16_t *)t8.buffer)[i] = (uint16_t)(i * 1021 + 1) | 1;
  for (int i = 0; i < 1024; i++) ((uint16_t *)t32.buffer)[i] = (uint16_t)(i * 61 + 1) | 1;
  data_cache_hit_writeback(t8.buffer, 128); data_cache_hit_writeback(t32.buffer, 2048);
  rdpq_init();
  RDP("nothing", (void)0, (void)0);
  RDP("nothing", (void)0, (void)0);
  RDP("fill, 1 rect", rdpq_set_mode_fill(RGBA32(40, 80, 120, 255)), rdpq_fill_rectangle(0, 0, 320, 224));
  RDP("fill, 8 rects", rdpq_set_mode_fill(RGBA32(40, 80, 120, 255)),
      for (int i = 0; i < 8; i++) rdpq_fill_rectangle(0, 0, 320, 224));
  RDP("fill, 1120 8x8", rdpq_set_mode_fill(RGBA32(40, 80, 120, 255)), TILES(8, rdpq_fill_rectangle(x, y, x + 8, y + 8)));
  RDP("fill, 224 lines", rdpq_set_mode_fill(RGBA32(40, 80, 120, 255)),
      for (int y = 0; y < 224; y++) rdpq_fill_rectangle(0, y, 320, y + 1));
  RDP("copy, 1120 8x8", (rdpq_set_mode_copy(false), rdpq_tex_upload(TILE0, &t8, NULL)),
      TILES(8, rdpq_texture_rectangle(TILE0, x, y, x + 8, y + 8, 0, 0)));
  RDP("copy, 1120 8x8+load", rdpq_set_mode_copy(false),
      TILES(8, (rdpq_tex_upload(TILE0, &t8, NULL), rdpq_texture_rectangle(TILE0, x, y, x + 8, y + 8, 0, 0))));
  RDP("copy, 70 32x32", (rdpq_set_mode_copy(false), rdpq_tex_upload(TILE0, &t32, NULL)),
      TILES(32, rdpq_texture_rectangle(TILE0, x, y, x + 32, y + 32, 0, 0)));
  RDP("copy, 70 32x32+load", rdpq_set_mode_copy(false),
      TILES(32, (rdpq_tex_upload(TILE0, &t32, NULL), rdpq_texture_rectangle(TILE0, x, y, x + 32, y + 32, 0, 0))));
  RDP("copy+alpha, 1120 8x8", (rdpq_set_mode_copy(true), rdpq_tex_upload(TILE0, &t8, NULL)),
      TILES(8, rdpq_texture_rectangle(TILE0, x, y, x + 8, y + 8, 0, 0)));
  RDP("1cyc tex, 1120 8x8", (rdpq_set_mode_standard(), rdpq_mode_combiner(RDPQ_COMBINER_TEX), rdpq_tex_upload(TILE0, &t8, NULL)),
      TILES(8, rdpq_texture_rectangle(TILE0, x, y, x + 8, y + 8, 0, 0)));
  RDP("1cyc tex, 70 32x32", (rdpq_set_mode_standard(), rdpq_mode_combiner(RDPQ_COMBINER_TEX), rdpq_tex_upload(TILE0, &t32, NULL)),
      TILES(32, rdpq_texture_rectangle(TILE0, x, y, x + 32, y + 32, 0, 0)));
  RDP("1cyc tex, 224 lines", (rdpq_set_mode_standard(), rdpq_mode_combiner(RDPQ_COMBINER_TEX), rdpq_tex_upload(TILE0, &t32, NULL)),
      for (int y = 0; y < 224; y++) rdpq_texture_rectangle(TILE0, 0, y, 320, y + 1, 0, y & 31));
  RDP("1cyc flat, 1 rect", (rdpq_set_mode_standard(), rdpq_mode_combiner(RDPQ_COMBINER_FLAT), rdpq_set_prim_color(RGBA32(200, 60, 60, 128))),
      rdpq_fill_rectangle(0, 0, 320, 224));
  RDP("1cyc flat, 8 rects", (rdpq_set_mode_standard(), rdpq_mode_combiner(RDPQ_COMBINER_FLAT), rdpq_set_prim_color(RGBA32(200, 60, 60, 128))),
      for (int i = 0; i < 8; i++) rdpq_fill_rectangle(0, 0, 320, 224));
  RDP("1cyc blend, 1 rect", (rdpq_set_mode_standard(), rdpq_mode_combiner(RDPQ_COMBINER_FLAT), rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY),
       rdpq_set_prim_color(RGBA32(200, 60, 60, 128))), rdpq_fill_rectangle(0, 0, 320, 224));
  RDP("1cyc blend, 8 rects", (rdpq_set_mode_standard(), rdpq_mode_combiner(RDPQ_COMBINER_FLAT), rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY),
       rdpq_set_prim_color(RGBA32(200, 60, 60, 128))), for (int i = 0; i < 8; i++) rdpq_fill_rectangle(0, 0, 320, 224));
  RDP("1cyc tex+blend, 8x8", (rdpq_set_mode_standard(), rdpq_mode_combiner(RDPQ_COMBINER_TEX), rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY),
       rdpq_tex_upload(TILE0, &t8, NULL)), TILES(8, rdpq_texture_rectangle(TILE0, x, y, x + 8, y + 8, 0, 0)));
}

static int s_pages, s_rdp_done;
static void show_page(int pg, const char *status) {
  console_clear();
  printf("N64 timing 3   page %d of %d\n\n", pg + 1, s_pages);
  for (int i = pg * PAGE; i < (pg + 1) * PAGE && i < s_n; i++) printf("%s\n", s_line[i]);
  for (int i = s_n; i < (pg + 1) * PAGE; i++) printf("\n");
  printf("\n0 X  1 I  2 Z  3 M  4 A  5 S  6 b  7 T  8 H  9 P\n");
  printf("A next  B back  Z save to SD  %s\n", s_rdp_done ? "" : "START RDP tests");
  printf("%s\n", status);
  console_render();
}

static const char *save_sd(void) {
  static bool mounted;
  if (!mounted && !debug_init_sdfs("sd:/", -1)) return "no SD card found";
  mounted = true;
  FILE *f = fopen("sd:/looptime.txt", "w");
  if (!f) return "could not open file";
  for (int i = 0; i < s_n; i++) fprintf(f, "%s\n", s_line[i]);
  fclose(f);
  return "saved looptime.txt";
}

int main(void) {
  debug_init_isviewer();
  console_init(); console_set_render_mode(RENDER_MANUAL);
  joypad_init();
  printf("N64 timing 3: measuring, about 15 seconds\n\n"); console_render();
  for (int i = 0; i < 256; i++) buf[i] = (uint32_t)i * 0x01010101u + 3;
  cpu_tests();
  cache_tests();
  bus_tests();
  rsp_tests();
  debugf("[loop] done\n");
  s_pages = (s_n + PAGE - 1) / PAGE;
  int pg = 0; const char *status = "";
  show_page(pg, status);
  for (;;) {
    joypad_poll();
    joypad_buttons_t b = joypad_get_buttons_pressed(JOYPAD_PORT_1);
#ifdef LOOPTIME_AUTO_RDP
    /* No pad in the emulator: Start once, then A every second and a half. */
    static int tick; tick++;
    if (tick == 50) b.start = 1; else if (tick > 50 && tick % 75 == 0) b.a = 1;
#endif
    if (b.a || b.c_right || b.d_right) { pg = (pg + 1) % s_pages; show_page(pg, status); }
    if (b.b || b.c_left || b.d_left) { pg = (pg + s_pages - 1) % s_pages; show_page(pg, status); }
    if (b.z) { show_page(pg, "saving..."); status = save_sd(); show_page(pg, status); }
    if (b.start && !s_rdp_done) {
      console_clear();
      rdp_tests();
      debugf("[loop] rdp done\n");
      s_rdp_done = 1; s_pages = (s_n + PAGE - 1) / PAGE; pg = s_pages - 1;
      status = "RDP tests added (last page)";
      show_page(pg, status);
    }
    wait_ms(20);
  }
}
