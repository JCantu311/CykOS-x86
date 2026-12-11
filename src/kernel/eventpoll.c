/* eventfd and epoll.
 *
 * eventfd: a 64-bit counter. write adds to it, read returns it and resets it
 * to zero (or, with EFD_SEMAPHORE, returns 1 and decrements it). Reads block
 * while it is zero and writes while adding would pass 0xFFFFFFFFFFFFFFFE.
 *
 * epoll: an interest list of descriptor numbers of the process that uses it.
 * epoll_wait asks each entry's descriptor for its poll(2) state, the way
 * poll() does, so epoll works on every kind of descriptor that poll does.
 * Level-triggered by default; EPOLLET reports an entry only when it gains
 * readiness it did not have when last reported, and EPOLLONESHOT disables an
 * entry after one report until EPOLL_CTL_MOD. The list grows as needed.
 *
 * Limits: entries name descriptor numbers, not open files, so an entry
 * follows whatever the number refers to in the calling process; an entry
 * whose descriptor was closed is dropped at the next epoll_wait. A forked
 * child shares the epoll set but evaluates the numbers in its own table.
 *
 * Objects are allocated with kmalloc (they outlive the foreground program
 * when descriptors are shared) and reference-counted by their descriptors.
 * The kernel runs one CPU and syscalls are not preempted; SMP support will
 * need a lock per object here. */

#include "eventpoll.h"
#include "heap.h"
#include "cykastd.h"

#define EP_EINVAL 22
#define EP_EAGAIN 11
#define EP_EEXIST 17
#define EP_ENOENT 2
#define EP_ENOMEM 12

#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3

#define EPOLLIN      0x001u
#define EPOLLPRI     0x002u
#define EPOLLOUT     0x004u
#define EPOLLERR     0x008u
#define EPOLLHUP     0x010u
#define EPOLLNVAL    0x020u
#define EPOLLRDNORM  0x040u
#define EPOLLRDHUP   0x2000u
#define EPOLLONESHOT (1u << 30)
#define EPOLLET      (1u << 31)
#define EPOLL_FLAGS  (EPOLLONESHOT | EPOLLET | (1u << 28) /* EPOLLEXCLUSIVE */ | (1u << 29) /* EPOLLWAKEUP */)

struct eventfd {
    int refs;
    unsigned int flags;
    unsigned long long count;
};

struct epoll {
    int refs;
    unsigned int count, capacity;
    epoll_item_t* items;
};

/* ---- eventfd ---------------------------------------------------------- */

eventfd_t* eventfd_create(unsigned int initial, unsigned int flags) {
    eventfd_t* e = (eventfd_t*)kcalloc(1, sizeof(*e));
    if (!e) return 0;
    e->refs = 1;
    e->flags = flags;
    e->count = initial;
    return e;
}

void eventfd_ref(eventfd_t* e) {
    if (e) e->refs++;
}

void eventfd_unref(eventfd_t* e) {
    if (e && --e->refs <= 0) free(e);
}

int eventfd_read(eventfd_t* e, void* buf, unsigned int count) {
    if (count < 8u) return -EP_EINVAL;
    if (!e->count) return -EP_EAGAIN;
    unsigned long long value = e->count;
    if (e->flags & EVENTFD_SEMAPHORE) {
        value = 1;
        e->count--;
    } else {
        e->count = 0;
    }
    memcpy(buf, &value, 8);
    return 8;
}

int eventfd_write(eventfd_t* e, const void* buf, unsigned int count) {
    unsigned long long value;
    if (count < 8u) return -EP_EINVAL;
    memcpy(&value, buf, 8);
    if (value == 0xFFFFFFFFFFFFFFFFull) return -EP_EINVAL;
    if (value > 0xFFFFFFFFFFFFFFFEull - e->count) return -EP_EAGAIN;
    e->count += value;
    return 8;
}

int eventfd_poll(const eventfd_t* e) {
    int ev = 0;
    if (e->count) ev |= EPOLLIN;
    if (e->count < 0xFFFFFFFFFFFFFFFEull) ev |= EPOLLOUT;
    return ev;
}

/* ---- epoll ------------------------------------------------------------ */

epoll_t* epoll_create(void) {
    epoll_t* ep = (epoll_t*)kcalloc(1, sizeof(*ep));
    if (!ep) return 0;
    ep->refs = 1;
    return ep;
}

void epoll_ref(epoll_t* ep) {
    if (ep) ep->refs++;
}

void epoll_unref(epoll_t* ep) {
    if (!ep || --ep->refs > 0) return;
    if (ep->items) free(ep->items);
    free(ep);
}

static int epoll_find(const epoll_t* ep, int fd) {
    for (unsigned int i = 0; i < ep->count; i++) {
        if (ep->items[i].fd == fd) return (int)i;
    }
    return -1;
}

static void epoll_remove_at(epoll_t* ep, unsigned int i) {
    ep->items[i] = ep->items[--ep->count];
}

int epoll_control(epoll_t* ep, int op, int fd, unsigned int events, unsigned int data_lo,
                  unsigned int data_hi) {
    int i = epoll_find(ep, fd);
    switch (op) {
        case EPOLL_CTL_ADD:
            if (i >= 0) return -EP_EEXIST;
            if (ep->count == ep->capacity) {
                unsigned int capacity = ep->capacity ? ep->capacity * 2u : 8u;
                epoll_item_t* items = (epoll_item_t*)kmalloc(capacity * sizeof(*items));
                if (!items) return -EP_ENOMEM;
                if (ep->items) {
                    memcpy(items, ep->items, ep->count * sizeof(*items));
                    free(ep->items);
                }
                ep->items = items;
                ep->capacity = capacity;
            }
            i = (int)ep->count++;
            ep->items[i].fd = fd;
            /* fall through to set the entry */
            /* FALLTHROUGH */
        case EPOLL_CTL_MOD:
            if (i < 0) return -EP_ENOENT;
            ep->items[i].events = events | EPOLLERR | EPOLLHUP;
            ep->items[i].data_lo = data_lo;
            ep->items[i].data_hi = data_hi;
            ep->items[i].ready = 0;
            ep->items[i].disabled = 0;
            return 0;
        case EPOLL_CTL_DEL:
            if (i < 0) return -EP_ENOENT;
            epoll_remove_at(ep, (unsigned int)i);
            return 0;
        default:
            return -EP_EINVAL;
    }
}

int epoll_peek(const epoll_t* ep, int (*poll_fd)(int fd)) {
    for (unsigned int i = 0; i < ep->count; i++) {
        const epoll_item_t* it = &ep->items[i];
        if (it->disabled) continue;
        int state = poll_fd(it->fd);
        if (state & EPOLLNVAL) continue;
        unsigned int ready = (unsigned int)state & (it->events & ~EPOLL_FLAGS);
        if (it->events & EPOLLET) ready &= ~it->ready;
        if (ready) return 1;
    }
    return 0;
}

int epoll_collect(epoll_t* ep, unsigned char* out, int max, int (*poll_fd)(int fd)) {
    int n = 0;
    unsigned int i = 0;
    while (i < ep->count && n < max) {
        epoll_item_t* it = &ep->items[i];
        int state = poll_fd(it->fd);
        if (state & EPOLLNVAL) {      /* the descriptor was closed */
            epoll_remove_at(ep, i);
            continue;
        }
        unsigned int ready = (unsigned int)state & (it->events & ~EPOLL_FLAGS);
        if (ready & EPOLLIN) ready |= it->events & EPOLLRDNORM;
        unsigned int report = ready;
        if (it->events & EPOLLET) report = ready & ~it->ready;
        it->ready = ready;
        if (report && !it->disabled) {
            unsigned char* ev = out + n * 12;
            unsigned int bits = (it->events & EPOLLET) ? ready : report;
            memcpy(ev, &bits, 4);
            memcpy(ev + 4, &it->data_lo, 4);
            memcpy(ev + 8, &it->data_hi, 4);
            n++;
            if (it->events & EPOLLONESHOT) it->disabled = 1;
        }
        i++;
    }
    return n;
}
