# HPE 1920-24G-PoE+ 370W (JG926A) — Live LDROM `v17.1` REA & End-to-End Health Report

**Date:** 2026-12-26  
**Decompilation Result:** **`36/36` functions decompiled (0 failures)** via REA/Ghidra 12.2 (Evidence ID `ev_8ca89352435c501be64e313584c342142a82176a6aa0d6c231275297ed9024d2`).  
**Live Switch Status:** **HEALTHY** — running Track A patched OEM `1.4.0 B3` (`v20.3`, marker `'A'`, tag `P2.3`), `realtek-poe` PID `4999` stable across repeated polls (`370 W`, 24 PoE+ ports `"Searching"`, zero new `logread` errors).

---

## 1. Live `4 KiB` LDROM `v17.1` Architecture & Findings

- **Source dump:** `backups/poe_firmware/jg926a_poe_m0516lde1_ldrom_4k.bin` (`4,096 B`, `4,044 B` used `0x0000..0x0FCB`, SHA-256 `f327f893bf991983e1b65b2e02fd8d3079f9e71edc68524c4d650941c395607e`).
- **Wrapped ELF:** `analysis/poe_m0516lde1_ldrom.elf` (ARM Cortex-M0 Thumb, VMA `0x00000000`, `Initial_SP=0x20000728`, `Reset_Handler=0x000000D5`, byte-exact roundtrip verified).
- **Decompiled tree:** `/home/zero/rea-projects/jg926a/analysis/poe_m0516lde1_ldrom_decomp/functions/` (`36/36` functions).

### 1.1 Key Function Map
| Address | Role |
|---|---|
| `0x00d4` | `entry` — unlocks `SYS_REGWRPROT`, disables/configures base clock (`0x50000380`), calls scatterload `0x015c` → `main` (`0x0d90`) |
| `0x0d90` | `main()` — boot decision engine, `CONFIG0` enforcement, APROM erase/write/commit loop |
| `0x0270` / `0x02c0` / `0x0318` | FMC ISP helpers: `ErasePage(addr)`, `ReadWord(addr, *out)`, `WriteWord(addr, val)` |
| `0x036c` | `WriteCONFIG0(val)` — erases `0x300000` and programs updated `CONFIG0` |
| `0x073c` | `EraseAPROM(mode, start, end)` — when `mode == 1`, overrides `start = 0, end = 0xA000` (**erases all `80 × 512 B` pages = `40,960 B`**) |
| `0x0b74` | `VerifyAPROM_CRC16(pages)` — exact **`CRC-16/BUYPASS`** (poly `0x8005`, init `0x0000`, augmented 16 zero bits) over `pages × 512 B` minus last 2 bytes vs BE16 trailer |
| `0x0180` / `0x0b20` | `WriteChunk(base, buf, len)` — writes `(len - 2)` bytes as 32-bit LE words to `APROM + ((buf[2] << 8) | buf[3])` |
| `0x0988` / `0x07b8` | `UART1` (`P1.2/P1.3`, `19200 8N1`, `0x4b00`) init & `THRE_IEN` TX kick (selected when `P2.7 == 1`) |
| `0x0898` | `LDROM_RX_Dispatch()` — handles `0x09`, `E0 C0`, `E0 80`, `E0 40`, and default `0xAF` status reply |

### 1.2 Why `CBS=01` Makes the PoE MCU Permanently Brick-Resistant
In `0x0d90.c`:
1. On **every reset / power-on**, LDROM reads `CONFIG0` (`0x300000`). If bit 7 (`CBS`) is set (boot from APROM), LDROM **clears bit 7 (`CBS=01`, boot from LDROM w/ IAP)** and writes it back!
2. Reads persistent flag at `0x1FC00`.
3. **If `*(0x1FC00) != 0xDEADBEEF` AND `VerifyAPROM_CRC16(0x50) == 1` (`80` pages = `40,960 B`):** jumps cleanly into APROM (`v20.3`).
4. **Otherwise:** calls `EraseAPROM(1, 0, 0x8000)` (which erases all `80 × 512 B` pages = `0x0000..0x9FFF`), erases `0x1FC00`, and stays in LDROM IAP mode (`0xAF`) forever until a valid `40,960 B` image is streamed!

### 1.3 Complete LDROM `v17.1` UART1 IAP Protocol (`19200 8N1`)
- **`E0 80 <hi> <lo> <data...>`** (variable length, no frame checksum): writes `<data>` to `APROM + ((hi << 8) | lo)` as 32-bit LE words; replies `0xAF` status frame.
- **`E0 40`** (2 bytes, or 12-byte frame): sets commit flag, erases `0x1FC00`, runs `VerifyAPROM_CRC16(0x40)` and reboots (on reboot, `0x0d90` verifies full `0x50` = `40,960 B` CRC-16/BUYPASS before entering APROM).
- **`E0 C0 ...`** (12-byte frame w/ valid checksum): triggers full `80`-page APROM erase (`0x0000..0x9FFF`) — explains why Pass 1 needed HPE's `18.5 s` wait before chunk 0!
- **`0x09` (12-byte frame w/ valid checksum, undocumented!):** replies `09 00 ... 09` and **exits LDROM / reboots immediately without erasing APROM**.
- **Any other valid 12-byte frame (incl. `0x20`):** replies `af 00 e1 21 01 e1 21 11 01 00 01 c7` (`0xAF`, LDROM `v17.1`, `dev_id=0xE121`).
- **Bad checksum:** replies `fe 00 ...`.

---

## 2. Live JG926A End-to-End Health Verification

### 2.1 System & OpenWrt `realtek-poe` Status
- **System:** `Linux JG926 6.12.122 mips`, uptime `3:16`, load `0.07`, RAM `66.4 MiB` available (`83.1 MiB` free).
- **Stability double-check (5 s apart):** `PID1 = 4999`, `PID2 = 4999`, both polls returned:
  - `"firmware": "v20.3"`, `"budget": 370`, `"consumption": 0`, **24/24** PoE+ ports `"status": "Searching"`.
- **`logread`:** **Zero** new `realtek-poe` or `ttyS1` errors since the Milestone 2 flash (last prior entry was `10:08:29`, over an hour before flashing).
- **`dmesg`:** Clean (only expected route-cleanup lines from when Ethernet was unplugged).

### 2.2 Live Track A 2-Way Deep Verification (`0x60..0x63`)
| Check | Live Output | Expected / Status |
|---|---|---|
| `0x20` | `20 01 02 18 00 e1 21 14 01 01 03 56` | `fw=v20.3`, `dev_id=0xe121`, `ports=24` — **PASS** |
| `0x55` | `55 02 00 30 00 5a 00 03 ff ff ff e1` | `SYS_PDID=0x30005a00` (`M0516LDE`, 3× `BCM59121`) — **PASS** |
| `0x61` | `61 03 00 a1 44 a1 44 01 50 32 03 b4` | Live `CRC-16/BUYPASS = 0xa144`, `match=1`, `tag=P2.3` — **PASS** |
| `0x63` | `63 04 00 03 18 01 02 00 02 e3 41 ab` | `chips=3`, `ports=24`, `mode=0x02`, `limit=2`, `marker=A` — **PASS** |
| `0x60 @ 0x00000000` | `b0 0f 00 20 d5 00 00 00` | **MATCH** `/tmp/oem_patched_2way.bin` (`Initial_SP=0x20000FB0`, `Reset=0x000000D5`) |
| `0x60 @ 0x000014f8` | `3b d0 50 29 3c d0 07 f0` | **MATCH** (exact Track A hook start) |
| `0x60 @ 0x00008a80` | `f0 b5 85 b0 60 29 07 d0` | **MATCH** (exact `oem_patch_entry` prologue) |
| `0x60 @ 0x00009f00` | `35 39 31 32 31 00 00 00` | **MATCH** (`"59121"`) |
| `0x60 @ 0x00009ff8` | `00 00 00 00 00 00 a1 44` | **MATCH** (exact `CRC-16/BUYPASS = 0xa144`) |
| `0x62` (`sel=2, idx=0`) | `62 01 00 00 a0 00 00 00 00 00 a2 a5` | Live SRAM chip0=`0xa0` (`0x20\|0x80`), chip1=`0xa2` (`0x22\|0x80`) — **PASS** |

---

## 3. Updated Tool Regression (Suite 9)
- Re-ran `sim_m0516_round3_poe_tool.py`/poe-firmware-m0516/tools/sim_m0516_round3_poe_tool.py) against rebuilt `poe_tool_host` (`18.5 s` Comware erase wait + `120 ms` chunk delay default, ASan/UBSan active): **`10/10 PASS`** (zero sanitizer errors).
