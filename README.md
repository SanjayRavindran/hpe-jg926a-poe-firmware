# HPE OfficeConnect 1920-24G-PoE+ 370W (`JG926A`) — Clean-Room C23 PoE+ Firmware, Track A Diagnostics & LuCI UI

> [!CAUTION]
> ## ⚠️ Proceed at Your Own Risk — Electrical (`48 V` / `370 W`) & Bricking Disclaimer
>
> **READ THIS CAREFULLY BEFORE BUILDING OR FLASHING.**
>
> 1. **High-Power PoE+ & Hardware Risk:** The JG926A PoE+ daughterboard drives up to **`370 W` at `~53 V` DC** across 24 copper ports via 3× Broadcom `BCM59121 B0` controllers managed by a Nuvoton `M0516LDE` MCU. Bugs or improper flashing can damage connected Powered Devices (PDs), the PoE daughterboard, or leave the PoE MCU awaiting recovery in LDROM IAP mode. **You assume 100% of the risk** for any hardware damage, bricking, downtime, or data loss. This project is provided **"AS IS" without warranty of any kind** under the [GNU General Public License v3.0](LICENSE) (Sections 15 and 16).
> 2. **Follow Track A First, Then Track B:** Always flash the minimal non-invasive **Track A** diagnostic overlay first, dump your own switch's **unique `4 KiB` LDROM `v17.1`, `8 B` `CONFIG0/1`, and `4 KiB` DataFlash** backups, and **only then** upgrade to **Track B** (see [`docs/TRACK_A_TO_TRACK_B_GUIDE.md`](docs/TRACK_A_TO_TRACK_B_GUIDE.md)).
> 3. **No Proprietary Vendor Binaries Included:** Stock HPE/H3C `M0516` firmware images, `LDROM` dumps, datasheets, and the extracted Broadcom `BCM59121 B0` `15,872 B` RAM payload are **excluded** from this repository. Extract the `BCM59121 B0` payload locally from your own legitimately obtained HPE JG926A `1.4.0 B3` firmware image using [`poe-firmware-m0516/tools/extract_bcm59121_blob.py`](poe-firmware-m0516/tools/extract_bcm59121_blob.py).
> 4. **No Affiliation:** Independent open-source research project; not affiliated with or endorsed by HPE, H3C, Broadcom, Nuvoton, or Realtek.

> [!NOTE]
> ## 🤖 AI / LLM-Assisted Development Disclosure
>
> **Large Language Models (LLMs / AI coding and reverse-engineering assistants, including Google Antigravity)** were used extensively to help analyze Ghidra decompilation output (`M0516LDE`, `LDROM v17.1`, and `112/112` `BCM59121 B0` functions), draft the clean-room C23 firmware, Track A diagnostic overlay, standalone C23 `poe_tool`, Unicorn ARMv6-M simulation suites, LuCI PoE UI, and documentation/agent skills.
>
> All code and builds were **verified under human supervision** across ASan/UBSan unit tests, 12 Unicorn Cortex-M0 hardware-in-the-loop simulation suites, and **live HPE JG926A silicon** (`192.168.1.20`: `CRC=0xfe16`, `chips=3`, `i2c_err=0`, `ok=24/24`, zero `realtek-poe` warnings — see [`docs/findings/jg926a-poe-round6-boot-to-shutdown-report.md`](docs/findings/jg926a-poe-round6-boot-to-shutdown-report.md)). **Always review code and verify checksums yourself before flashing.**

---

## Highlights & New Features

- **Track A — Minimal Non-Invasive Diagnostic Overlay (`CRC-16/BUYPASS = 0xa144`, `788 B` @ `0x8A80`):**
  - Preserves stock OEM `1.4.0 B3` behavior 100% byte-identical (`0x00..0x5F`, `0xE0`).
  - Adds read-only 2-way diagnostic opcodes: `0x60` (safe 8 B memory/flash/`LDROM`/`CONFIG0/1` readback), `0x61` (live APROM CRC check, tag `P2.3`), `0x62` (OEM `BCM59121` RAM table slice), `0x63` (health summary, marker `'A'`).
- **Track B — Clean-Room Bare-Metal C23 (`-std=c23`) Firmware (Live-Proven `CRC-16/BUYPASS = 0xfe16`):**
  - Full OpenWrt `realtek-poe` Broadcom-dialect + OEM opcode parity (`0x00..0x55`, `0x60..0x63`, `0xE0`), including exact Stock OEM per-slot ACKs on 4-port packed commands (`0x11`, `0x15`, `0x1A`, `0x1C`) — **zero `realtek-poe` warnings on live hardware**.
  - **UART1 survivability & zero-boot-loop hardening:** `UART1` initializes immediately after `TMR0` (before FMC/`SPI0`/`I2C0`/`P2.5` reset/probe); hardware `WDT` runs on internal **`10 kHz LIRC`** (`WTRE=1`, `CLK_CLKSEL1=0x3`) so watchdog protection survives a dead `12 MHz HXT` crystal; bounded `UART_FSR` W1C clearing & RX drain; bounded CPU-spin guard in `hal_delay_ms()`; `i2c0_bus_recover()` with WDT kick; 3-try `0x7F` broadcast NACK fast-abort; safe `BOD_IRQHandler`.
  - **Anti-chatter priority shedding:** Latches hardware `shed_masks[]`, revokes power-grant bit `0`, and triggers soft turn-off bit `1` (`0=Low` shed first → `3=Critical` kept last) until explicitly cleared (`0x00`/`0x03`/`0x05`/`0x06`/`0x18`).
  - **CRC-protected dual-page DataFlash persistence:** Full `480 B` per-port config (`0x1F080`), header (`0x1F000`), and `96 B` port map (`0x1F260`) surviving cold power cycles.
  - **Exact `BCM59121 B0` silicon alignment:** `0x26` `71 B` config push (`59 9b 4d <p> <p>`), `0x8B 0x01` trigger, direct `SLA+R` `0x69` `139 B` LE telemetry parser (`0x21=reset_cause`, `0x82=power_bank`, `s[3]&7=status`), non-blocking per-chip reload, `SPI0` `3×8-bit` LED driver (`P1.4` latch, `P0.0` `OE#`), and deterministic reproducible builds (`text=26,384 B`, `data=0 B`, `bss=3,296 B`, `208 B` live stack headroom).
- **Standalone C23 Flasher & Diagnostic Tool (`poe-firmware-m0516/tools/poe_tool.c`):**
  - Zero external deps beyond libc (compiles static musl `MIPS 4KEc` for OpenWrt on the switch!).
  - Subcommands: `dry-run`, `probe [--patch]`, **`diag [--burst 50]`**, `dump`, `flash` (enforcing proven `18.5 s` post-erase wait, `120 ms` chunk pacing, 10-retry post-commit `0x20` poll, Track A+B `--verify-patch`), and `b64dec`.
- **Native OpenWrt `25.12.7` LuCI PoE UI (`luci-app-poe/`):**
  - Overview widget + **Network → PoE → Status / Configuration** tabs + permanent `/usr/libexec/poe-verify.sh` boot self-heal (persisted in `/etc/sysupgrade.conf`).
- **12-Suite Offline Verification Matrix:**
  - Host C23 ASan/UBSan unit tests (`6/6` incl. live `0x69` replay & packed-ACK parity).
  - Full Unicorn ARMv6-M Cortex-M0 HIL simulations (Suites 1–4, 5–8 stress, 9 `poe_tool` PTY, 10 real-silicon replay, 11 boot-to-shutdown with real `LDROM v17.1`, and 12 `10/10` hostile `UART1` survivability & zero-boot-loop audit).

Companion repository for **Mainline U-Boot `v2026.10` (`v3`), CH341A SPI-NOR backup script, and OpenWrt `25.12.7` bootloader docs:**
👉 **[https://github.com/SanjayRavindran/hpe-jg926a-uboot](https://github.com/SanjayRavindran/hpe-jg926a-uboot)**

---

## Step-by-Step Overview: Track A First → Then Track B

👉 **Full walkthrough with exact commands, checksums, backups, and rollback:** [`docs/TRACK_A_TO_TRACK_B_GUIDE.md`](docs/TRACK_A_TO_TRACK_B_GUIDE.md)

1. **Extract the `BCM59121 B0` blob locally** from your own stock JG926A `1.4.0 B3` `40 KiB` image (`poe-firmware-m0516/tools/extract_bcm59121_blob.py`).
2. **Phase 1 — Track A First:** Build `make patch-oem poe-tool`, run offline Unicorn Suites 1–2/4/9, flash Track A (`CRC=0xa144`) over `/dev/ttyS1`, and **dump your own switch's `LDROM v17.1`, `CONFIG0/1`, and `DataFlash`** via `poe_tool dump`.
3. **Phase 2 — Track B:** Build `make all test verify-oem repro`, run offline Unicorn Suites 3/11/12, flash Track B (`CRC=0xfe16`) with `--verify-patch`, run `poe_tool diag --port /dev/ttyS1 --burst 50`, restart `realtek-poe`, verify `ok=24/24` with zero `logread` warnings, and install `luci-app-poe/`.
4. **Rollback anytime:** Keep Track A (`CRC=0xa144`) and Stock OEM (`CRC=0x2b75`) ready; `LDROM v17.1` enforces `CBS=01` on every reset and supports `--already-in-ldrom` recovery.

## Live Verification Snapshot (`192.168.1.20`)

- `0x20`: `fw=v20.3`, `dev_id=0xe121`, `ports=24`
- `0x55`: `SYS_PDID=0x30005a00`
- `0x40`: `20 22 24` (`3× BCM59121 B0`)
- `0x61`: `calc=stored=0xfe16 match=1 tag=CR.3`
- `0x63`: `i2c_err=0`, `bcm_reload=1`, `flags=0x00`, `chips=3`
- `poe_tool diag --burst 50`: **`DIAG PASS (0 failures)`** (`0xFE`, `0xFD`, recovery, 100-frame burst)
- `CONFIG0/1`: `0xf82fff7f / 0xffffffff` (untouched)
- `/usr/libexec/poe-verify.sh`: `ok=24/24 missing=none`, **zero** `realtek-poe` warnings/errors in `logread`

> **Active PD Load Note:** Live testing so far covers idle (`0 W`, 24/24 `Searching`), live port enable/disable, and `100`-frame UART burst stress. Active PoE PD load (`> 0 W`) and front-panel `SPI0` LED bit-order visual verification remain community validation items (offline Unicorn Suite 11 already covers `15 W` delivery, `375 W` shedding, and fault clearing).

## Blob-Free Clean-Room Triplet Build (`BCM_FW=clean`)

All three firmware blobs inside the JG926A PoE+ subsystem now have reproducible ISO C23 clean-room implementations with **zero proprietary vendor bytes**:

- **`untested/poe-ldrom-m0516/`** — `2,160 / 4,096 B` `M0516LDE` `LDROM` UART1 IAP bootloader (`CONFIG1`-preserving, `HIRC` dead-crystal fallback, `7/7` ASan/UBSan + `8/8` Unicorn differential PASS vs real `LDROM v17.1`).
  > **Warning:** Do **not** overwrite live `LDROM` (`0x00100000..0x00100FFF`) without an external SWD programmer (`Nu-Link`) for recovery.
- **`bcm59121-firmware/`** — `10,068 / 15,872 B` Broadcom `BCM59121 B0` RAM firmware (`-36.6%` smaller, `CRC-16/BUYPASS = 0x76d2`, `11/11` ASan/UBSan + **`17/17` head-to-head Unicorn differential & perf benchmark PASS** vs stock `0x402c` + **`24/26` edge-case & coupled 2-MCU closed-loop PASS, 0 BUG / 0 GAP / 0 FAIL**!).
  > **Live Status (Round 3.2 — PRODUCTION LIVE):** **LIVE-VERIFIED on 3× `BCM59121 B0` (`0x20`/`0x22`/`0x24`) on `192.168.1.20`** (`M0516` `BCM_FW=clean` **`CRC=0x565d`**, `40,960/40,960 B` readback verified, `BCM` **`CRC=0x76d2`**, `i2c_err=0`, **all-3-chip `0x50 --mask 0007` auto-reload `1 → 4`**, `24/24` advancing live, `DIAG PASS (0 failures)` on `100×2` burst, `ok=24/24`, live temps `201–202 / 197–198 / 192 °C` [`≤ 1 °C` spread], 3-chip `lan24`/`lan16`/`lan1` toggle OK, hardened LuCI `28_poe.js`/`status.js`, zero `realtek-poe` warnings — see [`docs/findings/jg926a-poe-round3.2-final-live-verification-report.md`](docs/findings/jg926a-poe-round3.2-final-live-verification-report.md)). Active PD load (`> 0 W`) remains to be validated.
- **`poe-firmware-m0516/`** — supports `BCM_FW=oem` (default, live-proven on `192.168.1.20` with `CRC=0xfe16`) or `BCM_FW=clean` with dynamic chunk-255 `CRC-16/BUYPASS` calculation:

```sh
make -C untested/poe-ldrom-m0516 clean all test repro
make -C bcm59121-firmware clean all test repro
make -C poe-firmware-m0516 BCM_FW=clean clean all test poe-tool
```


### Round-2 Head-to-Head `BCM59121 B0` Benchmark (Stock `0x402c` vs Clean C23 `0x1d78`)

| Metric | Stock B0 | Clean C23 | Delta |
|---|---:|---:|---:|
| Code size (bytes) | `15,872` | **`8,572`** | **`-7,300` (`-46.0%`)** |
| `IRQ0` `0x26` write (instr) | `3,347` | **`2,395`** | **`-952` (`-28.4%` faster)** |
| `IRQ0` `0x69` read (instr) | `7,548` | **`5,600`** | **`-1,948` (`-25.8%` faster)** |
| `IRQ2` 8-ch ADC (instr) | `1,527` | **`1,189`** | **`-338` (`-22.1%` faster)** |
| `IRQ3` fault W1C (instr) | `46` | **`41`** | **`-5` (`-10.9%` faster)** |
| `IRQ11` WDT clear (instr) | `4` | **`4`** | **`0` (tied)** |
| Peak stack used (B) | `116` | `228` | `+112` (>2.7 KiB headroom) |
| Stuck OTP busy (`0x4000A004=1`) | Hangs | **Survives** | Strictly better |

## Repository Layout

| Path | Contents |
|---|---|
| [`untested/poe-ldrom-m0516/`](untested/poe-ldrom-m0516/) | Clean-room C23 `4 KiB` `M0516LDE` `LDROM` UART1 IAP bootloader (`2,160 / 4,096 B`, `7/7` host tests, `8/8` Unicorn differential PASS — **offline only; SWD `Nu-Link` required before touching live LDROM**) |
| [`poe-firmware-m0516/`](poe-firmware-m0516/) | Clean-room C23 MCU firmware (`BCM_FW=oem\|clean` + dynamic chunk-255 `CRC-16/BUYPASS`), Track A diagnostic overlay, `poe_tool.c`, extractor, packer, ASan/UBSan tests, and Unicorn HIL simulators |
| [`bcm59121-firmware/`](bcm59121-firmware/) | Clean-room C23 Broadcom `BCM59121 B0` RAM firmware (`8,572 / 15,872 B`, `CRC=0x1d78`, `8/8` host tests, `14/14` head-to-head Unicorn benchmark PASS — **live-verified on 3× `BCM59121 B0` (`0x20`/`0x22`/`0x24`), idle `0 W` + port control + 100-frame burst**) |
| [`luci-app-poe/`](luci-app-poe/) | Native OpenWrt `25.12.7` LuCI PoE integration + `/usr/libexec/poe-verify.sh` boot verifier |
| [`docs/TRACK_A_TO_TRACK_B_GUIDE.md`](docs/TRACK_A_TO_TRACK_B_GUIDE.md) | Complete walkthrough: Track A first → backup → Track B → LuCI → rollback |
| [`docs/findings/`](docs/findings/) | All 13 REA reports (`M0516`, `LDROM v17.1`, `BCM59121 B0` `112/112` functions, gap analysis, Rounds 2–7 & live reports) |
| [`skills/`](skills/) | Operational & firmware development runbook skills for AI coding agents |
| [`LICENSE`](LICENSE) | GNU General Public License v3.0 (`GPL-3.0-or-later`) |

## License

Licensed under the **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)** — see [`LICENSE`](LICENSE). You are free to reuse, modify, and redistribute this code, provided that **any distributed improvements or derivative works are also released as open source under the same GPL-3.0-or-later license**.
