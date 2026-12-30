# Hello, world in x86-64 assembly, for exs.
#
#   as -x hello.s      assembles it into the program "hello"
#   ./hello
#
# exs uses Linux's system call numbers, so a program can talk to the kernel
# with `syscall` directly: the number in %rax, arguments in %rdi, %rsi, %rdx.

    .globl _start
    .text
_start:
    mov $1, %eax            # write(1, msg, len)
    mov $1, %edi
    lea msg(%rip), %rsi
    mov $len, %edx
    syscall

    mov $60, %eax           # exit(0)
    xor %edi, %edi
    syscall

    .section .rodata
msg:
    .ascii "Hello from x86-64 assembly on exs!\n"
    len = . - msg
