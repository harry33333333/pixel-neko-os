#include "scroll.h"

static int clamp_int(int v, int lo, int hi)
{
    if(v < lo) return lo;
    if(v > hi) return hi;
    return v;
}

void neko_scroll_init(neko_scroll_state *s, int viewport_w, int viewport_h)
{
    if(!s) return;
    s->x = s->y = 0;
    s->viewport_w = viewport_w > 0 ? viewport_w : 0;
    s->viewport_h = viewport_h > 0 ? viewport_h : 0;
    s->content_w = s->viewport_w;
    s->content_h = s->viewport_h;
    s->max_x = s->max_y = 0;
}

void neko_scroll_clamp(neko_scroll_state *s)
{
    if(!s) return;
    if(s->x < 0) s->x = 0;
    if(s->y < 0) s->y = 0;
    if(s->x > s->max_x) s->x = s->max_x;
    if(s->y > s->max_y) s->y = s->max_y;
}

int neko_scroll_update(neko_scroll_state *s, int viewport_w, int viewport_h, int content_w, int content_h)
{
    if(!s) return 0;
    int ox = s->x, oy = s->y;
    s->viewport_w = viewport_w > 0 ? viewport_w : 0;
    s->viewport_h = viewport_h > 0 ? viewport_h : 0;
    s->content_w = content_w > 0 ? content_w : 0;
    s->content_h = content_h > 0 ? content_h : 0;
    s->max_x = s->content_w > s->viewport_w ? s->content_w - s->viewport_w : 0;
    s->max_y = s->content_h > s->viewport_h ? s->content_h - s->viewport_h : 0;
    neko_scroll_clamp(s);
    return s->x != ox || s->y != oy;
}

int neko_scroll_to(neko_scroll_state *s, int x, int y)
{
    if(!s) return 0;
    int ox = s->x, oy = s->y;
    s->x = clamp_int(x, 0, s->max_x);
    s->y = clamp_int(y, 0, s->max_y);
    return s->x != ox || s->y != oy;
}

int neko_scroll_by(neko_scroll_state *s, int dx, int dy)
{
    if(!s) return 0;
    return neko_scroll_to(s, s->x + dx, s->y + dy);
}

int neko_sticky_offset(int box_start, int box_end, int contain_start, int contain_end,
                       int top, int bottom, int scroll, int viewport)
{
    int height = box_end - box_start;
    int ret = 0;
    int view_start = scroll + top;
    int view_end = scroll + viewport - bottom;
    if(view_start > box_start) ret = view_start - box_start;
    if(box_end + ret > contain_end) ret = contain_end - box_end;
    if(bottom > 0 && ret < 0 && box_start + ret < view_start) ret = 0;
    // clamp inside the containing block
    int min_ret = contain_start + top - box_start;
    int max_ret = contain_end - box_end;
    (void)height; (void)view_end;
    if(ret < min_ret) ret = min_ret;
    if(ret > max_ret) ret = max_ret;
    return ret;
}
