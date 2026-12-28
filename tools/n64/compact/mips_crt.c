/* What the emulated test (asm.sh) needs of an operating system: Linux system
 * calls (N32 numbers) under newlib, and the start. */
#include <stddef.h>
#include <errno.h>
#undef errno
extern int errno;
static long sys(long n, long a, long b, long c) {
  register long v __asm__("$2") = n, r4 __asm__("$4") = a, r5 __asm__("$5") = b, r6 __asm__("$6") = c, r7 __asm__("$7");
  __asm__ volatile("syscall" : "+r"(v), "=r"(r7) : "r"(r4), "r"(r5), "r"(r6) : "memory", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "hi", "lo");
  if (r7) { errno = (int)v; return -1; }
  return v;
}
int read(int f, void *p, size_t n) { return (int)sys(6000, f, (long)p, (long)n); }
int write(int f, const void *p, size_t n) { return (int)sys(6001, f, (long)p, (long)n); }
int open(const char *p, int fl, ...) { (void)fl; return (int)sys(6002, (long)p, 0, 0); }
int close(int f) { return (int)sys(6003, f, 0, 0); }
long lseek(int f, long o, int w) { return sys(6008, f, o, w); }
void _exit(int c) { for (;;) sys(6058, c, 0, 0); }
int fstat(int f, void *s) { (void)f; (void)s; return -1; }
int isatty(int f) { (void)f; return 0; }
int getpid(void) { return 1; }
int kill(int p, int s) { (void)p; _exit(128 + s); }
void *sbrk(ptrdiff_t n) { static char heap[64 << 20] __attribute__((aligned(16))); static size_t at; void *p = heap + at; if (at + (size_t)n > sizeof heap) return (void *)-1; at += (size_t)n; return p; }
extern int main(int, char **); extern void exit(int);
__attribute__((used)) void crt_main(int *sp) { extern char **environ; environ = (char **)(sp + sp[0] + 2); exit(main(sp[0], (char **)(sp + 1))); }
__asm__(".set noat\n.globl __start\n.ent __start\n__start:\n\t.set noreorder\n\tlui $28,%hi(_gp)\n\taddiu $28,$28,%lo(_gp)\n\tmove $4,$29\n\tli $1,-16\n\tand $29,$29,$1\n\taddiu $29,$29,-64\n\tjal crt_main\n\t nop\n\t.set reorder\n\t.end __start");
void __assert_func(const char *f, int l, const char *n, const char *e) { (void)f; (void)l; (void)n; (void)e; _exit(134); }
