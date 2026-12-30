// Kernel entry, exception vectors, context switching and FP/SIMD state on ARM.

// struct int_frame (arch/aarch64/arch.h)
#define F_SP 248
#define F_PC 256
#define F_PSTATE 264
#define F_ESR 272
#define F_FAR 280
#define F_VECTOR 288
#define F_ORIG_X0 296
#define F_SIZE 304

.section .text

// The loader branches here with x0 = struct boot_info *, the MMU on (TTBR1
// mapping the kernel and the direct map), interrupts masked, at EL1.
.global _start
_start:
    msr daifset, #0xf
    msr spsel, #1
    adrp x1, boot_stack_top
    add x1, x1, :lo12:boot_stack_top
    mov sp, x1
    mov x29, #0
    mov x30, #0
    adrp x1, vectors
    add x1, x1, :lo12:vectors
    msr vbar_el1, x1
    isb
    bl kmain
1:  wfi
    b 1b

// --- exception vectors -------------------------------------------------------

// Saves a struct int_frame on the kernel stack and calls exception_dispatch.
.macro ENTRY vec, from_user
    .balign 0x80
    sub sp, sp, #F_SIZE
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x9, [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    b save_\vec\()_\from_user
.endm

.macro SAVE_REST vec, from_user
save_\vec\()_\from_user:
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]
    str x30, [sp, #240]
.if \from_user
    mrs x1, sp_el0
.else
    add x1, sp, #F_SIZE
.endif
    mrs x2, elr_el1
    mrs x3, spsr_el1
    stp x1, x2, [sp, #F_SP]
    str x3, [sp, #F_PSTATE]
    mrs x1, esr_el1
    mrs x2, far_el1
    stp x1, x2, [sp, #F_ESR]
    mov x1, #\vec
    str x1, [sp, #F_VECTOR]
    str x0, [sp, #F_ORIG_X0]
    mov x29, #0
    mov x0, sp
    bl exception_dispatch
    b isr_exit
.endm

.balign 0x800
.global vectors
vectors:
    // current EL with SP_EL0 (never used: the kernel runs on SP_EL1)
    ENTRY 0, 0
    ENTRY 1, 0
    ENTRY 2, 0
    ENTRY 3, 0
    // current EL with SP_ELx: the kernel itself
    ENTRY 0, 0
    ENTRY 1, 0
    ENTRY 2, 0
    ENTRY 3, 0
    // lower EL, AArch64: user programs
    ENTRY 0, 1
    ENTRY 1, 1
    ENTRY 2, 1
    ENTRY 3, 1
    // lower EL, AArch32 (not supported: treated as from user)
    ENTRY 0, 1
    ENTRY 1, 1
    ENTRY 2, 1
    ENTRY 3, 1

SAVE_REST 0, 0
SAVE_REST 1, 0
SAVE_REST 2, 0
SAVE_REST 3, 0
SAVE_REST 0, 1
SAVE_REST 1, 1
SAVE_REST 2, 1
SAVE_REST 3, 1

// Restores the struct int_frame at sp and returns from the exception. Also
// the first stop of every new user thread and the way out of every syscall.
// Interrupts must be masked.
.global isr_exit
isr_exit:
    ldp x1, x2, [sp, #F_SP]
    ldr x3, [sp, #F_PSTATE]
    msr elr_el1, x2
    msr spsr_el1, x3
    and x3, x3, #0xf
    cbnz x3, 1f        // back to EL1: SP_EL0 is not ours to change
    msr sp_el0, x1
1:  ldp x0, x1, [sp, #0]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x19, [sp, #144]
    ldp x20, x21, [sp, #160]
    ldp x22, x23, [sp, #176]
    ldp x24, x25, [sp, #192]
    ldp x26, x27, [sp, #208]
    ldp x28, x29, [sp, #224]
    ldr x30, [sp, #240]
    add sp, sp, #F_SIZE
    eret

// --- threads -----------------------------------------------------------------

// void switch_context(uint64_t *save_sp, uint64_t load_sp)
// Saves x19-x30 and DAIF on the current stack, stores the stack pointer,
// then resumes whatever was saved on the other stack (see push_switch_frame).
.global switch_context
switch_context:
    mrs x9, daif
    sub sp, sp, #112
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    str x9, [sp, #96]
    mov x10, sp
    str x10, [x0]
    mov sp, x1
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldr x9, [sp, #96]
    add sp, sp, #112
    msr daif, x9
    ret

// First code run by a new kernel thread: x19 = function, x20 = argument.
.global kthread_trampoline
kthread_trampoline:
    msr daifclr, #2
    mov x0, x20
    blr x19
    bl thread_exit
    brk #0

// --- FP/SIMD state: q0-q31, then FPSR and FPCR -------------------------------
// (the kernel is built without FP/SIMD; these two functions are the exception)
.arch_extension fp
.arch_extension simd

.global fpu_save
fpu_save:
    stp q0, q1, [x0, #0]
    stp q2, q3, [x0, #32]
    stp q4, q5, [x0, #64]
    stp q6, q7, [x0, #96]
    stp q8, q9, [x0, #128]
    stp q10, q11, [x0, #160]
    stp q12, q13, [x0, #192]
    stp q14, q15, [x0, #224]
    stp q16, q17, [x0, #256]
    stp q18, q19, [x0, #288]
    stp q20, q21, [x0, #320]
    stp q22, q23, [x0, #352]
    stp q24, q25, [x0, #384]
    stp q26, q27, [x0, #416]
    stp q28, q29, [x0, #448]
    stp q30, q31, [x0, #480]
    mrs x1, fpsr
    mrs x2, fpcr
    add x0, x0, #512
    stp x1, x2, [x0]
    ret

.global fpu_restore
fpu_restore:
    ldp q0, q1, [x0, #0]
    ldp q2, q3, [x0, #32]
    ldp q4, q5, [x0, #64]
    ldp q6, q7, [x0, #96]
    ldp q8, q9, [x0, #128]
    ldp q10, q11, [x0, #160]
    ldp q12, q13, [x0, #192]
    ldp q14, q15, [x0, #224]
    ldp q16, q17, [x0, #256]
    ldp q18, q19, [x0, #288]
    ldp q20, q21, [x0, #320]
    ldp q22, q23, [x0, #352]
    ldp q24, q25, [x0, #384]
    ldp q26, q27, [x0, #416]
    ldp q28, q29, [x0, #448]
    ldp q30, q31, [x0, #480]
    add x0, x0, #512
    ldp x1, x2, [x0]
    msr fpsr, x1
    msr fpcr, x2
    ret

.section .bss
.balign 16
boot_stack:
    .skip 65536
boot_stack_top:
