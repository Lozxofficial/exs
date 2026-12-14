// exs BIOS boot sector (stage 1).
//
// The BIOS loads this sector to 0x7C00 and jumps to it with the boot drive in
// %dl. It reads stage 2 (boot/bios/stage2) from the sectors after the
// partition table, where tools/mkbios.py put it and wrote down where (the two
// fields at 0x1B0), to 0x8000 and jumps there with the drive still in %dl.
// Only the first 440 bytes are code: mkbios.py keeps the disk signature and
// partition table that are already on the disk.
    .code16
    .section .text
    .global _start
_start:
    cli
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $0x7C00, %sp
    sti
    ljmp $0, $1f
1:  test $0x80, %dl         // some BIOSes pass 0 for a USB stick booted as a hard disk
    jnz 2f
    mov $0x80, %dl
2:  mov %dl, drive

    mov $msg_hello, %si
    call puts

    // the extended (LBA) disk functions
    mov $0x41, %ah
    mov $0x55AA, %bx
    int $0x13
    jc no_lba
    cmp $0xAA55, %bx
    jne no_lba
    test $1, %cx
    jz no_lba

    // read stage 2, 32 sectors (16 KiB) at a time, to 0x0800:0000 onwards
    mov stage2_lba, %eax
    mov %eax, dap_lba
    mov stage2_sectors, %cx
read_loop:
    test %cx, %cx
    jz loaded
    mov $32, %ax
    cmp %ax, %cx
    jae 3f
    mov %cx, %ax
3:  mov %ax, dap_count
    push %cx
    push %ax
    mov $0x42, %ah
    mov drive, %dl
    mov $dap, %si
    int $0x13
    pop %ax
    pop %cx
    jc disk_error
    sub %ax, %cx
    add %ax, dap_lba
    adcw $0, dap_lba + 2
    shl $5, %ax              // sectors * 512 / 16: paragraphs
    add %ax, dap_seg
    jmp read_loop

loaded:
    mov drive, %dl
    ljmp $0, $0x8000

no_lba:
    mov $msg_no_lba, %si
    jmp die
disk_error:
    mov $msg_disk, %si
die:
    call puts
4:  cli
    hlt
    jmp 4b

puts:
    lodsb
    test %al, %al
    jz 5f
    mov $0x0E, %ah
    mov $7, %bx
    int $0x10
    jmp puts
5:  ret

drive:      .byte 0
msg_hello:  .asciz "exs-boot\r\n"
msg_no_lba: .asciz "exs-boot: no LBA disk access\r\n"
msg_disk:   .asciz "exs-boot: disk read error\r\n"

    .balign 4
dap:        .byte 16, 0
dap_count:  .word 0
dap_off:    .word 0
dap_seg:    .word 0x0800
dap_lba:    .long 0, 0       // from stage2_lba

    // where stage 2 is: written by tools/mkbios.py
    .org 0x1B0
stage2_lba:     .long 0
stage2_sectors: .word 0
    .org 0x1B8               // the disk signature and partition table follow
