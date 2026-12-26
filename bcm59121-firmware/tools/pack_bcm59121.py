#!/usr/bin/env python3
"""Pad clean-room BCM59121 B0 binary to 15,872 B and 16,384 B with BE16 CRC-16/BUYPASS."""
import struct
import sys
from pathlib import Path

PAYLOAD_SIZE = 15872  # 0x3E00
FULL_SIZE = 16384     # 0x4000


def crc16_buypass(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x8005) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def main() -> int:
    if len(sys.argv) != 4:
        print(f"usage: {sys.argv[0]} <in.bin> <out_15872.bin> <out_16k.bin>", file=sys.stderr)
        return 2
    src = Path(sys.argv[1]).read_bytes()
    if len(src) > PAYLOAD_SIZE:
        print(f"ERROR: input size {len(src)} exceeds {PAYLOAD_SIZE} B", file=sys.stderr)
        return 1
    payload = src + b"\x00" * (PAYLOAD_SIZE - len(src))
    Path(sys.argv[2]).write_bytes(payload)

    body = payload + b"\x00" * (FULL_SIZE - PAYLOAD_SIZE - 2)
    crc = crc16_buypass(body)
    full = body + struct.pack(">H", crc)
    assert len(full) == FULL_SIZE
    Path(sys.argv[3]).write_bytes(full)
    print(f"Packed BCM59121 B0: code={len(src)} B / {PAYLOAD_SIZE} B, CRC-16/BUYPASS=0x{crc:04x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
