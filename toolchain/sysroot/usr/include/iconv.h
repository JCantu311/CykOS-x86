#ifndef _ICONV_H
#define _ICONV_H

#ifdef __cplusplus
extern "C" {
#endif

/* Character set conversion (POSIX iconv).
 *
 * Supported encodings (names are matched ignoring case and the characters
 * "-", "_", "." and ":"; "" means the locale's encoding, UTF-8):
 *   UTF-8; UTF-16, UTF-16LE, UTF-16BE; UTF-32, UTF-32LE, UTF-32BE;
 *   UCS-2, UCS-2LE, UCS-2BE; UCS-4, UCS-4LE, UCS-4BE; WCHAR_T;
 *   ASCII (US-ASCII, ANSI_X3.4-1968); ISO-8859-1 (LATIN1);
 *   ISO-8859-15 (LATIN9); WINDOWS-1252 (CP1252).
 * UTF-16 and UTF-32 without an explicit byte order read a byte order mark
 * (big-endian without one) and write one, little-endian (as glibc does).
 * The target name may end in //TRANSLIT (characters the target cannot
 * represent become '?') and/or //IGNORE (they are dropped, as are invalid
 * input bytes). Both count as irreversible conversions in iconv()'s result. */

#include <stddef.h>

typedef void* iconv_t;

iconv_t iconv_open(const char* tocode, const char* fromcode);
size_t iconv(iconv_t cd, char** inbuf, size_t* inbytesleft, char** outbuf, size_t* outbytesleft);
int iconv_close(iconv_t cd);

#ifdef __cplusplus
}
#endif

#endif /* _ICONV_H */
