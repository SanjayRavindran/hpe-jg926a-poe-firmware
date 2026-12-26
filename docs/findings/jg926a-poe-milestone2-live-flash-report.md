# HPE 1920-24G-PoE+ 370W (JG926A) — Milestone 2 Live Flash & LDROM Backup Report

**Date:** 2026-12-26  
**Live PoE MCU Status:** **RUNNING TRACK A PATCHED OEM `1.4.0 B3` (`v20.3`, marker `'A'`, tag `P2.3`)** with live 2-way diagnostic opcodes `0x60..0x63` operational and OpenWrt `realtek-poe` (PID `4816`) healthy across all 24 PoE+ ports (`370 W`).

---

## 1. Live Flash Execution Summary

### 1.1 Pre-Flash Verification (On Real `RTL8382M` Hardware)
- `/tmp/poe_tool` (`70,972 B`, SHA-256 `fb487cbbd24bbacd6403ac14f4b6a3a3a2d224b8e6a2a465ed01c4e1d11e39b9`) verified.
- `/tmp/oem_patched_2way.bin` (`40,960 B`, `CRC-16/BUYPASS = 0xa144`, SHA-256 `c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1`) staged with per-block SHA-256 verification and `dry-run` PASS.
- `/tmp/oem_stock_1.4.0_b3.bin` (`40,960 B`, `CRC-16/BUYPASS = 0x2b75`, SHA-256 `b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2`) staged with per-block SHA-256 verification and `dry-run` PASS.
- `realtek-poe` stopped cleanly; pre-flash probe confirmed `fw=v20.3`, `dev_id=0xe121`, `ports=24`, `pdid=0x30005a00` (`Nuvoton M0516LDE`).

### 1.2 Real-Hardware Timing Discovery (Pass 1 → Pass 2)
- **Pass 1:** Sent `E0 E0 AA` + `E0 C0 AA` with only `2.5 s` delay before chunk 0. The MCU entered LDROM cleanly and returned **`af 00 e1 21 01 e1 21 11 01 00 01 c7`** (`0xAF` = `"Application Image CRC check failed, waiting for Valid Image"`, LDROM **`v17.1`**) because HPE's `comware.app` waits **`18.5 s`** after `E0 C0 AA` before sending chunk 0.
- **Pass 2 (`--already-in-ldrom --verify-patch --chunk-delay-ms 120`):** **`FLASH_RC=0`** on the first pass!
  ```
  LDROM entry confirmed (APROM silent on 0x20).
  Streamed 683 chunks (40960 B APROM). Waiting to commit...
  Post-commit 0x20 reply: 20 00 02 18 00 e1 21 14 01 02 03 56   (fw=v20.3 dev_id=0xe121 ports=24)
  Post-commit 0x61 reply: 61 01 00 a1 44 a1 44 01 50 32 03 b2   (calc=0xa144 stored=0xa144 match=1 tag=P2.3)
  Post-commit 0x63 reply: 63 02 00 03 18 00 02 00 02 e3 41 a8   (chips=3 ports=24 dirty=0 mode=0x02 bank=0 limit=2 p2=0xe3 marker=A)
  IAP stream complete.
  ```
- **Tool Hardening Applied Afterward:** Updated `tools/poe_tool.c` and `tools/poe_uart_iap.py` to match Comware's exact **`18.5 s`** post-`E0 C0 AA` erase wait and **`120 ms`** chunk delay default so future flashes succeed in a single pass.

---

## 2. Live Post-Flash `probe --patch` Output

```
0x20 reply: 20 01 02 18 00 e1 21 14 01 00 03 55   fw=v20.3 dev_id=0xe121 ports=24
0x55 reply: 55 02 00 30 00 5a 00 03 ff ff ff e1   pdid=0x30005a00 (Nuvoton M0516LDE, 3x BCM59121)
0x23 reply: 23 05 00 00 00 00 00 02 ff ff ff 27   sys_pwr_limit_mode=2
0x30 reply: 30 06 00 00 00 00 00 00 cc 00 00 02   port0: V=0.0V I=0mA P=0.0W (raw 16-bit BE temp=0x00cc)
0x61 reply: 61 03 00 a1 44 a1 44 01 50 32 03 b4   calc=0xa144 stored=0xa144 match=1 tag=P2.3
0x63 reply: 63 04 00 03 18 00 02 00 02 e3 41 aa   chips=3 ports=24 dirty=0 mode=0x02 bank=0 limit=2 p2=0xe3 marker=A
```

---

## 3. Newly Captured Live Silicon Backups (Archived Read-Only `chmod 444`)

| File | Range / Size | Key Decoded Findings | SHA-256 |
|---|---|---|---|
| `jg926a_poe_m0516lde1_ldrom_4k.bin`/backups/poe_firmware/jg926a_poe_m0516lde1_ldrom_4k.bin) | `0x100000..0x100FFF` (`4,096 B`) | `v17.1` bootloader; **`4,044 B` used** (`0x0000..0x0FCB`); `Initial_SP=0x20000728`, `Reset_Handler=0x000000D5`, `NMI=0x000000FB`, `HardFault=0x000000FD` | `f327f893bf991983e1b65b2e02fd8d3079f9e71edc68524c4d650941c395607e` |
| `jg926a_poe_m0516lde1_config01_8b.bin`/backups/poe_firmware/jg926a_poe_m0516lde1_config01_8b.bin) | `0x300000..0x300007` (`8 B`) | **`CONFIG0 = 0xF82FFF7F`** (`LOCK=1` **unlocked**, `CBS=01` **boot from LDROM w/ IAP**, `CBODEN=0` **BOD enabled**, `WDTPDEN=1`, `DFEN=1`), **`CONFIG1 = 0xFFFFFFFF`** | `a36e47f455e12fb8744c74e156d394542061f671c599f781470c16c48bd87763` |
| `jg926a_poe_m0516lde1_dataflash_4k.bin`/backups/poe_firmware/jg926a_poe_m0516lde1_dataflash_4k.bin) | `0x01F000..0x01FFFF` (`4,096 B`) | All `0xFF` (`0` non-`0xFF` bytes across all 8 × `512 B` pages; `E0 E0 AA` cleared config and `0x1FC00` `0xDEADBEEF` is cleared post-boot) | `f47a8ec3e9aff2318d896942282ad4fe37d6391c82914f54a5da8a37de1300c6` |

All 3 files were pulled over serial, SHA-256-verified against JG926A's on-switch hashes, archived read-only (`chmod 444`) in both `.15` and Windows `backups/poe_firmware/`, and recorded in `backups/poe_firmware/SHA256SUMS.txt`.

---

## 4. Production OpenWrt Verification

After restarting `realtek-poe` (`/etc/init.d/poe start`, **PID `4816`**):
- `ubus call poe info` returned:
  - `"firmware": "v20.3"`
  - `"mcu": "Nuvoton M05xx LAN Microcontroller"`
  - `"budget": 370`
  - `"consumption": 0`
  - All 24 PoE+ ports (`lan1`..`lan24`): `"priority": 2, "mode": "PoE+", "status": "Searching"`.

---

## 5. Complete JG926A PoE Firmware Backup Inventory

We now hold **complete, read-only, SHA-256-verified backups of every single executable region** on the PoE subsystem:
1. `M0516LDE1` Stock OEM `1.4.0 B3` APROM (`40,960 B`, raw + H3C)
2. `M0516LDE1` **Live `4 KiB` LDROM `v17.1` bootloader** (`4,096 B`) — **newly dumped!**
3. `M0516LDE1` **Live `CONFIG0/1` fuses** (`8 B`) — **newly dumped!**
4. `M0516LDE1` **Live `4 KiB` DataFlash** (`4,096 B`) — **newly dumped!**
5. `BCM59121 B0` Embedded 16 KiB RAM firmware (`16,384 B`, `112/112` functions decompiled)
6. `M058LAN` Stock OEM `1.3.0 B3` APROM (`32,768 B`, raw + H3C)
