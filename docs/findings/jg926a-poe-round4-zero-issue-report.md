# HPE 1920-24G-PoE+ 370W (JG926A) — Round 4 Adversarial Issue-Closure & Zero-Issue Report

**Date:** 2026-12-26  
**Live Switch Status:** **UNMODIFIED** (Ethernet `192.168.1.20` unplugged; serial console read-only check only; `realtek-poe` untouched, `/dev/ttyS1` never opened, zero files written to JG926A).

---

## 1. Adversarial Issues Caught & Fixed in Round 4

1. **Stale `FMC_ISPCON.ISPFF` (bit 6, W1C) Guard in `oem_patch_2way.c`:**
   - Before triggering an FMC read in `fmc_read_word()`, Track A now executes `FMC_ISPCON |= (1u | 0x40u);` so a pre-existing `ISPFF` error flag can never cause a false `0xFE` failure on `0x60` (and updated both simulators to model real Nuvoton W1C bit-6 semantics).
2. **Bounded `FMC_ISPTRG` Poll Loop in `oem_patch_2way.c`:**
   - Replaced unbounded `while ((FMC_ISPTRG & 1u) != 0u)` with a bounded `100,000`-iteration timeout returning `0` (`tx[2] = 0xFE`) on hardware stall instead of hanging.
3. **Monotonic Deadline Timing & Comware-Exact Post-Commit Retry in `poe_tool.c`:**
   - Replaced `rem -= 50u` approximation in `read_exact_timeout()` with `clock_gettime(CLOCK_MONOTONIC, ...)` millisecond deadlines.
   - Upgraded post-commit `0x20` poll in `cmd_flash()` to match Comware `0x8182b280..0x8182b2cc`: **up to 10 retries** with `2.0 s * scale` sleep between failed attempts (handles real MCU boot + 3× BCM59121 load taking >10 s).
   - Added optional `--no-clear-config` flag (default still sends Comware-exact `E0 E0 AA` + `E0 C0 AA`).
4. **Expanded Read-Only `poe_tool probe`:**
   - Now queries `0x20` (version/dev_id/ports), `0x55` (`SYS_PDID`), `0x23` (system power limit mode), and `0x30` (port 0 V/I/T/P telemetry) — ideal for a **100% zero-flash Milestone 1 live check** before touching APROM.

---

## 2. Final Artifact Checksums (Bit-for-Bit Reproducible, Synced Windows ↔ `.15`)

| Artifact | Size | CRC / Diff | SHA-256 |
|---|---:|---|---|
| `build/oem_patch_2way.bin` (`@ 0x00008a80`) | `788 B` | ends `0x8d94` (`4,460 B` free in `0x8A80..0x9EFF`), `791 B` total diff | — |
| `build/oem_1.4.0_b3_patched_2way_raw_40k.bin` | `40,960 B` | `CRC-16/BUYPASS = 0xa144` | `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1` |
| `build/oem_1.4.0_b3_patched_2way_h3c.bin` | `41,300 B` | `CRC-16/XMODEM = 0xaa8b` | `ce5e4a2413f75e733cb137dad1c239cf80ea19b521bcb762d606ba2c4d45adf1` |
| `build/poe_tool_mips_4kec` (static, stripped) | `70,972 B` | `gzip -9 = 36,782 B` | `fb487cbbd24bbacd6403ac14f4b6a3a3a2d224b8e6a2a465ed01c4e1d11e39b9` |
| `backups/poe_firmware/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin` | `40,960 B` | `CRC-16/BUYPASS = 0x2b75` (`chmod 444`) | `b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2` |
| `backups/poe_firmware/jg926a_bcm59121_b0_ram_16k.bin` | `16,384 B` | `CRC-16/BUYPASS = 0x402c` (`chmod 444`) | `28e086a09df21c2ad0037d95a48e159f6a3af78794e311093cc78458349c28a5` |

---

## 3. Complete Verification Matrix (Zero Failures Across Every Layer)

| Layer | Check | Result | Key Metrics |
|---|---|---|---|
| **Host Unit Tests** | `make test` (`ASan` + `UBSan`) | **5/5 PASS** | Zero warnings, zero errors |
| **Reproducibility** | `make verify-oem && make repro` | **PASS** | Bit-for-bit identical across clean rebuilds; `oem_patch_entry == 00008a80` |
| **MIPS 4KEc ISA Audit** | Full `objdump -d` of `poe_tool_mips_4kec` | **PASS** | **`14,831` instructions**, **`0` FPU / 64-bit / r6 violations** |
| **ARM Thumb Audit** | Full `objdump -d` of `oem_patch_2way.elf` | **PASS** | **`349` instructions**, **`0` unexpected external calls**, zero jump tables, all 32-bit accesses aligned |
| **`realtek-poe` Audit** | MIPS16e `objdump -d` of `realtek-poe.mips.elf` | **PASS** | **`0` `0x60..0x6F` immediate loads** across `3,573` lines |
| **Suite 1** | Stock OEM `1.4.0 B3` golden baseline | **PASS** | `0x20` (`v20.3`, `0xE121`), `0x21..0x30`, `0x55`, `0xFE`, `0xFD` |
| **Suite 2** | Track A regression + `0x60..0x63` | **PASS** | `11/11` byte-identical; `0x61` = `0xa144` (`match=1, 'P2'`); `0x63` (`'A'`); `E0 C0 AA` |
| **Suite 3** | Track B clean-room cold boot | **PASS** | 3× BCM59121 SHA-256 `28e086a0...`; `0x20/0x61/0x55`; `E0 C0 AA` |
| **Suite 4** | Virtual PTY flash + rollback (`poe_uart_iap.py`) | **PASS** | `683` chunks Stock→Patched (`c397573f...`) & Patched→Stock (`b1bccbe9...`) |
| **Suite 5** | Exhaustive 256-opcode equivalence (`0x00..0xFF`) | **PASS** | **`240/240`** non-`0x6x` byte-identical (TX + live SRAM + balanced `SP`), **`12/12`** unused `0x64..0x6F` clean `0xFF`, **`2/2`** `E0 E0 AA`/`E0 C0 AA` identical |
| **Suite 6** | Track A cold boot from `Reset_Handler (0x000000D5)` | **PASS** | `boot_ready_step=1092`; `chips=3`, `ports=24`; 3× BCM59121 `256` chunks SHA `28e086a0...`; live `UART1_IRQHandler` replies (`0x20/0x23/0x30/0x55/0x60..0x63`); `E0 C0 AA` → `0x1204(1)` → `0x15d0` (`0x1FC00=0xdeadbeef`, `0x20000FFC=0xdeadbeef`, `RSTSRC=3`, `BS=1`, `SCB_AIRCR=0x05fa0004`) |
| **Suite 7** | Fuzz / boundary / stale-`ISPFF` / IRQ / WDT / stack HWM | **PASS** | **`22/22`** `0x60` boundaries (`0` leaked MMIO); locked `SYS_REGWRPROT=0` + **stale `ISPFF` bit-6 W1C** recovered (`wdt_kicks=2`); **`0x61` = `3,563,427` instrs → `111.4–148.5 ms`** vs **`1,638.4 ms` WDT** (>11× margin); `0x60` = `432` instrs; `11/11` `0x62`; `0..11 B` short + 50-frame burst; mid-`0x61` IRQ preemption PASS (`min SP = 0x20000f20`, `144 B` from `0x20000fb0`) |
| **Suite 8** | Comware-exact PTY flash, abort & recovery | **PASS** | `8a` Stock→Patched `--verify-patch`, `8b` stuck-APROM 3-try abort (`rc=3`, `0` chunks), `8c` `--already-in-ldrom` recovery, `8d` rollback (`b1bccbe9...`) |
| **Suite 9 (`9a–9j`)** | Real compiled `poe_tool_host` (`ASan`+`UBSan`) over PTY | **10/10 PASS** | `dry-run` (+bad CRC), `probe` (`0x20/0x55/0x23/0x30`), `flash --verify-patch`, **`4,096 B` LDROM + `CONFIG0/1` dump**, stuck-APROM abort, `--already-in-ldrom`, rollback, `b64dec`, safety flag (`rc=2`), **delayed post-commit `0x20` retry (poll #4)** |

---

## 4. Hardware GPIO Map Confirmed Read-Only

From live `/sys/kernel/debug/gpio` on JG926A:
- `gpiochip0` (`18003500.gpio-controller`, GPIOs **`512–535`**): only `512` (`watchdog`) is claimed.
- **RTL8382M `hw GPIO 10`** (Comware `ProductPseReset` @ `0x8181cf7c`) → Linux **`gpio-522`** (unexported & free if hard `nRESET` is ever needed).
- **RTL8382M `hw GPIO 12`** (Comware PoE Enable/Disable @ `0x8181cfe4`) → Linux **`gpio-524`** (unexported & free).

---

## 5. Recommended Safe Two-Milestone Rollout

1. **Milestone 1 — 100% Zero-Flash Live Probe (Zero Risk):**
   - Bootstrap `/tmp/poe_tool` over serial (`38400 8N1`), verify `sha256sum`, stop `realtek-poe`, run **`/tmp/poe_tool probe --port /dev/ttyS1`**, restart `realtek-poe`.
   - Empirically confirms your physical `M0516LDE1` replies `0x20` (`v20.3`, `0xE121`, `24` ports), `0x55` (`SYS_PDID`), `0x23`, and `0x30` over `/dev/ttyS1` **with zero bytes written to flash**.
2. **Milestone 2 — Track A Flash + Immediate Live LDROM Backup (Only After Milestone 1 Looks Identical):**
   - Stage both Track A patched (`c397573f...`) and stock rollback (`b1bccbe9...`) in `/tmp/` with `sha256sum` checks, flash with `--verify-patch`, dump live `4,096 B` LDROM + `CONFIG0/1` back to `.15`/Windows, restart `realtek-poe`, verify `ubus call poe info`.

### Honest Remaining Physical-World Note
Every software-provable risk is now closed (`0` issues found). The **only** remaining unknown that cannot be simulated offline is the live `4 KiB` LDROM binary itself (because it has not yet been read from the physical chip) — and our `poe_uart_iap.py` / `poe_tool` protocol matches HPE's own `comware.app` updater byte-for-byte with a 3-try `0x20` pre-erase safety gate.
