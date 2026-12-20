#include <stdint.h>
#include <stddef.h>
#include "wallpaper.h"
#include "wm_theme.h"
#include "scheduler.h"
#include "ui_memory.h"

/* Fit / Center letterbox fill uses the solid desktop colour (§4.2) so the
 * uncovered area matches the no-wallpaper background instead of hard black. */
extern uint32_t g_desktop_color;
extern int screen_w;
extern int screen_h;
extern int screen_bpp;

static int g_wp_active = 0;
static wallpaper_mode_t g_wp_mode = WP_MODE_FILL;
static int g_wp_width = 0;
static int g_wp_height = 0;
static unsigned int* g_wp_pixels = 0;
static unsigned int g_wp_pages = 0;

/* Offline blur cache (screen-sized XRGB8888, allocated only for Neko glass). */
static uint32_t* g_wp_blur_cache = 0;
static unsigned int g_wp_blur_pages = 0;
static int g_wp_blur_w = 0;
static int g_wp_blur_h = 0;
static int g_wp_blur_valid = 0;
static uint32_t g_wp_blur_bg = 0;

void wallpaper_init(void) {
    wallpaper_invalidate_blur_cache();
    wallpaper_clear();
    g_wp_mode = WP_MODE_FILL;
}

int wallpaper_is_active(void) {
    return g_wp_active && g_wp_pixels != 0;
}

wallpaper_mode_t wallpaper_get_mode(void) {
    return g_wp_mode;
}

void wallpaper_set_mode(wallpaper_mode_t mode) {
    g_wp_mode = mode;
    wallpaper_invalidate_blur_cache();
    if (wallpaper_is_active()) {
        (void)wallpaper_ensure_blur_cache(screen_w, screen_h, screen_bpp);
    }
}

const char* wallpaper_get_mode_name(wallpaper_mode_t mode) {
    switch (mode) {
        case WP_MODE_FILL: return "Fill";
        case WP_MODE_FIT: return "Fit";
        case WP_MODE_STRETCH: return "Stretch";
        case WP_MODE_TILE: return "Tile";
        case WP_MODE_CENTER: return "Center";
        default: return "Unknown";
    }
}

void wallpaper_clear(void) {
    wallpaper_invalidate_blur_cache();
    if (g_wp_pixels && g_wp_pages > 0) {
        pmm_free_pages(g_wp_pixels, g_wp_pages);
        g_wp_pixels = 0;
        g_wp_pages = 0;
    }
    g_wp_active = 0;
    g_wp_width = 0;
    g_wp_height = 0;
}

int wallpaper_set_image(const image_t* img, wallpaper_mode_t mode) {
    if (!img || !img->pixels || img->width <= 0 || img->height <= 0) {
        return -1;
    }

    unsigned int total_pixels = (unsigned int)img->width * (unsigned int)img->height;
    unsigned int bytes = total_pixels * 4;
    unsigned int pages_needed = (bytes + 4095) / 4096;

    if (pages_needed > pmm_get_free_pages()) {
        return -2; // Not enough memory
    }

    unsigned int* new_buf = (unsigned int*)pmm_alloc_pages(pages_needed);
    if (!new_buf) return -2;

    // Free existing wallpaper
    wallpaper_clear();

    // Copy pixels
    for (unsigned int i = 0; i < total_pixels; i++) {
        new_buf[i] = img->pixels[i];
    }

    g_wp_pixels = new_buf;
    g_wp_pages = pages_needed;
    g_wp_width = img->width;
    g_wp_height = img->height;
    g_wp_mode = mode;
    g_wp_active = 1;

    wallpaper_invalidate_blur_cache();
    if (screen_w > 0 && screen_h > 0) {
        (void)wallpaper_ensure_blur_cache(screen_w, screen_h, screen_bpp);
    }

    return 0;
}

static inline void put_wp_pixel(unsigned char* backbuf, int x, int y, unsigned int argb, int bpp, int pitch) {
    if (bpp == 32) {
        *(unsigned int*)&backbuf[y * pitch + x * 4] = argb;
    } else if (bpp == 24) {
        unsigned char* p = &backbuf[y * pitch + x * 3];
        p[0] = (unsigned char)(argb & 0xFF);
        p[1] = (unsigned char)((argb >> 8) & 0xFF);
        p[2] = (unsigned char)((argb >> 16) & 0xFF);
    } else if (bpp == 16) {
        unsigned short c16 = (unsigned short)((((argb >> 16) & 0xF8) << 8) | (((argb >> 8) & 0xFC) << 3) | ((argb & 0xF8) >> 3));
        *(unsigned short*)&backbuf[y * pitch + x * 2] = c16;
    } else { // 8-bit palette mode
        unsigned char r = (argb >> 16) & 0xFF;
        unsigned char g = (argb >> 8) & 0xFF;
        unsigned char b = argb & 0xFF;
        unsigned char c = 0;
        if (r > 128) c |= 4;
        if (g > 128) c |= 2;
        if (b > 128) c |= 1;
        if (r > 200 || g > 200 || b > 200) c |= 8;
        backbuf[y * pitch + x] = c;
    }
}

void wallpaper_render(unsigned char* backbuf, int sw, int sh, int sbpp, int spitch) {
    if (!g_wp_active || !g_wp_pixels || g_wp_width <= 0 || g_wp_height <= 0) return;
    uint32_t letterbox_color = g_desktop_color & 0x00FFFFFFu;

    int iw = g_wp_width;
    int ih = g_wp_height;

    if (g_wp_mode == WP_MODE_STRETCH) {
        for (int y = 0; y < sh; y++) {
            if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
            int sy = (y * ih) / sh;
            const unsigned int* src_row = &g_wp_pixels[sy * iw];
            for (int x = 0; x < sw; x++) {
                int sx = (x * iw) / sw;
                put_wp_pixel(backbuf, x, y, src_row[sx], sbpp, spitch);
            }
        }
    } else if (g_wp_mode == WP_MODE_TILE) {
        for (int y = 0; y < sh; y++) {
            if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
            int sy = y % ih;
            const unsigned int* src_row = &g_wp_pixels[sy * iw];
            for (int x = 0; x < sw; x++) {
                int sx = x % iw;
                put_wp_pixel(backbuf, x, y, src_row[sx], sbpp, spitch);
            }
        }
    } else if (g_wp_mode == WP_MODE_FILL) {
        // Fill: maintain aspect ratio, cover whole screen, crop excess
        if ((unsigned int)iw * (unsigned int)sh > (unsigned int)sw * (unsigned int)ih) {
            // Image is wider than screen: scale to height, crop X
            int target_h = sh;
            int target_w = (int)(((unsigned int)iw * (unsigned int)sh) / (unsigned int)ih);
            int crop_x = (target_w - sw) / 2;
            for (int y = 0; y < sh; y++) {
                if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
                int sy = (y * ih) / target_h;
                const unsigned int* src_row = &g_wp_pixels[sy * iw];
                for (int x = 0; x < sw; x++) {
                    int sx = (int)(((unsigned int)(x + crop_x) * (unsigned int)iw) / (unsigned int)target_w);
                    if (sx < 0) sx = 0;
                    if (sx >= iw) sx = iw - 1;
                    put_wp_pixel(backbuf, x, y, src_row[sx], sbpp, spitch);
                }
            }
        } else {
            // Image is taller than screen: scale to width, crop Y
            int target_w = sw;
            int target_h = (int)(((unsigned int)ih * (unsigned int)sw) / (unsigned int)iw);
            int crop_y = (target_h - sh) / 2;
            for (int y = 0; y < sh; y++) {
                if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
                int sy = (int)(((unsigned int)(y + crop_y) * (unsigned int)ih) / (unsigned int)target_h);
                if (sy < 0) sy = 0;
                if (sy >= ih) sy = ih - 1;
                const unsigned int* src_row = &g_wp_pixels[sy * iw];
                for (int x = 0; x < sw; x++) {
                    int sx = (x * iw) / target_w;
                    put_wp_pixel(backbuf, x, y, src_row[sx], sbpp, spitch);
                }
            }
        }
    } else if (g_wp_mode == WP_MODE_FIT) {
        // Fit: maintain aspect ratio, entire image visible, letterbox with desktop colour
        int dw, dh, dx, dy;
        if ((unsigned int)iw * (unsigned int)sh > (unsigned int)sw * (unsigned int)ih) {
            // Wider: full width, black bars top/bottom
            dw = sw;
            dh = (int)(((unsigned int)ih * (unsigned int)sw) / (unsigned int)iw);
            dx = 0;
            dy = (sh - dh) / 2;
        } else {
            // Taller: full height, black bars left/right
            dh = sh;
            dw = (int)(((unsigned int)iw * (unsigned int)sh) / (unsigned int)ih);
            dy = 0;
            dx = (sw - dw) / 2;
        }

        for (int y = 0; y < sh; y++) {
            if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
            if (y < dy || y >= dy + dh) {
                for (int x = 0; x < sw; x++) put_wp_pixel(backbuf, x, y, letterbox_color, sbpp, spitch);
            } else {
                int sy = ((y - dy) * ih) / dh;
                const unsigned int* src_row = &g_wp_pixels[sy * iw];
                for (int x = 0; x < sw; x++) {
                    if (x < dx || x >= dx + dw) {
                        put_wp_pixel(backbuf, x, y, letterbox_color, sbpp, spitch);
                    } else {
                        int sx = ((x - dx) * iw) / dw;
                        put_wp_pixel(backbuf, x, y, src_row[sx], sbpp, spitch);
                    }
                }
            }
        }
    } else if (g_wp_mode == WP_MODE_CENTER) {
        // Center: unscaled 1:1 original dimensions centered on screen
        int dx = (sw - iw) / 2;
        int dy = (sh - ih) / 2;
        for (int y = 0; y < sh; y++) {
            if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
            int sy = y - dy;
            if (sy < 0 || sy >= ih) {
                for (int x = 0; x < sw; x++) {
                    put_wp_pixel(backbuf, x, y, letterbox_color, sbpp, spitch);
                }
            } else {
                const unsigned int* src_row = &g_wp_pixels[sy * iw];
                for (int x = 0; x < sw; x++) {
                    int sx = x - dx;
                    if (sx < 0 || sx >= iw) {
                        put_wp_pixel(backbuf, x, y, letterbox_color, sbpp, spitch);
                    } else {
                        put_wp_pixel(backbuf, x, y, src_row[sx], sbpp, spitch);
                    }
                }
            }
        }
    }
}

/* =========================================================================
 * Offline wallpaper blur cache (Neko Basic §4.4 / §3.1, pure integer)
 * ========================================================================= */

#define WP_BLUR_RADIUS 6
#define WP_BLUR_K      (2 * WP_BLUR_RADIUS + 1)

void wallpaper_invalidate_blur_cache(void) {
    if (g_wp_blur_cache && g_wp_blur_pages > 0) {
        pmm_free_pages(g_wp_blur_cache, g_wp_blur_pages);
    }
    g_wp_blur_cache = 0;
    g_wp_blur_pages = 0;
    g_wp_blur_w = 0;
    g_wp_blur_h = 0;
    g_wp_blur_valid = 0;
}

const uint32_t* wallpaper_get_blur_cache(int* out_w, int* out_h) {
    if (!g_wp_blur_valid || !g_wp_blur_cache) {
        if (out_w) *out_w = 0;
        if (out_h) *out_h = 0;
        return 0;
    }
    if (out_w) *out_w = g_wp_blur_w;
    if (out_h) *out_h = g_wp_blur_h;
    return g_wp_blur_cache;
}

/* Screen pixel -> RGB using the same geometry as wallpaper_render(). */
static uint32_t wp_map_pixel(int x, int y, int sw, int sh) {
    int iw = g_wp_width;
    int ih = g_wp_height;
    uint32_t letterbox = g_desktop_color & 0x00FFFFFFu;
    int sx = 0, sy = 0;

    if (g_wp_mode == WP_MODE_STRETCH) {
        sx = (int)(((unsigned int)x * (unsigned int)iw) / (unsigned int)sw);
        sy = (int)(((unsigned int)y * (unsigned int)ih) / (unsigned int)sh);
    } else if (g_wp_mode == WP_MODE_TILE) {
        sx = x % iw;
        sy = y % ih;
    } else if (g_wp_mode == WP_MODE_FILL) {
        if ((unsigned int)iw * (unsigned int)sh > (unsigned int)sw * (unsigned int)ih) {
            int target_h = sh;
            int target_w = (int)(((unsigned int)iw * (unsigned int)sh) / (unsigned int)ih);
            int crop_x = (target_w - sw) / 2;
            sy = (int)(((unsigned int)y * (unsigned int)ih) / (unsigned int)target_h);
            sx = (int)(((unsigned int)(x + crop_x) * (unsigned int)iw) / (unsigned int)target_w);
        } else {
            int target_w = sw;
            int target_h = (int)(((unsigned int)ih * (unsigned int)sw) / (unsigned int)iw);
            int crop_y = (target_h - sh) / 2;
            sy = (int)(((unsigned int)(y + crop_y) * (unsigned int)ih) / (unsigned int)target_h);
            sx = (int)(((unsigned int)x * (unsigned int)iw) / (unsigned int)target_w);
        }
    } else if (g_wp_mode == WP_MODE_FIT) {
        int dw, dh, dx, dy;
        if ((unsigned int)iw * (unsigned int)sh > (unsigned int)sw * (unsigned int)ih) {
            dw = sw;
            dh = (int)(((unsigned int)ih * (unsigned int)sw) / (unsigned int)iw);
            dx = 0;
            dy = (sh - dh) / 2;
        } else {
            dh = sh;
            dw = (int)(((unsigned int)iw * (unsigned int)sh) / (unsigned int)ih);
            dy = 0;
            dx = (sw - dw) / 2;
        }
        if (x < dx || x >= dx + dw || y < dy || y >= dy + dh) return letterbox;
        sy = ((y - dy) * ih) / dh;
        sx = ((x - dx) * iw) / dw;
    } else { /* WP_MODE_CENTER */
        int dx = (sw - iw) / 2;
        int dy = (sh - ih) / 2;
        sx = x - dx;
        sy = y - dy;
        if (sx < 0 || sx >= iw || sy < 0 || sy >= ih) return letterbox;
    }

    if (sx < 0) sx = 0;
    if (sx >= iw) sx = iw - 1;
    if (sy < 0) sy = 0;
    if (sy >= ih) sy = ih - 1;
    return g_wp_pixels[(unsigned int)sy * (unsigned int)iw + (unsigned int)sx] & 0x00FFFFFFu;
}

/* Separable integer box blur with O(1) sliding window accumulation and a
 * pre-computed fixed-point reciprocal: (sum * recip + 32768) >> 16.
 * Inner loops perform zero divisions. */
static void wp_box_blur_h(const uint32_t* src, uint32_t* dst, int w, int h,
                          int r, uint32_t recip) {
    for (int y = 0; y < h; y++) {
        if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
        const uint32_t* srow = src + (size_t)y * (size_t)w;
        uint32_t* drow = dst + (size_t)y * (size_t)w;
        int sr = 0, sg = 0, sb = 0;
        for (int i = -r; i <= r; i++) {
            int xi = i < 0 ? 0 : (i >= w ? w - 1 : i);
            uint32_t p = srow[xi];
            sr += (int)((p >> 16) & 0xFFu);
            sg += (int)((p >> 8) & 0xFFu);
            sb += (int)(p & 0xFFu);
        }
        for (int x = 0; x < w; x++) {
            uint32_t orr = ((uint32_t)sr * recip + 32768u) >> 16;
            uint32_t og  = ((uint32_t)sg * recip + 32768u) >> 16;
            uint32_t ob  = ((uint32_t)sb * recip + 32768u) >> 16;
            if (orr > 255u) orr = 255u;
            if (og > 255u) og = 255u;
            if (ob > 255u) ob = 255u;
            drow[x] = (orr << 16) | (og << 8) | ob;
            int xa = x - r;
            int xb = x + r + 1;
            if (xa < 0) xa = 0;
            if (xb >= w) xb = w - 1;
            if (x + 1 < w) {
                uint32_t pa = srow[xa];
                uint32_t pb = srow[xb];
                sr += (int)((pb >> 16) & 0xFFu) - (int)((pa >> 16) & 0xFFu);
                sg += (int)((pb >> 8) & 0xFFu) - (int)((pa >> 8) & 0xFFu);
                sb += (int)(pb & 0xFFu) - (int)(pa & 0xFFu);
            }
        }
    }
}

static void wp_box_blur_v(const uint32_t* src, uint32_t* dst, int w, int h,
                          int r, uint32_t recip) {
    for (int x = 0; x < w; x++) {
        if ((x & 31) == 0) scheduler_compositor_pointer_checkpoint();
        int sr = 0, sg = 0, sb = 0;
        for (int i = -r; i <= r; i++) {
            int yi = i < 0 ? 0 : (i >= h ? h - 1 : i);
            uint32_t p = src[(size_t)yi * (size_t)w + (size_t)x];
            sr += (int)((p >> 16) & 0xFFu);
            sg += (int)((p >> 8) & 0xFFu);
            sb += (int)(p & 0xFFu);
        }
        for (int y = 0; y < h; y++) {
            uint32_t orr = ((uint32_t)sr * recip + 32768u) >> 16;
            uint32_t og  = ((uint32_t)sg * recip + 32768u) >> 16;
            uint32_t ob  = ((uint32_t)sb * recip + 32768u) >> 16;
            if (orr > 255u) orr = 255u;
            if (og > 255u) og = 255u;
            if (ob > 255u) ob = 255u;
            dst[(size_t)y * (size_t)w + (size_t)x] = (orr << 16) | (og << 8) | ob;
            if (y + 1 < h) {
                int ya = y - r;
                int yb = y + r + 1;
                if (ya < 0) ya = 0;
                if (yb >= h) yb = h - 1;
                uint32_t pa = src[(size_t)ya * (size_t)w + (size_t)x];
                uint32_t pb = src[(size_t)yb * (size_t)w + (size_t)x];
                sr += (int)((pb >> 16) & 0xFFu) - (int)((pa >> 16) & 0xFFu);
                sg += (int)((pb >> 8) & 0xFFu) - (int)((pa >> 8) & 0xFFu);
                sb += (int)(pb & 0xFFu) - (int)(pa & 0xFFu);
            }
        }
    }
}

/* 8.8 weighted packed-XRGB lerp (integer, no divisions). */
static inline uint32_t wp_lerp_xrgb(uint32_t a, uint32_t b, uint32_t f) {
    uint32_t inv = 256u - f;
    uint32_t rb = ((a & 0x00FF00FFu) * inv + (b & 0x00FF00FFu) * f + 0x00000080u) >> 8;
    uint32_t g  = ((a & 0x0000FF00u) * inv + (b & 0x0000FF00u) * f + 0x00008000u) >> 8;
    return ((rb & 0x00FF00FFu) | (g & 0x0000FF00u)) & 0x00FFFFFFu;
}

int wallpaper_ensure_blur_cache(int sw, int sh, int sbpp) {
    if (!g_theme.glass || sbpp < 16 || sw <= 0 || sh <= 0 ||
        !wallpaper_is_active() || !g_wp_pixels ||
        g_wp_width <= 0 || g_wp_height <= 0) {
        wallpaper_invalidate_blur_cache();
        return 0;
    }
    if (g_wp_blur_valid && g_wp_blur_cache &&
        g_wp_blur_w == sw && g_wp_blur_h == sh &&
        g_wp_blur_bg == (g_desktop_color & 0x00FFFFFFu)) {
        return 1;
    }
    wallpaper_invalidate_blur_cache();

    int bw = (sw + 3) >> 2;
    int bh = (sh + 3) >> 2;
    if (bw < 2 || bh < 2) return 0;

    unsigned int cache_bytes = (unsigned int)sw * (unsigned int)sh * 4u;
    unsigned int cache_pages = (cache_bytes + 4095u) / 4096u;
    unsigned int tmp_bytes = (unsigned int)bw * (unsigned int)bh * 4u;
    unsigned int tmp_pages = (tmp_bytes + 4095u) / 4096u;
    /* Two temporary low-resolution buffers: downsample/blur ping-pong. */
    if (pmm_get_free_pages() < cache_pages + 2u * tmp_pages + 32u) {
        return 0;
    }
    uint32_t* cache = (uint32_t*)pmm_alloc_pages(cache_pages);
    if (!cache) return 0;
    uint32_t* buf_a = (uint32_t*)pmm_alloc_pages(tmp_pages);
    uint32_t* buf_b = (uint32_t*)pmm_alloc_pages(tmp_pages);
    if (!buf_a || !buf_b) {
        if (buf_a) pmm_free_pages(buf_a, tmp_pages);
        if (buf_b) pmm_free_pages(buf_b, tmp_pages);
        pmm_free_pages(cache, cache_pages);
        return 0;
    }

    /* 1. 1/4 downsample: 4x4 integer mean (>>4). */
    for (int by = 0; by < bh; by++) {
        if ((by & 7) == 0) scheduler_compositor_pointer_checkpoint();
        int y0 = by << 2;
        for (int bx = 0; bx < bw; bx++) {
            int x0 = bx << 2;
            uint32_t sr = 0, sg = 0, sb = 0;
            for (int dy = 0; dy < 4; dy++) {
                int sy = y0 + dy;
                if (sy >= sh) sy = sh - 1;
                for (int dx = 0; dx < 4; dx++) {
                    int sx = x0 + dx;
                    if (sx >= sw) sx = sw - 1;
                    uint32_t p = wp_map_pixel(sx, sy, sw, sh);
                    sr += (p >> 16) & 0xFFu;
                    sg += (p >> 8) & 0xFFu;
                    sb += p & 0xFFu;
                }
            }
            buf_a[(size_t)by * (size_t)bw + (size_t)bx] =
                ((sr >> 4) << 16) | ((sg >> 4) << 8) | (sb >> 4);
        }
    }

    /* 2. Three separable box-blur passes (r = 6, k = 13). */
    uint32_t recip = (65536u + (uint32_t)(WP_BLUR_K / 2)) / (uint32_t)WP_BLUR_K;
    for (int pass = 0; pass < 3; pass++) {
        wp_box_blur_h(buf_a, buf_b, bw, bh, WP_BLUR_RADIUS, recip);
        wp_box_blur_v(buf_b, buf_a, bw, bh, WP_BLUR_RADIUS, recip);
    }

    /* 3. 8.8 fixed-point bilinear upsample + 1-LSB 2x2 ordered dither. */
    uint32_t step_x_q16 = ((uint32_t)bw << 16) / (uint32_t)sw;
    uint32_t step_y_q16 = ((uint32_t)bh << 16) / (uint32_t)sh;
    uint32_t start_x_q16 = (step_x_q16 / 2u) - 32768u;
    for (int y = 0; y < sh; y++) {
        if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
        int32_t fy = (int32_t)((int64_t)((uint64_t)(unsigned int)y * step_y_q16) +
                               (int64_t)(step_y_q16 / 2u) - 32768);
        int iy = 0;
        uint32_t fyv = 0;
        if (fy <= 0) {
            iy = 0;
            fyv = 0;
        } else {
            iy = (int)((unsigned int)fy >> 16);
            if (iy >= bh - 1) {
                iy = bh - 1;
                fyv = 0;
            } else {
                fyv = ((uint32_t)fy >> 8) & 0xFFu;
            }
        }
        int iy1 = (iy + 1 < bh) ? iy + 1 : bh - 1;
        const uint32_t* row0 = buf_a + (size_t)iy * (size_t)bw;
        const uint32_t* row1 = buf_a + (size_t)iy1 * (size_t)bw;
        uint32_t* dst = cache + (size_t)y * (size_t)sw;
        int32_t fx = (int32_t)start_x_q16;
        int ybit = y & 1;
        for (int x = 0; x < sw; x++) {
            int ix;
            uint32_t fxv;
            if (fx <= 0) {
                ix = 0;
                fxv = 0;
            } else {
                ix = (int)((uint32_t)fx >> 16);
                if (ix >= bw - 1) {
                    ix = bw - 1;
                    fxv = 0;
                } else {
                    fxv = ((uint32_t)fx >> 8) & 0xFFu;
                }
            }
            int ix1 = (ix + 1 < bw) ? ix + 1 : bw - 1;
            uint32_t p00 = row0[ix], p01 = row0[ix1];
            uint32_t p10 = row1[ix], p11 = row1[ix1];
            uint32_t top = wp_lerp_xrgb(p00, p01, fxv);
            uint32_t bot = wp_lerp_xrgb(p10, p11, fxv);
            uint32_t rgb = wp_lerp_xrgb(top, bot, fyv);
            /* 1-LSB 2x2 ordered dither (Bayer) to kill light gradient banding. */
            static const uint8_t bayer2[2][2] = { { 0u, 2u }, { 3u, 1u } };
            uint32_t d = (bayer2[ybit][x & 1] >= 2u) ? 1u : 0u;
            uint32_t r = ((rgb >> 16) & 0xFFu) + d;
            uint32_t g = ((rgb >> 8) & 0xFFu) + d;
            uint32_t b = (rgb & 0xFFu) + d;
            if (r > 255u) r = 255u;
            if (g > 255u) g = 255u;
            if (b > 255u) b = 255u;
            dst[x] = (r << 16) | (g << 8) | b;
            fx += (int32_t)step_x_q16;
        }
    }

    pmm_free_pages(buf_a, tmp_pages);
    pmm_free_pages(buf_b, tmp_pages);
    g_wp_blur_cache = cache;
    g_wp_blur_pages = cache_pages;
    g_wp_blur_w = sw;
    g_wp_blur_h = sh;
    g_wp_blur_bg = g_desktop_color & 0x00FFFFFFu;
    g_wp_blur_valid = 1;
    return 1;
}
