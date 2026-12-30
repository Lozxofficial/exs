// int __clone(int (*fn)(void *), void *stack, int flags, void *arg,
//             int *ptid, void *tls, int *ctid)
// Starts a thread on `stack` running fn(arg), then exits it with fn's result.
// Returns the new thread's id (or -errno) in the caller.
.section .text
.global __clone
.type __clone, %function
__clone:
    and x1, x1, #~15
    stp x0, x3, [x1, #-16]!   // fn and arg on top of the new stack
    mov x8, #56               // SYS_clone(flags, stack, ptid, ctid, tls)
    mov x0, x2                // flags
    mov x2, x4                // parent_tid
    mov x4, x5                // tls
    mov x3, x6                // child_tid
    svc #0
    cbnz x0, 1f
    // the new thread: fn and arg are on top of its stack
    mov x29, #0
    mov x30, #0
    ldp x1, x0, [sp], #16
    blr x1
    mov x8, #60               // SYS_exit: this thread only
    svc #0
    brk #0
1:  ret
.section .note.GNU-stack, "", %progbits
