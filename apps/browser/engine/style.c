/* CSS parser, selector matching, cascade and computed styles. */
#include "style.h"
#include "utf8.h"
#include <stdlib.h>
#include <string.h>

/* Implemented in forms.c (kept as forward declarations to avoid a header cycle). */
int bform_control_checked(const bnode_t* node);
int bform_control_focused(const bnode_t* node);

/* ================================================================== */
/* Selectors                                                           */
/* ================================================================== */

typedef struct battr_sel {
    char* name;
    char* value;
    uint8_t op; /* 0 exists, 1 '=', 2 '~=', 3 '^=', 4 '$=', 5 '*=' */
} battr_sel_t;

typedef struct bsimple bsimple_t;
typedef struct bpseudo_item {
    uint8_t kind;
    int a, b;
    bsimple_t* neg;
} bpseudo_item_t;

struct bsimple {
    char* tag;
    char* id;
    char** classes;
    int nclass, cclass;
    battr_sel_t* attrs;
    int nattr, cattr;
    bpseudo_item_t* pseudos;
    int npseudo, cpseudo;
    int any;
};

typedef struct bcomplex {
    bsimple_t* parts;
    int nparts, cparts;
    uint8_t* combs;
    int ncombs, ccombs;
    uint32_t spec;
} bcomplex_t;

typedef struct bsel_list {
    bcomplex_t* items;
    int count, cap;
} bsel_list_t;

enum {
    PS_UNKNOWN = 0, PS_FIRST_CHILD, PS_LAST_CHILD, PS_ONLY_CHILD, PS_NTH_CHILD,
    PS_CHECKED, PS_FOCUS, PS_HOVER, PS_LINK, PS_ROOT, PS_NOT, PS_EMPTY,
    PS_DISABLED, PS_ENABLED, PS_VISITED, PS_ACTIVE
};

static int css_ident_char(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c >= 0x80;
}
static int css_ident_start(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-' || c >= 0x80;
}
static void css_skip_ws(const char** pp) {
    while (**pp == ' ' || **pp == '\t' || **pp == '\n' || **pp == '\r' || **pp == '\f') ++*pp;
}

static int css_read_ident(const char** pp, const char** start, size_t* len) {
    const char* p = *pp;
    const char* s = p;
    while (*p && css_ident_char((unsigned char)*p)) ++p;
    if (p == s) return 0;
    *start = s;
    *len = (size_t)(p - s);
    *pp = p;
    return 1;
}

static void simple_free(bsimple_t* s) {
    if (!s) return;
    free(s->tag);
    free(s->id);
    for (int i = 0; i < s->nclass; ++i) free(s->classes[i]);
    free(s->classes);
    for (int i = 0; i < s->nattr; ++i) { free(s->attrs[i].name); free(s->attrs[i].value); }
    free(s->attrs);
    for (int i = 0; i < s->npseudo; ++i) {
        if (s->pseudos[i].neg) { simple_free(s->pseudos[i].neg); free(s->pseudos[i].neg); }
    }
    free(s->pseudos);
    memset(s, 0, sizeof(*s));
}

static void complex_free(bcomplex_t* c) {
    if (!c) return;
    for (int i = 0; i < c->nparts; ++i) simple_free(&c->parts[i]);
    free(c->parts);
    free(c->combs);
    memset(c, 0, sizeof(*c));
}

static void sel_list_free(bsel_list_t* l) {
    if (!l) return;
    for (int i = 0; i < l->count; ++i) complex_free(&l->items[i]);
    free(l->items);
    l->items = NULL;
    l->count = l->cap = 0;
}

static int simple_add_class(bsimple_t* s, const char* name, size_t n) {
    if (s->nclass == s->cclass) {
        int nc = s->cclass ? s->cclass * 2 : 2;
        char** nn = (char**)realloc(s->classes, (size_t)nc * sizeof(char*));
        if (!nn) return -1;
        s->classes = nn;
        s->cclass = nc;
    }
    char* c = bdom_strndup(name, n);
    if (!c) return -1;
    s->classes[s->nclass++] = c;
    return 0;
}

static int simple_add_pseudo(bsimple_t* s, uint8_t kind, int a, int b, bsimple_t* neg) {
    if (s->npseudo == s->cpseudo) {
        int nc = s->cpseudo ? s->cpseudo * 2 : 2;
        bpseudo_item_t* np = (bpseudo_item_t*)realloc(s->pseudos, (size_t)nc * sizeof(bpseudo_item_t));
        if (!np) return -1;
        s->pseudos = np;
        s->cpseudo = nc;
    }
    bpseudo_item_t* it = &s->pseudos[s->npseudo++];
    it->kind = kind; it->a = a; it->b = b; it->neg = neg;
    return 0;
}

/* Parse an an+b expression.  Returns 1 on success. */
static int css_parse_anb(const char* text, int* out_a, int* out_b) {
    char buf[48];
    size_t j = 0;
    for (const char* p = text; *p && j + 1 < sizeof(buf); ++p) {
        if (*p != ' ' && *p != '\t') buf[j++] = *p;
    }
    buf[j] = 0;
    if (j == 0) return 0;
    if (bdom_strcasecmp(buf, "odd") == 0) { *out_a = 2; *out_b = 1; return 1; }
    if (bdom_strcasecmp(buf, "even") == 0) { *out_a = 2; *out_b = 0; return 1; }
    const char* np = strchr(buf, 'n');
    if (!np) np = strchr(buf, 'N');
    if (!np) {
        /* plain integer */
        int sign = 1, v = 0, digits = 0;
        const char* p = buf;
        if (*p == '+') ++p; else if (*p == '-') { sign = -1; ++p; }
        while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); ++p; digits++; }
        if (!digits || *p) return 0;
        *out_a = 0; *out_b = sign * v;
        return 1;
    }
    /* [sign|number] n [sign number] */
    char pre[16];
    size_t pn = (size_t)(np - buf);
    if (pn >= sizeof(pre)) return 0;
    memcpy(pre, buf, pn);
    pre[pn] = 0;
    int a;
    if (pn == 0 || strcmp(pre, "+") == 0) a = 1;
    else if (strcmp(pre, "-") == 0) a = -1;
    else {
        int sign = 1; const char* p = pre; int v = 0, digits = 0;
        if (*p == '+') ++p; else if (*p == '-') { sign = -1; ++p; }
        while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); ++p; digits++; }
        if (!digits || *p) return 0;
        a = sign * v;
    }
    const char* rest = np + 1;
    int b = 0;
    if (*rest) {
        int sign = 1;
        if (*rest == '+') ++rest;
        else if (*rest == '-') { sign = -1; ++rest; }
        else return 0;
        int v = 0, digits = 0;
        while (*rest >= '0' && *rest <= '9') { v = v * 10 + (*rest - '0'); ++rest; digits++; }
        if (!digits || *rest) return 0;
        b = sign * v;
    }
    *out_a = a; *out_b = b;
    return 1;
}

/* Parse one compound selector. pp points at its start. */
static int sel_parse_compound(const char** pp, bsimple_t* out, uint32_t* pa, uint32_t* pb, uint32_t* pc) {
    memset(out, 0, sizeof(*out));
    const char* p = *pp;
    while (*p) {
        char c = *p;
        if (c == '#') {
            ++p;
            const char* s; size_t n;
            if (!css_read_ident(&p, &s, &n)) { *pp = p; simple_free(out); return -1; }
            char* id = bdom_strndup(s, n);
            if (!id) { *pp = p; simple_free(out); return -1; }
            free(out->id); out->id = id;
            (*pa)++;
            out->any = 1;
        } else if (c == '.') {
            ++p;
            const char* s; size_t n;
            if (!css_read_ident(&p, &s, &n)) { *pp = p; simple_free(out); return -1; }
            if (simple_add_class(out, s, n)) { *pp = p; simple_free(out); return -1; }
            (*pb)++;
            out->any = 1;
        } else if (c == '[') {
            ++p;
            css_skip_ws(&p);
            const char* ns; size_t nn;
            if (!css_read_ident(&p, &ns, &nn)) { *pp = p; simple_free(out); return -1; }
            char* aname = bdom_strndup(ns, nn);
            for (size_t k = 0; aname && aname[k]; ++k) {
                if (aname[k] >= 'A' && aname[k] <= 'Z') aname[k] = (char)(aname[k] + 32);
            }
            css_skip_ws(&p);
            uint8_t op = 0;
            char* aval = NULL;
            if (*p == ']') {
                ++p;
            } else {
                if (*p == '=') { op = 1; ++p; }
                else if ((*p == '~' || *p == '^' || *p == '$' || *p == '*') && p[1] == '=') {
                    op = (uint8_t)(*p == '~' ? 2 : *p == '^' ? 3 : *p == '$' ? 4 : 5);
                    p += 2;
                } else { free(aname); *pp = p; simple_free(out); return -1; }
                css_skip_ws(&p);
                if (*p == '"' || *p == '\'') {
                    char q = *p++;
                    const char* vs = p;
                    while (*p && *p != q) ++p;
                    aval = bdom_strndup(vs, (size_t)(p - vs));
                    if (*p == q) ++p;
                } else {
                    const char* vs = p;
                    while (*p && *p != ']' && *p != ' ' && *p != '\t') ++p;
                    aval = bdom_strndup(vs, (size_t)(p - vs));
                }
                css_skip_ws(&p);
                if (*p != ']') { free(aname); free(aval); *pp = p; simple_free(out); return -1; }
                ++p;
                if (!aval) aval = bdom_strdup("");
            }
            if (!aname) { *pp = p; simple_free(out); return -1; }
            if (out->nattr == out->cattr) {
                int nc = out->cattr ? out->cattr * 2 : 2;
                battr_sel_t* na = (battr_sel_t*)realloc(out->attrs, (size_t)nc * sizeof(battr_sel_t));
                if (!na) { free(aname); free(aval); *pp = p; simple_free(out); return -1; }
                out->attrs = na; out->cattr = nc;
            }
            out->attrs[out->nattr].name = aname;
            out->attrs[out->nattr].value = aval;
            out->attrs[out->nattr].op = op;
            out->nattr++;
            (*pb)++;
            out->any = 1;
        } else if (c == ':') {
            ++p;
            if (*p == ':') {
                /* pseudo-elements are not supported; treat the selector as unmatchable */
                *pp = p;
                simple_free(out);
                return -1;
            }
            const char* s; size_t n;
            if (!css_read_ident(&p, &s, &n)) { *pp = p; simple_free(out); return -1; }
            char name[32];
            size_t nl = n < sizeof(name) - 1 ? n : sizeof(name) - 1;
            for (size_t k = 0; k < nl; ++k) name[k] = (char)(s[k] >= 'A' && s[k] <= 'Z' ? s[k] + 32 : s[k]);
            name[nl] = 0;
            char* arg = NULL;
            if (*p == '(') {
                ++p;
                int depth = 1;
                const char* as = p;
                while (*p && depth > 0) {
                    if (*p == '(') ++depth;
                    else if (*p == ')') { --depth; if (depth == 0) break; }
                    ++p;
                }
                arg = bdom_strndup(as, (size_t)(p - as));
                if (*p == ')') ++p;
            }
            uint8_t kind = PS_UNKNOWN;
            int a = 0, b = 0;
            bsimple_t* neg = NULL;
            if (strcmp(name, "first-child") == 0) kind = PS_FIRST_CHILD;
            else if (strcmp(name, "last-child") == 0) kind = PS_LAST_CHILD;
            else if (strcmp(name, "only-child") == 0) kind = PS_ONLY_CHILD;
            else if (strcmp(name, "nth-child") == 0) {
                int na, nb;
                if (arg && css_parse_anb(arg, &na, &nb)) { kind = PS_NTH_CHILD; a = na; b = nb; }
            } else if (strcmp(name, "checked") == 0) kind = PS_CHECKED;
            else if (strcmp(name, "focus") == 0) kind = PS_FOCUS;
            else if (strcmp(name, "hover") == 0) kind = PS_HOVER;
            else if (strcmp(name, "active") == 0) kind = PS_ACTIVE;
            else if (strcmp(name, "link") == 0) kind = PS_LINK;
            else if (strcmp(name, "visited") == 0) kind = PS_VISITED;
            else if (strcmp(name, "root") == 0) kind = PS_ROOT;
            else if (strcmp(name, "empty") == 0) kind = PS_EMPTY;
            else if (strcmp(name, "disabled") == 0) kind = PS_DISABLED;
            else if (strcmp(name, "enabled") == 0) kind = PS_ENABLED;
            else if (strcmp(name, "not") == 0) {
                kind = PS_UNKNOWN;
                if (arg) {
                    /* parse an optional leading `*` or compound */
                    const char* q = arg;
                    css_skip_ws(&q);
                    /* trim trailing whitespace */
                    size_t alen = strlen(arg);
                    while (alen > 0 && (arg[alen - 1] == ' ' || arg[alen - 1] == '\t')) --alen;
                    char* trimmed = bdom_strndup(q, alen - (size_t)(q - arg));
                    if (trimmed) {
                        const char* tp = trimmed;
                        bsimple_t* inner = (bsimple_t*)calloc(1, sizeof(bsimple_t));
                        uint32_t ia = 0, ib = 0, ic = 0;
                        if (inner && sel_parse_compound(&tp, inner, &ia, &ib, &ic) == 0 && *tp == 0) {
                            kind = PS_NOT;
                            neg = inner;
                            *pa += ia; *pb += ib; *pc += ic;
                        } else {
                            if (inner) { simple_free(inner); free(inner); }
                            kind = PS_UNKNOWN;
                        }
                        free(trimmed);
                    }
                }
            } else {
                kind = PS_UNKNOWN;
            }
            free(arg);
            if (kind != PS_NOT) (*pb)++;
            if (simple_add_pseudo(out, kind, a, b, neg)) {
                if (neg) { simple_free(neg); free(neg); }
                *pp = p;
                simple_free(out);
                return -1;
            }
            out->any = 1;
        } else if (c == '*') {
            ++p;
            out->any = 1;
        } else if (css_ident_start((unsigned char)c)) {
            if (out->tag) { *pp = p; simple_free(out); return -1; }
            const char* s; size_t n;
            if (!css_read_ident(&p, &s, &n)) break;
            char* t = bdom_strndup(s, n);
            if (!t) { *pp = p; simple_free(out); return -1; }
            for (size_t k = 0; t[k]; ++k) if (t[k] >= 'A' && t[k] <= 'Z') t[k] = (char)(t[k] + 32);
            out->tag = t;
            (*pc)++;
            out->any = 1;
        } else {
            break;
        }
    }
    *pp = p;
    if (!out->any) { simple_free(out); return -1; }
    return 0;
}

/* Parse a complex selector (no commas). Returns 0 on success. */
static int sel_parse_complex(const char** pp, bcomplex_t* out) {
    memset(out, 0, sizeof(*out));
    const char* p = *pp;
    uint32_t a = 0, b = 0, c = 0;
    css_skip_ws(&p);
    for (;;) {
        bsimple_t part;
        if (sel_parse_compound(&p, &part, &a, &b, &c) != 0) {
            complex_free(out);
            *pp = p;
            return -1;
        }
        if (out->nparts == out->cparts) {
            int nc = out->cparts ? out->cparts * 2 : 4;
            bsimple_t* np = (bsimple_t*)realloc(out->parts, (size_t)nc * sizeof(bsimple_t));
            if (!np) { simple_free(&part); complex_free(out); *pp = p; return -1; }
            out->parts = np;
            out->cparts = nc;
        }
        out->parts[out->nparts++] = part; /* ownership transferred */
        const char* before = p;
        css_skip_ws(&p);
        if (*p == 0 || *p == ',') break;
        uint8_t comb;
        if (*p == '>' || *p == '+' || *p == '~') {
            comb = (uint8_t)*p;
            ++p;
            css_skip_ws(&p);
            if (*p == 0 || *p == ',') { complex_free(out); *pp = p; return -1; }
        } else if (p > before) {
            comb = ' ';
        } else {
            complex_free(out);
            *pp = p;
            return -1;
        }
        if (out->ncombs == out->ccombs) {
            int nc = out->ccombs ? out->ccombs * 2 : 4;
            uint8_t* ncb = (uint8_t*)realloc(out->combs, (size_t)nc * sizeof(uint8_t));
            if (!ncb) { complex_free(out); *pp = p; return -1; }
            out->combs = ncb;
            out->ccombs = nc;
        }
        out->combs[out->ncombs++] = comb;
    }
    *pp = p;
    if (out->nparts == 0 || out->ncombs != out->nparts - 1) {
        complex_free(out);
        return -1;
    }
    out->spec = ((a > 255 ? 255 : a) << 16) | ((b > 255 ? 255 : b) << 8) | (c > 255 ? 255 : c);
    return 0;
}

/* Parse a selector list from a NUL-terminated string. */
static int sel_parse_list(const char* text, bsel_list_t* out) {
    memset(out, 0, sizeof(*out));
    if (!text) return -1;
    const char* p = text;
    while (*p) {
        css_skip_ws(&p);
        if (*p == ',') { ++p; continue; }
        if (!*p) break;
        const char* start = p;
        bcomplex_t c;
        if (sel_parse_complex(&p, &c) == 0) {
            if (out->count == out->cap) {
                int nc = out->cap ? out->cap * 2 : 4;
                bcomplex_t* ni = (bcomplex_t*)realloc(out->items, (size_t)nc * sizeof(bcomplex_t));
                if (!ni) { complex_free(&c); sel_list_free(out); return -1; }
                out->items = ni; out->cap = nc;
            }
            out->items[out->count++] = c;
            /* skip to comma or end */
            while (*p && *p != ',') ++p;
        } else {
            /* skip to the next comma at top level */
            if (p <= start) ++p;
            while (*p && *p != ',') ++p;
        }
    }
    return out->count > 0 ? 0 : -1;
}

/* ---- matching ---- */

static bnode_t* parent_element(const bnode_t* n) {
    bnode_t* p = n ? n->parent : NULL;
    while (p && p->type != BNODE_ELEMENT) p = p->parent;
    return p;
}

static int attr_match_value(const char* val, const battr_sel_t* a) {
    if (!val) return 0;
    switch (a->op) {
        case 0: return 1;
        case 1: return bdom_strcasecmp(val, a->value ? a->value : "") == 0;
        case 2: {
            const char* v = a->value ? a->value : "";
            size_t vl = strlen(v);
            if (!vl) return 0;
            const char* p = val;
            while (*p) {
                while (*p && bdom_ascii_space((unsigned char)*p)) ++p;
                const char* s = p;
                while (*p && !bdom_ascii_space((unsigned char)*p)) ++p;
                if ((size_t)(p - s) == vl && bdom_strncasecmp(s, v, vl) == 0) return 1;
            }
            return 0;
        }
        case 3: {
            size_t vl = strlen(a->value ? a->value : "");
            return bdom_strncasecmp(val, a->value ? a->value : "", vl) == 0;
        }
        case 4: {
            size_t vl = strlen(a->value ? a->value : "");
            size_t l = strlen(val);
            if (l < vl) return 0;
            return bdom_strncasecmp(val + l - vl, a->value ? a->value : "", vl) == 0;
        }
        case 5: {
            const char* v = a->value ? a->value : "";
            if (!*v) return 0;
            size_t vl = strlen(v);
            for (const char* p = val; *p; ++p) {
                if (bdom_strncasecmp(p, v, vl) == 0) return 1;
            }
            return 0;
        }
        default: return 0;
    }
}

static int is_form_control_tag(const char* tag) {
    return tag && (strcmp(tag, "input") == 0 || strcmp(tag, "button") == 0 ||
                   strcmp(tag, "select") == 0 || strcmp(tag, "textarea") == 0 ||
                   strcmp(tag, "option") == 0 || strcmp(tag, "optgroup") == 0 ||
                   strcmp(tag, "fieldset") == 0);
}

static int simple_matches(const bsimple_t* s, const bnode_t* node);

static int elem_index_in_parent(const bnode_t* node) {
    int idx = 1;
    for (const bnode_t* p = node->prev; p; p = p->prev) {
        if (p->type == BNODE_ELEMENT) ++idx;
    }
    return idx;
}

static int simple_matches(const bsimple_t* s, const bnode_t* node) {
    if (!node || node->type != BNODE_ELEMENT) return 0;
    if (s->tag && strcmp(node->tag, s->tag) != 0) return 0;
    if (s->id && strcmp(bdom_id(node), s->id) != 0) return 0;
    for (int i = 0; i < s->nclass; ++i) {
        if (!bdom_has_class(node, s->classes[i])) return 0;
    }
    for (int i = 0; i < s->nattr; ++i) {
        const battr_sel_t* a = &s->attrs[i];
        const char* v = bdom_get_attr(node, a->name);
        if (a->op == 0) { if (!v) return 0; }
        else if (!attr_match_value(v, a)) return 0;
    }
    for (int i = 0; i < s->npseudo; ++i) {
        const bpseudo_item_t* ps = &s->pseudos[i];
        switch (ps->kind) {
            case PS_FIRST_CHILD:
                if (bdom_prev_element(node)) return 0;
                break;
            case PS_LAST_CHILD:
                if (bdom_next_element(node)) return 0;
                break;
            case PS_ONLY_CHILD:
                if (bdom_prev_element(node) || bdom_next_element(node)) return 0;
                break;
            case PS_NTH_CHILD: {
                int idx = elem_index_in_parent(node);
                if (ps->a == 0) { if (idx != ps->b) return 0; }
                else {
                    int d = idx - ps->b;
                    if (d % ps->a != 0 || d / ps->a < 0) return 0;
                }
                break;
            }
            case PS_CHECKED:
                if (!bform_control_checked(node)) return 0;
                break;
            case PS_FOCUS:
                if (!bform_control_focused(node)) return 0;
                break;
            case PS_LINK:
                if (strcmp(node->tag, "a") != 0 || !bdom_get_attr(node, "href")) return 0;
                break;
            case PS_ROOT:
                if (!node->parent || node->parent->type != BNODE_DOCUMENT) return 0;
                break;
            case PS_EMPTY: {
                int empty = 1;
                for (const bnode_t* c = node->first_child; c; c = c->next) {
                    if (c->type == BNODE_ELEMENT) { empty = 0; break; }
                    if (c->type == BNODE_TEXT && c->text && c->text[0]) { empty = 0; break; }
                }
                if (!empty) return 0;
                break;
            }
            case PS_DISABLED:
                if (!bdom_has_attr(node, "disabled") || (!is_form_control_tag(node->tag) &&
                    strcmp(node->tag, "fieldset") != 0)) return 0;
                break;
            case PS_ENABLED:
                if (!is_form_control_tag(node->tag) || bdom_has_attr(node, "disabled")) return 0;
                break;
            case PS_NOT:
                if (ps->neg && simple_matches(ps->neg, node)) return 0;
                break;
            case PS_HOVER:
            case PS_ACTIVE:
            case PS_VISITED:
            case PS_UNKNOWN:
            default:
                return 0;
        }
    }
    return 1;
}

static int complex_matches_from(const bcomplex_t* sel, int idx, const bnode_t* node);

static int complex_matches_from(const bcomplex_t* sel, int idx, const bnode_t* node) {
    if (!simple_matches(&sel->parts[idx], node)) return 0;
    if (idx == 0) return 1;
    uint8_t comb = sel->combs[idx - 1];
    if (comb == '>') {
        bnode_t* p = parent_element(node);
        return p && complex_matches_from(sel, idx - 1, p);
    }
    if (comb == ' ') {
        for (bnode_t* p = parent_element(node); p; p = parent_element(p)) {
            if (complex_matches_from(sel, idx - 1, p)) return 1;
        }
        return 0;
    }
    if (comb == '+') {
        bnode_t* p = bdom_prev_element(node);
        return p && complex_matches_from(sel, idx - 1, p);
    }
    if (comb == '~') {
        for (bnode_t* p = bdom_prev_element(node); p; p = bdom_prev_element(p)) {
            if (complex_matches_from(sel, idx - 1, p)) return 1;
        }
        return 0;
    }
    return 0;
}

static int complex_matches(const bcomplex_t* sel, const bnode_t* node) {
    return sel->nparts > 0 && complex_matches_from(sel, sel->nparts - 1, node);
}

static uint32_t sel_list_match_spec(const bsel_list_t* list, const bnode_t* node, int* matched) {
    uint32_t best = 0;
    *matched = 0;
    for (int i = 0; i < list->count; ++i) {
        if (complex_matches(&list->items[i], node)) {
            if (!*matched || list->items[i].spec > best) best = list->items[i].spec;
            *matched = 1;
        }
    }
    return best;
}

/* ================================================================== */
/* Declarations and stylesheets                                        */
/* ================================================================== */

enum {
    P_DISPLAY = 0, P_POSITION, P_FLOAT, P_CLEAR, P_BOX_SIZING,
    P_WIDTH, P_HEIGHT, P_MIN_WIDTH, P_MAX_WIDTH, P_MIN_HEIGHT, P_MAX_HEIGHT,
    P_MARGIN_TOP, P_MARGIN_RIGHT, P_MARGIN_BOTTOM, P_MARGIN_LEFT,
    P_PADDING_TOP, P_PADDING_RIGHT, P_PADDING_BOTTOM, P_PADDING_LEFT,
    P_BORDER_TOP_WIDTH, P_BORDER_RIGHT_WIDTH, P_BORDER_BOTTOM_WIDTH, P_BORDER_LEFT_WIDTH,
    P_BORDER_TOP_STYLE, P_BORDER_RIGHT_STYLE, P_BORDER_BOTTOM_STYLE, P_BORDER_LEFT_STYLE,
    P_BORDER_TOP_COLOR, P_BORDER_RIGHT_COLOR, P_BORDER_BOTTOM_COLOR, P_BORDER_LEFT_COLOR,
    P_BORDER_RADIUS,
    P_BACKGROUND_COLOR, P_BACKGROUND_IMAGE,
    P_COLOR, P_FONT_SIZE, P_FONT_WEIGHT, P_FONT_STYLE, P_LINE_HEIGHT,
    P_TEXT_ALIGN, P_WHITE_SPACE, P_TEXT_DECORATION, P_OVERFLOW_X, P_OVERFLOW_Y, P_VISIBILITY,
    P_FLEX_DIRECTION, P_FLEX_WRAP, P_JUSTIFY_CONTENT, P_ALIGN_ITEMS, P_FLEX_GROW,
    P_FLEX_SHRINK, P_FLEX_BASIS, P_GAP_ROW, P_GAP_COLUMN, P_VERTICAL_ALIGN,
    P_TOP, P_RIGHT, P_BOTTOM, P_LEFT,
    P_COUNT
};

static const struct { const char* name; uint16_t prop; } g_prop_names[] = {
    {"display", P_DISPLAY}, {"position", P_POSITION}, {"float", P_FLOAT}, {"clear", P_CLEAR},
    {"box-sizing", P_BOX_SIZING},
    {"width", P_WIDTH}, {"height", P_HEIGHT}, {"min-width", P_MIN_WIDTH}, {"max-width", P_MAX_WIDTH},
    {"min-height", P_MIN_HEIGHT}, {"max-height", P_MAX_HEIGHT},
    {"margin-top", P_MARGIN_TOP}, {"margin-right", P_MARGIN_RIGHT},
    {"margin-bottom", P_MARGIN_BOTTOM}, {"margin-left", P_MARGIN_LEFT},
    {"padding-top", P_PADDING_TOP}, {"padding-right", P_PADDING_RIGHT},
    {"padding-bottom", P_PADDING_BOTTOM}, {"padding-left", P_PADDING_LEFT},
    {"border-top-width", P_BORDER_TOP_WIDTH}, {"border-right-width", P_BORDER_RIGHT_WIDTH},
    {"border-bottom-width", P_BORDER_BOTTOM_WIDTH}, {"border-left-width", P_BORDER_LEFT_WIDTH},
    {"border-top-style", P_BORDER_TOP_STYLE}, {"border-right-style", P_BORDER_RIGHT_STYLE},
    {"border-bottom-style", P_BORDER_BOTTOM_STYLE}, {"border-left-style", P_BORDER_LEFT_STYLE},
    {"border-top-color", P_BORDER_TOP_COLOR}, {"border-right-color", P_BORDER_RIGHT_COLOR},
    {"border-bottom-color", P_BORDER_BOTTOM_COLOR}, {"border-left-color", P_BORDER_LEFT_COLOR},
    {"border-radius", P_BORDER_RADIUS},
    {"background-color", P_BACKGROUND_COLOR}, {"background-image", P_BACKGROUND_IMAGE},
    {"color", P_COLOR}, {"font-size", P_FONT_SIZE}, {"font-weight", P_FONT_WEIGHT},
    {"font-style", P_FONT_STYLE}, {"line-height", P_LINE_HEIGHT},
    {"text-align", P_TEXT_ALIGN}, {"white-space", P_WHITE_SPACE},
    {"text-decoration", P_TEXT_DECORATION}, {"text-decoration-line", P_TEXT_DECORATION},
    {"overflow-x", P_OVERFLOW_X}, {"overflow-y", P_OVERFLOW_Y}, {"visibility", P_VISIBILITY},
    {"flex-direction", P_FLEX_DIRECTION}, {"flex-wrap", P_FLEX_WRAP},
    {"justify-content", P_JUSTIFY_CONTENT}, {"align-items", P_ALIGN_ITEMS},
    {"flex-grow", P_FLEX_GROW}, {"flex-shrink", P_FLEX_SHRINK}, {"flex-basis", P_FLEX_BASIS},
    {"row-gap", P_GAP_ROW}, {"column-gap", P_GAP_COLUMN},
    {"vertical-align", P_VERTICAL_ALIGN},
    {"top", P_TOP}, {"right", P_RIGHT}, {"bottom", P_BOTTOM}, {"left", P_LEFT},
};

static int prop_from_name(const char* name) {
    for (size_t i = 0; i < sizeof(g_prop_names) / sizeof(g_prop_names[0]); ++i) {
        if (strcmp(g_prop_names[i].name, name) == 0) return g_prop_names[i].prop;
    }
    return -1;
}

typedef struct bdecl {
    uint16_t prop;
    uint8_t important;
    char* value;
} bdecl_t;

typedef struct bcss_rule {
    bsel_list_t selectors;
    bdecl_t* decls;
    int decl_count;
    int order;
} bcss_rule_t;

typedef struct bcss_sheet {
    bcss_rule_t* rules;
    int rule_count, rule_cap;
    char* base_url;
} bcss_sheet_t;

typedef struct bcss_ctx {
    bcss_sheet_t** sheets;
    int sheet_count, sheet_cap;
    int next_order;
} bcss_ctx_t;

typedef struct dlist {
    bdecl_t* items;
    int count, cap;
} dlist_t;

static void dlist_free(dlist_t* l) {
    for (int i = 0; i < l->count; ++i) free(l->items[i].value);
    free(l->items);
    l->items = NULL; l->count = l->cap = 0;
}

static int dlist_add(dlist_t* l, uint16_t prop, const char* value, size_t vlen, int important) {
    if (l->count == l->cap) {
        int nc = l->cap ? l->cap * 2 : 8;
        bdecl_t* ni = (bdecl_t*)realloc(l->items, (size_t)nc * sizeof(bdecl_t));
        if (!ni) return -1;
        l->items = ni; l->cap = nc;
    }
    char* v = bdom_strndup(value, vlen);
    if (!v) return -1;
    l->items[l->count].prop = prop;
    l->items[l->count].important = (uint8_t)(important ? 1 : 0);
    l->items[l->count].value = v;
    l->count++;
    return 0;
}

static int dlist_add_str(dlist_t* l, uint16_t prop, const char* value, int important) {
    return dlist_add(l, prop, value, strlen(value), important);
}

/* ---- value helpers ---- */

static void css_trim(const char* s, const char** start, size_t* len) {
    const char* e = s + strlen(s);
    while (*s && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f')) ++s;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r' || e[-1] == '\f')) --e;
    *start = s;
    *len = (size_t)(e - s);
}

static int css_copy_lower(const char* s, char* out, size_t cap) {
    const char* st; size_t n;
    css_trim(s, &st, &n);
    if (n == 0 || n >= cap) return 0;
    for (size_t i = 0; i < n; ++i) {
        char c = st[i];
        out[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    out[n] = 0;
    return 1;
}

static int css_copy_raw(const char* s, char* out, size_t cap) {
    const char* st; size_t n;
    css_trim(s, &st, &n);
    if (n >= cap) return 0;
    memcpy(out, st, n);
    out[n] = 0;
    return 1;
}

/* Parse a float; returns 1 if at least one digit was consumed. */
static int css_parse_float(const char* s, float* out, const char** endp) {
    const char* p = s;
    while (*p == ' ' || *p == '\t') ++p;
    int neg = 0;
    if (*p == '+' || *p == '-') { neg = (*p == '-'); ++p; }
    float v = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') { v = v * 10.0f + (float)(*p - '0'); ++p; ++digits; }
    if (*p == '.') {
        ++p;
        float f = 0.1f;
        while (*p >= '0' && *p <= '9') { v += (float)(*p - '0') * f; f *= 0.1f; ++p; ++digits; }
    }
    if (endp) *endp = p;
    if (!digits) return 0;
    *out = neg ? -v : v;
    return 1;
}

static void css_lower_inplace(char* s) {
    for (; *s; ++s) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
}

static int css_hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static const struct { const char* name; uint32_t rgb; } g_colors[] = {
    {"black", 0x000000}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x008000},
    {"blue", 0x0000FF}, {"yellow", 0xFFFF00}, {"orange", 0xFFA500}, {"purple", 0x800080},
    {"gray", 0x808080}, {"grey", 0x808080}, {"silver", 0xC0C0C0}, {"maroon", 0x800000},
    {"navy", 0x000080}, {"teal", 0x008080}, {"olive", 0x808000}, {"lime", 0x00FF00},
    {"aqua", 0x00FFFF}, {"cyan", 0x00FFFF}, {"fuchsia", 0xFF00FF}, {"magenta", 0xFF00FF},
    {"brown", 0xA52A2A}, {"pink", 0xFFC0CB}, {"gold", 0xFFD700}, {"indigo", 0x4B0082},
    {"violet", 0xEE82EE}, {"coral", 0xFF7F50}, {"salmon", 0xFA8072}, {"khaki", 0xF0E68C},
    {"crimson", 0xDC143C}, {"darkgray", 0xA9A9A9}, {"darkgrey", 0xA9A9A9},
    {"lightgray", 0xD3D3D3}, {"lightgrey", 0xD3D3D3}, {"lightblue", 0xADD8E6},
    {"lightgreen", 0x90EE90}, {"darkblue", 0x00008B}, {"darkgreen", 0x006400},
    {"darkred", 0x8B0000}, {"wheat", 0xF5DEB3}, {"beige", 0xF5F5DC}, {"ivory", 0xFFFFF0},
    {"linen", 0xFAF0E6}, {"tomato", 0xFF6347}, {"orchid", 0xDA70D6}, {"plum", 0xDDA0DD},
    {"tan", 0xD2B48C}, {"turquoise", 0x40E0D0}, {"skyblue", 0x87CEEB},
    {"steelblue", 0x4682B4}, {"chocolate", 0xD2691E}, {"peru", 0xCD853F},
    {"sienna", 0xA0522D}, {"aliceblue", 0xF0F8FF}, {"whitesmoke", 0xF5F5F5},
    {"gainsboro", 0xDCDCDC}, {"rebeccapurple", 0x663399}, {"darkorange", 0xFF8C00},
    {"darkviolet", 0x9400D3}, {"deepskyblue", 0x00BFFF}, {"dodgerblue", 0x1E90FF},
    {"royalblue", 0x4169E1}, {"seagreen", 0x2E8B57}, {"forestgreen", 0x228B22},
    {"goldenrod", 0xDAA520}, {"firebrick", 0xB22222}, {"hotpink", 0xFF69B4},
    {"dimgray", 0x696969}, {"dimgrey", 0x696969}, {"slategray", 0x708090},
    {"lightyellow", 0xFFFFE0}, {"mintcream", 0xF5FFFA}, {"honeydew", 0xF0FFF0},
    {"lavender", 0xE6E6FA}, {"peachpuff", 0xFFDAB9}, {"snow", 0xFFFAFA},
};

static int css_parse_color(const char* s, uint32_t* out) {
    char buf[128];
    if (!css_copy_lower(s, buf, sizeof(buf))) return 0;
    if (strcmp(buf, "transparent") == 0) { *out = BCOLOR_TRANSPARENT; return 1; }
    if (strcmp(buf, "currentcolor") == 0) { *out = BCOLOR_CURRENT; return 1; }
    if (buf[0] == '#') {
        size_t n = strlen(buf + 1);
        for (size_t i = 1; i < strlen(buf); ++i) if (css_hexval((unsigned char)buf[i]) < 0) return 0;
        uint32_t v = 0;
        if (n == 3 || n == 4) {
            for (size_t i = 0; i < n; ++i) {
                int d = css_hexval((unsigned char)buf[1 + i]);
                v = (v << 8) | (uint32_t)(d * 17);
            }
            if (n == 3) { *out = 0xFF000000u | v; }
            else { uint32_t a = v & 0xFFu; *out = (a << 24) | (v >> 8); }
            return 1;
        }
        if (n == 6) {
            for (size_t i = 0; i < 6; ++i) v = (v << 4) | (uint32_t)css_hexval((unsigned char)buf[1 + i]);
            *out = 0xFF000000u | v; return 1;
        }
        if (n == 8) {
            for (size_t i = 0; i < 8; ++i) v = (v << 4) | (uint32_t)css_hexval((unsigned char)buf[1 + i]);
            /* CSS #RRGGBBAA -> ARGB */
            *out = (v << 24) | (v >> 8); return 1;
        }
        return 0;
    }
    /* rgb()/rgba() */
    size_t bl = strlen(buf);
    if (bl > 5 && (strncmp(buf, "rgb(", 4) == 0 || strncmp(buf, "rgba(", 5) == 0) && buf[bl - 1] == ')') {
        const char* p = strchr(buf, '(') + 1;
        const char* end = buf + bl - 1;
        float comp[4] = {0, 0, 0, 1};
        int ncomp = 0;
        while (p < end && ncomp < 4) {
            while (p < end && (*p == ' ' || *p == ',' || *p == '/')) ++p;
            if (p >= end) break;
            float v;
            const char* e;
            if (!css_parse_float(p, &v, &e)) break;
            p = e;
            if (p < end && *p == '%') { v = v * 255.0f / 100.0f; ++p; }
            comp[ncomp++] = v;
        }
        if (ncomp >= 3) {
            int r = (int)comp[0]; int g = (int)comp[1]; int b = (int)comp[2];
            int a = (int)(comp[3] * 255.0f + 0.5f);
            if (r < 0) r = 0;
            if (r > 255) r = 255;
            if (g < 0) g = 0;
            if (g > 255) g = 255;
            if (b < 0) b = 0;
            if (b > 255) b = 255;
            if (a < 0) a = 0;
            if (a > 255) a = 255;
            *out = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            return 1;
        }
        return 0;
    }
    for (size_t i = 0; i < sizeof(g_colors) / sizeof(g_colors[0]); ++i) {
        if (strcmp(buf, g_colors[i].name) == 0) {
            *out = 0xFF000000u | g_colors[i].rgb;
            return 1;
        }
    }
    return 0;
}

static int css_parse_len(const char* s, float em, float root_fs, blen_t* out, int allow_auto, int allow_pct) {
    char buf[64];
    if (!css_copy_lower(s, buf, sizeof(buf))) return 0;
    if (strcmp(buf, "auto") == 0) {
        if (!allow_auto) return 0;
        *out = blen_auto();
        return 1;
    }
    float v;
    const char* e;
    if (!css_parse_float(buf, &v, &e)) return 0;
    while (*e == ' ') ++e;
    if (*e == 0 || strcmp(e, "px") == 0) *out = blen_px(v);
    else if (strcmp(e, "em") == 0) *out = blen_px(v * em);
    else if (strcmp(e, "rem") == 0) *out = blen_px(v * root_fs);
    else if (strcmp(e, "pt") == 0) *out = blen_px(v * 1.3333333f);
    else if (strcmp(e, "pc") == 0) *out = blen_px(v * 16.0f);
    else if (strcmp(e, "in") == 0) *out = blen_px(v * 96.0f);
    else if (strcmp(e, "cm") == 0) *out = blen_px(v * 37.795276f);
    else if (strcmp(e, "mm") == 0) *out = blen_px(v * 3.7795276f);
    else if (strcmp(e, "%") == 0) {
        if (!allow_pct) return 0;
        *out = blen_pct(v);
    } else if (strcmp(e, "ex") == 0 || strcmp(e, "ch") == 0) *out = blen_px(v * em * 0.5f);
    else if (strcmp(e, "vw") == 0 || strcmp(e, "vh") == 0) {
        /* viewport relative lengths degrade to em-based estimate; uncommon here */
        *out = blen_px(v * em * 4.0f);
    } else return 0;
    return 1;
}

static int css_parse_border_width(const char* s, float em, float* out) {
    char buf[32];
    if (!css_copy_lower(s, buf, sizeof(buf))) return 0;
    if (strcmp(buf, "thin") == 0) { *out = 1.0f; return 1; }
    if (strcmp(buf, "medium") == 0) { *out = 3.0f; return 1; }
    if (strcmp(buf, "thick") == 0) { *out = 5.0f; return 1; }
    blen_t l;
    if (css_parse_len(buf, em, 16.0f, &l, 0, 0) && l.unit == BLEN_PX) {
        *out = l.v < 0 ? 0 : l.v;
        return 1;
    }
    return 0;
}

/* Tokenizing a declaration value.  Tokens point into the original string. */
typedef struct ctok { const char* s; size_t n; } ctok_t;
#define CSS_MAX_TOKENS 24
static int css_tokens(const char* value, ctok_t* toks, int max) {
    int count = 0;
    const char* p = value;
    while (*p && count < max) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
        if (!*p) break;
        const char* s = p;
        int depth = 0;
        while (*p) {
            char c = *p;
            if (c == '"' || c == '\'') {
                char q = c; ++p;
                while (*p && *p != q) ++p;
                if (*p) ++p;
                continue;
            }
            if (c == '(') { ++depth; ++p; continue; }
            if (c == ')') { if (depth > 0) --depth; ++p; continue; }
            if (depth == 0 && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) break;
            ++p;
        }
        toks[count].s = s;
        toks[count].n = (size_t)(p - s);
        count++;
    }
    return count;
}

static int tok_eq(const ctok_t* t, const char* lit) {
    size_t n = strlen(lit);
    return t->n == n && bdom_strncasecmp(t->s, lit, n) == 0;
}

static int tok_looks_like_length(const ctok_t* t) {
    if (t->n == 0) return 0;
    char c = t->s[0];
    return (c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-';
}

static void expand_four_sides(dlist_t* out, uint16_t first, const ctok_t* toks, int ntok, int important) {
    const ctok_t* v[4];
    switch (ntok) {
        case 1: v[0] = v[1] = v[2] = v[3] = &toks[0]; break;
        case 2: v[0] = &toks[0]; v[1] = &toks[1]; v[2] = &toks[0]; v[3] = &toks[1]; break;
        case 3: v[0] = &toks[0]; v[1] = &toks[1]; v[2] = &toks[2]; v[3] = &toks[1]; break;
        default: v[0] = &toks[0]; v[1] = &toks[1]; v[2] = &toks[2]; v[3] = &toks[3]; break;
    }
    for (int i = 0; i < 4; ++i) dlist_add(out, (uint16_t)(first + i), v[i]->s, v[i]->n, important);
}

static int border_style_kw(const ctok_t* t) {
    static const char* kws[] = {"none", "hidden", "solid", "dashed", "dotted", "double",
                                "groove", "ridge", "inset", "outset", NULL};
    for (int i = 0; kws[i]; ++i) if (tok_eq(t, kws[i])) return 1;
    return 0;
}

static void expand_border(const ctok_t* toks, int ntok, int important, dlist_t* out,
                          uint16_t width_first, uint16_t style_first, uint16_t color_first,
                          int all_sides) {
    const ctok_t* width = NULL;
    const ctok_t* style = NULL;
    const ctok_t* color = NULL;
    static const ctok_t solid = {"solid", 5};
    for (int i = 0; i < ntok; ++i) {
        if (!width && (tok_looks_like_length(&toks[i]) || tok_eq(&toks[i], "thin") ||
                       tok_eq(&toks[i], "medium") || tok_eq(&toks[i], "thick"))) {
            width = &toks[i];
        } else if (!style && border_style_kw(&toks[i])) {
            style = &toks[i];
        } else if (!color) {
            color = &toks[i];
        }
    }
    if (!style) style = &solid; /* forgiving: default solid when omitted */
    const ctok_t medium = {"medium", 6};
    const ctok_t current = {"currentcolor", 12};
    if (!width) width = &medium;
    if (!color) color = &current;
    int sides = all_sides ? 4 : 1;
    for (int s = 0; s < sides; ++s) {
        dlist_add(out, (uint16_t)(width_first + (all_sides ? s : 0)), width->s, width->n, important);
        dlist_add(out, (uint16_t)(style_first + (all_sides ? s : 0)), style->s, style->n, important);
        dlist_add(out, (uint16_t)(color_first + (all_sides ? s : 0)), color->s, color->n, important);
    }
}

static void expand_declaration(dlist_t* out, const char* name, const char* value, int important) {
    int prop = prop_from_name(name);
    if (prop >= 0) {
        dlist_add_str(out, (uint16_t)prop, value, important);
        return;
    }
    ctok_t toks[CSS_MAX_TOKENS];
    int nt = css_tokens(value, toks, CSS_MAX_TOKENS);
    if (nt <= 0) return;
    if (strcmp(name, "margin") == 0 || strcmp(name, "padding") == 0) {
        if (nt > 4) nt = 4;
        expand_four_sides(out, strcmp(name, "margin") == 0 ? P_MARGIN_TOP : P_PADDING_TOP, toks, nt, important);
    } else if (strcmp(name, "border-width") == 0) {
        if (nt > 4) nt = 4;
        expand_four_sides(out, P_BORDER_TOP_WIDTH, toks, nt, important);
    } else if (strcmp(name, "border-style") == 0) {
        if (nt > 4) nt = 4;
        expand_four_sides(out, P_BORDER_TOP_STYLE, toks, nt, important);
    } else if (strcmp(name, "border-color") == 0) {
        if (nt > 4) nt = 4;
        expand_four_sides(out, P_BORDER_TOP_COLOR, toks, nt, important);
    } else if (strcmp(name, "border") == 0) {
        expand_border(toks, nt, important, out, P_BORDER_TOP_WIDTH, P_BORDER_TOP_STYLE,
                      P_BORDER_TOP_COLOR, 1);
    } else if (strcmp(name, "border-top") == 0) {
        expand_border(toks, nt, important, out, P_BORDER_TOP_WIDTH, P_BORDER_TOP_STYLE,
                      P_BORDER_TOP_COLOR, 0);
    } else if (strcmp(name, "border-right") == 0) {
        expand_border(toks, nt, important, out, P_BORDER_RIGHT_WIDTH, P_BORDER_RIGHT_STYLE,
                      P_BORDER_RIGHT_COLOR, 0);
    } else if (strcmp(name, "border-bottom") == 0) {
        expand_border(toks, nt, important, out, P_BORDER_BOTTOM_WIDTH, P_BORDER_BOTTOM_STYLE,
                      P_BORDER_BOTTOM_COLOR, 0);
    } else if (strcmp(name, "border-left") == 0) {
        expand_border(toks, nt, important, out, P_BORDER_LEFT_WIDTH, P_BORDER_LEFT_STYLE,
                      P_BORDER_LEFT_COLOR, 0);
    } else if (strcmp(name, "background") == 0) {
        int got_color = 0, got_image = 0;
        for (int i = 0; i < nt; ++i) {
            if (toks[i].n >= 4 && bdom_strncasecmp(toks[i].s, "url(", 4) == 0) {
                if (!got_image) { dlist_add(out, P_BACKGROUND_IMAGE, toks[i].s, toks[i].n, important); got_image = 1; }
            } else if (tok_eq(&toks[i], "none")) {
                /* background: none resets both; only treat as image:none when alone or paired */
                if (!got_image) { dlist_add_str(out, P_BACKGROUND_IMAGE, "none", important); got_image = 1; }
            } else if (!got_color) {
                char cbuf[64];
                size_t cl = toks[i].n < sizeof(cbuf) - 1 ? toks[i].n : sizeof(cbuf) - 1;
                memcpy(cbuf, toks[i].s, cl); cbuf[cl] = 0;
                uint32_t c;
                if (css_parse_color(cbuf, &c)) {
                    dlist_add(out, P_BACKGROUND_COLOR, toks[i].s, toks[i].n, important);
                    got_color = 1;
                }
            }
        }
        if (!got_color) dlist_add_str(out, P_BACKGROUND_COLOR, "transparent", important);
        if (!got_image) dlist_add_str(out, P_BACKGROUND_IMAGE, "none", important);
    } else if (strcmp(name, "flex") == 0) {
        if (tok_eq(&toks[0], "none")) {
            dlist_add_str(out, P_FLEX_GROW, "0", important);
            dlist_add_str(out, P_FLEX_SHRINK, "0", important);
            dlist_add_str(out, P_FLEX_BASIS, "auto", important);
        } else if (tok_eq(&toks[0], "auto")) {
            dlist_add_str(out, P_FLEX_GROW, "1", important);
            dlist_add_str(out, P_FLEX_SHRINK, "1", important);
            dlist_add_str(out, P_FLEX_BASIS, "auto", important);
        } else if (tok_eq(&toks[0], "initial")) {
            dlist_add_str(out, P_FLEX_GROW, "0", important);
            dlist_add_str(out, P_FLEX_SHRINK, "1", important);
            dlist_add_str(out, P_FLEX_BASIS, "auto", important);
        } else {
            const ctok_t* grow = NULL;
            const ctok_t* shrink = NULL;
            const ctok_t* basis = NULL;
            int numbers = 0;
            for (int i = 0; i < nt; ++i) {
                if (!basis && !tok_looks_like_length(&toks[i]) && !tok_eq(&toks[i], "auto") &&
                    !tok_eq(&toks[i], "content") && !tok_eq(&toks[i], "min-content") &&
                    !tok_eq(&toks[i], "max-content")) {
                    /* unitless number */
                    if (numbers == 0) grow = &toks[i];
                    else if (numbers == 1) shrink = &toks[i];
                    numbers++;
                } else if (!basis) {
                    basis = &toks[i];
                }
            }
            if (!grow) grow = &toks[0];
            dlist_add(out, P_FLEX_GROW, grow->s, grow->n, important);
            if (shrink) dlist_add(out, P_FLEX_SHRINK, shrink->s, shrink->n, important);
            else dlist_add_str(out, P_FLEX_SHRINK, "1", important);
            if (basis) dlist_add(out, P_FLEX_BASIS, basis->s, basis->n, important);
            else dlist_add_str(out, P_FLEX_BASIS, numbers <= 1 ? "0px" : "auto", important);
        }
    } else if (strcmp(name, "flex-flow") == 0) {
        for (int i = 0; i < nt; ++i) {
            if (tok_eq(&toks[i], "row") || tok_eq(&toks[i], "row-reverse") ||
                tok_eq(&toks[i], "column") || tok_eq(&toks[i], "column-reverse"))
                dlist_add(out, P_FLEX_DIRECTION, toks[i].s, toks[i].n, important);
            else if (tok_eq(&toks[i], "nowrap") || tok_eq(&toks[i], "wrap") ||
                     tok_eq(&toks[i], "wrap-reverse"))
                dlist_add(out, P_FLEX_WRAP, toks[i].s, toks[i].n, important);
        }
    } else if (strcmp(name, "gap") == 0) {
        dlist_add(out, P_GAP_ROW, toks[0].s, toks[0].n, important);
        dlist_add(out, P_GAP_COLUMN, (nt > 1 ? &toks[1] : &toks[0])->s,
                  (nt > 1 ? &toks[1] : &toks[0])->n, important);
        /* also emit the longhand names so that gap is usable for both axes */
    } else if (strcmp(name, "overflow") == 0) {
        dlist_add(out, P_OVERFLOW_X, toks[0].s, toks[0].n, important);
        dlist_add(out, P_OVERFLOW_Y, (nt > 1 ? &toks[1] : &toks[0])->s,
                  (nt > 1 ? &toks[1] : &toks[0])->n, important);
    } else if (strcmp(name, "text-decoration") == 0) {
        dlist_add(out, P_TEXT_DECORATION, value, strlen(value), important);
    } else if (strcmp(name, "font") == 0) {
        const ctok_t* size_tok = NULL;
        const ctok_t* weight_tok = NULL;
        const ctok_t* style_tok = NULL;
        for (int i = 0; i < nt; ++i) {
            if (tok_eq(&toks[i], "italic") || tok_eq(&toks[i], "oblique")) { style_tok = &toks[i]; continue; }
            if (tok_eq(&toks[i], "bold") || tok_eq(&toks[i], "bolder") || tok_eq(&toks[i], "lighter")) {
                weight_tok = &toks[i]; continue;
            }
            if (toks[i].n == 3 && (tok_eq(&toks[i], "100") || tok_eq(&toks[i], "200") ||
                tok_eq(&toks[i], "300") || tok_eq(&toks[i], "400") || tok_eq(&toks[i], "500") ||
                tok_eq(&toks[i], "600") || tok_eq(&toks[i], "700") || tok_eq(&toks[i], "800") ||
                tok_eq(&toks[i], "900"))) { weight_tok = &toks[i]; continue; }
            if (tok_eq(&toks[i], "normal") || tok_eq(&toks[i], "small-caps")) continue;
            /* first remaining token is font-size (possibly size/line-height) */
            size_tok = &toks[i];
            break;
        }
        if (!size_tok) return;
        const char* slash = NULL;
        for (size_t k = 0; k < size_tok->n; ++k) if (size_tok->s[k] == '/') { slash = size_tok->s + k; break; }
        if (slash) {
            dlist_add(out, P_FONT_SIZE, size_tok->s, (size_t)(slash - size_tok->s), important);
            dlist_add(out, P_LINE_HEIGHT, slash + 1, size_tok->n - (size_t)(slash - size_tok->s) - 1, important);
        } else {
            dlist_add(out, P_FONT_SIZE, size_tok->s, size_tok->n, important);
        }
        if (weight_tok) dlist_add(out, P_FONT_WEIGHT, weight_tok->s, weight_tok->n, important);
        else dlist_add_str(out, P_FONT_WEIGHT, "normal", important);
        if (style_tok) dlist_add(out, P_FONT_STYLE, style_tok->s, style_tok->n, important);
        else dlist_add_str(out, P_FONT_STYLE, "normal", important);
    }
}

/* Parse a declaration block (between { and }).  Appends to out. */
static void parse_declarations(const char* css, size_t len, dlist_t* out) {
    size_t i = 0;
    while (i < len) {
        /* find end of declaration (semicolon at depth 0, not in string) */
        size_t start = i;
        int depth = 0;
        while (i < len) {
            char c = css[i];
            if (c == '"' || c == '\'') {
                char q = c; ++i;
                while (i < len && css[i] != q) { if (css[i] == '\\' && i + 1 < len) ++i; ++i; }
                if (i < len) ++i;
                continue;
            }
            if (c == '/' && i + 1 < len && css[i + 1] == '*') {
                i += 2;
                while (i + 1 < len && !(css[i] == '*' && css[i + 1] == '/')) ++i;
                if (i + 1 < len) i += 2; else i = len;
                continue;
            }
            if (c == '(') ++depth;
            else if (c == ')') { if (depth > 0) --depth; }
            else if (c == ';' && depth == 0) break;
            ++i;
        }
        size_t end = i;
        if (i < len && css[i] == ';') ++i;
        /* split property : value */
        size_t colon = start;
        depth = 0;
        for (; colon < end; ++colon) {
            char c = css[colon];
            if (c == '(') ++depth;
            else if (c == ')') { if (depth > 0) --depth; }
            else if (c == ':' && depth == 0) break;
        }
        if (colon >= end) continue;
        char pname[64];
        size_t pn = colon - start;
        while (pn > 0 && (css[start] == ' ' || css[start] == '\t' || css[start] == '\n' || css[start] == '\r')) { start++; pn--; }
        while (pn > 0 && (css[start + pn - 1] == ' ' || css[start + pn - 1] == '\t' ||
                          css[start + pn - 1] == '\n' || css[start + pn - 1] == '\r')) pn--;
        if (pn == 0 || pn >= sizeof(pname)) continue;
        for (size_t k = 0; k < pn; ++k) {
            char c = css[start + k];
            pname[k] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
        }
        pname[pn] = 0;
        /* strip comments from value */
        char* val = bdom_strndup(css + colon + 1, end - colon - 1);
        if (!val) continue;
        /* remove comments in place */
        {
            char* w = val;
            char* r = val;
            while (*r) {
                if (r[0] == '/' && r[1] == '*') {
                    r += 2;
                    while (*r && !(r[0] == '*' && r[1] == '/')) ++r;
                    if (*r) r += 2;
                } else {
                    *w++ = *r++;
                }
            }
            *w = 0;
        }
        const char* vs; size_t vl;
        css_trim(val, &vs, &vl);
        int important = 0;
        /* detect trailing !important */
        if (vl >= 10) {
            const char* tail = vs + vl - 10;
            while (tail > vs && (tail[-1] == ' ' || tail[-1] == '\t' || tail[-1] == '\n' || tail[-1] == '\r')) --tail;
            /* simpler: scan backwards for '!' */
            const char* bang = NULL;
            for (const char* q = vs + vl; q > vs; --q) {
                if (q[-1] == '!') { bang = q - 1; break; }
                char c = q[-1];
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == ' ' || c == '\t' || c == '\n' || c == '\r')) break;
            }
            if (bang) {
                char imp[16];
                size_t il = (size_t)((vs + vl) - (bang + 1));
                if (il < sizeof(imp)) {
                    for (size_t k = 0; k < il; ++k) {
                        char c = bang[1 + k];
                        imp[k] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
                    }
                    imp[il] = 0;
                    while (il > 0 && (imp[il - 1] == ' ' || imp[il - 1] == '\t')) imp[--il] = 0;
                    if (strcmp(imp, "important") == 0) {
                        important = 1;
                        vl = (size_t)(bang - vs);
                        while (vl > 0 && (vs[vl - 1] == ' ' || vs[vl - 1] == '\t')) --vl;
                    }
                }
            }
        }
        if (vl > 0) {
            char* vstr = bdom_strndup(vs, vl);
            if (vstr) {
                expand_declaration(out, pname, vstr, important);
                free(vstr);
            }
        }
        free(val);
    }
}

static void sheet_free(bcss_sheet_t* sheet) {
    if (!sheet) return;
    for (int i = 0; i < sheet->rule_count; ++i) {
        sel_list_free(&sheet->rules[i].selectors);
        for (int j = 0; j < sheet->rules[i].decl_count; ++j) free(sheet->rules[i].decls[j].value);
        free(sheet->rules[i].decls);
    }
    free(sheet->rules);
    free(sheet->base_url);
    free(sheet);
}

static int sheet_add_rule(bcss_sheet_t* sheet, bsel_list_t* sels, dlist_t* decls, int order) {
    if (sheet->rule_count == sheet->rule_cap) {
        int nc = sheet->rule_cap ? sheet->rule_cap * 2 : 8;
        bcss_rule_t* nr = (bcss_rule_t*)realloc(sheet->rules, (size_t)nc * sizeof(bcss_rule_t));
        if (!nr) return -1;
        sheet->rules = nr; sheet->rule_cap = nc;
    }
    bcss_rule_t* r = &sheet->rules[sheet->rule_count++];
    r->selectors = *sels;
    r->decls = decls->items;
    r->decl_count = decls->count;
    r->order = order;
    sels->items = NULL; sels->count = sels->cap = 0;
    decls->items = NULL; decls->count = decls->cap = 0;
    return 0;
}

/* Find the matching close brace/paren helper for at-rules. */
static const char* css_skip_block(const char* p, const char* end) {
    int depth = 0;
    while (p < end) {
        if (*p == '{') ++depth;
        else if (*p == '}') {
            --depth;
            if (depth <= 0) return p + 1;
        } else if (*p == '"' || *p == '\'') {
            char q = *p++;
            while (p < end && *p != q) { if (*p == '\\' && p + 1 < end) ++p; ++p; }
            if (p < end) ++p;
            continue;
        } else if (p[0] == '/' && p + 1 < end && p[1] == '*') {
            p += 2;
            while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) ++p;
            if (p + 1 < end) p += 2;
            continue;
        }
        ++p;
    }
    return end;
}

static void css_parse_rules(const char* css, size_t len, bcss_sheet_t* sheet, bcss_ctx_t* ctx);

static void css_parse_at_rule(const char* css, size_t len, size_t* pi, bcss_sheet_t* sheet, bcss_ctx_t* ctx) {
    size_t i = *pi;
    size_t name_start = i + 1;
    size_t j = name_start;
    while (j < len && ((css[j] >= 'a' && css[j] <= 'z') || (css[j] >= 'A' && css[j] <= 'Z') ||
                       (css[j] >= '0' && css[j] <= '9') || css[j] == '-')) ++j;
    char name[32];
    size_t nl = j - name_start;
    if (nl >= sizeof(name)) nl = sizeof(name) - 1;
    for (size_t k = 0; k < nl; ++k) {
        char c = css[name_start + k];
        name[k] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    name[nl] = 0;
    /* find prelude end: '{' or ';' */
    size_t k = j;
    int depth = 0;
    while (k < len) {
        char c = css[k];
        if (c == '"' || c == '\'') {
            char q = c; ++k;
            while (k < len && css[k] != q) { if (css[k] == '\\' && k + 1 < len) ++k; ++k; }
            if (k < len) ++k;
            continue;
        }
        if (c == '/' && k + 1 < len && css[k + 1] == '*') {
            k += 2;
            while (k + 1 < len && !(css[k] == '*' && css[k + 1] == '/')) ++k;
            if (k + 1 < len) k += 2;
            continue;
        }
        if (c == '(') ++depth;
        else if (c == ')') { if (depth > 0) --depth; }
        if (depth == 0 && (c == '{' || c == ';')) break;
        ++k;
    }
    if (k >= len) { *pi = len; return; }
    if (css[k] == ';') { *pi = k + 1; return; }
    /* block starts at k */
    const char* block_end = css_skip_block(css + k, css + len);
    size_t inner_start = k + 1;
    size_t inner_len = (size_t)((block_end - css) - 1) - inner_start;
    if (strcmp(name, "media") == 0 || strcmp(name, "supports") == 0 || strcmp(name, "layer") == 0) {
        int skip = 0;
        /* Skip print-only media blocks; parse everything else. */
        for (size_t q = j; q < k; ++q) {
            if (q + 5 <= k && bdom_strncasecmp(css + q, "print", 5) == 0) {
                /* skip only when there is no screen/all nearby */
                skip = 1;
                for (size_t r = j; r + 6 <= k; ++r)
                    if (bdom_strncasecmp(css + r, "screen", 6) == 0 || bdom_strncasecmp(css + r, "all", 3) == 0) skip = 0;
                break;
            }
        }
        if (!skip) css_parse_rules(css + inner_start, inner_len, sheet, ctx);
    } else if (strcmp(name, "import") == 0) {
        /* @import rules are not fetched by the engine; callers handle <link>. */
    }
    *pi = (size_t)(block_end - css);
}

static void css_parse_rules(const char* css, size_t len, bcss_sheet_t* sheet, bcss_ctx_t* ctx) {
    size_t i = 0;
    while (i < len) {
        /* skip whitespace and comments */
        for (;;) {
            while (i < len && (css[i] == ' ' || css[i] == '\t' || css[i] == '\n' || css[i] == '\r' || css[i] == '\f')) ++i;
            if (i + 1 < len && css[i] == '/' && css[i + 1] == '*') {
                i += 2;
                while (i + 1 < len && !(css[i] == '*' && css[i + 1] == '/')) ++i;
                if (i + 1 < len) i += 2; else i = len;
            } else break;
        }
        if (i >= len) break;
        if (css[i] == '}') { ++i; continue; }
        if (css[i] == '@') {
            css_parse_at_rule(css, len, &i, sheet, ctx);
            continue;
        }
        /* selector prelude up to '{' */
        size_t sel_start = i;
        int depth = 0;
        while (i < len) {
            char c = css[i];
            if (c == '"' || c == '\'') {
                char q = c; ++i;
                while (i < len && css[i] != q) { if (css[i] == '\\' && i + 1 < len) ++i; ++i; }
                if (i < len) ++i;
                continue;
            }
            if (c == '/' && i + 1 < len && css[i + 1] == '*') {
                i += 2;
                while (i + 1 < len && !(css[i] == '*' && css[i + 1] == '/')) ++i;
                if (i + 1 < len) i += 2; else i = len;
                continue;
            }
            if (c == '(' || c == '[') ++depth;
            else if (c == ')' || c == ']') { if (depth > 0) --depth; }
            else if (c == '{' && depth == 0) break;
            else if (c == '}' && depth == 0) break;
            ++i;
        }
        if (i >= len) break;
        if (css[i] == '}') { ++i; continue; }
        size_t sel_len = i - sel_start;
        /* find matching close brace */
        const char* block_end = css_skip_block(css + i, css + len);
        size_t inner_start = i + 1;
        size_t inner_len = (size_t)((block_end - css) - 1) - inner_start;
        i = (size_t)(block_end - css);
        if (sel_len == 0) continue;
        char* sel = bdom_strndup(css + sel_start, sel_len);
        if (!sel) continue;
        bsel_list_t sels;
        if (sel_parse_list(sel, &sels) == 0) {
            dlist_t decls = {0};
            parse_declarations(css + inner_start, inner_len, &decls);
            if (decls.count > 0) sheet_add_rule(sheet, &sels, &decls, ctx->next_order++);
            else sel_list_free(&sels);
            dlist_free(&decls);
        }
        free(sel);
    }
}

/* ================================================================== */
/* Style computation                                                   */
/* ================================================================== */

static void style_resolve_line_height(bstyle_t* s) {
    if (s->line_height_normal) s->line_height = s->font_size * 1.2f;
    if (s->line_height < s->font_size * 1.0f) s->line_height = s->font_size * 1.0f;
}

static void style_initial(bstyle_t* s, const bstyle_t* parent) {
    memset(s, 0, sizeof(*s));
    s->display = BDISPLAY_INLINE;
    s->position = BPOS_STATIC;
    s->float_mode = BFLOAT_NONE;
    s->clear_mode = BCLEAR_NONE;
    s->box_sizing = BBOX_CONTENT;
    s->text_align = parent ? parent->text_align : BTALIGN_LEFT;
    s->white_space = parent ? parent->white_space : BWS_NORMAL;
    s->overflow_x = BOVERFLOW_VISIBLE;
    s->overflow_y = BOVERFLOW_VISIBLE;
    s->font_style = parent ? parent->font_style : BFSTYLE_NORMAL;
    s->font_weight = parent ? parent->font_weight : 400;
    s->text_decoration = parent ? parent->text_decoration : 0;
    s->visibility = parent ? parent->visibility : 0;
    s->line_height_normal = parent ? parent->line_height_normal : 1;
    s->font_size = parent ? parent->font_size : 16.0f;
    s->line_height = parent ? parent->line_height : 19.2f;
    s->flex_direction = BFLEX_ROW;
    s->flex_wrap = BWRAP_NOWRAP;
    s->justify_content = BJUSTIFY_START;
    s->align_items = BALIGN_STRETCH;
    s->vertical_align = BVALIGN_BASELINE;
    s->flex_grow = 0;
    s->flex_shrink = 1;
    s->width = s->height = blen_auto();
    s->min_width = blen_px(0);
    s->min_height = blen_px(0);
    s->max_width = s->max_height = blen_auto();
    for (int i = 0; i < 4; ++i) {
        s->margin[i] = blen_px(0);
        s->padding[i] = blen_px(0);
        s->border_width[i] = 0;
        s->border_style[i] = BBORDER_NONE;
        s->border_color[i] = BCOLOR_CURRENT;
    }
    s->top = s->right = s->bottom = s->left = blen_auto();
    s->flex_basis = blen_auto();
    s->gap_row = blen_px(0);
    s->gap_col = blen_px(0);
    s->color = parent ? parent->color : 0xFF000000u;
    s->background_color = BCOLOR_TRANSPARENT;
    s->background_image = NULL;
    s->border_radius = 0;
}

static void style_set_edges_px(blen_t e[4], float t, float r, float b, float l) {
    e[0] = blen_px(t); e[1] = blen_px(r); e[2] = blen_px(b); e[3] = blen_px(l);
}

static float ua_font_scale(const bnode_t* node) {
    const char* t = node->tag;
    if (strcmp(t, "h1") == 0) return 2.0f;
    if (strcmp(t, "h2") == 0) return 1.5f;
    if (strcmp(t, "h3") == 0) return 1.17f;
    if (strcmp(t, "h4") == 0) return 1.0f;
    if (strcmp(t, "h5") == 0) return 0.83f;
    if (strcmp(t, "h6") == 0) return 0.67f;
    if (strcmp(t, "small") == 0 || strcmp(t, "sub") == 0 || strcmp(t, "sup") == 0) return 0.83f;
    if (strcmp(t, "big") == 0) return 1.2f;
    return 1.0f;
}

static const char* input_type(const bnode_t* node) {
    const char* t = bdom_get_attr(node, "type");
    return (t && t[0]) ? t : "text";
}

static int str_eq_ci(const char* a, const char* b) { return a && b && bdom_strcasecmp(a, b) == 0; }

static void ua_apply_align_attr(const bnode_t* node, bstyle_t* s) {
    const char* a = bdom_get_attr(node, "align");
    if (!a) return;
    if (str_eq_ci(a, "center") || str_eq_ci(a, "middle")) s->text_align = BTALIGN_CENTER;
    else if (str_eq_ci(a, "right")) s->text_align = BTALIGN_RIGHT;
    else if (str_eq_ci(a, "left")) s->text_align = BTALIGN_LEFT;
}

static void ua_apply_dim_attrs(const bnode_t* node, bstyle_t* s) {
    const char* w = bdom_get_attr(node, "width");
    if (w && w[0]) {
        blen_t l;
        if (css_parse_len(w, s->font_size, 16.0f, &l, 0, 1)) s->width = l;
    }
    const char* h = bdom_get_attr(node, "height");
    if (h && h[0]) {
        blen_t l;
        if (css_parse_len(h, s->font_size, 16.0f, &l, 0, 1)) s->height = l;
    }
}

static void ua_apply_defaults(const bnode_t* node, bstyle_t* s) {
    const char* tag = node->tag;
    float fs = s->font_size;
    int is_block = 0;

    if (strcmp(tag, "html") == 0 || strcmp(tag, "body") == 0) {
        s->display = BDISPLAY_BLOCK;
        if (strcmp(tag, "body") == 0) {
            style_set_edges_px(s->margin, 8, 8, 8, 8);
        }
    } else if (strcmp(tag, "head") == 0 || strcmp(tag, "title") == 0 || strcmp(tag, "meta") == 0 ||
               strcmp(tag, "link") == 0 || strcmp(tag, "script") == 0 || strcmp(tag, "style") == 0 ||
               strcmp(tag, "base") == 0 || strcmp(tag, "noscript") == 0 || strcmp(tag, "template") == 0 ||
               strcmp(tag, "param") == 0 || strcmp(tag, "source") == 0 || strcmp(tag, "track") == 0 ||
               strcmp(tag, "area") == 0 || strcmp(tag, "map") == 0 || strcmp(tag, "datalist") == 0 ||
               strcmp(tag, "option") == 0 || strcmp(tag, "optgroup") == 0 ||
               strcmp(tag, "svg") == 0 || strcmp(tag, "canvas") == 0 || strcmp(tag, "video") == 0 ||
               strcmp(tag, "audio") == 0 || strcmp(tag, "iframe") == 0 || strcmp(tag, "embed") == 0 ||
               strcmp(tag, "object") == 0) {
        s->display = BDISPLAY_NONE;
        if (bdom_has_attr(node, "hidden")) s->display = BDISPLAY_NONE;
        return;
    } else if (strcmp(tag, "div") == 0 || strcmp(tag, "p") == 0 || strcmp(tag, "section") == 0 ||
               strcmp(tag, "article") == 0 || strcmp(tag, "header") == 0 || strcmp(tag, "footer") == 0 ||
               strcmp(tag, "nav") == 0 || strcmp(tag, "main") == 0 || strcmp(tag, "aside") == 0 ||
               strcmp(tag, "form") == 0 || strcmp(tag, "fieldset") == 0 || strcmp(tag, "figure") == 0 ||
               strcmp(tag, "figcaption") == 0 || strcmp(tag, "address") == 0 || strcmp(tag, "details") == 0 ||
               strcmp(tag, "summary") == 0 || strcmp(tag, "dl") == 0 || strcmp(tag, "dt") == 0 ||
               strcmp(tag, "dd") == 0 || strcmp(tag, "blockquote") == 0 || strcmp(tag, "center") == 0 ||
               strcmp(tag, "hgroup") == 0 || strcmp(tag, "menu") == 0 || strcmp(tag, "search") == 0 ||
               strcmp(tag, "dialog") == 0 || strcmp(tag, "ul") == 0 || strcmp(tag, "ol") == 0 ||
               strcmp(tag, "li") == 0 || strcmp(tag, "pre") == 0 || strcmp(tag, "hr") == 0 ||
               strcmp(tag, "legend") == 0 || strcmp(tag, "caption") == 0) {
        is_block = 1;
        s->display = (strcmp(tag, "li") == 0) ? BDISPLAY_LIST_ITEM : BDISPLAY_BLOCK;
    } else if (strcmp(tag, "h1") == 0 || strcmp(tag, "h2") == 0 || strcmp(tag, "h3") == 0 ||
               strcmp(tag, "h4") == 0 || strcmp(tag, "h5") == 0 || strcmp(tag, "h6") == 0) {
        is_block = 1;
        s->display = BDISPLAY_BLOCK;
        s->font_weight = 700;
    } else if (strcmp(tag, "table") == 0) {
        s->display = BDISPLAY_TABLE;
    } else if (strcmp(tag, "thead") == 0) {
        s->display = BDISPLAY_TABLE_HEADER_GROUP;
    } else if (strcmp(tag, "tbody") == 0) {
        s->display = BDISPLAY_TABLE_ROW_GROUP;
    } else if (strcmp(tag, "tfoot") == 0) {
        s->display = BDISPLAY_TABLE_FOOTER_GROUP;
    } else if (strcmp(tag, "tr") == 0) {
        s->display = BDISPLAY_TABLE_ROW;
    } else if (strcmp(tag, "td") == 0) {
        s->display = BDISPLAY_TABLE_CELL;
        style_set_edges_px(s->padding, 1, 1, 1, 1);
        s->vertical_align = BVALIGN_MIDDLE;
    } else if (strcmp(tag, "th") == 0) {
        s->display = BDISPLAY_TABLE_CELL;
        style_set_edges_px(s->padding, 1, 1, 1, 1);
        s->font_weight = 700;
        s->text_align = BTALIGN_CENTER;
        s->vertical_align = BVALIGN_MIDDLE;
    } else if (strcmp(tag, "img") == 0) {
        s->display = BDISPLAY_INLINE_BLOCK;
        ua_apply_dim_attrs(node, s);
    } else if (strcmp(tag, "br") == 0 || strcmp(tag, "wbr") == 0) {
        s->display = BDISPLAY_INLINE;
    } else if (strcmp(tag, "input") == 0) {
        const char* ty = input_type(node);
        s->display = BDISPLAY_INLINE_BLOCK;
        s->color = 0xFF000000u;
        if (str_eq_ci(ty, "hidden")) {
            s->display = BDISPLAY_NONE;
        } else if (str_eq_ci(ty, "checkbox") || str_eq_ci(ty, "radio")) {
            s->width = blen_px(13);
            s->height = blen_px(13);
            style_set_edges_px(s->padding, 0, 0, 0, 0);
            style_set_edges_px(s->margin, 3, 3, 3, 3);
            s->background_color = BCOLOR_TRANSPARENT;
            for (int i = 0; i < 4; ++i) { s->border_width[i] = 0; s->border_style[i] = BBORDER_NONE; }
        } else if (str_eq_ci(ty, "submit") || str_eq_ci(ty, "button") || str_eq_ci(ty, "reset")) {
            style_set_edges_px(s->padding, 3, 10, 3, 10);
            style_set_edges_px(s->margin, 1, 2, 1, 2);
            for (int i = 0; i < 4; ++i) {
                s->border_width[i] = 1; s->border_style[i] = BBORDER_SOLID; s->border_color[i] = 0xFF767676u;
            }
            s->background_color = 0xFFE2E2E2u;
            s->text_align = BTALIGN_CENTER;
            s->border_radius = 2;
        } else if (str_eq_ci(ty, "image")) {
            s->display = BDISPLAY_INLINE_BLOCK;
            s->border_width[0] = s->border_width[1] = s->border_width[2] = s->border_width[3] = 0;
            ua_apply_dim_attrs(node, s);
        } else if (str_eq_ci(ty, "file") || str_eq_ci(ty, "range") || str_eq_ci(ty, "color")) {
            s->display = BDISPLAY_INLINE_BLOCK;
        } else {
            style_set_edges_px(s->padding, 2, 4, 2, 4);
            style_set_edges_px(s->margin, 0, 0, 0, 0);
            for (int i = 0; i < 4; ++i) {
                s->border_width[i] = 1; s->border_style[i] = BBORDER_SOLID; s->border_color[i] = 0xFF767676u;
            }
            s->background_color = 0xFFFFFFFFu;
        }
    } else if (strcmp(tag, "button") == 0) {
        s->display = BDISPLAY_INLINE_BLOCK;
        s->color = 0xFF000000u;
        style_set_edges_px(s->padding, 3, 10, 3, 10);
        style_set_edges_px(s->margin, 1, 2, 1, 2);
        for (int i = 0; i < 4; ++i) {
            s->border_width[i] = 1; s->border_style[i] = BBORDER_SOLID; s->border_color[i] = 0xFF767676u;
        }
        s->background_color = 0xFFE2E2E2u;
        s->text_align = BTALIGN_CENTER;
        s->border_radius = 2;
    } else if (strcmp(tag, "select") == 0) {
        s->display = BDISPLAY_INLINE_BLOCK;
        s->color = 0xFF000000u;
        style_set_edges_px(s->padding, 2, 4, 2, 4);
        for (int i = 0; i < 4; ++i) {
            s->border_width[i] = 1; s->border_style[i] = BBORDER_SOLID; s->border_color[i] = 0xFF767676u;
        }
        s->background_color = 0xFFFFFFFFu;
    } else if (strcmp(tag, "textarea") == 0) {
        s->display = BDISPLAY_INLINE_BLOCK;
        s->color = 0xFF000000u;
        s->white_space = BWS_PRE_WRAP;
        style_set_edges_px(s->padding, 2, 2, 2, 2);
        for (int i = 0; i < 4; ++i) {
            s->border_width[i] = 1; s->border_style[i] = BBORDER_SOLID; s->border_color[i] = 0xFF767676u;
        }
        s->background_color = 0xFFFFFFFFu;
    }

    if (bdom_has_attr(node, "hidden")) s->display = BDISPLAY_NONE;

    /* margins / typography for block elements */
    if (is_block) {
        if (strcmp(tag, "p") == 0) {
            style_set_edges_px(s->margin, fs, 0, fs, 0);
        } else if (strcmp(tag, "ul") == 0 || strcmp(tag, "ol") == 0 || strcmp(tag, "menu") == 0) {
            style_set_edges_px(s->margin, fs, 0, fs, 0);
            s->padding[3] = blen_px(40);
        } else if (strcmp(tag, "dl") == 0) {
            style_set_edges_px(s->margin, fs, 0, fs, 0);
        } else if (strcmp(tag, "dd") == 0) {
            s->margin[3] = blen_px(40);
        } else if (strcmp(tag, "dt") == 0) {
            s->font_weight = 700;
        } else if (strcmp(tag, "blockquote") == 0 || strcmp(tag, "figure") == 0) {
            style_set_edges_px(s->margin, fs, 40, fs, 40);
        } else if (strcmp(tag, "pre") == 0) {
            style_set_edges_px(s->margin, fs, 0, fs, 0);
            s->white_space = BWS_PRE;
        } else if (strcmp(tag, "h1") == 0 || strcmp(tag, "h2") == 0 || strcmp(tag, "h3") == 0 ||
                   strcmp(tag, "h4") == 0 || strcmp(tag, "h5") == 0 || strcmp(tag, "h6") == 0) {
            float mt = 0.67f, mb = 0.67f;
            if (tag[1] == '2') { mt = mb = 0.83f; }
            else if (tag[1] == '3') { mt = mb = 1.0f; }
            else if (tag[1] == '4') { mt = mb = 1.33f; }
            else if (tag[1] == '5') { mt = mb = 1.67f; }
            else if (tag[1] == '6') { mt = mb = 2.33f; }
            style_set_edges_px(s->margin, fs * mt, 0, fs * mb, 0);
        } else if (strcmp(tag, "hr") == 0) {
            style_set_edges_px(s->margin, fs * 0.5f, 0, fs * 0.5f, 0);
            s->margin[1] = blen_auto();
            s->margin[3] = blen_auto();
            s->border_width[0] = 1;
            s->border_style[0] = BBORDER_SOLID;
            s->border_color[0] = 0xFF808080u;
        } else if (strcmp(tag, "fieldset") == 0) {
            style_set_edges_px(s->padding, fs * 0.35f, fs * 0.75f, fs * 0.625f, fs * 0.75f);
            style_set_edges_px(s->margin, 0, 2, 0, 2);
            for (int i = 0; i < 4; ++i) {
                s->border_width[i] = 1; s->border_style[i] = BBORDER_SOLID; s->border_color[i] = 0xFFC0C0C0u;
            }
        } else if (strcmp(tag, "legend") == 0) {
            s->padding[2] = blen_px(0.625f * fs);
        }
    }

    /* inline presentational tags */
    if (strcmp(tag, "b") == 0 || strcmp(tag, "strong") == 0) s->font_weight = 700;
    if (strcmp(tag, "i") == 0 || strcmp(tag, "em") == 0 || strcmp(tag, "cite") == 0 ||
        strcmp(tag, "var") == 0 || strcmp(tag, "dfn") == 0 || strcmp(tag, "address") == 0)
        s->font_style = BFSTYLE_ITALIC;
    if (strcmp(tag, "u") == 0 || strcmp(tag, "ins") == 0) s->text_decoration |= BDEC_UNDERLINE;
    if (strcmp(tag, "s") == 0 || strcmp(tag, "strike") == 0 || strcmp(tag, "del") == 0)
        s->text_decoration |= BDEC_LINE_THROUGH;
    if (strcmp(tag, "center") == 0) s->text_align = BTALIGN_CENTER;
    if (strcmp(tag, "nobr") == 0) s->white_space = BWS_NOWRAP;
    if (strcmp(tag, "sub") == 0) s->vertical_align = BVALIGN_SUB;
    if (strcmp(tag, "sup") == 0) s->vertical_align = BVALIGN_SUPER;
    if (strcmp(tag, "a") == 0 && bdom_get_attr(node, "href")) {
        s->color = 0xFF0000EEu;
        s->text_decoration |= BDEC_UNDERLINE;
    }
    if (is_block || strcmp(tag, "a") == 0 || strcmp(tag, "body") == 0 || strcmp(tag, "table") == 0 ||
        strcmp(tag, "tr") == 0 || strcmp(tag, "td") == 0 || strcmp(tag, "th") == 0 || strcmp(tag, "img") == 0 ||
        strcmp(tag, "input") == 0 || strcmp(tag, "button") == 0 || strcmp(tag, "select") == 0) {
        ua_apply_align_attr(node, s);
    }
    const char* bg = bdom_get_attr(node, "bgcolor");
    if (bg && bg[0]) {
        uint32_t c;
        if (css_parse_color(bg, &c)) s->background_color = c;
    }
    if (strcmp(tag, "table") == 0) {
        ua_apply_dim_attrs(node, s);
        const char* b = bdom_get_attr(node, "border");
        if (b && b[0] && b[0] != '0') {
            /* table borders are applied per cell during table layout via attributes */
        }
        const char* cellpad = bdom_get_attr(node, "cellpadding");
        if (cellpad && cellpad[0]) { /* read in table layout */ }
    } else if (strcmp(tag, "td") == 0 || strcmp(tag, "th") == 0) {
        ua_apply_dim_attrs(node, s);
    }
}

/* ---- property application helpers ---- */

static int style_len_val(const char* v, float em, float root_fs, blen_t* out, int allow_auto, int allow_pct) {
    return css_parse_len(v, em, root_fs, out, allow_auto, allow_pct);
}

static int style_side_index(uint16_t prop, uint16_t first) {
    return (int)(prop - first);
}

static int apply_font_size_value(bstyle_t* s, const char* value, const bstyle_t* parent) {
    char buf[64];
    if (!css_copy_lower(value, buf, sizeof(buf))) return 0;
    float pfs = parent ? parent->font_size : 16.0f;
    float v;
    if (strcmp(buf, "xx-small") == 0) v = 9;
    else if (strcmp(buf, "x-small") == 0) v = 10;
    else if (strcmp(buf, "small") == 0) v = 13;
    else if (strcmp(buf, "medium") == 0) v = 16;
    else if (strcmp(buf, "large") == 0) v = 18;
    else if (strcmp(buf, "x-large") == 0) v = 24;
    else if (strcmp(buf, "xx-large") == 0) v = 32;
    else if (strcmp(buf, "smaller") == 0) v = pfs * 0.83f;
    else if (strcmp(buf, "larger") == 0) v = pfs * 1.2f;
    else if (strcmp(buf, "inherit") == 0) v = pfs;
    else {
        blen_t l;
        if (!css_parse_len(buf, pfs, 16.0f, &l, 0, 1)) return 0;
        v = (l.unit == BLEN_PCT) ? l.v * pfs / 100.0f : l.v;
    }
    if (v < 4) v = 4;
    if (v > 400) v = 400;
    s->font_size = v;
    return 1;
}

static void apply_bg_image(bstyle_t* s, const char* value, const char* base_url, const bdoc_t* doc) {
    const char* st; size_t n;
    css_trim(value, &st, &n);
    if (n == 0) return;
    if (n == 4 && bdom_strncasecmp(st, "none", 4) == 0) {
        free(s->background_image);
        s->background_image = NULL;
        return;
    }
    if (!(n > 5 && bdom_strncasecmp(st, "url(", 4) == 0)) return;
    const char* a = st + 4;
    const char* e = st + n;
    while (a < e && (*a == ' ' || *a == '\t')) ++a;
    while (e > a && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == ')')) --e;
    if (a < e && (*a == '"' || *a == '\'')) {
        char q = *a++;
        if (e > a && e[-1] == q) --e;
    }
    if (e <= a) return;
    char* u = bdom_strndup(a, (size_t)(e - a));
    if (!u) return;
    char resolved[BDOM_URL_MAX];
    const char* base = (base_url && base_url[0]) ? base_url : (doc ? doc->base_url : "");
    if (bdom_resolve_url(base, u, resolved, sizeof(resolved)) != 0) {
        free(u);
        return;
    }
    free(u);
    free(s->background_image);
    s->background_image = bdom_strdup(resolved);
}

/* Apply one longhand declaration.  root_fs is used for rem units. */
static void apply_prop(bstyle_t* s, uint16_t prop, const char* value, const char* base_url,
                       const bdoc_t* doc, const bstyle_t* parent, float root_fs) {
    char buf[200];
    float fs = s->font_size;
    if (prop == P_BACKGROUND_IMAGE) {
        apply_bg_image(s, value, base_url, doc);
        return;
    }
    if (!css_copy_lower(value, buf, sizeof(buf))) return;
    if (strcmp(buf, "inherit") == 0) {
        if (parent) {
            /* Copy the corresponding property from the parent style. */
            if (prop >= P_MARGIN_TOP && prop <= P_MARGIN_LEFT) s->margin[style_side_index(prop, P_MARGIN_TOP)] = parent->margin[style_side_index(prop, P_MARGIN_TOP)];
            else if (prop >= P_PADDING_TOP && prop <= P_PADDING_LEFT) s->padding[style_side_index(prop, P_PADDING_TOP)] = parent->padding[style_side_index(prop, P_PADDING_TOP)];
            else if (prop >= P_BORDER_TOP_WIDTH && prop <= P_BORDER_LEFT_WIDTH) s->border_width[style_side_index(prop, P_BORDER_TOP_WIDTH)] = parent->border_width[style_side_index(prop, P_BORDER_TOP_WIDTH)];
            else if (prop >= P_BORDER_TOP_STYLE && prop <= P_BORDER_LEFT_STYLE) s->border_style[style_side_index(prop, P_BORDER_TOP_STYLE)] = parent->border_style[style_side_index(prop, P_BORDER_TOP_STYLE)];
            else if (prop >= P_BORDER_TOP_COLOR && prop <= P_BORDER_LEFT_COLOR) s->border_color[style_side_index(prop, P_BORDER_TOP_COLOR)] = parent->border_color[style_side_index(prop, P_BORDER_TOP_COLOR)];
            else if (prop == P_DISPLAY) s->display = parent->display;
            else if (prop == P_POSITION) s->position = parent->position;
            else if (prop == P_FLOAT) s->float_mode = parent->float_mode;
            else if (prop == P_CLEAR) s->clear_mode = parent->clear_mode;
            else if (prop == P_BOX_SIZING) s->box_sizing = parent->box_sizing;
            else if (prop == P_WIDTH) s->width = parent->width;
            else if (prop == P_HEIGHT) s->height = parent->height;
            else if (prop == P_MIN_WIDTH) s->min_width = parent->min_width;
            else if (prop == P_MAX_WIDTH) s->max_width = parent->max_width;
            else if (prop == P_MIN_HEIGHT) s->min_height = parent->min_height;
            else if (prop == P_MAX_HEIGHT) s->max_height = parent->max_height;
            else if (prop == P_BORDER_RADIUS) s->border_radius = parent->border_radius;
            else if (prop == P_BACKGROUND_COLOR) s->background_color = parent->background_color;
            else if (prop == P_COLOR) s->color = parent->color;
            else if (prop == P_FONT_SIZE) s->font_size = parent->font_size;
            else if (prop == P_FONT_WEIGHT) s->font_weight = parent->font_weight;
            else if (prop == P_FONT_STYLE) s->font_style = parent->font_style;
            else if (prop == P_LINE_HEIGHT) { s->line_height = parent->line_height; s->line_height_normal = parent->line_height_normal; }
            else if (prop == P_TEXT_ALIGN) s->text_align = parent->text_align;
            else if (prop == P_WHITE_SPACE) s->white_space = parent->white_space;
            else if (prop == P_TEXT_DECORATION) s->text_decoration = parent->text_decoration;
            else if (prop == P_OVERFLOW_X) s->overflow_x = parent->overflow_x;
            else if (prop == P_OVERFLOW_Y) s->overflow_y = parent->overflow_y;
            else if (prop == P_VISIBILITY) s->visibility = parent->visibility;
            else if (prop == P_FLEX_DIRECTION) s->flex_direction = parent->flex_direction;
            else if (prop == P_FLEX_WRAP) s->flex_wrap = parent->flex_wrap;
            else if (prop == P_JUSTIFY_CONTENT) s->justify_content = parent->justify_content;
            else if (prop == P_ALIGN_ITEMS) s->align_items = parent->align_items;
            else if (prop == P_FLEX_GROW) s->flex_grow = parent->flex_grow;
            else if (prop == P_FLEX_SHRINK) s->flex_shrink = parent->flex_shrink;
            else if (prop == P_FLEX_BASIS) s->flex_basis = parent->flex_basis;
            else if (prop == P_GAP_ROW) s->gap_row = parent->gap_row;
            else if (prop == P_GAP_COLUMN) s->gap_col = parent->gap_col;
            else if (prop == P_VERTICAL_ALIGN) s->vertical_align = parent->vertical_align;
            else if (prop == P_TOP) s->top = parent->top;
            else if (prop == P_RIGHT) s->right = parent->right;
            else if (prop == P_BOTTOM) s->bottom = parent->bottom;
            else if (prop == P_LEFT) s->left = parent->left;
        }
        return;
    }
    if (strcmp(buf, "initial") == 0 || strcmp(buf, "unset") == 0) {
        /* reset to initial/inherited values via a temporary initial style */
        bstyle_t tmp;
        const bstyle_t* base_parent = (strcmp(buf, "unset") == 0) ? parent : NULL;
        style_initial(&tmp, base_parent);
        if (prop >= P_MARGIN_TOP && prop <= P_MARGIN_LEFT) s->margin[style_side_index(prop, P_MARGIN_TOP)] = tmp.margin[style_side_index(prop, P_MARGIN_TOP)];
        else if (prop >= P_PADDING_TOP && prop <= P_PADDING_LEFT) s->padding[style_side_index(prop, P_PADDING_TOP)] = tmp.padding[style_side_index(prop, P_PADDING_TOP)];
        else if (prop >= P_BORDER_TOP_WIDTH && prop <= P_BORDER_LEFT_WIDTH) s->border_width[style_side_index(prop, P_BORDER_TOP_WIDTH)] = tmp.border_width[style_side_index(prop, P_BORDER_TOP_WIDTH)];
        else if (prop >= P_BORDER_TOP_STYLE && prop <= P_BORDER_LEFT_STYLE) s->border_style[style_side_index(prop, P_BORDER_TOP_STYLE)] = tmp.border_style[style_side_index(prop, P_BORDER_TOP_STYLE)];
        else if (prop >= P_BORDER_TOP_COLOR && prop <= P_BORDER_LEFT_COLOR) s->border_color[style_side_index(prop, P_BORDER_TOP_COLOR)] = tmp.border_color[style_side_index(prop, P_BORDER_TOP_COLOR)];
        else if (prop == P_DISPLAY) s->display = BDISPLAY_INLINE;
        else if (prop == P_POSITION) s->position = BPOS_STATIC;
        else if (prop == P_FLOAT) s->float_mode = BFLOAT_NONE;
        else if (prop == P_CLEAR) s->clear_mode = BCLEAR_NONE;
        else if (prop == P_BOX_SIZING) s->box_sizing = BBOX_CONTENT;
        else if (prop == P_WIDTH) s->width = blen_auto();
        else if (prop == P_HEIGHT) s->height = blen_auto();
        else if (prop == P_MIN_WIDTH) s->min_width = blen_px(0);
        else if (prop == P_MAX_WIDTH) s->max_width = blen_auto();
        else if (prop == P_MIN_HEIGHT) s->min_height = blen_px(0);
        else if (prop == P_MAX_HEIGHT) s->max_height = blen_auto();
        else if (prop == P_BORDER_RADIUS) s->border_radius = 0;
        else if (prop == P_BACKGROUND_COLOR) s->background_color = BCOLOR_TRANSPARENT;
        else if (prop == P_BACKGROUND_IMAGE) { free(s->background_image); s->background_image = NULL; }
        else if (prop == P_COLOR) s->color = tmp.color;
        else if (prop == P_FONT_SIZE) s->font_size = tmp.font_size;
        else if (prop == P_FONT_WEIGHT) s->font_weight = tmp.font_weight;
        else if (prop == P_FONT_STYLE) s->font_style = tmp.font_style;
        else if (prop == P_LINE_HEIGHT) { s->line_height = tmp.line_height; s->line_height_normal = tmp.line_height_normal; }
        else if (prop == P_TEXT_ALIGN) s->text_align = tmp.text_align;
        else if (prop == P_WHITE_SPACE) s->white_space = tmp.white_space;
        else if (prop == P_TEXT_DECORATION) s->text_decoration = tmp.text_decoration;
        else if (prop == P_OVERFLOW_X) s->overflow_x = BOVERFLOW_VISIBLE;
        else if (prop == P_OVERFLOW_Y) s->overflow_y = BOVERFLOW_VISIBLE;
        else if (prop == P_VISIBILITY) s->visibility = tmp.visibility;
        else if (prop == P_FLEX_DIRECTION) s->flex_direction = BFLEX_ROW;
        else if (prop == P_FLEX_WRAP) s->flex_wrap = BWRAP_NOWRAP;
        else if (prop == P_JUSTIFY_CONTENT) s->justify_content = BJUSTIFY_START;
        else if (prop == P_ALIGN_ITEMS) s->align_items = BALIGN_STRETCH;
        else if (prop == P_FLEX_GROW) s->flex_grow = 0;
        else if (prop == P_FLEX_SHRINK) s->flex_shrink = 1;
        else if (prop == P_FLEX_BASIS) s->flex_basis = blen_auto();
        else if (prop == P_GAP_ROW) s->gap_row = blen_px(0);
        else if (prop == P_GAP_COLUMN) s->gap_col = blen_px(0);
        else if (prop == P_VERTICAL_ALIGN) s->vertical_align = BVALIGN_BASELINE;
        else if (prop == P_TOP) s->top = blen_auto();
        else if (prop == P_RIGHT) s->right = blen_auto();
        else if (prop == P_BOTTOM) s->bottom = blen_auto();
        else if (prop == P_LEFT) s->left = blen_auto();
        return;
    }

    /* margin / padding groups */
    if (prop >= P_MARGIN_TOP && prop <= P_MARGIN_LEFT) {
        blen_t l;
        if (style_len_val(buf, fs, root_fs, &l, 1, 1)) s->margin[style_side_index(prop, P_MARGIN_TOP)] = l;
        return;
    }
    if (prop >= P_PADDING_TOP && prop <= P_PADDING_LEFT) {
        blen_t l;
        if (style_len_val(buf, fs, root_fs, &l, 0, 1)) s->padding[style_side_index(prop, P_PADDING_TOP)] = l;
        return;
    }
    if (prop >= P_BORDER_TOP_WIDTH && prop <= P_BORDER_LEFT_WIDTH) {
        float w;
        if (css_parse_border_width(buf, fs, &w)) s->border_width[style_side_index(prop, P_BORDER_TOP_WIDTH)] = w;
        return;
    }
    if (prop >= P_BORDER_TOP_STYLE && prop <= P_BORDER_LEFT_STYLE) {
        uint8_t st = (strcmp(buf, "none") == 0 || strcmp(buf, "hidden") == 0) ? BBORDER_NONE : BBORDER_SOLID;
        s->border_style[style_side_index(prop, P_BORDER_TOP_STYLE)] = st;
        return;
    }
    if (prop >= P_BORDER_TOP_COLOR && prop <= P_BORDER_LEFT_COLOR) {
        uint32_t c;
        if (css_parse_color(buf, &c)) s->border_color[style_side_index(prop, P_BORDER_TOP_COLOR)] = c;
        return;
    }

    switch (prop) {
        case P_DISPLAY:
            if (strcmp(buf, "block") == 0 || strcmp(buf, "flow-root") == 0 || strcmp(buf, "grid") == 0 ||
                strcmp(buf, "list-item") == 0 || strcmp(buf, "table-caption") == 0) s->display = BDISPLAY_BLOCK;
            else if (strcmp(buf, "inline") == 0) s->display = BDISPLAY_INLINE;
            else if (strcmp(buf, "inline-block") == 0) s->display = BDISPLAY_INLINE_BLOCK;
            else if (strcmp(buf, "inline-flex") == 0) s->display = BDISPLAY_FLEX;
            else if (strcmp(buf, "none") == 0) s->display = BDISPLAY_NONE;
            else if (strcmp(buf, "flex") == 0) s->display = BDISPLAY_FLEX;
            else if (strcmp(buf, "table") == 0 || strcmp(buf, "inline-table") == 0) s->display = BDISPLAY_TABLE;
            else if (strcmp(buf, "table-row") == 0) s->display = BDISPLAY_TABLE_ROW;
            else if (strcmp(buf, "table-cell") == 0) s->display = BDISPLAY_TABLE_CELL;
            else if (strcmp(buf, "table-row-group") == 0) s->display = BDISPLAY_TABLE_ROW_GROUP;
            else if (strcmp(buf, "table-header-group") == 0) s->display = BDISPLAY_TABLE_HEADER_GROUP;
            else if (strcmp(buf, "table-footer-group") == 0) s->display = BDISPLAY_TABLE_FOOTER_GROUP;
            return;
        case P_POSITION:
            if (strcmp(buf, "static") == 0) s->position = BPOS_STATIC;
            else if (strcmp(buf, "relative") == 0) s->position = BPOS_RELATIVE;
            else if (strcmp(buf, "absolute") == 0) s->position = BPOS_ABSOLUTE;
            else if (strcmp(buf, "fixed") == 0) s->position = BPOS_FIXED;
            else if (strcmp(buf, "sticky") == 0) s->position = BPOS_RELATIVE;
            return;
        case P_FLOAT:
            if (strcmp(buf, "left") == 0 || strcmp(buf, "inline-start") == 0) s->float_mode = BFLOAT_LEFT;
            else if (strcmp(buf, "right") == 0 || strcmp(buf, "inline-end") == 0) s->float_mode = BFLOAT_RIGHT;
            else if (strcmp(buf, "none") == 0) s->float_mode = BFLOAT_NONE;
            return;
        case P_CLEAR:
            if (strcmp(buf, "left") == 0) s->clear_mode = BCLEAR_LEFT;
            else if (strcmp(buf, "right") == 0) s->clear_mode = BCLEAR_RIGHT;
            else if (strcmp(buf, "both") == 0) s->clear_mode = BCLEAR_BOTH;
            else if (strcmp(buf, "none") == 0) s->clear_mode = BCLEAR_NONE;
            return;
        case P_BOX_SIZING:
            if (strcmp(buf, "border-box") == 0) s->box_sizing = BBOX_BORDER;
            else if (strcmp(buf, "content-box") == 0) s->box_sizing = BBOX_CONTENT;
            return;
        case P_WIDTH: case P_HEIGHT: case P_MIN_WIDTH: case P_MAX_WIDTH: case P_MIN_HEIGHT: case P_MAX_HEIGHT: {
            blen_t l;
            int allow_auto = (prop == P_WIDTH || prop == P_HEIGHT || prop == P_MAX_WIDTH || prop == P_MAX_HEIGHT);
            if (style_len_val(buf, fs, root_fs, &l, allow_auto, 1)) {
                if (l.unit == BLEN_AUTO) {
                    if (prop == P_WIDTH) s->width = l;
                    else if (prop == P_HEIGHT) s->height = l;
                    else if (prop == P_MAX_WIDTH) s->max_width = l;
                    else if (prop == P_MAX_HEIGHT) s->max_height = l;
                    else if (prop == P_MIN_WIDTH) s->min_width = l;
                    else s->min_height = l;
                } else {
                    if (prop == P_WIDTH) s->width = l;
                    else if (prop == P_HEIGHT) s->height = l;
                    else if (prop == P_MAX_WIDTH) s->max_width = l;
                    else if (prop == P_MAX_HEIGHT) s->max_height = l;
                    else if (prop == P_MIN_WIDTH) s->min_width = l;
                    else s->min_height = l;
                }
            }
            return;
        }
        case P_BORDER_RADIUS: {
            ctok_t toks[4];
            int nt = css_tokens(buf, toks, 4);
            if (nt > 0) {
                float v;
                const char* e;
                if (css_parse_float(toks[0].s, &v, &e)) {
                    if (*e == '%') v = v * fs / 100.0f;
                    else if (*e == 'e' || *e == 'r') v = v * fs;
                    if (v < 0) v = 0;
                    if (v > 255) v = 255;
                    s->border_radius = (uint8_t)(v + 0.5f);
                }
            }
            return;
        }
        case P_BACKGROUND_COLOR: {
            uint32_t c;
            if (css_parse_color(buf, &c)) {
                if (c == BCOLOR_CURRENT) c = s->color;
                s->background_color = c;
            }
            return;
        }
        case P_COLOR: {
            uint32_t c;
            if (css_parse_color(buf, &c) && c != BCOLOR_CURRENT) s->color = c;
            return;
        }
        case P_FONT_SIZE:
            apply_font_size_value(s, value, parent);
            return;
        case P_FONT_WEIGHT:
            if (strcmp(buf, "normal") == 0) s->font_weight = 400;
            else if (strcmp(buf, "bold") == 0) s->font_weight = 700;
            else if (strcmp(buf, "bolder") == 0) s->font_weight = 700;
            else if (strcmp(buf, "lighter") == 0) s->font_weight = 300;
            else {
                float w;
                const char* e;
                if (css_parse_float(buf, &w, &e)) {
                    if (w < 100) w = 100;
                    if (w > 900) w = 900;
                    s->font_weight = (uint16_t)w;
                }
            }
            return;
        case P_FONT_STYLE:
            if (strcmp(buf, "italic") == 0 || strcmp(buf, "oblique") == 0) s->font_style = BFSTYLE_ITALIC;
            else if (strcmp(buf, "normal") == 0) s->font_style = BFSTYLE_NORMAL;
            return;
        case P_LINE_HEIGHT: {
            if (strcmp(buf, "normal") == 0) {
                s->line_height_normal = 1;
                s->line_height = fs * 1.2f;
                return;
            }
            float v;
            const char* e;
            if (css_parse_float(buf, &v, &e)) {
                if (*e == 0) { s->line_height = v * fs; s->line_height_normal = 0; return; }
                if (strcmp(e, "px") == 0) { s->line_height = v; s->line_height_normal = 0; return; }
                if (strcmp(e, "em") == 0) { s->line_height = v * fs; s->line_height_normal = 0; return; }
                if (strcmp(e, "rem") == 0) { s->line_height = v * root_fs; s->line_height_normal = 0; return; }
                if (strcmp(e, "%") == 0) { s->line_height = v * fs / 100.0f; s->line_height_normal = 0; return; }
                if (strcmp(e, "pt") == 0) { s->line_height = v * 1.3333f; s->line_height_normal = 0; return; }
            }
            return;
        }
        case P_TEXT_ALIGN:
            if (strcmp(buf, "center") == 0) s->text_align = BTALIGN_CENTER;
            else if (strcmp(buf, "right") == 0 || strcmp(buf, "end") == 0) s->text_align = BTALIGN_RIGHT;
            else if (strcmp(buf, "left") == 0 || strcmp(buf, "start") == 0 || strcmp(buf, "justify") == 0)
                s->text_align = BTALIGN_LEFT;
            return;
        case P_WHITE_SPACE:
            if (strcmp(buf, "normal") == 0) s->white_space = BWS_NORMAL;
            else if (strcmp(buf, "pre") == 0) s->white_space = BWS_PRE;
            else if (strcmp(buf, "nowrap") == 0) s->white_space = BWS_NOWRAP;
            else if (strcmp(buf, "pre-wrap") == 0) s->white_space = BWS_PRE_WRAP;
            else if (strcmp(buf, "pre-line") == 0) s->white_space = BWS_PRE_LINE;
            return;
        case P_TEXT_DECORATION: {
            uint8_t bits = 0;
            if (strstr(buf, "underline")) bits |= BDEC_UNDERLINE;
            if (strstr(buf, "line-through")) bits |= BDEC_LINE_THROUGH;
            if (strstr(buf, "overline")) bits |= BDEC_OVERLINE;
            s->text_decoration = bits;
            return;
        }
        case P_OVERFLOW_X:
        case P_OVERFLOW_Y: {
            uint8_t o = (strcmp(buf, "visible") == 0) ? BOVERFLOW_VISIBLE : BOVERFLOW_HIDDEN;
            if (prop == P_OVERFLOW_X) s->overflow_x = o;
            else s->overflow_y = o;
            return;
        }
        case P_VISIBILITY:
            if (strcmp(buf, "visible") == 0) s->visibility = 0;
            else if (strcmp(buf, "hidden") == 0 || strcmp(buf, "collapse") == 0) s->visibility = 1;
            return;
        case P_FLEX_DIRECTION:
            if (strcmp(buf, "row") == 0) s->flex_direction = BFLEX_ROW;
            else if (strcmp(buf, "row-reverse") == 0) s->flex_direction = BFLEX_ROW_REVERSE;
            else if (strcmp(buf, "column") == 0) s->flex_direction = BFLEX_COLUMN;
            else if (strcmp(buf, "column-reverse") == 0) s->flex_direction = BFLEX_COLUMN_REVERSE;
            return;
        case P_FLEX_WRAP:
            if (strcmp(buf, "wrap") == 0 || strcmp(buf, "wrap-reverse") == 0) s->flex_wrap = BWRAP_WRAP;
            else if (strcmp(buf, "nowrap") == 0) s->flex_wrap = BWRAP_NOWRAP;
            return;
        case P_JUSTIFY_CONTENT:
            if (strcmp(buf, "flex-start") == 0 || strcmp(buf, "start") == 0 || strcmp(buf, "left") == 0 || strcmp(buf, "normal") == 0) s->justify_content = BJUSTIFY_START;
            else if (strcmp(buf, "flex-end") == 0 || strcmp(buf, "end") == 0 || strcmp(buf, "right") == 0) s->justify_content = BJUSTIFY_END;
            else if (strcmp(buf, "center") == 0) s->justify_content = BJUSTIFY_CENTER;
            else if (strcmp(buf, "space-between") == 0) s->justify_content = BJUSTIFY_BETWEEN;
            else if (strcmp(buf, "space-around") == 0) s->justify_content = BJUSTIFY_AROUND;
            else if (strcmp(buf, "space-evenly") == 0) s->justify_content = BJUSTIFY_EVENLY;
            return;
        case P_ALIGN_ITEMS:
            if (strcmp(buf, "stretch") == 0 || strcmp(buf, "normal") == 0) s->align_items = BALIGN_STRETCH;
            else if (strcmp(buf, "flex-start") == 0 || strcmp(buf, "start") == 0) s->align_items = BALIGN_START;
            else if (strcmp(buf, "flex-end") == 0 || strcmp(buf, "end") == 0) s->align_items = BALIGN_END;
            else if (strcmp(buf, "center") == 0) s->align_items = BALIGN_CENTER;
            else if (strcmp(buf, "baseline") == 0) s->align_items = BALIGN_BASELINE;
            return;
        case P_FLEX_GROW: case P_FLEX_SHRINK: {
            float v;
            const char* e;
            if (css_parse_float(buf, &v, &e) && v >= 0) {
                if (prop == P_FLEX_GROW) s->flex_grow = v;
                else s->flex_shrink = v;
            }
            return;
        }
        case P_FLEX_BASIS: {
            blen_t l;
            if (strcmp(buf, "auto") == 0 || strcmp(buf, "content") == 0) s->flex_basis = blen_auto();
            else if (strcmp(buf, "min-content") == 0 || strcmp(buf, "max-content") == 0) s->flex_basis = blen_auto();
            else if (style_len_val(buf, fs, root_fs, &l, 0, 1)) s->flex_basis = l;
            return;
        }
        case P_GAP_ROW: case P_GAP_COLUMN: {
            blen_t l;
            if (strcmp(buf, "normal") == 0) { l = blen_px(0); }
            else if (!style_len_val(buf, fs, root_fs, &l, 0, 1)) return;
            if (l.unit == BLEN_AUTO) l = blen_px(0);
            if (prop == P_GAP_ROW) s->gap_row = l;
            else s->gap_col = l;
            return;
        }
        case P_VERTICAL_ALIGN:
            if (strcmp(buf, "baseline") == 0) s->vertical_align = BVALIGN_BASELINE;
            else if (strcmp(buf, "top") == 0) s->vertical_align = BVALIGN_TOP;
            else if (strcmp(buf, "middle") == 0) s->vertical_align = BVALIGN_MIDDLE;
            else if (strcmp(buf, "bottom") == 0) s->vertical_align = BVALIGN_BOTTOM;
            else if (strcmp(buf, "sub") == 0) s->vertical_align = BVALIGN_SUB;
            else if (strcmp(buf, "super") == 0) s->vertical_align = BVALIGN_SUPER;
            return;
        case P_TOP: case P_RIGHT: case P_BOTTOM: case P_LEFT: {
            blen_t l;
            if (style_len_val(buf, fs, root_fs, &l, 1, 1)) {
                if (prop == P_TOP) s->top = l;
                else if (prop == P_RIGHT) s->right = l;
                else if (prop == P_BOTTOM) s->bottom = l;
                else s->left = l;
            }
            return;
        }
        default:
            return;
    }
}

typedef struct bcand {
    const bdecl_t* decl;
    const char* base_url;
    uint32_t spec;
    int order;
} bcand_t;

static int cand_better(const bcand_t* nw, const bcand_t* old) {
    if (nw->decl->important != old->decl->important)
        return nw->decl->important > old->decl->important;
    if (nw->spec != old->spec) return nw->spec > old->spec;
    return nw->order >= old->order;
}

static void consider_decls(const bdecl_t* decls, int count, uint32_t spec, int order,
                           const char* base_url, bcand_t* win, uint8_t* has) {
    for (int i = 0; i < count; ++i) {
        uint16_t p = decls[i].prop;
        if (p >= P_COUNT) continue;
        bcand_t c;
        c.decl = &decls[i];
        c.base_url = base_url;
        c.spec = spec;
        c.order = order;
        if (!has[p] || cand_better(&c, &win[p])) {
            win[p] = c;
            has[p] = 1;
        }
    }
}

#define INLINE_SPEC 0x01000000u
#define INLINE_ORDER 0x3FFFFFFF

static void compute_node_style(bdoc_t* doc, bnode_t* node, const bstyle_t* parent,
                               bcss_sheet_t** sheets, int sheet_count) {
    if (node->type != BNODE_ELEMENT) return;
    bstyle_t* s = (bstyle_t*)calloc(1, sizeof(bstyle_t));
    if (!s) return;
    if (node->style) bstyle_destroy(node->style);
    node->style = s;
    style_initial(s, parent);

    bcand_t win[P_COUNT];
    uint8_t has[P_COUNT];
    memset(has, 0, sizeof(has));
    float root_fs = 16.0f;

    /* 1. Author rules, in cascade order. */
    for (int si = 0; si < sheet_count; ++si) {
        bcss_sheet_t* sheet = sheets[si];
        if (!sheet) continue;
        for (int ri = 0; ri < sheet->rule_count; ++ri) {
            bcss_rule_t* rule = &sheet->rules[ri];
            int matched = 0;
            uint32_t spec = sel_list_match_spec(&rule->selectors, node, &matched);
            if (!matched) continue;
            consider_decls(rule->decls, rule->decl_count, spec, rule->order,
                           sheet->base_url ? sheet->base_url : doc->base_url, win, has);
        }
    }

    /* 2. Inline style attribute. */
    dlist_t inline_decls = {0};
    const char* inline_attr = bdom_get_attr(node, "style");
    if (inline_attr && inline_attr[0]) {
        parse_declarations(inline_attr, strlen(inline_attr), &inline_decls);
        if (inline_decls.count > 0) {
            consider_decls(inline_decls.items, inline_decls.count, INLINE_SPEC, INLINE_ORDER,
                           doc->base_url, win, has);
        }
    }

    /* 3. Font size (inherited parent size is already in s->font_size). */
    float parent_fs = parent ? parent->font_size : 16.0f;
    if (has[P_FONT_SIZE]) {
        apply_font_size_value(s, win[P_FONT_SIZE].decl->value, parent);
    } else {
        float scale = ua_font_scale(node);
        if (scale != 1.0f) {
            float v = parent_fs * scale;
            if (v < 4) v = 4;
            if (v > 400) v = 400;
            s->font_size = v;
        }
    }

    /* 4. User-agent defaults (overridden by author declarations below). */
    ua_apply_defaults(node, s);

    /* 5. Apply cascaded declarations; color first so currentColor works. */
    if (has[P_COLOR]) apply_prop(s, P_COLOR, win[P_COLOR].decl->value, win[P_COLOR].base_url, doc, parent, root_fs);
    for (int p = 0; p < P_COUNT; ++p) {
        if (!has[p] || p == P_COLOR || p == P_FONT_SIZE) continue;
        apply_prop(s, (uint16_t)p, win[p].decl->value, win[p].base_url, doc, parent, root_fs);
    }
    /* font-size may have been reset by "initial"/"inherit" via apply above; clamp */
    if (s->font_size < 4) s->font_size = 4;
    if (s->font_size > 400) s->font_size = 400;
    style_resolve_line_height(s);

    /* resolve currentColor placeholders */
    for (int i = 0; i < 4; ++i) {
        if (s->border_color[i] == BCOLOR_CURRENT) s->border_color[i] = s->color;
    }

    dlist_free(&inline_decls);

    for (bnode_t* c = node->first_child; c; c = c->next) {
        if (c->type == BNODE_ELEMENT) compute_node_style(doc, c, s, sheets, sheet_count);
        else c->style = NULL;
    }
}

void bcss_compute_document(bdoc_t* doc) {
    if (!doc) return;
    bcss_ctx_t* ctx = (bcss_ctx_t*)doc->css;
    if (!ctx) {
        ctx = (bcss_ctx_t*)calloc(1, sizeof(bcss_ctx_t));
        if (!ctx) return;
        doc->css = ctx;
    }
    /* Parse <style> blocks into temporary sheets (external sheets come first). */
    bnode_t* style_nodes[32];
    int style_count = 0;
    /* Collect style elements in document order with a simple stack walk. */
    bnode_t* stack[BDOM_MAX_DEPTH * 2];
    int sp = 0;
    if (doc->root) stack[sp++] = doc->root;
    while (sp > 0) {
        bnode_t* n = stack[--sp];
        if (n->type == BNODE_ELEMENT && strcmp(n->tag, "style") == 0) {
            if (style_count < 32) style_nodes[style_count++] = n;
        }
        /* push children in reverse so they pop in document order */
        bnode_t* kids[BDOM_MAX_DEPTH * 2];
        int nk = 0;
        for (bnode_t* c = n->first_child; c && nk < BDOM_MAX_DEPTH * 2; c = c->next) kids[nk++] = c;
        for (int i = nk - 1; i >= 0; --i) {
            if (sp < BDOM_MAX_DEPTH * 2) stack[sp++] = kids[i];
        }
    }
    bcss_sheet_t* temps[32];
    int temp_count = 0;
    for (int i = 0; i < style_count; ++i) {
        char* text = bdom_text_content(style_nodes[i]);
        if (!text || !text[0]) { free(text); continue; }
        bcss_sheet_t* sheet = (bcss_sheet_t*)calloc(1, sizeof(bcss_sheet_t));
        if (sheet) {
            sheet->base_url = bdom_strdup(doc->base_url);
            css_parse_rules(text, strlen(text), sheet, ctx);
            temps[temp_count++] = sheet;
        }
        free(text);
    }
    int total = ctx->sheet_count + temp_count;
    bcss_sheet_t** all = NULL;
    if (total > 0) {
        all = (bcss_sheet_t**)malloc((size_t)total * sizeof(bcss_sheet_t*));
        if (all) {
            for (int i = 0; i < ctx->sheet_count; ++i) all[i] = ctx->sheets[i];
            for (int i = 0; i < temp_count; ++i) all[ctx->sheet_count + i] = temps[i];
        }
    }
    if (doc->html) compute_node_style(doc, doc->html, NULL, all, all ? total : 0);
    free(all);
    for (int i = 0; i < temp_count; ++i) sheet_free(temps[i]);
}

void bstyle_destroy(struct bstyle* style) {
    if (!style) return;
    free(style->background_image);
    free(style);
}

int bcss_add_sheet(bdoc_t* doc, const char* css, const char* base_url) {
    if (!doc || !css) return -1;
    bcss_ctx_t* ctx = (bcss_ctx_t*)doc->css;
    if (!ctx) {
        ctx = (bcss_ctx_t*)calloc(1, sizeof(bcss_ctx_t));
        if (!ctx) return -1;
        doc->css = ctx;
    }
    bcss_sheet_t* sheet = (bcss_sheet_t*)calloc(1, sizeof(bcss_sheet_t));
    if (!sheet) return -1;
    sheet->base_url = bdom_strdup(base_url ? base_url : doc->base_url);
    css_parse_rules(css, strlen(css), sheet, ctx);
    if (ctx->sheet_count == ctx->sheet_cap) {
        int nc = ctx->sheet_cap ? ctx->sheet_cap * 2 : 4;
        bcss_sheet_t** ns = (bcss_sheet_t**)realloc(ctx->sheets, (size_t)nc * sizeof(bcss_sheet_t*));
        if (!ns) { sheet_free(sheet); return -1; }
        ctx->sheets = ns; ctx->sheet_cap = nc;
    }
    ctx->sheets[ctx->sheet_count++] = sheet;
    doc->layout_valid = 0;
    return 0;
}

void bcss_doc_free(bdoc_t* doc) {
    if (!doc || !doc->css) return;
    bcss_ctx_t* ctx = (bcss_ctx_t*)doc->css;
    for (int i = 0; i < ctx->sheet_count; ++i) sheet_free(ctx->sheets[i]);
    free(ctx->sheets);
    free(ctx);
    doc->css = NULL;
}

/* ================================================================== */
/* Selector queries                                                    */
/* ================================================================== */

static bnode_t* query_first_rec(bnode_t* n, const bsel_list_t* list) {
    for (; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            for (int i = 0; i < list->count; ++i) {
                if (complex_matches(&list->items[i], n)) return n;
            }
            bnode_t* r = query_first_rec(n->first_child, list);
            if (r) return r;
        }
    }
    return NULL;
}

bnode_t* bcss_query_first(bnode_t* root, const char* selector, int include_root) {
    if (!root || !selector) return NULL;
    bsel_list_t list;
    if (sel_parse_list(selector, &list) != 0) return NULL;
    bnode_t* r = NULL;
    if (include_root && root->type == BNODE_ELEMENT) {
        for (int i = 0; i < list.count && !r; ++i) {
            if (complex_matches(&list.items[i], root)) r = root;
        }
    }
    if (!r) r = query_first_rec(root->first_child, &list);
    sel_list_free(&list);
    return r;
}

static void query_all_rec(bnode_t* n, const bsel_list_t* list, bnode_t** out, int max, int* count) {
    for (; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            if (*count < max) {
                for (int i = 0; i < list->count; ++i) {
                    if (complex_matches(&list->items[i], n)) { out[(*count)++] = n; break; }
                }
            }
            if (*count >= max) return;
            query_all_rec(n->first_child, list, out, max, count);
            if (*count >= max) return;
        }
    }
}

int bcss_query_all(bnode_t* root, const char* selector, bnode_t** out, int max, int include_root) {
    if (!root || !selector || !out || max <= 0) return 0;
    bsel_list_t list;
    if (sel_parse_list(selector, &list) != 0) return 0;
    int count = 0;
    if (include_root && root->type == BNODE_ELEMENT) {
        for (int i = 0; i < list.count; ++i) {
            if (complex_matches(&list.items[i], root)) { out[count++] = root; break; }
        }
    }
    if (count < max) query_all_rec(root->first_child, &list, out, max, &count);
    sel_list_free(&list);
    return count;
}

int bcss_matches(const bnode_t* node, const char* selector) {
    if (!node || node->type != BNODE_ELEMENT || !selector) return 0;
    bsel_list_t list;
    if (sel_parse_list(selector, &list) != 0) return 0;
    int matched = 0;
    for (int i = 0; i < list.count; ++i) {
        if (complex_matches(&list.items[i], node)) { matched = 1; break; }
    }
    sel_list_free(&list);
    return matched;
}
