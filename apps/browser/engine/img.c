/* Image decoding via stb_image (public domain / MIT) and LRU cache. */
#include "img.h"
#include <stdlib.h>
#include <string.h>

#ifndef BENGINE_NO_STB_IMAGE
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_PSD
#define STBI_NO_PNM
#define STBI_NO_PIC
#include "stb_image.h"
#else
static unsigned char* stbi_load_from_memory(const unsigned char* b, int len, int* x, int* y, int* c, int req) {
    (void)b; (void)len; (void)x; (void)y; (void)c; (void)req;
    return NULL;
}
static void stbi_image_free(void* p) { free(p); }
#endif

#define BIMG_MAX_DIM 8192
#define BIMG_MAX_PIXELS (16 * 1024 * 1024)
#define BIMG_CACHE_MAX 32
#define BIMG_CACHE_MAX_BYTES (32u * 1024u * 1024u)

int bimg_decode(const void* data, size_t len, bimg_t** out) {
    if (!out) return -1;
    *out = NULL;
    if (!data || len < 4 || len > 64u * 1024u * 1024u) return -1;
    int w = 0, h = 0, comp = 0;
    unsigned char* rgba = stbi_load_from_memory((const unsigned char*)data, (int)len, &w, &h, &comp, 4);
    if (!rgba) return -1;
    if (w <= 0 || h <= 0 || w > BIMG_MAX_DIM || h > BIMG_MAX_DIM || (long long)w * h > BIMG_MAX_PIXELS) {
        stbi_image_free(rgba);
        return -1;
    }
    bimg_t* img = (bimg_t*)malloc(sizeof(bimg_t));
    if (!img) { stbi_image_free(rgba); return -1; }
    uint32_t* px = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!px) { free(img); stbi_image_free(rgba); return -1; }
    for (int i = 0; i < w * h; ++i) {
        uint32_t r = rgba[i * 4 + 0], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2], a = rgba[i * 4 + 3];
        px[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    stbi_image_free(rgba);
    img->w = w;
    img->h = h;
    img->pixels = px;
    *out = img;
    return 0;
}

void bimg_free(bimg_t* img) {
    if (!img) return;
    free(img->pixels);
    free(img);
}

/* ---- base64 / data URI helpers ---- */

static int b64_val(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static unsigned char* img_base64_decode(const char* in, size_t len, size_t* out_len) {
    unsigned char* out = (unsigned char*)malloc((len / 4 + 1) * 3 + 4);
    if (!out) return NULL;
    size_t o = 0;
    int vals[4];
    int nv = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = in[i];
        if (c == '=' ) { vals[nv++] = -2; }
        else {
            int v = b64_val((unsigned char)c);
            if (v < 0) continue; /* skip whitespace / garbage */
            vals[nv++] = v;
        }
        if (nv == 4) {
            if (vals[0] < 0 || vals[1] < 0) { nv = 0; continue; }
            out[o++] = (unsigned char)((vals[0] << 2) | ((vals[1] & 0x30) >> 4));
            if (vals[2] >= 0) {
                out[o++] = (unsigned char)(((vals[1] & 0x0F) << 4) | ((vals[2] & 0x3C) >> 2));
                if (vals[3] >= 0)
                    out[o++] = (unsigned char)(((vals[2] & 0x03) << 6) | vals[3]);
            }
            nv = 0;
        }
    }
    *out_len = o;
    return out;
}

static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static unsigned char* img_data_uri(const char* url, size_t* out_len) {
    if (strncmp(url, "data:", 5) != 0) return NULL;
    const char* comma = strchr(url, ',');
    if (!comma) return NULL;
    int is_b64 = 0;
    for (const char* p = url + 5; p < comma; ++p) {
        if (p + 6 <= comma && (p[0] == 'b' || p[0] == 'B') &&
            (p[1] == 'a' || p[1] == 'A') && (p[2] == 's' || p[2] == 'S') &&
            (p[3] == 'e' || p[3] == 'E') && (p[4] == '6') && (p[5] == '4')) {
            is_b64 = 1;
            break;
        }
    }
    const char* body = comma + 1;
    size_t blen = strlen(body);
    if (is_b64) return img_base64_decode(body, blen, out_len);
    /* percent-decoding */
    unsigned char* out = (unsigned char*)malloc(blen + 1);
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < blen; ++i) {
        if (body[i] == '%' && i + 2 < blen) {
            int h1 = hexv((unsigned char)body[i + 1]), h2 = hexv((unsigned char)body[i + 2]);
            if (h1 >= 0 && h2 >= 0) { out[o++] = (unsigned char)((h1 << 4) | h2); i += 2; continue; }
        }
        out[o++] = (unsigned char)body[i];
    }
    *out_len = o;
    return out;
}

/* ---- per-document cache ---- */

typedef struct bimg_entry {
    char* url;
    bimg_t* img;
    uint32_t stamp;
    struct bimg_entry* next;
} bimg_entry_t;

typedef struct bimg_ctx {
    bimg_entry_t* head;
    int count;
    uint32_t stamp;
    size_t bytes;
} bimg_ctx_t;

static bimg_ctx_t* img_ctx(bdoc_t* doc, int create) {
    if (!doc) return NULL;
    bimg_ctx_t* ctx = (bimg_ctx_t*)doc->images;
    if (ctx || !create) return ctx;
    ctx = (bimg_ctx_t*)calloc(1, sizeof(bimg_ctx_t));
    if (ctx) doc->images = ctx;
    return ctx;
}

static void img_remove_entry(bimg_ctx_t* ctx, bimg_entry_t* prev, bimg_entry_t* e) {
    if (prev) prev->next = e->next;
    else ctx->head = e->next;
    ctx->count--;
    if (e->img) ctx->bytes -= (size_t)e->img->w * (size_t)e->img->h * 4u;
    free(e->url);
    bimg_free(e->img);
    free(e);
}

int bimg_set_data(bdoc_t* doc, const char* url, const void* data, size_t len) {
    if (!doc || !url || !url[0]) return 0;
    bimg_ctx_t* ctx = img_ctx(doc, 1);
    if (!ctx) return 0;
    unsigned char* decoded_buf = NULL;
    size_t dlen = 0;
    if (!data) {
        if (strncmp(url, "data:", 5) == 0) {
            decoded_buf = img_data_uri(url, &dlen);
            if (!decoded_buf) return 0;
            data = decoded_buf;
            len = dlen;
        } else {
            return 0;
        }
    }
    bimg_t* img = NULL;
    int rc = bimg_decode(data, len, &img);
    free(decoded_buf);
    if (rc != 0) return 0;
    /* replace an existing entry for this URL */
    for (bimg_entry_t* e = ctx->head; e; e = e->next) {
        if (strcmp(e->url, url) == 0) {
            ctx->bytes -= (size_t)e->img->w * (size_t)e->img->h * 4u;
            bimg_free(e->img);
            e->img = img;
            e->stamp = ++ctx->stamp;
            ctx->bytes += (size_t)img->w * (size_t)img->h * 4u;
            /* evict LRU entries when over limits */
            while (ctx->count > BIMG_CACHE_MAX || ctx->bytes > BIMG_CACHE_MAX_BYTES) {
                bimg_entry_t* lru = NULL, *lru_prev = NULL, *p = NULL;
                for (bimg_entry_t* it = ctx->head; it; p = it, it = it->next) {
                    if (it->url == e->url) continue;
                    if (!lru || it->stamp < lru->stamp) { lru = it; lru_prev = p; }
                }
                if (!lru) break;
                img_remove_entry(ctx, lru_prev, lru);
            }
            return 1;
        }
    }
    bimg_entry_t* ne = (bimg_entry_t*)calloc(1, sizeof(bimg_entry_t));
    if (!ne) { bimg_free(img); return 0; }
    ne->url = bdom_strdup(url);
    if (!ne->url) { free(ne); bimg_free(img); return 0; }
    ne->img = img;
    ne->stamp = ++ctx->stamp;
    ne->next = ctx->head;
    ctx->head = ne;
    ctx->count++;
    ctx->bytes += (size_t)img->w * (size_t)img->h * 4u;
    while (ctx->count > BIMG_CACHE_MAX || ctx->bytes > BIMG_CACHE_MAX_BYTES) {
        bimg_entry_t* lru = NULL, *lru_prev = NULL, *p = NULL;
        for (bimg_entry_t* it = ctx->head; it; p = it, it = it->next) {
            if (it == ne) continue;
            if (!lru || it->stamp < lru->stamp) { lru = it; lru_prev = p; }
        }
        if (!lru) break;
        img_remove_entry(ctx, lru_prev, lru);
    }
    return 1;
}

const bimg_t* bimg_find(bdoc_t* doc, const char* url) {
    if (!doc || !url) return NULL;
    bimg_ctx_t* ctx = img_ctx(doc, 0);
    if (!ctx) return NULL;
    for (bimg_entry_t* e = ctx->head; e; e = e->next) {
        if (strcmp(e->url, url) == 0) {
            e->stamp = ++ctx->stamp;
            return e->img;
        }
    }
    return NULL;
}

void bimg_ctx_free(bdoc_t* doc) {
    if (!doc || !doc->images) return;
    bimg_ctx_t* ctx = (bimg_ctx_t*)doc->images;
    bimg_entry_t* e = ctx->head;
    while (e) {
        bimg_entry_t* n = e->next;
        free(e->url);
        bimg_free(e->img);
        free(e);
        e = n;
    }
    free(ctx);
    doc->images = NULL;
}

int bimg_cache_count(bdoc_t* doc) {
    bimg_ctx_t* ctx = img_ctx(doc, 0);
    return ctx ? ctx->count : 0;
}
