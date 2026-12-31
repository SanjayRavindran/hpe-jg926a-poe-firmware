# Clean-Room C23 `M0516LDE` `LDROM` (`poe-ldrom-m0516/`)

Clean-room bare-metal C23 (`-std=c23`) replacement for the `4 KiB` Nuvoton `M0516LDE` **`LDROM v17.1`** UART1 IAP bootloader inside the HPE JG926A PoE+ daughterboard.

> **Safety Notice**: Strictly offline / experimental (untested on physical silicon). `LDROM` (`0x00100000..0x00100FFF`) **cannot** be flashed over UART1 (`poe_tool`); it requires an external **`Nu-Link` SWD ICP programmer** (`ICE_DAT=P4.6`, `ICE_CLK=P4.7`, `nRST`, `3.3 V`, `GND`). Verify `SYS_PDID = 0x30005A00` and readback parity against your backed-up `LDROM v17.1` (`f327f893...`) before erasing `LDROM`. Never self-flash `LDROM` from `APROM` (`LDUEN=1`) without SWD attached.

## Protocol & Safety Invariants
- Fits inside **`4,096 B`** (`2,700 / 4,096 B` used, `bss = 72 B`, SHA-256 `c32b07ab53804ac7fcd69f30efabdc3e9f7a2d143383912b576885c961f1201d`; `LDROM` remapped at `0x00000000` when `FMC_ISPCON.BS = 1`).
- Unlocks `SYS_REGWRPROT` (`0x59, 0x16, 0x88`) around all FMC ISP cycles, enables `CLK_AHBCLK.ISP_EN`, executes a mandatory `ISB` pipeline barrier after `FMC_ISPTRG = 1` (`0x0296` in `LDROM v17.1`), and checks/clears `FMC_ISPCON.ISPFF` on every flash read, program, and page erase.
- Masks analog POR glitches via `SYS_PORCR = 0x5AA5` (`0x00e2` in `LDROM v17.1`), holds `P2.5` (`PSE_RESET#`) high (`0x0c50`), masks stale NVIC IRQs on entry, and provides reentrant `BOD_IRQHandler` (`[16]`) + `WDT_IRQHandler` (`[17]`, `WTIS = 7` ~26.2 s) so `CBODEN = 0` or `CWDTEN = 0` fuses never trap in `Default_Handler`.
- Enforces `CONFIG0` bit 7 = `0` (`CBS=01`, boot from `LDROM` w/ IAP) on every reset while **preserving `CONFIG1`** (an improvement over stock `v17.1`, which erased the shared page without restoring `CONFIG1`).
- Checks `*(0x1FC00) != 0xDEADBEEF` AND `CRC-16/BUYPASS` across `80 × 512 B = 40,960 B` before clearing `BS` and triggering `SCB_AIRCR = 0x05FA0004`.
- Supports **full `LDROM v17.1` UART1 (`19200 8N1`) protocol**: `E0 80 <hi> <lo> <data...>` (up to 60 B, 4 B aligned, bounds-checked, `0xFE` on unaligned/oversize), `E0 40` (accepts both 2-byte `poe_tool` and 12-byte HPE Comware commit frames; verifies CRC before rebooting), `E0 C0` (80-page erase), `0x09` (safe exit without erasing, gated on valid APROM CRC so it never boots into blank `0xFFFFFFFF` flash), `0x20`/other → exact `0xAF` status frame, bad checksum → `0xFE`.
- Polls `CLK_CLKSTATUS` (`0x5000020C`, `250,000` cold-start iterations) for `XTL12M_STB` with `CLKSEL0.STCLK_S = 010` (`HXT/2 = 6 MHz -> 1.000 ms` SysTick) and automatic **`HIRC 22.1184 MHz` (`OSC22M_STB`) fallback** if the external `12 MHz HXT` crystal fails.

## Build & Verify
```sh
make all     # Builds ELF + 4 KiB padded image + SHA256SUMS.txt (enforces <= 4096 B)
make test    # Host C23 ASan/UBSan unit tests (8/8)
make repro   # Double clean-rebuild SHA-256 parity check
make sim     # 8-scenario Unicorn differential suite vs real dumped LDROM v17.1
make check   # Runs all + test + repro + sim end-to-end
```
