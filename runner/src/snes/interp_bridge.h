/*
 * interp_bridge — runs the guest 65816 for the frame drivers.
 *
 * The interpreter (interp816) shares the CpuState and the memory map
 * (cpu_read8/cpu_write8, cpu_state.h); translated blocks (jit816.inc) and
 * Tier 1's C (t1_bind.inc) run under its loop and leave to it whatever they
 * do not handle. A run ends when the interpreted routine returns past its
 * entry stack depth, at an interrupt handler's RTI, or (a frame driver's
 * run) at the clock deadline or a stable wait.
 */
#ifndef INTERP_BRIDGE_H
#define INTERP_BRIDGE_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
/* Dump the last n entries of the always-on global interp step ring
 * (pc/op/sp/frame per interpreted opcode) to `out` (NULL = stderr). */
void interp_bridge_dump_recent_steps(int n, FILE *out);
void interp_bridge_flush_apu_pending(void);

/* ── Always-on interpreter control-flow edge ring ───────────────────────
 * One record per control transfer the interpreter takes. A transfer that
 * repeats one of the last few records folds into that record's count, so a
 * spin costs a handful of records however long it runs and the path that
 * reached it stays readable afterwards. An arrival at a PC is an edge whose
 * to_pc24 is that PC: query the ring instead of arming a catch. */
enum {
    INTERP_EDGE_BRANCH = 1,  /* taken Bcc / BRA / BRL                     */
    INTERP_EDGE_JUMP,        /* JMP / JML                                 */
    INTERP_EDGE_CALL,        /* JSR / JSL executed by the interpreter     */
    INTERP_EDGE_RETURN,      /* RTS / RTL / RTI                           */
    INTERP_EDGE_VECTOR,      /* BRK / COP took its vector                 */
    INTERP_EDGE_EXTERNAL,    /* PC moved by something other than the last
                                opcode: interrupt delivery, a yield resume,
                                an unwind landing                          */
    INTERP_EDGE_ENTRY,       /* the host entered the bridge               */
    INTERP_EDGE_KIND_COUNT
};
typedef struct InterpEdge {
    uint32_t from_pc24;   /* last instruction before the transfer (0: ENTRY) */
    uint32_t to_pc24;
    int32_t  first_frame;
    int32_t  last_frame;
    uint32_t count;       /* times taken while folded into this record */
    uint16_t sp;          /* guest S on arrival (first time) */
    uint8_t  kind;        /* INTERP_EDGE_* */
    uint8_t  op;          /* opcode at from_pc24 */
} InterpEdge;
uint64_t interp_bridge_edge_total(void);     /* records ever appended */
int interp_bridge_edge_capacity(void);
/* Copy record `seq` (0 = oldest ever appended); 0 if evicted / not yet. */
int interp_bridge_edge_get(uint64_t seq, InterpEdge *out);
const char *interp_bridge_edge_kind_name(int kind);
void interp_bridge_dump_recent_edges(int n, FILE *out);

/* ── Always-on LLE resume-PC ring ───────────────────────────────────────
 * Every write of the scheduler resume PC and of the pending yield-unwind PC,
 * old -> new, with the named site that made it. */
enum {
    INTERP_RESUME_SITE_IRQ_PENDING,     /* auto-quiescent: IRQ line pending   */
    INTERP_RESUME_SITE_DEADLINE,        /* auto-quiescent: master deadline    */
    INTERP_RESUME_SITE_D9_IRQ,          /* $C0:84B2 wait specialization       */
    INTERP_RESUME_SITE_D9_DEADLINE,
    INTERP_RESUME_SITE_QUIESCENT,       /* stable CPU/memory state cycle      */
    INTERP_RESUME_SITE_STABLE_POLL,     /* stable-state poll (interrupt wait) */
    INTERP_RESUME_SITE_JOYPAD_WAIT,     /* auto-joypad $4212 wait             */
    INTERP_RESUME_SITE_NESTED_HANDOFF,  /* nested frame on scheduler's wait   */
    INTERP_RESUME_SITE_YIELD_FLAG,      /* scheduler yield flag matched       */
    INTERP_RESUME_SITE_WAI,
    INTERP_RESUME_SITE_DEADLINE_UNWIND, /* scheduler publishes deadline unwind */
    INTERP_RESUME_SITE_YIELD_UNWIND,    /* bounce owner consumes yield unwind */
    INTERP_RESUME_SITE_YIELD_PRIMITIVE, /* compiled yield primitive's sentinel */
    INTERP_RESUME_SITE_STEP_CAP,        /* step-cap bail                      */
    INTERP_RESUME_SITE_EXTERNAL,        /* interp_bridge_set_lle_resume_pc    */
    INTERP_RESUME_SITE_ROLLBACK,        /* rollback state load                */
    INTERP_RESUME_SITE_COUNT
};
enum {
    INTERP_RESUME_KIND_SET,             /* s_lle_resume_pc24 written          */
    INTERP_RESUME_KIND_UNWIND_ARM,      /* unwind armed for an outer frame    */
    INTERP_RESUME_KIND_UNWIND_CONSUME,  /* unwind landed: interp resumes there */
    INTERP_RESUME_KIND_RESTORE,         /* rollback restored the resume PC    */
};
typedef struct InterpResumeEvent {
    uint32_t old_pc24;
    uint32_t new_pc24;
    int32_t  frame;
    uint16_t sp;
    uint8_t  site;          /* INTERP_RESUME_SITE_* */
    uint8_t  kind;          /* INTERP_RESUME_KIND_* */
    int8_t   bridge_depth;  /* interp bridge nesting at the write */
    int8_t   sched_depth;   /* LLE scheduler nesting at the write */
    uint16_t pad;
} InterpResumeEvent;
uint64_t interp_bridge_resume_total(void);
int interp_bridge_resume_capacity(void);
int interp_bridge_resume_get(uint64_t seq, InterpResumeEvent *out);
const char *interp_bridge_resume_site_name(int site);
const char *interp_bridge_resume_kind_name(int kind);
void interp_bridge_dump_resume_ring(int n, FILE *out);

/* Steps, edges and resume writes together: what a halt or trap prints. */
void interp_bridge_dump_recent(int n, FILE *out);
#include "cpu_state.h"

/* Once port time is mapped, the frame timeline and interpreter catch-up
 * describe the same elapsed time. Extended-frame hosts use absolute sync;
 * legacy hosts and unmapped boot (e.g. Mega Man X's IPL polling) keep relative
 * catch-up. SA-1 already uses absolute frame time. */
static inline bool interp_bridge_use_absolute_apu_timeline(
    bool frame_timeline_active, bool is_sa1, bool mapped_extended_frame) {
  return frame_timeline_active && (is_sa1 || mapped_extended_frame);
}

/* Optional game policy invoked immediately before one interpreted opcode.
 * The bridge compares the live PC first, so ordinary interpreted instructions
 * pay only the address check. At a match it synchronizes registers into
 * CpuState, invokes the callback, then copies any changes back.
 *
 * Up to 192 registrations may be armed (LoROM FastROM bit7 is masked). Calling with a
 * non-NULL hook adds/replaces that PC; hook=NULL clears all slots. */
typedef void (*InterpPreOpcodeHook)(CpuState *cpu, uint32_t pc24);
void interp_bridge_set_pre_opcode_hook(uint32_t pc24,
                                       InterpPreOpcodeHook hook);
/* Compose without replacing an existing owner's callback. Duplicate pairs are
 * idempotent. Returns false on invalid input/capacity exhaustion. Callbacks run
 * in registration order; a redirect completes handling for that original PC. */
bool interp_bridge_add_pre_opcode_hook(uint32_t pc24, InterpPreOpcodeHook hook);
void interp_bridge_pre_opcode_redirect(uint32_t pc24);

/* Declare the instruction at pc24 the poll of a pure interrupt wait: what it
 * reads changes only when an interrupt handler runs. Under a master deadline,
 * a stable cycle that contains it is then replayed to the deadline instead of
 * interpreted: same guest clock, cycle count, refresh, open bus, APU time and
 * flushes, resume PC and registers as interpreting it. A cycle that reads a
 * device, writes, or could meet an IRQ is interpreted as if nothing were
 * declared. Up to 8 PCs, LoROM FastROM bit 7 masked; returns false when the
 * table is full. Host configuration: it lasts until
 * interp_bridge_clear_idle_polls(), across runs, resets and savestate loads,
 * and is not saved. Contract: docs/IDLE_POLL.md. */
bool interp_bridge_set_idle_poll(uint32_t pc24);
void interp_bridge_clear_idle_polls(void);

/*
 * Run the interpreter over guest code at entry_pc24, in the context of `cpu`.
 * `cpu` is updated in place. Returns:
 *   1 = the routine returned cleanly (balanced past entry);
 *   0 = the bridge bailed (iteration cap / contained failure).
 */
int interp_bridge_run(CpuState *cpu, uint32_t entry_pc24);

/* Only for a main-thread isolated scope entered outside all guest calls.
 * Discards host call-control left behind by a bounded scope's longjmp.
 * Simulation residue must separately be restored by the scope owner. */
bool interp_bridge_guest_scope_idle(void);
void interp_bridge_guest_scope_unwind(void);

/* Run an infinite cooperative-scheduler loop until it reaches yield_pc (its
 * vblank wait) with the byte at flag_addr equal to flag_value. Returns 1 on
 * a clean yield, 0 on the step cap. */
int interp_bridge_run_loop(CpuState *cpu, uint32_t entry_pc24,
                           uint32_t yield_pc, uint16_t flag_addr,
                           uint8_t flag_value);

/* Run a whole-program LLE continuation until it reaches a deterministic
 * read-only cycle: the complete architectural state repeats without any bus
 * write.  Such a cycle can only make progress through asynchronous hardware
 * (NMI/IRQ/coprocessor), so it is a general frame boundary rather than a
 * game-address hint. */
int interp_bridge_run_until_quiescent(CpuState *cpu, uint32_t entry_pc24);
uint32_t interp_bridge_lle_resume_pc(void);
/* Host override of the resume PC (recorded in the resume ring as external). */
void interp_bridge_set_lle_resume_pc(uint32_t pc);

/*
 * Rollback support: the bridge carries execution state across frames that no
 * guest snapshot can hold — the LLE resume cursor, the batched APU debt, and
 * the progress/livelock heuristic's per-address value cache and epochs. A
 * rewind that restores WRAM and the CPU but leaves these on the discarded
 * timeline makes the interpreter break out of a spin after a different number
 * of iterations, so the replayed frame consumes a different number of master
 * cycles: measured as hPos, apuCatchupCycles and autoJoyTimer diverging on
 * the FIRST replayed frame in ~92% of probes, with guest memory identical
 * (see snes_rb_probe.c). Opaque blob by design — its contents are the
 * bridge's business, and the caller only has to store and hand it back.
 */
size_t interp_bridge_rb_state_size(void);
#define INTERP_BRIDGE_STATE_CAPACITY 1024u
/* Read-only validation before restoring a persisted execution context. */
bool   interp_bridge_rb_state_valid(const void *in, size_t size);
void   interp_bridge_rb_state_save(void *out);
void   interp_bridge_rb_state_load(const void *in);

/* True if the most recent auto-quiescent yield was a 65816 WAI. The host
 * should deliver NMI/IRQ before resuming at interp_bridge_lle_resume_pc().
 * Sticky until read (then cleared). */
int interp_bridge_lle_took_wai(void);

/* True if the most recent auto-quiescent yield was a read-only spin (stable
 * CPU/memory state, no WAI) — e.g. a game polling $4210 for the NMI flag.
 * The host should deliver NMI to such a blocked game when NMI is enabled.
 * Sticky until read (then cleared). */
int interp_bridge_lle_took_quiescent(void);

/* Optional whole-program LLE deadline.  When nonzero, the auto-quiescent
 * bridge yields at the first architectural instruction boundary whose master
 * clock reaches this value.  Event-driven game schedulers use this to prevent
 * a productive CPU/MMIO loop from running across multiple vblanks atomically. */
void interp_bridge_set_master_deadline(uint64_t master_clock);
void interp_bridge_reset_dynamic_cache(void);

/* Execute an architectural interrupt handler through its terminal RTI. The
 * caller has already materialized the hardware interrupt frame. */
int interp_bridge_run_interrupt(CpuState *cpu, uint32_t entry_pc24);

/* Optional host hook; NULL by default. Fires once per interpreted opcode. */
extern void (*g_interp_bridge_pc_hook)(uint32_t pc24, int m_flag, int x_flag);
/* ── Interpreter execution counts ────────────────────────────────────────── */
typedef struct {
    uint64_t interp_insns, interp_cycles, master_cycles;
    int frame;
} InterpExecutionShare;
void InterpExecutionShareGet(InterpExecutionShare *out);
/* Post-mortem section "execution_share", with the trailing comma the other
 * dump_*_json sections use. */
void InterpExecutionShareDumpJson(FILE *f);

#endif /* INTERP_BRIDGE_H */
