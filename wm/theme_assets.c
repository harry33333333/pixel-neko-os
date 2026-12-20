/*
 * wm/theme_assets.c - Pre-rendered Neko theme asset atlas (pure integer)
 *
 * Generates with integer distance-squared + integer sqrt:
 *   - 14x14 ARGB8888 circular glass bead buttons (close / min / max / restore)
 *     for active/inactive x normal/hover/pressed/disabled
 *   - 5x5 anti-aliased rounded corner masks (coverage / outline / highlight)
 *   - 9-slice outer shadow alpha LUTs (Basic 6px, Crystal 12px)
 *
 * Ring 0 safe: no float/double.
 */

#include "wm_theme_assets.h"
#include <stddef.h>

static uint32_t g_btn_atlas[4][4][2][WM_THEME_BTN_SIZE * WM_THEME_BTN_SIZE];
static int g_assets_ready = 0;

uint8_t wm_corner_alpha[WM_THEME_CORNER_RADIUS][WM_THEME_CORNER_RADIUS];
uint8_t wm_corner_outline[WM_THEME_CORNER_RADIUS][WM_THEME_CORNER_RADIUS];
uint8_t wm_corner_highlight[WM_THEME_CORNER_RADIUS][WM_THEME_CORNER_RADIUS];

uint8_t wm_corner8_alpha[WM_THEME_CORNER_RADIUS_CRYSTAL][WM_THEME_CORNER_RADIUS_CRYSTAL];
uint8_t wm_corner8_outline[WM_THEME_CORNER_RADIUS_CRYSTAL][WM_THEME_CORNER_RADIUS_CRYSTAL];
uint8_t wm_corner8_highlight[WM_THEME_CORNER_RADIUS_CRYSTAL][WM_THEME_CORNER_RADIUS_CRYSTAL];
uint8_t wm_client_corner6_alpha[WM_THEME_CLIENT_CORNER_R][WM_THEME_CLIENT_CORNER_R];

uint8_t wm_shadow_corner_basic[WM_THEME_SHADOW_BASIC][WM_THEME_SHADOW_BASIC];
uint8_t wm_shadow_corner_crystal[WM_THEME_SHADOW_CRYSTAL][WM_THEME_SHADOW_CRYSTAL];
static uint8_t g_shadow_edge_basic[WM_THEME_SHADOW_BASIC];
static uint8_t g_shadow_edge_crystal[WM_THEME_SHADOW_CRYSTAL];

uint32_t wm_theme_isqrt32(uint32_t v) {
    uint32_t res = 0u;
    uint32_t bit = 1u << 30;
    while (bit > v) bit >>= 2;
    while (bit != 0u) {
        if (v >= res + bit) {
            v -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static inline int clamp255(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return v;
}

static inline uint32_t rgb_mix(uint32_t a, uint32_t b, int t) {
    int ar = (int)((a >> 16) & 0xFFu), ag = (int)((a >> 8) & 0xFFu), ab = (int)(a & 0xFFu);
    int br = (int)((b >> 16) & 0xFFu), bg = (int)((b >> 8) & 0xFFu), bb = (int)(b & 0xFFu);
    int r = clamp255(ar + ((br - ar) * t) / 255);
    int g = clamp255(ag + ((bg - ag) * t) / 255);
    int bl = clamp255(ab + ((bb - ab) * t) / 255);
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

static void glyph_mark(uint8_t g[WM_THEME_BTN_SIZE][WM_THEME_BTN_SIZE], int x, int y) {
    if (x < 0 || x >= WM_THEME_BTN_SIZE || y < 0 || y >= WM_THEME_BTN_SIZE) return;
    g[y][x] = 1;
}

static void build_glyph(int kind, uint8_t g[WM_THEME_BTN_SIZE][WM_THEME_BTN_SIZE]) {
    for (int y = 0; y < WM_THEME_BTN_SIZE; y++)
        for (int x = 0; x < WM_THEME_BTN_SIZE; x++) g[y][x] = 0;
    if (kind == WM_THEME_BTN_CLOSE) {
        for (int i = 0; i < 6; i++) {
            glyph_mark(g, 4 + i, 4 + i);
            glyph_mark(g, 4 + i + 1, 4 + i);
            glyph_mark(g, 9 - i, 4 + i);
            glyph_mark(g, 9 - i, 4 + i + 1);
        }
    } else if (kind == WM_THEME_BTN_MIN) {
        for (int x = 4; x <= 9; x++) {
            glyph_mark(g, x, 6);
            glyph_mark(g, x, 7);
        }
    } else if (kind == WM_THEME_BTN_MAX) {
        for (int x = 4; x <= 9; x++) {
            glyph_mark(g, x, 6);
            glyph_mark(g, x, 7);
        }
        for (int y = 4; y <= 9; y++) {
            glyph_mark(g, 6, y);
            glyph_mark(g, 7, y);
        }
    } else { /* restore: two overlapping square outlines */
        for (int x = 7; x <= 10; x++) {
            glyph_mark(g, x, 3);
            glyph_mark(g, x, 6);
        }
        for (int y = 3; y <= 6; y++) {
            glyph_mark(g, 7, y);
            glyph_mark(g, 10, y);
        }
        for (int x = 3; x <= 6; x++) {
            glyph_mark(g, x, 7);
            glyph_mark(g, x, 10);
        }
        for (int y = 7; y <= 10; y++) {
            glyph_mark(g, 3, y);
            glyph_mark(g, 6, y);
        }
    }
}

static void build_button_bitmap(uint32_t* out, int kind, int state, int active) {
    const uint32_t close_top = 0x00F07890u, close_bot = 0x00D04868u;
    const uint32_t blue_top  = 0x009CC8F0u, blue_bot  = 0x005A90D0u;
    uint32_t top = (kind == WM_THEME_BTN_CLOSE) ? close_top : blue_top;
    uint32_t bot = (kind == WM_THEME_BTN_CLOSE) ? close_bot : blue_bot;
    int disabled = (state == WM_THEME_BTN_DISABLED);
    int colored = 1;
    if (!active && state == WM_THEME_BTN_NORMAL) colored = 0;
    uint32_t gtop, gbot;
    if (colored) {
        gtop = top;
        gbot = bot;
        if (state == WM_THEME_BTN_HOVER) {
            gtop = rgb_mix(top, 0x00FFFFFFu, 28);
            gbot = rgb_mix(bot, 0x00FFFFFFu, 24);
        } else if (state == WM_THEME_BTN_PRESSED) {
            gtop = rgb_mix(top, 0x00301820u, 34);
            gbot = rgb_mix(bot, 0x00301820u, 34);
        }
    } else {
        gtop = 0x00EEF1F6u;
        gbot = 0x00C8CEDAu;
    }
    int show_glyph = !disabled &&
                     (state == WM_THEME_BTN_HOVER || state == WM_THEME_BTN_PRESSED);
    uint8_t glyph[WM_THEME_BTN_SIZE][WM_THEME_BTN_SIZE];
    build_glyph(kind, glyph);

    /* Radius 6.75px in half-pixel q8 units (13.5px diameter inside 14px). */
    const int R_Q8 = 3456;
    const int AA_W = 1024; /* 2px AA transition in half-pixel q8 */
    for (int y = 0; y < WM_THEME_BTN_SIZE; y++) {
        for (int x = 0; x < WM_THEME_BTN_SIZE; x++) {
            int dx2 = 2 * x + 1 - 13;
            int dy2 = 2 * y + 1 - 13;
            uint32_t d2 = (uint32_t)(dx2 * dx2 + dy2 * dy2);
            uint32_t dq8 = wm_theme_isqrt32(d2 << 16);
            int cov = ((R_Q8 + (AA_W / 2)) - (int)dq8) * 255 / AA_W;
            cov = clamp255(cov);
            uint32_t color = 0u;
            int alpha = 0;
            if (cov > 0) {
                if (disabled) {
                    /* 30% transparent hollow ring */
                    int band = 512; /* 1px ring width */
                    int d = R_Q8 - 256 - (int)dq8;
                    int ring = 255 - (d * 255) / band;
                    if (d < 0) ring = 255 + (d * 255) / band;
                    ring = clamp255(ring);
                    alpha = (cov * ring * 77) / (255 * 255);
                    color = 0x00E4E8F0u;
                } else {
                    int t = (y * 255) / (WM_THEME_BTN_SIZE - 1);
                    color = rgb_mix(gtop, gbot, t);
                    /* top ellipse highlight (cx=6.5, cy=4.0, rx=5, ry=2) */
                    int edx = 2 * x - 13;
                    int edy = 2 * y - 8;
                    int inside = (edx * edx * 16 + edy * edy * 100) <= (1600 - 200);
                    if (inside) {
                        int hl = (state == WM_THEME_BTN_PRESSED) ? 38 : 96;
                        if (!colored) hl = 70;
                        color = rgb_mix(color, 0x00FFFFFFu, hl);
                    }
                    /* 1px dark outline near the rim */
                    if ((int)dq8 >= R_Q8 - 420) {
                        color = rgb_mix(color, 0x001C1E24u, 104);
                    }
                    int base_alpha = colored ? 244 : 156;
                    if (state == WM_THEME_BTN_HOVER) base_alpha = 252;
                    if (state == WM_THEME_BTN_PRESSED) base_alpha = 250;
                    alpha = (cov * base_alpha) / 255;
                    if (show_glyph && glyph[y][x]) {
                        color = rgb_mix(color, 0x00FFFFFFu, 236);
                        int ga = (cov * 246) / 255;
                        if (ga > alpha) alpha = ga;
                    }
                }
            }
            out[y * WM_THEME_BTN_SIZE + x] =
                ((uint32_t)alpha << 24) | (color & 0x00FFFFFFu);
        }
    }
}

static void build_corner_table(int radius, uint8_t* alpha_out,
                               uint8_t* outline_out, uint8_t* highlight_out) {
    /* Top-left r x r corner. Pixel centers in half-px units:
     * pixel (x,y) centre = (2x+1, 2y+1), circle centre = (2r, 2r), R = 2r. */
    const int center = radius * 2;
    const int R_Q8 = center * 256;
    const int AA_W = 512; /* 1px transition */
    for (int y = 0; y < radius; y++) {
        for (int x = 0; x < radius; x++) {
            int dx2 = 2 * x + 1 - center;
            int dy2 = 2 * y + 1 - center;
            uint32_t d2 = (uint32_t)(dx2 * dx2 + dy2 * dy2);
            uint32_t dq8 = wm_theme_isqrt32(d2 << 16);
            int cov = ((R_Q8 + (AA_W / 2)) - (int)dq8) * 255 / AA_W;
            cov = clamp255(cov);
            alpha_out[y * radius + x] = (uint8_t)cov;

            if (outline_out) {
                int out_w = 0;
                int d_out = (int)dq8 - (R_Q8 - 512);
                if (d_out > 0) out_w = (d_out >= 512) ? 255 : (d_out * 255) / 512;
                if (cov < out_w) out_w = cov;
                outline_out[y * radius + x] = (uint8_t)((out_w * 115) / 255);
            }
            if (highlight_out) {
                int hl_w = 0;
                int d_hl = (int)dq8 - (R_Q8 - 1024);
                if (d_hl > 0 && d_hl < 512) {
                    hl_w = (d_hl < 256) ? ((d_hl * 255) / 256)
                                        : (((512 - d_hl) * 255) / 256);
                }
                if (hl_w > cov) hl_w = cov;
                highlight_out[y * radius + x] = (uint8_t)((hl_w * 128) / 255);
            }
        }
    }
}

static void build_corner_masks(void) {
    build_corner_table(WM_THEME_CORNER_RADIUS,
                       &wm_corner_alpha[0][0],
                       &wm_corner_outline[0][0],
                       &wm_corner_highlight[0][0]);
    build_corner_table(WM_THEME_CORNER_RADIUS_CRYSTAL,
                       &wm_corner8_alpha[0][0],
                       &wm_corner8_outline[0][0],
                       &wm_corner8_highlight[0][0]);
    build_corner_table(WM_THEME_CLIENT_CORNER_R,
                       &wm_client_corner6_alpha[0][0],
                       NULL, NULL);
}

void wm_corner_mask_lookup(int radius, int cx, int cy,
                           uint8_t* alpha, uint8_t* outline, uint8_t* highlight) {
    if (radius >= WM_THEME_CORNER_RADIUS_CRYSTAL) {
        if (cx < 0 || cy < 0 || cx >= WM_THEME_CORNER_RADIUS_CRYSTAL ||
            cy >= WM_THEME_CORNER_RADIUS_CRYSTAL) {
            if (alpha) *alpha = 255;
            if (outline) *outline = 0;
            if (highlight) *highlight = 0;
            return;
        }
        if (alpha) *alpha = wm_corner8_alpha[cy][cx];
        if (outline) *outline = wm_corner8_outline[cy][cx];
        if (highlight) *highlight = wm_corner8_highlight[cy][cx];
        return;
    }
    if (cx < 0 || cy < 0 || cx >= WM_THEME_CORNER_RADIUS ||
        cy >= WM_THEME_CORNER_RADIUS) {
        if (alpha) *alpha = 255;
        if (outline) *outline = 0;
        if (highlight) *highlight = 0;
        return;
    }
    if (alpha) *alpha = wm_corner_alpha[cy][cx];
    if (outline) *outline = wm_corner_outline[cy][cx];
    if (highlight) *highlight = wm_corner_highlight[cy][cx];
}

static void build_shadow_table(uint8_t* table, int size) {
    int base = (size >= 12) ? 104 : 88;
    int denom = size * size;
    uint8_t* edge = (size >= 12) ? g_shadow_edge_crystal : g_shadow_edge_basic;
    for (int dist = 1; dist <= size; dist++) {
        int rem = size + 1 - dist;
        int a = (base * rem * rem) / denom;
        edge[dist - 1] = (uint8_t)clamp255(a);
    }
    for (int dy = 1; dy <= size; dy++) {
        for (int dx = 1; dx <= size; dx++) {
            uint32_t d = wm_theme_isqrt32((uint32_t)(dx * dx + dy * dy));
            int a = 0;
            if ((int)d <= size) {
                int rem = size + 1 - (int)d;
                a = (base * rem * rem) / denom;
            }
            table[(dy - 1) * size + (dx - 1)] = (uint8_t)clamp255(a);
        }
    }
}

void wm_theme_assets_init(void) {
    if (g_assets_ready) return;
    for (int kind = 0; kind < 4; kind++) {
        for (int state = 0; state < 4; state++) {
            for (int active = 0; active < 2; active++) {
                build_button_bitmap(g_btn_atlas[kind][state][active], kind, state, active);
            }
        }
    }
    build_corner_masks();
    build_shadow_table(&wm_shadow_corner_basic[0][0], WM_THEME_SHADOW_BASIC);
    build_shadow_table(&wm_shadow_corner_crystal[0][0], WM_THEME_SHADOW_CRYSTAL);
    g_assets_ready = 1;
}

const uint32_t* wm_theme_button_bitmap(int kind, int state, int active) {
    if (!g_assets_ready) wm_theme_assets_init();
    if (kind < 0 || kind > 3) kind = WM_THEME_BTN_CLOSE;
    if (state < 0 || state > 3) state = WM_THEME_BTN_NORMAL;
    return g_btn_atlas[kind][state][active ? 1 : 0];
}

uint8_t wm_theme_shadow_corner_alpha(int shadow_size, int dx, int dy) {
    if (dx < 1 || dy < 1) return 0;
    if (shadow_size >= WM_THEME_SHADOW_CRYSTAL) {
        if (dx <= WM_THEME_SHADOW_CRYSTAL && dy <= WM_THEME_SHADOW_CRYSTAL) {
            return wm_shadow_corner_crystal[dy - 1][dx - 1];
        }
        return 0;
    }
    if (dx <= WM_THEME_SHADOW_BASIC && dy <= WM_THEME_SHADOW_BASIC) {
        return wm_shadow_corner_basic[dy - 1][dx - 1];
    }
    return 0;
}

uint8_t wm_theme_shadow_edge_alpha(int shadow_size, int dist) {
    if (dist < 1) return 0;
    if (shadow_size >= WM_THEME_SHADOW_CRYSTAL) {
        if (dist > WM_THEME_SHADOW_CRYSTAL) return 0;
        return g_shadow_edge_crystal[dist - 1];
    }
    if (dist > WM_THEME_SHADOW_BASIC) return 0;
    return g_shadow_edge_basic[dist - 1];
}
