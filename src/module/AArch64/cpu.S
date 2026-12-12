// AArch64 CPU control primitives.

.section .text

.global cpu_cli
cpu_cli:
    msr daifset, #0xF
    ret

.global cpu_sti
cpu_sti:
    msr daifclr, #0x2
    ret

.global cpu_halt
cpu_halt:
    wfi
    ret

.global cpu_halt_forever
cpu_halt_forever:
    msr daifset, #0xF
.Lhalt:
    wfi
    b .Lhalt

.global cpu_triple_fault
cpu_triple_fault:
    brk #0
    b cpu_halt_forever

.global cpu_pause
cpu_pause:
    yield
    ret

.global cpu_save_flags
cpu_save_flags:
    mrs x0, daif
    ret

.global cpu_restore_flags
cpu_restore_flags:
    msr daif, x0
    ret

.global cpu_reboot
cpu_reboot:
    // PSCI SYSTEM_RESET through the HVC conduit used by QEMU virt.
    movz x0, #0x0009
    movk x0, #0x8400, lsl #16
    mov x1, xzr
    hvc #0
    b cpu_halt_forever

.global cpu_shutdown
cpu_shutdown:
    // PSCI SYSTEM_OFF through the HVC conduit used by QEMU virt.
    movz x0, #0x0008
    movk x0, #0x8400, lsl #16
    mov x1, xzr
    hvc #0
    b cpu_halt_forever

.global cpu_idle_stack_top
cpu_idle_stack_top:
    adrp x0, __stack_top
    add x0, x0, :lo12:__stack_top
    ret
