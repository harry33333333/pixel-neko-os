/* Shared helpers for the Neko JS platform host tests. */
#ifndef NEKO_TEST_UTIL_H
#define NEKO_TEST_UTIL_H

#include "neko_js.h"
#include "lexbor/html/html.h"
#include "lexbor/dom/dom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_test_failures = 0;
static int g_test_checks = 0;

#define CHECK(cond, msg) do { \
    g_test_checks++; \
    if (!(cond)) { g_test_failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

#define CHECK_EQ_INT(a, b, msg) do { \
    long long _a = (long long)(a), _b = (long long)(b); \
    g_test_checks++; \
    if (_a != _b) { g_test_failures++; printf("FAIL %s:%d: %s (got %lld, want %lld)\n", __FILE__, __LINE__, msg, _a, _b); } \
} while (0)

#define CHECK_EQ_STR(a, b, msg) do { \
    const char *_a = (a), *_b = (b); \
    g_test_checks++; \
    if (!_a || !_b || strcmp(_a, _b) != 0) { g_test_failures++; printf("FAIL %s:%d: %s (got %s, want %s)\n", __FILE__, __LINE__, msg, _a ? _a : "(null)", _b ? _b : "(null)"); } \
} while (0)

static lxb_html_document_t *test_parse_html(const char *html)
{
    lxb_html_parser_t *parser = lxb_html_parser_create();
    lxb_html_document_t *doc;
    if (!parser)
        return NULL;
    if (lxb_html_parser_init(parser) != LXB_STATUS_OK) {
        lxb_html_parser_destroy(parser);
        return NULL;
    }
    doc = lxb_html_parse(parser, (const lxb_char_t *)html, strlen(html));
    lxb_html_parser_destroy(parser);
    return doc;
}

/* ---- mock host ---------------------------------------------------------- */

#define TEST_MAX_FILES 32
#define TEST_MAX_REQS 16

typedef struct test_file {
    char url[256];
    char *body;
    size_t bin_len;
    int status;
} test_file_t;

typedef struct test_req {
    int request_id;
    char method[16];
    char url[512];
    char *body;
    size_t body_len;
    char hnames[8][64];
    char hvals[8][64];
    int hcount;
} test_req_t;

typedef struct test_host {
    neko_js_t *js;
    uint64_t now_ms;
    int async_fetch;          /* 1: fetch_start queues requests for manual completion */
    int auto_complete_fetch;  /* 1: complete queued fetch requests immediately from a task? (unused) */
    test_file_t files[TEST_MAX_FILES];
    int file_count;
    test_req_t reqs[TEST_MAX_REQS];
    int req_count;
    int aborted;
    int nav_count;
    char last_url[512];
    int alerts;
    char last_alert[256];
    int interrupt_calls;
    int interrupt_stop;       /* returned by script_interrupt */
    int random_counter;
    /* storage */
    char *kv_keys[32];
    char *kv_vals[32];
    int kv_count;
    char *sess_keys[32];
    char *sess_vals[32];
    int sess_count;
    /* layout */
    int viewport_w, viewport_h;
    double dpr;
    double box_x, box_y, box_w, box_h;
    int box_rendered;
    int scroll_calls;
    double scroll_x, scroll_y;
    int focus_calls;
    int mutated;
    char last_console[512];
    int console_count;
    double time_origin;
} test_host_t;

static void test_host_add_file(test_host_t *h, const char *url, const char *body, int status)
{
    if (h->file_count >= TEST_MAX_FILES)
        return;
    snprintf(h->files[h->file_count].url, sizeof(h->files[h->file_count].url), "%s", url);
    h->files[h->file_count].body = strdup(body ? body : "");
    h->files[h->file_count].status = status ? status : 200;
    h->file_count++;
}

static test_file_t *test_host_find_file(test_host_t *h, const char *url)
{
    int i;
    for (i = 0; i < h->file_count; i++)
        if (strcmp(h->files[i].url, url) == 0)
            return &h->files[i];
    return NULL;
}

static uint64_t th_now_ms(void *user) { return ((test_host_t *)user)->now_ms; }
static double th_time_origin(void *user) { return ((test_host_t *)user)->time_origin; }

static int th_fetch_sync(void *user, const neko_js_http_request_t *req, neko_js_http_response_t *res)
{
    test_host_t *h = (test_host_t *)user;
    test_file_t *f = test_host_find_file(h, req->url);
    memset(res, 0, sizeof(*res));
    res->request_id = req->request_id;
    if (!f) {
        res->status = 404;
        res->status_text = "Not Found";
        res->body = "";
        res->body_len = 0;
        return 0;
    }
    res->status = f->status;
    res->status_text = "OK";
    res->body = f->body;
    res->body_len = strlen(f->body);
    res->url = req->url;
    res->free_handle = NULL;
    return 0;
}

static void th_fetch_free(void *user, void *handle) { (void)user; (void)handle; }

static int th_fetch_start(void *user, const neko_js_http_request_t *req)
{
    test_host_t *h = (test_host_t *)user;
    test_req_t *r;
    if (!h->async_fetch)
        return -1;
    if (h->req_count >= TEST_MAX_REQS)
        return -1;
    r = &h->reqs[h->req_count++];
    memset(r, 0, sizeof(*r));
    r->request_id = req->request_id;
    snprintf(r->method, sizeof(r->method), "%s", req->method ? req->method : "GET");
    snprintf(r->url, sizeof(r->url), "%s", req->url ? req->url : "");
    if (req->body && req->body_len) {
        r->body = (char *)malloc(req->body_len + 1);
        memcpy(r->body, req->body, req->body_len);
        r->body[req->body_len] = 0;
        r->body_len = req->body_len;
    }
    for (size_t i = 0; i < req->header_count && i < 8; i++) {
        snprintf(r->hnames[i], sizeof(r->hnames[i]), "%s", req->headers[i].name ? req->headers[i].name : "");
        snprintf(r->hvals[i], sizeof(r->hvals[i]), "%s", req->headers[i].value ? req->headers[i].value : "");
        r->hcount++;
    }
    return 0;
}

static void th_fetch_abort(void *user, int request_id)
{
    test_host_t *h = (test_host_t *)user;
    h->aborted = request_id;
}

static void th_navigate(void *user, const char *url)
{
    test_host_t *h = (test_host_t *)user;
    h->nav_count++;
    snprintf(h->last_url, sizeof(h->last_url), "%s", url ? url : "");
}

static void th_alert(void *user, const char *message)
{
    test_host_t *h = (test_host_t *)user;
    h->alerts++;
    snprintf(h->last_alert, sizeof(h->last_alert), "%s", message ? message : "");
}

static int th_confirm(void *user, const char *message) { (void)user; (void)message; return 0; }
static char *th_prompt(void *user, const char *message, const char *def)
{
    (void)user; (void)message;
    return strdup(def ? def : "");
}

static void th_console(void *user, int level, const char *text)
{
    test_host_t *h = (test_host_t *)user;
    (void)level;
    h->console_count++;
    snprintf(h->last_console, sizeof(h->last_console), "%s", text ? text : "");
}

static int th_script_interrupt(void *user, uint64_t elapsed)
{
    test_host_t *h = (test_host_t *)user;
    h->interrupt_calls++;
    (void)elapsed;
    return h->interrupt_stop;
}

static int th_random_bytes(void *user, void *out, size_t len)
{
    test_host_t *h = (test_host_t *)user;
    size_t i;
    unsigned char *p = (unsigned char *)out;
    for (i = 0; i < len; i++)
        p[i] = (unsigned char)(0x40 + (h->random_counter++ & 0x3f));
    return 0;
}

static int th_storage_get(void *user, int area, const char *origin, const char *key, char *out, size_t cap)
{
    test_host_t *h = (test_host_t *)user;
    char **keys = area == 0 ? h->kv_keys : h->sess_keys;
    char **vals = area == 0 ? h->kv_vals : h->sess_vals;
    int count = area == 0 ? h->kv_count : h->sess_count;
    int i;
    (void)origin;
    for (i = 0; i < count; i++) {
        if (strcmp(keys[i], key) == 0) {
            size_t l = strlen(vals[i]);
            if (l >= cap)
                return -1;
            memcpy(out, vals[i], l + 1);
            return (int)l;
        }
    }
    return -1;
}

static int th_storage_set(void *user, int area, const char *origin, const char *key, const char *value, size_t len)
{
    test_host_t *h = (test_host_t *)user;
    char **keys = area == 0 ? h->kv_keys : h->sess_keys;
    char **vals = area == 0 ? h->kv_vals : h->sess_vals;
    int *count = area == 0 ? &h->kv_count : &h->sess_count;
    int i;
    (void)origin;
    for (i = 0; i < *count; i++) {
        if (strcmp(keys[i], key) == 0) {
            if (!value) {
                free(keys[i]); free(vals[i]);
                for (; i + 1 < *count; i++) { keys[i] = keys[i + 1]; vals[i] = vals[i + 1]; }
                (*count)--;
                return 0;
            }
            free(vals[i]);
            vals[i] = (char *)malloc(len + 1);
            memcpy(vals[i], value, len);
            vals[i][len] = 0;
            return 0;
        }
    }
    if (!value || *count >= 32)
        return 0;
    keys[*count] = strdup(key);
    vals[*count] = (char *)malloc(len + 1);
    memcpy(vals[*count], value, len);
    vals[*count][len] = 0;
    (*count)++;
    return 0;
}

static int th_storage_keys(void *user, int area, const char *origin,
                           void (*cb)(void *cb_user, const char *key, size_t key_len), void *cb_user)
{
    test_host_t *h = (test_host_t *)user;
    char **keys = area == 0 ? h->kv_keys : h->sess_keys;
    int count = area == 0 ? h->kv_count : h->sess_count;
    int i;
    (void)origin;
    for (i = 0; i < count; i++)
        cb(cb_user, keys[i], strlen(keys[i]));
    return 0;
}

static int th_layout_metrics(void *user, struct lxb_dom_node *node, neko_js_layout_metrics_t *out)
{
    test_host_t *h = (test_host_t *)user;
    memset(out, 0, sizeof(*out));
    if (!h->box_rendered)
        return 0;
    if (node && node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
        const lxb_char_t *id = lxb_dom_element_get_attribute(lxb_dom_interface_element(node),
                                                             (const lxb_char_t *)"id", 2, NULL);
        if (id && strcmp((const char *)id, "box") == 0) {
            out->rendered = 1;
            out->rect_x = h->box_x;
            out->rect_y = h->box_y;
            out->rect_width = h->box_w;
            out->rect_height = h->box_h;
            out->offset_left = h->box_x;
            out->offset_top = h->box_y;
            out->offset_width = h->box_w;
            out->offset_height = h->box_h;
            out->client_width = h->box_w;
            out->client_height = h->box_h;
            out->scroll_width = h->box_w;
            out->scroll_height = h->box_h;
            return 1;
        }
    }
    return 0;
}

static int th_viewport(void *user, int *w, int *h, double *dpr)
{
    test_host_t *th = (test_host_t *)user;
    *w = th->viewport_w ? th->viewport_w : 1024;
    *h = th->viewport_h ? th->viewport_h : 768;
    *dpr = th->dpr > 0 ? th->dpr : 1.0;
    return 1;
}

static int th_computed_style(void *user, struct lxb_dom_node *node, const char *property, char *out, size_t cap)
{
    test_host_t *h = (test_host_t *)user;
    (void)node;
    if (strcmp(property, "display") == 0) {
        int n = snprintf(out, cap, "%s", h->box_rendered ? "flex" : "block");
        return n;
    }
    return -1;
}

static void th_scroll(void *user, struct lxb_dom_node *node, double x, double y)
{
    test_host_t *h = (test_host_t *)user;
    (void)node;
    h->scroll_calls++;
    h->scroll_x = x;
    h->scroll_y = y;
}

static void th_focus(void *user, struct lxb_dom_node *node, int focused)
{
    test_host_t *h = (test_host_t *)user;
    (void)node; (void)focused;
    h->focus_calls++;
}

static void th_dom_mutated(void *user, struct lxb_dom_node *target, int kind)
{
    test_host_t *h = (test_host_t *)user;
    (void)target; (void)kind;
    h->mutated++;
}

static char *th_module_fetch(void *user, const char *url, size_t *out_len)
{
    test_host_t *h = (test_host_t *)user;
    test_file_t *f = test_host_find_file(h, url);
    char *copy;
    if (!f)
        return NULL;
    copy = strdup(f->body);
    if (out_len)
        *out_len = strlen(copy);
    return copy;
}

static int th_cache_get(void *user, const char *key, uint8_t **out, size_t *len)
{
    test_host_t *h = (test_host_t *)user;
    test_file_t *f = test_host_find_file(h, key);
    if (!f)
        return -1;
    {
        size_t n = f->bin_len ? f->bin_len : strlen(f->body);
        *out = (uint8_t *)malloc(n ? n : 1);
        memcpy(*out, f->body, n);
        *len = n;
    }
    return 0;
}

static int th_cache_put(void *user, const char *key, const uint8_t *data, size_t len)
{
    test_host_t *h = (test_host_t *)user;
    if (h->file_count >= TEST_MAX_FILES)
        return -1;
    snprintf(h->files[h->file_count].url, sizeof(h->files[h->file_count].url), "%s", key);
    h->files[h->file_count].body = (char *)malloc(len + 1);
    memcpy(h->files[h->file_count].body, data, len);
    h->files[h->file_count].body[len] = 0;
    h->files[h->file_count].bin_len = len;
    h->files[h->file_count].status = 200;
    h->file_count++;
    return 0;
}

static void test_host_init(test_host_t *h, neko_js_host_t *host, neko_js_config_t *cfg)
{
    memset(h, 0, sizeof(*h));
    h->async_fetch = 0;
    h->viewport_w = 1024;
    h->viewport_h = 768;
    h->dpr = 1.0;
    memset(host, 0, sizeof(*host));
    host->user = h;
    host->now_ms = th_now_ms;
    host->time_origin_ms = th_time_origin;
    host->fetch_sync = th_fetch_sync;
    host->fetch_free = th_fetch_free;
    host->fetch_start = th_fetch_start;
    host->fetch_abort = th_fetch_abort;
    host->navigate = th_navigate;
    host->alert = th_alert;
    host->confirm = th_confirm;
    host->prompt = th_prompt;
    host->console = th_console;
    host->script_interrupt = th_script_interrupt;
    host->random_bytes = th_random_bytes;
    host->storage_get = th_storage_get;
    host->storage_set = th_storage_set;
    host->storage_keys = th_storage_keys;
    host->layout_metrics = th_layout_metrics;
    host->viewport = th_viewport;
    host->computed_style = th_computed_style;
    host->scroll = th_scroll;
    host->focus = th_focus;
    host->dom_mutated = th_dom_mutated;
    host->module_fetch = th_module_fetch;
    host->cache_get = th_cache_get;
    host->cache_put = th_cache_put;
    neko_js_config_init(cfg);
    cfg->slow_script_ms = 200;
}

static int test_eval(neko_js_t *js, const char *code)
{
    int r = neko_js_eval(js, code, strlen(code), neko_js_url(js));
    if (r < 0)
        printf("  eval error: %s\n", neko_js_last_error(js));
    return r;
}

static int test_eval_ok(neko_js_t *js, const char *code, const char *what)
{
    int r = neko_js_eval(js, code, strlen(code), neko_js_url(js));
    g_test_checks++;
    if (r < 0) {
        g_test_failures++;
        printf("FAIL %s: %s\n", what, neko_js_last_error(js));
    }
    return r;
}

static int test_bool(neko_js_t *js, const char *expr, int expected, const char *what)
{
    char buf[2048];
    char *out = NULL;
    int r;
    snprintf(buf, sizeof(buf), "(function(){ try { return String(!!(%s)); } catch (e) { return 'THREW: ' + e; } })()", expr);
    r = neko_js_eval_string(js, buf, strlen(buf), neko_js_url(js), &out);
    g_test_checks++;
    if (r < 0) {
        g_test_failures++;
        printf("FAIL %s: eval error: %s\n", what, neko_js_last_error(js));
    } else if (!out || strcmp(out, expected ? "true" : "false") != 0) {
        g_test_failures++;
        printf("FAIL %s: %s -> %s (want %s)\n", what, expr, out ? out : "(null)", expected ? "true" : "false");
    }
    free(out);
    return r;
}

static int test_string(neko_js_t *js, const char *expr, const char *expected, const char *what)
{
    char buf[4096];
    char *out = NULL;
    int r;
    snprintf(buf, sizeof(buf), "(function(){ try { return String((%s)); } catch (e) { return 'THREW: ' + e; } })()", expr);
    r = neko_js_eval_string(js, buf, strlen(buf), neko_js_url(js), &out);
    g_test_checks++;
    if (r < 0) {
        g_test_failures++;
        printf("FAIL %s: eval error: %s\n", what, neko_js_last_error(js));
    } else if (!out || strcmp(out, expected) != 0) {
        g_test_failures++;
        printf("FAIL %s: %s -> %s (want %s)\n", what, expr, out ? out : "(null)", expected);
    }
    free(out);
    return r;
}

static int test_summary(const char *name)
{
    printf("%s: %d checks, %d failures\n", name, g_test_checks, g_test_failures);
    return g_test_failures == 0 ? 0 : 1;
}

#endif /* NEKO_TEST_UTIL_H */
