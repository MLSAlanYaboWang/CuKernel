// Warm kernel reload trampoline. The routine is copied to a scratch frame and
// called with the AAPCS64 ABI:
//   x0 = destination physical address (0x40100000)
//   x1 = source identity address (scratch frame)
//   x2 = byte count
//   x3 = new kernel entry virtual address
//   x4 = device-tree pointer handed to the new kernel
//
// The RAM below the kernel image is used by the running kernel's page tables,
// so the image is staged in frames that the frame allocator has already
// reserved. The MMU still uses the old (identity) translation tables when the
// new kernel starts; its entry clears .bss and installs fresh tables before
// touching anything that lives above the image.

.section .text, "ax"
.global reload_aarch64_enter_start
.global reload_aarch64_enter_end

reload_aarch64_enter_start:
    msr daifset, #0xf

    // Copy the payload in 16-byte blocks, then 8-byte and single-byte tails.
    mov x9, x0
    mov x10, x4
    mov x11, x2
.Lcopy16:
    cmp x11, #16
    b.lo .Lcopy8
    ldp x12, x13, [x1], #16
    stp x12, x13, [x9], #16
    sub x11, x11, #16
    b .Lcopy16
.Lcopy8:
    cmp x11, #8
    b.lo .Lcopy1
    ldr x12, [x1], #8
    str x12, [x9], #8
    sub x11, x11, #8
.Lcopy1:
    cbz x11, .Lflush
    ldrb w12, [x1], #1
    strb w12, [x9], #1
    sub x11, x11, #1
    b .Lcopy1

    // Make the freshly written code visible to the instruction side.
.Lflush:
    mov x11, x0
    bic x11, x11, #63
.Lclean:
    cmp x11, x9
    b.hs .Linvalidate
    dc civac, x11
    add x11, x11, #64
    b .Lclean
.Linvalidate:
    dsb ish
    ic ialluis
    dsb ish
    isb

    mov x0, x10
    br x3
reload_aarch64_enter_end:
