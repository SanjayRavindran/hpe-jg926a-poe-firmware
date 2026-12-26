# JG926A Nuvoton M0516LDE PoE MCU Firmware (Clean-Room C23)

Clean-room, reproducible bare-metal C23 (`-std=c23`) firmware for the **Nuvoton M0516LDE** (ARM Cortex-M0, 48 MHz, 40 KiB APROM window, 4 KiB SRAM) + **3× Broadcom BCM59121 B0** PoE+ daughterboard inside the **HPE OfficeConnect 1920-24G-PoE+ 370W (JG926A)** switch.

> **Safety Notice**: All builds and simulations run offline. Do **not** flash the live switch unless you specifically intend to erase its APROM via the `0xE0 C0 AA` LDROM IAP sequence. OEM reference binaries and extracted BCM59121 blobs are excluded by `.gitignore` and must stay strictly local.

## Directory Layout
- `linker/m0516lde1.ld` — 40 KiB APROM (`0x00000000..0x00009FFF`), 4 KiB SRAM (`0x20000000..0x20000FFF`, `_estack = 0x20000FB0`).
- `linker/oem_patch_2way.ld` — Track A diagnostic overlay linked at `0x00008A80` (unused APROM window).
- `include/m0516_regs.h` — Nuvoton M0516LDE MMIO, pinmux, `SPI_TX0 (+0x20)`, `SYS_BODCR`, FMC, DataFlash (`0x1F000`/`0x1F080`/`0x1F260`/`0x1F800`/`0x1FC00`), and board pins.
- `include/hal_m0516.h`, `src/hal_m0516.c` — Centralized HAL with Stock OEM-exact `UART1` (`HXT`, `BAUD=0x25`, sticky `UART_FSR` W1C clear, bounded RX drain), `TMR0` (`HXT`, `0x2EE0`, bounded CPU-spin fallback in `hal_delay_ms()`), `SPI0` LED shift-out (`CNTRL=0x46`, `CNTRL2=0x100`, `3 × 8-bit`, `P1.4` latch, `P0.0` `OE#`), `I2C0` direct `SLA+R` + `i2c0_bus_recover()` (with WDT kick), bounded FMC/UART/SPI0 timeouts, `CLK_CLKDIV=0`, `CLK_CLKSEL1=0x3` (`WDT_S=11` = internal `10 kHz LIRC`, `TMR0_S=0`, `UART1_S=0`), WDT enable (`~1.6 s`, `WTRE=1`) + W1C-safe kicks, `BOD_IRQHandler`, `CONFIG0`/`CONFIG1` preservation, and LDROM handoff.
- `include/bcm59121.h`, `src/bcm59121.c`, `src/bcm59121_fw.S` — Broadcom BCM59121 B0 I2C driver (`0x20..0x3E`, 256-chunk RAM loader with 3-try `0x7F` broadcast NACK fast-abort + WDT kick + non-blocking per-chip reload, exact live `0x26` 71 B config push (`59 9b 4d <p> <p>`), `0x8B` trigger, exact live `0x69` 139 B LE telemetry parser (`0x21=reset_cause`, `0x82=power_bank`, `s[3]&7=status`), one-shot action clearing, power-grant bit 0, `0x50`→`0xB3` reset, and shared `5 B` pack/unpack helpers).
- `include/poe_proto.h`, `src/poe_proto.c` — Full 12-byte UART1 (`19200 8N1`) protocol handler:
  - OpenWrt `realtek-poe` Broadcom dialect (`0x00`, `0x02`, `0x10`, `0x11`, `0x13`, `0x15`, `0x16`, `0x17`, `0x18`, `0x1A`, `0x1C`, `0x20`, `0x21`, `0x23`, `0x25`, `0x26`, `0x28`, `0x2B`, `0x30`), including 4-port packed commands and `0x7F` ALL-port selectors.
  - OEM/extended commands (`0x03`, `0x05..0x0E` incl. `0x0A` `GLOBAL_THRESH` & `0x0E` `FACTORY_MAP_SET`, `0x1B`, `0x22`, `0x27`, `0x29` `GET_PORT_WATT_INT`, `0x2A`, `0x2E`, `0x40..0x47`, `0x50..0x55`, `0xE0`) with logical→physical `port_map` translation.
  - Read-only 2-way diagnostic opcodes (`0x60..0x63`).
  - Priority budget shedding (`0=Low` shed first → `3=Critical` kept last) that latches hardware `shed_masks[]`, revokes power-grant bit `0`, and triggers soft turn-off bit `1` (anti-oscillation; cleared on `0x00`/`0x03`/`0x05`/`0x06`/`0x18`).
- `src/startup_m0516.c`, `src/main.c` — ARMv6-M startup bringing `UART1` up immediately after `TMR0` (before FMC/SPI0/I2C0/PSE reset/probe), `SPI0` LED updates per poll cycle, `WDT` boot enable, `50 ms` UART1 inter-byte timeout, CRC-protected dual-page DataFlash persistence (`0x1F000` header + `480 B` `0x1F080` port configs + `96 B` `0x1F260` port map), compile-time SRAM budget check (`poe_state_t <= 3200 B`, `bss = 3,296 B`).
- `src/oem_patch_2way.c` — Minimal Track A diagnostic patch for stock OEM `1.4.0 B3` (`CRC-16/BUYPASS = 0xa144`, live-proven).
- `tools/extract_bcm59121_blob.py` — Clean-room extractor for the local BCM59121 B0 `15,872 B` RAM payload (`CRC-16/BUYPASS = 0x402C`).
- `tools/pack_poe_image.py`, `tools/patch_oem_2way.py` — Deterministic image packer, patcher, and CRC verifier.
- `tools/poe_tool.c`, `tools/poe_uart_iap.py` — Standalone POSIX C23 and Python UART IAP tools (dry-run default).
- `tools/sim_m0516_*.py` — Unicorn ARMv6-M hardware-in-the-loop simulation & stress suites.
- `tools/archive/` — Historical one-off Milestone-2 serial staging scripts.
- `tests/test_poe_firmware.c` — Host C23 unit test suite compiled with ASan + UBSan (`6/6` suites).

## Local Setup (Proprietary Blob Extraction)
Because `blobs/*.bin` is gitignored, extract the Broadcom BCM59121 B0 RAM payload locally from your own HPE JG926A firmware image:
```sh
python3 tools/extract_bcm59121_blob.py ../backups/poe_firmware/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin
```

## Build & Verify
```sh
make all         # Build Cortex-M0 ELF, raw 40 KiB APROM, and H3C SMB PSE APP (CRC 0xfe16)
make patch-oem   # Build Track A OEM 1.4.0 B3 2-way diagnostic patch (CRC 0xa144)
make poe-tool    # Build host ASan/UBSan + MIPS 4KEc static poe_tool
make test        # Run host C23 ASan/UBSan unit tests (6/6)
make verify-oem  # Verify CRCs on OEM images, built images, and IAP dry-runs
make repro       # Clean-build twice and verify bit-for-bit identical SHA-256
make sim         # Run all Unicorn/PTY hardware simulation suites
make check       # Run the entire offline verification matrix
```
