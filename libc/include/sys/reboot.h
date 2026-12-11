/* reboot(): power off or restart the machine (Linux's interface). The
 * kernel first ends the other programs and writes the filesystems out;
 * on success the call does not return. */
#ifndef _SYS_REBOOT_H
#define _SYS_REBOOT_H

#ifdef __cplusplus
extern "C" {
#endif

#define RB_AUTOBOOT    0x01234567 /* restart */
#define RB_HALT_SYSTEM 0xcdef0123 /* stop: CykOS powers off */
#define RB_POWER_OFF   0x4321fedc

/* Returns -1 with errno set if it could not be done. */
int reboot(int howto);

#ifdef __cplusplus
}
#endif

#endif
