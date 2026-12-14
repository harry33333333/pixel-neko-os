#ifndef _BROWSER_COMPAT_STRINGS_H
#define _BROWSER_COMPAT_STRINGS_H

#ifdef __cplusplus
extern "C" {
#endif

#include <pxe/str.h>

int strncasecmp(const char* a, const char* b, size_t n);

#ifdef __cplusplus
}
#endif

#endif
