#!/usr/bin/env python3
"""Deterministic packer & CRC verifier for Nuvoton M0516LDE1 / M058LAN PoE MCU images."""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from pathlib import Path

RAW_SIZE_M0516 = 40960
META_OFFSET_M0516 = 0x9F00
H3C_HDR_SIZE = 0x154
H3C_TYPE_M0516 = 0xFF000002
H3C_TYPE_M058 = 0xFF000001
H3C_VER_M0516 = 140
H3C_PROD_JG926A = 0x3C010501
H3C_DEV_JG926A = 0x00010029
# Fixed build timestamp matching OEM R1120 (2018-04-28 10:27:25) for bit-for-bit reproducibility
FIXED_TS = bytes.fromhex("07e2041c000a1b2a")


def crc16_buypass(data: bytes) -> int:
    """CRC-16/BUYPASS: poly=0x8005, init=0x0000, refin=False, refout=False, xorout=0x0000."""
    crc = 0x0000
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x8005) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def crc16_xmodem(data: bytes) -> int:
    """CRC-16/XMODEM: poly=0x1021, init=0x0000, refin=False, refout=False, xorout=0x0000."""
    crc = 0x0000
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def build_metadata_block() -> bytes:
    """Reproduce the 0x9F00..0x9FFD metadata layout from OEM M0516LDE1 1.4.0 B3."""
    blk = bytearray(0xFE)
    fields = [
        (0x00, b"59121"),
        (0x08, b"B0"),
        (0x10, b"DUAL"),
        (0x18, b"1.4.0"),
        (0x20, b"B3"),
        (0x28, b"400K"),
        (0x30, b"YES"),
        (0x38, b"M0516LDE1"),
        (0x60, b"Custom Features"),
        (0x70, b"LED_SUPPORT"),
    ]
    for off, val in fields:
        blk[off : off + len(val)] = val
    return bytes(blk)


def pack_image(in_bin: Path, out_raw: Path, out_h3c: Path) -> None:
    code = in_bin.read_bytes()
    if len(code) > META_OFFSET_M0516:
        raise ValueError(f"Code size {len(code)} exceeds metadata offset 0x{META_OFFSET_M0516:x}")

    raw = bytearray(b"\xFF" * RAW_SIZE_M0516)
    raw[0 : len(code)] = code
    meta = build_metadata_block()
    raw[META_OFFSET_M0516 : META_OFFSET_M0516 + len(meta)] = meta

    trailer = crc16_buypass(bytes(raw[:-2]))
    struct.pack_into(">H", raw, RAW_SIZE_M0516 - 2, trailer)
    raw_bytes = bytes(raw)
    out_raw.write_bytes(raw_bytes)

    hdr = bytearray(H3C_HDR_SIZE)
    struct.pack_into(">IIIII", hdr, 0x08, H3C_TYPE_M0516, H3C_VER_M0516,
                     H3C_PROD_JG926A, H3C_DEV_JG926A, len(raw_bytes))
    hdr[0x1C:0x20] = b"\xFF\xFF\xFF\xFF"
    hdr[0x20:0x28] = FIXED_TS
    hdr[0x68 : 0x68 + 11] = b"SMB PSE APP"
    pay_crc = crc16_xmodem(raw_bytes)
    struct.pack_into(">II", hdr, 0x148, len(raw_bytes), pay_crc)
    hdr[0x150:0x154] = b"\xFF\xFF\xFF\xFF"
    hdr_crc = crc16_xmodem(bytes(hdr[0x08:]))
    struct.pack_into(">H", hdr, 0x06, hdr_crc)

    h3c_bytes = bytes(hdr) + raw_bytes
    out_h3c.write_bytes(h3c_bytes)

    print(f"Packed raw: {out_raw} ({len(raw_bytes)} B) CRC-16/BUYPASS=0x{trailer:04x} sha256={hashlib.sha256(raw_bytes).hexdigest()}")
    print(f"Packed h3c: {out_h3c} ({len(h3c_bytes)} B) CRC-16/XMODEM=0x{pay_crc:04x} sha256={hashlib.sha256(h3c_bytes).hexdigest()}")


def verify_pair(raw_path: Path, h3c_path: Path | None) -> int:
    raw = raw_path.read_bytes()
    stored_bp = struct.unpack_from(">H", raw, len(raw) - 2)[0]
    calc_bp = crc16_buypass(raw[:-2])
    ok = (stored_bp == calc_bp)
    print(f"[RAW] {raw_path.name} ({len(raw)} B): stored_BUYPASS=0x{stored_bp:04x} calc=0x{calc_bp:04x} {'OK' if ok else 'FAIL'}")

    if h3c_path is not None:
        h3c = h3c_path.read_bytes()
        hdr, pay = h3c[:H3C_HDR_SIZE], h3c[H3C_HDR_SIZE:]
        stype, sver, prod, dev, plen = struct.unpack_from(">IIIII", hdr, 0x08)
        stored_xm = struct.unpack_from(">H", hdr, 0x14E)[0]
        calc_xm = crc16_xmodem(pay)
        same_pay = (pay == raw)
        xm_ok = (stored_xm == calc_xm) and (plen == len(pay)) and same_pay
        print(
            f"[H3C] {h3c_path.name} ({len(h3c)} B): type=0x{stype:08x} ver={sver} "
            f"prod=0x{prod:08x} dev=0x{dev:08x} stored_XMODEM=0x{stored_xm:04x} "
            f"calc=0x{calc_xm:04x} pay_match={same_pay} {'OK' if xm_ok else 'FAIL'}"
        )
        ok = ok and xm_ok
    return 0 if ok else 1


def main() -> int:
    p = argparse.ArgumentParser(description="JG926A Nuvoton M0516LDE1 PoE image packer & verifier")
    p.add_argument("--pack", type=Path, help="Input bare-metal binary")
    p.add_argument("--out-raw", type=Path, help="Output 40 KiB raw APROM binary")
    p.add_argument("--out-h3c", type=Path, help="Output H3C SMB PSE APP wrapped binary")
    p.add_argument("--verify-oem", nargs="+", type=Path, help="<raw_bin> [h3c_bin]")
    args = p.parse_args()

    if args.verify_oem:
        raw_p = args.verify_oem[0]
        h3c_p = args.verify_oem[1] if len(args.verify_oem) > 1 else None
        return verify_pair(raw_p, h3c_p)

    if args.pack and args.out_raw and args.out_h3c:
        pack_image(args.pack, args.out_raw, args.out_h3c)
        return verify_pair(args.out_raw, args.out_h3c)

    p.error("Specify either --verify-oem or --pack + --out-raw + --out-h3c")
    return 2


if __name__ == "__main__":
    sys.exit(main())
