#ifndef _BROWSER_COMPAT_STDIO_H
#define _BROWSER_COMPAT_STDIO_H

#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <pxe/str.h> /* snprintf / vsnprintf */

typedef struct __browser_file FILE;

extern FILE* stdin;
extern FILE* stdout;
extern FILE* stderr;

#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define BUFSIZ 1024
#define FILENAME_MAX 256

FILE*  fopen(const char* path, const char* mode);
int    fclose(FILE* stream);
size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream);
size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream);
int    fseek(FILE* stream, long offset, int whence);
long   ftell(FILE* stream);
int    fflush(FILE* stream);
int    fgetc(FILE* stream);
int    fgets(char* s, int size, FILE* stream);
int    fputc(int c, FILE* stream);
int    fputs(const char* s, FILE* stream);
int    putchar(int c);
int    puts(const char* s);
int    getchar(void);
int    printf(const char* fmt, ...);
int    fprintf(FILE* stream, const char* fmt, ...);
int    vprintf(const char* fmt, va_list ap);
int    vfprintf(FILE* stream, const char* fmt, va_list ap);
int    sprintf(char* buf, const char* fmt, ...);
int    vsprintf(char* buf, const char* fmt, va_list ap);
int    sscanf(const char* str, const char* fmt, ...);
void   perror(const char* s);
int    remove(const char* path);
int    rename(const char* old_path, const char* new_path);

#ifdef __cplusplus
}
#endif

#endif
