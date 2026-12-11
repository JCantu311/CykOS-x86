#ifndef _ERR_H
#define _ERR_H

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* BSD diagnostics: "program: message: strerror(errno)" on stderr. */
void warn(const char* format, ...) __attribute__((format(printf, 1, 2)));
void vwarn(const char* format, va_list args);
void warnx(const char* format, ...) __attribute__((format(printf, 1, 2)));
void vwarnx(const char* format, va_list args);
void err(int status, const char* format, ...) __attribute__((noreturn, format(printf, 2, 3)));
void verr(int status, const char* format, va_list args) __attribute__((noreturn));
void errx(int status, const char* format, ...) __attribute__((noreturn, format(printf, 2, 3)));
void verrx(int status, const char* format, va_list args) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

#endif
