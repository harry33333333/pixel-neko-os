/* Display list recording + replay. */
#include "display_list.h"
#include "image_cache.h"
#include "svg.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include <plutovg.h>

#define NEKO_DL_MAX_OPACITY 32

static neko_color color_rgb(uint8_t r, uint8_t g, uint8_t b) { neko_color c = { r, g, b, 255 }; return c; }

static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* ------------------------------------------------------------------ */
/* Arena                                                               */
/* ------------------------------------------------------------------ */

void neko_dl_init(neko_dl *dl)
{
    memset(dl, 0, sizeof(*dl));
}

void neko_dl_reset(neko_dl *dl)
{
    if(!dl) return;
    dl->cmd_count = 0;
    dl->clip_count = 0;
    dl->stop_count = 0;
    dl->text_len = 0;
}

void neko_dl_free(neko_dl *dl)
{
    if(!dl) return;
    free(dl->cmds); free(dl->clips); free(dl->stops); free(dl->texts);
    memset(dl, 0, sizeof(*dl));
}

int neko_dl_add_clip(neko_dl *dl, const neko_clip_chain *chain)
{
    if(!chain || chain->count <= 0) return -1;
    if(dl->clip_count == dl->clip_cap)
    {
        size_t ncap = dl->clip_cap ? dl->clip_cap * 2 : 32;
        neko_clip_chain *nc = (neko_clip_chain *)realloc(dl->clips, ncap * sizeof(*nc));
        if(!nc) return -1;
        dl->clips = nc; dl->clip_cap = ncap;
    }
    dl->clips[dl->clip_count] = *chain;
    return (int)dl->clip_count++;
}

int neko_dl_add_stops(neko_dl *dl, const neko_grad_stop *stops, int count)
{
    if(!stops || count <= 0) return 0;
    if(dl->stop_count + (size_t)count > dl->stop_cap)
    {
        size_t ncap = dl->stop_cap ? dl->stop_cap * 2 : 64;
        while(ncap < dl->stop_count + (size_t)count) ncap *= 2;
        neko_grad_stop *ns = (neko_grad_stop *)realloc(dl->stops, ncap * sizeof(*ns));
        if(!ns) return 0;
        dl->stops = ns; dl->stop_cap = ncap;
    }
    memcpy(dl->stops + dl->stop_count, stops, (size_t)count * sizeof(*stops));
    int first = (int)dl->stop_count;
    dl->stop_count += (size_t)count;
    return first;
}

int neko_dl_add_text(neko_dl *dl, const char *text, size_t len, uint32_t *off)
{
    if(off) *off = (uint32_t)dl->text_len;
    if(!text || len == 0) return 0;
    if(dl->text_len + len + 1 > dl->text_cap)
    {
        size_t ncap = dl->text_cap ? dl->text_cap * 2 : 1024;
        while(ncap < dl->text_len + len + 1) ncap *= 2;
        char *nt = (char *)realloc(dl->texts, ncap);
        if(!nt) return -1;
        dl->texts = nt; dl->text_cap = ncap;
    }
    memcpy(dl->texts + dl->text_len, text, len);
    dl->text_len += len;
    dl->texts[dl->text_len++] = 0;
    return 0;
}

neko_dl_cmd *neko_dl_push(neko_dl *dl, int op, int clip)
{
    if(dl->cmd_count == dl->cmd_cap)
    {
        size_t ncap = dl->cmd_cap ? dl->cmd_cap * 2 : 256;
        neko_dl_cmd *nc = (neko_dl_cmd *)realloc(dl->cmds, ncap * sizeof(*nc));
        if(!nc) return NULL;
        dl->cmds = nc; dl->cmd_cap = ncap;
    }
    neko_dl_cmd *c = &dl->cmds[dl->cmd_count++];
    memset(c, 0, sizeof(*c));
    c->op = op; c->clip = clip;
    return c;
}

/* ------------------------------------------------------------------ */
/* Convenience recorders                                               */
/* ------------------------------------------------------------------ */

void neko_dl_record_fill(neko_dl *dl, int clip, float x, float y, float w, float h,
                         neko_color color, const neko_clip_rect *rounded)
{
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_FILL, clip);
    if(!c) return;
    c->x = x; c->y = y; c->w = w; c->h = h;
    c->u.fill.color = color;
    if(rounded && rounded->rounded)
    {
        c->u.fill.rounded = 1;
        memcpy(c->u.fill.rx, rounded->rx, sizeof(c->u.fill.rx));
        memcpy(c->u.fill.ry, rounded->ry, sizeof(c->u.fill.ry));
    }
}

void neko_dl_record_borders(neko_dl *dl, int clip, float x, float y, float w, float h,
                            const float widths[4], const int styles[4], const neko_color colors[4],
                            const float radii[4])
{
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_BORDERS, clip);
    if(!c) return;
    c->x = x; c->y = y; c->w = w; c->h = h;
    memcpy(c->u.borders.widths, widths, sizeof(c->u.borders.widths));
    memcpy(c->u.borders.styles, styles, sizeof(c->u.borders.styles));
    memcpy(c->u.borders.colors, colors, sizeof(c->u.borders.colors));
    c->u.borders.rounded = 0;
    for(int i = 0; i < 4; i++)
    {
        c->u.borders.radii[i] = radii ? radii[i] : 0;
        if(c->u.borders.radii[i] > 0.01f) c->u.borders.rounded = 1;
    }
}

void neko_dl_record_text(neko_dl *dl, int clip, neko_font *font, float x, float baseline,
                         const char *text, size_t len, neko_color color)
{
    if(!font || !text || len == 0) return;
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_TEXT, clip);
    if(!c) return;
    c->x = x; c->y = baseline; c->w = 0; c->h = 0;
    c->u.text.font = font;
    c->u.text.color = color;
    c->u.text.tx = x; c->u.text.ty = baseline;
    if(neko_dl_add_text(dl, text, len, &c->u.text.text_off) != 0) { dl->cmd_count--; }
    c->u.text.text_len = (uint32_t)len;
}

void neko_dl_record_image(neko_dl *dl, int clip, const void *image, const neko_clip_rect *clip_box,
                          float ox, float oy, float ow, float oh, const neko_clip_rect *border_box,
                          int repeat)
{
    if(!image || !clip_box || !border_box) return;
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_IMAGE, clip);
    if(!c) return;
    c->x = border_box->x; c->y = border_box->y; c->w = border_box->w; c->h = border_box->h;
    c->u.image.image = image;
    c->u.image.ox = ox; c->u.image.oy = oy; c->u.image.ow = ow; c->u.image.oh = oh;
    c->u.image.clip_x = clip_box->x; c->u.image.clip_y = clip_box->y;
    c->u.image.clip_w = clip_box->w; c->u.image.clip_h = clip_box->h;
    c->u.image.repeat = repeat;
    if(border_box->rounded)
    {
        c->u.image.rounded = 1;
        memcpy(c->u.image.rx, border_box->rx, sizeof(c->u.image.rx));
        memcpy(c->u.image.ry, border_box->ry, sizeof(c->u.image.ry));
    }
}

void neko_dl_record_gradient(neko_dl *dl, int clip, int type, const neko_clip_rect *box,
                             float x1, float y1, float x2, float y2, float radius,
                             const neko_grad_stop *stops, int stop_count)
{
    if(!box || !stops || stop_count <= 0) return;
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_GRADIENT, clip);
    if(!c) return;
    c->x = box->x; c->y = box->y; c->w = box->w; c->h = box->h;
    c->u.grad.type = type;
    c->u.grad.x1 = x1; c->u.grad.y1 = y1; c->u.grad.x2 = x2; c->u.grad.y2 = y2; c->u.grad.r = radius;
    c->u.grad.stop_first = neko_dl_add_stops(dl, stops, stop_count);
    c->u.grad.stop_count = stop_count;
    if(box->rounded)
    {
        c->u.grad.rounded = 1;
        memcpy(c->u.grad.rx, box->rx, sizeof(c->u.grad.rx));
        memcpy(c->u.grad.ry, box->ry, sizeof(c->u.grad.ry));
    }
}

void neko_dl_record_svg(neko_dl *dl, int clip, const void *svg, float x, float y, float w, float h,
                        neko_color current_color, int has_fill, neko_color fill)
{
    if(!svg) return;
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_SVG, clip);
    if(!c) return;
    c->x = x; c->y = y; c->w = w; c->h = h;
    c->u.svg.svg = svg;
    c->u.svg.color = current_color;
    c->u.svg.has_fill = has_fill;
    c->u.svg.fill = fill;
}

void neko_dl_record_shadow(neko_dl *dl, int clip, const neko_clip_rect *box, float dx, float dy,
                           float blur, float spread, neko_color color, int inset)
{
    if(!box) return;
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_SHADOW, clip);
    if(!c) return;
    c->x = box->x; c->y = box->y; c->w = box->w; c->h = box->h;
    c->u.shadow.bx = box->x; c->u.shadow.by = box->y; c->u.shadow.bw = box->w; c->u.shadow.bh = box->h;
    c->u.shadow.color = color;
    c->u.shadow.dx = dx; c->u.shadow.dy = dy; c->u.shadow.blur = blur; c->u.shadow.spread = spread;
    c->u.shadow.inset = inset;
    if(box->rounded)
    {
        c->u.shadow.rounded = 1;
        memcpy(c->u.shadow.rx, box->rx, sizeof(c->u.shadow.rx));
        memcpy(c->u.shadow.ry, box->ry, sizeof(c->u.shadow.ry));
    }
}

void neko_dl_record_push_transform(neko_dl *dl, int clip, const float m[6])
{
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_PUSH_TRANSFORM, clip);
    if(!c) return;
    memcpy(&c->u.xform.a, m, 6 * sizeof(float));
}

void neko_dl_record_pop_transform(neko_dl *dl, int clip)
{
    neko_dl_push(dl, NEKO_DL_POP_TRANSFORM, clip);
}

void neko_dl_record_push_opacity(neko_dl *dl, int clip, float opacity)
{
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_PUSH_OPACITY, clip);
    if(c) c->u.opacity.opacity = opacity;
}

void neko_dl_record_pop_opacity(neko_dl *dl, int clip)
{
    neko_dl_push(dl, NEKO_DL_POP_OPACITY, clip);
}

void neko_dl_record_marker(neko_dl *dl, int clip, int kind, float x, float y, float w, float h,
                           neko_color color, neko_font *font, const char *text, size_t len,
                           const void *image, float ix, float iy, float iw, float ih)
{
    neko_dl_cmd *c = neko_dl_push(dl, NEKO_DL_MARKER, clip);
    if(!c) return;
    c->x = x; c->y = y; c->w = w; c->h = h;
    c->u.marker.kind = kind;
    c->u.marker.font = font;
    c->u.marker.color = color;
    c->u.marker.image = image;
    c->u.marker.ix = ix; c->u.marker.iy = iy; c->u.marker.iw = iw; c->u.marker.ih = ih;
    if(text && len) { neko_dl_add_text(dl, text, len, &c->u.marker.text_off); c->u.marker.text_len = (uint32_t)len; }
}

/* ------------------------------------------------------------------ */
/* Replay                                                              */
/* ------------------------------------------------------------------ */

static void set_color(plutovg_canvas_t *cv, neko_color c, float opacity)
{
    float a = (float)c.a / 255.0f * opacity;
    plutovg_canvas_set_rgba(cv, (float)c.r / 255.0f, (float)c.g / 255.0f, (float)c.b / 255.0f, a);
}

/* Build a rounded rectangle path on the canvas. radii order TL, TR, BR, BL
 * (rx[i]/ry[i] may be NULL/zero). */
static void build_round_rect(plutovg_canvas_t *cv, float x, float y, float w, float h,
                             const float rx[4], const float ry[4], int rounded)
{
    plutovg_canvas_new_path(cv);
    if(w <= 0 || h <= 0) return;
    if(!rounded || !rx || !ry)
    {
        plutovg_canvas_rect(cv, x, y, w, h);
        return;
    }
    float r[4], s[4];
    for(int i = 0; i < 4; i++)
    {
        r[i] = rx[i] > 0 ? rx[i] : 0;
        s[i] = ry[i] > 0 ? ry[i] : 0;
        if(r[i] > w * 0.5f) r[i] = w * 0.5f;
        if(s[i] > h * 0.5f) s[i] = h * 0.5f;
    }
    if((r[0] + r[1]) > w) { float f = w / (r[0] + r[1]); for(int i = 0; i < 4; i++) r[i] *= f; }
    if((r[2] + r[3]) > w) { float f = w / (r[2] + r[3]); for(int i = 0; i < 4; i++) r[i] *= f; }
    if((s[0] + s[3]) > h) { float f = h / (s[0] + s[3]); for(int i = 0; i < 4; i++) s[i] *= f; }
    if((s[1] + s[2]) > h) { float f = h / (s[1] + s[2]); for(int i = 0; i < 4; i++) s[i] *= f; }
    const float k = 0.5522847498f;
    plutovg_canvas_move_to(cv, x + r[0], y);
    plutovg_canvas_line_to(cv, x + w - r[1], y);
    if(r[1] > 0 || s[1] > 0)
        plutovg_canvas_cubic_to(cv, x + w - r[1] + k * r[1], y, x + w, y + s[1] - k * s[1], x + w, y + s[1]);
    plutovg_canvas_line_to(cv, x + w, y + h - s[2]);
    if(r[2] > 0 || s[2] > 0)
        plutovg_canvas_cubic_to(cv, x + w, y + h - s[2] + k * s[2], x + w - r[2] + k * r[2], y + h, x + w - r[2], y + h);
    plutovg_canvas_line_to(cv, x + r[3], y + h);
    if(r[3] > 0 || s[3] > 0)
        plutovg_canvas_cubic_to(cv, x + r[3] - k * r[3], y + h, x, y + h - s[3] + k * s[3], x, y + h - s[3]);
    plutovg_canvas_line_to(cv, x, y + s[0]);
    if(r[0] > 0 || s[0] > 0)
        plutovg_canvas_cubic_to(cv, x, y + s[0] - k * s[0], x + r[0] - k * r[0], y, x + r[0], y);
    plutovg_canvas_close_path(cv);
}

static void apply_clip_chain(plutovg_canvas_t *cv, const neko_clip_chain *chain)
{
    if(!chain) return;
    for(int i = 0; i < chain->count; i++)
    {
        const neko_clip_rect *r = &chain->rects[i];
        if(r->w <= 0 || r->h <= 0) { plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, 0, 0, 0, 0); plutovg_canvas_clip(cv); return; }
        build_round_rect(cv, r->x, r->y, r->w, r->h, r->rx, r->ry, r->rounded);
        plutovg_canvas_clip(cv);
    }
}

/* Map a CSS rectangle through the current canvas matrix to a device-space
 * bounding box. */
static void map_rect_device(const plutovg_matrix_t *m, float x, float y, float w, float h,
                            float *x0, float *y0, float *x1, float *y1)
{
    plutovg_point_t pts[4] = {
        { x, y }, { x + w, y }, { x + w, y + h }, { x, y + h }
    };
    float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
    for(int i = 0; i < 4; i++)
    {
        plutovg_point_t p;
        plutovg_matrix_map_point(m, &pts[i], &p);
        if(p.x < minx) minx = p.x;
        if(p.y < miny) miny = p.y;
        if(p.x > maxx) maxx = p.x;
        if(p.y > maxy) maxy = p.y;
    }
    *x0 = minx; *y0 = miny; *x1 = maxx; *y1 = maxy;
}

/* Compute device clip rectangle for a command: dirty clip ∩ clip chain bbox. */
static void device_clip_for(const neko_dl *dl, const neko_dl_cmd *cmd, const neko_dl_target *t,
                            const plutovg_matrix_t *m, int *cx0, int *cy0, int *cx1, int *cy1)
{
    int x0 = 0, y0 = 0, x1 = t->width, y1 = t->height;
    if(t->has_clip)
    {
        if(t->clip_x > x0) x0 = t->clip_x;
        if(t->clip_y > y0) y0 = t->clip_y;
        if(t->clip_x + t->clip_w < x1) x1 = t->clip_x + t->clip_w;
        if(t->clip_y + t->clip_h < y1) y1 = t->clip_y + t->clip_h;
    }
    if(cmd->clip >= 0 && (size_t)cmd->clip < dl->clip_count)
    {
        const neko_clip_chain *chain = &dl->clips[cmd->clip];
        for(int i = 0; i < chain->count; i++)
        {
            const neko_clip_rect *r = &chain->rects[i];
            float bx0, by0, bx1, by1;
            map_rect_device(m, r->x, r->y, r->w, r->h, &bx0, &by0, &bx1, &by1);
            int ix0 = (int)floorf(bx0), iy0 = (int)floorf(by0);
            int ix1 = (int)ceilf(bx1), iy1 = (int)ceilf(by1);
            if(ix0 > x0) x0 = ix0;
            if(iy0 > y0) y0 = iy0;
            if(ix1 < x1) x1 = ix1;
            if(iy1 < y1) y1 = iy1;
        }
    }
    *cx0 = x0; *cy0 = y0; *cx1 = x1; *cy1 = y1;
}

static void replay_text(plutovg_canvas_t *cv, const neko_dl *dl, const neko_dl_cmd *cmd,
                        const neko_dl_target *t, float group_opacity)
{
    if(cmd->u.text.text_len == 0 || !cmd->u.text.font || !dl->texts) return;
    const char *text = dl->texts + cmd->u.text.text_off;
    plutovg_matrix_t m;
    plutovg_canvas_get_matrix(cv, &m);
    int cx0, cy0, cx1, cy1;
    device_clip_for(dl, cmd, t, &m, &cx0, &cy0, &cx1, &cy1);
    if(cx1 <= cx0 || cy1 <= cy0) return;
    float dx, dy;
    plutovg_matrix_map(&m, cmd->u.text.tx, cmd->u.text.ty, &dx, &dy);
    float sx = sqrtf(m.a * m.a + m.b * m.b);
    if(sx <= 0) sx = t->device_scale;
    neko_font_color col = { cmd->u.text.color.r, cmd->u.text.color.g, cmd->u.text.color.b, cmd->u.text.color.a };
    neko_font_draw(t->fonts, cmd->u.text.font, text, cmd->u.text.text_len, dx, dy, sx, col, group_opacity,
                   t->pixels, t->stride, t->width, t->height, cx0, cy0, cx1, cy1);
}

static void replay_image(plutovg_canvas_t *cv, const neko_dl *dl, const neko_dl_cmd *cmd,
                         const neko_dl_target *t, float group_opacity)
{
    plutovg_matrix_t m;
    plutovg_canvas_get_matrix(cv, &m);
    int cx0, cy0, cx1, cy1;
    device_clip_for(dl, cmd, t, &m, &cx0, &cy0, &cx1, &cy1);
    /* image box clip (border box) & background clip box */
    float bx0, by0, bx1, by1, qx0, qy0, qx1, qy1;
    map_rect_device(&m, cmd->x, cmd->y, cmd->w, cmd->h, &bx0, &by0, &bx1, &by1);
    map_rect_device(&m, cmd->u.image.clip_x, cmd->u.image.clip_y, cmd->u.image.clip_w, cmd->u.image.clip_h, &qx0, &qy0, &qx1, &qy1);
    if((int)floorf(bx0) > cx0) cx0 = (int)floorf(bx0);
    if((int)floorf(by0) > cy0) cy0 = (int)floorf(by0);
    if((int)ceilf(bx1) < cx1) cx1 = (int)ceilf(bx1);
    if((int)ceilf(by1) < cy1) cy1 = (int)ceilf(by1);
    if((int)floorf(qx0) > cx0) cx0 = (int)floorf(qx0);
    if((int)floorf(qy0) > cy0) cy0 = (int)floorf(qy0);
    if((int)ceilf(qx1) < cx1) cx1 = (int)ceilf(qx1);
    if((int)ceilf(qy1) < cy1) cy1 = (int)ceilf(qy1);
    if(cx1 <= cx0 || cy1 <= cy0) return;

    float ox, oy, ox2, oy2;
    float tx0, ty0, tx1, ty1;
    map_rect_device(&m, cmd->u.image.ox, cmd->u.image.oy, cmd->u.image.ow, cmd->u.image.oh, &tx0, &ty0, &tx1, &ty1);
    ox = tx0; oy = ty0; ox2 = tx1; oy2 = ty1;
    float tw = ox2 - ox, th = oy2 - oy;
    if(tw <= 0.2f || th <= 0.2f) return;

    int rep = cmd->u.image.repeat;
    int tiles_x = (rep & NEKO_REPEAT_X) ? 1 : 0;
    int tiles_y = (rep & NEKO_REPEAT_Y) ? 1 : 0;
    if(!tiles_x && !tiles_y)
    {
        neko_image_draw((neko_image *)cmd->u.image.image, t->pixels, t->stride, t->width, t->height,
                        ox, oy, tw, th, group_opacity, cx0, cy0, cx1, cy1);
        return;
    }
    double start_x = ox, start_y = oy;
    if(tiles_x)
    {
        /* find first tile whose right edge is > cx0 */
        double d = (start_x - (double)cx0);
        if(d > 0) start_x -= ceil(d / tw) * tw;
        else if(start_x + tw <= cx0) start_x += floor((cx0 - start_x) / tw) * tw;
    }
    if(tiles_y)
    {
        double d = (start_y - (double)cy0);
        if(d > 0) start_y -= ceil(d / th) * th;
        else if(start_y + th <= cy0) start_y += floor((cy0 - start_y) / th) * th;
    }
    int max_tiles = 4096;
    for(double y = start_y; y < cy1 && max_tiles > 0; y += (tiles_y ? th : (double)(cy1 - cy0 + 1)))
    {
        for(double x = start_x; x < cx1 && max_tiles > 0; x += (tiles_x ? tw : (double)(cx1 - cx0 + 1)))
        {
            if(x + tw > cx0 && y + th > cy0)
            {
                neko_image_draw((neko_image *)cmd->u.image.image, t->pixels, t->stride, t->width, t->height,
                                (float)x, (float)y, tw, th, group_opacity, cx0, cy0, cx1, cy1);
                max_tiles--;
            }
            if(!tiles_x) break;
        }
        if(!tiles_y) break;
    }
}

static void replay_borders(plutovg_canvas_t *cv, const neko_dl *dl, const neko_dl_cmd *cmd, float group_opacity)
{
    const float *wd = cmd->u.borders.widths;
    int any = 0;
    for(int i = 0; i < 4; i++) if(wd[i] > 0.01f && cmd->u.borders.styles[i] != 0) any = 1;
    if(!any) return;
    float x = cmd->x, y = cmd->y, w = cmd->w, h = cmd->h;
    if(w <= 0 || h <= 0) return;

    float radii[4], rx[4], ry[4];
    for(int i = 0; i < 4; i++) { radii[i] = cmd->u.borders.radii[i]; rx[i] = ry[i] = radii[i]; }

    if(cmd->u.borders.rounded)
    {
        /* ring clip: outer rounded rect minus inner rounded rect (even-odd) */
        plutovg_canvas_save(cv);
        plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_EVEN_ODD);
        build_round_rect(cv, x, y, w, h, rx, ry, 1);
        float ix = x + wd[3], iy = y + wd[0], iw = w - wd[3] - wd[1], ih = h - wd[0] - wd[2];
        if(iw > 0 && ih > 0)
        {
            float irx[4], iry[4];
            for(int i = 0; i < 4; i++)
            {
                float v = radii[i] - (i == 0 || i == 3 ? wd[3] : wd[1]);
                if(v < 0) v = 0;
                irx[i] = iry[i] = v;
            }
            /* append second rounded rect to the same path */
            const float k = 0.5522847498f;
            plutovg_canvas_move_to(cv, ix + irx[0], iy);
            plutovg_canvas_line_to(cv, ix + iw - irx[1], iy);
            if(irx[1] > 0) plutovg_canvas_cubic_to(cv, ix + iw - irx[1] + k * irx[1], iy, ix + iw, iy + iry[1] - k * iry[1], ix + iw, iy + iry[1]);
            plutovg_canvas_line_to(cv, ix + iw, iy + ih - iry[2]);
            if(irx[2] > 0) plutovg_canvas_cubic_to(cv, ix + iw, iy + ih - iry[2] + k * iry[2], ix + iw - irx[2] + k * irx[2], iy + ih, ix + iw - irx[2], iy + ih);
            plutovg_canvas_line_to(cv, ix + irx[3], iy + ih);
            if(irx[3] > 0) plutovg_canvas_cubic_to(cv, ix + irx[3] - k * irx[3], iy + ih, ix, iy + ih - iry[3] + k * iry[3], ix, iy + ih - iry[3]);
            plutovg_canvas_line_to(cv, ix, iy + iry[0]);
            if(irx[0] > 0) plutovg_canvas_cubic_to(cv, ix, iy + iry[0] - k * iry[0], ix + irx[0] - k * irx[0], iy, ix + irx[0], iy);
            plutovg_canvas_close_path(cv);
        }
        plutovg_canvas_clip(cv);
        plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO);
        set_color(cv, cmd->u.borders.colors[0], group_opacity);
        plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, x, y, w, wd[0]); plutovg_canvas_fill(cv);
        set_color(cv, cmd->u.borders.colors[1], group_opacity);
        plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, x + w - wd[1], y, wd[1], h); plutovg_canvas_fill(cv);
        set_color(cv, cmd->u.borders.colors[2], group_opacity);
        plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, x, y + h - wd[2], w, wd[2]); plutovg_canvas_fill(cv);
        set_color(cv, cmd->u.borders.colors[3], group_opacity);
        plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, x, y, wd[3], h); plutovg_canvas_fill(cv);
        plutovg_canvas_restore(cv);
        return;
    }

    /* plain borders: 4 rectangles, corners split by draw order */
    if(wd[0] > 0.01f && cmd->u.borders.styles[0] != 0)
    {
        set_color(cv, cmd->u.borders.colors[0], group_opacity);
        plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, x, y, w, wd[0]); plutovg_canvas_fill(cv);
    }
    if(wd[1] > 0.01f && cmd->u.borders.styles[1] != 0)
    {
        set_color(cv, cmd->u.borders.colors[1], group_opacity);
        plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, x + w - wd[1], y + wd[0], wd[1], h - wd[0] - wd[2]); plutovg_canvas_fill(cv);
    }
    if(wd[2] > 0.01f && cmd->u.borders.styles[2] != 0)
    {
        set_color(cv, cmd->u.borders.colors[2], group_opacity);
        plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, x, y + h - wd[2], w, wd[2]); plutovg_canvas_fill(cv);
    }
    if(wd[3] > 0.01f && cmd->u.borders.styles[3] != 0)
    {
        set_color(cv, cmd->u.borders.colors[3], group_opacity);
        plutovg_canvas_new_path(cv); plutovg_canvas_rect(cv, x, y + wd[0], wd[3], h - wd[0] - wd[2]); plutovg_canvas_fill(cv);
    }
}

static void replay_shadow(plutovg_canvas_t *cv, const neko_dl_cmd *cmd, float group_opacity)
{
    const float bx = cmd->u.shadow.bx, by = cmd->u.shadow.by, bw = cmd->u.shadow.bw, bh = cmd->u.shadow.bh;
    const float dx = cmd->u.shadow.dx, dy = cmd->u.shadow.dy, blur = cmd->u.shadow.blur, spread = cmd->u.shadow.spread;
    neko_color c = cmd->u.shadow.color;
    if(bw <= 0 || bh <= 0) return;
    if(cmd->u.shadow.inset)
    {
        /* approximate inset shadow with a top/left inner band */
        float ot = blur + spread;
        neko_color ca = c; ca.a = (uint8_t)(c.a * 0.35f);
        plutovg_canvas_save(cv);
        build_round_rect(cv, bx, by, bw, bh, cmd->u.shadow.rx, cmd->u.shadow.ry, cmd->u.shadow.rounded);
        plutovg_canvas_clip(cv);
        set_color(cv, ca, group_opacity);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_rect(cv, bx, by, bw, ot + (dy > 0 ? dy : 0));
        plutovg_canvas_fill(cv);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_rect(cv, bx, by, ot + (dx > 0 ? dx : 0), bh);
        plutovg_canvas_fill(cv);
        plutovg_canvas_restore(cv);
        return;
    }
    float sx = bx + dx - spread, sy = by + dy - spread, sw = bw + 2 * spread, sh = bh + 2 * spread;
    if(sw <= 0 || sh <= 0) return;
    float rx[4], ry[4];
    for(int i = 0; i < 4; i++)
    {
        rx[i] = cmd->u.shadow.rounded ? cmd->u.shadow.rx[i] + spread * 0.5f : 0;
        ry[i] = cmd->u.shadow.rounded ? cmd->u.shadow.ry[i] + spread * 0.5f : 0;
        if(rx[i] < 0) rx[i] = 0;
        if(ry[i] < 0) ry[i] = 0;
    }
    int layers = blur > 0.5f ? 4 : 1;
    plutovg_canvas_save(cv);
    /* keep the shadow outside the element box: even-odd clip is too costly,
     * so these translucent layers are simply painted below the element. */
    neko_color ca = c; ca.a = (uint8_t)(c.a * (blur > 0.5f ? 0.22f : 0.9f));
    for(int i = 0; i < layers; i++)
    {
        float grow = blur * (float)i / (float)layers * 0.6f;
        set_color(cv, ca, group_opacity);
        build_round_rect(cv, sx - grow, sy - grow, sw + 2 * grow, sh + 2 * grow, rx, ry, cmd->u.shadow.rounded);
        plutovg_canvas_fill(cv);
    }
    plutovg_canvas_restore(cv);
}

static void replay_svg(plutovg_canvas_t *cv, const neko_dl *dl, const neko_dl_cmd *cmd,
                       const neko_dl_target *t, float group_opacity)
{
    plutovg_matrix_t m;
    plutovg_canvas_get_matrix(cv, &m);
    int cx0, cy0, cx1, cy1;
    device_clip_for(dl, cmd, t, &m, &cx0, &cy0, &cx1, &cy1);
    if(cx1 <= cx0 || cy1 <= cy0) return;
    float x0, y0, x1, y1;
    map_rect_device(&m, cmd->x, cmd->y, cmd->w, cmd->h, &x0, &y0, &x1, &y1);
    int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0);
    int iw = (int)ceilf(x1) - ix0, ih = (int)ceilf(y1) - iy0;
    if(iw <= 0 || ih <= 0 || iw > 2048 || ih > 2048) return;
    char fill[32];
    const char *fill_ptr = NULL;
    if(cmd->u.svg.has_fill)
    {
        snprintf(fill, sizeof(fill), "#%02x%02x%02x", cmd->u.svg.fill.r, cmd->u.svg.fill.g, cmd->u.svg.fill.b);
        fill_ptr = fill;
    }
    uint32_t cur = ((uint32_t)cmd->u.svg.color.a << 24) | ((uint32_t)cmd->u.svg.color.r << 16) |
                   ((uint32_t)cmd->u.svg.color.g << 8) | cmd->u.svg.color.b;
    uint32_t *raster = NULL;
    if(neko_svg_render((neko_svg *)cmd->u.svg.svg, iw, ih, cur, fill_ptr, &raster) == 0 && raster)
    {
        neko_argb_blit(raster, iw, ih, t->pixels, t->stride, t->width, t->height,
                       (float)ix0, (float)iy0, (float)iw, (float)ih, group_opacity, cx0, cy0, cx1, cy1);
        free(raster);
    }
}

static void replay_marker(plutovg_canvas_t *cv, const neko_dl *dl, const neko_dl_cmd *cmd,
                          const neko_dl_target *t, float group_opacity)
{
    float x = cmd->x, y = cmd->y, w = cmd->w, h = cmd->h;
    neko_color col = cmd->u.marker.color;
    switch(cmd->u.marker.kind)
    {
    case NEKO_MARKER_DISC:
        set_color(cv, col, group_opacity);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_circle(cv, x + w * 0.5f, y + h * 0.5f, w < h ? w * 0.35f : h * 0.35f);
        plutovg_canvas_fill(cv);
        break;
    case NEKO_MARKER_CIRCLE:
        set_color(cv, col, group_opacity);
        plutovg_canvas_set_line_width(cv, 1.0f);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_circle(cv, x + w * 0.5f, y + h * 0.5f, (w < h ? w : h) * 0.35f);
        plutovg_canvas_stroke(cv);
        break;
    case NEKO_MARKER_SQUARE:
    case NEKO_MARKER_CHECK:
    {
        neko_color c2 = (cmd->u.marker.kind == NEKO_MARKER_CHECK) ? color_rgb(255, 255, 255) : col;
        if(cmd->u.marker.kind == NEKO_MARKER_CHECK)
        {
            set_color(cv, (neko_color){ 60, 120, 220, 255 }, group_opacity);
            plutovg_canvas_new_path(cv);
            plutovg_canvas_round_rect(cv, x, y, w, h, 2, 2);
            plutovg_canvas_fill(cv);
        }
        set_color(cv, c2, group_opacity);
        plutovg_canvas_set_line_width(cv, 2.0f);
        plutovg_canvas_set_line_cap(cv, PLUTOVG_LINE_CAP_ROUND);
        plutovg_canvas_set_line_join(cv, PLUTOVG_LINE_JOIN_ROUND);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_move_to(cv, x + w * 0.22f, y + h * 0.52f);
        plutovg_canvas_line_to(cv, x + w * 0.42f, y + h * 0.72f);
        plutovg_canvas_line_to(cv, x + w * 0.78f, y + h * 0.28f);
        plutovg_canvas_stroke(cv);
        break;
    }
    case NEKO_MARKER_COMBO:
    {
        set_color(cv, col, group_opacity);
        plutovg_canvas_set_line_width(cv, 1.6f);
        plutovg_canvas_set_line_cap(cv, PLUTOVG_LINE_CAP_ROUND);
        plutovg_canvas_set_line_join(cv, PLUTOVG_LINE_JOIN_ROUND);
        plutovg_canvas_new_path(cv);
        float cx = x + w * 0.5f, cy = y + h * 0.5f;
        float s = (w < h ? w : h) * 0.22f;
        plutovg_canvas_move_to(cv, cx - s, cy - s * 0.5f);
        plutovg_canvas_line_to(cv, cx, cy + s * 0.6f);
        plutovg_canvas_line_to(cv, cx + s, cy - s * 0.5f);
        plutovg_canvas_stroke(cv);
        break;
    }
    case NEKO_MARKER_IMAGE:
        if(cmd->u.marker.image)
        {
            plutovg_matrix_t m;
            plutovg_canvas_get_matrix(cv, &m);
            int cx0, cy0, cx1, cy1;
            device_clip_for(dl, cmd, t, &m, &cx0, &cy0, &cx1, &cy1);
            neko_image_draw((neko_image *)cmd->u.marker.image, t->pixels, t->stride, t->width, t->height,
                            x, y, w, h, group_opacity, cx0, cy0, cx1, cy1);
        }
        break;
    case NEKO_MARKER_TEXT:
        if(cmd->u.marker.text_len && cmd->u.marker.font && dl->texts)
        {
            plutovg_matrix_t m;
            plutovg_canvas_get_matrix(cv, &m);
            int cx0, cy0, cx1, cy1;
            device_clip_for(dl, cmd, t, &m, &cx0, &cy0, &cx1, &cy1);
            float dx, dy;
            plutovg_matrix_map(&m, cmd->x, cmd->y + h * 0.78f, &dx, &dy);
            float sx = sqrtf(m.a * m.a + m.b * m.b);
            if(sx <= 0) sx = t->device_scale;
            const char *text = dl->texts + cmd->u.marker.text_off;
            neko_font_color fc = { col.r, col.g, col.b, col.a };
            neko_font_draw(t->fonts, cmd->u.marker.font, text, cmd->u.marker.text_len, dx, dy, sx, fc, group_opacity,
                           t->pixels, t->stride, t->width, t->height, cx0, cy0, cx1, cy1);
        }
        break;
    default:
        break;
    }
}

int neko_dl_replay(neko_dl *dl, const neko_dl_target *t)
{
    if(!dl || !t || !t->pixels || t->width <= 0 || t->height <= 0) return 0;
    plutovg_surface_t *surface = plutovg_surface_create_for_data((unsigned char *)t->pixels, t->width, t->height, t->stride * 4);
    if(!surface) return -1;
    plutovg_canvas_t *cv = plutovg_canvas_create(surface);
    if(!cv) { plutovg_surface_destroy(surface); return -1; }
    plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO);

    /* base matrix: CSS px -> device px, with page scroll applied */
    plutovg_matrix_t base;
    plutovg_matrix_init_scale(&base, t->device_scale, t->device_scale);
    plutovg_canvas_set_matrix(cv, &base);
    plutovg_canvas_translate(cv, -(float)t->scroll_x, -(float)t->scroll_y);

    /* dirty-rect clip in device space (kept for the whole replay) */
    plutovg_canvas_save(cv);
    if(t->has_clip)
    {
        plutovg_matrix_t ident;
        plutovg_matrix_init_identity(&ident);
        plutovg_matrix_t saved;
        plutovg_canvas_get_matrix(cv, &saved);
        plutovg_canvas_set_matrix(cv, &ident);
        plutovg_canvas_new_path(cv);
        plutovg_canvas_rect(cv, (float)t->clip_x, (float)t->clip_y, (float)t->clip_w, (float)t->clip_h);
        plutovg_canvas_clip(cv);
        plutovg_canvas_set_matrix(cv, &saved);
    }

    float opacity_stack[NEKO_DL_MAX_OPACITY];
    int opacity_sp = 0;
    opacity_stack[0] = 1.0f;
    int transform_depth = 0;
    int processed = 0;

    for(size_t i = 0; i < dl->cmd_count; i++)
    {
        neko_dl_cmd *cmd = &dl->cmds[i];
        if(cmd->op == NEKO_DL_PUSH_TRANSFORM)
        {
            plutovg_canvas_save(cv);
            plutovg_matrix_t m;
            plutovg_matrix_init(&m, (float)cmd->u.xform.a, (float)cmd->u.xform.b, (float)cmd->u.xform.c,
                                (float)cmd->u.xform.d, (float)cmd->u.xform.e, (float)cmd->u.xform.f);
            plutovg_canvas_transform(cv, &m);
            transform_depth++;
            continue;
        }
        if(cmd->op == NEKO_DL_POP_TRANSFORM)
        {
            if(transform_depth > 0) { plutovg_canvas_restore(cv); transform_depth--; }
            continue;
        }
        if(cmd->op == NEKO_DL_PUSH_OPACITY)
        {
            if(opacity_sp + 1 < NEKO_DL_MAX_OPACITY)
                opacity_stack[opacity_sp + 1] = opacity_stack[opacity_sp] * clampf(cmd->u.opacity.opacity, 0, 1);
            opacity_sp++;
            continue;
        }
        if(cmd->op == NEKO_DL_POP_OPACITY)
        {
            if(opacity_sp > 0) opacity_sp--;
            continue;
        }
        float group_opacity = opacity_stack[opacity_sp < NEKO_DL_MAX_OPACITY ? opacity_sp : NEKO_DL_MAX_OPACITY - 1];

        /* dirty rect culling in device space */
        if(t->has_clip)
        {
            /* conservative CSS-space cull using the base matrix and scroll */
            float bx0, by0, bx1, by1;
            float cx = cmd->x, cy = cmd->y;
            if(cmd->op == NEKO_DL_TEXT) { cx = cmd->u.text.tx; cy = cmd->u.text.ty - 20; }
            if(cmd->op == NEKO_DL_PUSH_OPACITY) { cx = cmd->x; cy = cmd->y; }
            bx0 = (cx - (float)t->scroll_x) * t->device_scale;
            by0 = (cy - (float)t->scroll_y) * t->device_scale;
            bx1 = bx0 + (cmd->op == NEKO_DL_TEXT ? 4096.0f : cmd->w) * t->device_scale;
            by1 = by0 + (cmd->op == NEKO_DL_TEXT ? 64.0f : cmd->h) * t->device_scale;
            if(cmd->op == NEKO_DL_TEXT) { bx1 = (float)t->width; bx0 = 0; }
            if(bx1 < t->clip_x || by1 < t->clip_y || bx0 > t->clip_x + t->clip_w || by0 > t->clip_y + t->clip_h)
                continue;
        }

        plutovg_canvas_save(cv);
        if(cmd->clip >= 0 && (size_t)cmd->clip < dl->clip_count)
            apply_clip_chain(cv, &dl->clips[cmd->clip]);

        switch(cmd->op)
        {
        case NEKO_DL_FILL:
            set_color(cv, cmd->u.fill.color, group_opacity);
            build_round_rect(cv, cmd->x, cmd->y, cmd->w, cmd->h, cmd->u.fill.rx, cmd->u.fill.ry, cmd->u.fill.rounded);
            plutovg_canvas_fill(cv);
            break;
        case NEKO_DL_GRADIENT:
        {
            int n = cmd->u.grad.stop_count;
            if(n <= 0) break;
            plutovg_gradient_stop_t stops[32];
            if(n > 32) n = 32;
            for(int k = 0; k < n; k++)
            {
                const neko_grad_stop *s = &dl->stops[cmd->u.grad.stop_first + k];
                stops[k].offset = s->offset;
                stops[k].color.r = (float)s->color.r / 255.0f;
                stops[k].color.g = (float)s->color.g / 255.0f;
                stops[k].color.b = (float)s->color.b / 255.0f;
                stops[k].color.a = (float)s->color.a / 255.0f * group_opacity;
            }
            build_round_rect(cv, cmd->x, cmd->y, cmd->w, cmd->h, cmd->u.grad.rx, cmd->u.grad.ry, cmd->u.grad.rounded);
            if(cmd->u.grad.type == NEKO_GRAD_LINEAR)
            {
                plutovg_canvas_set_linear_gradient(cv, cmd->u.grad.x1, cmd->u.grad.y1, cmd->u.grad.x2,
                                                   cmd->u.grad.y2, PLUTOVG_SPREAD_METHOD_PAD, stops, n, NULL);
            }
            else
            {
                float cx = cmd->u.grad.x1, cy = cmd->u.grad.y1;
                float r = cmd->u.grad.r > 0.01f ? cmd->u.grad.r : (cmd->w > cmd->h ? cmd->w : cmd->h) * 0.5f;
                plutovg_canvas_set_radial_gradient(cv, cx, cy, r, cx, cy, 0, PLUTOVG_SPREAD_METHOD_PAD, stops, n, NULL);
            }
            plutovg_canvas_fill(cv);
            break;
        }
        case NEKO_DL_IMAGE:
            replay_image(cv, dl, cmd, t, group_opacity);
            break;
        case NEKO_DL_TEXT:
            replay_text(cv, dl, cmd, t, group_opacity);
            break;
        case NEKO_DL_BORDERS:
            replay_borders(cv, dl, cmd, group_opacity);
            break;
        case NEKO_DL_SHADOW:
            replay_shadow(cv, cmd, group_opacity);
            break;
        case NEKO_DL_SVG:
            replay_svg(cv, dl, cmd, t, group_opacity);
            break;
        case NEKO_DL_MARKER:
            replay_marker(cv, dl, cmd, t, group_opacity);
            break;
        default:
            break;
        }
        plutovg_canvas_restore(cv);
        processed++;
    }

    /* balance unclosed transforms */
    while(transform_depth > 0) { plutovg_canvas_restore(cv); transform_depth--; }
    plutovg_canvas_restore(cv);
    plutovg_canvas_destroy(cv);
    plutovg_surface_destroy(surface);
    return processed;
}
