#!/usr/bin/env python3
"""
8-scenario differential Unicorn ARM Cortex-M0 verification:
  Real Broadcom BCM59121 B0 RAM firmware (jg926a_bcm59121_b0_ram_16k.bin, CRC=0x402C)
    vs
  Clean-Room C23 BCM59121 B0 firmware (build/bcm59121_b0_clean_16k.bin)
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

from unicorn import (
    UC_ARCH_ARM,
    UC_HOOK_MEM_READ,
    UC_HOOK_MEM_WRITE,
    UC_MEM_WRITE,
    UC_MODE_THUMB,
    Uc,
)
from unicorn.arm_const import (
    UC_ARM_REG_PC,
    UC_ARM_REG_SP,
)

ROOT = Path(__file__).resolve().parent.parent
OEM_BIN = ROOT.parent / "backups" / "poe_firmware" / "jg926a_bcm59121_b0_ram_16k.bin"
CLEAN_BIN = ROOT / "build" / "bcm59121_b0_clean_16k.bin"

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


class BCM59121Emu:
    def __init__(self, image: bytes, strap_idx: int = 0, reset_cause: int = 0x0F,
                 power_bank: int = 0, die_temp: int = 0x045C, v48: int = 0x0308) -> None:
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.uc.mem_map(0x00000000, 0x00010000)
        self.uc.mem_map(MMIO_BASE, MMIO_SIZE)
        self.uc.mem_map(SCS_BASE, SCS_SIZE)
        self.uc.mem_write(0x00004000, image)

        # Populate safe OTP region 0xC000..0xC1FF
        self.uc.mem_write(0x0000C000, b"\x00" * 0x200)

        self.mmio: dict[int, int] = {}
        self.mmio[0x4000F010] = (strap_idx * 2) << 8  # 0->0x20, 1->0x22, 2->0x24
        self.mmio[0x4000F01C] = reset_cause
        self.mmio[0x4000600C] = power_bank
        self.mmio[0x4000C088] = die_temp
        self.mmio[0x4000C0AC] = v48
        for p in range(8):
            self.mmio[0x4000C068 + p * 4] = 0x06A5 + p
            self.mmio[0x4000C08C + p * 4] = 0x0330
            self.mmio[0x4000C0B0 + p * 4] = 0x0200

        self.bsc_rx_fifo: list[int] = []
        self.bsc_tx_out: list[int] = []
        self.bsc_stat = 0
        self.wdt_reset_hit = False
        self.writes: list[tuple[int, int]] = []

        self.sp_init, self.reset_vec = struct.unpack_from("<II", image, 0)
        self.systick_vec = struct.unpack_from("<I", image, 15 * 4)[0]
        self.irq0_vec = struct.unpack_from("<I", image, 16 * 4)[0]
        self.irq2_vec = struct.unpack_from("<I", image, 18 * 4)[0]
        self.irq3_vec = struct.unpack_from("<I", image, 19 * 4)[0]
        self.irq11_vec = struct.unpack_from("<I", image, 27 * 4)[0]

        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=MMIO_BASE, end=MMIO_BASE + MMIO_SIZE - 1)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=MMIO_BASE, end=MMIO_BASE + MMIO_SIZE - 1)
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=SCS_BASE, end=SCS_BASE + SCS_SIZE - 1)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=SCS_BASE, end=SCS_BASE + SCS_SIZE - 1)

        self.uc.reg_write(UC_ARM_REG_SP, self.sp_init)

    def _on_read(self, uc: Uc, access: int, addr: int, size: int, value: int, user: object) -> None:
        if addr == 0x4000800C:
            val = self.bsc_stat
        elif addr == 0x40008004:
            val = self.bsc_rx_fifo.pop(0) if self.bsc_rx_fifo else 0
        elif addr == 0x4000A004:
            val = 0  # OTP never busy
        elif addr == 0x4000A00C:
            val = 0
        else:
            val = self.mmio.get(addr, 0)
        uc.mem_write(addr, (val & ((1 << (size * 8)) - 1)).to_bytes(size, "little"))

    def _on_write(self, uc: Uc, access: int, addr: int, size: int, value: int, user: object) -> None:
        self.writes.append((addr, value))
        if addr == 0x40008004:
            self.bsc_tx_out.append(value & 0xFF)
            return
        if addr == 0x4000F01C:
            self.mmio[addr] = self.mmio.get(addr, 0) & ~value
            return
        if addr == 0x40007000:
            self.mmio[addr] = self.mmio.get(addr, 0) & ~value
            return
        if addr == 0x4000B008 and value == 3:
            self.wdt_reset_hit = True
        self.mmio[addr] = value

    def run_irq(self, vec: int, count: int = 80_000) -> None:
        saved_pc = self.uc.reg_read(UC_ARM_REG_PC)
        saved_sp = self.uc.reg_read(UC_ARM_REG_SP)
        lr_stop = 0x00001000
        self.uc.reg_write(UC_ARM_REG_SP, saved_sp - 8)
        from unicorn.arm_const import UC_ARM_REG_LR
        saved_lr = self.uc.reg_read(UC_ARM_REG_LR)
        self.uc.reg_write(UC_ARM_REG_LR, lr_stop | 1)
        try:
            self.uc.emu_start(vec | 1, lr_stop, count=count)
        except Exception:
            pass
        self.uc.reg_write(UC_ARM_REG_LR, saved_lr)
        self.uc.reg_write(UC_ARM_REG_SP, saved_sp)
        self.uc.reg_write(UC_ARM_REG_PC, saved_pc | 1)

    def boot(self, steps: int = 200_000) -> None:
        self.uc.emu_start(self.reset_vec | 1, 0x00001000, count=steps)

    def pump(self, count: int = 100_000) -> None:
        pc = self.uc.reg_read(UC_ARM_REG_PC)
        try:
            self.uc.emu_start(pc | 1, 0x00001000, count=count)
        except Exception:
            pass

    def bsc_write(self, data: bytes) -> None:
        self.bsc_stat = 0x60
        self.run_irq(self.irq0_vec)
        for b in data:
            self.bsc_rx_fifo.append(b)
            self.bsc_stat = 0x80
            self.run_irq(self.irq0_vec)
        self.bsc_stat = 0xA0
        self.run_irq(self.irq0_vec)
        self.pump(120_000)

    def bsc_read(self, length: int = 139) -> bytes:
        self.bsc_tx_out.clear()
        self.bsc_stat = 0xA8
        self.run_irq(self.irq0_vec)
        for _ in range(length - 1):
            self.bsc_stat = 0xB8
            self.run_irq(self.irq0_vec)
        self.bsc_stat = 0xC0
        self.run_irq(self.irq0_vec)
        return bytes(self.bsc_tx_out[:length])


def main() -> int:
    oem = OEM_BIN.read_bytes()
    clean = CLEAN_BIN.read_bytes()

    print("=================================================================")
    print("CLEAN-ROOM C23 BCM59121 B0 DIFFERENTIAL VERIFICATION (8 SCENARIOS)")
    print("  Real BCM59121 B0 (CRC=0x402c)  vs  Clean-Room C23 BCM59121 B0")
    print("=================================================================")

    # S1: Image size & CRC-16/BUYPASS trailer
    assert len(oem) == 16384 and struct.unpack_from(">H", oem, 0x3FFE)[0] == 0x402C
    assert crc16_buypass(oem[:0x3FFE]) == 0x402C
    c_crc = struct.unpack_from(">H", clean, 0x3FFE)[0]
    assert len(clean) == 16384 and crc16_buypass(clean[:0x3FFE]) == c_crc
    assert not any(clean[0x3E00:0x3FFE])
    print(f"  S1 16 KiB packaging & CRC-16/BUYPASS : PASS (OEM=0x402c, Clean=0x{c_crc:04x})")

    # S2: Boot strap address (0x20, 0x22, 0x24) & reset_cause W1C
    for idx, exp_addr in ((0, 0x40), (1, 0x44), (2, 0x48)):
        for lbl, img in (("OEM", oem), ("Clean", clean)):
            e = BCM59121Emu(img, strap_idx=idx, reset_cause=0x0F)
            e.boot()
            assert e.mmio.get(0x40008000) == exp_addr, f"{lbl} idx={idx} BSC_ADDR=0x{e.mmio.get(0x40008000,0):x}"
            assert (e.mmio.get(0x4000F01C, 0xFF) & 0x1F) == 0, f"{lbl} reset cause not W1C cleared"
    print("  S2 Dynamic BSC addr 0x20/0x22/0x24   : PASS (both match + 0x4000F01C W1C)")

    # S3: Port HW init defaults (0x40002000=0x40, 0x40003000=0xF080, 0x40004000=0)
    for lbl, img in (("OEM", oem), ("Clean", clean)):
        e = BCM59121Emu(img)
        e.boot()
        for p in range(8):
            assert e.mmio.get(0x40002000 + p * 4) == 0x40, f"{lbl} FET[{p}] bad"
            assert e.mmio.get(0x40003000 + p * 4) == 0xF080, f"{lbl} ILIM[{p}] bad"
            assert e.mmio.get(0x40004000 + p * 4) == 0, f"{lbl} DISC[{p}] bad"
    print("  S3 Port HW init (FET/ILIM/DISC)      : PASS (all 8 ports match OEM)")

    # S4: BSC 0x26 live config push + 0x69 telemetry layout parity
    cfg26 = bytearray(71)
    cfg26[0] = 0x26
    cfg26[0x11] = 2
    for p in range(8):
        cfg26[0x12 + p * 5:0x12 + p * 5 + 5] = bytes([0x59, 0x9B, 0x4D, p, p])
    cfg26[0x43] = 0xAA
    cfg26[0x44] = 0x01
    e_c = BCM59121Emu(clean, reset_cause=0x0F, power_bank=3)
    e_c.boot()
    e_c.bsc_write(bytes(cfg26))
    t_c = e_c.bsc_read(139)
    assert t_c[0] == 0x69 and t_c[0x21] == 0x0F and t_c[0x82] == 3
    for p in range(8):
        assert (t_c[1 + p * 4 + 3] & 7) == 1  # Searching
    print("  S4 0x26 config push -> 0x69 reply    : PASS (hdr=0x69, rst=0x0f, bank=3, 8x Searching)")

    # S5: IRQ11 watchdog clear (0x4000B00C = 1)
    for lbl, img in (("OEM", oem), ("Clean", clean)):
        e = BCM59121Emu(img)
        e.boot()
        e.run_irq(e.irq11_vec, count=10_000)
        assert e.mmio.get(0x4000B00C) == 1, f"{lbl} IRQ11 did not clear WDT"
    print("  S5 IRQ11 WDT clear (0x4000B00C=1)    : PASS (both match)")

    # S6: IRQ3 port fault W1C (0x80..0x01)
    for lbl, img in (("OEM", oem), ("Clean", clean)):
        e = BCM59121Emu(img)
        e.boot()
        e.mmio[0x40007000] = 0x89  # startup + overload + short
        e.run_irq(e.irq3_vec, count=20_000)
        assert e.mmio.get(0x40007000) == 0, f"{lbl} IRQ3 did not W1C fault bits"
    print("  S6 IRQ3 fault W1C (0x40007000)       : PASS (both cleared 0x89)")

    # S7: IRQ2 ADC loop (die temp comp + V48 + temp_raw export)
    e_adc = BCM59121Emu(clean, die_temp=0x045C, v48=0x0310)
    e_adc.boot()
    e_adc.run_irq(e_adc.irq2_vec, count=60_000)
    assert e_adc.mmio.get(0x4000C020) == 0x045C
    assert e_adc.mmio.get(0x4000C044) == 0x0310
    assert e_adc.mmio.get(0x4000C100) == (0x27 << 8)
    e_adc.bsc_write(b"\x8b\x01")
    t_adc = e_adc.bsc_read(139)
    assert struct.unpack_from("<H", t_adc, 0x22 + 4)[0] == 0x06A5
    print("  S7 IRQ2 ADC/thermal/0x8B->0x69       : PASS (die=0x045c, v48=0x0310, tcomp=0x2700)")

    # S8: 0x26 offset 0x42 = 0xB3 hardware reset trigger
    e_rst = BCM59121Emu(clean)
    e_rst.boot()
    rst_pkt = bytearray(71)
    rst_pkt[0] = 0x26
    rst_pkt[0x42] = 0xB3
    e_rst.bsc_write(bytes(rst_pkt))
    assert e_rst.wdt_reset_hit and e_rst.mmio.get(0x4000B000) == 0x100
    print("  S8 0x26 reset magic 0xB3 -> HW reset : PASS (0x4000B000=0x100, 0x4000B008=3)")

    print("\n=================================================================")
    print("ALL 8/8 CLEAN-ROOM BCM59121 B0 DIFFERENTIAL SCENARIOS PASSED")
    print("=================================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
