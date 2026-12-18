// exs BIOS boot stub for CDs (El Torito, no emulation).
//
// The BIOS loads the first 2048 bytes of the boot file (boot/exs-bios.bin on
// the ISO: this stub, padded to 2048 bytes, then stage 2) to 0x7C00 and jumps
// here with the CD's drive number in %dl. xorriso's -boot-info-table writes
// where the file is and how long it is into the table at offset 8. This reads
// the rest of the file, stage 2, to 0x8000 in 2048-byte CD sectors and jumps
// there with the drive still in %dl, the way the hard disk boot sector does.
// Reading to 0x8000 overwrites the stub's padding from 0x8000 on, so the code
// has to end before it (cdboot.ld checks).
    .code16
    .section .text
    .global _start
_start:
    jmp 1f
    .org 8
bi_pvd:     .long 0         // the boot info table, filled in by xorriso
bi_file:    .long 0         // LBA of this file (2048-byte sectors)
bi_length:  .long 0         // its length in bytes
bi_csum:    .long 0
            .fill 40, 1, 0
1:  cli
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $0x7C00, %sp
    sti
    ljmp $0, $2f
2:  mov %dl, drive

    mov $msg_hello, %si
    call puts

    // stage 2: the CD sectors after the first one
    mov bi_file, %eax
    inc %eax
    mov %eax, dap_lba
    mov bi_length, %ecx
    sub $2048, %ecx
    jbe disk_error
    add $2047, %ecx
    shr $11, %ecx            // sectors to read
read_loop:
    test %cx, %cx
    jz loaded
    mov $16, %ax             // 16 sectors (32 KiB) at a time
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
    shl $7, %ax              // sectors * 2048 / 16: paragraphs
    add %ax, dap_seg
    jmp read_loop

loaded:
    mov drive, %dl
    ljmp $0, $0x8000

disk_error:
    mov $msg_disk, %si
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
msg_hello:  .asciz "exs-boot (CD)\r\n"
msg_disk:   .asciz "exs-boot: CD read error\r\n"

    .balign 4
dap:        .byte 16, 0
dap_count:  .word 0
dap_off:    .word 0
dap_seg:    .word 0x0800
dap_lba:    .long 0, 0
