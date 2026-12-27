# HPE 1920-24G-PoE+ 370W (JG926A) — Round 3.2 Final Live Verification Report

**Date:** 2026-12-27  
**Target Hardware:** Production core switch (`192.168.1.20/24`) — Realtek `RTL8382M` rev C, OpenWrt `25.12.7` (`Linux 6.12.122`), Mainline U-Boot `2026.10 v3`, Nuvoton `M0516LDE` (`SYS_PDID = 0x30005A00`), 3× Broadcom `BCM59121 B0` (`0x20`/`0x22`/`0x24`, `device_id = 0xE121`).  
**Live Status:** **PRODUCTION HEALTHY — ZERO PROPRIETARY BYTES** (`BCM_FW=clean` Round 3.2, `M0516 CRC-16/BUYPASS = 0x565d`, `BCM59121 B0 CRC-16/BUYPASS = 0x76d2`, `40,960/40,960 B` bit-exact APROM readback, all-3-chip `0x50 --mask 0007` reload `1 → 4`, `24/24` live ports advancing, `ok=24/24`, zero `realtek-poe` warnings).

---

## 1. Final Artifact Inventory & Footprint vs Stock OEM

| Component | Stock OEM Used | Round 3.2 Clean-Room Used | Delta | CRC-16 / SHA-256 |
|---|---:|---:|---:|---|
| `M0516LDE` APROM (`m0516lde1_poe_raw_40k.bin`) | `19,456 B` code (excl. BCM blob) | `10,752 B` code (`text=26,624 - 15,872`; `data=0 B`, `bss=3,296 B`) | **`-44.7%`** | `BUYPASS = 0x565d`, `5d46604ca4381892a79fc64391be107ff802aada700236af973bbec01be65c3e` |
| `M0516LDE` H3C container (`m0516lde1_poe_h3c.bin`) | `41,300 B` | `41,300 B` | `0%` | `XMODEM = 0x3514`, `0f976d58b9c4bcd6e7777e61ce23ca1197dc5e58ecfb7f108880e26b354d3ad3` |
| `M0516LDE` ELF (`m0516lde1_poe.elf`) | — | `text=26,624`, `data=0`, `bss=3,296` | — | `78f51455a8b8171deb9702bfae6c2e371e538bf377bc66e0fcc344473a92cdb4` |
| `BCM59121 B0` payload (`bcm59121_b0_clean_15872.bin`) | `15,846 B` (`0x3de6`) | `10,068 B` (`text=9,880 B`, `data=0 B`, `bss=1,208 B`, peak stack `240 B`) | **`-36.5%`** | `BUYPASS = 0x76d2`, `18ee7198f577b056fdaa667b9968a847c77cbfa20af86cf7a85251110e11834d` |
| `BCM59121 B0` 16 KiB (`bcm59121_b0_clean_16k.bin`) | `16,384 B` (`0x402c`) | `16,384 B` | `0%` | `3457c125613c6ec81ed72d2a892775aaa6c30093632382755a856c95864c4668` |
| `BCM59121 B0` ELF (`bcm59121_b0_clean.elf`) | — | `text=9,880`, `data=0`, `bss=1,208` | — | `f0ce1f3ef5952d48a08705066ed804ec6e3435c9f00f955c600b65ecac8696de` |
| `LDROM` *(untested on live silicon)* (`m0516lde1_ldrom_4k.bin`) | `4,044 B` (`0x0fcc`) | `2,160 B` (`data=0 B`, `bss=68 B`) | **`-46.6%`** | `6402e04aaa9c1119906cb12cfc5b5da92381aa9c5c4a9848fdbb5aee4131ee22` |
| Standalone flasher (`poe_tool_mips_4kec`) | — | Static musl MIPS 4KEc | — | `4a5b549324261dd9eb6afdad743e716fc49315ebadc5beeb8918938c9fee58ea` |
| Track A fallback (`oem_1.4.0_b3_patched_2way_raw_40k.bin`) | `40,960 B` | `40,960 B` | — | `BUYPASS = 0xa144`, `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1` |
| Stock OEM `1.4.0 B3` (`jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin`) | `40,960 B` | — | — | `BUYPASS = 0x2b75`, `b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2` |

### Why Clean-Room Is `36.5%–46.6%` Smaller Than Stock
- **Real optimization & bloat removal:** Zero Nuvoton BSP / Keil runtime overhead (`data=0 B`, no scatterload copy loop), `arm-none-eabi-gcc 14.2.1 -std=c23 -Os -ffunction-sections -fdata-sections -Wl,--gc-sections`, 8 duplicated fault ISRs (`IRQ3..IRQ10`) collapsed to one `always_inline` helper, and 32 Thumb function-pointer FSM handlers replaced by a single structured `switch`.
- **Stock SDK features intentionally omitted (not used on 2-pair UART1 JG926A):** `M0516` `I2C1` slave mode (`P2.7 == 0`); `BCM59121` 4-pair 802.3bt dual-port partner FSM barrier (`0x665c`), 10-term integer Taylor `ln`/`exp` solver (`0x6726` — Clean uses the hardware async `0x40000000` detector + `0x71ea` 3-window RC sampler), and dynamic inrush voltage-droop register trimming (`0x4a06` `0x80B4` loop).

---

## 2. All Round 3.2 Fixes & LuCI Hardening

1. **Live Multi-Chip `BCM59121 B0` BootROM Signature (`poe-firmware-m0516/src/bcm59121.c`)**:
   Captured live from `0x20000E0C` on `192.168.1.20` during `0x50 --mask 0007`:
   - Chip 0 (`0x20`): `00 00 00 00 00 00 00 00 00 00 00 00 80 00 00 00` (`rx[6] = 0x00`)
   - Chip 1 (`0x22`): `00 00 00 00 00 00 08 00 00 00 00 00 80 00 00 00` (`rx[6] = 0x08`)
   - Chip 2 (`0x24`): `00 00 00 00 00 00 10 00 00 00 00 00 80 00 00 00` (`rx[6] = 0x10`)
   Matched `(rx[0] == 0x00u && rx[1] == 0x00u && rx[12] == 0x80u && ((rx[6] & 0x07u) == 0u))` in addition to Stock legacy `(rx[0] & 0x8Fu) == 0x80u`.
2. **`M3` Port-Map Consistency (`poe-firmware-m0516/src/poe_proto.c`)**: Routed `0x10`, `0x11`, `0x13`, `0x15`, `0x16`, `0x1A`, `0x1C`, `0x25`, `0x26`, `0x28` through `log_to_phy()`.
3. **`E6a` HW Power-Bank Transpose Bug (`bcm59121-firmware/src/bcm59121_fsm.c`)**: `bcm_check_power_bank()` now reads port-indexed `shed_masks_cfg[p]` instead of transposed `shed_masks_hw[p]`.
4. **`E2b` Event-2 Class-7 Overcurrent (`bcm59121-firmware/src/bcm59121_fsm.c`)**: `cls = (class1 == 7 || class2 == 7) ? 7 : class1`.
5. **`E2d` Classification Watchdog Timeout (`bcm59121_core.h`, `bcm59121_fsm.c`)**: Added `BCM_EV_CLASS_TO` (`2.20 s` > 4×510 ms bank queue) → exact Stock `0x62f2` fault (`s[1]|=0x70`, `s[0]|=0x38`, `ev|=0x10`).
6. **`E4a` `auto_powerup` & `E4b` Grant Backoff (`bcm59121_core.h`, `bcm59121_fsm.c`)**: Added `enter_power_request()` (`b0 & 4` or `gflags & 1` auto-powers on; otherwise arms `BCM_EV_GRANT_TO` = `2.48 s` backoff matching Stock `0x6182`).
7. **`E5b` Software Power-Limit Overload (`bcm59121_fsm.c`)**: Cuts Pass-FET & enters `500 ms + 2.01 s` fault cooldown when `power_dw > limit_dw`.
8. **LuCI Resilience Hardening (`luci-app-poe/`)**: `28_poe.js` shows a retrying status row instead of returning `null` (so the Overview widget never vanishes); `status.js` catches transient RPC errors to keep 5 s polling alive and displays a warning banner during restarts.

---

## 3. Offline Grand Verification Scorecard

| Suite | Result | Key Metrics |
|---|---|---|
| `bcm59121-firmware` (`make clean all test repro sim`) | **PASS** | `11/11` ASan/UBSan host tests, `repro` bit-exact, **`17/17` Unicorn diff & perf** vs Stock `0x402c` (`IRQ0 wr 2,395 vs 3,347`, `IRQ0 rd 5,600 vs 7,548`, `IRQ2 1,182 vs 1,527`, `IRQ3 41 vs 46`, `IRQ11 4 vs 4`, peak stack **`240 B`** vs `116 B` / `1,352 B` avail) |
| `poe-firmware-m0516` (`BCM_FW=clean`) | **PASS** | `6/6` ASan/UBSan host tests, `repro` bit-exact (`CRC=0x565d`) |
| 26-Case Edge-Case & Coupled 2-MCU Closed-Loop Suite (`test_stock_vs_clean_edge_cases.py`) | **PASS** | **`24 PASS`**, **`0 BUG`**, **`0 GAP`**, **`0 FAIL`**, `1 DIFF_NOTE` (`E2a` C4→C3 Type-1 fallback), `1 EXPECTED_DIFF` (`E8b` 4-pair partner sync). **`M5`** all 3 live BootROM sigs (`0x00`/`0x08`/`0x10`) reloaded `1→4` (`i2c_err=0`). **`M6`** real 2-MCU closed loop PASS (`Detect→2evC4→Req(6)→Grant→Delivering(2, 8.8 W)→Shed FET OFF`) |
| `sim_m0516_round3_poe_tool.py` (Suite 9) | **PASS** | `10/10` PTY flash/dump/rollback (ASan/UBSan) |
| `sim_m0516_round5_live_replay.py` (Suite 10) | **PASS** | Live `SYS_PDID=0x30005A00` replay verified |
| `sim_m0516_round7_uart1_survivability.py` (Suite 12) | **PASS** | `10/10` UART1 survivability & zero-boot-loop (`max_wdt_gap=350,000` instrs) |
| `sim_m0516_hardware.py` & `round6_boot_to_shutdown.py` (`BCM_FW=oem`) | **PASS** | `4/4` & `7/7` phases PASS (`stack_used=532 B`, `headroom=188 B`) |
| `untested/poe-ldrom-m0516` (`make test repro sim`) | **PASS** | `7/7` host ASan/UBSan, `repro` bit-exact, `8/8` Unicorn diff (incl. **`S7` PTY flash of Round 3.2 `5d46604c...`**) |

---

## 4. 8-Point Live Silicon Verification Scorecard (`192.168.1.20`)

| # | Check | Result | Exact Evidence |
|---|---|---|---|
| **1** | **Full `40,960 B` APROM bit-for-bit readback** | **PASS** | `SHA-256 = 5d46604ca4381892a79fc64391be107ff802aada700236af973bbec01be65c3e` (**40,960 / 40,960 exact match**) |
| **2** | **Protected `CONFIG0/1` & `LDROM v17.1`** | **PASS** | `CONFIG0/1`: `a36e47f455e12fb8744c74e156d394542061f671c599f781470c16c48bd87763` (`0xf82fff7f / 0xffffffff`); `LDROM`: `f327f893bf991983e1b65b2e02fd8d3079f9e71edc68524c4d650941c395607e` (untouched) |
| **3** | **Deep HW diag + `100×2` UART1 burst** | **PASS** | `0x55=0x30005a00`, `0x40=20 22 24`, `0x61=0x565d match=1 tag=CR.3`, `0x63 i2c_err=0 bcm_reload=1 chips=3`, `DF_HDR/IAP_FLAG=0xffffffff`, `0xFE`/`0xFD`/`0x20` PASS, `100×2` burst 0 errors, **`DIAG PASS (0 failures)`** |
| **4** | **Live cold-boot (`0x09`)** | **PASS** | `uptime` reset to `4,309 ms`, `0x20 rst_bit 1→0`, `bcm_reload=1`, `i2c_err=0`, `50×2` burst **`DIAG PASS (0 failures)`** |
| **5** | **All-3-chip `0x50 --mask 0007` + auto-reload** | **PASS** | **`bcm_reload: 1 → 2` (16 s) → `4`**, `i2c_err=0`, `chips=3`, `g_chips[0..2]` all `fw_loaded=1 reload_chunk=0xffff`. 2 s SRAM diff: **`advancing=24/24`** (`ch0 +100`, `ch1 +79`, `ch2 +82..+99`), **`lowr_p01=True`** (`lan23` `flt=0x30`), **`open_other=23/23`** (`flt=0x10`), temps `201–202 / 197–198 / 192 °C` (`raw_t_spreads=[8, 2, 2]`) |
| **6** | **OpenWrt 3-chip `ubus` port toggle** | **PASS** | Disabled `lan24` (ch0), `lan16` (ch1), `lan1` (ch2) → JSON verified all 3 `Disabled`, `21` `Searching`, `0 W`. Re-enabled → **`24/24 Searching`**, `v20.3`, `370 W / 0 W` |
| **7** | **Daemon stop/start, `debug`, `sensors`, `logread`** | **PASS** | `ok=24/24 missing=none`, `reported_budget=333 W`, `num_detected_ports=24`, `device_id=0xe121`, CPU `+36.0 °C`, fan `5000 RPM`, zero `realtek-poe` warnings/errors |
| **8** | **LuCI endpoints & `/tmp` cleanup** | **PASS** | `status.js=200`, `28_poe.js=200`, `config.js=200`; `/tmp` spotless on switch and build host |

---

## 5. Residual Untested Scope & Quick Reference
- **Active PoE PD load (`> 0 W`)**: Untested on physical silicon (no PD attached yet; offline coupled 2-MCU closed-loop `M6` verified `Detect → 2-event Class 4 → Grant → Delivering 8.8 W → Shed FET OFF`).
- **`untested/poe-ldrom-m0516/`**: Verified offline only (`7/7` + `repro` + `8/8` incl. `S7` PTY flash of Round 3.2); live `LDROM v17.1` remains untouched.
- **Health check (on `192.168.1.20`):**
  ```sh
  ubus call poe info
  ubus call poe debug
  /usr/libexec/poe-verify.sh
  logread | grep -iE 'poe-verify|realtek-poe' | tail -n 20
  sensors
  ```
- **Rollback anytime:** Flash Track A (`CRC=0xa144`, `c397573f...`) or Stock OEM (`CRC=0x2b75`, `b1bccbe9...`) with `poe_tool flash` (`LDROM v17.1` enforces `CBS=01` on every reset and supports `--already-in-ldrom`).
