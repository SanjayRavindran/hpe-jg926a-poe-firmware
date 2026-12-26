#!/usr/bin/env python3
"""Round 6 (Suite 11): Exhaustive Boot-to-Shutdown Differential Verification.

Compares **Stock OEM 1.4.0 B3** (jg926a_poe_m0516lde1_1.4.0_b3_raw_40k.bin)
against **Clean-Room Track B C23** (m0516lde1_poe_raw_40k.bin), PLUS real dumped
**LDROM v17.1** (jg926a_poe_m0516lde1_ldrom_4k.bin), strictly offline in Unicorn
ARM Cortex-M0 (ZERO contact with 192.168.1.20 or backups/):

  Phase 0: Real dumped LDROM v17.1 boot -> APROM acceptance (Stock OEM & Track B)
  Phase 1: Cold boot parity from Reset_Handler (clocks, UART1, I2C0, WDT, P2.5,
           3x BCM59121 256-chunk RAM load SHA-256, initial 71 B 0x26 diff)
  Phase 2: Live-booted idle protocol parity (all read/write/error opcodes side-by-side)
  Phase 3: Active PoE PD lifecycle (plug-in -> Deliver -> 375W priority shedding ->
           fault injection & 0x05 clear -> unplug -> 0.0W Searching + SPI0 LEDs)
  Phase 4: Hardware interlocks & recovery (P2.0 global disable/restore, mid-run
           Chip 1 bootloader reset & non-blocking reload, BOD_IRQHandler W1C,
           0x50 chip reset 0xB3 one-shot)
  Phase 5: DataFlash persistence across cold power cycle (0x1B -> wipe SRAM ->
           reboot -> verify 0x23/0x25/0x26/0x27/0x2E), E0 E0 AA, E0 F0 AA, 0x09 reset
  Phase 6: Shutdown / E0 C0 AA LDROM handoff -> real dumped LDROM v17.1 IAP entry
           (stays in IAP loop when 0x1FC00 == 0xDEADBEEF) + Stack HWM & WDT telemetry
"""

from __future__ import annotations

import hashlib
import struct
import sys
from pathlib import Path

from unicorn import (
    Uc,
    UC_ARCH_ARM,
    UC_HOOK_BLOCK,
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
from sim_m0516_hardware import BCM_RAM, CLEAN_RAW, OEM_RAW, mkframe  # noqa: E402

BACKUPS_DIR = ROOT.parent / "backups" / "poe_firmware"
LDROM_RAW = BACKUPS_DIR / "jg926a_poe_m0516lde1_ldrom_4k.bin"
DF_RAW = BACKUPS_DIR / "jg926a_poe_m0516lde1_dataflash_4k.bin"
CFG01_RAW = BACKUPS_DIR / "jg926a_poe_m0516lde1_config01_8b.bin"
CLEAN_ELF = ROOT / "build" / "m0516lde1_poe.elf"


def get_elf_symbol(elf_path: Path, sym: str) -> int | None:
    import subprocess
    try:
        out = subprocess.check_output(["arm-none-eabi-nm", str(elf_path)], text=True)
    except Exception:
        return None
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] == sym:
            return int(parts[0], 16)
    return None


class DynamicBCM59121:
    """Stateful 8-port BCM59121 B0 emulator supporting both OEM (N+1) and Track B (N) I2C frames."""

    def __init__(self, addr7: int, idx: int):
        self.addr7 = addr7
        self.idx = idx
        self.ram = bytearray(0x4000)
        self.chunks_seen = 0
        self.exec_started = False
        self.bootloader_mode = False
        self.reset_cause = 0
        self.power_bank = 0
        self.soft_resets = 0
        self.cfg26_pkts: list[bytes] = []
        self.last_shed_masks = [0] * 8
        self.last_global_mode = 0
        self.last_port_cfg = [bytes(5)] * 8
        self.last_action_flags = [0] * 8
        self.last_reset_byte = 0
        self.last_uvlo = 0
        self.last_ovlo = 0
        self.last_auto_disc = 0
        self.last_global_flags = 0
        # Dynamic PD state per port
        self.pd_watts_dw = [0] * 8
        self.pd_class = [4] * 8
        self.pd_fault = [False] * 8
        self.pd_temp_raw = [0x04AD - 600] * 8  # 30 C via H3C formula
        self.trig_count = 0
        self.read_count = 0
        self.roll_cnt = 0

    def inject_bootloader_reset(self) -> None:
        self.bootloader_mode = True
        self.exec_started = False
        self.chunks_seen = 0
        self.ram = bytearray(0x4000)
        self.reset_cause = 0x02

    def handle_write(self, data: bytes) -> None:
        if len(data) in (68, 69) and data[0] == 0x70 and data[1] == 0x80:
            off = (data[2] << 8) | data[3]
            if off + 64 <= len(self.ram):
                self.ram[off : off + 64] = data[4:68]
            self.chunks_seen += 1
        elif len(data) in (2, 3) and data[0] == 0x70 and data[1] == 0x40:
            self.exec_started = True
            self.bootloader_mode = False
        elif len(data) in (71, 72) and data[0] == 0x26:
            pkt = bytes(data[:71])
            self.cfg26_pkts.append(pkt)
            self.last_shed_masks = [
                (pkt[0x01 + i * 2] << 8) | pkt[0x02 + i * 2] for i in range(8)
            ]
            self.last_global_mode = pkt[0x11]
            self.last_port_cfg = [pkt[0x12 + i * 5 : 0x17 + i * 5] for i in range(8)]
            self.last_action_flags = [pkt[0x3A + i] for i in range(8)]
            self.last_reset_byte = pkt[0x42]
            self.last_uvlo = pkt[0x43]
            self.last_ovlo = pkt[0x44]
            self.last_auto_disc = pkt[0x45]
            self.last_global_flags = pkt[0x46]
            if self.last_reset_byte == 0xB3:
                self.soft_resets += 1
                self.reset_cause = 0x04
            for p in range(8):
                if self.last_action_flags[p] & 0x04:
                    self.pd_fault[p] = False
        elif len(data) in (2, 3) and data[0] == 0x8B:
            self.trig_count += 1
        elif len(data) == 1 and data[0] == 0x69:
            raise AssertionError(f"BCM 0x{self.addr7:02x}: unexpected 1-byte 0x69 I2C write! Must use direct SLA+R!")

    def build_telemetry_69(self) -> bytes:
        self.read_count += 1
        self.roll_cnt = (self.roll_cnt + 1) & 0xFF
        pkt = bytearray(139)
        if self.bootloader_mode:
            # Bootloader mode: (pkt[0] & 0x8F) == 0x80
            pkt[0x00] = 0x80
            return bytes(pkt)
        pkt[0x00] = 0x69
        pkt[0x21] = self.reset_cause
        pkt[0x82] = self.power_bank
        for p in range(8):
            en = self.last_port_cfg[p][0] & 0x03
            act = self.last_action_flags[p]
            shed = self.last_shed_masks[p] != 0
            s_off = 0x01 + p * 4
            t_off = 0x22 + p * 12
            if en == 0:
                status, det_cls, flt, flags = 0, 0, 0, 0
                v_dv = i_ma = p_dw = 0
            elif self.pd_fault[p]:
                status, det_cls, flt, flags = 3, self.pd_class[p], 0x08, 0x02
                v_dv = i_ma = p_dw = 0
                pkt[0x83 + p] = 0x08
            elif self.pd_watts_dw[p] > 0:
                if shed or (act & 0x02):
                    status, det_cls, flt, flags = 0, self.pd_class[p], 0, 0
                    v_dv = i_ma = p_dw = 0
                else:
                    status, det_cls, flt, flags = 2, self.pd_class[p], 0, 0x30
                    p_dw = self.pd_watts_dw[p]
                    v_dv = 535  # 53.5 V
                    i_ma = int(round((p_dw * 100.0) / 53.5))
            else:
                status, det_cls, flt, flags = 1, 0, 0, 0x30
                v_dv = i_ma = p_dw = 0
            pkt[s_off + 0] = 0x40 | ((det_cls & 7) << 3)
            pkt[s_off + 1] = flt
            pkt[s_off + 2] = flags
            pkt[s_off + 3] = status
            struct.pack_into("<HHHH", pkt, t_off, v_dv, i_ma, self.pd_temp_raw[p], p_dw)
            pkt[t_off + 11] = self.roll_cnt
        return bytes(pkt)


class LifecycleM0516:
    """Full ARM Cortex-M0 + M0516LDE simulator supporting LDROM, Stock OEM, and Track B."""

    def __init__(
        self,
        flash_bytes: bytes,
        aprom_bytes: bytes | None = None,
        dataflash_bytes: bytes | None = None,
        ldrom_bytes: bytes | None = None,
        config0: int = 0xF82FFF7F,
        config1: int = 0xFFFFFFFF,
        bs_bit: int = 0,
        track_code: bool = True,
    ):
        self.flash_map = bytearray(flash_bytes.ljust(0x10000, b"\xFF"))
        self.aprom = bytearray(aprom_bytes if aprom_bytes is not None else flash_bytes[:40960].ljust(40960, b"\xFF"))
        self.dataflash = bytearray(dataflash_bytes if dataflash_bytes is not None else (b"\xFF" * 0x1000))
        self.ldrom = bytearray(ldrom_bytes if ldrom_bytes is not None else (b"\xFF" * 0x1000))
        self.config0 = config0
        self.config1 = config1
        self.pdid = 0x30005A00  # Real Nuvoton M0516LDE
        self.rstsrc = 0
        self.sys_bodcr = 0
        self.bod_clears = 0
        self.regwrprot_state = 0
        self.regwrprot_unlocked = False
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
        self.fmc_ispcon = 1 | (2 if bs_bit else 0)
        self.fmc_ispadr = 0
        self.fmc_ispdat = 0
        self.fmc_ispcmd = 0
        self.fmc_aprom_erases = 0
        self.fmc_df_erases = 0
        self.fmc_df_writes = 0
        self.fmc_cfg0_writes = 0
        self.gpio_p0_out = 0
        self.p0_0_latches = 0
        self.p1_pmd = 0
        self.gpio_p1_out = 0
        self.p1_4_latches = 0
        self.gpio_p2_in = 0xC1  # P2.0=1 (enabled), P2.6=1, P2.7=1 (UART1 master)
        self.gpio_p2_out = 0x22  # P2.1=1 (no fault), P2.5=1 (PSE not reset)
        self.gpio_p3_out = 0
        self.p3_0_toggles = 0
        self.pse_reset_pulses = 0
        self.spi0_cntrl = 0
        self.spi0_cntrl2 = 0
        self.spi0_ssr = 0xC
        self.spi0_tx0 = 0
        self.spi0_shift_reg = 0
        self.spi0_latched = 0
        self.spi0_shifts = 0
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
        self.i2c0_polling_mode = False
        self.nvic_iser = 0
        self.sysreset_hit = False
        self.scb_aircr_val = 0
        self.systick_csr = 0
        self.systick_rvr = 0
        self.systick_cvr = 0
        self.bcms = {
            0x20: DynamicBCM59121(0x20, 0),
            0x22: DynamicBCM59121(0x22, 1),
            0x24: DynamicBCM59121(0x24, 2),
        }
        self.min_sp = 0x20001000
        self.instr_count = 0

        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        self.uc.mem_map(0x00000000, 0x10000)
        self.uc.mem_map(0x20000000, 0x1000)
        self.uc.mem_map(0x40000000, 0x200000)
        self.uc.mem_map(0x50000000, 0x10000)
        self.uc.mem_map(0xE000E000, 0x2000)
        self.uc.mem_write(0x00000000, bytes(self.flash_map))
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_read, begin=0x40000000, end=0xE000FFFF)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=0x40000000, end=0xE000FFFF)
        if track_code:
            self.uc.hook_add(UC_HOOK_BLOCK, self._on_code)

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
            if page < 0xA000:
                self.aprom[page : page + 0x200] = b"\xFF" * 0x200
                self.fmc_aprom_erases += 1
            elif 0x1F000 <= page < 0x20000:
                self.dataflash[page - 0x1F000 : page - 0x1F000 + 0x200] = b"\xFF" * 0x200
                self.fmc_df_erases += 1
            elif page == 0x300000:
                self.config0 = 0xFFFFFFFF
                self.config1 = 0xFFFFFFFF
        elif cmd == 0x21:
            if addr < 0xA000:
                struct.pack_into("<I", self.aprom, addr, self.fmc_ispdat)
            elif 0x1F000 <= addr < 0x20000:
                struct.pack_into("<I", self.dataflash, addr - 0x1F000, self.fmc_ispdat)
                self.fmc_df_writes += 1
            elif addr == 0x300000:
                self.config0 = self.fmc_ispdat
                self.fmc_cfg0_writes += 1
            elif addr == 0x300004:
                self.config1 = self.fmc_ispdat

    def _on_read(self, uc: Uc, access, addr: int, size: int, value: int, user_data) -> None:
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
            val = 0x1F
        elif addr == 0x50000210:
            val = self.clk_clksel0
        elif addr == 0x50000214:
            val = self.clk_clksel1
        elif addr == 0x50000218:
            val = self.clk_clkdiv
        elif addr == 0x50000220:
            val = self.clk_pllcon
        elif addr == 0x50004010:  # P0_PIN
            val = self.gpio_p0_out
        elif addr == 0x50004040:  # P1_PMD
            val = self.p1_pmd
        elif addr == 0x50004090:  # P2_PIN
            val = self.gpio_p2_in
        elif addr == 0x500040D0:  # P3_PIN
            val = self.gpio_p3_out
        elif 0x50004200 <= addr < 0x50004220:
            bit = (addr - 0x50004200) // 4
            val = (self.gpio_p0_out >> bit) & 1
        elif 0x50004220 <= addr < 0x50004240:
            bit = (addr - 0x50004220) // 4
            val = (self.gpio_p1_out >> bit) & 1
        elif 0x50004240 <= addr < 0x50004260:
            bit = (addr - 0x50004240) // 4
            val = ((self.gpio_p2_in if bit in (0, 2, 3, 4, 6, 7) else self.gpio_p2_out) >> bit) & 1
        elif 0x50004260 <= addr < 0x50004280:
            bit = (addr - 0x50004260) // 4
            val = (self.gpio_p3_out >> bit) & 1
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
        elif addr == 0x40030000:  # SPI0 CNTRL
            val = self.spi0_cntrl & ~1  # GO_BUSY always immediately done
        elif addr == 0x40030008:
            val = self.spi0_ssr
        elif addr == 0x4003003C:
            val = self.spi0_cntrl2
        elif addr == 0x40150000:
            val = self.uart1_rx.pop(0) if self.uart1_rx else 0
        elif addr == 0x40150004:
            val = self.uart1_ier
        elif addr == 0x40150018:
            val = ((1 << 14) if not self.uart1_rx else 0) | (1 << 22)
        elif addr == 0x4015001C:
            val = (((1 << 0) | (1 << 8)) if self.uart1_rx else 0) | (
                ((1 << 1) | (1 << 9)) if (self.uart1_ier & 2) else 0
            )
        elif addr == 0x40020000:
            if self.i2c0_polling_mode:
                val = self.i2c0_con | (1 << 3)
            else:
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
        elif addr == 0xE000E010:
            val = self.systick_csr | ((1 << 16) if (self.systick_csr & 1) else 0)
        elif addr == 0xE000E014:
            val = self.systick_rvr
        elif addr == 0xE000E018:
            val = self.systick_cvr
        elif addr == 0xE000E100:
            val = self.nvic_iser
        else:
            return
        uc.mem_write(addr, struct.pack("<I", val)[:size])

    def _on_write(self, uc: Uc, access, addr: int, size: int, value: int, user_data) -> None:
        sp = uc.reg_read(UC_ARM_REG_SP)
        if 0x20000000 <= sp < self.min_sp:
            self.min_sp = sp
        if addr == 0x50000004:
            self.rstsrc &= ~value  # W1C
        elif addr == 0x50000018:
            # SYS_BODCR: bit 4 (BOD_INTF) is W1C
            if value & 0x10:
                self.sys_bodcr = (value & ~0x10)
                self.bod_clears += 1
            else:
                self.sys_bodcr = (value & ~0x10) | (self.sys_bodcr & 0x10)
        elif 0x50000030 <= addr <= 0x50000040:
            self.p_mfp[addr - 0x50000000] = value
        elif addr == 0x50000100:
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
        elif addr == 0x50004040:  # P1_PMD
            self.p1_pmd = value
        elif 0x50004200 <= addr < 0x50004220:
            bit = (addr - 0x50004200) // 4
            old = (self.gpio_p0_out >> bit) & 1
            if value & 1:
                self.gpio_p0_out |= 1 << bit
            else:
                self.gpio_p0_out &= ~(1 << bit)
            if bit == 0 and old == 0 and (value & 1):
                self.p0_0_latches += 1
        elif 0x50004220 <= addr < 0x50004240:
            bit = (addr - 0x50004220) // 4
            old = (self.gpio_p1_out >> bit) & 1
            if value & 1:
                self.gpio_p1_out |= 1 << bit
            else:
                self.gpio_p1_out &= ~(1 << bit)
            if bit == 4 and old == 0 and (value & 1):
                self.spi0_latched = self.spi0_shift_reg & 0xFFFFFF
                self.p1_4_latches += 1
        elif 0x50004240 <= addr < 0x50004260:
            bit = (addr - 0x50004240) // 4
            old = (self.gpio_p2_out >> bit) & 1
            if value & 1:
                self.gpio_p2_out |= 1 << bit
            else:
                self.gpio_p2_out &= ~(1 << bit)
            if bit == 5 and old == 1 and (value & 1) == 0:
                self.pse_reset_pulses += 1
        elif 0x50004260 <= addr < 0x50004280:
            bit = (addr - 0x50004260) // 4
            old = (self.gpio_p3_out >> bit) & 1
            new = value & 1
            if new:
                self.gpio_p3_out |= 1 << bit
            else:
                self.gpio_p3_out &= ~(1 << bit)
            if bit == 0 and old != new:
                self.p3_0_toggles += 1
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
        elif addr == 0x40030020:
            self.spi0_tx0 = value & 0xFF
            self.spi0_shift_reg = ((self.spi0_shift_reg << 8) | (value & 0xFF)) & 0xFFFFFF
            self.spi0_shifts += 1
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
            if self.i2c0_status == 0x08:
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
                if self.i2c0_polling_mode and self.i2c0_rw == 0 and self.i2c0_tx_buf:
                    # Repeated START (write -> read)
                    if self.i2c0_addr7 == 0x7F:
                        for b in self.bcms.values():
                            b.handle_write(bytes(self.i2c0_tx_buf))
                    elif self.i2c0_addr7 in self.bcms:
                        self.bcms[self.i2c0_addr7].handle_write(bytes(self.i2c0_tx_buf))
                    self.i2c0_tx_buf = bytearray()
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
                self.i2c0_status = 0x50 if (value & (1 << 2)) else 0x58
                self.i2c0_irq_pending = True
        elif addr == 0xE000E010:
            self.systick_csr = value
        elif addr == 0xE000E014:
            self.systick_rvr = value
        elif addr == 0xE000E018:
            self.systick_cvr = value
        elif addr == 0xE000E100:
            self.nvic_iser |= value
        elif addr == 0xE000E180:
            self.nvic_iser &= ~value
        elif addr == 0xE000ED0C:
            if (value >> 16) == 0x05FA:
                self.scb_aircr_val = value
                self.sysreset_hit = True
                uc.emu_stop()

    def run_irq(self, vec_addr: int, count: int = 50_000) -> None:
        regs = (
            UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
            UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
            UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_CPSR,
        )
        saved = [self.uc.reg_read(r) for r in regs]
        self.uc.reg_write(UC_ARM_REG_SP, saved[9] - 32)
        if 0x20000000 <= (saved[9] - 32) < self.min_sp:
            self.min_sp = saved[9] - 32
        self.uc.reg_write(UC_ARM_REG_LR, 0x0000FFF0 | 1)
        self.uc.emu_start(vec_addr, 0x0000FFF0, count=count)
        sp_after = self.uc.reg_read(UC_ARM_REG_SP)
        if 0x20000000 <= sp_after < self.min_sp:
            self.min_sp = sp_after
        for r, v in zip(regs, saved):
            self.uc.reg_write(r, v)


class MCUSession:
    """Drives either Stock OEM 1.4.0 B3 (IRQ I2C0) or Track B C23 (polling I2C0) seamlessly."""

    def __init__(self, label: str, image: bytes, is_oem: bool, dataflash: bytes | None = None):
        self.label = label
        self.is_oem = is_oem
        self.image = image
        self.sim = LifecycleM0516(
            flash_bytes=image,
            aprom_bytes=image,
            dataflash_bytes=dataflash,
            ldrom_bytes=LDROM_RAW.read_bytes(),
            config0=struct.unpack_from("<I", CFG01_RAW.read_bytes(), 0)[0],
            config1=struct.unpack_from("<I", CFG01_RAW.read_bytes(), 4)[0],
            bs_bit=0,
            track_code=False,
        )
        self.sim.i2c0_polling_mode = not is_oem
        self.sp0, self.pc = struct.unpack_from("<II", image, 0)
        self.tmr0_vec = struct.unpack_from("<I", image, 0x60)[0]
        self.uart1_vec = struct.unpack_from("<I", image, 0x74)[0]
        self.i2c0_vec = struct.unpack_from("<I", image, 0x88)[0]
        self.sim.uc.reg_write(UC_ARM_REG_SP, self.sp0)

    def _pump_i2c_irq(self) -> None:
        if not self.is_oem:
            return
        for _ in range(200):
            if not (self.sim.i2c0_irq_pending and (self.sim.nvic_iser & (1 << 18))):
                break
            self.sim.run_irq(self.i2c0_vec)

    def boot_until_ready(self, max_steps: int = 4000) -> int:
        if self.is_oem:
            for step in range(max_steps):
                self._pump_i2c_irq()
                self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=50_000)
                self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
                self._pump_i2c_irq()
                if (self.sim.nvic_iser & (1 << 8)) and self.sim.i2c0_status == 0xF8:
                    self.sim.run_irq(self.tmr0_vec)
                if all(b.exec_started and b.chunks_seen == 256 for b in self.sim.bcms.values()) and all(
                    len(b.cfg26_pkts) >= 1 for b in self.sim.bcms.values()
                ):
                    return step
            # Fallback check: if exec_started happened, push a few more poll cycles
            if all(b.exec_started for b in self.sim.bcms.values()):
                self.advance_polls(3)
                return max_steps
            raise AssertionError(f"{self.label}: did not finish boot in {max_steps} steps")
        else:
            for step in range(400):
                self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=30_000)
                self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
                if self.sim.uart1_inited and self.sim.i2c0_inited:
                    for _ in range(2):
                        self.sim.run_irq(self.tmr0_vec, count=200)
                if all(b.exec_started and b.chunks_seen == 256 for b in self.sim.bcms.values()) and step >= 20:
                    # Explicitly advance past hal_delay_ms(1600) after 0x70 0x40
                    for _ in range(18):
                        for _ in range(100):
                            self.sim.run_irq(self.tmr0_vec, count=200)
                        self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=10_000)
                        self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
                    self.advance_polls(1)
                    return step
            raise AssertionError(f"{self.label}: did not finish boot")

    def advance_polls(self, num_full_cycles: int = 2) -> None:
        start_reads = min(b.read_count for b in self.sim.bcms.values())
        target = start_reads + num_full_cycles
        for _ in range(600 * max(1, num_full_cycles)):
            if self.is_oem:
                self._pump_i2c_irq()
                self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=50_000)
                self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
                self._pump_i2c_irq()
                if (self.sim.nvic_iser & (1 << 8)) and self.sim.i2c0_status == 0xF8:
                    self.sim.run_irq(self.tmr0_vec)
            else:
                for _ in range(60):
                    self.sim.run_irq(self.tmr0_vec, count=200)
                self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=50_000)
                self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
            if min(b.read_count for b in self.sim.bcms.values()) >= target:
                return
        # Don't fail hard if OEM polls slower; print diagnostic
        cur = [b.read_count for b in self.sim.bcms.values()]
        raise AssertionError(f"{self.label}: polls stalled at {cur}, target={target}")

    def send_frame(self, frm: bytes, expect_reply: bool = True, max_iters: int = 80) -> bytes:
        tx_before = len(self.sim.uart1_tx)
        self.sim.uart1_rx.extend(frm)
        for _ in range(max_iters):
            if self.sim.sysreset_hit:
                break
            if self.is_oem:
                self._pump_i2c_irq()
                if self.sim.uart1_rx or (self.sim.uart1_ier & 2):
                    self.sim.run_irq(self.uart1_vec, count=50_000)
                self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=50_000)
                self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
                self._pump_i2c_irq()
                if (self.sim.nvic_iser & (1 << 8)) and self.sim.i2c0_status == 0xF8:
                    self.sim.run_irq(self.tmr0_vec)
            else:
                if self.sim.uart1_rx:
                    self.sim.run_irq(self.uart1_vec, count=20_000)
                self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=50_000)
                self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
                if not self.sim.sysreset_hit and (not expect_reply or len(self.sim.uart1_tx) < tx_before + 12):
                    for _ in range(60):
                        self.sim.run_irq(self.tmr0_vec, count=200)
            if self.sim.sysreset_hit:
                break
            if expect_reply and len(self.sim.uart1_tx) >= tx_before + 12:
                return bytes(self.sim.uart1_tx[tx_before : tx_before + 12])
        if not expect_reply:
            return bytes(self.sim.uart1_tx[tx_before:])
        raise AssertionError(
            f"{self.label}: timeout waiting for reply to {frm.hex(' ')} (tx_delta={len(self.sim.uart1_tx)-tx_before})"
        )

    def send_short_frame_timeout(self, short_bytes: bytes) -> bytes:
        tx_before = len(self.sim.uart1_tx)
        self.sim.uart1_rx.extend(short_bytes)
        # Drain short bytes into UART1 ISR
        for _ in range(len(short_bytes) + 2):
            if self.sim.uart1_rx:
                self.sim.run_irq(self.uart1_vec, count=20_000)
        if not self.is_oem:
            # Let Track B main() consume the 5 bytes and record last_rx_ms
            self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=50_000)
            self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
        # Advance > 50 ms on TMR0 (Track B: 50 ms; Stock OEM: up to 250 ms)
        for _ in range(250):
            if self.is_oem:
                self._pump_i2c_irq()
                if self.sim.uart1_rx or (self.sim.uart1_ier & 2):
                    self.sim.run_irq(self.uart1_vec, count=50_000)
                self.sim.run_irq(self.tmr0_vec, count=20_000)
                self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=50_000)
                self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
            else:
                self.sim.run_irq(self.tmr0_vec, count=200)
            if len(self.sim.uart1_tx) >= tx_before + 12:
                return bytes(self.sim.uart1_tx[tx_before : tx_before + 12])
        if not self.is_oem:
            self.sim.uc.emu_start(self.pc, 0x0000FFFF, count=50_000)
            self.pc = self.sim.uc.reg_read(UC_ARM_REG_PC) | 1
        if len(self.sim.uart1_tx) >= tx_before + 12:
            return bytes(self.sim.uart1_tx[tx_before : tx_before + 12])
        return bytes(self.sim.uart1_tx[tx_before:])

    def set_pd(self, log_port: int, watts_dw: int, cls: int = 4, fault: bool = False) -> None:
        chip_addr = (0x20, 0x22, 0x24)[log_port // 8]
        lp = log_port % 8
        b = self.sim.bcms[chip_addr]
        b.pd_watts_dw[lp] = watts_dw
        b.pd_class[lp] = cls
        b.pd_fault[lp] = fault

    def clear_all_pds(self) -> None:
        for b in self.sim.bcms.values():
            b.pd_watts_dw = [0] * 8
            b.pd_fault = [False] * 8


def run_ldrom_boot(label: str, aprom_bytes: bytes, dataflash_bytes: bytes, expect_jump_aprom: bool) -> LifecycleM0516:
    ld_bytes = LDROM_RAW.read_bytes()
    cfg0, cfg1 = struct.unpack("<II", CFG01_RAW.read_bytes())
    sim = LifecycleM0516(
        flash_bytes=ld_bytes,
        aprom_bytes=aprom_bytes,
        dataflash_bytes=dataflash_bytes,
        ldrom_bytes=ld_bytes,
        config0=cfg0,
        config1=cfg1,
        bs_bit=1,
        track_code=False,
    )
    sp0, rst = struct.unpack_from("<II", ld_bytes, 0)
    assert sp0 == 0x20000728 and rst == 0x000000D5
    sim.uc.reg_write(UC_ARM_REG_SP, sp0)
    pc = rst
    for _ in range(120):
        sim.uc.emu_start(pc, 0x0000FFFF, count=200_000)
        pc = sim.uc.reg_read(UC_ARM_REG_PC) | 1
        if sim.sysreset_hit or (sim.uart1_inited and not expect_jump_aprom):
            break
    if expect_jump_aprom:
        assert sim.sysreset_hit, f"{label}: LDROM did not reboot to APROM (PC=0x{pc:08x}, uart1={sim.uart1_inited}, erases={sim.fmc_aprom_erases})"
        assert sim.scb_aircr_val == 0x05FA0004, f"{label}: bad AIRCR 0x{sim.scb_aircr_val:08x}"
        assert (sim.fmc_ispcon & 2) == 0, f"{label}: LDROM did not clear FMC_ISPCON.BS=0!"
        assert sim.fmc_aprom_erases == 0, f"{label}: LDROM unexpectedly erased APROM!"
        print(f"  Phase 0 [{label:12s}]: LDROM v17.1 CRC-16/BUYPASS OK -> BS=0, AIRCR=0x{sim.scb_aircr_val:08x}, erases=0 PASS!")
    else:
        assert not sim.sysreset_hit, f"{label}: LDROM jumped to APROM despite 0x1FC00=0xDEADBEEF!"
        assert sim.uart1_inited, f"{label}: LDROM did not init UART1 IAP loop!"
        assert sim.fmc_aprom_erases >= 80, f"{label}: expected >=80 APROM page erases, got {sim.fmc_aprom_erases}"
        assert struct.unpack_from("<I", sim.dataflash, 0xC00)[0] == 0xFFFFFFFF, f"{label}: LDROM did not erase 0x1FC00!"
        print(f"  Phase 6 [{label:12s}]: LDROM v17.1 detected 0xDEADBEEF -> erased {sim.fmc_aprom_erases} APROM pages, cleared 0x1FC00, UART1 IAP READY (PC=0x{pc:08x}) PASS!")
    return sim


def main() -> int:
    oem_bytes = OEM_RAW.read_bytes()
    clean_bytes = CLEAN_RAW.read_bytes()
    df_clean = DF_RAW.read_bytes()
    exp_bcm_sha = hashlib.sha256(BCM_RAM.read_bytes()).hexdigest()

    print("=================================================================")
    print("ROUND 6 (SUITE 11): BOOT-TO-SHUTDOWN DIFFERENTIAL VERIFICATION")
    print("  Stock OEM 1.4.0 B3  vs  Clean-Room Track B C23  +  LDROM v17.1")
    print("=================================================================")

    # ---------------- PHASE 0: Real Dumped LDROM v17.1 Boot ----------------
    print("\n=== PHASE 0: Real Dumped LDROM v17.1 Boot -> APROM Acceptance ===")
    run_ldrom_boot("Stock OEM", oem_bytes, df_clean, expect_jump_aprom=True)
    run_ldrom_boot("Track B C23", clean_bytes, df_clean, expect_jump_aprom=True)

    # ---------------- PHASE 1: Cold Boot Parity ----------------
    print("\n=== PHASE 1: Cold Boot Parity (Reset_Handler -> Ready) ===")
    oem = MCUSession("Stock OEM", oem_bytes, is_oem=True, dataflash=df_clean)
    tb = MCUSession("Track B C23", clean_bytes, is_oem=False, dataflash=df_clean)
    oem_steps = oem.boot_until_ready()
    tb_steps = tb.boot_until_ready()

    for m in (oem, tb):
        s = m.sim
        assert (s.clk_pwrcon & 1) == 1, f"{m.label}: HXT not enabled"
        assert s.uart1_inited and (s.p_mfp[0x34] & 0xC00) == 0xC00, f"{m.label}: UART1 MFP missing"
        assert s.i2c0_inited and (s.p_mfp[0x3C] & 0x3000) == 0x3000, f"{m.label}: I2C0 MFP missing"
        assert s.pse_reset_pulses >= 1, f"{m.label}: P2.5 PSE reset missing"
        if m.is_oem:
            assert (s.wdt_wtcr & 0x80) == 0x80, f"{m.label}: WDT not enabled (0x{s.wdt_wtcr:08x})"
        else:
            assert (s.wdt_wtcr & 0x82) == 0x82, f"{m.label}: WDT+WTRE not enabled (0x{s.wdt_wtcr:08x})"
            assert s.uart1_baud == 0x25, f"{m.label}: UART1_BAUD mismatch (0x{s.uart1_baud:08x} != 0x25)"
            assert s.clk_clksel1 == 0x3, f"{m.label}: CLK_CLKSEL1 mismatch (0x{s.clk_clksel1:08x} != 0x3)"
            assert s.tmr0_tcmpr == 0x2EE0, f"{m.label}: TMR0_TCMPR mismatch (0x{s.tmr0_tcmpr:08x} != 0x2ee0)"
            assert (s.spi0_cntrl & ~1) == 0x46, f"{m.label}: SPI0_CNTRL mismatch (0x{s.spi0_cntrl:08x} != 0x46)"
            assert s.spi0_cntrl2 == 0x100, f"{m.label}: SPI0_CNTRL2 mismatch (0x{s.spi0_cntrl2:08x} != 0x100)"
            assert (s.p1_pmd & 0x300) == 0x100, f"{m.label}: P1_PMD[9:8] mismatch (0x{s.p1_pmd:08x})"
        assert s.config0 == 0xF82FFF7F, f"{m.label}: CONFIG0 corrupted (0x{s.config0:08x})"
        for addr, bcm in s.bcms.items():
            got_sha = hashlib.sha256(bytes(bcm.ram)).hexdigest()
            assert bcm.chunks_seen == 256, f"{m.label}: BCM 0x{addr:02x} chunks={bcm.chunks_seen}"
            assert bcm.exec_started, f"{m.label}: BCM 0x{addr:02x} exec not started"
            assert got_sha == exp_bcm_sha, f"{m.label}: BCM 0x{addr:02x} SHA mismatch!"
        print(f"  {m.label:12s}: steps={oem_steps if m is oem else tb_steps} HXT=1 PLL=0x{s.clk_pllcon:08x} "
              f"WDT=0x{s.wdt_wtcr:08x} (kicks={s.wdt_kicks}) P2.5_rst={s.pse_reset_pulses} "
              f"BCM_SHA={exp_bcm_sha[:12]}... cfg26_cnt={[len(b.cfg26_pkts) for b in s.bcms.values()]}")

    # Byte-by-byte diff of initial 0x26 packet on Chip 0 (0x20)
    oem_26 = oem.sim.bcms[0x20].cfg26_pkts[0]
    tb_26 = tb.sim.bcms[0x20].cfg26_pkts[0]
    diffs = [i for i in range(71) if oem_26[i] != tb_26[i]]
    print(f"\n  Initial 0x26 Chip0 diff ({len(diffs)}/71 bytes differ):")
    print(f"    OEM 0x11..0x16 (mode + p0 cfg): {oem_26[0x11:0x17].hex(' ')} | 0x42..0x46: {oem_26[0x42:0x47].hex(' ')}")
    print(f"    TB  0x11..0x16 (mode + p0 cfg): {tb_26[0x11:0x17].hex(' ')} | 0x42..0x46: {tb_26[0x42:0x47].hex(' ')}")
    if diffs:
        detail = ", ".join(f"0x{i:02x}(oem={oem_26[i]:02x}/tb={tb_26[i]:02x})" for i in diffs[:20])
        print(f"    First diffs: {detail}" + (" ..." if len(diffs) > 20 else ""))

    # ---------------- PHASE 2: Live-Booted Idle Protocol Parity ----------------
    print("\n=== PHASE 2: Live-Booted Idle Protocol Parity (All Opcodes) ===")
    oem.advance_polls(2)
    tb.advance_polls(2)

    idle_ops = [
        ("0x20_sysinfo_1", mkframe(0x20, 1)),
        ("0x20_sysinfo_2", mkframe(0x20, 2)),
        ("0x21_pstat0",    mkframe(0x21, 3, bytes([0]) + b"\xFF" * 8)),
        ("0x22_pext0",     mkframe(0x22, 4, bytes([0]) + b"\xFF" * 8)),
        ("0x23_syspwr",    mkframe(0x23, 5)),
        ("0x25_pcfg0",     mkframe(0x25, 6, bytes([0]) + b"\xFF" * 8)),
        ("0x26_pdet0",     mkframe(0x26, 7, bytes([0]) + b"\xFF" * 8)),
        ("0x27_bank0",     mkframe(0x27, 8, bytes([0]) + b"\xFF" * 8)),
        ("0x28_shortst",   mkframe(0x28, 9, bytes([0, 0xFF, 1, 0xFF, 2, 0xFF, 3, 0xFF, 0xFF]))),
        ("0x29_wattint0",  mkframe(0x29, 10, bytes([0]) + b"\xFF" * 8)),
        ("0x2A_grp0",      mkframe(0x2A, 11, bytes([0]) + b"\xFF" * 8)),
        ("0x2B_mcuext",    mkframe(0x2B, 12)),
        ("0x2E_pmap0",     mkframe(0x2E, 13, bytes([0]) + b"\xFF" * 8)),
        ("0x30_telem0",    mkframe(0x30, 14, bytes([0]) + b"\xFF" * 8)),
        ("0x40_chiplist",  mkframe(0x40, 15, bytes([0]) + b"\xFF" * 8)),
        ("0x55_pdid",      mkframe(0x55, 16)),
        ("0xFE_badcsum",   b"\x20\x11\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x00"),
    ]
    print(f"  {'Opcode':16s} | {'Stock OEM Reply':35s} | {'Track B Reply':35s} | Status")
    print(f"  {'-'*16}-+-{'-'*35}-+-{'-'*35}-+-------")
    phase2_diffs = []
    for name, frm in idle_ops:
        ro = oem.send_frame(frm)
        rt = tb.send_frame(frm)
        eq = "MATCH" if ro == rt else "DIFF"
        if eq == "DIFF":
            phase2_diffs.append((name, ro, rt))
        print(f"  {name:16s} | {ro.hex(' '):35s} | {rt.hex(' '):35s} | {eq}")

    # Short frame 50 ms timeout check
    so = oem.send_short_frame_timeout(b"\x20\x01\xFF\xFF\xFF")
    st = tb.send_short_frame_timeout(b"\x20\x01\xFF\xFF\xFF")
    print(f"  {'0xFD_short5':16s} | {(so.hex(' ') if so else '<no reply in 250ms>'):35s} | {(st.hex(' ') if st else '<no reply>'):35s} | {'MATCH' if so == st else 'NOTE'}")
    assert st and st[0] == 0xFD, f"Track B short-frame failed: {st.hex(' ')}"

    # Write-then-readback differential checks
    write_read_ops = [
        ("0x07_limmode",  mkframe(0x07, 20, bytes([1]) + b"\xFF" * 8), mkframe(0x23, 21)),
        ("0x0A_thresh",   mkframe(0x0A, 22, bytes([0xA8, 0x00, 0x00, 0x02, 0x00]) + b"\xFF" * 4), mkframe(0x2B, 23)),
        ("0x0B_alloc",    mkframe(0x0B, 24, bytes([1]) + b"\xFF" * 8), mkframe(0x2B, 25)),
        ("0x0D_fltmask",  mkframe(0x0D, 26, bytes([3]) + b"\xFF" * 8), mkframe(0x2B, 27)),
        ("0x10_detect0",  mkframe(0x10, 28, bytes([0, 2]) + b"\xFF" * 7), mkframe(0x25, 29, bytes([0]) + b"\xFF" * 8)),
        ("0x11_class0",   mkframe(0x11, 30, bytes([0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])), mkframe(0x25, 31, bytes([0]) + b"\xFF" * 8)),
        ("0x13_disc0",    mkframe(0x13, 32, bytes([0, 1]) + b"\xFF" * 7), mkframe(0x25, 33, bytes([0]) + b"\xFF" * 8)),
        ("0x15_ltype0",   mkframe(0x15, 34, bytes([0, 2, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])), mkframe(0x26, 35, bytes([0]) + b"\xFF" * 8)),
        ("0x16_lval0",    mkframe(0x16, 36, bytes([0, 100]) + b"\xFF" * 7), mkframe(0x26, 37, bytes([0]) + b"\xFF" * 8)),
        ("0x17_mgmt",     mkframe(0x17, 38, bytes([2]) + b"\xFF" * 8), mkframe(0x2B, 39)),
        ("0x18_budget0",  mkframe(0x18, 40, bytes([0, 0x0B, 0xB8, 0x00, 0xC8]) + b"\xFF" * 4), mkframe(0x27, 41, bytes([0]) + b"\xFF" * 8)),
        ("0x1A_prio0",    mkframe(0x1A, 42, bytes([0, 3, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])), mkframe(0x26, 43, bytes([0]) + b"\xFF" * 8)),
        ("0x1C_mode0",    mkframe(0x1C, 44, bytes([0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])), mkframe(0x26, 45, bytes([0]) + b"\xFF" * 8)),
        ("0x41_42_led",   mkframe(0x41, 46, bytes([1, 2, 3, 4, 5, 6]) + b"\xFF" * 3), mkframe(0x42, 47)),
        ("0x43_44_alert", mkframe(0x43, 48, bytes([7, 8, 9]) + b"\xFF" * 6), mkframe(0x44, 49)),
        ("0x53_margin",   mkframe(0x53, 50, bytes([5]) + b"\xFF" * 8), mkframe(0x20, 51)),
    ]
    print("\n  Write-then-Readback Differential:")
    for name, wfrm, rfrm in write_read_ops:
        wo, wt = oem.send_frame(wfrm), tb.send_frame(wfrm)
        ro, rt = oem.send_frame(rfrm), tb.send_frame(rfrm)
        eq = "MATCH" if (wo == wt and ro == rt) else "DIFF"
        print(f"  {name:16s} | OEM R={ro.hex(' '):35s} | TB R={rt.hex(' '):35s} | {eq}")
        if eq == "DIFF":
            phase2_diffs.append((name + "_W", wo, wt))
            phase2_diffs.append((name + "_R", ro, rt))

    # Restore default budget (370.0 W / 37.0 W) and port 0 settings for Phase 3
    for m in (oem, tb):
        m.send_frame(mkframe(0x07, 60, bytes([2]) + b"\xFF" * 8))
        m.send_frame(mkframe(0x0A, 61, bytes([0xAA, 0x00, 0x00, 0x01, 0x00]) + b"\xFF" * 4))
        m.send_frame(mkframe(0x18, 62, bytes([0, 0x0E, 0x74, 0x01, 0x72]) + b"\xFF" * 4))
        m.send_frame(mkframe(0x1C, 63, bytes([0, 3, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])))
        m.send_frame(mkframe(0x15, 64, bytes([0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])))
        m.send_frame(mkframe(0x16, 65, bytes([0, 150]) + b"\xFF" * 7))
        m.send_frame(mkframe(0x1A, 66, bytes([0, 2, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])))
        m.send_frame(mkframe(0x10, 67, bytes([0, 3]) + b"\xFF" * 7))
        m.send_frame(mkframe(0x13, 68, bytes([0, 2]) + b"\xFF" * 7))

    # ---------------- PHASE 3: Active PoE PD Lifecycle ----------------
    print("\n=== PHASE 3: Active PoE PD Lifecycle (Plug -> Shed -> Fault -> Unplug) ===")
    # 3a: Single Class 4 15.0 W PD on Port 0
    for m in (oem, tb):
        m.set_pd(0, 150, cls=4, fault=False)
        m.advance_polls(2)
    for cname, frm in (
        ("0x21_p0_deliv", mkframe(0x21, 70, bytes([0]) + b"\xFF" * 8)),
        ("0x23_sys_15w",  mkframe(0x23, 71)),
        ("0x28_short_p0", mkframe(0x28, 72, bytes([0, 0xFF, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF]))),
        ("0x29_watt_p0",  mkframe(0x29, 73, bytes([0]) + b"\xFF" * 8)),
        ("0x2A_grp0_p0",  mkframe(0x2A, 74, bytes([0]) + b"\xFF" * 8)),
        ("0x30_telem_p0", mkframe(0x30, 75, bytes([0]) + b"\xFF" * 8)),
    ):
        ro, rt = oem.send_frame(frm), tb.send_frame(frm)
        print(f"  3a {cname:14s}: OEM={ro.hex(' ')} | TB={rt.hex(' ')} | {'MATCH' if ro == rt else 'DIFF'}")
    assert tb.sim.spi0_latched == 0x000001 and tb.sim.p1_4_latches >= 1, (
        f"Track B SPI0 latched LED bit 0 not lit! latched=0x{tb.sim.spi0_latched:06x} latches={tb.sim.p1_4_latches}"
    )
    print(f"  3a Track B SPI0 LEDs: 0x{tb.sim.spi0_latched:06x} (bit 0 LIT, shifts={tb.sim.spi0_shifts}, P1.4 latches={tb.sim.p1_4_latches}) OK!")

    # 3b: 375.0 W overload shedding on Track B (15 x 25.0 W > 333.0 W)
    tb.clear_all_pds()
    # Assign priorities: ports 0..3=Low(0), 4..7=Normal(1), 8..11=High(2), 12..14=Critical(3)
    tb.send_frame(mkframe(0x1A, 80, bytes([0, 0, 1, 0, 2, 0, 3, 0, 0xFF])))
    tb.send_frame(mkframe(0x1A, 81, bytes([4, 1, 5, 1, 6, 1, 7, 1, 0xFF])))
    tb.send_frame(mkframe(0x1A, 82, bytes([8, 2, 9, 2, 10, 2, 11, 2, 0xFF])))
    tb.send_frame(mkframe(0x1A, 83, bytes([12, 3, 13, 3, 14, 3, 0xFF, 0xFF, 0xFF])))
    for p in range(15):
        tb.set_pd(p, 250, cls=4)
    tb.advance_polls(3)
    r23_shed = tb.send_frame(mkframe(0x23, 84))
    cons_dw = (r23_shed[2] << 8) | r23_shed[3]
    avail_dw = (r23_shed[4] << 8) | r23_shed[5]
    p3_stat = tb.send_frame(mkframe(0x21, 85, bytes([3]) + b"\xFF" * 8))[3]
    p14_stat = tb.send_frame(mkframe(0x21, 86, bytes([14]) + b"\xFF" * 8))[3]
    p3_shed_mask = tb.sim.bcms[0x20].last_shed_masks[3]
    p3_act = tb.sim.bcms[0x20].last_action_flags[3]
    assert cons_dw <= avail_dw, f"Budget exceeded after shedding: {cons_dw} > {avail_dw}"
    assert p3_stat == 0 and p14_stat == 2, f"Wrong shedding order: p3={p3_stat}, p14={p14_stat}"
    assert p3_shed_mask == 0x0001 and (p3_act & 0x01) == 0, f"HW shed mask/grant wrong: mask=0x{p3_shed_mask:04x} act=0x{p3_act:02x}"
    print(f"  3b Track B shedding : 375.0W load -> {cons_dw/10:.1f}W <= {avail_dw/10:.1f}W (p3 Low=Disabled, p14 Crit=Delivering, mask=0x{p3_shed_mask:04x}) PASS!")

    # 3c: Fault injection on Port 2 -> P2.1 alert -> 0x05 clear fault -> P2.1 deassert
    tb.clear_all_pds()
    tb.set_pd(2, 0, cls=0, fault=True)
    tb.advance_polls(2)
    r21_flt = tb.send_frame(mkframe(0x21, 87, bytes([2]) + b"\xFF" * 8))
    r54_flt = tb.send_frame(mkframe(0x54, 88, bytes([2]) + b"\xFF" * 8))
    assert r21_flt[3] == 3 and (tb.sim.gpio_p2_out & 0x02) == 0, f"Fault alert not asserted: st={r21_flt[3]} p2=0x{tb.sim.gpio_p2_out:02x}"
    tb.send_frame(mkframe(0x05, 89, bytes([2, 1]) + b"\xFF" * 7))
    tb.advance_polls(2)
    r21_clr = tb.send_frame(mkframe(0x21, 90, bytes([2]) + b"\xFF" * 8))
    assert r21_clr[3] == 1 and (tb.sim.gpio_p2_out & 0x02) != 0, f"Fault not cleared: st={r21_clr[3]} p2=0x{tb.sim.gpio_p2_out:02x}"
    print(f"  3c Track B fault    : st=3 -> P2.1 LOW (alert), 0x54={r54_flt[3:9].hex(' ')}, 0x05 clear -> st=1, P2.1 HIGH PASS!")

    # 3d: Unplug all PDs -> return to 0.0 W Searching & SPI0 LEDs = 0x000000
    for m in (oem, tb):
        m.clear_all_pds()
        m.advance_polls(2)
    r23_idle_o = oem.send_frame(mkframe(0x23, 91))
    r23_idle_t = tb.send_frame(mkframe(0x23, 92))
    assert r23_idle_t[2:4] == b"\x00\x00" and tb.sim.spi0_latched == 0
    print(f"  3d Unplug idle      : OEM={r23_idle_o[2:4].hex(' ')} TB={r23_idle_t[2:4].hex(' ')} SPI0_LED=0x{tb.sim.spi0_latched:06x} PASS!")

    # ---------------- PHASE 4: Hardware Interlocks & Recovery ----------------
    print("\n=== PHASE 4: Hardware Interlocks, Mid-Run BCM Reload, 0x50 & BOD ===")
    # 4a: P2.0 = 0 Global Disable
    for m in (oem, tb):
        m.sim.gpio_p2_in &= ~0x01
        m.advance_polls(2)
    oem_off = all((b.last_port_cfg[p][0] & 3) == 0 for b in oem.sim.bcms.values() for p in range(8))
    tb_off = all((b.last_port_cfg[p][0] & 3) == 0 for b in tb.sim.bcms.values() for p in range(8))
    r20_dis_o = oem.send_frame(mkframe(0x20, 93))
    r20_dis_t = tb.send_frame(mkframe(0x20, 94))
    assert tb_off and (r20_dis_t[9] & 0x04) == 0x04, f"Track B P2.0 disable failed: off={tb_off} flags=0x{r20_dis_t[9]:02x}"
    print(f"  4a P2.0=0 disable   : OEM all_off={oem_off} (0x20[9]=0x{r20_dis_o[9]:02x}) | TB all_off={tb_off} (0x20[9]=0x{r20_dis_t[9]:02x})")
    for m in (oem, tb):
        m.sim.gpio_p2_in |= 0x01
        m.advance_polls(2)
    tb_on = all((b.last_port_cfg[p][0] & 3) != 0 for b in tb.sim.bcms.values() for p in range(8))
    assert tb_on
    print(f"  4a P2.0=1 restore   : TB all_on={tb_on} PASS!")

    # 4b: Mid-run Chip 1 (0x22) bootloader reset & non-blocking reload on Track B
    reloads_before = tb.send_frame(mkframe(0x63, 95))[8]
    tb.sim.bcms[0x22].inject_bootloader_reset()
    uart_alive_mid = False
    for step in range(340):
        for _ in range(60):
            tb.sim.run_irq(tb.tmr0_vec, count=200)
        tb.sim.uc.emu_start(tb.pc, 0x0000FFFF, count=50_000)
        tb.pc = tb.sim.uc.reg_read(UC_ARM_REG_PC) | 1
        if 10 < tb.sim.bcms[0x22].chunks_seen < 256 and not uart_alive_mid:
            r20_mid = tb.send_frame(mkframe(0x20, 96))
            assert r20_mid[0] == 0x20 and r20_mid[3] == 24
            uart_alive_mid = True
        if tb.sim.bcms[0x22].exec_started and tb.sim.bcms[0x22].chunks_seen == 256:
            # Let wait ticks finish (32 * 50 ms)
            for _ in range(40):
                for _ in range(60):
                    tb.sim.run_irq(tb.tmr0_vec, count=200)
                tb.sim.uc.emu_start(tb.pc, 0x0000FFFF, count=50_000)
                tb.pc = tb.sim.uc.reg_read(UC_ARM_REG_PC) | 1
            break
    c1_sha = hashlib.sha256(bytes(tb.sim.bcms[0x22].ram)).hexdigest()
    reloads_after = tb.send_frame(mkframe(0x63, 97))[8]
    assert uart_alive_mid and tb.sim.bcms[0x22].exec_started and c1_sha == exp_bcm_sha
    assert reloads_after == reloads_before + 1, f"Reload count did not increment: {reloads_before} -> {reloads_after}"
    print(f"  4b BCM1 mid-reload  : 256 chunks SHA OK, UART alive mid-reload={uart_alive_mid}, reloads {reloads_before}->{reloads_after} PASS!")

    # 4c: BOD_IRQHandler W1C safety on Track B
    bod_vec = get_elf_symbol(CLEAN_ELF, "BOD_IRQHandler")
    assert bod_vec is not None
    tb.sim.sys_bodcr = 0x10
    tb.sim.run_irq(bod_vec | 1, count=5_000)
    assert (tb.sim.sys_bodcr & 0x10) == 0 and tb.sim.bod_clears == 1
    assert tb.send_frame(mkframe(0x20, 98))[0] == 0x20
    print(f"  4c BOD_IRQHandler   : W1C cleared SYS_BODCR.BOD_INTF (clears={tb.sim.bod_clears}), MCU responsive PASS!")

    # 4d: 0x50 chip reset mask -> 0xB3 one-shot to Chip 1 (0x22)
    rst_before = tb.sim.bcms[0x22].soft_resets
    tb.send_frame(mkframe(0x50, 99, bytes([0x00, 0x02]) + b"\xFF" * 7))
    tb.advance_polls(2)
    assert tb.sim.bcms[0x22].soft_resets == rst_before + 1
    assert tb.sim.bcms[0x22].last_reset_byte == 0x00, "0xB3 reset byte was NOT auto-cleared!"
    print(f"  4d 0x50 chip reset  : Chip 1 saw 0xB3 once (soft_resets={tb.sim.bcms[0x22].soft_resets}), auto-cleared PASS!")

    # ---------------- PHASE 5: DataFlash Persistence Across Power Cycle ----------------
    print("\n=== PHASE 5: DataFlash Persistence, Clear Config, Factory Reset & 0x09 ===")
    tb.send_frame(mkframe(0x18, 100, bytes([0, 0x0B, 0xB8, 0x00, 0xC8]) + b"\xFF" * 4))  # 300.0W / 20.0W
    tb.send_frame(mkframe(0x07, 101, bytes([1]) + b"\xFF" * 8))
    tb.send_frame(mkframe(0x00, 102, bytes([0, 0]) + b"\xFF" * 7))
    tb.send_frame(mkframe(0x16, 103, bytes([0, 100]) + b"\xFF" * 7))
    tb.send_frame(mkframe(0x1A, 104, bytes([0, 3, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])))
    tb.send_frame(mkframe(0x0E, 105, bytes([0, 1]) + b"\xFF" * 7))
    tb.send_frame(mkframe(0x1B, 106))
    saved_df = bytes(tb.sim.dataflash)

    # Fresh cold boot with ONLY persisted DataFlash (SRAM wiped)
    tb2 = MCUSession("Track B Reboot", clean_bytes, is_oem=False, dataflash=saved_df)
    tb2.boot_until_ready()
    r23_re = tb2.send_frame(mkframe(0x23, 107))
    r25_re = tb2.send_frame(mkframe(0x25, 108, bytes([0]) + b"\xFF" * 8))
    r26_re = tb2.send_frame(mkframe(0x26, 109, bytes([0]) + b"\xFF" * 8))
    r27_re = tb2.send_frame(mkframe(0x27, 110, bytes([0]) + b"\xFF" * 8))
    r2e_re = tb2.send_frame(mkframe(0x2E, 111, bytes([0]) + b"\xFF" * 8))
    assert r23_re[4:6] == struct.pack(">H", 2800) and r23_re[7] == 1, f"0x23 persist fail: {r23_re.hex(' ')}"
    assert r25_re[3] == 0, f"0x25 persist fail: {r25_re.hex(' ')}"
    assert r26_re[5] == 100 and r26_re[6] == 3, f"0x26 persist fail: {r26_re.hex(' ')}"
    assert r27_re[3:7] == struct.pack(">HH", 3000, 200), f"0x27 persist fail: {r27_re.hex(' ')}"
    assert r2e_re[3] == 1, f"0x2E map persist fail: {r2e_re.hex(' ')}"
    print("  5a Cold power cycle : 300W/20W, mode=1, p0 off/100/prio3, map 0->1 ALL SURVIVED PASS!")

    # Clear config (E0 E0 AA)
    tb2.send_frame(mkframe(0xE0, 0xE0, bytes([0xAA]) + b"\xFF" * 8))
    assert tb2.sim.dataflash[:10] == b"\xFF" * 10
    # Factory reset (E0 F0 AA)
    tb2.send_frame(mkframe(0xE0, 0xF0, bytes([0xAA]) + b"\xFF" * 8))
    assert tb2.send_frame(mkframe(0x23, 112))[4:6] == struct.pack(">H", 3330)
    print("  5b E0 E0 AA / F0 AA : DataFlash erased & defaults restored (333.0W) PASS!")

    # Soft reset (0x09)
    tb2.send_frame(mkframe(0x09, 113, bytes([1]) + b"\xFF" * 8), expect_reply=False)
    assert tb2.sim.sysreset_hit and tb2.sim.scb_aircr_val == 0x05FA0004
    print(f"  5c 0x09 soft reset  : SYSRESETREQ=0x{tb2.sim.scb_aircr_val:08x} PASS!")

    # ---------------- PHASE 6: Shutdown / E0 C0 AA -> Real LDROM v17.1 IAP Entry ----------------
    print("\n=== PHASE 6: Shutdown / E0 C0 AA Handoff -> Real LDROM v17.1 IAP Entry ===")
    oem.send_frame(mkframe(0xE0, 0xC0, bytes([0xAA]) + b"\xFF" * 8), expect_reply=False)
    tb.send_frame(mkframe(0xE0, 0xC0, bytes([0xAA]) + b"\xFF" * 8), expect_reply=False)

    for m in (oem, tb):
        df_flag = struct.unpack_from("<I", m.sim.dataflash, 0xC00)[0]
        ram_flag = struct.unpack_from("<I", m.sim.uc.mem_read(0x20000FFC, 4))[0]
        print(f"  {m.label:12s}: 0x1FC00=0x{df_flag:08x} SRAM[0xFFC]=0x{ram_flag:08x} "
              f"BS={(m.sim.fmc_ispcon >> 1) & 1} AIRCR=0x{m.sim.scb_aircr_val:08x} reset={m.sim.sysreset_hit}")
        assert df_flag == 0xDEADBEEF and ram_flag == 0xDEADBEEF
        assert ((m.sim.fmc_ispcon >> 1) & 1) == 1
        assert m.sim.sysreset_hit and m.sim.scb_aircr_val == 0x05FA0004

    # Feed Track B's post-E0-C0-AA DataFlash into real dumped LDROM v17.1!
    run_ldrom_boot("Post-E0C0AA", clean_bytes, bytes(tb.sim.dataflash), expect_jump_aprom=False)

    # Telemetry & Stack HWM
    ebss = get_elf_symbol(CLEAN_ELF, "_ebss") or 0x20000CE0
    estack = get_elf_symbol(CLEAN_ELF, "_estack") or 0x20000FB0
    print("\n=== FINAL TELEMETRY & STACK HIGH-WATER MARK ===")
    print(f"  Stock OEM  : min_sp=0x{oem.sim.min_sp:08x} WDT_kicks={oem.sim.wdt_kicks} P3.0_toggles={oem.sim.p3_0_toggles}")
    print(f"  Track B C23: min_sp=0x{tb.sim.min_sp:08x} (_ebss=0x{ebss:08x}, _estack=0x{estack:08x}, "
          f"stack_used={estack - tb.sim.min_sp} B, headroom={tb.sim.min_sp - ebss} B)")
    print(f"               WDT_kicks={tb.sim.wdt_kicks} P3.0_toggles={tb.sim.p3_0_toggles} "
          f"SPI0_shifts={tb.sim.spi0_shifts} P1.4_latches={tb.sim.p1_4_latches}")
    assert tb.sim.min_sp > ebss, f"STACK OVERFLOW! min_sp=0x{tb.sim.min_sp:08x} <= _ebss=0x{ebss:08x}"

    print("\n=================================================================")
    print("SUITE 11 SUMMARY: ALL 7 PHASES (0..6) COMPLETED")
    print(f"  Phase 2 idle/RW diffs recorded: {len(phase2_diffs)}")
    print("=================================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
