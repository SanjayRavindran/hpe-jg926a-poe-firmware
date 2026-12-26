# HPE 1920-24G-PoE+ 370W (JG926A) — Round 6 Boot-to-Shutdown Differential Report

**Date:** 2026-12-26  
**Scope:** Strictly offline Unicorn ARM Cortex-M0 lifecycle verification (**Suite 11**, `sim_m0516_round6_boot_to_shutdown.py`/poe-firmware-m0516/tools/sim_m0516_round6_boot_to_shutdown.py)) comparing **Stock OEM `1.4.0 B3`** against **Clean-Room Track B C23** (`-std=c23`), plus the **real dumped LDROM `v17.1`** (`jg926a_poe_m0516lde1_ldrom_4k.bin`), clean DataFlash (`jg926a_poe_m0516lde1_dataflash_4k.bin`), real `CONFIG0/1` (`0xF82FFF7F / 0xFFFFFFFF`), and real `SYS_PDID = 0x30005A00`.  
**Safety:** Zero contact with live core switch `192.168.1.20`; `backups/` untouched; Track A (`oem_1.4.0_b3_patched_2way_raw_40k.bin`) untouched bit-for-bit; `poe-firmware-m0516/` remains strictly local.

---

## 1. Executive Summary

| Phase | Test | Result |
|---|---|---|
| **Phase 0** | Real dumped LDROM `v17.1` boot → APROM acceptance (`Stock OEM` & `Track B C23`) | **PASS** — Both verified via `CRC-16/BUYPASS` across `40,960 B`, `erases=0`, `FMC_ISPCON.BS=0`, `SCB_AIRCR=0x05FA0004` |
| **Phase 1** | Cold boot parity (`Reset_Handler` → clocks, `UART1`, `I2C0`, `WDT`, `P2.5`, 3× `BCM59121` RAM load) | **PASS** — Identical `PLL=0x0000c22e`, `P2.5_rst=1`, exact `BCM59121` SHA-256 (`28e086a09df21c2a...`) |
| **Phase 2** | Live-booted idle & write-then-readback protocol parity (`0x20`..`0x55`, `0xFD`, `0xFE`) | **PASS** — `0x20` (both reads), `0x29`, `0x30`, `0x40`, `0x53`, `0x55`, `0xFD`, `0xFE` match 100% byte-for-byte |
| **Phase 3** | Active PoE PD lifecycle (`15.0 W` delivery, `375 W` shedding, fault/clear, unplug) | **PASS** — `0x30` 15 W match byte-for-byte; `375 W → 325 W <= 333 W` zero-chatter shedding; `P2.1` fault alert & `0x05` clear; `SPI0` LEDs `0x000001 → 0x000000` |
| **Phase 4** | Hardware interlocks (`P2.0=0/1`), mid-run `BCM1` reload, `BOD_IRQHandler`, `0x50` reset | **PASS** — Both force all 24 ports off (`0x20[9]=0x05`); `BCM1` reloads 256 chunks non-blocking (`UART1` alive mid-reload, `reloads 1→2`); `BOD` W1C clears; `0x50` sends `0xB3` once |
| **Phase 5** | DataFlash persistence across cold power cycle (`0x1B` → wipe SRAM → reboot), `E0 E0 AA`, `E0 F0 AA`, `0x09` | **PASS** — `300 W/20 W`, `mode=1`, `p0 off/100/prio3`, `map 0→1` all survive; `E0 E0 AA` erases; `E0 F0 AA` restores `333.0 W`; `0x09` triggers `SYSRESETREQ` |
| **Phase 6** | Shutdown / `E0 C0 AA` handoff → real dumped LDROM `v17.1` IAP entry | **PASS** — Both set `0x1FC00=0xDEADBEEF`, `SRAM[0xFFC]=0xDEADBEEF`, `BS=1`, `AIRCR=0x05FA0004`; real LDROM `v17.1` detects `0xDEADBEEF`, erases **80 APROM pages**, clears `0x1FC00`, and enters UART1 IAP loop (`PC=0x00000e71`) |

---

## 2. Real Bugs & Hardware Discoveries Found

### 2.1 Track B Bugs Caught and Fixed (`poe-firmware-m0516/`)
1. **Relay-Chattering Oscillation in `poe_budget_enforce()` (`poe_proto.c`/poe-firmware-m0516/src/poe_proto.c))** — **Critical fix**:
   - *Before*: `poe_budget_enforce()` wiped `shed_active[]` and `shed_masks[]` to `0` at the top of every poll cycle. Once the BCM59121 honored a shed command and reported the port `Disabled` / `0 W`, the next poll saw `total_dw <= limit_dw` and dropped `shed_masks[idx]` back to `0x0000`, immediately turning the overloaded port back on in an infinite chatter loop.
   - *Fix*: Latched `shed_active[idx] = 1` and `shed_masks[idx] = 0x0001` across poll cycles until explicitly cleared by port disable/enable (`0x00`), port reset (`0x03`), clear fault (`0x05`), all-ports enable (`0x06`), or budget change (`0x18`). Verified in both `tests/test_poe_firmware.c` (second-cycle latch + `0x03` release) and Suite 11 Phase 3b (`375.0 W → 325.0 W`, `p3` Low held `Disabled` with `mask=0x0001`, `p14` Crit delivering).
2. **Hardcoded `0x2B` `GET_MCU_EXT_CFG` UVLO/OVLO (`poe_proto.c`/poe-firmware-m0516/src/poe_proto.c))**:
   - *Before*: Returned hardcoded `0xAA` (`tx[2]`) and `0x01` (`tx[7]`) and left `tx[9..10] = 0xFF`.
   - *Fix*: Returns live `st->uvlo_off` (`tx[2]`), `st->ovlo_off` (`tx[7]`), `st->global_limit_mode` (`tx[9]`), and `0x00` (`tx[10]`), matching Stock OEM layout and reflecting `0x0A` updates dynamically.

### 2.2 Real Silicon / OEM Discoveries from Disassembly & Execution
- **LDROM `v17.1` exact APROM reboot sequence (`0x0e78..0x0e8e`)**: Ghidra omitted the tail writes inside what looked like an infinite loop. Raw Thumb disassembly confirmed LDROM writes `SYS->RSTSRC = 0xBF`, clears `FMC->ISPCON.BS = 0`, and writes `SCB->AIRCR = 0x05FA0004` (`SYSRESETREQ`).
- **LDROM `v17.1` SysTick delay (`0x0acc..0x0ae4`)**: Polls `SysTick->CTRL` bit 16 (`COUNTFLAG`) during startup clock settling.
- **Stock OEM `0x2bd0` I2C0 `N+1` wire length**: Live Unicorn trace captured Stock OEM sending `len=69` for `0x70 0x80`, `len=3` for `0x70 0x40`, and **`len=72`** for `0x26` (71 B payload + 1).
- **Stock OEM `WDT_WTCR = 0x000004c0`** (`WTE=1, WTIE=1, WTRE=0`, interrupt-only on timeout) vs **Track B `0x00000682/0x00000683`** (`WTE=1, WTRE=1`, hardware reset on hang — strictly safer).

---

## 3. Stock OEM vs Track B Differential Table

### 3.1 Cold-Boot Initial `0x26` (`Chip 0`, `0x20`)
| Field | Stock OEM `1.4.0 B3` | Track B C23 | Reason |
|---|---|---|---|
| `0x11` (`global_mode`) | `0x02` | `0x02` | **MATCH** |
| `0x12..0x16` (`p0 cfg`) | `51 0b 4d 00 00` | `59 9f 96 00 00` | Expected cold-boot defaults: OEM starts `detect=2, prio=0, ltype=0, mode=2, 15.4 W`; Track B starts live JG926A PoE+ defaults (`detect=3, prio=2, ltype=1, mode=3, 30.0 W`) |
| `0x42..0x45` (`rst/uvlo/ovlo/disc`) | `00 aa 01 00` | `00 aa 01 00` | **MATCH** |
| `0x46` (`global_flags`) | `0x04` | `0x00` | OEM boot flag bit 2 (harmless; live `0x47` controls `ext_flags[0]`) |

### 3.2 Selected Runtime Protocol Replies
| Opcode | Stock OEM Reply | Track B Reply | Status / Notes |
|---|---|---|---|
| `0x20` (1st read) | `20 01 02 18 00 e1 21 14 01 02 03 57` | `20 01 02 18 00 e1 21 14 01 02 03 57` | **EXACT MATCH** |
| `0x20` (2nd read) | `20 02 02 18 00 e1 21 14 01 00 03 56` | `20 02 02 18 00 e1 21 14 01 00 03 56` | **EXACT MATCH** (`reset_occurred` cleared) |
| `0x29` (idle / 15 W) | `29 0a 00 00 ff...` / `00` (OEM blank DF=0 W) | `29 0a 00 00 ff...` / `0f` (`15 W`) | **MATCH** idle; Track B tracks live 15 W |
| `0x30` (idle) | `30 0e 00 00 00 00 00 00 1e 00 00 5c` | `30 0e 00 00 00 00 00 00 1e 00 00 5c` | **EXACT MATCH** (`30 °C`) |
| `0x30` (`15.0 W` active) | `30 4b 00 02 17 01 18 00 1e 00 96 61` | `30 4b 00 02 17 01 18 00 1e 00 96 61` | **EXACT MATCH** (`53.5 V, 280 mA, 30 °C, 15.0 W`) |
| `0x40` (chip list) | `40 0f 00 20 22 24 ff...` | `40 0f 00 20 22 24 ff...` | **EXACT MATCH** |
| `0x53` (margin) | `20 33 02 18 00 e1 21 14 01 01 03 88` | `20 33 02 18 00 e1 21 14 01 01 03 88` | **EXACT MATCH** |
| `0x55` (`SYS_PDID`) | `55 10 00 30 00 5a 00 03 ff...` | `55 10 00 30 00 5a 00 03 ff...` | **EXACT MATCH** (`0x30005A00`) |
| `0xFD` / `0xFE` | `fd ff...f3` / `fe ff...f4` | `fd ff...f3` / `fe ff...f4` | **EXACT MATCH** |
| `0x2B` (after `0x0A`) | `2b 17 a8 00 00 00 00 00 03 02 00 ef` | `2b 17 a8 00 00 02 00 02 03 01 00 f2` | Live `uvlo_off`/`ovlo_off`/`limit_mode` now reflected (`tx[9]`, `tx[10]=0`) |
| `0x26` (`tx[8]`) | `0x00` | `0xFF` | Intentional Broadcom-dialect value for OpenWrt `realtek-poe` |
| `0x23`/`0x27` (blank DF) | `00 00` budget (until host `0x18`) | `333.0 W` / `370.0 W` (`37.0 W` guard) | Intentional standalone safe default |
| `P2.0 = 0` (`0x20[9]`) | `all_off=True`, `0x20[9]=0x05` | `all_off=True`, `0x20[9]=0x05` | **EXACT MATCH** |
| `E0 C0 AA` | `0x1FC00=0xdeadbeef`, `BS=1`, `0x05fa0004` | `0x1FC00=0xdeadbeef`, `BS=1`, `0x05fa0004` | **EXACT MATCH** |

---

## 4. Telemetry & Stack High-Water Mark (Suite 11)

| Metric | Stock OEM `1.4.0 B3` | Track B C23 |
|---|---|---|
| `min_sp` | `0x20000f14` | **`0x20000db0`** (`_ebss = 0x20000ce0`, `_estack = 0x20000fb0`) |
| Stack used / headroom | `156 B` (sampled) | **`512 B` used / `208 B` headroom** |
| `WDT_WTCR` / kicks | `0x000004c0` / `38` | **`0x00000682` (`WTRE=1`) / `836,627`** |
| `P3.0` heartbeat toggles | `1` | **`62`** |
| `SPI0` LED shifts / `P1.4` latches | N/A | **`1,065` (`355 × 3 B`) / `356`** |

---

## 5. Full Build, Reproducibility & Verification Matrix

- `make clean && make all patch-oem test verify-oem repro && make poe-tool`: **exit 0, zero warnings** (only benign OpenWrt `STAGING_DIR` env warning).
- **Track B footprint (`m0516lde1_poe.elf`)**: `text = 26,096 B`, `data = 0 B`, `bss = 3,296 B`.
- **Artifact SHA-256s**:
  - `m0516lde1_poe.elf`: `8853a83fc5cb07fc0d63be46705fe199dfb02c6bc3c9d0885cde7be6acc5225b`
  - `m0516lde1_poe_raw_40k.bin`: `e84e37d1cf56431dc7d7ee8f3462654daa764e49857142f408ed83f6877b9de3` (`CRC-16/BUYPASS = 0xcda7`)
  - `m0516lde1_poe_h3c.bin`: `912ff76a1d001bbad8c2bb77c53c3eade7aad470b37dc1e8ac80bf85f634bc61` (`CRC-16/XMODEM = 0xed60`)
  - `poe_tool_mips_4kec`: `8ca71cad437aea355115a9044566c70e2331a0cd178a90dfb8adc5568fb73222`
  - **Track A (untouched)**: `oem_1.4.0_b3_patched_2way_raw_40k.bin` = `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1` (`CRC-16/BUYPASS = 0xa144`)
- **All test & Unicorn suites**:
  - `make test`: **6/6 PASS (ASan/UBSan clean)**
  - `make verify-oem` & `make repro`: **PASS (bit-for-bit reproducible)**
  - `sim_m0516_hardware.py` (Suites 1–4): **4/4 PASS** (`UART1_BAUD=0x25`, `TMR0_TCMPR=0x2ee0`, `SPI0_CNTRL=0x47`, `CNTRL2=0x100`, `latched=0x000001`)
  - `sim_m0516_round3_poe_tool.py` (Suite 9): **10/10 PASS**
  - `sim_m0516_round5_live_replay.py` (Suite 10): **PASS**
  - `sim_m0516_round6_boot_to_shutdown.py` (Suite 11): **7/7 PHASES PASS**

---

## 6. Post-Audit Hardware Register Parity Fixes (100% Silicon Alignment)

Following the full MMIO/address audit against Stock OEM `1.4.0 B3`:
- **`SPI0` LED driver (`include/m0516_regs.h`, `src/hal_m0516.c`, `src/main.c`)**: Switched latch pin from `P0.0` → **`P1.4`** (`P1_PMD = 0x100`), held `P0.0` low (`OE#`), added `SYS_IPRSTC2` bit 12 reset, `SPI_CNTRL2 |= 0x100` (`NOSLVSEL`), `SPI_SSR &= ~0x0C`, `SPI_CNTRL = 0x46` (`TX_BIT_LEN=8, TX_NEG=1, RX_NEG=1`), and updated `hal_spi0_led_shift(bits, num_chips)` to shift **`3 × 8-bit`** bytes before latching `P1.4`.
- **`UART1` & `TMR0` Stock OEM parity (`src/hal_m0516.c`)**: When `HXT 12 MHz` is active, matched Stock OEM verbatim (`CLK_CLKSEL1 = 0x0`, `UART1_BAUD = 0x25`, `UART1_TOR = 0x1`, `TMR0_TCSR = 0x28000000 → 0x68000000`, `TMR0_TCMPR = 0x2EE0`), with `SYS_IPRSTC2` bit 17 reset and PLL/HCLK fallback preserved if crystal absent.
- **`I2C0` direct `SLA+R` `0x69` read & recovery (`src/hal_m0516.c`, `src/bcm59121.c`)**: Removed the stray 1-byte `0x69` write before reading telemetry (uses direct `SLA+R` matching Stock OEM & `BCM59121 B0` `IRQ0_Handler`), enforced `0x08`/`0x10`/`0x50`/`0x58` status checks, and added `i2c0_bus_recover()` (`SYS_IPRSTC2` bit 8 reset + `I2CLK=0x1D` + `ENS1` restore).
- **Verified side-by-side MMIO trace**: `TMR0_TCSR`, `TMR0_TCMPR=0x2ee0`, `I2C0_I2CLK=0x1d`, `SPI0_CNTRL=0x46`, `SPI0_DIVIDER=0x176f`, `SPI0_SSR=0x0`, `SPI0_CNTRL2=0x100`, `UART1_FCR=0x6`, `UART1_LCR=0x3`, `UART1_TOR=0x1`, `UART1_BAUD=0x25`, `SYS_IPRSTC2`, `SYS_P1_MFP=0xac00`, `SYS_P3_MFP=0x3000`, `CLK_APBCLK=0x21105`, `CLK_CLKSEL1=0x0`, `CLK_PLLCON=0xc22e`, `P0_PMD=0x1`, `P1_PMD=0x100`, `P2_PMD=0x404`, `P3_PMD=0x1`, `P0.0=0`, and `P1.4` latch all match Stock OEM verbatim. (`WDT_WTCR=0x683` keeps `WTRE=1`, strictly safer than OEM `0x4c0`.)

---

## 7. Round 7 UART1 Survivability & Zero-Boot-Loop Audit (Suite 12)

Following the register parity fixes above, Track B was hardened to guarantee `UART1` comes up and answers regardless of downstream faults, crystal/clock state, or hostile boot registers, with zero boot loops:

### 7.1 Hardening Changes
- **`include/m0516_regs.h`**: Added `CLK_PWRCON_OSC10K_EN (1u << 3)` and `UART_FSR_ERR_MASK 0x00000071u`.
- **`src/hal_m0516.c`**:
  - `hal_clock_init_48mhz()` explicitly clears `CLK_CLKDIV = 0u`, enables internal `10 kHz LIRC` (`OSC10K_EN`), and sets `CLK_CLKSEL1 = 0x3` (`WDT_S = 11` = `LIRC`, leaving `TMR0_S = 0` and `UART1_S = 0` on `HXT`) under `SYS_UNLOCK()`/`SYS_LOCK()`.
  - `hal_wdt_init_enable()` ensures `OSC10K_EN` + `WDT_S = 3` under `SYS_UNLOCK()` so the watchdog stays alive even if `12 MHz HXT` fails.
  - `hal_tmr0_init_1khz()` & `hal_uart1_init_19200()` wrap `CLK_CLKSEL1` writes in `SYS_UNLOCK()`/`SYS_LOCK()`; `UART1` clears sticky `UART_FSR = UART_FSR_ERR_MASK` before enabling `UART_IER_RDA`.
  - `UART1_IRQHandler()` bounds the RX drain loop (`limit = 32u`) and W1C-clears `UART_FSR_ERR_MASK`.
  - `hal_delay_ms()` adds a bounded CPU-cycle fallback guard (`spin = (ms + 1u) * 20000u`) with WDT kicks every 256 iterations so a dead `TMR0` IRQ cannot hang boot.
  - `i2c0_bus_recover()` kicks `hal_wdt_kick()` during recovery.
- **`src/bcm59121.c`**: `bcm59121_load_firmware()` tracks `consec_fail`, kicks WDT each chunk, and fast-aborts broadcast `0x7F` after **3** consecutive NACKs instead of 257 timeouts.
- **`src/main.c`**: Brings up `hal_uart1_init_19200()` immediately after `hal_tmr0_init_1khz()`, **before** `hal_fmc_check_config0()`, `hal_spi0_led_init()`, `hal_i2c0_init_400khz()`, `hal_pse_reset()`, and `bcm59121_probe_bus()`.
- **Simulator fix (`tools/sim_m0516_hardware.py`)**: Saved/restored full Cortex-M0 IRQ context (`R0..R7, R12, SP, LR, CPSR` + `SP - 32`) inside Suite 3's `_run_irq()` helper (fixing fake-IRQ `CPSR` corruption on `0xFE_badcsum`).

### 7.2 Suite 12 (`sim_m0516_round7_uart1_survivability.py`) — 10/10 PASS
| Scenario | Result | Worst WDT Gap (instrs) | WDT Kicks |
|---|---|---|---|
| `12.1` Strict `SYS_REGWRPROT` + hostile `CLKSEL1`/`CLKDIV` | **PASS** | `100,000` | `60,279` |
| `12.2` Dead `12 MHz HXT` crystal (PLL fallback) | **PASS** | `100,000` | `37,352` |
| `12.3` Shorted `I2C0` bus (`SI` stuck 0) | **PASS** | `350,000` | `769` |
| `12.4` Zero `BCM59121` chips (all NACK) | **PASS** | `100,000` | `60,279` |
| `12.5` `0x7F` broadcast NACK fast-abort (3 tries) | **PASS** | `100,000` | `58,730` |
| `12.6` Dead `TMR0` IRQ (bounded spin guard) | **PASS** | `50,000` | `8,673` |
| `12.7` Corrupt DataFlash (bad CRC + `0xDEAD`, `num_ports=0xFF`) | **PASS** | `100,000` | `60,013` |
| `12.8` `UART1` 128 B noise flood + sticky `FSR=0x71` storm | **PASS** | `100,000` | `114,423` |
| `12.9` `P2.0=0` global disable + `BOD_IRQHandler` during boot | **PASS** | `100,000` | `60,279` |
| `12.10` Real dumped LDROM `v17.1` boot + post-`E0 C0 AA` IAP entry | **PASS** | — | — (`erases=0` accepted; post-`E0 C0 AA` erased 80 pages → `PC=0x00000e71`) |

- **Worst-case WDT gap**: `350,000` instructions vs `10,000,000` budget (~`11 ms` vs `1,638 ms` hardware WDT = `>140×` margin). Zero `SYS_REGWRPROT` violations.

### 7.3 Updated Build Artifacts, CRCs & Regression Matrix
- **Track B footprint (`m0516lde1_poe.elf`)**: `text = 26,304 B`, `data = 0 B`, `bss = 3,296 B` (`min_sp = 0x20000db0`, `512 B` used / `208 B` headroom).
- **Updated Track B SHA-256s**:
  - `m0516lde1_poe.elf`: `c810ecd42b405dbfaab2ef8209d3f88373224c69fba2266431251ddefc63b582`
  - `m0516lde1_poe.bin`: `801af8eac8b4405b47caf97a8593308de8a36d0ad2811dee74601c35ddf67d6f`
  - `m0516lde1_poe_raw_40k.bin`: `8e80f63c801d59f3811b8289e4e05f793615de84243c1a967f83accb98eef64e` (`CRC-16/BUYPASS = 0xa9ed`)
  - `m0516lde1_poe_h3c.bin`: `a8cc3e2e6938bd532280ec44b9c0e202fb702a7d12008dc47b3cdc5074e61ea3` (`CRC-16/XMODEM = 0x4967`)
- **Track A (untouched bit-for-bit)**:
  - `oem_1.4.0_b3_patched_2way_raw_40k.bin`: `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1` (`CRC-16/BUYPASS = 0xa144`)
- **Full Regression on `CRC=0xa9ed`**:
  - `make test`: **6/6 PASS (ASan/UBSan clean)**; `make verify-oem`: **PASS**; `make repro`: **PASS**
  - `sim_m0516_hardware.py` (Suites 1–4): **4/4 PASS** (`UART1_BAUD=0x25`, `TMR0_TCMPR=0x2ee0`, `SPI0_CNTRL=0x47`, `CNTRL2=0x100`, `latched=0x000001`, `WDT_WTCR=0x00000683`)
  - `sim_m0516_round3_poe_tool.py` (Suite 9): **10/10 PASS**
  - `sim_m0516_round5_live_replay.py` (Suite 10): **PASS**
  - `sim_m0516_round6_boot_to_shutdown.py` (Suite 11, updated `CLK_CLKSEL1 == 0x3` check): **7/7 PHASES PASS** (`WDT_kicks=485,909`, `P3.0_toggles=62`, `SPI0_shifts=1,065`, `P1.4_latches=356`)
  - `sim_m0516_round7_uart1_survivability.py` (Suite 12): **10/10 PASS**

---

## 8. Live Silicon Verification & 4-Port Packed ACK Fix (`192.168.1.20`)

With explicit user approval, Track B clean-room C23 was flashed onto production core switch `192.168.1.20` via `poe_tool_mips_4kec` over `/dev/ttyS1`:

### 8.1 Initial Live Flash (`CRC=0xa9ed`) & Full Hardware Diagnostic
- Flashed cleanly on first try (`683` chunks, `exit 0`).
- Ran new `poe_tool_mips_4kec diag --port /dev/ttyS1 --burst 50` at **~7.7 min** post-flash (`uptime 460,782 → 465,459 ms`):
  - **Zero hardware issues**: `i2c_err=0 → 0`, `bcm_reload=1 → 1`, zero WDT resets, `chips=3` (`0x20`, `0x22`, `0x24`), all 24 ports `st=1 en=1 mode=3 ltype=1 prio=2 lim=30W`, smooth per-chip ADC thermal sensor gradient (`chip0 205–207 C`, `chip1 201 C`, `chip2 195–196 C` under Stock H3C `0x04AD` scaling quirk), `CONFIG0/1 = 0xf82fff7f / 0xffffffff`, `LDROM = 0x20000728 / 0x000000d5`, `IAP_FLAG = 0xffffffff`.
  - `UART1` resilience: `0xFE` bad-checksum **PASS**, `0xFD` short-frame **PASS**, `0x20` recovery **PASS**, `50×2` (100-frame) burst **PASS (0 errors)**.
  - All 3 `BCM59121 B0` chips reported `rst_cause=0x0f` (expected boot-latched `0x4000F01C` value captured once after `P2.5` reset + `0x70 0x40`, unchanging during runtime).
  - Live `ubus call poe manage` toggled `lan1` `Searching → Disabled → Searching`.

### 8.2 Software Fixes Applied & Re-Verified Live (`CRC=0xfe16`)
1. **4-port packed ACK parity (`src/poe_proto.c`, `tests/test_poe_firmware.c`)**: Stock OEM echoes `(port, 0x00)` per valid slot on `0x11`, `0x15`, `0x1A`, and `0x1C` (leaving `0xFF, 0xFF` for unused/OOR slots). Track B previously wrote `tx[2] = 0u` and left `tx[3..9] = 0xFF`, causing 6× harmless `realtek-poe` startup warnings (`Command 1a/1c/15 failed for port 0 with code 255`). Fixed all 4 opcodes and added unit test assertions for full, partial, and OOR slots.
2. **`poe_tool.c` Track B & `diag` subcommand**: Added Track B `CR` / `num_chips` verification to `probe --patch` and `flash --verify-patch`, added `cmd_diag`, fixed `0x40` to pass `&z` (`rx[2]=0`), and silenced spurious `rst_cause` warning on normal `0x0f` boot latch.
- **Updated Track B footprint & SHA-256s (`text = 26,384 B`, `data = 0 B`, `bss = 3,296 B`)**:
  - `m0516lde1_poe.elf`: `ce903f61aa9552a6949c806f53c81f8675f2eceea3a1874f6a142096414b9fd2`
  - `m0516lde1_poe.bin`: `b3267d2262cb4fef877fef2e97831af938a9e2321187617d1fd13ad81fc361cd`
  - `m0516lde1_poe_raw_40k.bin`: `043340468e86daa17ea985abf5221fff9a050e11c4b8ef81c2638b206b51fb5e` (`CRC-16/BUYPASS = 0xfe16`)
  - `m0516lde1_poe_h3c.bin`: `9e663eae2a239ae08d11a0288c88085545ce76f41af04c5a55940f9930f77fe5` (`CRC-16/XMODEM = 0x0e16`)
  - `poe_tool_mips_4kec`: `df0e0c1496669d3ada454dbc79d11a1782f387004b963a37aed2df596f78247d`
  - **Track A (untouched)**: `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1` (`CRC-16/BUYPASS = 0xa144`)
- **Offline verification**: `make clean && make all patch-oem test verify-oem repro && make poe-tool` **exit 0**; Suites 1–4 (`4/4`), 9 (`10/10`), 10 (`PASS`), 11 (`7/7`, `min_sp=0x20000db0`, `208 B` headroom, `WDT_kicks=485,906`), 12 (`10/10`) **ALL PASS**.
- **Live re-flash (`--verify-patch`) & `diag --burst 50` on `192.168.1.20`**:
  - `0x61`: `calc=stored=0xfe16 match=1 tag=CR.3`
  - `0x40 chip`: `40 04 00 20 22 24 ff ff ff ff ff a5`
  - `0x63`: `uptime=9056→13741 ms`, `i2c_err=0→0`, `bcm_reload=1→1`, `flags=0x00`, `chips=3`
  - `=== DIAG PASS (0 failures) ===`
  - `realtek-poe` restarted (`19:39:53`): `/usr/libexec/poe-verify.sh` → `ok=24/24 missing=none`, `reported_budget=333`, `device_id=57633`, **`logread` shows ZERO `Command 1a/1c/15 failed` warnings and ZERO errors**.
