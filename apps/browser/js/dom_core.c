/* ==========================================================================
 * Neko Browse v3 - DOM support layer: Lexbor helpers, selectors, fragment
 * parsing, serialization, CSSStyleDeclaration/DOMTokenList/NamedNodeMap,
 * live NodeList/HTMLCollection, dataset proxy, attribute reflection and
 * layout metric helpers shared by the DOM/HTML/Document binding groups.
 * ==========================================================================
 */
#include "neko_js_internal.h"

/* ------------------------------------------------------------------------- */
/* small buffer                                                              */
/* ------------------------------------------------------------------------- */
typedef struct {
    char *data;
    size_t len, cap;
} neko_dbuf_t;

static int neko_dbuf_add(neko_dbuf_t *b, const void *p, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 128;
        char *q;
        while (cap < b->len + n + 1)
            cap *= 2;
        q = (char *)realloc(b->data, cap);
        if (!q)
            return -1;
        b->data = q;
        b->cap = cap;
    }
    if (n)
        memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
    return 0;
}

static char *neko_dbuf_take(neko_dbuf_t *b, size_t *len)
{
    if (!b->data) {
        if (len)
            *len = 0;
        return neko_strdup("");
    }
    if (len)
        *len = b->len;
    {
        char *r = b->data;
        b->data = NULL;
        b->len = b->cap = 0;
        return r;
    }
}

static lxb_status_t neko_dom_ser_cb(const lxb_char_t *data, size_t len, void *ctx)
{
    return neko_dbuf_add((neko_dbuf_t *)ctx, data, len) == 0 ? LXB_STATUS_OK
                                                             : LXB_STATUS_ERROR_MEMORY_ALLOCATION;
}

/* ------------------------------------------------------------------------- */
/* document / node helpers                                                   */
/* ------------------------------------------------------------------------- */

lxb_dom_document_t *neko_js_doc_dom(neko_js_t *js)
{
    return (js && js->doc) ? &js->doc->dom_document : NULL;
}

int neko_is_element(lxb_dom_node_t *node)
{
    return node && node->type == LXB_DOM_NODE_TYPE_ELEMENT;
}

int neko_tag_is(lxb_dom_node_t *node, const char *local)
{
    size_t len = 0;
    const lxb_char_t *name;
    if (!neko_is_element(node))
        return 0;
    name = lxb_dom_element_local_name(lxb_dom_interface_element(node), &len);
    return name && strlen(local) == len && memcmp(name, local, len) == 0;
}

const char *neko_dom_local_name(lxb_dom_node_t *node, size_t *len)
{
    const lxb_char_t *name = NULL;
    size_t l = 0;
    if (!node) {
        if (len) *len = 0;
        return "";
    }
    if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
        name = lxb_dom_element_local_name(lxb_dom_interface_element(node), &l);
    } else if (node->type == LXB_DOM_NODE_TYPE_ATTRIBUTE) {
        name = lxb_dom_attr_local_name(lxb_dom_interface_attr(node), &l);
    } else {
        name = lxb_dom_node_name(node, &l);
    }
    if (len)
        *len = l;
    return name ? (const char *)name : "";
}

char *neko_dom_attr(lxb_dom_node_t *node, const char *name, size_t *len)
{
    if (len)
        *len = 0;
    if (!node)
        return NULL;
    if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
        const lxb_char_t *v = lxb_dom_element_get_attribute(
            lxb_dom_interface_element(node), (const lxb_char_t *)name, strlen(name), len);
        return (char *)v;
    }
    if (node->type == LXB_DOM_NODE_TYPE_ATTRIBUTE) {
        size_t nl = 0;
        const lxb_char_t *an = lxb_dom_attr_local_name(lxb_dom_interface_attr(node), &nl);
        if (an && strlen(name) == nl && memcmp(an, name, nl) == 0) {
            const lxb_char_t *v = lxb_dom_attr_value(lxb_dom_interface_attr(node), len);
            return (char *)v;
        }
    }
    return NULL;
}

void neko_notify_renderer(neko_js_t *js, lxb_dom_node_t *target, int kind)
{
    if (js && js->host.dom_mutated && target)
        js->host.dom_mutated(js->host.user, target, kind);
}

void neko_mutation_notify(neko_js_t *js, lxb_dom_node_t *target, int type,
                          const char *attr_name, const char *old_value)
{
    if (!js || !target)
        return;
    neko_observers_mutation(js, target, type, attr_name, old_value);
    neko_notify_renderer(js, target, type == 0 ? NEKO_JS_MUT_CHILD_LIST :
                                   (type == 1 ? NEKO_JS_MUT_ATTRIBUTES : NEKO_JS_MUT_CHARACTER_DATA));
}

int neko_dom_set_attr(neko_js_t *js, lxb_dom_node_t *node, const char *name,
                      const char *value, size_t len)
{
    lxb_dom_element_t *el;
    size_t old_len = 0;
    char *old;
    const lxb_char_t *cur;
    const char *val = value ? value : "";
    if (!neko_is_element(node))
        return -1;
    el = lxb_dom_interface_element(node);
    cur = lxb_dom_element_get_attribute(el, (const lxb_char_t *)name, strlen(name), &old_len);
    old = cur ? neko_strndup((const char *)cur, old_len) : NULL;
    if (lxb_dom_element_set_attribute(el, (const lxb_char_t *)name, strlen(name),
                                      (const lxb_char_t *)val, len) == NULL) {
        free(old);
        return -1;
    }
    neko_mutation_notify(js, node, 1, name, old);
    free(old);
    return 0;
}

char *neko_serialize_node(neko_js_t *js, lxb_dom_node_t *node, size_t *out_len)
{
    neko_dbuf_t b;
    memset(&b, 0, sizeof(b));
    if (!node)
        return neko_strdup("");
    lxb_html_serialize_cb(node, neko_dom_ser_cb, &b);
    return neko_dbuf_take(&b, out_len);
}

char *neko_node_inner_html(neko_js_t *js, lxb_dom_node_t *node)
{
    neko_dbuf_t b;
    memset(&b, 0, sizeof(b));
    if (!node)
        return neko_strdup("");
    lxb_html_serialize_deep_cb(node, neko_dom_ser_cb, &b);
    return neko_dbuf_take(&b, NULL);
}

void neko_clear_children_wrappers(neko_js_t *js, lxb_dom_node_t *parent)
{
    lxb_dom_node_t *child;
    if (!js || !parent)
        return;
    for (child = parent->first_child; child; child = child->next)
        neko_invalidate_subtree(js, child);
}

/* parse an HTML fragment using context element (or body context) */
lxb_dom_node_t *neko_parse_fragment(neko_js_t *js, lxb_dom_node_t *context,
                                    const char *html, size_t len)
{
    lxb_html_parser_t *parser;
    lxb_tag_id_t tag_id = LXB_TAG_BODY;
    lxb_ns_id_t ns = LXB_NS_HTML;
    if (!js || !js->doc)
        return NULL;
    if (!js->fragment_parser) {
        js->fragment_parser = lxb_html_parser_create();
        if (!js->fragment_parser || lxb_html_parser_init(js->fragment_parser) != LXB_STATUS_OK)
            return NULL;
    }
    parser = js->fragment_parser;
    if (context && context->type == LXB_DOM_NODE_TYPE_ELEMENT) {
        tag_id = lxb_html_element_tag_id(lxb_html_interface_element(context));
        ns = lxb_html_element_ns_id(lxb_html_interface_element(context));
    } else if (context && context->type == LXB_DOM_NODE_TYPE_DOCUMENT) {
        tag_id = LXB_TAG_HTML;
    }
    return lxb_html_parse_fragment_by_tag_id(parser, js->doc, tag_id, ns,
                                             (const lxb_char_t *)(html ? html : ""), len);
}

int neko_layout_metrics(neko_js_t *js, lxb_dom_node_t *node, neko_js_layout_metrics_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!js || !node)
        return 0;
    if (js->host.layout_metrics)
        return js->host.layout_metrics(js->host.user, node, out) ? 1 : 0;
    return 0;
}

void neko_viewport_metrics(neko_js_t *js, int *w, int *h, double *dpr)
{
    int vw = js->viewport_w, vh = js->viewport_h;
    double d = js->dpr;
    if (!js->viewport_explicit && js->host.viewport) {
        int hw = 0, hh = 0;
        double hd = 1.0;
        if (js->host.viewport(js->host.user, &hw, &hh, &hd) && hw > 0 && hh > 0) {
            vw = hw;
            vh = hh;
            d = hd > 0 ? hd : 1.0;
        }
    }
    if (w) *w = vw;
    if (h) *h = vh;
    if (dpr) *dpr = d;
}

/* ------------------------------------------------------------------------- */
/* selectors                                                                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    lxb_dom_node_t **nodes;
    size_t count, cap;
    int failure;
} neko_nodevec_t;

static int neko_vec_push(neko_nodevec_t *v, lxb_dom_node_t *node)
{
    size_t i;
    for (i = 0; i < v->count; i++)
        if (v->nodes[i] == node)
            return 0;
    if (v->count >= v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 16;
        lxb_dom_node_t **p = (lxb_dom_node_t **)realloc(v->nodes, cap * sizeof(*p));
        if (!p) {
            v->failure = 1;
            return -1;
        }
        v->nodes = p;
        v->cap = cap;
    }
    v->nodes[v->count++] = node;
    return 0;
}

static lxb_status_t neko_select_cb(lxb_dom_node_t *node,
                                   lxb_css_selector_specificity_t spec, void *ctx)
{
    neko_nodevec_t *v = (neko_nodevec_t *)ctx;
    (void)spec;
    neko_vec_push(v, node);
    return LXB_STATUS_OK;
}

struct neko_parse_sel {
    lxb_css_parser_t *parser;
    lxb_css_selector_list_t *list;
};

static int neko_selector_begin(struct neko_parse_sel *ps, const char *selector)
{
    memset(ps, 0, sizeof(*ps));
    ps->parser = lxb_css_parser_create();
    if (!ps->parser)
        return -1;
    if (lxb_css_parser_init(ps->parser, NULL) != LXB_STATUS_OK) {
        lxb_css_parser_destroy(ps->parser, true);
        ps->parser = NULL;
        return -1;
    }
    ps->list = lxb_css_selectors_parse(ps->parser, (const lxb_char_t *)selector, strlen(selector));
    if (!ps->list) {
        lxb_css_parser_destroy(ps->parser, true);
        ps->parser = NULL;
        return -1;
    }
    return 0;
}

static void neko_selector_end(struct neko_parse_sel *ps)
{
    if (ps->list)
        lxb_css_selector_list_destroy_memory(ps->list);
    if (ps->parser)
        lxb_css_parser_destroy(ps->parser, true);
    ps->list = NULL;
    ps->parser = NULL;
}

int neko_select_nodes(lxb_dom_node_t *root, const char *selector,
                      lxb_dom_node_t ***out_nodes, size_t *out_count)
{
    struct neko_parse_sel ps;
    lxb_selectors_t *selectors;
    neko_nodevec_t vec;
    lxb_status_t st;
    *out_nodes = NULL;
    *out_count = 0;
    if (!root || !selector)
        return -1;
    if (neko_selector_begin(&ps, selector) < 0)
        return -1;
    selectors = lxb_selectors_create();
    if (!selectors) {
        neko_selector_end(&ps);
        return -1;
    }
    lxb_selectors_init(selectors);
    memset(&vec, 0, sizeof(vec));
    st = lxb_selectors_find(selectors, root, ps.list, neko_select_cb, &vec);
    lxb_selectors_destroy(selectors, true);
    neko_selector_end(&ps);
    if (st != LXB_STATUS_OK || vec.failure) {
        free(vec.nodes);
        return -1;
    }
    *out_nodes = vec.nodes;
    *out_count = vec.count;
    return 0;
}

int neko_selector_match(lxb_dom_node_t *node, const char *selector, int *out)
{
    struct neko_parse_sel ps;
    lxb_selectors_t *selectors;
    neko_nodevec_t vec;
    lxb_status_t st;
    *out = 0;
    if (!node || !selector || node->type != LXB_DOM_NODE_TYPE_ELEMENT)
        return -1;
    if (neko_selector_begin(&ps, selector) < 0)
        return -1;
    selectors = lxb_selectors_create();
    if (!selectors) {
        neko_selector_end(&ps);
        return -1;
    }
    lxb_selectors_init(selectors);
    memset(&vec, 0, sizeof(vec));
    st = lxb_selectors_match_node(selectors, node, ps.list, neko_select_cb, &vec);
    lxb_selectors_destroy(selectors, true);
    neko_selector_end(&ps);
    if (st != LXB_STATUS_OK) {
        free(vec.nodes);
        return -1;
    }
    *out = vec.count > 0;
    free(vec.nodes);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* CSS property name conversion                                               */
/* ------------------------------------------------------------------------- */

char *neko_css_prop_from_js(const char *name)
{
    neko_dbuf_t b;
    size_t i, n;
    int need_dash = 0;
    if (!name)
        return neko_strdup("");
    if (strcmp(name, "cssFloat") == 0)
        return neko_strdup("float");
    if (name[0] == '-')
        return neko_strdup(name);
    memset(&b, 0, sizeof(b));
    n = strlen(name);
    if (strncmp(name, "webkit", 6) == 0 || strncmp(name, "Webkit", 6) == 0) {
        neko_dbuf_add(&b, "-webkit", 7);
        i = 6;
        need_dash = 0;
    } else if (strncmp(name, "moz", 3) == 0 || strncmp(name, "Moz", 3) == 0) {
        neko_dbuf_add(&b, "-moz", 4);
        i = 3;
        need_dash = 0;
    } else if (strncmp(name, "ms", 2) == 0 && n > 2 && name[2] >= 'A' && name[2] <= 'Z') {
        neko_dbuf_add(&b, "-ms", 3);
        i = 2;
        need_dash = 0;
    } else {
        i = 0;
        need_dash = 0;
    }
    for (; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c >= 'A' && c <= 'Z') {
            if (need_dash || b.len > 0)
                neko_dbuf_add(&b, "-", 1);
            c = (unsigned char)(c - 'A' + 'a');
            need_dash = 0;
        }
        neko_dbuf_add(&b, &c, 1);
    }
    return neko_dbuf_take(&b, NULL);
}

char *neko_css_prop_to_js(const char *prop)
{
    neko_dbuf_t b;
    size_t i, n;
    int upper_next = 0;
    if (!prop)
        return neko_strdup("");
    if (strcmp(prop, "float") == 0)
        return neko_strdup("cssFloat");
    memset(&b, 0, sizeof(b));
    n = strlen(prop);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)prop[i];
        if (c == '-') {
            upper_next = 1;
            continue;
        }
        if (upper_next) {
            if (c >= 'a' && c <= 'z')
                c = (unsigned char)(c - 'a' + 'A');
            upper_next = 0;
        }
        neko_dbuf_add(&b, &c, 1);
    }
    return neko_dbuf_take(&b, NULL);
}

/* ------------------------------------------------------------------------- */
/* inline style parsing                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    char **names;
    char **values;
    int *important;
    size_t count, cap;
} neko_decls_t;

static void neko_decls_clear(neko_decls_t *d)
{
    size_t i;
    for (i = 0; i < d->count; i++) {
        free(d->names[i]);
        free(d->values[i]);
    }
    free(d->names);
    free(d->values);
    free(d->important);
    memset(d, 0, sizeof(*d));
}

static int neko_decls_push(neko_decls_t *d, const char *name, size_t nlen,
                           const char *value, size_t vlen, int important)
{
    if (d->count >= d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 8;
        char **nn = (char **)realloc(d->names, cap * sizeof(*nn));
        char **nv = (char **)realloc(d->values, cap * sizeof(*nv));
        int *ni = (int *)realloc(d->important, cap * sizeof(*ni));
        if (!nn || !nv || !ni) {
            free(nn); free(nv); free(ni);
            return -1;
        }
        d->names = nn;
        d->values = nv;
        d->important = ni;
        d->cap = cap;
    }
    d->names[d->count] = neko_strndup(name, nlen);
    d->values[d->count] = neko_strndup(value, vlen);
    d->important[d->count] = important;
    if (!d->names[d->count] || !d->values[d->count]) {
        free(d->names[d->count]);
        free(d->values[d->count]);
        return -1;
    }
    d->count++;
    return 0;
}

static size_t neko_trim_span(const char *s, size_t start, size_t end)
{
    while (start < end && (s[start] == ' ' || s[start] == '\t' || s[start] == '\n' || s[start] == '\r'))
        start++;
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\n' || s[end - 1] == '\r'))
        end--;
    return start; /* caller re-derives length */
}

static void neko_style_parse(const char *css, size_t len, neko_decls_t *out)
{
    size_t i = 0, start = 0;
    int depth = 0;
    char quote = 0;
    memset(out, 0, sizeof(*out));
    if (!css)
        return;
    while (i <= len) {
        char c = i < len ? css[i] : ';';
        if (quote) {
            if (c == quote && (i == 0 || css[i - 1] != '\\'))
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(') {
            depth++;
        } else if (c == ')') {
            if (depth > 0) depth--;
        } else if (c == ';' && depth == 0) {
            size_t a = start, b = i;
            size_t colon = (size_t)-1, j;
            for (j = a; j < b; j++) {
                if (css[j] == ':') { colon = j; break; }
            }
            if (colon != (size_t)-1) {
                size_t ns, ne, vs, ve;
                int important = 0;
                ns = a;
                while (ns < colon && (css[ns] == ' ' || css[ns] == '\t' || css[ns] == '\n' || css[ns] == '\r'))
                    ns++;
                ne = colon;
                while (ne > ns && (css[ne - 1] == ' ' || css[ne - 1] == '\t' || css[ne - 1] == '\n' || css[ne - 1] == '\r'))
                    ne--;
                vs = colon + 1;
                while (vs < b && (css[vs] == ' ' || css[vs] == '\t' || css[vs] == '\n' || css[vs] == '\r'))
                    vs++;
                ve = b;
                while (ve > vs && (css[ve - 1] == ' ' || css[ve - 1] == '\t' || css[ve - 1] == '\n' || css[ve - 1] == '\r'))
                    ve--;
                if (ve - vs >= 10) {
                    const char *tail = css + ve - 10;
                    if (neko_strncasecmp(tail, "!important", 10) == 0) {
                        important = 1;
                        ve -= 10;
                        while (ve > vs && (css[ve - 1] == ' ' || css[ve - 1] == '\t' || css[ve - 1] == '\n' || css[ve - 1] == '\r'))
                            ve--;
                    }
                }
                if (ne > ns && ve > vs)
                    neko_decls_push(out, css + ns, ne - ns, css + vs, ve - vs, important);
            }
            start = i + 1;
        }
        i++;
    }
}

static char *neko_decls_serialize(neko_decls_t *d)
{
    neko_dbuf_t b;
    size_t i;
    memset(&b, 0, sizeof(b));
    for (i = 0; i < d->count; i++) {
        if (i > 0)
            neko_dbuf_add(&b, "; ", 2);
        neko_dbuf_add(&b, d->names[i], strlen(d->names[i]));
        neko_dbuf_add(&b, ": ", 2);
        neko_dbuf_add(&b, d->values[i], strlen(d->values[i]));
        if (d->important[i])
            neko_dbuf_add(&b, " !important", 11);
    }
    if (d->count > 0)
        neko_dbuf_add(&b, ";", 1);
    return neko_dbuf_take(&b, NULL);
}

static char *neko_style_attr_get(neko_js_t *js, lxb_dom_node_t *node, size_t *len)
{
    size_t l = 0;
    const lxb_char_t *v;
    if (!neko_is_element(node)) {
        if (len) *len = 0;
        return NULL;
    }
    v = lxb_dom_element_get_attribute(lxb_dom_interface_element(node),
                                      (const lxb_char_t *)"style", 5, &l);
    if (len)
        *len = l;
    return v ? neko_strndup((const char *)v, l) : NULL;
}

static void neko_style_attr_set(neko_js_t *js, lxb_dom_node_t *node, const char *css, size_t len)
{
    if (!js || !neko_is_element(node))
        return;
    if (!css || len == 0) {
        if (lxb_dom_element_has_attribute(lxb_dom_interface_element(node),
                                          (const lxb_char_t *)"style", 5))
            neko_dom_set_attr(js, node, "style", NULL, 0);
        /* keep an empty style attribute only if it existed; removal matches browsers
         * when the declaration list is emptied via removeProperty */
        return;
    }
    neko_dom_set_attr(js, node, "style", css, len);
}

char *neko_get_style_css_text(neko_js_t *js, lxb_dom_node_t *node, int computed)
{
    size_t len = 0;
    char *s;
    (void)computed;
    s = neko_style_attr_get(js, node, &len);
    return s ? s : neko_strdup("");
}

char *neko_get_style_property(neko_js_t *js, lxb_dom_node_t *node, int computed,
                              const char *prop, size_t *out_len)
{
    size_t len = 0;
    char *css;
    neko_decls_t decls;
    size_t i;
    char *result = NULL;
    if (out_len)
        *out_len = 0;
    if (!prop)
        return NULL;
    if (computed && js->host.computed_style) {
        char buf[256];
        int n = js->host.computed_style(js->host.user, node, prop, buf, sizeof(buf));
        if (n >= 0) {
            if (n >= (int)sizeof(buf))
                n = (int)sizeof(buf) - 1;
            buf[n] = 0;
            if (out_len)
                *out_len = (size_t)n;
            return neko_strndup(buf, (size_t)n);
        }
    }
    css = neko_style_attr_get(js, node, &len);
    if (!css) {
        if (!computed && strcmp(prop, "display") == 0) {
            /* no inline style: empty string for inline, simple block default for computed */
        }
        return neko_strdup("");
    }
    neko_style_parse(css, len, &decls);
    free(css);
    for (i = 0; i < decls.count; i++) {
        if (neko_strcasecmp(decls.names[i], prop) == 0) {
            result = neko_strdup(decls.values[i]);
            if (out_len)
                *out_len = strlen(result);
            break;
        }
    }
    neko_decls_clear(&decls);
    if (!result) {
        if (computed) {
            static const struct { const char *prop; const char *val; } defaults[] = {
                { "display", "block" }, { "visibility", "visible" }, { "opacity", "1" },
                { "position", "static" }, { "color", "rgb(0, 0, 0)" },
                { "background-color", "rgba(0, 0, 0, 0)" }, { "font-size", "16px" },
            };
            for (i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++) {
                if (strcmp(prop, defaults[i].prop) == 0) {
                    result = neko_strdup(defaults[i].val);
                    if (out_len)
                        *out_len = strlen(result);
                    return result;
                }
            }
        }
        return neko_strdup("");
    }
    return result;
}

int neko_set_style_property(neko_js_t *js, lxb_dom_node_t *node, const char *prop,
                            const char *value)
{
    size_t len = 0;
    char *css, *serialized;
    neko_decls_t decls;
    size_t i;
    int found = 0;
    if (!js || !neko_is_element(node) || !prop)
        return -1;
    css = neko_style_attr_get(js, node, &len);
    neko_style_parse(css, len, &decls);
    free(css);
    for (i = 0; i < decls.count; i++) {
        if (neko_strcasecmp(decls.names[i], prop) == 0) {
            found = 1;
            if (!value || !*value) {
                free(decls.names[i]);
                free(decls.values[i]);
                memmove(&decls.names[i], &decls.names[i + 1], (decls.count - i - 1) * sizeof(char *));
                memmove(&decls.values[i], &decls.values[i + 1], (decls.count - i - 1) * sizeof(char *));
                memmove(&decls.important[i], &decls.important[i + 1], (decls.count - i - 1) * sizeof(int));
                decls.count--;
            } else {
                free(decls.values[i]);
                decls.values[i] = neko_strdup(value);
            }
            break;
        }
    }
    if (!found && value && *value)
        neko_decls_push(&decls, prop, strlen(prop), value, strlen(value), 0);
    serialized = neko_decls_serialize(&decls);
    neko_decls_clear(&decls);
    if (serialized) {
        if (*serialized)
            neko_dom_set_attr(js, node, "style", serialized, strlen(serialized));
        else if (lxb_dom_element_has_attribute(lxb_dom_interface_element(node),
                                               (const lxb_char_t *)"style", 5))
            neko_dom_set_attr(js, node, "style", "", 0);
        free(serialized);
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* element attribute reflection helpers (used by HTML bindings)              */
/* ------------------------------------------------------------------------- */

JSValue neko_reflect_get_str(JSContext *ctx, JSValueConst this_val, const char *attr, const char *what)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    size_t len = 0;
    const char *v;
    if (!node)
        return JS_EXCEPTION;
    if (!neko_is_element(node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Element", what);
    v = neko_dom_attr(node, attr, &len);
    return JS_NewStringLen(ctx, v ? v : "", v ? len : 0);
}

int neko_elem_set_attr_str(JSContext *ctx, JSValueConst this_val, const char *attr,
                           const char *val, size_t len, const char *what)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    if (!node)
        return -1;
    if (!neko_is_element(node)) {
        JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Element", what);
        return -1;
    }
    return neko_dom_set_attr(js, node, attr, val, len);
}

JSValue neko_reflect_set_str(JSContext *ctx, JSValueConst this_val, const char *attr,
                             JSValueConst val, const char *what)
{
    const char *s;
    size_t len = 0;
    int r;
    if (neko_arg_string(ctx, val, &s, &len) < 0)
        return JS_EXCEPTION;
    r = neko_elem_set_attr_str(ctx, this_val, attr, s, len, what);
    JS_FreeCString(ctx, s);
    return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

JSValue neko_reflect_get_bool(JSContext *ctx, JSValueConst this_val, const char *attr, const char *what)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    if (!node)
        return JS_EXCEPTION;
    if (!neko_is_element(node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Element", what);
    return JS_NewBool(ctx, lxb_dom_element_has_attribute(lxb_dom_interface_element(node),
                                                         (const lxb_char_t *)attr, strlen(attr)) != 0);
}

JSValue neko_reflect_set_bool(JSContext *ctx, JSValueConst this_val, const char *attr,
                              JSValueConst val, const char *what)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    int b;
    if (!node)
        return JS_EXCEPTION;
    if (!neko_is_element(node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Element", what);
    if (neko_arg_bool(ctx, val, &b) < 0)
        return JS_EXCEPTION;
    if (b)
        neko_dom_set_attr(js, node, attr, "", 0);
    else if (lxb_dom_element_has_attribute(lxb_dom_interface_element(node),
                                           (const lxb_char_t *)attr, strlen(attr)))
        lxb_dom_element_remove_attribute(lxb_dom_interface_element(node),
                                         (const lxb_char_t *)attr, strlen(attr)),
        neko_mutation_notify(js, node, 1, attr, NULL);
    return JS_UNDEFINED;
}

JSValue neko_reflect_get_long(JSContext *ctx, JSValueConst this_val, const char *attr,
                              long def, const char *what)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    size_t len = 0;
    const char *v;
    long n = def;
    if (!node)
        return JS_EXCEPTION;
    if (!neko_is_element(node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Element", what);
    v = neko_dom_attr(node, attr, &len);
    if (v && len) {
        char tmp[64];
        if (len >= sizeof(tmp))
            len = sizeof(tmp) - 1;
        memcpy(tmp, v, len);
        tmp[len] = 0;
        n = strtol(tmp, NULL, 10);
    }
    return JS_NewInt32(ctx, (int32_t)n);
}

JSValue neko_reflect_set_long(JSContext *ctx, JSValueConst this_val, const char *attr,
                              JSValueConst val, const char *what)
{
    char tmp[32];
    int32_t n = 0;
    if (neko_arg_i32(ctx, val, &n) < 0)
        return JS_EXCEPTION;
    snprintf(tmp, sizeof(tmp), "%d", n);
    if (neko_elem_set_attr_str(ctx, this_val, attr, tmp, strlen(tmp), what) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

JSValue neko_reflect_get_uint(JSContext *ctx, JSValueConst this_val, const char *attr,
                              unsigned long def, const char *what)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    size_t len = 0;
    const char *v;
    unsigned long n = def;
    if (!node)
        return JS_EXCEPTION;
    if (!neko_is_element(node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Element", what);
    v = neko_dom_attr(node, attr, &len);
    if (v && len) {
        char tmp[64];
        if (len >= sizeof(tmp))
            len = sizeof(tmp) - 1;
        memcpy(tmp, v, len);
        tmp[len] = 0;
        n = strtoul(tmp, NULL, 10);
    }
    return JS_NewUint32(ctx, (uint32_t)n);
}

JSValue neko_reflect_set_uint(JSContext *ctx, JSValueConst this_val, const char *attr,
                              JSValueConst val, const char *what)
{
    char tmp[32];
    uint32_t n = 0;
    if (neko_arg_u32(ctx, val, &n) < 0)
        return JS_EXCEPTION;
    snprintf(tmp, sizeof(tmp), "%u", n);
    if (neko_elem_set_attr_str(ctx, this_val, attr, tmp, strlen(tmp), what) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

JSValue neko_reflect_get_double(JSContext *ctx, JSValueConst this_val, const char *attr,
                                double def, const char *what)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    size_t len = 0;
    const char *v;
    double n = def;
    if (!node)
        return JS_EXCEPTION;
    if (!neko_is_element(node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Element", what);
    v = neko_dom_attr(node, attr, &len);
    if (v && len) {
        char tmp[64];
        if (len >= sizeof(tmp))
            len = sizeof(tmp) - 1;
        memcpy(tmp, v, len);
        tmp[len] = 0;
        n = strtod(tmp, NULL);
    }
    return JS_NewFloat64(ctx, n);
}

JSValue neko_reflect_set_double(JSContext *ctx, JSValueConst this_val, const char *attr,
                                JSValueConst val, const char *what)
{
    char tmp[64];
    double n = 0;
    if (neko_arg_double(ctx, val, &n) < 0)
        return JS_EXCEPTION;
    snprintf(tmp, sizeof(tmp), "%g", n);
    if (neko_elem_set_attr_str(ctx, this_val, attr, tmp, strlen(tmp), what) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------------- */
/* CSSStyleDeclaration                                                       */
/* ------------------------------------------------------------------------- */

static JSValue neko_style_get_value(neko_js_t *js, neko_style_t *st, const char *prop)
{
    char *v;
    size_t len = 0;
    JSValue r;
    if (!st || !st->node)
        return JS_NewString(js->ctx, "");
    v = neko_get_style_property(js, st->node, st->computed, prop, &len);
    r = JS_NewStringLen(js->ctx, v ? v : "", v ? len : 0);
    free(v);
    return r;
}

static JSValue neko_style_proxy_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    JSAtom atom;
    JSValue v;
    char *key;
    int iface = -1;
    void *op;
    if (!JS_IsString(prop)) {
        atom = JS_ValueToAtom(ctx, prop);
        v = JS_GetProperty(ctx, target, atom);
        JS_FreeAtom(ctx, atom);
        return v;
    }
    atom = JS_ValueToAtom(ctx, prop);
    v = JS_GetProperty(ctx, target, atom);
    JS_FreeAtom(ctx, atom);
    if (!JS_IsUndefined(v))
        return v;
    JS_FreeValue(ctx, v);
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    op = neko_get_opaque(js, target, &iface);
    if (!op || iface != NEKO_IF_CSSStyleDeclaration) {
        free(key);
        return JS_UNDEFINED;
    }
    {
        neko_style_t *st = (neko_style_t *)op;
        char *cssprop = neko_css_prop_from_js(key);
        JSValue r = neko_style_get_value(js, st, cssprop ? cssprop : key);
        free(cssprop);
        free(key);
        return r;
    }
}

static JSValue neko_style_proxy_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue val = argc > 2 ? argv[2] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    JSAtom atom;
    int has;
    char *key;
    if (!JS_IsString(prop)) {
        atom = JS_ValueToAtom(ctx, prop);
        JS_SetProperty(ctx, target, atom, JS_DupValue(ctx, val));
        JS_FreeAtom(ctx, atom);
        return JS_TRUE;
    }
    atom = JS_ValueToAtom(ctx, prop);
    has = JS_HasProperty(ctx, target, atom);
    if (has > 0) {
        int r = JS_SetProperty(ctx, target, atom, JS_DupValue(ctx, val));
        JS_FreeAtom(ctx, atom);
        return r < 0 ? JS_EXCEPTION : JS_TRUE;
    }
    JS_FreeAtom(ctx, atom);
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    {
        int iface = -1;
        void *op = neko_get_opaque(js, target, &iface);
        if (op && iface == NEKO_IF_CSSStyleDeclaration) {
            neko_style_t *st = (neko_style_t *)op;
            const char *v = NULL;
            size_t vlen = 0;
            char *cssprop = neko_css_prop_from_js(key);
            if (!st->computed && st->node) {
                JSValue sv = JS_ToString(ctx, val);
                if (!JS_IsException(sv)) {
                    v = JS_ToCStringLen(ctx, &vlen, sv);
                    if (v) {
                        neko_set_style_property(js, st->node, cssprop ? cssprop : key, v);
                        JS_FreeCString(ctx, v);
                    }
                    JS_FreeValue(ctx, sv);
                }
            }
            free(cssprop);
        }
    }
    free(key);
    return JS_TRUE;
}

static JSValue neko_style_handler_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->style_handler)) {
        js->style_handler = neko_make_proxy_handler(js,
            neko_style_proxy_get, neko_style_proxy_set, NULL, NULL, NULL, NULL);
        neko_protect(js, js->style_handler);
    }
    return js->style_handler;
}

JSValue neko_style_get(neko_js_t *js, lxb_dom_node_t *node, int computed)
{
    JSContext *ctx = js->ctx;
    neko_style_t *st = NULL;
    JSValue raw, proxy;
    raw = neko_new_wrapper(js, NEKO_IF_CSSStyleDeclaration, sizeof(neko_style_t), (void **)&st);
    if (JS_IsException(raw))
        return raw;
    st->node = node;
    st->computed = computed;
    st->proxy = JS_UNDEFINED;
    proxy = neko_new_proxy(js, raw, neko_style_handler_get(js));
    JS_FreeValue(ctx, raw);
    if (JS_IsException(proxy))
        return proxy;
    return proxy;
}

static neko_style_t *neko_this_style(JSContext *ctx, JSValueConst this_val, const char *what)
{
    return (neko_style_t *)neko_this_iface(ctx, this_val, NEKO_IF_CSSStyleDeclaration, what);
}

static JSValue neko_style_decl_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_style_t *st = neko_this_style(ctx, this_val, "CSSStyleDeclaration");
    if (!st)
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_CSSStyleDeclaration_cssText) {
        char *s = neko_get_style_css_text(js, st->node, st->computed);
        JSValue r = JS_NewString(ctx, s ? s : "");
        free(s);
        return r;
    }
    if (attr_id == NEKO_ATTR_CSSStyleDeclaration_length) {
        size_t len = 0, i, count = 0;
        char *css = neko_style_attr_get(js, st->node, &len);
        neko_decls_t d;
        neko_style_parse(css, len, &d);
        count = d.count;
        (void)i;
        neko_decls_clear(&d);
        free(css);
        return JS_NewUint32(ctx, (uint32_t)count);
    }
    return JS_ThrowTypeError(ctx, "Unknown CSSStyleDeclaration attribute");
}

static JSValue neko_style_decl_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_style_t *st = neko_this_style(ctx, this_val, "CSSStyleDeclaration");
    const char *s;
    size_t len = 0;
    if (!st)
        return JS_EXCEPTION;
    if (attr_id != NEKO_ATTR_CSSStyleDeclaration_cssText || st->computed)
        return JS_UNDEFINED;
    if (neko_arg_string(ctx, val, &s, &len) < 0)
        return JS_EXCEPTION;
    {
        neko_decls_t d;
        char *ser;
        neko_style_parse(s, len, &d);
        JS_FreeCString(ctx, s);
        ser = neko_decls_serialize(&d);
        neko_decls_clear(&d);
        if (st->node) {
            if (ser && *ser)
                neko_dom_set_attr(js, st->node, "style", ser, strlen(ser));
            else if (lxb_dom_element_has_attribute(lxb_dom_interface_element(st->node),
                                                   (const lxb_char_t *)"style", 5))
                neko_dom_set_attr(js, st->node, "style", "", 0);
        }
        free(ser);
    }
    return JS_UNDEFINED;
}

static JSValue neko_style_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                 int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_style_t *st = neko_this_style(ctx, this_val, "CSSStyleDeclaration");
    if (!st)
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_CSSStyleDeclaration_item: {
        uint32_t idx = 0;
        size_t len = 0, i;
        char *css = neko_style_attr_get(js, st->node, &len);
        neko_decls_t d;
        JSValue r = JS_NewString(ctx, "");
        if (argc > 0 && neko_arg_u32(ctx, argv[0], &idx) < 0) {
            free(css);
            return JS_EXCEPTION;
        }
        neko_style_parse(css, len, &d);
        free(css);
        if (idx < d.count) {
            JS_FreeValue(ctx, r);
            r = JS_NewString(ctx, d.names[idx]);
        }
        neko_decls_clear(&d);
        (void)i;
        return r;
    }
    case NEKO_M_CSSStyleDeclaration_getPropertyValue: {
        const char *prop;
        char *v;
        size_t vlen = 0;
        JSValue r;
        if (argc < 1)
            return JS_NewString(ctx, "");
        if (neko_arg_string(ctx, argv[0], &prop, NULL) < 0)
            return JS_EXCEPTION;
        v = neko_get_style_property(js, st->node, st->computed, prop, &vlen);
        r = JS_NewStringLen(ctx, v ? v : "", v ? vlen : 0);
        free(v);
        JS_FreeCString(ctx, prop);
        return r;
    }
    case NEKO_M_CSSStyleDeclaration_getPropertyPriority: {
        const char *prop;
        size_t len = 0, i;
        char *css;
        neko_decls_t d;
        int imp = 0;
        if (argc < 1)
            return JS_NewString(ctx, "");
        if (neko_arg_string(ctx, argv[0], &prop, NULL) < 0)
            return JS_EXCEPTION;
        css = neko_style_attr_get(js, st->node, &len);
        neko_style_parse(css, len, &d);
        free(css);
        for (i = 0; i < d.count; i++)
            if (neko_strcasecmp(d.names[i], prop) == 0) { imp = d.important[i]; break; }
        neko_decls_clear(&d);
        JS_FreeCString(ctx, prop);
        return JS_NewString(ctx, imp ? "important" : "");
    }
    case NEKO_M_CSSStyleDeclaration_setProperty: {
        const char *prop, *value = "";
        const char *priority = "";
        if (argc < 2)
            return JS_ThrowTypeError(ctx, "setProperty: 2 arguments required");
        if (neko_arg_string(ctx, argv[0], &prop, NULL) < 0)
            return JS_EXCEPTION;
        if (neko_arg_string(ctx, argv[1], &value, NULL) < 0) {
            JS_FreeCString(ctx, prop);
            return JS_EXCEPTION;
        }
        if (argc > 2 && !neko_is_nullish(argv[2])) {
            if (neko_arg_string(ctx, argv[2], &priority, NULL) < 0) {
                JS_FreeCString(ctx, prop);
                JS_FreeCString(ctx, value);
                return JS_EXCEPTION;
            }
        }
        if (!st->computed && st->node) {
            int r = neko_set_style_property(js, st->node, prop, value);
            (void)r;
        }
        JS_FreeCString(ctx, prop);
        JS_FreeCString(ctx, value);
        if (argc > 2 && !neko_is_nullish(argv[2]))
            JS_FreeCString(ctx, priority);
        return JS_UNDEFINED;
    }
    case NEKO_M_CSSStyleDeclaration_removeProperty: {
        const char *prop;
        char *old = NULL;
        if (argc < 1)
            return JS_NewString(ctx, "");
        if (neko_arg_string(ctx, argv[0], &prop, NULL) < 0)
            return JS_EXCEPTION;
        if (!st->computed && st->node) {
            old = neko_get_style_property(js, st->node, 0, prop, NULL);
            neko_set_style_property(js, st->node, prop, "");
        }
        JS_FreeCString(ctx, prop);
        {
            JSValue r = JS_NewString(ctx, old ? old : "");
            free(old);
            return r;
        }
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown CSSStyleDeclaration method");
}

/* ------------------------------------------------------------------------- */
/* DOMTokenList                                                              */
/* ------------------------------------------------------------------------- */

typedef struct {
    char **items;
    size_t count, cap;
} neko_tokens_t;

static void neko_tokens_parse(const char *s, size_t len, neko_tokens_t *t)
{
    size_t i = 0;
    memset(t, 0, sizeof(*t));
    while (i < len) {
        size_t start;
        while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\f'))
            i++;
        start = i;
        while (i < len && !(s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\f'))
            i++;
        if (i > start) {
            if (t->count >= t->cap) {
                size_t cap = t->cap ? t->cap * 2 : 4;
                char **p = (char **)realloc(t->items, cap * sizeof(*p));
                if (!p)
                    return;
                t->items = p;
                t->cap = cap;
            }
            t->items[t->count++] = neko_strndup(s + start, i - start);
        }
    }
}

static void neko_tokens_free(neko_tokens_t *t)
{
    size_t i;
    for (i = 0; i < t->count; i++)
        free(t->items[i]);
    free(t->items);
    memset(t, 0, sizeof(*t));
}

static char *neko_tokens_join(neko_tokens_t *t, size_t *out_len)
{
    neko_dbuf_t b;
    size_t i;
    memset(&b, 0, sizeof(b));
    for (i = 0; i < t->count; i++) {
        if (i > 0)
            neko_dbuf_add(&b, " ", 1);
        neko_dbuf_add(&b, t->items[i], strlen(t->items[i]));
    }
    return neko_dbuf_take(&b, out_len);
}

static char *neko_class_attr_copy(JSContext *ctx, lxb_dom_element_t *el, size_t *len)
{
    size_t l = 0;
    const lxb_char_t *v = lxb_dom_element_get_attribute(el, (const lxb_char_t *)"class", 5, &l);
    if (len)
        *len = l;
    return v ? neko_strndup((const char *)v, l) : NULL;
}

static JSValue neko_tokenlist_proxy_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    JSAtom atom;
    JSValue v;
    char *key;
    int iface = -1;
    void *op;
    if (!JS_IsString(prop)) {
        atom = JS_ValueToAtom(ctx, prop);
        v = JS_GetProperty(ctx, target, atom);
        JS_FreeAtom(ctx, atom);
        return v;
    }
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    if (key[0] >= '0' && key[0] <= '9') {
        char *end = NULL;
        unsigned long idx = strtoul(key, &end, 10);
        if (end && *end == 0) {
            size_t len = 0;
            char *css;
            neko_tokens_t t;
            JSValue r;
            op = neko_get_opaque(js, target, &iface);
            free(key);
            if (!op || iface != NEKO_IF_DOMTokenList) {
                return JS_UNDEFINED;
            }
            css = neko_class_attr_copy(ctx, ((neko_tokenlist_t *)op)->element, &len);
            neko_tokens_parse(css ? css : "", css ? len : 0, &t);
            free(css);
            if (idx < t.count)
                r = JS_NewString(ctx, t.items[idx]);
            else
                r = JS_UNDEFINED;
            neko_tokens_free(&t);
            return r;
        }
    }
    free(key);
    atom = JS_ValueToAtom(ctx, prop);
    v = JS_GetProperty(ctx, target, atom);
    JS_FreeAtom(ctx, atom);
    return v;
}

static JSValue neko_tokenlist_handler_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->tokenlist_handler)) {
        js->tokenlist_handler = neko_make_proxy_handler(js, neko_tokenlist_proxy_get,
                                                        NULL, NULL, NULL, NULL, NULL);
        neko_protect(js, js->tokenlist_handler);
    }
    return js->tokenlist_handler;
}

static int neko_token_valid(JSContext *ctx, const char *tok, size_t len)
{
    size_t i;
    if (len == 0) {
        JS_ThrowDOMException(ctx, "SyntaxError", "The token provided must not be empty.");
        return 0;
    }
    for (i = 0; i < len; i++) {
        if (tok[i] == ' ' || tok[i] == '\t' || tok[i] == '\n' || tok[i] == '\r' || tok[i] == '\f') {
            JS_ThrowDOMException(ctx, "InvalidCharacterError",
                                 "The token provided contains HTML space characters.");
            return 0;
        }
    }
    return 1;
}

static int neko_tokenlist_write(neko_js_t *js, lxb_dom_element_t *el, neko_tokens_t *t)
{
    size_t len = 0;
    char *s = neko_tokens_join(t, &len);
    int r;
    if (!s)
        return -1;
    r = neko_dom_set_attr(js, lxb_dom_interface_node(el), "class", s, len);
    free(s);
    return r;
}

JSValue neko_tokenlist_get(neko_js_t *js, lxb_dom_element_t *el)
{
    JSContext *ctx = js->ctx;
    neko_tokenlist_t *tl = NULL;
    JSValue raw, proxy;
    raw = neko_new_wrapper(js, NEKO_IF_DOMTokenList, sizeof(neko_tokenlist_t), (void **)&tl);
    if (JS_IsException(raw))
        return raw;
    tl->element = el;
    tl->proxy = JS_UNDEFINED;
    proxy = neko_new_proxy(js, raw, neko_tokenlist_handler_get(js));
    JS_FreeValue(ctx, raw);
    return proxy;
}

static JSValue neko_tokenlist_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_tokenlist_t *tl = (neko_tokenlist_t *)neko_this_iface(ctx, this_val, NEKO_IF_DOMTokenList, "DOMTokenList");
    size_t len = 0;
    char *css;
    neko_tokens_t t;
    if (!tl)
        return JS_EXCEPTION;
    css = neko_class_attr_copy(ctx, tl->element, &len);
    neko_tokens_parse(css ? css : "", css ? len : 0, &t);
    free(css);
    if (attr_id == NEKO_ATTR_DOMTokenList_length) {
        size_t n = t.count;
        neko_tokens_free(&t);
        return JS_NewUint32(ctx, (uint32_t)n);
    }
    if (attr_id == NEKO_ATTR_DOMTokenList_value) {
        size_t l = 0;
        char *s = neko_tokens_join(&t, &l);
        JSValue r = JS_NewStringLen(ctx, s ? s : "", s ? l : 0);
        free(s);
        neko_tokens_free(&t);
        return r;
    }
    neko_tokens_free(&t);
    (void)js;
    return JS_ThrowTypeError(ctx, "Unknown DOMTokenList attribute");
}

static JSValue neko_tokenlist_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_tokenlist_t *tl = (neko_tokenlist_t *)neko_this_iface(ctx, this_val, NEKO_IF_DOMTokenList, "DOMTokenList");
    const char *s;
    size_t len = 0;
    if (!tl)
        return JS_EXCEPTION;
    if (attr_id != NEKO_ATTR_DOMTokenList_value)
        return JS_UNDEFINED;
    if (neko_arg_string(ctx, val, &s, &len) < 0)
        return JS_EXCEPTION;
    if (neko_dom_set_attr(js, lxb_dom_interface_node(tl->element), "class", s, len) < 0) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue neko_tokenlist_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                     int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_tokenlist_t *tl = (neko_tokenlist_t *)neko_this_iface(ctx, this_val, NEKO_IF_DOMTokenList, "DOMTokenList");
    size_t len = 0;
    char *css;
    neko_tokens_t t;
    int i;
    if (!tl)
        return JS_EXCEPTION;
    css = neko_class_attr_copy(ctx, tl->element, &len);
    neko_tokens_parse(css ? css : "", css ? len : 0, &t);
    free(css);
    switch (method_id) {
    case NEKO_M_DOMTokenList_item: {
        uint32_t idx = 0;
        JSValue r;
        if (argc > 0 && neko_arg_u32(ctx, argv[0], &idx) < 0) {
            neko_tokens_free(&t);
            return JS_EXCEPTION;
        }
        r = idx < t.count ? JS_NewString(ctx, t.items[idx]) : JS_NULL;
        neko_tokens_free(&t);
        return r;
    }
    case NEKO_M_DOMTokenList_contains: {
        const char *tok;
        int found = 0;
        if (argc < 1) { neko_tokens_free(&t); return JS_NewBool(ctx, 0); }
        if (neko_arg_string(ctx, argv[0], &tok, NULL) < 0) { neko_tokens_free(&t); return JS_EXCEPTION; }
        for (i = 0; (size_t)i < t.count; i++)
            if (strcmp(t.items[i], tok) == 0) found = 1;
        JS_FreeCString(ctx, tok);
        neko_tokens_free(&t);
        return JS_NewBool(ctx, found);
    }
    case NEKO_M_DOMTokenList_add:
    case NEKO_M_DOMTokenList_remove: {
        int is_add = method_id == NEKO_M_DOMTokenList_add;
        for (i = 0; i < argc; i++) {
            const char *tok;
            size_t tlen = 0;
            size_t j;
            int found = 0;
            if (neko_arg_string(ctx, argv[i], &tok, &tlen) < 0) { neko_tokens_free(&t); return JS_EXCEPTION; }
            if (!neko_token_valid(ctx, tok, tlen)) {
                JS_FreeCString(ctx, tok);
                neko_tokens_free(&t);
                return JS_EXCEPTION;
            }
            for (j = 0; j < t.count; j++)
                if (strcmp(t.items[j], tok) == 0) { found = 1; break; }
            if (is_add && !found) {
                if (t.count >= t.cap) {
                    size_t cap = t.cap ? t.cap * 2 : 4;
                    char **p = (char **)realloc(t.items, cap * sizeof(*p));
                    if (p) { t.items = p; t.cap = cap; }
                }
                if (t.count < t.cap)
                    t.items[t.count++] = neko_strndup(tok, tlen);
            } else if (!is_add && found) {
                free(t.items[j]);
                memmove(&t.items[j], &t.items[j + 1], (t.count - j - 1) * sizeof(char *));
                t.count--;
            }
            JS_FreeCString(ctx, tok);
        }
        neko_tokenlist_write(js, tl->element, &t);
        neko_tokens_free(&t);
        return JS_UNDEFINED;
    }
    case NEKO_M_DOMTokenList_toggle: {
        const char *tok = "";
        size_t tlen = 0;
        int force = 0, has_force = 0, found = 0;
        size_t j;
        if (argc < 1) { neko_tokens_free(&t); return JS_ThrowTypeError(ctx, "toggle: 1 argument required"); }
        if (neko_arg_string(ctx, argv[0], &tok, &tlen) < 0) { neko_tokens_free(&t); return JS_EXCEPTION; }
        if (!neko_token_valid(ctx, tok, tlen)) { JS_FreeCString(ctx, tok); neko_tokens_free(&t); return JS_EXCEPTION; }
        if (argc > 1 && !JS_IsUndefined(argv[1])) {
            if (neko_arg_bool(ctx, argv[1], &force) < 0) { JS_FreeCString(ctx, tok); neko_tokens_free(&t); return JS_EXCEPTION; }
            has_force = 1;
        }
        for (j = 0; j < t.count; j++)
            if (strcmp(t.items[j], tok) == 0) { found = 1; break; }
        if (found) {
            if (!has_force || !force) {
                free(t.items[j]);
                memmove(&t.items[j], &t.items[j + 1], (t.count - j - 1) * sizeof(char *));
                t.count--;
                found = 0;
            }
        } else if (!has_force || force) {
            if (t.count >= t.cap) {
                size_t cap = t.cap ? t.cap * 2 : 4;
                char **p = (char **)realloc(t.items, cap * sizeof(*p));
                if (p) { t.items = p; t.cap = cap; }
            }
            if (t.count < t.cap) {
                t.items[t.count++] = neko_strndup(tok, tlen);
                found = 1;
            }
        }
        neko_tokenlist_write(js, tl->element, &t);
        JS_FreeCString(ctx, tok);
        neko_tokens_free(&t);
        return JS_NewBool(ctx, found);
    }
    case NEKO_M_DOMTokenList_replace: {
        const char *old_tok, *new_tok;
        size_t j;
        int found = 0;
        if (argc < 2) { neko_tokens_free(&t); return JS_ThrowTypeError(ctx, "replace: 2 arguments required"); }
        if (neko_arg_string(ctx, argv[0], &old_tok, NULL) < 0) { neko_tokens_free(&t); return JS_EXCEPTION; }
        if (neko_arg_string(ctx, argv[1], &new_tok, NULL) < 0) { JS_FreeCString(ctx, old_tok); neko_tokens_free(&t); return JS_EXCEPTION; }
        if (!neko_token_valid(ctx, new_tok, strlen(new_tok))) {
            JS_FreeCString(ctx, old_tok); JS_FreeCString(ctx, new_tok); neko_tokens_free(&t); return JS_EXCEPTION;
        }
        for (j = 0; j < t.count; j++) {
            if (strcmp(t.items[j], old_tok) == 0) {
                int duplicate = 0;
                size_t k;
                for (k = 0; k < t.count; k++)
                    if (k != j && strcmp(t.items[k], new_tok) == 0) { duplicate = 1; break; }
                if (duplicate) {
                    free(t.items[j]);
                    memmove(&t.items[j], &t.items[j + 1], (t.count - j - 1) * sizeof(char *));
                    t.count--;
                } else {
                    free(t.items[j]);
                    t.items[j] = neko_strdup(new_tok);
                }
                found = 1;
                break;
            }
        }
        if (found) {
            neko_tokenlist_write(js, tl->element, &t);
            neko_tokens_free(&t);
            {
                neko_tokens_t t2;
                char *css2 = neko_class_attr_copy(ctx, tl->element, &len);
                neko_tokens_parse(css2 ? css2 : "", css2 ? len : 0, &t2);
                free(css2);
                /* recompute membership to return accurately */
                found = 0;
                for (j = 0; j < t2.count; j++)
                    if (strcmp(t2.items[j], old_tok) == 0 || strcmp(t2.items[j], new_tok) == 0) { found = 1; break; }
                neko_tokens_free(&t2);
            }
        } else {
            neko_tokens_free(&t);
        }
        JS_FreeCString(ctx, old_tok);
        JS_FreeCString(ctx, new_tok);
        return JS_NewBool(ctx, found);
    }
    case NEKO_M_DOMTokenList_supports: {
        /* supported tokens are an implementation detail; we accept any valid token */
        const char *tok = "";
        int ok = 1;
        if (argc > 0) {
            if (neko_arg_string(ctx, argv[0], &tok, NULL) < 0) { neko_tokens_free(&t); return JS_EXCEPTION; }
            (void)tok;
            JS_FreeCString(ctx, tok);
        }
        neko_tokens_free(&t);
        return JS_NewBool(ctx, ok);
    }
    default:
        break;
    }
    neko_tokens_free(&t);
    return JS_ThrowTypeError(ctx, "Unknown DOMTokenList method");
}

/* ------------------------------------------------------------------------- */
/* NamedNodeMap                                                              */
/* ------------------------------------------------------------------------- */

static size_t neko_attr_count(lxb_dom_element_t *el)
{
    size_t n = 0;
    lxb_dom_attr_t *a = lxb_dom_element_first_attribute(el);
    while (a) { n++; a = lxb_dom_element_next_attribute(a); }
    return n;
}

static lxb_dom_attr_t *neko_attr_nth(lxb_dom_element_t *el, size_t idx)
{
    lxb_dom_attr_t *a = lxb_dom_element_first_attribute(el);
    while (a && idx > 0) { a = lxb_dom_element_next_attribute(a); idx--; }
    return a;
}

static lxb_dom_attr_t *neko_attr_by_name(lxb_dom_element_t *el, const char *name, size_t len)
{
    lxb_dom_attr_t *a = lxb_dom_element_first_attribute(el);
    while (a) {
        size_t nl = 0;
        const lxb_char_t *an = lxb_dom_attr_qualified_name(a, &nl);
        if (an && nl == len && neko_strncasecmp((const char *)an, name, len) == 0)
            return a;
        a = lxb_dom_element_next_attribute(a);
    }
    return NULL;
}

static JSValue neko_map_proxy_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    JSAtom atom;
    JSValue v;
    char *key;
    int iface = -1;
    void *op;
    if (!JS_IsString(prop)) {
        atom = JS_ValueToAtom(ctx, prop);
        v = JS_GetProperty(ctx, target, atom);
        JS_FreeAtom(ctx, atom);
        return v;
    }
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    atom = JS_ValueToAtom(ctx, prop);
    v = JS_GetProperty(ctx, target, atom);
    JS_FreeAtom(ctx, atom);
    if (!JS_IsUndefined(v)) {
        free(key);
        return v;
    }
    JS_FreeValue(ctx, v);
    op = neko_get_opaque(js, target, &iface);
    if (!op || iface != NEKO_IF_NamedNodeMap) {
        free(key);
        return JS_UNDEFINED;
    }
    {
        neko_namednodemap_t *m = (neko_namednodemap_t *)op;
        char *end = NULL;
        unsigned long idx;
        lxb_dom_attr_t *a = NULL;
        if (key[0] >= '0' && key[0] <= '9') {
            idx = strtoul(key, &end, 10);
            if (end && *end == 0)
                a = neko_attr_nth(m->element, idx);
        }
        if (!a && key[0]) {
            /* named property: qualified or local name match */
            lxb_dom_attr_t *it = lxb_dom_element_first_attribute(m->element);
            while (it) {
                size_t nl = 0;
                const lxb_char_t *an = lxb_dom_attr_qualified_name(it, &nl);
                size_t ll = 0;
                const lxb_char_t *ln = lxb_dom_attr_local_name(it, &ll);
                if ((an && strlen(key) == nl && neko_strcasecmp((const char *)an, key) == 0) ||
                    (ln && strlen(key) == ll && neko_strcasecmp((const char *)ln, key) == 0)) {
                    a = it;
                    break;
                }
                it = lxb_dom_element_next_attribute(it);
            }
        }
        free(key);
        if (!a)
            return JS_UNDEFINED;
        return neko_wrap_node(js, lxb_dom_interface_node(a));
    }
}

static JSValue neko_map_handler_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->map_handler)) {
        js->map_handler = neko_make_proxy_handler(js, neko_map_proxy_get, NULL, NULL, NULL, NULL, NULL);
        neko_protect(js, js->map_handler);
    }
    return js->map_handler;
}

JSValue neko_namednodemap_get(neko_js_t *js, lxb_dom_element_t *el)
{
    JSContext *ctx = js->ctx;
    neko_namednodemap_t *m = NULL;
    JSValue raw, proxy;
    raw = neko_new_wrapper(js, NEKO_IF_NamedNodeMap, sizeof(neko_namednodemap_t), (void **)&m);
    if (JS_IsException(raw))
        return raw;
    m->element = el;
    m->proxy = JS_UNDEFINED;
    proxy = neko_new_proxy(js, raw, neko_map_handler_get(js));
    JS_FreeValue(ctx, raw);
    return proxy;
}

static JSValue neko_map_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_namednodemap_t *m = (neko_namednodemap_t *)neko_this_iface(ctx, this_val, NEKO_IF_NamedNodeMap, "NamedNodeMap");
    if (!m)
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_NamedNodeMap_length)
        return JS_NewUint32(ctx, (uint32_t)neko_attr_count(m->element));
    return JS_ThrowTypeError(ctx, "Unknown NamedNodeMap attribute");
}

static JSValue neko_map_method(JSContext *ctx, JSValueConst this_val, int method_id,
                               int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_namednodemap_t *m = (neko_namednodemap_t *)neko_this_iface(ctx, this_val, NEKO_IF_NamedNodeMap, "NamedNodeMap");
    lxb_dom_element_t *el;
    lxb_dom_node_t *enode;
    if (!m)
        return JS_EXCEPTION;
    el = m->element;
    enode = lxb_dom_interface_node(el);
    switch (method_id) {
    case NEKO_M_NamedNodeMap_item: {
        uint32_t idx = 0;
        lxb_dom_attr_t *a;
        if (argc > 0 && neko_arg_u32(ctx, argv[0], &idx) < 0)
            return JS_EXCEPTION;
        a = neko_attr_nth(el, idx);
        return a ? neko_wrap_node(js, lxb_dom_interface_node(a)) : JS_NULL;
    }
    case NEKO_M_NamedNodeMap_getNamedItem:
    case NEKO_M_NamedNodeMap_getNamedItemNS: {
        const char *name;
        size_t len = 0;
        lxb_dom_attr_t *a;
        if (argc < 1)
            return JS_NULL;
        if (method_id == NEKO_M_NamedNodeMap_getNamedItemNS) {
            if (argc < 2)
                return JS_NULL;
            if (neko_arg_string(ctx, argv[1], &name, &len) < 0)
                return JS_EXCEPTION;
        } else {
            if (neko_arg_string(ctx, argv[0], &name, &len) < 0)
                return JS_EXCEPTION;
        }
        a = neko_attr_by_name(el, name, len);
        JS_FreeCString(ctx, name);
        return a ? neko_wrap_node(js, lxb_dom_interface_node(a)) : JS_NULL;
    }
    case NEKO_M_NamedNodeMap_removeNamedItem:
    case NEKO_M_NamedNodeMap_removeNamedItemNS: {
        const char *name;
        size_t len = 0;
        lxb_dom_attr_t *a;
        size_t nl = 0;
        const lxb_char_t *an;
        if (method_id == NEKO_M_NamedNodeMap_removeNamedItemNS) {
            if (argc < 2)
                return JS_ThrowTypeError(ctx, "removeNamedItemNS: 2 arguments required");
            if (neko_arg_string(ctx, argv[1], &name, &len) < 0)
                return JS_EXCEPTION;
        } else {
            if (argc < 1)
                return JS_ThrowTypeError(ctx, "removeNamedItem: 1 argument required");
            if (neko_arg_string(ctx, argv[0], &name, &len) < 0)
                return JS_EXCEPTION;
        }
        a = neko_attr_by_name(el, name, len);
        if (!a) {
            JS_FreeCString(ctx, name);
            return neko_dom_error(ctx, "NotFoundError", "No item with that name was found");
        }
        an = lxb_dom_attr_qualified_name(a, &nl);
        {
            char *cname = neko_strndup((const char *)an, nl);
            JSValue wrapper = neko_wrap_node(js, lxb_dom_interface_node(a));
            if (JS_IsException(wrapper)) {
                free(cname);
                JS_FreeCString(ctx, name);
                return JS_EXCEPTION;
            }
            lxb_dom_element_remove_attribute(el, (const lxb_char_t *)cname, strlen(cname));
            neko_mutation_notify(js, enode, 1, cname, NULL);
            free(cname);
            JS_FreeCString(ctx, name);
            return wrapper;
        }
    }
    case NEKO_M_NamedNodeMap_setNamedItem:
    case NEKO_M_NamedNodeMap_setNamedItemNS: {
        lxb_dom_node_t *attr_node = NULL;
        lxb_dom_attr_t *attr, *existing;
        size_t nl = 0, vl = 0;
        const lxb_char_t *an, *av;
        char *name;
        JSValue replaced = JS_NULL;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &attr_node, 0) < 0)
            return JS_ThrowTypeError(ctx, "setNamedItem: argument is not an Attr");
        if (attr_node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE)
            return JS_ThrowTypeError(ctx, "setNamedItem: argument is not an Attr");
        attr = lxb_dom_interface_attr(attr_node);
        an = lxb_dom_attr_qualified_name(attr, &nl);
        av = lxb_dom_attr_value(attr, &vl);
        name = neko_strndup((const char *)an, nl);
        existing = neko_attr_by_name(el, name, nl);
        if (existing && existing != attr)
            replaced = neko_wrap_node(js, lxb_dom_interface_node(existing));
        neko_dom_set_attr(js, enode, name, av ? (const char *)av : "", vl);
        free(name);
        return replaced;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown NamedNodeMap method");
}

/* ------------------------------------------------------------------------- */
/* NodeList / HTMLCollection                                                 */
/* ------------------------------------------------------------------------- */

static int neko_coll_has_class(lxb_dom_node_t *node, const char *cls)
{
    size_t len = 0;
    const char *v;
    size_t clen = strlen(cls);
    size_t i;
    if (!neko_is_element(node))
        return 0;
    v = neko_dom_attr(node, "class", &len);
    if (!v)
        return 0;
    i = 0;
    while (i < len) {
        size_t start;
        while (i < len && (v[i] == ' ' || v[i] == '\t' || v[i] == '\n' || v[i] == '\r' || v[i] == '\f'))
            i++;
        start = i;
        while (i < len && !(v[i] == ' ' || v[i] == '\t' || v[i] == '\n' || v[i] == '\r' || v[i] == '\f'))
            i++;
        if (i - start == clen && memcmp(v + start, cls, clen) == 0)
            return 1;
    }
    return 0;
}

static void neko_coll_walk(lxb_dom_node_t *parent, neko_collection_t *c, neko_nodevec_t *out)
{
    lxb_dom_node_t *child;
    for (child = parent->first_child; child; child = child->next) {
        int match = 0;
        switch (c->kind) {
        case NEKO_COLL_BY_TAG:
            if (neko_is_element(child)) {
                size_t nl = 0;
                const char *ln = neko_dom_local_name(child, &nl);
                if (c->arg && strcmp(c->arg, "*") == 0)
                    match = 1;
                else if (c->arg && strlen(c->arg) == nl && neko_strncasecmp(ln, c->arg, nl) == 0)
                    match = 1;
            }
            break;
        case NEKO_COLL_BY_CLASS:
            match = c->arg && neko_coll_has_class(child, c->arg);
            break;
        case NEKO_COLL_BY_NAME:
            if (neko_is_element(child)) {
                size_t nl = 0;
                const char *v = neko_dom_attr(child, "name", &nl);
                match = v && c->arg && strlen(c->arg) == nl && memcmp(v, c->arg, nl) == 0;
            }
            break;
        case NEKO_COLL_DOC_SCRIPTS:
            match = neko_tag_is(child, "script");
            break;
        case NEKO_COLL_DOC_FORMS:
            match = neko_tag_is(child, "form");
            break;
        case NEKO_COLL_DOC_IMAGES:
            match = neko_tag_is(child, "img");
            break;
        case NEKO_COLL_DOC_LINKS:
            match = neko_tag_is(child, "a") && neko_dom_attr(child, "href", NULL) != NULL;
            break;
        case NEKO_COLL_OPTIONS:
            match = neko_tag_is(child, "option");
            break;
        case NEKO_COLL_FORM_ELEMENTS:
            match = neko_tag_is(child, "input") || neko_tag_is(child, "select") ||
                    neko_tag_is(child, "textarea") || neko_tag_is(child, "button");
            break;
        case NEKO_COLL_TABLE_ROWS:
            match = neko_tag_is(child, "tr");
            break;
        default:
            break;
        }
        if (match)
            neko_vec_push(out, child);
        if (c->kind != NEKO_COLL_OPTIONS || !neko_tag_is(child, "select"))
            neko_coll_walk(child, c, out);
    }
}

static void neko_coll_resolve(neko_collection_t *c, neko_nodevec_t *out)
{
    lxb_dom_node_t *child;
    memset(out, 0, sizeof(*out));
    switch (c->kind) {
    case NEKO_COLL_STATIC:
        for (size_t i = 0; i < c->count; i++)
            neko_vec_push(out, c->nodes[i]);
        return;
    case NEKO_COLL_CHILD_NODES:
        for (child = c->root ? c->root->first_child : NULL; child; child = child->next)
            neko_vec_push(out, child);
        return;
    case NEKO_COLL_CHILDREN:
        for (child = c->root ? c->root->first_child : NULL; child; child = child->next)
            if (neko_is_element(child))
                neko_vec_push(out, child);
        return;
    case NEKO_COLL_SELECTED_OPTIONS: {
        neko_collection_t tmp = *c;
        size_t i;
        int any = 0, multiple = 0;
        tmp.kind = NEKO_COLL_OPTIONS;
        neko_coll_walk(c->root, &tmp, out);
        if (c->root)
            multiple = lxb_dom_element_has_attribute(lxb_dom_interface_element(c->root),
                                                     (const lxb_char_t *)"multiple", 8) != 0;
        for (i = 0; i < out->count; i++) {
            if (lxb_dom_element_has_attribute(lxb_dom_interface_element(out->nodes[i]),
                                              (const lxb_char_t *)"selected", 8))
                any = 1;
        }
        if (!any && !multiple) {
            size_t w = 0;
            for (i = 0; i < out->count; i++) {
                if (i == 0)
                    out->nodes[w++] = out->nodes[i];
            }
            out->count = w;
        } else {
            size_t w = 0;
            for (i = 0; i < out->count; i++) {
                if (lxb_dom_element_has_attribute(lxb_dom_interface_element(out->nodes[i]),
                                                  (const lxb_char_t *)"selected", 8))
                    out->nodes[w++] = out->nodes[i];
            }
            out->count = w;
        }
        return;
    }
    default:
        if (c->root)
            neko_coll_walk(c->root, c, out);
        return;
    }
}

static size_t neko_coll_count(neko_collection_t *c)
{
    neko_nodevec_t vec;
    neko_coll_resolve(c, &vec);
    {
        size_t n = vec.count;
        free(vec.nodes);
        return n;
    }
}

static lxb_dom_node_t *neko_coll_nth(neko_collection_t *c, size_t idx)
{
    neko_nodevec_t vec;
    lxb_dom_node_t *n = NULL;
    neko_coll_resolve(c, &vec);
    if (idx < vec.count)
        n = vec.nodes[idx];
    free(vec.nodes);
    return n;
}

static JSValue neko_coll_proxy_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    JSAtom atom;
    JSValue v;
    char *key;
    int iface = -1;
    void *op;
    if (!JS_IsString(prop)) {
        atom = JS_ValueToAtom(ctx, prop);
        v = JS_GetProperty(ctx, target, atom);
        JS_FreeAtom(ctx, atom);
        return v;
    }
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    atom = JS_ValueToAtom(ctx, prop);
    v = JS_GetProperty(ctx, target, atom);
    JS_FreeAtom(ctx, atom);
    if (!JS_IsUndefined(v)) {
        free(key);
        return v;
    }
    JS_FreeValue(ctx, v);
    op = neko_get_opaque(js, target, &iface);
    if (!op || (iface != NEKO_IF_NodeList && iface != NEKO_IF_HTMLCollection)) {
        free(key);
        return JS_UNDEFINED;
    }
    {
        neko_collection_t *c = (neko_collection_t *)op;
        if (key[0] >= '0' && key[0] <= '9') {
            char *end = NULL;
            unsigned long idx = strtoul(key, &end, 10);
            if (end && *end == 0) {
                lxb_dom_node_t *n;
                free(key);
                n = neko_coll_nth(c, idx);
                return n ? neko_wrap_node(js, n) : JS_UNDEFINED;
            }
        }
        if (iface == NEKO_IF_HTMLCollection) {
            /* named getter: id or name */
            neko_nodevec_t vec;
            size_t i;
            JSValue found = JS_UNDEFINED;
            neko_coll_resolve(c, &vec);
            for (i = 0; i < vec.count; i++) {
                size_t vl = 0;
                const char *idv = neko_dom_attr(vec.nodes[i], "id", &vl);
                const char *nv = neko_dom_attr(vec.nodes[i], "name", &vl);
                int hit = 0;
                if (idv) {
                    size_t l = 0;
                    neko_dom_attr(vec.nodes[i], "id", &l);
                    hit = strlen(key) == l && memcmp(idv, key, l) == 0;
                }
                if (!hit && nv) {
                    size_t l = 0;
                    neko_dom_attr(vec.nodes[i], "name", &l);
                    hit = strlen(key) == l && memcmp(nv, key, l) == 0;
                }
                if (hit) {
                    found = neko_wrap_node(js, vec.nodes[i]);
                    break;
                }
            }
            free(vec.nodes);
            free(key);
            return found;
        }
    }
    free(key);
    return JS_UNDEFINED;
}

static JSValue neko_coll_handler_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->collection_handler)) {
        js->collection_handler = neko_make_proxy_handler(js, neko_coll_proxy_get,
                                                         NULL, NULL, NULL, NULL, NULL);
        neko_protect(js, js->collection_handler);
    }
    return js->collection_handler;
}

JSValue neko_make_collection(neko_js_t *js, int iface, neko_coll_kind_t kind,
                             lxb_dom_node_t *root, const char *arg,
                             lxb_dom_node_t **snapshot, size_t count)
{
    JSContext *ctx = js->ctx;
    neko_collection_t *c = NULL;
    JSValue raw, proxy;
    raw = neko_new_wrapper(js, iface, sizeof(neko_collection_t), (void **)&c);
    if (JS_IsException(raw))
        return raw;
    c->iface = iface;
    c->kind = kind;
    c->root = root;
    c->arg = arg ? neko_strdup(arg) : NULL;
    c->count = count;
    if (snapshot && count) {
        c->nodes = (lxb_dom_node_t **)malloc(count * sizeof(*c->nodes));
        if (c->nodes)
            memcpy(c->nodes, snapshot, count * sizeof(*c->nodes));
        else
            c->count = 0;
    }
    c->proxy = JS_UNDEFINED;
    proxy = neko_new_proxy(js, raw, neko_coll_handler_get(js));
    JS_FreeValue(ctx, raw);
    return proxy;
}

static neko_collection_t *neko_coll_this(JSContext *ctx, JSValueConst this_val, const char *what)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, this_val, &iface);
    if (!op || (iface != NEKO_IF_NodeList && iface != NEKO_IF_HTMLCollection)) {
        JS_ThrowTypeError(ctx, "Illegal invocation: %s requires a NodeList/HTMLCollection", what);
        return NULL;
    }
    return (neko_collection_t *)op;
}

static JSValue neko_coll_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_collection_t *c = neko_coll_this(ctx, this_val, "NodeList");
    if (!c)
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_NodeList_length || attr_id == NEKO_ATTR_HTMLCollection_length)
        return JS_NewUint32(ctx, (uint32_t)neko_coll_count(c));
    return JS_ThrowTypeError(ctx, "Unknown collection attribute");
}

static JSValue neko_coll_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_collection_t *c = neko_coll_this(ctx, this_val, "NodeList");
    if (!c)
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_NodeList_item:
    case NEKO_M_HTMLCollection_item: {
        uint32_t idx = 0;
        lxb_dom_node_t *n;
        if (argc > 0 && neko_arg_u32(ctx, argv[0], &idx) < 0)
            return JS_EXCEPTION;
        n = neko_coll_nth(c, idx);
        return n ? neko_wrap_node(js, n) : JS_NULL;
    }
    case NEKO_M_HTMLCollection_namedItem: {
        const char *name;
        neko_nodevec_t vec;
        size_t i;
        lxb_dom_node_t *found = NULL;
        if (argc < 1)
            return JS_NULL;
        if (neko_arg_string(ctx, argv[0], &name, NULL) < 0)
            return JS_EXCEPTION;
        neko_coll_resolve(c, &vec);
        for (i = 0; i < vec.count && !found; i++) {
            size_t l = 0;
            const char *v;
            if (!neko_is_element(vec.nodes[i]))
                continue;
            v = neko_dom_attr(vec.nodes[i], "id", &l);
            if (v && strlen(name) == l && memcmp(v, name, l) == 0) { found = vec.nodes[i]; break; }
            v = neko_dom_attr(vec.nodes[i], "name", &l);
            if (v && strlen(name) == l && memcmp(v, name, l) == 0) { found = vec.nodes[i]; break; }
        }
        free(vec.nodes);
        JS_FreeCString(ctx, name);
        return found ? neko_wrap_node(js, found) : JS_NULL;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown collection method");
}

/* Dispatch entry points for the "misc DOM" interfaces */
JSValue neko_misc_dom_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    if (attr_id >= NEKO_ATTR_NodeList_length && attr_id <= NEKO_ATTR_HTMLCollection_length)
        return neko_coll_attr_get(ctx, this_val, attr_id);
    if (attr_id >= NEKO_ATTR_DOMTokenList_length && attr_id <= NEKO_ATTR_DOMTokenList_value)
        return neko_tokenlist_attr_get(ctx, this_val, attr_id);
    if (attr_id == NEKO_ATTR_NamedNodeMap_length)
        return neko_map_attr_get(ctx, this_val, attr_id);
    if (attr_id >= NEKO_ATTR_CSSStyleDeclaration_cssText && attr_id <= NEKO_ATTR_CSSStyleDeclaration_length)
        return neko_style_decl_attr_get(ctx, this_val, attr_id);
    return JS_ThrowTypeError(ctx, "Unknown DOM attribute %d", attr_id);
}

JSValue neko_misc_dom_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    if (attr_id >= NEKO_ATTR_DOMTokenList_length && attr_id <= NEKO_ATTR_DOMTokenList_value) {
        if (attr_id == NEKO_ATTR_DOMTokenList_value)
            return neko_tokenlist_attr_set(ctx, this_val, attr_id, val);
        return JS_UNDEFINED;
    }
    if (attr_id >= NEKO_ATTR_CSSStyleDeclaration_cssText && attr_id <= NEKO_ATTR_CSSStyleDeclaration_length) {
        if (attr_id == NEKO_ATTR_CSSStyleDeclaration_cssText)
            return neko_style_decl_attr_set(ctx, this_val, attr_id, val);
        return JS_UNDEFINED;
    }
    return JS_UNDEFINED;
}

JSValue neko_misc_dom_method(JSContext *ctx, JSValueConst this_val, int method_id,
                             int argc, JSValueConst *argv)
{
    if (method_id >= NEKO_M_NodeList_item && method_id <= NEKO_M_HTMLCollection_namedItem)
        return neko_coll_method(ctx, this_val, method_id, argc, argv);
    if (method_id >= NEKO_M_DOMTokenList_item && method_id <= NEKO_M_DOMTokenList_supports)
        return neko_tokenlist_method(ctx, this_val, method_id, argc, argv);
    if (method_id >= NEKO_M_NamedNodeMap_item && method_id <= NEKO_M_NamedNodeMap_removeNamedItemNS)
        return neko_map_method(ctx, this_val, method_id, argc, argv);
    if (method_id >= NEKO_M_CSSStyleDeclaration_item && method_id <= NEKO_M_CSSStyleDeclaration_removeProperty)
        return neko_style_method(ctx, this_val, method_id, argc, argv);
    return JS_ThrowTypeError(ctx, "Unknown DOM method %d", method_id);
}

void neko_misc_dom_method_range(int *first, int *last)
{
    *first = NEKO_M_NodeList_item;
    *last = NEKO_M_CSSStyleDeclaration_removeProperty;
}

void neko_misc_dom_attr_range(int *first, int *last)
{
    *first = NEKO_ATTR_NodeList_length;
    *last = NEKO_ATTR_CSSStyleDeclaration_length;
}

/* ------------------------------------------------------------------------- */
/* dataset (data-* attributes proxy)                                         */
/* ------------------------------------------------------------------------- */

static char *neko_dataset_key_to_attr(const char *key)
{
    neko_dbuf_t b;
    size_t i;
    memset(&b, 0, sizeof(b));
    neko_dbuf_add(&b, "data-", 5);
    for (i = 0; key[i]; i++) {
        unsigned char c = (unsigned char)key[i];
        if (c >= 'A' && c <= 'Z') {
            char dash = '-';
            c = (unsigned char)(c - 'A' + 'a');
            neko_dbuf_add(&b, &dash, 1);
        }
        neko_dbuf_add(&b, &c, 1);
    }
    return neko_dbuf_take(&b, NULL);
}

static char *neko_dataset_attr_to_key(const char *attr, size_t len)
{
    neko_dbuf_t b;
    size_t i;
    int upper = 0;
    memset(&b, 0, sizeof(b));
    for (i = 5; i < len; i++) {
        unsigned char c = (unsigned char)attr[i];
        if (c == '-') {
            upper = 1;
            continue;
        }
        if (upper) {
            if (c >= 'a' && c <= 'z')
                c = (unsigned char)(c - 'a' + 'A');
            upper = 0;
        }
        neko_dbuf_add(&b, &c, 1);
    }
    return neko_dbuf_take(&b, NULL);
}

static lxb_dom_node_t *neko_dataset_target(JSContext *ctx, JSValueConst target)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = -1;
    void *op = neko_get_opaque(js, target, &iface);
    if (!op || iface < 0 || neko_iface_defs[iface].kind != NEKO_KIND_NODE)
        return NULL;
    return ((neko_node_wrap_t *)op)->node;
}

static JSValue neko_dataset_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    lxb_dom_node_t *node = neko_dataset_target(ctx, target);
    char *key, *attr;
    size_t len = 0;
    const char *v;
    JSValue r;
    if (!node || !neko_is_element(node) || !JS_IsString(prop)) {
        if (JS_IsSymbol(prop))
            return JS_UNDEFINED;
        if (!JS_IsString(prop)) {
            JSAtom atom = JS_ValueToAtom(ctx, prop);
            JSValue t = JS_GetProperty(ctx, target, atom);
            JS_FreeAtom(ctx, atom);
            return t;
        }
        return JS_UNDEFINED;
    }
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    attr = neko_dataset_key_to_attr(key);
    free(key);
    if (!attr)
        return JS_EXCEPTION;
    v = neko_dom_attr(node, attr, &len);
    if (!v) {
        free(attr);
        return JS_UNDEFINED;
    }
    r = JS_NewStringLen(ctx, v, len);
    free(attr);
    return r;
}

static JSValue neko_dataset_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue val = argc > 2 ? argv[2] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = neko_dataset_target(ctx, target);
    char *key, *attr, *s;
    size_t len = 0;
    if (!node || !neko_is_element(node) || !JS_IsString(prop))
        return JS_TRUE;
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    attr = neko_dataset_key_to_attr(key);
    free(key);
    if (!attr)
        return JS_EXCEPTION;
    s = neko_value_to_utf8(ctx, val, &len);
    if (!s) {
        free(attr);
        return JS_EXCEPTION;
    }
    neko_dom_set_attr(js, node, attr, s, len);
    free(s);
    free(attr);
    return JS_TRUE;
}

static JSValue neko_dataset_delete(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = neko_dataset_target(ctx, target);
    char *key, *attr;
    if (!node || !neko_is_element(node) || !JS_IsString(prop))
        return JS_TRUE;
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    attr = neko_dataset_key_to_attr(key);
    free(key);
    if (!attr)
        return JS_EXCEPTION;
    if (lxb_dom_element_has_attribute(lxb_dom_interface_element(node),
                                      (const lxb_char_t *)attr, strlen(attr))) {
        lxb_dom_element_remove_attribute(lxb_dom_interface_element(node),
                                         (const lxb_char_t *)attr, strlen(attr));
        neko_mutation_notify(js, node, 1, attr, NULL);
    }
    free(attr);
    return JS_TRUE;
}

static JSValue neko_dataset_own_keys(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    (void)this_val;
    lxb_dom_node_t *node = neko_dataset_target(ctx, target);
    JSValue arr = JS_NewArray(ctx);
    lxb_dom_attr_t *a;
    uint32_t n = 0;
    if (!node || !neko_is_element(node))
        return arr;
    a = lxb_dom_element_first_attribute(lxb_dom_interface_element(node));
    while (a) {
        size_t nl = 0;
        const lxb_char_t *an = lxb_dom_attr_local_name(a, &nl);
        if (an && nl > 5 && strncmp((const char *)an, "data-", 5) == 0) {
            char *key = neko_dataset_attr_to_key((const char *)an, nl);
            if (key) {
                JS_SetPropertyUint32(ctx, arr, n++, JS_NewString(ctx, key));
                free(key);
            }
        }
        a = lxb_dom_element_next_attribute(a);
    }
    return arr;
}

static JSValue neko_dataset_desc(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    lxb_dom_node_t *node = neko_dataset_target(ctx, target);
    char *key, *attr;
    size_t len = 0;
    const char *v;
    JSValue obj;
    if (!node || !neko_is_element(node) || !JS_IsString(prop))
        return JS_UNDEFINED;
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    attr = neko_dataset_key_to_attr(key);
    free(key);
    if (!attr)
        return JS_EXCEPTION;
    v = neko_dom_attr(node, attr, &len);
    free(attr);
    if (!v)
        return JS_UNDEFINED;
    obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "value", JS_NewStringLen(ctx, v, len));
    JS_SetPropertyStr(ctx, obj, "writable", JS_TRUE);
    JS_SetPropertyStr(ctx, obj, "enumerable", JS_TRUE);
    JS_SetPropertyStr(ctx, obj, "configurable", JS_TRUE);
    return obj;
}

static JSValue neko_dataset_has(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv){
    JSValueConst target = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue prop = argc > 1 ? argv[1] : JS_UNDEFINED;
    (void)this_val;
    lxb_dom_node_t *node = neko_dataset_target(ctx, target);
    char *key, *attr;
    int found;
    if (!node || !neko_is_element(node) || !JS_IsString(prop))
        return JS_FALSE;
    key = neko_value_to_utf8(ctx, prop, NULL);
    if (!key)
        return JS_EXCEPTION;
    attr = neko_dataset_key_to_attr(key);
    free(key);
    if (!attr)
        return JS_EXCEPTION;
    found = lxb_dom_element_has_attribute(lxb_dom_interface_element(node),
                                          (const lxb_char_t *)attr, strlen(attr)) != 0;
    free(attr);
    return JS_NewBool(ctx, found);
}

static JSValue neko_dataset_handler_get(neko_js_t *js)
{
    if (JS_IsUndefined(js->dataset_handler)) {
        js->dataset_handler = neko_make_proxy_handler(js, neko_dataset_get, neko_dataset_set,
            neko_dataset_delete, neko_dataset_own_keys, neko_dataset_desc, neko_dataset_has);
        neko_protect(js, js->dataset_handler);
    }
    return js->dataset_handler;
}

JSValue neko_dataset_get_proxy(neko_js_t *js, JSValueConst element_obj)
{
    return neko_new_proxy(js, element_obj, neko_dataset_handler_get(js));
}
