/* The <ctype.h> functions (the header's macros use inline copies). */
#include <ctype.h>

#undef isalnum
#undef isalpha
#undef isblank
#undef iscntrl
#undef isdigit
#undef isgraph
#undef islower
#undef isprint
#undef ispunct
#undef isspace
#undef isupper
#undef isxdigit
#undef tolower
#undef toupper
#undef isascii
#undef toascii

int isalnum(int c)  { return __ctype_isalnum(c); }
int isalpha(int c)  { return __ctype_isalpha(c); }
int isblank(int c)  { return __ctype_isblank(c); }
int iscntrl(int c)  { return __ctype_iscntrl(c); }
int isdigit(int c)  { return __ctype_isdigit(c); }
int isgraph(int c)  { return __ctype_isgraph(c); }
int islower(int c)  { return __ctype_islower(c); }
int isprint(int c)  { return __ctype_isprint(c); }
int ispunct(int c)  { return __ctype_ispunct(c); }
int isspace(int c)  { return __ctype_isspace(c); }
int isupper(int c)  { return __ctype_isupper(c); }
int isxdigit(int c) { return __ctype_isxdigit(c); }
int tolower(int c)  { return __ctype_tolower(c); }
int toupper(int c)  { return __ctype_toupper(c); }
int isascii(int c)  { return (c & ~0x7f) == 0; }
int toascii(int c)  { return c & 0x7f; }
