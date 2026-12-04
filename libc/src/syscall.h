#ifndef _LIBC_SYSCALL_H
#define _LIBC_SYSCALL_H

#include <errno.h>
#include <cykos/syscall.h>

static inline int __syscall0(int num) {
    int ret;
    asm volatile("int $0x80" : "=a"(ret) : "a"(num) : "memory");
    return ret;
}

static inline int __syscall1(int num, int arg1) {
    int ret;
    asm volatile("int $0x80" : "=a"(ret) : "a"(num), "b"(arg1) : "memory");
    return ret;
}

static inline int __syscall2(int num, int arg1, int arg2) {
    int ret;
    asm volatile("int $0x80" : "=a"(ret) : "a"(num), "b"(arg1), "c"(arg2) : "memory");
    return ret;
}

static inline int __syscall3(int num, int arg1, int arg2, int arg3) {
    int ret;
    asm volatile("int $0x80" : "=a"(ret) : "a"(num), "b"(arg1), "c"(arg2), "d"(arg3) : "memory");
    return ret;
}

static inline int __syscall4(int num, int arg1, int arg2, int arg3, int arg4) {
    int ret;
    asm volatile("int $0x80" : "=a"(ret) : "a"(num), "b"(arg1), "c"(arg2), "d"(arg3), "S"(arg4) : "memory");
    return ret;
}

/* Failure: errno from the kernel's -E... result, or `fallback` for the
 * calls that still report a bare -1. Returns -1. */
static inline int __syscall_fail(int ret, int fallback) {
    errno = (ret == -1 || ret < -4095) ? fallback : -ret;
    return -1;
}

/* True when a result that may be a pointer is an error (-4095..-1). */
static inline int __syscall_is_error(int ret) {
    return (unsigned int)ret >= 0xFFFFF001u;
}

#endif
