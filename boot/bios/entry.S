// exs BIOS loader, stage 2: the assembly part.
//
// Stage 1 (mbr.S) jumps here, to 0x8000, in real mode with the boot drive in
// %dl. This switches to 32-bit protected mode and calls loader_main
// (main.c), which calls back into the BIOS through bios_int (a trip back
// to real mode and out again) and finally into the kernel through
// enter_kernel (on to long mode). Everything real mode touches here (this
// code, rm_regs, the GDT) has to stay below 64 KiB: it comes first in the
// image (linker.ld) and the 16-bit relocations would not link otherwise.
//
// Memory below 1 MiB: 0x0500-0x7BFF the stack, 0x7C00 stage 1, 0x8000 this
// image (code, data, then .bss with the buffers the BIOS reads into).

#define SEL_CODE32 0x08
#define SEL_DATA32 0x10
#define SEL_CODE16 0x18
#define SEL_DATA16 0x20
#define SEL_CODE64 0x28
#define STACK_TOP  0x7C00

    .section .text.entry, "ax"
    .code16
    .global _start
_start:
    cli
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $STACK_TOP, %sp
    ljmp $0, $1f
1:  mov %dl, boot_drive

    // The A20 line: most machines (and QEMU) have it on already; then the
    // BIOS, then the "fast A20" port.
    call a20_on
    jnz 2f
    mov $0x2401, %ax
    int $0x15
    call a20_on
    jnz 2f
    in $0x92, %al
    or $2, %al
    and $0xFE, %al
    out %al, $0x92
2:
    cli
    lgdtl gdt_ptr
    mov %cr0, %eax
    or $1, %eax
    mov %eax, %cr0
    ljmpl $SEL_CODE32, $pm32

// ZF clear when A20 is on: 0000:0500 and FFFF:0510 are then different bytes.
a20_on:
    push %ds
    push %es
    xor %ax, %ax
    mov %ax, %ds
    not %ax
    mov %ax, %es
    movb $0x00, 0x0500
    movb $0xFF, %es:0x0510
    cmpb $0xFF, 0x0500
    pop %es
    pop %ds
    ret

    .code32
pm32:
    mov $SEL_DATA32, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov $STACK_TOP, %esp
    mov $__bss_start, %edi
    mov $__bss_end, %ecx
    sub %edi, %ecx
    xor %eax, %eax
    cld
    rep stosb
    movzbl boot_drive, %eax
    push %eax
    call loader_main
3:  cli
    hlt
    jmp 3b

// void bios_int(int n, struct rmregs *r): BIOS interrupt n with the
// registers in *r, which then holds what the BIOS returned (and the flags).
// struct rmregs is in main.c: eax ebx ecx edx esi edi ebp (32-bit), ds es
// (16-bit), eflags (32-bit): 36 bytes.
    .global bios_int
bios_int:
    pushal
    mov 36(%esp), %eax
    movb %al, int_no
    mov 40(%esp), %esi
    mov $rm_regs, %edi
    mov $9, %ecx
    cld
    rep movsl
    mov %esp, saved_esp
    ljmpl $SEL_CODE16, $rm16

    .code16
rm16:
    mov $SEL_DATA16, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov %cr0, %eax
    and $0xFFFFFFFE, %eax
    mov %eax, %cr0
    ljmp $0, $rm_real
rm_real:
    xor %ax, %ax
    mov %ax, %ss
    mov %ax, %fs
    mov %ax, %gs
    lidtl %cs:rm_idt
    mov %cs:rm_regs + 30, %ax
    mov %ax, %es
    mov %cs:rm_regs + 28, %ax
    mov %ax, %ds
    mov %cs:rm_regs + 0, %eax
    mov %cs:rm_regs + 4, %ebx
    mov %cs:rm_regs + 8, %ecx
    mov %cs:rm_regs + 12, %edx
    mov %cs:rm_regs + 16, %esi
    mov %cs:rm_regs + 20, %edi
    mov %cs:rm_regs + 24, %ebp
    sti
    .byte 0xCD              // int $n: the number is written in by bios_int
int_no:
    .byte 0
    cli
    mov %eax, %cs:rm_regs + 0
    mov %ebx, %cs:rm_regs + 4
    mov %ecx, %cs:rm_regs + 8
    mov %edx, %cs:rm_regs + 12
    mov %esi, %cs:rm_regs + 16
    mov %edi, %cs:rm_regs + 20
    mov %ebp, %cs:rm_regs + 24
    mov %ds, %cs:rm_regs + 28
    mov %es, %cs:rm_regs + 30
    pushfl
    popl %cs:rm_regs + 32
    xor %ax, %ax
    mov %ax, %ds
    lgdtl gdt_ptr
    mov %cr0, %eax
    or $1, %eax
    mov %eax, %cr0
    ljmpl $SEL_CODE32, $pm_back

    .code32
pm_back:
    mov $SEL_DATA32, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov saved_esp, %esp
    mov $rm_regs, %esi
    mov 40(%esp), %edi
    mov $9, %ecx
    cld
    rep movsl
    popal
    ret

// void enter_kernel(uint32_t pml4, uint64_t entry, uint64_t boot_info):
// long mode with the loader's page tables (they identity map this code),
// then the kernel's entry with %rdi = boot_info, interrupts off.
    .global enter_kernel
enter_kernel:
    cli
    mov 4(%esp), %eax
    mov %eax, %cr3
    mov 8(%esp), %esi       // entry, low and high
    mov 12(%esp), %edi
    mov 16(%esp), %ebx      // boot_info, low and high
    mov 20(%esp), %ebp
    mov %cr4, %eax
    or $(1 << 5), %eax      // PAE
    mov %eax, %cr4
    mov $0xC0000080, %ecx   // EFER.LME
    rdmsr
    or $(1 << 8), %eax
    wrmsr
    mov %cr0, %eax
    or $0x80000001, %eax    // PG, PE
    mov %eax, %cr0
    ljmpl $SEL_CODE64, $lm64

    .code64
lm64:
    mov $SEL_DATA32, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov %ax, %fs
    mov %ax, %gs
    mov %esi, %esi          // the upper halves are undefined after the switch
    mov %edi, %edi
    shl $32, %rdi
    or %rsi, %rdi
    mov %rdi, %rax
    mov %ebx, %ebx
    mov %ebp, %ebp
    shl $32, %rbp
    or %rbx, %rbp
    mov %rbp, %rdi
    mov %esp, %esp
    and $-16, %rsp
    call *%rax
4:  cli
    hlt
    jmp 4b

    .section .data.entry, "aw"
    .balign 8
gdt:
    .quad 0
    .quad 0x00CF9A000000FFFF    // 0x08 32-bit code
    .quad 0x00CF92000000FFFF    // 0x10 data
    .quad 0x00009A000000FFFF    // 0x18 16-bit code
    .quad 0x000092000000FFFF    // 0x20 16-bit data
    .quad 0x00AF9A000000FFFF    // 0x28 64-bit code
gdt_end:
gdt_ptr:
    .word gdt_end - gdt - 1
    .long gdt
rm_idt:
    .word 0x3FF
    .long 0
    .balign 4
saved_esp:
    .long 0
rm_regs:
    .skip 36
    .global boot_drive
boot_drive:
    .byte 0
