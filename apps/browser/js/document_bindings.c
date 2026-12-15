/* ==========================================================================
 * Neko Browse v3 - Document bindings.
 * ==========================================================================
 */
#include "neko_js_internal.h"

static lxb_dom_document_t *neko_doc_this(JSContext *ctx, JSValueConst this_val, const char *what)
{
    return neko_this_document_node(ctx, this_val, what);
}

static lxb_dom_node_t *neko_doc_node(neko_js_t *js)
{
    return js && js->doc ? lxb_dom_interface_node(js->doc) : NULL;
}

static lxb_dom_node_t *neko_find_by_id(lxb_dom_node_t *root, const char *id, size_t len)
{
    lxb_dom_node_t **stack;
    size_t sp = 0, cap = 64;
    lxb_dom_node_t *found = NULL;
    if (!root)
        return NULL;
    stack = (lxb_dom_node_t **)malloc(cap * sizeof(*stack));
    if (!stack)
        return NULL;
    if (root->first_child)
        stack[sp++] = root->first_child;
    while (sp > 0) {
        lxb_dom_node_t *n = stack[--sp];
        if (n->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            size_t vl = 0;
            const char *v = neko_dom_attr(n, "id", &vl);
            if (v && vl == len && memcmp(v, id, len) == 0) {
                found = n;
                break;
            }
        }
        if (n->next) {
            if (sp >= cap) {
                lxb_dom_node_t **p;
                cap *= 2;
                p = (lxb_dom_node_t **)realloc(stack, cap * sizeof(*stack));
                if (!p) break;
                stack = p;
            }
            stack[sp++] = n->next;
        }
        if (n->first_child) {
            if (sp >= cap) {
                lxb_dom_node_t **p;
                cap *= 2;
                p = (lxb_dom_node_t **)realloc(stack, cap * sizeof(*stack));
                if (!p) break;
                stack = p;
            }
            stack[sp++] = n->first_child;
        }
    }
    free(stack);
    return found;
}

static lxb_dom_node_t *neko_find_first_tag(lxb_dom_node_t *root, const char *tag)
{
    lxb_dom_node_t **stack;
    size_t sp = 0, cap = 64;
    lxb_dom_node_t *found = NULL;
    if (!root)
        return NULL;
    stack = (lxb_dom_node_t **)malloc(cap * sizeof(*stack));
    if (!stack)
        return NULL;
    if (root->first_child)
        stack[sp++] = root->first_child;
    while (sp > 0) {
        lxb_dom_node_t *n = stack[--sp];
        if (n->type == LXB_DOM_NODE_TYPE_ELEMENT && neko_tag_is(n, tag)) {
            found = n;
            break;
        }
        if (n->next) {
            if (sp >= cap) {
                lxb_dom_node_t **p;
                cap *= 2;
                p = (lxb_dom_node_t **)realloc(stack, cap * sizeof(*stack));
                if (!p) break;
                stack = p;
            }
            stack[sp++] = n->next;
        }
        if (n->first_child) {
            if (sp >= cap) {
                lxb_dom_node_t **p;
                cap *= 2;
                p = (lxb_dom_node_t **)realloc(stack, cap * sizeof(*stack));
                if (!p) break;
                stack = p;
            }
            stack[sp++] = n->first_child;
        }
    }
    free(stack);
    return found;
}

static void neko_cookie_set(neko_js_t *js, const char *set_cookie)
{
    /* simplified document.cookie: keep "name=value; ..." entries in js->cookie */
    char *copy = neko_strdup(set_cookie ? set_cookie : "");
    char *semi, *eq;
    char *name, *value;
    int remove = 0;
    char *low;
    size_t i;
    if (!copy)
        return;
    semi = strchr(copy, ';');
    if (semi)
        *semi = 0;
    eq = strchr(copy, '=');
    if (!eq) {
        free(copy);
        return;
    }
    *eq = 0;
    name = copy;
    value = eq + 1;
    /* trim name */
    while (*name == ' ' || *name == '\t') name++;
    low = neko_strdup(set_cookie ? set_cookie : "");
    if (low) {
        for (i = 0; low[i]; i++)
            if (low[i] >= 'A' && low[i] <= 'Z')
                low[i] = (char)(low[i] - 'A' + 'a');
        if (strstr(low, "max-age=0") || strstr(low, "max-age=-") || strstr(low, "expires=thu, 01 jan 1970"))
            remove = 1;
        free(low);
    }
    {
        size_t nlen = strlen(name);
        size_t vlen = strlen(value);
        char *out;
        size_t cap = strlen(js->cookie ? js->cookie : "") + nlen + vlen + 8;
        out = (char *)malloc(cap);
        if (!out) {
            free(copy);
            return;
        }
        out[0] = 0;
        if (js->cookie && *js->cookie) {
            char *cur = neko_strdup(js->cookie);
            char *p;
            if (cur) {
                char *tok;
                p = cur;
                while (p) {
                    char *end;
                    tok = p;
                    while (*tok == ' ' || *tok == '\t') tok++;
                    if (!*tok) break;
                    end = strchr(tok, ';');
                    if (end) { *end = 0; p = end + 1; } else { p = NULL; }
                    {
                        size_t tl = strlen(tok);
                        while (tl > 0 && (tok[tl - 1] == ' ' || tok[tl - 1] == '\t')) tok[--tl] = 0;
                    }
                    if (!*tok) continue;
                    if (strncmp(tok, name, nlen) != 0 || tok[nlen] != '=') {
                        if (out[0]) strncat(out, "; ", cap - strlen(out) - 1);
                        strncat(out, tok, cap - strlen(out) - 1);
                    }
                }
                free(cur);
            }
        }
        if (!remove) {
            if (out[0]) strncat(out, "; ", cap - strlen(out) - 1);
            strncat(out, name, cap - strlen(out) - 1);
            strncat(out, "=", cap - strlen(out) - 1);
            strncat(out, value, cap - strlen(out) - 1);
        }
        free(js->cookie);
        js->cookie = out;
    }
    free(copy);
}

static JSValue neko_doc_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_document_t *doc = neko_doc_this(ctx, this_val, "Document");
    lxb_dom_node_t *node;
    if (!doc)
        return JS_EXCEPTION;
    node = lxb_dom_interface_node(doc);
    switch (attr_id) {
    case NEKO_ATTR_Document_URL:
    case NEKO_ATTR_Document_documentURI:
        return JS_NewString(ctx, js->url ? js->url : "about:blank");
    case NEKO_ATTR_Document_referrer:
        return JS_NewString(ctx, js->referrer ? js->referrer : "");
    case NEKO_ATTR_Document_domain: {
        char *host = neko_url_component_of(js->url ? js->url : "about:blank", 6);
        JSValue r = JS_NewString(ctx, host ? host : "");
        free(host);
        return r;
    }
    case NEKO_ATTR_Document_cookie:
        return JS_NewString(ctx, js->cookie ? js->cookie : "");
    case NEKO_ATTR_Document_readyState: {
        const char *st = "complete";
        if (js->doc && js->doc->ready_state == LXB_HTML_DOCUMENT_READY_STATE_LOADING)
            st = "loading";
        else if (js->doc && js->doc->ready_state == LXB_HTML_DOCUMENT_READY_STATE_INTERACTIVE)
            st = "interactive";
        else if (js->doc && js->doc->dom_document.element == NULL)
            st = "loading";
        return JS_NewString(ctx, st);
    }
    case NEKO_ATTR_Document_visibilityState:
        return JS_NewString(ctx, js->visible ? "visible" : "hidden");
    case NEKO_ATTR_Document_hidden:
        return JS_NewBool(ctx, !js->visible);
    case NEKO_ATTR_Document_title: {
        lxb_dom_node_t *title = neko_find_first_tag(node, "title");
        if (title)
            return neko_node_get_text_content(ctx, title);
        return JS_NewString(ctx, "");
    }
    case NEKO_ATTR_Document_body:
        if (js->doc && js->doc->body)
            return neko_wrap_node(js, lxb_dom_interface_node(js->doc->body));
        return JS_NULL;
    case NEKO_ATTR_Document_head:
        if (js->doc && js->doc->head)
            return neko_wrap_node(js, lxb_dom_interface_node(js->doc->head));
        return JS_NULL;
    case NEKO_ATTR_Document_documentElement:
        if (doc->element)
            return neko_wrap_node(js, lxb_dom_interface_node(doc->element));
        return JS_NULL;
    case NEKO_ATTR_Document_activeElement: {
        lxb_dom_node_t *a = js->active_element;
        if (a && a->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            lxb_dom_node_t *p = a;
            while (p) {
                if (p == node)
                    return neko_wrap_node(js, a);
                p = p->parent;
            }
        }
        if (js->doc && js->doc->body)
            return neko_wrap_node(js, lxb_dom_interface_node(js->doc->body));
        return JS_NULL;
    }
    case NEKO_ATTR_Document_currentScript:
        return js->current_script ? neko_wrap_node(js, js->current_script) : JS_NULL;
    case NEKO_ATTR_Document_scripts:
        return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_DOC_SCRIPTS, node, NULL, NULL, 0);
    case NEKO_ATTR_Document_forms:
        return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_DOC_FORMS, node, NULL, NULL, 0);
    case NEKO_ATTR_Document_images:
        return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_DOC_IMAGES, node, NULL, NULL, 0);
    case NEKO_ATTR_Document_links:
        return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_DOC_LINKS, node, NULL, NULL, 0);
    case NEKO_ATTR_Document_compatMode:
        return JS_NewString(ctx, doc->compat_mode == LXB_DOM_DOCUMENT_CMODE_QUIRKS ?
                            "BackCompat" : "CSS1Compat");
    case NEKO_ATTR_Document_characterSet:
    case NEKO_ATTR_Document_charset:
        return JS_NewString(ctx, "UTF-8");
    case NEKO_ATTR_Document_contentType:
        return JS_NewString(ctx, "text/html");
    case NEKO_ATTR_Document_defaultView:
        return JS_DupValue(ctx, js->global);
    case NEKO_ATTR_Document_location:
        return neko_location_get(js);
    case NEKO_ATTR_Document_lastModified:
        return JS_NewString(ctx, "01/01/1970 00:00:00");
    case NEKO_ATTR_Document_dir: {
        size_t len = 0;
        const char *v = (doc->element) ? neko_dom_attr(lxb_dom_interface_node(doc->element), "dir", &len) : NULL;
        return JS_NewStringLen(ctx, v ? v : "", v ? len : 0);
    }
    case NEKO_ATTR_Document_designMode:
        return JS_NewString(ctx, js->design_mode_on ? "on" : "off");
    case NEKO_ATTR_Document_children:
        return neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_CHILDREN, node, NULL, NULL, 0);
    case NEKO_ATTR_Document_firstElementChild: {
        lxb_dom_node_t *c = node->first_child;
        while (c && c->type != LXB_DOM_NODE_TYPE_ELEMENT) c = c->next;
        return c ? neko_wrap_node(js, c) : JS_NULL;
    }
    case NEKO_ATTR_Document_lastElementChild: {
        lxb_dom_node_t *c = node->last_child;
        while (c && c->type != LXB_DOM_NODE_TYPE_ELEMENT) c = c->prev;
        return c ? neko_wrap_node(js, c) : JS_NULL;
    }
    case NEKO_ATTR_Document_childElementCount: {
        lxb_dom_node_t *c;
        uint32_t n = 0;
        for (c = node->first_child; c; c = c->next)
            if (c->type == LXB_DOM_NODE_TYPE_ELEMENT) n++;
        return JS_NewUint32(ctx, n);
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Document attribute %d", attr_id);
}

static JSValue neko_doc_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_document_t *doc = neko_doc_this(ctx, this_val, "Document");
    const char *s;
    size_t len = 0;
    if (!doc)
        return JS_EXCEPTION;
    switch (attr_id) {
    case NEKO_ATTR_Document_cookie:
        if (neko_arg_string(ctx, val, &s, &len) < 0)
            return JS_EXCEPTION;
        {
            char *tmp = neko_strndup(s, len);
            JS_FreeCString(ctx, s);
            if (tmp) {
                neko_cookie_set(js, tmp);
                free(tmp);
            }
        }
        return JS_UNDEFINED;
    case NEKO_ATTR_Document_title: {
        lxb_dom_node_t *root = lxb_dom_interface_node(doc);
        lxb_dom_node_t *title;
        if (neko_arg_string(ctx, val, &s, &len) < 0)
            return JS_EXCEPTION;
        title = neko_find_first_tag(root, "title");
        if (!title) {
            lxb_dom_node_t *head = js->doc && js->doc->head ? lxb_dom_interface_node(js->doc->head) : NULL;
            lxb_dom_node_t *tn = head ? lxb_dom_interface_node(lxb_dom_document_create_element(
                doc, (const lxb_char_t *)"title", 5, NULL)) : NULL;
            if (tn) {
                lxb_dom_node_insert_child(head, tn);
                title = tn;
            }
        }
        if (title)
            neko_node_set_text_content(ctx, title, s, len);
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    case NEKO_ATTR_Document_location: {
        char *url, *resolved;
        if (neko_arg_string(ctx, val, &s, &len) < 0)
            return JS_EXCEPTION;
        url = neko_strndup(s, len);
        JS_FreeCString(ctx, s);
        resolved = neko_url_resolve(js, js->url, url ? url : "");
        free(url);
        if (resolved) {
            if (js->host.navigate)
                js->host.navigate(js->host.user, resolved);
            else
                neko_js_set_url(js, resolved);
            free(resolved);
        }
        return JS_UNDEFINED;
    }
    case NEKO_ATTR_Document_dir:
        if (doc->element) {
            if (neko_arg_string(ctx, val, &s, &len) < 0)
                return JS_EXCEPTION;
            neko_dom_set_attr(js, lxb_dom_interface_node(doc->element), "dir", s, len);
            JS_FreeCString(ctx, s);
        }
        return JS_UNDEFINED;
    case NEKO_ATTR_Document_designMode: {
        const char *s;
        if (neko_arg_string(ctx, val, &s, NULL) < 0)
            return JS_EXCEPTION;
        if (strcmp(s, "on") == 0)
            js->design_mode_on = 1;
        else if (strcmp(s, "off") == 0)
            js->design_mode_on = 0;
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    default:
        break;
    }
    return JS_UNDEFINED;
}

static uint16_t neko_ns_id_from_string(lxb_dom_document_t *doc, const char *ns, size_t len)
{
    if (!ns || len == 0)
        return LXB_NS__UNDEF;
    if (len == 28 && memcmp(ns, "http://www.w3.org/1999/xhtml", 28) == 0)
        return LXB_NS_HTML;
    if (len == 26 && memcmp(ns, "http://www.w3.org/2000/svg", 26) == 0)
        return LXB_NS_SVG;
    if (len == 28 && memcmp(ns, "http://www.w3.org/1998/Math/MathML", 28) == 0)
        return LXB_NS_MATH;
    if (doc && doc->ns) {
        const lxb_ns_data_t *data = lxb_ns_data_by_link(doc->ns, (const lxb_char_t *)ns, len);
        if (data)
            return data->ns_id;
    }
    return LXB_NS__UNDEF;
}

static JSValue neko_doc_create_element(JSContext *ctx, lxb_dom_document_t *doc,
                                       const char *name, size_t len)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_element_t *el;
    if (!name || len == 0)
        return JS_ThrowDOMException(ctx, "InvalidCharacterError", "The tag name provided ('') is not a valid name.");
    el = lxb_dom_document_create_element(doc, (const lxb_char_t *)name, len, NULL);
    if (!el)
        return JS_ThrowInternalError(ctx, "createElement failed");
    return neko_wrap_node(js, lxb_dom_interface_node(el));
}

static JSValue neko_doc_create_event(JSContext *ctx, const char *name)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    int iface = NEKO_IF_Event;
    neko_event_t *ev;
    if (strcmp(name, "CustomEvent") == 0) iface = NEKO_IF_CustomEvent;
    else if (strcmp(name, "UIEvent") == 0 || strcmp(name, "UIEvents") == 0) iface = NEKO_IF_UIEvent;
    else if (strcmp(name, "MouseEvent") == 0 || strcmp(name, "MouseEvents") == 0) iface = NEKO_IF_MouseEvent;
    else if (strcmp(name, "KeyboardEvent") == 0 || strcmp(name, "KeyboardEvents") == 0) iface = NEKO_IF_KeyboardEvent;
    else if (strcmp(name, "FocusEvent") == 0) iface = NEKO_IF_FocusEvent;
    else if (strcmp(name, "InputEvent") == 0) iface = NEKO_IF_InputEvent;
    else if (strcmp(name, "Event") != 0 && strcmp(name, "Events") != 0 && strcmp(name, "HTMLEvents") != 0)
        return JS_ThrowDOMException(ctx, "NotSupportedError", "The provided event type ('%s') is invalid.", name);
    ev = neko_event_alloc(ctx, "", 0, 0, 0);
    if (!ev)
        return JS_ThrowInternalError(ctx, "out of memory");
    ev->is_trusted = 0;
    ev->initialized = 0;
    return neko_event_wrap(js, ev, iface);
}

static JSValue neko_doc_query(neko_js_t *js, lxb_dom_node_t *node, JSValueConst arg, int all)
{
    return neko_query_selector_helper(js, node, arg, all);
}

JSValue neko_method_document(JSContext *ctx, JSValueConst this_val, int method_id,
                             int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_document_t *doc = neko_doc_this(ctx, this_val, "Document method");
    lxb_dom_node_t *node;
    if (!doc)
        return JS_EXCEPTION;
    node = lxb_dom_interface_node(doc);
    switch (method_id) {
    case NEKO_M_Document_createElement:
    case NEKO_M_Document_createElementNS: {
        const char *name;
        size_t len = 0;
        int base = method_id == NEKO_M_Document_createElementNS ? 1 : 0;
        if (argc <= base)
            return JS_ThrowTypeError(ctx, "createElement: 1 argument required");
        if (neko_arg_string(ctx, argv[base], &name, &len) < 0)
            return JS_EXCEPTION;
        {
            const char *local = name;
            size_t llen = len;
            const char *colon = NULL;
            size_t i;
            for (i = 0; i < len; i++)
                if (name[i] == ':') { colon = name + i; break; }
            if (colon) {
                local = colon + 1;
                llen = len - (size_t)(colon + 1 - name);
            }
            {
                JSValue r = neko_doc_create_element(ctx, doc, local, llen);
                if (method_id == NEKO_M_Document_createElementNS && !JS_IsException(r) && argc > 0 && !neko_is_nullish(argv[0])) {
                    const char *ns;
                    size_t nlen = 0;
                    if (neko_arg_string(ctx, argv[0], &ns, &nlen) == 0) {
                        neko_node_wrap_t *w = (neko_node_wrap_t *)neko_get_opaque(js, r, NULL);
                        if (w && w->node)
                            w->node->ns = neko_ns_id_from_string(doc, ns, nlen);
                        JS_FreeCString(ctx, ns);
                    } else {
                        JSValue e = JS_GetException(ctx);
                        JS_FreeValue(ctx, e);
                    }
                }
                JS_FreeCString(ctx, name);
                return r;
            }
        }
    }
    case NEKO_M_Document_createTextNode: {
        const char *s = "";
        size_t len = 0;
        lxb_dom_text_t *tn;
        if (argc > 0) {
            if (neko_is_nullish(argv[0])) {
                s = "null";
                len = 4;
            } else if (neko_arg_string(ctx, argv[0], &s, &len) < 0) {
                return JS_EXCEPTION;
            }
        }
        tn = lxb_dom_document_create_text_node(doc, (const lxb_char_t *)s, len);
        if (argc > 0 && !neko_is_nullish(argv[0]))
            JS_FreeCString(ctx, s);
        return tn ? neko_wrap_node(js, lxb_dom_interface_node(tn)) : JS_ThrowInternalError(ctx, "createTextNode failed");
    }
    case NEKO_M_Document_createComment: {
        const char *s = "";
        size_t len = 0;
        lxb_dom_comment_t *cn;
        if (argc > 0) {
            if (neko_is_nullish(argv[0])) {
                s = "null";
                len = 4;
            } else if (neko_arg_string(ctx, argv[0], &s, &len) < 0) {
                return JS_EXCEPTION;
            }
        }
        cn = lxb_dom_document_create_comment(doc, (const lxb_char_t *)s, len);
        if (argc > 0 && !neko_is_nullish(argv[0]))
            JS_FreeCString(ctx, s);
        return cn ? neko_wrap_node(js, lxb_dom_interface_node(cn)) : JS_ThrowInternalError(ctx, "createComment failed");
    }
    case NEKO_M_Document_createDocumentFragment: {
        lxb_dom_document_fragment_t *f = lxb_dom_document_create_document_fragment(doc);
        if (!f)
            return JS_ThrowInternalError(ctx, "createDocumentFragment failed");
        return neko_wrap_node(js, lxb_dom_interface_node(f));
    }
    case NEKO_M_Document_createCDATASection: {
        const char *s = "";
        size_t len = 0;
        lxb_dom_cdata_section_t *cd;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &s, &len) < 0)
                return JS_EXCEPTION;
        }
        cd = lxb_dom_document_create_cdata_section(doc, (const lxb_char_t *)s, len);
        if (argc > 0 && !neko_is_nullish(argv[0]))
            JS_FreeCString(ctx, s);
        if (!cd)
            return JS_ThrowInternalError(ctx, "createCDATASection failed");
        return neko_wrap_node(js, lxb_dom_interface_node(cd));
    }
    case NEKO_M_Document_createAttribute:
    case NEKO_M_Document_createAttributeNS: {
        const char *name;
        size_t len = 0;
        int base = method_id == NEKO_M_Document_createAttributeNS ? 1 : 0;
        lxb_dom_attr_t *attr;
        if (argc <= base)
            return JS_ThrowTypeError(ctx, "createAttribute: 1 argument required");
        if (neko_arg_string(ctx, argv[base], &name, &len) < 0)
            return JS_EXCEPTION;
        attr = lxb_dom_attr_interface_create(doc);
        if (!attr) {
            JS_FreeCString(ctx, name);
            return JS_ThrowInternalError(ctx, "createAttribute failed");
        }
        lxb_dom_attr_set_name(attr, (const lxb_char_t *)name, len, true);
        lxb_dom_attr_set_value(attr, (const lxb_char_t *)"", 0);
        JS_FreeCString(ctx, name);
        return neko_wrap_node(js, lxb_dom_interface_node(attr));
    }
    case NEKO_M_Document_getElementById: {
        const char *id;
        size_t len = 0;
        lxb_dom_node_t *found;
        if (argc < 1)
            return JS_NULL;
        if (neko_arg_string(ctx, argv[0], &id, &len) < 0)
            return JS_EXCEPTION;
        found = neko_find_by_id(node, id, len);
        JS_FreeCString(ctx, id);
        return found ? neko_wrap_node(js, found) : JS_NULL;
    }
    case NEKO_M_Document_getElementsByClassName:
    case NEKO_M_Document_getElementsByTagName: {
        const char *arg;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "getElementsBy*: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &arg, NULL) < 0)
            return JS_EXCEPTION;
        {
            JSValue r = neko_make_collection(js, NEKO_IF_HTMLCollection,
                method_id == NEKO_M_Document_getElementsByClassName ? NEKO_COLL_BY_CLASS : NEKO_COLL_BY_TAG,
                node, arg, NULL, 0);
            JS_FreeCString(ctx, arg);
            return r;
        }
    }
    case NEKO_M_Document_getElementsByName: {
        const char *arg;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "getElementsByName: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &arg, NULL) < 0)
            return JS_EXCEPTION;
        {
            JSValue r = neko_make_collection(js, NEKO_IF_NodeList, NEKO_COLL_BY_NAME, node, arg, NULL, 0);
            JS_FreeCString(ctx, arg);
            return r;
        }
    }
    case NEKO_M_Document_querySelector:
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "querySelector: 1 argument required");
        return neko_doc_query(js, node, argv[0], 0);
    case NEKO_M_Document_querySelectorAll:
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "querySelectorAll: 1 argument required");
        return neko_doc_query(js, node, argv[0], 1);
    case NEKO_M_Document_importNode:
    case NEKO_M_Document_adoptNode: {
        lxb_dom_node_t *src = NULL;
        int deep = 0;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &src, 0) < 0)
            return JS_ThrowTypeError(ctx, "argument is not a Node");
        if (method_id == NEKO_M_Document_importNode) {
            lxb_dom_node_t *clone;
            if (argc > 1 && neko_arg_bool(ctx, argv[1], &deep) < 0)
                return JS_EXCEPTION;
            clone = lxb_dom_node_clone(src, deep ? true : false);
            if (!clone)
                return JS_ThrowInternalError(ctx, "importNode failed");
            {
                neko_node_cache_t *c;
                /* clear copied wrapper caches recursively (reuse local helper via invalidate) */
                lxb_dom_node_t *stack[512];
                int sp = 0;
                stack[sp++] = clone;
                while (sp > 0) {
                    lxb_dom_node_t *n = stack[--sp];
                    lxb_dom_node_t *ch;
                    n->user = NULL;
                    if (n->type == LXB_DOM_NODE_TYPE_ELEMENT) {
                        lxb_dom_attr_t *a = lxb_dom_element_first_attribute(lxb_dom_interface_element(n));
                        while (a) { lxb_dom_interface_node(a)->user = NULL; a = lxb_dom_element_next_attribute(a); }
                    }
                    for (ch = n->first_child; ch; ch = ch->next)
                        if (sp < 512) stack[sp++] = ch;
                }
                (void)c;
            }
            return neko_wrap_node(js, clone);
        }
        if (src->parent)
            lxb_dom_node_remove(src);
        return neko_wrap_node(js, src);
    }
    case NEKO_M_Document_hasFocus:
        return JS_TRUE;
    case NEKO_M_Document_createEvent: {
        const char *name;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "createEvent: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &name, NULL) < 0)
            return JS_EXCEPTION;
        {
            JSValue r = neko_doc_create_event(ctx, name);
            JS_FreeCString(ctx, name);
            return r;
        }
    }
    case NEKO_M_Document_write:
    case NEKO_M_Document_writeln: {
        size_t cap = 64, len = 0;
        char *buf = (char *)malloc(cap);
        int i;
        if (!buf)
            return JS_ThrowInternalError(ctx, "out of memory");
        buf[0] = 0;
        for (i = 0; i < argc; i++) {
            size_t alen = 0;
            const char *s = JS_ToCStringLen(ctx, &alen, argv[i]);
            if (!s) {
                free(buf);
                return JS_EXCEPTION;
            }
            if (len + alen + 2 > cap) {
                char *p;
                while (cap < len + alen + 2) cap *= 2;
                p = (char *)realloc(buf, cap);
                if (!p) { JS_FreeCString(ctx, s); free(buf); return JS_ThrowInternalError(ctx, "out of memory"); }
                buf = p;
            }
            memcpy(buf + len, s, alen);
            len += alen;
            JS_FreeCString(ctx, s);
        }
        if (method_id == NEKO_M_Document_writeln) {
            if (len + 2 > cap) {
                char *p = (char *)realloc(buf, cap * 2);
                if (p) { buf = p; cap *= 2; }
            }
            if (len + 1 < cap) { buf[len++] = '\n'; }
        }
        buf[len] = 0;
        neko_document_write_text(js, buf, len);
        free(buf);
        return JS_UNDEFINED;
    }
    case NEKO_M_Document_open:
    case NEKO_M_Document_close:
        return JS_UNDEFINED;
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Document method %d", method_id);
}

JSValue neko_attr_get_document(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    return neko_doc_attr_get(ctx, this_val, attr_id);
}

JSValue neko_attr_set_document(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    return neko_doc_attr_set(ctx, this_val, attr_id, val);
}
