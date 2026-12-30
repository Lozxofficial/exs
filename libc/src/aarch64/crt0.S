// Program entry on ARM: the kernel leaves argc at [sp], then argv, envp and auxv.
.section .text
.global _start
.type _start, %function
_start:
    mov x29, #0
    mov x30, #0
    mov x0, sp
    and sp, x0, #~15
    bl __libc_start
    brk #0
.section .note.GNU-stack, "", %progbits
