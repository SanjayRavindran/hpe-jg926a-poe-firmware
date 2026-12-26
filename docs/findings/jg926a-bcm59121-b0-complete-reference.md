# Broadcom BCM59121 B0 — Complete Hardware, Firmware & Live-Silicon Reference (JG926A)

**Target Hardware**: **3× Broadcom `BCM59121B0KMLG`** (`device_id = 0xE121` / `57633`, QFN-56 8×8×0.9 mm) on the HPE OfficeConnect 1920-24G-PoE+ 370W (**JG926A**) PoE+ daughterboard  
**Host MCU**: Nuvoton `M0516LDE` (`SYS_PDID = 0x30005A00`), Track A patched OEM `1.4.0 B3` (`v20.3`, `CRC-16/BUYPASS = 0xa144`)  
**Sources Combined**:
1. Broadcom `5912X-PB100` Product Brief (`BCM5912X Octal Power Sourcing Equipment Controller.pdf`/BCM5912X%20Octal%20Power%20Sourcing%20Equipment%20Controller.pdf))
2. Full static reverse engineering of all `112/112` functions in `poe_bcm59121_b0.elf` (`16 KiB` RAM image, `0x4000..0x7FFF`, `CRC-16/BUYPASS = 0x402C` @ `0x3FFE..0x3FFF`) on `.15`
3. Read-only live silicon probe of all 3 running chips (`0x20`, `0x22`, `0x24`) on production core switch `192.168.1.20` (`consumption = 0 W`, two 4 KiB M0516 SRAM snapshots 1 s apart)

> **Production Safety**: `192.168.1.20` was probed strictly **read-only** via RAM-staged `/tmp/poe_tool` (deleted immediately after). `realtek-poe` restarted cleanly (`ok=24/24 missing=none`, `PID 3360`). No flash, DataFlash, or MCU config bytes were modified.

---

## 1. Datasheet Summary (`5912X-PB100`, Oct 5, 2018)

| Attribute | BCM59121B0KMLG (Installed on JG926A) | BCM59122B0KMLG (Reference Variant) |
|---|---|---|
| Package | 56-pin QFN56, 8×8×0.9 mm (0.5 mm pitch, exposed pad) | Same |
| Ambient Temp | **−40 °C to +85 °C** | −40 °C to +55 °C |
| Channels | 8 octal ports w/ integrated 0.2 Ω Pass-FETs & lossless current sense | Same |
| Standards | IEEE 802.3af / 802.3at / 802.3bt **Type 3 (60 W 4-pair)** + legacy PD | Adds **Type 4 (90 W 4-pair)** |
| Host Interface | BSC (I²C-compatible, up to 2.4 Mb/s; JG926A runs 400 kHz) | Same |
| Supplies | 48 V nominal PoE rail + 3.3 V external logic | Same |
| Firmware | Internal MCU + ROM bootloader + RAM firmware download over BSC | Same |
| Telemetry | Internal 10-bit ADC (12-bit calibrated current), real-time V / I / T | Same |
| JG926A Board Limit | Wired 2-pair **IEEE 802.3af/at PoE+ (`30 W`/port, `370 W` total, 24 ports)** | N/A |

---

## 2. Internal CPU, Memory Map & Vector Table (`poe_bcm59121_b0.elf`)

- **Core**: Embedded ARM Cortex-M0 (ARMv6-M Thumb) running at **`8 MHz`** (`DAT_00008010 = 8000000` in `0x4144`/`0x414C`).
- **RAM Firmware Packaging**: `15,872 B` (`0x3E00`) embedded at OEM M0516 APROM `0x4B68..0x8967`, zero-padded to `16,384 B` (`0x4000`), stamped `0x40 0x2C` (`CRC-16/BUYPASS` BE) at `0x3FFE..0x3FFF`.
- **Self-Contained Code**: **Zero** calls into internal ROM (`< 0x4000`). Only factory trim **data** is read from OTP/ROM `0x0000C000..0x0000C1FF`.

### Memory Map
| Region | Address Range | Size | Notes |
|---|---|---:|---|
| Boot ROM | `0x00000000..0x00003FFF` | 16 KiB | BSC `0x70 0x80` / `0x70 0x40` RAM loader (broadcast `0x7F`) |
| Downloaded RAM Code | `0x00004000..0x00007FFF` | 16 KiB | `112` functions (`109` Ghidra-clean + `3` jump-table/helper stubs `0x7b42`, `0x7d62`, `0x7d6a`) |
| Runtime SRAM | `0x00008000..0x000089E7` | ~2.5 KiB | Globals, BSC RX (`0x825F`) / TX (`0x82F7`), port tables (`0x81E0`, `0x8440`, `0x8568`) |
| Initial SP | `0x000089E8` | — | Vector `[0]` |
| Factory Trim OTP | `0x0000C000..0x0000C1FF` | 512 B | Per-chip & per-port ADC V/I/T gain, offset, and tempco constants |
| Peripheral MMIO | `0x40000000..0x4000F01F` | — | 9 decoded hardware blocks (Section 3) |
| NVIC / SCB | `0xE000E100..0xE000E400` | — | ARM Cortex-M0 standard |

### Interrupt Vector Table
| Vector | Offset | Handler | Purpose |
|---:|---|---|---|
| 0 | `0x00` | `0x000089E8` | Initial Stack Pointer |
| 1 | `0x04` | `0x0000415D` | `Reset_Handler` (calls `0x414C`, `0x7B60::caseD_e0`, `0x4178` main loop) |
| 2 | `0x08` | `0x00004ED9` | `NMI_Handler` (shares `IRQ1`) |
| 3 | `0x0C` | `0x00004165` | `HardFault_Handler` |
| 11, 14 | `0x2C, 0x38` | `0x4167, 0x4169` | `SVC`, `PendSV` |
| 15 | `0x3C` | `0x00004E71` | `SysTick_Handler` → `0x7936` (per-port countdown timers `0x8108`/`0x8110`) |
| IRQ0 (16) | `0x40` | `0x000047C3` | **BSC (I²C) Slave Controller** (`0x40008000`) |
| IRQ1 (17) | `0x44` | `0x00004ED9` | **Power-Bank / Global Limit IRQ** (`0x40006000`) |
| IRQ2 (18) | `0x48` | `0x00004A07` | **10-bit ADC / Calibration / Thermal Loop** (`0x4000C000`) |
| IRQ3..10 (19..26) | `0x4C..0x68` | `0x4F41..0x53B7` | **8× Per-Port Fault/Event IRQs** (`0x40007000 + 4*p`, ports `0..7`) |
| IRQ11 (27) | `0x6C` | `0x00004F39` | **Watchdog / Timer Clear** (`0x4000B00C = 1`) |
| IRQ12..14 (28..30) | `0x70..0x78` | `0x0000416F` | Stub/default handlers |

### Embedded Lookup Tables
- **`0x7DB8` (uint8[8], `0.1 W`)**: `{162, 42, 74, 162, 162, 162, 162, 162}` (matches M0516 `0x8970`).
- **`0x7DC0` (LE uint16[4], `0.1 W`)**: `{225, 265, 312, 370}` (`0x00e1, 0x0109, 0x0138, 0x0172`, matches M0516 `0x8978`).
- **`0x7D90`**: bit masks `0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80` (plus 16-bit LE/BE shifted masks at `0x7D98..0x7DB7`).

---

## 3. Complete Internal MMIO Register Map (All 9 Blocks)

| Block Base | Key Registers | Role (Proven from Decompilation) |
|---|---|---|
| `0x40000000` | `+0x00+4*p` (cmd `1`/`2`, result `>>4`), `+0x20` (mux ctrl), `+0x24` (raw sample) | **Detection / Classification Engine** (`0x6726`, `0x6B54`, `0x6B98`, `0x6C02`) |
| `0x40001000` | `+0x00+4*ch` (`(val<<2)`) | **Channel Timing / DAC Control** (`0x7340`) |
| `0x40002000` | `+0x00+4*p` (init `0x40`; bit0=FET en, bit2=4-pair, bit6=init, bit8=ramp-done) | **Per-Port Pass-FET Control & Status** (`0x5E5A`, `0x7140`, `0x79F0`, `0x7A9A`, `0x4A06`) |
| `0x40003000` | `+0x00+4*p` (init `0xF080`; `[15:8]`=ILIM/ICUT DAC, bit2=mode, `[5:4]`=range, bit7=4-pair), `+0x20`=`0` | **Per-Port Current-Limit / ICUT Engine** (`0x57A2`, `0x57D2`, `0x57E8`, `0x5E42`, `0x6F80`, `0x7140`) |
| `0x40004000` | `+0x00+4*p` (init `0`; bit3=`disconnect/mode`) | **Per-Port Disconnect / Mode Control** (`0x57BA`, `0x7140`) |
| `0x40006000` | `+0x00` (ctrl/ack), `+0x04` (ports 0..3 shed masks), `+0x08` (ports 4..7 shed masks), `+0x0C` (`&7` = active power bank) | **Power-Bank & Shedding Matrix** (`0x434E`, `0x4E78`, `0x4E9C`, `0x4ED8`) |
| `0x40007000` | `+0x00+4*p` (W1C fault bits `0x01..0x80`), `+0x20` (`0xFF` IRQ en), `+0x24` (`1` global en) | **Per-Port Fault Interrupt Controller (`IRQ3..10`)** (`0x4178`, `0x4F40`, `0x7140`) |
| `0x40008000` | `+0x00` `I2C_ADDR`, `+0x04` `I2C_DATA`, `+0x08` `I2C_CON` (`0xC5`), `+0x0C` `I2C_STATUS`, `+0x10` `CLK` (`2`), `+0x14` `TOC` (`0`), `+0x20` `CTRL` (`8`), `+0x28` `FIFO` (`0x10`), `+0x200` `BOOT_DIS` (`0`) | **BSC (I²C) Slave Controller** (`0x4770`, `0x47C0`, `0x47C2`) |
| `0x4000A000` | `+0x00` (index), `+0x04` (busy bit0), `+0x08` (cmd `2`), `+0x0C` (data), `+0x10` (wr), `+0x14` (packed trim/comp) | **OTP/Trim Loader & Port Trim Output** (`0x488C`, `0x4A06`) |
| `0x4000B000` | `+0x00` (`0x100`), `+0x08` (`3` = trigger HW reset on `0xB3`), `+0x0C` (`1` = clear IRQ11) | **Reset / Watchdog Controller** (`0x43EA`, `0x4F38`) |
| `0x4000C000` | `+0x00+4*p` (comp port temp), `+0x20` (comp chip temp), `+0x24+4*p` (comp port V), `+0x44` (comp 48 V), `+0x48+4*p` (comp port I), `+0x68+4*p` (raw port temp), `+0x88` (raw chip temp), `+0x8C+4*p` (raw port V), `+0xAC` (raw 48 V), `+0xB0+4*p` (raw port I), `+0xFC` (3-bit/port status), `+0x100` (temp comp), `+0x104` (trim), `+0x10C` (packed signed offset) | **10-bit ADC & Thermal/Current Calibration Engine** (`0x48E4`, `0x4A06`) |
| `0x4000F000` | `+0x0C` (straps/global-disable), `+0x10` (`((val & 0x1fff)>>8)+0x20` = 7-bit I²C addr!), `+0x14` (`0x45800000`), `+0x1C` (boot/reset flags, W1C `0x1F`) | **System Control, Strap Address & Reset Flags** (`0x4770`, `0x48E4`, `0x4E38`, `0x4E78`) |

---

## 4. BSC (I²C) Protocol & Exact Wire Formats

### Runtime BSC Slave State Machine (`IRQ0_Handler @ 0x47C2`)
- 7-bit slave address programmed dynamically from strap register: `addr7 = ((REG(0x4000F010) & 0x1FFF) >> 8) + 0x20` (`0x20, 0x22, 0x24` on JG926A).
- **RX buffer**: `0x0000825F`, max `0x98` (`152 B`). **TX buffer**: `0x000082F7`, max `0x98` (`152 B`).
- Runtime transactions used by M0516LDE:
  1. **Bootloader load** (broadcast `0x7F`): `256 × (0x70 0x80 <hi> <lo> <64 B>)`, then `0x70 0x40` + `1600 ms`.
  2. **Config push (`0x26`, `71 B` total)**: written to `0x825F..0x82A5`.
  3. **Telemetry trigger (`0x8B 0x01`, `2 B`)**: arms `DAT_00008020 = 1` on `SLA+R` (`0xA8`), causing main loop to execute `0x43EA()` (applies config, snapshots `0x82F7..0x8381`, clears latched events `0x8238`).
  4. **Telemetry read (`0x69`, `139 B` total)**: streams `0x82F7..0x8381`.

### Exact `0x26` Config Push (`71 B`, `0x825F..0x82A5`)
| Offset | Size | Field | Details (Verified from `0x43EA` & `0x7B42`) |
|---|---:|---|---|
| `0x00` | 1 | `cmd` | `0x26` |
| `0x01..0x10` | 16 | `shed_masks[8]` | 8× BE `uint16_t` power-bank shedding masks → `0x85C8..0x85D6` |
| `0x11` | 1 | `global_limit_mode` | `DAT_000080D8` (indexes `0x7DC0` `{225,265,312,370}`; live=`2`) |
| `0x12..0x39` | 40 | `port_cfg[8]` | **8 × 5 B** → `0x8440..0x8467` (exact bitfields below) |
| `0x3A..0x41` | 8 | `action_flags[8]` | Per-port edge flags (`bit1`=reset `0x79F0`, `bit2`=clear cnt `0x7A82`, `bit3`=4-pair `0x5E5A`, `bit4/5`=`0x79AC`) |
| `0x42` | 1 | `reset_magic` | `0xB3` (`-0x4D`) writes `0x4000B000=0x100; 0x4000B008=3` (HW reset) |
| `0x43` | 1 | `uvlo_off` | ORed into low byte of `DAT_000080E0` (`0x200 | uvlo_off`; default `0x2AA`) |
| `0x44` | 1 | `ovlo_off` | Added to `0x374` → `DAT_000080E2` (default `0x375`) |
| `0x45` | 1 | `auto_disc` / margin | `DAT_000080D9` (added to class/mode power limit in `0x7C58`) |
| `0x46` | 1 | `global_flags` | `DAT_00008256` (bit3=bank mode, bit4=enable mask, bit5=alt check, bit6=bt opt) |

**Exact 5-Byte `port_cfg` (`0x8440 + 5*p`, live value `59 9b 4d <p> <p>`)**:
- `b[0]` (`0x59`): `[1:0]=enable` (`1`), `[2]=field1` (`0`), `[5:3]=detect` (`3` = 4-pt+legacy), `[6]=class_en` (`1`), `[7]=field_a` (`0`)
- `b[1]` (`0x9b`): `[1:0]=pair_mode` (`3`), `[3:2]=poe_mode` (`2` = PoE+), `[5:4]=limit_type` (`1` = class-based), `[7:6]=priority` (`2` = High)
- `b[2]` (`0x4d`): **`limit_02w`** — budget in **`0.2 W` units** (`77 = 0x4D` → `15.4 W`; `0x7C58` returns `b[2] << 1` in `0.1 W`)
- `b[3]` (`0x00..0x07`): `[2:0]=pair_a_partner`, `[7]=4pair_en`
- `b[4]` (`0x00..0x07`): `[2:0]=pair_b_partner`, `[4:3]=bt_field_e`, `[6:5]=bt_field_f`, `[7]=bt_field_10`

### Exact `0x69` Telemetry Reply (`139 B`, `0x82F7..0x8381`)
| Offset | Size | Field | Details (Verified from `0x43EA`, `0x7786` & Live Silicon) |
|---|---:|---|---|
| `0x00` | 1 | `hdr` | `0x69` |
| `0x01..0x20` | 32 | `port_status[8]` | **8 × 4 B** from `0x81E0` (exact bitfields below) |
| **`0x21`** | 1 | **`reset_cause`** | **`DAT_000080E9` = `0x4000F01C` captured at boot & cleared by `0x1F` (NOT `power_bank`!)** |
| `0x22..0x81` | 96 | `port_telem[8]` | **8 × 12 B** from `0x8568` (**LITTLE-ENDIAN `uint16_t`!**) |
| **`0x82`** | 1 | **`power_bank`** | **`FUN_00004E78()` = `0x4000600C & 7` (+8 if `0x4000F00C & 1` in bank mode; NOT `chip_status`!)** |
| `0x83..0x8A` | 8 | `port_events[8]` | Latched per-port event flags (`0x8238`, cleared on read) |

**Exact 4-Byte `port_status` (`0x81E0 + 4*p`, live `01 10 30 01`, P01 `01 30 30 01`)**:
- `s[0]`: `[2:0]`=fault sub-code, `[5:3]`=detected IEEE class (`0..7`), `[7:6]`=classification event flags (`0x40` 1-event, `0xC0` 2-event)
- `s[1]`: `bit2`=4-pair FET active, `bit3`=power-good/delivering, `[6:4]`=last detection result (`1`=Open/No PD, `3`=Low-R/Non-std, `6`=Fault, `7`=UVLO/OVLO), `bit7`=4-pair high-current scaling
- `s[2]`: `[1:0]`=4-pair partnership (`0`=unpaired, `1`=neg, `3`=paired), `[3:2]`=pair role, `[5:4]`=flags, `[7:6]`=partner B flag
- `s[3]`: **`[2:0]`=`PSE_STATUS_*`** (`0`=Disabled, `1`=Searching, `2`=Delivering, `3`=Fault, `4`=Test, `5`=OtherFault, `6`=Requesting/Disc), `bit3`=partner flag

**Exact 12-Byte `port_telem` (`0x8568 + 12*p`, LITTLE-ENDIAN)**:
- `+0..+1` (`0x8568`): `voltage_raw` (LE `u16`, 10-bit calibrated `0x4000C08C`, **~`66.06 mV/LSB`** via `0xA920 >> 16`)
- `+2..+3` (`0x856A`): `current_ma` (LE `u16`, 12-bit calibrated `0x4000C0B0`; `0x1C21 >> 16` = 2-pair 450 mA scale, `0x3843 >> 16` = 4-pair 900 mA scale)
- `+4..+5` (`0x856C`): `port_temp_raw` (LE `u16`, calibrated `0x4000C068 + 4*p`, **reference `0x06A5` = 1701**, hot knee `0x0744` = 1860)
- `+6..+7` (`0x856E`): `power_dw` (LE `u16`, `((V_scaled * I_mA) & 0x3FFFFFF) >> 10`, ~`0.1 W/LSB`)
- `+8` (`0x8570`): packed 4-bit retry/event nibbles (`0x55E2` / `0x5602`)
- `+9` (`0x8571`): retry counter (`0x5622`)
- `+10` (`0x8572`): classification/fault retry counter (`0x578C`)
- `+11` (`0x8573`): live **per-port polling-cycle counter** (`uint8_t++` in `0x6154`, confirmed ticking `+0x0E..+0x12`/s across `t1→t2`)

---

## 5. ADC, Rail Voltage & Temperature Scaling Math

- **48 V Rail / Port Voltage**: `V_dV ≈ (raw * 0xA920) >> 16` (`0.66064 dV/LSB` = **`66.06 mV/LSB`**):
  - Default `UVLO = 0x2AA` (`682`) ≈ **`45.1 V`** (`0x4178`)
  - Default `OVLO = 0x375` (`885`) ≈ **`58.5 V`** (`0x4178`)
  - Boot default `0x308` (`776`) ≈ **`51.3 V`** (`0x4E38`)
- **Power Calculation (`0x7786`)**: `P_dW = ((V_dV * I_mA) & 0x3FFFFFF) >> 10` (`1/1024 ≈ 0.0977 W/LSB`).
- **Die vs Port Temperature Mismatch (H3C `M0516` Bug Explained!)**:
  - Inside `BCM59121 B0` (`0x4A06`):
    - **Chip die temp** (`0x4000C020` = `0x4000C088 + 0xC124`) is centered at **`0x045C` (1116)** with knee `0x04FA` (1274) — **NOT exported in `0x69`**.
    - **Per-port sensor** (`0x8472` → `0x856C` @ `+4..+5`) is centered at **`0x06A5` (1701)** with hot knee `0x0744` (1860).
  - H3C's `M0516` opcode `0x30` (`0x329C`) applies the legacy `BCM59111` formula `120 - ((0x04AD - raw) * 3) / 20` directly to `0x856C` (`1765` live) → outputs **`0x00CD = 205 °C`**! (And `poe_tool.c` also sign-extends `rx[8]` as `int8_t`, displaying `205` as `-51 °C`.)

---

## 6. Live Silicon Probe Results (`192.168.1.20`, 2026-12-26)

Captured via `/tmp/poe_tool` (`probe --patch` + two `4,096 B` `0x60` SRAM snapshots 1 s apart):
- `live_m0516_sram_t1.bin`: `4,096 B`, SHA-256 `d76bbb86d926c7993d017500b85c30edd9f486bc13f2205dda80980ac4c35295`
- `live_m0516_sram_t2.bin`: `4,096 B`, SHA-256 `a756bb71f04eba8099a20eb63e131bbf8e041d1af0b42c380a62afc701f56cc3`

### Live Probe Frames
```text
0x20: 20 01 02 18 00 e1 21 14 01 01 03 56  -> fw=v20.3, dev_id=0xe121, ports=24
0x55: 55 02 00 30 00 5a 00 03 ff ff ff e1  -> SYS_PDID=0x30005a00, chips=3
0x23: 23 05 00 00 0d 02 00 02 ff ff ff 36  -> budget=3330 dW (333.0 W), limit_mode=2
0x30: 30 06 00 00 00 00 00 00 cd 00 00 03  -> port0: V=0, I=0, T_raw_calc=0x00cd (205), P=0
0x61: 61 03 00 a1 44 a1 44 01 50 32 03 b4  -> CRC=0xa144 match=1 tag=P2.3
0x63: 63 04 00 03 18 01 02 00 02 e3 41 ab  -> chips=3 ports=24 dirty=1 mode=0x02 bank=0 limit=2 p2=0xe3 marker=A
```

### All 3 Live `BCM59121 B0` Chips (`0x20000CF0`, `0x20000CE4`, `0x200004A0`, `0x20000680`)
| Chip | I²C Addr | Base Port | `reset_cause` (`0x21`) | `power_bank` (`0x82`) | Live `port_temp_raw` (`+4..+5` LE) | Live `cnt` (`+11`, `t1 → t2`) | Port Status (`0x4A0`) |
|---:|---|---:|---|---|---|---:|---|
| **0** | `0x20` | `0` (`lan24..17`) | `0x00` (clean) | `0` | `0x06E4..0x06ED` (**1764–1773**) | `0x0C..0xB0` (`+0x0E..+0x12`/s) | `01 10 30 01` ×7; **`P01` (`lan23`) = `01 30 30 01`** |
| **1** | `0x22` | `8` (`lan16..9`) | `0x00` (clean) | `0` | `0x06C7..0x06C9` (**1735–1737**) | `0x5B..0xCD` (`+0x0E..+0x12`/s) | `01 10 30 01` ×8 |
| **2** | `0x24` | `16` (`lan8..1`) | `0x00` (clean) | `0` | `0x06A1..0x06A2` (**1697–1698**) | `0x5F..0xDD` (live advancing) | `01 10 30 01` ×8 |

- **Thermal gradient**: `Chip 0` (`1765`) > `Chip 1` (`1736`) > `Chip 2` (`1698`) — smooth 67-count gradient across the daughterboard, ±1–4 counts within each chip.
- **All 24 port configs (`0x20000180`)**: `59 9b 4d <p> <p>` (`enable=1`, `detect=3`, `class_en=1`, `pair_mode=3`, `poe_mode=2`, `limit_type=1`, `priority=2`, `limit_02w=77` = `15.4 W`, unpaired `pair_a=pair_b=p`).
- **Port 1 (`C0.1` / `lan23`) anomaly**: `s[1] = 0x30` (detection result code `3`) vs `0x10` (Open/No PD, code `1`) on all other 23 ports — harmless (`status = Searching`, `0 W`).
- **Global SRAM (`0x20000360`)**: magic `0x96` ver `6`, `budget_dw[0] = 3700` (`370.0 W`), `guard_dw[0] = 370` (`37.0 W`), `shed_masks[24]` all `0`, `latched_events[24]` all `0`, `led_status[24]` all `0`.

---

## 7. Exact Track B Discrepancies (`poe-firmware-m0516/src/bcm59121.c`) — Follow-Up Action List

Do **not** flash Track B until these 6 verified mismatches against real `BCM59121 B0` silicon are fixed in `bcm59121.c` (and `poe_tool.c`):

| # | Area | Current Track B / Tool | Proven Real `BCM59121 B0` Silicon |
|---:|---|---|---|
| **1** | `0x69` bytes `0x21` / `0x82` | `power_bank = pkt[0x21]`, `chip_status = pkt[0x82]` | **Swapped**: `pkt[0x21] = reset_cause (0x4000F01C)`, `pkt[0x82] = power_bank (0x4000600C & 7)` |
| **2** | `0x69` 4-byte `port_status` | `status = s[0] & 7`, `fault = s[1]`, `flags = s[2]` | **`status = s[3] & 7`**, `class = (s[0]>>3)&7`, `det_res = (s[1]>>4)&7`, `pair = s[2]&3` |
| **3** | `0x69` 12-byte `port_telem` | Parsed as **BE `uint16_t`** | Actually **LE `uint16_t`** (`voltage`, `current`, `port_temp_raw`, `power_dw`) |
| **4** | `0x26` 5-byte `port_cfg` | `b[0]=en`, `b[1]=prio\|ltype\|poe+\|pair`, `b[2]=limit_w`, `b[4]=0` | **`b[0]=en\|det\|class_en`**, **`b[1]=prio\|ltype\|mode\|pair`**, **`b[2]=limit_02w`**, **`b[3..4]=4-pair partners + bt`** |
| **5** | `0x30` temperature scale | Uses `0x04AD` against `0x856C` (`→ 205 °C`!) | `0x856C` is **port sensor (`0x06A5` ref)**, whereas `0x045C..0x04FA` is the unexported chip temp (`0x4000C020`) |
| **6** | `tools/poe_tool.c` `0x30` print | Casts `rx[8]` as `(int8_t)` (`205 → -51 °C`) | Should print `int16_t` BE `(rx[7]<<8)\|rx[8]` (or note raw `0x04AD` offset) |

---

## Companion Round-2 Deep-Dive (112/112 Functions)
See `jg926a-bcm59121-b0-lifecycle-and-quirks.md`/analysis/jg926a-bcm59121-b0-lifecycle-and-quirks.md) for the complete boot-to-shutdown lifecycle diagram, exact 28 B port control block & 21-state FSM, `IRQ3..10` fault bitmask map, `0x7340` multi-event classification sequencer, `0x6726`/`0x71EA` fixed-point Taylor capacitive solver, all 6 shutdown/recovery paths, 14 proven quirks/errata workarounds, and the full 112/112 function directory.
