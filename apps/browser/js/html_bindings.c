/* ==========================================================================
 * Neko Browse v3 - HTMLElement + concrete HTML*Element bindings.  Most
 * reflected properties map to attributes; form controls/select/table use
 * light-weight approximations on top of the Lexbor DOM.
 * ==========================================================================
 */
#include "neko_js_internal.h"

static lxb_dom_element_t *neko_html_elem(JSContext *ctx, JSValueConst this_val,
                                         const char *what, lxb_dom_node_t **out_node)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    if (!node)
        return NULL;
    if (node->type != LXB_DOM_NODE_TYPE_ELEMENT) {
        JS_ThrowTypeError(ctx, "Illegal invocation: %s requires an Element", what);
        return NULL;
    }
    if (out_node)
        *out_node = node;
    return lxb_dom_interface_element(node);
}

static JSValue neko_html_handler_get(JSContext *ctx, JSValueConst this_val, const char *ev)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, "HTMLElement");
    if (!node)
        return JS_EXCEPTION;
    return neko_event_handler_get(neko_js_from_ctx(ctx), this_val, node, ev);
}

static JSValue neko_html_handler_set(JSContext *ctx, JSValueConst this_val, JSValueConst val, const char *ev)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, "HTMLElement");
    if (!node)
        return JS_EXCEPTION;
    neko_event_handler_set(neko_js_from_ctx(ctx), this_val, node, ev, val);
    return JS_UNDEFINED;
}

#define NEKO_HTML_HANDLERS(M) \
    M(onclick, "click") M(ondblclick, "dblclick") M(onmousedown, "mousedown") \
    M(onmouseup, "mouseup") M(onmousemove, "mousemove") M(onmouseover, "mouseover") \
    M(onmouseout, "mouseout") M(onmouseenter, "mouseenter") M(onmouseleave, "mouseleave") \
    M(onkeydown, "keydown") M(onkeyup, "keyup") M(onkeypress, "keypress") \
    M(oninput, "input") M(onchange, "change") M(onsubmit, "submit") \
    M(onfocus, "focus") M(onblur, "blur") M(onload, "load") M(onerror, "error") \
    M(onscroll, "scroll") M(onwheel, "wheel") M(oncontextmenu, "contextmenu") \
    M(onpointerdown, "pointerdown") M(onpointerup, "pointerup") \
    M(onpointermove, "pointermove") M(onpointerover, "pointerover") \
    M(onpointerout, "pointerout") M(ontouchstart, "touchstart") \
    M(ontouchend, "touchend") M(ontouchmove, "touchmove")
#define NEKO_H_GET(a, e) case NEKO_ATTR_HTMLElement_##a: return neko_html_handler_get(ctx, this_val, e);
#define NEKO_H_SET(a, e) case NEKO_ATTR_HTMLElement_##a: return neko_html_handler_set(ctx, this_val, val, e);

static char *neko_attr_copy(lxb_dom_node_t *node, const char *name, size_t *out_len)
{
    size_t len = 0;
    const char *v = neko_dom_attr(node, name, &len);
    if (out_len)
        *out_len = len;
    return v ? neko_strndup(v, len) : NULL;
}

int neko_img_src_supported(const char *src, size_t len)
{
    size_t i = 0;
    if (!src)
        return 0;
    while (i < len && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n'))
        i++;
    while (len > i && (src[len - 1] == ' ' || src[len - 1] == '\t' || src[len - 1] == '\r' || src[len - 1] == '\n'))
        len--;
    if (len <= i)
        return 0;
    src += i;
    len -= i;

    if (len >= 5 && neko_strncasecmp(src, "data:", 5) == 0) {
        const char *meta = src + 5;
        size_t mlen = len - 5;
        const char *comma = (const char *)memchr(meta, ',', mlen);
        if (!comma)
            return 0;
        mlen = (size_t)(comma - meta);
        /* Reject formats the renderer cannot decode (AVIF/HEIC/HEIF/JXL). */
        if ((mlen >= 10 && neko_strncasecmp(meta, "image/avif", 10) == 0) ||
            (mlen >= 10 && neko_strncasecmp(meta, "image/heic", 10) == 0) ||
            (mlen >= 10 && neko_strncasecmp(meta, "image/heif", 10) == 0) ||
            (mlen >= 9 && neko_strncasecmp(meta, "image/jxl", 9) == 0))
            return 0;
        if (mlen >= 6 && neko_strncasecmp(meta, "image/", 6) == 0)
            return 1;
        return 0;
    }

    /* Check URL path extension (before '?' or '#') for unsupported formats. */
    {
        size_t plen = len;
        for (size_t k = 0; k < len; k++) {
            if (src[k] == '?' || src[k] == '#') {
                plen = k;
                break;
            }
        }
        if ((plen >= 5 && neko_strncasecmp(src + plen - 5, ".avif", 5) == 0) ||
            (plen >= 5 && neko_strncasecmp(src + plen - 5, ".heic", 5) == 0) ||
            (plen >= 5 && neko_strncasecmp(src + plen - 5, ".heif", 5) == 0) ||
            (plen >= 4 && neko_strncasecmp(src + plen - 4, ".jxl", 4) == 0))
            return 0;
    }
    return 1;
}

typedef struct neko_img_load_ctx {
    int hold_idx;
    int ok;
} neko_img_load_ctx_t;

static void neko_img_load_free(void *opaque)
{
    free(opaque);
}

static void neko_img_load_run(neko_js_t *js, void *opaque)
{
    neko_img_load_ctx_t *ic = (neko_img_load_ctx_t *)opaque;
    JSContext *ctx;
    JSValue obj, ev;
    lxb_dom_node_t *node;
    int dp = 0;
    if (!js || !ic || ic->hold_idx < 0)
        return;
    ctx = js->ctx;
    obj = neko_held(js, "img_load", ic->hold_idx);
    neko_unhold(js, "img_load", ic->hold_idx);
    ic->hold_idx = -1;
    if (!JS_IsObject(obj)) {
        JS_FreeValue(ctx, obj);
        return;
    }
    {
        int iface = -1;
        void *op = neko_get_opaque(js, obj, &iface);
        node = (op && iface >= 0 && neko_iface_defs[iface].kind == NEKO_KIND_NODE)
                   ? ((neko_node_wrap_t *)op)->node
                   : NULL;
    }
    if (!node) {
        JS_FreeValue(ctx, obj);
        return;
    }
    ev = neko_event_new(js, ic->ok ? "load" : "error", 0, 0);
    if (!JS_IsException(ev)) {
        (void)neko_event_dispatch(js, obj, node, ev, &dp);
        JS_FreeValue(ctx, ev);
    } else {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
    JS_FreeValue(ctx, obj);
}

static JSValue neko_resolved_url(JSContext *ctx, lxb_dom_node_t *node, const char *attr)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    char *v = neko_attr_copy(node, attr, NULL);
    char *resolved;
    JSValue r;
    if (!v)
        return JS_NewString(ctx, "");
    resolved = neko_url_resolve(js, js->url, v);
    free(v);
    r = JS_NewString(ctx, resolved ? resolved : "");
    free(resolved);
    return r;
}

static JSValue neko_url_component_attr(JSContext *ctx, lxb_dom_node_t *node, const char *attr, int part)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    char *v = neko_attr_copy(node, attr, NULL);
    char *resolved, *comp;
    JSValue r;
    if (!v || !*v) {
        free(v);
        return JS_NewString(ctx, "");
    }
    resolved = neko_url_resolve(js, js->url, v);
    free(v);
    comp = neko_url_component_of(resolved ? resolved : "", part);
    free(resolved);
    r = JS_NewString(ctx, comp ? comp : "");
    free(comp);
    return r;
}

static lxb_dom_node_t *neko_find_form_ancestor(lxb_dom_node_t *node)
{
    lxb_dom_node_t *p = node ? node->parent : NULL;
    while (p) {
        if (neko_tag_is(p, "form"))
            return p;
        p = p->parent;
    }
    return NULL;
}

static JSValue neko_form_or_null(neko_js_t *js, lxb_dom_node_t *node)
{
    lxb_dom_node_t *form = neko_find_form_ancestor(node);
    return form ? neko_wrap_node(js, form) : JS_NULL;
}

static int neko_select_collect_options(lxb_dom_node_t *parent, lxb_dom_node_t **arr, int max, int *count)
{
    lxb_dom_node_t *child;
    for (child = parent->first_child; child; child = child->next) {
        if (neko_tag_is(child, "option")) {
            if (*count < max)
                arr[*count] = child;
            (*count)++;
        }
        neko_select_collect_options(child, arr, max, count);
    }
    return *count;
}

static int neko_option_selected(lxb_dom_node_t *opt)
{
    return lxb_dom_element_has_attribute(lxb_dom_interface_element(opt),
                                         (const lxb_char_t *)"selected", 8) != 0;
}

static int neko_select_selected_index(lxb_dom_node_t *select, lxb_dom_node_t **opts, int n)
{
    int i, multiple;
    multiple = lxb_dom_element_has_attribute(lxb_dom_interface_element(select),
                                             (const lxb_char_t *)"multiple", 8) != 0;
    for (i = 0; i < n; i++)
        if (neko_option_selected(opts[i]))
            return i;
    if (!multiple && n > 0)
        return 0;
    return -1;
}

static JSValue neko_option_text(JSContext *ctx, lxb_dom_node_t *opt)
{
    return neko_node_get_text_content(ctx, opt);
}

static JSValue neko_select_value(JSContext *ctx, lxb_dom_node_t *select)
{
    lxb_dom_node_t *opts[256];
    int n = 0, idx;
    neko_select_collect_options(select, opts, 256, &n);
    if (n == 0)
        return JS_NewString(ctx, "");
    idx = neko_select_selected_index(select, opts, n);
    if (idx < 0)
        return JS_NewString(ctx, "");
    {
        size_t len = 0;
        const char *v = neko_dom_attr(opts[idx], "value", &len);
        if (v)
            return JS_NewStringLen(ctx, v, len);
        return neko_option_text(ctx, opts[idx]);
    }
}

static JSValue neko_html_focus(JSContext *ctx, JSValueConst this_val, int focus)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, focus ? "focus" : "blur");
    JSValue ev;
    int dp = 0;
    if (!node)
        return JS_EXCEPTION;
    if (focus)
        js->active_element = node;
    else if (js->active_element == node)
        js->active_element = NULL;
    if (js->host.focus)
        js->host.focus(js->host.user, node, focus);
    ev = neko_event_new(js, focus ? "focus" : "blur", 0, 0);
    if (!JS_IsException(ev)) {
        JSValue ev_obj = ev;
        neko_event_t *e = (neko_event_t *)neko_get_opaque(js, ev_obj, NULL);
        if (e)
            e->is_trusted = 0;
        (void)neko_event_dispatch(js, this_val, node, ev_obj, &dp);
        JS_FreeValue(ctx, ev_obj);
    } else {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
    return JS_UNDEFINED;
}

static JSValue neko_html_click(JSContext *ctx, JSValueConst this_val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, "click");
    neko_event_t *ev;
    JSValue ev_obj;
    int dp = 0;
    if (!node)
        return JS_EXCEPTION;
    if (lxb_dom_element_has_attribute(lxb_dom_interface_element(node),
                                      (const lxb_char_t *)"disabled", 8))
        return JS_UNDEFINED;
    ev = neko_event_alloc(ctx, "click", 1, 1, 0);
    if (!ev)
        return JS_ThrowInternalError(ctx, "out of memory");
    ev->is_trusted = 0;
    ev_obj = neko_event_wrap(js, ev, NEKO_IF_MouseEvent);
    if (JS_IsException(ev_obj))
        return ev_obj;
    (void)neko_event_dispatch(js, this_val, node, ev_obj, &dp);
    JS_FreeValue(ctx, ev_obj);
    if (!dp && neko_tag_is(node, "input")) {
        size_t tl = 0;
        const char *type = neko_dom_attr(node, "type", &tl);
        if (type && ((tl == 8 && neko_strncasecmp(type, "checkbox", 8) == 0) ||
                     (tl == 5 && neko_strncasecmp(type, "radio", 5) == 0))) {
            if (lxb_dom_element_has_attribute(lxb_dom_interface_element(node),
                                              (const lxb_char_t *)"checked", 7)) {
                lxb_dom_element_remove_attribute(lxb_dom_interface_element(node),
                                                 (const lxb_char_t *)"checked", 7);
                neko_mutation_notify(js, node, 1, "checked", NULL);
            } else {
                neko_dom_set_attr(js, node, "checked", "", 0);
            }
        }
    }
    return JS_UNDEFINED;
}

static JSValue neko_html_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = NULL;
    lxb_dom_element_t *el;
    el = neko_html_elem(ctx, this_val, "HTMLElement", &node);
    if (!el)
        return JS_EXCEPTION;
    switch (attr_id) {
    case NEKO_ATTR_HTMLElement_title:
        return neko_reflect_get_str(ctx, this_val, "title", "HTMLElement.title");
    case NEKO_ATTR_HTMLElement_lang:
        return neko_reflect_get_str(ctx, this_val, "lang", "HTMLElement.lang");
    case NEKO_ATTR_HTMLElement_dir:
        return neko_reflect_get_str(ctx, this_val, "dir", "HTMLElement.dir");
    case NEKO_ATTR_HTMLElement_hidden:
        return neko_reflect_get_bool(ctx, this_val, "hidden", "HTMLElement.hidden");
    case NEKO_ATTR_HTMLElement_tabIndex:
        return neko_reflect_get_long(ctx, this_val, "tabindex", 0, "HTMLElement.tabIndex");
    case NEKO_ATTR_HTMLElement_accessKey:
        return neko_reflect_get_str(ctx, this_val, "accesskey", "HTMLElement.accessKey");
    case NEKO_ATTR_HTMLElement_draggable: {
        size_t len = 0;
        const char *v = neko_dom_attr(node, "draggable", &len);
        return JS_NewBool(ctx, v && len == 4 && neko_strncasecmp(v, "true", 4) == 0);
    }
    case NEKO_ATTR_HTMLElement_contentEditable: {
        size_t len = 0;
        const char *v = neko_dom_attr(node, "contenteditable", &len);
        return JS_NewStringLen(ctx, v ? v : "inherit", v ? len : 7);
    }
    case NEKO_ATTR_HTMLElement_isContentEditable: {
        size_t len = 0;
        const char *v = neko_dom_attr(node, "contenteditable", &len);
        return JS_NewBool(ctx, v && !(len == 5 && neko_strncasecmp(v, "false", 5) == 0));
    }
    case NEKO_ATTR_HTMLElement_innerText:
    case NEKO_ATTR_HTMLElement_outerText:
        return neko_node_get_text_content(ctx, node);
    case NEKO_ATTR_HTMLElement_offsetParent: {
        lxb_dom_node_t *p = node->parent;
        while (p && p->type != LXB_DOM_NODE_TYPE_ELEMENT)
            p = p->parent;
        return p ? neko_wrap_node(js, p) : JS_NULL;
    }
    case NEKO_ATTR_HTMLElement_offsetTop:
    case NEKO_ATTR_HTMLElement_offsetLeft:
    case NEKO_ATTR_HTMLElement_offsetWidth:
    case NEKO_ATTR_HTMLElement_offsetHeight: {
        neko_js_layout_metrics_t m;
        memset(&m, 0, sizeof(m));
        neko_layout_metrics(js, node, &m);
        if (attr_id == NEKO_ATTR_HTMLElement_offsetTop) return JS_NewInt32(ctx, (int32_t)m.offset_top);
        if (attr_id == NEKO_ATTR_HTMLElement_offsetLeft) return JS_NewInt32(ctx, (int32_t)m.offset_left);
        if (attr_id == NEKO_ATTR_HTMLElement_offsetWidth) return JS_NewInt32(ctx, (int32_t)m.offset_width);
        return JS_NewInt32(ctx, (int32_t)m.offset_height);
    }
    NEKO_HTML_HANDLERS(NEKO_H_GET)
    default:
        break;
    }
    /* concrete HTML element interfaces */
    if (attr_id == NEKO_ATTR_HTMLHtmlElement_version)
        return neko_reflect_get_str(ctx, this_val, "version", "HTMLHtmlElement.version");
    if (attr_id == NEKO_ATTR_HTMLTitleElement_text)
        return neko_node_get_text_content(ctx, node);
    if (attr_id == NEKO_ATTR_HTMLMetaElement_name)
        return neko_reflect_get_str(ctx, this_val, "name", "HTMLMetaElement.name");
    if (attr_id == NEKO_ATTR_HTMLMetaElement_content)
        return neko_reflect_get_str(ctx, this_val, "content", "HTMLMetaElement.content");
    if (attr_id == NEKO_ATTR_HTMLMetaElement_httpEquiv)
        return neko_reflect_get_str(ctx, this_val, "http-equiv", "HTMLMetaElement.httpEquiv");
    if (attr_id == NEKO_ATTR_HTMLMetaElement_scheme)
        return neko_reflect_get_str(ctx, this_val, "scheme", "HTMLMetaElement.scheme");

    if (attr_id >= NEKO_ATTR_HTMLLinkElement_href && attr_id <= NEKO_ATTR_HTMLLinkElement_hreflang) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLLinkElement_href: return neko_resolved_url(ctx, node, "href");
        case NEKO_ATTR_HTMLLinkElement_rel: return neko_reflect_get_str(ctx, this_val, "rel", "HTMLLinkElement.rel");
        case NEKO_ATTR_HTMLLinkElement_type: return neko_reflect_get_str(ctx, this_val, "type", "HTMLLinkElement.type");
        case NEKO_ATTR_HTMLLinkElement_media: return neko_reflect_get_str(ctx, this_val, "media", "HTMLLinkElement.media");
        case NEKO_ATTR_HTMLLinkElement_as: return neko_reflect_get_str(ctx, this_val, "as", "HTMLLinkElement.as");
        case NEKO_ATTR_HTMLLinkElement_disabled: return neko_reflect_get_bool(ctx, this_val, "disabled", "HTMLLinkElement.disabled");
        case NEKO_ATTR_HTMLLinkElement_crossOrigin: return neko_reflect_get_str(ctx, this_val, "crossorigin", "HTMLLinkElement.crossOrigin");
        case NEKO_ATTR_HTMLLinkElement_sizes: return neko_reflect_get_str(ctx, this_val, "sizes", "HTMLLinkElement.sizes");
        default: return neko_reflect_get_str(ctx, this_val, "hreflang", "HTMLLinkElement.hreflang");
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLStyleElement_media && attr_id <= NEKO_ATTR_HTMLStyleElement_disabled) {
        if (attr_id == NEKO_ATTR_HTMLStyleElement_media) return neko_reflect_get_str(ctx, this_val, "media", "HTMLStyleElement.media");
        if (attr_id == NEKO_ATTR_HTMLStyleElement_type) return neko_reflect_get_str(ctx, this_val, "type", "HTMLStyleElement.type");
        return neko_reflect_get_bool(ctx, this_val, "disabled", "HTMLStyleElement.disabled");
    }
    if (attr_id >= NEKO_ATTR_HTMLScriptElement_src && attr_id <= NEKO_ATTR_HTMLScriptElement_charset) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLScriptElement_src: return neko_resolved_url(ctx, node, "src");
        case NEKO_ATTR_HTMLScriptElement_type: return neko_reflect_get_str(ctx, this_val, "type", "HTMLScriptElement.type");
        case NEKO_ATTR_HTMLScriptElement_async: return neko_reflect_get_bool(ctx, this_val, "async", "HTMLScriptElement.async");
        case NEKO_ATTR_HTMLScriptElement_defer: return neko_reflect_get_bool(ctx, this_val, "defer", "HTMLScriptElement.defer");
        case NEKO_ATTR_HTMLScriptElement_noModule: return neko_reflect_get_bool(ctx, this_val, "nomodule", "HTMLScriptElement.noModule");
        case NEKO_ATTR_HTMLScriptElement_text: return neko_node_get_text_content(ctx, node);
        case NEKO_ATTR_HTMLScriptElement_crossOrigin: return neko_reflect_get_str(ctx, this_val, "crossorigin", "HTMLScriptElement.crossOrigin");
        default: return neko_reflect_get_str(ctx, this_val, "charset", "HTMLScriptElement.charset");
        }
    }
    if (attr_id == NEKO_ATTR_HTMLTemplateElement_content) {
        lxb_dom_node_t *content = NULL;
        if (neko_tag_is(node, "template")) {
            lxb_html_template_element_t *tpl = lxb_html_interface_template(node);
            if (tpl && tpl->content)
                content = lxb_dom_interface_node(tpl->content);
        }
        return content ? neko_wrap_node(js, content) : JS_NULL;
    }
    if (attr_id >= NEKO_ATTR_HTMLIFrameElement_src && attr_id <= NEKO_ATTR_HTMLIFrameElement_contentDocument) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLIFrameElement_src: return neko_resolved_url(ctx, node, "src");
        case NEKO_ATTR_HTMLIFrameElement_srcdoc: return neko_reflect_get_str(ctx, this_val, "srcdoc", "HTMLIFrameElement.srcdoc");
        case NEKO_ATTR_HTMLIFrameElement_name: return neko_reflect_get_str(ctx, this_val, "name", "HTMLIFrameElement.name");
        case NEKO_ATTR_HTMLIFrameElement_width: return neko_reflect_get_str(ctx, this_val, "width", "HTMLIFrameElement.width");
        case NEKO_ATTR_HTMLIFrameElement_height: return neko_reflect_get_str(ctx, this_val, "height", "HTMLIFrameElement.height");
        case NEKO_ATTR_HTMLIFrameElement_allow: return neko_reflect_get_str(ctx, this_val, "allow", "HTMLIFrameElement.allow");
        case NEKO_ATTR_HTMLIFrameElement_loading: return neko_reflect_get_str(ctx, this_val, "loading", "HTMLIFrameElement.loading");
        default: return JS_NULL;
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLAnchorElement_href && attr_id <= NEKO_ATTR_HTMLAnchorElement_text) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLAnchorElement_href: return neko_resolved_url(ctx, node, "href");
        case NEKO_ATTR_HTMLAnchorElement_target: return neko_reflect_get_str(ctx, this_val, "target", "HTMLAnchorElement.target");
        case NEKO_ATTR_HTMLAnchorElement_download: return neko_reflect_get_str(ctx, this_val, "download", "HTMLAnchorElement.download");
        case NEKO_ATTR_HTMLAnchorElement_rel: return neko_reflect_get_str(ctx, this_val, "rel", "HTMLAnchorElement.rel");
        case NEKO_ATTR_HTMLAnchorElement_hreflang: return neko_reflect_get_str(ctx, this_val, "hreflang", "HTMLAnchorElement.hreflang");
        case NEKO_ATTR_HTMLAnchorElement_type: return neko_reflect_get_str(ctx, this_val, "type", "HTMLAnchorElement.type");
        case NEKO_ATTR_HTMLAnchorElement_protocol: return neko_url_component_attr(ctx, node, "href", 2);
        case NEKO_ATTR_HTMLAnchorElement_host: return neko_url_component_attr(ctx, node, "href", 5);
        case NEKO_ATTR_HTMLAnchorElement_hostname: return neko_url_component_attr(ctx, node, "href", 6);
        case NEKO_ATTR_HTMLAnchorElement_port: return neko_url_component_attr(ctx, node, "href", 7);
        case NEKO_ATTR_HTMLAnchorElement_pathname: return neko_url_component_attr(ctx, node, "href", 8);
        case NEKO_ATTR_HTMLAnchorElement_search: return neko_url_component_attr(ctx, node, "href", 9);
        case NEKO_ATTR_HTMLAnchorElement_hash: return neko_url_component_attr(ctx, node, "href", 10);
        case NEKO_ATTR_HTMLAnchorElement_origin: return neko_url_component_attr(ctx, node, "href", 1);
        default: return neko_node_get_text_content(ctx, node);
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLImageElement_src && attr_id <= NEKO_ATTR_HTMLImageElement_referrerPolicy) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLImageElement_src:
        case NEKO_ATTR_HTMLImageElement_currentSrc: return neko_resolved_url(ctx, node, "src");
        case NEKO_ATTR_HTMLImageElement_alt: return neko_reflect_get_str(ctx, this_val, "alt", "HTMLImageElement.alt");
        case NEKO_ATTR_HTMLImageElement_width: return neko_reflect_get_uint(ctx, this_val, "width", 0, "HTMLImageElement.width");
        case NEKO_ATTR_HTMLImageElement_height: return neko_reflect_get_uint(ctx, this_val, "height", 0, "HTMLImageElement.height");
        case NEKO_ATTR_HTMLImageElement_complete: {
            size_t len = 0;
            const char *v = neko_dom_attr(node, "src", &len);
            return JS_NewBool(ctx, !v || len == 0 || neko_img_src_supported(v, len));
        }
        case NEKO_ATTR_HTMLImageElement_naturalWidth: {
            size_t alen = 0;
            const char *av = neko_dom_attr(node, "width", &alen);
            if (av && alen > 0)
                return neko_reflect_get_uint(ctx, this_val, "width", 0, "HTMLImageElement.naturalWidth");
            {
                size_t slen = 0;
                const char *sv = neko_dom_attr(node, "src", &slen);
                if (sv && slen > 0 && neko_img_src_supported(sv, slen)) {
                    neko_js_layout_metrics_t m;
                    memset(&m, 0, sizeof(m));
                    if (neko_layout_metrics(js, node, &m) && m.offset_width > 0)
                        return JS_NewUint32(ctx, (uint32_t)m.offset_width);
                    return JS_NewUint32(ctx, 1);
                }
            }
            return JS_NewUint32(ctx, 0);
        }
        case NEKO_ATTR_HTMLImageElement_naturalHeight: {
            size_t alen = 0;
            const char *av = neko_dom_attr(node, "height", &alen);
            if (av && alen > 0)
                return neko_reflect_get_uint(ctx, this_val, "height", 0, "HTMLImageElement.naturalHeight");
            {
                size_t slen = 0;
                const char *sv = neko_dom_attr(node, "src", &slen);
                if (sv && slen > 0 && neko_img_src_supported(sv, slen)) {
                    neko_js_layout_metrics_t m;
                    memset(&m, 0, sizeof(m));
                    if (neko_layout_metrics(js, node, &m) && m.offset_height > 0)
                        return JS_NewUint32(ctx, (uint32_t)m.offset_height);
                    return JS_NewUint32(ctx, 1);
                }
            }
            return JS_NewUint32(ctx, 0);
        }
        case NEKO_ATTR_HTMLImageElement_decoding: return neko_reflect_get_str(ctx, this_val, "decoding", "HTMLImageElement.decoding");
        case NEKO_ATTR_HTMLImageElement_loading: return neko_reflect_get_str(ctx, this_val, "loading", "HTMLImageElement.loading");
        case NEKO_ATTR_HTMLImageElement_crossOrigin: return neko_reflect_get_str(ctx, this_val, "crossorigin", "HTMLImageElement.crossOrigin");
        case NEKO_ATTR_HTMLImageElement_useMap: return neko_reflect_get_str(ctx, this_val, "usemap", "HTMLImageElement.useMap");
        case NEKO_ATTR_HTMLImageElement_isMap: return neko_reflect_get_bool(ctx, this_val, "ismap", "HTMLImageElement.isMap");
        default: return neko_reflect_get_str(ctx, this_val, "referrerpolicy", "HTMLImageElement.referrerPolicy");
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLInputElement_type && attr_id <= NEKO_ATTR_HTMLInputElement_selectionDirection) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLInputElement_type: {
            size_t len = 0;
            const char *v = neko_dom_attr(node, "type", &len);
            return v ? JS_NewStringLen(ctx, v, len) : JS_NewString(ctx, "text");
        }
        case NEKO_ATTR_HTMLInputElement_name: return neko_reflect_get_str(ctx, this_val, "name", "HTMLInputElement.name");
        case NEKO_ATTR_HTMLInputElement_value: return neko_reflect_get_str(ctx, this_val, "value", "HTMLInputElement.value");
        case NEKO_ATTR_HTMLInputElement_defaultValue: return neko_reflect_get_str(ctx, this_val, "value", "HTMLInputElement.defaultValue");
        case NEKO_ATTR_HTMLInputElement_checked:
        case NEKO_ATTR_HTMLInputElement_defaultChecked: return neko_reflect_get_bool(ctx, this_val, "checked", "HTMLInputElement.checked");
        case NEKO_ATTR_HTMLInputElement_placeholder: return neko_reflect_get_str(ctx, this_val, "placeholder", "HTMLInputElement.placeholder");
        case NEKO_ATTR_HTMLInputElement_disabled: return neko_reflect_get_bool(ctx, this_val, "disabled", "HTMLInputElement.disabled");
        case NEKO_ATTR_HTMLInputElement_readOnly: return neko_reflect_get_bool(ctx, this_val, "readonly", "HTMLInputElement.readOnly");
        case NEKO_ATTR_HTMLInputElement_required: return neko_reflect_get_bool(ctx, this_val, "required", "HTMLInputElement.required");
        case NEKO_ATTR_HTMLInputElement_maxLength: return neko_reflect_get_long(ctx, this_val, "maxlength", -1, "HTMLInputElement.maxLength");
        case NEKO_ATTR_HTMLInputElement_minLength: return neko_reflect_get_long(ctx, this_val, "minlength", -1, "HTMLInputElement.minLength");
        case NEKO_ATTR_HTMLInputElement_size: return neko_reflect_get_uint(ctx, this_val, "size", 20, "HTMLInputElement.size");
        case NEKO_ATTR_HTMLInputElement_multiple: return neko_reflect_get_bool(ctx, this_val, "multiple", "HTMLInputElement.multiple");
        case NEKO_ATTR_HTMLInputElement_accept: return neko_reflect_get_str(ctx, this_val, "accept", "HTMLInputElement.accept");
        case NEKO_ATTR_HTMLInputElement_autocomplete: return neko_reflect_get_str(ctx, this_val, "autocomplete", "HTMLInputElement.autocomplete");
        case NEKO_ATTR_HTMLInputElement_indeterminate: return JS_FALSE;
        case NEKO_ATTR_HTMLInputElement_min: return neko_reflect_get_str(ctx, this_val, "min", "HTMLInputElement.min");
        case NEKO_ATTR_HTMLInputElement_max: return neko_reflect_get_str(ctx, this_val, "max", "HTMLInputElement.max");
        case NEKO_ATTR_HTMLInputElement_step: return neko_reflect_get_str(ctx, this_val, "step", "HTMLInputElement.step");
        case NEKO_ATTR_HTMLInputElement_pattern: return neko_reflect_get_str(ctx, this_val, "pattern", "HTMLInputElement.pattern");
        case NEKO_ATTR_HTMLInputElement_form: return neko_form_or_null(js, node);
        case NEKO_ATTR_HTMLInputElement_selectionStart: return JS_NewInt32(ctx, 0);
        case NEKO_ATTR_HTMLInputElement_selectionEnd: {
            size_t vl = 0;
            neko_dom_attr(node, "value", &vl);
            return JS_NewInt32(ctx, (int32_t)vl);
        }
        default: return JS_NewString(ctx, "none");
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLTextAreaElement_name && attr_id <= NEKO_ATTR_HTMLTextAreaElement_selectionDirection) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLTextAreaElement_name: return neko_reflect_get_str(ctx, this_val, "name", "HTMLTextAreaElement.name");
        case NEKO_ATTR_HTMLTextAreaElement_value:
        case NEKO_ATTR_HTMLTextAreaElement_defaultValue: return neko_node_get_text_content(ctx, node);
        case NEKO_ATTR_HTMLTextAreaElement_placeholder: return neko_reflect_get_str(ctx, this_val, "placeholder", "HTMLTextAreaElement.placeholder");
        case NEKO_ATTR_HTMLTextAreaElement_disabled: return neko_reflect_get_bool(ctx, this_val, "disabled", "HTMLTextAreaElement.disabled");
        case NEKO_ATTR_HTMLTextAreaElement_readOnly: return neko_reflect_get_bool(ctx, this_val, "readonly", "HTMLTextAreaElement.readOnly");
        case NEKO_ATTR_HTMLTextAreaElement_required: return neko_reflect_get_bool(ctx, this_val, "required", "HTMLTextAreaElement.required");
        case NEKO_ATTR_HTMLTextAreaElement_rows: return neko_reflect_get_uint(ctx, this_val, "rows", 2, "HTMLTextAreaElement.rows");
        case NEKO_ATTR_HTMLTextAreaElement_cols: return neko_reflect_get_uint(ctx, this_val, "cols", 20, "HTMLTextAreaElement.cols");
        case NEKO_ATTR_HTMLTextAreaElement_maxLength: return neko_reflect_get_long(ctx, this_val, "maxlength", -1, "HTMLTextAreaElement.maxLength");
        case NEKO_ATTR_HTMLTextAreaElement_form: return neko_form_or_null(js, node);
        case NEKO_ATTR_HTMLTextAreaElement_selectionStart:
        case NEKO_ATTR_HTMLTextAreaElement_selectionEnd: return JS_NewInt32(ctx, 0);
        default: return JS_NewString(ctx, "none");
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLSelectElement_name && attr_id <= NEKO_ATTR_HTMLSelectElement_form) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLSelectElement_name: return neko_reflect_get_str(ctx, this_val, "name", "HTMLSelectElement.name");
        case NEKO_ATTR_HTMLSelectElement_value: return neko_select_value(ctx, node);
        case NEKO_ATTR_HTMLSelectElement_disabled: return neko_reflect_get_bool(ctx, this_val, "disabled", "HTMLSelectElement.disabled");
        case NEKO_ATTR_HTMLSelectElement_multiple: return neko_reflect_get_bool(ctx, this_val, "multiple", "HTMLSelectElement.multiple");
        case NEKO_ATTR_HTMLSelectElement_size: return neko_reflect_get_uint(ctx, this_val, "size", 0, "HTMLSelectElement.size");
        case NEKO_ATTR_HTMLSelectElement_required: return neko_reflect_get_bool(ctx, this_val, "required", "HTMLSelectElement.required");
        case NEKO_ATTR_HTMLSelectElement_options:
            return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_OPTIONS, node, NULL, NULL, 0);
        case NEKO_ATTR_HTMLSelectElement_selectedIndex: {
            lxb_dom_node_t *opts[256];
            int n = 0;
            neko_select_collect_options(node, opts, 256, &n);
            return JS_NewInt32(ctx, neko_select_selected_index(node, opts, n));
        }
        case NEKO_ATTR_HTMLSelectElement_selectedOptions:
            return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_SELECTED_OPTIONS, node, NULL, NULL, 0);
        case NEKO_ATTR_HTMLSelectElement_length: {
            lxb_dom_node_t *opts[256];
            int n = 0;
            neko_select_collect_options(node, opts, 256, &n);
            return JS_NewUint32(ctx, (uint32_t)n);
        }
        default: return neko_form_or_null(js, node);
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLOptionElement_value && attr_id <= NEKO_ATTR_HTMLOptionElement_form) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLOptionElement_value: {
            size_t len = 0;
            const char *v = neko_dom_attr(node, "value", &len);
            if (v) return JS_NewStringLen(ctx, v, len);
            return neko_option_text(ctx, node);
        }
        case NEKO_ATTR_HTMLOptionElement_text: return neko_option_text(ctx, node);
        case NEKO_ATTR_HTMLOptionElement_label: {
            size_t len = 0;
            const char *v = neko_dom_attr(node, "label", &len);
            if (v) return JS_NewStringLen(ctx, v, len);
            return neko_option_text(ctx, node);
        }
        case NEKO_ATTR_HTMLOptionElement_selected:
        case NEKO_ATTR_HTMLOptionElement_defaultSelected: return JS_NewBool(ctx, neko_option_selected(node));
        case NEKO_ATTR_HTMLOptionElement_disabled: return neko_reflect_get_bool(ctx, this_val, "disabled", "HTMLOptionElement.disabled");
        case NEKO_ATTR_HTMLOptionElement_index: {
            lxb_dom_node_t *parent = neko_find_form_ancestor(node);
            lxb_dom_node_t *p;
            lxb_dom_node_t *opts[512];
            int n = 0, i;
            while (parent && parent->type != LXB_DOM_NODE_TYPE_ELEMENT)
                parent = parent->parent;
            p = node->parent;
            while (p && !neko_tag_is(p, "select"))
                p = p->parent;
            if (!p)
                return JS_NewInt32(ctx, 0);
            neko_select_collect_options(p, opts, 512, &n);
            for (i = 0; i < n; i++)
                if (opts[i] == node)
                    return JS_NewInt32(ctx, i);
            return JS_NewInt32(ctx, -1);
        }
        default: return neko_form_or_null(js, node);
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLFormElement_action && attr_id <= NEKO_ATTR_HTMLFormElement_length) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLFormElement_action: return neko_resolved_url(ctx, node, "action");
        case NEKO_ATTR_HTMLFormElement_method: {
            size_t len = 0;
            const char *v = neko_dom_attr(node, "method", &len);
            return v && len ? JS_NewStringLen(ctx, v, len) : JS_NewString(ctx, "get");
        }
        case NEKO_ATTR_HTMLFormElement_name: return neko_reflect_get_str(ctx, this_val, "name", "HTMLFormElement.name");
        case NEKO_ATTR_HTMLFormElement_target: return neko_reflect_get_str(ctx, this_val, "target", "HTMLFormElement.target");
        case NEKO_ATTR_HTMLFormElement_enctype:
        case NEKO_ATTR_HTMLFormElement_encoding: return neko_reflect_get_str(ctx, this_val, "enctype", "HTMLFormElement.enctype");
        case NEKO_ATTR_HTMLFormElement_noValidate: return neko_reflect_get_bool(ctx, this_val, "novalidate", "HTMLFormElement.noValidate");
        case NEKO_ATTR_HTMLFormElement_elements:
            return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_FORM_ELEMENTS, node, NULL, NULL, 0);
        default: {
            lxb_dom_node_t *c;
            uint32_t n = 0;
            for (c = node->first_child; c; c = c->next)
                if (neko_tag_is(c, "input") || neko_tag_is(c, "select") ||
                    neko_tag_is(c, "textarea") || neko_tag_is(c, "button"))
                    n++;
            return JS_NewUint32(ctx, n);
        }
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLButtonElement_type && attr_id <= NEKO_ATTR_HTMLButtonElement_form) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLButtonElement_type: {
            size_t len = 0;
            const char *v = neko_dom_attr(node, "type", &len);
            return v && len ? JS_NewStringLen(ctx, v, len) : JS_NewString(ctx, "submit");
        }
        case NEKO_ATTR_HTMLButtonElement_name: return neko_reflect_get_str(ctx, this_val, "name", "HTMLButtonElement.name");
        case NEKO_ATTR_HTMLButtonElement_value: return neko_reflect_get_str(ctx, this_val, "value", "HTMLButtonElement.value");
        case NEKO_ATTR_HTMLButtonElement_disabled: return neko_reflect_get_bool(ctx, this_val, "disabled", "HTMLButtonElement.disabled");
        default: return neko_form_or_null(js, node);
        }
    }
    if (attr_id == NEKO_ATTR_HTMLLabelElement_htmlFor)
        return neko_reflect_get_str(ctx, this_val, "for", "HTMLLabelElement.htmlFor");
    if (attr_id == NEKO_ATTR_HTMLLabelElement_control || attr_id == NEKO_ATTR_HTMLLabelElement_form) {
        if (attr_id == NEKO_ATTR_HTMLLabelElement_form)
            return neko_form_or_null(js, node);
        {
            size_t len = 0;
            const char *id = neko_dom_attr(node, "for", &len);
            lxb_dom_node_t *found = NULL;
            if (id) {
                /* simple id search in document */
                lxb_dom_node_t *stack[512];
                int sp = 0;
                lxb_dom_node_t *root = lxb_dom_interface_node(neko_js_doc_dom(js));
                if (root && root->first_child) stack[sp++] = root->first_child;
                while (sp > 0) {
                    lxb_dom_node_t *n = stack[--sp];
                    if (n->type == LXB_DOM_NODE_TYPE_ELEMENT) {
                        size_t vl = 0;
                        const char *v = neko_dom_attr(n, "id", &vl);
                        if (v && vl == len && memcmp(v, id, len) == 0) { found = n; break; }
                    }
                    if (n->next && sp < 512) stack[sp++] = n->next;
                    if (n->first_child && sp < 512) stack[sp++] = n->first_child;
                }
            }
            return found ? neko_wrap_node(js, found) : JS_NULL;
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLUListElement_compact && attr_id <= NEKO_ATTR_HTMLUListElement_type)
        return attr_id == NEKO_ATTR_HTMLUListElement_compact ?
               neko_reflect_get_bool(ctx, this_val, "compact", "HTMLUListElement.compact") :
               neko_reflect_get_str(ctx, this_val, "type", "HTMLUListElement.type");
    if (attr_id >= NEKO_ATTR_HTMLOListElement_reversed && attr_id <= NEKO_ATTR_HTMLOListElement_type) {
        if (attr_id == NEKO_ATTR_HTMLOListElement_reversed)
            return neko_reflect_get_bool(ctx, this_val, "reversed", "HTMLOListElement.reversed");
        if (attr_id == NEKO_ATTR_HTMLOListElement_start)
            return neko_reflect_get_long(ctx, this_val, "start", 1, "HTMLOListElement.start");
        return neko_reflect_get_str(ctx, this_val, "type", "HTMLOListElement.type");
    }
    if (attr_id >= NEKO_ATTR_HTMLLIElement_type && attr_id <= NEKO_ATTR_HTMLLIElement_value) {
        if (attr_id == NEKO_ATTR_HTMLLIElement_type)
            return neko_reflect_get_str(ctx, this_val, "type", "HTMLLIElement.type");
        return neko_reflect_get_long(ctx, this_val, "value", 0, "HTMLLIElement.value");
    }
    if (attr_id == NEKO_ATTR_HTMLTableElement_border)
        return neko_reflect_get_str(ctx, this_val, "border", "HTMLTableElement.border");
    if (attr_id == NEKO_ATTR_HTMLTableElement_rows)
        return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_TABLE_ROWS, node, NULL, NULL, 0);
    if (attr_id >= NEKO_ATTR_HTMLCanvasElement_width && attr_id <= NEKO_ATTR_HTMLCanvasElement_height) {
        if (attr_id == NEKO_ATTR_HTMLCanvasElement_width)
            return neko_reflect_get_uint(ctx, this_val, "width", 300, "HTMLCanvasElement.width");
        return neko_reflect_get_uint(ctx, this_val, "height", 150, "HTMLCanvasElement.height");
    }
    if (attr_id >= NEKO_ATTR_HTMLMediaElement_src && attr_id <= NEKO_ATTR_HTMLMediaElement_volume) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLMediaElement_src: return neko_resolved_url(ctx, node, "src");
        case NEKO_ATTR_HTMLMediaElement_controls: return neko_reflect_get_bool(ctx, this_val, "controls", "HTMLMediaElement.controls");
        case NEKO_ATTR_HTMLMediaElement_autoplay: return neko_reflect_get_bool(ctx, this_val, "autoplay", "HTMLMediaElement.autoplay");
        case NEKO_ATTR_HTMLMediaElement_loop: return neko_reflect_get_bool(ctx, this_val, "loop", "HTMLMediaElement.loop");
        case NEKO_ATTR_HTMLMediaElement_muted: return neko_reflect_get_bool(ctx, this_val, "muted", "HTMLMediaElement.muted");
        case NEKO_ATTR_HTMLMediaElement_paused: return JS_TRUE;
        case NEKO_ATTR_HTMLMediaElement_currentTime: return JS_NewFloat64(ctx, 0.0);
        case NEKO_ATTR_HTMLMediaElement_duration: return JS_NewFloat64(ctx, 0.0);
        default: return JS_NewFloat64(ctx, 1.0);
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLVideoElement_width && attr_id <= NEKO_ATTR_HTMLVideoElement_videoHeight) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLVideoElement_width: return neko_reflect_get_uint(ctx, this_val, "width", 0, "HTMLVideoElement.width");
        case NEKO_ATTR_HTMLVideoElement_height: return neko_reflect_get_uint(ctx, this_val, "height", 0, "HTMLVideoElement.height");
        case NEKO_ATTR_HTMLVideoElement_poster: return neko_resolved_url(ctx, node, "poster");
        default: return JS_NewUint32(ctx, 0);
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLSourceElement_src && attr_id <= NEKO_ATTR_HTMLSourceElement_sizes) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLSourceElement_src: return neko_resolved_url(ctx, node, "src");
        case NEKO_ATTR_HTMLSourceElement_type: return neko_reflect_get_str(ctx, this_val, "type", "HTMLSourceElement.type");
        case NEKO_ATTR_HTMLSourceElement_srcset: return neko_reflect_get_str(ctx, this_val, "srcset", "HTMLSourceElement.srcset");
        case NEKO_ATTR_HTMLSourceElement_media: return neko_reflect_get_str(ctx, this_val, "media", "HTMLSourceElement.media");
        default: return neko_reflect_get_str(ctx, this_val, "sizes", "HTMLSourceElement.sizes");
        }
    }
    if (attr_id == NEKO_ATTR_HTMLSlotElement_name)
        return neko_reflect_get_str(ctx, this_val, "name", "HTMLSlotElement.name");
    if (attr_id == NEKO_ATTR_HTMLDivElement_align || attr_id == NEKO_ATTR_HTMLParagraphElement_align)
        return neko_reflect_get_str(ctx, this_val, "align", "HTML*Element.align");
    return JS_UNDEFINED;
}

static JSValue neko_html_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = NULL;
    lxb_dom_element_t *el = neko_html_elem(ctx, this_val, "HTMLElement", &node);
    const char *s;
    size_t len = 0;
    if (!el)
        return JS_EXCEPTION;
    switch (attr_id) {
    case NEKO_ATTR_HTMLElement_title: return neko_reflect_set_str(ctx, this_val, "title", val, "HTMLElement.title");
    case NEKO_ATTR_HTMLElement_lang: return neko_reflect_set_str(ctx, this_val, "lang", val, "HTMLElement.lang");
    case NEKO_ATTR_HTMLElement_dir: return neko_reflect_set_str(ctx, this_val, "dir", val, "HTMLElement.dir");
    case NEKO_ATTR_HTMLElement_hidden: return neko_reflect_set_bool(ctx, this_val, "hidden", val, "HTMLElement.hidden");
    case NEKO_ATTR_HTMLElement_tabIndex: return neko_reflect_set_long(ctx, this_val, "tabindex", val, "HTMLElement.tabIndex");
    case NEKO_ATTR_HTMLElement_accessKey: return neko_reflect_set_str(ctx, this_val, "accesskey", val, "HTMLElement.accessKey");
    case NEKO_ATTR_HTMLElement_draggable: {
        int b = 0;
        if (neko_arg_bool(ctx, val, &b) < 0) return JS_EXCEPTION;
        if (neko_elem_set_attr_str(ctx, this_val, "draggable", b ? "true" : "false", b ? 4 : 5, "HTMLElement.draggable") < 0)
            return JS_EXCEPTION;
        return JS_UNDEFINED;
    }
    case NEKO_ATTR_HTMLElement_contentEditable:
        return neko_reflect_set_str(ctx, this_val, "contenteditable", val, "HTMLElement.contentEditable");
    case NEKO_ATTR_HTMLElement_innerText:
    case NEKO_ATTR_HTMLElement_outerText: {
        if (neko_arg_string(ctx, val, &s, &len) < 0)
            return JS_EXCEPTION;
        if (attr_id == NEKO_ATTR_HTMLElement_innerText) {
            if (neko_node_set_text_content(ctx, node, s, len) < 0) {
                JS_FreeCString(ctx, s);
                return JS_EXCEPTION;
            }
        } else if (node->parent) {
            lxb_dom_node_t *parent = node->parent;
            lxb_dom_text_t *tn = lxb_dom_document_create_text_node(node->owner_document,
                                                                    (const lxb_char_t *)s, len);
            if (tn) {
                lxb_dom_node_t *t = lxb_dom_interface_node(tn);
                lxb_dom_node_insert_before(node, t);
                lxb_dom_node_remove(node);
                neko_mutation_notify(js, parent, 0, NULL, NULL);
            }
        }
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    NEKO_HTML_HANDLERS(NEKO_H_SET)
    default:
        break;
    }
    /* concrete interfaces */
    if (attr_id == NEKO_ATTR_HTMLHtmlElement_version)
        return neko_reflect_set_str(ctx, this_val, "version", val, "HTMLHtmlElement.version");
    if (attr_id == NEKO_ATTR_HTMLTitleElement_text) {
        if (neko_arg_string(ctx, val, &s, &len) < 0) return JS_EXCEPTION;
        neko_node_set_text_content(ctx, node, s, len);
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    if (attr_id >= NEKO_ATTR_HTMLMetaElement_name && attr_id <= NEKO_ATTR_HTMLMetaElement_scheme) {
        const char *an = attr_id == NEKO_ATTR_HTMLMetaElement_name ? "name" :
                         attr_id == NEKO_ATTR_HTMLMetaElement_content ? "content" :
                         attr_id == NEKO_ATTR_HTMLMetaElement_httpEquiv ? "http-equiv" : "scheme";
        return neko_reflect_set_str(ctx, this_val, an, val, "HTMLMetaElement");
    }
    if (attr_id >= NEKO_ATTR_HTMLLinkElement_href && attr_id <= NEKO_ATTR_HTMLLinkElement_hreflang) {
        if (attr_id == NEKO_ATTR_HTMLLinkElement_disabled)
            return neko_reflect_set_bool(ctx, this_val, "disabled", val, "HTMLLinkElement.disabled");
        {
            const char *an = attr_id == NEKO_ATTR_HTMLLinkElement_href ? "href" :
                             attr_id == NEKO_ATTR_HTMLLinkElement_rel ? "rel" :
                             attr_id == NEKO_ATTR_HTMLLinkElement_type ? "type" :
                             attr_id == NEKO_ATTR_HTMLLinkElement_media ? "media" :
                             attr_id == NEKO_ATTR_HTMLLinkElement_as ? "as" :
                             attr_id == NEKO_ATTR_HTMLLinkElement_crossOrigin ? "crossorigin" :
                             attr_id == NEKO_ATTR_HTMLLinkElement_sizes ? "sizes" : "hreflang";
            return neko_reflect_set_str(ctx, this_val, an, val, "HTMLLinkElement");
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLStyleElement_media && attr_id <= NEKO_ATTR_HTMLStyleElement_disabled) {
        if (attr_id == NEKO_ATTR_HTMLStyleElement_disabled)
            return neko_reflect_set_bool(ctx, this_val, "disabled", val, "HTMLStyleElement.disabled");
        return neko_reflect_set_str(ctx, this_val,
                                    attr_id == NEKO_ATTR_HTMLStyleElement_media ? "media" : "type",
                                    val, "HTMLStyleElement");
    }
    if (attr_id >= NEKO_ATTR_HTMLScriptElement_src && attr_id <= NEKO_ATTR_HTMLScriptElement_charset) {
        if (attr_id == NEKO_ATTR_HTMLScriptElement_text) {
            if (neko_arg_string(ctx, val, &s, &len) < 0) return JS_EXCEPTION;
            neko_node_set_text_content(ctx, node, s, len);
            JS_FreeCString(ctx, s);
            return JS_UNDEFINED;
        }
        if (attr_id == NEKO_ATTR_HTMLScriptElement_async)
            return neko_reflect_set_bool(ctx, this_val, "async", val, "HTMLScriptElement.async");
        if (attr_id == NEKO_ATTR_HTMLScriptElement_defer)
            return neko_reflect_set_bool(ctx, this_val, "defer", val, "HTMLScriptElement.defer");
        if (attr_id == NEKO_ATTR_HTMLScriptElement_noModule)
            return neko_reflect_set_bool(ctx, this_val, "nomodule", val, "HTMLScriptElement.noModule");
        {
            const char *an = attr_id == NEKO_ATTR_HTMLScriptElement_src ? "src" :
                             attr_id == NEKO_ATTR_HTMLScriptElement_type ? "type" :
                             attr_id == NEKO_ATTR_HTMLScriptElement_crossOrigin ? "crossorigin" : "charset";
            return neko_reflect_set_str(ctx, this_val, an, val, "HTMLScriptElement");
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLIFrameElement_src && attr_id <= NEKO_ATTR_HTMLIFrameElement_loading) {
        const char *an = attr_id == NEKO_ATTR_HTMLIFrameElement_src ? "src" :
                         attr_id == NEKO_ATTR_HTMLIFrameElement_srcdoc ? "srcdoc" :
                         attr_id == NEKO_ATTR_HTMLIFrameElement_name ? "name" :
                         attr_id == NEKO_ATTR_HTMLIFrameElement_width ? "width" :
                         attr_id == NEKO_ATTR_HTMLIFrameElement_height ? "height" :
                         attr_id == NEKO_ATTR_HTMLIFrameElement_allow ? "allow" : "loading";
        return neko_reflect_set_str(ctx, this_val, an, val, "HTMLIFrameElement");
    }
    if (attr_id >= NEKO_ATTR_HTMLAnchorElement_href && attr_id <= NEKO_ATTR_HTMLAnchorElement_type) {
        const char *an = attr_id == NEKO_ATTR_HTMLAnchorElement_href ? "href" :
                         attr_id == NEKO_ATTR_HTMLAnchorElement_target ? "target" :
                         attr_id == NEKO_ATTR_HTMLAnchorElement_download ? "download" :
                         attr_id == NEKO_ATTR_HTMLAnchorElement_rel ? "rel" :
                         attr_id == NEKO_ATTR_HTMLAnchorElement_hreflang ? "hreflang" : "type";
        return neko_reflect_set_str(ctx, this_val, an, val, "HTMLAnchorElement");
    }
    if (attr_id >= NEKO_ATTR_HTMLImageElement_src && attr_id <= NEKO_ATTR_HTMLImageElement_referrerPolicy) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLImageElement_src: {
            JSValue r = neko_reflect_set_str(ctx, this_val, "src", val, "HTMLImageElement.src");
            if (!JS_IsException(r)) {
                size_t slen = 0;
                const char *sv = neko_dom_attr(node, "src", &slen);
                if (sv && slen > 0) {
                    neko_img_load_ctx_t *ic = (neko_img_load_ctx_t *)calloc(1, sizeof(*ic));
                    if (ic) {
                        ic->hold_idx = neko_hold(js, "img_load", this_val);
                        ic->ok = neko_img_src_supported(sv, slen);
                        if (ic->hold_idx < 0 ||
                            neko_task_post(js, neko_img_load_run, neko_img_load_free, ic, "img-load") != 0) {
                            if (ic->hold_idx >= 0)
                                neko_unhold(js, "img_load", ic->hold_idx);
                            free(ic);
                        }
                    }
                }
            }
            return r;
        }
        case NEKO_ATTR_HTMLImageElement_alt: return neko_reflect_set_str(ctx, this_val, "alt", val, "HTMLImageElement.alt");
        case NEKO_ATTR_HTMLImageElement_width: return neko_reflect_set_uint(ctx, this_val, "width", val, "HTMLImageElement.width");
        case NEKO_ATTR_HTMLImageElement_height: return neko_reflect_set_uint(ctx, this_val, "height", val, "HTMLImageElement.height");
        case NEKO_ATTR_HTMLImageElement_decoding: return neko_reflect_set_str(ctx, this_val, "decoding", val, "HTMLImageElement.decoding");
        case NEKO_ATTR_HTMLImageElement_loading: return neko_reflect_set_str(ctx, this_val, "loading", val, "HTMLImageElement.loading");
        case NEKO_ATTR_HTMLImageElement_crossOrigin: return neko_reflect_set_str(ctx, this_val, "crossorigin", val, "HTMLImageElement.crossOrigin");
        case NEKO_ATTR_HTMLImageElement_useMap: return neko_reflect_set_str(ctx, this_val, "usemap", val, "HTMLImageElement.useMap");
        case NEKO_ATTR_HTMLImageElement_isMap: return neko_reflect_set_bool(ctx, this_val, "ismap", val, "HTMLImageElement.isMap");
        case NEKO_ATTR_HTMLImageElement_referrerPolicy: return neko_reflect_set_str(ctx, this_val, "referrerpolicy", val, "HTMLImageElement.referrerPolicy");
        default: return JS_UNDEFINED;
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLInputElement_type && attr_id <= NEKO_ATTR_HTMLInputElement_selectionDirection) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLInputElement_type: return neko_reflect_set_str(ctx, this_val, "type", val, "HTMLInputElement.type");
        case NEKO_ATTR_HTMLInputElement_name: return neko_reflect_set_str(ctx, this_val, "name", val, "HTMLInputElement.name");
        case NEKO_ATTR_HTMLInputElement_value:
        case NEKO_ATTR_HTMLInputElement_defaultValue: return neko_reflect_set_str(ctx, this_val, "value", val, "HTMLInputElement.value");
        case NEKO_ATTR_HTMLInputElement_checked:
        case NEKO_ATTR_HTMLInputElement_defaultChecked: return neko_reflect_set_bool(ctx, this_val, "checked", val, "HTMLInputElement.checked");
        case NEKO_ATTR_HTMLInputElement_placeholder: return neko_reflect_set_str(ctx, this_val, "placeholder", val, "HTMLInputElement.placeholder");
        case NEKO_ATTR_HTMLInputElement_disabled: return neko_reflect_set_bool(ctx, this_val, "disabled", val, "HTMLInputElement.disabled");
        case NEKO_ATTR_HTMLInputElement_readOnly: return neko_reflect_set_bool(ctx, this_val, "readonly", val, "HTMLInputElement.readOnly");
        case NEKO_ATTR_HTMLInputElement_required: return neko_reflect_set_bool(ctx, this_val, "required", val, "HTMLInputElement.required");
        case NEKO_ATTR_HTMLInputElement_maxLength: return neko_reflect_set_long(ctx, this_val, "maxlength", val, "HTMLInputElement.maxLength");
        case NEKO_ATTR_HTMLInputElement_minLength: return neko_reflect_set_long(ctx, this_val, "minlength", val, "HTMLInputElement.minLength");
        case NEKO_ATTR_HTMLInputElement_size: return neko_reflect_set_uint(ctx, this_val, "size", val, "HTMLInputElement.size");
        case NEKO_ATTR_HTMLInputElement_multiple: return neko_reflect_set_bool(ctx, this_val, "multiple", val, "HTMLInputElement.multiple");
        case NEKO_ATTR_HTMLInputElement_accept: return neko_reflect_set_str(ctx, this_val, "accept", val, "HTMLInputElement.accept");
        case NEKO_ATTR_HTMLInputElement_autocomplete: return neko_reflect_set_str(ctx, this_val, "autocomplete", val, "HTMLInputElement.autocomplete");
        case NEKO_ATTR_HTMLInputElement_min: return neko_reflect_set_str(ctx, this_val, "min", val, "HTMLInputElement.min");
        case NEKO_ATTR_HTMLInputElement_max: return neko_reflect_set_str(ctx, this_val, "max", val, "HTMLInputElement.max");
        case NEKO_ATTR_HTMLInputElement_step: return neko_reflect_set_str(ctx, this_val, "step", val, "HTMLInputElement.step");
        case NEKO_ATTR_HTMLInputElement_pattern: return neko_reflect_set_str(ctx, this_val, "pattern", val, "HTMLInputElement.pattern");
        default: return JS_UNDEFINED;
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLTextAreaElement_name && attr_id <= NEKO_ATTR_HTMLTextAreaElement_selectionDirection) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLTextAreaElement_value:
        case NEKO_ATTR_HTMLTextAreaElement_defaultValue: {
            if (neko_arg_string(ctx, val, &s, &len) < 0) return JS_EXCEPTION;
            neko_node_set_text_content(ctx, node, s, len);
            JS_FreeCString(ctx, s);
            return JS_UNDEFINED;
        }
        case NEKO_ATTR_HTMLTextAreaElement_name: return neko_reflect_set_str(ctx, this_val, "name", val, "HTMLTextAreaElement.name");
        case NEKO_ATTR_HTMLTextAreaElement_placeholder: return neko_reflect_set_str(ctx, this_val, "placeholder", val, "HTMLTextAreaElement.placeholder");
        case NEKO_ATTR_HTMLTextAreaElement_disabled: return neko_reflect_set_bool(ctx, this_val, "disabled", val, "HTMLTextAreaElement.disabled");
        case NEKO_ATTR_HTMLTextAreaElement_readOnly: return neko_reflect_set_bool(ctx, this_val, "readonly", val, "HTMLTextAreaElement.readOnly");
        case NEKO_ATTR_HTMLTextAreaElement_required: return neko_reflect_set_bool(ctx, this_val, "required", val, "HTMLTextAreaElement.required");
        case NEKO_ATTR_HTMLTextAreaElement_rows: return neko_reflect_set_uint(ctx, this_val, "rows", val, "HTMLTextAreaElement.rows");
        case NEKO_ATTR_HTMLTextAreaElement_cols: return neko_reflect_set_uint(ctx, this_val, "cols", val, "HTMLTextAreaElement.cols");
        case NEKO_ATTR_HTMLTextAreaElement_maxLength: return neko_reflect_set_long(ctx, this_val, "maxlength", val, "HTMLTextAreaElement.maxLength");
        default: return JS_UNDEFINED;
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLSelectElement_name && attr_id <= NEKO_ATTR_HTMLSelectElement_required) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLSelectElement_name: return neko_reflect_set_str(ctx, this_val, "name", val, "HTMLSelectElement.name");
        case NEKO_ATTR_HTMLSelectElement_disabled: return neko_reflect_set_bool(ctx, this_val, "disabled", val, "HTMLSelectElement.disabled");
        case NEKO_ATTR_HTMLSelectElement_multiple: return neko_reflect_set_bool(ctx, this_val, "multiple", val, "HTMLSelectElement.multiple");
        case NEKO_ATTR_HTMLSelectElement_size: return neko_reflect_set_uint(ctx, this_val, "size", val, "HTMLSelectElement.size");
        case NEKO_ATTR_HTMLSelectElement_required: return neko_reflect_set_bool(ctx, this_val, "required", val, "HTMLSelectElement.required");
        default: return JS_UNDEFINED;
        }
    }
    if (attr_id == NEKO_ATTR_HTMLSelectElement_value) {
        lxb_dom_node_t *opts[256];
        int n = 0, i;
        if (neko_arg_string(ctx, val, &s, &len) < 0) return JS_EXCEPTION;
        neko_select_collect_options(node, opts, 256, &n);
        for (i = 0; i < n; i++) {
            size_t vl = 0;
            const char *ov = neko_dom_attr(opts[i], "value", &vl);
            if (!ov) {
                JSValue t = neko_option_text(ctx, opts[i]);
                char *ts = neko_value_to_utf8(ctx, t, &vl);
                JS_FreeValue(ctx, t);
                if (ts && vl == len && memcmp(ts, s, len) == 0) {
                    lxb_dom_element_set_attribute(lxb_dom_interface_element(opts[i]),
                        (const lxb_char_t *)"selected", 8, (const lxb_char_t *)"", 0);
                }
                free(ts);
            } else if (vl == len && memcmp(ov, s, len) == 0) {
                lxb_dom_element_set_attribute(lxb_dom_interface_element(opts[i]),
                    (const lxb_char_t *)"selected", 8, (const lxb_char_t *)"", 0);
            } else {
                lxb_dom_element_remove_attribute(lxb_dom_interface_element(opts[i]),
                    (const lxb_char_t *)"selected", 8);
            }
        }
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    if (attr_id == NEKO_ATTR_HTMLSelectElement_selectedIndex) {
        lxb_dom_node_t *opts[256];
        int n = 0, i;
        int32_t idx = -1;
        if (neko_arg_i32(ctx, val, &idx) < 0) return JS_EXCEPTION;
        neko_select_collect_options(node, opts, 256, &n);
        for (i = 0; i < n; i++) {
            if (i == idx)
                lxb_dom_element_set_attribute(lxb_dom_interface_element(opts[i]),
                    (const lxb_char_t *)"selected", 8, (const lxb_char_t *)"", 0);
            else
                lxb_dom_element_remove_attribute(lxb_dom_interface_element(opts[i]),
                    (const lxb_char_t *)"selected", 8);
        }
        return JS_UNDEFINED;
    }
    if (attr_id >= NEKO_ATTR_HTMLOptionElement_value && attr_id <= NEKO_ATTR_HTMLOptionElement_defaultSelected) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLOptionElement_value: return neko_reflect_set_str(ctx, this_val, "value", val, "HTMLOptionElement.value");
        case NEKO_ATTR_HTMLOptionElement_text: {
            if (neko_arg_string(ctx, val, &s, &len) < 0) return JS_EXCEPTION;
            neko_node_set_text_content(ctx, node, s, len);
            JS_FreeCString(ctx, s);
            return JS_UNDEFINED;
        }
        case NEKO_ATTR_HTMLOptionElement_label: return neko_reflect_set_str(ctx, this_val, "label", val, "HTMLOptionElement.label");
        case NEKO_ATTR_HTMLOptionElement_selected:
        case NEKO_ATTR_HTMLOptionElement_defaultSelected: {
            int b = 0;
            if (neko_arg_bool(ctx, val, &b) < 0) return JS_EXCEPTION;
            if (b) {
                lxb_dom_node_t *p = node->parent;
                while (p && !neko_tag_is(p, "select")) p = p->parent;
                if (p && !lxb_dom_element_has_attribute(lxb_dom_interface_element(p),
                                                        (const lxb_char_t *)"multiple", 8)) {
                    lxb_dom_node_t *opts[256];
                    int n = 0, i;
                    neko_select_collect_options(p, opts, 256, &n);
                    for (i = 0; i < n; i++)
                        lxb_dom_element_remove_attribute(lxb_dom_interface_element(opts[i]),
                                                         (const lxb_char_t *)"selected", 8);
                }
            }
            if (b)
                neko_dom_set_attr(js, node, "selected", "", 0);
            else if (lxb_dom_element_has_attribute(el, (const lxb_char_t *)"selected", 8)) {
                lxb_dom_element_remove_attribute(el, (const lxb_char_t *)"selected", 8);
                neko_mutation_notify(js, node, 1, "selected", NULL);
            }
            return JS_UNDEFINED;
        }
        default: return JS_UNDEFINED;
        }
    }
    if (attr_id == NEKO_ATTR_HTMLOptionElement_disabled)
        return neko_reflect_set_bool(ctx, this_val, "disabled", val, "HTMLOptionElement.disabled");
    if (attr_id >= NEKO_ATTR_HTMLFormElement_action && attr_id <= NEKO_ATTR_HTMLFormElement_noValidate) {
        if (attr_id == NEKO_ATTR_HTMLFormElement_noValidate)
            return neko_reflect_set_bool(ctx, this_val, "novalidate", val, "HTMLFormElement.noValidate");
        {
            const char *an = attr_id == NEKO_ATTR_HTMLFormElement_action ? "action" :
                             attr_id == NEKO_ATTR_HTMLFormElement_method ? "method" :
                             attr_id == NEKO_ATTR_HTMLFormElement_name ? "name" :
                             attr_id == NEKO_ATTR_HTMLFormElement_target ? "target" : "enctype";
            return neko_reflect_set_str(ctx, this_val, an, val, "HTMLFormElement");
        }
    }
    if (attr_id >= NEKO_ATTR_HTMLButtonElement_type && attr_id <= NEKO_ATTR_HTMLButtonElement_disabled) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLButtonElement_type: return neko_reflect_set_str(ctx, this_val, "type", val, "HTMLButtonElement.type");
        case NEKO_ATTR_HTMLButtonElement_name: return neko_reflect_set_str(ctx, this_val, "name", val, "HTMLButtonElement.name");
        case NEKO_ATTR_HTMLButtonElement_value: return neko_reflect_set_str(ctx, this_val, "value", val, "HTMLButtonElement.value");
        default: return neko_reflect_set_bool(ctx, this_val, "disabled", val, "HTMLButtonElement.disabled");
        }
    }
    if (attr_id == NEKO_ATTR_HTMLLabelElement_htmlFor)
        return neko_reflect_set_str(ctx, this_val, "for", val, "HTMLLabelElement.htmlFor");
    if (attr_id == NEKO_ATTR_HTMLUListElement_compact)
        return neko_reflect_set_bool(ctx, this_val, "compact", val, "HTMLUListElement.compact");
    if (attr_id == NEKO_ATTR_HTMLUListElement_type)
        return neko_reflect_set_str(ctx, this_val, "type", val, "HTMLUListElement.type");
    if (attr_id == NEKO_ATTR_HTMLOListElement_reversed)
        return neko_reflect_set_bool(ctx, this_val, "reversed", val, "HTMLOListElement.reversed");
    if (attr_id == NEKO_ATTR_HTMLOListElement_start)
        return neko_reflect_set_long(ctx, this_val, "start", val, "HTMLOListElement.start");
    if (attr_id == NEKO_ATTR_HTMLOListElement_type)
        return neko_reflect_set_str(ctx, this_val, "type", val, "HTMLOListElement.type");
    if (attr_id == NEKO_ATTR_HTMLLIElement_type)
        return neko_reflect_set_str(ctx, this_val, "type", val, "HTMLLIElement.type");
    if (attr_id == NEKO_ATTR_HTMLLIElement_value)
        return neko_reflect_set_long(ctx, this_val, "value", val, "HTMLLIElement.value");
    if (attr_id == NEKO_ATTR_HTMLTableElement_border)
        return neko_reflect_set_str(ctx, this_val, "border", val, "HTMLTableElement.border");
    if (attr_id == NEKO_ATTR_HTMLCanvasElement_width)
        return neko_reflect_set_uint(ctx, this_val, "width", val, "HTMLCanvasElement.width");
    if (attr_id == NEKO_ATTR_HTMLCanvasElement_height)
        return neko_reflect_set_uint(ctx, this_val, "height", val, "HTMLCanvasElement.height");
    if (attr_id >= NEKO_ATTR_HTMLMediaElement_src && attr_id <= NEKO_ATTR_HTMLMediaElement_volume) {
        switch (attr_id) {
        case NEKO_ATTR_HTMLMediaElement_src: return neko_reflect_set_str(ctx, this_val, "src", val, "HTMLMediaElement.src");
        case NEKO_ATTR_HTMLMediaElement_controls: return neko_reflect_set_bool(ctx, this_val, "controls", val, "HTMLMediaElement.controls");
        case NEKO_ATTR_HTMLMediaElement_autoplay: return neko_reflect_set_bool(ctx, this_val, "autoplay", val, "HTMLMediaElement.autoplay");
        case NEKO_ATTR_HTMLMediaElement_loop: return neko_reflect_set_bool(ctx, this_val, "loop", val, "HTMLMediaElement.loop");
        case NEKO_ATTR_HTMLMediaElement_muted: return neko_reflect_set_bool(ctx, this_val, "muted", val, "HTMLMediaElement.muted");
        default: return JS_UNDEFINED;
        }
    }
    if (attr_id == NEKO_ATTR_HTMLVideoElement_width)
        return neko_reflect_set_uint(ctx, this_val, "width", val, "HTMLVideoElement.width");
    if (attr_id == NEKO_ATTR_HTMLVideoElement_height)
        return neko_reflect_set_uint(ctx, this_val, "height", val, "HTMLVideoElement.height");
    if (attr_id == NEKO_ATTR_HTMLVideoElement_poster)
        return neko_reflect_set_str(ctx, this_val, "poster", val, "HTMLVideoElement.poster");
    if (attr_id == NEKO_ATTR_HTMLSourceElement_src)
        return neko_reflect_set_str(ctx, this_val, "src", val, "HTMLSourceElement.src");
    if (attr_id == NEKO_ATTR_HTMLSourceElement_type)
        return neko_reflect_set_str(ctx, this_val, "type", val, "HTMLSourceElement.type");
    if (attr_id == NEKO_ATTR_HTMLSourceElement_srcset)
        return neko_reflect_set_str(ctx, this_val, "srcset", val, "HTMLSourceElement.srcset");
    if (attr_id == NEKO_ATTR_HTMLSourceElement_media)
        return neko_reflect_set_str(ctx, this_val, "media", val, "HTMLSourceElement.media");
    if (attr_id == NEKO_ATTR_HTMLSourceElement_sizes)
        return neko_reflect_set_str(ctx, this_val, "sizes", val, "HTMLSourceElement.sizes");
    if (attr_id == NEKO_ATTR_HTMLSlotElement_name)
        return neko_reflect_set_str(ctx, this_val, "name", val, "HTMLSlotElement.name");
    if (attr_id == NEKO_ATTR_HTMLDivElement_align || attr_id == NEKO_ATTR_HTMLParagraphElement_align)
        return neko_reflect_set_str(ctx, this_val, "align", val, "HTML*Element.align");
    return JS_UNDEFINED;
}

static JSValue neko_html_play(JSContext *ctx)
{
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    JSValue r;
    if (JS_IsException(promise))
        return promise;
    r = JS_Call(ctx, funcs[0], JS_UNDEFINED, 0, NULL);
    if (!JS_IsException(r))
        JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

JSValue neko_method_html(JSContext *ctx, JSValueConst this_val, int method_id,
                         int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *node = NULL;
    lxb_dom_element_t *el = neko_html_elem(ctx, this_val, "HTMLElement method", &node);
    if (!el)
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_HTMLElement_focus: return neko_html_focus(ctx, this_val, 1);
    case NEKO_M_HTMLElement_blur: return neko_html_focus(ctx, this_val, 0);
    case NEKO_M_HTMLElement_click: return neko_html_click(ctx, this_val);
    case NEKO_M_HTMLInputElement_focus: return neko_html_focus(ctx, this_val, 1);
    case NEKO_M_HTMLInputElement_blur: return neko_html_focus(ctx, this_val, 0);
    case NEKO_M_HTMLInputElement_click: return neko_html_click(ctx, this_val);
    case NEKO_M_HTMLInputElement_select:
    case NEKO_M_HTMLInputElement_setSelectionRange:
        return JS_UNDEFINED;
    case NEKO_M_HTMLInputElement_checkValidity:
    case NEKO_M_HTMLInputElement_reportValidity:
        return JS_TRUE;
    case NEKO_M_HTMLInputElement_setCustomValidity:
        return JS_UNDEFINED;
    case NEKO_M_HTMLTextAreaElement_focus: return neko_html_focus(ctx, this_val, 1);
    case NEKO_M_HTMLTextAreaElement_blur: return neko_html_focus(ctx, this_val, 0);
    case NEKO_M_HTMLSelectElement_add: {
        lxb_dom_node_t *child = NULL, *before = NULL;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &child, 0) < 0)
            return JS_ThrowTypeError(ctx, "HTMLSelectElement.add: argument is not an Element");
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            if (neko_arg_node(ctx, argv[1], &before, 1) < 0)
                return JS_EXCEPTION;
        }
        if (before && before->parent == node)
            lxb_dom_node_insert_before(before, child);
        else
            lxb_dom_node_insert_child(node, child);
        neko_mutation_notify(js, node, 0, NULL, NULL);
        return JS_UNDEFINED;
    }
    case NEKO_M_HTMLSelectElement_remove: {
        if (argc == 0 || neko_is_nullish(argv[0])) {
            if (node->parent)
                neko_node_detach(js, node);
            return JS_UNDEFINED;
        }
        {
            lxb_dom_node_t *opts[256];
            int n = 0;
            int32_t idx = -1;
            if (neko_arg_i32(ctx, argv[0], &idx) < 0) return JS_EXCEPTION;
            neko_select_collect_options(node, opts, 256, &n);
            if (idx >= 0 && idx < n) {
                lxb_dom_node_t *parent = opts[idx]->parent;
                lxb_dom_node_remove(opts[idx]);
                if (parent) neko_mutation_notify(js, parent, 0, NULL, NULL);
            }
        }
        return JS_UNDEFINED;
    }
    case NEKO_M_HTMLSelectElement_item: {
        lxb_dom_node_t *opts[256];
        int n = 0;
        uint32_t idx = 0;
        if (argc > 0 && neko_arg_u32(ctx, argv[0], &idx) < 0) return JS_EXCEPTION;
        neko_select_collect_options(node, opts, 256, &n);
        return (int)idx < n ? neko_wrap_node(js, opts[idx]) : JS_NULL;
    }
    case NEKO_M_HTMLSelectElement_namedItem: {
        const char *name;
        lxb_dom_node_t *opts[256];
        int n = 0, i;
        if (argc < 1) return JS_NULL;
        if (neko_arg_string(ctx, argv[0], &name, NULL) < 0) return JS_EXCEPTION;
        neko_select_collect_options(node, opts, 256, &n);
        for (i = 0; i < n; i++) {
            size_t l = 0;
            const char *v = neko_dom_attr(opts[i], "id", &l);
            if (!v) v = neko_dom_attr(opts[i], "name", &l);
            if (v && strlen(name) == l && memcmp(v, name, l) == 0) {
                JS_FreeCString(ctx, name);
                return neko_wrap_node(js, opts[i]);
            }
        }
        JS_FreeCString(ctx, name);
        return JS_NULL;
    }
    case NEKO_M_HTMLFormElement_submit:
    case NEKO_M_HTMLFormElement_requestSubmit:
    case NEKO_M_HTMLFormElement_reset:
        return JS_UNDEFINED;
    case NEKO_M_HTMLFormElement_checkValidity:
    case NEKO_M_HTMLFormElement_reportValidity:
    case NEKO_M_HTMLButtonElement_checkValidity:
    case NEKO_M_HTMLButtonElement_reportValidity:
        return JS_TRUE;
    case NEKO_M_HTMLButtonElement_click: return neko_html_click(ctx, this_val);
    case NEKO_M_HTMLButtonElement_focus: return neko_html_focus(ctx, this_val, 1);
    case NEKO_M_HTMLButtonElement_blur: return neko_html_focus(ctx, this_val, 0);
    case NEKO_M_HTMLButtonElement_setCustomValidity:
        return JS_UNDEFINED;
    case NEKO_M_HTMLTableElement_insertRow: {
        int32_t idx = -1;
        lxb_dom_node_t *tr, *parent;
        if (argc > 0 && neko_arg_i32(ctx, argv[0], &idx) < 0) return JS_EXCEPTION;
        tr = lxb_dom_interface_node(lxb_dom_document_create_element(
            node->owner_document, (const lxb_char_t *)"tr", 2, NULL));
        if (!tr)
            return JS_ThrowInternalError(ctx, "insertRow failed");
        {
            lxb_dom_node_t *tbody = NULL, *c;
            for (c = node->first_child; c; c = c->next)
                if (neko_tag_is(c, "tbody")) { tbody = c; break; }
            parent = tbody ? tbody : node;
        }
        if (idx >= 0) {
            lxb_dom_node_t *c = parent->first_child;
            while (c && idx-- > 0) c = c->next;
            if (c) lxb_dom_node_insert_before(c, tr);
            else lxb_dom_node_insert_child(parent, tr);
        } else {
            lxb_dom_node_insert_child(parent, tr);
        }
        neko_mutation_notify(js, parent, 0, NULL, NULL);
        return neko_wrap_node(js, tr);
    }
    case NEKO_M_HTMLTableElement_deleteRow: {
        lxb_dom_node_t *rows[512];
        neko_collection_t coll;
        int32_t idx;
        lxb_dom_node_t *c;
        int n = 0;
        if (argc < 1 || neko_arg_i32(ctx, argv[0], &idx) < 0)
            return JS_ThrowTypeError(ctx, "deleteRow: 1 argument required");
        memset(&coll, 0, sizeof(coll));
        coll.kind = NEKO_COLL_TABLE_ROWS;
        coll.root = node;
        for (c = node->first_child; c; c = c->next) {
            lxb_dom_node_t *t;
            if (neko_tag_is(c, "tr") && n < 512) rows[n++] = c;
            for (t = c->first_child; t; t = t->next)
                if (neko_tag_is(t, "tr") && n < 512) rows[n++] = t;
        }
        if (idx < 0 || idx >= n)
            return neko_dom_error(ctx, "IndexSizeError", "The index is outside the range of rows");
        {
            lxb_dom_node_t *parent = rows[idx]->parent;
            lxb_dom_node_remove(rows[idx]);
            if (parent) neko_mutation_notify(js, parent, 0, NULL, NULL);
        }
        return JS_UNDEFINED;
    }
    case NEKO_M_HTMLCanvasElement_getContext:
        return JS_NULL;
    case NEKO_M_HTMLCanvasElement_toDataURL:
        return JS_NewString(ctx, "data:image/png;base64,");
    case NEKO_M_HTMLMediaElement_play:
        return neko_html_play(ctx);
    case NEKO_M_HTMLMediaElement_pause:
    case NEKO_M_HTMLMediaElement_load:
        return JS_UNDEFINED;
    case NEKO_M_HTMLSlotElement_assignedNodes:
    case NEKO_M_HTMLSlotElement_assignedElements: {
        JSValue arr = JS_NewArray(ctx);
        lxb_dom_node_t *c;
        uint32_t n = 0;
        for (c = node->first_child; c; c = c->next) {
            if (method_id == NEKO_M_HTMLSlotElement_assignedElements &&
                c->type != LXB_DOM_NODE_TYPE_ELEMENT)
                continue;
            JS_SetPropertyUint32(ctx, arr, n++, neko_wrap_node(js, c));
        }
        return arr;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown HTML method %d", method_id);
}

JSValue neko_attr_get_html(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    return neko_html_attr_get(ctx, this_val, attr_id);
}

JSValue neko_attr_set_html(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    return neko_html_attr_set(ctx, this_val, attr_id, val);
}
