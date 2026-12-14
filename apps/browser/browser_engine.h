/* ==========================================================================
 * Neko Browse v2 - HTML/CSS rendering engine public API
 * ==========================================================================
 *
 * The engine is freestanding C11: it only uses malloc/calloc/realloc/free,
 * mem and str helpers and snprintf-free integer logic.  It does not call any
 * pxe/gfx function; rendering writes 0x00RRGGBB pixels directly into a
 * caller-provided RGB32 surface (the same layout as PXE_CANVAS_RGB32).
 *
 * Typical browser integration (see also engine/README.md):
 *
 *   1. doc = bengine_parse(html, len, "https://example.com/page");
 *   2. bengine_set_cjk_font((const void*)0x00006F0000000000ULL);  // once
 *      (and optionally bengine_set_font_data(ttf_bytes, ttf_len))
 *   3. collect stylesheet URLs:
 *        b_url_t css[16]; n = bengine_collect_stylesheets(doc, css, 16);
 *      fetch each one, then call:
 *        bengine_add_stylesheet(doc, css_text, css_url);
 *   4. collect images (after CSS is added, includes background-image):
 *        b_url_t imgs[64]; n = bengine_collect_images(doc, imgs, 64);
 *      for each URL either fetch bytes and call
 *        bengine_set_image(doc, img.url, bytes, len);
 *      or, for data: URIs, call bengine_set_image(doc, img.url, NULL, 0).
 *   5. bengine_layout(doc, viewport_w, viewport_h);  // styles + layout
 *      content_h = bengine_content_height(doc);
 *   6. bengine_render(doc, (uint32_t*)surf.pixels, surf.stride,
 *                     surf.width, surf.height, scroll_y);
 *   7. Mouse click: bengine_mouse_down(doc, x, y, scroll_y, &hit).
 *      If hit.submit -> bengine_form_submit(doc, hit.form, hit.submitter, &sub)
 *      and navigate to sub.url (GET) or submit sub.data to sub.action (POST).
 *      If hit.link  -> navigate to hit.href.
 *   8. Keyboard: map keys to BENGINE_KEY_* and call bengine_key_input().
 *      If the result has BENGINE_INPUT_SUBMIT, submit the focused control's
 *      form using bengine_pending_submitter(doc).
 *   9. After JavaScript changed the DOM / inline styles, call bengine_layout()
 *      again (or bengine_invalidate_layout + layout) before rendering.
 *  10. bengine_free(doc) when the page is replaced.
 *
 * Memory: strings returned by bengine_get_inner_html / get_text_content /
 * get_outer_html / get_style_property are malloc'ed; free them with
 * bengine_free_string().  bengine_form_submit allocates out->data; free with
 * bengine_submit_free().
 */
#ifndef BROWSER_ENGINE_H
#define BROWSER_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#define BENGINE_URL_MAX 512
#define BENGINE_MAX_STYLESHEETS 32
#define BENGINE_MAX_IMAGES 128
#define BENGINE_MAX_SCRIPTS 32

typedef struct bnode bnode_t;
typedef struct bengine_doc bengine_doc_t;

/* A fixed-size URL slot used by the collection helpers. */
typedef struct b_url {
    char url[BENGINE_URL_MAX];
} b_url_t;

/* Keyboard events accepted by bengine_key_input().  Text input uses
 * BENGINE_KEY_CHAR with utf8 text (may be multi-byte / several codepoints). */
typedef enum {
    BENGINE_KEY_CHAR = 0,
    BENGINE_KEY_BACKSPACE,
    BENGINE_KEY_DELETE,
    BENGINE_KEY_LEFT,
    BENGINE_KEY_RIGHT,
    BENGINE_KEY_UP,
    BENGINE_KEY_DOWN,
    BENGINE_KEY_HOME,
    BENGINE_KEY_END,
    BENGINE_KEY_ENTER,
    BENGINE_KEY_TAB,
    BENGINE_KEY_ESC,
    BENGINE_KEY_SPACE
} bengine_key_t;

#define BENGINE_INPUT_HANDLED 1  /* key consumed by the focused control */
#define BENGINE_INPUT_CHANGED 2  /* control value/caret changed (redraw) */
#define BENGINE_INPUT_SUBMIT  4  /* implicit form submit requested (Enter) */

/* Mouse results / return flags for bengine_mouse_down(). */
#define BENGINE_MOUSE_HIT     1
#define BENGINE_MOUSE_CHANGED 2
#define BENGINE_MOUSE_SUBMIT  4
#define BENGINE_MOUSE_LINK    8

/* Form control kinds (hit-result control_type and bengine_control_type). */
enum {
    BENGINE_CTRL_NONE = 0,
    BENGINE_CTRL_TEXT,
    BENGINE_CTRL_PASSWORD,
    BENGINE_CTRL_SEARCH,
    BENGINE_CTRL_CHECKBOX,
    BENGINE_CTRL_RADIO,
    BENGINE_CTRL_SUBMIT,
    BENGINE_CTRL_RESET,
    BENGINE_CTRL_BUTTON,
    BENGINE_CTRL_HIDDEN,
    BENGINE_CTRL_IMAGE,
    BENGINE_CTRL_TEXTAREA,
    BENGINE_CTRL_SELECT,
    BENGINE_CTRL_BUTTON_ELEM,
    BENGINE_CTRL_OTHER_INPUT
};

typedef struct bhit_result {
    bnode_t* target;               /* deepest element under the pointer */
    bnode_t* link;                 /* nearest <a href> ancestor, or NULL */
    char href[BENGINE_URL_MAX];    /* resolved absolute link URL when link != NULL */
    bnode_t* control;              /* form control under the pointer, or NULL */
    int control_type;              /* BENGINE_CTRL_* */
    bnode_t* form;                 /* owning <form> of control/submitter, or NULL */
    bnode_t* submitter;            /* submit button activated, or NULL */
    int submit;                    /* 1 when a form submission should be performed */
    int changed;                   /* 1 when control state changed (needs redraw) */
} bhit_result_t;

/* Result of bengine_form_submit().  For GET requests, out->url already
 * contains the query string appended to the action; out->data holds the same
 * query string without '?'.  For POST requests, out->url == out->action and
 * out->data is the request body.  The body/query is URL-encoded
 * (application/x-www-form-urlencoded). */
typedef struct bengine_submit {
    char method[8];                  /* "GET" or "POST" */
    char action[BENGINE_URL_MAX];    /* resolved action URL without query */
    char url[BENGINE_URL_MAX];       /* final navigation URL (GET: with ?query) */
    char* data;                      /* malloc'ed urlencoded data (free via bengine_submit_free) */
    size_t data_len;
    char content_type[64];           /* "application/x-www-form-urlencoded" */
} bengine_submit_t;

/* ---------------------------------------------------------------------- */
/* Document lifetime                                                       */
/* ---------------------------------------------------------------------- */

/* Parse HTML (tolerant of malformed input, entities, UTF-8, script/style raw
 * text) into a new document.  base_url is used to resolve relative links,
 * stylesheets, images and form actions.  Returns NULL on out-of-memory. */
bengine_doc_t* bengine_parse(const char* html, size_t len, const char* base_url);
void           bengine_free(bengine_doc_t* doc);

const char* bengine_title(const bengine_doc_t* doc);     /* never NULL */
const char* bengine_base_url(const bengine_doc_t* doc);  /* never NULL */
void        bengine_invalidate_layout(bengine_doc_t* doc);

/* ---------------------------------------------------------------------- */
/* Subresources                                                            */
/* ---------------------------------------------------------------------- */

/* Absolute URLs of <link rel="stylesheet" href="..."> in document order.
 * Returns the number written (up to max). */
int bengine_collect_stylesheets(bengine_doc_t* doc, b_url_t* out, int max);

/* Register a fetched CSS stylesheet.  css_base_url resolves relative url()
 * references inside the sheet (pass the stylesheet URL or the page URL).
 * Sheets are applied in registration order before <style> blocks.  Returns 0. */
int bengine_add_stylesheet(bengine_doc_t* doc, const char* css, const char* css_base_url);

/* Absolute URLs of images referenced by <img src> and computed CSS
 * background-image (call after stylesheets are added).  Returns count. */
int bengine_collect_images(bengine_doc_t* doc, b_url_t* out, int max);

/* Store fetched image bytes for an absolute URL (or pass data == NULL with a
 * "data:" URI to decode inline data).  Marks the layout as needing refresh;
 * call bengine_layout() again before rendering.  Returns 1 on success. */
int bengine_set_image(bengine_doc_t* doc, const char* url, const void* data, size_t len);

/* Absolute URLs of external <script src="..."> in document order. */
int bengine_collect_scripts(bengine_doc_t* doc, b_url_t* out, int max);

/* Optional font configuration (global, applies to all documents): TrueType
 * font bytes (requires compiling font.c with -DBENGINE_USE_STBTRUETYPE), and
 * the kernel shared CJK bitmap table pointer (0x00006F0000000000 in Ring 3).
 * Both return 1 on success. */
int bengine_set_font_data(const void* data, size_t len);
int bengine_set_cjk_font(const void* nkft_table);

/* ---------------------------------------------------------------------- */
/* Layout and painting                                                     */
/* ---------------------------------------------------------------------- */

/* Compute styles and layout for a viewport of viewport_w x viewport_h CSS
 * pixels.  Call after parse / CSS / images / DOM changes.  Returns the content
 * height in pixels (>= viewport_h is NOT forced; actual document height). */
int bengine_layout(bengine_doc_t* doc, int viewport_w, int viewport_h);
int bengine_content_height(const bengine_doc_t* doc);

/* Render the current layout into an RGB32 buffer (0x00RRGGBB per pixel,
 * stride in pixels).  Fills the whole viewport with the page background
 * first (white, or the <html>/<body> background color) then paints with
 * scroll_y as vertical scroll offset.  Fixed-position elements ignore
 * scroll_y.  Clip is the viewport. */
void bengine_render(bengine_doc_t* doc, uint32_t* pixels, int stride, int width, int height, int scroll_y);

/* Vertical document position of an element with id/name == anchor, or -1. */
int bengine_anchor_y(bengine_doc_t* doc, const char* anchor);

/* Resolve a possibly relative URL against base into out (cap bytes).
 * Returns 0 on success, -1 if it does not fit. */
int bengine_resolve_url(const char* base, const char* ref, char* out, size_t cap);

/* ---------------------------------------------------------------------- */
/* Pointer / keyboard / forms                                              */
/* ---------------------------------------------------------------------- */

/* Pure geometry hit test (screen coordinates; scroll_y = current scroll).
 * Fills *out (may be NULL) and returns 1 when a box/link/control was hit. */
int bengine_hit_test(bengine_doc_t* doc, int x, int y, int scroll_y, bhit_result_t* out);

/* Full mouse-press handling: hit test + focus the control / place the caret /
 * toggle checkbox or radio / cycle <select> / arm submit buttons.  Fills *out.
 * Returns a bitmask of BENGINE_MOUSE_* flags.  Does NOT navigate: the caller
 * should act on out.href (link click) and out.submit (call bengine_form_submit). */
int bengine_mouse_down(bengine_doc_t* doc, int x, int y, int scroll_y, bhit_result_t* out);

/* Feed a key to the focused form control.  Returns BENGINE_INPUT_* flags.
 * On BENGINE_INPUT_SUBMIT the caller should submit the form using
 * bengine_pending_submitter(doc) as the submitter (may be NULL). */
int bengine_key_input(bengine_doc_t* doc, int key, const char* utf8_text, int ctrl, int shift);

/* Focused control management. */
bnode_t* bengine_focused_node(bengine_doc_t* doc);
int      bengine_focus_node(bengine_doc_t* doc, bnode_t* node);
void     bengine_blur(bengine_doc_t* doc);
/* Submitter armed by the last Enter / click activation (may be NULL). */
bnode_t* bengine_pending_submitter(bengine_doc_t* doc);

/* Build a form submission from a <form> and optional submit button.
 * form may be NULL when submitter belongs to a form.  Returns 0 on success
 * (out->data must be freed with bengine_submit_free) or -1. */
int  bengine_form_submit(bengine_doc_t* doc, bnode_t* form, bnode_t* submitter, bengine_submit_t* out);
void bengine_submit_free(bengine_submit_t* out);
bnode_t* bengine_owner_form(bnode_t* node);
bnode_t* bengine_default_submitter(bengine_doc_t* doc, bnode_t* form);
int      bengine_form_reset(bengine_doc_t* doc, bnode_t* form);

/* ---------------------------------------------------------------------- */
/* DOM access (used by JavaScript bindings and the browser UI)             */
/* ---------------------------------------------------------------------- */

/* The document node (a BNODE_DOCUMENT root); pass it to query functions to
 * search the whole document. */
bnode_t* bengine_document_node(bengine_doc_t* doc);
bnode_t* bengine_html_node(bengine_doc_t* doc);
bnode_t* bengine_head_node(bengine_doc_t* doc);
bnode_t* bengine_body_node(bengine_doc_t* doc);

bnode_t* bengine_get_element_by_id(bnode_t* root_or_doc, const char* id);
/* Query descendants of root (for a document node: all elements).  Returns the
 * first matching element (NULL when none or selector unsupported). */
bnode_t* bengine_query_selector(bnode_t* root, const char* selector);
/* Collect matching elements in document order into out; returns count. */
int      bengine_query_selector_all(bnode_t* root, const char* selector, bnode_t** out, int max);
int      bengine_matches(bnode_t* node, const char* selector);

bnode_t* bengine_create_element(bengine_doc_t* doc, const char* tag);
bnode_t* bengine_create_text_node(bengine_doc_t* doc, const char* text);
const char* bengine_tag_name(const bnode_t* node);
int      bengine_node_type(const bnode_t* node);   /* 0 doc, 1 element, 2 text */
bnode_t* bengine_parent_node(const bnode_t* node);
bnode_t* bengine_first_child(const bnode_t* node);
bnode_t* bengine_last_child(const bnode_t* node);
bnode_t* bengine_next_sibling(const bnode_t* node);
bnode_t* bengine_prev_sibling(const bnode_t* node);
void     bengine_append_child(bnode_t* parent, bnode_t* child);
void     bengine_insert_before(bnode_t* parent, bnode_t* child, bnode_t* ref_child);
void     bengine_remove_child(bnode_t* parent, bnode_t* child);
void     bengine_remove_node(bnode_t* node);       /* detach + free subtree */

const char* bengine_get_attr(const bnode_t* node, const char* name);
void        bengine_set_attr(bnode_t* node, const char* name, const char* value);
void        bengine_remove_attr(bnode_t* node, const char* name);
int         bengine_has_attr(const bnode_t* node, const char* name);

/* Caller frees returned strings with bengine_free_string(). */
char* bengine_get_inner_html(const bnode_t* node);
char* bengine_get_outer_html(const bnode_t* node);
char* bengine_get_text_content(const bnode_t* node);
void  bengine_free_string(char* s);
void  bengine_set_inner_html(bnode_t* node, const char* html);
void  bengine_set_text_content(bnode_t* node, const char* text);

/* classList helpers.  bengine_toggle_class: force < 0 toggles, 0 removes,
 * 1 adds; returns the resulting membership. */
int  bengine_has_class(const bnode_t* node, const char* cls);
void bengine_add_class(bnode_t* node, const char* cls);
void bengine_remove_class(bnode_t* node, const char* cls);
int  bengine_toggle_class(bnode_t* node, const char* cls, int force);

/* Inline style manipulation.  set_style_property replaces/creates one CSS
 * property in the style="" attribute (empty value removes it).  Getting a
 * property returns a malloc'ed computed value representation or NULL. */
void  bengine_set_style_property(bnode_t* node, const char* prop, const char* value);
char* bengine_get_style_property(const bnode_t* node, const char* prop);
void  bengine_set_style_text(bnode_t* node, const char* css);

/* Form control values (also works for non-control nodes: returns ""/0). */
const char* bengine_get_value(bnode_t* node);           /* never NULL */
int         bengine_set_value(bnode_t* node, const char* value); /* returns 1 if changed */
int         bengine_get_checked(bnode_t* node);
void        bengine_set_checked(bnode_t* node, int checked);
int         bengine_is_control(const bnode_t* node);
int         bengine_control_type(const bnode_t* node);  /* BENGINE_CTRL_* */

#endif /* BROWSER_ENGINE_H */
