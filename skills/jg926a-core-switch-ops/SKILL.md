---
name: jg926a-core-switch-ops
description: Operate, recover, upgrade OpenWrt 25.12.7, manage 370W PoE+ & custom LuCI PoE UI, and maintain U-Boot 2026.10 (v3 live / v4 post-audit hardened) on the production HPE 1920-24G-PoE+ 370W (JG926A) core switch (192.168.1.20).
---

# HPE 1920-24G-PoE+ 370W (JG926A) Core Switch Operations

Runbook for operating, upgrading, recovering, and maintaining the production **HPE OfficeConnect 1920-24G-PoE+ 370W (JG926A)** core switch.

> **Production Guardrail**: This switch is the **live core switch** (`192.168.1.20`). Do **NOT** perform experimental flashes, MCU erases, bootloader writes, or disruptive reboots without explicit user approval. Perform all firmware development and testing offline on the build host.

## 1. Identity & Access
- **LAN IP**: `192.168.1.20` (VyOS static DHCP reservation `jg926a`, factory MAC `e8:f7:24:19:ef:a0`, interface `switch.1`)
- **SSH / LuCI**: `root@192.168.1.20` (key auth), `http://192.168.1.20/` and `https://192.168.1.20/`
- **OS**: OpenWrt `25.12.7` (`r33553-be3d18fc70`, Linux `6.12.122`, `apk`, `129` packages)
- **SoC / Memory / Flash**: Realtek `RTL8382M` rev C (MIPS 4KEc BE), 128 MiB DDR3, 32 MiB Macronix `MX25L25635E` SPI-NOR
- **Power control**: Atorch GR2P-WS (`192.168.1.24`) via Home Assistant MCP (`home-assistant:gr2pws_switch`, `gr2pws_status`)
- **Serial console**: Host `192.168.1.107` (`h61`), PL2303 (`067b:2303`) at `38400 8N1` via persistent tmux bridge `jg926a-serial` (`/usr/local/bin/jg926a_serial_bridge.py`, TCP `127.0.0.1:4001`, log `/tmp/jg926a_serial.log`).
  - USB stability fixes on `.107`: `usbcore.autosuspend=-1 usbcore.old_scheme_first=1` in `/etc/default/grub`, `/etc/udev/rules.d/99-usb-serial-stability.rules`, and remote reset helper `/usr/local/bin/usb-serial-reset`.
- **Public GitHub repos**: `https://github.com/SanjayRavindran/hpe-jg926a-poe-firmware` & `https://github.com/SanjayRavindran/hpe-jg926a-uboot`.

## 2. 32 MiB SPI-NOR Map & Protected Zones
| Range | Size | Partition / Content | Safety |
|---|---:|---|---|
| `0x000000..0x04ffff` | 320 KiB | `mtd0` Custom **U-Boot 2026.10** (`v3` `297,263 B` live; `v4` `298,959 B` `54caaf96...` in repo) | Bootloader |
| `0x050000..0x05ffff` | 64 KiB | Persistent U-Boot env (`saveenv`) | Gap |
| `0x060000..0x1cffff` | 1,472 KiB | Erased dead H3C BootWare (`mtd1..mtd5`) | Unused (`0xFF`) |
| `0x2e0000..0x2fffff` | 128 KiB | **Protected VPD** (factory MAC `e8:f7:24:19:ef:a0` @ `0x2e2068`, `crc32 = e65dece8`) | **NEVER TOUCH** |
| `0x300000..0x1feffff` | ~28.9 MiB | `mtd6` `firmware` (`h3c-vfs`: `openwrt-kernel.bin` + squashfs + jffs2 `rootfs_data`) | Sysupgrade/TFTP |
| `0x1ff0000..0x1ffffff` | 64 KiB | `mtd10` `factory` (`crc32 = fb1cdddf`) | **NEVER TOUCH** |

## 3. Custom U-Boot 2026.10 (`v3` Live / `v4` Post-Audit Hardened) Commands & Recovery
- **Boot-loop prevention**: `bootlimit=3`, bootcount SRAM `0xbf00ff80` (survives warm WDT reset), `altbootcmd=run recovery`.
  - **Live `v3` Operational Note**: On live `v3` (`192.168.1.20`), clear `0xbf00ff80` before 4 consecutive warm reboots / `sysupgrade` cycles. Post-audit `v4` (`u-boot-jg926a-rom.bin`, SHA-256 `54caaf96fbc256043f913a5851452da9deaa81a83b31d75caec3e23d519bbe47`) automatically clears `0xbf00ff80..84` in `recovery` and falls back to `h3cboot` when no TFTP server responds, plus sends `EX4B (0xE9)` before SoC reset.
- **Recovery env defaults**: `ipaddr=192.168.1.20` (`v4`; was `192.168.1.102` in `v3`), `serverip=192.168.1.15`, `recovery_file=jg926a-recovery.bin`, `sysupgrade_file=jg926a-sysupgrade.bin`.
- **TFTP commands**: `run tftp_boot` (RAM initramfs), `run tftp_restore` (`v4` validates overlap guard + complete `h3c-vfs` FAT chain + all H3C XMODEM CRCs + inner 7z `CRC32` + JG926A IDs **before** erasing `0x300000`, verifies byte-for-byte, boots).
- Clear bootcount manually: `mw.l 0xbf00ff80 0; mw.l 0xbf00ff84 0`.

## 4. OpenWrt 25.12.7+ Attended Sysupgrade Rules
- **CRITICAL**: Always include ALL **21 default profile packages** + **2 device packages** (`realtek-poe`, `kmod-hwmon-gpiofan`) + user packages (`luci`, `luci-ssl`, `luci-app-attendedsysupgrade`, `luci-app-statistics`, `collectd-mod-sensors`, `owut`, `lm-sensors`).
- Include `defaults` setting `network.lan.proto='dhcp'` so first boot never collides with VyOS `192.168.1.1`.
- **Preserved custom files in `/etc/sysupgrade.conf`**: `luci-app-poe.json` (acl + menu), `28_poe.js`, `poe/`, `/usr/libexec/poe-verify.sh` (`/etc/rc.local` preserved automatically).

## 5. Production PoE+ 370 W Subsystem (`realtek-poe` on `/dev/ttyS1`)
- **Live Silicon**: Nuvoton **`M0516LDE`** (`SYS_PDID = 0x30005A00`) + **3× Broadcom `BCM59121 B0`** (`0x20`/`0x22`/`0x24`, `device_id = 0xE121`).
- **Live MCU Firmware (`192.168.1.20`)**: **Clean-room C23 Round 3.2 (`BCM_FW=clean`, zero proprietary bytes)** — `M0516` `"v20.3"`, **`CRC-16/BUYPASS = 0x565d`**, raw SHA-256 `5d46604ca4381892a79fc64391be107ff802aada700236af973bbec01be65c3e` (**`40,960/40,960 B` live readback verified**), embedding clean-room `BCM59121 B0` **`CRC = 0x76d2`**, tag `CR.3`, `i2c_err=0`, `0x50 --mask 0007` all-3-chip auto-reload **`1 → 4`**, `24/24` live advancing, zero `realtek-poe` warnings.
- **Latest Post-Audit Hardened Repo Builds (Verified Offline, `24/24` Fixes)**:
  - `M0516` (`BCM_FW=clean`): **`CRC = 0x5fda`** (`XMODEM = 0xc377`, SHA-256 `392dc6a3abd286f290e009f9d1a6c68463efaa1575f2234e4d5c3dd50dc48b32`), embedding hardened `BCM59121 B0` **`CRC = 0xfc5b`** (`11,016 B`, `16k` SHA-256 `af17913f...`) — exact `1 kHz` (`51 ms`) 2-event PoE+ timing, `mode_i==3` 12-bit class current, `s[1]|=0x80` high-power latch, `10 s` hysteresis budget recovery, DataFlash `v7`, `>= 512 B` SRAM stack guard.
  - `M0516` (`BCM_FW=oem`): **`CRC = 0xdc20`** (SHA-256 `e2d86ed7...`); Track A (`CRC=0xa144`, `c397573f...`); Stock OEM (`CRC=0x2b75`); `poe_tool_mips_4kec` (`b57354e2...`, `TIOCEXCL`+`flock`).
- **Brick Resistance**: `CONFIG0 = 0xF82FFF7F` (`CBS=01`, LDROM `v17.1` untouched `f327f893...`, `CONFIG1 = 0xFFFFFFFF`). **Never overwrite `LDROM` without an external `Nu-Link` SWD ICP programmer wired and verified.**
- **SoC GPIOs** (Linux `gpiochip0` base `512`): PSE Reset `hw GPIO 10` = **`gpio-522`**; PoE Enable/Disable `hw GPIO 12` = **`gpio-524`**.
- **Ports & Standard**: IEEE **802.3af/at (PoE+)** up to `30 W`/port, `370 W` total across **`lan1`–`lan24`** (`id=1` = `lan24` down to `id=24` = `lan1` in `/etc/board.json`; SFP `lan25`–`lan28` non-PoE).
- **Boot Self-Heal (`/usr/libexec/poe-verify.sh`)**: Launched from `/etc/rc.local` as `/usr/libexec/poe-verify.sh --boot-delay 15 &`. Verifies `24/24` ports via `ubus call poe info/debug`.
- **Health check**:
  ```sh
  ubus call poe info
  ubus call poe debug
  /usr/libexec/poe-verify.sh
  logread | grep -iE 'poe-verify|realtek-poe' | tail -n 20
  sensors
  ```
- Note: OpenWrt PoE init script is **`/etc/init.d/poe`** (not `realtek-poe`). Switch `ash` has no `stty`.

## 6. Hardened Native LuCI PoE UI (`luci-app-poe`)
- **Overview widget**: `http://192.168.1.20/cgi-bin/luci/admin/status/overview` (`28_poe.js` — always visible, retrying fallback row if daemon restarts)
- **Live Status & Controls**: `http://192.168.1.20/cgi-bin/luci/admin/network/poe/status` (`status.js` — 5 s poll with `.catch()` resilience and warning banner during restarts)
- **Configuration**: `http://192.168.1.20/cgi-bin/luci/admin/network/poe/config` (`config.js` — global `budget`/`guard`, per-port `lan1`–`lan24`, `Low`/`High`/`Critical` priority matching `realtek-poe` wire `1/2/3`)
- **Menu cache tip**: After modifying `menu.d`, clear `/tmp/luci-indexcache*`, reload `rpcd`, and open a **new browser tab** to bypass `sessionStorage`.

## 7. Read-Only Backup Inventory (`chmod 444`)
| File | Size | SHA-256 | Notes |
|---|---:|---|---|
| `jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin` | `40,960 B` | `b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2` | Stock OEM APROM (`CRC=0x2b75`) |
| `jg926a_poe_m0516lde1_1.4.0_b3_h3c.bin` | `41,300 B` | `927a85eccd83d0ecbd25ae510b86bb062392d97cfeadfc3a91360610916f4c53` | Stock H3C `SMB PSE APP` (`XMODEM=0xf566`) |
| `jg926a_poe_m058lan_1.3.0_b3_raw_32k.bin` | `32,768 B` | `e1f8bf1bc84bc663cd6e12f121a5735ede6bc929b1c2d165f5fa5a2a03553472` | Alternate SKU OEM (`CRC=0x38ab`) |
| `jg926a_poe_m0516lde1_ldrom_4k.bin` | `4,096 B` | `f327f893bf991983e1b65b2e02fd8d3079f9e71edc68524c4d650941c395607e` | Live silicon LDROM `v17.1` dump |
| `jg926a_poe_m0516lde1_config01_8b.bin` | `8 B` | `a36e47f455e12fb8744c74e156d394542061f671c599f781470c16c48bd87763` | Live `CONFIG0=0xF82FFF7F`, `CONFIG1=0xFFFFFFFF` |
| `jg926a_poe_m0516lde1_dataflash_4k.bin` | `4,096 B` | `f47a8ec3e9aff2318d896942282ad4fe37d6391c82914f54a5da8a37de1300c6` | Live DataFlash dump (all `0xFF`) |

## 8. Related Skill & Key Reports
- Development, Unicorn simulation, Track A patching, clean-room C23 firmware, and LuCI maintenance: see skill **`jg926a-poe-firmware-and-luci`**.
- Full 24-finding U-Boot + PoE audit & remediation report: `analysis/jg926a-audit-and-remediation-report.md` (or `docs/jg926a-audit-and-remediation-report.md`).
- Latest live silicon report: `analysis/jg926a-poe-round3.2-final-live-verification-report.md`.
