/*
 * Platform hooks between the per-tab renderer threads and the browser
 * network/filesystem layers.  The renderer calls these synchronously from a
 * tab thread; bnet_fetch() is serialised by the transport/network layer.
 *
 * Besides loading bytes, this bridge is the tab thread's voice to the shell
 * for things the renderer thread wrapper does not emit itself:
 *   - BMSG_NET records for every document/subresource fetch
 *     (neko://net-internals)
 *   - specific BMSG_ERROR / BMSG_CERT_WARNING messages when a document fetch
 *     fails (DNS, timeout, TLS/certificate, connect, HTTP, ...); they are
 *     queued before tab_thread's generic "document load failed" message, so
 *     the shell shows the right error/certificate page
 *   - per-tab allow_insecure for "Continue anyway" on certificate warnings
 */
#include <pxe/sys.h>
#include <pxe/mimalloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../include/neko_abi.h"
#include "browser_net.h"
#include "net/policy.h"
#include "net/storage.h"
#include "renderer/tab_thread.h"
#include "sysutil.h"
#include "renderer_platform.h"
#include "ui/browser_shell.h"

/* ------------------------------------------------------------------------- */
/* Per-tab registry (tab_id -> shell out_q + allow_insecure)                 */
/* ------------------------------------------------------------------------- */
#define RP_MAX_TABS 24

typedef struct rp_tab {
    int      used;
    uint32_t tab_id;
    bqueue_t* out_q;
    int      allow_insecure;
    int      view_source_pending;
    char     doc_url[1024];
    bnet_session_storage_t* session;   /* per-tab sessionStorage (lazy) */
} rp_tab_t;

static rp_tab_t g_rp_tabs[RP_MAX_TABS];
static volatile uint32_t g_rp_lock;

static void rp_lock(void) {
    while (__atomic_test_and_set(&g_rp_lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) || defined(__i386__)
        __asm__ volatile("pause");
#endif
    }
}

static void rp_unlock(void) {
    __atomic_clear(&g_rp_lock, __ATOMIC_RELEASE);
}

static rp_tab_t* rp_find_locked(uint32_t tab_id) {
    for (int i = 0; i < RP_MAX_TABS; ++i)
        if (g_rp_tabs[i].used && g_rp_tabs[i].tab_id == tab_id) return &g_rp_tabs[i];
    return NULL;
}

void browser_renderer_platform_tab_register(uint32_t tab_id, bqueue_t* out_q) {
    if (!tab_id) return;
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    if (!slot) {
        for (int i = 0; i < RP_MAX_TABS; ++i) {
            if (!g_rp_tabs[i].used) { slot = &g_rp_tabs[i]; break; }
        }
    }
    if (slot) {
        slot->used = 1;
        slot->tab_id = tab_id;
        slot->out_q = out_q;
        slot->allow_insecure = 0;
        slot->view_source_pending = 0;
        slot->doc_url[0] = 0;
        if (slot->session) {
            bnet_session_storage_free(slot->session);
            slot->session = NULL;
        }
    }
    rp_unlock();
}

void browser_renderer_platform_tab_unregister(uint32_t tab_id) {
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    if (slot) {
        bnet_session_storage_t* session = slot->session;
        slot->used = 0;
        slot->out_q = NULL;
        slot->allow_insecure = 0;
        slot->view_source_pending = 0;
        slot->doc_url[0] = 0;
        slot->session = NULL;
        rp_unlock();
        if (session) bnet_session_storage_free(session);
        return;
    }
    rp_unlock();
}

void browser_renderer_platform_tab_set_insecure(uint32_t tab_id, int allow_insecure) {
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    if (slot) slot->allow_insecure = allow_insecure ? 1 : 0;
    rp_unlock();
}

static bqueue_t* rp_queue(uint32_t tab_id) {
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    bqueue_t* q = slot ? slot->out_q : NULL;
    rp_unlock();
    return q;
}

static int rp_insecure(uint32_t tab_id) {
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    int v = slot ? slot->allow_insecure : 0;
    rp_unlock();
    return v;
}

void browser_renderer_platform_tab_view_source(uint32_t tab_id, int on) {
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    if (slot) slot->view_source_pending = on ? 1 : 0;
    rp_unlock();
}

/* Reads and clears the one-shot view-source marker. */
static int rp_take_view_source(uint32_t tab_id) {
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    int v = 0;
    if (slot && slot->view_source_pending) {
        v = 1;
        slot->view_source_pending = 0;
    }
    rp_unlock();
    return v;
}

static void rp_set_doc_url(uint32_t tab_id, const char* url) {
    if (!url || !url[0]) return;
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    if (slot) snprintf(slot->doc_url, sizeof(slot->doc_url), "%s", url);
    rp_unlock();
}

static void rp_get_doc_url(uint32_t tab_id, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    if (slot) snprintf(out, cap, "%s", slot->doc_url);
    rp_unlock();
}

/* Returns the tab's sessionStorage (creating it on first use), or NULL. */
static bnet_session_storage_t* rp_session_storage(uint32_t tab_id, int create) {
    rp_lock();
    rp_tab_t* slot = rp_find_locked(tab_id);
    bnet_session_storage_t* s = slot ? slot->session : NULL;
    if (!s && create && slot) {
        s = bnet_session_storage_new();
        if (slot) slot->session = s;
    }
    rp_unlock();
    return s;
}

/* Push a message to the tab's shell out_q.  Returns 0 on success.  Heap data
 * owned by the message is freed when the push ultimately fails. */
static int rp_push_msg(uint32_t tab_id, bmsg_t* m, int retries) {
    bqueue_t* q = rp_queue(tab_id);
    if (!q) {
        if (m->data) free(m->data);
        m->data = NULL;
        return -1;
    }
    for (int i = 0; i <= retries; ++i) {
        if (bq_push(q, m) == 0) return 0;
        if (i < retries) pxe_sleep_ms(1);
    }
    if (m->data) free(m->data);
    m->data = NULL;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Message builders                                                          */
/* ------------------------------------------------------------------------- */
static void rp_post_net(uint32_t tab_id, int type, const char* url, int status,
                        int duration_ms, uint32_t flags, uint64_t bytes,
                        const char* error) {
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_NET;
    m.a = status;
    m.b = duration_ms;
    m.c = (int32_t)flags;
    m.d = type;                 /* NEKO_RES_* == BIPC_RT_* (0..6) */
    m.u = bytes;
    bmsg_set_text(&m, url ? url : "");
    if (error && error[0]) bmsg_set_text2(&m, error);
    (void)rp_push_msg(tab_id, &m, 0);
}

static int rp_map_nav_error(int rc) {
    switch (rc) {
        case BNET_ERR_DNS: return BNAV_ERR_DNS;
        case BNET_ERR_TIMEOUT: return BNAV_ERR_TIMEOUT;
        case BNET_ERR_CERT: return BNAV_ERR_CERT;
        case BNET_ERR_TLS: return BNAV_ERR_TLS;
        case BNET_ERR_CONNECT:
        case BNET_ERR_PROXY: return BNAV_ERR_CONNECT;
        case BNET_ERR_HTTP:
        case BNET_ERR_DECODE: return BNAV_ERR_HTTP;
        default: return BNAV_ERR_OTHER;
    }
}

/* Post a specific document-load failure so the shell shows the right error or
 * certificate warning page.  Retries briefly to get ahead of tab_thread's own
 * generic "document load failed" message. */
static void rp_post_doc_failure(uint32_t tab_id, const char* url, int rc, const char* detail) {
    if (!rp_queue(tab_id)) return;
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    if (rc == BNET_ERR_CERT) {
        m.type = BMSG_CERT_WARNING;
        m.a = 1;                /* the user may choose "Continue anyway" */
        m.b = rc;
    } else {
        m.type = BMSG_ERROR;
        m.a = rp_map_nav_error(rc);
        m.b = rc;
    }
    bmsg_set_text(&m, url ? url : "");
    bmsg_set_text2(&m, (detail && detail[0]) ? detail : bnet_strerror(rc));
    for (int i = 0; i < 40; ++i) {
        if (rp_push_msg(tab_id, &m, 0) == 0) break;
        pxe_sleep_ms(1);
    }
}

/* ------------------------------------------------------------------------- */
/* Resource loading                                                          */
/* ------------------------------------------------------------------------- */
static void rp_resource_release(const neko_resource_response* self) {
    if (!self) return;
    if (self->data) bnet_free((void*)self->data);
}

static int rp_map_resource_type(int type) {
    switch (type) {
        case NEKO_RES_DOCUMENT:   return BNET_RT_DOCUMENT;
        case NEKO_RES_STYLESHEET: return BNET_RT_STYLESHEET;
        case NEKO_RES_SCRIPT:     return BNET_RT_SCRIPT;
        case NEKO_RES_IMAGE:      return BNET_RT_IMAGE;
        case NEKO_RES_FONT:       return BNET_RT_FONT;
        case NEKO_RES_XHR:        return BNET_RT_XHR;
        default:                  return BNET_RT_OTHER;
    }
}

static int rp_is_file_url(const char* url) {
    return url && strncmp(url, "file:", 5) == 0;
}

/* Convert file:///C:/dir/name or file://C:/dir/name to the PXE path form. */
static int rp_file_url_to_path(const char* url, char* out, size_t cap) {
    if (!url || !out || cap < 8) return -1;
    const char* p = url + 5;
    if (strncmp(p, "///", 3) == 0) p += 3;
    else if (strncmp(p, "//", 2) == 0) p += 2;
    while (*p == '/') p++;
    size_t o = 0;
    while (*p && o + 1 < cap) {
        char c = *p++;
        if (c == '%' && p[0] && p[1]) {
            int hi = (p[0] >= '0' && p[0] <= '9') ? p[0] - '0'
                   : (p[0] >= 'a' && p[0] <= 'f') ? p[0] - 'a' + 10
                   : (p[0] >= 'A' && p[0] <= 'F') ? p[0] - 'A' + 10 : -1;
            int lo = (p[1] >= '0' && p[1] <= '9') ? p[1] - '0'
                   : (p[1] >= 'a' && p[1] <= 'f') ? p[1] - 'a' + 10
                   : (p[1] >= 'A' && p[1] <= 'F') ? p[1] - 'A' + 10 : -1;
            if (hi >= 0 && lo >= 0) {
                c = (char)((hi << 4) | lo);
                p += 2;
            }
        }
        if (c == '/') c = '\\';
        out[o++] = c;
    }
    out[o] = 0;
    return o >= 3 ? 0 : -1;
}

static int rp_read_local(const char* url, uint8_t** data, size_t* len,
                         char* final_url, size_t final_cap, char* err, size_t err_cap) {
    char path[512];
    if (rp_file_url_to_path(url, path, sizeof(path)) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "invalid file URL");
        return -1;
    }
    void* raw = NULL;
    size_t n = 0;
    if (bsys_read_file(path, &raw, &n, 64u * 1024u * 1024u) != 0 || !raw) {
        if (err && err_cap) snprintf(err, err_cap, "cannot read %s", path);
        return -1;
    }
    *data = (uint8_t*)raw;
    *len = n;
    if (final_url && final_cap) snprintf(final_url, final_cap, "%s", url);
    return 0;
}

static uint64_t rp_now_ms(void* user) {
    (void)user;
    return (uint64_t)(pxe_get_time_ns() / 1000000ULL);
}

static int rp_load_resource(void* user, uint32_t tab_id, int type, const char* url,
                            const char* referrer, neko_resource_response* out) {
    (void)user;
    if (!url || !url[0] || !out) return -1;
    memset(out, 0, sizeof(*out));
    uint64_t t0 = rp_now_ms(NULL);

    if (rp_is_file_url(url)) {
        uint8_t* body = NULL;
        size_t n = 0;
        char error[BNET_MAX_ERROR];
        error[0] = '\0';
        if (rp_read_local(url, &body, &n, out->final_url, sizeof(out->final_url),
                          error, sizeof(error)) != 0 || !body) {
            rp_post_net(tab_id, type, url, 0, (int)(rp_now_ms(NULL) - t0),
                        BNETLOG_ERROR, 0, error);
            if (type == NEKO_RES_DOCUMENT)
                rp_post_doc_failure(tab_id, url, BNET_ERR_IO,
                                    error[0] ? error : "cannot read local file");
            out->error = 1;
            out->status = 0;
            return -1;
        }
        out->data = body;
        out->len = n;
        out->status = 200;
        out->error = 0;
        out->release = rp_resource_release;
        snprintf(out->mime, sizeof(out->mime), "%s",
                 type == NEKO_RES_DOCUMENT ? "text/html; charset=utf-8"
                                           : "application/octet-stream");
        rp_post_net(tab_id, type, url, 200, (int)(rp_now_ms(NULL) - t0),
                    0, (uint64_t)n, NULL);
        if (type == NEKO_RES_DOCUMENT) rp_set_doc_url(tab_id, url);
        return 0;
    }

    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        rp_post_net(tab_id, type, url, 0, (int)(rp_now_ms(NULL) - t0),
                    BNETLOG_ERROR, 0, "unsupported URL scheme");
        if (type == NEKO_RES_DOCUMENT)
            rp_post_doc_failure(tab_id, url, BNET_ERR_UNSUPPORTED, "Unsupported URL scheme");
        out->error = 1;
        return -1;
    }

    bnet_request_t req;
    bnet_request_init(&req);
    req.method = BNET_METHOD_GET;
    req.follow_redirects = 1;
    req.timeout_ms = (type == NEKO_RES_DOCUMENT) ? 25000 :
                     (type == NEKO_RES_STYLESHEET || type == NEKO_RES_SCRIPT) ? 8000 : 5000;
    req.resource_type = rp_map_resource_type(type);
    req.initiator_url = referrer && referrer[0] ? referrer : NULL;
    req.is_navigation = (type == NEKO_RES_DOCUMENT);
    req.credentials_mode = BNET_CRED_INCLUDE;
    req.cors_mode = BNET_CORS_MODE_NO_CORS;
    req.priority = bnet_priority_for_resource(req.resource_type);
    req.allow_insecure = rp_insecure(tab_id);
    int view_source = (type == NEKO_RES_DOCUMENT) ? rp_take_view_source(tab_id) : 0;

    uint32_t flags = 0;
    char cookie_check[1024];
    if (bnet_cookie_build_header(bnet_cookie_global(), url, cookie_check, sizeof(cookie_check)) > 0)
        flags |= BNETLOG_COOKIE_SENT;
    if (strncmp(url, "https://", 8) == 0) flags |= BNETLOG_TLS;

    uint8_t* body = NULL;
    size_t n = 0;
    int rc = bnet_fetch(url, &req, &body, &n);
    int duration = (int)(rp_now_ms(NULL) - t0);
    if (req.from_cache) flags |= BNETLOG_FROM_CACHE;
    if (req.redirect_count > 0) flags |= BNETLOG_REDIRECT;
    const char* final_url = req.final_url[0] ? req.final_url : url;

    if (rc != BNET_OK) {
        char detail[BNET_MAX_ERROR];
        if (req.error[0]) snprintf(detail, sizeof(detail), "%s", req.error);
        else snprintf(detail, sizeof(detail), "%s", bnet_strerror(rc));
        rp_post_net(tab_id, type, final_url, req.status, duration,
                    flags | BNETLOG_ERROR, 0, detail);
        if (body) bnet_free(body);
        if (type == NEKO_RES_DOCUMENT) rp_post_doc_failure(tab_id, url, rc, detail);
        out->error = 1;
        out->status = req.status;
        return -1;
    }

    if (type == NEKO_RES_DOCUMENT && n == 0) {
        rp_post_net(tab_id, type, final_url, req.status, duration,
                    flags | BNETLOG_ERROR, 0, "empty response");
        if (body) bnet_free(body);
        rp_post_doc_failure(tab_id, url, BNET_ERR_IO, "Empty response from server");
        out->error = 1;
        out->status = req.status;
        return -1;
    }

    rp_post_net(tab_id, type, final_url, req.status, duration, flags, (uint64_t)n, NULL);

    if (req.cert_warning) {
        /* The user continued past a certificate warning; record that the
         * connection is not verified for the lock popup. */
        bmsg_t ci;
        memset(&ci, 0, sizeof(ci));
        ci.type = BMSG_CERT_INFO;
        ci.a = 0;
        ci.b = -1;
        bmsg_set_text(&ci, "Certificate not verified");
        bmsg_set_text2(&ci, req.cert_warning_text[0] ? req.cert_warning_text : "proceeded by user");
        (void)rp_push_msg(tab_id, &ci, 0);
    }

    out->data = body;
    out->len = n;
    out->status = req.status;
    out->error = 0;
    snprintf(out->final_url, sizeof(out->final_url), "%s", final_url);
    if (view_source)
        snprintf(out->mime, sizeof(out->mime), "text/plain; charset=utf-8");
    else
        snprintf(out->mime, sizeof(out->mime), "%s", req.content_type);
    out->release = rp_resource_release;
    if (type == NEKO_RES_DOCUMENT) rp_set_doc_url(tab_id, final_url);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* JS bridge hooks: fetch/XHR, Web Storage, crypto, dialogs, document.cookie */
/* ------------------------------------------------------------------------- */
static int rp_ci_eq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        ++a; ++b;
    }
    return *a == 0 && *b == 0;
}

static int rp_ci_prefix(const char* s, const char* prefix) {
    if (!s || !prefix) return 0;
    while (*prefix) {
        int ca = (unsigned char)*s, cb = (unsigned char)*prefix;
        if (!ca) return 0;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        ++s; ++prefix;
    }
    return 1;
}

static int rp_method_id(const char* method) {
    if (!method || !method[0]) return BNET_METHOD_GET;
    if (rp_ci_eq(method, "GET")) return BNET_METHOD_GET;
    if (rp_ci_eq(method, "POST")) return BNET_METHOD_POST;
    if (rp_ci_eq(method, "HEAD")) return BNET_METHOD_HEAD;
    if (rp_ci_eq(method, "OPTIONS")) return BNET_METHOD_OPTIONS;
    if (rp_ci_eq(method, "PUT")) return BNET_METHOD_PUT;
    if (rp_ci_eq(method, "DELETE")) return BNET_METHOD_DELETE;
    if (rp_ci_eq(method, "PATCH")) return BNET_METHOD_PATCH;
    return -1;
}

/* Header names the network layer owns; scripts must not override them. */
static int rp_header_managed(const char* name) {
    return rp_ci_eq(name, "cookie") || rp_ci_eq(name, "host") ||
           rp_ci_eq(name, "content-length") || rp_ci_eq(name, "connection") ||
           rp_ci_eq(name, "origin") || rp_ci_eq(name, "referer") ||
           rp_ci_eq(name, "user-agent") || rp_ci_eq(name, "accept-encoding") ||
           rp_ci_eq(name, "cookie2") || rp_ci_eq(name, "keep-alive") ||
           rp_ci_eq(name, "transfer-encoding") || rp_ci_eq(name, "te") ||
           rp_ci_eq(name, "trailer") || rp_ci_eq(name, "upgrade") ||
           rp_ci_eq(name, "expect") || rp_ci_eq(name, "set-cookie") ||
           rp_ci_eq(name, "date") || rp_ci_eq(name, "dnt") || rp_ci_eq(name, "via") ||
           rp_ci_prefix(name, "proxy-") || rp_ci_prefix(name, "sec-") ||
           rp_ci_prefix(name, "access-control-request-");
}

/* RFC 7230 token name, bounded length. */
static int rp_header_name_valid(const char* s) {
    if (!s || !s[0]) return 0;
    size_t n = 0;
    for (; s[n]; ++n) {
        if (n >= 128) return 0;
        unsigned char c = (unsigned char)s[n];
        int ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                 (c >= 'A' && c <= 'Z') || c == '!' || c == '#' || c == '$' ||
                 c == '%' || c == '&' || c == '\'' || c == '*' || c == '+' ||
                 c == '-' || c == '.' || c == '^' || c == '_' || c == '`' ||
                 c == '|' || c == '~';
        if (!ok) return 0;
    }
    return 1;
}

/* Reject CR/LF/CTL injection and over-long values. */
static int rp_header_value_valid(const char* s) {
    if (!s) return 0;
    size_t n = 0;
    for (; s[n]; ++n) {
        unsigned char c = (unsigned char)s[n];
        if (n >= 4096) return 0;
        if (c == '\r' || c == '\n' || c == 0x7f || (c < 0x20 && c != '\t')) return 0;
    }
    return 1;
}

/* fetch() CORS-safelisted request headers. */
static int rp_header_simple(const char* name, const char* value) {
    if (rp_ci_eq(name, "accept") || rp_ci_eq(name, "accept-language") ||
        rp_ci_eq(name, "content-language") || rp_ci_eq(name, "range"))
        return 1;
    if (rp_ci_eq(name, "content-type") && value) {
        if (rp_ci_prefix(value, "application/x-www-form-urlencoded") ||
            rp_ci_prefix(value, "multipart/form-data") ||
            rp_ci_prefix(value, "text/plain"))
            return 1;
    }
    return 0;
}

static int rp_http_request(void* user, uint32_t tab_id, const char* method, const char* url,
                           const char* const* names, const char* const* values, size_t count,
                           const char* body, size_t body_len, const char* credentials,
                           neko_resource_response* out) {
    if (!url || !url[0] || !out) return -1;
    memset(out, 0, sizeof(*out));
    int method_id = rp_method_id(method);
    if (method_id < 0) { out->error = 1; return -1; }
    if (rp_is_file_url(url)) {
        /* fetch_sync also serves local pages; keep file:// GETs working. */
        if (method_id == BNET_METHOD_GET)
            return rp_load_resource(user, tab_id, NEKO_RES_XHR, url, NULL, out);
        if (method_id == BNET_METHOD_HEAD) {
            neko_resource_response tmp;
            memset(&tmp, 0, sizeof(tmp));
            int rc = rp_load_resource(user, tab_id, NEKO_RES_XHR, url, NULL, &tmp);
            if (rc != 0) { *out = tmp; return rc; }
            if (tmp.release) tmp.release(&tmp);
            memset(out, 0, sizeof(*out));
            out->data = (const uint8_t*)malloc(1);
            if (!out->data) { out->error = 1; return -1; }
            out->status = 200;
            snprintf(out->final_url, sizeof(out->final_url), "%s", tmp.final_url);
            snprintf(out->mime, sizeof(out->mime), "%s", tmp.mime);
            out->release = rp_resource_release;
            return 0;
        }
        out->error = 1;
        return -1;
    }
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        out->error = 1;
        return -1;
    }
    if (!names || !values) count = 0;
    uint64_t t0 = rp_now_ms(NULL);

    char doc_url[1024];
    rp_get_doc_url(tab_id, doc_url, sizeof(doc_url));
    char doc_origin[300];
    doc_origin[0] = 0;
    int have_initiator = doc_url[0] &&
        bnet_origin_serialize(doc_url, doc_origin, sizeof(doc_origin)) == BNET_OK;
    int same_origin = have_initiator && bnet_urls_same_origin(doc_url, url);
    int cred_include = credentials && rp_ci_eq(credentials, "include");
    int cred_omit = credentials && rp_ci_eq(credentials, "omit");

    bnet_request_t req;
    bnet_request_init(&req);
    req.method = method_id;
    req.follow_redirects = 1;
    req.timeout_ms = 12000;
    req.resource_type = BNET_RT_XHR;
    req.is_navigation = 0;
    req.priority = bnet_priority_for_resource(req.resource_type);
    req.allow_insecure = rp_insecure(tab_id);
    req.initiator_url = have_initiator ? doc_url : NULL;
    if (cred_omit) {
        req.credentials_mode = BNET_CRED_OMIT;
        req.disable_cookies = 1;
    } else if (cred_include) {
        req.credentials_mode = BNET_CRED_INCLUDE;
    } else {
        /* "same-origin" credentials: cookies only on same-origin requests.
         * Cross-origin requests are credential-less for the CORS check too. */
        if (!have_initiator || !same_origin) {
            req.credentials_mode = BNET_CRED_OMIT;
            req.disable_cookies = 1;
        } else {
            req.credentials_mode = BNET_CRED_SAME_ORIGIN;
        }
    }

    int body_method = (method_id == BNET_METHOD_POST || method_id == BNET_METHOD_PUT ||
                       method_id == BNET_METHOD_PATCH);
    int fetch_like = method_id != BNET_METHOD_GET && method_id != BNET_METHOD_HEAD;
    if (body_len > 0 || cred_omit || cred_include) fetch_like = 1;

    /* Validate/filter headers once for the allocation size. */
    size_t extra_cap = 1;
    char content_type[256];
    content_type[0] = 0;
    int has_non_simple = 0;
    for (size_t i = 0; i < count; ++i) {
        const char* n = names[i];
        const char* v = values[i];
        if (!n || !v || rp_header_managed(n)) continue;
        if (!rp_header_name_valid(n) || !rp_header_value_valid(v)) continue;
        size_t add = strlen(n) + strlen(v) + 4;
        if (extra_cap + add > 32768) continue;
        extra_cap += add;
        if (rp_ci_eq(n, "content-type"))
            snprintf(content_type, sizeof(content_type), "%s", v);
        if (!rp_header_simple(n, v)) has_non_simple = 1;
    }
    if (has_non_simple) fetch_like = 1;
    /* CORS mode is for fetch/XHR-like requests only; simple GET/HEAD (also
     * used by <script> loaders) stays NO_CORS so cross-origin scripts keep
     * working. */
    req.cors_mode = (fetch_like && have_initiator) ? BNET_CORS_MODE_CORS
                                                   : BNET_CORS_MODE_NO_CORS;

    /* Build the extra header block and the CORS preflight header list. */
    char req_headers[1024];
    req_headers[0] = 0;
    char* extra = (char*)malloc(extra_cap);
    if (!extra) { out->error = 1; return -1; }
    extra[0] = 0;
    int need_preflight = 0, header_overflow = 0;
    for (size_t i = 0; i < count; ++i) {
        const char* n = names[i];
        const char* v = values[i];
        if (!n || !v || rp_header_managed(n)) continue;
        if (!rp_header_name_valid(n) || !rp_header_value_valid(v)) continue;
        if (!(body_method && rp_ci_eq(n, "content-type"))) {
            size_t cur = strlen(extra);
            size_t need = strlen(n) + strlen(v) + 4;
            if (cur + need < extra_cap)
                snprintf(extra + cur, extra_cap - cur, "%s: %s\r\n", n, v);
        }
        if (!rp_header_simple(n, v)) {
            need_preflight = 1;
            size_t rl = strlen(req_headers);
            if (rl + strlen(n) + 3 < sizeof(req_headers))
                snprintf(req_headers + rl, sizeof(req_headers) - rl, "%s%s",
                         rl ? ", " : "", n);
            else
                header_overflow = 1;
        }
    }
    if (header_overflow && req.cors_mode == BNET_CORS_MODE_CORS &&
        have_initiator && !same_origin) {
        free(extra);
        out->error = 1;
        return -1;
    }
    req.extra_headers = extra[0] ? extra : NULL;
    if (body_method) {
        if (content_type[0])
            req.post_content_type = content_type;
        else if (body_len > 0)
            req.post_content_type = "text/plain;charset=UTF-8";
    }
    if (body_method && body && body_len > 0) {
        req.body = body;
        req.body_len = body_len;
    }

    /* Cross-origin CORS preflight for non-simple requests. */
    if (req.cors_mode == BNET_CORS_MODE_CORS && have_initiator && !same_origin) {
        int simple_method = (method_id == BNET_METHOD_GET || method_id == BNET_METHOD_HEAD ||
                             method_id == BNET_METHOD_POST);
        if (!simple_method || need_preflight) {
            char perr[160];
            perr[0] = 0;
            int prc = bnet_cors_preflight_fetch(url, doc_origin, method ? method : "GET",
                                                req_headers, cred_include ? 1 : 0,
                                                20000, perr, sizeof(perr));
            if (prc != BNET_OK) {
                uint32_t pflags = BNETLOG_ERROR;
                if (strncmp(url, "https://", 8) == 0) pflags |= BNETLOG_TLS;
                int duration = (int)(rp_now_ms(NULL) - t0);
                rp_post_net(tab_id, NEKO_RES_XHR, url, 0, duration, pflags, 0,
                            perr[0] ? perr : "CORS preflight failed");
                free(extra);
                out->error = 1;
                return -1;
            }
        }
    }

    uint32_t flags = 0;
    char cookie_check[1024];
    if (!req.disable_cookies &&
        bnet_cookie_build_header(bnet_cookie_global(), url, cookie_check, sizeof(cookie_check)) > 0)
        flags |= BNETLOG_COOKIE_SENT;
    if (strncmp(url, "https://", 8) == 0) flags |= BNETLOG_TLS;
    uint8_t* resp_body = NULL;
    size_t n = 0;
    int rc = bnet_fetch(url, &req, &resp_body, &n);
    int duration = (int)(rp_now_ms(NULL) - t0);
    if (req.from_cache) flags |= BNETLOG_FROM_CACHE;
    if (req.redirect_count > 0) flags |= BNETLOG_REDIRECT;
    const char* final_url = req.final_url[0] ? req.final_url : url;
    if (rc != BNET_OK) {
        char detail[BNET_MAX_ERROR];
        if (req.error[0]) snprintf(detail, sizeof(detail), "%s", req.error);
        else snprintf(detail, sizeof(detail), "%s", bnet_strerror(rc));
        rp_post_net(tab_id, NEKO_RES_XHR, final_url, req.status, duration,
                    flags | BNETLOG_ERROR, 0, detail);
        if (resp_body) bnet_free(resp_body);
        free(extra);
        out->error = 1;
        out->status = req.status;
        return -1;
    }
    rp_post_net(tab_id, NEKO_RES_XHR, final_url, req.status, duration, flags, (uint64_t)n, NULL);
    out->data = resp_body;
    out->len = n;
    out->status = req.status;
    out->error = 0;
    snprintf(out->final_url, sizeof(out->final_url), "%s", final_url);
    snprintf(out->mime, sizeof(out->mime), "%s", req.content_type);
    out->release = rp_resource_release;
    free(extra);
    return 0;
}

static int rp_storage_get(void* user, uint32_t tab_id, int area, const char* origin,
                          const char* key, char* out, size_t cap) {
    (void)user;
    if (!origin || !key || !out || cap == 0) return -1;
    out[0] = 0;
    char* value = NULL;
    int rc;
    if (area == 1) {
        bnet_session_storage_t* s = rp_session_storage(tab_id, 1);
        rc = s ? bnet_session_storage_get(s, origin, key, &value) : -1;
    } else {
        rc = bnet_local_storage_get(origin, key, &value);
    }
    if (rc != 0 || !value) {
        if (value) bnet_free(value);
        return -1;
    }
    size_t n = strlen(value);
    size_t c = n;
    if (c >= cap) c = cap - 1;
    memcpy(out, value, c);
    out[c] = 0;
    bnet_free(value);
    return (int)n;   /* full length even when truncated, per JS host contract */
}

static int rp_storage_set(void* user, uint32_t tab_id, int area, const char* origin,
                          const char* key, const char* value, size_t value_len) {
    (void)user;
    if (!origin || !key) return -1;
    if (!value) {
        if (area == 1) {
            bnet_session_storage_t* s = rp_session_storage(tab_id, 1);
            return s ? bnet_session_storage_remove(s, origin, key) : -1;
        }
        return bnet_local_storage_remove(origin, key);
    }
    char* copy = (char*)malloc(value_len + 1);
    if (!copy) return -1;
    memcpy(copy, value, value_len);
    copy[value_len] = 0;
    int rc;
    if (area == 1) {
        bnet_session_storage_t* s = rp_session_storage(tab_id, 1);
        rc = s ? bnet_session_storage_set(s, origin, key, copy) : -1;
    } else {
        rc = bnet_local_storage_set(origin, key, copy);
    }
    free(copy);
    return rc;
}

static int rp_storage_keys(void* user, uint32_t tab_id, int area, const char* origin,
                           void (*cb)(void* cb_user, const char* key, size_t key_len),
                           void* cb_user) {
    (void)user;
    if (!origin || !cb) return -1;
    char** keys = NULL;
    size_t count = 0;
    int rc;
    if (area == 1) {
        bnet_session_storage_t* s = rp_session_storage(tab_id, 1);
        rc = s ? bnet_session_storage_keys(s, origin, &keys, &count) : -1;
    } else {
        rc = bnet_local_storage_keys(origin, &keys, &count);
    }
    if (rc != 0 || !keys) return -1;
    for (size_t i = 0; i < count; ++i)
        if (keys[i]) cb(cb_user, keys[i], strlen(keys[i]));
    bnet_storage_free_keys(keys, count);
    return 0;
}

static int rp_random_bytes(void* user, void* out, size_t len) {
    (void)user;
    if (!out && len) return -1;
    int rc = pxe_getrandom(out, len);
    return (rc >= 0 && (size_t)rc == len) ? 0 : -1;
}

static void rp_alert(void* user, uint32_t tab_id, const char* message) {
    (void)user;
    char line[512];
    snprintf(line, sizeof(line), "JavaScript: %s", message ? message : "");
    bmsg_t m;
    memset(&m, 0, sizeof(m));
    m.type = BMSG_STATUS;
    m.a = 0;
    bmsg_set_text(&m, line);
    (void)rp_push_msg(tab_id, &m, 0);
    memset(&m, 0, sizeof(m));
    m.type = BMSG_CONSOLE;
    m.a = 1;
    bmsg_set_text(&m, message ? message : "");
    bmsg_set_text2(&m, "alert");
    (void)rp_push_msg(tab_id, &m, 0);
}

static char* rp_cookie_get(void* user, uint32_t tab_id, const char* url) {
    (void)user;
    (void)tab_id;
    char* out = NULL;
    if (url && url[0]) (void)bnet_cookie_js_get_alloc(bnet_cookie_global(), url, &out);
    if (!out) {
        out = (char*)malloc(1);
        if (out) out[0] = 0;
    }
    return out;
}

static int rp_cookie_set(void* user, uint32_t tab_id, const char* url, const char* cookie_line,
                         size_t len) {
    (void)user;
    (void)tab_id;
    if (!url || !cookie_line) return -1;
    char* copy = (char*)malloc(len + 1);
    if (!copy) return -1;
    memcpy(copy, cookie_line, len);
    copy[len] = 0;
    int rc = bnet_cookie_js_set(bnet_cookie_global(), url, copy);
    free(copy);
    return rc >= 0 ? 0 : -1;
}

/* ------------------------------------------------------------------------- */
/* System files (fonts.ini / font files) and thread services                 */
/* ------------------------------------------------------------------------- */
extern const void* __pxe_get_ttf_shm(size_t* out_size);

#define RP_FONT_CACHE_MAX 8
typedef struct rp_font_cache_entry {
    char     name[64];
    uint8_t* data;
    size_t   len;
} rp_font_cache_entry_t;
static rp_font_cache_entry_t g_rp_font_cache[RP_FONT_CACHE_MAX];

static const char* rp_basename(const char* path) {
    if (!path) return "";
    const char* last = path;
    for (const char* p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') last = p + 1;
    }
    return last;
}

static int rp_is_font_filename(const char* base) {
    if (!base) return 0;
    const char* dot = strrchr(base, '.');
    if (!dot) return 0;
    return rp_ci_eq(dot, ".ttf") || rp_ci_eq(dot, ".otf");
}

/* Zero-copy lookup against the kernel's read-only shared TrueType font pool
 * mapped at NEKO_TTF_FONT_R3_VA. Avoids duplicating ~5.2 MiB of system TTFs
 * per tab in userland heap. */
static int rp_try_ttf_shm(const char* base, const uint8_t** data, size_t* len) {
    uint32_t face_id = NEKO_TTF_MAX_FACES;
    if (rp_ci_eq(base, "NotoSans-Regular.ttf"))          face_id = NEKO_TTF_FACE_SANS_REG;
    else if (rp_ci_eq(base, "NotoSans-Bold.ttf"))        face_id = NEKO_TTF_FACE_SANS_BOLD;
    else if (rp_ci_eq(base, "NotoSansMono-Regular.ttf")) face_id = NEKO_TTF_FACE_MONO_REG;
    else if (rp_ci_eq(base, "NotoSansSC-Regular.ttf"))   face_id = NEKO_TTF_FACE_CJK_REG;
    else return -1;

    size_t shm_size = 0;
    rp_lock();
    const void* shm = __pxe_get_ttf_shm(&shm_size);
    rp_unlock();
    if (!shm || shm_size < sizeof(neko_ttf_shm_header_t)) return -1;

    const neko_ttf_shm_header_t* hdr = (const neko_ttf_shm_header_t*)shm;
    if (hdr->magic != NEKO_TTF_SHM_MAGIC || hdr->version != NEKO_TTF_SHM_VERSION) return -1;
    if (face_id >= hdr->face_count || face_id >= NEKO_TTF_MAX_FACES) return -1;
    const neko_ttf_face_entry_t* fe = &hdr->faces[face_id];
    if (fe->size == 0) return -1;
    if ((size_t)fe->offset > shm_size || (size_t)fe->size > shm_size - (size_t)fe->offset) return -1;

    *data = (const uint8_t*)shm + fe->offset;
    *len = (size_t)fe->size;
    return 0;
}

static int rp_read_file(void* user, const char* path, const uint8_t** data,
                        size_t* len, void** cookie, void (**release)(void*)) {
    (void)user;
    if (!path || !data || !len) return -1;

    const char* base = rp_basename(path);
    if (base[0] && rp_try_ttf_shm(base, data, len) == 0) {
        if (cookie) *cookie = NULL;
        if (release) *release = NULL;
        return 0;
    }

    int cacheable_font = base[0] && rp_is_font_filename(base);
    if (cacheable_font) {
        rp_lock();
        for (int i = 0; i < RP_FONT_CACHE_MAX; ++i) {
            if (g_rp_font_cache[i].data && rp_ci_eq(g_rp_font_cache[i].name, base)) {
                *data = g_rp_font_cache[i].data;
                *len = g_rp_font_cache[i].len;
                rp_unlock();
                if (cookie) *cookie = NULL;
                if (release) *release = NULL;
                return 0;
            }
        }
        rp_unlock();
    }

    char norm[384];
    size_t o = 0;
    for (const char* p = path; *p && o + 1 < sizeof(norm); ++p)
        norm[o++] = (*p == '/') ? '\\' : *p;
    norm[o] = 0;
    char full[384];
    if (!bsys_find_system_file(norm, full, sizeof(full))) {
        if (bsys_exists(norm)) snprintf(full, sizeof(full), "%s", norm);
        else if (bsys_exists(path)) snprintf(full, sizeof(full), "%s", path);
        else return -1;
    }
    void* raw = NULL;
    size_t n = 0;
    if (bsys_read_file(full, &raw, &n, 64u * 1024u * 1024u) != 0 || !raw) return -1;

    if (cacheable_font) {
        rp_lock();
        for (int i = 0; i < RP_FONT_CACHE_MAX; ++i) {
            if (g_rp_font_cache[i].data && rp_ci_eq(g_rp_font_cache[i].name, base)) {
                *data = g_rp_font_cache[i].data;
                *len = g_rp_font_cache[i].len;
                rp_unlock();
                free(raw);
                if (cookie) *cookie = NULL;
                if (release) *release = NULL;
                return 0;
            }
        }
        for (int i = 0; i < RP_FONT_CACHE_MAX; ++i) {
            if (!g_rp_font_cache[i].data) {
                snprintf(g_rp_font_cache[i].name, sizeof(g_rp_font_cache[i].name), "%s", base);
                g_rp_font_cache[i].data = (uint8_t*)raw;
                g_rp_font_cache[i].len = n;
                *data = g_rp_font_cache[i].data;
                *len = g_rp_font_cache[i].len;
                rp_unlock();
                if (cookie) *cookie = NULL;
                if (release) *release = NULL;
                return 0;
            }
        }
        rp_unlock();
    }

    *data = (const uint8_t*)raw;
    *len = n;
    if (cookie) *cookie = raw;
    if (release) *release = free;
    return 0;
}

static void rp_trim_memory(void* user) {
    (void)user;
    (void)pxe_mimalloc_trim();
}

static void rp_sleep_ms(void* user, int ms) {
    (void)user;
    if (ms > 0) pxe_sleep_ms((uint32_t)ms);
}

static void rp_log(void* user, const char* line) {
    (void)user;
    if (line) pxe_debug_log(line);
}

void browser_renderer_platform_init(void) {
    /* Probe kernel TTF SHM once on the main thread before spawning tabs. */
    (void)__pxe_get_ttf_shm(NULL);

    neko_tab_platform platform;
    memset(&platform, 0, sizeof(platform));
    platform.load_resource = rp_load_resource;
    platform.read_file = rp_read_file;
    platform.sleep_ms = rp_sleep_ms;
    platform.now_ms = rp_now_ms;
    platform.log = rp_log;
    platform.http_request = rp_http_request;
    platform.storage_get = rp_storage_get;
    platform.storage_set = rp_storage_set;
    platform.storage_keys = rp_storage_keys;
    platform.random_bytes = rp_random_bytes;
    platform.alert = rp_alert;
    platform.cookie_get = rp_cookie_get;
    platform.cookie_set = rp_cookie_set;
    platform.trim_memory = rp_trim_memory;
    neko_tab_thread_set_platform(&platform);
}
