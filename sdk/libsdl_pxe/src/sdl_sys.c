/*
 * Pixel Neko OS - libsdl_pxe Timers, IOStream, Paths, Hints, Properties & Std (MIT)
 */

#include "sdl_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <pxe/fs.h>

static char g_sdl_error[256] = "";
static Uint64 g_sdl_boot_ns = 0;

/* =========================================================================
 * Alloc & String Helpers
 * ========================================================================= */
void* SDL_malloc(size_t size) { return malloc(size); }
void* SDL_calloc(size_t nmemb, size_t size) { return calloc(nmemb, size); }
void* SDL_realloc(void* mem, size_t size) { return realloc(mem, size); }
void  SDL_free(void* mem) { free(mem); }

size_t SDL_strlcpy(char* dst, const char* src, size_t maxlen) {
    if (!src) src = "";
    size_t slen = strlen(src);
    if (dst && maxlen > 0) {
        size_t copy = slen < maxlen - 1 ? slen : maxlen - 1;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return slen;
}

size_t SDL_strlcat(char* dst, const char* src, size_t maxlen) {
    if (!dst || !src || maxlen == 0) return 0;
    size_t dlen = strlen(dst);
    if (dlen >= maxlen) return maxlen + strlen(src);
    return dlen + SDL_strlcpy(dst + dlen, src, maxlen - dlen);
}

char* SDL_strdup(const char* str) {
    if (!str) return NULL;
    size_t n = strlen(str) + 1;
    char* p = (char*)malloc(n);
    if (p) memcpy(p, str, n);
    return p;
}

/* Minimal UTF-8 / ASCII passthrough iconv */
SDL_iconv_t SDL_iconv_open(const char* tocode, const char* fromcode) {
    (void)tocode; (void)fromcode;
    return (SDL_iconv_t)(uintptr_t)1;
}

int SDL_iconv_close(SDL_iconv_t cd) {
    (void)cd;
    return 0;
}

size_t SDL_iconv(SDL_iconv_t cd, const char** inbuf, size_t* inbytesleft,
                 char** outbuf, size_t* outbytesleft) {
    (void)cd;
    if (!inbuf || !*inbuf || !inbytesleft || !outbuf || !*outbuf || !outbytesleft) return 0;
    size_t n = (*inbytesleft < *outbytesleft) ? *inbytesleft : *outbytesleft;
    memcpy(*outbuf, *inbuf, n);
    *inbuf += n;
    *inbytesleft -= n;
    *outbuf += n;
    *outbytesleft -= n;
    return 0;
}

char* SDL_iconv_string(const char* tocode, const char* fromcode,
                       const char* inbuf, size_t inbytesleft) {
    (void)tocode; (void)fromcode;
    if (!inbuf) return NULL;
    char* out = (char*)malloc(inbytesleft + 4);
    if (!out) return NULL;
    memcpy(out, inbuf, inbytesleft);
    out[inbytesleft] = '\0';
    return out;
}

/* =========================================================================
 * Error & Log
 * ========================================================================= */
const char* SDL_GetError(void) { return g_sdl_error; }

bool SDL_SetError(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_sdl_error, sizeof(g_sdl_error), fmt ? fmt : "", ap);
    va_end(ap);
    return false;
}

void SDL_ClearError(void) { g_sdl_error[0] = '\0'; }

void SDL_LogMessage(int category, SDL_LogPriority priority, const char* fmt, ...) {
    (void)category; (void)priority;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf) - 2, fmt ? fmt : "", ap);
    va_end(ap);
    size_t len = strlen(buf);
    if (len == 0 || buf[len - 1] != '\n') {
        buf[len++] = '\n';
        buf[len] = '\0';
    }
    pxe_debug_log(buf);
}

/* =========================================================================
 * Hints & Properties
 * ========================================================================= */
typedef struct {
    char name[48];
    char val[128];
} sdl_hint_entry_t;

static sdl_hint_entry_t g_hints[16];
static int g_hint_count = 0;

bool SDL_SetHint(const char* name, const char* value) {
    if (!name) return false;
    for (int i = 0; i < g_hint_count; i++) {
        if (strcmp(g_hints[i].name, name) == 0) {
            SDL_strlcpy(g_hints[i].val, value ? value : "", sizeof(g_hints[i].val));
            return true;
        }
    }
    if (g_hint_count < 16) {
        SDL_strlcpy(g_hints[g_hint_count].name, name, sizeof(g_hints[0].name));
        SDL_strlcpy(g_hints[g_hint_count].val, value ? value : "", sizeof(g_hints[0].val));
        g_hint_count++;
        return true;
    }
    return false;
}

const char* SDL_GetHint(const char* name) {
    if (!name) return NULL;
    for (int i = 0; i < g_hint_count; i++) {
        if (strcmp(g_hints[i].name, name) == 0) return g_hints[i].val;
    }
    return NULL;
}

typedef struct {
    bool   used;
    char   keys[8][48];
    Sint64 vals[8];
    int    count;
} sdl_props_t;

static sdl_props_t g_props[16];

SDL_PropertiesID SDL_CreateProperties(void) {
    for (int i = 0; i < 16; i++) {
        if (!g_props[i].used) {
            memset(&g_props[i], 0, sizeof(g_props[i]));
            g_props[i].used = true;
            return (SDL_PropertiesID)(i + 1);
        }
    }
    return 0;
}

void SDL_DestroyProperties(SDL_PropertiesID props) {
    int idx = (int)props - 1;
    if (idx >= 0 && idx < 16) g_props[idx].used = false;
}

bool SDL_SetNumberProperty(SDL_PropertiesID props, const char* name, Sint64 value) {
    int idx = (int)props - 1;
    if (idx < 0 || idx >= 16 || !g_props[idx].used || !name) return false;
    sdl_props_t* p = &g_props[idx];
    for (int i = 0; i < p->count; i++) {
        if (strcmp(p->keys[i], name) == 0) { p->vals[i] = value; return true; }
    }
    if (p->count < 8) {
        SDL_strlcpy(p->keys[p->count], name, sizeof(p->keys[0]));
        p->vals[p->count] = value;
        p->count++;
        return true;
    }
    return false;
}

Sint64 SDL_GetNumberProperty(SDL_PropertiesID props, const char* name, Sint64 default_value) {
    int idx = (int)props - 1;
    if (idx < 0 || idx >= 16 || !g_props[idx].used || !name) return default_value;
    sdl_props_t* p = &g_props[idx];
    for (int i = 0; i < p->count; i++) {
        if (strcmp(p->keys[i], name) == 0) return p->vals[i];
    }
    return default_value;
}

/* =========================================================================
 * Timers
 * ========================================================================= */
Uint64 SDL_GetTicks(void) {
    Uint64 now = pxe_get_time_ns();
    if (g_sdl_boot_ns == 0) g_sdl_boot_ns = now;
    return (now - g_sdl_boot_ns) / 1000000ULL;
}

Uint64 SDL_GetTicks64(void) { return SDL_GetTicks(); }
Uint64 SDL_GetPerformanceCounter(void) { return pxe_get_time_ns(); }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000000ULL; }

void SDL_Delay(Uint32 ms) {
    if (ms == 0) pxe_yield();
    else pxe_sleep_us((uint64_t)ms * 1000ULL);
}

void SDL_DelayNS(Uint64 ns) {
    if (ns < 1000ULL) pxe_yield();
    else pxe_sleep_us(ns / 1000ULL);
}

/* =========================================================================
 * IOStream
 * ========================================================================= */
struct SDL_IOStream {
    int            is_mem;
    FILE*          fp;
    uint8_t*       mem;
    const uint8_t* cmem;
    size_t         size;
    size_t         pos;
};

SDL_IOStream* SDL_IOFromFile(const char* file, const char* mode) {
    if (!file || !mode) return NULL;
    FILE* fp = fopen(file, mode);
    if (!fp) return NULL;
    SDL_IOStream* io = (SDL_IOStream*)calloc(1, sizeof(SDL_IOStream));
    if (!io) { fclose(fp); return NULL; }
    io->is_mem = 0;
    io->fp = fp;
    return io;
}

SDL_IOStream* SDL_IOFromMem(void* mem, size_t size) {
    if (!mem && size > 0) return NULL;
    SDL_IOStream* io = (SDL_IOStream*)calloc(1, sizeof(SDL_IOStream));
    if (!io) return NULL;
    io->is_mem = 1;
    io->mem = (uint8_t*)mem;
    io->cmem = (const uint8_t*)mem;
    io->size = size;
    return io;
}

SDL_IOStream* SDL_IOFromConstMem(const void* mem, size_t size) {
    if (!mem && size > 0) return NULL;
    SDL_IOStream* io = (SDL_IOStream*)calloc(1, sizeof(SDL_IOStream));
    if (!io) return NULL;
    io->is_mem = 1;
    io->cmem = (const uint8_t*)mem;
    io->size = size;
    return io;
}

size_t SDL_ReadIO(SDL_IOStream* ctx, void* ptr, size_t size) {
    if (!ctx || !ptr || size == 0) return 0;
    if (!ctx->is_mem) return fread(ptr, 1, size, ctx->fp);
    size_t rem = (ctx->pos < ctx->size) ? (ctx->size - ctx->pos) : 0;
    if (size > rem) size = rem;
    if (size > 0) {
        memcpy(ptr, ctx->cmem + ctx->pos, size);
        ctx->pos += size;
    }
    return size;
}

size_t SDL_WriteIO(SDL_IOStream* ctx, const void* ptr, size_t size) {
    if (!ctx || !ptr || size == 0) return 0;
    if (!ctx->is_mem) return fwrite(ptr, 1, size, ctx->fp);
    if (!ctx->mem) return 0;
    size_t rem = (ctx->pos < ctx->size) ? (ctx->size - ctx->pos) : 0;
    if (size > rem) size = rem;
    if (size > 0) {
        memcpy(ctx->mem + ctx->pos, ptr, size);
        ctx->pos += size;
    }
    return size;
}

Sint64 SDL_SeekIO(SDL_IOStream* ctx, Sint64 offset, SDL_IOWhence whence) {
    if (!ctx) return -1;
    if (!ctx->is_mem) {
        int w = (whence == SDL_IO_SEEK_CUR) ? SEEK_CUR :
                (whence == SDL_IO_SEEK_END) ? SEEK_END : SEEK_SET;
        if (fseek(ctx->fp, (long)offset, w) != 0) return -1;
        return (Sint64)ftell(ctx->fp);
    }
    Sint64 target = 0;
    if (whence == SDL_IO_SEEK_SET) target = offset;
    else if (whence == SDL_IO_SEEK_CUR) target = (Sint64)ctx->pos + offset;
    else target = (Sint64)ctx->size + offset;
    if (target < 0) target = 0;
    if ((size_t)target > ctx->size) target = (Sint64)ctx->size;
    ctx->pos = (size_t)target;
    return (Sint64)ctx->pos;
}

Sint64 SDL_TellIO(SDL_IOStream* ctx) {
    if (!ctx) return -1;
    if (!ctx->is_mem) return (Sint64)ftell(ctx->fp);
    return (Sint64)ctx->pos;
}

Sint64 SDL_GetIOSize(SDL_IOStream* ctx) {
    if (!ctx) return -1;
    if (ctx->is_mem) return (Sint64)ctx->size;
    long cur = ftell(ctx->fp);
    if (fseek(ctx->fp, 0, SEEK_END) != 0) return -1;
    long end = ftell(ctx->fp);
    fseek(ctx->fp, cur, SEEK_SET);
    return (Sint64)end;
}

bool SDL_CloseIO(SDL_IOStream* ctx) {
    if (!ctx) return false;
    if (!ctx->is_mem && ctx->fp) fclose(ctx->fp);
    free(ctx);
    return true;
}

/* =========================================================================
 * Paths
 * ========================================================================= */
static char g_base_path[64] = "C:\\GAME\\";
static char g_user_folder[64] = "C:\\GAME\\";

static char get_sys_drive_char(void) {
    pxe_basic_sysinfo_t info;
    memset(&info, 0, sizeof(info));
    if (pxe_sys_get_basic_info(&info) == 0 && info.system_drive >= 'C' && info.system_drive <= 'Z') {
        return info.system_drive;
    }
    return 'C';
}

const char* SDL_GetBasePath(void) {
    char d = get_sys_drive_char();
    snprintf(g_base_path, sizeof(g_base_path), "%c:\\GAME\\", d);
    return g_base_path;
}

char* SDL_GetPrefPath(const char* org, const char* app) {
    (void)org;
    char d = get_sys_drive_char();
    const char* name = (app && app[0]) ? app : "app";
    char* out = (char*)malloc(128);
    if (!out) return NULL;
    char dir1[64];
    snprintf(dir1, sizeof(dir1), "%c:\\GAME", d);
    pxe_mkdir(dir1);
    snprintf(out, 128, "%c:\\GAME\\%s", d, name);
    pxe_mkdir(out);
    SDL_strlcat(out, "\\", 128);
    return out;
}

const char* SDL_GetUserFolder(SDL_Folder folder) {
    (void)folder;
    char d = get_sys_drive_char();
    snprintf(g_user_folder, sizeof(g_user_folder), "%c:\\GAME\\", d);
    return g_user_folder;
}
