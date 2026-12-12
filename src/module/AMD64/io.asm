; x86-64 port I/O primitives using the System V AMD64 ABI.

BITS 64

section .text

global io_inb
io_inb:
    mov dx, di
    in al, dx
    movzx eax, al
    ret

global io_inw
io_inw:
    mov dx, di
    in ax, dx
    movzx eax, ax
    ret

global io_inl
io_inl:
    mov dx, di
    in eax, dx
    ret

global io_outb
io_outb:
    mov dx, di
    mov al, sil
    out dx, al
    ret

global io_outw
io_outw:
    mov dx, di
    mov ax, si
    out dx, ax
    ret

global io_outl
io_outl:
    mov dx, di
    mov eax, esi
    out dx, eax
    ret

global io_wait
io_wait:
    xor al, al
    mov dx, 0x0080
    out dx, al
    ret
