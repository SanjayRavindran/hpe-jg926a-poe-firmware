# JG926A PoE+ Firmware — 221/221 Recovery, Gap Remediation & Local Simulation Report

**Date**: 2026-12-26  
**Live Switch Status (`192.168.1.20`)**: **UNTOUCHED** — zero serial opens, zero restarts, zero flashes. Awaiting explicit user approval before any live action.

---

## 1. Executive Summary

- **`221 / 221` (100%) `M0516LDE1` functions recovered** — all 7 Thumb `__ARM_common_switch8` functions previously skipped by Ghidra (`0x10d8`, `0x1490`, `0x2514`, `0x2798`, `0x2c60`, `0x473c`, `0x48b0`) were disassembled with exact jump-table resolution, literal pools, and caller lists (`analysis/poe_m0516lde1_decomp/recovered_7/`).
- **All `15` forensic gaps (`G1–G15`) + `3` simulation-caught bugs fixed** across `poe-firmware-m0516/` and `tools/poe_uart_iap.py`.
- **Two verified, 100% bit-for-bit reproducible images built** (`make repro` PASS, zero compiler warnings under `-Wall -Wextra -Werror`, host ASan/UBSan **5/5 PASS**):
  - **Track A (Recommended First Flash)**: `build/oem_1.4.0_b3_patched_2way_raw_40k.bin` — minimal **661-byte** surgical patch on stock OEM `1.4.0 B3` adding 2-way diagnostic opcodes **`0x60..0x63`** while leaving 100% of Broadcom/H3C PSE logic untouched.
  - **Track B (Full Clean-Room)**: `build/m0516lde1_poe_raw_40k.bin` — full C11 replacement (`23,664 B` `.text` including embedded `15,872 B` `BCM59121 B0` RAM firmware, `0 B` `.data`, `3,048 B` `.bss`).
- **4 / 4 local ARM Cortex-M0 (`unicorn 2.1.4`) + virtual PTY simulation suites PASSED**, including end-to-end flash (`Stock → Patched`) and bit-exact rollback (`Patched → Stock`) using the real `tools/poe_uart_iap.py`.

---

## 2. 7 Missed Functions Recovered (`214/221` → `221/221` = 100%)

Saved in `analysis/poe_m0516lde1_decomp/recovered_7/` (`.asm` + `.c` + `SUMMARY.md`):

| Function | Range | Callers | Role |
|---|---|---|---|
| `0x10d8` | `0x10d8..0x1167` | `0x396`, `0x39e`, `0x3ae`, `0x1182`, `0x4a24` | `WDT_Control(cmd, arg)` (`0x40004000` `WDT_WTCR` + NVIC IRQ1) |
| `0x1490` | `0x1490..0x1587` | `0x191e` | `UART_RX_Dispatch()` — 12-byte frame validator, checksum, high-nibble router (`0x00..0x50`, `0xE0`) |
| `0x2514` | `0x2514..0x2797` | `0x155a` | `CMD_GlobalCfg()` — `0x02`, `0x06`, `0x07`, `0x09`, `0x0A`, `0x0B`, `0x0D`, `0x0E`, `0x17`, `0x18` (bank budget/guard) |
| `0x2798` | `0x2798..0x2c5f` | `0x1572` | `CMD_Ext4x()` (`0x40..0x47`) + contains `I2C1` slave (`0x2a1c`), `UART1` (`0x2ab4`), `I2C0` RX/TX (`0x2b40`, `0x2bd0`) ISRs |
| `0x2c60` | `0x2c60..0x2ec7` | `0x156c`, `0x2980` | `CMD_PortCfg()` — multi-port setter (`0x00..0x1F`, `0x28`, `0x29`, `0x46`) |
| `0x473c` | `0x473c..0x47b3` | `0x1eda` | `LED_SetPortStatus(port, status)` — maps `PSE_STATUS` into `0x20000d38[port]` |
| `0x48b0` | `0x48b0..0x498b` | `0x48a2` | `PortCfg_SetField(port, field, val)` — 17-field mutator for `0x20000180[port*5]` & dual port map |

---

## 3. Complete Gap Remediation Ledger

| Gap | Fix Applied | Verified By |
|---|---|---|
| **G1** (IAP 5 B vs 60 B chunks) | Rewrote `tools/poe_uart_iap.py` to exact Comware protocol: `E0 E0 AA` + `1 s`, `E0 C0 AA` + `1.5 s`, **`683 × (E0 80 hi lo + ≤60 B)`** (`100 ms` delay), `5 s`, `E0 40`, `10 s`, `0x20` verify | Suite 4 PTY flash & rollback |
| **G2** (Missing `BCM59121` RAM loader) | Embedded `blobs/bcm59121_b0_payload_15872.bin` via `src/bcm59121_fw.S`; implemented `0x70 0x80` × 256 (`0x40 0x2C` CRC) + `0x70 0x40` broadcast (`0x7F`) + per-chip reload | Suite 3 exact SHA-256 `28e086a0...` on all 3 chips |
| **G3** (`UART0` vs `UART1`) | Switched host UART to **`UART1` (`0x40150000`)** on `P1.2/P1.3` (`SYS_P1_MFP \|= 0xC00`, `19200 8N1`) | Suite 3 cold boot + live `UART1` replies |
| **G4** (`0x26` 18 B vs 71 B, `0x69` 131 B vs 139 B) | Reimplemented exact **71 B `0x26`** and **139 B `0x69`** (`power_bank @ 0x21`, `chip_status @ 0x82`, `events @ 0x83..0x8A`) | Host tests + `bcm59121.c` |
| **G5** (`0x20` & `0x30` offsets) | Matched OEM `0x2ec8` byte-for-byte (`0x20`: `dev_id @ tx[5..6]`, `fw=20.3 @ tx[7,10]`, `mcu=1 @ tx[8]`; `0x30`: `V, I, temp_C, P`) | Suite 1/2/3 exact hex match |
| **G6** (`E0 C0 AA` LDROM handoff) | `hal_jump_ldrom()` resets `P2.5`, writes `0xDEADBEEF` to `0x1FC00` + `0x20000FFC`, writes `SYS_RSTSRC=3`, sets `FMC_ISPCON.BS=1`, resets via `SCB_AIRCR=0x05FA0004` | Suite 2 & Suite 3 verified |
| **G7** (`HIRC` vs `HXT 12 MHz`) | Enabled external `HXT 12 MHz` crystal (`CLK_PWRCON \|= 1`) → `48 MHz` PLL (with HIRC fallback) | Suite 3 verified |
| **G8** (Missing GPIO pins) | Implemented `P2.0` (active-low Global Disable), `P2.1` (Fault Alert), `P2.6` (strap), `P2.7` (mode), `P0.0` + `SPI0` (`LED_SUPPORT`), `P3.0` | Suite 2/3 & host test |
| **G9** (`0x8970`/`0x8978` tables) | Fixed `uint8_t[8]` `{162,42,74,162,162,162,162,162}` + `uint16_t[4]` `{225,265,312,370}` | Host tests |
| **G10** (`CONFIG0` bit 7 check) | Added `hal_fmc_check_config0()` on boot | Suite 3 cold boot |
| **G11** (DataFlash persistence) | Added `df_save_config()` / `df_clear_config()` / `df_factory_reset()` + boot load (`0x1F000`, `0x1F260`, `0x1F800`) | Code + Suite 3 |
| **G12–G14** (Extended opcodes) | Added `0x18` bank-indexed budget/guard, `0x21..0x27`, `0x2A`, `0x2E`, `0x40..0x47`, `0x50..0x55` (`SYS_PDID`), `0x60..0x63` | Host tests + Suite 1/2/3 |
| **G15** (Track A hook) | Fixed `oem_patch_2way.ld` (forces `oem_patch_entry` at **`0x8A80`**), hooked **`0x14FE..0x1505`** + **`0x156A`** (`bne 0x1502` → `bne 0x14fe`) | **Caught & proven by Unicorn Suite 2!** |
| **Bug #16** (SRAM overflow) | Eliminated duplicate `port_telem[96]` from `g_chips`; `.bss = 3,048 B` (`968 B` stack margin) | Linker assert + size |
| **Bug #17** (`0xE0 C0 AA` subcmd byte) | Fixed `poe_proto.c` to check **`rx[1] == 0xC0 && rx[2] == 0xAA`** (matching OEM `0x2ec8`!) | **Caught & proven by Unicorn Suite 3!** |

---

## 4. Built Artifact Inventory & Exact Diffs (`make repro` PASS)

| Artifact (`poe-firmware-m0516/build/`) | Size | `CRC-16/BUYPASS` | `CRC-16/XMODEM` | SHA-256 |
|---|---:|---|---|---|
| `oem_1.4.0_b3_patched_2way_raw_40k.bin` (**Track A**) | `40,960 B` | `0xdaa5` | `0x638d` | `9f036d616b828d81eaa33a5c35c27503f7f7f8fc4490e15a909e05567bc3bb65` |
| `oem_1.4.0_b3_patched_2way_h3c.bin` (**Track A H3C**) | `41,300 B` | — | `0x638d` | `fd12ac44e8cf4be2eb68c05bbee042559a30e490d62519c545fae5253203af9c` |
| `m0516lde1_poe_raw_40k.bin` (**Track B**) | `40,960 B` | `0x76a3` | `0xdd2d` | `5f18e5f5e6e6b77a7ffe71c8186ac9acc32f940991bd97c9d89c44268dc2d1e7` |
| `m0516lde1_poe_h3c.bin` (**Track B H3C**) | `41,300 B` | — | `0xdd2d` | `d11995bf6d895988279e97a064b1f4871649e2a0c416141a07f97c796baf2fda` |
| Reference OEM `1.4.0 B3` (`chmod 444`) | `40,960 B` | `0x2b75` | `0xf566` | `b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2` |

### Track A Strict Diff Proof (`661` total bytes changed out of `40,960 B`)
- **`0x14FE..0x1505`** (8 B): `02 28 01 d2 01 f0 e1 fc` → `07 f0 bf fa c0 46 c0 46` (`bl 0x8a80; nop; nop`)
- **`0x156A..0x156B`** (2 B): `ca d1` → `c8 d1` (`bne 0x1502` → `bne 0x14fe`, so `0x20..0x2E` passes through trampoline cleanly)
- **`0x8A80..0x8D0F`** (656 B): `oem_patch_2way` Thumb-1 payload (`4,592 B` free `0xFF` remaining before `0x9F00`)
- **`0x9FFE..0x9FFF`** (2 B): `2b 75` → `da a5` (`CRC-16/BUYPASS`)

---

## 5. Local Simulation Results (`tools/sim_m0516_hardware.py` — 4/4 PASS)

```text
=== SUITE 1: Stock OEM 1.4.0 B3 Baseline ===
  0x20_sysinfo  : 20 01 02 18 00 e1 21 14 01 02 03 57
  0x21_pstat0   : 21 02 00 02 04 04 01 00 00 00 00 2e
  0x23_syspwr   : 23 03 00 96 0d 02 00 02 ff ff ff ca
  0x25_pcfg0    : 25 04 00 00 00 00 00 00 00 ff ff 27
  0x26_pdet0    : 26 05 00 00 00 00 00 00 00 ff ff 29
  0x27_bank0    : 27 06 00 00 00 00 00 00 00 00 00 2d
  0x2A_grp0     : 2a 07 00 c2 00 00 00 00 00 00 00 f3
  0x2E_pmap0    : 2e 08 00 00 00 ff ff ff ff ff ff 30
  0x30_telem0   : 30 09 00 02 17 01 18 00 1e 00 96 1f
  0x55_pdid     : 55 0a 00 00 00 51 64 00 ff ff ff 11
  0xFE_badcsum  : fe ff ff ff ff ff ff ff ff ff ff f4
  SUITE 1 PASS: Stock OEM baseline verified.

=== SUITE 2: Track A Patched OEM 1.4.0 B3 (Zero-Regression + 0x60..0x63) ===
  ZERO REGRESSION: 11/11 stock opcodes 100% BYTE-IDENTICAL!
  0x60 readback : APROM='59121', LDROM=OK, CONFIG0=0xFFFFFF7F, invalid=0xFF OK!
  0x61 live CRC : calc=0xdaa5 stored=0xdaa5 match=1 tag='P2' OK!
  0x62 BCM slice: 62 19 00 00 a0 00 00 00 00 00 a2 bd OK!
  0x63 health   : chips=3 ports=24 p2=0xc1 marker='A' OK!
  0xE0 C0 AA    : SRAM[0x20000FFC]=0xdeadbeef OK!
  SUITE 2 PASS: Track A patched OEM 1.4.0 B3 verified in real Cortex-M0 execution!

=== SUITE 3: Clean-Room poe-firmware-m0516 Cold Boot in Unicorn ===
  HXT 12 MHz / 48 MHz PLL, UART1 (P1.2/P1.3), I2C0 (P3.4/P3.5), P2.5 reset: VERIFIED!
  3x BCM59121 RAM load (256 chunks + 0x40 0x2C + 0x70 0x40): EXACT SHA-256 MATCH (28e086a09df21c2a...)!
  0x20 / 0x61 / 0x55 replies over UART1: VERIFIED!
  E0 C0 AA LDROM handoff: 0x1FC00=0xDEADBEEF, 0x20000FFC=0xDEADBEEF, BS=1, SYSRESETREQ=0x05FA0004!
  SUITE 3 PASS: Clean-room firmware cold-booted & verified in Unicorn Cortex-M0!

=== SUITE 4: End-to-End Virtual PTY Flash & Rollback (poe_uart_iap.py) ===
  Flash Stock -> Patched OEM: 683 chunks, exact SHA-256=9f036d616b828d81... OK!
  Rollback Patched -> Stock OEM: 683 chunks, exact SHA-256=b1bccbe9f99ac4d3... OK!
  SUITE 4 PASS: Full PTY flash + Unicorn boot verify + rollback 100% bit-exact!
```

---

## 6. Pre-Flight Checklist Before Approving Any Live Flash on `192.168.1.20`

1. **Recommendation**: Flash **Track A (`oem_1.4.0_b3_patched_2way_raw_40k.bin`)** first — smallest blast radius (661 B diff, 100% stock Broadcom/H3C PSE code intact).
2. **Pre-flash safety steps** (once approved):
   - Confirm no PoE devices attached and switch on stable AC (via Atorch `.24`).
   - Stop `realtek-poe` (`/etc/init.d/poe stop`) so `/dev/ttyS1` has exclusive access.
   - Wait for `E0 C0 AA` → LDROM `"Waiting for Valid Image"` check **before** streaming chunks.
   - Keep `jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin` staged for instant rollback if needed.
3. **First thing to do AFTER Track A boots**:
   - Read live `CONFIG0/1` (`0x300000`) and full 4 KiB **LDROM** (`0x100000..0x100FFF`) via opcode `0x60` to back them up forever and verify `LOCK` bit!
4. **Hardware fallback if LDROM IAP ever fails**: Standard Nuvoton M0516 **SWD** header (`ICE_CLK`, `ICE_DAT`, `nRESET`, `GND`, `3.3V`) recovers everything with a `$3` CMSIS-DAP / ST-Link adapter (assuming `CONFIG0.LOCK` is not blown).
