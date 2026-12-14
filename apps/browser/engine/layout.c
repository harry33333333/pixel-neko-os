/* Layout engine: box model, inline formatting, flexbox, tables, positioning. */
#include "layout.h"
#include "font.h"
#include "forms.h"
#include "utf8.h"
#include <stdlib.h>
#include <string.h>

#define LF_SHRINK 1
#define LF_NO_AUTO_MARGIN 2

#define LMAX(a,b) ((a) > (b) ? (a) : (b))
#define LMIN(a,b) ((a) < (b) ? (a) : (b))

typedef struct lctx {
    bdoc_t* doc;
    blayout_t* lay;
    float vw, vh;
    bnode_t** absq;
    int abs_n, abs_cap;
    int depth;
} lctx_t;

static int layout_element(lctx_t* ctx, bnode_t* node, int parent_idx, float margin_box_x,
                          float margin_box_y, float cb_w, float cb_h, float forced_border_w,
                          float forced_border_h, int flags);
static void queue_abs(lctx_t* ctx, bnode_t* node);
static int layout_abs(lctx_t* ctx, bnode_t* node);
static float flex_layout(lctx_t* ctx, int box_idx, float content_w, float def_h);
static float table_layout(lctx_t* ctx, int box_idx, float content_w, float def_h);
static float pref_content_width(lctx_t* ctx, bnode_t* node, bstyle_t* st, float avail, int depth);
static float pref_outer_width(lctx_t* ctx, bnode_t* node, float avail, int depth);
static float table_pref_width(lctx_t* ctx, bnode_t* table, float avail, int depth);

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static float resolve_len(blen_t l, float ref, float fallback) {
    if (l.unit == BLEN_PX) return l.v;
    if (l.unit == BLEN_PCT) return ref * l.v * 0.01f;
    return fallback;
}

static float margin_px(blen_t l, float ref) {
    if (l.unit == BLEN_PX) return l.v;
    if (l.unit == BLEN_PCT) return ref * l.v * 0.01f;
    return 0.0f;
}

static int attr_int(const bnode_t* node, const char* name, int def) {
    const char* v = bdom_get_attr(node, name);
    if (!v || !v[0]) return def;
    int neg = 0, val = 0, digits = 0;
    if (*v == '-') { neg = 1; ++v; }
    for (; *v; ++v) {
        if (*v < '0' || *v > '9') break;
        if (val < 1000000) val = val * 10 + (*v - '0');
        digits++;
    }
    if (!digits) return def;
    return neg ? -val : val;
}

static int node_is_img(const bnode_t* n) {
    return n && n->type == BNODE_ELEMENT && n->tag && strcmp(n->tag, "img") == 0;
}

static const bimg_t* image_for_node(lctx_t* ctx, bnode_t* node) {
    if (!node_is_img(node)) return NULL;
    const char* src = bdom_get_attr(node, "src");
    if (!src || !src[0]) return NULL;
    char abs[BDOM_URL_MAX];
    if (bdom_resolve_url(ctx->doc->base_url, src, abs, sizeof(abs)) != 0) return NULL;
    return bimg_find(ctx->doc, abs);
}

static int node_is_ctl(const bnode_t* n) { return bform_control_type(n) != BENGINE_CTRL_NONE; }

static void queue_abs(lctx_t* ctx, bnode_t* node) {
    if (!node) return;
    if (ctx->abs_n == ctx->abs_cap) {
        int nc = ctx->abs_cap ? ctx->abs_cap * 2 : 32;
        bnode_t** nq = (bnode_t**)realloc(ctx->absq, (size_t)nc * sizeof(bnode_t*));
        if (!nq) return;
        ctx->absq = nq;
        ctx->abs_cap = nc;
    }
    ctx->absq[ctx->abs_n++] = node;
}

/* ------------------------------------------------------------------ */
/* box / fragment storage                                              */
/* ------------------------------------------------------------------ */

static int box_new(lctx_t* ctx, bnode_t* node, int parent_idx) {
    blayout_t* lay = ctx->lay;
    if (lay->box_count == lay->box_cap) {
        int nc = lay->box_cap ? lay->box_cap * 2 : 64;
        blayout_box_t* nb = (blayout_box_t*)realloc(lay->boxes, (size_t)nc * sizeof(blayout_box_t));
        if (!nb) return -1;
        lay->boxes = nb;
        lay->box_cap = nc;
    }
    int idx = lay->box_count++;
    blayout_box_t* b = &lay->boxes[idx];
    memset(b, 0, sizeof(*b));
    b->node = node;
    b->style = node ? node->style : NULL;
    b->parent = parent_idx;
    b->first_child = b->last_child = b->next_sibling = b->prev_sibling = -1;
    b->first_frag = b->last_frag = -1;
    b->abs_head = b->abs_tail = -1;
    b->abs_next = -1;
    if (node) node->box_index = idx;
    if (parent_idx >= 0 && parent_idx < lay->box_count) {
        blayout_box_t* p = &lay->boxes[parent_idx];
        b->prev_sibling = p->last_child;
        if (p->last_child >= 0) lay->boxes[p->last_child].next_sibling = idx;
        else p->first_child = idx;
        p->last_child = idx;
    }
    return idx;
}

static int frag_new(lctx_t* ctx, int box_idx) {
    blayout_t* lay = ctx->lay;
    if (lay->frag_count == lay->frag_cap) {
        int nc = lay->frag_cap ? lay->frag_cap * 2 : 128;
        blat_frag_t* nf = (blat_frag_t*)realloc(lay->frags, (size_t)nc * sizeof(blat_frag_t));
        if (!nf) return -1;
        lay->frags = nf;
        lay->frag_cap = nc;
    }
    int idx = lay->frag_count++;
    blat_frag_t* f = &lay->frags[idx];
    memset(f, 0, sizeof(*f));
    f->next = -1;
    if (box_idx >= 0 && box_idx < lay->box_count) {
        blayout_box_t* b = &lay->boxes[box_idx];
        if (b->last_frag >= 0) lay->frags[b->last_frag].next = idx;
        else b->first_frag = idx;
        b->last_frag = idx;
    }
    return idx;
}

static void shift_box(lctx_t* ctx, int idx, float dx, float dy) {
    if (dx == 0.0f && dy == 0.0f) return;
    blayout_t* lay = ctx->lay;
    if (idx < 0 || idx >= lay->box_count) return;
    {
        blayout_box_t* b = &lay->boxes[idx];
        b->x += dx; b->y += dy;
        b->content_x += dx; b->content_y += dy;
        for (int f = b->first_frag; f >= 0; f = lay->frags[f].next) {
            lay->frags[f].x += dx;
            lay->frags[f].baseline += dy;
            lay->frags[f].top += dy;
        }
    }
    int c = lay->boxes[idx].first_child;
    while (c >= 0) {
        int next = lay->boxes[c].next_sibling;
        shift_box(ctx, c, dx, dy);
        c = next;
    }
    int a = lay->boxes[idx].abs_head;
    while (a >= 0) {
        int next = lay->boxes[a].abs_next;
        shift_box(ctx, a, dx, dy);
        a = next;
    }
}

/* ------------------------------------------------------------------ */
/* intrinsic sizes                                                     */
/* ------------------------------------------------------------------ */

static float pref_text_width(const char* text, bstyle_t* st) {
    if (!text || !st) return 0.0f;
    int px = bfont_px_size(st->font_size);
    int bold = st->font_weight >= 600;
    float w = 0.0f;
    size_t len = strlen(text), i = 0;
    int collapse = (st->white_space == BWS_NORMAL || st->white_space == BWS_NOWRAP);
    int prev_space = 0;
    while (i < len) {
        uint32_t cp;
        int n = butf8_decode(text + i, len - i, &cp);
        if (n <= 0) break;
        i += (size_t)n;
        if (collapse && (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f')) {
            if (!prev_space) w += bfont_char_width(' ', px, bold);
            prev_space = 1;
            continue;
        }
        if (cp == '\n' || cp == '\r') { w += bfont_char_width(' ', px, bold); continue; }
        prev_space = 0;
        w += bfont_char_width(cp, px, bold);
    }
    return w;
}

static void control_natural_size(lctx_t* ctx, bnode_t* node, bstyle_t* st, float* nw, float* nh) {
    (void)ctx;
    *nw = 0.0f; *nh = 0.0f;
    int t = bform_control_type(node);
    int px = bfont_px_size(st->font_size);
    int bold = st->font_weight >= 600;
    float lh = st->line_height > 0.0f ? st->line_height : bfont_line_height(px);
    float cw = bfont_char_width('0', px, bold);
    switch (t) {
        case BENGINE_CTRL_CHECKBOX:
        case BENGINE_CTRL_RADIO:
        case BENGINE_CTRL_HIDDEN:
            break;
        case BENGINE_CTRL_TEXTAREA: {
            int cols = attr_int(node, "cols", 20);
            int rows = attr_int(node, "rows", 2);
            if (cols < 1) cols = 20;
            if (cols > 400) cols = 400;
            if (rows < 1) rows = 1;
            if (rows > 200) rows = 200;
            *nw = (float)cols * cw + 2.0f;
            *nh = (float)rows * lh;
            break;
        }
        case BENGINE_CTRL_SELECT: {
            int count = bform_select_count(node);
            float maxw = 30.0f;
            for (int i = 0; i < count; ++i) {
                bnode_t* opt = bform_select_option(node, i);
                char* v = bform_option_value(opt);
                if (v) {
                    float w = bfont_text_width(v, strlen(v), px, bold);
                    if (w > maxw) maxw = w;
                    free(v);
                }
            }
            *nw = maxw + 2.0f;
            *nh = lh;
            break;
        }
        case BENGINE_CTRL_IMAGE:
            *nw = 16.0f; *nh = 16.0f;
            break;
        case BENGINE_CTRL_SUBMIT:
        case BENGINE_CTRL_RESET:
        case BENGINE_CTRL_BUTTON:
        case BENGINE_CTRL_BUTTON_ELEM: {
            char label[160];
            bform_label(node, label, sizeof(label));
            *nw = bfont_text_width(label, strlen(label), px, bold) + 2.0f;
            *nh = lh;
            break;
        }
        default: {
            int size = attr_int(node, "size", 20);
            if (size < 1) size = 20;
            if (size > 200) size = 200;
            *nw = (float)size * cw + 2.0f;
            *nh = lh;
            break;
        }
    }
}

static void img_content_size(lctx_t* ctx, bnode_t* node, bstyle_t* st, float cb_w, float cb_h,
                             float* nw, float* nh) {
    const bimg_t* img = image_for_node(ctx, node);
    float ws = st->width.unit != BLEN_AUTO ? resolve_len(st->width, cb_w, 0) : -1.0f;
    float hs = st->height.unit != BLEN_AUTO ? resolve_len(st->height, cb_h, 0) : -1.0f;
    if (img) {
        if (ws >= 0 && hs >= 0) { *nw = ws; *nh = hs; }
        else if (ws >= 0) { *nw = ws; *nh = img->w > 0 ? ws * (float)img->h / (float)img->w : ws; }
        else if (hs >= 0) { *nh = hs; *nw = img->h > 0 ? hs * (float)img->w / (float)img->h : hs; }
        else { *nw = (float)img->w; *nh = (float)img->h; }
    } else {
        if (ws >= 0 && hs >= 0) { *nw = ws; *nh = hs; }
        else if (ws >= 0) { *nw = ws; *nh = ws * 0.75f; }
        else if (hs >= 0) { *nh = hs; *nw = hs * 1.3333f; }
        else { *nw = 16.0f; *nh = 16.0f; }
    }
    if (*nw < 0) *nw = 0;
    if (*nh < 0) *nh = 0;
}

static void collect_table_rows(bnode_t* node, bnode_t** rows, int* n, int max, int depth) {
    if (!node || depth > 16) return;
    for (bnode_t* c = node->first_child; c; c = c->next) {
        if (c->type != BNODE_ELEMENT) continue;
        bstyle_t* cs = c->style;
        if (!cs || cs->display == BDISPLAY_NONE) continue;
        if (cs->display == BDISPLAY_TABLE_ROW ||
            (c->tag && strcmp(c->tag, "tr") == 0)) {
            if (*n < max) rows[(*n)++] = c;
        } else if (cs->display == BDISPLAY_TABLE_ROW_GROUP || cs->display == BDISPLAY_TABLE_HEADER_GROUP ||
                   cs->display == BDISPLAY_TABLE_FOOTER_GROUP ||
                   (c->tag && (strcmp(c->tag, "thead") == 0 || strcmp(c->tag, "tbody") == 0 || strcmp(c->tag, "tfoot") == 0))) {
            collect_table_rows(c, rows, n, max, depth + 1);
        }
    }
}

static int cell_colspan(const bnode_t* cell) {
    int s = attr_int(cell, "colspan", 1);
    if (s < 1) s = 1;
    if (s > 64) s = 64;
    return s;
}

static int table_collect_cells(bnode_t* row, bnode_t** cells, int* spans, int max) {
    int n = 0;
    if (!row) return 0;
    for (bnode_t* c = row->first_child; c; c = c->next) {
        if (c->type != BNODE_ELEMENT) continue;
        if (!c->style || c->style->display == BDISPLAY_NONE) continue;
        if (c->style->display == BDISPLAY_TABLE_CELL ||
            (c->tag && (strcmp(c->tag, "td") == 0 || strcmp(c->tag, "th") == 0))) {
            if (n < max) {
                cells[n] = c;
                spans[n] = cell_colspan(c);
                n++;
            }
        }
    }
    return n;
}

static float table_pref_width(lctx_t* ctx, bnode_t* table, float avail, int depth) {
    if (depth > 20) return 0.0f;
    bnode_t* rows[256];
    int nrows = 0;
    collect_table_rows(table, rows, &nrows, 256, 0);
    float colw[64];
    for (int i = 0; i < 64; ++i) colw[i] = 0.0f;
    int ncols = 0;
    for (int r = 0; r < nrows; ++r) {
        bnode_t* cells[64];
        int spans[64];
        int nc = table_collect_cells(rows[r], cells, spans, 64);
        int col = 0;
        for (int i = 0; i < nc; ++i) {
            int span = spans[i];
            if (span < 1) span = 1;
            if (col >= 64) break;
            if (col + span > 64) span = 64 - col;
            float w = pref_outer_width(ctx, cells[i], avail, depth + 1);
            if (span == 1) {
                if (w > colw[col]) colw[col] = w;
            } else {
                float each = w / (float)span;
                for (int k = 0; k < span; ++k) {
                    if (col + k < 64 && each > colw[col + k]) colw[col + k] = each;
                }
            }
            col += span;
            if (col > ncols) ncols = col;
        }
    }
    float total = 0;
    for (int i = 0; i < ncols; ++i) total += colw[i];
    return total;
}

static float pref_content_width(lctx_t* ctx, bnode_t* node, bstyle_t* st, float avail, int depth) {
    if (!node || !st || depth > 24) return 0.0f;
    if (node->type == BNODE_TEXT) return pref_text_width(node->text, st);
    if (node->type != BNODE_ELEMENT) return 0.0f;
    if (node_is_img(node)) {
        float nw, nh;
        img_content_size(ctx, node, st, avail, 0, &nw, &nh);
        return nw;
    }
    if (bform_control_type(node) != BENGINE_CTRL_NONE) {
        if (st->width.unit != BLEN_AUTO) {
            float ws = resolve_len(st->width, avail, 0);
            float padh = resolve_len(st->padding[3], avail, 0) + resolve_len(st->padding[1], avail, 0);
            float bh = (st->border_style[3] != BBORDER_NONE ? st->border_width[3] : 0) +
                       (st->border_style[1] != BBORDER_NONE ? st->border_width[1] : 0);
            if (st->box_sizing == BBOX_BORDER) { ws -= padh + bh; if (ws < 0) ws = 0; }
            return ws;
        }
        float nw, nh;
        control_natural_size(ctx, node, st, &nw, &nh);
        return nw;
    }
    if (st->width.unit != BLEN_AUTO) {
        float ws = resolve_len(st->width, avail, 0);
        float padh = resolve_len(st->padding[3], avail, 0) + resolve_len(st->padding[1], avail, 0);
        float bh = (st->border_style[3] != BBORDER_NONE ? st->border_width[3] : 0) +
                   (st->border_style[1] != BBORDER_NONE ? st->border_width[1] : 0);
        if (st->box_sizing == BBOX_BORDER) { ws -= padh + bh; if (ws < 0) ws = 0; }
        return ws;
    }
    if (st->display == BDISPLAY_FLEX) {
        int row = (st->flex_direction == BFLEX_ROW || st->flex_direction == BFLEX_ROW_REVERSE);
        float gap = row ? resolve_len(st->gap_col, avail, 0) : 0.0f;
        float total = 0.0f, mx = 0.0f;
        int n = 0;
        for (bnode_t* c = node->first_child; c; c = c->next) {
            if (c->type != BNODE_ELEMENT) continue;
            bstyle_t* cs = c->style;
            if (!cs || cs->display == BDISPLAY_NONE) continue;
            if (cs->position == BPOS_ABSOLUTE || cs->position == BPOS_FIXED) continue;
            float w = pref_outer_width(ctx, c, avail, depth + 1);
            if (row) { total += w + (n > 0 ? gap : 0.0f); n++; }
            else if (w > mx) mx = w;
        }
        return row ? total : mx;
    }
    if (st->display == BDISPLAY_TABLE) return table_pref_width(ctx, node, avail, depth);
    float best = 0.0f, run = 0.0f;
    for (bnode_t* c = node->first_child; c; c = c->next) {
        if (c->type == BNODE_TEXT) {
            if (c->text) run += pref_text_width(c->text, st);
            continue;
        }
        if (c->type != BNODE_ELEMENT) continue;
        bstyle_t* cs = c->style;
        if (!cs || cs->display == BDISPLAY_NONE) continue;
        if (cs->position == BPOS_ABSOLUTE || cs->position == BPOS_FIXED) continue;
        if (c->tag && strcmp(c->tag, "br") == 0) { if (run > best) best = run; run = 0.0f; continue; }
        if (cs->display == BDISPLAY_INLINE || cs->display == BDISPLAY_INLINE_BLOCK) {
            if (c->tag && strcmp(c->tag, "br") == 0) { if (run > best) best = run; run = 0.0f; continue; }
            run += pref_outer_width(ctx, c, avail, depth + 1);
        } else {
            if (run > best) best = run;
            run = 0.0f;
            float w = pref_outer_width(ctx, c, avail, depth + 1);
            if (w > best) best = w;
        }
    }
    if (run > best) best = run;
    return best;
}

static float pref_outer_width(lctx_t* ctx, bnode_t* node, float avail, int depth) {
    if (!node || depth > 24) return 0.0f;
    if (node->type == BNODE_TEXT) {
        bstyle_t* st = (node->parent && node->parent->type == BNODE_ELEMENT) ? node->parent->style : NULL;
        return st ? pref_text_width(node->text, st) : 0.0f;
    }
    if (node->type != BNODE_ELEMENT) return 0.0f;
    bstyle_t* st = node->style;
    if (!st || st->display == BDISPLAY_NONE) return 0.0f;
    float padh = resolve_len(st->padding[3], avail, 0) + resolve_len(st->padding[1], avail, 0);
    float borderh = (st->border_style[3] != BBORDER_NONE ? st->border_width[3] : 0) +
                    (st->border_style[1] != BBORDER_NONE ? st->border_width[1] : 0);
    float m = margin_px(st->margin[3], avail) + margin_px(st->margin[1], avail);
    float border_w;
    if (node_is_img(node)) {
        float nw, nh;
        img_content_size(ctx, node, st, avail, 0, &nw, &nh);
        if (st->width.unit != BLEN_AUTO) {
            float ws = resolve_len(st->width, avail, 0);
            border_w = st->box_sizing == BBOX_BORDER ? ws : ws + padh + borderh;
        } else border_w = nw + padh + borderh;
    } else if (bform_control_type(node) != BENGINE_CTRL_NONE) {
        if (st->width.unit != BLEN_AUTO) {
            float ws = resolve_len(st->width, avail, 0);
            border_w = st->box_sizing == BBOX_BORDER ? ws : ws + padh + borderh;
        } else {
            float nw, nh;
            control_natural_size(ctx, node, st, &nw, &nh);
            border_w = nw + padh + borderh;
        }
    } else if (st->width.unit != BLEN_AUTO) {
        float ws = resolve_len(st->width, avail, 0);
        border_w = st->box_sizing == BBOX_BORDER ? ws : ws + padh + borderh;
    } else {
        float content = pref_content_width(ctx, node, st, avail, depth + 1);
        border_w = content + padh + borderh;
    }
    return border_w + m;
}

/* ------------------------------------------------------------------ */
/* Inline formatting                                                   */
/* ------------------------------------------------------------------ */

typedef struct iflat {
    uint8_t kind;      /* 0 text, 1 box, 2 break */
    bnode_t* node;
    bnode_t* element;
    bnode_t* link;
    bstyle_t* style;
    const char* src;
    uint32_t start, len;
    int box_idx;
    float outer_w, outer_h;
} iflat_t;

typedef struct ilist {
    iflat_t* items;
    int count, cap;
} ilist_t;

static void ilist_add(ilist_t* l, iflat_t it) {
    if (l->count == l->cap) {
        int nc = l->cap ? l->cap * 2 : 16;
        iflat_t* ni = (iflat_t*)realloc(l->items, (size_t)nc * sizeof(iflat_t));
        if (!ni) return;
        l->items = ni;
        l->cap = nc;
    }
    l->items[l->count++] = it;
}

static void flatten_node(lctx_t* ctx, ilist_t* out, bnode_t* node, bnode_t* link,
                         float cb_w, float cb_h, int parent_box_idx, int depth) {
    if (!node || depth > 48) return;
    if (node->type == BNODE_TEXT) {
        bnode_t* pe = node->parent;
        if (!pe || pe->type != BNODE_ELEMENT || !pe->style) return;
        if (pe->style->display == BDISPLAY_NONE) return;
        if (!node->text || !node->text[0]) return;
        iflat_t f;
        memset(&f, 0, sizeof(f));
        f.kind = 0;
        f.node = node;
        f.element = pe;
        f.link = link;
        f.style = pe->style;
        f.src = node->text;
        f.start = 0;
        f.len = (uint32_t)strlen(node->text);
        f.box_idx = -1;
        ilist_add(out, f);
        return;
    }
    if (node->type != BNODE_ELEMENT || !node->style) return;
    bstyle_t* st = node->style;
    if (st->display == BDISPLAY_NONE) return;
    if (st->position == BPOS_ABSOLUTE || st->position == BPOS_FIXED) { queue_abs(ctx, node); return; }
    if (node->tag && strcmp(node->tag, "br") == 0) {
        iflat_t f;
        memset(&f, 0, sizeof(f));
        f.kind = 2;
        f.node = node;
        f.element = node;
        f.style = st;
        f.link = link;
        f.box_idx = -1;
        ilist_add(out, f);
        return;
    }
    if (st->display == BDISPLAY_INLINE && !node_is_img(node) && !node_is_ctl(node)) {
        bnode_t* nlink = link;
        if (node->tag && strcmp(node->tag, "a") == 0 && bdom_get_attr(node, "href")) nlink = node;
        for (bnode_t* c = node->first_child; c; c = c->next) {
            flatten_node(ctx, out, c, nlink, cb_w, cb_h, parent_box_idx, depth + 1);
        }
        return;
    }
    if (node_is_img(node)) {
        const bimg_t* img = image_for_node(ctx, node);
        const char* alt = bdom_get_attr(node, "alt");
        if (!img && alt && alt[0] && st->width.unit == BLEN_AUTO && st->height.unit == BLEN_AUTO) {
            iflat_t f;
            memset(&f, 0, sizeof(f));
            f.kind = 0;
            f.node = node;
            f.element = node;
            f.link = link;
            f.style = st;
            f.src = alt;
            f.start = 0;
            f.len = (uint32_t)strlen(alt);
            f.box_idx = -1;
            ilist_add(out, f);
            return;
        }
    }
    int bidx = layout_element(ctx, node, parent_box_idx, 0, 0, cb_w, cb_h, -1, -1,
                              LF_SHRINK | LF_NO_AUTO_MARGIN);
    if (bidx < 0) return;
    blayout_box_t* b = &ctx->lay->boxes[bidx];
    if (st->position == BPOS_ABSOLUTE || st->position == BPOS_FIXED) {
        /* handled by layout_element parent; should not occur */
    }
    iflat_t f;
    memset(&f, 0, sizeof(f));
    f.kind = 1;
    f.node = node;
    f.element = node;
    f.link = link;
    f.style = st;
    f.box_idx = bidx;
    f.outer_w = b->w + b->margin[3] + b->margin[1];
    f.outer_h = b->h + b->margin[0] + b->margin[2];
    ilist_add(out, f);
}

typedef struct iatom {
    uint8_t type;        /* 0 text, 1 space, 2 box, 3 break */
    uint8_t collapsible;
    uint8_t no_wrap;
    uint8_t can_break_before;
    uint8_t no_break_after;
    uint8_t kind_pad[3];
    bnode_t* node;
    bnode_t* element;
    bnode_t* link;
    bstyle_t* style;
    const char* src;
    uint32_t start, len;
    float width;
    int px;
    int bold;
    int italic;
    float fm_asc, fm_des, fm_lead;
    int box_idx;
    float box_outer_w, box_outer_h;
} iatom_t;

typedef struct alist {
    iatom_t* items;
    int count, cap;
} alist_t;

static iatom_t* alist_push(alist_t* l) {
    if (l->count == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        iatom_t* ni = (iatom_t*)realloc(l->items, (size_t)nc * sizeof(iatom_t));
        if (!ni) return NULL;
        l->items = ni;
        l->cap = nc;
    }
    iatom_t* a = &l->items[l->count++];
    memset(a, 0, sizeof(*a));
    return a;
}

static void atom_font(iatom_t* a, bstyle_t* st) {
    a->style = st;
    a->px = bfont_px_size(st->font_size);
    a->bold = st->font_weight >= 600 ? 1 : 0;
    a->italic = st->font_style == BFSTYLE_ITALIC ? 1 : 0;
    float asc, des, lh;
    bfont_metrics(a->px, &asc, &des, &lh);
    float lead = (st->line_height - (asc + des)) * 0.5f;
    a->fm_asc = asc;
    a->fm_des = des;
    a->fm_lead = lead;
}

static void atomize_text(const iflat_t* f, alist_t* out, int* suppress_break) {
    bstyle_t* st = f->style;
    if (!st || !f->src) return;
    int ws = st->white_space;
    int preserve_spaces = (ws == BWS_PRE || ws == BWS_PRE_WRAP);
    int preserve_newlines = (ws == BWS_PRE || ws == BWS_PRE_WRAP || ws == BWS_PRE_LINE);
    int collapse = !preserve_spaces;
    int no_wrap = (ws == BWS_NOWRAP || ws == BWS_PRE);
    int px = bfont_px_size(st->font_size);
    int bold = st->font_weight >= 600;
    const char* src = f->src + f->start;
    size_t len = f->len;
    size_t i = 0;
    int word_open = 0;
    size_t word_start = 0;
    int word_can_break = 1;

    while (i < len) {
        uint32_t cp;
        int n = butf8_decode(src + i, len - i, &cp);
        if (n <= 0) break;
        if (cp == '\r') { i += (size_t)n; continue; }
        if (cp == '\n') {
            if (preserve_newlines) {
                if (word_open) {
                    iatom_t* a = alist_push(out);
                    if (a) {
                        memset(a, 0, sizeof(*a));
                        a->type = 0; a->node = f->node; a->element = f->element; a->link = f->link;
                        a->src = src; a->start = (uint32_t)word_start; a->len = (uint32_t)(i - word_start);
                        a->width = bfont_text_width(src + word_start, i - word_start, px, bold);
                        a->can_break_before = (uint8_t)(word_can_break && !(*suppress_break));
                        atom_font(a, st);
                    }
                    word_open = 0;
                }
                iatom_t* a = alist_push(out);
                if (a) { memset(a, 0, sizeof(*a)); a->type = 3; a->node = f->node; a->element = f->element; a->link = f->link; a->style = st; atom_font(a, st); }
                *suppress_break = 0;
                i += (size_t)n;
                continue;
            }
            /* otherwise newline is whitespace */
        }
        if (cp == 0x00A0u || cp == 0x3000u) {
            if (word_open) {
                iatom_t* a = alist_push(out);
                if (a) {
                    memset(a, 0, sizeof(*a));
                    a->type = 0; a->node = f->node; a->element = f->element; a->link = f->link;
                    a->src = src; a->start = (uint32_t)word_start; a->len = (uint32_t)(i - word_start);
                    a->width = bfont_text_width(src + word_start, i - word_start, px, bold);
                    a->can_break_before = (uint8_t)(word_can_break && !(*suppress_break));
                    atom_font(a, st);
                }
                word_open = 0;
            }
            iatom_t* a = alist_push(out);
            if (a) {
                memset(a, 0, sizeof(*a));
                a->type = 0; a->node = f->node; a->element = f->element; a->link = f->link;
                a->src = src; a->start = (uint32_t)i; a->len = (uint32_t)n;
                a->width = bfont_char_width(cp, px, bold);
                a->can_break_before = 0;
                a->no_break_after = 1;
                atom_font(a, st);
            }
            *suppress_break = 1;
            i += (size_t)n;
            continue;
        }
        int is_ws = (cp == ' ' || cp == '\t' || cp == '\f' || cp == '\v');
        if (cp == '\n' && !preserve_newlines) is_ws = 1;
        if (is_ws) {
            if (word_open) {
                if (word_open) {
                    iatom_t* a = alist_push(out);
                    if (a) {
                        memset(a, 0, sizeof(*a));
                        a->type = 0; a->node = f->node; a->element = f->element; a->link = f->link;
                        a->src = src; a->start = (uint32_t)word_start; a->len = (uint32_t)(i - word_start);
                        a->width = bfont_text_width(src + word_start, i - word_start, px, bold);
                        a->can_break_before = (uint8_t)(word_can_break && !(*suppress_break));
                        atom_font(a, st);
                    }
                    word_open = 0;
                }
            }
            if (collapse) {
                /* consume a full whitespace run (newlines only if not preserved) */
                while (i < len) {
                    uint32_t c2;
                    int n2 = butf8_decode(src + i, len - i, &c2);
                    if (n2 <= 0) break;
                    if (c2 == '\n' && preserve_newlines) break;
                    if (!(c2 == ' ' || c2 == '\t' || c2 == '\f' || c2 == '\v' || c2 == '\n')) break;
                    i += (size_t)n2;
                }
                iatom_t* a = alist_push(out);
                if (a) {
                    memset(a, 0, sizeof(*a));
                    a->type = 1; a->collapsible = 1; a->no_wrap = (uint8_t)no_wrap;
                    a->node = f->node; a->element = f->element; a->link = f->link;
                    a->width = bfont_char_width(' ', px, bold);
                    atom_font(a, st);
                }
                *suppress_break = 0;
            } else {
                float w = (cp == '\t') ? bfont_char_width('\t', px, bold) : bfont_char_width(cp, px, bold);
                iatom_t* a = alist_push(out);
                if (a) {
                    memset(a, 0, sizeof(*a));
                    a->type = 1; a->collapsible = 0; a->no_wrap = (uint8_t)no_wrap;
                    a->node = f->node; a->element = f->element; a->link = f->link;
                    a->width = w;
                    atom_font(a, st);
                }
                *suppress_break = 0;
                i += (size_t)n;
            }
            continue;
        }
        if (butf8_is_cjk(cp)) {
            if (word_open) {
                iatom_t* a = alist_push(out);
                if (a) {
                    memset(a, 0, sizeof(*a));
                    a->type = 0; a->node = f->node; a->element = f->element; a->link = f->link;
                    a->src = src; a->start = (uint32_t)word_start; a->len = (uint32_t)(i - word_start);
                    a->width = bfont_text_width(src + word_start, i - word_start, px, bold);
                    a->can_break_before = (uint8_t)(word_can_break && !(*suppress_break));
                    atom_font(a, st);
                }
                word_open = 0;
            }
            iatom_t* a = alist_push(out);
            if (a) {
                memset(a, 0, sizeof(*a));
                a->type = 0; a->node = f->node; a->element = f->element; a->link = f->link;
                a->src = src; a->start = (uint32_t)i; a->len = (uint32_t)n;
                a->width = bfont_char_width(cp, px, bold);
                int nb = (uint8_t)(!(*suppress_break) && !butf8_no_line_start(cp));
                a->can_break_before = (uint8_t)nb;
                a->no_break_after = (uint8_t)(butf8_no_line_end(cp) ? 1 : 0);
                a->no_wrap = (uint8_t)no_wrap;
                atom_font(a, st);
            }
            *suppress_break = butf8_no_line_end(cp) ? 1 : 0;
            i += (size_t)n;
            continue;
        }
        /* regular word character */
        if (!word_open) {
            word_open = 1;
            word_start = i;
            word_can_break = !(*suppress_break);
        }
        i += (size_t)n;
    }
    if (word_open) {
        iatom_t* a = alist_push(out);
        if (a) {
            memset(a, 0, sizeof(*a));
            a->type = 0; a->node = f->node; a->element = f->element; a->link = f->link;
            a->src = src; a->start = (uint32_t)word_start; a->len = (uint32_t)(i - word_start);
            a->width = bfont_text_width(src + word_start, i - word_start, px, bold);
            a->can_break_before = (uint8_t)(word_can_break && !(*suppress_break));
            a->no_wrap = (uint8_t)(st->white_space == BWS_NOWRAP || st->white_space == BWS_PRE);
            atom_font(a, st);
        }
    }
    *suppress_break = 0;
}

static void atomize_flats(ilist_t* flats, alist_t* out) {
    int suppress_break = 0;
    for (int i = 0; i < flats->count; ++i) {
        iflat_t* f = &flats->items[i];
        if (f->kind == 2) {
            iatom_t* a = alist_push(out);
            if (a) { memset(a, 0, sizeof(*a)); a->type = 3; a->node = f->node; a->element = f->element; a->link = f->link; a->style = f->style; atom_font(a, f->style); }
            suppress_break = 0;
        } else if (f->kind == 1) {
            iatom_t* a = alist_push(out);
            if (a) {
                memset(a, 0, sizeof(*a));
                a->type = 2;
                a->node = f->node; a->element = f->element; a->link = f->link; a->style = f->style;
                a->width = f->outer_w;
                a->box_idx = f->box_idx;
                a->box_outer_w = f->outer_w;
                a->box_outer_h = f->outer_h;
                a->can_break_before = (uint8_t)(!suppress_break);
                atom_font(a, f->style);
            }
            suppress_break = 0;
        } else if (f->kind == 0) {
            atomize_text(f, out, &suppress_break);
        }
    }
}

typedef struct line_builder {
    lctx_t* ctx;
    int box_idx;
    iatom_t* atoms;
    int* line;
    int nline;
    float line_w;
    float start_x, avail_w;
    float y;
    int align;
    bstyle_t* cont_style;
    int pending_space;
} line_builder_t;

static void lb_finish(line_builder_t* lb, int forced) {
    lctx_t* ctx = lb->ctx;
    blayout_t* lay = ctx->lay;
    if (lb->nline == 0) {
        if (forced) {
            float lh = lb->cont_style ? lb->cont_style->line_height : 18.0f;
            if (lh < 1.0f) lh = 1.0f;
            lb->y += lh;
        }
        lb->pending_space = -1;
        lb->line_w = 0.0f;
        return;
    }
    float asc = 0.0f, des = 0.0f;
    for (int i = 0; i < lb->nline; ++i) {
        iatom_t* a = &lb->atoms[lb->line[i]];
        if (a->type == 2) {
            float top = a->box_outer_h;
            if (top > asc) asc = top;
        } else {
            float top = a->fm_asc + a->fm_lead;
            float bot = a->fm_des + a->fm_lead;
            if (top < 0.0f) top = 0.0f;
            if (bot < 0.0f) bot = 0.0f;
            if (top > asc) asc = top;
            if (bot > des) des = bot;
        }
    }
    if (asc + des < 1.0f) des = 1.0f;
    float baseline = lb->y + asc;
    float offset = 0.0f;
    if (lb->align == BTALIGN_CENTER) offset = (lb->avail_w - lb->line_w) * 0.5f;
    else if (lb->align == BTALIGN_RIGHT) offset = lb->avail_w - lb->line_w;
    if (offset < 0.0f) offset = 0.0f;
    float cur_x = lb->start_x + offset;
    for (int i = 0; i < lb->nline; ++i) {
        iatom_t* a = &lb->atoms[lb->line[i]];
        if (a->type == 0) {
            int fi = frag_new(ctx, lb->box_idx);
            if (fi >= 0) {
                blat_frag_t* fr = &lay->frags[fi];
                fr->node = a->node;
                fr->src = a->src;
                fr->start = a->start;
                fr->len = a->len;
                fr->element = a->element;
                fr->link = a->link;
                fr->x = cur_x;
                fr->baseline = baseline;
                fr->width = a->width;
                fr->font_size = a->style ? a->style->font_size : 16.0f;
                float asc_f = a->fm_asc, des_f = a->fm_des;
                float fpx_asc, fpx_des, flh;
                bfont_metrics(a->px, &fpx_asc, &fpx_des, &flh);
                asc_f = fpx_asc; des_f = fpx_des;
                fr->top = baseline - asc_f;
                fr->height = asc_f + des_f;
                fr->color = a->style ? a->style->color : 0xFF000000u;
                fr->bold = (uint8_t)a->bold;
                fr->italic = (uint8_t)a->italic;
                fr->decoration = a->style ? a->style->text_decoration : 0;
            }
            cur_x += a->width;
        } else if (a->type == 2) {
            float top_y = baseline - a->box_outer_h;
            shift_box(ctx, a->box_idx, cur_x, top_y);
            cur_x += a->width;
        } else { /* space */
            cur_x += a->width;
        }
    }
    lb->y += asc + des;
    lb->nline = 0;
    lb->line_w = 0.0f;
    lb->pending_space = -1;
}

static float layout_inline_atoms(lctx_t* ctx, int box_idx, iatom_t* atoms, int natoms,
                                 float start_x, float start_y, float avail_w) {
    blayout_t* lay = ctx->lay;
    bstyle_t* cont_style = lay->boxes[box_idx].style;
    line_builder_t lb;
    memset(&lb, 0, sizeof(lb));
    lb.ctx = ctx;
    lb.box_idx = box_idx;
    lb.atoms = atoms;
    lb.nline = 0;
    lb.line_w = 0.0f;
    lb.start_x = start_x;
    lb.avail_w = avail_w > 1.0f ? avail_w : 1.0f;
    lb.y = start_y;
    lb.align = cont_style ? cont_style->text_align : BTALIGN_LEFT;
    lb.cont_style = cont_style;
    lb.pending_space = -1;
    int* line = (int*)malloc((size_t)(natoms > 0 ? natoms : 1) * sizeof(int));
    if (!line) return 0.0f;
    lb.line = line;

    for (int i = 0; i < natoms; ++i) {
        iatom_t* a = &atoms[i];
        if (a->type == 3) {
            lb.pending_space = -1;
            lb_finish(&lb, 1);
            continue;
        }
        if (a->type == 1) {
            if (a->collapsible) {
                if (lb.nline == 0 && lb.pending_space < 0) continue;
                lb.pending_space = i;
            } else {
                if (lb.pending_space >= 0) {
                    int ps = lb.pending_space;
                    lb.pending_space = -1;
                    lb.line[lb.nline++] = ps;
                    lb.line_w += atoms[ps].width;
                }
                if (lb.nline > 0 && lb.line_w + a->width > lb.avail_w + 0.01f && !a->no_wrap) {
                    lb_finish(&lb, 0);
                }
                if (lb.nline == 0 && a->width > lb.avail_w) {
                    /* overflow is allowed for preserved spaces */
                }
                if (lb.nline < natoms) {
                    lb.line[lb.nline++] = i;
                    lb.line_w += a->width;
                }
            }
            continue;
        }
        /* non-space atom */
        float space_w = lb.pending_space >= 0 ? atoms[lb.pending_space].width : 0.0f;
        float need = a->width + space_w;
        int can_wrap = !a->no_wrap;
        if (lb.nline > 0 && lb.line_w + need > lb.avail_w + 0.01f && can_wrap) {
            int brk = (lb.pending_space >= 0) || a->can_break_before;
            if (brk) {
                lb.pending_space = -1;
                lb_finish(&lb, 0);
            }
        }
        if (lb.pending_space >= 0) {
            int ps = lb.pending_space;
            lb.pending_space = -1;
            if (lb.nline > 0 && lb.line_w + space_w + a->width > lb.avail_w + 0.01f && can_wrap && a->can_break_before == 0) {
                /* space before an unbreakable atom: keep it if atom fits alone after wrap else drop */
                lb_finish(&lb, 0);
            } else {
                lb.line[lb.nline++] = ps;
                lb.line_w += space_w;
            }
        }
        if (a->type == 0 && lb.nline == 0 && a->width > lb.avail_w + 0.01f && can_wrap) {
            /* split long word across lines */
            iatom_t rem = *a;
            int guard = 0;
            while (rem.len > 0 && guard++ < 4096) {
                uint32_t cp;
                int n0 = butf8_decode(rem.src + rem.start, rem.len, &cp);
                if (n0 <= 0) break;
                float w0 = bfont_char_width(cp, rem.px, rem.bold);
                int first_n = n0;
                float wsum = w0;
                if (wsum <= lb.avail_w + 0.01f) {
                    size_t pos = (size_t)n0;
                    while (pos < rem.len) {
                        uint32_t c1;
                        int n1 = butf8_decode(rem.src + rem.start + pos, rem.len - (uint32_t)pos, &c1);
                        if (n1 <= 0) break;
                        float w1 = bfont_char_width(c1, rem.px, rem.bold);
                        if (wsum + w1 > lb.avail_w + 0.01f) break;
                        wsum += w1;
                        pos += (size_t)n1;
                    }
                    first_n = (int)pos;
                }
                iatom_t piece = rem;
                piece.len = (uint32_t)first_n;
                piece.width = wsum;
                piece.can_break_before = 0;
                /* append piece to a temporary slot in line via index; we cannot
                 * reference stack atoms from lb_finish, so place immediately. */
                /* Create a fragment / shift box manually for this piece. */
                int fi = frag_new(ctx, box_idx);
                float asc = rem.fm_asc + rem.fm_lead;
                float des = rem.fm_des + rem.fm_lead;
                if (asc < 0) asc = 0;
                if (des < 0) des = 0;
                if (asc + des < 1.0f) des = 1.0f;
                /* flush any atoms already on the line first */
                if (lb.nline > 0) lb_finish(&lb, 0);
                float baseline = lb.y + asc;
                if (fi >= 0) {
                    blat_frag_t* fr = &lay->frags[fi];
                    fr->node = rem.node;
                    fr->src = rem.src;
                    fr->start = rem.start;
                    fr->len = piece.len;
                    fr->element = rem.element;
                    fr->link = rem.link;
                    fr->x = lb.start_x;
                    fr->baseline = baseline;
                    fr->width = wsum;
                    fr->font_size = rem.style ? rem.style->font_size : 16.0f;
                    fr->top = baseline - rem.fm_asc;
                    fr->height = rem.fm_asc + rem.fm_des;
                    fr->color = rem.style ? rem.style->color : 0xFF000000u;
                    fr->bold = (uint8_t)rem.bold;
                    fr->italic = (uint8_t)rem.italic;
                    fr->decoration = rem.style ? rem.style->text_decoration : 0;
                }
                lb.y += asc + des;
                rem.start += (uint32_t)first_n;
                rem.len -= (uint32_t)first_n;
            }
            continue;
        }
        if (lb.nline < natoms) {
            lb.line[lb.nline++] = i;
            lb.line_w += a->width;
        }
    }
    lb.pending_space = -1;
    lb_finish(&lb, 0);
    free(line);
    return lb.y - start_y;
}

static float layout_inline_run(lctx_t* ctx, int box_idx, ilist_t* flats, float start_y) {
    blayout_box_t* b = &ctx->lay->boxes[box_idx];
    alist_t atoms;
    memset(&atoms, 0, sizeof(atoms));
    atomize_flats(flats, &atoms);
    float h = 0.0f;
    if (atoms.count > 0) {
        h = layout_inline_atoms(ctx, box_idx, atoms.items, atoms.count, b->content_x, start_y, b->content_w);
    }
    free(atoms.items);
    return h;
}

/* ------------------------------------------------------------------ */
/* Flexbox                                                             */
/* ------------------------------------------------------------------ */

typedef struct fitem {
    bnode_t* node;
    bstyle_t* st;
    float ml, mr, mt, mb;
    float padh, padv, borderh, borderv;
    float base;
    float main;
    float grow, shrink;
    int box_idx;
    float outer_cross;
    float natural_h;
} fitem_t;

static float flex_layout(lctx_t* ctx, int box_idx, float content_w, float def_h) {
    blayout_t* lay = ctx->lay;
    float content_x = lay->boxes[box_idx].content_x;
    float content_y = lay->boxes[box_idx].content_y;
    bnode_t* node = lay->boxes[box_idx].node;
    bstyle_t* st = lay->boxes[box_idx].style;
    if (!node || !st) return 0.0f;
    int row = (st->flex_direction == BFLEX_ROW || st->flex_direction == BFLEX_ROW_REVERSE);
    int reverse = (st->flex_direction == BFLEX_ROW_REVERSE || st->flex_direction == BFLEX_COLUMN_REVERSE);
    int wrap = (st->flex_wrap == BWRAP_WRAP);

    int count = 0;
    for (bnode_t* c = node->first_child; c; c = c->next) {
        if (c->type != BNODE_ELEMENT) continue;
        bstyle_t* cs = c->style;
        if (!cs || cs->display == BDISPLAY_NONE) continue;
        if (cs->position == BPOS_ABSOLUTE || cs->position == BPOS_FIXED) { queue_abs(ctx, c); continue; }
        count++;
    }
    if (count == 0) return 0.0f;
    fitem_t* items = (fitem_t*)calloc((size_t)count, sizeof(fitem_t));
    if (!items) return 0.0f;
    int n = 0;
    for (bnode_t* c = node->first_child; c; c = c->next) {
        if (c->type != BNODE_ELEMENT) continue;
        bstyle_t* cs = c->style;
        if (!cs || cs->display == BDISPLAY_NONE) continue;
        if (cs->position == BPOS_ABSOLUTE || cs->position == BPOS_FIXED) continue;
        fitem_t* it = &items[n++];
        memset(it, 0, sizeof(*it));
        it->node = c;
        it->st = cs;
        it->ml = margin_px(cs->margin[3], content_w);
        it->mr = margin_px(cs->margin[1], content_w);
        it->mt = margin_px(cs->margin[0], content_w);
        it->mb = margin_px(cs->margin[2], content_w);
        it->padh = resolve_len(cs->padding[3], content_w, 0) + resolve_len(cs->padding[1], content_w, 0);
        it->padv = resolve_len(cs->padding[0], content_w, 0) + resolve_len(cs->padding[2], content_w, 0);
        it->borderh = (cs->border_style[3] != BBORDER_NONE ? cs->border_width[3] : 0) +
                      (cs->border_style[1] != BBORDER_NONE ? cs->border_width[1] : 0);
        it->borderv = (cs->border_style[0] != BBORDER_NONE ? cs->border_width[0] : 0) +
                      (cs->border_style[2] != BBORDER_NONE ? cs->border_width[2] : 0);
        it->grow = cs->flex_grow;
        it->shrink = cs->flex_shrink;
        it->box_idx = -1;
    }
    if (reverse) {
        for (int i = 0; i < n / 2; ++i) {
            fitem_t tmp = items[i];
            items[i] = items[n - 1 - i];
            items[n - 1 - i] = tmp;
        }
    }
    float gap_main = resolve_len(st->gap_col, content_w, 0);
    if (!row) gap_main = resolve_len(st->gap_row, content_w, 0);
    if (gap_main < 0) gap_main = 0;
    float gap_cross = row ? resolve_len(st->gap_row, content_w, 0) : resolve_len(st->gap_col, content_w, 0);
    if (gap_cross < 0) gap_cross = 0;

    float content_h = 0.0f;
    if (row) {
        /* flex base main sizes (border-box) */
        for (int i = 0; i < n; ++i) {
            fitem_t* it = &items[i];
            bstyle_t* cs = it->st;
            float base = -1.0f;
            if (cs->flex_basis.unit != BLEN_AUTO) {
                float b = resolve_len(cs->flex_basis, content_w, 0);
                if (b < 0) b = 0;
                base = cs->box_sizing == BBOX_BORDER ? b : b + it->padh + it->borderh;
            } else if (cs->width.unit != BLEN_AUTO) {
                float b = resolve_len(cs->width, content_w, 0);
                if (b < 0) b = 0;
                base = cs->box_sizing == BBOX_BORDER ? b : b + it->padh + it->borderh;
            } else if (node_is_img(it->node)) {
                float nw, nh;
                img_content_size(ctx, it->node, cs, content_w, 0, &nw, &nh);
                base = nw + it->padh + it->borderh;
            } else if (bform_control_type(it->node) != BENGINE_CTRL_NONE) {
                float nw, nh;
                control_natural_size(ctx, it->node, cs, &nw, &nh);
                base = nw + it->padh + it->borderh;
            } else {
                base = pref_content_width(ctx, it->node, cs, content_w, 0) + it->padh + it->borderh;
            }
            if (base < 0) base = 0;
            it->base = base;
            it->main = base;
        }
        /* wrap lines */
        int* lstart = (int*)malloc((size_t)n * sizeof(int));
        int* lend = (int*)malloc((size_t)n * sizeof(int));
        if (!lstart || !lend) { free(lstart); free(lend); free(items); return 0.0f; }
        int nlines = 0;
        int i0 = 0;
        while (i0 < n) {
            int j = i0;
            float used = 0.0f;
            while (j < n) {
                fitem_t* it = &items[j];
                float outer = it->base + it->ml + it->mr;
                if (j > i0 && wrap && used + gap_main + outer > content_w + 0.01f) break;
                used += (j > i0 ? gap_main : 0.0f) + outer;
                j++;
            }
            lstart[nlines] = i0;
            lend[nlines] = j;
            nlines++;
            i0 = j;
        }
        float line_y = content_y;
        float total_h = 0.0f;
        for (int li = 0; li < nlines; ++li) {
            int s = lstart[li], e = lend[li];
            int cnt = e - s;
            float total_base = 0.0f, sum_grow = 0.0f, sum_shrink = 0.0f;
            for (int k = s; k < e; ++k) {
                fitem_t* it = &items[k];
                total_base += it->base + it->ml + it->mr;
                sum_grow += it->grow;
                sum_shrink += it->shrink * it->base;
            }
            total_base += gap_main * (float)(cnt > 1 ? cnt - 1 : 0);
            float free_main = content_w - total_base;
            for (int k = s; k < e; ++k) {
                fitem_t* it = &items[k];
                float m = it->base;
                if (free_main > 0.0f && sum_grow > 0.0f) m += free_main * (it->grow / sum_grow);
                else if (free_main < 0.0f && sum_shrink > 0.0f) m += free_main * (it->shrink * it->base / sum_shrink);
                if (m < 0.0f) m = 0.0f;
                it->main = m;
            }
            /* lay out items at final widths */
            for (int k = s; k < e; ++k) {
                fitem_t* it = &items[k];
                it->box_idx = layout_element(ctx, it->node, box_idx, 0, 0, content_w,
                                             def_h >= 0 ? def_h : 0, it->main, -1, LF_NO_AUTO_MARGIN);
                if (it->box_idx >= 0) {
                    blayout_box_t* ib = &lay->boxes[it->box_idx];
                    it->outer_cross = ib->h + it->mt + it->mb;
                } else it->outer_cross = 0.0f;
            }
            float line_cross = 0.0f;
            for (int k = s; k < e; ++k) if (items[k].outer_cross > line_cross) line_cross = items[k].outer_cross;
            if (nlines == 1 && def_h >= 0) line_cross = def_h;
            /* justify-content */
            float used_main = gap_main * (float)(cnt > 1 ? cnt - 1 : 0);
            for (int k = s; k < e; ++k) used_main += items[k].main + items[k].ml + items[k].mr;
            float leftover = content_w - used_main;
            if (leftover < 0.0f) leftover = 0.0f;
            if (free_main > 0.0f && sum_grow > 0.0f) leftover = 0.0f;
            float leading = 0.0f, between = 0.0f;
            switch (st->justify_content) {
                case BJUSTIFY_END: leading = leftover; break;
                case BJUSTIFY_CENTER: leading = leftover * 0.5f; break;
                case BJUSTIFY_BETWEEN: between = cnt > 1 ? leftover / (float)(cnt - 1) : 0.0f; break;
                case BJUSTIFY_AROUND: leading = leftover / (float)(cnt * 2); between = leftover / (float)cnt; break;
                case BJUSTIFY_EVENLY: leading = leftover / (float)(cnt + 1); between = leading; break;
                default: break;
            }
            float cursor = content_x + leading;
            for (int k = s; k < e; ++k) {
                fitem_t* it = &items[k];
                if (it->box_idx >= 0) {
                    blayout_box_t* ib = &lay->boxes[it->box_idx];
                    float h = ib->h;
                    if (st->align_items == BALIGN_STRETCH && it->st->height.unit == BLEN_AUTO) {
                        float nh = line_cross - it->mt - it->mb;
                        if (nh > h) h = nh;
                        ib->h = h;
                        float ch = h - it->padv - it->borderv;
                        ib->content_h = ch > 0 ? ch : 0;
                    }
                    float outer_h = h + it->mt + it->mb;
                    float offset_y = 0.0f;
                    if (st->align_items == BALIGN_CENTER) offset_y = (line_cross - outer_h) * 0.5f;
                    else if (st->align_items == BALIGN_END) offset_y = line_cross - outer_h;
                    if (offset_y < 0.0f) offset_y = 0.0f;
                    float target_x = cursor + it->ml;
                    float target_y = line_y + offset_y + it->mt;
                    shift_box(ctx, it->box_idx, target_x, target_y);
                }
                cursor += it->main + it->ml + it->mr + gap_main + between;
            }
            line_y += line_cross;
            total_h += line_cross;
            if (li + 1 < nlines) { line_y += gap_cross; total_h += gap_cross; }
        }
        content_h = def_h >= 0 ? def_h : total_h;
        free(lstart);
        free(lend);
    } else {
        /* column */
        for (int i = 0; i < n; ++i) {
            fitem_t* it = &items[i];
            bstyle_t* cs = it->st;
            float cross_w;
            if (cs->width.unit != BLEN_AUTO) {
                float w = resolve_len(cs->width, content_w, 0);
                if (w < 0) w = 0;
                cross_w = cs->box_sizing == BBOX_BORDER ? w : w + it->padh + it->borderh;
            } else if (st->align_items == BALIGN_STRETCH) {
                cross_w = content_w - it->ml - it->mr;
                if (cross_w < 0) cross_w = 0;
            } else if (node_is_img(it->node)) {
                float nw, nh;
                img_content_size(ctx, it->node, cs, content_w, 0, &nw, &nh);
                cross_w = nw + it->padh + it->borderh;
            } else if (bform_control_type(it->node) != BENGINE_CTRL_NONE) {
                float nw, nh;
                control_natural_size(ctx, it->node, cs, &nw, &nh);
                cross_w = nw + it->padh + it->borderh;
            } else {
                float pref = pref_content_width(ctx, it->node, cs, content_w, 0);
                float avail = content_w - it->ml - it->mr - it->padh - it->borderh;
                if (avail < 0) avail = 0;
                if (pref > avail) pref = avail;
                cross_w = pref + it->padh + it->borderh;
            }
            it->box_idx = layout_element(ctx, it->node, box_idx, 0, 0, content_w,
                                         def_h >= 0 ? def_h : 0, cross_w, -1, LF_NO_AUTO_MARGIN);
            float nat_h = 0.0f;
            if (it->box_idx >= 0) nat_h = lay->boxes[it->box_idx].h;
            it->natural_h = nat_h;
            float base = nat_h;
            if (cs->flex_basis.unit != BLEN_AUTO) {
                float b = resolve_len(cs->flex_basis, def_h >= 0 ? def_h : content_w, 0);
                if (b < 0) b = 0;
                base = cs->box_sizing == BBOX_BORDER ? b : b + it->padv + it->borderv;
            }
            if (base < 0) base = 0;
            it->base = base;
            it->main = base;
            it->outer_cross = cs->height.unit != BLEN_AUTO ? 0.0f : 0.0f;
        }
        float total_base = 0.0f, sum_grow = 0.0f, sum_shrink = 0.0f;
        for (int i = 0; i < n; ++i) {
            fitem_t* it = &items[i];
            total_base += it->base + it->mt + it->mb;
            sum_grow += it->grow;
            sum_shrink += it->shrink * it->base;
        }
        total_base += gap_main * (float)(n > 1 ? n - 1 : 0);
        float free_main = (def_h >= 0 ? def_h : total_base) - total_base;
        for (int i = 0; i < n; ++i) {
            fitem_t* it = &items[i];
            float m = it->base;
            if (def_h >= 0 && free_main > 0.0f && sum_grow > 0.0f) m += free_main * (it->grow / sum_grow);
            else if (def_h >= 0 && free_main < 0.0f && sum_shrink > 0.0f) m += free_main * (it->shrink * it->base / sum_shrink);
            if (m < 0.0f) m = 0.0f;
            it->main = m;
            if (it->box_idx >= 0) {
                blayout_box_t* ib = &lay->boxes[it->box_idx];
                if (m != ib->h) {
                    ib->h = m;
                    float ch = m - it->padv - it->borderv;
                    ib->content_h = ch > 0 ? ch : 0;
                }
            }
        }
        float used_main = 0.0f;
        for (int i = 0; i < n; ++i) used_main += items[i].main + items[i].mt + items[i].mb;
        used_main += gap_main * (float)(n > 1 ? n - 1 : 0);
        float available = def_h >= 0 ? def_h : used_main;
        float leftover = available - used_main;
        if (leftover < 0.0f) leftover = 0.0f;
        if (def_h >= 0 && free_main > 0.0f && sum_grow > 0.0f) leftover = 0.0f;
        float leading = 0.0f, between = 0.0f;
        switch (st->justify_content) {
            case BJUSTIFY_END: leading = leftover; break;
            case BJUSTIFY_CENTER: leading = leftover * 0.5f; break;
            case BJUSTIFY_BETWEEN: between = n > 1 ? leftover / (float)(n - 1) : 0.0f; break;
            case BJUSTIFY_AROUND: leading = leftover / (float)(n * 2); between = leftover / (float)n; break;
            case BJUSTIFY_EVENLY: leading = leftover / (float)(n + 1); between = leading; break;
            default: break;
        }
        float cursor = content_y + leading;
        for (int i = 0; i < n; ++i) {
            fitem_t* it = &items[i];
            if (it->box_idx >= 0) {
                blayout_box_t* ib = &lay->boxes[it->box_idx];
                float outer_w = ib->w + it->ml + it->mr;
                float offset_x = 0.0f;
                if (st->align_items == BALIGN_CENTER) offset_x = (content_w - outer_w) * 0.5f;
                else if (st->align_items == BALIGN_END) offset_x = content_w - outer_w;
                if (offset_x < 0.0f) offset_x = 0.0f;
                shift_box(ctx, it->box_idx, content_x + offset_x + it->ml, cursor + it->mt);
            }
            cursor += it->main + it->mt + it->mb + gap_main + between;
        }
        content_h = def_h >= 0 ? def_h : used_main;
    }
    free(items);
    return content_h;
}

/* ------------------------------------------------------------------ */
/* Tables                                                              */
/* ------------------------------------------------------------------ */

static float table_layout(lctx_t* ctx, int box_idx, float content_w, float def_h) {
    (void)def_h;
    blayout_t* lay = ctx->lay;
    float content_x = lay->boxes[box_idx].content_x;
    float content_y = lay->boxes[box_idx].content_y;
    bnode_t* table = lay->boxes[box_idx].node;
    if (!table) return 0.0f;
    bnode_t* rows[256];
    int nrows = 0;
    collect_table_rows(table, rows, &nrows, 256, 0);
    if (nrows == 0) return 0.0f;

    int table_border = attr_int(table, "border", 0);
    int cellpadding = attr_int(table, "cellpadding", -1);

    /* Apply presentational table attributes to cell styles (styles are
     * recomputed on every layout, so mutating them is safe). */
    int ncols = 0;
    for (int r = 0; r < nrows; ++r) {
        bnode_t* cells[64];
        int spans[64];
        int nc = table_collect_cells(rows[r], cells, spans, 64);
        int col = 0;
        for (int i = 0; i < nc; ++i) {
            col += spans[i] > 0 ? spans[i] : 1;
            bnode_t* cell = cells[i];
            bstyle_t* cs = cell->style;
            if (!cs) continue;
            if (cellpadding >= 0) {
                float p = (float)cellpadding;
                cs->padding[0] = blen_px(p); cs->padding[1] = blen_px(p);
                cs->padding[2] = blen_px(p); cs->padding[3] = blen_px(p);
            }
            if (table_border > 0) {
                float any = 0;
                for (int k = 0; k < 4; ++k) if (cs->border_style[k] != BBORDER_NONE) any += cs->border_width[k];
                if (any <= 0) {
                    for (int k = 0; k < 4; ++k) {
                        cs->border_width[k] = 1;
                        cs->border_style[k] = BBORDER_SOLID;
                        cs->border_color[k] = 0xFF808080u;
                    }
                }
            }
        }
        if (col > ncols) ncols = col;
    }
    if (ncols <= 0) return 0.0f;
    if (ncols > 64) ncols = 64;

    float colw[64];
    for (int i = 0; i < 64; ++i) colw[i] = 0.0f;
    for (int r = 0; r < nrows; ++r) {
        bnode_t* cells[64];
        int spans[64];
        int nc = table_collect_cells(rows[r], cells, spans, 64);
        int col = 0;
        for (int i = 0; i < nc && col < 64; ++i) {
            int span = spans[i] > 0 ? spans[i] : 1;
            if (col + span > 64) span = 64 - col;
            bnode_t* cell = cells[i];
            bstyle_t* cs = cell->style;
            float w = 0.0f;
            if (cs) {
                w = pref_outer_width(ctx, cell, content_w, 0);
                if (span == 1) {
                    if (w > colw[col]) colw[col] = w;
                } else {
                    float each = w / (float)span;
                    for (int k = 0; k < span; ++k) if (each > colw[col + k]) colw[col + k] = each;
                }
            }
            col += span;
        }
    }
    float total_pref = 0.0f;
    for (int i = 0; i < ncols; ++i) total_pref += colw[i];
    float cols[64];
    if (total_pref > 0.0f) {
        float scale = content_w / total_pref;
        for (int i = 0; i < ncols; ++i) {
            cols[i] = colw[i] * scale;
            if (cols[i] < 2.0f && content_w >= 2.0f * (float)ncols) cols[i] = 2.0f;
        }
    } else {
        for (int i = 0; i < ncols; ++i) cols[i] = content_w / (float)ncols;
    }
    /* normalize to exactly content_w */
    float sum = 0.0f;
    for (int i = 0; i < ncols; ++i) sum += cols[i];
    if (sum > 0.0f && content_w > 0.0f) {
        float adj = content_w / sum;
        for (int i = 0; i < ncols; ++i) cols[i] *= adj;
    }

    float cursor_y = content_y;
    for (int r = 0; r < nrows; ++r) {
        bnode_t* row_node = rows[r];
        int row_idx = box_new(ctx, row_node, box_idx);
        if (row_idx < 0) continue;
        {
            blayout_box_t* rb = &lay->boxes[row_idx];
            rb->x = content_x;
            rb->y = cursor_y;
            rb->w = content_w;
            rb->h = 0.0f;
            rb->content_x = content_x;
            rb->content_y = cursor_y;
            rb->content_w = content_w;
            rb->content_h = 0.0f;
        }
        bnode_t* cells[64];
        int spans[64];
        int nc = table_collect_cells(row_node, cells, spans, 64);
        int cell_boxes[64];
        int ncb = 0;
        int col = 0;
        float cursor_x = content_x;
        float row_h = 0.0f;
        for (int i = 0; i < nc && col < ncols; ++i) {
            int span = spans[i] > 0 ? spans[i] : 1;
            if (col + span > ncols) span = ncols - col;
            float cw = 0.0f;
            for (int k = 0; k < span; ++k) cw += cols[col + k];
            int cidx = layout_element(ctx, cells[i], row_idx, cursor_x, cursor_y, content_w, 0,
                                      cw, -1, LF_NO_AUTO_MARGIN);
            if (cidx >= 0) {
                blayout_box_t* cb = &lay->boxes[cidx];
                cb->x = cursor_x; /* border box starts at column */
                cb->content_x = cursor_x + cb->border[3] + cb->padding[3];
                if (cb->h > row_h) row_h = cb->h;
                if (ncb < 64) cell_boxes[ncb++] = cidx;
            }
            col += span;
            cursor_x += cw;
        }
        if (row_h < 1.0f) row_h = 1.0f;
        lay->boxes[row_idx].h = row_h;
        lay->boxes[row_idx].content_h = row_h;
        for (int i = 0; i < ncb; ++i) {
            blayout_box_t* cb = &lay->boxes[cell_boxes[i]];
            cb->h = row_h;
            float padv = cb->padding[0] + cb->padding[2] + cb->border[0] + cb->border[2];
            float ch = row_h - padv;
            cb->content_h = ch > 0 ? ch : 0;
        }
        cursor_y += row_h;
    }
    return cursor_y - content_y;
}

/* ------------------------------------------------------------------ */
/* Block container layout                                              */
/* ------------------------------------------------------------------ */

static float layout_block_children(lctx_t* ctx, int box_idx, float def_h) {
    blayout_t* lay = ctx->lay;
    float content_x = lay->boxes[box_idx].content_x;
    float content_y = lay->boxes[box_idx].content_y;
    float content_w = lay->boxes[box_idx].content_w;
    bnode_t* node = lay->boxes[box_idx].node;
    float cb_h = def_h >= 0 ? def_h : 0.0f;
    float cursor_y = content_y;
    float prev_mb = 0.0f;
    int have_prev_block = 0;
    ilist_t run;
    memset(&run, 0, sizeof(run));
    if (!node) return 0.0f;
    for (bnode_t* ch = node->first_child; ch; ch = ch->next) {
        if (ch->type == BNODE_TEXT) {
            flatten_node(ctx, &run, ch, NULL, content_w, cb_h, box_idx, 0);
            continue;
        }
        if (ch->type != BNODE_ELEMENT) continue;
        bstyle_t* cs = ch->style;
        if (!cs || cs->display == BDISPLAY_NONE) continue;
        if (cs->position == BPOS_ABSOLUTE || cs->position == BPOS_FIXED) { queue_abs(ctx, ch); continue; }
        if (cs->display == BDISPLAY_INLINE || cs->display == BDISPLAY_INLINE_BLOCK) {
            flatten_node(ctx, &run, ch, NULL, content_w, cb_h, box_idx, 0);
            continue;
        }
        /* block-level child */
        if (run.count > 0) {
            float h = layout_inline_run(ctx, box_idx, &run, cursor_y);
            run.count = 0;
            cursor_y += h;
            prev_mb = 0.0f;
            have_prev_block = 0;
        }
        if (cs->float_mode != BFLOAT_NONE) {
            float mt2 = margin_px(cs->margin[0], content_w);
            float gap = have_prev_block ? (mt2 > prev_mb ? mt2 : prev_mb) : mt2;
            float margin_y = cursor_y + gap - mt2;
            int cidx = layout_element(ctx, ch, box_idx, content_x, margin_y, content_w, cb_h,
                                      -1, -1, LF_SHRINK | LF_NO_AUTO_MARGIN);
            if (cidx >= 0) {
                blayout_box_t* cb2 = &lay->boxes[cidx];
                if (cs->float_mode == BFLOAT_RIGHT) {
                    float outer = cb2->w + cb2->margin[3] + cb2->margin[1];
                    float dx = content_w - outer;
                    if (dx > 0) shift_box(ctx, cidx, dx, 0);
                }
                cursor_y = cb2->y + cb2->h + cb2->margin[2];
                prev_mb = 0.0f;
                have_prev_block = 0;
            }
            continue;
        }
        float mt2 = margin_px(cs->margin[0], content_w);
        float mb2 = margin_px(cs->margin[2], content_w);
        float gap = have_prev_block ? (mt2 > prev_mb ? mt2 : prev_mb) : mt2;
        float margin_box_y = cursor_y + gap - mt2;
        int cidx = layout_element(ctx, ch, box_idx, content_x, margin_box_y, content_w, cb_h,
                                  -1, -1, 0);
        have_prev_block = 1;
        if (cidx >= 0) {
            blayout_box_t* cb2 = &lay->boxes[cidx];
            cursor_y = cb2->y + cb2->h + cb2->margin[2];
            prev_mb = cb2->margin[2];
        } else {
            prev_mb = mb2;
        }
    }
    if (run.count > 0) {
        float h = layout_inline_run(ctx, box_idx, &run, cursor_y);
        cursor_y += h;
    }
    free(run.items);
    float h = cursor_y - content_y;
    return h > 0.0f ? h : 0.0f;
}

/* ------------------------------------------------------------------ */
/* Element layout                                                      */
/* ------------------------------------------------------------------ */

static void clamp_height(lctx_t* ctx, int idx, bstyle_t* st, float cb_h, float padv, float borderv) {
    blayout_t* lay = ctx->lay;
    blayout_box_t* b = &lay->boxes[idx];
    float min_bh = 0.0f, max_bh = 1e9f;
    if (st->min_height.unit != BLEN_AUTO) {
        min_bh = resolve_len(st->min_height, cb_h, 0);
        if (min_bh < 0) min_bh = 0;
        if (st->box_sizing != BBOX_BORDER) min_bh += padv + borderv;
    }
    if (st->max_height.unit != BLEN_AUTO) {
        max_bh = resolve_len(st->max_height, cb_h, 0);
        if (max_bh < 0) max_bh = 0;
        if (st->box_sizing != BBOX_BORDER) max_bh += padv + borderv;
    }
    float h = b->h;
    if (h < min_bh) h = min_bh;
    if (h > max_bh) h = max_bh;
    b->h = h;
    float ch = h - padv - borderv;
    b->content_h = ch > 0 ? ch : 0;
}

static int layout_element(lctx_t* ctx, bnode_t* node, int parent_idx, float margin_box_x,
                          float margin_box_y, float cb_w, float cb_h, float forced_border_w,
                          float forced_border_h, int flags) {
    if (!node || node->type != BNODE_ELEMENT) return -1;
    bstyle_t* st = node->style;
    if (!st || st->display == BDISPLAY_NONE) { node->box_index = -1; return -1; }
    if (ctx->depth > 96) return -1;
    ctx->depth++;
    blayout_t* lay = ctx->lay;
    int idx = box_new(ctx, node, parent_idx);
    if (idx < 0) { ctx->depth--; return -1; }
    {
        blayout_box_t* b = &lay->boxes[idx];
        b->style = st;
        for (int i = 0; i < 4; ++i) {
            b->margin[i] = margin_px(st->margin[i], cb_w);
            float p = resolve_len(st->padding[i], cb_w, 0);
            b->padding[i] = p > 0 ? p : 0;
            float bw = st->border_style[i] != BBORDER_NONE ? st->border_width[i] : 0;
            b->border[i] = bw > 0 ? bw : 0;
        }
        b->overflow_hidden = (st->overflow_x != BOVERFLOW_VISIBLE || st->overflow_y != BOVERFLOW_VISIBLE) ? 1 : 0;
        b->is_fixed = (st->position == BPOS_FIXED) ? 1 : 0;
        b->is_positioned = (st->position != BPOS_STATIC) ? 1 : 0;
        b->is_abs = (st->position == BPOS_ABSOLUTE || st->position == BPOS_FIXED) ? 1 : 0;
        b->is_control = (bform_control_type(node) != BENGINE_CTRL_NONE) ? 1 : 0;
    }
    float pl = lay->boxes[idx].padding[3], pr = lay->boxes[idx].padding[1];
    float pt = lay->boxes[idx].padding[0], pb = lay->boxes[idx].padding[2];
    float bl = lay->boxes[idx].border[3], br = lay->boxes[idx].border[1];
    float bt = lay->boxes[idx].border[0], bb = lay->boxes[idx].border[2];
    float ml = lay->boxes[idx].margin[3], mr = lay->boxes[idx].margin[1];
    float mt = lay->boxes[idx].margin[0], mb = lay->boxes[idx].margin[2];
    float padh = pl + pr, padv = pt + pb, borderh = bl + br, borderv = bt + bb;
    int is_img = node_is_img(node);
    int is_ctl = (bform_control_type(node) != BENGINE_CTRL_NONE);
    int is_replaced = is_img || is_ctl;
    float border_w = 0.0f, content_w = 0.0f;
    float border_h = 0.0f;
    int definite_h = 0;
    float content_h_def = -1.0f;
    float img_nw = 0.0f, img_nh = 0.0f;

    if (is_img) img_content_size(ctx, node, st, cb_w, cb_h > 0 ? cb_h : 0, &img_nw, &img_nh);
    float ctl_nw = 0.0f, ctl_nh = 0.0f;
    if (is_ctl) control_natural_size(ctx, node, st, &ctl_nw, &ctl_nh);

    int auto_ml = st->margin[3].unit == BLEN_AUTO;
    int auto_mr = st->margin[1].unit == BLEN_AUTO;

    /* ---------- width ---------- */
    if (is_img) {
        if (forced_border_w >= 0) {
            border_w = forced_border_w;
            content_w = border_w - padh - borderh;
            if (content_w < 0) content_w = 0;
            if (forced_border_h < 0 && st->height.unit == BLEN_AUTO && img_nw > 0 && content_w > 0) {
                img_nh = content_w * img_nh / img_nw;
            }
        } else {
            content_w = img_nw;
            border_w = content_w + padh + borderh;
        }
    } else if (is_ctl) {
        if (forced_border_w >= 0) {
            border_w = forced_border_w;
            content_w = border_w - padh - borderh;
            if (content_w < 0) content_w = 0;
        } else if (st->width.unit != BLEN_AUTO) {
            float spec = resolve_len(st->width, cb_w, 0);
            if (spec < 0) spec = 0;
            if (st->box_sizing == BBOX_BORDER) { border_w = spec; content_w = spec - padh - borderh; }
            else { content_w = spec; border_w = spec + padh + borderh; }
            if (content_w < 0) content_w = 0;
        } else {
            content_w = ctl_nw;
            border_w = content_w + padh + borderh;
        }
    } else if (forced_border_w >= 0) {
        border_w = forced_border_w;
        content_w = border_w - padh - borderh;
        if (content_w < 0) content_w = 0;
    } else if (st->width.unit != BLEN_AUTO) {
        float spec = resolve_len(st->width, cb_w, 0);
        if (spec < 0) spec = 0;
        if (st->box_sizing == BBOX_BORDER) { border_w = spec; content_w = spec - padh - borderh; }
        else { content_w = spec; border_w = spec + padh + borderh; }
        if (content_w < 0) content_w = 0;
        if ((auto_ml || auto_mr) && !(flags & LF_NO_AUTO_MARGIN) &&
            st->position != BPOS_ABSOLUTE && st->position != BPOS_FIXED) {
            float rem = cb_w - border_w - (auto_ml ? 0.0f : ml) - (auto_mr ? 0.0f : mr);
            if (rem > 0.0f) {
                if (auto_ml && auto_mr) {
                    lay->boxes[idx].margin[3] = rem * 0.5f;
                    lay->boxes[idx].margin[1] = rem * 0.5f;
                    ml = mr = rem * 0.5f;
                } else if (auto_ml) {
                    lay->boxes[idx].margin[3] = rem; ml = rem;
                } else {
                    lay->boxes[idx].margin[1] = rem; mr = rem;
                }
            }
        }
    } else {
        float avail = cb_w - ml - mr - padh - borderh;
        if (avail < 0) avail = 0;
        int shrink = (flags & LF_SHRINK) || st->display == BDISPLAY_INLINE_BLOCK ||
                     st->display == BDISPLAY_TABLE;
        if (shrink) {
            float pref = pref_content_width(ctx, node, st, avail, 0);
            if (pref > avail) pref = avail;
            if (pref < 0) pref = 0;
            content_w = pref;
        } else {
            content_w = avail;
        }
        border_w = content_w + padh + borderh;
    }
    {
        float min_bw = 0.0f, max_bw = 1e9f;
        if (st->min_width.unit != BLEN_AUTO) {
            min_bw = resolve_len(st->min_width, cb_w, 0);
            if (min_bw < 0) min_bw = 0;
            if (st->box_sizing != BBOX_BORDER) min_bw += padh + borderh;
        }
        if (st->max_width.unit != BLEN_AUTO) {
            max_bw = resolve_len(st->max_width, cb_w, 0);
            if (max_bw < 0) max_bw = 0;
            if (st->box_sizing != BBOX_BORDER) max_bw += padh + borderh;
        }
        if (border_w < min_bw) border_w = min_bw;
        if (border_w > max_bw) border_w = max_bw;
        content_w = border_w - padh - borderh;
        if (content_w < 0) content_w = 0;
    }

    /* ---------- initial geometry before children ---------- */
    {
        blayout_box_t* b = &lay->boxes[idx];
        b->margin[0] = mt; b->margin[1] = mr; b->margin[2] = mb; b->margin[3] = ml;
        b->x = margin_box_x + ml;
        b->y = margin_box_y + mt;
        b->w = border_w;
        b->h = 0.0f;
        b->content_x = b->x + bl + pl;
        b->content_y = b->y + bt + pt;
        b->content_w = content_w;
        b->content_h = 0.0f;
    }

    if (is_replaced) {
        if (is_img) {
            if (forced_border_h >= 0) border_h = forced_border_h;
            else border_h = img_nh + padv + borderv;
            definite_h = 1;
        } else {
            if (forced_border_h >= 0) border_h = forced_border_h;
            else if (st->height.unit != BLEN_AUTO) {
                if (st->height.unit == BLEN_PCT && cb_h <= 0) {
                    border_h = ctl_nh + padv + borderv;
                } else {
                    float spec = resolve_len(st->height, cb_h, 0);
                    if (spec < 0) spec = 0;
                    border_h = st->box_sizing == BBOX_BORDER ? spec : spec + padv + borderv;
                }
            } else border_h = ctl_nh + padv + borderv;
            definite_h = 1;
        }
        lay->boxes[idx].h = border_h;
        clamp_height(ctx, idx, st, cb_h, padv, borderv);
    } else {
        float def_bh = -1.0f;
        if (forced_border_h >= 0) def_bh = forced_border_h;
        else if (st->height.unit != BLEN_AUTO) {
            if (!(st->height.unit == BLEN_PCT && cb_h <= 0)) {
                float spec = resolve_len(st->height, cb_h, 0);
                if (spec < 0) spec = 0;
                def_bh = st->box_sizing == BBOX_BORDER ? spec : spec + padv + borderv;
                if (def_bh < 0) def_bh = 0;
            }
        }
        content_h_def = def_bh >= 0 ? def_bh - padv - borderv : -1.0f;
        if (content_h_def < 0 && def_bh >= 0) content_h_def = 0;
        /* Apply the box's own min/max-height before laying out children so
         * percentage-height descendants resolve against the used height
         * (e.g. a min-height'd container with height:30%). */
        if (content_h_def >= 0) {
            float min_ch = -1.0f, max_ch = -1.0f;
            if (st->min_height.unit != BLEN_AUTO) {
                float mh = resolve_len(st->min_height, cb_h, 0);
                if (mh > 0) {
                    if (st->box_sizing != BBOX_BORDER) mh += padv + borderv;
                    min_ch = mh - padv - borderv;
                    if (min_ch < 0) min_ch = 0;
                }
            }
            if (st->max_height.unit != BLEN_AUTO) {
                float mh = resolve_len(st->max_height, cb_h, 0);
                if (mh >= 0) {
                    if (st->box_sizing != BBOX_BORDER) mh += padv + borderv;
                    max_ch = mh - padv - borderv;
                    if (max_ch < 0) max_ch = 0;
                }
            }
            if (min_ch >= 0 && content_h_def < min_ch) content_h_def = min_ch;
            if (max_ch >= 0 && content_h_def > max_ch) content_h_def = max_ch;
        }
        float used_content_h = 0.0f;
        if (st->display == BDISPLAY_FLEX) {
            float ret = flex_layout(ctx, idx, content_w, content_h_def);
            used_content_h = content_h_def >= 0 ? content_h_def : ret;
        } else if (st->display == BDISPLAY_TABLE) {
            float ret = table_layout(ctx, idx, content_w, content_h_def);
            used_content_h = content_h_def >= 0 ? content_h_def : ret;
        } else {
            used_content_h = layout_block_children(ctx, idx, content_h_def);
        }
        if (forced_border_h >= 0) border_h = forced_border_h;
        else if (content_h_def >= 0) border_h = content_h_def + padv + borderv;
        else border_h = used_content_h + padv + borderv;
        lay->boxes[idx].h = border_h;
        clamp_height(ctx, idx, st, cb_h, padv, borderv);
    }

    if (st->position == BPOS_RELATIVE) {
        float dx = 0.0f, dy = 0.0f;
        if (st->left.unit != BLEN_AUTO) dx = resolve_len(st->left, cb_w, 0);
        else if (st->right.unit != BLEN_AUTO) dx = -resolve_len(st->right, cb_w, 0);
        if (st->top.unit != BLEN_AUTO) dy = resolve_len(st->top, cb_h, 0);
        else if (st->bottom.unit != BLEN_AUTO) dy = -resolve_len(st->bottom, cb_h, 0);
        if (dx != 0.0f || dy != 0.0f) shift_box(ctx, idx, dx, dy);
    }
    (void)definite_h;
    ctx->depth--;
    return idx;
}

/* ------------------------------------------------------------------ */
/* Absolute / fixed positioning                                        */
/* ------------------------------------------------------------------ */

static int layout_abs(lctx_t* ctx, bnode_t* node) {
    if (!node || node->type != BNODE_ELEMENT) return -1;
    bstyle_t* st = node->style;
    if (!st || st->display == BDISPLAY_NONE) { node->box_index = -1; return -1; }
    blayout_t* lay = ctx->lay;
    int is_fixed = (st->position == BPOS_FIXED);
    float cb_x = 0.0f, cb_y = 0.0f, cb_w = ctx->vw, cb_h = ctx->vh;
    int owner_idx = -1;
    if (!is_fixed) {
        bnode_t* p = node->parent;
        while (p && p->type == BNODE_ELEMENT) {
            if (p->style && p->style->position != BPOS_STATIC && p->box_index >= 0 && p->box_index < lay->box_count) {
                owner_idx = p->box_index;
                break;
            }
            p = p->parent;
        }
        if (owner_idx >= 0) {
            blayout_box_t* ob = &lay->boxes[owner_idx];
            cb_x = ob->x + ob->border[3];
            cb_y = ob->y + ob->border[0];
            cb_w = ob->w - ob->border[1] - ob->border[3];
            cb_h = ob->h - ob->border[0] - ob->border[2];
            if (cb_w < 0) cb_w = 0;
            if (cb_h < 0) cb_h = 0;
        }
    }
    float ml = margin_px(st->margin[3], cb_w), mr = margin_px(st->margin[1], cb_w);
    float mt = margin_px(st->margin[0], cb_w), mb = margin_px(st->margin[2], cb_w);
    float pl = resolve_len(st->padding[3], cb_w, 0), pr = resolve_len(st->padding[1], cb_w, 0);
    float pt = resolve_len(st->padding[0], cb_w, 0), pb = resolve_len(st->padding[2], cb_w, 0);
    if (pl < 0) pl = 0;
    if (pr < 0) pr = 0;
    if (pt < 0) pt = 0;
    if (pb < 0) pb = 0;
    float bl = st->border_style[3] != BBORDER_NONE ? st->border_width[3] : 0;
    float br = st->border_style[1] != BBORDER_NONE ? st->border_width[1] : 0;
    float bt = st->border_style[0] != BBORDER_NONE ? st->border_width[0] : 0;
    float bb = st->border_style[2] != BBORDER_NONE ? st->border_width[2] : 0;
    float padh = pl + pr, padv = pt + pb, borderh = bl + br, borderv = bt + bb;
    int has_l = st->left.unit != BLEN_AUTO, has_r = st->right.unit != BLEN_AUTO;
    int has_t = st->top.unit != BLEN_AUTO, has_b = st->bottom.unit != BLEN_AUTO;
    float l = has_l ? resolve_len(st->left, cb_w, 0) : 0.0f;
    float r = has_r ? resolve_len(st->right, cb_w, 0) : 0.0f;
    float t = has_t ? resolve_len(st->top, cb_h, 0) : 0.0f;
    float bo = has_b ? resolve_len(st->bottom, cb_h, 0) : 0.0f;
    float forced_w = -1.0f, forced_h = -1.0f;
    if (st->width.unit != BLEN_AUTO) {
        float spec = resolve_len(st->width, cb_w, 0);
        if (spec < 0) spec = 0;
        forced_w = st->box_sizing == BBOX_BORDER ? spec : spec + padh + borderh;
    } else if (has_l && has_r) {
        forced_w = cb_w - l - r - ml - mr;
        if (forced_w < 0) forced_w = 0;
    } else if (!node_is_img(node) && bform_control_type(node) == BENGINE_CTRL_NONE) {
        float avail = cb_w - (has_l ? l : 0.0f) - (has_r ? r : 0.0f) - ml - mr - padh - borderh;
        if (avail < 0) avail = 0;
        float pref = pref_content_width(ctx, node, st, avail, 0);
        if (pref > avail) pref = avail;
        if (pref < 0) pref = 0;
        forced_w = pref + padh + borderh;
    }
    if (st->height.unit != BLEN_AUTO) {
        float spec = resolve_len(st->height, cb_h, 0);
        if (spec < 0) spec = 0;
        forced_h = st->box_sizing == BBOX_BORDER ? spec : spec + padv + borderv;
    } else if (has_t && has_b) {
        forced_h = cb_h - t - bo - mt - mb;
        if (forced_h < 0) forced_h = 0;
    }
    int idx = layout_element(ctx, node, -1, 0, 0, cb_w, cb_h, forced_w, forced_h,
                             LF_NO_AUTO_MARGIN);
    if (idx < 0) return -1;
    {
        blayout_box_t* b = &lay->boxes[idx];
        float bw = b->w, bh = b->h;
        float x, y;
        if (has_l) x = cb_x + l + ml;
        else if (has_r) x = cb_x + cb_w - r - mr - bw;
        else x = cb_x + ml;
        if (has_t) y = cb_y + t + mt;
        else if (has_b) y = cb_y + cb_h - bo - mb - bh;
        else y = cb_y + mt;
        x -= b->x;
        y -= b->y;
        shift_box(ctx, idx, x, y);
    }
    if (is_fixed) {
        if (lay->fixed_count == lay->fixed_cap) {
            int nc = lay->fixed_cap ? lay->fixed_cap * 2 : 8;
            int* nf = (int*)realloc(lay->fixed_boxes, (size_t)nc * sizeof(int));
            if (nf) { lay->fixed_boxes = nf; lay->fixed_cap = nc; }
        }
        if (lay->fixed_count < lay->fixed_cap) lay->fixed_boxes[lay->fixed_count++] = idx;
        lay->boxes[idx].parent = -1;
        lay->boxes[idx].is_fixed = 1;
    } else {
        int attach = owner_idx >= 0 ? owner_idx : lay->root;
        if (attach >= 0 && attach < lay->box_count) {
            blayout_box_t* ob = &lay->boxes[attach];
            if (ob->abs_tail >= 0) lay->boxes[ob->abs_tail].abs_next = idx;
            else ob->abs_head = idx;
            ob->abs_tail = idx;
            lay->boxes[idx].parent = attach;
        } else {
            if (lay->fixed_count == lay->fixed_cap) {
                int nc = lay->fixed_cap ? lay->fixed_cap * 2 : 8;
                int* nf = (int*)realloc(lay->fixed_boxes, (size_t)nc * sizeof(int));
                if (nf) { lay->fixed_boxes = nf; lay->fixed_cap = nc; }
            }
            if (lay->fixed_count < lay->fixed_cap) lay->fixed_boxes[lay->fixed_count++] = idx;
        }
    }
    return idx;
}

/* ------------------------------------------------------------------ */
/* Public entry points                                                 */
/* ------------------------------------------------------------------ */

void blayout_destroy(blayout_t* lay) {
    if (!lay) return;
    free(lay->boxes);
    free(lay->frags);
    free(lay->fixed_boxes);
    free(lay);
}

int blayout_content_height(const blayout_t* lay) {
    return lay ? lay->content_height : 0;
}

static void clear_box_indices(bnode_t* node) {
    if (!node) return;
    node->box_index = -1;
    for (bnode_t* c = node->first_child; c; c = c->next) clear_box_indices(c);
}

blayout_t* blayout_run(bdoc_t* doc, int viewport_w, int viewport_h) {
    if (!doc) return NULL;
    bcss_compute_document(doc);
    if (viewport_w < 1) viewport_w = 1;
    if (viewport_h < 1) viewport_h = 1;
    blayout_t* lay = (blayout_t*)calloc(1, sizeof(blayout_t));
    if (!lay) return NULL;
    lay->root = -1;
    lay->viewport_w = viewport_w;
    lay->viewport_h = viewport_h;
    lctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.doc = doc;
    ctx.lay = lay;
    ctx.vw = (float)viewport_w;
    ctx.vh = (float)viewport_h;
    clear_box_indices(doc->root);
    if (doc->html && doc->html->style && doc->html->style->display != BDISPLAY_NONE) {
        int ridx = layout_element(&ctx, doc->html, -1, 0, 0, (float)viewport_w, (float)viewport_h,
                                  -1, -1, 0);
        lay->root = ridx;
        if (ridx >= 0) {
            lay->boxes[ridx].is_root = 1;
            /* body margin collapsing with html is intentionally not performed;
             * ensure root starts at y=0 */
        }
        /* Lay out out-of-flow boxes queued during the normal flow.  The queue
         * grows as nested out-of-flow descendants are discovered. */
        for (int i = 0; i < ctx.abs_n; ++i) {
            layout_abs(&ctx, ctx.absq[i]);
        }
    }
    free(ctx.absq);
    /* content height: max bottom of non-fixed boxes and their fragments */
    float max_bottom = 0.0f;
    for (int i = 0; i < lay->box_count; ++i) {
        blayout_box_t* b = &lay->boxes[i];
        if (b->is_fixed) continue;
        float bottom = b->y + b->h;
        for (int f = b->first_frag; f >= 0; f = lay->frags[f].next) {
            float fb = lay->frags[f].top + lay->frags[f].height;
            if (fb > bottom) bottom = fb;
        }
        if (bottom > max_bottom) max_bottom = bottom;
    }
    lay->content_height = (int)(max_bottom + 0.999f);
    if (lay->content_height < 0) lay->content_height = 0;
    doc->content_height = lay->content_height;
    return lay;
}
