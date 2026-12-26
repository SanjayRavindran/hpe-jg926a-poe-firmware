# JG926A Nuvoton M0516LDE1 PoE+ MCU Firmware — Full REA & Clean-Room Reconstruction Report

**Target**: HPE OfficeConnect 1920-24G-PoE+ 370W (`JG926A`) PoE Daughterboard  
**Live MCU**: Nuvoton `M0516LDE1` (ARM Cortex-M0, ARMv6-M Thumb) + 3× Broadcom `BCM59121 B0` (`device_id = 0xE121`)  
**Firmware Version**: `1.4.0 B3` (Comware PSE version `140`, OpenWrt `realtek-poe` reports `"v20.3"`)  
**Date**: 2026-12-26  
**Safety Status**: All OEM blobs preserved read-only (`chmod 444`). Live switch (`192.168.1.20`) was **NOT** reflashed.

---

## 1. OEM Firmware Inventory & Integrity (Read-Only Reference)

Extracted from `stock_firmware/JG926A-CMW520-R1120.bin` (`12,631,040 B`, SHA-1 `dd5dc43e66842fd82ce01d612995373a5b1b1bc9`, build `2018-04-28`) and cross-checked byte-for-byte against `stock_firmware/1920-48G-PoE-370W-JG928A_5.20.R1121.zip` (`2019-01-12`, SHA-1 `bf5d83a0da1c26cf2444dad3cc426379627dfd1f`). Both `SMB PSE APP` slots are **byte-for-byte identical** across `R1120` and `R1121`.

| File (`backups/poe_firmware/`, `chmod 444`) | Slot / Target | Size | Header `CRC-16/XMODEM` | Trailer `CRC-16/BUYPASS` | SHA-256 |
|---|---|---:|---|---|---|
| `jg926a_poe_m0516lde1_1.4.0_b3_h3c.bin` | `0xff000002`, `M0516LDE1` + `BCM59121 B0` | `41,300 B` | `0xf566` | — | `927a85eccd83d0ecbd25ae510b86bb062392d97cfeadfc3a91360610916f4c53` |
| `jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin` | Raw APROM (`0x0000..0x9FFF`) | `40,960 B` | — | `0x2b75` | `b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2` |
| `jg926a_poe_m058lan_1.3.0_b3_h3c.bin` | `0xff000001`, `M058LAN` + `BCM59111 A0` | `33,108 B` | `0x068e` | — | `6e317e794d4f58805c723bf2502c69edd524ea40d8288ba7b0bd09eb093998b6` |
| `jg926a_poe_m058lan_1.3.0_b3_raw_32k.bin` | Raw APROM (`0x0000..0x7FFF`) | `32,768 B` | — | `0x38ab` | `e1f8bf1bc84bc663cd6e12f121a5735ede6bc929b1c2d165f5fa5a2a03553472` |

### Cryptographic Signing Verdict
**Neither controller firmware is cryptographically signed.** No RSA, ECDSA, SHA-256, or HMAC is present anywhere in either image or in Comware's updater:
1. **H3C `0x154`-byte `SMB PSE APP` header** (`+0x14e..0x14f` BE): plain **`CRC-16/XMODEM`** (`poly=0x1021, init=0x0000, refin=False, refout=False, xorout=0x0000`) over the full raw APROM payload.
2. **APROM trailer** (last 2 bytes BE: `0x9ffe..0x9fff` / `0x7ffe..0x7fff`): plain **`CRC-16/BUYPASS`** (`poly=0x8005, init=0x0000, refin=False, refout=False, xorout=0x0000`) over `0..len-3`.
3. **Host UART 12-byte frames**: `byte[11] = sum(byte[0..10]) & 0xFF`.

---

## 2. REA / Ghidra 12.2 Decompilation Summary
- Wrapper tool: `analysis/make_m0516_elf.py` → `analysis/poe_m0516lde1.elf` (ELF32 little-endian ARM, `Tag_CPU_name: "Cortex-M0"`, `Tag_CPU_arch: v6S-M`, entry `0x000000d5`, SHA-256 `eec44c4d455ef805633df6b9beae8ceb73358d001aea4fc5e38715493445b6b1`). Byte-identical `40,960 B` roundtrip verified via `arm-none-eabi-objcopy`.
- **REA Evidence IDs**:
  - `binary_overview`: `ev_e8f03389e668933e00131344ac53d302eb727bd5f5ba15f0e1695041c1aa6614`
  - `decompile_all`: `ev_788ec7cc7ab64a692898abb41cb94a031e092207377e397ae47113d3a7203ca5`
- **Coverage**: `221` functions discovered; **`214` decompiled** to `analysis/poe_m0516lde1_decomp/functions/*.c`; `7` functions (`0x10d8`, `0x1490`, `0x2514`, `0x2798`, `0x2c60`, `0x473c`, `0x48b0`) failed Ghidra's Thumb `__ARM_common_switch8` jump-table recovery and were disassembled directly via `arm-none-eabi-objdump -D -b binary -m arm -M force-thumb`.

---

## 3. Memory Map, Vector Table & Nuvoton M0516LDE1 Hardware Map

### APROM / SRAM / DataFlash Layout
| Region | Address Range | Size | Purpose |
|---|---|---:|---|
| Vector table | `0x00000000..0x000000BF` | `192 B` | `Initial_SP = 0x20000FB0`, `Reset_Handler = 0x000000D5`, 32 IRQs |
| Code + rodata | `0x000000C0..0x000089FF` | `35,136 B` | Bare-metal C (ARM/Keil scatterload @ `0x89A0..0x89BB`) |
| Padding | `0x00008A00..0x00009EFF` | `5,376 B` | `0x00` / `0xFF` |
| Metadata block | `0x00009F00..0x00009FFD` | `254 B` | `59121`, `B0`, `DUAL`, `1.4.0`, `B3`, `400K`, `YES`, `M0516LDE1`, `Custom Features`, `LED_SUPPORT` |
| Trailer CRC | `0x00009FFE..0x00009FFF` | `2 B` | `CRC-16/BUYPASS` BE (`0x2b75`) |
| SRAM `.data` | `0x20000000..0x200000AB` | `172 B` | Initialized from flash `0x89BC` |
| SRAM `.bss` | `0x200000AC..0x20000FFF` | `3,924 B` | Zero-filled at boot |
| DataFlash global cfg | `0x0001F000..0x0001F07F` | `128 B` | Loaded to `0x20000360` |
| DataFlash port cfg | `0x0001F080..0x0001F25F` | `480 B` | 96 ports × 5 B → `0x20000180` |
| DataFlash port map | `0x0001F260..0x0001F2BF` | `96 B` | 96 ports × 1 B → `0x20000440` |
| DataFlash factory map | `0x0001F800..0x0001F8C3` | `196 B` | Loaded to `0x20000B00`, validated by magic `0xDEAD` |

### Key Active Vectors
`BOD` (`0x0315`), `WDT` (`0x1C3D`), `EINT0` (`0x11B1`), `EINT1` (`0x11CD`), `GPIOP0P1` (`0x12B1`), `GPIOP2P3P4` (`0x12D5`), `TMR0` (`0x1BF5`), `UART0` (`0x1C0D`), `UART1` (`0x1C25`), `SPI0` (`0x18C1`), `SPI1` (`0x18E5`), `I2C0` (`0x15AD`), `I2C1` (`0x1589`), `PWRWU` (`0x1885`).

### Peripherals & Pins
- **Clock**: `48 MHz` PLL (`FUN_00000b58(48000000)`), `TMR0` = `1000 Hz` (`1 ms` system tick).
- **Host UART1** (`0x40150000`): `19200 8N1` (`0x4b00`), `P1.2/P1.3` (`SYS_P1_MFP = (SYS_P1_MFP & ~0xC) | 0xC00`). *(Corrected from early assumption of `UART0`.)*
- **PSE I2C0** (`0x40020000`): `400 kHz` (`I2CLK = 29`), `P3_MFP` (`0x5000003c`).
- **Slave I2C1** (`0x40120000`): enabled when `P2.7 == 0`, 7-bit address `0x20 + P2[4:2]`.
- **PSE Reset GPIO**: `P2.5` (`0x25`) — driven low `2 ms`, high `50 ms` (`FUN_00003f14`).
- **Status LED GPIO**: `P3.0` (`0x30`) — toggled by heartbeat timer.
- **FMC Controller** (`0x5000C000`): `ISPEN` enabled for DataFlash config reads/writes and CONFIG0 readback (`0x300000`).

---

## 4. Broadcom BCM59121 I2C Subsystem & State Machine
- **Auto-probe (`0x1908.c`)**: scans 7-bit I2C addresses **`0x20, 0x22, ..., 0x3E`** (step `+2`, max `12` chips = `96` ports; JG926A populates `3` chips = `24` ports).
- **4-stage non-blocking state machine (`0x22b4.c`)**:
  - State `0`: idle / tick wait (`0x3ca0.c`)
  - State `1`: push per-chip config command **`0x26`** (`0x1fd4.c`)
  - State `2`: write register **`0x8B = 0x01`** to trigger telemetry snapshot (`0x1fa4.c`)
  - State `3`: read packet **`0x69`** (`0x1d58.c`, `139 B` LE `uint16_t` telemetry) → `0x20` B status (`0x200004A0`, 4 B/port: **`s[3] & 7` = status**), `0x21` = `reset_cause` (`0x4000F01C` → `0x20000CE4[chip]`), `0x60` B telemetry (`0x20000680`, 12 B/port), **`0x82` = `power_bank`** (`0x4000600C & 7` → `0x20000093`), `0x83..0x8A` = latched events (`0x20000C84`).
- **IEEE 802.3af/at Class Power Table** (`0x8970`, `uint8_t[8]`, units `0.1 W`): **`{162, 42, 74, 162, 162, 162, 162, 162}`**. Mode power table (`0x8978`, `uint16_t[4]` LE): **`{225, 265, 312, 370}`**.
- **Temperature Note**: `BCM59121 B0` exports its per-port sensor (`0x856C`, ref `0x06A5` = 1701) at `+4..+5` LE rather than chip die temp (`0x4000C020`, ref `0x045C`). Stock H3C `M0516` opcode `0x30` (`0x329C`) applies the legacy `120 - ((0x04AD - raw) * 3) / 20` formula directly, returning `0x00CD` (`205 °C`) on live `192.168.1.20`.
- **Full BCM59121 B0 Documentation**: see [jg926a-bcm59121-b0-complete-reference.md](jg926a-bcm59121-b0-complete-reference.md), [jg926a-bcm59121-b0-lifecycle-and-quirks.md](jg926a-bcm59121-b0-lifecycle-and-quirks.md), and [jg926a-bcm59121-b0-live-validation.md](jg926a-bcm59121-b0-live-validation.md).

---

## 5. Host 12-Byte UART Protocol (`0x1490`) & Comware `0xE0` IAP Updater
- **Framing**: Fixed `12` bytes. `rx_len < 12` → `tx[0] = 0xFD`. Bad `sum(rx[0..10]) & 0xFF` → `tx[0] = 0xFE`. Normal reply echoes `tx[0]=rx[0]`, `tx[1]=rx[1]`, `tx[11]=sum(tx[0..10]) & 0xFF`.
- **Command Dispatch**:
  - `0x02..0x0E`: port enable / map / limit / priority writes (`0x1490` → `0x2514` / `0x2c60`)
  - `0x10..0x1E`: detection / class / PoE+ / global mgmt / budget+guard / save / reset (`0x14/17/18/1B` → `0x2514`)
  - `0x20..0x2E`: system info (`0x20` → `v20.3`, `0xE121`, `24` ports), port cfg/power queries, 8-port status (`0x2A`), port map (`0x2E`)
  - `0x30..0x3E`: per-port status (`0x2ec8`)
  - `0x40..0x4F`: extended control (`0x2798`)
  - `0x50..0x5F`: extended read (`0x3484`)
  - `0xE0`: system / LDROM / reset subcommands (`0xC0` clear/LDROM, `0xE0` status, `0xF0` reset)
- **Comware UART IAP Sequence (`drv_poe_pb_pse_firmware_comsend` @ `0x8182ac04` in `comware.app`)** — *destructive & write-only (no flash-read opcode)*:
  1. `drv_poe_pbcom_pse_clear_config` + `1 s` wait
  2. `drv_poe_pbcom_pse_clear_image`: `E0 C0 AA FF FF FF FF FF FF FF FF 42` + `1.5 s` wait
  3. Wait for `0x20` silence (LDROM `v17.1` triggers full **80-page APROM erase** `0x0000..0x9FFF`; mandatory **`18.5 s` wait** after `E0 C0 AA`).
  4. Stream `40,960 B` as **`683` chunks**: `0xE0 0x80 <addr_hi> <addr_lo> <up to 60 B>` with **`120 ms` chunk pacing**. *(Corrected from early 5-byte-frame assumption; proven from LDROM `v17.1` REA & live Milestone-2 flash.)*
  5. Wait `5 s` → send `0xE0 0x40` → wait `10 s` → up to `10 × 2 s` retry polls on opcode `0x20`.

---

## 6. Clean-Room Reproducible C23 Codebase (`poe-firmware-m0516/`)
Migrated to **C23 (`-std=c23`)** and hardened to close all Tier 1 + Tier 2 gaps vs Stock OEM `1.4.0 B3` and live `BCM59121 B0` silicon (2026-12-26). Kept strictly local/offline (**not pushed to GitHub**; `.gitignore` excludes `build/` and `blobs/*.bin`):
- **Toolchain**: `arm-none-eabi-gcc 14.2.1` (`-mcpu=cortex-m0 -mthumb -std=c23 -Os -Wall -Wextra -Werror -Wundef -Wstrict-prototypes -ffile-prefix-map=$(CURDIR)=. -Wl,--gc-sections,--build-id=none`), `gcc 15.2.0`, `mips-openwrt-linux-musl-gcc 14.3.0`.
- **Size**: `text = 25,568 B` (`9,696 B` code/rodata + `15,872 B` `BCM59121 B0` RAM payload), `data = 0 B`, `bss = 3,296 B` (`720 B` stack margin below `0x20000FB0`, compile-time `static_assert(sizeof(poe_state_t) <= 3200u)`).
- **Hardening, Real-Silicon Alignment & Stock Parity**:
  - Exact live `BCM59121 B0` wire formats: `0x26` `5 B` port cfg (`59 9b 4d <p> <p>`), `0x69` `139 B` (`0x21=reset_cause`, `0x82=power_bank`, `s[3]&7=status`, **LE `uint16_t`** `V/I/T/P`), one-shot `action_flags` clearing (`~0x7E`), power-grant bit `0`, `0x50`→`0xB3` chip reset, non-blocking per-chip RAM reload.
  - `WDT` enabled at boot (`~1.6 s`, reset-on-timeout, W1C-safe kicks), `SPI0` (`SPI_TX0 @ +0x20`) LED shift-out + `P0.0` latch, safe `BOD_IRQHandler` W1C clear.
  - Full `480 B` DataFlash per-port config persistence (`0x1F080`) + header (`0x1F000`) + `96 B` port map (`0x1F260`) protected by `CRC-16/BUYPASS`.
  - Real hardware budget shedding (`shed_masks[] = 1`, revokes grant bit `0`, sets turn-off bit `1`), plus `0x0A`, `0x0E`, `0x29`, and `log_to_phy` port-map indirection.
  - Clean-room blob extractor `tools/extract_bcm59121_blob.py` (`0x4B68..0x8967`, verifies `CRC-16/BUYPASS = 0x402C`).
  - `tools/poe_tool.c`: fixed `0x30` temperature print (`int16_t` BE instead of `int8_t`).
- **Host Unit Tests (`make test`, `gcc -std=c23 -fsanitize=address,undefined`)**: **6/6 PASS** (including live-captured `192.168.1.20` `0x69` packet replay, `5 B` pack/unpack, `0x0A`/`0x0E`/`0x29`, hardware `shed_masks[]`).
- **OEM & Built CRC Verification (`make verify-oem`)**: PASS on OEM `M0516LDE1` (`0x2b75`/`0xf566`), OEM `M058LAN` (`0x38ab`/`0x068e`), clean-room image (`0x8a14`/`0x9e9e`), Track A patched image (`0xa144`/`0xaa8b`), and `poe_uart_iap.py --dry-run`.
- **Reproducible Build (`make repro`)**: **100% bit-for-bit identical SHA-256 across clean rebuilds**:
  - `m0516lde1_poe.elf`: `3ddfebc149e649fda273de2819a58b68e249f09652f5066c77f343cec2a7d4b4`
  - `m0516lde1_poe_raw_40k.bin`: `40ade136d3617f6a75e7d17d8bfc063925417400074bb5f740876e77bde12530`
  - `m0516lde1_poe_h3c.bin`: `0dd80ffd94076efdfe3770d1233aac29246858b7562cf4e2130433167d637ee1`
  - `poe_tool_mips_4kec`: `8ca71cad437aea355115a9044566c70e2331a0cd178a90dfb8adc5568fb73222`
  - Track A `oem_1.4.0_b3_patched_2way_raw_40k.bin`: `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1`
  - Track A `oem_1.4.0_b3_patched_2way_h3c.bin`: `ce5e4a2413f75e733cb137dad1c239cf80ea19b521bcb762d606ba2c4d45adf1`

---

## 7. Live Silicon Verification, LDROM `v17.1` REA & LuCI Integration
- **Milestone 1 & Milestone 2 (COMPLETE — see `jg926a-poe-milestone2-live-flash-report.md`)**:
  - Live `0x55` confirmed **`SYS_PDID = 0x30005A00`** = genuine Nuvoton **`M0516LDE`** + **3× `BCM59121 B0`**.
  - Flashed Track A patched OEM `1.4.0 B3` (`c397573f...`, `CRC-16/BUYPASS = 0xa144`, `788 B` payload @ `0x8A80`, `683` chunks, `18.5 s` post-`E0 C0 AA` erase wait, `120 ms` chunk pacing). Live `0x20` = `v20.3`, `0x61` = `match=1`/`P2.3`, `0x63` = `chips=3`/`ports=24`/`marker='A'`.
- **Live Silicon Read-Only Backups (`backups/poe_firmware/`, `chmod 444`)**:
  - `jg926a_poe_m0516lde1_ldrom_4k.bin` (`4,096 B`, `v17.1`, SHA-256 `f327f893bf991983e1b65b2e02fd8d3079f9e71edc68524c4d650941c395607e`)
  - `jg926a_poe_m0516lde1_config01_8b.bin` (`8 B`, `CONFIG0=0xF82FFF7F`, `CONFIG1=0xFFFFFFFF`, SHA-256 `a36e47f455e12fb8744c74e156d394542061f671c599f781470c16c48bd87763`)
  - `jg926a_poe_m0516lde1_dataflash_4k.bin` (`4,096 B`, all `0xFF`, SHA-256 `f47a8ec3e9aff2318d896942282ad4fe37d6391c82914f54a5da8a37de1300c6`)
- **LDROM `v17.1` REA**: **`36/36` functions decompiled** via Ghidra 12.2 (`analysis/jg926a-poe-ldrom-rea-report.md`). Confirms `CBS=01` enforced on every reset, `80 × 512 B` `CRC-16/BUYPASS` validation, `E0 C0` 80-page erase, and undocumented `0x09` safe-exit opcode.
- **OpenWrt `25.12.7` LuCI PoE UI (`luci-app-poe/README.md`)**: Native Overview widget (`28_poe.js`), **Network → PoE → Status** (`poe/status.js`) & **Configuration** (`poe/config.js`), persisted via `/etc/sysupgrade.conf`, plus `/usr/libexec/poe-verify.sh` boot self-heal (`ok=24/24`).
