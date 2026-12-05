#ifndef _STRINGS_H
#define _STRINGS_H

#include <stddef.h>

int strcasecmp(const char *left, const char *right);
int strncasecmp(const char *left, const char *right, size_t count);
int bcmp(const void *left, const void *right, size_t count);
void bzero(void *s, size_t count);

#endif
