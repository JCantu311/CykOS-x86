#ifndef _STDIO_H
#define _STDIO_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdarg.h>
#include <sys/types.h>

#define EOF (-1)

#ifndef SEEK_SET
#define SEEK_SET 0
#endif
#ifndef SEEK_CUR
#define SEEK_CUR 1
#endif
#ifndef SEEK_END
#define SEEK_END 2
#endif

#define BUFSIZ       4096
#define FOPEN_MAX    64
#define FILENAME_MAX 256
#define L_tmpnam     32
#define TMP_MAX      238328

#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2

/* Stream state is private to libc; use the functions below. */
typedef struct FILE {
    int fd;
    int flags;                 /* libc-internal state bits */
    int buf_mode;              /* _IOFBF, _IOLBF or _IONBF */
    unsigned char* buf;
    size_t buf_size;
    size_t rpos, rend;         /* unread bytes are buf[rpos..rend) */
    size_t wlen;               /* pending output bytes in buf[0..wlen) */
    int ungot;                 /* pushed-back byte, or -1 */
    pid_t pid;                 /* popen child, or 0 */
    char* tmp_path;            /* tmpfile: removed when closed */
    struct FILE* next;         /* list of open streams */
} FILE;

typedef long fpos_t;

extern FILE* stdin;
extern FILE* stdout;
extern FILE* stderr;

FILE* fopen(const char* pathname, const char* mode);
FILE* fdopen(int fd, const char* mode);
FILE* freopen(const char* pathname, const char* mode, FILE* stream);
int   fclose(FILE* stream);
int   fflush(FILE* stream);
size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream);
size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream);
int   fseek(FILE* stream, long offset, int whence);
long  ftell(FILE* stream);
void  rewind(FILE* stream);
int   feof(FILE* stream);
int   ferror(FILE* stream);
void  clearerr(FILE* stream);
void  perror(const char* s);
int   setvbuf(FILE* stream, char* buf, int mode, size_t size);
void  setbuf(FILE* stream, char* buf);
void  setbuffer(FILE* stream, char* buf, size_t size); /* BSD */
void  setlinebuf(FILE* stream);                       /* BSD */
int   fileno(FILE* stream);
int   remove(const char* pathname);
int   rename(const char* old_path, const char* new_path);
FILE* tmpfile(void);
char* tmpnam(char* s);
FILE* popen(const char* command, const char* type);
int   pclose(FILE* stream);
int   fgetpos(FILE* stream, fpos_t* pos);
int   fsetpos(FILE* stream, const fpos_t* pos);
int   fseeko(FILE* stream, off_t offset, int whence);
off_t ftello(FILE* stream);
ssize_t getline(char** lineptr, size_t* n, FILE* stream);
ssize_t getdelim(char** lineptr, size_t* n, int delim, FILE* stream);
void  flockfile(FILE* stream);
void  funlockfile(FILE* stream);
int   ftrylockfile(FILE* stream);

int   fgetc(FILE* stream);
int   getc(FILE* stream);
int   ungetc(int c, FILE* stream);
char* fgets(char* s, int size, FILE* stream);
int   fputc(int c, FILE* stream);
int   putc(int c, FILE* stream);
int   fputs(const char* s, FILE* stream);
int   getchar(void);
int   putchar(int c);
int   puts(const char* s);
#define getc_unlocked(s)    getc(s)
#define putc_unlocked(c, s) putc(c, s)
#define getchar_unlocked()  getchar()
#define putchar_unlocked(c) putchar(c)
int   sscanf(const char* input, const char* format, ...);
int   vsscanf(const char* input, const char* format, va_list ap);
int   fscanf(FILE* stream, const char* format, ...);
int   vfscanf(FILE* stream, const char* format, va_list ap);
int   scanf(const char* format, ...);
int   vscanf(const char* format, va_list ap);

int   printf(const char* format, ...);
int   fprintf(FILE* stream, const char* format, ...);
int   sprintf(char* str, const char* format, ...);
int   snprintf(char* str, size_t size, const char* format, ...);
int   vprintf(const char* format, va_list ap);
int   vfprintf(FILE* stream, const char* format, va_list ap);
int   vsprintf(char* str, const char* format, va_list ap);
int   vsnprintf(char* str, size_t size, const char* format, va_list ap);
int   dprintf(int fd, const char* format, ...);
int   vdprintf(int fd, const char* format, va_list ap);
int   asprintf(char** strp, const char* format, ...);
int   vasprintf(char** strp, const char* format, va_list ap);

int renameat(int olddirfd, const char* oldpath, int newdirfd, const char* newpath);

#ifdef __cplusplus
}
#endif

#endif
