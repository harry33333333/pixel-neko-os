/* Image cache implementation. */
#include "image_cache.h"
#include "svg.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <ctype.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#include "stb_image.h"

#include <webp/decode.h>

enum { IMG_FAILED = 0, IMG_BITMAP = 1, IMG_SVG = 2 };

#define NEKO_IMAGE_MAX_DIM         4096
#define NEKO_IMAGE_MAX_PIXELS      (8u * 1024u * 1024u)
#define NEKO_IMAGE_CACHE_MAX_BYTES (24u * 1024u * 1024u)

struct neko_image {
    char     *url;
    int       kind;
    int       width, height;   /* intrinsic CSS px */
    uint32_t *pixels;          /* bitmap, straight 0xAARRGGBB, pxw x pxh */
    int       pxw, pxh;
    neko_svg *svg;
    /* cached SVG raster */
    uint32_t *raster;
    int       rw, rh;
    uint64_t  last_use;
};

struct neko_image_cache {
    neko_resource_fn load;
    void *user;
    neko_image **items;
    size_t count, cap;
    size_t pixel_bytes;
    uint64_t use_seq;
};

#define NEKO_ERR_STR ""

static char *dupstr(const char *s)
{
    if(!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if(p) memcpy(p, s, n);
    return p;
}

static uint32_t word_from_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static int image_dims_ok(int w, int h)
{
    return w > 0 && h > 0 && w <= NEKO_IMAGE_MAX_DIM && h <= NEKO_IMAGE_MAX_DIM &&
           (uint64_t)w * (uint64_t)h <= (uint64_t)NEKO_IMAGE_MAX_PIXELS;
}

static uint32_t *decode_webp_pixels(const uint8_t *data, size_t len, int *out_w, int *out_h)
{
    int w = 0, h = 0;
    if(!WebPGetInfo(data, len, &w, &h) || !image_dims_ok(w, h)) return NULL;
    size_t bytes = (size_t)w * (size_t)h * 4u;
    uint32_t *px = (uint32_t *)malloc(bytes);
    if(!px) return NULL;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if(!WebPDecodeBGRAInto(data, len, (uint8_t *)px, bytes, w * 4))
    {
        free(px);
        return NULL;
    }
#else
    if(!WebPDecodeRGBAInto(data, len, (uint8_t *)px, bytes, w * 4))
    {
        free(px);
        return NULL;
    }
    uint8_t *raw = (uint8_t *)px;
    for(size_t i = 0, n = (size_t)w * (size_t)h; i < n; i++)
        px[i] = word_from_rgba(raw[i * 4], raw[i * 4 + 1], raw[i * 4 + 2], raw[i * 4 + 3]);
#endif
    *out_w = w;
    *out_h = h;
    return px;
}

static int looks_like_svg(const uint8_t *data, size_t len)
{
    size_t i = 0;
    if(len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) i = 3;
    while(i < len && isspace((unsigned char)data[i])) i++;
    if(i + 4 <= len && strncmp((const char *)data + i, "<svg", 4) == 0) return 1;
    if(i + 5 <= len && strncmp((const char *)data + i, "<?xml", 5) == 0)
    {
        /* search for <svg within first 2 KiB */
        size_t lim = len < 2048 ? len : 2048;
        for(size_t k = i; k + 4 <= lim; k++)
            if(strncmp((const char *)data + k, "<svg", 4) == 0) return 1;
    }
    return 0;
}

neko_image *neko_image_decode(const uint8_t *data, size_t len, const char *url)
{
    if(!data || len < 4) return NULL;
    neko_image *img = (neko_image *)calloc(1, sizeof(*img));
    if(!img) return NULL;
    img->url = dupstr(url ? url : "");

    if(looks_like_svg(data, len))
    {
        img->svg = neko_svg_load((const char *)data, len, 0, 0);
        if(img->svg)
        {
            float w = 0, h = 0;
            neko_svg_size(img->svg, &w, &h);
            img->kind = IMG_SVG;
            img->width = (int)ceilf(w);
            img->height = (int)ceilf(h);
            return img;
        }
    }

    /* WebP (RIFF....WEBP) */
    if(len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0)
    {
        int w = 0, h = 0;
        uint32_t *px = decode_webp_pixels(data, len, &w, &h);
        if(px)
        {
            img->pixels = px;
            img->pxw = w; img->pxh = h; img->width = w; img->height = h;
            img->kind = IMG_BITMAP;
            return img;
        }
    }

    /* PNG/JPEG/GIF/BMP via stb_image (single buffer, converted in-place) */
    int iw = 0, ih = 0, icomp = 0;
    int info_ok = stbi_info_from_memory(data, (int)len, &iw, &ih, &icomp);
    if(!info_ok || image_dims_ok(iw, ih))
    {
        int w = 0, h = 0, comp = 0;
        unsigned char *rgba = stbi_load_from_memory(data, (int)len, &w, &h, &comp, 4);
        if(!rgba && w == 0 && len > 12)
        {
            /* stb_image fails for some WebP streams; try libwebp unconditionally */
            int ww = 0, hh = 0;
            uint32_t *px = decode_webp_pixels(data, len, &ww, &hh);
            if(px)
            {
                img->pixels = px;
                img->pxw = ww; img->pxh = hh; img->width = ww; img->height = hh;
                img->kind = IMG_BITMAP;
                return img;
            }
        }
        if(rgba && image_dims_ok(w, h))
        {
            uint32_t *px = (uint32_t *)(void *)rgba;
            for(size_t i = 0, n = (size_t)w * (size_t)h; i < n; i++)
                px[i] = word_from_rgba(rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2], rgba[i * 4 + 3]);
            img->pixels = px;
            img->pxw = w; img->pxh = h; img->width = w; img->height = h;
            img->kind = IMG_BITMAP;
            return img;
        }
        else if(rgba) stbi_image_free(rgba);
    }

    img->kind = IMG_FAILED;
    return img;
}

neko_image_cache *neko_image_cache_create(neko_resource_fn load, void *user)
{
    neko_image_cache *c = (neko_image_cache *)calloc(1, sizeof(*c));
    if(!c) return NULL;
    c->load = load;
    c->user = user;
    return c;
}

void neko_image_destroy_decoded(neko_image *img)
{
    if(!img) return;
    free(img->url);
    free(img->pixels);
    free(img->raster);
    if(img->svg) neko_svg_destroy(img->svg);
    free(img);
}

void neko_image_cache_clear(neko_image_cache *cache)
{
    if(!cache) return;
    for(size_t i = 0; i < cache->count; i++) neko_image_destroy_decoded(cache->items[i]);
    cache->count = 0;
    cache->pixel_bytes = 0;
}

void neko_image_cache_destroy(neko_image_cache *cache)
{
    if(!cache) return;
    neko_image_cache_clear(cache);
    free(cache->items);
    free(cache);
}

static int img_hexval(char c)
{
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static uint8_t *img_decode_data_uri(const char *url, size_t *out_len)
{
    if(!url || !out_len) return NULL;
    *out_len = 0;
    if(strncmp(url, "data:", 5) != 0 && strncmp(url, "DATA:", 5) != 0)
    {
        if((url[0] != 'd' && url[0] != 'D') || (url[1] != 'a' && url[1] != 'A') ||
           (url[2] != 't' && url[2] != 'T') || (url[3] != 'a' && url[3] != 'A') || url[4] != ':')
            return NULL;
    }
    const char *comma = strchr(url + 5, ',');
    if(!comma) return NULL;

    int is_b64 = 0;
    for(const char *p = url + 5; p + 7 <= comma; p++)
    {
        if(p[0] == ';' &&
           (p[1] == 'b' || p[1] == 'B') && (p[2] == 'a' || p[2] == 'A') &&
           (p[3] == 's' || p[3] == 'S') && (p[4] == 'e' || p[4] == 'E') &&
           p[5] == '6' && p[6] == '4')
        {
            is_b64 = 1;
            break;
        }
    }

    const char *payload = comma + 1;
    size_t plen = strlen(payload);
    if(plen == 0) return NULL;

    if(is_b64)
    {
        static const int8_t T[256] = {
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63, 52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
            -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14, 15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
            -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40, 41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
            -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
        };
        size_t cap = (plen / 4) * 3 + 4;
        uint8_t *buf = (uint8_t *)malloc(cap);
        if(!buf) return NULL;
        int val = 0, valb = -8;
        size_t n = 0;
        for(size_t i = 0; i < plen; i++)
        {
            unsigned char c = (unsigned char)payload[i];
            if(c == '=') break;
            if(c == '%' && i + 2 < plen)
            {
                int h1 = img_hexval(payload[i + 1]), h2 = img_hexval(payload[i + 2]);
                if(h1 >= 0 && h2 >= 0) { c = (unsigned char)((h1 << 4) | h2); i += 2; }
            }
            if(c == '=') break;
            int d = T[c];
            if(d == -1) continue;
            val = (val << 6) + d;
            valb += 6;
            if(valb >= 0) { if(n < cap) buf[n++] = (uint8_t)((val >> valb) & 0xFF); valb -= 8; }
        }
        if(n == 0) { free(buf); return NULL; }
        *out_len = n;
        return buf;
    }

    uint8_t *buf = (uint8_t *)malloc(plen + 1);
    if(!buf) return NULL;
    size_t n = 0;
    for(size_t i = 0; i < plen; i++)
    {
        if(payload[i] == '%' && i + 2 < plen)
        {
            int h1 = img_hexval(payload[i + 1]), h2 = img_hexval(payload[i + 2]);
            if(h1 >= 0 && h2 >= 0)
            {
                buf[n++] = (uint8_t)((h1 << 4) | h2);
                i += 2;
                continue;
            }
        }
        buf[n++] = (uint8_t)payload[i];
    }
    buf[n] = 0;
    if(n == 0) { free(buf); return NULL; }
    *out_len = n;
    return buf;
}

neko_image *neko_image_cache_get(neko_image_cache *cache, const char *url, const char *referrer)
{
    if(!cache || !url || !*url) return NULL;
    for(size_t i = 0; i < cache->count; i++)
    {
        if(strcmp(cache->items[i]->url, url) == 0)
        {
            cache->items[i]->last_use = ++cache->use_seq;
            return cache->items[i];
        }
    }

    neko_image *img = NULL;
    if((url[0] == 'd' || url[0] == 'D') && (url[1] == 'a' || url[1] == 'A') &&
       (url[2] == 't' || url[2] == 'T') && (url[3] == 'a' || url[3] == 'A') && url[4] == ':')
    {
        size_t dlen = 0;
        uint8_t *decoded = img_decode_data_uri(url, &dlen);
        if(decoded && dlen > 0)
            img = neko_image_decode(decoded, dlen, url);
        free(decoded);
    }
    else if(cache->load)
    {
        neko_resource_response resp;
        memset(&resp, 0, sizeof(resp));
        if(cache->load(cache->user, NEKO_RES_IMAGE, url, referrer ? referrer : "", &resp) == 0 && resp.data && resp.len > 0)
        {
            img = neko_image_decode(resp.data, resp.len, url);
        }
        if(resp.release) resp.release(&resp);
    }
    if(!img)
    {
        img = (neko_image *)calloc(1, sizeof(*img));
        if(!img) return NULL;
        img->url = dupstr(url);
        img->kind = IMG_FAILED;
    }
    if(cache->count == cache->cap)
    {
        size_t ncap = cache->cap ? cache->cap * 2 : 32;
        neko_image **ni = (neko_image **)realloc(cache->items, ncap * sizeof(*ni));
        if(!ni) { neko_image_destroy_decoded(img); return NULL; }
        cache->items = ni; cache->cap = ncap;
    }
    cache->items[cache->count++] = img;
    if(img->kind == IMG_BITMAP && img->pixels && img->pxw > 0 && img->pxh > 0)
    {
        size_t img_bytes = (size_t)img->pxw * (size_t)img->pxh * 4u;
        cache->pixel_bytes += img_bytes;
        img->last_use = ++cache->use_seq;
        while(cache->pixel_bytes > NEKO_IMAGE_CACHE_MAX_BYTES)
        {
            size_t victim = (size_t)-1;
            uint64_t oldest = (uint64_t)-1;
            for(size_t i = 0; i < cache->count; i++)
            {
                neko_image *it = cache->items[i];
                if(it && it != img && it->pixels && it->last_use < oldest)
                {
                    oldest = it->last_use;
                    victim = i;
                }
            }
            if(victim == (size_t)-1) break;
            neko_image *v = cache->items[victim];
            size_t vb = (size_t)v->pxw * (size_t)v->pxh * 4u;
            free(v->pixels);
            v->pixels = NULL;
            cache->pixel_bytes = (cache->pixel_bytes > vb) ? (cache->pixel_bytes - vb) : 0;
        }
    }
    return img;
}

int neko_image_is_ok(const neko_image *img) { return img && img->kind != IMG_FAILED; }
float neko_image_width(const neko_image *img) { return img ? (float)img->width : 0; }
float neko_image_height(const neko_image *img) { return img ? (float)img->height : 0; }
const char *neko_image_url(const neko_image *img) { return img && img->url ? img->url : ""; }
int neko_image_is_svg(const neko_image *img) { return img && img->kind == IMG_SVG; }

/* ------------------------------------------------------------------ */
/* Blitting                                                            */
/* ------------------------------------------------------------------ */

static inline void blend_pixel_alpha(uint32_t *dst, uint32_t sr, uint32_t sg, uint32_t sb, uint32_t sa)
{
    if(sa == 0) return;
    if(sa >= 255) { *dst = 0xFF000000u | (sr << 16) | (sg << 8) | sb; return; }
    uint32_t d = *dst;
    uint32_t dr = (d >> 16) & 0xFF, dg = (d >> 8) & 0xFF, db = d & 0xFF;
    uint32_t ia = 255 - sa;
    dr = (sr * sa + dr * ia + 127) / 255;
    dg = (sg * sa + dg * ia + 127) / 255;
    db = (sb * sa + db * ia + 127) / 255;
    *dst = 0xFF000000u | (dr << 16) | (dg << 8) | db;
}

/* Draw a straight-alpha bitmap into dest rect with bilinear filtering. */
static void blit_bitmap(const uint32_t *src, int sw, int sh,
                        uint32_t *pixels, int stride, int width, int height,
                        float dx, float dy, float dw, float dh, float opacity,
                        int cx0, int cy0, int cx1, int cy1)
{
    if(!src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || opacity <= 0) return;
    if(opacity > 1) opacity = 1;
    int x0 = (int)floorf(dx), y0 = (int)floorf(dy);
    int x1 = (int)ceilf(dx + dw), y1 = (int)ceilf(dy + dh);
    if(x0 < cx0) x0 = cx0;
    if(y0 < cy0) y0 = cy0;
    if(x1 > cx1) x1 = cx1;
    if(y1 > cy1) y1 = cy1;
    if(x0 < 0) x0 = 0;
    if(y0 < 0) y0 = 0;
    if(x1 > width) x1 = width;
    if(y1 > height) y1 = height;
    if(x1 <= x0 || y1 <= y0) return;

    float sx = (float)sw / dw, sy = (float)sh / dh;
    for(int y = y0; y < y1; y++)
    {
        uint32_t *drow = pixels + (size_t)y * (size_t)stride;
        float v = ((float)y + 0.5f - dy) * sy - 0.5f;
        if(v < 0) v = 0;
        if(v > (float)(sh - 1)) v = (float)(sh - 1);
        int iy = (int)v, iy1 = iy + 1 < sh ? iy + 1 : iy;
        float fy = v - (float)iy;
        for(int x = x0; x < x1; x++)
        {
            float u = ((float)x + 0.5f - dx) * sx - 0.5f;
            if(u < 0) u = 0;
            if(u > (float)(sw - 1)) u = (float)(sw - 1);
            int ix = (int)u, ix1 = ix + 1 < sw ? ix + 1 : ix;
            float fx = u - (float)ix;
            uint32_t p00 = src[(size_t)iy * sw + ix], p10 = src[(size_t)iy * sw + ix1];
            uint32_t p01 = src[(size_t)iy1 * sw + ix], p11 = src[(size_t)iy1 * sw + ix1];
            /* bilinear interpolation in premultiplied space */
            float w00 = (1 - fx) * (1 - fy), w10 = fx * (1 - fy), w01 = (1 - fx) * fy, w11 = fx * fy;
            float a00 = (float)(p00 >> 24) / 255.0f, a10 = (float)(p10 >> 24) / 255.0f;
            float a01 = (float)(p01 >> 24) / 255.0f, a11 = (float)(p11 >> 24) / 255.0f;
            float a = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
            if(a <= 0) continue;
            float r = ((p00 >> 16) & 0xFF) * a00 * w00 + ((p10 >> 16) & 0xFF) * a10 * w10 +
                      ((p01 >> 16) & 0xFF) * a01 * w01 + ((p11 >> 16) & 0xFF) * a11 * w11;
            float g = ((p00 >> 8) & 0xFF) * a00 * w00 + ((p10 >> 8) & 0xFF) * a10 * w10 +
                      ((p01 >> 8) & 0xFF) * a01 * w01 + ((p11 >> 8) & 0xFF) * a11 * w11;
            float b = (p00 & 0xFF) * a00 * w00 + (p10 & 0xFF) * a10 * w10 +
                      (p01 & 0xFF) * a01 * w01 + (p11 & 0xFF) * a11 * w11;
            float oa = a * opacity;
            uint32_t ia = (uint32_t)((1.0f - oa) * 255.0f + 0.5f);
            uint32_t d = drow[x];
            uint32_t dr = (d >> 16) & 0xFF, dg = (d >> 8) & 0xFF, db = d & 0xFF;
            uint32_t nr = (uint32_t)(r * opacity + 0.5f) + (dr * ia + 127) / 255;
            uint32_t ng = (uint32_t)(g * opacity + 0.5f) + (dg * ia + 127) / 255;
            uint32_t nb = (uint32_t)(b * opacity + 0.5f) + (db * ia + 127) / 255;
            if(nr > 255) nr = 255;
            if(ng > 255) ng = 255;
            if(nb > 255) nb = 255;
            drow[x] = 0xFF000000u | (nr << 16) | (ng << 8) | nb;
        }
    }
}

void neko_image_draw(neko_image *img, uint32_t *pixels, int stride, int width, int height,
                     float dx, float dy, float dw, float dh, float opacity,
                     int cx0, int cy0, int cx1, int cy1)
{
    if(!img || !pixels || img->kind == IMG_FAILED || dw <= 0 || dh <= 0) return;
    if(img->kind == IMG_BITMAP)
    {
        blit_bitmap(img->pixels, img->pxw, img->pxh, pixels, stride, width, height,
                    dx, dy, dw, dh, opacity, cx0, cy0, cx1, cy1);
        return;
    }
    if(img->kind == IMG_SVG && img->svg)
    {
        int rw = (int)ceilf(dw), rh = (int)ceilf(dh);
        if(rw < 1) rw = 1;
        if(rh < 1) rh = 1;
        if(rw > 2048) rw = 2048;
        if(rh > 2048) rh = 2048;
        if(!img->raster || img->rw != rw || img->rh != rh)
        {
            uint32_t *raster = NULL;
            if(neko_svg_render(img->svg, rw, rh, 0xFF000000u, NULL, &raster) == 0 && raster)
            {
                free(img->raster);
                img->raster = raster; img->rw = rw; img->rh = rh;
            }
        }
        if(img->raster)
        {
            blit_bitmap(img->raster, img->rw, img->rh, pixels, stride, width, height,
                        dx, dy, (float)img->rw, (float)img->rh, opacity, cx0, cy0, cx1, cy1);
        }
    }
}

void neko_argb_blit(const uint32_t *src, int sw, int sh, uint32_t *pixels, int stride,
                    int width, int height, float dx, float dy, float dw, float dh,
                    float opacity, int cx0, int cy0, int cx1, int cy1)
{
    if(!src || sw <= 0 || sh <= 0) return;
    blit_bitmap(src, sw, sh, pixels, stride, width, height, dx, dy, dw, dh, opacity, cx0, cy0, cx1, cy1);
}
