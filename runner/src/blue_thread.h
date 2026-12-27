/* The Blue thread: the 65816 on its own host stack. Green, the frame driver
 * and the rest of the CPU work, runs on the main stack.
 *
 * The frame driver runs the guest program through blue_run_until_quiescent
 * instead of interp_bridge_run_until_quiescent: the same run, on a second
 * host stack, so the guest can yield in the middle of it (blue_yield) for
 * Green's work while it waits for the sound chip's RSP task. */
#ifndef SNESRECOMP_BLUE_THREAD_H
#define SNESRECOMP_BLUE_THREAD_H

#include <stdint.h>
#include "cpu_state.h"
#if SNESRECOMP_BLUE_THREAD
#include "run_flags.h"
#endif

#ifndef SNESRECOMP_BLUE_THREAD
#define SNESRECOMP_BLUE_THREAD 0
#endif

#if SNESRECOMP_BLUE_THREAD
/* Drop-in for interp_bridge_run_until_quiescent in a frame driver. */
int blue_run_until_quiescent(CpuState *cpu, uint32_t entry_pc24);

/* Whether the caller runs on the Blue thread. */
int blue_is_current(void);

/* Yield (Blue, at a safe point, when the run flags ask for a switch): Green
 * clears RUN_FLAG_WANT_GREEN, runs its service and switches back; the
 * driver does not see it. The service must not touch emulated state (the
 * 65816's run is mid-flight), so a yield never changes results; it is where
 * Green's independent work goes. Defined with the run flags (run_flags.h). */
void blue_yield(void);
void blue_set_green_service(void (*service)(void));
/* Green's safe point, for its service: stop and hand the CPU back to Blue
 * (RUN_FLAG_WANT_BLUE: what Blue waits for is ready). */
static inline int blue_green_should_return(void) { return (run_flags() & RUN_FLAG_WANT_BLUE) != 0; }

/* Optional: the host stack the guest runs on, [lo, top) (default: 256 KB
 * from malloc). A host that places its stack for the data cache gives the
 * guest the same placement: the guest's frames are the hot ones. Call
 * before the first run. */
void blue_set_stack(void *lo, void *top);

/* Yields so far (diagnostics). */
extern uint32_t g_blue_yields;
#else
#include "snes/interp_bridge.h"
static inline int blue_run_until_quiescent(CpuState *cpu, uint32_t entry_pc24) {
  return interp_bridge_run_until_quiescent(cpu, entry_pc24);
}
static inline int blue_is_current(void) { return 0; }
#endif

#endif
