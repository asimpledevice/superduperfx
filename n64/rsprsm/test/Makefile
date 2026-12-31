# Resampler test ROM: rsp_rsm.S against n64_rsm_ref on random samples, places,
# ratios and lengths.
BUILD_DIR = build
SOURCE_DIR = ..
include ../../libdragon.mk

N64_CFLAGS += -I..

all: rsmtest.z64

$(BUILD_DIR)/rsmtest.elf: $(BUILD_DIR)/test_main.o $(BUILD_DIR)/rsm_rsp.o $(BUILD_DIR)/rsp_rsm.o

$(BUILD_DIR)/test_main.o: test_main.c
	@mkdir -p $(dir $@)
	$(N64_CC) -c $(CFLAGS) $(N64_CFLAGS) -o $@ $<

rsmtest.z64: N64_ROM_TITLE = "RESAMPLER TEST"
rsmtest.z64: $(BUILD_DIR)/rsmtest.elf
$(BUILD_DIR)/rsp_rsm.o: ../rsm_layout.h

clean:
	rm -rf $(BUILD_DIR) rsmtest.z64

-include $(wildcard $(BUILD_DIR)/*.d)
.PHONY: all clean
