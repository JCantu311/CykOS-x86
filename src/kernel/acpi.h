#ifndef CYKOS_ACPI_H
#define CYKOS_ACPI_H

/* Finds the ACPI tables power-off and reset need (call once, after paging).
 * Returns 0, or -1 if there is no usable ACPI. */
int acpi_init(void);
int acpi_can_power_off(void);
/* These return only if they did not work. */
int acpi_power_off(void);
int acpi_reset(void);

#endif
