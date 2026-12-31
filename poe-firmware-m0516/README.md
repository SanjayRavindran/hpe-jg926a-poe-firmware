# JG926A Nuvoton M0516LDE PoE MCU Firmware (Clean-Room C23)

Clean-room, reproducible bare-metal C23 (`-std=c23`) firmware for the **Nuvoton M0516LDE** (ARM Cortex-M0, 48 MHz, 40 KiB APROM window, 4 KiB SRAM) + **3× Broadcom BCM59121 B0** PoE+ daughterboard inside the **HPE OfficeConnect 1920-24G-PoE+ 370W (JG926A)** switch.

> **STATUS:**
> - **Latest Post-Audit Hardened Build:**
>   - `BCM_FW=clean` (zero proprietary bytes): **`CRC-16/BUYPASS = 0x5fda`**, `XMODEM = 0xc377`, SHA-256 `392dc6a3abd286f290e009f9d1a6c68463efaa1575f2234e4d5c3dd50dc48b32` (embeds hardened `BCM59121 B0` `CRC=0xfc5b`, `text=27,456 B`, `bss=3,312 B`, `min_sp=0x20000e0c` = `108 B` untouched margin above `_ebss`).
>   - `BCM_FW=oem` (with locally extracted Stock `0x402c` BCM payload): **`CRC-16/BUYPASS = 0xdc20`**, `XMODEM = 0x592b`, SHA-256 `e2d86ed7c86b12ba5785064560c25beb270d086644fb5107b69956050853c7ac` (verified in coupled 2-MCU `M7_coupled_oem_bcm`).
>   - `poe_tool_mips_4kec`: `450,544 B`, SHA-256 `b57354e28efc3b349c04b71f5110bb1ce194e11ad3c5e318c6cd5489a676098d` (enforces `TIOCEXCL` + `flock` on `/dev/ttyS1`).
> - **Live Production Switch (`192.168.1.20`):** Running Round 3.2 `BCM_FW=clean` (`CRC-16/BUYPASS = 0x565d`, SHA-256 `5d46604ca4381892a79fc64391be107ff802aada700236af973bbec01be65c3e`, embedding clean-room `BCM59121 B0` `CRC=0x76d2`, `40,960/40,960 B` readback verified, `ok=24/24`, untouched during offline audit).

> **Safety Notice**: All builds and simulations run offline. Do **not** flash a live switch unless you intend to erase its APROM via the `0xE0 C0 AA` LDROM IAP sequence. OEM reference binaries and extracted `BCM59121` blobs are excluded by `.gitignore` and must stay strictly local.

## Directory Layout
- `linker/m0516lde1.ld` — 40 KiB APROM (`0x00000000..0x00009FFF`), 4 KiB SRAM (`0x20000000..0x20000FFF`, `_estack = 0x20000FB0`).
- `linker/oem_patch_2way.ld` — Track A diagnostic overlay linked at `0x00008A80` (unused APROM window).
- `include/m0516_regs.h` — Nuvoton M0516LDE MMIO, pinmux, `SPI_TX0 (+0x20)`, `SYS_BODCR`, FMC, DataFlash (`0x1F000`/`0x1F080`/`0x1F260`/`0x1F800`/`0x1FC00`), and board pins.
- `include/hal_m0516.h`, `src/hal_m0516.c` — Centralized HAL with Stock OEM-exact `UART1` (`HXT`, `BAUD=0x25`, sticky `UART_FSR` W1C clear, bounded RX drain), `TMR0` (`HXT`, `0x2EE0`, bounded CPU-spin fallback), `SPI0` LED shift-out (`CNTRL=0x46`, `CNTRL2=0x100`, `3 × 8-bit`, `P1.4` latch, `P0.0` `OE#`), `I2C0` direct `SLA+R` + `i2c0_bus_recover()` (with WDT kick), bounded FMC/UART/SPI0 timeouts, `CLK_CLKDIV=0`, `CLK_CLKSEL1=0x3` (`WDT_S=11` = internal `10 kHz LIRC`), WDT enable (`~1.6 s`, `WTRE=1`), `BOD_IRQHandler`, `CONFIG0`/`CONFIG1` preservation, and LDROM handoff.
- `include/bcm59121.h`, `src/bcm59121.c`, `src/bcm59121_fw.S` — Broadcom `BCM59121 B0` I2C driver (`0x20..0x3E`, 256-chunk RAM loader with 3-try `0x7F` broadcast NACK fast-abort + WDT kick + non-blocking per-chip reload, **all-3-chip live B0 BootROM `SLA+R` signature detection** `rx[0]==0 && rx[1]==0 && rx[12]==0x80 && (rx[6]&7)==0` plus legacy `(rx[0]&0x8F)==0x80`, exact live `0x26` 71 B config push, `0x8B` trigger, exact live `0x69` 139 B LE telemetry parser, one-shot action clearing, power-grant bit 0, `0x50`→`0xB3` reset, shared `5 B` pack/unpack helpers).
- `include/poe_proto.h`, `src/poe_proto.c` — Full 12-byte UART1 (`19200 8N1`) protocol handler:
  - OpenWrt `realtek-poe` Broadcom dialect (`0x00`, `0x02`, `0x10`, `0x11`, `0x13`, `0x15`, `0x16`, `0x17`, `0x18`, `0x1A`, `0x1C`, `0x20`, `0x21`, `0x23`, `0x25`, `0x26`, `0x28`, `0x2B`, `0x30`), including 4-port packed commands and `0x7F` ALL-port selectors.
  - OEM/extended commands (`0x03`, `0x05..0x0E` incl. `0x0A`/`0x0E`, `0x1B`, `0x22`, `0x27`, `0x29`, `0x2A`, `0x2E`, `0x40..0x47`, `0x50..0x55`, `0xE0`) with consistent **`log_to_phy()`** port-map translation across `0x00`, `0x03`, `0x05`, `0x10`, `0x11`, `0x13`, `0x15`, `0x16`, `0x1A`, `0x1C`, `0x21`, `0x25`, `0x26`, `0x28`, `0x29`, `0x30`.
  - Read-only 2-way diagnostic opcodes (`0x60..0x63`).
  - Anti-chatter priority budget shedding matching OpenWrt `realtek-poe` & H3C wire semantics (`0..1=Low → 2=High → 3=Critical` kept last, tie-breaking `lan24 → lan1`, with `10 s` hysteresis auto-recovery; cleared on `0x00`/`0x03`/`0x05`/`0x06`/`0x18`).
- `src/startup_m0516.c`, `src/main.c` — ARMv6-M startup bringing `UART1` (`128 B` RX ring) up immediately after `TMR0`, `SPI0` LED updates per poll cycle, `WDT` boot enable, `50 ms` UART1 inter-byte timeout, CRC-protected dual-page DataFlash v7 persistence (`0x1F000`/`0x1F080`/`0x1F260`/`0x1F800`, preserving `disconnect_type`, `rev_map`, and factory port map), compile-time & linker SRAM stack-margin checks (`poe_state_t <= 3456 B`, `bss = 3,312 B`, `>= 512 B` linker-enforced stack margin).
- `src/oem_patch_2way.c` — Track A diagnostic overlay for stock OEM `1.4.0 B3` (`CRC-16/BUYPASS = 0xa144`, live-proven).
- `tools/extract_bcm59121_blob.py`, `tools/pack_poe_image.py`, `tools/patch_oem_2way.py` — Deterministic extractor, packer, patcher, and CRC verifier.
- `tools/poe_tool.c`, `tools/poe_uart_iap.py` — Standalone POSIX C23 and Python UART IAP tools (`dry-run`, `probe [--patch]`, `diag [--burst N]`, `dump`, `reset-chip --mask <hex>`, `flash [--verify-patch]`, `b64dec`).
- `tools/sim_m0516_*.py` — Unicorn ARMv6-M HIL simulation & stress suites.
- `tests/test_poe_firmware.c` — Host C23 ASan/UBSan unit tests (`6/6`, incl. `log_to_phy` parity on `0x16`/`0x25`/`0x26`/`0x28`).

## Build & Verify
```sh
make BCM_FW=clean all patch-oem poe-tool test   # Zero-proprietary-byte build (CRC=0x5fda)
make verify-oem                                 # Verify CRCs on OEM, built images, and IAP dry-runs
make repro                                      # Double clean-rebuild SHA-256 parity check
make sim                                        # Unicorn/PTY HIL suites (Suites 1..12)
```
For `BCM_FW=oem` (default fallback), first extract the local BCM59121 payload:
```sh
python3 tools/extract_bcm59121_blob.py ../backups/poe_firmware/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin
```
