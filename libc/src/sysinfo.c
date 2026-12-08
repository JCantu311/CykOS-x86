#include <sys/sysinfo.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <cykos/syscall.h>
#include "syscall.h"

int sysinfo(struct sysinfo* info) {
    unsigned int pages[2];
    if (!info) {
        errno = EFAULT;
        return -1;
    }
    if (__syscall1(SYS_MEMINFO, (int)pages) != 0) {
        errno = ENOSYS;
        return -1;
    }
    memset(info, 0, sizeof(*info));
    info->uptime = (long)((unsigned int)__syscall0(SYS_GET_TICKS_MS) / 1000u);
    info->totalram = pages[0];
    info->freeram = pages[1];
    info->procs = 1;
    info->mem_unit = 4096;
    return 0;
}

int get_nprocs(void) { return 1; }
int get_nprocs_conf(void) { return 1; }
long get_phys_pages(void) { return sysconf(_SC_PHYS_PAGES); }
long get_avphys_pages(void) { return sysconf(_SC_AVPHYS_PAGES); }
