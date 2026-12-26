#include <stdint.h>
#include "m0516_regs.h"

extern uint32_t _estack;
extern uint32_t _sidata;
extern uint32_t _sdata;
extern uint32_t _edata;
extern uint32_t _sbss;
extern uint32_t _ebss;

extern int main(void);

void Reset_Handler(void);
void Default_Handler(void);

void NMI_Handler(void)         __attribute__((weak, alias("Default_Handler")));
void HardFault_Handler(void)   __attribute__((weak, alias("Default_Handler")));
void SVC_Handler(void)         __attribute__((weak, alias("Default_Handler")));
void PendSV_Handler(void)      __attribute__((weak, alias("Default_Handler")));
void SysTick_Handler(void)     __attribute__((weak, alias("Default_Handler")));
void BOD_IRQHandler(void)      __attribute__((weak, alias("Default_Handler")));
void WDT_IRQHandler(void)      __attribute__((weak, alias("Default_Handler")));
void EINT0_IRQHandler(void)    __attribute__((weak, alias("Default_Handler")));
void EINT1_IRQHandler(void)    __attribute__((weak, alias("Default_Handler")));
void GPIOP0P1_IRQHandler(void) __attribute__((weak, alias("Default_Handler")));
void GPIOP2P3P4_IRQHandler(void) __attribute__((weak, alias("Default_Handler")));
void PWMA_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void PWMB_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void TMR0_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void TMR1_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void TMR2_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void TMR3_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void UART0_IRQHandler(void)    __attribute__((weak, alias("Default_Handler")));
void UART1_IRQHandler(void)    __attribute__((weak, alias("Default_Handler")));
void SPI0_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void SPI1_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void I2C0_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void I2C1_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void ACMP0_IRQHandler(void)    __attribute__((weak, alias("Default_Handler")));
void ACMP1_IRQHandler(void)    __attribute__((weak, alias("Default_Handler")));
void PWRWU_IRQHandler(void)    __attribute__((weak, alias("Default_Handler")));
void ADC_IRQHandler(void)      __attribute__((weak, alias("Default_Handler")));
void RTC_IRQHandler(void)      __attribute__((weak, alias("Default_Handler")));

typedef void (*isr_fn_t)(void);

__attribute__((section(".isr_vector"), used))
const isr_fn_t g_isr_vector[48] = {
    (isr_fn_t)&_estack,
    Reset_Handler,
    NMI_Handler,
    HardFault_Handler,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    SVC_Handler,
    nullptr, nullptr,
    PendSV_Handler,
    SysTick_Handler,
    /* IRQ 0..31 */
    BOD_IRQHandler,
    WDT_IRQHandler,
    EINT0_IRQHandler,
    EINT1_IRQHandler,
    GPIOP0P1_IRQHandler,
    GPIOP2P3P4_IRQHandler,
    PWMA_IRQHandler,
    PWMB_IRQHandler,
    TMR0_IRQHandler,
    TMR1_IRQHandler,
    TMR2_IRQHandler,
    TMR3_IRQHandler,
    UART0_IRQHandler,
    UART1_IRQHandler,
    SPI0_IRQHandler,
    SPI1_IRQHandler,
    Default_Handler,
    Default_Handler,
    I2C0_IRQHandler,
    I2C1_IRQHandler,
    Default_Handler,
    Default_Handler,
    Default_Handler,
    Default_Handler,
    Default_Handler,
    ACMP0_IRQHandler,
    ACMP1_IRQHandler,
    Default_Handler,
    PWRWU_IRQHandler,
    ADC_IRQHandler,
    Default_Handler,
    RTC_IRQHandler,
};

void Reset_Handler(void)
{
    uint32_t *src = &_sidata;
    uint32_t *dst = &_sdata;

    while (dst < &_edata) {
        *dst++ = *src++;
    }
    dst = &_sbss;
    while (dst < &_ebss) {
        *dst++ = 0u;
    }

    /* Match OEM Reset_Handler: disable NMI mux reset and lock GCR */
    SYS_UNLOCK();
    INT_NMI_SEL = 0x1Fu;
    SYS_LOCK();

    (void)main();
    for (;;) {
        __asm volatile ("wfi");
    }
}

void Default_Handler(void)
{
    for (;;) {
        __asm volatile ("nop");
    }
}

void *memset(void *dst, int c, unsigned int n)
{
    uint8_t *p = (uint8_t *)dst;
    while (n--) {
        *p++ = (uint8_t)c;
    }
    return dst;
}

void *memcpy(void *dst, const void *src, unsigned int n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) {
        *d++ = *s++;
    }
    return dst;
}
