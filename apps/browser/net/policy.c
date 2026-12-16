/*
 * Browser security/request policy helpers: origins & sites, Referrer-Policy,
 * mixed content, User-Agent, Accept headers and the per-tab limiter/breaker.
 * Pure C + the platform mutex layer; host-testable.
 */
#include "policy.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bnet_platform.h"

/* =========================================================================
 * Origins and sites
 * ========================================================================= */

static int origin_from_parsed(const bnet_url_t* u, char* out, size_t cap) {
    int default_port = u->https ? 443 : 80;
    int n;
    if (u->port != default_port)
        n = snprintf(out, cap, "%s://%s:%u", u->scheme, u->host, (unsigned)u->port);
    else
        n = snprintf(out, cap, "%s://%s", u->scheme, u->host);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

int bnet_origin_serialize(const char* url, char* out, size_t cap) {
    if (!out || cap == 0) return BNET_ERR_INVALID;
    out[0] = '\0';
    if (!url) return BNET_ERR_INVALID;
    bnet_url_t u;
    if (bnet_url_parse(url, &u) != BNET_OK) return BNET_ERR_INVALID;
    if (origin_from_parsed(&u, out, cap) != 0) return BNET_ERR_INVALID;
    return BNET_OK;
}

/* Normalises an origin string for comparison (lowercase scheme/host, strips
 * default ports). Returns 0 on success. */
static int normalize_origin(const char* in, char* out, size_t cap) {
    if (!in || !out || cap == 0) return -1;
    while (*in == ' ' || *in == '\t') in++;
    size_t n = 0;
    while (in[n] && n + 1 < cap) {
        unsigned char c = (unsigned char)in[n];
        out[n] = (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
        n++;
    }
    while (n > 0 && (out[n - 1] == '/' || out[n - 1] == ' ' || out[n - 1] == '\t')) n--;
    out[n] = '\0';
    if (n == 0 || strcmp(out, "null") == 0) return n == 0 ? -1 : 0;
    if (strncmp(out, "http://", 7) == 0) {
        size_t l = strlen(out);
        if (l > 7 + 3 && strcmp(out + l - 3, ":80") == 0) out[l - 3] = '\0';
    } else if (strncmp(out, "https://", 8) == 0) {
        size_t l = strlen(out);
        if (l > 8 + 4 && strcmp(out + l - 4, ":443") == 0) out[l - 4] = '\0';
    }
    return 0;
}

int bnet_origin_equal(const char* origin_a, const char* origin_b) {
    if (!origin_a || !origin_b) return 0;
    char a[300], b[300];
    if (normalize_origin(origin_a, a, sizeof(a)) != 0) return 0;
    if (normalize_origin(origin_b, b, sizeof(b)) != 0) return 0;
    return strcmp(a, b) == 0;
}

int bnet_urls_same_origin(const char* url_a, const char* url_b) {
    char oa[300], ob[300];
    if (bnet_origin_serialize(url_a, oa, sizeof(oa)) != BNET_OK) return 0;
    if (bnet_origin_serialize(url_b, ob, sizeof(ob)) != BNET_OK) return 0;
    return strcmp(oa, ob) == 0;
}

int bnet_site_for_url(const char* url, char* out, size_t cap) {
    if (!out || cap == 0) return BNET_ERR_INVALID;
    out[0] = '\0';
    bnet_url_t u;
    if (bnet_url_parse(url, &u) != BNET_OK) return BNET_ERR_INVALID;
    char reg[256];
    const char* host = u.host;
    if (!bnet_psl_is_ip(u.host)) {
        if (bnet_psl_registrable_domain(u.host, reg, sizeof(reg)) == 0) host = reg;
    }
    int n = snprintf(out, cap, "%s://%s", u.scheme, host);
    if (n <= 0 || (size_t)n >= cap) { out[0] = '\0'; return BNET_ERR_INVALID; }
    return BNET_OK;
}

int bnet_sites_equal(const char* site_a, const char* site_b) {
    if (!site_a || !site_b) return 0;
    while (*site_a == ' ') site_a++;
    while (*site_b == ' ') site_b++;
    return strcasecmp(site_a, site_b) == 0;
}

int bnet_urls_same_site(const char* url_a, const char* url_b) {
    char a[300], b[300];
    if (bnet_site_for_url(url_a, a, sizeof(a)) != BNET_OK) return 0;
    if (bnet_site_for_url(url_b, b, sizeof(b)) != BNET_OK) return 0;
    return bnet_sites_equal(a, b);
}

/* =========================================================================
 * Priorities
 * ========================================================================= */

int bnet_priority_for_resource(int resource_type) {
    switch (resource_type) {
        case BNET_RT_DOCUMENT: return BNET_PRIO_MAIN_DOCUMENT;
        case BNET_RT_STYLESHEET: return BNET_PRIO_STYLESHEET;
        case BNET_RT_SCRIPT: return BNET_PRIO_SYNC_SCRIPT;
        case BNET_RT_FONT: return BNET_PRIO_FONT;
        case BNET_RT_IMAGE: return BNET_PRIO_OTHER;
        case BNET_RT_BEACON: return BNET_PRIO_BEACON;
        default: return BNET_PRIO_OTHER;
    }
}

/* =========================================================================
 * Referrer-Policy
 * ========================================================================= */

int bnet_referrer_policy_parse(const char* header) {
    if (!header || !*header) return BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    int result = BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
    const char* p = header;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        const char* s = p;
        while (*p && *p != ',') p++;
        size_t n = (size_t)(p - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
        if (n == 0) continue;
        if (n == 11 && strncasecmp(s, "no-referrer", n) == 0)
            result = BNET_REFERRER_NO_REFERRER;
        else if (n == 24 && strncasecmp(s, "no-referrer-when-downgrade", n) == 0)
            result = BNET_REFERRER_NO_REFERRER_WHEN_DOWNGRADE;
        else if (n == 6 && strncasecmp(s, "origin", n) == 0)
            result = BNET_REFERRER_ORIGIN;
        else if (n == 22 && strncasecmp(s, "origin-when-cross-origin", n) == 0)
            result = BNET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN;
        else if (n == 11 && strncasecmp(s, "same-origin", n) == 0)
            result = BNET_REFERRER_SAME_ORIGIN;
        else if (n == 13 && strncasecmp(s, "strict-origin", n) == 0)
            result = BNET_REFERRER_STRICT_ORIGIN;
        else if (n == 30 && strncasecmp(s, "strict-origin-when-cross-origin", n) == 0)
            result = BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
        else if (n == 10 && strncasecmp(s, "unsafe-url", n) == 0)
            result = BNET_REFERRER_UNSAFE_URL;
        /* Unknown tokens are ignored (the previous valid token is kept). */
    }
    return result;
}

const char* bnet_referrer_policy_name(int policy) {
    switch (policy) {
        case BNET_REFERRER_NO_REFERRER: return "no-referrer";
        case BNET_REFERRER_NO_REFERRER_WHEN_DOWNGRADE: return "no-referrer-when-downgrade";
        case BNET_REFERRER_ORIGIN: return "origin";
        case BNET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN: return "origin-when-cross-origin";
        case BNET_REFERRER_SAME_ORIGIN: return "same-origin";
        case BNET_REFERRER_STRICT_ORIGIN: return "strict-origin";
        case BNET_REFERRER_UNSAFE_URL: return "unsafe-url";
        case BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN:
        default: return "strict-origin-when-cross-origin";
    }
}

int bnet_referrer_generate(int policy, const char* document_url,
                           const char* target_url, char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (policy == BNET_REFERRER_NO_REFERRER) return 0;
    if (!document_url || !document_url[0]) return 0;
    bnet_url_t doc;
    if (bnet_url_parse(document_url, &doc) != BNET_OK) return 0;
    bnet_url_t tgt;
    int tgt_ok = target_url && bnet_url_parse(target_url, &tgt) == BNET_OK;
    int downgrade = tgt_ok && doc.https && !tgt.https;
    int same_origin = tgt_ok && doc.https == tgt.https && doc.port == tgt.port &&
                      strcmp(doc.host, tgt.host) == 0;
    char full[BNET_MAX_URL];
    char origin[300];
    if (bnet_url_serialize(&doc, full, sizeof(full)) != 0) return 0;
    if (origin_from_parsed(&doc, origin, sizeof(origin)) != 0) return 0;

    const char* value = "";
    switch (policy) {
        case BNET_REFERRER_NO_REFERRER_WHEN_DOWNGRADE:
            value = downgrade ? "" : full;
            break;
        case BNET_REFERRER_ORIGIN:
            value = origin;
            break;
        case BNET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN:
            value = same_origin ? full : origin;
            break;
        case BNET_REFERRER_SAME_ORIGIN:
            value = same_origin ? full : "";
            break;
        case BNET_REFERRER_STRICT_ORIGIN:
            value = downgrade ? "" : origin;
            break;
        case BNET_REFERRER_UNSAFE_URL:
            value = full;
            break;
        case BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN:
        default:
            if (downgrade) value = "";
            else if (same_origin) value = full;
            else value = origin;
            break;
    }
    if (value[0]) {
        int n = snprintf(out, cap, "%s", value);
        if (n <= 0 || (size_t)n >= cap) { out[0] = '\0'; return -1; }
    }
    return 0;
}

/* =========================================================================
 * Mixed content
 * ========================================================================= */

int bnet_mixed_content_action(const char* page_url, const char* resource_url,
                              int resource_type, char* out_url, size_t out_cap) {
    if (out_url && out_cap) out_url[0] = '\0';
    bnet_url_t page, res;
    if (bnet_url_parse(page_url, &page) != BNET_OK) return BNET_ERR_INVALID;
    if (bnet_url_parse(resource_url, &res) != BNET_OK) return BNET_ERR_INVALID;
    if (!page.https || res.https) {
        if (out_url && out_cap) snprintf(out_url, out_cap, "%s", resource_url);
        return BNET_MIXED_ALLOW;
    }
    /* HTTPS page requesting an http:// subresource. */
    switch (resource_type) {
        case BNET_RT_IMAGE:
        case BNET_RT_MEDIA: {
            bnet_url_t up = res;
            up.https = 1;
            memcpy(up.scheme, "https", 6);
            if (up.port == 80) up.port = 443;
            if (out_url && out_cap) {
                if (bnet_url_serialize(&up, out_url, out_cap) != 0) return BNET_ERR_INVALID;
            }
            return BNET_MIXED_UPGRADE;
        }
        case BNET_RT_SCRIPT:
        case BNET_RT_STYLESHEET:
        case BNET_RT_FONT:
        case BNET_RT_XHR:
        case BNET_RT_FRAME:
        case BNET_RT_WORKER:
        case BNET_RT_BEACON:
        default:
            return BNET_MIXED_BLOCK;
    }
}

const char* bnet_mixed_content_action_name(int action) {
    switch (action) {
        case BNET_MIXED_ALLOW: return "allow";
        case BNET_MIXED_UPGRADE: return "upgrade";
        case BNET_MIXED_BLOCK: return "block";
        default: return "unknown";
    }
}

/* =========================================================================
 * UA / Accept / language
 * ========================================================================= */

static volatile int g_ua_mode = BNET_UA_MODE_CHROMIUM_NEKO;

int bnet_user_agent_mode(void) {
    int m = __atomic_load_n(&g_ua_mode, __ATOMIC_ACQUIRE);
    return m == BNET_UA_MODE_NEKO_ONLY ? BNET_UA_MODE_NEKO_ONLY : BNET_UA_MODE_CHROMIUM_NEKO;
}

void bnet_set_user_agent_mode(int mode) {
    int m = mode == BNET_UA_MODE_NEKO_ONLY ? BNET_UA_MODE_NEKO_ONLY : BNET_UA_MODE_CHROMIUM_NEKO;
    __atomic_store_n(&g_ua_mode, m, __ATOMIC_RELEASE);
}

const char* bnet_user_agent_for_mode(int mode) {
    if (mode == BNET_UA_MODE_NEKO_ONLY) return "NekoBrowse/3.0";
    return "Mozilla/5.0 (X11; PixelNeko x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
           "Chrome/" BNET_CHROME_VERSION " Safari/537.36 NekoBrowse/3.0";
}

const char* bnet_user_agent(void) {
    return bnet_user_agent_for_mode(bnet_user_agent_mode());
}

const char* bnet_platform_name(void) { return "Linux x86_64"; }

const char* bnet_accept_language(void) { return "zh-CN,zh;q=0.9,en;q=0.8"; }

const char* bnet_accept_for_resource(int resource_type) {
    switch (resource_type) {
        case BNET_RT_DOCUMENT:
            return "text/html,application/xhtml+xml,application/xml;q=0.9,"
                   "image/webp,image/png,image/*;q=0.8,*/*;q=0.5";
        case BNET_RT_STYLESHEET:
            return "text/css,*/*;q=0.1";
        case BNET_RT_SCRIPT:
            return "*/*";
        case BNET_RT_IMAGE:
            return "image/webp,image/png,image/jpeg,image/gif,image/svg+xml,image/*;q=0.8,*/*;q=0.5";
        case BNET_RT_FONT:
            return "font/woff2,font/woff,font/ttf,font/otf,*/*;q=0.5";
        case BNET_RT_XHR:
            return "application/json, text/plain, */*";
        case BNET_RT_MEDIA:
            return "video/webm,video/mp4,audio/webm,audio/mpeg,audio/ogg,*/*;q=0.5";
        case BNET_RT_BEACON:
            return "*/*";
        default:
            return "*/*";
    }
}

int bnet_header_has_token(const char* value, const char* token) {
    if (!value || !token) return 0;
    size_t tl = strlen(token);
    const char* p = value;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char* s = p;
        while (*p && *p != ',') p++;
        size_t n = (size_t)(p - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
        if (n == tl && strncasecmp(s, token, tl) == 0) return 1;
    }
    return 0;
}

/* =========================================================================
 * Per-tab limiter / breaker
 * ========================================================================= */

struct bnet_limiter {
    bnet_mutex_t lock;
    uint32_t max_requests;
    uint32_t max_concurrent;
    uint64_t max_memory;
    uint32_t requests;
    uint32_t concurrent;
    uint64_t memory;
    int tripped;
    char message[160];
    bnet_limiter_trip_fn hook;
    void* hook_user;
};

bnet_limiter_t* bnet_limiter_new(uint32_t max_requests, uint32_t max_concurrent,
                                 uint64_t max_memory) {
    bnet_limiter_t* l = (bnet_limiter_t*)calloc(1, sizeof(*l));
    if (!l) return NULL;
    bnet_mutex_init(&l->lock);
    l->max_requests = max_requests;
    l->max_concurrent = max_concurrent;
    l->max_memory = max_memory;
    return l;
}

bnet_limiter_t* bnet_limiter_new_default(void) {
    return bnet_limiter_new(BNET_LIMITER_DEFAULT_REQUESTS, BNET_LIMITER_DEFAULT_CONCURRENT,
                            BNET_LIMITER_DEFAULT_MEMORY);
}

void bnet_limiter_free(bnet_limiter_t* limiter) {
    if (!limiter) return;
    bnet_mutex_destroy(&limiter->lock);
    free(limiter);
}

void bnet_limiter_set_hook(bnet_limiter_t* limiter, bnet_limiter_trip_fn fn, void* user) {
    if (!limiter) return;
    bnet_mutex_lock(&limiter->lock);
    limiter->hook = fn;
    limiter->hook_user = user;
    bnet_mutex_unlock(&limiter->lock);
}

static void limiter_trip_locked(bnet_limiter_t* l, const char* reason,
                                uint64_t value, uint64_t limit) {
    if (l->tripped) return;
    l->tripped = 1;
    snprintf(l->message, sizeof(l->message), "%s (%llu > %llu)", reason,
             (unsigned long long)value, (unsigned long long)limit);
    if (l->hook) l->hook(l->hook_user, reason, value, limit);
}

int bnet_limiter_begin(bnet_limiter_t* limiter, int priority) {
    (void)priority;
    if (!limiter) return 0;
    bnet_mutex_lock(&limiter->lock);
    int rc = 0;
    if (limiter->tripped) {
        rc = BNET_ERR_LIMIT;
    } else if (limiter->max_requests && limiter->requests >= limiter->max_requests) {
        limiter_trip_locked(limiter, "request limit exceeded", limiter->requests + 1u,
                            limiter->max_requests);
        rc = BNET_ERR_LIMIT;
    } else if (limiter->max_memory && limiter->memory > limiter->max_memory) {
        limiter_trip_locked(limiter, "memory limit exceeded", limiter->memory, limiter->max_memory);
        rc = BNET_ERR_LIMIT;
    } else if (limiter->max_concurrent && limiter->concurrent >= limiter->max_concurrent) {
        snprintf(limiter->message, sizeof(limiter->message), "too many concurrent requests (%u)",
                 limiter->concurrent);
        rc = BNET_ERR_LIMIT;
    } else {
        limiter->requests++;
        limiter->concurrent++;
    }
    bnet_mutex_unlock(&limiter->lock);
    return rc;
}

void bnet_limiter_end(bnet_limiter_t* limiter, uint64_t bytes) {
    if (!limiter) return;
    bnet_mutex_lock(&limiter->lock);
    if (limiter->concurrent > 0) limiter->concurrent--;
    limiter->memory += bytes;
    if (limiter->max_memory && limiter->memory > limiter->max_memory &&
        !limiter->tripped) {
        limiter_trip_locked(limiter, "memory limit exceeded", limiter->memory, limiter->max_memory);
    }
    bnet_mutex_unlock(&limiter->lock);
}

void bnet_limiter_add_memory(bnet_limiter_t* limiter, uint64_t bytes) {
    if (!limiter) return;
    bnet_mutex_lock(&limiter->lock);
    limiter->memory += bytes;
    if (limiter->max_memory && limiter->memory > limiter->max_memory &&
        !limiter->tripped) {
        limiter_trip_locked(limiter, "memory limit exceeded", limiter->memory, limiter->max_memory);
    }
    bnet_mutex_unlock(&limiter->lock);
}

int bnet_limiter_tripped(const bnet_limiter_t* limiter) {
    if (!limiter) return 0;
    bnet_mutex_lock((bnet_mutex_t*)&limiter->lock);
    int t = limiter->tripped;
    bnet_mutex_unlock((bnet_mutex_t*)&limiter->lock);
    return t;
}

const char* bnet_limiter_message(const bnet_limiter_t* limiter) {
    if (!limiter) return "";
    return limiter->message;
}

void bnet_limiter_reset(bnet_limiter_t* limiter) {
    if (!limiter) return;
    bnet_mutex_lock(&limiter->lock);
    limiter->requests = 0;
    limiter->concurrent = 0;
    limiter->memory = 0;
    limiter->tripped = 0;
    limiter->message[0] = '\0';
    bnet_mutex_unlock(&limiter->lock);
}

void bnet_limiter_stats(const bnet_limiter_t* limiter, uint32_t* requests,
                        uint32_t* concurrent, uint64_t* memory) {
    if (!limiter) {
        if (requests) *requests = 0;
        if (concurrent) *concurrent = 0;
        if (memory) *memory = 0;
        return;
    }
    bnet_mutex_lock((bnet_mutex_t*)&limiter->lock);
    if (requests) *requests = limiter->requests;
    if (concurrent) *concurrent = limiter->concurrent;
    if (memory) *memory = limiter->memory;
    bnet_mutex_unlock((bnet_mutex_t*)&limiter->lock);
}
