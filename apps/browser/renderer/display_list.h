/* Display list: litehtml document_container callbacks record paint commands
 * (CSS document coordinates); replay rasterizes them, clipped, into an
 * opaque ARGB32 backing store (device pixels) with page scroll applied. */
#ifndef NEKO_DISPLAY_LIST_H
#define NEKO_DISPLAY_LIST_H

#include <stddef.h>
#include <stdint.h>

#include "font_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct neko_color { uint8_t r, g, b, a; } neko_color;

typedef struct neko_clip_rect {
    float x, y, w, h;
    int   rounded;
    float rx[4], ry[4]; /* TL, TR, BR, BL in CSS px */
} neko_clip_rect;

#define NEKO_CLIP_MAX 8
typedef struct neko_clip_chain {
    int count; /* innermost first */
    neko_clip_rect rects[NEKO_CLIP_MAX];
} neko_clip_chain;

typedef struct neko_grad_stop {
    float      offset;
    neko_color color;
} neko_grad_stop;

enum {
    NEKO_DL_FILL = 1,
    NEKO_DL_GRADIENT,
    NEKO_DL_IMAGE,
    NEKO_DL_TEXT,
    NEKO_DL_BORDERS,
    NEKO_DL_SVG,
    NEKO_DL_SHADOW,
    NEKO_DL_PUSH_TRANSFORM,
    NEKO_DL_POP_TRANSFORM,
    NEKO_DL_PUSH_OPACITY,
    NEKO_DL_POP_OPACITY,
    NEKO_DL_MARKER
};

enum {
    NEKO_GRAD_LINEAR = 1,
    NEKO_GRAD_RADIAL = 2,
    NEKO_GRAD_CONIC  = 3
};

enum {
    NEKO_REPEAT_NONE = 0,
    NEKO_REPEAT_X    = 1,
    NEKO_REPEAT_Y    = 2,
    NEKO_REPEAT_XY   = 3
};

enum {
    NEKO_MARKER_DISC = 0,
    NEKO_MARKER_CIRCLE,
    NEKO_MARKER_SQUARE,
    NEKO_MARKER_TEXT,
    NEKO_MARKER_IMAGE,
    NEKO_MARKER_CHECK,
    NEKO_MARKER_COMBO
};

typedef struct neko_dl_cmd {
    int   op;
    int   clip;             /* index into clips[] or -1 */
    float x, y, w, h;       /* primary box, CSS document px */
    union {
        struct {
            neko_color color;
            int        rounded;
            float      rx[4], ry[4];
        } fill;
        struct {
            int   type;
            float x1, y1, x2, y2; /* linear endpoints; radial center in x1,y1 */
            float r;              /* radial radius; conic angle in r */
            int   stop_first, stop_count;
            int   rounded;
            float rx[4], ry[4];
        } grad;
        struct {
            const void *image;
            float ox, oy, ow, oh;      /* origin box (first tile) */
            float clip_x, clip_y, clip_w, clip_h; /* background clip box */
            int   repeat;              /* NEKO_REPEAT_* */
            int   rounded;
            float rx[4], ry[4];
        } image;
        struct {
            neko_font  *font;
            uint32_t    text_off, text_len;
            neko_color  color;
            float       tx, ty; /* baseline origin, CSS document px */
        } text;
        struct {
            float      widths[4];  /* top, right, bottom, left (CSS px) */
            int        styles[4];  /* border_style enum from litehtml */
            neko_color colors[4];
            int        rounded;
            float      radii[4];   /* TL, TR, BR, BL */
        } borders;
        struct {
            const void *svg;
            neko_color  color;
            int         has_fill;
            neko_color  fill;
        } svg;
        struct {
            float      bx, by, bw, bh; /* shadow box */
            neko_color color;
            float      blur, spread, dx, dy;
            int        inset;
            int        rounded;
            float      rx[4], ry[4];
        } shadow;
        struct {
            float a, b, c, d, e, f;
        } xform;
        struct {
            float opacity;
        } opacity;
        struct {
            int         kind;      /* NEKO_MARKER_* */
            neko_font  *font;
            uint32_t    text_off, text_len;
            neko_color  color;
            const void *image;
            float       ix, iy, iw, ih;
        } marker;
    } u;
} neko_dl_cmd;

typedef struct neko_dl {
    neko_dl_cmd    *cmds;
    size_t          cmd_count, cmd_cap;
    neko_clip_chain *clips;
    size_t          clip_count, clip_cap;
    neko_grad_stop *stops;
    size_t          stop_count, stop_cap;
    char           *texts;
    size_t          text_len, text_cap;
} neko_dl;

typedef struct neko_dl_target {
    uint32_t         *pixels;      /* opaque ARGB32 (0xAARRGGBB) buffer */
    int               width, height, stride;
    float             device_scale;/* device px per CSS px */
    int               scroll_x, scroll_y; /* CSS px */
    int               clip_x, clip_y, clip_w, clip_h; /* device px dirty clip */
    int               has_clip;
    neko_font_service *fonts;
} neko_dl_target;

void  neko_dl_init(neko_dl *dl);
void  neko_dl_reset(neko_dl *dl);
void  neko_dl_free(neko_dl *dl);

/* Arena helpers used by the recorder. */
int         neko_dl_add_clip(neko_dl *dl, const neko_clip_chain *chain);
int         neko_dl_add_stops(neko_dl *dl, const neko_grad_stop *stops, int count);
int         neko_dl_add_text(neko_dl *dl, const char *text, size_t len, uint32_t *off);
neko_dl_cmd *neko_dl_push(neko_dl *dl, int op, int clip);

/* Convenience recorders (all coordinates in CSS document px). */
void neko_dl_record_fill(neko_dl *dl, int clip, float x, float y, float w, float h,
                         neko_color color, const neko_clip_rect *rounded);
void neko_dl_record_borders(neko_dl *dl, int clip, float x, float y, float w, float h,
                            const float widths[4], const int styles[4], const neko_color colors[4],
                            const float radii[4]);
void neko_dl_record_text(neko_dl *dl, int clip, neko_font *font, float x, float baseline,
                         const char *text, size_t len, neko_color color);
void neko_dl_record_image(neko_dl *dl, int clip, const void *image, const neko_clip_rect *clip_box,
                          float ox, float oy, float ow, float oh, const neko_clip_rect *border_box,
                          int repeat);
void neko_dl_record_gradient(neko_dl *dl, int clip, int type, const neko_clip_rect *box,
                             float x1, float y1, float x2, float y2, float radius,
                             const neko_grad_stop *stops, int stop_count);
void neko_dl_record_svg(neko_dl *dl, int clip, const void *svg, float x, float y, float w, float h,
                        neko_color current_color, int has_fill, neko_color fill);
void neko_dl_record_shadow(neko_dl *dl, int clip, const neko_clip_rect *box, float dx, float dy,
                           float blur, float spread, neko_color color, int inset);
void neko_dl_record_push_transform(neko_dl *dl, int clip, const float m[6]);
void neko_dl_record_pop_transform(neko_dl *dl, int clip);
void neko_dl_record_push_opacity(neko_dl *dl, int clip, float opacity);
void neko_dl_record_pop_opacity(neko_dl *dl, int clip);
void neko_dl_record_marker(neko_dl *dl, int clip, int kind, float x, float y, float w, float h,
                           neko_color color, neko_font *font, const char *text, size_t len,
                           const void *image, float ix, float iy, float iw, float ih);

/* Replay commands. Returns the number of commands processed. */
int neko_dl_replay(neko_dl *dl, const neko_dl_target *t);

#ifdef __cplusplus
}
#endif

#endif
