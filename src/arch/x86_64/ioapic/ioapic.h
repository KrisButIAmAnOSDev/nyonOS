#ifndef IOAPIC_H
#define IOAPIC_H

#include <stdint.h>
#include <stdbool.h>
#include "arch/x86_64/acpi/acpi.h"

void ioapic_init(uint64_t hhdm, struct acpi_ioapic_info *ioapics,
                 struct acpi_override_info *overrides, uint32_t bsp_apic_id);
bool ioapic_available(void);
void ioapic_set_mask(uint8_t irq, bool masked, struct acpi_override_info *overrides);
void ioapic_route_irq(uint8_t irq, uint8_t apic_id, struct acpi_override_info *overrides);
void ioapic_balance_irqs(void);
bool ioapic_irq_is_level(uint8_t irq);


#endif
