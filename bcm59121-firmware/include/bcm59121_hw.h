/*
 * Clean-room hardware register map for Broadcom BCM59121 B0 (ARM Cortex-M0).
 * Derived solely from static analysis and live silicon validation on HPE JG926A.
 */
#ifndef BCM59121_HW_H
#define BCM59121_HW_H

#include <stdint.h>

#define BCM_REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define BCM_REG16(addr) (*(volatile uint16_t *)(uintptr_t)(addr))
#define BCM_REG8(addr)  (*(volatile uint8_t  *)(uintptr_t)(addr))

/* Memory map */
constexpr uint32_t BCM_RAMCODE_BASE = 0x00004000u;
constexpr uint32_t BCM_RAMCODE_SIZE = 0x00003E00u; /* 15,872 B */
constexpr uint32_t BCM_OTP_MIRROR   = 0x000040C0u; /* 28+ words written at boot */
constexpr uint32_t BCM_OTP_BASE     = 0x0000C000u;
constexpr uint32_t BCM_OTP_SIZE     = 0x00000200u; /* 512 B */

/* Block 0: Detection / Classification Engine (0x40000000) */
constexpr uint32_t DET_BASE         = 0x40000000u;
#define DET_PORT_CMD(p)   BCM_REG32(DET_BASE + ((uint32_t)(p) * 4u))
#define DET_MUX_CTRL      BCM_REG32(DET_BASE + 0x20u)
#define DET_RAW_SAMPLE    BCM_REG32(DET_BASE + 0x24u)

/* Block 1: Channel Timing / Classification Bank Control (0x40001000) */
constexpr uint32_t CLASS_BASE       = 0x40001000u;
#define CLASS_BANK_CTRL(b) BCM_REG32(CLASS_BASE + ((uint32_t)(b) * 4u))

/* Block 2: Per-Port Pass-FET Control & Status (0x40002000) */
constexpr uint32_t FET_BASE         = 0x40002000u;
#define FET_PORT_CTRL(p)  BCM_REG32(FET_BASE + ((uint32_t)(p) * 4u))
constexpr uint32_t FET_EN_BIT       = (1u << 0);
constexpr uint32_t FET_4PAIR_BIT    = (1u << 2);
constexpr uint32_t FET_INIT_BIT     = (1u << 6);
constexpr uint32_t FET_RAMP_DONE    = (1u << 8);

/* Block 3: Per-Port Current-Limit / ICUT Engine (0x40003000) */
constexpr uint32_t ILIM_BASE        = 0x40003000u;
#define ILIM_PORT_CTRL(p) BCM_REG32(ILIM_BASE + ((uint32_t)(p) * 4u))
#define ILIM_GLOBAL_CTRL  BCM_REG32(ILIM_BASE + 0x20u)
constexpr uint32_t ILIM_INIT_VAL    = 0x0000F080u;

/* Block 4: Per-Port Disconnect / Mode Control (0x40004000) */
constexpr uint32_t DISC_BASE        = 0x40004000u;
#define DISC_PORT_CTRL(p) BCM_REG32(DISC_BASE + ((uint32_t)(p) * 4u))

/* Block 6: Power-Bank Fast Shedding Engine (0x40006000) */
constexpr uint32_t PBANK_BASE       = 0x40006000u;
#define PBANK_CTRL        BCM_REG32(PBANK_BASE + 0x00u)
#define PBANK_SHED_LO     BCM_REG32(PBANK_BASE + 0x04u) /* ports 0..3 */
#define PBANK_SHED_HI     BCM_REG32(PBANK_BASE + 0x08u) /* ports 4..7 */
#define PBANK_STATUS      BCM_REG32(PBANK_BASE + 0x0Cu)

/* Block 7: Per-Port Fault/Event IRQ Status (0x40007000) */
constexpr uint32_t PIRQ_BASE        = 0x40007000u;
#define PIRQ_PORT_STAT(p) BCM_REG32(PIRQ_BASE + ((uint32_t)(p) * 4u))
#define PIRQ_GLOBAL_EN    BCM_REG32(PIRQ_BASE + 0x20u)
#define PIRQ_GLOBAL_CLR   BCM_REG32(PIRQ_BASE + 0x24u)

/* Block 8: BSC (I2C) Slave Controller (0x40008000) */
constexpr uint32_t BSC_BASE         = 0x40008000u;
#define BSC_ADDR          BCM_REG32(BSC_BASE + 0x00u)
#define BSC_DATA          BCM_REG32(BSC_BASE + 0x04u)
#define BSC_CON           BCM_REG32(BSC_BASE + 0x08u)
#define BSC_STAT          BCM_REG32(BSC_BASE + 0x0Cu)
#define BSC_CLK           BCM_REG32(BSC_BASE + 0x10u)
#define BSC_TOC           BCM_REG32(BSC_BASE + 0x14u)
#define BSC_CTRL          BCM_REG32(BSC_BASE + 0x20u)
#define BSC_FIFO          BCM_REG32(BSC_BASE + 0x28u)
#define BSC_IRQ_CLR       BCM_REG32(BSC_BASE + 0x200u)
#define BSC_IRQ_CTRL      BCM_REG32(BSC_BASE + 0x201u)

/* Block A: OTP / Trim Loader (0x4000A000) */
constexpr uint32_t OTP_BASE         = 0x4000A000u;
#define OTP_INDEX         BCM_REG32(OTP_BASE + 0x00u)
#define OTP_STATUS        BCM_REG32(OTP_BASE + 0x04u)
#define OTP_CMD           BCM_REG32(OTP_BASE + 0x08u)
#define OTP_DATA          BCM_REG32(OTP_BASE + 0x0Cu)
#define OTP_WR0           BCM_REG32(OTP_BASE + 0x10u)
#define OTP_TRIM_OUT      BCM_REG32(OTP_BASE + 0x14u)
#define OTP_CAL_STATUS    BCM_REG32(OTP_BASE + 0x1Cu)

/* Block B: Reset / Watchdog Controller (0x4000B000) */
constexpr uint32_t WDT_BASE         = 0x4000B000u;
#define WDT_CTRL          BCM_REG32(WDT_BASE + 0x00u)
#define WDT_TRIG          BCM_REG32(WDT_BASE + 0x08u)
#define WDT_IRQ_CLR       BCM_REG32(WDT_BASE + 0x0Cu)

/* Block C: 10-bit ADC & Thermal/Current Calibration (0x4000C000) */
constexpr uint32_t ADC_BASE         = 0x4000C000u;
#define ADC_COMP_TEMP(p)  BCM_REG32(ADC_BASE + 0x00u + ((uint32_t)(p) * 4u))
#define ADC_COMP_DIE_TEMP BCM_REG32(ADC_BASE + 0x20u)
#define ADC_COMP_V(p)     BCM_REG32(ADC_BASE + 0x24u + ((uint32_t)(p) * 4u))
#define ADC_COMP_V48      BCM_REG32(ADC_BASE + 0x44u)
#define ADC_COMP_I(p)     BCM_REG32(ADC_BASE + 0x48u + ((uint32_t)(p) * 4u))
#define ADC_RAW_TEMP(p)   BCM_REG32(ADC_BASE + 0x68u + ((uint32_t)(p) * 4u))
#define ADC_RAW_DIE_TEMP  BCM_REG32(ADC_BASE + 0x88u)
#define ADC_RAW_V(p)      BCM_REG32(ADC_BASE + 0x8Cu + ((uint32_t)(p) * 4u))
#define ADC_RAW_V48       BCM_REG32(ADC_BASE + 0xACu)
#define ADC_RAW_I(p)      BCM_REG32(ADC_BASE + 0xB0u + ((uint32_t)(p) * 4u))
#define ADC_STAT_PACK     BCM_REG32(ADC_BASE + 0xFCu)
#define ADC_TEMP_COMP     BCM_REG32(ADC_BASE + 0x100u)
#define ADC_TRIM          BCM_REG32(ADC_BASE + 0x104u)
#define ADC_OFFSET_PACK   BCM_REG32(ADC_BASE + 0x10Cu)

/* Block F: System Control, Strap Address & Reset Cause (0x4000F000) */
constexpr uint32_t SYS_BASE         = 0x4000F000u;
#define SYS_STRAPS        BCM_REG32(SYS_BASE + 0x0Cu)
#define SYS_ADDR_STRAP    BCM_REG32(SYS_BASE + 0x10u)
#define SYS_ANALOG_CFG    BCM_REG32(SYS_BASE + 0x14u)
#define SYS_RESET_CAUSE   BCM_REG32(SYS_BASE + 0x1Cu)

/* ARM Cortex-M0 SCS / NVIC / SysTick */
#define SYST_CSR          BCM_REG32(0xE000E010u)
#define SYST_RVR          BCM_REG32(0xE000E014u)
#define SYST_CVR          BCM_REG32(0xE000E018u)
#define NVIC_ISER         BCM_REG32(0xE000E100u)
#define NVIC_ICER         BCM_REG32(0xE000E180u)
#define NVIC_IPR0         BCM_REG32(0xE000E400u)
#define SCB_SHPR3         BCM_REG32(0xE000ED20u)

#endif /* BCM59121_HW_H */
