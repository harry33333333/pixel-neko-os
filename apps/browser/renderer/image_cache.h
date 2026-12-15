/* Image cache/decoder: PNG/JPEG/GIF via stb_image, WebP via libwebp (decode
 * only), SVG via plutosvg. Decoded images are cached by URL for the life of
 * the cache (cleared on page navigation). */
#ifndef NEKO_IMAGE_CACHE_H
#define NEKO_IMAGE_CACHE_H

#include <stddef.h>
#include <stdint.h>
#include "renderer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct neko_image neko_image;
typedef struct neko_image_cache neko_image_cache;

neko_image_cache *neko_image_cache_create(neko_resource_fn load, void *user);
void neko_image_cache_destroy(neko_image_cache *cache);
void neko_image_cache_clear(neko_image_cache *cache);

/* Load (or return the cached) image for an absolute URL. Never returns NULL
 * unless allocation fails; check neko_image_is_ok(). Failed loads are cached
 * so they are not retried until the next navigation. */
neko_image *neko_image_cache_get(neko_image_cache *cache, const char *url, const char *referrer);
int neko_image_is_ok(const neko_image *img);
float neko_image_width(const neko_image *img);
float neko_image_height(const neko_image *img);
const char *neko_image_url(const neko_image *img);
/* True when the image is an SVG (kept scalable). */
int neko_image_is_svg(const neko_image *img);

/* Decode raw image bytes into an image (detects PNG/JPEG/GIF/WebP/SVG).
 * Used by @font-face style loaders and tests. Returns NULL on failure. */
neko_image *neko_image_decode(const uint8_t *data, size_t len, const char *url);

/* Draw image scaled into the device-pixel rectangle (dx,dy,dw,dh) on an
 * opaque ARGB32 buffer. Clipping rectangle is [cx0,cx1) x [cy0,cy1) in device
 * pixels. `opacity` is 0..1. */
void neko_image_draw(neko_image *img, uint32_t *pixels, int stride, int width, int height,
                     float dx, float dy, float dw, float dh, float opacity,
                     int cx0, int cy0, int cx1, int cy1);

void neko_image_destroy_decoded(neko_image *img);

/* Blit a straight-alpha 0xAARRGGBB bitmap (e.g. a rasterized SVG) scaled into
 * a device-pixel destination rectangle on an opaque ARGB32 buffer. */
void neko_argb_blit(const uint32_t *src, int sw, int sh, uint32_t *pixels, int stride,
                    int width, int height, float dx, float dy, float dw, float dh,
                    float opacity, int cx0, int cy0, int cx1, int cy1);

#ifdef __cplusplus
}
#endif

#endif
