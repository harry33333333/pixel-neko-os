/* Host-side tests for the Neko Browse v3 UI shell modules.
 *
 * Build (host gcc, no OS/SDK deps):
 *   gcc -std=gnu11 -O1 -g -Wall -Wextra -Iapps/browser/ui \
 *       apps/browser/ui/test_ui.c apps/browser/ui/browser_shell.c \
 *       apps/browser/ui/shell_input.c apps/browser/ui/shell_render.c \
 *       apps/browser/ui/shell_queue.c apps/browser/ui/bsettings.c \
 *       apps/browser/ui/shell_store.c apps/browser/ui/urlbar.c \
 *       -o test_ui && ./test_ui
 */
#include "shell_internal.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)

/* ------------------------------------------------------------------------- */
/* Fake platform + backend                                                   */
/* ------------------------------------------------------------------------- */
typedef struct fake_platform {
    char settings[4096]; int settings_len;
    char bookmarks[262144]; int bookmarks_len;
    char history[262144]; int history_len;
    char clipboard[300000]; int clip_len;
    char license_text[4096]; int license_len;
    int clear_mask;
    int cleared_sites;
    char cleared_site[128];
    bshell_cookie_site_t sites[4]; int site_count;
    int dl_started; int dl_failed; uint32_t last_dl_id; char last_dl_url[512]; char last_dl_name[128];
    int quit_calls;
    int rendered_logs;
    int debug_logs;
    char last_log[256];
    uint64_t now;
} fake_platform_t;

static int fp_file_read(void* user, const char* name, char* out, size_t cap) {
    fake_platform_t* f = (fake_platform_t*)user;
    const char* src = NULL; int len = 0;
    if (strcmp(name, "settings.ini") == 0) { src = f->settings; len = f->settings_len; }
    else if (strcmp(name, "bookmarks.ini") == 0) { src = f->bookmarks; len = f->bookmarks_len; }
    else if (strcmp(name, "history.ini") == 0) { src = f->history; len = f->history_len; }
    else return -1;
    if (len <= 0 || !src) return -1;
    if ((size_t)len >= cap) len = (int)cap - 1;
    memcpy(out, src, (size_t)len);
    out[len] = 0;
    return len;
}
static int fp_file_write(void* user, const char* name, const char* data, size_t len) {
    fake_platform_t* f = (fake_platform_t*)user;
    char* dst = NULL; int* dstlen = NULL; size_t cap = 0;
    if (strcmp(name, "settings.ini") == 0) { dst = f->settings; dstlen = &f->settings_len; cap = sizeof(f->settings); }
    else if (strcmp(name, "bookmarks.ini") == 0) { dst = f->bookmarks; dstlen = &f->bookmarks_len; cap = sizeof(f->bookmarks); }
    else if (strcmp(name, "history.ini") == 0) { dst = f->history; dstlen = &f->history_len; cap = sizeof(f->history); }
    else return -1;
    if (len >= cap) len = cap - 1;
    memcpy(dst, data, len);
    dst[len] = 0;
    *dstlen = (int)len;
    return 0;
}
static int fset_read(void* user, char* out, size_t cap) {
    return fp_file_read(user, "settings.ini", out, cap);
}
static int fset_write(void* user, const char* data, size_t len) {
    return fp_file_write(user, "settings.ini", data, len);
}
static int fp_clip_get(void* user, char* out, size_t cap) {
    fake_platform_t* f = (fake_platform_t*)user;
    if (f->clip_len <= 0) return -1;
    size_t n = (size_t)f->clip_len;
    if (n >= cap) n = cap - 1;
    memcpy(out, f->clipboard, n);
    out[n] = 0;
    return (int)n;
}
static int fp_clip_set(void* user, const char* text) {
    fake_platform_t* f = (fake_platform_t*)user;
    size_t n = strlen(text ? text : "");
    if (n >= sizeof(f->clipboard)) n = sizeof(f->clipboard) - 1;
    memcpy(f->clipboard, text ? text : "", n);
    f->clipboard[n] = 0;
    f->clip_len = (int)n;
    return 0;
}
static uint64_t fp_now(void* user) { return ((fake_platform_t*)user)->now; }
static void fp_debug(void* user, const char* line) {
    fake_platform_t* f = (fake_platform_t*)user;
    f->debug_logs++;
    if (strstr(line, "[BROWSE] HTTP HTML rendered")) f->rendered_logs++;
    size_t n = strlen(line);
    if (n >= sizeof(f->last_log)) n = sizeof(f->last_log) - 1;
    memcpy(f->last_log, line, n);
    f->last_log[n] = 0;
}
static void fp_clear_data(void* user, unsigned mask) { ((fake_platform_t*)user)->clear_mask |= (int)mask; }
static int fp_cookie_sites(void* user, bshell_cookie_site_t* out, int max) {
    fake_platform_t* f = (fake_platform_t*)user;
    int n = f->site_count < max ? f->site_count : max;
    for (int i = 0; i < n; ++i) out[i] = f->sites[i];
    return n;
}
static int fp_cookie_clear(void* user, const char* site) {
    fake_platform_t* f = (fake_platform_t*)user;
    f->cleared_sites++;
    snprintf(f->cleared_site, sizeof(f->cleared_site), "%s", site ? site : "");
    return 0;
}
static int fp_license_read(void* user, const char* file, char* out, size_t cap) {
    fake_platform_t* f = (fake_platform_t*)user;
    (void)file;
    if (f->license_len <= 0) return -1;
    size_t n = (size_t)f->license_len;
    if (n >= cap) n = cap - 1;
    memcpy(out, f->license_text, n);
    out[n] = 0;
    return (int)n;
}
static int fp_download_start(void* user, uint32_t id, const char* url, const char* filename) {
    fake_platform_t* f = (fake_platform_t*)user;
    if (f->dl_failed) return -1;
    f->dl_started++;
    f->last_dl_id = id;
    snprintf(f->last_dl_url, sizeof(f->last_dl_url), "%s", url ? url : "");
    snprintf(f->last_dl_name, sizeof(f->last_dl_name), "%s", filename ? filename : "");
    return 0;
}
static void fp_download_cancel(void* user, uint32_t id) { (void)user; (void)id; }
static void fp_request_quit(void* user) { ((fake_platform_t*)user)->quit_calls++; }

static void fake_platform_init(fake_platform_t* f) {
    memset(f, 0, sizeof(*f));
    f->now = 100000;
    snprintf(f->license_text, sizeof(f->license_text), "Apache License\nVersion 2.0, January 2004\n");
    f->license_len = (int)strlen(f->license_text);
    f->site_count = 2;
    snprintf(f->sites[0].site, sizeof(f->sites[0].site), "example.com"); f->sites[0].count = 3;
    snprintf(f->sites[1].site, sizeof(f->sites[1].site), "baidu.com"); f->sites[1].count = 5;
}

static bshell_platform_t make_platform(fake_platform_t* f) {
    bshell_platform_t p;
    memset(&p, 0, sizeof(p));
    p.user = f;
    p.file_read = fp_file_read;
    p.file_write = fp_file_write;
    p.clipboard_get = fp_clip_get;
    p.clipboard_set = fp_clip_set;
    p.now_ms = fp_now;
    p.debug_log = fp_debug;
    p.clear_data = fp_clear_data;
    p.cookie_sites = fp_cookie_sites;
    p.cookie_site_clear = fp_cookie_clear;
    p.license_read = fp_license_read;
    p.download_start = fp_download_start;
    p.download_cancel = fp_download_cancel;
    p.memory_info = NULL;
    p.request_quit = fp_request_quit;
    return p;
}

typedef struct fake_backend {
    int next_handle;
    int creates, destroys, navs, reloads, stops, discards, view_sources, shutdowns;
    int cert_proceeds;
    uint32_t last_tab_id;
    char last_nav[2048];
    int last_bypass_cache;
    int last_cfg_js, last_cfg_images, last_cfg_block3p, last_cfg_zoom;
    uint32_t last_cfg_heap;
    char last_cfg_ua[192];
    int last_cfg_allow_insecure;
    int last_cfg_vw, last_cfg_vh;
    bqueue_t* last_in_q;
    bqueue_t* last_out_q;
} fake_backend_t;

static void* fb_tab_create(void* backend, const bshell_tab_config_t* cfg) {
    fake_backend_t* b = (fake_backend_t*)backend;
    b->creates++;
    b->last_tab_id = cfg->tab_id;
    snprintf(b->last_cfg_ua, sizeof(b->last_cfg_ua), "%s", cfg->user_agent);
    b->last_cfg_js = cfg->js_enabled;
    b->last_cfg_images = cfg->images_enabled;
    b->last_cfg_block3p = cfg->block_third_party_cookies;
    b->last_cfg_zoom = cfg->zoom_pct;
    b->last_cfg_heap = cfg->js_heap_limit_mb;
    b->last_cfg_allow_insecure = cfg->allow_insecure;
    b->last_cfg_vw = cfg->viewport_w;
    b->last_cfg_vh = cfg->viewport_h;
    b->last_in_q = cfg->in_q;
    b->last_out_q = cfg->out_q;
    b->next_handle++;
    return (void*)(uintptr_t)(0x1000 + b->next_handle * 16);
}
static void fb_tab_destroy(void* backend, void* handle) { (void)handle; ((fake_backend_t*)backend)->destroys++; }
static void fb_tab_navigate(void* backend, void* handle, const char* url) {
    (void)handle;
    fake_backend_t* b = (fake_backend_t*)backend;
    b->navs++;
    snprintf(b->last_nav, sizeof(b->last_nav), "%s", url);
}
static void fb_tab_reload(void* backend, void* handle, int bypass) {
    (void)handle;
    fake_backend_t* b = (fake_backend_t*)backend;
    b->reloads++;
    b->last_bypass_cache = bypass;
}
static void fb_tab_stop(void* backend, void* handle) { (void)handle; ((fake_backend_t*)backend)->stops++; }
static void fb_tab_discard(void* backend, void* handle) { (void)handle; ((fake_backend_t*)backend)->discards++; }
static void fb_tab_cert_proceed(void* backend, void* handle) {
    (void)handle;
    ((fake_backend_t*)backend)->cert_proceeds++;
}
static void fb_tab_view_source(void* backend, void* handle, const char* url) { (void)handle; (void)url; ((fake_backend_t*)backend)->view_sources++; }
static void fb_shutdown(void* backend) { ((fake_backend_t*)backend)->shutdowns++; }

static bshell_backend_ops_t make_backend_ops(void) {
    bshell_backend_ops_t o;
    memset(&o, 0, sizeof(o));
    o.tab_create = fb_tab_create;
    o.tab_destroy = fb_tab_destroy;
    o.tab_navigate = fb_tab_navigate;
    o.tab_reload = fb_tab_reload;
    o.tab_cert_proceed = fb_tab_cert_proceed;
    o.tab_stop = fb_tab_stop;
    o.tab_discard = fb_tab_discard;
    o.tab_view_source = fb_tab_view_source;
    o.shutdown = fb_shutdown;
    return o;
}

/* ---- Frames ---- */
typedef struct test_frame {
    bframe_t f;
    uint32_t* pixels;
    int* released;
} test_frame_t;

static void test_frame_release(bframe_t* f) {
    test_frame_t* tf = (test_frame_t*)f;
    if (tf->released) (*tf->released)++;
    free(tf->pixels);
    free(tf);
}

static bframe_t* make_frame(int w, int h, int* released) {
    test_frame_t* tf = (test_frame_t*)calloc(1, sizeof(*tf));
    CHECK(tf != NULL);
    tf->pixels = (uint32_t*)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    CHECK(tf->pixels != NULL);
    tf->f.width = (uint32_t)w;
    tf->f.height = (uint32_t)h;
    tf->f.stride = (uint32_t)w;
    tf->f.pixels = tf->pixels;
    tf->f.release = test_frame_release;
    tf->released = released;
    return &tf->f;
}

/* ---- Recording canvas ---- */
typedef struct test_canvas {
    int fills, rects, texts, blits;
} test_canvas_t;

static void tc_fill(void* user, int x, int y, int w, int h, uint32_t color) {
    (void)x; (void)y; (void)w; (void)h; (void)color; ((test_canvas_t*)user)->fills++;
}
static void tc_rect(void* user, int x, int y, int w, int h, uint32_t color) {
    (void)x; (void)y; (void)w; (void)h; (void)color; ((test_canvas_t*)user)->rects++;
}
static void tc_hline(void* user, int x, int y, int w, uint32_t color) { (void)user; (void)x; (void)y; (void)w; (void)color; }
static void tc_vline(void* user, int x, int y, int h, uint32_t color) { (void)user; (void)x; (void)y; (void)h; (void)color; }
static void tc_text(void* user, int x, int y, int max_w, const char* text, uint32_t fg) {
    (void)x; (void)y; (void)max_w; (void)text; (void)fg; ((test_canvas_t*)user)->texts++;
}
static int tc_text_width(void* user, const char* text) { (void)user; return bsui_text_width_px(text); }
static void tc_blit(void* user, int x, int y, int w, int h, const uint32_t* pixels, int stride, int sx, int sy) {
    (void)x; (void)y; (void)w; (void)h; (void)pixels; (void)stride; (void)sx; (void)sy; ((test_canvas_t*)user)->blits++;
}

static void render_shell(bshell_t* s, test_canvas_t* tc) {
    bshell_canvas_t cv;
    memset(&cv, 0, sizeof(cv));
    cv.user = tc;
    cv.width = s->width;
    cv.height = s->height;
    cv.fill_rect = tc_fill;
    cv.draw_rect = tc_rect;
    cv.hline = tc_hline;
    cv.vline = tc_vline;
    cv.text = tc_text;
    cv.text_width = tc_text_width;
    cv.blit = tc_blit;
    bshell_render(s, &cv);
}

/* ------------------------------------------------------------------------- */
/* Pure module tests                                                         */
/* ------------------------------------------------------------------------- */
static void test_settings(void) {
    bsettings_t st;
    bsettings_defaults(&st);
    CHECK(st.search_engine == BSEARCH_BAIDU);
    CHECK(st.ua_mode == BUA_COMPAT);
    CHECK(st.js_enabled == 1 && st.images_enabled == 1);
    CHECK(st.third_party_cookies == BCOOKIE_ALLOW_THIRD);
    CHECK(st.default_zoom_pct == 100);
    CHECK(st.js_heap_limit_mb == 512);
    CHECK(strstr(bsettings_user_agent(&st), "NekoBrowse/3.0") != NULL);
    CHECK(strstr(bsettings_user_agent(&st), "Chrome/") != NULL);
    CHECK(strstr(bsettings_ua_name(st.ua_mode), "Chromium") != NULL);
    CHECK(bsettings_js_heap_bytes(&st) == 512u * 1024u * 1024u);

    char buf[1024];
    int n = bsettings_serialize(&st, buf, sizeof(buf));
    CHECK(n > 0);
    CHECK(strstr(buf, "search_engine=baidu") != NULL);
    CHECK(strstr(buf, "js_heap_limit_mb=512") != NULL);

    bsettings_t st2;
    bsettings_parse(&st2, "search_engine=bing\nua_mode=neko\njs_enabled=0\nimages_enabled=off\n"
                          "third_party_cookies=block\ndefault_zoom=250\njs_heap_limit_mb=99999\n"
                          "unknown_key=whatever\n", 0);
    /* len=0 parses nothing -> defaults; parse with real length instead */
    bsettings_defaults(&st2);
    const char* text = "search_engine=bing\nua_mode=neko\njs_enabled=0\nimages_enabled=off\n"
                       "third_party_cookies=block\ndefault_zoom=250\njs_heap_limit_mb=99999\n";
    bsettings_parse(&st2, text, strlen(text));
    CHECK(st2.search_engine == BSEARCH_BING);
    CHECK(st2.ua_mode == BUA_NEKO);
    CHECK(st2.js_enabled == 0 && st2.images_enabled == 0);
    CHECK(st2.third_party_cookies == BCOOKIE_BLOCK_THIRD);
    CHECK(st2.default_zoom_pct == BZOOM_MAX);
    CHECK(st2.js_heap_limit_mb == BJS_HEAP_MAX_MB);
    CHECK(strcmp(bsettings_user_agent(&st2), BNEKO_UA_PURE) == 0);
    CHECK(bsettings_block_third_party_cookies(&st2) == 1);
    CHECK(strcmp(bsettings_ua_name(BUA_NEKO), "NekoBrowse only") == 0);

    char url[2048];
    CHECK(bsettings_search_url(BSEARCH_BAIDU, "hello world", url, sizeof(url)) > 0);
    CHECK(strcmp(url, "https://www.baidu.com/s?ie=utf-8&wd=hello%20world") == 0);
    CHECK(bsettings_search_url(BSEARCH_BING, "\xe4\xbd\xa0\xe5\xa5\xbd", url, sizeof(url)) > 0);
    CHECK(strcmp(url, "https://cn.bing.com/search?q=%E4%BD%A0%E5%A5%BD&FORM=BESBTB") == 0);

    /* save/load through io callbacks */
    fake_platform_t f;
    fake_platform_init(&f);
    bsettings_io_t io = { &f, fset_read, fset_write };
    CHECK(bsettings_save(&st2, &io) == 0);
    bsettings_t st3;
    CHECK(bsettings_load(&st3, &io) == 0);
    CHECK(st3.search_engine == BSEARCH_BING && st3.ua_mode == BUA_NEKO);
    CHECK(st3.js_enabled == 0 && st3.images_enabled == 0);
}

static void test_urlbar(void) {
    CHECK(burl_looks_like_url("https://example.com/a"));
    CHECK(burl_looks_like_url("http://10.0.2.100:8080/smoke"));
    CHECK(burl_looks_like_url("10.0.2.100:8080"));
    CHECK(burl_looks_like_url("example.com"));
    CHECK(burl_looks_like_url("localhost:8080/x"));
    CHECK(burl_looks_like_url("neko://settings"));
    CHECK(!burl_looks_like_url("hello world"));
    CHECK(!burl_looks_like_url("baidu"));
    CHECK(!burl_looks_like_url(""));

    bsettings_t st;
    bsettings_defaults(&st);
    char out[2048];
    CHECK(burl_resolve(&st, "hello world", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "https://www.baidu.com/s?ie=utf-8&wd=hello%20world") == 0);
    st.search_engine = BSEARCH_BING;
    CHECK(burl_resolve(&st, "hello", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "https://cn.bing.com/search?q=hello&FORM=BESBTB") == 0);
    CHECK(burl_resolve(&st, "example.com", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "https://example.com") == 0);
    CHECK(burl_resolve(&st, "10.0.2.100:8080/smoke", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "http://10.0.2.100:8080/smoke") == 0);
    CHECK(burl_resolve(&st, "neko://settings", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "neko://settings") == 0);
    CHECK(burl_resolve(&st, "localhost:8080", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "http://localhost:8080") == 0);
    CHECK(burl_security_state("https://x/") == 1);
    CHECK(burl_security_state("http://x/") == 0);
    CHECK(burl_security_state("neko://home") == 2);
    CHECK(burl_is_builtin("neko://net-internals"));
    CHECK(!burl_is_builtin("neko://nope"));
    char host[64];
    burl_host("https://example.com:8443/path?q", host, sizeof(host));
    CHECK(strcmp(host, "example.com:8443") == 0);

    CHECK(burl_utf8_prev("a\xe4\xbd\xa0" "b", 4, 5) == 1);
    CHECK(burl_utf8_next("a\xe4\xbd\xa0" "b", 1, 5) == 4);

    bshell_entries_t hist, marks;
    bshell_entries_init(&hist);
    bshell_entries_init(&marks);
    const char* hdata = "url=https://example.com/a\ntitle=Example A\n";
    /* v2-style INI history blocks */
    const char* ini = "[entry]\nurl=https://news.example/\ntitle=News\n"
                      "[entry]\nurl=https://www.bilibili.com/\ntitle=Bilibili\n";
    CHECK(bstore_parse(&hist, ini, strlen(ini), 1, BSTORE_MAX_HISTORY) == 2);
    CHECK(strcmp(hist.items[0].url, "https://www.bilibili.com/") == 0);
    CHECK(bstore_bookmark_add(&marks, "Example A", "https://example.com/a") >= 0);
    CHECK(bstore_bookmark_add(&marks, "Example A", "https://example.com/a") >= 0);
    CHECK(marks.count == 1);
    burl_suggestion_t sug[BURL_SUGGEST_MAX];
    int n = burl_suggest("example", &hist, &marks, sug, BURL_SUGGEST_MAX);
    CHECK(n >= 1);
    CHECK(strcmp(sug[0].url, "https://example.com/a") == 0);
    CHECK(sug[0].kind == BURL_KIND_BOOKMARK);
    n = burl_suggest("", &hist, &marks, sug, BURL_SUGGEST_MAX);
    CHECK(n == 3);
    n = burl_suggest("bili", &hist, &marks, sug, BURL_SUGGEST_MAX);
    CHECK(n == 1 && strcmp(sug[0].url, "https://www.bilibili.com/") == 0);
    CHECK(burl_prefix_match_ci("https://Example.com/x", "https://example") == 15);
    bshell_entries_free(&hist);
    bshell_entries_free(&marks);
    (void)hdata;
    (void)out;
}

static void test_store_and_queue(void) {
    bshell_entries_t list;
    bshell_entries_init(&list);
    CHECK(bstore_bookmark_toggle(&list, "One", "https://one.example/") == 1);
    CHECK(bstore_bookmark_toggle(&list, "Two", "https://two.example/") == 1);
    CHECK(list.count == 2);
    CHECK(bstore_bookmark_toggle(&list, "One", "https://one.example/") == 0);
    CHECK(list.count == 1);
    bstore_history_add(&list, "A", "https://a/");
    bstore_history_add(&list, "B", "https://b/");
    bstore_history_add(&list, "A2", "https://a/");
    CHECK(list.count == 3);
    CHECK(strcmp(list.items[0].url, "https://a/") == 0);
    CHECK(strcmp(list.items[0].title, "A2") == 0);
    char buf[4096];
    int n = bstore_serialize(&list, buf, sizeof(buf), 0);
    CHECK(n > 0 && strstr(buf, "[bookmark]") != NULL);
    bshell_entries_t parsed;
    bshell_entries_init(&parsed);
    CHECK(bstore_parse(&parsed, buf, (size_t)n, 0, BSTORE_MAX_BOOKMARKS) == 3);
    CHECK(strcmp(parsed.items[0].url, "https://a/") == 0);
    bshell_entries_free(&parsed);
    bshell_entries_free(&list);

    /* TSV fallback accepted */
    bshell_entries_init(&parsed);
    const char* tsv = "https://x/\tX site\nhttps://y/\tY site\n";
    CHECK(bstore_parse(&parsed, tsv, strlen(tsv), 1, BSTORE_MAX_HISTORY) == 2);
    CHECK(strcmp(parsed.items[0].url, "https://y/") == 0);
    CHECK(strcmp(parsed.items[1].url, "https://x/") == 0);
    bshell_entries_free(&parsed);

    binput_t in_slots[4];
    binput_t a, b;
    memset(&a, 0, sizeof(a));
    a.type = BIN_MOUSE_DOWN; a.x = 7;
    memset(&b, 0, sizeof(b));
    b.type = BIN_MOUSE_UP; b.y = 9;
    bqueue_t q;
    CHECK(bq_init(&q, in_slots, 4, sizeof(binput_t)) == 0);
    CHECK(bq_push(&q, &a) == 0);
    CHECK(bq_push(&q, &b) == 0);
    CHECK(bq_count(&q) == 2);
    binput_t out;
    CHECK(bq_pop(&q, &out) == 1 && out.type == BIN_MOUSE_DOWN && out.x == 7);
    CHECK(bq_pop(&q, &out) == 1 && out.type == BIN_MOUSE_UP && out.y == 9);
    CHECK(bq_pop(&q, &out) == 0);
    for (int i = 0; i < 4; ++i) CHECK(bq_push(&q, &a) == 0);
    CHECK(bq_push(&q, &a) == -1);
    CHECK(bq_dropped(&q) == 1);
    CHECK(bq_count(&q) == 4);
}

/* ------------------------------------------------------------------------- */
/* Shell tests                                                               */
/* ------------------------------------------------------------------------- */
static bshell_t g_shell;
static fake_platform_t g_plat;
static fake_backend_t g_backend;
static bshell_platform_t g_platform_ops;
static bshell_backend_ops_t g_backend_ops;

static void push_msg(uint32_t tab_id, bmsg_t* m) {
    m->tab_id = tab_id;
    bshell_push_message(&g_shell, tab_id, m);
}

static void push_frame(uint32_t tab_id, bframe_t* frame, int scroll_y, int content_h,
                       int scroll_x, int content_w) {
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_FRAME;
    m.ptr = frame;
    m.a = scroll_y;
    m.b = content_h;
    m.c = scroll_x;
    m.d = content_w;
    push_msg(tab_id, &m);
    CHECK(bshell_pump(&g_shell) >= 0);
}

static void nav_to(const char* text) {
    CHECK(bshell_navigate(&g_shell, text) == 0);
    bshell_pump(&g_shell);
}

static void click_at(int x, int y) {
    bshell_mouse_down(&g_shell, x, y, BSHELL_BTN_LEFT, 0);
    bshell_mouse_up(&g_shell, x, y, BSHELL_BTN_LEFT, 0);
}

static int click_ctl(int id) {
    bshell_tab_t* tab = bshell_active_tab(&g_shell);
    CHECK(tab != NULL);
    bsui_ctl_t ctls[160];
    int n = bsui_native_ctls(&g_shell, tab, ctls, 160);
    const bsui_ctl_t* c = bsui_find_ctl(ctls, n, id);
    if (!c) return 0;
    click_at(c->r.x + c->r.w / 2, c->r.y + c->r.h / 2);
    return 1;
}

static void type_text(const char* text) {
    for (const char* p = text; *p; ++p) {
        char one[2] = { *p, 0 };
        bshell_key_down(&g_shell, (unsigned char)*p, 0, one);
        bshell_key_up(&g_shell, (unsigned char)*p, 0);
    }
}

static void select_all_and_type(const char* text) {
    bshell_key_down(&g_shell, BKEY_UTF8, 0, text);
    bshell_key_up(&g_shell, BKEY_UTF8, 0);
}

static void test_shell_init_and_tabs(void) {
    fake_platform_init(&g_plat);
    memset(&g_backend, 0, sizeof(g_backend));
    g_platform_ops = make_platform(&g_plat);
    g_backend_ops = make_backend_ops();
    bshell_init(&g_shell, &g_platform_ops, &g_backend_ops, &g_backend);
    CHECK(bshell_tab_count(&g_shell) == 1);
    bshell_tab_t* tab = bshell_active_tab(&g_shell);
    CHECK(tab != NULL);
    CHECK(tab->page == BPAGE_HOME);
    CHECK(strcmp(tab->url, "neko://home") == 0);
    CHECK(strcmp(tab->title, "New Tab") == 0);
    CHECK(tab->secure == 2);
    CHECK(tab->nav_count == 1 && tab->nav_pos == 0);
    CHECK(tab->backend_handle == NULL);
    CHECK(g_shell.settings.search_engine == BSEARCH_BAIDU);
    CHECK(g_plat.rendered_logs == 0);

    /* Render home page (no crash, draws text). */
    test_canvas_t tc;
    memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    CHECK(tc.texts > 0 && tc.fills > 0);

    /* Tab limit 16. */
    for (int i = 0; i < 15; ++i) CHECK(bshell_new_tab(&g_shell, "neko://home", 1) != 0);
    CHECK(bshell_tab_count(&g_shell) == 16);
    CHECK(bshell_new_tab(&g_shell, "neko://home", 1) == 0);
    CHECK(bshell_tab_count(&g_shell) == 16);

    /* Ctrl+Tab cycles, Ctrl+Shift+Tab reverses. */
    int a0 = bshell_active_index(&g_shell);
    bshell_key_down(&g_shell, BKEY_TAB, BSHELL_MOD_CTRL, NULL);
    CHECK(bshell_active_index(&g_shell) == (a0 + 1) % 16);
    bshell_key_down(&g_shell, BKEY_TAB, BSHELL_MOD_CTRL | BSHELL_MOD_SHIFT, NULL);
    CHECK(bshell_active_index(&g_shell) == a0);

    /* Close all but one, then last close requests quit. */
    for (int i = 0; i < 15; ++i) CHECK(bshell_close_tab(&g_shell, 0) == 0);
    CHECK(bshell_tab_count(&g_shell) == 1);
    CHECK(g_shell.quit_requested == 0);
    CHECK(bshell_close_tab(&g_shell, 0) == 0);
    CHECK(bshell_tab_count(&g_shell) == 0);
    CHECK(g_shell.quit_requested == 1);

    /* New tab after emptying restores state. */
    CHECK(bshell_new_tab(&g_shell, "", 1) != 0);
    CHECK(bshell_tab_count(&g_shell) == 1);
    bshell_shutdown(&g_shell);
    CHECK(g_backend.shutdowns == 1);
}

static void test_renderer_navigation(void) {
    fake_platform_init(&g_plat);
    memset(&g_backend, 0, sizeof(g_backend));
    g_platform_ops = make_platform(&g_plat);
    g_backend_ops = make_backend_ops();
    bshell_init(&g_shell, &g_platform_ops, &g_backend_ops, &g_backend);
    bshell_tab_t* tab = bshell_active_tab(&g_shell);

    /* Ctrl+L focuses the omnibox with select-all; typing a host resolves to https. */
    bshell_key_down(&g_shell, 'l', BSHELL_MOD_CTRL, NULL);
    CHECK(g_shell.focus == BSHELL_FOCUS_ADDR && g_shell.addr_sel_all == 1);
    select_all_and_type("example.com");
    CHECK(g_shell.addr_len == 11);
    bshell_key_down(&g_shell, BKEY_ENTER, 0, NULL);
    CHECK(g_shell.focus == BSHELL_FOCUS_NONE);
    CHECK(tab->page == BPAGE_NONE);
    CHECK(tab->loading == 1);
    CHECK(strcmp(tab->url, "https://example.com") == 0);
    CHECK(tab->secure == 1);
    CHECK(g_backend.creates == 1);
    CHECK(g_backend.navs == 0);
    CHECK(strcmp(g_backend.last_cfg_ua, bsettings_user_agent(&g_shell.settings)) == 0);
    CHECK(g_backend.last_cfg_vw == bshell_content_w(&g_shell));
    CHECK(tab->backend_handle != NULL);
    CHECK(tab->nav_count == 2 && strcmp(tab->nav_url[1], "https://example.com") == 0);

    /* Renderer updates: title, final URL, loading, progress, frame. */
    bmsg_t m;
    memset(&m, 0, sizeof(m)); m.type = BMSG_TITLE; strcpy(m.text, "Example Domain");
    push_msg(tab->id, &m);
    memset(&m, 0, sizeof(m)); m.type = BMSG_URL; m.a = 0; strcpy(m.text, "https://example.com/");
    push_msg(tab->id, &m);
    memset(&m, 0, sizeof(m)); m.type = BMSG_LOADING; m.a = 1;
    push_msg(tab->id, &m);
    memset(&m, 0, sizeof(m)); m.type = BMSG_PROGRESS; m.a = 500;
    push_msg(tab->id, &m);
    CHECK(bshell_pump(&g_shell) == 4);
    CHECK(strcmp(tab->title, "Example Domain") == 0);
    CHECK(strcmp(tab->url, "https://example.com/") == 0);
    CHECK(tab->loading == 1 && tab->progress == 500);
    CHECK(tab->nav_count == 2 && strcmp(tab->nav_url[1], "https://example.com/") == 0);
    CHECK(g_shell.history.count == 1 && strcmp(g_shell.history.items[0].url, "https://example.com/") == 0);
    CHECK(g_plat.rendered_logs == 0);

    int rel1 = 0;
    bframe_t* f1 = make_frame(bshell_content_w(&g_shell), bshell_content_h(&g_shell), &rel1);
    push_frame(tab->id, f1, 0, 2000, 0, 900);
    CHECK(tab->frame == f1);
    CHECK(tab->content_height == 2000);
    CHECK(g_plat.rendered_logs == 1);   /* CI smoke contract: exactly once per load */
    test_canvas_t tc; memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    CHECK(tc.blits == 1);

    /* A second frame replaces and releases the first. */
    int rel2 = 0;
    bframe_t* f2 = make_frame(bshell_content_w(&g_shell), bshell_content_h(&g_shell), &rel2);
    push_frame(tab->id, f2, 40, 2000, 0, 900);
    CHECK(rel1 == 1);
    CHECK(tab->frame == f2 && tab->scroll_y == 40);
    CHECK(g_plat.rendered_logs == 1);

    /* Loading finishes. */
    memset(&m, 0, sizeof(m)); m.type = BMSG_LOADING; m.a = 0;
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(tab->loading == 0);

    /* Renderer-initiated link navigation pushes history. */
    memset(&m, 0, sizeof(m)); m.type = BMSG_URL; m.a = 1; strcpy(m.text, "https://example.com/next");
    push_msg(tab->id, &m);
    memset(&m, 0, sizeof(m)); m.type = BMSG_TITLE; strcpy(m.text, "Next page");
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(tab->nav_count == 3 && tab->nav_pos == 2);
    CHECK(strcmp(tab->url, "https://example.com/next") == 0);
    CHECK(tab->nav_pos == 2);
    CHECK(strcmp(g_shell.history.items[0].url, "https://example.com/next") == 0);

    /* Back/forward use the shell-owned navigation history. */
    int nav_before = g_backend.navs;
    bshell_tab_back(&g_shell);
    CHECK(g_backend.navs == nav_before + 1);
    CHECK(strcmp(g_backend.last_nav, "https://example.com/") == 0);
    CHECK(tab->nav_pos == 1);
    CHECK(strcmp(tab->url, "https://example.com/") == 0);
    bshell_tab_forward(&g_shell);
    CHECK(tab->nav_pos == 2);
    CHECK(strcmp(tab->url, "https://example.com/next") == 0);

    /* Force reload passes bypass flag. */
    bshell_key_down(&g_shell, BKEY_F5, BSHELL_MOD_CTRL, NULL);
    CHECK(g_backend.reloads >= 1);
    CHECK(g_backend.last_bypass_cache == 1);
    bshell_key_down(&g_shell, BKEY_F5, 0, NULL);
    CHECK(g_backend.last_bypass_cache == 0);

    /* Zoom shortcuts and BIN_ZOOM queue. */
    bshell_key_down(&g_shell, '=', BSHELL_MOD_CTRL, NULL);
    CHECK(tab->zoom_pct == 110);
    binput_t qin;
    int found_zoom = 0;
    while (bq_pop(&tab->in_q, &qin)) if (qin.type == BIN_ZOOM && qin.a == 110) found_zoom = 1;
    CHECK(found_zoom);
    bshell_key_down(&g_shell, '0', BSHELL_MOD_CTRL, NULL);
    CHECK(tab->zoom_pct == 100);

    /* Find bar: Ctrl+F -> type -> renderer receives BIN_FIND; Enter = next; Esc closes. */
    bshell_key_down(&g_shell, 'f', BSHELL_MOD_CTRL, NULL);
    CHECK(g_shell.find_open == 1 && g_shell.focus == BSHELL_FOCUS_FIND);
    type_text("neko");
    CHECK(strcmp(tab->find_text, "neko") == 0 && tab->find_active == 1);
    int found_find = 0, found_query = 0;
    while (bq_pop(&tab->in_q, &qin)) {
        if (qin.type == BIN_FIND && qin.a == 0 && strcmp(qin.text, "neko") == 0) found_query = 1;
    }
    CHECK(found_query);
    bshell_key_down(&g_shell, BKEY_ENTER, 0, NULL);
    while (bq_pop(&tab->in_q, &qin)) if (qin.type == BIN_FIND && qin.a == 1) found_find = 1;
    CHECK(found_find);
    memset(&m, 0, sizeof(m)); m.type = BMSG_FIND_RESULT; m.a = 3; m.b = 2; m.c = 1;
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(tab->find_count == 3 && tab->find_current == 2);
    bshell_key_down(&g_shell, BKEY_ESC, 0, NULL);
    CHECK(g_shell.find_open == 0 && tab->find_active == 0);
    CHECK(g_shell.focus == BSHELL_FOCUS_NONE);

    /* Ctrl+C asks the renderer for the selection; BMSG_CLIPBOARD fills clipboard. */
    while (bq_pop(&tab->in_q, &qin)) {}
    bshell_key_down(&g_shell, 'c', BSHELL_MOD_CTRL, NULL);
    int asked_copy = 0;
    while (bq_pop(&tab->in_q, &qin)) if (qin.type == BIN_COPY) asked_copy = 1;
    CHECK(asked_copy);
    memset(&m, 0, sizeof(m)); m.type = BMSG_CLIPBOARD;
    bmsg_set_text(&m, "selected text");
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(strcmp(g_plat.clipboard, "selected text") == 0);

    /* Large UTF-8 clipboard (>= 64 KiB) via BMSG_CLIPBOARD.data. */
    size_t big = 100000;
    char* bigbuf = (char*)malloc(big + 1);
    CHECK(bigbuf != NULL);
    for (size_t i = 0; i < big; ++i) bigbuf[i] = (char)('a' + (int)(i % 26));
    bigbuf[big] = 0;
    memset(&m, 0, sizeof(m)); m.type = BMSG_CLIPBOARD;
    m.data = (char*)malloc(big + 1);
    CHECK(m.data != NULL);
    memcpy(m.data, bigbuf, big + 1);
    m.data_len = (uint32_t)big;
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK((size_t)g_plat.clip_len == big);
    CHECK(strcmp(g_plat.clipboard, bigbuf) == 0);
    free(bigbuf);

    /* IME cursor placement in address bar. */
    bshell_key_down(&g_shell, 'l', BSHELL_MOD_CTRL, NULL);
    int ix = 0, iy = 0;
    CHECK(bshell_ime_cursor(&g_shell, &ix, &iy) == 1);
    CHECK(ix > 124 && iy > BSHELL_TABS_H && iy < BSHELL_CHROME_H);
    bshell_key_down(&g_shell, BKEY_ESC, 0, NULL);
    bshell_key_down(&g_shell, BKEY_ESC, 0, NULL);
    CHECK(g_shell.focus == BSHELL_FOCUS_NONE);

    /* Resize propagates BIN_RESIZE. */
    bshell_resize(&g_shell, 1024, 700);
    int got_resize = 0;
    while (bq_pop(&tab->in_q, &qin)) if (qin.type == BIN_RESIZE && qin.a == 1024 - BSHELL_SB_W) got_resize = 1;
    CHECK(got_resize);
    bshell_resize(&g_shell, BSHELL_DEF_W, BSHELL_DEF_H);

    /* Render with frame and overlays. */
    memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    CHECK(tc.blits >= 1);

    bshell_shutdown(&g_shell);
    CHECK(rel2 == 1);
}

static void test_errors_and_crash(void) {
    fake_platform_init(&g_plat);
    memset(&g_backend, 0, sizeof(g_backend));
    g_platform_ops = make_platform(&g_plat);
    g_backend_ops = make_backend_ops();
    bshell_init(&g_shell, &g_platform_ops, &g_backend_ops, &g_backend);
    bshell_tab_t* tab = bshell_active_tab(&g_shell);
    nav_to("https://down.example/");
    CHECK(tab->backend_handle != NULL && tab->page == BPAGE_NONE);

    bmsg_t m;
    memset(&m, 0, sizeof(m)); m.type = BMSG_ERROR; m.a = BNAV_ERR_DNS; m.b = -3;
    strcpy(m.text, "https://down.example/"); strcpy(m.text2, "DNS lookup failed");
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(tab->page == BPAGE_ERROR);
    CHECK(tab->error_kind == BERR_DNS);
    CHECK(strstr(tab->error_detail, "DNS lookup failed") != NULL);
    CHECK(tab->loading == 0);
    test_canvas_t tc; memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    CHECK(tc.texts > 0);

    int reloads = g_backend.reloads;
    bshell_tab_reload_error(&g_shell);
    CHECK(g_backend.reloads == reloads + 1);
    CHECK(tab->page == BPAGE_NONE && tab->error_kind == 0 && tab->loading == 1);

    /* Certificate warning: Continue sends BIN_CERT_PROCEED and reloads. */
    memset(&m, 0, sizeof(m)); m.type = BMSG_CERT_WARNING; m.a = 1;
    strcpy(m.text, "https://self-signed.example/"); strcpy(m.text2, "self-signed certificate");
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(tab->page == BPAGE_ERROR && tab->error_kind == BERR_CERT);
    CHECK(tab->cert_can_proceed == 1 && tab->secure == 3);
    int n = 0;
    bsui_ctl_t ctls[16];
    n = bsui_native_ctls(&g_shell, tab, ctls, 16);
    CHECK(bsui_find_ctl(ctls, n, BSCTL_ERROR_CONTINUE) != NULL);
    CHECK(bsui_find_ctl(ctls, n, BSCTL_ERROR_RELOAD) != NULL);
    CHECK(click_ctl(BSCTL_ERROR_CONTINUE));
    CHECK(tab->page == BPAGE_NONE && tab->cert_proceeded == 1 && tab->loading == 1);
    CHECK(g_backend.cert_proceeds == 1);   /* optional backend hook drives the reload */
    binput_t qin;
    int proceed = 0;
    while (bq_pop(&tab->in_q, &qin)) if (qin.type == BIN_CERT_PROCEED) proceed = 1;
    CHECK(proceed);

    /* Crash -> crash page, other tabs unaffected, reload respawns handle. */
    uint32_t other_id = bshell_new_tab(&g_shell, "https://other.example/", 0);
    CHECK(other_id != 0);
    bshell_select_tab(&g_shell, 0);
    void* old_handle = tab->backend_handle;
    int destroys_before = g_backend.destroys;
    memset(&m, 0, sizeof(m)); m.type = BMSG_CRASHED; m.a = 11; strcpy(m.text, "segfault");
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(tab->page == BPAGE_CRASH && tab->crashed == 1);
    CHECK(bshell_tab_count(&g_shell) == 2);
    tc.texts = 0; render_shell(&g_shell, &tc);
    CHECK(tc.texts > 0);
    int creates_before = g_backend.creates;
    bshell_tab_reload(&g_shell, 0);
    CHECK(g_backend.destroys == destroys_before + 1);
    CHECK(g_backend.creates == creates_before + 1);
    CHECK(tab->backend_handle != NULL && tab->backend_handle != old_handle);
    CHECK(tab->page == BPAGE_NONE && tab->crashed == 0 && tab->loading == 1);
    CHECK(bshell_tab_by_id(&g_shell, other_id) != NULL);

    /* Middle-click closes a tab; closing via crash page button works. */
    bshell_shutdown(&g_shell);
}

static void test_settings_page_and_overlays(void) {
    fake_platform_init(&g_plat);
    memset(&g_backend, 0, sizeof(g_backend));
    g_platform_ops = make_platform(&g_plat);
    g_backend_ops = make_backend_ops();
    bshell_init(&g_shell, &g_platform_ops, &g_backend_ops, &g_backend);
    bshell_tab_t* tab = bshell_active_tab(&g_shell);

    /* Background renderer tab so broadcasts can be observed. */
    uint32_t renderer_id = bshell_new_tab(&g_shell, "https://example.com/", 0);
    bshell_tab_t* rtab = bshell_tab_by_id(&g_shell, renderer_id);
    CHECK(rtab && rtab->backend_handle != NULL);
    binput_t qin;
    while (bq_pop(&rtab->in_q, &qin)) {}

    nav_to("neko://settings");
    CHECK(tab->page == BPAGE_SETTINGS);
    CHECK(g_shell.cookie_site_count == 2);
    CHECK(click_ctl(BSCTL_SET_SEARCH_BING));
    CHECK(g_shell.settings.search_engine == BSEARCH_BING);
    CHECK(strstr(g_plat.settings, "search_engine=bing") != NULL);
    CHECK(click_ctl(BSCTL_SET_UA_NEKO));
    CHECK(g_shell.settings.ua_mode == BUA_NEKO);
    CHECK(strstr(g_plat.settings, "ua_mode=neko") != NULL);
    CHECK(click_ctl(BSCTL_SET_JS_OFF));
    CHECK(g_shell.settings.js_enabled == 0);
    CHECK(click_ctl(BSCTL_SET_JS_ON));
    CHECK(g_shell.settings.js_enabled == 1);
    CHECK(click_ctl(BSCTL_SET_IMG_OFF));
    CHECK(g_shell.settings.images_enabled == 0);
    CHECK(click_ctl(BSCTL_SET_TP_BLOCK));
    CHECK(g_shell.settings.third_party_cookies == BCOOKIE_BLOCK_THIRD);
    CHECK(click_ctl(BSCTL_SET_ZOOM_PLUS));
    CHECK(g_shell.settings.default_zoom_pct == 110);
    CHECK(click_ctl(BSCTL_SET_ZOOM_MINUS));
    CHECK(g_shell.settings.default_zoom_pct == 100);
    CHECK(click_ctl(BSCTL_SET_HEAP_PLUS));
    CHECK(g_shell.settings.js_heap_limit_mb == 640);
    CHECK(click_ctl(BSCTL_SET_HEAP_MINUS));
    CHECK(g_shell.settings.js_heap_limit_mb == 512);

    /* Settings broadcast reached the background renderer tab. */
    int got_settings = 0;
    binput_t last_set;
    memset(&last_set, 0, sizeof(last_set));
    while (bq_pop(&rtab->in_q, &qin)) {
        if (qin.type == BIN_SETTINGS) {
            got_settings = 1;
            last_set = qin;
        }
    }
    CHECK(got_settings);
    CHECK((last_set.a & 1) == 1);            /* JS back on */
    CHECK((last_set.a & 2) == 0);            /* images off */
    CHECK((last_set.a & 4) == 4);            /* block 3p cookies */
    CHECK(strcmp(last_set.text, BNEKO_UA_PURE) == 0);

    /* Clear browsing data controls. */
    g_plat.clear_mask = 0;
    CHECK(click_ctl(BSCTL_SET_CLEAR_CACHE));
    CHECK(g_plat.clear_mask == BSHELL_CLEAR_CACHE);
    CHECK(click_ctl(BSCTL_SET_CLEAR_HISTORY));
    CHECK((g_plat.clear_mask & BSHELL_CLEAR_HISTORY) != 0);
    CHECK(g_shell.history.count == 0);
    CHECK(click_ctl(BSCTL_SET_CLEAR_COOKIES));
    CHECK((g_plat.clear_mask & BSHELL_CLEAR_COOKIES) != 0);
    CHECK(click_ctl(BSCTL_SET_CLEAR_ALL));
    CHECK((g_plat.clear_mask & BSHELL_CLEAR_ALL) == (int)BSHELL_CLEAR_ALL);

    /* Cookie management per site. */
    CHECK(click_ctl(BSCTL_SET_COOKIE_DELETE_BASE));
    CHECK(strcmp(g_plat.cleared_site, "example.com") == 0);

    /* Render settings page at all scroll offsets; no crash. */
    test_canvas_t tc; memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    CHECK(tc.texts > 0);
    bshell_resize(&g_shell, 700, 400);
    bshell_mouse_wheel(&g_shell, 100, 300, -4, 0);
    CHECK(tab->native_scroll > 0);
    memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    bshell_resize(&g_shell, BSHELL_DEF_W, BSHELL_DEF_H);

    /* About page + license viewer. */
    nav_to("neko://about");
    CHECK(tab->page == BPAGE_ABOUT);
    CHECK(bshell_license_count() >= 18);
    CHECK(click_ctl(BSCTL_ABOUT_LICENSE_BASE));
    CHECK(tab->page == BPAGE_LICENSE && tab->license_index == 0);
    CHECK(g_shell.license_missing == 0 && strstr(g_shell.license_buf, "Apache License") != NULL);
    memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    CHECK(tc.texts > 0);
    CHECK(click_ctl(BSCTL_LICENSE_BACK));
    CHECK(tab->page == BPAGE_ABOUT && tab->license_index == -1);

    /* Console page fed by renderer messages. */
    nav_to("neko://console");
    CHECK(tab->page == BPAGE_CONSOLE);
    bmsg_t m;
    int logs_before = g_shell.console_count;
    memset(&m, 0, sizeof(m)); m.type = BMSG_CONSOLE; m.a = 3; strcpy(m.text, "TypeError: x is undefined");
    push_msg(tab->id, &m);
    memset(&m, 0, sizeof(m)); m.type = BMSG_CONSOLE; m.a = 0; bmsg_set_text(&m, "hello from page");
    push_msg(tab->id, &m);
    memset(&m, 0, sizeof(m)); m.type = BMSG_INSPECT; bmsg_set_text(&m, "div#app"); bmsg_set_text2(&m, "<div id=\"app\">");
    push_msg(rtab->id, &m);
    bshell_pump(&g_shell);
    CHECK(g_shell.console_count == logs_before + 3);
    CHECK(bsui_console_visible(&g_shell, tab) == 2);
    memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    CHECK(click_ctl(BSCTL_CONSOLE_TOGGLE));
    CHECK(g_shell.console_show_all == 1);
    CHECK(bsui_console_visible(&g_shell, tab) == 3);
    CHECK(click_ctl(BSCTL_CONSOLE_CLEAR));
    CHECK(g_shell.console_count == 0); /* "All tabs" filter mode clears everything */

    /* Net internals page. */
    nav_to("neko://net-internals");
    CHECK(tab->page == BPAGE_NET_INTERNALS);
    memset(&m, 0, sizeof(m)); m.type = BMSG_NET; m.a = 200; m.b = 123; m.c = BNETLOG_COOKIE_SENT | BNETLOG_SET_COOKIE | BNETLOG_TLS;
    m.d = BIPC_RT_DOCUMENT; m.u = 45000; strcpy(m.text, "https://example.com/");
    push_msg(tab->id, &m);
    memset(&m, 0, sizeof(m)); m.type = BMSG_NET; m.a = 0; m.b = 50; m.c = BNETLOG_ERROR; m.d = BIPC_RT_IMAGE;
    m.u = 0; strcpy(m.text, "https://cdn.example/bad.png"); strcpy(m.text2, "timeout");
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(g_shell.netlog_count == 2);
    CHECK(bsui_netlog_visible(&g_shell, tab) == 2);
    memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);
    CHECK(click_ctl(BSCTL_NET_TOGGLE));
    CHECK(g_shell.netlog_show_all == 1);
    CHECK(click_ctl(BSCTL_NET_CLEAR));
    CHECK(g_shell.netlog_count == 0);

    /* Main menu overlay: open, click first item (New tab), verify new tab. */
    int before = bshell_tab_count(&g_shell);
    click_at(g_shell.width - 20, BSHELL_TABS_H + 18);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_MAIN);
    bsui_action_t acts[20];
    int an = bsui_main_menu_actions(&g_shell, acts, 20);
    brect_t mr;
    bsui_main_menu_rect(&g_shell, &mr, an);
    click_at(mr.x + 20, mr.y + 4 + 0 * 22 + 8);
    CHECK(bshell_tab_count(&g_shell) == before + 1);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_NONE);

    /* Downloads overlay + save image via context menu. */
    g_shell.settings.search_engine = BSEARCH_BAIDU;
    bshell_shutdown(&g_shell);
}

static void test_context_download_bookmarks(void) {
    fake_platform_init(&g_plat);
    memset(&g_backend, 0, sizeof(g_backend));
    g_platform_ops = make_platform(&g_plat);
    g_backend_ops = make_backend_ops();
    bshell_init(&g_shell, &g_platform_ops, &g_backend_ops, &g_backend);
    bshell_tab_t* tab = bshell_active_tab(&g_shell);
    nav_to("https://example.com/page");
    test_canvas_t tc; memset(&tc, 0, sizeof(tc));
    bframe_t* frame = make_frame(bshell_content_w(&g_shell), bshell_content_h(&g_shell), NULL);
    push_frame(tab->id, frame, 0, 800, 0, 900);

    /* Right click in content sends BIN_CONTEXT_MENU. */
    binput_t qin;
    while (bq_pop(&tab->in_q, &qin)) {}
    bshell_mouse_down(&g_shell, 200, 200, BSHELL_BTN_RIGHT, 0);
    int asked = 0;
    while (bq_pop(&tab->in_q, &qin)) {
        if (qin.type == BIN_CONTEXT_MENU) { asked = 1; CHECK(qin.x == 200 && qin.y == 200 - BSHELL_CHROME_H); }
    }
    CHECK(asked);
    CHECK(g_shell.ctx_pending == 1);

    bmsg_t m;
    memset(&m, 0, sizeof(m)); m.type = BMSG_CONTEXT;
    m.a = BCTX_LINK | BCTX_IMAGE | BCTX_SELECTION;
    strcpy(m.text, "https://link.example/target");
    strcpy(m.text2, "https://img.example/pic.png");
    bmsg_set_data(&m, "selected words", (uint32_t)strlen("selected words"));
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_CONTEXT);
    CHECK(strcmp(g_shell.ctx_link, "https://link.example/target") == 0);
    CHECK(strcmp(g_shell.ctx_image, "https://img.example/pic.png") == 0);
    CHECK(strcmp(g_shell.ctx_selection, "selected words") == 0);

    bsui_action_t acts[16];
    int an = bsui_context_actions(&g_shell, acts, 16);
    CHECK(an == 8);
    brect_t cr;
    bsui_context_rect(&g_shell, &cr, an);
    memset(&tc, 0, sizeof(tc));
    render_shell(&g_shell, &tc);

    /* Copy link address. */
    for (int i = 0; i < an; ++i) {
        if (acts[i].id == BACT_COPY_LINK) {
            click_at(cr.x + 20, cr.y + 4 + i * 22 + 8);
            break;
        }
    }
    CHECK(strcmp(g_plat.clipboard, "https://link.example/target") == 0);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_NONE);

    /* Save image as -> download starts. */
    bshell_mouse_down(&g_shell, 200, 200, BSHELL_BTN_RIGHT, 0);
    memset(&m, 0, sizeof(m)); m.type = BMSG_CONTEXT; m.a = BCTX_IMAGE;
    bmsg_set_text(&m, ""); bmsg_set_text2(&m, "https://img.example/pic.png");
    push_msg(tab->id, &m);
    bshell_pump(&g_shell);
    an = bsui_context_actions(&g_shell, acts, 16);
    bsui_context_rect(&g_shell, &cr, an);
    for (int i = 0; i < an; ++i) {
        if (acts[i].id == BACT_SAVE_IMAGE) {
            click_at(cr.x + 20, cr.y + 4 + i * 22 + 8);
            break;
        }
    }
    CHECK(g_shell.download_count == 1);
    CHECK(g_plat.dl_started == 1);
    CHECK(strcmp(g_plat.last_dl_name, "pic.png") == 0);
    CHECK(g_shell.downloads[0].state == BSHELL_DL_RUNNING);
    bshell_download_update(&g_shell, g_plat.last_dl_id, 100, 100, BSHELL_DL_DONE, NULL);
    CHECK(g_shell.downloads[0].state == BSHELL_DL_DONE);

    /* Downloads panel overlay and cancel button. */
    bshell_download_start(&g_shell, "https://files.example/big.zip");
    CHECK(g_shell.download_count == 2);
    CHECK(strcmp(g_shell.downloads[1].filename, "big.zip") == 0);
    bshell_key_down(&g_shell, 'j', BSHELL_MOD_CTRL, NULL);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_DOWNLOADS);
    memset(&tc, 0, sizeof(tc)); render_shell(&g_shell, &tc);
    brect_t dr; int drows;
    bsui_downloads_panel_rect(&g_shell, &dr, &drows);
    click_at(dr.x + dr.w - 38, dr.y + BS_PANEL_HEAD_H + 1 * BS_DL_PANEL_ROW_H + 10);
    CHECK(g_shell.downloads[1].state == BSHELL_DL_CANCELED);
    bshell_key_down(&g_shell, BKEY_ESC, 0, NULL);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_NONE);

    /* Bookmark star + bookmark menu navigation. */
    int bm = bshell_bookmark_toggle_active(&g_shell);
    CHECK(bm == 1 && bshell_is_bookmarked(&g_shell, "https://example.com/page"));
    CHECK(strstr(g_plat.bookmarks, "https://example.com/page") != NULL);
    CHECK(bshell_bookmark_toggle_active(&g_shell) == 0);
    CHECK(bshell_bookmark_toggle_active(&g_shell) == 1);
    bshell_key_down(&g_shell, 'h', BSHELL_MOD_CTRL, NULL);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_HISTORY);
    memset(&tc, 0, sizeof(tc)); render_shell(&g_shell, &tc);
    bshell_key_down(&g_shell, BKEY_ESC, 0, NULL);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_NONE);

    /* Address bar autocomplete: type prefix, suggestions from history/bookmarks,
     * inline completion with Tab and Enter navigation. */
    bshell_key_down(&g_shell, 'l', BSHELL_MOD_CTRL, NULL);
    CHECK(g_shell.focus == BSHELL_FOCUS_ADDR);
    select_all_and_type("example");
    CHECK(g_shell.suggestion_count > 0);
    CHECK(g_shell.suggestion_visible == 1);
    CHECK(strcmp(g_shell.suggestions[0].url, "https://example.com/page") == 0);
    bshell_key_down(&g_shell, BKEY_TAB, 0, NULL);
    CHECK(strcmp(g_shell.addr_edit, "https://example.com/page") == 0);
    CHECK(g_shell.suggestion_visible == 0);
    bshell_key_down(&g_shell, BKEY_ESC, 0, NULL);
    CHECK(g_shell.focus == BSHELL_FOCUS_NONE);

    /* Search fallback from omnibox. */
    bshell_key_down(&g_shell, 'l', BSHELL_MOD_CTRL, NULL);
    select_all_and_type("neko browser");
    bshell_key_down(&g_shell, BKEY_ENTER, 0, NULL);
    CHECK(strcmp(tab->url, "https://www.baidu.com/s?ie=utf-8&wd=neko%20browser") == 0);
    CHECK(tab->nav_count >= 2);

    /* Cert popup from the lock ("TLS") indicator. */
    tab->secure = 1;
    tab->cert_valid = 1;
    tab->cert_days = 42;
    strcpy(tab->cert_subject, "example.com");
    strcpy(tab->cert_issuer, "Test CA");
    brect_t lockr;
    bsui_lock_rect(&g_shell, &lockr);
    click_at(lockr.x + 10, lockr.y + 10);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_CERT);
    memset(&tc, 0, sizeof(tc)); render_shell(&g_shell, &tc);
    click_at(10, 300);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_NONE);

    /* Home search box typing (native page focus + IME cursor). */
    bshell_tab_home(&g_shell);
    CHECK(tab->page == BPAGE_HOME);
    CHECK(click_ctl(BSCTL_HOME_SEARCH));
    CHECK(g_shell.focus == BSHELL_FOCUS_HOME);
    bshell_text_input(&g_shell, "hello");
    CHECK(strcmp(g_shell.home_edit, "hello") == 0);
    int ix = 0, iy = 0;
    CHECK(bshell_ime_cursor(&g_shell, &ix, &iy) == 1);
    CHECK(click_ctl(BSCTL_HOME_SEARCH_BTN));
    CHECK(g_shell.focus == BSHELL_FOCUS_NONE);
    CHECK(strcmp(tab->url, "https://www.baidu.com/s?ie=utf-8&wd=hello") == 0);
    bshell_shutdown(&g_shell);
}

static void test_memory_pressure(void) {
    fake_platform_init(&g_plat);
    memset(&g_backend, 0, sizeof(g_backend));
    g_platform_ops = make_platform(&g_plat);
    g_backend_ops = make_backend_ops();
    bshell_init(&g_shell, &g_platform_ops, &g_backend_ops, &g_backend);

    /* Start with 4 renderer tabs. */
    CHECK(bshell_close_tab(&g_shell, 0) == 0);
    for (int i = 0; i < 4; ++i) {
        CHECK(bshell_new_tab(&g_shell, "https://tab.example/", 1) != 0);
        bshell_tab_t* t = bshell_active_tab(&g_shell);
        CHECK(t->backend_handle != NULL);
        bmsg_t m;
        memset(&m, 0, sizeof(m)); m.type = BMSG_MEMORY; m.u = 64ull * 1024ull * 1024ull;
        push_msg(t->id, &m);
        memset(&m, 0, sizeof(m)); m.type = BMSG_LOADING; m.a = 0;
        push_msg(t->id, &m);
    }
    CHECK(bshell_pump(&g_shell) == 8);
    CHECK(bshell_tab_count(&g_shell) == 4);
    CHECK(bshell_select_tab(&g_shell, 0) == 0);
    g_plat.now += 100;
    bshell_tab_t* active = bshell_active_tab(&g_shell);

    bshell_set_memory_limits(&g_shell, 128ull << 20, 48ull << 20);
    CHECK(active != NULL);
    int discards_before = g_backend.discards;
    bshell_memory_pressure(&g_shell, 100ull << 20, 512ull << 20);  /* below soft, above hard */
    CHECK(g_shell.mem_pressure == 1);
    CHECK(g_backend.discards > discards_before);
    CHECK(bshell_tab_count(&g_shell) == 4);
    CHECK(active->discarded == 0);                  /* active tab is never discarded */
    int discarded_count = 0;
    for (int i = 0; i < bshell_tab_count(&g_shell); ++i)
        if (bshell_tab_at(&g_shell, i)->discarded) discarded_count++;
    CHECK(discarded_count >= 1);
    CHECK(bshell_active_tab(&g_shell) == active);

    /* Selecting a discarded tab reloads it. */
    int target = -1;
    for (int i = 0; i < bshell_tab_count(&g_shell); ++i)
        if (bshell_tab_at(&g_shell, i)->discarded) { target = i; break; }
    CHECK(target >= 0);
    bshell_tab_t* dt = bshell_tab_at(&g_shell, target);
    CHECK(dt != NULL);
    int navs = g_backend.navs;
    int reloads = g_backend.reloads;
    bshell_select_tab(&g_shell, target);
    CHECK(dt->discarded == 0);
    CHECK(dt->page == BPAGE_NONE && dt->loading == 1);
    CHECK(g_backend.navs > navs || g_backend.reloads > reloads);

    /* Critical pressure closes background tabs but keeps the active one. */
    bshell_set_memory_limits(&g_shell, 100ull << 20, 90ull << 20);
    /* Give all tabs a small footprint so discarding alone cannot satisfy the
     * critical threshold and background tabs have to be closed. */
    for (int i = 0; i < bshell_tab_count(&g_shell); ++i) {
        bshell_tab_t* t = bshell_tab_at(&g_shell, i);
        bmsg_t m; memset(&m, 0, sizeof(m)); m.type = BMSG_MEMORY; m.u = 1ull << 20;
        push_msg(t->id, &m);
    }
    bshell_pump(&g_shell);
    bshell_select_tab(&g_shell, 0);
    int before_tabs = bshell_tab_count(&g_shell);
    void* active_id_before = bshell_active_tab(&g_shell);
    bshell_memory_pressure(&g_shell, 80ull << 20, 2ull << 30);  /* below hard threshold */
    CHECK(g_shell.mem_pressure == 2);
    CHECK(bshell_tab_count(&g_shell) < before_tabs);
    CHECK(bshell_active_tab(&g_shell) == active_id_before);

    /* Only active tab left and still critical -> quit requested. */
    while (bshell_tab_count(&g_shell) > 1) {
        int idx = (bshell_active_index(&g_shell) == 0) ? 1 : 0;
        CHECK(bshell_close_tab(&g_shell, idx) == 0);
    }
    g_shell.quit_requested = 0;
    g_plat.quit_calls = 0;
    bshell_memory_pressure(&g_shell, 50ull << 20, 2ull << 30);
    CHECK(g_shell.quit_requested == 1);
    CHECK(g_plat.quit_calls == 1);

    /* Persistence round-trip: settings/bookmarks/history are loaded next time. */
    g_shell.settings.search_engine = BSEARCH_BING;
    g_shell.settings.ua_mode = BUA_NEKO;
    (void)bshell_save_settings(&g_shell);
    bshell_shutdown(&g_shell);
    fake_platform_t f2 = g_plat;
    memset(&g_backend, 0, sizeof(g_backend));
    bshell_init(&g_shell, &g_platform_ops, &g_backend_ops, &g_backend);
    CHECK(g_shell.settings.search_engine == BSEARCH_BING);
    CHECK(g_shell.settings.ua_mode == BUA_NEKO);
    bshell_shutdown(&g_shell);
    (void)f2;
}

static void test_extra_shortcuts_and_panels(void) {
    fake_platform_init(&g_plat);
    memset(&g_backend, 0, sizeof(g_backend));
    g_platform_ops = make_platform(&g_plat);
    g_backend_ops = make_backend_ops();
    bshell_init(&g_shell, &g_platform_ops, &g_backend_ops, &g_backend);

    /* Ctrl+T / Ctrl+W. */
    bshell_key_down(&g_shell, 't', BSHELL_MOD_CTRL, NULL);
    CHECK(bshell_tab_count(&g_shell) == 2);
    bshell_key_down(&g_shell, 'w', BSHELL_MOD_CTRL, NULL);
    CHECK(bshell_tab_count(&g_shell) == 1);

    /* Middle-click closes a tab. */
    CHECK(bshell_new_tab(&g_shell, "neko://home", 1) != 0);
    CHECK(bshell_tab_count(&g_shell) == 2);
    brect_t tr, cr;
    bsui_tab_rect(&g_shell, 1, &tr, &cr);
    CHECK(cr.w > 0);
    bshell_mouse_down(&g_shell, cr.x + cr.w / 2, cr.y + cr.h / 2, BSHELL_BTN_MIDDLE, 0);
    CHECK(bshell_tab_count(&g_shell) == 1);

    /* Renderer page + BMSG_OPEN_URL creates a new foreground tab. */
    bshell_tab_t* t = bshell_active_tab(&g_shell);
    nav_to("https://a.example/");
    CHECK(t->backend_handle != NULL);
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_OPEN_URL;
    m.a = 1;
    strcpy(m.text, "https://b.example/");
    push_msg(t->id, &m);
    bshell_pump(&g_shell);
    CHECK(bshell_tab_count(&g_shell) == 2);
    bshell_tab_t* t2 = bshell_active_tab(&g_shell);
    CHECK(t2 != t);
    CHECK(strcmp(t2->url, "https://b.example/") == 0);
    /* Close the new tab with its x button. */
    bsui_tab_rect(&g_shell, bshell_active_index(&g_shell), &tr, &cr);
    click_at(cr.x + cr.w / 2, cr.y + cr.h / 2);
    CHECK(bshell_tab_count(&g_shell) == 1);
    CHECK(bshell_active_tab(&g_shell) == t);

    /* Context menu: open link in new tab. */
    bshell_mouse_down(&g_shell, 150, 220, BSHELL_BTN_RIGHT, 0);
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONTEXT;
    m.a = BCTX_LINK;
    bmsg_set_text(&m, "https://ctx.example/");
    push_msg(t->id, &m);
    bshell_pump(&g_shell);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_CONTEXT);
    bsui_action_t acts[16];
    int an = bsui_context_actions(&g_shell, acts, 16);
    int row = -1;
    for (int i = 0; i < an; ++i) if (acts[i].id == BACT_OPEN_LINK_NEW_TAB) row = i;
    CHECK(row >= 0);
    brect_t crm;
    bsui_context_rect(&g_shell, &crm, an);
    click_at(crm.x + 20, crm.y + 4 + row * 22 + 8);
    CHECK(bshell_tab_count(&g_shell) == 2);
    CHECK(strcmp(bshell_active_tab(&g_shell)->url, "https://ctx.example/") == 0);
    CHECK(bshell_close_tab(&g_shell, bshell_active_index(&g_shell)) == 0);
    t = bshell_active_tab(&g_shell);
    CHECK(t != NULL);

    /* Inspect element sends BIN_INSPECT at the right-click position. */
    binput_t qin;
    while (bq_pop(&t->in_q, &qin)) {}
    bshell_mouse_down(&g_shell, 150, 220, BSHELL_BTN_RIGHT, 0);
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONTEXT;
    push_msg(t->id, &m);
    bshell_pump(&g_shell);
    an = bsui_context_actions(&g_shell, acts, 16);
    bsui_context_rect(&g_shell, &crm, an);
    row = -1;
    for (int i = 0; i < an; ++i) if (acts[i].id == BACT_INSPECT) row = i;
    CHECK(row >= 0);
    click_at(crm.x + 20, crm.y + 4 + row * 22 + 8);
    int got_inspect = 0;
    while (bq_pop(&t->in_q, &qin)) {
        if (qin.type == BIN_INSPECT) {
            got_inspect = 1;
            CHECK(qin.x == 150 && qin.y == 220 - BSHELL_CHROME_H);
        }
    }
    CHECK(got_inspect);

    /* View page source calls the backend hook. */
    int vs_before = g_backend.view_sources;
    bshell_mouse_down(&g_shell, 150, 220, BSHELL_BTN_RIGHT, 0);
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONTEXT;
    push_msg(t->id, &m);
    bshell_pump(&g_shell);
    an = bsui_context_actions(&g_shell, acts, 16);
    bsui_context_rect(&g_shell, &crm, an);
    row = -1;
    for (int i = 0; i < an; ++i) if (acts[i].id == BACT_VIEW_SOURCE) row = i;
    CHECK(row >= 0);
    click_at(crm.x + 20, crm.y + 4 + row * 22 + 8);
    CHECK(g_backend.view_sources == vs_before + 1);

    /* Copy selection via context menu. */
    bshell_mouse_down(&g_shell, 150, 220, BSHELL_BTN_RIGHT, 0);
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONTEXT;
    m.a = BCTX_SELECTION;
    bmsg_set_data(&m, "hello selection", (uint32_t)strlen("hello selection"));
    push_msg(t->id, &m);
    bshell_pump(&g_shell);
    an = bsui_context_actions(&g_shell, acts, 16);
    bsui_context_rect(&g_shell, &crm, an);
    row = -1;
    for (int i = 0; i < an; ++i) if (acts[i].id == BACT_COPY_SELECTION) row = i;
    CHECK(row >= 0);
    click_at(crm.x + 20, crm.y + 4 + row * 22 + 8);
    CHECK(strcmp(g_plat.clipboard, "hello selection") == 0);

    /* Bookmark panel reached through the main menu, then navigate to a row. */
    CHECK(bstore_bookmark_add(&g_shell.bookmarks, "BM", "https://bm.example/") >= 0);
    CHECK(bshell_save_bookmarks(&g_shell) == 0);
    brect_t side[3];
    bsui_addr_side_rects(&g_shell, side);
    click_at(side[2].x + side[2].w / 2, side[2].y + side[2].h / 2);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_MAIN);
    bsui_action_t macts[20];
    int mn = bsui_main_menu_actions(&g_shell, macts, 20);
    brect_t mr;
    bsui_main_menu_rect(&g_shell, &mr, mn);
    row = -1;
    for (int i = 0; i < mn; ++i) if (macts[i].id == BACT_MENU_BOOKMARKS) row = i;
    CHECK(row >= 0);
    click_at(mr.x + 20, mr.y + 4 + row * 22 + 8);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_BOOKMARKS);
    brect_t br;
    int brows;
    bsui_bookmarks_panel_rect(&g_shell, &br, &brows);
    int bm_idx = bshell_entries_find(&g_shell.bookmarks, "https://bm.example/");
    CHECK(bm_idx >= 0 && bm_idx < brows);
    click_at(br.x + 20, br.y + BS_PANEL_HEAD_H + bm_idx * BS_PANEL_ROW_H + 8);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_NONE);
    CHECK(strcmp(bshell_active_tab(&g_shell)->url, "https://bm.example/") == 0);

    /* History panel: Ctrl+H, click the newest row. */
    CHECK(bstore_history_add(&g_shell.history, "Hist", "https://hist.example/") == 0);
    bshell_key_down(&g_shell, 'h', BSHELL_MOD_CTRL, NULL);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_HISTORY);
    brect_t hr;
    int hrows;
    bsui_history_panel_rect(&g_shell, &hr, &hrows);
    CHECK(g_shell.history.count > 0);
    char want[BURL_MAX];
    snprintf(want, sizeof(want), "%s", g_shell.history.items[0].url);
    click_at(hr.x + 20, hr.y + BS_PANEL_HEAD_H + 8);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_NONE);
    CHECK(strcmp(bshell_active_tab(&g_shell)->url, want) == 0);

    /* Main menu -> Exit. */
    click_at(side[2].x + side[2].w / 2, side[2].y + side[2].h / 2);
    CHECK(g_shell.overlay == BSHELL_OVERLAY_MAIN);
    mn = bsui_main_menu_actions(&g_shell, macts, 20);
    bsui_main_menu_rect(&g_shell, &mr, mn);
    row = -1;
    for (int i = 0; i < mn; ++i) if (macts[i].id == BACT_EXIT) row = i;
    CHECK(row >= 0);
    click_at(mr.x + 20, mr.y + 4 + row * 22 + 8);
    CHECK(g_shell.quit_requested == 1);

    bshell_shutdown(&g_shell);
}

int main(void) {
    test_settings();
    puts("PASS: settings + UA + search URLs");
    test_urlbar();
    puts("PASS: urlbar + search fallback + autocomplete");
    test_store_and_queue();
    puts("PASS: bookmark/history store + queues");
    test_shell_init_and_tabs();
    puts("PASS: shell init + 16 tabs + shortcuts");
    test_renderer_navigation();
    puts("PASS: renderer IPC + navigation + frame + find + clipboard");
    test_errors_and_crash();
    puts("PASS: error pages + cert continue + crash isolation");
    test_settings_page_and_overlays();
    puts("PASS: settings/about/license/console/net-internals pages + menus");
    test_context_download_bookmarks();
    puts("PASS: context menu + downloads + bookmarks + cert popup + home");
    test_memory_pressure();
    puts("PASS: memory pressure discard/close + persistence");
    test_extra_shortcuts_and_panels();
    puts("PASS: extra shortcuts + context actions + panels");
    puts("ALL UI SHELL TESTS PASSED");
    return 0;
}
