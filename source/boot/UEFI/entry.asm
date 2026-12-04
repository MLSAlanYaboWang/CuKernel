; CuKernel UEFI to kernel transition.
; The UEFI loader has already populated BootInfo, copied the kernel to its
; physical load address, and built identity and higher-half page tables.
;
; void uefi_enter_kernel(u64 pml4_physical, u64 kernel_entry, u64 boot_info);
; Microsoft x64 calling convention: RCX, RDX, R8.

BITS 64

section .text
global uefi_enter_kernel

uefi_enter_kernel:
    cli
    mov cr3, rcx
    mov rdi, r8
    jmp rdx
