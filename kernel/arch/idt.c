// Interrupt descriptor table, CPU exception reporting and IRQ dispatch.
#include "kernel.h"
#include "arch.h"
#include "proc/sched.h"

#define IRQ_BASE 32

struct __attribute__((packed)) idt_entry {
    uint16_t off_lo, sel;
    uint8_t ist, flags;
    uint16_t off_mid;
    uint32_t off_hi, _r;
};

struct __attribute__((packed)) idtr {
    uint16_t limit;
    uint64_t base;
};

extern const uint8_t isr_stubs[]; // 256 stubs, 16 bytes apart (isr.S)
static struct idt_entry idt[256];
static irq_handler_t irq_handlers[16];

static const char *const exc_names[32] = {
    "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range exceeded",
    "invalid opcode", "device not available", "double fault", "coprocessor segment overrun",
    "invalid TSS", "segment not present", "stack-segment fault", "general protection fault",
    "page fault", "reserved", "x87 floating point", "alignment check", "machine check",
    "SIMD floating point", "virtualization", "control protection", "reserved", "reserved",
    "reserved", "reserved", "reserved", "reserved", "hypervisor injection", "VMM communication",
    "security", "reserved",
};

static void set_gate(int vec, uint64_t handler, uint8_t ist) {
    idt[vec] = (struct idt_entry){
        .off_lo = handler & 0xFFFF,
        .sel = SEL_KCODE,
        .ist = ist,
        .flags = 0x8E, // present, ring 0, 64-bit interrupt gate
        .off_mid = (handler >> 16) & 0xFFFF,
        .off_hi = handler >> 32,
    };
}

void idt_init(void) {
    for (int i = 0; i < 256; i++) set_gate(i, (uint64_t)(isr_stubs + 16 * i), i == 8 ? 1 : 0);
    struct idtr idtr = {sizeof(idt) - 1, (uint64_t)idt};
    __asm__ volatile("lidt %0" ::"m"(idtr));
}

void irq_register(int irq, irq_handler_t handler) {
    irq_handlers[irq] = handler;
    pic_unmask(irq);
}

static noreturn void exception(struct int_frame *f) {
    uint64_t cr2, cr3;
    __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    kprintf("\n*** CPU exception %lu (%s), error code 0x%lx\n", f->vector, exc_names[f->vector], f->error);
    kprintf("RIP=%p CS=%lx RFLAGS=%lx\n", (void *)f->rip, f->cs, f->rflags);
    kprintf("RSP=%p SS=%lx CR2=%p CR3=%p\n", (void *)f->rsp, f->ss, (void *)cr2, (void *)cr3);
    kprintf("RAX=%016lx RBX=%016lx RCX=%016lx RDX=%016lx\n", f->rax, f->rbx, f->rcx, f->rdx);
    kprintf("RSI=%016lx RDI=%016lx RBP=%016lx R8 =%016lx\n", f->rsi, f->rdi, f->rbp, f->r8);
    kprintf("R9 =%016lx R10=%016lx R11=%016lx R12=%016lx\n", f->r9, f->r10, f->r11, f->r12);
    kprintf("R13=%016lx R14=%016lx R15=%016lx\n", f->r13, f->r14, f->r15);
    panic("unhandled %s", exc_names[f->vector]);
}

void interrupt_dispatch(struct int_frame *f) {
    if (f->vector < 32) {
        if ((f->cs & 3) && f->vector != 8 && f->vector != 18) proc_fault(f, exc_names[f->vector]);
        exception(f);
    }

    if (f->vector < IRQ_BASE + 16) {
        int irq = f->vector - IRQ_BASE;
        // Spurious IRQ 7/15: the PIC raised and then withdrew the line.
        if (irq == 7 || irq == 15) {
            outb(irq == 7 ? 0x20 : 0xA0, 0x0B); // read in-service register
            uint8_t isr = inb(irq == 7 ? 0x20 : 0xA0);
            if (!(isr & 0x80)) {
                if (irq == 15) pic_eoi(2); // master still saw the cascade
                return;
            }
        }
        if (irq_handlers[irq]) irq_handlers[irq](f);
        pic_eoi(irq);
        sched_maybe_preempt();
        return;
    }
    kprintf("warning: unexpected interrupt vector %lu\n", f->vector);
}
