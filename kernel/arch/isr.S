// Interrupt entry stubs. Every vector pushes (error code, vector number) so
// the common path can build a uniform struct int_frame (see arch.h).

.section .text

// Each stub is padded to 16 bytes, so stub N lives at isr_stubs + 16*N.
#define NOERR(n) .balign 16; pushq $0; pushq $n; jmp isr_common
#define ERR(n)   .balign 16; pushq $n; jmp isr_common
#define ROW(h) NOERR(0x##h##0); NOERR(0x##h##1); NOERR(0x##h##2); NOERR(0x##h##3); \
               NOERR(0x##h##4); NOERR(0x##h##5); NOERR(0x##h##6); NOERR(0x##h##7); \
               NOERR(0x##h##8); NOERR(0x##h##9); NOERR(0x##h##a); NOERR(0x##h##b); \
               NOERR(0x##h##c); NOERR(0x##h##d); NOERR(0x##h##e); NOERR(0x##h##f)

.balign 16
.global isr_stubs
isr_stubs:
// CPU exceptions; 8, 10-14, 17, 21, 29 and 30 push an error code themselves.
NOERR(0);  NOERR(1);  NOERR(2);  NOERR(3);  NOERR(4);  NOERR(5);  NOERR(6);  NOERR(7)
ERR(8);    NOERR(9);  ERR(10);   ERR(11);   ERR(12);   ERR(13);   ERR(14);   NOERR(15)
NOERR(16); ERR(17);   NOERR(18); NOERR(19); NOERR(20); ERR(21);   NOERR(22); NOERR(23)
NOERR(24); NOERR(25); NOERR(26); NOERR(27); NOERR(28); ERR(29);   ERR(30);   NOERR(31)
ROW(2); ROW(3); ROW(4); ROW(5); ROW(6); ROW(7); ROW(8); ROW(9)
ROW(a); ROW(b); ROW(c); ROW(d); ROW(e); ROW(f)

isr_common:
    cld
    testb $3, 24(%rsp) // came from user mode? (CS of the CPU frame)
    jz 1f
    swapgs
1:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    mov %rsp, %rdi
    // keep the stack 16-byte aligned for C
    mov %rsp, %rbx
    and $~15, %rsp
    call interrupt_dispatch
    mov %rbx, %rsp

// Restores a struct int_frame at %rsp and returns from the interrupt. Also the
// first stop of every new user thread and the way out of every syscall.
.global isr_exit
isr_exit:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    add $16, %rsp // vector + error code
    testb $3, 8(%rsp)
    jz 2f
    swapgs
2:
    iretq

