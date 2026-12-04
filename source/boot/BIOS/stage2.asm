; CuKernel BIOS stage 2
; Responsibilities:
;   1. enable A20 and collect the firmware E820 map
;   2. load the flat kernel image from LBA 65
;   3. select a VBE linear framebuffer and publish it in BootInfo
;   4. build identity and higher-half page tables
;   5. enter long mode and jump to the kernel's virtual entry point
;
; Build-defined symbols:
;   KERNEL_SECTORS     number of 512-byte sectors occupied by the kernel
;   KERNEL_IMAGE_SIZE  exact byte size of the flat kernel image

BITS 16
ORG 0x8000

DEBUG_PORT          equ 0x00E9
BOOTINFO_ADDR       equ 0x00006000
MEMMAP_ADDR         equ 0x00006100
MAX_MEMMAP_ENTRIES  equ 120

PML4_ADDR           equ 0x00001000
PDPT_LOW_ADDR       equ 0x00002000
PAGE_DIRECTORY_ADDR equ 0x00003000
PDPT_HIGH_ADDR      equ 0x00004000

; VBE scratch lives in the zero-filled tail of the 32 KiB stage-2 slot, far
; above the real-mode stack. An extra page directory maps a framebuffer that
; sits outside the identity-mapped first 1 GiB.
VBE_INFO_ADDR       equ 0x0000E000
VBE_MODE_ADDR       equ 0x0000E200
VBE_PD_ADDR         equ 0x0000F000

KERNEL_LBA          equ 65
KERNEL_STAGING      equ 0x00010000
KERNEL_PHYSICAL     equ 0x00100000
KERNEL_VIRTUAL      equ 0xFFFFFFFF80100000

; Default 1.44 MiB geometry; the loader queries the firmware for the real
; values and uses these only when AH=08h fails.
FLOPPY_SECTORS       equ 18
FLOPPY_HEADS         equ 2
FLOPPY_TRACK_SECTORS equ 36

stage2_start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti

    mov [boot_drive], dl
    call serial_initialize

    mov si, debug_boot
    call debug_print
    mov al, [boot_drive]
    call debug_hex8
    call debug_newline

    mov si, message_boot
    call print

    call enable_a20
    jc a20_failure

    mov si, message_memory
    call print
    call detect_memory
    jc memory_failure

    mov si, debug_e820
    call debug_print
    mov ax, [e820_count]
    call debug_hex16
    call debug_newline

    mov si, message_kernel
    call print
    call load_kernel
    jc kernel_read_failure

    ; Best-effort VBE linear framebuffer. A failure leaves the framebuffer
    ; fields zero, so the kernel falls back to the VGA text console.
    call set_vbe_mode

    mov si, message_long_mode
    call print
    call enter_long_mode

a20_failure:
    mov si, message_a20_failure
    jmp fatal
memory_failure:
    mov si, message_memory_failure
    jmp fatal
kernel_read_failure:
    mov si, message_kernel_failure

fatal:
    call print
    cli
    .halt:
        hlt
        jmp .halt

; ---------------------------------------------------------------------------
; Real-mode helpers
; ---------------------------------------------------------------------------

serial_initialize:
    push ax
    push dx
    mov dx, 0x3F9
    xor al, al
    out dx, al
    mov dx, 0x3FB
    mov al, 0x80
    out dx, al
    mov dx, 0x3F8
    mov al, 1
    out dx, al
    mov dx, 0x3F9
    xor al, al
    out dx, al
    mov dx, 0x3FB
    mov al, 0x03
    out dx, al
    mov dx, 0x3FA
    mov al, 0xC7
    out dx, al
    mov dx, 0x3FC
    mov al, 0x0B
    out dx, al
    pop dx
    pop ax
    ret

serial_putc:
    push ax
    push dx
    mov ah, al
    mov dx, 0x3FD
    .wait:
        in al, dx
        test al, 0x20
        jz .wait
        mov al, ah
        mov dx, 0x3F8
        out dx, al
        pop dx
        pop ax
        ret

print:
    push ax
    push bx
    push si
    .next:
        lodsb
        test al, al
        jz .done
        call serial_putc
        mov ah, 0x0E
        mov bx, 0x0007
        int 0x10
        jmp .next
    .done:
        pop si
        pop bx
        pop ax
        ret

; QEMU debug console (port 0xE9). Output appears in `-debugcon file:...`.
debug_putc:
    push ax
    push dx
    mov dx, DEBUG_PORT
    out dx, al
    pop dx
    pop ax
    call serial_putc
    ret

debug_print:
    push ax
    push si
    .next:
        lodsb
        test al, al
        jz .done
        call debug_putc
        jmp .next
    .done:
        pop si
        pop ax
        ret

debug_hex8:
    push ax
    push bx
    mov ah, al
    shr al, 4
    call .nibble
    mov al, ah
    and al, 0x0F
    call .nibble
    pop bx
    pop ax
    ret
    .nibble:
        cmp al, 9
        jbe .digit
        add al, 'A' - 10
        jmp .out
    .digit:
        add al, '0'
    .out:
        call debug_putc
        ret

debug_hex16:
    push ax
    mov al, ah
    call debug_hex8
    pop ax
    call debug_hex8
    ret

debug_newline:
    push ax
    mov al, 13
    call debug_putc
    mov al, 10
    call debug_putc
    pop ax
    ret

enable_a20:
    call check_a20
    test al, al
    jnz .enabled

    mov ax, 0x2401
    int 0x15
    call check_a20
    test al, al
    jnz .enabled

    in al, 0x92
    or al, 0x02
    and al, 0xFE
    out 0x92, al
    call check_a20
    test al, al
    jnz .enabled

    stc
    ret
    .enabled:
        clc
        ret

; Return AL=1 when address line 20 is active.
check_a20:
    push ds
    push es
    push ax
    xor ax, ax
    mov ds, ax
    mov ax, 0xFFFF
    mov es, ax

    mov byte [0x0500], 0xFF
    mov byte [es:0x0510], 0x00
    cmp byte [0x0500], 0xFF
    mov al, 1
    je .done
    xor al, al
    .done:
        pop ax
        pop es
        pop ds
        ret

; Build the E820 map and publish the boot information structure.
detect_memory:
    mov di, MEMMAP_ADDR
    mov dword [e820_count], 0
    xor ebx, ebx
    xor ax, ax
    mov es, ax

    .next_entry:
        mov eax, 0xE820
        mov edx, 0x534D4150
        mov ecx, 24
        mov dword [di + 20], 1
        int 0x15
        jc .finished
        cmp eax, 0x534D4150
        jne .failed
        cmp ecx, 20
        jb .advance

        inc dword [e820_count]
        add di, 24
        cmp dword [e820_count], MAX_MEMMAP_ENTRIES
        jae .finished

    .advance:
        test ebx, ebx
        jnz .next_entry

    .finished:
        cmp dword [e820_count], 0
        je .failed

        mov dword [BOOTINFO_ADDR + 0], 0x314B7543
        mov dword [BOOTINFO_ADDR + 4], 2
        mov dword [BOOTINFO_ADDR + 8], MEMMAP_ADDR
        mov dword [BOOTINFO_ADDR + 12], 0
        mov eax, [e820_count]
        mov [BOOTINFO_ADDR + 16], eax
        xor eax, eax
        mov al, [boot_drive]
        mov [BOOTINFO_ADDR + 20], eax
        mov dword [BOOTINFO_ADDR + 24], KERNEL_PHYSICAL
        mov dword [BOOTINFO_ADDR + 28], 0
        mov dword [BOOTINFO_ADDR + 32], KERNEL_IMAGE_SIZE
        mov dword [BOOTINFO_ADDR + 36], 0
        mov dword [BOOTINFO_ADDR + 40], 0x80000000
        mov dword [BOOTINFO_ADDR + 44], 0xFFFFFFFF

        ; Version 2 framebuffer fields: the BIOS path uses legacy VGA text.
        mov dword [BOOTINFO_ADDR + 48], 0
        mov dword [BOOTINFO_ADDR + 52], 0
        mov dword [BOOTINFO_ADDR + 56], 0
        mov dword [BOOTINFO_ADDR + 60], 0
        mov dword [BOOTINFO_ADDR + 64], 0
        mov dword [BOOTINFO_ADDR + 68], 0
        mov dword [BOOTINFO_ADDR + 72], 0
        mov dword [BOOTINFO_ADDR + 76], 0
        clc
        ret

    .failed:
        stc
        ret

; Read KERNEL_SECTORS sectors from LBA 65 into 0x10000 and verify the first
; eight bytes against the signature passed by the build. Firmware may report
; success while returning bad data, so the alternate read path is tried when
; verification fails.
load_kernel:
    mov si, debug_load
    call debug_print
    cmp byte [boot_drive], 0x80
    jb .chs_first

    mov si, debug_ext
    call debug_print
    call load_kernel_extended
    jc .try_chs
    call debug_sig_result
    jnc .success

    .try_chs:
        mov si, debug_chs
        call debug_print
        call load_kernel_chs
        jc .failure
        call debug_sig_result
        jnc .success
    .failure:
        mov si, debug_fail
        call debug_print
        stc
        ret
    .success:
        mov si, debug_ok
        call debug_print
        clc
        ret

    .chs_first:
        mov si, debug_chs
        call debug_print
        call load_kernel_chs
        jc .try_extended
        call debug_sig_result
        jnc .success

    .try_extended:
        mov si, debug_ext
        call debug_print
        call load_kernel_extended
        jc .failure
        call debug_sig_result
        jnc .success
        jmp .failure

; INT 13h AH=42h path used by hard disks.
load_kernel_extended:
    mov word [dap], 16
    mov word [dap + 2], 0
    mov word [dap + 4], 0
    mov word [dap + 6], 0x1000
    mov dword [dap + 8], KERNEL_LBA
    mov dword [dap + 12], 0
    mov word [sectors_left], KERNEL_SECTORS

    .read_chunk:
        mov ax, [sectors_left]
        test ax, ax
        jz .done
        cmp ax, 16
        jbe .set_count
        mov ax, 16
    .set_count:
        mov [dap + 2], ax

        mov si, dap
        mov ah, 0x42
        mov dl, [boot_drive]
        int 0x13
        jc .failed

        mov ax, [dap + 2]
        sub [sectors_left], ax
        movzx eax, ax
        add dword [dap + 8], eax
        adc dword [dap + 12], 0
        shl ax, 5
        add word [dap + 6], ax
        jmp .read_chunk

    .done:
        clc
        ret
    .failed:
        stc
        ret

; CHS path. The geometry is queried from the firmware so El Torito emulation
; with a non-1.44 MiB geometry still maps LBAs correctly. The staging address
; is 512-byte aligned, so ES = address>>4 and BX stays zero for every sector;
; this also keeps each read inside one 64 KiB segment as it advances.
load_kernel_chs:
    call query_geometry

    xor ah, ah
    mov dl, [boot_drive]
    int 0x13
    jc .failed

    mov dword [chs_dest], KERNEL_STAGING
    mov word [chs_sectors_left], KERNEL_SECTORS
    mov dword [chs_lba], KERNEL_LBA

    .read_sector:
        mov eax, [chs_lba]
        xor edx, edx
        movzx ecx, word [floppy_track]
        div ecx
        mov ebx, eax
        mov eax, edx
        xor edx, edx
        movzx ecx, word [floppy_sectors]
        div ecx
        mov dh, al
        mov cl, dl
        inc cl
        mov ch, bl

        mov eax, [chs_dest]
        shr eax, 4
        mov es, ax
        xor bx, bx
        mov al, 1
        mov dl, [boot_drive]
        mov ah, 0x02
        int 0x13
        jc .failed

        add dword [chs_dest], 512
        inc dword [chs_lba]
        dec word [chs_sectors_left]
        jnz .read_sector

        xor ax, ax
        mov es, ax
        clc
        ret

    .failed:
        xor ax, ax
        mov es, ax
        stc
        ret

; Query INT 13h AH=08h for sectors per track and head count. Fall back to
; 1.44 MiB geometry when the firmware does not provide usable values.
query_geometry:
    mov word [floppy_sectors], FLOPPY_SECTORS
    mov word [floppy_heads], FLOPPY_HEADS
    mov word [floppy_track], FLOPPY_TRACK_SECTORS

    mov ah, 0x08
    mov dl, [boot_drive]
    int 0x13
    jc .done

    and cl, 0x3F
    movzx ax, cl
    test ax, ax
    jz .done
    mov [floppy_sectors], ax

    inc dh
    movzx ax, dh
    test ax, ax
    jz .reset_heads
    mov [floppy_heads], ax

    mov ax, [floppy_sectors]
    mul word [floppy_heads]
    test ax, ax
    jz .reset_heads
    mov [floppy_track], ax
    jmp .done

    .reset_heads:
        mov word [floppy_heads], FLOPPY_HEADS
        mov word [floppy_track], FLOPPY_TRACK_SECTORS

    .done:
        mov si, debug_geo
        call debug_print
        mov al, [floppy_sectors]
        call debug_hex8
        mov al, '/'
        call debug_putc
        mov al, [floppy_heads]
        call debug_hex8
        call debug_newline
        ret

; Compare the first eight bytes of the flat kernel with the build-time
; signature. CF=1 means the staged image is not the expected kernel.
verify_kernel:
    push es
    mov ax, KERNEL_STAGING / 16
    mov es, ax
    cmp dword [es:0], KERNEL_SIGNATURE_LOW
    jne .bad
    cmp dword [es:4], KERNEL_SIGNATURE_HIGH
    jne .bad
    pop es
    clc
    ret
    .bad:
        pop es
        stc
        ret

debug_sig_result:
    call verify_kernel
    jc .bad
    mov si, debug_sig_ok
    call debug_print
    clc
    ret
    .bad:
        mov si, debug_sig_bad
        call debug_print
        stc
        ret

; ---------------------------------------------------------------------------
; VBE linear framebuffer
; ---------------------------------------------------------------------------
; Query the VBE controller, pick a 32-bit packed-pixel mode at 1024x768,
; 800x600, or 640x480, set it with the linear-framebuffer bit, publish the
; mode geometry through BootInfo, and identity-map the framebuffer in the
; stage-2 page tables. Failure is non-fatal: the kernel keeps the VGA text
; console.
set_vbe_mode:
    pushad
    push ds
    push es
    xor ax, ax
    mov ds, ax
    mov es, ax

    mov byte [vbe_was_set], 0
    mov word [vbe_best_score], 0
    mov word [vbe_best_mode], 0xFFFF

    ; Ask for a VBE 2.0 controller information block.
    mov dword [VBE_INFO_ADDR], 0x32454256   ; "VBE2"
    mov di, VBE_INFO_ADDR
    mov ax, 0x4F00
    int 0x10
    cmp ax, 0x004F
    jne .no_controller
    cmp dword [VBE_INFO_ADDR], 0x41534556   ; "VESA"
    jne .no_signature

    ; VideoModePtr is a real-mode segment:offset far pointer.
    mov eax, [VBE_INFO_ADDR + 0x0E]
    mov [vbe_modes_offset], ax
    shr eax, 16
    mov [vbe_modes_segment], ax

.next_mode:
    mov bx, [vbe_modes_offset]
    mov ax, [vbe_modes_segment]
    push ds
    mov ds, ax
    mov si, bx
    lodsw
    pop ds
    add word [vbe_modes_offset], 2
    cmp ax, 0xFFFF
    je .choose

    mov [vbe_candidate], ax
    mov cx, ax
    xor ax, ax
    mov es, ax
    mov di, VBE_MODE_ADDR
    mov ax, 0x4F01
    int 0x10
    cmp ax, 0x004F
    jne .next_mode

    ; Supported | graphics | linear framebuffer.
    mov ax, [VBE_MODE_ADDR + 0x00]
    and ax, 0x0091
    cmp ax, 0x0091
    jne .next_mode

    ; 32 bpp, one plane, packed-pixel or direct-colour model.
    cmp byte [VBE_MODE_ADDR + 0x19], 32
    jne .next_mode
    cmp byte [VBE_MODE_ADDR + 0x18], 1
    jne .next_mode
    mov al, [VBE_MODE_ADDR + 0x1B]
    cmp al, 4
    je .model_ok
    cmp al, 6
    jne .next_mode
.model_ok:

    ; 8:8:8 colour with green in bits 8..15.
    cmp byte [VBE_MODE_ADDR + 0x1F], 8
    jne .next_mode
    cmp byte [VBE_MODE_ADDR + 0x21], 8
    jne .next_mode
    cmp byte [VBE_MODE_ADDR + 0x23], 8
    jne .next_mode
    cmp byte [VBE_MODE_ADDR + 0x22], 8
    jne .next_mode
    mov al, [VBE_MODE_ADDR + 0x20]   ; red position
    mov ah, [VBE_MODE_ADDR + 0x24]   ; blue position
    cmp al, 16
    jne .try_rgb
    cmp ah, 0
    jne .next_mode
    jmp .masks_ok
.try_rgb:
    cmp al, 0
    jne .next_mode
    cmp ah, 16
    jne .next_mode
.masks_ok:

    cmp dword [VBE_MODE_ADDR + 0x28], 0
    je .next_mode

    ; Prefer 1024x768, then 800x600, then 640x480.
    mov cx, [VBE_MODE_ADDR + 0x12]
    mov dx, [VBE_MODE_ADDR + 0x14]
    mov ax, 100
    cmp cx, 1024
    jne .check_800
    cmp dx, 768
    jne .next_mode
    mov ax, 300
    jmp .score
.check_800:
    cmp cx, 800
    jne .check_640
    cmp dx, 600
    jne .next_mode
    mov ax, 200
    jmp .score
.check_640:
    cmp cx, 640
    jne .next_mode
    cmp dx, 480
    jne .next_mode
    mov ax, 100
.score:
    cmp ax, [vbe_best_score]
    jbe .next_mode
    mov [vbe_best_score], ax
    mov ax, [vbe_candidate]
    mov [vbe_best_mode], ax
    jmp .next_mode

.choose:
    cmp word [vbe_best_mode], 0xFFFF
    je .failed

    mov cx, [vbe_best_mode]
    mov bx, cx
    or bx, 0x4000          ; request the linear framebuffer
    mov ax, 0x4F02
    int 0x10
    cmp ax, 0x004F
    jne .failed
    mov byte [vbe_was_set], 1

    ; Re-query the mode for the values the firmware actually applied.
    xor ax, ax
    mov es, ax
    mov di, VBE_MODE_ADDR
    mov ax, 0x4F01
    int 0x10
    cmp ax, 0x004F
    jne .abort

    movzx ebx, word [VBE_MODE_ADDR + 0x10]   ; bytes per scanline
    movzx ecx, word [VBE_MODE_ADDR + 0x12]   ; width
    movzx edx, word [VBE_MODE_ADDR + 0x14]   ; height
    mov eax, [VBE_MODE_ADDR + 0x28]          ; physical base
    test eax, eax
    jz .abort
    test ebx, ebx
    jz .abort
    test ecx, ecx
    jz .abort
    test edx, edx
    jz .abort
    cmp ebx, 4
    jb .abort

    mov [vbe_fb_address], eax

    ; Publish address, size, width, height, stride, and pixel format.
    mov [BOOTINFO_ADDR + 48], eax
    mov dword [BOOTINFO_ADDR + 52], 0
    mov eax, ebx
    imul eax, edx
    mov [BOOTINFO_ADDR + 56], eax
    mov dword [BOOTINFO_ADDR + 60], 0
    mov [BOOTINFO_ADDR + 64], ecx
    mov [BOOTINFO_ADDR + 68], edx
    mov eax, ebx
    shr eax, 2
    mov [BOOTINFO_ADDR + 72], eax

    ; Red at bit 16 means BGRX in memory; red at bit 0 means RGBX.
    cmp byte [VBE_MODE_ADDR + 0x20], 16
    jne .format_rgbx
    mov dword [BOOTINFO_ADDR + 76], 1
    jmp .mapped
.format_rgbx:
    mov dword [BOOTINFO_ADDR + 76], 0

.mapped:
    ; The mapping is applied after enter_long_mode rebuilds the tables.
    mov si, debug_vbe_ok
    call debug_print
    mov eax, [vbe_fb_address]
    call debug_hex32
    mov al, ' '
    call debug_putc
    mov ax, [BOOTINFO_ADDR + 64]
    call debug_hex16
    mov al, 'x'
    call debug_putc
    mov ax, [BOOTINFO_ADDR + 68]
    call debug_hex16
    call debug_newline
    jmp .return

.abort:
    ; The firmware switched modes but the geometry is unusable; restore text
    ; mode so the VGA console remains visible.
    mov ax, 0x0003
    int 0x10
    mov byte [vbe_was_set], 0
    mov dword [vbe_fb_address], 0
    mov dword [BOOTINFO_ADDR + 48], 0
    mov dword [BOOTINFO_ADDR + 52], 0
    mov dword [BOOTINFO_ADDR + 56], 0
    mov dword [BOOTINFO_ADDR + 60], 0
    mov dword [BOOTINFO_ADDR + 64], 0
    mov dword [BOOTINFO_ADDR + 68], 0
    mov dword [BOOTINFO_ADDR + 72], 0
    mov dword [BOOTINFO_ADDR + 76], 0
.no_controller:
    mov si, debug_vbe_none
    call debug_print
    call debug_hex16
    call debug_newline
    jmp .failed
.no_signature:
    mov si, debug_vbe_sig
    call debug_print
    mov eax, [VBE_INFO_ADDR]
    call debug_hex32
    call debug_newline
.failed:
    mov si, debug_vbe_fail
    call debug_print
.return:
    pop es
    pop ds
    popad
    ret

; Identity-map the VBE framebuffer with 2 MiB pages and caching disabled.
; Called once after the mode is set and again after enter_long_mode rebuilds
; the page tables. DS and ES must both be zero.
map_vbe_framebuffer:
    mov eax, [vbe_fb_address]
    test eax, eax
    jz .done

    mov ebx, eax
    shr ebx, 30
    and ebx, 3

    and eax, 0xFFE00000
    mov [vbe_map_start], eax
    mov ecx, [BOOTINFO_ADDR + 56]
    add ecx, [vbe_fb_address]
    add ecx, 0x001FFFFF
    and ecx, 0xFFE00000
    mov [vbe_map_end], ecx

    cmp ebx, 0
    jne .new_directory
    ; PDPT[0] already points at the identity page directory.
    mov edi, PAGE_DIRECTORY_ADDR
    jmp .fill_directory

.new_directory:
    mov edi, VBE_PD_ADDR
    xor eax, eax
    mov ecx, 1024
    cld
    rep stosd

    mov edi, PDPT_LOW_ADDR
    mov eax, ebx
    shl eax, 3
    add edi, eax
    mov eax, VBE_PD_ADDR
    or eax, 0x03
    mov [edi], eax
    mov dword [edi + 4], 0
    mov edi, VBE_PD_ADDR

.fill_directory:
    mov eax, [vbe_map_start]
.fill_loop:
    cmp eax, [vbe_map_end]
    jae .done
    mov edx, eax
    shr edx, 21
    and edx, 0x01FF
    shl edx, 3
    mov esi, edi
    add esi, edx
    mov ecx, eax
    or ecx, 0x9B           ; present | writable | PWT | PCD | 2 MiB
    mov [esi], ecx
    mov dword [esi + 4], 0
    add eax, 0x00200000
    jmp .fill_loop

.done:
    ret

; Print EAX as eight hex digits on the debug console.
debug_hex32:
    push eax
    push ecx
    mov ecx, 8
.next:
    rol eax, 4
    push eax
    and al, 0x0F
    cmp al, 9
    jbe .digit
    add al, 'A' - 10
    jmp .out
.digit:
    add al, '0'
.out:
    call debug_putc
    pop eax
    loop .next
    pop ecx
    pop eax
    ret

; ---------------------------------------------------------------------------
; Protected-mode and long-mode transition
; ---------------------------------------------------------------------------

enter_long_mode:
    ; VGA progress markers (row 4): a=tables start, b=tables built,
    ; c=paging enabled, d=protected mode.
    push es
    mov ax, 0xB800
    mov es, ax
    mov word [es:0x280], 0x0761
    pop es

    cli
    lgdt [gdt_pointer]

    xor eax, eax
    mov edi, PML4_ADDR
    mov ecx, 5 * 1024
    cld
    rep stosd

    ; PML4[0] and PML4[511] point at the low and high page directories.
    mov dword [PML4_ADDR + 0 * 8], PDPT_LOW_ADDR | 0x03
    mov dword [PML4_ADDR + 0 * 8 + 4], 0
    mov dword [PML4_ADDR + 511 * 8], PDPT_HIGH_ADDR | 0x03
    mov dword [PML4_ADDR + 511 * 8 + 4], 0

    ; Identity-map the first 1 GiB.
    mov dword [PDPT_LOW_ADDR + 0 * 8], PAGE_DIRECTORY_ADDR | 0x03
    mov dword [PDPT_LOW_ADDR + 0 * 8 + 4], 0

    ; Map 0xFFFFFFFF80000000.. to the same first 1 GiB.
    mov dword [PDPT_HIGH_ADDR + 510 * 8], PAGE_DIRECTORY_ADDR | 0x03
    mov dword [PDPT_HIGH_ADDR + 510 * 8 + 4], 0

    ; 512 present+writable 2 MiB pages.
    mov edi, PAGE_DIRECTORY_ADDR
    mov eax, 0x83
    mov ecx, 512
    .fill_directory:
        mov [edi], eax
        mov dword [edi + 4], 0
        add eax, 0x00200000
        add edi, 8
        loop .fill_directory

    ; Re-apply the VBE framebuffer mapping after the table rebuild.
    cmp byte [vbe_was_set], 0
    je .no_vbe_mapping
    call map_vbe_framebuffer
.no_vbe_mapping:

        push es
        mov ax, 0xB800
        mov es, ax
        mov word [es:0x284], 0x0762
        pop es

        mov eax, cr0
        or eax, 0x00000001
        mov cr0, eax
        jmp dword 0x08:protected_mode

BITS 32
protected_mode:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x7C00

    mov word [0xB8000 + 0x28C], 0x0764

    mov eax, cr4
    or eax, 0x00000020
    mov cr4, eax

    mov ecx, 0xC0000080
    rdmsr
    or eax, 0x00000100
    wrmsr

    mov eax, PML4_ADDR
    mov cr3, eax

    mov eax, cr0
    or eax, 0x80000000
    mov cr0, eax

    mov word [0xB8000 + 0x288], 0x0763
    jmp 0x18:long_mode

BITS 64
long_mode:
    mov ax, 0x20
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov rsp, 0x7C00

    ; VGA progress markers at row 5. They survive a hang and are cleared
    ; when the kernel's console initializes.
    mov r8, 0xB8320
    mov word [r8], 0x074C        ; L: long mode reached

    ; The staging buffer is below 1 MiB; the destination is identity-mapped.
    mov rsi, KERNEL_STAGING
    mov rdi, KERNEL_PHYSICAL
    mov rcx, KERNEL_IMAGE_SIZE
    cld
    rep movsb

    ; Catch a failed copy (for example, A20 not actually active) before
    ; jumping to the higher half.
    mov rax, KERNEL_PHYSICAL
    cmp dword [rax], KERNEL_SIGNATURE_LOW
    jne .copy_failed
    cmp dword [rax + 4], KERNEL_SIGNATURE_HIGH
    jne .copy_failed

    mov word [r8 + 4], 0x0743    ; C: copy verified
    mov rsi, debug_copy_ok
    call debug_print64

    mov word [r8 + 8], 0x074A    ; J: about to jump
    mov rsi, debug_jump
    call debug_print64

    mov rdi, BOOTINFO_ADDR
    mov rax, KERNEL_VIRTUAL
    jmp rax

    .copy_failed:
        mov word [r8 + 12], 0x0758   ; X: copy verification failed
        mov rsi, message_copy_failure
        call debug_print64
    .halt:
        cli
        hlt
        jmp .halt

; 64-bit-safe debug console routines. The 16-bit helpers above use 16-bit
; pushes, which are not available after the long-mode transition.
serial_putc64:
    push rax
    push rbx
    push rdx
    mov bl, al
    .wait:
        mov dx, 0x3FD
        in al, dx
        test al, 0x20
        jz .wait
        mov al, bl
        mov dx, 0x3F8
        out dx, al
        pop rdx
        pop rbx
        pop rax
        ret

debug_putc64:
    push rax
    push rdx
    mov dx, DEBUG_PORT
    out dx, al
    pop rdx
    pop rax
    jmp serial_putc64

debug_print64:
    push rax
    push rsi
    .next:
        lodsb
        test al, al
        jz .done
        call debug_putc64
        jmp .next
    .done:
        pop rsi
        pop rax
        ret

; ---------------------------------------------------------------------------
; 16-bit data
; ---------------------------------------------------------------------------

align 8
gdt_start:
    dq 0
    ; 0x08: 32-bit code, flat
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 0x9A
    db 0xCF
    db 0x00
    ; 0x10: 32-bit data, flat
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 0x92
    db 0xCF
    db 0x00
    ; 0x18: 64-bit code
    dw 0x0000
    dw 0x0000
    db 0x00
    db 0x9A
    db 0xA0
    db 0x00
    ; 0x20: 64-bit data
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 0x92
    db 0xCF
    db 0x00
gdt_end:
gdt_pointer:
    dw gdt_end - gdt_start - 1
    dd gdt_start

align 4
dap:
    db 16
    db 0
    dw 0
    dw 0
    dw 0
    dq 0

boot_drive:
    db 0

e820_count:
    dd 0

sectors_left:
    dw 0
chs_sectors_left:
    dw 0
chs_dest:
    dd 0
chs_lba:
    dd 0
floppy_sectors:
    dw FLOPPY_SECTORS
floppy_heads:
    dw FLOPPY_HEADS
floppy_track:
    dw FLOPPY_TRACK_SECTORS

vbe_modes_segment:
    dw 0
vbe_modes_offset:
    dw 0
vbe_candidate:
    dw 0
vbe_best_score:
    dw 0
vbe_best_mode:
    dw 0xFFFF
vbe_fb_address:
    dd 0
vbe_map_start:
    dd 0
vbe_map_end:
    dd 0
vbe_was_set:
    db 0

message_boot:
    db "CuKernel stage 2", 13, 10, 0
message_memory:
    db "  probing memory...", 13, 10, 0
message_kernel:
    db "  loading kernel...", 13, 10, 0
message_long_mode:
    db "  entering long mode...", 13, 10, 0
message_a20_failure:
    db "A20 gate could not be enabled", 13, 10, 0
message_memory_failure:
    db "firmware returned no usable memory map", 13, 10, 0
message_kernel_failure:
    db "kernel image read or verification failed", 13, 10, 0
message_copy_failure:
    db "kernel copy verification failed", 13, 10, 0

; QEMU debug-console traces (port 0xE9).
debug_boot:
    db "S2 drive=0x", 0
debug_e820:
    db "S2 e820=0x", 0
debug_load:
    db "S2 load ", 0
debug_ext:
    db "ext ", 0
debug_chs:
    db "chs ", 0
debug_geo:
    db "geo ", 0
debug_sig_ok:
    db "sig=ok ", 0
debug_sig_bad:
    db "sig=bad ", 0
debug_ok:
    db "OK", 13, 10, 0
debug_fail:
    db "FAIL", 13, 10, 0
debug_vbe_ok:
    db "S2 vbe=", 0
debug_vbe_fail:
    db "S2 vbe=none", 13, 10, 0
debug_vbe_none:
    db "S2 vbe status=", 0
debug_vbe_sig:
    db "S2 vbe sig=", 0
debug_copy_ok:
    db "S2 copy=ok", 13, 10, 0
debug_jump:
    db "S2 jump", 13, 10, 0
