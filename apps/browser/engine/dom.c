/* HTML5-tolerant DOM parser, tree manipulation and serialization.
 * Freestanding C11: only standard C library allocation/string functions. */
#include "dom.h"
#include "utf8.h"
#include <stdlib.h>
#include <string.h>

/* Implemented in style.c / forms.c. */
void bstyle_destroy(struct bstyle* style);
void bforms_node_removed(bnode_t* node);

/* ------------------------------------------------------------------ */
/* small utilities                                                     */
/* ------------------------------------------------------------------ */

int bdom_ascii_space(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static int dom_alpha(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static int dom_digit(int c) { return c >= '0' && c <= '9'; }
static int dom_alnum(int c) { return dom_alpha(c) || dom_digit(c); }
static char dom_lower(int c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c; }

char* bdom_strdup(const char* s) {
    if (!s) s = "";
    size_t n = strlen(s);
    char* p = (char*)malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    return p;
}

char* bdom_strndup(const char* s, size_t n) {
    char* p = (char*)malloc(n + 1);
    if (!p) return NULL;
    if (n) memcpy(p, s, n);
    p[n] = 0;
    return p;
}

int bdom_strcasecmp(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        int ca = dom_lower((unsigned char)*a);
        int cb = dom_lower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        ++a; ++b;
    }
    return dom_lower((unsigned char)*a) - dom_lower((unsigned char)*b);
}

int bdom_strncasecmp(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        int ca = dom_lower((unsigned char)a[i]);
        int cb = dom_lower((unsigned char)b[i]);
        if (ca != cb) return ca - cb;
        if (!a[i]) return 0;
    }
    return 0;
}

static char* dom_lower_copy(const char* s, size_t n) {
    char* p = (char*)malloc(n + 1);
    if (!p) return NULL;
    for (size_t i = 0; i < n; ++i) p[i] = dom_lower((unsigned char)s[i]);
    p[n] = 0;
    return p;
}

void bdom_free_string(char* s) { free(s); }

/* ------------------------------------------------------------------ */
/* growable string buffer                                              */
/* ------------------------------------------------------------------ */

typedef struct sbuf {
    char* data;
    size_t len;
    size_t cap;
} sbuf_t;

static int sb_reserve(sbuf_t* b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 0;
    size_t nc = b->cap ? b->cap * 2 : 64;
    while (nc < b->len + extra + 1) nc *= 2;
    char* nd = (char*)realloc(b->data, nc);
    if (!nd) return -1;
    b->data = nd;
    b->cap = nc;
    return 0;
}

static void sb_putc(sbuf_t* b, char c) {
    if (sb_reserve(b, 1)) return;
    b->data[b->len++] = c;
    b->data[b->len] = 0;
}

static void sb_append(sbuf_t* b, const char* s, size_t n) {
    if (sb_reserve(b, n)) return;
    if (n) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void sb_puts(sbuf_t* b, const char* s) { sb_append(b, s, strlen(s)); }

static void sb_append_cp(sbuf_t* b, uint32_t cp) {
    char tmp[4];
    int n = butf8_encode(cp, tmp);
    sb_append(b, tmp, (size_t)n);
}

static char* sb_take(sbuf_t* b) {
    if (!b->data) return bdom_strdup("");
    return b->data;
}

/* ------------------------------------------------------------------ */
/* entities                                                            */
/* ------------------------------------------------------------------ */

static const struct { const char* name; uint32_t cp; } g_entities[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''},
    {"nbsp", 0x00A0u}, {"copy", 0x00A9u}, {"reg", 0x00AEu}, {"trade", 0x2122u},
    {"mdash", 0x2014u}, {"ndash", 0x2013u}, {"hellip", 0x2026u},
    {"lsquo", 0x2018u}, {"rsquo", 0x2019u}, {"ldquo", 0x201Cu}, {"rdquo", 0x201Du},
    {"laquo", 0x00ABu}, {"raquo", 0x00BBu}, {"bull", 0x2022u}, {"middot", 0x00B7u},
    {"times", 0x00D7u}, {"divide", 0x00F7u}, {"plusmn", 0x00B1u}, {"deg", 0x00B0u},
    {"euro", 0x20ACu}, {"pound", 0x00A3u}, {"yen", 0x00A5u}, {"cent", 0x00A2u},
    {"sect", 0x00A7u}, {"para", 0x00B6u}, {"micro", 0x00B5u}, {"frac12", 0x00BDu},
    {"frac14", 0x00BCu}, {"frac34", 0x00BEu}, {"sup2", 0x00B2u}, {"sup3", 0x00B3u},
    {"iexcl", 0x00A1u}, {"iquest", 0x00BFu}, {"shy", 0x00ADu},
    {"zwj", 0x200Du}, {"zwnj", 0x200Cu}, {"lrm", 0x200Eu}, {"rlm", 0x200Fu},
    {"ensp", 0x2002u}, {"emsp", 0x2003u}, {"thinsp", 0x2009u},
    {"larr", 0x2190u}, {"rarr", 0x2192u}, {"uarr", 0x2191u}, {"darr", 0x2193u},
    {"harr", 0x2194u}, {"hearts", 0x2665u}, {"spades", 0x2660u},
    {"clubs", 0x2663u}, {"diams", 0x2666u}, {"check", 0x2713u},
    {"alpha", 0x03B1u}, {"beta", 0x03B2u}, {"gamma", 0x03B3u}, {"pi", 0x03C0u},
    {"sigma", 0x03C3u}, {"omega", 0x03C9u}, {"mu", 0x03BCu}, {"lambda", 0x03BBu},
    {"infin", 0x221Eu}, {"ne", 0x2260u}, {"le", 0x2264u}, {"ge", 0x2265u},
    {"minus", 0x2212u}, {"permil", 0x2030u}, {"prime", 0x2032u}, {"Prime", 0x2033u},
    {"dagger", 0x2020u}, {"Dagger", 0x2021u}, {"OElig", 0x0152u}, {"oelig", 0x0153u},
    {"szlig", 0x00DFu}, {"agrave", 0x00E0u}, {"aacute", 0x00E1u}, {"acirc", 0x00E2u},
    {"auml", 0x00E4u}, {"aring", 0x00E5u}, {"aelig", 0x00E6u}, {"ccedil", 0x00E7u},
    {"egrave", 0x00E8u}, {"eacute", 0x00E9u}, {"ecirc", 0x00EAu}, {"euml", 0x00EBu},
    {"igrave", 0x00ECu}, {"iacute", 0x00EDu}, {"icirc", 0x00EEu}, {"iuml", 0x00EFu},
    {"ntilde", 0x00F1u}, {"ograve", 0x00F2u}, {"oacute", 0x00F3u}, {"ocirc", 0x00F4u},
    {"otilde", 0x00F5u}, {"ouml", 0x00F6u}, {"oslash", 0x00F8u}, {"ugrave", 0x00F9u},
    {"uacute", 0x00FAu}, {"ucirc", 0x00FBu}, {"uuml", 0x00FCu}, {"yuml", 0x00FFu},
    {"Agrave", 0x00C0u}, {"Aacute", 0x00C1u}, {"Acirc", 0x00C2u}, {"Auml", 0x00C4u},
    {"Ccedil", 0x00C7u}, {"Egrave", 0x00C8u}, {"Eacute", 0x00C9u}, {"Ecirc", 0x00CAu},
    {"Ntilde", 0x00D1u}, {"Ouml", 0x00D6u}, {"Uuml", 0x00DCu},
    {"not", 0x00ACu}, {"macr", 0x00AFu}, {"acute", 0x00B4u}, {"cedil", 0x00B8u},
    {"curren", 0x00A4u}, {"brvbar", 0x00A6u}, {"uml", 0x00A8u}, {"ordf", 0x00AAu},
    {"ordm", 0x00BAu}, {"sup1", 0x00B9u}, {"raquo", 0x00BBu},
};

static uint32_t entity_lookup(const char* name) {
    for (size_t i = 0; i < sizeof(g_entities) / sizeof(g_entities[0]); ++i) {
        if (strcmp(g_entities[i].name, name) == 0) return g_entities[i].cp;
    }
    return 0;
}

/* Decode entities and normalize CR/CRLF/NUL in a byte range.  Always returns
 * a malloc'ed NUL-terminated string (never NULL unless out of memory). */
static char* dom_decode_entities(const char* s, size_t len) {
    sbuf_t b = {0};
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\r') {
            if (i + 1 < len && s[i + 1] == '\n') ++i;
            sb_putc(&b, '\n');
            ++i;
            continue;
        }
        if (c == 0) { sb_putc(&b, ' '); ++i; continue; }
        if (c != '&') { sb_putc(&b, (char)c); ++i; continue; }
        size_t j = i + 1;
        if (j < len && s[j] == '#') {
            size_t k = j + 1;
            uint32_t cp = 0;
            int base = 10, digits = 0;
            if (k < len && (s[k] == 'x' || s[k] == 'X')) { base = 16; ++k; }
            while (k < len) {
                int d = -1;
                char ch = s[k];
                if (ch >= '0' && ch <= '9') d = ch - '0';
                else if (base == 16 && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
                else if (base == 16 && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
                if (d < 0) break;
                if (cp <= 0x10FFFFu) {
                    cp = cp * (uint32_t)base + (uint32_t)d;
                    if (cp > 0x10FFFFu) cp = 0x110000u;
                }
                ++k; ++digits;
            }
            if (digits && k < len && s[k] == ';') {
                if (cp == 0 || (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) cp = 0xFFFDu;
                sb_append_cp(&b, cp);
                i = k + 1;
                continue;
            }
            sb_putc(&b, '&');
            ++i;
            continue;
        }
        size_t k = j;
        while (k < len && k - j < 16) {
            char ch = s[k];
            if (!(dom_alnum((unsigned char)ch))) break;
            ++k;
        }
        if (k > j && k < len && s[k] == ';') {
            char name[20];
            size_t n = k - j;
            if (n < sizeof(name)) {
                memcpy(name, s + j, n);
                name[n] = 0;
                uint32_t cp = entity_lookup(name);
                if (cp) {
                    sb_append_cp(&b, cp);
                    i = k + 1;
                    continue;
                }
            }
        }
        sb_putc(&b, '&');
        ++i;
    }
    return sb_take(&b);
}

/* ------------------------------------------------------------------ */
/* attributes                                                          */
/* ------------------------------------------------------------------ */

static int node_find_attr(const bnode_t* node, const char* name) {
    if (!node || node->type != BNODE_ELEMENT) return -1;
    for (int i = 0; i < node->attr_count; ++i) {
        if (strcmp(node->attr_names[i], name) == 0) return i;
    }
    return -1;
}

const char* bdom_get_attr(const bnode_t* node, const char* name) {
    if (!node || !name) return NULL;
    if (node->type != BNODE_ELEMENT) return NULL;
    char low[64];
    size_t n = strlen(name);
    if (n < sizeof(low)) {
        for (size_t i = 0; i <= n; ++i) low[i] = dom_lower((unsigned char)name[i]);
        int idx = node_find_attr(node, low);
        return idx >= 0 ? node->attr_values[idx] : NULL;
    }
    for (int i = 0; i < node->attr_count; ++i) {
        if (bdom_strcasecmp(node->attr_names[i], name) == 0) return node->attr_values[i];
    }
    return NULL;
}

int bdom_has_attr(const bnode_t* node, const char* name) {
    return bdom_get_attr(node, name) != NULL;
}

static void node_set_attr_owned(bnode_t* node, char* name_lower, char* value_owned) {
    if (!node || node->type != BNODE_ELEMENT) { free(name_lower); free(value_owned); return; }
    int idx = node_find_attr(node, name_lower);
    if (idx >= 0) {
        free(node->attr_names[idx]);
        free(node->attr_values[idx]);
        node->attr_names[idx] = name_lower;
        node->attr_values[idx] = value_owned;
    } else {
        if (node->attr_count == node->attr_cap) {
            int nc = node->attr_cap ? node->attr_cap * 2 : 4;
            char** nn = (char**)realloc(node->attr_names, (size_t)nc * sizeof(char*));
            if (!nn) { free(name_lower); free(value_owned); return; }
            node->attr_names = nn;
            char** nv = (char**)realloc(node->attr_values, (size_t)nc * sizeof(char*));
            if (!nv) { free(name_lower); free(value_owned); return; }
            node->attr_values = nv;
            node->attr_cap = nc;
        }
        node->attr_names[node->attr_count] = name_lower;
        node->attr_values[node->attr_count] = value_owned;
        node->attr_count++;
    }
    if (node->doc) node->doc->mutation++;
}

void bdom_set_attr(bnode_t* node, const char* name, const char* value) {
    if (!node || node->type != BNODE_ELEMENT || !name) return;
    char* ln = dom_lower_copy(name, strlen(name));
    char* val = bdom_strdup(value ? value : "");
    if (!ln || !val) { free(ln); free(val); return; }
    int idx = node_find_attr(node, ln);
    if (idx >= 0) {
        free(node->attr_values[idx]);
        node->attr_values[idx] = val;
        free(ln);
        if (node->doc) node->doc->mutation++;
        return;
    }
    node_set_attr_owned(node, ln, val);
}

int bdom_remove_attr(bnode_t* node, const char* name) {
    if (!node || node->type != BNODE_ELEMENT || !name) return 0;
    char low[64];
    size_t n = strlen(name);
    if (n >= sizeof(low)) return 0;
    for (size_t i = 0; i <= n; ++i) low[i] = dom_lower((unsigned char)name[i]);
    int idx = node_find_attr(node, low);
    if (idx < 0) return 0;
    free(node->attr_names[idx]);
    free(node->attr_values[idx]);
    for (int i = idx + 1; i < node->attr_count; ++i) {
        node->attr_names[i - 1] = node->attr_names[i];
        node->attr_values[i - 1] = node->attr_values[i];
    }
    node->attr_count--;
    if (node->doc) node->doc->mutation++;
    return 1;
}

/* Split a whitespace-separated class list token. */
static int class_has_token(const char* list, const char* cls) {
    if (!list || !cls || !*cls) return 0;
    size_t clen = strlen(cls);
    const char* p = list;
    while (*p) {
        while (*p && bdom_ascii_space((unsigned char)*p)) ++p;
        const char* s = p;
        while (*p && !bdom_ascii_space((unsigned char)*p)) ++p;
        if ((size_t)(p - s) == clen && memcmp(s, cls, clen) == 0) return 1;
    }
    return 0;
}

int bdom_has_class(const bnode_t* node, const char* cls) {
    return class_has_token(bdom_get_attr(node, "class"), cls);
}

static void class_edit(bnode_t* node, const char* cls, int add, int remove_all) {
    const char* cur = bdom_get_attr(node, "class");
    if (!cur) cur = "";
    sbuf_t b = {0};
    const char* p = cur;
    int found = 0;
    while (*p) {
        while (*p && bdom_ascii_space((unsigned char)*p)) ++p;
        const char* s = p;
        while (*p && !bdom_ascii_space((unsigned char)*p)) ++p;
        size_t n = (size_t)(p - s);
        if (!n) continue;
        int match = (n == strlen(cls) && memcmp(s, cls, n) == 0);
        if (match) {
            found = 1;
            if (remove_all) continue;
        }
        if (b.len) sb_putc(&b, ' ');
        sb_append(&b, s, n);
    }
    if (add && !found) {
        if (!found) {
            if (b.len) sb_putc(&b, ' ');
            sb_puts(&b, cls);
        }
    }
    bdom_set_attr(node, "class", b.data ? b.data : "");
    free(b.data);
}

void bdom_add_class(bnode_t* node, const char* cls) {
    if (!node || node->type != BNODE_ELEMENT || !cls || !*cls) return;
    if (class_has_token(bdom_get_attr(node, "class"), cls)) return;
    class_edit(node, cls, 1, 0);
}

void bdom_remove_class(bnode_t* node, const char* cls) {
    if (!node || node->type != BNODE_ELEMENT || !cls || !*cls) return;
    class_edit(node, cls, 0, 1);
}

int bdom_toggle_class(bnode_t* node, const char* cls, int force) {
    if (!node || node->type != BNODE_ELEMENT || !cls || !*cls) return 0;
    int has = class_has_token(bdom_get_attr(node, "class"), cls);
    int want = (force < 0) ? !has : (force ? 1 : 0);
    if (want && !has) class_edit(node, cls, 1, 0);
    else if (!want && has) class_edit(node, cls, 0, 1);
    return want;
}

const char* bdom_id(const bnode_t* node) {
    const char* id = bdom_get_attr(node, "id");
    return id ? id : "";
}

/* ------------------------------------------------------------------ */
/* node lifetime                                                       */
/* ------------------------------------------------------------------ */

static bnode_t* node_alloc(bdoc_t* doc, bnode_type_t type) {
    bnode_t* n = (bnode_t*)calloc(1, sizeof(bnode_t));
    if (!n) return NULL;
    n->type = (uint8_t)type;
    n->doc = doc;
    n->box_index = -1;
    return n;
}

bnode_t* bdom_create_element(bdoc_t* doc, const char* tag) {
    if (!doc) return NULL;
    bnode_t* n = node_alloc(doc, BNODE_ELEMENT);
    if (!n) return NULL;
    n->tag = dom_lower_copy(tag ? tag : "div", strlen(tag ? tag : "div"));
    if (!n->tag) { free(n); return NULL; }
    if (doc->mutation != 0xFFFFFFFFu) doc->mutation++;
    return n;
}

bnode_t* bdom_create_text(bdoc_t* doc, const char* text) {
    if (!doc) return NULL;
    bnode_t* n = node_alloc(doc, BNODE_TEXT);
    if (!n) return NULL;
    n->text = bdom_strdup(text ? text : "");
    if (!n->text) { free(n); return NULL; }
    return n;
}

void bdom_set_text_direct(bnode_t* node, const char* text) {
    if (!node || node->type != BNODE_TEXT) return;
    char* nt = bdom_strdup(text ? text : "");
    if (!nt) return;
    free(node->text);
    node->text = nt;
    if (node->doc) node->doc->mutation++;
}

/* Detach only: unlink from parent, no freeing. */
static void node_unlink(bnode_t* node) {
    if (!node || !node->parent) return;
    bnode_t* p = node->parent;
    if (node->prev) node->prev->next = node->next;
    else p->first_child = node->next;
    if (node->next) node->next->prev = node->prev;
    else p->last_child = node->prev;
    node->parent = NULL;
    node->prev = NULL;
    node->next = NULL;
}

void bdom_remove_child(bnode_t* parent, bnode_t* child) {
    if (!parent || !child || child->parent != parent) return;
    node_unlink(child);
    if (parent->doc) parent->doc->mutation++;
}

void bdom_append_child(bnode_t* parent, bnode_t* child) {
    if (!parent || !child || child == parent) return;
    if (child->type == BNODE_DOCUMENT) return;
    if (child->parent) node_unlink(child);
    child->parent = parent;
    child->prev = parent->last_child;
    child->next = NULL;
    if (parent->last_child) parent->last_child->next = child;
    else parent->first_child = child;
    parent->last_child = child;
    bdoc_t* doc = parent->doc;
    if (doc) {
        if (doc->mutation != 0xFFFFFFFFu) doc->mutation++;
        /* Objects moved from another document are rare; re-home the subtree. */
        if (child->doc != doc) {
            bnode_t* stack[BDOM_MAX_DEPTH];
            int sp = 0;
            if (sp < BDOM_MAX_DEPTH) stack[sp++] = child;
            while (sp > 0) {
                bnode_t* n = stack[--sp];
                n->doc = doc;
                for (bnode_t* c = n->first_child; c; c = c->next) {
                    if (sp < BDOM_MAX_DEPTH) stack[sp++] = c;
                }
            }
        }
    }
}

void bdom_insert_before(bnode_t* parent, bnode_t* child, bnode_t* ref) {
    if (!parent || !child || child == parent) return;
    if (!ref) { bdom_append_child(parent, child); return; }
    if (ref->parent != parent) return;
    if (child->parent) node_unlink(child);
    child->parent = parent;
    child->prev = ref->prev;
    child->next = ref;
    if (ref->prev) ref->prev->next = child;
    else parent->first_child = child;
    ref->prev = child;
    if (parent->doc && parent->doc->mutation != 0xFFFFFFFFu) parent->doc->mutation++;
}

void bdom_node_free(bnode_t* node) {
    if (!node) return;
    bnode_t* c = node->first_child;
    while (c) {
        bnode_t* n = c->next;
        bdom_node_free(c);
        c = n;
    }
    if (node->style) {
        bstyle_destroy(node->style);
        node->style = NULL;
    }
    if (node->form) {
        bforms_node_removed(node);
        node->form = NULL;
    }
    for (int i = 0; i < node->attr_count; ++i) {
        free(node->attr_names[i]);
        free(node->attr_values[i]);
    }
    free(node->attr_names);
    free(node->attr_values);
    free(node->tag);
    free(node->text);
    if (node->type == BNODE_ELEMENT || node->type == BNODE_DOCUMENT) {
        if (node->doc) node->doc->mutation++;
    }
    free(node);
}

void bdom_clear_children(bnode_t* node) {
    if (!node) return;
    bnode_t* c = node->first_child;
    while (c) {
        bnode_t* n = c->next;
        c->parent = NULL;
        c->prev = NULL;
        c->next = NULL;
        bdom_node_free(c);
        c = n;
    }
    node->first_child = node->last_child = NULL;
    if (node->doc && node->doc->mutation != 0xFFFFFFFFu) node->doc->mutation++;
}

void bdom_refresh_title(bdoc_t* doc) {
    if (!doc) return;
    char* title = NULL;
    bnode_t* t = doc->head ? bdom_find_child(doc->head, "title") : NULL;
    if (!t) t = bdom_get_first_by_tag(doc->root, "title");
    if (t) {
        char* raw = bdom_text_content(t);
        if (raw) {
            /* collapse whitespace runs and trim */
            sbuf_t b = {0};
            int pending_space = 0;
            for (const char* p = raw; *p; ++p) {
                if (bdom_ascii_space((unsigned char)*p)) {
                    if (b.len) pending_space = 1;
                } else {
                    if (pending_space) { sb_putc(&b, ' '); pending_space = 0; }
                    sb_putc(&b, *p);
                }
            }
            title = sb_take(&b);
            free(raw);
        }
    }
    if (!title) title = bdom_strdup("");
    if (title) {
        free(doc->title);
        doc->title = title;
    }
    /* <base href="..."> sets the document base URL (first one wins). */
    bnode_t* base = bdom_get_first_by_tag(doc->root, "base");
    if (base) {
        const char* href = bdom_get_attr(base, "href");
        if (href && href[0]) {
            char resolved[BDOM_URL_MAX];
            if (bdom_resolve_url(doc->base_url, href, resolved, sizeof(resolved)) == 0) {
                strncpy(doc->base_url, resolved, sizeof(doc->base_url) - 1);
                doc->base_url[sizeof(doc->base_url) - 1] = 0;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* URL resolution                                                      */
/* ------------------------------------------------------------------ */

int bdom_url_scheme(const char* url, char* scheme_out, size_t cap) {
    if (!url) return 0;
    const char* p = url;
    while (*p && bdom_ascii_space((unsigned char)*p)) ++p;
    if (!dom_alpha((unsigned char)*p)) return 0;
    const char* q = p + 1;
    while (*q && (dom_alnum((unsigned char)*q) || *q == '+' || *q == '-' || *q == '.')) ++q;
    if (*q != ':') return 0;
    if (scheme_out && cap) {
        size_t n = (size_t)(q - p);
        if (n >= cap) n = cap - 1;
        for (size_t i = 0; i < n; ++i) scheme_out[i] = dom_lower((unsigned char)p[i]);
        scheme_out[n] = 0;
    }
    return 1;
}

static int url_is_abs(const char* s, const char* scheme) {
    size_t n = strlen(scheme);
    if (strlen(s) < n + 1) return 0;
    if (bdom_strncasecmp(s, scheme, n) != 0) return 0;
    return s[n] == ':';
}

/* Normalize dot segments in a path component. Returns 0 / -1. */
static int url_normalize_path(const char* path, char* out, size_t cap) {
    if (!cap) return -1;
    size_t o = 0;
    out[o++] = '/';
    out[o] = 0;
    size_t plen = strlen(path);
    int trailing = plen > 0 && path[plen - 1] == '/';
    const char* p = path;
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char* s = p;
        while (*p && *p != '/') ++p;
        size_t n = (size_t)(p - s);
        if (n == 1 && s[0] == '.') continue;
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            if (o > 1) {
                --o;
                while (o > 1 && out[o - 1] != '/') --o;
            }
            continue;
        }
        if (o > 1 && out[o - 1] != '/') {
            if (o + 2 > cap) return -1;
            out[o++] = '/';
        }
        if (o + n + 2 > cap) return -1;
        memcpy(out + o, s, n);
        o += n;
        out[o] = 0;
    }
    if (trailing && o > 1 && out[o - 1] != '/') {
        if (o + 2 > cap) return -1;
        out[o++] = '/';
        out[o] = 0;
    }
    return 0;
}

static int url_append(char* out, size_t cap, size_t* len, const char* s, size_t n) {
    if (*len + n + 1 > cap) return -1;
    if (n) memcpy(out + *len, s, n);
    *len += n;
    out[*len] = 0;
    return 0;
}

int bdom_resolve_url(const char* base, const char* ref, char* out, size_t cap) {
    if (!out || !cap) return -1;
    out[0] = 0;
    if (!base) base = "";
    if (!ref) ref = "";
    /* trim ref */
    const char* r = ref;
    const char* re = ref + strlen(ref);
    while (r < re && bdom_ascii_space((unsigned char)*r)) ++r;
    while (re > r && bdom_ascii_space((unsigned char)re[-1])) --re;
    char* rf = bdom_strndup(r, (size_t)(re - r));
    if (!rf) return -1;
    int rc = 0;
    char scheme[16];
    if (bdom_url_scheme(rf, scheme, sizeof(scheme)) || (rf[0] == '/' && rf[1] == '/')) {
        if (rf[0] == '/' && rf[1] == '/' && !bdom_url_scheme(rf, scheme, sizeof(scheme))) {
            /* protocol-relative: inherit scheme from base */
            char bs[16];
            if (bdom_url_scheme(base, bs, sizeof(bs))) {
                size_t bl = strlen(bs);
                if (bl + 1 + strlen(rf) + 1 > cap) rc = -1;
                else {
                    memcpy(out, bs, bl);
                    out[bl] = ':';
                    memcpy(out + bl + 1, rf, strlen(rf) + 1);
                }
            } else {
                rc = -1;
            }
        } else {
            if (strlen(rf) + 1 > cap) rc = -1;
            else memcpy(out, rf, strlen(rf) + 1);
        }
        free(rf);
        return rc;
    }
    if (rf[0] == '#') {
        /* keep base without fragment, append new fragment */
        size_t blen = strlen(base);
        while (blen > 0 && base[blen - 1] != '#') {
            /* find '#' position */
            break;
        }
        const char* hash = strchr(base, '#');
        size_t keep = hash ? (size_t)(hash - base) : blen;
        if (keep + strlen(rf) + 1 > cap) rc = -1;
        else {
            memcpy(out, base, keep);
            memcpy(out + keep, rf, strlen(rf) + 1);
        }
        free(rf);
        return rc;
    }
    /* Find base origin (scheme://authority). */
    const char* colon = strchr(base, ':');
    if (!colon || colon[1] != '/' || colon[2] != '/') {
        /* Base is not hierarchical; keep ref resolved as-is. */
        if (strlen(rf) + 1 > cap) rc = -1;
        else memcpy(out, rf, strlen(rf) + 1);
        free(rf);
        return rc;
    }
    const char* auth = colon + 3;
    const char* auth_end = auth;
    while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') ++auth_end;
    size_t origin_len = (size_t)(auth_end - base); /* scheme://authority */
    /* base path (up to ? or #) */
    const char* bp = auth_end;
    const char* bp_end = bp;
    while (*bp_end && *bp_end != '?' && *bp_end != '#') ++bp_end;
    char base_path[BDOM_URL_MAX];
    size_t bplen = (size_t)(bp_end - bp);
    if (bplen >= sizeof(base_path)) bplen = sizeof(base_path) - 1;
    if (bplen == 0) {
        base_path[0] = '/';
        base_path[1] = 0;
    } else {
        memcpy(base_path, bp, bplen);
        base_path[bplen] = 0;
    }

    if (rf[0] == '?') {
        /* same path, new query */
        if (origin_len + strlen(base_path) + strlen(rf) + 1 > cap) { free(rf); return -1; }
        size_t len = 0;
        url_append(out, cap, &len, base, origin_len);
        url_append(out, cap, &len, base_path, strlen(base_path));
        if (url_append(out, cap, &len, rf, strlen(rf))) rc = -1;
        free(rf);
        return rc;
    }

    /* Split ref into path part and suffix (?query#frag). */
    const char* rp = rf;
    const char* rp_end = rf;
    while (*rp_end && *rp_end != '?' && *rp_end != '#') ++rp_end;
    const char* rsuffix = rp_end;
    char combined[BDOM_URL_MAX * 2];
    size_t clen = 0;
    if (rf[0] == '/') {
        clen = (size_t)(rp_end - rp);
        if (clen >= sizeof(combined)) { free(rf); return -1; }
        memcpy(combined, rp, clen);
        combined[clen] = 0;
    } else {
        /* base directory = base_path up to last '/' */
        size_t dir = strlen(base_path);
        while (dir > 0 && base_path[dir - 1] != '/') --dir;
        if (dir == 0) { base_path[0] = '/'; base_path[1] = 0; dir = 1; }
        size_t rplen = (size_t)(rp_end - rp);
        if (dir + rplen + 1 > sizeof(combined)) { free(rf); return -1; }
        memcpy(combined, base_path, dir);
        memcpy(combined + dir, rp, rplen);
        clen = dir + rplen;
        combined[clen] = 0;
    }
    char norm[BDOM_URL_MAX];
    if (url_normalize_path(combined, norm, sizeof(norm)) != 0) { free(rf); return -1; }
    size_t len = 0;
    if (url_append(out, cap, &len, base, origin_len) ||
        url_append(out, cap, &len, norm, strlen(norm)) ||
        url_append(out, cap, &len, rsuffix, strlen(rsuffix))) {
        rc = -1;
    }
    free(rf);
    return rc;
}

/* ------------------------------------------------------------------ */
/* queries and traversal                                               */
/* ------------------------------------------------------------------ */

static bnode_t* find_by_id_rec(bnode_t* n, const char* id) {
    for (; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            const char* nid = bdom_get_attr(n, "id");
            if (nid && strcmp(nid, id) == 0) return n;
            bnode_t* r = find_by_id_rec(n->first_child, id);
            if (r) return r;
        }
    }
    return NULL;
}

bnode_t* bdom_get_element_by_id(const bnode_t* root, const char* id) {
    if (!root || !id || !*id) return NULL;
    if (root->type == BNODE_ELEMENT && root->parent == NULL) {
        const char* nid = bdom_get_attr(root, "id");
        if (nid && strcmp(nid, id) == 0) return (bnode_t*)root;
    }
    return find_by_id_rec(root->first_child, id);
}

static void collect_by_tag(bnode_t* n, const char* tag, bnode_t** out, int max, int* count) {
    for (; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            if (strcmp(n->tag, tag) == 0 && *count < max) out[(*count)++] = n;
            collect_by_tag(n->first_child, tag, out, max, count);
        }
    }
}

bnode_t* bdom_get_first_by_tag(const bnode_t* root, const char* tag) {
    if (!root || !tag) return NULL;
    bnode_t* out[1];
    int count = 0;
    collect_by_tag(root->first_child, tag, out, 1, &count);
    return count ? out[0] : NULL;
}

int bdom_get_by_tag(const bnode_t* root, const char* tag, bnode_t** out, int max) {
    if (!root || !tag || !out || max <= 0) return 0;
    int count = 0;
    collect_by_tag(root->first_child, tag, out, max, &count);
    return count;
}

static void collect_by_class(bnode_t* n, const char* cls, bnode_t** out, int max, int* count) {
    for (; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            if (bdom_has_class(n, cls) && *count < max) out[(*count)++] = n;
            collect_by_class(n->first_child, cls, out, max, count);
        }
    }
}

int bdom_get_by_class(const bnode_t* root, const char* cls, bnode_t** out, int max) {
    if (!root || !cls || !out || max <= 0) return 0;
    int count = 0;
    collect_by_class(root->first_child, cls, out, max, &count);
    return count;
}

bnode_t* bdom_find_child(const bnode_t* parent, const char* tag) {
    if (!parent || !tag) return NULL;
    for (bnode_t* c = parent->first_child; c; c = c->next) {
        if (c->type == BNODE_ELEMENT && strcmp(c->tag, tag) == 0) return c;
    }
    return NULL;
}

bnode_t* bdom_next_element(const bnode_t* node) {
    if (!node) return NULL;
    for (bnode_t* n = node->next; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) return n;
    }
    return NULL;
}

bnode_t* bdom_prev_element(const bnode_t* node) {
    if (!node) return NULL;
    for (bnode_t* n = node->prev; n; n = n->prev) {
        if (n->type == BNODE_ELEMENT) return n;
    }
    return NULL;
}

bnode_t* bdom_next_node(const bnode_t* node, const bnode_t* root) {
    if (!node) return NULL;
    if (node->first_child) return node->first_child;
    while (node && node != root) {
        if (node->next) return node->next;
        node = node->parent;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* serialization                                                       */
/* ------------------------------------------------------------------ */

static const char* const g_void_tags[] = {
    "area", "base", "br", "col", "embed", "hr", "img", "input", "link",
    "meta", "param", "source", "track", "wbr", "command", "keygen", "frame",
    "basefont", "bgsound", NULL
};

static int is_void_tag(const char* tag) {
    for (int i = 0; g_void_tags[i]; ++i) {
        if (strcmp(g_void_tags[i], tag) == 0) return 1;
    }
    return 0;
}

static int tag_list_has(const char* const* list, const char* tag) {
    for (int i = 0; list[i]; ++i) {
        if (strcmp(list[i], tag) == 0) return 1;
    }
    return 0;
}

static void sb_escape_text(sbuf_t* b, const char* s) {
    for (; *s; ++s) {
        switch (*s) {
            case '&': sb_puts(b, "&amp;"); break;
            case '<': sb_puts(b, "&lt;"); break;
            case '>': sb_puts(b, "&gt;"); break;
            /* \r would be normalized away when re-parsed; keep it literal. */
            default: sb_putc(b, *s); break;
        }
    }
}

static void sb_escape_attr(sbuf_t* b, const char* s) {
    for (; *s; ++s) {
        switch (*s) {
            case '&': sb_puts(b, "&amp;"); break;
            case '"': sb_puts(b, "&quot;"); break;
            case '<': sb_puts(b, "&lt;"); break;
            default: sb_putc(b, *s); break;
        }
    }
}

static void serialize_node(sbuf_t* b, const bnode_t* node, int outer);

static void serialize_children(sbuf_t* b, const bnode_t* node) {
    for (const bnode_t* c = node->first_child; c; c = c->next) serialize_node(b, c, 1);
}

static void serialize_node(sbuf_t* b, const bnode_t* node, int outer) {
    if (!node) return;
    if (node->type == BNODE_TEXT) {
        sb_escape_text(b, node->text ? node->text : "");
        return;
    }
    if (node->type == BNODE_DOCUMENT) {
        serialize_children(b, node);
        return;
    }
    if (node->type != BNODE_ELEMENT) return;
    if (!outer) {
        serialize_children(b, node);
        return;
    }
    int raw = (strcmp(node->tag, "script") == 0 || strcmp(node->tag, "style") == 0);
    sb_putc(b, '<');
    sb_puts(b, node->tag);
    for (int i = 0; i < node->attr_count; ++i) {
        sb_putc(b, ' ');
        sb_puts(b, node->attr_names[i]);
        sb_puts(b, "=\"");
        sb_escape_attr(b, node->attr_values[i]);
        sb_putc(b, '"');
    }
    sb_putc(b, '>');
    if (raw) {
        for (const bnode_t* c = node->first_child; c; c = c->next) {
            if (c->type == BNODE_TEXT) sb_puts(b, c->text ? c->text : "");
        }
    } else {
        serialize_children(b, node);
    }
    if (!is_void_tag(node->tag)) {
        sb_puts(b, "</");
        sb_puts(b, node->tag);
        sb_putc(b, '>');
    }
}

char* bdom_outer_html(const bnode_t* node) {
    sbuf_t b = {0};
    serialize_node(&b, node, 1);
    return sb_take(&b);
}

char* bdom_inner_html(const bnode_t* node) {
    sbuf_t b = {0};
    if (!node) return sb_take(&b);
    if (node->type == BNODE_TEXT) sb_escape_text(&b, node->text ? node->text : "");
    else serialize_children(&b, node);
    return sb_take(&b);
}

static void text_content_into(sbuf_t* b, const bnode_t* node) {
    if (!node) return;
    if (node->type == BNODE_TEXT) {
        if (node->text) sb_puts(b, node->text);
        return;
    }
    for (const bnode_t* c = node->first_child; c; c = c->next) text_content_into(b, c);
}

char* bdom_text_content(const bnode_t* node) {
    sbuf_t b = {0};
    text_content_into(&b, node);
    return sb_take(&b);
}

size_t bdom_text_into(const bnode_t* node, char* buf, size_t cap) {
    if (!buf || !cap) return 0;
    buf[0] = 0;
    char* t = bdom_text_content(node);
    if (!t) return 0;
    size_t n = strlen(t);
    if (n >= cap) n = cap - 1;
    memcpy(buf, t, n);
    buf[n] = 0;
    free(t);
    return n;
}

void bdom_set_text_content(bnode_t* node, const char* text) {
    if (!node) return;
    if (node->type == BNODE_TEXT) { bdom_set_text_direct(node, text); return; }
    bdom_clear_children(node);
    if (text && text[0]) {
        bnode_t* t = bdom_create_text(node->doc, text);
        if (t) bdom_append_child(node, t);
    }
}

/* ------------------------------------------------------------------ */
/* parser                                                              */
/* ------------------------------------------------------------------ */

typedef struct hparser {
    bdoc_t* doc;
    const char* p;
    const char* end;
    bnode_t* stack[BDOM_MAX_DEPTH];
    int sp;
    int mode;             /* 0 = head, 1 = body */
    int fragment;
    bnode_t* fragment_parent;
} hparser_t;

static const char* const g_head_tags[] = {
    "base", "basefont", "bgsound", "link", "meta", "title", "style", "script",
    "noscript", "template", NULL
};

static const char* const g_p_closers[] = {
    "address", "article", "aside", "blockquote", "details", "dialog", "div",
    "dl", "fieldset", "figcaption", "figure", "footer", "form", "h1", "h2",
    "h3", "h4", "h5", "h6", "header", "hgroup", "hr", "main", "menu", "nav",
    "ol", "p", "pre", "section", "table", "ul", NULL
};

static const char* const g_p_stops[] = {"table", "td", "th", "caption", "select", "button", NULL};
static const char* const g_list_stops[] = {"ul", "ol", "menu", "table", "td", "th", "select", "button", NULL};
static const char* const g_dl_stops[] = {"dl", "table", "td", "th", "select", "button", NULL};
static const char* const g_table_cell_stops[] = {"tr", "table", "thead", "tbody", "tfoot", NULL};
static const char* const g_table_row_stops[] = {"table", "thead", "tbody", "tfoot", NULL};
static const char* const g_table_section_stops[] = {"table", NULL};
static const char* const g_heading_stops[] = {"table", "td", "th", "select", "button", "div", "section", "article", NULL};

static int hp_base(const hparser_t* ps) { return ps->fragment ? 1 : 0; }

static bnode_t* hp_current(hparser_t* ps) {
    if (ps->sp > 0) return ps->stack[ps->sp - 1];
    if (ps->fragment) return ps->fragment_parent;
    return (ps->mode == 0) ? ps->doc->head : ps->doc->body;
}

static void hp_switch_body(hparser_t* ps) {
    ps->mode = 1;
    ps->sp = 0;
}

/* Close the nearest open `tag` if it occurs before any stop tag. */
static int hp_close_open(hparser_t* ps, const char* tag, const char* const* stops) {
    for (int i = ps->sp - 1; i >= hp_base(ps); --i) {
        if (strcmp(ps->stack[i]->tag, tag) == 0) { ps->sp = i; return 1; }
        if (tag_list_has(stops, ps->stack[i]->tag)) return 0;
    }
    return 0;
}

static void hp_auto_close(hparser_t* ps, const char* tag) {
    if (tag_list_has(g_p_closers, tag)) hp_close_open(ps, "p", g_p_stops);
    if (strcmp(tag, "li") == 0) {
        hp_close_open(ps, "li", g_list_stops);
        hp_close_open(ps, "p", g_p_stops);
    } else if (strcmp(tag, "dt") == 0 || strcmp(tag, "dd") == 0) {
        hp_close_open(ps, "dt", g_dl_stops);
        hp_close_open(ps, "dd", g_dl_stops);
        hp_close_open(ps, "p", g_p_stops);
    } else if (strcmp(tag, "option") == 0) {
        if (ps->sp > hp_base(ps) && strcmp(ps->stack[ps->sp - 1]->tag, "option") == 0) --ps->sp;
    } else if (strcmp(tag, "optgroup") == 0) {
        if (ps->sp > hp_base(ps) && strcmp(ps->stack[ps->sp - 1]->tag, "option") == 0) --ps->sp;
        if (ps->sp > hp_base(ps) && strcmp(ps->stack[ps->sp - 1]->tag, "optgroup") == 0) --ps->sp;
    } else if (strcmp(tag, "td") == 0 || strcmp(tag, "th") == 0) {
        hp_close_open(ps, "td", g_table_cell_stops);
        hp_close_open(ps, "th", g_table_cell_stops);
    } else if (strcmp(tag, "tr") == 0) {
        hp_close_open(ps, "td", g_table_cell_stops);
        hp_close_open(ps, "th", g_table_cell_stops);
        hp_close_open(ps, "tr", g_table_row_stops);
    } else if (strcmp(tag, "thead") == 0 || strcmp(tag, "tbody") == 0 || strcmp(tag, "tfoot") == 0) {
        hp_close_open(ps, "td", g_table_cell_stops);
        hp_close_open(ps, "th", g_table_cell_stops);
        hp_close_open(ps, "tr", g_table_row_stops);
        hp_close_open(ps, "thead", g_table_section_stops);
        hp_close_open(ps, "tbody", g_table_section_stops);
        hp_close_open(ps, "tfoot", g_table_section_stops);
    } else if (tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6' && tag[2] == 0) {
        for (int i = ps->sp - 1; i >= hp_base(ps); --i) {
            const char* t = ps->stack[i]->tag;
            if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && t[2] == 0) { ps->sp = i; break; }
            if (tag_list_has(g_heading_stops, t)) break;
        }
    } else if (strcmp(tag, "a") == 0) {
        /* Nested anchors are not allowed: close an open <a> in the same scope. */
        for (int i = ps->sp - 1; i >= hp_base(ps); --i) {
            const char* t = ps->stack[i]->tag;
            if (strcmp(t, "a") == 0) { ps->sp = i; break; }
            if (tag_list_has(g_p_stops, t) || strcmp(t, "div") == 0 || strcmp(t, "p") == 0 ||
                strcmp(t, "li") == 0) break;
        }
    }
    if (ps->sp > BDOM_MAX_DEPTH) ps->sp = BDOM_MAX_DEPTH;
}

/* Parse attributes from p (just after tag name) into el.  Returns new p. */
static const char* hp_parse_attrs(hparser_t* ps, bnode_t* el, const char* p, int* self_closing) {
    const char* end = ps->end;
    *self_closing = 0;
    while (p < end) {
        while (p < end && bdom_ascii_space((unsigned char)*p)) ++p;
        if (p >= end) break;
        if (*p == '>') { ++p; break; }
        if (*p == '/') {
            if (p + 1 < end && p[1] == '>') { *self_closing = 1; p += 2; break; }
            ++p;
            continue;
        }
        const char* ns = p;
        while (p < end && !bdom_ascii_space((unsigned char)*p) && *p != '=' && *p != '>' && *p != '/') ++p;
        size_t nlen = (size_t)(p - ns);
        if (nlen == 0) { ++p; continue; }
        while (p < end && bdom_ascii_space((unsigned char)*p)) ++p;
        char* val = NULL;
        int have_val = 0;
        if (p < end && *p == '=') {
            ++p;
            while (p < end && bdom_ascii_space((unsigned char)*p)) ++p;
            if (p < end && (*p == '"' || *p == '\'')) {
                char q = *p++;
                const char* vs = p;
                while (p < end && *p != q) ++p;
                val = dom_decode_entities(vs, (size_t)(p - vs));
                if (p < end) ++p;
            } else {
                const char* vs = p;
                while (p < end && !bdom_ascii_space((unsigned char)*p) && *p != '>') ++p;
                val = dom_decode_entities(vs, (size_t)(p - vs));
            }
            have_val = 1;
        }
        char* name = dom_lower_copy(ns, nlen);
        if (name) {
            int idx = node_find_attr(el, name);
            if (idx < 0) {
                if (!val) val = bdom_strdup("");
                if (have_val || val) node_set_attr_owned(el, name, val);
                else free(name);
            } else {
                free(name);
                free(val);
            }
        } else {
            free(val);
        }
    }
    return p;
}

static void hp_append_text_node(hparser_t* ps, bnode_t* parent, const char* text) {
    if (!text || !text[0]) return;
    if (parent->last_child && parent->last_child->type == BNODE_TEXT) {
        size_t old = strlen(parent->last_child->text);
        size_t add = strlen(text);
        char* nt = (char*)realloc(parent->last_child->text, old + add + 1);
        if (nt) {
            memcpy(nt + old, text, add + 1);
            parent->last_child->text = nt;
        }
        return;
    }
    bnode_t* t = bdom_create_text(ps->doc, text);
    if (t) bdom_append_child(parent, t);
}

static const char* hp_find_raw_close(const char* p, const char* end, const char* tag) {
    size_t n = strlen(tag);
    while (p < end) {
        if (*p == '<' && (size_t)(end - p) >= n + 2 && p[1] == '/') {
            size_t i = 0;
            while (i < n && p[2 + i] && dom_lower((unsigned char)p[2 + i]) == tag[i]) ++i;
            if (i == n) {
                char c = (2 + n < (size_t)(end - p)) ? p[2 + n] : '>';
                if (bdom_ascii_space((unsigned char)c) || c == '>' || c == '/') return p;
            }
        }
        ++p;
    }
    return end;
}

static void hp_skip_to_gt(hparser_t* ps, const char* p) {
    while (p < ps->end && *p != '>') ++p;
    if (p < ps->end) ++p;
    ps->p = p;
}

/* Reads raw content for script/style/title/textarea/xmp/iframe/plaintext.
 * `node` is already attached; closing tag consumes. */
static void hp_raw_content(hparser_t* ps, bnode_t* node, const char* tag, int decode_entities) {
    const char* end = ps->end;
    const char* start = ps->p;
    const char* q = strcmp(tag, "plaintext") == 0 ? end : hp_find_raw_close(start, end, tag);
    if (q > start) {
        if (decode_entities) {
            char* dec = dom_decode_entities(start, (size_t)(q - start));
            if (dec) { hp_append_text_node(ps, node, dec); free(dec); }
        } else {
            char* raw = bdom_strndup(start, (size_t)(q - start));
            if (raw) { hp_append_text_node(ps, node, raw); free(raw); }
        }
    }
    if (strcmp(tag, "plaintext") == 0) { ps->p = end; return; }
    const char* after = q;
    while (after < end && *after != '>') ++after;
    if (after < end) ++after;
    ps->p = after;
}

/* Handle a start tag. p points just after the tag name. */
static const char* hp_start_tag(hparser_t* ps, const char* tag, const char* p) {
    int self_closing = 0;
    /* html/head/body merge attributes into the implicit structure. */
    if (!ps->fragment) {
        if (strcmp(tag, "html") == 0) {
            bnode_t tmp;
            memset(&tmp, 0, sizeof(tmp));
            tmp.type = BNODE_ELEMENT; tmp.doc = ps->doc;
            /* parse into a scratch node, then merge into html */
            p = hp_parse_attrs(ps, &tmp, p, &self_closing);
            for (int i = 0; i < tmp.attr_count; ++i) {
                if (!bdom_has_attr(ps->doc->html, tmp.attr_names[i]))
                    bdom_set_attr(ps->doc->html, tmp.attr_names[i], tmp.attr_values[i]);
                free(tmp.attr_names[i]); free(tmp.attr_values[i]);
            }
            free(tmp.attr_names); free(tmp.attr_values);
            return p;
        }
        if (strcmp(tag, "head") == 0) {
            bnode_t tmp;
            memset(&tmp, 0, sizeof(tmp));
            tmp.type = BNODE_ELEMENT; tmp.doc = ps->doc;
            p = hp_parse_attrs(ps, &tmp, p, &self_closing);
            for (int i = 0; i < tmp.attr_count; ++i) {
                if (!bdom_has_attr(ps->doc->head, tmp.attr_names[i]))
                    bdom_set_attr(ps->doc->head, tmp.attr_names[i], tmp.attr_values[i]);
                free(tmp.attr_names[i]); free(tmp.attr_values[i]);
            }
            free(tmp.attr_names); free(tmp.attr_values);
            ps->mode = 0;
            ps->sp = 0;
            return p;
        }
        if (strcmp(tag, "body") == 0) {
            bnode_t tmp;
            memset(&tmp, 0, sizeof(tmp));
            tmp.type = BNODE_ELEMENT; tmp.doc = ps->doc;
            p = hp_parse_attrs(ps, &tmp, p, &self_closing);
            for (int i = 0; i < tmp.attr_count; ++i) {
                if (!bdom_has_attr(ps->doc->body, tmp.attr_names[i]))
                    bdom_set_attr(ps->doc->body, tmp.attr_names[i], tmp.attr_values[i]);
                free(tmp.attr_names[i]); free(tmp.attr_values[i]);
            }
            free(tmp.attr_names); free(tmp.attr_values);
            ps->mode = 1;
            ps->sp = 0;
            return p;
        }
        if (strcmp(tag, "base") == 0 || strcmp(tag, "link") == 0 || strcmp(tag, "meta") == 0 ||
            strcmp(tag, "title") == 0 || strcmp(tag, "style") == 0 || strcmp(tag, "script") == 0 ||
            strcmp(tag, "noscript") == 0 || strcmp(tag, "template") == 0) {
            /* head content stays in head while in head mode */
        } else if (ps->mode == 0) {
            hp_switch_body(ps);
        }
    }

    bnode_t* el = bdom_create_element(ps->doc, tag);
    if (!el) {
        /* Skip the rest of the tag conservatively. */
        while (p < ps->end && *p != '>') ++p;
        if (p < ps->end) ++p;
        return p;
    }
    p = hp_parse_attrs(ps, el, p, &self_closing);

    int raw = (strcmp(tag, "script") == 0 || strcmp(tag, "style") == 0);
    int rcdata = (strcmp(tag, "title") == 0 || strcmp(tag, "textarea") == 0);
    int rawlike = raw || rcdata || strcmp(tag, "xmp") == 0 || strcmp(tag, "iframe") == 0 ||
                  strcmp(tag, "noembed") == 0 || strcmp(tag, "noframes") == 0 ||
                  strcmp(tag, "plaintext") == 0;

    if (rawlike && !self_closing) {
        bnode_t* parent = hp_current(ps);
        hp_auto_close(ps, tag);
        parent = hp_current(ps);
        bdom_append_child(parent, el);
        ps->p = p; /* raw content starts after the start tag */
        /* For title/textarea RCDATA decode entities; xmp/iframe/noembed raw. */
        hp_raw_content(ps, el, tag, rcdata);
        return ps->p;
    }

    hp_auto_close(ps, tag);
    bnode_t* parent = hp_current(ps);
    bdom_append_child(parent, el);
    if (!is_void_tag(tag) && !self_closing && ps->sp < BDOM_MAX_DEPTH) {
        ps->stack[ps->sp++] = el;
    }
    return p;
}

static void hp_end_tag(hparser_t* ps, const char* tag) {
    if (!ps->fragment) {
        if (strcmp(tag, "head") == 0) {
            if (ps->mode == 0) hp_switch_body(ps);
            return;
        }
        if (strcmp(tag, "body") == 0 || strcmp(tag, "html") == 0) {
            ps->sp = 0;
            return;
        }
    }
    if (strcmp(tag, "br") == 0) return;
    int base = hp_base(ps);
    for (int i = ps->sp - 1; i >= base; --i) {
        if (strcmp(ps->stack[i]->tag, tag) == 0) { ps->sp = i; return; }
    }
}

static void hp_handle_text(hparser_t* ps, const char* s, size_t len) {
    if (len == 0) return;
    if (!ps->fragment && ps->mode == 0) {
        int all_ws = 1;
        for (size_t i = 0; i < len; ++i) {
            if (!bdom_ascii_space((unsigned char)s[i])) { all_ws = 0; break; }
        }
        if (all_ws) return;
        hp_switch_body(ps);
    }
    char* dec = dom_decode_entities(s, len);
    if (!dec) return;
    bnode_t* parent = hp_current(ps);
    if (parent) hp_append_text_node(ps, parent, dec);
    free(dec);
}

static void hp_run(hparser_t* ps) {
    const char* end = ps->end;
    while (ps->p < end) {
        const char* p = ps->p;
        if (*p != '<') {
            const char* q = p;
            while (q < end && *q != '<') ++q;
            hp_handle_text(ps, p, (size_t)(q - p));
            ps->p = q;
            continue;
        }
        /* p[0] == '<' */
        if ((size_t)(end - p) >= 2 && p[1] == '!') {
            if ((size_t)(end - p) >= 4 && p[2] == '-' && p[3] == '-') {
                const char* q = p + 4;
                if (q + 1 < end && q[0] == '>') { ps->p = q + 1; continue; }
                if (q + 1 < end && q[0] == '-' && q[1] == '>') { ps->p = q + 2; continue; }
                while (q + 2 < end) {
                    if (q[0] == '-' && q[1] == '-' && q[2] == '>') { q += 3; break; }
                    if (q[0] == '-' && q[1] == '-' && q + 3 < end && q[2] == '!' && q[3] == '>') { q += 4; break; }
                    ++q;
                }
                if (q + 2 >= end) q = end;
                ps->p = q;
                continue;
            }
            if ((size_t)(end - p) >= 9 && bdom_strncasecmp(p, "<![CDATA[", 9) == 0) {
                const char* q = p + 9;
                while (q + 2 < end && !(q[0] == ']' && q[1] == ']' && q[2] == '>')) ++q;
                char* txt = bdom_strndup(p + 9, (size_t)(q - (p + 9)));
                if (txt) {
                    bnode_t* parent = hp_current(ps);
                    if (!ps->fragment && ps->mode == 0 && ps->sp == 0) hp_switch_body(ps), parent = hp_current(ps);
                    if (parent) hp_append_text_node(ps, parent, txt);
                    free(txt);
                }
                ps->p = (q + 2 < end) ? q + 3 : end;
                continue;
            }
            /* doctype or other declaration: skip to '>' */
            const char* q = p + 2;
            while (q < end && *q != '>') ++q;
            ps->p = (q < end) ? q + 1 : end;
            continue;
        }
        if ((size_t)(end - p) >= 2 && p[1] == '?') {
            const char* q = p + 2;
            while (q < end && *q != '>') ++q;
            ps->p = (q < end) ? q + 1 : end;
            continue;
        }
        if ((size_t)(end - p) >= 2 && p[1] == '/') {
            const char* q = p + 2;
            const char* ts = q;
            while (q < end && (dom_alnum((unsigned char)*q) || *q == '-' || *q == ':')) ++q;
            if (q == ts) { ps->p = p + 1; continue; }
            char* tag = dom_lower_copy(ts, (size_t)(q - ts));
            if (tag) {
                hp_end_tag(ps, tag);
                free(tag);
            }
            while (q < end && *q != '>') ++q;
            ps->p = (q < end) ? q + 1 : end;
            continue;
        }
        if (!dom_alpha((unsigned char)p[1])) {
            /* literal '<' */
            bnode_t* parent = hp_current(ps);
            if (!ps->fragment && ps->mode == 0) { hp_switch_body(ps); parent = hp_current(ps); }
            if (parent) hp_append_text_node(ps, parent, "<");
            ps->p = p + 1;
            continue;
        }
        /* start tag */
        const char* q = p + 1;
        while (q < end && (dom_alnum((unsigned char)*q) || *q == '-' || *q == ':' || *q == '_')) ++q;
        char* tag = dom_lower_copy(p + 1, (size_t)(q - (p + 1)));
        if (!tag) { ps->p = p + 1; continue; }
        ps->p = hp_start_tag(ps, tag, q);
        free(tag);
        if (ps->p <= p) ps->p = p + 1;
    }
}

static const char g_empty_doc[] = "<!DOCTYPE html><html><head></head><body></body></html>";

bdoc_t* bdom_doc_new(const char* base_url) {
    (void)g_empty_doc;
    bdoc_t* doc = (bdoc_t*)calloc(1, sizeof(bdoc_t));
    if (!doc) return NULL;
    if (base_url) {
        strncpy(doc->base_url, base_url, sizeof(doc->base_url) - 1);
        doc->base_url[sizeof(doc->base_url) - 1] = 0;
    }
    doc->title = bdom_strdup("");
    bnode_t* root = node_alloc(doc, BNODE_DOCUMENT);
    bnode_t* html = bdom_create_element(doc, "html");
    bnode_t* head = bdom_create_element(doc, "head");
    bnode_t* body = bdom_create_element(doc, "body");
    if (!root || !html || !head || !body) {
        bdom_node_free(root); bdom_node_free(html); bdom_node_free(head); bdom_node_free(body);
        free(doc->title);
        free(doc);
        return NULL;
    }
    doc->root = root;
    doc->html = html;
    doc->head = head;
    doc->body = body;
    bdom_append_child(root, html);
    bdom_append_child(html, head);
    bdom_append_child(html, body);
    return doc;
}

int bdom_parse_html(bdoc_t* doc, const char* html, size_t len) {
    if (!doc || (!html && len)) return -1;
    bdom_clear_children(doc->body);
    bdom_clear_children(doc->head);
    /* Remove any stray elements under html other than head/body. */
    if (doc->html) {
        bnode_t* c = doc->html->first_child;
        while (c) {
            bnode_t* n = c->next;
            if (c != doc->head && c != doc->body) {
                bdom_remove_child(doc->html, c);
                bdom_node_free(c);
            }
            c = n;
        }
    }
    if (len >= 3 && (unsigned char)html[0] == 0xEF && (unsigned char)html[1] == 0xBB &&
        (unsigned char)html[2] == 0xBF) {
        html += 3; len -= 3;
    }
    hparser_t ps;
    memset(&ps, 0, sizeof(ps));
    ps.doc = doc;
    ps.p = html;
    ps.end = html + len;
    ps.mode = 0;
    ps.sp = 0;
    hp_run(&ps);
    bdom_refresh_title(doc);
    doc->layout_valid = 0;
    return 0;
}

int bdom_parse_fragment(bnode_t* parent, const char* html, size_t len) {
    if (!parent || parent->type != BNODE_ELEMENT || !parent->doc) return -1;
    if (!html) len = 0;
    if (len >= 3 && (unsigned char)html[0] == 0xEF && (unsigned char)html[1] == 0xBB &&
        (unsigned char)html[2] == 0xBF) {
        html += 3; len -= 3;
    }
    hparser_t ps;
    memset(&ps, 0, sizeof(ps));
    ps.doc = parent->doc;
    ps.p = html;
    ps.end = html + len;
    ps.mode = 1;
    ps.fragment = 1;
    ps.fragment_parent = parent;
    ps.stack[0] = parent;
    ps.sp = 1;
    hp_run(&ps);
    return 0;
}

void bdom_set_inner_html(bnode_t* node, const char* html) {
    if (!node || node->type != BNODE_ELEMENT) return;
    bdom_clear_children(node);
    if (html && html[0]) bdom_parse_fragment(node, html, strlen(html));
}

void bdom_doc_free(bdoc_t* doc) {
    if (!doc) return;
    if (doc->root) bdom_node_free(doc->root);
    free(doc->title);
    free(doc);
}
