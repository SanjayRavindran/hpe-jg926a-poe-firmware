ARM_CC      ?= arm-none-eabi-gcc
ARM_OBJCOPY ?= arm-none-eabi-objcopy
ARM_SIZE    ?= arm-none-eabi-size
HOST_CC     ?= gcc
PYTHON      ?= $(if $(wildcard ../.venv/bin/python3),../.venv/bin/python3,python3)

BUILD       := build
ELF         := $(BUILD)/bcm59121_b0_clean.elf
BIN         := $(BUILD)/bcm59121_b0_clean.bin
BIN_15872   := $(BUILD)/bcm59121_b0_clean_15872.bin
BIN_16K     := $(BUILD)/bcm59121_b0_clean_16k.bin
TEST_BIN    := $(BUILD)/test_bcm59121

COMMON_CFLAGS := -std=c23 -Os -Wall -Wextra -Werror -Wundef -Wstrict-prototypes -Iinclude
ARM_CFLAGS    := $(COMMON_CFLAGS) -mcpu=cortex-m0 -mthumb -ffreestanding -fdata-sections -ffunction-sections -fno-builtin-memset
ARM_LDFLAGS   := -mcpu=cortex-m0 -mthumb -T linker/bcm59121_b0.ld -nostdlib -Wl,--gc-sections -Wl,--no-warn-rwx-segments -lgcc
HOST_CFLAGS   := -std=c23 -O2 -g -Wall -Wextra -Werror -Wundef -Wstrict-prototypes -fsanitize=address,undefined -Iinclude

ARM_SRCS := src/startup_bcm59121.c src/main_bcm59121.c src/bcm59121_math.c src/bcm59121_fsm.c
ARM_OBJS := $(patsubst src/%.c,$(BUILD)/%.o,$(ARM_SRCS))

.PHONY: all test repro sim clean

all: $(BIN_16K)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c include/bcm59121_core.h include/bcm59121_hw.h | $(BUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c $< -o $@

$(ELF): $(ARM_OBJS) linker/bcm59121_b0.ld
	$(ARM_CC) $(ARM_OBJS) $(ARM_LDFLAGS) -o $@
	$(ARM_SIZE) $@

$(BIN): $(ELF)
	$(ARM_OBJCOPY) -O binary $< $@

$(BIN_15872) $(BIN_16K): $(BIN) tools/pack_bcm59121.py
	python3 tools/pack_bcm59121.py $(BIN) $(BIN_15872) $(BIN_16K)
	cd $(BUILD) && sha256sum bcm59121_b0_clean.elf bcm59121_b0_clean_15872.bin bcm59121_b0_clean_16k.bin > SHA256SUMS.txt

test: | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_bcm59121.c src/bcm59121_math.c src/bcm59121_fsm.c -o $(TEST_BIN)
	./$(TEST_BIN)

repro:
	@$(MAKE) --no-print-directory clean all
	@cp $(BUILD)/SHA256SUMS.txt /tmp/bcm59121_repro_1.txt
	@$(MAKE) --no-print-directory clean all
	@diff -u /tmp/bcm59121_repro_1.txt $(BUILD)/SHA256SUMS.txt
	@rm -f /tmp/bcm59121_repro_1.txt
	@echo "REPRO PASS (bit-for-bit identical)"

sim: all
	$(PYTHON) tools/sim_bcm59121_differential.py

clean:
	rm -rf $(BUILD)
