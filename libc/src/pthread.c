/* POSIX threads over CykOS kernel threads.
 *
 * A thread is a kernel task sharing the process's address space and PID
 * (SYS_THREAD_CREATE). Each one gets a single mapping holding its stack,
 * its TLS block, its TCB and its descriptor:
 *
 *   [ stack ......... ][ TLS block ][ TCB ][ struct __pthread ]
 *                                   ^ %gs base
 *
 * The TCB follows the kernel's layout for the first thread (i386 TLS
 * variant II): tcb[0] and tcb[2] point at the TCB itself, tcb[1] at the
 * thread's descriptor (0 for the first thread) and tcb[3] at the TLS
 * template descriptor { image, image size, block size, alignment }.
 *
 * Locks are futex words (Drepper, "Futexes Are Tricky"): 0 free, 1 locked,
 * 2 locked with waiters; an uncontended lock makes no system call.
 *
 * Everything lives in this one object file: malloc and stdio take its
 * locks, so any program using them links all of pthreads, and the weak
 * references of libstdc++'s gthreads (pthread_cancel decides whether
 * threads are active) resolve whenever threads can exist. */
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "syscall.h"

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define HIGH_IMAGE_MIN 0x04000000u    /* programs below this have no TLS (old layout) */
#define MAIN_STACK_TOP 0x5F100000u    /* the kernel's stack for the first thread */
#define MAIN_STACK_SIZE 0x00100000u
#define DEFAULT_STACK_SIZE (512u * 1024u)
#define TCB_WORDS 9

extern void __cykos_tls_cleanup(void);

enum { JOINABLE = 0, DETACHED = 1, EXITED = 2 };

struct __pthread {
    struct __pthread* self;
    void* (*start)(void*);
    void* arg;
    void* result;
    volatile unsigned int alive;   /* nonzero until the kernel clears it at exit */
    volatile int state;            /* JOINABLE, DETACHED, EXITED */
    unsigned int tid;              /* kernel thread ID */
    int errno_value;
    void* map;                     /* the mapping holding everything above */
    size_t map_size;
    void* stack_addr;
    size_t stack_size;
    struct __pthread_cleanup* cleanup;
    void* specific[PTHREAD_KEYS_MAX];
    char name[16];
    struct __pthread* next_zombie;
    void* locale;                  /* uselocale(); NULL: the global locale */
};

static struct __pthread g_main = { .self = &g_main };
static volatile int g_threaded;               /* a second thread was ever started */
static volatile unsigned int g_live_threads;  /* threads other than the first */
static volatile int g_zombie_lock;
static struct __pthread* g_zombies;           /* detached threads to unmap once gone */

/* ---- primitives ---- */

static inline int cas(volatile int* p, int old, int new_value) {
    return __sync_val_compare_and_swap(p, old, new_value);
}

static inline int xchg(volatile int* p, int value) {
    return __sync_lock_test_and_set(p, value);   /* xchg: a full barrier on x86 */
}

static int futex_wait(volatile void* addr, int value, unsigned int timeout_ms) {
    return __syscall4(SYS_FUTEX, (int)addr, FUTEX_WAIT, value, (int)timeout_ms);
}

static void futex_wake(volatile void* addr, int count) {
    (void)__syscall3(SYS_FUTEX, (int)addr, FUTEX_WAKE, count);
}

/* Milliseconds until `abstime` on `clock` (rounded up, at least 1), or 0
 * once it has passed. */
static unsigned int remaining_ms(const struct timespec* abstime, clockid_t clock) {
    struct timespec now;
    clock_gettime(clock, &now);
    long sec = (long)(abstime->tv_sec - now.tv_sec);
    long nsec = abstime->tv_nsec - now.tv_nsec;
    if (nsec < 0) {
        nsec += 1000000000L;
        sec--;
    }
    if (sec < 0 || (sec == 0 && nsec == 0)) return 0;
    if (sec >= 0x7FFFFFF0L / 1000) return 0x7FFFFFF0u;
    return (unsigned int)sec * 1000u + (unsigned int)(nsec + 999999L) / 1000000u;
}

static int lock_word(volatile int* l, const struct timespec* abstime, clockid_t clock) {
    int c = cas(l, 0, 1);
    if (c == 0) return 0;
    if (c != 2) c = xchg(l, 2);
    while (c != 0) {
        unsigned int ms = 0;
        if (abstime) {
            if (abstime->tv_nsec < 0 || abstime->tv_nsec >= 1000000000L) return EINVAL;
            ms = remaining_ms(abstime, clock);
            if (!ms) return ETIMEDOUT;
        }
        futex_wait(l, 2, ms);
        c = xchg(l, 2);
    }
    return 0;
}

static void unlock_word(volatile int* l) {
    if (__sync_fetch_and_sub(l, 1) != 1) {
        *l = 0;
        futex_wake(l, 1);
    }
}

/* Internal locks for the rest of libc (malloc, stdio). */
void __cykos_lock(volatile int* l) { (void)lock_word(l, NULL, CLOCK_REALTIME); }
void __cykos_unlock(volatile int* l) { unlock_word(l); }

static struct __pthread* current(void) {
    if (!g_threaded) return &g_main;
    struct __pthread* t;
    __asm__ volatile("movl %%gs:4, %0" : "=r"(t));
    return t ? t : &g_main;
}

static unsigned int current_tid(void) {
    struct __pthread* t = current();
    if (!t->tid) t->tid = (unsigned int)__syscall0(SYS_GETTID);
    return t->tid;
}

#undef errno
int* __errno_location(void) {
    struct __pthread* t = current();
    return t == &g_main ? &errno : &t->errno_value;
}
#define errno (*__errno_location())

/* The calling thread's locale slot, for uselocale() in locale.c. */
void** __cykos_thread_locale(void) {
    return &current()->locale;
}

/* ---- threads ---- */

static void reap_zombies(void) {
    __cykos_lock(&g_zombie_lock);
    struct __pthread** link = &g_zombies;
    while (*link) {
        struct __pthread* t = *link;
        if (!t->alive) {                 /* off its stack for good */
            *link = t->next_zombie;
            munmap(t->map, t->map_size);
        } else {
            link = &t->next_zombie;
        }
    }
    __cykos_unlock(&g_zombie_lock);
}

static void add_zombie(struct __pthread* t) {
    __cykos_lock(&g_zombie_lock);
    t->next_zombie = g_zombies;
    g_zombies = t;
    __cykos_unlock(&g_zombie_lock);
}

static void run_key_destructors(struct __pthread* t);

static void __attribute__((noreturn, used)) thread_entry(struct __pthread* t) {
    t->tid = (unsigned int)__syscall0(SYS_GETTID);
    pthread_exit(t->start(t->arg));
}

int pthread_create(pthread_t* out, const pthread_attr_t* attr, void* (*start)(void*), void* arg) {
    if (!out || !start) return EINVAL;
    if ((unsigned int)&g_main < HIGH_IMAGE_MIN) return ENOSYS;   /* no TLS in the old layout */
    reap_zombies();

    unsigned int* main_tcb;
    __asm__ volatile("movl %%gs:0, %0" : "=r"(main_tcb));
    const unsigned int* tmpl = (const unsigned int*)main_tcb[3];
    unsigned int image = tmpl ? tmpl[0] : 0, filesz = tmpl ? tmpl[1] : 0;
    unsigned int memsz = tmpl ? tmpl[2] : 0, align = tmpl && tmpl[3] > 1 ? tmpl[3] : 1;
    unsigned int block = (memsz + align - 1) & ~(align - 1);
    unsigned int tcb_align = align > 16 ? align : 16;

    size_t stack_size = attr && attr->stacksize ? attr->stacksize : DEFAULT_STACK_SIZE;
    void* user_stack = attr ? attr->stackaddr : NULL;
    if (user_stack) stack_size = attr->stacksize;
    size_t own_stack = user_stack ? 0 : ((stack_size + 4095) & ~(size_t)4095);

    size_t tcb_offset = (own_stack + block + tcb_align - 1) & ~(size_t)(tcb_align - 1);
    size_t map_size = (tcb_offset + TCB_WORDS * 4 + sizeof(struct __pthread) + 4095) & ~(size_t)4095;
    unsigned char* map = mmap(NULL, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED) return EAGAIN;

    unsigned int* tcb = (unsigned int*)(map + tcb_offset);
    unsigned char* tls = (unsigned char*)tcb - block;
    memset(tls, 0, block);
    if (filesz) memcpy(tls, (const void*)image, filesz);
    struct __pthread* t = (struct __pthread*)(tcb + TCB_WORDS);
    memset(t, 0, sizeof(*t));
    tcb[0] = (unsigned int)tcb;
    tcb[1] = (unsigned int)t;
    tcb[2] = (unsigned int)tcb;
    tcb[3] = (unsigned int)tmpl;
    tcb[8] = 0;
    tcb[8] = 0;
    t->self = t;
    t->start = start;
    t->arg = arg;
    t->alive = 1;
    t->state = attr && attr->detachstate == PTHREAD_CREATE_DETACHED ? DETACHED : JOINABLE;
    t->map = map;
    t->map_size = map_size;
    t->stack_addr = user_stack ? user_stack : map;
    t->stack_size = stack_size;

    /* Enter thread_entry(t) as if called: (esp + 4) is 16-byte aligned. */
    unsigned int top = ((unsigned int)t->stack_addr + stack_size) & ~15u;
    unsigned int* sp = (unsigned int*)(top - 16);
    sp[0] = (unsigned int)t;
    sp[-1] = 0;   /* return address: thread_entry never returns */

    g_threaded = 1;
    __sync_fetch_and_add(&g_live_threads, 1);
    int tid = __syscall3(SYS_THREAD_CREATE, (int)thread_entry, (int)(sp - 1), (int)tcb);
    if (tid < 0) {
        __sync_fetch_and_sub(&g_live_threads, 1);
        munmap(map, map_size);
        return EAGAIN;
    }
    t->tid = (unsigned int)tid;
    *out = (pthread_t)t;
    return 0;
}

void pthread_exit(void* result) {
    struct __pthread* t = current();
    while (t->cleanup) {
        struct __pthread_cleanup* c = t->cleanup;
        t->cleanup = c->next;
        c->routine(c->arg);
    }
    run_key_destructors(t);
    if (t != &g_main) __cykos_tls_cleanup();
    if (t == &g_main) {
        /* The process lives on until its last thread ends. */
        unsigned int n;
        while ((n = g_live_threads) != 0) futex_wait(&g_live_threads, (int)n, 0);
        exit(0);
    }
    t->result = result;
    if (__sync_fetch_and_sub(&g_live_threads, 1) == 1) futex_wake(&g_live_threads, INT_MAX);
    if (cas(&t->state, JOINABLE, EXITED) == DETACHED) add_zombie(t);
    /* The kernel clears t->alive and wakes joiners once off this stack. */
    __syscall1(SYS_THREAD_EXIT, (int)&t->alive);
    for (;;) __syscall1(SYS_EXIT, 0);
}

static int join(pthread_t thread, void** result, int block, const struct timespec* abstime) {
    struct __pthread* t = (struct __pthread*)thread;
    if (!t || t->self != t) return ESRCH;
    if (t == current()) return EDEADLK;
    if (t->state == DETACHED || t == &g_main) return EINVAL;
    unsigned int v;
    while ((v = t->alive) != 0) {
        if (!block) return EBUSY;
        unsigned int ms = 0;
        if (abstime) {
            ms = remaining_ms(abstime, CLOCK_REALTIME);
            if (!ms) return ETIMEDOUT;
        }
        futex_wait(&t->alive, (int)v, ms);
    }
    if (result) *result = t->result;
    t->self = NULL;
    munmap(t->map, t->map_size);
    return 0;
}

int pthread_join(pthread_t thread, void** result) { return join(thread, result, 1, NULL); }
int pthread_tryjoin_np(pthread_t thread, void** result) { return join(thread, result, 0, NULL); }
int pthread_timedjoin_np(pthread_t thread, void** result, const struct timespec* abstime) {
    return join(thread, result, 1, abstime);
}

int pthread_detach(pthread_t thread) {
    struct __pthread* t = (struct __pthread*)thread;
    if (!t || t->self != t) return ESRCH;
    if (t == &g_main) return 0;
    int old = cas(&t->state, JOINABLE, DETACHED);
    if (old == DETACHED) return EINVAL;
    if (old == EXITED) add_zombie(t);   /* ended already: unmap once it is gone */
    return 0;
}

pthread_t pthread_self(void) {
    (void)current_tid();
    return (pthread_t)current();
}
int pthread_equal(pthread_t a, pthread_t b) { return a == b; }

int pthread_once(pthread_once_t* once, void (*init)(void)) {
    volatile int* state = (volatile int*)once;   /* 0 new, 1 running, 2 done */
    if (*state == 2) {
        __sync_synchronize();
        return 0;
    }
    if (cas(state, 0, 1) == 0) {
        init();
        __sync_synchronize();
        *state = 2;
        futex_wake(state, INT_MAX);
        return 0;
    }
    while (*state != 2) futex_wait(state, 1, 0);
    return 0;
}

/* ---- fork handlers ---- */

#define ATFORK_MAX 32
static struct { void (*prepare)(void); void (*parent)(void); void (*child)(void); } g_atfork[ATFORK_MAX];
static int g_atfork_count;
extern void (*__cykos_atfork)(int phase);

static void run_atfork(int phase) {
    if (phase == 0) {
        for (int i = g_atfork_count - 1; i >= 0; i--)
            if (g_atfork[i].prepare) g_atfork[i].prepare();
        return;
    }
    if (phase == 2) {   /* the child has only the thread that forked */
        g_live_threads = 0;
        g_zombies = NULL;
        g_zombie_lock = 0;
        struct __pthread* t = current();
        t->tid = 0;
    }
    for (int i = 0; i < g_atfork_count; i++) {
        void (*fn)(void) = phase == 1 ? g_atfork[i].parent : g_atfork[i].child;
        if (fn) fn();
    }
}

int pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void)) {
    if (g_atfork_count >= ATFORK_MAX) return ENOMEM;
    g_atfork[g_atfork_count].prepare = prepare;
    g_atfork[g_atfork_count].parent = parent;
    g_atfork[g_atfork_count].child = child;
    g_atfork_count++;
    __cykos_atfork = run_atfork;
    return 0;
}

/* ---- unsupported: cancellation and signals ---- */

int pthread_cancel(pthread_t thread) { (void)thread; return ENOSYS; }
int pthread_setcancelstate(int state, int* old) {
    if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE) return EINVAL;
    if (old) *old = PTHREAD_CANCEL_ENABLE;
    return 0;
}
int pthread_setcanceltype(int type, int* old) {
    if (type != PTHREAD_CANCEL_DEFERRED && type != PTHREAD_CANCEL_ASYNCHRONOUS) return EINVAL;
    if (old) *old = PTHREAD_CANCEL_DEFERRED;
    return 0;
}
void pthread_testcancel(void) {}
int pthread_kill(pthread_t thread, int sig) {
    struct __pthread* t = (struct __pthread*)thread;
    if (!t || t->self != t || (t != &g_main && !t->alive)) return ESRCH;
    if (sig < 0 || sig >= NSIG) return EINVAL;
    if (!t->tid && t == &g_main && current() == &g_main)
        t->tid = (unsigned int)__syscall0(SYS_GETTID);
    if (!t->tid) return ESRCH;
    int result = __syscall2(SYS_TKILL, (int)t->tid, sig);
    if (!__syscall_is_error(result)) return 0;
    return result == -1 ? EINVAL : -result;
}

/* ---- names, attributes, scheduling ---- */

int pthread_setname_np(pthread_t thread, const char* name) {
    struct __pthread* t = (struct __pthread*)thread;
    if (!t || !name) return EINVAL;
    if (strlen(name) >= sizeof(t->name)) return ERANGE;
    strcpy(t->name, name);
    return 0;
}

int pthread_getname_np(pthread_t thread, char* name, size_t size) {
    struct __pthread* t = (struct __pthread*)thread;
    if (!t || !name) return EINVAL;
    if (strlen(t->name) >= size) return ERANGE;
    strcpy(name, t->name);
    return 0;
}

int pthread_getattr_np(pthread_t thread, pthread_attr_t* attr) {
    struct __pthread* t = (struct __pthread*)thread;
    if (!t || !attr) return EINVAL;
    pthread_attr_init(attr);
    if (t == &g_main) {
        attr->stackaddr = (void*)(MAIN_STACK_TOP - MAIN_STACK_SIZE);
        attr->stacksize = MAIN_STACK_SIZE;
    } else {
        attr->stackaddr = t->stack_addr;
        attr->stacksize = t->stack_size;
        attr->detachstate = t->state == DETACHED ? PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE;
    }
    return 0;
}

int pthread_getconcurrency(void) { return 0; }
int pthread_setconcurrency(int level) { return level < 0 ? EINVAL : 0; }
int pthread_getschedparam(pthread_t thread, int* policy, struct sched_param* param) {
    (void)thread;
    if (policy) *policy = SCHED_OTHER;
    if (param) param->sched_priority = 0;
    return 0;
}
int pthread_setschedparam(pthread_t thread, int policy, const struct sched_param* param) {
    (void)thread; (void)param;
    return policy == SCHED_OTHER ? 0 : ENOTSUP;
}
int pthread_setschedprio(pthread_t thread, int prio) { (void)thread; return prio == 0 ? 0 : EINVAL; }
int pthread_getcpuclockid(pthread_t thread, clockid_t* clock) { (void)thread; (void)clock; return ENOENT; }
int pthread_yield(void) { return sched_yield(); }

int pthread_attr_init(pthread_attr_t* attr) {
    memset(attr, 0, sizeof(*attr));
    attr->stacksize = DEFAULT_STACK_SIZE;
    attr->guardsize = 0;
    return 0;
}
int pthread_attr_destroy(pthread_attr_t* attr) { (void)attr; return 0; }
int pthread_attr_setdetachstate(pthread_attr_t* attr, int state) {
    if (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED) return EINVAL;
    attr->detachstate = state;
    return 0;
}
int pthread_attr_getdetachstate(const pthread_attr_t* attr, int* state) { *state = attr->detachstate; return 0; }
int pthread_attr_setstacksize(pthread_attr_t* attr, size_t size) {
    if (size < PTHREAD_STACK_MIN) return EINVAL;
    attr->stacksize = size;
    return 0;
}
int pthread_attr_getstacksize(const pthread_attr_t* attr, size_t* size) { *size = attr->stacksize; return 0; }
int pthread_attr_setstack(pthread_attr_t* attr, void* addr, size_t size) {
    if (size < PTHREAD_STACK_MIN) return EINVAL;
    attr->stackaddr = addr;
    attr->stacksize = size;
    return 0;
}
int pthread_attr_getstack(const pthread_attr_t* attr, void** addr, size_t* size) {
    *addr = attr->stackaddr;
    *size = attr->stacksize;
    return 0;
}
int pthread_attr_setstackaddr(pthread_attr_t* attr, void* addr) { attr->stackaddr = addr; return 0; }
int pthread_attr_getstackaddr(const pthread_attr_t* attr, void** addr) { *addr = attr->stackaddr; return 0; }
int pthread_attr_setguardsize(pthread_attr_t* attr, size_t size) { attr->guardsize = size; return 0; }
int pthread_attr_getguardsize(const pthread_attr_t* attr, size_t* size) { *size = attr->guardsize; return 0; }
int pthread_attr_setinheritsched(pthread_attr_t* attr, int inherit) { attr->inheritsched = inherit; return 0; }
int pthread_attr_getinheritsched(const pthread_attr_t* attr, int* inherit) { *inherit = attr->inheritsched; return 0; }
int pthread_attr_setschedpolicy(pthread_attr_t* attr, int policy) {
    if (policy != SCHED_OTHER) return ENOTSUP;
    attr->schedpolicy = policy;
    return 0;
}
int pthread_attr_getschedpolicy(const pthread_attr_t* attr, int* policy) { *policy = attr->schedpolicy; return 0; }
int pthread_attr_setschedparam(pthread_attr_t* attr, const struct sched_param* param) {
    attr->schedpriority = param->sched_priority;
    return 0;
}
int pthread_attr_getschedparam(const pthread_attr_t* attr, struct sched_param* param) {
    param->sched_priority = attr->schedpriority;
    return 0;
}
int pthread_attr_setscope(pthread_attr_t* attr, int scope) {
    if (scope != PTHREAD_SCOPE_SYSTEM) return ENOTSUP;
    attr->scope = scope;
    return 0;
}
int pthread_attr_getscope(const pthread_attr_t* attr, int* scope) { *scope = attr->scope; return 0; }

/* ---- mutexes ---- */

int pthread_mutex_init(pthread_mutex_t* m, const pthread_mutexattr_t* attr) {
    memset(m, 0, sizeof(*m));
    m->type = attr ? attr->type : PTHREAD_MUTEX_NORMAL;
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t* m) { return m->lock ? EBUSY : 0; }

static int mutex_lock(pthread_mutex_t* m, int try_only, const struct timespec* abstime, clockid_t clock) {
    if (m->type == PTHREAD_MUTEX_NORMAL) {
        if (try_only) return cas(&m->lock, 0, 1) == 0 ? 0 : EBUSY;
        return lock_word(&m->lock, abstime, clock);
    }
    unsigned int tid = current_tid();
    if (m->owner == tid) {
        if (m->type == PTHREAD_MUTEX_RECURSIVE) {
            if (m->count == UINT_MAX) return EAGAIN;
            m->count++;
            return 0;
        }
        return try_only ? EBUSY : EDEADLK;
    }
    int r = try_only ? (cas(&m->lock, 0, 1) == 0 ? 0 : EBUSY) : lock_word(&m->lock, abstime, clock);
    if (r) return r;
    m->owner = tid;
    m->count = 1;
    return 0;
}

int pthread_mutex_lock(pthread_mutex_t* m) { return mutex_lock(m, 0, NULL, CLOCK_REALTIME); }
int pthread_mutex_trylock(pthread_mutex_t* m) { return mutex_lock(m, 1, NULL, CLOCK_REALTIME); }
int pthread_mutex_timedlock(pthread_mutex_t* m, const struct timespec* abstime) {
    return mutex_lock(m, 0, abstime, CLOCK_REALTIME);
}
int pthread_mutex_clocklock(pthread_mutex_t* m, clockid_t clock, const struct timespec* abstime) {
    return mutex_lock(m, 0, abstime, clock);
}

int pthread_mutex_unlock(pthread_mutex_t* m) {
    if (m->type != PTHREAD_MUTEX_NORMAL) {
        if (m->owner != current_tid()) return EPERM;
        if (--m->count) return 0;
        m->owner = 0;
    }
    unlock_word(&m->lock);
    return 0;
}

int pthread_mutex_consistent(pthread_mutex_t* m) { (void)m; return EINVAL; }
int pthread_mutexattr_init(pthread_mutexattr_t* attr) { memset(attr, 0, sizeof(*attr)); return 0; }
int pthread_mutexattr_destroy(pthread_mutexattr_t* attr) { (void)attr; return 0; }
int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int type) {
    if (type < PTHREAD_MUTEX_NORMAL || type > PTHREAD_MUTEX_ERRORCHECK) return EINVAL;
    attr->type = type;
    return 0;
}
int pthread_mutexattr_gettype(const pthread_mutexattr_t* attr, int* type) { *type = attr->type; return 0; }
int pthread_mutexattr_setpshared(pthread_mutexattr_t* attr, int pshared) { attr->pshared = pshared; return 0; }
int pthread_mutexattr_getpshared(const pthread_mutexattr_t* attr, int* pshared) { *pshared = attr->pshared; return 0; }
int pthread_mutexattr_setrobust(pthread_mutexattr_t* attr, int robust) {
    if (robust != PTHREAD_MUTEX_STALLED) return ENOTSUP;
    attr->robust = robust;
    return 0;
}
int pthread_mutexattr_getrobust(const pthread_mutexattr_t* attr, int* robust) { *robust = attr->robust; return 0; }
int pthread_mutexattr_setprotocol(pthread_mutexattr_t* attr, int protocol) {
    if (protocol != PTHREAD_PRIO_NONE) return ENOTSUP;
    attr->protocol = protocol;
    return 0;
}
int pthread_mutexattr_getprotocol(const pthread_mutexattr_t* attr, int* protocol) { *protocol = attr->protocol; return 0; }

/* ---- condition variables: a sequence number waiters sleep on ---- */

int pthread_cond_init(pthread_cond_t* c, const pthread_condattr_t* attr) {
    c->seq = 0;
    c->clock = attr ? attr->clock : CLOCK_REALTIME;
    return 0;
}
int pthread_cond_destroy(pthread_cond_t* c) { (void)c; return 0; }

static int cond_wait(pthread_cond_t* c, pthread_mutex_t* m, clockid_t clock, const struct timespec* abstime) {
    if (abstime && (abstime->tv_nsec < 0 || abstime->tv_nsec >= 1000000000L)) return EINVAL;
    unsigned int seq = c->seq;
    int r = pthread_mutex_unlock(m);
    if (r) return r;
    unsigned int ms = 0;
    if (abstime && !(ms = remaining_ms(abstime, clock))) {
        r = ETIMEDOUT;
    } else if (futex_wait(&c->seq, (int)seq, ms) == -ETIMEDOUT) {
        r = ETIMEDOUT;
    }
    pthread_mutex_lock(m);
    return r;
}

int pthread_cond_wait(pthread_cond_t* c, pthread_mutex_t* m) { return cond_wait(c, m, c->clock, NULL); }
int pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* abstime) {
    return cond_wait(c, m, c->clock, abstime);
}
int pthread_cond_clockwait(pthread_cond_t* c, pthread_mutex_t* m, clockid_t clock, const struct timespec* abstime) {
    return cond_wait(c, m, clock, abstime);
}
int pthread_cond_signal(pthread_cond_t* c) {
    __sync_fetch_and_add(&c->seq, 1);
    futex_wake(&c->seq, 1);
    return 0;
}
int pthread_cond_broadcast(pthread_cond_t* c) {
    __sync_fetch_and_add(&c->seq, 1);
    futex_wake(&c->seq, INT_MAX);
    return 0;
}

int pthread_condattr_init(pthread_condattr_t* attr) { memset(attr, 0, sizeof(*attr)); return 0; }
int pthread_condattr_destroy(pthread_condattr_t* attr) { (void)attr; return 0; }
int pthread_condattr_setclock(pthread_condattr_t* attr, clockid_t clock) {
    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC) return EINVAL;
    attr->clock = clock;
    return 0;
}
int pthread_condattr_getclock(const pthread_condattr_t* attr, clockid_t* clock) { *clock = attr->clock; return 0; }
int pthread_condattr_setpshared(pthread_condattr_t* attr, int pshared) { attr->pshared = pshared; return 0; }
int pthread_condattr_getpshared(const pthread_condattr_t* attr, int* pshared) { *pshared = attr->pshared; return 0; }

/* ---- read-write locks (writers preferred) ---- */

int pthread_rwlock_init(pthread_rwlock_t* rw, const pthread_rwlockattr_t* attr) {
    (void)attr;
    memset(rw, 0, sizeof(*rw));
    return 0;
}
int pthread_rwlock_destroy(pthread_rwlock_t* rw) { return rw->readers || rw->writer ? EBUSY : 0; }

static int rdlock(pthread_rwlock_t* rw, int try_only, const struct timespec* abstime) {
    pthread_mutex_lock(&rw->lock);
    int r = 0;
    while (rw->writer || rw->writers_waiting) {
        if (try_only) { r = EBUSY; break; }
        r = cond_wait(&rw->readers_ok, &rw->lock, CLOCK_REALTIME, abstime);
        if (r) break;
    }
    if (!r) rw->readers++;
    pthread_mutex_unlock(&rw->lock);
    return r;
}

static int wrlock(pthread_rwlock_t* rw, int try_only, const struct timespec* abstime) {
    pthread_mutex_lock(&rw->lock);
    int r = 0;
    rw->writers_waiting++;
    while (rw->writer || rw->readers) {
        if (try_only) { r = EBUSY; break; }
        r = cond_wait(&rw->writer_ok, &rw->lock, CLOCK_REALTIME, abstime);
        if (r) break;
    }
    rw->writers_waiting--;
    if (!r) rw->writer = 1;
    else if (!rw->writers_waiting) pthread_cond_broadcast(&rw->readers_ok);
    pthread_mutex_unlock(&rw->lock);
    return r;
}

int pthread_rwlock_rdlock(pthread_rwlock_t* rw) { return rdlock(rw, 0, NULL); }
int pthread_rwlock_tryrdlock(pthread_rwlock_t* rw) { return rdlock(rw, 1, NULL); }
int pthread_rwlock_timedrdlock(pthread_rwlock_t* rw, const struct timespec* t) { return rdlock(rw, 0, t); }
int pthread_rwlock_wrlock(pthread_rwlock_t* rw) { return wrlock(rw, 0, NULL); }
int pthread_rwlock_trywrlock(pthread_rwlock_t* rw) { return wrlock(rw, 1, NULL); }
int pthread_rwlock_timedwrlock(pthread_rwlock_t* rw, const struct timespec* t) { return wrlock(rw, 0, t); }

int pthread_rwlock_unlock(pthread_rwlock_t* rw) {
    pthread_mutex_lock(&rw->lock);
    if (rw->writer) rw->writer = 0;
    else if (rw->readers) rw->readers--;
    if (!rw->writer && !rw->readers) {
        if (rw->writers_waiting) pthread_cond_signal(&rw->writer_ok);
        else pthread_cond_broadcast(&rw->readers_ok);
    }
    pthread_mutex_unlock(&rw->lock);
    return 0;
}

int pthread_rwlockattr_init(pthread_rwlockattr_t* attr) { memset(attr, 0, sizeof(*attr)); return 0; }
int pthread_rwlockattr_destroy(pthread_rwlockattr_t* attr) { (void)attr; return 0; }
int pthread_rwlockattr_setpshared(pthread_rwlockattr_t* attr, int pshared) { attr->pshared = pshared; return 0; }
int pthread_rwlockattr_getpshared(const pthread_rwlockattr_t* attr, int* pshared) { *pshared = attr->pshared; return 0; }

/* ---- spin locks and barriers ---- */

int pthread_spin_init(pthread_spinlock_t* lock, int pshared) { (void)pshared; *lock = 0; return 0; }
int pthread_spin_destroy(pthread_spinlock_t* lock) { (void)lock; return 0; }
int pthread_spin_lock(pthread_spinlock_t* lock) {
    while (xchg(lock, 1)) sched_yield();   /* one CPU: spinning only delays the holder */
    return 0;
}
int pthread_spin_trylock(pthread_spinlock_t* lock) { return xchg(lock, 1) ? EBUSY : 0; }
int pthread_spin_unlock(pthread_spinlock_t* lock) {
    __sync_lock_release(lock);
    return 0;
}

int pthread_barrier_init(pthread_barrier_t* b, const pthread_barrierattr_t* attr, unsigned int count) {
    (void)attr;
    if (count == 0) return EINVAL;
    memset(b, 0, sizeof(*b));
    b->count = count;
    return 0;
}
int pthread_barrier_destroy(pthread_barrier_t* b) { return b->waiting ? EBUSY : 0; }
int pthread_barrier_wait(pthread_barrier_t* b) {
    pthread_mutex_lock(&b->lock);
    unsigned int phase = b->phase;
    if (++b->waiting == b->count) {
        b->waiting = 0;
        b->phase++;
        pthread_cond_broadcast(&b->cond);
        pthread_mutex_unlock(&b->lock);
        return PTHREAD_BARRIER_SERIAL_THREAD;
    }
    while (b->phase == phase) pthread_cond_wait(&b->cond, &b->lock);
    pthread_mutex_unlock(&b->lock);
    return 0;
}
int pthread_barrierattr_init(pthread_barrierattr_t* attr) { attr->pshared = 0; return 0; }
int pthread_barrierattr_destroy(pthread_barrierattr_t* attr) { (void)attr; return 0; }
int pthread_barrierattr_setpshared(pthread_barrierattr_t* attr, int pshared) { attr->pshared = pshared; return 0; }
int pthread_barrierattr_getpshared(const pthread_barrierattr_t* attr, int* pshared) { *pshared = attr->pshared; return 0; }

/* ---- thread-specific data ---- */

static struct { volatile int used; void (*destructor)(void*); } g_keys[PTHREAD_KEYS_MAX];

int pthread_key_create(pthread_key_t* key, void (*destructor)(void*)) {
    for (unsigned int i = 0; i < PTHREAD_KEYS_MAX; i++) {
        if (cas(&g_keys[i].used, 0, 1) == 0) {
            g_keys[i].destructor = destructor;
            *key = i;
            return 0;
        }
    }
    return EAGAIN;
}

int pthread_key_delete(pthread_key_t key) {
    if (key >= PTHREAD_KEYS_MAX || !g_keys[key].used) return EINVAL;
    g_keys[key].destructor = NULL;
    g_keys[key].used = 0;
    return 0;
}

void* pthread_getspecific(pthread_key_t key) {
    return key < PTHREAD_KEYS_MAX ? current()->specific[key] : NULL;
}

int pthread_setspecific(pthread_key_t key, const void* value) {
    if (key >= PTHREAD_KEYS_MAX || !g_keys[key].used) return EINVAL;
    current()->specific[key] = (void*)value;
    return 0;
}

static void run_key_destructors(struct __pthread* t) {
    for (int round = 0; round < PTHREAD_DESTRUCTOR_ITERATIONS; round++) {
        int ran = 0;
        for (unsigned int i = 0; i < PTHREAD_KEYS_MAX; i++) {
            void* value = t->specific[i];
            void (*destructor)(void*) = g_keys[i].destructor;
            if (!value || !g_keys[i].used) continue;
            t->specific[i] = NULL;
            if (destructor) {
                destructor(value);
                ran = 1;
            }
        }
        if (!ran) break;
    }
}

void __pthread_cleanup_push(struct __pthread_cleanup* c, void (*routine)(void*), void* arg) {
    struct __pthread* t = current();
    c->routine = routine;
    c->arg = arg;
    c->next = t->cleanup;
    t->cleanup = c;
}

void __pthread_cleanup_pop(struct __pthread_cleanup* c, int execute) {
    current()->cleanup = c->next;
    if (execute) c->routine(c->arg);
}

/* ---- semaphores ---- */

int sem_init(sem_t* sem, int pshared, unsigned int value) {
    (void)pshared;
    if (value > SEM_VALUE_MAX) {
        errno = EINVAL;
        return -1;
    }
    sem->value = value;
    sem->waiters = 0;
    return 0;
}

int sem_destroy(sem_t* sem) { (void)sem; return 0; }

static int sem_take(sem_t* sem, int try_only, clockid_t clock, const struct timespec* abstime) {
    for (;;) {
        unsigned int v = sem->value;
        if (v > 0) {
            if (__sync_val_compare_and_swap(&sem->value, v, v - 1) == v) return 0;
            continue;
        }
        if (try_only) {
            errno = EAGAIN;
            return -1;
        }
        unsigned int ms = 0;
        if (abstime) {
            if (abstime->tv_nsec < 0 || abstime->tv_nsec >= 1000000000L) {
                errno = EINVAL;
                return -1;
            }
            if (!(ms = remaining_ms(abstime, clock))) {
                errno = ETIMEDOUT;
                return -1;
            }
        }
        __sync_fetch_and_add(&sem->waiters, 1);
        futex_wait(&sem->value, 0, ms);
        __sync_fetch_and_sub(&sem->waiters, 1);
    }
}

int sem_wait(sem_t* sem) { return sem_take(sem, 0, CLOCK_REALTIME, NULL); }
int sem_trywait(sem_t* sem) { return sem_take(sem, 1, CLOCK_REALTIME, NULL); }
int sem_timedwait(sem_t* sem, const struct timespec* abstime) { return sem_take(sem, 0, CLOCK_REALTIME, abstime); }
int sem_clockwait(sem_t* sem, clockid_t clock, const struct timespec* abstime) {
    return sem_take(sem, 0, clock, abstime);
}

int sem_post(sem_t* sem) {
    if (sem->value >= SEM_VALUE_MAX) {
        errno = EOVERFLOW;
        return -1;
    }
    __sync_fetch_and_add(&sem->value, 1);
    if (sem->waiters) futex_wake(&sem->value, 1);
    return 0;
}

int sem_getvalue(sem_t* sem, int* value) {
    *value = (int)sem->value;
    return 0;
}

sem_t* sem_open(const char* name, int oflag, ...) {
    (void)name; (void)oflag;
    errno = ENOSYS;
    return SEM_FAILED;
}
int sem_close(sem_t* sem) { (void)sem; errno = ENOSYS; return -1; }
int sem_unlink(const char* name) { (void)name; errno = ENOSYS; return -1; }
