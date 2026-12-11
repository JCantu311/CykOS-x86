#ifndef CYKOS_POWER_H
#define CYKOS_POWER_H

#define POWER_OFF 0
#define POWER_RESTART 1

/* The reboot system call's arguments, as on Linux. */
#define LINUX_REBOOT_MAGIC1 0xFEE1DEADu
#define LINUX_REBOOT_MAGIC2 672274793u
#define LINUX_REBOOT_MAGIC2A 85072278u
#define LINUX_REBOOT_MAGIC2B 369367448u
#define LINUX_REBOOT_MAGIC2C 537993216u
#define LINUX_REBOOT_CMD_RESTART 0x01234567u
#define LINUX_REBOOT_CMD_HALT 0xCDEF0123u
#define LINUX_REBOOT_CMD_POWER_OFF 0x4321FEDCu

/* Ends the other programs, writes the filesystems out and powers off or
 * restarts. Does not return. */
void system_power(int how) __attribute__((noreturn));

#endif
