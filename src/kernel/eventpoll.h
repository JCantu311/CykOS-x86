#ifndef EVENTPOLL_H
#define EVENTPOLL_H

/* eventfd and epoll objects (Linux semantics, see eventpoll.c). The
 * descriptor glue (read, write, poll, close, dup) is in syscall.c. */

typedef struct eventfd eventfd_t;
typedef struct epoll epoll_t;

#define EVENTFD_SEMAPHORE 1u

eventfd_t* eventfd_create(unsigned int initial, unsigned int flags);
void eventfd_ref(eventfd_t* e);
void eventfd_unref(eventfd_t* e);
/* 8-byte counter reads and writes: the byte count, -EINVAL or -EAGAIN when
 * the call would block (the caller waits and retries). */
int eventfd_read(eventfd_t* e, void* buf, unsigned int count);
int eventfd_write(eventfd_t* e, const void* buf, unsigned int count);
int eventfd_poll(const eventfd_t* e);

/* Interest-list entry as stored; `ready` is the last readiness reported,
 * for edge-triggered entries. */
typedef struct {
    int fd;
    unsigned int events;
    unsigned int data_lo, data_hi;
    unsigned int ready;
    int disabled;   /* EPOLLONESHOT entry that has fired */
} epoll_item_t;

epoll_t* epoll_create(void);
void epoll_ref(epoll_t* ep);
void epoll_unref(epoll_t* ep);
/* op is EPOLL_CTL_ADD/DEL/MOD; returns 0 or -errno. */
int epoll_control(epoll_t* ep, int op, int fd, unsigned int events, unsigned int data_lo,
                  unsigned int data_hi);
/* Whether epoll_collect would report something, without changing state. */
int epoll_peek(const epoll_t* ep, int (*poll_fd)(int fd));
/* Collects up to `max` ready entries into `out` (struct epoll_event, 12 bytes
 * each on i386). poll_fd gives an entry's current poll(2) bits. */
int epoll_collect(epoll_t* ep, unsigned char* out, int max, int (*poll_fd)(int fd));

#endif
