// The sa_restorer every handler installed through sigaction() returns into:
// rt_sigreturn puts back the state the kernel saved in the signal frame.
.section .text
.global __sigreturn
.type __sigreturn, @function
__sigreturn:
    mov $15, %eax // SYS_rt_sigreturn
    syscall
    ud2
