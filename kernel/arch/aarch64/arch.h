// 64-bit ARM (AArch64) CPU and platform interfaces; included by kernel/arch.h.
//
// The kernel runs at EL1 and user programs at EL0. Exceptions land in
// arch/aarch64/vectors.S, which saves a struct int_frame on the thread's
// kernel stack; system calls are SVC #0 with the number in x8, arguments in
// x0-x5 and the result in x0 (the same numbers as on x86_64: exs has one
// system call table).
#pragma once
#include <stdint.h>

struct int_frame {
    uint64_t x[31];   // x0-x30 (x30 is the link register)
    uint64_t sp;      // SP_EL0: the user stack pointer
    uint64_t pc;      // ELR_EL1: where the exception returns to
    uint64_t pstate;  // SPSR_EL1
    uint64_t esr;     // ESR_EL1: why the exception was taken
    uint64_t far;     // FAR_EL1: the faulting address, for aborts
    uint64_t vector;  // which vector entry (VEC_*), 0x100 for a system call
    uint64_t orig_x0; // x0 as the system call got it (x0 is also the result), for restarts
};
_Static_assert(sizeof(struct int_frame) == 38 * 8, "int_frame layout (vectors.S)");

#define VEC_SYNC 0
#define VEC_IRQ 1
#define VEC_FIQ 2
#define VEC_SERROR 3
#define VEC_SYSCALL 0x100

#define PSTATE_EL0 0x0            // EL0t, interrupts unmasked
#define PSTATE_MODE_MASK 0xF

#define FRAME_PC(f) ((f)->pc)
#define FRAME_SP(f) ((f)->sp)
#define FRAME_RET(f) ((f)->x[0])
#define FRAME_SYSNR(f) ((f)->x[8])
#define FRAME_ARG(f, n) ((f)->x[n])
#define FRAME_IS_USER(f) (((f)->pstate & PSTATE_MODE_MASK) == 0)

static inline void frame_init_user(struct int_frame *f, uint64_t entry, uint64_t sp) {
    f->pc = entry;
    f->sp = sp;
    f->pstate = PSTATE_EL0;
}
static inline void frame_restart_syscall(struct int_frame *f, int64_t nr) {
    f->x[0] = f->orig_x0;
    f->x[8] = nr;
    f->pc -= 4; // SVC is 4 bytes
}

// q0-q31, FPSR and FPCR (fpsimd.S)
#define FPU_STATE_SIZE 528
void fpu_save(uint8_t *area);
void fpu_restore(const uint8_t *area);

// PCI I/O space: on ARM it is a window of memory (pci_io_base, set up from
// the ACPI tables in arch/aarch64/platform.c), so the port drivers work unchanged.
extern volatile uint8_t *pci_io_base;
static inline void outb(uint16_t port, uint8_t v) {
    if (pci_io_base) *(volatile uint8_t *)(pci_io_base + port) = v;
}
static inline uint8_t inb(uint16_t port) { return pci_io_base ? *(volatile uint8_t *)(pci_io_base + port) : 0xFF; }
static inline void outw(uint16_t port, uint16_t v) {
    if (pci_io_base) *(volatile uint16_t *)(pci_io_base + port) = v;
}
static inline uint16_t inw(uint16_t port) { return pci_io_base ? *(volatile uint16_t *)(pci_io_base + port) : 0xFFFF; }
static inline void outl(uint16_t port, uint32_t v) {
    if (pci_io_base) *(volatile uint32_t *)(pci_io_base + port) = v;
}
static inline uint32_t inl(uint16_t port) { return pci_io_base ? *(volatile uint32_t *)(pci_io_base + port) : ~0u; }
static inline void io_wait(void) {}

static inline void irq_enable(void) { __asm__ volatile("msr daifclr, #2" ::: "memory"); }
static inline void irq_disable(void) { __asm__ volatile("msr daifset, #2" ::: "memory"); }

static inline void cpu_relax(void) { __asm__ volatile("yield"); }
static inline void cpu_idle(void) { __asm__ volatile("msr daifclr, #2; wfi" ::: "memory"); }
static inline uint64_t cpu_cycles(void) {
    uint64_t v;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
    return v;
}
static inline int frame_is_page_fault(const struct int_frame *f) {
    uint32_t ec = f->esr >> 26;
    return f->vector == VEC_SYNC && (ec == 0x20 || ec == 0x21 || ec == 0x24 || ec == 0x25);
}
static inline int frame_fault_signal(const struct int_frame *f) {
    uint32_t ec = f->esr >> 26;
    if (frame_is_page_fault(f)) return 11; // SIGSEGV
    if (ec == 0x00 || ec == 0x0E) return 4; // SIGILL
    if (ec == 0x2C) return 8;               // SIGFPE
    return 6;                               // SIGABRT
}
static inline uint64_t fault_address(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, far_el1" : "=r"(v));
    return v;
}

typedef void (*irq_handler_t)(struct int_frame *);

// Exception vectors (vectors.S, exceptions.c).
void exceptions_init(void);
// A GIC interrupt (INTID): a PPI (16-31, this CPU's own) or an SPI (32 and up),
// level-triggered unless edge.
void irq_register_intid(uint32_t intid, irq_handler_t handler, int edge);

// gic.c
void gic_init(void);
uint32_t gic_ack(void);
void gic_eoi(uint32_t intid);
void gic_enable(uint32_t intid, int edge);
const char *gic_describe(void);

// timer.c: the generic timer (CNTV), and short busy waits on its counter
void timer_init(uint32_t hz);
uint64_t timer_ticks(void);
uint32_t timer_hz(void);
void pit_wait_us(uint32_t us); // (named after the PC's timer, which the drivers wait on there)
void rtc_init(void);
uint64_t time_now(void);
// The wall clock at boot, which the loader read from the firmware.
void rtc_set_boot_time(uint64_t unix_seconds);

// platform.c: the board's devices from the ACPI tables (or QEMU virt defaults)
struct boot_info;
void platform_init(struct boot_info *bi);
bool qemu_virt(void); // QEMU's virt board (ACPI OEM "BOCHS ", or no ACPI)
