; CuKernel higher-half entry point.
; The stage-2 loader has already enabled long mode and paging. RDI points at
; the low-memory boot information block.

BITS 64

section .text.boot
global kernel_entry
extern kernel_main
extern __bss_start
extern __bss_end

kernel_entry:
    cli
    cld

    lea rsp, [rel kernel_stack_top]
    xor ebp, ebp

    ; Clear .bss before any C++ code touches static storage. Keep the boot
    ; information pointer in RSI while RDI is used by REP STOSB.
    mov rsi, rdi
    lea rdi, [rel __bss_start]
    lea rcx, [rel __bss_end]
    sub rcx, rdi
    xor eax, eax
    rep stosb
    mov rdi, rsi

    call kernel_main

    .halt:
        cli
        hlt
        jmp .halt

section .bss
align 16
kernel_stack_bottom:
    resb 32768
global kernel_stack_top
kernel_stack_top:
