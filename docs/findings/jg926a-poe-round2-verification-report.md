# HPE 1920-24G-PoE+ 370W (JG926A) — Round 2 Hardened Verification & Pre-Approval Report

**Date:** 2026-12-26  
**Live Switch Status:** **UNTOUCHED** (`192.168.1.20` running OpenWrt `25.12.7` + stock `v20.3` PoE MCU; **zero SSH sessions, zero `/dev/ttyS1` writes, zero `/dev/ttyUSB0` opens** during all Round 1 and Round 2 testing).  
**Target Under Review:** Track A Minimal 2-Way Diagnostic Extension for Stock OEM `M0516LDE1 1.4.0 B3` (`v20.3`).

---

## 1. Executive Summary

- **Round 1 (Suites 1–4):** **4/4 PASS** (re-run after Round 2 hardening).
- **Round 2 (Suites 5–8):** **4/4 PASS** — exhaustive **256-opcode equivalence**, full **cold boot from `Reset_Handler (0x000000D5)`** loading all 3× `BCM59121 B0` chips to exact SHA-256, **fuzz / boundary / locked-`SYS_REGWRPROT` / IRQ-preemption / WDT-timing / stack-HWM stress**, and **Comware-exact virtual PTY flash + negative stuck-APROM abort + mid-flash recovery + rollback**.
- **Host Unit Tests (`make test`, ASan/UBSan):** **5/5 PASS**.
- **Bit-for-Bit Reproducibility (`make repro`):** **PASS** (zero compiler warnings under `-Wall -Wextra -Werror`).
- **Recommendation:** Track A patched OEM `1.4.0 B3` is verified and ready for **user evaluation and explicit approval** prior to any live hardware action.

---

## 2. Hardening Applied in Round 2

### 2.1 `poe-firmware-m0516/src/oem_patch_2way.c`
1. **`SYS_REGWRPROT` Unlock Guard:** Added `sys_unlock_and_kick_wdt()` checking `(SYS_REGWRPROT & 1) == 0` and writing the Nuvoton unlock sequence `0x59, 0x16, 0x88` to `0x50000100` before FMC operations and WDT kicks (required if `SYS_REGWRPROT` is ever locked at runtime).
2. **W1C-Safe WDT Kick:** Writes `WDT_WTCR = (WDT_WTCR & ~0x0Cu) | 1u` (sets `WTR` bit 0 without clearing write-1-to-clear flags `WTIF` bit 3 / `WTRF` bit 2) at the start of `fmc_read_word()` and both **before and after** `calc_aprom_crc()` (`0x61`).
3. **Strict 4-Byte Alignment Check on `0x60` FMC Reads:** Added `(addr & 3u) == 0u` for FMC regions (`0x0001F000..0x0001FFF8`, `0x00100000..0x00100FF8`, `0x00300000`), returning `tx[2] = 0xFF` instead of silently truncating with `& ~3u`.

### 2.2 `poe-firmware-m0516/tools/poe_uart_iap.py`
1. **Comware-Exact 3-Try LDROM Entry Confirmation (`0x8182aed4..0x8182af64`):** After sending `E0 E0 AA` (`1.0 s`), loops up to 3 times sending `E0 C0 AA` (`1.5 s`) and polling `0x20`. If a valid 12-byte `0x20` reply is still received, retries; if APROM remains alive after 3 attempts, **aborts with exit code `3` and streams `0` chunks**.
2. **`--already-in-ldrom` Recovery Flag:** Skips `E0 E0 AA` / `E0 C0 AA`, still verifies `0x20` is silent, then streams all `683` chunks for mid-flash power-loss/abort recovery.
3. **`--verify-patch` Flag:** After post-commit `0x20` succeeds, also polls `0x61` (verifies `match == 1`, tag `b"P2"`) and `0x63` (verifies status `0`, marker `'A'`).
4. **Safety Defaults Preserved:** `--dry-run` remains the default; serial port opens only with `--execute --i-understand-this-erases-aprom`.

### 2.3 Updated Reproducible Build Artifacts
| Artifact | Size | CRC / Checksum | SHA-256 |
|---|---:|---|---|
| `build/oem_patch_2way.bin` (linked @ `0x00008a80`) | `768 B` | ends `0x8d80` (`4,480 B` free in `0x8A80..0x9EFF`) | — |
| `build/oem_1.4.0_b3_patched_2way_raw_40k.bin` | `40,960 B` | `CRC-16/BUYPASS = 0x96f7` (`771 B` total diff vs stock) | `6feef6f7f413afed4ead7066de1d106a03dc2d3f90dafae1a1053a2876615617` |
| `build/oem_1.4.0_b3_patched_2way_h3c.bin` | `41,300 B` | `CRC-16/XMODEM = 0x774d` | `70e8be608331df8e80a15db59a1d5b6cd1d08fcd31bc599b4dc2c5348ac2bb8d` |
| `backups/poe_firmware/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin` (stock rollback) | `40,960 B` | `CRC-16/BUYPASS = 0x2b75` | `b1bccbe9f99ac4d3...` (intact, `chmod 444`) |
| `build/m0516lde1_poe_raw_40k.bin` (Track B clean-room) | `40,960 B` | `CRC-16/BUYPASS = 0x76a3` | `5f18e5f5e6e6b77a7ffe71c8186ac9acc32f940991bd97c9d89c44268dc2d1e7` |

**Exact changed byte ranges vs stock OEM `1.4.0 B3` (`771 B` total):**
- `0x14FE..0x1505` (`8 B`): `bl 0x8a80; nop; nop`
- `0x156A` (`1 B`): `bne 0x1502` → `bne 0x14fe`
- `0x8A80..0x8D7F` (`760` non-`0xFF` bytes inside `768 B` payload window; `4,480 B` untouched `0xFF` remaining)
- `0x9FFE..0x9FFF` (`2 B`): updated `CRC-16/BUYPASS` (`0x96f7`)

---

## 3. New Hardware & Firmware Forensics Uncovered in Round 2

1. **Comware RTL8382M PoE Hardware GPIO Mapping (`comware.app`, base `0x80100000`, table `0x828a83b8`):**
   - `ProductPseReset` (`0x8181cf7c`): logical pin `0x11` (17) → **RTL8382M hardware GPIO `10` (`0x0a`)** — configured as output, driven **LOW for `2000 ms`**, then **HIGH**.
   - PoE Enable/Disable (`0x8181cfe4`): logical pin `0x13` (19) → **RTL8382M hardware GPIO `12` (`0x0c`)** — `arg == 1` → LOW, else HIGH.
2. **OEM `0x1204(1)` → `0x15d0` LDROM Handoff Verified Byte-for-Byte:**
   - Ghidra's decompiler output for `0x15d0.c` omitted volatile writes preceding the infinite loop (`do {} while (true);`). Direct inspection of `0x15d0..0x15ed` confirmed the exact instructions executed on `E0 C0 AA`:
     1. `0x1204(1)` erases DataFlash page `0x1FC00` and programs `0xDEADBEEF` (plus `0x1490` writes `0x20000FFC = 0xDEADBEEF`).
     2. `0x15d0` writes `SYS_RSTSRC = 3` (`0x50000004`), sets `FMC_ISPCON.BS = 1` (`0x5000C000 |= 2`, boot from LDROM), writes **`SCB_AIRCR = 0x05FA0004`** (immediate Cortex-M0 `SYSRESETREQ`), and halts at `0x15EA` (`b .`).
   - Thus normal `E0 C0 AA` enters LDROM immediately **without** needing to wait for the `1.638 s` WDT or toggle RTL8382M GPIO `10` (GPIO `10` remains the hardware fallback if APROM were wedged).
3. **OEM I2C0 TX ISR (`0x2bd0`) `N+1` Wire Length:**
   - OEM's `I2C0_TX_ISR` does not decrement `DAT_200000ca` on status `0x18` (first byte), so it transmits `69 B` for `0x70 0x80` chunks (`70 80 hi lo` + `64 B` + trailing `0x00`) and `3 B` for `0x70 0x40` (`70 40 00`). Worth keeping in mind when comparing against Track B clean-room (`68 B` / `2 B`), which also passes simulation.
4. **OEM `UART1` TX Is `THRE_IEN` Interrupt-Driven (`0x1368`):**
   - Verified `0x1368(12)` sets `UART1_IER |= 2` (`THRE_IEN`), and `UART1_IRQHandler` (`0x1c24`) shifts out all 12 response bytes via `THRE_IF`/`THRE_INT`.
5. **OEM WDT Configuration (`0x384` → `0x1168(4)`):**
   - `WTIS = 4` → `2^14 / 10 kHz = 1,638.4 ms` timeout; `SYS_REGWRPROT` unlocked once at boot (`0x4a30` writes `0x88`).

---

## 4. Complete Verification Matrix (Suites 1–8)

| Suite | Scope | Result | Key Verified Metrics |
|---|---|---|---|
| **Host Tests** | `make test` (`ASan` + `UBSan`) | **5/5 PASS** | Clean, zero warnings |
| **Build Repro** | `make verify-oem && make repro` | **PASS** | Bit-for-bit identical across clean rebuilds; `oem_patch_entry @ 0x00008a80` |
| **Suite 1** | Stock OEM `1.4.0 B3` golden baseline | **PASS** | `0x20` (`v20.3`, `0xE121`), `0x21..0x30`, `0x55`, bad csum `0xFE`, short `0xFD` |
| **Suite 2** | Track A Patched OEM regression + `0x60..0x63` | **PASS** | `11/11` byte-identical; `0x60` APROM/LDROM/CONFIG0/invalid; `0x61` `0x96f7` (`match=1`, `'P2'`); `0x62`; `0x63` (`chips=3, ports=24, 'A'`); `E0 C0 AA` |
| **Suite 3** | Track B clean-room cold boot in Unicorn | **PASS** | HXT/PLL, UART1, I2C0, P2.5 reset, 3× BCM59121 SHA-256 `28e086a0...`, `0x20/0x61/0x55`, `E0 C0 AA` |
| **Suite 4** | Virtual PTY flash + rollback (`poe_uart_iap.py`) | **PASS** | `683` chunks Stock→Patched (`6feef6f7...`) & rollback Patched→Stock (`b1bccbe9...`) |
| **Suite 5** | **Exhaustive 256-opcode equivalence (`0x00..0xFF`)** | **PASS** | **`240/240`** non-`0x6x` opcodes 100.0% byte-identical (TX + live SRAM outside transient stack below `0x20000FA0`, balanced `SP`); **`12/12`** unused `0x64..0x6F` clean `0xFF` + valid csum + intact OEM state; **`2/2`** explicit `E0 E0 AA` & `E0 C0 AA` identical |
| **Suite 6** | **Track A full cold boot from `Reset_Handler (0x000000D5)`** | **PASS** | `boot_ready_step=1092`; HXT=1, UART1=True, I2C0=True, `chips=3`, `ports=24`; all 3× BCM59121 `256` chunks + `exec=True` exact SHA-256 `28e086a09df21c2a...`; live byte-by-byte `UART1_IRQHandler` replies for `0x20`, `0x23`, `0x30`, `0x55`, `0x60` (APROM/LDROM), `0x61`, `0x62`, `0x63`; `E0 C0 AA` → `0x1204(1)` → `0x15d0` (`0x1FC00=0xdeadbeef`, `0x20000FFC=0xdeadbeef`, `RSTSRC=3`, `BS=1`, `SCB_AIRCR=0x05fa0004`); cold-boot min `SP=0x20000f78` (`56 B` used) |
| **Suite 7** | **Fuzz, boundary, locked `SYS_REGWRPROT`, IRQ preemption, WDT & stack HWM** | **PASS** | **`22/22`** `0x60` boundary/illegal/unaligned checks (`0` leaked MMIO accesses); locked `SYS_REGWRPROT=0` recovered on both `0x60` & `0x61` (`wdt_kicks=2`); **`0x61` = `3,562,975` Thumb instrs → `111.3 ms` (1.5 CPI) / `148.5 ms` (2.0 CPI) vs `1,638.4 ms` WDT (>11× margin)**; **`0x60` = `426` instrs**; **`11/11`** `0x62` selector/index boundaries; short frames (`0..11 B`) + `50`-frame burst (`min SP=0x20000f2c`); mid-`0x61` `TMR0`+`UART1` IRQ preemption @ `200k` instrs (`CRC match=1, tag='P2'`, `min SP=0x20000f20`) |
| **Suite 8** | **Comware-exact Virtual PTY flash, abort & recovery** | **PASS** | **8a:** Stock→Patched `--verify-patch` (`rc=0`, `683` chunks, `6feef6f7f413afed...`, LDROM `0x20` silence + `0x61` + `0x63` verified)<br>**8b:** Stuck APROM refuses `E0 C0 AA` (`rc=3`, `3` retries, `0` chunks streamed, APROM intact)<br>**8c:** Mid-flash abort recovery `--already-in-ldrom` (`rc=0`, `683` chunks, `b1bccbe9f99ac4d3...`)<br>**8d:** Rollback Patched→Stock (`rc=0`, `683` chunks, `b1bccbe9f99ac4d3...`) |

---

## 5. Stack Margin & Timing Safety Summary

- **Initial `SP`:** `0x20000FB0` (`0x20000FFC` reserved for OEM LDROM magic word).
- **Worst-case `SP` measured (mid-`0x61` with nested `TMR0` + `UART1` IRQs):** `0x20000F20` (`144 B` from `0x20000FB0`).
- **Peak OEM `0x61` call stack:** `64 B` (`min SP = 0x20000F60`).
- **Peak `0x61` execution time @ 48 MHz:** `111.3 ms` (1.5 CPI) to `148.5 ms` (2.0 CPI), wrapped with 2× WDT kicks (`WTIS=4` = `1,638.4 ms` timeout → **>11× safety margin**).
- **No dynamic memory, no jump tables, no unguarded MMIO reads.**

---

## 6. Serial-Only Access & Staging Readiness (Read-Only Check)

- **Host `.107` (`192.168.1.107`):** Prolific **PL2303 (`067b:2303`)** enumerated at `/dev/ttyUSB0` (`crw-rw---- root:dialout`), confirmed **free** (no running tmux session or process holding the port; not opened during Round 2).
- **Staging Options (only after approval):**
  1. **Option A — Pre-stage over Ethernet before unplugging (fastest, recommended if convenient):** `scp` `oem_1.4.0_b3_patched_2way_raw_40k.bin`, stock rollback `jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin`, `poe_uart_iap.py`, and `pack_poe_image.py` to `/tmp/` on the switch and verify `sha256sum`, then unplug Ethernet and run everything over serial console.
  2. **Option B — Serial-only transfer (`38400 8N1` via `/dev/ttyUSB0`):** `gzip -9` + `base64` over serial console (`~41 KiB` raw + `~41 KiB` stock rollback + scripts; compressed + base64 typically takes ~20–30 s per image at 38400 baud), followed by strict `sha256sum` verification on the switch before any destructive command.
- **Note on Live Execution (NOT RUN — awaits explicit approval):**
  - Stop `realtek-poe` cleanly, run `poe_uart_iap.py --dry-run` on-switch first, then execute `poe_uart_iap.py --execute --i-understand-this-erases-aprom --verify-patch`, verify `0x20`/`0x60`/`0x61`/`0x63` over `/dev/ttyS1`, and restart `realtek-poe` to confirm `ubus call poe info` works identically to stock.
  - Instant rollback image (`jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin`, SHA-256 `b1bccbe9f99ac4d3...`) stays staged in `/tmp/` throughout (plus `--already-in-ldrom` recovery and hardware `nRESET` on RTL8382M GPIO `10` if ever needed).

---

## 7. Files Updated / Created in Round 2

- `oem_patch_2way.c`/poe-firmware-m0516/src/oem_patch_2way.c)
- `poe_uart_iap.py`/poe-firmware-m0516/tools/poe_uart_iap.py)
- `sim_m0516_hardware.py`/poe-firmware-m0516/tools/sim_m0516_hardware.py)
- `sim_m0516_round2_stress.py`/poe-firmware-m0516/tools/sim_m0516_round2_stress.py)
- `oem_1.4.0_b3_patched_2way_raw_40k.bin`/poe-firmware-m0516/build/oem_1.4.0_b3_patched_2way_raw_40k.bin)
- `jg926a-poe-round2-verification-report.md`/analysis/jg926a-poe-round2-verification-report.md)
