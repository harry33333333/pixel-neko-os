#ifndef COMPOSITOR_CPU_H
#define COMPOSITOR_CPU_H

#include <stdint.h>

/*
 * Tier 1 Neko Basic CPU glass compositor (Neko Crystal plan §4.4 / §7.1).
 * Pure integer, 64-bit SWAR friendly, Ring 0 safe (no float/double).
 */

typedef struct {
    int x, y, w, h;
} cpu_rect_t;

#define CPU_GLASS_MAX_OCCLUDERS 32
#define CPU_GLASS_ROUND_TL 1
#define CPU_GLASS_ROUND_TR 2
#define CPU_GLASS_ROUND_BL 4
#define CPU_GLASS_ROUND_BR 8

/* §7.1 exact integer tint blend: dst <- (src * alpha + dst * (255-alpha)) / 255. */
uint32_t blend_tint_xrgb8888(uint32_t dst, uint32_t src, uint32_t alpha);

/* 64-bit SWAR: two XRGB8888 pixels per iteration (low pixel in bits 0..31). */
uint64_t blend_tint_xrgb8888_x2(uint64_t dst2, uint64_t src2, uint32_t alpha);

/* RGB565 conversion & blending helpers for 16bpp Basic compositing. */
uint32_t cpu_rgb565_to_xrgb(uint16_t c);
uint16_t cpu_xrgb_to_rgb565(uint32_t rgb);
uint16_t cpu_blend_tint_rgb565(uint16_t dst, uint32_t src_rgb, uint32_t alpha);

/* Effective glass tint/alpha for a window:
 *   active   : tint = glass_color, alpha = opacity * 255 / 100
 *   inactive : alpha * 0.7 and colour desaturated 45% toward white. */
int cpu_glass_alpha(uint8_t opacity, int active);
uint32_t cpu_glass_tint(uint32_t glass_color, int active);

/* Win8-style CPU glass fill for a screen-space rectangle:
 *   - spans not covered by a lower window sample the offline wallpaper blur
 *     cache (or pre-mixed desktop colour / actual wallpaper pixels)
 *   - spans covered by a lower window read the already-composited backbuffer
 *     pixels (no blur) with alpha raised to at least 179 (70%).
 * occluders: opaque rectangles of all visible lower Z-order windows.
 * geom_generation: bumps when window geometry/Z-order changes; the merged
 *   occluder clip list is cached per generation. */
void cpu_glass_fill_rect(unsigned char* buf, int pitch, int bpp,
                         int x, int y, int w, int h,
                         uint32_t tint_color, int base_alpha,
                         const cpu_rect_t* occluders, int occluder_count,
                         uint32_t geom_generation,
                         int round_flags);

/* Opaque RGB fill. */
void cpu_fill_rect_rgb(unsigned char* buf, int pitch, int bpp,
                       int x, int y, int w, int h, uint32_t rgb);

/* Translucent ARGB (0xAARRGGBB) solid blend over the buffer. */
void cpu_blend_argb_rect(unsigned char* buf, int pitch, int bpp,
                         int x, int y, int w, int h, uint32_t argb);
void cpu_blend_argb_pixel(unsigned char* buf, int pitch, int bpp,
                          int x, int y, uint32_t argb);

/* Blend a solid RGB colour weighted by a 0..255 mask value (outline /
 * highlight / rounded corner AA). */
void cpu_blend_weighted_pixel(unsigned char* buf, int pitch, int bpp,
                              int x, int y, uint32_t rgb, int weight);

/* Drop the cached occluder/span geometry (Z-order or geometry change). */
void cpu_compositor_reset_cache(void);

#endif /* COMPOSITOR_CPU_H */
