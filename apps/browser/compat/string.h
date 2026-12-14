#ifndef _BROWSER_COMPAT_STRING_H
#define _BROWSER_COMPAT_STRING_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Provided by sdk/libpxe/str.c (linked through libpxe_r3.a). */
#include <pxe/str.h>

void* memchr(const void* s, int c, size_t n);
void* memrchr(const void* s, int c, size_t n);
char* strstr(const char* haystack, const char* needle);
char* strdup(const char* s);
char* strndup(const char* s, size_t n);
size_t strnlen(const char* s, size_t maxlen);
size_t strspn(const char* s, const char* accept);
size_t strcspn(const char* s, const char* reject);
char* strpbrk(const char* s, const char* accept);
int strncasecmp(const char* a, const char* b, size_t n);
char* stpcpy(char* dst, const char* src);

#ifdef __cplusplus
}
#endif

#endif
