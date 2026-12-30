# Data directives, sections, symbols and relocations.
    .section .rodata.str1.1,"aMS",@progbits,1
.LC0:
    .string "hello, world\n"
.LC1:
    .asciz "a\tb\\c\"d\001\x41"
    .ascii "no zero", "two"
    .data
    .p2align 3
    .globl table
    .type table, @object
    .size table, 32
table:
    .quad .LC0
    .quad .LC1 + 2
    .quad ext
    .quad table - 8
    .long 1, 2, -3, 0xffffffff
    .short 0x1234, -1
    .byte 1, 'a', 10, 0x7f, -1
    .long .LC1 - .LC0
    .long ext - .
    .quad 3f - 2f
2:  .zero 5
3:  .balign 8
    .skip 3, 0xaa
    .fill 3, 2, 0x1234
    .align 16
    .uleb128 127, 128, 624485
    .sleb128 -1, -128, 63, 64
    .double 1.5, -0.25
    .float 3.0
    .set N, 10
    .equ M, N * 4 + 2
    .long N, M, M << 2, (M - 2) / 4, M % 7, ~0, N == 10, -N
cnt = 3
    .bss
    .p2align 4
buf: .zero 64
    .lcomm lbuf, 128
    .comm common_buf, 256, 16
    .section .tdata,"awT",@progbits
    .globl tls_var
    .type tls_var, @object
tls_var: .long 42
    .section .tbss,"awT",@nobits
tls_zero: .zero 8
    .section .init_array,"aw",@init_array
    .p2align 3
    .quad g2
    .text
    .weak weakfn
    .hidden hid
    .globl hid
    .type g2, @function
g2:
hid:
    lea .LC0(%rip), %rdi
    lea table+8(%rip), %rax
    mov table(%rip), %rax
    mov ext@GOTPCREL(%rip), %rax
    mov %fs:tls_var@tpoff, %eax
    mov %fs:0, %rax
    lea tls_zero@tpoff(%rax), %rcx
    mov tls_var@gottpoff(%rip), %rax
    call weakfn
    call ext@PLT
    movabs $table, %rax
    mov $table, %eax
    movq $table, %rax
    mov table, %eax
    mov buf+4, %ecx
    push $table
    lea common_buf(%rip), %rdx
    lea lbuf(%rip), %rdx
    ret
    .size g2, .-g2
    .section .text.other,"ax",@progbits
    .globl "quoted::name(int)"
"quoted::name(int)":
    call "quoted::name(int)"
    jmp g2
    ret
    .section .note.GNU-stack,"",@progbits
