# HPE 1920-24G-PoE+ 370W (`JG926A`) — U-Boot & Open PoE Firmware Audit & Remediation Report

**Target Project (`.69` Host)**: `C:\Users\Sanjay\Documents\AI Projects\HPE 1920-24G-PoE+ 370W (JG926A)`  
**Build & Simulation Host (`.15` Host)**: `/home/zero/rea-projects/jg926a` & `/home/zero/u-boot-jg926a` (mirrored to `/home/zero/publish/hpe-jg926a-{poe-firmware,uboot}`)  
**Hardware Cross-Checked**: Realtek `RTL8382M` (MIPS 4KEc), Macronix `MX25L25635E_2c_3V_2c_256Mb_2c_v1_3-3371151.pdf`, Nuvoton `DS_M051(DN_DE)_Series_EN_Rev1.03.pdf`, Broadcom `BCM5912X Octal Power Sourcing Equipment Controller.pdf`  
**Production Guardrail**: Live production core switch `192.168.1.20` was **never touched**. All fixes were built, verified, and synchronized strictly on `.15` and `.69`.

> [!IMPORTANT]
> **Remediation Status — `24 / 24` Findings Fixed, Rebuilt & Verified (`0` Warnings, `100%` Suite Pass)**:
> - **All 19 original audit issues** (`BCM-01..05`, `LDROM-01..03`, `M0516-01..05`, `TOOL-01`, `UBOOT-01..05`) **plus 5 additional silicon/differential findings** (`BCM-06`, `BCM-07`, `M0516-06`, `M0516-07`, `LDROM-04`) discovered during head-to-head Unicorn simulation and instruction-by-instruction disassembly of the dumped Stock `BCM59121 B0` (`0x402c`), `M0516LDE` (`1.4.0 B3`), and live `LDROM v17.1` (`4,044 B`) ROMs have been fixed, cleanly cross-compiled (`-Wall -Wextra -Werror`, zero warnings), verified under ASan/UBSan + Unicorn differential + 2-MCU coupled closed-loop simulations, and synced with bit-for-bit SHA-256 parity across `.15` and `.69`.
> - **Live `192.168.1.20` Operational Reminder**: Until the rebuilt U-Boot (`u-boot-jg926a-rom.bin`) is scheduled for maintenance flashing into `mtd0`, clear `0xbf00ff80` (`bootcount`) on OpenWrt before performing 4 consecutive warm reboots / `sysupgrade` cycles.

---

## 1. Architecture & Rebuilt Artifact Inventory (`.15` == `.69` Verified)

```mermaid
flowchart LR
    subgraph MainBoard["Main Board (RTL8382M MIPS 4KEc @ 500 MHz)"]
        SPI["MX25L25635E 32 MiB SPI NOR\nmtd0: U-Boot 2026.10 (298,959 B)\n0x50000: U-Boot Env (64 KiB)\nmtd6: H3C VFS + OpenWrt 25.12.7"]
        CPU["RTL8382M SoC\nOpenWrt + realtek-poe + luci-app-poe"]
        SRAM["Boot SRAM 0xbf00ff80\nbootcount (auto-reset + h3cboot fallback)"]
        SPI <--> CPU
        SRAM <--> CPU
    end

    subgraph PoEBoard["PoE+ Daughterboard (370 W Budget, 24 Ports)"]
        LDROM["Nuvoton M0516LDE LDROM (4 KiB)\n2,700 B used (ISP_EN + REGWRPROT + ISB + PORCR)"]
        APROM["Nuvoton M0516LDE APROM (40 KiB)\nClean-Room C23 (CRC 0x5fda / 0xdc20)\nor Track A Patch (CRC 0xa144)"]
        BCM["3x Broadcom BCM59121B0KMLG (16 KiB RAM)\nI2C0 @ 400 kHz: 0x20, 0x22, 0x24\nClean-Room C23 (11,016 B, CRC 0xfc5b)"]
        LDROM --> APROM
        APROM <-->|"0x26 (71B) / 0x8B / 0x69 (139B)"| BCM
    end

    CPU <-->|"UART1 /dev/ttyS1\n19200 8N1 (12-byte frames, TIOCEXCL/flock)"| APROM
```

| Subsystem | Rebuilt Artifact | Size | CRC (`BUYPASS` / `XMODEM`) | Verified SHA-256 (`.15` == `.69`) |
|---|---|---:|---|---|
| **U-Boot `2026.10` (ROM / `mtd0`)** | `payloads/u-boot-jg926a-rom.bin` | `298,959 B` (`<= 320 KiB`) | — | `54caaf96fbc256043f913a5851452da9deaa81a83b31d75caec3e23d519bbe47` |
| **U-Boot `2026.10` (RAM Chainload)** | `payloads/u-boot-jg926a-ram.bin` | `295,431 B` | — | `9d47470da44d94b86e0a5f3a1fa31d80c4f149544220b0d5079f45fea311224e` |
| **U-Boot H3C 7z BootWare Package** | `payloads/u-boot-jg926a.h3c` | `116,880 B` | H3C + 7z `CRC32` valid | `c893502a436d73821b15fab883b228106a523edd3b3d3064e99cf27494514898` |
| **Clean-Room `BCM59121 B0` (`15,872 B`)** | `bcm59121-firmware/build/bcm59121_b0_clean_15872.bin` | `15,872 B` (`11,016 B` code) | — | `420504e19b91386ba8635e6b1ba61f52583b0e93d750f3011ef7f2a2dd1a3233` |
| **Clean-Room `BCM59121 B0` (`16 KiB`)** | `bcm59121-firmware/build/bcm59121_b0_clean_16k.bin` | `16,384 B` | `0xfc5b` | `af17913fc080f9fcb394df17ff868814ca479170d842aa3765f30d5a1f1e23cd` |
| **Clean-Room `M0516` (`BCM_FW=clean`)** | `poe-firmware-m0516/build/m0516lde1_poe_raw_40k.bin` | `40,960 B` (`text=27,456 B`) | `0x5fda` / `0xc377` | `392dc6a3abd286f290e009f9d1a6c68463efaa1575f2234e4d5c3dd50dc48b32` |
| **Clean-Room `M0516` H3C (`BCM_FW=clean`)** | `poe-firmware-m0516/build/m0516lde1_poe_h3c.bin` | `41,300 B` | `0x5fda` / `0xc377` | `842e35243e41cf3073dba9a072ccbf1938e4ad401298eff00fb733da899baf5d` |
| **Clean-Room `M0516` (`BCM_FW=oem`)** | `poe-firmware-m0516/build/m0516lde1_poe_oem_bcm_raw_40k.bin` | `40,960 B` (`text=27,456 B`) | `0xdc20` / `0x592b` | `e2d86ed7c86b12ba5785064560c25beb270d086644fb5107b69956050853c7ac` |
| **Track A Patched OEM `1.4.0 B3`** | `poe-firmware-m0516/build/oem_1.4.0_b3_patched_2way_raw_40k.bin` | `40,960 B` | `0xa144` / `0xaa8b` | `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1` |
| **Clean-Room `M0516` LDROM (`4 KiB`)** | `untested/poe-ldrom-m0516/build/m0516lde1_ldrom_4k.bin` | `4,096 B` (`2,700 B` used) | — | `c32b07ab53804ac7fcd69f30efabdc3e9f7a2d143383912b576885c961f1201d` |
| **Static MIPS 4KEc `poe_tool`** | `poe-firmware-m0516/build/poe_tool_mips_4kec` | `450,544 B` | — | `b57354e28efc3b349c04b71f5110bb1ce194e11ad3c5e318c6cd5489a676098d` |

---

## 2. Master Summary of All 24 Findings & Applied Fixes

*(Includes the 19 initial audit findings plus 5 additional hardware/differential findings — `BCM-06`, `BCM-07`, `M0516-06`, `M0516-07`, and `LDROM-04` — caught while running head-to-head Unicorn simulations and line-by-line disassembly against the real Stock OEM binaries.)*

| ID | Severity | Component | Issue Summary | Fix Applied & Verification |
|---|---|---|---|---|
| **BCM-01** | **CRITICAL** | `bcm59121-firmware` | `hw_read_class_raw()` read 10-bit `ADC_RAW_V` (`0..1023`) instead of 12-bit OTP-calibrated `mode_i==3` current; Class 3/4 (`>=1047`) unreachable | Latched 12-bit calibrated `comp_i` when `mode_i == 3u` in `IRQ2_ADC_Handler` (`st->class_i_raw[p]`); verified in `S15` head-to-head vs Stock `0x402c` |
| **BCM-02** | **CRITICAL** | `bcm59121-firmware` | 2-event PoE+ classification omitted `CLASS_BANK_CTRL=0` during Mark window (`1 -> 1 -> 0` instead of `1 -> 0 -> 1 -> 0`) | Added `set_class_pulse(st, b, p, 0u)` on Event-1 -> Mark transition; verified exact `[1, 2, 1, 2, 0]` sequence matching Stock OEM |
| **BCM-03** | **CRITICAL** | `bcm59121-firmware` | Non-atomic read-clear race on `cb->hw_events` between `main()` and `IRQ3..10` dropped fault/disconnect IRQs | Wrapped `(hw_events, sw_events, pending)` snapshot-and-clear in `cpsid i` / `cpsie i` critical section; qualified ISR-shared state `volatile` |
| **BCM-06** | **CRITICAL** | `bcm59121-firmware` | *(Differential catch)* `cbank[b].timer` clocked at `100 Hz` (`SysTick` `10 ms`) instead of `1 kHz` (`IRQ2` `1 ms`), stretching 2-event class `10x` (`510 ms` vs IEEE `51 ms`, `150 ms > 30 ms` `T_CLE1` max) | Disassembled Stock `0x4df6 -> 0x7340` (`IRQ2`); moved `cbank[b].timer` tick to `1 kHz` `bcm_telemetry_update()` (`15+12+15+9 = 51 ms`) & `250 ms` `CLASS_TO` watchdog; verified in `S15` |
| **BCM-07** | **CRITICAL** | `bcm59121-firmware` | *(Differential catch)* Granting 2-event Class-4 PoE+ never latched `s[1] |= 0x80` (`high_power_mode`) or `ILIM |= 0x80` (`2x` shunt), collapsing limit from `31.2 W` to `16.2 W` on FET turn-on | Matched Stock `0x5e42`/`0x5e5a`: set `s[1] |= 0x80`, `FET_PORT_CTRL |= 0x04`, `ILIM_PORT_CTRL |= 0x80` + `k_4pair_ilim` on PoE+ grant, and `s[0]=0x61`; verified at `18.6 W` in `S15` & `M6` |
| **LDROM-01** | **CRITICAL** | `poe-ldrom-m0516` | Locked `SYS_REGWRPROT` & missing `CLK_AHBCLK.ISP_EN` caused all FMC reads/erases/writes to silently no-op (`CRC(0)==0` false pass) | Enabled `CLK_AHBCLK.ISP_EN`, unlocked/locked `SYS_REGWRPROT` around every FMC ISP op, checked/cleared `ISPFF`, and enforced both in `sim_ldrom_differential.py` (`8/8 PASS`) |
| **LDROM-02** | **CRITICAL** | `poe-ldrom-m0516` | `CLK_CLKSTATUS` defined at `0x50000220` (`PLLCON`) instead of `0x5000020C`; HXT check always timed out | Fixed `CLK_CLKSTATUS = 0x5000020C`, polled `OSC22M_STB` (`bit 4`) before `HIRC` fallback, and updated Unicorn MMIO check (`8/8 PASS`) |
| **M0516-06** | **CRITICAL** | `poe-firmware-m0516` | *(Coupled-loop catch)* `bcm59121_poll_step()` checked `if (st < 2)` before `fault_code & 0x02`, starving every power grant from Stock `BCM59121 B0` (`BCM_FW=oem`, `s[3]=1, s[1]=0x43`) | Reordered grant logic in `bcm59121.c` to inspect `st == 6 || (fault_code & 0x02)` before `st < 2`; verified full closed-loop `FET=0x65` delivery in `M7_coupled_oem_bcm` |
| **M0516-07** | **CRITICAL** | `poe-firmware-m0516` | *(Round-6 HIL catch)* `4 KiB` SRAM stack frame in `main() -> bcm59121_poll_step() -> TMR0_IRQHandler` dipped below `_ebss`, clobbering `g_poe_state.hal` | Extracted `noinline boot_load_dataflash()`, unified `io_buf[139]` (`-303 B` peak stack), moved `hal` to offset `0`, asserted `>= 512 B` linker margin; verified `min_sp = 0x20000e0c` (`108 B` untouched above `_ebss`) |
| **UBOOT-01** | **HIGH** | `u-boot-jg926a` | Uncleared SRAM `bootcount` (`0xbf00ff80`) survived warm WDT reboots and parked switch at `=>` shell on 4th reboot | Updated `recovery` in `hpe-jg926a.h` to clear `0xbf00ff80..84` and fall back to `h3cboot` when TFTP server is absent, dropping to shell only if both fail |
| **UBOOT-02** | **HIGH** | `u-boot-jg926a` | `do_h3crestore` erased `mtd6` without checking `len >= klen`, full VFS FAT chain, or H3C / 7z CRCs | Added `h3c_mem_read_chain()` (with cyclic-FAT bitmap) + `h3c_validate_image()` (all H3C XMODEM CRCs + 7z Start/NextHeader `CRC32`) **before** `spi_flash_erase()` (`6/6` ASan tests) |
| **M0516-01** | **HIGH** | `poe-firmware-m0516` & `luci-app-poe` | `luci-app-poe` encoded `Critical=0, High=1, Low=2`, whereas `realtek-poe` & Stock H3C/BCM wire protocol use **`3=Critical, 2=High, 1=Low`**; tie-break shed `lan1` before `lan24` | Fixed `luci-app-poe` (`config.js`, `status.js`) to standard `Low/High/Critical` -> wire `1/2/3`, kept `poe_proto.c` `0 -> 3` outer loop matching Stock OEM, and fixed tie-break `0..num_ports-1` (`lan24 -> lan1`) |
| **M0516-02** | **HIGH** | `poe-firmware-m0516` | Single NACKing `BCM59121` during non-blocking reload pinned `*chip_idx` forever, freezing all 24 ports | Interleaved reload chunks across chips by advancing `*chip_idx` every step and capped consecutive reload NACKs (`16` -> hardware reset / mark absent) |
| **BCM-04** | **HIGH** | `bcm59121-firmware` | `main()` called `bcm_pack_telemetry_69()` on `0x26` config writes, wiping `port_events[]` 50 ms before `SLA+R` | Saved `g_bsc_rx_len`, gated `0x26` on `rx_len >= 71`, supported repeated-START (`0x8B` + `Sr`), and cleared `port_events[]` only on `SLA+R` completion (`0xC0`/`0xC8`) |
| **M0516-03** | **MEDIUM** | `poe-firmware-m0516` & `bcm59121-firmware` | Budget-shed ports never auto-recovered on load drop and pulsed detect/class every `2.48 s` | Added `10 s` (`200`-step) hysteresis auto-recovery (`15.4 W` / `30.0 W` headroom) in `poe_budget_recover_step()` and suppressed detect/class pulses on shed ports in `bcm59121_fsm.c` while keeping wire `0x26` parity |
| **M0516-04** | **MEDIUM** | `poe-firmware-m0516` | DataFlash gaps: missing `rev_map` rebuild, unstored `0x1F800` factory map, dropped `disconnect_type`, partial `log_to_phy` | Upgraded DataFlash to `v7` (backward-compatible with `v6`), persisted `disconnect_type` & `0x1F800` factory map, rebuilt `rev_map` with bijective validation, and completed `log_to_phy()` across `0x06`/`0x10`/`0x13`/`0x18`/`0x2A`/LEDs |
| **LDROM-03** | **MEDIUM** | `poe-ldrom-m0516` | `0x09` safe-exit rebooted into erased `0xFFFFFFFF` APROM without CRC check; `E0 80` ACKed unaligned/oversize frames | Gated `0x09` `exit_pending` on `ldrom_verify_aprom()` (refusing blank/corrupt APROM) and returned `0xFE` on unaligned or `> 60 B` `E0 80` frames |
| **LDROM-04** | **HIGH** | `poe-ldrom-m0516` | *(Silicon disassembly catch)* `CLKSEL0[5:3]=0` ran `SysTick` at `12 MHz` (`0.5 ms` vs `1.0 ms`); missing `ISB` after `ISPTRG`, `SYS_PORCR=0x5AA5`, `BOD`/`WDT` ISRs, `P2.5` high hold, & 12B Comware `E0 40` | Set `STCLK_S=010` (`HXT/2 = 6 MHz -> 1.000 ms`), added `isb` after `FMC_ISPTRG=1`, `SYS_PORCR=0x5AA5`, reentrant `BOD`/`WDT` ISRs (`WTIS=7`), `P2.5=1`, `APBCLK` before `UART1_RST`, and `2B`/`12B` `E0 40` (`8/8` host + `8/8` Unicorn) |
| **UBOOT-03** | **MEDIUM** | `u-boot-jg926a` | `u32`/`u64` integer wraparound in `h3c_boot.c` (`fh_off + sizeof + payload_len`, `sz_skip_crcs`, `next_off + next_size`) & buffer overlap | Converted all bounds checks to subtraction form, added `h3c_ranges_overlap()` guard against `H3C_VERIFY_ADDR`, and verified overflow vectors under ASan/UBSan |
| **TOOL-01** | **MEDIUM** | `poe_uart_iap.py` & `poe_tool.c` | `--verify-patch` rejected Clean-Room `"CR"` firmware (exit 5); neither tool locked `/dev/ttyS1` against `realtek-poe` | Accepted both `"P2"` (`'A'`) and `"CR"` (`'C'`) in `poe_uart_iap.py`, and enforced `TIOCEXCL` + non-blocking `flock(LOCK_EX | LOCK_NB)` with active-holder PID detection in both tools |
| **UBOOT-04** | **MEDIUM** | `mkh3cimg.c` & `mkh3cvfs.c` | Signed `char` left-shift UB in `crc16_xmodem()` corrupted upper 16 bits (`0xFF00xx00`) on `1/512` payloads; text-mode `fopen` | Changed to `uint8_t` with `& 0xFFFFu` mask, binary `"rb"`/`"wb"` `fopen()`, and clean `-std=c23 -Wall -Wextra -Werror` compilation |
| **UBOOT-05** | **LOW** | `u-boot-jg926a` | Stale `ipaddr=192.168.1.102`; missing `READ_ONCE`/`sync` order in `rtl838x_eth`; `CSB0` stuck low on SPI error; `EN4B` left active; `\0` escape in `apply_port.py` | Set `ipaddr=192.168.1.20`, added `READ_ONCE`/`WRITE_ONCE` after `sync`, de-asserted `CSB0` on error + rejected full-duplex `tx && rx`, sent `EX4B (0xE9)` in `_machine_restart()`, and switched `hpe-jg926a.h` emitter to raw string (`0` warnings) |
| **M0516-05** | **LOW** | `poe-firmware-m0516` & `poe_tool.c` | `64 B` (`63 % 12 = 3`) `UART1` ring overflowed/desynced during `2.3 s` boot load; `poe_tool.c` missing `_DEFAULT_SOURCE` | Expanded `UART1_RX_RING_SIZE` to `128u`, added `_DEFAULT_SOURCE` / `_DARWIN_C_SOURCE` and sized `/proc` path buffers (`512 B`) cleanly for GCC 14 `-Werror=format-truncation` |
| **BCM-05** | **LOW** | `bcm59121-firmware` | OTP word-30 `g_port_v_trim_adj[8]` discarded (`(void)`); per-port V-trim unused | Applied `g_port_v_trim_adj[p]` (`0x81cc` OTP word-30 trim nibble) during port initialization and reset recovery |

---

## 3. Key Technical Deep-Dives From Remediation & Differential Verification

### 3.1 Broadcom `BCM59121 B0` — Exact IEEE 802.3at Hardware & Timing Parity (`BCM-01..07`)
- **Files**: `bcm59121-firmware/src/main_bcm59121.c`, `bcm59121-firmware/src/bcm59121_fsm.c`, `bcm59121-firmware/src/bcm59121_math.c`, `bcm59121-firmware/include/bcm59121_core.h`, `bcm59121-firmware/tools/sim_bcm59121_differential.py`
- Enabling true head-to-head execution of **`S15` (2-event Class-4 PoE+ bring-up + `18.6 W` load + MPS disconnect)** against Stock OEM `BCM59121 B0` (`0x402c`) in Unicorn uncovered two additional silicon-critical bugs alongside `BCM-01..05`:
  1. **`1 kHz` vs `100 Hz` Classification Clock Domain (`BCM-06`)**: Disassembly of Stock `0x4df6: bl 0x7340` inside `IRQ2_ADC_Handler` proved `bcm_class_step()` is driven by the `1 ms` ADC interrupt (`15 ms` Event 1, `12 ms` Mark 1, `15 ms` Event 2, `9 ms` Mark 2 = **`51 ms` total**, right inside IEEE 802.3at `6..30 ms` `T_CLE` and `6..12 ms` `T_ME`), whereas Clean-Room was ticking `cbank[b].timer` in `10 ms` `SysTick` (`510 ms` total, violating IEEE `T_CLE1 <= 30 ms` by `5x`!). Moving `cbank[b].timer` to `bcm_telemetry_update()` (`1 kHz`) produced identical `[1, 2, 1, 2, 0]` `CLASS_BANK_CTRL` transitions (`2=Mark` in Stock, matched in Clean-Room).
  2. **High-Power `s[1] |= 0x80` & `2x` Shunt Latch on Grant (`BCM-07`)**: Disassembly of Stock `0x5e42` and `0x5e5a` showed that granting power to a 2-event Class-4 PD sets `s[1] |= 0x80`, `FET_PORT_CTRL |= 0x04`, and `ILIM_PORT_CTRL |= 0x80` (`2x` current-sense range). Without `s[1] |= 0x80`, `bcm_is_high_power_mode()` dropped to `0` (`16.2 W` Type-1 cap) as soon as `FET` turned ON (`s[1] |= 0x08`), tripping SW overload on any `> 16.2 W` PoE+ PD.

### 3.2 Nuvoton `M0516LDE` APROM, `luci-app-poe` & Host Tools (`M0516-01..07`, `TOOL-01`)
- **Files**: `poe-firmware-m0516/src/bcm59121.c`, `poe-firmware-m0516/src/poe_proto.c`, `poe-firmware-m0516/src/main.c`, `poe-firmware-m0516/linker/m0516lde1.ld`, `luci-app-poe/www/luci-static/resources/view/poe/config.js`, `luci-app-poe/www/luci-static/resources/view/poe/status.js`, `poe-firmware-m0516/tools/poe_tool.c`, `poe-firmware-m0516/tools/poe_uart_iap.py`
- **End-to-End Priority Semantics (`M0516-01`)**: Cross-checking OpenWrt's `realtek-poe` source (`Low -> 1, High -> 2, Critical -> 3` on `0x1A` wire command) against Stock `M0516` (`0x18e0`) and Stock `BCM59121 B0` (`0x5768`) proved the MCU wire protocol natively uses `0..1=Low, 2=High, 3=Critical`, while `luci-app-poe` (`config.js` / `status.js`) was writing numeric `0/1/2` into `/etc/config/poe` instead of `Low/High/Critical` strings (or `1/2/3`). Updating `luci-app-poe` to emit standard OpenWrt `Low`/`High`/`Critical` values (with legacy `1/2/3` compatibility) + fixing tie-breaking in `poe_proto.c` (`idx = 0..23`, shedding `lan24` before `lan1`) aligns LuCI, `realtek-poe`, Clean-Room `M0516`, and Stock OEM `M0516`.
- **`BCM_FW=oem` Closed-Loop Compatibility (`M0516-06`)**: Stock `BCM59121 B0` (`0x54f2`) reports a classified PD awaiting host grant via `s[1] |= 0x02` (`fault_code = 0x43`) while keeping `s[3] = 1` (`SEARCHING`) whenever `action_flags[p] & 0x80 == 0`. Fixing branch order in `bcm59121_poll_step()` unlocked full closed-loop power delivery with **both** Clean-Room `BCM59121` (`M6_coupled_loop`) and Stock OEM `BCM59121` (`M7_coupled_oem_bcm`).
- **`4 KiB` SRAM Stack-Collision Elimination (`M0516-07`)**: Round-6 full-lifecycle Unicorn stress testing caught `SP` dipping into the end of `.bss` (`g_poe_state.hal`) when `TMR0_IRQHandler` preempted `bcm59121_poll_step()`. Splitting `boot_load_dataflash()` out of `main()`, sharing `io_buf[139]` in `bcm59121_poll_step()`, placing `hal` at struct offset `0`, and enforcing `ASSERT(_estack - _ebss >= 0x200)` in `m0516lde1.ld` kept `min_sp = 0x20000e0c` (`108 B` untouched margin above `_ebss = 0x20000da0` across `492,736` WDT kicks).

### 3.3 Nuvoton `M0516LDE` Clean-Room LDROM (`LDROM-01..04`)
- **Files**: `untested/poe-ldrom-m0516/src/startup_ldrom.c`, `untested/poe-ldrom-m0516/src/main_ldrom.c`, `untested/poe-ldrom-m0516/src/ldrom_proto.c`, `untested/poe-ldrom-m0516/tests/test_ldrom.c`, `untested/poe-ldrom-m0516/tools/sim_ldrom_differential.py`
- Fixed `CLK_CLKSTATUS` (`0x5000020C`), `OSC22M_STB` polling (`250,000` cold-start iterations), `CLK_AHBCLK.ISP_EN` (`bit 2`), `SYS_REGWRPROT` unlock/lock around every FMC read/program/erase with `ISB` pipeline synchronization (`0x0296` in `LDROM v17.1`) and `ISPFF` error detection, `SYS_PORCR = 0x5AA5` analog POR glitch mask (`0x00e2`), `CLKSEL0.STCLK_S = 010` (`HXT/2 = 6 MHz -> 1.000 ms` SysTick), `P2.5` (`PSE_RESET#`) high hold (`0x0c50`), `BOD_IRQHandler`/`WDT_IRQHandler` (`WTIS=7`), `0x09` CRC verification gate, `2B` + `12B` `E0 40` commit compatibility, and strict `E0 80` alignment/length rejection (`0xFE`).

### 3.4 Custom U-Boot `v2026.10` & H3C Image/VFS Tooling (`UBOOT-01..05`)
- **Files**: `payloads/apply_port.py`, `payloads/h3c/mkh3cimg.c`, `payloads/h3c/mkh3cvfs.c`, `payloads/tests/test_h3c_boot_host.c`, `payloads/tests/run_h3c_tests.py`
- Hardened `do_h3crestore` so `mtd6` (`0x300000`) is **never** erased unless: (1) source `[addr, addr+len)` does not overlap staging `0x83000000`, (2) the complete `openwrt-kernel.bin` FAT chain walks cleanly without truncation or cycles (`visited` bitmap -> `-ELOOP`), and (3) `h3c_validate_image()` verifies `imgh->header_crc`, `fileh->header_crc`, JG926A product/device IDs (`0x3c010501` / `0x00010029`), `fileh->file_crc` (`CRC-16/XMODEM`), and the inner 7z `StartHeaderCRC` + `NextHeaderCRC` (`CRC32`).

---

## 4. Verification Scorecard (Post-Fix)

| Suite / Target | Environment | Result | Key Metrics Verified |
|---|---|---|---|
| `bcm59121-firmware` Host Unit Suite | `gcc -std=c23 -fsanitize=address,undefined` | **`12 / 12 PASS`** | `mode_i==3` 12-bit class current, `1 -> 0 -> 1 -> 0` Mark transitions, `0x26` vs `SLA+R` event retention, `s[1] \|= 0x80` high-power latch |
| `bcm59121-firmware` Unicorn Differential (`sim_bcm59121_differential.py`) | ARMv6-M Unicorn vs Stock `0x402c` | **`17 / 17 PASS`** | **`S15` head-to-head OEM == Clean** (`51 ms` 2-event PoE+, `18.6 W` 16x boxcar, MPS disconnect); `248 B` peak stack; faster than Stock on `IRQ0`/`IRQ2`/`IRQ3` |
| `poe-ldrom-m0516` Host + Unicorn Differential (`sim_ldrom_differential.py`) | ASan/UBSan + Unicorn + PTY (`683` chunks) | **`8/8` + `8/8 PASS`** | `SYS_REGWRPROT` + `ISP_EN` + `ISB`; `PORCR=0x5AA5`; `STCLK=HXT/2`; `BOD`/`WDT` ISRs; `2B`/`12B` `E0 40`; `40,960 B` PTY flash -> APROM handoff |
| `poe-firmware-m0516` Host Unit Suite | `gcc -std=c23 -fsanitize=address,undefined` | **`6 / 6 PASS`** | Priority `3..0` + `lan24 -> lan1` tie-break, `10 s` hysteresis recovery, single-chip NACK reload survival, DataFlash `v7` + `rev_map` + `0x1F800` |
| `poe-firmware-m0516` Unicorn HIL Suites (Rounds 1, 2, 3, 5, 6, 7) | ARMv6-M Unicorn + PTY + `poe_tool` | **`100% PASS`** | Boot -> `0x7F` load -> budget shed -> `0x1B` persist -> WDT reboot -> `0x50` 3-chip reload -> `0xE0` IAP; `min_sp = 0x20000e0c` (`108 B` untouched margin); `10/10` UART1 fuzz/flood survivability |
| 2-MCU Coupled & Edge-Case Suite (`analysis/test_stock_vs_clean_edge_cases.py`) | 2x ARMv6-M Unicorn (`M0516 <-> BCM59121`) | **`25 / 25 PASS`** | **`0 BUG`, `0 FAIL`, `0 GAP`**; **`M6_coupled_loop` (Clean<->Clean `17.7 W`)** & **`M7_coupled_oem_bcm` (Clean<->Stock OEM `0x402c` `FET=0x65`)** both pass |
| U-Boot `v2026.10` + H3C VFS/7z Host Suite (`payloads/tests/run_h3c_tests.py`) | `mips-openwrt-linux-musl-gcc` 14.3 + `gcc`/`clang` ASan/UBSan | **`6 / 6 PASS`** | `0` compiler warnings on `build-ram` (`288.5 KiB`) & `build-rom` (`292.0 KiB <= 320 KiB`); overlap, truncation, cyclic FAT, 4-CRC bit-flips, and `u32`/`u64` overflow vectors all rejected with `0` flash erases |

---

## 5. Engineering Risk & Hardware Recovery Assessment: Flashing `LDROM`

> [!WARNING]
> **Honest Engineering Answer on "100% Success" Flashing `LDROM`**:
> - **No firmware never tested on physical silicon can be promised `100%` first-try live success without SWD attached** — even after `1,931`-line disassembly parity against `LDROM v17.1`, `DS_M051` Rev 1.03 register verification, `8/8` ASan/UBSan unit tests, and `8/8` Unicorn ARMv6-M differential scenarios.
> - **How `LDROM` can and cannot be flashed**:
>   1. **UART1 (`poe_tool` / `/dev/ttyS1`) CANNOT flash `LDROM`**: Both stock `LDROM v17.1` and clean-room `LDROM` keep `FMC_ISPCON.LDUEN = 0` (`LDROM` write-protected) and limit `E0 80` writes to `APROM` (`0x00000000..0x00009FFF`). This is what makes `APROM` updates over UART1 brick-resistant.
>   2. **External `Nu-Link` SWD ICP (`ICE_DAT = P4.6`, `ICE_CLK = P4.7`, `nRST`, `VDD = 3.3 V`, `VSS`) — 100% Recoverable**: With a hardware `Nu-Link` SWD programmer wired to the daughterboard's SWD pads and verified to read `SYS_PDID = 0x30005A00` + match your backed-up `jg926a_poe_m0516lde1_ldrom_4k.bin` (`SHA-256 = f327f893bf991983e1b65b2e02fd8d3079f9e71edc68524c4d650941c395607e`), you have **100% hardware-level recovery** via Nuvoton ICP even if `LDROM` is blank or interrupted mid-erase (`CONFIG0 = 0xF82FFF7F` has `LOCK = 1`, unlocked).
>   3. **Self-Flashing `LDROM` from `APROM` (`FMC_ISPCON.LDUEN = 1`) WITHOUT SWD — NEVER DO THIS ON LIVE PRODUCTION**: Because `CONFIG0` has `CBS = 01` (MCU always boots `LDROM` at `0x00100000` first on reset), any power dip, brown-out, or bug during the `8 x 512 B` (`~160 ms`) `LDROM` erase/program window leaves the MCU with no valid reset vector at `0x00100000`, bricking the PoE daughterboard until an external `Nu-Link` SWD probe is soldered/connected.
> - **Recommendation for `192.168.1.20`**: Leave the factory `LDROM v17.1` untouched on the production switch (it is already healthy and `CBS=01` brick-resistant, while `APROM` + `3x BCM59121 B0` already run 100% clean-room C23 code). Only test `m0516lde1_ldrom_4k.bin` on spare hardware or when a `Nu-Link` SWD programmer is physically attached and verified.
