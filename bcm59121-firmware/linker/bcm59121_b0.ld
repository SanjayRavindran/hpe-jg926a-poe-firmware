/*
 * Clean-room linker script for Broadcom BCM59121 B0 embedded Cortex-M0
 * RAM firmware window: 0x00004000..0x00007DFF (15,872 B = 0x3E00)
 * Padding + BE16 CRC-16/BUYPASS trailer appended externally to 16,384 B (0x4000).
 * Runtime SRAM: 0x00008000..0x00008FFF (4,096 B).
 */

MEMORY
{
    RAMCODE (rx)  : ORIGIN = 0x00004000, LENGTH = 0x3E00
    SRAM    (rwx) : ORIGIN = 0x00008000, LENGTH = 0x1000
}

ENTRY(Reset_Handler)

_estack = 0x00008FC0;

SECTIONS
{
    .isr_vector 0x00004000 : ALIGN(4)
    {
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } > RAMCODE

    /* Reserve 0x40C0..0x4137 for OTP trim mirror populated at runtime by 0x488C */
    .otp_mirror 0x000040C0 (NOLOAD) : ALIGN(4)
    {
        _otp_mirror_start = .;
        KEEP(*(.otp_mirror))
        . = 0x00004138 - 0x000040C0;
        _otp_mirror_end = .;
    } > RAMCODE

    .text 0x00004138 : ALIGN(4)
    {
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
        _etext = .;
    } > RAMCODE

    .data : ALIGN(4)
    {
        _sdata = .;
        *(.data .data.*)
        . = ALIGN(4);
        _edata = .;
    } > SRAM AT > RAMCODE
    _sidata = LOADADDR(.data);

    _image_end = _sidata + SIZEOF(.data);
    ASSERT((_image_end - 0x00004000) <= 0x3E00, "BCM59121 B0 image exceeds 15,872 B limit")

    .bss (NOLOAD) : ALIGN(4)
    {
        _sbss = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > SRAM

    ASSERT(_ebss <= (_estack - 0x200), "SRAM overflow: less than 512 B stack headroom")

    /DISCARD/ :
    {
        *(.comment)
        *(.ARM.attributes)
        *(.ARM.exidx*)
        *(.note*)
    }
}
