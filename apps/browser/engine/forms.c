/* Form control state, editing, hit activation and submission. */
#include "forms.h"
#include "style.h"
#include "font.h"
#include "utf8.h"
#include <stdlib.h>
#include <string.h>

typedef struct bforms_ctx {
    bdoc_t* doc;
    bform_state_t* states;
    bnode_t* focused;
    bnode_t* pending_submitter;
} bforms_ctx_t;

static int fstr_eq_ci(const char* a, const char* b) {
    if (!a || !b) return 0;
    return bdom_strcasecmp(a, b) == 0;
}

static bforms_ctx_t* forms_ctx(bdoc_t* doc, int create) {
    if (!doc) return NULL;
    bforms_ctx_t* ctx = (bforms_ctx_t*)doc->forms;
    if (ctx || !create) return ctx;
    ctx = (bforms_ctx_t*)calloc(1, sizeof(bforms_ctx_t));
    if (ctx) {
        ctx->doc = doc;
        doc->forms = ctx;
    }
    return ctx;
}

int bform_control_type(const bnode_t* node) {
    if (!node || node->type != BNODE_ELEMENT || !node->tag) return BENGINE_CTRL_NONE;
    const char* tag = node->tag;
    if (strcmp(tag, "textarea") == 0) return BENGINE_CTRL_TEXTAREA;
    if (strcmp(tag, "select") == 0) return BENGINE_CTRL_SELECT;
    if (strcmp(tag, "button") == 0) {
        const char* ty = bdom_get_attr(node, "type");
        if (ty && fstr_eq_ci(ty, "reset")) return BENGINE_CTRL_RESET;
        if (ty && fstr_eq_ci(ty, "button")) return BENGINE_CTRL_BUTTON;
        return BENGINE_CTRL_BUTTON_ELEM;
    }
    if (strcmp(tag, "input") == 0) {
        const char* ty = bdom_get_attr(node, "type");
        if (!ty || !ty[0]) ty = "text";
        if (fstr_eq_ci(ty, "password")) return BENGINE_CTRL_PASSWORD;
        if (fstr_eq_ci(ty, "search")) return BENGINE_CTRL_SEARCH;
        if (fstr_eq_ci(ty, "checkbox")) return BENGINE_CTRL_CHECKBOX;
        if (fstr_eq_ci(ty, "radio")) return BENGINE_CTRL_RADIO;
        if (fstr_eq_ci(ty, "submit")) return BENGINE_CTRL_SUBMIT;
        if (fstr_eq_ci(ty, "reset")) return BENGINE_CTRL_RESET;
        if (fstr_eq_ci(ty, "button")) return BENGINE_CTRL_BUTTON;
        if (fstr_eq_ci(ty, "hidden")) return BENGINE_CTRL_HIDDEN;
        if (fstr_eq_ci(ty, "image")) return BENGINE_CTRL_IMAGE;
        if (fstr_eq_ci(ty, "text") || fstr_eq_ci(ty, "email") || fstr_eq_ci(ty, "url") ||
            fstr_eq_ci(ty, "tel") || fstr_eq_ci(ty, "number") || fstr_eq_ci(ty, "date") ||
            fstr_eq_ci(ty, "time") || fstr_eq_ci(ty, "datetime-local") || fstr_eq_ci(ty, "month") ||
            fstr_eq_ci(ty, "week") || fstr_eq_ci(ty, "file") || fstr_eq_ci(ty, "color") ||
            fstr_eq_ci(ty, "range")) return BENGINE_CTRL_TEXT;
        return BENGINE_CTRL_OTHER_INPUT;
    }
    return BENGINE_CTRL_NONE;
}

int bform_is_control(const bnode_t* node) { return bform_control_type(node) != BENGINE_CTRL_NONE; }

int bform_is_text_control(const bnode_t* node) {
    int t = bform_control_type(node);
    return t == BENGINE_CTRL_TEXT || t == BENGINE_CTRL_PASSWORD || t == BENGINE_CTRL_SEARCH ||
           t == BENGINE_CTRL_TEXTAREA || t == BENGINE_CTRL_OTHER_INPUT;
}

int bform_is_disabled(const bnode_t* node) {
    if (!node || node->type != BNODE_ELEMENT) return 0;
    return bdom_has_attr(node, "disabled");
}

static int is_submit_ctrl(int t) {
    return t == BENGINE_CTRL_SUBMIT || t == BENGINE_CTRL_IMAGE || t == BENGINE_CTRL_BUTTON_ELEM;
}

int bform_password(const bnode_t* node) { return bform_control_type(node) == BENGINE_CTRL_PASSWORD; }

const char* bform_placeholder(const bnode_t* node) {
    const char* p = bdom_get_attr(node, "placeholder");
    return p ? p : "";
}

int bform_maxlength(const bnode_t* node) {
    const char* m = bdom_get_attr(node, "maxlength");
    if (!m || !m[0]) return -1;
    int v = 0, digits = 0;
    for (const char* p = m; *p; ++p) {
        if (*p < '0' || *p > '9') break;
        if (v < 1000000) v = v * 10 + (*p - '0');
        digits++;
    }
    return digits ? v : -1;
}

/* ---- option helpers ---- */

static int select_count_rec(bnode_t* n, int depth) {
    if (depth > 32) return 0;
    int count = 0;
    for (; n; n = n->next) {
        if (n->type != BNODE_ELEMENT) continue;
        if (strcmp(n->tag, "option") == 0) count++;
        else if (strcmp(n->tag, "select") != 0) count += select_count_rec(n->first_child, depth + 1);
    }
    return count;
}

static bnode_t* select_find_rec(bnode_t* n, int* idx, int target, int depth) {
    if (depth > 32) return NULL;
    for (; n; n = n->next) {
        if (n->type != BNODE_ELEMENT) continue;
        if (strcmp(n->tag, "option") == 0) {
            if (*idx == target) return n;
            (*idx)++;
        } else if (strcmp(n->tag, "select") != 0) {
            bnode_t* r = select_find_rec(n->first_child, idx, target, depth + 1);
            if (r) return r;
        }
    }
    return NULL;
}

int bform_select_count(const bnode_t* select) {
    if (!select) return 0;
    return select_count_rec(select->first_child, 0);
}

bnode_t* bform_select_option(const bnode_t* select, int idx) {
    if (!select || idx < 0) return NULL;
    int i = 0;
    return select_find_rec(select->first_child, &i, idx, 0);
}

bnode_t* bform_option_at_index(bnode_t* select, int idx) {
    return bform_select_option(select, idx);
}

/* Collapse whitespace and trim text; returns malloc'ed string. */
static char* collapse_trim(const char* s) {
    if (!s) return bdom_strdup("");
    size_t n = strlen(s);
    char* out = (char*)malloc(n + 1);
    if (!out) return NULL;
    size_t o = 0;
    int pending_space = 0;
    for (const char* p = s; *p; ++p) {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\f') {
            if (o) pending_space = 1;
        } else {
            if (pending_space) { out[o++] = ' '; pending_space = 0; }
            out[o++] = *p;
        }
    }
    out[o] = 0;
    return out;
}

char* bform_option_value(bnode_t* option) {
    if (!option) return bdom_strdup("");
    const char* v = bdom_get_attr(option, "value");
    if (v) return bdom_strdup(v);
    char* raw = bdom_text_content(option);
    if (!raw) return bdom_strdup("");
    char* c = collapse_trim(raw);
    free(raw);
    return c ? c : bdom_strdup("");
}

/* ---- state initialisation / reset ---- */

static void state_load_from_dom(bdoc_t* doc, bnode_t* node, bform_state_t* st) {
    (void)doc;
    int type = bform_control_type(node);
    free(st->value);
    st->value = NULL;
    st->checked = 0;
    st->selected = -1;
    if (type == BENGINE_CTRL_TEXTAREA) {
        char* raw = bdom_text_content(node);
        if (!raw) raw = bdom_strdup("");
        /* normalize CRLF -> LF */
        size_t n = strlen(raw);
        char* out = (char*)malloc(n + 1);
        if (!out) { st->value = raw; }
        else {
            size_t o = 0;
            for (size_t i = 0; i < n; ++i) {
                if (raw[i] == '\r') {
                    if (i + 1 < n && raw[i + 1] == '\n') continue;
                    out[o++] = '\n';
                } else out[o++] = raw[i];
            }
            out[o] = 0;
            free(raw);
            st->value = out;
        }
    } else if (type == BENGINE_CTRL_SELECT) {
        int count = bform_select_count(node);
        int sel = -1;
        for (int i = 0; i < count; ++i) {
            bnode_t* opt = bform_select_option(node, i);
            if (opt && bdom_has_attr(opt, "selected")) { sel = i; break; }
        }
        if (sel < 0 && count > 0) sel = 0;
        st->selected = sel;
        if (sel >= 0) {
            bnode_t* opt = bform_select_option(node, sel);
            st->value = bform_option_value(opt);
        } else st->value = bdom_strdup("");
    } else if (type == BENGINE_CTRL_CHECKBOX || type == BENGINE_CTRL_RADIO) {
        st->checked = bdom_has_attr(node, "checked");
        const char* v = bdom_get_attr(node, "value");
        st->value = bdom_strdup(v ? v : "on");
    } else if (type == BENGINE_CTRL_BUTTON_ELEM || type == BENGINE_CTRL_SUBMIT ||
               type == BENGINE_CTRL_RESET || type == BENGINE_CTRL_BUTTON ||
               type == BENGINE_CTRL_IMAGE) {
        const char* v = bdom_get_attr(node, "value");
        st->value = bdom_strdup(v ? v : "");
    } else {
        const char* v = bdom_get_attr(node, "value");
        st->value = bdom_strdup(v ? v : "");
    }
    if (!st->value) st->value = bdom_strdup("");
    st->caret = st->anchor = (int)strlen(st->value);
}

bform_state_t* bform_ensure_state(bdoc_t* doc, bnode_t* node) {
    if (!node || node->type != BNODE_ELEMENT) return NULL;
    if (node->form) return (bform_state_t*)node->form;
    int type = bform_control_type(node);
    if (type == BENGINE_CTRL_NONE) return NULL;
    if (!doc) doc = node->doc;
    if (!doc) return NULL;
    bforms_ctx_t* ctx = forms_ctx(doc, 1);
    if (!ctx) return NULL;
    bform_state_t* st = (bform_state_t*)calloc(1, sizeof(bform_state_t));
    if (!st) return NULL;
    st->node = node;
    state_load_from_dom(doc, node, st);
    st->next = ctx->states;
    ctx->states = st;
    node->form = st;
    return st;
}

bform_state_t* bform_peek_state(const bnode_t* node) {
    return (node && node->type == BNODE_ELEMENT) ? (bform_state_t*)node->form : NULL;
}

void bforms_node_removed(bnode_t* node) {
    if (!node) return;
    if (!node->form) return;
    bdoc_t* doc = node->doc;
    bforms_ctx_t* ctx = doc ? (bforms_ctx_t*)doc->forms : NULL;
    if (ctx) {
        if (ctx->focused == node) ctx->focused = NULL;
        if (ctx->pending_submitter == node) ctx->pending_submitter = NULL;
        bform_state_t* prev = NULL;
        for (bform_state_t* s = ctx->states; s; prev = s, s = s->next) {
            if (s == node->form) {
                if (prev) prev->next = s->next;
                else ctx->states = s->next;
                break;
            }
        }
    }
    bform_state_t* st = (bform_state_t*)node->form;
    free(st->value);
    free(st);
    node->form = NULL;
}

void bforms_doc_free(bdoc_t* doc) {
    if (!doc || !doc->forms) return;
    bforms_ctx_t* ctx = (bforms_ctx_t*)doc->forms;
    bform_state_t* s = ctx->states;
    while (s) {
        bform_state_t* n = s->next;
        if (s->node) s->node->form = NULL;
        free(s->value);
        free(s);
        s = n;
    }
    free(ctx);
    doc->forms = NULL;
}

/* ---- values ---- */

const char* bform_get_value(bnode_t* node) {
    if (!node) return "";
    bform_state_t* st = bform_ensure_state(node->doc, node);
    return (st && st->value) ? st->value : "";
}

static void radio_uncheck_others(bdoc_t* doc, bnode_t* node) {
    if (!doc || !node) return;
    const char* name = bdom_get_attr(node, "name");
    if (!name || !name[0]) return;
    bnode_t* target_form = bform_owner_form(node);
    bnode_t* stack[256];
    int sp = 0;
    if (doc->root) stack[sp++] = doc->root;
    while (sp > 0) {
        bnode_t* n = stack[--sp];
        if (n->type == BNODE_ELEMENT && n != node && bform_control_type(n) == BENGINE_CTRL_RADIO) {
            const char* nn = bdom_get_attr(n, "name");
            if (nn && strcmp(nn, name) == 0 && bform_owner_form(n) == target_form) {
                bform_state_t* st = bform_ensure_state(doc, n);
                if (st) st->checked = 0;
            }
        }
        for (bnode_t* c = n->first_child; c; c = c->next) {
            if (sp < 256) stack[sp++] = c;
        }
    }
}

void bform_set_checked(bdoc_t* doc, bnode_t* node, int checked) {
    if (!node) return;
    int type = bform_control_type(node);
    if (type != BENGINE_CTRL_CHECKBOX && type != BENGINE_CTRL_RADIO) return;
    bform_state_t* st = bform_ensure_state(doc ? doc : node->doc, node);
    if (!st) return;
    if (checked && type == BENGINE_CTRL_RADIO) radio_uncheck_others(doc ? doc : node->doc, node);
    st->checked = checked ? 1 : 0;
    if (doc && doc->mutation != 0xFFFFFFFFu) doc->mutation++;
}

int bform_get_checked(bnode_t* node) {
    if (!node) return 0;
    bform_state_t* st = bform_ensure_state(node->doc, node);
    return st ? st->checked : 0;
}

int bform_set_value(bnode_t* node, const char* value) {
    if (!node) return 0;
    if (!value) value = "";
    int type = bform_control_type(node);
    if (type == BENGINE_CTRL_NONE) return 0;
    bform_state_t* st = bform_ensure_state(node->doc, node);
    if (!st) return 0;
    int changed = 0;
    if (type == BENGINE_CTRL_SELECT) {
        int count = bform_select_count(node);
        int found = -1;
        for (int i = 0; i < count; ++i) {
            bnode_t* opt = bform_select_option(node, i);
            if (!opt) continue;
            const char* ov = bdom_get_attr(opt, "value");
            int match = 0;
            if (ov && strcmp(ov, value) == 0) match = 1;
            else {
                char* raw = bdom_text_content(opt);
                if (raw) {
                    char* c = collapse_trim(raw);
                    if (c && strcmp(c, value) == 0) match = 1;
                    free(c);
                    free(raw);
                }
            }
            if (match) { found = i; break; }
        }
        if (found >= 0) {
            if (st->selected != found || !st->value || strcmp(st->value, value) != 0) changed = 1;
            st->selected = found;
            free(st->value);
            st->value = bform_option_value(bform_select_option(node, found));
            if (!st->value) st->value = bdom_strdup("");
        }
    } else {
        if (!st->value || strcmp(st->value, value) != 0) changed = 1;
        char* nv = bdom_strdup(value);
        if (nv) {
            free(st->value);
            st->value = nv;
            int len = (int)strlen(nv);
            if (st->caret > len) st->caret = len;
            if (st->anchor > len) st->anchor = len;
        }
    }
    if (changed && node->doc && node->doc->mutation != 0xFFFFFFFFu) node->doc->mutation++;
    return changed;
}

int bform_control_checked(const bnode_t* node) {
    bform_state_t* st = bform_peek_state(node);
    return st ? st->checked : 0;
}

int bform_control_focused(const bnode_t* node) {
    if (!node || node->type != BNODE_ELEMENT || !node->doc) return 0;
    bforms_ctx_t* ctx = forms_ctx(node->doc, 0);
    return ctx && ctx->focused == node;
}

/* ---- focus ---- */

int bform_focus(bdoc_t* doc, bnode_t* node) {
    if (!doc || !node) return 0;
    int type = bform_control_type(node);
    if (type == BENGINE_CTRL_NONE || type == BENGINE_CTRL_HIDDEN) return 0;
    if (bform_is_disabled(node)) return 0;
    bforms_ctx_t* ctx = forms_ctx(doc, 1);
    if (!ctx) return 0;
    bform_state_t* st = bform_ensure_state(doc, node);
    if (!st) return 0;
    if (ctx->focused == node) return 1;
    if (ctx->focused) {
        bform_state_t* old = bform_peek_state(ctx->focused);
        if (old) old->focused = 0;
    }
    ctx->focused = node;
    st->focused = 1;
    if (bform_is_text_control(node)) {
        st->caret = st->anchor = (int)strlen(st->value);
    }
    return 1;
}

void bform_blur(bdoc_t* doc) {
    bforms_ctx_t* ctx = forms_ctx(doc, 0);
    if (!ctx) return;
    if (ctx->focused) {
        bform_state_t* old = bform_peek_state(ctx->focused);
        if (old) old->focused = 0;
    }
    ctx->focused = NULL;
}

bnode_t* bform_focused(bdoc_t* doc) {
    bforms_ctx_t* ctx = forms_ctx(doc, 0);
    return ctx ? ctx->focused : NULL;
}

bnode_t* bform_pending_submitter(bdoc_t* doc) {
    bforms_ctx_t* ctx = forms_ctx(doc, 0);
    return ctx ? ctx->pending_submitter : NULL;
}

/* ---- text measurement helpers ---- */

static int font_px(const bnode_t* node) {
    float fs = (node && node->style) ? node->style->font_size : 16.0f;
    return bfont_px_size(fs);
}
static int font_bold(const bnode_t* node) {
    return node && node->style && node->style->font_weight >= 600;
}

static float text_width(const char* s, int len, int px, int bold) {
    if (len <= 0) return 0;
    return bfont_text_width(s, (size_t)len, px, bold);
}

static int offset_for_x(const char* text, float x, int px, int bold) {
    if (!text) return 0;
    size_t len = strlen(text);
    float acc = 0;
    size_t i = 0;
    while (i < len) {
        uint32_t cp;
        int n = butf8_decode(text + i, len - i, &cp);
        if (n <= 0) break;
        float w = bfont_char_width(cp, px, bold);
        if (acc + w * 0.5f >= x) break;
        acc += w;
        i += (size_t)n;
    }
    return (int)i;
}

float bform_text_scroll_x(bnode_t* node, float inner_w, float* caret_x_out) {
    bform_state_t* st = bform_peek_state(node);
    if (!st || !st->value) { if (caret_x_out) *caret_x_out = 0; return 0; }
    int len = (int)strlen(st->value);
    int caret = st->caret;
    if (caret < 0) caret = 0;
    if (caret > len) caret = len;
    int px = font_px(node), bold = font_bold(node);
    float cx = text_width(st->value, caret, px, bold);
    if (caret_x_out) *caret_x_out = cx;
    if (!bform_control_focused(node)) return 0;
    if (inner_w < 4) inner_w = 4;
    float scroll = cx - inner_w + 2.0f;
    if (scroll < 0) scroll = 0;
    return scroll;
}

/* ---- label ---- */

int bform_label(bnode_t* node, char* buf, size_t cap) {
    if (!buf || !cap) return 0;
    buf[0] = 0;
    if (!node) return 0;
    int type = bform_control_type(node);
    const char* src = NULL;
    char* owned = NULL;
    if (type == BENGINE_CTRL_BUTTON_ELEM) {
        char* raw = bdom_text_content(node);
        owned = raw ? collapse_trim(raw) : NULL;
        free(raw);
        src = owned ? owned : "";
    } else if (type == BENGINE_CTRL_SELECT) {
        bform_state_t* st = bform_ensure_state(node->doc, node);
        src = (st && st->value) ? st->value : "";
    } else if (type == BENGINE_CTRL_SUBMIT || type == BENGINE_CTRL_RESET ||
               type == BENGINE_CTRL_BUTTON || type == BENGINE_CTRL_IMAGE) {
        const char* v = bdom_get_attr(node, "value");
        if (type == BENGINE_CTRL_IMAGE) {
            const char* alt = bdom_get_attr(node, "alt");
            if (alt && alt[0]) v = alt;
        }
        if (!v || !v[0]) {
            if (type == BENGINE_CTRL_SUBMIT) v = "Submit";
            else if (type == BENGINE_CTRL_RESET) v = "Reset";
            else v = "";
        }
        src = v;
    } else {
        return 0;
    }
    if (src) {
        size_t n = strlen(src);
        if (n >= cap) {
            n = cap - 1;
            /* do not cut UTF-8 sequence in the middle */
            while (n > 0 && (((unsigned char)src[n]) & 0xC0u) == 0x80u) --n;
        }
        memcpy(buf, src, n);
        buf[n] = 0;
    }
    free(owned);
    return 1;
}

/* ---- keyboard editing ---- */

static int utf8_count(const char* s, int len) {
    int count = 0;
    int i = 0;
    while (i < len) {
        uint32_t cp;
        int n = butf8_decode(s + i, (size_t)(len - i), &cp);
        if (n <= 0) break;
        i += n;
        count++;
    }
    return count;
}

static int state_delete_selection(bform_state_t* st) {
    if (!st || !st->value) return 0;
    int a = st->anchor, b = st->caret;
    if (a > b) { int t = a; a = b; b = t; }
    int len = (int)strlen(st->value);
    if (a < 0) a = 0;
    if (b > len) b = len;
    if (a == b) return 0;
    memmove(st->value + a, st->value + b, (size_t)(len - b) + 1);
    st->caret = st->anchor = a;
    return 1;
}

static int state_insert_text(bform_state_t* st, const char* text, int multiline, int maxlen) {
    if (!st || !text) return 0;
    /* normalize inserted text */
    size_t n = strlen(text);
    char* clean = (char*)malloc(n * 2 + 1);
    if (!clean) return 0;
    size_t cl = 0;
    for (size_t i = 0; i < n; ++i) {
        char c = text[i];
        if (c == '\r') {
            if (i + 1 < n && text[i + 1] == '\n') continue;
            c = '\n';
        }
        if ((c == '\n' || c == '\t') && !multiline) {
            if (c == '\n') continue;
            c = ' ';
        }
        if ((unsigned char)c < 0x20 && c != '\n' && c != '\t') continue;
        clean[cl++] = c;
    }
    clean[cl] = 0;
    if (cl == 0) { free(clean); return 0; }
    if (maxlen >= 0) {
        int len0 = (int)strlen(st->value);
        int a = st->anchor < st->caret ? st->anchor : st->caret;
        int b = st->anchor < st->caret ? st->caret : st->anchor;
        int remaining = len0 - (b - a);
        int cur_chars = utf8_count(st->value, remaining);
        int add_chars = utf8_count(clean, (int)cl);
        if (cur_chars + add_chars > maxlen) {
            free(clean);
            return 0;
        }
    }
    state_delete_selection(st);
    int len = (int)strlen(st->value);
    int caret = st->caret;
    if (caret < 0) caret = 0;
    if (caret > len) caret = len;
    char* nv = (char*)realloc(st->value, (size_t)len + cl + 1);
    if (!nv) { free(clean); return 0; }
    memmove(nv + caret + cl, nv + caret, (size_t)(len - caret) + 1);
    memcpy(nv + caret, clean, cl);
    free(clean);
    st->value = nv;
    st->caret = st->anchor = caret + (int)cl;
    return 1;
}

static int line_bounds(const char* s, int caret, int* line_start, int* line_end) {
    int len = (int)strlen(s);
    if (caret < 0) caret = 0;
    if (caret > len) caret = len;
    int start = caret;
    while (start > 0 && s[start - 1] != '\n') --start;
    int end = caret;
    while (end < len && s[end] != '\n') ++end;
    *line_start = start;
    *line_end = end;
    return len;
}

int bform_key(bdoc_t* doc, int key, const char* utf8_text, int ctrl, int shift) {
    bforms_ctx_t* ctx = forms_ctx(doc, 0);
    if (!ctx || !ctx->focused) return 0;
    bnode_t* node = ctx->focused;
    int type = bform_control_type(node);
    bform_state_t* st = bform_ensure_state(doc, node);
    if (!st) return 0;
    int flags = BFORM_KEY_HANDLED;

    if (type == BENGINE_CTRL_SELECT) {
        int count = bform_select_count(node);
        int sel = st->selected;
        if (key == BENGINE_KEY_UP) sel--;
        else if (key == BENGINE_KEY_DOWN) sel++;
        else if (key == BENGINE_KEY_HOME) sel = 0;
        else if (key == BENGINE_KEY_END) sel = count - 1;
        else if (key == BENGINE_KEY_SPACE) {
            if (count > 0) sel = (sel + 1) % count;
        } else if (key == BENGINE_KEY_ENTER) {
            bnode_t* form = bform_owner_form(node);
            if (form) {
                ctx->pending_submitter = bform_default_submitter(doc, form);
                return flags | BFORM_KEY_SUBMIT;
            }
            return flags;
        } else return 0;
        if (count <= 0) return flags;
        if (sel < 0) sel = 0;
        if (sel >= count) sel = count - 1;
        if (sel != st->selected) {
            st->selected = sel;
            free(st->value);
            st->value = bform_option_value(bform_select_option(node, sel));
            if (!st->value) st->value = bdom_strdup("");
            flags |= BFORM_KEY_CHANGED;
        }
        return flags;
    }

    if (type == BENGINE_CTRL_CHECKBOX || type == BENGINE_CTRL_RADIO) {
        if (key == BENGINE_KEY_SPACE || key == BENGINE_KEY_ENTER) {
            if (type == BENGINE_CTRL_RADIO) bform_set_checked(doc, node, 1);
            else bform_set_checked(doc, node, !st->checked);
            flags |= BFORM_KEY_CHANGED;
        } else { flags = 0; }
        return flags;
    }

    if (is_submit_ctrl(type)) {
        if (key == BENGINE_KEY_ENTER || key == BENGINE_KEY_SPACE) {
            ctx->pending_submitter = node;
            flags |= BFORM_KEY_SUBMIT | BFORM_KEY_CHANGED;
        } else flags = 0;
        return flags;
    }
    if (type == BENGINE_CTRL_RESET) {
        if (key == BENGINE_KEY_ENTER || key == BENGINE_KEY_SPACE) {
            bnode_t* form = bform_owner_form(node);
            if (form) bform_reset(doc, form);
            flags |= BFORM_KEY_CHANGED;
        } else flags = 0;
        return flags;
    }
    if (type == BENGINE_CTRL_BUTTON) {
        return (key == BENGINE_KEY_ENTER || key == BENGINE_KEY_SPACE) ? flags : 0;
    }
    if (!bform_is_text_control(node)) return 0;
    int multiline = (type == BENGINE_CTRL_TEXTAREA);
    int maxlen = bform_maxlength(node);
    int len = (int)strlen(st->value);

    if (key == BENGINE_KEY_CHAR) {
        if (!utf8_text || !utf8_text[0]) return flags;
        if (state_insert_text(st, utf8_text, multiline, maxlen)) flags |= BFORM_KEY_CHANGED;
        return flags;
    }
    if (key == BENGINE_KEY_SPACE) {
        if (state_insert_text(st, " ", multiline, maxlen)) flags |= BFORM_KEY_CHANGED;
        return flags;
    }
    if (key == BENGINE_KEY_BACKSPACE) {
        if (st->anchor != st->caret) {
            if (state_delete_selection(st)) flags |= BFORM_KEY_CHANGED;
        } else if (st->caret > 0) {
            int prev = butf8_prev(st->value, st->caret);
            memmove(st->value + prev, st->value + st->caret, (size_t)(len - st->caret) + 1);
            st->caret = st->anchor = prev;
            flags |= BFORM_KEY_CHANGED;
        }
        return flags;
    }
    if (key == BENGINE_KEY_DELETE) {
        if (st->anchor != st->caret) {
            if (state_delete_selection(st)) flags |= BFORM_KEY_CHANGED;
        } else if (st->caret < len) {
            int nxt = butf8_next(st->value, st->caret, len);
            memmove(st->value + st->caret, st->value + nxt, (size_t)(len - nxt) + 1);
            st->anchor = st->caret;
            flags |= BFORM_KEY_CHANGED;
        }
        return flags;
    }
    if (key == BENGINE_KEY_ENTER) {
        if (multiline) {
            if (state_insert_text(st, "\n", 1, maxlen)) flags |= BFORM_KEY_CHANGED;
            return flags;
        }
        bnode_t* form = bform_owner_form(node);
        if (form) {
            ctx->pending_submitter = bform_default_submitter(doc, form);
            return flags | BFORM_KEY_SUBMIT;
        }
        return flags;
    }
    if (key == BENGINE_KEY_LEFT || key == BENGINE_KEY_RIGHT ||
        key == BENGINE_KEY_HOME || key == BENGINE_KEY_END ||
        key == BENGINE_KEY_UP || key == BENGINE_KEY_DOWN) {
        int old = st->caret;
        int nc = old;
        if (key == BENGINE_KEY_LEFT) {
            if (st->anchor != st->caret && !shift) {
                nc = st->anchor < st->caret ? st->anchor : st->caret;
            } else if (ctrl) {
                int p = old;
                while (p > 0 && st->value[p - 1] == ' ') --p;
                while (p > 0 && st->value[p - 1] != ' ' && st->value[p - 1] != '\n') --p;
                nc = p;
            } else nc = butf8_prev(st->value, old);
        } else if (key == BENGINE_KEY_RIGHT) {
            if (st->anchor != st->caret && !shift) {
                nc = st->anchor > st->caret ? st->anchor : st->caret;
            } else if (ctrl) {
                int p = old;
                while (p < len && st->value[p] == ' ') ++p;
                while (p < len && st->value[p] != ' ' && st->value[p] != '\n') ++p;
                nc = p;
            } else nc = butf8_next(st->value, old, len);
        } else if (key == BENGINE_KEY_HOME) {
            if (multiline) { int ls, le; line_bounds(st->value, old, &ls, &le); nc = ls; }
            else nc = 0;
        } else if (key == BENGINE_KEY_END) {
            if (multiline) { int ls, le; line_bounds(st->value, old, &ls, &le); nc = le; }
            else nc = len;
        } else if (key == BENGINE_KEY_UP || key == BENGINE_KEY_DOWN) {
            if (!multiline) return 0;
            int ls, le;
            line_bounds(st->value, old, &ls, &le);
            int col = old - ls;
            if (key == BENGINE_KEY_UP) {
                if (ls == 0) nc = 0;
                else {
                    int pls, ple;
                    line_bounds(st->value, ls - 1, &pls, &ple);
                    int t = pls + col;
                    if (t > ple) t = ple;
                    nc = t;
                }
            } else {
                if (le >= len) nc = len;
                else {
                    int nls, nle;
                    line_bounds(st->value, le + 1, &nls, &nle);
                    int t = nls + col;
                    if (t > nle) t = nle;
                    nc = t;
                }
            }
        }
        if (shift) {
            if (st->anchor == old && st->anchor == st->caret) st->anchor = old;
            st->caret = nc;
        } else {
            st->caret = st->anchor = nc;
        }
        if (nc != old || shift) flags |= BFORM_KEY_CHANGED;
        return flags;
    }
    return 0;
}

/* ---- mouse activation ---- */

int bform_click(bdoc_t* doc, bnode_t* node, float x_content, float y_content,
                float inner_w, bnode_t** submitter_out) {
    if (submitter_out) *submitter_out = NULL;
    if (!doc || !node) return 0;
    int type = bform_control_type(node);
    if (type == BENGINE_CTRL_NONE || type == BENGINE_CTRL_HIDDEN) return 0;
    if (bform_is_disabled(node)) return 0;
    bforms_ctx_t* ctx = forms_ctx(doc, 1);
    if (!ctx) return 0;
    bform_state_t* st = bform_ensure_state(doc, node);
    if (!st) return 0;

    if (type == BENGINE_CTRL_CHECKBOX) {
        st->checked = !st->checked;
        bform_focus(doc, node);
        return BFORM_CLICK_CHANGED;
    }
    if (type == BENGINE_CTRL_RADIO) {
        bform_set_checked(doc, node, 1);
        bform_focus(doc, node);
        return BFORM_CLICK_CHANGED;
    }
    if (type == BENGINE_CTRL_SELECT) {
        int count = bform_select_count(node);
        if (count > 0) {
            int sel = (st->selected < 0 ? 0 : st->selected + 1);
            if (sel >= count) sel = 0;
            st->selected = sel;
            free(st->value);
            st->value = bform_option_value(bform_select_option(node, sel));
            if (!st->value) st->value = bdom_strdup("");
        }
        bform_focus(doc, node);
        return BFORM_CLICK_CHANGED;
    }
    if (type == BENGINE_CTRL_RESET) {
        bnode_t* form = bform_owner_form(node);
        if (form) bform_reset(doc, form);
        bform_focus(doc, node);
        return BFORM_CLICK_CHANGED;
    }
    if (is_submit_ctrl(type)) {
        bform_focus(doc, node);
        ctx->pending_submitter = node;
        if (submitter_out) *submitter_out = node;
        return BFORM_CLICK_SUBMIT;
    }
    if (type == BENGINE_CTRL_BUTTON) {
        bform_focus(doc, node);
        return BFORM_CLICK_CHANGED;
    }
    if (bform_is_text_control(node)) {
        bform_focus(doc, node);
        int px = font_px(node), bold = font_bold(node);
        if (type == BENGINE_CTRL_TEXTAREA) {
            /* map click to line/column using the style line-height */
            float lh = (node->style && node->style->line_height > 4.0f) ? node->style->line_height : 19.0f;
            int target_line = (int)(y_content / lh);
            if (target_line < 0) target_line = 0;
            int line = 0, line_start = 0;
            int len = (int)strlen(st->value);
            int p = 0;
            while (p < len && line < target_line) {
                if (st->value[p] == '\n') { line++; line_start = p + 1; }
                p++;
            }
            int line_end = line_start;
            while (line_end < len && st->value[line_end] != '\n') line_end++;
            int col = offset_for_x(st->value + line_start, x_content, px, bold);
            if (line_start + col > line_end) col = line_end - line_start;
            st->caret = st->anchor = line_start + col;
        } else {
            float caret_x = 0;
            float scroll = bform_text_scroll_x(node, inner_w, &caret_x);
            int off = offset_for_x(st->value, x_content + scroll, px, bold);
            int len = (int)strlen(st->value);
            if (off > len) off = len;
            st->caret = st->anchor = off;
        }
        return BFORM_CLICK_CHANGED;
    }
    bform_focus(doc, node);
    return BFORM_CLICK_CHANGED;
}

/* ---- forms ---- */

bnode_t* bform_owner_form(bnode_t* node) {
    if (!node) return NULL;
    if (node->type == BNODE_ELEMENT) {
        const char* fid = bdom_get_attr(node, "form");
        if (fid && fid[0] && node->doc) {
            bnode_t* f = bdom_get_element_by_id(node->doc->root, fid);
            if (f && f->type == BNODE_ELEMENT && f->tag && strcmp(f->tag, "form") == 0) return f;
        }
    }
    for (bnode_t* p = node->parent; p; p = p->parent) {
        if (p->type == BNODE_ELEMENT && p->tag && strcmp(p->tag, "form") == 0) return p;
    }
    return NULL;
}

bnode_t* bform_default_submitter(bdoc_t* doc, bnode_t* form) {
    (void)doc;
    if (!form) return NULL;
    bnode_t* stack[256];
    int sp = 0;
    for (bnode_t* c = form->first_child; c; c = c->next) {
        if (sp < 256) stack[sp++] = c;
    }
    /* DFS in document order: use simple recursive-like queue with stack */
    while (sp > 0) {
        bnode_t* n = stack[--sp];
        if (n->type == BNODE_ELEMENT) {
            int t = bform_control_type(n);
            if (is_submit_ctrl(t) && !bform_is_disabled(n)) return n;
        }
        /* push children in reverse */
        bnode_t* kids[64];
        int nk = 0;
        for (bnode_t* c = n->first_child; c && nk < 64; c = c->next) kids[nk++] = c;
        for (int i = nk - 1; i >= 0; --i) if (sp < 256) stack[sp++] = kids[i];
    }
    return NULL;
}

static void reset_descendants(bdoc_t* doc, bnode_t* node) {
    for (bnode_t* c = node->first_child; c; c = c->next) {
        if (c->type != BNODE_ELEMENT) continue;
        if (bform_is_control(c)) {
            bform_state_t* st = bform_ensure_state(doc, c);
            if (st) state_load_from_dom(doc, c, st);
        }
        reset_descendants(doc, c);
    }
}

int bform_reset(bdoc_t* doc, bnode_t* form) {
    if (!doc || !form) return -1;
    reset_descendants(doc, form);
    if (doc->mutation != 0xFFFFFFFFu) doc->mutation++;
    return 0;
}

/* ---- submission encoding ---- */

typedef struct fbuf {
    char* data;
    size_t len, cap;
    int oom;
} fbuf_t;

static void fbuf_need(fbuf_t* b, size_t extra) {
    if (b->oom) return;
    if (b->len + extra + 1 <= b->cap) return;
    size_t nc = b->cap ? b->cap * 2 : 128;
    while (nc < b->len + extra + 1) nc *= 2;
    char* nd = (char*)realloc(b->data, nc);
    if (!nd) { b->oom = 1; return; }
    b->data = nd;
    b->cap = nc;
}

static void fbuf_putc(fbuf_t* b, char c) {
    fbuf_need(b, 1);
    if (b->oom) return;
    b->data[b->len++] = c;
    b->data[b->len] = 0;
}

static void fbuf_puts(fbuf_t* b, const char* s) {
    size_t n = strlen(s);
    fbuf_need(b, n);
    if (b->oom) return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

static int url_unreserved(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.' || c == '~' || c == '*';
}

static void url_encode_to(fbuf_t* b, const char* s) {
    static const char hex[] = "0123456789ABCDEF";
    if (!s) return;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        unsigned char c = *p;
        if (c == '\n') { fbuf_puts(b, "%0D%0A"); continue; }
        if (c == '\r') {
            if (p[1] == '\n') continue;
            fbuf_puts(b, "%0D");
            continue;
        }
        if (url_unreserved(c)) { fbuf_putc(b, (char)c); continue; }
        if (c == ' ') { fbuf_putc(b, '+'); continue; }
        char tmp[3];
        tmp[0] = '%'; tmp[1] = hex[c >> 4]; tmp[2] = hex[c & 15];
        fbuf_need(b, 3);
        if (b->oom) return;
        memcpy(b->data + b->len, tmp, 3);
        b->len += 3;
        b->data[b->len] = 0;
    }
}

void bform_url_encode(char* dst, size_t cap, const char* src) {
    /* percent-encode everything except RFC 3986 unreserved characters */
    static const char hex[] = "0123456789ABCDEF";
    if (!dst || !cap) return;
    size_t o = 0;
    if (!src) { dst[0] = 0; return; }
    for (const unsigned char* p = (const unsigned char*)src; *p; ++p) {
        unsigned char c = *p;
        int unres = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.' || c == '~';
        if (unres) {
            if (o + 1 >= cap) break;
            dst[o++] = (char)c;
        } else {
            if (o + 3 >= cap) break;
            dst[o++] = '%'; dst[o++] = hex[c >> 4]; dst[o++] = hex[c & 15];
        }
    }
    dst[o] = 0;
}

static void append_field(fbuf_t* b, int* first, const char* name, const char* value) {
    if (!name || !name[0]) return;
    if (!*first) fbuf_putc(b, '&');
    *first = 0;
    url_encode_to(b, name);
    fbuf_putc(b, '=');
    url_encode_to(b, value ? value : "");
}

static void collect_fields(bdoc_t* doc, bnode_t* node, bnode_t* form, bnode_t* submitter,
                           fbuf_t* b, int* first, int depth) {
    if (depth > 128) return;
    for (bnode_t* c = node->first_child; c; c = c->next) {
        if (c->type != BNODE_ELEMENT) continue;
        int t = bform_control_type(c);
        if (t != BENGINE_CTRL_NONE) {
            const char* name = bdom_get_attr(c, "name");
            int include = (name && name[0] && !bform_is_disabled(c) && bform_owner_form(c) == form);
            if (include) {
                if (t == BENGINE_CTRL_CHECKBOX || t == BENGINE_CTRL_RADIO) {
                    bform_state_t* st = bform_peek_state(c);
                    if (!st || !st->checked) include = 0;
                } else if (t == BENGINE_CTRL_SUBMIT || t == BENGINE_CTRL_IMAGE || t == BENGINE_CTRL_BUTTON_ELEM) {
                    if (c != submitter) include = 0;
                } else if (t == BENGINE_CTRL_RESET || t == BENGINE_CTRL_BUTTON) {
                    include = 0;
                }
            }
            if (include) {
                bform_state_t* st = bform_ensure_state(doc, c);
                const char* val = (st && st->value) ? st->value : "";
                if (t == BENGINE_CTRL_CHECKBOX || t == BENGINE_CTRL_RADIO) {
                    if (!st || !st->checked) { /* skip */ }
                    else append_field(b, first, name, val);
                } else if (t == BENGINE_CTRL_SUBMIT || t == BENGINE_CTRL_IMAGE || t == BENGINE_CTRL_BUTTON_ELEM) {
                    if (c == submitter) append_field(b, first, name, val);
                } else {
                    append_field(b, first, name, val);
                }
            }
        }
        if (strcmp(c->tag, "select") != 0) {
            collect_fields(doc, c, form, submitter, b, first, depth + 1);
        }
    }
}

int bform_submit(bdoc_t* doc, bnode_t* form, bnode_t* submitter, bengine_submit_t* out) {
    if (!doc || !out) return -1;
    memset(out, 0, sizeof(*out));
    if (!form && submitter) form = bform_owner_form(submitter);
    if (!form) return -1;
    if (form->type != BNODE_ELEMENT || !form->tag || strcmp(form->tag, "form") != 0) {
        /* Allow submission of a container that contains controls (JS form.submit on
         * custom elements is unusual; accept any element with controls). */
    }
    if (submitter && bform_owner_form(submitter) != form) submitter = NULL;
    fbuf_t b;
    memset(&b, 0, sizeof(b));
    int first = 1;
    collect_fields(doc, form, form, submitter, &b, &first, 0);
    if (b.oom) { free(b.data); return -1; }
    if (!b.data) {
        b.data = bdom_strdup("");
        if (!b.data) return -1;
    }
    size_t dlen = b.len;
    const char* method = submitter ? bdom_get_attr(submitter, "formmethod") : NULL;
    if (!method || !method[0]) method = bdom_get_attr(form, "method");
    int is_post = method && fstr_eq_ci(method, "post");
    strcpy(out->method, is_post ? "POST" : "GET");
    const char* action = submitter ? bdom_get_attr(submitter, "formaction") : NULL;
    if (!action || !action[0]) action = bdom_get_attr(form, "action");
    char actionbuf[BENGINE_URL_MAX];
    if (action) {
        size_t i = 0;
        while (action[i] && i + 1 < sizeof(actionbuf) && (action[i] == ' ' || action[i] == '\t' || action[i] == '\n' || action[i] == '\r')) ++i;
        size_t j = strlen(action);
        while (j > i && (action[j - 1] == ' ' || action[j - 1] == '\t' || action[j - 1] == '\n' || action[j - 1] == '\r')) --j;
        size_t n = j - i;
        if (n >= sizeof(actionbuf)) n = sizeof(actionbuf) - 1;
        memcpy(actionbuf, action + i, n);
        actionbuf[n] = 0;
    } else actionbuf[0] = 0;
    char resolved[BENGINE_URL_MAX];
    if (bdom_resolve_url(doc->base_url, actionbuf, resolved, sizeof(resolved)) != 0) {
        free(b.data);
        return -1;
    }
    strncpy(out->action, resolved, sizeof(out->action) - 1);
    out->action[sizeof(out->action) - 1] = 0;
    strncpy(out->url, resolved, sizeof(out->url) - 1);
    out->url[sizeof(out->url) - 1] = 0;
    out->data = b.data;
    out->data_len = dlen;
    strncpy(out->content_type, "application/x-www-form-urlencoded", sizeof(out->content_type) - 1);
    out->content_type[sizeof(out->content_type) - 1] = 0;
    if (!is_post && dlen > 0) {
        size_t ulen = strlen(out->url);
        char sep = strchr(out->url, '?') ? '&' : '?';
        if (ulen + 1 < sizeof(out->url)) {
            out->url[ulen++] = sep;
            out->url[ulen] = 0;
            size_t room = sizeof(out->url) - 1 - ulen;
            size_t copy = dlen < room ? dlen : room;
            memcpy(out->url + ulen, b.data, copy);
            out->url[ulen + copy] = 0;
        }
    }
    return 0;
}
