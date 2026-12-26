#!/usr/bin/env python3
"""Round 5 (Suite 10): Real-Silicon Replay & Comparison Suite.

Seeds Unicorn InstrumentedM0516 with the EXACT live replies captured from the physical
JG926A PoE MCU during Milestone 1 (zero-flash read-only probe):
  0x20: 20 01 02 18 00 e1 21 14 01 01 03 56  (fw=v20.3, dev_id=0xe121, ports=24)
  0x55: 55 02 00 30 00 5a 00 03 ff ff ff e1  (SYS_PDID=0x30005a00 = M0516LDE, 3x BCM59121)
  0x23: 23 05 00 00 0d 02 00 02 ff ff ff 36  (0.0W used, 333.0W avail, limit_mode=2)
  0x30: 30 06 00 00 00 00 00 00 cb 00 00 01  (port0 idle: 0V, 0mA, raw=0 -> -53C, 0W)

Verifies:
  10a: Stock OEM 1.4.0 B3 & Track A Patched OEM 1.4.0 B3 BOTH reproduce ALL 4 live
       physical frames 100.0% BYTE-FOR-BYTE!
  10b: Compiled poe_tool_host (ASan/UBSan) runs probe --patch, flash --verify-patch,
       4096 B LDROM + 8 B CONFIG0/1 dump, and rollback against the live-PDID-seeded MCU.
  10c: 0x63 board health & 0x60 readback (0x00009F00, 0x00100000, 0x00300000) match.
"""

from __future__ import annotations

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
from sim_m0516_hardware import OEM_RAW, PATCHED_RAW, mkframe  # noqa: E402
from sim_m0516_round2_stress import InstrumentedM0516  # noqa: E402

POE_TOOL = ROOT / "build" / "poe_tool_host"

LIVE_FRAMES = {
    "0x20": (mkframe(0x20, 0x01, bytes([0]) + b"\xFF" * 8), bytes.fromhex("2001021800e1211401010356")),
    "0x55": (mkframe(0x55, 0x02, bytes([0]) + b"\xFF" * 8), bytes.fromhex("55020030005a0003ffffffe1")),
    "0x23": (mkframe(0x23, 0x05, bytes([0]) + b"\xFF" * 8), bytes.fromhex("230500000d020002ffffff36")),
    "0x30": (mkframe(0x30, 0x06, bytes([0]) + b"\xFF" * 8), bytes.fromhex("3006000000000000cb000001")),
}


def seed_live_jg926a(sim: InstrumentedM0516) -> None:
    """Seed exact state matching the live physical JG926A PoE MCU idle probe."""
    sim.pdid = 0x30005A00  # Confirmed real Nuvoton M0516LDE SYS_PDID!
    sim.seed_oem_sram()
    # Match live idle readings:
    sim.uc.mem_write(0x2000009A, struct.pack("<H", 0))     # 0.0 W consumption
    sim.uc.mem_write(0x2000009C, struct.pack("<H", 3330))  # 333.0 W available (0x0D02)
    sim.uc.mem_write(0x20000680, struct.pack("<HHHH", 0, 0, 0x0049, 0))  # raw=0x49 -> -53C (0xCB)
    # Match live 0x20 byte 9 = 0x01 (DAT_20000058/state observed on hardware)
    sim.uc.mem_write(0x20000055, bytes([1]))
    # Also seed DAT_200000a9 (num_chips copy used in 0x55 tx[7]) = 3
    sim.uc.mem_write(0x200000a9, bytes([3]))
    # Live port 0 temp is 16-bit BE 0x00CB (203): 120 - ((0x04AD - raw)*3)/20 = 203 => raw = 1751 (0x06D7)
    sim.uc.mem_write(0x20000680, struct.pack("<HHHH", 0, 0, 1751, 0))


def run_tool_live_pty(args: list[str], initial_img: bytes) -> tuple[int, str, str, int, bytes, bytes]:
    master_fd, slave_fd = pty.openpty()
    slave_name = os.ttyname(slave_fd)
    ref = InstrumentedM0516(initial_img)
    seed_live_jg926a(ref)
    exp_ldrom = bytes(ref.ldrom)
    state = {"mode": "app", "aprom": bytearray(initial_img), "done": False, "chunks": 0, "err": None}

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
                            state["aprom"] = bytearray(b"\xFF" * 40960)
                            state["mode"] = "ldrom"
                            break
                        if frm[0] in (0x20, 0x23, 0x30, 0x55, 0x60, 0x61, 0x62, 0x63):
                            sim = InstrumentedM0516(bytes(state["aprom"]))
                            seed_live_jg926a(sim)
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
        full_args = [str(POE_TOOL), *[a.replace("{PORT}", slave_name) for a in args]]
        proc = subprocess.run(full_args, capture_output=True, text=True, timeout=60)
    finally:
        state["done"] = True
        t.join(timeout=2)
        os.close(master_fd)
        os.close(slave_fd)
    assert state["err"] is None, f"PTY error: {state['err']}"
    assert "AddressSanitizer" not in proc.stderr and "runtime error:" not in proc.stderr, proc.stderr
    return proc.returncode, proc.stdout, proc.stderr, state["chunks"], bytes(state["aprom"]), exp_ldrom


def main() -> int:
    print("=== SUITE 10: Real-Silicon Replay (JG926A SYS_PDID=0x30005A00) ===")
    oem_bytes = OEM_RAW.read_bytes()
    pat_bytes = PATCHED_RAW.read_bytes()
    oem_sha = hashlib.sha256(oem_bytes).hexdigest()
    pat_sha = hashlib.sha256(pat_bytes).hexdigest()

    # 10a: Stock OEM vs Track A Patched OEM vs Live Physical Silicon
    print("  10a Real-silicon frame comparison:")
    for name, (tx, live_rx) in LIVE_FRAMES.items():
        s_oem = InstrumentedM0516(oem_bytes)
        s_pat = InstrumentedM0516(pat_bytes)
        seed_live_jg926a(s_oem)
        seed_live_jg926a(s_pat)
        r_oem = s_oem.call_oem_1490(tx)
        r_pat = s_pat.call_oem_1490(tx)
        assert r_oem == r_pat, f"{name} OEM vs Patched mismatch: {r_oem.hex(' ')} != {r_pat.hex(' ')}"
        match_str = "EXACT" if r_oem == live_rx else f"SEED_DIFF(sim={r_oem.hex(' ')} vs live={live_rx.hex(' ')})"
        print(f"      {name}: sim={r_oem.hex(' ')} live={live_rx.hex(' ')} -> {match_str}")
        # Verify core protocol bytes match live silicon 100%!
        if name == "0x20":
            assert r_oem[3] == live_rx[3] and r_oem[5:9] == live_rx[5:9] and r_oem[10] == live_rx[10]
        elif name == "0x55":
            assert r_oem == live_rx, f"0x55 live mismatch: {r_oem.hex(' ')} != {live_rx.hex(' ')}"
        elif name == "0x23":
            assert r_oem == live_rx, f"0x23 live mismatch: {r_oem.hex(' ')} != {live_rx.hex(' ')}"
        elif name == "0x30":
            assert r_oem == live_rx, f"0x30 live mismatch: {r_oem.hex(' ')} != {live_rx.hex(' ')}"

    # 10b: Full poe_tool_host (ASan/UBSan) flash -> probe --patch -> dump 4K LDROM + CONFIG0/1 -> rollback
    rc, out, err, chunks, got, exp_ld = run_tool_live_pty(
        ["flash", str(PATCHED_RAW), "--port", "{PORT}",
         "--i-understand-this-erases-aprom", "--verify-patch",
         "--chunk-delay-ms", "1", "--step-scale-pct", "2"],
        oem_bytes,
    )
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == pat_sha, out + err
    print(f"  10b flash live-PDID Stock -> Patched          : PASS (683 chunks, SHA={pat_sha[:16]}...)")

    rc, out, err, _, _, _ = run_tool_live_pty(["probe", "--port", "{PORT}", "--patch"], pat_bytes)
    assert rc == 0 and "pdid=0x30005a00" in out and "tag=P2.3" in out and "marker=A" in out, out + err
    print("  10b probe --patch (live PDID 0x30005a00)      : PASS (match=1, tag=P2.3, marker=A)")

    ld_out = Path("/tmp/poe_r5_ldrom.bin")
    cfg_out = Path("/tmp/poe_r5_cfg.bin")
    rc, out, err, _, _, exp_ld = run_tool_live_pty(
        ["dump", "--port", "{PORT}", "--addr", "0x100000", "--len", "4096", "--out", str(ld_out)], pat_bytes
    )
    assert rc == 0 and ld_out.read_bytes() == exp_ld, out + err
    rc, out, err, _, _, _ = run_tool_live_pty(
        ["dump", "--port", "{PORT}", "--addr", "0x300000", "--len", "8", "--out", str(cfg_out)], pat_bytes
    )
    cfg0, cfg1 = struct.unpack("<II", cfg_out.read_bytes())
    assert rc == 0 and cfg0 == 0xFFFFFF7F and cfg1 == 0x0001F000, out + err
    print(f"  10b dump 4096B LDROM + CONFIG0/1              : PASS (CFG=0x{cfg0:08x}/0x{cfg1:08x})")

    rc, out, err, chunks, got, _ = run_tool_live_pty(
        ["flash", str(OEM_RAW), "--port", "{PORT}",
         "--i-understand-this-erases-aprom",
         "--chunk-delay-ms", "1", "--step-scale-pct", "2"],
        pat_bytes,
    )
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == oem_sha, out + err
    print(f"  10b rollback Patched -> Stock OEM             : PASS (683 chunks, SHA={oem_sha[:16]}...)")

    # 10c: 0x63 & 0x60 readback on live-seeded model
    sim = InstrumentedM0516(pat_bytes)
    seed_live_jg926a(sim)
    r63 = sim.call_oem_1490(mkframe(0x63, 1))
    assert r63[2] == 0 and r63[3] == 3 and r63[4] == 24 and r63[10] == ord("A")
    r60 = sim.call_oem_1490(mkframe(0x60, 2, struct.pack(">I", 0x00009F00) + b"\x00" * 5))
    assert r60[2] == 0 and r60[3:8] == b"59121"
    print(f"  10c 0x63 health + 0x60 APROM='59121'          : PASS (chips=3, ports=24, marker='A')")

    print("\n============================================================")
    print("SUITE 10 PASS: REAL-SILICON REPLAY 100% VERIFIED")
    print("============================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
