/*
 * interp_bridge contract harness (no game / no ROM): the bridge over a flat
 * bus (bus_at, WRAM in g_ram), with fakes for the rest of the runtime.
 *
 * Build/run: tests/interp816/run.sh. Validation only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "interp_bridge.h"   /* -> cpu_state.h (types, inline frame helpers) */
#include "cpu_plain_rom_read.h"
#include "snes.h"            /* Snes storage for the bridge's APU clock hook */
#include "apu.h"
#include "sa1.h"
#include "snes_cycles.h"

CpuState g_cpu;

#define MEMSZ 0x1000000u
static uint8_t *RAM;
/* WRAM is g_ram (cpu_state.h), which the bridge also reads directly: banks
 * $7E/$7F, and the low 8 KB of banks $00-$3F/$80-$BF mirrors $7E:0000. The
 * rest of the 24-bit bus is RAM. */
uint8 g_ram[0x20000];
uint8 g_open_bus;
static uint8_t *bus_at(uint32_t a) {
    a &= 0xFFFFFF;
    const uint8_t bank = (uint8_t)(a >> 16); const uint16_t adr = (uint16_t)a;
    if (bank == 0x7E || bank == 0x7F) return &g_ram[a - 0x7E0000u];
    if (!(bank & 0x40) && adr < 0x2000) return &g_ram[adr];
    return &RAM[a];
}
static void bus_clear(void) { memset(RAM, 0, MEMSZ); memset(g_ram, 0, sizeof g_ram); }
/* ── fakes the bridge links against ── */
int snes_frame_counter = 0;
static Snes g_test_snes;
static uint64_t g_test_irq_master;
Snes *g_snes = &g_test_snes;
uint64_t g_apu_last_sync_master;
int g_interp_apu_driving;
static bool g_frame_timeline, g_extended_frames;
static unsigned g_absolute_syncs, g_relative_syncs;
/* No guest time for the SPC here: no port write is queued, no port poll replayed. */
int rtl_apu_ports_peek(uint8_t out[4]) { (void)out; return 0; }
unsigned apu_portQueueDepth(const Apu *apu) { (void)apu; return 0; }
bool rtl_apu_frame_timeline_active(void) { return g_frame_timeline; }
bool rtl_apu_extended_frame_timing(void) { return g_extended_frames; }
void rtl_sync_apu_to_cpu_locked(void) { ++g_absolute_syncs; }
bool sa1_cpu_irq_pending(const Sa1 *sa1) { (void)sa1; return false; }
int g_recomp_stack_top;
uint8 g_memsel;
/* DRAM refresh watermarks (common_cpu_infra.c) and the fast read map
 * (cpu_fast_map.c; off in this build, so validation has nothing to do). */
uint64_t g_refresh_charged_upto, g_refresh_phase;
void cpu_fast_map_validate(void) {}
void debug_on_block_enter(uint32_t pc, uint32_t a, uint32_t x, uint32_t y) {
    (void)pc; (void)a; (void)x; (void)y;
}
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
/* This focused bridge harness does not enter isolated guest scopes. */
void RtlGuestScopeCheckpoint(void) {}

/* Per-frame NMI/IRQ tally (ppu_dma_trace.c in the real runner). */
void ppudma_note_interrupt(int is_nmi) { (void)is_nmi; }
uint32_t cpu_region_speed(uint32_t addr24) {
    return (uint32_t)snes_region_speed(addr24, g_memsel);
}
uint8_t sdd1_read(Sdd1 *sdd1, uint16_t addr) {
    (void)sdd1;
    (void)addr;
    return 0;
}

/* The run-name stack (common_cpu_infra.c): the test doubles record what the
 * bridge pushed. */
const char *g_last_recomp_func = "(none)";
static const char *g_push_log[16];
static int g_push_count = 0;
static int g_interp_push_count = 0;
static int g_push_depth = 0;
static int g_pop_underflow = 0;
/* The test's CPU state is the runtime's one CpuState (g_cpu, above): the
 * register accessors (cpu_regs.h) read it. */
/* DRAM refresh tax (common_cpu_infra.c in the real runner). The model is
 * the clocks owed when a run starts: the first charge call pays them, later
 * calls are no-ops. */
static uint64_t g_refresh_owed;
void snes_refresh_charge(void) {
    g_master_cycles += g_refresh_owed;
    g_refresh_owed = 0;
}
static void redirect_to_return(CpuState *cpu, uint32_t pc) {
    (void)cpu; (void)pc;
    interp_bridge_pre_opcode_redirect(0x008500);
}
void RecompStackPush(const char *name) {
    ++g_interp_push_count;
    if (g_push_count < 16) g_push_log[g_push_count] = name;
    g_push_count++;
    g_push_depth++;
    if (g_recomp_stack_top < 64) g_recomp_stack_top++;
}
void RecompStackPop(void) {
    if (g_push_depth <= 0) g_pop_underflow = 1;
    g_push_depth--;
    if (g_recomp_stack_top > 0) g_recomp_stack_top--;
}
void snes_catchupApu(Snes *snes) { (void)snes; ++g_relative_syncs; }
void snes_sync_master_clock(Snes *snes, uint64_t master_clock) {
    if (g_test_irq_master && master_clock >= g_test_irq_master)
        snes->inIrq = true;
}
void cart_sync_coprocessors(Cart *cart, uint64_t master_clock) {
    (void)cart; (void)master_clock;
}
/* A plain LoROM cart over the flat RAM: $8000-$FFFF of every non-WRAM bank is
 * ROM. The stable-poll detector asks the cart which reads are ROM. */
static Cart g_test_cart;
uint8_t *cart_getRomPtr(Cart *cart, uint8_t bank, uint16_t adr) {
    (void)cart;
    if (bank == 0x7E || bank == 0x7F || adr < 0x8000) return NULL;
    return &(*bus_at(((uint32_t)bank << 16) | adr));
}
/* cpu_state.c isn't linked here; the bridge's constructor installs its
 * step-ring dump into this hook, so provide the slot. */
void (*g_interp_recent_dump_hook)(int n, FILE *out) = 0;
uint8 cpu_read8(CpuState *cpu, uint32 bank_arg, uint32 addr_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg;
    (void)cpu; return (*bus_at((((uint32)bank << 16) | addr) & 0xFFFFFF));
}
/* Model the claimed immutable read through this harness's flat-memory bus.
 * The actual cpu_state implementation/latches have their own bus test. */
bool cpu_read8_plain_rom(CpuState *cpu, uint8 bank, uint16 addr, uint8 *out) {
    if (addr < 0x8000 || !g_snes || !g_snes->cart ||
        (g_snes->cart->type != CART_LOROM && g_snes->cart->type != CART_HIROM) ||
        !cart_getRomPtr(g_snes->cart, bank, addr)) return false;
    *out = cpu_read8(cpu, bank, addr);
    return true;
}
/* Write-site attribution probe (S16): what the bridge published as the
 * executing opcode's PC when this store reached the bus. */
extern uint32_t g_interp_wlog_pc24;
static uint32_t g_write_site_pc24 = 0xFFFFFFFFu;
void cpu_write8(CpuState *cpu, uint32 bank_arg, uint32 addr_arg, uint32 v_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg; uint8 v = (uint8)v_arg;
    (void)cpu; (*bus_at((((uint32)bank << 16) | addr) & 0xFFFFFF)) = v;
    if (bank == 0 && addr == 0x0420) g_write_site_pc24 = g_interp_wlog_pc24;
}
uint16 cpu_read16(CpuState *cpu, uint32 bank_arg, uint32 addr_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg;
    uint8 lo = cpu_read8(cpu, bank, addr);
    uint8 hi = cpu_read8(cpu, bank, (uint16)(addr + 1));
    return (uint16)(lo | ((uint16)hi << 8));
}
void cpu_write16(CpuState *cpu, uint32 bank_arg, uint32 addr_arg, uint32 v_arg) { uint8 bank = (uint8)bank_arg; uint16 addr = (uint16)addr_arg; uint16 v = (uint16)v_arg;
    cpu_write8(cpu, bank, addr, (uint8)v);
    cpu_write8(cpu, bank, (uint16)(addr + 1), (uint8)(v >> 8));
}
static int g_fail = 0, g_check = 0;
#define CHECK(cond, ...) do { g_check++; if (!(cond)) { \
    g_fail++; printf("    FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void init_cpu(void) {
    memset(&g_cpu, 0, sizeof g_cpu);
    cpu_set_S(0x01FF); cpu_set_emulation(1); cpu_set_m_flag(1); cpu_set_x_flag(1);
    cpu_set_flag_I(1);
}
static void load(uint32 pc24, const uint8_t *code, int len) {
    memcpy(bus_at(pc24 & 0xFFFFFF), code, (size_t)len);
}

static unsigned hook_order,hook_a,hook_b,hook_c,hook_dest;
static void observe_a(CpuState *cpu,uint32_t pc) {
    (void)pc;++hook_a;hook_order=hook_order*10+1;cpu_set_X(0x23);
}
static void redirect_b(CpuState *cpu,uint32_t pc) {
    (void)cpu;(void)pc;++hook_b;hook_order=hook_order*10+2;
    interp_bridge_pre_opcode_redirect(0x008010);
}
static void forbidden_c(CpuState *cpu,uint32_t pc) {(void)cpu;(void)pc;++hook_c;}
/* S17: a "device" that answers on the 10th time the loop head is reached. */
static unsigned g_poll_visits;
static uint32_t g_poll_answer_addr;
static uint8_t g_poll_answer_value;
static void poll_device(CpuState *cpu, uint32_t pc) {
    (void)cpu; (void)pc;
    if (++g_poll_visits == 10)
        (*bus_at(g_poll_answer_addr & 0xFFFFFF)) = g_poll_answer_value;
}
/* Run `code` at $8000 as a cooperative-scheduler task whose RTS lands in the
 * scheduler's own wait at $8100 (LDA $20; BNE self, flag value 0). */
static int run_poll_task(const uint8_t *code, int len) {
    static const uint8_t scheduler_wait[] = {0xAD,0x20,0x00, 0xD0,0xFB};
    load(0x8000, code, len);
    load(0x8100, scheduler_wait, sizeof scheduler_wait);
    cpu_write8(&g_cpu, 0, cpu_S(), 0x80); cpu_set_S(cpu_S() - 1);
    cpu_write8(&g_cpu, 0, cpu_S(), 0xFF); cpu_set_S(cpu_S() - 1);
    return interp_bridge_run_loop(&g_cpu, 0x008000, 0x008100, 0x0020, 0);
}
static int resume_ring_has(uint64_t since, int site, int kind) {
    InterpResumeEvent e;
    for (uint64_t q = since; q < interp_bridge_resume_total(); q++)
        if (interp_bridge_resume_get(q, &e) && e.site == site && e.kind == kind)
            return 1;
    return 0;
}
static void observe_dest(CpuState *cpu,uint32_t pc) {(void)cpu;(void)pc;++hook_dest;}
/* S18: interpreted opcodes, counted through the bridge's per-opcode hook. */
static unsigned g_s18_steps;
static void s18_count(uint32_t pc24, int m, int x) {(void)pc24;(void)m;(void)x;++g_s18_steps;}

/* S18: one whole-program run of `code` at $00:8900 to a master deadline
 * 50000 master clocks out. `declare`: 0 clears every idle poll, S18_KEEP
 * leaves the table as it is, any other value is the one poll declared. What
 * is recorded is everything a replay must reproduce: guest clocks, the exit
 * and its PC, registers, open bus, APU flushes and memory. */
#define S18_KEEP 0xFFFFFFFFu
static uint64_t g_s18_span = 50000;   /* master clocks to the deadline */
typedef struct {
    int rc, site; uint64_t master; uint32_t resume;
    uint16_t a, x, y, s; uint8_t p, open_bus;
    unsigned syncs, interpreted; uint32_t ram_sum;
} S18Run;
static S18Run s18_run(const uint8_t *code, int len, uint32_t declare, int i_flag) {
    S18Run r; memset(&r, 0, sizeof r);
    bus_clear(); init_cpu();
    cpu_set_emulation(0); cpu_set_flag_I((uint8)(i_flag ? 1 : 0));
    load(0x8900, code, len);
    (*bus_at(0x2140)) = 0xAA;                       /* an APU port that reads non-zero */
    interp_bridge_reset_dynamic_cache();
    if (declare != S18_KEEP) {
        interp_bridge_clear_idle_polls();
        if (declare) interp_bridge_set_idle_poll(declare);
    }
    g_master_cycles = 1000;
    interp_bridge_set_master_deadline(1000 + g_s18_span);
    const unsigned syncs0 = g_relative_syncs;
    const uint64_t ev0 = interp_bridge_resume_total();
    g_s18_steps = 0;
    g_interp_bridge_pc_hook = s18_count;
    r.rc = interp_bridge_run_until_quiescent(&g_cpu, 0x008900);
    g_interp_bridge_pc_hook = NULL;
    interp_bridge_set_master_deadline(0);
    r.master = g_master_cycles;
    r.resume = interp_bridge_lle_resume_pc();
    r.site = -1;
    { InterpResumeEvent e;
      const uint64_t n = interp_bridge_resume_total();
      if (n > ev0 && interp_bridge_resume_get(n - 1, &e)) r.site = e.site; }
    r.a = cpu_A(); r.x = cpu_X(); r.y = cpu_Y(); r.s = cpu_S(); r.p = cpu_P();
    r.open_bus = g_open_bus;
    r.syncs = g_relative_syncs - syncs0; r.interpreted = g_s18_steps;
    for (uint32_t i = 0; i < 0x2000; i++) r.ram_sum = r.ram_sum * 31u + (*bus_at(i));
    for (uint32_t i = 0; i < 0x20000; i++) r.ram_sum = r.ram_sum * 31u + (*bus_at(0x7E0000 + i));
    return r;
}
static int s18_same(const S18Run *a, const S18Run *b) {
    return a->rc == b->rc && a->site == b->site && a->master == b->master &&
           a->resume == b->resume && a->a == b->a &&
           a->x == b->x && a->y == b->y && a->s == b->s && a->p == b->p &&
           a->open_bus == b->open_bus && a->syncs == b->syncs &&
           a->ram_sum == b->ram_sum;
}
static void s18_print(const char *what, const S18Run *r) {
    printf("    %s: rc=%d site=%d master=%llu resume=$%06X A=%04X "
           "S=%04X P=%02X flushes=%u interpreted=%u\n", what, r->rc, r->site,
           (unsigned long long)r->master,
           (unsigned)r->resume, r->a, r->s, r->p, r->syncs, r->interpreted);
}

/* S19: one whole-program run of `code` at $00:8A00 to a master deadline, the
 * interpreted opcodes counted through the per-opcode hook. The count is where
 * the quiescent detector fired (or the deadline stopped the run): it pins the
 * detector's match and repeat semantics, step for step. */
static unsigned g_s19_steps;
static void s19_count(uint32_t pc24, int m, int x) {(void)pc24;(void)m;(void)x;++g_s19_steps;}
typedef struct { int rc, site; unsigned steps; uint32_t resume; uint16_t a; } S19Run;
static S19Run s19_run(const uint8_t *code, int len, int x16) {
    S19Run r; memset(&r, 0, sizeof r);
    bus_clear(); init_cpu();
    cpu_set_emulation(0); cpu_set_x_flag(x16 ? 0 : 1);
    load(0x8A00, code, len);
    interp_bridge_reset_dynamic_cache();
    g_master_cycles = 1000;
    interp_bridge_set_master_deadline(1000 + 400000);
    const uint64_t ev0 = interp_bridge_resume_total();
    g_s19_steps = 0;
    g_interp_bridge_pc_hook = s19_count;
    r.rc = interp_bridge_run_until_quiescent(&g_cpu, 0x008A00);
    g_interp_bridge_pc_hook = NULL;
    interp_bridge_set_master_deadline(0);
    r.steps = g_s19_steps;
    r.resume = interp_bridge_lle_resume_pc();
    r.a = cpu_A();
    r.site = -1;
    { InterpResumeEvent e;
      const uint64_t n = interp_bridge_resume_total();
      if (n > ev0 && interp_bridge_resume_get(n - 1, &e)) r.site = e.site; }
    return r;
}

int main(void) {
    RAM = malloc(MEMSZ);
    g_test_cart.type = CART_LOROM;
    g_test_snes.cart = &g_test_cart;

    printf("S0 APU timeline policy remains cartridge-scoped\n");
    CHECK(!interp_bridge_use_absolute_apu_timeline(false, false, false),
          "inactive non-SA1 timeline must use legacy catch-up");
    CHECK(!interp_bridge_use_absolute_apu_timeline(true, false, false),
          "active non-SA1 timeline must use legacy catch-up");
    CHECK(!interp_bridge_use_absolute_apu_timeline(false, true, false),
          "inactive SA1 timeline must use legacy catch-up");
    CHECK(interp_bridge_use_absolute_apu_timeline(true, true, false),
          "active SA1 timeline must suppress duplicate catch-up");
    CHECK(interp_bridge_use_absolute_apu_timeline(true, false, true),
          "mapped extended frames must suppress duplicate catch-up");
    CHECK(!interp_bridge_use_absolute_apu_timeline(false, false, true),
          "mapped time before the frame loop must retain bootstrap catch-up");

    /* No APU port touches: long interpreted work must periodically sync the
     * absolute clock, while unmapped boot still uses relative catch-up. */
    { Apu apu = {0};
      g_test_snes.apu = &apu;
      g_frame_timeline = true;
      for (unsigned mode = 0; mode < 3; ++mode) {
        bus_clear(); init_cpu();
        /* (255 x 255 laps: some 2.5 million clocks, several of the 400,000
         * between catch-ups once the SPC has guest time) */
        uint8_t c[] = {0xA0,0xFF,0xA2,0xFF,0xCA,0xD0,0xFD,0x88,0xD0,0xF8,0x60};
        load(0x8000, c, sizeof c);
        cpu_push_jsr_return_frame(&g_cpu);
        g_extended_frames = mode != 0;
        apu.portTimeValid = mode == 2;
        g_absolute_syncs = g_relative_syncs = 0;
        CHECK(interp_bridge_run(&g_cpu, 0x008000) == 1, "timed loop returns");
        if (mode == 2)
          CHECK(g_absolute_syncs > 1 && g_relative_syncs == 0,
                "mapped work syncs repeatedly without double-driving SPC");
        else
          CHECK(g_relative_syncs > 1 && g_absolute_syncs >= g_relative_syncs,
                "legacy and unmapped boot retain relative progress");
      }
      g_test_snes.apu = NULL;
      g_frame_timeline = g_extended_frames = false;
    }

    /* S2: LDA #$09 ; RTS  (no call) */
    { bus_clear(); init_cpu();
      uint8_t c[] = {0xA9,0x09, 0x60};
      load(0x8000, c, sizeof c);
      cpu_push_jsr_return_frame(&g_cpu);
      g_push_count = 0; g_push_depth = 0; g_pop_underflow = 0;
      g_interp_push_count = 0;
      const char *func_before = g_last_recomp_func;
      int rc = interp_bridge_run(&g_cpu, 0x008000);
      printf("S2 pure interp routine\n");
      CHECK(rc == 1, "rc=%d exp 1", rc);
      CHECK((cpu_A() & 0xFF) == 0x09, "A.lo=%02X exp 09", cpu_A() & 0xFF);
      CHECK(cpu_S() == 0x01FF, "S=%04X exp 01FF", cpu_S());
      /* Attribution scope: the run pushed its interp@$ entry name, popped it
       * on exit, and restored g_last_recomp_func. */
      CHECK(g_push_count >= 1, "push_count=%d exp >=1 (interp scope pushed)",
            g_push_count);
      CHECK(g_interp_push_count == g_push_count,
            "interpreter attribution must use observer scopes");
      CHECK(g_push_count >= 1 && g_push_log[0] &&
            strcmp(g_push_log[0], "interp@$008000") == 0,
            "pushed name '%s' exp 'interp@$008000'",
            g_push_count >= 1 && g_push_log[0] ? g_push_log[0] : "(null)");
      CHECK(g_push_depth == 0, "push_depth=%d exp 0 (balanced)", g_push_depth);
      CHECK(!g_pop_underflow, "pop underflow");
      CHECK(g_last_recomp_func == func_before,
            "g_last_recomp_func not restored after run"); }

    /* S3: JSR $8200 ; RTS  /  $8200: LDA #$33 ; RTS */
    { bus_clear(); init_cpu();
      uint8_t caller[] = {0x20,0x00,0x82, 0x60};
      uint8_t callee[] = {0xA9,0x33, 0x60};
      load(0x8000, caller, sizeof caller);
      load(0x8200, callee, sizeof callee);
      cpu_push_jsr_return_frame(&g_cpu);
      int rc = interp_bridge_run(&g_cpu, 0x008000);
      printf("S3 call and return\n");
      CHECK(rc == 1, "rc=%d exp 1", rc);
      CHECK((cpu_A() & 0xFF) == 0x33, "A.lo=%02X exp 33", cpu_A() & 0xFF);
      CHECK(cpu_S() == 0x01FF, "S=%04X exp 01FF (balanced through nested RTS)", cpu_S()); }

    /* S7: an interrupt-owned stable-value poll must cooperatively yield at
     * CMP while the sampled WRAM byte is unchanged, then resume and return
     * normally after the next frame changes it. This is the canonical shape
     * used by Super Metroid's message-box setup during ship entry.
     *
     * The poll sits under a real caller loop. Cooperative-loop mode disables
     * the return-past-entry exit, so a poll returning into a host-pushed frame
     * would run whatever bytes follow it; the caller's store proves the poll
     * exited, and its next call yields again on the new sample. */
    { bus_clear(); init_cpu();
      uint8_t c[] = {
          0xAD,0x10,0x00,                    /* LDA $0010 */
          0xCD,0x10,0x00,                    /* CMP $0010 */
          0xF0,0xFB,                         /* BEQ CMP */
          0x60                               /* RTS */
      };
      uint8_t caller[] = {
          0x20,0x00,0x80,                    /* $8010: JSR $8000 */
          0x8D,0x20,0x00,                    /*        STA $0020 */
          0x80,0xF8                          /*        BRA $8010 */
      };
      load(0x8000, c, sizeof c); load(0x8010, caller, sizeof caller);
      (*bus_at(0x10)) = 0x34;
      int rc1 = interp_bridge_run_loop(&g_cpu, 0x008010, 0x008003, 0x0030, 0xFF);
      printf("S7 interrupt-owned stable-value poll yields and resumes\n");
      CHECK(rc1 == 1, "first rc=%d exp 1 (clean cooperative yield)", rc1);
      CHECK((cpu_A() & 0xFF) == 0x34, "A.lo=%02X exp 34 (sample retained)", cpu_A() & 0xFF);
      CHECK(cpu_S() == 0x01FD, "yield S=%04X exp 01FD (caller frame retained)", cpu_S());
      CHECK(interp_bridge_lle_resume_pc() == 0x008003,
            "resume=$%06X exp $008003 (CMP)",
            (unsigned)interp_bridge_lle_resume_pc());
      (*bus_at(0x10)) = 0x35;                      /* models the next frame's NMI */
      int rc2 = interp_bridge_run_loop(&g_cpu, interp_bridge_lle_resume_pc(),
                                       0x008003, 0x0030, 0xFF);
      CHECK(rc2 == 1, "second rc=%d exp 1 (yields on the next sample)", rc2);
      CHECK((*bus_at(0x20)) == 0x34, "caller saw $%02X exp 34 (poll exited with its sample)", (*bus_at(0x20)));
      CHECK((cpu_A() & 0xFF) == 0x35, "A.lo=%02X exp 35 (new sample)", cpu_A() & 0xFF);
      CHECK(cpu_S() == 0x01FD, "S=%04X exp 01FD (one frame, balanced)", cpu_S());
      CHECK(interp_bridge_lle_resume_pc() == 0x008003,
            "resume=$%06X exp $008003", (unsigned)interp_bridge_lle_resume_pc()); }

    /* S10: a synchronous message box waits for fresh automatic-joypad data
     * by polling $4218/$4219. With no input it must yield to the host and
     * resume at the start of the hardware poll; once a button appears, it
     * exits through the original RTS with the caller frame balanced. */
    { bus_clear(); init_cpu();
      uint8_t c[] = {
          0xAD,0x12,0x42,                    /* LDA $4212 */
          0x89,0x01,                         /* BIT #$01 */
          0xD0,0xF9,                         /* BNE start */
          0xAD,0x18,0x42,                    /* LDA $4218 */
          0xD0,0x05,                         /* BNE done */
          0xAD,0x19,0x42,                    /* LDA $4219 */
          0xF0,0xEF,                         /* BEQ start */
          0x60                               /* done: RTS */
      };
      uint8_t scheduler_wait[] = {
          0xAD,0x20,0x00, 0xD0,0xFB          /* LDA $20; BNE self */
      };
      load(0x8000, c, sizeof c);
      load(0x8100, scheduler_wait, sizeof scheduler_wait);
      (*bus_at(0x4212)) = 0; (*bus_at(0x4218)) = 0; (*bus_at(0x4219)) = 0;
      /* Real JSR frame returning to the scheduler wait at $8100. */
      cpu_write8(&g_cpu, 0, cpu_S(), 0x80); cpu_set_S(cpu_S() - 1);
      cpu_write8(&g_cpu, 0, cpu_S(), 0xFF); cpu_set_S(cpu_S() - 1);
      int rc1 = interp_bridge_run_loop(&g_cpu, 0x008000,
                                       0x008100, 0x0020, 0);
      printf("S10 automatic-joypad wait yields and resumes\n");
      CHECK(rc1 == 1, "first rc=%d exp 1 (input wait yielded)", rc1);
      CHECK(cpu_S() == 0x01FD, "yield S=%04X exp 01FD (caller retained)", cpu_S());
      CHECK(interp_bridge_lle_resume_pc() == 0x008000,
            "resume=$%06X exp $008000 (re-read joypad)",
            (unsigned)interp_bridge_lle_resume_pc());
      (*bus_at(0x4218)) = 0x80;                    /* host supplies a button */
      int rc2 = interp_bridge_run_loop(&g_cpu, interp_bridge_lle_resume_pc(),
                                       0x008100, 0x0020, 0);
      CHECK(rc2 == 1, "second rc=%d exp 1 (input observed)", rc2);
      CHECK(cpu_S() == 0x01FF, "return S=%04X exp 01FF (balanced)", cpu_S()); }

    /* S14: redirecting an ordinary instruction or a call directly to RTS
     * must decode RTS anew and consume exactly the inherited return frame. */
    for (unsigned i = 0; i < 2; ++i) {
      bus_clear(); init_cpu();
      uint8_t c[] = {i ? 0x20 : 0xA9, 0x00, 0x81, 0x60};
      load(0x8600, c, sizeof c); (*bus_at(0x8500)) = 0x60;
      cpu_push_jsr_return_frame(&g_cpu);
      interp_bridge_set_pre_opcode_hook(0x008600, redirect_to_return);
      int rc = interp_bridge_run(&g_cpu, 0x008600);
      interp_bridge_set_pre_opcode_hook(0, NULL);
      printf("S14 hook redirects %s to terminal RTS\n", i ? "JSR" : "LDA");
      CHECK(rc == 1 && cpu_S() == 0x01FF, "rc=%d S=%04X", rc, cpu_S());
    }
    /* S15: composition is ordered/idempotent; redirection stops old-PC hooks
     * and classifies the destination opcode, including its return boundary. */
    { bus_clear();init_cpu();
      interp_bridge_set_pre_opcode_hook(0,NULL);
      (*bus_at(0x8000))=0xea;                    /* old PC is NOP */
      uint8_t c[]={0x20,0x00,0x81,0xa9,0x55,0x60}; /* destination JSR; LDA #55; RTS */
      load(0x8010,c,sizeof(c)); (*bus_at(0x8100))=0x60;
      CHECK(interp_bridge_add_pre_opcode_hook(0x008000,observe_a),"first observer registered");
      CHECK(interp_bridge_add_pre_opcode_hook(0x808000,observe_a),"same observer/mirrored PC idempotent");
      CHECK(interp_bridge_add_pre_opcode_hook(0x008000,redirect_b),"second observer composed");
      CHECK(interp_bridge_add_pre_opcode_hook(0x008000,forbidden_c),"third observer registered");
      CHECK(interp_bridge_add_pre_opcode_hook(0x008010,observe_dest),"destination observer registered");
      cpu_push_jsr_return_frame(&g_cpu);
      int rc=interp_bridge_run(&g_cpu,0x008000);
      CHECK(rc==1 && cpu_S()==0x01ff,"redirected routine returns balanced");
      CHECK(hook_order==12 && hook_a==1 && hook_b==1 && hook_c==0,"ordered composition and terminal redirect");
      CHECK(hook_dest==1,"destination hooks run");
      CHECK((cpu_A()&0xff)==0x55 && cpu_X()==0x23,"hook changes survive execution");
      init_cpu();(*bus_at(0x8010))=0x60;          /* NOP -> RTS must recognize immediate return */
      cpu_push_jsr_return_frame(&g_cpu);
      rc=interp_bridge_run(&g_cpu,0x008000);
      CHECK(rc==1 && cpu_S()==0x01ff,"redirected RTS is classified as return");
      interp_bridge_set_pre_opcode_hook(0,NULL);
    }
    /* S15b: combined game mods exceed 192 observers. Execute every site,
     * including the late registrations that MMX Boss Rush used to lose. */
    { bus_clear();init_cpu();hook_dest=0;
      interp_bridge_set_pre_opcode_hook(0,NULL);
      for(unsigned i=0;i<208;++i) {
        (*bus_at(0x8000+i))=0xea;
        CHECK(interp_bridge_add_pre_opcode_hook(0x008000+i,observe_dest),
              "combined-mod observer %u registered",i);
      }
      (*bus_at(0x8000+208))=0x60;
      cpu_push_jsr_return_frame(&g_cpu);
      int rc=interp_bridge_run(&g_cpu,0x008000);
      CHECK(rc==1 && cpu_S()==0x01ff,"combined-mod routine returns balanced");
      CHECK(hook_dest==208,"every observer executes, including the late sites");
      interp_bridge_set_pre_opcode_hook(0,NULL);
    }
    /* S16: the always-on observability rings. One run of
     *   $8400 LDX #$05 / loop: DEX / BNE loop / STA $0420 /
     *         JSR $8200 / JSR $8100 / RTS
     *   $8200 LDA #$33 / RTS       $8100 RTS
     * must leave exactly six control-transfer records -- the four taken
     * BNEs fold into ONE record, which is what keeps a spin's path in
     * readable -- and attribute the store to its exact instruction. */
    { bus_clear(); init_cpu();
      uint8_t c[] = {0xA2,0x05, 0xCA, 0xD0,0xFD, 0x8D,0x20,0x04,
                     0x20,0x00,0x82, 0x20,0x00,0x81, 0x60};
      uint8_t callee[] = {0xA9,0x33, 0x60};
      load(0x8400, c, sizeof c);
      load(0x8200, callee, sizeof callee); (*bus_at(0x8100)) = 0x60;
      cpu_push_jsr_return_frame(&g_cpu);
      g_write_site_pc24 = 0xFFFFFFFFu;
      const uint64_t e0 = interp_bridge_edge_total();
      int rc = interp_bridge_run(&g_cpu, 0x008400);
      printf("S16 edge ring folds a loop; write site and resume writes recorded\n");
      CHECK(rc == 1 && cpu_S() == 0x01FF, "rc=%d S=%04X exp balanced return", rc, cpu_S());
      const uint64_t e1 = interp_bridge_edge_total();
      CHECK(e1 - e0 == 6, "edges recorded=%llu exp 6",
            (unsigned long long)(e1 - e0));
      static const struct { uint32_t from, to; int kind; uint32_t count; } want[6] = {
          {0x000000, 0x008400, INTERP_EDGE_ENTRY,    1},
          {0x008403, 0x008402, INTERP_EDGE_BRANCH,   4},
          {0x008408, 0x008200, INTERP_EDGE_CALL,     1},
          {0x008202, 0x00840B, INTERP_EDGE_RETURN,   1},
          {0x00840B, 0x008100, INTERP_EDGE_CALL,     1},
          {0x008100, 0x00840E, INTERP_EDGE_RETURN,   1},
      };
      for (int i = 0; i < 6 && e1 - e0 == 6; i++) {
        InterpEdge e;
        CHECK(interp_bridge_edge_get(e0 + (uint64_t)i, &e), "edge %d readable", i);
        CHECK(e.from_pc24 == want[i].from && e.to_pc24 == want[i].to &&
              e.kind == want[i].kind && e.count == want[i].count,
              "edge %d = $%06X->$%06X %s x%u, exp $%06X->$%06X %s x%u", i,
              (unsigned)e.from_pc24, (unsigned)e.to_pc24,
              interp_bridge_edge_kind_name(e.kind), (unsigned)e.count,
              (unsigned)want[i].from, (unsigned)want[i].to,
              interp_bridge_edge_kind_name(want[i].kind),
              (unsigned)want[i].count);
      }
      InterpEdge gone;
      CHECK(!interp_bridge_edge_get(e1, &gone), "a not-yet-written record is refused");
      CHECK(g_write_site_pc24 == 0x008405,
            "store attributed to $%06X exp $008405", (unsigned)g_write_site_pc24);
      CHECK(g_interp_wlog_pc24 == 0,
            "interp PC $%06X still published after the bridge returned",
            (unsigned)g_interp_wlog_pc24);

      const uint64_t r0 = interp_bridge_resume_total();
      const uint32_t before = interp_bridge_lle_resume_pc();
      interp_bridge_set_lle_resume_pc(0x00ABCD);
      InterpResumeEvent re;
      memset(&re, 0, sizeof re);
      CHECK(interp_bridge_resume_total() == r0 + 1 &&
            interp_bridge_resume_get(r0, &re) &&
            re.site == INTERP_RESUME_SITE_EXTERNAL &&
            re.kind == INTERP_RESUME_KIND_SET &&
            re.old_pc24 == (before & 0xFFFFFFu) && re.new_pc24 == 0x00ABCD,
            "external resume write recorded old->new with its site");
      CHECK(!strcmp(interp_bridge_resume_site_name(re.site), "external"),
            "site name '%s'", interp_bridge_resume_site_name(re.site));
      interp_bridge_set_lle_resume_pc(before);
    }
    /* S17: the stable-poll detector is defined by state, not by opcodes.
     * A loop that returns to its head with identical registers, having
     * written nothing and read only WRAM/ROM, can only be released by an
     * interrupt or DMA: it must yield (or, nested, hand outward) at that head
     * whatever its instructions are. A loop that makes progress, writes, or
     * reads a device must keep running. */
    /* (b) scheduler frame, long-indexed WRAM read: LDX; LDA long,X; BMI */
    { bus_clear(); init_cpu();
      const uint8_t c[] = {0xA2,0x02, 0xBF,0x0E,0x00,0x7E, 0x30,0xFA, 0x60};
      (*bus_at(0x7E0010)) = 0x80;
      int rc = run_poll_task(c, sizeof c);
      printf("S17b long-indexed WRAM wait yields at its head\n");
      CHECK(rc == 1 && interp_bridge_lle_resume_pc() == 0x008002,
            "rc=%d resume=$%06X exp $008002", rc,
            (unsigned)interp_bridge_lle_resume_pc());
      (*bus_at(0x7E0010)) = 0x00;
      rc = interp_bridge_run_loop(&g_cpu, interp_bridge_lle_resume_pc(),
                                  0x008100, 0x0020, 0);
      CHECK(rc == 1 && interp_bridge_lle_resume_pc() == 0x008100,
            "released loop must RTS to the scheduler wait: resume=$%06X",
            (unsigned)interp_bridge_lle_resume_pc()); }
    /* (c) negatives: each loop is released by the "device" on visit 10 and
     * must still be running then -- never parked early. */
    { static const struct { const char *what; uint8_t code[12]; int len;
                            uint32_t head, addr; uint8_t value; } neg[3] = {
        {"MMIO read ($4212)", {0xAD,0x12,0x42, 0x10,0xFB, 0x60}, 6,
         0x008000, 0x004212, 0x80},
        {"loop that writes", {0xAD,0x10,0x00, 0x8D,0x11,0x00, 0x10,0xF8, 0x60}, 9,
         0x008000, 0x000010, 0x80},
        {"loop that counts", {0xE8, 0xAD,0x10,0x00, 0x10,0xFA, 0x60}, 7,
         0x008000, 0x000010, 0x80},
      };
      for (int k = 0; k < 3; k++) {
        bus_clear(); init_cpu();
        g_poll_visits = 0;
        g_poll_answer_addr = neg[k].addr;
        g_poll_answer_value = neg[k].value;
        interp_bridge_set_pre_opcode_hook(neg[k].head, poll_device);
        int rc = run_poll_task(neg[k].code, neg[k].len);
        interp_bridge_set_pre_opcode_hook(0, NULL);
        printf("S17c %s is not a stable poll\n", neg[k].what);
        CHECK(rc == 1 && g_poll_visits == 10 &&
              interp_bridge_lle_resume_pc() == 0x008100,
              "rc=%d visits=%u resume=$%06X exp 10 visits then scheduler wait",
              rc, g_poll_visits, (unsigned)interp_bridge_lle_resume_pc());
      }
    }
    /* S18: a vblank wait on a direct-page flag its NMI handler clears, run
     * whole-program to a master deadline. Interpreted, every read below $2000
     * is live, so it spins to the deadline. Declared idle, the bridge replays
     * the wait's cycle instead -- and must stop at the same clock, cycle
     * count, PC and registers, with the same APU flushes, as spinning. */
    printf("[S18] declared idle poll: replayed to the deadline, same as spinning\n");
    { static const uint8_t wait[] = {0xA9,0xFF, 0x85,0x01,   /* LDA #$FF / STA $01 */
                                     0xA5,0x01, 0xD0,0xFC};  /* LDA $01 / BNE -4   */
      const S18Run spin = s18_run(wait, sizeof wait, 0, 1);
      const S18Run replay = s18_run(wait, sizeof wait, 0x008904, 1);
      CHECK(spin.rc == 1 && spin.site == INTERP_RESUME_SITE_DEADLINE &&
            spin.master >= 51000 && (spin.a & 0xFF) == 0xFF &&
            (spin.resume == 0x008904 || spin.resume == 0x008906),
            "spinning did not reach the deadline in the loop");
      if (!s18_same(&spin, &replay)) { s18_print("spin", &spin); s18_print("replay", &replay); }
      CHECK(s18_same(&spin, &replay), "replay differs from spinning");
      CHECK(spin.interpreted > 1000 && replay.interpreted * 10 < spin.interpreted,
            "interpreted=%u/%u exp >1000 spinning, a tenth of that declared",
            spin.interpreted, replay.interpreted);

      /* The FastROM mirror of the same PC is the same declaration. */
      const S18Run mirror = s18_run(wait, sizeof wait, 0x808904, 1);
      CHECK(s18_same(&spin, &mirror) && mirror.interpreted == replay.interpreted,
            "declaration through the $80 mirror is not the same");

      /* Lifetime: a declaration lasts across runs until cleared. */
      const S18Run again = s18_run(wait, sizeof wait, S18_KEEP, 1);
      CHECK(s18_same(&spin, &again) && again.interpreted == replay.interpreted,
            "declaration did not outlast its first run");
      interp_bridge_clear_idle_polls();
      const S18Run cleared = s18_run(wait, sizeof wait, S18_KEEP, 1);
      CHECK(s18_same(&spin, &cleared) && cleared.interpreted == spin.interpreted,
            "a cleared declaration still replays");
      int added = 1;
      for (uint32_t i = 0; i < 8; i++)
          added &= interp_bridge_set_idle_poll(0x009000 + i) ? 1 : 0;
      CHECK(added && interp_bridge_set_idle_poll(0x009000) &&
            !interp_bridge_set_idle_poll(0x009100),
            "8 slots, a repeat is accepted, the ninth PC is refused");
      interp_bridge_clear_idle_polls();
      CHECK(interp_bridge_set_idle_poll(0x009100), "clear frees the table");
      interp_bridge_clear_idle_polls();

      /* The step cap comes before the deadline: replay stops where spinning
       * would bail, with the same state, and leaves through the same exit. */
      printf("[S18] step cap before the deadline: replay stops at the cap\n");
      g_s18_span = 200000000;
      { const S18Run s = s18_run(wait, sizeof wait, 0, 1);
        const S18Run d = s18_run(wait, sizeof wait, 0x008904, 1);
        if (!s18_same(&s, &d)) { s18_print("spin", &s); s18_print("replay", &d); }
        CHECK(s18_same(&s, &d) && s.site == INTERP_RESUME_SITE_STEP_CAP &&
              s.master < 1000 + g_s18_span && d.interpreted * 10 < s.interpreted,
              "step cap: site=%d/%d interpreted=%u/%u", s.site, d.site,
              s.interpreted, d.interpreted); }
      g_s18_span = 50000;

      /* Negative cases: each must run exactly as if nothing were declared,
       * interpreted step for step. */
      printf("[S18] negative: an IRQ that could fire mid-wait prevents replay\n");
      g_test_snes.vIrqEnabled = true;
      { const S18Run s = s18_run(wait, sizeof wait, 0, 0);
        const S18Run d = s18_run(wait, sizeof wait, 0x008904, 0);
        CHECK(s18_same(&s, &d) && d.interpreted == s.interpreted,
              "V-IRQ armed, I clear: interpreted=%u/%u exp equal",
              s.interpreted, d.interpreted); }
      g_test_snes.vIrqEnabled = false;
      g_test_snes.hIrqEnabled = true;
      { const S18Run s = s18_run(wait, sizeof wait, 0, 0);
        const S18Run d = s18_run(wait, sizeof wait, 0x008904, 0);
        CHECK(s18_same(&s, &d) && d.interpreted == s.interpreted,
              "H-IRQ armed, I clear: interpreted=%u/%u exp equal",
              s.interpreted, d.interpreted);
        /* With I set the armed timer cannot interrupt: replay is allowed. */
        const S18Run si = s18_run(wait, sizeof wait, 0, 1);
        const S18Run di = s18_run(wait, sizeof wait, 0x008904, 1);
        CHECK(s18_same(&si, &di) && di.interpreted * 10 < si.interpreted,
              "H-IRQ armed, I set: exp the same result, replayed"); }
      g_test_snes.hIrqEnabled = false;

      /* I may differ inside a cycle even when its endpoint state repeats.
       * The armed timer asserts after replay would have begun. */
      printf("[S18] IRQ mask changes inside the idle cycle\n");
      { static const uint8_t mask_cycle[] = {
            0xA9,0xFF, 0x85,0x01,          /* LDA #$FF / STA $01 */
            0x78, 0xA5,0x01, 0x58, 0xEA,  /* SEI / poll / CLI / NOP */
            0xD0,0xF9};                   /* BNE $8904 */
        g_test_snes.hIrqEnabled = true;
        g_test_irq_master = 10000;
        g_test_snes.inIrq = false;
        const S18Run s = s18_run(mask_cycle, sizeof mask_cycle, 0, 1);
        g_test_snes.inIrq = false;
        const S18Run d = s18_run(mask_cycle, sizeof mask_cycle, 0x008905, 1);
        if (!s18_same(&s, &d)) { s18_print("spin", &s); s18_print("declared", &d); }
        CHECK(s18_same(&s, &d) && s.site == INTERP_RESUME_SITE_IRQ_PENDING &&
              s.interpreted == d.interpreted && s.master < 51000,
              "changing I skipped IRQ: site=%d/%d master=%llu/%llu", s.site,
              d.site, (unsigned long long)s.master, (unsigned long long)d.master);
        g_test_irq_master = 0;
        g_test_snes.inIrq = false;
        g_test_snes.hIrqEnabled = false; }

      printf("[S18] negative: a pending IRQ ends the run before any replay\n");
      g_test_snes.inIrq = true;
      { const S18Run s = s18_run(wait, sizeof wait, 0, 0);
        const S18Run d = s18_run(wait, sizeof wait, 0x008904, 0);
        CHECK(s18_same(&s, &d) && s.site == INTERP_RESUME_SITE_IRQ_PENDING &&
              s.interpreted == 1 && d.interpreted == 1,
              "pending IRQ: site=%d/%d interpreted=%u/%u", s.site, d.site,
              s.interpreted, d.interpreted); }
      g_test_snes.inIrq = false;

      printf("[S18] negative: a declared poll that reads a device is not exempt\n");
      { static const uint8_t port[] = {0xAD,0x40,0x21,         /* LDA $2140 */
                                       0xD0,0xFB};             /* BNE -5    */
        const S18Run s = s18_run(port, sizeof port, 0, 1);
        const S18Run d = s18_run(port, sizeof port, 0x008900, 1);
        if (!s18_same(&s, &d)) { s18_print("spin", &s); s18_print("declared", &d); }
        CHECK(s18_same(&s, &d) && d.interpreted == s.interpreted &&
              s.interpreted > 1000,
              "APU-port poll: interpreted=%u/%u exp equal", s.interpreted,
              d.interpreted); }

      printf("[S18] negative: a device read elsewhere in the cycle prevents replay\n");
      { static const uint8_t mixed[] = {0xA9,0xFF, 0x85,0x01,   /* LDA #$FF / STA $01 */
                                        0xA5,0x01,              /* LDA $01            */
                                        0x0D,0x11,0x42,         /* ORA $4211 (TIMEUP) */
                                        0xD0,0xF9};             /* BNE -7             */
        const S18Run s = s18_run(mixed, sizeof mixed, 0, 1);
        const S18Run d = s18_run(mixed, sizeof mixed, 0x008904, 1);
        CHECK(s18_same(&s, &d) && d.interpreted == s.interpreted,
              "$4211 in the cycle: interpreted=%u/%u exp equal",
              s.interpreted, d.interpreted); }

      printf("[S18] negative: HDMA into the WRAM port prevents replay\n");
      { static Dma s_dma;
        memset(&s_dma, 0, sizeof s_dma);
        s_dma.channel[3].hdmaActive = true;
        s_dma.channel[3].bAdr = 0x80;           /* $2180 WMDATA */
        g_test_snes.dma = &s_dma;
        const S18Run s = s18_run(wait, sizeof wait, 0, 1);
        const S18Run d = s18_run(wait, sizeof wait, 0x008904, 1);
        CHECK(s18_same(&s, &d) && d.interpreted == s.interpreted,
              "HDMA to $2180: interpreted=%u/%u exp equal", s.interpreted,
              d.interpreted);
        s_dma.channel[3].bAdr = 0x18;           /* $2118 VMDATAL: harmless */
        const S18Run v = s18_run(wait, sizeof wait, 0x008904, 1);
        CHECK(s18_same(&s, &v) && v.interpreted * 10 < s.interpreted,
              "HDMA to VRAM: exp replayed");
        g_test_snes.dma = NULL; }
      interp_bridge_clear_idle_polls();
    }
    /* S19: the quiescent detector's candidates. A loop whose state at a PC
     * alternates (EOR #$01 / BRA) recurs only every second visit, so the most
     * recent visit to that PC never matches; the detector must still find the
     * older entry. Each case pins the step at which it fires on the full
     * 64-entry scan, so any faster lookup has to reproduce it exactly. */
    printf("[S19] quiescent detector: candidates beyond the last same-PC visit\n");
    { static const uint8_t alt[] = {0x49,0x01, 0x80,0xFC};      /* EOR #$01 / BRA -4 */
      uint8_t alt_long[2 + 29 + 2];                             /* EOR, 29 NOPs, BRA */
      alt_long[0] = 0x49; alt_long[1] = 0x01;
      memset(alt_long + 2, 0xEA, 29);
      alt_long[31] = 0x80; alt_long[32] = (uint8_t)(0x100 - 33);
      static const uint8_t cyc4[] = {0x1A, 0x29,0x03, 0x80,0xFB};  /* INC A / AND #3 / BRA */
      static const uint8_t wait[] = {0xAF,0x00,0x20,0x7E, 0xF0,0xFA}; /* LDA $7E2000 / BEQ */
      static const uint8_t count[] = {0xE8, 0x80,0xFD};         /* INX / BRA (16-bit X) */
      struct { const char *what; const uint8_t *code; int len, x16, quiescent;
               unsigned expect; } cases[] = {
        {"EOR #$01 / BRA alternates A", alt, (int)sizeof alt, 0, 1, 68u},
        {"alternating over 31 PCs", alt_long, (int)sizeof alt_long, 0, 1, 125u},
        {"A cycles through four values", cyc4, (int)sizeof cyc4, 0, 1, 73u},
        {"stable WRAM wait", wait, (int)sizeof wait, 0, 1, 66u},
        {"counting loop is never stable", count, (int)sizeof count, 1, 0, 22223u},
      };
      for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        const S19Run r = s19_run(cases[k].code, cases[k].len, cases[k].x16);
        printf("    %s: rc=%d site=%d steps=%u resume=$%06X\n", cases[k].what,
               r.rc, r.site, r.steps, (unsigned)r.resume);
        CHECK(r.site == (cases[k].quiescent ? INTERP_RESUME_SITE_QUIESCENT
                                            : INTERP_RESUME_SITE_DEADLINE),
              "%s: site=%d", cases[k].what, r.site);
        CHECK(r.steps == cases[k].expect, "%s: fired after %u steps, exp %u",
              cases[k].what, r.steps, cases[k].expect);
      }
    }
    /* S20: refresh tax owed at a run's first instruction (clocks charged
     * since the last settlement). The first interpreted step must settle them
     * before it samples the deadline and IRQs; otherwise that step runs 40
     * master clocks per owed line early. */
    printf("[S20] refresh tax owed at a run's first instruction\n");
    { static const uint8_t code[] = {0x1A, 0x1A, 0x80,0xFC};   /* INC A / INC A / BRA -4 */
      struct { const char *what; uint64_t owed; uint16_t a; uint32_t resume; } cases[] = {
        {"nothing owed: the first opcode runs, then the deadline", 0, 1, 0x008B01u},
        {"one line owed: settled before the first opcode runs",   40, 0, 0x008B00u},
      };
      for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        bus_clear(); init_cpu();
        cpu_set_emulation(0);
        load(0x8B00, code, sizeof code);
        interp_bridge_reset_dynamic_cache();
        g_master_cycles = 1000;
        interp_bridge_set_master_deadline(1001);
        g_refresh_owed = cases[k].owed;
        const uint64_t ev0 = interp_bridge_resume_total();
        const int rc = interp_bridge_run_until_quiescent(&g_cpu, 0x008B00);
        interp_bridge_set_master_deadline(0);
        g_refresh_owed = 0;
        int site = -1;
        { InterpResumeEvent e;
          const uint64_t n = interp_bridge_resume_total();
          if (n > ev0 && interp_bridge_resume_get(n - 1, &e)) site = e.site; }
        const uint32_t resume = interp_bridge_lle_resume_pc();
        printf("    %s: rc=%d site=%d master=%llu A=%04X resume=$%06X\n",
               cases[k].what, rc, site, (unsigned long long)g_master_cycles,
               cpu_A(), (unsigned)resume);
        CHECK(site == INTERP_RESUME_SITE_DEADLINE, "%s: site=%d", cases[k].what, site);
        CHECK(cpu_A() == cases[k].a, "%s: A=%04X exp %04X", cases[k].what, cpu_A(), cases[k].a);
        CHECK(resume == cases[k].resume, "%s: resume=$%06X exp $%06X",
              cases[k].what, (unsigned)resume, (unsigned)cases[k].resume);
        CHECK(g_master_cycles >= 1000 + cases[k].owed, "%s: tax not settled", cases[k].what);
      }
    }
    printf("\n==== interp_bridge Phase-1: %d/%d checks passed ====\n", g_check - g_fail, g_check);
    if (g_fail) { printf("RESULT: FAIL (%d)\n", g_fail); return 1; }
    printf("RESULT: PASS\n");
    return 0;
}
