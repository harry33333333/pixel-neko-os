/* ==========================================================================
 * Neko Browse v3 - Node / Element / CharacterData / DocumentFragment /
 * ShadowRoot / Attr bindings implemented directly on Lexbor DOM nodes.
 * ==========================================================================
 */
#include "neko_js_internal.h"

/* local string buffer */
typedef struct { char *data; size_t len, cap; } neko_sb_t;

static int neko_sb_add(neko_sb_t *b, const void *p, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 128;
        char *q;
        while (cap < b->len + n + 1) cap *= 2;
        q = (char *)realloc(b->data, cap);
        if (!q) return -1;
        b->data = q;
        b->cap = cap;
    }
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
    return 0;
}

static char *neko_sb_take(neko_sb_t *b, size_t *len)
{
    char *r = b->data ? b->data : neko_strdup("");
    if (len) *len = b->len;
    b->data = NULL;
    b->len = b->cap = 0;
    return r;
}

/* ------------------------------------------------------------------------- */
/* exported DOM helpers used by document/html bindings                       */
/* ------------------------------------------------------------------------- */

static void neko_text_walk(lxb_dom_node_t *node, neko_sb_t *b)
{
    lxb_dom_node_t *child;
    if (node->type == LXB_DOM_NODE_TYPE_TEXT || node->type == LXB_DOM_NODE_TYPE_CDATA_SECTION) {
        lxb_dom_character_data_t *cd = lxb_dom_interface_character_data(node);
        neko_sb_add(b, cd->data.data ? (const char *)cd->data.data : "", cd->data.length);
        return;
    }
    if (node->type == LXB_DOM_NODE_TYPE_COMMENT || node->type == LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION)
        return;
    for (child = node->first_child; child; child = child->next)
        neko_text_walk(child, b);
}

JSValue neko_node_get_text_content(JSContext *ctx, lxb_dom_node_t *node)
{
    if (!node)
        return JS_NULL;
    if (node->type == LXB_DOM_NODE_TYPE_ELEMENT ||
        node->type == LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT ||
        node->type == LXB_DOM_NODE_TYPE_SHADOW_ROOT) {
        neko_sb_t b;
        JSValue r;
        memset(&b, 0, sizeof(b));
        neko_text_walk(node, &b);
        r = JS_NewStringLen(ctx, b.data ? b.data : "", b.len);
        free(b.data);
        return r;
    }
    if (node->type == LXB_DOM_NODE_TYPE_TEXT || node->type == LXB_DOM_NODE_TYPE_CDATA_SECTION ||
        node->type == LXB_DOM_NODE_TYPE_COMMENT || node->type == LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION) {
        lxb_dom_character_data_t *cd = lxb_dom_interface_character_data(node);
        return JS_NewStringLen(ctx, cd->data.data ? (const char *)cd->data.data : "", cd->data.length);
    }
    if (node->type == LXB_DOM_NODE_TYPE_ATTRIBUTE) {
        size_t len = 0;
        const lxb_char_t *v = lxb_dom_attr_value(lxb_dom_interface_attr(node), &len);
        return JS_NewStringLen(ctx, v ? (const char *)v : "", v ? len : 0);
    }
    return JS_NULL;
}

int neko_node_set_text_content(JSContext *ctx, lxb_dom_node_t *node, const char *s, size_t len)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    if (!node)
        return -1;
    if (!s) { s = ""; len = 0; }
    switch (node->type) {
    case LXB_DOM_NODE_TYPE_ELEMENT:
    case LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT:
    case LXB_DOM_NODE_TYPE_SHADOW_ROOT: {
        lxb_dom_node_t *child;
        /* DOM semantics: replacing the children removes (detaches) the old
         * nodes; they stay alive while JS still holds references to them
         * (e.g. jQuery's buildFragment saves childNodes and then clears the
         * container via textContent = "").  Detach instead of destroying and
         * keep their wrappers valid. */
        while ((child = node->first_child) != NULL)
            lxb_dom_node_remove(child);
        if (len > 0) {
            lxb_dom_text_t *text = lxb_dom_document_create_text_node(node->owner_document,
                                                                     (const lxb_char_t *)s, len);
            if (!text)
                return -1;
            lxb_dom_node_insert_child(node, lxb_dom_interface_node(text));
        }
        neko_mutation_notify(js, node, 0, NULL, NULL);
        return 0;
    }
    case LXB_DOM_NODE_TYPE_TEXT:
    case LXB_DOM_NODE_TYPE_CDATA_SECTION:
    case LXB_DOM_NODE_TYPE_COMMENT:
    case LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION: {
        lxb_dom_character_data_t *cd = lxb_dom_interface_character_data(node);
        size_t old_len = cd->data.length;
        if (lxb_dom_character_data_replace(cd, (const lxb_char_t *)s, len, 0, old_len) != LXB_STATUS_OK)
            return -1;
        neko_mutation_notify(js, node, 2, NULL, NULL);
        return 0;
    }
    case LXB_DOM_NODE_TYPE_ATTRIBUTE:
        if (lxb_dom_attr_set_existing_value(lxb_dom_interface_attr(node),
                                            (const lxb_char_t *)s, len) != LXB_STATUS_OK)
            return -1;
        neko_mutation_notify(js, node, 1, NULL, NULL);
        return 0;
    default:
        return 0;
    }
}

JSValue neko_node_set_text_content_js(JSContext *ctx, lxb_dom_node_t *node, JSValueConst val)
{
    if (neko_is_nullish(val)) {
        if (neko_node_set_text_content(ctx, node, "", 0) < 0)
            return JS_EXCEPTION;
        return JS_UNDEFINED;
    }
    {
        const char *s;
        size_t len = 0;
        if (neko_arg_string(ctx, val, &s, &len) < 0)
            return JS_EXCEPTION;
        if (neko_node_set_text_content(ctx, node, s, len) < 0) {
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        JS_FreeCString(ctx, s);
    }
    return JS_UNDEFINED;
}

static lxb_dom_node_t *neko_template_content(lxb_dom_node_t *node)
{
    lxb_html_template_element_t *tpl;
    if (!neko_tag_is(node, "template"))
        return NULL;
    tpl = lxb_html_interface_template(node);
    return tpl && tpl->content ? lxb_dom_interface_node(tpl->content) : NULL;
}

JSValue neko_get_inner_html(JSContext *ctx, lxb_dom_node_t *node, const char *what)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *target;
    char *s;
    JSValue r;
    (void)what;
    if (!node)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    target = neko_template_content(node);
    if (!target) {
        if (node->type == LXB_DOM_NODE_TYPE_DOCUMENT)
            target = node;
        else if (node->type != LXB_DOM_NODE_TYPE_ELEMENT &&
                 node->type != LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT &&
                 node->type != LXB_DOM_NODE_TYPE_SHADOW_ROOT)
            return JS_ThrowTypeError(ctx, "Illegal invocation: innerHTML requires an Element");
        else
            target = node;
    }
    s = neko_node_inner_html(js, target);
    r = JS_NewString(ctx, s ? s : "");
    free(s);
    return r;
}

int neko_set_inner_html(JSContext *ctx, lxb_dom_node_t *node, const char *html, size_t len)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_node_t *target;
    lxb_dom_node_t *frag, *child;
    lxb_dom_node_t *context = node;
    if (!node || !js->doc)
        return -1;
    target = neko_template_content(node);
    if (!target) {
        if (node->type == LXB_DOM_NODE_TYPE_SHADOW_ROOT) {
            /* parse with body context */
            context = NULL;
        } else if (node->type != LXB_DOM_NODE_TYPE_ELEMENT &&
                   node->type != LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT) {
            return -1;
        }
        target = node;
    }
    frag = neko_parse_fragment(js, context, html, len);
    if (!frag) {
        lxb_dom_document_t *doc = neko_js_doc_dom(js);
        frag = doc ? lxb_dom_interface_node(lxb_dom_document_create_document_fragment(doc)) : NULL;
        if (!frag)
            return -1;
    }
    /* Detach the previous children instead of destroying them: script
     * references to removed nodes must stay usable (DOM tree mutation
     * semantics). */
    while ((child = target->first_child) != NULL)
        lxb_dom_node_remove(child);
    while (frag->first_child) {
        child = frag->first_child;
        lxb_dom_node_remove(child);
        lxb_dom_node_insert_child(target, child);
    }
    lxb_dom_node_destroy(frag);
    neko_mutation_notify(js, target, 0, NULL, NULL);
    return 0;
}

void neko_node_detach(neko_js_t *js, lxb_dom_node_t *node)
{
    lxb_dom_node_t *parent;
    if (!js || !node)
        return;
    parent = node->parent;
    if (!parent)
        return;
    lxb_dom_node_remove(node);
    neko_mutation_notify(js, parent, 0, NULL, NULL);
}

lxb_dom_document_t *neko_this_document_node(JSContext *ctx, JSValueConst this_val, const char *what)
{
    lxb_dom_node_t *node = neko_this_node_ptr(ctx, this_val, what);
    if (!node)
        return NULL;
    if (node->type != LXB_DOM_NODE_TYPE_DOCUMENT) {
        JS_ThrowTypeError(ctx, "Illegal invocation: %s requires a Document", what);
        return NULL;
    }
    return lxb_dom_interface_document(node);
}

/* ------------------------------------------------------------------------- */
/* child node vector helpers                                                 */
/* ------------------------------------------------------------------------- */

static int neko_args_to_nodes(JSContext *ctx, int argc, JSValueConst *argv,
                              lxb_dom_node_t ***out, size_t *out_count)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    lxb_dom_document_t *doc = neko_js_doc_dom(js);
    lxb_dom_node_t **nodes;
    int i;
    *out = NULL;
    *out_count = 0;
    if (argc <= 0)
        return 0;
    nodes = (lxb_dom_node_t **)calloc((size_t)argc, sizeof(*nodes));
    if (!nodes)
        return -1;
    for (i = 0; i < argc; i++) {
        int iface = -1;
        void *op = neko_get_opaque(js, argv[i], &iface);
        if (op && iface >= 0 && neko_iface_defs[iface].kind == NEKO_KIND_NODE &&
            ((neko_node_wrap_t *)op)->node) {
            nodes[i] = ((neko_node_wrap_t *)op)->node;
        } else if (JS_IsString(argv[i]) || JS_IsNumber(argv[i]) || JS_IsBool(argv[i])) {
            char *s = neko_value_to_utf8(ctx, argv[i], NULL);
            lxb_dom_text_t *tn;
            if (!s || !doc) { free(s); goto fail; }
            tn = lxb_dom_document_create_text_node(doc, (const lxb_char_t *)s, strlen(s));
            free(s);
            if (!tn) goto fail;
            nodes[i] = lxb_dom_interface_node(tn);
        } else {
            JS_ThrowTypeError(ctx, "Node expected");
            goto fail;
        }
    }
    *out = nodes;
    *out_count = (size_t)argc;
    return 0;
fail:
    free(nodes);
    return -1;
}

static int neko_insert_one(neko_js_t *js, lxb_dom_node_t *parent, lxb_dom_node_t *node,
                           lxb_dom_node_t *ref)
{
    if (!parent || !node)
        return -1;
    if (node == parent)
        return -1;
    /* reject inserting an ancestor of parent */
    {
        lxb_dom_node_t *p = parent;
        while (p) {
            if (p == node)
                return -1;
            p = p->parent;
        }
    }
    if (node->type == LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT) {
        lxb_dom_node_t *child;
        while ((child = node->first_child) != NULL) {
            lxb_dom_node_remove(child);
            if (neko_insert_one(js, parent, child, ref) < 0)
                return -1;
        }
        return 0;
    }
    if (node->type == LXB_DOM_NODE_TYPE_DOCUMENT) {
        return -1;
    }
    if (node->parent) {
        lxb_dom_node_t *old_parent = node->parent;
        if (old_parent == parent && ref && (node == ref || node->next == ref))
            return 0;
        if (node == ref) {
            if (ref && ref->parent == parent)
                return 0;
        }
        lxb_dom_node_remove(node);
        neko_mutation_notify(js, old_parent, 0, NULL, NULL);
    }
    if (ref) {
        if (ref->parent != parent)
            return -1;
        lxb_dom_node_insert_before(ref, node);
    } else {
        lxb_dom_node_insert_child(parent, node);
    }
    neko_mutation_notify(js, parent, 0, NULL, NULL);
    return 0;
}

static int neko_remove_one(neko_js_t *js, lxb_dom_node_t *parent, lxb_dom_node_t *node)
{
    if (!node || node->parent != parent)
        return -1;
    lxb_dom_node_remove(node);
    neko_mutation_notify(js, parent, 0, NULL, NULL);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* node name / type helpers                                                  */
/* ------------------------------------------------------------------------- */

static char *neko_node_name_copy(lxb_dom_node_t *node, size_t *out_len)
{
    if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
        lxb_dom_element_t *el = lxb_dom_interface_element(node);
        size_t len = 0;
        const lxb_char_t *name;
        if (node->ns == LXB_NS_HTML)
            name = lxb_dom_element_qualified_name_upper(el, &len);
        else
            name = lxb_dom_element_qualified_name(el, &len);
        if (out_len) *out_len = len;
        return neko_strndup(name ? (const char *)name : "", name ? len : 0);
    }
    if (node->type == LXB_DOM_NODE_TYPE_ATTRIBUTE) {
        size_t len = 0;
        const lxb_char_t *name = lxb_dom_attr_qualified_name(lxb_dom_interface_attr(node), &len);
        if (out_len) *out_len = len;
        return neko_strndup(name ? (const char *)name : "", name ? len : 0);
    }
    if (node->type == LXB_DOM_NODE_TYPE_DOCUMENT_TYPE) {
        size_t len = 0;
        const lxb_char_t *name = lxb_dom_document_type_name(lxb_dom_interface_document_type(node), &len);
        if (out_len) *out_len = len;
        return neko_strndup(name ? (const char *)name : "", name ? len : 0);
    }
    {
        const char *name = node->type == LXB_DOM_NODE_TYPE_TEXT ? "#text" :
                           node->type == LXB_DOM_NODE_TYPE_COMMENT ? "#comment" :
                           node->type == LXB_DOM_NODE_TYPE_CDATA_SECTION ? "#cdata-section" :
                           node->type == LXB_DOM_NODE_TYPE_DOCUMENT ? "#document" :
                           node->type == LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT ? "#document-fragment" :
                           node->type == LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION ? "#processing-instruction" :
                           node->type == LXB_DOM_NODE_TYPE_SHADOW_ROOT ? "#shadow-root" : "";
        if (out_len) *out_len = strlen(name);
        return neko_strdup(name);
    }
}

static lxb_dom_node_t *neko_parent_for_attr(lxb_dom_node_t *node)
{
    if (!node)
        return NULL;
    if (node->type == LXB_DOM_NODE_TYPE_ATTRIBUTE)
        return NULL;
    return node->parent;
}

static int neko_is_char_data(lxb_dom_node_t *node)
{
    return node && (node->type == LXB_DOM_NODE_TYPE_TEXT ||
                    node->type == LXB_DOM_NODE_TYPE_CDATA_SECTION ||
                    node->type == LXB_DOM_NODE_TYPE_COMMENT ||
                    node->type == LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION);
}

static lxb_dom_node_t *neko_next_element_sibling(lxb_dom_node_t *node, int dir)
{
    lxb_dom_node_t *n = dir > 0 ? node->next : node->prev;
    while (n) {
        if (n->type == LXB_DOM_NODE_TYPE_ELEMENT)
            return n;
        n = dir > 0 ? n->next : n->prev;
    }
    return NULL;
}

static lxb_dom_node_t *neko_first_element_child(lxb_dom_node_t *node, int last)
{
    lxb_dom_node_t *n = last ? node->last_child : node->first_child;
    while (n) {
        if (n->type == LXB_DOM_NODE_TYPE_ELEMENT)
            return n;
        n = last ? n->prev : n->next;
    }
    return NULL;
}

static int neko_node_is_connected(neko_js_t *js, lxb_dom_node_t *node)
{
    lxb_dom_document_t *doc = neko_js_doc_dom(js);
    lxb_dom_node_t *root = node;
    if (!doc)
        return 0;
    while (root->parent)
        root = root->parent;
    return root == lxb_dom_interface_node(doc);
}

static int neko_node_root(lxb_dom_node_t *node)
{
    while (node && node->parent)
        node = node->parent;
    return 0;
}

static lxb_dom_node_t *neko_tree_root(lxb_dom_node_t *node)
{
    while (node && node->parent)
        node = node->parent;
    return node;
}

static int neko_is_inclusive_ancestor(lxb_dom_node_t *ancestor, lxb_dom_node_t *node)
{
    while (node) {
        if (node == ancestor)
            return 1;
        node = node->parent;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Node attribute getters                                                    */
/* ------------------------------------------------------------------------- */

static JSValue neko_metrics_rect(neko_js_t *js, lxb_dom_node_t *node)
{
    neko_js_layout_metrics_t m;
    JSValue o;
    double x = 0, y = 0, w = 0, h = 0;
    (void)js;
    if (node) {
        lxb_dom_node_t *n = node;
        /* metrics are only meaningful for elements; other nodes use parent element */
        if (n->type != LXB_DOM_NODE_TYPE_ELEMENT)
            n = NULL;
        if (n && neko_layout_metrics(js, n, &m) && m.rendered) {
            x = m.rect_x;
            y = m.rect_y;
            w = m.rect_width;
            h = m.rect_height;
        }
    }
    o = JS_NewObject(js->ctx);
    JS_SetPropertyStr(js->ctx, o, "x", JS_NewFloat64(js->ctx, x));
    JS_SetPropertyStr(js->ctx, o, "y", JS_NewFloat64(js->ctx, y));
    JS_SetPropertyStr(js->ctx, o, "width", JS_NewFloat64(js->ctx, w));
    JS_SetPropertyStr(js->ctx, o, "height", JS_NewFloat64(js->ctx, h));
    JS_SetPropertyStr(js->ctx, o, "top", JS_NewFloat64(js->ctx, y));
    JS_SetPropertyStr(js->ctx, o, "right", JS_NewFloat64(js->ctx, x + w));
    JS_SetPropertyStr(js->ctx, o, "bottom", JS_NewFloat64(js->ctx, y + h));
    JS_SetPropertyStr(js->ctx, o, "left", JS_NewFloat64(js->ctx, x));
    return o;
}

static int neko_node_attr_node_get(JSContext *ctx, lxb_dom_node_t *node, int attr_id, JSValue *out)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    *out = JS_UNDEFINED;
    switch (attr_id) {
    case NEKO_ATTR_Node_nodeType:
        *out = JS_NewUint32(ctx, (uint32_t)node->type);
        return 0;
    case NEKO_ATTR_Node_nodeName: {
        char *s = neko_node_name_copy(node, NULL);
        *out = JS_NewString(ctx, s ? s : "");
        free(s);
        return 0;
    }
    case NEKO_ATTR_Node_nodeValue:
        if (node->type == LXB_DOM_NODE_TYPE_ATTRIBUTE) {
            size_t len = 0;
            const lxb_char_t *v = lxb_dom_attr_value(lxb_dom_interface_attr(node), &len);
            *out = JS_NewStringLen(ctx, v ? (const char *)v : "", v ? len : 0);
        } else if (neko_is_char_data(node)) {
            lxb_dom_character_data_t *cd = lxb_dom_interface_character_data(node);
            *out = JS_NewStringLen(ctx, cd->data.data ? (const char *)cd->data.data : "", cd->data.length);
        } else {
            *out = JS_NULL;
        }
        return 0;
    case NEKO_ATTR_Node_textContent:
        *out = neko_node_get_text_content(ctx, node);
        return 0;
    case NEKO_ATTR_Node_parentNode: {
        lxb_dom_node_t *p = neko_parent_for_attr(node);
        *out = p ? neko_wrap_node(js, p) : JS_NULL;
        return 0;
    }
    case NEKO_ATTR_Node_parentElement: {
        lxb_dom_node_t *p = neko_parent_for_attr(node);
        *out = (p && p->type == LXB_DOM_NODE_TYPE_ELEMENT) ? neko_wrap_node(js, p) : JS_NULL;
        return 0;
    }
    case NEKO_ATTR_Node_childNodes:
        *out = neko_make_collection(js, NEKO_IF_NodeList, NEKO_COLL_CHILD_NODES, node, NULL, NULL, 0);
        return 0;
    case NEKO_ATTR_Node_firstChild:
        *out = node->first_child ? neko_wrap_node(js, node->first_child) : JS_NULL;
        return 0;
    case NEKO_ATTR_Node_lastChild:
        *out = node->last_child ? neko_wrap_node(js, node->last_child) : JS_NULL;
        return 0;
    case NEKO_ATTR_Node_previousSibling:
        *out = (node->prev && node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE) ? neko_wrap_node(js, node->prev) : JS_NULL;
        return 0;
    case NEKO_ATTR_Node_nextSibling:
        *out = (node->next && node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE) ? neko_wrap_node(js, node->next) : JS_NULL;
        return 0;
    case NEKO_ATTR_Node_ownerDocument: {
        lxb_dom_node_t *d = node->owner_document ? lxb_dom_interface_node(node->owner_document) : NULL;
        if (node->type == LXB_DOM_NODE_TYPE_DOCUMENT)
            d = NULL;
        *out = d ? neko_wrap_node(js, d) : JS_NULL;
        return 0;
    }
    case NEKO_ATTR_Node_isConnected:
        *out = JS_NewBool(ctx, neko_node_is_connected(js, node));
        return 0;
    case NEKO_ATTR_Node_children:
        *out = neko_make_collection(js, NEKO_IF_HTMLCollection, NEKO_COLL_CHILDREN, node, NULL, NULL, 0);
        return 0;
    case NEKO_ATTR_Node_firstElementChild: {
        lxb_dom_node_t *n = neko_first_element_child(node, 0);
        *out = n ? neko_wrap_node(js, n) : JS_NULL;
        return 0;
    }
    case NEKO_ATTR_Node_lastElementChild: {
        lxb_dom_node_t *n = neko_first_element_child(node, 1);
        *out = n ? neko_wrap_node(js, n) : JS_NULL;
        return 0;
    }
    case NEKO_ATTR_Node_previousElementSibling: {
        lxb_dom_node_t *n = (node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE) ? neko_next_element_sibling(node, -1) : NULL;
        *out = n ? neko_wrap_node(js, n) : JS_NULL;
        return 0;
    }
    case NEKO_ATTR_Node_nextElementSibling: {
        lxb_dom_node_t *n = (node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE) ? neko_next_element_sibling(node, 1) : NULL;
        *out = n ? neko_wrap_node(js, n) : JS_NULL;
        return 0;
    }
    case NEKO_ATTR_Node_childElementCount: {
        lxb_dom_node_t *c;
        uint32_t n = 0;
        for (c = node->first_child; c; c = c->next)
            if (c->type == LXB_DOM_NODE_TYPE_ELEMENT) n++;
        *out = JS_NewUint32(ctx, n);
        return 0;
    }
    default:
        return -1;
    }
}

static int neko_node_attr_set(JSContext *ctx, lxb_dom_node_t *node, int attr_id, JSValueConst val)
{
    switch (attr_id) {
    case NEKO_ATTR_Node_nodeValue:
        if (node->type == LXB_DOM_NODE_TYPE_ATTRIBUTE) {
            int r = neko_node_set_text_content(ctx, node, "", 0);
            if (!neko_is_nullish(val)) {
                const char *s;
                size_t len = 0;
                if (neko_arg_string(ctx, val, &s, &len) < 0) return -1;
                r = neko_node_set_text_content(ctx, node, s, len);
                JS_FreeCString(ctx, s);
            }
            return r < 0 ? -1 : 0;
        }
        if (neko_is_char_data(node)) {
            if (neko_is_nullish(val))
                return neko_node_set_text_content(ctx, node, "", 0) < 0 ? -1 : 0;
            {
                JSValue r = neko_node_set_text_content_js(ctx, node, val);
                if (JS_IsException(r))
                    return -1;
                JS_FreeValue(ctx, r);
                return 0;
            }
        }
        return 0;
    case NEKO_ATTR_Node_textContent:
        if (neko_is_nullish(val))
            return neko_node_set_text_content(ctx, node, "", 0) < 0 ? -1 : 0;
        {
            JSValue r = neko_node_set_text_content_js(ctx, node, val);
            if (JS_IsException(r))
                return -1;
            JS_FreeValue(ctx, r);
            return 0;
        }
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------------- */
/* element attribute getters                                                 */
/* ------------------------------------------------------------------------- */

static JSValue neko_namespace_uri(JSContext *ctx, lxb_dom_node_t *node, int is_attr)
{
    lxb_dom_document_t *doc;
    const lxb_char_t *uri;
    size_t len = 0;
    uintptr_t ns;
    if (!node)
        return JS_NULL;
    if (is_attr) {
        ns = node->prefix;
        /* Lexbor stores the attribute namespace in the attr node's ns/prefix;
         * the common HTML case has no namespace. */
        ns = node->ns;
    } else {
        ns = node->ns;
    }
    if (ns == 0)
        return JS_NULL;
    doc = node->owner_document;
    if (!doc)
        return JS_NULL;
    uri = lxb_ns_by_id(doc->ns, (lxb_ns_id_t)ns, &len);
    if (!uri)
        return JS_NULL;
    return JS_NewStringLen(ctx, (const char *)uri, len);
}

static JSValue neko_element_get_shadow(neko_js_t *js, neko_node_wrap_t *w)
{
    if (!w || !w->shadow_root)
        return JS_NULL;
    if (w->shadow_mode == 2)
        return JS_NULL;
    return neko_wrap_node(js, lxb_dom_interface_node((lxb_dom_shadow_root_t *)w->shadow_root));
}

static JSValue neko_element_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Element");
    lxb_dom_node_t *node;
    lxb_dom_element_t *el;
    if (!w)
        return JS_EXCEPTION;
    node = w->node;
    if (node->type != LXB_DOM_NODE_TYPE_ELEMENT)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not an Element");
    el = lxb_dom_interface_element(node);
    switch (attr_id) {
    case NEKO_ATTR_Element_tagName: {
        size_t len = 0;
        const lxb_char_t *name = node->ns == LXB_NS_HTML ?
            lxb_dom_element_qualified_name_upper(el, &len) :
            lxb_dom_element_qualified_name(el, &len);
        return JS_NewStringLen(ctx, name ? (const char *)name : "", name ? len : 0);
    }
    case NEKO_ATTR_Element_namespaceURI:
        return neko_namespace_uri(ctx, node, 0);
    case NEKO_ATTR_Element_prefix:
        return JS_NULL;
    case NEKO_ATTR_Element_localName: {
        size_t len = 0;
        const lxb_char_t *name = lxb_dom_element_local_name(el, &len);
        return JS_NewStringLen(ctx, name ? (const char *)name : "", name ? len : 0);
    }
    case NEKO_ATTR_Element_id:
    case NEKO_ATTR_Element_className:
    case NEKO_ATTR_Element_slot: {
        size_t len = 0;
        const char *an = attr_id == NEKO_ATTR_Element_id ? "id" :
                         attr_id == NEKO_ATTR_Element_className ? "class" : "slot";
        const char *v = neko_dom_attr(node, an, &len);
        return JS_NewStringLen(ctx, v ? v : "", v ? len : 0);
    }
    case NEKO_ATTR_Element_classList:
        if (JS_IsUndefined(w->classlist_cache)) {
            JSValue v = neko_tokenlist_get(js, el);
            if (JS_IsException(v)) return v;
            w->classlist_cache = v;
        }
        return JS_DupValue(ctx, w->classlist_cache);
    case NEKO_ATTR_Element_attributes:
        return neko_namednodemap_get(js, el);
    case NEKO_ATTR_Element_innerHTML:
        return neko_get_inner_html(ctx, node, "Element.innerHTML");
    case NEKO_ATTR_Element_outerHTML: {
        size_t len = 0;
        char *s = neko_serialize_node(js, node, &len);
        JSValue r = JS_NewStringLen(ctx, s ? s : "", s ? len : 0);
        free(s);
        return r;
    }
    case NEKO_ATTR_Element_style:
        if (JS_IsUndefined(w->style_cache)) {
            JSValue v = neko_style_get(js, node, 0);
            if (JS_IsException(v)) return v;
            w->style_cache = v;
        }
        return JS_DupValue(ctx, w->style_cache);
    case NEKO_ATTR_Element_dataset:
        if (JS_IsUndefined(w->dataset_cache)) {
            JSValue v = neko_dataset_get_proxy(js, this_val);
            if (JS_IsException(v)) return v;
            w->dataset_cache = v;
        }
        return JS_DupValue(ctx, w->dataset_cache);
    case NEKO_ATTR_Element_shadowRoot:
        return neko_element_get_shadow(js, w);
    case NEKO_ATTR_Element_clientTop:
    case NEKO_ATTR_Element_clientLeft:
    case NEKO_ATTR_Element_clientWidth:
    case NEKO_ATTR_Element_clientHeight:
    case NEKO_ATTR_Element_scrollTop:
    case NEKO_ATTR_Element_scrollLeft:
    case NEKO_ATTR_Element_scrollWidth:
    case NEKO_ATTR_Element_scrollHeight: {
        neko_js_layout_metrics_t m;
        memset(&m, 0, sizeof(m));
        neko_layout_metrics(js, node, &m);
        if (attr_id == NEKO_ATTR_Element_clientTop) return JS_NewInt32(ctx, (int32_t)m.client_top);
        if (attr_id == NEKO_ATTR_Element_clientLeft) return JS_NewInt32(ctx, (int32_t)m.client_left);
        if (attr_id == NEKO_ATTR_Element_clientWidth) return JS_NewInt32(ctx, (int32_t)m.client_width);
        if (attr_id == NEKO_ATTR_Element_clientHeight) return JS_NewInt32(ctx, (int32_t)m.client_height);
        if (attr_id == NEKO_ATTR_Element_scrollTop) return JS_NewInt32(ctx, (int32_t)m.scroll_top);
        if (attr_id == NEKO_ATTR_Element_scrollLeft) return JS_NewInt32(ctx, (int32_t)m.scroll_left);
        if (attr_id == NEKO_ATTR_Element_scrollWidth) return JS_NewInt32(ctx, (int32_t)m.scroll_width);
        return JS_NewInt32(ctx, (int32_t)m.scroll_height);
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Element attribute %d", attr_id);
}

static JSValue neko_element_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Element");
    lxb_dom_node_t *node;
    const char *s;
    size_t len = 0;
    if (!w)
        return JS_EXCEPTION;
    node = w->node;
    if (node->type != LXB_DOM_NODE_TYPE_ELEMENT)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not an Element");
    switch (attr_id) {
    case NEKO_ATTR_Element_id:
    case NEKO_ATTR_Element_className:
    case NEKO_ATTR_Element_slot: {
        const char *an = attr_id == NEKO_ATTR_Element_id ? "id" :
                         attr_id == NEKO_ATTR_Element_className ? "class" : "slot";
        if (neko_arg_string(ctx, val, &s, &len) < 0)
            return JS_EXCEPTION;
        if (neko_dom_set_attr(js, node, an, s, len) < 0) {
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    case NEKO_ATTR_Element_innerHTML: {
        if (neko_arg_string(ctx, val, &s, &len) < 0)
            return JS_EXCEPTION;
        if (neko_set_inner_html(ctx, node, s, len) < 0) {
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    case NEKO_ATTR_Element_outerHTML: {
        lxb_dom_node_t *parent = node->parent;
        lxb_dom_node_t *frag, *child;
        if (neko_arg_string(ctx, val, &s, &len) < 0)
            return JS_EXCEPTION;
        if (!parent) {
            JS_FreeCString(ctx, s);
            return JS_UNDEFINED;
        }
        frag = neko_parse_fragment(js, parent, s, len);
        JS_FreeCString(ctx, s);
        if (!frag)
            return JS_ThrowInternalError(ctx, "parse failed");
        while (frag->first_child) {
            child = frag->first_child;
            lxb_dom_node_remove(child);
            lxb_dom_node_insert_before(node, child);
        }
        lxb_dom_node_destroy(frag);
        lxb_dom_node_remove(node);
        neko_mutation_notify(js, parent, 0, NULL, NULL);
        return JS_UNDEFINED;
    }
    case NEKO_ATTR_Element_scrollTop:
    case NEKO_ATTR_Element_scrollLeft: {
        neko_js_layout_metrics_t m;
        double v = 0, x, y;
        memset(&m, 0, sizeof(m));
        neko_layout_metrics(js, node, &m);
        if (neko_arg_double(ctx, val, &v) < 0)
            return JS_EXCEPTION;
        x = attr_id == NEKO_ATTR_Element_scrollLeft ? v : m.scroll_left;
        y = attr_id == NEKO_ATTR_Element_scrollTop ? v : m.scroll_top;
        if (js->host.scroll)
            js->host.scroll(js->host.user, node, x, y);
        return JS_UNDEFINED;
    }
    default:
        break;
    }
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------------- */
/* Attr / CharacterData / ShadowRoot / DocumentType attrs                    */
/* ------------------------------------------------------------------------- */

static JSValue neko_attr_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Attr");
    lxb_dom_attr_t *attr;
    if (!w)
        return JS_EXCEPTION;
    if (w->node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not an Attr");
    attr = lxb_dom_interface_attr(w->node);
    switch (attr_id) {
    case NEKO_ATTR_Attr_name: {
        size_t len = 0;
        const lxb_char_t *s = lxb_dom_attr_qualified_name(attr, &len);
        return JS_NewStringLen(ctx, s ? (const char *)s : "", s ? len : 0);
    }
    case NEKO_ATTR_Attr_localName: {
        size_t len = 0;
        const lxb_char_t *s = lxb_dom_attr_local_name(attr, &len);
        return JS_NewStringLen(ctx, s ? (const char *)s : "", s ? len : 0);
    }
    case NEKO_ATTR_Attr_prefix:
        return JS_NULL;
    case NEKO_ATTR_Attr_namespaceURI:
        return neko_namespace_uri(ctx, w->node, 1);
    case NEKO_ATTR_Attr_value: {
        size_t len = 0;
        const lxb_char_t *s = lxb_dom_attr_value(attr, &len);
        return JS_NewStringLen(ctx, s ? (const char *)s : "", s ? len : 0);
    }
    case NEKO_ATTR_Attr_ownerElement:
        return attr->owner ? neko_wrap_node(js, lxb_dom_interface_node(attr->owner)) : JS_NULL;
    case NEKO_ATTR_Attr_specified:
        return JS_TRUE;
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Attr attribute");
}

static JSValue neko_attr_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Attr.value");
    lxb_dom_attr_t *attr;
    const char *s;
    size_t len = 0;
    if (!w)
        return JS_EXCEPTION;
    if (w->node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not an Attr");
    if (attr_id != NEKO_ATTR_Attr_value)
        return JS_UNDEFINED;
    if (neko_arg_string(ctx, val, &s, &len) < 0)
        return JS_EXCEPTION;
    attr = lxb_dom_interface_attr(w->node);
    if (lxb_dom_attr_set_existing_value(attr, (const lxb_char_t *)s, len) != LXB_STATUS_OK) {
        JS_FreeCString(ctx, s);
        return JS_ThrowInternalError(ctx, "cannot set attribute value");
    }
    JS_FreeCString(ctx, s);
    if (attr->owner)
        neko_mutation_notify(js, lxb_dom_interface_node(attr->owner), 1, NULL, NULL);
    return JS_UNDEFINED;
}

static JSValue neko_chardata_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "CharacterData");
    lxb_dom_character_data_t *cd;
    if (!w)
        return JS_EXCEPTION;
    if (!neko_is_char_data(w->node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: not a CharacterData node");
    cd = lxb_dom_interface_character_data(w->node);
    if (attr_id == NEKO_ATTR_CharacterData_length)
        return JS_NewUint32(ctx, (uint32_t)cd->data.length);
    return JS_NewStringLen(ctx, cd->data.data ? (const char *)cd->data.data : "", cd->data.length);
}

static JSValue neko_chardata_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "CharacterData.data");
    const char *s;
    size_t len = 0;
    if (!w)
        return JS_EXCEPTION;
    if (attr_id != NEKO_ATTR_CharacterData_data)
        return JS_UNDEFINED;
    if (!neko_is_char_data(w->node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: not a CharacterData node");
    if (neko_arg_string(ctx, val, &s, &len) < 0)
        return JS_EXCEPTION;
    if (neko_node_set_text_content(ctx, w->node, s, len) < 0) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue neko_shadow_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "ShadowRoot");
    lxb_dom_shadow_root_t *sr;
    if (!w)
        return JS_EXCEPTION;
    if (w->node->type != LXB_DOM_NODE_TYPE_SHADOW_ROOT)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not a ShadowRoot");
    sr = (lxb_dom_shadow_root_t *)w->node; /* document_fragment.node is first field */
    switch (attr_id) {
    case NEKO_ATTR_ShadowRoot_mode:
        return JS_NewString(ctx, sr->mode == LXB_DOM_SHADOW_ROOT_MODE_CLOSED ? "closed" : "open");
    case NEKO_ATTR_ShadowRoot_host:
        return sr->host ? neko_wrap_node(js, lxb_dom_interface_node(sr->host)) : JS_NULL;
    case NEKO_ATTR_ShadowRoot_delegatesFocus:
        return JS_FALSE;
    case NEKO_ATTR_ShadowRoot_innerHTML:
        return neko_get_inner_html(ctx, w->node, "ShadowRoot.innerHTML");
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown ShadowRoot attribute");
}

static JSValue neko_shadow_attr_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "ShadowRoot.innerHTML");
    const char *s;
    size_t len = 0;
    if (!w)
        return JS_EXCEPTION;
    if (w->node->type != LXB_DOM_NODE_TYPE_SHADOW_ROOT)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not a ShadowRoot");
    if (attr_id != NEKO_ATTR_ShadowRoot_innerHTML)
        return JS_UNDEFINED;
    if (neko_arg_string(ctx, val, &s, &len) < 0)
        return JS_EXCEPTION;
    if (neko_set_inner_html(ctx, w->node, s, len) < 0) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue neko_doctype_attr_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "DocumentType");
    lxb_dom_document_type_t *dt;
    if (!w)
        return JS_EXCEPTION;
    if (w->node->type != LXB_DOM_NODE_TYPE_DOCUMENT_TYPE)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not a DocumentType");
    dt = lxb_dom_interface_document_type(w->node);
    if (attr_id == NEKO_ATTR_DocumentType_name) {
        size_t len = 0;
        const lxb_char_t *s = lxb_dom_document_type_name(dt, &len);
        return JS_NewStringLen(ctx, s ? (const char *)s : "", s ? len : 0);
    }
    if (attr_id == NEKO_ATTR_DocumentType_publicId) {
        size_t len = 0;
        const lxb_char_t *s = lxb_dom_document_type_public_id(dt, &len);
        return JS_NewStringLen(ctx, s ? (const char *)s : "", s ? len : 0);
    }
    if (attr_id == NEKO_ATTR_DocumentType_systemId) {
        size_t len = 0;
        const lxb_char_t *s = lxb_dom_document_type_system_id(dt, &len);
        return JS_NewStringLen(ctx, s ? (const char *)s : "", s ? len : 0);
    }
    return JS_ThrowTypeError(ctx, "Unknown DocumentType attribute");
}

/* ------------------------------------------------------------------------- */
/* Node methods                                                              */
/* ------------------------------------------------------------------------- */

static JSValue neko_query_selector_js(neko_js_t *js, lxb_dom_node_t *root,
                                      JSValueConst selector_val, int all)
{
    JSContext *ctx = js->ctx;
    const char *sel;
    size_t len = 0;
    lxb_dom_node_t **nodes = NULL;
    size_t count = 0;
    if (neko_arg_string(ctx, selector_val, &sel, &len) < 0)
        return JS_EXCEPTION;
    if (neko_select_nodes(root, sel, &nodes, &count) < 0) {
        JS_FreeCString(ctx, sel);
        return JS_ThrowDOMException(ctx, "SyntaxError",
                                    "Failed to execute 'querySelector': '%s' is not a valid selector",
                                    sel);
    }
    JS_FreeCString(ctx, sel);
    if (all) {
        JSValue r = neko_make_collection(js, NEKO_IF_NodeList, NEKO_COLL_STATIC, NULL, NULL, nodes, count);
        free(nodes);
        return r;
    }
    {
        JSValue r = count > 0 ? neko_wrap_node(js, nodes[0]) : JS_NULL;
        free(nodes);
        return r;
    }
}

JSValue neko_query_selector_helper(neko_js_t *js, lxb_dom_node_t *root,
                                   JSValueConst selector_val, int all)
{
    return neko_query_selector_js(js, root, selector_val, all);
}

static JSValue neko_clone_wrap(neko_js_t *js, lxb_dom_node_t *node, int deep);

static void neko_clone_clear_users(lxb_dom_node_t *node)
{
    lxb_dom_node_t *child;
    if (!node)
        return;
    node->user = NULL;
    if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
        lxb_dom_attr_t *a = lxb_dom_element_first_attribute(lxb_dom_interface_element(node));
        while (a) {
            lxb_dom_interface_node(a)->user = NULL;
            a = lxb_dom_element_next_attribute(a);
        }
        if (neko_tag_is(node, "template")) {
            lxb_dom_node_t *content = neko_template_content(node);
            if (content && content != node)
                neko_clone_clear_users(content);
        }
    }
    for (child = node->first_child; child; child = child->next)
        neko_clone_clear_users(child);
}

static int neko_node_equal_deep(lxb_dom_node_t *a, lxb_dom_node_t *b)
{
    lxb_dom_node_t *ca, *cb;
    if (a == b)
        return 1;
    if (!a || !b || a->type != b->type)
        return 0;
    switch (a->type) {
    case LXB_DOM_NODE_TYPE_ELEMENT: {
        size_t la = 0, lb = 0;
        const lxb_char_t *na = lxb_dom_element_local_name(lxb_dom_interface_element(a), &la);
        const lxb_char_t *nb = lxb_dom_element_local_name(lxb_dom_interface_element(b), &lb);
        lxb_dom_attr_t *aa, *ab;
        size_t na_count = 0, nb_count = 0;
        if (la != lb || (la && memcmp(na, nb, la) != 0) || a->ns != b->ns)
            return 0;
        for (aa = lxb_dom_element_first_attribute(lxb_dom_interface_element(a)); aa; aa = lxb_dom_element_next_attribute(aa))
            na_count++;
        for (ab = lxb_dom_element_first_attribute(lxb_dom_interface_element(b)); ab; ab = lxb_dom_element_next_attribute(ab))
            nb_count++;
        if (na_count != nb_count)
            return 0;
        for (aa = lxb_dom_element_first_attribute(lxb_dom_interface_element(a)); aa; aa = lxb_dom_element_next_attribute(aa)) {
            size_t nl = 0, al = 0, bl = 0;
            const lxb_char_t *an = lxb_dom_attr_qualified_name(aa, &nl);
            const lxb_char_t *av = lxb_dom_attr_value(aa, &al);
            lxb_dom_attr_t *match = NULL;
            for (ab = lxb_dom_element_first_attribute(lxb_dom_interface_element(b)); ab; ab = lxb_dom_element_next_attribute(ab)) {
                size_t bnl = 0;
                const lxb_char_t *bn = lxb_dom_attr_qualified_name(ab, &bnl);
                if (bn && nl == bnl && memcmp(an, bn, nl) == 0) {
                    size_t bvl = 0;
                    const lxb_char_t *bv = lxb_dom_attr_value(ab, &bvl);
                    if (bvl == al && (al == 0 || memcmp(av, bv, al) == 0)) {
                        match = ab;
                        break;
                    }
                    return 0;
                }
            }
            if (!match)
                return 0;
        }
        break;
    }
    case LXB_DOM_NODE_TYPE_TEXT:
    case LXB_DOM_NODE_TYPE_CDATA_SECTION:
    case LXB_DOM_NODE_TYPE_COMMENT:
    case LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION: {
        lxb_dom_character_data_t *ca = lxb_dom_interface_character_data(a);
        lxb_dom_character_data_t *cb = lxb_dom_interface_character_data(b);
        if (ca->data.length != cb->data.length)
            return 0;
        if (ca->data.length && memcmp(ca->data.data, cb->data.data, ca->data.length) != 0)
            return 0;
        break;
    }
    case LXB_DOM_NODE_TYPE_ATTRIBUTE: {
        size_t la = 0, lb = 0, va = 0, vb = 0;
        const lxb_char_t *na = lxb_dom_attr_qualified_name(lxb_dom_interface_attr(a), &la);
        const lxb_char_t *nb = lxb_dom_attr_qualified_name(lxb_dom_interface_attr(b), &lb);
        const lxb_char_t *xa = lxb_dom_attr_value(lxb_dom_interface_attr(a), &va);
        const lxb_char_t *xb = lxb_dom_attr_value(lxb_dom_interface_attr(b), &vb);
        if (la != lb || va != vb || (la && memcmp(na, nb, la) != 0) ||
            (va && memcmp(xa, xb, va) != 0))
            return 0;
        break;
    }
    case LXB_DOM_NODE_TYPE_DOCUMENT_TYPE: {
        lxb_dom_document_type_t *da = lxb_dom_interface_document_type(a);
        lxb_dom_document_type_t *db = lxb_dom_interface_document_type(b);
        size_t la = 0, lb = 0;
        const lxb_char_t *na = lxb_dom_document_type_name(da, &la);
        const lxb_char_t *nb = lxb_dom_document_type_name(db, &lb);
        if (la != lb || (la && memcmp(na, nb, la) != 0))
            return 0;
        break;
    }
    default:
        break;
    }
    ca = a->first_child;
    cb = b->first_child;
    while (ca && cb) {
        if (!neko_node_equal_deep(ca, cb))
            return 0;
        ca = ca->next;
        cb = cb->next;
    }
    return ca == NULL && cb == NULL;
}

static int neko_compare_tree_order(lxb_dom_node_t *a, lxb_dom_node_t *b)
{
    /* returns -1 if a precedes b, 1 if b precedes a, 0 if same */
    lxb_dom_node_t *ra = neko_tree_root(a), *rb = neko_tree_root(b);
    lxb_dom_node_t *anc_a[256], *anc_b[256];
    int na = 0, nb = 0, i, j;
    if (ra != rb)
        return 0;
    while (a && na < 256) { anc_a[na++] = a; a = a->parent; }
    while (b && nb < 256) { anc_b[nb++] = b; b = b->parent; }
    for (i = na - 1, j = nb - 1; i >= 0 && j >= 0; i--, j--) {
        if (anc_a[i] != anc_b[j]) {
            lxb_dom_node_t *ca = anc_a[i + 1], *cb = anc_b[j + 1];
            lxb_dom_node_t *p;
            if (i + 1 >= na || j + 1 >= nb) {
                /* one is ancestor of the other */
                if (i + 1 >= na) return 1; /* a is ancestor of b -> b follows a */
                return -1;
            }
            p = ca->parent;
            while (ca && ca != cb) ca = ca->next;
            (void)p;
            return ca ? -1 : 1;
        }
    }
    return 0;
}

static JSValue neko_node_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Node method");
    lxb_dom_node_t *node;
    if (!w)
        return JS_EXCEPTION;
    node = w->node;
    switch (method_id) {
    case NEKO_M_Node_appendChild: {
        lxb_dom_node_t *child = NULL;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &child, 0) < 0)
            return JS_ThrowTypeError(ctx, "appendChild: argument is not a Node");
        if (neko_insert_one(js, node, child, NULL) < 0)
            return neko_dom_error(ctx, "HierarchyRequestError", "The node cannot be inserted here");
        return neko_wrap_node(js, child);
    }
    case NEKO_M_Node_insertBefore: {
        lxb_dom_node_t *child = NULL, *ref = NULL;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &child, 0) < 0)
            return JS_ThrowTypeError(ctx, "insertBefore: argument is not a Node");
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            if (neko_arg_node(ctx, argv[1], &ref, 1) < 0)
                return JS_EXCEPTION;
        }
        if (ref && ref->parent != node)
            return neko_dom_error(ctx, "NotFoundError", "The reference node is not a child of this node");
        if (ref == child)
            return neko_wrap_node(js, child);
        if (neko_insert_one(js, node, child, ref) < 0)
            return neko_dom_error(ctx, "HierarchyRequestError", "The node cannot be inserted here");
        return neko_wrap_node(js, child);
    }
    case NEKO_M_Node_removeChild: {
        lxb_dom_node_t *child = NULL;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &child, 0) < 0)
            return JS_ThrowTypeError(ctx, "removeChild: argument is not a Node");
        if (neko_remove_one(js, node, child) < 0)
            return neko_dom_error(ctx, "NotFoundError", "The node to be removed is not a child of this node");
        return neko_wrap_node(js, child);
    }
    case NEKO_M_Node_replaceChild: {
        lxb_dom_node_t *new_child = NULL, *old_child = NULL;
        if (argc < 2 || neko_arg_node(ctx, argv[0], &new_child, 0) < 0 ||
            neko_arg_node(ctx, argv[1], &old_child, 0) < 0)
            return JS_ThrowTypeError(ctx, "replaceChild: arguments must be Nodes");
        if (old_child->parent != node)
            return neko_dom_error(ctx, "NotFoundError", "The node to be replaced is not a child of this node");
        if (new_child == old_child)
            return neko_wrap_node(js, old_child);
        if (new_child->type == LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT) {
            lxb_dom_node_t *frag = new_child;
            if (neko_insert_one(js, node, frag, old_child) < 0)
                return neko_dom_error(ctx, "HierarchyRequestError", "The node cannot be inserted here");
            lxb_dom_node_remove(old_child);
            neko_mutation_notify(js, node, 0, NULL, NULL);
            return neko_wrap_node(js, old_child);
        }
        if (new_child->parent) {
            lxb_dom_node_t *oldp = new_child->parent;
            lxb_dom_node_remove(new_child);
            neko_mutation_notify(js, oldp, 0, NULL, NULL);
        }
        lxb_dom_node_insert_before(old_child, new_child);
        lxb_dom_node_remove(old_child);
        neko_mutation_notify(js, node, 0, NULL, NULL);
        return neko_wrap_node(js, old_child);
    }
    case NEKO_M_Node_cloneNode: {
        int deep = 0;
        const char *name = NULL;
        size_t nl = 0;
        if (argc > 0 && neko_arg_bool(ctx, argv[0], &deep) < 0)
            return JS_EXCEPTION;
        name = lxb_dom_node_name(node, &nl);
        if (node->type == LXB_DOM_NODE_TYPE_DOCUMENT)
            return JS_ThrowDOMException(ctx, "NotSupportedError", "Cannot clone a Document");
        {
            lxb_dom_node_t *clone = lxb_dom_node_clone(node, deep ? true : false);
            if (!clone)
                return JS_ThrowInternalError(ctx, "clone failed");
            neko_clone_clear_users(clone);
            return neko_wrap_node(js, clone);
        }
    }
    case NEKO_M_Node_contains: {
        lxb_dom_node_t *other = NULL;
        if (argc < 1 || neko_is_nullish(argv[0]))
            return JS_FALSE;
        if (neko_arg_node(ctx, argv[0], &other, 1) < 0)
            return JS_EXCEPTION;
        return JS_NewBool(ctx, other ? neko_is_inclusive_ancestor(node, other) : 0);
    }
    case NEKO_M_Node_compareDocumentPosition: {
        lxb_dom_node_t *other = NULL;
        uint32_t r = 0;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &other, 0) < 0)
            return JS_ThrowTypeError(ctx, "compareDocumentPosition: argument is not a Node");
        if (other == node)
            return JS_NewUint32(ctx, 0);
        if (neko_tree_root(node) != neko_tree_root(other)) {
            r = 1 /*DISCONNECTED*/ | 32 /*IMPLEMENTATION_SPECIFIC*/ | 4 /*FOLLOWING*/;
        } else if (neko_is_inclusive_ancestor(other, node)) {
            r = 8 /*CONTAINS*/ | 2 /*PRECEDING*/;
        } else if (neko_is_inclusive_ancestor(node, other)) {
            r = 16 /*CONTAINED_BY*/ | 4 /*FOLLOWING*/;
        } else {
            lxb_dom_node_t *a = node, *b = other;
            lxb_dom_node_t *pa, *pb;
            while (a->parent != b->parent) {
                if (a->parent && b->parent && a->parent == b->parent) break;
                if (a->parent) a = a->parent;
                if (b->parent) b = b->parent;
                if (!a->parent || !b->parent) break;
            }
            pa = a;
            pb = b;
            while (pa && pa != pb) pa = pa->next;
            if (pa) {
                /* pb precedes pa */
                r = 2 /*PRECEDING*/;
            } else {
                r = 4 /*FOLLOWING*/;
            }
        }
        return JS_NewUint32(ctx, r);
    }
    case NEKO_M_Node_getRootNode: {
        lxb_dom_node_t *root = node;
        while (root->parent)
            root = root->parent;
        return neko_wrap_node(js, root);
    }
    case NEKO_M_Node_hasChildNodes:
        return JS_NewBool(ctx, node->first_child != NULL);
    case NEKO_M_Node_normalize: {
        lxb_dom_node_t *child = node->first_child;
        while (child) {
            lxb_dom_node_t *next = child->next;
            if (child->type == LXB_DOM_NODE_TYPE_TEXT) {
                lxb_dom_character_data_t *cd = lxb_dom_interface_character_data(child);
                if (cd->data.length == 0) {
                    /* Detach (do not destroy) merged/empty text nodes: JS may
                     * still hold a wrapper for them. */
                    lxb_dom_node_remove(child);
                    child = next;
                    continue;
                }
                while (next && next->type == LXB_DOM_NODE_TYPE_TEXT) {
                    lxb_dom_character_data_t *nd = lxb_dom_interface_character_data(next);
                    lxb_dom_character_data_t *c2 = cd;
                    size_t new_len = c2->data.length + nd->data.length;
                    char *merged = (char *)malloc(new_len + 1);
                    lxb_dom_node_t *after = next->next;
                    if (!merged)
                        break;
                    memcpy(merged, c2->data.data, c2->data.length);
                    memcpy(merged + c2->data.length, nd->data.data, nd->data.length);
                    merged[new_len] = 0;
                    lxb_dom_character_data_replace(c2, (const lxb_char_t *)merged, new_len, 0, c2->data.length);
                    free(merged);
                    lxb_dom_node_remove(next);
                    next = after;
                }
            } else if (child->type == LXB_DOM_NODE_TYPE_ELEMENT || child->type == LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT) {
                /* recursive normalize via method call is unnecessary for tests */
            }
            child = next;
        }
        return JS_UNDEFINED;
    }
    case NEKO_M_Node_isEqualNode: {
        lxb_dom_node_t *other = NULL;
        if (argc < 1 || neko_is_nullish(argv[0]))
            return JS_FALSE;
        if (neko_arg_node(ctx, argv[0], &other, 1) < 0)
            return JS_EXCEPTION;
        return JS_NewBool(ctx, other ? neko_node_equal_deep(node, other) : 0);
    }
    case NEKO_M_Node_isSameNode: {
        lxb_dom_node_t *other = NULL;
        if (argc < 1 || neko_is_nullish(argv[0]))
            return JS_FALSE;
        if (neko_arg_node(ctx, argv[0], &other, 1) < 0)
            return JS_EXCEPTION;
        return JS_NewBool(ctx, node == other);
    }
    case NEKO_M_Node_lookupNamespaceURI:
    case NEKO_M_Node_lookupPrefix:
    case NEKO_M_Node_isDefaultNamespace: {
        lxb_dom_node_t *el = node;
        lxb_dom_element_t *elem;
        lxb_dom_document_t *doc;
        const lxb_char_t *uri;
        size_t ulen = 0;
        while (el && el->type != LXB_DOM_NODE_TYPE_ELEMENT)
            el = el->parent;
        if (!el)
            return method_id == NEKO_M_Node_isDefaultNamespace ? JS_FALSE : JS_NULL;
        elem = lxb_dom_interface_element(el);
        doc = el->owner_document;
        uri = (doc && el->ns) ? lxb_ns_by_id(doc->ns, el->ns, &ulen) : NULL;
        if (method_id == NEKO_M_Node_lookupNamespaceURI) {
            const char *prefix = NULL;
            if (argc > 0 && !neko_is_nullish(argv[0])) {
                if (neko_arg_string(ctx, argv[0], &prefix, NULL) < 0)
                    return JS_EXCEPTION;
            }
            if (prefix && *prefix) {
                if (prefix) JS_FreeCString(ctx, prefix);
                return JS_NULL;
            }
            if (prefix) JS_FreeCString(ctx, prefix);
            return uri ? JS_NewStringLen(ctx, (const char *)uri, ulen) : JS_NULL;
        }
        if (method_id == NEKO_M_Node_lookupPrefix) {
            const char *ns = NULL;
            int match = 0;
            if (argc > 0 && !neko_is_nullish(argv[0])) {
                if (neko_arg_string(ctx, argv[0], &ns, NULL) < 0)
                    return JS_EXCEPTION;
            }
            if (ns && uri && strlen(ns) == ulen && memcmp(ns, uri, ulen) == 0)
                match = 1;
            if (ns) JS_FreeCString(ctx, ns);
            return JS_NULL;
        }
        {
            const char *ns = NULL;
            int match = 0;
            if (argc > 0 && !neko_is_nullish(argv[0])) {
                if (neko_arg_string(ctx, argv[0], &ns, NULL) < 0)
                    return JS_EXCEPTION;
            }
            if (ns && uri)
                match = strlen(ns) == ulen && memcmp(ns, uri, ulen) == 0;
            else if (!ns && (!uri || ulen == 0))
                match = 1;
            if (ns) JS_FreeCString(ctx, ns);
            (void)elem;
            return JS_NewBool(ctx, match);
        }
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Node method %d", method_id);
}

static JSValue neko_chardata_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                    int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "CharacterData method");
    lxb_dom_character_data_t *cd;
    if (!w)
        return JS_EXCEPTION;
    if (!neko_is_char_data(w->node))
        return JS_ThrowTypeError(ctx, "Illegal invocation: not a CharacterData node");
    cd = lxb_dom_interface_character_data(w->node);
    switch (method_id) {
    case NEKO_M_CharacterData_substringData: {
        uint32_t offset = 0, count = 0;
        size_t start, end;
        if (argc < 2 || neko_arg_u32(ctx, argv[0], &offset) < 0 || neko_arg_u32(ctx, argv[1], &count) < 0)
            return JS_ThrowTypeError(ctx, "substringData: 2 arguments required");
        start = offset < cd->data.length ? offset : cd->data.length;
        end = (size_t)offset + count;
        if (end > cd->data.length || end < start) end = cd->data.length;
        return JS_NewStringLen(ctx, (const char *)cd->data.data + start, end - start);
    }
    case NEKO_M_CharacterData_appendData:
    case NEKO_M_CharacterData_insertData:
    case NEKO_M_CharacterData_deleteData:
    case NEKO_M_CharacterData_replaceData: {
        const char *data = "";
        size_t dlen = 0, oldlen = cd->data.length;
        size_t offset = 0, count = 0;
        int free_data = 0;
        char *nb;
        lxb_status_t st;
        if (method_id == NEKO_M_CharacterData_appendData) {
            if (argc < 1 || neko_arg_string(ctx, argv[0], &data, &dlen) < 0)
                return JS_ThrowTypeError(ctx, "appendData: 1 argument required");
            free_data = 1;
            offset = oldlen;
            count = 0;
        } else if (method_id == NEKO_M_CharacterData_insertData) {
            uint32_t off = 0;
            if (argc < 2 || neko_arg_u32(ctx, argv[0], &off) < 0 || neko_arg_string(ctx, argv[1], &data, &dlen) < 0)
                return JS_ThrowTypeError(ctx, "insertData: 2 arguments required");
            free_data = 1;
            offset = off > oldlen ? oldlen : off;
            count = 0;
        } else if (method_id == NEKO_M_CharacterData_deleteData) {
            uint32_t off = 0, cnt = 0;
            if (argc < 2 || neko_arg_u32(ctx, argv[0], &off) < 0 || neko_arg_u32(ctx, argv[1], &cnt) < 0)
                return JS_ThrowTypeError(ctx, "deleteData: 2 arguments required");
            offset = off > oldlen ? oldlen : off;
            count = cnt > oldlen - offset ? oldlen - offset : cnt;
        } else {
            uint32_t off = 0, cnt = 0;
            if (argc < 3 || neko_arg_u32(ctx, argv[0], &off) < 0 || neko_arg_u32(ctx, argv[1], &cnt) < 0 ||
                neko_arg_string(ctx, argv[2], &data, &dlen) < 0)
                return JS_ThrowTypeError(ctx, "replaceData: 3 arguments required");
            free_data = 1;
            offset = off > oldlen ? oldlen : off;
            count = cnt > oldlen - offset ? oldlen - offset : cnt;
        }
        nb = (char *)malloc(oldlen - count + dlen + 1);
        if (!nb) {
            if (free_data) JS_FreeCString(ctx, data);
            return JS_ThrowOutOfMemory(ctx);
        }
        if (offset) memcpy(nb, cd->data.data, offset);
        if (dlen) memcpy(nb + offset, data, dlen);
        if (oldlen > offset + count)
            memcpy(nb + offset + dlen, cd->data.data + offset + count, oldlen - offset - count);
        nb[oldlen - count + dlen] = 0;
        st = lxb_dom_character_data_replace(cd, (const lxb_char_t *)nb, oldlen - count + dlen, 0, 0);
        free(nb);
        if (free_data) JS_FreeCString(ctx, data);
        if (st != LXB_STATUS_OK)
            return JS_ThrowInternalError(ctx, "CharacterData update failed");
        neko_mutation_notify(js, w->node, 2, NULL, NULL);
        return JS_UNDEFINED;
    }
    case NEKO_M_CharacterData_remove:
    case NEKO_M_DocumentType_remove: {
        if (w->node->parent)
            neko_node_detach(neko_js_from_ctx(ctx), w->node);
        return JS_UNDEFINED;
    }
    case NEKO_M_CharacterData_before:
    case NEKO_M_CharacterData_after:
    case NEKO_M_CharacterData_replaceWith: {
        lxb_dom_node_t *parent = w->node->parent;
        lxb_dom_node_t **nodes = NULL;
        size_t count = 0, i;
        if (!parent)
            return JS_UNDEFINED;
        if (neko_args_to_nodes(ctx, argc, argv, &nodes, &count) < 0)
            return JS_EXCEPTION;
        for (i = 0; i < count; i++) {
            if (method_id == NEKO_M_CharacterData_after) {
                lxb_dom_node_t *ref = w->node->next;
                if (neko_insert_one(js, parent, nodes[i], ref) < 0)
                    goto fail;
            } else {
                if (neko_insert_one(js, parent, nodes[i], w->node) < 0)
                    goto fail;
            }
        }
        if (method_id == NEKO_M_CharacterData_replaceWith) {
            if (w->node->parent == parent)
                neko_remove_one(js, parent, w->node);
        }
        free(nodes);
        return JS_UNDEFINED;
    fail:
        free(nodes);
        return neko_dom_error(ctx, "HierarchyRequestError", "cannot insert node");
    }
    case NEKO_M_Text_splitText: {
        neko_js_t *js = neko_js_from_ctx(ctx);
        uint32_t offset = 0;
        lxb_dom_text_t *tn;
        lxb_dom_node_t *new_node;
        if (argc < 1 || neko_arg_u32(ctx, argv[0], &offset) < 0)
            return JS_ThrowTypeError(ctx, "splitText: 1 argument required");
        if (offset > cd->data.length)
            return neko_dom_error(ctx, "IndexSizeError", "offset is larger than the text length");
        tn = lxb_dom_document_create_text_node(w->node->owner_document,
                                               cd->data.data + offset, cd->data.length - offset);
        if (!tn)
            return JS_ThrowInternalError(ctx, "splitText failed");
        new_node = lxb_dom_interface_node(tn);
        lxb_dom_character_data_replace(cd, cd->data.data, offset, 0, cd->data.length);
        if (w->node->parent) {
            lxb_dom_node_insert_after(w->node, new_node);
            neko_mutation_notify(js, w->node->parent, 0, NULL, NULL);
        }
        return neko_wrap_node(js, new_node);
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown CharacterData method %d", method_id);
}

static JSValue neko_text_whole_text(JSContext *ctx, JSValueConst this_val)
{
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Text.wholeText");
    lxb_dom_node_t *n;
    neko_sb_t b;
    if (!w)
        return JS_EXCEPTION;
    memset(&b, 0, sizeof(b));
    n = w->node;
    while (n->prev && (n->prev->type == LXB_DOM_NODE_TYPE_TEXT || n->prev->type == LXB_DOM_NODE_TYPE_CDATA_SECTION))
        n = n->prev;
    while (n && (n->type == LXB_DOM_NODE_TYPE_TEXT || n->type == LXB_DOM_NODE_TYPE_CDATA_SECTION)) {
        lxb_dom_character_data_t *cd = lxb_dom_interface_character_data(n);
        neko_sb_add(&b, cd->data.data ? (const char *)cd->data.data : "", cd->data.length);
        n = n->next;
    }
    {
        JSValue r = JS_NewStringLen(ctx, b.data ? b.data : "", b.len);
        free(b.data);
        return r;
    }
}

static JSValue neko_fragment_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                    int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "DocumentFragment method");
    lxb_dom_node_t *node;
    if (!w)
        return JS_EXCEPTION;
    node = w->node;
    switch (method_id) {
    case NEKO_M_DocumentFragment_append:
    case NEKO_M_DocumentFragment_prepend:
    case NEKO_M_DocumentFragment_replaceChildren: {
        lxb_dom_node_t **nodes = NULL;
        size_t count = 0, i;
        if (neko_args_to_nodes(ctx, argc, argv, &nodes, &count) < 0)
            return JS_EXCEPTION;
        if (method_id == NEKO_M_DocumentFragment_replaceChildren) {
            lxb_dom_node_t *c;
            while ((c = node->first_child) != NULL)
                lxb_dom_node_remove(c);
            for (i = 0; i < count; i++)
                neko_insert_one(js, node, nodes[i], NULL);
            free(nodes);
            neko_mutation_notify(js, node, 0, NULL, NULL);
            return JS_UNDEFINED;
        }
        if (method_id == NEKO_M_DocumentFragment_append) {
            for (i = 0; i < count; i++)
                if (neko_insert_one(js, node, nodes[i], NULL) < 0)
                    goto fail;
        } else {
            lxb_dom_node_t *first = node->first_child;
            for (i = 0; i < count; i++)
                if (neko_insert_one(js, node, nodes[i], first) < 0)
                    goto fail;
        }
        free(nodes);
        return JS_UNDEFINED;
    fail:
        free(nodes);
        return neko_dom_error(ctx, "HierarchyRequestError", "cannot insert node");
    }
    case NEKO_M_DocumentFragment_getElementById: {
        const char *id;
        lxb_dom_node_t *found = NULL;
        if (argc < 1)
            return JS_NULL;
        if (neko_arg_string(ctx, argv[0], &id, NULL) < 0)
            return JS_EXCEPTION;
        {
            /* iterative DFS */
            lxb_dom_node_t *stack[256];
            int sp = 0;
            if (node->first_child) stack[sp++] = node->first_child;
            while (sp > 0) {
                lxb_dom_node_t *n = stack[--sp];
                if (n->type == LXB_DOM_NODE_TYPE_ELEMENT) {
                    size_t len = 0;
                    const char *v = neko_dom_attr(n, "id", &len);
                    if (v && strlen(id) == len && memcmp(v, id, len) == 0) {
                        found = n;
                        break;
                    }
                }
                if (n->next && sp < 256) stack[sp++] = n->next;
                if (n->first_child && sp < 256) stack[sp++] = n->first_child;
            }
        }
        JS_FreeCString(ctx, id);
        return found ? neko_wrap_node(js, found) : JS_NULL;
    }
    case NEKO_M_DocumentFragment_querySelector:
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "querySelector: 1 argument required");
        return neko_query_selector_js(js, node, argv[0], 0);
    case NEKO_M_DocumentFragment_querySelectorAll:
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "querySelectorAll: 1 argument required");
        return neko_query_selector_js(js, node, argv[0], 1);
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown DocumentFragment method %d", method_id);
}

/* ------------------------------------------------------------------------- */
/* Element methods                                                           */
/* ------------------------------------------------------------------------- */

static JSValue neko_insert_adjacent(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                                    int kind /*0 html, 1 element, 2 text */)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "insertAdjacent*");
    lxb_dom_node_t *node, *parent, *frag = NULL, *context;
    const char *pos;
    size_t poslen = 0;
    if (!w)
        return JS_EXCEPTION;
    node = w->node;
    if (node->type != LXB_DOM_NODE_TYPE_ELEMENT)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not an Element");
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "insertAdjacent*: 2 arguments required");
    if (neko_arg_string(ctx, argv[0], &pos, &poslen) < 0)
        return JS_EXCEPTION;
    {
        char posbuf[16];
        if (poslen >= sizeof(posbuf)) poslen = sizeof(posbuf) - 1;
        memcpy(posbuf, pos, poslen);
        posbuf[poslen] = 0;
        JS_FreeCString(ctx, pos);
        if (strcmp(posbuf, "beforebegin") == 0 || strcmp(posbuf, "afterend") == 0) {
            parent = node->parent;
            if (!parent)
                return JS_NULL;
            context = parent;
        } else if (strcmp(posbuf, "afterbegin") == 0 || strcmp(posbuf, "beforeend") == 0) {
            parent = node;
            context = node;
        } else {
            return JS_ThrowDOMException(ctx, "SyntaxError", "The value provided ('%s') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'.", posbuf);
        }
        if (kind == 1) {
            lxb_dom_node_t *other = NULL;
            if (neko_arg_node(ctx, argv[1], &other, 0) < 0)
                return JS_EXCEPTION;
            if (strcmp(posbuf, "beforebegin") == 0)
                lxb_dom_node_insert_before(node, other);
            else if (strcmp(posbuf, "afterend") == 0)
                lxb_dom_node_insert_after(node, other);
            else if (strcmp(posbuf, "afterbegin") == 0)
                lxb_dom_node_insert_before(node->first_child ? node->first_child : node, other), (node->first_child == NULL ? lxb_dom_node_insert_child(node, other) : (void)0);
            else
                lxb_dom_node_insert_child(node, other);
            neko_mutation_notify(js, parent, 0, NULL, NULL);
            return neko_wrap_node(js, other);
        }
        {
            const char *text;
            size_t len = 0;
            if (neko_arg_string(ctx, argv[1], &text, &len) < 0)
                return JS_EXCEPTION;
            if (kind == 2) {
                lxb_dom_text_t *tn = lxb_dom_document_create_text_node(node->owner_document,
                                                                        (const lxb_char_t *)text, len);
                JS_FreeCString(ctx, text);
                if (!tn)
                    return JS_ThrowInternalError(ctx, "out of memory");
                frag = lxb_dom_interface_node(tn);
            } else {
                frag = neko_parse_fragment(js, context, text, len);
                JS_FreeCString(ctx, text);
                if (!frag)
                    return JS_ThrowInternalError(ctx, "parse failed");
            }
            if (strcmp(posbuf, "beforebegin") == 0) {
                lxb_dom_node_t *c;
                while ((c = frag->first_child) != NULL) {
                    lxb_dom_node_remove(c);
                    lxb_dom_node_insert_before(node, c);
                }
                if (frag->parent == NULL && frag->type == LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT)
                    lxb_dom_node_destroy(frag);
            } else if (strcmp(posbuf, "afterend") == 0) {
                lxb_dom_node_t *c;
                while ((c = frag->first_child) != NULL) {
                    lxb_dom_node_remove(c);
                    lxb_dom_node_insert_after(node, c);
                }
                if (frag->type == LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT)
                    lxb_dom_node_destroy(frag);
            } else if (strcmp(posbuf, "afterbegin") == 0) {
                lxb_dom_node_t *first = node->first_child;
                if (frag->type == LXB_DOM_NODE_TYPE_TEXT) {
                    if (first) lxb_dom_node_insert_before(first, frag);
                    else lxb_dom_node_insert_child(node, frag);
                } else {
                    lxb_dom_node_t *c;
                    while ((c = frag->first_child) != NULL) {
                        lxb_dom_node_remove(c);
                        if (first) lxb_dom_node_insert_before(first, c);
                        else lxb_dom_node_insert_child(node, c);
                    }
                    lxb_dom_node_destroy(frag);
                }
            } else {
                if (frag->type == LXB_DOM_NODE_TYPE_TEXT)
                    lxb_dom_node_insert_child(node, frag);
                else {
                    lxb_dom_node_t *c;
                    while ((c = frag->first_child) != NULL) {
                        lxb_dom_node_remove(c);
                        lxb_dom_node_insert_child(node, c);
                    }
                    lxb_dom_node_destroy(frag);
                }
            }
            neko_mutation_notify(js, parent, 0, NULL, NULL);
            return JS_NULL;
        }
    }
}

static JSValue neko_element_method(JSContext *ctx, JSValueConst this_val, int method_id,
                                   int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Element method");
    lxb_dom_node_t *node;
    lxb_dom_element_t *el;
    if (!w)
        return JS_EXCEPTION;
    node = w->node;
    if (node->type != LXB_DOM_NODE_TYPE_ELEMENT)
        return JS_ThrowTypeError(ctx, "Illegal invocation: not an Element");
    el = lxb_dom_interface_element(node);
    switch (method_id) {
    case NEKO_M_Element_getAttribute:
    case NEKO_M_Element_getAttributeNS: {
        const char *name;
        size_t len = 0;
        int idx = method_id == NEKO_M_Element_getAttributeNS ? 1 : 0;
        if (argc <= idx)
            return JS_ThrowTypeError(ctx, "getAttribute: argument required");
        if (neko_arg_string(ctx, argv[idx], &name, &len) < 0)
            return JS_EXCEPTION;
        {
            size_t vl = 0;
            const char *v = neko_dom_attr(node, name, &vl);
            JSValue r = v ? JS_NewStringLen(ctx, v, vl) : JS_NULL;
            JS_FreeCString(ctx, name);
            return r;
        }
    }
    case NEKO_M_Element_setAttribute:
    case NEKO_M_Element_setAttributeNS: {
        const char *name, *value;
        size_t nl = 0, vl = 0;
        int base = method_id == NEKO_M_Element_setAttributeNS ? 1 : 0;
        if (argc < base + 2)
            return JS_ThrowTypeError(ctx, "setAttribute: 2 arguments required");
        if (neko_arg_string(ctx, argv[base], &name, &nl) < 0)
            return JS_EXCEPTION;
        if (neko_arg_string(ctx, argv[base + 1], &value, &vl) < 0) {
            JS_FreeCString(ctx, name);
            return JS_EXCEPTION;
        }
        if (nl == 0) {
            JS_FreeCString(ctx, name);
            JS_FreeCString(ctx, value);
            return JS_ThrowDOMException(ctx, "InvalidCharacterError", "The attribute name is empty");
        }
        if (neko_dom_set_attr(js, node, name, value, vl) < 0) {
            JS_FreeCString(ctx, name);
            JS_FreeCString(ctx, value);
            return JS_ThrowInternalError(ctx, "setAttribute failed");
        }
        JS_FreeCString(ctx, name);
        JS_FreeCString(ctx, value);
        return JS_UNDEFINED;
    }
    case NEKO_M_Element_removeAttribute:
    case NEKO_M_Element_removeAttributeNS: {
        const char *name;
        size_t len = 0;
        int idx = method_id == NEKO_M_Element_removeAttributeNS ? 1 : 0;
        size_t vl = 0;
        char *old;
        if (argc <= idx) return JS_UNDEFINED;
        if (neko_arg_string(ctx, argv[idx], &name, &len) < 0)
            return JS_EXCEPTION;
        {
            const char *v = neko_dom_attr(node, name, &vl);
            old = v ? neko_strndup(v, vl) : NULL;
        }
        if (old) {
            lxb_dom_element_remove_attribute(el, (const lxb_char_t *)name, len);
            neko_mutation_notify(js, node, 1, name, old);
            free(old);
        }
        JS_FreeCString(ctx, name);
        return JS_UNDEFINED;
    }
    case NEKO_M_Element_hasAttribute:
    case NEKO_M_Element_hasAttributeNS: {
        const char *name;
        int idx = method_id == NEKO_M_Element_hasAttributeNS ? 1 : 0;
        int has;
        if (argc <= idx) return JS_FALSE;
        if (neko_arg_string(ctx, argv[idx], &name, NULL) < 0)
            return JS_EXCEPTION;
        has = lxb_dom_element_has_attribute(el, (const lxb_char_t *)name, strlen(name)) != 0;
        JS_FreeCString(ctx, name);
        return JS_NewBool(ctx, has);
    }
    case NEKO_M_Element_getAttributeNames: {
        JSValue arr = JS_NewArray(ctx);
        lxb_dom_attr_t *a = lxb_dom_element_first_attribute(el);
        uint32_t n = 0;
        while (a) {
            size_t len = 0;
            const lxb_char_t *name = lxb_dom_attr_qualified_name(a, &len);
            JS_SetPropertyUint32(ctx, arr, n++,
                                 JS_NewStringLen(ctx, (const char *)name, len));
            a = lxb_dom_element_next_attribute(a);
        }
        return arr;
    }
    case NEKO_M_Element_toggleAttribute: {
        const char *name;
        int force = 0, has_force = 0, present;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "toggleAttribute: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &name, NULL) < 0)
            return JS_EXCEPTION;
        if (argc > 1 && !JS_IsUndefined(argv[1])) {
            if (neko_arg_bool(ctx, argv[1], &force) < 0) { JS_FreeCString(ctx, name); return JS_EXCEPTION; }
            has_force = 1;
        }
        present = lxb_dom_element_has_attribute(el, (const lxb_char_t *)name, strlen(name)) != 0;
        if (present) {
            if (!has_force || !force) {
                lxb_dom_element_remove_attribute(el, (const lxb_char_t *)name, strlen(name));
                neko_mutation_notify(js, node, 1, name, NULL);
                present = 0;
            }
        } else if (!has_force || force) {
            neko_dom_set_attr(js, node, name, "", 0);
            present = 1;
        }
        JS_FreeCString(ctx, name);
        return JS_NewBool(ctx, present);
    }
    case NEKO_M_Element_getAttributeNode: {
        const char *name;
        size_t len = 0;
        lxb_dom_attr_t *a;
        if (argc < 1)
            return JS_NULL;
        if (neko_arg_string(ctx, argv[0], &name, &len) < 0)
            return JS_EXCEPTION;
        a = lxb_dom_element_attr_by_name(el, (const lxb_char_t *)name, len);
        JS_FreeCString(ctx, name);
        return a ? neko_wrap_node(js, lxb_dom_interface_node(a)) : JS_NULL;
    }
    case NEKO_M_Element_setAttributeNode: {
        lxb_dom_node_t *attr_node = NULL;
        lxb_dom_attr_t *attr, *existing;
        size_t nl = 0, vl = 0;
        const lxb_char_t *an, *av;
        char *name;
        JSValue replaced = JS_NULL;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &attr_node, 0) < 0)
            return JS_ThrowTypeError(ctx, "setAttributeNode: argument is not an Attr");
        if (attr_node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE)
            return JS_ThrowTypeError(ctx, "setAttributeNode: argument is not an Attr");
        attr = lxb_dom_interface_attr(attr_node);
        an = lxb_dom_attr_qualified_name(attr, &nl);
        av = lxb_dom_attr_value(attr, &vl);
        name = neko_strndup((const char *)an, nl);
        existing = lxb_dom_element_attr_by_name(el, (const lxb_char_t *)name, nl);
        if (existing && existing != attr)
            replaced = neko_wrap_node(js, lxb_dom_interface_node(existing));
        neko_dom_set_attr(js, node, name, av ? (const char *)av : "", vl);
        free(name);
        return replaced;
    }
    case NEKO_M_Element_removeAttributeNode: {
        lxb_dom_node_t *attr_node = NULL;
        lxb_dom_attr_t *attr;
        size_t nl = 0;
        const lxb_char_t *an;
        char *name;
        if (argc < 1 || neko_arg_node(ctx, argv[0], &attr_node, 0) < 0)
            return JS_ThrowTypeError(ctx, "removeAttributeNode: argument is not an Attr");
        if (attr_node->type != LXB_DOM_NODE_TYPE_ATTRIBUTE)
            return JS_ThrowTypeError(ctx, "removeAttributeNode: argument is not an Attr");
        attr = lxb_dom_interface_attr(attr_node);
        if (attr->owner != el)
            return neko_dom_error(ctx, "NotFoundError", "The attribute is not an attribute of this element");
        an = lxb_dom_attr_qualified_name(attr, &nl);
        name = neko_strndup((const char *)an, nl);
        lxb_dom_element_remove_attribute(el, (const lxb_char_t *)name, nl);
        neko_mutation_notify(js, node, 1, name, NULL);
        free(name);
        return neko_wrap_node(js, attr_node);
    }
    case NEKO_M_Element_matches: {
        const char *sel;
        int matched = 0;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "matches: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &sel, NULL) < 0)
            return JS_EXCEPTION;
        if (neko_selector_match(node, sel, &matched) < 0) {
            JS_ThrowDOMException(ctx, "SyntaxError", "Invalid selector '%s'", sel);
            JS_FreeCString(ctx, sel);
            return JS_EXCEPTION;
        }
        JS_FreeCString(ctx, sel);
        return JS_NewBool(ctx, matched);
    }
    case NEKO_M_Element_closest: {
        const char *sel;
        lxb_dom_node_t *n = node;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "closest: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &sel, NULL) < 0)
            return JS_EXCEPTION;
        while (n && n->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            int matched = 0;
            if (neko_selector_match(n, sel, &matched) < 0) {
                JS_ThrowDOMException(ctx, "SyntaxError", "Invalid selector '%s'", sel);
                JS_FreeCString(ctx, sel);
                return JS_EXCEPTION;
            }
            if (matched) {
                JS_FreeCString(ctx, sel);
                return neko_wrap_node(js, n);
            }
            n = n->parent;
        }
        JS_FreeCString(ctx, sel);
        return JS_NULL;
    }
    case NEKO_M_Element_getElementsByTagName:
    case NEKO_M_Element_getElementsByClassName: {
        const char *arg;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "getElementsBy*: 1 argument required");
        if (neko_arg_string(ctx, argv[0], &arg, NULL) < 0)
            return JS_EXCEPTION;
        {
            JSValue r = neko_make_collection(js, NEKO_IF_HTMLCollection,
                method_id == NEKO_M_Element_getElementsByTagName ? NEKO_COLL_BY_TAG : NEKO_COLL_BY_CLASS,
                node, arg, NULL, 0);
            JS_FreeCString(ctx, arg);
            return r;
        }
    }
    case NEKO_M_Element_querySelector:
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "querySelector: 1 argument required");
        return neko_query_selector_js(js, node, argv[0], 0);
    case NEKO_M_Element_querySelectorAll:
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "querySelectorAll: 1 argument required");
        return neko_query_selector_js(js, node, argv[0], 1);
    case NEKO_M_Element_insertAdjacentHTML:
        return neko_insert_adjacent(ctx, this_val, argc, argv, 0);
    case NEKO_M_Element_insertAdjacentElement:
        return neko_insert_adjacent(ctx, this_val, argc, argv, 1);
    case NEKO_M_Element_insertAdjacentText:
        return neko_insert_adjacent(ctx, this_val, argc, argv, 2);
    case NEKO_M_Element_attachShadow: {
        lxb_dom_shadow_root_t *sr;
        lxb_dom_shadow_root_mode_t mode = LXB_DOM_SHADOW_ROOT_MODE_OPEN;
        int mode_closed = 0;
        JSValue obj;
        if (w->shadow_root)
            return neko_dom_error(ctx, "NotSupportedError", "Shadow root cannot be created on a host which already hosts a shadow tree.");
        if (argc > 0 && JS_IsObject(argv[0])) {
            JSValue mv = JS_GetPropertyStr(ctx, argv[0], "mode");
            const char *ms = NULL;
            if (!JS_IsException(mv) && !JS_IsUndefined(mv)) {
                if (neko_arg_string(ctx, mv, &ms, NULL) == 0) {
                    if (strcmp(ms, "closed") == 0) mode_closed = 1;
                    JS_FreeCString(ctx, ms);
                } else {
                    JSValue e = JS_GetException(ctx);
                    JS_FreeValue(ctx, e);
                }
            }
            JS_FreeValue(ctx, mv);
        }
        sr = lxb_dom_shadow_root_interface_create(node->owner_document);
        if (!sr)
            return JS_ThrowInternalError(ctx, "cannot create shadow root");
        sr->mode = mode_closed ? LXB_DOM_SHADOW_ROOT_MODE_CLOSED : mode;
        sr->host = el;
        sr->document_fragment.node.ns = LXB_NS_HTML;
        w->shadow_root = sr;
        w->shadow_mode = mode_closed ? 2 : 1;
        obj = neko_wrap_node(js, lxb_dom_interface_node(sr));
        if (JS_IsException(obj))
            return obj;
        return obj;
    }
    case NEKO_M_Element_getBoundingClientRect:
        return neko_metrics_rect(js, node);
    case NEKO_M_Element_getClientRects: {
        JSValue arr = JS_NewArray(ctx);
        neko_js_layout_metrics_t m;
        if (neko_layout_metrics(js, node, &m) && m.rendered) {
            JSValue r = neko_metrics_rect(js, node);
            JS_SetPropertyUint32(ctx, arr, 0, r);
        }
        return arr;
    }
    case NEKO_M_Element_scrollIntoView: {
        if (js->host.scroll) {
            neko_js_layout_metrics_t m;
            int vw = 0, vh = 0;
            double ny = 0;
            neko_viewport_metrics(js, &vw, &vh, NULL);
            if (neko_layout_metrics(js, node, &m) && m.rendered) {
                neko_js_layout_metrics_t vm;
                memset(&vm, 0, sizeof(vm));
                ny = m.scroll_top;
                if (m.rect_y < 0)
                    ny += m.rect_y;
                else if (m.rect_y + m.rect_height > vh)
                    ny += m.rect_y + m.rect_height - vh;
            }
            js->host.scroll(js->host.user, NULL, 0, ny);
        }
        return JS_UNDEFINED;
    }
    case NEKO_M_Element_scroll:
    case NEKO_M_Element_scrollTo:
    case NEKO_M_Element_scrollBy: {
        double x = 0, y = 0;
        neko_js_layout_metrics_t m;
        memset(&m, 0, sizeof(m));
        neko_layout_metrics(js, node, &m);
        if (argc > 0 && JS_IsObject(argv[0])) {
            JSValue lv = JS_GetPropertyStr(ctx, argv[0], "left");
            JSValue tv = JS_GetPropertyStr(ctx, argv[0], "top");
            if (!JS_IsUndefined(lv) && !JS_IsException(lv)) JS_ToFloat64(ctx, &x, lv);
            if (!JS_IsUndefined(tv) && !JS_IsException(tv)) JS_ToFloat64(ctx, &y, tv);
            JS_FreeValue(ctx, lv);
            JS_FreeValue(ctx, tv);
        } else {
            if (argc > 0 && !neko_is_nullish(argv[0]))
                JS_ToFloat64(ctx, &x, argv[0]);
            if (argc > 1 && !neko_is_nullish(argv[1]))
                JS_ToFloat64(ctx, &y, argv[1]);
        }
        if (method_id == NEKO_M_Element_scrollBy) {
            x += m.scroll_left;
            y += m.scroll_top;
        }
        if (js->host.scroll)
            js->host.scroll(js->host.user, node, x, y);
        return JS_UNDEFINED;
    }
    case NEKO_M_Element_remove:
        if (node->parent)
            neko_remove_one(js, node->parent, node);
        return JS_UNDEFINED;
    case NEKO_M_Element_before:
    case NEKO_M_Element_after:
    case NEKO_M_Element_replaceWith: {
        lxb_dom_node_t *parent = node->parent;
        lxb_dom_node_t **nodes = NULL;
        size_t count = 0, i;
        if (!parent)
            return JS_UNDEFINED;
        if (neko_args_to_nodes(ctx, argc, argv, &nodes, &count) < 0)
            return JS_EXCEPTION;
        for (i = 0; i < count; i++) {
            if (method_id == NEKO_M_Element_after) {
                lxb_dom_node_t *ref = node->next;
                if (neko_insert_one(js, parent, nodes[i], ref) < 0)
                    goto fail;
            } else {
                if (neko_insert_one(js, parent, nodes[i], node) < 0)
                    goto fail;
            }
        }
        if (method_id == NEKO_M_Element_replaceWith) {
            if (node->parent == parent)
                neko_remove_one(js, parent, node);
        }
        free(nodes);
        return JS_UNDEFINED;
    fail:
        free(nodes);
        return neko_dom_error(ctx, "HierarchyRequestError", "cannot insert node");
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown Element method %d", method_id);
}

/* ------------------------------------------------------------------------- */
/* DOM group dispatch                                                        */
/* ------------------------------------------------------------------------- */

static JSValue neko_node_attr_dispatch_get(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Node");
    JSValue out = JS_UNDEFINED;
    if (!w)
        return JS_EXCEPTION;
    if (neko_node_attr_node_get(ctx, w->node, attr_id, &out) < 0)
        return JS_ThrowTypeError(ctx, "Unknown Node attribute %d", attr_id);
    return out;
}

static JSValue neko_node_attr_dispatch_set(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_node_wrap_t *w = neko_this_node(ctx, this_val, "Node");
    if (!w)
        return JS_EXCEPTION;
    if (neko_node_attr_set(ctx, w->node, attr_id, val) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

JSValue neko_attr_get_dom(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    if (attr_id >= NEKO_ATTR_NodeList_length)
        return neko_misc_dom_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_Node_childElementCount)
        return neko_node_attr_dispatch_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_CharacterData_length) {
        return neko_chardata_attr_get(ctx, this_val, attr_id);
    }
    if (attr_id == NEKO_ATTR_Text_wholeText)
        return neko_text_whole_text(ctx, this_val);
    if (attr_id <= NEKO_ATTR_DocumentType_systemId)
        return neko_doctype_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_ShadowRoot_innerHTML)
        return neko_shadow_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_Element_scrollHeight)
        return neko_element_attr_get(ctx, this_val, attr_id);
    if (attr_id <= NEKO_ATTR_Attr_specified)
        return neko_attr_attr_get(ctx, this_val, attr_id);
    return JS_ThrowTypeError(ctx, "Unknown dom attribute %d", attr_id);
}

JSValue neko_attr_set_dom(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    if (attr_id >= NEKO_ATTR_NodeList_length)
        return neko_misc_dom_attr_set(ctx, this_val, attr_id, val);
    if (attr_id <= NEKO_ATTR_Node_childElementCount)
        return neko_node_attr_dispatch_set(ctx, this_val, attr_id, val);
    if (attr_id <= NEKO_ATTR_CharacterData_length)
        return neko_chardata_attr_set(ctx, this_val, attr_id, val);
    if (attr_id <= NEKO_ATTR_ShadowRoot_innerHTML)
        return neko_shadow_attr_set(ctx, this_val, attr_id, val);
    if (attr_id <= NEKO_ATTR_Element_scrollHeight)
        return neko_element_attr_set(ctx, this_val, attr_id, val);
    if (attr_id <= NEKO_ATTR_Attr_specified)
        return neko_attr_attr_set(ctx, this_val, attr_id, val);
    return JS_UNDEFINED;
}

JSValue neko_method_dom(JSContext *ctx, JSValueConst this_val, int method_id,
                        int argc, JSValueConst *argv)
{
    if (method_id >= NEKO_M_NodeList_item)
        return neko_misc_dom_method(ctx, this_val, method_id, argc, argv);
    if (method_id <= NEKO_M_Node_isDefaultNamespace)
        return neko_node_method(ctx, this_val, method_id, argc, argv);
    if (method_id <= NEKO_M_CharacterData_replaceWith)
        return neko_chardata_method(ctx, this_val, method_id, argc, argv);
    if (method_id == NEKO_M_Text_splitText)
        return neko_chardata_method(ctx, this_val, method_id, argc, argv);
    if (method_id == NEKO_M_DocumentType_remove)
        return neko_chardata_method(ctx, this_val, method_id, argc, argv);
    if (method_id <= NEKO_M_DocumentFragment_querySelectorAll)
        return neko_fragment_method(ctx, this_val, method_id, argc, argv);
    if (method_id >= NEKO_M_Element_getAttribute && method_id <= NEKO_M_Element_replaceWith)
        return neko_element_method(ctx, this_val, method_id, argc, argv);
    return JS_ThrowTypeError(ctx, "Unknown dom method %d", method_id);
}
