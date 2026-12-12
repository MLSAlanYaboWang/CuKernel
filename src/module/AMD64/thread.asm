; Cooperative kernel thread context switch (System V AMD64 ABI).

BITS 64

section .text

global thread_switch
thread_switch:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp
    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

extern thread_exit

global thread_start
thread_start:
    sti
    mov rdi, r12
    call r13
    call thread_exit
    cli
    .halt:
        hlt
        jmp .halt
