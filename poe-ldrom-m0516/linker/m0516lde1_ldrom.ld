/* Clean-room linker script for Nuvoton M0516LDE LDROM (4 KiB @ 0x00000000 when BS=1). */
MEMORY
{
    LDROM (rx)  : ORIGIN = 0x00000000, LENGTH = 4K
    SRAM  (rwx) : ORIGIN = 0x20000000, LENGTH = 4K
}

_estack = ORIGIN(SRAM) + LENGTH(SRAM) - 0x100; /* 0x20000F00 */

ENTRY(Reset_Handler)

SECTIONS
{
    .isr_vector :
    {
        KEEP(*(.isr_vector))
    } > LDROM

    .text :
    {
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
        _etext = .;
    } > LDROM

    _sidata = LOADADDR(.data);

    .data :
    {
        _sdata = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > SRAM AT > LDROM

    .bss :
    {
        _sbss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > SRAM

    ASSERT((_etext - ORIGIN(LDROM)) + (_edata - _sdata) <= 4096, "LDROM image exceeds 4096 bytes!")
}
