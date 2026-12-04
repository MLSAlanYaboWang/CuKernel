; CuKernel BIOS stage 1
; Loads the 64-sector stage 2 image from LBA 1 and transfers control.
; The on-disk contract is:
;   LBA 0              this sector
;   LBA 1 .. 64        stage 2 (padded, fixed size)
;   LBA 65 ..          flat kernel image (padded to 512-byte sectors)

BITS 16
ORG 0x7C00

DEBUG_PORT            equ 0x00E9
STAGE2_LBA            equ 1
STAGE2_SECTOR_COUNT   equ 64
STAGE2_SEGMENT        equ 0x0800

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti

    mov [boot_drive], dl
    mov al, '1'
    mov dx, DEBUG_PORT
    out dx, al

    ; Reset the disk system before issuing an extended read.
    xor ah, ah
    mov dl, [boot_drive]
    int 0x13
    jc disk_failure

    ; A floppy drive number (DL < 80h) means El Torito floppy emulation.
    ; Extended reads are unreliable there, so use CHS directly.
    cmp byte [boot_drive], 0x80
    jb chs_read

    ; Prefer INT 13h extensions (AH=41h, BX=55AAh) for hard disks.
    mov ah, 0x41
    mov bx, 0x55AA
    mov dl, [boot_drive]
    int 0x13
    jc chs_read
    cmp bx, 0xAA55
    jne chs_read

    mov word [dap.count], STAGE2_SECTOR_COUNT
    mov word [dap.offset], 0
    mov word [dap.segment], STAGE2_SEGMENT
    mov dword [dap.lba_low], STAGE2_LBA
    mov dword [dap.lba_high], 0

    mov si, dap
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    jnc loaded

chs_read:
    ; 1.44 MiB floppy geometry: 18 sectors/track, 2 heads.
    xor ah, ah
    mov dl, [boot_drive]
    int 0x13
    jc disk_failure

    mov ax, STAGE2_SEGMENT
    mov es, ax
    mov word [dest_offset], 0
    mov word [sectors_left], STAGE2_SECTOR_COUNT
    mov dword [current_lba], STAGE2_LBA

    .read_sector:
        mov eax, [current_lba]
        xor edx, edx
        mov ecx, 36
        div ecx
        mov ebx, eax
        mov eax, edx
        xor edx, edx
        mov ecx, 18
        div ecx
        mov dh, al
        mov cl, dl
        inc cl
        mov ch, bl
        mov bx, [dest_offset]
        mov al, 1
        mov dl, [boot_drive]
        mov ah, 0x02
        int 0x13
        jc disk_failure
        add word [dest_offset], 512
        inc dword [current_lba]
        dec word [sectors_left]
        jnz .read_sector

loaded:
    mov dl, [boot_drive]
    jmp 0x0000:STAGE2_SEGMENT * 16

disk_failure:
    mov si, message
    .put_character:
        lodsb
        test al, al
        jz .halt
        mov ah, 0x0E
        mov bx, 0x0007
        int 0x10
        jmp .put_character
    .halt:
        cli
        hlt
        jmp .halt

boot_drive:
    db 0
sectors_left:
    dw 0
dest_offset:
    dw 0
current_lba:
    dd 0

align 4
dap:
    db 16
    db 0
    .count:
        dw 0
    .offset:
        dw 0
    .segment:
        dw 0
    .lba_low:
        dd 0
    .lba_high:
        dd 0

message:
    db "CuKernel: stage 1 disk read failed", 13, 10, 0

times 510 - ($ - $$) db 0
dw 0xAA55
