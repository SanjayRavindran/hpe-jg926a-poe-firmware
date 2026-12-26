/* Track A: Minimal 2-Way Diagnostic Extension for Stock OEM M0516LDE1 1.4.0 B3
 *
 * Linked at fixed base 0x00008A80 inside verified unused 0xFF APROM (0x8A68..0x9EFF).
 * Hooked from OEM FUN_00001490 @ 0x14fe..0x1505 (8 bytes):
 *   OEM originally:  cmp r0, #2; bcs 0x1506; bl 0x2ec8
 *   Patched       :  bl oem_patch_entry; nop; nop
 *
 * Register state on entry (AAPCS preserved for r4..r7!):
 *   r0 = cmd & 0x0F
 *   r1 = cmd & 0xF0
 *   r4 = 0x2000015c (io: rx[12] @ +8, tx[12] @ +21)
 *   r5 = r6 = 0x200000a5 (state: csum @ +0, cmd @ +1, arg0 @ +2)
 *   r7 = 0
 *
 * Opcodes added (strictly outside realtek-poe's 0x00..0x5F & 0xE0):
 *   0x60: Read 8 B (BE32 addr rx[2..5]) -> tx[2]=0 OK / 0xFF invalid, tx[3..10]=8 bytes
 *         Permits APROM (0x0000..0x9FFF), DataFlash (0x1F000..0x1FFFF),
 *         LDROM (0x100000..0x100FFF), CONFIG0/1 (0x300000..0x300007), SRAM (0x20000000..0x20000FFF)
 *   0x61: Live APROM CRC-16/BUYPASS -> tx[3..4]=calc, tx[5..6]=stored, tx[7]=match, tx[8..9]='P','2', tx[10]=3
 *   0x62: Raw BCM59121 RAM slice (rx[2]=port/chip, rx[3]=sel: 0=status 0x4A0, 1=telem 0x680, 2=chip 0xCF0)
 *   0x63: Patch & board status (tx[3]=num_chips, tx[4]=num_ports, tx[5]=dirty, tx[6]=mode,
 *         tx[7]=bank, tx[8]=limit_mode, tx[9]=P2.0/P2.1 bits, tx[10]='A')
 *
 * All other high nibbles (0x30, 0xE0, ...) execute `if (lo < 2) OEM_0x2ec8();` unchanged.
 */
#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))

#define SYS_REGWRPROT REG32(0x50000100u)
#define WDT_WTCR      REG32(0x40004000u)
#define FMC_ISPCON    REG32(0x5000C000u)
#define FMC_ISPADR    REG32(0x5000C004u)
#define FMC_ISPDAT    REG32(0x5000C008u)
#define FMC_ISPCMD    REG32(0x5000C00Cu)
#define FMC_ISPTRG    REG32(0x5000C010u)
#define GPIO_P2_PIN   REG32(0x50004090u) /* P2_PIN = 0x50004000 + 2*0x40 + 0x10 */

#define OEM_IO_BASE 0x2000015Cu
#define OEM_RX_BUF  ((const uint8_t *)(OEM_IO_BASE + 8u))
#define OEM_TX_BUF  ((uint8_t *)(OEM_IO_BASE + 21u))
#define OEM_2EC8_FN ((void (*)(void))0x00002EC9u)

static void sys_unlock_and_kick_wdt(void)
{
    /* Unlock SYS_REGWRPROT if currently locked (required for FMC & WDT writes) */
    if ((SYS_REGWRPROT & 1u) == 0u) {
        SYS_REGWRPROT = 0x59u;
        SYS_REGWRPROT = 0x16u;
        SYS_REGWRPROT = 0x88u;
    }
    /* Kick WDT (WTR=1, bit 0) without clearing W1C flags WTIF (bit 3) / WTRF (bit 2) */
    WDT_WTCR = (WDT_WTCR & ~0x0Cu) | 1u;
}

static int fmc_read_word(uint32_t addr, uint32_t *out)
{
    uint32_t t;
    sys_unlock_and_kick_wdt();
    FMC_ISPCON |= (1u | 0x40u); /* ISPEN + clear stale W1C ISPFF */
    FMC_ISPCMD = 0u;            /* READ */
    FMC_ISPADR = addr & ~3u;
    FMC_ISPDAT = 0u;
    FMC_ISPTRG = 1u;
    __asm volatile ("isb");
    for (t = 0u; t < 100000u && (FMC_ISPTRG & 1u) != 0u; t++) {
    }
    if ((FMC_ISPTRG & 1u) != 0u) {
        return 0;
    }
    if ((FMC_ISPCON & 0x40u) != 0u) {
        FMC_ISPCON |= 0x40u;
        return 0;
    }
    *out = FMC_ISPDAT;
    return 1;
}

static uint16_t calc_aprom_crc(void)
{
    const uint8_t *p = (const uint8_t *)0x00000000u;
    uint16_t crc = 0u;
    uint32_t i;
    uint8_t b;
    for (i = 0u; i < 0x9FFEu; i++) {
        crc ^= (uint16_t)((uint16_t)p[i] << 8);
        for (b = 0u; b < 8u; b++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x8005u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static void put_u32_le(uint8_t *dst, uint32_t w)
{
    dst[0] = (uint8_t)(w & 0xFFu);
    dst[1] = (uint8_t)((w >> 8) & 0xFFu);
    dst[2] = (uint8_t)((w >> 16) & 0xFFu);
    dst[3] = (uint8_t)((w >> 24) & 0xFFu);
}

__attribute__((section(".text.entry"), used))
void oem_patch_entry(uint32_t lo, uint32_t hi)
{
    const uint8_t *rx = OEM_RX_BUF;
    uint8_t *tx = OEM_TX_BUF;

    if (hi != 0x60u) {
        if (hi == 0x20u || lo < 2u) {
            OEM_2EC8_FN();
        }
        return;
    }

    if (lo == 0x00u) {
        /* 0x60: Safe 8-byte readback */
        uint32_t addr = ((uint32_t)rx[2] << 24) | ((uint32_t)rx[3] << 16) |
                        ((uint32_t)rx[4] << 8)  |  (uint32_t)rx[5];
        int is_direct = (addr <= 0x00009FF8u) || (addr >= 0x20000000u && addr <= 0x20000FF8u);
        int is_fmc = ((addr & 3u) == 0u) &&
                     ((addr >= 0x0001F000u && addr <= 0x0001FFF8u) ||
                      (addr >= 0x00100000u && addr <= 0x00100FF8u) ||
                      (addr == 0x00300000u));
        if (is_direct) {
            const uint8_t *s = (const uint8_t *)(uintptr_t)addr;
            uint32_t i;
            tx[2] = 0u;
            for (i = 0u; i < 8u; i++) {
                tx[3u + i] = s[i];
            }
        } else if (is_fmc) {
            uint32_t w0 = 0u, w1 = 0u;
            if (fmc_read_word(addr, &w0) && fmc_read_word(addr + 4u, &w1)) {
                tx[2] = 0u;
                put_u32_le(&tx[3], w0);
                put_u32_le(&tx[7], w1);
            } else {
                tx[2] = 0xFEu;
            }
        } else {
            tx[2] = 0xFFu;
        }
    } else if (lo == 0x01u) {
        /* 0x61: Live APROM CRC-16/BUYPASS verification */
        uint16_t calc;
        const uint8_t *tr = (const uint8_t *)0x00009FFEu;
        uint16_t stored = (uint16_t)(((uint16_t)tr[0] << 8) | tr[1]);
        sys_unlock_and_kick_wdt();
        calc = calc_aprom_crc();
        sys_unlock_and_kick_wdt();
        tx[2] = 0u;
        tx[3] = (uint8_t)(calc >> 8);
        tx[4] = (uint8_t)(calc & 0xFFu);
        tx[5] = tr[0];
        tx[6] = tr[1];
        tx[7] = (calc == stored) ? 1u : 0u;
        tx[8] = 'P';
        tx[9] = '2';
        tx[10] = 3u;
    } else if (lo == 0x02u) {
        /* 0x62: Read 7 B from OEM BCM59121 RAM tables */
        uint8_t idx = rx[2];
        uint8_t sel = rx[3];
        const uint8_t *src = 0;
        if (sel == 0u && idx < 96u) {
            src = (const uint8_t *)(0x200004A0u + (uint32_t)idx * 4u);
        } else if (sel == 1u && idx < 96u) {
            src = (const uint8_t *)(0x20000680u + (uint32_t)idx * 12u);
        } else if (sel == 2u && idx < 12u) {
            src = (const uint8_t *)(0x20000CF0u + (uint32_t)idx * 6u);
        }
        if (src != 0) {
            uint32_t i;
            tx[2] = 0u;
            tx[3] = idx;
            for (i = 0u; i < 7u; i++) {
                tx[4u + i] = src[i];
            }
        } else {
            tx[2] = 0xFFu;
        }
    } else if (lo == 0x03u) {
        /* 0x63: Patch & OEM board health summary */
        uint32_t p2 = GPIO_P2_PIN;
        tx[2] = 0u;
        tx[3] = *(const uint8_t *)0x20000051u; /* num_chips */
        tx[4] = *(const uint8_t *)0x20000052u; /* num_ports */
        tx[5] = *(const uint8_t *)0x20000054u; /* config_dirty */
        tx[6] = *(const uint8_t *)0x20000053u; /* mode_flags */
        tx[7] = *(const uint8_t *)0x20000093u; /* active_bank */
        tx[8] = *(const uint8_t *)0x200003B4u; /* global_limit_mode */
        tx[9] = (uint8_t)(p2 & 0xFFu);         /* raw P2 pins (bit0=P2.0 disable, bit1=P2.1 alert) */
        tx[10] = 'A';                          /* Track A patched marker */
    } else {
        tx[2] = 0xFFu;
    }
}
