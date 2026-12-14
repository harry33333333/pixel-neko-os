/* DOM, window, event, fetch/XHR, location and localStorage bindings. */
#include "js_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================================================================== */
/* helpers                                                             */
/* ================================================================== */

static const char* arg_cstr(bjs_runtime_t* rt, int argc, jval_t* argv, int idx, const char* def) {
    if (idx < 0 || idx >= argc) return def;
    jstr_t* s = js_tostr(rt, argv[idx]);
    return s ? s->data : def;
}

static double arg_num(bjs_runtime_t* rt, int argc, jval_t* argv, int idx, double def) {
    if (idx < 0 || idx >= argc) return def;
    return js_tonum(rt, argv[idx]);
}

static bnode_t* host_node(jval_t v) {
    if (v.tag != JV_OBJECT || !v.u.obj || !v.u.obj->is_host) return NULL;
    return v.u.obj->node;
}

static bnode_t* require_node(bjs_runtime_t* rt, jval_t v) {
    bnode_t* n = host_node(v);
    if (!n) { js_throw(rt, "TypeError: not a DOM node"); return NULL; }
    return n;
}

static void copy_utf8_trunc(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (((unsigned char)src[n]) & 0xC0) == 0x80) --n;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* ================================================================== */
/* node wrappers                                                       */
/* ================================================================== */

jval_t js_wrap_node(bjs_runtime_t* rt, bnode_t* node) {
    if (!rt || !node) return js_null();
    for (jswrap_t* w = rt->wrappers; w; w = w->next) {
        if (w->node == node) return w->val;
    }
    jval_t v = js_host_obj(rt, JHOST_ELEMENT, node->type == BNODE_TEXT ? "Text" : "HTMLElement");
    if (v.tag != JV_OBJECT) return js_null();
    v.u.obj->node = node;
    jswrap_t* w = (jswrap_t*)js_alloc(rt, sizeof(jswrap_t));
    if (w) {
        w->node = node;
        w->val = v;
        w->next = rt->wrappers;
        rt->wrappers = w;
    }
    return v;
}

jval_t js_make_style(bjs_runtime_t* rt, bnode_t* node) {
    jval_t v = js_host_obj(rt, JHOST_STYLE, "CSSStyleDeclaration");
    if (v.tag == JV_OBJECT) v.u.obj->node = node;
    return v;
}

jval_t js_make_classlist(bjs_runtime_t* rt, bnode_t* node) {
    jval_t v = js_host_obj(rt, JHOST_CLASSLIST, "DOMTokenList");
    if (v.tag == JV_OBJECT) v.u.obj->node = node;
    return v;
}

jval_t js_make_document(bjs_runtime_t* rt) {
    jval_t v = js_host_obj(rt, JHOST_DOCUMENT, "HTMLDocument");
    return v;
}

jval_t js_make_location(bjs_runtime_t* rt) {
    jval_t v = js_host_obj(rt, JHOST_LOCATION, "Location");
    return v;
}

jval_t js_make_storage(bjs_runtime_t* rt) {
    jval_t v = js_host_obj(rt, JHOST_STORAGE, "Storage");
    return v;
}

jval_t js_make_window(bjs_runtime_t* rt) {
    jval_t v = js_host_obj(rt, JHOST_WINDOW, "Window");
    if (v.tag == JV_OBJECT) rt->window_val = v;
    return v;
}

jval_t js_make_console(bjs_runtime_t* rt) {
    jval_t v = js_host_obj(rt, JHOST_CONSOLE, "Console");
    return v;
}

/* ================================================================== */
/* element / document methods                                          */
/* ================================================================== */

static jval_t m_el_getAttribute(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = require_node(rt, thisv);
    if (!n) return js_undef();
    const char* name = arg_cstr(rt, argc, argv, 0, "");
    const char* v = bdom_get_attr(n, name);
    return v ? js_str(rt, v) : js_null();
}

static jval_t m_el_setAttribute(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = require_node(rt, thisv);
    if (!n) return js_undef();
    const char* name = arg_cstr(rt, argc, argv, 0, "");
    const char* val = arg_cstr(rt, argc, argv, 1, "");
    bengine_set_attr(n, name, val);
    rt->dom_dirty = 1;
    return js_undef();
}

static jval_t m_el_removeAttribute(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = require_node(rt, thisv);
    if (!n) return js_undef();
    bengine_remove_attr(n, arg_cstr(rt, argc, argv, 0, ""));
    rt->dom_dirty = 1;
    return js_undef();
}

static jval_t m_el_hasAttribute(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = require_node(rt, thisv);
    if (!n) return js_bool(0);
    return js_bool(bengine_has_attr(n, arg_cstr(rt, argc, argv, 0, "")));
}

static void add_listener(bjs_runtime_t* rt, bnode_t* node, const char* type, jval_t fn) {
    if (!js_is_callable(fn) || !type) return;
    jslistener_t* l = (jslistener_t*)js_alloc(rt, sizeof(jslistener_t));
    if (!l) return;
    l->node = node;
    copy_utf8_trunc(l->type, sizeof(l->type), type);
    l->fn = fn;
    l->next = rt->listeners;
    rt->listeners = l;
}

static void remove_listener(bjs_runtime_t* rt, bnode_t* node, const char* type, jval_t fn) {
    jslistener_t* prev = NULL;
    for (jslistener_t* l = rt->listeners; l; prev = l, l = l->next) {
        if (l->node == node && strcmp(l->type, type) == 0 && l->fn.u.fn == fn.u.fn) {
            if (prev) prev->next = l->next;
            else rt->listeners = l->next;
            return;
        }
    }
}

static jval_t m_addEventListener(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (argc < 2) return js_undef();
    bnode_t* node = NULL;
    if (thisv.tag == JV_OBJECT && thisv.u.obj && thisv.u.obj->is_host) {
        if (thisv.u.obj->host_kind == JHOST_ELEMENT) node = thisv.u.obj->node;
        else if (thisv.u.obj->host_kind == JHOST_WINDOW) node = (bnode_t*)1;
        else node = NULL; /* document */
    }
    add_listener(rt, node, arg_cstr(rt, argc, argv, 0, ""), argv[1]);
    return js_undef();
}

static jval_t m_removeEventListener(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (argc < 2) return js_undef();
    bnode_t* node = NULL;
    if (thisv.tag == JV_OBJECT && thisv.u.obj && thisv.u.obj->is_host) {
        if (thisv.u.obj->host_kind == JHOST_ELEMENT) node = thisv.u.obj->node;
        else if (thisv.u.obj->host_kind == JHOST_WINDOW) node = (bnode_t*)1;
    }
    remove_listener(rt, node, arg_cstr(rt, argc, argv, 0, ""), argv[1]);
    return js_undef();
}

static jval_t m_el_querySelector(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = require_node(rt, thisv);
    if (!n) return js_null();
    bnode_t* r = bengine_query_selector(n, arg_cstr(rt, argc, argv, 0, ""));
    return r ? js_wrap_node(rt, r) : js_null();
}

static jval_t m_queryAll(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jval_t arr = js_array(rt);
    bnode_t* root = host_node(thisv);
    if (!root) return arr;
    const char* sel = arg_cstr(rt, argc, argv, 0, "");
    bnode_t* nodes[128];
    int n = bengine_query_selector_all(root, sel, nodes, 128);
    for (int i = 0; i < n; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "%d", i);
        js_set_prop_vals(rt, arr, key, js_wrap_node(rt, nodes[i]));
    }
    return arr;
}

static jval_t m_appendChild(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* parent = require_node(rt, thisv);
    if (!parent || argc < 1) return js_undef();
    bnode_t* child = host_node(argv[0]);
    if (!child) { js_throw(rt, "TypeError: appendChild expects a node"); return js_undef(); }
    bengine_append_child(parent, child);
    rt->dom_dirty = 1;
    return argv[0];
}

static jval_t m_removeChild(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* parent = require_node(rt, thisv);
    if (!parent || argc < 1) return js_undef();
    bnode_t* child = host_node(argv[0]);
    if (child) bengine_remove_child(parent, child);
    rt->dom_dirty = 1;
    return argc > 0 ? argv[0] : js_undef();
}

static jval_t m_insertBefore(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* parent = require_node(rt, thisv);
    if (!parent || argc < 1) return js_undef();
    bnode_t* child = host_node(argv[0]);
    bnode_t* ref = argc > 1 ? host_node(argv[1]) : NULL;
    if (child) bengine_insert_before(parent, child, ref);
    rt->dom_dirty = 1;
    return argv[0];
}

static jval_t m_focus(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    bnode_t* n = require_node(rt, thisv);
    if (n && n->doc) bengine_focus_node((bengine_doc_t*)n->doc, n);
    rt->dom_dirty = 1;
    return js_undef();
}

static jval_t m_blur(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    (void)thisv;
    if (rt->doc) bengine_blur((bengine_doc_t*)rt->doc);
    rt->dom_dirty = 1;
    return js_undef();
}

static jval_t m_el_click(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    bnode_t* n = host_node(thisv);
    if (n) { js_dom_dispatch(rt, n, "click"); rt->dom_dirty = 1; }
    return js_undef();
}

static jval_t m_el_contains(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = require_node(rt, thisv);
    bnode_t* other = argc > 0 ? host_node(argv[0]) : NULL;
    if (!n || !other) return js_bool(0);
    for (bnode_t* p = other; p; p = p->parent) if (p == n) return js_bool(1);
    return js_bool(0);
}

static jval_t m_el_remove(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    bnode_t* n = host_node(thisv);
    if (n && n->parent) bengine_remove_child(n->parent, n);
    rt->dom_dirty = 1;
    return js_undef();
}

/* classList */
static jval_t m_cl_add(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = thisv.u.obj ? thisv.u.obj->node : NULL;
    if (n) { bengine_add_class(n, arg_cstr(rt, argc, argv, 0, "")); rt->dom_dirty = 1; }
    return js_undef();
}
static jval_t m_cl_remove(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = thisv.u.obj ? thisv.u.obj->node : NULL;
    if (n) { bengine_remove_class(n, arg_cstr(rt, argc, argv, 0, "")); rt->dom_dirty = 1; }
    return js_undef();
}
static jval_t m_cl_toggle(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = thisv.u.obj ? thisv.u.obj->node : NULL;
    if (!n) return js_undef();
    int force = -1;
    if (argc > 1) force = js_truthy(argv[1]) ? 1 : 0;
    int r = bengine_toggle_class(n, arg_cstr(rt, argc, argv, 0, ""), force);
    rt->dom_dirty = 1;
    return js_bool(r);
}
static jval_t m_cl_contains(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = thisv.u.obj ? thisv.u.obj->node : NULL;
    if (!n) return js_bool(0);
    return js_bool(bengine_has_class(n, arg_cstr(rt, argc, argv, 0, "")));
}

/* document */
static jval_t m_doc_getElementById(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (!rt->doc) return js_null();
    bnode_t* n = bengine_get_element_by_id(bengine_document_node((bengine_doc_t*)rt->doc),
                                           arg_cstr(rt, argc, argv, 0, ""));
    return n ? js_wrap_node(rt, n) : js_null();
}

static jval_t m_doc_querySelector(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (!rt->doc) return js_null();
    bnode_t* root = bengine_document_node((bengine_doc_t*)rt->doc);
    bnode_t* n = bengine_query_selector(root, arg_cstr(rt, argc, argv, 0, ""));
    return n ? js_wrap_node(rt, n) : js_null();
}

static jval_t m_doc_querySelectorAll(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    jval_t arr = js_array(rt);
    if (!rt->doc) return arr;
    bnode_t* root = bengine_document_node((bengine_doc_t*)rt->doc);
    bnode_t* nodes[128];
    int n = bengine_query_selector_all(root, arg_cstr(rt, argc, argv, 0, ""), nodes, 128);
    for (int i = 0; i < n; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "%d", i);
        js_set_prop_vals(rt, arr, key, js_wrap_node(rt, nodes[i]));
    }
    return arr;
}

static jval_t m_doc_createElement(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (!rt->doc) return js_null();
    bnode_t* n = bengine_create_element((bengine_doc_t*)rt->doc, arg_cstr(rt, argc, argv, 0, "div"));
    if (!n) return js_null();
    rt->dom_dirty = 1;
    return js_wrap_node(rt, n);
}

static jval_t m_doc_createTextNode(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (!rt->doc) return js_null();
    bnode_t* n = bengine_create_text_node((bengine_doc_t*)rt->doc, arg_cstr(rt, argc, argv, 0, ""));
    if (!n) return js_null();
    rt->dom_dirty = 1;
    return js_wrap_node(rt, n);
}

static jval_t m_doc_getElementsByTagName(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    jval_t arr = js_array(rt);
    if (!rt->doc) return arr;
    const char* tag = arg_cstr(rt, argc, argv, 0, "");
    char sel[96];
    snprintf(sel, sizeof(sel), "%s", tag[0] ? tag : "*");
    bnode_t* nodes[128];
    int n = bengine_query_selector_all(bengine_document_node((bengine_doc_t*)rt->doc), sel, nodes, 128);
    for (int i = 0; i < n; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "%d", i);
        js_set_prop_vals(rt, arr, key, js_wrap_node(rt, nodes[i]));
    }
    return arr;
}

static jval_t m_doc_getElementsByClassName(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jval_t arr = js_array(rt);
    if (!rt->doc) return arr;
    const char* cls = arg_cstr(rt, argc, argv, 0, "");
    char sel[128];
    snprintf(sel, sizeof(sel), ".%s", cls);
    bnode_t* nodes[128];
    int n = bengine_query_selector_all(bengine_document_node((bengine_doc_t*)rt->doc), sel, nodes, 128);
    for (int i = 0; i < n; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "%d", i);
        js_set_prop_vals(rt, arr, key, js_wrap_node(rt, nodes[i]));
    }
    (void)thisv;
    return arr;
}

/* style methods */
static jval_t m_style_setProperty(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = thisv.u.obj ? thisv.u.obj->node : NULL;
    if (!n) return js_undef();
    bengine_set_style_property(n, arg_cstr(rt, argc, argv, 0, ""), arg_cstr(rt, argc, argv, 1, ""));
    rt->dom_dirty = 1;
    return js_undef();
}
static jval_t m_style_removeProperty(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    bnode_t* n = thisv.u.obj ? thisv.u.obj->node : NULL;
    if (!n) return js_undef();
    bengine_set_style_property(n, arg_cstr(rt, argc, argv, 0, ""), "");
    rt->dom_dirty = 1;
    return js_undef();
}

/* console */
static jval_t m_console_log(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    char buf[800];
    size_t len = 0;
    buf[0] = 0;
    for (int i = 0; i < argc && len + 8 < sizeof(buf); ++i) {
        if (i > 0 && len + 2 < sizeof(buf)) { buf[len++] = ' '; buf[len] = 0; }
        jstr_t* s = js_tostr(rt, argv[i]);
        size_t room = sizeof(buf) - 1 - len;
        size_t n = s->len < room ? s->len : room;
        memcpy(buf + len, s->data, n);
        len += n;
        buf[len] = 0;
    }
    if (rt->host.log) rt->host.log(rt->host.user, buf);
    return js_undef();
}

/* location */
static void url_split(const char* url, char* scheme, size_t scap, char* host, size_t hcap,
                      char* path, size_t pcap, char* search, size_t qcap, char* hash, size_t fcap) {
    if (scheme && scap) scheme[0] = 0;
    if (host && hcap) host[0] = 0;
    if (path && pcap) path[0] = 0;
    if (search && qcap) search[0] = 0;
    if (hash && fcap) hash[0] = 0;
    if (!url) return;
    const char* p = url;
    const char* colon = strchr(p, ':');
    if (colon && colon[1] == '/' && colon[2] == '/') {
        size_t n = (size_t)(colon - p) + 1;
        if (scheme && scap) { if (n >= scap) n = scap - 1; memcpy(scheme, p, n); scheme[n] = 0; }
        p = colon + 3;
        const char* hs = p;
        while (*p && *p != '/' && *p != '?' && *p != '#') ++p;
        if (host && hcap) { size_t n2 = (size_t)(p - hs); if (n2 >= hcap) n2 = hcap - 1; memcpy(host, hs, n2); host[n2] = 0; }
    }
    const char* ps = p;
    while (*p && *p != '?' && *p != '#') ++p;
    if (path && pcap) { size_t n = (size_t)(p - ps); if (n >= pcap) n = pcap - 1; memcpy(path, ps, n); path[n] = 0; }
    if (*p == '?') {
        const char* qs = p;
        while (*p && *p != '#') ++p;
        if (search && qcap) { size_t n = (size_t)(p - qs); if (n >= qcap) n = qcap - 1; memcpy(search, qs, n); search[n] = 0; }
    }
    if (*p == '#') {
        if (hash && fcap) copy_utf8_trunc(hash, fcap, p);
    }
}

static void js_navigate(bjs_runtime_t* rt, const char* url) {
    char abs[BENGINE_URL_MAX];
    if (bdom_resolve_url(rt->page_url, url, abs, sizeof(abs)) != 0) copy_utf8_trunc(abs, sizeof(abs), url);
    copy_utf8_trunc(rt->page_url, sizeof(rt->page_url), abs);
    if (rt->host.navigate) rt->host.navigate(rt->host.user, abs);
    rt->dom_dirty = 1;
}

static jval_t m_loc_assign(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    js_navigate(rt, arg_cstr(rt, argc, argv, 0, ""));
    return js_undef();
}
static jval_t m_loc_reload(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv; (void)argc; (void)argv;
    if (rt->host.navigate) rt->host.navigate(rt->host.user, rt->page_url);
    return js_undef();
}

/* localStorage */
static jskv_t* storage_find(bjs_runtime_t* rt, const char* key) {
    for (jskv_t* kv = rt->storage; kv; kv = kv->next) if (strcmp(kv->key, key) == 0) return kv;
    return NULL;
}

static void storage_origin(bjs_runtime_t* rt, char* out, size_t cap) {
    char scheme[16], host[160], path[1], search[1], hash[1];
    url_split(rt->page_url, scheme, sizeof(scheme), host, sizeof(host), path, sizeof(path), search, sizeof(search), hash, sizeof(hash));
    if (scheme[0] && host[0]) snprintf(out, cap, "%s//%s", scheme, host);
    else copy_utf8_trunc(out, cap, "null");
}

static void storage_remove_key(bjs_runtime_t* rt, const char* key) {
    jskv_t* prev = NULL;
    for (jskv_t* kv = rt->storage; kv; prev = kv, kv = kv->next) {
        if (strcmp(kv->key, key) == 0) {
            if (prev) prev->next = kv->next;
            else rt->storage = kv->next;
            return;
        }
    }
}

static jval_t storage_get_val(bjs_runtime_t* rt, const char* key) {
    jskv_t* kv = storage_find(rt, key);
    if (kv) return js_str(rt, kv->value);
    if (rt->host.storage_get) {
        char origin[200], buf[1024];
        storage_origin(rt, origin, sizeof(origin));
        buf[0] = 0;
        if (rt->host.storage_get(rt->host.user, origin, key, buf, sizeof(buf))) {
            buf[sizeof(buf) - 1] = 0;
            jskv_t* nv = (jskv_t*)js_alloc(rt, sizeof(jskv_t));
            char* k = (char*)js_alloc(rt, strlen(key) + 1);
            char* v = (char*)js_alloc(rt, strlen(buf) + 1);
            if (nv && k && v) {
                strcpy(k, key); strcpy(v, buf);
                nv->key = k; nv->value = v;
                nv->next = rt->storage;
                rt->storage = nv;
            }
            return js_str(rt, buf);
        }
    }
    return js_null();
}

static void storage_set_val(bjs_runtime_t* rt, const char* key, const char* val) {
    if (!val) val = "";
    if (!val[0]) {
        storage_remove_key(rt, key);
        if (rt->host.storage_set) {
            char origin[200];
            storage_origin(rt, origin, sizeof(origin));
            rt->host.storage_set(rt->host.user, origin, key, "");
        }
        return;
    }
    jskv_t* kv = storage_find(rt, key);
    if (!kv) {
        kv = (jskv_t*)js_alloc(rt, sizeof(jskv_t));
        char* k = (char*)js_alloc(rt, strlen(key) + 1);
        if (!kv || !k) return;
        strcpy(k, key);
        kv->key = k;
        kv->value = NULL;
        kv->next = rt->storage;
        rt->storage = kv;
    }
    char* v = (char*)js_alloc(rt, strlen(val) + 1);
    if (!v) return;
    strcpy(v, val);
    kv->value = v;
    if (rt->host.storage_set) {
        char origin[200];
        storage_origin(rt, origin, sizeof(origin));
        rt->host.storage_set(rt->host.user, origin, key, val);
    }
}

static jval_t m_storage_getItem(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    return storage_get_val(rt, arg_cstr(rt, argc, argv, 0, ""));
}
static jval_t m_storage_setItem(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    storage_set_val(rt, arg_cstr(rt, argc, argv, 0, ""), arg_cstr(rt, argc, argv, 1, ""));
    return js_undef();
}
static jval_t m_storage_removeItem(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    storage_set_val(rt, arg_cstr(rt, argc, argv, 0, ""), "");
    return js_undef();
}
static jval_t m_storage_clear(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv; (void)argc; (void)argv;
    jskv_t* kv = rt->storage;
    while (kv) {
        jskv_t* next = kv->next;
        if (rt->host.storage_set) {
            char origin[200];
            storage_origin(rt, origin, sizeof(origin));
            rt->host.storage_set(rt->host.user, origin, kv->key, "");
        }
        kv = next;
    }
    rt->storage = NULL;
    return js_undef();
}

/* event methods */
typedef struct jsevent_state {
    int prevented;
    int stopped;
} jsevent_state_t;

static jval_t m_event_preventDefault(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)rt; (void)argc; (void)argv;
    if (thisv.tag == JV_OBJECT && thisv.u.obj && thisv.u.obj->extra)
        ((jsevent_state_t*)thisv.u.obj->extra)->prevented = 1;
    return js_undef();
}
static jval_t m_event_stopPropagation(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)rt; (void)argc; (void)argv;
    if (thisv.tag == JV_OBJECT && thisv.u.obj && thisv.u.obj->extra)
        ((jsevent_state_t*)thisv.u.obj->extra)->stopped = 1;
    return js_undef();
}

/* response / thenable */
static jval_t m_resp_text(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    jval_t t = js_get_prop_vals(rt, thisv, "responseText");
    if (t.tag != JV_STRING) return js_str(rt, t.tag == JV_UNDEFINED ? "undefined" : "");
    return t;
}
static jval_t m_resp_json(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    jval_t t = js_get_prop_vals(rt, thisv, "responseText");
    return js_json_parse(rt, t.tag == JV_STRING ? t.u.str->data : "");
}
static jval_t m_resp_then(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (argc > 0 && js_is_callable(argv[0])) {
        jval_t args[1];
        args[0] = thisv;
        js_call(rt, argv[0], js_undef(), 1, args);
    }
    return thisv;
}
static jval_t m_resp_catch(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)rt; (void)argc; (void)argv;
    return thisv;
}

jval_t js_dom_fetch_native(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    jval_t resp = js_host_obj(rt, JHOST_RESPONSE, "Response");
    if (resp.tag != JV_OBJECT) return js_null();
    js_define_prop(rt, resp.u.obj, "ok", js_bool(0));
    js_define_prop(rt, resp.u.obj, "status", js_num(0));
    js_define_prop(rt, resp.u.obj, "responseText", js_str(rt, ""));
    if (argc < 1) return resp;
    const char* url_in = arg_cstr(rt, argc, argv, 0, "");
    char abs[BENGINE_URL_MAX];
    if (bdom_resolve_url(rt->page_url, url_in, abs, sizeof(abs)) != 0) copy_utf8_trunc(abs, sizeof(abs), url_in);
    const char* method = "GET";
    const char* body = NULL;
    size_t body_len = 0;
    if (argc > 1 && argv[1].tag == JV_OBJECT) {
        jval_t m = js_get_prop_vals(rt, argv[1], "method");
        if (m.tag == JV_STRING) method = js_tostr(rt, m)->data;
        jval_t b = js_get_prop_vals(rt, argv[1], "body");
        if (b.tag == JV_STRING) { body = js_tostr(rt, b)->data; body_len = strlen(body); }
    }
    if (!rt->host.fetch) {
        js_define_prop(rt, resp.u.obj, "ok", js_bool(0));
        js_define_prop(rt, resp.u.obj, "status", js_num(0));
        return resp;
    }
    char* out_body = NULL;
    size_t out_len = 0;
    int status = 0;
    int rc = rt->host.fetch(rt->host.user, method, abs, body, body_len, &out_body, &out_len, &status);
    if (rc == 0) {
        if (!out_body) { out_body = (char*)malloc(1); out_len = 0; if (out_body) out_body[0] = 0; }
        jval_t text = js_str_len(rt, out_body ? out_body : "", out_len);
        js_define_prop(rt, resp.u.obj, "responseText", text);
        js_define_prop(rt, resp.u.obj, "status", js_num((double)status));
        js_define_prop(rt, resp.u.obj, "ok", js_bool(status >= 200 && status < 300));
        free(out_body);
    }
    return resp;
}

/* XMLHttpRequest */
jval_t js_dom_xhr_ctor(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv; (void)argc; (void)argv;
    jval_t x = js_host_obj(rt, JHOST_XHR, "XMLHttpRequest");
    if (x.tag == JV_OBJECT) {
        js_define_prop(rt, x.u.obj, "readyState", js_num(0));
        js_define_prop(rt, x.u.obj, "status", js_num(0));
        js_define_prop(rt, x.u.obj, "responseText", js_str(rt, ""));
    }
    return x;
}

static jval_t m_xhr_open(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)rt;
    if (thisv.tag != JV_OBJECT) return js_undef();
    char abs[BENGINE_URL_MAX];
    const char* u = arg_cstr(rt, argc, argv, 1, "");
    if (bdom_resolve_url(rt->page_url, u, abs, sizeof(abs)) != 0) copy_utf8_trunc(abs, sizeof(abs), u);
    js_define_prop(rt, thisv.u.obj, "_method", js_str(rt, argc > 0 ? arg_cstr(rt, argc, argv, 0, "GET") : "GET"));
    js_define_prop(rt, thisv.u.obj, "_url", js_str(rt, abs));
    js_define_prop(rt, thisv.u.obj, "readyState", js_num(1));
    return js_undef();
}

static jval_t m_xhr_send(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (thisv.tag != JV_OBJECT) return js_undef();
    jval_t mu = js_get_prop_vals(rt, thisv, "_method");
    jval_t uu = js_get_prop_vals(rt, thisv, "_url");
    const char* method = mu.tag == JV_STRING ? mu.u.str->data : "GET";
    const char* url = uu.tag == JV_STRING ? uu.u.str->data : "";
    const char* body = (argc > 0 && argv[0].tag == JV_STRING) ? argv[0].u.str->data : NULL;
    size_t blen = body ? strlen(body) : 0;
    int status = 0;
    char* out_body = NULL;
    size_t out_len = 0;
    int ok = 0;
    if (rt->host.fetch) {
        ok = rt->host.fetch(rt->host.user, method, url, body, blen, &out_body, &out_len, &status) == 0;
    }
    js_define_prop(rt, thisv.u.obj, "status", js_num(ok ? (double)status : 0.0));
    js_define_prop(rt, thisv.u.obj, "responseText", ok ? js_str_len(rt, out_body ? out_body : "", out_len) : js_str(rt, ""));
    js_define_prop(rt, thisv.u.obj, "readyState", js_num(4));
    free(out_body);
    jval_t h = js_get_prop_vals(rt, thisv, "onreadystatechange");
    if (js_is_callable(h)) { jval_t args[1]; args[0] = thisv; js_call(rt, h, thisv, 1, args); }
    h = js_get_prop_vals(rt, thisv, ok ? "onload" : "onerror");
    if (js_is_callable(h)) { jval_t args[1]; args[0] = thisv; js_call(rt, h, thisv, 1, args); }
    rt->dom_dirty = 1;
    return js_undef();
}

static jval_t m_xhr_noop(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)rt; (void)thisv; (void)argc; (void)argv;
    return js_undef();
}
static jval_t m_xhr_getHeader(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)rt; (void)thisv; (void)argc; (void)argv;
    return js_null();
}

/* ================================================================== */
/* native method table dispatch for host objects                       */
/* ================================================================== */

#define METHOD(key, name, fn) if (strcmp(key, name) == 0) { *out = js_native(rt, fn, name); return 1; }

static const char* camel_to_kebab(const char* key, char* buf, size_t cap) {
    size_t o = 0;
    for (const char* p = key; *p && o + 2 < cap; ++p) {
        if (*p >= 'A' && *p <= 'Z') {
            if (o > 0) buf[o++] = '-';
            buf[o++] = (char)(*p + 32);
        } else buf[o++] = *p;
    }
    buf[o] = 0;
    return buf;
}

int js_dom_get_prop(bjs_runtime_t* rt, jobj_t* obj, const char* key, jval_t* out) {
    if (!rt || !obj || !key) return 0;
    switch (obj->host_kind) {
        case JHOST_WINDOW: {
            jval_t g;
            if (js_get_global(rt, key, &g)) { *out = g; return 1; }
            METHOD(key, "addEventListener", m_addEventListener);
            METHOD(key, "removeEventListener", m_removeEventListener);
            if (strcmp(key, "innerWidth") == 0) { *out = js_num(1024); return 1; }
            if (strcmp(key, "innerHeight") == 0) { *out = js_num(768); return 1; }
            if (strcmp(key, "location") == 0) { return js_get_global(rt, "location", out) ? 1 : 0; }
            return 0;
        }
        case JHOST_DOCUMENT: {
            bnode_t* body = rt->doc ? bengine_body_node((bengine_doc_t*)rt->doc) : NULL;
            if (strcmp(key, "body") == 0) { *out = body ? js_wrap_node(rt, body) : js_null(); return 1; }
            if (strcmp(key, "head") == 0) { bnode_t* h = rt->doc ? bengine_head_node((bengine_doc_t*)rt->doc) : NULL; *out = h ? js_wrap_node(rt, h) : js_null(); return 1; }
            if (strcmp(key, "documentElement") == 0) { bnode_t* h = rt->doc ? bengine_html_node((bengine_doc_t*)rt->doc) : NULL; *out = h ? js_wrap_node(rt, h) : js_null(); return 1; }
            if (strcmp(key, "title") == 0) { *out = js_str(rt, rt->doc ? bengine_title((bengine_doc_t*)rt->doc) : ""); return 1; }
            if (strcmp(key, "URL") == 0 || strcmp(key, "documentURI") == 0) { *out = js_str(rt, rt->page_url); return 1; }
            if (strcmp(key, "readyState") == 0) { *out = js_str(rt, "complete"); return 1; }
            if (strcmp(key, "cookie") == 0) { *out = js_str(rt, ""); return 1; }
            METHOD(key, "getElementById", m_doc_getElementById);
            METHOD(key, "querySelector", m_doc_querySelector);
            METHOD(key, "querySelectorAll", m_doc_querySelectorAll);
            METHOD(key, "createElement", m_doc_createElement);
            METHOD(key, "createTextNode", m_doc_createTextNode);
            METHOD(key, "getElementsByTagName", m_doc_getElementsByTagName);
            METHOD(key, "getElementsByClassName", m_doc_getElementsByClassName);
            METHOD(key, "addEventListener", m_addEventListener);
            METHOD(key, "removeEventListener", m_removeEventListener);
            return 0;
        }
        case JHOST_LOCATION: {
            char scheme[16], host[160], path[512], search[384], hash[256];
            url_split(rt->page_url, scheme, sizeof(scheme), host, sizeof(host), path, sizeof(path), search, sizeof(search), hash, sizeof(hash));
            if (strcmp(key, "href") == 0) { *out = js_str(rt, rt->page_url); return 1; }
            if (strcmp(key, "protocol") == 0) { *out = js_str(rt, scheme); return 1; }
            if (strcmp(key, "host") == 0 || strcmp(key, "hostname") == 0) { *out = js_str(rt, host); return 1; }
            if (strcmp(key, "pathname") == 0) { *out = js_str(rt, path[0] ? path : "/"); return 1; }
            if (strcmp(key, "search") == 0) { *out = js_str(rt, search); return 1; }
            if (strcmp(key, "hash") == 0) { *out = js_str(rt, hash); return 1; }
            if (strcmp(key, "origin") == 0) { char o[200]; storage_origin(rt, o, sizeof(o)); *out = js_str(rt, o); return 1; }
            METHOD(key, "assign", m_loc_assign);
            METHOD(key, "replace", m_loc_assign);
            METHOD(key, "reload", m_loc_reload);
            return 0;
        }
        case JHOST_STORAGE: {
            METHOD(key, "getItem", m_storage_getItem);
            METHOD(key, "setItem", m_storage_setItem);
            METHOD(key, "removeItem", m_storage_removeItem);
            METHOD(key, "clear", m_storage_clear);
            if (strcmp(key, "length") == 0) {
                int n = 0; for (jskv_t* kv = rt->storage; kv; kv = kv->next) n++;
                *out = js_num((double)n); return 1;
            }
            *out = storage_get_val(rt, key);
            return 1;
        }
        case JHOST_CONSOLE: {
            if (strcmp(key, "log") == 0 || strcmp(key, "info") == 0 || strcmp(key, "warn") == 0 || strcmp(key, "error") == 0) {
                *out = js_native(rt, m_console_log, "log");
                return 1;
            }
            return 0;
        }
        case JHOST_ELEMENT: {
            bnode_t* n = obj->node;
            if (!n) return 0;
            if (strcmp(key, "innerHTML") == 0) {
                char* s = bengine_get_inner_html(n);
                *out = js_str(rt, s ? s : "");
                bengine_free_string(s);
                return 1;
            }
            if (strcmp(key, "outerHTML") == 0) {
                char* s = bengine_get_outer_html(n);
                *out = js_str(rt, s ? s : "");
                bengine_free_string(s);
                return 1;
            }
            if (strcmp(key, "textContent") == 0 || strcmp(key, "innerText") == 0) {
                char* s = bengine_get_text_content(n);
                *out = js_str(rt, s ? s : "");
                bengine_free_string(s);
                return 1;
            }
            if (strcmp(key, "nodeValue") == 0) {
                if (n->type == BNODE_TEXT) *out = js_str(rt, n->text ? n->text : "");
                else *out = js_null();
                return 1;
            }
            if (strcmp(key, "value") == 0) { *out = js_str(rt, bengine_get_value(n)); return 1; }
            if (strcmp(key, "checked") == 0) { *out = js_bool(bengine_get_checked(n)); return 1; }
            if (strcmp(key, "id") == 0) { const char* v = bengine_get_attr(n, "id"); *out = js_str(rt, v ? v : ""); return 1; }
            if (strcmp(key, "className") == 0) { const char* v = bengine_get_attr(n, "class"); *out = js_str(rt, v ? v : ""); return 1; }
            if (strcmp(key, "tagName") == 0 || strcmp(key, "nodeName") == 0) {
                char buf[48];
                const char* t = bengine_tag_name(n);
                size_t tn = strlen(t);
                if (tn > 40) tn = 40;
                for (size_t i = 0; i < tn; ++i) buf[i] = (t[i] >= 'a' && t[i] <= 'z') ? (char)(t[i] - 32) : t[i];
                buf[tn] = 0;
                if (n->type == BNODE_TEXT) *out = js_str(rt, "#text");
                else *out = js_str(rt, buf);
                return 1;
            }
            if (strcmp(key, "style") == 0) { *out = js_make_style(rt, n); return 1; }
            if (strcmp(key, "classList") == 0) { *out = js_make_classlist(rt, n); return 1; }
            if (strcmp(key, "children") == 0) {
                jval_t arr = js_array(rt);
                int i = 0;
                for (bnode_t* c = n->first_child; c; c = c->next) {
                    if (c->type != BNODE_ELEMENT) continue;
                    char k[16]; snprintf(k, sizeof(k), "%d", i++);
                    js_set_prop_vals(rt, arr, k, js_wrap_node(rt, c));
                }
                *out = arr;
                return 1;
            }
            if (strcmp(key, "childNodes") == 0 || strcmp(key, "childElementCount") == 0) {
                if (strcmp(key, "childElementCount") == 0) {
                    int i = 0; for (bnode_t* c = n->first_child; c; c = c->next) if (c->type == BNODE_ELEMENT) i++;
                    *out = js_num((double)i); return 1;
                }
                jval_t arr = js_array(rt);
                int i = 0;
                for (bnode_t* c = n->first_child; c; c = c->next) {
                    char k[16]; snprintf(k, sizeof(k), "%d", i++);
                    js_set_prop_vals(rt, arr, k, js_wrap_node(rt, c));
                }
                *out = arr;
                return 1;
            }
            if (strcmp(key, "parentNode") == 0) {
                bnode_t* p = n->parent;
                if (!p) *out = js_null();
                else if (p->type == BNODE_DOCUMENT) { jval_t d; *out = js_get_global(rt, "document", &d) ? d : js_null(); }
                else *out = js_wrap_node(rt, p);
                return 1;
            }
            if (strcmp(key, "parentElement") == 0) {
                bnode_t* p = n->parent;
                *out = (p && p->type == BNODE_ELEMENT) ? js_wrap_node(rt, p) : js_null();
                return 1;
            }
            if (strcmp(key, "firstChild") == 0) { *out = n->first_child ? js_wrap_node(rt, n->first_child) : js_null(); return 1; }
            if (strcmp(key, "lastChild") == 0) { *out = n->last_child ? js_wrap_node(rt, n->last_child) : js_null(); return 1; }
            if (strcmp(key, "nextSibling") == 0) { *out = n->next ? js_wrap_node(rt, n->next) : js_null(); return 1; }
            if (strcmp(key, "previousSibling") == 0) { *out = n->prev ? js_wrap_node(rt, n->prev) : js_null(); return 1; }
            if (strcmp(key, "firstElementChild") == 0) {
                bnode_t* c = n->first_child;
                while (c && c->type != BNODE_ELEMENT) c = c->next;
                *out = c ? js_wrap_node(rt, c) : js_null();
                return 1;
            }
            if (strcmp(key, "nextElementSibling") == 0) {
                bnode_t* c = n->next;
                while (c && c->type != BNODE_ELEMENT) c = c->next;
                *out = c ? js_wrap_node(rt, c) : js_null();
                return 1;
            }
            if (strcmp(key, "previousElementSibling") == 0) {
                bnode_t* c = n->prev;
                while (c && c->type != BNODE_ELEMENT) c = c->prev;
                *out = c ? js_wrap_node(rt, c) : js_null();
                return 1;
            }
            if (strcmp(key, "disabled") == 0) { *out = js_bool(bengine_has_attr(n, "disabled")); return 1; }
            static const char* const attr_props[] = {"href", "src", "type", "name", "title", "placeholder", "alt",
                                                     "action", "method", "rel", "target", "for", "width", "height", "colspan", NULL};
            for (int i = 0; attr_props[i]; ++i) {
                if (strcmp(key, attr_props[i]) == 0) {
                    const char* v = bengine_get_attr(n, attr_props[i]);
                    *out = v ? js_str(rt, v) : js_str(rt, "");
                    return 1;
                }
            }
            if (strcmp(key, "options") == 0 && n->tag && strcmp(n->tag, "select") == 0) {
                jval_t arr = js_array(rt);
                int i = 0;
                for (bnode_t* c = n->first_child; c; c = c->next) {
                    if (c->type == BNODE_ELEMENT && c->tag && strcmp(c->tag, "option") == 0) {
                        char k[16]; snprintf(k, sizeof(k), "%d", i++);
                        js_set_prop_vals(rt, arr, k, js_wrap_node(rt, c));
                    }
                }
                *out = arr;
                return 1;
            }
            if (strcmp(key, "selectedIndex") == 0) { *out = js_num(0); return 1; }
            METHOD(key, "getAttribute", m_el_getAttribute);
            METHOD(key, "setAttribute", m_el_setAttribute);
            METHOD(key, "removeAttribute", m_el_removeAttribute);
            METHOD(key, "hasAttribute", m_el_hasAttribute);
            METHOD(key, "addEventListener", m_addEventListener);
            METHOD(key, "removeEventListener", m_removeEventListener);
            METHOD(key, "querySelector", m_el_querySelector);
            METHOD(key, "querySelectorAll", m_queryAll);
            METHOD(key, "appendChild", m_appendChild);
            METHOD(key, "removeChild", m_removeChild);
            METHOD(key, "insertBefore", m_insertBefore);
            METHOD(key, "focus", m_focus);
            METHOD(key, "blur", m_blur);
            METHOD(key, "click", m_el_click);
            METHOD(key, "contains", m_el_contains);
            METHOD(key, "remove", m_el_remove);
            return 0;
        }
        case JHOST_STYLE: {
            bnode_t* n = obj->node;
            if (!n) return 0;
            if (strcmp(key, "cssText") == 0) {
                const char* v = bdom_get_attr(n, "style");
                *out = js_str(rt, v ? v : "");
                return 1;
            }
            if (strcmp(key, "setProperty") == 0 && 0) return 0;
            METHOD(key, "setProperty", m_style_setProperty);
            METHOD(key, "removeProperty", m_style_removeProperty);
            if (strcmp(key, "getPropertyValue") == 0 && 0) return 0;
            char kebab[80];
            camel_to_kebab(key, kebab, sizeof(kebab));
            char* v = bengine_get_style_property(n, kebab);
            if (v) { *out = js_str(rt, v); bengine_free_string(v); }
            else *out = js_str(rt, "");
            return 1;
        }
        case JHOST_CLASSLIST: {
            METHOD(key, "add", m_cl_add);
            METHOD(key, "remove", m_cl_remove);
            METHOD(key, "toggle", m_cl_toggle);
            METHOD(key, "contains", m_cl_contains);
            return 0;
        }
        case JHOST_EVENT: {
            METHOD(key, "preventDefault", m_event_preventDefault);
            METHOD(key, "stopPropagation", m_event_stopPropagation);
            if (strcmp(key, "defaultPrevented") == 0) {
                *out = js_bool(obj->extra && ((jsevent_state_t*)obj->extra)->prevented);
                return 1;
            }
            return 0;
        }
        case JHOST_RESPONSE: case JHOST_THENABLE: {
            METHOD(key, "text", m_resp_text);
            METHOD(key, "json", m_resp_json);
            METHOD(key, "then", m_resp_then);
            METHOD(key, "catch", m_resp_catch);
            METHOD(key, "finally", m_resp_catch);
            return 0;
        }
        case JHOST_XHR: {
            METHOD(key, "open", m_xhr_open);
            METHOD(key, "send", m_xhr_send);
            METHOD(key, "setRequestHeader", m_xhr_noop);
            METHOD(key, "abort", m_xhr_noop);
            METHOD(key, "getResponseHeader", m_xhr_getHeader);
            METHOD(key, "getAllResponseHeaders", m_xhr_getHeader);
            METHOD(key, "addEventListener", m_addEventListener);
            return 0;
        }
        default: return 0;
    }
}

int js_dom_set_prop(bjs_runtime_t* rt, jobj_t* obj, const char* key, jval_t val) {
    if (!rt || !obj || !key) return 0;
    switch (obj->host_kind) {
        case JHOST_WINDOW: {
            if (strcmp(key, "location") == 0) {
                if (val.tag == JV_STRING) js_navigate(rt, val.u.str->data);
                return 1;
            }
            if (strcmp(key, "onload") == 0 || strcmp(key, "onclick") == 0 || strcmp(key, "onsubmit") == 0 ||
                (key[0] == 'o' && key[1] == 'n')) {
                return 0; /* stored as an own property by the runtime */
            }
            return 0;
        }
        case JHOST_DOCUMENT: {
            return 0;
        }
        case JHOST_LOCATION: {
            if (strcmp(key, "href") == 0) {
                const char* u = js_tostr(rt, val)->data;
                js_navigate(rt, u);
                return 1;
            }
            if (strcmp(key, "hash") == 0) {
                char base[BENGINE_URL_MAX];
                copy_utf8_trunc(base, sizeof(base), rt->page_url);
                char* h = strchr(base, '#');
                if (h) *h = 0;
                const char* v = js_tostr(rt, val)->data;
                char full[BENGINE_URL_MAX];
                snprintf(full, sizeof(full), "%s%s%s", base, (v[0] == '#' || !v[0]) ? "" : "#", v);
                js_navigate(rt, full);
                return 1;
            }
            return 0;
        }
        case JHOST_STORAGE: {
            const char* v = js_tostr(rt, val)->data;
            storage_set_val(rt, key, v);
            return 1;
        }
        case JHOST_ELEMENT: {
            bnode_t* n = obj->node;
            if (!n) return 0;
            jstr_t* sv = js_tostr(rt, val);
            if (strcmp(key, "innerHTML") == 0) { bengine_set_inner_html(n, sv->data); rt->dom_dirty = 1; return 1; }
            if (strcmp(key, "textContent") == 0 || strcmp(key, "innerText") == 0) { bengine_set_text_content(n, sv->data); rt->dom_dirty = 1; return 1; }
            if (strcmp(key, "value") == 0) { bengine_set_value(n, sv->data); rt->dom_dirty = 1; return 1; }
            if (strcmp(key, "checked") == 0) { bengine_set_checked(n, js_truthy(val)); rt->dom_dirty = 1; return 1; }
            if (strcmp(key, "id") == 0) { bengine_set_attr(n, "id", sv->data); rt->dom_dirty = 1; return 1; }
            if (strcmp(key, "className") == 0) { bengine_set_attr(n, "class", sv->data); rt->dom_dirty = 1; return 1; }
            if (strcmp(key, "disabled") == 0) {
                if (js_truthy(val)) bengine_set_attr(n, "disabled", "");
                else bengine_remove_attr(n, "disabled");
                rt->dom_dirty = 1;
                return 1;
            }
            if (strcmp(key, "style") == 0) { bengine_set_style_text(n, sv->data); rt->dom_dirty = 1; return 1; }
            static const char* const attr_props[] = {"href", "src", "type", "name", "title", "placeholder", "alt",
                                                     "action", "method", "rel", "target", "for", "width", "height", "value", NULL};
            for (int i = 0; attr_props[i]; ++i) {
                if (strcmp(key, attr_props[i]) == 0) {
                    bengine_set_attr(n, attr_props[i], sv->data);
                    rt->dom_dirty = 1;
                    return 1;
                }
            }
            return 0;
        }
        case JHOST_STYLE: {
            bnode_t* n = obj->node;
            if (!n) return 0;
            jstr_t* sv = js_tostr(rt, val);
            if (strcmp(key, "cssText") == 0) {
                bengine_set_style_text(n, sv->data);
                rt->dom_dirty = 1;
                return 1;
            }
            char kebab[80];
            camel_to_kebab(key, kebab, sizeof(kebab));
            bengine_set_style_property(n, kebab, sv->data);
            rt->dom_dirty = 1;
            return 1;
        }
        case JHOST_XHR: {
            return 0; /* arbitrary properties stored on the object */
        }
        case JHOST_EVENT: {
            if (strcmp(key, "cancelBubble") == 0 && js_truthy(val) && obj->extra)
                ((jsevent_state_t*)obj->extra)->stopped = 1;
            return 0;
        }
        default:
            return 0;
    }
}

/* ================================================================== */
/* events                                                              */
/* ================================================================== */

static jval_t make_event(bjs_runtime_t* rt, bnode_t* target, const char* type) {
    jval_t ev = js_host_obj(rt, JHOST_EVENT, "Event");
    if (ev.tag != JV_OBJECT) return js_null();
    jsevent_state_t* st = (jsevent_state_t*)js_alloc(rt, sizeof(jsevent_state_t));
    ev.u.obj->extra = st;
    js_define_prop(rt, ev.u.obj, "type", js_str(rt, type ? type : ""));
    js_define_prop(rt, ev.u.obj, "target", target ? js_wrap_node(rt, target) : js_null());
    return ev;
}

static void call_handler(bjs_runtime_t* rt, jval_t fn, jval_t thisv, jval_t ev, jsevent_state_t* st) {
    if (!js_is_callable(fn)) return;
    rt->has_exception = 0;
    rt->error[0] = 0;
    rt->steps = 0;
    rt->eval_start = rt->host.now_ms ? rt->host.now_ms(rt->host.user) : 0;
    rt->timing = rt->host.now_ms != NULL;
    rt->depth = 0;
    jval_t args[1];
    args[0] = ev;
    jval_t r = js_call(rt, fn, thisv, 1, args);
    if (rt->has_exception) {
        if (rt->host.log) rt->host.log(rt->host.user, rt->error);
        rt->has_exception = 0;
        rt->error[0] = 0;
    }
    if (r.tag == JV_BOOL && !r.u.b) st->prevented = 1;
}

static void call_inline_handler(bjs_runtime_t* rt, bnode_t* node, const char* attr_name, jval_t wrapper, jval_t ev, jsevent_state_t* st) {
    const char* code = bdom_get_attr(node, attr_name);
    if (!code || !code[0]) return;
    size_t cl = strlen(code);
    char* src = (char*)js_alloc(rt, cl + 32);
    if (!src) return;
    snprintf(src, cl + 32, "function(event){%s}", code);
    jval_t fn;
    rt->has_exception = 0;
    rt->error[0] = 0;
    if (bjs_eval_function_source(rt, src, &fn) == 0) {
        call_handler(rt, fn, wrapper, ev, st);
    } else {
        if (rt->host.log) rt->host.log(rt->host.user, rt->error[0] ? rt->error : "inline handler syntax error");
        rt->has_exception = 0;
        rt->error[0] = 0;
    }
}

int js_dom_dispatch(bjs_runtime_t* rt, bnode_t* target, const char* type) {
    if (!rt || !type) return 0;
    jval_t ev = make_event(rt, target, type);
    if (ev.tag != JV_OBJECT) return 0;
    jsevent_state_t* st = (jsevent_state_t*)ev.u.obj->extra;
    char prop[48];
    snprintf(prop, sizeof(prop), "on%s", type);
    for (bnode_t* n = target; n && n->type == BNODE_ELEMENT && !st->stopped; n = n->parent) {
        jval_t wrapper = js_wrap_node(rt, n);
        call_inline_handler(rt, n, prop, wrapper, ev, st);
        if (st->stopped) break;
        jval_t h = js_get_prop_vals(rt, wrapper, prop);
        call_handler(rt, h, wrapper, ev, st);
        for (jslistener_t* l = rt->listeners; l && !st->stopped; l = l->next) {
            if (l->node == n && strcmp(l->type, type) == 0) call_handler(rt, l->fn, wrapper, ev, st);
        }
    }
    if (!st->stopped) {
        jval_t docv;
        if (js_get_global(rt, "document", &docv) && docv.tag == JV_OBJECT) {
            jval_t h = js_get_prop_vals(rt, docv, prop);
            call_handler(rt, h, docv, ev, st);
            for (jslistener_t* l = rt->listeners; l && !st->stopped; l = l->next) {
                if (l->node == NULL && strcmp(l->type, type) == 0) call_handler(rt, l->fn, docv, ev, st);
            }
        }
    }
    if (!st->stopped) {
        jval_t h = js_get_prop_vals(rt, rt->window_val, prop);
        call_handler(rt, h, rt->window_val, ev, st);
        for (jslistener_t* l = rt->listeners; l && !st->stopped; l = l->next) {
            if (l->node == (bnode_t*)1 && strcmp(l->type, type) == 0) call_handler(rt, l->fn, rt->window_val, ev, st);
        }
    }
    return st->prevented;
}

/* ================================================================== */
/* lifecycle / scripts                                                 */
/* ================================================================== */

void js_dom_reset(bjs_runtime_t* rt) {
    if (!rt) return;
    rt->listeners = NULL;
    rt->wrappers = NULL;
    rt->attr_handlers = NULL;
    for (jstim_t* t = rt->timers; t; t = t->next) t->active = 0;
    rt->timers = NULL;
}

void js_dom_load_storage(bjs_runtime_t* rt, const char* origin) {
    (void)rt; (void)origin;
}

static int script_walk(bjs_runtime_t* rt, bnode_t* node, int* executed) {
    for (bnode_t* n = node; n; n = n->next) {
        if (n->type == BNODE_ELEMENT) {
            if (n->tag && strcmp(n->tag, "script") == 0) {
                const char* type = bdom_get_attr(n, "type");
                const char* src = bdom_get_attr(n, "src");
                int is_js = (!type || !type[0] || strstr(type, "javascript") != NULL || bdom_strncasecmp(type, "module", 6) == 0);
                if (is_js) {
                    char* code = NULL;
                    char name[128];
                    if (src && src[0]) {
                        char abs[BENGINE_URL_MAX];
                        if (bdom_resolve_url(rt->doc ? rt->doc->base_url : rt->page_url, src, abs, sizeof(abs)) != 0)
                            copy_utf8_trunc(abs, sizeof(abs), src);
                        copy_utf8_trunc(name, sizeof(name), abs);
                        if (rt->host.fetch) {
                            char* body = NULL;
                            size_t blen = 0;
                            int status = 0;
                            if (rt->host.fetch(rt->host.user, "GET", abs, NULL, 0, &body, &blen, &status) == 0 && body) {
                                code = (char*)malloc(blen + 1);
                                if (code) { memcpy(code, body, blen); code[blen] = 0; }
                            }
                            free(body);
                        }
                    } else {
                        code = bengine_get_text_content(n);
                        copy_utf8_trunc(name, sizeof(name), rt->page_url);
                    }
                    if (code) {
                        int rc = bjs_eval(rt, code, name);
                        free(code);
                        (*executed)++;
                        if (rc != 0) return -1;
                    } else if (src && src[0]) {
                        (*executed)++; /* counted even though the fetch failed */
                    }
                }
            }
            int rc = script_walk(rt, n->first_child, executed);
            if (rc != 0) return rc;
        }
    }
    return 0;
}

int js_dom_run_scripts(bjs_runtime_t* rt) {
    if (!rt || !rt->doc) return 0;
    int executed = 0;
    if (script_walk(rt, rt->doc->root ? rt->doc->root->first_child : NULL, &executed) != 0) return -1;
    /* fire load handlers (body onload + window.onload) */
    bnode_t* body = bengine_body_node((bengine_doc_t*)rt->doc);
    if (body) js_dom_dispatch(rt, body, "load");
    rt->has_exception = 0;
    rt->error[0] = 0;
    return executed;
}

int bjs_run_document_scripts(bjs_runtime_t* rt) {
    return js_dom_run_scripts(rt);
}

int bjs_dispatch_event(bjs_runtime_t* rt, bnode_t* target, const char* type) {
    int r = js_dom_dispatch(rt, target, type);
    rt->has_exception = 0;
    rt->error[0] = 0;
    return r;
}
