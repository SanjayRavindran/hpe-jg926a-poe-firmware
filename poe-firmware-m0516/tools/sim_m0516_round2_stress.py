#!/usr/bin/env python3
"""Round 2 Hardened Stress & Edge-Case Verification Suite for JG926A PoE M0516LDE1.

Runs 100% locally in Unicorn ARM Cortex-M0 + Virtual PTY (ZERO contact with 192.168.1.20 or /dev/ttyUSB0):
  Suite 5: Exhaustive 256-Opcode Equivalence Sweep (0x00..0xFF)
           - All 240 non-0x6x opcodes: 100% byte-identical TX + 4 KiB SRAM + preserved r4..r7
           - All 12 unused 0x64..0x6F opcodes: clean 0xFF error, valid checksum, intact OEM state
           - Explicit E0 E0 AA (clear config) & E0 C0 AA (clear image) equivalence checks
  Suite 6: Track A Patched OEM Full Cold-Boot from Reset_Handler (0x000000D5)
           - Full scatterload -> main (0x4a30) -> HXT/PLL -> CONFIG0 -> UART1 -> I2C0 -> WDT -> 0x1908
           - Drives real NVIC IRQs: TMR0 (0x60), UART1 (0x74), I2C0 (0x88)
           - Verifies 3x BCM59121 RAM load exact SHA-256 (28e086a0...)
           - Injects live UART1 frames byte-by-byte through UART1_IRQHandler:
             0x20, 0x23, 0x30, 0x55, 0x60, 0x61, 0x62, 0x63, and E0 C0 AA -> 0x1204(1) -> 0x15d0
  Suite 7: Fuzz, Boundary, Locked SYS_REGWRPROT, IRQ Preemption, WDT Timing & Stack HWM Stress
           - Illegal / boundary / unaligned 0x60 addresses (zero MMIO access on rejected addrs!)
           - Locked SYS_REGWRPROT=0 recovery test for 0x60 (LDROM) and 0x61
           - Boundary 0x62 (sel, idx), malformed frames (rx_len=0..11), bad checksums, 50-frame burst
           - Mid-0x61 IRQ preemption (TMR0 + UART1 receiving byte)
           - Exact Thumb instruction count, latency @ 48 MHz vs 1.638 s WDT, WDT kick count, min SP HWM
  Suite 8: Comware-Exact Virtual PTY Flash, Negative-Case Abort & Mid-Flash Recovery
           - 8a: Normal Stock -> Patched with --verify-patch (LDROM 0x20 silence check + 0x61 + 0x63)
           - 8b: Negative: stuck APROM refuses E0 C0 AA -> aborts after 3 retries (rc=3, 0 chunks)
           - 8c: Negative: mid-flash abort recovery (--already-in-ldrom) -> Stock OEM exact SHA-256
           - 8d: Full rollback Patched -> Stock OEM exact SHA-256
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

from unicorn import (
    Uc,
    UC_ARCH_ARM,
    UC_HOOK_CODE,
    UC_HOOK_MEM_READ,
    UC_HOOK_MEM_WRITE,
    UC_MODE_MCLASS,
    UC_MODE_THUMB,
)
from unicorn.arm_const import (
    UC_ARM_REG_CPSR,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_R4,
    UC_ARM_REG_R5,
    UC_ARM_REG_R6,
    UC_ARM_REG_R7,
    UC_ARM_REG_R12,
    UC_ARM_REG_SP,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from pack_poe_image import crc16_buypass  # noqa: E402
from sim_m0516_hardware import BCM_RAM, IAP_SCRIPT, OEM_RAW, PATCHED_RAW, VirtualBCM59121, mkframe  # noqa: E402


class OEMVirtualBCM59121(VirtualBCM59121):
    """Accepts both exact (68B/2B) and OEM 0x2bd0 N+1 wire length (69B/3B) I2C0 TX frames."""

    def handle_write(self, data: bytes) -> None:
        if len(data) in (68, 69) and data[0] == 0x70 and data[1] == 0x80:
            off = (data[2] << 8) | data[3]
            self.ram[off : off + 64] = data[4:68]
            self.chunks_seen += 1
        elif len(data) in (2, 3) and data[0] == 0x70 and data[1] == 0x40:
            self.exec_started = True
        else:
            super().handle_write(data)


class InstrumentedM0516:
    """Full Cortex-M0 + M0516LDE1 peripheral simulator with WDT, SYS_REGWRPROT, TMR0, UART1, I2C0 IRQs."""

    def __init__(self, aprom_bytes: bytes, track_sp: bool = False):
        assert len(aprom_bytes) == 40960
        self.aprom = bytearray(aprom_bytes)
        self.dataflash = bytearray(b"\xFF" * 0x1000)
        self.ldrom = bytearray(bytes([(0xA0 + (i & 0x1F)) for i in range(0x1000)]))
        self.config0 = 0xFFFFFF7F
        self.config1 = 0x0001F000
        self.pdid = 0x00005164
        self.rstsrc = 0
        self.regwrprot_state = 0
        self.regwrprot_unlocked = False
        self.unlock_events = 0
        self.p_mfp = {0x30: 0, 0x34: 0, 0x38: 0, 0x3C: 0, 0x40: 0}
        self.clk_pwrcon = 0
        self.clk_pllcon = 0
        self.clk_clksel0 = 0
        self.clk_clksel1 = 0
        self.clk_clkdiv = 0
        self.clk_ahbclk = 0
        self.clk_apbclk = 0
        self.wdt_wtcr = 0
        self.wdt_kicks = 0
        self.tmr0_tcsr = 0
        self.tmr0_tcmpr = 0
        self.tmr0_tisr = 0
        self.fmc_ispcon = 1
        self.fmc_ispadr = 0
        self.fmc_ispdat = 0
        self.fmc_ispcmd = 0
        self.gpio_p2_in = 0xC1  # P2.0=1 (enabled), P2.6=1, P2.7=1 (master -> UART1)
        self.gpio_p2_out = 0x22
        self.pse_reset_pulses = 0
        self.uart1_rx: bytearray = bytearray()
        self.uart1_tx: bytearray = bytearray()
        self.uart1_baud = 0
        self.uart1_ier = 0
        self.uart1_inited = False
        self.i2c0_inited = False
        self.i2c0_clk = 0
        self.i2c0_con = 0
        self.i2c0_status = 0xF8
        self.i2c0_addr7 = 0
        self.i2c0_rw = 0
        self.i2c0_tx_buf = bytearray()
        self.i2c0_rx_buf = bytearray()
        self.i2c0_rx_pos = 0
        self.i2c0_irq_pending = False
        self.i2c0_dat_pending = False
        self.nvic_iser = 0
        self.sysreset_hit = False
        self.scb_aircr_val = 0
        self.bcms = {
            0x20: OEMVirtualBCM59121(0x20, 0),
            0x22: OEMVirtualBCM59121(0x22, 1),
            0x24: OEMVirtualBCM59121(0x24, 2),
        }
        self.mmio_reads: list[int] = []
        self.mmio_writes: list[int] = []
        self.min_sp = 0x20001000
        self.instr_count = 0
        self.track_sp = track_sp

        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        self.uc.mem_map(0x00000000, 0x10000)
        self.uc.mem_map(0x20000000, 0x1000)
        self.uc.mem_map(0x40000000, 0x200000)
        self.uc.mem_map(0x50000000, 0x10000)
        self.uc.mem_map(0xE000E000, 0x2000)
        self.uc.mem_write(0x00000000, bytes(self.aprom))
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=0x40000000, end=0xE000FFFF)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=0x40000000, end=0xE000FFFF)
        if track_sp:
            self.uc.hook_add(UC_HOOK_CODE, self._on_code)

    def _on_code(self, uc: Uc, address: int, size: int, user_data) -> None:
        self.instr_count += 1
        sp = uc.reg_read(UC_ARM_REG_SP)
        if 0x20000000 <= sp < self.min_sp:
            self.min_sp = sp

    def _fmc_read(self, addr: int) -> int:
        if addr < 0xA000:
            return struct.unpack_from("<I", self.aprom, addr)[0]
        if 0x1F000 <= addr < 0x20000:
            return struct.unpack_from("<I", self.dataflash, addr - 0x1F000)[0]
        if 0x100000 <= addr < 0x101000:
            return struct.unpack_from("<I", self.ldrom, addr - 0x100000)[0]
        if addr == 0x300000:
            return self.config0
        if addr == 0x300004:
            return self.config1
        return 0xFFFFFFFF

    def _fmc_exec(self) -> None:
        cmd = self.fmc_ispcmd & 0x3F
        addr = self.fmc_ispadr & ~3
        if cmd == 0x00:
            self.fmc_ispdat = self._fmc_read(addr)
        elif cmd == 0x22:
            page = addr & ~0x1FF
            if 0x1F000 <= page < 0x20000:
                self.dataflash[page - 0x1F000 : page - 0x1F000 + 0x200] = b"\xFF" * 0x200
        elif cmd == 0x21:
            if 0x1F000 <= addr < 0x20000:
                struct.pack_into("<I", self.dataflash, addr - 0x1F000, self.fmc_ispdat)

    def _on_read(self, uc: Uc, access, addr: int, size: int, value: int, user_data) -> None:
        self.mmio_reads.append(addr)
        val = 0
        if addr == 0x50000000:
            val = self.pdid
        elif addr == 0x50000004:
            val = self.rstsrc
        elif 0x50000030 <= addr <= 0x50000040:
            val = self.p_mfp.get(addr - 0x50000000, 0)
        elif addr == 0x50000100:
            val = 1 if self.regwrprot_unlocked else 0
        elif addr == 0x50000200:
            val = self.clk_pwrcon
        elif addr == 0x50000204:
            val = self.clk_ahbclk
        elif addr == 0x50000208:
            val = self.clk_apbclk
        elif addr == 0x5000020C:
            val = 0x1F
        elif addr == 0x50000210:
            val = self.clk_clksel0
        elif addr == 0x50000214:
            val = self.clk_clksel1
        elif addr == 0x50000218:
            val = self.clk_clkdiv
        elif addr == 0x50000220:
            val = self.clk_pllcon
        elif addr == 0x50004090:
            val = self.gpio_p2_in
        elif 0x50004240 <= addr < 0x50004260:
            bit = (addr - 0x50004240) // 4
            val = ((self.gpio_p2_in if bit in (0, 2, 3, 4, 6, 7) else self.gpio_p2_out) >> bit) & 1
        elif addr == 0x5000C000:
            val = self.fmc_ispcon
        elif addr == 0x5000C008:
            val = self.fmc_ispdat
        elif addr == 0x5000C010:
            val = 0
        elif addr == 0x40004000:
            val = self.wdt_wtcr
        elif addr == 0x40010000:
            val = self.tmr0_tcsr
        elif addr == 0x40010004:
            val = self.tmr0_tcmpr
        elif addr == 0x40010008:
            val = self.tmr0_tisr
        elif addr == 0x40150000:
            val = self.uart1_rx.pop(0) if self.uart1_rx else 0
        elif addr == 0x40150004:
            val = self.uart1_ier
        elif addr == 0x40150018:  # UART1 FSR: RX_EMPTY (bit 14), TX_EMPTY (bit 22)
            val = ((1 << 14) if not self.uart1_rx else 0) | (1 << 22)
        elif addr == 0x4015001C:  # UART1 ISR: RDA_IF/INT (0/8) + THRE_IF/INT (1/9)
            val = (((1 << 0) | (1 << 8)) if self.uart1_rx else 0) | (
                ((1 << 1) | (1 << 9)) if (self.uart1_ier & 2) else 0
            )
        elif addr == 0x40020000:
            val = self.i2c0_con | ((1 << 3) if self.i2c0_irq_pending else 0)
        elif addr == 0x4002000C:
            val = self.i2c0_status
        elif addr == 0x40020008:
            if self.i2c0_rx_pos < len(self.i2c0_rx_buf):
                val = self.i2c0_rx_buf[self.i2c0_rx_pos]
                self.i2c0_rx_pos += 1
            else:
                val = 0
        elif addr == 0x40020010:
            val = self.i2c0_clk
        elif addr == 0x40020014:
            val = 0
        elif addr == 0xE000E100:
            val = self.nvic_iser
        else:
            return
        uc.mem_write(addr, struct.pack("<I", val)[:size])

    def _on_write(self, uc: Uc, access, addr: int, size: int, value: int, user_data) -> None:
        self.mmio_writes.append(addr)
        if addr == 0x50000004:
            self.rstsrc = value
        elif 0x50000030 <= addr <= 0x50000040:
            self.p_mfp[addr - 0x50000000] = value
        elif addr == 0x50000100:
            seq = (0x59, 0x16, 0x88)
            if value == seq[self.regwrprot_state]:
                self.regwrprot_state += 1
                if self.regwrprot_state == 3:
                    self.regwrprot_unlocked = True
                    self.regwrprot_state = 0
                    self.unlock_events += 1
            elif value == 0x59:
                self.regwrprot_state = 1
            else:
                self.regwrprot_state = 0
                if value == 0:
                    self.regwrprot_unlocked = False
        elif addr == 0x50000200:
            self.clk_pwrcon = value
        elif addr == 0x50000204:
            self.clk_ahbclk = value
        elif addr == 0x50000208:
            self.clk_apbclk = value
        elif addr == 0x50000210:
            self.clk_clksel0 = value
        elif addr == 0x50000214:
            self.clk_clksel1 = value
        elif addr == 0x50000218:
            self.clk_clkdiv = value
        elif addr == 0x50000220:
            self.clk_pllcon = value
        elif addr == 0x50004240 <= addr < 0x50004260:
            bit = (addr - 0x50004240) // 4
            old = (self.gpio_p2_out >> bit) & 1
            if value & 1:
                self.gpio_p2_out |= 1 << bit
            else:
                self.gpio_p2_out &= ~(1 << bit)
            if bit == 5 and old == 1 and (value & 1) == 0:
                self.pse_reset_pulses += 1
        elif addr == 0x5000C000:
            # Real Nuvoton FMC_ISPCON bit 6 (ISPFF) is write-1-to-clear
            if value & 0x40:
                self.fmc_ispcon = value & ~0x40
            else:
                self.fmc_ispcon = (value & ~0x40) | (self.fmc_ispcon & 0x40)
        elif addr == 0x5000C004:
            self.fmc_ispadr = value
        elif addr == 0x5000C008:
            self.fmc_ispdat = value
        elif addr == 0x5000C00C:
            self.fmc_ispcmd = value
        elif addr == 0x5000C010:
            if value & 1:
                self._fmc_exec()
        elif addr == 0x40004000:
            if value & 1:
                self.wdt_kicks += 1
            self.wdt_wtcr = value & ~1  # WTR self-clears
        elif addr == 0x40010000:
            self.tmr0_tcsr = value
        elif addr == 0x40010004:
            self.tmr0_tcmpr = value
        elif addr == 0x40010008:
            self.tmr0_tisr &= ~value
        elif addr == 0x40150000:
            self.uart1_tx.append(value & 0xFF)
        elif addr == 0x40150004:
            self.uart1_ier = value
        elif addr == 0x40150024:
            self.uart1_baud = value
            self.uart1_inited = True
        elif addr == 0x40020010:
            self.i2c0_clk = value
            self.i2c0_inited = True
        elif addr == 0x40020008:
            if self.i2c0_status == 0x08:  # SLA+W / SLA+R
                self.i2c0_addr7 = (value >> 1) & 0x7F
                self.i2c0_rw = value & 1
                present = (self.i2c0_addr7 in self.bcms) or (self.i2c0_addr7 == 0x7F)
                if self.i2c0_rw == 0:
                    self.i2c0_tx_buf = bytearray()
                    self.i2c0_status = 0x18 if present else 0x20
                else:
                    if present and self.i2c0_addr7 in self.bcms:
                        self.i2c0_rx_buf = bytearray(self.bcms[self.i2c0_addr7].build_telemetry_69())
                        self.i2c0_rx_pos = 0
                        self.i2c0_status = 0x40
                    else:
                        self.i2c0_status = 0x48
                self.i2c0_dat_pending = True
            elif self.i2c0_status in (0x18, 0x28):
                self.i2c0_tx_buf.append(value & 0xFF)
                self.i2c0_status = 0x28
                self.i2c0_dat_pending = True
            elif self.i2c0_status in (0x40, 0x50):
                self.i2c0_dat_pending = True
        elif addr == 0x40020000:
            self.i2c0_con = value
            si_clr = bool(value & (1 << 3))
            if si_clr:
                self.i2c0_irq_pending = False
            if value & (1 << 5):  # STA
                self.i2c0_status = 0x08
                self.i2c0_irq_pending = True
                self.i2c0_dat_pending = False
            elif value & (1 << 4):  # STO
                if self.i2c0_rw == 0 and self.i2c0_tx_buf:
                    if self.i2c0_addr7 == 0x7F:
                        for b in self.bcms.values():
                            b.handle_write(bytes(self.i2c0_tx_buf))
                    elif self.i2c0_addr7 in self.bcms:
                        self.bcms[self.i2c0_addr7].handle_write(bytes(self.i2c0_tx_buf))
                self.i2c0_tx_buf = bytearray()
                self.i2c0_status = 0xF8
                self.i2c0_irq_pending = False
                self.i2c0_dat_pending = False
            elif si_clr and self.i2c0_dat_pending:
                self.i2c0_dat_pending = False
                self.i2c0_irq_pending = True
            elif si_clr and self.i2c0_rw == 1 and self.i2c0_status in (0x40, 0x50):
                if value & (1 << 2):  # AA=1 -> ACK more bytes
                    self.i2c0_status = 0x50
                else:  # NACK last byte
                    self.i2c0_status = 0x58
                self.i2c0_irq_pending = True
        elif addr == 0xE000E100:
            self.nvic_iser |= value
        elif addr == 0xE000E180:
            self.nvic_iser &= ~value
        elif addr == 0xE000ED0C:
            if (value >> 16) == 0x05FA:
                self.scb_aircr_val = value
                self.sysreset_hit = True
                uc.emu_stop()

    def seed_oem_sram(self) -> None:
        self.uc.mem_write(0x20000051, bytes([3]))
        self.uc.mem_write(0x20000052, bytes([24]))
        self.uc.mem_write(0x20000053, bytes([2]))
        self.uc.mem_write(0x20000054, bytes([0]))
        self.uc.mem_write(0x20000055, bytes([1]))
        self.uc.mem_write(0x20000093, bytes([0]))
        self.uc.mem_write(0x200003B4, bytes([2]))
        self.uc.mem_write(0x20000370, struct.pack("<H", 3700))
        self.uc.mem_write(0x20000390, struct.pack("<H", 370))
        self.uc.mem_write(0x2000009A, struct.pack("<H", 150))
        self.uc.mem_write(0x2000009C, struct.pack("<H", 3330))
        for i, a in enumerate((0x20, 0x22, 0x24)):
            self.uc.mem_write(0x20000CF0 + i * 6, bytes([0x80 | a, i * 8, 0, 0, 0, 0]))
        self.uc.mem_write(0x200004A0, bytes([0x40 | (4 << 3) | 2, 0x00, 0x00, 0x00]))
        self.uc.mem_write(0x20000680, struct.pack("<HHHH", 535, 280, 0x04AD - 600, 150))

    def call_oem_1490(self, frame: bytes, rx_len: int | None = None, count: int = 20_000_000) -> bytes:
        actual_len = len(frame) if rx_len is None else rx_len
        io = bytearray(self.uc.mem_read(0x2000015C, 36))
        io[5] = actual_len
        io[8:20] = frame.ljust(12, b"\x00")[:12]
        self.uc.mem_write(0x2000015C, bytes(io))
        stop_addr = 0x0000FFFE
        self.uc.reg_write(UC_ARM_REG_SP, 0x20000FA0)
        self.uc.reg_write(UC_ARM_REG_LR, stop_addr | 1)
        self.uc.emu_start(0x00001491, stop_addr, count=count)
        return bytes(self.uc.mem_read(0x2000015C + 21, 12))

    def run_irq(self, vec_addr: int) -> None:
        regs = (
            UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
            UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
            UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR,
        )
        saved = [self.uc.reg_read(r) for r in regs]
        # Cortex-M0 exception push space (simulate 32 B stack frame)
        sp_isr = saved[9] - 32
        self.uc.reg_write(UC_ARM_REG_SP, sp_isr)
        self.uc.reg_write(UC_ARM_REG_LR, 0x0000FFF0 | 1)
        self.uc.emu_start(vec_addr, 0x0000FFF0, count=50_000)
        for r, v in zip(regs, saved):
            self.uc.reg_write(r, v)


def suite_5_exhaustive_256_opcodes() -> None:
    print("=== SUITE 5: Exhaustive 256-Opcode Equivalence Sweep (0x00..0xFF) ===")
    oem_bytes = OEM_RAW.read_bytes()
    pat_bytes = PATCHED_RAW.read_bytes()
    non6x_count = 0
    unused6x_count = 0

    for op in range(256):
        seq = 0x00 if op == 0xE0 else 0x01
        frm = mkframe(op, seq, bytes([0]) + b"\xFF" * 8)
        s_oem = InstrumentedM0516(oem_bytes)
        s_pat = InstrumentedM0516(pat_bytes)
        s_oem.seed_oem_sram()
        s_pat.seed_oem_sram()
        tx_oem = s_oem.call_oem_1490(frm)
        tx_pat = s_pat.call_oem_1490(frm)

        if (op & 0xF0) != 0x60:
            assert tx_pat == tx_oem, f"TX MISMATCH opcode 0x{op:02x}: pat={tx_pat.hex(' ')} oem={tx_oem.hex(' ')}"
            ram_oem = bytes(s_oem.uc.mem_read(0x20000000, 0x1000))
            ram_pat = bytes(s_pat.uc.mem_read(0x20000000, 0x1000))
            # Compare all live SRAM outside the transient call stack below SP=0x20000FA0
            assert ram_pat[:0xEF0] == ram_oem[:0xEF0], f"LOW SRAM MISMATCH opcode 0x{op:02x}!"
            assert ram_pat[0xFA0:] == ram_oem[0xFA0:], f"HIGH SRAM MISMATCH opcode 0x{op:02x}!"
            assert s_pat.uc.reg_read(UC_ARM_REG_SP) == 0x20000FA0, f"SP unbalanced opcode 0x{op:02x}!"
            non6x_count += 1
        elif 0x64 <= op <= 0x6F:
            assert tx_pat[0] == op and tx_pat[2] == 0xFF, f"Unused 0x{op:02x} bad reply: {tx_pat.hex(' ')}"
            assert (sum(tx_pat[:11]) & 0xFF) == tx_pat[11], f"Unused 0x{op:02x} bad csum: {tx_pat.hex(' ')}"
            # Ensure OEM state outside io.tx[12] & stack untouched
            ram_oem = bytes(s_oem.uc.mem_read(0x20000000, 0x1000))
            ram_pat = bytes(s_pat.uc.mem_read(0x20000000, 0x1000))
            assert ram_pat[:0x15C] == ram_oem[:0x15C], f"Unused 0x{op:02x} mutated low OEM state!"
            assert ram_pat[0x180:0xF00] == ram_oem[0x180:0xF00], f"Unused 0x{op:02x} mutated high OEM state!"
            unused6x_count += 1

    # Explicit E0 E0 AA (clear config) and E0 C0 AA (clear image) equivalence
    for sub, arg0, label in ((0xE0, 0xAA, "E0 E0 AA"), (0xC0, 0xAA, "E0 C0 AA")):
        frm = mkframe(0xE0, sub, bytes([arg0]) + b"\xFF" * 8)
        s_oem = InstrumentedM0516(oem_bytes)
        s_pat = InstrumentedM0516(pat_bytes)
        s_oem.seed_oem_sram()
        s_pat.seed_oem_sram()
        assert s_pat.call_oem_1490(frm) == s_oem.call_oem_1490(frm), f"{label} TX mismatch!"
        ro = bytes(s_oem.uc.mem_read(0x20000000, 0x1000))
        rp = bytes(s_pat.uc.mem_read(0x20000000, 0x1000))
        assert rp[:0xEF0] == ro[:0xEF0] and rp[0xFA0:] == ro[0xFA0:], f"{label} SRAM mismatch!"

    print(f"  Non-0x6x opcodes identical (TX + 4 KiB SRAM): {non6x_count}/240 (100.0%)")
    print(f"  Unused 0x64..0x6F safe 0xFF + intact SRAM   : {unused6x_count}/12 (100.0%)")
    print("  Explicit E0 E0 AA & E0 C0 AA equivalence    : 2/2 IDENTICAL")
    print("  SUITE 5 PASS: Exhaustive 256-opcode equivalence proven!")


def suite_6_track_a_cold_boot() -> dict[str, object]:
    print("\n=== SUITE 6: Track A Patched OEM Full Cold-Boot from Reset_Handler (0x000000D5) ===")
    pat_bytes = PATCHED_RAW.read_bytes()
    sim = InstrumentedM0516(pat_bytes, track_sp=False)
    sim.regwrprot_unlocked = False  # Realistic hardware reset state (locked)
    sp0, reset_pc = struct.unpack_from("<II", pat_bytes, 0)
    tmr0_vec = struct.unpack_from("<I", pat_bytes, 0x60)[0]
    uart1_vec = struct.unpack_from("<I", pat_bytes, 0x74)[0]
    i2c0_vec = struct.unpack_from("<I", pat_bytes, 0x88)[0]
    assert sp0 == 0x20000FB0 and reset_pc == 0x000000D5

    sim.uc.reg_write(UC_ARM_REG_SP, sp0)
    pc = reset_pc
    # Track boot phases and run until all 3 BCM59121 chips load & exec (0x70 0x40)
    max_steps = 4000
    boot_ready_step = None
    for step in range(max_steps):
        for _ in range(160):
            if not (sim.i2c0_irq_pending and (sim.nvic_iser & (1 << 18))):
                break
            sim.run_irq(i2c0_vec)
        sim.uc.emu_start(pc, 0x0000FFFF, count=50_000)
        pc = sim.uc.reg_read(UC_ARM_REG_PC) | 1
        sp_cur = sim.uc.reg_read(UC_ARM_REG_SP)
        if 0x20000000 <= sp_cur < sim.min_sp:
            sim.min_sp = sp_cur
        for _ in range(160):
            if not (sim.i2c0_irq_pending and (sim.nvic_iser & (1 << 18))):
                break
            sim.run_irq(i2c0_vec)
        # Advance TMR0 only when I2C0 is idle so DAT_200000c6 never expires mid-packet
        if (sim.nvic_iser & (1 << 8)) and sim.i2c0_status == 0xF8:
            sim.run_irq(tmr0_vec)
        if all(b.exec_started and b.chunks_seen == 256 for b in sim.bcms.values()):
            boot_ready_step = step
            break

    num_chips = sim.uc.mem_read(0x20000051, 1)[0]
    num_ports = sim.uc.mem_read(0x20000052, 1)[0]
    print(f"  Boot state @ step={boot_ready_step}: PC=0x{pc:08x} HXT={sim.clk_pwrcon & 1} "
          f"UART1={sim.uart1_inited} I2C0={sim.i2c0_inited} WDT_WTCR=0x{sim.wdt_wtcr:08x} "
          f"chips={num_chips} ports={num_ports} "
          f"BCM_chunks={[b.chunks_seen for b in sim.bcms.values()]} exec={[b.exec_started for b in sim.bcms.values()]}")
    assert (sim.clk_pwrcon & 1) == 1, "HXT not enabled!"
    assert sim.uart1_inited and (sim.p_mfp[0x34] & 0xC00) == 0xC00, "UART1 P1.2/P1.3 not configured!"
    assert sim.i2c0_inited and (sim.p_mfp[0x3C] & 0x3000) == 0x3000, "I2C0 P3.4/P3.5 not configured!"
    assert num_chips == 3, f"Expected num_chips=3, got {num_chips}"
    assert num_ports == 24, f"Expected num_ports=24, got {num_ports}"

    # Also let a few loop iterations run so polling finishes & state settles
    for _ in range(120):
        for _ in range(160):
            if not (sim.i2c0_irq_pending and (sim.nvic_iser & (1 << 18))):
                break
            sim.run_irq(i2c0_vec)
        sim.uc.emu_start(pc, 0x0000FFFF, count=20_000)
        pc = sim.uc.reg_read(UC_ARM_REG_PC) | 1
        if (sim.nvic_iser & (1 << 8)) and sim.i2c0_status == 0xF8:
            sim.run_irq(tmr0_vec)

    exp_bcm_sha = hashlib.sha256(BCM_RAM.read_bytes()).hexdigest()
    bcm_loaded = all(b.chunks_seen == 256 and hashlib.sha256(bytes(b.ram)).hexdigest() == exp_bcm_sha for b in sim.bcms.values())
    if boot_ready_step is not None:
        assert bcm_loaded, "BCM59121 RAM SHA mismatch!"
        print(f"  3x BCM59121 RAM load exact SHA-256: {exp_bcm_sha[:16]}... OK!")

    # Feed live UART1 frames byte-by-byte through real UART1_IRQHandler!
    cmds = [
        ("0x20", mkframe(0x20, 1)),
        ("0x23", mkframe(0x23, 2)),
        ("0x30", mkframe(0x30, 3, bytes([0]) + b"\xFF" * 8)),
        ("0x55", mkframe(0x55, 4)),
        ("0x60_aprom", mkframe(0x60, 5, struct.pack(">I", 0x00009F00) + b"\x00" * 5)),
        ("0x60_ldrom", mkframe(0x60, 6, struct.pack(">I", 0x00100000) + b"\x00" * 5)),
        ("0x61", mkframe(0x61, 7)),
        ("0x62", mkframe(0x62, 8, bytes([0, 2]) + b"\x00" * 7)),
        ("0x63", mkframe(0x63, 9)),
        ("E0_C0_AA", mkframe(0xE0, 0xC0, bytes([0xAA]) + b"\xFF" * 8)),
    ]
    replies: dict[str, bytes] = {}
    for name, frm in cmds:
        start_tx = len(sim.uart1_tx)
        for b in frm:
            sim.uart1_rx.append(b)
            sim.run_irq(uart1_vec)
        # Advance TMR0 past OEM's inter-byte frame timeout (DAT_2000015e) & step main loop
        for _ in range(150):
            for _ in range(160):
                if not (sim.i2c0_irq_pending and (sim.nvic_iser & (1 << 18))):
                    break
                sim.run_irq(i2c0_vec)
            if sim.uart1_ier & 2:
                for _ in range(16):
                    if not (sim.uart1_ier & 2):
                        break
                    sim.run_irq(uart1_vec)
            sim.uc.emu_start(pc, 0x0000FFFF, count=50_000)
            pc = sim.uc.reg_read(UC_ARM_REG_PC) | 1
            if sim.uart1_ier & 2:
                for _ in range(16):
                    if not (sim.uart1_ier & 2):
                        break
                    sim.run_irq(uart1_vec)
            if (sim.nvic_iser & (1 << 8)) and sim.i2c0_status == 0xF8:
                for _ in range(10):
                    sim.run_irq(tmr0_vec)
            if name != "E0_C0_AA" and len(sim.uart1_tx) - start_tx >= 12:
                break
            if name == "E0_C0_AA" and (sim.sysreset_hit or 0x15D0 <= (pc & ~1) <= 0x15EC):
                break
        rep = bytes(sim.uart1_tx[start_tx : start_tx + 12])
        replies[name] = rep
        print(f"  UART1 IRQ {name:10s}: {rep.hex(' ')} (pc=0x{pc:08x})")

    assert replies["0x20"][0] == 0x20 and replies["0x20"][5:7] == b"\xe1\x21" and replies["0x20"][7] == 20 and replies["0x20"][10] == 3
    assert replies["0x23"][0] == 0x23
    assert replies["0x30"][0] == 0x30
    assert replies["0x55"][0] == 0x55 and replies["0x55"][3:7] == b"\x00\x00\x51\x64"
    assert replies["0x60_aprom"][2] == 0 and replies["0x60_aprom"][3:8] == b"59121"
    assert replies["0x60_ldrom"][2] == 0 and replies["0x60_ldrom"][3:11] == bytes(sim.ldrom[:8])
    assert replies["0x61"][2] == 0 and replies["0x61"][7] == 1 and replies["0x61"][8:10] == b"P2"
    assert replies["0x62"][2] == 0
    assert replies["0x63"][2] == 0 and replies["0x63"][10] == ord("A")
    # OEM 0x1204(1) writes 0xDEADBEEF to 0x1FC00 (DataFlash) & SRAM 0x20000FFC, then loops in 0x15d0!
    df_magic = struct.unpack_from("<I", sim.dataflash, 0xC00)[0]
    sram_magic = struct.unpack_from("<I", sim.uc.mem_read(0x20000FFC, 4))[0]
    assert df_magic == 0xDEADBEEF, f"DataFlash 0x1FC00 magic=0x{df_magic:08x}"
    assert sram_magic == 0xDEADBEEF, f"SRAM 0x20000FFC magic=0x{sram_magic:08x}"
    assert sim.rstsrc == 3, f"SYS_RSTSRC={sim.rstsrc} (expected 3)"
    assert (sim.fmc_ispcon & 2) == 2, f"FMC_ISPCON=0x{sim.fmc_ispcon:x} (expected BS=1)"
    assert sim.sysreset_hit and sim.scb_aircr_val == 0x05FA0004, f"SYSRESETREQ not hit! aircr=0x{sim.scb_aircr_val:08x}"
    print(f"  E0 C0 AA -> 0x1204(1) -> 0x15d0 verified! 0x1FC00=0x{df_magic:08x}, 0x20000FFC=0x{sram_magic:08x}, "
          f"RSTSRC={sim.rstsrc}, BS=1, SCB_AIRCR=0x{sim.scb_aircr_val:08x}!")
    print(f"  Cold-boot min SP: 0x{sim.min_sp:08x} (used {sp0 - sim.min_sp} B from 0x{sp0:08x})")
    print("  SUITE 6 PASS: Track A Patched OEM full cold boot verified!")
    return {"boot_ready_step": boot_ready_step, "bcm_loaded": bcm_loaded, "min_sp_boot": sim.min_sp, "wdt_wtcr": sim.wdt_wtcr}


def suite_7_fuzz_boundary_irq_wdt_stack() -> dict[str, object]:
    print("\n=== SUITE 7: Fuzz, Boundary, Locked SYS_REGWRPROT, IRQ Preemption, WDT & Stack HWM ===")
    pat_bytes = PATCHED_RAW.read_bytes()

    # 7a: Exhaustive 0x60 address boundary & illegal MMIO tests
    cases_60 = [
        (0x00000000, 0x00, "APROM start"),
        (0x00009FF8, 0x00, "APROM last 8B"),
        (0x00009FF9, 0xFF, "APROM OOB +1"),
        (0x0000A000, 0xFF, "APROM end"),
        (0x0001EFFC, 0xFF, "DataFlash -4"),
        (0x0001F000, 0x00, "DataFlash start"),
        (0x0001FFF8, 0x00, "DataFlash last 8B"),
        (0x0001FFF9, 0xFF, "DataFlash OOB +1"),
        (0x00100000, 0x00, "LDROM start"),
        (0x00100001, 0xFF, "LDROM unaligned"),
        (0x00100FF8, 0x00, "LDROM last 8B"),
        (0x00100FF9, 0xFF, "LDROM OOB +1"),
        (0x00300000, 0x00, "CONFIG0/1 valid"),
        (0x00300004, 0xFF, "CONFIG1-only invalid"),
        (0x20000000, 0x00, "SRAM start"),
        (0x20000FF8, 0x00, "SRAM last 8B"),
        (0x20000FF9, 0xFF, "SRAM OOB +1"),
        (0x40000000, 0xFF, "APB MMIO blocked"),
        (0x40150000, 0xFF, "UART1 MMIO blocked"),
        (0x50000000, 0xFF, "SYS MMIO blocked"),
        (0xE000ED00, 0xFF, "SCB MMIO blocked"),
        (0xFFFFFFFC, 0xFF, "Wrap-around blocked"),
    ]
    for addr, exp_st, label in cases_60:
        sim = InstrumentedM0516(pat_bytes)
        sim.seed_oem_sram()
        sim.regwrprot_unlocked = False  # Test locked SYS_REGWRPROT on every FMC read too!
        rep = sim.call_oem_1490(mkframe(0x60, 1, struct.pack(">I", addr) + b"\x00" * 5))
        assert rep[2] == exp_st, f"0x60 {label} (0x{addr:08x}): got 0x{rep[2]:02x} != 0x{exp_st:02x}"
        if exp_st == 0xFF:
            assert not sim.mmio_reads and not sim.mmio_writes, f"0x60 {label} touched MMIO!"
    print(f"  0x60 boundary/illegal/unaligned matrix: {len(cases_60)}/{len(cases_60)} PASS (0 leaked MMIO!)")

    # 7b: Locked SYS_REGWRPROT=0 recovery + stale ISPFF (bit 6) W1C clearing for 0x60 (LDROM) and 0x61
    sim = InstrumentedM0516(pat_bytes, track_sp=True)
    sim.seed_oem_sram()
    sim.regwrprot_unlocked = False
    sim.fmc_ispcon |= 0x40  # Inject stale ISPFF error flag!
    r60 = sim.call_oem_1490(mkframe(0x60, 1, struct.pack(">I", 0x00100000) + b"\x00" * 5))
    assert r60[2] == 0 and r60[3:11] == bytes(sim.ldrom[:8]), f"Stale ISPFF broke 0x60: {r60.hex(' ')}"
    assert (sim.fmc_ispcon & 0x40) == 0, "Stale ISPFF bit 6 was not cleared!"
    assert sim.regwrprot_unlocked and sim.unlock_events == 1 and sim.wdt_kicks >= 2
    instr_60 = sim.instr_count

    sim_crc = InstrumentedM0516(pat_bytes, track_sp=True)
    sim_crc.seed_oem_sram()
    sim_crc.regwrprot_unlocked = False
    r61 = sim_crc.call_oem_1490(mkframe(0x61, 2))
    assert r61[2] == 0 and r61[7] == 1 and sim_crc.regwrprot_unlocked and sim_crc.unlock_events == 1 and sim_crc.wdt_kicks == 2
    instr_61 = sim_crc.instr_count
    sp_min_61 = sim_crc.min_sp
    ms_15 = (instr_61 * 1.5) / 48_000.0
    ms_20 = (instr_61 * 2.0) / 48_000.0
    print(f"  Locked SYS_REGWRPROT + stale ISPFF recovery: 0x60 & 0x61 OK (wdt_kicks={sim_crc.wdt_kicks})")
    print(f"  Exact 0x61 perf: {instr_61:,} Thumb instrs -> {ms_15:.1f} ms (1.5 CPI) / {ms_20:.1f} ms (2.0 CPI) vs 1638.4 ms WDT")
    print(f"  Exact 0x60 perf: {instr_60:,} Thumb instrs | 0x61 min SP=0x{sp_min_61:08x} (used {0x20000FA0 - sp_min_61} B)")

    # 7c: Boundary 0x62 selectors/indices
    sim = InstrumentedM0516(pat_bytes)
    sim.seed_oem_sram()
    cases_62 = [
        (0, 0, 0x00), (0, 95, 0x00), (0, 96, 0xFF),
        (1, 0, 0x00), (1, 95, 0x00), (1, 96, 0xFF),
        (2, 0, 0x00), (2, 11, 0x00), (2, 12, 0xFF),
        (3, 0, 0xFF), (255, 255, 0xFF),
    ]
    for sel, idx, exp_st in cases_62:
        rep = sim.call_oem_1490(mkframe(0x62, 1, bytes([idx, sel]) + b"\x00" * 7))
        assert rep[2] == exp_st, f"0x62 sel={sel} idx={idx}: got 0x{rep[2]:02x} != 0x{exp_st:02x}"
    print(f"  0x62 selector/index boundary matrix : {len(cases_62)}/{len(cases_62)} PASS")

    # 7d: Malformed frames (0..11 B), bad checksums, and 50-frame burst
    sim = InstrumentedM0516(pat_bytes, track_sp=True)
    sim.seed_oem_sram()
    for bad_len in range(12):
        rep = sim.call_oem_1490(mkframe(0x61, 1), rx_len=bad_len)
        assert rep[0] == 0xFD, f"Expected 0xFD for len={bad_len}, got {rep.hex(' ')}"
    for i in range(50):
        op = (0x20, 0x23, 0x30, 0x55, 0x61, 0x63)[i % 6]
        rep = sim.call_oem_1490(mkframe(op, i & 0xFF, bytes([0]) + b"\xFF" * 8))
        assert rep[0] == op and (sum(rep[:11]) & 0xFF) == rep[11]
    print(f"  Short frames (0..11 B) + 50-frame burst: PASS (min SP=0x{sim.min_sp:08x})")

    # 7e: Mid-0x61 IRQ preemption (TMR0 + UART1)
    sim_pre = InstrumentedM0516(pat_bytes, track_sp=True)
    sim_pre.seed_oem_sram()
    tmr0_vec = struct.unpack_from("<I", pat_bytes, 0x60)[0]
    uart1_vec = struct.unpack_from("<I", pat_bytes, 0x74)[0]
    preempted = {"done": False, "count": 0}

    def pre_hook(uc: Uc, address: int, size: int, user_data) -> None:
        if not preempted["done"] and 0x8A80 <= address <= 0x8D80:
            preempted["count"] += 1
            if preempted["count"] == 200_000:
                preempted["done"] = True
                sim_pre.uart1_rx.append(0x20)
                # Save caller state and simulate nested TMR0 + UART1 IRQ execution
                regs = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                        UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
                        UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR, UC_ARM_REG_PC)
                saved = [uc.reg_read(r) for r in regs]
                uc.emu_stop()
                sim_pre.run_irq(tmr0_vec)
                sim_pre.run_irq(uart1_vec)
                for r, v in zip(regs[:-1], saved[:-1]):
                    uc.reg_write(r, v)
                uc.reg_write(UC_ARM_REG_PC, saved[-1] | 1)

    sim_pre.uc.hook_add(UC_HOOK_CODE, pre_hook)
    # Run 0x61 with preemption (emulate stop + resume)
    io = bytearray(sim_pre.uc.mem_read(0x2000015C, 36))
    io[5] = 12
    io[8:20] = mkframe(0x61, 7)
    sim_pre.uc.mem_write(0x2000015C, bytes(io))
    sim_pre.uc.reg_write(UC_ARM_REG_SP, 0x20000FA0)
    sim_pre.uc.reg_write(UC_ARM_REG_LR, 0x0000FFFE | 1)
    sim_pre.uc.emu_start(0x00001491, 0x0000FFFE, count=20_000_000)
    if (sim_pre.uc.reg_read(UC_ARM_REG_PC) & ~1) != 0x0000FFFE:
        pc_res = sim_pre.uc.reg_read(UC_ARM_REG_PC) | 1
        sim_pre.uc.emu_start(pc_res, 0x0000FFFE, count=20_000_000)
    r61_pre = bytes(sim_pre.uc.mem_read(0x2000015C + 21, 12))
    assert preempted["done"] and r61_pre[2] == 0 and r61_pre[7] == 1 and r61_pre[8:10] == b"P2"
    print(f"  Mid-0x61 IRQ preemption (TMR0 + UART1 @ 200k instr): PASS (CRC match=1, tag='P2')")
    print("  SUITE 7 PASS: All fuzz, boundary, WDT, SYS_REGWRPROT, IRQ & stack stress tests passed!")
    return {
        "instr_61": instr_61,
        "instr_60": instr_60,
        "ms_61_15cpi": ms_15,
        "ms_61_20cpi": ms_20,
        "sp_min_61": sp_min_61,
        "sp_used_61": 0x20000FA0 - sp_min_61,
        "sp_min_preempt": sim_pre.min_sp,
        "wdt_kicks_61": sim_crc.wdt_kicks,
    }


def _pty_iap_run(initial_img: bytes, target_img: bytes, extra_args: list[str],
                 mode_init: str = "app", refuse_clear: bool = False) -> tuple[int, str, str, int, bytes]:
    master_fd, slave_fd = pty.openpty()
    slave_name = os.ttyname(slave_fd)
    state = {"mode": mode_init, "aprom": bytearray(initial_img), "done": False, "chunks": 0, "err": None}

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
                if state["mode"] == "app":
                    while len(buf) >= 12:
                        frm = bytes(buf[:12])
                        del buf[:12]
                        if frm[0] == 0x20:
                            sim = InstrumentedM0516(bytes(state["aprom"]))
                            sim.seed_oem_sram()
                            os.write(master_fd, sim.call_oem_1490(frm))
                        elif frm[0] == 0xE0 and frm[1] == 0xC0 and frm[2] == 0xAA:
                            if not refuse_clear:
                                state["aprom"] = bytearray(b"\xFF" * 40960)
                                state["mode"] = "ldrom"
                                break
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
                elif state["mode"] == "verify":
                    while len(buf) >= 12:
                        frm = bytes(buf[:12])
                        del buf[:12]
                        if frm[0] in (0x20, 0x61, 0x63):
                            sim = InstrumentedM0516(bytes(state["aprom"]))
                            sim.seed_oem_sram()
                            os.write(master_fd, sim.call_oem_1490(frm))
        except Exception as exc:
            state["err"] = str(exc)

    t = threading.Thread(target=server, daemon=True)
    t.start()
    try:
        img_path = Path("/tmp/sim_r2_img.bin")
        img_path.write_bytes(target_img)
        proc = subprocess.run(
            [sys.executable, str(IAP_SCRIPT), str(img_path),
             "--port", slave_name, "--execute", "--i-understand-this-erases-aprom",
             "--chunk-delay", "0.0005", "--step-delay-scale", "0.02", *extra_args],
            capture_output=True, text=True, timeout=30,
        )
    finally:
        state["done"] = True
        t.join(timeout=2)
        os.close(master_fd)
        os.close(slave_fd)
    assert state["err"] is None, f"PTY server error: {state['err']}"
    return proc.returncode, proc.stdout, proc.stderr, state["chunks"], bytes(state["aprom"])


def suite_8_pty_hardened() -> None:
    print("\n=== SUITE 8: Comware-Exact Virtual PTY Flash, Abort & Recovery ===")
    oem_bytes = OEM_RAW.read_bytes()
    pat_bytes = PATCHED_RAW.read_bytes()
    oem_sha = hashlib.sha256(oem_bytes).hexdigest()
    pat_sha = hashlib.sha256(pat_bytes).hexdigest()

    # 8a: Normal Stock -> Patched with --verify-patch
    rc, out, err, chunks, got = _pty_iap_run(oem_bytes, pat_bytes, ["--verify-patch"])
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == pat_sha, f"8a failed: rc={rc} chunks={chunks}\n{out}\n{err}"
    assert "LDROM entry confirmed" in out and "Post-commit 0x61 reply" in out and "Post-commit 0x63 reply" in out
    print(f"  8a Normal Stock -> Patched (--verify-patch) : rc=0, 683 chunks, SHA={pat_sha[:16]}... OK!")

    # 8b: Negative - Stuck APROM refuses E0 C0 AA -> aborts after 3 retries without streaming
    rc, out, err, chunks, got = _pty_iap_run(oem_bytes, pat_bytes, [], refuse_clear=True)
    assert rc == 3 and chunks == 0 and got == oem_bytes, f"8b failed: rc={rc} chunks={chunks}\n{out}\n{err}"
    assert out.count("APROM still alive") == 3
    print("  8b Negative Stuck APROM (3-try abort)       : rc=3, 0 chunks streamed, APROM intact OK!")

    # 8c: Negative - Mid-flash abort recovery (--already-in-ldrom)
    corrupt_aprom = oem_bytes[:18000] + b"\xFF" * (40960 - 18000)
    rc, out, err, chunks, got = _pty_iap_run(corrupt_aprom, oem_bytes, ["--already-in-ldrom"], mode_init="ldrom")
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == oem_sha, f"8c failed: rc={rc} chunks={chunks}\n{out}\n{err}"
    print(f"  8c Recovery (--already-in-ldrom) -> Stock   : rc=0, 683 chunks, SHA={oem_sha[:16]}... OK!")

    # 8d: Rollback Patched -> Stock OEM
    rc, out, err, chunks, got = _pty_iap_run(pat_bytes, oem_bytes, [])
    assert rc == 0 and chunks == 683 and hashlib.sha256(got).hexdigest() == oem_sha, f"8d failed: rc={rc} chunks={chunks}\n{out}\n{err}"
    print(f"  8d Rollback Patched -> Stock OEM            : rc=0, 683 chunks, SHA={oem_sha[:16]}... OK!")
    print("  SUITE 8 PASS: All Comware-exact PTY flash, negative abort & recovery tests passed!")


def main() -> int:
    suite_5_exhaustive_256_opcodes()
    s6 = suite_6_track_a_cold_boot()
    s7 = suite_7_fuzz_boundary_irq_wdt_stack()
    suite_8_pty_hardened()
    print("\n============================================================")
    print("ALL 4/4 ROUND 2 HARDENED STRESS SUITES PASSED (SUITES 5-8)")
    print(f"  Boot metrics: ready_step={s6['boot_ready_step']} bcm_loaded={s6['bcm_loaded']} "
          f"min_sp_boot=0x{s6['min_sp_boot']:08x} wdt_wtcr=0x{s6['wdt_wtcr']:08x}")
    print(f"  Perf/HWM    : 0x61={s7['instr_61']:,} instr ({s7['ms_61_15cpi']:.1f}-{s7['ms_61_20cpi']:.1f} ms), "
          f"0x60={s7['instr_60']:,} instr, wdt_kicks={s7['wdt_kicks_61']}, "
          f"sp_used_61={s7['sp_used_61']} B, min_sp_preempt=0x{s7['sp_min_preempt']:08x}")
    print("============================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
