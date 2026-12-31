/* Clean-room linker script for Nuvoton M0516LDE1 PoE MCU (JG926A)
 * APROM: 40 KiB image window (0x00000000..0x00009FFF)
 * SRAM : 4 KiB  (0x20000000..0x20000FFF), Initial SP = 0x20000FB0 (OEM match)
 */
ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 0x00009F00
    META  (r)   : ORIGIN = 0x00009F00, LENGTH = 0x000000FE
    TRAIL (r)   : ORIGIN = 0x00009FFE, LENGTH = 0x00000002
    SRAM  (rwx) : ORIGIN = 0x20000000, LENGTH = 0x00001000
}

_estack = 0x20000FB0;

SECTIONS
{
    .isr_vector 0x00000000 : ALIGN(4)
    {
        KEEP(*(.isr_vector))
    } > FLASH

    .text : ALIGN(4)
    {
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
        _etext = .;
    } > FLASH

    _sidata = LOADADDR(.data);

    .data : ALIGN(4)
    {
        _sdata = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > SRAM AT > FLASH

    .bss (NOLOAD) : ALIGN(4)
    {
        _sbss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > SRAM

    ASSERT(_ebss <= _estack - 0x200, "SRAM overflow: insufficient stack margin")
}
