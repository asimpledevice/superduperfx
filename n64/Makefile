# N64 build of the snesrecomp runtime (libdragon).
#
#   make ROM=/path/to/game.sfc
#
# The ROM is copied into the cartridge filesystem (build/filesystem) at build
# time. Nothing ROM-derived is written into the source tree.

BUILD_DIR = build
SOURCE_DIR = src
include libdragon.mk

RUNNER = ../runner/src

# Shared runtime units. Desktop-only units are left out: launcher, keybinds,
# OSD, save-state menu, netplay, Lua, debug server, trace/replay writers,
# host report, MSU-1 and render workers.
RUNNER_SRCS = \
	common_cpu_infra.c common_rtl.c recomp_hw.c crc32.c snapshot_guard.c \
	snes_runahead.c cpu_state.c beam_frame_driver.c beam_frame_driver_state.c blue_thread.c \
	audio_trace.c ppu_dma_trace.c cpu_fast_map.c \
	snes/apu.c snes/cart.c snes/cpu.c snes/dma.c snes/dsp.c snes/dsp_frontend.c snes/dsp1.c \
	snes/dsp1_hle.c snes/joypad.c snes/audio_shadow.c snes/dsp_shadow.c \
	snes/ppu.c snes/ppu_legacy.c snes/sa1.c \
	snes/sdd1.c snes/snes.c snes/snes_other.c snes/spc.c \
	snes/superfx.c snes/interp816.c snes/interp816_main.c snes/interp_bridge.c \
	snes/cx4.c

HOST_SRCS = n64_host.c n64_save.c n64_platform.c n64_compat.c n64_stubs.c n64_ppu_desc.c \
	n64_ppu_build.c n64_ppu_draw.c red.c

OBJS = $(addprefix $(BUILD_DIR)/runner/,$(RUNNER_SRCS:.c=.o)) \
       $(addprefix $(BUILD_DIR)/,$(HOST_SRCS:.c=.o))

.DEFAULT_GOAL := all

# Options that are gone (docs/n64/BUILD_OPTIONS.md): asking for one stops the
# build, so that a measurement is not taken for something it is not.
GONE_OPTIONS = HLEDRAFT JITXSH JITCCONT JITIND JITBLEAN JITSRUN RSPDSP_PREP CPUFPU ROMPAGING \
	BEAMSPARSE PORTKEEP PORTNOWALK PORTPOLL PORTRETRY PORTAHEAD PORTQ APUBATCH APUFLUSH \
	DMABULK SPCPORT SPCIO SPCRUN FEDEFER FEPARK FEVARS C8LOOP C8RAM SCENE_RSP RSPDSP_STREAM \
	RSPDSP_BLOCKS RSPDSP_ECHO_IN_PLACE RSPDSP_VM LAYOUT
$(foreach v,$(GONE_OPTIONS),$(if $(filter command environment,$(origin $(v))),$(error $(v) is gone (docs/n64/BUILD_OPTIONS.md): leave it out)))

# RSPDSP=1 (default): deferred S-DSP whose batches run on the RSP
# (n64/rspdsp), the C DSP covering what the RSP path does not.
RSPDSP ?= 1
ifeq ($(RSPDSP),1)
N64_CFLAGS += -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_HOST_ASYNC=1 -DN64_RSPDSP=1 -Irspdsp
OBJS += $(BUILD_DIR)/rspdsp/snesdsp_rsp.o $(BUILD_DIR)/rsp_snesdsp.o $(BUILD_DIR)/rsp_snesdsp_ne.o
$(BUILD_DIR)/rspdsp/snesdsp_rsp.o: rspdsp/snesdsp_rsp.c
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -o $@ $<
# libdragon's RSP rule looks in SOURCE_DIR: run it on rspdsp/.
$(BUILD_DIR)/rsp_snesdsp.o $(BUILD_DIR)/rsp_snesdsp_ne.o: rspdsp/rsp_snesdsp.S rspdsp/rsp_snesdsp_ne.S \
		rspdsp/snesdsp_rsp_layout.h rspdsp/rsp_snesdsp_tables.inc
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspdsp \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
# The audio split (docs/n64/RED_DESIGN.md): the S-DSP on Red owns its state
# and its echo ring inside the live ARAM, takes BRR blocks and key-on starts
# from records the S-DSP front end makes inline with the SPC
# (runner/src/snes/dsp_frontend.c), runs from batches Blue posts and never
# joins, and writes its audio to the ring Green plays from. The voice-major
# variant (rspdsp/rsp_snesdsp_vm.S) runs the batches with voices untracked by
# pitch modulation. RSPDSP=0 is the reference for all of it.
N64_CFLAGS += -DRSPDSP_BLOCKS=1 -DSNESRECOMP_DSP_FRONTEND=1 -DSNESRECOMP_ECHO_IN_PLACE=1 \
	-DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_DSP_RECORDS=1
N64_RSPASFLAGS += -DRSPDSP_BLOCKS=1 -DRSPDSP_STREAM=1
# RSPDSP_PMOD_HLE=1: pitch modulation as HLE instead (rspdsp/rsp_snesdsp_ph.S:
# the previous voice's output of the previous sample; not bit-exact, the
# voice-major variant stays the LLE reference).
RSPDSP_PMOD_HLE ?= 0
ifeq ($(RSPDSP_PMOD_HLE),1)
N64_CFLAGS += -DRSPDSP_PMOD_HLE=1 -DSNESRECOMP_DSP_PMOD_HLE=1
OBJS += $(BUILD_DIR)/rsp_snesdsp_ph.o
$(BUILD_DIR)/rsp_snesdsp_ph.o: rspdsp/rsp_snesdsp_ph.S rspdsp/rsp_snesdsp.S \
		rspdsp/snesdsp_rsp_layout.h rspdsp/rsp_snesdsp_tables.inc
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspdsp \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
	@python3 rspdsp/check_delay_slots.py $(N64_OBJDUMP) $(basename $@).elf
else
# RSPDSP_VM_ECHO_SYNC=1: the variant reads each sample's echo bytes when it
# needs them instead of prefetching them (cheaper in ares, whose RSP DMA has
# no latency; for comparing on hardware).
ifeq ($(RSPDSP_VM_ECHO_SYNC),1)
N64_RSPASFLAGS += -DRSPDSP_VM_ECHO_SYNC=1
endif
OBJS += $(BUILD_DIR)/rsp_snesdsp_vm.o $(BUILD_DIR)/rsp_snesdsp_vm_pk.o $(BUILD_DIR)/rsp_snesdsp_vm_pl.o
$(BUILD_DIR)/rsp_snesdsp_vm.o $(BUILD_DIR)/rsp_snesdsp_vm_pk.o $(BUILD_DIR)/rsp_snesdsp_vm_pl.o: rspdsp/rsp_snesdsp_vm.S rspdsp/rsp_snesdsp_vm_pk.S rspdsp/rsp_snesdsp_vm_pl.S rspdsp/rsp_snesdsp.S \
		rspdsp/snesdsp_rsp_layout.h rspdsp/rsp_snesdsp_tables.inc
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspdsp \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
	@python3 rspdsp/check_delay_slots.py $(N64_OBJDUMP) $(basename $@).elf
endif
endif
# The cartridge reads the SNES ROM through a TLB-mapped window paged in from
# the N64 cartridge on demand (n64_platform_rom_window), so no copy of the ROM
# stays in RAM: a 2 MB game does not fit whole (always on, owner decision
# 2026-12-30). ROMPAGE_SLOTS: its 8 KB slots (24 = 192 KB).
ROMPAGE_SLOTS ?= 24
N64_CFLAGS += -DN64_ROM_PAGE_SLOTS=$(ROMPAGE_SLOTS)

# COMPACT=1 (the default, owner decision 2026-12-30): the compact interpreter
# runs the game (SNESRECOMP_COMPACT, compact816.inc; docs/n64/CODE_SIZE.md).
# COMPACT=0 is the reference: interp816.c, an instruction at a time.
COMPACT ?= 1
GONE_T1_JIT = TIER1 JIT816 INTERPREGS T1COV T1COVSECS T1COVCACHE T1OPT T1KEEP T1OOL T1OS T1RUN \
	T1COLD T1CACHE T1UNIT T1CWAIT T1FAR Z3CACHE JITLINE JITBT JITDEAD JITCHAIN JITBACK JITXFER \
	JITCHASH JITCSLOTS JITMEMO JITIOKEEP JITNZ JITREG JITKB JITRING JITDENSE
$(foreach v,$(GONE_T1_JIT),$(if $(filter command environment,$(origin $(v))),$(error $(v) is gone with Tier 1 and the JIT (branch tier1-jit-ref; docs/n64/BUILD_OPTIONS.md): leave it out)))

# RSPBG=1 (default): background layers are expanded on the RSP (n64/rspbg);
# RSPBG=0 keeps the CPU expansion (the reference).
RSPBG ?= 1
ifeq ($(RSPBG),1)
N64_CFLAGS += -DN64_RSPBG=1 -Irspbg
OBJS += $(BUILD_DIR)/rspbg/bg_rsp.o $(BUILD_DIR)/rsp_bg.o
$(BUILD_DIR)/rspbg/bg_rsp.o: rspbg/bg_rsp.c rspbg/bg_rsp.h rspbg/bg_rsp_layout.h
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -o $@ $<
$(BUILD_DIR)/rsp_bg.o: rspbg/rsp_bg.S rspbg/bg_rsp_layout.h rspbg/rsp_bg_full.inc
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspbg \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
endif

# COMPOSE_RSP=1 (default): lines with two-screen colour math are composed
# on the RSP (n64/rspcmp); COMPOSE_RSP=0 keeps the CPU's
# n64_ppu_compose_line (the reference; -DN64_COMPOSE_CHECK compares them).
COMPOSE_RSP ?= 1
ifeq ($(COMPOSE_RSP),1)
N64_CFLAGS += -DN64_COMPOSE_RSP=1 -Irspcmp
OBJS += $(BUILD_DIR)/rspcmp/cmp_rsp.o $(BUILD_DIR)/rsp_cmp.o
$(BUILD_DIR)/rspcmp/cmp_rsp.o: rspcmp/cmp_rsp.c rspcmp/cmp_rsp.h rspcmp/cmp_rsp_layout.h
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -o $@ $<
$(BUILD_DIR)/rsp_cmp.o: rspcmp/rsp_cmp.S rspcmp/cmp_rsp_layout.h
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspcmp \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
endif

# APUTIME=1: log the time spent in SPC catch-ups per frame ("[aputime]"),
# which other code's layout disturbs less than the frame's run time.
APUTIME ?= 0
ifeq ($(APUTIME),1)
N64_CFLAGS += -DSNESRECOMP_APU_TIME
endif

# SPCDRV=1: the sound driver's own bytes are run from sound RAM by an
# interpreter of their own (runner/src/snes/spc_int_core.S, in assembly, and
# spc_int.c for the rest), with the SPC700's cycle count, exact, whatever
# driver is there: its main loop and its variables are found as it runs
# (spc_hle.inc; docs/n64/CODE_SIZE.md, "The sound driver interpreted"). The
# default (owner decisions 2026-12-25 and 2026-12-30). 0: the SPC700's
# interpreter in C (runner/src/snes/spc.c), the reference; it also has the driver's
# start and its uploads with 1.
SPCDRV ?= 1
$(foreach v,SPCINT SPCLEARN SPCHLE SPCIR SPCCOV,$(if $(filter command environment,$(origin $(v))),$(error $(v) is gone with the lifted C driver: SPCDRV=1 interprets the sound driver, SPCDRV=0 leaves it to the SPC700)))
ifeq ($(SPCDRV),1)
OBJS += $(BUILD_DIR)/runner/snes/spc_int.o $(BUILD_DIR)/runner/snes/spc_int_core.o
N64_CFLAGS += -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_FE_VAR_PAGES=1
endif

# FESKIP=1 (with SPCDRV=1; not exact): a silent voice whose
# sample would end by the value of one of the sound driver's variables
# is not read at all ("Skipped voices", runner/src/snes/dsp_frontend.h). Its
# ENDX bit differs from the S-DSP's; a silent voice on a real sample stays
# exact. 0: every silent voice exact, the reference. The default with
# SPCDRV=1 (owner decisions 2026-12-25 and 2026-12-30).
FESKIP ?= $(SPCDRV)
N64_CFLAGS += -DSNESRECOMP_FE_SKIP=$(FESKIP)
# SPCPLAIN (with SPCDRV=1), 1: the interpreted driver's stores
# to its own variables are plain memory writes for as long as no voice and
# no echo can come to one of them (exact; "The driver owns its variables",
# docs/n64/DSP_FRONT_END.md). 2: plain, and each asks all the same
# (a check).
SPCPLAIN ?= $(SPCDRV)
ifneq ($(if $(filter 0,$(SPCPLAIN)),0,1),$(SPCDRV))
$(error SPCPLAIN is 1 or 2 with SPCDRV=1, 0 without)
endif
N64_CFLAGS += -DSNESRECOMP_SPC_PLAIN=$(SPCPLAIN)
ifeq ($(FESKIP)$(SPCDRV),10)
$(warning FESKIP=1 skips no voice without SPCDRV=1)
endif

ifneq ($(origin SPCDBT),undefined)
$(error SPCDBT is gone with the SPC700's translator (docs/n64/SPC_TRANSLATOR.md): its interpreter runs instead)
endif

# SCENE=1: the scene builder (docs/n64/PPU_DESIGN.md step 4): main-screen
# BG layers drawn from the tile cache (n64/rsptile) as texture rectangles.
# Needs RSPBG=1 (the VRAM snapshot) and the frame description.
# Default on (owner decision 2026-12-04); 0 is the reference.
# The finished sound at the output's rate, on the RSP (rsprsm/rsp_rsm.S;
# the CPU does fades and what is left at a buffer's end). -DN64_RSM_CHECK makes
# each run again on the CPU and compares.
N64_CFLAGS += -DSNESRECOMP_RESAMPLE_HOST=1 -Irsprsm
OBJS += $(BUILD_DIR)/rsprsm/rsm_rsp.o $(BUILD_DIR)/rsp_rsm.o
$(BUILD_DIR)/rsprsm/rsm_rsp.o: rsprsm/rsm_rsp.c rsprsm/rsm_rsp.h rsprsm/rsm_layout.h
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -o $@ $<
$(BUILD_DIR)/rsp_rsm.o: rsprsm/rsp_rsm.S rsprsm/rsm_layout.h
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rsprsm \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@

SCENE ?= 1
ifeq ($(SCENE),1)
N64_CFLAGS += -DN64PPU_SCENE=1 -DN64PPU_DESC=1 -Irsptile
OBJS += $(BUILD_DIR)/n64_ppu_scene.o $(BUILD_DIR)/rsptile/tile_cache.o \
	$(BUILD_DIR)/rsptile/tile_cache_ref.o $(BUILD_DIR)/rsp_tile.o
$(BUILD_DIR)/rsptile/%.o: rsptile/%.c rsptile/tile_cache.h rsptile/tile_cache_layout.h
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -o $@ $<
$(BUILD_DIR)/rsp_tile.o: rsptile/rsp_tile.S rsptile/tile_cache_layout.h rsptile/rsp_tile_conv.inc
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rsptile \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
# The RSP emits the tile rectangles (rsp_scene.S).
OBJS += $(BUILD_DIR)/rsptile/scene_rsp.o $(BUILD_DIR)/rsp_scene.o
$(BUILD_DIR)/rsptile/scene_rsp.o: rsptile/scene_rsp.h rsptile/scene_layout.h
$(BUILD_DIR)/rsp_scene.o: rsptile/rsp_scene.S rsptile/scene_layout.h
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rsptile \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
endif

N64_CFLAGS += -Iinclude -I$(RUNNER) -I$(RUNNER)/snes \
	-include include/n64_compat.h \
	-DSNESRECOMP_TRACE=0 \
	-Wno-error -Wno-unused-parameter -Wno-unused-variable \
	-Wno-unused-function -Wno-sign-compare -Wno-unused-but-set-variable
N64_CFLAGS += -O2
# BLUE=1 (default): the 65816 runs on the Blue thread (runner/src/blue_thread.c),
# Green (the frame driver and the rest) on the main stack; the 65816 pauses at
# deadlines instead of unwinding. BLUE=0 runs everything on one stack.
BLUE ?= 1
# The 65816 registers A..P live in reserved FPU registers
# (runner/src/cpu_regs.h).
N64_CFLAGS += -DSNESRECOMP_CPU_REGS_FPU=1
# With COMPACT=1 the main CPU's interpreter core and the bridge keep the 65816
# registers in those FPU registers too (runner/src/snes/interp816_main.c), and
# the wait detector is behind its one-word filter. The main core takes the
# struct core's place in the I-cache order; the struct core, which only
# coprocessors then call, goes to plain .text.
ifeq ($(COMPACT),1)
N64_CFLAGS += -DSNESRECOMP_COMPACT=1 -DSNESRECOMP_INTERP_REGS=1 -DSNESRECOMP_QUIESCENT_FILTER=1
OBJS += $(BUILD_DIR)/runner/snes/compact816_core.o
$(BUILD_DIR)/runner/snes/interp816.o: N64_CFLAGS += -fno-function-sections
endif
# STACKKB: each of the two stacks (the host's and Blue's) in KB
# (N64_STACK_KB, src/n64_host.c). 64 by owner decision 2026-12-18 (was 256):
# measured at most 9 KB deep on the three games.
STACKKB ?= 64
N64_CFLAGS += -DN64_STACK_KB=$(STACKKB)
# PICBUFS=n: picture buffers, 150 KB each (N64_PICTURE_BUFFERS,
# src/n64_platform.c). With 3 the CPU goes on while a finished frame waits for
# the screen's refresh; 2 is the reference.
# 3 by owner decision, 2026-12-29 (docs/n64/CODE_SIZE.md, section 4).
PICBUFS ?= 3
N64_CFLAGS += -DN64_PICTURE_BUFFERS=$(PICBUFS)
# STATUSLINE=1: the frame number and times on screen (N64_STATUS_LINE,
# src/n64_host.c); the measuring displays bring their own.
STATUSLINE ?= 0
N64_CFLAGS += -DN64_STATUS_LINE=$(STATUSLINE)
# HWLOG=1: for the console, a run's times written to the flash cart's SD card as
# text (src/n64_hwlog.c, docs/n64/MEASURING.md); no USB log. BUILDID names the build in it.
HWLOG ?= 0
ifeq ($(HWLOG),1)
BUILDID ?= $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)
N64_CFLAGS += -DN64_HW_LOG=1 '-DN64_BUILD_ID="$(BUILDID)"'
OBJS += $(BUILD_DIR)/n64_hwlog.o
endif
N64_CFLAGS += -DSNESRECOMP_FAST_READ_MAP=1 -DSNESRECOMP_QUIESCENT_BACKEDGE=1 \
	-DSNESRECOMP_LAZY_BEAM=1 -DSNESRECOMP_REVERSE_DEBUG=0 -DSNESRECOMP_INTERP_EDGE_TRACE=0 \
	-DSNESRECOMP_WRAM_POLL_QUIESCENT=1 -DSNESRECOMP_PARK_TO_VBLANK=1 -DSNESRECOMP_WAIT_REPLAY=1 -DSNESRECOMP_BRIDGE_SCRATCH=1 \
	-DSNESRECOMP_FRAME_FINGERPRINTS=0 -DSNESRECOMP_PPU_DMA_HISTORY=0 -DSNESRECOMP_INTERP_DIAG=0 \
	-DSNESRECOMP_BLUE_THREAD=$(BLUE) \
	-DSNESRECOMP_APU_NATIVE=1 -DSNESRECOMP_AUDIO_TRACE_HOOKS=0 \
	'-DSNESRECOMP_HOT_BSS=__attribute__((section(".sbss.hot")))'

# Diagnostic history buffers sized for desktop debugging total about 5.5 MB
# of .bss. Shrink them to token sizes (powers of two: the rings index with
# masks) so the runtime fits in 8 MB. Behaviour is unchanged; only how much
# history the diagnostics keep.
N64_CFLAGS += -DSNESRECOMP_AUDIO_TRACE_HISTORY=0 \
	-DAUDIO_TRACE_PORT_RING=16u -DFP_RING=16 -DDMA_RING_LEN=16 \
	-DPPU_RING_LEN=16 -DSUPERFX_JOB_CAP=16u -DPPU_WLOG_CAP=16u \
	-DSPC_TRACE_RING=16 -DITRACE_RECENT_LEN=16 -DINTERP_EDGE_RING_LEN=16 \
	-DINTERP_RESUME_RING_LEN=16

# libdragon exports dma_read, dma_write and cart_init too. Rename the
# runtime's copies in every unit that sees runtime headers; n64_platform.c
# (the only libdragon-facing unit) keeps libdragon's names.
RUNTIME_RENAMES = -Ddma_read=snes_dma_read -Ddma_write=snes_dma_write \
	-Dcart_init=snes_cart_init
$(BUILD_DIR)/runner/%.o $(BUILD_DIR)/gen/%.o $(BUILD_DIR)/n64_host.o $(BUILD_DIR)/n64_stubs.o \
	$(BUILD_DIR)/n64_ppu_build.o: \
	CFLAGS += $(RUNTIME_RENAMES)

# make PROFILE=1: sample PCs for PROFILE_FRAMES frames starting at frame
# PROFILE_START and dump them over the debug log (n64/profile/symbolize.py).
# RENDER: 0 software PPU, 1 RDP backend (default), 2 RDP + software compare.
RENDER ?= 1
# libdragon's n64.mk builds with -ftrivial-auto-var-init=pattern, which fills
# every uninitialised local on each function entry: ~7 KB of stores each time
# the interpreter is entered (its quiescent-detector history and trace rings),
# about 100 entries a frame, plus every generated body with a stack array.
# SMW, ares: run stage 82.5 -> 69.7 ms with state hashes unchanged. The native
# hosts never had it. AUTOVARINIT=pattern restores it (debugging).
AUTOVARINIT ?= uninitialized
# Interpreter cores compiled compactly so their working set fits the 16 KB
# I-cache (runner/src/snes/interp816.c, spc.c).
N64_CFLAGS += -DSNESRECOMP_COMPACT_INTERP=1
# No SPC halt trace (runner/src/snes/spc.c): it checks an environment
# variable on every SPC instruction.
N64_CFLAGS += -DSNESRECOMP_SPC_HALT_TRACE=0
N64_CFLAGS += -ftrivial-auto-var-init=$(AUTOVARINIT)
N64_CFLAGS += -DN64_RENDER=$(RENDER) $(EXTRA_CFLAGS)

PROFILE_START ?= 3
PROFILE_FRAMES ?= 10
PROFILE_US ?= 1000
ifeq ($(PROFILE),1)
N64_CFLAGS += -DN64_PROFILE_START=$(PROFILE_START) -DN64_PROFILE_FRAMES=$(PROFILE_FRAMES) \
	-DN64_PROFILE_US=$(PROFILE_US)
endif

N64_MKDFS_ROOT = $(BUILD_DIR)/filesystem
N64_ROM_TITLE = "snesrecomp interp"
N64_ROM_EXPANSIONPAK = required

# SAVE=1 (0 until it has been run): the SNES cartridge's save RAM lives on the N64
# cartridge's SRAM (n64_save.c). The size comes from the SNES ROM's header at
# build time (tools/snes_save_size.py); a cartridge that declares more than
# the SRAM's 32 KB does not build (FlashRAM is not implemented).
SAVE ?= 0
ifeq ($(SAVE),1)
ifneq ($(ROM),)
SNES_SAVE_BYTES := $(shell python3 tools/snes_save_size.py "$(ROM)" 2>/dev/null)
ifneq ($(filter-out 0,$(SNES_SAVE_BYTES)),)
ifeq ($(shell test $(SNES_SAVE_BYTES) -gt 32768 && echo big),big)
$(error This cartridge declares $(SNES_SAVE_BYTES) bytes of save RAM; only SRAM (32768 bytes) is implemented. Build with SAVE=0 to go without saves)
endif
N64_ROM_SAVETYPE = sram256k
endif
endif
endif
N64_CFLAGS += -DN64_SAVE=$(SAVE)

all: snesrecomp_interp.z64

$(BUILD_DIR)/runner/%.o: $(RUNNER)/%.c
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -o $@ $<

$(BUILD_DIR)/runner/snes/spc_int_core.o: $(RUNNER)/snes/spc_int_core.S
	@mkdir -p $(dir $@)
	@echo "    [AS] $<"
	$(CC) -c $(ASFLAGS) -DSNESRECOMP_SPC_PLAIN=$(SPCPLAIN) -o $@ $<

$(BUILD_DIR)/runner/snes/compact816_core.o: $(RUNNER)/snes/compact816_core.S $(RUNNER)/snes/compact816_hot.inc $(RUNNER)/snes/compact816_ids.h
	@mkdir -p $(dir $@)
	@echo "    [AS] $<"
	$(CC) -c $(ASFLAGS) -o $@ $<

$(BUILD_DIR)/filesystem/game.sfc: $(ROM)
	@test -n "$(ROM)" || { echo "Set ROM=/path/to/game.sfc"; exit 1; }
	@mkdir -p $(dir $@)
	cp "$(ROM)" $@

$(BUILD_DIR)/snesrecomp_interp.dfs: $(BUILD_DIR)/filesystem/game.sfc
$(BUILD_DIR)/snesrecomp_interp.elf: $(OBJS)

# ICACHE_ORDER: an ld --section-ordering-file placing hot code and data for
# the caches. The default joins icache_order.ld (functions, from
# profile/icache_order.py; runtime code only), data_order.ld (small hot static
# variables pinned at fixed cache positions, from profile/dcache_order.py) and
# the large ones' order (below).
# ICACHE_ORDER= (empty) links in the default order.
ICACHE_ORDER ?= $(BUILD_DIR)/cache_order.ld
# The functions' part is made for this build, from their cache
# positions (ICACHE_POS) and the sizes they have here, cold code in the
# gaps (profile/layout_pack.py; docs/n64/WORKLOG_2026-11.md, "The layout made
# by the build").
# (With SPCDRV=0 another.)
ICACHE_POS ?= icache_pos_compact$(if $(filter 1,$(SPCDRV)),_spcint,_loop).txt
FUNC_ORDER = $(BUILD_DIR)/icache_order.ld
$(FUNC_ORDER): $(ICACHE_POS) $(OBJS) profile/layout_pack.py
	@python3 profile/layout_pack.py $(ICACHE_POS) -o $@ --objdump $(N64_GCCPREFIX_TRIPLET)objdump --lib $(N64_LIBDIR)/libdragon.a --member-lib $(SDFX_NEWLIB_LIBDIR)/libc.a $(OBJS)
# The large variables and tables the same way, for the data cache
# (dcache_pos.txt, profile/data_pack.py).
DCACHE_POS ?= dcache_pos.txt
DATA_ORDER = $(BUILD_DIR)/data_order.ld
$(DATA_ORDER): $(DCACHE_POS) $(OBJS) profile/data_pack.py profile/layout_pack.py
	@python3 profile/data_pack.py $(DCACHE_POS) -o $@ --objdump $(N64_GCCPREFIX_TRIPLET)objdump --lib $(N64_LIBDIR)/libdragon.a $(OBJS)
CACHE_ORDER_PARTS = $(FUNC_ORDER) $(if $(filter 1,$(COMPACT)),compact_order.ld) data_order.ld $(DATA_ORDER)
$(BUILD_DIR)/cache_order.ld: $(CACHE_ORDER_PARTS)
	@mkdir -p $(dir $@)
	cat $^ > $@
ifneq ($(ICACHE_ORDER),)
$(BUILD_DIR)/snesrecomp_interp.elf: LDFLAGS += --section-ordering-file=$(abspath $(ICACHE_ORDER))
$(BUILD_DIR)/snesrecomp_interp.elf: $(ICACHE_ORDER)
endif

snesrecomp_interp.z64: $(BUILD_DIR)/snesrecomp_interp.dfs

# After linking, check that every function icache_order.ld places is at its
# planned address. One that outgrew its slot moves every function placed
# after it, and that build's timings are not comparable; the check names it.
# A warning by default; PLACEMENT_STRICT=1 stops the build (use it for builds
# that are measured or sent to hardware). To regenerate the layout see
# "Instruction-cache layout" in docs/n64/WORKLOG_2026-11.md.
PLACEMENT_STRICT ?= 0
ifneq ($(ICACHE_ORDER),)
snesrecomp_interp.z64: $(BUILD_DIR)/placement.check
$(BUILD_DIR)/placement.check: $(BUILD_DIR)/snesrecomp_interp.elf $(FUNC_ORDER)
	@python3 profile/check_placement.py $(BUILD_DIR)/snesrecomp_interp.map $(FUNC_ORDER) \
		|| { echo "*** WARNING: code placement shifted (see above) ***"; test "$(PLACEMENT_STRICT)" != 1; }
	@touch $@
endif

# Fail the build if any linked code touches a
# reserved FPU register outside SDFX_FPU_OWNERS (n64/fpu_reserve.mk).
snesrecomp_interp.z64: $(BUILD_DIR)/fpu_reserved.check
$(BUILD_DIR)/fpu_reserved.check: $(BUILD_DIR)/snesrecomp_interp.elf fpu_reserve.mk \
		../tools/n64/check_fpu_reserved.py
	@echo "    [FPUCHECK] $<"
	@python3 ../tools/n64/check_fpu_reserved.py --objdump $(N64_OBJDUMP) --shared \
		$<
	@touch $@

clean:
	rm -rf $(BUILD_DIR) snesrecomp_interp.z64

-include $(wildcard $(BUILD_DIR)/*.d $(BUILD_DIR)/runner/*.d $(BUILD_DIR)/runner/snes/*.d $(BUILD_DIR)/gen/*.d)

.PHONY: all clean
