/*
 * Freestanding libc / POSIX shim for Neko Browse (Ring 3 PXE app).
 *
 * Mirrors apps/vplayer/compat/libc_shim.c, extended for the networking
 * layer (stdio FILE backed by memory, string helpers, full strtol family,
 * pthread/semaphore over <pxe/thread.h>). Symbols already provided by
 * sdk/libpxe/str.c (memcpy/memset/strlen/snprintf/...) are deliberately
 * NOT defined here to avoid duplicate definitions at link time.
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <pxe/mem.h>
#include <pxe/fs.h>
#include <pxe/str.h>
#include <pxe/sys.h>
#include <pxe/thread.h>

#include <sysutil.h>

/* =========================================================================
 * errno
 * ========================================================================= */

static int g_browser_errno = 0;
int* __browser_errno_location(void) { return &g_browser_errno; }

#ifdef BROWSER_DEBUG_ASSERTS
void __browser_assert_fail(const char* expr, const char* file, int line) {
    char buf[192];
    snprintf(buf, sizeof(buf), "ASSERT FAILED: %s at %s:%d", expr ? expr : "?", file ? file : "?", line);
    pxe_debug_log(buf);
}
#endif

/* =========================================================================
 * Minimal stdio: FILE objects are memory-backed (or console no-ops).
 * ========================================================================= */

#define BFILE_MAGIC 0x4246494Cu /* 'BFIL' */
#define BFILE_READ  0
#define BFILE_WRITE 1
#define BFILE_CONSOLE 2

struct __browser_file {
    uint32_t magic;
    int      mode;
    uint8_t* data;
    size_t   size;
    size_t   cap;
    size_t   pos;
    char*    path; /* write-back path for BFILE_WRITE */
};

typedef struct __browser_file bfile_t;

static bfile_t g_stdin_obj  = { BFILE_MAGIC, BFILE_CONSOLE, NULL, 0, 0, 0, NULL };
static bfile_t g_stdout_obj = { BFILE_MAGIC, BFILE_CONSOLE, NULL, 0, 0, 0, NULL };
static bfile_t g_stderr_obj = { BFILE_MAGIC, BFILE_CONSOLE, NULL, 0, 0, 0, NULL };

FILE* stdin  = (FILE*)&g_stdin_obj;
FILE* stdout = (FILE*)&g_stdout_obj;
FILE* stderr = (FILE*)&g_stderr_obj;

static void console_write(const char* s, size_t len) {
    char tmp[192];
    while (len > 0) {
        size_t n = len > sizeof(tmp) - 1 ? sizeof(tmp) - 1 : len;
        memcpy(tmp, s, n);
        tmp[n] = '\0';
        pxe_debug_log(tmp);
        s += n;
        len -= n;
    }
}

static int file_ensure(bfile_t* f, size_t need) {
    if (need <= f->cap) return 0;
    size_t cap = f->cap ? f->cap : 128;
    while (cap < need) {
        if (cap > ((size_t)-1) / 2) return -1;
        cap *= 2;
    }
    uint8_t* nd = (uint8_t*)realloc(f->data, cap);
    if (!nd) return -1;
    memset(nd + f->cap, 0, cap - f->cap);
    f->data = nd;
    f->cap = cap;
    return 0;
}

FILE* fopen(const char* path, const char* mode) {
    if (!path || !mode) return NULL;
    bfile_t* f = (bfile_t*)calloc(1, sizeof(bfile_t));
    if (!f) return NULL;
    f->magic = BFILE_MAGIC;
    char m = mode[0];
    if (m == 'r') {
        void* data = NULL;
        size_t len = 0;
        if (bsys_read_file(path, &data, &len, 8u * 1024u * 1024u) != 0) {
            free(f);
            return NULL;
        }
        f->mode = BFILE_READ;
        f->data = (uint8_t*)data;
        f->size = len;
        f->cap = len;
        f->pos = 0;
        return (FILE*)f;
    }
    if (m == 'w' || m == 'a') {
        f->mode = BFILE_WRITE;
        f->path = strdup(path);
        if (!f->path) {
            free(f);
            return NULL;
        }
        if (m == 'a' && bsys_exists(path)) {
            void* data = NULL;
            size_t len = 0;
            if (bsys_read_file(path, &data, &len, 8u * 1024u * 1024u) == 0) {
                f->data = (uint8_t*)data;
                f->size = len;
                f->cap = len;
            }
        }
        f->pos = f->size;
        return (FILE*)f;
    }
    free(f);
    return NULL;
}

int fflush(FILE* stream) {
    if (!stream || stream->magic != BFILE_MAGIC) return -1;
    if (stream->mode == BFILE_WRITE && stream->path) {
        if (bsys_write_file(stream->path, stream->data ? stream->data : (const void*)"",
                            stream->size) != 0) {
            errno = EIO;
            return -1;
        }
    }
    return 0;
}

int fclose(FILE* stream) {
    if (!stream || stream->magic != BFILE_MAGIC) return -1;
    int rc = 0;
    if (stream->mode == BFILE_WRITE) rc = fflush(stream);
    if (stream->mode != BFILE_CONSOLE) {
        free(stream->data);
        free(stream->path);
        stream->data = NULL;
        stream->path = NULL;
    }
    if (stream != (FILE*)&g_stdin_obj && stream != (FILE*)&g_stdout_obj &&
        stream != (FILE*)&g_stderr_obj) {
        stream->magic = 0;
        free(stream);
    }
    return rc;
}

size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream) {
    if (!ptr || !stream || stream->magic != BFILE_MAGIC || stream->mode == BFILE_CONSOLE) return 0;
    if (size == 0 || nmemb == 0) return 0;
    if (size > ((size_t)-1) / nmemb) return 0;
    size_t total = size * nmemb;
    if (stream->mode != BFILE_READ || stream->pos >= stream->size) return 0;
    size_t avail = stream->size - stream->pos;
    if (total > avail) total = avail;
    memcpy(ptr, stream->data + stream->pos, total);
    stream->pos += total;
    return total / size;
}

size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream) {
    if (!ptr || !stream || stream->magic != BFILE_MAGIC) return 0;
    if (size == 0 || nmemb == 0) return 0;
    if (size > ((size_t)-1) / nmemb) return 0;
    size_t total = size * nmemb;
    if (stream->mode == BFILE_CONSOLE) {
        console_write((const char*)ptr, total);
        return nmemb;
    }
    if (stream->mode != BFILE_WRITE) return 0;
    if (stream->pos > stream->size) {
        if (file_ensure(stream, stream->pos) != 0) return 0;
        memset(stream->data + stream->size, 0, stream->pos - stream->size);
        stream->size = stream->pos;
    }
    if (file_ensure(stream, stream->pos + total) != 0) return 0;
    memcpy(stream->data + stream->pos, ptr, total);
    stream->pos += total;
    if (stream->pos > stream->size) stream->size = stream->pos;
    return nmemb;
}

int fseek(FILE* stream, long offset, int whence) {
    if (!stream || stream->magic != BFILE_MAGIC || stream->mode == BFILE_CONSOLE) return -1;
    long base = 0;
    if (whence == SEEK_CUR) base = (long)stream->pos;
    else if (whence == SEEK_END) base = (long)stream->size;
    else if (whence != SEEK_SET) return -1;
    long np = base + offset;
    if (np < 0) return -1;
    stream->pos = (size_t)np > stream->size ? stream->size : (size_t)np;
    return 0;
}

long ftell(FILE* stream) {
    if (!stream || stream->magic != BFILE_MAGIC) return -1;
    return (long)stream->pos;
}

int fgetc(FILE* stream) {
    if (!stream || stream->magic != BFILE_MAGIC || stream->mode != BFILE_READ) return EOF;
    if (stream->pos >= stream->size) return EOF;
    return (int)stream->data[stream->pos++];
}

int getchar(void) { (void)stdin; return EOF; }

char* fgets(char* s, int size, FILE* stream) {
    if (!s || size <= 0 || !stream || stream->magic != BFILE_MAGIC) return NULL;
    if (stream->mode != BFILE_READ) return NULL;
    int i = 0;
    while (i < size - 1) {
        int c = fgetc(stream);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return NULL;
    s[i] = '\0';
    return s;
}

int fputc(int c, FILE* stream) {
    unsigned char ch = (unsigned char)c;
    return fwrite(&ch, 1, 1, stream) == 1 ? (int)ch : EOF;
}

int fputs(const char* s, FILE* stream) {
    if (!s) return EOF;
    size_t n = strlen(s);
    return fwrite(s, 1, n, stream) == n ? 0 : EOF;
}

int putchar(int c) { return fputc(c, stdout); }
int puts(const char* s) {
    if (fputs(s, stdout) == EOF) return EOF;
    return fputc('\n', stdout) == EOF ? EOF : 0;
}

int vfprintf(FILE* stream, const char* fmt, va_list ap) {
    char tmp[512];
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, copy);
    va_end(copy);
    if (n < 0) return -1;
    if ((size_t)n < sizeof(tmp)) {
        fwrite(tmp, 1, (size_t)n, stream);
        return n;
    }
    char* big = (char*)malloc((size_t)n + 1u);
    if (!big) return -1;
    int n2 = vsnprintf(big, (size_t)n + 1u, fmt, ap);
    if (n2 > 0) fwrite(big, 1, (size_t)n2, stream);
    free(big);
    return n2;
}

int fprintf(FILE* stream, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int rc = vfprintf(stream, fmt, ap);
    va_end(ap);
    return rc;
}

int vprintf(const char* fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }

int printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int rc = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return rc;
}

int vsprintf(char* buf, const char* fmt, va_list ap) {
    return vsnprintf(buf, 65536u, fmt, ap);
}

int sprintf(char* buf, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int rc = vsnprintf(buf, 65536u, fmt, ap);
    va_end(ap);
    return rc;
}

/* Minimal sscanf: %d %i %u %x %s %c with h/l/ll/z modifiers. */
int sscanf(const char* str, const char* fmt, ...) {
    if (!str || !fmt) return 0;
    va_list ap;
    va_start(ap, fmt);
    const char* s = str;
    int assigned = 0;
    while (*fmt) {
        if (isspace((unsigned char)*fmt)) {
            while (isspace((unsigned char)*fmt)) fmt++;
            while (isspace((unsigned char)*s)) s++;
            continue;
        }
        if (*fmt != '%') {
            if (*s != *fmt) break;
            s++;
            fmt++;
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            if (*s != '%') break;
            s++;
            fmt++;
            continue;
        }
        int width = 0;
        while (isdigit((unsigned char)*fmt)) {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        int lmod = 0;
        if (*fmt == 'l') {
            lmod = 1;
            fmt++;
            if (*fmt == 'l') { lmod = 2; fmt++; }
        } else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') {
            lmod = 2;
            fmt++;
        } else if (*fmt == 'h') {
            lmod = -1;
            fmt++;
            if (*fmt == 'h') fmt++;
        }
        char spec = *fmt;
        if (!spec) break;
        fmt++;
        if (spec == 's') {
            while (isspace((unsigned char)*s)) s++;
            char* out = va_arg(ap, char*);
            int n = 0;
            while (*s && !isspace((unsigned char)*s) && (width == 0 || n < width)) {
                out[n++] = *s++;
            }
            out[n] = '\0';
            if (n == 0) break;
            assigned++;
        } else if (spec == 'c') {
            char* out = va_arg(ap, char*);
            if (!*s) break;
            *out = *s++;
            assigned++;
        } else if (spec == 'd' || spec == 'i' || spec == 'u' || spec == 'x' || spec == 'X') {
            while (isspace((unsigned char)*s)) s++;
            int base = (spec == 'd' || spec == 'u') ? 10 : (spec == 'i' ? 0 : 16);
            char* end = NULL;
            if (spec == 'd' || spec == 'i') {
                long long v = strtoll(s, &end, base);
                if (end == s) break;
                s = end;
                if (lmod == 2) *va_arg(ap, long long*) = v;
                else if (lmod == 1) *va_arg(ap, long*) = (long)v;
                else if (lmod == -1) *va_arg(ap, short*) = (short)v;
                else *va_arg(ap, int*) = (int)v;
            } else {
                unsigned long long v = strtoull(s, &end, base);
                if (end == s) break;
                s = end;
                if (lmod == 2) *va_arg(ap, unsigned long long*) = v;
                else if (lmod == 1) *va_arg(ap, unsigned long*) = (unsigned long)v;
                else if (lmod == -1) *va_arg(ap, unsigned short*) = (unsigned short)v;
                else *va_arg(ap, unsigned int*) = (unsigned int)v;
            }
            assigned++;
        } else {
            break;
        }
    }
    va_end(ap);
    return assigned;
}

void perror(const char* s) {
    if (s && *s) {
        console_write(s, strlen(s));
        console_write(": ", 2);
    }
    console_write("error\n", 6);
}

int remove(const char* path) { return bsys_unlink(path); }
int rename(const char* old_path, const char* new_path) {
    if (!old_path || !new_path) return -1;
    return pxe_rename(old_path, new_path) == 0 ? 0 : -1;
}

/* =========================================================================
 * stdlib / string helpers
 * ========================================================================= */

void exit(int status) { pxe_exit(status); }
void abort(void) { pxe_exit(-1); }

void* memchr(const void* s, int c, size_t n) {
    const uint8_t* p = (const uint8_t*)s;
    uint8_t target = (uint8_t)c;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == target) return (void*)(p + i);
    }
    return NULL;
}

void* memrchr(const void* s, int c, size_t n) {
    const uint8_t* p = (const uint8_t*)s;
    uint8_t target = (uint8_t)c;
    while (n > 0) {
        n--;
        if (p[n] == target) return (void*)(p + n);
    }
    return NULL;
}

char* strstr(const char* haystack, const char* needle) {
    if (!haystack || !needle) return NULL;
    if (!*needle) return (char*)haystack;
    for (const char* c = haystack; *c; c++) {
        const char* a = c;
        const char* b = needle;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return (char*)c;
    }
    return NULL;
}

char* strdup(const char* s) {
    if (!s) return NULL;
    size_t len = strlen(s) + 1;
    char* copy = (char*)malloc(len);
    if (copy) memcpy(copy, s, len);
    return copy;
}

char* strndup(const char* s, size_t n) {
    if (!s) return NULL;
    size_t len = strnlen(s, n);
    char* copy = (char*)malloc(len + 1);
    if (copy) {
        memcpy(copy, s, len);
        copy[len] = '\0';
    }
    return copy;
}

size_t strnlen(const char* s, size_t maxlen) {
    size_t n = 0;
    while (n < maxlen && s[n]) n++;
    return n;
}

size_t strspn(const char* s, const char* accept) {
    size_t n = 0;
    while (s[n] && strchr(accept, s[n])) n++;
    return n;
}

size_t strcspn(const char* s, const char* reject) {
    size_t n = 0;
    while (s[n] && !strchr(reject, s[n])) n++;
    return n;
}

char* strpbrk(const char* s, const char* accept) {
    while (*s) {
        if (strchr(accept, *s)) return (char*)s;
        s++;
    }
    return NULL;
}

int strncasecmp(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb) return ca - cb;
        if (!ca) return 0;
    }
    return 0;
}

char* stpcpy(char* dst, const char* src) {
    while ((*dst = *src) != '\0') { dst++; src++; }
    return dst;
}

static void swap_bytes(uint8_t* a, uint8_t* b, size_t size) {
    while (size--) {
        uint8_t t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

void qsort(void* base, size_t nmemb, size_t size,
           int (*compar)(const void*, const void*)) {
    if (!base || nmemb < 2 || size == 0 || !compar) return;
    uint8_t* arr = (uint8_t*)base;
    /* Shell sort: O(n log^2 n), non-recursive, zero stack risk. */
    for (size_t gap = nmemb / 2; gap > 0; gap /= 2) {
        for (size_t i = gap; i < nmemb; i++) {
            for (size_t j = i; j >= gap; j -= gap) {
                uint8_t* p1 = arr + (j - gap) * size;
                uint8_t* p2 = arr + j * size;
                if (compar(p1, p2) > 0) swap_bytes(p1, p2, size);
                else break;
            }
        }
    }
}

void* bsearch(const void* key, const void* base, size_t nmemb, size_t size,
              int (*compar)(const void*, const void*)) {
    if (!key || !base || !compar || size == 0) return NULL;
    size_t lo = 0, hi = nmemb;
    const uint8_t* arr = (const uint8_t*)base;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = compar(key, arr + mid * size);
        if (c == 0) return (void*)(arr + mid * size);
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

static int digit_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

static unsigned long long parse_uint(const char* nptr, char** endptr, int base,
                                     int* neg_out, int* overflow_out) {
    const char* p = nptr;
    *neg_out = 0;
    *overflow_out = 0;
    if (!p) {
        if (endptr) *endptr = NULL;
        return 0;
    }
    while (isspace((unsigned char)*p)) p++;
    if (*p == '-') { *neg_out = 1; p++; }
    else if (*p == '+') { p++; }
    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
        else if (p[0] == '0') { base = 8; p += 1; }
        else { base = 10; }
    } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }
    if (base < 2 || base > 36) {
        if (endptr) *endptr = (char*)nptr;
        return 0;
    }
    unsigned long long val = 0;
    int any = 0;
    for (;;) {
        int d = digit_value((unsigned char)*p);
        if (d < 0 || d >= base) break;
        any = 1;
        if (val > (ULLONG_MAX - (unsigned long long)d) / (unsigned long long)base) {
            *overflow_out = 1;
            val = ULLONG_MAX;
        } else {
            val = val * (unsigned long long)base + (unsigned long long)d;
        }
        p++;
    }
    if (endptr) *endptr = (char*)(any ? p : nptr);
    return val;
}

long strtol(const char* nptr, char** endptr, int base) {
    int neg = 0, ov = 0;
    unsigned long long v = parse_uint(nptr, endptr, base, &neg, &ov);
    if (neg) {
        if (v >= (unsigned long long)LONG_MAX + 1ULL) { errno = ERANGE; return LONG_MIN; }
        return -(long)v;
    }
    if (v > (unsigned long long)LONG_MAX) { errno = ERANGE; return LONG_MAX; }
    return (long)v;
}

unsigned long strtoul(const char* nptr, char** endptr, int base) {
    int neg = 0, ov = 0;
    unsigned long long v = parse_uint(nptr, endptr, base, &neg, &ov);
    if (v > (unsigned long long)ULONG_MAX) { errno = ERANGE; return ULONG_MAX; }
    if (ov) { errno = ERANGE; return ULONG_MAX; }
    return neg ? (unsigned long)(-(long)v) : (unsigned long)v;
}

long long strtoll(const char* nptr, char** endptr, int base) {
    int neg = 0, ov = 0;
    unsigned long long v = parse_uint(nptr, endptr, base, &neg, &ov);
    if (neg) {
        if (v > (unsigned long long)LLONG_MAX + 1ULL) { errno = ERANGE; return LLONG_MIN; }
        return -(long long)v;
    }
    if (v > (unsigned long long)LLONG_MAX) { errno = ERANGE; return LLONG_MAX; }
    return (long long)v;
}

unsigned long long strtoull(const char* nptr, char** endptr, int base) {
    int neg = 0, ov = 0;
    unsigned long long v = parse_uint(nptr, endptr, base, &neg, &ov);
    if (ov) errno = ERANGE;
    return neg ? (unsigned long long)(-(long long)v) : v;
}

int atoi(const char* s) { return (int)strtol(s, NULL, 10); }
long atol(const char* s) { return strtol(s, NULL, 10); }
long long atoll(const char* s) { return strtoll(s, NULL, 10); }

double strtod(const char* nptr, char** endptr) {
    if (endptr) *endptr = (char*)nptr;
    if (!nptr) return 0.0;
    const char* p = nptr;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '-') { neg = 1; p++; }
    else if (*p == '+') { p++; }
    double value = 0.0;
    int digits = 0;
    while (isdigit((unsigned char)*p)) {
        value = value * 10.0 + (double)(*p - '0');
        p++;
        digits++;
    }
    if (*p == '.') {
        p++;
        double scale = 0.1;
        while (isdigit((unsigned char)*p)) {
            value += (double)(*p - '0') * scale;
            scale *= 0.1;
            p++;
            digits++;
        }
    }
    if (digits == 0) {
        return 0.0;
    }
    if (*p == 'e' || *p == 'E') {
        const char* epos = p;
        p++;
        int eneg = 0;
        if (*p == '-') { eneg = 1; p++; }
        else if (*p == '+') p++;
        if (isdigit((unsigned char)*p)) {
            int exp = 0;
            while (isdigit((unsigned char)*p)) {
                if (exp < 10000) exp = exp * 10 + (*p - '0');
                p++;
            }
            if (eneg) exp = -exp;
            if (exp != 0) {
                if (exp > 400) value = value > 0 ? 1e308 * 10.0 : 0.0;
                else if (exp < -400) value = 0.0;
                else value *= pow(10.0, (double)exp);
            }
        } else {
            p = epos;
        }
    }
    if (endptr) *endptr = (char*)p;
    return neg ? -value : value;
}

float strtof(const char* nptr, char** endptr) {
    return (float)strtod(nptr, endptr);
}

static int g_rand_state = 0x1234567;
int rand(void) {
    g_rand_state = (int)((1103515245u * (unsigned int)g_rand_state + 12345u) & 0x7fffffffu);
    return g_rand_state;
}
void srand(unsigned int seed) { g_rand_state = (int)(seed & 0x7fffffffu); }
char* getenv(const char* name) { (void)name; return NULL; }

/* =========================================================================
 * unistd / sched
 * ========================================================================= */

int usleep(useconds_t usec) {
    if (usec > 0) pxe_sleep_us((uint64_t)usec);
    return 0;
}

unsigned int sleep(unsigned int seconds) {
    if (seconds > 0) pxe_sleep_ms(seconds * 1000u);
    return 0;
}

pid_t getpid(void) { return (pid_t)pxe_getpid(); }

static int detect_logical_cpus(void) {
    pxe_basic_sysinfo_t si;
    memset(&si, 0, sizeof(si));
    if (pxe_sys_get_basic_info(&si) == 0 && si.logical_cpus > 0) {
        int ncpu = (int)si.logical_cpus;
        if (ncpu > 64) ncpu = 64;
        return ncpu;
    }
    return 1;
}

long sysconf(int name) {
    if (name == _SC_NPROCESSORS_ONLN) return (long)detect_logical_cpus();
    return -1;
}

int sched_getaffinity(pid_t pid, size_t cpusetsize, cpu_set_t* mask) {
    (void)pid;
    if (!mask || cpusetsize < sizeof(cpu_set_t)) return -1;
    CPU_ZERO(mask);
    int ncpu = detect_logical_cpus();
    for (int i = 0; i < ncpu && i < CPU_SETSIZE; i++) CPU_SET(i, mask);
    return 0;
}

int sched_yield(void) {
    pxe_yield();
    return 0;
}

/* =========================================================================
 * POSIX pthread & semaphore shims backed by <pxe/thread.h>
 * ========================================================================= */

int pthread_attr_init(pthread_attr_t* attr) {
    if (!attr) return EINVAL;
    attr->policy = SCHED_OTHER;
    attr->scope = PTHREAD_SCOPE_SYSTEM;
    attr->stack_size = 128u * 1024u;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t* attr) {
    (void)attr;
    return 0;
}

int pthread_attr_setscope(pthread_attr_t* attr, int scope) {
    if (attr) attr->scope = scope;
    return 0;
}

int pthread_attr_setschedpolicy(pthread_attr_t* attr, int policy) {
    if (attr) attr->policy = policy;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t* attr, size_t stacksize) {
    if (attr) attr->stack_size = stacksize;
    return 0;
}

int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                   void* (*start_routine)(void*), void* arg) {
    if (!thread || !start_routine) return EINVAL;
    size_t st = (attr && attr->stack_size >= 65536u) ? attr->stack_size : (128u * 1024u);
    int rc = pxe_thread_create_ex(thread, start_routine, arg, st, NULL);
    return (rc == 0) ? 0 : EAGAIN;
}

int pthread_join(pthread_t thread, void** retval) {
    int st = 0;
    int rc = pxe_thread_join(thread, &st);
    if (retval) *retval = (void*)(intptr_t)st;
    return (rc == 0) ? 0 : EINVAL;
}

pthread_t pthread_self(void) {
    return (pthread_t)(uint64_t)(unsigned int)pxe_getpid();
}

int pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr) {
    (void)attr;
    if (!mutex) return EINVAL;
    pxe_mutex_init(mutex);
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t* mutex) {
    (void)mutex;
    return 0;
}

int pthread_mutex_lock(pthread_mutex_t* mutex) {
    if (!mutex) return EINVAL;
    pxe_mutex_lock(mutex);
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t* mutex) {
    if (!mutex) return EINVAL;
    return pxe_mutex_trylock(mutex) == 0 ? 0 : EBUSY;
}

int pthread_mutex_unlock(pthread_mutex_t* mutex) {
    if (!mutex) return EINVAL;
    pxe_mutex_unlock(mutex);
    return 0;
}

int pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr) {
    (void)attr;
    if (!cond) return EINVAL;
    pxe_cond_init(cond);
    return 0;
}

int pthread_cond_destroy(pthread_cond_t* cond) {
    (void)cond;
    return 0;
}

int pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex) {
    if (!cond || !mutex) return EINVAL;
    pxe_cond_wait(cond, mutex);
    return 0;
}

static uint64_t timespec_rel_ns(const struct timespec* abstime) {
    if (!abstime) return 0;
    uint64_t now_ns = pxe_get_time_ns();
    uint64_t tgt_ns = (uint64_t)abstime->tv_sec * 1000000000ULL + (uint64_t)abstime->tv_nsec;
    if (tgt_ns <= now_ns) return 1ULL;
    return tgt_ns - now_ns;
}

int pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex,
                           const struct timespec* abstime) {
    if (!cond || !mutex || !abstime) return EINVAL;
    uint64_t rel = timespec_rel_ns(abstime);
    int rc = pxe_cond_timedwait(cond, mutex, rel);
    return (rc == -110) ? ETIMEDOUT : 0;
}

int pthread_cond_signal(pthread_cond_t* cond) {
    if (!cond) return EINVAL;
    pxe_cond_signal(cond);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t* cond) {
    if (!cond) return EINVAL;
    pxe_cond_broadcast(cond);
    return 0;
}

int sem_init(sem_t* sem, int pshared, unsigned int value) {
    (void)pshared;
    if (!sem) { errno = EINVAL; return -1; }
    pxe_sem_init(sem, (uint32_t)value);
    return 0;
}

int sem_destroy(sem_t* sem) {
    (void)sem;
    return 0;
}

int sem_wait(sem_t* sem) {
    if (!sem) { errno = EINVAL; return -1; }
    pxe_sem_wait(sem);
    return 0;
}

int sem_trywait(sem_t* sem) {
    if (!sem) { errno = EINVAL; return -1; }
    if (pxe_sem_trywait(sem) == 0) return 0;
    errno = EAGAIN;
    return -1;
}

int sem_timedwait(sem_t* sem, const struct timespec* abs_timeout) {
    if (!sem || !abs_timeout) { errno = EINVAL; return -1; }
    for (;;) {
        if (pxe_sem_trywait(sem) == 0) return 0;
        uint64_t now_ns = pxe_get_time_ns();
        uint64_t tgt_ns = (uint64_t)abs_timeout->tv_sec * 1000000000ULL + (uint64_t)abs_timeout->tv_nsec;
        if (tgt_ns <= now_ns) {
            errno = ETIMEDOUT;
            return -1;
        }
        int rc = pxe_futex_wait(&sem->count, 0u, tgt_ns - now_ns);
        if (rc == -110) {
            errno = ETIMEDOUT;
            return -1;
        }
    }
}

int sem_post(sem_t* sem) {
    if (!sem) { errno = EINVAL; return -1; }
    pxe_sem_post(sem);
    return 0;
}

int sem_getvalue(sem_t* sem, int* sval) {
    if (!sem || !sval) { errno = EINVAL; return -1; }
    *sval = (int)__atomic_load_n(&sem->count, __ATOMIC_RELAXED);
    return 0;
}
