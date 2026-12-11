#ifndef CYKOS_UNIXSOCK_H
#define CYKOS_UNIXSOCK_H

/* AF_UNIX sockets: SOCK_STREAM, SOCK_DGRAM and SOCK_SEQPACKET between
 * processes on this machine, named by a path or an abstract name, or made in
 * pairs. Messages can carry descriptors (SCM_RIGHTS). Functions return 0 (or
 * a byte count) or a negative errno; sockets are identified by an index. */

#define UNIX_SOCK_STREAM    1
#define UNIX_SOCK_DGRAM     2
#define UNIX_SOCK_SEQPACKET 5

#define UNIX_MAX_FDS    32          /* descriptors in one message */
#define UNIX_ADDR_MAX   110         /* bytes of a name */
#define UNIX_QUEUE_SIZE 65536u      /* bytes a socket can have waiting to be read */

#define UNIX_RECV_PEEK     1
#define UNIX_RECV_TRUNC    2        /* report the real length of a longer datagram */
#define UNIX_MSG_TRUNC  0x20        /* msg_flags: datagram cut short */

/* A name: a normalised absolute path, or for the abstract namespace a 0
 * byte followed by the name. len 0: unnamed. */
typedef struct {
    unsigned int len;
    unsigned char bytes[UNIX_ADDR_MAX];
} unix_addr_t;

typedef struct {
    void* base;          /* memory of the calling process */
    unsigned int len;
} unix_iov_t;

typedef struct {
    unsigned int pid, uid, gid;
} unix_cred_t;

int unix_create(int type, int* id_out);
int unix_pair(int type, int* a_out, int* b_out);
void unix_ref(int id);
void unix_unref(int id);
int unix_type(int id);
int unix_is_listening(int id);

int unix_bind(int id, const unix_addr_t* addr);
int unix_listen(int id, int backlog);
int unix_connect(int id, const unix_addr_t* addr, int nonblock);
int unix_accept(int id, int nonblock, int* id_out);
int unix_shutdown(int id, int how);

/* Sends the data of `iov` with `nfds` in-flight descriptor handles (see
 * syscall_release_inflight), which the message owns once this succeeds.
 * `dest` addresses a datagram (0: the connected peer). */
int unix_send(int id, const unix_iov_t* iov, int iovcnt, const int* fds, int nfds,
              const unix_addr_t* dest, int nonblock);
/* Receives into `iov`. The handles of descriptors that came with the data
 * are stored in fds_out (UNIX_MAX_FDS entries) and become the caller's;
 * `from` (optional) gets the sender's name. Returns the bytes received. */
int unix_recv(int id, const unix_iov_t* iov, int iovcnt, int flags, int nonblock,
              int* fds_out, int* nfds_out, unix_addr_t* from, int* msg_flags_out);

int unix_name(int id, int peer, unix_addr_t* out);
int unix_peer_cred(int id, unix_cred_t* out);
int unix_poll(int id);
/* unlink(2) of a path a socket is bound to: the name is released. */
int unix_unlink_name(const unix_addr_t* addr);
/* Whether a socket is bound to the name (stat() shows it as a socket). */
int unix_name_bound(const unix_addr_t* addr);

#endif
