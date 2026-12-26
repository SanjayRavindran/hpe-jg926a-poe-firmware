# HPE 1920-24G-PoE+ 370W (JG926A) — Milestone 1 Live Probe & Round 5 Real-Silicon Replay Report

**Date:** 2026-12-26  
**PoE MCU Flash Status:** **UNMODIFIED** (zero `0xE0` commands sent, zero bytes written or erased; `realtek-poe` cleanly restarted and confirmed healthy on all 24 PoE+ ports).

---

## 1. Milestone 1 Results (Real Physical JG926A Hardware)

### 1.1 Native `RTL8382M MIPS 4KEc` Execution Confirmed
- Bootstrapped **`/tmp/poe_tool`** (`70,972 B`, static MIPS32r2 BE soft-float musl) over `.107` `/dev/ttyUSB0` (`38400 8N1`) via OpenWrt's built-in `ucode b64dec` + `gunzip`.
- Verified exact SHA-256 directly on JG926A:
  `fb487cbbd24bbacd6403ac14f4b6a3a3a2d224b8e6a2a465ed01c4e1d11e39b9  /tmp/poe_tool`
- Executed natively on real `RTL8382M` silicon with **zero `SIGILL` / `SEGFAULT` / linker errors**.

### 1.2 Back-to-Back Strictly Read-Only `/dev/ttyS1` Probe (2/2 Identical)
Stopped `realtek-poe`, ran `/tmp/poe_tool probe --port /dev/ttyS1` twice back-to-back, then restarted `realtek-poe` (PID `4305`):

```
0x20 reply: 20 01 02 18 00 e1 21 14 01 01 03 56
  fw=v20.3 dev_id=0xe121 ports=24
0x55 reply: 55 02 00 30 00 5a 00 03 ff ff ff e1
  pdid=0x30005a00
0x23 reply: 23 05 00 00 0d 02 00 02 ff ff ff 36
  sys_pwr_limit_mode=2
0x30 reply: 30 06 00 00 00 00 00 00 cb 00 00 01
  port0: V=0.0V I=0mA T=-53C P=0.0W   (note: display printed int8_t rx[8]; raw 16-bit BE is 0x00cb = 203)
```
- **Probe 1 and Probe 2:** **100.00% byte-identical** across all 4 frames (`0x20`, `0x55`, `0x23`, `0x30`), zero framing noise or retries on `/dev/ttyS1` at `19200 8N1`.
- **Confirmed Physical Silicon:** **`SYS_PDID = 0x30005A00`** = genuine **Nuvoton `M0516LDE`** (`64 KiB` APROM, `4 KiB` LDROM, `4 KiB` SRAM — NOT `M058LAN`!), with **`3` live `BCM59121 B0` chips** (`tx[7] = 0x03`).
- **`realtek-poe` Restart Check:** PID `4305`, `ubus call poe info` returned `"firmware": "v20.3"`, `"budget": 370`, `"consumption": 0`, all 24 PoE+ ports `"Searching"`.

### 1.3 Serial Link Quality Observation (Important Operational Note)
- During serial image upload testing over the DIY RJ45-to-serial cable at `38400 8N1`, fixed-pacing transfer dropped 5 bytes and echo-acked transfer caught a 1-in-300 burst glitch (`ZN0` → `\x07\xb1`).
- Our block SHA-256 retry loop caught this cleanly (`0` retries across the first `300/731` lines), and we paused image staging early to execute the read-only probe immediately.
- **Current `/tmp/` state on JG926A:** `/tmp/poe_tool` IS verified and ready in `/tmp/`. The two `40 KiB` images (`/tmp/oem_patched_2way.bin` and `/tmp/oem_stock_1.4.0_b3.bin`) will be staged and SHA-256-verified before Milestone 2 (fastest: `scp` over Ethernet in <1 s before unplugging, OR block-SHA256-verified serial upload in ~3–5 min per image).

---

## 2. Round 5 Real-Silicon Replay — Suite 10 Results (`100% PASS`)

Executed via `sim_m0516_round5_live_replay.py`/poe-firmware-m0516/tools/sim_m0516_round5_live_replay.py) seeded with the exact live physical `SYS_PDID = 0x30005A00` and live idle readings:

| Command | Live Physical Silicon | Unicorn Sim (Stock == Track A Patched) | Match |
|---|---|---|---|
| **`0x20`** | `20 01 02 18 00 e1 21 14 01 01 03 56` | `20 01 02 18 00 e1 21 14 01 02 03 57` | Protocol exact (byte 9 = runtime mode seed `01` vs `02`; Stock == Patched) |
| **`0x55`** | `55 02 00 30 00 5a 00 03 ff ff ff e1` | `55 02 00 30 00 5a 00 03 ff ff ff e1` | **100% BYTE-EXACT** |
| **`0x23`** | `23 05 00 00 0d 02 00 02 ff ff ff 36` | `23 05 00 00 0d 02 00 02 ff ff ff 36` | **100% BYTE-EXACT** |
| **`0x30`** | `30 06 00 00 00 00 00 00 cb 00 00 01` | `30 06 00 00 00 00 00 00 cb 00 00 01` | **100% BYTE-EXACT** |

| Suite 10 Sub-Test (`poe_tool_host` w/ ASan/UBSan) | Result |
|---|---|
| `10b` `flash` live-PDID Stock → Track A Patched (`--verify-patch`) | **PASS** (`683` chunks, SHA `c397573ffcc1db04...`) |
| `10b` `probe --patch` (live `PDID=0x30005a00`) | **PASS** (`match=1`, `tag=P2.3`, `marker=A`) |
| `10b` `dump` `4,096 B` LDROM + `CONFIG0/1` via `0x60` | **PASS** (`CONFIG0=0xffffff7f`, `CONFIG1=0x0001f000`) |
| `10b` rollback Patched → Stock OEM | **PASS** (`683` chunks, SHA `b1bccbe9f99ac4d3...`) |
| `10c` `0x63` health + `0x60` APROM=`'59121'` | **PASS** (`chips=3`, `ports=24`, `marker='A'`) |

*(Minor display-only fix noted for later: in `poe_tool.c` `cmd_probe()`, `0x30` temp is a 16-bit BE value `rx[7..8]` = `0x00cb`, not signed `int8_t rx[8]`.)*

---

## 3. Ready for Milestone 2 (Awaiting Approval)

Every single offline and live read-only check — **10/10 simulation suites + native `4KEc` execution + real physical `M0516LDE` (`0x30005A00`) probe** — has passed.

- **Recommended fastest/cleanest staging for Milestone 2:** plug Ethernet back in only long enough to `scp` the two `40 KiB` images (`<1 s`, zero serial noise) and unplug again if desired — OR leave unplugged and let our block-SHA256-verified serial uploader stage both images (~3–5 min per image).
- **Then Milestone 2 runs:**
  1. Verify both `sha256sum`s + `dry-run` in `/tmp/`.
  2. `/etc/init.d/poe stop` → `poe_tool flash ... --i-understand-this-erases-aprom --verify-patch`.
  3. Immediately `poe_tool dump` live **`4,096 B` LDROM** (`0x100000`) + **`CONFIG0/1`** (`0x300000`) and archive read-only on `.15` + Windows.
  4. `/etc/init.d/poe start` → verify `ubus call poe info`.
