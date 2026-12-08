BUILD_DIR=build
include $(N64_INST)/include/n64.mk
# AUTO_RDP=1: run the RDP tests without waiting for Start (for an emulator with no pad)
ifeq ($(AUTO_RDP),1)
N64_CFLAGS += -DLOOPTIME_AUTO_RDP
endif
all: loop.z64
$(BUILD_DIR)/loop.elf: $(BUILD_DIR)/main.o $(BUILD_DIR)/rsp_looptime.o
loop.z64: N64_ROM_TITLE="looptime"
-include $(wildcard $(BUILD_DIR)/*.d)
