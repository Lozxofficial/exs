// Program entry: the kernel leaves argc at (%rsp), then argv, envp and auxv.
.section .text
.global _start
.type _start, @function
_start:
    xor %ebp, %ebp
    mov %rsp, %rdi
    and $~15, %rsp
    call __libc_start
    ud2
.section .note.GNU-stack, "", @progbits
