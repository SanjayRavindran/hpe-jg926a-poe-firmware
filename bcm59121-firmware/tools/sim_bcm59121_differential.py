#!/usr/bin/env python3
"""
14-scenario head-to-head differential & performance benchmark:
  Real Broadcom BCM59121 B0 RAM firmware (jg926a_bcm59121_b0_ram_16k.bin, CRC=0x402c)
    vs
  Clean-Room C23 BCM59121 B0 firmware (build/bcm59121_b0_clean_16k.bin)
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

from unicorn import (
    UC_ARCH_ARM,
    UC_HOOK_CODE,
    UC_HOOK_MEM_READ,
    UC_HOOK_MEM_WRITE,
    UC_MODE_THUMB,
    Uc,
)
from unicorn.arm_const import (
    UC_ARM_REG_CPSR,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_R12,
    UC_ARM_REG_SP,
)

ROOT = Path(__file__).resolve().parent.parent
OEM_BIN = ROOT.parent / "backups" / "poe_firmware" / "jg926a_bcm59121_b0_ram_16k.bin"
CLEAN_BIN = ROOT / "build" / "bcm59121_b0_clean_16k.bin"
CLEAN_RAW = ROOT / "build" / "bcm59121_b0_clean.bin"

MMIO_BASE = 0x40000000
MMIO_SIZE = 0x00010000
SCS_BASE = 0xE000E000
SCS_SIZE = 0x00001000


def crc16_buypass(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x8005) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def make_calibrated_otp() -> bytes:
    """Realistic calibrated OTP table matching 0x4a06.c offsets."""
    otp = bytearray(0x200)
    struct.pack_into("<I", otp, 0x188, 0x80)  # V48 gain ~ 1.0
    struct.pack_into("<I", otp, 0x1C0, 0x2F)  # V48 / V offset cancels -0x2F
    struct.pack_into("<I", otp, 0x1C4, 0x6E)  # I offset bank 0..3 cancels -0x6E
    struct.pack_into("<I", otp, 0x1C8, 0x6E)  # I offset bank 4..7 cancels -0x6E
    for p in range(8):
        struct.pack_into("<I", otp, 0x80 + p * 4, 0x80)  # V gain ~ 1.0
    return bytes(otp)


class BCM59121Emu:
    def __init__(self, image: bytes, strap_idx: int = 0, reset_cause: int = 0x0F,
                 power_bank: int = 0, die_temp: int = 0x045C, v48: int = 0x0308,
                 otp: bytes | None = None, otp_stuck_busy: bool = False,
                 global_disable: bool = False, track_perf: bool = False) -> None:
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.uc.mem_map(0x00000000, 0x00010000)
        self.uc.mem_map(MMIO_BASE, MMIO_SIZE)
        self.uc.mem_map(SCS_BASE, SCS_SIZE)
        self.uc.mem_write(0x00004000, image)
        self.uc.mem_write(0x0000C000, otp if otp is not None else make_calibrated_otp())

        self.mmio: dict[int, int] = {}
        self.mmio[0x4000A01C] = 0x1A800000
        self.mmio[0x4000F00C] = 0x00 if global_disable else 0x04
        self.mmio[0x4000F010] = (strap_idx * 2) << 8  # 0->0x20, 1->0x22, 2->0x24
        self.mmio[0x4000F01C] = reset_cause
        self.mmio[0x4000600C] = power_bank
        self.mmio[0x4000C088] = die_temp
        self.mmio[0x4000C0AC] = v48
        self.mmio[0x4000C0FC] = 0
        for p in range(8):
            self.mmio[0x4000C068 + p * 4] = 0x06A5 + p
            self.mmio[0x4000C08C + p * 4] = 0x0330
            self.mmio[0x4000C0B0 + p * 4] = 0x0200

        self.otp_stuck_busy = otp_stuck_busy
        self.bsc_rx_fifo: list[int] = []
        self.bsc_tx_out: list[int] = []
        self.bsc_stat = 0
        self.wdt_reset_hit = False
        self.det_cmds: list[list[int]] = [[] for _ in range(8)]
        self.class_cmds: list[list[int]] = [[], []]
        self.instr_count = 0
        self.min_sp = 0x0000FFFF

        self.sp_init, self.reset_vec = struct.unpack_from("<II", image, 0)
        self.systick_vec = struct.unpack_from("<I", image, 15 * 4)[0]
        self.irq0_vec = struct.unpack_from("<I", image, 16 * 4)[0]
        self.irq1_vec = struct.unpack_from("<I", image, 17 * 4)[0]
        self.irq2_vec = struct.unpack_from("<I", image, 18 * 4)[0]
        self.irq3_vecs = [struct.unpack_from("<I", image, (19 + p) * 4)[0] for p in range(8)]
        self.irq11_vec = struct.unpack_from("<I", image, 27 * 4)[0]
        self.min_sp = self.sp_init

        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=MMIO_BASE, end=MMIO_BASE + MMIO_SIZE - 1)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=MMIO_BASE, end=MMIO_BASE + MMIO_SIZE - 1)
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=SCS_BASE, end=SCS_BASE + SCS_SIZE - 1)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=SCS_BASE, end=SCS_BASE + SCS_SIZE - 1)
        if track_perf:
            self.uc.hook_add(UC_HOOK_CODE, self._on_code)

        self.uc.reg_write(UC_ARM_REG_SP, self.sp_init)

    def _on_code(self, uc: Uc, addr: int, size: int, user: object) -> None:
        self.instr_count += 1
        sp = uc.reg_read(UC_ARM_REG_SP)
        if 0x8000 <= sp < self.min_sp:
            self.min_sp = sp

    def _on_read(self, uc: Uc, access: int, addr: int, size: int, value: int, user: object) -> None:
        if addr == 0x4000800C:
            val = self.bsc_stat
        elif addr == 0x40008004:
            val = self.bsc_rx_fifo.pop(0) if self.bsc_rx_fifo else 0
        elif addr == 0x4000A004:
            val = 1 if self.otp_stuck_busy else 0
        elif addr == 0x4000A00C:
            idx = self.mmio.get(0x4000A000, 0)
            if idx == 0:
                val = 0x00123456
            elif idx == 29:
                val = 0x03000000  # rev=3 triggers bandgap/ADC trim calibration
            else:
                val = 0
        else:
            val = self.mmio.get(addr, 0)
        uc.mem_write(addr, (val & ((1 << (size * 8)) - 1)).to_bytes(size, "little"))

    def _on_write(self, uc: Uc, access: int, addr: int, size: int, value: int, user: object) -> None:
        if addr == 0x40008004:
            self.bsc_tx_out.append(value & 0xFF)
            return
        if addr == 0x4000F01C:
            self.mmio[addr] = self.mmio.get(addr, 0) & ~value
            return
        if 0x40007000 <= addr < 0x40007020:
            self.mmio[addr] = self.mmio.get(addr, 0) & ~value
            return
        if addr == 0xE000E100:
            self.mmio[addr] = self.mmio.get(addr, 0) | value
            return
        if addr == 0xE000E180:
            self.mmio[0xE000E100] = self.mmio.get(0xE000E100, 0) & ~value
            self.mmio[addr] = value
            return
        if addr == 0x4000B008 and value == 3:
            self.wdt_reset_hit = True
        if 0x40000000 <= addr < 0x40000020:
            self.det_cmds[(addr - 0x40000000) >> 2].append(value)
        if 0x40001000 <= addr < 0x40001008:
            bank = (addr - 0x40001000) >> 2
            self.class_cmds[bank].append(value & 0x7F)
            # Hardware analog mux: active class/mark pulse puts port current ADC in mode_i=3 (u=6)
            p = bank * 4 + ((value >> 2) & 3)
            cur_pack = self.mmio.get(0x4000C0FC, 0) & ~(7 << (p * 3))
            if (value & 3) != 0:
                cur_pack |= (6 << (p * 3))
            self.mmio[0x4000C0FC] = cur_pack
        self.mmio[addr] = value

    def run_irq(self, vec: int, count: int = 80_000) -> int:
        # Mimic Cortex-M0 hardware exception stacking of caller-saved regs
        saved_regs = (
            UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
            UC_ARM_REG_R12, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP,
            UC_ARM_REG_CPSR,
        )
        saved = {r: self.uc.reg_read(r) for r in saved_regs}
        lr_stop = 0x00001000
        self.uc.reg_write(UC_ARM_REG_SP, saved[UC_ARM_REG_SP] - 32)
        self.uc.reg_write(UC_ARM_REG_LR, lr_stop | 1)
        start = self.instr_count
        try:
            self.uc.emu_start(vec | 1, lr_stop, count=count)
        except Exception:
            pass
        delta = self.instr_count - start
        for r, v in saved.items():
            self.uc.reg_write(r, (v | 1) if r == UC_ARM_REG_PC else v)
        return delta

    def boot(self, steps: int = 200_000) -> int:
        start = self.instr_count
        try:
            self.uc.emu_start(self.reset_vec | 1, 0x00001000, count=steps)
        except Exception:
            pass
        return self.instr_count - start

    def pump(self, count: int = 120_000) -> None:
        pc = self.uc.reg_read(UC_ARM_REG_PC)
        try:
            self.uc.emu_start(pc | 1, 0x00001000, count=count)
        except Exception:
            pass

    def tick_10ms(self, n: int = 1, pump_each: int = 40_000) -> None:
        for _ in range(n):
            self.run_irq(self.systick_vec, count=40_000)
            self.pump(pump_each)

    def bsc_write(self, data: bytes, pump_count: int = 120_000) -> int:
        start = self.instr_count
        self.bsc_stat = 0x60
        self.run_irq(self.irq0_vec)
        for b in data:
            self.bsc_rx_fifo.append(b)
            self.bsc_stat = 0x80
            self.run_irq(self.irq0_vec)
        self.bsc_stat = 0xA0
        self.run_irq(self.irq0_vec)
        if pump_count > 0:
            self.pump(pump_count)
        return self.instr_count - start

    def bsc_read(self, length: int = 139) -> tuple[bytes, int]:
        start = self.instr_count
        self.bsc_tx_out.clear()
        self.bsc_stat = 0xA8
        self.run_irq(self.irq0_vec)
        for _ in range(length - 1):
            self.bsc_stat = 0xB8
            self.run_irq(self.irq0_vec)
        self.bsc_stat = 0xC0
        self.run_irq(self.irq0_vec)
        return bytes(self.bsc_tx_out[:length]), (self.instr_count - start)


def mk_live_cfg26(gflags: int = 0x00, poe_mode: int = 2, shed: list[int] | None = None) -> bytes:
    cfg = bytearray(71)
    cfg[0] = 0x26
    if shed:
        for p in range(8):
            struct.pack_into(">H", cfg, 1 + p * 2, shed[p])
    cfg[0x11] = 2
    b1 = 0x93 | ((poe_mode & 3) << 2)
    for p in range(8):
        cfg[0x12 + p * 5:0x12 + p * 5 + 5] = bytes([0x59, b1, 0x4D, p, p])
    cfg[0x43] = 0xAA
    cfg[0x44] = 0x01
    cfg[0x46] = gflags
    return bytes(cfg)


def main() -> int:
    oem = OEM_BIN.read_bytes()
    clean = CLEAN_BIN.read_bytes()
    clean_code_sz = len(CLEAN_RAW.read_bytes())

    print("=================================================================")
    print("ROUND 3: 17-SCENARIO HEAD-TO-HEAD BCM59121 B0 BENCHMARK")
    print("  Stock Broadcom B0 (CRC=0x402c)  vs  Clean-Room C23 BCM59121 B0")
    print("=================================================================")

    # S1: Image size & CRC-16/BUYPASS
    assert len(oem) == 16384 and struct.unpack_from(">H", oem, 0x3FFE)[0] == 0x402C
    assert crc16_buypass(oem[:0x3FFE]) == 0x402C
    c_crc = struct.unpack_from(">H", clean, 0x3FFE)[0]
    assert len(clean) == 16384 and crc16_buypass(clean[:0x3FFE]) == c_crc
    assert not any(clean[0x3E00:0x3FFE])
    print(f"  S1  16 KiB pack & CRC-16/BUYPASS     : PASS (OEM=0x402c, Clean=0x{c_crc:04x})")

    # S2: Dynamic BSC addr (0x20/0x22/0x24) & 0x4000F01C W1C
    for idx, exp_addr in ((0, 0x40), (1, 0x44), (2, 0x48)):
        for lbl, img in (("OEM", oem), ("Clean", clean)):
            e = BCM59121Emu(img, strap_idx=idx, reset_cause=0x0F)
            e.boot()
            assert e.mmio.get(0x40008000) == exp_addr, f"{lbl} BSC_ADDR mismatch"
            assert (e.mmio.get(0x4000F01C, 0xFF) & 0x1F) == 0, f"{lbl} rst not W1C"
    print("  S2  Dynamic BSC addr 0x20/0x22/0x24  : PASS (OEM == Clean + W1C)")

    # S3: Full boot register parity
    eo, ec = BCM59121Emu(oem), BCM59121Emu(clean)
    eo.boot(); ec.boot()
    for p in range(8):
        for base in (0x40002000, 0x40003000, 0x40004000):
            assert eo.mmio.get(base + p * 4) == ec.mmio.get(base + p * 4), f"boot reg 0x{base+p*4:x}"
    assert eo.mmio.get(0x40006000) == ec.mmio.get(0x40006000) == 0x228
    assert eo.mmio.get(0x4000F014) == ec.mmio.get(0x4000F014) == 0x45800000
    assert eo.mmio.get(0x4000A010) == ec.mmio.get(0x4000A010), (
        f"OTP_WR0 rev>=3 trim mismatch: OEM=0x{eo.mmio.get(0x4000A010,0):08x} "
        f"Clean=0x{ec.mmio.get(0x4000A010,0):08x}"
    )
    assert (eo.mmio.get(0xE000E100) & 0x7FF) == (ec.mmio.get(0xE000E100) & 0x7FF) == 0x7FF
    assert (ec.mmio.get(0xE000E100) & 0x800) == 0x800  # Clean also explicitly enables WDT IRQ11
    print(f"  S3  Full boot register parity        : PASS (FET/ILIM/DISC/PBANK/OTP_WR0=0x{ec.mmio.get(0x4000A010,0):08x}/NVIC)")

    # S4: Live 0x26 + IRQ2 + 0x8B + 0x69 parity (OEM vs Clean)
    cfg26 = mk_live_cfg26()
    to, tc = b"", b""
    for lbl, img in (("OEM", oem), ("Clean", clean)):
        e = BCM59121Emu(img, reset_cause=0x0F, power_bank=3)
        e.boot()
        e.bsc_write(cfg26)
        e.run_irq(e.irq2_vec)
        e.bsc_write(b"\x8b\x01")
        t, _ = e.bsc_read(139)
        if lbl == "OEM":
            to = t
        else:
            tc = t
    assert to[0] == tc[0] == 0x69
    assert to[0x21] == tc[0x21] == 0x0F
    assert to[0x82] == tc[0x82] == 3
    for p in range(8):
        off = 0x22 + p * 12 + 4
        assert to[off:off + 2] == tc[off:off + 2], f"p{p} temp_raw mismatch: {to[off:off+2].hex()} vs {tc[off:off+2].hex()}"
    print("  S4  0x26+IRQ2+0x8B->0x69 parity      : PASS (hdr/rst/bank/8x temp_raw byte-exact)")

    # S5: Full IRQ2 OTP-calibrated ADC parity (mode 0, mode 1, hot knee > 0x744 & v48 > 0x2D8)
    eo5 = BCM59121Emu(oem, die_temp=0x045C, v48=0x0310)
    ec5 = BCM59121Emu(clean, die_temp=0x045C, v48=0x0310)
    # Port 0: mode 0 (idle); Port 1: mode 1 (active, hot knee > 0x744)
    for e in (eo5, ec5):
        e.mmio[0x4000C0FC] = (2 << 3)  # port 1 u=2 -> mode_i=1
        e.mmio[0x4000C068 + 4] = 0x0760  # hot knee!
        e.mmio[0x4000C0B0 + 4] = 0x0250
        e.boot()
        e.run_irq(e.irq2_vec)
    for reg in (0x4000C020, 0x4000C100, 0x4000C044, 0x4000C104, 0x4000A014):
        assert eo5.mmio.get(reg) == ec5.mmio.get(reg), f"ADC reg 0x{reg:x}: OEM=0x{eo5.mmio.get(reg,0):x} Clean=0x{ec5.mmio.get(reg,0):x}"
    for p in range(8):
        for base in (0x4000C000, 0x4000C024, 0x4000C048):
            r = base + p * 4
            assert eo5.mmio.get(r) == ec5.mmio.get(r), f"ADC p{p} 0x{r:x}: OEM=0x{eo5.mmio.get(r,0):x} Clean=0x{ec5.mmio.get(r,0):x}"
    print("  S5  IRQ2 OTP ADC/droop/hot-knee      : PASS (all 29 ADC/trim regs byte-exact)")

    # S6: DISC_PORT_CTRL polarity toggle (poe_mode=0 vs poe_mode=2)
    for mode, exp_bit in ((0, 8), (2, 0)):
        eo6, ec6 = BCM59121Emu(oem), BCM59121Emu(clean)
        eo6.boot(); ec6.boot()
        eo6.bsc_write(mk_live_cfg26(poe_mode=mode))
        ec6.bsc_write(mk_live_cfg26(poe_mode=mode))
        assert (eo6.mmio.get(0x40004000) & 8) == (ec6.mmio.get(0x40004000) & 8) == exp_bit
    print("  S6  DISC_PORT_CTRL polarity (0x57ba) : PASS (mode0=0x8, mode2=0x0 exact)")

    # S7: IRQ3..IRQ10 fault W1C across all 8 ports
    eo7, ec7 = BCM59121Emu(oem), BCM59121Emu(clean)
    eo7.boot(); ec7.boot()
    for p in range(8):
        eo7.mmio[0x40007000 + p * 4] = 0xFF
        ec7.mmio[0x40007000 + p * 4] = 0xFF
        eo7.run_irq(eo7.irq3_vecs[p], count=20_000)
        ec7.run_irq(ec7.irq3_vecs[p], count=20_000)
        assert eo7.mmio[0x40007000 + p * 4] == 0 and ec7.mmio[0x40007000 + p * 4] == 0
    print("  S7  IRQ3..10 8-port fault W1C (0xFF) : PASS (all 8 ports cleared)")

    # S8: IRQ11 WDT clear & IRQ1 power-bank ack
    eo8, ec8 = BCM59121Emu(oem, power_bank=3), BCM59121Emu(clean, power_bank=3)
    eo8.boot(); ec8.boot()
    eo8.run_irq(eo8.irq11_vec, count=10_000); ec8.run_irq(ec8.irq11_vec, count=10_000)
    assert eo8.mmio.get(0x4000B00C) == ec8.mmio.get(0x4000B00C) == 1
    eo8.run_irq(eo8.irq1_vec, count=10_000); ec8.run_irq(ec8.irq1_vec, count=10_000)
    assert eo8.mmio.get(0x40006000) == ec8.mmio.get(0x40006000) == 0x23B
    print("  S8  IRQ11 WDT & IRQ1 bank ack        : PASS (0xB00C=1, 0x6000=0x23b exact)")

    # S9: Hardware power-bank shed mask transposition & SW mode (gflags=0x08)
    shed = [0x0003, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0080]
    eo9, ec9 = BCM59121Emu(oem), BCM59121Emu(clean)
    eo9.boot(); ec9.boot()
    eo9.bsc_write(mk_live_cfg26(gflags=0x00, shed=shed))
    ec9.bsc_write(mk_live_cfg26(gflags=0x00, shed=shed))
    hw_lo, hw_hi = ec9.mmio.get(0x40006004, 0), ec9.mmio.get(0x40006008, 0)
    assert eo9.mmio.get(0x40006004) == hw_lo
    assert eo9.mmio.get(0x40006008) == hw_hi
    eo9.bsc_write(mk_live_cfg26(gflags=0x08, shed=shed))
    ec9.bsc_write(mk_live_cfg26(gflags=0x08, shed=shed))
    assert eo9.mmio.get(0x40006000) == ec9.mmio.get(0x40006000) == 0
    print(f"  S9  Power-bank HW/SW shed masks      : PASS (HW LO=0x{hw_lo:08x}, HI=0x{hw_hi:08x}; SW=0)")

    # S10: Global Disable pin (SYS_STRAPS bit2=0, gflags=0x20)
    ec10 = BCM59121Emu(clean, global_disable=False)
    ec10.boot()
    ec10.bsc_write(mk_live_cfg26(gflags=0x20))
    ec10.mmio[0x4000F00C] = 0x00  # assert global disable
    ec10.pump(80_000)
    ec10.bsc_write(b"\x8b\x01")
    t10, _ = ec10.bsc_read(139)
    assert all((t10[1 + p * 4 + 3] & 7) == 0 for p in range(8)), "ports not disabled!"
    print("  S10 Global Disable pin enforcement   : PASS (all 8 ports forced Disabled)")

    # S11: 0x26 offset 0x42 = 0xB3 hardware reset
    rst = bytearray(71); rst[0] = 0x26; rst[0x42] = 0xB3
    eo11, ec11 = BCM59121Emu(oem), BCM59121Emu(clean)
    eo11.boot(); ec11.boot()
    eo11.bsc_write(bytes(rst)); ec11.bsc_write(bytes(rst))
    assert eo11.wdt_reset_hit and ec11.wdt_reset_hit
    assert eo11.mmio.get(0x4000B000) == ec11.mmio.get(0x4000B000) == 0x100
    assert (ec11.mmio.get(0xE000E100, 0xFFF) & 0x800) == 0, "Clean did not mask IRQ11 before WDT reset!"
    print("  S11 0x26 reset magic 0xB3 -> HW rst  : PASS (OEM == Clean, IRQ11 masked)")

    # S12: UVLO / OVLO rail cutoff
    for name, v48 in (("UVLO", 0x0250), ("OVLO", 0x03A0)):
        e12 = BCM59121Emu(clean, v48=0x0308)
        e12.boot()
        c12 = bytearray(mk_live_cfg26())
        c12[0x12] = 0x5A  # enable=2 forced-on port 0
        e12.bsc_write(bytes(c12))
        e12.mmio[0x4000C0AC] = v48
        e12.run_irq(e12.irq2_vec)
        e12.pump(80_000)
        assert (e12.mmio.get(0x40002000, 1) & 1) == 0, f"{name} did not shut FET off"
    print("  S12 UVLO (<0x2AA) & OVLO (>0x375)    : PASS (both cut Pass-FET cleanly)")

    # S13: Hostile resilience (Clean strictly better than Stock)
    ec13 = BCM59121Emu(clean, otp_stuck_busy=True)
    ec13.boot(steps=2_000_000)
    assert ec13.mmio.get(0x40008000) == 0x40, "Clean hung on stuck OTP busy!"
    eo13 = BCM59121Emu(oem, otp_stuck_busy=True)
    eo13.boot(steps=2_000_000)
    assert eo13.mmio.get(0x40008000) is None, "OEM unexpectedly bypassed OTP busy"
    ec13z = BCM59121Emu(clean, otp=b"\x00" * 0x200, v48=0x0310)
    ec13z.boot(); ec13z.run_irq(ec13z.irq2_vec)
    assert ec13z.mmio.get(0x4000C044) == 0x0310
    print("  S13 Hostile OTP busy / blank OTP     : PASS (Clean survives; Stock hangs!)")

    # S14: Async 0x40000000 HW detection parity (Stock vs Clean + P01 Low-R + 500 ms abort)
    t14: dict[str, bytes] = {}
    for lbl, img in (("OEM", oem), ("Clean", clean)):
        e14 = BCM59121Emu(img, reset_cause=0x0F, power_bank=0)
        e14.boot()
        e14.bsc_write(mk_live_cfg26(), pump_count=200_000)
        # Stock waits ~500 ms in 0x70a9 before 0x6fe4 -> 0x6c02; Clean starts immediately
        for _ in range(60):
            if all(1 in e14.det_cmds[p] for p in range(8)):
                break
            e14.tick_10ms(1, pump_each=100_000)
        for p in range(8):
            assert 1 in e14.det_cmds[p], f"{lbl} p{p} never started HW detect (cmds={e14.det_cmds[p]})"
        # Port 0: Open (0x10 -> 01 10 30 01); Port 1: Low-R P01/lan23 (0x30 -> 01 30 30 01)
        e14.mmio[0x40000000 + 0] = 0x10
        e14.mmio[0x40000000 + 4] = 0x30
        e14.mmio[0x40007000 + 0] = 0x40
        e14.mmio[0x40007000 + 4] = 0x40
        e14.run_irq(e14.irq3_vecs[0], count=20_000)
        e14.run_irq(e14.irq3_vecs[1], count=20_000)
        e14.pump(200_000)
        e14.bsc_write(b"\x8b\x01")
        t14[lbl], _ = e14.bsc_read(139)
        # Advance 55 SysTicks (550 ms) with NO IRQ5 bit 6 on port 2 -> abort DET_PORT_CMD=2
        e14.tick_10ms(55, pump_each=80_000)
        assert 2 in e14.det_cmds[2], f"{lbl} p2 did not abort detect on 500 ms timeout (cmds={e14.det_cmds[2]})"
    p0_o, p0_c = t14["OEM"][1:5], t14["Clean"][1:5]
    p1_o, p1_c = t14["OEM"][5:9], t14["Clean"][5:9]
    assert p0_o == p0_c == bytes([0x01, 0x10, 0x30, 0x01]), f"p0 mismatch: OEM={p0_o.hex()} Clean={p0_c.hex()}"
    assert p1_o == p1_c == bytes([0x01, 0x30, 0x30, 0x01]), f"p1 mismatch: OEM={p1_o.hex()} Clean={p1_c.hex()}"
    print(f"  S14 Async 0x40000000 HW detect       : PASS (P0={p0_c.hex(' ')}, P1={p1_c.hex(' ')}, timeout abort=2)")

    # S15: Head-to-head OEM vs Clean E2E PoE+ Class-4 PD lifecycle
    #   Detect -> 2-event Class 4 ([1, 2, 1, 2, 0] Mark transitions on ADC_RAW_I mode_i=3!)
    #   -> 0x26+0x8B->0x69 event preservation -> Grant -> Delivering 16x -> MPS Disc
    v_d = i_d = p_d = 0
    for lbl, img in (("OEM", oem), ("Clean", clean)):
        e15 = BCM59121Emu(img, reset_cause=0x0F)
        e15.boot()
        c15 = bytearray(mk_live_cfg26(poe_mode=2))
        c15[0x3A] = 0x80  # Stock M0516 host-managed mode (enables s[3]=6 REQUESTING in 0x54f2)
        e15.bsc_write(bytes(c15), pump_count=200_000)
        for _ in range(60):
            if 1 in e15.det_cmds[0]:
                break
            e15.tick_10ms(1, pump_each=100_000)
        assert 1 in e15.det_cmds[0], f"{lbl} S15 never started detect"
        e15.mmio[0x40000000] = 0x40  # Valid PD
        e15.mmio[0x40007000] = 0x40
        e15.run_irq(e15.irq3_vecs[0], count=20_000)
        e15.pump(120_000)
        # Feed Class-4 current (0x0700) on 12-bit current channel ADC_RAW_I(0) (0x4000C0B0)
        # Step at true silicon 10:1 IRQ2 (1 ms) : SysTick (10 ms) clock ratio for 60 ms!
        e15.mmio[0x4000C0B0] = 0x0700
        for ms in range(60):
            e15.run_irq(e15.irq2_vec, count=80_000)
            if ms % 10 == 9:
                e15.run_irq(e15.systick_vec, count=40_000)
            e15.pump(60_000)
        assert e15.class_cmds[0] == [1, 2, 1, 2, 0], (
            f"{lbl} CLASS_BANK_CTRL[0] Mark sequence mismatch: {e15.class_cmds[0]}"
        )
        # Also send a no-op 0x26 BEFORE 0x8B + SLA+R (exact M0516 poll order) to prove events aren't wiped!
        if lbl == "Clean":
            e15.bsc_write(bytes(c15), pump_count=120_000)
        e15.bsc_write(b"\x8b\x01")
        t15_req, _ = e15.bsc_read(139)
        assert t15_req[1] == 0x61, f"{lbl} Expected s[0]=0x61 (Class 4), got 0x{t15_req[1]:02x}"
        assert (t15_req[2] & 0xF2) == 0x42, f"{lbl} Expected s[1] VALID_PD+REQ (0x42), got 0x{t15_req[2]:02x}"
        assert (t15_req[4] & 7) == 6, f"{lbl} Expected REQUESTING(6), got {t15_req[1:5].hex(' ')}"
        assert (t15_req[0x83] & 0x08) == 0x08, f"{lbl} Missing BCM_HEV_CLASS_REQ event!"
        # Grant power via action_flags[0] = 0x01 (0x80 cleared, 0x01 set) -> verify FET=0x05 on BOTH!
        c15g = bytearray(c15); c15g[0x3A] = 0x01
        e15.bsc_write(bytes(c15g), pump_count=150_000)
        if lbl == "OEM":
            # Stock 0x70dc completes 200 ms re-detect + 51 ms 2-event Class 4 with act0=0x01 -> 0x74ce FET=0x65!
            e15.tick_10ms(22, pump_each=100_000)
            e15.mmio[0x40000000] = 0x40
            e15.mmio[0x40007000] = 0x40
            e15.run_irq(e15.irq3_vecs[0], count=20_000)
            e15.pump(120_000)
            for ms in range(60):
                e15.run_irq(e15.irq2_vec, count=80_000)
                if ms % 10 == 9:
                    e15.run_irq(e15.systick_vec, count=40_000)
                e15.pump(60_000)
        assert (e15.mmio.get(0x40002000, 0) & 5) == 5, f"{lbl} Pass-FET + PoE+ bit2 not enabled on grant!"
        if lbl == "Clean":
            # Ramp-Done (IRQ3 bit 4) with PG=1 (FET bit 8) -> 20 ms settle -> 16x boxcar (>16.2W PoE+ load!)
            e15.mmio[0x40002000] = e15.mmio.get(0x40002000, 0) | 0x100
            e15.mmio[0x40007000] = 0x10
            e15.run_irq(e15.irq3_vecs[0], count=20_000)
            e15.pump(100_000)
            e15.tick_10ms(3, pump_each=60_000)
            e15.mmio[0x4000C0FC] = 0x02  # port 0 mode_i=1
            e15.mmio[0x4000C08C] = 0x0330  # ~54 V
            e15.mmio[0x4000C0B0] = 0x0650  # ~20 W PoE+ load (> 16.2 W 802.3af cap!)
            for _ in range(16):
                e15.run_irq(e15.irq2_vec, count=80_000)
            e15.tick_10ms(3, pump_each=60_000)
            e15.bsc_write(b"\x8b\x01")
            t15_del, _ = e15.bsc_read(139)
            v_d, i_d, _, p_d = struct.unpack_from("<HHHH", t15_del, 0x22)
            assert (t15_del[4] & 7) == 2 and (t15_del[2] & 0x80) == 0x80 and p_d > 162, (
                f"Delivering PoE+ 16x failed: st={t15_del[1:5].hex(' ')} V={v_d} I={i_d} P={p_d}"
            )
            # MPS Disconnect (IRQ3 bit 2) -> FET off, DISC event latched across 0x26+0x8B & cleared on read
            e15.mmio[0x40007000] = 0x04
            e15.run_irq(e15.irq3_vecs[0], count=20_000)
            e15.pump(100_000)
            assert (e15.mmio.get(0x40002000, 1) & 1) == 0, "FET still on after MPS disc!"
            e15.bsc_write(bytes(c15), pump_count=120_000)
            e15.bsc_write(b"\x8b\x01")
            t15_disc, _ = e15.bsc_read(139)
            assert (t15_disc[4] & 7) == 1 and (t15_disc[0x83] & 0x02) == 0x02
            e15.bsc_write(b"\x8b\x01")
            t15_clr, _ = e15.bsc_read(139)
            assert (t15_clr[0x83] & 0x02) == 0, "MPS_DISC event not cleared on read!"
    print(f"  S15 E2E PoE+ Class-4 PD (OEM==Clean) : PASS ([1,2,1,2,0] Mark, V={v_d} I={i_d}mA P={p_d/10:.1f}W -> MPS disc)")

    # S16: Overload 2.51 s fault cooldown & FET PG dropout protection
    e16 = BCM59121Emu(clean, reset_cause=0x0F)
    e16.boot()
    c16 = mk_live_cfg26()
    e16.bsc_write(c16, pump_count=200_000)
    for p in (0, 1):
        e16.mmio[0x40000000 + p * 4] = 0x40
        e16.mmio[0x40007000 + p * 4] = 0x40
        e16.run_irq(e16.irq3_vecs[p], count=20_000)
    e16.pump(120_000)
    e16.mmio[0x4000C0B0] = 0x0700
    e16.mmio[0x4000C0B4] = 0x0700
    for _ in range(130):
        e16.run_irq(e16.systick_vec, count=40_000)
        e16.run_irq(e16.irq2_vec, count=80_000)
        e16.pump(60_000)
    c16g = bytearray(c16); c16g[0x3A] = 0x01; c16g[0x3B] = 0x01
    e16.bsc_write(bytes(c16g), pump_count=120_000)
    for p in (0, 1):
        e16.mmio[0x40002000 + p * 4] = e16.mmio.get(0x40002000 + p * 4, 0) | 0x100
        e16.mmio[0x40007000 + p * 4] = 0x10
        e16.run_irq(e16.irq3_vecs[p], count=20_000)
    e16.pump(120_000)
    # Port 0: Overload (IRQ3 bit 3) -> FET off, retry_cnt=1, 2.51 s cooldown -> Searching & re-detect
    n_det_before = len(e16.det_cmds[0])
    e16.mmio[0x40007000] = 0x08
    e16.run_irq(e16.irq3_vecs[0], count=20_000)
    e16.pump(100_000)
    assert (e16.mmio.get(0x40002000, 1) & 1) == 0
    # Port 1: PG dropout (clear FET bit 8) -> immediate shutdown within 30 ms
    e16.mmio[0x40002004] = e16.mmio.get(0x40002004, 0) & ~0x100
    e16.tick_10ms(4, pump_each=60_000)
    assert (e16.mmio.get(0x40002004, 1) & 1) == 0, "FET stayed on after PG dropout!"
    e16.bsc_write(b"\x8b\x01")
    t16_flt, _ = e16.bsc_read(139)
    assert (t16_flt[4] & 7) == 5 and (t16_flt[8] & 7) == 5 and t16_flt[0x22 + 9] == 1
    e16.tick_10ms(260, pump_each=60_000)
    assert len(e16.det_cmds[0]) > n_det_before and e16.det_cmds[0][-1] == 1
    print("  S16 Overload cooldown & PG dropout   : PASS (2.51 s recovery + PG shutoff)")

    # S17: Head-to-head Performance & Footprint Scorecard
    print("\n--- S17 HEAD-TO-HEAD PERFORMANCE & FOOTPRINT SCORECARD ---")
    metrics: dict[str, dict[str, int]] = {}
    for lbl, img in (("OEM", oem), ("Clean", clean)):
        ep = BCM59121Emu(img, track_perf=True)
        boot_i = ep.boot(steps=400_000)
        w0 = ep.bsc_write(mk_live_cfg26(), pump_count=0)
        irq2_i = ep.run_irq(ep.irq2_vec, count=200_000)
        _, rd_i = ep.bsc_read(139)
        ep.mmio[0x40007000] = 0x89
        irq3_i = ep.run_irq(ep.irq3_vecs[0], count=50_000)
        irq11_i = ep.run_irq(ep.irq11_vec, count=20_000)
        metrics[lbl] = {
            "boot": boot_i,
            "irq0_wr": w0,
            "irq0_rd": rd_i,
            "irq2": irq2_i,
            "irq3": irq3_i,
            "irq11": irq11_i,
            "stack": ep.sp_init - ep.min_sp,
        }
    print(f"  {'Metric':<22} {'Stock B0':>12} {'Clean C23':>12} {'Delta':>14}")
    print(f"  {'-'*22} {'-'*12} {'-'*12} {'-'*14}")
    print(f"  {'Code size (bytes)':<22} {15872:>12,} {clean_code_sz:>12,} {clean_code_sz-15872:>+14,}")
    for key, label in (
        ("stack", "Peak stack used (B)"),
        ("irq0_wr", "IRQ0 0x26 write (i)"),
        ("irq0_rd", "IRQ0 0x69 read (i)"),
        ("irq2", "IRQ2 8ch ADC (i)"),
        ("irq3", "IRQ3 fault W1C (i)"),
        ("irq11", "IRQ11 WDT clr (i)"),
    ):
        o_v, c_v = metrics["OEM"][key], metrics["Clean"][key]
        print(f"  {label:<22} {o_v:>12,} {c_v:>12,} {c_v-o_v:>+14,}")
    print(f"  {'Boot instrs (note*)':<22} {metrics['OEM']['boot']:>12,} {metrics['Clean']['boot']:>12,} {metrics['Clean']['boot']-metrics['OEM']['boot']:>+14,}")
    print("  (*note: boot runs into infinite superloop until step cap)")

    assert clean_code_sz < 15872
    assert metrics["Clean"]["irq0_wr"] < metrics["OEM"]["irq0_wr"], "Clean IRQ0 wr slower than OEM!"
    assert metrics["Clean"]["irq0_rd"] < metrics["OEM"]["irq0_rd"], "Clean IRQ0 rd slower than OEM!"
    assert metrics["Clean"]["irq2"] < metrics["OEM"]["irq2"], "Clean IRQ2 slower than OEM!"
    assert metrics["Clean"]["irq3"] <= metrics["OEM"]["irq3"], "Clean IRQ3 slower than OEM!"
    assert metrics["Clean"]["irq11"] <= metrics["OEM"]["irq11"], "Clean IRQ11 slower than OEM!"
    assert metrics["Clean"]["stack"] <= 320, f"Clean peak stack too high: {metrics['Clean']['stack']} B"

    print("\n=================================================================")
    print("ALL 17/17 ROUND-3 BCM59121 B0 DIFFERENTIAL & PERF TESTS PASSED")
    print("=================================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
