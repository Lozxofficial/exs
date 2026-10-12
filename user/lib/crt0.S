// Program entry: the kernel leaves argc at (%rsp), then argv, envp and auxv.
.section .text
.global _start
_start:
    xor %ebp, %ebp
    mov %rsp, %rdi
    and $~15, %rsp
    call __ulib_start
    ud2
