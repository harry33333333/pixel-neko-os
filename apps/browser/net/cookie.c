/*
 * Neko Browse v3 CookieJar (RFC 6265bis semantics).
 *
 * - Dynamic strings; hash buckets keyed by registrable domain (PSL helper).
 * - Limits: 4000 cookies total, 180 per domain, 4096 bytes name+value.
 * - Domain/Path defaults, Expires/Max-Age (Max-Age wins), Secure/HttpOnly,
 *   SameSite Strict/Lax/None (default Lax, None requires Secure),
 *   __Secure-/__Host- prefixes, Partitioned treated as a normal cookie.
 * - Same-site computation and optional third-party blocking.
 * - Send order: longer path first, then creation time; updates keep creation.
 * - Eviction: expired first, then LRU (domain, then global).
 * - Persistence: versioned TSV "<drive>:\system\browser\cookies.txt",
 *   atomic temp+rename, debounced autosave (2 s), forced save on exit,
 *   session cookies not persisted; Live CD read-only => memory only + notice.
 * - document.cookie getter/setter (no HttpOnly, opaque origins empty) share
 *   the jar and its lock; management APIs list/view/delete sites/clear.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "cookie.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bnet_platform.h"
#include "http_date.h"
#include "policy.h"
#include "psl_min.h"

#define COOKIE_BUCKETS 257
#define COOKIE_NAME_VALUE_MAX BNET_COOKIE_MAX_NAME_VALUE
#define COOKIE_PATH_MAX 1024
#define COOKIE_ATTR_RAW_MAX 16384
#define COOKIE_AUTOSAVE_MS 2000ULL
#define COOKIE_DEFAULT_REL "system\\browser\\cookies.txt"
#define COOKIE_MAX_EPOCH 253402300799LL /* 9999-12-31T23:59:59Z */

typedef struct bnet_cookie {
    char* name;
    char* value;
    char* domain;
    char* path;
    char* bucket;
    int64_t expires;      /* valid when persistent != 0 */
    int64_t created;      /* creation sequence (send order, preserved on update) */
    int64_t last_access;  /* LRU sequence */
    uint8_t persistent;
    uint8_t secure;
    uint8_t http_only;
    uint8_t host_only;
    uint8_t partitioned;
    uint8_t same_site;    /* BNET_COOKIE_SAMESITE_* */
    struct bnet_cookie* hnext;
} bnet_cookie_t;

struct bnet_cookiejar {
    bnet_mutex_t lock;
    bnet_cookie_t* buckets[COOKIE_BUCKETS];
    size_t count;
    uint64_t next_seq;
    int block_third_party;
    int persist_enabled;
    int dirty;
    uint64_t dirty_since_ms;
    int persist_failed;
    int notice_given;
    int loading;
    int64_t (*clock_fn)(void*);
    void* clock_user;
};

static struct bnet_cookiejar g_global_jar = {
    .lock = BNET_MUTEX_INIT,
    .buckets = { NULL },
    .count = 0,
    .next_seq = 0,
    .block_third_party = 0,
    .persist_enabled = 1
};

static bnet_cookie_notice_fn g_notice_fn = NULL;
static void* g_notice_user = NULL;

void bnet_cookie_set_notice_hook(bnet_cookie_notice_fn fn, void* user) {
    g_notice_fn = fn;
    g_notice_user = user;
}

static int cookie_name_valid(const char* s) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if (*p <= 0x20 || *p == 0x7f) return 0;
        if (*p == '=' || *p == ';' || *p == ',' || *p == '\\' || *p == '"') return 0;
    }
    return 1;
}

static int cookie_value_valid(const char* s) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return 0;
    }
    return 1;
}

static char* trim_ws(char* s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
    return s;
}

static void lower_inplace(char* s) {
    for (; *s; s++) {
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
    }
}

static int domain_chars_ok(const char* s) {
    if (!s || !*s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        unsigned char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_'))
            return 0;
    }
    return 1;
}

static unsigned bucket_index(const char* s) {
    unsigned h = 2166136261u;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h % COOKIE_BUCKETS;
}

/* Bucket key = registrable domain of the cookie/request host (PSL helper),
 * falling back to the host itself for IPs/single-label/public-suffix hosts. */
static int bucket_key_for(const char* host, char* out, size_t cap) {
    if (!host || !host[0] || !out || cap == 0) return -1;
    char low[256];
    size_t n = 0;
    for (const char* p = host; *p && n + 1 < sizeof(low); p++) {
        unsigned char c = (unsigned char)*p;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        low[n++] = (char)c;
    }
    low[n] = '\0';
    while (n > 0 && low[n - 1] == '.') low[--n] = '\0';
    if (!low[0]) return -1;
    if (!bnet_psl_is_ip(low) && bnet_psl_registrable_domain(low, out, cap) == 0) return 0;
    if (strlen(low) + 1 > cap) return -1;
    memcpy(out, low, strlen(low) + 1);
    return 0;
}

static void cookie_free(bnet_cookie_t* c) {
    if (!c) return;
    free(c->name);
    free(c->value);
    free(c->domain);
    free(c->path);
    free(c->bucket);
    free(c);
}

static int64_t jar_now(bnet_cookiejar_t* jar) {
    if (jar && jar->clock_fn) return jar->clock_fn(jar->clock_user);
    return bnet_time_sec();
}

static int cookie_expired(const bnet_cookie_t* c, int64_t now) {
    return c->persistent && c->expires <= now;
}

static void jar_mark_dirty_locked(bnet_cookiejar_t* jar) {
    if (jar->loading) return;
    jar->dirty = 1;
    /* Keep the earliest unsaved timestamp so the debounce fires within 2 s
     * even while a page keeps updating cookies continuously. */
    if (jar->dirty_since_ms == 0) jar->dirty_since_ms = bnet_mono_ms();
}

static void jar_set_dirty_time_locked(bnet_cookiejar_t* jar) {
    jar_mark_dirty_locked(jar);
}

/* Unlinks *link (pointer to the chain pointer) and frees the cookie. */
static void unlink_cookie_locked(bnet_cookiejar_t* jar, bnet_cookie_t** link) {
    bnet_cookie_t* c = *link;
    if (!c) return;
    *link = c->hnext;
    cookie_free(c);
    if (jar->count > 0) jar->count--;
}

static bnet_cookie_t** find_link_locked(bnet_cookiejar_t* jar, const char* bucket,
                                        const char* name, const char* domain,
                                        const char* path) {
    unsigned bi = bucket_index(bucket);
    bnet_cookie_t** link = &jar->buckets[bi];
    while (*link) {
        bnet_cookie_t* c = *link;
        if (strcmp(c->name, name) == 0 && strcmp(c->domain, domain) == 0 &&
            strcmp(c->path, path) == 0)
            return link;
        link = &c->hnext;
    }
    return link;
}

static void jar_remove_expired_locked(bnet_cookiejar_t* jar, int64_t now) {
    for (int b = 0; b < COOKIE_BUCKETS; b++) {
        bnet_cookie_t** link = &jar->buckets[b];
        while (*link) {
            if (cookie_expired(*link, now)) unlink_cookie_locked(jar, link);
            else link = &(*link)->hnext;
        }
    }
}

static size_t bucket_count_locked(bnet_cookiejar_t* jar, const char* bucket) {
    size_t n = 0;
    for (bnet_cookie_t* c = jar->buckets[bucket_index(bucket)]; c; c = c->hnext) {
        if (strcmp(c->bucket, bucket) == 0) n++;
    }
    return n;
}

/* Removes the least-recently-used cookie in one bucket (ties: oldest created). */
static int bucket_evict_lru_locked(bnet_cookiejar_t* jar, const char* bucket) {
    int bi = (int)bucket_index(bucket);
    bnet_cookie_t** best_link = NULL;
    for (bnet_cookie_t** link = &jar->buckets[bi]; *link; link = &(*link)->hnext) {
        bnet_cookie_t* c = *link;
        if (strcmp(c->bucket, bucket) != 0) continue;
        if (!best_link || c->last_access < (*best_link)->last_access ||
            (c->last_access == (*best_link)->last_access &&
             c->created < (*best_link)->created)) {
            best_link = link;
        }
    }
    if (!best_link) return 0;
    unlink_cookie_locked(jar, best_link);
    return 1;
}

/* Removes the least-recently-used cookie across the whole jar. */
static int jar_evict_global_lru_locked(bnet_cookiejar_t* jar) {
    bnet_cookie_t** best_link = NULL;
    for (int b = 0; b < COOKIE_BUCKETS; b++) {
        for (bnet_cookie_t** link = &jar->buckets[b]; *link; link = &(*link)->hnext) {
            bnet_cookie_t* c = *link;
            if (!best_link || c->last_access < (*best_link)->last_access ||
                (c->last_access == (*best_link)->last_access &&
                 c->created < (*best_link)->created)) {
                best_link = link;
            }
        }
    }
    if (!best_link) return 0;
    unlink_cookie_locked(jar, best_link);
    return 1;
}

static void jar_enforce_before_insert_locked(bnet_cookiejar_t* jar, int64_t now,
                                             const char* bucket) {
    jar_remove_expired_locked(jar, now);
    while (bucket_count_locked(jar, bucket) >= BNET_COOKIE_MAX_PER_DOMAIN) {
        if (!bucket_evict_lru_locked(jar, bucket)) break;
    }
    while (jar->count >= BNET_COOKIE_MAX_TOTAL) {
        if (!jar_evict_global_lru_locked(jar)) break;
    }
}

/* Inserts a fully-owned cookie (strings already allocated). */
static int jar_insert_owned_locked(bnet_cookiejar_t* jar, bnet_cookie_t* c,
                                   int64_t created, int64_t last_access,
                                   int preserve_ids) {
    bnet_cookie_t** link = find_link_locked(jar, c->bucket, c->name, c->domain, c->path);
    if (*link) {
        bnet_cookie_t* old = *link;
        int64_t old_created = old->created;
        if (!preserve_ids) old_created = old->created;
        /* Replace in place, preserving creation time. */
        free(old->name); free(old->value); free(old->domain); free(old->path); free(old->bucket);
        bnet_cookie_t* next = old->hnext;
        *old = *c;
        old->hnext = next;
        old->created = preserve_ids ? created : old_created;
        old->last_access = preserve_ids ? last_access : (int64_t)++jar->next_seq;
        free(c);
        return 0;
    }
    int64_t now = jar_now(jar);
    jar_enforce_before_insert_locked(jar, now, c->bucket);
    if (!preserve_ids) {
        c->created = ++jar->next_seq;
        c->last_access = c->created;
    } else {
        c->created = created;
        c->last_access = last_access;
        if ((uint64_t)created > jar->next_seq) jar->next_seq = (uint64_t)created;
        if ((uint64_t)last_access > jar->next_seq) jar->next_seq = (uint64_t)last_access;
    }
    unsigned bi = bucket_index(c->bucket);
    c->hnext = jar->buckets[bi];
    jar->buckets[bi] = c;
    jar->count++;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Set-Cookie parsing                                                         */
/* ------------------------------------------------------------------------- */

/* RFC 6265 default-path algorithm (uri-path without query). */
static void default_cookie_path(const char* uri_path, char* out, size_t cap) {
    if (!uri_path || uri_path[0] != '/') {
        snprintf(out, cap, "/");
        return;
    }
    size_t plen = 0;
    while (uri_path[plen] && uri_path[plen] != '?' && uri_path[plen] != '#') plen++;
    /* Right-most '/' in the path portion. */
    size_t slash = 0;
    int slash_count = 0;
    for (size_t i = 0; i < plen; i++) {
        if (uri_path[i] == '/') { slash = i; slash_count++; }
    }
    if (slash_count <= 1 || slash == 0) {
        snprintf(out, cap, "/");
        return;
    }
    if (slash >= cap) slash = cap - 1;
    memcpy(out, uri_path, slash);
    out[slash] = '\0';
}

static int parse_max_age(const char* s, int64_t* out) {
    if (!s || !*s) return 0;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    if (!*s) return 0;
    int64_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        if (v < 1000000000000LL) v = v * 10 + (*s - '0');
    }
    *out = neg ? -v : v;
    return 1;
}

static int parse_same_site(const char* v) {
    if (!v) return BNET_COOKIE_SAMESITE_LAX;
    if (strcasecmp(v, "strict") == 0) return BNET_COOKIE_SAMESITE_STRICT;
    if (strcasecmp(v, "none") == 0) return BNET_COOKIE_SAMESITE_NONE;
    return BNET_COOKIE_SAMESITE_LAX;
}

int bnet_cookie_store_ex(bnet_cookiejar_t* jar, const char* url, const char* set_cookie,
                         int from_js) {
    if (!jar || !url || !set_cookie) return BNET_ERR_INVALID;
    bnet_url_t u;
    if (bnet_url_parse(url, &u) != BNET_OK) return BNET_ERR_INVALID;
    if (strlen(set_cookie) > COOKIE_ATTR_RAW_MAX) return BNET_ERR_INVALID;
    char* buf = strdup(set_cookie);
    if (!buf) return BNET_ERR_NOMEM;

    char* attr = NULL;
    char* semi = strchr(buf, ';');
    if (semi) { *semi = '\0'; attr = semi + 1; }
    char* eq = strchr(buf, '=');
    if (!eq) { free(buf); return BNET_ERR_INVALID; }
    *eq = '\0';
    char* name = trim_ws(buf);
    char* value = trim_ws(eq + 1);
    size_t nl = strlen(name), vl = strlen(value);
    if (nl + vl > COOKIE_NAME_VALUE_MAX || (nl == 0 && vl == 0) ||
        !cookie_name_valid(name) || !cookie_value_valid(value) ||
        !cookie_value_valid(name)) {
        free(buf);
        return BNET_ERR_INVALID;
    }

    char domain[256];
    char path[COOKIE_PATH_MAX];
    snprintf(domain, sizeof(domain), "%s", u.host);
    int host_only = 1;
    default_cookie_path(u.path, path, sizeof(path));
    int secure = 0, http_only = 0, partitioned = 0;
    int same_site = BNET_COOKIE_SAMESITE_LAX;
    int have_expires = 0, max_age_set = 0;
    int64_t expires_val = 0, max_age_val = 0;

    char* a = attr;
    while (a && *a) {
        char* next = strchr(a, ';');
        if (next) *next = '\0';
        char* seg = trim_ws(a);
        if (*seg) {
            char* aeq = strchr(seg, '=');
            char* aval = NULL;
            if (aeq) { *aeq = '\0'; aval = trim_ws(aeq + 1); }
            char* aname = trim_ws(seg);
            if (strcasecmp(aname, "domain") == 0 && aval) {
                while (*aval == '.') aval++;
                if (*aval) {
                    size_t al = strlen(aval);
                    /* Trailing dot: ignore the attribute (host-only remains). */
                    if (aval[al - 1] != '.') {
                        char d[256];
                        snprintf(d, sizeof(d), "%s", aval);
                        lower_inplace(d);
                        if (!domain_chars_ok(d) || !bnet_psl_domain_matches(u.host, d)) {
                            free(buf);
                            return BNET_ERR_INVALID;
                        }
                        if (bnet_psl_is_public_suffix(d)) {
                            /* Domain attribute is a public suffix. */
                            if (strcmp(d, u.host) == 0) {
                                /* Host itself is a public suffix: host-only. */
                                host_only = 1;
                                snprintf(domain, sizeof(domain), "%s", u.host);
                            } else {
                                free(buf);
                                return BNET_ERR_INVALID;
                            }
                        } else {
                            snprintf(domain, sizeof(domain), "%s", d);
                            host_only = 0;
                        }
                    }
                }
            } else if (strcasecmp(aname, "path") == 0) {
                if (aval && aval[0] == '/' && strlen(aval) < COOKIE_PATH_MAX) {
                    snprintf(path, sizeof(path), "%s", aval);
                }
            } else if (strcasecmp(aname, "expires") == 0 && aval) {
                int64_t t = 0;
                if (bnet_http_date_parse(aval, &t)) {
                    have_expires = 1;
                    expires_val = t;
                }
            } else if (strcasecmp(aname, "max-age") == 0 && aval) {
                int64_t v = 0;
                if (parse_max_age(aval, &v)) {
                    max_age_set = 1;
                    max_age_val = v;
                }
            } else if (strcasecmp(aname, "secure") == 0) {
                secure = 1;
            } else if (strcasecmp(aname, "httponly") == 0) {
                http_only = 1;
            } else if (strcasecmp(aname, "samesite") == 0) {
                same_site = parse_same_site(aval);
            } else if (strcasecmp(aname, "partitioned") == 0) {
                partitioned = 1;
            }
        }
        a = next ? next + 1 : NULL;
    }

    if (from_js && http_only) { free(buf); return BNET_ERR_INVALID; }
    if (strncmp(name, "__Secure-", 9) == 0) {
        if (!secure || !u.https) { free(buf); return BNET_ERR_INVALID; }
    }
    if (strncmp(name, "__Host-", 7) == 0) {
        if (!secure || !u.https || !host_only || strcmp(path, "/") != 0) {
            free(buf);
            return BNET_ERR_INVALID;
        }
    }
    if (same_site == BNET_COOKIE_SAMESITE_NONE && !secure) {
        free(buf);
        return BNET_ERR_INVALID;
    }

    int64_t now = jar_now(jar);
    int persistent = 0;
    int64_t expires = 0;
    if (max_age_set) {
        persistent = 1;
        if (max_age_val <= 0) {
            expires = now;
        } else {
            if (max_age_val > COOKIE_MAX_EPOCH - now) expires = COOKIE_MAX_EPOCH;
            else expires = now + max_age_val;
        }
    } else if (have_expires) {
        persistent = 1;
        expires = expires_val;
        if (expires > COOKIE_MAX_EPOCH) expires = COOKIE_MAX_EPOCH;
    }

    bnet_cookie_t* nc = (bnet_cookie_t*)calloc(1, sizeof(*nc));
    if (!nc) { free(buf); return BNET_ERR_NOMEM; }
    nc->name = strdup(name);
    nc->value = strdup(value);
    nc->domain = strdup(domain);
    nc->path = strdup(path);
    nc->bucket = (char*)malloc(256);
    if (!nc->name || !nc->value || !nc->domain || !nc->path || !nc->bucket ||
        bucket_key_for(domain, nc->bucket, 256) != 0) {
        cookie_free(nc);
        free(buf);
        return BNET_ERR_NOMEM;
    }
    nc->persistent = (uint8_t)persistent;
    nc->expires = expires;
    nc->secure = (uint8_t)secure;
    nc->http_only = (uint8_t)http_only;
    nc->host_only = (uint8_t)host_only;
    nc->partitioned = (uint8_t)partitioned;
    nc->same_site = (uint8_t)same_site;
    free(buf);

    bnet_mutex_lock(&jar->lock);
    if (persistent && expires <= now) {
        bnet_cookie_t** link = find_link_locked(jar, nc->bucket, nc->name, nc->domain, nc->path);
        if (*link) {
            unlink_cookie_locked(jar, link);
            jar_mark_dirty_locked(jar);
        }
        bnet_mutex_unlock(&jar->lock);
        cookie_free(nc);
        return 0;
    }
    bnet_cookie_t** existing = find_link_locked(jar, nc->bucket, nc->name, nc->domain, nc->path);
    if (*existing) {
        /* Update: keep original creation time, refresh last_access. */
        jar_insert_owned_locked(jar, nc, 0, 0, 0);
        jar_mark_dirty_locked(jar);
        bnet_mutex_unlock(&jar->lock);
        return 0;
    }
    jar_insert_owned_locked(jar, nc, 0, 0, 0);
    jar_set_dirty_time_locked(jar);
    bnet_mutex_unlock(&jar->lock);
    return 0;
}

int bnet_cookie_store_header(bnet_cookiejar_t* jar, const char* url, const char* set_cookie) {
    return bnet_cookie_store_ex(jar, url, set_cookie, 0);
}

/* ------------------------------------------------------------------------- */
/* Cookie header building / SameSite                                         */
/* ------------------------------------------------------------------------- */

static int path_matches(const char* req_path, const char* cookie_path) {
    size_t rl = strlen(req_path), cl = strlen(cookie_path);
    if (cl == 0) return 1;
    if (rl < cl) return 0;
    if (strncmp(req_path, cookie_path, cl) != 0) return 0;
    if (rl == cl) return 1;
    if (cookie_path[cl - 1] == '/') return 1;
    if (req_path[cl] == '/') return 1;
    return 0;
}

/* Same-site serialisation for an already parsed URL. */
static int site_for_parsed_url(const bnet_url_t* u, char* out, size_t cap);

static int cmp_cookie_send(const void* pa, const void* pb) {
    const bnet_cookie_t* a = *(const bnet_cookie_t* const*)pa;
    const bnet_cookie_t* b = *(const bnet_cookie_t* const*)pb;
    size_t al = strlen(a->path), bl = strlen(b->path);
    if (al != bl) return al > bl ? -1 : 1; /* longer path first */
    if (a->created != b->created) return a->created < b->created ? -1 : 1;
    return strcmp(a->name, b->name);
}

/* Collects cookies matching url and policy into a malloc'd list (jar lock held). */
static int collect_cookies_locked(bnet_cookiejar_t* jar, const bnet_url_t* u,
                                  const bnet_cookie_ctx_t* ctx, int for_js,
                                  bnet_cookie_t*** out_list, size_t* out_count) {
    *out_list = NULL;
    *out_count = 0;
    int64_t now = jar_now(jar);
    char bucket[256];
    if (bucket_key_for(u->host, bucket, sizeof(bucket)) != 0) return -1;

    char req_path[BNET_MAX_URL];
    snprintf(req_path, sizeof(req_path), "%s", u->path);
    char* q = strchr(req_path, '?');
    if (q) *q = '\0';
    if (req_path[0] != '/') {
        /* u.path always starts with '/' for parsed URLs. */
        snprintf(req_path, sizeof(req_path), "/");
    }

    char top_site[300];
    int have_top_site = 0;
    int same_site = 1;
    int third_party = 0;
    if (!for_js && ctx && ctx->top_level_url && ctx->top_level_url[0]) {
        if (bnet_site_for_url(ctx->top_level_url, top_site, sizeof(top_site)) == BNET_OK) {
            char target_site[300];
            if (site_for_parsed_url(u, target_site, sizeof(target_site)) == BNET_OK) {
                have_top_site = 1;
                same_site = bnet_sites_equal(top_site, target_site);
                third_party = !same_site;
            }
        }
    }
    int block_third_party = jar->block_third_party && third_party && ctx &&
                            !ctx->is_navigation && !for_js;

    size_t cap = 0, count = 0;
    bnet_cookie_t** list = NULL;
    for (bnet_cookie_t* c = jar->buckets[bucket_index(bucket)]; c; c = c->hnext) {
        if (strcmp(c->bucket, bucket) != 0) continue;
        if (cookie_expired(c, now)) continue;
        if (c->host_only) {
            if (strcmp(u->host, c->domain) != 0) continue;
        } else if (!bnet_psl_domain_matches(u->host, c->domain)) {
            continue;
        }
        if (!path_matches(req_path, c->path)) continue;
        if (c->secure && !u->https) continue;
        if (for_js && c->http_only) continue;
        if (for_js && ctx && ctx->omit_credentials) continue;
        if (!for_js && ctx) {
            if (ctx->omit_credentials) continue;
            if (block_third_party) continue;
            if (have_top_site) {
                if (c->same_site == BNET_COOKIE_SAMESITE_STRICT) {
                    if (!same_site) continue;
                } else if (c->same_site == BNET_COOKIE_SAMESITE_LAX) {
                    if (!same_site) {
                        int lax_nav = ctx->is_navigation && !ctx->is_form_post;
                        if (!lax_nav) continue;
                    }
                }
                /* SameSite=None: requires Secure (enforced at store time) and
                 * is allowed cross-site unless third-party blocking removed it. */
            }
        }
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 8;
            bnet_cookie_t** nl = (bnet_cookie_t**)realloc(list, ncap * sizeof(*nl));
            if (!nl) { free(list); return -1; }
            list = nl;
            cap = ncap;
        }
        list[count++] = c;
    }
    if (count > 1) qsort(list, count, sizeof(*list), cmp_cookie_send);
    *out_list = list;
    *out_count = count;
    return 0;
}

static int site_for_parsed_url(const bnet_url_t* u, char* out, size_t cap) {
    char reg[256];
    const char* host = u->host;
    if (!bnet_psl_is_ip(u->host)) {
        if (bnet_psl_registrable_domain(u->host, reg, sizeof(reg)) == 0) host = reg;
    }
    int n = snprintf(out, cap, "%s://%s", u->scheme, host);
    return (n > 0 && (size_t)n < cap) ? BNET_OK : BNET_ERR_INVALID;
}

static int build_cookie_header_locked(bnet_cookiejar_t* jar, const bnet_url_t* u,
                                      const bnet_cookie_ctx_t* ctx, int for_js,
                                      char** out_alloc) {
    *out_alloc = NULL;
    bnet_cookie_t** list = NULL;
    size_t count = 0;
    if (collect_cookies_locked(jar, u, ctx, for_js, &list, &count) != 0) return -1;
    if (count == 0) { free(list); return 0; }
    size_t total = 1;
    for (size_t i = 0; i < count; i++) {
        total += strlen(list[i]->name) + 1 + strlen(list[i]->value);
        if (i) total += 2;
    }
    char* out = (char*)malloc(total);
    if (!out) { free(list); return -1; }
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        bnet_cookie_t* c = list[i];
        if (i) { out[used++] = ';'; out[used++] = ' '; }
        size_t nl = strlen(c->name), vl = strlen(c->value);
        memcpy(out + used, c->name, nl); used += nl;
        out[used++] = '=';
        memcpy(out + used, c->value, vl); used += vl;
        if (!for_js || 1) c->last_access = ++jar->next_seq;
    }
    out[used] = '\0';
    free(list);
    *out_alloc = out;
    return (int)used;
}

int bnet_cookie_build_header_alloc(bnet_cookiejar_t* jar, const char* url,
                                   const bnet_cookie_ctx_t* ctx, char** out) {
    if (!out) return BNET_ERR_INVALID;
    *out = NULL;
    if (!jar || !url) return 0;
    bnet_url_t u;
    if (bnet_url_parse(url, &u) != BNET_OK) return 0;
    char* built = NULL;
    bnet_mutex_lock(&jar->lock);
    int rc = build_cookie_header_locked(jar, &u, ctx, 0, &built);
    bnet_mutex_unlock(&jar->lock);
    if (rc < 0) return BNET_ERR_NOMEM;
    *out = built;
    return built ? (int)strlen(built) : 0;
}

int bnet_cookie_build_header_ctx(bnet_cookiejar_t* jar, const char* url,
                                 const bnet_cookie_ctx_t* ctx,
                                 char* out, size_t out_cap) {
    if (!out || out_cap == 0) return -1;
    out[0] = '\0';
    char* built = NULL;
    int rc = bnet_cookie_build_header_alloc(jar, url, ctx, &built);
    if (rc < 0) return -1;
    if (!built) return 0;
    size_t len = strlen(built);
    if (len >= out_cap) {
        /* Truncate at a cookie boundary. */
        size_t cut = out_cap - 1;
        while (cut > 0 && built[cut] != ';' && built[cut] != ' ') cut--;
        if (cut > 0 && built[cut] == ';') cut--;
        if (cut > 0 && built[cut] == ' ') cut--;
        memcpy(out, built, cut);
        out[cut] = '\0';
        rc = (int)cut;
    } else {
        memcpy(out, built, len + 1);
        rc = (int)len;
    }
    free(built);
    return rc;
}

int bnet_cookie_build_header(bnet_cookiejar_t* jar, const char* url, char* out, size_t out_cap) {
    return bnet_cookie_build_header_ctx(jar, url, NULL, out, out_cap);
}

/* ------------------------------------------------------------------------- */
/* document.cookie                                                            */
/* ------------------------------------------------------------------------- */

int bnet_cookie_js_get_alloc(bnet_cookiejar_t* jar, const char* url, char** out) {
    if (!out) return BNET_ERR_INVALID;
    *out = NULL;
    if (!jar || !url) return 0;
    bnet_url_t u;
    if (bnet_url_parse(url, &u) != BNET_OK) return 0; /* opaque origin: empty */
    bnet_cookie_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    char* built = NULL;
    bnet_mutex_lock(&jar->lock);
    int rc = build_cookie_header_locked(jar, &u, &ctx, 1, &built);
    bnet_mutex_unlock(&jar->lock);
    if (rc < 0) return BNET_ERR_NOMEM;
    *out = built;
    return built ? (int)strlen(built) : 0;
}

int bnet_cookie_js_get(bnet_cookiejar_t* jar, const char* url, char* out, size_t out_cap) {
    if (!out || out_cap == 0) return -1;
    out[0] = '\0';
    char* built = NULL;
    int rc = bnet_cookie_js_get_alloc(jar, url, &built);
    if (rc < 0) return -1;
    if (!built) return 0;
    size_t len = strlen(built);
    if (len >= out_cap) {
        len = out_cap - 1;
        while (len > 0 && built[len] != ';' && built[len] != ' ') len--;
        if (len > 0 && built[len] == ';') len--;
        if (len > 0 && built[len] == ' ') len--;
    }
    memcpy(out, built, len);
    out[len] = '\0';
    free(built);
    return (int)len;
}

int bnet_cookie_js_set(bnet_cookiejar_t* jar, const char* url, const char* cookie) {
    return bnet_cookie_store_ex(jar, url, cookie, 1);
}

int bnet_cookies_js_get(const char* url, char* out, size_t out_cap) {
    return bnet_cookie_js_get(&g_global_jar, url, out, out_cap);
}

int bnet_cookies_js_set(const char* url, const char* cookie) {
    return bnet_cookie_js_set(&g_global_jar, url, cookie);
}

/* ------------------------------------------------------------------------- */
/* Jar lifecycle / policy / clock                                             */
/* ------------------------------------------------------------------------- */

bnet_cookiejar_t* bnet_cookie_jar_new(void) {
    bnet_cookiejar_t* jar = (bnet_cookiejar_t*)calloc(1, sizeof(*jar));
    if (!jar) return NULL;
    bnet_mutex_init(&jar->lock);
    jar->persist_enabled = 1;
    return jar;
}

static void jar_clear_locked(bnet_cookiejar_t* jar) {
    for (int b = 0; b < COOKIE_BUCKETS; b++) {
        bnet_cookie_t* c = jar->buckets[b];
        while (c) {
            bnet_cookie_t* next = c->hnext;
            cookie_free(c);
            c = next;
        }
        jar->buckets[b] = NULL;
    }
    jar->count = 0;
}

void bnet_cookie_jar_free(bnet_cookiejar_t* jar) {
    if (!jar || jar == &g_global_jar) return;
    bnet_mutex_lock(&jar->lock);
    jar_clear_locked(jar);
    bnet_mutex_unlock(&jar->lock);
    bnet_mutex_destroy(&jar->lock);
    free(jar);
}

void bnet_cookie_jar_clear(bnet_cookiejar_t* jar) {
    if (!jar) return;
    bnet_mutex_lock(&jar->lock);
    jar_clear_locked(jar);
    jar_set_dirty_time_locked(jar);
    bnet_mutex_unlock(&jar->lock);
}

void bnet_cookie_clear_all(bnet_cookiejar_t* jar) { bnet_cookie_jar_clear(jar); }

bnet_cookiejar_t* bnet_cookie_global(void) { return &g_global_jar; }

size_t bnet_cookie_count(bnet_cookiejar_t* jar) {
    if (!jar) return 0;
    bnet_mutex_lock(&jar->lock);
    jar_remove_expired_locked(jar, jar_now(jar));
    size_t n = jar->count;
    bnet_mutex_unlock(&jar->lock);
    return n;
}

void bnet_cookie_set_third_party_block(bnet_cookiejar_t* jar, int block) {
    if (!jar) return;
    bnet_mutex_lock(&jar->lock);
    jar->block_third_party = block ? 1 : 0;
    bnet_mutex_unlock(&jar->lock);
}

int bnet_cookie_get_third_party_block(bnet_cookiejar_t* jar) {
    if (!jar) return 0;
    bnet_mutex_lock(&jar->lock);
    int v = jar->block_third_party;
    bnet_mutex_unlock(&jar->lock);
    return v;
}

void bnet_cookie_set_clock(bnet_cookiejar_t* jar, int64_t (*now_fn)(void*), void* user) {
    if (!jar) return;
    bnet_mutex_lock(&jar->lock);
    jar->clock_fn = now_fn;
    jar->clock_user = user;
    bnet_mutex_unlock(&jar->lock);
}

/* ------------------------------------------------------------------------- */
/* Management APIs                                                            */
/* ------------------------------------------------------------------------- */

int bnet_cookie_list(bnet_cookiejar_t* jar, const char* site_filter,
                     bnet_cookie_info_t** out_list, size_t* out_count) {
    if (!out_list || !out_count) return -1;
    *out_list = NULL;
    *out_count = 0;
    if (!jar) return -1;
    int64_t now = jar_now(jar);
    bnet_mutex_lock(&jar->lock);
    size_t n = 0;
    for (int b = 0; b < COOKIE_BUCKETS; b++) {
        for (bnet_cookie_t* c = jar->buckets[b]; c; c = c->hnext) {
            if (cookie_expired(c, now)) continue;
            if (site_filter && site_filter[0] && !bnet_psl_domain_matches(c->domain, site_filter))
                continue;
            n++;
        }
    }
    if (n == 0) {
        bnet_mutex_unlock(&jar->lock);
        return 0;
    }
    bnet_cookie_info_t* list = (bnet_cookie_info_t*)calloc(n, sizeof(*list));
    if (!list) {
        bnet_mutex_unlock(&jar->lock);
        return -1;
    }
    size_t k = 0;
    for (int b = 0; b < COOKIE_BUCKETS; b++) {
        for (bnet_cookie_t* c = jar->buckets[b]; c; c = c->hnext) {
            if (cookie_expired(c, now)) continue;
            if (site_filter && site_filter[0] && !bnet_psl_domain_matches(c->domain, site_filter))
                continue;
            list[k].name = strdup(c->name);
            list[k].value = strdup(c->value);
            list[k].domain = strdup(c->domain);
            list[k].path = strdup(c->path);
            if (!list[k].name || !list[k].value || !list[k].domain || !list[k].path) {
                /* Roll back partial allocation cleanly. */
                free(list[k].name); free(list[k].value); free(list[k].domain); free(list[k].path);
                for (size_t j = 0; j < k; j++) {
                    free(list[j].name); free(list[j].value); free(list[j].domain); free(list[j].path);
                }
                free(list);
                bnet_mutex_unlock(&jar->lock);
                return -1;
            }
            list[k].expires = c->persistent ? c->expires : 0;
            list[k].created = c->created;
            list[k].last_access = c->last_access;
            list[k].same_site = c->same_site;
            list[k].secure = c->secure;
            list[k].http_only = c->http_only;
            list[k].host_only = c->host_only;
            list[k].partitioned = c->partitioned;
            k++;
        }
    }
    bnet_mutex_unlock(&jar->lock);
    *out_list = list;
    *out_count = k;
    return 0;
}

void bnet_cookie_list_free(bnet_cookie_info_t* list, size_t count) {
    if (!list) return;
    for (size_t i = 0; i < count; i++) {
        free(list[i].name);
        free(list[i].value);
        free(list[i].domain);
        free(list[i].path);
    }
    free(list);
}

int bnet_cookie_site_list(bnet_cookiejar_t* jar, bnet_cookie_site_info_t** out_list,
                          size_t* out_count) {
    if (!out_list || !out_count) return -1;
    *out_list = NULL;
    *out_count = 0;
    if (!jar) return -1;
    int64_t now = jar_now(jar);
    bnet_mutex_lock(&jar->lock);
    bnet_cookie_site_info_t* list = (bnet_cookie_site_info_t*)calloc(COOKIE_BUCKETS, sizeof(*list));
    if (!list) {
        bnet_mutex_unlock(&jar->lock);
        return -1;
    }
    size_t n = 0;
    for (int b = 0; b < COOKIE_BUCKETS; b++) {
        int found = 0;
        for (bnet_cookie_t* c = jar->buckets[b]; c; c = c->hnext) {
            if (cookie_expired(c, now)) continue;
            if (!found) {
                snprintf(list[n].site, sizeof(list[n].site), "%s", c->bucket);
                list[n].cookie_count = 0;
                list[n].bytes = 0;
                list[n].last_access = 0;
                found = 1;
            }
            list[n].cookie_count++;
            list[n].bytes += strlen(c->name) + strlen(c->value);
            if (c->last_access > list[n].last_access) list[n].last_access = c->last_access;
        }
        if (found) n++;
    }
    bnet_mutex_unlock(&jar->lock);
    if (n == 0) { free(list); return 0; }
    bnet_cookie_site_info_t* shrunk = (bnet_cookie_site_info_t*)realloc(list, n * sizeof(*list));
    *out_list = shrunk ? shrunk : list;
    *out_count = n;
    return 0;
}

void bnet_cookie_site_list_free(bnet_cookie_site_info_t* list) { free(list); }

int bnet_cookie_delete_site(bnet_cookiejar_t* jar, const char* site) {
    if (!jar || !site) return -1;
    int removed = 0;
    bnet_mutex_lock(&jar->lock);
    for (int b = 0; b < COOKIE_BUCKETS; b++) {
        bnet_cookie_t** link = &jar->buckets[b];
        while (*link) {
            bnet_cookie_t* c = *link;
            if (bnet_psl_domain_matches(c->domain, site)) {
                unlink_cookie_locked(jar, link);
                removed++;
            } else {
                link = &(*link)->hnext;
            }
        }
    }
    if (removed) jar_mark_dirty_locked(jar);
    bnet_mutex_unlock(&jar->lock);
    return removed;
}

int bnet_cookie_delete_one(bnet_cookiejar_t* jar, const char* name,
                           const char* domain, const char* path) {
    if (!jar || !name || !domain || !path) return -1;
    char bucket[256];
    if (bucket_key_for(domain, bucket, sizeof(bucket)) != 0) return 0;
    bnet_mutex_lock(&jar->lock);
    bnet_cookie_t** link = find_link_locked(jar, bucket, name, domain, path);
    int removed = 0;
    if (*link) {
        unlink_cookie_locked(jar, link);
        jar_mark_dirty_locked(jar);
        removed = 1;
    }
    bnet_mutex_unlock(&jar->lock);
    return removed;
}

int bnet_cookie_delete_domain(bnet_cookiejar_t* jar, const char* domain,
                              int include_subdomains) {
    if (!jar || !domain) return -1;
    int removed = 0;
    bnet_mutex_lock(&jar->lock);
    for (int b = 0; b < COOKIE_BUCKETS; b++) {
        bnet_cookie_t** link = &jar->buckets[b];
        while (*link) {
            bnet_cookie_t* c = *link;
            int match = include_subdomains ? bnet_psl_domain_matches(c->domain, domain)
                                           : strcmp(c->domain, domain) == 0;
            if (match) {
                unlink_cookie_locked(jar, link);
                removed++;
            } else {
                link = &(*link)->hnext;
            }
        }
    }
    if (removed) jar_mark_dirty_locked(jar);
    bnet_mutex_unlock(&jar->lock);
    return removed;
}

/* ------------------------------------------------------------------------- */
/* Persistence                                                                */
/* ------------------------------------------------------------------------- */

int bnet_cookie_default_path(char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    return bnet_fs_system_path(COOKIE_DEFAULT_REL, out, cap) == 0 ? 0 : -1;
}

/* Percent-encodes '%' TAB LF CR for TSV safety. Returns malloc'd string. */
static char* tsv_encode(const char* s) {
    size_t len = strlen(s);
    char* out = (char*)malloc(len * 3 + 1);
    if (!out) return NULL;
    size_t o = 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if (*p == '%' || *p == '\t' || *p == '\n' || *p == '\r') {
            static const char hex[] = "0123456789ABCDEF";
            out[o++] = '%';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 15];
        } else {
            out[o++] = (char)*p;
        }
    }
    out[o] = '\0';
    return out;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static char* tsv_decode(const char* s) {
    size_t len = strlen(s);
    char* out = (char*)malloc(len + 1);
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '%' && i + 2 < len) {
            int hi = hexval(s[i + 1]), lo = hexval(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out[o++] = (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        out[o++] = s[i];
    }
    out[o] = '\0';
    return out;
}

static void cookie_notice(const char* msg) {
    if (g_notice_fn) g_notice_fn(g_notice_user, msg);
}

static int cookie_save_to_path(bnet_cookiejar_t* jar, const char* path, int explicit_path) {
    if (!jar) return -1;
    if (!explicit_path && bnet_fs_is_readonly()) {
        bnet_mutex_lock(&jar->lock);
        jar->persist_failed = 1;
        jar->dirty = 0;
        int notify = !jar->notice_given;
        jar->notice_given = 1;
        bnet_mutex_unlock(&jar->lock);
        if (notify)
            cookie_notice("Live CD is read-only: cookies are kept in memory only for this session.");
        return -1;
    }
    size_t cap = 8192, len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) return -1;
    const char* header = "# NekoBrowse cookies v2\n";
    size_t hl = strlen(header);
    memcpy(buf, header, hl);
    len = hl;
    int64_t now = jar_now(jar);
    bnet_mutex_lock(&jar->lock);
    jar_remove_expired_locked(jar, now);
    int rc = 0;
    for (int b = 0; b < COOKIE_BUCKETS && rc == 0; b++) {
        for (bnet_cookie_t* c = jar->buckets[b]; c && rc == 0; c = c->hnext) {
            if (!c->persistent) continue; /* session cookies are not persisted */
            char* e_name = tsv_encode(c->name);
            char* e_value = tsv_encode(c->value);
            char* e_domain = tsv_encode(c->domain);
            char* e_path = tsv_encode(c->path);
            if (!e_name || !e_value || !e_domain || !e_path) {
                free(e_name); free(e_value); free(e_domain); free(e_path);
                rc = -1;
                break;
            }
            size_t need = strlen(e_name) + strlen(e_value) + strlen(e_domain) +
                          strlen(e_path) + 160;
            if (len + need + 1 > cap) {
                size_t ncap = cap * 2;
                while (ncap < len + need + 1) ncap *= 2;
                if (ncap > 32u * 1024u * 1024u) {
                    free(e_name); free(e_value); free(e_domain); free(e_path);
                    rc = -1;
                    break;
                }
                char* nb = (char*)realloc(buf, ncap);
                if (!nb) {
                    free(e_name); free(e_value); free(e_domain); free(e_path);
                    rc = -1;
                    break;
                }
                buf = nb;
                cap = ncap;
            }
            int n = snprintf(buf + len, cap - len,
                             "%s\t%d\t%s\t%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%s\t%s\n",
                             e_domain, c->host_only, e_path, c->secure, c->http_only,
                             c->same_site, c->partitioned,
                             (long long)(c->persistent ? c->expires : 0),
                             (long long)c->created, (long long)c->last_access,
                             e_name, e_value);
            free(e_name); free(e_value); free(e_domain); free(e_path);
            if (n <= 0 || (size_t)n >= cap - len) { rc = -1; break; }
            len += (size_t)n;
        }
    }
    bnet_mutex_unlock(&jar->lock);
    int wr = rc == 0 ? bnet_fs_write_atomic(path, buf, len) : -1;
    free(buf);
    bnet_mutex_lock(&jar->lock);
    if (wr == 0) {
        jar->dirty = 0;
        jar->dirty_since_ms = 0;
        jar->persist_failed = 0;
    } else {
        jar->persist_failed = 1;
        int notify = !jar->notice_given;
        jar->notice_given = 1;
        bnet_mutex_unlock(&jar->lock);
        if (notify && !explicit_path)
            cookie_notice("Cookie persistence is unavailable: cookies are kept in memory only.");
        return -1;
    }
    bnet_mutex_unlock(&jar->lock);
    return 0;
}

static int cookie_load_from_path(bnet_cookiejar_t* jar, const char* path) {
    if (!jar || !path) return -1;
    void* raw = NULL;
    size_t len = 0;
    if (bnet_fs_read(path, &raw, &len, 8u * 1024u * 1024u) != 0) return -1;
    char* text = (char*)raw;
    size_t pos = 0;
    int saw_header = 0;
    int64_t now = jar_now(jar);
    bnet_mutex_lock(&jar->lock);
    jar->loading = 1;
    while (pos < len) {
        char* line = text + pos;
        char* nl = (char*)memchr(line, '\n', len - pos);
        if (nl) { *nl = '\0'; pos = (size_t)(nl - text) + 1; }
        else pos = len;
        size_t ll = strlen(line);
        while (ll > 0 && line[ll - 1] == '\r') line[--ll] = '\0';
        if (line[0] == '\0') continue;
        if (line[0] == '#') {
            if (strncmp(line, "# NekoBrowse cookies v2", 23) == 0) {
                saw_header = 1;
            } else if (!saw_header) {
                /* Unsupported/old file: ignore it entirely. */
                jar->loading = 0;
                bnet_mutex_unlock(&jar->lock);
                free(raw);
                return -1;
            }
            continue;
        }
        if (!saw_header) continue;
        char* fields[12];
        int nf = 0;
        char* p = line;
        while (nf < 12) {
            fields[nf++] = p;
            char* tab = strchr(p, '\t');
            if (!tab) { if (nf < 12) { nf = 0; break; } break; }
            *tab = '\0';
            p = tab + 1;
        }
        if (nf != 12) continue;
        char* name = tsv_decode(fields[10]);
        char* value = tsv_decode(fields[11]);
        char* domain = tsv_decode(fields[0]);
        char* pth = tsv_decode(fields[2]);
        if (!name || !value || !domain || !pth) {
            free(name); free(value); free(domain); free(pth);
            continue;
        }
        int host_only = atoi(fields[1]) != 0;
        int secure = atoi(fields[3]) != 0;
        int http_only = atoi(fields[4]) != 0;
        int same_site = atoi(fields[5]);
        int partitioned = atoi(fields[6]) != 0;
        int64_t expires = (int64_t)strtoll(fields[7], NULL, 10);
        int64_t created = (int64_t)strtoll(fields[8], NULL, 10);
        int64_t last_access = (int64_t)strtoll(fields[9], NULL, 10);
        if (same_site < 0 || same_site > 2) same_site = BNET_COOKIE_SAMESITE_LAX;
        if (expires <= now || expires > COOKIE_MAX_EPOCH || !domain[0] || !pth[0] ||
            !cookie_name_valid(name) || !cookie_value_valid(value) ||
            strlen(name) + strlen(value) > COOKIE_NAME_VALUE_MAX) {
            free(name); free(value); free(domain); free(pth);
            continue;
        }
        bnet_cookie_t* nc = (bnet_cookie_t*)calloc(1, sizeof(*nc));
        if (!nc) { free(name); free(value); free(domain); free(pth); continue; }
        nc->name = name;
        nc->value = value;
        nc->domain = domain;
        nc->path = pth;
        nc->bucket = (char*)malloc(256);
        int64_t orig_created = created;
        if (!nc->bucket || bucket_key_for(nc->domain, nc->bucket, 256) != 0) {
            cookie_free(nc);
            continue;
        }
        nc->persistent = 1;
        nc->expires = expires;
        nc->secure = (uint8_t)secure;
        nc->http_only = (uint8_t)http_only;
        nc->host_only = (uint8_t)host_only;
        nc->partitioned = (uint8_t)partitioned;
        nc->same_site = (uint8_t)same_site;
        if (created <= 0) created = last_access > 0 ? last_access : 1;
        if (last_access < created) last_access = created;
        (void)orig_created;
        jar_insert_owned_locked(jar, nc, created, last_access, 1);
    }
    jar->loading = 0;
    jar->dirty = 0;
    bnet_mutex_unlock(&jar->lock);
    free(raw);
    return saw_header ? 0 : -1;
}

int bnet_cookie_jar_load(bnet_cookiejar_t* jar, const char* path) {
    if (!jar) return BNET_ERR_INVALID;
    if (path) return cookie_load_from_path(jar, path) == 0 ? BNET_OK : BNET_ERR_INVALID;
    if (bnet_fs_is_readonly()) return BNET_ERR_INVALID;
    char p[320];
    if (bnet_cookie_default_path(p, sizeof(p)) != 0) return BNET_ERR_INVALID;
    if (!bnet_fs_exists(p)) return BNET_ERR_INVALID;
    return cookie_load_from_path(jar, p) == 0 ? BNET_OK : BNET_ERR_INVALID;
}

int bnet_cookie_jar_save(bnet_cookiejar_t* jar, const char* path) {
    if (!jar) return BNET_ERR_INVALID;
    int enabled;
    bnet_mutex_lock(&jar->lock);
    enabled = jar->persist_enabled;
    bnet_mutex_unlock(&jar->lock);
    if (!enabled) return BNET_OK;
    if (path) {
        return cookie_save_to_path(jar, path, 1) == 0 ? BNET_OK : BNET_ERR_IO;
    }
    char p[320];
    if (bnet_cookie_default_path(p, sizeof(p)) != 0) return BNET_ERR_IO;
    return cookie_save_to_path(jar, p, 0) == 0 ? BNET_OK : BNET_ERR_IO;
}

int bnet_cookie_jar_autosave(bnet_cookiejar_t* jar, uint64_t now_ms) {
    if (!jar) return 0;
    bnet_mutex_lock(&jar->lock);
    int due = jar->dirty && !jar->persist_failed && jar->persist_enabled;
    uint64_t since = jar->dirty_since_ms;
    bnet_mutex_unlock(&jar->lock);
    if (!due) return 0;
    if (since == 0) since = now_ms;
    if (now_ms < since || now_ms - since < COOKIE_AUTOSAVE_MS) return 0;
    return bnet_cookie_jar_save(jar, NULL) == BNET_OK ? 1 : 0;
}

int bnet_cookie_jar_is_dirty(bnet_cookiejar_t* jar) {
    if (!jar) return 0;
    bnet_mutex_lock(&jar->lock);
    int d = jar->dirty;
    bnet_mutex_unlock(&jar->lock);
    return d;
}

int bnet_cookie_persistence_available(bnet_cookiejar_t* jar) {
    if (!jar) return 0;
    bnet_mutex_lock(&jar->lock);
    int ok = jar->persist_enabled && !jar->persist_failed;
    bnet_mutex_unlock(&jar->lock);
    return ok;
}

void bnet_cookie_set_persist_enabled(bnet_cookiejar_t* jar, int enabled) {
    if (!jar) return;
    bnet_mutex_lock(&jar->lock);
    jar->persist_enabled = enabled ? 1 : 0;
    if (!enabled) { jar->dirty = 0; }
    bnet_mutex_unlock(&jar->lock);
}

int bnet_cookies_load(void) {
    return bnet_cookie_jar_load(&g_global_jar, NULL);
}

int bnet_cookies_save(void) {
    return bnet_cookie_jar_save(&g_global_jar, NULL);
}

int bnet_cookies_flush(void) {
    return bnet_cookie_jar_save(&g_global_jar, NULL);
}

void bnet_cookies_flush_on_exit(void) {
    (void)bnet_cookie_jar_save(&g_global_jar, NULL);
    bnet_mutex_lock(&g_global_jar.lock);
    jar_clear_locked(&g_global_jar);
    bnet_mutex_unlock(&g_global_jar.lock);
}

void bnet_cookies_clear(void) {
    bnet_cookie_jar_clear(&g_global_jar);
}

int bnet_cookies_autosave_tick(uint64_t now_ms) {
    return bnet_cookie_jar_autosave(&g_global_jar, now_ms);
}
