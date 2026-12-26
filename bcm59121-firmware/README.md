# Clean-Room C23 Broadcom BCM59121 B0 RAM Firmware

> **STATUS: LIVE-VERIFIED ON 3× `BCM59121 B0` (`0x20`/`0x22`/`0x24`) ON `192.168.1.20` (IDLE `0 W` + PORT CONTROL + `100`-FRAME BURST).**
> Active PoE PD load (`> 0 W`) remains unvalidated (no PD attached yet). Use of this clean-room firmware is strictly at your own risk. No proprietary Broadcom code or trim blobs are included.

Clean-room ISO C23 (`-std=c23`) replacement for the `15,872 B` / `16 KiB` Broadcom `BCM59121 B0` embedded Cortex-M0 RAM firmware (`0x00004000..0x00007FFF`).

## Build & Verify
```sh
make clean && make all test repro sim
```
- `build/bcm59121_b0_clean_15872.bin` — raw `15,872 B` (`0x3E00`) payload for `poe-firmware-m0516` (`BCM_FW=clean`)
- `build/bcm59121_b0_clean_16k.bin` — full `16,384 B` (`0x4000`) image with BE16 `CRC-16/BUYPASS` (`0x1d78`) at `0x3FFE..0x3FFF`

## Implemented Subsystems
- **31-entry vector table & `.otp_mirror`** (`0x40C0..0x4137`), **`_estack = 0x89E8`**, `NMI_Handler` aliased to `IRQ1_PBank_Handler`, `SCB_SHPR3` SysTick priority `0xC0`
- **Exact `0x488c`/`0x4950` OTP loader & `rev >= 3` analog bandgap/ADC trim** (`OTP_INDEX`-first read order, `word 22` high-port trim, `OTP_WR0` calibration matching stock bit-for-bit; live chip temps tighten from `22 °C` spread to **`±0.5 °C` (`204–205 / 199–200 / 193–194 °C`)**)
- **Dynamic BSC slave (`IRQ0`)** matching stock `0x47C2` (`0x20/0x22/0x24`; never packs `0x69` inside ISR, keeps `AA` set via `tx_len = 0x98`)
- **Exact `0x26` (71 B) config push, `0x8B 0x01` trigger, and `0x69` (139 B) telemetry reply** (`0x21=reset_cause`, `0x82=power_bank`, LE `uint16_t` `V/I/T/P`, `s[3]&7=status`)
- **Full 8-port PoE FSM** (`500 ms` detect, `150/270/420/510 ms` 2-event classification sequencer, `370 ms` inrush, `500 ms + 2.01 s` fault cooldown, Forced/Test mode, `0x7c20` PoE+ Class-4 limits)
- **Fault IRQs (`IRQ3..IRQ10`, inlined faster than stock)**, `UVLO/OVLO` rail lockout, power-bank HW/SW fast-shedding (`IRQ1` + `0x4e9c` mode switch), full `0x4a06` OTP-calibrated `ADC/thermal/droop/hot-knee` loop (`IRQ2`, all 29 regs byte-exact), `0x57ba` `DISC` polarity, Global Disable pin enforcement, and `WDT` clear (`IRQ11`).
