#!/usr/bin/env python3
"""Milestone 2: Stage verified Track A + Stock rollback images into /tmp on JG926A
over .107 /dev/ttyUSB0 (38400 8N1) using fast 24-line heredoc blocks with per-block
SHA-256 verification and automatic retry, then run dry-run, flash Track A with
--verify-patch, dump live 4K LDROM + 8B CONFIG0/1 + 4K DataFlash, and restart realtek-poe.
"""

from __future__ import annotations

import base64
import gzip
import hashlib
import sys
import time
from pathlib import Path

import serial

EXP_TOOL_SHA = "fb487cbbd24bbacd6403ac14f4b6a3a3a2d224b8e6a2a465ed01c4e1d11e39b9"
EXP_PAT_SHA = "c397573ffcc1db04e447fb783110ff7f32b3058de6ae7f5dd4347a91aabe58a1"
EXP_STK_SHA = "b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2"

ser = serial.Serial("/dev/ttyUSB0", 38400, timeout=0.25, write_timeout=5.0, rtscts=False, dsrdtr=False)
ser.dtr = True
ser.rts = True


def drain(wait_s: float = 0.12) -> None:
    if wait_s > 0:
        time.sleep(wait_s)
    while ser.read(16384):
        pass


def run_cmd(cmd: str, timeout: float = 25.0) -> tuple[str, int]:
    marker = f"__M2_{int(time.time() * 1000) & 0xFFFFF}__"
    needle = f"{marker}:".encode("ascii")
    # Clear any accidental XOFF (0x13) from serial line noise before issuing command
    ser.write(b"\x11")
    ser.flush()
    drain(0.08)
    ser.write(f"{cmd}; echo {marker}:$?\n".encode("ascii"))
    ser.flush()
    buf = bytearray()
    t0 = time.time()
    while time.time() - t0 < timeout:
        c = ser.read(4096)
        if c:
            buf.extend(c)
            if buf.count(needle) >= 2:
                time.sleep(0.10)
                buf.extend(ser.read(4096))
                break
    txt = buf.decode("utf-8", errors="replace")
    rc = -1
    idx = txt.rfind(f"{marker}:")
    if idx >= 0:
        tail = txt[idx + len(marker) + 1 :].splitlines()[0].strip()
        try:
            rc = int(tail)
        except ValueError:
            rc = -1
    return txt, rc


def upload_verified_gz(local_path: str, remote_path: str, exp_sha: str, is_gzip: bool = False) -> None:
    # Check if already present with exact SHA-256
    chk, rc = run_cmd(f"sha256sum {remote_path} 2>/dev/null || true", timeout=10.0)
    if exp_sha in chk:
        print(f"ALREADY STAGED & VERIFIED: {remote_path}", flush=True)
        return

    raw = Path(local_path).read_bytes()
    gz = raw if is_gzip else gzip.compress(raw, compresslevel=9)
    gz_sha = hashlib.sha256(gz).hexdigest()
    b64_raw = base64.b64encode(gz).decode("ascii")
    lines = [b64_raw[i : i + 60] for i in range(0, len(b64_raw), 60)]
    print(f"Staging {remote_path} (gz={len(gz)} B, {len(lines)} lines, gz_sha={gz_sha[:16]}...)...", flush=True)

    run_cmd("rm -f /tmp/u.b64 /tmp/u.gz /tmp/p.b64", timeout=10.0)
    idx = 0
    retries = 0
    blk_sz = 24
    while idx < len(lines):
        blk = lines[idx : idx + blk_sz]
        # Strip newlines when hashing concatenated base64 bytes
        joined_nl = ("\n".join(blk) + "\n").encode("ascii")
        exp_blk_sha = hashlib.sha256(joined_nl).hexdigest()
        ok = False
        for att in range(6):
            drain(0.05)
            ser.write(b"cat > /tmp/p.b64 <<'__BLK__'\n")
            ser.flush()
            got = bytearray()
            t0 = time.time()
            while time.time() - t0 < 2.0:
                c = ser.read(4096)
                if c:
                    got.extend(c)
                    if b"> " in got:
                        break
            if b"> " not in got:
                retries += 1
                ser.write(b"\x11\x03\n__BLK__\n\n")
                ser.flush()
                time.sleep(0.35)
                drain(0.1)
                continue
            for ln in blk:
                ser.write((ln + "\n").encode("ascii"))
                ser.flush()
                time.sleep(0.028)
            time.sleep(0.15)
            ser.read(16384)
            ser.write(b"__BLK__\n")
            ser.flush()
            time.sleep(0.15)
            ser.write(b"\x11")
            ser.flush()
            time.sleep(0.20)
            drain(0.08)
            sc, _ = run_cmd("sha256sum /tmp/p.b64", timeout=10.0)
            if exp_blk_sha in sc:
                ok = True
                break
            retries += 1
            print(f"  block@{idx} att={att + 1} SHA mismatch ({sc.strip()[-80:]!r}), resetting heredoc...", flush=True)
            ser.write(b"\x11\x03\n__BLK__\n\n")
            ser.flush()
            time.sleep(0.35)
            drain(0.1)
        if not ok:
            raise RuntimeError(f"Failed to transfer block@{idx} for {remote_path}")
        while True:
            _, rc_cat = run_cmd("cat /tmp/p.b64 >> /tmp/u.b64", timeout=10.0)
            if rc_cat == 0:
                break
            retries += 1
            print(f"  cat@{idx} rc={rc_cat}, retrying...", flush=True)
        idx += len(blk)
        if idx % 96 == 0 or idx == len(lines):
            print(f"  {idx}/{len(lines)} lines SHA-verified (retries={retries})...", flush=True)

    if is_gzip:
        post = f"ucode -e 'import * as fs from \"fs\"; let d=fs.readfile(\"/tmp/u.b64\"); fs.writefile(\"/tmp/u.gz\", b64dec(replace(d, /\\s+/g, \"\")));' && gunzip -f /tmp/u.gz && mv /tmp/u {remote_path} && chmod +x {remote_path} && rm -f /tmp/u.b64 /tmp/p.b64 && sha256sum {remote_path}"
    else:
        post = f"/tmp/poe_tool b64dec /tmp/u.gz < /tmp/u.b64 && gunzip -f /tmp/u.gz && mv /tmp/u {remote_path} && rm -f /tmp/u.b64 /tmp/p.b64 && sha256sum {remote_path}"
    res, rc = run_cmd(post, timeout=30.0)
    print(res, flush=True)
    if rc != 0 or exp_sha not in res:
        raise RuntimeError(f"Final SHA mismatch for {remote_path} (rc={rc})")


def main() -> int:
    try:
        ser.write(b"\x03\n__BLK__\n\n")
        ser.flush()
        drain(0.3)

        print("=== STEP 1: VERIFY /tmp/poe_tool + STAGE BOTH 40K IMAGES ===", flush=True)
        upload_verified_gz("/tmp/poe_tool_mips_4kec.gz", "/tmp/poe_tool", EXP_TOOL_SHA, is_gzip=True)
        upload_verified_gz("/tmp/oem_patched_2way.bin", "/tmp/oem_patched_2way.bin", EXP_PAT_SHA)
        upload_verified_gz("/tmp/oem_stock_1.4.0_b3.bin", "/tmp/oem_stock_1.4.0_b3.bin", EXP_STK_SHA)

        dr, rc = run_cmd("/tmp/poe_tool dry-run /tmp/oem_patched_2way.bin && /tmp/poe_tool dry-run /tmp/oem_stock_1.4.0_b3.bin", timeout=20.0)
        print(dr, flush=True)
        if rc != 0 or "0xa144" not in dr or "0x2b75" not in dr:
            print("ERROR: dry-run failed!", file=sys.stderr)
            return 2

        print("\n=== STEP 2: STOP realtek-poe, PRE-PROBE, FLASH TRACK A ===", flush=True)
        st_out, _ = run_cmd("/etc/init.d/poe stop; sleep 1; pidof realtek-poe || echo POE_STOPPED", timeout=15.0)
        print(st_out, flush=True)

        pre, rc = run_cmd("/tmp/poe_tool probe --port /dev/ttyS1", timeout=20.0)
        print(pre, flush=True)
        if rc != 0 or "fw=v20.3" not in pre or "pdid=0x30005a00" not in pre:
            print("ABORT: pre-flash probe failed; restarting realtek-poe!", file=sys.stderr)
            print(run_cmd("/etc/init.d/poe start; sleep 3; ubus call poe info", timeout=20.0)[0], flush=True)
            return 3

        print(">>> EXECUTING TRACK A FLASH (timeout 240s, ~90s expected) <<<", flush=True)
        fl, rc = run_cmd(
            "/tmp/poe_tool flash /tmp/oem_patched_2way.bin --port /dev/ttyS1 --i-understand-this-erases-aprom --verify-patch",
            timeout=240.0,
        )
        print(fl, flush=True)
        print(f"FLASH EXIT CODE: {rc}", flush=True)
        if rc != 0:
            if rc == 3:
                print("rc=3 (0 chunks streamed); restarting realtek-poe safely...", flush=True)
                print(run_cmd("/etc/init.d/poe start; sleep 3; ubus call poe info", timeout=20.0)[0], flush=True)
            return 10 + rc

        print("\n=== STEP 3: PROBE --patch + LIVE LDROM / CONFIG0/1 / DATAFLASH DUMPS ===", flush=True)
        pp, rc_pp = run_cmd("/tmp/poe_tool probe --port /dev/ttyS1 --patch", timeout=25.0)
        print(pp, flush=True)
        d1, rc1 = run_cmd("/tmp/poe_tool dump --port /dev/ttyS1 --addr 0x100000 --len 4096 --out /tmp/jg926a_poe_m0516lde1_ldrom_4k.bin", timeout=60.0)
        print(d1, flush=True)
        d2, rc2 = run_cmd("/tmp/poe_tool dump --port /dev/ttyS1 --addr 0x300000 --len 8 --out /tmp/jg926a_poe_m0516lde1_config01_8b.bin && hexdump -C /tmp/jg926a_poe_m0516lde1_config01_8b.bin", timeout=20.0)
        print(d2, flush=True)
        d3, rc3 = run_cmd("/tmp/poe_tool dump --port /dev/ttyS1 --addr 0x1F000 --len 4096 --out /tmp/jg926a_poe_m0516lde1_dataflash_4k.bin", timeout=60.0)
        print(d3, flush=True)
        shas, _ = run_cmd("sha256sum /tmp/jg926a_poe_m0516lde1_*.bin", timeout=15.0)
        print(shas, flush=True)

        print("\n=== STEP 4: RESTART realtek-poe & VERIFY ubus call poe info ===", flush=True)
        up, _ = run_cmd("/etc/init.d/poe start; sleep 5; pidof realtek-poe; ubus call poe info", timeout=25.0)
        print(up, flush=True)

        print(f"\nSUMMARY: rc_probe_patch={rc_pp} rc_ldrom={rc1} rc_cfg={rc2} rc_df={rc3}", flush=True)
        return 0 if (rc_pp == 0 and rc1 == 0 and rc2 == 0 and rc3 == 0) else 20
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
