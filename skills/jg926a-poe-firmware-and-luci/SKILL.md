---
name: jg926a-poe-firmware-and-luci
description: Develop, simulate in Unicorn, verify, and maintain the clean-room C23 Nuvoton M0516LDE + BCM59121 B0 PoE MCU firmware, Track A 2-way diagnostics (0x60..0x63), LDROM v17.1 UART IAP tooling, and OpenWrt LuCI PoE UI for the HPE JG926A.
---

# HPE JG926A PoE MCU Firmware, LDROM IAP & LuCI UI

Development, simulation, verification, and maintenance runbook for the **Nuvoton M0516LDE + 3× Broadcom BCM59121 B0** PoE+ subsystem (`poe-firmware-m0516/`) and OpenWrt LuCI PoE UI (`luci-app-poe/`) on the **HPE OfficeConnect 1920-24G-PoE+ 370W (JG926A)**.

> **Safety Rule**: All builds, ASan/UBSan tests, and Unicorn hardware simulations run strictly **offline on `.15`**. Do **NOT** flash the live core switch (`192.168.1.20`) or push `poe-firmware-m0516/` (or any OEM/extracted blobs) to GitHub without explicit user approval.

## 1. Hardware & Memory Architecture
- **MCU**: Nuvoton **`M0516LDE`** (`SYS_PDID = 0x30005A00`, ARM Cortex-M0 ARMv6-M Thumb, 48 MHz PLL from 12 MHz HXT).
  - **APROM**: `0x00000000..0x00009FFF` (`40 KiB` LDROM-verified image window; `CRC-16/BUYPASS` BE trailer at `0x9FFE..0x9FFF`).
  - **SRAM**: `0x20000000..0x20000FFF` (`4 KiB`, `_estack = 0x20000FB0`).
  - **DataFlash**: `0x0001F000..0x0001FFFF` (`4 KiB`: global cfg `0x1F000`, port cfg `0x1F080`, port map `0x1F260`, factory map `0x1F800`, IAP flag `0x1FC00`).
  - **LDROM**: `0x00100000..0x00100FFF` (`4 KiB`, `v17.1`, `4,044 B` used, `SP=0x20000728`, `Reset=0x000000D5`, `36/36` functions decompiled via REA/Ghidra 12.2).
  - **CONFIG0/1**: `0x00300000` = `0xF82FFF7F` (`LOCK=1` unlocked, `CBS=01` boot from LDROM w/ IAP, `CBODEN=0` BOD enabled), `0x00300004` = `0xFFFFFFFF`.
- **Host / PSE Buses & Pins**:
  - Host **UART1** (`0x40150000`, P1.2/P1.3): `19200 8N1`, fixed 12-byte frames (`byte[11] = sum(byte[0..10]) & 0xFF`; `0xFD` short-frame, `0xFE` bad checksum).
  - PSE **I2C0** (`0x40020000`, P3.4/P3.5): `400 kHz`, scans `0x20..0x3E` (step `+2`). JG926A populates **3× `BCM59121 B0`** (`0x20`, `0x22`, `0x24`, `device_id = 0xE121`).
  - **SPI0** (`0x40030000`, P1.5/P1.7, `CNTRL=0x46`, `CNTRL2=0x100` `NOSLVSEL`, latch **`P1.4`**, `OE#` **`P0.0=0`**): `3 × 8-bit` LED shift register.
  - **GPIOs**: `P2.0` active-low Global Disable, `P2.1` Fault/Alert output, `P2.5` PSE hardware reset (low `2 ms` → high `50 ms`), `P2.6` feature strap, `P2.7` UART1 master (`1`) / I2C1 slave (`0`), `P3.0` heartbeat LED.
- **Broadcom `BCM59121 B0` RAM Blob**:
  - `15,872 B` (`0x3E00`) embedded at OEM APROM offset `0x4B68..0x8967`, zero-padded to `16 KiB` with `CRC-16/BUYPASS = 0x402C` BE at `0x3FFE..0x3FFF`.
  - Loaded via I2C broadcast `0x7F`: `256 ×` `0x70 0x80 <hi> <lo> <64 B>`, then exec `0x70 0x40` + `1600 ms` delay.
  - Runtime packets: **`0x26`** (`71 B` config push: `5 B` port cfg `b[0]=(class_en<<6)|(det<<3)|en`, `b[1]=(prio<<6)|(ltype<<4)|(mode<<2)|pair`, `b[2]=limit_02w`, `b[3]=(4p<<7)|pair_a`, `b[4]=bt|pair_b`; live `59 9b 4d <p> <p>`), `0x8B 0x01` (telemetry trigger), **`0x69`** (`139 B` telemetry read: `s[3]&7=status`, `0x21=reset_cause` [`0x4000F01C`], `0x22..0x81` **LE `uint16_t`** `V/I/T/P`, `0x82=power_bank` [`0x4000600C & 7`], `0x83..0x8A` latched events).
  - Temperature quirk: `BCM59121 B0` exports per-port sensor (`0x856C`, ref `0x06A5` = 1701) rather than chip die temp (`0x4000C020`, ref `0x045C`). Stock H3C `M0516` opcode `0x30` (`0x329c`) applies `120 - ((0x04AD - raw_temp) * 3) / 20`, producing `0x00CD` (`205 °C`) on live `192.168.1.20`.
  - Complete BCM59121 B0 docs: `analysis/jg926a-bcm59121-b0-complete-reference.md`, `jg926a-bcm59121-b0-lifecycle-and-quirks.md` (`112/112` functions), `jg926a-bcm59121-b0-live-validation.md`.

## 2. LDROM `v17.1` IAP Protocol & Proven Timing Rules
Verified from full `36/36` Ghidra decompilation (`analysis/jg926a-poe-ldrom-rea-report.md`) and live Milestone-2 flash:
- **Brick-resistant**: LDROM enforces `CONFIG0` bit 7 = `0` (`CBS=01`) on every reset and validates `*(0x1FC00) != 0xDEADBEEF` AND `CRC-16/BUYPASS` across `80 × 512 B = 40,960 B` (`0x0b74(0x50)`) before jumping to APROM.
- **Exit LDROM safely without erasing**: send 12-byte frame with opcode `0x09` (reboots to APROM if valid).
- **Mandatory IAP timing** (used by `tools/poe_tool.c` and `tools/poe_uart_iap.py`):
  1. Comware 3-try `0x20` silence check / handoff via `E0 E0 AA` (clear cfg) + `E0 C0 AA` (triggers full **80-page APROM erase** `0x0000..0x9FFF`).
  2. **Wait `18.5 s` after `E0 C0 AA`** before sending chunk 0 (shorter waits fail with LDROM `0xAF`).
  3. Stream `683` chunks (`E0 80 <hi> <lo> <up to 60 B>`) with **`120 ms` chunk pacing**.
  4. Send commit `E0 40`, then run **10-retry × `2 s` post-commit `0x20` poll**.
- **Unsigned images**: H3C `SMB PSE APP` header uses `CRC-16/XMODEM` (`+0x14E..0x14F` BE); raw APROM uses `CRC-16/BUYPASS` (`0x9FFE..0x9FFF` BE). No RSA/ECDSA/HMAC exists.

## 3. Track A Diagnostic Opcodes (Live-Proven Fallback)
Minimal `788 B` payload (`src/oem_patch_2way.c`) linked at `0x00008A80`, hooked at `0x14FE..0x1505` inside OEM `1.4.0 B3` (`CRC-16/BUYPASS = 0xa144`, `SHA-256 = c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1`):
- `0x60`: Safe 8 B readback (`rx[2..5]` = BE32 address; APROM, SRAM, DataFlash, LDROM, `CONFIG0/1`; strict 4 B alignment for FMC).
- `0x61`: Live APROM `CRC-16/BUYPASS` check (`tx[3..4]=calc`, `tx[5..6]=stored`, `tx[7]=match`, `tx[8..10]="P2\x03"`).
- `0x62`: Read 7 B raw slice from OEM `BCM59121` RAM tables (`sel=0` status `0x4A0`, `sel=1` telem `0x680`, `sel=2` chip `0xCF0`).
- `0x63`: Health summary (`num_chips=3`, `num_ports=24`, `dirty`, `mode`, `bank`, `limit_mode`, raw `P2` pins, marker `'A'`).

## 4. Clean-Room C23 Codebase (`poe-firmware-m0516/`)
Offline-hardened bare-metal **C23 (`-std=c23`)** firmware (**live on `192.168.1.20` with `BCM_FW=clean` Round 3.1**, `CRC-16/BUYPASS = 0x44a6`, raw SHA-256 `06465575c3a71378bef5afa20d2af6c733acbb561ec1567e71caf9a23e63b2cc`, embedding clean-room `BCM59121 B0` `CRC=0x6ac5`, `tag=CR.3`, `chips=3` [`0x20`/`0x22`/`0x24`], `i2c_err_cnt=0`, `bcm_reload_cnt=1->2` verified via live `0x50 --mask 0004` Chip-2 reset + BootROM auto-reload at `16 s`, live temps `202–203 / 197–198 / 192 °C` [`≤ 1 °C` spread matching stock!], `CONFIG0/1` untouched `0xf82fff7f/0xffffffff`, `poe_tool diag --burst 100` 0 failures, live `P01`/`lan23` `01 30 30 01` Low-R vs `23/24` Open `01 10 30 01`, `ok=24/24`, 3-chip `lan24`/`lan16`/`lan1` disable/enable + `poe reload` OK, **zero** post-start `realtek-poe` warnings; `BCM_FW=oem` rollback SHA-256 `a8e971b1b7b69060b8f03b3fe294ffc83d1f9a6dc1597da3fce49f68c0d0a1df`) (`arm-none-eabi-gcc -mcpu=cortex-m0 -mthumb -std=c23 -Os -Wall -Wextra -Werror -Wundef -Wstrict-prototypes`):
- **Footprint**: `text = 26,480 B` (`10,608 B` code/rodata + `15,872 B` BCM59121 blob), `data = 0 B`, `bss = 3,296 B` (`min_sp = 0x20000DB0`, `208 B` live stack headroom above `_ebss = 0x20000CE0` in Round 6/7).
- **Key safety invariants & Stock OEM parity**:
  - Centralized `include/hal_m0516.h`; `UART1` brought up immediately after `TMR0` (before FMC/SPI0/I2C0/PSE reset/probe); Stock OEM-exact `UART1` (`HXT`, `BAUD=0x25`, sticky `UART_FSR` W1C clear, bounded 32-byte RX drain), `TMR0` (`HXT`, `0x2EE0`, bounded CPU-spin fallback in `hal_delay_ms()`), `SPI0` (`SPI_TX0 @ +0x20`, `CNTRL=0x46`, `CNTRL2=0x100`, `3 × 8-bit`, `P1.4` latch, `P0.0` `OE#`), `I2C0` direct `SLA+R` + `i2c0_bus_recover()` (with WDT kick), `3`-try `0x7F` broadcast NACK fast-abort; `CLK_CLKDIV=0`, `CLK_CLKSEL1=0x3` (`WDT_S=11` = internal `10 kHz LIRC`, `TMR0_S=0`, `UART1_S=0`); `WDT` enabled at boot (`~1.6 s`, `WTRE=1`, W1C-safe kicks inside `hal_delay_ms()`); safe `BOD_IRQHandler` W1C clear.
  - Bounded `fmc_wait_ready()` (`100,000` iters) & stale W1C `ISPFF` clear; bounded `hal_uart1_write()`; `CONFIG1` preserved in `hal_fmc_check_config0()`.
  - Authentic `BCM59121 B0` wire format (`59 9b 4d <p> <p>`, `0x21=reset_cause`, `0x82=power_bank`, `s[3]&7=status`, LE `V/I/T/P`), one-shot `action_flags` clearing (`~0x7E`), power-grant bit `0`, `0x50`→`0xB3` chip reset, non-blocking per-chip RAM reload.
  - `50 ms` UART1 inter-byte timeout (`0xFD`); full `480 B` DataFlash per-port config persistence (`0x1F080`) + header (`0x1F000`) + `96 B` port map (`0x1F260`) with `CRC-16/BUYPASS`.
  - Compile-time `static_assert(sizeof(poe_state_t) <= 3200u, ...)`, `pse_status_t`/`poe_mode_t` `: uint8_t` enums, `nullptr`, `constexpr`, `[[nodiscard]]`, `[[noreturn]]`.
- **Full OpenWrt `realtek-poe` Broadcom-dialect + OEM parity**: `0x00`, `0x02`, `0x03`, `0x05..0x0E` (incl. `0x0A`/`0x0E`), `0x10`/`0x13` (`0x7F` ALL-port), 4-port packed `0x11`, `0x15`, `0x1A`, `0x1C`, `0x28`, `0.2 W` `0x16`, `0x17`, `0x18`, `0x1B`, `0x20..0x2B` (incl. `0x29`, live `uvlo`/`ovlo`/`limit_mode` in `0x2B`), `0x30`, `0x40..0x55`, `0x60..0x63`, `0xE0`. Priority shedding latches hardware `shed_masks[]`, revokes grant bit `0`, and sets turn-off bit `1` (`0=Low` shed first → `3=Critical` kept last; cleared on `0x00`/`0x03`/`0x05`/`0x06`/`0x18` to prevent relay chatter).
- **Clean-room blob extraction** (`blobs/*.bin` is gitignored) & **`BCM_FW` build switch**:
  - `BCM_FW ?= oem` embeds the extracted vendor blob (`blobs/bcm59121_b0_payload_15872.bin`); `BCM_FW=clean` embeds `../bcm59121-firmware/build/bcm59121_b0_clean_15872.bin` (zero proprietary bytes).
  - `bcm59121_build_fw_chunk()` computes chunk-255 `CRC-16/BUYPASS` dynamically over `payload[0..15871]` + 510 zero pad bytes (`0x402c` for OEM blob, `0x6ac5` for clean-room blob).
  - Non-blocking per-chip BootROM reload triggers on both Stock `(rx[0] & 0x8F) == 0x80` AND real live `BCM59121 B0` BootROM `SLA+R` signature `(rx[0] == 0x00 && rx[6] == 0x10 && rx[12] == 0x80)` (`00 00 00 00 00 00 10 00 00 00 00 00 80 00 00 00`).
  ```sh
  python3 tools/extract_bcm59121_blob.py ../backups/poe_firmware/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin
  make BCM_FW=clean all test   # zero-proprietary-byte build
  ```
- **Build & verify on build host**:
  ```sh
  cd <workspace>/poe-firmware-m0516
  make all         # Cortex-M0 ELF + 40 KiB raw + H3C container (CRC=0xfe16)
  make patch-oem   # Track A OEM 1.4.0 B3 patch (CRC=0xa144, bit-exact)
  make poe-tool    # Host ASan/UBSan + static MIPS 4KEc poe_tool (int16_t 0x30 fix)
  make test        # 6/6 host C23 ASan/UBSan unit tests (incl. live 0x69 replay)
  make verify-oem  # OEM + built CRCs + dry-run IAP checks
  make repro       # Double clean-rebuild SHA-256 parity check (run make poe-tool before sim!)
  make sim         # Unicorn/PTY HIL suites incl. Suite 11 (boot-to-shutdown) & Suite 12 (10/10 UART1 survivability, max_wdt_gap=350k instrs)
  ```
- **Standalone flasher (`tools/poe_tool.c`)**: Zero external deps beyond libc; built-in `CRC-16/BUYPASS`, `SHA-256`, `termios B19200 8N1 raw`, monotonic deadlines, `18.5 s` / `120 ms` / 10-retry defaults, Track A+B `probe --patch` / `flash --verify-patch`, `dump`, `reset-chip --mask <hex>`, and full live hardware `diag [--burst 50]`. Cross-compiled static musl `MIPS 4KEc` binary (`build/poe_tool_mips_4kec`, SHA-256 `4a5b549324261dd9eb6afdad743e716fc49315ebadc5beeb8918938c9fee58ea`).

## 5. Custom OpenWrt LuCI PoE App (`luci-app-poe/`)
Deployed to `192.168.1.20` (all 6 files persisted via `/etc/sysupgrade.conf` and `/etc/rc.local`):
- `/usr/share/rpcd/acl.d/luci-app-poe.json` (`poe.{info,debug}` read, `poe.{manage,reload}` write, UCI `poe`)
- `/usr/share/luci/menu.d/luci-app-poe.json` (**Network → PoE** with `Status` and `Configuration` tabs)
- `/www/luci-static/resources/view/status/include/28_poe.js` (Overview widget)
- `/www/luci-static/resources/view/poe/status.js` (5 s live `lan1`–`lan24` table, `Auto (up to 30.0 W)`, Enable/Disable, 2 s Power Cycle, Reload PoE)
- `/www/luci-static/resources/view/poe/config.js` (UCI global `budget`/`guard`, per-port `enable`/`poe_plus`/`priority`)
- `/usr/libexec/poe-verify.sh` (one-shot boot self-heal via `/etc/rc.local`, heals `realtek-poe-1.3.2` boot UART slips automatically)

Remember: after changing `menu.d`, clear `/tmp/luci-indexcache*`, reload `rpcd`, and open a **new browser tab** (or log out/in) to bypass LuCI's `sessionStorage` menu cache.

## 6. Clean-Room `LDROM` & `BCM59121 B0` Replacements
Live `192.168.1.20` is now running **both** clean-room `M0516LDE` (`BCM_FW=clean` Round 3.1, `CRC=0x44a6`) **and** clean-room `BCM59121 B0` (`CRC=0x6ac5`, idle `0 W` + real analog `P01`/`lan23` detection + live `0x50` Chip-2 reset/auto-reload `1→2` + 3-chip port toggle + `poe reload` + 100-frame burst verified); **`LDROM` remains untouched/untested**.

### A. Clean-Room `M0516LDE` `LDROM` (`untested/poe-ldrom-m0516/`)
- **Safety**: **Untested on live silicon** — kept under `untested/`. Do **not** overwrite live `LDROM` (`0x00100000..0x00100FFF`) without an external SWD programmer (`Nu-Link`) for recovery.
- **Footprint**: `2,160 / 4,096 B` (`data=0 B`, `bss=68 B`), `m0516lde1_ldrom_4k.bin` SHA-256 `6402e04aaa9c1119906cb12cfc5b5da92381aa9c5c4a9848fdbb5aee4131ee22`.
- **Parity & Improvements**: enforces `CONFIG0` `CBS=01` while **preserving `CONFIG1`**, verifies `*(0x1FC00) != 0xDEADBEEF` & 80-page `CRC-16/BUYPASS`, exact `0xAF`/`0xFE`/`0x09` replies (drains `TE_FLAG` on `0x09`), automatic `22.1184 MHz HIRC` fallback if `12 MHz HXT` fails.
- **Verification**: `make all test repro sim` → **`7/7` ASan/UBSan host tests**, `repro` bit-for-bit identical, **`8/8` Unicorn differential PASS** vs real `LDROM v17.1` (incl. `S7` 683-chunk PTY flash of Track B & `S8` dead-HXT fallback).

### B. Clean-Room Broadcom `BCM59121 B0` RAM Firmware (`bcm59121-firmware/`)
- **Status**: **LIVE-VERIFIED (ROUND 3.1) on 3× `BCM59121 B0` (`0x20`/`0x22`/`0x24`) on `192.168.1.20`** (`i2c_err=0`, `bcm_reload=1→2` on live `0x50 --mask 0004` reset + BootROM auto-reload at `16 s`, `DIAG PASS (0 failures)` on `100`-frame burst, live temps `202–203 / 197–198 / 192 °C`, live analog detection `P01`/`lan23` = `01 30 30 01` Low-R & `23/24` = `01 10 30 01` Open with `sample_cnt` advancing live on all 24 ports incl. post-reload Chip 2, `ok=24/24`, 3-chip `lan24`/`lan16`/`lan1` disable/enable + `poe reload` OK, zero post-start `realtek-poe` warnings; active PD load `> 0 W` remains to be validated).
- **Footprint**: `9,728 / 15,872 B` (`text=9,540 B`, `data=0 B`, `bss=1,208 B`, **`-38.7%` smaller** than Stock), `CRC-16/BUYPASS = 0x6ac5` (`bcm59121_b0_clean_15872.bin` SHA-256 `76c50c8b1f20a14dbd1bb3794538d27903751474700d6b715e276990a0dc7379`, `16k` SHA-256 `fac91886d38a6cd680a15dd258b0483425c45e64c8a883fde90247654aa65a53`).
- **Real-Silicon Parity Fixes**: `_estack=0x89E8`, `NMI_Handler` aliased to `IRQ1_PBank_Handler`, `SCB_SHPR3` SysTick prio `0xC0`, exact `0x47C2` BSC `IRQ0` (no `0x69` packing in ISR, `tx_len=0x98` keeps `AA` set), exact `0x488c`/`0x4950` `OTP_INDEX`-first read order + `word 22` high-port trim + `rev >= 3` `OTP_WR0` bandgap/ADC calibration, **real async `0x40000000` hardware detection (`0x6c02`/`0x6b98`/`0x6b54`/`0x6726`: `DET_PORT_CMD=1` → `IRQ3..10` bit 6 → `(DET_PORT_CMD&0xFF)>>4`, `500 ms` abort `=2`) + `0x71ea` 3-window RC sampler in `IRQ2` + `0x6fe4` idle setup (`s[2]|=0x30`) + `0x5902` `16×` boxcar + `FET` PG dropout**, redundant `bcm_class_step`/`bcm_check_power_bank` removed from `IRQ2` (`-22.6%` vs Stock), and `IRQ11` masked before `WDT` `0xB3` reset (`hw_reset()`).
- **Implemented Subsystems**: 31-entry vector table + `.otp_mirror` (`0x40C0..0x4137`), dynamic BSC slave `IRQ0` (`0x20/0x22/0x24`), `0x26`/`0x8B 0x01`/`0x69`, `0x7c20` PoE+ Class-4 limits, 8-port FSM (`500 ms` detect, `150/270/420/510 ms` 2-event class, `370 ms` inrush, `500 ms + 2.01 s` fault cooldown, Forced/Test), `IRQ1` power-bank HW/SW fast-shed + `0x4e9c` mode switch, full `0x4a06` OTP-calibrated `IRQ2` ADC/thermal/droop/hot-knee loop (all 29 regs byte-exact), `0x57ba` `DISC` polarity, `IRQ3..10` fault W1C map (inlined, faster than Stock), `IRQ11` WDT clear, `UVLO/OVLO` rail lockout, Global Disable pin enforcement, `0xB3` reset magic (live-proven end-to-end with M0516 BootROM auto-reload), bounded OTP busy wait.
- **Verification**: `make clean && make all test repro sim` → **`10/10` ASan/UBSan host tests**, `repro` bit-for-bit identical, **`17/17` head-to-head Unicorn benchmark PASS** vs Stock `0x402c` (`IRQ0 wr` `2,395 vs 3,347`, `IRQ0 rd` `5,600 vs 7,548`, `IRQ2` `1,182 vs 1,527`, `IRQ3` `41 vs 46`, `IRQ11` `4 vs 4`, `stack` `264 vs 116 B` / `1,328 B` avail, `S14` P0=`01 10 30 01`/P1=`01 30 30 01`/abort=`2`, `S15` E2E PoE+ Class-4 PD lifecycle, `S16` overload cooldown + PG dropout).

### C. All-Clean Triplet (`BCM_FW=clean`)
- `make -C bcm59121-firmware all && make -C poe-firmware-m0516 BCM_FW=clean all test` produces the **live-running** zero-proprietary-byte `40 KiB` image (`CRC-16/BUYPASS = 0x44a6`, SHA-256 `06465575c3a71378bef5afa20d2af6c733acbb561ec1567e71caf9a23e63b2cc`).
