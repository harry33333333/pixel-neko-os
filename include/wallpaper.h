#ifndef WALLPAPER_H
#define WALLPAPER_H

#include <stdint.h>
#include "image_dec.h"

typedef enum {
    WP_MODE_FILL = 0,    // 填充
    WP_MODE_FIT = 1,     // 适应
    WP_MODE_STRETCH = 2, // 拉伸
    WP_MODE_TILE = 3,    // 平铺
    WP_MODE_CENTER = 4   // 置中（不缩放）
} wallpaper_mode_t;

void wallpaper_init(void);
int  wallpaper_set_image(const image_t* img, wallpaper_mode_t mode);
void wallpaper_set_mode(wallpaper_mode_t mode);
wallpaper_mode_t wallpaper_get_mode(void);
int  wallpaper_is_active(void);
void wallpaper_clear(void);
const char* wallpaper_get_mode_name(wallpaper_mode_t mode);

// Render wallpaper into desktop backbuffer
void wallpaper_render(unsigned char* backbuf, int sw, int sh, int sbpp, int spitch);

/* ---- Offline wallpaper blur cache (Neko Basic §4.4) --------------------
 * Screen-sized XRGB8888 copy of the wallpaper processed with a 1/4
 * downsample + 3x integer box blur (r=6) + 8.8 fixed-point bilinear
 * upsample + 1-LSB ordered dither.  Only allocated when an image wallpaper
 * is active, g_theme.glass is true and bpp >= 16. Pure integer. */
int  wallpaper_ensure_blur_cache(int sw, int sh, int sbpp);
void wallpaper_invalidate_blur_cache(void);
const uint32_t* wallpaper_get_blur_cache(int* out_w, int* out_h);

#endif // WALLPAPER_H
