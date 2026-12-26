/*
 * Clean-room ARM Cortex-M0 startup & 31-entry vector table for BCM59121 B0.
 */
#include <stddef.h>
#include <stdint.h>

extern uint32_t _estack;
extern uint32_t _sidata;
extern uint32_t _sdata;
extern uint32_t _edata;
extern uint32_t _sbss;
extern uint32_t _ebss;

extern int main(void);

void Reset_Handler(void);
void Default_Handler(void);

void NMI_Handler(void)         __attribute__((weak, alias("IRQ1_PBank_Handler")));
void HardFault_Handler(void)   __attribute__((weak, alias("Default_Handler")));
void SVC_Handler(void)         __attribute__((weak, alias("Default_Handler")));
void PendSV_Handler(void)      __attribute__((weak, alias("Default_Handler")));
void SysTick_Handler(void)     __attribute__((weak, alias("Default_Handler")));
void IRQ0_BSC_Handler(void)    __attribute__((weak, alias("Default_Handler")));
void IRQ1_PBank_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void IRQ2_ADC_Handler(void)    __attribute__((weak, alias("Default_Handler")));
void IRQ3_Port0_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void IRQ4_Port1_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void IRQ5_Port2_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void IRQ6_Port3_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void IRQ7_Port4_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void IRQ8_Port5_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void IRQ9_Port6_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void IRQ10_Port7_Handler(void) __attribute__((weak, alias("Default_Handler")));
void IRQ11_WDT_Handler(void)   __attribute__((weak, alias("Default_Handler")));

/* Freestanding memset required by GCC -Os */
void *memset(void *dst, int val, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    const uint8_t b = (uint8_t)val;
    for (size_t i = 0u; i < n; ++i) {
        p[i] = b;
    }
    return dst;
}

__attribute__((section(".isr_vector"), used))
const uint32_t g_isr_vector[31] = {
    (uint32_t)(uintptr_t)&_estack,
    (uint32_t)(uintptr_t)Reset_Handler,
    (uint32_t)(uintptr_t)NMI_Handler,
    (uint32_t)(uintptr_t)HardFault_Handler,
    0u, 0u, 0u, 0u, 0u, 0u, 0u,
    (uint32_t)(uintptr_t)SVC_Handler,
    0u, 0u,
    (uint32_t)(uintptr_t)PendSV_Handler,
    (uint32_t)(uintptr_t)SysTick_Handler,
    (uint32_t)(uintptr_t)IRQ0_BSC_Handler,
    (uint32_t)(uintptr_t)IRQ1_PBank_Handler,
    (uint32_t)(uintptr_t)IRQ2_ADC_Handler,
    (uint32_t)(uintptr_t)IRQ3_Port0_Handler,
    (uint32_t)(uintptr_t)IRQ4_Port1_Handler,
    (uint32_t)(uintptr_t)IRQ5_Port2_Handler,
    (uint32_t)(uintptr_t)IRQ6_Port3_Handler,
    (uint32_t)(uintptr_t)IRQ7_Port4_Handler,
    (uint32_t)(uintptr_t)IRQ8_Port5_Handler,
    (uint32_t)(uintptr_t)IRQ9_Port6_Handler,
    (uint32_t)(uintptr_t)IRQ10_Port7_Handler,
    (uint32_t)(uintptr_t)IRQ11_WDT_Handler,
    (uint32_t)(uintptr_t)Default_Handler,
    (uint32_t)(uintptr_t)Default_Handler,
    (uint32_t)(uintptr_t)Default_Handler,
};

/* Reserve 0x40C0..0x4137 for OTP trim mirror written at boot */
__attribute__((section(".otp_mirror"), used))
uint32_t g_otp_mirror[30];

void Default_Handler(void)
{
    for (;;) {
        __asm__ volatile ("nop");
    }
}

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
    (void)main();
    for (;;) {
        __asm__ volatile ("wfi");
    }
}
