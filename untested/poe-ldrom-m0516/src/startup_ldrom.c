#include <stddef.h>
#include <stdint.h>

extern uint32_t _estack;
extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss;

void *memset(void *dst, int c, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    while (n-- > 0u) {
        *p++ = (uint8_t)c;
    }
    return dst;
}

[[noreturn]] extern int main(void);

void Default_Handler(void)
{
    while (true) {
    }
}

void BOD_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void WDT_IRQHandler(void)     __attribute__((weak, alias("Default_Handler")));
void SysTick_Handler(void)    __attribute__((weak, alias("Default_Handler")));
void UART1_IRQHandler(void)   __attribute__((weak, alias("Default_Handler")));

[[noreturn]] void Reset_Handler(void)
{
    uint32_t *src = &_sidata;
    uint32_t *dst = &_sdata;
    while (dst < &_edata) {
        *dst++ = *src++;
    }
    for (dst = &_sbss; dst < &_ebss; dst++) {
        *dst = 0u;
    }
    (void)main();
    while (true) {
    }
}

typedef void (*isr_fn_t)(void);

__attribute__((section(".isr_vector"), used))
const isr_fn_t g_vectors[48] = {
    [0]  = (isr_fn_t)&_estack,
    [1]  = Reset_Handler,
    [2]  = Default_Handler,   /* NMI */
    [3]  = Default_Handler,   /* HardFault */
    [15] = SysTick_Handler,   /* SysTick */
    [16] = BOD_IRQHandler,    /* IRQ0: Brown-Out Detector (CBODEN=0 on JG926A) */
    [17] = WDT_IRQHandler,    /* IRQ1: Watchdog Timer */
    [29] = UART1_IRQHandler,  /* IRQ13: UART1 */
};
