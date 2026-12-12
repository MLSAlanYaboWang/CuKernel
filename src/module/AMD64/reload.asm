; Warm kernel reload trampoline. The routine is copied to a low identity page
; and called with the System V ABI:
;   rdi = destination physical address (0x100000)
;   rsi = source identity address (low-memory staged image)
;   rdx = byte count
;   rcx = new CR3
;   r8  = BootInfo physical address
;   r9  = new kernel entry virtual address
;
; The staged image lives in low memory below 1 MiB, so it is reachable after
; the CR3 switch. The reload page table is installed first: the destination
; covers the old kernel's .bss, heap, and page tables, and writing those while
; the old CR3 is still active would fault as soon as a translation is
; re-walked.

BITS 64

section .text

global reload_enter_start
global reload_enter_end
extern reload_enter_start
extern reload_enter_end

reload_enter_start:
    cli
    cld
    mov rax, rcx
    mov rbx, r9
    mov r10, r8
    mov rcx, rdx
    mov cr3, rax
    rep movsb
    mov rdi, r10
    jmp rbx
reload_enter_end:
