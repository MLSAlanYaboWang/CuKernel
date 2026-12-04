// CuKernel AArch64 entry point.
// QEMU loads the ELF at its physical address and passes the device tree in x0.
// The early C++ code installs the MMU and returns a cu::BootInfo pointer.

.section .text.boot, "ax"
.global _start
.type _start, %function

_start:
    // Keep the device tree pointer across .bss clearing.
    mov x19, x0

    adrp x1, __bss_start
    add x1, x1, :lo12:__bss_start
    adrp x2, __bss_end
    add x2, x2, :lo12:__bss_end
.Lzero_bss:
    cmp x1, x2
    b.hs .Lbss_done
    str xzr, [x1], #8
    b .Lzero_bss
.Lbss_done:
    adrp x1, __stack_top
    add x1, x1, :lo12:__stack_top
    mov sp, x1

    mov x0, x19
    bl aarch64_early_main

    bl kernel_main

.Lhalt:
    wfi
    b .Lhalt

.size _start, .-_start

.section .bss.stack, "aw", %nobits
.balign 16
.global __stack_bottom
__stack_bottom:
    .skip 0x8000
.global __stack_top
__stack_top:
