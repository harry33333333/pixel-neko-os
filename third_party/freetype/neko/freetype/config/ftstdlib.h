/*
 * Pixel Neko OS — Freestanding standard library bridge for FreeType 2.
 * Works in both Ring 0 kernel (-mgeneral-regs-only) and Ring 3 PXE libpxe.
 */

#ifndef FTSTDLIB_H_
#define FTSTDLIB_H_

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <limits.h>

#define ft_ptrdiff_t  ptrdiff_t

/* Integer limits */
#define FT_CHAR_BIT    CHAR_BIT
#define FT_USHORT_MAX  USHRT_MAX
#define FT_INT_MAX     INT_MAX
#define FT_INT_MIN     INT_MIN
#define FT_UINT_MAX    UINT_MAX
#define FT_LONG_MIN    LONG_MIN
#define FT_LONG_MAX    LONG_MAX
#define FT_ULONG_MAX   ULONG_MAX
#ifdef LLONG_MAX
#define FT_LLONG_MAX   LLONG_MAX
#endif
#ifdef LLONG_MIN
#define FT_LLONG_MIN   LLONG_MIN
#endif
#ifdef ULLONG_MAX
#define FT_ULLONG_MAX  ULLONG_MAX
#endif

/* Freestanding string/memory/sort/setjmp helpers implemented in ftsystem_neko.c */
void*  ft_neko_memchr(const void* s, int c, size_t n);
int    ft_neko_memcmp(const void* s1, const void* s2, size_t n);
void*  ft_neko_memcpy(void* dst, const void* src, size_t n);
void*  ft_neko_memmove(void* dst, const void* src, size_t n);
void*  ft_neko_memset(void* dst, int val, size_t n);
char*  ft_neko_strcat(char* dst, const char* src);
int    ft_neko_strcmp(const char* s1, const char* s2);
char*  ft_neko_strcpy(char* dst, const char* src);
size_t ft_neko_strlen(const char* s);
int    ft_neko_strncmp(const char* s1, const char* s2, size_t n);
char*  ft_neko_strncpy(char* dst, const char* src, size_t n);
char*  ft_neko_strrchr(const char* s, int c);
char*  ft_neko_strstr(const char* haystack, const char* needle);
long   ft_neko_strtol(const char* nptr, char** endptr, int base);
void   ft_neko_qsort(void* base, size_t nmemb, size_t size,
                     int (*compar)(const void*, const void*));

#define ft_memchr   ft_neko_memchr
#define ft_memcmp   ft_neko_memcmp
#define ft_memcpy   ft_neko_memcpy
#define ft_memmove  ft_neko_memmove
#define ft_memset   ft_neko_memset
#define ft_strcat   ft_neko_strcat
#define ft_strcmp   ft_neko_strcmp
#define ft_strcpy   ft_neko_strcpy
#define ft_strlen   ft_neko_strlen
#define ft_strncmp  ft_neko_strncmp
#define ft_strncpy  ft_neko_strncpy
#define ft_strrchr  ft_neko_strrchr
#define ft_strstr   ft_neko_strstr
#define ft_strtol   ft_neko_strtol
#define ft_qsort    ft_neko_qsort

#define ft_getenv(x)  ((char*)0)

/* Execution control (integer-only x86_64 setjmp/longjmp in ft_setjmp_x64.asm) */
typedef uint64_t ft_neko_jmp_buf[8];

extern int  ft_neko_setjmp(ft_neko_jmp_buf env) __attribute__((returns_twice));
extern void ft_neko_longjmp(ft_neko_jmp_buf env, int val) __attribute__((noreturn));

#define ft_jmp_buf        ft_neko_jmp_buf
#define ft_setjmp( b )    ft_neko_setjmp( *(ft_jmp_buf*) &(b) )
#define ft_longjmp( b, v ) ft_neko_longjmp( (b), (v) )

#endif /* FTSTDLIB_H_ */
