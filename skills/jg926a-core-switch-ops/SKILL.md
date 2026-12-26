---
name: jg926a-core-switch-ops
description: Operate, recover, upgrade OpenWrt 25.12.7, manage 370W PoE+ & custom LuCI PoE UI, and maintain U-Boot 2026.10 v3 on the production HPE 1920-24G-PoE+ 370W (JG926A) core switch (192.168.1.20).
---

# HPE 1920-24G-PoE+ 370W (JG926A) Core Switch Operations

Runbook for operating, upgrading, recovering, and maintaining the production **HPE OfficeConnect 1920-24G-PoE+ 370W (JG926A)** core switch.

> **Production Guardrail**: This switch is the **live core switch** (`192.168.1.20`). Do **NOT** perform experimental flashes, MCU erases, bootloader writes, or disruptive reboots without explicit user approval. Perform all firmware development and testing offline on `.15`.

## 1. Identity & Access
- **LAN IP**: `192.168.1.20` (VyOS static DHCP reservation `jg926a`, factory MAC `e8:f7:24:19:ef:a0`, interface `switch.1`)
- **SSH / LuCI**: `root@192.168.1.20` (key auth), `http://192.168.1.20/` and `https://192.168.1.20/`
- **OS**: OpenWrt `25.12.7` (`r33553-be3d18fc70`, Linux `6.12.122`, `apk`, `129` packages)
- **SoC / Memory / Flash**: Realtek `RTL8382M` rev C (MIPS 4KEc BE), 128 MiB DDR3, 32 MiB Macronix `MX25L25635E` SPI-NOR
- **Power control**: Atorch GR2P-WS (`192.168.1.24`) via Home Assistant MCP (`home-assistant:gr2pws_switch`, `gr2pws_status`)
- **Serial console**: Host `192.168.1.107` (`h61`, reached via `ssh zero@192.168.1.107` from `.15`), PL2303 (`067b:2303`) at `38400 8N1` via persistent tmux bridge `jg926a-serial` (`/usr/local/bin/jg926a_serial_bridge.py`, TCP `127.0.0.1:4001`, log `/tmp/jg926a_serial.log`).
  - USB stability fixes on `.107`: `usbcore.autosuspend=-1 usbcore.old_scheme_first=1` in `/etc/default/grub`, `/etc/udev/rules.d/99-usb-serial-stability.rules`, and remote reset helper `/usr/local/bin/usb-serial-reset`.
- **Build & REA workspace on `.15`**: `/home/zero/rea-projects/jg926a/` and U-Boot tree `/home/zero/u-boot-jg926a/`

## 2. 32 MiB SPI-NOR Map & Protected Zones
| Range | Size | Partition / Content | Safety |
|---|---:|---|---|
| `0x000000..0x04ffff` | 320 KiB | `mtd0` Custom **U-Boot 2026.10 v3** (`297,263 B`) | Bootloader |
| `0x050000..0x05ffff` | 64 KiB | Persistent U-Boot env (`saveenv`) | Gap |
| `0x060000..0x1cffff` | 1,472 KiB | Erased dead H3C BootWare (`mtd1..mtd5`) | Unused (`0xFF`) |
| `0x2e0000..0x2fffff` | 128 KiB | **Protected VPD** (factory MAC `e8:f7:24:19:ef:a0` @ `0x2e2068`, `crc32 = e65dece8`) | **NEVER TOUCH** |
| `0x300000..0x1feffff` | ~28.9 MiB | `mtd6` `firmware` (`h3c-vfs`: `openwrt-kernel.bin` + squashfs + jffs2 `rootfs_data`) | Sysupgrade/TFTP |
| `0x1ff0000..0x1ffffff` | 64 KiB | `mtd10` `factory` (`crc32 = fb1cdddf`) | **NEVER TOUCH** |

## 3. Custom U-Boot 2026.10 v3 Commands & Recovery
- **Boot-loop prevention**: `bootlimit=3`, bootcount SRAM `0xbf00ff80` (survives hardware reset), `altbootcmd=run recovery`.
- **Recovery env defaults**: `ipaddr=192.168.1.102`, `serverip=192.168.1.15`, `recovery_file=jg926a-recovery.bin`, `sysupgrade_file=jg926a-sysupgrade.bin`.
- **TFTP commands** (serve `/home/zero/rea-projects/jg926a/payloads/` on `.15:69`):
  - `run tftp_boot` — boots OpenWrt initramfs (`h3cbootm`) into RAM without flashing.
  - `run tftp_restore` — validates `h3c-vfs` + `openwrt-kernel.bin` + JG926A IDs (`0x3c010501`/`0x00010029`), flashes `0x300000`, verifies byte-for-byte (`h3crestore`), and calls `h3cboot`.
  - Clear bootcount manually: `mw.l 0xbf00ff80 0; mw.l 0xbf00ff84 0`.

## 4. OpenWrt 25.12.7+ Attended Sysupgrade Rules
- **CRITICAL**: Always include ALL **21 default profile packages** + **2 device packages** (`realtek-poe`, `kmod-hwmon-gpiofan`) + user packages (`luci`, `luci-ssl`, `luci-app-attendedsysupgrade`, `luci-app-statistics`, `collectd-mod-sensors`, `owut`, `lm-sensors`). Omitting default packages builds a stripped `2.3M` squashfs missing `uci`, `dropbear`, `logd`, `apk`, and `uhttpd`!
- Include `defaults` setting `network.lan.proto='dhcp'` so first boot never collides with VyOS `192.168.1.1`.
- Verify ASU `manifest` contains `129`+ packages and includes `uci`, `dropbear`, `logd`, `apk-mbedtls`, `uhttpd`, `luci`, `realtek-poe`, `kmod-hwmon-gpiofan` before flashing.
- **Preserved custom files in `/etc/sysupgrade.conf`** (survive sysupgrade automatically):
  - `/usr/share/rpcd/acl.d/luci-app-poe.json`
  - `/usr/share/luci/menu.d/luci-app-poe.json`
  - `/www/luci-static/resources/view/status/include/28_poe.js`
  - `/www/luci-static/resources/view/poe/`
  - `/usr/libexec/poe-verify.sh`
  - *(Note: `/etc/rc.local` is preserved automatically by OpenWrt.)*
- Latest config backup: `.15:/home/zero/rea-projects/jg926a/backups/jg926a-25.12.7-config-backup.tar.gz`.

## 5. Production PoE+ 370 W Subsystem (`realtek-poe` on `/dev/ttyS1`)
- **Live Silicon** (verified via opcode `0x55`): Nuvoton **`M0516LDE`** (`SYS_PDID = 0x30005A00`, 64 KiB APROM / 4 KiB LDROM / 4 KiB SRAM) + **3× Broadcom `BCM59121 B0`** (`device_id = 57633` / `0xE121`).
- **Live MCU Firmware**: **Track B clean-room C23** (`"v20.3"`, `CRC-16/BUYPASS = 0xfe16`, raw SHA-256 `043340468e86daa17ea985abf5221fff9a050e11c4b8ef81c2638b206b51fb5e`, `tag=CR.3`, `chips=3` [`0x20`/`0x22`/`0x24`], `i2c_err_cnt=0`, `bcm_reload_cnt=1`, `CONFIG0/1` untouched `a36e47f4...`, **zero** `realtek-poe` warnings). Track A patched OEM `1.4.0 B3` (`CRC=0xa144`, `c397573f...`) and Stock OEM (`CRC=0x2b75`) remain proven fallbacks.
- **Brick Resistance**: `CONFIG0 = 0xF82FFF7F` (`CBS=01`, boot from LDROM `v17.1` with IAP, `LOCK=1` unlocked, BOD enabled). LDROM `v17.1` re-enforces `CBS=01` on every reset.
- **SoC GPIOs** (from `comware.app` `0x828a83b8`, Linux `gpiochip0` base `512`):
  - PSE Reset (`ProductPseReset`): `hw GPIO 10` = Linux **`gpio-522`** (LOW `2000 ms` → HIGH).
  - PoE Enable/Disable: `hw GPIO 12` = Linux **`gpio-524`**.
- **Ports & Standard**: IEEE **802.3af/at (PoE+)** up to `30 W`/port, `370 W` total across the **24 copper ports `lan1`–`lan24`** (no 802.3bt, no passive PoE, no PoE on SFP cages `lan25`–`lan28`).
- **Port mapping**: Reversed in `/etc/board.json` (`id=1` = `lan24` down to `id=24` = `lan1`). Never overwrite with a 1-port placeholder.
- **Permanent Boot Self-Heal (`/usr/libexec/poe-verify.sh`)**: Launched asynchronously from `/etc/rc.local` as `/usr/libexec/poe-verify.sh --boot-delay 15 &`. Checks all 24 UCI-enabled ports via `ubus call poe info/debug` and runs `ubus call poe reload` (up to 3 attempts, 12 s settle) if `realtek-poe-1.3.2` hits a boot-time UART burst slip (which otherwise leaves metadata like `lan1`/`lan2`/`lan15`/`lan16` blank while `status` stays `Searching`). Logs to `logread -e poe-verify`.
- **Health check**:
  ```sh
  ubus call poe info
  ubus call poe debug
  /usr/libexec/poe-verify.sh
  logread | grep -iE 'poe-verify|realtek-poe' | tail -n 20
  sensors
  ```
- **Budget guard band**: `budget='370'` gives `reported_budget=333` (10% default guard). Optionally set `option guard '7'` in `/etc/config/poe` for ~363 W usable while keeping transient headroom.

## 6. Native LuCI PoE UI (`luci-app-poe`)
Because OpenWrt `25.12.7` has no official `luci-app-poe` package for `realtek-poe` (stock `29_ports.js` only reads kernel `ethtool` PSE drivers), the switch runs an additive 5-file LuCI integration:
- **Overview widget**: `http://192.168.1.20/cgi-bin/luci/admin/status/overview` (`28_poe.js`)
- **Live Status & Controls**: `http://192.168.1.20/cgi-bin/luci/admin/network/poe/status` (`poe/status.js` — 5 s poll, `Auto (up to 30.0 W)` for class-based `PoE+`, Enable/Disable, 2 s Power Cycle, Reload PoE)
- **Configuration**: `http://192.168.1.20/cgi-bin/luci/admin/network/poe/config` (`poe/config.js` — global `budget`/`guard`, per-port `lan1`–`lan24` `enable`/`poe_plus`/`priority`)
- **Menu cache tip**: LuCI caches `/cgi-bin/luci/admin/menu` in browser **`sessionStorage`** (`luci-session-store`). After installing or updating `menu.d` files, open a **new browser tab** or **log out and back in** — `Ctrl+Shift+R` alone does not clear `sessionStorage`.

## 7. Read-Only Backup Inventory (`chmod 444` on `.15` & Windows)
Location: `.15:/home/zero/rea-projects/jg926a/backups/poe_firmware/` (mirrored locally in `backups/poe_firmware/`):
| File | Size | SHA-256 | Notes |
|---|---:|---|---|
| `jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin` | `40,960 B` | `b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2` | Stock OEM APROM (`CRC=0x2b75`) |
| `jg926a_poe_m0516lde1_1.4.0_b3_h3c.bin` | `41,300 B` | `927a85eccd83d0ecbd25ae510b86bb062392d97cfeadfc3a91360610916f4c53` | Stock H3C `SMB PSE APP` (`XMODEM=0xf566`) |
| `jg926a_poe_m058lan_1.3.0_b3_raw_32k.bin` | `32,768 B` | `e1f8bf1bc84bc663cd6e12f121a5735ede6bc929b1c2d165f5fa5a2a03553472` | Alternate SKU OEM (`CRC=0x38ab`) |
| `jg926a_poe_m0516lde1_ldrom_4k.bin` | `4,096 B` | `f327f893bf991983e1b65b2e02fd8d3079f9e71edc68524c4d650941c395607e` | Live silicon LDROM `v17.1` dump |
| `jg926a_poe_m0516lde1_config01_8b.bin` | `8 B` | `a36e47f455e12fb8744c74e156d394542061f671c599f781470c16c48bd87763` | Live `CONFIG0=0xF82FFF7F`, `CONFIG1=0xFFFFFFFF` |
| `jg926a_poe_m0516lde1_dataflash_4k.bin` | `4,096 B` | `f47a8ec3e9aff2318d896942282ad4fe37d6391c82914f54a5da8a37de1300c6` | Live DataFlash dump (all `0xFF`) |

## 8. Related Skill & Reports
- Development, Unicorn simulation, Track A patching, clean-room C23 firmware, and LuCI maintenance: see skill **`jg926a-poe-firmware-and-luci`**.
- Reports (under `analysis/` on `.15` and Windows):
  - `jg926a-bootloader-rea-report.md`
  - `jg926a-poe-firmware-rea-report.md`
  - `jg926a-poe-ldrom-rea-report.md`
  - `jg926a-bcm59121-b0-complete-reference.md`
  - `jg926a-bcm59121-b0-lifecycle-and-quirks.md`
  - `jg926a-bcm59121-b0-live-validation.md`
  - `jg926a-poe-milestone2-live-flash-report.md`
  - `jg926a-poe-round2-verification-report.md` .. `jg926a-poe-round5-milestone1-report.md`
