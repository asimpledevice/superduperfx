#pragma once
/* The emulated machine's structures (Snes, Cpu, Apu, ...): there is one
 * machine, so the first of each is a static, which the data layout can put at
 * a data-cache position of its own (n64/dcache_pos.txt); from the heap it
 * would lie wherever the program's size and the allocations before it leave
 * it. A second one (the tests compare two) comes from the heap.
 *
 * MACHINE_STATIC(Type, name) at file scope, then name_new() (zeroed with its
 * padding: saveload and co-sim hashes cover it) and name_delete(). */
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define MACHINE_STATIC(Type, name)                                    \
  static Type s_##name;                                               \
  static bool s_##name##_taken;                                       \
  static Type *name##_new(void) {                                     \
    if (s_##name##_taken) return calloc(1, sizeof(Type));             \
    s_##name##_taken = true;                                          \
    memset(&s_##name, 0, sizeof(Type));                               \
    return &s_##name;                                                 \
  }                                                                   \
  static void name##_delete(Type *p) {                                \
    if (p == &s_##name) s_##name##_taken = false; else free(p);       \
  }
