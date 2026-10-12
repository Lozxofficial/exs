// System tick: the local APIC timer when available, else the PIT.
#include "kernel.h"
#include "arch.h"
#include "arch/apic.h"
#include "proc/sched.h"

static volatile uint64_t ticks;
static uint32_t hz;

static void tick(struct int_frame *f) {
    ticks++;
    sched_tick();
}

void timer_init(uint32_t freq) {
    hz = freq;
    if (apic_active()) {
        irq_set_vector_handler(VEC_TIMER, tick);
        lapic_timer_start(freq, VEC_TIMER);
    } else {
        pit_start_periodic(freq);
        irq_register(0, tick);
    }
}

uint64_t timer_ticks(void) { return ticks; }
uint32_t timer_hz(void) { return hz; }
