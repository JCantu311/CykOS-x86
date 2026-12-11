## lock-obj-pub for i686 CykOS: libc's pthread_mutex_t is 16 bytes and
## PTHREAD_MUTEX_INITIALIZER is all zeroes (see libc/include/pthread.h).
## To be included by mkheader into gpg-error.h

typedef struct
{
  long _vers;
  union {
    volatile char _priv[16];
    long _x_align;
    long *_xp_align;
  } u;
} gpgrt_lock_t;

#define GPGRT_LOCK_INITIALIZER {1,{{0,0,0,0,0,0,0,0, \
                                    0,0,0,0,0,0,0,0}}}
##
## Local Variables:
## mode: c
## buffer-read-only: t
## End:
##
