; Descriptor-table loading helpers.

BITS 64

section .text

global gdt_flush
gdt_flush:
    ; RDI points at a packed GdtPointer.
    lgdt [rdi]

    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Reload CS with the kernel code selector through a far return.
    push qword 0x08
    lea rax, [rel .cs_reloaded]
    push rax
    retfq
    .cs_reloaded:
        mov ax, 0x28
        ltr ax
        ret

global idt_load
idt_load:
    ; RDI points at a packed IdtPointer.
    lidt [rdi]
    ret
