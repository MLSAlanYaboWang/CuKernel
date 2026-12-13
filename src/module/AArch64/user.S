// EL0 entry and cooperative return path for the AArch64 CuEx loader.

.section .text

.global user_enter
user_enter:
    sub sp, sp, #96
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]

    adrp x9, g_kernel_sp
    add x9, x9, :lo12:g_kernel_sp
    mov x10, sp
    str x10, [x9]

    mrs x9, daif
    adrp x10, g_kernel_daif
    add x10, x10, :lo12:g_kernel_daif
    str x9, [x10]

    mrs x9, ttbr0_el1
    adrp x10, g_kernel_ttbr0
    add x10, x10, :lo12:g_kernel_ttbr0
    str x9, [x10]

    msr ttbr0_el1, x2
    dsb sy
    tlbi vmalle1is
    dsb sy
    isb

    msr sp_el0, x1
    msr elr_el1, x0
    msr spsr_el1, xzr
    eret

.global user_exit_to_kernel
user_exit_to_kernel:
    msr daifset, #0xF

    adrp x9, g_kernel_ttbr0
    add x9, x9, :lo12:g_kernel_ttbr0
    ldr x9, [x9]
    msr ttbr0_el1, x9
    dsb sy
    tlbi vmalle1is
    dsb sy
    isb

    adrp x9, g_kernel_sp
    add x9, x9, :lo12:g_kernel_sp
    ldr x9, [x9]
    mov sp, x9

    adrp x9, g_kernel_daif
    add x9, x9, :lo12:g_kernel_daif
    ldr x9, [x9]
    msr daif, x9

    ldp x19, x20, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x27, x28, [sp], #16
    ldp x29, x30, [sp], #16
    ret

.section .bss
.align 8
g_kernel_sp:
    .skip 8
g_kernel_daif:
    .skip 8
g_kernel_ttbr0:
    .skip 8
