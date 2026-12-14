#ifndef _BROWSER_COMPAT_STDLIB_H
#define _BROWSER_COMPAT_STDLIB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <pxe/mem.h>

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 0x7fffffff

static inline int abs(int x) { return x < 0 ? -x : x; }
static inline long labs(long x) { return x < 0 ? -x : x; }
static inline long long llabs(long long x) { return x < 0 ? -x : x; }

void  exit(int status) __attribute__((noreturn));
void  abort(void) __attribute__((noreturn));
void  qsort(void* base, size_t nmemb, size_t size,
            int (*compar)(const void*, const void*));
void* bsearch(const void* key, const void* base, size_t nmemb, size_t size,
              int (*compar)(const void*, const void*));
int   atoi(const char* s);
long  atol(const char* s);
long long atoll(const char* s);
long  strtol(const char* nptr, char** endptr, int base);
unsigned long strtoul(const char* nptr, char** endptr, int base);
long long strtoll(const char* nptr, char** endptr, int base);
unsigned long long strtoull(const char* nptr, char** endptr, int base);
double strtod(const char* nptr, char** endptr);
float  strtof(const char* nptr, char** endptr);
char* getenv(const char* name);
int   rand(void);
void  srand(unsigned int seed);

#ifdef __cplusplus
}
#endif

#endif
