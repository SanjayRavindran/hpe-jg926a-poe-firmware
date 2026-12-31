# `luci-app-poe` — Native LuCI PoE Integration for HPE JG926A

Lightweight, zero-modification OpenWrt `25.12.7` LuCI integration backed by `realtek-poe` (`ubus` object `poe`: `info`, `debug`, `manage`, `reload`) and UCI `/etc/config/poe`, plus a permanent boot-time metadata self-heal verifier.

## Why a Custom LuCI App?
- OpenWrt `25.12` does **not** ship an official `luci-app-poe` package for `realtek-poe`.
- Stock `Status → Overview → Ports` (`29_ports.js`) only displays PoE fields from the Linux kernel `ethtool` PSE netlink subsystem (`drivers/net/pse-pd/`), whereas `realtek/rtl838x` switches manage PoE in userspace over `/dev/ttyS1`.

## Files & Target Paths
| File | Target on `192.168.1.20` | Mode | Purpose |
|---|---|---|---|
| `usr/share/rpcd/acl.d/luci-app-poe.json` | `/usr/share/rpcd/acl.d/luci-app-poe.json` | `0644` | `rpcd` ACL: read `poe.{info,debug}` & UCI `poe`; write `poe.{manage,reload}` & UCI `poe` |
| `usr/share/luci/menu.d/luci-app-poe.json` | `/usr/share/luci/menu.d/luci-app-poe.json` | `0644` | Registers **Network → PoE** (`Status` & `Configuration` tabs) |
| `www/luci-static/resources/view/status/include/28_poe.js` | `/www/luci-static/resources/view/status/include/28_poe.js` | `0644` | **Status → Overview** widget: controller/FW/ID, budget bar, port counts, active badges |
| `www/luci-static/resources/view/poe/status.js` | `/www/luci-static/resources/view/poe/status.js` | `0644` | **Network → PoE → Status**: 5 s live `lan1`–`lan24` table, `Auto (up to 30.0 W)` class limit display, Enable/Disable, 2 s Power Cycle, Reload PoE |
| `www/luci-static/resources/view/poe/config.js` | `/www/luci-static/resources/view/poe/config.js` | `0644` | **Network → PoE → Configuration**: global `budget` (`1–370 W`), optional `guard`, per-port `enable`/`poe_plus`/`priority` |
| `usr/libexec/poe-verify.sh` | `/usr/libexec/poe-verify.sh` | `0755` | One-shot boot self-heal (`--boot-delay 15 &` from `/etc/rc.local`): runs `ubus call poe reload` (up to 3 tries) if `realtek-poe-1.3.2` drops port metadata during boot UART burst |

## Notes on Port Count, Limits & Priority Semantics
- Only the **24 copper RJ45 ports (`lan1`–`lan24`)** have PoE hardware (3× `BCM59121 B0`). SFP cages (`lan25`–`lan28`) do not support PoE.
- For class-based `PoE+` ports (`power_limit_type = 1`), `realtek-poe` reports `15.4 W` while idle; `status.js` displays `Auto (up to 30.0 W)` until a PD negotiates Class 4.
- `config.js` writes standard OpenWrt `realtek-poe` UCI priority strings (`Low`, `High`, `Critical`, which `realtek-poe` encodes on UART1 opcode `0x1A` as wire `1=Low`, `2=High`, `3=Critical`); `status.js` displays both string and numeric legacy values cleanly.

## Persistence Across Sysupgrades
All deployed paths are listed in `/etc/sysupgrade.conf`:
```text
/usr/share/rpcd/acl.d/luci-app-poe.json
/usr/share/luci/menu.d/luci-app-poe.json
/www/luci-static/resources/view/status/include/28_poe.js
/www/luci-static/resources/view/poe/
/usr/libexec/poe-verify.sh
```
`/etc/rc.local` invokes `/usr/libexec/poe-verify.sh --boot-delay 15 &` before `exit 0` and is preserved automatically by OpenWrt.

## Deployment / Refresh Cache
After copying files to `/`:
```sh
rm -f /tmp/luci-indexcache*
/etc/init.d/rpcd reload
```
> **Browser Menu Cache**: OpenWrt LuCI caches `/cgi-bin/luci/admin/menu` inside `window.sessionStorage['luci-session-store']`. Open a **new tab** or **log out and back in** so the **Network → PoE** menu appears immediately.

## Verification
```sh
/usr/libexec/poe-verify.sh
ubus call poe info | grep -E 'firmware|budget|consumption|status' | sort | uniq -c
logread | grep -iE 'poe-verify|realtek-poe' | tail -n 10
```

## Clean Uninstall
```sh
rm -rf /usr/share/rpcd/acl.d/luci-app-poe.json \
       /usr/share/luci/menu.d/luci-app-poe.json \
       /www/luci-static/resources/view/status/include/28_poe.js \
       /www/luci-static/resources/view/poe \
       /usr/libexec/poe-verify.sh \
       /tmp/luci-indexcache*
sed -i '/poe-verify\.sh/d' /etc/rc.local /etc/sysupgrade.conf
sed -i '/luci-app-poe\|28_poe\.js\|view\/poe\//d' /etc/sysupgrade.conf
/etc/init.d/rpcd reload
```
