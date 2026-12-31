#!/usr/bin/env python3
"""Bootstrap /tmp/poe_tool + stage Track A patched & stock rollback images in RAM (/tmp) on JG926A
over .107's /dev/ttyUSB0 @ 38400 8N1, run dry-run + STRICTLY READ-ONLY Milestone 1 probe (2x),
and immediately restart realtek-poe.

NEVER sends any 0xE0 command, NEVER writes flash, NEVER erases anything!
"""

from __future__ import annotations

import base64
import hashlib
import os
import sys
import time
from pathlib import Path

import serial  # type: ignore

PORT = os.environ.get("JG926A_SER", "/dev/ttyUSB0")
BAUD = 38400


class SerialShell:
    def __init__(self, port: str = PORT, baud: int = BAUD):
        self.ser = serial.Serial(port, baud, timeout=0.2, write_timeout=5.0)
        self.ser.reset_input_buffer()
        self.ser.reset_output_buffer()

    def close(self) -> None:
        self.ser.close()

    def sync(self) -> None:
        self.ser.write(b"\r\n")
        self.ser.flush()
        time.sleep(0.3)
        self.ser.read(8192)

    def run_cmd(self, cmd: str, timeout: float = 15.0) -> str:
        marker = f"__END_{int(time.time() * 1000) & 0xFFFFF}__"
        line = f"{cmd}; echo {marker}:$?\r\n".encode("ascii")
        self.ser.reset_input_buffer()
        self.ser.write(line)
        self.ser.flush()
        buf = bytearray()
        t0 = time.time()
        needle = f"{marker}:".encode("ascii")
        while time.time() - t0 < timeout:
            chunk = self.ser.read(4096)
            if chunk:
                buf.extend(chunk)
                if buf.count(needle) >= 2:
                    # Wait briefly for trailing status digit + prompt
                    time.sleep(0.08)
                    buf.extend(self.ser.read(4096))
                    break
        return buf.decode("utf-8", errors="replace")

    def stream_raw_lines(self, cmd_start: str, lines: list[str], end_close: str, post_cmd: str, pace_s: float = 0.022) -> str:
        self.ser.reset_input_buffer()
        self.ser.write((cmd_start + "\r\n").encode("ascii"))
        self.ser.flush()
        time.sleep(0.25)
        self.ser.read(4096)
        total = len(lines)
        for idx, ln in enumerate(lines, 1):
            self.ser.write((ln + "\r\n").encode("ascii"))
            self.ser.flush()
            if pace_s > 0:
                time.sleep(pace_s)
            if idx % 100 == 0 or idx == total:
                self.ser.read(16384)
                print(f"  sent {idx}/{total} lines...", flush=True)
        time.sleep(0.2)
        self.ser.write((end_close + "\r\n").encode("ascii"))
        self.ser.flush()
        time.sleep(0.4)
        self.ser.read(16384)
        return self.run_cmd(post_cmd, timeout=25.0)


def main() -> int:
    poe_tool_gz = Path("/tmp/poe_tool_mips_4kec.gz").read_bytes()
    patched_bin = Path("/tmp/oem_patched_2way.bin").read_bytes()
    stock_bin = Path("/tmp/oem_stock_1.4.0_b3.bin").read_bytes()

    exp_tool_sha = "fb487cbbd24bbacd6403ac14f4b6a3a3a2d224b8e6a2a465ed01c4e1d11e39b9"
    exp_gz_sha = hashlib.sha256(poe_tool_gz).hexdigest()
    exp_pat_sha = hashlib.sha256(patched_bin).hexdigest()
    exp_stk_sha = hashlib.sha256(stock_bin).hexdigest()
    print(f"Local hashes:\n  poe_tool.gz={exp_gz_sha}\n  patched    ={exp_pat_sha}\n  stock      ={exp_stk_sha}", flush=True)

    sh = SerialShell()
    try:
        sh.sync()
        print("\n=== 1. CHECK ucode b64dec SUPPORT ===", flush=True)
        chk = sh.run_cmd('ucode -e \'print(b64dec("QUJD"))\' 2>&1')
        print(chk, flush=True)
        use_ucode = "ABC" in chk

        print("\n=== 2. BOOTSTRAP /tmp/poe_tool ===", flush=True)
        if use_ucode:
            b64_lines = base64.encodebytes(poe_tool_gz).decode("ascii").splitlines()
            print(f"Using ucode b64dec ({len(b64_lines)} lines @ 38400 8N1)...", flush=True)
            out = sh.stream_raw_lines(
                "cat > /tmp/pt.b64 <<'EOF'",
                b64_lines,
                "EOF",
                "ucode -e 'import * as fs from \"fs\"; let d=fs.readfile(\"/tmp/pt.b64\"); fs.writefile(\"/tmp/pt.gz\", b64dec(replace(d, /\\s+/g, \"\")));' && gunzip -f /tmp/pt.gz && mv /tmp/pt /tmp/poe_tool && chmod +x /tmp/poe_tool && rm -f /tmp/pt.b64 && sha256sum /tmp/poe_tool",
                pace_s=0.025,
            )
            print(out, flush=True)
        else:
            # Pure POSIX BusyBox printf octal fallback (chunks of 32 bytes -> safe <= 140 chars)
            hex_lines: list[str] = []
            for i in range(0, len(poe_tool_gz), 32):
                chunk = poe_tool_gz[i : i + 32]
                octs = "".join(f"\\{b:03o}" for b in chunk)
                hex_lines.append(f"printf '{octs}'")
            print(f"Using BusyBox printf octal ({len(hex_lines)} lines @ 38400 8N1)...", flush=True)
            out = sh.stream_raw_lines(
                "{",
                hex_lines,
                "} > /tmp/pt.gz",
                "gunzip -f /tmp/pt.gz && mv /tmp/pt /tmp/poe_tool && chmod +x /tmp/poe_tool && sha256sum /tmp/poe_tool",
                pace_s=0.045,
            )
            print(out, flush=True)

        chk_sha = sh.run_cmd("sha256sum /tmp/poe_tool; ls -la /tmp/poe_tool")
        print(chk_sha, flush=True)
        if exp_tool_sha not in chk_sha:
            print("ERROR: /tmp/poe_tool SHA-256 mismatch!", file=sys.stderr)
            return 2

        print("\n=== 3. STAGE PATCHED & STOCK IMAGES VIA NATIVE MIPS /tmp/poe_tool b64dec ===", flush=True)
        for remote_name, data, exp_sha in (
            ("/tmp/oem_patched_2way.bin", patched_bin, exp_pat_sha),
            ("/tmp/oem_stock_1.4.0_b3.bin", stock_bin, exp_stk_sha),
        ):
            b64_lines = base64.encodebytes(data).decode("ascii").splitlines()
            print(f"Uploading {remote_name} ({len(b64_lines)} lines)...", flush=True)
            out = sh.stream_raw_lines(
                "cat > /tmp/img.b64 <<'EOF'",
                b64_lines,
                "EOF",
                f"/tmp/poe_tool b64dec {remote_name} < /tmp/img.b64 && rm -f /tmp/img.b64 && sha256sum {remote_name}",
                pace_s=0.025,
            )
            print(out, flush=True)
            verify = sh.run_cmd(f"sha256sum {remote_name}")
            if exp_sha not in verify:
                print(f"ERROR: {remote_name} SHA-256 mismatch!\n{verify}", file=sys.stderr)
                return 3

        print("\n=== 4. NATIVE BIG-ENDIAN MIPS dry-run CHECK ===", flush=True)
        dr = sh.run_cmd("/tmp/poe_tool dry-run /tmp/oem_patched_2way.bin && /tmp/poe_tool dry-run /tmp/oem_stock_1.4.0_b3.bin", timeout=20.0)
        print(dr, flush=True)
        if "0xa144" not in dr or "0x2b75" not in dr:
            print("ERROR: dry-run CRC mismatch on JG926A!", file=sys.stderr)
            return 4

        print("\n=== 5. MILESTONE 1 STRICTLY READ-ONLY LIVE PROBE (2x) ===", flush=True)
        stop_out = sh.run_cmd("/etc/init.d/poe stop; sleep 1; pidof realtek-poe || echo POE_STOPPED", timeout=15.0)
        print(stop_out, flush=True)
        try:
            p1 = sh.run_cmd("echo '---PROBE_1---'; /tmp/poe_tool probe --port /dev/ttyS1", timeout=20.0)
            print(p1, flush=True)
            p2 = sh.run_cmd("echo '---PROBE_2---'; /tmp/poe_tool probe --port /dev/ttyS1", timeout=20.0)
            print(p2, flush=True)
        finally:
            print("\n=== 6. RESTART realtek-poe & VERIFY ubus call poe info ===", flush=True)
            res = sh.run_cmd("/etc/init.d/poe start; sleep 4; pidof realtek-poe; ubus call poe info", timeout=25.0)
            print(res, flush=True)

        return 0
    finally:
        sh.close()


if __name__ == "__main__":
    sys.exit(main())
