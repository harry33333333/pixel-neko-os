/*
 * wm/compositor_cpu.c - Tier 1 Neko Basic CPU glass compositor
 * (Neko Crystal plan §4.4 / §7.1, pure integer, Ring 0 safe).
 *
 * Windows 8 style flat glass:
 *   - spans over desktop only  -> offline wallpaper blur cache (or pre-mixed
 *     solid desktop colour) tinted at base alpha
 *   - spans over lower windows -> actual backbuffer pixels (no blur) tinted
 *     at max(base_alpha, 70%)
 */

#include "compositor_cpu.h"
#include "wm_theme.h"
#include "wm_theme_assets.h"
#include "wallpaper.h"
#include "scheduler.h"

extern int screen_w;
extern int screen_h;

/* =========================================================================
 * §7.1 integer SWAR tint blend
 * ========================================================================= */

uint32_t blend_tint_xrgb8888(uint32_t dst, uint32_t src, uint32_t alpha) {
    if (alpha == 0u) return dst & 0x00FFFFFFu;
    if (alpha >= 255u) return src & 0x00FFFFFFu;
    uint32_t inv = 255u - alpha;
    uint32_t rb = ((src & 0x00FF00FFu) * alpha + (dst & 0x00FF00FFu) * inv + 0x00800080u);
    uint32_t g  = ((src & 0x0000FF00u) * alpha + (dst & 0x0000FF00u) * inv + 0x00008000u);
    rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    g  = ((g  + ((g  >> 8) & 0x0000FF00u)) >> 8) & 0x0000FF00u;
    return (rb | g) & 0x00FFFFFFu;
}

uint64_t blend_tint_xrgb8888_x2(uint64_t dst2, uint64_t src2, uint32_t alpha) {
    if (alpha == 0u) return dst2 & 0x00FFFFFF00FFFFFFULL;
    if (alpha >= 255u) return src2 & 0x00FFFFFF00FFFFFFULL;
    uint32_t inv = 255u - alpha;
    uint64_t sm = src2 & 0x00FF00FF00FF00FFULL;
    uint64_t dm = dst2 & 0x00FF00FF00FF00FFULL;
    uint64_t rb = sm * alpha + dm * inv + 0x0080008000800080ULL;
    uint64_t sg = src2 & 0x0000FF000000FF00ULL;
    uint64_t dg = dst2 & 0x0000FF000000FF00ULL;
    uint64_t g  = sg * alpha + dg * inv + 0x0000800000008000ULL;
    rb = ((rb + ((rb >> 8) & 0x00FF00FF00FF00FFULL)) >> 8) & 0x00FF00FF00FF00FFULL;
    g  = ((g  + ((g  >> 8) & 0x0000FF000000FF00ULL)) >> 8) & 0x0000FF000000FF00ULL;
    return (rb | g) & 0x00FFFFFF00FFFFFFULL;
}

/* =========================================================================
 * RGB565 helpers
 * ========================================================================= */

uint32_t cpu_rgb565_to_xrgb(uint16_t c) {
    uint32_t r5 = (c >> 11) & 0x1Fu;
    uint32_t g6 = (c >> 5) & 0x3Fu;
    uint32_t b5 = c & 0x1Fu;
    uint32_t r = (r5 << 3) | (r5 >> 2);
    uint32_t g = (g6 << 2) | (g6 >> 4);
    uint32_t b = (b5 << 3) | (b5 >> 2);
    return (r << 16) | (g << 8) | b;
}

uint16_t cpu_xrgb_to_rgb565(uint32_t rgb) {
    uint32_t r = ((rgb >> 16) & 0xFFu) >> 3;
    uint32_t g = ((rgb >> 8) & 0xFFu) >> 2;
    uint32_t b = (rgb & 0xFFu) >> 3;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

uint16_t cpu_blend_tint_rgb565(uint16_t dst, uint32_t src_rgb, uint32_t alpha) {
    if (alpha == 0u) return dst;
    uint32_t dst_rgb = cpu_rgb565_to_xrgb(dst);
    uint32_t out = blend_tint_xrgb8888(dst_rgb, src_rgb, alpha);
    return cpu_xrgb_to_rgb565(out);
}

int cpu_glass_alpha(uint8_t opacity, int active) {
    int a = ((int)opacity * 255) / 100;
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    if (!active) a = (a * 70) / 100;
    return a;
}

uint32_t cpu_glass_tint(uint32_t glass_color, int active) {
    uint32_t c = glass_color & 0x00FFFFFFu;
    if (active) return c;
    uint32_t r = (c >> 16) & 0xFFu;
    uint32_t g = (c >> 8) & 0xFFu;
    uint32_t b = c & 0xFFu;
    /* Desaturate 45% toward white for inactive windows. */
    r = r + ((255u - r) * 45u) / 100u;
    g = g + ((255u - g) * 45u) / 100u;
    b = b + ((255u - b) * 45u) / 100u;
    return (r << 16) | (g << 8) | b;
}

/* =========================================================================
 * Pixel access helpers (16 / 24 / 32 bpp)
 * ========================================================================= */

static inline uint32_t get_px(const unsigned char* buf, int pitch, int bpp, int x, int y) {
    if (bpp >= 32) {
        uint32_t v;
        const unsigned char* p = buf + (size_t)y * (size_t)pitch + (size_t)x * 4u;
        v = *(const uint32_t*)p;
        return v & 0x00FFFFFFu;
    }
    if (bpp == 24) {
        const unsigned char* p = buf + (size_t)y * (size_t)pitch + (size_t)x * 3u;
        return ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
    }
    {
        uint16_t c;
        const unsigned char* p = buf + (size_t)y * (size_t)pitch + (size_t)x * 2u;
        c = *(const uint16_t*)p;
        return cpu_rgb565_to_xrgb(c);
    }
}

static inline void put_px(unsigned char* buf, int pitch, int bpp, int x, int y, uint32_t rgb) {
    unsigned char* p = buf + (size_t)y * (size_t)pitch;
    if (bpp >= 32) {
        *(uint32_t*)(p + (size_t)x * 4u) = rgb & 0x00FFFFFFu;
    } else if (bpp == 24) {
        unsigned char* q = p + (size_t)x * 3u;
        q[0] = (unsigned char)(rgb & 0xFFu);
        q[1] = (unsigned char)((rgb >> 8) & 0xFFu);
        q[2] = (unsigned char)((rgb >> 16) & 0xFFu);
    } else {
        *(uint16_t*)(p + (size_t)x * 2u) = cpu_xrgb_to_rgb565(rgb);
    }
}

static void fill_row_solid(unsigned char* buf, int pitch, int bpp,
                           int x0, int x1, int y, uint32_t rgb) {
    if (x1 <= x0) return;
    unsigned char* row = buf + (size_t)y * (size_t)pitch;
    if (bpp >= 32) {
        uint32_t* d = (uint32_t*)row;
        uint64_t pair = ((uint64_t)rgb << 32) | rgb;
        int x = x0;
        if ((x & 1) && x < x1) d[x++] = rgb;
        for (; x + 1 < x1; x += 2) {
            *(uint64_t*)(d + x) = pair;
        }
        for (; x < x1; x++) d[x] = rgb;
    } else if (bpp == 24) {
        unsigned char b0 = (unsigned char)(rgb & 0xFFu);
        unsigned char b1 = (unsigned char)((rgb >> 8) & 0xFFu);
        unsigned char b2 = (unsigned char)((rgb >> 16) & 0xFFu);
        for (int x = x0; x < x1; x++) {
            unsigned char* q = row + (size_t)x * 3u;
            q[0] = b0; q[1] = b1; q[2] = b2;
        }
    } else {
        uint16_t c = cpu_xrgb_to_rgb565(rgb);
        uint16_t* d = (uint16_t*)row;
        for (int x = x0; x < x1; x++) d[x] = c;
    }
}

void cpu_fill_rect_rgb(unsigned char* buf, int pitch, int bpp,
                       int x, int y, int w, int h, uint32_t rgb) {
    if (!buf || w <= 0 || h <= 0) return;
    if (bpp != 16 && bpp != 24 && bpp < 32) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > screen_w ? screen_w : x + w;
    int y1 = y + h > screen_h ? screen_h : y + h;
    for (int py = y0; py < y1; py++) {
        if ((py & 31) == 0) scheduler_compositor_pointer_checkpoint();
        fill_row_solid(buf, pitch, bpp, x0, x1, py, rgb & 0x00FFFFFFu);
    }
}

void cpu_blend_argb_pixel(unsigned char* buf, int pitch, int bpp,
                          int x, int y, uint32_t argb) {
    if (!buf || x < 0 || y < 0 || x >= screen_w || y >= screen_h) return;
    if (bpp != 16 && bpp != 24 && bpp < 32) return;
    uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0u) return;
    uint32_t dst = get_px(buf, pitch, bpp, x, y);
    put_px(buf, pitch, bpp, x, y, blend_tint_xrgb8888(dst, argb & 0x00FFFFFFu, a));
}

void cpu_blend_weighted_pixel(unsigned char* buf, int pitch, int bpp,
                              int x, int y, uint32_t rgb, int weight) {
    if (!buf || x < 0 || y < 0 || x >= screen_w || y >= screen_h) return;
    if (bpp != 16 && bpp != 24 && bpp < 32) return;
    if (weight <= 0) return;
    if (weight > 255) weight = 255;
    uint32_t dst = get_px(buf, pitch, bpp, x, y);
    put_px(buf, pitch, bpp, x, y, blend_tint_xrgb8888(dst, rgb & 0x00FFFFFFu, (uint32_t)weight));
}

void cpu_blend_argb_rect(unsigned char* buf, int pitch, int bpp,
                         int x, int y, int w, int h, uint32_t argb) {
    if (!buf || w <= 0 || h <= 0) return;
    if (bpp != 16 && bpp != 24 && bpp < 32) return;
    uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0u) return;
    uint32_t rgb = argb & 0x00FFFFFFu;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > screen_w ? screen_w : x + w;
    int y1 = y + h > screen_h ? screen_h : y + h;
    for (int py = y0; py < y1; py++) {
        if ((py & 31) == 0) scheduler_compositor_pointer_checkpoint();
        unsigned char* row = buf + (size_t)py * (size_t)pitch;
        if (bpp >= 32) {
            uint32_t* d = (uint32_t*)row;
            int px = x0;
            uint64_t s2 = (uint64_t)rgb | ((uint64_t)rgb << 32);
            for (; px + 1 < x1; px += 2) {
                uint64_t d2 = (uint64_t)d[px] | ((uint64_t)d[px + 1] << 32);
                uint64_t r2 = blend_tint_xrgb8888_x2(d2, s2, a);
                d[px] = (uint32_t)r2;
                d[px + 1] = (uint32_t)(r2 >> 32);
            }
            for (; px < x1; px++) d[px] = blend_tint_xrgb8888(d[px], rgb, a);
        } else {
            for (int px = x0; px < x1; px++) {
                uint32_t dst = get_px(buf, pitch, bpp, px, py);
                put_px(buf, pitch, bpp, px, py, blend_tint_xrgb8888(dst, rgb, a));
            }
        }
    }
}

/* =========================================================================
 * Occluder / span cache
 * ========================================================================= */

typedef struct {
    int valid;
    uint32_t generation;
    int rx, ry, rw, rh;
    int count;
    int input_count;
    cpu_rect_t rects[CPU_GLASS_MAX_OCCLUDERS];
} glass_occ_cache_t;

static glass_occ_cache_t g_occ_cache;

void cpu_compositor_reset_cache(void) {
    g_occ_cache.valid = 0;
    g_occ_cache.count = 0;
}

static void occ_cache_prepare(int x, int y, int w, int h,
                              const cpu_rect_t* occluders, int occluder_count,
                              uint32_t generation) {
    if (occluder_count < 0) occluder_count = 0;
    if (occluder_count > CPU_GLASS_MAX_OCCLUDERS) {
        occluder_count = CPU_GLASS_MAX_OCCLUDERS;
    }
    if (g_occ_cache.valid &&
        g_occ_cache.generation == generation &&
        g_occ_cache.rx == x && g_occ_cache.ry == y &&
        g_occ_cache.rw == w && g_occ_cache.rh == h &&
        g_occ_cache.input_count == occluder_count) {
        return;
    }
    g_occ_cache.valid = 1;
    g_occ_cache.generation = generation;
    g_occ_cache.rx = x;
    g_occ_cache.ry = y;
    g_occ_cache.rw = w;
    g_occ_cache.rh = h;
    g_occ_cache.input_count = occluder_count;
    g_occ_cache.count = 0;
    for (int i = 0; i < occluder_count; i++) {
        if (!occluders) break;
        const cpu_rect_t* o = &occluders[i];
        if (o->w <= 0 || o->h <= 0) continue;
        int ox0 = o->x > x ? o->x : x;
        int oy0 = o->y > y ? o->y : y;
        int ox1 = (o->x + o->w) < (x + w) ? (o->x + o->w) : (x + w);
        int oy1 = (o->y + o->h) < (y + h) ? (o->y + o->h) : (y + h);
        if (ox1 <= ox0 || oy1 <= oy0) continue;
        if (g_occ_cache.count >= CPU_GLASS_MAX_OCCLUDERS) break;
        cpu_rect_t* d = &g_occ_cache.rects[g_occ_cache.count++];
        d->x = ox0;
        d->y = oy0;
        d->w = ox1 - ox0;
        d->h = oy1 - oy0;
    }
}

typedef struct {
    int count;
    int sx[CPU_GLASS_MAX_OCCLUDERS];
    int ex[CPU_GLASS_MAX_OCCLUDERS];
} span_intervals_t;

/* Build merged covered X intervals for scanline y. */
static void build_row_intervals(int y, int x, int x_end, span_intervals_t* out) {
    out->count = 0;
    int n = 0;
    int tx[CPU_GLASS_MAX_OCCLUDERS], te[CPU_GLASS_MAX_OCCLUDERS];
    for (int i = 0; i < g_occ_cache.count; i++) {
        const cpu_rect_t* r = &g_occ_cache.rects[i];
        if (y < r->y || y >= r->y + r->h) continue;
        int s = r->x < x ? x : r->x;
        int e = (r->x + r->w) > x_end ? x_end : (r->x + r->w);
        if (e <= s) continue;
        /* insertion sort by start */
        int pos = n;
        while (pos > 0 && tx[pos - 1] > s) {
            tx[pos] = tx[pos - 1];
            te[pos] = te[pos - 1];
            pos--;
        }
        tx[pos] = s;
        te[pos] = e;
        n++;
    }
    for (int i = 0; i < n; i++) {
        if (out->count > 0 && tx[i] <= out->ex[out->count - 1]) {
            if (te[i] > out->ex[out->count - 1]) out->ex[out->count - 1] = te[i];
        } else {
            out->sx[out->count] = tx[i];
            out->ex[out->count] = te[i];
            out->count++;
        }
    }
}

static int row_point_covered(int x, int y) {
    for (int i = 0; i < g_occ_cache.count; i++) {
        const cpu_rect_t* r = &g_occ_cache.rects[i];
        if (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h) return 1;
    }
    return 0;
}

/* =========================================================================
 * Background (desktop-only) vs covered (lower-window) row span fills
 * ========================================================================= */

typedef struct {
    int active_wallpaper;
    const uint32_t* blur;
    int blur_w;
    int blur_h;
    uint32_t desktop_mixed;
} glass_bg_ctx_t;

static void fill_bg_row(unsigned char* buf, int pitch, int bpp,
                        int x0, int x1, int y, uint32_t tint, uint32_t alpha,
                        const glass_bg_ctx_t* bg) {
    if (x1 <= x0) return;
    unsigned char* row = buf + (size_t)y * (size_t)pitch;
    if (!bg->active_wallpaper) {
        /* Pure solid desktop colour: pre-mixed single colour row fill. */
        fill_row_solid(buf, pitch, bpp, x0, x1, y, bg->desktop_mixed);
        return;
    }
    if (bg->blur) {
        const uint32_t* brow = 0;
        if (y >= 0 && y < bg->blur_h) {
            brow = bg->blur + (size_t)y * (size_t)bg->blur_w;
        }
        if (bpp >= 32) {
            uint32_t* d = (uint32_t*)row;
            int px = x0;
            uint64_t t2 = (uint64_t)tint | ((uint64_t)tint << 32);
            for (; px + 1 < x1; px += 2) {
                uint32_t s0 = (brow && px < bg->blur_w) ? brow[px] : get_px(buf, pitch, bpp, px, y);
                uint32_t s1 = (brow && (px + 1) < bg->blur_w) ? brow[px + 1] : get_px(buf, pitch, bpp, px + 1, y);
                uint64_t s2 = (uint64_t)s0 | ((uint64_t)s1 << 32);
                uint64_t r2 = blend_tint_xrgb8888_x2(s2, t2, alpha);
                d[px] = (uint32_t)r2;
                d[px + 1] = (uint32_t)(r2 >> 32);
            }
            for (; px < x1; px++) {
                uint32_t s = (brow && px < bg->blur_w) ? brow[px] : get_px(buf, pitch, bpp, px, y);
                d[px] = blend_tint_xrgb8888(s, tint, alpha);
            }
        } else {
            for (int px = x0; px < x1; px++) {
                uint32_t s = (brow && px < bg->blur_w) ? brow[px] : get_px(buf, pitch, bpp, px, y);
                uint32_t out = blend_tint_xrgb8888(s, tint, alpha);
                put_px(buf, pitch, bpp, px, y, out);
            }
        }
        return;
    }
    /* Wallpaper active but no blur cache: tint the actual backbuffer pixels. */
    for (int px = x0; px < x1; px++) {
        uint32_t dst = get_px(buf, pitch, bpp, px, y);
        put_px(buf, pitch, bpp, px, y, blend_tint_xrgb8888(dst, tint, alpha));
    }
}

static void fill_covered_row(unsigned char* buf, int pitch, int bpp,
                             int x0, int x1, int y, uint32_t tint, uint32_t alpha) {
    if (x1 <= x0) return;
    uint32_t a = alpha < 179u ? 179u : alpha;
    unsigned char* row = buf + (size_t)y * (size_t)pitch;
    if (bpp >= 32) {
        uint32_t* d = (uint32_t*)row;
        int px = x0;
        uint64_t t2 = (uint64_t)tint | ((uint64_t)tint << 32);
        for (; px + 1 < x1; px += 2) {
            uint64_t d2 = (uint64_t)d[px] | ((uint64_t)d[px + 1] << 32);
            uint64_t r2 = blend_tint_xrgb8888_x2(d2, t2, a);
            d[px] = (uint32_t)r2;
            d[px + 1] = (uint32_t)(r2 >> 32);
        }
        for (; px < x1; px++) d[px] = blend_tint_xrgb8888(d[px], tint, a);
    } else {
        for (int px = x0; px < x1; px++) {
            uint32_t dst = get_px(buf, pitch, bpp, px, y);
            put_px(buf, pitch, bpp, px, y, blend_tint_xrgb8888(dst, tint, a));
        }
    }
}

/* Per-pixel glass path used for rounded corner rows. */
static void glass_corner_row(unsigned char* buf, int pitch, int bpp,
                             int x0, int x1, int y,
                             int rx0, int ry0, int rx1, int ry1,
                             int round_flags, int radius, uint32_t tint, uint32_t alpha,
                             const glass_bg_ctx_t* bg) {
    int top_band = (y < ry0 + radius);
    int bot_band = (y >= ry1 - radius);
    for (int x = x0; x < x1; x++) {
        int cx = 0, cy = 0, have_corner = 0;
        if (top_band && (round_flags & CPU_GLASS_ROUND_TL) && x < rx0 + radius) {
            cx = x - rx0; cy = y - ry0; have_corner = 1;
        } else if (top_band && (round_flags & CPU_GLASS_ROUND_TR) && x >= rx1 - radius) {
            cx = rx1 - 1 - x; cy = y - ry0; have_corner = 1;
        } else if (bot_band && (round_flags & CPU_GLASS_ROUND_BL) && x < rx0 + radius) {
            cx = x - rx0; cy = ry1 - 1 - y; have_corner = 1;
        } else if (bot_band && (round_flags & CPU_GLASS_ROUND_BR) && x >= rx1 - radius) {
            cx = rx1 - 1 - x; cy = ry1 - 1 - y; have_corner = 1;
        }
        if (cx < 0 || cx >= radius || cy < 0 || cy >= radius) {
            have_corner = 0;
        }
        uint8_t ca = 255u, co = 0u, ch = 0u;
        if (have_corner) {
            wm_corner_mask_lookup(radius, cx, cy, &ca, &co, &ch);
        }
        int occ = row_point_covered(x, y);
        uint32_t dst = get_px(buf, pitch, bpp, x, y);
        uint32_t out;
        if (occ) {
            uint32_t a2 = alpha < 179u ? 179u : alpha;
            if (have_corner) {
                a2 = (a2 * (uint32_t)ca) / 255u;
            }
            out = blend_tint_xrgb8888(dst, tint, a2);
        } else {
            uint32_t src;
            if (!bg->active_wallpaper) {
                src = g_desktop_color & 0x00FFFFFFu;
            } else if (bg->blur && x < bg->blur_w && y < bg->blur_h) {
                src = bg->blur[(size_t)y * (size_t)bg->blur_w + (size_t)x];
            } else {
                src = dst;
            }
            uint32_t a2 = alpha;
            if (have_corner) a2 = (alpha * (uint32_t)ca) / 255u;
            /* Fully clipped corner pixels keep the original backdrop intact. */
            out = (a2 == 0u) ? dst : blend_tint_xrgb8888(src, tint, a2);
        }
        if (have_corner) {
            if (co) out = blend_tint_xrgb8888(out, 0x000000u, co);
            if (ch) out = blend_tint_xrgb8888(out, 0xFFFFFFu, ch);
        }
        put_px(buf, pitch, bpp, x, y, out);
    }
}

void cpu_glass_fill_rect(unsigned char* buf, int pitch, int bpp,
                         int x, int y, int w, int h,
                         uint32_t tint_color, int base_alpha,
                         const cpu_rect_t* occluders, int occluder_count,
                         uint32_t geom_generation,
                         int round_flags) {
    if (!buf || w <= 0 || h <= 0) return;
    if (bpp != 16 && bpp != 24 && bpp < 32) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > screen_w ? screen_w : x + w;
    int y1 = y + h > screen_h ? screen_h : y + h;
    if (x1 <= x0 || y1 <= y0) return;
    if (base_alpha < 0) base_alpha = 0;
    if (base_alpha > 255) base_alpha = 255;
    if (base_alpha == 0 && round_flags == 0) return;

    occ_cache_prepare(x0, y0, x1 - x0, y1 - y0, occluders, occluder_count, geom_generation);

    glass_bg_ctx_t bg;
    bg.active_wallpaper = wallpaper_is_active();
    bg.blur = 0;
    bg.blur_w = 0;
    bg.blur_h = 0;
    if (bg.active_wallpaper) {
        bg.blur = wallpaper_get_blur_cache(&bg.blur_w, &bg.blur_h);
        if (!bg.blur) {
            bg.blur_w = 0;
            bg.blur_h = 0;
        }
    }
    bg.desktop_mixed = blend_tint_xrgb8888(g_desktop_color & 0x00FFFFFFu,
                                           tint_color & 0x00FFFFFFu,
                                           (uint32_t)base_alpha);

    uint32_t alpha = (uint32_t)base_alpha;
    uint32_t tint = tint_color & 0x00FFFFFFu;
    int corner_radius = (g_theme.corner_radius >= WM_THEME_CORNER_RADIUS_CRYSTAL)
                            ? WM_THEME_CORNER_RADIUS_CRYSTAL
                            : WM_THEME_CORNER_RADIUS;
    if (corner_radius * 2 > w) corner_radius = w / 2;
    if (corner_radius * 2 > h) corner_radius = h / 2;
    if (corner_radius < WM_THEME_CORNER_RADIUS) corner_radius = WM_THEME_CORNER_RADIUS;
    int has_round = (round_flags & 15) != 0;

    span_intervals_t iv;
    for (int py = y0; py < y1; py++) {
        if (((py - y0) & 31) == 0) scheduler_compositor_pointer_checkpoint();
        int top_corner_row = has_round && (round_flags & (CPU_GLASS_ROUND_TL | CPU_GLASS_ROUND_TR)) &&
                             py < y0 + corner_radius;
        int bot_corner_row = has_round && (round_flags & (CPU_GLASS_ROUND_BL | CPU_GLASS_ROUND_BR)) &&
                             py >= y1 - corner_radius;
        if (top_corner_row || bot_corner_row) {
            glass_corner_row(buf, pitch, bpp, x0, x1, py,
                             x0, y0, x1, y1, round_flags, corner_radius, tint, alpha, &bg);
            continue;
        }
        build_row_intervals(py, x0, x1, &iv);
        int cursor = x0;
        for (int i = 0; i < iv.count; i++) {
            int s = iv.sx[i];
            int e = iv.ex[i];
            if (s > cursor) {
                fill_bg_row(buf, pitch, bpp, cursor, s, py, tint, alpha, &bg);
            }
            if (e > s) {
                int cs = s > cursor ? s : cursor;
                if (cs > cursor) {
                    fill_bg_row(buf, pitch, bpp, cursor, cs, py, tint, alpha, &bg);
                }
                fill_covered_row(buf, pitch, bpp, cs, e, py, tint, alpha);
                if (e > cursor) cursor = e;
            }
        }
        if (cursor < x1) {
            fill_bg_row(buf, pitch, bpp, cursor, x1, py, tint, alpha, &bg);
        }
    }
}
