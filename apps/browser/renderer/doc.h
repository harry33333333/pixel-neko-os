/* Phase C document layer: Lexbor HTML parsing + charset detection + DOM hooks.
 *
 * Lexbor's DOM is the single source of truth. This module owns:
 *   - streaming/chunked HTML parsing (lxb_html_parser chunk API)
 *   - charset detection: HTTP Content-Type -> BOM -> <meta> pre-scan (1024
 *     bytes) -> UTF-8, with a locale fallback (zh-CN: GB18030) when the
 *     bytes are not valid UTF-8
 *   - the scripting flag (on/off) and parser script/style callbacks
 *   - node mutation hooks (insert/remove/destroy/set_value) that notify the
 *     renderer mirror
 *   - document lifecycle notifications (readystatechange, DOMContentLoaded,
 *     load)
 *   - template content fragments, fragment parsing and document.write
 *     style insertion helpers
 *
 * All strings are UTF-8. The header is C so it can be used from doc.c and
 * from C++ (lh_builder.cpp, renderer.cpp).
 */
#ifndef NEKO_DOC_H
#define NEKO_DOC_H

#include <stddef.h>
#include <stdint.h>

#include "lexbor/html/html.h"
#include "lexbor/dom/interfaces/node.h"
#include "lexbor/dom/interfaces/document.h"
#include "lexbor/dom/interfaces/element.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct neko_doc neko_doc;

/* DOM mutation hook kinds passed to on_mutated. */
enum {
    NEKO_DOM_INSERT    = 1,
    NEKO_DOM_REMOVE    = 2,
    NEKO_DOM_DESTROY   = 3,
    NEKO_DOM_SET_VALUE = 4
};

/* Charset source, reported for debugging/tests. */
enum {
    NEKO_ENC_SOURCE_DEFAULT = 0,
    NEKO_ENC_SOURCE_HEADER  = 1,
    NEKO_ENC_SOURCE_BOM     = 2,
    NEKO_ENC_SOURCE_META    = 3,
    NEKO_ENC_SOURCE_FALLBACK = 4
};

typedef struct neko_doc_cbs {
    void *user;
    /* ready state changed: state is neko_ready_state (0 loading, 1 interactive, 2 complete). */
    void (*on_ready_state)(void *user, int state);
    void (*on_dom_content_loaded)(void *user);
    void (*on_load)(void *user);
    /* document.title changed (Lexbor <title> text). */
    void (*on_title)(void *user, const char *title);
    /* DOM mutation (only after hooks are enabled; see neko_doc_set_hooks). */
    void (*on_mutated)(void *user, lxb_dom_node_t *node, int kind);
    /* Script element closed by the parser. The JS layer can execute it here. */
    void (*on_script)(void *user, lxb_dom_node_t *script);
    /* <style> element closed by the parser (informational). */
    void (*on_style)(void *user, lxb_dom_node_t *style);
    /* Console/parser diagnostic. */
    void (*on_console)(void *user, int level, const char *message);
} neko_doc_cbs;

/* Create an empty document wrapper. cbs may be NULL. */
neko_doc *neko_doc_create(const neko_doc_cbs *cbs);
void      neko_doc_destroy(neko_doc *doc);

/* Set/replace callbacks and the scripting flag. Must be called before the
 * first neko_doc_begin()/neko_doc_load(); changing scripting afterwards only
 * affects the next load. */
void neko_doc_set_cbs(neko_doc *doc, const neko_doc_cbs *cbs);
void neko_doc_set_scripting(neko_doc *doc, int enabled);
int  neko_doc_scripting(const neko_doc *doc);

/* Enable/disable DOM mutation hooks (also called implicitly by load_end).
 * While suppressed (during initial parsing) on_mutated is not invoked. */
void neko_doc_set_hooks(neko_doc *doc, int enabled);
void neko_doc_suppress_hooks(neko_doc *doc, int suppress);

/* Single-shot load. content_type is the HTTP Content-Type header value or
 * NULL. fallback_encoding is tried when no charset is declared and the bytes
 * are not valid UTF-8 (the renderer passes "gb18030" for zh-CN locales).
 * A BOM / meta charset is honoured. Returns 0 on success. After the parse
 * the readyState is "interactive" and DOMContentLoaded has been delivered;
 * the caller decides when resources are done and calls neko_doc_mark_complete(). */
int neko_doc_load(neko_doc *doc, const uint8_t *bytes, size_t len,
                  const char *content_type, const char *fallback_encoding);

/* Streaming load. begin() starts a new document; feed() may be called any
 * number of times (charset sniffing happens incrementally); end() finishes
 * parsing. Returns 0 on success. */
int neko_doc_begin(neko_doc *doc, const char *content_type, const char *fallback_encoding);
int neko_doc_feed(neko_doc *doc, const uint8_t *bytes, size_t len);
int neko_doc_end(neko_doc *doc);

/* Fire readyState "complete" + window load (call once subresources loaded). */
void neko_doc_mark_complete(neko_doc *doc);

/* Accessors. Valid until the next load or destroy. */
lxb_html_document_t *neko_doc_html(neko_doc *doc);
lxb_dom_document_t  *neko_doc_dom(neko_doc *doc);
const char          *neko_doc_encoding(neko_doc *doc);
const char          *neko_doc_encoding_source(neko_doc *doc);
int                  neko_doc_ready_state(neko_doc *doc);
size_t               neko_doc_title(neko_doc *doc, char *buf, size_t cap);
const char          *neko_doc_error(neko_doc *doc);
int                  neko_doc_was_meta_reloaded(neko_doc *doc);
/* Set by the parser callback when a <meta http-equiv=refresh> was seen. */
const char          *neko_doc_meta_refresh_url(neko_doc *doc);
int                  neko_doc_meta_refresh_delay(neko_doc *doc);

/* Charset helpers exposed for unit tests / other modules. */
/* Sniff charset from a Content-Type value ("text/html; charset=gbk").
 * Returns 1 and fills normalized Lexbor encoding name when found. */
int neko_charset_from_content_type(const char *content_type, char *out, size_t cap);
/* Pre-scan the first `len` bytes for <meta charset> / <meta http-equiv>.
 * Returns 1 when a usable encoding label was found. */
int neko_charset_prescan_meta(const uint8_t *bytes, size_t len, char *out, size_t cap);
/* True when bytes are valid UTF-8. */
int neko_utf8_valid(const uint8_t *bytes, size_t len);
/* Resolve an encoding label (WHATWG rules: utf-16 -> utf-8, x-user-defined ->
 * windows-1252, gb2312 -> gbk ...). Returns 1 on success and fills the
 * normalized name. */
int neko_charset_normalize(const char *label, char *out, size_t cap);

/* Fragment parsing for JS innerHTML / document.write. Parses UTF-8 `html`
 * in the context of `context` (e.g. body/div/table/tbody/tr/select) and
 * inserts the resulting nodes before `before` (or appends when NULL) under
 * `parent`. The nodes are adopted by the main document. Returns 0 on success.
 * Caller must have suppressed/synced mirror hooks as appropriate. */
int neko_doc_insert_html(neko_doc *doc, lxb_dom_node_t *parent, lxb_dom_node_t *before,
                         lxb_dom_element_t *context, const char *html, size_t len);
/* Serialize the children of `node` to HTML (innerHTML); *out is malloc()ed. */
char *neko_doc_inner_html(lxb_dom_node_t *node, size_t *out_len);
/* Serialize `node` and its subtree (outerHTML markup); *out_len optional. */
char *neko_doc_outer_html(lxb_dom_node_t *node, size_t *out_len);

/* Install the node_cb hooks on a document (used by neko_doc_begin and by
 * fragment parsers). */
void neko_doc_install_dom_hooks(neko_doc *doc);

#ifdef __cplusplus
}
#endif

#endif /* NEKO_DOC_H */
