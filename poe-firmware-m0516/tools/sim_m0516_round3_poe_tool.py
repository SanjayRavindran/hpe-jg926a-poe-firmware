#!/usr/bin/env python3
"""Suite 9: End-to-End PTY Verification of Standalone C11 poe_tool (ASan/UBSan active!).

Tests the REAL compiled build/poe_tool_host against Unicorn InstrumentedM0516:
  9a: dry-run on Stock OEM, Track A Patched, and corrupted-CRC image
  9b: probe (read-only 0x20 + 0x55) against Stock OEM
  9c: flash Stock -> Track A Patched (--verify-patch) — 683 chunks, exact SHA-256, 0x61/0x63 OK
  9d: dump full 4096 B LDROM (0x100000, 512x8B) + 8 B CONFIG0/1 (0x300000) — bit-exact SHA-256!
  9e: negative: stuck APROM refuses E0 C0 AA -> aborts rc=3, 3 retries, 0 chunks streamed
  9f: negative: mid-flash recovery (--already-in-ldrom) -> Stock OEM exact SHA-256
  9g: full rollback Patched -> Stock OEM -> exact SHA-256
  9h: b64dec round-trip on 40 KiB Track A Patched binary -> exact SHA-256
"""

from __future__ import annotations

import base64
import hashlib
import os
import pty
import struct
import subprocess
import sys
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from sim_m0516_hardware import OEM_RAW, PATCHED_RAW  # noqa: E402
from sim_m0516_round2_stress import InstrumentedM0516  # noqa: E402

POE_TOOL = ROOT / "build" / "poe_tool_host"


def run_tool_with_pty(
    args: list[str],
    initial_img: bytes,
    mode_init: str = "app",
    refuse_clear: bool = False,
    ignore_first_verify_polls: int = 0,
) -> tuple[int, str, str, int, bytes, bytes]:
    master_fd, slave_fd = pty.openpty()
    slave_name = os.ttyname(slave_fd)
    sim_ref = InstrumentedM0516(initial_img)
    sim_ref.seed_oem_sram()
    expected_ldrom = bytes(sim_ref.ldrom)
    state = {
        "mode": mode_init,
        "aprom": bytearray(initial_img),
        "done": False,
        "chunks": 0,
        "err": None,
        "verify_ignored": 0,
    }

    def server() -> None:
        buf = bytearray()
        try:
            while not state["done"]:
                try:
                    data = os.read(master_fd, 4096)
                except OSError:
                    break
                if not data:
                    break
                buf.extend(data)
                if state["mode"] in ("app", "verify"):
                    while len(buf) >= 12:
                        frm = bytes(buf[:12])
                        del buf[:12]
                        if frm[0] == 0xE0 and frm[1] == 0xC0 and frm[2] == 0xAA:
                            if not refuse_clear:
                                state["aprom"] = bytearray(b"\xFF" * 40960)
                                state["mode"] = "ldrom"
                                break
                        elif frm[0] in (0x20, 0x23, 0x30, 0x55, 0x60, 0x61, 0x62, 0x63):
                            if state["mode"] == "verify" and frm[0] == 0x20 and state["verify_ignored"] < ignore_first_verify_polls:
                                state["verify_ignored"] += 1
                                continue
                            sim = InstrumentedM0516(bytes(state["aprom"]))
                            sim.seed_oem_sram()
                            os.write(master_fd, sim.call_oem_1490(frm))
                elif state["mode"] == "ldrom":
                    while buf:
                        if len(buf) >= 2 and buf[0] == 0xE0 and buf[1] == 0x40:
                            del buf[:2]
                            state["mode"] = "verify"
                            break
                        if len(buf) >= 4 and buf[0] == 0xE0 and buf[1] == 0x80:
                            off = (buf[2] << 8) | buf[3]
                            want = min(60, 40960 - off)
                            if len(buf) < 4 + want:
                                break
                            state["aprom"][off : off + want] = buf[4 : 4 + want]
                            del buf[: 4 + want]
                            state["chunks"] += 1
                        elif buf[0] != 0xE0:
                            del buf[:1]
                        else:
                            break
        except Exception as exc:
            state["err"] = str(exc)

    t = threading.Thread(target=server, daemon=True)
    t.start()
    try:
        full_args = [str(POE_TOOL), *args]
        full_args = [a.replace("{PORT}", slave_name) for a in full_args]
        proc = subprocess.run(full_args, capture_output=True, text=True, timeout=60)
    finally:
        state["done"] = True
        t.join(timeout=2)
        os.close(master_fd)
        os.close(slave_fd)
    assert state["err"] is None, f"PTY server error: {state['err']}"
    assert "AddressSanitizer" not in proc.stderr and "runtime error:" not in proc.stderr, f"Sanitizer error!\n{proc.stderr}"
    return proc.returncode, proc.stdout, proc.stderr, state["chunks"], bytes(state["aprom"]), expected_ldrom


def main() -> int:
    print("=== SUITE 9: Standalone C11 poe_tool_host (ASan/UBSan) PTY Verification ===")
    oem_bytes = OEM_RAW.read_bytes()
    pat_bytes = PATCHED_RAW.read_bytes()
    oem_sha = hashlib.sha256(oem_bytes).hexdigest()
    pat_sha = hashlib.sha256(pat_bytes).hexdigest()

    # 9a: dry-run (stock, patched, corrupted CRC)
    for label, path, expect_ok in (
        ("stock", OEM_RAW, True),
        ("patched", PATCHED_RAW, True),
    ):
        r = subprocess.run([str(POE_TOOL), "dry-run", str(path)], capture_output=True, text=True)
        assert (r.returncode == 0) == expect_ok and "DRY-RUN OK" in r.stdout, r.stdout + r.stderr
    bad_path = Path("/tmp/poe_bad_crc.bin")
    bad = bytearray(pat_bytes)
    bad[100] ^= 0xFF
    bad_path.write_bytes(bad)
    r = subprocess.run([str(POE_TOOL), "dry-run", str(bad_path)], capture_output=True, text=True)
    assert r.returncode != 0 and "CRC-16/BUYPASS mismatch" in r.stderr, r.stdout + r.stderr
    print("  9a dry-run (stock, patched, bad-CRC reject)   : PASS")

    # 9b: read-only probe against Stock OEM (0x20 + 0x55 + 0x23 + 0x30)
    rc, out, err, _, _, _ = run_tool_with_pty(["probe", "--port", "{PORT}"], oem_bytes)
    assert rc == 0 and "fw=v20.3 dev_id=0xe121 ports=24" in out and "pdid=0x00005164" in out and "port0:" in out, out + err
    print("  9b probe (0x20 + 0x55 + 0x23 + 0x30)          : PASS (fw=v20.3, pdid=0x00005164)")

    # 9c: flash Stock -> Patched (--verify-patch)
    rc, out, err, chunks, got, _ = run_tool_with_pty(
        ["flash", str(PATCHED_RAW), "--port", "{PORT}",
         "--i-understand-this-erases-aprom", "--verify-patch",
         "--chunk-delay-ms", "1", "--step-scale-pct", "2"],
        oem_bytes,
    )
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == pat_sha, f"9c fail rc={rc} chunks={chunks}\n{out}\n{err}"
    assert "LDROM entry confirmed" in out and "Post-commit 0x61 reply" in out and "Post-commit 0x63 reply" in out
    print(f"  9c flash Stock -> Patched (--verify-patch)    : PASS (683 chunks, SHA={pat_sha[:16]}...)")

    # 9d: dump full 4096 B LDROM (0x100000) + 8 B CONFIG0/1 (0x300000)
    ld_out = Path("/tmp/poe_sim_ldrom_dump.bin")
    cfg_out = Path("/tmp/poe_sim_cfg_dump.bin")
    rc, out, err, _, _, exp_ldrom = run_tool_with_pty(
        ["dump", "--port", "{PORT}", "--addr", "0x100000", "--len", "4096", "--out", str(ld_out)],
        pat_bytes,
    )
    assert rc == 0 and ld_out.read_bytes() == exp_ldrom, f"9d LDROM dump fail rc={rc}\n{out}\n{err}"
    ld_sha = hashlib.sha256(exp_ldrom).hexdigest()
    rc, out, err, _, _, _ = run_tool_with_pty(
        ["dump", "--port", "{PORT}", "--addr", "0x300000", "--len", "8", "--out", str(cfg_out)],
        pat_bytes,
    )
    cfg0, cfg1 = struct.unpack("<II", cfg_out.read_bytes())
    assert rc == 0 and cfg0 == 0xFFFFFF7F and cfg1 == 0x0001F000, f"9d CONFIG fail: {cfg0:#x} {cfg1:#x}"
    print(f"  9d dump 4096B LDROM + CONFIG0/1 via 0x60      : PASS (LDROM SHA={ld_sha[:16]}..., CFG=0x{cfg0:08x}/0x{cfg1:08x})")

    # 9e: negative stuck APROM refuses E0 C0 AA
    rc, out, err, chunks, got, _ = run_tool_with_pty(
        ["flash", str(PATCHED_RAW), "--port", "{PORT}",
         "--i-understand-this-erases-aprom",
         "--chunk-delay-ms", "1", "--step-scale-pct", "2"],
        oem_bytes,
        refuse_clear=True,
    )
    assert rc == 3 and chunks == 0 and got == oem_bytes and out.count("APROM still alive") == 3, out + err
    print("  9e negative stuck APROM (3-try abort)         : PASS (rc=3, 0 chunks, APROM intact)")

    # 9f: negative mid-flash abort recovery (--already-in-ldrom)
    corrupt = oem_bytes[:18000] + b"\xFF" * (40960 - 18000)
    rc, out, err, chunks, got, _ = run_tool_with_pty(
        ["flash", str(OEM_RAW), "--port", "{PORT}",
         "--i-understand-this-erases-aprom", "--already-in-ldrom",
         "--chunk-delay-ms", "1", "--step-scale-pct", "2"],
        corrupt,
        mode_init="ldrom",
    )
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == oem_sha, out + err
    print(f"  9f recovery (--already-in-ldrom) -> Stock     : PASS (683 chunks, SHA={oem_sha[:16]}...)")

    # 9g: rollback Patched -> Stock OEM
    rc, out, err, chunks, got, _ = run_tool_with_pty(
        ["flash", str(OEM_RAW), "--port", "{PORT}",
         "--i-understand-this-erases-aprom",
         "--chunk-delay-ms", "1", "--step-scale-pct", "2"],
        pat_bytes,
    )
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == oem_sha, out + err
    print(f"  9g rollback Patched -> Stock OEM              : PASS (683 chunks, SHA={oem_sha[:16]}...)")

    # 9h: b64dec round-trip on 40 KiB Track A Patched binary
    b64_data = base64.encodebytes(pat_bytes)
    dec_out = Path("/tmp/poe_b64_rt.bin")
    r = subprocess.run([str(POE_TOOL), "b64dec", str(dec_out)], input=b64_data, capture_output=True, timeout=10)
    assert r.returncode == 0 and dec_out.read_bytes() == pat_bytes, r.stderr
    assert pat_sha.encode() in r.stdout
    print(f"  9h b64dec round-trip (40,960 B)               : PASS (SHA={pat_sha[:16]}...)")

    # Refuse check without safety flag
    r = subprocess.run([str(POE_TOOL), "flash", str(PATCHED_RAW)], capture_output=True, text=True)
    assert r.returncode == 2
    print("  9i safety-flag refusal (rc=2)                 : PASS")

    # 9j: delayed post-commit boot (silent for 3 polls, answers on poll #4)
    rc, out, err, chunks, got, _ = run_tool_with_pty(
        ["flash", str(PATCHED_RAW), "--port", "{PORT}",
         "--i-understand-this-erases-aprom", "--verify-patch",
         "--chunk-delay-ms", "1", "--step-scale-pct", "2"],
        oem_bytes,
        ignore_first_verify_polls=3,
    )
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == pat_sha, out + err
    assert out.count("not ready") == 3 and "Post-commit 0x61 reply" in out
    print("  9j delayed post-commit 0x20 retry (poll #4)   : PASS (3 retries -> OK, 0x61/0x63 verified)")

    print("\n============================================================")
    print("SUITE 9 PASS: ALL 10/10 poe_tool_host (ASan/UBSan) TESTS PASSED")
    print("============================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
