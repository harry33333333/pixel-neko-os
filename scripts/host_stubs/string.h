#ifndef _HOST_STUB_STRING_H
#define _HOST_STUB_STRING_H
#include <stddef.h>
size_t strlen(const char* s);
int strcmp(const char* a, const char* b);
char* strcpy(char* d, const char* s);
char* strncpy(char* d, const char* s, size_t n);
#endif
