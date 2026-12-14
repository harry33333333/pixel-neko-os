/* Software painter: backgrounds, borders, radii, text, images, controls. */
#include "paint.h"
#include "font.h"
#include "forms.h"
#include "utf8.h"
#include <stdlib.h>
#include <string.h>

typedef struct pctx {
    bdoc_t* doc;
    const blayout_t* lay;
    uint32_t* pixels;
    int width, height, stride;
    float scroll_y;
    int clip_x0, clip_y0, clip_x1, clip_y1;
} pctx_t;

/* ------------------------------------------------------------------ */
/* pixel primitives                                                    */
/* ------------------------------------------------------------------ */

static void px_put(pctx_t* pc, int x, int y, uint32_t argb) {
    if (x < pc->clip_x0 || x >= pc->clip_x1 || y < pc->clip_y0 || y >= pc->clip_y1) return;
    if (x < 0 || y < 0 || x >= pc->width || y >= pc->height) return;
    uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0) return;
    uint32_t* p = pc->pixels + (size_t)y * (size_t)pc->stride + x;
    uint32_t src = argb & 0xFFFFFFu;
    if (a == 255) { *p = src; return; }
    uint32_t dst = *p & 0xFFFFFFu;
    uint32_t dr = (dst >> 16) & 0xFFu, dg = (dst >> 8) & 0xFFu, db = dst & 0xFFu;
    uint32_t sr = (src >> 16) & 0xFFu, sg = (src >> 8) & 0xFFu, sb = src & 0xFFu;
    uint32_t ia = 255u - a;
    uint32_t r = (sr * a + dr * ia + 127u) / 255u;
    uint32_t g = (sg * a + dg * ia + 127u) / 255u;
    uint32_t b = (sb * a + db * ia + 127u) / 255u;
    *p = (r << 16) | (g << 8) | b;
}

static void px_fill_rect(pctx_t* pc, int x, int y, int w, int h, uint32_t argb) {
    if (w <= 0 || h <= 0) return;
    uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0) return;
    int x0 = x < pc->clip_x0 ? pc->clip_x0 : x;
    int y0 = y < pc->clip_y0 ? pc->clip_y0 : y;
    int x1 = x + w > pc->clip_x1 ? pc->clip_x1 : x + w;
    int y1 = y + h > pc->clip_y1 ? pc->clip_y1 : y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > pc->width) x1 = pc->width;
    if (y1 > pc->height) y1 = pc->height;
    if (x0 >= x1 || y0 >= y1) return;
    if (a == 255) {
        uint32_t rgb = argb & 0xFFFFFFu;
        for (int yy = y0; yy < y1; ++yy) {
            uint32_t* row = pc->pixels + (size_t)yy * (size_t)pc->stride;
            for (int xx = x0; xx < x1; ++xx) row[xx] = rgb;
        }
    } else {
        for (int yy = y0; yy < y1; ++yy) {
            for (int xx = x0; xx < x1; ++xx) px_put(pc, xx, yy, argb);
        }
    }
}

static int inside_round(int x, int y, int w, int h, int r) {
    if (x < 0 || y < 0 || x >= w || y >= h) return 0;
    if (r <= 0) return 1;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    int cx, cy;
    if (x < r && y < r) { cx = r; cy = r; }
    else if (x >= w - r && y < r) { cx = w - r; cy = r; }
    else if (x < r && y >= h - r) { cx = r; cy = h - r; }
    else if (x >= w - r && y >= h - r) { cx = w - r; cy = h - r; }
    else return 1;
    int X = 2 * x + 1 - 2 * cx;
    int Y = 2 * y + 1 - 2 * cy;
    return X * X + Y * Y <= (2 * r) * (2 * r);
}

static void px_fill_round(pctx_t* pc, int x, int y, int w, int h, int r, uint32_t argb) {
    if (w <= 0 || h <= 0) return;
    if (((argb >> 24) & 0xFFu) == 0) return;
    if (r <= 0) { px_fill_rect(pc, x, y, w, h, argb); return; }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) { px_fill_rect(pc, x, y, w, h, argb); return; }
    for (int row = 0; row < h; ++row) {
        int x0 = 0, x1 = w - 1;
        if (row < r || row >= h - r) {
            while (x0 < w && !inside_round(x0, row, w, h, r)) ++x0;
            while (x1 >= x0 && !inside_round(x1, row, w, h, r)) --x1;
        }
        if (x1 >= x0) px_fill_rect(pc, x + x0, y + row, x1 - x0 + 1, 1, argb);
    }
}

/* Draw a rounded-rectangle border ring with per-side colors. */
static void px_round_border(pctx_t* pc, int x, int y, int w, int h, int r,
                            int l, int t, int rr, int b,
                            uint32_t cl, uint32_t ct, uint32_t cr, uint32_t cb) {
    if (w <= 0 || h <= 0) return;
    int iw = w - l - rr, ih = h - t - b;
    if (r > 0) {
        int ri = r - (l < t ? l : t);
        if (ri < 0) ri = 0;
        for (int row = 0; row < h; ++row) {
            for (int col = 0; col < w; ++col) {
                if (!inside_round(col, row, w, h, r)) continue;
                int inside = 0;
                if (col >= l && col < w - rr && row >= t && row < h - b) {
                    inside = (iw > 0 && ih > 0) ? inside_round(col - l, row - t, iw, ih, ri) : 0;
                }
                if (inside) continue;
                uint32_t c;
                if (col < l && cl) c = cl;
                else if (col >= w - rr && cr) c = cr;
                else if (row < t && ct) c = ct;
                else if (row >= h - b && cb) c = cb;
                else c = ct ? ct : (cl ? cl : cr ? cr : cb);
                if (!c) continue;
                px_put(pc, x + col, y + row, c);
            }
        }
    } else {
        if (t > 0) px_fill_rect(pc, x, y, w, t, ct);
        if (b > 0) px_fill_rect(pc, x, y + h - b, w, b, cb);
        if (l > 0) px_fill_rect(pc, x, y + t, l, h - t - b, cl);
        if (rr > 0) px_fill_rect(pc, x + w - rr, y + t, rr, h - t - b, cr);
    }
}

static void px_draw_mask(pctx_t* pc, int x, int y, const bfont_glyph_t* g, uint32_t color,
                         int bold, int italic) {
    uint32_t ca = (color >> 24) & 0xFFu;
    if (ca == 0 || !g->alpha) return;
    uint32_t rgb = color & 0xFFFFFFu;
    for (int row = 0; row < g->h; ++row) {
        int xoff = italic ? (int)((float)(g->h - 1 - row) * 0.25f + 0.5f) : 0;
        const uint8_t* src = g->alpha + row * g->w;
        for (int col = 0; col < g->w; ++col) {
            uint8_t m = src[col];
            if (!m) continue;
            uint32_t a = ((uint32_t)m * ca + 127u) / 255u;
            if (!a) continue;
            int px = x + col + xoff;
            px_put(pc, px, y + row, (a << 24) | rgb);
            if (bold) px_put(pc, px + 1, y + row, (a << 24) | rgb);
        }
    }
}

static void draw_text_clipped(pctx_t* pc, int pen_x, int baseline, const char* s, size_t len,
                              int px, int bold, int italic, uint32_t color) {
    size_t i = 0;
    int pen = pen_x;
    while (i < len) {
        uint32_t cp;
        int n = butf8_decode(s + i, len - i, &cp);
        if (n <= 0) break;
        i += (size_t)n;
        if (cp == '\n' || cp == '\r') continue;
        const bfont_glyph_t* g = bfont_get_glyph(cp, px);
        if (!g) continue;
        if (g->alpha && g->w > 0 && g->h > 0) {
            if (pen + g->w + g->left + 4 >= pc->clip_x0 && pen + g->left - 2 < pc->clip_x1) {
                px_draw_mask(pc, pen + g->left, baseline + g->top, g, color, bold, italic);
            }
        }
        pen += (int)(g->advance + (bold ? 1.0f : 0.0f) + 0.5f);
        if (pen > pc->clip_x1 + px) break;
    }
}

/* ------------------------------------------------------------------ */
/* images                                                              */
/* ------------------------------------------------------------------ */

static void draw_image_scaled(pctx_t* pc, const bimg_t* img, int dx, int dy, int dw, int dh) {
    if (!img || !img->pixels || dw <= 0 || dh <= 0 || img->w <= 0 || img->h <= 0) return;
    int x0 = dx < pc->clip_x0 ? pc->clip_x0 : dx;
    int y0 = dy < pc->clip_y0 ? pc->clip_y0 : dy;
    int x1 = dx + dw > pc->clip_x1 ? pc->clip_x1 : dx + dw;
    int y1 = dy + dh > pc->clip_y1 ? pc->clip_y1 : dy + dh;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > pc->width) x1 = pc->width;
    if (y1 > pc->height) y1 = pc->height;
    for (int y = y0; y < y1; ++y) {
        int sy = (int)((long long)(y - dy) * img->h / dh);
        if (sy >= img->h) sy = img->h - 1;
        const uint32_t* srow = img->pixels + (size_t)sy * (size_t)img->w;
        for (int x = x0; x < x1; ++x) {
            int sx = (int)((long long)(x - dx) * img->w / dw);
            if (sx >= img->w) sx = img->w - 1;
            uint32_t c = srow[sx];
            uint32_t a = (c >> 24) & 0xFFu;
            if (a == 0) continue;
            px_put(pc, x, y, c);
        }
    }
}

/* ------------------------------------------------------------------ */
/* form controls                                                       */
/* ------------------------------------------------------------------ */

static float display_prefix_width(const char* s, int end_byte, int is_pw, int px, int bold) {
    if (!s) return 0.0f;
    int len = (int)strlen(s);
    if (end_byte > len) end_byte = len;
    float w = 0.0f;
    int i = 0;
    while (i < end_byte) {
        uint32_t cp;
        int n = butf8_decode(s + i, (size_t)(len - i), &cp);
        if (n <= 0) break;
        w += bfont_char_width(is_pw ? (uint32_t)'*' : cp, px, bold);
        i += n;
    }
    return w;
}

static void draw_char_run(pctx_t* pc, int* pen, int baseline, const char* s, size_t len,
                          int is_pw, int px, int bold, int italic, uint32_t color) {
    size_t i = 0;
    while (i < len) {
        uint32_t cp;
        int n = butf8_decode(s + i, len - i, &cp);
        if (n <= 0) break;
        i += (size_t)n;
        if (cp == '\n' || cp == '\r') continue;
        uint32_t draw_cp = is_pw ? (uint32_t)'*' : cp;
        const bfont_glyph_t* g = bfont_get_glyph(draw_cp, px);
        if (!g) continue;
        if (g->alpha && g->w > 0 && g->h > 0) {
            px_draw_mask(pc, *pen + g->left, baseline + g->top, g, color, bold, italic);
        }
        *pen += (int)(g->advance + (bold ? 1.0f : 0.0f) + 0.5f);
    }
}

static void paint_control(pctx_t* pc, const blayout_box_t* box, int sx, int sy, int sw, int sh, float dyf) {
    bnode_t* node = box->node;
    int type = bform_control_type(node);
    if (type == BENGINE_CTRL_NONE || type == BENGINE_CTRL_HIDDEN) return;
    bstyle_t* st = box->style;
    int px = bfont_px_size(st->font_size);
    int bold = st->font_weight >= 600;
    int italic = 0;
    float asc, des, lh;
    bfont_metrics(px, &asc, &des, &lh);
    bform_state_t* state = bform_ensure_state(pc->doc, node);
    bform_state_t* peek = bform_peek_state(node);
    if (!state) state = peek;

    if (type == BENGINE_CTRL_CHECKBOX || type == BENGINE_CTRL_RADIO) {
        int bx = sx, by = sy, bw = sw, bh = sh;
        if (bw <= 0 || bh <= 0) return;
        int checked = state ? state->checked : 0;
        uint32_t ink = 0xFF333333u;
        if (type == BENGINE_CTRL_CHECKBOX) {
            px_fill_rect(pc, bx, by, bw, bh, 0xFFFFFFFFu);
            px_round_border(pc, bx, by, bw, bh, 0, 1, 1, 1, 1, ink, ink, ink, ink);
            if (checked) {
                /* draw a tick with 2px-thick line segments */
                int w1 = bw, h1 = bh;
                int x0 = bx + w1 / 4, y0 = by + h1 / 2;
                int xm = bx + w1 / 2 - 1, ym = by + h1 * 3 / 4 - 1;
                int x1 = bx + w1 * 4 / 5, y1 = by + h1 / 4;
                for (int t = 0; t <= 20; ++t) {
                    int xa = x0 + (xm - x0) * t / 20;
                    int ya = y0 + (ym - y0) * t / 20;
                    px_fill_rect(pc, xa, ya, 2, 2, 0xFF111111u);
                    int xb = xm + (x1 - xm) * t / 20;
                    int yb = ym + (y1 - ym) * t / 20;
                    px_fill_rect(pc, xb, yb, 2, 2, 0xFF111111u);
                }
            }
        } else {
            /* radio button: outer circle + dot */
            px_fill_round(pc, bx, by, bw, bh, bw / 2, 0xFFFFFFFFu);
            px_round_border(pc, bx, by, bw, bh, bw / 2, 1, 1, 1, 1, ink, ink, ink, ink);
            if (checked) {
                int r = bw / 4;
                if (r < 1) r = 1;
                int cx = bx + bw / 2, cy = by + bh / 2;
                px_fill_round(pc, cx - r, cy - r, r * 2, r * 2, r, 0xFF111111u);
            }
        }
        return;
    }

    int cx = (int)(box->content_x + 0.5f);
    int cy = (int)(box->content_y + dyf + 0.5f);
    int cw = (int)(box->content_w + 0.5f);
    int chh = (int)(box->content_h + 0.5f);
    if (cw <= 0) return;
    int save_x0 = pc->clip_x0, save_y0 = pc->clip_y0, save_x1 = pc->clip_x1, save_y1 = pc->clip_y1;
    if (cx > pc->clip_x0) pc->clip_x0 = cx;
    if (cy > pc->clip_y0) pc->clip_y0 = cy;
    if (cx + cw < pc->clip_x1) pc->clip_x1 = cx + cw;
    if (cy + chh < pc->clip_y1) pc->clip_y1 = cy + chh;

    if (type == BENGINE_CTRL_SUBMIT || type == BENGINE_CTRL_RESET || type == BENGINE_CTRL_BUTTON ||
        type == BENGINE_CTRL_BUTTON_ELEM) {
        char label[256];
        bform_label(node, label, sizeof(label));
        int tw = (int)(bfont_text_width(label, strlen(label), px, bold) + 0.5f);
        int tx = cx + (cw - tw) / 2;
        if (tx < cx) tx = cx;
        int lineh = (int)(asc + des + 0.5f);
        int ty = cy + (chh - lineh) / 2;
        if (ty < cy) ty = cy;
        draw_text_clipped(pc, tx, ty + (int)(asc + 0.5f), label, strlen(label), px, bold, italic, st->color);
        pc->clip_x0 = save_x0; pc->clip_y0 = save_y0; pc->clip_x1 = save_x1; pc->clip_y1 = save_y1;
        return;
    }
    if (type == BENGINE_CTRL_IMAGE) {
        const char* alt = bdom_get_attr(node, "alt");
        if (alt && alt[0]) draw_text_clipped(pc, cx, cy + (int)(asc + 0.5f), alt, strlen(alt), px, bold, 0, st->color);
        pc->clip_x0 = save_x0; pc->clip_y0 = save_y0; pc->clip_x1 = save_x1; pc->clip_y1 = save_y1;
        return;
    }
    if (type == BENGINE_CTRL_SELECT) {
        char label[256];
        bform_label(node, label, sizeof(label));
        int arrow_w = 14;
        int save_x1b = pc->clip_x1;
        int text_clip = cx + cw - arrow_w;
        if (text_clip < pc->clip_x1) pc->clip_x1 = text_clip;
        if (pc->clip_x0 >= pc->clip_x1) pc->clip_x1 = save_x1b;
        draw_text_clipped(pc, cx, cy + (int)(asc + 0.5f), label, strlen(label), px, bold, 0, st->color);
        pc->clip_x1 = save_x1b;
        /* dropdown arrow in the right padding / content edge */
        int ax = cx + cw - arrow_w / 2 - 1;
        if (ax + 7 < save_x1) {
            int ay = cy + chh / 2 - 1;
            uint32_t ac = 0xFF444444u;
            for (int r = 0; r < 4; ++r) px_fill_rect(pc, ax - r + 1, ay + r, r * 2 + 1, 1, ac);
        }
        pc->clip_x0 = save_x0; pc->clip_y0 = save_y0; pc->clip_x1 = save_x1; pc->clip_y1 = save_y1;
        return;
    }
    if (type == BENGINE_CTRL_TEXTAREA) {
        const char* val = (state && state->value) ? state->value : "";
        int focused = bform_control_focused(node);
        int lineh = (int)(st->line_height + 0.5f);
        if (lineh < px) lineh = px + 2;
        if (!val[0] && !focused) {
            const char* ph = bform_placeholder(node);
            if (ph[0]) draw_text_clipped(pc, cx, cy + (int)(asc + 0.5f), ph, strlen(ph), px, bold, 0, 0xFF888888u);
        } else {
            int y = cy;
            const char* line = val;
            while (y < cy + chh) {
                const char* nl = strchr(line, '\n');
                size_t len = nl ? (size_t)(nl - line) : strlen(line);
                draw_text_clipped(pc, cx, y + (int)(asc + 0.5f), line, len, px, bold, 0, st->color);
                if (!nl) break;
                line = nl + 1;
                y += lineh;
            }
        }
        if (focused) {
            int caret = state ? state->caret : (int)strlen(val);
            int len = (int)strlen(val);
            if (caret < 0) caret = 0;
            if (caret > len) caret = len;
            int line_idx = 0, line_start = 0;
            for (int i = 0; i < caret; ++i) {
                if (val[i] == '\n') { line_idx++; line_start = i + 1; }
            }
            float xoff = display_prefix_width(val + line_start, caret - line_start, 0, px, bold);
            int kx = cx + (int)(xoff + 0.5f);
            int ky = cy + line_idx * lineh;
            px_fill_rect(pc, kx, ky, 1, lineh, st->color);
        }
        pc->clip_x0 = save_x0; pc->clip_y0 = save_y0; pc->clip_x1 = save_x1; pc->clip_y1 = save_y1;
        return;
    }

    /* single-line text-like input */
    {
        const char* val = (state && state->value) ? state->value : "";
        const char* ph = bform_placeholder(node);
        int focused = bform_control_focused(node);
        int is_pw = (type == BENGINE_CTRL_PASSWORD);
        int len = (int)strlen(val);
        int caret = state ? state->caret : len;
        if (caret < 0) caret = 0;
        if (caret > len) caret = len;
        int anchor = state ? state->anchor : caret;
        if (anchor < 0) anchor = 0;
        if (anchor > len) anchor = len;
        float caret_x = display_prefix_width(val, caret, is_pw, px, bold);
        float sel_a = display_prefix_width(val, anchor < caret ? anchor : caret, is_pw, px, bold);
        float sel_b = display_prefix_width(val, anchor < caret ? caret : anchor, is_pw, px, bold);
        float scroll = 0.0f;
        if (focused && caret_x > (float)cw - 2.0f) scroll = caret_x - (float)cw + 2.0f;
        int baseline = cy + (int)(asc + 0.5f);
        if (cy + chh > cy) {
            /* vertically center when content height exceeds the font */
            if (chh > (int)(asc + des)) baseline = cy + (chh - (int)(asc + des)) / 2 + (int)(asc + 0.5f);
        }
        if (len == 0) {
            if (ph[0]) draw_text_clipped(pc, cx, baseline, ph, strlen(ph), px, bold, 0, 0xFF888888u);
        } else {
            /* clip region: allow scrolling by shifting draw origin manually */
            int old_x0 = pc->clip_x0, old_x1 = pc->clip_x1;
            if (focused && anchor != caret) {
                int hx0 = cx + (int)(sel_a - scroll + 0.5f);
                int hx1 = cx + (int)(sel_b - scroll + 0.5f);
                if (hx1 > hx0) px_fill_rect(pc, hx0, cy, hx1 - hx0, chh, 0xFFB5D5FFu);
            }
            int pen = cx - (int)(scroll + 0.5f);
            draw_char_run(pc, &pen, baseline, val, (size_t)len, is_pw, px, bold, italic, st->color);
            pc->clip_x0 = old_x0; pc->clip_x1 = old_x1;
        }
        if (focused) {
            int kx = cx + (int)(caret_x - scroll + 0.5f);
            px_fill_rect(pc, kx, cy, 1, chh, 0xFF000000u);
        }
    }
    pc->clip_x0 = save_x0; pc->clip_y0 = save_y0; pc->clip_x1 = save_x1; pc->clip_y1 = save_y1;
}

/* ------------------------------------------------------------------ */
/* box painting                                                        */
/* ------------------------------------------------------------------ */

static void paint_frag(pctx_t* pc, const blat_frag_t* fr, float dyf) {
    if (!fr->src || fr->len == 0) return;
    int px = bfont_px_size(fr->font_size);
    int x = (int)(fr->x + 0.5f);
    int baseline = (int)(fr->baseline + dyf + 0.5f);
    if (baseline + px + 2 < pc->clip_y0 || baseline - px - 2 > pc->clip_y1) return;
    if (x > pc->clip_x1 || x + (int)fr->width + 2 < pc->clip_x0) return;
    int pen = x;
    const char* s = fr->src + fr->start;
    size_t len = fr->len, i = 0;
    while (i < len) {
        uint32_t cp;
        int n = butf8_decode(s + i, len - i, &cp);
        if (n <= 0) break;
        i += (size_t)n;
        if (cp == '\n' || cp == '\r') continue;
        const bfont_glyph_t* g = bfont_get_glyph(cp, px);
        if (!g) continue;
        if (g->alpha && g->w > 0 && g->h > 0) {
            px_draw_mask(pc, pen + g->left, baseline + g->top, g, fr->color, fr->bold, fr->italic);
        }
        pen += (int)(g->advance + (fr->bold ? 1.0f : 0.0f) + 0.5f);
    }
    if (fr->decoration) {
        int w = (int)(fr->width + 0.5f);
        if (fr->decoration & BDEC_UNDERLINE) px_fill_rect(pc, x, baseline + 1, w, 1, fr->color);
        if (fr->decoration & BDEC_LINE_THROUGH) {
            int yy = baseline - (int)(fr->font_size * 0.3f + 0.5f);
            px_fill_rect(pc, x, yy, w, 1, fr->color);
        }
        if (fr->decoration & BDEC_OVERLINE) px_fill_rect(pc, x, baseline - px, w, 1, fr->color);
    }
}

static void paint_box(pctx_t* pc, int idx, int in_fixed) {
    const blayout_t* lay = pc->lay;
    if (idx < 0 || idx >= lay->box_count) return;
    const blayout_box_t* box = &lay->boxes[idx];
    bstyle_t* st = box->style;
    if (!st) return;
    if (st->visibility == 1) return;
    int own_fixed = in_fixed || box->is_fixed;
    float dyf = own_fixed ? 0.0f : -pc->scroll_y;
    int sx = (int)(box->x + 0.5f);
    int sy = (int)(box->y + dyf + 0.5f);
    int sw = (int)(box->w + 0.5f);
    int sh = (int)(box->h + 0.5f);
    int save_x0 = pc->clip_x0, save_y0 = pc->clip_y0, save_x1 = pc->clip_x1, save_y1 = pc->clip_y1;

    int radius = st->border_radius;
    if (sw > 0 && sh > 0) {
        int bl = (int)(box->border[3] + 0.5f), br = (int)(box->border[1] + 0.5f);
        int bt = (int)(box->border[0] + 0.5f), bb = (int)(box->border[2] + 0.5f);
        /* background */
        if (((st->background_color >> 24) & 0xFFu) != 0) {
            if (radius > 0) px_fill_round(pc, sx, sy, sw, sh, radius, st->background_color);
            else px_fill_rect(pc, sx, sy, sw, sh, st->background_color);
        }
        if (st->background_image) {
            const bimg_t* img = bimg_find(pc->doc, st->background_image);
            if (img) {
                int ix = sx + bl + (int)(box->padding[3] + 0.5f);
                int iy = sy + bt + (int)(box->padding[0] + 0.5f);
                int iw = (int)(box->content_w + 0.5f);
                int ih = (int)(box->content_h + 0.5f);
                /* fill the padding/content box without distorting */
                int vx0 = pc->clip_x0, vy0 = pc->clip_y0, vx1 = pc->clip_x1, vy1 = pc->clip_y1;
                if (sx + bl > pc->clip_x0) pc->clip_x0 = sx + bl;
                if (sy + bt > pc->clip_y0) pc->clip_y0 = sy + bt;
                if (sx + sw - br < pc->clip_x1) pc->clip_x1 = sx + sw - br;
                if (sy + sh - bb < pc->clip_y1) pc->clip_y1 = sy + sh - bb;
                draw_image_scaled(pc, img, ix, iy, iw > 0 ? iw : img->w, ih > 0 ? ih : img->h);
                pc->clip_x0 = vx0; pc->clip_y0 = vy0; pc->clip_x1 = vx1; pc->clip_y1 = vy1;
            }
        }
        /* borders */
        if (bl || br || bt || bb) {
            uint32_t cl = st->border_color[3], cr = st->border_color[1], ct = st->border_color[0], cb = st->border_color[2];
            if (bl == 0) cl = 0;
            if (br == 0) cr = 0;
            if (bt == 0) ct = 0;
            if (bb == 0) cb = 0;
            px_round_border(pc, sx, sy, sw, sh, radius, bl, bt, br, bb, cl, ct, cr, cb);
        }
    }
    /* overflow clips descendants/content, not the box's own background and
     * border (which must remain visible for e.g. <input style="overflow:hidden">). */
    if (box->overflow_hidden) {
        int cx0 = sx + (int)(box->border[3] + 0.5f);
        int cy0 = sy + (int)(box->border[0] + 0.5f);
        int cx1 = sx + sw - (int)(box->border[1] + 0.5f);
        int cy1 = sy + sh - (int)(box->border[2] + 0.5f);
        if (cx0 > pc->clip_x0) pc->clip_x0 = cx0;
        if (cy0 > pc->clip_y0) pc->clip_y0 = cy0;
        if (cx1 < pc->clip_x1) pc->clip_x1 = cx1;
        if (cy1 < pc->clip_y1) pc->clip_y1 = cy1;
    }
    if (box->is_control) paint_control(pc, box, sx, sy, sw, sh, dyf);
    /* image element */
    if (box->node && box->node->type == BNODE_ELEMENT && box->node->tag && strcmp(box->node->tag, "img") == 0) {
        const char* src = bdom_get_attr(box->node, "src");
        const bimg_t* img = NULL;
        if (src && src[0]) {
            char abs[BDOM_URL_MAX];
            if (bdom_resolve_url(pc->doc->base_url, src, abs, sizeof(abs)) == 0) img = bimg_find(pc->doc, abs);
        }
        int ix = (int)(box->content_x + 0.5f);
        int iy = (int)(box->content_y + dyf + 0.5f);
        int iw = (int)(box->content_w + 0.5f);
        int ih = (int)(box->content_h + 0.5f);
        if (img) {
            draw_image_scaled(pc, img, ix, iy, iw, ih);
        } else if (iw > 0 && ih > 0) {
            /* placeholder box with optional alt text */
            px_fill_rect(pc, ix, iy, iw, ih, 0xFFF0F0F0u);
            px_round_border(pc, ix, iy, iw, ih, 0, 1, 1, 1, 1, 0xFFBBBBBBu, 0xFFBBBBBBu, 0xFFBBBBBBu, 0xFFBBBBBBu);
            const char* alt = bdom_get_attr(box->node, "alt");
            if (alt && alt[0]) {
                int savx0 = pc->clip_x0, savy0 = pc->clip_y0, savx1 = pc->clip_x1, savy1 = pc->clip_y1;
                if (ix > pc->clip_x0) pc->clip_x0 = ix;
                if (iy > pc->clip_y0) pc->clip_y0 = iy;
                if (ix + iw < pc->clip_x1) pc->clip_x1 = ix + iw;
                if (iy + ih < pc->clip_y1) pc->clip_y1 = iy + ih;
                int fpx = bfont_px_size(st->font_size);
                float a, d, l;
                bfont_metrics(fpx, &a, &d, &l);
                uint32_t tcol = 0xFF666666u;
                draw_text_clipped(pc, ix + 2, iy + (int)(a + 0.5f) + 2, alt, strlen(alt), fpx, 0, 0, tcol);
                pc->clip_x0 = savx0; pc->clip_y0 = savy0; pc->clip_x1 = savx1; pc->clip_y1 = savy1;
            }
        }
    }
    /* text fragments */
    for (int f = box->first_frag; f >= 0; f = lay->frags[f].next) {
        paint_frag(pc, &lay->frags[f], dyf);
    }
    /* child boxes in document order */
    for (int c = box->first_child; c >= 0; c = lay->boxes[c].next_sibling) {
        paint_box(pc, c, own_fixed);
    }
    /* out-of-flow boxes whose containing block is this box */
    for (int a = box->abs_head; a >= 0; a = lay->boxes[a].abs_next) {
        paint_box(pc, a, own_fixed);
    }
    pc->clip_x0 = save_x0;
    pc->clip_y0 = save_y0;
    pc->clip_x1 = save_x1;
    pc->clip_y1 = save_y1;
}

void bpaint_document(bdoc_t* doc, const blayout_t* lay, uint32_t* pixels,
                     int stride, int width, int height, int scroll_y) {
    if (!doc || !lay || !pixels || width <= 0 || height <= 0) return;
    /* canvas background */
    uint32_t bg = 0xFFFFFFFFu;
    if (doc->html && doc->html->style && ((doc->html->style->background_color >> 24) & 0xFFu) != 0) {
        bg = doc->html->style->background_color;
    } else if (doc->body && doc->body->style && ((doc->body->style->background_color >> 24) & 0xFFu) != 0) {
        bg = doc->body->style->background_color;
    }
    uint32_t rgb = bg & 0xFFFFFFu;
    for (int y = 0; y < height; ++y) {
        uint32_t* row = pixels + (size_t)y * (size_t)stride;
        for (int x = 0; x < width; ++x) row[x] = rgb;
    }
    pctx_t pc;
    memset(&pc, 0, sizeof(pc));
    pc.doc = doc;
    pc.lay = lay;
    pc.pixels = pixels;
    pc.width = width;
    pc.height = height;
    pc.stride = stride;
    pc.scroll_y = (float)scroll_y;
    pc.clip_x0 = 0;
    pc.clip_y0 = 0;
    pc.clip_x1 = width;
    pc.clip_y1 = height;
    if (lay->root >= 0) paint_box(&pc, lay->root, 0);
    for (int i = 0; i < lay->fixed_count; ++i) {
        paint_box(&pc, lay->fixed_boxes[i], 1);
    }
}
