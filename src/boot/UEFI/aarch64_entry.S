// CuKernel AArch64 UEFI transition.
//
// void aarch64_uefi_enter(u64 entry, u64 bootinfo, u64 ttbr0, u64 tcr,
//                         u64 mair);
//
// Installs the loader-built identity tables, enables the MMU/caches, moves
// BootInfo into x0, and branches to the kernel entry at 0x40100000.

.text
.global aarch64_uefi_enter
aarch64_uefi_enter:
    mov x6, x0
    msr ttbr0_el1, x2
    msr tcr_el1, x3
    msr mair_el1, x4
    dsb sy
    isb
    tlbi vmalle1
    dsb sy
    isb
    mrs x5, sctlr_el1
    mov x7, #1
    orr x5, x5, x7
    mov x7, #4
    orr x5, x5, x7
    mov x7, #0x1000
    orr x5, x5, x7
    mov x7, #0x80000
    bic x5, x5, x7
    msr sctlr_el1, x5
    isb
    mov x0, x1
    br x6
