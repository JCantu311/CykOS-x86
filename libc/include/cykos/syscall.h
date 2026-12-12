#ifndef _CYKOS_SYSCALL_H
#define _CYKOS_SYSCALL_H

#ifdef __cplusplus
extern "C" {
#endif

/* CykOS system call numbers: the single definition of the int 0x80 ABI.
 * Shared by the kernel (src/kernel/syscall.h), the C library, C programs and
 * ports. Arguments go in ebx, ecx, edx, esi; the result returns in eax.
 * Numbers follow Linux i386 where the call has a Linux equivalent. */

#define SYS_EXIT          1 /* Terminate current process / return to shell */
#define SYS_FORK          2 /* POSIX fork() */
#define SYS_WAIT          7 /* Reap the most recently exited foreground process */
#define SYS_READ          3 /* Read from file descriptor or stdin (keyboard) */
#define SYS_WRITE         4 /* Write to file descriptor or stdout (console) */
#define SYS_OPEN          5 /* Open file on FAT16 */
#define SYS_CLOSE         6 /* Close file descriptor */
#define SYS_UNLINK        10 /* POSIX unlink(path) */
#define SYS_EXECVE        11 /* POSIX execve(path, argv, envp) */
#define SYS_CHDIR         12 /* POSIX chdir(path) */
#define SYS_LSEEK         19 /* POSIX lseek(fd, offset, whence) */
#define SYS_GETPID        20 /* POSIX getpid() */
#define SYS_GETPPID       64 /* POSIX getppid() */
#define SYS_DUP           41 /* POSIX dup(oldfd) */
#define SYS_PIPE          42 /* POSIX pipe(pipefd[2]) */
#define SYS_UMASK         60 /* POSIX umask(mask) */
#define SYS_DUP2          63 /* POSIX dup2(oldfd, newfd) */
#define SYS_FCNTL         55 /* POSIX fcntl(fd, cmd, arg) */
#define SYS_FLOCK         143 /* BSD flock(fd, operation) */
#define SYS_IOCTL         54 /* Linux ioctl(fd, request, arg): terminal requests on fds 0-2 */
#define SYS_WAITPID       114 /* POSIX waitpid(pid, status, options) */
#define SYS_MKDIR         39 /* POSIX mkdir(path, mode) */
#define SYS_RMDIR         40 /* POSIX rmdir(path) */
#define SYS_BRK           45 /* Dynamic memory expansion (heap management) */
#define SYS_CLEAR         100 /* Clear screen */
#define SYS_SET_CURSOR    101 /* Position text cursor (col, row) */
#define SYS_GET_KEY       102 /* Read single character (blocking) */
#define SYS_HAS_KEY       103 /* Poll if key is pressed */
#define SYS_SLEEP         104 /* Sleep for specified seconds */
#define SYS_FAT_READ      105 /* Convenience read file by name */
#define SYS_FAT_WRITE     106 /* Convenience write file by name */
#define SYS_FAT_DELETE    107 /* Delete file by name */
#define SYS_STAT          108 /* POSIX stat(path, statbuf) */
#define SYS_FSTAT         109 /* POSIX fstat(fd, statbuf) */
#define SYS_CYK_MKDIR     118 /* Legacy CykOS mkdir(path) */
#define SYS_CYK_RMDIR     119 /* Legacy CykOS rmdir(path) */
#define SYS_CYK_CHDIR     120 /* Legacy CykOS chdir(path) */
#define SYS_CYK_GETCWD    121 /* Legacy CykOS getcwd(buf, max), returns length */
#define SYS_SBRK          112 /* CykOS sbrk(increment) extension */
#define SYS_GETCWD        183 /* Linux i386 getcwd(buf, size), returns buf */
#define SYS_SOUND_TONE    184 /* CykOS sound_tone(freq, ms) */
#define SYS_SOUND_CHIME   185 /* CykOS sound_chime() */
#define SYS_SOUND_SET_VOLUME 192 /* CykOS sound_set_volume(volume) */
#define SYS_SOUND_PLAY_SAMPLE 193 /* CykOS sound_play_sample(data, len, freq_hz) */
#define SYS_SOUND_STOP    194 /* CykOS sound_stop() */
#define SYS_SOUND_GET_CAPS 195 /* CykOS sound_get_caps() */
#define SYS_MSLEEP        186 /* CykOS msecwait(ms) */
#define SYS_GFX_MODE      187 /* CykOS gfx mode: 0=text, 1=VGA 640x480x16, 2=VGA 320x200x256 */
#define SYS_GFX_PUTPIXEL  188 /* CykOS gfx put pixel (arg1 = x, arg2 = y, arg3 = color) */
#define SYS_GFX_RECT      189 /* CykOS gfx fill rect (arg1 = packed (x<<16)|y, arg2 = packed (w<<16)|h, arg3 = color) */
#define SYS_GFX_CLEAR     190 /* CykOS gfx clear screen (arg1 = color) */
#define SYS_GFX_FRAMEBUF  191 /* Returns the active linear framebuffer when the mode has one */
#define SYS_GFX_INFO      196 /* arg1 = cyk_display_info_t* */
#define SYS_GFX_BITMAP    197 /* arg1 = packed signed x/y, arg2 = cyk_bitmap_t* */
#define SYS_TRY_GET_KEY   198 /* non-blocking translated keyboard input; -1 if none */
#define SYS_GFX_PALETTE   199 /* arg1 = packed first/count, arg2 = RGB8 triples */
#define SYS_TRY_KEY_EVENT 200 /* Non-blocking keydown/keyup event for interactive apps */
#define SYS_GET_TICKS_MS  201 /* Monotonic milliseconds from the PIT clock */
#define SYS_PRINT_CHAR    202 /* Write one character to stdout */
#define SYS_PRINT_STRING  203 /* Write a NUL-terminated string to stdout (max 4 KiB) */
#define SYS_CLEAR_SCREEN  204 /* Clear the text console */
#define SYS_VFS_READ_FILE 205 /* Read a file by path into an application buffer */
#define SYS_VFS_WRITE_FILE 206 /* Write a file by path from an application buffer */
#define SYS_TEXT_WRITE_CELL 207 /* Write one text cell at (col,row), packed args */
#define SYS_DLOPEN        208 /* Load ELF shared library into current process */
#define SYS_DLSYM         209 /* Resolve symbol in loaded shared library */
#define SYS_DLCLOSE       210 /* Close shared library handle */
#define SYS_DL_INIT_NEXT  252 /* () -> address of the next library constructor to run, or 0 */
#define SYS_MMAP          211 /* Anonymous virtual memory mapping */
#define SYS_MUNMAP        212 /* Unmap virtual memory range */
#define SYS_LISTDIR       213 /* List directory entries into user buffer */
#define SYS_LISTDIR_FROM  214 /* The same, starting at entry arg4 */
#define SYS_THREAD_CREATE 215 /* (eip, esp, tls_base): start a thread; returns its TID */
#define SYS_THREAD_EXIT   216 /* (clear_tid): store 0 there, futex-wake it, end the thread */
#define SYS_FUTEX         217 /* (addr, op, value, timeout_ms): FUTEX_WAIT 0 / FUTEX_WAKE 1 */
#define SYS_GETTID        218 /* thread ID (the PID for a process's first thread) */
#define SYS_MPROTECT      125 /* (addr, length, prot), as Linux i386 */
#define SYS_MADVISE       219 /* (addr, length, advice), as Linux i386 */
#define SYS_MEMINFO       243 /* (unsigned[2]): physical pages, free pages */
#define SYS_CHMOD         15
#define SYS_CHOWN         182
#define SYS_ACCESS        33
#define SYS_GETUID        24
#define SYS_GETGID        47
#define SYS_SETUID        23
#define SYS_SETGID        46
#define SYS_YIELD         158 /* POSIX sched_yield() */

/* BSD sockets (IPv4). Calls with more than four arguments take a pointer to */
/* an argument block; the layouts are documented next to their handlers. */
#define SYS_SOCKET        220 /* socket(domain, type, protocol) */
#define SYS_BIND          221 /* bind(fd, addr, addrlen) */
#define SYS_CONNECT       222 /* connect(fd, addr, addrlen) */
#define SYS_LISTEN        223 /* listen(fd, backlog) */
#define SYS_ACCEPT        224 /* accept(fd, addr, addrlen*) */
#define SYS_SENDTO        225 /* sendto(args*) */
#define SYS_RECVFROM      226 /* recvfrom(args*) */
#define SYS_SHUTDOWN      227 /* shutdown(fd, how) */
#define SYS_SETSOCKOPT    228 /* setsockopt(args*) */
#define SYS_GETSOCKOPT    229 /* getsockopt(args*) */
#define SYS_GETSOCKNAME   230 /* getsockname(fd, addr, addrlen*) */
#define SYS_GETPEERNAME   231 /* getpeername(fd, addr, addrlen*) */
#define SYS_POLL          232 /* poll(fds, nfds, timeout_ms) */
#define SYS_NET_RESOLVE   233 /* resolve(hostname, uint32* ipv4_out_network_order) */
#define SYS_SOUND_STREAM_OPEN   234 /* (rate_hz) -> actual rate, or -ENODEV */
#define SYS_SOUND_STREAM_WRITE  235 /* (s16 stereo frames, bytes) -> bytes accepted */
#define SYS_SOUND_STREAM_QUEUED 236 /* () -> bytes queued and not yet played */
#define SYS_SOUND_STREAM_CLOSE  237 /* () -> 0 */
#define SYS_SOUND_SPEAKER       238 /* (frequency_hz; 0 = off) -> 0, or -ENODEV */
#define SYS_MOUSE_POLL    239 /* (cyk_mouse_state_t*) -> 0, or -ENODEV without a mouse */
#define SYS_FSYNC         240 /* fsync(fd): flush the filesystem; -EBADF, -EIO */
#define SYS_GFX_MAP       241 /* (unsigned* size_out) -> user address of the framebuffer of the
                                 active 32-bit mode; the caller then owns the screen until
                                 SYS_GFX_UNMAP or exit. -EBUSY, -EINVAL (no linear mode), -ENODEV */
#define SYS_GFX_UNMAP     242 /* () -> 0: unmap the framebuffer and release the screen */
#define SYS_TRUNCATE      92 /* Linux truncate(path, length) */
#define SYS_FTRUNCATE     93 /* Linux ftruncate(fd, length) */
#define SYS_RENAME        38 /* Linux rename(old, new): 0 or -errno */
#define SYS_SYNC          36 /* Linux sync(): flush all filesystem writes */
#define SYS_REBOOT        88 /* Linux reboot(magic, magic2, cmd): ends the other programs, syncs, then
                                powers off (RB_POWER_OFF, RB_HALT_SYSTEM) or restarts (RB_AUTOBOOT) */
#define SYS_TIME          13 /* Linux time(time_t*): seconds since 1970 (UTC) */
#define SYS_GETTIMEOFDAY  78 /* Linux gettimeofday(timeval*, timezone*) */
#define SYS_CLOCK_GETTIME 265 /* Linux clock_gettime(clockid, timespec*) */
#define SYS_GETRANDOM     355 /* Linux getrandom(buf, len, flags) */
#define SYS_MMAP_ARGS     90  /* Linux old_mmap(unsigned args[6]: addr, length, prot, flags, fd,
                                 offset) -> address or -errno; anonymous, MAP_SHARED and shared
                                 memory objects */
#define SYS_SOCKETPAIR    360 /* Linux socketpair(domain, type, protocol, int sv[2]): AF_UNIX */
#define SYS_SENDMSG       370 /* Linux sendmsg(fd, msghdr*, flags): SCM_RIGHTS on AF_UNIX */
#define SYS_RECVMSG       372 /* Linux recvmsg(fd, msghdr*, flags) */
#define SYS_MEMFD_CREATE  356 /* Linux memfd_create(name, flags) -> fd of an empty shared memory
                                 object */
#define SYS_SIGACTION    244 /* (signal, action*, old_action*) */
#define SYS_SIGPROCMASK  245 /* (how, set*, old_set*) */
#define SYS_SIGPENDING   246 /* (set*) */
#define SYS_SIGSUSPEND   247 /* (mask*) */
#define SYS_SIGRETURN    248 /* Restores the interrupted user context */
#define SYS_TKILL        249 /* (tid, signal): thread-directed signal */
#define SYS_KILL         250 /* (pid, signal): process-directed signal */
#define SYS_NET_INFO     253 /* (cyk_net_info_t*) -> 0; -ENODEV without a network card (cykos/netinfo.h) */
#define SYS_EPOLL_CREATE 254 /* Linux epoll_create(size > 0) */
#define SYS_EPOLL_CTL    255 /* Linux epoll_ctl(epfd, op, fd, struct epoll_event*) */
#define SYS_EPOLL_WAIT   256 /* Linux epoll_wait(epfd, events*, maxevents, timeout_ms) */
#define SYS_EVENTFD2     328 /* Linux eventfd2(initval, EFD_* flags) */
#define SYS_EPOLL_CREATE1 329 /* Linux epoll_create1(EPOLL_CLOEXEC or 0) */
#define SYS_TLS_MODULE_INFO 251 /* (module_id, cykos_tls_module_info_t*) */
#define SYS_STATFS       257 /* (path or 0, fd when path is 0, cyk_statfs_t*) -> 0 or -errno:
                                the space on the volume holding the file */

typedef struct {
    unsigned int block_size;
    unsigned int blocks;
    unsigned int free_blocks;
    unsigned int available;   /* free blocks an ordinary user may take */
    unsigned int files;
    unsigned int free_files;
    unsigned int name_max;
    unsigned int flags;       /* CYK_STATFS_READ_ONLY */
} cyk_statfs_t;

#define CYK_STATFS_READ_ONLY 1u

typedef struct {
    unsigned int image;
    unsigned int file_size;
    unsigned int memory_size;
    unsigned int alignment;
} cykos_tls_module_info_t;

#define CYKOS_TLS_MAIN_MODULE 1u
#define CYKOS_TLS_DSO_MODULE_BASE 2u

#ifdef __cplusplus
}
#endif

#endif /* _CYKOS_SYSCALL_H */
