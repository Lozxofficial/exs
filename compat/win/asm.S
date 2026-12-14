// exwin's assembly: switching to the program's stack, and msvcrt's
// setjmp/longjmp, which save Windows' callee-saved registers.

.text

// int call_on_stack(void *fn, void *stack_top): calls fn() (Microsoft x64
// convention, no arguments) on the given stack, with the 32 bytes of shadow
// space Windows code may use above its return address.
.global call_on_stack
call_on_stack:
    push %rbp
    mov %rsp, %rbp
    and $-16, %rsi
    mov %rsi, %rsp
    sub $32, %rsp
    call *%rdi
    mov %rbp, %rsp
    pop %rbp
    ret

// msvcrt's jmp_buf (_JUMP_BUFFER): Frame, Rbx, Rsp, Rbp, Rsi, Rdi, R12-R15,
// Rip, MxCsr/FpCsr, Spare, Xmm6-Xmm15. Called with the Microsoft convention:
// rcx = the buffer (rdx = frame, ignored).
.global w_setjmp
w_setjmp:
    mov %rdx, 0x00(%rcx)
    mov %rbx, 0x08(%rcx)
    lea 8(%rsp), %rax
    mov %rax, 0x10(%rcx)
    mov %rbp, 0x18(%rcx)
    mov %rsi, 0x20(%rcx)
    mov %rdi, 0x28(%rcx)
    mov %r12, 0x30(%rcx)
    mov %r13, 0x38(%rcx)
    mov %r14, 0x40(%rcx)
    mov %r15, 0x48(%rcx)
    mov (%rsp), %rax
    mov %rax, 0x50(%rcx)
    stmxcsr 0x58(%rcx)
    fnstcw 0x5C(%rcx)
    movdqu %xmm6, 0x60(%rcx)
    movdqu %xmm7, 0x70(%rcx)
    movdqu %xmm8, 0x80(%rcx)
    movdqu %xmm9, 0x90(%rcx)
    movdqu %xmm10, 0xA0(%rcx)
    movdqu %xmm11, 0xB0(%rcx)
    movdqu %xmm12, 0xC0(%rcx)
    movdqu %xmm13, 0xD0(%rcx)
    movdqu %xmm14, 0xE0(%rcx)
    movdqu %xmm15, 0xF0(%rcx)
    xor %eax, %eax
    ret

// void longjmp(jmp_buf, int value): rcx = buffer, edx = value (0 becomes 1)
.global w_longjmp
w_longjmp:
    mov %edx, %eax
    test %eax, %eax
    jnz 1f
    inc %eax
1:
    mov 0x08(%rcx), %rbx
    mov 0x18(%rcx), %rbp
    mov 0x20(%rcx), %rsi
    mov 0x28(%rcx), %rdi
    mov 0x30(%rcx), %r12
    mov 0x38(%rcx), %r13
    mov 0x40(%rcx), %r14
    mov 0x48(%rcx), %r15
    ldmxcsr 0x58(%rcx)
    fldcw 0x5C(%rcx)
    movdqu 0x60(%rcx), %xmm6
    movdqu 0x70(%rcx), %xmm7
    movdqu 0x80(%rcx), %xmm8
    movdqu 0x90(%rcx), %xmm9
    movdqu 0xA0(%rcx), %xmm10
    movdqu 0xB0(%rcx), %xmm11
    movdqu 0xC0(%rcx), %xmm12
    movdqu 0xD0(%rcx), %xmm13
    movdqu 0xE0(%rcx), %xmm14
    movdqu 0xF0(%rcx), %xmm15
    mov 0x10(%rcx), %rsp
    jmp *0x50(%rcx)

.section .note.GNU-stack,"",@progbits
