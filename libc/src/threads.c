/* C11 <threads.h> over POSIX threads. */
#include <threads.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

static int result_of(int r) {
    return r == 0 ? thrd_success : r == ENOMEM ? thrd_nomem : r == ETIMEDOUT ? thrd_timedout :
           r == EBUSY ? thrd_busy : thrd_error;
}

struct start { thrd_start_t func; void* arg; };

static void* trampoline(void* p) {
    struct start s = *(struct start*)p;
    free(p);
    return (void*)(intptr_t)s.func(s.arg);
}

int thrd_create(thrd_t* thr, thrd_start_t func, void* arg) {
    struct start* s = malloc(sizeof(*s));
    if (!s) return thrd_nomem;
    s->func = func;
    s->arg = arg;
    int r = pthread_create(thr, NULL, trampoline, s);
    if (r) free(s);
    return result_of(r);
}

int thrd_equal(thrd_t a, thrd_t b) { return pthread_equal(a, b); }
thrd_t thrd_current(void) { return pthread_self(); }
int thrd_sleep(const struct timespec* duration, struct timespec* remaining) {
    return nanosleep(duration, remaining) == 0 ? 0 : (errno == EINTR ? -1 : -2);
}
void thrd_yield(void) { sched_yield(); }
void thrd_exit(int result) { pthread_exit((void*)(intptr_t)result); }
int thrd_detach(thrd_t thr) { return result_of(pthread_detach(thr)); }
int thrd_join(thrd_t thr, int* result) {
    void* value;
    int r = pthread_join(thr, &value);
    if (!r && result) *result = (int)(intptr_t)value;
    return result_of(r);
}

int mtx_init(mtx_t* mtx, int type) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (type & mtx_recursive) pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    return result_of(pthread_mutex_init(mtx, &attr));
}
int mtx_lock(mtx_t* mtx) { return result_of(pthread_mutex_lock(mtx)); }
int mtx_timedlock(mtx_t* mtx, const struct timespec* ts) { return result_of(pthread_mutex_timedlock(mtx, ts)); }
int mtx_trylock(mtx_t* mtx) { return result_of(pthread_mutex_trylock(mtx)); }
int mtx_unlock(mtx_t* mtx) { return result_of(pthread_mutex_unlock(mtx)); }
void mtx_destroy(mtx_t* mtx) { pthread_mutex_destroy(mtx); }

void call_once(once_flag* flag, void (*func)(void)) { pthread_once(flag, func); }

int cnd_init(cnd_t* cond) { return result_of(pthread_cond_init(cond, NULL)); }
int cnd_signal(cnd_t* cond) { return result_of(pthread_cond_signal(cond)); }
int cnd_broadcast(cnd_t* cond) { return result_of(pthread_cond_broadcast(cond)); }
int cnd_wait(cnd_t* cond, mtx_t* mtx) { return result_of(pthread_cond_wait(cond, mtx)); }
int cnd_timedwait(cnd_t* cond, mtx_t* mtx, const struct timespec* ts) {
    return result_of(pthread_cond_timedwait(cond, mtx, ts));
}
void cnd_destroy(cnd_t* cond) { pthread_cond_destroy(cond); }

int tss_create(tss_t* key, tss_dtor_t dtor) { return result_of(pthread_key_create(key, dtor)); }
void* tss_get(tss_t key) { return pthread_getspecific(key); }
int tss_set(tss_t key, void* value) { return result_of(pthread_setspecific(key, value)); }
void tss_delete(tss_t key) { pthread_key_delete(key); }
