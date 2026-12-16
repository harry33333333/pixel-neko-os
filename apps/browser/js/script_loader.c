/* ==========================================================================
 * Neko Browse v3 - <script> loader and document.write fallback.
 * ==========================================================================
 * Semantics implemented (P0):
 *   - classic inline scripts and external scripts (fetched synchronously via
 *     host->fetch_sync) execute in document order while <script> nodes are
 *     walked after parsing;
 *   - <script type="module"> executes through the ES module loader (static
 *     and dynamic imports resolve against the document/script URL);
 *   - defer/async ordering is document order here; the renderer can execute
 *     individual script elements earlier via neko_js_execute_script_element()
 *     (used for async downloads);
 *   - document.write()/writeln() during script execution parses the HTML and
 *     inserts the fragment after the currently running script (or appends it
 *     to <body> when no script is running).
 * ==========================================================================
 */
#include "neko_js_internal.h"

static int neko_script_is_executed(neko_js_t *js, lxb_dom_node_t *node)
{
    int i;
    for (i = 0; i < js->executed_count; i++)
        if (js->executed_scripts[i] == node)
            return 1;
    return 0;
}

static void neko_script_mark_executed(neko_js_t *js, lxb_dom_node_t *node)
{
    if (neko_script_is_executed(js, node))
        return;
    if (js->executed_count >= js->executed_cap) {
        int cap = js->executed_cap ? js->executed_cap * 2 : 16;
        lxb_dom_node_t **p = (lxb_dom_node_t **)realloc(js->executed_scripts, (size_t)cap * sizeof(*p));
        if (!p)
            return;
        js->executed_scripts = p;
        js->executed_cap = cap;
    }
    js->executed_scripts[js->executed_count++] = node;
}

void neko_script_reset(neko_js_t *js)
{
    if (!js)
        return;
    free(js->executed_scripts);
    js->executed_scripts = NULL;
    js->executed_count = 0;
    js->executed_cap = 0;
    free(js->pending_scripts);
    js->pending_scripts = NULL;
    js->pending_script_count = 0;
    js->pending_script_pos = 0;
    js->write_cursor = NULL;
    js->current_script = NULL;
}

static int neko_script_type_is_js(const char *type, size_t len, int *is_module)
{
    char buf[64];
    size_t i;
    *is_module = 0;
    if (!type || len == 0)
        return 1;
    if (len >= sizeof(buf))
        return 0;
    for (i = 0; i < len; i++) {
        char c = type[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        buf[i] = c;
    }
    buf[len] = 0;
    /* strip parameters like "; charset=utf-8" */
    {
        char *semi = strchr(buf, ';');
        if (semi) *semi = 0;
    }
    {
        char *p = buf;
        while (*p == ' ' || *p == '\t') p++;
        if (strcmp(p, "module") == 0) {
            *is_module = 1;
            return 1;
        }
        if (strcmp(p, "text/javascript") == 0 || strcmp(p, "application/javascript") == 0 ||
            strcmp(p, "application/ecmascript") == 0 || strcmp(p, "text/ecmascript") == 0 ||
            strcmp(p, "text/jscript") == 0 || strcmp(p, "application/x-javascript") == 0 ||
            strcmp(p, "text/javascript1.0") == 0)
            return 1;
    }
    return 0;
}

/* fetch an external classic script (returns malloc'ed source, NUL-terminated) */
static char *neko_script_fetch_classic(neko_js_t *js, const char *url, size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (js->host.fetch_sync) {
        neko_js_http_request_t req;
        neko_js_http_response_t res;
        int r;
        memset(&req, 0, sizeof(req));
        memset(&res, 0, sizeof(res));
        req.request_id = js->next_request_id++;
        req.method = "GET";
        req.url = url;
        req.credentials = "same-origin";
        r = js->host.fetch_sync(js->host.user, &req, &res);
        if (r == 0 && !res.error && res.status >= 200 && res.status < 400 && res.body) {
            char *copy = neko_strndup(res.body, res.body_len);
            if (out_len)
                *out_len = res.body_len;
            if (js->host.fetch_free)
                js->host.fetch_free(js->host.user, res.free_handle);
            return copy;
        }
        if (js->host.fetch_free)
            js->host.fetch_free(js->host.user, res.free_handle);
    }
    if (js->host.module_fetch) {
        size_t len = 0;
        char *s = js->host.module_fetch(js->host.user, url, &len);
        if (s) {
            if (out_len)
                *out_len = len ? len : strlen(s);
            return s;
        }
    }
    return NULL;
}

static JSValue neko_script_eval_classic(neko_js_t *js, lxb_dom_node_t *script,
                                        const char *code, size_t len, const char *filename)
{
    lxb_dom_node_t *prev = js->current_script;
    int r;
    js->current_script = script;
    js->write_cursor = NULL;
    r = neko_eval_source(js, code, len, filename, 0, 0, NULL);
    js->current_script = prev;
    js->write_cursor = NULL;
    return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static JSValue neko_script_eval_module(neko_js_t *js, const char *code, size_t len,
                                       const char *url)
{
    lxb_dom_node_t *prev = js->current_script;
    int r;
    js->current_script = NULL;
    r = neko_eval_source(js, code, len, url, 1, 0, NULL);
    js->current_script = prev;
    return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

int neko_script_run_element(neko_js_t *js, lxb_dom_node_t *script)
{
    JSContext *ctx;
    size_t tl = 0, sl = 0;
    const char *type, *src;
    int is_module = 0;
    if (!js || !script || script->type != LXB_DOM_NODE_TYPE_ELEMENT)
        return -1;
    if (!neko_tag_is(script, "script"))
        return -1;
    if (neko_script_is_executed(js, script))
        return 0;
    if (!js->scripts_enabled) {
        neko_script_mark_executed(js, script);
        return 0;
    }
    ctx = js->ctx;
    /* We support ES modules, so skip legacy <script nomodule> fallback bundles. */
    if (lxb_dom_element_has_attribute(lxb_dom_interface_element(script),
                                      (const lxb_char_t *)"nomodule", 8)) {
        neko_script_mark_executed(js, script);
        return 0;
    }
    type = neko_dom_attr(script, "type", &tl);
    if (!neko_script_type_is_js(type, tl, &is_module)) {
        neko_script_mark_executed(js, script);
        return 0;
    }
    src = neko_dom_attr(script, "src", &sl);
    if (src && sl > 0) {
        char *url_raw = neko_strndup(src, sl);
        char *resolved = neko_url_resolve(js, js->url, url_raw ? url_raw : "");
        free(url_raw);
        neko_script_mark_executed(js, script);
        if (!resolved)
            return -1;
        if (is_module) {
            int r = neko_module_load_entry(js, resolved);
            free(resolved);
            return r < 0 ? -1 : 0;
        } else {
            size_t len = 0;
            char *code = neko_script_fetch_classic(js, resolved, &len);
            int r;
            if (!code) {
                neko_set_error(js, "Failed to load script '%s'", resolved);
                neko_script_mark_executed(js, script);
                free(resolved);
                return -1;
            }
            neko_script_mark_executed(js, script);
            r = neko_eval_source(js, code, len, resolved, 0, 0, NULL);
            free(code);
            free(resolved);
            return r < 0 ? -1 : 0;
        }
    }
    /* inline script */
    neko_script_mark_executed(js, script);
    {
        JSValue text = neko_node_get_text_content(ctx, script);
        size_t len = 0;
        const char *code;
        int r = 0;
        code = JS_ToCStringLen(ctx, &len, text);
        if (code) {
            char *copy = neko_strndup(code, len);
            JS_FreeCString(ctx, code);
            if (copy) {
                if (is_module) {
                    char *url = neko_strdup(js->url ? js->url : "about:blank");
                    r = neko_eval_source(js, copy, len, url, 1, 0, NULL) < 0 ? -1 : 0;
                    free(url);
                } else {
                    r = neko_eval_source(js, copy, len, js->url ? js->url : "<inline>", 0, 0, NULL) < 0 ? -1 : 0;
                }
                free(copy);
            }
        }
        JS_FreeValue(ctx, text);
        return r;
    }
}

static void neko_script_collect(lxb_dom_node_t *root, lxb_dom_node_t ***out, int *count, int *cap)
{
    lxb_dom_node_t *child;
    for (child = root->first_child; child; child = child->next) {
        if (child->type == LXB_DOM_NODE_TYPE_ELEMENT && neko_tag_is(child, "script")) {
            if (*count >= *cap) {
                int nc = *cap ? *cap * 2 : 16;
                lxb_dom_node_t **p = (lxb_dom_node_t **)realloc(*out, (size_t)nc * sizeof(*p));
                if (!p)
                    return;
                *out = p;
                *cap = nc;
            }
            (*out)[(*count)++] = child;
        }
        /* do not descend into template contents (not children) */
        neko_script_collect(child, out, count, cap);
    }
}

int neko_script_run_all(neko_js_t *js)
{
    lxb_dom_node_t **scripts = NULL;
    int count = 0, cap = 0, i, executed = 0, failed = 0;
    if (!js || !js->doc)
        return 0;
    if (!js->scripts_enabled)
        return 0;
    neko_script_collect(lxb_dom_interface_node(js->doc), &scripts, &count, &cap);
    for (i = 0; i < count; i++) {
        if (neko_script_is_executed(js, scripts[i]))
            continue;
        if (neko_script_run_element(js, scripts[i]) < 0)
            failed = 1;
        else
            executed++;
        /* A script may have removed later <script> nodes from the document. */
        if (scripts[i] && scripts[i]->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            /* keep going: Lexbor does not free removed nodes, so pointers stay valid */
        }
    }
    free(scripts);
    return failed ? -1 : executed;
}

int neko_js_run_document_scripts(neko_js_t *js)
{
    return neko_script_run_all(js);
}

int neko_js_begin_document_scripts(neko_js_t *js)
{
    int cap = 0;
    if (!js || !js->doc || !js->scripts_enabled)
        return 0;
    free(js->pending_scripts);
    js->pending_scripts = NULL;
    js->pending_script_count = 0;
    js->pending_script_pos = 0;
    neko_script_collect(lxb_dom_interface_node(js->doc), &js->pending_scripts,
                        &js->pending_script_count, &cap);
    return js->pending_script_count;
}

int neko_js_step_document_scripts(neko_js_t *js)
{
    if (!js || !js->scripts_enabled || !js->pending_scripts)
        return 0;
    while (js->pending_script_pos < js->pending_script_count) {
        lxb_dom_node_t *sc = js->pending_scripts[js->pending_script_pos++];
        if (!sc || neko_script_is_executed(js, sc))
            continue;
        int r = neko_script_run_element(js, sc);
        if (js->pending_script_pos >= js->pending_script_count) {
            free(js->pending_scripts);
            js->pending_scripts = NULL;
            js->pending_script_count = 0;
            js->pending_script_pos = 0;
            return r < 0 ? -1 : 0;
        }
        return r < 0 ? -1 : 1;
    }
    free(js->pending_scripts);
    js->pending_scripts = NULL;
    js->pending_script_count = 0;
    js->pending_script_pos = 0;
    return 0;
}

void neko_js_cancel_document_scripts(neko_js_t *js)
{
    if (!js)
        return;
    free(js->pending_scripts);
    js->pending_scripts = NULL;
    js->pending_script_count = 0;
    js->pending_script_pos = 0;
}

int neko_js_execute_script_element(neko_js_t *js, struct lxb_dom_node *script)
{
    return neko_script_run_element(js, script);
}

void neko_document_write_text(neko_js_t *js, const char *text, size_t len)
{
    lxb_dom_node_t *parent = NULL;
    lxb_dom_node_t *ref = NULL;
    lxb_dom_node_t *frag, *child;
    int inserted_after_script = 0;
    if (!js || !js->doc)
        return;
    if (!js->scripts_enabled)
        return;
    if (js->current_script && js->current_script->parent) {
        parent = js->current_script->parent;
        if (js->write_cursor && js->write_cursor->parent == parent)
            ref = js->write_cursor->next;
        else
            ref = js->current_script->next;
        inserted_after_script = 1;
    } else {
        parent = js->doc->body ? lxb_dom_interface_node(js->doc->body) : NULL;
        if (!parent)
            parent = js->doc->dom_document.element ? lxb_dom_interface_node(js->doc->dom_document.element) : NULL;
        if (!parent)
            return;
        ref = NULL;
    }
    frag = neko_parse_fragment(js, parent, text ? text : "", len);
    if (!frag)
        return;
    if (frag->type == LXB_DOM_NODE_TYPE_TEXT) {
        /* parse_fragment normally returns a fragment; be defensive */
        if (ref)
            lxb_dom_node_insert_before(ref, frag);
        else
            lxb_dom_node_insert_child(parent, frag);
        if (inserted_after_script)
            js->write_cursor = frag;
        return;
    }
    {
        lxb_dom_node_t *last = NULL;
        while ((child = frag->first_child) != NULL) {
            lxb_dom_node_remove(child);
            if (ref)
                lxb_dom_node_insert_before(ref, child);
            else
                lxb_dom_node_insert_child(parent, child);
            last = child;
        }
        lxb_dom_node_destroy(frag);
        if (inserted_after_script && last)
            js->write_cursor = last;
    }
    neko_mutation_notify(js, parent, 0, NULL, NULL);
}

void neko_js_document_write(neko_js_t *js, const char *text, size_t len)
{
    neko_document_write_text(js, text, len);
}
