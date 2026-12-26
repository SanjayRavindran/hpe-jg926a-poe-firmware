# `luci-app-poe` — Native LuCI PoE Integration for HPE JG926A

Lightweight, zero-modification OpenWrt `25.12.7` LuCI integration backed by `realtek-poe` (`ubus` object `poe`: `info`, `debug`, `manage`, `reload`) and UCI `/etc/config/poe`, plus a permanent boot-time metadata self-heal verifier.

## Files & Target Paths
- `/usr/share/rpcd/acl.d/luci-app-poe.json` (`0644`)
- `/usr/share/luci/menu.d/luci-app-poe.json` (`0644`)
- `/www/luci-static/resources/view/status/include/28_poe.js` (`0644`)
- `/www/luci-static/resources/view/poe/status.js` (`0644`)
- `/www/luci-static/resources/view/poe/config.js` (`0644`)
- `/usr/libexec/poe-verify.sh` (`0755`, invoked from `/etc/rc.local` as `--boot-delay 15 &`)

All 5 custom paths are listed in `/etc/sysupgrade.conf`. After changing `menu.d`, clear `/tmp/luci-indexcache*`, reload `rpcd`, and open a new browser tab (or log out/in) to refresh LuCI's `sessionStorage` menu cache.
