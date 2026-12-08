/* POSIX thread types, shared by <pthread.h> and <sys/types.h>. */
#ifndef _CYKOS_PTHREADTYPES_H
#define _CYKOS_PTHREADTYPES_H

/* The address of the thread's descriptor. */
typedef unsigned long pthread_t;
typedef unsigned int pthread_key_t;
typedef int pthread_once_t;
typedef volatile int pthread_spinlock_t;

typedef struct {
    __SIZE_TYPE__ stacksize;
    void* stackaddr;
    __SIZE_TYPE__ guardsize;
    int detachstate;
    int inheritsched;
    int schedpolicy;
    int schedpriority;
    int scope;
} pthread_attr_t;

typedef struct {
    volatile int lock;       /* 0 free, 1 locked, 2 locked with waiters */
    int type;
    volatile unsigned int owner;   /* thread ID (recursive and error-checking types) */
    unsigned int count;      /* recursion depth */
} pthread_mutex_t;

typedef struct {
    int type;
    int pshared;
    int robust;
    int protocol;
} pthread_mutexattr_t;

typedef struct {
    volatile unsigned int seq;
    int clock;
} pthread_cond_t;

typedef struct {
    int clock;
    int pshared;
} pthread_condattr_t;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t readers_ok;
    pthread_cond_t writer_ok;
    int readers;             /* holding readers */
    int writer;              /* 1 while a writer holds it */
    int writers_waiting;
} pthread_rwlock_t;

typedef struct {
    int pshared;
    int kind;
} pthread_rwlockattr_t;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    unsigned int count;
    unsigned int waiting;
    unsigned int phase;
} pthread_barrier_t;

typedef struct {
    int pshared;
} pthread_barrierattr_t;

#endif
