# Clean-Room C23 Broadcom BCM59121 B0 RAM Firmware

> **STATUS:**
> - **Latest Post-Audit Hardened Build (`BCM_FW=clean`):** `11,016 / 15,872 B` (`-30.6%` smaller than stock), **`CRC-16/BUYPASS = 0xfc5b`** (`15872` SHA-256 `420504e19b91386ba8635e6b1ba61f52583b0e93d750f3011ef7f2a2dd1a3233`, `16k` SHA-256 `af17913fc080f9fcb394df17ff868814ca479170d842aa3765f30d5a1f1e23cd`) — **`12/12` host ASan/UBSan + `17/17` Unicorn differential vs Stock `0x402c` (including full `S15` 51 ms 2-event PoE+ bring-up + `18.6 W` load + MPS disconnect) + `25/25` coupled 2-MCU closed-loop PASS**.
> - **Live Production Switch (`192.168.1.20`):** Currently running Round 3.2 (`M0516 CRC=0x565d`, `BCM CRC=0x76d2`, all-3-chip `0x50 --mask 0007` auto-reload `1 → 4`, `24/24` advancing live, `40,960/40,960 B` readback verified; untouched during offline audit). Active PoE PD load (`> 0 W`) remains unvalidated on physical silicon (verified in coupled 2-MCU closed-loop Unicorn simulation). Use strictly at your own risk. No proprietary Broadcom code or trim blobs are included.

Clean-room ISO C23 (`-std=c23`) replacement for the `15,872 B` / `16 KiB` Broadcom `BCM59121 B0` embedded Cortex-M0 RAM firmware (`0x00004000..0x00007FFF`).

## Build & Verify
```sh
make clean && make all test repro sim
```
- `build/bcm59121_b0_clean_15872.bin` — raw `15,872 B` (`0x3E00`) payload for `poe-firmware-m0516` (`BCM_FW=clean`, `11,016 / 15,872 B`, **`-30.6%` smaller than stock**)
- `build/bcm59121_b0_clean_16k.bin` — full `16,384 B` (`0x4000`) image with BE16 `CRC-16/BUYPASS` (**`0xfc5b`**) at `0x3FFE..0x3FFF`

## Implemented Subsystems
- **31-entry vector table & `.otp_mirror`** (`0x40C0..0x4137`), **`_estack = 0x89E8`**, `NMI_Handler` aliased to `IRQ1_PBank_Handler`, `SCB_SHPR3` SysTick priority `0xC0`
- **Exact `0x488c`/`0x4950` OTP loader & `rev >= 3` analog bandgap/ADC/V-trim** (`OTP_INDEX`-first read order, `word 22` high-port trim, `word 30` per-port voltage trim `g_port_v_trim_adj[8]`, `OTP_WR0` calibration matching stock bit-for-bit)
- **Dynamic BSC slave (`IRQ0`)** matching stock `0x47C2` (`0x20/0x22/0x24`; validates `rx_len`, preserves `port_events[]` across `0x26` config writes until `SLA+R` completes, supports repeated-START, keeps `AA` set via `tx_len = 0x98`)
- **Exact `0x26` (71 B) config push, `0x8B 0x01` trigger, and `0x69` (139 B) telemetry reply** (`0x21=reset_cause`, `0x82=power_bank`, LE `uint16_t` `V/I/T/P`, `s[3]&7=status`)
- **Real async `0x40000000` hardware detection & `0x71ea` 3-window RC sampler** (`DET_PORT_CMD=1` → `IRQ3..10` bit 6 → read `(DET_PORT_CMD & 0xFF) >> 4`, `500 ms` timeout abort `=2`; `0x6fe4` idle setup `s[2]|=0x30`, `FET=0x60`, `ILIM=0xD4`)
- **Full 8-port PoE FSM (Post-Audit Hardened & Stock-Differential Verified)**:
  - **`15/27/42/51 ms` `1 kHz` (`IRQ2`) IEEE 802.3at 2-event classification sequencer** with explicit Mark-band transition (`1 → 0 → 1 → 0`), **`mode_i == 3` 12-bit OTP-calibrated classification current**, **Event-2 Class-7 overcurrent fault** (`E2b`), and **`250 ms` classification watchdog timeout** (`BCM_EV_CLASS_TO` → exact Stock `0x62f2` `s[1]|=0x70, s[0]|=0x38, ev|=0x10`, `E2d`)
  - **Atomic IRQ-masked (`cpsid i`) event snapshot**, **`auto_powerup` (`b0 & 4` or `gflags & 1`, `E4a`)**, and **`2.48 s` host-grant timeout backoff** (`BCM_EV_GRANT_TO`, `E4b`)
  - **`s[1] |= 0x80` high-power latch + `ILIM 0x80` (`2×` shunt) + `FET_PORT_CTRL |= 0x04`** on 2-event Class-4 PoE+ grant (`31.2 W` threshold), `370 ms` inrush, `500 ms + 2.01 s` fault cooldown, `0x5902` `16×` boxcar switch on delivering, **`FET` PG dropout shutoff**, **software power-limit overload protection** (`power_dw > limit_dw`, `E5b`), Forced/Test mode, `0x7c20` PoE+ Class-4 limits
- **Fault IRQs (`IRQ3..IRQ10`, inlined faster than stock)**, `UVLO/OVLO` rail lockout, **HW/SW power-bank fast-shedding** (`bcm_check_power_bank()` checks port-indexed `shed_masks_cfg[p]`, `E6a` fixed; `IRQ1` + `0x4e9c`), full `0x4a06` OTP-calibrated `ADC/thermal/droop/hot-knee` loop (`IRQ2`, all 29 regs byte-exact), `0x57ba` `DISC` polarity, Global Disable pin enforcement, `IRQ11` masked before `WDT` `0xB3` reset (`hw_reset()`), and `WDT` clear (`IRQ11`).

## Post-Audit Verification Summary (`CRC = 0xfc5b`)
- **Host ASan/UBSan (`tests/test_bcm59121.c`)**: **`12/12` PASS** (incl. `mode_i == 3` 12-bit calibrated classification current, `1 → 0 → 1 → 0` Mark-window pulse, `0x26` vs `SLA+R` event retention, `s[1] |= 0x80` high-power PoE+ latch, async Open/Low-R/timeout-abort, and `0x71ea` RC sampler).
- **Reproducibility (`make repro`)**: bit-for-bit identical (`text=10,828 B`, `data=0 B`, `bss=1,244 B`, `11,016 B` image, `CRC-16/BUYPASS=0xfc5b`).
- **Head-to-head Unicorn Differential Benchmark (`17/17` PASS vs Stock `0x402c`)**:
  - Code size: `11,016` vs `15,872 B` (`-4,856 B`, `-30.6%`)
  - **`S15` Full 2-Event Class-4 PoE+ Bring-Up (`51 ms`), `18.6 W` Delivery & MPS Disconnect**: **exact hardware & telemetry parity vs Stock `0x402c`**
  - Faster than Stock across `IRQ0` (`0x26` write & `0x69` read), `IRQ2` (8ch ADC + `1 kHz` class timer), and `IRQ3` (fault W1C); tied `4` vs `4` instrs on `IRQ11` WDT clear
  - Peak stack: **`248 B`** (`> 1.3 KiB` untouched margin below `_estack = 0x89E8`)
- **25-Case Edge-Case & Coupled 2-MCU Closed-Loop Suite**: **`25 / 25 PASS`**, **`0 BUG`**, **`0 GAP`**, **`0 FAIL`** (incl. `M6_coupled_loop` Clean↔Clean `17.7 W` and `M7_coupled_oem_bcm` Clean↔Stock `0x402c` `FET=0x65`).
- **Live Silicon Baseline (`192.168.1.20`, Round 3.2 `M0516 CRC=0x565d` / `BCM CRC=0x76d2`)**:
  - **`40,960/40,960 B` APROM bit-for-bit readback** (`5d46604c...`), `CONFIG0/1` & `LDROM v17.1` untouched.
  - **Simultaneous all-3-chip `0x50 --mask 0007` + auto-reload**: **`bcm_reload 1 → 2` (16 s) → `4`**, `i2c_err=0`, `chips=3`, `g_chips[0..2]` all `fw_loaded=1 reload_chunk=0xffff`, **`advancing=24/24`**, `DIAG PASS (0 failures)`, OpenWrt `ok=24/24`, zero `realtek-poe` warnings.
