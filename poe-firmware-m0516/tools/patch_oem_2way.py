#!/usr/bin/env python3
"""Track A minimal 2-way binary patcher for stock OEM M0516LDE1 1.4.0 B3.

Modifies ONLY:
  1. 8-byte hook @ 0x14fe..0x1505 inside FUN_00001490 (bl 0x8A80; nop; nop)
  2. Compiled oem_patch_2way payload @ 0x8A80.. (inside unused 0xFF APROM 0x8A68..0x9EFF)
  3. 2-byte CRC-16/BUYPASS BE trailer @ 0x9FFE..0x9FFF
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from pathlib import Path

from pack_poe_image import crc16_buypass, crc16_xmodem

EXPECTED_OEM_SHA256 = "b1bccbe9f99ac4d3702c23a9fc30d64a994265e0c5ec7d757dd6280d99b285e2"
HOOK_OFFSET = 0x14FE
ORIG_HOOK = bytes.fromhex("02 28 01 d2 01 f0 e1 fc")  # cmp r0,#2; bcs 0x1506; bl 0x2ec8
PAYLOAD_BASE = 0x8A80
PAYLOAD_MAX_END = 0x9F00
H3C_HEADER_LEN = 0x154


def encode_thumb_bl(src: int, dst: int) -> bytes:
    """Encode ARMv6-M Thumb-2 32-bit BL src -> dst."""
    diff = dst - (src + 4)
    assert diff % 2 == 0 and -(1 << 24) <= diff < (1 << 24), f"BL out of range: 0x{diff:x}"
    s = 1 if diff < 0 else 0
    u = diff & 0x01FFFFFF
    i1 = (u >> 23) & 1
    i2 = (u >> 22) & 1
    j1 = (~i1 ^ s) & 1
    j2 = (~i2 ^ s) & 1
    imm10 = (u >> 12) & 0x3FF
    imm11 = (u >> 1) & 0x7FF
    h1 = 0xF000 | (s << 10) | imm10
    h2 = 0xD000 | (j1 << 13) | (j2 << 11) | imm11
    return struct.pack("<HH", h1, h2)


def pack_h3c(raw_40k: bytes, ref_h3c: bytes | None = None) -> bytes:
    if ref_h3c and len(ref_h3c) == H3C_HEADER_LEN + len(raw_40k):
        hdr = bytearray(ref_h3c[:H3C_HEADER_LEN])
    else:
        hdr = bytearray(H3C_HEADER_LEN)
        struct.pack_into(">I", hdr, 0x00, 0xFF000002)
        struct.pack_into(">I", hdr, 0x04, len(raw_40k))
    struct.pack_into(">H", hdr, 0x14E, crc16_xmodem(raw_40k))
    return bytes(hdr) + raw_40k


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--oem-raw", type=Path, required=True)
    ap.add_argument("--payload", type=Path, required=True)
    ap.add_argument("--out-raw", type=Path, required=True)
    ap.add_argument("--out-h3c", type=Path, required=True)
    args = ap.parse_args()

    oem = args.oem_raw.read_bytes()
    oem_sha = hashlib.sha256(oem).hexdigest()
    assert len(oem) == 40960, f"Unexpected OEM size {len(oem)}"
    assert oem_sha == EXPECTED_OEM_SHA256, f"OEM SHA mismatch: {oem_sha}"
    assert oem[HOOK_OFFSET : HOOK_OFFSET + 8] == ORIG_HOOK, f"Unexpected hook bytes: {oem[HOOK_OFFSET:HOOK_OFFSET+8].hex(' ')}"

    payload = args.payload.read_bytes()
    assert 0 < len(payload) <= (PAYLOAD_MAX_END - PAYLOAD_BASE), f"Payload too big: {len(payload)} B"
    assert all(b == 0xFF for b in oem[PAYLOAD_BASE : PAYLOAD_BASE + len(payload)]), "Target region not 0xFF!"

    patched = bytearray(oem)
    hook = encode_thumb_bl(HOOK_OFFSET, PAYLOAD_BASE) + bytes.fromhex("c0 46 c0 46")  # bl + 2x nop
    patched[HOOK_OFFSET : HOOK_OFFSET + 8] = hook
    # Redirect 0x156a `bne 0x1502` (ca d1) -> `bne 0x14fe` (c8 d1) so 0x20..0x2E enters our trampoline too!
    assert oem[0x156A : 0x156C] == bytes.fromhex("ca d1"), f"Unexpected 0x156a: {oem[0x156A:0x156C].hex(' ')}"
    patched[0x156A : 0x156C] = bytes.fromhex("c8 d1")
    patched[PAYLOAD_BASE : PAYLOAD_BASE + len(payload)] = payload
    crc = crc16_buypass(bytes(patched[:-2]))
    struct.pack_into(">H", patched, len(patched) - 2, crc)
    patched_bytes = bytes(patched)

    # Strict diff check: ONLY hook (0x14FE..0x1505), 0x156A..0x156B, payload (0x8A80..), and trailer (0x9FFE..0x9FFF) may differ
    diffs = [i for i in range(len(oem)) if oem[i] != patched_bytes[i]]
    bad = [
        i for i in diffs
        if not (HOOK_OFFSET <= i < HOOK_OFFSET + 8)
        and not (0x156A <= i < 0x156C)
        and not (PAYLOAD_BASE <= i < PAYLOAD_BASE + len(payload))
        and not (0x9FFE <= i <= 0x9FFF)
    ]
    assert not bad, f"Unexpected modified offsets: {[hex(x) for x in bad[:10]]}"

    ref_h3c_path = args.oem_raw.with_name("jg926a_poe_m0516lde1_1.4.0_b3_h3c.bin")
    ref_h3c = ref_h3c_path.read_bytes() if ref_h3c_path.exists() else None
    h3c_bytes = pack_h3c(patched_bytes, ref_h3c)

    args.out_raw.write_bytes(patched_bytes)
    args.out_h3c.write_bytes(h3c_bytes)
    print(f"PATCHED OEM OK:")
    print(f"  Hook @ 0x{HOOK_OFFSET:04x}      : {ORIG_HOOK.hex(' ')} -> {hook.hex(' ')}")
    print(f"  Payload @ 0x{PAYLOAD_BASE:04x}   : {len(payload)} B (ends 0x{PAYLOAD_BASE + len(payload):04x}, free={PAYLOAD_MAX_END - (PAYLOAD_BASE + len(payload))} B)")
    print(f"  Changed bytes total : {len(diffs)} B (hook + payload + 2B CRC)")
    print(f"  CRC-16/BUYPASS      : 0x{crc:04x} (XMODEM=0x{crc16_xmodem(patched_bytes):04x})")
    print(f"  SHA-256 raw         : {hashlib.sha256(patched_bytes).hexdigest()}")
    print(f"  SHA-256 h3c         : {hashlib.sha256(h3c_bytes).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
