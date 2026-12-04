OUTPUT_FORMAT(elf64-littleaarch64)
ENTRY(_start)

KERNEL_PHYSICAL = 0x0000000040100000;

SECTIONS
{
    . = KERNEL_PHYSICAL;
    __kernel_image_start = .;
    __kernel_virtual_base = KERNEL_PHYSICAL;
    __kernel_physical_base = KERNEL_PHYSICAL;

    .image : AT(KERNEL_PHYSICAL)
    {
        KEEP(*(.text.boot))
        . = ALIGN(2048);
        KEEP(*(.vectors))
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.data .data.*)
    }

    . = ALIGN(4096);
    __kernel_image_end = .;

    __bss_start = .;
    .bss (NOLOAD) :
    {
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
    }
    __bss_end = .;
    __kernel_end = .;

    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.llvm_addrsig)
        *(.ARM.exidx*)
        *(.ARM.attributes)
    }
}
