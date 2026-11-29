; A BIOS test boot sector for the exported Nutshell handoff. QEMU supplies
; the ELF's load segments. The second disk sector holds the handoff record.
bits 16
org 0x7c00

    jmp 0:start
start:
    cli
    xor ax, ax
    mov ds, ax
    mov ss, ax
    mov sp, 0x7c00

    ; Read after firmware initialization, which can overwrite low RAM.
    mov ax, 0x7000
    mov es, ax
    xor bx, bx
    mov ax, 0x0201
    mov cx, 0x0002
    xor dh, dh
    int 0x13
    jc disk_error
    cli
    xor ax, ax
    mov ds, ax

    in al, 0x92
    and al, 0xfe
    or al, 2
    out 0x92, al

    lgdt [gdt_ptr]
    mov eax, cr0
    and eax, 0x7fffffff
    or eax, 1
    mov cr0, eax
    jmp 0x08:protected

disk_error:
    mov dx, 0xf4
    mov eax, 1
    out dx, eax
    cli
    hlt
    jmp disk_error

bits 32
protected:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x7c00

    ; Four little-endian dwords at the fixed handoff address.
    push dword [0x7000c]
    popfd
    mov ebx, [0x70008]
    mov eax, [0x70004]
    jmp dword [0x70000]

align 8
gdt:
    dq 0
    dq 0x00cf9b000000ffff   ; flat 32-bit executable code
    dq 0x00cf93000000ffff   ; flat 32-bit read/write data
gdt_ptr:
    dw gdt_ptr - gdt - 1
    dd gdt

times 510 - ($ - $$) db 0
dw 0xaa55
