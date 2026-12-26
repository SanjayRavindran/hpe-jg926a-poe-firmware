#include "ldrom_proto.h"

/* Minimal Nuvoton M0516LDE MMIO registers (clean-room, DS_M051 Rev1.03) */
#define MMIO32(addr) (*(volatile uint32_t *)(addr))

#define SYS_RSTSRC     MMIO32(0x50000004u)
#define SYS_IPRSTC2    MMIO32(0x5000000Cu)
#define SYS_P1_MFP     MMIO32(0x50000034u)
#define SYS_REGWRPROT  MMIO32(0x50000100u)

#define CLK_PWRCON     MMIO32(0x50000200u)
#define CLK_APBCLK     MMIO32(0x50000208u)
#define CLK_CLKSEL0    MMIO32(0x50000210u)
#define CLK_CLKSEL1    MMIO32(0x50000214u)
#define CLK_CLKDIV     MMIO32(0x50000218u)
#define CLK_CLKSTATUS  MMIO32(0x50000220u)

#define FMC_ISPCON     MMIO32(0x5000C000u)
#define FMC_ISPADR     MMIO32(0x5000C004u)
#define FMC_ISPDAT     MMIO32(0x5000C008u)
#define FMC_ISPCMD     MMIO32(0x5000C00Cu)
#define FMC_ISPTRG     MMIO32(0x5000C010u)

#define WDT_WTCR       MMIO32(0x40004000u)

#define UART1_RBR_THR  MMIO32(0x40150000u)
#define UART1_IER      MMIO32(0x40150004u)
#define UART1_FCR      MMIO32(0x40150008u)
#define UART1_LCR      MMIO32(0x4015000Cu)
#define UART1_FSR      MMIO32(0x40150018u)
#define UART1_ISR      MMIO32(0x4015001Cu)
#define UART1_TOR      MMIO32(0x40150020u)
#define UART1_BAUD     MMIO32(0x40150024u)

#define SYSTICK_CTRL   MMIO32(0xE000E010u)
#define SYSTICK_LOAD   MMIO32(0xE000E014u)
#define SYSTICK_VAL    MMIO32(0xE000E018u)
#define NVIC_ISER      MMIO32(0xE000E100u)
#define SCB_AIRCR      MMIO32(0xE000ED0Cu)

#define FMC_ISPCON_ISPEN  (1u << 0)
#define FMC_ISPCON_BS     (1u << 1)
#define FMC_ISPCON_APUEN  (1u << 3)
#define FMC_ISPCON_CFGUEN (1u << 4)
#define FMC_ISPCON_ISPFF  (1u << 6)
#define FMC_CMD_READ      0x00u
#define FMC_CMD_PROGRAM   0x21u
#define FMC_CMD_ERASE     0x22u
#define UART_FSR_ERR_MASK 0x00000071u
#define FMC_TIMEOUT_ITERS 100000u

static inline void sys_unlock(void)
{
    SYS_REGWRPROT = 0x59u;
    SYS_REGWRPROT = 0x16u;
    SYS_REGWRPROT = 0x88u;
}

static inline void sys_lock(void)
{
    SYS_REGWRPROT = 0x00u;
}

static inline void irq_disable(void) { __asm__ volatile ("cpsid i" ::: "memory"); }
static inline void irq_enable(void)  { __asm__ volatile ("cpsie i" ::: "memory"); }

static bool fmc_wait_go(void)
{
    for (uint32_t i = 0u; i < FMC_TIMEOUT_ITERS; i++) {
        if ((FMC_ISPTRG & 1u) == 0u) {
            if ((FMC_ISPCON & FMC_ISPCON_ISPFF) != 0u) {
                FMC_ISPCON |= FMC_ISPCON_ISPFF;
                return false;
            }
            return true;
        }
    }
    return false;
}

static bool hal_fmc_read_word(uint32_t addr, uint32_t *out)
{
    FMC_ISPCMD = FMC_CMD_READ;
    FMC_ISPADR = addr;
    FMC_ISPTRG = 1u;
    if (!fmc_wait_go()) {
        return false;
    }
    *out = FMC_ISPDAT;
    return true;
}

static bool hal_fmc_write_word(uint32_t addr, uint32_t val)
{
    FMC_ISPCMD = FMC_CMD_PROGRAM;
    FMC_ISPADR = addr;
    FMC_ISPDAT = val;
    FMC_ISPTRG = 1u;
    return fmc_wait_go();
}

static bool hal_fmc_erase_page(uint32_t addr)
{
    FMC_ISPCMD = FMC_CMD_ERASE;
    FMC_ISPADR = addr;
    FMC_ISPTRG = 1u;
    return fmc_wait_go();
}

static void hal_fmc_cfg_enable(bool enable)
{
    if (enable) {
        FMC_ISPCON |= FMC_ISPCON_CFGUEN;
    } else {
        FMC_ISPCON &= ~FMC_ISPCON_CFGUEN;
    }
}

[[noreturn]] static void hal_reboot_aprom(void)
{
    irq_disable();
    sys_unlock();
    SYS_RSTSRC = 0xBFu;
    FMC_ISPCON &= ~FMC_ISPCON_BS;
    SCB_AIRCR = 0x05FA0004u;
    while (true) {
    }
}

static const ldrom_hal_t g_hal = {
    .fmc_read_word  = hal_fmc_read_word,
    .fmc_write_word = hal_fmc_write_word,
    .fmc_erase_page = hal_fmc_erase_page,
    .fmc_cfg_enable = hal_fmc_cfg_enable,
    .reboot_aprom   = hal_reboot_aprom,
};

static volatile uint8_t g_rx_buf[LDROM_RX_BUF_SIZE];
static volatile uint8_t g_rx_len;
static volatile uint8_t g_rx_idle_ms;
static volatile uint8_t g_rx_ready;

void SysTick_Handler(void)
{
    if (g_rx_len > 0u && g_rx_ready == 0u) {
        if (g_rx_idle_ms > 0u) {
            g_rx_idle_ms--;
        }
        if (g_rx_idle_ms == 0u) {
            g_rx_ready = 1u;
        }
    }
}

void UART1_IRQHandler(void)
{
    if ((UART1_FSR & UART_FSR_ERR_MASK) != 0u) {
        UART1_FSR = UART_FSR_ERR_MASK;
    }
    uint32_t limit = LDROM_RX_BUF_SIZE;
    while (limit-- > 0u && (UART1_FSR & (1u << 14)) == 0u) {
        uint8_t ch = (uint8_t)(UART1_RBR_THR & 0xFFu);
        if (g_rx_ready == 0u && g_rx_len < LDROM_RX_BUF_SIZE) {
            g_rx_buf[g_rx_len++] = ch;
            g_rx_idle_ms = 5u;
        }
    }
}

static void uart1_init_19200(bool use_hxt)
{
    sys_unlock();
    SYS_P1_MFP = (SYS_P1_MFP & ~0x0000000Cu) | 0x00000C00u;
    SYS_IPRSTC2 |= (1u << 17);
    SYS_IPRSTC2 &= ~(1u << 17);
    CLK_APBCLK |= (1u << 17);
    if (use_hxt) {
        CLK_CLKSEL1 &= ~(3u << 24);
        sys_lock();
        UART1_FCR  = 0x06u;
        UART1_LCR  = 0x03u;
        UART1_TOR  = 0x01u;
        UART1_BAUD = 0x25u; /* HXT 12 MHz, Mode 0: 19,230.8 bps */
    } else {
        CLK_CLKSEL1 = (CLK_CLKSEL1 & ~(3u << 24)) | (3u << 24); /* HIRC 22.1184 MHz */
        sys_lock();
        UART1_FCR  = 0x06u;
        UART1_LCR  = 0x03u;
        UART1_TOR  = 0x01u;
        UART1_BAUD = (3u << 28) | ((22118400u / 19200u) - 2u);
    }
    UART1_FSR = UART_FSR_ERR_MASK;
    UART1_IER = 0x01u; /* RDA_IEN */
    NVIC_ISER = (1u << 13);
}

static void uart1_send12(const uint8_t tx[LDROM_FRAME_LEN])
{
    for (size_t i = 0u; i < LDROM_FRAME_LEN; i++) {
        for (uint32_t t = 0u; t < 20000u; t++) {
            if ((UART1_FSR & (1u << 23)) == 0u) { /* !TX_FULL */
                break;
            }
        }
        UART1_RBR_THR = tx[i];
    }
    for (uint32_t t = 0u; t < 40000u; t++) {
        if ((UART1_FSR & (1u << 28)) != 0u) { /* TE_FLAG */
            break;
        }
    }
}

static void clock_init(bool *use_hxt_out)
{
    sys_unlock();
    WDT_WTCR = 0u;              /* Keep WDT off during long 80-page IAP erases */
    CLK_PWRCON |= (1u << 2);    /* Enable 22.1184 MHz HIRC fallback */
    CLK_PWRCON |= (1u << 0);    /* Enable 12 MHz HXT */
    CLK_CLKDIV = 0u;

    bool hxt_ok = false;
    for (uint32_t i = 0u; i < 50000u; i++) {
        if ((CLK_CLKSTATUS & 1u) != 0u) {
            hxt_ok = true;
            break;
        }
    }

    if (hxt_ok) {
        CLK_CLKSEL0 &= ~0x3Fu;  /* HCLK = HXT, STCLK = HXT/2 (6 MHz) */
        SYSTICK_LOAD = 6000u - 1u;
    } else {
        CLK_CLKSEL0 = (CLK_CLKSEL0 & ~0x3Fu) | 0x07u | (3u << 3); /* HCLK=HIRC, STCLK=HIRC/2 */
        SYSTICK_LOAD = 11059u - 1u;
    }
    SYSTICK_VAL  = 0u;
    SYSTICK_CTRL = 0x03u;       /* ENABLE | TICKINT (external ref STCLK) */
    FMC_ISPCON   = (FMC_ISPCON & ~FMC_ISPCON_CFGUEN) | FMC_ISPCON_ISPEN | FMC_ISPCON_APUEN;
    sys_lock();
    *use_hxt_out = hxt_ok;
}

int main(void)
{
    bool use_hxt = false;
    clock_init(&use_hxt);

    /* Never returns if APROM passes CRC-16/BUYPASS and 0x1FC00 != 0xDEADBEEF */
    (void)ldrom_boot_or_enter_iap(&g_hal);

    /* Stay in UART1 IAP recovery loop forever */
    uart1_init_19200(use_hxt);

    ldrom_ctx_t ctx = { .hal = &g_hal };
    uint8_t pkt[LDROM_RX_BUF_SIZE];
    uint8_t tx12[LDROM_FRAME_LEN];

    while (true) {
        if (g_rx_ready != 0u) {
            irq_disable();
            size_t len = g_rx_len;
            for (size_t i = 0u; i < len; i++) {
                pkt[i] = g_rx_buf[i];
            }
            g_rx_len = 0u;
            g_rx_idle_ms = 0u;
            g_rx_ready = 0u;
            irq_enable();

            ldrom_dispatch_packet(&ctx, pkt, len, tx12);
            uart1_send12(tx12);
            ldrom_exec_deferred(&ctx);
        }
    }
}
