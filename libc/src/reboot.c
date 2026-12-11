/* reboot(): the Linux system call with its magic numbers. */
#include <errno.h>
#include <sys/reboot.h>
#include "syscall.h"

#define REBOOT_MAGIC1 0xfee1dead
#define REBOOT_MAGIC2 672274793

int reboot(int howto) {
    int ret = __syscall3(SYS_REBOOT, (int)REBOOT_MAGIC1, REBOOT_MAGIC2, howto);
    if (ret < 0) return __syscall_fail(ret, EINVAL);
    return 0;
}
