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
	common_cpu_infra.c common_rtl.c widescreen.c recomp_hw.c framedump.c \
	state_dump.c host_paths.c rom_image_verify.c rom_identity.c sha1.c \
	crc32.c snapshot_guard.c sha256.c snes_overlay_draw.c snes_runahead.c \
	snes_rewind.c cpu_state.c rom_patch.c \
	generic_frame_driver.c beam_frame_driver.c beam_frame_driver_state.c blue_thread.c \
	cpu_trace.c audio_trace.c \
	ppu_dma_trace.c execution_mode.c mod_audio.c host_mesh.c cpu_fast_map.c \
	host_mesh_builder.c guarded_patch.c util.c \
	snes/apu.c snes/cart.c snes/cpu.c snes/dma.c snes/dsp.c snes/dsp_frontend.c snes/dsp1.c \
	snes/dsp1_hle.c snes/joypad.c snes/audio_shadow.c snes/dsp_shadow.c \
	snes/color_lut.c snes/ppu.c snes/hd_jobs.c snes/ppu_legacy.c snes/sa1.c \
	snes/sdd1.c snes/ws_shadow.c snes/snes.c snes/snes_other.c snes/spc.c \
	snes/superfx.c snes/interp816.c snes/interp816_main.c snes/interp_bridge.c \
	snes/cx4.c

HOST_SRCS = n64_host.c n64_save.c n64_platform.c n64_compat.c n64_stubs.c n64_ppu_desc.c \
	n64_ppu_build.c n64_ppu_draw.c red.c

OBJS = $(addprefix $(BUILD_DIR)/runner/,$(RUNNER_SRCS:.c=.o)) \
       $(addprefix $(BUILD_DIR)/,$(HOST_SRCS:.c=.o))

.DEFAULT_GOAL := all

# RSPDSP=1 (default): deferred S-DSP whose batches run on the RSP
# (n64/rspdsp), the C DSP covering what the RSP path does not.
RSPDSP ?= 1
ifeq ($(RSPDSP),1)
N64_CFLAGS += -DSNESRECOMP_APU_DEFER_DSP=1 -DSNESRECOMP_DSP_LAUNCH_HOOK=snesdsp_rsp_apu_launch \
	-DSNESRECOMP_DSP_JOIN_HOOK=snesdsp_rsp_apu_join -DSNESRECOMP_DSP_HOST_ASYNC=1 \
	-DN64_RSPDSP=1 -Irspdsp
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
# RSPDSP_BLOCKS=1: the S-DSP microcode takes BRR blocks and key-on starts
# from records the S-DSP front end makes inline with the SPC
# (runner/src/snes/dsp_frontend.c), not from ARAM (docs/n64/RED_DESIGN.md).
# (RSPDSP_STREAM, described below, implies it. Default on, owner decision
# 2026-12-04; 0 is the reference.)
RSPDSP_STREAM ?= 1
ifeq ($(RSPDSP_STREAM),1)
RSPDSP_BLOCKS := 1
endif
RSPDSP_BLOCKS ?= 0
ifeq ($(RSPDSP_BLOCKS),1)
N64_CFLAGS += -DRSPDSP_BLOCKS=1 -DSNESRECOMP_DSP_FRONTEND=1
N64_RSPASFLAGS += -DRSPDSP_BLOCKS=1
endif
# RSPDSP_ECHO_IN_PLACE=1 (needs RSPDSP_BLOCKS=1): the S-DSP owns its echo
# ring inside the live ARAM; SPC writes into lines it has still to touch are
# diverted to it, and there is no per-batch ARAM view (docs/n64/RED_DESIGN.md,
# "Echo in place").
RSPDSP_ECHO_IN_PLACE ?= 0
# RSPDSP_STREAM=1: the audio split (docs/n64/RED_DESIGN.md). The S-DSP on Red
# owns its state, runs from batches Blue posts and never joins, writes its
# audio to the ring Green plays from. Implies the two options above.
ifeq ($(RSPDSP_STREAM),1)
RSPDSP_ECHO_IN_PLACE := 1
N64_CFLAGS := $(filter-out -DSNESRECOMP_DSP_LAUNCH_HOOK=% -DSNESRECOMP_DSP_JOIN_HOOK=%,$(N64_CFLAGS))
N64_CFLAGS += -DSNESRECOMP_DSP_STREAM=1 -DSNESRECOMP_DSP_RECORDS=1
N64_RSPASFLAGS += -DRSPDSP_STREAM=1
# The voice-major variant (rspdsp/rsp_snesdsp_vm.S) runs the batches with
# voices untracked by pitch modulation; RSPDSP_VM=0 keeps the stopgap
# (such voices silenced) for comparison.
RSPDSP_VM ?= 1
# RSPDSP_PMOD_HLE=1: pitch modulation as HLE instead (rspdsp/rsp_snesdsp_ph.S:
# the previous voice's output of the previous sample; not bit-exact, the
# voice-major variant stays the LLE reference).
RSPDSP_PMOD_HLE ?= 0
ifeq ($(RSPDSP_VM),1)
N64_CFLAGS += -DRSPDSP_VM=1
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
endif
ifeq ($(RSPDSP_ECHO_IN_PLACE),1)
N64_CFLAGS += -DSNESRECOMP_ECHO_IN_PLACE=1
endif
# RSPDSP_PREP=1 (audio ownership step 2a): register writes are decoded on the
# RSP (rspdsp/rsp_snesdsp_prep.S, run on Red's ring just before each batch);
# 0 keeps the C decode (the reference; rspdsp/preptest compares the two).
RSPDSP_PREP ?= 0
ifeq ($(RSPDSP_PREP),1)
N64_CFLAGS += -DRSPDSP_PREP=1
OBJS += $(BUILD_DIR)/rsp_snesdsp_prep.o
$(BUILD_DIR)/rsp_snesdsp_prep.o: rspdsp/rsp_snesdsp_prep.S rspdsp/snesdsp_rsp_layout.h
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspdsp \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
endif
endif

# ROMPAGING=1: the cartridge reads the SNES ROM through a TLB-mapped window
# paged in from the N64 cartridge on demand (n64_platform_rom_window), so no
# copy of the ROM stays in RAM; ROMPAGE_SLOTS 8 KB slots (default 24 = 192 KB).
# Off by default until checked on hardware; 0 loads the whole ROM into RAM.
# With Tier 1 (TIER1=1, below) it is 1 by default: SMW's ROM does not fit
# whole beside Tier 1's code (owner decision 2026-12-17, Tier 1 the
# default on main).
# TIER1's default: 1 when there is a coverage record to make it from
# (owner decision 2026-12-17), else 0. T1COV=<dir> gives one; without it,
# for a cartridge Tier 1 takes (plain LoROM: tools/t1_romid.py), the build
# makes the record itself with the coverage explorer (tools/n64/coverage,
# docs/n64/COVERAGE_RECOVERY.md) the first time, T1COVSECS seconds of it,
# and keeps it in T1COVCACHE under the ROM's hash, outside the repository
# (it is made from the ROM). Owner direction 2026-12-17.
T1COVSECS ?= 900
T1COVCACHE ?= $(HOME)/.cache/superduperfx/coverage
T1COV ?=
T1COV_AUTO :=
ifeq ($(T1COV),)
ifneq ($(ROM),)
T1ROMID := $(shell python3 tools/t1_romid.py "$(ROM)" 2>/dev/null)
ifneq ($(T1ROMID),)
T1COV := $(T1COVCACHE)/$(T1ROMID)
T1COV_AUTO := 1
endif
endif
endif
# COMPACT=1: the compact interpreter runs the whole game: no Tier 1 and no
# translated code (SNESRECOMP_COMPACT, compact816.inc; docs/n64/CODE_SIZE.md).
# An experiment; 0 is the reference.
COMPACT ?= 0
ifeq ($(COMPACT),1)
ifeq ($(TIER1),1)
$(error COMPACT=1 runs the whole game on the compact interpreter: leave TIER1 out)
endif
TIER1 := 0
endif
TIER1 ?= $(if $(T1COV),1,0)
ifneq ($(filter 1,$(TIER1) $(COMPACT)),)
ROMPAGING ?= 1
endif
ROMPAGING ?= 0
ROMPAGE_SLOTS ?= 24
ifeq ($(ROMPAGING),1)
N64_CFLAGS += -DN64_ROM_PAGING=1 -DN64_ROM_PAGE_SLOTS=$(ROMPAGE_SLOTS)
endif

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

# FEPARK=1 (with FEDEFER=1): the S-DSP front end parks silent voices (a voice
# in release at envelope 0 is not stepped through its sample's blocks until
# its next key on; runner/src/snes/dsp_frontend.h, "Parked voices"). Exact.
# Only while the front end runs late, since that is when stores are watched.
# 0: every voice is stepped, the reference. Default since 2026-12-23 (owner).
FEPARK ?= 1
N64_CFLAGS += -DSNESRECOMP_FE_PARK=$(FEPARK)
# FEDEFER=1: the S-DSP front end runs late, once a batch, from the log of
# register writes, and a store to sound RAM brings it up to date only where
# a voice may read (runner/src/snes/apu.c, "The front end run late"). 0: it
# is at the SPC's time at every store and register write, the reference.
# Default since 2026-12-23 (owner).
FEDEFER ?= 1
# SPCIO=1: with the sound driver as C (SPCDRV=1), its accesses to the S-DSP's
# registers and the ports bring SPC time up to date only where they can tell
# (runner/src/snes/spc_hle.inc, spc_hle_write_free, spc_hle_read_free). Exact.
# 0: every access does, the reference. Default since 2026-12-23 (owner).
SPCIO ?= 1
N64_CFLAGS += -DSNESRECOMP_SPC_IO=$(SPCIO)
N64_CFLAGS += -DSNESRECOMP_FE_DEFER=$(FEDEFER)
ifeq ($(FEPARK)$(FEDEFER),10)
$(warning FEPARK=1 parks no voice without FEDEFER=1)
endif

# APUTIME=1: log the time spent in SPC catch-ups per frame ("[aputime]"),
# which other code's layout disturbs less than the frame's run time.
APUTIME ?= 0
ifeq ($(APUTIME),1)
N64_CFLAGS += -DSNESRECOMP_APU_TIME
endif

# SPCHLE=<description>: the game's sound driver runs as C in place of the
# SPC700 (runner/src/snes/spc_hle.inc). The C is generated here from ROM
# and a description of the driver (tools/n64/spc_hle/*.json). Unset: the
# SPC700, the reference.
# TIER1=1 (docs/n64/TIER1_C.md step 2; on main not yet usable: Tier 1 keeps
# no time, "Tier 1 on main" there): the game's Tier 1,
# C made from the ROM and its coverage runs at build time by the host tool
# tools/n64/t1/t1gen, runs where translated code would, before it
# (SNESRECOMP_TIER1, runner/src/snes/t1_bind.inc). T1COV is the directory
# with the coverage runs' cov.bin, and facts.bin and sites.txt if made.
# The C is written into the build directory only: it is the game's code.
# 0 is the reference.
ifeq ($(TIER1),1)
T1OPT ?= 0xff
# T1KEEP: the hottest functions written, in thousandths of the coverage runs'
# region entries (t1gen KEEP; 1000: all). The rest is the JIT's: all of SMW's
# or JM2's covered code does not fit beside the runtime in 8 MB, nor SMW's
# at 999 (its ROM is loaded whole).
# (main, without HLEDRAFT=1: 990 with T1OOL=1 and 64 KB stacks, owner
# decision 2026-12-18; at 990 without them JM2 had 484 KB left at start, too
# little for its first frames. docs/n64/TIER1_C.md, "Why the code cache is
# slower on main".)
T1KEEP ?= 990
# T1OOL=1: Tier 1's general reads and writes call one shared copy of the
# fast path instead of inlining it at each access (SNESRECOMP_T1_OOL,
# t1_bind.inc): smaller code. On main the default (owner decision
# 2026-12-18), so that 99% fits; on the draft a trial, off. 0 is the
# reference.
ifeq ($(HLEDRAFT),1)
T1OOL ?= 0
else
T1OOL ?= 1
endif
N64_CFLAGS += -DSNESRECOMP_T1_OOL=$(T1OOL)
# T1OS=1: Tier 1's generated functions compiled with -Os
# (SNESRECOMP_T1_OS, t1_bind.inc; docs/n64/CODE_SIZE.md). 0 is the reference.
T1OS ?= 0
N64_CFLAGS += -DSNESRECOMP_T1_OS=$(T1OS)
# T1RUN=n: Tier 1 tests the time once a run of instructions that costs at
# most n master clocks (t1c.c, T1Plan; t1gen T1_RUN), not at each one.
# 0 is the reference.
T1RUN ?= 0
HOSTCC ?= gcc
T1SRC = ../tools/n64/t1
N64_CFLAGS += -DSNESRECOMP_TIER1=1 -I$(BUILD_DIR)/t1
$(BUILD_DIR)/t1/t1gen: $(wildcard $(T1SRC)/*.c $(T1SRC)/*.h $(T1SRC)/*.inc) $(RUNNER)/snes/lift816.c $(RUNNER)/snes/lift816.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -O2 -I$(RUNNER)/snes -I$(RUNNER) -I$(T1SRC) -o $@ $(T1SRC)/t1gen.c $(T1SRC)/t1prog.c $(T1SRC)/t1c.c \
		$(T1SRC)/t1opt.c $(RUNNER)/snes/lift816.c $(RUNNER)/snes/interp816.c
$(BUILD_DIR)/t1/t1_game.c: $(BUILD_DIR)/t1/t1gen $(ROM) $(T1COV)/cov.bin
	@test -n "$(T1COV)" || { echo "TIER1=1: set T1COV=/path/to/coverage (cov.bin, facts.bin, sites.txt)"; exit 1; }
	$(if $(filter 1,$(HLEDRAFT)),,T1_MASTER=1 T1_RUN=$(T1RUN) )$(if $(filter 1,$(T1FAR)),T1_FAR=1 )$(BUILD_DIR)/t1/t1gen $(ROM) $(T1COV)/cov.bin $(if $(wildcard $(T1COV)/facts.bin),$(T1COV)/facts.bin,-) \
		$(if $(wildcard $(T1COV)/sites.txt),$(T1COV)/sites.txt,-) $@ $(T1OPT) $(T1KEEP) $(BUILD_DIR)/t1/t1_cold.c $(T1UNIT)
$(BUILD_DIR)/t1/t1_cold.c: $(BUILD_DIR)/t1/t1_game.c ;
# (only when the record is missing: with one there, neither the explorer nor
# the Z3 it links is needed, and a build does not make them)
ifeq ($(T1COV_AUTO)$(wildcard $(T1COV)/cov.bin),1)
# (the coverage explorer, built here from the runner's cores, and its record
# made into a temporary directory first, so that an interrupted run leaves
# none)
COVSRC = ../tools/n64/coverage
COVCF = -O2 -Wall -Wno-unused-function -Wno-misleading-indentation -I$(RUNNER)/snes -I$(RUNNER)
# The explorer's concolic frontier (its default; owner decision 2026-12-17)
# solves conditions wider than three bytes with Z3 (third_party/z3, its
# SUPERDUPERFX.md): built once, about 18 minutes on four cores, into
# Z3CACHE outside the build directory, so make clean keeps it. Without
# cmake the explorer is built without Z3 (those conditions go unsolved).
Z3CACHE ?= $(HOME)/.cache/superduperfx/z3-4.16.0
Z3_CMAKE := $(shell command -v cmake 2>/dev/null)
ifneq ($(Z3_CMAKE),)
COVZ3LIB = $(Z3CACHE)/libz3.a
COVZ3F = -DCOV_Z3 -I../third_party/z3/src/api
COVZ3L = $(COVZ3LIB) -lstdc++ -lpthread
$(COVZ3LIB):
	@echo "    [Z3] building third_party/z3 once into $(Z3CACHE) (about 18 minutes)"
	@mkdir -p $(Z3CACHE)
	cmake -S ../third_party/z3 -B $(Z3CACHE)/build $(if $(shell command -v ninja 2>/dev/null),-G Ninja) -DCMAKE_BUILD_TYPE=Release \
		-DZ3_BUILD_LIBZ3_SHARED=OFF -DZ3_BUILD_EXECUTABLE=OFF -DZ3_BUILD_TEST_EXECUTABLES=OFF -DZ3_ENABLE_EXAMPLE_TARGETS=OFF > $(Z3CACHE)/configure.log
	cmake --build $(Z3CACHE)/build --target libz3 -j $(shell nproc) > $(Z3CACHE)/build.log
	cp $(Z3CACHE)/build/libz3.a $@
else
$(warning cmake not found: the coverage explorer is built without Z3)
endif
$(BUILD_DIR)/cov/cov: $(COVSRC)/cov.c $(COVSRC)/conc.inc $(COVSRC)/tables.h $(RUNNER)/snes/interp816.c $(RUNNER)/snes/spc.c $(RUNNER)/snes/dsp.c $(RUNNER)/snes/lift816.c $(COVZ3LIB)
	@mkdir -p $(dir $@)
	$(HOSTCC) $(COVCF) $(COVZ3F) -w -o $@ $(COVSRC)/cov.c $(RUNNER)/snes/interp816.c $(RUNNER)/snes/spc.c $(RUNNER)/snes/dsp.c $(RUNNER)/snes/lift816.c \
		$(RUNNER)/snes/dsp_shadow.c $(RUNNER)/snes/audio_shadow.c $(RUNNER)/audio_trace.c -lm $(COVZ3L)
$(T1COV)/cov.bin: | $(BUILD_DIR)/cov/cov
	@echo "    [COV] the coverage explorer on $(notdir $(ROM)), $(T1COVSECS) s (once; kept in $(T1COV))"
	@rm -rf $(T1COV).tmp && mkdir -p $(T1COV).tmp
	$(BUILD_DIR)/cov/cov "$(ROM)" $(T1COV).tmp $(T1COVSECS) > $(T1COV).tmp/stdout.txt 2>&1
	@rm -rf $(T1COV) && mv $(T1COV).tmp $(T1COV)
endif
$(BUILD_DIR)/runner/snes/interp_bridge.o: $(BUILD_DIR)/t1/t1_game.c $(RUNNER)/snes/t1_bind.inc
# T1COLD=1 (default; owner direction 2026-12-14): the covered code T1KEEP
# leaves out of RAM is optimized and compiled all the same, into
# $(BUILD_DIR)/t1/t1_cold.o: interp_bridge.c compiled a second time with that
# code alone (T1_COLD_UNIT, t1_bind.inc), in load units of T1UNIT 65816
# instructions at most, a section each (1, the default: a function a unit;
# units of 400 made the cache swap 42 KB neighbourhoods for a few
# instructions each, and measured slower). The object is not linked:
# tools/n64/pack_t1_cold.py links each unit against the program into
# rom:/t1c.pack. T1CACHE (KB; 0: none, the reference) is the code cache in
# RAM that loads the units as their code is reached (SNESRECOMP_T1_CACHE,
# t1_bind.inc; docs/n64/TIER1_C.md, "The code cache"). 256 is the default
# by owner decision 2026-12-14, although it measured slower on SMW and
# Pitfall (units come and go every frame): it is how the left-out code is
# to run, and it grows when RAM allows. With 0 the pack is not read and the
# program runs as with T1COLD=0, which skips the compile. On main (without
# HLEDRAFT=1) both were 0 by owner decision 2026-12-17 (the cache measured
# slower at T1KEEP=950); with T1KEEP=990, T1OOL=1 and far calls they are 1
# and 256 by owner decision 2026-12-18 (docs/n64/TIER1_C.md).
# T1CWAIT=1 (a test's) waits for a unit instead of leaving its code to the
# JIT meanwhile.
T1COLD ?= 1
T1CACHE ?= 256
T1UNIT ?= 1
T1CWAIT ?= 0
# T1FAR=1 (a trial, 2026-12-18; with T1COLD=1): a call or jump from Tier 1's
# C to a function left out of RAM, or in another load unit, looks it up
# (t1_far, t1_bind.inc) and calls it if it is in RAM, where with 0 it leaves
# to the lean loop. On main the default (owner decision 2026-12-18); on the
# draft a trial, off. 0 is the reference.
ifeq ($(HLEDRAFT),1)
T1FAR ?= 0
else
T1FAR ?= 1
endif
N64_CFLAGS += -DSNESRECOMP_T1_CACHE=$(T1CACHE) -DSNESRECOMP_T1_CACHE_WAIT=$(T1CWAIT)
ifeq ($(T1COLD),1)
# (after the program is linked: the unit needs what the build makes first.
# No jump tables: a unit is its code alone. No -fipa-ra: its calls reach the
# program's copies of the runtime's static functions, not the ones compiled
# beside it, so only the ABI says what they keep; and no clones of them, for
# the same reason.)
$(BUILD_DIR)/t1/t1_cold.o: $(RUNNER)/snes/interp_bridge.c $(RUNNER)/snes/t1_bind.inc $(BUILD_DIR)/t1/t1_cold.c | $(BUILD_DIR)/snesrecomp_interp.elf
	@echo "    [CC] $< (the Tier 1 code left out of RAM)"
	$(N64_CC) -c $(CFLAGS) $(N64_CFLAGS) $(RUNTIME_RENAMES) -DT1_COLD_UNIT=1 -fno-jump-tables -fno-ipa-ra -fno-ipa-cp -fno-ipa-sra -fno-partial-inlining -o $@ $<
$(BUILD_DIR)/filesystem/t1c.pack: $(BUILD_DIR)/snesrecomp_interp.elf $(BUILD_DIR)/t1/t1_cold.o ../tools/n64/pack_t1_cold.py
	@mkdir -p $(dir $@)
	python3 ../tools/n64/pack_t1_cold.py $(BUILD_DIR)/snesrecomp_interp.elf $(BUILD_DIR)/t1/t1_cold.o $@
$(BUILD_DIR)/snesrecomp_interp.dfs: $(BUILD_DIR)/filesystem/t1c.pack
endif
endif

SPCHLE ?=
# SPCDRV=1: the sound driver as C, made through Tier 1's IR with all its
# passes (docs/n64/SPC_LIFT_IR.md), from the coverage explorer's record of
# the driver: SPCCOV=<its output directory> (default: T1COV) holding
# spc_cov.bin. The description is made from that record
# (tools/n64/spc_hle/auto.py). The C keeps the SPC700's cycle count: SPC
# time is brought up to each I/O access, call and exit (spcir), and a pass
# stops at an I/O access where the catch-up ends (spc_hle.inc). The default
# (owner decisions 2026-12-23 and 2026-12-25), with FESKIP=1 and SPCPLAIN=1;
# 0: the SPC700 (the translator, SPCDBT=1), the reference. Without the record,
# or if no description comes of it, the SPC700 too (with SPCINT=0).
SPCDRV_ASKED := $(filter-out undefined default file,$(origin SPCDRV))
SPCDRV ?= 1
# SPCINT=1 (with SPCDRV=1): the sound driver's own bytes are interpreted from
# sound RAM (runner/src/snes/spc_int_core.S, in assembly, and spc_int.c for
# the rest), exact all the same, whatever driver is there: its main loop is
# found as it runs (spc_hle.inc), and no description or record is needed.
# docs/n64/CODE_SIZE.md, "The sound driver interpreted". The default (owner
# decision 2026-12-30). 0: the C made from the description below.
ifeq ($(origin SPCINT),undefined)
SPCINT := $(if $(filter 1,$(SPCDRV)),$(if $(SPCHLE)$(filter 0,$(SPCPLAIN))$(filter 0,$(FEVARS))$(filter 0,$(FEPARK)),0,1),0)
endif
# SPCLEARN=1 (with SPCINT=1): the interpreter finds the driver's variables as
# it runs (docs/n64/CODE_SIZE.md, "The driver's variables learned"): the build
# makes no list of them, and the interpreter build (COMPACT=1) needs no
# coverage record and does not run the explorer. The default with SPCINT=1
# (owner decision 2026-12-30). 0: the list made from the record (SPCCOV).
SPCLEARN ?= $(if $(filter 1,$(SPCINT)),1,0)
ifeq ($(SPCLEARN)$(if $(filter 1,$(SPCINT)),1),1)
$(error SPCLEARN=1 needs SPCINT=1)
endif
ifeq ($(SPCLEARN),1)
N64_CFLAGS += -DSNESRECOMP_SPC_LEARN=1
endif
SPCCOV ?= $(T1COV)
ifeq ($(SPCHLE)$(SPCDRV),1)
# (The record is looked for as this file is read, and the first build of a
# game makes it: then it is made first, and make reads this file again, as it
# does whenever a file it includes was made.)
ifeq ($(if $(filter 1,$(SPCLEARN)),,$(T1COV_AUTO)$(wildcard $(SPCCOV)/spc_cov.bin)$(filter clean,$(MAKECMDGOALS))),1)
-include $(BUILD_DIR)/spc_cov.mk
$(BUILD_DIR)/spc_cov.mk: $(T1COV)/cov.bin
	@mkdir -p $(dir $@); echo "# ($(T1COV)/spc_cov.bin is there)" > $@
endif
ifneq ($(if $(filter 1,$(SPCINT)),,$(wildcard $(SPCCOV)/spc_cov.bin)),)
SPCHLE_IMAGE := $(shell mkdir -p $(BUILD_DIR) && python3 ../tools/n64/spc_hle/auto.py $(SPCCOV) auto_drv $(BUILD_DIR)/spc_auto.json.new | tail -1 && { cmp -s $(BUILD_DIR)/spc_auto.json.new $(BUILD_DIR)/spc_auto.json || cp $(BUILD_DIR)/spc_auto.json.new $(BUILD_DIR)/spc_auto.json; rm -f $(BUILD_DIR)/spc_auto.json.new; })
ifneq ($(SPCHLE_IMAGE),)
SPCHLE := $(BUILD_DIR)/spc_auto.json
SPCIR ?= 15
SPCHLE_COV ?= $(SPCCOV)/spc_cov.bin
else ifneq ($(SPCDRV_ASKED),)
$(error the sound driver's description could not be made from $(SPCCOV) (tools/n64/spc_hle/auto.py); SPCDRV=0 builds without it)
else
$(warning the sound driver runs on the SPC700, not as C: no description of it could be made from $(SPCCOV) (tools/n64/spc_hle/auto.py))
endif
endif
endif
ifeq ($(SPCINT),1)
OBJS += $(BUILD_DIR)/runner/snes/spc_int.o $(BUILD_DIR)/runner/snes/spc_int_core.o
N64_CFLAGS += -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_INT=1
else ifneq ($(SPCHLE),)
SPCHLE_NAME := $(shell python3 -c "import json,sys;print(json.load(open(sys.argv[1]))['name'])" $(SPCHLE))
N64_CFLAGS += -DSNESRECOMP_SPC_HLE=1 -DSNESRECOMP_SPC_HLE_DRIVER=$(SPCHLE_NAME)
OBJS += $(BUILD_DIR)/spc_hle_driver.o
# SPCHLE_IMAGE=<sound RAM image, .bin>: the C is made from that image (a
# description made by tools/n64/spc_hle/auto.py), not from the ROM's upload.
SPCHLE_IMAGE ?=
# SPCIR=<passes>: the C is written by tools/n64/spc_hle/spcir through Tier
# 1's IR (docs/n64/SPC_LIFT_IR.md; 0: no passes, 15: all). Empty
# (spc2c.py's own generator) is the reference, and what an explicit SPCHLE=
# gets unless SPCIR is given. SPCHLE_COV=<spc_cov.bin>: the
# coverage explorer's record of the driver, for the layout pass.
SPCHLE_COV ?=
comma := ,
SPCIR ?=
$(BUILD_DIR)/spc_hle_driver.c: $(SPCHLE) $(ROM) $(SPCHLE_IMAGE) ../tools/n64/spc_hle/spc2c.py $(if $(SPCIR),$(BUILD_DIR)/spcir)
	@mkdir -p $(dir $@)
	$(if $(SPCIR),SPCIR_TOOL=$(BUILD_DIR)/spcir) python3 ../tools/n64/spc_hle/spc2c.py $(if $(SPCIR),--ir=$(SPCIR)$(if $(SPCHLE_COV),$(comma)$(SPCHLE_COV))) $(if $(SPCHLE_IMAGE),$(SPCHLE_IMAGE),$(ROM)) $(SPCHLE) $@
$(BUILD_DIR)/spc_hle_driver.o: $(BUILD_DIR)/spc_hle_driver.c
	$(CC) -c $(CFLAGS) -O2 -o $@ $<
endif

# The lifter of the sound driver (docs/n64/SPC_LIFT_IR.md).
SPCIR_SRC = ../tools/n64/spc_hle/spcir.c ../tools/n64/spc_hle/liftspc.c ../tools/n64/t1/t1opt.c
$(BUILD_DIR)/spcir: $(SPCIR_SRC) ../tools/n64/spc_hle/liftspc.h ../tools/n64/t1/t1opt.h $(RUNNER)/snes/lift816.h
	@mkdir -p $(dir $@)
	$(or $(HOSTCC),gcc) -O2 -I$(RUNNER)/snes -I../tools/n64/t1 -o $@ $(SPCIR_SRC)

# FEVARS=1 (with FEPARK=1): no voice is parked on a page that holds the sound
# driver's variables, which the driver's stores would end at once (Pitfall's
# unused voices "play" them; docs/n64/DSP_FRONT_END.md). The pages are read
# here from the driver's code: the lifter's record of its stores at fixed
# addresses, from the coverage explorer's record (SPCCOV); for either
# driver, the C or the SPC700's. Without the record, or where the driver
# cannot be lifted, the table is empty and the front end only counts the
# parks that stores end. 0: no table, the reference.
# (With SPCLEARN=1 the table is filled as the driver runs.)
FEVARS ?= $(if $(filter 1,$(FEPARK)),$(if $(SPCCOV)$(filter 1,$(SPCINT)),1,0),0)
# FESKIP=1 (with FEVARS=1; not exact; faster only with SPCDRV=1): a
# silent voice whose sample would end by the value of one of those variables
# is not read at all ("Skipped voices", runner/src/snes/dsp_frontend.h). Its
# ENDX bit differs from the S-DSP's; a silent voice on a real sample stays
# exact. 0: every silent voice exact, the reference. The default with the
# lifted driver (owner decision 2026-12-25).
SPC_LIFTED := $(if $(filter 1,$(SPCINT)),1,$(if $(SPCHLE),$(if $(SPCIR),1)))
FESKIP ?= $(if $(SPC_LIFTED),$(FEVARS),0)
N64_CFLAGS += -DSNESRECOMP_FE_SKIP=$(FESKIP)
# SPCPLAIN=1 (with SPCDRV=1, SPCIR= and FEVARS=1): the lifted driver stores
# to its own variables with a plain memory write for as long as no voice and
# no echo can come to one of them (exact; "The driver owns its variables",
# docs/n64/DSP_FRONT_END.md). 0: every store asks, the
# reference. 2: plain, and each asks all the same (a check).
SPCPLAIN ?= $(if $(SPC_LIFTED),$(FEVARS),0)
N64_CFLAGS += -DSNESRECOMP_SPC_PLAIN=$(SPCPLAIN)
# SPCRUN=1 (with SPCPLAIN=1): those stores do not wait for the sample edges
# before them either: a pass of the driver runs on to the next access that can
# tell (exact; SNESRECOMP_SPC_RUN, spc_hle.h). The default with SPCPLAIN
# (owner decision 2026-12-29). 0: every store waits, the reference.
SPCRUN ?= $(if $(filter 0,$(SPCPLAIN)),0,1)
N64_CFLAGS += -DSNESRECOMP_SPC_RUN=$(SPCRUN)
ifeq ($(SPCINT)$(filter 0,$(SPCPLAIN)),10)
$(error SPCINT=1 needs SPCPLAIN=1)
endif
ifeq ($(FESKIP)$(FEVARS),10)
$(warning FESKIP=1 skips no voice without FEVARS=1)
endif
ifeq ($(FEVARS)$(SPCLEARN),11)
N64_CFLAGS += -DSNESRECOMP_FE_VAR_PAGES=1
else ifeq ($(FEVARS),1)
N64_CFLAGS += -DSNESRECOMP_FE_VAR_PAGES=1
OBJS += $(BUILD_DIR)/spc_var_pages.o
$(BUILD_DIR)/spc_var_pages.c: $(if $(filter 1,$(TIER1)),$(T1COV)/cov.bin) $(wildcard $(SPCCOV)/spc_cov.bin) $(BUILD_DIR)/spcir ../tools/n64/spc_hle/spc2c.py ../tools/n64/spc_hle/auto.py
	@mkdir -p $(dir $@)
	@img=$$(python3 ../tools/n64/spc_hle/auto.py $(SPCCOV) auto_drv $@.json 2>/dev/null | tail -1); \
	if [ -n "$$img" ] && SPCIR_TOOL=$(BUILD_DIR)/spcir python3 ../tools/n64/spc_hle/spc2c.py --ir=pages "$$img" $@.json $@.tmp; then :; \
	else echo "    [SPCVARS] no table of the sound driver's variables (no record in $(SPCCOV), or not lifted)"; \
		{ echo '#include <stdint.h>'; echo 'const uint8_t g_spc_var_pages[32] = { 0 };'; \
		echo 'const uint16_t g_spc_vars[1] = { 0 };'; echo 'const uint32_t g_spc_vars_n = 0;'; } > $@.tmp; fi; mv $@.tmp $@
$(BUILD_DIR)/spc_var_pages.o: $(BUILD_DIR)/spc_var_pages.c
	$(CC) -c $(CFLAGS) -O2 -o $@ $<
endif

# SPCDBT=1: SPC700 code translated to MIPS at run time (src/spc_dbt.c).
# Default on (owner decision 2026-12-04); 0 is the reference, the SPC
# interpreter.
SPCDBT ?= 1
ifeq ($(SPCDBT),1)
N64_CFLAGS += -DSNESRECOMP_SPC_DBT=1
OBJS += $(BUILD_DIR)/spc_dbt.o
endif
# SPCPORT=1 (with SPCDBT=1): translated SPC code reads a CPU port ($F4-$F7)
# at a fixed address with a load instead of a call into the runtime
# (SNESRECOMP_SPC_PORT_INLINE, src/spc_dbt.c; step 8b/8c). Default on from
# 2026-12-04; 0 is the reference.
SPCPORT ?= 1
N64_CFLAGS += -DSNESRECOMP_SPC_PORT_INLINE=$(SPCPORT)
# SPCDBT_TEST=1 (with SPCDBT=1): the ROM runs the translator's differential
# test (src/spc_dbt_test.c: random SPC programs, translated against
# interpreted) and prints the result instead of starting the game.
SPCDBT_TEST ?= 0
ifeq ($(SPCDBT_TEST),1)
N64_CFLAGS += -DN64_SPC_DBT_TEST
OBJS += $(BUILD_DIR)/spc_dbt_test.o
endif

# SCENE=1: the scene builder (docs/n64/PPU_DESIGN.md step 4): main-screen
# BG layers drawn from the tile cache (n64/rsptile) as texture rectangles.
# Needs RSPBG=1 (the VRAM snapshot) and the frame description.
# Default on (owner decision 2026-12-04); 0 is the reference.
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
# SCENE_RSP=1 (with SCENE=1): the RSP emits the tile rectangles (rsp_scene.S);
# SCENE_RSP=0 issues them from the CPU (the reference).
SCENE_RSP ?= 1
ifeq ($(SCENE_RSP),1)
N64_CFLAGS += -DN64PPU_SCENE_RSP=1
OBJS += $(BUILD_DIR)/rsptile/scene_rsp.o $(BUILD_DIR)/rsp_scene.o
$(BUILD_DIR)/rsptile/scene_rsp.o: rsptile/scene_rsp.h rsptile/scene_layout.h
$(BUILD_DIR)/rsp_scene.o: rsptile/rsp_scene.S rsptile/scene_layout.h
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rsptile \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
endif
endif

N64_CFLAGS += -Iinclude -I$(RUNNER) -I$(RUNNER)/snes -I$(RUNNER)/desktop \
	-include include/n64_compat.h \
	-DSNESRECOMP_TRACE=0 \
	-DSNESRECOMP_EXECUTION_DEFAULT_MODE=SNESRECOMP_EXECUTION_MODE_OFF \
	-Wno-error -Wno-unused-parameter -Wno-unused-variable \
	-Wno-unused-function -Wno-sign-compare -Wno-unused-but-set-variable
N64_CFLAGS += -O2
# BLUE=1 (default): the 65816 runs on the Blue thread (runner/src/blue_thread.c),
# Green (the frame driver and the rest) on the main stack; the 65816 pauses at
# deadlines instead of unwinding. BLUE=0 runs everything on one stack.
BLUE ?= 1
# CPUFPU=1 (default): the 65816 registers A..P live in reserved FPU
# registers (runner/src/cpu_regs.h); CPUFPU=0 keeps them in g_cpu.
CPUFPU ?= 1
N64_CFLAGS += -DSNESRECOMP_CPU_REGS_FPU=$(CPUFPU)
# INTERPREGS=1: the main CPU's interpreter core and the bridge keep the
# 65816 registers in those FPU registers too (runner/src/snes/interp816_main.c).
# The main core takes the struct core's place in the I-cache order; the
# struct core, which only coprocessors then call, goes to plain .text.
# JIT816=1: the 65816 JIT (runner/src/snes/jit816.inc). It runs inside the lean
# interpreter loop and uses the registers of INTERPREGS=1, so it turns both on.
# Default on (owner decision 2026-12-04); 0 is the reference, the interpreter.
JIT816 ?= 1
ifeq ($(JIT816),1)
INTERPREGS := 1
N64_CFLAGS += -DSNESRECOMP_JIT816=1 -DSNESRECOMP_INTERP_BURST=2
# BEAMSPARSE=1: the beam's next event is an IRQ latch or the start of line
# 225, not every half line (SNESRECOMP_BEAM_SPARSE_EVENTS, snes.c); 0 is the reference.
# Default since 2026-12-01 (owner), with PORTKEEP.
BEAMSPARSE ?= 1
N64_CFLAGS += -DSNESRECOMP_BEAM_SPARSE_EVENTS=$(BEAMSPARSE)
# PORTKEEP=1: a replayed port poll keeps the beam's cached next event
# (SNESRECOMP_PORT_REPLAY_KEEP_EVENT, interp_bridge.c); 0 is the reference.
PORTKEEP ?= 1
N64_CFLAGS += -DSNESRECOMP_PORT_REPLAY_KEEP_EVENT=$(PORTKEEP)
# JITLINE=1: the refresh pause is not an event for translated code; it is
# put in the clock where the clock is looked at (SNESRECOMP_JIT_LAZY_REFRESH,
# interp_bridge.c; step 1b's first part). 0 is the reference.
# On by default by owner decision of 2026-12-03.
JITLINE ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_LAZY_REFRESH=$(JITLINE)
# JITBT: a block's time tested on the way in (SNESRECOMP_JIT_BLOCK_TIME,
# jit816.inc; step 1b's second and third parts). 1: the test; 2: and
# instructions that cannot reach C drop their own. 0 is the reference.
# 2 by default by owner decision of 2026-12-03.
JITBT ?= 2
N64_CFLAGS += -DSNESRECOMP_JIT_BLOCK_TIME=$(JITBT)
# JITDEAD=1: a flag an instruction writes is not computed when nothing can
# read it before it is written again, inside a run of instructions that
# cannot leave the block (SNESRECOMP_JIT_DEAD_FLAGS, jit816.inc; step 4).
# Needs JITBT=2. 0 is the reference. On by default (2026-12-03: the owner's
# rule that the proper structure is the default once it is shown exact).
JITDEAD ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_DEAD_FLAGS=$(JITDEAD)
# PORTNOWALK=1: a sound port's read does not walk the beam to now first
# (SNESRECOMP_PORT_READ_NO_WALK, interp_bridge.c); 0 is the reference.
# On by default by owner decision, 2026-12-02 (exact on the torture ROM and the three games;
# Pitfall loading 228, 226 -> 208, 208 and 222, 265 -> 203, 242 ms a frame, play level).
PORTNOWALK ?= 1
N64_CFLAGS += -DSNESRECOMP_PORT_READ_NO_WALK=$(PORTNOWALK)
# JITCHAIN=1: translated blocks jump to the next block at a forward exit
# when no event is due (docs/n64/CPU_REDESIGN.md step 1a); 0 is the reference.
# On by default by owner decision, 2026-12-01.
JITCHAIN ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_CHAIN=$(JITCHAIN)
# JITBACK=1 (with JITCHAIN=1): exits that are not forward chain too, under
# the lean loop's progress rule. 0 is the reference. On by default by owner
# decision, 2026-12-01 (exact on the torture ROM and the three games).
JITBACK ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_CHAIN_BACK=$(JITBACK)
# JITXFER=1 (with JITCHAIN=1): a block's call, jump or return leaves through
# the chaining code too, not straight back to the lean loop
# (SNESRECOMP_JIT_CHAIN_XFER, jit816.inc). 0 is the reference. On by
# default in the HLE draft (2026-12-10, the owner's rule of 2026-12-03: exact on
# the torture ROM and the three games; run time SMW -132, JM2 -329, Pitfall
# -893 us a frame); other builds not timed, so 0 there.
# (on main too: owner decision 2026-12-17, docs/n64/BACKPORT.md; 0 is the reference)
JITXFER ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_CHAIN_XFER=$(JITXFER)
# JITXSH=1 (HLE draft, with JITXFER=1): calls and returns jump to shared
# routines with their constants in the block, not forty words inline
# (SNESRECOMP_JIT_XFER_SHARED, jit816.inc). 0 is the reference. On by default
# in the draft (2026-12-10, owner's rule of 2026-12-03: equal on the three games
# and the I/O torture ROM in the draft; SMW's translated code 235,000 -> 189,000
# words; run time SMW -1,172, JM2 -90, Pitfall -120 us a frame).
ifeq ($(HLEDRAFT)$(JITXFER),11)
JITXSH ?= 1
else
JITXSH ?= 0
endif
N64_CFLAGS += -DSNESRECOMP_JIT_XFER_SHARED=$(JITXSH)
# JITCCONT=1 (HLE draft, with JITXFER): a block goes on past JSR and JSL
# with what the call returns to (SNESRECOMP_JIT_CALL_CONT, jit816.inc). On
# in the draft with JITXFER; 0 is the reference.
ifeq ($(HLEDRAFT)$(JITXFER),11)
JITCCONT ?= 1
else
JITCCONT ?= 0
endif
N64_CFLAGS += -DSNESRECOMP_JIT_CALL_CONT=$(JITCCONT)
# JITIND=1 (HLE draft, with JITXFER): JSR (a,X), JMP (a), JMP (a,X), JML [a]
# translated (SNESRECOMP_JIT_INDIRECT, jit816.inc). On in the draft with
# JITXFER; 0 is the reference.
ifeq ($(HLEDRAFT)$(JITXFER),11)
JITIND ?= 1
else
JITIND ?= 0
endif
N64_CFLAGS += -DSNESRECOMP_JIT_INDIRECT=$(JITIND)
# JITBLEAN=1 (HLE draft): a forward branch is the flag's test and one MIPS
# branch (SNESRECOMP_JIT_BRANCH_LEAN, jit816.inc). On in the draft; 0 is the
# reference.
ifeq ($(HLEDRAFT),1)
JITBLEAN ?= 1
else
JITBLEAN ?= 0
endif
N64_CFLAGS += -DSNESRECOMP_JIT_BRANCH_LEAN=$(JITBLEAN)
# JITSRUN=1 (HLE draft): the step count added once per straight run instead
# of after every instruction (SNESRECOMP_JIT_STEP_RUN, jit816.inc;
# docs/n64/CPU_REGISTERS.md R3). On in the draft (with JITBLEAN); 0 is the
# reference.
ifeq ($(HLEDRAFT)$(JITBLEAN),11)
JITSRUN ?= 1
else
JITSRUN ?= 0
endif
N64_CFLAGS += -DSNESRECOMP_JIT_STEP_RUN=$(JITSRUN)
# JITCHASH=1: the chain table's slot from the address folded, not its low
# bits alone (SNESRECOMP_JIT_CHAIN_HASH, jit816.inc). 0 is the reference. On
# by default in the draft (2026-12-10: equal on the three games, torture seed 3;
# run time SMW -149, JM2 0, Pitfall -65 us a frame); other builds not timed.
# (on main too: owner decision 2026-12-17, docs/n64/BACKPORT.md; 0 is the reference)
JITCHASH ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_CHAIN_HASH=$(JITCHASH)
# JITCSLOTS: the chain table's slots (SNESRECOMP_JIT_CHAIN_SLOTS, jit816.inc;
# 16 bytes each). 256 is the reference. 512 in the draft (2026-12-11: SMW's
# lookups missed half the time at 256, 30% at 512; 65816 time SMW -4.9%,
# JM2 -2.6%, Pitfall -5.4%; 1024 is twice the 8 KB data cache and slower).
# Game state equal on the three games; SMW runs 86 fewer instructions a frame
# from frame 156 (a wait loop seen a few laps sooner, which costs no clock in
# the draft).
# (on main too: owner decision 2026-12-17, docs/n64/BACKPORT.md; 256 is the reference)
JITCSLOTS ?= 512
N64_CFLAGS += -DSNESRECOMP_JIT_CHAIN_SLOTS=$(JITCSLOTS)
# JITMEMO=1: the translated code's event time is worked out again only when
# what it comes from has changed (SNESRECOMP_JIT_EVENT_MEMO, interp_bridge.c).
# 0 is the reference. On by default in the HLE draft (2026-12-10: the check
# build, -DSNESRECOMP_JIT_EVENT_MEMO_CHECK, found 0 differences in 1.9 million
# answers over the three games and the torture ROM; run time on top of JITXFER
# SMW -319, JM2 -69, Pitfall -397 us a frame); other builds not timed, so 0 there.
# (on main too: owner decision 2026-12-17, docs/n64/BACKPORT.md; 0 is the reference)
JITMEMO ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_EVENT_MEMO=$(JITMEMO)
# JITIOKEEP=1: a register access from a translated block that cannot move
# an event keeps the slice going (SNESRECOMP_JIT_IO_KEEP_EVENT, jit816.inc;
# docs/n64/CPU_REDESIGN.md step 2). 0 is the reference. On by default by
# owner decision, 2026-12-01 (exact on the torture ROM and the three games).
JITIOKEEP ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_IO_KEEP_EVENT=$(JITIOKEEP)
# JITNZ=1: the lazy N/Z value in a general register inside a block
# (SNESRECOMP_JIT_NZ_REG, jit816.inc; docs/n64/CPU_REDESIGN.md step 4).
# 0 is the reference.
# On by default by owner decision, 2026-12-02 (exact on the torture ROM and the three games).
JITNZ ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_NZ_REG=$(JITNZ)
# JITREG=1: byte accesses to hardware registers from translated blocks go
# through register-only bus functions (SNESRECOMP_JIT_REG_DIRECT,
# interp_bridge.c; docs/n64/CPU_REDESIGN.md step 3). 0 is the reference.
# On by default by owner decision, 2026-12-02 (exact on the torture ROM and the three games).
JITREG ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_REG_DIRECT=$(JITREG)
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
# AUDIORATE=1: the finished sound goes to the output sample for sample, and the
# output's own rate takes up the drift (SNESRECOMP_AUDIO_RATE, common_rtl.c).
# 0: resampled by the CPU, the reference.
AUDIORATE ?= 0
N64_CFLAGS += -DSNESRECOMP_AUDIO_RATE=$(AUDIORATE)
# STATUSLINE=1: the frame number and times on screen (N64_STATUS_LINE,
# src/n64_host.c); the measuring displays bring their own.
STATUSLINE ?= 0
N64_CFLAGS += -DN64_STATUS_LINE=$(STATUSLINE)
# JITKB=n: the JIT's code buffer in KB (SNESRECOMP_JIT_CODE_KB; the default
# is jit816.inc's). A small one makes a test fill it many times.
ifeq ($(COMPACT),1)
N64_CFLAGS += -DSNESRECOMP_COMPACT=1
# C8LOOP=1: one small loop round the compact interpreter in place of the lean
# and the big loop (SNESRECOMP_COMPACT_LOOP, interp_bridge.c). 0 is the reference.
C8LOOP ?= 1
N64_CFLAGS += -DSNESRECOMP_COMPACT_LOOP=$(C8LOOP)
# C8RAM=1 (with C8LOOP=1): lists for code in RAM too, compared with RAM each
# time they are entered (SNESRECOMP_COMPACT_RAM, compact816.inc). 0: stepped, the reference.
# On by default by owner decision, 2026-12-29 (state exact on the three games).
C8RAM ?= 1
ifeq ($(C8LOOP),1)
N64_CFLAGS += -DSNESRECOMP_COMPACT_RAM=$(C8RAM)
endif
OBJS += $(BUILD_DIR)/runner/snes/compact816_core.o
JITKB ?= 64
endif
ifneq ($(JITKB),)
N64_CFLAGS += -DSNESRECOMP_JIT_CODE_KB=$(JITKB)
endif
# JITRING=1: the JIT's code buffer as a ring -- the oldest code is written
# over, nothing is moved (SNESRECOMP_JIT_RING, jit816.inc). 0 is the
# reference (collections that keep what ran).
# On by default by owner decision, 2026-12-02 (exact on the torture ROM and the three games).
JITRING ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_RING=$(JITRING)
# JITDENSE=1: the JIT's dense forms (SNESRECOMP_JIT_DENSE, jit816.inc; a prototype).
# On by default by owner decision, 2026-12-02 (exact on the torture ROM and the three games).
JITDENSE ?= 1
N64_CFLAGS += -DSNESRECOMP_JIT_DENSE=$(JITDENSE)
# With the JIT, both exact and faster on all three test games: the wait
# detector behind its one-word filter, and the SPC caught up once a field
# once it has guest time (APUFLUSH master clocks: more than a field's
# 357,368, so only a port read and the frame's end catch it up; it was
# 16,384, and 1,024 before that; state hashes are the same for each).
APUFLUSH ?= 400000
N64_CFLAGS += -DSNESRECOMP_QUIESCENT_FILTER=1 -DSNESRECOMP_LLE_APU_FLUSH_READY=$(APUFLUSH)
endif
# PORTPOLL=1: a loop that polls a sound port is replayed like a stable wait
# while the port keeps its value (SNESRECOMP_PORT_POLL_REPLAY,
# interp_bridge.c; the default); 0 steps every poll (the reference).
PORTPOLL ?= 1
N64_CFLAGS += -DSNESRECOMP_PORT_POLL_REPLAY=$(PORTPOLL)
# PORTRETRY=1 (with PORTPOLL=1): a port poll whose lap did not close at the
# first try is tried again, at growing intervals, not given up for good
# (SNESRECOMP_PORT_POLL_RETRY, interp_bridge.c). 0 is the reference. Default
# since 2026-12-23 (owner).
PORTRETRY ?= 1
N64_CFLAGS += -DSNESRECOMP_PORT_POLL_RETRY=$(PORTRETRY)
# PORTAHEAD=1 (with PORTPOLL=1): in a replayed port poll the sound CPU runs
# ahead until it changes the port, and the polls in between are skipped
# (SNESRECOMP_PORT_POLL_AHEAD, apu.h). 0: it is caught up at every poll (the
# reference).
PORTAHEAD ?= 1
N64_CFLAGS += -DSNESRECOMP_PORT_POLL_AHEAD=$(PORTAHEAD)
# PORTQ=1: a write to a sound port waits in the APU's queue, with its time,
# for the next catch-up (SNESRECOMP_APU_WRITE_QUEUED, interp_bridge.c). 0: the
# sound CPU is caught up before and after each write (the reference). Default
# since 2026-12-28 (owner).
PORTQ ?= 1
N64_CFLAGS += -DSNESRECOMP_APU_WRITE_QUEUED=$(PORTQ)
# DMABULK=1: a general DMA to the PPU's data ports (VRAM, OAM, CGRAM) from
# work RAM or a plain cartridge runs as one loop (dma_bulk, ppu_dmaRun);
# 0 is the byte-at-a-time reference. Default since 2026-12-01 (owner).
DMABULK ?= 1
N64_CFLAGS += -DSNESRECOMP_DMA_BULK=$(DMABULK)
INTERPREGS ?= 0
N64_CFLAGS += -DSNESRECOMP_INTERP_REGS=$(INTERPREGS)
ifeq ($(INTERPREGS),1)
$(BUILD_DIR)/runner/snes/interp816.o: N64_CFLAGS += -fno-function-sections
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
N64_CFLAGS += -DSNESRECOMP_AUDIO_TRACE_HISTORY=0 -DSNESRECOMP_INTERP_PAGE_MAP=0 \
	-DAUDIO_TRACE_PORT_RING=16u -DFP_RING=16 -DDMA_RING_LEN=16 \
	-DPPU_RING_LEN=16 -DSUPERFX_JOB_CAP=16u -DPPU_WLOG_CAP=16u \
	-DSPC_TRACE_RING=16 -DITRACE_RECENT_LEN=16 -DINTERP_EDGE_RING_LEN=16 \
	-DINTERP_SCOPE_NAMES=256u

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
# SPC catch-up by guest time only, without the per-checkpoint catch-up in
# the interpreter bridge (runner/src/snes/interp_bridge.c): the SPC runs in
# fewer, longer batches and keeps running through overrunning frames. ares,
# with the I-cache order trained for it: misses SMW -7.5%, Pitfall -40%,
# Joe & Mac 2 -10% (docs/n64/BRINGUP_NOTES.md). APUBATCH=0 restores the old
# catch-up.
APUBATCH ?= 1
ifeq ($(APUBATCH),1)
N64_CFLAGS += -DSNESRECOMP_LLE_APU_GUEST_TARGET=1 -DSNESRECOMP_LLE_APU_PROGRESS_FLUSH=0
endif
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
	$(CC) -c $(ASFLAGS) -DSNESRECOMP_SPC_PLAIN=$(SPCPLAIN) -DSNESRECOMP_SPC_LEARN=$(SPCLEARN) -o $@ $<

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
# LAYOUT=1: the functions' part is made for this build, from their cache
# positions (icache_pos.txt) and the sizes they have here, cold code in the
# gaps (profile/layout_pack.py; docs/n64/WORKLOG_2026-11.md, "The layout made
# by the build"). 0: icache_order.ld as committed.
LAYOUT ?= 1
# (The interpreter build, COMPACT=1, has its own, and with C8LOOP=1 another, and SPCINT=1 its own.)
ICACHE_POS ?= $(if $(filter 1,$(COMPACT)),icache_pos_compact$(if $(filter 1,$(C8LOOP)),$(if $(filter 1,$(SPCINT)),_spcint,_loop)).txt,icache_pos.txt)
ifeq ($(LAYOUT),1)
FUNC_ORDER = $(BUILD_DIR)/icache_order.ld
$(FUNC_ORDER): $(ICACHE_POS) $(OBJS) profile/layout_pack.py
	@python3 profile/layout_pack.py $(ICACHE_POS) -o $@ --objdump $(N64_GCCPREFIX_TRIPLET)objdump --lib $(N64_LIBDIR)/libdragon.a --member-lib $(SDFX_NEWLIB_LIBDIR)/libc.a $(OBJS)
# The large variables and tables the same way, for the data cache
# (dcache_pos.txt, profile/data_pack.py).
DCACHE_POS ?= dcache_pos.txt
DATA_ORDER = $(BUILD_DIR)/data_order.ld
$(DATA_ORDER): $(DCACHE_POS) $(OBJS) profile/data_pack.py profile/layout_pack.py
	@python3 profile/data_pack.py $(DCACHE_POS) -o $@ --objdump $(N64_GCCPREFIX_TRIPLET)objdump --lib $(N64_LIBDIR)/libdragon.a $(OBJS)
else
FUNC_ORDER = icache_order.ld
DATA_ORDER = data_order_big.ld
endif
CACHE_ORDER_PARTS = $(FUNC_ORDER) $(if $(filter 1,$(TIER1)),tier1_order.ld) $(if $(filter 1,$(COMPACT)),compact_order.ld) data_order.ld $(DATA_ORDER)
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
	@python3 ../tools/n64/check_fpu_reserved.py --objdump $(N64_OBJDUMP) $(if $(filter 1,$(CPUFPU)),--shared) \
		$<
	@touch $@

clean:
	rm -rf $(BUILD_DIR) snesrecomp_interp.z64

-include $(wildcard $(BUILD_DIR)/*.d $(BUILD_DIR)/runner/*.d $(BUILD_DIR)/runner/snes/*.d $(BUILD_DIR)/gen/*.d)

.PHONY: all clean
