// Local APIC (per-CPU interrupts and timer) and IOAPIC (device interrupts).
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define VEC_TIMER 0x20     // shares the slot of legacy IRQ 0
#define VEC_MSI_FIRST 0x30 // dynamically allocated device vectors
#define VEC_MSI_LAST 0xEF
#define VEC_SPURIOUS 0xFF

bool apic_init(void); // false when there is no APIC (then the PIC stays)
bool apic_active(void);
void lapic_eoi(void);
uint32_t lapic_id(void);
void lapic_timer_start(uint32_t hz, uint8_t vector);
// Route an ISA IRQ (honouring ACPI overrides) to a vector on this CPU.
void ioapic_route_isa(int irq, uint8_t vector);
