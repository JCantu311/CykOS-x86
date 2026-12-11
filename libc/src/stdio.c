/* Buffered stdio streams.
 *
 * Every stream owns one buffer used for reading or writing; read+write
 * streams switch direction by flushing pending output or discarding unread
 * input (seeking the descriptor back). stdout is line buffered when it is a
 * terminal, stderr is unbuffered, and before a line-buffered or unbuffered
 * stream reads from its descriptor all line-buffered output is flushed, so
 * prompts appear before input is awaited. Open streams are kept in a list so
 * that fflush(NULL) and exit() reach all of them. */
#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define F_READ     0x01    /* opened for reading */
#define F_WRITE    0x02    /* opened for writing */
#define F_EOF      0x04
#define F_ERR      0x08
#define F_OWNBUF   0x10    /* buf was allocated by libc */
#define F_READING  0x20    /* buffer holds read-ahead */
#define F_WRITING  0x40    /* buffer holds pending output */
#define F_STATIC   0x80    /* stdin/stdout/stderr: never freed */
#define F_MODESET  0x100   /* buffering decided (lazily, on first use) */

static unsigned char g_stdin_buf[BUFSIZ];
static unsigned char g_stdout_buf[BUFSIZ];

static FILE g_stderr = { STDERR_FILENO, F_WRITE | F_STATIC | F_MODESET, _IONBF, 0, 0, 0, 0, 0, -1, 0, 0, 0 };
static FILE g_stdout = { STDOUT_FILENO, F_WRITE | F_STATIC, _IOFBF, g_stdout_buf, BUFSIZ, 0, 0, 0, -1, 0, 0, &g_stderr };
static FILE g_stdin  = { STDIN_FILENO, F_READ | F_STATIC, _IOFBF, g_stdin_buf, BUFSIZ, 0, 0, 0, -1, 0, 0, &g_stdout };

FILE* stdin  = &g_stdin;
FILE* stdout = &g_stdout;
FILE* stderr = &g_stderr;

static FILE* g_streams = &g_stdin;

/* ---- buffering ---------------------------------------------------------- */

static void decide_mode(FILE* f) {
    if (f->flags & F_MODESET) return;
    f->flags |= F_MODESET;
    if (f->fd <= STDERR_FILENO && isatty(f->fd)) f->buf_mode = _IOLBF;
}

static int ensure_buffer(FILE* f) {
    decide_mode(f);
    if (f->buf_mode == _IONBF || f->buf) return 0;
    f->buf = malloc(BUFSIZ);
    if (!f->buf) {
        f->buf_mode = _IONBF;   /* degrade gracefully */
        return 0;
    }
    f->buf_size = BUFSIZ;
    f->flags |= F_OWNBUF;
    return 0;
}

static int write_all(FILE* f, const unsigned char* data, size_t len) {
    while (len) {
        ssize_t n = write(f->fd, data, len);
        if (n <= 0) {
            f->flags |= F_ERR;
            return -1;
        }
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

static int flush_output(FILE* f) {
    if (!(f->flags & F_WRITING)) return 0;
    int r = write_all(f, f->buf, f->wlen);
    f->wlen = 0;
    f->flags &= ~F_WRITING;
    return r;
}

/* Drops read-ahead, moving the descriptor back to the logical position. */
static void drop_input(FILE* f) {
    if (!(f->flags & F_READING)) return;
    off_t unread = (off_t)(f->rend - f->rpos) + (f->ungot >= 0 ? 1 : 0);
    if (unread) lseek(f->fd, -unread, SEEK_CUR);
    f->rpos = f->rend = 0;
    f->ungot = -1;
    f->flags &= ~F_READING;
}

static int fflush_nolock(FILE* f) {
    if (!f) {
        int r = 0;
        for (FILE* s = g_streams; s; s = s->next) {
            if ((s->flags & F_WRITING) && flush_output(s) != 0) r = EOF;
        }
        return r;
    }
    if (f->flags & F_WRITING) return flush_output(f) ? EOF : 0;
    if (f->flags & F_READING) drop_input(f);
    return 0;
}

static void flush_line_buffered(void) {
    for (FILE* s = g_streams; s; s = s->next) {
        if ((s->flags & F_WRITING) && s->buf_mode == _IOLBF) flush_output(s);
    }
}

/* Refills the read buffer; returns bytes now available, 0 at EOF/error. */
static size_t refill(FILE* f) {
    if (f->flags & F_WRITING) flush_output(f);
    ensure_buffer(f);
    if (f->buf_mode != _IOFBF) flush_line_buffered();
    f->flags |= F_READING;
    f->rpos = f->rend = 0;
    if (!f->buf) return 0;
    ssize_t n = read(f->fd, f->buf, f->buf_size);
    if (n <= 0) {
        f->flags |= n == 0 ? F_EOF : F_ERR;
        return 0;
    }
    f->rend = (size_t)n;
    return (size_t)n;
}

/* ---- opening and closing ------------------------------------------------ */

static int parse_mode(const char* mode, int* oflags) {
    int f;
    switch (mode[0]) {
        case 'r': f = O_RDONLY; break;
        case 'w': f = O_WRONLY | O_CREAT | O_TRUNC; break;
        case 'a': f = O_WRONLY | O_CREAT | O_APPEND; break;
        default: return -1;
    }
    for (const char* m = mode + 1; *m; m++) {
        if (*m == '+') f = (f & ~O_ACCMODE) | O_RDWR;
        else if (*m == 'x') f |= O_EXCL;
    }
    *oflags = f;
    return 0;
}

static int access_flags(int oflags) {
    int acc = oflags & O_ACCMODE;
    if (acc == O_RDWR) return F_READ | F_WRITE;
    return acc == O_WRONLY ? F_WRITE : F_READ;
}

static FILE* new_stream(int fd, int access) {
    FILE* f = calloc(1, sizeof(FILE));
    if (!f) return NULL;
    f->fd = fd;
    f->flags = access;
    f->buf_mode = _IOFBF;
    f->ungot = -1;
    f->next = g_streams;
    g_streams = f;
    return f;
}

static FILE* fopen_nolock(const char* path, const char* mode) {
    int oflags;
    if (!path || !mode || parse_mode(mode, &oflags) != 0) {
        errno = EINVAL;
        return NULL;
    }
    int fd = open(path, oflags, 0666);
    if (fd < 0) return NULL;
    FILE* f = new_stream(fd, access_flags(oflags));
    if (!f) close(fd);
    return f;
}

static FILE* fdopen_nolock(int fd, const char* mode) {
    int oflags;
    if (fd < 0 || !mode || parse_mode(mode, &oflags) != 0) {
        errno = EINVAL;
        return NULL;
    }
    return new_stream(fd, access_flags(oflags));
}

static void unlink_stream(FILE* f) {
    for (FILE** p = &g_streams; *p; p = &(*p)->next) {
        if (*p == f) {
            *p = f->next;
            return;
        }
    }
}

/* Flushes and closes the descriptor; keeps the FILE itself. */
static int close_stream(FILE* f) {
    int r = 0;
    if ((f->flags & F_WRITING) && flush_output(f) != 0) r = EOF;
    if (close(f->fd) != 0) r = EOF;
    if (f->tmp_path) {
        unlink(f->tmp_path);
        free(f->tmp_path);
        f->tmp_path = NULL;
    }
    if (f->flags & F_OWNBUF) {
        free(f->buf);
        f->buf = NULL;
        f->buf_size = 0;
    }
    return r;
}

static int fclose_nolock(FILE* f) {
    if (!f) return EOF;
    int r = close_stream(f);
    if (f->pid > 0) waitpid(f->pid, NULL, 0);
    if (f->flags & F_STATIC) {
        f->flags = F_STATIC | F_MODESET;
        f->fd = -1;
        return r;
    }
    unlink_stream(f);
    free(f);
    return r;
}

static FILE* freopen_nolock(const char* path, const char* mode, FILE* f) {
    int oflags;
    if (!f || !mode || parse_mode(mode, &oflags) != 0) {
        errno = EINVAL;
        return NULL;
    }
    if (!path) {   /* only a mode change: keep the descriptor */
        fflush(f);
        f->flags = (f->flags & (F_STATIC | F_OWNBUF | F_MODESET)) | access_flags(oflags);
        return f;
    }
    int old_fd = f->fd;
    fflush(f);
    int fd = open(path, oflags, 0666);
    if (fd < 0) {
        fclose(f);
        return NULL;
    }
    if (old_fd >= 0 && old_fd <= STDERR_FILENO && fd != old_fd) {
        /* Keep the standard descriptor number (stdout stays fd 1). */
        dup2(fd, old_fd);
        close(fd);
        fd = old_fd;
    } else if (old_fd >= 0 && old_fd != fd) {
        close(old_fd);
    }
    f->fd = fd;
    f->flags = (f->flags & (F_STATIC | F_OWNBUF)) | access_flags(oflags);
    f->rpos = f->rend = f->wlen = 0;
    f->ungot = -1;
    return f;
}

/* Called by exit(): flush everything and remove tmpfile()s. */
void __stdio_exit(void) {
    for (FILE* s = g_streams; s; s = s->next) {
        if (s->flags & F_WRITING) flush_output(s);
        if (s->tmp_path) {
            unlink(s->tmp_path);
            s->tmp_path = NULL;
        }
    }
}

/* ---- reading ------------------------------------------------------------ */

static size_t fread_nolock(void* ptr, size_t size, size_t nmemb, FILE* f) {
    if (!f || !size || !nmemb) return 0;
    if (nmemb > (size_t)-1 / size) nmemb = (size_t)-1 / size;
    if (!(f->flags & F_READ)) {
        f->flags |= F_ERR;
        errno = EBADF;
        return 0;
    }
    size_t want = size * nmemb, got = 0;
    unsigned char* dest = ptr;
    if (f->flags & F_WRITING) flush_output(f);
    if (f->ungot >= 0) {
        dest[got++] = (unsigned char)f->ungot;
        f->ungot = -1;
    }
    while (got < want) {
        if ((f->flags & F_READING) && f->rpos < f->rend) {
            size_t n = f->rend - f->rpos;
            if (n > want - got) n = want - got;
            memcpy(dest + got, f->buf + f->rpos, n);
            f->rpos += n;
            got += n;
            continue;
        }
        ensure_buffer(f);
        if (want - got >= f->buf_size || !f->buf) {
            /* Large read: straight into the caller's memory. */
            if (f->buf_mode != _IOFBF) flush_line_buffered();
            f->flags |= F_READING;
            f->rpos = f->rend = 0;
            ssize_t n = read(f->fd, dest + got, want - got);
            if (n <= 0) {
                f->flags |= n == 0 ? F_EOF : F_ERR;
                break;
            }
            got += (size_t)n;
            continue;
        }
        if (!refill(f)) break;
    }
    return got / size;
}

static int fgetc_nolock(FILE* f) {
    if (!f) return EOF;
    if (f->ungot >= 0) {
        int c = f->ungot;
        f->ungot = -1;
        return c;
    }
    if ((f->flags & F_READING) && f->rpos < f->rend) return f->buf[f->rpos++];
    unsigned char c;
    return fread(&c, 1, 1, f) == 1 ? c : EOF;
}

int getc(FILE* f) { return fgetc(f); }
int getchar(void) { return fgetc(stdin); }

static int ungetc_nolock(int c, FILE* f) {
    if (!f || c == EOF || f->ungot >= 0) return EOF;
    if (f->flags & F_WRITING) flush_output(f);
    f->flags = (f->flags | F_READING) & ~F_EOF;
    f->ungot = (unsigned char)c;
    return f->ungot;
}

static char* fgets_nolock(char* s, int size, FILE* f) {
    if (!s || size <= 0 || !f) return NULL;
    int i = 0;
    while (i < size - 1) {
        int c = fgetc(f);
        if (c == EOF) {
            if (i == 0) return NULL;
            break;
        }
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    s[i] = '\0';
    return s;
}

static ssize_t getdelim_nolock(char** lineptr, size_t* n, int delim, FILE* f) {
    if (!lineptr || !n || !f) {
        errno = EINVAL;
        return -1;
    }
    size_t len = 0;
    for (;;) {
        int c = fgetc(f);
        if (c == EOF) {
            if (len == 0) return -1;
            break;
        }
        if (len + 2 > *n || !*lineptr) {
            size_t cap = *n < 64 ? 128 : *n * 2;
            char* grown = realloc(*lineptr, cap);
            if (!grown) {
                errno = ENOMEM;
                return -1;
            }
            *lineptr = grown;
            *n = cap;
        }
        (*lineptr)[len++] = (char)c;
        if (c == delim) break;
    }
    (*lineptr)[len] = '\0';
    return (ssize_t)len;
}

ssize_t getline(char** lineptr, size_t* n, FILE* f) {
    return getdelim(lineptr, n, '\n', f);
}

/* ---- writing ------------------------------------------------------------ */

static size_t fwrite_nolock(const void* ptr, size_t size, size_t nmemb, FILE* f) {
    if (!f || !size || !nmemb) return 0;
    if (nmemb > (size_t)-1 / size) nmemb = (size_t)-1 / size;
    if (!(f->flags & F_WRITE)) {
        f->flags |= F_ERR;
        errno = EBADF;
        return 0;
    }
    const unsigned char* src = ptr;
    size_t len = size * nmemb;
    if (f->flags & F_READING) drop_input(f);
    ensure_buffer(f);

    if (f->buf_mode == _IONBF || !f->buf) {
        flush_output(f);
        return write_all(f, src, len) == 0 ? nmemb : 0;
    }
    size_t done = 0;
    if (len >= f->buf_size) {
        /* Larger than the buffer: flush and write through. */
        if (flush_output(f) != 0) return 0;
        if (write_all(f, src, len) != 0) return 0;
        return nmemb;
    }
    while (done < len) {
        size_t room = f->buf_size - f->wlen;
        size_t n = len - done < room ? len - done : room;
        memcpy(f->buf + f->wlen, src + done, n);
        f->wlen += n;
        f->flags |= F_WRITING;
        done += n;
        if (f->wlen == f->buf_size && flush_output(f) != 0) return done / size;
    }
    if (f->buf_mode == _IOLBF && memchr(src, '\n', len) && flush_output(f) != 0) return 0;
    return nmemb;
}

static int fputc_nolock(int c, FILE* f) {
    unsigned char ch = (unsigned char)c;
    return fwrite(&ch, 1, 1, f) == 1 ? ch : EOF;
}

int putc(int c, FILE* f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }

static int fputs_nolock(const char* s, FILE* f) {
    size_t len = strlen(s);
    return fwrite(s, 1, len, f) == len ? 0 : EOF;
}

int puts(const char* s) {
    if (fputs(s, stdout) == EOF || fputc('\n', stdout) == EOF) return EOF;
    return 0;
}

/* ---- positioning -------------------------------------------------------- */

static int fseeko_nolock(FILE* f, off_t offset, int whence) {
    if (!f) return -1;
    if (f->flags & F_WRITING) {
        if (flush_output(f) != 0) return -1;
    }
    if (whence == SEEK_CUR && (f->flags & F_READING)) {
        offset -= (off_t)(f->rend - f->rpos) + (f->ungot >= 0 ? 1 : 0);
    }
    f->rpos = f->rend = 0;
    f->ungot = -1;
    f->flags &= ~(F_READING | F_EOF);
    return lseek(f->fd, offset, whence) == (off_t)-1 ? -1 : 0;
}

static off_t ftello_nolock(FILE* f) {
    if (!f) return -1;
    off_t pos = lseek(f->fd, 0, SEEK_CUR);
    if (pos == (off_t)-1) return -1;
    if (f->flags & F_WRITING) return pos + (off_t)f->wlen;
    if (f->flags & F_READING) pos -= (off_t)(f->rend - f->rpos) + (f->ungot >= 0 ? 1 : 0);
    return pos;
}

int fseek(FILE* f, long offset, int whence) { return fseeko(f, (off_t)offset, whence); }
long ftell(FILE* f) { return (long)ftello(f); }
int fgetpos(FILE* f, fpos_t* pos) {
    long p = ftell(f);
    if (p < 0) return -1;
    *pos = p;
    return 0;
}
int fsetpos(FILE* f, const fpos_t* pos) { return fseek(f, *pos, SEEK_SET); }

void rewind(FILE* f) {
    if (!f) return;
    fseek(f, 0, SEEK_SET);
    f->flags &= ~F_ERR;
}

/* ---- status and buffering control ---------------------------------------- */

int feof(FILE* f) { return f && (f->flags & F_EOF) ? 1 : 0; }
int ferror(FILE* f) { return f && (f->flags & F_ERR) ? 1 : 0; }
void clearerr(FILE* f) { if (f) f->flags &= ~(F_EOF | F_ERR); }
int fileno(FILE* f) { return f ? f->fd : -1; }
/* One recursive lock serialises every stream between threads (and keeps
 * a flockfile() section whole). */
static pthread_mutex_t g_stdio_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
void flockfile(FILE* f) { (void)f; pthread_mutex_lock(&g_stdio_lock); }
void funlockfile(FILE* f) { (void)f; pthread_mutex_unlock(&g_stdio_lock); }
int ftrylockfile(FILE* f) { (void)f; return pthread_mutex_trylock(&g_stdio_lock) ? -1 : 0; }

/* fork(): hold the lock across it; the child (one thread) starts it afresh. */
void __stdio_fork(int phase) {
    if (phase == 0) flockfile(NULL);
    else if (phase == 1) funlockfile(NULL);
    else {
        pthread_mutex_t fresh = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
        g_stdio_lock = fresh;
    }
}

static int setvbuf_nolock(FILE* f, char* buf, int mode, size_t size) {
    if (!f || (mode != _IOFBF && mode != _IOLBF && mode != _IONBF)) return -1;
    fflush(f);
    if (f->flags & F_OWNBUF) free(f->buf);
    f->flags = (f->flags & ~F_OWNBUF) | F_MODESET;
    f->buf_mode = mode;
    f->buf = NULL;
    f->buf_size = 0;
    if (mode != _IONBF) {
        if (buf && size) {
            f->buf = (unsigned char*)buf;
            f->buf_size = size;
        } else {
            f->buf = malloc(size ? size : BUFSIZ);
            if (f->buf) {
                f->buf_size = size ? size : BUFSIZ;
                f->flags |= F_OWNBUF;
            } else {
                f->buf_mode = _IONBF;
            }
        }
    }
    return 0;
}

void setbuf(FILE* f, char* buf) {
    setvbuf(f, buf, buf ? _IOFBF : _IONBF, BUFSIZ);
}

void setbuffer(FILE* f, char* buf, size_t size) { setvbuf(f, buf, buf ? _IOFBF : _IONBF, size); }
void setlinebuf(FILE* f) { setvbuf(f, NULL, _IOLBF, 0); }

void perror(const char* s) {
    const char* msg = strerror(errno);
    if (s && s[0]) fprintf(stderr, "%s: %s\n", s, msg);
    else fprintf(stderr, "%s\n", msg);
}

/* ---- files -------------------------------------------------------------- */

int remove(const char* path) {
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return rmdir(path);
    return unlink(path);
}

static unsigned int g_tmp_seq;

static void temp_name(char* buf, const char* prefix) {
    snprintf(buf, L_tmpnam, "/TMP/%s%05d%04u", prefix, (int)getpid() % 100000, g_tmp_seq++ % 10000u);
}

FILE* tmpfile(void) {
    char name[L_tmpnam];
    for (int attempt = 0; attempt < 100; attempt++) {
        temp_name(name, "TF");
        int fd = open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd < 0) continue;
        FILE* f = new_stream(fd, F_READ | F_WRITE);
        char* copy = f ? strdup(name) : NULL;
        if (!copy) {
            if (f) fclose(f);
            else close(fd);
            unlink(name);
            return NULL;
        }
        f->tmp_path = copy;   /* removed on fclose or exit */
        return f;
    }
    return NULL;
}

char* tmpnam(char* s) {
    static char g_name[L_tmpnam];
    char* buf = s ? s : g_name;
    struct stat st;
    for (int attempt = 0; attempt < 100; attempt++) {
        temp_name(buf, "TN");
        if (stat(buf, &st) != 0) return buf;
    }
    return NULL;
}

/* ---- processes ---------------------------------------------------------- */

FILE* popen(const char* command, const char* type) {
    if (!command || !type || (type[0] != 'r' && type[0] != 'w')) {
        errno = EINVAL;
        return NULL;
    }
    int pfd[2];
    if (pipe(pfd) != 0) return NULL;
    int reading = type[0] == 'r';
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return NULL;
    }
    if (pid == 0) {
        if (reading) {
            close(pfd[0]);
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
        } else {
            close(pfd[1]);
            dup2(pfd[0], STDIN_FILENO);
            close(pfd[0]);
        }
        char* argv[] = { "sh", "-c", (char*)command, NULL };
        execv("/USR/BIN/SH.BIN", argv);
        _exit(127);
    }
    close(reading ? pfd[1] : pfd[0]);
    FILE* f = new_stream(reading ? pfd[0] : pfd[1], reading ? F_READ : F_WRITE);
    if (!f) {
        close(reading ? pfd[0] : pfd[1]);
        waitpid(pid, NULL, 0);
        return NULL;
    }
    f->pid = pid;
    return f;
}

int pclose(FILE* f) {
    if (!f || f->pid <= 0) {
        errno = ECHILD;
        return -1;
    }
    pid_t pid = f->pid;
    f->pid = 0;
    close_stream(f);
    unlink_stream(f);
    free(f);
    int status;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return status;
}

/* rename: see rename.c */

/* ---- locked entry points (one recursive lock for all streams) ---- */

int fflush(FILE* f) {
    flockfile(NULL);
    int r = fflush_nolock(f);
    funlockfile(NULL);
    return r;
}

FILE* fopen(const char* path, const char* mode) {
    flockfile(NULL);
    FILE* r = fopen_nolock(path, mode);
    funlockfile(NULL);
    return r;
}

FILE* fdopen(int fd, const char* mode) {
    flockfile(NULL);
    FILE* r = fdopen_nolock(fd, mode);
    funlockfile(NULL);
    return r;
}

int fclose(FILE* f) {
    flockfile(NULL);
    int r = fclose_nolock(f);
    funlockfile(NULL);
    return r;
}

FILE* freopen(const char* path, const char* mode, FILE* f) {
    flockfile(NULL);
    FILE* r = freopen_nolock(path, mode, f);
    funlockfile(NULL);
    return r;
}

size_t fread(void* ptr, size_t size, size_t nmemb, FILE* f) {
    flockfile(NULL);
    size_t r = fread_nolock(ptr, size, nmemb, f);
    funlockfile(NULL);
    return r;
}

int fgetc(FILE* f) {
    flockfile(NULL);
    int r = fgetc_nolock(f);
    funlockfile(NULL);
    return r;
}

int ungetc(int c, FILE* f) {
    flockfile(NULL);
    int r = ungetc_nolock(c, f);
    funlockfile(NULL);
    return r;
}

char* fgets(char* s, int size, FILE* f) {
    flockfile(NULL);
    char* r = fgets_nolock(s, size, f);
    funlockfile(NULL);
    return r;
}

ssize_t getdelim(char** lineptr, size_t* n, int delim, FILE* f) {
    flockfile(NULL);
    ssize_t r = getdelim_nolock(lineptr, n, delim, f);
    funlockfile(NULL);
    return r;
}

size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* f) {
    flockfile(NULL);
    size_t r = fwrite_nolock(ptr, size, nmemb, f);
    funlockfile(NULL);
    return r;
}

int fputc(int c, FILE* f) {
    flockfile(NULL);
    int r = fputc_nolock(c, f);
    funlockfile(NULL);
    return r;
}

int fputs(const char* s, FILE* f) {
    flockfile(NULL);
    int r = fputs_nolock(s, f);
    funlockfile(NULL);
    return r;
}

int fseeko(FILE* f, off_t offset, int whence) {
    flockfile(NULL);
    int r = fseeko_nolock(f, offset, whence);
    funlockfile(NULL);
    return r;
}

off_t ftello(FILE* f) {
    flockfile(NULL);
    off_t r = ftello_nolock(f);
    funlockfile(NULL);
    return r;
}

int setvbuf(FILE* f, char* buf, int mode, size_t size) {
    flockfile(NULL);
    int r = setvbuf_nolock(f, buf, mode, size);
    funlockfile(NULL);
    return r;
}


