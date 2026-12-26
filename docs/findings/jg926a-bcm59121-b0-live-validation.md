# Broadcom BCM59121 B0 — Live Silicon Validation Report (`192.168.1.20`)

**Date**: 2026-12-26  
**Target**: Live HPE OfficeConnect 1920-24G-PoE+ 370W (**JG926A**) core switch (`192.168.1.20`, `consumption = 0 W`, `cpu_thermal = +35.0 °C`, `fan1 = 5000 RPM`)  
**Firmware State**: **COMPLETELY UNTOUCHED** — Track A patched OEM `1.4.0 B3` (`CRC-16/BUYPASS = 0xa144`, `v20.3`). Zero flash, DataFlash, or PoE config writes performed.  
**Post-Validation Recovery**: `/usr/libexec/poe-verify.sh` → **`ok=24/24 missing=none`**, `realtek-poe` running (`PID 3683`), RAM-staged `/tmp/poe_tool` and `/tmp/live_val_*.bin` removed cleanly.

---

## 1. 8-Point Live-vs-Theory Validation Matrix

| # | Check | Result | Live Silicon Evidence |
|---:|---|---|---|
| **1** | Firmware Untouched & Live APROM `BCM59121` Blob Identity | **PASS** | `0x61`: `calc=0xa144 stored=0xa144 match=1 tag=P2.3`. `0x55`: `SYS_PDID=0x30005a00`. Live APROM `0x4B68..0x4BA7` (`64 B`, SHA-256 `bd964275...`) == `jg926a_bcm59121_b0_ram_16k.bin[0:64]` byte-for-byte. Live metadata `0x9F00..0x9F3F` (`64 B`, SHA-256 `836f2077...`) == OEM `1.4.0 B3` byte-for-byte (`"59121 B0 DUAL 1.4.0 B3 400K YES M0516LDE"`). |
| **2** | Live GPIO `P2` Straps & Alerts (`0x63`) | **PASS** | `P2 = 0xE3`: `P2.0=1` (Global-Disable inactive), `P2.1=1` (Fault-Alert clear), `P2.5=1` (PSE Reset released), `P2.6=1` (feature strap), `P2.7=1` (UART1 master mode). |
| **3** | All 3 Live Chips (`0x20`, `0x22`, `0x24`) & Active Polling | **PASS** | `0x20000CF0`: Chip 0=`0x20`, Chip 1=`0x22`, Chip 2=`0x24`, all `present=True`, `chunk=0`, `delay=0`, `reset_cause (0xCE4[0..2]) = 0x00`, `active_bank (0x93) = [0,0,0,0]`. `0x20000088` actively cycled (`[3,1,1,3]`) across `s1..s4`. |
| **4** | Exact `0x26` 5-Byte Port Config (`0x20000180`) | **PASS** | All **24/24** ports match `59 9b 4d <p%8> <p%8>` (`enable=1`, `detect=3`, `class_en=1`, `pair_mode=3`, `poe_mode=2`, `limit_type=1`, `priority=2`, `limit_02w=77` = `15.4 W`, unpaired `b3=b4=p%8`). |
| **5** | Exact `0x69` 4-Byte Status (`0x200004A0`) & Carrier Check | **PASS** | All **24/24** ports `s[3] & 7 == 1` (`Searching`) across all 4 captures (`37 s`). **`P01` (`C0.1` / `lan23`, `carrier=0`)** held `01 30 30 01` continuously across all 4 captures while all other 23 ports held `01 10 30 01`. |
| **6** | 12-Byte LE Telemetry (`0x20000680`) & `0x30` Temp Proof | **PASS** | All 24/24 ports `V=0, I=0, P=0` while `Searching` (`0x7786` zeroing rule). Live `P00` `port_temp_raw` = `0x06e7` (`1767`) → `120 - ((0x04AD - 1767)*3)/20 = 205` == live `0x30` reply **`0x00cd` (`205`)** byte-for-byte! *(And confirms `poe_tool.c`'s `(int8_t)` bug prints `205` as `-51 °C`.)* |
| **7** | Live `0x8573` Rolling Counter (`tm[11]`) Cadence | **PASS** | Over `37 s` (`deltas = [13, 12, 12] s`), all 24 ports advanced continuously at **`1.27–1.59 counts/s`** (`~0.73 s/cycle` — matching `500 ms` `0x6C02` detect window + FSM overhead!). |
| **8** | Live `I2C0` Staging Buffer (`0x200000CC`) & Zero Faults | **PASS** | Active `0x26`/`0x69` traffic seen in all 4 captures; **`s3` literally caught `P01`'s `01 30 30 01` live on the I²C bus** (`0xCC..0xD3 = [26 00 00 00 01 01 30 30]`). `latched_events[0..23]` all `0`, `shed_masks[0..23]` all `0`. |

---

## 2. Live 3-Chip Measurements (`32` Samples per Chip, `37 s` Window)

| Chip | I²C Addr | Switch Ports | `port_temp_raw` (`min–max`, `avg`) | `0x8573` Rate (`avg`, `min–max`) | Status (`s1..s4`) |
|---:|---|---|---:|---:|---|
| **0** | `0x20` | `lan24..lan17` | `1765–1776` (`1768.2`) | `1.36/s` (`1.27–1.59`) | 7× `01 10 30 01`; `P01` (`lan23`) `01 30 30 01` |
| **1** | `0x22` | `lan16..lan9` | `1737–1740` (`1738.0`) | `1.43/s` (`1.30–1.57`) | 8× `01 10 30 01` |
| **2** | `0x24` | `lan8..lan1` | `1697–1701` (`1699.3`) | `1.53/s` (`1.27–1.59`) | 8× `01 10 30 01` |

- **Thermal gradient confirmed**: `Chip 0 (1768.2)` > `Chip 1 (1738.0)` > `Chip 2 (1699.3)` — rock-steady `69`-count spread across the daughterboard at `+35.0 °C` chassis sensor (`fan1 = 5000 RPM`).
- **Carrier correlation (`P01` / `lan23`)**: Active Ethernet links (`carrier=1`) were `lan1, lan2, lan3, lan7, lan10, lan12 (100M), lan14, lan16, lan18, lan24 (1000M)`. `lan23` had `carrier=0` (`lowerlayerdown`), yet `BCM59121` Chip 0 port 1 consistently reported `s[1] = 0x30` (detection code `3`) on every capture — harmless (`Searching`, `0 W`, `0` fault events).

---

## 3. Captured Read-Only Validation Artifacts (`.15:/home/zero/rea-projects/jg926a/analysis/live_validation/`)

| File | Size | SHA-256 |
|---|---:|---|
| `live_val_bcm_vec.bin` (`0x00004B68`) | `64 B` | `bd964275a88eb08df08cd07a140e3567714678ede9b165ee39a4cbea62cf8b80` |
| `live_val_meta.bin` (`0x00009F00`) | `64 B` | `836f2077145f948d1dfb575c136a1dd64e10aa22b9ca2fd9a4b689c7d5efe61f` |
| `live_val_sram_1.bin` (`t=1798299034`) | `4,096 B` | `1b6ab49a3c8ba5f16e26732f20eb4c99e3a291d9a73a9f9142e5a9390b04653e` |
| `live_val_sram_2.bin` (`t=1798299047`) | `4,096 B` | `e107f20bfc67ff01e23b7f9e882e8a92ac1ff712b09d6751a15506638b65c35f` |
| `live_val_sram_3.bin` (`t=1798299059`) | `4,096 B` | `463e64bf00c997e091a6acae51b625a6e4f28072c2ece861b2617f6ff62ba178` |
| `live_val_sram_4.bin` (`t=1798299071`) | `4,096 B` | `be85ab81bf1d63bc830920dc931e623ef8a4763e5bb33e6a87daa18180acdd50` |

### Probe Frame Transcript
```text
0x20: 20 01 02 18 00 e1 21 14 01 01 03 56  -> fw=v20.3, dev_id=0xe121, ports=24
0x55: 55 02 00 30 00 5a 00 03 ff ff ff e1  -> pdid=0x30005a00
0x23: 23 05 00 00 0d 02 00 02 ff ff ff 36  -> sys_pwr_limit_mode=2 (333.0 W)
0x30: 30 06 00 00 00 00 00 00 cd 00 00 03  -> port0: V=0, I=0, T_raw_calc=0x00cd (205), P=0
0x61: 61 03 00 a1 44 a1 44 01 50 32 03 b4  -> calc=0xa144 stored=0xa144 match=1 tag=P2.3
0x63: 63 04 00 03 18 01 02 00 02 e3 41 ab  -> chips=3 ports=24 dirty=1 mode=0x02 bank=0 limit=2 p2=0xe3 marker=A
```

---

## 4. What Still Requires a Real PoE PD (Not Observable at `0 W`)
All idle/boot/config/telemetry/counter/temperature behaviors are **100% live-validated**. The only code paths that require plugging in a real IEEE 802.3af/at PoE PD (when available) to observe live are:
1. Active `Delivering` state (`s[3] = 2`), real `V_port` (`~53 V`, `0xA920 >> 16`), `I_port` (mA), and `P_port` (`0.1 W`).
2. `0x7340` 1-event / 2-event classification current readings (`0x71B0` class thresholds) & `0x8518 = 1` 16× boxcar averaging switchover.
3. Dynamic `ILIM` scaling (`0x57E8`), high-V/high-T current drift correction, and fault/MPS disconnect cooldowns (`0x572D → 0x5639`).
