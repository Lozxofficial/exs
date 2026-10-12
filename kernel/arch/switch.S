// System call entry and thread context switching.

.section .text

// SYSCALL from user mode: RCX = user RIP, R11 = user RFLAGS, interrupts off.
// Builds a struct int_frame (arch.h) on the thread's kernel stack, exactly as
// an interrupt would, so fork/exec can edit it and isr_exit can return with IRETQ.
.global syscall_entry
syscall_entry:
    swapgs
    mov %rsp, %gs:16          // cpu->user_rsp
    mov %gs:8, %rsp           // cpu->kstack_top
    pushq $0x1B               // SS  = user data
    pushq %gs:16              // RSP
    pushq %r11                // RFLAGS
    pushq $0x23               // CS  = user code
    pushq %rcx                // RIP
    pushq $0                  // error code
    pushq $0x100              // "vector" marking a syscall frame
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
    sti
    call syscall_dispatch
    cli
    jmp isr_exit

// void switch_context(uint64_t *save_rsp, uint64_t load_rsp)
// Saves callee-saved registers and RFLAGS on the current stack, stores the
// stack pointer, then resumes whatever was saved on the other stack.
.global switch_context
switch_context:
    pushfq
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    mov %rsp, (%rdi)
    mov %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    popfq
    ret

// First code run by a new kernel thread: r12 = function, r13 = argument.
.global kthread_trampoline
kthread_trampoline:
    sti
    mov %r13, %rdi
    call *%r12
    call thread_exit
    ud2
