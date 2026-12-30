// The system tick from the ARM generic timer (the EL1 virtual timer, PPI 27,
// or what the ACPI GTDT names), short busy waits on its counter, and the wall
// clock, which the loader read from the firmware at boot.
#include "kernel.h"
#include "arch.h"
#include "arch/acpi.h"
#include "proc/sched.h"

#define CNTV_PPI_DEFAULT 27

static volatile uint64_t ticks;
static uint32_t hz;
static uint64_t freq, period, next_deadline;
static uint64_t boot_epoch; // wall-clock seconds at timer tick 0
static uint64_t loader_time;

static uint64_t counter_freq(void) {
    uint64_t f;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f ? f : 62500000; // (QEMU's, should the firmware leave it unset)
}

static void tick(struct int_frame *f) {
    // the next deadline from the last one, so the tick does not drift
    next_deadline += period;
    uint64_t now = cpu_cycles();
    if (next_deadline <= now) next_deadline = now + period;
    __asm__ volatile("msr cntv_cval_el0, %0" ::"r"(next_deadline));
    ticks++;
    sched_tick();
}

void timer_init(uint32_t want_hz) {
    hz = want_hz;
    freq = counter_freq();
    period = freq / hz;
    uint32_t intid = CNTV_PPI_DEFAULT;
    const uint8_t *gtdt = acpi_find_table("GTDT");
    // GTDT: [64..67] virtual EL1 timer GSIV (ACPI 5.1 and later)
    if (gtdt && *(const uint32_t *)(gtdt + 4) >= 72 && *(const uint32_t *)(gtdt + 64))
        intid = *(const uint32_t *)(gtdt + 64);
    irq_register_intid(intid, tick, 0);
    next_deadline = cpu_cycles() + period;
    __asm__ volatile("msr cntv_cval_el0, %0" ::"r"(next_deadline));
    __asm__ volatile("msr cntv_ctl_el0, %0; isb" ::"r"(1UL)); // enabled, not masked
    kprintf("timer: generic timer at %lu Hz counter, interrupt %u\n", (unsigned long)freq, intid);
}

uint64_t timer_ticks(void) { return ticks; }
uint32_t timer_hz(void) { return hz; }

void pit_wait_us(uint32_t us) {
    if (!freq) freq = counter_freq();
    uint64_t end = cpu_cycles() + freq / 1000000 * us + (freq % 1000000) * us / 1000000;
    while (cpu_cycles() < end) cpu_relax();
}

void rtc_set_boot_time(uint64_t unix_seconds) { loader_time = unix_seconds; }

void rtc_init(void) {
    uint64_t now = loader_time;
    if (!now) {
        kprintf("rtc: clock not set, starting at 2026-01-01\n");
        now = 1767225600; // 2026-01-01 00:00:00 UTC
    }
    boot_epoch = now - (hz ? timer_ticks() / hz : 0);
    uint64_t days = now / 86400, secs = now % 86400;
    // civil date from days since 1970 (Howard Hinnant's algorithm)
    uint64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    uint64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + era * 400 + (m <= 2);
    kprintf("rtc: %lu-%02lu-%02lu %02lu:%02lu:%02lu UTC\n", (unsigned long)y, (unsigned long)m, (unsigned long)d,
            (unsigned long)secs / 3600, (unsigned long)secs / 60 % 60, (unsigned long)secs % 60);
}

uint64_t time_now(void) { return boot_epoch + (hz ? timer_ticks() / hz : 0); }
