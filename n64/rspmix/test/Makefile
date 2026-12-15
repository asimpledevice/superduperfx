# The mixer's voice kernel test ROM: compares the microcode (rsp_snesmix.S)
# with the C model (runner/src/snes/dsp_mix.c) on random rounds, times it,
# and reports over the debug log (run headless with ares_run.sh).
BUILD_DIR = build
SOURCE_DIR = ..
include ../../libdragon.mk

RUNNER = ../../../runner/src
N64_CFLAGS += -I.. -I$(RUNNER) -I$(RUNNER)/snes $(N64_CFLAGS_EXTRA)

all: rspmix_test.z64

$(BUILD_DIR)/test_main.o: test_main.c ../snesmix_rsp_layout.h
	@mkdir -p $(dir $@)
	$(N64_CC) -c $(CFLAGS) $(N64_CFLAGS) -o $@ $<
$(BUILD_DIR)/dsp_mix.o: $(RUNNER)/snes/dsp_mix.c
	@mkdir -p $(dir $@)
	$(N64_CC) -c $(CFLAGS) $(N64_CFLAGS) -O2 -o $@ $<
$(BUILD_DIR)/gauss.o: gauss.c
	@mkdir -p $(dir $@)
	$(N64_CC) -c $(CFLAGS) $(N64_CFLAGS) -O2 -o $@ $<

$(BUILD_DIR)/rspmix_test.elf: $(BUILD_DIR)/test_main.o $(BUILD_DIR)/dsp_mix.o $(BUILD_DIR)/gauss.o $(BUILD_DIR)/rsp_snesmix.o
$(BUILD_DIR)/rsp_snesmix.o: ../rsp_snesmix.S ../snesmix_rsp_layout.h ../../rspdsp/rsp_snesdsp_tables.inc

rspmix_test.z64: N64_ROM_TITLE = "RSP mixer test"

clean:
	rm -rf $(BUILD_DIR) rspmix_test.z64

-include $(wildcard $(BUILD_DIR)/*.d)
.PHONY: all clean
