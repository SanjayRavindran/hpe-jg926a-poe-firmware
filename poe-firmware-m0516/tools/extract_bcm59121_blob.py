#!/usr/bin/env python3
"""Clean-room extractor for the Broadcom BCM59121 B0 15,872-byte RAM payload.

Reads a user-supplied HPE JG926A M0516LDE1 PoE image (either the raw 40 KiB
APROM dump or the 41,300-byte H3C 'SMB PSE APP' container), extracts bytes
0x4B68..0x8967, verifies the padded 16 KiB RAM image matches CRC-16/BUYPASS
0x402C, and writes blobs/bcm59121_b0_payload_15872.bin.
"""
import argparse
import hashlib
import os
import sys

H3C_HDR_LEN = 0x154
RAW_APROM_LEN = 0xA000
BLOB_OFFSET = 0x4B68
BLOB_LEN = 0x3E00       # 15,872 bytes
RAM_LEN = 0x4000        # 16,384 bytes
EXPECTED_CRC = 0x402C   # CRC-16/BUYPASS BE over 0x0000..0x3FFD


def crc16_buypass(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x8005) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def extract_blob(src_path: str, out_path: str) -> None:
    with open(src_path, "rb") as f:
        data = f.read()

    if len(data) == H3C_HDR_LEN + RAW_APROM_LEN:
        raw = data[H3C_HDR_LEN:]
    elif len(data) == RAW_APROM_LEN:
        raw = data
    else:
        raise ValueError(
            f"Unexpected input length {len(data)} bytes "
            f"(expected {RAW_APROM_LEN} raw or {H3C_HDR_LEN + RAW_APROM_LEN} H3C container)"
        )

    payload = raw[BLOB_OFFSET : BLOB_OFFSET + BLOB_LEN]
    if len(payload) != BLOB_LEN:
        raise ValueError("Extracted payload length mismatch")

    padded = payload + b"\x00" * (RAM_LEN - BLOB_LEN - 2)
    calc_crc = crc16_buypass(padded)
    if calc_crc != EXPECTED_CRC:
        raise ValueError(
            f"CRC-16/BUYPASS mismatch: got 0x{calc_crc:04x}, expected 0x{EXPECTED_CRC:04x}"
        )

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(payload)

    digest = hashlib.sha256(payload).hexdigest()
    print(f"OK: extracted {len(payload)} B -> {out_path} (CRC=0x{calc_crc:04x}, SHA-256={digest})")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("input", help="Path to user-supplied raw 40 KiB or H3C SMB PSE APP image")
    ap.add_argument(
        "-o", "--output",
        default="blobs/bcm59121_b0_payload_15872.bin",
        help="Destination path (default: blobs/bcm59121_b0_payload_15872.bin)",
    )
    args = ap.parse_args()
    try:
        extract_blob(args.input, args.output)
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
