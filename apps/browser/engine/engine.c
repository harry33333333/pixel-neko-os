/* Neko Browse v2 engine top-level glue (public API in browser_engine.h). */
#include "../browser_engine.h"
#include "dom.h"
#include "style.h"
#include "layout.h"
#include "paint.h"
#include "font.h"
#include "img.h"
#include "forms.h"
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* document                                                            */
/* ------------------------------------------------------------------ */

bengine_doc_t* bengine_parse(const char* html, size_t len, const char* base_url) {
    bdoc_t* doc = bdom_doc_new(base_url ? base_url : "");
    if (!doc) return NULL;
    bdom_parse_html(doc, html, len);
    doc->layout_valid = 0;
    return (bengine_doc_t*)doc;
}

void bengine_free(bengine_doc_t* doc_) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc) return;
    if (doc->layout) {
        blayout_destroy((blayout_t*)doc->layout);
        doc->layout = NULL;
    }
    bcss_doc_free(doc);
    bimg_ctx_free(doc);
    bforms_doc_free(doc);
    bdom_doc_free(doc);
}

const char* bengine_title(const bengine_doc_t* doc_) {
    const bdoc_t* doc = (const bdoc_t*)doc_;
    return (doc && doc->title) ? doc->title : "";
}

const char* bengine_base_url(const bengine_doc_t* doc_) {
    const bdoc_t* doc = (const bdoc_t*)doc_;
    return doc ? doc->base_url : "";
}

void bengine_invalidate_layout(bengine_doc_t* doc_) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (doc) doc->layout_valid = 0;
}

int bengine_resolve_url(const char* base, const char* ref, char* out, size_t cap) {
    return bdom_resolve_url(base, ref, out, cap);
}

int bengine_set_font_data(const void* data, size_t len) {
    return bfont_load_ttf(data, len);
}

int bengine_set_cjk_font(const void* nkft_table) {
    return bfont_set_cjk_table(nkft_table);
}

/* ------------------------------------------------------------------ */
/* subresource discovery                                               */
/* ------------------------------------------------------------------ */

static int rel_has_stylesheet(const char* rel) {
    if (!rel) return 0;
    const char* p = rel;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
        const char* s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') ++p;
        size_t n = (size_t)(p - s);
        if (n == 10 && bdom_strncasecmp(s, "stylesheet", 10) == 0) return 1;
    }
    return 0;
}

static void collect_links_rec(bnode_t* n, const bdoc_t* doc, b_url_t* out, int max, int* count) {
    for (; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            if (n->tag && strcmp(n->tag, "link") == 0 && *count < max) {
                const char* rel = bdom_get_attr(n, "rel");
                const char* href = bdom_get_attr(n, "href");
                if (href && href[0] && rel_has_stylesheet(rel)) {
                    char abs[BENGINE_URL_MAX];
                    if (bdom_resolve_url(doc->base_url, href, abs, sizeof(abs)) == 0) {
                        int dup = 0;
                        for (int i = 0; i < *count; ++i) if (strcmp(out[i].url, abs) == 0) { dup = 1; break; }
                        if (!dup) {
                            strncpy(out[*count].url, abs, BENGINE_URL_MAX - 1);
                            out[*count].url[BENGINE_URL_MAX - 1] = 0;
                            (*count)++;
                        }
                    }
                }
            }
            collect_links_rec(n->first_child, doc, out, max, count);
        }
    }
}

int bengine_collect_stylesheets(bengine_doc_t* doc_, b_url_t* out, int max) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc || !out || max <= 0) return 0;
    int count = 0;
    collect_links_rec(doc->html, doc, out, max, &count);
    return count;
}

int bengine_add_stylesheet(bengine_doc_t* doc_, const char* css, const char* css_base_url) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc || !css) return -1;
    int rc = bcss_add_sheet(doc, css, css_base_url ? css_base_url : doc->base_url);
    if (rc == 0) doc->layout_valid = 0;
    return rc;
}

static void add_url_unique(b_url_t* out, int max, int* count, const char* abs) {
    if (!abs || !abs[0] || *count >= max) return;
    for (int i = 0; i < *count; ++i) if (strcmp(out[i].url, abs) == 0) return;
    strncpy(out[*count].url, abs, BENGINE_URL_MAX - 1);
    out[*count].url[BENGINE_URL_MAX - 1] = 0;
    (*count)++;
}

static void collect_images_rec(bnode_t* n, const bdoc_t* doc, b_url_t* out, int max, int* count) {
    for (; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            if (*count < max) {
                if (n->tag && strcmp(n->tag, "img") == 0) {
                    const char* src = bdom_get_attr(n, "src");
                    if (src && src[0]) {
                        char abs[BENGINE_URL_MAX];
                        if (strncmp(src, "data:", 5) == 0) {
                            add_url_unique(out, max, count, src);
                        } else if (bdom_resolve_url(doc->base_url, src, abs, sizeof(abs)) == 0) {
                            add_url_unique(out, max, count, abs);
                        }
                    }
                } else if (n->tag && strcmp(n->tag, "input") == 0) {
                    const char* ty = bdom_get_attr(n, "type");
                    const char* src = bdom_get_attr(n, "src");
                    if (ty && src && src[0] && bdom_strcasecmp(ty, "image") == 0) {
                        char abs[BENGINE_URL_MAX];
                        if (bdom_resolve_url(doc->base_url, src, abs, sizeof(abs)) == 0) add_url_unique(out, max, count, abs);
                    }
                }
                if (n->style && n->style->background_image) {
                    add_url_unique(out, max, count, n->style->background_image);
                }
            }
            collect_images_rec(n->first_child, doc, out, max, count);
        }
    }
}

int bengine_collect_images(bengine_doc_t* doc_, b_url_t* out, int max) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc || !out || max <= 0) return 0;
    /* Make sure background-image URLs are resolved from the CSS. */
    bcss_compute_document(doc);
    int count = 0;
    collect_images_rec(doc->html, doc, out, max, &count);
    return count;
}

int bengine_set_image(bengine_doc_t* doc_, const char* url, const void* data, size_t len) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc || !url) return 0;
    doc->layout_valid = 0;
    return bimg_set_data(doc, url, data, len);
}

static void collect_scripts_rec(bnode_t* n, const bdoc_t* doc, b_url_t* out, int max, int* count) {
    for (; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            if (n->tag && strcmp(n->tag, "script") == 0 && *count < max) {
                const char* src = bdom_get_attr(n, "src");
                if (src && src[0]) {
                    char abs[BENGINE_URL_MAX];
                    if (bdom_resolve_url(doc->base_url, src, abs, sizeof(abs)) == 0) {
                        int dup = 0;
                        for (int i = 0; i < *count; ++i) if (strcmp(out[i].url, abs) == 0) { dup = 1; break; }
                        if (!dup) {
                            strncpy(out[*count].url, abs, BENGINE_URL_MAX - 1);
                            out[*count].url[BENGINE_URL_MAX - 1] = 0;
                            (*count)++;
                        }
                    }
                }
            }
            collect_scripts_rec(n->first_child, doc, out, max, count);
        }
    }
}

int bengine_collect_scripts(bengine_doc_t* doc_, b_url_t* out, int max) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc || !out || max <= 0) return 0;
    int count = 0;
    collect_scripts_rec(doc->html, doc, out, max, &count);
    return count;
}

/* ------------------------------------------------------------------ */
/* layout / paint                                                      */
/* ------------------------------------------------------------------ */

int bengine_layout(bengine_doc_t* doc_, int viewport_w, int viewport_h) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc) return -1;
    if (doc->layout) {
        blayout_destroy((blayout_t*)doc->layout);
        doc->layout = NULL;
    }
    if (viewport_w < 1) viewport_w = 1;
    if (viewport_h < 1) viewport_h = 1;
    blayout_t* lay = blayout_run(doc, viewport_w, viewport_h);
    if (!lay) return -1;
    doc->layout = lay;
    doc->viewport_w = viewport_w;
    doc->viewport_h = viewport_h;
    doc->content_height = lay->content_height;
    doc->layout_valid = 1;
    return lay->content_height;
}

int bengine_content_height(const bengine_doc_t* doc_) {
    const bdoc_t* doc = (const bdoc_t*)doc_;
    return doc ? doc->content_height : 0;
}

void bengine_render(bengine_doc_t* doc_, uint32_t* pixels, int stride, int width, int height, int scroll_y) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!pixels || width <= 0 || height <= 0) return;
    if (!doc || !doc->layout) {
        for (int y = 0; y < height; ++y) {
            uint32_t* row = pixels + (size_t)y * (size_t)stride;
            for (int x = 0; x < width; ++x) row[x] = 0xFFFFFFu;
        }
        return;
    }
    bpaint_document(doc, (const blayout_t*)doc->layout, pixels, stride, width, height, scroll_y);
}

int bengine_anchor_y(bengine_doc_t* doc_, const char* anchor) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc || !anchor || !doc->layout) return -1;
    bnode_t* stack[256];
    int sp = 0;
    if (doc->root) stack[sp++] = doc->root;
    while (sp > 0) {
        bnode_t* n = stack[--sp];
        if (n->type == BNODE_ELEMENT) {
            const char* id = bdom_get_attr(n, "id");
            const char* name = bdom_get_attr(n, "name");
            int match = (id && strcmp(id, anchor) == 0) ||
                        (n->tag && strcmp(n->tag, "a") == 0 && name && strcmp(name, anchor) == 0);
            if (match && n->box_index >= 0) {
                const blayout_t* lay = (const blayout_t*)doc->layout;
                if (n->box_index < lay->box_count) return (int)(lay->boxes[n->box_index].y + 0.5f);
            }
        }
        for (bnode_t* c = n->first_child; c; c = c->next) if (sp < 256) stack[sp++] = c;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* hit testing                                                         */
/* ------------------------------------------------------------------ */

typedef struct hitctx {
    const blayout_t* lay;
    int x, y;
    float scroll_y;
    int clip_x0, clip_y0, clip_x1, clip_y1;
    int last_box;
    int last_frag;
} hitctx_t;

static void hit_traverse(hitctx_t* hc, int idx, int in_fixed) {
    const blayout_t* lay = hc->lay;
    if (idx < 0 || idx >= lay->box_count) return;
    const blayout_box_t* box = &lay->boxes[idx];
    bstyle_t* st = box->style;
    if (!st || st->visibility == 1) return;
    int own_fixed = in_fixed || box->is_fixed;
    float dy = own_fixed ? 0.0f : -hc->scroll_y;
    int in_clip = (hc->x >= hc->clip_x0 && hc->x < hc->clip_x1 && hc->y >= hc->clip_y0 && hc->y < hc->clip_y1);
    float bx0 = box->x, by0 = box->y + dy, bx1 = bx0 + box->w, by1 = by0 + box->h;
    float fx = (float)hc->x, fy = (float)hc->y;
    if (in_clip && fx >= bx0 && fx < bx1 && fy >= by0 && fy < by1) {
        hc->last_box = idx;
        hc->last_frag = -1;
        for (int f = box->first_frag; f >= 0; f = lay->frags[f].next) {
            const blat_frag_t* fr = &lay->frags[f];
            float ft = fr->top + dy, fb = ft + fr->height;
            if (fx >= fr->x && fx < fr->x + fr->width && fy >= ft && fy < fb) hc->last_frag = f;
        }
    }
    int s0 = hc->clip_x0, s1 = hc->clip_y0, s2 = hc->clip_x1, s3 = hc->clip_y1;
    if (box->overflow_hidden) {
        int cx0 = (int)(bx0 + box->border[3] + 0.5f), cy0 = (int)(by0 + box->border[0] + 0.5f);
        int cx1 = (int)(bx1 - box->border[1] + 0.5f), cy1 = (int)(by1 - box->border[2] + 0.5f);
        if (cx0 > hc->clip_x0) hc->clip_x0 = cx0;
        if (cy0 > hc->clip_y0) hc->clip_y0 = cy0;
        if (cx1 < hc->clip_x1) hc->clip_x1 = cx1;
        if (cy1 < hc->clip_y1) hc->clip_y1 = cy1;
    }
    for (int c = box->first_child; c >= 0; c = lay->boxes[c].next_sibling) {
        hit_traverse(hc, c, own_fixed);
    }
    for (int a = box->abs_head; a >= 0; a = lay->boxes[a].abs_next) {
        hit_traverse(hc, a, own_fixed);
    }
    hc->clip_x0 = s0; hc->clip_y0 = s1; hc->clip_x1 = s2; hc->clip_y1 = s3;
}

int bengine_hit_test(bengine_doc_t* doc_, int x, int y, int scroll_y, bhit_result_t* out) {
    bdoc_t* doc = (bdoc_t*)doc_;
    bhit_result_t local;
    bhit_result_t* res = out ? out : &local;
    memset(res, 0, sizeof(*res));
    if (!doc || !doc->layout) return 0;
    const blayout_t* lay = (const blayout_t*)doc->layout;
    hitctx_t hc;
    memset(&hc, 0, sizeof(hc));
    hc.lay = lay;
    hc.x = x;
    hc.y = y;
    hc.scroll_y = (float)scroll_y;
    hc.clip_x0 = 0;
    hc.clip_y0 = 0;
    hc.clip_x1 = lay->viewport_w > 0 ? lay->viewport_w : 100000;
    hc.clip_y1 = lay->viewport_h > 0 ? lay->viewport_h : 100000;
    hc.last_box = -1;
    hc.last_frag = -1;
    if (lay->root >= 0) hit_traverse(&hc, lay->root, 0);
    for (int i = 0; i < lay->fixed_count; ++i) hit_traverse(&hc, lay->fixed_boxes[i], 1);
    if (hc.last_box < 0) return 0;
    const blayout_box_t* b = &lay->boxes[hc.last_box];
    bnode_t* target = b->node;
    bnode_t* link = NULL;
    if (hc.last_frag >= 0) {
        const blat_frag_t* fr = &lay->frags[hc.last_frag];
        if (fr->element) target = fr->element;
        if (fr->link) link = fr->link;
    }
    res->target = target;
    for (bnode_t* n = target; n && n->type == BNODE_ELEMENT; n = n->parent) {
        if (!link && n->tag && strcmp(n->tag, "a") == 0 && bdom_get_attr(n, "href")) link = n;
        if (!res->control) {
            int t = bform_control_type(n);
            if (t != BENGINE_CTRL_NONE && t != BENGINE_CTRL_HIDDEN) {
                res->control = n;
                res->control_type = t;
            }
        }
        if (link && res->control) break;
    }
    res->link = link;
    if (link) {
        const char* href = bdom_get_attr(link, "href");
        if (href) bdom_resolve_url(doc->base_url, href, res->href, sizeof(res->href));
    }
    res->form = res->control ? bform_owner_form(res->control) : NULL;
    return 1;
}

int bengine_mouse_down(bengine_doc_t* doc_, int x, int y, int scroll_y, bhit_result_t* out) {
    bdoc_t* doc = (bdoc_t*)doc_;
    bhit_result_t r;
    memset(&r, 0, sizeof(r));
    int hit = bengine_hit_test(doc_, x, y, scroll_y, &r);
    int changed = 0;
    if (hit && r.control && !bform_is_disabled(r.control)) {
        const blayout_t* lay = (const blayout_t*)doc->layout;
        int bidx = r.control->box_index;
        float x_content = 0.0f, y_content = 0.0f, inner_w = 0.0f;
        if (bidx >= 0 && bidx < lay->box_count) {
            const blayout_box_t* box = &lay->boxes[bidx];
            float dy = box->is_fixed ? 0.0f : -(float)scroll_y;
            x_content = (float)x - box->content_x;
            y_content = (float)y - (box->content_y + dy);
            inner_w = box->content_w;
        }
        bnode_t* submitter = NULL;
        int flags = bform_click(doc, r.control, x_content, y_content, inner_w, &submitter);
        if (flags & BFORM_CLICK_CHANGED) changed = 1;
        if (flags & BFORM_CLICK_SUBMIT) {
            r.submitter = submitter;
            r.form = bform_owner_form(r.control);
            r.submit = 1;
        }
        r.changed = changed;
    } else if (hit) {
        if (bform_focused(doc)) bform_blur(doc);
    }
    if (out) *out = r;
    int ret = hit ? BENGINE_MOUSE_HIT : 0;
    if (changed) ret |= BENGINE_MOUSE_CHANGED;
    if (r.submit) ret |= BENGINE_MOUSE_SUBMIT;
    if (r.link && r.href[0]) ret |= BENGINE_MOUSE_LINK;
    return ret;
}

/* ------------------------------------------------------------------ */
/* keyboard / focus / forms                                            */
/* ------------------------------------------------------------------ */

int bengine_key_input(bengine_doc_t* doc_, int key, const char* utf8_text, int ctrl, int shift) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc) return 0;
    return bform_key(doc, key, utf8_text, ctrl, shift);
}

bnode_t* bengine_focused_node(bengine_doc_t* doc_) {
    return bform_focused((bdoc_t*)doc_);
}

int bengine_focus_node(bengine_doc_t* doc_, bnode_t* node) {
    return bform_focus((bdoc_t*)doc_, node);
}

void bengine_blur(bengine_doc_t* doc_) {
    bform_blur((bdoc_t*)doc_);
}

bnode_t* bengine_pending_submitter(bengine_doc_t* doc_) {
    return bform_pending_submitter((bdoc_t*)doc_);
}

int bengine_form_submit(bengine_doc_t* doc_, bnode_t* form, bnode_t* submitter, bengine_submit_t* out) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc || !out) return -1;
    return bform_submit(doc, form, submitter, out);
}

void bengine_submit_free(bengine_submit_t* out) {
    if (!out) return;
    free(out->data);
    memset(out, 0, sizeof(*out));
}

bnode_t* bengine_owner_form(bnode_t* node) {
    return bform_owner_form(node);
}

bnode_t* bengine_default_submitter(bengine_doc_t* doc_, bnode_t* form) {
    return bform_default_submitter((bdoc_t*)doc_, form);
}

int bengine_form_reset(bengine_doc_t* doc_, bnode_t* form) {
    return bform_reset((bdoc_t*)doc_, form);
}

/* ------------------------------------------------------------------ */
/* DOM access                                                          */
/* ------------------------------------------------------------------ */

bnode_t* bengine_document_node(bengine_doc_t* doc_) {
    bdoc_t* doc = (bdoc_t*)doc_;
    return doc ? doc->root : NULL;
}

bnode_t* bengine_html_node(bengine_doc_t* doc_) {
    bdoc_t* doc = (bdoc_t*)doc_;
    return doc ? doc->html : NULL;
}

bnode_t* bengine_head_node(bengine_doc_t* doc_) {
    bdoc_t* doc = (bdoc_t*)doc_;
    return doc ? doc->head : NULL;
}

bnode_t* bengine_body_node(bengine_doc_t* doc_) {
    bdoc_t* doc = (bdoc_t*)doc_;
    return doc ? doc->body : NULL;
}

bnode_t* bengine_get_element_by_id(bnode_t* root, const char* id) {
    if (!root || !id || !id[0]) return NULL;
    if (root->type == BNODE_ELEMENT) {
        const char* rid = bdom_get_attr(root, "id");
        if (rid && strcmp(rid, id) == 0) return root;
    }
    return bdom_get_element_by_id(root, id);
}

bnode_t* bengine_query_selector(bnode_t* root, const char* selector) {
    if (!root || !selector) return NULL;
    return bcss_query_first(root, selector, 0);
}

int bengine_query_selector_all(bnode_t* root, const char* selector, bnode_t** out, int max) {
    if (!root || !selector || !out || max <= 0) return 0;
    return bcss_query_all(root, selector, out, max, 0);
}

int bengine_matches(bnode_t* node, const char* selector) {
    return bcss_matches(node, selector);
}

bnode_t* bengine_create_element(bengine_doc_t* doc_, const char* tag) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc) return NULL;
    return bdom_create_element(doc, tag);
}

bnode_t* bengine_create_text_node(bengine_doc_t* doc_, const char* text) {
    bdoc_t* doc = (bdoc_t*)doc_;
    if (!doc) return NULL;
    return bdom_create_text(doc, text);
}

const char* bengine_tag_name(const bnode_t* node) {
    return (node && node->type == BNODE_ELEMENT && node->tag) ? node->tag : "";
}

int bengine_node_type(const bnode_t* node) {
    return node ? (int)node->type : -1;
}

bnode_t* bengine_parent_node(const bnode_t* node) { return node ? node->parent : NULL; }
bnode_t* bengine_first_child(const bnode_t* node) { return node ? node->first_child : NULL; }
bnode_t* bengine_last_child(const bnode_t* node) { return node ? node->last_child : NULL; }
bnode_t* bengine_next_sibling(const bnode_t* node) { return node ? node->next : NULL; }
bnode_t* bengine_prev_sibling(const bnode_t* node) { return node ? node->prev : NULL; }

static void invalidate_for_node(bnode_t* node) {
    if (node && node->doc) node->doc->layout_valid = 0;
}

void bengine_append_child(bnode_t* parent, bnode_t* child) {
    if (!parent || !child) return;
    bdom_append_child(parent, child);
    invalidate_for_node(parent);
}

void bengine_insert_before(bnode_t* parent, bnode_t* child, bnode_t* ref_child) {
    if (!parent || !child) return;
    bdom_insert_before(parent, child, ref_child);
    invalidate_for_node(parent);
}

void bengine_remove_child(bnode_t* parent, bnode_t* child) {
    if (!parent || !child) return;
    bdom_remove_child(parent, child);
    invalidate_for_node(parent);
}

void bengine_remove_node(bnode_t* node) {
    if (!node) return;
    if (node->parent) {
        bnode_t* p = node->parent;
        bdom_remove_child(p, node);
        invalidate_for_node(p);
    } else if (node->doc) {
        node->doc->layout_valid = 0;
    }
    bdom_node_free(node);
}

const char* bengine_get_attr(const bnode_t* node, const char* name) {
    return bdom_get_attr(node, name);
}

void bengine_set_attr(bnode_t* node, const char* name, const char* value) {
    bdom_set_attr(node, name, value);
    invalidate_for_node(node);
}

void bengine_remove_attr(bnode_t* node, const char* name) {
    bdom_remove_attr(node, name);
    invalidate_for_node(node);
}

int bengine_has_attr(const bnode_t* node, const char* name) {
    return bdom_has_attr(node, name);
}

char* bengine_get_inner_html(const bnode_t* node) { return bdom_inner_html(node); }
char* bengine_get_outer_html(const bnode_t* node) { return bdom_outer_html(node); }
char* bengine_get_text_content(const bnode_t* node) { return bdom_text_content(node); }
void bengine_free_string(char* s) { free(s); }

void bengine_set_inner_html(bnode_t* node, const char* html) {
    bdom_set_inner_html(node, html);
    invalidate_for_node(node);
}

void bengine_set_text_content(bnode_t* node, const char* text) {
    bdom_set_text_content(node, text);
    invalidate_for_node(node);
}

int bengine_has_class(const bnode_t* node, const char* cls) { return bdom_has_class(node, cls); }

void bengine_add_class(bnode_t* node, const char* cls) {
    bdom_add_class(node, cls);
    invalidate_for_node(node);
}

void bengine_remove_class(bnode_t* node, const char* cls) {
    bdom_remove_class(node, cls);
    invalidate_for_node(node);
}

int bengine_toggle_class(bnode_t* node, const char* cls, int force) {
    int r = bdom_toggle_class(node, cls, force);
    invalidate_for_node(node);
    return r;
}

/* ------------------------------------------------------------------ */
/* inline style attribute manipulation                                 */
/* ------------------------------------------------------------------ */

typedef struct ebuf {
    char* data;
    size_t len, cap;
} ebuf_t;

static void eb_add(ebuf_t* b, const char* s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 64;
        while (nc < b->len + n + 1) nc *= 2;
        char* nd = (char*)realloc(b->data, nc);
        if (!nd) return;
        b->data = nd;
        b->cap = nc;
    }
    if (n) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void eb_putc(ebuf_t* b, char c) { eb_add(b, &c, 1); }

static int style_prop_name_eq(const char* s, size_t n, const char* prop) {
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) ++i;
    size_t j = n;
    while (j > i && (s[j - 1] == ' ' || s[j - 1] == '\t' || s[j - 1] == '\n' || s[j - 1] == '\r')) --j;
    if (j - i != strlen(prop)) return 0;
    for (size_t k = 0; k < j - i; ++k) {
        char c = s[i + k];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != prop[k]) return 0;
    }
    return 1;
}

static int style_find_decl(const char* style, size_t* decl_start, size_t* colon_pos,
                           size_t* decl_end, int skip_count, const char* prop) {
    /* Iterate declarations; returns the skip_count-th matching declaration
     * (0-based).  If found, fills ranges and returns 1. */
    size_t i = 0, len = strlen(style);
    int found = 0;
    while (i < len) {
        size_t start = i;
        int depth = 0;
        while (i < len) {
            char c = style[i];
            if (c == '(') ++depth;
            else if (c == ')') { if (depth > 0) --depth; }
            else if (c == ';' && depth == 0) break;
            ++i;
        }
        size_t end = i;
        if (i < len && style[i] == ';') ++i;
        size_t colon = start;
        while (colon < end && style[colon] != ':') ++colon;
        if (colon >= end) continue;
        if (!prop || style_prop_name_eq(style + start, colon - start, prop)) {
            if (found == skip_count) {
                *decl_start = start; *colon_pos = colon; *decl_end = end;
                return 1;
            }
            found++;
        }
    }
    return 0;
}

static char* style_get_inline(const bnode_t* node, const char* prop) {
    if (!node || !prop) return NULL;
    const char* style = bdom_get_attr(node, "style");
    if (!style || !style[0]) return NULL;
    char low[64];
    size_t pl = strlen(prop);
    if (pl >= sizeof(low)) return NULL;
    for (size_t i = 0; i <= pl; ++i) low[i] = (prop[i] >= 'A' && prop[i] <= 'Z') ? (char)(prop[i] + 32) : prop[i];
    size_t ds, cp, de;
    if (!style_find_decl(style, &ds, &cp, &de, 0, low)) return NULL;
    size_t vs = cp + 1, ve = de;
    while (vs < ve && (style[vs] == ' ' || style[vs] == '\t')) ++vs;
    while (ve > vs && (style[ve - 1] == ' ' || style[ve - 1] == '\t' || style[ve - 1] == '\n' || style[ve - 1] == '\r')) --ve;
    return bdom_strndup(style + vs, ve - vs);
}

void bengine_set_style_property(bnode_t* node, const char* prop, const char* value) {
    if (!node || node->type != BNODE_ELEMENT || !prop || !prop[0]) return;
    char low[64];
    size_t pl = strlen(prop);
    if (pl >= sizeof(low)) return;
    for (size_t i = 0; i <= pl; ++i) low[i] = (prop[i] >= 'A' && prop[i] <= 'Z') ? (char)(prop[i] + 32) : prop[i];
    const char* old = bdom_get_attr(node, "style");
    if (!old) old = "";
    ebuf_t out;
    memset(&out, 0, sizeof(out));
    eb_add(&out, "", 0);
    size_t i = 0, len = strlen(old);
    while (i < len) {
        size_t start = i;
        int depth = 0;
        while (i < len) {
            char c = old[i];
            if (c == '(') ++depth;
            else if (c == ')') { if (depth > 0) --depth; }
            else if (c == ';' && depth == 0) break;
            ++i;
        }
        size_t end = i;
        if (i < len && old[i] == ';') ++i;
        size_t colon = start;
        while (colon < end && old[colon] != ':') ++colon;
        if (colon >= end) continue;
        if (style_prop_name_eq(old + start, colon - start, low)) continue;
        const char* ds = old + start;
        size_t dn = end - start;
        while (dn > 0 && (ds[0] == ' ' || ds[0] == '\t' || ds[0] == '\n' || ds[0] == '\r')) { ds++; dn--; }
        while (dn > 0 && (ds[dn - 1] == ' ' || ds[dn - 1] == '\t' || ds[dn - 1] == '\n' || ds[dn - 1] == '\r')) dn--;
        if (dn == 0) continue;
        eb_add(&out, ds, dn);
        eb_putc(&out, ';');
    }
    if (value && value[0]) {
        eb_add(&out, low, pl);
        eb_add(&out, ":", 1);
        eb_add(&out, value, strlen(value));
        eb_putc(&out, ';');
    }
    if (out.len > 0) bdom_set_attr(node, "style", out.data);
    else bdom_remove_attr(node, "style");
    free(out.data);
    invalidate_for_node(node);
}

char* bengine_get_style_property(const bnode_t* node, const char* prop) {
    return style_get_inline(node, prop);
}

void bengine_set_style_text(bnode_t* node, const char* css) {
    if (!node || node->type != BNODE_ELEMENT) return;
    if (css && css[0]) bdom_set_attr(node, "style", css);
    else bdom_remove_attr(node, "style");
    invalidate_for_node(node);
}

/* ------------------------------------------------------------------ */
/* form value helpers                                                  */
/* ------------------------------------------------------------------ */

const char* bengine_get_value(bnode_t* node) {
    if (!node || node->type != BNODE_ELEMENT) return "";
    if (bform_control_type(node) == BENGINE_CTRL_NONE) return "";
    return bform_get_value(node);
}

int bengine_set_value(bnode_t* node, const char* value) {
    if (!node || node->type != BNODE_ELEMENT) return 0;
    int r = bform_set_value(node, value);
    if (r) invalidate_for_node(node);
    return r;
}

int bengine_get_checked(bnode_t* node) {
    if (!node || node->type != BNODE_ELEMENT) return 0;
    return bform_get_checked(node);
}

void bengine_set_checked(bnode_t* node, int checked) {
    if (!node || node->type != BNODE_ELEMENT) return;
    bform_set_checked(node->doc, node, checked);
}

int bengine_is_control(const bnode_t* node) {
    return bform_control_type(node) != BENGINE_CTRL_NONE;
}

int bengine_control_type(const bnode_t* node) {
    return bform_control_type(node);
}
