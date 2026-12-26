# HPE 1920-24G-PoE+ 370W (JG926A) — Round 3 Final Pre-Flight Verification Report

**Date:** 2026-12-26  
**Live Switch Status:** **UNMODIFIED** (Ethernet `192.168.1.20` unplugged as planned; serial console live on `.107` `/dev/ttyUSB0` @ `38400 8N1`; **read-only** checks only — zero files written, `realtek-poe` untouched, `/dev/ttyS1` never opened).

---

## 1. Critical Real-World Pre-Flight Catch & Solution

During the read-only serial pre-flight check on JG926A (`OpenWrt 25.12.7`, `Linux JG926 6.12.122 mips`):
- **Finding:** `python3`, `stty`, and `base64` are **not installed** on the switch (`awk`, `printf`, `gzip`/`gunzip`, `sha256sum`, `hexdump`, `dd`, `cmp`, `ubus`, `ucode` **are** installed; `/tmp` has **`58.2 MiB`** free).
- **Solution:** Built a standalone, zero-dependency POSIX C11 binary (`poe_tool.c`/poe-firmware-m0516/tools/poe_tool.c)) cross-compiled specifically for JG926A's `RTL8382M` (`MIPS 4KEc V7.0`, big-endian, soft-float, static musl):
  - Built-in `CRC-16/BUYPASS`, `SHA-256`, `termios B19200 8N1 raw`, and `b64dec` (so once `/tmp/poe_tool` is bootstrapped via BusyBox `awk`/`printf`, all 40 KiB images decode & verify natively with `b64dec` + `sha256sum`).
  - Subcommands: `dry-run`, `probe [--patch]`, `dump`, `flash [--already-in-ldrom] [--verify-patch]`, `b64dec`.

### `poe_tool_mips_4kec` Verification
| Property | Value |
|---|---|
| Compiler | `mips-openwrt-linux-musl-gcc 14.3.0` (`-std=c11 -march=4kec -msoft-float -Os -static -Wall -Wextra -Werror`) |
| `file` / `readelf` | `ELF 32-bit MSB executable, MIPS, MIPS32r2, O32, Soft float, statically linked, stripped` |
| CPU match | `Realtek RTL8382M rev C (6275)`, `MIPS 4KEc V7.0` (`mips1 mips2 mips32r1 mips32r2`) — exact match |
| Size | **`66,808 B`** uncompressed / **`33,881 B`** (`gzip -9`) (~11–13 s raw / ~15 s base64+gzip @ `38400 8N1`) |
| SHA-256 (uncompressed) | `76790b4e33de4134c70ab5bc542f1a5c4b716cc8111a1959da119c1c05637220` |
| SHA-256 (`gzip -9`) | `a3b2209544318f481f9e0a9f3ded0ce56f06530b8d73e3b2f6bbefe071abad60` |

---

## 2. Track A Machine-Code & `realtek-poe` Conflict Audit

- **Hook @ `0x14FE..0x1505`:** `f007 fabf c046 c046` → `bl 0x8a80; nop; nop`.
- **Branch @ `0x156A`:** `d1c8` → `bne 0x14fe` (so `0x20` passes through `oem_patch_entry` → `OEM_2EC8`).
- **`oem_patch_entry` @ `0x8A80..0x8D7F` (`768 B`, `4,480 B` free):**
  - Cleanly pushes/pops `{r4-r7, lr}` and allocates 20 B stack frame (`sub sp, #20` / `add sp, #20`).
  - Zero external `libgcc` calls, zero jump tables, every 32-bit `ldr`/`str` strictly 4-byte aligned (`0x20000174`, `0x20000178`, MMIO, stack).
  - `sys_unlock_and_kick_wdt` (`0x8CF0`): checks `(SYS_REGWRPROT & 1) == 0`, writes `0x59, 0x16, 0x88` to `0x50000100`, writes `(WDT_WTCR & ~0x0Cu) | 1u` to `0x40004000`.
- **`realtek-poe.mips.elf` Opcode Audit (`mips-openwrt-linux-musl-objdump`):** **0** occurrences of `0x60..0x6F` immediate loads across all `3,573` disassembly lines — confirmed zero opcode collision.

---

## 3. Suite 9 Results (`poe_tool_host` with ASan/UBSan Active)

Executed via `sim_m0516_round3_poe_tool.py`/poe-firmware-m0516/tools/sim_m0516_round3_poe_tool.py) over a Linux PTY against Unicorn `InstrumentedM0516` (`21 s` total, **0** ASan/UBSan findings):

| Test | Check | Result |
|---|---|---|
| **9a** | `dry-run` on Stock `1.4.0 B3` (`0x2b75`), Patched (`0x96f7`), and bad-CRC image | **PASS** (bad CRC rejected) |
| **9b** | Read-only `probe` (`0x20` + `0x55`) vs Stock OEM | **PASS** (`fw=v20.3`, `dev_id=0xe121`, `ports=24`, `pdid=0x00005164`) |
| **9c** | `flash` Stock → Track A Patched (`--verify-patch`) | **PASS** (`683` chunks, LDROM `0x20` silence confirmed, `0x61`/`0x63` OK, SHA `6feef6f7f413afed...`) |
| **9d** | `dump` full **`4,096 B` LDROM** (`0x100000`, `512 × 8 B`) + **`8 B` `CONFIG0/1`** (`0x300000`) | **PASS** (bit-exact LDROM SHA `fec183b1999288d3...`, `CONFIG0=0xffffff7f`, `CONFIG1=0x0001f000`) |
| **9e** | Negative: stuck APROM refuses `E0 C0 AA` | **PASS** (`rc=3`, `3` retries, `0` chunks streamed, APROM intact) |
| **9f** | Negative: mid-flash recovery (`--already-in-ldrom`) | **PASS** (`rc=0`, `683` chunks, exact Stock SHA `b1bccbe9f99ac4d3...`) |
| **9g** | Full rollback Patched → Stock OEM | **PASS** (`rc=0`, `683` chunks, exact Stock SHA `b1bccbe9f99ac4d3...`) |
| **9h** | `b64dec` round-trip on `40,960 B` Track A Patched binary | **PASS** (exact SHA `6feef6f7f413afed...`) |
| **9i** | Safety-flag refusal without `--i-understand-this-erases-aprom` | **PASS** (`rc=2`) |

---

## 4. Exact Live Switch State (Read-Only Check)

- **Console:** `.107` `/dev/ttyUSB0` at **`38400 8N1`** (responsive `root@JG926:~#`).
- **Ethernet:** `192.168.1.20` unreachable (unplugged as planned).
- **OpenWrt / PoE:** `Linux JG926 6.12.122`, `ubus call poe info` → `"firmware": "v20.3"`, `"budget": 370`, `"consumption": 0`, all 24 PoE+ ports `"Searching"`.
- **Serial / GPIO:** `/dev/ttyS1` (`crw-rw----`), `gpiochip512` (`18003500.gpio-controller`, base `512`, `ngpio=24` → RTL8382M hw GPIO `10` = `522` if hardware `nRESET` fallback is ever needed), `gpiochip536` (`realtek-aux-mdio:00`, base `536`, `ngpio=37`).

---

## 5. Live Execution Plan (Ready to Run Upon Approval)

1. Bootstrap `/tmp/poe_tool` (`poe_tool_mips_4kec.gz` via BusyBox `awk`/`printf` hex → `gunzip` → `chmod +x` → verify `sha256sum` = `76790b4e...`).
2. Stage **both** `oem_1.4.0_b3_patched_2way_raw_40k.bin` (`6feef6f7...`) and stock rollback `jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin` (`b1bccbe9...`) in `/tmp/` via `poe_tool b64dec` and verify both `sha256sum`s and `poe_tool dry-run`.
3. Stop `realtek-poe` (`/etc/init.d/poe stop`), run read-only `poe_tool probe --port /dev/ttyS1` (confirm live `v20.3` and `PDID`).
4. Flash Track A: `/tmp/poe_tool flash /tmp/oem_1.4.0_b3_patched_2way_raw_40k.bin --port /dev/ttyS1 --i-understand-this-erases-aprom --verify-patch`.
5. Immediately back up the live **`4,096 B` LDROM** (`0x100000`) and **`8 B` `CONFIG0/1`** (`0x300000`) via `poe_tool dump` and pull them back over serial to `.15` + Windows (`backups/poe_firmware/`).
6. Restart `realtek-poe` (`/etc/init.d/poe start`) and verify `ubus call poe info` returns `v20.3`, `370 W`, and all 24 PoE+ ports `"Searching"`.

*(All 9/9 simulation suites — Suites 1–9 — are green. Ready to proceed.)*
