#include <sched.h>
#include "syscall.h"

int sched_yield(void) {
    __syscall0(SYS_YIELD);
    return 0;
}

int sched_get_priority_min(int policy) { (void)policy; return 0; }
int sched_get_priority_max(int policy) { (void)policy; return 0; }
