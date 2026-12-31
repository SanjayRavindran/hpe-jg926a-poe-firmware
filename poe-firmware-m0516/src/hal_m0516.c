#include <stddef.h>
#include <stdint.h>
#include "m0516_regs.h"
#include "hal_m0516.h"

static constexpr uint32_t FMC_WAIT_LIMIT   = 100000u;
static constexpr uint32_t UART_TX_LIMIT    = 100000u;
static constexpr uint32_t SPI_WAIT_LIMIT   = 10000u;

static volatile uint32_t g_ms_ticks;

static constexpr size_t UART_RX_BUF_SIZE   = 256u;
static volatile uint8_t g_uart_rx_buf[UART_RX_BUF_SIZE];
static volatile uint8_t g_uart_rx_head;
static volatile uint8_t g_uart_rx_tail;

void hal_clock_init_48mhz(void)
{
    uint32_t wait;
    SYS_UNLOCK();
    /* Explicitly clear HCLK/UART/ADC dividers & keep 10 kHz LIRC on for WDT */
    CLK_CLKDIV = 0u;
    CLK_PWRCON |= (CLK_PWRCON_XTL12M_EN | CLK_PWRCON_OSC10K_EN);
    wait = 200000u;
    while ((CLK_CLKSTATUS & CLK_STATUS_XTL12M) == 0u && --wait > 0u) {
    }
    if ((CLK_CLKSTATUS & CLK_STATUS_XTL12M) != 0u) {
        /* PLL = 12 MHz * (NF=46+2=48) / (NR=1+2=3) / NO=4 = 48 MHz */
        CLK_PLLCON = (0x03u << 14) | (0x01u << 9) | 46u; /* HXT source, FOUT=48 MHz */
    } else {
        /* Fallback to internal 22.1184 MHz HIRC if crystal absent */
        CLK_PWRCON |= CLK_PWRCON_OSC22M_EN;
        wait = 200000u;
        while ((CLK_CLKSTATUS & CLK_STATUS_OSC22M) == 0u && --wait > 0u) {
        }
        CLK_PLLCON = (1u << 19) | (0x00000018u);
    }
    CLK_PLLCON &= ~(1u << 16); /* PD = 0 */
    wait = 200000u;
    while ((CLK_CLKSTATUS & CLK_STATUS_PLL) == 0u && --wait > 0u) {
    }
    CLK_CLKSEL0 = (CLK_CLKSEL0 & ~0x7u) | 0x2u; /* HCLK = PLL */
    CLK_CLKSEL1 = (CLK_CLKSEL1 & ~0x3u) | 0x3u; /* WDT_S = 11 (10 kHz LIRC) */
    CLK_AHBCLK |= (1u << 2);                    /* ISP_EN */
    SYS_LOCK();
}

static void gpio_set_mode(uint32_t port, uint32_t bit, uint32_t mode)
{
    uint32_t shift = bit * 2u;
    GPIO_PMD(port) = (GPIO_PMD(port) & ~(3u << shift)) | ((mode & 3u) << shift);
}

void hal_gpio_init(void)
{
    /* P0.0: SPI0 LED shift-register active-low OE# output (held 0) */
    gpio_set_mode(PIN_LED_OE_PORT, PIN_LED_OE_BIT, GPIO_PMD_OUTPUT);
    GPIO_PIN_DATA(PIN_LED_OE_PORT, PIN_LED_OE_BIT) = 0u;
    /* P1.4: SPI0 LED latch output (OEM 0x4680: P1_PMD = 0x100, idle high) */
    gpio_set_mode(PIN_LED_LATCH_PORT, PIN_LED_LATCH_BIT, GPIO_PMD_OUTPUT);
    GPIO_PIN_DATA(PIN_LED_LATCH_PORT, PIN_LED_LATCH_BIT) = 1u;

    /* P2.0: Global Disable active-low input */
    gpio_set_mode(PIN_GLOBAL_DIS_PORT, PIN_GLOBAL_DIS_BIT, GPIO_PMD_INPUT);
    /* P2.1: Fault/Alert output (high = OK, low = fault) */
    gpio_set_mode(PIN_FAULT_ALT_PORT, PIN_FAULT_ALT_BIT, GPIO_PMD_OUTPUT);
    GPIO_PIN_DATA(PIN_FAULT_ALT_PORT, PIN_FAULT_ALT_BIT) = 1u;
    /* P2.5: PSE reset output */
    gpio_set_mode(PIN_PSE_RESET_PORT, PIN_PSE_RESET_BIT, GPIO_PMD_OUTPUT);
    GPIO_PIN_DATA(PIN_PSE_RESET_PORT, PIN_PSE_RESET_BIT) = 1u;
    /* P2.6: board/budget feature strap input; P2.7: UART1 master / I2C1 slave strap */
    gpio_set_mode(PIN_FEATURE_PORT, PIN_FEATURE_BIT, GPIO_PMD_INPUT);
    gpio_set_mode(PIN_MODE_SEL_PORT, PIN_MODE_SEL_BIT, GPIO_PMD_INPUT);
    /* P2[4:2]: I2C1 slave address offset strap */
    gpio_set_mode(2u, 2u, GPIO_PMD_INPUT);
    gpio_set_mode(2u, 3u, GPIO_PMD_INPUT);
    gpio_set_mode(2u, 4u, GPIO_PMD_INPUT);
    /* P3.0: status GPIO output */
    gpio_set_mode(PIN_STATUS_LED_PORT, PIN_STATUS_LED_BIT, GPIO_PMD_OUTPUT);
    GPIO_PIN_DATA(PIN_STATUS_LED_PORT, PIN_STATUS_LED_BIT) = 0u;
}

bool hal_is_global_disabled(void)
{
    /* OEM 0x238a(0x20): active-low P2.0 */
    return (GPIO_PIN_DATA(PIN_GLOBAL_DIS_PORT, PIN_GLOBAL_DIS_BIT) == 0u);
}

void hal_set_fault_alert(bool fault_active)
{
    /* OEM 0x1cbc clears P2.1 on fault, 0x1cf8 sets P2.1 when clear */
    GPIO_PIN_DATA(PIN_FAULT_ALT_PORT, PIN_FAULT_ALT_BIT) = fault_active ? 0u : 1u;
}

bool hal_read_feature_strap(void)
{
    /* OEM 0x4a30: P2.6 */
    return (GPIO_PIN_DATA(PIN_FEATURE_PORT, PIN_FEATURE_BIT) != 0u);
}

bool hal_is_master_mode(void)
{
    /* OEM 0x4a30: P2.7 == 1 -> UART1 master, 0 -> I2C1 slave */
    return (GPIO_PIN_DATA(PIN_MODE_SEL_PORT, PIN_MODE_SEL_BIT) != 0u);
}

uint32_t hal_get_ticks_ms(void)
{
    return g_ms_ticks;
}

void hal_delay_ms(uint32_t ms)
{
    uint32_t start = g_ms_ticks;
    uint32_t spin = (ms + 1u) * 20000u; /* Bounded fallback if TMR0 IRQ never fires */
    uint32_t kick_ctr = 0u;
    while ((uint32_t)(g_ms_ticks - start) < ms && spin > 0u) {
        spin--;
        if ((++kick_ctr & 0xFFu) == 0u) {
            hal_wdt_kick();
        }
    }
}

void hal_pse_reset(void)
{
    /* Verified from OEM 0x3f14: P2.5 low 2 ms -> high 50 ms */
    GPIO_PIN_DATA(PIN_PSE_RESET_PORT, PIN_PSE_RESET_BIT) = 0u;
    hal_delay_ms(2u);
    GPIO_PIN_DATA(PIN_PSE_RESET_PORT, PIN_PSE_RESET_BIT) = 1u;
    hal_delay_ms(50u);
}

void hal_led_toggle(void)
{
    GPIO_PIN_DATA(PIN_STATUS_LED_PORT, PIN_STATUS_LED_BIT) ^= 1u;
}

void hal_tmr0_init_1khz(void)
{
    CLK_APBCLK |= (1u << 2);                    /* TMR0_EN */
    SYS_UNLOCK();
    if ((CLK_CLKSTATUS & CLK_STATUS_XTL12M) != 0u) {
        /* Exact Stock OEM match: HXT 12 MHz / 1 / 12000 (0x2EE0) = 1,000 Hz */
        CLK_CLKSEL1 &= ~(7u << 8);
        SYS_LOCK();
        TMR0_TCSR = (1u << 27) | (1u << 29);    /* periodic, IE, prescale=0 */
        TMR0_TCMPR = 12000u;
    } else {
        /* Fallback when HXT crystal absent: HCLK 48 MHz / 48 / 1000 = 1,000 Hz */
        CLK_CLKSEL1 = (CLK_CLKSEL1 & ~(7u << 8)) | (2u << 8);
        SYS_LOCK();
        TMR0_TCSR = (1u << 27) | (1u << 29) | 47u;
        TMR0_TCMPR = 1000u;
    }
    TMR0_TCSR |= (1u << 30);                    /* CEN */
    NVIC_ISER = (1u << IRQ_TMR0);
}

void TMR0_IRQHandler(void)
{
    TMR0_TISR |= 1u;
    g_ms_ticks++;
}

void hal_uart1_init_19200(void)
{
    /* VERIFIED from OEM 0x1448 / 0x0f20: Host UART is UART1 (0x40150000) on P1.2 (RXD1) / P1.3 (TXD1) */
    SYS_UNLOCK();
    SYS_P1_MFP = (SYS_P1_MFP & ~0x0000000Cu) | 0x00000C00u;
    SYS_IPRSTC2 |= (1u << 17);  /* UART1_RST */
    SYS_IPRSTC2 &= ~(1u << 17);
    if ((CLK_CLKSTATUS & CLK_STATUS_XTL12M) != 0u) {
        /* Exact Stock OEM 0x0f20 match: HXT 12 MHz, Mode 0, BAUD=0x25 (19,230.8 bps) */
        CLK_CLKSEL1 &= ~(3u << 24);
        SYS_LOCK();
        CLK_APBCLK |= (1u << 17); /* UART1_EN */
        UART_FCR(UART1_BASE) = 0x06u; /* reset RX/TX FIFOs */
        UART_LCR(UART1_BASE) = 0x03u; /* 8N1 */
        UART_TOR(UART1_BASE) = 0x01u;
        UART_BAUD(UART1_BASE) = 0x00000025u;
    } else {
        /* Fallback when HXT crystal absent: PLL 48 MHz, Mode 2, 19,200.0 bps */
        CLK_CLKSEL1 = (CLK_CLKSEL1 & ~(3u << 24)) | (1u << 24);
        SYS_LOCK();
        CLK_APBCLK |= (1u << 17); /* UART1_EN */
        UART_FCR(UART1_BASE) = 0x06u; /* reset RX/TX FIFOs */
        UART_LCR(UART1_BASE) = 0x03u; /* 8N1 */
        UART_TOR(UART1_BASE) = 0x01u;
        UART_BAUD(UART1_BASE) = (3u << 28) | ((SYSTEM_CORE_CLOCK_HZ / HOST_UART_BAUD) - 2u);
    }
    UART_FSR(UART1_BASE) = UART_FSR_ERR_MASK; /* clear sticky BIF/FEF/PEF/RX_OVER_IF */
    UART_IER(UART1_BASE) = UART_IER_RDA;
    NVIC_ISER = (1u << IRQ_UART1);
}

void UART1_IRQHandler(void)
{
    uint32_t limit = 32u;
    if ((UART_FSR(UART1_BASE) & UART_FSR_ERR_MASK) != 0u) {
        UART_FSR(UART1_BASE) = UART_FSR_ERR_MASK;
    }
    while ((UART_FSR(UART1_BASE) & UART_FSR_RX_EMPTY) == 0u && limit-- > 0u) {
        uint8_t b = (uint8_t)(UART_DATA(UART1_BASE) & 0xFFu);
        uint8_t next = (uint8_t)((g_uart_rx_head + 1u) & (UART_RX_BUF_SIZE - 1u));
        if (next != g_uart_rx_tail) {
            g_uart_rx_buf[g_uart_rx_head] = b;
            g_uart_rx_head = next;
        }
    }
}

bool hal_uart1_getc(uint8_t *out)
{
    if (g_uart_rx_head == g_uart_rx_tail) {
        return false;
    }
    *out = g_uart_rx_buf[g_uart_rx_tail];
    g_uart_rx_tail = (uint8_t)((g_uart_rx_tail + 1u) & (UART_RX_BUF_SIZE - 1u));
    return true;
}

void hal_uart1_write(const uint8_t *buf, size_t len)
{
    size_t i;
    for (i = 0u; i < len; i++) {
        uint32_t wait = UART_TX_LIMIT;
        while ((UART_FSR(UART1_BASE) & UART_FSR_TX_FULL) != 0u && --wait > 0u) {
        }
        if (wait == 0u) {
            return;
        }
        UART_DATA(UART1_BASE) = buf[i];
    }
}

void hal_spi0_led_init(void)
{
    /* Exact Stock OEM 0x4680 match: P1.5/P1.7 SPI0 (P1.4 kept GPIO latch), NOSLVSEL, CNTRL=0x46 */
    SYS_UNLOCK();
    SYS_P1_MFP |= 0x0000A000u;
    SYS_IPRSTC2 |= (1u << 12);  /* SPI0_RST */
    SYS_IPRSTC2 &= ~(1u << 12);
    SYS_LOCK();
    CLK_APBCLK |= (1u << 12); /* SPI0_EN */
    SPI_CNTRL2(SPI0_BASE) |= SPI_CNTRL2_NOSLVSEL;
    SPI_SSR(SPI0_BASE) &= ~0x0Cu;
    SPI_CNTRL(SPI0_BASE) = 0x00000046u; /* TX_BIT_LEN=8, TX_NEG=1, RX_NEG=1 */
    SPI_DIVIDER(SPI0_BASE) = 5999u;
}

void hal_spi0_led_shift(uint32_t bits, uint8_t num_chips)
{
    /* Exact Stock OEM 0x38e4/0x394c/0x4668/0x4730: P1.4 low -> shift N x 8-bit bytes -> P1.4 high */
    uint8_t n = (num_chips == 0u) ? 1u : ((num_chips > 4u) ? 4u : num_chips);
    uint8_t i;

    GPIO_PIN_DATA(PIN_LED_LATCH_PORT, PIN_LED_LATCH_BIT) = 0u;
    for (i = n; i > 0u; i--) {
        uint32_t wait = SPI_WAIT_LIMIT;
        SPI_TX0(SPI0_BASE) = (bits >> ((uint32_t)(i - 1u) * 8u)) & 0xFFu;
        SPI_CNTRL(SPI0_BASE) |= SPI_CNTRL_GO_BUSY;
        while ((SPI_CNTRL(SPI0_BASE) & SPI_CNTRL_GO_BUSY) != 0u && --wait > 0u) {
        }
    }
    GPIO_PIN_DATA(PIN_LED_LATCH_PORT, PIN_LED_LATCH_BIT) = 1u;
}

static void i2c0_bus_recover(void)
{
    SYS_UNLOCK();
    SYS_IPRSTC2 |= (1u << 8);   /* I2C0_RST */
    SYS_IPRSTC2 &= ~(1u << 8);
    SYS_LOCK();
    I2C_I2CLK(I2C0_BASE) = (SYSTEM_CORE_CLOCK_HZ / (4u * PSE_I2C_FREQ_HZ)) - 1u;
    I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1;
    hal_wdt_kick();
}

void hal_i2c0_init_400khz(void)
{
    /* Pinmux P3.4=SDA0, P3.5=SCL0, 400 kHz (verified from OEM 0x1714) */
    SYS_UNLOCK();
    SYS_P3_MFP = (SYS_P3_MFP & ~0x00000030u) | 0x00003000u;
    SYS_LOCK();

    CLK_APBCLK |= (1u << 8); /* I2C0_EN */
    i2c0_bus_recover();
}

static bool i2c0_wait_si(void)
{
    uint32_t timeout = 50000u;
    while ((I2C_I2CON(I2C0_BASE) & I2C_CON_SI) == 0u) {
        if (--timeout == 0u) {
            return false;
        }
    }
    return true;
}

bool hal_i2c0_probe(uint8_t addr7)
{
    bool ack;
    I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_STA;
    if (!i2c0_wait_si() || I2C_I2CSTATUS(I2C0_BASE) != 0x08u) {
        i2c0_bus_recover();
        return false;
    }
    I2C_I2CDAT(I2C0_BASE) = (uint32_t)((addr7 & 0x7Fu) << 1);
    I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI;
    if (!i2c0_wait_si()) {
        i2c0_bus_recover();
        return false;
    }
    ack = (I2C_I2CSTATUS(I2C0_BASE) == 0x18u);
    I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI | I2C_CON_STO;
    return ack;
}

bool hal_i2c0_write_read(uint8_t addr7, const uint8_t *tx, size_t tx_len,
                         uint8_t *rx, size_t rx_len)
{
    size_t i;
    if (tx_len > 0u) {
        I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_STA;
        if (!i2c0_wait_si() || I2C_I2CSTATUS(I2C0_BASE) != 0x08u) {
            i2c0_bus_recover();
            return false;
        }
        I2C_I2CDAT(I2C0_BASE) = (uint32_t)((addr7 & 0x7Fu) << 1);
        I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI;
        if (!i2c0_wait_si() || I2C_I2CSTATUS(I2C0_BASE) != 0x18u) {
            I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI | I2C_CON_STO;
            return false;
        }
        for (i = 0u; i < tx_len; i++) {
            I2C_I2CDAT(I2C0_BASE) = tx[i];
            I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI;
            if (!i2c0_wait_si() || I2C_I2CSTATUS(I2C0_BASE) != 0x28u) {
                I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI | I2C_CON_STO;
                return false;
            }
        }
    }
    if (rx_len > 0u) {
        uint32_t st;
        /* Direct SLA+R (tx_len == 0) sends a clean START without SI;
         * write-then-read sends repeated-START with SI. */
        I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_STA | ((tx_len > 0u) ? I2C_CON_SI : 0u);
        if (!i2c0_wait_si()) {
            i2c0_bus_recover();
            return false;
        }
        st = I2C_I2CSTATUS(I2C0_BASE);
        if (st != 0x08u && st != 0x10u) {
            i2c0_bus_recover();
            return false;
        }
        I2C_I2CDAT(I2C0_BASE) = (uint32_t)(((addr7 & 0x7Fu) << 1) | 1u);
        I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI;
        if (!i2c0_wait_si() || I2C_I2CSTATUS(I2C0_BASE) != 0x40u) {
            I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI | I2C_CON_STO;
            return false;
        }
        for (i = 0u; i < rx_len; i++) {
            bool last = (i + 1u == rx_len);
            uint32_t aa = last ? 0u : I2C_CON_AA;
            uint32_t exp_st = last ? 0x58u : 0x50u;
            I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI | aa;
            if (!i2c0_wait_si() || I2C_I2CSTATUS(I2C0_BASE) != exp_st) {
                i2c0_bus_recover();
                return false;
            }
            rx[i] = (uint8_t)(I2C_I2CDAT(I2C0_BASE) & 0xFFu);
        }
    }
    I2C_I2CON(I2C0_BASE) = I2C_CON_ENS1 | I2C_CON_SI | I2C_CON_STO;
    return true;
}

uint32_t hal_read_pdid(void)
{
    return SYS_PDID;
}

static bool fmc_wait_ready(void)
{
    uint32_t wait = FMC_WAIT_LIMIT;
    __asm volatile ("isb");
    while ((FMC_ISPTRG & 1u) != 0u && --wait > 0u) {
    }
    if (wait == 0u) {
        return false;
    }
    if ((FMC_ISPCON & FMC_ISPCON_ISPFF) != 0u) {
        FMC_ISPCON |= FMC_ISPCON_ISPFF;
        return false;
    }
    return true;
}

bool hal_fmc_read_word(uint32_t addr, uint32_t *out)
{
    bool ok;
    SYS_UNLOCK();
    FMC_ISPCON |= (FMC_ISPCON_ISPEN | FMC_ISPCON_ISPFF);
    FMC_ISPCMD = FMC_ISPCMD_READ;
    FMC_ISPADR = addr & ~3u;
    FMC_ISPDAT = 0u;
    FMC_ISPTRG = 1u;
    ok = fmc_wait_ready();
    if (ok && out != nullptr) {
        *out = FMC_ISPDAT;
    }
    SYS_LOCK();
    return ok;
}

bool hal_fmc_erase_page(uint32_t addr)
{
    bool ok;
    SYS_UNLOCK();
    FMC_ISPCON |= (FMC_ISPCON_ISPEN | FMC_ISPCON_ISPFF);
    FMC_ISPCMD = FMC_ISPCMD_ERASE;
    FMC_ISPADR = addr & ~0x1FFu;
    FMC_ISPTRG = 1u;
    ok = fmc_wait_ready();
    SYS_LOCK();
    return ok;
}

bool hal_fmc_write_word(uint32_t addr, uint32_t val)
{
    bool ok;
    SYS_UNLOCK();
    FMC_ISPCON |= (FMC_ISPCON_ISPEN | FMC_ISPCON_ISPFF);
    FMC_ISPCMD = FMC_ISPCMD_PROG;
    FMC_ISPADR = addr & ~3u;
    FMC_ISPDAT = val;
    FMC_ISPTRG = 1u;
    ok = fmc_wait_ready();
    SYS_LOCK();
    return ok;
}

void hal_fmc_check_config0(void)
{
    /* OEM 0x4a30: read CONFIG0 (0x300000); clear bit 7 (CBS[0]) if set,
     * preserving CONFIG1 (0x300004) across the config-page erase. */
    uint32_t cfg0 = 0u;
    uint32_t cfg1 = 0xFFFFFFFFu;
    if (hal_fmc_read_word(FMC_CONFIG0_ADDR, &cfg0) && (cfg0 & 0x80u) != 0u) {
        (void)hal_fmc_read_word(FMC_CONFIG0_ADDR + 4u, &cfg1);
        SYS_UNLOCK();
        FMC_ISPCON |= (FMC_ISPCON_ISPEN | FMC_ISPCON_CFGUEN | FMC_ISPCON_ISPFF);
        FMC_ISPCMD = FMC_ISPCMD_ERASE;
        FMC_ISPADR = FMC_CONFIG0_ADDR;
        FMC_ISPTRG = 1u;
        if (fmc_wait_ready()) {
            FMC_ISPCMD = FMC_ISPCMD_PROG;
            FMC_ISPADR = FMC_CONFIG0_ADDR;
            FMC_ISPDAT = cfg0 & ~0x80u;
            FMC_ISPTRG = 1u;
            (void)fmc_wait_ready();
            if (cfg1 != 0xFFFFFFFFu) {
                FMC_ISPCMD = FMC_ISPCMD_PROG;
                FMC_ISPADR = FMC_CONFIG0_ADDR + 4u;
                FMC_ISPDAT = cfg1;
                FMC_ISPTRG = 1u;
                (void)fmc_wait_ready();
            }
        }
        FMC_ISPCON &= ~FMC_ISPCON_CFGUEN;
        SYS_LOCK();
    }
}

void hal_fmc_read_bytes(uint32_t addr, uint8_t *out, size_t len)
{
    size_t i;
    for (i = 0u; i < len; i += 4u) {
        uint32_t w = 0u;
        size_t b;
        (void)hal_fmc_read_word(addr + (uint32_t)i, &w);
        for (b = 0u; b < 4u && (i + b) < len; b++) {
            out[i + b] = (uint8_t)((w >> (b * 8u)) & 0xFFu);
        }
    }
}

void hal_fmc_write_bytes(uint32_t addr, const uint8_t *in, size_t len)
{
    size_t i;
    for (i = 0u; i < len; i += 4u) {
        uint32_t w = 0xFFFFFFFFu;
        size_t b;
        for (b = 0u; b < 4u && (i + b) < len; b++) {
            uint32_t mask = 0xFFu << (b * 8u);
            w = (w & ~mask) | ((uint32_t)in[i + b] << (b * 8u));
        }
        (void)hal_fmc_write_word(addr + (uint32_t)i, w);
    }
}

void hal_wdt_init_enable(void)
{
    /* Enable 10 kHz LIRC + WDT APB clock + ~1.6 s timeout (WTIS=6), reset on timeout */
    SYS_UNLOCK();
    CLK_PWRCON |= CLK_PWRCON_OSC10K_EN;
    CLK_CLKSEL1 = (CLK_CLKSEL1 & ~0x3u) | 0x3u; /* WDT_S = 11 (10 kHz LIRC) */
    CLK_APBCLK |= (1u << 0); /* WDT_EN */
    WDT_WTCR = (6u << 8) | WDT_WTCR_WTE | WDT_WTCR_WTRE | WDT_WTCR_WTR;
    SYS_LOCK();
}

void hal_wdt_kick(void)
{
    SYS_UNLOCK();
    /* Preserve W1C flags WTRF (bit 2) and WTIF (bit 3) when asserting WTR (bit 0) */
    WDT_WTCR = (WDT_WTCR & ~0x0Cu) | WDT_WTCR_WTR;
    SYS_LOCK();
}

void BOD_IRQHandler(void)
{
    SYS_UNLOCK();
    /* Clear W1C BOD_INTF (bit 4) safely instead of hanging in Default_Handler */
    SYS_BODCR |= SYS_BODCR_BOD_INTF;
    SYS_LOCK();
}

[[noreturn]] void hal_jump_ldrom(void)
{
    /* Exact OEM LDROM handoff (0x2ec8 + 0x1204(1) + 0x15d0):
     * 1. Reset PSE (P2.5)
     * 2. Write 0xDEADBEEF to DataFlash page 0x1FC00 AND SRAM 0x20000FFC
     * 3. Clear SYS_RSTSRC (0x50000004) = 3
     * 4. Set FMC_ISPCON.BS = 1 (boot from LDROM)
     * 5. SCB->AIRCR = 0x05FA0004 (SYSRESETREQ) */
    hal_pse_reset();
    REG32(SRAM_IAP_FLAG_ADDR) = IAP_MAGIC_DEADBEEF;
    (void)hal_fmc_erase_page(DF_IAP_FLAG_ADDR);
    (void)hal_fmc_write_word(DF_IAP_FLAG_ADDR, IAP_MAGIC_DEADBEEF);
    SYS_UNLOCK();
    SYS_RSTSRC = 3u;
    FMC_ISPCON = (FMC_ISPCON & ~3u) | FMC_ISPCON_BS | FMC_ISPCON_ISPEN;
    SCB_AIRCR = SCB_AIRCR_SYSRESETREQ;
    for (;;) {
        __asm volatile ("nop");
    }
}

[[noreturn]] void hal_sys_reset(void)
{
    SCB_AIRCR = SCB_AIRCR_SYSRESETREQ;
    for (;;) {
        __asm volatile ("nop");
    }
}
