/*
 * CuKM v1 fixed-base module linker script (AArch64).
 *
 * The build passes --defsym=__slot_base=0x...; every section is page
 * aligned so the packer can turn each PT_LOAD into one CuSegmentRecord.
 * .text is RX, .rodata is R, .data/.bss are RW.  There are no relocations.
 */
OUTPUT_FORMAT(elf64-littleaarch64)
ENTRY(cu_module_load)

PHDRS
{
    text   PT_LOAD FLAGS(5); /* R + X */
    rodata PT_LOAD FLAGS(4); /* R     */
    data   PT_LOAD FLAGS(6); /* R + W */
    bss    PT_LOAD FLAGS(6); /* R + W */
}

SECTIONS
{
    . = __slot_base;

    .text : ALIGN(4096)
    {
        *(.text.boot)
        *(.text .text.*)
    } :text

    . = ALIGN(4096);
    .rodata : ALIGN(4096)
    {
        *(.rodata .rodata.*)
    } :rodata

    . = ALIGN(4096);
    .data : ALIGN(4096)
    {
        *(.data .data.*)
    } :data

    . = ALIGN(4096);
    .bss (NOLOAD) : ALIGN(4096)
    {
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
    } :bss

    __cukm_image_end = .;

    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.llvm_addrsig)
        *(.init_array*)
        *(.fini_array*)
    }
}
