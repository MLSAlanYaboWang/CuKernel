; CPU control primitives using the System V AMD64 ABI.

BITS 64

section .text

global cpu_cli
cpu_cli:
    cli
    ret

global cpu_sti
cpu_sti:
    sti
    ret

global cpu_halt
cpu_halt:
    hlt
    ret

global cpu_halt_forever
cpu_halt_forever:
    cli
    .halt:
        hlt
        jmp .halt

global cpu_triple_fault
cpu_triple_fault:
    cli
    sub rsp, 16
    mov word [rsp], 0
    mov qword [rsp + 2], 0
    lidt [rsp]
    int3
    .halt:
        hlt
        jmp .halt

global cpu_pause
cpu_pause:
    pause
    ret

extern kernel_stack_top
global cpu_idle_stack_top
cpu_idle_stack_top:
    lea rax, [rel kernel_stack_top]
    ret

global cpu_reboot
cpu_reboot:
    ; Ask the 8042 for an output-buffer-clear before pulsing the reset line.
    mov ecx, 100000
    .wait:
        in al, 0x64
        test al, 0x02
        jz .pulse
        dec ecx
        jnz .wait
    .pulse:
        mov al, 0xFE
        out 0x64, al
        mov ecx, 100000
    .spin:
        pause
        dec ecx
        jnz .spin

    ; Some chipsets ignore the 8042 pulse. A triple fault is the portable
    ; architectural fallback and resets the machine on real hardware.
    jmp cpu_triple_fault

global cpu_shutdown
cpu_shutdown:
    cli
    ; QEMU q35 ACPI power-off port, then the older i440fx port.
    mov dx, 0x604
    mov ax, 0x2000
    out dx, ax
    mov dx, 0xB004
    mov ax, 0x2000
    out dx, ax
    jmp cpu_halt_forever

global cpu_read_cr2
cpu_read_cr2:
    mov rax, cr2
    ret

global cpu_read_cr3
cpu_read_cr3:
    mov rax, cr3
    ret

; Enables EFER.NXE when CPUID reports NX support. Returns 1 on success.
global cpu_enable_nx
cpu_enable_nx:
    push rbx
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .no_nx
    mov eax, 0x80000001
    cpuid
    test edx, 0x00100000
    jz .no_nx
    mov ecx, 0xC0000080
    rdmsr
    or eax, 0x00000800
    wrmsr
    mov eax, 1
    pop rbx
    ret
.no_nx:
    xor eax, eax
    pop rbx
    ret

global cpu_write_cr3
cpu_write_cr3:
    mov cr3, rdi
    ret

global cpu_invlpg
cpu_invlpg:
    invlpg [rdi]
    ret

global cpu_save_flags
cpu_save_flags:
    pushfq
    pop rax
    ret

global cpu_restore_flags
cpu_restore_flags:
    push rdi
    popfq
    ret
