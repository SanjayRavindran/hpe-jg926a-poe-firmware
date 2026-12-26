#ifndef JG926A_M0516_REGS_H
#define JG926A_M0516_REGS_H

#include <stdint.h>

#define REG32(addr) (*((volatile uint32_t *)(uintptr_t)(addr)))

/* System / GCR (0x50000000) */
#define SYS_BASE          0x50000000u
#define SYS_PDID          REG32(SYS_BASE + 0x000u)
#define SYS_RSTSRC        REG32(SYS_BASE + 0x004u) /* write 3 to clear POR/PIN flags */
#define SYS_IPRSTC1       REG32(SYS_BASE + 0x008u)
#define SYS_IPRSTC2       REG32(SYS_BASE + 0x00Cu)
#define SYS_BODCR         REG32(SYS_BASE + 0x018u)
#define SYS_BODCR_BOD_INTF (1u << 4)
#define SYS_P0_MFP        REG32(SYS_BASE + 0x030u)
#define SYS_P1_MFP        REG32(SYS_BASE + 0x034u)
#define SYS_P2_MFP        REG32(SYS_BASE + 0x038u)
#define SYS_P3_MFP        REG32(SYS_BASE + 0x03Cu)
#define SYS_P4_MFP        REG32(SYS_BASE + 0x040u)
#define SYS_REGWRPROT     REG32(SYS_BASE + 0x100u)

#define SYS_UNLOCK()      do { SYS_REGWRPROT = 0x59u; SYS_REGWRPROT = 0x16u; SYS_REGWRPROT = 0x88u; } while (0)
#define SYS_LOCK()        do { SYS_REGWRPROT = 0x00u; } while (0)

/* Clock Control (0x50000200) */
#define CLK_BASE          0x50000200u
#define CLK_PWRCON        REG32(CLK_BASE + 0x000u)
#define CLK_AHBCLK        REG32(CLK_BASE + 0x004u)
#define CLK_APBCLK        REG32(CLK_BASE + 0x008u)
#define CLK_CLKSTATUS     REG32(CLK_BASE + 0x00Cu)
#define CLK_CLKSEL0       REG32(CLK_BASE + 0x010u)
#define CLK_CLKSEL1       REG32(CLK_BASE + 0x014u)
#define CLK_CLKDIV        REG32(CLK_BASE + 0x018u)
#define CLK_PLLCON        REG32(CLK_BASE + 0x020u)

#define CLK_PWRCON_XTL12M_EN (1u << 0)
#define CLK_PWRCON_OSC22M_EN (1u << 2)
#define CLK_PWRCON_OSC10K_EN (1u << 3)
#define CLK_STATUS_XTL12M    (1u << 0)
#define CLK_STATUS_PLL       (1u << 2)
#define CLK_STATUS_OSC22M    (1u << 4)

/* Interrupt Control (0x50000300) */
#define INT_BASE          0x50000300u
#define INT_NMI_SEL       REG32(INT_BASE + 0x080u)

/* GPIO (0x50004000) */
#define GPIO_BASE         0x50004000u
#define GPIO_PORT_STRIDE  0x40u
#define GPIO_PMD(p)       REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x00u)
#define GPIO_OFFD(p)      REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x04u)
#define GPIO_DOUT(p)      REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x08u)
#define GPIO_DMASK(p)     REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x0Cu)
#define GPIO_PIN(p)       REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x10u)
#define GPIO_DBEN(p)      REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x14u)
#define GPIO_IMD(p)       REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x18u)
#define GPIO_IEN(p)       REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x1Cu)
#define GPIO_ISRC(p)      REG32(GPIO_BASE + (p) * GPIO_PORT_STRIDE + 0x20u)
#define GPIO_PIN_DATA(p, b) REG32(GPIO_BASE + 0x200u + (p) * 0x20u + (b) * 4u)

#define GPIO_PMD_INPUT    0u
#define GPIO_PMD_OUTPUT   1u
#define GPIO_PMD_OD       2u
#define GPIO_PMD_QUASI    3u

/* FMC Flash Memory Controller (0x5000C000) */
#define FMC_BASE          0x5000C000u
#define FMC_ISPCON        REG32(FMC_BASE + 0x000u)
#define FMC_ISPADR        REG32(FMC_BASE + 0x004u)
#define FMC_ISPDAT        REG32(FMC_BASE + 0x008u)
#define FMC_ISPCMD        REG32(FMC_BASE + 0x00Cu)
#define FMC_ISPTRG        REG32(FMC_BASE + 0x010u)
#define FMC_DFBADR        REG32(FMC_BASE + 0x014u)

#define FMC_ISPCON_ISPEN  (1u << 0)
#define FMC_ISPCON_BS     (1u << 1)
#define FMC_ISPCON_CFGUEN (1u << 4)
#define FMC_ISPCON_ISPFF  (1u << 6)
#define FMC_ISPCMD_READ   0x00u
#define FMC_ISPCMD_PROG   0x21u
#define FMC_ISPCMD_ERASE  0x22u

/* Verified JG926A DataFlash & Config layout */
#define DF_GLOBAL_CFG_ADDR   0x0001F000u /* 128 B */
#define DF_GLOBAL_CFG_SIZE   128u
#define DF_PORT_CFG_ADDR     0x0001F080u /* 96 * 5 = 480 B */
#define DF_PORT_CFG_SIZE     480u
#define DF_PORT_MAP_ADDR     0x0001F260u /* 96 * 1 = 96 B */
#define DF_PORT_MAP_SIZE     96u
#define DF_FACTORY_MAP_ADDR  0x0001F800u /* 196 B, magic 0xDEAD */
#define DF_FACTORY_MAP_SIZE  196u
#define DF_IAP_FLAG_ADDR     0x0001FC00u /* 512 B page; 0xDEADBEEF signals LDROM IAP */
#define FMC_CONFIG0_ADDR     0x00300000u
#define FMC_LDROM_BASE       0x00100000u
#define FMC_LDROM_SIZE       0x00001000u
#define APROM_SIZE_BYTES     0x0000A000u /* 40 KiB */
#define DF_FACTORY_MAGIC     0xDEADu
#define IAP_MAGIC_DEADBEEF   0xDEADBEEFu
#define SRAM_IAP_FLAG_ADDR   0x20000FFCu

/* Watchdog Timer (0x40004000) */
#define WDT_BASE          0x40004000u
#define WDT_WTCR          REG32(WDT_BASE + 0x000u)
#define WDT_WTCR_WTR      (1u << 0)
#define WDT_WTCR_WTRE     (1u << 1)
#define WDT_WTCR_WTIF     (1u << 3)
#define WDT_WTCR_WTWKF    (1u << 5)
#define WDT_WTCR_WTIE     (1u << 6)
#define WDT_WTCR_WTE      (1u << 7)

/* Timer 0 (0x40010000) */
#define TMR0_BASE         0x40010000u
#define TMR0_TCSR         REG32(TMR0_BASE + 0x000u)
#define TMR0_TCMPR        REG32(TMR0_BASE + 0x004u)
#define TMR0_TISR         REG32(TMR0_BASE + 0x008u)

/* SPI0 (0x40030000) — LED shift register (LED_SUPPORT) */
#define SPI0_BASE         0x40030000u
#define SPI_CNTRL(b)      REG32((b) + 0x000u)
#define SPI_DIVIDER(b)    REG32((b) + 0x004u)
#define SPI_SSR(b)        REG32((b) + 0x008u)
#define SPI_TX0(b)        REG32((b) + 0x020u) /* TX0 @ +0x20 (RX0 @ +0x10); proven from OEM 0x394c.c */
#define SPI_CNTRL2(b)     REG32((b) + 0x03Cu)
#define SPI_CNTRL_GO_BUSY (1u << 0)
#define SPI_CNTRL2_NOSLVSEL (1u << 8)

/* I2C0 (0x40020000) & I2C1 (0x40120000) */
#define I2C0_BASE         0x40020000u
#define I2C1_BASE         0x40120000u
#define I2C_I2CON(b)      REG32((b) + 0x000u)
#define I2C_I2CADDR0(b)   REG32((b) + 0x004u)
#define I2C_I2CDAT(b)     REG32((b) + 0x008u)
#define I2C_I2CSTATUS(b)  REG32((b) + 0x00Cu)
#define I2C_I2CLK(b)      REG32((b) + 0x010u)
#define I2C_I2CTOC(b)     REG32((b) + 0x014u)

#define I2C_CON_AA        (1u << 2)
#define I2C_CON_SI        (1u << 3)
#define I2C_CON_STO       (1u << 4)
#define I2C_CON_STA       (1u << 5)
#define I2C_CON_ENS1      (1u << 6)
#define I2C_CON_EI        (1u << 7)

/* UART0 (0x40050000) & UART1 (0x40150000) — JG926A host uses UART1 (P1.2/P1.3)! */
#define UART0_BASE        0x40050000u
#define UART1_BASE        0x40150000u
#define UART_DATA(b)      REG32((b) + 0x000u)
#define UART_IER(b)       REG32((b) + 0x004u)
#define UART_FCR(b)       REG32((b) + 0x008u)
#define UART_LCR(b)       REG32((b) + 0x00Cu)
#define UART_FSR(b)       REG32((b) + 0x018u)
#define UART_ISR(b)       REG32((b) + 0x01Cu)
#define UART_TOR(b)       REG32((b) + 0x020u)
#define UART_BAUD(b)      REG32((b) + 0x024u)

#define UART_FSR_ERR_MASK 0x00000071u /* BIF|FEF|PEF|RX_OVER_IF (W1C) */
#define UART_FSR_RX_EMPTY (1u << 14)
#define UART_FSR_TX_FULL  (1u << 23)
#define UART_IER_RDA      (1u << 0)

/* Cortex-M0 NVIC / SCB */
#define NVIC_ISER         REG32(0xE000E100u)
#define NVIC_ICER         REG32(0xE000E180u)
#define NVIC_IPR(n)       REG32(0xE000E400u + (n) * 4u)
#define SCB_AIRCR         REG32(0xE000ED0Cu)
#define SCB_AIRCR_SYSRESETREQ 0x05FA0004u

/* IRQ Numbers */
#define IRQ_WDT           1u
#define IRQ_TMR0          8u
#define IRQ_UART0         12u
#define IRQ_UART1         13u
#define IRQ_I2C0          18u
#define IRQ_I2C1          19u

/* Board Pins (verified from JG926A M0516LDE1 1.4.0 B3 decompilation) */
#define PIN_LED_OE_PORT     0u
#define PIN_LED_OE_BIT      0u  /* P0.0: SPI0 LED shift-register active-low OE# (held 0) */
#define PIN_LED_LATCH_PORT  1u
#define PIN_LED_LATCH_BIT   4u  /* P1.4: SPI0 LED shift-register latch (OEM 0x4680/0x4668/0x4730) */
#define PIN_GLOBAL_DIS_PORT 2u
#define PIN_GLOBAL_DIS_BIT  0u  /* P2.0: active-low Global Disable input */
#define PIN_FAULT_ALT_PORT  2u
#define PIN_FAULT_ALT_BIT   1u  /* P2.1: Fault/Alert output (low = fault) */
#define PIN_PSE_RESET_PORT  2u
#define PIN_PSE_RESET_BIT   5u  /* P2.5: PSE hardware reset (low 2 ms, high 50 ms) */
#define PIN_FEATURE_PORT    2u
#define PIN_FEATURE_BIT     6u  /* P2.6: board/budget feature strap */
#define PIN_MODE_SEL_PORT   2u
#define PIN_MODE_SEL_BIT    7u  /* P2.7: 1 = Host UART1 master, 0 = Slave I2C1 */
#define PIN_STATUS_LED_PORT 3u
#define PIN_STATUS_LED_BIT  0u  /* P3.0: status GPIO output */

#define SYSTEM_CORE_CLOCK_HZ 48000000u
#define HXT_CLOCK_HZ         12000000u
#define HOST_UART_BAUD       19200u
#define PSE_I2C_FREQ_HZ      400000u

#endif /* JG926A_M0516_REGS_H */
