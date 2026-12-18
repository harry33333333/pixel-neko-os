/*
 * Pixel Neko OS — Ring 3 Userland TrueType ClearType Renderer (Phase 1)
 *
 * Uses shared read-only system TTF physical pages mapped via
 * NEKO_SYSCALL_FONT_GET_SHM and the pure-integer FreeType 2 (FTL) engine.
 */

#include <pxe/gfx.h>
#include <pxe/str.h>
#include "../../include/neko_abi.h"
#include "../../include/font_ttf_engine.h"

extern const void* __pxe_get_ttf_shm(size_t* out_size);
extern void* malloc(size_t size);
extern void  free(void* ptr);

static ttf_engine_ctx_t s_r3_ttf_ctx;
static int              s_r3_ttf_attempted = 0;
static volatile uint32_t s_r3_ttf_lock = 0;

static inline void pxe_ttf_lock(void) {
    while (__atomic_exchange_n(&s_r3_ttf_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        __asm__ volatile("pause" ::: "memory");
    }
}

static inline void pxe_ttf_unlock(void) {
    __atomic_store_n(&s_r3_ttf_lock, 0u, __ATOMIC_RELEASE);
}

static int pxe_ttf_ensure_init_locked(void) {
    if (s_r3_ttf_ctx.ready) return 1;
    if (s_r3_ttf_attempted) return 0;
    s_r3_ttf_attempted = 1;

    size_t sz = 0;
    const void* shm = __pxe_get_ttf_shm(&sz);
    if (!shm || sz < sizeof(neko_ttf_shm_header_t)) {
        return 0;
    }
    return ttf_engine_init(&s_r3_ttf_ctx, (const neko_ttf_shm_header_t*)shm, malloc, free);
}

int pxe_ttf_available(void) {
    if (__atomic_load_n(&s_r3_ttf_ctx.ready, __ATOMIC_ACQUIRE)) return 1;
    pxe_ttf_lock();
    int ok = pxe_ttf_ensure_init_locked();
    pxe_ttf_unlock();
    return ok;
}

static int pxe_text_width_ttf_locked(const char* text, int size_px, uint32_t flags) {
    if (size_px <= 0) size_px = 14;
    int use_lcd = !(flags & PXE_FONT_FLAG_GRAYSCALE);

    int max_w = 0;
    int cur_w = 0;
    uint32_t prev_gid = 0;
    uint8_t prev_fid = 0xFFu;
    const char* p = text;

    while (*p) {
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        if (cp == '\n') {
            if (cur_w > max_w) max_w = cur_w;
            cur_w = 0;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        const ttf_glyph_entry_t* g = ttf_engine_get_glyph(&s_r3_ttf_ctx, cp, size_px, flags, use_lcd);
        if (!g) {
            cur_w += (cp < 0x80u) ? 8 : 16;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        if (prev_fid == g->face_id && prev_gid != 0u) {
            cur_w += ttf_engine_get_kerning(&s_r3_ttf_ctx, g->face_id, size_px, prev_gid, g->glyph_idx);
        }
        cur_w += g->advance_x;
        prev_gid = g->glyph_idx;
        prev_fid = g->face_id;
    }
    return (cur_w > max_w) ? cur_w : max_w;
}

int pxe_text_width_ttf(const char* text, int size_px, uint32_t flags) {
    if (!text) return 0;
    pxe_ttf_lock();
    if (!pxe_ttf_ensure_init_locked()) {
        pxe_ttf_unlock();
        return (size_px > 0 && size_px <= 12) ? pxe_text_width_small(text) : pxe_text_width(text);
    }
    int w = pxe_text_width_ttf_locked(text, size_px, flags);
    pxe_ttf_unlock();
    return w;
}

static void pxe_draw_glow_halo(const pxe_win_surface_t* surf, int x, int y, int w, int h) {
    if (!surf || !surf->pixels || surf->format != PXE_CANVAS_RGB32 || w <= 0 || h <= 0) return;
    int pad = 6;
    int x0 = x - pad;
    int y0 = y - pad;
    int x1 = x + w + pad;
    int y1 = y + h + pad;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > surf->width) x1 = surf->width;
    if (y1 > surf->height) y1 = surf->height;

    for (int py = y0; py < y1; py++) {
        int dy = 0;
        if (py < y) dy = y - py;
        else if (py >= y + h) dy = py - (y + h - 1);
        uint32_t* drow = (uint32_t*)((uint8_t*)surf->pixels + (size_t)py * (size_t)surf->pitch);
        for (int px = x0; px < x1; px++) {
            int dx = 0;
            if (px < x) dx = x - px;
            else if (px >= x + w) dx = px - (x + w - 1);
            int dist = dx + dy;
            if (dist >= pad * 2) continue;
            uint32_t alpha = (uint32_t)((pad * 2 - dist) * 160 / (pad * 2));
            if (alpha > 180u) alpha = 180u;
            drow[px] = ttf_blend_gray_rgb32(drow[px], 0x00FFFFFFu, (uint8_t)alpha);
        }
    }
}

void pxe_draw_text_ttf(const pxe_win_surface_t* surf, int x, int y,
                       const char* text, uint32_t rgb32_fg,
                       int size_px, uint32_t flags) {
    if (!surf || !surf->pixels || !text) return;
    if (size_px <= 0) size_px = 14;

    /* PAL8 surfaces or unavailable TTF pool fall back cleanly to bitmap rendering */
    pxe_ttf_lock();
    if (surf->format != PXE_CANVAS_RGB32 || !pxe_ttf_ensure_init_locked()) {
        pxe_ttf_unlock();
        if (size_px <= 12) pxe_draw_text_small(surf, x, y, text, rgb32_fg);
        else               pxe_draw_text(surf, x, y, text, rgb32_fg);
        return;
    }

    uint32_t fg = rgb32_fg & 0x00FFFFFFu;
    int use_lcd = !(flags & PXE_FONT_FLAG_GRAYSCALE);
    int use_bgr = ((flags & PXE_FONT_FLAG_BGR) != 0u);

    if (flags & PXE_FONT_FLAG_GLOW) {
        int tw = pxe_text_width_ttf_locked(text, size_px, flags);
        pxe_draw_glow_halo(surf, x, y, tw, size_px + 2);
    }

    int ascender = ttf_engine_get_ascender(&s_r3_ttf_ctx, size_px, flags);
    int line_h = size_px + (size_px / 4);
    if (line_h < size_px + 2) line_h = size_px + 2;

    int pen_x = x;
    int baseline_y = y + ascender;
    uint32_t prev_gid = 0;
    uint8_t prev_fid = 0xFFu;
    const char* p = text;

    while (*p) {
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        if (cp == '\n') {
            pen_x = x;
            baseline_y += line_h;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        const ttf_glyph_entry_t* g = ttf_engine_get_glyph(&s_r3_ttf_ctx, cp, size_px, flags, use_lcd);
        if (!g) {
            pxe_draw_codepoint(surf, pen_x, baseline_y - ascender, cp, fg);
            pen_x += (cp < 0x80u) ? 8 : 16;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        if (prev_fid == g->face_id && prev_gid != 0u) {
            pen_x += ttf_engine_get_kerning(&s_r3_ttf_ctx, g->face_id, size_px, prev_gid, g->glyph_idx);
        }

        int gx = pen_x + g->bearing_x;
        int gy = baseline_y - g->bearing_y;
        const uint8_t* bm = s_r3_ttf_ctx.pool + g->pool_off;

        for (int row = 0; row < g->height_px; row++) {
            int py = gy + row;
            if (py < 0 || py >= surf->height) continue;
            const uint8_t* srow = bm + row * g->pitch;
            uint32_t* drow = (uint32_t*)((uint8_t*)surf->pixels + (size_t)py * (size_t)surf->pitch);
            if (g->is_lcd) {
                for (int col = 0; col < g->width_px; col++) {
                    int px = gx + col;
                    if (px < 0 || px >= surf->width) continue;
                    uint8_t aR = srow[col * 3 + 0];
                    uint8_t aG = srow[col * 3 + 1];
                    uint8_t aB = srow[col * 3 + 2];
                    if ((aR | aG | aB) == 0u) continue;
                    drow[px] = ttf_blend_lcd_rgb32(drow[px], fg, aR, aG, aB, use_bgr);
                }
            } else {
                for (int col = 0; col < g->width_px; col++) {
                    int px = gx + col;
                    if (px < 0 || px >= surf->width) continue;
                    uint8_t a = srow[col];
                    if (a == 0u) continue;
                    drow[px] = ttf_blend_gray_rgb32(drow[px], fg, a);
                }
            }
        }

        pen_x += g->advance_x;
        prev_gid = g->glyph_idx;
        prev_fid = g->face_id;
    }
    pxe_ttf_unlock();
}

