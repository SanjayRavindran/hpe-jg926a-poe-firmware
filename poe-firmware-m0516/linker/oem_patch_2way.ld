ENTRY(oem_patch_entry)
SECTIONS
{
    .text 0x00008A80 : {
        KEEP(*(.text.entry))
        *(.text*)
        *(.rodata*)
    }
    /DISCARD/ : { *(.comment) *(.ARM.attributes) *(.note*) }
}
