BUILD_DIR=build
include $(N64_INST)/include/n64.mk
all: loop.z64
$(BUILD_DIR)/loop.elf: $(BUILD_DIR)/main.o
loop.z64: N64_ROM_TITLE="loop"
-include $(wildcard $(BUILD_DIR)/*.d)
