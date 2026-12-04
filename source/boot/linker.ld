OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kernel_entry)

KERNEL_PHYSICAL = 0x0000000000100000;
KERNEL_VIRTUAL  = 0xFFFFFFFF80100000;

SECTIONS
{
    . = KERNEL_VIRTUAL;
    __kernel_image_start = .;
    __kernel_virtual_base = KERNEL_VIRTUAL;
    __kernel_physical_base = KERNEL_PHYSICAL;

    .image : AT(KERNEL_PHYSICAL)
    {
        KEEP(*(.text.boot))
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
    }
}
