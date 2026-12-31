---
name: jg926a-poe-firmware-and-luci
description: Develop, simulate in Unicorn, verify, and maintain the clean-room C23 Nuvoton M0516LDE + BCM59121 B0 PoE MCU firmware, Track A 2-way diagnostics (0x60..0x63), LDROM v17.1 UART IAP tooling, and OpenWrt LuCI PoE UI for the HPE JG926A.
---

# HPE JG926A PoE MCU Firmware, LDROM IAP & LuCI UI

Development, simulation, verification, and maintenance runbook for the **Nuvoton M0516LDE + 3× Broadcom BCM59121 B0** PoE+ subsystem (`poe-firmware-m0516/`, `bcm59121-firmware/`) and OpenWrt LuCI PoE UI (`luci-app-poe/`) on the **HPE OfficeConnect 1920-24G-PoE+ 370W (JG926A)**.

> **Safety Rule**: All builds, ASan/UBSan tests, and Unicorn hardware simulations run strictly **offline on the build host**. Do **NOT** flash the live core switch (`192.168.1.20`) or push proprietary/extracted blobs to GitHub without explicit user approval.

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
  - **Live `BCM59121 B0` BootROM `SLA+R` signatures** (all 3 chips verified live on `192.168.1.20`):
    - `ch0` (`0x20`): `00 00 00 00 00 00 00 00 00 00 00 00 80 00 00 00` (`rx[6]=0x00`)
    - `ch1` (`0x22`): `00 00 00 00 00 00 08 00 00 00 00 00 80 00 00 00` (`rx[6]=0x08`)
    - `ch2` (`0x24`): `00 00 00 00 00 00 10 00 00 00 00 00 80 00 00 00` (`rx[6]=0x10`)
    - Pattern: `rx[0]==0 && rx[1]==0 && rx[12]==0x80 && (rx[6]&7)==0` (plus legacy `(rx[0]&0x8F)==0x80`).
  - Runtime packets: **`0x26`** (`71 B` config push), `0x8B 0x01` (telemetry trigger), **`0x69`** (`139 B` telemetry read: `s[3]&7=status`, `0x21=reset_cause`, `0x22..0x81` **LE `uint16_t`** `V/I/T/P`, `0x82=power_bank`, `0x83..0x8A` latched events).
  - Temperature quirk: `BCM59121 B0` exports per-port sensor (`0x856C`, ref `0x06A5` = 1701) rather than die temp (`0x4000C020`, ref `0x045C`). Stock H3C `M0516` opcode `0x30` applies `120 - ((0x04AD - raw_temp) * 3) / 20`, yielding `~192–203 °C` live.
  - Note on OpenWrt: `ash` has no `stty` (use `poe_tool probe` first to set `19200 8N1 raw -echo`); `poe_tool dump --addr` requires **`0x` prefix** (`0x20000000`).

## 2. LDROM `v17.1` IAP Protocol & Proven Timing Rules
Verified from full `36/36` Ghidra decompilation (`analysis/jg926a-poe-ldrom-rea-report.md`):
- **Brick-resistant**: LDROM enforces `CONFIG0` bit 7 = `0` (`CBS=01`) on every reset and validates `*(0x1FC00) != 0xDEADBEEF` AND `CRC-16/BUYPASS` across `80 × 512 B = 40,960 B` before jumping to APROM.
- **Exit LDROM safely without erasing**: send 12-byte frame with opcode `0x09` (reboots to APROM if valid).
- **Mandatory IAP timing** (`tools/poe_tool.c` / `tools/poe_uart_iap.py`):
  1. Comware 3-try `0x20` silence check / handoff via `E0 E0 AA` + `E0 C0 AA` (full **80-page APROM erase**).
  2. **Wait `18.5 s` after `E0 C0 AA`** before chunk 0.
  3. Stream `683` chunks (`E0 80 <hi> <lo> <up to 60 B>`) with **`120 ms` chunk pacing**.
  4. Send commit `E0 40`, then run **10-retry × `2 s` post-commit `0x20` poll**.

## 3. Track A Diagnostic Opcodes (Live-Proven Fallback)
Minimal `788 B` payload (`src/oem_patch_2way.c`) linked at `0x00008A80` inside OEM `1.4.0 B3` (`CRC-16/BUYPASS = 0xa144`, SHA-256 `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1`):
- `0x60`: Safe 8 B readback (`rx[2..5]` BE32 addr; APROM, SRAM, DataFlash, LDROM, `CONFIG0/1`).
- `0x61`: Live APROM `CRC-16/BUYPASS` check (`tx[3..4]=calc`, `tx[5..6]=stored`, `tx[7]=match`, `tx[8..10]="P2\x03"`).
- `0x62`: Read 7 B raw slice from OEM `BCM59121` RAM tables.
- `0x63`: Health summary (`num_chips=3`, `num_ports=24`, `dirty`, `mode`, `bank`, `limit_mode`, raw `P2`, marker `'A'`).

## 4. Clean-Room C23 Codebase (`poe-firmware-m0516/` & `bcm59121-firmware/`)
- **Post-Audit Hardened Repo Build (`24/24` Audit Fixes Verified Offline)**:
  - **`M0516LDE` APROM (`BCM_FW=clean`)**: `text=27,456 B`, `data=0 B`, `bss=3,312 B`, **`CRC-16/BUYPASS = 0x5fda`**, `XMODEM = 0xc377`, tag `CR.3`, SHA-256 `392dc6a3abd286f290e009f9d1a6c68463efaa1575f2234e4d5c3dd50dc48b32` (`h3c`: `842e35243e41cf3073dba9a072ccbf1938e4ad401298eff00fb733da899baf5d`).
  - **`M0516LDE` APROM (`BCM_FW=oem`)**: **`CRC-16/BUYPASS = 0xdc20`**, `XMODEM = 0x592b`, SHA-256 `e2d86ed7c86b12ba5785064560c25beb270d086644fb5107b69956050853c7ac` (verified in coupled 2-MCU `M7_coupled_oem_bcm`).
  - **Embedded `BCM59121 B0` RAM image**: `11,016 / 15,872 B` (**`-30.6%`** vs Stock), **`CRC-16/BUYPASS = 0xfc5b`**, `15872` SHA-256 `420504e19b91386ba8635e6b1ba61f52583b0e93d750f3011ef7f2a2dd1a3233`, `16k` SHA-256 `af17913fc080f9fcb394df17ff868814ca479170d842aa3765f30d5a1f1e23cd`.
  - **`poe_tool_mips_4kec`**: `450,544 B`, SHA-256 `b57354e28efc3b349c04b71f5110bb1ce194e11ad3c5e318c6cd5489a676098d` (enforces `TIOCEXCL` + non-blocking `flock` on `/dev/ttyS1`, accepts both `"P2"` and `"CR"` in `poe_uart_iap.py`).
  - **Post-Audit Key Fixes (`analysis/jg926a-audit-and-remediation-report.md`)**:
    - `BCM59121 B0`: `mode_i == 3` 12-bit calibrated classification current (`BCM-01`), `1 → 0 → 1 → 0` Mark pulse (`BCM-02`), atomic `cpsid i` IRQ event snapshot (`BCM-03`), `SLA+R`-only `port_events[]` clear (`BCM-04`), OTP word-30 V-trim (`BCM-05`), `1 kHz` (`51 ms`) 2-event PoE+ classification clock (`BCM-06`), `s[1] |= 0x80` + `ILIM |= 0x80` high-power PoE+ grant latch (`BCM-07`).
    - `M0516LDE`: `Low/High/Critical` (`1/2/3`) priority + `lan24 → lan1` tie-break (`M0516-01`), interleaved per-chip reload + 16-NACK cap (`M0516-02`), `10 s` hysteresis budget auto-recovery (`M0516-03`), DataFlash `v7` (`rev_map` + `0x1F800` + `disconnect_type` + full `log_to_phy()`, `M0516-04`), `128 B` UART1 RX ring (`M0516-05`), `BCM_FW=oem` `fault_code & 0x02` closed-loop grant (`M0516-06`), `>= 512 B` linker SRAM stack guard (`min_sp = 0x20000e0c`, `M0516-07`).
- **Live Baseline on `192.168.1.20` (Round 3.2 — Untouched During Audit)**:
  - `M0516 CRC=0x565d` (`5d46604c...`, `40,960 / 40,960 B` live readback verified), `BCM CRC=0x76d2` (`18ee7198...`), `CONFIG0/1` (`a36e47f4...`) & `LDROM v17.1` (`f327f893...`) untouched, all-3-chip `0x50 --mask 0007` reload `1 → 4`, `ok=24/24`, zero `realtek-poe` warnings.
- **Build & Verify**:
  ```sh
  make -C bcm59121-firmware clean all test repro sim       # 12/12 host, repro, 17/17 Unicorn (S15 OEM==Clean, peak stack 248 B)
  make -C poe-firmware-m0516 BCM_FW=clean all patch-oem poe-tool test  # 6/6 host, CRC=0x5fda
  ```
- **Standalone flasher (`tools/poe_tool.c`)**: `dry-run`, `probe [--patch]`, `diag [--burst N]`, `dump`, `reset-chip --mask <hex>`, `flash [--verify-patch]`, `b64dec`.

## 5. Custom OpenWrt LuCI PoE App (`luci-app-poe/`)
Deployed to `192.168.1.20` (persisted via `/etc/sysupgrade.conf` and `/etc/rc.local`):
- `/usr/share/rpcd/acl.d/luci-app-poe.json` & `/usr/share/luci/menu.d/luci-app-poe.json` (**Network → PoE → Status / Configuration**)
- `/www/luci-static/resources/view/status/include/28_poe.js` (Overview widget — **hardened** to show a retrying fallback row instead of returning `null`)
- `/www/luci-static/resources/view/poe/status.js` (5 s live `lan1`–`lan24` table — **hardened** with `.catch()` in `refreshData()` and a warning banner during restarts)
- `/www/luci-static/resources/view/poe/config.js` (emits standard OpenWrt `Low`/`High`/`Critical` priority strings matching `realtek-poe` wire `1/2/3`) & `/usr/libexec/poe-verify.sh` (boot self-heal)

Remember: after changing `menu.d`, clear `/tmp/luci-indexcache*`, reload `rpcd`, and open a **new browser tab** to bypass LuCI's `sessionStorage` menu cache.

## 6. Untested Clean-Room `LDROM` (`untested/poe-ldrom-m0516/`)
- **Untested on live silicon** — `LDROM` **cannot** be flashed over UART1 (`poe_tool`); it requires an external **`Nu-Link` SWD ICP programmer** (`P4.6`/`P4.7`/`nRST`/`3.3 V`/`GND`). Never overwrite live `LDROM` (`0x00100000..0x00100FFF`) without SWD wired and readback-verified against `jg926a_poe_m0516lde1_ldrom_4k.bin` (`f327f893...`).
- `2,700 / 4,096 B` (`data=0 B`, `bss=72 B`), SHA-256 `c32b07ab53804ac7fcd69f30efabdc3e9f7a2d143383912b576885c961f1201d`; `8/8` host ASan/UBSan + `repro` + `8/8` Unicorn diff PASS (`SYS_REGWRPROT` + `ISP_EN` + `ISB` + `PORCR=0x5AA5` + `STCLK=HXT/2` + `BOD`/`WDT` ISRs + `0x09` CRC gate + `2B`/`12B` `E0 40` + `S7` 683-chunk PTY flash of `0x5fda`).
