# Clean-Room C23 `M0516LDE` `LDROM` (`poe-ldrom-m0516/`)

Clean-room bare-metal C23 (`-std=c23`) replacement for the `4 KiB` Nuvoton `M0516LDE` **`LDROM v17.1`** UART1 IAP bootloader inside the HPE JG926A PoE+ daughterboard.

> **Safety Notice**: Strictly offline / experimental. Do **not** overwrite the live switch's `LDROM` (`0x00100000..0x00100FFF`) without an external SWD programmer (`Nu-Link`) for recovery.

## Protocol & Safety Invariants
- Fits inside **`4,096 B`** (`LDROM` remapped at `0x00000000` when `FMC_ISPCON.BS = 1`).
- Enforces `CONFIG0` bit 7 = `0` (`CBS=01`, boot from `LDROM` w/ IAP) on every reset while **preserving `CONFIG1`** (an improvement over stock `v17.1`, which erased the shared page without restoring `CONFIG1`).
- Checks `*(0x1FC00) != 0xDEADBEEF` AND `CRC-16/BUYPASS` across `80 × 512 B = 40,960 B` before clearing `BS` and triggering `SCB_AIRCR = 0x05FA0004`.
- Supports **full `LDROM v17.1` UART1 (`19200 8N1`) protocol**: `E0 80 <hi> <lo> <data...>` (up to 60 B, 4 B aligned, bounds-checked), `E0 40` (verifies CRC before rebooting — refuses to reboot into a corrupt image), `E0 C0` (80-page erase), `0x09` (safe exit without erasing), `0x20`/other → exact `0xAF` status frame, bad checksum → `0xFE`.
- Adds automatic **`HIRC 22.1184 MHz` fallback** if the external `12 MHz HXT` crystal fails.

## Build & Verify
```sh
make all     # Builds ELF + 4 KiB padded image + SHA256SUMS.txt (enforces <= 4096 B)
make test    # Host C23 ASan/UBSan unit tests (7/7)
make repro   # Double clean-rebuild SHA-256 parity check
make sim     # 8-scenario Unicorn differential suite vs real dumped LDROM v17.1
```
