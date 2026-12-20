/*
 * wm/theme_neko.c - Neko Basic / Crystal theme drawing (pure integer)
 *
 * Shadows, 2px glass frame, 5px rounded top corners, 1px outer stroke +
 * 1px inner highlight, 13px ClearType title text (Bold + GLOW) and 14px
 * integer glass bead buttons.  All pixel blending is integer SWAR.
 */

#include "wm_theme_neko.h"
#include "wm_theme.h"
#include "wm_theme_assets.h"
#include "compositor_cpu.h"
#include "font.h"
#include "utf8.h"
#include "scheduler.h"

extern int screen_w;
extern int screen_h;
extern int screen_bpp;
extern int screen_pitch;

#define NEKO_STROKE_ARG   0x73000000u /* rgba(0,0,0,0.45) */
#define NEKO_HILITE_ARG   0x80FFFFFFu /* rgba(255,255,255,0.50) */
#define NEKO_POPUP_STROKE 0x59000000u /* rgba(0,0,0,0.35) */
#define NEKO_HOVER_ARG    0x5978A0E6u /* rgba(120,160,230,0.35) */

static inline int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t neko_text_flags(int bold, int glow) {
    uint32_t f = 0u;
    if (bold) f |= FONT_FLAG_BOLD;
    if (glow) f |= FONT_FLAG_GLOW;
    if (screen_bpp >= 24) f |= FONT_FLAG_CLEARTYPE;
    else f |= FONT_FLAG_GRAYSCALE;
    return f;
}

/* Clip a UTF-8 title to max_w pixels at the given TTF size/flags. */
static void neko_clip_title(const char* src, int max_w, int size, uint32_t flags,
                            char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src || max_w <= 0) return;
    size_t used = 0;
    const char* p = src;
    while (*p) {
        const char* prev = p;
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        size_t adv = (size_t)(p - prev);
        if (used + adv + 1 >= cap) break;
        char tmp[160];
        if (used + adv >= sizeof(tmp)) break;
        for (size_t i = 0; i < used; i++) tmp[i] = out[i];
        for (size_t i = 0; i < adv; i++) tmp[used + i] = prev[i];
        tmp[used + adv] = '\0';
        if (font_measure_text_ttf(tmp, size, flags) > max_w) break;
        for (size_t i = 0; i < adv; i++) out[used + i] = prev[i];
        used += adv;
        out[used] = '\0';
    }
}

void wm_neko_draw_shadow(unsigned char* buf, int x, int y, int w, int h) {
    if (!buf) return;
    int sh = g_theme.shadow_size;
    if (sh <= 0) return;
    if (sh > WM_THEME_SHADOW_MAX) sh = WM_THEME_SHADOW_MAX;
    int pitch = screen_pitch;
    int bpp = screen_bpp;
    int x0 = x - sh, y0 = y - sh;
    int x1 = x + w + sh, y1 = y + h + sh;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > screen_w) x1 = screen_w;
    if (y1 > screen_h) y1 = screen_h;
    for (int py = y0; py < y1; py++) {
        if (((py - y0) & 31) == 0) scheduler_compositor_pointer_checkpoint();
        int dy = 0;
        if (py < y) dy = y - py;
        else if (py >= y + h) dy = py - (y + h) + 1;
        for (int px = x0; px < x1; px++) {
            if (px >= x && px < x + w && py >= y && py < y + h) continue;
            int dx = 0;
            if (px < x) dx = x - px;
            else if (px >= x + w) dx = px - (x + w) + 1;
            int a;
            if (dx > 0 && dy > 0) a = wm_theme_shadow_corner_alpha(sh, dx, dy);
            else if (dx > 0) a = wm_theme_shadow_edge_alpha(sh, dx);
            else a = wm_theme_shadow_edge_alpha(sh, dy);
            if (a > 0) {
                cpu_blend_argb_pixel(buf, pitch, bpp, px, py,
                                     ((uint32_t)a << 24));
            }
        }
    }
}

void wm_neko_draw_highlight_line(unsigned char* buf, int x, int y, int w, uint32_t argb) {
    if (!buf || w <= 0) return;
    cpu_blend_argb_rect(buf, screen_pitch, screen_bpp, x, y, w, 1, argb);
}

void wm_neko_draw_menubar_glass(unsigned char* buf, int mb_h) {
    if (!buf || mb_h <= 0) return;
    int op = ((int)g_theme.glass_opacity * 80) / 100;
    if (op < 35) op = 35;
    if (op > 100) op = 100;
    uint32_t tint = g_theme.glass_color & 0x00FFFFFFu;
    int alpha = (op * 255) / 100;
    cpu_glass_fill_rect(buf, screen_pitch, screen_bpp, 0, 0, screen_w, mb_h,
                        tint, alpha, 0, 0, 0, 0);
    /* Bottom 1px rgba(255,255,255,0.55) highlight + 1px rgba(0,0,0,0.12) separator. */
    cpu_blend_argb_rect(buf, screen_pitch, screen_bpp, 0, mb_h - 1, screen_w, 1,
                        0x8CFFFFFFu);
    if (mb_h < screen_h) {
        cpu_blend_argb_rect(buf, screen_pitch, screen_bpp, 0, mb_h, screen_w, 1,
                            0x1F000000u);
    }
}

void wm_neko_draw_glass_popup(unsigned char* buf, int x, int y, int w, int h) {
    if (!buf || w <= 0 || h <= 0) return;
    int pitch = screen_pitch;
    int bpp = screen_bpp;
    int op = g_theme.glass_opacity;
    if (op < 80) op = 80;
    if (op > 100) op = 100;
    uint32_t tint = g_theme.glass_color & 0x00FFFFFFu;
    int alpha = (op * 255) / 100;
    /* Treat the popup rect itself as an occluder so the glass samples the
     * actual backbuffer pixels beneath it (windows or desktop) with the
     * required >=80% opacity. */
    cpu_rect_t self;
    self.x = x; self.y = y; self.w = w; self.h = h;
    cpu_glass_fill_rect(buf, pitch, bpp, x, y, w, h, tint, alpha,
                        &self, 1, 0,
                        CPU_GLASS_ROUND_TL | CPU_GLASS_ROUND_TR |
                        CPU_GLASS_ROUND_BL | CPU_GLASS_ROUND_BR);
    (void)NEKO_POPUP_STROKE;
    /* Straight stroke segments outside the 5px corner blocks. */
    int ix0 = x + WM_THEME_CORNER_RADIUS;
    int ix1 = x + w - WM_THEME_CORNER_RADIUS;
    int iy0 = y + WM_THEME_CORNER_RADIUS;
    int iy1 = y + h - WM_THEME_CORNER_RADIUS;
    if (ix1 > ix0) {
        cpu_blend_argb_rect(buf, pitch, bpp, ix0, y, ix1 - ix0, 1, 0x59000000u);
        cpu_blend_argb_rect(buf, pitch, bpp, ix0, y + h - 1, ix1 - ix0, 1, 0x59000000u);
    }
    if (iy1 > iy0) {
        cpu_blend_argb_rect(buf, pitch, bpp, x, iy0, 1, iy1 - iy0, 0x59000000u);
        cpu_blend_argb_rect(buf, pitch, bpp, x + w - 1, iy0, 1, iy1 - iy0, 0x59000000u);
    }
}

static void rounded_fill_argb(unsigned char* buf, int x, int y, int w, int h,
                              int radius, uint32_t argb) {
    if (!buf || w <= 0 || h <= 0) return;
    if (radius <= 0 || radius > WM_THEME_CORNER_RADIUS) radius = WM_THEME_CORNER_RADIUS;
    int pitch = screen_pitch;
    int bpp = screen_bpp;
    uint32_t base_a = (argb >> 24) & 0xFFu;
    uint32_t rgb = argb & 0x00FFFFFFu;
    for (int py = 0; py < h; py++) {
        int sy = y + py;
        if (sy < 0 || sy >= screen_h) continue;
        for (int px = 0; px < w; px++) {
            int sx = x + px;
            if (sx < 0 || sx >= screen_w) continue;
            int mask = 255;
            int cx = -1, cy = -1;
            if (px < radius && py < radius) { cx = px; cy = py; }
            else if (px >= w - radius && py < radius) { cx = w - 1 - px; cy = py; }
            else if (px < radius && py >= h - radius) { cx = px; cy = h - 1 - py; }
            else if (px >= w - radius && py >= h - radius) { cx = w - 1 - px; cy = h - 1 - py; }
            if (cx >= 0 && cy >= 0) {
                int mx = (cx * WM_THEME_CORNER_RADIUS) / radius;
                int my = (cy * WM_THEME_CORNER_RADIUS) / radius;
                if (mx >= WM_THEME_CORNER_RADIUS) mx = WM_THEME_CORNER_RADIUS - 1;
                if (my >= WM_THEME_CORNER_RADIUS) my = WM_THEME_CORNER_RADIUS - 1;
                mask = wm_corner_alpha[my][mx];
            }
            uint32_t a = (base_a * (uint32_t)mask) / 255u;
            if (a > 0) {
                cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, rgb, (int)a);
            }
        }
    }
}

void wm_neko_draw_hover_item(unsigned char* buf, int x, int y, int w, int h) {
    /* 4px rounded rgba(120,160,230,0.35) */
    rounded_fill_argb(buf, x, y, w, h, 4, NEKO_HOVER_ARG);
}

/* Windows Vista/7/10 Aero Glass style rounded selection / hover tile. */
void wm_neko_draw_selection_box(unsigned char* buf, int x, int y, int w, int h,
                                int selected) {
    if (!buf || w < 6 || h < 6) return;
    int pitch = screen_pitch;
    int bpp = screen_bpp;
    int r = (g_theme.corner_radius >= WM_THEME_CORNER_RADIUS_CRYSTAL) ? 5 : 4;
    if (r > WM_THEME_CORNER_RADIUS) r = WM_THEME_CORNER_RADIUS;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 1) r = 1;

    /* Vertical gradient stops (ARGB): brighter glass sheen at top. */
    uint32_t top_r = selected ? 216u : 232u;
    uint32_t top_g = selected ? 238u : 244u;
    uint32_t top_b = selected ? 255u : 255u;
    uint32_t top_a = selected ? 122u : 74u;

    uint32_t bot_r = selected ? 168u : 196u;
    uint32_t bot_g = selected ? 212u : 226u;
    uint32_t bot_b = selected ? 252u : 252u;
    uint32_t bot_a = selected ? 92u  : 52u;

    uint32_t border_rgb = selected ? 0x0066AAE8u : 0x0096C4ECu;
    uint32_t border_a   = selected ? 216u : 148u;
    uint32_t hilite_a   = selected ? 150u : 112u;

    int denom = (h > 1) ? (h - 1) : 1;
    for (int py = 0; py < h; py++) {
        int sy = y + py;
        if (sy < 0 || sy >= screen_h) continue;
        uint32_t fr = top_r + (uint32_t)(((int)(bot_r - top_r) * py) / denom);
        uint32_t fg = top_g + (uint32_t)(((int)(bot_g - top_g) * py) / denom);
        uint32_t fb = top_b + (uint32_t)(((int)(bot_b - top_b) * py) / denom);
        uint32_t fa = top_a + (uint32_t)(((int)(bot_a - top_a) * py) / denom);
        uint32_t fill_rgb = (fr << 16) | (fg << 8) | fb;

        for (int px = 0; px < w; px++) {
            int sx = x + px;
            if (sx < 0 || sx >= screen_w) continue;
            int cx = -1, cy = -1;
            if (px < r && py < r) { cx = px; cy = py; }
            else if (px >= w - r && py < r) { cx = w - 1 - px; cy = py; }
            else if (px < r && py >= h - r) { cx = px; cy = h - 1 - py; }
            else if (px >= w - r && py >= h - r) { cx = w - 1 - px; cy = h - 1 - py; }

            if (cx >= 0 && cy >= 0) {
                int mx = (cx * WM_THEME_CORNER_RADIUS) / r;
                int my = (cy * WM_THEME_CORNER_RADIUS) / r;
                if (mx >= WM_THEME_CORNER_RADIUS) mx = WM_THEME_CORNER_RADIUS - 1;
                if (my >= WM_THEME_CORNER_RADIUS) my = WM_THEME_CORNER_RADIUS - 1;
                uint32_t cov = wm_corner_alpha[my][mx];
                if (cov > 0u) {
                    uint32_t a = (fa * cov) / 255u;
                    if (a > 0u) cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, fill_rgb, (int)a);
                }
                uint32_t oa = (border_a * (uint32_t)wm_corner_outline[my][mx]) / 255u;
                if (oa > 0u) {
                    cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, border_rgb, (int)oa);
                }
                uint32_t ha = (hilite_a * (uint32_t)wm_corner_highlight[my][mx]) / 255u;
                if (ha > 0u) {
                    cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, 0x00FFFFFFu, (int)ha);
                }
            } else {
                cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, fill_rgb, (int)fa);
                if (px == 0 || px == w - 1 || py == 0 || py == h - 1) {
                    cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, border_rgb, (int)border_a);
                } else if (px == 1 || px == w - 2 || py == 1 || py == h - 2) {
                    uint32_t ha = (py == 1) ? hilite_a : (hilite_a * 2u / 3u);
                    cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, 0x00FFFFFFu, (int)ha);
                }
            }
        }
    }
}

void wm_neko_draw_dialog_card(unsigned char* buf, int x, int y, int w, int h,
                              const char* title) {
    if (!buf || w <= 0 || h <= 0) return;
    int pitch = screen_pitch;
    int bpp = screen_bpp;
    wm_neko_draw_shadow(buf, x, y, w, h);
    wm_neko_draw_glass_popup(buf, x, y, w, h);

    /* Subtle inner glass specular highlight along top/sides/bottom. */
    int r = WM_THEME_CORNER_RADIUS;
    if (w > r * 2) {
        cpu_blend_argb_rect(buf, pitch, bpp, x + r, y + 1, w - r * 2, 1, 0x90FFFFFFu);
        cpu_blend_argb_rect(buf, pitch, bpp, x + r, y + h - 2, w - r * 2, 1, 0x55FFFFFFu);
    }
    if (h > r * 2) {
        cpu_blend_argb_rect(buf, pitch, bpp, x + 1, y + r, 1, h - r * 2, 0x60FFFFFFu);
        cpu_blend_argb_rect(buf, pitch, bpp, x + w - 2, y + r, 1, h - r * 2, 0x60FFFFFFu);
    }

    if (title && title[0] && h >= 32) {
        int hdr_h = 28;
        /* Soft translucent sheen on header band. */
        cpu_blend_argb_rect(buf, pitch, bpp, x + 2, y + 2, w - 4, hdr_h - 2, 0x30FFFFFFu);
        cpu_blend_argb_rect(buf, pitch, bpp, x + 2, y + hdr_h, w - 4, 1, 0x26000000u);
        cpu_blend_argb_rect(buf, pitch, bpp, x + 2, y + hdr_h + 1, w - 4, 1, 0x70FFFFFFu);

        int fpx = g_theme.title_font_px > 0 ? g_theme.title_font_px : 13;
        uint32_t flags = neko_text_flags(1, 0);
        char clipped[128];
        neko_clip_title(title, w - 24, fpx, flags, clipped, sizeof(clipped));
        int ty = y + (hdr_h - fpx) / 2;
        if (ty < y + 4) ty = y + 4;
        font_draw_text_ttf(buf, x + 12, ty, clipped, 0x001A1E2Au, fpx, flags);
    }
}

void wm_neko_draw_button(unsigned char* buf, int x, int y, int w, int h,
                         const char* label, int style, int hovered, int pressed) {
    if (!buf || w < 8 || h < 8) return;
    int pitch = screen_pitch;
    int bpp = screen_bpp;
    int r = (g_theme.corner_radius >= WM_THEME_CORNER_RADIUS_CRYSTAL) ? 5 : 4;
    if (r > WM_THEME_CORNER_RADIUS) r = WM_THEME_CORNER_RADIUS;

    uint32_t top_rgb, bot_rgb, border_argb, text_rgb;
    if (style == 1) { /* primary accent blue */
        if (pressed)      { top_rgb = 0x2B6DC4u; bot_rgb = 0x2258A8u; }
        else if (hovered) { top_rgb = 0x559EF8u; bot_rgb = 0x357EE0u; }
        else              { top_rgb = 0x4590F0u; bot_rgb = 0x2D74D4u; }
        border_argb = 0xCC1E55A0u;
        text_rgb    = 0x00FFFFFFu;
    } else if (style == 2) { /* danger crimson */
        if (pressed)      { top_rgb = 0xB83232u; bot_rgb = 0x992424u; }
        else if (hovered) { top_rgb = 0xEC5E5Eu; bot_rgb = 0xD43E3Eu; }
        else              { top_rgb = 0xE04C4Cu; bot_rgb = 0xC43434u; }
        border_argb = 0xCC8F2020u;
        text_rgb    = 0x00FFFFFFu;
    } else { /* neutral frosted glass */
        if (pressed)      { top_rgb = 0xD2DAE6u; bot_rgb = 0xC4CEDEu; }
        else if (hovered) { top_rgb = 0xF6FAFFu; bot_rgb = 0xE2EEFCu; }
        else              { top_rgb = 0xF8FAFCu; bot_rgb = 0xE6ECF4u; }
        border_argb = hovered ? 0xB05A94D8u : 0x70000000u;
        text_rgb    = 0x001A1E2Au;
    }

    uint32_t tr = (top_rgb >> 16) & 0xFFu, tg = (top_rgb >> 8) & 0xFFu, tb = top_rgb & 0xFFu;
    uint32_t br = (bot_rgb >> 16) & 0xFFu, bg = (bot_rgb >> 8) & 0xFFu, bb = bot_rgb & 0xFFu;
    uint32_t ba = (border_argb >> 24) & 0xFFu;
    uint32_t brgb = border_argb & 0x00FFFFFFu;
    int denom = (h > 1) ? (h - 1) : 1;

    for (int py = 0; py < h; py++) {
        int sy = y + py;
        if (sy < 0 || sy >= screen_h) continue;
        uint32_t cr = tr + (uint32_t)(((int)(br - tr) * py) / denom);
        uint32_t cg = tg + (uint32_t)(((int)(bg - tg) * py) / denom);
        uint32_t cb = tb + (uint32_t)(((int)(bb - tb) * py) / denom);
        uint32_t rgb = (cr << 16) | (cg << 8) | cb;
        for (int px = 0; px < w; px++) {
            int sx = x + px;
            if (sx < 0 || sx >= screen_w) continue;
            int cx = -1, cy = -1;
            if (px < r && py < r) { cx = px; cy = py; }
            else if (px >= w - r && py < r) { cx = w - 1 - px; cy = py; }
            else if (px < r && py >= h - r) { cx = px; cy = h - 1 - py; }
            else if (px >= w - r && py >= h - r) { cx = w - 1 - px; cy = h - 1 - py; }
            if (cx >= 0 && cy >= 0) {
                int mx = (cx * WM_THEME_CORNER_RADIUS) / r;
                int my = (cy * WM_THEME_CORNER_RADIUS) / r;
                if (mx >= WM_THEME_CORNER_RADIUS) mx = WM_THEME_CORNER_RADIUS - 1;
                if (my >= WM_THEME_CORNER_RADIUS) my = WM_THEME_CORNER_RADIUS - 1;
                uint32_t cov = wm_corner_alpha[my][mx];
                if (cov > 0u) cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, rgb, (int)cov);
                uint32_t oa = (ba * (uint32_t)wm_corner_outline[my][mx]) / 255u;
                if (oa > 0u) cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, brgb, (int)oa);
                if (!pressed) {
                    uint32_t ha = (120u * (uint32_t)wm_corner_highlight[my][mx]) / 255u;
                    if (ha > 0u) cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, 0x00FFFFFFu, (int)ha);
                }
            } else {
                cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, rgb, 240);
                if (px == 0 || px == w - 1 || py == 0 || py == h - 1) {
                    cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, brgb, (int)ba);
                } else if (!pressed && py == 1) {
                    cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, 0x00FFFFFFu, 115);
                } else if (!pressed && py < h / 2 && style != 0) {
                    cpu_blend_weighted_pixel(buf, pitch, bpp, sx, sy, 0x00FFFFFFu, 28);
                }
            }
        }
    }

    if (label && label[0]) {
        int fpx = g_theme.menu_font_px > 0 ? g_theme.menu_font_px : 13;
        uint32_t flags = neko_text_flags(0, 0);
        int tw = font_measure_text_ttf(label, fpx, flags);
        if (tw <= 0) tw = font_text_width(label);
        int tx = x + (w - tw) / 2;
        int ty = y + (h - fpx) / 2 + (pressed ? 1 : 0);
        if (tx < x + 4) tx = x + 4;
        if (ty < y + 2) ty = y + 2;
        font_draw_text_ttf(buf, tx, ty, label, text_rgb, fpx, flags);
    }
}

/* Pure integer ARGB lerp between the normal and hover bead atlas bitmaps
 * (progress 0..4 = 3-4 frame smooth hover glow/fade). */
static uint32_t neko_lerp_argb(uint32_t a, uint32_t b, int extra) {
    if (extra <= 0) return a;
    int w = extra > 4 ? 4 : extra;
    uint32_t oa = (((a >> 24) & 0xFFu) * (uint32_t)(4 - w) +
                   ((b >> 24) & 0xFFu) * (uint32_t)w + 2u) / 4u;
    uint32_t or_ = (((a >> 16) & 0xFFu) * (uint32_t)(4 - w) +
                    ((b >> 16) & 0xFFu) * (uint32_t)w + 2u) / 4u;
    uint32_t og = (((a >> 8) & 0xFFu) * (uint32_t)(4 - w) +
                   ((b >> 8) & 0xFFu) * (uint32_t)w + 2u) / 4u;
    uint32_t ob = ((a & 0xFFu) * (uint32_t)(4 - w) +
                   (b & 0xFFu) * (uint32_t)w + 2u) / 4u;
    return (oa << 24) | (or_ << 16) | (og << 8) | ob;
}

static void draw_bead_button(unsigned char* buf, int kind, int x, int y,
                             int pressed, int hovered, int active, int disabled,
                             int hover_progress) {
    int state;
    int bmp_active = active;
    if (disabled) {
        state = WM_THEME_BTN_DISABLED;
        bmp_active = 0;
    } else if (pressed) {
        state = WM_THEME_BTN_PRESSED;
        bmp_active = 1;
    } else {
        /* Smooth hover is driven by hover_progress (normal <-> hover). */
        (void)hovered;
        state = WM_THEME_BTN_NORMAL;
    }
    const uint32_t* bmp = wm_theme_button_bitmap(kind, state, bmp_active);
    const uint32_t* bmp_hover = NULL;
    if (!disabled && !pressed && hover_progress > 0) {
        if (hover_progress > 4) hover_progress = 4;
        bmp = wm_theme_button_bitmap(kind, WM_THEME_BTN_NORMAL, active);
        bmp_hover = wm_theme_button_bitmap(kind, WM_THEME_BTN_HOVER, 1);
    }
    int pitch = screen_pitch;
    int bpp = screen_bpp;
    for (int py = 0; py < WM_THEME_BTN_SIZE; py++) {
        int sy = y + py;
        if (sy < 0 || sy >= screen_h) continue;
        for (int px = 0; px < WM_THEME_BTN_SIZE; px++) {
            int sx = x + px;
            if (sx < 0 || sx >= screen_w) continue;
            uint32_t p = bmp[py * WM_THEME_BTN_SIZE + px];
            if (bmp_hover) {
                p = neko_lerp_argb(p, bmp_hover[py * WM_THEME_BTN_SIZE + px],
                                   hover_progress);
            }
            uint32_t a = (p >> 24) & 0xFFu;
            if (a == 0u) continue;
            cpu_blend_argb_pixel(buf, pitch, bpp, sx, sy, p);
        }
    }
}

void wm_neko_draw_window(unsigned char* buf, const wm_neko_frame_t* f,
                         const char* title,
                         const cpu_rect_t* below, int below_count,
                         uint32_t geom_generation) {
    if (!buf || !f) return;
    int pitch = screen_pitch;
    int bpp = screen_bpp;
    int bw = g_theme.border_w;
    int tbh = g_theme.titlebar_h;
    int wx = f->x, wy = f->y, ww = f->w, wh = f->h;
    if (ww <= 0 || wh <= 0) return;

    /* 1. Outer 9-slice shadow behind the window. */
    wm_neko_draw_shadow(buf, wx, wy, ww, wh);

    /* 2. Glass frame: titlebar (top corners rounded) + 2px borders.
     *    In Neko Crystal (corner_radius >= 8), bottom corners are also rounded. */
    uint32_t tint = cpu_glass_tint(g_theme.glass_color, f->active);
    int alpha = cpu_glass_alpha(g_theme.glass_opacity, f->active);
    int r = (g_theme.corner_radius >= WM_THEME_CORNER_RADIUS_CRYSTAL)
                ? WM_THEME_CORNER_RADIUS_CRYSTAL
                : WM_THEME_CORNER_RADIUS;
    int round_bottom = (r >= WM_THEME_CORNER_RADIUS_CRYSTAL && wh >= tbh + r + 2);
    int side_h = wh - tbh - bw;
    if (side_h < 0) side_h = 0;
    cpu_glass_fill_rect(buf, pitch, bpp, wx, wy, ww, tbh, tint, alpha,
                        below, below_count, geom_generation,
                        CPU_GLASS_ROUND_TL | CPU_GLASS_ROUND_TR);
    if (side_h > 0) {
        int draw_side_h = round_bottom ? (wh - tbh - r) : side_h;
        if (draw_side_h > 0) {
            cpu_glass_fill_rect(buf, pitch, bpp, wx, wy + tbh, bw, draw_side_h,
                                tint, alpha, below, below_count, geom_generation, 0);
            cpu_glass_fill_rect(buf, pitch, bpp, wx + ww - bw, wy + tbh, bw, draw_side_h,
                                tint, alpha, below, below_count, geom_generation, 0);
        }
    }
    if (round_bottom) {
        /* Bottom rounded band (height r) provides anti-aliased bottom-left/right
         * corners; the client area overlays its interior with 6px rounded corners. */
        cpu_glass_fill_rect(buf, pitch, bpp, wx, wy + wh - r, ww, r,
                            tint, alpha, below, below_count, geom_generation,
                            CPU_GLASS_ROUND_BL | CPU_GLASS_ROUND_BR);
    } else {
        cpu_glass_fill_rect(buf, pitch, bpp, wx, wy + wh - bw, ww, bw,
                            tint, alpha, below, below_count, geom_generation, 0);
    }

    /* 3. Outer 1px rgba(0,0,0,0.45) stroke + inner 1px rgba(255,255,255,0.50)
     *    highlight (corner blocks are already anti-aliased inside the glass
     *    corner pass via wm_corner_outline / wm_corner_highlight). */
    int bx0 = round_bottom ? (wx + r) : wx;
    int bx1 = round_bottom ? (wx + ww - r) : (wx + ww);
    int ix0 = wx + r, ix1 = wx + ww - r;
    int iy0 = wy + r, iy1 = round_bottom ? (wy + wh - r) : (wy + wh);
    if (ix1 > ix0) {
        cpu_blend_argb_rect(buf, pitch, bpp, ix0, wy, ix1 - ix0, 1, NEKO_STROKE_ARG);
    }
    if (bx1 > bx0) {
        cpu_blend_argb_rect(buf, pitch, bpp, bx0, wy + wh - 1, bx1 - bx0, 1, NEKO_STROKE_ARG);
    }
    if (iy1 > iy0) {
        cpu_blend_argb_rect(buf, pitch, bpp, wx, iy0, 1, iy1 - iy0, NEKO_STROKE_ARG);
        cpu_blend_argb_rect(buf, pitch, bpp, wx + ww - 1, iy0, 1, iy1 - iy0, NEKO_STROKE_ARG);
    }
    int hx0 = wx + r, hx1 = wx + ww - r;
    int hbx0 = round_bottom ? (wx + r) : (wx + 1);
    int hbx1 = round_bottom ? (wx + ww - r) : (wx + ww - 1);
    int hy0 = wy + r, hy1 = round_bottom ? (wy + wh - r) : (wy + wh - 1);
    if (hx1 > hx0) {
        cpu_blend_argb_rect(buf, pitch, bpp, hx0, wy + 1, hx1 - hx0, 1, NEKO_HILITE_ARG);
    }
    if (hbx1 > hbx0) {
        cpu_blend_argb_rect(buf, pitch, bpp, hbx0, wy + wh - 2, hbx1 - hbx0, 1, NEKO_HILITE_ARG);
    }
    if (hy1 > hy0) {
        cpu_blend_argb_rect(buf, pitch, bpp, wx + 1, hy0, 1, hy1 - hy0, NEKO_HILITE_ARG);
        cpu_blend_argb_rect(buf, pitch, bpp, wx + ww - 2, hy0, 1, hy1 - hy0, NEKO_HILITE_ARG);
    }

    /* 4. Title text: 13px Bold ClearType + GLOW. */
    if (title && title[0] && tbh > 4) {
        int size = g_theme.title_font_px > 0 ? g_theme.title_font_px : 13;
        uint32_t flags = neko_text_flags(1, g_theme.title_glow ? 1 : 0);
        int left_lim = wx + r;
        int right_lim = wx + ww - r;
        if (!f->no_close) {
            left_lim = wx + g_theme.btn_margin + g_theme.btn_size + 4;
            right_lim = wx + ww - g_theme.btn_margin -
                        g_theme.btn_size * 2 - g_theme.btn_gap - 4;
        }
        int max_w = right_lim - left_lim;
        if (max_w < 16) {
            left_lim = wx + r;
            right_lim = wx + ww - r;
            max_w = right_lim - left_lim;
        }
        char clipped[160];
        neko_clip_title(title, max_w, size, flags, clipped, sizeof(clipped));
        if (clipped[0] != '\0') {
            int tw = font_measure_text_ttf(clipped, size, flags);
            int region_w = right_lim - left_lim;
            int tx = left_lim + (region_w - tw) / 2;
            if (tx < left_lim) tx = left_lim;
            int ty = wy + (tbh - size) / 2;
            if (ty < wy + 2) ty = wy + 2;
            uint32_t color = f->active ? 0x001A1A24u : 0x006A6A78u;
            font_draw_text_ttf(buf, tx, ty, clipped, color, size, flags);
        }
    }

    /* 5. 14px glass bead buttons (left close / right collapse + zoom). */
    if (!f->no_close) {
        int hover_close = (f->hover_btn == 1);
        int hover_min = (f->hover_btn == 2);
        int hover_max = (f->hover_btn == 3);
        draw_bead_button(buf, WM_THEME_BTN_CLOSE, f->btn_close_x, f->btn_y,
                         f->close_pressed, hover_close, f->active, 0,
                         f->hover_anim[0]);
        if (f->can_maximize) {
            draw_bead_button(buf,
                             f->maximized ? WM_THEME_BTN_RESTORE : WM_THEME_BTN_MAX,
                             f->btn_max_x, f->btn_y, f->max_pressed, hover_max,
                             f->active, 0, f->hover_anim[2]);
        } else {
            draw_bead_button(buf, WM_THEME_BTN_MAX, f->btn_max_x, f->btn_y,
                             0, 0, f->active, 1, 0);
        }
        draw_bead_button(buf, WM_THEME_BTN_MIN, f->btn_min_x, f->btn_y,
                         f->min_pressed, hover_min, f->active, 0,
                         f->hover_anim[1]);
    }
    (void)clamp_int;
}
