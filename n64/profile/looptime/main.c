#include <libdragon.h>
#include <stdint.h>
static volatile uint32_t buf[256] __attribute__((aligned(16)));
#define T(name, body) do { \
  uint32_t t0 = TICKS_READ(); \
  for (int i = 0; i < 100000; i++) { body; } \
  uint32_t t1 = TICKS_READ(); \
  double c = (double)(t1 - t0) / 100000.0 * 2.0; debugf("[loop] %-12s %6.2f cycles per turn\n", name, c); printf("%-12s %6.2f cycles per turn\n", name, c); } while (0)
int main(void) {
  debug_init_isviewer();
  console_init(); console_set_render_mode(RENDER_MANUAL);
  printf("N64 loop timing (VR4300 cycles)\n\n");
  for (int i = 0; i < 256; i++) buf[i] = i + 3;
  volatile uint32_t a = 123456789, b = 7, r = 0; uint32_t x = 1;
  register uint32_t ra = a, rb = b, acc = 0;
  for (int rep = 0; rep < 1; rep++) {
    T("empty", __asm__ volatile("" ::: "memory"));
    T("add x8", __asm__ volatile("addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1; addu %0,%0,%1" : "+r"(acc) : "r"(rb)));
    T("divu x1", __asm__ volatile("divu $0,%0,%1; mflo %2" : : "r"(ra), "r"(rb), "r"(acc)); __asm__ volatile("" : "+r"(acc)));
    T("mult x1", __asm__ volatile("multu %0,%1" : : "r"(ra), "r"(rb) : "hi", "lo"));
    T("lw x8", __asm__ volatile("lw $8,0(%0); lw $8,4(%0); lw $8,8(%0); lw $8,12(%0); lw $8,16(%0); lw $8,20(%0); lw $8,24(%0); lw $8,28(%0)" : : "r"(buf) : "$8"));
    T("lw+use x4", __asm__ volatile("lw $8,0(%1); addu %0,%0,$8; lw $8,4(%1); addu %0,%0,$8; lw $8,8(%1); addu %0,%0,$8; lw $8,12(%1); addu %0,%0,$8" : "+r"(acc) : "r"(buf) : "$8"));
    T("lw,nop,use x4", __asm__ volatile("lw $8,0(%1); nop; addu %0,%0,$8; lw $8,4(%1); nop; addu %0,%0,$8; lw $8,8(%1); nop; addu %0,%0,$8; lw $8,12(%1); nop; addu %0,%0,$8" : "+r"(acc) : "r"(buf) : "$8"));
    T("lbu x8", __asm__ volatile("lbu $8,0(%0); lbu $8,1(%0); lbu $8,2(%0); lbu $8,3(%0); lbu $8,4(%0); lbu $8,5(%0); lbu $8,6(%0); lbu $8,7(%0)" : : "r"(buf) : "$8"));
    T("sw x8", __asm__ volatile("sw $0,0(%0); sw $0,4(%0); sw $0,8(%0); sw $0,12(%0); sw $0,16(%0); sw $0,20(%0); sw $0,24(%0); sw $0,28(%0)" : : "r"(buf)));
  }
  (void)r; (void)x;
  printf("\nempty = loop overhead (3).\nSubtract it from the others.\n"); console_render();
  debugf("[loop] done\n");
  for (;;) {}
}
