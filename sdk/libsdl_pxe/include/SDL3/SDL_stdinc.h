#ifndef _SDL3_SDL_STDINC_H
#define _SDL3_SDL_STDINC_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int8_t   Sint8;
typedef uint8_t  Uint8;
typedef int16_t  Sint16;
typedef uint16_t Uint16;
typedef int32_t  Sint32;
typedef uint32_t Uint32;
typedef int64_t  Sint64;
typedef uint64_t Uint64;

#define SDL_arraysize(array) (sizeof(array) / sizeof((array)[0]))
#define SDL_min(x, y) (((x) < (y)) ? (x) : (y))
#define SDL_max(x, y) (((x) > (y)) ? (x) : (y))
#define SDL_clamp(x, a, b) (((x) < (a)) ? (a) : (((x) > (b)) ? (b) : (x)))
#define SDL_FOURCC(A, B, C, D) \
    ((Uint32)(Uint8)(A) | ((Uint32)(Uint8)(B) << 8) | \
     ((Uint32)(Uint8)(C) << 16) | ((Uint32)(Uint8)(D) << 24))

#ifndef SDLCALL
#define SDLCALL
#endif

void*  SDL_malloc(size_t size);
void*  SDL_calloc(size_t nmemb, size_t size);
void*  SDL_realloc(void* mem, size_t size);
void   SDL_free(void* mem);
size_t SDL_strlcpy(char* dst, const char* src, size_t maxlen);
size_t SDL_strlcat(char* dst, const char* src, size_t maxlen);
char*  SDL_strdup(const char* str);

typedef struct SDL_iconv_data_t* SDL_iconv_t;
#define SDL_ICONV_ERROR  ((size_t)-1)
#define SDL_ICONV_E2BIG  ((size_t)-2)
#define SDL_ICONV_EILSEQ ((size_t)-3)
#define SDL_ICONV_EINVAL ((size_t)-4)

SDL_iconv_t SDL_iconv_open(const char* tocode, const char* fromcode);
int         SDL_iconv_close(SDL_iconv_t cd);
size_t      SDL_iconv(SDL_iconv_t cd, const char** inbuf, size_t* inbytesleft,
                      char** outbuf, size_t* outbytesleft);
char*       SDL_iconv_string(const char* tocode, const char* fromcode,
                             const char* inbuf, size_t inbytesleft);

#ifdef __cplusplus
}
#endif

#endif /* _SDL3_SDL_STDINC_H */
