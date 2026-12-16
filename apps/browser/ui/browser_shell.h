/* Neko Browse v3 UI shell: tabs, omnibox, native pages, settings, overlays,
 * downloads/bookmarks/history, memory-pressure tab management and the adapter
 * to per-tab renderer threads.
 *
 * Threading model
 * ---------------
 * The shell is owned by the UI thread only.  Every tab owns an in_q
 * (UI -> renderer) and out_q (renderer -> UI) pair of bounded thread-safe
 * queues declared in shell_ipc.h.  The renderer thread never calls shell
 * functions directly: it receives binput_t events and posts bmsg_t updates
 * (title, URL, loading, progress, cursor, frame, errors, console/net logs).
 * The UI drains all out_q rings with bshell_pump().
 *
 * The shell renders itself exclusively through bshell_canvas_t, which makes
 * the complete chrome/native-page logic host-testable.  The PXE entry
 * (shell/browser_v3.c) implements the canvas with pxe_fill_rect/pxe_draw_text,
 * maps window events to bshell_mouse_* / bshell_key_*, and implements the
 * backend adapter with the real renderer/network/JS layers.
 */
#ifndef BUI_BROWSER_SHELL_H
#define BUI_BROWSER_SHELL_H

#include <stddef.h>
#include <stdint.h>

#include "shell_ipc.h"
#include "bsettings.h"
#include "shell_store.h"
#include "urlbar.h"
#include "shell_canvas.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BSHELL_VERSION "3.0.0"
#define BSHELL_OS_VERSION "26A410d"

/* Chrome geometry (pixels). */
#define BSHELL_TABS_H 26
#define BSHELL_NAV_H 36
#define BSHELL_CHROME_H (BSHELL_TABS_H + BSHELL_NAV_H)
#define BSHELL_STATUS_H 20
#define BSHELL_SB_W 14
#define BSHELL_FIND_H 28
#define BSHELL_DEF_W 980
#define BSHELL_DEF_H 660
#define BSHELL_MIN_W 460
#define BSHELL_MIN_H 260

#define BSHELL_MAX_TABS 16
#define BSHELL_MAX_NAV 24
#define BSHELL_MAX_FIND 128
#define BSHELL_CONSOLE_MAX 256
#define BSHELL_CONSOLE_TEXT 512
#define BSHELL_NETLOG_MAX 128
#define BSHELL_NETLOG_URL 512
#define BSHELL_MAX_DOWNLOADS 32
#define BSHELL_MAX_COOKIE_SITES 64
#define BSHELL_CLIPBOARD_MAX (256u * 1024u)   /* >= 64 KiB UTF-8 clipboard */
#define BSHELL_DEFAULT_DISCARD_BELOW (128ull * 1024ull * 1024ull)
#define BSHELL_DEFAULT_CLOSE_BELOW   (48ull * 1024ull * 1024ull)
#define BSHELL_TAB_DEFAULT_BYTES     (24ull * 1024ull * 1024ull)
#define BSHELL_LICENSE_MAX 32768

/* Mouse buttons passed to bshell_mouse_down/up. */
#define BSHELL_BTN_LEFT   0
#define BSHELL_BTN_MIDDLE 1
#define BSHELL_BTN_RIGHT  2

/* Modifiers (match PXE_MOD_* and BIPC_MOD_*). */
#define BSHELL_MOD_CTRL  (1u << 0)
#define BSHELL_MOD_SHIFT (1u << 1)
#define BSHELL_MOD_ALT   (1u << 2)

/* Focus owner. */
enum {
    BSHELL_FOCUS_NONE = 0,
    BSHELL_FOCUS_ADDR = 1,
    BSHELL_FOCUS_FIND = 2,
    BSHELL_FOCUS_HOME = 3
};

/* Overlays (mutually exclusive). */
enum {
    BSHELL_OVERLAY_NONE = 0,
    BSHELL_OVERLAY_MAIN,
    BSHELL_OVERLAY_BOOKMARKS,
    BSHELL_OVERLAY_HISTORY,
    BSHELL_OVERLAY_DOWNLOADS,
    BSHELL_OVERLAY_CONTEXT,
    BSHELL_OVERLAY_CERT
};

/* Native page kinds stored in bshell_tab_t.page.  Page 0 means "renderer
 * page" (or a blank loading page); every other value is drawn by the shell. */
typedef enum {
    BPAGE_NONE = 0,
    BPAGE_HOME,
    BPAGE_SETTINGS,
    BPAGE_ABOUT,
    BPAGE_CONSOLE,
    BPAGE_NET_INTERNALS,
    BPAGE_LICENSE,
    BPAGE_ERROR,
    BPAGE_CRASH
} bshell_page_t;

/* Error kinds shown on BPAGE_ERROR / BPAGE_CRASH. */
enum {
    BERR_NONE = 0,
    BERR_DNS,
    BERR_TIMEOUT,
    BERR_CERT,
    BERR_TLS,
    BERR_CONNECT,
    BERR_HTTP,
    BERR_OTHER,
    BERR_CRASH
};

/* Clear-browsing-data flags (bshell_clear_data / platform.clear_data). */
#define BSHELL_CLEAR_COOKIES (1u << 0)
#define BSHELL_CLEAR_CACHE   (1u << 1)
#define BSHELL_CLEAR_STORAGE (1u << 2)
#define BSHELL_CLEAR_HISTORY (1u << 3)
#define BSHELL_CLEAR_ALL     (BSHELL_CLEAR_COOKIES | BSHELL_CLEAR_CACHE | BSHELL_CLEAR_STORAGE | BSHELL_CLEAR_HISTORY)

/* Download states (bshell_download_t.state / bshell_download_update state). */
enum {
    BSHELL_DL_RUNNING = 0,
    BSHELL_DL_DONE = 1,
    BSHELL_DL_FAILED = 2,
    BSHELL_DL_CANCELED = 3
};

typedef struct bshell_cookie_site {
    char site[128];
    int  count;
} bshell_cookie_site_t;

typedef struct bshell_console_entry {
    uint32_t tab_id;
    uint32_t level;   /* 0 log, 1 info, 2 warn, 3 error, 4 debug */
    uint32_t time_ms;
    char     text[BSHELL_CONSOLE_TEXT];
} bshell_console_entry_t;

typedef struct bshell_net_entry {
    uint32_t tab_id;
    int32_t  status;
    int32_t  duration_ms;
    uint32_t flags;          /* BNETLOG_* */
    int32_t  resource_type;  /* BNET_RT_* */
    uint64_t bytes;
    uint32_t time_ms;
    char     url[BSHELL_NETLOG_URL];
    char     error[96];
} bshell_net_entry_t;

typedef struct bshell_download {
    uint32_t id;
    int      state;
    char     url[BURL_MAX];
    char     filename[128];
    uint64_t received;
    uint64_t total;
    char     error[96];
} bshell_download_t;

/* ---- Platform hooks implemented by shell/browser_v3.c ------------------- */
typedef struct bshell_platform {
    void* user;
    /* Files inside <sysdrive>:\system\browser\ (e.g. "settings.ini"). */
    int (*file_read)(void* user, const char* name, char* out, size_t cap);
    int (*file_write)(void* user, const char* name, const char* data, size_t len);
    int (*clipboard_get)(void* user, char* out, size_t cap);
    int (*clipboard_set)(void* user, const char* text);
    uint64_t (*now_ms)(void* user);
    void (*debug_log)(void* user, const char* line);
    void (*clear_data)(void* user, unsigned mask);
    int (*cookie_sites)(void* user, bshell_cookie_site_t* out, int max);
    int (*cookie_site_clear)(void* user, const char* site);
    int (*license_read)(void* user, const char* file, char* out, size_t cap);
    int (*download_start)(void* user, uint32_t id, const char* url, const char* filename);
    void (*download_cancel)(void* user, uint32_t id);
    int (*memory_info)(void* user, uint64_t* available, uint64_t* total);
    void (*request_quit)(void* user);
} bshell_platform_t;

/* ---- Backend adapter (per-tab renderer threads) ------------------------- */
typedef struct bshell_tab_config {
    uint32_t tab_id;
    char     url[BURL_MAX];
    int      viewport_w;
    int      viewport_h;
    int      viewport_x;          /* content origin in window (for IME) */
    int      viewport_y;
    int      zoom_pct;
    int      js_enabled;
    int      images_enabled;
    int      block_third_party_cookies;
    uint32_t js_heap_limit_mb;
    char     user_agent[192];
    int      allow_insecure;
    bqueue_t* in_q;
    bqueue_t* out_q;
    void*    shell;               /* opaque; do not call shell functions from renderer threads */
} bshell_tab_config_t;

typedef struct bshell_backend_ops {
    void* (*tab_create)(void* backend, const bshell_tab_config_t* cfg);
    void  (*tab_destroy)(void* backend, void* handle);
    void  (*tab_navigate)(void* backend, void* handle, const char* url);
    void  (*tab_reload)(void* backend, void* handle, int bypass_cache);
    /* Optional: retry the current document accepting the certificate. When
     * set it replaces BIN_CERT_PROCEED for backends that drive reloads. */
    void  (*tab_cert_proceed)(void* backend, void* handle);
    void  (*tab_stop)(void* backend, void* handle);
    void  (*tab_discard)(void* backend, void* handle);
    void  (*tab_view_source)(void* backend, void* handle, const char* url);
    void  (*shutdown)(void* backend);
} bshell_backend_ops_t;

typedef struct bshell_tab {
    int      used;
    uint32_t id;
    void*    backend_handle;
    bqueue_t in_q;
    bqueue_t out_q;
    binput_t in_slots[BIPC_IN_CAP];
    bmsg_t   out_slots[BIPC_OUT_CAP];

    char     title[160];
    char     url[BURL_MAX];
    char     display_url[BURL_MAX];
    int      loading;
    int      progress;            /* permille 0..1000 */
    int      page;                /* bshell_page_t */
    int      discarded;
    int      crashed;
    int      rendered_logged;
    int      error_kind;
    int      cert_can_proceed;
    int      cert_proceeded;
    char     error_detail[256];
    char     error_url[BURL_MAX];
    char     status_detail[256];

    int      secure;              /* burl_security_state(url), 3 when cert failed */
    int      cert_valid;
    int      cert_days;
    char     cert_subject[160];
    char     cert_issuer[160];
    int      zoom_pct;
    int      cursor;

    int      scroll_x, scroll_y;
    int      content_width, content_height;
    int      view_height;
    bframe_t* frame;              /* latest frame, owned by the shell */
    uint32_t frame_seq;

    int      native_scroll;
    int      native_content_h;
    int      license_index;       /* about page: -1 list, >=0 viewing license */

    int      nav_count;
    int      nav_pos;
    char     nav_url[BSHELL_MAX_NAV][BURL_MAX];
    int      expect_replace;      /* next BMSG_URL replaces the current entry */
    uint32_t last_active_ms;
    uint64_t mem_bytes;
    char     hover_url[BURL_MAX];

    int      find_active;
    char     find_text[BSHELL_MAX_FIND];
    int      find_count;
    int      find_current;
} bshell_tab_t;

typedef struct bshell {
    int width;
    int height;
    bsettings_t settings;
    bshell_platform_t platform;
    bshell_backend_ops_t ops;
    void* backend;

    bshell_entries_t bookmarks;
    bshell_entries_t history;

    /* Tabs live in fixed slots so the queue addresses handed to the renderer
     * never move; order[] maps visual index -> slot. */
    bshell_tab_t tabs[BSHELL_MAX_TABS];
    int order[BSHELL_MAX_TABS];
    int tab_count;
    int active;
    uint32_t next_tab_id;

    /* Address bar / omnibox. */
    int  addr_len;
    int  addr_cursor;
    int  addr_sel_all;
    int  addr_modified;
    char addr_edit[BURL_MAX];
    burl_suggestion_t suggestions[BURL_SUGGEST_MAX];
    int  suggestion_count;
    int  suggestion_sel;
    int  suggestion_visible;

    /* Find in page. */
    int  find_open;
    int  find_len;
    int  find_cursor;
    int  find_sel_all;
    char find_edit[BSHELL_MAX_FIND];

    /* Focus and overlays. */
    int  focus;                   /* BSHELL_FOCUS_* */
    int  overlay;                 /* BSHELL_OVERLAY_* */
    int  cert_popup_open;         /* overlay == BSHELL_OVERLAY_CERT */

    /* Home page search box. */
    int  home_len;
    int  home_cursor;
    int  home_sel_all;
    char home_edit[256];

    /* Page context menu data from BMSG_CONTEXT. */
    int  ctx_flags;
    int  ctx_x, ctx_y;
    int  ctx_pending;
    char ctx_link[BURL_MAX];
    char ctx_image[BURL_MAX];
    char ctx_selection[1024];

    /* Status bar. */
    char     status_flash[220];
    uint64_t status_flash_until_ms;

    /* Console and net-internals rings (newest at head-1). */
    bshell_console_entry_t console[BSHELL_CONSOLE_MAX];
    int console_head;
    int console_count;
    int console_show_all;
    bshell_net_entry_t netlog[BSHELL_NETLOG_MAX];
    int netlog_head;
    int netlog_count;
    int netlog_show_all;

    /* Settings page cookie management. */
    bshell_cookie_site_t cookie_sites[BSHELL_MAX_COOKIE_SITES];
    int cookie_site_count;

    /* Downloads. */
    bshell_download_t downloads[BSHELL_MAX_DOWNLOADS];
    int download_count;
    uint32_t next_download_id;

    /* License viewer (about page). */
    char license_buf[BSHELL_LICENSE_MAX];
    int  license_len;
    int  license_loaded_index;
    int  license_missing;

    /* Scrollbar dragging. */
    int  sb_dragging;
    int  sb_drag_start_y;
    int  sb_drag_start_scroll;
    uint32_t sb_tab_id;

    /* Page mouse button state (for drag/selection forwarding). */
    int  page_mouse_down;
    int  page_mouse_button;

    /* Memory pressure. */
    uint64_t mem_available;
    uint64_t mem_total;
    uint64_t mem_discard_below;
    uint64_t mem_close_below;
    uint64_t last_mem_poll_ms;
    int  mem_pressure;
    int  quit_requested;

    int  toggle_fullscreen;
    uint64_t now_ms;
    int  dirty;
} bshell_t;

/* ---- Lifecycle ---------------------------------------------------------- */
void bshell_init(bshell_t* s, const bshell_platform_t* platform,
                 const bshell_backend_ops_t* ops, void* backend);
void bshell_shutdown(bshell_t* s);
void bshell_resize(bshell_t* s, int width, int height);
void bshell_tick(bshell_t* s);
int  bshell_take_dirty(bshell_t* s);
void bshell_set_dirty(bshell_t* s);
void bshell_flash(bshell_t* s, const char* text);

/* ---- Settings / persistence -------------------------------------------- */
int  bshell_save_settings(bshell_t* s);
int  bshell_save_bookmarks(bshell_t* s);
int  bshell_save_history(bshell_t* s);
/* Normalises, persists and broadcasts BIN_SETTINGS to all live renderer tabs. */
void bshell_settings_changed(bshell_t* s);
const char* bshell_user_agent(const bshell_t* s);
uint32_t bshell_js_heap_bytes(const bshell_t* s);

/* ---- Tabs --------------------------------------------------------------- */
bshell_tab_t* bshell_active_tab(bshell_t* s);
bshell_tab_t* bshell_tab_at(bshell_t* s, int index);
bshell_tab_t* bshell_tab_by_id(bshell_t* s, uint32_t id);
int  bshell_tab_count(const bshell_t* s);
int  bshell_active_index(const bshell_t* s);
/* Create a tab showing url (NULL/"" => neko://home).  Returns tab id or 0. */
uint32_t bshell_new_tab(bshell_t* s, const char* url, int activate);
int  bshell_close_tab(bshell_t* s, int index);
int  bshell_select_tab(bshell_t* s, int index);
void bshell_next_tab(bshell_t* s, int direction); /* +1 / -1 */

/* ---- Navigation --------------------------------------------------------- */
int  bshell_navigate(bshell_t* s, const char* omnibox_text); /* resolves search/URL */
int  bshell_navigate_url(bshell_t* s, bshell_tab_t* tab, const char* url, int add_history);
void bshell_tab_back(bshell_t* s);
void bshell_tab_forward(bshell_t* s);
void bshell_tab_reload(bshell_t* s, int bypass_cache);
void bshell_tab_stop(bshell_t* s);
void bshell_tab_home(bshell_t* s);
int  bshell_can_back(const bshell_tab_t* tab);
int  bshell_can_forward(const bshell_tab_t* tab);
void bshell_tab_set_zoom(bshell_t* s, int pct);
void bshell_tab_view_source(bshell_t* s);
void bshell_tab_reload_error(bshell_t* s);     /* Reload on error/crash page */
void bshell_tab_continue_cert(bshell_t* s);    /* Continue anyway on cert warning */

/* ---- Renderer <-> UI messaging ----------------------------------------- */
int  bshell_pump(bshell_t* s);                 /* drain all out_q, returns handled count */
void bshell_push_message(bshell_t* s, uint32_t tab_id, const bmsg_t* msg);
int  bshell_send_input(bshell_t* s, bshell_tab_t* tab, const binput_t* in);
int  bshell_discard_tab(bshell_t* s, bshell_tab_t* tab);

/* ---- Bookmarks / history / downloads / data clearing -------------------- */
int  bshell_is_bookmarked(const bshell_t* s, const char* url);
int  bshell_bookmark_toggle_active(bshell_t* s);
void bshell_clear_data(bshell_t* s, unsigned mask);
void bshell_cookie_sites_refresh(bshell_t* s);
void bshell_download_start(bshell_t* s, const char* url);
void bshell_download_cancel(bshell_t* s, uint32_t id);
void bshell_download_update(bshell_t* s, uint32_t id, uint64_t received, uint64_t total,
                            int state, const char* error);
void bshell_console_clear(bshell_t* s, int all_tabs);
void bshell_netlog_clear(bshell_t* s, int all_tabs);

/* ---- License list for neko://about -------------------------------------- */
int  bshell_license_count(void);
const char* bshell_license_name(int index);
const char* bshell_license_id(int index);
const char* bshell_license_file(int index);

/* ---- Memory pressure ---------------------------------------------------- */
void bshell_set_memory_limits(bshell_t* s, uint64_t discard_below, uint64_t close_below);
void bshell_memory_pressure(bshell_t* s, uint64_t available, uint64_t total);

/* ---- Input (window coordinates) ----------------------------------------- */
void bshell_mouse_move(bshell_t* s, int x, int y, uint32_t buttons);
void bshell_mouse_down(bshell_t* s, int x, int y, int button, uint32_t mods);
void bshell_mouse_up(bshell_t* s, int x, int y, int button, uint32_t mods);
void bshell_mouse_wheel(bshell_t* s, int x, int y, int delta, uint32_t mods);
void bshell_mouse_leave(bshell_t* s);
void bshell_key_down(bshell_t* s, int key, uint32_t mods, const char* utf8);
void bshell_key_up(bshell_t* s, int key, uint32_t mods);
/* Text committed by the IME or synthesized input (UTF-8). */
void bshell_text_input(bshell_t* s, const char* utf8);
/* If an edit control is focused, writes its on-screen text cursor position
 * (window coordinates) and returns 1; otherwise returns 0. */
int  bshell_ime_cursor(const bshell_t* s, int* out_x, int* out_y);

/* ---- Rendering ---------------------------------------------------------- */
/* Draws the whole window (page/native content + chrome + overlays). */
void bshell_render(bshell_t* s, bshell_canvas_t* cv);
/* Helpers shared by drawing and hit-testing (exposed for tests). */
int  bshell_content_x(const bshell_t* s);
int  bshell_content_y(const bshell_t* s);
int  bshell_content_w(const bshell_t* s);
int  bshell_content_h(const bshell_t* s);
/* Number of lines needed to show a native page (used for scroll clamping). */
int  bshell_native_content_height(const bshell_t* s, const bshell_tab_t* tab);
/* Current address-bar suggestions (read-only; updated while editing). */
int  bshell_suggestions(const bshell_t* s, const burl_suggestion_t** out);

#ifdef __cplusplus
}
#endif

#endif /* BUI_BROWSER_SHELL_H */
