/*
 * Pixel Neko OS — Freestanding FreeType 2 system & stdlib glue.
 * Compiles cleanly in Ring 0 kernel (-DNEKO_FT_KERNEL, -mgeneral-regs-only)
 * and Ring 3 libpxe (-DNEKO_FT_USER).
 */

#include <ft2build.h>
#include FT_CONFIG_CONFIG_H
#include <freetype/internal/ftdebug.h>
#include <freetype/internal/ftstream.h>
#include <freetype/ftsystem.h>
#include <freetype/fterrors.h>
#include <freetype/fttypes.h>

#ifdef NEKO_FT_KERNEL
#include "heap.h"
static void* neko_ft_raw_alloc(size_t sz) { return kmalloc(sz ? sz : 1); }
static void  neko_ft_raw_free(void* p)    { if (p) kfree(p); }
#else
extern void* malloc(size_t size);
extern void  free(void* ptr);
static void* neko_ft_raw_alloc(size_t sz) { return malloc(sz ? sz : 1); }
static void  neko_ft_raw_free(void* p)    { if (p) free(p); }
#endif

/* -------------------------------------------------------------------------
 * Freestanding string / memory / sort primitives
 * ------------------------------------------------------------------------- */

void* ft_neko_memchr(const void* s, int c, size_t n) {
    const unsigned char* p = (const unsigned char*)s;
    unsigned char uc = (unsigned char)c;
    while (n--) {
        if (*p == uc) return (void*)p;
        p++;
    }
    return NULL;
}

int ft_neko_memcmp(const void* s1, const void* s2, size_t n) {
    const unsigned char* a = (const unsigned char*)s1;
    const unsigned char* b = (const unsigned char*)s2;
    while (n--) {
        if (*a != *b) return (int)*a - (int)*b;
        a++;
        b++;
    }
    return 0;
}

void* ft_neko_memcpy(void* dst, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    while (n--) *d++ = *s++;
    return dst;
}

void* ft_neko_memmove(void* dst, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    if (d == s || n == 0) return dst;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

void* ft_neko_memset(void* dst, int val, size_t n) {
    unsigned char* d = (unsigned char*)dst;
    unsigned char v = (unsigned char)val;
    while (n--) *d++ = v;
    return dst;
}

size_t ft_neko_strlen(const char* s) {
    const char* p = s;
    while (*p) p++;
    return (size_t)(p - s);
}

int ft_neko_strcmp(const char* s1, const char* s2) {
    while (*s1 && (*s1 == *s2)) {
        s1++;
        s2++;
    }
    return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

int ft_neko_strncmp(const char* s1, const char* s2, size_t n) {
    while (n--) {
        unsigned char c1 = (unsigned char)*s1++;
        unsigned char c2 = (unsigned char)*s2++;
        if (c1 != c2) return (int)c1 - (int)c2;
        if (c1 == 0) return 0;
    }
    return 0;
}

char* ft_neko_strcpy(char* dst, const char* src) {
    char* d = dst;
    while ((*d++ = *src++) != '\0') {}
    return dst;
}

char* ft_neko_strncpy(char* dst, const char* src, size_t n) {
    char* d = dst;
    while (n && (*d++ = *src++) != '\0') n--;
    while (n--) *d++ = '\0';
    return dst;
}

char* ft_neko_strcat(char* dst, const char* src) {
    char* d = dst;
    while (*d) d++;
    while ((*d++ = *src++) != '\0') {}
    return dst;
}

char* ft_neko_strrchr(const char* s, int c) {
    const char* last = NULL;
    char ch = (char)c;
    for (;;) {
        if (*s == ch) last = s;
        if (*s == '\0') break;
        s++;
    }
    return (char*)last;
}

char* ft_neko_strstr(const char* haystack, const char* needle) {
    if (!*needle) return (char*)haystack;
    for (; *haystack; haystack++) {
        const char* h = haystack;
        const char* n = needle;
        while (*h && *n && *h == *n) {
            h++;
            n++;
        }
        if (!*n) return (char*)haystack;
    }
    return NULL;
}

long ft_neko_strtol(const char* nptr, char** endptr, int base) {
    const char* s = nptr;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v') s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') { s++; }

    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    } else if (base == 0) {
        base = (*s == '0') ? 8 : 10;
    }

    unsigned long acc = 0;
    const char* start = s;
    for (; *s; s++) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        acc = acc * (unsigned long)base + (unsigned long)d;
    }
    if (endptr) *endptr = (char*)(s == start ? nptr : s);
    return neg ? -(long)acc : (long)acc;
}

/* Iterative heapsort: O(N log N) worst-case, O(1) stack space (Ring 0 safe) */
static void ft_neko_swap_bytes(unsigned char* a, unsigned char* b, size_t sz) {
    while (sz--) {
        unsigned char t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

void ft_neko_qsort(void* base, size_t nmemb, size_t size,
                   int (*compar)(const void*, const void*)) {
    if (nmemb < 2 || size == 0 || !base || !compar) return;
    unsigned char* arr = (unsigned char*)base;

    /* Build max-heap */
    for (size_t start = nmemb / 2; start > 0; start--) {
        size_t root = start - 1;
        for (;;) {
            size_t child = root * 2 + 1;
            if (child >= nmemb) break;
            if (child + 1 < nmemb &&
                compar(arr + child * size, arr + (child + 1) * size) < 0) {
                child++;
            }
            if (compar(arr + root * size, arr + child * size) < 0) {
                ft_neko_swap_bytes(arr + root * size, arr + child * size, size);
                root = child;
            } else {
                break;
            }
        }
    }

    /* Extract elements */
    for (size_t end = nmemb - 1; end > 0; end--) {
        ft_neko_swap_bytes(arr, arr + end * size, size);
        size_t root = 0;
        for (;;) {
            size_t child = root * 2 + 1;
            if (child >= end) break;
            if (child + 1 < end &&
                compar(arr + child * size, arr + (child + 1) * size) < 0) {
                child++;
            }
            if (compar(arr + root * size, arr + child * size) < 0) {
                ft_neko_swap_bytes(arr + root * size, arr + child * size, size);
                root = child;
            } else {
                break;
            }
        }
    }
}

/* -------------------------------------------------------------------------
 * FreeType Memory Management Interface
 * ------------------------------------------------------------------------- */

FT_CALLBACK_DEF( void* )
ft_neko_alloc( FT_Memory  memory,
               long       size )
{
    FT_UNUSED( memory );
    if ( size <= 0 )
        return NULL;
    return neko_ft_raw_alloc( (size_t)size );
}

FT_CALLBACK_DEF( void* )
ft_neko_realloc( FT_Memory  memory,
                 long       cur_size,
                 long       new_size,
                 void*      block )
{
    FT_UNUSED( memory );
    if ( new_size <= 0 ) {
        neko_ft_raw_free( block );
        return NULL;
    }
    void* nb = neko_ft_raw_alloc( (size_t)new_size );
    if ( !nb )
        return NULL;
    if ( block && cur_size > 0 ) {
        size_t copy_sz = (size_t)( cur_size < new_size ? cur_size : new_size );
        ft_neko_memcpy( nb, block, copy_sz );
    }
    neko_ft_raw_free( block );
    return nb;
}

FT_CALLBACK_DEF( void )
ft_neko_free( FT_Memory  memory,
              void*      block )
{
    FT_UNUSED( memory );
    neko_ft_raw_free( block );
}

FT_BASE_DEF( FT_Memory )
FT_New_Memory( void )
{
    FT_Memory  memory = (FT_Memory)neko_ft_raw_alloc( sizeof ( *memory ) );
    if ( memory ) {
        memory->user    = NULL;
        memory->alloc   = ft_neko_alloc;
        memory->realloc = ft_neko_realloc;
        memory->free    = ft_neko_free;
    }
    return memory;
}

FT_BASE_DEF( void )
FT_Done_Memory( FT_Memory  memory )
{
    neko_ft_raw_free( memory );
}

/* No-op debug trace hooks (FT_DEBUG_LEVEL_TRACE is disabled) */
FT_BASE_DEF( void )
FT_Trace_Disable( void )
{
}

FT_BASE_DEF( void )
FT_Trace_Enable( void )
{
}

FT_BASE_DEF( void )
ft_debug_init( void )
{
}

