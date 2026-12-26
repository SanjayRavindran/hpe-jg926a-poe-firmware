# Clean-Room C23 Broadcom BCM59121 B0 RAM Firmware

> **STATUS: SIMULATION-VERIFIED ONLY — NOT FLASHED OR TESTED ON LIVE SILICON.**
> Use of this clean-room firmware is strictly at your own risk. No proprietary Broadcom code or trim blobs are included.

Clean-room ISO C23 (`-std=c23`) replacement for the `15,872 B` / `16 KiB` Broadcom `BCM59121 B0` embedded Cortex-M0 RAM firmware (`0x00004000..0x00007FFF`).

## Build & Verify
```sh
make clean && make all test repro sim
```
- `build/bcm59121_b0_clean_15872.bin` — raw `15,872 B` (`0x3E00`) payload for `poe-firmware-m0516` (`BCM_FW=clean`)
- `build/bcm59121_b0_clean_16k.bin` — full `16,384 B` (`0x4000`) image with BE16 `CRC-16/BUYPASS` at `0x3FFE..0x3FFF`

## Implemented Subsystems
- **31-entry vector table & `.otp_mirror`** (`0x40C0..0x4137`)
- **Dynamic BSC slave (`IRQ0`)** addressed via `(((REG(0x4000F010)&0x1FFF)>>8)+0x20)*2` (`0x20/0x22/0x24`)
- **Exact `0x26` (71 B) config push, `0x8B 0x01` trigger, and `0x69` (139 B) telemetry reply** (`0x21=reset_cause`, `0x82=power_bank`, LE `uint16_t` `V/I/T/P`, `s[3]&7=status`)
- **Full 8-port PoE FSM** (`500 ms` detect, `150/270/420/510 ms` 2-event classification sequencer, `370 ms` inrush, `500 ms + 2.01 s` fault cooldown, Forced/Test mode)
- **Fault IRQs (`IRQ3..IRQ10`)**, `UVLO/OVLO` rail lockout, power-bank fast-shedding (`IRQ1`), `ADC/thermal/droop` loop (`IRQ2`), and `WDT` clear (`IRQ11`).
