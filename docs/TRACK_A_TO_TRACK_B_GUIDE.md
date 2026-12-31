# JG926A PoE+ Firmware Guide: Track A First → Then Track B

> **CAUTION:** Proceed at your own risk. The JG926A PoE+ daughterboard drives up to **`370 W` at `~53 V` DC**. Always complete **Track A** and capture your own full MCU backups (`LDROM`, `CONFIG0/1`, `DataFlash`) **before** flashing **Track B**.

---

## 0. Prerequisites & Local Blob Extraction

1. **Build host (Linux recommended):**
   - `arm-none-eabi-gcc` (C23 support, e.g., GCC 13/14)
   - `gcc` (host C23 with ASan/UBSan)
   - `python3` + `unicorn` + `pyserial` (for offline simulation suites)
   - OpenWrt `realtek/rtl838x` MIPS cross-compiler (`mips-openwrt-linux-musl-gcc`) to cross-build `poe_tool_mips_4kec`
2. **Switch running OpenWrt** with `realtek-poe` on `/dev/ttyS1` (see companion repo [hpe-jg926a-uboot](https://github.com/SanjayRavindran/hpe-jg926a-uboot)).
3. **Your own stock HPE JG926A PoE firmware** (`1.4.0 B3`, `40,960 B` raw APROM, `CRC-16/BUYPASS = 0x2b75`, `SHA-256 = b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2`) placed locally at `backups/poe_firmware/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin`.
4. **Extract the Broadcom `BCM59121 B0` RAM payload locally** (never committed to GitHub):
   ```sh
   cd poe-firmware-m0516
   python3 tools/extract_bcm59121_blob.py ../backups/poe_firmware/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin
   # Produces blobs/bcm59121_b0_payload_15872.bin (CRC-16/BUYPASS = 0x402C)
   ```

---

## Phase 1 — Track A First (Diagnostic Overlay + Full MCU Backup)

Track A keeps Stock OEM `1.4.0 B3` **100% unchanged** in behavior and only inserts `788 B` of read-only diagnostic opcodes (`0x60..0x63`) in unused APROM (`0x8A80`).

### 1.1 Build & Verify Offline
```sh
cd poe-firmware-m0516
make patch-oem poe-tool
# Cross-compile static MIPS 4KEc flasher if MIPS_CC isn't in PATH:
make poe-tool MIPS_CC=/path/to/mips-openwrt-linux-musl-gcc

# Run offline Unicorn & PTY simulations (Suites 1, 2, 4, 9):
SIM_PYTHON=python3 python3 tools/sim_m0516_hardware.py
SIM_PYTHON=python3 python3 tools/sim_m0516_round3_poe_tool.py
```

### 1.2 Stage on the Switch & Dry-Run
Note: OpenWrt Dropbear requires `scp -O` (legacy SCP).
```sh
scp -O build/poe_tool_mips_4kec \
       build/oem_1.4.0_b3_patched_2way_raw_40k.bin \
       ../backups/poe_firmware/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin \
       root@192.168.1.20:/tmp/

ssh root@192.168.1.20 '
  chmod +x /tmp/poe_tool_mips_4kec
  /tmp/poe_tool_mips_4kec dry-run /tmp/oem_1.4.0_b3_patched_2way_raw_40k.bin
'
```
Expected: `CRC-16/BUYPASS : 0xa144 (VALID)`, `DRY-RUN OK`.

### 1.3 Stop `realtek-poe`, Baseline Probe, and Flash Track A
```sh
ssh root@192.168.1.20 '
  /etc/init.d/poe stop
  sleep 2
  /tmp/poe_tool_mips_4kec probe --port /dev/ttyS1
  /tmp/poe_tool_mips_4kec flash /tmp/oem_1.4.0_b3_patched_2way_raw_40k.bin \
    --port /dev/ttyS1 --verify-patch --i-understand-this-erases-aprom
'
```
Expected (~2 minutes): `LDROM entry confirmed`, `683 chunks (40960 B APROM)`, `0x61` `match=1 tag=P2.3`, `0x63` `chips=3 ports=24 marker=A`.

### 1.4 Dump Your Unique Silicon Backups (MANDATORY Before Track B!)
```sh
ssh root@192.168.1.20 '
  /tmp/poe_tool_mips_4kec dump --port /dev/ttyS1 --addr 0x00100000 --len 4096 --out /tmp/ldrom_4k.bin
  /tmp/poe_tool_mips_4kec dump --port /dev/ttyS1 --addr 0x00300000 --len 8    --out /tmp/config01_8b.bin
  /tmp/poe_tool_mips_4kec dump --port /dev/ttyS1 --addr 0x0001F000 --len 4096 --out /tmp/dataflash_4k.bin
'
scp -O root@192.168.1.20:/tmp/ldrom_4k.bin \
       root@192.168.1.20:/tmp/config01_8b.bin \
       root@192.168.1.20:/tmp/dataflash_4k.bin \
       ../backups/poe_firmware/
```
Verify `CONFIG0 = 0xF82FFF7F` (`CBS=01`, boot from `LDROM v17.1` with IAP). Restart `realtek-poe` (`/etc/init.d/poe start`) and verify all 24 ports (`ubus call poe info`) before moving to Phase 2.

---

## Phase 2 — Track B (Full Clean-Room C23 Firmware)

### 2.1 Build & Run Full Offline Verification Matrix
For the zero-proprietary-byte clean-room triplet (`BCM_FW=clean`, recommended):
```sh
make -C bcm59121-firmware clean all test repro
cd poe-firmware-m0516
make BCM_FW=clean clean all patch-oem test repro poe-tool
# Or with locally extracted OEM BCM59121 payload (BCM_FW=oem):
# make BCM_FW=oem clean all patch-oem test verify-oem repro poe-tool
python3 tools/sim_m0516_hardware.py
python3 tools/sim_m0516_round3_poe_tool.py
python3 tools/sim_m0516_round5_live_replay.py
python3 tools/sim_m0516_round6_boot_to_shutdown.py
python3 tools/sim_m0516_round7_uart1_survivability.py
```
Confirm:
- `make test`: `6/6 PASS (ASan/UBSan clean)` (`bcm59121-firmware`: `12/12 PASS`)
- `make repro`: bit-for-bit identical across double clean rebuild (`BCM_FW=clean` `CRC=0x5fda`, `BCM_FW=oem` `CRC=0xdc20`)
- Suites 1–4, 9, 10, 11 (`7/7`), and 12 (`10/10` UART1 survivability) all PASS.

### 2.2 Stage & Flash Track B (Keep Track A Staged as Instant Rollback!)
```sh
scp -O build/poe_tool_mips_4kec \
       build/m0516lde1_poe_raw_40k.bin \
       build/oem_1.4.0_b3_patched_2way_raw_40k.bin \
       root@192.168.1.20:/tmp/

ssh root@192.168.1.20 '
  chmod +x /tmp/poe_tool_mips_4kec
  /tmp/poe_tool_mips_4kec dry-run /tmp/m0516lde1_poe_raw_40k.bin
  /etc/init.d/poe stop
  sleep 2
  /tmp/poe_tool_mips_4kec flash /tmp/m0516lde1_poe_raw_40k.bin \
    --port /dev/ttyS1 --verify-patch --i-understand-this-erases-aprom
'
```
Expected: `CRC-16/BUYPASS=0x5fda` (`BCM_FW=clean`) or `0xdc20` (`BCM_FW=oem`), `683 chunks`, `0x61` `tag=CR.3 match=1`, `0x63` `i2c_err=0 bcm_reload=1 chips=3`.

### 2.3 Run Full Live Hardware Diagnostic
```sh
ssh root@192.168.1.20 '/tmp/poe_tool_mips_4kec diag --port /dev/ttyS1 --burst 50'
```
Confirm:
- `0x40 chip: 40 04 00 20 22 24 ...` (all 3 `BCM59121 B0` chips)
- `i2c_err 0->0`, `bcm_reload 1->1`, monotonic `uptime`
- `CONFIG0/1 = 0xf82fff7f / 0xffffffff`, `IAP_FLAG = 0xffffffff`
- `0xFE` bad-checksum, `0xFD` short-frame, `0x20` recovery, and `50x2` burst: **0 errors**
- `=== DIAG PASS (0 failures) ===`

### 2.4 Restart `realtek-poe`, Verify Zero Warnings, and Install LuCI UI
```sh
ssh root@192.168.1.20 '
  /etc/init.d/poe start
  sleep 10
  ubus call poe info
  ubus call poe debug
  logread | grep -iE "realtek-poe|poe-verify" | tail -n 20
'
```
To install the native OpenWrt `25.12.7` LuCI PoE UI and boot self-heal script, follow [`../luci-app-poe/README.md`](../luci-app-poe/README.md). Clean staged files from `/tmp/` when done.

---

## Emergency Rollback & LDROM Recovery

`LDROM v17.1` enforces `CONFIG0` (`CBS=01`) on every reset and validates `CRC-16/BUYPASS` across the full `40,960 B` APROM before jumping—making the MCU virtually unbrickable over UART1.

- **Rollback to Track A (`CRC=0xa144`):**
  ```sh
  /etc/init.d/poe stop
  /tmp/poe_tool_mips_4kec flash /tmp/oem_1.4.0_b3_patched_2way_raw_40k.bin \
    --port /dev/ttyS1 --verify-patch --i-understand-this-erases-aprom
  /etc/init.d/poe start
  ```
- **Rollback to Stock OEM (`CRC=0x2b75`):**
  ```sh
  /etc/init.d/poe stop
  /tmp/poe_tool_mips_4kec flash /tmp/jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin \
    --port /dev/ttyS1 --i-understand-this-erases-aprom
  /etc/init.d/poe start
  ```
- **Interrupted mid-flash (stuck in LDROM IAP):** Pass `--already-in-ldrom`:
  ```sh
  /tmp/poe_tool_mips_4kec flash /tmp/oem_1.4.0_b3_patched_2way_raw_40k.bin \
    --port /dev/ttyS1 --already-in-ldrom --i-understand-this-erases-aprom
  ```
