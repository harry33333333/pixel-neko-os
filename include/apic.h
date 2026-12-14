#ifndef _APIC_H
#define _APIC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "idt.h"

// Local APIC Registers (xAPIC MMIO offsets; x2APIC MSR = 0x800 + (reg >> 4))
#define LAPIC_ID            0x0020
#define LAPIC_VERSION       0x0030
#define LAPIC_TPR           0x0080
#define LAPIC_EOI           0x00B0
#define LAPIC_LDR           0x00D0
#define LAPIC_DFR           0x00E0
#define LAPIC_SVR           0x00F0
#define LAPIC_ESR           0x0280
#define LAPIC_ICR_LOW       0x0300
#define LAPIC_ICR_HIGH      0x0310
#define LAPIC_LVT_TIMER     0x0320
#define LAPIC_LVT_LINT0     0x0350
#define LAPIC_LVT_LINT1     0x0360
#define LAPIC_LVT_ERROR     0x0370
#define LAPIC_TIMER_INITCNT 0x0380
#define LAPIC_TIMER_CURRCNT 0x0390
#define LAPIC_TIMER_DIV     0x03E0

// I/O APIC Registers
#define IOAPIC_REG_ID       0x00
#define IOAPIC_REG_VER      0x01
#define IOAPIC_REG_ARB      0x02
#define IOAPIC_REDTBL(n)    (0x10 + 2 * (n))

// SMP Inter-Processor Interrupt (IPI) Vectors
#define VEC_IPI_RESCHED       0xF0u
#define VEC_IPI_TLB_SHOOTDOWN 0xF1u
#define VEC_IPI_PANIC_HALT    0xF2u

void     apic_init(void);
void     apic_init_ap(void);
bool     apic_is_x2apic(void);
uint32_t lapic_get_id(void);
void     lapic_eoi(void);
void     lapic_send_nmi_self(void);
void     lapic_send_ipi(uint32_t dest_lapic_id, uint8_t vector);
void     lapic_broadcast_ipi_others(uint8_t vector);
uint32_t lapic_read(uint32_t reg);
void     lapic_write(uint32_t reg, uint32_t val);
uint32_t ioapic_read(uint8_t reg);
void     ioapic_write(uint8_t reg, uint32_t val);
void     ioapic_set_entry(uint8_t gsi, uint8_t vector, uint8_t apic_id, uint16_t flags, bool masked);
void     apic_enable_pci_irq(uint8_t irq_line);
void     apic_enable_pci_gsi(uint8_t gsi, uint16_t flags);
void     apic_mask_isa_irq(uint8_t irq_line);
void     apic_unmask_isa_irq(uint8_t irq_line);
uint8_t  apic_alloc_msi_vector(void);
uint64_t apic_get_ticks(void);
uint64_t apic_get_ticks_ms(void);

#endif /* _APIC_H */
