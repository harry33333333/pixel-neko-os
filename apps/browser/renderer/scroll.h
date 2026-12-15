/* Page scroll state and sticky-position helper shared by renderer and tests. */
#ifndef NEKO_SCROLL_H
#define NEKO_SCROLL_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct neko_scroll_state {
    int x, y;              /* current scroll offset, CSS layout px */
    int viewport_w, viewport_h;
    int content_w, content_h;
    int max_x, max_y;
} neko_scroll_state;

void neko_scroll_init(neko_scroll_state *s, int viewport_w, int viewport_h);
/* Update viewport/content sizes; clamps the current offsets if needed.
 * Returns 1 when the scroll offset changed. */
int  neko_scroll_update(neko_scroll_state *s, int viewport_w, int viewport_h, int content_w, int content_h);
int  neko_scroll_to(neko_scroll_state *s, int x, int y);
int  neko_scroll_by(neko_scroll_state *s, int dx, int dy);
void neko_scroll_clamp(neko_scroll_state *s);

/* Sticky offset for one axis. `box_start`/`box_end` are the element's normal
 * flow box edges, `contain_start`/`contain_end` the containing block edges,
 * `top`/`bottom` the CSS insets (>= 0), `scroll` the scroll offset and
 * `viewport` the viewport size along that axis. Returns how far the element
 * must be shifted from its normal position (<= 0 when stuck towards start,
 * >= 0 when stuck towards end). */
int neko_sticky_offset(int box_start, int box_end, int contain_start, int contain_end,
                       int top, int bottom, int scroll, int viewport);

#ifdef __cplusplus
}
#endif

#endif
