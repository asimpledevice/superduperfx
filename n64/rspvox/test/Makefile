# The voices microcode's test ROM: compares rsp_snesvox.S with the C model
# (runner/src/snes/dsp_voices.c) on random runs, and reports over the debug
# log (run headless with ares_run.sh).
BUILD_DIR = build
SOURCE_DIR = ..
include ../../libdragon.mk

RUNNER = ../../../runner/src
N64_CFLAGS += -I.. -I$(RUNNER) -I$(RUNNER)/snes $(N64_CFLAGS_EXTRA)

all: rspvox_test.z64

$(BUILD_DIR)/test_main.o: test_main.c ../snesvox_rsp_layout.h ../snesvox_ops.h ../snesvox_state.h ../snesvoxcmd_ref.h ../snesvoxcmd_layout.h
	@mkdir -p $(dir $@)
	$(N64_CC) -c $(CFLAGS) $(N64_CFLAGS) -o $@ $<
$(BUILD_DIR)/dsp_voices.o: $(RUNNER)/snes/dsp_voices.c
	@mkdir -p $(dir $@)
	$(N64_CC) -c $(CFLAGS) $(N64_CFLAGS) -O2 -o $@ $<

$(BUILD_DIR)/snesvox_ops.o: ../snesvox_ops.c ../snesvox_ops.h ../snesvox_rsp_layout.h
	@mkdir -p $(dir $@)
	$(N64_CC) -c $(CFLAGS) $(N64_CFLAGS) -O2 -o $@ $<

$(BUILD_DIR)/rspvox_test.elf: $(BUILD_DIR)/test_main.o $(BUILD_DIR)/dsp_voices.o $(BUILD_DIR)/rsp_snesvox.o $(BUILD_DIR)/snesvox_ops.o $(BUILD_DIR)/rsp_snesvoxcmd.o
$(BUILD_DIR)/rsp_snesvoxcmd.o: ../rsp_snesvoxcmd.S ../snesvoxcmd_layout.h ../snesvox_rsp_layout.h ../../rspmix/snesmix_rsp_layout.h
$(BUILD_DIR)/rsp_snesvox.o: ../rsp_snesvox.S ../snesvox_rsp_layout.h
# RSPVOX_PLANT=1 or 2: a deliberate error in the microcode, which the test must catch.
RSPVOX_PLANT ?= 0
$(BUILD_DIR)/rsp_snesvox.o: RSPASFLAGS += -DRSPVOX_PLANT=$(RSPVOX_PLANT) $(RSP_DEFS)

rspvox_test.z64: N64_ROM_TITLE = "RSP voices test"

clean:
	rm -rf $(BUILD_DIR) rspvox_test.z64

-include $(wildcard $(BUILD_DIR)/*.d)
.PHONY: all clean
