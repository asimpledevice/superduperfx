# N64 build of the snesrecomp runtime (libdragon).
#
#   make ROM=/path/to/game.sfc                      # interpreter only
#   make ROM=game.sfc GEN_DIR=gen GEN_INC=recomp     # plus generated code
#
# GEN_DIR is a v2_emit output directory; GEN_INC is the cfg directory that
# holds its funcs.h. Generated code is compiled with -Os.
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
	common_cpu_infra.c common_rtl.c widescreen.c recomp_hw.c framedump.c recomp_cache.c \
	state_dump.c host_paths.c rom_image_verify.c rom_identity.c sha1.c \
	crc32.c snapshot_guard.c sha256.c snes_overlay_draw.c snes_runahead.c \
	snes_rewind.c cpu_state.c program_module.c rom_patch.c \
	generic_frame_driver.c beam_frame_driver.c beam_frame_driver_state.c blue_thread.c \
	content_variant.c variant_selector.c cpu_trace.c audio_trace.c \
	ppu_dma_trace.c execution_mode.c mod_audio.c host_mesh.c cpu_fast_map.c \
	host_mesh_builder.c guarded_patch.c util.c \
	snes/apu.c snes/cart.c snes/cpu.c snes/dma.c snes/dsp.c snes/dsp_frontend.c snes/dsp1.c \
	snes/dsp1_hle.c snes/joypad.c snes/audio_shadow.c snes/dsp_shadow.c \
	snes/color_lut.c snes/ppu.c snes/hd_jobs.c snes/ppu_legacy.c snes/sa1.c \
	snes/sdd1.c snes/ws_shadow.c snes/snes.c snes/snes_other.c snes/spc.c \
	snes/superfx.c snes/interp816.c snes/interp816_main.c snes/tier2_capture.c snes/interp_bridge.c \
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
# YNULL=1, FESLEEP=1: measuring builds only (docs/n64/YELLOW_MIXER.md,
# "Voices on the RSP"). YNULL=1: a silent S-DSP back end
# (runner/src/snes/dsp_yellow_null.c): no sound. FESLEEP=1: the earless DSP
# asleep, only the echo's registers kept; its answers to ENVX and ENDX
# reads are then not the chip's (counted). Both 0 by default.
YNULL ?= 0
ifeq ($(YNULL),1)
N64_CFLAGS += -DSNESRECOMP_YELLOW_NULL=1
OBJS += $(BUILD_DIR)/runner/snes/dsp_yellow_null.o
endif
FESLEEP ?= 0
N64_CFLAGS += -DSNESRECOMP_FE_SLEEP=$(FESLEEP)
# YMIX=1: the S-DSP as a mixer (docs/n64/YELLOW_MIXER.md): the audio split's
# back end is the mixer microcode (rspmix/rsp_snesmix.S) fed a round at a
# time from the front end (runner/src/snes/dsp_yellow_mix.c). It is not the
# S-DSP sample for sample; the front end, and so what the SPC sees, is.
# 0 (default): the present microcode, the reference.
YMIX ?= 0
ifeq ($(YMIX),1)
N64_CFLAGS += -DSNESRECOMP_YELLOW_MIX=1 -DYMIX_EXEC_EXTERNAL=1 -Irspmix
# YMIX_RING=1: its commands through Red's command ring instead of libdragon's queue (a measurement).
YMIX_RING ?= 0
N64_CFLAGS += -DSNESMIX_RING=$(YMIX_RING)
OBJS += $(BUILD_DIR)/runner/snes/dsp_mix.o $(BUILD_DIR)/runner/snes/dsp_yellow_mix.o \
	$(BUILD_DIR)/rspmix/snesmix_rsp.o $(BUILD_DIR)/rsp_snesmix.o
$(BUILD_DIR)/rspmix/snesmix_rsp.o: rspmix/snesmix_rsp.c rspmix/snesmix_rsp_layout.h
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -o $@ $<
$(BUILD_DIR)/rsp_snesmix.o: rspmix/rsp_snesmix.S rspmix/snesmix_rsp_layout.h rspdsp/rsp_snesdsp_tables.inc
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspmix \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
# YVOX=1 (with YMIX=1): the mixer's rounds come from the voices model run on
# the posted register log (runner/src/snes/dsp_voices.c), not from the
# earless DSP, which sleeps; ENVX and ENDX reads are answered by the voices
# (docs/n64/YELLOW_MIXER.md, "Integration"). Integration stage A: the voices
# on the CPU.
YVOX ?= 0
ifeq ($(YVOX),1)
N64_CFLAGS += -DSNESRECOMP_YELLOW_VOX=1 -DYVOX_EXEC_EXTERNAL=1 -Irspvox
OBJS += $(BUILD_DIR)/runner/snes/dsp_voices.o $(BUILD_DIR)/rspvox/snesvox_x.o $(BUILD_DIR)/rspvox/snesvox_ops.o \
	$(BUILD_DIR)/rsp_snesvox.o $(BUILD_DIR)/rsp_snesvoxcmd.o
$(BUILD_DIR)/rspvox/%.o: rspvox/%.c rspvox/snesvox_rsp_layout.h rspvox/snesvox_state.h rspvox/snesvox_ops.h
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -o $@ $<
$(BUILD_DIR)/rsp_snesvox.o: rspvox/rsp_snesvox.S rspvox/snesvox_rsp_layout.h
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspvox \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
$(BUILD_DIR)/rsp_snesvoxcmd.o: rspvox/rsp_snesvoxcmd.S rspvox/snesvoxcmd_layout.h rspvox/snesvox_rsp_layout.h rspmix/snesmix_rsp_layout.h
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rspvox \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
endif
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
# The default for every game (owner decision 2026-12-14); not yet checked on
# hardware. 0 loads the whole ROM into RAM (the reference).
ROMPAGING ?= 1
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

# FEPARK=1: the S-DSP front end parks silent voices (a voice in release at
# envelope 0 is not stepped through its sample's blocks until its next key
# on; runner/src/snes/dsp_frontend.h, "Parked voices"). 0: every voice is
# stepped, the reference. A trial until it has numbers on the three games.
FEPARK ?= 0
N64_CFLAGS += -DSNESRECOMP_FE_PARK=$(FEPARK)
# FEDEFER=1: the S-DSP front end runs late, once a batch, from the log of
# register writes, and a store to sound RAM brings it up to date only where
# a voice may read (runner/src/snes/apu.c, "The front end run late"). 0: it
# is at the SPC's time at every store and register write, the reference.
# A trial until it has numbers on the three games.
FEDEFER ?= 0
N64_CFLAGS += -DSNESRECOMP_FE_DEFER=$(FEDEFER)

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
# HLEDRAFT=1: the HLE draft (docs/n64/HLE_DRAFT.md): frames of game logic in
# place of the SNES's clock. 0 is the exact reference.
# SNDRT=1 (with HLEDRAFT=1): sound by real time (owner decision 2026-12-14,
# docs/n64/TODO.md section 4): a frame's share of sound time is the real
# time since the last (SNESRECOMP_SND_REALTIME), and a driver pass is one
# piece at its timer read, its I/O not moving SPC time
# (SNESRECOMP_SPC_HLE_ATOMIC, runner/src/snes/spc_hle.inc). Game RAM no
# longer repeats a build's frame for frame against the reference (0).
# SNDFRAME=1 (with HLEDRAFT=1; implies SNDRT=1): sound per frame (owner
# decision 2026-12-16, docs/n64/SOUND_PER_FRAME.md): no SPC clock inside the
# lifted driver's passes; time moves between its timer events only.
SNDFRAME ?= 0
ifeq ($(SNDFRAME),1)
SNDRT := 1
N64_CFLAGS += -DSNESRECOMP_SND_FRAME=1
endif
SNDRT ?= 0
ifeq ($(SNDRT),1)
N64_CFLAGS += -DSNESRECOMP_SND_REALTIME=1 -DSNESRECOMP_SPC_HLE_ATOMIC=1
endif
HLEDRAFT ?= 0
ifeq ($(HLEDRAFT),1)
N64_CFLAGS += -DSNESRECOMP_HLE_DRAFT=1
# (translated SPC code's port reads go through the runtime, which is where
# the draft sees the SPC700 polling)
SPCPORT = 0
endif
# TIER1=1 (with HLEDRAFT=1; docs/n64/TIER1_C.md step 2): the game's Tier 1,
# C made from the ROM and its coverage runs at build time by the host tool
# tools/n64/t1/t1gen, runs where translated code would, before it
# (SNESRECOMP_TIER1, runner/src/snes/t1_bind.inc). T1COV is the directory
# with the coverage runs' cov.bin, and facts.bin and sites.txt if made.
# The C is written into the build directory only: it is the game's code.
# 0 is the reference.
TIER1 ?= 0
ifeq ($(TIER1),1)
ifneq ($(HLEDRAFT),1)
$(error TIER1=1 needs HLEDRAFT=1)
endif
T1COV ?=
T1OPT ?= 0xff
# T1KEEP: the hottest functions written, in thousandths of the coverage runs'
# region entries (t1gen KEEP; 1000: all). The rest is the JIT's: all of SMW's
# or JM2's covered code does not fit beside the runtime in 8 MB, nor SMW's
# at 999 (its ROM is loaded whole).
T1KEEP ?= 990
# T1OOL=1 (a trial, 2026-12-14): Tier 1's general reads and writes call one
# shared copy of the fast path instead of inlining it at each access
# (SNESRECOMP_T1_OOL, t1_bind.inc). 0 is the reference.
T1OOL ?= 0
N64_CFLAGS += -DSNESRECOMP_T1_OOL=$(T1OOL)
HOSTCC ?= gcc
T1SRC = ../tools/n64/t1
N64_CFLAGS += -DSNESRECOMP_TIER1=1 -I$(BUILD_DIR)/t1
$(BUILD_DIR)/t1/t1gen: $(wildcard $(T1SRC)/*.c $(T1SRC)/*.h $(T1SRC)/*.inc) $(RUNNER)/snes/lift816.c $(RUNNER)/snes/lift816.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -O2 -I$(RUNNER)/snes -I$(RUNNER) -I$(T1SRC) -o $@ $(T1SRC)/t1gen.c $(T1SRC)/t1prog.c $(T1SRC)/t1c.c \
		$(T1SRC)/t1opt.c $(RUNNER)/snes/lift816.c $(RUNNER)/snes/interp816.c
$(BUILD_DIR)/t1/t1_game.c: $(BUILD_DIR)/t1/t1gen $(ROM) $(T1COV)/cov.bin
	@test -n "$(T1COV)" || { echo "TIER1=1: set T1COV=/path/to/coverage (cov.bin, facts.bin, sites.txt)"; exit 1; }
	$(BUILD_DIR)/t1/t1gen $(ROM) $(T1COV)/cov.bin $(if $(wildcard $(T1COV)/facts.bin),$(T1COV)/facts.bin,-) \
		$(if $(wildcard $(T1COV)/sites.txt),$(T1COV)/sites.txt,-) $@ $(T1OPT) $(T1KEEP) $(BUILD_DIR)/t1/t1_cold.c $(T1UNIT)
$(BUILD_DIR)/t1/t1_cold.c: $(BUILD_DIR)/t1/t1_game.c ;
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
# program runs as with T1COLD=0, which skips the compile.
# T1CWAIT=1 (a test's) waits for a unit instead of leaving its code to the
# JIT meanwhile.
T1COLD ?= 1
T1UNIT ?= 1
T1CACHE ?= 256
T1CWAIT ?= 0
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
# With HLEDRAFT=1 the sound driver as C, made through Tier 1's IR with all
# its passes, is the default (owner decision 2026-12-14) whenever the
# coverage explorer's record of the driver is there: SPCCOV=<its output
# directory> (default: T1COV) holding spc_cov.bin. The description is made
# from that record (tools/n64/spc_hle/auto.py). SPCDRV=0: the SPC700, the
# reference. Without the record, or without HLEDRAFT=1, the SPC700 as before.
SPCDRV ?= 1
SPCCOV ?= $(T1COV)
ifeq ($(SPCHLE)$(HLEDRAFT)$(SPCDRV),11)
ifneq ($(wildcard $(SPCCOV)/spc_cov.bin),)
SPCHLE_IMAGE := $(shell mkdir -p $(BUILD_DIR) && python3 ../tools/n64/spc_hle/auto.py $(SPCCOV) auto_drv $(BUILD_DIR)/spc_auto.json.new | tail -1 && { cmp -s $(BUILD_DIR)/spc_auto.json.new $(BUILD_DIR)/spc_auto.json || cp $(BUILD_DIR)/spc_auto.json.new $(BUILD_DIR)/spc_auto.json; rm -f $(BUILD_DIR)/spc_auto.json.new; })
ifeq ($(SPCHLE_IMAGE),)
$(error the sound driver's description could not be made from $(SPCCOV) (tools/n64/spc_hle/auto.py); SPCDRV=0 builds without it)
endif
SPCHLE := $(BUILD_DIR)/spc_auto.json
SPCIR ?= 15
SPCHLE_COV ?= $(SPCCOV)/spc_cov.bin
endif
endif
ifneq ($(SPCHLE),)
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
SPCIR_SRC = ../tools/n64/spc_hle/spcir.c ../tools/n64/spc_hle/liftspc.c ../tools/n64/t1/t1opt.c
$(BUILD_DIR)/spcir: $(SPCIR_SRC) ../tools/n64/spc_hle/liftspc.h ../tools/n64/t1/t1opt.h $(RUNNER)/snes/lift816.h
	@mkdir -p $(dir $@)
	$(or $(HOSTCC),gcc) -O2 -I$(RUNNER)/snes -I../tools/n64/t1 -o $@ $(SPCIR_SRC)
$(BUILD_DIR)/spc_hle_driver.c: $(SPCHLE) $(ROM) $(SPCHLE_IMAGE) ../tools/n64/spc_hle/spc2c.py $(if $(SPCIR),$(BUILD_DIR)/spcir)
	@mkdir -p $(dir $@)
	$(if $(SPCIR),SPCIR_TOOL=$(BUILD_DIR)/spcir) python3 ../tools/n64/spc_hle/spc2c.py $(if $(SPCIR),--ir=$(SPCIR)$(if $(SPCHLE_COV),$(comma)$(SPCHLE_COV))) $(if $(SPCHLE_IMAGE),$(SPCHLE_IMAGE),$(ROM)) $(SPCHLE) $@
$(BUILD_DIR)/spc_hle_driver.o: $(BUILD_DIR)/spc_hle_driver.c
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
# OBJRSP=1 (the HLE draft, with SCENE_RSP=1): the RSP makes the sprites' tile
# rectangles from the closed frame's sprite table (SceneCmd_Obj); 0: the CPU
# makes a record a tile (the reference).
OBJRSP ?= 0
ifeq ($(HLEDRAFT)$(OBJRSP),11)
N64_CFLAGS += -DN64PPU_OBJ_RSP=1
endif
OBJS += $(BUILD_DIR)/rsptile/scene_rsp.o $(BUILD_DIR)/rsp_scene.o
$(BUILD_DIR)/rsptile/scene_rsp.o: rsptile/scene_rsp.h rsptile/scene_layout.h
$(BUILD_DIR)/rsp_scene.o: rsptile/rsp_scene.S rsptile/scene_layout.h
	@$(MAKE) --no-print-directory -f $(N64_INST)/include/n64.mk SOURCE_DIR=rsptile \
		BUILD_DIR=$(BUILD_DIR) RSPASFLAGS="$(N64_RSPASFLAGS)" $@
endif
endif

# CODECACHE=1: GEN_DIR was generated with SNESRECOMP_EMIT_LEAN=1 and
# SNESRECOMP_EMIT_CODE_CACHE=1. tools/n64/split_code_cache.py moves every
# compiled routine body into its own module object; the main program keeps
# the runtime, the trampolines and routine records, and the host wrappers,
# and keeps every symbol the modules import (code_cache_externs.py).
# tools/n64/pack_code_cache.py then links each module against the linked
# main program (imports resolved at build time) and packs them, with only
# their internal relocations, into rom:/cc.pack, which the code cache
# (runner/src/recomp_cache.h) loads from on first call, staying within
# CODECACHE_BYTES.
CODECACHE ?= 0
CODECACHE_BYTES ?= 1572864
# CODECACHE_ASYNC=1 (experimental): load modules in the background and run the
# routine in the interpreter meanwhile (runner/src/recomp_cache_interp.c).
# Known gap: a compiled callee's non-local return out of a routine being
# interpreted (SMW GameMode08_FileSelect -> HandleMenuCursor ReturnsTwice) is
# resolved by the outer interpreter, not as a return of that routine.
CODECACHE_ASYNC ?= 0
GEN_SRC_DIR := $(GEN_DIR)
ifeq ($(CODECACHE),1)
ifeq ($(GEN_DIR),)
$(error CODECACHE=1 needs GEN_DIR)
endif
CC_SPLIT := $(BUILD_DIR)/ccsplit
CC_SPLIT_OK := $(shell mkdir -p $(BUILD_DIR) && python3 ../tools/n64/split_code_cache.py $(GEN_DIR) $(CC_SPLIT) >&2 && echo ok)
ifneq ($(CC_SPLIT_OK),ok)
$(error split_code_cache.py failed)
endif
GEN_SRC_DIR := $(CC_SPLIT)/resident
CC_MODULES := $(basename $(notdir $(wildcard $(CC_SPLIT)/cc/*.c)))
CC_MODOBJS := $(addprefix $(BUILD_DIR)/cc/,$(addsuffix .o,$(CC_MODULES)))
N64_CFLAGS += -DRECOMP_CACHE_EXTERNAL_BODIES -DN64_CODE_CACHE=1 -DN64_CODE_CACHE_BYTES=$(CODECACHE_BYTES) \
	-DN64_CODE_CACHE_ASYNC=$(CODECACHE_ASYNC)
OBJS += $(BUILD_DIR)/runner/recomp_cache_interp.o
$(BUILD_DIR)/cc/%.o: $(CC_SPLIT)/cc/%.c
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -Os -G 0 -I$(GEN_INC) -I$(GEN_DIR) -o $@ $<
CC_EXTERNS := $(BUILD_DIR)/snesrecomp_interp.externs
$(CC_EXTERNS): $(CC_MODOBJS)
	@echo "    [EXTERNS] $@"
	python3 ../tools/n64/code_cache_externs.py $@ $(BUILD_DIR)/cc $(N64_NM)
$(BUILD_DIR)/snesrecomp_interp.elf: $(CC_EXTERNS)
$(BUILD_DIR)/filesystem/cc.pack: $(BUILD_DIR)/snesrecomp_interp.elf $(CC_MODOBJS) cc_module.ld ../tools/n64/pack_code_cache.py
	@mkdir -p $(dir $@)
	@echo "    [PACK] $@"
	python3 ../tools/n64/pack_code_cache.py $@ $(CC_SPLIT)/resident/dispatch_v2.c $(BUILD_DIR)/cc \
		$< $(N64_LD) cc_module.ld $(BUILD_DIR)/ccmod 8
$(BUILD_DIR)/snesrecomp_interp.dfs: $(BUILD_DIR)/filesystem/cc.pack
endif

ifneq ($(GEN_DIR),)
GEN_SRCS := $(notdir $(wildcard $(GEN_SRC_DIR)/*.c))
GEN_OBJS := $(addprefix $(BUILD_DIR)/gen/,$(GEN_SRCS:.c=.o))
OBJS += $(GEN_OBJS)
$(BUILD_DIR)/n64_stubs.o: CFLAGS += -DSNESRECOMP_N64_HAS_GENERATED_CODE
$(BUILD_DIR)/gen/%.o: $(GEN_SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	@echo "    [CC] $<"
	$(CC) -c $(CFLAGS) -Os -I$(GEN_INC) -I$(GEN_DIR) -o $@ $<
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
ifeq ($(HLEDRAFT),1)
JITXFER ?= 1
else
JITXFER ?= 0
endif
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
ifeq ($(HLEDRAFT),1)
JITCHASH ?= 1
else
JITCHASH ?= 0
endif
N64_CFLAGS += -DSNESRECOMP_JIT_CHAIN_HASH=$(JITCHASH)
# JITCSLOTS: the chain table's slots (SNESRECOMP_JIT_CHAIN_SLOTS, jit816.inc;
# 16 bytes each). 256 is the reference. 512 in the draft (2026-12-11: SMW's
# lookups missed half the time at 256, 30% at 512; 65816 time SMW -4.9%,
# JM2 -2.6%, Pitfall -5.4%; 1024 is twice the 8 KB data cache and slower).
# Game state equal on the three games; SMW runs 86 fewer instructions a frame
# from frame 156 (a wait loop seen a few laps sooner, which costs no clock in
# the draft).
ifeq ($(HLEDRAFT),1)
JITCSLOTS ?= 512
else
JITCSLOTS ?= 256
endif
N64_CFLAGS += -DSNESRECOMP_JIT_CHAIN_SLOTS=$(JITCSLOTS)
# JITMEMO=1: the translated code's event time is worked out again only when
# what it comes from has changed (SNESRECOMP_JIT_EVENT_MEMO, interp_bridge.c).
# 0 is the reference. On by default in the HLE draft (2026-12-10: the check
# build, -DSNESRECOMP_JIT_EVENT_MEMO_CHECK, found 0 differences in 1.9 million
# answers over the three games and the torture ROM; run time on top of JITXFER
# SMW -319, JM2 -69, Pitfall -397 us a frame); other builds not timed, so 0 there.
ifeq ($(HLEDRAFT),1)
JITMEMO ?= 1
else
JITMEMO ?= 0
endif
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
# JITKB=n: the JIT's code buffer in KB (SNESRECOMP_JIT_CODE_KB; the default
# is jit816.inc's). A small one makes a test fill it many times.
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
	-DSNESRECOMP_WRAM_POLL_QUIESCENT=1 -DSNESRECOMP_PARK_TO_VBLANK=1 -DSNESRECOMP_TAIL_FRAMES_KEEP=1 -DSNESRECOMP_WAIT_REPLAY=1 -DSNESRECOMP_BRIDGE_SCRATCH=1 \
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
# For a hang, add EXTRA_CFLAGS="-DN64_PROFILE_DUMP_FULL=1 -DN64_PROFILE_MAX=3000"
# and a large PROFILE_FRAMES: the buffer is dumped when it fills.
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

$(BUILD_DIR)/filesystem/game.sfc: $(ROM)
	@test -n "$(ROM)" || { echo "Set ROM=/path/to/game.sfc"; exit 1; }
	@mkdir -p $(dir $@)
	cp "$(ROM)" $@

$(BUILD_DIR)/snesrecomp_interp.dfs: $(BUILD_DIR)/filesystem/game.sfc
$(BUILD_DIR)/snesrecomp_interp.elf: $(OBJS)

# ICACHE_ORDER: an ld --section-ordering-file placing hot code and data for
# the caches. The default joins icache_order.ld (functions, from
# profile/icache_order.py; runtime code only) and data_order.ld (hot static
# variables pinned at fixed cache positions, from profile/dcache_order.py).
# ICACHE_ORDER= (empty) links in the default order.
ICACHE_ORDER ?= $(BUILD_DIR)/cache_order.ld
CACHE_ORDER_PARTS = icache_order.ld $(if $(filter 1,$(TIER1)),tier1_order.ld) data_order.ld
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
$(BUILD_DIR)/placement.check: $(BUILD_DIR)/snesrecomp_interp.elf icache_order.ld
	@python3 profile/check_placement.py $(BUILD_DIR)/snesrecomp_interp.map icache_order.ld \
		|| { echo "*** WARNING: code placement shifted (see above) ***"; test "$(PLACEMENT_STRICT)" != 1; }
	@touch $@
endif

# Fail the build if any linked code (or a code-cache module) touches a
# reserved FPU register outside SDFX_FPU_OWNERS (n64/fpu_reserve.mk).
snesrecomp_interp.z64: $(BUILD_DIR)/fpu_reserved.check
$(BUILD_DIR)/fpu_reserved.check: $(BUILD_DIR)/snesrecomp_interp.elf $(CC_MODOBJS) fpu_reserve.mk \
		../tools/n64/check_fpu_reserved.py
	@echo "    [FPUCHECK] $<"
	@python3 ../tools/n64/check_fpu_reserved.py --objdump $(N64_OBJDUMP) $(if $(filter 1,$(CPUFPU)),--shared) \
		$< $(CC_MODOBJS)
	@touch $@

clean:
	rm -rf $(BUILD_DIR) snesrecomp_interp.z64

-include $(wildcard $(BUILD_DIR)/*.d $(BUILD_DIR)/runner/*.d $(BUILD_DIR)/runner/snes/*.d $(BUILD_DIR)/gen/*.d)

.PHONY: all clean
