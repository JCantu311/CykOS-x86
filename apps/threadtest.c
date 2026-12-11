/* POSIX threads: kernel threads, futex locks, TLS, and the libc pieces
 * that must be thread-safe (errno, malloc, stdio). Linked high (it needs
 * TLS). Prints "threadtest: N failed". */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <threads.h>
#include <time.h>
#include <unistd.h>

static int g_failed;

static void check(int ok, const char* what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_failed++;
}

/* ---- mutex contention ---- */
#define COUNT_THREADS 8
#define COUNT_LOOPS 20000
static pthread_mutex_t g_count_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile long g_counter;

static void* count_worker(void* arg) {
    for (int i = 0; i < COUNT_LOOPS; i++) {
        pthread_mutex_lock(&g_count_lock);
        long v = g_counter;
        if ((i & 255) == 0) sched_yield();   /* invite a switch inside the lock */
        g_counter = v + 1;
        pthread_mutex_unlock(&g_count_lock);
    }
    return (void*)((long)arg * 10);
}

static void test_mutex(void) {
    pthread_t t[COUNT_THREADS];
    int created = 1;
    for (long i = 0; i < COUNT_THREADS; i++)
        if (pthread_create(&t[i], NULL, count_worker, (void*)i) != 0) created = 0;
    long sum = 0;
    for (int i = 0; i < COUNT_THREADS && created; i++) {
        void* r;
        pthread_join(t[i], &r);
        sum += (long)r;
    }
    check(created && g_counter == (long)COUNT_THREADS * COUNT_LOOPS, "8 threads increment under a mutex");
    check(sum == 10 * (0 + 1 + 2 + 3 + 4 + 5 + 6 + 7), "join returns each thread's result");
}

/* ---- condition variable: bounded queue ---- */
#define QSIZE 4
#define ITEMS 500
static pthread_mutex_t g_q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_q_not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_q_not_full = PTHREAD_COND_INITIALIZER;
static int g_queue[QSIZE], g_q_head, g_q_len;

static void* producer(void* arg) {
    (void)arg;
    for (int i = 1; i <= ITEMS; i++) {
        pthread_mutex_lock(&g_q_lock);
        while (g_q_len == QSIZE) pthread_cond_wait(&g_q_not_full, &g_q_lock);
        g_queue[(g_q_head + g_q_len++) % QSIZE] = i;
        pthread_cond_signal(&g_q_not_empty);
        pthread_mutex_unlock(&g_q_lock);
    }
    return NULL;
}

static void* consumer(void* arg) {
    long sum = 0;
    (void)arg;
    for (int i = 0; i < ITEMS; i++) {
        pthread_mutex_lock(&g_q_lock);
        while (g_q_len == 0) pthread_cond_wait(&g_q_not_empty, &g_q_lock);
        sum += g_queue[g_q_head];
        g_q_head = (g_q_head + 1) % QSIZE;
        g_q_len--;
        pthread_cond_signal(&g_q_not_full);
        pthread_mutex_unlock(&g_q_lock);
    }
    return (void*)sum;
}

static void test_cond(void) {
    pthread_t p, c;
    void* sum = NULL;
    int ok = pthread_create(&c, NULL, consumer, NULL) == 0 && pthread_create(&p, NULL, producer, NULL) == 0;
    if (ok) {
        pthread_join(p, NULL);
        pthread_join(c, &sum);
    }
    check(ok && (long)sum == (long)ITEMS * (ITEMS + 1) / 2, "producer/consumer through condition variables");

    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    struct timespec ts, before, after;
    clock_gettime(CLOCK_REALTIME, &before);
    ts = before;
    ts.tv_nsec += 100000000;
    if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    pthread_mutex_lock(&m);
    int r = pthread_cond_timedwait(&cv, &m, &ts);
    pthread_mutex_unlock(&m);
    clock_gettime(CLOCK_REALTIME, &after);
    long ms = (after.tv_sec - before.tv_sec) * 1000 + (after.tv_nsec - before.tv_nsec) / 1000000;
    check(r == ETIMEDOUT && ms >= 90 && ms < 1000, "pthread_cond_timedwait times out after 100 ms");
}

/* ---- TLS and errno ---- */
static __thread int g_tls_value = 42;
static __thread char g_tls_buf[64];

static void* tls_worker(void* arg) {
    int id = (int)(long)arg;
    int ok = g_tls_value == 42 && g_tls_buf[0] == 0;   /* fresh copy of the template */
    g_tls_value = id;
    snprintf(g_tls_buf, sizeof(g_tls_buf), "thread %d", id);
    errno = 1000 + id;
    for (int i = 0; i < 50; i++) sched_yield();
    char want[64];
    snprintf(want, sizeof(want), "thread %d", id);
    ok = ok && g_tls_value == id && strcmp(g_tls_buf, want) == 0 && errno == 1000 + id;
    return (void*)(long)ok;
}

static void test_tls(void) {
    pthread_t t[4];
    g_tls_value = 7;
    errno = 77;
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, tls_worker, (void*)(i + 1));
    long ok = 1;
    for (int i = 0; i < 4; i++) {
        void* r;
        pthread_join(t[i], &r);
        ok = ok && (long)r;
    }
    check(ok && g_tls_value == 7, "each thread has its own __thread variables");
    check(errno == 77, "errno is per thread");
}

/* ---- keys, once, detach, self ---- */
static pthread_key_t g_key;
static volatile int g_destructed;
static void key_destructor(void* v) { if (v == (void*)0x1234) __sync_fetch_and_add(&g_destructed, 1); }
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static volatile int g_once_runs;
static void once_init(void) { g_once_runs++; }
static sem_t g_detach_done;

static void* key_worker(void* arg) {
    (void)arg;
    pthread_once(&g_once, once_init);
    pthread_setspecific(g_key, (void*)0x1234);
    return pthread_getspecific(g_key);
}

static void* detached_worker(void* arg) {
    (void)arg;
    sem_post(&g_detach_done);
    return NULL;
}

static void test_keys(void) {
    pthread_key_create(&g_key, key_destructor);
    pthread_setspecific(g_key, (void*)0x99);
    pthread_t t[3];
    for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, key_worker, NULL);
    int ok = 1;
    for (int i = 0; i < 3; i++) {
        void* r;
        pthread_join(t[i], &r);
        ok = ok && r == (void*)0x1234;
    }
    check(ok && pthread_getspecific(g_key) == (void*)0x99 && g_destructed == 3,
          "thread-specific data and destructors");
    check(g_once_runs == 1, "pthread_once runs once");

    sem_init(&g_detach_done, 0, 0);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int made = 0;
    for (int i = 0; i < 10; i++) {
        pthread_t d;
        if (pthread_create(&d, &attr, detached_worker, NULL) == 0) made++;
    }
    for (int i = 0; i < made; i++) sem_wait(&g_detach_done);
    check(made == 10, "detached threads run and are reclaimed");
    check(pthread_equal(pthread_self(), pthread_self()) && gettid() == getpid(), "pthread_self, gettid");
}

static volatile sig_atomic_t g_thread_signal_seen;
static volatile int g_thread_signal_waiting;
static sem_t g_thread_signal_gate;
static volatile sig_atomic_t g_wtf_signal_phase;
static volatile sig_atomic_t g_wtf_suspend_result;
static volatile sig_atomic_t g_wtf_suspend_errno;
static volatile int g_wtf_thread_ready;
static sem_t g_wtf_suspend_entered;
static sem_t g_wtf_suspend_resumed;

static void record_thread_signal(int signal) {
    g_thread_signal_seen = signal;
}

static void* signal_worker(void* arg) {
    (void)arg;
    g_thread_signal_waiting = 1;
    sem_wait(&g_thread_signal_gate);
    for (int i = 0; i < 10000 && !g_thread_signal_seen; i++) sched_yield();
    return (void*)(long)(g_thread_signal_seen == SIGUSR1);
}

static void test_thread_signal(void) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = record_thread_signal;
    sigemptyset(&action.sa_mask);
    int ok = sigaction(SIGUSR1, &action, NULL) == 0 &&
             sem_init(&g_thread_signal_gate, 0, 0) == 0;
    pthread_t thread;
    if (ok) ok = pthread_create(&thread, NULL, signal_worker, NULL) == 0;
    if (!ok) {
        check(0, "pthread_kill delivers to a blocked non-main thread");
        return;
    }

    while (!g_thread_signal_waiting) sched_yield();
    int sent = pthread_kill(thread, SIGUSR1) == 0;
    sem_post(&g_thread_signal_gate);
    void* result = NULL;
    int joined = pthread_join(thread, &result) == 0;
    check(sent && joined && result == (void*)1,
          "pthread_kill delivers to a blocked non-main thread");
}

static void wtf_suspend_resume_handler(int signal, siginfo_t* info, void* context) {
    (void)info;
    (void)context;
    if (signal != SIGUSR1 || g_wtf_signal_phase) return;

    g_wtf_signal_phase = 1;
    sem_post(&g_wtf_suspend_entered);
    sigset_t mask;
    sigfillset(&mask);
    sigdelset(&mask, SIGUSR1);
    errno = 0;
    g_wtf_suspend_result = sigsuspend(&mask);
    g_wtf_suspend_errno = errno;
    g_wtf_signal_phase = 2;
    sem_post(&g_wtf_suspend_resumed);
}

static void* wtf_suspend_worker(void* arg) {
    (void)arg;
    g_wtf_thread_ready = 1;
    for (int i = 0; i < 10000 && g_wtf_signal_phase != 2; i++) sched_yield();
    return (void*)(long)(g_wtf_signal_phase == 2 &&
                         g_wtf_suspend_result == -1 &&
                         g_wtf_suspend_errno == EINTR);
}

static void test_wtf_signal_suspend_resume(void) {
    struct sigaction action, old_action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = wtf_suspend_resume_handler;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, SIGUSR1);
    int action_installed = sigaction(SIGUSR1, &action, &old_action) == 0;
    int ok = action_installed &&
             sem_init(&g_wtf_suspend_entered, 0, 0) == 0 &&
             sem_init(&g_wtf_suspend_resumed, 0, 0) == 0;
    g_wtf_signal_phase = 0;
    g_wtf_suspend_result = 0;
    g_wtf_suspend_errno = 0;
    g_wtf_thread_ready = 0;
    pthread_t thread;
    if (ok) ok = pthread_create(&thread, NULL, wtf_suspend_worker, NULL) == 0;
    if (!ok) {
        if (action_installed) sigaction(SIGUSR1, &old_action, NULL);
        check(0, "WTF-style SIGUSR1 suspends and resumes a worker thread");
        return;
    }

    while (!g_wtf_thread_ready) sched_yield();
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 3;
    int suspended = pthread_kill(thread, SIGUSR1) == 0 &&
                    sem_timedwait(&g_wtf_suspend_entered, &deadline) == 0;
    if (!suspended) {
        sigaction(SIGUSR1, &old_action, NULL);
        check(0, "WTF-style SIGUSR1 suspends and resumes a worker thread");
        return;
    }

    int resumed = pthread_kill(thread, SIGUSR1) == 0 &&
                  sem_timedwait(&g_wtf_suspend_resumed, &deadline) == 0;
    if (!resumed) {
        sigaction(SIGUSR1, &old_action, NULL);
        check(0, "WTF-style SIGUSR1 suspends and resumes a worker thread");
        return;
    }
    void* result = NULL;
    int joined = pthread_join(thread, &result) == 0;
    sigaction(SIGUSR1, &old_action, NULL);
    check(resumed && joined && result == (void*)1,
          "WTF-style SIGUSR1 suspends and resumes a worker thread");
}

/* ---- pause: returns after a handler, not for an ignored signal ---- */
static volatile int g_pause_state;   /* 1: about to pause, 2: returned */
static volatile int g_pause_result, g_pause_errno, g_pause_seen;

static void pause_handler(int signal) {
    g_pause_seen = signal;
}

static void* pause_worker(void* arg) {
    (void)arg;
    g_pause_state = 1;
    errno = 0;
    g_pause_result = pause();
    g_pause_errno = errno;
    g_pause_state = 2;
    return NULL;
}

static void test_pause(void) {
    struct sigaction action, old_action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = pause_handler;
    sigemptyset(&action.sa_mask);
    g_pause_state = 0;
    g_pause_seen = 0;
    pthread_t thread;
    int ok = sigaction(SIGUSR1, &action, &old_action) == 0;
    if (!ok || pthread_create(&thread, NULL, pause_worker, NULL) != 0) {
        if (ok) sigaction(SIGUSR1, &old_action, NULL);
        check(0, "pause returns after a handler, not for SIGCHLD");
        return;
    }
    while (!g_pause_state) sched_yield();
    usleep(20000);
    /* SIGCHLD's default action ignores it: pause must keep waiting. */
    ok = pthread_kill(thread, SIGCHLD) == 0;
    usleep(50000);
    int still_paused = g_pause_state == 1;
    ok = ok && pthread_kill(thread, SIGUSR1) == 0;
    pthread_join(thread, NULL);
    sigaction(SIGUSR1, &old_action, NULL);
    check(ok && still_paused && g_pause_state == 2 && g_pause_result == -1 &&
          g_pause_errno == EINTR && g_pause_seen == SIGUSR1,
          "pause returns after a handler, not for SIGCHLD");
}

/* ---- many threads in turn: descriptors and stacks are reclaimed ---- */
static void* nop(void* arg) { return arg; }

static void test_many(void) {
    int ok = 1;
    for (long i = 0; i < 200 && ok; i++) {
        pthread_t t;
        void* r;
        ok = pthread_create(&t, NULL, nop, (void*)i) == 0 && pthread_join(t, &r) == 0 && (long)r == i;
    }
    check(ok, "200 threads created and joined in turn");
}

/* ---- many threads alive at once (browsers start well over 64) ---- */
#define ALIVE_THREADS 150
static sem_t g_alive_gate;
static void* alive_worker(void* arg) {
    sem_wait(&g_alive_gate);
    return arg;
}

static void test_many_alive(void) {
    static pthread_t threads[ALIVE_THREADS];
    sem_init(&g_alive_gate, 0, 0);
    int made = 0, joined = 0;
    while (made < ALIVE_THREADS &&
           pthread_create(&threads[made], NULL, alive_worker, (void*)(long)made) == 0) made++;
    for (int i = 0; i < made; i++) sem_post(&g_alive_gate);
    for (int i = 0; i < made; i++) {
        void* r;
        if (pthread_join(threads[i], &r) == 0 && (long)r == i) joined++;
    }
    sem_destroy(&g_alive_gate);
    check(made == ALIVE_THREADS && joined == made, "150 threads alive at once");
}

/* ---- rwlock, barrier, spin, semaphores ---- */
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static pthread_barrier_t g_barrier;
static volatile int g_shared, g_rw_bad, g_serial;

static void* rw_worker(void* arg) {
    long id = (long)arg;
    for (int i = 0; i < 200; i++) {
        if (id == 0) {
            pthread_rwlock_wrlock(&g_rw);
            g_shared = -1;
            sched_yield();
            g_shared = i;
            pthread_rwlock_unlock(&g_rw);
        } else {
            pthread_rwlock_rdlock(&g_rw);
            if (g_shared < 0) g_rw_bad = 1;
            pthread_rwlock_unlock(&g_rw);
        }
    }
    if (pthread_barrier_wait(&g_barrier) == PTHREAD_BARRIER_SERIAL_THREAD) __sync_fetch_and_add(&g_serial, 1);
    return NULL;
}

static void test_rw_barrier(void) {
    pthread_barrier_init(&g_barrier, NULL, 4);
    pthread_t t[4];
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, rw_worker, (void*)i);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    check(!g_rw_bad, "readers never see a writer's half-done update");
    check(g_serial == 1, "pthread_barrier_wait: one serial thread");

    sem_t s;
    sem_init(&s, 0, 2);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 50000000;
    if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    int ok = sem_trywait(&s) == 0 && sem_wait(&s) == 0 && sem_trywait(&s) == -1 && errno == EAGAIN &&
             sem_timedwait(&s, &ts) == -1 && errno == ETIMEDOUT;
    check(ok, "semaphores: trywait, wait, timedwait");
}

/* ---- malloc and stdio from several threads ---- */
static void* alloc_worker(void* arg) {
    long id = (long)arg;
    void* blocks[64] = {0};
    for (int round = 0; round < 300; round++) {
        int i = (round * 7 + (int)id) % 64;
        free(blocks[i]);
        size_t n = 16 + (size_t)((round * 131 + id * 17) % 2000);
        blocks[i] = malloc(n);
        if (!blocks[i]) return (void*)0;
        memset(blocks[i], (int)id, n);
    }
    for (int i = 0; i < 64; i++) free(blocks[i]);
    char line[32];
    snprintf(line, sizeof(line), "worker %ld done", id);
    return (void*)(long)(strlen(line) > 0);
}

static void test_alloc(void) {
    pthread_t t[6];
    for (long i = 0; i < 6; i++) pthread_create(&t[i], NULL, alloc_worker, (void*)i);
    long ok = 1;
    for (int i = 0; i < 6; i++) {
        void* r;
        pthread_join(t[i], &r);
        ok = ok && (long)r;
    }
    void* p = malloc(100000);
    check(ok && p, "malloc/free from 6 threads at once");
    free(p);
}

/* ---- C11 threads ---- */
static int c11_worker(void* arg) { return *(int*)arg * 2; }

static void test_c11(void) {
    thrd_t t;
    int in = 21, out = 0;
    check(thrd_create(&t, c11_worker, &in) == thrd_success && thrd_join(t, &out) == thrd_success && out == 42,
          "C11 thrd_create/thrd_join");
}

/* ---- fork and exit with threads ---- */
static void* sleeper(void* arg) {
    (void)arg;
    for (;;) sleep(1);
    return NULL;
}

static void* spinner(void* arg) {
    (void)arg;
    for (;;) __asm__ volatile("" ::: "memory");
    return NULL;
}

static void test_process(void) {
    pthread_t s;
    pthread_create(&s, NULL, sleeper, NULL);
    pid_t pid = fork();
    if (pid == 0) {
        /* The child has one thread; its own threads work too. */
        pthread_t t;
        void* r = NULL;
        int ok = pthread_create(&t, NULL, nop, (void*)5) == 0 && pthread_join(t, &r) == 0 && r == (void*)5;
        printf("%s", "");   /* stdio usable after fork */
        _exit(ok ? 3 : 4);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    check(pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 3, "fork in a threaded process");

    /* A child whose threads are still running (asleep and spinning) when
     * main returns: the process ends anyway. */
    pid = fork();
    if (pid == 0) {
        pthread_t a, b;
        pthread_create(&a, NULL, sleeper, NULL);
        pthread_create(&b, NULL, spinner, NULL);
        usleep(50000);
        exit(9);
    }
    status = 0;
    waitpid(pid, &status, 0);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 9, "exit ends a process whose threads still run");
}

int main(void) {
    test_mutex();
    test_cond();
    test_tls();
    test_keys();
    test_thread_signal();
    test_wtf_signal_suspend_resume();
    test_pause();
    test_many();
    test_many_alive();
    test_rw_barrier();
    test_alloc();
    test_c11();
    test_process();
    printf("threadtest: %d failed\n", g_failed);
    return g_failed != 0;   /* the sleeper thread is still running: exit ends it */
}
