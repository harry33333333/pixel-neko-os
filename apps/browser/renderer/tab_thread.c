/* Per-tab renderer thread bridging shell_ipc queues to neko_renderer.
 * C11 + pthreads so it builds on both the host and the PXE posix runtime. */
#include "tab_thread.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* Optional JavaScript platform bridge. When js/neko_js.h is available (the
 * browser build links it) each tab gets one QuickJS realm bound to the
 * Lexbor document; host scripts are run after the static layout and events
 * are dispatched from the tab thread. Host builds of the renderer alone can
 * define NEKO_TAB_DISABLE_JS to omit it. */
#if !defined(NEKO_TAB_DISABLE_JS) && defined(__has_include)
#if __has_include("../js/neko_js.h")
#define NEKO_TAB_HAVE_JS 1
#include "../js/neko_js.h"
#endif
#endif

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <time.h>
#endif

#define TAB_URL_MAX 1024
#define TAB_USER_AGENT_MAX 192
#define TAB_MAX_INFLIGHT_FRAMES 2

typedef struct tab_frame_budget {
    volatile int inflight;
    volatile int refs;
} tab_frame_budget_t;

typedef struct tab_thread {
    bshell_tab_config_t cfg;
    bqueue_t *in_q;
    bqueue_t *out_q;

    pthread_t thread;
    int thread_started;
    int stop; /* accessed under lock */
    int discarded; /* renderer released, handle still valid */

    pthread_mutex_t lock;
    int has_pending_nav;
    char pending_url[TAB_URL_MAX];
    int pending_push;
    int pending_reload;
    int pending_bypass_cache;
    int pending_stop;
    int pending_discard;
    int pending_view_source;
    char pending_view_url[TAB_URL_MAX];

    neko_renderer *r;
    void *js; /* neko_js_t* when NEKO_TAB_HAVE_JS */
    void *js_hover_node;
    char *js_cookie; /* last document.cookie string pushed to platform.cookie_set */
    int initial_load_done;
    uint32_t frame_seq;
    uint32_t tab_id;
    uint64_t last_work_ms;
    uint64_t last_raf_ms;
    uint64_t last_paint_ms;
    int scripts_active;
    int frame_deferred;
    tab_frame_budget_t *frame_budget;
    int title_sent;
    char last_hover_url[TAB_URL_MAX];
    char last_title[TAB_URL_MAX];
    char current_url[TAB_URL_MAX];
} tab_thread_t;

static neko_tab_platform g_platform;
static int g_platform_set = 0;
static volatile int g_shutdown = 0;

void neko_tab_thread_set_platform(const neko_tab_platform *platform)
{
    if(!platform)
    {
        memset(&g_platform, 0, sizeof(g_platform));
        g_platform_set = 0;
        return;
    }
    g_platform = *platform;
    g_platform_set = 1;
}

static void tab_sleep_ms(int ms)
{
    if(g_platform_set && g_platform.sleep_ms)
    {
        g_platform.sleep_ms(g_platform.user, ms);
        return;
    }
#ifdef _WIN32
    Sleep((DWORD)ms);
#elif defined(NEKO_TARGET_PXE)
    (void)ms;
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static uint64_t tab_now_ms(void)
{
    if(g_platform_set && g_platform.now_ms) return g_platform.now_ms(g_platform.user);
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#elif !defined(CLOCK_MONOTONIC)
    /* picolibc without CLOCK_MONOTONIC: the PXE platform should provide now_ms. */
    return 0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

static void tab_platform_load_cb(void *user, int type, const char *url, const char *referrer, neko_resource_response *out)
{
    tab_thread_t *t = (tab_thread_t *)user;
    (void)type; (void)url; (void)referrer; (void)out;
    (void)t;
}

/* ---------------- platform hook adapters for the renderer ---------------- */

static int tab_load_resource(void *user, int type, const char *url, const char *referrer, neko_resource_response *out)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t) return -1;
    if(!g_platform_set || !g_platform.load_resource) return -1;
    return g_platform.load_resource(g_platform.user, t->tab_id, type, url, referrer, out);
}

static int tab_read_file(void *user, const char *path, const uint8_t **data, size_t *len, void **cookie,
                         void (**release)(void *))
{
    (void)user;
    if(!g_platform_set || !g_platform.read_file) return -1;
    return g_platform.read_file(g_platform.user, path, data, len, cookie, release);
}

/* ---------------- message helpers ---------------- */

static void tab_post(tab_thread_t *t, bmsg_t *m)
{
    if(!t || !t->out_q || !m) return;
    m->tab_id = t->tab_id;
    if(bq_push(t->out_q, m) != 0)
    {
        /* UI queue full: drop. */
        if(m->type == BMSG_FRAME && m->ptr)
        {
            bframe_t *f = (bframe_t *)m->ptr;
            if(f->release) f->release(f);
        }
        bmsg_free(m);
    }
}

static void tab_msg_text(tab_thread_t *t, uint32_t type, int a, int b, const char *text)
{
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type; m.a = a; m.b = b;
    if(text) bmsg_set_text(&m, text);
    tab_post(t, &m);
}

static void tab_msg_simple(tab_thread_t *t, uint32_t type, int a, int b, int c, int d)
{
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type; m.a = a; m.b = b; m.c = c; m.d = d;
    tab_post(t, &m);
}

static void tab_post_title(tab_thread_t *t)
{
    if(!t || !t->r) return;
    const char *title = neko_renderer_title(t->r);
    if(!title) title = "";
    if(t->title_sent && strcmp(title, t->last_title) == 0) return;
    t->title_sent = 1;
    snprintf(t->last_title, sizeof(t->last_title), "%s", title);
    tab_msg_text(t, BMSG_TITLE, 0, 0, title);
}

static void tab_post_error(tab_thread_t *t, int kind, const char *url, const char *detail)
{
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_ERROR;
    m.a = kind; m.b = 0;
    bmsg_set_text(&m, url ? url : "");
    bmsg_set_text2(&m, detail ? detail : "");
    tab_post(t, &m);
}

/* ---------------- renderer callbacks ---------------- */

static void tab_on_lifecycle(void *user, const char *event, int state)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !event) return;
    if(strcmp(event, "readystatechange") == 0)
    {
        if(state == 0) tab_msg_simple(t, BMSG_LOADING, 1, 0, 0, 0);
        else if(state == 1) tab_msg_simple(t, BMSG_PROGRESS, 600, 0, 0, 0);
        else if(state == 2)
        {
            tab_msg_simple(t, BMSG_PROGRESS, 1000, 0, 0, 0);
            tab_msg_simple(t, BMSG_LOADING, 0, 0, 0, 0);
        }
    }
    else if(strcmp(event, "title") == 0)
    {
        tab_post_title(t);
    }
    else if(strcmp(event, "cursor") == 0)
    {
        tab_msg_simple(t, BMSG_CURSOR, state, 0, 0, 0);
    }
}

static void tab_on_console(void *user, const neko_console_message *msg)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !msg) return;
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONSOLE;
    m.a = msg->level;
    m.b = msg->line;
    bmsg_set_text(&m, msg->text ? msg->text : "");
    bmsg_set_text2(&m, msg->source ? msg->source : "");
    tab_post(t, &m);
}

static void tab_on_navigate(void *user, const neko_navigation *nav)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !nav) return;
    const char *target = nav->target ? nav->target : "";
    if(nav->new_window || (target[0] == '_' && strcmp(target, "_self") != 0))
    {
        bmsg_t m;
        memset(&m, 0, sizeof(m));
        m.type = BMSG_OPEN_URL;
        m.a = 1; /* new foreground tab */
        bmsg_set_text(&m, nav->url ? nav->url : "");
        tab_post(t, &m);
        return;
    }
    if(nav->kind == 2 && nav->method && strcmp(nav->method, "post") == 0)
    {
        /* The shell IPC BMSG_URL has no POST body field; report a console
         * error instead of silently turning a POST form into a GET. */
        bmsg_t m;
        memset(&m, 0, sizeof(m));
        m.type = BMSG_CONSOLE;
        m.a = 3;
        bmsg_set_text(&m, "POST form submission is not supported by this renderer build yet");
        bmsg_set_text2(&m, nav->url ? nav->url : "");
        tab_post(t, &m);
        return;
    }
    pthread_mutex_lock(&t->lock);
    snprintf(t->pending_url, sizeof(t->pending_url), "%s", nav->url ? nav->url : "");
    t->has_pending_nav = 1;
    t->pending_push = 1;
    pthread_mutex_unlock(&t->lock);
}

static char *tab_strdup(const char *s)
{
    if(!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if(p) memcpy(p, s, n);
    return p;
}

/* ---------------- optional neko_js bridge ---------------- */
#ifdef NEKO_TAB_HAVE_JS

static int tab_ci_eq(const char *a, const char *b)
{
    if(!a || !b) return 0;
    while(*a && *b)
    {
        char x = *a++, y = *b++;
        if(x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if(y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if(x != y) return 0;
    }
    return *a == 0 && *b == 0;
}

typedef struct tab_fetch_blob {
    char *body;
    size_t body_len;
    char *ct_name;
    char *ct_value;
    char *url;
    char *status_text;
    neko_js_http_header_t header;
} tab_fetch_blob;

static void tab_js_fetch_free(void *user, void *handle)
{
    (void)user;
    tab_fetch_blob *b = (tab_fetch_blob *)handle;
    if(!b) return;
    free(b->body); free(b->ct_name); free(b->ct_value); free(b->url); free(b->status_text);
    free(b);
}

static int tab_js_fetch_sync(void *user, const neko_js_http_request_t *req, neko_js_http_response_t *res)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!res) return -1;
    memset(res, 0, sizeof(*res));
    if(!req || !res) return -1;
    res->request_id = req->request_id;
    if(!g_platform_set || (!g_platform.load_resource && !g_platform.http_request))
    {
        res->status = 0;
        res->error = "no network";
        return 0;
    }
    int is_get = !req->method || tab_ci_eq(req->method, "GET") || tab_ci_eq(req->method, "HEAD");
    if(!is_get && !g_platform.http_request)
    {
        res->status = 0;
        res->error = "non-GET requests require platform.http_request";
        return 0;
    }
    int type = NEKO_RES_XHR;
    const char *dot = strrchr(req->url, '.');
    if(dot && (tab_ci_eq(dot, ".js") || tab_ci_eq(dot, ".mjs"))) type = NEKO_RES_SCRIPT;
    neko_resource_response rr;
    memset(&rr, 0, sizeof(rr));
    int rc;
    if(g_platform.http_request)
    {
        size_t hn = req->header_count;
        const char **names = NULL, **values = NULL;
        if(hn)
        {
            names = (const char **)calloc(hn, sizeof(char *));
            values = (const char **)calloc(hn, sizeof(char *));
            for(size_t hi = 0; hi < hn && names && values; hi++)
            {
                names[hi] = req->headers[hi].name;
                values[hi] = req->headers[hi].value;
            }
        }
        rc = g_platform.http_request(g_platform.user, t->tab_id, req->method ? req->method : "GET", req->url,
                                     names, values, hn, req->body, req->body_len,
                                     req->credentials ? req->credentials : "same-origin", &rr);
        free(names); free(values);
    }
    else
    {
        rc = g_platform.load_resource(g_platform.user, t->tab_id, type, req->url, t->current_url, &rr);
    }
    if(rc != 0 || rr.error)
    {
        if(rr.release) rr.release(&rr);
        res->status = 0;
        res->error = "network error";
        return 0;
    }
    tab_fetch_blob *b = (tab_fetch_blob *)calloc(1, sizeof(*b));
    if(!b) { if(rr.release) rr.release(&rr); res->error = "out of memory"; return 0; }
    b->body = (char *)malloc(rr.len + 1);
    if(!b->body) { if(rr.release) rr.release(&rr); free(b); res->error = "out of memory"; return 0; }
    if(rr.data && rr.len) memcpy(b->body, rr.data, rr.len);
    b->body[rr.len] = 0;
    b->body_len = rr.len;
    b->url = tab_strdup(rr.final_url[0] ? rr.final_url : req->url);
    b->ct_name = tab_strdup("content-type");
    b->ct_value = tab_strdup(rr.mime[0] ? rr.mime : "application/octet-stream");
    b->status_text = tab_strdup("OK");
    b->header.name = b->ct_name;
    b->header.value = b->ct_value;
    res->status = rr.status ? rr.status : 200;
    res->status_text = b->status_text;
    res->headers = &b->header;
    res->header_count = 1;
    res->body = b->body;
    res->body_len = b->body_len;
    res->url = b->url;
    res->error = NULL;
    res->free_handle = b;
    if(rr.release) rr.release(&rr);
    return 0;
}

static uint64_t tab_js_now_cb(void *user) { (void)user; return tab_now_ms(); }

static void tab_js_navigate_cb(void *user, const char *url)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !url) return;
    pthread_mutex_lock(&t->lock);
    snprintf(t->pending_url, sizeof(t->pending_url), "%s", url);
    t->has_pending_nav = 1;
    t->pending_push = 1;
    pthread_mutex_unlock(&t->lock);
}

static void tab_js_console_cb(void *user, int level, const char *text)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t) return;
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONSOLE;
    m.a = level;
    bmsg_set_text(&m, text ? text : "");
    bmsg_set_text2(&m, "console");
    tab_post(t, &m);
}

static int tab_js_layout_cb(void *user, struct lxb_dom_node *node, neko_js_layout_metrics_t *out)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !t->r || !node || !out) return 0;
    neko_rect rc;
    if(neko_renderer_node_rect(t->r, node, &rc) != 1) return 0;
    double z = neko_renderer_get_zoom(t->r);
    if(z <= 0) z = 1.0;
    memset(out, 0, sizeof(*out));
    out->rect_x = (double)rc.x / z;
    out->rect_y = (double)rc.y / z;
    out->rect_width = (double)rc.w / z;
    out->rect_height = (double)rc.h / z;
    out->offset_left = out->rect_x;
    out->offset_top = out->rect_y;
    out->offset_width = out->rect_width;
    out->offset_height = out->rect_height;
    out->client_left = out->rect_x;
    out->client_top = out->rect_y;
    out->client_width = out->rect_width;
    out->client_height = out->rect_height;
    out->scroll_width = out->rect_width;
    out->scroll_height = out->rect_height;
    out->rendered = 1;
    return 1;
}

static int tab_js_viewport_cb(void *user, int *width, int *height, double *dpr)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !t->r) return 0;
    int vw = 0, vh = 0;
    neko_renderer_get_viewport_size(t->r, &vw, &vh);
    if(width) *width = vw;
    if(height) *height = vh;
    if(dpr)
    {
        double z = neko_renderer_get_zoom(t->r);
        *dpr = (double)neko_renderer_get_device_scale(t->r) * (z > 0 ? z : 1.0);
    }
    return 1;
}

static void tab_js_scroll_cb(void *user, struct lxb_dom_node *node, double x, double y)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !t->r) return;
    if(!node) neko_renderer_scroll_to(t->r, (int)x, (int)y);
    else neko_renderer_scroll_into_view_node(t->r, node);
}

static void tab_js_focus_cb(void *user, struct lxb_dom_node *node, int focused)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !t->r || !node) return;
    if(focused) neko_renderer_focus_node(t->r, node);
    else if(neko_renderer_focused_node(t->r) == node)
    {
        /* document.activeElement.blur(): drop focus via a Tab step is wrong;
         * the renderer API has no explicit blur, so clear it through ES by
         * dispatching blur only (litehtml focus stays until the next click). */
        neko_js_dispatch_event((neko_js_t *)t->js, node, "blur", 0, 0);
    }
}

static int tab_js_element_from_point_cb(void *user, double x, double y, struct lxb_dom_node **out)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !t->r || !out) return 0;
    neko_hit_result hit;
    memset(&hit, 0, sizeof(hit));
    if(neko_renderer_hit_test(t->r, (int)x, (int)y, &hit) != 0 || !hit.node) return 0;
    *out = hit.node;
    return 1;
}

/* Optional platform-backed JS host hooks (storage, random, dialogs). */
static int tab_js_storage_get_cb(void *user, int area, const char *origin, const char *key, char *out, size_t cap)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !g_platform_set || !g_platform.storage_get) return -1;
    return g_platform.storage_get(g_platform.user, t->tab_id, area, origin, key, out, cap);
}

static int tab_js_storage_set_cb(void *user, int area, const char *origin, const char *key, const char *value, size_t value_len)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !g_platform_set || !g_platform.storage_set) return -1;
    return g_platform.storage_set(g_platform.user, t->tab_id, area, origin, key, value, value_len);
}

static int tab_js_storage_keys_cb(void *user, int area, const char *origin,
                                  void (*cb)(void *cb_user, const char *key, size_t key_len), void *cb_user)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !g_platform_set || !g_platform.storage_keys) return -1;
    return g_platform.storage_keys(g_platform.user, t->tab_id, area, origin, cb, cb_user);
}

static int tab_js_random_cb(void *user, void *out, size_t len)
{
    (void)user;
    if(!g_platform_set || !g_platform.random_bytes) return -1;
    return g_platform.random_bytes(g_platform.user, out, len);
}

static void tab_js_alert_cb(void *user, const char *message)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t) return;
    if(g_platform_set && g_platform.alert)
    {
        g_platform.alert(g_platform.user, t->tab_id, message ? message : "");
        return;
    }
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONSOLE;
    m.a = 1;
    bmsg_set_text(&m, message ? message : "");
    bmsg_set_text2(&m, "alert");
    tab_post(t, &m);
}

static int tab_js_confirm_cb(void *user, const char *message)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(t && g_platform_set && g_platform.confirm) return g_platform.confirm(g_platform.user, t->tab_id, message ? message : "");
    return 0;
}

static char *tab_js_prompt_cb(void *user, const char *message, const char *def)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(t && g_platform_set && g_platform.prompt) return g_platform.prompt(g_platform.user, t->tab_id, message ? message : "", def);
    return tab_strdup(def ? def : "");
}

static void tab_js_dom_mutated_cb(void *user, struct lxb_dom_node *target, int kind)
{
    tab_thread_t *t = (tab_thread_t *)user;
    (void)target; (void)kind;
    if(t && t->r) neko_renderer_dom_dirty(t->r);
}

static void tab_js_url_changed_cb(void *user, const char *url)
{
    tab_thread_t *t = (tab_thread_t *)user;
    if(!t || !url) return;
    snprintf(t->current_url, sizeof(t->current_url), "%s", url);
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_URL;
    m.a = 0;
    bmsg_set_text(&m, url);
    tab_post(t, &m);
}

static void tab_js_dispatch(tab_thread_t *t, struct lxb_dom_node *node, const char *type, int bubbles, int cancelable)
{
    if(!t || !t->js || !node) return;
    neko_js_dispatch_event((neko_js_t *)t->js, node, type, bubbles, cancelable);
}

static int tab_js_dispatch_key(tab_thread_t *t, struct lxb_dom_node *node, const char *type,
                               const binput_t *in, int bubbles, int cancelable)
{
    if(!t || !t->js || !node || !in) return 0;
    const char *kname = "";
    const char *cname = "";
    int kc = 0;
    char kbuf[2] = { 0, 0 };
    char cbuf[16] = { 0 };
    switch(in->key)
    {
    case BKEY_ENTER:     kname = "Enter"; cname = "Enter"; kc = 13; break;
    case BKEY_BACKSPACE: kname = "Backspace"; cname = "Backspace"; kc = 8; break;
    case BKEY_TAB:       kname = "Tab"; cname = "Tab"; kc = 9; break;
    case BKEY_ESC:       kname = "Escape"; cname = "Escape"; kc = 27; break;
    case BKEY_LEFT:      kname = "ArrowLeft"; cname = "ArrowLeft"; kc = 37; break;
    case BKEY_UP:        kname = "ArrowUp"; cname = "ArrowUp"; kc = 38; break;
    case BKEY_RIGHT:     kname = "ArrowRight"; cname = "ArrowRight"; kc = 39; break;
    case BKEY_DOWN:      kname = "ArrowDown"; cname = "ArrowDown"; kc = 40; break;
    case BKEY_HOME:      kname = "Home"; cname = "Home"; kc = 36; break;
    case BKEY_END:       kname = "End"; cname = "End"; kc = 35; break;
    case BKEY_PGUP:      kname = "PageUp"; cname = "PageUp"; kc = 33; break;
    case BKEY_PGDN:      kname = "PageDown"; cname = "PageDown"; kc = 34; break;
    case BKEY_DELETE:    kname = "Delete"; cname = "Delete"; kc = 46; break;
    case BKEY_UTF8:
        kname = in->text[0] ? in->text : "Unidentified";
        cname = "";
        kc = 229;
        break;
    default:
        if(in->key >= 32 && in->key < 127)
        {
            kbuf[0] = (char)in->key;
            kname = kbuf;
            if(in->key >= 'a' && in->key <= 'z')
            {
                snprintf(cbuf, sizeof(cbuf), "Key%c", (char)(in->key - 32));
                cname = cbuf;
                kc = in->key - 32;
            }
            else if(in->key >= 'A' && in->key <= 'Z')
            {
                snprintf(cbuf, sizeof(cbuf), "Key%c", (char)in->key);
                cname = cbuf;
                kc = in->key;
            }
            else if(in->key >= '0' && in->key <= '9')
            {
                snprintf(cbuf, sizeof(cbuf), "Digit%c", (char)in->key);
                cname = cbuf;
                kc = in->key;
            }
            else if(in->key == ' ')
            {
                cname = "Space";
                kc = 32;
            }
            else
            {
                kc = in->key;
            }
        }
        break;
    }
    return neko_js_dispatch_key_event((neko_js_t *)t->js, node, type, kname, cname, kc,
                                      (int)in->modifiers, bubbles, cancelable);
}

static void tab_js_destroy(tab_thread_t *t)
{
    if(!t) return;
    if(t->js)
    {
        neko_js_destroy((neko_js_t *)t->js);
        t->js = NULL;
    }
    free(t->js_cookie);
    t->js_cookie = NULL;
    t->js_hover_node = NULL;
    t->scripts_active = 0;
}

static void tab_js_reset(tab_thread_t *t)
{
    if(!t) return;
    tab_js_destroy(t);
    if(!t->r || !t->cfg.js_enabled) return;
    struct lxb_html_document *hd = neko_renderer_html_document(t->r);
    if(!hd) return;
    neko_js_host_t host;
    memset(&host, 0, sizeof(host));
    host.user = t;
    host.now_ms = tab_js_now_cb;
    host.fetch_sync = tab_js_fetch_sync;
    host.fetch_free = tab_js_fetch_free;
    host.navigate = tab_js_navigate_cb;
    host.console = tab_js_console_cb;
    host.layout_metrics = tab_js_layout_cb;
    host.viewport = tab_js_viewport_cb;
    host.scroll = tab_js_scroll_cb;
    host.focus = tab_js_focus_cb;
    host.element_from_point = tab_js_element_from_point_cb;
    host.dom_mutated = tab_js_dom_mutated_cb;
    host.url_changed = tab_js_url_changed_cb;
    host.alert = tab_js_alert_cb;
    host.confirm = tab_js_confirm_cb;
    host.prompt = tab_js_prompt_cb;
    if(g_platform_set && g_platform.storage_get) host.storage_get = tab_js_storage_get_cb;
    if(g_platform_set && g_platform.storage_set) host.storage_set = tab_js_storage_set_cb;
    if(g_platform_set && g_platform.storage_keys) host.storage_keys = tab_js_storage_keys_cb;
    if(g_platform_set && g_platform.random_bytes) host.random_bytes = tab_js_random_cb;
    neko_js_config_t jcfg;
    neko_js_config_init(&jcfg);
    if(t->cfg.js_heap_limit_mb > 0)
        jcfg.memory_limit = (size_t)t->cfg.js_heap_limit_mb * 1024u * 1024u;
    jcfg.user_agent = t->cfg.user_agent[0] ? t->cfg.user_agent : NULL;
    jcfg.language = "zh-CN";
    jcfg.platform = "Pixel Neko OS";
    neko_js_t *js = neko_js_create(hd, neko_renderer_url(t->r), &host, &jcfg);
    if(!js)
    {
        tab_js_console_cb(t, NEKO_JS_CONSOLE_ERROR, "neko_js_create failed");
        return;
    }
    t->js = js;
    neko_js_set_scripts_enabled(js, t->cfg.js_enabled);
    {
        int vw = 0, vh = 0;
        neko_renderer_get_viewport_size(t->r, &vw, &vh);
        double z = neko_renderer_get_zoom(t->r);
        double dpr = (double)neko_renderer_get_device_scale(t->r) * (z > 0 ? z : 1.0);
        neko_js_set_viewport(js, vw, vh, dpr);
    }
    if(g_platform_set && g_platform.cookie_get)
    {
        char *ck = g_platform.cookie_get(g_platform.user, t->tab_id, neko_renderer_url(t->r));
        if(ck)
        {
            neko_js_set_cookie(js, ck);
            free(t->js_cookie);
            t->js_cookie = tab_strdup(ck);
            free(ck);
        }
    }
    /* Queue document scripts for incremental execution in tab_main() so the
     * first frame displays immediately and user input is never blocked by a
     * long chain of synchronous external script downloads. */
    t->scripts_active = (neko_js_begin_document_scripts(js) > 0) ? 1 : 0;
    neko_js_tick(js, tab_now_ms());
}

#else /* !NEKO_TAB_HAVE_JS */

static void tab_js_reset(tab_thread_t *t) { (void)t; }
static void tab_js_destroy(tab_thread_t *t) { (void)t; }
static void tab_js_dispatch(tab_thread_t *t, struct lxb_dom_node *node, const char *type, int bubbles, int cancelable)
{
    (void)t; (void)node; (void)type; (void)bubbles; (void)cancelable;
}
static int tab_js_dispatch_key(tab_thread_t *t, struct lxb_dom_node *node, const char *type,
                               const binput_t *in, int bubbles, int cancelable)
{
    (void)t; (void)node; (void)type; (void)in; (void)bubbles; (void)cancelable;
    return 0;
}

#endif /* NEKO_TAB_HAVE_JS */

/* ---------------- renderer creation / load ---------------- */

static neko_renderer *tab_make_renderer(tab_thread_t *t)
{
    neko_renderer_config cfg;
    neko_renderer_config_default(&cfg);
    cfg.width = t->cfg.viewport_w > 0 ? t->cfg.viewport_w : 980;
    cfg.height = t->cfg.viewport_h > 0 ? t->cfg.viewport_h : 660;
    cfg.device_scale = 1.0f;
    cfg.scripting_enabled = t->cfg.js_enabled;
    cfg.images_enabled = t->cfg.images_enabled;
    cfg.url = t->current_url[0] ? t->current_url : (t->cfg.url[0] ? t->cfg.url : "about:blank");
    cfg.locale = "zh-CN";
    cfg.prefers_color_scheme = "light";
    cfg.user_agent = t->cfg.user_agent;
    cfg.fonts_dir = "system/fonts";
    cfg.fonts_ini = "system/fonts/fonts.ini";
    cfg.font_regular = "system/fonts/NotoSansSC-Regular.ttf";
    cfg.font_bold = "system/fonts/NotoSansSC-Bold.ttf";
    cfg.font_mono = "system/fonts/NotoSansMono-Regular.ttf";
    cfg.default_font_family = "Noto Sans SC";
    cfg.load_resource = tab_load_resource;
    cfg.resource_user = t;
    cfg.read_file = tab_read_file;
    cfg.file_user = t;
    cfg.on_navigate = tab_on_navigate;
    cfg.nav_user = t;
    cfg.on_lifecycle = tab_on_lifecycle;
    cfg.on_console = tab_on_console;
    cfg.cb_user = t;
    neko_renderer *r = neko_renderer_create(&cfg);
    if(r && t->cfg.zoom_pct > 0 && t->cfg.zoom_pct != 100)
        neko_renderer_set_zoom(r, (float)t->cfg.zoom_pct / 100.0f);
    return r;
}

static void tab_trim_memory(void)
{
    if(g_platform_set && g_platform.trim_memory)
        g_platform.trim_memory(g_platform.user);
}

static void frame_release(bframe_t *self)
{
    if(!self) return;
    tab_frame_budget_t *b = (tab_frame_budget_t *)self->user;
    if(b)
    {
        __atomic_sub_fetch(&b->inflight, 1, __ATOMIC_RELEASE);
        if(__atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL) == 0)
            free(b);
    }
    free(self->pixels);
    free(self);
}

static void tab_render_frame(tab_thread_t *t)
{
    if(!t || !t->r) return;
    if(t->frame_budget &&
       __atomic_load_n(&t->frame_budget->inflight, __ATOMIC_ACQUIRE) >= TAB_MAX_INFLIGHT_FRAMES)
    {
        t->frame_deferred = 1;
        return;
    }
    if(neko_renderer_layout(t->r) != 0) return;
    int w = 0, h = 0;
    neko_renderer_get_device_size(t->r, &w, &h);
    if(w < 1) w = 1;
    if(h < 1) h = 1;
    bframe_t *fr = (bframe_t *)calloc(1, sizeof(*fr));
    if(!fr) return;
    fr->pixels = (uint32_t *)malloc((size_t)w * (size_t)h * 4);
    if(!fr->pixels) { free(fr); return; }
    fr->width = (uint32_t)w; fr->height = (uint32_t)h; fr->stride = (uint32_t)w;
    fr->seq = ++t->frame_seq;
    fr->release = frame_release;
    if(t->frame_budget)
    {
        __atomic_add_fetch(&t->frame_budget->refs, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&t->frame_budget->inflight, 1, __ATOMIC_ACQ_REL);
        fr->user = t->frame_budget;
    }
    neko_renderer_render_into(t->r, fr->pixels, w, w, h, -1, NULL, 0);
    int sx = 0, sy = 0, cw = 0, ch = 0;
    neko_renderer_get_scroll(t->r, &sx, &sy);
    neko_renderer_get_content_size(t->r, &cw, &ch);
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_FRAME;
    m.ptr = fr;
    m.a = sy; m.b = ch; m.c = sx; m.d = cw;
    t->frame_deferred = 0;
    t->last_paint_ms = tab_now_ms();
    tab_post(t, &m);
}

static void tab_load_url(tab_thread_t *t, const char *url, int push, int plain_text)
{
    char url_copy[TAB_URL_MAX];
    if(!t || !url || !*url) return;
    /* The initial load passes t->current_url by pointer. Copy it first so the
     * snprintf below never formats a buffer into itself (glibc/picolibc can
     * return an empty result for overlapping source/destination). */
    snprintf(url_copy, sizeof(url_copy), "%s", url);
    url = url_copy;
    if(!t->r)
    {
        snprintf(t->current_url, sizeof(t->current_url), "%s", url);
        t->r = tab_make_renderer(t);
        if(!t->r) { tab_post_error(t, BNAV_ERR_OTHER, url, "renderer create failed"); return; }
    }
    snprintf(t->current_url, sizeof(t->current_url), "%s", url);

    neko_resource_response resp;
    memset(&resp, 0, sizeof(resp));
    int rc = -1;
    if(g_platform_set && g_platform.load_resource)
        rc = g_platform.load_resource(g_platform.user, t->tab_id, NEKO_RES_DOCUMENT, url, "", &resp);
    if(rc != 0 || !resp.data || resp.len == 0)
    {
        if(resp.release) resp.release(&resp);
        tab_post_error(t, BNAV_ERR_OTHER, url, "document load failed");
        tab_msg_simple(t, BMSG_LOADING, 0, 0, 0, 0);
        return;
    }
    const char *final_url = resp.final_url[0] ? resp.final_url : url;
    const char *ct = resp.mime[0] ? resp.mime : (plain_text ? "text/plain; charset=utf-8" : "text/html");
    /* Destroy the previous page's JS runtime BEFORE neko_renderer_load_html()
     * frees the old Lexbor document arena; otherwise neko_invalidate_all_nodes()
     * and JS wrapper finalizers walk freed/reallocated memory and corrupt the
     * QuickJS heap (triggering JS_FreeAtomStruct assertion failure). */
    tab_js_destroy(t);
    tab_msg_simple(t, BMSG_PROGRESS, 100, 0, 0, 0);
    int lrc = neko_renderer_load_html(t->r, resp.data, resp.len, ct, final_url);
    if(resp.release) resp.release(&resp);
    tab_trim_memory();
    if(lrc != 0)
    {
        tab_post_error(t, BNAV_ERR_OTHER, final_url, neko_renderer_last_error(t->r));
        tab_msg_simple(t, BMSG_LOADING, 0, 0, 0, 0);
        return;
    }
    snprintf(t->current_url, sizeof(t->current_url), "%s", neko_renderer_url(t->r));
    t->title_sent = 0;
    t->last_title[0] = 0;
    bmsg_t url_msg;
    memset(&url_msg, 0, sizeof(url_msg));
    url_msg.type = BMSG_URL;
    url_msg.a = push ? 1 : 0;
    bmsg_set_text(&url_msg, t->current_url);
    tab_post(t, &url_msg);
    tab_post_title(t);
    tab_render_frame(t);
    tab_js_reset(t);
    if(t->r && neko_renderer_needs_layout(t->r))
    {
        tab_post_title(t);
        tab_render_frame(t);
    }
}

static void tab_discard_renderer(tab_thread_t *t)
{
    if(!t) return;
    tab_js_destroy(t);
    if(t->r)
    {
        neko_renderer_destroy(t->r);
        t->r = NULL;
    }
    t->discarded = 1;
    tab_trim_memory();
}

/* ---------------- input handling ---------------- */

static void tab_post_context(tab_thread_t *t, int x, int y)
{
    if(!t || !t->r) return;
    neko_hit_result hit;
    memset(&hit, 0, sizeof(hit));
    if(neko_renderer_hit_test(t->r, x, y, &hit) != 0) return;
    int flags = 0;
    if(hit.link_url[0]) flags |= BCTX_LINK;
    if(hit.image_url[0]) flags |= BCTX_IMAGE;
    if(hit.editable) flags |= BCTX_EDITABLE;
    char sel[1024];
    size_t slen = neko_renderer_get_selection(t->r, sel, sizeof(sel));
    if(slen > 0) flags |= BCTX_SELECTION;
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONTEXT;
    m.a = flags;
    bmsg_set_text(&m, hit.link_url);
    bmsg_set_text2(&m, hit.image_url);
    if(slen > 0) bmsg_set_data(&m, sel, (uint32_t)strlen(sel));
    tab_post(t, &m);
}

static void tab_post_inspect(tab_thread_t *t, int x, int y)
{
    if(!t || !t->r) return;
    neko_hit_result hit;
    memset(&hit, 0, sizeof(hit));
    if(neko_renderer_hit_test(t->r, x, y, &hit) != 0 || !hit.node) return;
    char path[512];
    neko_renderer_node_path(t->r, hit.node, path, sizeof(path));
    char snippet[256];
    neko_renderer_node_text(t->r, hit.node, snippet, sizeof(snippet));
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_INSPECT;
    bmsg_set_text(&m, path);
    bmsg_set_text2(&m, snippet);
    tab_post(t, &m);
}

static void tab_post_frame_update_time(tab_thread_t *t)
{
    t->last_work_ms = tab_now_ms();
}

static int tab_ipc_button_to_renderer(int mask)
{
    if(mask & (int)BIPC_BTN_LEFT) return 0;
    if(mask & (int)BIPC_BTN_MIDDLE) return 1;
    if(mask & (int)BIPC_BTN_RIGHT) return 2;
    return -1;
}

static void tab_handle_input(tab_thread_t *t, binput_t *in)
{
    if(!t || !in) return;
    if(in->type == BIN_STOP)
    {
        pthread_mutex_lock(&t->lock);
        t->pending_stop = 1;
        pthread_mutex_unlock(&t->lock);
        return;
    }
    if(in->type == BIN_CERT_PROCEED) return;
    if(in->type == BIN_FIND)
    {
        if(t->r)
        {
            int dir = in->a == 2 ? -1 : 1;
            int total = 0, current = 0;
            neko_renderer_find(t->r, in->text, dir, &total, &current);
            bmsg_t m;
            memset(&m, 0, sizeof(m));
            m.type = BMSG_FIND_RESULT;
            m.a = total; m.b = current; m.c = in->text[0] ? 1 : 0;
            bmsg_set_text(&m, in->text);
            tab_post(t, &m);
        }
        return;
    }
    if(in->type == BIN_CONTEXT_MENU) { tab_post_context(t, in->x, in->y); return; }
    if(in->type == BIN_INSPECT) { tab_post_inspect(t, in->x, in->y); return; }
    if(in->type == BIN_RESIZE)
    {
        if(in->a > 0 && in->b > 0)
        {
            t->cfg.viewport_w = in->a;
            t->cfg.viewport_h = in->b;
            if(t->r)
            {
                neko_renderer_resize(t->r, in->a, in->b);
#ifdef NEKO_TAB_HAVE_JS
                if(t->js)
                {
                    int vw = 0, vh = 0;
                    neko_renderer_get_viewport_size(t->r, &vw, &vh);
                    double z = neko_renderer_get_zoom(t->r);
                    double dpr = (double)neko_renderer_get_device_scale(t->r) * (z > 0 ? z : 1.0);
                    neko_js_set_viewport((neko_js_t *)t->js, vw, vh, dpr);
                    neko_js_dispatch_window_event((neko_js_t *)t->js, "resize");
                }
#endif
            }
        }
        return;
    }
    if(!t->r) return; /* discarded tab: only navigation recreates it */
    switch(in->type)
    {
    case BIN_MOUSE_MOVE:
    {
        neko_renderer_mouse_move(t->r, in->x, in->y, (int)in->buttons, (int)in->modifiers);
        neko_hit_result hit;
        memset(&hit, 0, sizeof(hit));
        if(neko_renderer_hit_test(t->r, in->x, in->y, &hit) == 0)
        {
            if(strcmp(hit.link_url, t->last_hover_url) != 0)
            {
                snprintf(t->last_hover_url, sizeof(t->last_hover_url), "%s", hit.link_url);
                bmsg_t m;
                memset(&m, 0, sizeof(m));
                m.type = BMSG_STATUS;
                m.a = 1;
                bmsg_set_text(&m, hit.link_url);
                tab_post(t, &m);
            }
        }
        {
            struct lxb_dom_node *hn = neko_renderer_hover_node(t->r);
            if(hn)
            {
                tab_js_dispatch(t, hn, "mousemove", 1, 1);
                tab_js_dispatch(t, hn, "pointermove", 1, 1);
                if(hn != t->js_hover_node)
                {
                    if(t->js_hover_node) tab_js_dispatch(t, t->js_hover_node, "mouseout", 1, 1);
                    tab_js_dispatch(t, hn, "mouseover", 1, 1);
                    t->js_hover_node = hn;
                }
            }
            else if(t->js_hover_node)
            {
                tab_js_dispatch(t, t->js_hover_node, "mouseout", 1, 1);
                t->js_hover_node = NULL;
            }
        }
        break;
    }
    case BIN_MOUSE_DOWN:
    {
        int btn = tab_ipc_button_to_renderer((int)in->a);
        if(btn >= 0) neko_renderer_mouse_down(t->r, in->x, in->y, btn, (int)in->modifiers);
        struct lxb_dom_node *hn = neko_renderer_hover_node(t->r);
        if(hn)
        {
            tab_js_dispatch(t, hn, "mousedown", 1, 1);
            tab_js_dispatch(t, hn, "pointerdown", 1, 1);
        }
        break;
    }
    case BIN_MOUSE_UP:
    {
        int btn = tab_ipc_button_to_renderer((int)in->a);
        if(btn >= 0) neko_renderer_mouse_up(t->r, in->x, in->y, btn, (int)in->modifiers);
        struct lxb_dom_node *hn = neko_renderer_hover_node(t->r);
        if(hn)
        {
            tab_js_dispatch(t, hn, "mouseup", 1, 1);
            tab_js_dispatch(t, hn, "pointerup", 1, 1);
            tab_js_dispatch(t, hn, "click", 1, 1);
        }
        break;
    }
    case BIN_MOUSE_WHEEL: neko_renderer_wheel(t->r, in->x, in->y, -in->b, -in->a, (int)in->modifiers); break;
    case BIN_MOUSE_LEAVE: neko_renderer_mouse_leave(t->r); break;
    case BIN_KEY_DOWN:
    {
        struct lxb_dom_node *fn = neko_renderer_focused_node(t->r);
        int dp = 0;
        if(fn) dp = tab_js_dispatch_key(t, fn, "keydown", in, 1, 1);
        if(dp != 1)
        {
            if(in->key == BKEY_UTF8)
                neko_renderer_text_input(t->r, in->text, in->text_len);
            else
                neko_renderer_key_down(t->r, in->key, (int)in->modifiers, in->text, in->text_len);
            fn = neko_renderer_focused_node(t->r);
            if(fn && (in->text_len > 0 || in->key == BKEY_BACKSPACE || in->key == BKEY_DELETE ||
                      in->key == BKEY_ENTER || in->key == BKEY_UTF8))
                tab_js_dispatch(t, fn, "input", 1, 0);
        }
        break;
    }
    case BIN_KEY_UP:
    {
        struct lxb_dom_node *fn = neko_renderer_focused_node(t->r);
        if(fn) (void)tab_js_dispatch_key(t, fn, "keyup", in, 1, 1);
        neko_renderer_key_up(t->r, in->key, (int)in->modifiers);
        break;
    }
    case BIN_FOCUS_IN:
    case BIN_FOCUS_OUT:
        break;
    case BIN_RESIZE:
        break;
    case BIN_SCROLL:
        neko_renderer_scroll_to(t->r, in->a, in->b);
        break;
    case BIN_ZOOM:
        if(in->a >= 25 && in->a <= 500) neko_renderer_set_zoom(t->r, (float)in->a / 100.0f);
        break;
    case BIN_SETTINGS:
    {
        int flags = in->a;
        neko_renderer_set_scripting(t->r, (flags & 1) != 0);
        neko_renderer_set_images_enabled(t->r, (flags & 2) != 0);
        if(in->c > 0) neko_renderer_set_zoom(t->r, (float)in->c / 100.0f);
#ifdef NEKO_TAB_HAVE_JS
        if(t->js) neko_js_set_scripts_enabled((neko_js_t *)t->js, (flags & 1) != 0);
#endif
        break;
    }
    case BIN_COPY:
    {
        size_t need = neko_renderer_copy_selection(t->r, NULL, 0);
        if(need > 0)
        {
            char *buf = (char *)malloc(need + 1);
            if(buf)
            {
                size_t n = neko_renderer_copy_selection(t->r, buf, need + 1);
                bmsg_t m;
                memset(&m, 0, sizeof(m));
                m.type = BMSG_CLIPBOARD;
                if(n < BIPC_MSG_TEXT) bmsg_set_text(&m, buf);
                else bmsg_set_data(&m, buf, (uint32_t)n);
                tab_post(t, &m);
                free(buf);
            }
        }
        break;
    }
    case BIN_SELECT_ALL: neko_renderer_select_all(t->r); break;
    case BIN_PASTE:
        if(in->data && in->data_len) neko_renderer_text_input(t->r, in->data, in->data_len);
        {
            struct lxb_dom_node *fn = neko_renderer_focused_node(t->r);
            if(fn) tab_js_dispatch(t, fn, "input", 1, 0);
        }
        break;
    case BIN_STOP: break;
    default: break;
    }
}

/* ---------------- pending commands ---------------- */

static void tab_process_pending(tab_thread_t *t, int *did_work)
{
    int do_discard = 0, do_stop = 0, do_reload = 0, bypass = 0, has_nav = 0, push = 0, do_view = 0;
    char url[TAB_URL_MAX], view_url[TAB_URL_MAX];
    url[0] = 0; view_url[0] = 0;

    pthread_mutex_lock(&t->lock);
    if(t->pending_discard) { do_discard = 1; t->pending_discard = 0; }
    if(t->pending_stop) { do_stop = 1; t->pending_stop = 0; }
    if(t->pending_reload) { do_reload = 1; bypass = t->pending_bypass_cache; t->pending_reload = 0; }
    if(t->has_pending_nav) { has_nav = 1; push = t->pending_push; snprintf(url, sizeof(url), "%s", t->pending_url); t->has_pending_nav = 0; t->pending_push = 0; }
    if(t->pending_view_source) { do_view = 1; snprintf(view_url, sizeof(view_url), "%s", t->pending_view_url); t->pending_view_source = 0; }
    pthread_mutex_unlock(&t->lock);

    if(do_stop)
    {
#ifdef NEKO_TAB_HAVE_JS
        if(t->js) neko_js_cancel_document_scripts((neko_js_t *)t->js);
#endif
        t->scripts_active = 0;
        tab_msg_simple(t, BMSG_LOADING, 0, 0, 0, 0);
    }
    if(do_discard)
    {
        tab_discard_renderer(t);
        *did_work = 1;
    }
    if(do_view || has_nav)
    {
        const char *target = do_view ? view_url : url;
        const char *vs = "view-source:";
        int plain = 0;
        if(strncmp(target, vs, strlen(vs)) == 0) { target += strlen(vs); plain = 1; }
        tab_load_url(t, target, do_view ? 0 : push, plain);
        *did_work = 1;
        t->initial_load_done = 1;
    }
    else if(do_reload)
    {
        if(t->r) tab_load_url(t, t->current_url[0] ? t->current_url : t->cfg.url, 0, 0);
        else tab_load_url(t, t->cfg.url, 0, 0);
        *did_work = 1;
        (void)bypass;
    }
}

/* ---- document.cookie <-> platform cookie jar sync (JS bridge) ----
 * document.cookie is a combined "a=1; b=2" view.  platform.cookie_set maps
 * to bnet_cookie_js_set() which parses ONE Set-Cookie line, so each changed
 * pair (and each deletion, as Max-Age=0) must be sent individually. */
typedef struct tab_cookie_pair {
    const char *name;
    size_t nlen;
    const char *val;
    size_t vlen;
} tab_cookie_pair_t;

static size_t tab_cookie_split(const char *src, tab_cookie_pair_t *out, size_t max)
{
    size_t count = 0;
    const char *p = src ? src : "";
    while(*p && count < max)
    {
        const char *semi = strchr(p, ';');
        const char *end = semi ? semi : p + strlen(p);
        const char *q = p, *e = end, *eq;
        while(q < end && (*q == ' ' || *q == '\t')) q++;
        while(e > q && (e[-1] == ' ' || e[-1] == '\t')) e--;
        eq = (const char *)memchr(q, '=', (size_t)(e - q));
        if(eq && eq > q)
        {
            out[count].name = q;
            out[count].nlen = (size_t)(eq - q);
            out[count].val = eq + 1;
            out[count].vlen = (size_t)(e - (eq + 1));
            count++;
        }
        if(!semi) break;
        p = semi + 1;
    }
    return count;
}

static int tab_cookie_find(const tab_cookie_pair_t *pairs, size_t count,
                           const char *name, size_t nlen, const char **val, size_t *vlen)
{
    for(size_t i = 0; i < count; i++)
    {
        if(pairs[i].nlen == nlen && memcmp(pairs[i].name, name, nlen) == 0)
        {
            if(val) *val = pairs[i].val;
            if(vlen) *vlen = pairs[i].vlen;
            return (int)i;
        }
    }
    return -1;
}

static void tab_cookie_sync(tab_thread_t *t, const char *now)
{
    tab_cookie_pair_t oldp[64], newp[64];
    size_t nold, nnew;
    const char *url;
    if(!t || !t->r || !g_platform_set || !g_platform.cookie_set) return;
    url = neko_renderer_url(t->r);
    nold = tab_cookie_split(t->js_cookie ? t->js_cookie : "", oldp, 64);
    nnew = tab_cookie_split(now ? now : "", newp, 64);
    for(size_t i = 0; i < nnew; i++)
    {
        const char *ov = NULL;
        size_t ovl = 0;
        int found = tab_cookie_find(oldp, nold, newp[i].name, newp[i].nlen, &ov, &ovl);
        if(found >= 0 && ovl == newp[i].vlen && memcmp(ov, newp[i].val, ovl) == 0)
            continue;
        {
            size_t need = newp[i].nlen + 1 + newp[i].vlen + 1;
            char *line = (char *)malloc(need);
            if(!line) continue;
            memcpy(line, newp[i].name, newp[i].nlen);
            line[newp[i].nlen] = '=';
            memcpy(line + newp[i].nlen + 1, newp[i].val, newp[i].vlen);
            line[newp[i].nlen + 1 + newp[i].vlen] = 0;
            g_platform.cookie_set(g_platform.user, t->tab_id, url, line, strlen(line));
            free(line);
        }
    }
    for(size_t i = 0; i < nold; i++)
    {
        if(tab_cookie_find(newp, nnew, oldp[i].name, oldp[i].nlen, NULL, NULL) >= 0)
            continue;
        {
            size_t need = oldp[i].nlen + 32;
            char *line = (char *)malloc(need);
            if(!line) continue;
            snprintf(line, need, "%.*s=; Max-Age=0", (int)oldp[i].nlen, oldp[i].name);
            g_platform.cookie_set(g_platform.user, t->tab_id, url, line, strlen(line));
            free(line);
        }
    }
    free(t->js_cookie);
    t->js_cookie = tab_strdup(now ? now : "");
}

/* ---------------- thread main ---------------- */

static void *tab_main(void *arg)
{
    tab_thread_t *t = (tab_thread_t *)arg;
    if(t->current_url[0] && strncmp(t->current_url, "neko://", 7) != 0)
    {
        tab_load_url(t, t->current_url, 0, 0);
        t->initial_load_done = 1;
    }
    while(1)
    {
        pthread_mutex_lock(&t->lock);
        int stopping = t->stop;
        pthread_mutex_unlock(&t->lock);
        if(stopping || g_shutdown) break;

        int did_work = 0;
        int had_input = 0;
        tab_process_pending(t, &did_work);

        binput_t in;
        binput_t pending_mm;
        int has_mm = 0;
        while(t->in_q && bq_pop(t->in_q, &in))
        {
            if(in.type == BIN_MOUSE_MOVE)
            {
                pending_mm = in;
                has_mm = 1;
                continue;
            }
            if(has_mm)
            {
                tab_handle_input(t, &pending_mm);
                has_mm = 0;
            }
            tab_handle_input(t, &in);
            if(in.data) free(in.data);
            had_input = 1;
        }
        if(has_mm)
        {
            tab_handle_input(t, &pending_mm);
            had_input = 1;
        }
        int pending_work = 0;
#ifdef NEKO_TAB_HAVE_JS
        if(t->js && t->r)
        {
            /* Step one pending document script per loop iteration when no user
             * input arrived in this cycle so clicks/typing stay responsive. */
            if(!had_input && t->scripts_active)
            {
                int sr = neko_js_step_document_scripts((neko_js_t *)t->js);
                if(sr < 0)
                {
                    const char *err = neko_js_last_error((neko_js_t *)t->js);
                    tab_js_console_cb(t, NEKO_JS_CONSOLE_ERROR, err && err[0] ? err : "script error");
                    neko_js_clear_error((neko_js_t *)t->js);
                    did_work = 1;
                }
                else if(sr > 0)
                {
                    did_work = 1;
                }
                else
                {
                    t->scripts_active = 0;
                    neko_js_gc((neko_js_t *)t->js);
                    tab_trim_memory();
                }
            }
            uint64_t now = tab_now_ms();
            neko_js_tick((neko_js_t *)t->js, now);
            if(now >= t->last_raf_ms + 16)
            {
                t->last_raf_ms = now;
                (void)neko_js_begin_frame((neko_js_t *)t->js, now);
            }
            pending_work = neko_js_has_pending_work((neko_js_t *)t->js);
            if(g_platform_set && g_platform.cookie_set)
            {
                const char *ck = neko_js_get_cookie((neko_js_t *)t->js);
                if(!ck) ck = "";
                if(!t->js_cookie || strcmp(t->js_cookie, ck) != 0)
                    tab_cookie_sync(t, ck);
            }
        }
#endif
        if(t->r && (neko_renderer_needs_layout(t->r) || t->frame_deferred))
        {
            uint64_t now_p = tab_now_ms();
            /* While document scripts are actively executing, coalesce DOM
             * mutations into ~150 ms progressive repaints instead of rebuilding
             * the full litehtml tree and allocating a 3 MiB frame per script. */
            if(!t->scripts_active || had_input || now_p >= t->last_paint_ms + 150)
            {
                tab_post_title(t);
                tab_render_frame(t);
                tab_post_frame_update_time(t);
                did_work = 1;
            }
        }
        if(!did_work && !had_input)
            tab_sleep_ms(pending_work ? 4 : 8);
        else if(!had_input)
            tab_sleep_ms(2);
    }
    tab_discard_renderer(t);
    return NULL;
}

/* ---------------- public API ---------------- */

void *neko_tab_thread_create(const bshell_tab_config_t *cfg)
{
    if(!cfg) return NULL;
    tab_thread_t *t = (tab_thread_t *)calloc(1, sizeof(*t));
    if(!t) return NULL;
    t->cfg = *cfg;
    t->cfg.in_q = NULL;
    t->cfg.out_q = NULL;
    t->in_q = cfg->in_q;
    t->out_q = cfg->out_q;
    t->tab_id = cfg->tab_id;
    t->frame_budget = (tab_frame_budget_t *)calloc(1, sizeof(*t->frame_budget));
    if(t->frame_budget) t->frame_budget->refs = 1;
    pthread_mutex_init(&t->lock, NULL);
    snprintf(t->current_url, sizeof(t->current_url), "%s", cfg->url ? cfg->url : "");
    t->last_work_ms = tab_now_ms();
    if(!t->current_url[0] || strncmp(t->current_url, "neko://", 7) == 0)
    {
        t->r = tab_make_renderer(t);
    }
    {
        /* The renderer thread runs Lexbor/QuickJS and needs a 1 MiB stack
         * (the PXE pthread default is much smaller). */
        pthread_attr_t attr;
        int rc = -1;
        if(pthread_attr_init(&attr) == 0)
        {
            (void)pthread_attr_setstacksize(&attr, 1024u * 1024u);
            rc = pthread_create(&t->thread, &attr, tab_main, t);
            pthread_attr_destroy(&attr);
        }
        if(rc == 0)
            t->thread_started = 1;
    }
    return t;
}

void neko_tab_thread_destroy(void *handle)
{
    tab_thread_t *t = (tab_thread_t *)handle;
    if(!t) return;
    pthread_mutex_lock(&t->lock);
    t->stop = 1;
    pthread_mutex_unlock(&t->lock);
    if(t->thread_started)
    {
        pthread_join(t->thread, NULL);
        t->thread_started = 0;
    }
    else
    {
        tab_discard_renderer(t);
    }
    pthread_mutex_destroy(&t->lock);
    if(t->frame_budget && __atomic_sub_fetch(&t->frame_budget->refs, 1, __ATOMIC_ACQ_REL) == 0)
        free(t->frame_budget);
    free(t);
}

void neko_tab_thread_navigate(void *handle, const char *url)
{
    tab_thread_t *t = (tab_thread_t *)handle;
    if(!t || !url) return;
    pthread_mutex_lock(&t->lock);
    snprintf(t->pending_url, sizeof(t->pending_url), "%s", url);
    t->has_pending_nav = 1;
    t->pending_push = 0;
    /* A navigation on a discarded or crashed tab reloads it. */
    if(!t->r) t->discarded = 0;
    pthread_mutex_unlock(&t->lock);
}

void neko_tab_thread_reload(void *handle, int bypass_cache)
{
    tab_thread_t *t = (tab_thread_t *)handle;
    if(!t) return;
    pthread_mutex_lock(&t->lock);
    t->pending_reload = 1;
    t->pending_bypass_cache = bypass_cache;
    pthread_mutex_unlock(&t->lock);
}

void neko_tab_thread_stop(void *handle)
{
    tab_thread_t *t = (tab_thread_t *)handle;
    if(!t) return;
    pthread_mutex_lock(&t->lock);
    t->pending_stop = 1;
    pthread_mutex_unlock(&t->lock);
}

void neko_tab_thread_discard(void *handle)
{
    tab_thread_t *t = (tab_thread_t *)handle;
    if(!t) return;
    pthread_mutex_lock(&t->lock);
    t->pending_discard = 1;
    pthread_mutex_unlock(&t->lock);
}

void neko_tab_thread_view_source(void *handle, const char *url)
{
    tab_thread_t *t = (tab_thread_t *)handle;
    if(!t || !url) return;
    pthread_mutex_lock(&t->lock);
    snprintf(t->pending_view_url, sizeof(t->pending_view_url), "%s", url);
    t->pending_view_source = 1;
    pthread_mutex_unlock(&t->lock);
}

void neko_tab_thread_shutdown(void *backend)
{
    (void)backend;
    g_shutdown = 1;
}

/* keep the unused adapter referenced to avoid -Wunused warnings in some builds */
void neko_tab_thread_reference_platform_cb(void) { (void)tab_platform_load_cb; }
