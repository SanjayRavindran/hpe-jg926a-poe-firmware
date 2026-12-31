CROSS      ?= arm-none-eabi-
CC         := $(CROSS)gcc
OBJCOPY    := $(CROSS)objcopy
SIZE       := $(CROSS)size
HOST_CC    := gcc
PYTHON     := python3
SIM_PYTHON ?= ../.venv/bin/python3
MIPS_CC    ?= /home/zero/openwrt-g010sp/staging_dir/toolchain-mips_24kc_gcc-14.3.0_musl/bin/mips-openwrt-linux-musl-gcc

TARGET     := m0516lde1_poe
BUILD_DIR  := build
OEM_DIR    ?= ../backups/poe_firmware
BCM_FW     ?= oem
ifeq ($(BCM_FW),clean)
BCM_FW_BIN := ../bcm59121-firmware/build/bcm59121_b0_clean_15872.bin
else
BCM_FW_BIN := blobs/bcm59121_b0_payload_15872.bin
endif

CFLAGS := -mcpu=cortex-m0 -mthumb -std=c23 -Os -Wall -Wextra -Werror \
          -Wundef -Wstrict-prototypes \
          -ffunction-sections -fdata-sections -fno-builtin -nostdlib \
          -Iinclude -ffile-prefix-map=$(CURDIR)=.

LDFLAGS := -T linker/m0516lde1.ld -Wl,--gc-sections,--build-id=none \
           -nostdlib -lgcc

SRCS := src/startup_m0516.c src/hal_m0516.c src/bcm59121.c src/poe_proto.c src/main.c
OBJS := $(SRCS:src/%.c=$(BUILD_DIR)/%.o) $(BUILD_DIR)/bcm59121_fw.o

.PHONY: all clean test verify-oem repro patch-oem poe-tool sim check

all: $(BUILD_DIR)/$(TARGET)_raw_40k.bin $(BUILD_DIR)/$(TARGET)_h3c.bin
	$(SIZE) $(BUILD_DIR)/$(TARGET).elf
	cd $(BUILD_DIR) && sha256sum $(TARGET).elf $(TARGET)_raw_40k.bin $(TARGET)_h3c.bin > SHA256SUMS.txt

$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bcm59121_fw.o: $(BCM_FW_BIN) FORCE
	@mkdir -p $(BUILD_DIR)
	@printf '    .syntax unified\n    .cpu cortex-m0\n    .thumb\n    .section .rodata.bcm59121_fw, "a", %%progbits\n    .align 4\n    .global bcm59121_fw_payload\nbcm59121_fw_payload:\n    .incbin "$(BCM_FW_BIN)"\n    .size bcm59121_fw_payload, . - bcm59121_fw_payload\n' > $(BUILD_DIR)/bcm59121_fw_gen.S
	$(CC) -mcpu=cortex-m0 -mthumb -c $(BUILD_DIR)/bcm59121_fw_gen.S -o $@

.PHONY: FORCE
FORCE:

$(BUILD_DIR)/$(TARGET).elf: $(OBJS) linker/m0516lde1.ld
	$(CC) $(CFLAGS) $(OBJS) $(LDFLAGS) -o $@

$(BUILD_DIR)/$(TARGET).bin: $(BUILD_DIR)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

$(BUILD_DIR)/$(TARGET)_raw_40k.bin $(BUILD_DIR)/$(TARGET)_h3c.bin: $(BUILD_DIR)/$(TARGET).bin tools/pack_poe_image.py
	$(PYTHON) tools/pack_poe_image.py --pack $(BUILD_DIR)/$(TARGET).bin \
		--out-raw $(BUILD_DIR)/$(TARGET)_raw_40k.bin \
		--out-h3c $(BUILD_DIR)/$(TARGET)_h3c.bin

patch-oem:
	@mkdir -p $(BUILD_DIR)
	$(CC) -mcpu=cortex-m0 -mthumb -std=c23 -Os -Wall -Wextra -Werror \
		-Wundef -Wstrict-prototypes \
		-fno-builtin -nostdlib -ffreestanding -fomit-frame-pointer -fno-jump-tables \
		-ffunction-sections -fdata-sections -Wl,--gc-sections,--build-id=none \
		-T linker/oem_patch_2way.ld \
		src/oem_patch_2way.c -lgcc -o $(BUILD_DIR)/oem_patch_2way.elf
	$(OBJCOPY) -O binary $(BUILD_DIR)/oem_patch_2way.elf $(BUILD_DIR)/oem_patch_2way.bin
	$(CROSS)nm $(BUILD_DIR)/oem_patch_2way.elf | grep oem_patch_entry
	test "$$($(CROSS)nm $(BUILD_DIR)/oem_patch_2way.elf | awk '/ oem_patch_entry$$/{print $$1}')" = "00008a80"
	$(PYTHON) tools/patch_oem_2way.py \
		--oem-raw $(OEM_DIR)/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin \
		--payload $(BUILD_DIR)/oem_patch_2way.bin \
		--out-raw $(BUILD_DIR)/oem_1.4.0_b3_patched_2way_raw_40k.bin \
		--out-h3c $(BUILD_DIR)/oem_1.4.0_b3_patched_2way_h3c.bin

poe-tool:
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -std=c23 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
		tools/poe_tool.c -o $(BUILD_DIR)/poe_tool_host
	@if [ -x "$(MIPS_CC)" ]; then \
		$(MIPS_CC) -march=4kec -msoft-float -std=c23 -Os -static -Wall -Wextra -Werror \
			tools/poe_tool.c -o $(BUILD_DIR)/poe_tool_mips_4kec; \
	else \
		echo "SKIP MIPS cross-build ($(MIPS_CC) not found)"; \
	fi

test:
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -std=c23 -Wall -Wextra -Werror -Wundef -Wstrict-prototypes \
		-fsanitize=address,undefined -DHOST_TEST \
		-Iinclude tests/test_poe_firmware.c src/bcm59121.c src/poe_proto.c \
		-o $(BUILD_DIR)/test_poe_firmware
	./$(BUILD_DIR)/test_poe_firmware

verify-oem: all patch-oem
	$(PYTHON) tools/pack_poe_image.py --verify-oem \
		$(OEM_DIR)/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin \
		$(OEM_DIR)/jg926a_poe_m0516lde1_1.4.0_b3_h3c.bin
	$(PYTHON) tools/pack_poe_image.py --verify-oem \
		$(OEM_DIR)/jg926a_poe_m058lan_1.3.0_b3_raw_32k.bin \
		$(OEM_DIR)/jg926a_poe_m058lan_1.3.0_b3_h3c.bin
	$(PYTHON) tools/pack_poe_image.py --verify-oem \
		$(BUILD_DIR)/$(TARGET)_raw_40k.bin \
		$(BUILD_DIR)/$(TARGET)_h3c.bin
	$(PYTHON) tools/pack_poe_image.py --verify-oem \
		$(BUILD_DIR)/oem_1.4.0_b3_patched_2way_raw_40k.bin \
		$(BUILD_DIR)/oem_1.4.0_b3_patched_2way_h3c.bin
	$(PYTHON) tools/poe_uart_iap.py $(BUILD_DIR)/$(TARGET)_raw_40k.bin --dry-run
	$(PYTHON) tools/poe_uart_iap.py $(BUILD_DIR)/oem_1.4.0_b3_patched_2way_raw_40k.bin --dry-run

sim: all patch-oem poe-tool
	$(SIM_PYTHON) tools/sim_m0516_hardware.py
	$(SIM_PYTHON) tools/sim_m0516_round2_stress.py
	$(SIM_PYTHON) tools/sim_m0516_round3_poe_tool.py
	$(SIM_PYTHON) tools/sim_m0516_round5_live_replay.py
	$(SIM_PYTHON) tools/sim_m0516_round6_boot_to_shutdown.py
	$(SIM_PYTHON) tools/sim_m0516_round7_uart1_survivability.py

repro:
	$(MAKE) clean
	$(MAKE) all patch-oem
	cp $(BUILD_DIR)/SHA256SUMS.txt /tmp/poe_repro_run1.sha256
	sha256sum $(BUILD_DIR)/oem_1.4.0_b3_patched_2way_raw_40k.bin $(BUILD_DIR)/oem_1.4.0_b3_patched_2way_h3c.bin >> /tmp/poe_repro_run1.sha256
	$(MAKE) clean
	$(MAKE) all patch-oem
	cp $(BUILD_DIR)/SHA256SUMS.txt /tmp/poe_repro_run2.sha256
	sha256sum $(BUILD_DIR)/oem_1.4.0_b3_patched_2way_raw_40k.bin $(BUILD_DIR)/oem_1.4.0_b3_patched_2way_h3c.bin >> /tmp/poe_repro_run2.sha256
	diff -u /tmp/poe_repro_run1.sha256 /tmp/poe_repro_run2.sha256
	rm -f /tmp/poe_repro_run1.sha256 /tmp/poe_repro_run2.sha256
	@echo "REPRODUCIBLE BUILD VERIFIED (100% bit-for-bit identical across clean rebuilds)"

check: all patch-oem test verify-oem repro sim

clean:
	rm -rf $(BUILD_DIR)
