# Clean-Room C23 Broadcom BCM59121 B0 RAM Firmware

> **STATUS: LIVE-VERIFIED (ROUND 3) ON 3× `BCM59121 B0` (`0x20`/`0x22`/`0x24`) ON `192.168.1.20` (IDLE `0 W` + REAL ANALOG `P01`/`lan23` DETECTION + 3-CHIP PORT CONTROL + `100`-FRAME BURST).**
> Active PoE PD load (`> 0 W`) remains unvalidated (no PD attached yet). Use of this clean-room firmware is strictly at your own risk. No proprietary Broadcom code or trim blobs are included.

Clean-room ISO C23 (`-std=c23`) replacement for the `15,872 B` / `16 KiB` Broadcom `BCM59121 B0` embedded Cortex-M0 RAM firmware (`0x00004000..0x00007FFF`).

## Build & Verify
```sh
make clean && make all test repro sim
```
- `build/bcm59121_b0_clean_15872.bin` — raw `15,872 B` (`0x3E00`) payload for `poe-firmware-m0516` (`BCM_FW=clean`, `9,728 / 15,872 B`, **`-38.7%` smaller than stock**)
- `build/bcm59121_b0_clean_16k.bin` — full `16,384 B` (`0x4000`) image with BE16 `CRC-16/BUYPASS` (`0x6ac5`) at `0x3FFE..0x3FFF`

## Implemented Subsystems
- **31-entry vector table & `.otp_mirror`** (`0x40C0..0x4137`), **`_estack = 0x89E8`**, `NMI_Handler` aliased to `IRQ1_PBank_Handler`, `SCB_SHPR3` SysTick priority `0xC0`
- **Exact `0x488c`/`0x4950` OTP loader & `rev >= 3` analog bandgap/ADC trim** (`OTP_INDEX`-first read order, `word 22` high-port trim, `OTP_WR0` calibration matching stock bit-for-bit; live chip temps tighten from `22 °C` spread to **`≤ 1 °C` (`202–203 / 197–198 / 192 °C`)**)
- **Dynamic BSC slave (`IRQ0`)** matching stock `0x47C2` (`0x20/0x22/0x24`; never packs `0x69` inside ISR, keeps `AA` set via `tx_len = 0x98`)
- **Exact `0x26` (71 B) config push, `0x8B 0x01` trigger, and `0x69` (139 B) telemetry reply** (`0x21=reset_cause`, `0x82=power_bank`, LE `uint16_t` `V/I/T/P`, `s[3]&7=status`)
- **Real async `0x40000000` hardware detection & `0x71ea` 3-window RC sampler** (`0x6c02`/`0x6b98`/`0x6b54`/`0x6726`: `DET_PORT_CMD=1` → `IRQ3..10` bit 6 → read `(DET_PORT_CMD & 0xFF) >> 4`, `500 ms` timeout abort `DET_PORT_CMD=2`; `0x6fe4` idle setup `s[2]|=0x30`, `FET=0x60`, `ILIM=0xD4`)
- **Full 8-port PoE FSM** (`150/270/420/510 ms` 2-event classification sequencer, `370 ms` inrush, `500 ms + 2.01 s` fault cooldown, `0x5902` `16×` boxcar switch on delivering, `FET` PG dropout shutoff, Forced/Test mode, `0x7c20` PoE+ Class-4 limits)
- **Fault IRQs (`IRQ3..IRQ10`, inlined faster than stock)**, `UVLO/OVLO` rail lockout, power-bank HW/SW fast-shedding (`IRQ1` + `0x4e9c` mode switch), full `0x4a06` OTP-calibrated `ADC/thermal/droop/hot-knee` loop (`IRQ2`, all 29 regs byte-exact; redundant class/bank calls removed to keep ISR lean), `0x57ba` `DISC` polarity, Global Disable pin enforcement, `IRQ11` masked before `WDT` `0xB3` reset (`hw_reset()`), and `WDT` clear (`IRQ11`).

## Round-3 Verification Summary
- **Host ASan/UBSan (`tests/test_bcm59121.c`)**: **`10/10` PASS** (incl. async Open/Low-R/timeout-abort and `0x71ea` RC sampler + FET PG dropout).
- **Reproducibility (`make repro`)**: bit-for-bit identical (`text=9,540 B`, `data=0 B`, `bss=1,208 B`, `CRC-16/BUYPASS=0x6ac5`).
- **Head-to-head Unicorn Benchmark (`17/17` PASS vs Stock `0x402c`)**:
  - Code size: `9,728` vs `15,872 B` (`-6,144 B`, `-38.7%`)
  - `IRQ0` `0x26` write: `2,395` vs `3,347` instrs (`-28.4%`)
  - `IRQ0` `0x69` read: `5,600` vs `7,548` instrs (`-25.8%`)
  - `IRQ2` 8ch ADC: `1,182` vs `1,527` instrs (`-22.6%`)
  - `IRQ3` fault W1C: `41` vs `46` instrs (`-10.9%`)
  - `IRQ11` WDT clr: `4` vs `4` instrs (tie)
  - Peak stack: `264` vs `116 B` (`1,328 B` available between `_ebss=0x84B8` and `_estack=0x89E8`)
  - `S14` async HW detect: `P0=01 10 30 01`, `P1=01 30 30 01`, timeout abort `=2` (byte-exact vs Stock); `S15` E2E PoE+ Class-4 PD lifecycle (`V=816 I=112mA P=5.8W -> MPS disc`); `S16` overload `2.51 s` cooldown + PG dropout.
- **Live Silicon (`192.168.1.20`, `BCM_FW=clean` `CRC-16/BUYPASS=0x44a6`)**:
  - Real analog detection proof (M0516 SRAM dumps `t1`/`t2`, `0 W` PD load): **`p01` (`lan23`, Chip 0 port 1) = `01 30 30 01` (Low-R)** and **other `23/24` ports = `01 10 30 01` (Open)** — matching Stock silicon identically, with `sample_cnt` advancing live on all 24 ports.
  - **Live `0x50` Chip-2 Soft-Reset + Automatic 256-Chunk Reload PROOF**: `poe_tool reset-chip --mask 0004` (`0x50` → `tx[0x42]=0xB3` → `IRQ11` masked + `WDT_CTRL=0x100; WDT_TRIG=3;`) cleanly resets Chip 2 (`0x24`) into real `BCM59121 B0` BootROM (`00 00 00 00 00 00 10 00 00 00 00 00 80 00 00 00`). `poe-firmware-m0516` detects that live BootROM signature, reloads all 256 chunks over unicast `0x24`, confirms **`bcm_reload 1 → 2` at `16 s` with `i2c_err=0` and `chips=3`**, and resumes live Chip-2 `IRQ2` sampling (`+78..+95` samples in 2 s).
  - Live `diag --burst 100` & post-reset `diag --burst 25`: `DIAG PASS (0 failures)`, `i2c_err=0`, `chips=3` (`0x20`/`0x22`/`0x24`), temps `202–203 / 197–198 / 192 °C`, `CONFIG0/1=0xf82fff7f/0xffffffff`, `LDROM=0x20000728/0x000000d5`.
  - Live OpenWrt `poe` daemon: `ok=24/24 missing=none`, 3-chip `ubus call poe manage` (`lan24`/`lan16`/`lan1`) `Disabled -> Searching` PASS, zero post-start `realtek-poe` warnings.
