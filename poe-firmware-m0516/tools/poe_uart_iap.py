#!/usr/bin/env python3
"""Exact implementation of Comware's 0xE0 UART IAP updater (drv_poe_pb_pse_firmware_comsend @ 0x8182ac04).

G1 FIX (verified byte-for-byte from comware.app):
  - clear_config : E0 E0 AA FF FF FF FF FF FF FF FF 62 + 1.0 s delay
  - clear_image  : E0 C0 AA FF FF FF FF FF FF FF FF 42 + 1.5 s delay
  - stream       : 60-byte chunks! (magic 0x88888889 >> 5 = /60)
                   For each chunk offset i = 0, 60, 120, ...:
                     sleep 100 ms (configurable via --chunk-delay)
                     write 4-byte header: 0xE0 0x80 (i >> 8) (i & 0xFF)
                     write up to 60 raw APROM bytes
  - commit       : sleep 5.0 s -> write 2 bytes: 0xE0 0x40 -> flush -> sleep 10.0 s

WARNING: Entering LDROM clear mode (E0 C0 AA) ERASES the Nuvoton PoE MCU APROM.
This tool defaults to --dry-run and refuses to open any serial port without explicit confirmation flags.
"""

from __future__ import annotations

import argparse
import fcntl
import os
import struct
import sys
import time
from pathlib import Path

from pack_poe_image import crc16_buypass

IAP_CHUNK_SIZE = 60


def make_12b_frame(payload11: bytes) -> bytes:
    assert len(payload11) == 11
    return payload11 + bytes([sum(payload11) & 0xFF])


def build_iap_chunks(raw_aprom: bytes) -> list[bytes]:
    """Return exact list of wire chunks: 4-byte header (E0 80 hi lo) + up to 60 raw bytes."""
    chunks: list[bytes] = []
    for off in range(0, len(raw_aprom), IAP_CHUNK_SIZE):
        hdr = bytes([0xE0, 0x80, (off >> 8) & 0xFF, off & 0xFF])
        chunks.append(hdr + raw_aprom[off : off + IAP_CHUNK_SIZE])
    return chunks


def build_iap_plan(raw_aprom: bytes) -> dict[str, object]:
    stored = struct.unpack_from(">H", raw_aprom, len(raw_aprom) - 2)[0]
    calc = crc16_buypass(raw_aprom[:-2])
    if stored != calc:
        raise ValueError(f"CRC-16/BUYPASS mismatch: stored=0x{stored:04x} calc=0x{calc:04x}")
    chunks = build_iap_chunks(raw_aprom)
    return {
        "clear_config": make_12b_frame(bytes([0xE0, 0xE0, 0xAA]) + b"\xFF" * 8),
        "clear_image": make_12b_frame(bytes([0xE0, 0xC0, 0xAA]) + b"\xFF" * 8),
        "poll_status": make_12b_frame(bytes([0x20, 0x00]) + b"\xFF" * 9),
        "poll_crc": make_12b_frame(bytes([0x61, 0x00]) + b"\xFF" * 9),
        "poll_health": make_12b_frame(bytes([0x63, 0x00]) + b"\xFF" * 9),
        "chunks": chunks,
        "chunk_count": len(chunks),
        "total_wire_bytes": sum(len(c) for c in chunks),
        "first_chunk_hdr": chunks[0][:4],
        "last_chunk_hdr": chunks[-1][:4],
        "last_chunk_len": len(chunks[-1]) - 4,
        "commit_boot": bytes([0xE0, 0x40]),
        "crc16_buypass": f"0x{calc:04x}",
    }


def main() -> int:
    p = argparse.ArgumentParser(description="JG926A Nuvoton M0516LDE1 UART IAP helper (dry-run by default)")
    p.add_argument("image", type=Path, help="Raw 40 KiB APROM binary (with CRC-16/BUYPASS trailer)")
    p.add_argument("--port", default="/dev/ttyS1", help="Serial device (only used with --execute)")
    p.add_argument("--baud", type=int, default=19200, help="Baud rate (default: 19200)")
    p.add_argument("--dry-run", action="store_true", help="Validate and print plan only")
    p.add_argument("--execute", action="store_true", help="Actually flash over UART (DESTRUCTIVE)")
    p.add_argument("--i-understand-this-erases-aprom", action="store_true", help="Required safety acknowledgement")
    p.add_argument("--chunk-delay", type=float, default=0.120, help="Delay before each 60B chunk (s, default 0.120)")
    p.add_argument("--step-delay-scale", type=float, default=1.0, help="Scale factor for clear/commit sleeps (for PTY sim)")
    p.add_argument("--already-in-ldrom", action="store_true", help="Recovery mode: skip E0 E0/C0 AA, verify 0x20 is silent, then stream")
    p.add_argument("--verify-patch", action="store_true", help="After post-commit 0x20, also verify 0x61 (CRC/P2 tag) and 0x63")
    p.add_argument("--skip-verify", action="store_true", help="Skip trailing 0x20 version poll")
    args = p.parse_args()

    raw = args.image.read_bytes()
    plan = build_iap_plan(raw)
    print(f"Image          : {args.image} ({len(raw)} B)")
    print(f"CRC-16/BUYPASS : {plan['crc16_buypass']} (VALID)")
    print(f"Clear config   : {plan['clear_config'].hex(' ')}")
    print(f"Clear image    : {plan['clear_image'].hex(' ')}")
    print(f"Status poll    : {plan['poll_status'].hex(' ')}")
    print(f"Stream chunks  : {plan['chunk_count']} x (4B hdr + up to 60B data) = {plan['total_wire_bytes']} B wire")
    print(f"First hdr      : {plan['first_chunk_hdr'].hex(' ')}")
    print(f"Last hdr/len   : {plan['last_chunk_hdr'].hex(' ')} ({plan['last_chunk_len']} B data)")
    print(f"Commit frame   : {plan['commit_boot'].hex(' ')}")

    if not args.execute or args.dry_run:
        print("DRY-RUN OK: no serial port opened, nothing written.")
        return 0

    if not args.i_understand_this_erases_aprom:
        print("REFUSED: pass --i-understand-this-erases-aprom to execute destructive UART IAP.", file=sys.stderr)
        return 2

    import serial  # type: ignore

    sc = args.step_delay_scale
    poll_timeout = max(0.05, 1.0 * sc)
    print(f"Opening {args.port} at {args.baud} 8N1...")
    with serial.Serial(args.port, args.baud, timeout=poll_timeout) as ser:
        try:
            fcntl.flock(ser.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            print(f"ABORT: {args.port} is locked by another process ({exc}; stop /etc/init.d/poe first).", file=sys.stderr)
            return 2
        if not str(args.port).startswith(("/dev/pts/", "/dev/ttys")) and Path("/proc").is_dir():
            tgt = os.fstat(ser.fileno())
            my_pid = os.getpid()
            for pdir in Path("/proc").iterdir():
                if not pdir.name.isdigit() or int(pdir.name) == my_pid:
                    continue
                fddir = pdir / "fd"
                try:
                    for fde in fddir.iterdir():
                        try:
                            st = os.stat(fde)
                            if st.st_dev == tgt.st_dev and st.st_ino == tgt.st_ino:
                                print(f"ABORT: {args.port} is open by PID {pdir.name} (stop /etc/init.d/poe first).", file=sys.stderr)
                                return 2
                        except OSError:
                            continue
                except OSError:
                    continue
        def poll_aprom_alive() -> bytes:
            ser.reset_input_buffer()
            ser.write(plan["poll_status"])
            ser.flush()
            return ser.read(12)

        if args.already_in_ldrom:
            print("Recovery mode (--already-in-ldrom): verifying APROM is silent on 0x20...")
            rep = poll_aprom_alive()
            if len(rep) == 12 and rep[0] == 0x20:
                print(f"ABORT: APROM is STILL alive ({rep.hex(' ')}). Do not use --already-in-ldrom.", file=sys.stderr)
                return 3
            print("LDROM entry confirmed (APROM silent on 0x20).")
        else:
            ser.write(plan["clear_config"])
            ser.flush()
            time.sleep(1.0 * sc)
            # Match Comware 0x8182aed4..0x8182af64: up to 3 attempts to confirm APROM stopped answering 0x20
            entered_ldrom = False
            for attempt in range(1, 4):
                ser.write(plan["clear_image"])
                ser.flush()
                time.sleep(1.5 * sc)
                rep = poll_aprom_alive()
                if len(rep) == 12 and rep[0] == 0x20:
                    print(f"APROM still alive (attempt {attempt}/3), retrying E0 C0 AA...")
                    time.sleep(2.0 * sc)
                    continue
                print("LDROM entry confirmed (APROM silent on 0x20). Waiting for APROM erase...")
                time.sleep(18.5 * sc)
                entered_ldrom = True
                break
            if not entered_ldrom:
                print("ABORT: APROM still answered 0x20 after 3 E0 C0 AA attempts; no chunks streamed.", file=sys.stderr)
                return 3

        ser.reset_input_buffer()
        for chunk in plan["chunks"]:
            if args.chunk_delay > 0:
                time.sleep(args.chunk_delay)
            ser.write(chunk)
            ser.flush()
        time.sleep(5.0 * sc)
        ser.write(plan["commit_boot"])
        ser.flush()
        time.sleep(10.0 * sc)
        if not args.skip_verify:
            ser.timeout = max(0.2, 2.0 * sc)
            rep = poll_aprom_alive()
            print(f"Post-commit 0x20 reply: {rep.hex(' ')}")
            if len(rep) != 12 or rep[0] != 0x20:
                print("ERROR: Post-commit 0x20 reply missing or invalid!", file=sys.stderr)
                return 4
            print(f"Verified fw=v{rep[7]}.{rep[10]} dev_id=0x{rep[5]:02x}{rep[6]:02x} ports={rep[3]}")
            if args.verify_patch:
                ser.reset_input_buffer()
                ser.write(plan["poll_crc"])
                ser.flush()
                r61 = ser.read(12)
                print(f"Post-commit 0x61 reply: {r61.hex(' ')}")
                tag = bytes(r61[8:10]) if len(r61) == 12 else b""
                if len(r61) != 12 or r61[0] != 0x61 or r61[2] != 0 or r61[7] != 1 or tag not in (b"P2", b"CR"):
                    print("ERROR: Post-commit 0x61 verification failed!", file=sys.stderr)
                    return 5
                ser.reset_input_buffer()
                ser.write(plan["poll_health"])
                ser.flush()
                r63 = ser.read(12)
                print(f"Post-commit 0x63 reply: {r63.hex(' ')}")
                if len(r63) != 12 or r63[0] != 0x63 or r63[2] != 0:
                    print("ERROR: Post-commit 0x63 verification failed!", file=sys.stderr)
                    return 6
                if tag == b"CR":
                    if not (1 <= r63[10] <= 12):
                        print("ERROR: Post-commit 0x63 Track B chip count invalid!", file=sys.stderr)
                        return 6
                elif r63[10] != ord("A"):
                    print("ERROR: Post-commit 0x63 Track A marker invalid!", file=sys.stderr)
                    return 6
    print("IAP stream complete.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
