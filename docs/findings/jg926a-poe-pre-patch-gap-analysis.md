# JG926A PoE+ Subsystem — Pre-Patch Forensic Re-Analysis & Gap Audit

**Date**: 2026-12-26  
**Scope**: Complete pre-patch audit of (1) Nuvoton `M0516LDE1` `1.4.0 B3` firmware, (2) newly extracted Broadcom `BCM59121 B0` embedded RAM firmware (`0x4B68..0x8967`), (3) live OpenWrt `25.12.7` `realtek-poe` binary (read-only), and (4) HPE Comware `comware.app` `0xE0` UART IAP updater.  
**Safety Status**: **ZERO** edits made to `poe-firmware-m0516/`. **ZERO** writes or serial opens performed on live switch `192.168.1.20`. All OEM reference binaries preserved read-only (`chmod 444`).

> **Bottom Line**: Performing this re-analysis **prevented a guaranteed brick and a non-functional clean-room firmware**. We discovered **12 concrete defects/gaps** across our current `poe-firmware-m0516/` prototype and `poe_uart_iap.py` — including the wrong UART peripheral (`UART0` vs **`UART1`**), the wrong crystal clock (`HIRC` vs **`HXT 12 MHz`**), a **completely wrong `0xE0 0x80` IAP chunk format** (5-byte per-byte vs **60-byte chunks with 4-byte header + 100 ms delay**), a **missing 16 KiB Broadcom `BCM59121 B0` RAM firmware loader**, a **wrong `0x26` I2C config packet length** (18 B vs **71 B**), a **wrong `0x69` I2C telemetry packet length** (131 B vs **139 B**), and **every byte of `0x20` GET_SYS_INFO and `0x30` telemetry placed at the wrong frame offset**.

---

## 1. Severity-Ranked Gap & Defect Matrix

| # | Severity | Component | Current Prototype Assumption | Verified Ground Truth (Evidence) | Impact if Unfixed |
|---|---|---|---|---|---|
| **G1** | **CRITICAL (Brick)** | `tools/poe_uart_iap.py` | Streams `40,960 × 5-byte` frames `E0 80 <hi> <lo> <byte>` (`204,800 B` total) | Comware `drv_poe_pb_pse_firmware_comsend` (`0x8182b044..0x8182b158`, magic `0x88888889 >> 5` = `/60`) sleeps **`100 ms`**, sends a **4-byte header `E0 80 <hi> <lo>`**, then sends **60 raw data bytes** per chunk (`683` chunks total; `43,692 B` total) | **100% guaranteed brick** on UART IAP flash |
| **G2** | **CRITICAL (Dead Hardware)** | `src/bcm59121.c` / `main.c` | Assumes `BCM59121 B0` chips boot autonomously from internal ROM | `BCM59121 B0` is **RAM-booted over I2C** by `M0516LDE1` (`0x1908.c` state 2 broadcasts `0x7F` + `0x2448.c` per-chip reload): `256 × 64 B` writes (`0x70 0x80 <hi> <lo> <64 B>`) from flash `0x4B68..0x8967` + `0x40 0x2C` (`CRC-16/BUYPASS`), then `0x70 0x40` to run | PSE chips never boot; all 24 PoE ports stay dead |
| **G3** | **CRITICAL (No Comms)** | `src/hal_m0516.c` | Uses **`UART0` (`0x40050000`)** on `P3.0/P3.1` | Host UART is **`UART1` (`0x40150000`)** on **`P1.2 (RXD1) / P1.3 (TXD1)`** (`0x1448.c`: `SYS_P1_MFP (0x50000034) \|= 0xC00`, `FUN_00000f20(0x100000, ...)`, `19200 8N1`). `UART1` is also used by `M058LAN` (`0x1428`) | OpenWrt `realtek-poe` on `/dev/ttyS1` cannot communicate at all |
| **G4** | **CRITICAL (Wrong Wire Format)** | `src/bcm59121.c` | Sends **18-byte** `0x26` I2C write; reads **131-byte** `0x69` packet (`power_bank` @ `0x82`) | Proven from BOTH `M0516LDE1` (`0x1fd4.c`/`0x1d58.c`) AND `BCM59121` (`0x43ea.c`): `0x26` write is **71 bytes (`0x47`)**; `0x69` read is **139 bytes (`0x8B`)** with `power_bank` @ `0x21`, die/status byte @ `0x82`, and 8 port event bytes @ `0x83..0x8A` | `BCM59121` rejects/misinterprets every config & telemetry transaction |
| **G5** | **CRITICAL (Incompatible Protocol)** | `src/poe_proto.c` | `0x20` GET_SYS_INFO has `num_ports` @ `tx[2]`, `fw_major` @ `tx[5]`, `dev_id` @ `tx[7..8]`; `0x30` returns status/class/fault | Proven from `0x2ec8` (`0x2f62..0x2fca`, `0x329c..0x3378`) + live `ubus call poe info`: `0x20` has `flags @ tx[2]`, `num_ports @ tx[3]`, `map_en @ tx[4]`, `dev_id @ tx[5..6]` (`0xE121`), `fw_major @ tx[7]` (`20`), `mcu_type @ tx[8]` (`1`), `sys_status @ tx[9]`, `fw_minor @ tx[10]` (`3`); **`0x30` returns `(V, I, temp_C, P)`** | OpenWrt `realtek-poe` parses garbage firmware version, port count, and telemetry |
| **G6** | **HIGH (LDROM Recovery Risk)** | `src/hal_m0516.c` | `hal_jump_ldrom()` sets `FMC_ISPCON.BS=1` + `SYSRESETREQ` without marking DataFlash | OEM `0x1204(1)` + `0x15d0`: (1) resets PSE (`P2.5`), (2) erases DataFlash page **`0x1FC00`** and writes magic **`0xDEADBEEF`**, (3) writes `SYS_RSTSRC (0x50000004) = 3`, (4) sets `FMC_ISPCON.BS = 1`, (5) writes `SCB_AIRCR = 0x05FA0004` (while `0x2ec8` `E0 C0` also sets SRAM **`0x20000FFC = 0xDEADBEEF`**!) | LDROM may fail to enter IAP update mode or leave stale config pages |
| **G7** | **HIGH (Wrong Clock Source)** | `src/hal_m0516.c` | Enables internal **`HIRC` 22.1184 MHz** (`CLK_PWRCON \|= 1<<2`) | OEM `0x4a30.c` / `0x0b58.c` enables external **`HXT 12 MHz` crystal** (`CLK_PWRCON \|= 1`) and drives PLL to **`48 MHz`** (`0x02dc6c00`) | UART baud drift / I2C timing error on real silicon |
| **G8** | **HIGH (Missing Pin Handling)** | `src/hal_m0516.c` | Treats `P2.0`, `P2.1`, `P2.6`, `P2.7`, `P0.0` as unused | **`P2.0`**: active-low Global Disable input (forces ports off `& 0xFC` + sets `0x20` `tx[9]` bit 2). **`P2.1`**: Fault/Alert output (low on fault). **`P2.6`**: feature flag (`DAT_20000053` bit 1). **`P2.7`**: Master UART1 (`1`) vs Slave I2C1 (`0`) strap. **`P0.0`**: SPI0/LED latch | Hardware global-disable pin ignored; slave mode broken; alert LED dead |
| **G9** | **MEDIUM (Wrong Table Type)** | `src/bcm59121.c` | `bcm59121_class_limit_dw` is `uint16_t[8]` with Class 4 = `300` | OEM `0x8970` is **`uint8_t[8] = {162, 42, 74, 162, 162, 162, 162, 162}`**; Class 4 / PoE+ limits live in separate 4×`uint16_t` table at **`0x8978 = {225, 265, 312, 370}`** (`0x3b4c.c`) | Wrong class power accounting for budget enforcement |
| **G10** | **MEDIUM (Missing `CONFIG0` Check)** | `src/main.c` | Does not inspect `CONFIG0` (`0x300000`) | OEM `0x4a30.c` reads `CONFIG0 (0x300000)` and clears bit 7 (`0xFFFFFF7F`, **`CBS[0]`** = boot from APROM with IAP enabled) if set | Custom image may lose `CONFIG0` self-healing if bit 7 differs |
| **G11** | **MEDIUM (DataFlash Map Incomplete)** | `src/main.c` | Reads `0x1F800` for `0xDEAD` only; never writes DataFlash on `0x1A` save | OEM persists `0x1F000` (128 B global cfg), `0x1F080` (480 B port cfg), `0x1F260` (96 B port map), `0x1F800` (196 B factory map, magic `0xDEAD`), and `0x1FC00` (`0xDEADBEEF` IAP flag); `0x1204(5)` erases & saves; `0x1204(8)` factory-wipes | `SAVE_CONFIG` (`0x1A`) doesn't persist across power cycles |
| **G12** | **LOW (Missing `0x21..0x27`, `0x40..0x47`, `0x50..0x55`)** | `src/poe_proto.c` | Only stubs a subset of opcodes; omits `0x22`, `0x25`, `0x27`, `0x40..0x47`, `0x50..0x55` (`0x55` returns `SYS_PDID`!) | Full dispatch table in `0x1490` covers `0x00..0x0E`, `0x10..0x1E`, `0x20..0x2E`, `0x30..0x31`, `0x40..0x4F`, `0x50..0x55`, `0xE0` | Diagnostic/extended queries return blank `0xFF` frames |

### What Is Still NOT Directly Observable (True Residual Unknowns)
1. **Nuvoton `M0516LDE1` on-chip 4 KiB LDROM (`0x00100000..0x00100FFF`)**: Not part of the 40 KiB APROM update image and cannot be read back over stock UART. Only observable via physical SWD (`ICE_CLK`/`ICE_DAT` on `P4.6`/`P4.7`) or by reading back from a patched APROM running opcode `0x60`.
2. **Nuvoton `CONFIG0`/`CONFIG1` live fuse bits** (`0x00300000`/`0x00300004`): Specifically whether security `LOCK` (bit 1) or `DFEN` (bit 0) is set on the live chip — only observable via SWD or a patched APROM FMC readback opcode.
3. **Broadcom `BCM59121 B0` internal mask ROM (`0x00000000..0x00003FFF`)**: Handles the `0x70 0x80` / `0x70 0x40` RAM-boot loader and verifies the `0x40 0x2C` `CRC-16/BUYPASS` trailer (inferred from trailer matching `0x0000` over `0x0000..0x3FFF`).
4. **Live `realtek-poe` MIPS16e exact opcode disassembly**: `realtek-poe.mips.elf` (`16,485 B`, `e_flags=0x74001005`) uses **MIPS16e** compressed instructions, which REA/Ghidra 12.2 rejects (`architecture_unsupported`). We extracted all strings and cross-checked live `ubus call poe info`, confirming full alignment on `v20.3`, `Nuvoton M05xx LAN Microcontroller`, `budget=370`, `ports=24`, and global-disable/reset/dirty status strings.

---

## 2. Verified Nuvoton `M0516LDE1` Hardware Pinout & Boot Sequence

### Boot Sequence (`Reset_Handler` @ `0x00d4` → `main` @ `0x4a30` → Loop @ `0x1908`)
1. Sets vector/IRQ base (`_DAT_50000024`, `_DAT_50000380 = 0x1F`, `_DAT_50000100 = 0x88`).
2. `CLK_PWRCON |= 1` (enable external **12 MHz HXT crystal**), calls `FUN_00000b58(48000000)` → **48 MHz PLL**.
3. Configures GPIO ports 2, 3, 4, 5 (`FUN_00000c3c(2..5, 0)`), initializes `TMR0` at **1000 Hz** (`1 ms` tick), clears state RAM (`0x3a3c`).
4. Reads strap pins (`P2.6` → feature bit `DAT_20000053 & 2`; `P2.7` → Master UART1 if `1`, Slave I2C1 at `0x20 + P2[4:2]` if `0`).
5. Enables FMC ISP (`0x1290`: `CLK_AHBCLK |= 4`, `FMC_ISPCON |= 1`), reads `CONFIG0 (0x300000)`, clears bit 7 if set (`0x598`).
6. Initializes **UART1** (`0x1448`: `P1.2/P1.3`, `19200 8N1`) if `P2.7 == 1`, else **I2C1 slave** (`0x1388`: `P4.4/P4.5`).
7. Initializes **I2C0 master** (`0x1714`: `P3.4/P3.5`, `400 kHz`), pulses PSE reset **`P2.5`** (`0x3f14`), initializes LED (`0x1cac`), enters `0x1908`.

### Verified Pin Assignment
| Pin | Register / Code Ref | Function |
|---|---|---|
| `P0.0` | `0x4674` | SPI0 / LED latch control (cleared at init) |
| `P1.2 / P1.3` | `SYS_P1_MFP (0x50000034) \|= 0xC00` (`0x1448`) | **Host `UART1` (`0x40150000`) RXD1 / TXD1 @ `19200 8N1`** |
| `P1.4..P1.7` | `SYS_P1_MFP (0x50000034) \|= 0xA000` (`0x4680`) | `SPI0` (`0x40030000`) LED shift-register driver (`LED_SUPPORT`) |
| `P2.0` | `0x238a(0x20)` (`0x1fd4`, `0x2ec8`) | **Global Disable Input (active-low)** — forces ports off `& 0xFC`, sets `0x20` `tx[9]` bit 2 |
| `P2.1` | `0x1cbc` / `0x1cf8` (`0x21`) | **Fault / Alert Output** — driven low when `(0x200003b1 & 0x2000007c) != 0` |
| `P2[4:2]` | `0x4a30` | Slave I2C1 address offset (`0x20 + P2[4:2]`) |
| `P2.5` | `0x3f14` (`0x25`) | **PSE Hardware Reset** (active-low pulse, `50 ms` recovery) |
| `P2.6` | `0x4a30` | Board/budget feature strap (`DAT_20000053` bit 1 → `0x4800` sets `DAT_2000036f = 1`) |
| `P2.7` | `0x4a30` | Mode strap: `1` = Host UART1 master, `0` = Slave I2C1 |
| `P3.0` | `0x1308` | Status GPIO output |
| `P3.4 / P3.5` | `SYS_P3_MFP (0x5000003C) \|= 0x3000` (`0x1714`) | **PSE `I2C0` (`0x40020000`) SDA0 / SCL0 @ `400 kHz`** |
| `P4.4 / P4.5` | `SYS_P4_MFP (0x50000040) \|= 0x3000` (`0x1388`) | Slave `I2C1` (`0x40120000`) |

### Verified `M0516LDE1` DataFlash & LDROM Handoff Map
| Address | Size | Contents |
|---|---|---|
| `0x0001F000..0x0001F07F` | `128 B` | Global config (`0x20000360`, magic `0x96` / version `6`) |
| `0x0001F080..0x0001F25F` | `480 B` | 96 ports × 5 B port config (`0x20000180`) |
| `0x0001F260..0x0001F2BF` | `96 B` | 96 ports × 1 B port map (`0x20000440`) |
| `0x0001F800..0x0001F8C3` | `196 B` | Factory board map (`0x20000B00`, magic `0xDEAD`, `0x1cc8` / `0x3a24`) |
| `0x0001FC00..0x0001FDFF` | `512 B` | **IAP update flag page**: `0x1204(1)` writes **`0xDEADBEEF`** before jumping to LDROM |
| `0x20000FFC` (SRAM top) | `4 B` | Set to **`0xDEADBEEF`** by `0x2ec8` on `E0 C0` |

### Verified `M0516LDE1` Metadata Block (`0x9F00..0x9FFF`)
`59121` | `B0` | `DUAL` | `1.4.0` | `B3` | `400K` | `YES` | `M0516LDE1` | `Custom Features` | `LED_SUPPORT` | `CRC-16/BUYPASS` BE `0x2b75` @ `0x9FFE..0x9FFF`.

### `M058LAN` (`1.3.0 B3`) Sanity Cross-Check
- Uses **`UART1` (`0x40150000`)** (4 hits: `0x1428`, `0x19dc`, `0x2148`, `0x2f18`), writes **`0xDEADBEEF`** to **`0x20000FFC`** (hits `0x1820`, `0x35fc`, `0x3600`), and calls `SCB->AIRCR = 0x05FA0004` (`0x1bac`) — confirming the **shared Nuvoton LDROM contract** across both board revisions.

---

## 3. Complete Host 12-Byte UART Protocol (`0x1490` Dispatcher)

**Framing**: Fixed 12 bytes. `rx[11] = sum(rx[0..10]) & 0xFF`. Short frame (`len < 12`) → `tx[0] = 0xFD`. Bad checksum → `tx[0] = 0xFE`. Normal reply echoes `tx[0]=rx[0]`, `tx[1]=rx[1]`, `tx[11]=sum(tx[0..10]) & 0xFF`. Unhandled opcodes default to `0xFF`-filled echo.

### Top-Level Dispatch (`0x1490`)
- `cmd & 0xF0 == 0x00` (`0x00..0x0E`): `0x00, 0x01, 0x03, 0x05, 0x08, 0x0C` → `0x2c60`; `0x02, 0x04, 0x06, 0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0E` → `0x2514`
- `cmd & 0xF0 == 0x10` (`0x10..0x1E`): `0x14, 0x17, 0x18, 0x1B` → `0x2514`; others → `0x2c60`
- `cmd & 0xF0 == 0x20` (`0x20..0x2E`): `0x28, 0x29` → `0x2c60`; others → `0x2ec8`
- `cmd & 0xF0 == 0x30`: `0x30, 0x31` → `0x2ec8`
- `cmd & 0xF0 == 0x40`: → `0x2798`
- `cmd & 0xF0 == 0x50`: → `0x3484`
- `cmd & 0xF0 == 0xE0`: `0xE0` (and `0xE1`) → `0x2ec8`

### Verified Critical Reply Formats (`0x2ec8` & `0x3484`)
| Opcode | Handler | Verified TX Layout (`tx[2..10]`) |
|---|---|---|
| **`0x20`** | `0x2f62` | `tx[2]=mode_flags (0x20000053)`, `tx[3]=num_ports (24)`, `tx[4]=port_map_en`, **`tx[5..6]=0xE121` (BE dev_id)**, **`tx[7]=20` (fw_major)**, **`tx[8]=1` (`M05xx`)**, `tx[9]=status (bit0=dirty, bit1=reset, bit2=!P2.0_disable, bit3=factory_map)`, **`tx[10]=3` (fw_minor)** (clears `reset` bit!) |
| **`0x21`** | `0x308e` | `tx[2]=port`, `tx[3]=state (0..6)`, `tx[4]=class`, `tx[5]=raw_class`, `tx[6]=flags`, `tx[7]=limit_w`, `tx[8..10]=pair/fault/ext` |
| **`0x22`** | `0x3100` | `tx[2]=port`, `tx[3..7]=telem[+9, +8hi, +8lo, +10, +11]` (if `rx[2]==1`, sets latch bit 2 via `0x3bd0`) |
| **`0x23`** | `0x318a` | `tx[2..3]=total_consumption_dw (BE)`, `tx[4..5]=budget-guard_dw (BE)`, `tx[6]=active_bank`, `tx[7]=power_mode` |
| **`0x25`** | `0x31c6` | `tx[2]=port`, `tx[3..7]=port_cfg[0]` unpacked bitfields (enable, priority, limit_type, poe_plus, etc.) |
| **`0x26`** | `0x31fc` | `tx[2]=port`, `tx[3..7]=port_cfg[1..3]` + chip status nibble + mapping byte |
| **`0x27`** | `0x302c` | `tx[2]=active_bank`, `tx[3..4]=budget[bank] (BE)`, `tx[5..6]=guard[bank] (BE)`, `tx[7..8]=budget2[bank]`, `tx[9..10]=guard2[bank]` |
| **`0x2A`** | `0x3136` | `tx[2]=group (0..11)`, `tx[3..10]=8 × status/class/poe+ packed bytes` (`bit7=poe+`, `bits6:4=class`, `bits2:0=status`) |
| **`0x2E`** | `0x2fd0` | `tx[2]=port`, `tx[3..10]=8 × port_map[port..]` bytes |
| **`0x30`** | `0x329c` | `tx[2]=port`, **`tx[3..4]=voltage (BE)`**, **`tx[5..6]=current (BE, summed if 4-pair)`**, **`tx[7..8]=temp_C = 120 - ((0x4ad - raw) * 3) / 20 (BE)`**, **`tx[9..10]=power (BE, summed if 4-pair)`** |
| **`0x50`** | `0x34a0` | Write `DAT_2000006a` (per-chip reset bitmask, BE u16) |
| **`0x51`** | `0x34ae` | Read 8 B of `0x200003e0` (physical→logical map) |
| **`0x52`** | `0x34c6` | Read 8 B of `0x20000440` (logical→physical map) |
| **`0x53`** | `0x34de` | Write `DAT_2000008e` (global watt margin offset) |
| **`0x54`** | `0x34e6` | Read raw port status bitfields + `0x20000d38[port]` |
| **`0x55`** | `0x352e` | Read **`SYS_PDID` (`*(uint32_t *)0x50000000`, BE)** + `DAT_200000a9` |
| **`0xE0`** | `0x3434` | `sub=0xC0`: set `0x20000FFC = 0xDEADBEEF`, schedule `0x1204(1)` (write `0x1FC00`, jump LDROM). `sub=0xE0`: schedule `0x1204(2)` (clear config). `sub=0xF0`: schedule `0x1204(5)` (factory reset). |

*(Full raw disassembly of all 10 `__ARM_common_switch8` functions is saved on `.15` in `/tmp/m0516_switches.asm`.)*

---

## 4. Broadcom `BCM59121 B0` Embedded Firmware REA Report

- **Extracted Binary**: `backups/poe_firmware/jg926a_bcm59121_b0_ram_16k.bin` (`16,384 B`, `chmod 444`)
- **SHA-256**: `28e086a09df21c2ad0037d95a48e159f6a3af78794e311093cc78458349c28a5`
- **Source**: `jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin` bytes `0x4B68..0x8967` (`15,872 B`), zero-padded `0x3E00..0x3FFD`, trailer `0x40 0x2C` at `0x3FFE..0x3FFF`.
- **Integrity / Signing Verdict**: **Unsigned!** The trailer `0x40 0x2C` is exact **`CRC-16/BUYPASS` BE** over `0x0000..0x3FFD` (`crc16_buypass(img[0..0x3FFF]) == 0x0000`).
- **ELF Wrapper**: `analysis/poe_bcm59121_b0.elf` (VMA `0x00004000`, entry `0x0000415D`, byte-exact `16,384 B` roundtrip).
- **REA / Ghidra 12.2**: **`112 / 112` functions decompiled (0 failures!)** to `analysis/poe_bcm59121_b0_decomp/functions/` (Evidence ID `ev_d82bff03432019e711f24ba417d34dfa12e850cc28e81513d277b138c80f769d`).

### Memory Map & Key Peripherals
- **RAM code**: `0x00004000..0x00007DFF` (`Initial_SP = 0x000089E8`, `Reset_Handler = 0x0000415D`)
- **RAM data/state**: `0x00008000..0x00008600` (I2C RX `0x825F..0x82A5`, I2C TX `0x82F7..0x8381`, port cfg `0x8440`, telemetry `0x8568`)
- **I2C Slave Peripheral**: `0x40008000` (`IRQ0_Handler` @ `0x47c2`; buffer cap `0x98` B; `DAT_0000825b = 0x8B` TX len)
- **Hardware OTP / Calibration**: `0x4000A000` (31 words loaded in `0x488c.c` to `0x40BC+`)
- **ADC / Sensing Engine**: `0x4000C000` (`0x4a06.c` computes calibrated port voltage, current, die temp, and resistance)
- **Hardware Reset Trigger**: `_DAT_4000b000 = 0x100; _DAT_4000b008 = 3` (fired by `0x26` byte `0x42 == 0xB3`)

### Verified Runtime I2C Packets (Zero Other Runtime Opcodes Exist)
- **Host → BCM59121 `0x26` Write (`71 B` / `0x47`)**:
  - `0x00`: `0x26`
  - `0x01..0x10`: `8 × uint16 BE` power-shed/group masks (`0x85C8..0x85D6`)
  - `0x11`: global power mode (`DAT_200003b4`)
  - `0x12..0x39`: `8 × 5 B` per-port configuration blocks (`0x8271..0x8298`)
  - `0x3A..0x41`: `8 × 1 B` per-port action flags (`clear_fault`, `reset`, `force_off`, etc.)
  - `0x42`: `0xB3` triggers hardware reset
  - `0x43`: UVLO threshold offset; `0x44`: OVLO offset (`+0x374`); `0x45`: disconnect/auto; `0x46`: global flags (`0x8256`)
- **BCM59121 → Host `0x69` Read (`139 B` / `0x8B`)**:
  - `0x00`: `0x69`
  - `0x01..0x20`: `32 B` (`8 × 4 B` port status from `0x81E0`)
  - `0x21`: `power_bank` (`0x80E9`)
  - `0x22..0x81`: `96 B` (`8 × 12 B` port telemetry from `0x8568`)
  - `0x82`: chip status/bank byte (`FUN_00004e78()`)
  - `0x83..0x8A`: `8 B` per-port latched event flags (cleared on read)

---

## 5. Verified Comware `0xE0` IAP Wire Protocol & Recovery Risk

From `comware.app` (load base **`0x80100000`**, `drv_poe_pb_pse_firmware_comsend` @ `0x8182ac04`, `clear_config` @ `0x81835790`, `clear_image` @ `0x818358e8`):

1. **`clear_config`**: 12-byte frame `E0 E0 AA FF FF FF FF FF FF FF FF 62` → sleep **`1000 ms`**
2. **`clear_image`**: 12-byte frame `E0 C0 AA FF FF FF FF FF FF FF FF 42` → sleep **`1500 ms`**
3. Disable 24 ports, `0x8181c594(1, 1)` → sleep **`5000 ms`** → PSE reset (`0x8181c594(6, 0)`) → sleep **`10000 ms`**
4. **Firmware stream (`60-byte` chunks!)**: for `i = 0 .. len(raw)-1`:
   - Whenever `i % 60 == 0`: sleep **`100 ms`**, send **4-byte header `0xE0 0x80 (i >> 8) (i & 0xFF)`**
   - Send raw byte `raw[i]`
5. Sleep **`5000 ms`** → send **2 bytes `0xE0 0x40`** → flush UART → sleep **`10000 ms`** → sleep **`50 ms`** → post-commit check (`0x8182a44c`)
6. Poll version (`0x20`) up to 10×2s → PSE reset → sleep **`10000 ms`** → poll version up to 10×2s → finalize (`0x8181c594(0x15, 0)`) → sleep **`3000 ms`**.

**Hardware Recovery Plan if IAP Ever Fails**: Because the Nuvoton `M0516LDE1` exposes standard ARM **SWD** (`ICE_CLK` / `ICE_DAT` + `nRESET` + `GND` + `3.3V`), a `$3` CMSIS-DAP/ST-Link/J-Link recovers APROM, LDROM, DataFlash, and `CONFIG0` completely — assuming `CONFIG0.LOCK` (bit 1) is not set.

---

## 6. Patch Readiness & Recommended Next Steps

All data gaps that are observable without live flash readback/SWD are now **CLOSED**. We recommend a **strict two-track order**:

1. **Track A (Safest First Milestone — Minimal OEM `1.4.0 B3` Patch)**:
   - First fix `tools/poe_uart_iap.py` to match the verified **60-byte chunk protocol** (dry-run tested!).
   - Patch OEM `1.4.0 B3` by hooking `0x1490` for unused opcodes **`0x60..0x6F`** into the **`5,272 B` free `0xFF` APROM** at `0x8A68..0x9EFF` (adds read-only APROM/DataFlash/CONFIG0/SRAM readback + live CRC check + raw BCM59121 I2C peek/poke while keeping 100% of stock Broadcom/H3C code untouched!).
   - *Bonus*: reading `0x100000` (LDROM) and `0x300000` (`CONFIG0`) via opcode `0x60` closes the **last two unknowns** without soldering SWD!
2. **Track B (Full Clean-Room `poe-firmware-m0516` Rebuild)**:
   - Fix all 12 gaps in `poe-firmware-m0516/` (`UART1`, `HXT 12 MHz`, `P2.0`/`P2.1`/`P2.6`/`P2.7`, `71 B` `0x26`, `139 B` `0x69`, exact `0x20`/`0x30` offsets, `0x1F000`/`0x1FC00` DataFlash persistence, `BCM59121 B0` RAM loader from `0x4B68` + `CRC-16/BUYPASS`, and `0x60..0x6F` 2-way opcodes).
