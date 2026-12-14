/* Neko Browse v2: native HTML/CSS browser for Pixel Neko OS (Ring 3).
 * Uses the freestanding bengine rendering engine and bnet HTTP/TLS stack. */
#include <pxe/gfx.h>
#include <pxe/gui.h>
#include <pxe/sys.h>
#include <pxe/str.h>
#include <pxe/mem.h>
#include <pxe/fs.h>
#include <pxe/thread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "browser_net.h"
#include "browser_engine.h"
#include "browser_js.h"
#include "sysutil.h"

#define TABS_H        24
#define NAV_H         34
#define TOP_H         (TABS_H + NAV_H)
#define STATUS_H      20
#define MAX_TABS      6
#define MAX_BOOKMARKS 32
#define MAX_HISTORY   24
#define MAX_DOWNLOADS 8
#define BROWSER_SB_W  14

#define COL_BG        0xF0F2F5u
#define COL_TOOL      0xE4E9F0u
#define COL_TAB       0xD3DAE3u
#define COL_TAB_ACTIVE 0xFFFFFFu
#define COL_BORDER    0xAAB4C0u
#define COL_INK       0x172033u
#define COL_MUTED     0x5A6878u
#define COL_ACCENT    0x2563EBu
#define COL_WHITE     0xFFFFFFu
#define COL_LOADING   0xFEF3C7u
#define COL_ERROR     0xFEE2E2u
#define COL_OK        0x166534u

typedef struct {
    char url[BNET_MAX_URL];
    char title[160];
} link_entry_t;

typedef struct {
    volatile int state;   /* 0 running, 1 done, 2 failed, -1 canceled */
    int cancel;
    pxe_thread_t tid;
    bnet_request_t req;
    char url[BNET_MAX_URL];
    uint8_t* body;
    size_t body_len;
    int rc;
    uint8_t* post_body;
} fetch_task_t;

static int fetch_is_canceled(void* user) {
    fetch_task_t* t = (fetch_task_t*)user;
    return t && t->cancel;
}

typedef struct {
    char url[BNET_MAX_URL];
    char active_url[BNET_MAX_URL];
    char title[160];
    char status[200];
    bengine_doc_t* doc;
    fetch_task_t* task;
    int scroll_y;
    int loading;
    int rendered_log;
    int hist_count;
    int hist_pos;
    char hist_url[MAX_HISTORY][BNET_MAX_URL];
    char hist_title[MAX_HISTORY][120];
    int find_open;
    char find_text[128];
    int find_len;
    int find_result;
    int find_len_total;
    bjs_runtime_t* js;
    bjs_host_t js_host;
} tab_t;

typedef struct {
    bnet_download_t* job;
    int state;
    int width_tab;
    char url[BNET_MAX_URL];
    char path[260];
    char name[120];
    uint64_t received;
    int64_t total;
} download_item_t;

static pxe_win_surface_t g_surf;
static int g_wid = -1;
static int g_running = 1;
static int g_dirty = 1;
static tab_t g_tabs[MAX_TABS];
static int g_tab_count = 1;
static int g_active = 0;

static int g_addr_focus = 0;
static char g_addr_edit[BNET_MAX_URL];
static int g_addr_len = 0;
static int g_addr_cursor = 0;

static link_entry_t g_bookmarks[MAX_BOOKMARKS];
static int g_bookmark_count = 0;
static int g_bookmarks_open = 0;
static int g_downloads_open = 0;
static download_item_t g_downloads[MAX_DOWNLOADS];
static int g_download_count = 0;
static char g_browser_dir[96];
static char g_downloads_dir[96];
static char g_hover_url[BNET_MAX_URL];
static char g_status_flash[200];
static int g_status_flash_ms = 0;
static uint64_t g_last_anim_ns = 0;
static int g_pc_spin = 0;
static int g_sb_dragging = 0;
static int g_sb_drag_start_y = 0;
static int g_sb_drag_start_scroll = 0;

static const char* home_html =
    "<!doctype html><html><head><title>Neko Browse</title><style>"
    "body{margin:0;background:#f4f6fb;color:#1b2436;font-family:sans-serif}"
    ".hero{padding:46px 40px 22px 40px;background:#e8eefc}"
    "h1{margin:0 0 8px 0;font-size:34px;color:#1d4ed8}"
    ".sub{color:#526178;font-size:15px}"
    ".cards{display:flex;gap:14px;padding:18px 40px;flex-wrap:wrap}"
    ".card{flex-grow:1;min-width:180px;background:#ffffff;border:1px solid #cfd9e8;"
    "padding:14px 16px;border-radius:10px}"
    ".card h3{margin:0 0 6px 0;font-size:17px;color:#111827}"
    ".card p{margin:0;color:#516074;font-size:13px;line-height:1.5}"
    "a{color:#2563eb;text-decoration:underline}"
    "</style></head><body>"
    "<div class='hero'><h1>Neko Browse v2</h1>"
    "<div class='sub'>A native HTML5/CSS3 browser with TLS 1.3, proxy, tabs, forms and downloads.</div></div>"
    "<div class='cards'>"
    "<div class='card'><h3>HTTPS &amp; TLS</h3><p>Enter any http:// or https:// address above. "
    "Certificates are verified with the bundled CCADB root store.</p></div>"
    "<div class='card'><h3>Navigation</h3><p>Ctrl+L address &middot; Ctrl+T new tab &middot; "
    "Ctrl+W close tab &middot; Ctrl+R reload &middot; F11 fullscreen &middot; Alt+F10 maximize</p></div>"
    "<div class='card'><h3>Try it</h3><p><a href='https://example.com/'>https://example.com</a><br>"
    "<a href='http://neverssl.com/'>http://neverssl.com</a></p></div>"
    "</div></body></html>";

static void tab_load(tab_t* tab, const char* address);
static void tab_doc_changed(tab_t* tab);
static void flash_status(const char* text);
static void draw_page_scrollbar(tab_t* tab);

/* ------------------------------------------------------------------ */
/* Utility helpers                                                     */
/* ------------------------------------------------------------------ */
static void copy_str(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memmove(dst, src, n);
    dst[n] = 0;
}

static uint64_t now_ns(void) { return pxe_get_time_ns(); }

static void flash_status(const char* text) {
    copy_str(g_status_flash, sizeof(g_status_flash), text);
    g_status_flash_ms = 3500;
    g_last_anim_ns = now_ns();
    g_dirty = 1;
}

static void path_join(char* out, size_t cap, const char* dir, const char* name) {
    snprintf(out, cap, "%s\\%s", dir, name);
}

static void init_paths(void) {
    if (bsys_browser_dir(g_browser_dir, sizeof(g_browser_dir)) != 0)
        bsys_system_path(g_browser_dir, sizeof(g_browser_dir), "system\\browser");
    bsys_mkdir(g_browser_dir);
    bsys_system_path(g_downloads_dir, sizeof(g_downloads_dir), "Downloads");
    bsys_mkdir(g_downloads_dir);
    char dir2[96];
    bsys_system_path(dir2, sizeof(dir2), "system");
    bsys_mkdir(dir2);
}

static void save_entries(const char* filename, const link_entry_t* list, int count) {
    char path[220];
    path_join(path, sizeof(path), g_browser_dir, filename);
    size_t cap = 65536;
    char* buf = (char*)malloc(cap);
    if (!buf) return;
    size_t len = 0;
    for (int i = 0; i < count; ++i) {
        int n = snprintf(buf + len, cap - len, "%s\t%s\n", list[i].url, list[i].title);
        if (n <= 0 || (size_t)n >= cap - len) break;
        len += (size_t)n;
    }
    (void)bsys_write_file(path, buf, len);
    free(buf);
}

static void load_entries(const char* filename, link_entry_t* list, int max, int* count) {
    char path[220];
    path_join(path, sizeof(path), g_browser_dir, filename);
    void* raw = NULL;
    size_t len = 0;
    *count = 0;
    if (bsys_read_file(path, &raw, &len, 131072) != 0) return;
    char* p = (char*)raw;
    char* end = p + len;
    while (p < end && *count < max) {
        char* nl = p;
        while (nl < end && *nl != '\n' && *nl != '\r') ++nl;
        char* next = nl;
        while (next < end && (*next == '\n' || *next == '\r')) ++next;
        char* tab = p;
        while (tab < nl && *tab != '\t') ++tab;
        if (tab < nl && tab > p) {
            size_t ul = (size_t)(tab - p);
            if (ul >= sizeof(list[0].url)) ul = sizeof(list[0].url) - 1;
            memcpy(list[*count].url, p, ul);
            list[*count].url[ul] = 0;
            size_t tl = (size_t)(nl - tab - 1);
            if (tl >= sizeof(list[0].title)) tl = sizeof(list[0].title) - 1;
            memcpy(list[*count].title, tab + 1, tl);
            list[*count].title[tl] = 0;
            (*count)++;
        }
        p = next;
    }
    free(raw);
}

static void bookmarks_load(void) {
    load_entries("bookmarks.ini", g_bookmarks, MAX_BOOKMARKS, &g_bookmark_count);
}
static void bookmarks_save(void) {
    save_entries("bookmarks.ini", g_bookmarks, g_bookmark_count);
}

static void history_append(const char* url, const char* title) {
    if (!url || !url[0]) return;
    link_entry_t hist[MAX_HISTORY];
    int count = 0;
    load_entries("history.ini", hist, MAX_HISTORY, &count);
    if (count > 0 && strcmp(hist[count - 1].url, url) == 0) {
        copy_str(hist[count - 1].title, sizeof(hist[0].title), title);
    } else {
        if (count >= MAX_HISTORY) {
            memmove(&hist[0], &hist[1], (size_t)(MAX_HISTORY - 1) * sizeof(hist[0]));
            count = MAX_HISTORY - 1;
        }
        copy_str(hist[count].url, sizeof(hist[0].url), url);
        copy_str(hist[count].title, sizeof(hist[0].title), title);
        count++;
    }
    save_entries("history.ini", hist, count);
}

static void bookmark_toggle_current(void) {
    tab_t* tab = &g_tabs[g_active];
    if (!tab->active_url[0]) return;
    for (int i = 0; i < g_bookmark_count; ++i) {
        if (strcmp(g_bookmarks[i].url, tab->active_url) == 0) {
            memmove(&g_bookmarks[i], &g_bookmarks[i + 1],
                    (size_t)(g_bookmark_count - i - 1) * sizeof(g_bookmarks[0]));
            g_bookmark_count--;
            bookmarks_save();
            flash_status(tab->title[0] ? "Bookmark removed" : "Bookmark removed");
            return;
        }
    }
    if (g_bookmark_count >= MAX_BOOKMARKS) {
        memmove(&g_bookmarks[0], &g_bookmarks[1],
                (size_t)(MAX_BOOKMARKS - 1) * sizeof(g_bookmarks[0]));
        g_bookmark_count = MAX_BOOKMARKS - 1;
    }
    copy_str(g_bookmarks[g_bookmark_count].url, sizeof(g_bookmarks[0].url), tab->active_url);
    copy_str(g_bookmarks[g_bookmark_count].title, sizeof(g_bookmarks[0].title),
             tab->title[0] ? tab->title : tab->active_url);
    g_bookmark_count++;
    bookmarks_save();
    flash_status("Bookmarked");
}

static int is_bookmarked(const char* url) {
    if (!url) return 0;
    for (int i = 0; i < g_bookmark_count; ++i)
        if (strcmp(g_bookmarks[i].url, url) == 0) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Loading pages                                                       */
/* ------------------------------------------------------------------ */
static void* fetch_thread_main(void* arg) {
    fetch_task_t* t = (fetch_task_t*)arg;
    uint8_t* body = NULL;
    size_t len = 0;
    int rc = bnet_fetch(t->url, &t->req, &body, &len);
    t->body = body;
    t->body_len = len;
    t->rc = rc;
    __atomic_store_n(&t->state, rc == BNET_OK ? 1 : 2, __ATOMIC_RELEASE);
    return NULL;
}

static void tab_free_doc(tab_t* tab) {
    if (tab->js) {
        bjs_destroy(tab->js);
        tab->js = NULL;
    }
    if (tab->doc) {
        bengine_free(tab->doc);
        tab->doc = NULL;
    }
}

static void tab_doc_changed(tab_t* tab) {
    if (!tab->doc) return;
    int vw = (g_surf.width > BROWSER_SB_W ? g_surf.width - BROWSER_SB_W : g_surf.width);
    if (vw <= 0) vw = 800;
    int vh = g_surf.height - TOP_H - STATUS_H;
    if (vh < 40) vh = 40;
    bengine_layout(tab->doc, vw, vh);
    const char* t = bengine_title(tab->doc);
    if (t && t[0]) copy_str(tab->title, sizeof(tab->title), t);
    g_dirty = 1;
}

/* ------------------------------------------------------------------ */
/* JavaScript host integration (browser_js.h)                          */
/* ------------------------------------------------------------------ */
#define LS_MAX 64
typedef struct {
    char origin[96];
    char key[64];
    char value[256];
    int  used;
} ls_entry_t;
static ls_entry_t g_ls[LS_MAX];
static int g_ls_loaded = 0;

static void ls_load(void) {
    if (g_ls_loaded) return;
    g_ls_loaded = 1;
    char path[220];
    path_join(path, sizeof(path), g_browser_dir, "localstorage.ini");
    void* raw = NULL; size_t len = 0;
    if (bsys_read_file(path, &raw, &len, 131072) != 0) return;
    char* p = (char*)raw;
    char* end = p + len;
    int count = 0;
    while (p < end && count < LS_MAX) {
        char* nl = p;
        while (nl < end && *nl != '\n' && *nl != '\r') ++nl;
        char* next = nl;
        while (next < end && (*next == '\n' || *next == '\r')) ++next;
        char* t1 = p; while (t1 < nl && *t1 != '\t') ++t1;
        char* t2 = t1 < nl ? t1 + 1 : t1; while (t2 < nl && *t2 != '\t') ++t2;
        if (t1 < nl && t2 < nl) {
            ls_entry_t* e = &g_ls[count];
            memset(e, 0, sizeof(*e));
            size_t n1 = (size_t)(t1 - p), n2 = (size_t)(t2 - t1 - 1), n3 = (size_t)(nl - t2 - 1);
            if (n1 >= sizeof(e->origin)) n1 = sizeof(e->origin) - 1;
            if (n2 >= sizeof(e->key)) n2 = sizeof(e->key) - 1;
            if (n3 >= sizeof(e->value)) n3 = sizeof(e->value) - 1;
            memcpy(e->origin, p, n1); e->origin[n1] = 0;
            memcpy(e->key, t1 + 1, n2); e->key[n2] = 0;
            memcpy(e->value, t2 + 1, n3); e->value[n3] = 0;
            e->used = 1;
            count++;
        }
        p = next;
    }
    free(raw);
}

static void ls_save(void) {
    char path[220];
    path_join(path, sizeof(path), g_browser_dir, "localstorage.ini");
    char* buf = (char*)malloc(65536);
    if (!buf) return;
    size_t len = 0;
    for (int i = 0; i < LS_MAX; ++i) {
        if (!g_ls[i].used) continue;
        int n = snprintf(buf + len, 65536 - len, "%s\t%s\t%s\n",
                         g_ls[i].origin, g_ls[i].key, g_ls[i].value);
        if (n <= 0 || (size_t)n >= 65536 - len) break;
        len += (size_t)n;
    }
    (void)bsys_write_file(path, buf, len);
    free(buf);
}

static int js_storage_get(void* user, const char* origin, const char* key,
                          char* out, size_t cap) {
    (void)user;
    if (!origin || !key || !out || !cap) return 0;
    ls_load();
    for (int i = 0; i < LS_MAX; ++i) {
        if (g_ls[i].used && strcmp(g_ls[i].origin, origin) == 0 &&
            strcmp(g_ls[i].key, key) == 0) {
            copy_str(out, cap, g_ls[i].value);
            return 1;
        }
    }
    out[0] = 0;
    return 0;
}

static void js_storage_set(void* user, const char* origin, const char* key,
                           const char* value) {
    (void)user;
    if (!origin || !key) return;
    ls_load();
    int slot = -1;
    for (int i = 0; i < LS_MAX; ++i) {
        if (g_ls[i].used && strcmp(g_ls[i].origin, origin) == 0 &&
            strcmp(g_ls[i].key, key) == 0) { slot = i; break; }
    }
    if (!value || !value[0]) {
        if (slot >= 0) g_ls[slot].used = 0;
        ls_save();
        return;
    }
    if (slot < 0) {
        for (int i = 0; i < LS_MAX; ++i) if (!g_ls[i].used) { slot = i; break; }
        if (slot < 0) return;
        memset(&g_ls[slot], 0, sizeof(g_ls[slot]));
        g_ls[slot].used = 1;
    }
    copy_str(g_ls[slot].origin, sizeof(g_ls[slot].origin), origin);
    copy_str(g_ls[slot].key, sizeof(g_ls[slot].key), key);
    copy_str(g_ls[slot].value, sizeof(g_ls[slot].value), value);
    ls_save();
}

static int js_fetch_cb(void* user, const char* method, const char* url,
                       const char* body, size_t body_len,
                       char** out_body, size_t* out_len, int* out_status) {
    (void)user;
    if (!url) return -1;
    bnet_request_t req;
    bnet_request_init(&req);
    req.timeout_ms = 8000;
    req.follow_redirects = 1;
    if (method && (strcmp(method, "POST") == 0 || strcmp(method, "post") == 0)) {
        req.method = BNET_METHOD_POST;
        req.body = body;
        req.body_len = body_len;
        req.post_content_type = "application/x-www-form-urlencoded";
    }
    uint8_t* buf = NULL;
    size_t len = 0;
    int rc = bnet_fetch(url, &req, &buf, &len);
    if (rc != BNET_OK) {
        if (buf) bnet_free(buf);
        return -1;
    }
    if (out_body) *out_body = (char*)buf;
    if (out_len) *out_len = len;
    if (out_status) *out_status = req.status;
    return 0;
}

static void js_navigate_cb(void* user, const char* url) {
    tab_t* tab = (tab_t*)user;
    if (tab && url && url[0]) tab_load(tab, url);
}

static void js_alert_cb(void* user, const char* message) {
    (void)user;
    if (message) flash_status(message);
}

static void js_log_cb(void* user, const char* text) {
    (void)user;
    if (text) pxe_debug_log(text);
}

static uint32_t js_now_ms_cb(void* user) {
    (void)user;
    return (uint32_t)(now_ns() / 1000000ULL);
}

static void tab_js_init(tab_t* tab) {
    memset(&tab->js_host, 0, sizeof(tab->js_host));
    tab->js_host.user = tab;
    tab->js_host.fetch = js_fetch_cb;
    tab->js_host.navigate = js_navigate_cb;
    tab->js_host.alert = js_alert_cb;
    tab->js_host.log = js_log_cb;
    tab->js_host.storage_get = js_storage_get;
    tab->js_host.storage_set = js_storage_set;
    tab->js_host.now_ms = js_now_ms_cb;
}

static void tab_js_start(tab_t* tab) {
    if (!tab || !tab->doc) return;
    if (tab->js) bjs_destroy(tab->js);
    tab_js_init(tab);
    tab->js = bjs_create(tab->doc, tab->active_url, &tab->js_host);
    if (!tab->js) return;
    (void)bjs_run_document_scripts(tab->js);
    if (bjs_dom_dirty(tab->js)) {
        bjs_clear_dom_dirty(tab->js);
        tab_doc_changed(tab);
    }
}

static void tab_js_tick(tab_t* tab) {
    if (!tab || !tab->js) return;
    if (!bjs_has_pending_timers(tab->js)) return;
    bjs_tick(tab->js, (uint32_t)(now_ns() / 1000000ULL));
    if (bjs_dom_dirty(tab->js)) {
        bjs_clear_dom_dirty(tab->js);
        tab_doc_changed(tab);
    }
}

static int tab_js_event(tab_t* tab, bnode_t* target, const char* type) {
    if (!tab || !tab->js || !target) return 0;
    int prevented = bjs_dispatch_event(tab->js, target, type);
    if (bjs_dom_dirty(tab->js)) {
        bjs_clear_dom_dirty(tab->js);
        tab_doc_changed(tab);
    }
    return prevented;
}

static int fetch_page_sync(const char* url, uint8_t** body, size_t* len,
                           char* content_type, size_t ct_cap) {
    bnet_request_t req;
    bnet_request_init(&req);
    req.timeout_ms = 7000;
    req.follow_redirects = 1;
    int rc = bnet_fetch(url, &req, body, len);
    if (content_type && ct_cap) copy_str(content_type, ct_cap, req.content_type);
    return rc;
}

static void browser_show_message(tab_t* tab, const char* title, const char* message) {
    char html[2048];
    snprintf(html, sizeof(html),
             "<!doctype html><html><head><title>%s</title><style>"
             "body{margin:0;padding:36px;background:#f4f6fb;color:#1b2436;font-family:sans-serif}"
             "h1{font-size:24px;color:#b91c1c;margin:0 0 12px 0}p{font-size:14px;line-height:1.6}"
             "</style></head><body><h1>%s</h1><p>%s</p></body></html>",
             title ? title : "Neko Browse", title ? title : "Neko Browse",
             message ? message : "");
    tab_free_doc(tab);
    tab->doc = bengine_parse(html, strlen(html), tab->active_url[0] ? tab->active_url : "about:blank");
    tab->scroll_y = 0;
    if (tab->doc) {
        copy_str(tab->title, sizeof(tab->title), title ? title : "Neko Browse");
        tab_doc_changed(tab);
    }
}

static void browser_download_bytes(const char* url, const uint8_t* data, size_t len) {
    if (g_download_count >= MAX_DOWNLOADS) {
        flash_status("Download list is full");
        return;
    }
    download_item_t* d = &g_downloads[g_download_count];
    memset(d, 0, sizeof(*d));
    copy_str(d->url, sizeof(d->url), url);
    const char* base = strrchr(url, '/');
    base = base ? base + 1 : url;
    char safe[100];
    int n = 0;
    for (const char* p = base; *p && n < 90; ++p) {
        char c = *p;
        if (c == '?' || c == '#') break;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '"' ||
            c == '<' || c == '>' || c == '|') c = '_';
        safe[n++] = c;
    }
    if (n == 0) { safe[0] = 'd'; safe[1] = 'o'; safe[2] = 'w'; safe[3] = 'n';
                  safe[4] = 'l'; safe[5] = 'o'; safe[6] = 'a'; safe[7] = 'd';
                  safe[8] = '.'; safe[9] = 'b'; safe[10] = 'i'; safe[11] = 'n'; n = 12; }
    safe[n] = 0;
    if (!strchr(safe, '.')) {
        if (n < 88) { safe[n++] = '.'; safe[n++] = 'b'; safe[n++] = 'i'; safe[n++] = 'n'; safe[n] = 0; }
    }
    copy_str(d->name, sizeof(d->name), safe);
    char path[260];
    path_join(path, sizeof(path), g_downloads_dir, safe);
    if (bsys_write_file(path, data, len) != 0) {
        flash_status("Download failed: disk write error");
        return;
    }
    copy_str(d->path, sizeof(d->path), path);
    d->state = BNET_DL_DONE;
    d->received = len;
    d->total = (int64_t)len;
    g_download_count++;
    char msg[200];
    snprintf(msg, sizeof(msg), "Downloaded %u bytes to %s", (unsigned)len, path);
    flash_status(msg);
}

static void browser_parse_document(tab_t* tab, const uint8_t* body, size_t len,
                                   const char* url, const char* content_type) {
    tab_free_doc(tab);
    copy_str(tab->active_url, sizeof(tab->active_url), url);
    copy_str(tab->url, sizeof(tab->url), url);
    tab->scroll_y = 0;
    tab->doc = bengine_parse((const char*)body, len, url);
    if (!tab->doc) {
        browser_show_message(tab, "Out of memory", "The page could not be parsed.");
        return;
    }
    /* Stylesheets (synchronous, bounded). */
    b_url_t css[BENGINE_MAX_STYLESHEETS];
    int ncss = bengine_collect_stylesheets(tab->doc, css, 12);
    for (int i = 0; i < ncss; ++i) {
        uint8_t* cb = NULL; size_t clen = 0; char ctype[64] = "";
        if (fetch_page_sync(css[i].url, &cb, &clen, ctype, sizeof(ctype)) == BNET_OK && cb) {
            /* bengine_add_stylesheet expects NUL terminated text */
            char* text = (char*)malloc(clen + 1);
            if (text) {
                memcpy(text, cb, clen);
                text[clen] = 0;
                bengine_add_stylesheet(tab->doc, text, css[i].url);
                free(text);
            }
            bnet_free(cb);
        }
    }
    /* Images (synchronous, bounded). */
    b_url_t imgs[BENGINE_MAX_IMAGES];
    int nimg = bengine_collect_images(tab->doc, imgs, 24);
    for (int i = 0; i < nimg; ++i) {
        if (strncmp(imgs[i].url, "data:", 5) == 0) {
            (void)bengine_set_image(tab->doc, imgs[i].url, NULL, 0);
            continue;
        }
        uint8_t* ib = NULL; size_t ilen = 0; char itype[64] = "";
        if (fetch_page_sync(imgs[i].url, &ib, &ilen, itype, sizeof(itype)) == BNET_OK && ib) {
            (void)bengine_set_image(tab->doc, imgs[i].url, ib, ilen);
            bnet_free(ib);
        }
    }
    const char* title = bengine_title(tab->doc);
    if (title && title[0]) copy_str(tab->title, sizeof(tab->title), title);
    (void)content_type;
    tab_doc_changed(tab);
    tab_js_start(tab);
}

static void tab_fetch_done(tab_t* tab) {
    fetch_task_t* t = tab->task;
    if (!t) return;
    int state = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    if (state == 0) return;
    tab->task = NULL;
    if (t->tid) (void)pxe_thread_join(t->tid, NULL);
    tab->loading = 0;
    if (t->rc != BNET_OK) {
        char msg[300];
        snprintf(msg, sizeof(msg), "%s (%s)",
                 t->req.error[0] ? t->req.error : bnet_strerror(t->rc),
                 t->url);
        if (g_tab_count > 0) {
            browser_show_message(tab, t->rc == BNET_ERR_CERT ?
                                 "Certificate verification failed" : "Page failed to load", msg);
        }
        snprintf(tab->status, sizeof(tab->status), "Error: %s", t->req.error[0] ? t->req.error : bnet_strerror(t->rc));
        g_dirty = 1;
    } else {
        int status = t->req.status;
        char status_line[160];
        snprintf(status_line, sizeof(status_line), "HTTP %d %s%s | %u bytes",
                 status, t->req.final_url[0] ? t->req.final_url : t->url,
                 t->req.reused_connection ? " (keep-alive)" : "",
                 (unsigned)t->body_len);
        copy_str(tab->status, sizeof(tab->status), status_line);
        const char* ct = t->req.content_type;
        int is_html = 0;
        if (!ct[0]) is_html = 1;
        else if (strstr(ct, "text/html") || strstr(ct, "application/xhtml")) is_html = 1;
        else if (strstr(ct, "text/plain")) is_html = 1;
        if (is_html && t->body) {
            copy_str(tab->active_url, sizeof(tab->active_url), t->req.final_url);
            copy_str(tab->url, sizeof(tab->url), t->req.final_url);
            browser_parse_document(tab, t->body, t->body_len, t->req.final_url, ct);
            if (status == 200 && t->body_len > 0 && !tab->rendered_log) {
                pxe_debug_log("[BROWSE] HTTP HTML rendered");
                tab->rendered_log = 1;
            }
            history_append(t->req.final_url, tab->title);
        } else if (t->body) {
            /* Non-renderable content: save into Downloads. */
            browser_download_bytes(t->req.final_url, t->body, t->body_len);
            char msg[200];
            snprintf(msg, sizeof(msg), "Downloaded content to %s", g_downloads_dir);
            browser_show_message(tab, "Download", msg);
        }
    }
    if (t->body) bnet_free(t->body);
    if (t->post_body) free(t->post_body);
    free(t);
    g_dirty = 1;
}

static void tab_load_ex(tab_t* tab, const char* address, int method,
                        const void* post_body, size_t post_len,
                        const char* content_type, int record_history) {
    if (tab->task) return;
    char url[BNET_MAX_URL];
    copy_str(url, sizeof(url), address);
    if (!url[0]) {
        browser_parse_document(tab, (const uint8_t*)home_html, strlen(home_html),
                               "neko://home", "text/html; charset=utf-8");
        copy_str(tab->active_url, sizeof(tab->active_url), "");
        copy_str(tab->url, sizeof(tab->url), "");
        return;
    }
    if (!strstr(url, "://")) {
        char tmp[BNET_MAX_URL];
        snprintf(tmp, sizeof(tmp), "http://%s", url);
        copy_str(url, sizeof(url), tmp);
    }
    bnet_url_t parsed;
    if (bnet_url_parse(url, &parsed) != BNET_OK) {
        browser_show_message(tab, "Invalid address", "Enter an http:// or https:// URL.");
        return;
    }
    fetch_task_t* t = (fetch_task_t*)calloc(1, sizeof(*t));
    if (!t) { browser_show_message(tab, "Out of memory", "Cannot start a network request."); return; }
    copy_str(t->url, sizeof(t->url), url);
    bnet_request_init(&t->req);
    t->req.method = method;
    t->req.timeout_ms = BNET_DEFAULT_TIMEOUT_MS;
    t->req.follow_redirects = 1;
    t->req.cancel_user = t;
    t->req.is_canceled = fetch_is_canceled;
    if (method == BNET_METHOD_POST && post_body && post_len) {
        t->post_body = (uint8_t*)malloc(post_len);
        if (!t->post_body) { free(t); browser_show_message(tab, "Out of memory", "Cannot start a POST request."); return; }
        memcpy(t->post_body, post_body, post_len);
        t->req.body = t->post_body;
        t->req.body_len = post_len;
        t->req.post_content_type = content_type && content_type[0] ? content_type : "application/x-www-form-urlencoded";
    }
    tab->task = t;
    tab->loading = 1;
    tab->rendered_log = 0;
    copy_str(tab->url, sizeof(tab->url), url);
    if (record_history) {
        /* Reserve history at load completion (redirects resolve final URL). */
    }
    copy_str(tab->status, sizeof(tab->status), "Loading...");
    if (pxe_thread_create_ex(&t->tid, fetch_thread_main, t, 256 * 1024, NULL) != 0) {
        tab->task = NULL;
        tab->loading = 0;
        free(t);
        browser_show_message(tab, "Thread error", "Unable to start network worker.");
        return;
    }
    g_dirty = 1;
}

static void tab_load(tab_t* tab, const char* address) {
    if (!address) address = "";
    if (strcmp(address, tab->active_url) != 0 && tab->hist_pos + 1 < MAX_HISTORY &&
        address[0]) {
        /* push new entry after current position */
        int next = tab->hist_pos + 1;
        if (tab->hist_count > next) tab->hist_count = next;
        copy_str(tab->hist_url[tab->hist_count], sizeof(tab->hist_url[0]), address);
        copy_str(tab->hist_title[tab->hist_count], sizeof(tab->hist_title[0]), address);
        tab->hist_count++;
        tab->hist_pos = tab->hist_count - 1;
    }
    tab_load_ex(tab, address, BNET_METHOD_GET, NULL, 0, NULL, 0);
}

static void tab_go_history(tab_t* tab, int delta) {
    if (tab->task) return;
    int pos = tab->hist_pos + delta;
    if (pos < 0 || pos >= tab->hist_count) return;
    tab->hist_pos = pos;
    tab_load_ex(tab, tab->hist_url[pos], BNET_METHOD_GET, NULL, 0, NULL, 0);
}

static void tab_submit_form(tab_t* tab, bnode_t* form, bnode_t* submitter) {
    if (!tab->doc || tab->task) return;
    if (form && tab->js && tab_js_event(tab, form, "submit")) return;
    bengine_submit_t sub;
    if (bengine_form_submit(tab->doc, form, submitter, &sub) != 0) return;
    if (strcmp(sub.method, "POST") == 0) {
        tab_load_ex(tab, sub.url, BNET_METHOD_POST, sub.data, sub.data_len,
                    sub.content_type, 0);
    } else {
        tab_load(tab, sub.url);
    }
    bengine_submit_free(&sub);
}

static void tab_create(const char* address) {
    if (g_tab_count >= MAX_TABS) { flash_status("Tab limit reached"); return; }
    int i = g_tab_count++;
    memset(&g_tabs[i], 0, sizeof(g_tabs[i]));
    g_active = i;
    g_dirty = 1;
    if (address && address[0]) tab_load(&g_tabs[i], address);
    else {
        copy_str(g_tabs[i].hist_url[0], sizeof(g_tabs[i].hist_url[0]), "");
        g_tabs[i].hist_count = 1;
        g_tabs[i].hist_pos = 0;
        tab_load_ex(&g_tabs[i], "", BNET_METHOD_GET, NULL, 0, NULL, 0);
    }
}

static void tab_close(int idx) {
    if (idx < 0 || idx >= g_tab_count) return;
    if (g_tabs[idx].task) { flash_status("Wait for the page to finish loading"); return; }
    tab_free_doc(&g_tabs[idx]);
    if (idx < g_tab_count - 1)
        memmove(&g_tabs[idx], &g_tabs[idx + 1], (size_t)(g_tab_count - idx - 1) * sizeof(tab_t));
    g_tab_count--;
    if (g_tab_count <= 0) { g_running = 0; return; }
    if (g_active >= g_tab_count) g_active = g_tab_count - 1;
    if (g_active > idx) g_active--;
    g_dirty = 1;
}

/* ------------------------------------------------------------------ */
/* Rendering                                                           */
/* ------------------------------------------------------------------ */
static void draw_button(int x, int y, int w, int h, const char* label, int active) {
    pxe_fill_rect(&g_surf, x, y, w, h, active ? COL_ACCENT : COL_WHITE);
    pxe_draw_rect(&g_surf, x, y, w, h, COL_BORDER);
    int tw = pxe_text_width(label);
    pxe_draw_text(&g_surf, x + (w - tw) / 2, y + (h - 14) / 2, label, active ? COL_WHITE : COL_INK);
}

static void draw_tabs(void) {
    pxe_fill_rect(&g_surf, 0, 0, g_surf.width, TABS_H, COL_TAB);
    int x = 0;
    int tw = 150;
    for (int i = 0; i < g_tab_count; ++i) {
        tab_t* tab = &g_tabs[i];
        int active = (i == g_active);
        pxe_fill_rect(&g_surf, x, 0, tw, TABS_H, active ? COL_TAB_ACTIVE : COL_TAB);
        pxe_draw_rect(&g_surf, x, 0, tw, TABS_H, COL_BORDER);
        char label[120];
        const char* name = tab->loading ? "Loading..." :
                           (tab->title[0] ? tab->title : (tab->url[0] ? tab->url : "New Tab"));
        /* simple clipping by chars */
        int maxchars = (tw - 28) / 8;
        int n = (int)strlen(name);
        if (n > maxchars) n = maxchars;
        memcpy(label, name, (size_t)n);
        label[n] = 0;
        pxe_draw_text(&g_surf, x + 6, 4, label, active ? COL_INK : COL_MUTED);
        pxe_draw_text(&g_surf, x + tw - 16, 4, "x", COL_MUTED);
        x += tw;
    }
    if (g_tab_count < MAX_TABS) {
        pxe_fill_rect(&g_surf, x, 0, 28, TABS_H, COL_TAB);
        pxe_draw_text(&g_surf, x + 8, 4, "+", COL_INK);
    }
}

static int nav_button_x(int index) {
    static const int widths[4] = {30, 30, 46, 46};
    int x = 4;
    for (int i = 0; i < index; ++i) x += widths[i] + 3;
    return x;
}

static int nav_button_w(int index) {
    static const int widths[4] = {30, 30, 46, 46};
    return widths[index];
}

static int addr_box_x(void) { return nav_button_x(4); }
static int addr_box_w(void) { return g_surf.width - addr_box_x() - 3 * 36 - 10; }
static int right_btn_x(int index) { return g_surf.width - (3 - index) * 36 - 6; }

static void draw_nav(void) {
    pxe_fill_rect(&g_surf, 0, TABS_H, g_surf.width, NAV_H, COL_TOOL);
    pxe_draw_hline(&g_surf, 0, TABS_H + NAV_H - 1, g_surf.width, COL_BORDER);
    tab_t* tab = &g_tabs[g_active];
    const char* labels[4] = {"<", ">", "Reload", "Home"};
    for (int i = 0; i < 4; ++i) {
        int enabled = 1;
        if (i == 0) enabled = tab->hist_pos > 0;
        if (i == 1) enabled = tab->hist_pos + 1 < tab->hist_count;
        int x = nav_button_x(i), w = nav_button_w(i);
        pxe_fill_rect(&g_surf, x, TABS_H + 3, w, NAV_H - 7, COL_WHITE);
        pxe_draw_rect(&g_surf, x, TABS_H + 3, w, NAV_H - 7, COL_BORDER);
        int tw = pxe_text_width(labels[i]);
        pxe_draw_text(&g_surf, x + (w - tw) / 2, TABS_H + 9, labels[i], enabled ? COL_INK : COL_MUTED);
    }
    int ax = addr_box_x(), aw = addr_box_w();
    if (aw < 80) aw = 80;
    pxe_fill_rect(&g_surf, ax, TABS_H + 3, aw, NAV_H - 7, COL_WHITE);
    pxe_draw_rect(&g_surf, ax, TABS_H + 3, aw, NAV_H - 7, g_addr_focus ? COL_ACCENT : COL_BORDER);
    char text[BNET_MAX_URL + 2];
    const char* src = g_addr_focus ? g_addr_edit : (tab->url[0] ? tab->url : "");
    if (!src[0]) src = "Enter an http:// or https:// address";
    int maxchars = (aw - 14) / 8;
    if (maxchars < 4) maxchars = 4;
    int n = (int)strlen(src);
    int start = 0;
    if (n > maxchars) { start = g_addr_focus ? g_addr_cursor - maxchars + 2 : n - maxchars; if (start < 0) start = 0; }
    int copy = n - start;
    if (copy > maxchars) copy = maxchars;
    memcpy(text, src + start, (size_t)copy);
    text[copy] = 0;
    pxe_draw_text(&g_surf, ax + 6, TABS_H + 9, text, (g_addr_focus || tab->url[0]) ? COL_INK : COL_MUTED);
    if (g_addr_focus) {
        int cx = ax + 6 + (g_addr_cursor - start) * 8;
        if (cx < ax + 4) cx = ax + 4;
        if (cx > ax + aw - 6) cx = ax + aw - 6;
        pxe_draw_vline(&g_surf, cx, TABS_H + 7, NAV_H - 15, COL_ACCENT);
    }
    const char* rlabels[3] = {"*", "B", "D"};
    (void)rlabels;
    draw_button(right_btn_x(0), TABS_H + 4, 30, NAV_H - 9,
                is_bookmarked(tab->active_url) ? "*" : "+", is_bookmarked(tab->active_url));
    draw_button(right_btn_x(1), TABS_H + 4, 30, NAV_H - 9, "BM", g_bookmarks_open);
    draw_button(right_btn_x(2), TABS_H + 4, 30, NAV_H - 9, "DL", g_downloads_open);
}

static void draw_status(void) {
    int y = g_surf.height - STATUS_H;
    pxe_fill_rect(&g_surf, 0, y, g_surf.width, STATUS_H, COL_TOOL);
    pxe_draw_hline(&g_surf, 0, y, g_surf.width, COL_BORDER);
    tab_t* tab = &g_tabs[g_active];
    char line[220];
    if (g_status_flash_ms > 0 && g_status_flash[0]) copy_str(line, sizeof(line), g_status_flash);
    else if (tab->find_open) {
        snprintf(line, sizeof(line), "Find: %s%s  (%s)",
                 tab->find_text, tab->find_len ? "" : "(type text)",
                 tab->find_result ? "found" : "not found");
    } else if (g_hover_url[0]) {
        snprintf(line, sizeof(line), "%s", g_hover_url);
    } else if (tab->loading) {
        snprintf(line, sizeof(line), "%s%s", tab->status, g_pc_spin ? " ." : " ..");
    } else if (tab->status[0]) {
        snprintf(line, sizeof(line), "%s", tab->status);
    } else {
        line[0] = 0;
    }
    if ((int)strlen(line) * 8 > g_surf.width - 16) {
        line[(g_surf.width - 16) / 8] = 0;
    }
    pxe_draw_text(&g_surf, 6, y + 3, line, COL_MUTED);
}

static void draw_bookmarks_menu(void) {
    if (!g_bookmarks_open) return;
    int rows = g_bookmark_count > 12 ? 12 : g_bookmark_count;
    int mw = 340;
    if (mw > g_surf.width - 8) mw = g_surf.width - 8;
    int mh = (rows + 1) * 18 + 6;
    int mx = g_surf.width - mw - 6;
    int my = TOP_H + 2;
    pxe_fill_rect(&g_surf, mx, my, mw, mh, COL_WHITE);
    pxe_draw_rect(&g_surf, mx, my, mw, mh, COL_INK);
    pxe_draw_text(&g_surf, mx + 6, my + 4, "Bookmarks", COL_INK);
    if (!g_bookmark_count) pxe_draw_text(&g_surf, mx + 12, my + 24, "(empty - press Ctrl+D to add)", COL_MUTED);
    for (int i = 0; i < rows; ++i) {
        char line[60];
        const char* t = g_bookmarks[i].title[0] ? g_bookmarks[i].title : g_bookmarks[i].url;
        int n = (int)strlen(t);
        int maxc = (mw - 16) / 8;
        if (n > maxc) n = maxc;
        memcpy(line, t, (size_t)n); line[n] = 0;
        pxe_draw_text(&g_surf, mx + 8, my + 24 + i * 18, line, COL_ACCENT);
    }
}

static void draw_downloads_menu(void) {
    if (!g_downloads_open) return;
    int rows = g_download_count > 10 ? 10 : g_download_count;
    int mw = 360;
    if (mw > g_surf.width - 8) mw = g_surf.width - 8;
    int mh = (rows + 1) * 18 + 8;
    int mx = g_surf.width - mw - 6;
    int my = TOP_H + 2;
    pxe_fill_rect(&g_surf, mx, my, mw, mh, COL_WHITE);
    pxe_draw_rect(&g_surf, mx, my, mw, mh, COL_INK);
    pxe_draw_text(&g_surf, mx + 6, my + 4, "Downloads", COL_INK);
    if (!g_download_count) pxe_draw_text(&g_surf, mx + 12, my + 24, "(no downloads)", COL_MUTED);
    for (int i = rows - 1; i >= 0; --i) {
        download_item_t* d = &g_downloads[i];
        char line[80];
        int pct = 0;
        if (d->total > 0) pct = (int)((d->received * 100) / (uint64_t)d->total);
        snprintf(line, sizeof(line), "%s  %s%s", d->name,
                 d->state == BNET_DL_DONE ? "done" : d->state == BNET_DL_FAILED ? "failed" :
                 d->state == BNET_DL_CANCELED ? "canceled" : "downloading",
                 d->total > 0 ? "" : "");
        if ((int)strlen(line) > (mw - 16) / 8) line[(mw - 16) / 8] = 0;
        pxe_draw_text(&g_surf, mx + 8, my + 24 + (rows - 1 - i) * 18, line,
                      d->state == BNET_DL_DONE ? COL_OK : COL_INK);
        (void)pct;
    }
}

static void draw_bookmarks_menu_for_hit(int* mx, int* my, int* rows) {
    *rows = g_bookmark_count > 12 ? 12 : g_bookmark_count;
    int mw = 340;
    if (mw > g_surf.width - 8) mw = g_surf.width - 8;
    *mx = g_surf.width - mw - 6;
    *my = TOP_H + 2;
}

static void render(void) {
    if (!g_surf.pixels) return;
    pxe_fill_rect(&g_surf, 0, 0, g_surf.width, g_surf.height, COL_BG);
    int page_h = g_surf.height - TOP_H - STATUS_H;
    if (page_h < 1) page_h = 1;
    int page_w = g_surf.width - BROWSER_SB_W;
    if (page_w < 1) page_w = 1;
    tab_t* tab = &g_tabs[g_active];
    if (tab->doc) {
        uint32_t* pixels = (uint32_t*)g_surf.pixels + (size_t)TOP_H * (size_t)g_surf.stride;
        bengine_render(tab->doc, pixels, g_surf.stride, page_w, page_h, tab->scroll_y);
    } else {
        pxe_fill_rect(&g_surf, 0, TOP_H, page_w, page_h, COL_WHITE);
        pxe_draw_text(&g_surf, 24, TOP_H + 24, tab->loading ? "Loading page..." : "No page loaded", COL_MUTED);
    }
    draw_page_scrollbar(tab);
    draw_tabs();
    draw_nav();
    draw_status();
    draw_bookmarks_menu();
    draw_downloads_menu();
    (void)pxe_win_swap_buffer(g_wid, &g_surf);
    (void)pxe_win_present(g_wid);
    g_dirty = 0;
}

/* ------------------------------------------------------------------ */
/* Input handling                                                      */
/* ------------------------------------------------------------------ */
static void addr_begin_edit(void) {
    tab_t* tab = &g_tabs[g_active];
    copy_str(g_addr_edit, sizeof(g_addr_edit), tab->url);
    g_addr_len = (int)strlen(g_addr_edit);
    g_addr_cursor = g_addr_len;
    g_addr_focus = 1;
    (void)pxe_ime_set_cursor_pos(0, 0);
    g_dirty = 1;
}

static void addr_append(const char* text) {
    if (!text) return;
    size_t n = strlen(text);
    size_t total = (size_t)g_addr_cursor + n;
    if (total >= sizeof(g_addr_edit)) return;
    memmove(g_addr_edit + g_addr_cursor + n, g_addr_edit + g_addr_cursor,
            (size_t)g_addr_len - (size_t)g_addr_cursor + 1);
    memcpy(g_addr_edit + g_addr_cursor, text, n);
    g_addr_cursor += (int)n;
    g_addr_len += (int)n;
    g_dirty = 1;
}

static void addr_backspace(void) {
    if (g_addr_cursor <= 0) return;
    int remove = 1;
    while (remove < g_addr_cursor &&
           ((unsigned char)g_addr_edit[g_addr_cursor - remove] & 0xC0) == 0x80) remove++;
    memmove(g_addr_edit + g_addr_cursor - remove, g_addr_edit + g_addr_cursor,
            (size_t)(g_addr_len - g_addr_cursor + 1));
    g_addr_cursor -= remove;
    g_addr_len -= remove;
    g_dirty = 1;
}

static void addr_commit(void) {
    g_addr_focus = 0;
    char url[BNET_MAX_URL];
    copy_str(url, sizeof(url), g_addr_edit);
    g_addr_edit[0] = 0; g_addr_len = 0; g_addr_cursor = 0;
    if (url[0]) tab_load(&g_tabs[g_active], url);
    else g_dirty = 1;
}

static void page_scroll_by(tab_t* tab, int delta) {
    if (!tab->doc) return;
    int content_h = bengine_content_height(tab->doc);
    int view_h = g_surf.height - TOP_H - STATUS_H;
    int max_scroll = content_h - view_h;
    if (max_scroll < 0) max_scroll = 0;
    tab->scroll_y += delta;
    if (tab->scroll_y < 0) tab->scroll_y = 0;
    if (tab->scroll_y > max_scroll) tab->scroll_y = max_scroll;
    g_dirty = 1;
}

static void scrollbar_thumb_geom(tab_t* tab, int* out_x, int* out_y, int* out_w,
                                 int* out_h, int* out_view_h, int* out_max_scroll) {
    int view_h = g_surf.height - TOP_H - STATUS_H;
    if (view_h < 1) view_h = 1;
    int content_h = (tab && tab->doc) ? bengine_content_height(tab->doc) : view_h;
    int max_scroll = content_h - view_h;
    if (max_scroll < 0) max_scroll = 0;
    int thumb_h = view_h;
    if (content_h > view_h && content_h > 0) {
        thumb_h = (int)(((int64_t)view_h * (int64_t)view_h) / content_h);
        if (thumb_h < 24) thumb_h = 24;
        if (thumb_h > view_h) thumb_h = view_h;
    }
    int track_h = view_h - thumb_h;
    int thumb_y = TOP_H;
    if (max_scroll > 0 && track_h > 0) {
        thumb_y = TOP_H + (int)(((int64_t)track_h * (int64_t)(tab ? tab->scroll_y : 0)) / max_scroll);
    }
    *out_x = g_surf.width - BROWSER_SB_W;
    *out_y = thumb_y;
    *out_w = BROWSER_SB_W;
    *out_h = thumb_h;
    *out_view_h = view_h;
    *out_max_scroll = max_scroll;
}

static void draw_page_scrollbar(tab_t* tab) {
    int page_w = g_surf.width - BROWSER_SB_W;
    if (page_w < 1) return;
    int page_h = g_surf.height - TOP_H - STATUS_H;
    if (page_h < 1) return;
    pxe_fill_rect(&g_surf, page_w, TOP_H, BROWSER_SB_W, page_h, COL_TOOL);
    pxe_draw_vline(&g_surf, page_w, TOP_H, page_h, COL_BORDER);
    int tx, ty, tw, th, vh, ms;
    scrollbar_thumb_geom(tab, &tx, &ty, &tw, &th, &vh, &ms);
    if (ms <= 0) return;
    pxe_fill_rect(&g_surf, tx + 2, TOP_H + 1, tw - 4, page_h - 2, 0xD7DEE7u);
    pxe_fill_rect(&g_surf, tx + 2, ty, tw - 4, th, 0x9AA8B8u);
    pxe_draw_rect(&g_surf, tx + 2, ty, tw - 4, th, COL_MUTED);
}

static void page_find_eval(tab_t* tab) {
    if (!tab->doc || !tab->find_text[0]) { tab->find_result = 0; return; }
    char* text = bengine_get_text_content(bengine_document_node(tab->doc));
    tab->find_result = 0;
    if (text) {
        if (strstr(text, tab->find_text)) tab->find_result = 1;
        bengine_free_string(text);
    }
    g_dirty = 1;
}

static void page_mouse_down(tab_t* tab, int x, int y) {
    if (!tab->doc || y < TOP_H || y >= g_surf.height - STATUS_H) return;
    bhit_result_t hit;
    memset(&hit, 0, sizeof(hit));
    int flags = bengine_mouse_down(tab->doc, x, y - TOP_H, tab->scroll_y, &hit);
    if (hit.target) {
        if (tab_js_event(tab, hit.target, "mousedown")) {
            if (flags & BENGINE_MOUSE_CHANGED) tab_doc_changed(tab);
            return;
        }
    }
    if (hit.target && tab_js_event(tab, hit.target, "click")) {
        if (flags & BENGINE_MOUSE_CHANGED) tab_doc_changed(tab);
        return;
    }
    if (hit.target && (flags & BENGINE_MOUSE_CHANGED)) {
        (void)tab_js_event(tab, hit.target, "change");
        (void)tab_js_event(tab, hit.target, "input");
    }
    if (flags & BENGINE_MOUSE_SUBMIT) {
        bnode_t* submitter = hit.submitter ? hit.submitter : bengine_pending_submitter(tab->doc);
        tab_submit_form(tab, hit.form, submitter);
        return;
    }
    if (hit.link && hit.href[0]) {
        char resolved[BNET_MAX_URL];
        if (bnet_resolve_url(tab->active_url, hit.href, resolved, sizeof(resolved)) == BNET_OK)
            tab_load(tab, resolved);
        else
            tab_load(tab, hit.href);
        return;
    }
    if (flags & BENGINE_MOUSE_CHANGED) tab_doc_changed(tab);
    g_dirty = 1;
}

static void page_key(tab_t* tab, const pxe_event_t* ev) {
    if (!tab->doc) return;
    int key = ev->key;
    if (key == PXE_KEY_F5) { tab->rendered_log = 0; if (tab->active_url[0]) tab_load(tab, tab->active_url); return; }
    if (key == PXE_KEY_ESC) {
        if (tab->find_open) { tab->find_open = 0; g_dirty = 1; return; }
    }
    int mapped = -1;
    const char* utf8 = NULL;
    char one[2] = {0, 0};
    if (key == PXE_KEY_ENTER) mapped = BENGINE_KEY_ENTER;
    else if (key == PXE_KEY_TAB) mapped = BENGINE_KEY_TAB;
    else if (key == PXE_KEY_ESC) mapped = BENGINE_KEY_ESC;
    else if (key == PXE_KEY_BACKSPACE) mapped = BENGINE_KEY_BACKSPACE;
    else if (key == PXE_KEY_DELETE) mapped = BENGINE_KEY_DELETE;
    else if (key == PXE_KEY_LEFT) mapped = BENGINE_KEY_LEFT;
    else if (key == PXE_KEY_RIGHT) mapped = BENGINE_KEY_RIGHT;
    else if (key == PXE_KEY_UP) mapped = BENGINE_KEY_UP;
    else if (key == PXE_KEY_DOWN) mapped = BENGINE_KEY_DOWN;
    else if (key == PXE_KEY_HOME) mapped = BENGINE_KEY_HOME;
    else if (key == PXE_KEY_END) mapped = BENGINE_KEY_END;
    else if (key == PXE_KEY_UTF8) { mapped = BENGINE_KEY_CHAR; utf8 = ev->text; }
    else if (key == ' ') { mapped = BENGINE_KEY_SPACE; }
    else if (key > 32 && key < 127) { one[0] = (char)key; mapped = BENGINE_KEY_CHAR; utf8 = one; }
    if (tab->find_open) {
        if (key == PXE_KEY_BACKSPACE) {
            if (tab->find_len > 0) tab->find_text[--tab->find_len] = 0;
            page_find_eval(tab);
        } else if (key == PXE_KEY_ENTER) page_find_eval(tab);
        else if (key == PXE_KEY_ESC) { tab->find_open = 0; g_dirty = 1; }
        else if (key == PXE_KEY_UTF8 && ev->text[0]) {
            size_t n = strlen(ev->text);
            if (tab->find_len + (int)n < (int)sizeof(tab->find_text) - 1) {
                memcpy(tab->find_text + tab->find_len, ev->text, n);
                tab->find_len += (int)n;
                tab->find_text[tab->find_len] = 0;
            }
        } else if (key > 32 && key < 127) {
            if (tab->find_len < (int)sizeof(tab->find_text) - 1) {
                tab->find_text[tab->find_len++] = (char)key;
                tab->find_text[tab->find_len] = 0;
            }
        }
        return;
    }
    if (tab->js) {
        bnode_t* focus = bengine_focused_node(tab->doc);
        bnode_t* target = focus ? focus : bengine_body_node(tab->doc);
        if (target && tab_js_event(tab, target, "keydown")) return;
    }
    if (mapped >= 0) {
        int res = bengine_key_input(tab->doc, mapped, utf8 ? utf8 : ev->text,
                                    (ev->modifiers & PXE_MOD_CTRL) != 0,
                                    (ev->modifiers & PXE_MOD_SHIFT) != 0);
        if (res & BENGINE_INPUT_SUBMIT) {
            bnode_t* focused = bengine_focused_node(tab->doc);
            bnode_t* form = focused ? bengine_owner_form(focused) : NULL;
            bnode_t* submitter = bengine_pending_submitter(tab->doc);
            if (!submitter && form) submitter = bengine_default_submitter(tab->doc, form);
            tab_submit_form(tab, form, submitter);
            return;
        }
        if (res & BENGINE_INPUT_CHANGED) {
            tab_doc_changed(tab);
            bnode_t* focus = bengine_focused_node(tab->doc);
            if (focus) (void)tab_js_event(tab, focus, "input");
        }
        else if (res & BENGINE_INPUT_HANDLED) g_dirty = 1;
        if (!(res & (BENGINE_INPUT_HANDLED | BENGINE_INPUT_CHANGED)) && !bengine_focused_node(tab->doc)) {
            if (key == PXE_KEY_DOWN) page_scroll_by(tab, 60);
            else if (key == PXE_KEY_UP) page_scroll_by(tab, -60);
            else if (key == PXE_KEY_PGDN) page_scroll_by(tab, (g_surf.height - TOP_H - STATUS_H) - 40);
            else if (key == PXE_KEY_PGUP) page_scroll_by(tab, -((g_surf.height - TOP_H - STATUS_H) - 40));
            else if (key == PXE_KEY_HOME) page_scroll_by(tab, -tab->scroll_y);
            else if (key == PXE_KEY_END) page_scroll_by(tab, 1000000);
        }
    }
    if (key == PXE_KEY_PGUP) page_scroll_by(tab, -((g_surf.height - TOP_H - STATUS_H) - 40));
    else if (key == PXE_KEY_PGDN) page_scroll_by(tab, (g_surf.height - TOP_H - STATUS_H) - 40);
}

static void open_downloads_panel(void) {
    g_downloads_open = !g_downloads_open;
    g_bookmarks_open = 0;
    g_dirty = 1;
}

static void handle_event(const pxe_event_t* ev) {
    tab_t* tab = &g_tabs[g_active];
    switch (ev->type) {
        case PXE_EV_CLOSE:
            g_running = 0;
            break;
        case PXE_EV_RESIZE:
            if (pxe_win_get_surface(g_wid, &g_surf) == 0 && tab->doc) tab_doc_changed(tab);
            g_dirty = 1;
            break;
        case PXE_EV_STATE_CHANGE:
            if (pxe_win_get_surface(g_wid, &g_surf) == 0 && tab->doc) tab_doc_changed(tab);
            g_dirty = 1;
            break;
        case PXE_EV_REDRAW:
            g_dirty = 1;
            break;
        case PXE_EV_ACTIVATE:
            if (ev->text[0]) tab_load(tab, ev->text);
            break;
        case PXE_EV_MOUSE_WHEEL: {
            int delta = ev->arg0 > 0 ? -72 : 72;
            if (ev->modifiers & PXE_MOD_SHIFT) delta = -delta;
            page_scroll_by(tab, delta);
            break;
        }
        case PXE_EV_MOUSE_UP:
            g_sb_dragging = 0;
            break;
        case PXE_EV_MOUSE_MOVE:
            if (g_sb_dragging && (ev->buttons & PXE_BTN_LEFT) && tab->doc) {
                int tx, ty, tw, th, vh, ms;
                scrollbar_thumb_geom(tab, &tx, &ty, &tw, &th, &vh, &ms);
                int track = vh - th;
                if (track < 1) track = 1;
                int delta = ((ev->y - g_sb_drag_start_y) * ms) / track;
                int ns = g_sb_drag_start_scroll + delta;
                if (ns < 0) ns = 0;
                if (ns > ms) ns = ms;
                if (ns != tab->scroll_y) {
                    tab->scroll_y = ns;
                    g_dirty = 1;
                }
                break;
            }
            if (!tab->doc || ev->y < TOP_H || ev->y >= g_surf.height - STATUS_H) {
                if (g_hover_url[0]) { g_hover_url[0] = 0; g_dirty = 1; }
                break;
            }
            {
                bhit_result_t hit;
                memset(&hit, 0, sizeof(hit));
                if (bengine_hit_test(tab->doc, ev->x, ev->y - TOP_H, tab->scroll_y, &hit) &&
                    hit.link && hit.href[0]) {
                    if (strcmp(g_hover_url, hit.href) != 0) {
                        copy_str(g_hover_url, sizeof(g_hover_url), hit.href);
                        g_dirty = 1;
                    }
                } else if (g_hover_url[0]) {
                    g_hover_url[0] = 0;
                    g_dirty = 1;
                }
            }
            break;
        case PXE_EV_MOUSE_DOWN: {
            int x = ev->x, y = ev->y;
            if (g_addr_focus) {
                g_addr_focus = 0;
                g_dirty = 1;
            }
            if (g_bookmarks_open) {
                int mx, my, rows;
                draw_bookmarks_menu_for_hit(&mx, &my, &rows);
                if (y >= my + 20 && y < my + 24 + rows * 18 && x >= mx) {
                    int idx = (y - (my + 24)) / 18;
                    if (idx >= 0 && idx < rows) {
                        char url[BNET_MAX_URL];
                        copy_str(url, sizeof(url), g_bookmarks[idx].url);
                        g_bookmarks_open = 0;
                        tab_load(tab, url);
                    }
                } else {
                    g_bookmarks_open = 0;
                }
                g_dirty = 1;
                break;
            }
            if (g_downloads_open) {
                g_downloads_open = 0;
                g_dirty = 1;
                break;
            }
            if (y < TABS_H) {
                int sw = 150;
                int idx = x / sw;
                if (idx >= 0 && idx < g_tab_count) {
                    if (x >= idx * sw + sw - 20) { tab_close(idx); break; }
                    g_active = idx;
                    g_addr_focus = 0;
                    g_dirty = 1;
                } else if (g_tab_count < MAX_TABS && x >= g_tab_count * sw && x < g_tab_count * sw + 28) {
                    tab_create("");
                }
                break;
            }
            if (y < TOP_H) {
                int by = y - TABS_H;
                if (by >= 3 && by < NAV_H - 4) {
                    for (int i = 0; i < 4; ++i) {
                        int bx = nav_button_x(i), bw = nav_button_w(i);
                        if (x >= bx && x < bx + bw) {
                            if (i == 0) tab_go_history(tab, -1);
                            else if (i == 1) tab_go_history(tab, 1);
                            else if (i == 2) { if (tab->active_url[0]) tab_load(tab, tab->active_url); else if (tab->url[0]) tab_load(tab, tab->url); }
                            else tab_create("");
                            return;
                        }
                    }
                    if (x >= addr_box_x() && x < addr_box_x() + addr_box_w()) {
                        addr_begin_edit();
                        return;
                    }
                    for (int i = 0; i < 3; ++i) {
                        int bx = right_btn_x(i);
                        if (x >= bx && x < bx + 30) {
                            if (i == 0) bookmark_toggle_current();
                            else if (i == 1) { g_bookmarks_open = !g_bookmarks_open; g_downloads_open = 0; g_dirty = 1; }
                            else open_downloads_panel();
                            return;
                        }
                    }
                }
                break;
            }
            if (y >= g_surf.height - STATUS_H) break;
            if (x >= g_surf.width - BROWSER_SB_W) {
                int tx, ty, tw, th, vh, ms;
                scrollbar_thumb_geom(tab, &tx, &ty, &tw, &th, &vh, &ms);
                if (ms > 0 && y >= TOP_H && y < g_surf.height - STATUS_H) {
                    if (y >= ty && y < ty + th) {
                        g_sb_dragging = 1;
                        g_sb_drag_start_y = y;
                        g_sb_drag_start_scroll = tab->scroll_y;
                    } else if (y < ty) {
                        page_scroll_by(tab, -(vh - 32));
                    } else {
                        page_scroll_by(tab, vh - 32);
                    }
                }
                break;
            }
            page_mouse_down(tab, x, y);
            break;
        }
        case PXE_EV_KEY_DOWN:
            if (g_addr_focus) {
                int key = ev->key;
                if (key == PXE_KEY_ENTER) addr_commit();
                else if (key == PXE_KEY_ESC) { g_addr_focus = 0; g_dirty = 1; }
                else if (key == PXE_KEY_BACKSPACE) addr_backspace();
                else if (key == PXE_KEY_LEFT) { if (g_addr_cursor > 0) g_addr_cursor--; g_dirty = 1; }
                else if (key == PXE_KEY_RIGHT) { if (g_addr_cursor < g_addr_len) g_addr_cursor++; g_dirty = 1; }
                else if (key == PXE_KEY_HOME) { g_addr_cursor = 0; g_dirty = 1; }
                else if (key == PXE_KEY_END) { g_addr_cursor = g_addr_len; g_dirty = 1; }
                else if (key == PXE_KEY_DELETE) {
                    if (g_addr_cursor < g_addr_len) {
                        memmove(g_addr_edit + g_addr_cursor, g_addr_edit + g_addr_cursor + 1,
                                (size_t)(g_addr_len - g_addr_cursor));
                        g_addr_len--; g_dirty = 1;
                    }
                } else if (key == PXE_KEY_UTF8 && ev->text[0]) addr_append(ev->text);
                else if (key >= 32 && key < 127) { char c[2] = {(char)key, 0}; addr_append(c); }
                break;
            }
            if (ev->modifiers & PXE_MOD_CTRL) {
                int key = ev->key;
                if (key == 'l' || key == 'L') { addr_begin_edit(); }
                else if (key == 'r' || key == 'R') { if (tab->active_url[0]) tab_load(tab, tab->active_url); }
                else if (key == 't' || key == 'T') tab_create("");
                else if (key == 'w' || key == 'W') tab_close(g_active);
                else if (key == 'd' || key == 'D') bookmark_toggle_current();
                else if (key == 'f' || key == 'F') {
                    tab->find_open = 1;
                    tab->find_text[0] = 0;
                    tab->find_len = 0;
                    tab->find_result = 0;
                    g_dirty = 1;
                } else if (key == 'j' || key == 'J') open_downloads_panel();
                else if (key == 'c' || key == 'C') {
                    /* copy selected text is not tracked; copy page text fallback */
                    if (tab->doc) {
                        char* text = bengine_get_text_content(bengine_document_node(tab->doc));
                        if (text) {
                            pxe_clipboard_set(text);
                            bengine_free_string(text);
                            flash_status("Copied page text");
                        }
                    }
                } else if (key == 'v' || key == 'V') {
                    char clip[512] = {0};
                    if (pxe_clipboard_get(clip, sizeof(clip)) > 0) {
                        /* paste into focused input */
                        if (tab->doc) {
                            int res = bengine_key_input(tab->doc, BENGINE_KEY_CHAR, clip,
                                                        (ev->modifiers & PXE_MOD_CTRL) != 0,
                                                        (ev->modifiers & PXE_MOD_SHIFT) != 0);
                            if (res & BENGINE_INPUT_CHANGED) tab_doc_changed(tab);
                        }
                    }
                } else if (key == PXE_KEY_TAB) {
                    int next = (g_active + 1) % g_tab_count;
                    if (ev->modifiers & PXE_MOD_SHIFT) next = (g_active + g_tab_count - 1) % g_tab_count;
                    g_active = next;
                    g_dirty = 1;
                }
                break;
            }
            if (ev->key == PXE_KEY_TAB && ev->modifiers & PXE_MOD_ALT) {
                break;
            }
            if (ev->key == PXE_KEY_F11) {
                int cur = pxe_win_get_state(g_wid);
                int target = cur == PXE_WIN_STATE_FULLSCREEN ? PXE_WIN_STATE_NORMAL : PXE_WIN_STATE_FULLSCREEN;
                if (pxe_win_set_state(g_wid, target) == 0) {
                    pxe_win_get_surface(g_wid, &g_surf);
                    if (tab->doc) tab_doc_changed(tab);
                }
                break;
            }
            page_key(tab, ev);
            break;
        default:
            break;
    }
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */
static void downloads_tick(void) {
    for (int i = 0; i < g_download_count; ++i) {
        download_item_t* d = &g_downloads[i];
        if (!d->job) continue;
        uint64_t rec = 0; int64_t total = -1;
        int st = bnet_download_state(d->job, &rec, &total);
        d->received = rec; d->total = total; d->state = st;
        if (st != BNET_DL_RUNNING) {
            char final_url[BNET_MAX_URL]; int status = 0; char error[160] = "";
            (void)bnet_download_result(d->job, final_url, sizeof(final_url), &status, error, sizeof(error));
            if (st == BNET_DL_DONE) flash_status("Download complete");
            else flash_status(error[0] ? error : "Download failed");
            bnet_download_free(d->job);
            d->job = NULL;
            g_dirty = 1;
        }
    }
}

int main(int argc, char** argv) {
    void* cjk_font = (void*)(uintptr_t)0x00006F0000000000ULL;
    (void)bengine_set_cjk_font(cjk_font);
    {
        char font_path[260];
        if (bsys_find_system_file("system\\fonts\\NotoSans-Regular.ttf",
                                  font_path, sizeof(font_path))) {
            void* font_data = NULL;
            size_t font_len = 0;
            if (bsys_read_file(font_path, &font_data, &font_len, 2u * 1024u * 1024u) == 0 &&
                font_data) {
                (void)bengine_set_font_data(font_data, font_len);
                free(font_data);
            }
        }
    }
    init_paths();
    bookmarks_load();
    for (int i = 0; i < MAX_DOWNLOADS; ++i) memset(&g_downloads[i], 0, sizeof(g_downloads[i]));
    memset(g_tabs, 0, sizeof(g_tabs));
    g_tab_count = 1;
    g_active = 0;
    g_tabs[0].hist_count = 1;
    g_tabs[0].hist_pos = 0;

    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.x = -1; desc.y = -1;
    desc.w = 980; desc.h = 660;
    desc.min_w = 560; desc.min_h = 320;
    desc.format = PXE_CANVAS_RGB32;
    desc.flags = PXE_WIN_RESIZABLE | PXE_WIN_ALLOW_FULLSCREEN | PXE_WIN_CENTERED;
    strncpy(desc.title, "Neko Browse", sizeof(desc.title) - 1);
    g_wid = pxe_win_create(&desc, &g_surf);
    if (g_wid < 0) return 1;

    if (argc > 1 && argv[1] && argv[1][0]) {
        g_tabs[0].hist_count = 0;
        g_tabs[0].hist_pos = -1;
        tab_load(&g_tabs[0], argv[1]);
    } else {
        tab_load_ex(&g_tabs[0], "", BNET_METHOD_GET, NULL, 0, NULL, 0);
    }

    while (g_running) {
        pxe_event_t ev;
        int rc;
        while ((rc = pxe_win_poll_event(g_wid, &ev)) > 0 && g_running) handle_event(&ev);
        if (g_running && rc < 0) break;
        if (!g_running) break;

        for (int i = 0; i < g_tab_count; ++i) {
            if (g_tabs[i].task) tab_fetch_done(&g_tabs[i]);
        }
        for (int i = 0; i < g_tab_count; ++i) tab_js_tick(&g_tabs[i]);
        downloads_tick();
        if (g_status_flash_ms > 0) {
            uint64_t now = now_ns();
            if (g_last_anim_ns == 0) g_last_anim_ns = now;
            uint64_t elapsed_ms = (now - g_last_anim_ns) / 1000000ULL;
            if (elapsed_ms >= 100) {
                g_last_anim_ns = now;
                g_status_flash_ms -= (int)elapsed_ms;
                if (g_status_flash_ms <= 0) { g_status_flash_ms = 0; g_status_flash[0] = 0; }
                tab_t* tab = &g_tabs[g_active];
                if (tab->loading) { g_pc_spin ^= 1; g_dirty = 1; }
                if (g_status_flash_ms > 0 && g_dirty) g_dirty = 1;
            }
        }
        if (g_dirty) render();
        int busy = 0;
        for (int i = 0; i < g_tab_count; ++i) if (g_tabs[i].task) busy = 1;
        for (int i = 0; i < g_tab_count; ++i)
            if (g_tabs[i].js && bjs_has_pending_timers(g_tabs[i].js)) busy = 1;
        for (int i = 0; i < g_download_count; ++i) if (g_downloads[i].job) busy = 1;
        if (busy || g_status_flash_ms > 0) {
            pxe_sleep_ms(5);
        } else {
            if (pxe_win_wait_event(g_wid, &ev) > 0) handle_event(&ev);
            else break;
        }
    }

    for (int i = 0; i < g_tab_count; ++i) {
        if (g_tabs[i].task) {
            g_tabs[i].task->cancel = 1;
            (void)pxe_thread_join(g_tabs[i].task->tid, NULL);
            if (g_tabs[i].task->body) bnet_free(g_tabs[i].task->body);
            if (g_tabs[i].task->post_body) free(g_tabs[i].task->post_body);
            free(g_tabs[i].task);
        }
        tab_free_doc(&g_tabs[i]);
    }
    for (int i = 0; i < g_download_count; ++i) {
        if (g_downloads[i].job) bnet_download_free(g_downloads[i].job);
    }
    bnet_cookies_save();
    pxe_win_destroy(g_wid);
    return 0;
}
