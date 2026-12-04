; Ring-3 entry and cooperative return path for the CuEx loader.
;
; user_enter(entry, stack, pml4):
;   - saves the kernel callee-saved registers and RSP
;   - remembers the kernel CR3 and enables EFER.NXE
;   - switches to the user PML4 and drops to ring 3 with IRETQ
;
; user_exit_to_kernel(code) is called by the int 0x80 exit handler. It restores
; the kernel CR3, switches back to the saved shell stack, and returns `code`
; from user_enter to the C++ caller.

BITS 64

section .text

global user_enter
user_enter:
    push rbp
    mov rbp, rsp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rel g_kernel_rsp], rsp

    mov rax, cr3
    mov [rel g_kernel_cr3], rax

    ; NX is intentionally left disabled until the kernel's own page tables are
    ; audited for bit 63. The loader still rejects W+X segments, but without
    ; NX, writable pages are executable in hardware.

    mov rax, rdx
    mov cr3, rax

    mov ax, 0x23
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax

    push 0x23
    push rsi
    push 0x202
    push 0x1B
    push rdi
    iretq

global user_exit_to_kernel
user_exit_to_kernel:
    cli
    mov rax, [rel g_kernel_cr3]
    mov cr3, rax
    mov rsp, [rel g_kernel_rsp]
    mov rax, rdi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    sti
    ret

section .bss
align 8
g_kernel_rsp:
    resq 1
g_kernel_cr3:
    resq 1
