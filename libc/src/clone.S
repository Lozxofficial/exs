// int __clone(int (*fn)(void *), void *stack, int flags, void *arg,
//             int *ptid, void *tls, int *ctid)
// Starts a thread on `stack` running fn(arg), then exits it with fn's result.
// Returns the new thread's id (or -errno) in the caller.
.section .text
.global __clone
.type __clone, @function
__clone:
    and $-16, %rsi
    sub $16, %rsi
    mov %rcx, 8(%rsi)      // arg
    mov %rdi, (%rsi)       // fn
    mov %rdx, %rdi         // flags
    mov %r8, %rdx          // parent_tid
    mov %r9, %r8           // tls
    mov 8(%rsp), %r10      // child_tid
    mov $56, %eax          // SYS_clone(flags, stack, ptid, ctid, tls)
    syscall
    test %eax, %eax
    jnz 1f
    // the new thread: fn and arg are on top of its stack
    xor %ebp, %ebp
    pop %rax
    pop %rdi
    call *%rax
    mov %eax, %edi
    mov $60, %eax          // SYS_exit: this thread only
    syscall
    hlt
1:  ret
.section .note.GNU-stack, "", @progbits
