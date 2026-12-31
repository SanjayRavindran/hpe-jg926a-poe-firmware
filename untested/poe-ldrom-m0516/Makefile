CROSS      ?= arm-none-eabi-
CC         := $(CROSS)gcc
OBJCOPY    := $(CROSS)objcopy
SIZE       := $(CROSS)size
HOST_CC    := gcc
PYTHON     := python3
SIM_PYTHON ?= $(if $(wildcard ../../.venv/bin/python3),$(abspath ../../.venv/bin/python3),python3)

TARGET     := m0516lde1_ldrom
BUILD_DIR  := build

CFLAGS := -mcpu=cortex-m0 -mthumb -std=c23 -Os -Wall -Wextra -Werror \
          -Wundef -Wstrict-prototypes \
          -ffunction-sections -fdata-sections -fno-builtin -nostdlib \
          -Iinclude -ffile-prefix-map=$(CURDIR)=.

LDFLAGS := -T linker/m0516lde1_ldrom.ld -Wl,--gc-sections,--build-id=none \
           -nostdlib -lgcc

SRCS := src/startup_ldrom.c src/ldrom_proto.c src/main_ldrom.c
OBJS := $(SRCS:src/%.c=$(BUILD_DIR)/%.o)

.PHONY: all clean test repro sim check

all: $(BUILD_DIR)/$(TARGET)_4k.bin
	$(SIZE) $(BUILD_DIR)/$(TARGET).elf
	cd $(BUILD_DIR) && sha256sum $(TARGET).elf $(TARGET)_4k.bin > SHA256SUMS.txt

$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/$(TARGET).elf: $(OBJS) linker/m0516lde1_ldrom.ld
	$(CC) $(CFLAGS) $(OBJS) $(LDFLAGS) -o $@

$(BUILD_DIR)/$(TARGET).bin: $(BUILD_DIR)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

$(BUILD_DIR)/$(TARGET)_4k.bin: $(BUILD_DIR)/$(TARGET).bin
	$(PYTHON) -c 'd=open("$(BUILD_DIR)/$(TARGET).bin","rb").read(); assert len(d)<=4096, f"LDROM too big: {len(d)}"; open("$@","wb").write(d + b"\xff"*(4096-len(d))); print(f"Packed LDROM: {len(d)}/4096 B used -> $@")'

test:
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -std=c23 -Wall -Wextra -Werror -Wundef -Wstrict-prototypes \
		-fsanitize=address,undefined -DHOST_TEST \
		-Iinclude tests/test_ldrom.c src/ldrom_proto.c \
		-o $(BUILD_DIR)/test_ldrom
	./$(BUILD_DIR)/test_ldrom

repro:
	$(MAKE) clean
	$(MAKE) all
	cp $(BUILD_DIR)/SHA256SUMS.txt /tmp/ldrom_repro1.sha256
	$(MAKE) clean
	$(MAKE) all
	cp $(BUILD_DIR)/SHA256SUMS.txt /tmp/ldrom_repro2.sha256
	diff -u /tmp/ldrom_repro1.sha256 /tmp/ldrom_repro2.sha256
	rm -f /tmp/ldrom_repro1.sha256 /tmp/ldrom_repro2.sha256
	@echo "REPRODUCIBLE LDROM BUILD VERIFIED"

sim: all
	@test -x ../../poe-firmware-m0516/build/poe_tool_host || $(MAKE) -C ../../poe-firmware-m0516 poe-tool
	$(SIM_PYTHON) tools/sim_ldrom_differential.py

check: all test repro sim

clean:
	rm -rf $(BUILD_DIR)
