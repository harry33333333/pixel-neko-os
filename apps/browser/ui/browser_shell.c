/* Neko Browse v3 UI shell core: state, tabs, navigation, renderer IPC pump,
 * persistence, native-page layout, memory-pressure handling.
 * The UI thread is the only caller.  See browser_shell.h for the model. */
#include "shell_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Small utilities                                                           */
/* ------------------------------------------------------------------------- */
static void sh_copy(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (((unsigned char)src[n]) & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static char* sh_trim(char* s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    return s;
}

static uint32_t sh_now32(bshell_t* s) {
    if (s->platform.now_ms) {
        uint64_t t = s->platform.now_ms(s->platform.user);
        if (t > 0xffffffffull) return (uint32_t)t;
        return (uint32_t)t;
    }
    return (uint32_t)s->now_ms;
}

void bshell_set_dirty(bshell_t* s) { if (s) s->dirty = 1; }

int bshell_take_dirty(bshell_t* s) {
    if (!s) return 0;
    int d = s->dirty;
    s->dirty = 0;
    return d;
}

void bshell_flash(bshell_t* s, const char* text) {
    if (!s) return;
    sh_copy(s->status_flash, sizeof(s->status_flash), text);
    s->status_flash_until_ms = s->now_ms + 3500;
    s->dirty = 1;
}

static void sh_debug(bshell_t* s, const char* line) {
    if (s->platform.debug_log) s->platform.debug_log(s->platform.user, line);
}

static int sh_read_file(bshell_t* s, const char* name, char* buf, size_t cap) {
    if (!s->platform.file_read) return -1;
    int n = s->platform.file_read(s->platform.user, name, buf, cap);
    if (n < 0) return -1;
    if ((size_t)n >= cap) n = (int)cap - 1;
    buf[n] = 0;
    return n;
}

static int sh_write_file(bshell_t* s, const char* name, const char* data, size_t len) {
    if (!s->platform.file_write) return -1;
    return s->platform.file_write(s->platform.user, name, data, len);
}

static void sh_copy_cstr_clipboard(bshell_t* s, const char* text, const char* ok_msg) {
    if (!text || !text[0]) { bshell_flash(s, "Nothing to copy"); return; }
    if (s->platform.clipboard_set) {
        if (s->platform.clipboard_set(s->platform.user, text) == 0) {
            bshell_flash(s, ok_msg ? ok_msg : "Copied");
            return;
        }
    }
    bshell_flash(s, "Clipboard unavailable");
}

/* ------------------------------------------------------------------------- */
/* Geometry                                                                  */
/* ------------------------------------------------------------------------- */
int bshell_content_x(const bshell_t* s) { (void)s; return 0; }
int bshell_content_y(const bshell_t* s) { (void)s; return BSHELL_CHROME_H; }
int bshell_content_w(const bshell_t* s) {
    int w = s->width - BSHELL_SB_W;
    return w > 1 ? w : 1;
}
int bshell_content_h(const bshell_t* s) {
    int h = s->height - BSHELL_CHROME_H - BSHELL_STATUS_H;
    return h > 1 ? h : 1;
}

void bsui_tab_geom(const bshell_t* s, int* tab_w) {
    int count = s->tab_count < 1 ? 1 : s->tab_count;
    int avail = s->width - 30;
    if (avail < 1) avail = 1;
    int w = avail / count;
    if (w < 34) w = 34;
    if (w > 170) w = 170;
    *tab_w = w;
}

void bsui_tab_rect(const bshell_t* s, int idx, brect_t* rect, brect_t* close_rect) {
    int tw;
    bsui_tab_geom(s, &tw);
    if (rect) { rect->x = idx * tw; rect->y = 0; rect->w = tw; rect->h = BSHELL_TABS_H; }
    if (close_rect) {
        int cw = tw >= 120 ? 18 : 14;
        close_rect->x = idx * tw + tw - cw - 3;
        close_rect->y = 5;
        close_rect->w = cw;
        close_rect->h = 16;
        if (tw < 46) close_rect->w = 0;
    }
}

void bsui_newtab_rect(const bshell_t* s, brect_t* out) {
    int tw;
    bsui_tab_geom(s, &tw);
    out->x = s->tab_count > 0 ? tw * s->tab_count : 4;
    out->y = 0;
    out->w = 28;
    out->h = BSHELL_TABS_H;
}

void bsui_nav_btn_rects(const bshell_t* s, brect_t out[4]) {
    (void)s;
    for (int i = 0; i < 4; ++i) {
        out[i].x = 4 + i * 30;
        out[i].y = BSHELL_TABS_H + 4;
        out[i].w = 28;
        out[i].h = 28;
    }
}

void bsui_addr_rect(const bshell_t* s, brect_t* out) {
    out->x = 124;
    out->y = BSHELL_TABS_H + 4;
    out->w = s->width - 228;
    if (out->w < 60) out->w = 60;
    out->h = 28;
}

void bsui_lock_rect(const bshell_t* s, brect_t* out) {
    brect_t a;
    bsui_addr_rect(s, &a);
    out->x = a.x + 4;
    out->y = a.y + 4;
    out->w = 26;
    out->h = 20;
}

void bsui_addr_side_rects(const bshell_t* s, brect_t out[3]) {
    for (int i = 0; i < 3; ++i) {
        out[i].x = s->width - 98 + i * 32;
        out[i].y = BSHELL_TABS_H + 4;
        out[i].w = 28;
        out[i].h = 28;
    }
}

void bsui_findbar_rect(const bshell_t* s, brect_t* out) {
    int cw = bshell_content_w(s);
    int w = cw - 16;
    if (w > 360) w = 360;
    if (w < 120) w = 120;
    out->x = bshell_content_x(s) + cw - w - 8;
    out->y = bshell_content_y(s) + bshell_content_h(s) - BSHELL_FIND_H - 6;
    out->w = w;
    out->h = BSHELL_FIND_H;
}

void bsui_suggest_rect(const bshell_t* s, brect_t* out) {
    brect_t a;
    bsui_addr_rect(s, &a);
    int w = a.w;
    if (w < 420) w = 420;
    if (w > s->width - 8) w = s->width - 8;
    int x = a.x;
    if (x + w > s->width - 4) x = s->width - 4 - w;
    if (x < 4) x = 4;
    out->x = x;
    out->y = BSHELL_CHROME_H + 1;
    out->w = w;
    out->h = s->suggestion_count * 24 + 4;
}

void bsui_main_menu_rect(const bshell_t* s, brect_t* out, int rows) {
    out->w = 280;
    out->h = rows * 22 + 8;
    out->x = s->width - out->w - 6;
    if (out->x < 4) out->x = 4;
    out->y = BSHELL_CHROME_H + 2;
    if (out->y + out->h > s->height - 4) out->h = s->height - 4 - out->y;
}

void bsui_context_rect(const bshell_t* s, brect_t* out, int rows) {
    out->w = 240;
    out->h = rows * 22 + 8;
    out->x = s->ctx_x;
    out->y = s->ctx_y;
    if (out->x + out->w > s->width - 4) out->x = s->width - 4 - out->w;
    if (out->x < 4) out->x = 4;
    if (out->y + out->h > s->height - 4) out->y = s->height - 4 - out->h;
    if (out->y < BSHELL_CHROME_H + 2) out->y = BSHELL_CHROME_H + 2;
}

void bsui_bookmarks_panel_rect(const bshell_t* s, brect_t* out, int* rows) {
    int r = s->bookmarks.count > 12 ? 12 : s->bookmarks.count;
    if (r < 1) r = 1;
    *rows = r;
    out->w = 340;
    if (out->w > s->width - 8) out->w = s->width - 8;
    out->x = s->width - out->w - 6;
    out->y = BSHELL_CHROME_H + 2;
    out->h = BS_PANEL_HEAD_H + r * BS_PANEL_ROW_H + 4;
}

void bsui_history_panel_rect(const bshell_t* s, brect_t* out, int* rows) {
    int r = s->history.count > 12 ? 12 : s->history.count;
    if (r < 1) r = 1;
    *rows = r;
    out->w = 340;
    if (out->w > s->width - 8) out->w = s->width - 8;
    out->x = s->width - out->w - 6;
    out->y = BSHELL_CHROME_H + 2;
    out->h = BS_PANEL_HEAD_H + r * BS_PANEL_ROW_H + 4;
}

void bsui_downloads_panel_rect(const bshell_t* s, brect_t* out, int* rows) {
    int r = s->download_count > 8 ? 8 : s->download_count;
    if (r < 1) r = 1;
    *rows = r;
    out->w = 380;
    if (out->w > s->width - 8) out->w = s->width - 8;
    out->x = s->width - out->w - 6;
    out->y = BSHELL_CHROME_H + 2;
    out->h = BS_PANEL_HEAD_H + r * BS_DL_PANEL_ROW_H + 4;
}

void bsui_cert_popup_rect(const bshell_t* s, brect_t* out) {
    brect_t a;
    bsui_addr_rect(s, &a);
    out->x = a.x;
    out->w = 430;
    if (out->w > s->width - 8) out->w = s->width - 8;
    out->y = BSHELL_CHROME_H + 2;
    out->h = 132;
}

/* ------------------------------------------------------------------------- */
/* Text measurement helpers                                                  */
/* ------------------------------------------------------------------------- */
int bsui_text_width_px(const char* utf8) {
    if (!utf8) return 0;
    int w = 0;
    const unsigned char* p = (const unsigned char*)utf8;
    while (*p) {
        unsigned char c = *p;
        if (c < 0x80) { w += 8; p++; }
        else if ((c & 0xE0) == 0xC0) { w += 16; p += 2; if (!p[-1]) break; }
        else if ((c & 0xF0) == 0xE0) { w += 16; p += 3; if (!p[-1] || !p[-2]) break; }
        else if ((c & 0xF8) == 0xF0) { w += 16; p += 4; if (!p[-1] || !p[-2] || !p[-3]) break; }
        else { p++; }
    }
    return w;
}

int bsui_license_wrapped_lines(const char* text, int max_chars) {
    if (!text) return 1;
    if (max_chars < 8) max_chars = 8;
    int lines = 1, col = 0;
    const unsigned char* p = (const unsigned char*)text;
    while (*p) {
        if (*p == '\r') { p++; continue; }
        if (*p == '\n') { lines++; col = 0; p++; continue; }
        unsigned char c = *p;
        int adv = 1;
        if ((c & 0xE0) == 0xC0) adv = 2;
        else if ((c & 0xF0) == 0xE0) adv = 3;
        else if ((c & 0xF8) == 0xF0) adv = 4;
        for (int i = 0; i < adv && p[i]; ++i) {}
        p += adv;
        if (col >= max_chars) { lines++; col = 0; }
        col++;
    }
    return lines;
}

/* ------------------------------------------------------------------------- */
/* Settings / persistence                                                    */
/* ------------------------------------------------------------------------- */
int bshell_save_settings(bshell_t* s) {
    if (!s) return -1;
    char buf[1024];
    int n = bsettings_serialize(&s->settings, buf, sizeof(buf));
    if (n < 0) return -1;
    return sh_write_file(s, "settings.ini", buf, (size_t)n);
}

int bshell_save_bookmarks(bshell_t* s) {
    if (!s) return -1;
    size_t cap = 256 * 1024;
    char* buf = (char*)malloc(cap);
    if (!buf) return -1;
    int n = bstore_serialize(&s->bookmarks, buf, cap, 0);
    int rc = n >= 0 ? sh_write_file(s, "bookmarks.ini", buf, (size_t)n) : -1;
    free(buf);
    return rc;
}

int bshell_save_history(bshell_t* s) {
    if (!s) return -1;
    size_t cap = 256 * 1024;
    char* buf = (char*)malloc(cap);
    if (!buf) return -1;
    int n = bstore_serialize(&s->history, buf, cap, 1);
    int rc = n >= 0 ? sh_write_file(s, "history.ini", buf, (size_t)n) : -1;
    free(buf);
    return rc;
}

const char* bshell_user_agent(const bshell_t* s) {
    return bsettings_user_agent(&s->settings);
}

uint32_t bshell_js_heap_bytes(const bshell_t* s) {
    return bsettings_js_heap_bytes(&s->settings);
}

void bshell_settings_changed(bshell_t* s) {
    if (!s) return;
    bsettings_normalize(&s->settings);
    (void)bshell_save_settings(s);
    for (int i = 0; i < BSHELL_MAX_TABS; ++i) {
        bshell_tab_t* tab = &s->tabs[i];
        if (!tab->used || !tab->backend_handle) continue;
        binput_t in;
        memset(&in, 0, sizeof(in));
        in.type = BIN_SETTINGS;
        in.a = (s->settings.js_enabled ? 1 : 0) | (s->settings.images_enabled ? 2 : 0) |
               (bsettings_block_third_party_cookies(&s->settings) ? 4 : 0);
        in.b = (int32_t)s->settings.js_heap_limit_mb;
        in.c = s->settings.default_zoom_pct;
        sh_copy(in.text, sizeof(in.text), bsettings_user_agent(&s->settings));
        in.text_len = (uint32_t)strlen(in.text);
        (void)bshell_send_input(s, tab, &in);
    }
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* Tab management                                                            */
/* ------------------------------------------------------------------------- */
bshell_tab_t* bshell_active_tab(bshell_t* s) {
    return s ? bshell_tab_at(s, s->active) : NULL;
}

bshell_tab_t* bshell_tab_at(bshell_t* s, int index) {
    if (!s || index < 0 || index >= s->tab_count) return NULL;
    return &s->tabs[s->order[index]];
}

bshell_tab_t* bshell_tab_by_id(bshell_t* s, uint32_t id) {
    if (!s) return NULL;
    for (int i = 0; i < BSHELL_MAX_TABS; ++i)
        if (s->tabs[i].used && s->tabs[i].id == id) return &s->tabs[i];
    return NULL;
}

int bshell_tab_count(const bshell_t* s) { return s ? s->tab_count : 0; }
int bshell_active_index(const bshell_t* s) { return s ? s->active : -1; }

int bshell_can_back(const bshell_tab_t* tab) { return tab && tab->nav_pos > 0; }
int bshell_can_forward(const bshell_tab_t* tab) { return tab && tab->nav_pos + 1 < tab->nav_count; }

static void release_frame(bshell_tab_t* tab) {
    if (tab && tab->frame) {
        bframe_t* f = tab->frame;
        tab->frame = NULL;
        if (f->release) f->release(f);
    }
}

static void drain_tab_queues(bshell_t* s, bshell_tab_t* tab) {
    (void)s;
    binput_t in;
    while (bq_pop(&tab->in_q, &in)) {
        if (in.data) free(in.data);
    }
    bmsg_t msg;
    while (bq_pop(&tab->out_q, &msg)) {
        if (msg.data) free(msg.data);
        if (msg.type == BMSG_FRAME && msg.ptr) {
            bframe_t* f = (bframe_t*)msg.ptr;
            if (f->release) f->release(f);
        }
    }
    bq_reset(&tab->in_q);
    bq_reset(&tab->out_q);
}

static void tab_destroy_handle(bshell_t* s, bshell_tab_t* tab) {
    if (!tab) return;
    if (tab->backend_handle && s->ops.tab_destroy)
        s->ops.tab_destroy(s->backend, tab->backend_handle);
    tab->backend_handle = NULL;
    drain_tab_queues(s, tab);
}

static int tab_create_handle(bshell_t* s, bshell_tab_t* tab, const char* url) {
    if (!s->ops.tab_create) return 0;
    bshell_tab_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.tab_id = tab->id;
    sh_copy(cfg.url, sizeof(cfg.url), url);
    cfg.viewport_w = bshell_content_w(s);
    cfg.viewport_h = bshell_content_h(s);
    cfg.viewport_x = bshell_content_x(s);
    cfg.viewport_y = bshell_content_y(s);
    cfg.zoom_pct = tab->zoom_pct;
    cfg.js_enabled = s->settings.js_enabled;
    cfg.images_enabled = s->settings.images_enabled;
    cfg.block_third_party_cookies = bsettings_block_third_party_cookies(&s->settings);
    cfg.js_heap_limit_mb = s->settings.js_heap_limit_mb;
    sh_copy(cfg.user_agent, sizeof(cfg.user_agent), bsettings_user_agent(&s->settings));
    cfg.allow_insecure = tab->cert_proceeded;
    cfg.in_q = &tab->in_q;
    cfg.out_q = &tab->out_q;
    cfg.shell = s;
    tab->backend_handle = s->ops.tab_create(s->backend, &cfg);
    return tab->backend_handle != NULL;
}

static void tab_set_error(bshell_t* s, bshell_tab_t* tab, int error_kind,
                          const char* detail, const char* url) {
    release_frame(tab);
    tab->page = BPAGE_ERROR;
    tab->error_kind = error_kind;
    tab->cert_can_proceed = 0;
    tab->loading = 0;
    tab->progress = 0;
    sh_copy(tab->error_detail, sizeof(tab->error_detail), detail ? detail : "");
    sh_copy(tab->error_url, sizeof(tab->error_url),
            (url && url[0]) ? url : tab->url);
    if (tab->error_kind == BERR_CERT) tab->secure = 3;
    if (s) s->dirty = 1;
}

static void nav_push(bshell_tab_t* tab, const char* url) {
    if (!tab || !url || !url[0]) return;
    if (tab->nav_count > 0 && tab->nav_pos >= 0 && tab->nav_pos < tab->nav_count &&
        strcmp(tab->nav_url[tab->nav_pos], url) == 0)
        return;
    if (tab->nav_pos + 1 < tab->nav_count) tab->nav_count = tab->nav_pos + 1;
    if (tab->nav_count >= BSHELL_MAX_NAV) {
        memmove(tab->nav_url[0], tab->nav_url[1],
                (size_t)(BSHELL_MAX_NAV - 1) * sizeof(tab->nav_url[0]));
        tab->nav_count = BSHELL_MAX_NAV - 1;
        if (tab->nav_pos > 0) tab->nav_pos--;
    }
    sh_copy(tab->nav_url[tab->nav_count], sizeof(tab->nav_url[0]), url);
    tab->nav_count++;
    tab->nav_pos = tab->nav_count - 1;
}

static const char* builtin_name(const char* url, int* out_page) {
    const char* p = url + 7; /* after "neko://" */
    if (strncmp(p, "home", 4) == 0 && (p[4] == 0 || p[4] == '/' || p[4] == '?')) {
        *out_page = BPAGE_HOME;
        return "New Tab";
    }
    if (strncmp(p, "settings", 8) == 0 && (p[8] == 0 || p[8] == '/' || p[8] == '?')) {
        *out_page = BPAGE_SETTINGS;
        return "Settings";
    }
    if (strncmp(p, "about", 5) == 0 && (p[5] == 0 || p[5] == '/' || p[5] == '?')) {
        *out_page = BPAGE_ABOUT;
        return "About Neko Browse";
    }
    if (strncmp(p, "console", 7) == 0 && (p[7] == 0 || p[7] == '/' || p[7] == '?')) {
        *out_page = BPAGE_CONSOLE;
        return "JS Console";
    }
    if (strncmp(p, "net-internals", 13) == 0 && (p[13] == 0 || p[13] == '/' || p[13] == '?')) {
        *out_page = BPAGE_NET_INTERNALS;
        return "Network internals";
    }
    return NULL;
}

void bshell_cookie_sites_refresh(bshell_t* s) {
    if (!s) return;
    s->cookie_site_count = 0;
    if (s->platform.cookie_sites) {
        int n = s->platform.cookie_sites(s->platform.user, s->cookie_sites, BSHELL_MAX_COOKIE_SITES);
        if (n < 0) n = 0;
        if (n > BSHELL_MAX_COOKIE_SITES) n = BSHELL_MAX_COOKIE_SITES;
        s->cookie_site_count = n;
    }
    s->dirty = 1;
}

int bsui_tab_open_builtin(bshell_t* s, bshell_tab_t* tab, const char* url_in) {
    char url[BURL_MAX];
    sh_copy(url, sizeof(url), url_in ? url_in : "");
    char* u = sh_trim(url);
    if (!burl_is_neko(u)) return -1;
    if (!burl_is_builtin(u)) {
        /* Unknown internal page -> error page in the chrome. */
        if (tab->backend_handle && s->ops.tab_stop) s->ops.tab_stop(s->backend, tab->backend_handle);
        sh_copy(tab->url, sizeof(tab->url), u);
        sh_copy(tab->display_url, sizeof(tab->display_url), u);
        sh_copy(tab->title, sizeof(tab->title), "Page not found");
        tab->secure = 2;
        tab_set_error(s, tab, BERR_OTHER, "Unknown internal page", u);
        return -1;
    }
    int page = BPAGE_NONE;
    const char* title = builtin_name(u, &page);
    /* Canonical URL. */
    const char* canonical = "neko://home";
    switch (page) {
        case BPAGE_HOME: canonical = "neko://home"; break;
        case BPAGE_SETTINGS: canonical = "neko://settings"; break;
        case BPAGE_ABOUT: canonical = "neko://about"; break;
        case BPAGE_CONSOLE: canonical = "neko://console"; break;
        case BPAGE_NET_INTERNALS: canonical = "neko://net-internals"; break;
        default: break;
    }
    if (tab->backend_handle && s->ops.tab_stop) s->ops.tab_stop(s->backend, tab->backend_handle);
    release_frame(tab);
    tab->page = page;
    tab->loading = 0;
    tab->progress = 0;
    tab->error_kind = 0;
    tab->crashed = 0;
    tab->discarded = 0;
    tab->cert_can_proceed = 0;
    tab->cert_proceeded = 0;
    tab->secure = 2;
    tab->cert_valid = 0;
    tab->cert_days = -1;
    tab->cert_subject[0] = 0;
    tab->cert_issuer[0] = 0;
    tab->native_scroll = 0;
    tab->native_content_h = 0;
    tab->license_index = -1;
    tab->scroll_y = 0;
    tab->content_height = 0;
    tab->find_count = 0;
    tab->find_current = 0;
    tab->hover_url[0] = 0;
    sh_copy(tab->title, sizeof(tab->title), title ? title : "");
    sh_copy(tab->url, sizeof(tab->url), canonical);
    sh_copy(tab->display_url, sizeof(tab->display_url), canonical);
    if (page == BPAGE_SETTINGS) bshell_cookie_sites_refresh(s);
    s->dirty = 1;
    return 0;
}

int bshell_navigate_url(bshell_t* s, bshell_tab_t* tab, const char* url_in, int add_history) {
    if (!s || !tab || !url_in) return -1;
    char url[BURL_MAX];
    sh_copy(url, sizeof(url), url_in);
    char* u = sh_trim(url);
    if (!u[0]) return -1;
    if (s->find_open && tab == bshell_active_tab(s)) bsui_close_find(s);

    if (burl_is_neko(u)) {
        int page = 0;
        const char* title = builtin_name(u, &page);
        if (title || !burl_is_builtin(u)) {
            if (add_history) nav_push(tab, u);
            tab->expect_replace = 0;
            return bsui_tab_open_builtin(s, tab, u);
        }
    } else if (!burl_is_http(u) && !burl_is_https(u)) {
        if (add_history) nav_push(tab, u);
        if (tab->backend_handle && s->ops.tab_stop) s->ops.tab_stop(s->backend, tab->backend_handle);
        sh_copy(tab->url, sizeof(tab->url), u);
        sh_copy(tab->display_url, sizeof(tab->display_url), u);
        sh_copy(tab->title, sizeof(tab->title), "Unsupported address");
        tab->secure = 0;
        tab_set_error(s, tab, BERR_OTHER, "Only http://, https:// and neko:// addresses are supported.", u);
        return -1;
    }

    if (add_history) nav_push(tab, u);
    sh_copy(tab->url, sizeof(tab->url), u);
    sh_copy(tab->display_url, sizeof(tab->display_url), u);
    tab->page = BPAGE_NONE;
    tab->loading = 1;
    tab->progress = 0;
    tab->error_kind = 0;
    tab->error_detail[0] = 0;
    tab->error_url[0] = 0;
    tab->crashed = 0;
    tab->discarded = 0;
    tab->cert_can_proceed = 0;
    tab->cert_proceeded = 0;
    tab->secure = burl_is_https(u) ? 1 : 0;
    tab->cert_valid = 0;
    tab->cert_days = -1;
    tab->cert_subject[0] = 0;
    tab->cert_issuer[0] = 0;
    tab->expect_replace = 1;
    tab->rendered_logged = 0;
    tab->scroll_x = tab->scroll_y = 0;
    tab->content_height = 0;
    tab->native_scroll = 0;
    tab->find_count = 0;
    tab->find_current = 0;
    tab->hover_url[0] = 0;
    if (tab->backend_handle) {
        if (s->ops.tab_navigate) s->ops.tab_navigate(s->backend, tab->backend_handle, u);
        else if (s->ops.tab_reload) s->ops.tab_reload(s->backend, tab->backend_handle, 1);
    } else if (!tab_create_handle(s, tab, u)) {
        sh_copy(tab->title, sizeof(tab->title), "Page failed to load");
        tab_set_error(s, tab, BERR_OTHER, "The renderer thread could not be started.", u);
    }
    s->dirty = 1;
    return 0;
}

int bshell_navigate(bshell_t* s, const char* omnibox_text) {
    if (!s) return -1;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return -1;
    if (!omnibox_text || !omnibox_text[0]) return -1;
    char resolved[BURL_MAX];
    if (burl_resolve(&s->settings, omnibox_text, resolved, sizeof(resolved)) != 0) {
        bshell_flash(s, "Invalid address");
        return -1;
    }
    return bshell_navigate_url(s, tab, resolved, 1);
}

void bshell_tab_back(bshell_t* s) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab || !bshell_can_back(tab)) return;
    tab->nav_pos--;
    char url[BURL_MAX];
    sh_copy(url, sizeof(url), tab->nav_url[tab->nav_pos]);
    bshell_navigate_url(s, tab, url, 0);
}

void bshell_tab_forward(bshell_t* s) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab || !bshell_can_forward(tab)) return;
    tab->nav_pos++;
    char url[BURL_MAX];
    sh_copy(url, sizeof(url), tab->nav_url[tab->nav_pos]);
    bshell_navigate_url(s, tab, url, 0);
}

void bshell_tab_home(bshell_t* s) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab) return;
    bshell_navigate_url(s, tab, "neko://home", 1);
}

static void shell_respawn_tab(bshell_t* s, bshell_tab_t* tab) {
    char url[BURL_MAX];
    sh_copy(url, sizeof(url), tab->url);
    tab_destroy_handle(s, tab);
    release_frame(tab);
    tab->page = BPAGE_NONE;
    tab->crashed = 0;
    tab->error_kind = 0;
    tab->loading = 1;
    tab->progress = 0;
    tab->expect_replace = 1;
    tab->rendered_logged = 0;
    tab->cert_proceeded = 0;
    tab->discarded = 0;
    if (!burl_is_http(url) && !burl_is_https(url)) {
        tab_set_error(s, tab, BERR_OTHER, "No page to reload.", url);
        return;
    }
    if (!tab_create_handle(s, tab, url)) {
        sh_copy(tab->title, sizeof(tab->title), "Page failed to load");
        tab_set_error(s, tab, BERR_OTHER, "The renderer thread could not be restarted.", url);
    }
}

void bshell_tab_reload_error(bshell_t* s) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab) return;
    if (tab->page != BPAGE_ERROR && tab->page != BPAGE_CRASH) return;
    bshell_tab_reload(s, 0);
}

void bshell_tab_reload(bshell_t* s, int bypass_cache) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab) return;
    if (tab->crashed || tab->page == BPAGE_CRASH) {
        shell_respawn_tab(s, tab);
        return;
    }
    if (tab->discarded) {
        bshell_navigate_url(s, tab, tab->url, 0);
        return;
    }
    if (tab->page >= BPAGE_HOME && tab->page <= BPAGE_LICENSE) {
        char url[BURL_MAX];
        sh_copy(url, sizeof(url), tab->url);
        bshell_navigate_url(s, tab, url, 0);
        return;
    }
    if (tab->page == BPAGE_ERROR) {
        if (!burl_is_http(tab->url) && !burl_is_https(tab->url)) {
            bshell_navigate_url(s, tab, tab->url, 0); /* re-shows unsupported/unknown page */
            return;
        }
        tab->page = BPAGE_NONE;
        tab->error_kind = 0;
        tab->cert_can_proceed = 0;
        tab->cert_proceeded = 0;
        tab->loading = 1;
        tab->progress = 0;
        tab->secure = burl_is_https(tab->url) ? 1 : 0;
        tab->expect_replace = 1;
        tab->rendered_logged = 0;
        if (tab->backend_handle) {
            if (s->ops.tab_reload) s->ops.tab_reload(s->backend, tab->backend_handle, bypass_cache);
            else if (s->ops.tab_navigate) s->ops.tab_navigate(s->backend, tab->backend_handle, tab->url);
        } else {
            tab_create_handle(s, tab, tab->url);
        }
        s->dirty = 1;
        return;
    }
    tab->page = BPAGE_NONE;
    tab->error_kind = 0;
    tab->crashed = 0;
    tab->loading = 1;
    tab->progress = 0;
    tab->expect_replace = 1;
    tab->rendered_logged = 0;
    tab->secure = burl_is_https(tab->url) ? 1 : 0;
    if (tab->backend_handle) {
        if (s->ops.tab_reload) s->ops.tab_reload(s->backend, tab->backend_handle, bypass_cache);
        else if (s->ops.tab_navigate) s->ops.tab_navigate(s->backend, tab->backend_handle, tab->url);
    } else if (!tab_create_handle(s, tab, tab->url)) {
        tab_set_error(s, tab, BERR_OTHER, "The renderer thread could not be started.", tab->url);
    }
    s->dirty = 1;
}

void bshell_tab_stop(bshell_t* s) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab) return;
    if (tab->backend_handle && s->ops.tab_stop) s->ops.tab_stop(s->backend, tab->backend_handle);
    (void)bsui_send_input_simple(s, tab, BIN_STOP, 0, 0, NULL);
    tab->loading = 0;
    tab->progress = 0;
    s->dirty = 1;
}

void bshell_tab_continue_cert(bshell_t* s) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab || tab->page != BPAGE_ERROR || tab->error_kind != BERR_CERT || !tab->cert_can_proceed)
        return;
    tab->cert_proceeded = 1;
    tab->page = BPAGE_NONE;
    tab->error_kind = 0;
    tab->loading = 1;
    tab->progress = 0;
    tab->secure = burl_is_https(tab->url) ? 1 : 0;
    tab->expect_replace = 1;
    tab->rendered_logged = 0;
    if (tab->backend_handle) {
        if (s->ops.tab_cert_proceed)
            s->ops.tab_cert_proceed(s->backend, tab->backend_handle);
        (void)bsui_send_input_simple(s, tab, BIN_CERT_PROCEED, 0, 0, NULL);
    } else {
        if (!tab_create_handle(s, tab, tab->url))
            tab_set_error(s, tab, BERR_OTHER, "The renderer thread could not be started.", tab->url);
    }
    s->dirty = 1;
}

void bshell_tab_set_zoom(bshell_t* s, int pct) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab) return;
    pct = bsettings_clamp_zoom(pct);
    tab->zoom_pct = pct;
    (void)bsui_send_input_simple(s, tab, BIN_ZOOM, pct, 0, NULL);
    char msg[64];
    snprintf(msg, sizeof(msg), "Zoom: %d%%", pct);
    bshell_flash(s, msg);
    s->dirty = 1;
}

void bshell_tab_view_source(bshell_t* s) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab) return;
    if (tab->backend_handle && s->ops.tab_view_source) {
        s->ops.tab_view_source(s->backend, tab->backend_handle, tab->url);
        bshell_flash(s, "Showing page source");
        return;
    }
    if (!burl_is_http(tab->url) && !burl_is_https(tab->url)) {
        bshell_flash(s, "No source available for this page");
        return;
    }
    char source_url[BURL_MAX];
    sh_copy(source_url, sizeof(source_url), "view-source:");
    size_t sl = strlen(source_url);
    sh_copy(source_url + sl, sizeof(source_url) - sl, tab->url);
    uint32_t id = bshell_new_tab(s, source_url, 1);
    (void)id;
}

int bshell_discard_tab(bshell_t* s, bshell_tab_t* tab) {
    if (!s || !tab || !tab->used) return -1;
    if (tab->discarded || tab->page != BPAGE_NONE) return -1;
    if (!tab->backend_handle) return -1;
    if (s->ops.tab_discard) s->ops.tab_discard(s->backend, tab->backend_handle);
    else if (s->ops.tab_stop) s->ops.tab_stop(s->backend, tab->backend_handle);
    release_frame(tab);
    drain_tab_queues(s, tab);
    tab->discarded = 1;
    tab->loading = 0;
    tab->progress = 0;
    tab->mem_bytes = 0;
    tab->content_height = 0;
    tab->scroll_y = 0;
    tab->find_count = 0;
    tab->find_current = 0;
    s->dirty = 1;
    return 0;
}

/* Activate the tab in s->active: updates LRU and reloads a discarded tab. */
void bsui_tab_activated(bshell_t* s) {
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    tab->last_active_ms = sh_now32(s);
    if (tab->discarded) bshell_tab_reload(s, 0);
    if (tab->page == BPAGE_LICENSE) bsui_ensure_license(s, tab);
    s->dirty = 1;
}

void bshell_next_tab(bshell_t* s, int direction) {
    if (!s || s->tab_count <= 1) return;
    int next = s->active + (direction >= 0 ? 1 : -1);
    if (next < 0) next = s->tab_count - 1;
    if (next >= s->tab_count) next = 0;
    bshell_select_tab(s, next);
}

int bshell_select_tab(bshell_t* s, int index) {
    if (!s || index < 0 || index >= s->tab_count) return -1;
    if (index == s->active) return 0;
    /* Close per-tab transient UI on the old tab before switching. */
    bsui_cancel_edits(s);
    if (s->find_open) bsui_close_find(s);
    bsui_close_overlays(s);
    s->active = index;
    bsui_tab_activated(s);
    s->dirty = 1;
    return 0;
}

uint32_t bshell_new_tab(bshell_t* s, const char* url, int activate) {
    if (!s) return 0;
    if (s->tab_count >= BSHELL_MAX_TABS) {
        bshell_flash(s, "Tab limit reached (16 tabs)");
        return 0;
    }
    int slot = -1;
    for (int i = 0; i < BSHELL_MAX_TABS; ++i)
        if (!s->tabs[i].used) { slot = i; break; }
    if (slot < 0) return 0;
    bshell_tab_t* tab = &s->tabs[slot];
    memset(tab, 0, sizeof(*tab));
    tab->used = 1;
    tab->id = s->next_tab_id++;
    if (s->next_tab_id == 0) s->next_tab_id = 1;
    bq_init(&tab->in_q, tab->in_slots, BIPC_IN_CAP, sizeof(binput_t));
    bq_init(&tab->out_q, tab->out_slots, BIPC_OUT_CAP, sizeof(bmsg_t));
    tab->zoom_pct = bsettings_default_zoom(&s->settings);
    tab->license_index = -1;
    tab->cert_days = -1;
    tab->last_active_ms = sh_now32(s);
    sh_copy(tab->title, sizeof(tab->title), "New Tab");
    s->order[s->tab_count++] = slot;
    int new_index = s->tab_count - 1;
    if (activate) {
        bsui_cancel_edits(s);
        if (s->find_open) bsui_close_find(s);
        bsui_close_overlays(s);
        s->active = new_index;
        bsui_tab_activated(s);
    }
    const char* target = (url && url[0]) ? url : "neko://home";
    char resolved[BURL_MAX];
    if (!burl_is_neko(target) && !burl_is_http(target) && !burl_is_https(target) &&
        !strstr(target, "://")) {
        if (burl_resolve(&s->settings, target, resolved, sizeof(resolved)) == 0)
            target = resolved;
    }
    bshell_navigate_url(s, tab, target, 1);
    s->dirty = 1;
    return tab->id;
}

int bshell_close_tab(bshell_t* s, int index) {
    if (!s || index < 0 || index >= s->tab_count) return -1;
    int closing_active = (index == s->active);
    if (closing_active) {
        bsui_cancel_edits(s);
        if (s->find_open) bsui_close_find(s);
        bsui_close_overlays(s);
    }
    bshell_tab_t* tab = bshell_tab_at(s, index);
    if (!tab) return -1;
    tab_destroy_handle(s, tab);
    release_frame(tab);
    memset(tab, 0, sizeof(*tab));
    for (int i = index + 1; i < s->tab_count; ++i) s->order[i - 1] = s->order[i];
    s->tab_count--;
    s->order[s->tab_count] = 0;
    if (s->tab_count == 0) {
        s->active = -1;
        s->quit_requested = 1;
    } else {
        if (closing_active) {
            if (s->active >= s->tab_count) s->active = s->tab_count - 1;
            bsui_tab_activated(s);
        } else if (s->active > index) {
            s->active--;
        }
    }
    s->dirty = 1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Log rings                                                                 */
/* ------------------------------------------------------------------------- */
static void console_append(bshell_t* s, uint32_t tab_id, uint32_t level, const char* text) {
    int idx = s->console_head % BSHELL_CONSOLE_MAX;
    bshell_console_entry_t* e = &s->console[idx];
    e->tab_id = tab_id;
    e->level = level;
    e->time_ms = sh_now32(s);
    sh_copy(e->text, sizeof(e->text), text ? text : "");
    s->console_head = (s->console_head + 1) % BSHELL_CONSOLE_MAX;
    if (s->console_count < BSHELL_CONSOLE_MAX) s->console_count++;
}

int bsui_console_visible(const bshell_t* s, const bshell_tab_t* tab) {
    if (!s || !tab) return 0;
    int n = 0;
    for (int i = 0; i < s->console_count; ++i) {
        int idx = (s->console_head - 1 - i + BSHELL_CONSOLE_MAX) % BSHELL_CONSOLE_MAX;
        if (s->console_show_all || s->console[idx].tab_id == tab->id) n++;
    }
    return n;
}

int bsui_netlog_visible(const bshell_t* s, const bshell_tab_t* tab) {
    if (!s || !tab) return 0;
    int n = 0;
    for (int i = 0; i < s->netlog_count; ++i) {
        int idx = (s->netlog_head - 1 - i + BSHELL_NETLOG_MAX) % BSHELL_NETLOG_MAX;
        if (s->netlog_show_all || s->netlog[idx].tab_id == tab->id) n++;
    }
    return n;
}

static void netlog_append(bshell_t* s, const bmsg_t* m) {
    int idx = s->netlog_head % BSHELL_NETLOG_MAX;
    bshell_net_entry_t* e = &s->netlog[idx];
    memset(e, 0, sizeof(*e));
    e->tab_id = m->tab_id;
    e->status = m->a;
    e->duration_ms = m->b;
    e->flags = (uint32_t)m->c;
    e->resource_type = m->d;
    e->bytes = m->u;
    e->time_ms = sh_now32(s);
    sh_copy(e->url, sizeof(e->url), m->text);
    sh_copy(e->error, sizeof(e->error), m->text2);
    s->netlog_head = (s->netlog_head + 1) % BSHELL_NETLOG_MAX;
    if (s->netlog_count < BSHELL_NETLOG_MAX) s->netlog_count++;
}

void bshell_console_clear(bshell_t* s, int all_tabs) {
    if (!s) return;
    uint32_t active_id = 0;
    bshell_tab_t* active = bshell_active_tab(s);
    if (active) active_id = active->id;
    if (all_tabs) {
        s->console_head = 0;
        s->console_count = 0;
    } else {
        bshell_console_entry_t tmp;
        int count = s->console_count;
        int head = s->console_head;
        s->console_head = 0;
        s->console_count = 0;
        for (int i = 0; i < count; ++i) {
            int idx = (head - count + i + BSHELL_CONSOLE_MAX * 2) % BSHELL_CONSOLE_MAX;
            tmp = s->console[idx];
            if (tmp.tab_id != active_id) {
                s->console[s->console_head % BSHELL_CONSOLE_MAX] = tmp;
                s->console_head = (s->console_head + 1) % BSHELL_CONSOLE_MAX;
                if (s->console_count < BSHELL_CONSOLE_MAX) s->console_count++;
            }
        }
    }
    s->dirty = 1;
}

void bshell_netlog_clear(bshell_t* s, int all_tabs) {
    if (!s) return;
    uint32_t active_id = 0;
    bshell_tab_t* active = bshell_active_tab(s);
    if (active) active_id = active->id;
    if (all_tabs) {
        s->netlog_head = 0;
        s->netlog_count = 0;
    } else {
        bshell_net_entry_t tmp;
        int count = s->netlog_count;
        int head = s->netlog_head;
        s->netlog_head = 0;
        s->netlog_count = 0;
        for (int i = 0; i < count; ++i) {
            int idx = (head - count + i + BSHELL_NETLOG_MAX * 2) % BSHELL_NETLOG_MAX;
            tmp = s->netlog[idx];
            if (tmp.tab_id != active_id) {
                s->netlog[s->netlog_head % BSHELL_NETLOG_MAX] = tmp;
                s->netlog_head = (s->netlog_head + 1) % BSHELL_NETLOG_MAX;
                if (s->netlog_count < BSHELL_NETLOG_MAX) s->netlog_count++;
            }
        }
    }
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* IPC: UI -> renderer and renderer -> UI                                    */
/* ------------------------------------------------------------------------- */
int bshell_send_input(bshell_t* s, bshell_tab_t* tab, const binput_t* in) {
    (void)s;
    if (!tab || !tab->used || !in) return -1;
    if (bq_push(&tab->in_q, in) != 0) return -1;
    return 0;
}

int bsui_send_input_simple(bshell_t* s, bshell_tab_t* tab, uint32_t type, int a, int b,
                           const char* text) {
    binput_t in;
    memset(&in, 0, sizeof(in));
    in.type = type;
    in.a = a;
    in.b = b;
    if (text) {
        size_t n = strlen(text);
        if (n >= sizeof(in.text)) n = sizeof(in.text) - 1;
        while (n > 0 && (((unsigned char)text[n]) & 0xC0) == 0x80) n--;
        memcpy(in.text, text, n);
        in.text[n] = 0;
        in.text_len = (uint32_t)n;
    }
    return bshell_send_input(s, tab, &in);
}

void bshell_push_message(bshell_t* s, uint32_t tab_id, const bmsg_t* msg) {
    if (!s || !msg) return;
    bshell_tab_t* tab = bshell_tab_by_id(s, tab_id);
    if (!tab) return;
    if (bq_push(&tab->out_q, msg) != 0) {
        /* Queue full: the consumer never sees this message, so release it
         * here (same ownership rule as bq_push). */
        bmsg_t* own = (bmsg_t*)msg;
        if (own->type == BMSG_FRAME && own->ptr) {
            bframe_t* f = (bframe_t*)own->ptr;
            if (f->release) f->release(f);
        }
        if (own->data) free(own->data);
    }
}

static int map_bnav_error(int code) {
    switch (code) {
        case BNAV_ERR_DNS: return BERR_DNS;
        case BNAV_ERR_TIMEOUT: return BERR_TIMEOUT;
        case BNAV_ERR_CERT: return BERR_CERT;
        case BNAV_ERR_TLS: return BERR_TLS;
        case BNAV_ERR_CONNECT: return BERR_CONNECT;
        case BNAV_ERR_HTTP: return BERR_HTTP;
        default: return BERR_OTHER;
    }
}

static const char* default_error_detail(int kind) {
    switch (kind) {
        case BERR_DNS: return "The server address could not be resolved (DNS lookup failed).";
        case BERR_TIMEOUT: return "The server took too long to respond. Check your connection and try again.";
        case BERR_CERT: return "The site's certificate is not trusted.";
        case BERR_TLS: return "A secure connection with the server could not be established.";
        case BERR_CONNECT: return "The server refused the connection or is unreachable.";
        case BERR_HTTP: return "The server returned an invalid response.";
        default: return "The page could not be loaded.";
    }
}

static void handle_title(bshell_t* s, bshell_tab_t* tab, bmsg_t* m) {
    if (tab->page != BPAGE_NONE) return;
    char* t = sh_trim(m->text);
    if (!t[0]) return;
    sh_copy(tab->title, sizeof(tab->title), t);
    if (s->history.count > 0 && strcmp(s->history.items[0].url, tab->url) == 0 &&
        strcmp(s->history.items[0].title, t) != 0) {
        sh_copy(s->history.items[0].title, sizeof(s->history.items[0].title), t);
        (void)bshell_save_history(s);
    }
}

static int is_http_url(const char* u) { return burl_is_http(u) || burl_is_https(u); }

static void handle_url(bshell_t* s, bshell_tab_t* tab, bmsg_t* m) {
    if (tab->page != BPAGE_NONE) return;
    char url[BURL_MAX];
    sh_copy(url, sizeof(url), m->text);
    char* u = sh_trim(url);
    if (!u[0]) return;
    if (burl_is_neko(u)) {
        if (burl_is_builtin(u)) {
            if (tab->backend_handle && s->ops.tab_stop) s->ops.tab_stop(s->backend, tab->backend_handle);
            bsui_tab_open_builtin(s, tab, u);
            return;
        }
    }
    int changed = strcmp(tab->url, u) != 0;
    if (m->a == 1 && !tab->expect_replace) {
        nav_push(tab, u);
    } else if (tab->nav_count > 0 && tab->nav_pos >= 0) {
        sh_copy(tab->nav_url[tab->nav_pos], sizeof(tab->nav_url[0]), u);
    }
    tab->expect_replace = 0;
    sh_copy(tab->url, sizeof(tab->url), u);
    sh_copy(tab->display_url, sizeof(tab->display_url), u);
    if (changed) {
        tab->secure = burl_is_https(u) ? 1 : (burl_is_http(u) ? 0 : tab->secure);
        tab->cert_valid = 0;
        tab->cert_days = -1;
        tab->cert_subject[0] = 0;
        tab->cert_issuer[0] = 0;
        if (is_http_url(u)) {
            char title[BSTORE_TITLE_MAX];
            title[0] = 0;
            if (tab->title[0]) sh_copy(title, sizeof(title), tab->title);
            bstore_history_add(&s->history, title[0] ? title : u, u);
            (void)bshell_save_history(s);
        }
    }
}

static void handle_frame(bshell_t* s, bshell_tab_t* tab, bmsg_t* m) {
    bframe_t* frame = (bframe_t*)m->ptr;
    if (!frame) return;
    if (tab->page != BPAGE_NONE) {
        /* A stale frame from a stopped renderer: drop it. */
        if (frame->release) frame->release(frame);
        return;
    }
    release_frame(tab);
    tab->frame = frame;
    tab->frame_seq = frame->seq;
    if (!(s->sb_dragging && tab->id == s->sb_tab_id)) {
        tab->scroll_y = m->a;
    }
    tab->content_height = m->b;
    tab->scroll_x = m->c;
    tab->content_width = m->d;
    tab->view_height = bshell_content_h(s);
    /* Upstream CI smoke contract: log once after the first HTTP HTML frame. */
    if (!tab->rendered_logged && is_http_url(tab->url) && tab->error_kind == 0) {
        tab->rendered_logged = 1;
        sh_debug(s, "[BROWSE] HTTP HTML rendered");
    }
    s->dirty = 1;
}

static void handle_crashed(bshell_t* s, bshell_tab_t* tab, bmsg_t* m) {
    if (tab->page == BPAGE_CRASH) return;
    release_frame(tab);
    tab->page = BPAGE_CRASH;
    tab->crashed = 1;
    tab->error_kind = BERR_CRASH;
    tab->loading = 0;
    tab->progress = 0;
    sh_copy(tab->error_detail, sizeof(tab->error_detail),
            m->text[0] ? m->text : "The renderer process for this tab stopped working.");
    sh_copy(tab->error_url, sizeof(tab->error_url), tab->url);
    sh_copy(tab->title, sizeof(tab->title), "Aw, snap!");
    s->dirty = 1;
}

static int shell_resolve_ref(const char* base, const char* ref, char* out, size_t cap) {
    if (!ref || !ref[0]) return -1;
    if (strstr(ref, "://") || strncmp(ref, "neko:", 5) == 0 || strncmp(ref, "about:", 6) == 0 ||
        strncmp(ref, "data:", 5) == 0) {
        sh_copy(out, cap, ref);
        return 0;
    }
    const char* sep = strstr(base ? base : "", "://");
    if (!sep) { sh_copy(out, cap, ref); return 0; }
    const char* host_end = strchr(sep + 3, '/');
    size_t origin_len = host_end ? (size_t)(host_end - base) : strlen(base);
    if (ref[0] == '/' && ref[1] == '/') {
        size_t scheme_len = (size_t)(sep + 3 - base);
        if (scheme_len + strlen(ref) + 1 > cap) return -1;
        memcpy(out, base, scheme_len);
        strcpy(out + scheme_len, ref);
        return 0;
    }
    if (ref[0] == '/') {
        if (origin_len + strlen(ref) + 1 > cap) return -1;
        memcpy(out, base, origin_len);
        strcpy(out + origin_len, ref);
        return 0;
    }
    /* Relative to the current directory. */
    const char* path_start = (base && host_end) ? host_end : "/";
    const char* q = strchr(path_start, '?');
    const char* hash = strchr(path_start, '#');
    size_t path_len = strlen(path_start);
    if (q) path_len = (size_t)(q - path_start);
    if (hash && hash < path_start + path_len) path_len = (size_t)(hash - path_start);
    size_t dir_len = path_len;
    while (dir_len > 0 && path_start[dir_len - 1] != '/') dir_len--;
    size_t need = origin_len + dir_len + strlen(ref) + 1;
    if (need > cap) return -1;
    memcpy(out, base, origin_len);
    memcpy(out + origin_len, path_start, dir_len);
    strcpy(out + origin_len + dir_len, ref);
    return 0;
}

static void handle_console(bshell_t* s, bshell_tab_t* tab, bmsg_t* m) {
    char line[BSHELL_CONSOLE_TEXT];
    if (m->data && m->data_len > 0) {
        sh_copy(line, sizeof(line), m->data);
    } else {
        sh_copy(line, sizeof(line), m->text);
    }
    console_append(s, tab->id, (uint32_t)(m->a < 0 ? 0 : m->a), line);
    s->dirty = 1;
}

static void handle_context(bshell_t* s, bshell_tab_t* tab, bmsg_t* m) {
    (void)tab;
    s->ctx_flags = m->a;
    sh_copy(s->ctx_link, sizeof(s->ctx_link), m->text);
    sh_copy(s->ctx_image, sizeof(s->ctx_image), m->text2);
    if (m->data && m->data_len > 0) {
        size_t n = m->data_len;
        if (n >= sizeof(s->ctx_selection)) n = sizeof(s->ctx_selection) - 1;
        memcpy(s->ctx_selection, m->data, n);
        s->ctx_selection[n] = 0;
    } else {
        s->ctx_selection[0] = 0;
    }
    s->ctx_pending = 0;
    s->overlay = BSHELL_OVERLAY_CONTEXT;
    s->focus = BSHELL_FOCUS_NONE;
    s->suggestion_visible = 0;
    s->dirty = 1;
}

static void handle_msg(bshell_t* s, bshell_tab_t* tab, bmsg_t* m) {
    switch (m->type) {
        case BMSG_TITLE:
            handle_title(s, tab, m);
            break;
        case BMSG_URL:
            handle_url(s, tab, m);
            break;
        case BMSG_LOADING:
            if (tab->page == BPAGE_NONE) {
                tab->loading = m->a ? 1 : 0;
                if (!tab->loading) tab->progress = (tab->progress > 0) ? 0 : 0;
                else if (tab->progress == 0) tab->progress = 0;
            }
            break;
        case BMSG_PROGRESS:
            if (tab->page == BPAGE_NONE) {
                if (m->a < 0) tab->progress = 0;
                else if (m->a > 1000) tab->progress = 1000;
                else tab->progress = m->a;
                if (tab->loading && tab->progress >= 1000) tab->progress = 1000;
            }
            break;
        case BMSG_CURSOR:
            tab->cursor = m->a;
            break;
        case BMSG_FRAME:
            handle_frame(s, tab, m);
            break;
        case BMSG_NAV_STATE:
            break; /* the shell owns navigation history */
        case BMSG_ERROR:
            if (tab->page != BPAGE_NONE) break;
            if (m->a == BNAV_ERR_ABORTED) {
                tab->loading = 0;
                tab->progress = 0;
                break;
            }
            {
                int kind = map_bnav_error(m->a);
                char url[BURL_MAX];
                sh_copy(url, sizeof(url), m->text[0] ? m->text : tab->url);
                if (kind == BERR_CERT) {
                    tab->cert_can_proceed = 0;
                    sh_copy(tab->error_detail, sizeof(tab->error_detail),
                            m->text2[0] ? m->text2 : default_error_detail(kind));
                    tab_set_error(s, tab, kind, tab->error_detail, url);
                } else {
                    sh_copy(tab->error_detail, sizeof(tab->error_detail),
                            m->text2[0] ? m->text2 : default_error_detail(kind));
                    tab_set_error(s, tab, kind, tab->error_detail, url);
                }
                if (tab->title[0] == 0) sh_copy(tab->title, sizeof(tab->title), "Page failed to load");
            }
            break;
        case BMSG_CERT_WARNING:
            if (tab->page != BPAGE_NONE) break;
            sh_copy(tab->error_detail, sizeof(tab->error_detail),
                    m->text2[0] ? m->text2 : "The site's certificate is not trusted.");
            tab_set_error(s, tab, BERR_CERT, tab->error_detail,
                          m->text[0] ? m->text : tab->url);
            tab->cert_can_proceed = m->a ? 1 : 0;
            break;
        case BMSG_CERT_INFO:
            sh_copy(tab->cert_subject, sizeof(tab->cert_subject), m->text);
            sh_copy(tab->cert_issuer, sizeof(tab->cert_issuer), m->text2);
            tab->cert_valid = (m->a & 1) ? 1 : 0;
            tab->cert_days = m->b;
            break;
        case BMSG_CRASHED:
            handle_crashed(s, tab, m);
            break;
        case BMSG_FIND_RESULT:
            if (tab->find_active) {
                tab->find_count = m->a;
                tab->find_current = m->b;
                if (m->a == 0 && m->c && tab->find_text[0])
                    bshell_flash(s, "No matches found");
            }
            break;
        case BMSG_CLIPBOARD: {
            const char* text = (m->data && m->data_len > 0) ? m->data : m->text;
            sh_copy_cstr_clipboard(s, text, "Copied to clipboard");
            break;
        }
        case BMSG_CONTEXT:
            handle_context(s, tab, m);
            break;
        case BMSG_CONSOLE:
            handle_console(s, tab, m);
            break;
        case BMSG_NET:
            netlog_append(s, m);
            s->dirty = 1;
            break;
        case BMSG_STATUS:
            if (m->a == 1) {
                sh_copy(tab->hover_url, sizeof(tab->hover_url), m->text);
            } else if (m->text[0]) {
                bshell_flash(s, m->text);
            }
            break;
        case BMSG_INSPECT: {
            char line[BSHELL_CONSOLE_TEXT];
            sh_copy(line, sizeof(line), "[inspect] ");
            size_t il = strlen(line);
            sh_copy(line + il, sizeof(line) - il, m->text);
            il = strlen(line);
            sh_copy(line + il, sizeof(line) - il, " ");
            il = strlen(line);
            sh_copy(line + il, sizeof(line) - il, m->text2);
            console_append(s, tab->id, 1, line);
            bshell_flash(s, "Inspected element - see neko://console");
            break;
        }
        case BMSG_MEMORY:
            tab->mem_bytes = m->u;
            break;
        case BMSG_OPEN_URL: {
            if (!m->text[0]) break;
            char resolved[BURL_MAX];
            if (shell_resolve_ref(tab->url, m->text, resolved, sizeof(resolved)) != 0)
                sh_copy(resolved, sizeof(resolved), m->text);
            int foreground = (m->a & 1) ? 1 : 0;
            int background = (m->a & 2) ? 1 : 0;
            if (!foreground && !background) foreground = 1;
            (void)bshell_new_tab(s, resolved, foreground && !background);
            break;
        }
        default:
            break;
    }
}

int bshell_pump(bshell_t* s) {
    if (!s) return 0;
    int handled = 0;
    for (int i = 0; i < BSHELL_MAX_TABS; ++i) {
        bshell_tab_t* tab = &s->tabs[i];
        if (!tab->used) continue;
        bmsg_t m;
        while (bq_pop(&tab->out_q, &m)) {
            handled++;
            if (m.type == BMSG_FRAME) {
                handle_msg(s, tab, &m);
                m.ptr = NULL; /* ownership moved or released */
            } else {
                handle_msg(s, tab, &m);
            }
            if (m.data) free(m.data);
            m.data = NULL;
        }
    }
    if (s->ctx_pending) {
        /* The renderer always answers BIN_CONTEXT_MENU; if it could not (stop)
         * the UI falls back to the generic menu on the next click. */
    }
    return handled;
}

/* ------------------------------------------------------------------------- */
/* Bookmarks, downloads, clear data                                          */
/* ------------------------------------------------------------------------- */
int bshell_is_bookmarked(const bshell_t* s, const char* url) {
    if (!s || !url) return 0;
    return bshell_entries_find(&s->bookmarks, url) >= 0;
}

int bshell_bookmark_toggle_active(bshell_t* s) {
    bshell_tab_t* tab = s ? bshell_active_tab(s) : NULL;
    if (!tab || !tab->url[0]) return 0;
    int rc = bstore_bookmark_toggle(&s->bookmarks, tab->title[0] ? tab->title : tab->url, tab->url);
    if (rc < 0) { bshell_flash(s, "Bookmark list is full"); return 0; }
    (void)bshell_save_bookmarks(s);
    bshell_flash(s, rc ? "Bookmarked" : "Bookmark removed");
    s->dirty = 1;
    return rc;
}

void bshell_clear_data(bshell_t* s, unsigned mask) {
    if (!s) return;
    if (s->platform.clear_data) s->platform.clear_data(s->platform.user, mask);
    if (mask & BSHELL_CLEAR_COOKIES) bshell_cookie_sites_refresh(s);
    if (mask & BSHELL_CLEAR_HISTORY) {
        s->history.count = 0;
        (void)bshell_save_history(s);
    }
    bshell_flash(s, "Browsing data cleared");
    s->dirty = 1;
}

static void download_filename_from_url(const char* url, char* out, size_t cap) {
    const char* base = url ? url : "";
    const char* slash = strrchr(base, '/');
    if (slash) base = slash + 1;
    char safe[128];
    size_t n = 0;
    for (const char* p = base; *p && n + 6 < sizeof(safe); ++p) {
        char c = *p;
        if (c == '?' || c == '#') break;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '"' || c == '<' || c == '>' ||
            c == '|' || c == ' ' || (unsigned char)c < 0x20)
            c = '_';
        safe[n++] = c;
    }
    safe[n] = 0;
    if (n == 0) sh_copy(safe, sizeof(safe), "download.bin");
    if (!strchr(safe, '.')) {
        if (strlen(safe) + 5 < sizeof(safe)) strcat(safe, ".bin");
    }
    sh_copy(out, cap, safe);
}

void bshell_download_start(bshell_t* s, const char* url) {
    if (!s || !url || !url[0]) return;
    if (s->download_count >= BSHELL_MAX_DOWNLOADS) {
        bshell_flash(s, "Download list is full");
        return;
    }
    bshell_download_t* d = &s->downloads[s->download_count];
    memset(d, 0, sizeof(*d));
    d->id = s->next_download_id++;
    if (s->next_download_id == 0) s->next_download_id = 1;
    d->state = BSHELL_DL_RUNNING;
    sh_copy(d->url, sizeof(d->url), url);
    download_filename_from_url(url, d->filename, sizeof(d->filename));
    s->download_count++;
    if (s->platform.download_start) {
        if (s->platform.download_start(s->platform.user, d->id, d->url, d->filename) != 0) {
            d->state = BSHELL_DL_FAILED;
            sh_copy(d->error, sizeof(d->error), "Could not start the download");
            bshell_flash(s, "Download failed to start");
        } else {
            char msg[200];
            snprintf(msg, sizeof(msg), "Downloading %s", d->filename);
            bshell_flash(s, msg);
        }
    } else {
        d->state = BSHELL_DL_FAILED;
        sh_copy(d->error, sizeof(d->error), "Download service unavailable");
        bshell_flash(s, "Download service unavailable");
    }
    s->dirty = 1;
}

void bshell_download_cancel(bshell_t* s, uint32_t id) {
    if (!s) return;
    for (int i = 0; i < s->download_count; ++i) {
        if (s->downloads[i].id == id) {
            if (s->downloads[i].state == BSHELL_DL_RUNNING) {
                if (s->platform.download_cancel) s->platform.download_cancel(s->platform.user, id);
                s->downloads[i].state = BSHELL_DL_CANCELED;
                bshell_flash(s, "Download canceled");
            }
            s->dirty = 1;
            return;
        }
    }
}

void bshell_download_update(bshell_t* s, uint32_t id, uint64_t received, uint64_t total,
                            int state, const char* error) {
    if (!s) return;
    for (int i = 0; i < s->download_count; ++i) {
        bshell_download_t* d = &s->downloads[i];
        if (d->id != id) continue;
        d->received = received;
        d->total = total;
        if (state != d->state) {
            if (state == BSHELL_DL_DONE) {
                char msg[200];
                snprintf(msg, sizeof(msg), "Downloaded %s", d->filename);
                bshell_flash(s, msg);
            } else if (state == BSHELL_DL_FAILED) {
                sh_copy(d->error, sizeof(d->error), error ? error : "Download failed");
                char msg[200];
                snprintf(msg, sizeof(msg), "Download failed: %s", d->filename);
                bshell_flash(s, msg);
            }
        }
        d->state = state;
        s->dirty = 1;
        return;
    }
}

/* ------------------------------------------------------------------------- */
/* Licenses                                                                  */
/* ------------------------------------------------------------------------- */
typedef struct bs_license_info {
    const char* name;
    const char* id;
    const char* file;
} bs_license_info_t;

static const bs_license_info_t g_licenses[] = {
    {"Lexbor", "Apache-2.0", "Lexbor.txt"},
    {"QuickJS-NG", "MIT", "QuickJS-NG.txt"},
    {"litehtml", "BSD-3-Clause", "litehtml.txt"},
    {"plutovg", "MIT", "plutovg.txt"},
    {"plutosvg", "MIT", "plutosvg.txt"},
    {"libwebp", "BSD-3-Clause", "libwebp.txt"},
    {"stb_image / stb_truetype", "MIT / Public Domain", "stb.txt"},
    {"google/woff2", "MIT", "woff2.txt"},
    {"libunibreak", "zlib", "libunibreak.txt"},
    {"libcurl", "curl", "libcurl.txt"},
    {"nghttp2", "MIT", "nghttp2.txt"},
    {"Mbed TLS", "Apache-2.0", "MbedTLS.txt"},
    {"miniz", "MIT", "miniz.txt"},
    {"Brotli", "MIT", "Brotli.txt"},
    {"picolibc", "BSD-2/3-Clause", "picolibc.txt"},
    {"LLVM libc++", "Apache-2.0 WITH LLVM-exception", "libcxx.txt"},
    {"mimalloc", "MIT", "mimalloc.txt"},
    {"Noto Sans SC", "SIL OFL 1.1", "NotoSansSC.txt"},
    {"fake-indexeddb", "Apache-2.0", "fake-indexeddb-LICENSE.txt"},
    {"Noto Sans", "SIL OFL 1.1", "NotoSans-OFL.txt"},
    {"Noto Sans Mono", "SIL OFL 1.1", "NotoSansMono-OFL.txt"},
};

int bshell_license_count(void) {
    return (int)(sizeof(g_licenses) / sizeof(g_licenses[0]));
}

const char* bshell_license_name(int index) {
    if (index < 0 || index >= bshell_license_count()) return "";
    return g_licenses[index].name;
}

const char* bshell_license_id(int index) {
    if (index < 0 || index >= bshell_license_count()) return "";
    return g_licenses[index].id;
}

const char* bshell_license_file(int index) {
    if (index < 0 || index >= bshell_license_count()) return "";
    return g_licenses[index].file;
}

void bsui_ensure_license(bshell_t* s, bshell_tab_t* tab) {
    if (!s || !tab || tab->license_index < 0) return;
    if (s->license_loaded_index == tab->license_index) return;
    s->license_loaded_index = tab->license_index;
    s->license_len = 0;
    s->license_buf[0] = 0;
    s->license_missing = 0;
    if (s->platform.license_read) {
        int n = s->platform.license_read(s->platform.user, bshell_license_file(tab->license_index),
                                         s->license_buf, BSHELL_LICENSE_MAX);
        if (n > 0) {
            if (n >= BSHELL_LICENSE_MAX) n = BSHELL_LICENSE_MAX - 1;
            s->license_buf[n] = 0;
            s->license_len = n;
        } else {
            s->license_missing = 1;
        }
    } else {
        s->license_missing = 1;
    }
}

void bsui_tab_open_license(bshell_t* s, bshell_tab_t* tab, int index) {
    if (!s || !tab || index < 0 || index >= bshell_license_count()) return;
    tab->page = BPAGE_LICENSE;
    tab->license_index = index;
    tab->native_scroll = 0;
    s->license_loaded_index = -2;
    bsui_ensure_license(s, tab);
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* Native page control layout                                                */
/* ------------------------------------------------------------------------- */
const bsui_ctl_t* bsui_find_ctl(const bsui_ctl_t* ctls, int count, int id) {
    for (int i = 0; i < count; ++i)
        if (ctls[i].id == id) return &ctls[i];
    return NULL;
}

int bsui_native_ctls(const bshell_t* s, const bshell_tab_t* tab, bsui_ctl_t* out, int max) {
    if (!s || !tab || !out || max <= 0 || tab->page == BPAGE_NONE) return 0;
    int n = 0;
    int cw = s->width - BSHELL_SB_W;
    if (cw < 40) return 0;
    int inner_w = cw - 48;
    if (inner_w < 80) inner_w = 80;
    int cy = BSHELL_CHROME_H - tab->native_scroll;
#define ADDCTL(id_, x_, y_, w_, h_) do { \
        if (n < max) { out[n].id = (id_); out[n].r.x = (x_); out[n].r.y = (y_) + cy; \
                       out[n].r.w = (w_); out[n].r.h = (h_); n++; } \
    } while (0)
    switch (tab->page) {
        case BPAGE_HOME: {
            int box_w = inner_w - 88;
            if (box_w < 100) box_w = 100;
            ADDCTL(BSCTL_HOME_SEARCH, 24, BS_HOME_SEARCH_Y, box_w, BS_HOME_SEARCH_H);
            ADDCTL(BSCTL_HOME_SEARCH_BTN, 24 + box_w + 6, BS_HOME_SEARCH_Y, 78, BS_HOME_SEARCH_H);
            int nbm = s->bookmarks.count;
            if (nbm > BS_HOME_MAX_BM) nbm = BS_HOME_MAX_BM;
            for (int i = 0; i < nbm; ++i)
                ADDCTL(BSCTL_HOME_BOOKMARK_BASE + i, 24, BS_HOME_BM_Y + i * BS_HOME_ROW_H,
                       inner_w, BS_HOME_ROW_H - 2);
            int y = BS_HOME_BM_Y + nbm * BS_HOME_ROW_H + 30;
            int nhist = s->history.count;
            if (nhist > BS_HOME_MAX_HIST) nhist = BS_HOME_MAX_HIST;
            for (int i = 0; i < nhist; ++i)
                ADDCTL(BSCTL_HOME_HISTORY_BASE + i, 24, y + i * BS_HOME_ROW_H,
                       inner_w, BS_HOME_ROW_H - 2);
            break;
        }
        case BPAGE_SETTINGS: {
            int row_y[7];
            for (int i = 0; i < 7; ++i) row_y[i] = BS_SET_FIRST_ROW_Y + i * BS_SET_ROW_H;
            int bx = BS_SET_CTL_X;
            ADDCTL(BSCTL_SET_SEARCH_BAIDU, bx, row_y[0], 92, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_SEARCH_BING, bx + 100, row_y[0], 92, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_UA_COMPAT, bx, row_y[1], 104, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_UA_NEKO, bx + 112, row_y[1], 90, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_JS_ON, bx, row_y[2], 64, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_JS_OFF, bx + 72, row_y[2], 64, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_IMG_ON, bx, row_y[3], 64, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_IMG_OFF, bx + 72, row_y[3], 64, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_TP_ALLOW, bx, row_y[4], 68, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_TP_BLOCK, bx + 76, row_y[4], 68, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_ZOOM_MINUS, bx, row_y[5], 28, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_ZOOM_PLUS, bx + 132, row_y[5], 28, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_HEAP_MINUS, bx, row_y[6], 28, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_HEAP_PLUS, bx + 176, row_y[6], 28, BS_SET_CTL_H);
            ADDCTL(BSCTL_SET_CLEAR_COOKIES, 24, BS_SET_CLEAR_Y, 68, 24);
            ADDCTL(BSCTL_SET_CLEAR_CACHE, 98, BS_SET_CLEAR_Y, 60, 24);
            ADDCTL(BSCTL_SET_CLEAR_STORAGE, 164, BS_SET_CLEAR_Y, 68, 24);
            ADDCTL(BSCTL_SET_CLEAR_HISTORY, 238, BS_SET_CLEAR_Y, 68, 24);
            ADDCTL(BSCTL_SET_CLEAR_ALL, 312, BS_SET_CLEAR_Y, 48, 24);
            for (int i = 0; i < s->cookie_site_count && i < BSHELL_MAX_COOKIE_SITES; ++i)
                ADDCTL(BSCTL_SET_COOKIE_DELETE_BASE + i, cw - 24 - 70,
                       BS_SET_COOKIE_Y + i * BS_SET_COOKIE_ROW_H, 70, 24);
            break;
        }
        case BPAGE_ABOUT: {
            for (int i = 0; i < bshell_license_count(); ++i)
                ADDCTL(BSCTL_ABOUT_LICENSE_BASE + i, 24, BS_ABOUT_FIRST_Y + i * BS_ABOUT_ROW_H,
                       inner_w, BS_ABOUT_ROW_H - 2);
            break;
        }
        case BPAGE_LICENSE:
            ADDCTL(BSCTL_LICENSE_BACK, 24, BS_LICENSE_BACK_Y, 130, 24);
            break;
        case BPAGE_CONSOLE:
            ADDCTL(BSCTL_CONSOLE_TOGGLE, cw - 24 - 190, 20, 120, 24);
            ADDCTL(BSCTL_CONSOLE_CLEAR, cw - 24 - 64, 20, 64, 24);
            break;
        case BPAGE_NET_INTERNALS:
            ADDCTL(BSCTL_NET_TOGGLE, cw - 24 - 190, 20, 120, 24);
            ADDCTL(BSCTL_NET_CLEAR, cw - 24 - 64, 20, 64, 24);
            break;
        case BPAGE_ERROR:
            ADDCTL(BSCTL_ERROR_RELOAD, 24, 150, 100, 30);
            if (tab->cert_can_proceed)
                ADDCTL(BSCTL_ERROR_CONTINUE, 134, 150, 190, 30);
            break;
        case BPAGE_CRASH:
            ADDCTL(BSCTL_CRASH_RELOAD, 24, 150, 100, 30);
            ADDCTL(BSCTL_CRASH_CLOSE, 134, 150, 110, 30);
            break;
        default:
            break;
    }
#undef ADDCTL
    return n;
}

/* ------------------------------------------------------------------------- */
/* Menus                                                                     */
/* ------------------------------------------------------------------------- */
static void act_add(bsui_action_t* out, int max, int* n, int id, const char* label, int enabled) {
    if (*n >= max) return;
    out[*n].id = id;
    sh_copy(out[*n].label, sizeof(out[*n].label), label);
    out[*n].enabled = enabled;
    (*n)++;
}

int bsui_main_menu_actions(bshell_t* s, bsui_action_t* out, int max) {
    int n = 0;
    if (!s || !out) return 0;
    bshell_tab_t* tab = bshell_active_tab(s);
    act_add(out, max, &n, BACT_NEW_TAB, "New tab", 1);
    act_add(out, max, &n, BACT_MENU_HISTORY, "History", 1);
    act_add(out, max, &n, BACT_MENU_BOOKMARKS, "Bookmarks", 1);
    act_add(out, max, &n, BACT_MENU_DOWNLOADS, "Downloads", 1);
    act_add(out, max, &n, BACT_FIND, "Find in page", 1);
    act_add(out, max, &n, BACT_ZOOM_IN, "Zoom in", tab != NULL);
    act_add(out, max, &n, BACT_ZOOM_OUT, "Zoom out", tab != NULL);
    act_add(out, max, &n, BACT_ZOOM_RESET, "Reset zoom", tab != NULL);
    act_add(out, max, &n, BACT_SETTINGS, "Settings", 1);
    act_add(out, max, &n, BACT_ABOUT, "About Neko Browse", 1);
    act_add(out, max, &n, BACT_CONSOLE, "JS console", tab != NULL);
    act_add(out, max, &n, BACT_NET_INTERNALS, "Network internals", tab != NULL);
    act_add(out, max, &n, BACT_EXIT, "Exit", 1);
    return n;
}

int bsui_context_actions(bshell_t* s, bsui_action_t* out, int max) {
    int n = 0;
    if (!s || !out) return 0;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (s->ctx_flags & BCTX_LINK) {
        act_add(out, max, &n, BACT_OPEN_LINK_NEW_TAB, "Open link in new tab", 1);
        act_add(out, max, &n, BACT_COPY_LINK, "Copy link address", 1);
    }
    if (s->ctx_flags & BCTX_IMAGE) {
        act_add(out, max, &n, BACT_SAVE_IMAGE, "Save image as...", 1);
        act_add(out, max, &n, BACT_COPY_IMAGE, "Copy image address", 1);
    }
    if (s->ctx_flags & BCTX_SELECTION)
        act_add(out, max, &n, BACT_COPY_SELECTION, "Copy", 1);
    act_add(out, max, &n, BACT_VIEW_SOURCE, "View page source", tab != NULL);
    act_add(out, max, &n, BACT_INSPECT, "Inspect element", tab != NULL);
    act_add(out, max, &n, BACT_COPY_PAGE_URL, "Copy page address", tab != NULL);
    return n;
}

/* ------------------------------------------------------------------------- */
/* Native page metrics / scroll                                              */
/* ------------------------------------------------------------------------- */
static int home_content_height(const bshell_t* s) {
    int nbm = s->bookmarks.count > BS_HOME_MAX_BM ? BS_HOME_MAX_BM : s->bookmarks.count;
    int nhist = s->history.count > BS_HOME_MAX_HIST ? BS_HOME_MAX_HIST : s->history.count;
    int y = BS_HOME_BM_Y + nbm * BS_HOME_ROW_H + 30;
    return y + nhist * BS_HOME_ROW_H + 24;
}

int bshell_native_content_height(const bshell_t* s, const bshell_tab_t* tab) {
    int view_h = bshell_content_h(s);
    if (!s || !tab) return view_h;
    int cw = bshell_content_w(s);
    int inner = cw - 48;
    if (inner < 80) inner = 80;
    int total = view_h;
    switch (tab->page) {
        case BPAGE_HOME:
            total = home_content_height(s);
            break;
        case BPAGE_SETTINGS: {
            int rows = s->cookie_site_count > 0 ? s->cookie_site_count : 1;
            total = BS_SET_COOKIE_Y + rows * BS_SET_COOKIE_ROW_H + 20;
            break;
        }
        case BPAGE_ABOUT:
            total = BS_ABOUT_FIRST_Y + bshell_license_count() * BS_ABOUT_ROW_H + 20;
            break;
        case BPAGE_LICENSE: {
            int max_chars = (inner - 8) / 8;
            if (max_chars < 8) max_chars = 8;
            int lines;
            if (s->license_missing) lines = 2;
            else lines = bsui_license_wrapped_lines(s->license_buf, max_chars);
            total = BS_LICENSE_TEXT_Y + lines * BS_LICENSE_LINE_H + 20;
            break;
        }
        case BPAGE_CONSOLE:
            total = BS_LOG_FIRST_Y + (bsui_console_visible(s, tab) > 0 ? bsui_console_visible(s, tab) : 1) * BS_CONSOLE_ROW_H + 20;
            break;
        case BPAGE_NET_INTERNALS:
            total = BS_LOG_FIRST_Y + (bsui_netlog_visible(s, tab) > 0 ? bsui_netlog_visible(s, tab) : 1) * BS_NET_ROW_H + 20;
            break;
        default:
            break;
    }
    return total;
}

int bsui_native_max_scroll(const bshell_t* s, const bshell_tab_t* tab) {
    if (!s || !tab || tab->page == BPAGE_NONE) return 0;
    int view_h = bshell_content_h(s);
    int content = bshell_native_content_height(s, tab);
    int max = content - view_h;
    return max > 0 ? max : 0;
}

void bsui_scrollbar_thumb(const bshell_t* s, const bshell_tab_t* tab,
                          int* thumb_y, int* thumb_h, int* max_scroll, int* view_h) {
    int view = bshell_content_h(s);
    int content = view;
    int scroll = 0;
    if (tab) {
        if (tab->page != BPAGE_NONE) {
            content = bshell_native_content_height(s, tab);
            scroll = tab->native_scroll;
        } else {
            content = tab->content_height > 0 ? tab->content_height : view;
            scroll = tab->scroll_y;
        }
    }
    int max = content - view;
    if (max < 0) max = 0;
    int th = view;
    if (content > view && content > 0) {
        th = (int)(((long long)view * view) / content);
        if (th < 24) th = 24;
        if (th > view) th = view;
    }
    int track = view - th;
    int ty = BSHELL_CHROME_H;
    if (max > 0 && track > 0) {
        if (scroll < 0) scroll = 0;
        if (scroll > max) scroll = max;
        ty = BSHELL_CHROME_H + (int)(((long long)track * scroll) / max);
    }
    if (thumb_y) *thumb_y = ty;
    if (thumb_h) *thumb_h = th;
    if (max_scroll) *max_scroll = max;
    if (view_h) *view_h = view;
}

/* Clamp native_scroll after content changes. */
static void clamp_native_scroll(bshell_t* s, bshell_tab_t* tab) {
    int max = bsui_native_max_scroll(s, tab);
    if (tab->native_scroll > max) tab->native_scroll = max;
    if (tab->native_scroll < 0) tab->native_scroll = 0;
}

void bsui_page_scroll_by(bshell_t* s, bshell_tab_t* tab, int delta) {
    if (!s || !tab) return;
    if (tab->page != BPAGE_NONE) {
        tab->native_scroll += delta;
        clamp_native_scroll(s, tab);
        s->dirty = 1;
    }
}

void bsui_close_overlays(bshell_t* s) {
    if (!s) return;
    if (s->overlay != BSHELL_OVERLAY_NONE) {
        s->overlay = BSHELL_OVERLAY_NONE;
        s->dirty = 1;
    }
    s->ctx_pending = 0;
}

void bsui_link_hover_clear(bshell_t* s) {
    if (!s) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (tab && tab->hover_url[0]) {
        tab->hover_url[0] = 0;
        s->dirty = 1;
    }
}

/* ------------------------------------------------------------------------- */
/* Memory pressure                                                           */
/* ------------------------------------------------------------------------- */
void bshell_set_memory_limits(bshell_t* s, uint64_t discard_below, uint64_t close_below) {
    if (!s) return;
    if (close_below > discard_below) close_below = discard_below;
    s->mem_discard_below = discard_below;
    s->mem_close_below = close_below;
}

static uint64_t tab_mem_estimate(const bshell_tab_t* tab) {
    if (tab->mem_bytes > 0) return tab->mem_bytes;
    return BSHELL_TAB_DEFAULT_BYTES;
}

static int pick_lru_inactive(bshell_t* s, int require_renderer, int require_handle) {
    int best = -1;
    uint32_t best_time = 0;
    for (int i = 0; i < s->tab_count; ++i) {
        if (i == s->active) continue;
        bshell_tab_t* tab = bshell_tab_at(s, i);
        if (!tab || tab->discarded) continue;
        if (require_renderer && tab->page != BPAGE_NONE) continue;
        if (require_handle && !tab->backend_handle) continue;
        if (best < 0 || tab->last_active_ms < best_time) {
            best = i;
            best_time = tab->last_active_ms;
        }
    }
    return best;
}

void bshell_memory_pressure(bshell_t* s, uint64_t available, uint64_t total) {
    if (!s) return;
    s->mem_available = available;
    s->mem_total = total;
    int level = 0;
    if (available < s->mem_close_below) level = 2;
    else if (available < s->mem_discard_below) level = 1;
    s->mem_pressure = level;
    if (level == 0) return;

    int discarded = 0, closed = 0;
    uint64_t freed = 0;
    /* Pass 1: discard background renderer tabs (LRU) until the discard
     * threshold is met. */
    while (available + freed < s->mem_discard_below) {
        int idx = pick_lru_inactive(s, 1, 1);
        if (idx < 0) break;
        bshell_tab_t* tab = bshell_tab_at(s, idx);
        if (!tab || tab->loading) {
            /* Skip loading background tabs: mark by trying the next LRU. */
            int other = -1;
            uint32_t other_time = 0;
            for (int i = 0; i < s->tab_count; ++i) {
                if (i == s->active) continue;
                bshell_tab_t* t = bshell_tab_at(s, i);
                if (!t || t->discarded || t->loading || t->page != BPAGE_NONE || !t->backend_handle)
                    continue;
                if (other < 0 || t->last_active_ms < other_time) { other = i; other_time = t->last_active_ms; }
            }
            if (other < 0) break;
            idx = other;
            tab = bshell_tab_at(s, idx);
        }
        uint64_t est = tab_mem_estimate(tab);
        if (bshell_discard_tab(s, tab) != 0) break;
        freed += est;
        discarded++;
    }
    /* Pass 2 (critical): close background tabs safely, oldest first. */
    if (level == 2) {
        /* First close live background renderer tabs (they hold frames/JS). */
        while (available + freed < s->mem_close_below) {
            int idx = -1;
            uint32_t oldest = 0;
            for (int i = 0; i < s->tab_count; ++i) {
                if (i == s->active) continue;
                bshell_tab_t* t = bshell_tab_at(s, i);
                if (!t || t->discarded || t->page != BPAGE_NONE) continue;
                if (idx < 0 || t->last_active_ms < oldest) { idx = i; oldest = t->last_active_ms; }
            }
            if (idx < 0) break;
            bshell_tab_t* tab = bshell_tab_at(s, idx);
            uint64_t est = tab_mem_estimate(tab);
            if (bshell_close_tab(s, idx) != 0) break;
            freed += est;
            closed++;
        }
        /* Then close any remaining inactive tab (discarded / native pages). */
        while (available + freed < s->mem_close_below && s->tab_count > 1) {
            int idx = -1;
            uint32_t oldest = 0;
            for (int i = 0; i < s->tab_count; ++i) {
                if (i == s->active) continue;
                bshell_tab_t* t = bshell_tab_at(s, i);
                if (!t) continue;
                if (idx < 0 || t->last_active_ms < oldest) { idx = i; oldest = t->last_active_ms; }
            }
            if (idx < 0) break;
            bshell_tab_t* tab = bshell_tab_at(s, idx);
            /* A discarded tab's renderer memory was already counted in
             * pass 1; only charge its (small) residual state. */
            uint64_t est = tab->discarded ? 0 : tab_mem_estimate(tab);
            if (bshell_close_tab(s, idx) != 0) break;
            freed += est;
            closed++;
        }
        /* Also discard any remaining background renderer pages that were not
         * loading at first and are still resident. */
        while (available + freed < s->mem_close_below) {
            int idx = -1;
            uint32_t oldest = 0;
            for (int i = 0; i < s->tab_count; ++i) {
                if (i == s->active) continue;
                bshell_tab_t* t = bshell_tab_at(s, i);
                if (!t || t->discarded || t->page != BPAGE_NONE || !t->backend_handle) continue;
                if (idx < 0 || t->last_active_ms < oldest) { idx = i; oldest = t->last_active_ms; }
            }
            if (idx < 0) break;
            bshell_tab_t* t = bshell_tab_at(s, idx);
            uint64_t est = tab_mem_estimate(t);
            if (bshell_discard_tab(s, t) != 0) break;
            freed += est;
            discarded++;
        }
    }
    if (discarded || closed) {
        char msg[160];
        if (closed)
            snprintf(msg, sizeof(msg), "Low memory: discarded %d and closed %d background tab%s",
                     discarded, closed, (discarded + closed) == 1 ? "" : "s");
        else
            snprintf(msg, sizeof(msg), "Low memory: discarded %d background tab%s",
                     discarded, discarded == 1 ? "" : "s");
        bshell_flash(s, msg);
    }
    if (available + freed < s->mem_close_below && level == 2 && s->tab_count <= 1) {
        s->quit_requested = 1;
        if (s->platform.request_quit) s->platform.request_quit(s->platform.user);
    }
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* Lifecycle                                                                 */
/* ------------------------------------------------------------------------- */
void bshell_init(bshell_t* s, const bshell_platform_t* platform,
                 const bshell_backend_ops_t* ops, void* backend) {
    if (!s) return;
    memset(s, 0, sizeof(*s));
    if (platform) s->platform = *platform;
    if (ops) s->ops = *ops;
    s->backend = backend;
    s->width = BSHELL_DEF_W;
    s->height = BSHELL_DEF_H;
    s->active = -1;
    s->next_tab_id = 1;
    s->next_download_id = 1;
    s->license_loaded_index = -2;
    s->mem_discard_below = BSHELL_DEFAULT_DISCARD_BELOW;
    s->mem_close_below = BSHELL_DEFAULT_CLOSE_BELOW;
    s->now_ms = s->platform.now_ms ? s->platform.now_ms(s->platform.user) : 1000;
    bsettings_defaults(&s->settings);
    bshell_entries_init(&s->bookmarks);
    bshell_entries_init(&s->history);

    size_t cap = 256 * 1024;
    char* buf = (char*)malloc(cap);
    if (buf) {
        int n = sh_read_file(s, "settings.ini", buf, 4096);
        if (n >= 0) (void)bsettings_parse(&s->settings, buf, (size_t)n);
        n = sh_read_file(s, "bookmarks.ini", buf, cap);
        if (n > 0) (void)bstore_parse(&s->bookmarks, buf, (size_t)n, 0, BSTORE_MAX_BOOKMARKS);
        n = sh_read_file(s, "history.ini", buf, cap);
        if (n > 0) (void)bstore_parse(&s->history, buf, (size_t)n, 1, BSTORE_MAX_HISTORY);
        free(buf);
    }
    (void)bshell_new_tab(s, "neko://home", 1);
}

void bshell_shutdown(bshell_t* s) {
    if (!s) return;
    for (int i = 0; i < BSHELL_MAX_TABS; ++i) {
        bshell_tab_t* tab = &s->tabs[i];
        if (!tab->used) continue;
        tab_destroy_handle(s, tab);
        release_frame(tab);
        memset(tab, 0, sizeof(*tab));
    }
    s->tab_count = 0;
    s->active = -1;
    if (s->ops.shutdown) s->ops.shutdown(s->backend);
    bshell_entries_free(&s->bookmarks);
    bshell_entries_free(&s->history);
}

void bshell_resize(bshell_t* s, int width, int height) {
    if (!s) return;
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    s->width = width;
    s->height = height;
    s->sb_dragging = 0;
    for (int i = 0; i < s->tab_count; ++i) {
        bshell_tab_t* tab = bshell_tab_at(s, i);
        if (!tab) continue;
        if (tab->backend_handle) {
            binput_t in;
            memset(&in, 0, sizeof(in));
            in.type = BIN_RESIZE;
            in.a = bshell_content_w(s);
            in.b = bshell_content_h(s);
            in.x = bshell_content_x(s);
            in.y = bshell_content_y(s);
            (void)bshell_send_input(s, tab, &in);
        }
        if (tab->page != BPAGE_NONE) clamp_native_scroll(s, tab);
    }
    s->dirty = 1;
}

void bshell_tick(bshell_t* s) {
    if (!s) return;
    uint64_t now = s->platform.now_ms ? s->platform.now_ms(s->platform.user) : (s->now_ms + 16);
    s->now_ms = now;
    if (s->status_flash[0] && now >= s->status_flash_until_ms) {
        s->status_flash[0] = 0;
        s->status_flash_until_ms = 0;
        s->dirty = 1;
    }
    bshell_tab_t* tab = bshell_active_tab(s);
    if (tab && tab->loading) s->dirty = 1; /* spinner animation */
    if (s->platform.memory_info && now >= s->last_mem_poll_ms + 500) {
        s->last_mem_poll_ms = now;
        uint64_t avail = 0, total = 0;
        if (s->platform.memory_info(s->platform.user, &avail, &total) == 0)
            bshell_memory_pressure(s, avail, total);
    }
}

int bshell_suggestions(const bshell_t* s, const burl_suggestion_t** out) {
    if (out) *out = s ? s->suggestions : NULL;
    return s ? s->suggestion_count : 0;
}
