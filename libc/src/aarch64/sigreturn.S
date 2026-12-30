// The sa_restorer every handler installed through sigaction() returns into
// (the kernel puts it in x30): rt_sigreturn puts back the state the kernel
// saved in the signal frame, which starts at sp.
.section .text
.global __sigreturn
.type __sigreturn, %function
__sigreturn:
    mov x8, #15 // SYS_rt_sigreturn
    svc #0
    brk #0
.section .note.GNU-stack, "", %progbits
