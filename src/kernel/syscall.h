#ifndef SYSCALL_H
#define SYSCALL_H

#include "idt.h"

/* System call numbers: the user ABI header shared with the C library. */
#include "../../libc/include/cykos/syscall.h"
/* Error numbers: system calls fail with -E... */
#include "../../libc/include/cykos/errno.h"

// File descriptor constants
#define FD_STDIN          0
#define FD_STDOUT         1
#define FD_STDERR         2

void syscall_init(void);
void syscall_pipe_begin(const char* input, unsigned int input_len, char* output, unsigned int output_capacity);
unsigned int syscall_pipe_end(void);
unsigned int syscall_pipe_write(const char* data, unsigned int length);
int syscall_pipe_read(char* data, unsigned int length);
int syscall_pipe_active(void);
int syscall_pipe_output_active(void);
/* Standard error while a shell pipe is active. */
#define SYSCALL_PIPE_ERR_CONSOLE 0
#define SYSCALL_PIPE_ERR_DISCARD 1
#define SYSCALL_PIPE_ERR_OUTPUT  2   /* into the stdout pipe (2>&1) */
#define SYSCALL_PIPE_ERR_BUFFER  3   /* into err (2>file) */
/* A growing buffer in page frames for what a pipeline stage or redirection
 * writes (syscall.c). limit is in bytes; 0 makes a spool that discards. */
typedef struct syscall_spool syscall_spool_t;
syscall_spool_t* syscall_spool_create(unsigned int limit);
void syscall_spool_destroy(syscall_spool_t* spool);
unsigned int syscall_spool_length(const syscall_spool_t* spool);
/* The limit was reached or memory ran out: data was dropped. */
int syscall_spool_full(const syscall_spool_t* spool);
unsigned int syscall_spool_read(const syscall_spool_t* spool, unsigned int offset, void* out, unsigned int n);
int syscall_spool_write_file(const char* path, const syscall_spool_t* spool, int append);
/* Copies SRC over DST (any size): bytes copied, or -1. */
int syscall_copy_file(const char* src, const char* dst);
/* Mirrored by PipeState in src/user/shell.rs. */
typedef struct {
    const char* input;
    unsigned int input_len;
    unsigned int input_pos;
    char* output;
    unsigned int output_capacity;
    unsigned int output_len;
    int active;
    int err_mode;
    char* err;
    unsigned int err_capacity;
    unsigned int err_len;
    /* When set, these stand in for input, output and err. */
    syscall_spool_t* input_spool;
    syscall_spool_t* output_spool;
    syscall_spool_t* err_spool;
} syscall_pipe_state_t;
/* Writes to standard error, following the shell's redirection (2>file,
 * 2>/dev/null, 2>&1) like a program's write(2, ...). */
void syscall_write_stderr(const char* data, unsigned int length);
void syscall_pipe_get_state(syscall_pipe_state_t* state);
void syscall_pipe_set_state(const syscall_pipe_state_t* state);
void syscall_flush_deferred_console(void);
/* Releases the display server's hold on the screen and returns to text mode. */
void syscall_restore_console(void);
/* Ends the current forked user task after a CPU exception (does not return). */
void syscall_exit_faulted_task(registers_t* regs) __attribute__((noreturn));
/* Ends the current forked task if it was asked to (sched_kill_user_tasks)
 * and `regs` returns to user mode. */
void syscall_exit_if_killed(registers_t* regs);
void syscall_close_process_fds(unsigned int owner);
/* Closes a descriptor that was in flight on an AF_UNIX socket (unixsock.c). */
void syscall_release_inflight(int handle);
/* Stops the processes using the slave of pty `id`, except `spare` and
 * `spare2`, with `exit_status` (pty.c: interrupt keys and hang-ups). */
void syscall_pty_stop_users(int id, unsigned int spare, unsigned int spare2, int exit_status);

#endif // SYSCALL_H
