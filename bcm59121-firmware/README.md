# Clean-Room C23 Broadcom BCM59121 B0 RAM Firmware

> **STATUS: LIVE-VERIFIED (ROUND 3.2) ON 3× `BCM59121 B0` (`0x20`/`0x22`/`0x24`) ON `192.168.1.20` (`M0516 CRC=0x565d`, `BCM CRC=0x76d2`, ALL-3-CHIP `0x50 --mask 0007` AUTO-RELOAD `1 → 4`, `24/24` ADVANCING LIVE, `40,960/40,960 B` READBACK VERIFIED).**
> Active PoE PD load (`> 0 W`) remains unvalidated on physical silicon (no PD attached yet; verified in coupled 2-MCU closed-loop Unicorn simulation). Use strictly at your own risk. No proprietary Broadcom code or trim blobs are included.

Clean-room ISO C23 (`-std=c23`) replacement for the `15,872 B` / `16 KiB` Broadcom `BCM59121 B0` embedded Cortex-M0 RAM firmware (`0x00004000..0x00007FFF`).

## Build & Verify
```sh
make clean && make all test repro sim
```
- `build/bcm59121_b0_clean_15872.bin` — raw `15,872 B` (`0x3E00`) payload for `poe-firmware-m0516` (`BCM_FW=clean`, `10,068 / 15,872 B`, **`-36.5%` smaller than stock**, SHA-256 `18ee7198f577b056fdaa667b9968a847c77cbfa20af86cf7a85251110e11834d`)
- `build/bcm59121_b0_clean_16k.bin` — full `16,384 B` (`0x4000`) image with BE16 `CRC-16/BUYPASS` (**`0x76d2`**) at `0x3FFE..0x3FFF` (SHA-256 `3457c125613c6ec81ed72d2a892775aaa6c30093632382755a856c95864c4668`)

## Implemented Subsystems
- **31-entry vector table & `.otp_mirror`** (`0x40C0..0x4137`), **`_estack = 0x89E8`**, `NMI_Handler` aliased to `IRQ1_PBank_Handler`, `SCB_SHPR3` SysTick priority `0xC0`
- **Exact `0x488c`/`0x4950` OTP loader & `rev >= 3` analog bandgap/ADC trim** (`OTP_INDEX`-first read order, `word 22` high-port trim, `OTP_WR0` calibration matching stock bit-for-bit; live chip temps `201–202 / 197–198 / 192 °C`, `≤ 1 °C` spread)
- **Dynamic BSC slave (`IRQ0`)** matching stock `0x47C2` (`0x20/0x22/0x24`; never packs `0x69` inside ISR, keeps `AA` set via `tx_len = 0x98`)
- **Exact `0x26` (71 B) config push, `0x8B 0x01` trigger, and `0x69` (139 B) telemetry reply** (`0x21=reset_cause`, `0x82=power_bank`, LE `uint16_t` `V/I/T/P`, `s[3]&7=status`)
- **Real async `0x40000000` hardware detection & `0x71ea` 3-window RC sampler** (`DET_PORT_CMD=1` → `IRQ3..10` bit 6 → read `(DET_PORT_CMD & 0xFF) >> 4`, `500 ms` timeout abort `=2`; `0x6fe4` idle setup `s[2]|=0x30`, `FET=0x60`, `ILIM=0xD4`)
- **Full 8-port PoE FSM (Round 3.2 edge-case hardened)**:
  - `150/270/420/510 ms` 2-event classification sequencer, **Event-2 Class-7 overcurrent fault** (`E2b`), **`2.20 s` classification watchdog timeout** (`BCM_EV_CLASS_TO` → exact Stock `0x62f2` `s[1]|=0x70, s[0]|=0x38, ev|=0x10`, `E2d`)
  - **`auto_powerup` (`b0 & 4` or `gflags & 1`, `E4a`)** and **`2.48 s` host-grant timeout backoff** (`BCM_EV_GRANT_TO`, `E4b`)
  - `370 ms` inrush, `500 ms + 2.01 s` fault cooldown, `0x5902` `16×` boxcar switch on delivering, **`FET` PG dropout shutoff**, **software power-limit overload protection** (`power_dw > limit_dw`, `E5b`), Forced/Test mode, `0x7c20` PoE+ Class-4 limits
- **Fault IRQs (`IRQ3..IRQ10`, inlined faster than stock)**, `UVLO/OVLO` rail lockout, **HW/SW power-bank fast-shedding** (`bcm_check_power_bank()` checks port-indexed `shed_masks_cfg[p]`, `E6a` fixed; `IRQ1` + `0x4e9c`), full `0x4a06` OTP-calibrated `ADC/thermal/droop/hot-knee` loop (`IRQ2`, all 29 regs byte-exact), `0x57ba` `DISC` polarity, Global Disable pin enforcement, `IRQ11` masked before `WDT` `0xB3` reset (`hw_reset()`), and `WDT` clear (`IRQ11`).

## Round 3.2 Verification Summary
- **Host ASan/UBSan (`tests/test_bcm59121.c`)**: **`11/11` PASS** (incl. async Open/Low-R/timeout-abort, `0x71ea` RC sampler + PG dropout, and all Round 3.2 fixes `E6a`/`E2b`/`E2d`/`E4a`/`E4b`/`E5b`).
- **Reproducibility (`make repro`)**: bit-for-bit identical (`text=9,880 B`, `data=0 B`, `bss=1,208 B`, `CRC-16/BUYPASS=0x76d2`).
- **Head-to-head Unicorn Benchmark (`17/17` PASS vs Stock `0x402c`)**:
  - Code size: `10,068` vs `15,872 B` (`-5,804 B`, `-36.6%`)
  - `IRQ0` `0x26` write: `2,395` vs `3,347` instrs (`-28.4%`)
  - `IRQ0` `0x69` read: `5,600` vs `7,548` instrs (`-25.8%`)
  - `IRQ2` 8ch ADC: `1,182` vs `1,527` instrs (`-22.6%`)
  - `IRQ3` fault W1C: `41` vs `46` instrs (`-10.9%`)
  - `IRQ11` WDT clr: `4` vs `4` instrs (tie)
  - Peak stack: **`240`** vs `116 B` (`1,352 B` available between `_ebss` and `_estack=0x89E8`)
- **26-Case Edge-Case & Coupled 2-MCU Closed-Loop Suite**: **`24 PASS`**, **`0 BUG`**, **`0 GAP`**, **`0 FAIL`** (`1 DIFF_NOTE` `E2a` Type-1 fallback, `1 EXPECTED_DIFF` `E8b` 4-pair partner sync).
- **Live Silicon (`192.168.1.20`, `BCM_FW=clean` Round 3.2 `CRC=0x565d`)**:
  - **`40,960/40,960 B` APROM bit-for-bit readback** (`5d46604c...`), `CONFIG0/1` & `LDROM v17.1` untouched.
  - **Simultaneous all-3-chip `0x50 --mask 0007` + auto-reload**: **`bcm_reload 1 → 2` (16 s) → `4`**, `i2c_err=0`, `chips=3`, `g_chips[0..2]` all `fw_loaded=1 reload_chunk=0xffff`, **`advancing=24/24`** (`ch0 +100`, `ch1 +79`, `ch2 +82..+99` in 2 s), **`p01`/`lan23` = `01 30 30 01` (Low-R)**, other `23/24` = **`01 10 30 01` (Open)**.
  - `diag --burst 100` & post-reset `diag --burst 50`: **`DIAG PASS (0 failures)`**; OpenWrt `ok=24/24`, 3-chip `ubus call poe manage` (`lan24`/`lan16`/`lan1`) verified, zero `realtek-poe` warnings.
