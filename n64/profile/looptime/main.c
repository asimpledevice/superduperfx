/* Loop timing on the VR4300: cycles per loop turn for small instruction
 * patterns, printed to the IS-Viewer and on screen (so it runs from a flash
 * cart). See docs/n64/ARES_TIMING.md. The empty loop is 3 cycles; the bar and
 * the number in brackets have it removed. Digits are followed by a bar of
 * marks (one per cycle, a gap every five) because 0 and 8 look alike on a
 * photographed CRT. */
#include <libdragon.h>
#include <stdint.h>
static volatile uint32_t buf[256] __attribute__((aligned(16)));
static void show(const char *name, uint32_t dt) {
  double c = (double)dt / 100000.0 * 2.0;
  int n = (int)(c - 3.0 + 0.5);
  char bar[64]; int k = 0;
  for (int i = 0; i < n && k < 60; i++) { if (i && i % 5 == 0) bar[k++] = ' '; bar[k++] = '|'; }
  bar[k] = 0;
  debugf("[loop] %-13s %6.2f (%2d) %s\n", name, c, n, bar);
  printf("%-13s %6.2f (%2d) %s\n", name, c, n, bar);
}
#define T(name, body) do { \
  uint32_t t0 = TICKS_READ(); \
  for (int i = 0; i < 100000; i++) { body; } \
  uint32_t t1 = TICKS_READ(); \
  show(name, t1 - t0); } while (0)
#define A(s) __asm__ volatile(s : "+r"(acc) : "r"(p) : "$8", "$9")
int main(void) {
  debug_init_isviewer();
  console_init(); console_set_render_mode(RENDER_MANUAL);
  printf("N64 loop timing 2: cycles per turn\n\n");
  for (int i = 0; i < 256; i++) buf[i] = i + 3;
  register uint32_t acc = 0;
  register volatile uint32_t *p = buf;
  T("empty", __asm__ volatile("" ::: "memory"));
  T("add x8", A("addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1"));
  T("lw x8", A("lw $8,0(%1); lw $8,4(%1); lw $8,8(%1); lw $8,12(%1); lw $8,16(%1); lw $8,20(%1); lw $8,24(%1); lw $8,28(%1)"));
  T("lw,nop x4", A("lw $8,0(%1); nop; lw $8,4(%1); nop; lw $8,8(%1); nop; lw $8,12(%1); nop"));
  T("lw,lw,nop2 x2", A("lw $8,0(%1); lw $8,4(%1); nop; nop; lw $8,8(%1); lw $8,12(%1); nop; nop"));
  T("sw x8", A("sw $0,0(%1); sw $0,4(%1); sw $0,8(%1); sw $0,12(%1); sw $0,16(%1); sw $0,20(%1); sw $0,24(%1); sw $0,28(%1)"));
  T("sw,nop x4", A("sw $0,0(%1); nop; sw $0,4(%1); nop; sw $0,8(%1); nop; sw $0,12(%1); nop"));
  T("lw,sw x4", A("lw $8,0(%1); sw $0,32(%1); lw $8,4(%1); sw $0,36(%1); lw $8,8(%1); sw $0,40(%1); lw $8,12(%1); sw $0,44(%1)"));
  T("lw,sw same x4", A("lw $8,0(%1); sw $8,32(%1); lw $8,4(%1); sw $8,36(%1); lw $8,8(%1); sw $8,40(%1); lw $8,12(%1); sw $8,44(%1)"));
  T("lw+use x4", A("lw $8,0(%1); addu %0,%0,$8; lw $8,4(%1); addu %0,%0,$8; lw $8,8(%1); addu %0,%0,$8; lw $8,12(%1); addu %0,%0,$8"));
  T("lw,add x4", A("lw $8,0(%1); addu %0,%0,%1; lw $8,4(%1); addu %0,%0,%1; lw $8,8(%1); addu %0,%0,%1; lw $8,12(%1); addu %0,%0,%1"));
  T("lw,nop,use x4", A("lw $8,0(%1); nop; addu %0,%0,$8; lw $8,4(%1); nop; addu %0,%0,$8; lw $8,8(%1); nop; addu %0,%0,$8; lw $8,12(%1); nop; addu %0,%0,$8"));
  T("lw,lw,use2 x2", A("lw $8,0(%1); lw $9,4(%1); addu %0,%0,$8; addu %0,%0,$9; lw $8,8(%1); lw $9,12(%1); addu %0,%0,$8; addu %0,%0,$9"));
  T("lbu x8", A("lbu $8,0(%1); lbu $8,1(%1); lbu $8,2(%1); lbu $8,3(%1); lbu $8,4(%1); lbu $8,5(%1); lbu $8,6(%1); lbu $8,7(%1)"));
  printf("\n(n) and the bar: empty's 3 removed.\n");
  console_render();
  debugf("[loop] done\n");
  for (;;) {}
}
