/* Neko Browse v3 renderer public API (Phase C + D).
 *
 * One neko_renderer renders one document. It owns a Lexbor DOM (the single
 * source of truth), a litehtml rendering mirror, a display list and the
 * services needed to paint it (fonts, images, SVG). It is NOT thread safe:
 * use one renderer from one thread at a time. The UI shell adapter
 * (renderer/tab_thread.c) runs each renderer on its own tab thread and talks
 * to the shell through the queues from ui/shell_ipc.h.
 *
 * Coordinates in this API are CSS pixels relative to the viewport (client
 * coordinates) unless a function says "document". Device pixels are used
 * only for the pixel buffer passed to neko_renderer_render_into().
 */
#ifndef NEKO_RENDERER_H
#define NEKO_RENDERER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct lxb_dom_node;
struct lxb_dom_document;

typedef struct neko_renderer neko_renderer;

/* ------------------------------------------------------------------ */
/* Resource loading                                                    */
/* ------------------------------------------------------------------ */

/* Resource types. These numbers intentionally match BNET_RT_* in
 * ui/shell_ipc.h so the shell adapter can forward them unchanged. */
enum {
    NEKO_RES_DOCUMENT   = 0,
    NEKO_RES_STYLESHEET = 1,
    NEKO_RES_SCRIPT     = 2,
    NEKO_RES_IMAGE      = 3,
    NEKO_RES_FONT       = 4,
    NEKO_RES_XHR        = 5,
    NEKO_RES_OTHER      = 6
};

/* Result of one synchronous resource fetch. `data` only has to stay valid
 * until the callback returns; the renderer copies what it needs. If
 * `release` is non-NULL the renderer calls it with `self` after copying. */
typedef struct neko_resource_response {
    const uint8_t *data;
    size_t         len;
    char           final_url[1024];
    char           mime[96];
    int            status;   /* HTTP status, 0 when unknown */
    int            error;    /* 0 = ok, nonzero = failed */
    void         (*release)(const struct neko_resource_response *self);
    void          *ctx;
} neko_resource_response;

/* Load one subresource synchronously. URL is absolute (already resolved by
 * the renderer, e.g. https://... or file:///...). Return 0 on success and
 * fill *out; any other value is treated as a load failure. The renderer
 * calls this for stylesheets, images, @font-face fonts and @import'ed CSS.
 * Documents themselves are fed by the browser via neko_renderer_load_*(). */
typedef int (*neko_resource_fn)(void *user, int type, const char *url,
                               const char *referrer, neko_resource_response *out);

/* Read a local file (fonts.ini, font files). Returns 0 on success. The
 * returned buffer must stay valid until release(cookie) is called; set
 * release to NULL when the buffer is static. */
typedef int (*neko_read_file_fn)(void *user, const char *path,
                                 const uint8_t **data, size_t *len,
                                 void **cookie, void (**release)(void *));

typedef struct neko_console_message {
    int         level;     /* 0 log, 1 info, 2 warn, 3 error, 4 debug */
    const char *text;
    const char *source;    /* URL or NULL */
    int         line;
} neko_console_message;
typedef void (*neko_console_fn)(void *user, const neko_console_message *msg);

typedef enum {
    NEKO_READY_LOADING     = 0,
    NEKO_READY_INTERACTIVE = 1,
    NEKO_READY_COMPLETE    = 2
} neko_ready_state;

/* Lifecycle hook. `event` is one of "readystatechange" (state describes the
 * new readyState), "DOMContentLoaded", "load" or "title". */
typedef void (*neko_lifecycle_fn)(void *user, const char *event, int state);

/* A navigation request produced by the page (link click, meta refresh, form
 * submit, target=_blank). For a GET form the query string is already part of
 * `url`; for a POST form `body`/`body_len`/`content_type` are set. Pointers
 * are only valid during the callback. */
typedef struct neko_navigation {
    int         kind;        /* 0 link, 1 meta refresh, 2 form submit, 3 window.open */
    const char *url;
    const char *method;      /* "get" / "post" */
    const char *enctype;
    const char *target;
    const char *body;
    size_t      body_len;
    int         new_window;
} neko_navigation;
typedef void (*neko_navigation_fn)(void *user, const neko_navigation *nav);

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */
typedef struct neko_renderer_config {
    int         width;             /* viewport width in CSS px (default 980) */
    int         height;            /* viewport height in CSS px (default 660) */
    float       device_scale;      /* device pixels per CSS px (default 1.0) */
    int         scripting_enabled; /* <noscript> / scripting flag (default 1) */
    int         images_enabled;    /* 0 skips image loads, shows alt/boxes (default 1) */

    const char *url;               /* document URL, may be NULL */
    const char *locale;            /* e.g. "zh-CN" (default "zh-CN") */
    const char *user_agent;
    const char *prefers_color_scheme; /* "light" (default) or "dark" */

    /* Font configuration. fonts_ini (INI with [fonts] family=file,file /
     * [aliases] css-name=family / [defaults] sans=...) is read through
     * read_file. fonts_dir is prefixed to relative file names in fonts_ini.
     * font_regular/font_bold/font_mono are fallbacks when fonts_ini cannot
     * be read. */
    const char *fonts_dir;         /* e.g. "system/fonts" */
    const char *fonts_ini;         /* e.g. "system/fonts/fonts.ini" */
    const char *font_regular;
    const char *font_bold;
    const char *font_mono;
    const char *font_mono_bold;
    const char *default_font_family; /* default "Noto Sans SC" */

    neko_resource_fn   load_resource;
    void              *resource_user;
    neko_read_file_fn  read_file;
    void              *file_user;
    neko_navigation_fn on_navigate;
    void              *nav_user;
    neko_lifecycle_fn  on_lifecycle;
    neko_console_fn    on_console;
    void              *cb_user;
} neko_renderer_config;

void neko_renderer_config_default(neko_renderer_config *cfg);

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */
neko_renderer *neko_renderer_create(const neko_renderer_config *cfg);
void           neko_renderer_destroy(neko_renderer *r);

/* Load a complete HTML document (bytes, any supported charset). Safe to call
 * repeatedly; this replaces the current document and resets scroll. */
int neko_renderer_load_html(neko_renderer *r, const uint8_t *html, size_t len,
                            const char *content_type, const char *url);

/* Streaming load: begin with the HTTP Content-Type (may be NULL), feed
 * chunks as they arrive (charset is sniffed incrementally), and end when the
 * response is complete. neko_renderer_load_end() performs the first layout. */
int neko_renderer_load_begin(neko_renderer *r, const char *content_type, const char *url);
int neko_renderer_load_feed(neko_renderer *r, const uint8_t *data, size_t len);
int neko_renderer_load_end(neko_renderer *r);

/* Change the scripting flag (affects the next document load). */
void neko_renderer_set_scripting(neko_renderer *r, int enabled);
void neko_renderer_set_images_enabled(neko_renderer *r, int enabled);

/* ------------------------------------------------------------------ */
/* Viewport / layout / paint                                           */
/* ------------------------------------------------------------------ */
int  neko_renderer_resize(neko_renderer *r, int width, int height);
void neko_renderer_set_device_scale(neko_renderer *r, float scale);
void neko_renderer_set_zoom(neko_renderer *r, float zoom); /* CSS px scale, 1.0 = 100% */

/* Forces mirror sync + style/layout. Returns 0 on success. */
int  neko_renderer_layout(neko_renderer *r);

/* True when layout/paint state is stale (DOM mutation, resize, scroll...). */
int  neko_renderer_needs_layout(const neko_renderer *r);

typedef struct neko_rect {
    int x, y, w, h;
} neko_rect;

/* Replay the display list into an XRGB8888 buffer (0x00RRGGBB words, same
 * layout as the PXE RGB32 canvas). width/height are the device pixel size of
 * `pixels`; stride is in uint32_t words. The page is rendered at the current
 * device scale and zoom. `scroll_y` sets the vertical page scroll (CSS px,
 * clamped); pass -1 to keep the current scroll. `dirty` rectangles are in
 * device pixels; NULL/0 repaints everything. Returns the number of commands
 * replayed, or a negative error code. */
int neko_renderer_render_into(neko_renderer *r, uint32_t *pixels, int stride,
                              int width, int height, int scroll_y,
                              const neko_rect *dirty, int dirty_count);

/* Scroll the page. Coordinates are CSS px; x is usually 0. */
int  neko_renderer_scroll_to(neko_renderer *r, int x, int y);
int  neko_renderer_scroll_by(neko_renderer *r, int dx, int dy);
void neko_renderer_scroll_into_view_node(neko_renderer *r, struct lxb_dom_node *node);
/* Scrolls to the element with id or name `fragment` (without '#'). */
int  neko_renderer_scroll_to_anchor(neko_renderer *r, const char *fragment);
/* After a load: if the document has <meta http-equiv=refresh>, copies the
 * resolved URL and delay (seconds) and returns 1 (clears the pending entry).
 * Returns 0 when there is no pending meta refresh. */
int  neko_renderer_take_meta_refresh(neko_renderer *r, char *url, size_t cap, int *delay_seconds);

int  neko_renderer_get_scroll(const neko_renderer *r, int *x, int *y);
int  neko_renderer_get_content_size(const neko_renderer *r, int *w, int *h);
int  neko_renderer_get_viewport_size(const neko_renderer *r, int *w, int *h);
int  neko_renderer_get_device_size(const neko_renderer *r, int *w, int *h);
float neko_renderer_get_device_scale(const neko_renderer *r);
float neko_renderer_get_zoom(const neko_renderer *r);

/* ------------------------------------------------------------------ */
/* Hit testing / events (CSS px viewport coordinates)                  */
/* ------------------------------------------------------------------ */
/* Mouse buttons: 0 left, 1 middle, 2 right. Modifier bits: ctrl=1,
 * shift=2, alt=4 (same as BIPC_MOD_* in ui/shell_ipc.h). */
typedef struct neko_hit_result {
    struct lxb_dom_node *node;      /* deepest Lexbor node (NULL if none) */
    struct lxb_dom_node *link_node; /* nearest <a href> ancestor or NULL */
    char    link_url[1024];         /* resolved URL of link_node */
    struct lxb_dom_node *form_node; /* nearest form/input/textarea/select/button */
    int     editable;               /* focused/clicked node is a text control */
    int     is_text;                /* text under cursor */
    char    image_url[1024];        /* resolved src of nearest <img> (or "") */
    int     cursor;                 /* BCURSOR_* value: 0 default 1 pointer 2 text 3 wait 4 move 5 not-allowed */
} neko_hit_result;

/* Pure hit test (does not move hover state). Coordinates are viewport CSS px. */
int neko_renderer_hit_test(neko_renderer *r, int x, int y, neko_hit_result *out);

void neko_renderer_mouse_move(neko_renderer *r, int x, int y, int buttons, int mods);
void neko_renderer_mouse_down(neko_renderer *r, int x, int y, int button, int mods);
void neko_renderer_mouse_up(neko_renderer *r, int x, int y, int button, int mods);
void neko_renderer_mouse_leave(neko_renderer *r);
/* Wheel scroll. dy > 0 scrolls down (already converted from button delta). */
void neko_renderer_wheel(neko_renderer *r, int x, int y, int dx, int dy, int mods);

/* Key codes. These match BKEY_* in ui/shell_ipc.h. Printable text is passed
 * separately as UTF-8 through `utf8` (may be NULL). Returns 1 when the event
 * was handled by the page. */
enum {
    NEKO_KEY_BACKSPACE = 8,
    NEKO_KEY_TAB       = 9,
    NEKO_KEY_ENTER     = 10,
    NEKO_KEY_ESCAPE    = 27,
    NEKO_KEY_UP        = 0x100,
    NEKO_KEY_DOWN      = 0x101,
    NEKO_KEY_LEFT      = 0x102,
    NEKO_KEY_RIGHT     = 0x103,
    NEKO_KEY_HOME      = 0x104,
    NEKO_KEY_END       = 0x105,
    NEKO_KEY_PGUP      = 0x106,
    NEKO_KEY_PGDN      = 0x107,
    NEKO_KEY_DELETE    = 0x108,
    NEKO_KEY_F2        = 0x109,
    NEKO_KEY_F5        = 0x10A,
    NEKO_KEY_F10       = 0x10B,
    NEKO_KEY_F11       = 0x10C
};

int  neko_renderer_key_down(neko_renderer *r, int key, int mods, const char *utf8, size_t utf8_len);
void neko_renderer_key_up(neko_renderer *r, int key, int mods);
int  neko_renderer_text_input(neko_renderer *r, const char *utf8, size_t utf8_len);

/* Caret rectangle of the focused editable control in viewport CSS px.
 * Returns 1 when an editable control has focus, 0 otherwise. */
int  neko_renderer_caret_rect(neko_renderer *r, neko_rect *out);
/* Keeps focus: moves focus to the next (dir > 0) or previous tabbable node. */
int  neko_renderer_focus_step(neko_renderer *r, int forward);
int  neko_renderer_focus_node(neko_renderer *r, struct lxb_dom_node *node);
struct lxb_dom_node *neko_renderer_focused_node(neko_renderer *r);
struct lxb_dom_node *neko_renderer_hover_node(neko_renderer *r);
int  neko_renderer_cursor(const neko_renderer *r); /* BCURSOR_* */

/* Text selection / clipboard. */
int   neko_renderer_select_all(neko_renderer *r);
void  neko_renderer_clear_selection(neko_renderer *r);
/* Copies the selected text into buf (NUL terminated). Returns the length
 * (may exceed cap; output truncated). */
size_t neko_renderer_get_selection(neko_renderer *r, char *buf, size_t cap);
size_t neko_renderer_copy_selection(neko_renderer *r, char *buf, size_t cap);

/* Find in page. query == "" clears highlight. direction: 1 next, -1 previous.
 * out_total/out_current are optional; current is 1-based (0 = none). */
int neko_renderer_find(neko_renderer *r, const char *query, int direction,
                       int *out_total, int *out_current);

/* ------------------------------------------------------------------ */
/* DOM bridge (Lexbor is the single source of truth)                   */
/* ------------------------------------------------------------------ */
/* The returned pointers belong to the renderer and are valid until the next
 * document load. JavaScript bindings manipulate this DOM directly; Lexbor
 * mutation hooks mark the mirror dirty automatically. After batch mutations
 * call neko_renderer_dom_dirty() to be explicit. */
struct lxb_dom_document *neko_renderer_dom(neko_renderer *r);
/* lxb_html_document_t* for the JS layer (neko_js_create expects this type). */
struct lxb_html_document *neko_renderer_html_document(neko_renderer *r);
struct lxb_dom_node     *neko_renderer_document_node(neko_renderer *r);
void neko_renderer_dom_dirty(neko_renderer *r);
/* Force mirror sync + relayout on the next layout/render (same as dirty). */
void neko_renderer_invalidate(neko_renderer *r);

const char *neko_renderer_title(neko_renderer *r);
const char *neko_renderer_url(neko_renderer *r);
const char *neko_renderer_base_url(neko_renderer *r);
const char *neko_renderer_encoding(neko_renderer *r);
int         neko_renderer_ready_state(neko_renderer *r);

/* Viewport CSS px rectangle of a Lexbor node (layout box mapped back through
 * the mirror). Returns 1 when the node was rendered. */
int neko_renderer_node_rect(neko_renderer *r, struct lxb_dom_node *node, neko_rect *out);
/* UTF-8 textContent of a node; returns length (truncated to cap). */
size_t neko_renderer_node_text(neko_renderer *r, struct lxb_dom_node *node, char *buf, size_t cap);
/* Short CSS-like path ("html > body > div#main.card > p") for devtools/context menu. */
size_t neko_renderer_node_path(neko_renderer *r, struct lxb_dom_node *node, char *buf, size_t cap);

/* Report a JS console message / error into the page console hook. */
void neko_renderer_report_console(neko_renderer *r, int level, const char *text,
                                  const char *source, int line);

/* Register an extra font face (data is copied; ttf/otf/woff2 supported).
 * weight: 400/700 (CSS numeric weight), style: 0 normal. */
int  neko_renderer_add_font_face(neko_renderer *r, const char *family, int weight,
                                 const uint8_t *data, size_t len);

/* Last parse/document error (empty string when none). */
const char *neko_renderer_last_error(neko_renderer *r);

/* Returns a malloc()ed error string for the last failure (caller frees). */
char *neko_renderer_last_error_dup(neko_renderer *r);

#ifdef __cplusplus
}
#endif

#endif /* NEKO_RENDERER_H */
