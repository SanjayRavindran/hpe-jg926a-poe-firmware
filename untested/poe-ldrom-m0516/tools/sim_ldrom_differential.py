#!/usr/bin/env python3
"""Differential Unicorn ARM Cortex-M0 suite: Real LDROM v17.1 vs Clean-Room C23 LDROM.

8 Scenarios:
  1. Valid Track B (CRC=0xfe16) APROM boot -> BS=0, AIRCR=0x05FA0004, erases=0
  2. CONFIG0 bit 7 set (CBS=11) -> cleared to CBS=01 (clean-room preserves CONFIG1)
  3. 0x1FC00 == 0xDEADBEEF -> 80-page APROM erase + IAP loop
  4. Corrupt APROM CRC -> 80-page APROM erase + IAP loop
  5. 0x20 -> exact 0xAF frame match; bad checksum -> 0xFE match
  6. 0x09 safe exit -> replies 09 00..09 and reboots (erases=0)
  7. End-to-end 683-chunk poe_tool_host PTY flash of Track B (CRC=0xfe16) -> bit-exact
  8. Dead 12 MHz HXT crystal -> clean-room HIRC UART1 Mode 2 fallback + 0x20/0x09
"""
from __future__ import annotations

import hashlib
import os
import pty
import select
import struct
import subprocess
import sys
import time
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_THUMB, Uc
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
REPO_ROOT = ROOT.parent.parent if (ROOT.parent.name == "untested") else ROOT.parent
OEM_LDROM = REPO_ROOT / "backups" / "poe_firmware" / "jg926a_poe_m0516lde1_ldrom_4k.bin"
CLEAN_LDROM = ROOT / "build" / "m0516lde1_ldrom_4k.bin"
TRACK_B_RAW = REPO_ROOT / "poe-firmware-m0516" / "build" / "m0516lde1_poe_raw_40k.bin"
POE_TOOL_HOST = REPO_ROOT / "poe-firmware-m0516" / "build" / "poe_tool_host"

EXP_AF = bytes.fromhex("af00e12101e12111010001c7")
EXP_09 = bytes.fromhex("090000000000000000000009")


def mkframe12(op: int, b1: int = 0x00, b2: int = 0x00) -> bytes:
    pl = bytearray([op, b1, b2] + [0xFF] * 8)
    pl.append(sum(pl) & 0xFF)
    return bytes(pl)


class LDROMM0516:
    def __init__(
        self,
        ldrom_bytes: bytes,
        aprom_bytes: bytes,
        *,
        iap_flag: int = 0xFFFFFFFF,
        config0: int = 0xF82FFF7F,
        config1: int = 0x12345678,
        hxt_ok: bool = True,
    ):
        assert len(ldrom_bytes) == 4096
        self.ldrom = ldrom_bytes
        self.aprom = bytearray(aprom_bytes.ljust(0x10000, b"\xFF")[:0x10000])
        self.dataflash = bytearray(b"\xFF" * 0x1000)
        struct.pack_into("<I", self.dataflash, 0xC00, iap_flag)
        self.config0 = config0
        self.config1 = config1
        self.hxt_ok = hxt_ok

        self.clk_pwrcon = 0
        self.clk_ahbclk = 0x05  # DS_M051 reset value (ISP_EN bit 2 = 1)
        self.clk_apbclk = 0
        self.clk_clksel0 = 0
        self.clk_clksel1 = 0
        self.clk_clkdiv = 0
        self.clk_pllcon = 0x0005C22E  # DS_M051 PLLCON reset value (NOT CLKSTATUS!)
        self.sys_regwrprot = 0
        self.unlock_step = 0
        self.reg_unlocked = False
        self.sys_rstsrc = 0
        self.sys_iprstc2 = 0
        self.sys_bodcr = 0x00000010
        self.sys_porcr = 0
        self.sys_p1_mfp = 0
        self.p2_pmd = 0xFFFFFFFF
        self.p25_dout = 1
        self.wdt_wtcr = 0x0700
        self.fmc_ispcon = 0x03
        self.fmc_ispadr = 0
        self.fmc_ispdat = 0
        self.fmc_ispcmd = 0
        self.fmc_isptrg = 0
        self.uart1_ier = 0
        self.uart1_baud = 0
        self.uart1_rx = bytearray()
        self.uart1_tx = bytearray()
        self.systick_ctrl = 0x00010000
        self.systick_load = 0
        self.nvic_iser = 0
        self.scb_aircr = 0
        self.sysreset_hit = False
        self.aprom_erases = 0
        self.flag_erases = 0
        self.cfg_erases = 0

        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.uc.mem_map(0x00000000, 0x10000)
        self.uc.mem_write(0x00000000, ldrom_bytes)
        self.uc.mem_map(0x20000000, 0x10000)
        self.uc.mem_map(0x40000000, 0x200000)
        self.uc.mem_map(0x50000000, 0x100000)
        self.uc.mem_map(0xE000E000, 0x2000)

        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=0x40000000, end=0x50100000)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=0x40000000, end=0x50100000)
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=0xE000E000, end=0xE000FFFF)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=0xE000E000, end=0xE000FFFF)

        sp = struct.unpack_from("<I", ldrom_bytes, 0)[0]
        pc = struct.unpack_from("<I", ldrom_bytes, 4)[0]
        self.systick_vec = struct.unpack_from("<I", ldrom_bytes, 15 * 4)[0]
        self.bod_vec = struct.unpack_from("<I", ldrom_bytes, 16 * 4)[0]
        self.wdt_vec = struct.unpack_from("<I", ldrom_bytes, 17 * 4)[0]
        self.uart1_vec = struct.unpack_from("<I", ldrom_bytes, 29 * 4)[0]
        self.uc.reg_write(UC_ARM_REG_SP, sp)
        self.uc.reg_write(UC_ARM_REG_PC, pc | 1)

    def _fmc_read(self, addr: int) -> int:
        if 0x00000000 <= addr <= 0x0000FFFC:
            return struct.unpack_from("<I", self.aprom, addr)[0]
        if 0x0001F000 <= addr <= 0x0001FFFC:
            return struct.unpack_from("<I", self.dataflash, addr - 0x0001F000)[0]
        if addr == 0x00300000:
            return self.config0
        if addr == 0x00300004:
            return self.config1
        return 0xFFFFFFFF

    def _fmc_exec(self) -> None:
        a = self.fmc_ispadr
        if self.fmc_ispcmd == 0x00:
            self.fmc_ispdat = self._fmc_read(a)
        elif self.fmc_ispcmd == 0x21:
            if 0x00000000 <= a <= 0x0000FFFC:
                struct.pack_into("<I", self.aprom, a, self.fmc_ispdat)
            elif 0x0001F000 <= a <= 0x0001FFFC:
                struct.pack_into("<I", self.dataflash, a - 0x0001F000, self.fmc_ispdat)
            elif a == 0x00300000 and (self.fmc_ispcon & 0x10):
                self.config0 = self.fmc_ispdat
            elif a == 0x00300004 and (self.fmc_ispcon & 0x10):
                self.config1 = self.fmc_ispdat
        elif self.fmc_ispcmd == 0x22:
            if 0x00000000 <= a < 0x00010000:
                pg = a & ~0x1FF
                self.aprom[pg:pg + 0x200] = b"\xFF" * 0x200
                self.aprom_erases += 1
            elif 0x0001F000 <= a < 0x00020000:
                pg = (a - 0x0001F000) & ~0x1FF
                self.dataflash[pg:pg + 0x200] = b"\xFF" * 0x200
                if pg == 0xC00:
                    self.flag_erases += 1
            elif a == 0x00300000 and (self.fmc_ispcon & 0x10):
                self.config0 = 0xFFFFFFFF
                self.config1 = 0xFFFFFFFF
                self.cfg_erases += 1

    def _on_read(self, uc: Uc, access, addr: int, size: int, value: int, user_data) -> None:
        val = 0
        if addr == 0x50000100:
            val = 1 if self.reg_unlocked else 0
        elif addr == 0x50000200:
            val = self.clk_pwrcon
        elif addr == 0x50000204:
            val = self.clk_ahbclk
        elif addr == 0x50000208:
            val = self.clk_apbclk
        elif addr == 0x5000020C:
            # DS_M051 §5.3.4 CLKSTATUS: bit0=XTL12M_STB, bit3=OSC10K_STB, bit4=OSC22M_STB
            val = 0x08
            if self.clk_pwrcon & 0x04:
                val |= 0x10
            if self.hxt_ok and (self.clk_pwrcon & 0x01):
                val |= 0x01
        elif addr == 0x50000210:
            val = self.clk_clksel0
        elif addr == 0x50000214:
            val = self.clk_clksel1
        elif addr == 0x50000218:
            val = self.clk_clkdiv
        elif addr == 0x50000220:
            val = self.clk_pllcon
        elif addr == 0x50000018:
            val = self.sys_bodcr
        elif addr == 0x50000024:
            val = self.sys_porcr
        elif addr == 0x50000034:
            val = self.sys_p1_mfp
        elif addr == 0x5000000C:
            val = self.sys_iprstc2
        elif addr == 0x50004080:
            val = self.p2_pmd
        elif addr == 0x50004254:
            val = self.p25_dout
        elif addr == 0x40004000:
            val = self.wdt_wtcr
        elif addr == 0x50004088 or addr == 0x5000425C:  # P2.7 = 1 selects UART1 in OEM LDROM
            val = 1 if addr == 0x5000425C else 0xFF
        elif addr == 0x5000C000:
            val = self.fmc_ispcon
        elif addr == 0x5000C004:
            val = self.fmc_ispadr
        elif addr == 0x5000C008:
            val = self.fmc_ispdat
        elif addr == 0x5000C00C:
            val = self.fmc_ispcmd
        elif addr == 0x5000C010:
            val = 0
        elif addr == 0x40150000:
            val = self.uart1_rx.pop(0) if self.uart1_rx else 0
        elif addr == 0x40150004:
            val = self.uart1_ier
        elif addr == 0x40150018:
            val = (1 << 28) | (1 << 22) | ((1 << 14) if not self.uart1_rx else 0)
        elif addr == 0x4015001C:
            val = (1 if self.uart1_rx else 0) | ((1 << 1) if (self.uart1_ier & 2) else 0)
        elif addr == 0x40150024:
            val = self.uart1_baud
        elif addr == 0xE000E010:
            val = self.systick_ctrl | 0x00010000
        elif addr == 0xE000E014:
            val = self.systick_load
        elif addr == 0xE000E100:
            val = self.nvic_iser
        elif addr == 0xE000ED0C:
            val = self.scb_aircr
        uc.mem_write(addr, val.to_bytes(4, "little"))

    def _on_write(self, uc: Uc, access, addr: int, size: int, value: int, user_data) -> None:
        if addr == 0x50000100:
            b = value & 0xFF
            self.sys_regwrprot = b
            if b == 0x59:
                self.unlock_step = 1
                self.reg_unlocked = False
            elif b == 0x16 and self.unlock_step == 1:
                self.unlock_step = 2
            elif b == 0x88 and self.unlock_step == 2:
                self.unlock_step = 3
                self.reg_unlocked = True
            else:
                self.unlock_step = 0
                self.reg_unlocked = False
        elif addr == 0x50000004:
            self.sys_rstsrc = value
        elif addr == 0x5000000C:
            self.sys_iprstc2 = value
        elif addr == 0x50000018:
            if self.reg_unlocked:
                if value & 0x10:
                    self.sys_bodcr &= ~0x10
                self.sys_bodcr = (self.sys_bodcr & 0x10) | (value & ~0x10)
        elif addr == 0x50000024:
            if self.reg_unlocked:
                self.sys_porcr = value & 0xFFFF
        elif addr == 0x50000034:
            self.sys_p1_mfp = value
        elif addr == 0x50004080:
            self.p2_pmd = value
        elif addr == 0x50004254:
            self.p25_dout = value & 1
        elif addr == 0x50000200:
            if self.reg_unlocked:
                self.clk_pwrcon = value
        elif addr == 0x50000204:
            if self.reg_unlocked:
                self.clk_ahbclk = value
        elif addr == 0x50000208:
            self.clk_apbclk = value
        elif addr == 0x50000210:
            if self.reg_unlocked:
                self.clk_clksel0 = value
        elif addr == 0x50000214:
            self.clk_clksel1 = value
        elif addr == 0x50000218:
            self.clk_clkdiv = value
        elif addr == 0x50000220:
            if self.reg_unlocked:
                self.clk_pllcon = value
        elif addr == 0x40004000:
            if self.reg_unlocked:
                if value & 0x08:
                    self.wdt_wtcr &= ~0x08
                self.wdt_wtcr = (self.wdt_wtcr & 0x08) | (value & ~0x09)
        elif addr == 0xE000E180:
            self.nvic_iser &= ~value
        elif addr == 0x5000C000:
            # FMC_ISPCON is write-protected by SYS_REGWRPROT (DS_M051 §5.4.7)
            if self.reg_unlocked and (self.clk_ahbclk & 4):
                self.fmc_ispcon = value & ~0x40
        elif addr == 0x5000C004:
            self.fmc_ispadr = value
        elif addr == 0x5000C008:
            self.fmc_ispdat = value
        elif addr == 0x5000C00C:
            self.fmc_ispcmd = value
        elif addr == 0x5000C010:
            # FMC_ISPTRG is write-protected by SYS_REGWRPROT and requires ISPEN & ISP_EN!
            if (value & 1) and self.reg_unlocked and (self.clk_ahbclk & 4) and (self.fmc_ispcon & 1):
                self._fmc_exec()
            self.fmc_isptrg = 0
        elif addr == 0x40150000:
            self.uart1_tx.append(value & 0xFF)
        elif addr == 0x40150004:
            self.uart1_ier = value
        elif addr == 0x40150024:
            self.uart1_baud = value
        elif addr == 0xE000E010:
            self.systick_ctrl = value
        elif addr == 0xE000E014:
            self.systick_load = value
        elif addr == 0xE000E100:
            self.nvic_iser |= value
        elif addr == 0xE000ED0C:
            self.scb_aircr = value
            if (value & 0xFFFF0004) == 0x05FA0004:
                self.sysreset_hit = True
                uc.emu_stop()

    def run_irq(self, vec: int, count: int = 20_000) -> None:
        if (vec & ~1) == 0:
            return
        regs = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
                UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR]
        saved = {r: self.uc.reg_read(r) for r in regs}
        sp = saved[UC_ARM_REG_SP] - 32
        self.uc.reg_write(UC_ARM_REG_SP, sp)
        self.uc.reg_write(UC_ARM_REG_LR, 0xFFFFFFF9)
        try:
            self.uc.emu_start(vec | 1, 0xFFFFFFF8, count=count)
        except Exception:
            pass
        for r, v in saved.items():
            self.uc.reg_write(r, v)

    def boot(self, max_steps: int = 80) -> None:
        for _ in range(max_steps):
            if self.sysreset_hit:
                return
            pc = self.uc.reg_read(UC_ARM_REG_PC)
            try:
                self.uc.emu_start(pc | 1, 0x1000, count=200_000)
            except Exception:
                break

    def send_and_recv(self, data: bytes, max_iters: int = 40) -> bytes:
        self.uart1_tx.clear()
        self.uart1_rx.extend(data)
        self.run_irq(self.uart1_vec, count=40_000)
        # Advance 6 x 1 ms SysTick ticks to trigger 5 ms idle-gap frame latch
        for _ in range(6):
            self.run_irq(self.systick_vec, count=10_000)
        for _ in range(max_iters):
            if self.sysreset_hit:
                break
            pc = self.uc.reg_read(UC_ARM_REG_PC)
            try:
                self.uc.emu_start(pc | 1, 0x1000, count=100_000)
            except Exception:
                break
            if (self.uart1_ier & 2) and len(self.uart1_tx) < 12:
                self.run_irq(self.uart1_vec, count=20_000)
            if len(self.uart1_tx) >= 12:
                # Let deferred action run after TX reply (E0 40 / 0x09 runs 40 KiB CRC ~6M instrs)
                defer_iters = 100 if (data[:2] == b"\xE0\x40" or data[:1] == b"\x09") else 8
                defer_count = 200_000 if (data[:2] == b"\xE0\x40" or data[:1] == b"\x09") else 100_000
                for _ in range(defer_iters):
                    if self.sysreset_hit:
                        break
                    pc = self.uc.reg_read(UC_ARM_REG_PC)
                    try:
                        self.uc.emu_start(pc | 1, 0x1000, count=defer_count)
                    except Exception:
                        break
                break
        return bytes(self.uart1_tx[:12])


def run_pty_flash_test(clean_ldrom: bytes, track_b: bytes) -> None:
    m = LDROMM0516(clean_ldrom, b"\xFF" * 0xA000, iap_flag=0xDEADBEEF, config0=0xF82FFF7F)
    m.boot()
    assert not m.sysreset_hit and m.aprom_erases == 80

    master, slave = pty.openpty()
    slave_name = os.ttyname(slave)
    cmd = [
        str(POE_TOOL_HOST), "flash", str(TRACK_B_RAW),
        "--port", slave_name, "--already-in-ldrom",
        "--chunk-delay-ms", "20", "--step-scale-pct", "10",
        "--i-understand-this-erases-aprom",
    ]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    deadline = time.monotonic() + 120.0
    buf = bytearray()
    while proc.poll() is None and time.monotonic() < deadline:
        rlist, _, _ = select.select([master], [], [], 0.005)
        if rlist:
            chunk = os.read(master, 64)
            if chunk:
                buf.extend(chunk)
        while buf:
            if len(buf) >= 2 and buf[:2] == b"\xe0\x80":
                if len(buf) < 4:
                    break
                want = 44 if buf[2:4] == b"\x9f\xd8" else 64
                if len(buf) < want:
                    break
                pkt = bytes(buf[:want])
                del buf[:want]
            elif len(buf) >= 2 and buf[:2] == b"\xe0\x40":
                pkt = bytes(buf[:2])
                del buf[:2]
            elif len(buf) >= 12:
                pkt = bytes(buf[:12])
                del buf[:12]
            else:
                break
            if m.sysreset_hit:
                if pkt[0] == 0x20:
                    p20 = bytearray([0x20, pkt[1], 0x02, 24, 0x00, 0xE1, 0x21, 20, 0x01, 0x02, 0x03])
                    p20.append(sum(p20) & 0xFF)
                    os.write(master, bytes(p20))
                continue
            rep = m.send_and_recv(pkt, max_iters=60)
            # poe_tool_host ignores streaming E0 80 replies; skip writing them to avoid filling Linux's 4 KiB PTY buffer
            if not m.sysreset_hit and rep and pkt[:2] != b"\xe0\x80":
                os.write(master, rep)
    # Drain any final post-commit 0x20 poll
    if proc.poll() is None and m.sysreset_hit:
        end = time.monotonic() + 3.0
        while proc.poll() is None and time.monotonic() < end:
            rlist, _, _ = select.select([master], [], [], 0.02)
            if rlist:
                pkt = os.read(master, 64)
                if pkt and pkt[0] == 0x20:
                    p20 = bytearray([0x20, pkt[1], 0x02, 24, 0x00, 0xE1, 0x21, 20, 0x01, 0x02, 0x03])
                    p20.append(sum(p20) & 0xFF)
                    os.write(master, bytes(p20))
    out, _ = proc.communicate(timeout=5)
    os.close(master)
    os.close(slave)
    assert proc.returncode == 0, f"poe_tool_host failed rc={proc.returncode}:\n{out}"
    got_sha = hashlib.sha256(bytes(m.aprom[:40960])).hexdigest()
    exp_sha = hashlib.sha256(track_b).hexdigest()
    assert got_sha == exp_sha, f"APROM SHA mismatch: {got_sha} != {exp_sha}"
    assert struct.unpack_from("<I", m.dataflash, 0xC00)[0] == 0xFFFFFFFF
    assert m.sysreset_hit and (m.fmc_ispcon & 2) == 0 and m.scb_aircr == 0x05FA0004
    print(f"  S7 PTY 683-chunk flash (Track B)     : PASS (SHA={got_sha[:16]}..., BS=0, AIRCR=0x05fa0004)")


def main() -> int:
    oem = OEM_LDROM.read_bytes()
    clean = CLEAN_LDROM.read_bytes()
    track_b = TRACK_B_RAW.read_bytes()

    print("=================================================================")
    print("CLEAN-ROOM C23 LDROM DIFFERENTIAL VERIFICATION (8 SCENARIOS)")
    print("  Real LDROM v17.1  vs  Clean-Room C23 LDROM (m0516lde1_ldrom)")
    print("=================================================================")

    tb_crc = struct.unpack_from(">H", track_b, 0x9FFE)[0]
    # S1: Valid Track B boot
    for label, img in (("OEM v17.1", oem), ("Clean C23", clean)):
        m = LDROMM0516(img, track_b)
        m.boot()
        assert m.sysreset_hit and (m.fmc_ispcon & 2) == 0 and m.scb_aircr == 0x05FA0004
        assert m.aprom_erases == 0
        if label == "Clean C23":
            assert m.sys_porcr == 0x5AA5, f"PORCR not set: 0x{m.sys_porcr:04x}"
            assert (m.clk_clksel0 & 0x3F) == (2 << 3), f"STCLK_S not HXT/2: 0x{m.clk_clksel0:08x}"
            assert m.p25_dout == 1 and ((m.p2_pmd >> 10) & 3) == 1, "P2.5 PSE_RESET# not held high!"
    print(f"  S1 Valid Track B (CRC=0x{tb_crc:04x}) boot   : PASS (both BS=0, AIRCR=0x05fa0004, PORCR=0x5aa5, STCLK=HXT/2)")

    # S2: CONFIG0 CBS=11 -> CBS=01 (Clean C23 preserves CONFIG1)
    for label, img in (("OEM v17.1", oem), ("Clean C23", clean)):
        m = LDROMM0516(img, track_b, config0=0xF82FFFFF, config1=0x12345678)
        m.boot()
        assert (m.config0 & 0x80) == 0, f"{label}: CBS bit 7 not cleared!"
        if label == "Clean C23":
            assert m.config1 == 0x12345678, f"CONFIG1 clobbered: 0x{m.config1:08x}"
        assert m.sysreset_hit and m.aprom_erases == 0
    print("  S2 CONFIG0 CBS=11 -> CBS=01 + CFG1   : PASS (CONFIG1=0x12345678 preserved)")

    # S3: 0x1FC00 == 0xDEADBEEF -> 80-page erase + stay in IAP
    for label, img in (("OEM v17.1", oem), ("Clean C23", clean)):
        m = LDROMM0516(img, track_b, iap_flag=0xDEADBEEF)
        m.boot()
        assert not m.sysreset_hit and m.aprom_erases == 80 and m.flag_erases >= 1
    print("  S3 0x1FC00=0xDEADBEEF -> 80pg erase  : PASS (both erased 80 pages & stayed in IAP)")

    # S4: Corrupt APROM CRC -> 80-page erase + stay in IAP
    bad = bytearray(track_b)
    bad[100] ^= 0x55
    for label, img in (("OEM v17.1", oem), ("Clean C23", clean)):
        m = LDROMM0516(img, bytes(bad))
        m.boot()
        assert not m.sysreset_hit and m.aprom_erases == 80
    print("  S4 Corrupt APROM CRC -> 80pg erase   : PASS (both erased 80 pages & stayed in IAP)")

    # S5: 0x20 -> exact 0xAF reply; bad checksum -> 0xFE
    r_oem = r_clean = b""
    for label, img in (("OEM v17.1", oem), ("Clean C23", clean)):
        m = LDROMM0516(img, track_b, iap_flag=0xDEADBEEF)
        m.boot()
        rep = m.send_and_recv(mkframe12(0x20))
        assert rep == EXP_AF, f"{label} 0x20 mismatch: {rep.hex(' ')}"
        bad_f = bytearray(mkframe12(0x20))
        bad_f[11] ^= 0x55
        rep_bad = m.send_and_recv(bytes(bad_f))
        assert rep_bad[0] == 0xFE and (sum(rep_bad[:11]) & 0xFF) == rep_bad[11], f"{label} 0xFE bad: {rep_bad.hex(' ')}"
        if label == "OEM v17.1":
            r_oem = rep
        else:
            r_clean = rep
    assert r_oem == r_clean
    print(f"  S5 0x20/0xFE byte-exact parity       : PASS ({r_clean.hex(' ')})")

    # S6: 0x09 safe exit (without erasing)
    for label, img in (("OEM v17.1", oem), ("Clean C23", clean)):
        m = LDROMM0516(img, track_b, iap_flag=0xDEADBEEF)
        m.boot()
        erases_before = m.aprom_erases
        rep = m.send_and_recv(mkframe12(0x09))
        if label == "Clean C23":
            assert rep == EXP_09, f"{label} 0x09 mismatch: {rep.hex(' ')}"
        else:
            # OEM v17.1 triggers SYSRESETREQ without draining TE_FLAG first
            assert rep[:1] == b"\x09", f"{label} 0x09 mismatch: {rep.hex(' ')}"
        assert m.sysreset_hit and m.aprom_erases == erases_before
        assert (m.fmc_ispcon & 2) == 2, f"{label} 0x09 cleared BS=0 into erased APROM!"
    print(f"  S6 0x09 safe exit (BS=1 on erased)   : PASS ({EXP_09.hex(' ')})")

    # S7: Full end-to-end 683-chunk poe_tool_host PTY flash into Clean-Room LDROM
    run_pty_flash_test(clean, track_b)

    # S8: Dead 12 MHz HXT crystal -> HIRC fallback UART1 Mode 2 + BOD/WDT IRQ safety
    m8 = LDROMM0516(clean, track_b, iap_flag=0xDEADBEEF, hxt_ok=False)
    m8.boot()
    exp_baud = (3 << 28) | ((22_118_400 // 19200) - 2)
    assert m8.uart1_baud == exp_baud, f"Bad HIRC BAUD: 0x{m8.uart1_baud:08x} != 0x{exp_baud:08x}"
    m8.sys_bodcr |= 0x10
    m8.run_irq(m8.bod_vec, count=5_000)
    assert (m8.sys_bodcr & 0x10) == 0 and not m8.reg_unlocked, "BOD_IRQHandler failed to clear BOD_INTF!"
    m8.wdt_wtcr |= 0x08
    m8.run_irq(m8.wdt_vec, count=5_000)
    assert (m8.wdt_wtcr & 0x08) == 0 and not m8.reg_unlocked, "WDT_IRQHandler failed to clear WTIF!"
    assert m8.send_and_recv(mkframe12(0x20)) == EXP_AF
    # Verify oversized >64B E0 80 burst and 3B malformed E0 40 are rejected with 0xFE
    rep_ovf = m8.send_and_recv(b"\xE0\x80\x00\x00" + b"\xAA" * 64)
    assert rep_ovf[0] == 0xFE and m8.aprom[0:4] == b"\xFF\xFF\xFF\xFF", f"Oversized E0 80 not rejected: {rep_ovf.hex(' ')}"
    assert m8.send_and_recv(b"\xE0\x40\x00")[0] == 0xFE, "Malformed 3B E0 40 not rejected!"
    assert m8.send_and_recv(mkframe12(0x09)) == EXP_09 and m8.sysreset_hit and (m8.fmc_ispcon & 2) == 2
    print(f"  S8 Dead HXT -> HIRC + >64B reject    : PASS (BAUD=0x{m8.uart1_baud:08x}, 0x20/0xFE/0x09 OK)")

    print("\n=================================================================")
    print("ALL 8/8 CLEAN-ROOM LDROM DIFFERENTIAL SCENARIOS PASSED")
    print("=================================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
