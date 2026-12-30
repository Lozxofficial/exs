// Exception dispatch on ARM: system calls, faults (signals for user
// programs, a panic for the kernel) and interrupts from the GIC.
#include "kernel.h"
#include "arch.h"
#include "proc/sched.h"
#include "lib/spinlock.h"

#define MAX_INTID 1020

static irq_handler_t handlers[MAX_INTID];

void syscall_dispatch(struct int_frame *f);

void exceptions_init(void) {
    // (VBAR_EL1 is set in _start, before anything can fault)
}

void irq_register_intid(uint32_t intid, irq_handler_t handler, int edge) {
    if (intid >= MAX_INTID) return;
    handlers[intid] = handler;
    gic_enable(intid, edge);
}

// ESR_EL1 exception classes
#define EC_UNKNOWN 0x00
#define EC_WFX 0x01
#define EC_FP 0x07
#define EC_ILLEGAL 0x0E
#define EC_SVC64 0x15
#define EC_SYSREG 0x18
#define EC_IABT_LOW 0x20
#define EC_IABT_CUR 0x21
#define EC_PC_ALIGN 0x22
#define EC_DABT_LOW 0x24
#define EC_DABT_CUR 0x25
#define EC_SP_ALIGN 0x26
#define EC_FP64 0x2C
#define EC_SERROR 0x2F
#define EC_BRK 0x3C

static const char *ec_name(uint32_t ec) {
    switch (ec) {
    case EC_UNKNOWN: return "undefined instruction";
    case EC_ILLEGAL: return "illegal execution state";
    case EC_SVC64: return "system call";
    case EC_SYSREG: return "system register access";
    case EC_IABT_LOW:
    case EC_IABT_CUR:
    case EC_DABT_LOW:
    case EC_DABT_CUR: return "page fault";
    case EC_PC_ALIGN: return "misaligned program counter";
    case EC_SP_ALIGN: return "misaligned stack pointer";
    case EC_FP64: return "floating point exception";
    case EC_SERROR: return "SError";
    case EC_BRK: return "breakpoint";
    default: return "CPU exception";
    }
}

static noreturn void kernel_exception(struct int_frame *f, const char *what) {
    uint64_t ttbr0, ttbr1;
    __asm__ volatile("mrs %0, ttbr0_el1; mrs %1, ttbr1_el1" : "=r"(ttbr0), "=r"(ttbr1));
    kprintf("\n*** CPU exception: %s (ESR %08lx, class 0x%02lx)\n", what, f->esr, f->esr >> 26);
    kprintf("PC=%p SP=%p PSTATE=%lx FAR=%p\n", (void *)f->pc, (void *)f->sp, f->pstate, (void *)f->far);
    kprintf("TTBR0=%lx TTBR1=%lx\n", ttbr0, ttbr1);
    for (int i = 0; i < 31; i += 4) {
        for (int j = i; j < i + 4 && j < 31; j++) kprintf("X%-2d=%016lx ", j, f->x[j]);
        kprintf("\n");
    }
    panic("unhandled %s", what);
}

// A fault in user mode becomes the signal Linux would send for it.
static void user_fault(struct int_frame *f, uint32_t ec) {
    int sig = SIGSEGV, code = 0x80; // SI_KERNEL
    uint64_t addr = f->pc;
    switch (ec) {
    case EC_IABT_LOW:
    case EC_DABT_LOW: {
        addr = f->far;
        uint32_t fsc = f->esr & 0x3F;
        // translation faults: nothing mapped (SEGV_MAPERR); permission and access flag: SEGV_ACCERR
        code = (fsc & 0x3C) == 0x04 ? 1 : 2;
        if (fsc == 0x21) sig = SIGBUS, code = 1; // alignment fault: BUS_ADRALN
        break;
    }
    case EC_PC_ALIGN:
    case EC_SP_ALIGN: sig = SIGBUS, code = 1; break;
    case EC_UNKNOWN:
    case EC_ILLEGAL:
    case EC_SYSREG: sig = SIGILL, code = 2; break; // ILL_ILLOPN
    case EC_FP64: sig = SIGFPE, code = 0; break;
    case EC_BRK: sig = SIGTRAP, code = 1; break;
    }
    signal_fault(f, sig, code, addr, ec_name(ec));
}

static void irq(struct int_frame *f) {
    for (;;) {
        uint32_t intid = gic_ack();
        if (intid >= 1020) break; // spurious: nothing (more) pending
        if (intid < MAX_INTID && handlers[intid]) handlers[intid](f);
        else kprintf("warning: unexpected interrupt %u\n", intid);
        gic_eoi(intid);
    }
}

void exception_dispatch(struct int_frame *f) {
    bool user = FRAME_IS_USER(f);
    if (f->vector == VEC_IRQ) {
        irq(f);
        sched_maybe_preempt();
        if (user) {
            proc_check_killed();
            signal_deliver(f, -1);
        }
        return;
    }
    if (f->vector != VEC_SYNC) {
        if (user && f->vector == VEC_SERROR) {
            signal_fault(f, SIGBUS, 0x80, 0, "SError");
            return;
        }
        kernel_exception(f, f->vector == VEC_FIQ ? "FIQ" : "SError");
    }
    uint32_t ec = f->esr >> 26;
    if (!user) kernel_exception(f, ec_name(ec));
    if (ec == EC_SVC64) {
        f->vector = VEC_SYSCALL;
        irq_enable();
        syscall_dispatch(f);
        irq_disable();
        return;
    }
    if (ec == EC_WFX) { // WFI/WFE trapped at EL0: just carry on
        f->pc += 4;
        return;
    }
    user_fault(f, ec);
}
