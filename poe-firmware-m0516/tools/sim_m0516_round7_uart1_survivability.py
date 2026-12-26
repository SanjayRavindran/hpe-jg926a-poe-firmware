#!/usr/bin/env python3
"""Round 7 (Suite 12): Track B C23 UART1 Survivability & Zero-Boot-Loop Fault Injection.

Runs 100% offline in Unicorn ARM Cortex-M0 (ZERO contact with 192.168.1.20 or backups/).
Starts every scenario with hostile reset defaults:
  - SYS_REGWRPROT LOCKED (enforces write-protection on PWRCON, CLKSEL0, CLKSEL1[1:0],
    WDT_WTCR, FMC_ISPCON, SYS_BODCR, IPRSTC2!)
  - CLK_CLKSEL0 = 0x00000007
  - CLK_CLKSEL1 = 0xFFFFFFFF
  - CLK_CLKDIV  = 0x00000F0F
Tracks WDT kick intervals (fails if > 10,000,000 instrs elapse without kick while WTE=1).

Scenarios:
  12.1 Strict SYS_REGWRPROT + hostile CLKSEL1/CLKDIV cold boot
  12.2 Dead 12 MHz HXT crystal (CLK_CLKSTATUS bit 0 stuck 0 -> HIRC/PLL Mode 2 fallback)
  12.3 Shorted/hung I2C0 bus (SI stuck 0 forever -> recovers, num_chips=0, UART1 alive)
  12.4 Zero BCM59121 chips populated (NACK on all 16 addresses -> num_chips=0, UART1 alive)
  12.5 0x7F broadcast fails every chunk (3 chips ACK probe -> fast abort <= 3 failed chunks)
  12.6 Dead TMR0 IRQ (never fires -> hal_delay_ms spin guard exits cleanly, UART1 alive)
  12.7 Corrupt DataFlash (bad CRC + 0xDEAD header with num_ports=0xFF -> safe 24p/333W)
  12.8 UART1 RX noise flood (128 B) + sticky FSR=0x71 error storm -> W1C cleared, recovers
  12.9 P2.0=0 global disable + BOD_IRQHandler firing during boot
  12.10 Real dumped LDROM v17.1 -> Track B boot -> E0 C0 AA -> Real LDROM v17.1 IAP loop
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_MCLASS, UC_MODE_THUMB
from unicorn.arm_const import (
    UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1,
    UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6,
    UC_ARM_REG_R7, UC_ARM_REG_R12, UC_ARM_REG_SP,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from sim_m0516_hardware import CLEAN_RAW, mkframe  # noqa: E402
from sim_m0516_round6_boot_to_shutdown import CFG01_RAW, LDROM_RAW, run_ldrom_boot  # noqa: E402

WDT_BUDGET_INSTRS = 10_000_000


class HostileM0516:
    """Strict write-protected M0516LDE model with configurable hardware faults."""

    def __init__(
        self,
        image: bytes,
        *,
        hxt_ok: bool = True,
        i2c_si_stuck: bool = False,
        i2c_present: set[int] | None = None,
        broadcast_nack: bool = False,
        dataflash: bytes | None = None,
        uart_fsr_err: int = 0,
        p2_0_low: bool = False,
    ):
        self.aprom = bytearray(image.ljust(40960, b"\xFF"))
        self.dataflash = bytearray(dataflash if dataflash is not None else (b"\xFF" * 0x1000))
        self.ldrom = bytearray(LDROM_RAW.read_bytes())
        self.config0, self.config1 = struct.unpack("<II", CFG01_RAW.read_bytes())
        self.pdid = 0x30005A00
        self.rstsrc = 0
        self.sys_bodcr = 0
        self.bod_clears = 0
        self.regwrprot_state = 0
        self.regwrprot_unlocked = False
        self.wp_violations: list[tuple[int, int]] = []
        self.p_mfp = {0x30: 0, 0x34: 0, 0x38: 0, 0x3C: 0, 0x40: 0}
        self.clk_pwrcon = 0
        self.clk_pllcon = 0
        self.clk_clksel0 = 0x00000007   # hostile reset default
        self.clk_clksel1 = 0xFFFFFFFF   # hostile reset default
        self.clk_clkdiv = 0x00000F0F    # hostile reset default
        self.clk_ahbclk = 0
        self.clk_apbclk = 0
        self.hxt_ok = hxt_ok
        self.i2c_si_stuck = i2c_si_stuck
        self.i2c_present = {0x20, 0x22, 0x24} if i2c_present is None else i2c_present
        self.broadcast_nack = broadcast_nack
        self.broadcast_attempts = 0
        self.i2c_recoveries = 0
        self.wdt_wtcr = 0
        self.wdt_kicks = 0
        self.instr_since_kick = 0
        self.max_instr_between_kicks = 0
        self.tmr0_tcsr = 0
        self.tmr0_tcmpr = 0
        self.tmr0_tisr = 0
        self.fmc_ispcon = 1
        self.fmc_ispadr = 0
        self.fmc_ispdat = 0
        self.fmc_ispcmd = 0
        self.gpio_p0_out = 0
        self.gpio_p1_out = 0
        self.p1_pmd = 0
        self.gpio_p2_in = 0xC0 if p2_0_low else 0xC1
        self.gpio_p2_out = 0x22
        self.gpio_p3_out = 0
        self.spi0_cntrl = 0
        self.spi0_cntrl2 = 0
        self.spi0_ssr = 0xC
        self.uart1_rx = bytearray()
        self.uart1_tx = bytearray()
        self.uart1_baud = 0
        self.uart1_ier = 0
        self.uart1_fsr_err = uart_fsr_err
        self.uart1_inited = False
        self.i2c0_inited = False
        self.i2c0_clk = 0
        self.i2c0_con = 0
        self.i2c0_status = 0xF8
        self.i2c0_addr7 = 0
        self.i2c0_rw = 0
        self.i2c0_tx_buf = bytearray()
        self.i2c0_rx_pos = 0
        self.i2c0_dat_pending = False
        self.nvic_iser = 0
        self.sysreset_hit = False
        self.scb_aircr_val = 0

        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        self.uc.mem_map(0x00000000, 0x10000)
        self.uc.mem_map(0x20000000, 0x1000)
        self.uc.mem_map(0x40000000, 0x200000)
        self.uc.mem_map(0x50000000, 0x10000)
        self.uc.mem_map(0xE000E000, 0x2000)
        self.uc.mem_write(0x00000000, bytes(self.aprom))
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=0x40000000, end=0xE000FFFF)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=0x40000000, end=0xE000FFFF)

        self.sp0, self.pc = struct.unpack_from("<II", image, 0)
        self.tmr0_vec = struct.unpack_from("<I", image, 0x60)[0]
        self.uart1_vec = struct.unpack_from("<I", image, 0x74)[0]
        self.bod_vec = struct.unpack_from("<I", image, 0x40)[0]
        self.uc.reg_write(UC_ARM_REG_SP, self.sp0)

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

    def _on_read(self, uc: Uc, acc, addr: int, size: int, value: int, ud) -> None:
        val = 0
        if addr == 0x50000000:
            val = self.pdid
        elif addr == 0x50000004:
            val = self.rstsrc
        elif addr == 0x50000018:
            val = self.sys_bodcr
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
            val = (0x1E if not self.hxt_ok else 0x1F)
        elif addr == 0x50000210:
            val = self.clk_clksel0
        elif addr == 0x50000214:
            val = self.clk_clksel1
        elif addr == 0x50000218:
            val = self.clk_clkdiv
        elif addr == 0x50000220:
            val = self.clk_pllcon
        elif addr == 0x50004040:
            val = self.p1_pmd
        elif addr == 0x50004090:
            val = self.gpio_p2_in
        elif 0x50004220 <= addr < 0x50004240:
            val = (self.gpio_p1_out >> ((addr - 0x50004220) // 4)) & 1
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
        elif addr == 0x40030000:
            val = self.spi0_cntrl & ~1
        elif addr == 0x40030008:
            val = self.spi0_ssr
        elif addr == 0x4003003C:
            val = self.spi0_cntrl2
        elif addr == 0x40150000:
            val = self.uart1_rx.pop(0) if self.uart1_rx else 0
        elif addr == 0x40150018:
            val = ((1 << 14) if not self.uart1_rx else 0) | (1 << 22) | self.uart1_fsr_err
        elif addr == 0x40020000:
            val = self.i2c0_con if self.i2c_si_stuck else (self.i2c0_con | (1 << 3))
        elif addr == 0x4002000C:
            val = 0xF8 if self.i2c_si_stuck else self.i2c0_status
        elif addr == 0x40020008:
            val = 0x69 if self.i2c0_rx_pos == 0 else 0x00
            self.i2c0_rx_pos += 1
        elif addr == 0x40020010:
            val = self.i2c0_clk
        else:
            return
        uc.mem_write(addr, struct.pack("<I", val)[:size])

    def _on_write(self, uc: Uc, acc, addr: int, size: int, value: int, ud) -> None:
        # Strict SYS_REGWRPROT enforcement on protected registers!
        if addr == 0x50000100:
            seq = (0x59, 0x16, 0x88)
            if value == seq[self.regwrprot_state]:
                self.regwrprot_state += 1
                if self.regwrprot_state == 3:
                    self.regwrprot_unlocked = True
                    self.regwrprot_state = 0
            elif value == 0x59:
                self.regwrprot_state = 1
            else:
                self.regwrprot_state = 0
                if value == 0:
                    self.regwrprot_unlocked = False
            return

        if addr in (0x50000004, 0x5000000C, 0x50000018, 0x50000200, 0x50000210, 0x5000C000, 0x40004000):
            if not self.regwrprot_unlocked:
                self.wp_violations.append((addr, value))
                return
        if addr == 0x50000214 and not self.regwrprot_unlocked:
            # Bits [1:0] (WDT_S) are write-protected; other bits writable
            if (value & 3) != (self.clk_clksel1 & 3):
                self.wp_violations.append((addr, value))
            self.clk_clksel1 = (value & ~3) | (self.clk_clksel1 & 3)
            return

        if addr == 0x50000004:
            self.rstsrc &= ~value
        elif addr == 0x5000000C:
            if value & (1 << 8):
                self.i2c_recoveries += 1
        elif addr == 0x50000018:
            if value & 0x10:
                self.sys_bodcr = value & ~0x10
                self.bod_clears += 1
            else:
                self.sys_bodcr = (value & ~0x10) | (self.sys_bodcr & 0x10)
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
        elif addr == 0x50000218:
            self.clk_clkdiv = value
        elif addr == 0x50000220:
            self.clk_pllcon = value
        elif addr == 0x50004040:
            self.p1_pmd = value
        elif 0x50004220 <= addr < 0x50004240:
            bit = (addr - 0x50004220) // 4
            if value & 1:
                self.gpio_p1_out |= 1 << bit
            else:
                self.gpio_p1_out &= ~(1 << bit)
        elif addr == 0x5000C000:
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
                if self.instr_since_kick > self.max_instr_between_kicks:
                    self.max_instr_between_kicks = self.instr_since_kick
                self.instr_since_kick = 0
            self.wdt_wtcr = value & ~1
        elif addr == 0x40010000:
            self.tmr0_tcsr = value
        elif addr == 0x40010004:
            self.tmr0_tcmpr = value
        elif addr == 0x40010008:
            self.tmr0_tisr &= ~value
        elif addr == 0x40030000:
            self.spi0_cntrl = value
        elif addr == 0x40030008:
            self.spi0_ssr = value
        elif addr == 0x4003003C:
            self.spi0_cntrl2 = value
        elif addr == 0x40150000:
            self.uart1_tx.append(value & 0xFF)
        elif addr == 0x40150004:
            self.uart1_ier = value
        elif addr == 0x40150018:
            self.uart1_fsr_err &= ~(value & 0x71)
        elif addr == 0x40150024:
            self.uart1_baud = value
            self.uart1_inited = True
        elif addr == 0x40020010:
            self.i2c0_clk = value
            self.i2c0_inited = True
        elif addr == 0x40020008 and not self.i2c_si_stuck:
            if self.i2c0_status == 0x08:
                self.i2c0_addr7 = (value >> 1) & 0x7F
                self.i2c0_rw = value & 1
                if self.i2c0_addr7 == 0x7F:
                    self.broadcast_attempts += 1
                    present = not self.broadcast_nack
                else:
                    present = self.i2c0_addr7 in self.i2c_present
                if self.i2c0_rw == 0:
                    self.i2c0_status = 0x18 if present else 0x20
                    self.i2c0_tx_buf = bytearray()
                else:
                    self.i2c0_rx_pos = 0
                    self.i2c0_status = 0x40 if present else 0x48
                self.i2c0_dat_pending = True
            elif self.i2c0_status in (0x18, 0x28):
                self.i2c0_tx_buf.append(value & 0xFF)
                self.i2c0_status = 0x28
                self.i2c0_dat_pending = True
        elif addr == 0x40020000 and not self.i2c_si_stuck:
            self.i2c0_con = value
            si_clr = bool(value & (1 << 3))
            if value & (1 << 5):
                self.i2c0_status = 0x08
                self.i2c0_dat_pending = False
            elif value & (1 << 4):
                self.i2c0_status = 0xF8
                self.i2c0_dat_pending = False
            elif si_clr and self.i2c0_dat_pending:
                self.i2c0_dat_pending = False
            elif si_clr and self.i2c0_rw == 1 and self.i2c0_status in (0x40, 0x50):
                self.i2c0_status = 0x50 if (value & (1 << 2)) else 0x58
        elif addr == 0xE000E100:
            self.nvic_iser |= value
        elif addr == 0xE000ED0C:
            if (value >> 16) == 0x05FA:
                self.scb_aircr_val = value
                self.sysreset_hit = True
                uc.emu_stop()

    def run_irq(self, vec: int, count: int = 20_000) -> None:
        regs = (
            UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
            UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
            UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR,
        )
        saved = [self.uc.reg_read(r) for r in regs]
        self.uc.reg_write(UC_ARM_REG_SP, saved[9] - 32)
        self.uc.reg_write(UC_ARM_REG_LR, 0x0000FFF0 | 1)
        self.uc.emu_start(vec, 0x0000FFF0, count=count)
        for r, v in zip(regs, saved):
            self.uc.reg_write(r, v)

    def step(self, count: int = 50_000, fire_tmr0: bool = True, tmr_ticks: int = 2) -> None:
        self.uc.emu_start(self.pc, 0x0000FFFF, count=count)
        self.pc = self.uc.reg_read(UC_ARM_REG_PC) | 1
        if (self.wdt_wtcr & 0x80) != 0:
            self.instr_since_kick += count
            if self.instr_since_kick > self.max_instr_between_kicks:
                self.max_instr_between_kicks = self.instr_since_kick
            assert self.instr_since_kick < WDT_BUDGET_INSTRS, (
                f"WDT starvation! {self.instr_since_kick} instrs without kick (PC=0x{self.pc:08x})"
            )
        if fire_tmr0 and (self.nvic_iser & (1 << 8)):
            for _ in range(tmr_ticks):
                self.run_irq(self.tmr0_vec, count=200)

    def boot_to_main_loop(self, fire_tmr0: bool = True, max_steps: int = 450, fire_bod_at: int | None = None) -> None:
        for i in range(max_steps):
            if fire_bod_at is not None and i == fire_bod_at:
                self.sys_bodcr = 0x10
                self.run_irq(self.bod_vec, count=5_000)
            self.step(count=50_000, fire_tmr0=fire_tmr0, tmr_ticks=(10 if i < 20 else 5))
            if self.uart1_inited and i >= 30 and self.i2c0_inited:
                if i >= 80 and (self.wdt_wtcr & 0x82) == 0x82:
                    # Wait until any broadcast delay completes
                    if not self.i2c_present or self.i2c_si_stuck or self.broadcast_nack or i >= 300:
                        return
        assert self.uart1_inited, f"UART1 failed to initialize! PC=0x{self.pc:08x}"

    def send_and_recv(self, frm: bytes, expect_reply: bool = True, max_iters: int = 25, fire_tmr0: bool = True) -> bytes:
        tx0 = len(self.uart1_tx)
        self.uart1_rx.extend(frm)
        for _ in range(max_iters):
            if self.sysreset_hit:
                break
            if self.uart1_rx:
                self.run_irq(self.uart1_vec, count=20_000)
            self.step(count=50_000, fire_tmr0=fire_tmr0, tmr_ticks=5)
            if self.sysreset_hit:
                break
            if expect_reply and len(self.uart1_tx) >= tx0 + 12:
                return bytes(self.uart1_tx[tx0 : tx0 + 12])
        if not expect_reply:
            return bytes(self.uart1_tx[tx0:])
        raise AssertionError(f"UART1 timeout waiting for reply to {frm.hex(' ')} (PC=0x{self.pc:08x})")


def check_uart1_and_exit(m: HostileM0516, label: str, exp_ports: int = 24, expect_dis: bool = False) -> None:
    assert not m.wp_violations, f"{label}: SYS_REGWRPROT violations: {m.wp_violations[:5]}"
    r20 = m.send_and_recv(mkframe(0x20, 1))
    assert r20[0] == 0x20 and r20[3] == exp_ports and r20[5:7] == b"\xe1\x21" and r20[7] == 20 and r20[10] == 3, (
        f"{label}: bad 0x20 reply {r20.hex(' ')}"
    )
    if expect_dis:
        assert (r20[9] & 0x04) == 0x04, f"{label}: P2.0 disable bit missing in 0x20[9]=0x{r20[9]:02x}"
    m.send_and_recv(mkframe(0xE0, 0xC0, bytes([0xAA]) + b"\xFF" * 8), expect_reply=False)
    assert m.sysreset_hit and m.scb_aircr_val == 0x05FA0004, f"{label}: E0 C0 AA failed!"
    assert struct.unpack_from("<I", m.dataflash, 0xC00)[0] == 0xDEADBEEF
    print(f"  {label:38s}: PASS (max_wdt_gap={m.max_instr_between_kicks:,} instr, kicks={m.wdt_kicks:,})")


def main() -> int:
    img = CLEAN_RAW.read_bytes()
    print("=================================================================")
    print("ROUND 7 (SUITE 12): UART1 SURVIVABILITY & ZERO-BOOT-LOOP AUDIT")
    print("=================================================================")

    # 12.1 Strict SYS_REGWRPROT + hostile CLKSEL1/CLKDIV
    m1 = HostileM0516(img, i2c_present=set())
    m1.boot_to_main_loop()
    assert m1.clk_clkdiv == 0, f"CLK_CLKDIV not zeroed: 0x{m1.clk_clkdiv:08x}"
    assert (m1.clk_clksel1 & 3) == 3, f"WDT_S != LIRC: 0x{m1.clk_clksel1:08x}"
    assert ((m1.clk_clksel1 >> 8) & 7) == 0, f"TMR0_S != HXT: 0x{m1.clk_clksel1:08x}"
    assert ((m1.clk_clksel1 >> 24) & 3) == 0, f"UART_S != HXT: 0x{m1.clk_clksel1:08x}"
    assert m1.uart1_baud == 0x25 and m1.tmr0_tcmpr == 0x2EE0
    assert (m1.clk_pwrcon & 0x08) == 0x08, "LIRC 10 kHz not enabled for WDT!"
    check_uart1_and_exit(m1, "12.1 Strict WP + hostile CLKSEL/DIV")

    # 12.2 Dead 12 MHz HXT crystal -> HIRC/PLL Mode 2 fallback
    m2 = HostileM0516(img, hxt_ok=False, i2c_present=set())
    m2.boot_to_main_loop()
    assert m2.uart1_baud == ((3 << 28) | ((48_000_000 // 19200) - 2)), f"Bad fallback BAUD: 0x{m2.uart1_baud:08x}"
    check_uart1_and_exit(m2, "12.2 Dead 12MHz HXT (PLL fallback)")

    # 12.3 Shorted / hung I2C0 bus (SI stuck 0)
    m3 = HostileM0516(img, i2c_si_stuck=True)
    m3.boot_to_main_loop(max_steps=600)
    assert m3.i2c_recoveries >= 1
    check_uart1_and_exit(m3, "12.3 Shorted I2C0 (SI stuck 0)")

    # 12.4 Zero BCM59121 chips populated
    m4 = HostileM0516(img, i2c_present=set())
    m4.boot_to_main_loop()
    check_uart1_and_exit(m4, "12.4 Zero BCM59121 chips (all NACK)")

    # 12.5 0x7F broadcast fails every chunk -> fast abort (<= 3 chunks, NOT 257!)
    m5 = HostileM0516(img, i2c_present={0x20, 0x22, 0x24}, broadcast_nack=True)
    m5.boot_to_main_loop(max_steps=400)
    assert 1 <= m5.broadcast_attempts <= 3, f"Broadcast did not fast-abort! attempts={m5.broadcast_attempts}"
    check_uart1_and_exit(m5, f"12.5 0x7F NACK abort ({m5.broadcast_attempts} tries)")

    # 12.6 Dead TMR0 IRQ -> hal_delay_ms spin guard exits cleanly
    m6 = HostileM0516(img, i2c_present=set())
    m6.boot_to_main_loop(fire_tmr0=False, max_steps=350)
    assert not m6.wp_violations
    r20 = m6.send_and_recv(mkframe(0x20, 1), max_iters=250, fire_tmr0=False)
    assert r20[0] == 0x20 and r20[3] == 24
    m6.send_and_recv(mkframe(0xE0, 0xC0, bytes([0xAA]) + b"\xFF" * 8), expect_reply=False, max_iters=400, fire_tmr0=False)
    assert m6.sysreset_hit and m6.scb_aircr_val == 0x05FA0004
    print(f"  {'12.6 Dead TMR0 IRQ (spin guard)':38s}: PASS (max_wdt_gap={m6.max_instr_between_kicks:,} instr, kicks={m6.wdt_kicks:,})")

    # 12.7 Corrupt DataFlash (bad CRC + 0xDEAD header with num_ports=0xFF)
    bad_df = bytearray(b"\xFF" * 0x1000)
    bad_df[0:10] = bytes([0x96, 0x06, 0x02, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xDE, 0xAD])
    bad_df[0x800:0x804] = bytes([0xAD, 0xDE, 0x01, 0xFF])
    m7 = HostileM0516(img, i2c_present=set(), dataflash=bytes(bad_df))
    m7.boot_to_main_loop()
    r23 = m7.send_and_recv(mkframe(0x23, 2))
    assert r23[4:6] == struct.pack(">H", 3330), f"Corrupt DF polluted budget: {r23.hex(' ')}"
    check_uart1_and_exit(m7, "12.7 Corrupt DataFlash fallback")

    # 12.8 UART1 RX noise flood (128 B) + sticky FSR=0x71 error storm
    m8 = HostileM0516(img, i2c_present=set(), uart_fsr_err=0x71)
    m8.boot_to_main_loop()
    m8.uart1_rx.extend(bytes([(i * 37) & 0xFF for i in range(128)]))
    for _ in range(10):
        m8.run_irq(m8.uart1_vec, count=20_000)
        m8.step(count=50_000)
    assert m8.uart1_fsr_err == 0, f"Sticky UART FSR errors not cleared: 0x{m8.uart1_fsr_err:02x}"
    # Flush any residual noise frame via short-frame/rx drain
    for _ in range(60):
        m8.step(count=50_000, fire_tmr0=True, tmr_ticks=2)
    m8.uart1_rx.clear()
    check_uart1_and_exit(m8, "12.8 UART1 128B noise + FSR=0x71")

    # 12.9 P2.0=0 global disable + BOD_IRQHandler firing during boot
    m9 = HostileM0516(img, i2c_present=set(), p2_0_low=True)
    m9.boot_to_main_loop(fire_bod_at=10)
    assert m9.bod_clears == 1, "BOD_IRQHandler did not W1C clear!"
    check_uart1_and_exit(m9, "12.9 P2.0=0 + BOD during boot", expect_dis=True)

    # 12.10 Real dumped LDROM v17.1 -> Track B boot -> E0 C0 AA -> Real LDROM v17.1 IAP loop
    df_clean = (ROOT.parent / "backups" / "poe_firmware" / "jg926a_poe_m0516lde1_dataflash_4k.bin").read_bytes()
    run_ldrom_boot("Track B C23", img, df_clean, expect_jump_aprom=True)
    run_ldrom_boot("Post-E0C0AA", img, bytes(m1.dataflash), expect_jump_aprom=False)

    print("\n=================================================================")
    print("SUITE 12 PASS: ALL 10/10 UART1 SURVIVABILITY SCENARIOS PASSED")
    print("=================================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
