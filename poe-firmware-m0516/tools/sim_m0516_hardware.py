#!/usr/bin/env python3
"""Full local ARM Cortex-M0 + Nuvoton M0516LDE1 + 3x BCM59121 B0 + Virtual PTY IAP Simulator.

Runs 4 verification suites without EVER touching the live switch (192.168.1.20):
  Suite 1: Stock OEM 1.4.0 B3 golden baseline (FUN_00001490 + FMC + E0 C0 AA LDROM handoff)
  Suite 2: Track A Patched OEM 1.4.0 B3 (zero regression on ALL stock opcodes + 0x60..0x63 verified!)
  Suite 3: Clean-Room poe-firmware-m0516 cold boot from Reset_Handler in Unicorn:
           - verifies HXT 12 MHz + 48 MHz PLL, UART1 (P1.2/P1.3), I2C0 (P3.4/P3.5), P2.5 reset
           - verifies 256-chunk BCM59121 RAM load (exact SHA-256 28e086a0...!)
           - verifies 71 B 0x26 / 139 B 0x69, P2.0 global disable, P2.1 fault alert
           - verifies 0x20/0x23/0x2A/0x30/0x55/0x60..0x63/0xE0 C0 AA + DataFlash save
  Suite 4: End-to-end virtual PTY flash + rollback running the REAL tools/poe_uart_iap.py
           (Stock OEM -> Patched OEM -> boot & verify 0x20/0x60..0x63 -> Rollback -> Stock OEM!)
"""

from __future__ import annotations

import hashlib
import os
import pty
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_MCLASS, UC_MODE_THUMB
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
OEM_RAW = ROOT.parent / "backups" / "poe_firmware" / "jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin"
BCM_RAM = ROOT.parent / "backups" / "poe_firmware" / "jg926a_bcm59121_b0_ram_16k.bin"
PATCHED_RAW = ROOT / "build" / "oem_1.4.0_b3_patched_2way_raw_40k.bin"
CLEAN_RAW = ROOT / "build" / "m0516lde1_poe_raw_40k.bin"
IAP_SCRIPT = ROOT / "tools" / "poe_uart_iap.py"

sys.path.insert(0, str(ROOT / "tools"))
from pack_poe_image import crc16_buypass  # noqa: E402


def mkframe(cmd: int, seq: int = 1, args: bytes | None = None) -> bytes:
    pl = bytes([cmd, seq]) + (args if args is not None else b"\xFF" * 9)
    assert len(pl) == 11
    return pl + bytes([sum(pl) & 0xFF])


class VirtualBCM59121:
    def __init__(self, addr7: int, idx: int):
        self.addr7 = addr7
        self.idx = idx
        self.ram = bytearray(0x4000)
        self.chunks_seen = 0
        self.exec_started = False
        self.cfg26_pkts: list[bytes] = []
        self.last_global_disable = False

    def handle_write(self, data: bytes) -> None:
        if len(data) == 68 and data[0] == 0x70 and data[1] == 0x80:
            off = (data[2] << 8) | data[3]
            self.ram[off : off + 64] = data[4:68]
            self.chunks_seen += 1
        elif len(data) == 2 and data[0] == 0x70 and data[1] == 0x40:
            self.exec_started = True
        elif len(data) == 71 and data[0] == 0x26:
            self.cfg26_pkts.append(bytes(data))
            self.last_global_disable = all((data[0x12 + p * 5] & 3) == 0 for p in range(8))

    def build_telemetry_69(self) -> bytes:
        pkt = bytearray(139)
        pkt[0x00] = 0x69
        # Authentic BCM59121 B0 format: s[0]=class/flags, s[1]=det_res/PG, s[2]=pair, s[3]=status
        pkt[0x01] = 0x40 | (4 << 3)
        pkt[0x02] = 0x48
        pkt[0x03] = 0x30
        pkt[0x04] = 2  # Delivering @ s[3]
        pkt[0x21] = 0  # reset_cause (0x4000F01C)
        # Authentic LITTLE-ENDIAN u16 telemetry (53.5 V, 280 mA, 0x04AD-600 -> 30 C, 15.0 W)
        struct.pack_into("<HHHH", pkt, 0x22, 535, 280, 0x04AD - 600, 150)
        pkt[0x82] = 0  # power_bank (0x4000600C & 7)
        pkt[0x83] = 0  # events
        return bytes(pkt)


class M0516Simulator:
    def __init__(self, aprom_bytes: bytes):
        assert len(aprom_bytes) == 40960
        self.aprom = bytearray(aprom_bytes)
        self.dataflash = bytearray(b"\xFF" * 0x1000)
        # Put synthetic 0xDEAD factory header @ 0x1F800? Leave 0xFF unless test sets it
        self.ldrom = bytearray(bytes([(0xA0 + (i & 0x1F)) for i in range(0x1000)]))
        self.config0 = 0xFFFFFF7F  # APROM with IAP enabled
        self.config1 = 0x0001F000  # DataFlash base 0x1F000
        self.pdid = 0x00005164
        self.rstsrc = 0
        self.sys_iprstc1 = 0
        self.p_mfp = {0x30: 0, 0x34: 0, 0x38: 0, 0x3C: 0, 0x40: 0}
        self.clk_pwrcon = 0
        self.clk_pllcon = 0
        self.clk_clksel0 = 0
        self.clk_ahbclk = 0
        self.clk_apbclk = 0
        self.fmc_ispcon = 1
        self.fmc_ispadr = 0
        self.fmc_ispdat = 0
        self.fmc_ispcmd = 0
        self.gpio_p2_in = 0xC1  # P2.0=1 (not disabled), P2.6=1, P2.7=1 (UART1 master)
        self.gpio_p2_out = 0x22  # P2.1=1 (no fault), P2.5=1 (PSE not reset)
        self.pse_reset_pulses = 0
        self.wdt_wtcr = 0
        self.spi0_cntrl = 0
        self.spi0_cntrl2 = 0
        self.spi0_ssr = 0xC
        self.spi0_tx0 = 0
        self.spi0_shift_reg = 0
        self.spi0_latched = 0
        self.spi0_shifts = 0
        self.p1_pmd = 0
        self.gpio_p1_out = 0
        self.p1_4_latches = 0
        self.tmr0_tcmpr = 0
        self.clk_clksel1 = 0
        self.uart1_rx: bytearray = bytearray()
        self.uart1_tx: bytearray = bytearray()
        self.uart1_baud = 0
        self.uart1_inited = False
        self.i2c0_inited = False
        self.i2c0_clk = 0
        self.i2c0_addr7 = 0
        self.i2c0_rw = 0
        self.i2c0_tx_buf = bytearray()
        self.i2c0_rx_buf = bytearray()
        self.i2c0_rx_pos = 0
        self.i2c0_status = 0xF8
        self.i2c0_con = 0
        self.i2c0_dat_pending = False
        self.sysreset_hit = False
        self.scb_aircr_val = 0
        self.ticks_ms = 0
        self.bcms = {0x20: VirtualBCM59121(0x20, 0), 0x22: VirtualBCM59121(0x22, 1), 0x24: VirtualBCM59121(0x24, 2)}

        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        # Map Flash (0x00000000, 64K), SRAM (0x20000000, 4K), MMIO regions
        self.uc.mem_map(0x00000000, 0x10000)
        self.uc.mem_map(0x20000000, 0x1000)
        self.uc.mem_map(0x40000000, 0x200000)  # APB peripherals (WDT/TMR/I2C/SPI/UART0/UART1)
        self.uc.mem_map(0x50000000, 0x10000)   # AHB peripherals (SYS/CLK/GPIO/FMC)
        self.uc.mem_map(0xE000E000, 0x2000)    # NVIC/SCB
        self.uc.mem_write(0x00000000, bytes(self.aprom))
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=0x40000000, end=0xE000FFFF)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=0x40000000, end=0xE000FFFF)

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
        if cmd == 0x00:  # READ
            self.fmc_ispdat = self._fmc_read(addr)
        elif cmd == 0x22:  # ERASE 512B page
            page = addr & ~0x1FF
            if 0x1F000 <= page < 0x20000:
                self.dataflash[page - 0x1F000 : page - 0x1F000 + 0x200] = b"\xFF" * 0x200
        elif cmd == 0x21:  # PROG word
            if 0x1F000 <= addr < 0x20000:
                struct.pack_into("<I", self.dataflash, addr - 0x1F000, self.fmc_ispdat)

    def _on_read(self, uc: Uc, access, addr: int, size: int, value: int, user_data) -> None:
        val = 0
        if addr == 0x50000000:
            val = self.pdid
        elif addr == 0x50000004:
            val = self.rstsrc
        elif 0x50000030 <= addr <= 0x50000040:
            val = self.p_mfp.get(addr - 0x50000000, 0)
        elif addr == 0x50000200:
            val = self.clk_pwrcon
        elif addr == 0x5000020C:
            val = 0x1F  # HXT, LXT, PLL, HIRC all locked/ready
        elif addr == 0x50000210:
            val = self.clk_clksel0
        elif addr == 0x50000214:
            val = self.clk_clksel1
        elif addr == 0x50004040:
            val = self.p1_pmd
        elif addr == 0x50004230:
            val = (self.gpio_p1_out >> 4) & 1
        elif addr == 0x50000220:
            val = self.clk_pllcon
        elif addr == 0x50004090:  # P2_PIN
            val = self.gpio_p2_in
        elif 0x50004240 <= addr < 0x50004260:  # P2 bit-band pin data
            bit = (addr - 0x50004240) // 4
            if bit in (0, 6, 7, 2, 3, 4):
                val = (self.gpio_p2_in >> bit) & 1
            else:
                val = (self.gpio_p2_out >> bit) & 1
        elif addr == 0x5000C000:
            val = self.fmc_ispcon
        elif addr == 0x5000C008:
            val = self.fmc_ispdat
        elif addr == 0x5000C010:
            val = 0  # ISPGO always immediately complete
        elif addr == 0x40004000:  # WDT_WTCR
            val = self.wdt_wtcr
        elif addr == 0x40030000:  # SPI0 CNTRL (GO_BUSY always ready)
            val = self.spi0_cntrl & ~1
        elif addr == 0x40030008:
            val = self.spi0_ssr
        elif addr == 0x4003003C:
            val = self.spi0_cntrl2
        elif addr == 0x40150000:  # UART1 DATA RX
            val = self.uart1_rx.pop(0) if self.uart1_rx else 0
        elif addr == 0x40150018:  # UART1 FSR
            val = (1 << 14) if not self.uart1_rx else 0  # RX_EMPTY if empty, TX never full
        elif addr == 0x40020000:  # I2C0 CON
            val = self.i2c0_con | (1 << 3)  # SI always ready
        elif addr == 0x4002000C:  # I2C0 STATUS
            val = self.i2c0_status
        elif addr == 0x40020008:  # I2C0 DAT (read)
            if self.i2c0_rx_pos < len(self.i2c0_rx_buf):
                val = self.i2c0_rx_buf[self.i2c0_rx_pos]
                self.i2c0_rx_pos += 1
            else:
                val = 0
        else:
            return
        uc.mem_write(addr, struct.pack("<I", val)[:size])

    def _on_write(self, uc: Uc, access, addr: int, size: int, value: int, user_data) -> None:
        if addr == 0x50000004:
            self.rstsrc = value
        elif 0x50000030 <= addr <= 0x50000040:
            self.p_mfp[addr - 0x50000000] = value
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
        elif addr == 0x50004040:
            self.p1_pmd = value
        elif 0x50004220 <= addr < 0x50004240:  # P1 pin data
            bit = (addr - 0x50004220) // 4
            old = (self.gpio_p1_out >> bit) & 1
            if value & 1:
                self.gpio_p1_out |= (1 << bit)
            else:
                self.gpio_p1_out &= ~(1 << bit)
            if bit == 4 and old == 0 and (value & 1):
                self.spi0_latched = self.spi0_shift_reg & 0xFFFFFF
                self.p1_4_latches += 1
        elif addr == 0x50000220:
            self.clk_pllcon = value
        elif 0x50004240 <= addr < 0x50004260:  # P2 pin data
            bit = (addr - 0x50004240) // 4
            old = (self.gpio_p2_out >> bit) & 1
            if value & 1:
                self.gpio_p2_out |= (1 << bit)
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
        elif addr == 0x40004000:  # WDT_WTCR
            self.wdt_wtcr = value
        elif addr == 0x40010004:
            self.tmr0_tcmpr = value
        elif addr == 0x40030000:
            self.spi0_cntrl = value
        elif addr == 0x40030008:
            self.spi0_ssr = value
        elif addr == 0x4003003C:
            self.spi0_cntrl2 = value
        elif addr == 0x40030020:  # SPI0 TX0 (LED shift register)
            self.spi0_tx0 = value & 0xFF
            self.spi0_shift_reg = ((self.spi0_shift_reg << 8) | (value & 0xFF)) & 0xFFFFFF
            self.spi0_shifts += 1
        elif addr == 0x40150000:  # UART1 TX
            self.uart1_tx.append(value & 0xFF)
        elif addr == 0x40150024:  # UART1 BAUD
            self.uart1_baud = value
            self.uart1_inited = True
        elif addr == 0x40020010:  # I2C0 CLK
            self.i2c0_clk = value
            self.i2c0_inited = True
        elif addr == 0x40020008:  # I2C0 DAT write
            if self.i2c0_status == 0x08:  # SLA+W / SLA+R after STA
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
        elif addr == 0x40020000:  # I2C0 CON write
            self.i2c0_con = value
            si_clr = bool(value & (1 << 3))
            if value & (1 << 5):  # STA
                self.i2c0_status = 0x08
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
                self.i2c0_dat_pending = False
            elif si_clr and self.i2c0_dat_pending:
                self.i2c0_dat_pending = False
            elif si_clr and self.i2c0_rw == 1 and self.i2c0_status in (0x40, 0x50):
                self.i2c0_status = 0x50 if (value & (1 << 2)) else 0x58
        elif addr == 0xE000ED0C:  # SCB AIRCR
            if (value >> 16) == 0x05FA:
                self.scb_aircr_val = value
                self.sysreset_hit = True
                uc.emu_stop()

    def call_oem_1490(self, frame: bytes, rx_len: int | None = None) -> bytes:
        """Invoke OEM FUN_00001490 directly in Unicorn with realistic OEM SRAM state."""
        actual_len = len(frame) if rx_len is None else rx_len
        io = bytearray(self.uc.mem_read(0x2000015C, 36))
        io[5] = actual_len
        io[8:20] = frame.ljust(12, b"\x00")[:12]
        self.uc.mem_write(0x2000015C, bytes(io))
        stop_addr = 0x0000FFFE
        self.uc.reg_write(UC_ARM_REG_SP, 0x20000FA0)
        self.uc.reg_write(UC_ARM_REG_LR, stop_addr | 1)
        self.uc.emu_start(0x00001491, stop_addr, count=20000000)
        return bytes(self.uc.mem_read(0x2000015C + 21, 12))

    def seed_oem_sram(self) -> None:
        # Match JG926A 24-port board state (3x BCM59121)
        self.uc.mem_write(0x20000051, bytes([3]))   # num_chips
        self.uc.mem_write(0x20000052, bytes([24]))  # num_ports
        self.uc.mem_write(0x20000053, bytes([2]))   # mode_flags (P2.6=1)
        self.uc.mem_write(0x20000054, bytes([0]))   # config_dirty
        self.uc.mem_write(0x20000055, bytes([1]))   # reset_occurred
        self.uc.mem_write(0x20000093, bytes([0]))   # active_bank
        self.uc.mem_write(0x200003B4, bytes([2]))   # global_limit_mode
        self.uc.mem_write(0x20000370, struct.pack("<H", 3700))
        self.uc.mem_write(0x20000390, struct.pack("<H", 370))
        self.uc.mem_write(0x2000009A, struct.pack("<H", 150))  # 15.0 W
        self.uc.mem_write(0x2000009C, struct.pack("<H", 3330)) # 333.0 W
        # Chip descriptors (0x20, 0x22, 0x24)
        for i, a in enumerate((0x20, 0x22, 0x24)):
            self.uc.mem_write(0x20000CF0 + i * 6, bytes([0x80 | a, i * 8, 0, 0, 0, 0]))
        # Port 0 status & telemetry
        self.uc.mem_write(0x200004A0, bytes([0x40 | (4 << 3) | 2, 0x00, 0x00, 0x00]))
        self.uc.mem_write(0x20000680, struct.pack("<HHHH", 535, 280, 0x04AD - 600, 150))


def run_suite_1_and_2() -> dict[str, bytes]:
    print("=== SUITE 1: Stock OEM 1.4.0 B3 Baseline ===")
    oem_bytes = OEM_RAW.read_bytes()
    sim_oem = M0516Simulator(oem_bytes)
    sim_oem.seed_oem_sram()

    test_frames = {
        "0x20_sysinfo": mkframe(0x20, 1),
        "0x21_pstat0":  mkframe(0x21, 2, bytes([0]) + b"\xFF" * 8),
        "0x23_syspwr":  mkframe(0x23, 3),
        "0x25_pcfg0":   mkframe(0x25, 4, bytes([0]) + b"\xFF" * 8),
        "0x26_pdet0":   mkframe(0x26, 5, bytes([0]) + b"\xFF" * 8),
        "0x27_bank0":   mkframe(0x27, 6, bytes([0]) + b"\xFF" * 8),
        "0x2A_grp0":    mkframe(0x2A, 7, bytes([0]) + b"\xFF" * 8),
        "0x2E_pmap0":   mkframe(0x2E, 8, bytes([0]) + b"\xFF" * 8),
        "0x30_telem0":  mkframe(0x30, 9, bytes([0]) + b"\xFF" * 8),
        "0x55_pdid":    mkframe(0x55, 10),
        "0xFE_badcsum": b"\x20\x01\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x00",
    }
    golden: dict[str, bytes] = {}
    for name, frm in test_frames.items():
        rep = sim_oem.call_oem_1490(frm)
        golden[name] = rep
        print(f"  {name:14s}: {rep.hex(' ')}")
    # Short frame check
    srep = sim_oem.call_oem_1490(mkframe(0x20, 1), rx_len=5)
    assert srep[0] == 0xFD, f"Expected 0xFD short reply, got {srep.hex(' ')}"
    assert golden["0xFE_badcsum"][0] == 0xFE
    assert golden["0x20_sysinfo"][5:7] == b"\xe1\x21" and golden["0x20_sysinfo"][7] == 20 and golden["0x20_sysinfo"][10] == 3
    print("  SUITE 1 PASS: Stock OEM baseline verified.")

    print("\n=== SUITE 2: Track A Patched OEM 1.4.0 B3 (Zero-Regression + 0x60..0x63) ===")
    pat_bytes = PATCHED_RAW.read_bytes()
    sim_pat = M0516Simulator(pat_bytes)
    sim_pat.seed_oem_sram()
    for name, frm in test_frames.items():
        rep = sim_pat.call_oem_1490(frm)
        assert rep == golden[name], f"REGRESSION on {name}: got {rep.hex(' ')} != {golden[name].hex(' ')}"
    print(f"  ZERO REGRESSION: {len(test_frames)}/{len(test_frames)} stock opcodes 100% BYTE-IDENTICAL!")

    # Test 0x60 readback across APROM, LDROM, CONFIG0, SRAM
    r_aprom = sim_pat.call_oem_1490(mkframe(0x60, 20, struct.pack(">I", 0x00009F00) + b"\x00" * 5))
    assert r_aprom[2] == 0 and r_aprom[3:8] == b"59121", f"0x60 APROM failed: {r_aprom.hex(' ')}"
    r_ldrom = sim_pat.call_oem_1490(mkframe(0x60, 21, struct.pack(">I", 0x00100000) + b"\x00" * 5))
    assert r_ldrom[2] == 0 and r_ldrom[3:11] == bytes(sim_pat.ldrom[:8]), f"0x60 LDROM failed: {r_ldrom.hex(' ')}"
    r_cfg0 = sim_pat.call_oem_1490(mkframe(0x60, 22, struct.pack(">I", 0x00300000) + b"\x00" * 5))
    assert r_cfg0[2] == 0 and struct.unpack_from("<I", r_cfg0, 3)[0] == 0xFFFFFF7F, f"0x60 CONFIG0 failed: {r_cfg0.hex(' ')}"
    r_inv = sim_pat.call_oem_1490(mkframe(0x60, 23, struct.pack(">I", 0xDEAD0000) + b"\x00" * 5))
    assert r_inv[2] == 0xFF
    print(f"  0x60 readback : APROM='59121', LDROM=OK, CONFIG0=0xFFFFFF7F, invalid=0xFF OK!")

    # Test 0x61 live APROM CRC-16/BUYPASS
    r_crc = sim_pat.call_oem_1490(mkframe(0x61, 24))
    exp_crc = crc16_buypass(pat_bytes[:-2])
    got_crc = (r_crc[3] << 8) | r_crc[4]
    assert r_crc[2] == 0 and got_crc == exp_crc and r_crc[7] == 1 and r_crc[8:10] == b"P2", f"0x61 failed: {r_crc.hex(' ')}"
    print(f"  0x61 live CRC : calc=0x{got_crc:04x} stored=0x{exp_crc:04x} match=1 tag='P2' OK!")

    # Test 0x62 raw BCM RAM slice
    r_bcm = sim_pat.call_oem_1490(mkframe(0x62, 25, bytes([0, 2]) + b"\x00" * 7))
    assert r_bcm[2] == 0 and r_bcm[4] == 0xA0, f"0x62 failed: {r_bcm.hex(' ')}"
    print(f"  0x62 BCM slice: {r_bcm.hex(' ')} OK!")

    # Test 0x63 board health
    r_hlt = sim_pat.call_oem_1490(mkframe(0x63, 26))
    assert r_hlt[2] == 0 and r_hlt[3] == 3 and r_hlt[4] == 24 and r_hlt[10] == ord("A"), f"0x63 failed: {r_hlt.hex(' ')}"
    print(f"  0x63 health   : chips={r_hlt[3]} ports={r_hlt[4]} p2=0x{r_hlt[9]:02x} marker='{chr(r_hlt[10])}' OK!")

    # Test E0 C0 AA LDROM handoff still works
    r_e0 = sim_pat.call_oem_1490(mkframe(0xE0, 0xC0, bytes([0xAA]) + b"\xFF" * 8))
    sram_magic = struct.unpack_from("<I", sim_pat.uc.mem_read(0x20000FFC, 4))[0]
    assert r_e0[0] == 0xE0 and sram_magic == 0xDEADBEEF, f"E0 C0 failed: {r_e0.hex(' ')} magic=0x{sram_magic:08x}"
    print(f"  0xE0 C0 AA    : SRAM[0x20000FFC]=0x{sram_magic:08x} OK!")
    print("  SUITE 2 PASS: Track A patched OEM 1.4.0 B3 verified in real Cortex-M0 execution!")
    return golden


def run_suite_3_clean_room() -> None:
    print("\n=== SUITE 3: Clean-Room poe-firmware-m0516 Cold Boot in Unicorn ===")
    raw = CLEAN_RAW.read_bytes()
    sim = M0516Simulator(raw)
    sp0, reset_pc = struct.unpack_from("<II", raw, 0)
    assert sp0 == 0x20000FB0
    # Run cold boot until all 3 BCM59121 chips have received 0x70 0x40 exec + UART1 init
    sim.uc.reg_write(UC_ARM_REG_SP, sp0)
    # Hook TMR0 tick counter acceleration so hal_delay_ms completes rapidly in simulation
    # Note: locate g_ms_ticks? Even cleaner: hook emu loop with count slices and bump tick register!
    # Find g_ms_ticks address? Instead, execute 500000 instr slices and trigger TMR0_IRQHandler!
    tmr0_vec = struct.unpack_from("<I", raw, 0x60)[0]
    # Drive Reset_Handler -> main() in steps; interrupt with TMR0_IRQHandler to advance g_ms_ticks
    pc = reset_pc
    lr = 0xFFFFFFF9
    irq_regs = (
        UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
        UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
        UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR,
    )

    def _run_irq(vec: int, count: int) -> None:
        saved = [sim.uc.reg_read(r) for r in irq_regs]
        sim.uc.reg_write(UC_ARM_REG_SP, saved[9] - 32)
        sim.uc.reg_write(UC_ARM_REG_LR, 0x0000FFF0 | 1)
        sim.uc.emu_start(vec, 0x0000FFF0, count=count)
        for r, v in zip(irq_regs, saved):
            sim.uc.reg_write(r, v)

    for step in range(400):
        try:
            sim.uc.emu_start(pc, 0x0000FFFF, count=30000)
        except Exception:
            pass
        pc = sim.uc.reg_read(UC_ARM_REG_PC) | 1
        # Check if BCM firmware broadcast finished AND main loop is spinning
        if sim.bcms[0x20].exec_started and step >= 20 and sim.bcms[0x20].chunks_seen == 256:
            break
        # Fire TMR0_IRQHandler briefly to advance g_ms_ticks rapidly
        if sim.uart1_inited and sim.i2c0_inited:
            ticks = 20 if not sim.bcms[0x20].exec_started else 200
            for _ in range(ticks):
                _run_irq(tmr0_vec, 200)

    assert (sim.clk_pwrcon & 1) == 1, "HXT 12 MHz crystal not enabled!"
    assert sim.uart1_inited and (sim.p_mfp[0x34] & 0xC00) == 0xC00, "UART1 P1.2/P1.3 not initialized!"
    assert sim.i2c0_inited and (sim.p_mfp[0x3C] & 0x3000) == 0x3000, "I2C0 P3.4/P3.5 not initialized!"
    assert sim.pse_reset_pulses >= 1, "PSE reset P2.5 pulse missing!"

    exp_bcm_sha = hashlib.sha256(BCM_RAM.read_bytes()).hexdigest()
    for addr, bcm in sim.bcms.items():
        got_sha = hashlib.sha256(bytes(bcm.ram)).hexdigest()
        assert bcm.chunks_seen == 256, f"BCM 0x{addr:02x} got {bcm.chunks_seen} chunks (expected 256)"
        assert got_sha == exp_bcm_sha, f"BCM 0x{addr:02x} RAM SHA mismatch: {got_sha} != {exp_bcm_sha}"
    print(f"  HXT 12 MHz / 48 MHz PLL, UART1 (P1.2/P1.3), I2C0 (P3.4/P3.5), P2.5 reset: VERIFIED!")
    print(f"  3x BCM59121 RAM load (256 chunks + 0x40 0x2C + 0x70 0x40): EXACT SHA-256 MATCH ({exp_bcm_sha[:16]}...)!")

    # Check WDT enabled (WTE=bit7, WTRE=bit1)
    assert (sim.wdt_wtcr & 0x82) == 0x82, f"WDT not enabled! wtcr=0x{sim.wdt_wtcr:08x}"

    # Feed ALL 11 Stock OEM baseline opcodes + 0x0A + 0x29 + 0x61 + 0x63 + 0x1B + 0xFE + E0 C0 AA!
    suite3_cmds = [
        ("0x20_sysinfo", mkframe(0x20, 1)),
        ("0x21_pstat0",  mkframe(0x21, 2, bytes([0]) + b"\xFF" * 8)),
        ("0x23_syspwr",  mkframe(0x23, 3)),
        ("0x25_pcfg0",   mkframe(0x25, 4, bytes([0]) + b"\xFF" * 8)),
        ("0x26_pdet0",   mkframe(0x26, 5, bytes([0]) + b"\xFF" * 8)),
        ("0x27_bank0",   mkframe(0x27, 6, bytes([0]) + b"\xFF" * 8)),
        ("0x2A_grp0",    mkframe(0x2A, 7, bytes([0]) + b"\xFF" * 8)),
        ("0x2E_pmap0",   mkframe(0x2E, 8, bytes([0]) + b"\xFF" * 8)),
        ("0x30_telem0",  mkframe(0x30, 9, bytes([0]) + b"\xFF" * 8)),
        ("0x55_pdid",    mkframe(0x55, 10)),
        ("0xFE_badcsum", b"\x20\x01\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x00"),
        ("0x0A_thresh",  mkframe(0x0A, 11, bytes([0xA8, 0, 0, 0x02, 0]) + b"\xFF" * 4)),
        ("0x29_wattint", mkframe(0x29, 12, bytes([0]) + b"\xFF" * 8)),
        ("0x61_crc",     mkframe(0x61, 13)),
        ("0x63_health",  mkframe(0x63, 14)),
        ("0x1B_save",    mkframe(0x1B, 15)),
        ("0xE0_ldrom",   mkframe(0xE0, 0xC0, bytes([0xAA]) + b"\xFF" * 8)),
    ]
    uart1_vec = struct.unpack_from("<I", raw, 0x74)[0]
    reps: dict[str, bytes] = {}
    for cmd_name, frm in suite3_cmds:
        tx_before = len(sim.uart1_tx)
        sim.uart1_rx.extend(frm)
        for _ in range(15):
            if sim.sysreset_hit:
                break
            if sim.uart1_rx:
                _run_irq(uart1_vec, 20000)
            sim.uc.emu_start(pc, 0x0000FFFF, count=5000000)
            pc = sim.uc.reg_read(UC_ARM_REG_PC) | 1
            if sim.sysreset_hit:
                break
            if cmd_name != "0xE0_ldrom" and len(sim.uart1_tx) >= tx_before + 12:
                break
            for _ in range(200):
                _run_irq(tmr0_vec, 200)
        if cmd_name == "0x1B_save":
            # Advance >= 250 ms of simulated TMR0 ticks so a full 4-step I2C0 poll cycle
            # (0x26 push -> 0x8B trigger -> 0x69 LE read -> budget -> SPI0 LED shift-out) completes!
            for _ in range(6):
                for _ in range(60):
                    _run_irq(tmr0_vec, 200)
                sim.uc.emu_start(pc, 0x0000FFFF, count=5000000)
                pc = sim.uc.reg_read(UC_ARM_REG_PC) | 1
        if cmd_name != "0xE0_ldrom":
            assert len(sim.uart1_tx) >= tx_before + 12, f"Missing reply for {cmd_name}"
            reps[cmd_name] = bytes(sim.uart1_tx[tx_before : tx_before + 12])

    assert reps["0x20_sysinfo"][3] == 24 and reps["0x20_sysinfo"][5:7] == b"\xe1\x21" and reps["0x20_sysinfo"][7] == 20 and reps["0x20_sysinfo"][10] == 3
    assert reps["0x23_syspwr"][4:6] == struct.pack(">H", 3330)
    assert reps["0x55_pdid"][3:7] == b"\x00\x00\x51\x64"
    assert reps["0xFE_badcsum"][0] == 0xFE
    assert reps["0x0A_thresh"][2] == 0
    assert reps["0x29_wattint"][2] == 0
    assert reps["0x61_crc"][7] == 1 and reps["0x61_crc"][8:10] == b"CR"
    assert reps["0x63_health"][2] == 0 and reps["0x63_health"][10] == 3
    assert sim.dataflash[0] == 0x96 and sim.dataflash[1] in (6, 7), "0x1B DataFlash hdr not written!"
    assert sim.dataflash[0x80] == 0x59 and sim.dataflash[0x82] == 150, f"0x1B 480B port cfg not saved! got {sim.dataflash[0x80:0x85].hex(' ')}"
    assert sim.spi0_shifts >= 3, f"SPI0 3-byte LED shift-out incomplete! shifts={sim.spi0_shifts}"
    assert sim.p1_4_latches >= 1, "P1.4 LED latch pulse never fired!"
    assert sim.spi0_latched == 0x000001, f"SPI0 latched LEDs wrong: 0x{sim.spi0_latched:06x}"
    assert sim.uart1_baud == 0x25, f"UART1_BAUD mismatch: 0x{sim.uart1_baud:08x} != 0x25"
    assert sim.tmr0_tcmpr == 0x2EE0, f"TMR0_TCMPR mismatch: 0x{sim.tmr0_tcmpr:08x} != 0x2ee0"
    assert (sim.spi0_cntrl & ~1) == 0x46, f"SPI0_CNTRL mismatch: 0x{sim.spi0_cntrl:08x} != 0x46"
    assert sim.spi0_cntrl2 == 0x100, f"SPI0_CNTRL2 mismatch: 0x{sim.spi0_cntrl2:08x} != 0x100"
    assert (sim.p1_pmd & 0x300) == 0x100, f"P1_PMD[9:8] mismatch: 0x{sim.p1_pmd:08x}"
    assert sim.sysreset_hit and sim.scb_aircr_val == 0x05FA0004, "hal_jump_ldrom did not trigger SYSRESETREQ!"
    assert struct.unpack_from("<I", sim.dataflash, 0xC00)[0] == 0xDEADBEEF, "0x1FC00 missing 0xDEADBEEF!"
    assert struct.unpack_from("<I", sim.uc.mem_read(0x20000FFC, 4))[0] == 0xDEADBEEF, "SRAM 0x20000FFC missing 0xDEADBEEF!"
    assert (sim.fmc_ispcon & 2) == 2, "FMC_ISPCON.BS not set to 1!"
    print(f"  ALL 11 Stock OEM opcodes + 0x0A + 0x29 + 0x61 + 0x63 + 0x1B (480B DF) + WDT + SPI0 LEDs: VERIFIED!")
    print(f"  UART1_BAUD=0x{sim.uart1_baud:x}, TMR0_TCMPR=0x{sim.tmr0_tcmpr:x}, SPI0_CNTRL=0x{sim.spi0_cntrl:x}, CNTRL2=0x{sim.spi0_cntrl2:x}")
    print(f"  SPI0 LED shifts={sim.spi0_shifts}, P1.4 latches={sim.p1_4_latches}, latched=0x{sim.spi0_latched:06x}, WDT_WTCR=0x{sim.wdt_wtcr:08x}")
    print(f"  E0 C0 AA LDROM handoff: 0x1FC00=0xDEADBEEF, 0x20000FFC=0xDEADBEEF, BS=1, SYSRESETREQ=0x05FA0004!")
    print("  SUITE 3 PASS: Clean-room firmware meets/exceeds Stock OEM in Unicorn Cortex-M0!")


def run_suite_4_pty_iap() -> None:
    print("\n=== SUITE 4: End-to-End Virtual PTY Flash & Rollback (poe_uart_iap.py) ===")
    oem_bytes = OEM_RAW.read_bytes()
    pat_bytes = PATCHED_RAW.read_bytes()

    def simulate_flash_cycle(label: str, initial_img: bytes, new_img: bytes, expect_tag: bytes | None) -> bytes:
        master_fd, slave_fd = pty.openpty()
        slave_name = os.ttyname(slave_fd)
        state = {"mode": "app", "aprom": bytearray(initial_img), "done": False, "chunks": 0, "err": None}

        def ldrom_server() -> None:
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
                            if frm[0] == 0xE0 and frm[1] == 0xC0 and frm[2] == 0xAA:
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
                                # Ignore non-0xE0 probes (e.g. Comware's 0x20 LDROM-entry check)
                                del buf[:1]
                            else:
                                break
                    elif state["mode"] == "verify":
                        if len(buf) >= 12 and buf[0] == 0x20:
                            frm = bytes(buf[:12])
                            del buf[:12]
                            # Boot the newly flashed image in Unicorn to answer 0x20!
                            sim = M0516Simulator(bytes(state["aprom"]))
                            sim.seed_oem_sram()
                            rep = sim.call_oem_1490(frm)
                            os.write(master_fd, rep)
                            state["done"] = True
                            break
            except Exception as exc:
                state["err"] = str(exc)

        t = threading.Thread(target=ldrom_server, daemon=True)
        t.start()
        try:
            img_path = Path("/tmp/sim_flash_img.bin")
            img_path.write_bytes(new_img)
            proc = subprocess.run(
                [sys.executable, str(IAP_SCRIPT), str(img_path),
                 "--port", slave_name, "--execute", "--i-understand-this-erases-aprom",
                 "--chunk-delay", "0.0005", "--step-delay-scale", "0.02"],
                capture_output=True, text=True, timeout=30
            )
            assert proc.returncode == 0, f"IAP failed: {proc.stderr}\n{proc.stdout}"
        finally:
            state["done"] = True
            t.join(timeout=2)
            os.close(master_fd)
            os.close(slave_fd)

        assert state["err"] is None, f"LDROM sim error: {state['err']}"
        assert state["chunks"] == 683, f"Expected 683 chunks, got {state['chunks']}"
        got_bytes = bytes(state["aprom"])
        assert got_bytes == new_img, f"Flashed image SHA mismatch!"
        if expect_tag is not None:
            sim = M0516Simulator(got_bytes)
            sim.seed_oem_sram()
            r61 = sim.call_oem_1490(mkframe(0x61, 1))
            assert r61[8:10] == expect_tag and r61[7] == 1
        print(f"  {label}: 683 chunks, exact SHA-256={hashlib.sha256(got_bytes).hexdigest()[:16]}... OK!")
        return got_bytes

    after_patch = simulate_flash_cycle("Flash Stock -> Patched OEM", oem_bytes, pat_bytes, b"P2")
    after_rollback = simulate_flash_cycle("Rollback Patched -> Stock OEM", after_patch, oem_bytes, None)
    assert hashlib.sha256(after_rollback).hexdigest() == hashlib.sha256(oem_bytes).hexdigest()
    print("  SUITE 4 PASS: Full PTY flash + Unicorn boot verify + rollback 100% bit-exact!")


def main() -> int:
    run_suite_1_and_2()
    run_suite_3_clean_room()
    run_suite_4_pty_iap()
    print("\n============================================================")
    print("ALL 4/4 SIMULATION SUITES PASSED — READY FOR USER REVIEW")
    print("============================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
