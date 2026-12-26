# Broadcom BCM59121 B0 — Complete Boot-to-Shutdown Lifecycle, FSM & Quirks Reference (112/112 Functions)

**Target**: `BCM59121B0KMLG` RAM firmware (`poe_bcm59121_b0.elf`, `16 KiB` @ `0x00004000..0x00007FFF`, `CRC-16/BUYPASS = 0x402C` @ `0x3FFE..0x3FFF`)  
**Companion Reference**: `jg926a-bcm59121-b0-complete-reference.md`/analysis/jg926a-bcm59121-b0-complete-reference.md) (datasheet, MMIO map, BSC `0x26`/`0x69` wire spec, live 3-chip probe data)  
**Scope**: Exhaustive **100%-coverage (`112 / 112` functions)** offline reverse engineering of the chip's entire lifecycle from power-on boot through steady-state detection, classification, power delivery, fault protection, shedding, and hardware shutdown/reset. `192.168.1.20` was **not** touched.

---

## 1. End-to-End Lifecycle Diagram

```mermaid
stateDiagram-v2
    [*] --> BootROM: 3.3V / 48V POR or 0xB3 Reset
    BootROM --> RamDownload: BSC 0x7F 0x70 0x80 (256 x 64B)
    RamDownload --> ResetHandler: 0x70 0x40 + 1600ms delay (CRC 0x402C)
    ResetHandler --> Scatterload: 0x414C (8 MHz) -> 0x7D24 (copy/init)
    Scatterload --> MainInit: 0x4178 (zero 0x8100..8258, OTP, BSC, SysTick, ports)
    MainInit --> PortDisabled: All 8 ports -> 0x710F (state 0)

    PortDisabled --> IdleOff: enable >= 1 (0x4304)
    IdleOff --> WaitDetect: 0x6EF7 (state 0/2) -> 0x6C43
    WaitDetect --> Detecting: 0x6C03 -> 0x40000000 = 1 (500ms cap window)
    Detecting --> EvalDetect: 0x6B99 -> 0x6B55 -> 0x6726 (R/C/Taylor)
    EvalDetect --> WaitDetect: Invalid / Open (code 1,2,3,5,6)
    EvalDetect --> Classifying: Valid 25k / Legacy (0x63CF -> 0x7340)
    Classifying --> WaitPowerUp: Class 0..4 pass (0x61CF -> 0x5F05)
    Classifying --> WaitDetect: Class fail / mismatch (0x6277)
    WaitPowerUp --> PoweringOn: 0x5F05 -> FET ON (0x40002000 bit0)
    PoweringOn --> Delivering: 0x5B89 (inrush ok, 0x8518=1 16x avg)
    Delivering --> Delivering: 0x5903 (OVP/ICUT/ILIM/MPS/droop watch)
    Delivering --> FaultCooldown: Fault IRQ (short/OC/OT/MPS) -> 0x572D
    FaultCooldown --> IdleOff: 500ms..2s cooldown (0x5639 -> 0x558B)
    Delivering --> IdleOff: Host disable / Soft reset (0x79F0) / Global disable (0x474C)
    Delivering --> RailLockout: UVLO (<45.1V) / OVLO (>58.5V) -> 0x7A9A
    RailLockout --> IdleOff: Rail recovers in hysteresis band
    Delivering --> FastShed: Bank change (0x40006000 IRQ1 / 0x4EF6)
    Delivering --> BootROM: 0x26[0x42] == 0xB3 (0x4000B000=0x100, B008=3)
```

---

## 2. Exact Boot Timeline (`BootROM` → `Reset_Handler` → `0x4178` Main Loop)

1. **ROM Bootloader (`0x00000000..0x00003FFF`)**:
   - After 3.3 V power-on or `0x4000B008 = 3` HW reset, chip responds on BSC with `(rx[0] & 0x8F) == 0x80` (bootloader flag).
   - Host M0516 broadcasts `256 × (0x70 0x80 <hi> <lo> <64 B>)` to `0x7F`, stamping `0x40 0x2C` (`CRC-16/BUYPASS` BE) at `0x3FFE..0x3FFF`, then issues `0x70 0x40` and waits **`1600 ms`**.
2. **`Reset_Handler` (`0x415D`)**:
   - Calls `0x414C`: sets `DAT_00008010 = 8,000,000` (`8 MHz` core clock).
   - Calls scatterload `0x7D24` iterating 16-byte descriptors at `0x7DC8..0x7DE7`:
     - Descriptor 0 (`0x7DC8`): `copy 0xE4 B` from `0x00007DE8` → `0x00008010` via `0x7D62` (word copy).
     - Descriptor 1 (`0x7DD8`): `copy/init 0x8F4 B` from `0x00007ECC` → `0x000080F4` via `0x7D72` (zero-init / compact init).
   - Enters `0x4178` (never returns).
3. **`0x4178` Initialization Sequence (strict order)**:
   1. `_DAT_40007024 = 1` — enables global per-port fault IRQ routing.
   2. Zeroes `0x00008100..0x00008258` (`8 × 28 B` port CBs + `0x81E0` status + `0x8238` events).
   3. **`0x4E38` (Boot Reset-Cause Capture)**: reads `DAT_000080E9 = REG(0x4000F01C)` (exported in `0x69` byte `0x21`!), then **W1C-clears `0x4000F01C = 0x1F`**. Seeds filtered rail voltage `DAT_000080E4 = 0x308` (`~51.3 V`).
   4. `0x4144`: re-writes `DAT_00008010 = 8,000,000`.
   5. `0x4E9C`: initializes power-bank matrix (`0x40006000..0x40006008`), reads `0x4E78()` bank, enables/disables `IRQ1` (`NVIC_ISER/ICER = 2`).
   6. **`0x48E4` (OTP Trim & ADC Start)**:
      - Calls `0x488C`: polls `0x4000A004 & 1`, triggers `0x4000A008 = 2`, reads **31 words (`0..0x1E`)** via `0x4000A000/0x4000A00C`: index `0` → `0x4000A010`, index `1` → `0x8028`, index `0x1E` → `0x8030`, indices `2..0x1D` → `0x40C0..0x4134` (wait: written into SRAM/RAM patch area `0x40B8 + idx*4`!).
      - Writes `REG(0x4000F014) = 0x45800000` (analog/clock trim lock).
      - Unpacks **8 signed 5-bit trim codes** from `0x8028`/`0x802C` into `0x8034[0..7]` as `signed(trim) * 2 + 0x5C` (`'\\'`).
      - Unpacks 2-bit-per-port selectors from `0x8030` indexing `0x7D80` signed `int16_t[4] = {0, -788, 1313, -562}` into `0x8390[0..7]`.
      - Packs 8 signed 4-bit offsets (clamped `-8..+7`) from `-(OTP[0xC0E0] + OTP[0xC0E4+4*p]) >> 4` into `REG(0x4000C10C)`.
      - Enables **`IRQ2`** (`ADC/Thermal loop`, priority `0`, `NVIC_ISER = 4`).
   7. **`0x4E58` (`SysTick` 100 Hz / `10 ms`)**: calls `0x544E(8,000,000 / 100)` (`LOAD = 79,999`, `SHP = 0xC0000000`, `CTRL = 7`). Spins forever if return != 0.
   8. **`0x4770` (BSC I²C Slave Init)**: clears `0x40008200`, derives 7-bit address `((REG(0x4000F010) & 0x1FFF) >> 8) + 0x20`, writes `CLK=2`, `TOC=0`, `CON=0xC5`, `FIFO=0x10`, `CTRL=8`, enables **`IRQ0`** (`NVIC_ISER = 1`, lowest priority `0xC0`).
   9. Seeds rail thresholds: **`UVLO = 0x2AA` (`~45.1 V`)**, **`OVLO = 0x375` (`~58.5 V`)**.
   10. **`0x7B24(0..7)` (Default Port Configs)**: sets every port `0x8440[p*5]` to **`50 08 4D p p`** (`enable=0` off, `detect=2`, `class_en=1`, `poe_mode=2`, `limit_02w=77` = `15.4 W`, unpaired).
   11. **`0x7140` (Port Hardware Init)**: puts all 8 ports into state `0x710F` (`0`), writes `0x40003020=0`, `0x40007020=0xFF`, `0x40002000+4*p = 0x40`, `0x40003000+4*p = 0xF080`, `0x40004000+4*p = 0`, enables **`IRQ3..IRQ10`** (`NVIC_ISER = 1 << (p+3)`).
4. **Superloop (`0x4178`)**:
   1. If `DAT_00008020 != 0` → run `0x43EA()` (apply `0x26` config, pack `0x69` reply, clear `0x8238`), reset flag.
   2. For `p = 0..7`: if `DAT_000080CC[p] != 0` → clear flag, dispatch `0x5534(p)` → calls `(*(cb+0x18))(p)`.
   3. If `UVLO > 0x200` and `V_avg < UVLO` → call `0x7A9A(0..7, 1)` (disable interrupts).
   4. If `OVLO > 0x374` and `V_avg > OVLO` → call `0x7A9A(0..7, 0)` (disable interrupts).
   5. If `(global_flags & 0x20)` and `!(REG(0x4000F00C) & 0x04)` → call `0x474C(0)` (hardware Global Disable pin pulls all ports off!).

---

## 3. Per-Port Control Block (`0x00008100 + p*0x1C`, `28 B`) & Complete FSM

### Control Block Layout (`cb = 0x00008100 + p * 0x1C`)
| Offset | Type | Field | Purpose |
|---:|---|---|---|
| `+0x00` | `u8` | `det_ok` | `1`=valid PD, `2`=invalid/open, `0`=cleared |
| `+0x01` | `u8` | `pair_flag` | Alternate/secondary flag |
| `+0x02` | `u8` | `unused/pad` | — |
| `+0x03` | `u8` | `state_id` | Numeric FSM state (`0x00..0x12`) |
| `+0x04` | `u16` | `hw_events` | Latched hardware IRQ & FSM event bits |
| `+0x06` | `u16` | `sw_events` | Latched `SysTick` timer-expiry & soft events |
| `+0x08` | `u8` | `timer1` | Countdown (`10 ms` ticks via `SysTick @ 0x7936`) |
| `+0x0C` | `u32` | `timer1_bit` | Bit ORed into `sw_events` (`+0x06`) when `timer1` hits `0` |
| `+0x10` | `u8` | `timer2` | Second independent `10 ms` countdown |
| `+0x14` | `u32` | `timer2_bit` | Bit ORed into `sw_events` (`+0x06`) when `timer2` hits `0` |
| `+0x18` | `fn*` | `handler` | Current Thumb-1 state function pointer (`0x5534` tail-calls this) |

### Complete FSM State Table (All State Handlers Proven)
| State ID | Handler | Role & Key Transitions / Timers (`10 ms` SysTick units) |
|---:|---|---|
| `0x00` | `0x710F` (`0x710E`) | **Disabled**: writes `0x40002000=0x40`, clears `s[0..3]` status bits → `0x70E9` |
| `0x00` | `0x70E9` | Idle disabled park (waits for `0x4304` enable) |
| `0x01` | `0x70C5` (`0x70DC`/`0x70A8`) | Soft-shutdown wait (`sw_events & 0x8000` → `0x6FE5`) |
| `0x00` | `0x6FE5` (`0x6FE4`) | **Full Port Reset/Teardown**: clears `0x40002000`, `0x40007000=0xFF`, `0x8518=0`, 4-pair off, `0x57BA/5E42/6F96/6F80/57A2` → `0x6EF7` |
| `0x00/0x02/0x11` | `0x6EF7` (`0x6EF6`) | **Mode Gate**: `en==0 → 0x710F`; `en>=2` (force/test) → `0x6DCB`; `en==1` (auto) → `0x6C43` (or secondary `0x6C5F`) |
| `0x02` | `0x6C43` (`0x6C42`) | Arm detection (`hw_events |= 0x40`) → `0x6C03` |
| `0x02` | `0x6C03` (`0x6C02`) | **Start Detection**: `0x40000000 = 1`, resets cap solver `0x83A0[p]=1`, **`timer2 = 0x32` (`500 ms`)**, bit `1` → `0x6B99` |
| `0x03` | `0x6B99` (`0x6B98`) | Wait for `500 ms` detect completion (`sw & 1` → `0x40000000 = 2`, calls `0x665C`) or abort (`hw & 1` → `0x6B55`) |
| `0x03` | `0x6B55` (`0x6B54`) | Read `0x40000000 >> 4`, run `0x6726` R/C signature solver → `0x665C` |
| `0x03/0x0B` | `0x6607` (`0x665C`) | **4-Pair Sync Gate**: unpaired calls `0x63CE`; paired coordinates partner (`0x6C43` or `0x5F05`) |
| `0x07` | `0x63CF` (`0x63CE`) | **Detection Decision**: invalid → `0x61A9` (`0x6196`); valid 2-event/Type 1 → `0x61CF`; needs class → `0x6397` |
| `0x08` | `0x6397` (`0x6396`) | **Enqueue Classification**: sets bit in `0x8254[0/1]`, **`timer2 = 0x14` (`200 ms`)**, bit `4` → `0x62F3` |
| `0x09` | `0x62F3` (`0x62F2`) | Wait for `0x7340` class finish (`hw & 2`); timeout (`sw & 4`) sets `0x70`/`0x38` fault; `class > 4` rejects → `0x6277` |
| `0x00` | `0x6277` (`0x6276`) | **Class Check**: Class 4 + PoE+ (`mode>=2`) records `0x804F` grant wait + `0x54F2` (`PSE_STATUS=6` Requesting); else → `0x61CF` |
| `0x0B` | `0x61CF` (`0x61CE`) | **Power Grant Wait**: waits for host grant (`sw & 0x80`) or auto-powerup (`0x80EA & 1` or `b0 & 4`) → `0x5F05` (`250 ms` / `370 ms` backoff) |
| `0x10` | `0x6183` (`0x6182`/`0x616A`) | **Backoff Delay**: `timer2 = 0xF8` (**`2.48 s`**), bit `2` → `0x616B` → `0x70DC` |
| `0x0A` | `0x6C5F` (`0x6C5E`) | Secondary 4-pair wait state (hands off to `0x5F05` or `0x6C43`) |
| `0x0B` | `0x5F05` (`0x5F04`) | **FET Turn-On**: sets 4-pair/2-pair FET (`0x40002000 bit0/1`), inrush `0x100`, arms `timer1 = 0x25` (**`370 ms`**) → `0x5B89` |
| `0x0B` | `0x5B89` (`0x5B88`) | **Inrush / Startup Monitor**: verifies ramp-done (`0x40002000 bit8`), marks `Delivering` (`s[3]=2`, `s[1]|=4`), handles faults `0xF100` |
| `0x0B` | `0x5903` (`0x5902`) | **Steady-State Delivering**: sets `0x8518=1` (`16×` avg), checks 4-pair overload (`0x7C58`), calls `0x57E8` dynamic ICUT update, monitors faults `0x4100` / `0x3000` / `0x0C00` |
| `0x0E` | `0x572D` (`0x572C`) | **Fault Cooldown**: clears delivering bit, sets `PSE_STATUS=5` (`OtherFault`), **`timer2 = 0x32` (`500 ms`)**, bit `0x20` → `0x5639` |
| `0x0E` | `0x5639` (`0x5638`) | Logs fault/disconnect counters (`0x5602`/`0x55E2`/`0x5622`), turns FET off, **`timer2 = 0xC9` (`2.01 s`)**, bit `0x20` → `0x558B` |
| `0x01` | `0x558B` (`0x558A`) | Recovery exit → `0x70DC` → `0x6FE5` → back to `Searching` |
| `0x11` | `0x6DCB` (`0x6DCA`) | **Forced/Test Power-On** (`enable >= 2`): bypasses detection/class, sets `s[3]=3` (Test), optional `500 ms` timer → `0x6D53` |
| `0x12` | `0x6D53` (`0x6D52`) → `0x6CE9` (`0x6CE8`) | Forced-mode fault handler (`s[3]=4`, FET off → `0x6CD1`) |

---

## 4. Hardware Fault IRQ Mapping (`IRQ3..IRQ10` @ `0x40007000 + 4*p`)

All 8 port IRQs (`0x4F40..0x53B6`) are identical per-port handlers that set `DAT_000080CC[p] = 1`, latch into `hw_events` (`cb + 0x04`), and W1C `0x40007000 + 4*p`:

| HW Reg Bit | `hw_events` Mask | Meaning / Handling in `0x5B88` / `0x5902` / `0x5638` | Host Event (`0x8238`) |
|---:|---|---|---|
| `0x80` (bit 7) | `0x4000` | Inrush / Startup Short or Overcurrent Fault | `0x04` (fault) |
| `0x40` (bit 6) | `0x0001` | Detection / Internal Trigger Event | — |
| `0x20` (bit 5) | `0x0200` | Inrush / Turn-on Timeout | — |
| `0x10` (bit 4) | `0x0004` | Ramp-Up Complete (`0x40002000 bit8`) | — |
| `0x08` (bit 3) | `0x1000` | **Overload / ICUT Trip** (also set in SW by `0x5902` 4-pair power check) | `0x04` (`s[1]→0x20` / `0x50`) |
| `0x04` (bit 2) | `0x0800` | **MPS / DC Disconnect** (`0x5902` → `s[1]=0x10`, `s[3]=1`) | `0x02` (disc) |
| `0x02` (bit 1) | `0x0100` | **Thermal / Severe Fault** | `0x04` |
| `0x01` (bit 0) | `0x8000` | **Short-Circuit / ILIM Trip** (`0x5B88` `0xF100` → `s[1]=0x60`) | `0x04` |

*(Plus `0x8238` bit `0x08` = Classification/power-request ready (`0x54F2`), bit `0x10` = Class > 4 / invalid (`0x62F2`).)*

---

## 5. Detection (`0x6726` / `0x71EA`) & Classification Sequencer (`0x7340`)

### A. Capacitive / Resistive Signature Solver (`0x71EA` + `0x6726`)
- **`0x71EA` (3-window RC sample collector)**: accumulates ADC samples into 3 equal windows (`0x83A6`, `0x83A8`, `0x83AA`) and computes decay ratio `r = ((V3-V2) * 1024) / (V2-V1)`. If `r >= 0x300`, doubles the sample window (up to 3×). Exits with state `6` (exponential RC), `7` (near-linear/huge C), or `10` (rail saturation `>= 0x3FF`).
- **`0x6726` (Fixed-point Taylor solver)**: evaluates **`ln(x)`** and **`e^x`** with **10-term integer Taylor series** (no FPU!) to compute signature capacitance `C` (`0x80AC`) and resistance `R` (`0x80B0`):
  - **25 kΩ / detection result codes** (`s[1][6:4]` = `param_2`):
    - `1` (`0x10`): Open / No PD (23/24 live ports on JG926A)
    - `2` (`0x20`): Valid signature (or high-R)
    - `3` (`0x30`): Low-R / non-standard impedance (**live `P01`/`lan23` anomaly**)
    - `4` (`0x40`): **Valid PD** (also triggered for Legacy PD when `R > 1000` and `C > 4000`!)
    - `5` (`0x50`): Invalid / High-Cap (`C > 27000` rejected when `global_flags & 0x40`)
    - `6` (`0x60`): Fault / Out-of-range
    - `7` (`0x70`): UVLO/OVLO rail lockout (set by `0x7A9A`)
    - `9`: Clear / re-init (`*0x8084 = 0`)

### B. Multi-Event Classification Sequencer (`0x7340` — Disassembled Directly)
Jump table at `0x7380` has **6 active states (`0..5`) + default**, using `0x40001000 + 4*bank` (2 classification banks, `bank 0 = ports 0..3`, `bank 1 = ports 4..7`) and `0x71B0` current-to-class lookup:

| State (`0x8240[bank]`) | Tick (`10 ms`) | Action |
|---:|---:|---|
| **0** (`0x7388`) | `0` | Arbitrates pending port bits in `0x8254[bank]`; writes `0x40001000[bank] = (port << 2) | 1` (Event 1 pulse) |
| **1** (`0x73D2`) | `15` (`150 ms`) | Reads `0x8468 + p*22` (`0x4000C08C` class current; `0xFFFF` if invalid), classifies via `0x71B0` into `class1`. If `class1 >= 4` and 2-event enabled → state **2**; else finishes → state **5** |
| **2** (`0x7436`) | `27` (`270 ms`) | Mark interval → re-triggers Event 2 pulse `(port << 2) | 1` → state **3** |
| **3** (`0x7450`) | `42` (`420 ms`) | Reads `class2` via `0x71B0`. If `class1 == class2` → state **4**; else finishes → state **5** |
| **4** (`0x74AC`) | `51` (`510 ms`) | Latches confirmed 2-event result → state **5** |
| **5** (`0x74B6..0x7724`) | done | Checks `class1==4 && class2==4` (Type 2 PoE+); sets `s[0][5:3]=class`, `s[1]|=0x80` (if 4-pair), `hw_events |= 2`, transitions port FSM to `0x5B89` or `0x6277` |

**Exact `0x71B0` Raw Classification Current Thresholds**:
`< 0x127 (295) → Class 0` | `< 0x294 (660) → Class 1` | `< 0x417 (1047) → Class 2` | `< 0x5DE (1502) → Class 3` | `< 0x889 (2185) → Class 4` | `>= 0x889 → Class 7 (Invalid)`.

---

## 6. All 6 Shutdown, Protection & Reset Paths

1. **Host Per-Port Disable (`0x4304`) & Soft Reset (`0x79F0`)**: `0x26` `enable=0` routes port to `0x710F` (Wait/Disabled). Action flag `bit 1` (`0x79F0`) drops FET `0x40002000 &= ~1`, clears delivering bit, invokes `0x70DC` (or `0x572D` in state `0x0C`).
2. **Hardware Global Disable Pin (`0x4178` → `0x474C(0)`)**: When `global_flags` bit 5 (`0x20`) is set and `REG(0x4000F00C)` bit 2 (`0x04`) goes low, all 8 ports are forced off via `0x4304(0..7, 0)`.
3. **48 V Rail UVLO / OVLO Lockout (`0x4178` → `0x7A9A`)**:
   - **UVLO**: `V_avg < (0x200 | uvlo_off)` (default `0x2AA ≈ 45.1 V`) → `0x7A9A(0..7, 1)` (FET off, `s[1] |= 0x70`, `hw_events |= 0x2000`).
   - **OVLO**: `V_avg > (0x374 + ovlo_off)` (default `0x375 ≈ 58.5 V`) → `0x7A9A(0..7, 0)` (FET off, `s[1] &= 0x8F`, `hw_events |= 0x2000`).
4. **Power-Bank Fast Shed (`0x434E`, `0x4E9C`, `IRQ1 @ 0x4ED8`, `0x4EF6`)**: Hardware matrix `0x40006000..0x4000600C` drops ports assigned to a shed bank in hardware (non-bank mode `!(global_flags & 8)`) or via software `0x4EF6()` polling `0x4E78()` (bank mode `global_flags & 8`, invoking `0x79F0`).
5. **Per-Port Fault Trip & Cooldown (`IRQ3..10` → `0x572D` → `0x5639` → `0x558B`)**: Short/ILIM, overload/ICUT, thermal, or MPS disconnect drops the Pass-FET, sets `PSE_STATUS=5` (`OtherFault`), waits **`500 ms` + `2.01 s`**, then restarts detection.
6. **Full Chip Hardware Reset (`0x26[0x42] == 0xB3`)**: Writes `0x4000B000 = 0x100; 0x4000B008 = 3` → hard-resets the MCU back to **Boot ROM** (requiring M0516 to detect `(rx[0] & 0x8F) == 0x80` and re-upload all 256 chunks).

---

## 7. Complete Silicon & Firmware Quirks / Errata Workarounds (14 Proven)

1. **Dual-Knee Thermal Calibration (`0x4A06`)**: Chip temp (`0x4000C020`) uses reference **`0x045C` (1116)** and knee **`0x04FA` (1274)**; per-port temp (`0x8472 → 0x856C`) uses **`0x06A5` (1701)** and hot knee **`0x0744` (1860)**.
2. **High-V + High-T Current Cross-Correction (`0x4A06`)**: When `V_48 > 0x2D8 (~48.3 V)` **AND** `T_port > 0x744 (1860)`, multiplies calibrated current by `(((T - 0x744)*(V - 0x2D8)) >> 11) + 0x100) >> 8` to compensate high-voltage FET thermal drift.
3. **Dynamic Inrush Voltage-Droop Foldback (`0x4A06`)**: While `0x80B4[p]` is active during turn-on, tracks `|V_48 - V_port|`; if droop `> 0x145` for `> 6` ADC ticks, dynamically trims `0x4000C104`/`0x4000A014` (`0x803C` trim) using `0x7CFC` signed divide; finishes when droop `< 0x0F`.
4. **16-Sample vs Instant Telemetry Switching (`0x7786`)**: Uses instant single-sample conversion during turn-on, then switches to **16× boxcar averaging** (`0x8518[p] == 1`) once delivering in `0x5902`.
5. **Blind BSC Write + `0x8B` `SLA+R` Trigger (`0x47C2`/`0x43EA`)**: `0x43EA()` does **not** check opcode `0x825F == 0x26` — any `0xA8` (`SLA+R`) when `0x825D == 0` sets `0x8020 = 1`, unconditionally applying `0x8260..0x82A5` and packing `0x69` (`139 B`).
6. **`SysTick_Config` Infinite Spin Trap (`0x4E58`)**: If `0x544E` fails (`ticks >= 0x1000000`), firmware hangs silently in `while (true) {}` with IRQs off.
7. **4-Pair Asymmetric Partner Guard (`0x5B88`/`0x5F04`/`0x63CE`)**: Full 802.3bt Type 3 primary/secondary state synchronization (`pair_a = b[3]&7`, `pair_b = b[4]&7`, `4pair_en = b[3].7`) exists even when JG926A uses unpaired 2-pair ports.
8. **Boot-Sticky Reset Flags (`0x4E38`)**: `0x4000F01C` is read once into `0x80E9` (exported at `0x69[0x21]`) and immediately cleared with `0x1F`.
9. **Rolling Poll-Cycle Counter (`0x6154`)**: `0x69` byte `+11` (`0x8573`) is a live `uint8_t++` counter per port (not a sensor value — confirmed ticking `+0x0E..+0x12`/s on `192.168.1.20`).
10. **H3C `M0516` Temperature Formula Mismatch (`0x329C`)**: H3C's `M0516` subtracts `0x856C` (`~1765` live) from legacy `0x04AD` (`1197`) → outputs **`0x00CD = 205 °C`** live (and `poe_tool.c` sign-extends `rx[8]` to `-51 °C`).
11. **Zero-Call Boot ROM**: All `112` executable functions reside inside `0x4000..0x7FFF`; only OTP trim *data* (`0xC000..0xC1FF`) and hardware `0x4000A000` are read outside RAM.
12. **Mixed-Endian Wire Protocol**: `0x26` `shed_masks[8]` are **BE `uint16_t`**, whereas `0x69` `port_telem` `V/I/T/P` are **LE `uint16_t`**.
13. **Dynamic `ILIM` Scaling (`0x57E8`)**: Computes `ILIM = (power_limit * 0x36F) / V_port`, halves it in 4-pair mode (`s[1].7`), clamps to `0xFF`, and writes `0x40003000[15:8]`.
14. **HardFault / SVC / PendSV / IRQ12 Black Holes (`0x4164..0x416E`)**: All four spin forever with no watchdog kick or reset trigger (requiring external `P2.5` or `0xB3` recovery if ever hit).

---

## 8. Complete 112/112 Function Directory (`poe_bcm59121_b0_decomp/functions/`)

| Category | Count | Exact Function Addresses |
|---|---:|---|
| **Boot, Init, Exceptions & Thunks** | 12 | `0x4138` `0x4144` `0x414c` `0x415c` `0x4164` `0x4166` `0x4168` `0x416e` `0x4178` `0x4e38` `0x4e58` `0x7d24` |
| **BSC (I²C) Slave & Command Engine** | 5 | `0x434e` `0x43ea` `0x4770` `0x47c0` `0x47c2` |
| **OTP Trim, ADC, Power Banks & Clocks** | 7 | `0x488c` `0x48e4` `0x4a06` `0x4e70` `0x4e78` `0x4e9c` `0x4ed8` |
| **Bank Shed, WDT & Per-Port Fault IRQs (0..7)** | 10 | `0x4ef6` `0x4f38` `0x4f40` `0x4fd8` `0x5070` `0x5108` `0x51a0` `0x5286` `0x531e` `0x53b6` |
| **Global/Port Control & Register Helpers** | 25 | `0x4304` `0x474c` `0x544e` `0x54a0` `0x54be` `0x54ce` `0x54de` `0x54f2` `0x5534` `0x55b4` `0x55d4` `0x55e2` `0x5602` `0x5622` `0x578c` `0x57a2` `0x57ba` `0x57d2` `0x57e8` `0x586a` `0x58d0` `0x58ee` `0x5e32` `0x5e42` `0x5e5a` |
| **Counters, Telemetry, SysTick & Reset** | 10 | `0x6154` `0x6f80` `0x6f96` `0x6fd8` `0x7140` `0x7786` `0x7936` `0x79ac` `0x79f0` `0x7a82` |
| **Rail Lockout, Config & Port FSM States** | 32 | `0x558a` `0x5638` `0x572c` `0x5902` `0x5b88` `0x5ebc` `0x5f04` `0x616a` `0x6182` `0x6196` `0x61ce` `0x6276` `0x62f2` `0x6396` `0x63ce` `0x665c` `0x6b54` `0x6b98` `0x6c02` `0x6c42` `0x6c5e` `0x6ce8` `0x6d52` `0x6dca` `0x6ef6` `0x6fe4` `0x70a8` `0x70dc` `0x710e` `0x7a9a` `0x7b24` `0x7b42` |
| **Detection, Capacitive & Classification** | 4 | `0x6726` `0x71b0` `0x71ea` `0x7340` |
| **Power Calc, Math, Switch & Copy Helpers** | 7 | `0x7c20` `0x7c58` `0x7cd0` `0x7cfc` `0x7d48` `0x7d62` `0x7d6a` |
| **TOTAL (EXACT, ZERO MISSING)** | **112** | **112 / 112 (100%) verified** |
