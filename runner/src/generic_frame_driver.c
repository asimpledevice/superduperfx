#include "snes/apu.h"
#include "snes/spc.h"
#include "generic_frame_driver.h"

#include <stdio.h>
#include <string.h>

#include "common_rtl.h"          /* SimpleHdma_*, g_snesrecomp_last_hdmaen */
#include "cpu_state.h"
#include "snes/dma.h"
#include "snes/interp_bridge.h"
#include "snes/ppu.h"
#include "snes/snes.h"

/* One NTSC frame: 262 scanlines x 1364 master clocks. Bounds a productive
 * MMIO loop so it cannot run across several vblanks atomically. */
#define GFD_MASTER_CYCLES_PER_FRAME 357368ull

/* How many times a frame may re-enter the guest after it parks on a poll.
 * Each slice ends at a deterministic read-only cycle or at an IRQ; the bound
 * only stops a pathological loop from spinning the host. */
#define GFD_MAX_SLICES_PER_FRAME 64

/* 0 until the first frame has booted from the reset vector. */
static uint32_t s_resume_pc;
static SnesGenericBootPolicy s_boot;
static RtlGameInfo s_game_info;
static char s_title[64] = "variant";
#if SNESRECOMP_HLE_DRAFT
uint32_t g_hle_draft_stats[4];   /* frames; extra frames of clock; frames that never parked; frames that ran past */
#endif

void snes_generic_frame_driver_set_boot_policy(const SnesGenericBootPolicy *policy) {
    if (policy) s_boot = *policy;
    else memset(&s_boot, 0, sizeof(s_boot));
    if (s_boot.poke_count > 8) s_boot.poke_count = 8;
}

const SnesGenericBootPolicy *snes_generic_frame_driver_boot_policy(void) {
    return &s_boot;
}

static uint32_t read_vector(uint32_t addr) {
    /* Read through the guest bus so a mapper or coprocessor window resolves
     * the same way the CPU sees it. */
    uint32_t lo = snes_read(g_snes, addr);
    uint32_t hi = snes_read(g_snes, addr + 1u);
    return (hi << 8) | lo;
}

static uint32_t reset_vector(void) { return read_vector(0x00FFFCu); }
static uint32_t nmi_vector(void)   { return read_vector(0x00FFEAu); }
static uint32_t irq_vector(void)   { return read_vector(0x00FFEEu); }

/* Run one interrupt handler to its RTI, entered as hardware enters it: the
 * frame is pushed at the PC the guest was interrupted AT, so the handler's
 * terminal RTI returns into that instruction stream. */
static void run_interrupt(uint32_t vector, uint64_t frame_end) {
    cpu_push_interrupt_frame_at(&g_cpu, s_resume_pc);
    interp_bridge_set_master_deadline(frame_end);
    (void)interp_bridge_run_interrupt(&g_cpu, vector);
    /* Clearing matters: a deadline left armed stays true for every AOT block
     * prologue afterwards, which turns every compiled body into an immediate
     * yield-unwind. */
    interp_bridge_set_master_deadline(0);
    {
        uint32_t resume = interp_bridge_lle_resume_pc();
        if (resume) s_resume_pc = resume;
    }
}

static void apply_boot_policy(void) {
    for (unsigned i = 0; i < s_boot.poke_count; i++) {
        uint32_t addr = s_boot.pokes[i].addr24 & 0xFFFFFFu;
        snes_write(g_snes, addr, s_boot.pokes[i].value);
    }
    if (s_boot.entry_pc24) s_resume_pc = s_boot.entry_pc24 & 0xFFFFFFu;
    if (s_boot.poke_count || s_boot.entry_pc24)
        fprintf(stderr, "[frame-driver] boot policy: %u poke(s), entry $%06X\n",
                s_boot.poke_count, s_resume_pc);
}

void snes_generic_frame_driver_run_frame(void) {
#if SNESRECOMP_HLE_DRAFT
    /* A frame runs from one V-blank's start to the next (line 225), so the
     * game's V-blank handler runs with the beam in V-blank: its blanking
     * and uploads are filed before the first visible line, HVBJOY says
     * V-blank, and the pad read starts with the frame. (The first frame is
     * the 225 lines from reset.) Measured from the beam, which may not have
     * been walked up to the clock yet. */
    uint64_t frame_end = g_snes->beamMasterLast + snes_master_clocks_until_line(g_snes, 225);
    if (frame_end <= g_master_cycles) frame_end += GFD_MASTER_CYCLES_PER_FRAME;
#else
    const uint64_t frame_end = g_master_cycles + GFD_MASTER_CYCLES_PER_FRAME;
#endif
    const int booting = (s_resume_pc == 0);
    int slice;

    if (booting) {
        s_resume_pc = reset_vector();
        apply_boot_policy();
    }
#if SNESRECOMP_HLE_DRAFT
    /* The line journal (ppu.c): display registers written while the game
     * runs are filed under the line the beam stood on, and the draw replays
     * them line by line. Without it a mid-screen change (a status row above
     * a scrolling level) is lost and the whole picture is drawn with the
     * last values written. The beam driver arms it each frame; so must this. */
    ppu_rasterBegin(g_ppu);
#endif

    /* Vblank edge. NMITIMEN gates it: delivering before the guest has enabled
     * NMI would land an interrupt frame in the middle of its SEI boot
     * sequence. Nothing is delivered on the very first frame either -- reset
     * has not run yet, so there is no instruction stream to interrupt. */
    if (!booting && g_snes->nmiEnabled) {
        g_snes->inNmi = true;
        run_interrupt(nmi_vector(), frame_end);
        g_snes->inNmi = false;
    }

    /* Run the guest until it parks on a read-only poll (its vblank wait) or
     * the frame's clock runs out. The guest typically parks several times per
     * frame -- on HVBJOY, on a DMA-complete flag, on its own state machine --
     * and each park needs either an interrupt or simply more time. */
#if SNESRECOMP_HLE_DRAFT
    /* The HLE draft: a frame is a step of the game's logic. The run goes on
     * until the game parks on its wait, however much of the SNES's clock
     * that takes; a frame's worth of clock running out only moves the
     * deadline on (on the SNES the game would have lagged a frame here). */
    uint64_t frame_end_d = frame_end;
    int extended = 0;
    g_interp_bridge_parked = 0;
    #define frame_end frame_end_d
#endif
    for (slice = 0; slice < GFD_MAX_SLICES_PER_FRAME; slice++) {
#if SNESRECOMP_HLE_DRAFT
        if (g_master_cycles >= frame_end) {
            /* (With NMI off -- boot, loading -- the game is not waiting for
             * a vblank and a frame stays a frame of clock.) */
            /* A frame is one pass of the beam. The 65816's work costs no
             * clock, so the clock running out means the game spent it
             * waiting (a register polled, a DMA, the sound chip): the SNES
             * would raise the next vblank here too. One pass also means
             * each line's interrupt is taken once a frame, as the NMI is.
             * (-DHLE_DRAFT_EXTEND=n: the first draft's rule, up to n more
             * frames of clock for a game that has not parked.) */
#ifdef HLE_DRAFT_EXTEND
            if (g_interp_bridge_parked || !g_snes->nmiEnabled || extended >= HLE_DRAFT_EXTEND) break;
            frame_end += GFD_MASTER_CYCLES_PER_FRAME; extended++;
#else
            break;
#endif
        }
        g_interp_bridge_parked = 0;
#else
        if (g_master_cycles >= frame_end) break;
#endif
        interp_bridge_set_master_deadline(frame_end);
        interp_bridge_run_until_quiescent(&g_cpu, s_resume_pc);
        interp_bridge_set_master_deadline(0);
        {
            uint32_t resume = interp_bridge_lle_resume_pc();
            if (resume) s_resume_pc = resume;
        }
        /* A raster IRQ asserted while the guest ran: service it before
         * continuing, exactly as the CPU samples it between instructions. */
        if (g_snes->inIrq && !cpu_flag_I()) {
#ifdef N64_RASTER_LOG_FROM
            { extern int snes_frame_counter; extern void n64_platform_log(const char *fmt, ...);
              if (snes_frame_counter >= N64_RASTER_LOG_FROM && snes_frame_counter <= N64_RASTER_LOG_TO)
                n64_platform_log("[rj] f %d line interrupt taken (v %u h %u)\n", snes_frame_counter, g_snes->vPos, g_snes->hPos); }
#endif
#if SNESRECOMP_HLE_DRAFT
            { extern int g_hle_draft_handler_time;
              g_hle_draft_handler_time = 1;
              run_interrupt(irq_vector(), frame_end);
              g_hle_draft_handler_time = 0; }
#else
            run_interrupt(irq_vector(), frame_end);
#endif
            continue;
        }
        /* Parked with no interrupt pending and clock left over: the guest is
         * waiting for the next vblank. Nothing more happens this frame. */
        if (interp_bridge_lle_took_wai()) break;
    }
#if SNESRECOMP_HLE_DRAFT
#ifdef HLE_DRAFT_DBG
    { extern uint32_t g_hle_draft_polls; extern unsigned long g_interp_bridge_steps; static uint32_t lp; static unsigned long ls;
      if (!(g_hle_draft_stats[0] % 20u) || extended || !g_interp_bridge_parked)
        fprintf(stderr, "[dd] f %u pc %06x slices %d parked %d ext %d nmi %d polls %u steps %lu virq %d vt %d\n", (unsigned)g_hle_draft_stats[0], (unsigned)s_resume_pc, slice, g_interp_bridge_parked, extended, (int)g_snes->nmiEnabled, (unsigned)(g_hle_draft_polls - lp), (unsigned long)(g_interp_bridge_steps - ls), (int)g_snes->vIrqEnabled, (int)g_snes->vTimer);
      lp = g_hle_draft_polls; ls = g_interp_bridge_steps;
      { extern uint32_t g_hle_draft_sound[9]; extern uint8_t g_apu_draft_unread;
        extern uint32_t g_apu_draft_qstat[4]; extern unsigned apu_draftQueued(void);
        { extern uint32_t g_hle_draft_rdh[6]; if (!(g_hle_draft_stats[0] % 20u)) fprintf(stderr, "[rh] %u %u %u %u %u %u\n", (unsigned)g_hle_draft_rdh[0], (unsigned)g_hle_draft_rdh[1], (unsigned)g_hle_draft_rdh[2], (unsigned)g_hle_draft_rdh[3], (unsigned)g_hle_draft_rdh[4], (unsigned)g_hle_draft_rdh[5]); }
        if (!(g_hle_draft_stats[0] % 20u)) fprintf(stderr, "[tw] reads that passed time %u\n", (unsigned)g_hle_draft_sound[8]);
        if (!(g_hle_draft_stats[0] % 20u)) fprintf(stderr, "[ds] msgs %u taken %u maxq %u q %u full %u limit %u rd %u/%u other %u end %u past %u unread %x in %02x %02x %02x %02x out %02x %02x %02x %02x spc %04x\n",
          (unsigned)g_apu_draft_qstat[0], (unsigned)g_apu_draft_qstat[1], (unsigned)g_apu_draft_qstat[2], apu_draftQueued(), (unsigned)g_hle_draft_sound[0], (unsigned)g_hle_draft_sound[2], (unsigned)g_hle_draft_sound[3], (unsigned)g_hle_draft_sound[4], (unsigned)g_hle_draft_sound[5], (unsigned)g_hle_draft_sound[6], (unsigned)g_hle_draft_sound[7], g_apu_draft_unread,
          g_snes->apu->inPorts[0], g_snes->apu->inPorts[1], g_snes->apu->inPorts[2], g_snes->apu->inPorts[3], g_snes->apu->outPorts[0], g_snes->apu->outPorts[1], g_snes->apu->outPorts[2], g_snes->apu->outPorts[3], g_snes->apu->spc->pc); } }
#endif
    #undef frame_end
    g_hle_draft_stats[0]++;
    g_hle_draft_stats[1] += (uint32_t)extended;
    if (extended >= 8) g_hle_draft_stats[2]++;
    if (!(g_hle_draft_stats[0] % 300u))
    { extern uint32_t g_hle_draft_polls, g_hle_draft_handler_steps;
        fprintf(stderr, "[hle-draft] %u frames: %u ran past a frame of SNES clock (%u more frames of it in all), %u never parked; %u register polls moved device time, %u handler instructions kept time\n",
                (unsigned)g_hle_draft_stats[0], (unsigned)g_hle_draft_stats[3], (unsigned)g_hle_draft_stats[1], (unsigned)g_hle_draft_stats[2],
                (unsigned)g_hle_draft_polls, (unsigned)g_hle_draft_handler_steps); }
    if (extended) g_hle_draft_stats[3]++;
#endif
}

void snes_generic_frame_driver_draw_ppu_frame(void) {
    SimpleHdma hdma_chans[8];
    Dma *dma = g_snes->dma;
    int trigger, line, ch;

    /* Re-arm HDMA from the last $420C (HDMAEN) the guest wrote -- typically
     * during the NMI just run. The framework records it for exactly this. */
    dma_startDma(dma, g_snesrecomp_last_hdmaen, true);
    for (ch = 0; ch < 8; ch++)
        SimpleHdma_Init(&hdma_chans[ch], &dma->channel[ch]);

    /* Mid-frame raster split, if the guest programmed the V comparator. */
    trigger = g_snes->vIrqEnabled ? (int)g_snes->vTimer : -1;

    /* From line 0: starting at 1 leaves the top scanline holding the previous
     * frame's state, a stripe of stale tilemap above a HUD. */
    for (line = 0; line <= 224; line++) {
        /* HDMA runs in the H-blank BEFORE each visible line, and the raster
         * IRQ then selects the register set that line is drawn with -- so
         * both must precede ppu_runLine for this line, not follow it. */
        for (ch = 0; ch < 8; ch++)
            SimpleHdma_DoLine(&hdma_chans[ch]);
        if (line == trigger) {
            g_snes->inIrq = true;
            cpu_push_interrupt_frame_at(&g_cpu, s_resume_pc);
            (void)interp_bridge_run_interrupt(&g_cpu, irq_vector());
            g_snes->inIrq = false;
            {
                uint32_t resume = interp_bridge_lle_resume_pc();
                if (resume) s_resume_pc = resume;
            }
            trigger = g_snes->vIrqEnabled ? (int)g_snes->vTimer : -1;
        }
        ppu_runLine(g_ppu, line);
    }
}

void snes_generic_frame_driver_reset(void) {
    /* A new session must boot again: the resume PC is the only sticky state
     * this driver owns, and it must not survive snes_free/SnesInit. */
    s_resume_pc = 0;
}

const RtlGameInfo *snes_generic_frame_driver_game_info(const char *title) {
    memset(&s_game_info, 0, sizeof(s_game_info));
    if (title && title[0]) snprintf(s_title, sizeof(s_title), "%s", title);
    s_game_info.title = s_title;
    s_game_info.run_frame = &snes_generic_frame_driver_run_frame;
    s_game_info.draw_ppu_frame = &snes_generic_frame_driver_draw_ppu_frame;
    s_game_info.save_name_prefix = "save";
    s_game_info.session_reset = &snes_generic_frame_driver_reset;
    return &s_game_info;
}
