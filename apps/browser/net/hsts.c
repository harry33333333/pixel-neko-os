/*
 * HSTS store (RFC 6797): dynamic entries learned from Strict-Transport-Security
 * over HTTPS, plus a small built-in list covering the target sites. Dynamic
 * entries persist atomically as versioned TSV; Live CD stays memory-only.
 */
#include "hsts.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bnet_platform.h"
#include "psl_min.h"

typedef struct {
    char    domain[256];
    int     include_subdomains;
    int64_t expires;
} hsts_entry_t;

struct bnet_hsts_store {
    bnet_mutex_t lock;
    hsts_entry_t* entries;
    size_t count;
    size_t cap;
    int64_t (*clock_fn)(void*);
    void* clock_user;
    int persist_enabled;
    char persist_path[300];
};

typedef struct {
    const char* domain;
    int include_subdomains;
} hsts_builtin_t;

/* Small built-in list limited to the target sites (exact hosts for portals,
 * subdomain-wide for the static/API asset hosts). */
static const hsts_builtin_t kBuiltinHsts[] = {
    { "baidu.com", 0 },
    { "www.baidu.com", 0 },
    { "bdstatic.com", 1 },
    { "bdimg.com", 1 },
    { "bilibili.com", 0 },
    { "www.bilibili.com", 0 },
    { "api.bilibili.com", 0 },
    { "hdslb.com", 1 },
    { "zhihu.com", 0 },
    { "www.zhihu.com", 0 },
    { "zhuanlan.zhihu.com", 0 },
    { "zhimg.com", 1 },
    { "bing.com", 0 },
    { "www.bing.com", 0 },
    { "cn.bing.com", 0 },
};
#define HSTS_BUILTIN_COUNT (sizeof(kBuiltinHsts) / sizeof(kBuiltinHsts[0]))

static bnet_mutex_t g_hsts_global_lock = BNET_MUTEX_INIT;
static bnet_hsts_store_t* g_hsts_global = NULL;

static void host_lower(const char* in, char* out, size_t cap) {
    if (!out || cap == 0) return;
    size_t n = 0;
    while (in && *in && n + 1 < cap) {
        unsigned char c = (unsigned char)*in++;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        out[n++] = (char)c;
    }
    out[n] = '\0';
    while (n > 0 && out[n - 1] == '.') out[--n] = '\0';
}

static int valid_host(const char* h) {
    if (!h || !h[0] || strlen(h) >= 256) return 0;
    for (const unsigned char* p = (const unsigned char*)h; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '-' || *p == '.' || *p == '_'))
            return 0;
    }
    return 1;
}

static int64_t store_now(bnet_hsts_store_t* s) {
    if (s->clock_fn) return s->clock_fn(s->clock_user);
    return bnet_time_sec();
}

bnet_hsts_store_t* bnet_hsts_new(void) {
    bnet_hsts_store_t* s = (bnet_hsts_store_t*)calloc(1, sizeof(*s));
    if (!s) return NULL;
    bnet_mutex_init(&s->lock);
    return s;
}

void bnet_hsts_free(bnet_hsts_store_t* store) {
    if (!store) return;
    bnet_mutex_destroy(&store->lock);
    free(store->entries);
    free(store);
}

int bnet_hsts_default_path(char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    return bnet_fs_system_path("system\\browser\\hsts.txt", out, cap) == 0 ? 0 : -1;
}

bnet_hsts_store_t* bnet_hsts_global(void) {
    bnet_mutex_lock(&g_hsts_global_lock);
    if (!g_hsts_global) {
        g_hsts_global = bnet_hsts_new();
        if (g_hsts_global) {
            g_hsts_global->persist_enabled = 1;
        }
    }
    bnet_hsts_store_t* s = g_hsts_global;
    bnet_mutex_unlock(&g_hsts_global_lock);
    if (s) {
        static int loaded_guard = 0;
        /* Load once (benign race: load is idempotent/replaces entries). */
        if (!__atomic_load_n(&loaded_guard, __ATOMIC_ACQUIRE)) {
            char path[320];
            if (bnet_hsts_default_path(path, sizeof(path)) == 0 && bnet_fs_exists(path))
                (void)bnet_hsts_load(s, path);
            __atomic_store_n(&loaded_guard, 1, __ATOMIC_RELEASE);
        }
    }
    return s;
}

static int domain_matches_host(const char* host, const char* domain) {
    size_t hl = strlen(host), dl = strlen(domain);
    if (hl == dl) return strcmp(host, domain) == 0;
    if (hl > dl && host[hl - dl - 1] == '.') return strcmp(host + hl - dl, domain) == 0;
    return 0;
}

int bnet_hsts_should_upgrade(bnet_hsts_store_t* store, const char* host) {
    if (!store || !host || !host[0]) return 0;
    char h[256];
    host_lower(host, h, sizeof(h));
    if (!h[0]) return 0;
    int64_t now = store_now(store);
    int found = 0;
    bnet_mutex_lock(&store->lock);
    for (size_t i = 0; i < store->count; i++) {
        hsts_entry_t* e = &store->entries[i];
        if (e->expires && e->expires <= now) continue;
        if (strcmp(h, e->domain) == 0 ||
            (e->include_subdomains && domain_matches_host(h, e->domain))) {
            found = 1;
            break;
        }
    }
    bnet_mutex_unlock(&store->lock);
    if (found) return 1;
    for (size_t i = 0; i < HSTS_BUILTIN_COUNT; i++) {
        const hsts_builtin_t* b = &kBuiltinHsts[i];
        if (strcmp(h, b->domain) == 0 ||
            (b->include_subdomains && domain_matches_host(h, b->domain)))
            return 1;
    }
    return 0;
}

static void store_remove_locked(bnet_hsts_store_t* s, const char* domain) {
    size_t w = 0;
    for (size_t i = 0; i < s->count; i++) {
        if (strcmp(s->entries[i].domain, domain) == 0) continue;
        if (w != i) s->entries[w] = s->entries[i];
        w++;
    }
    s->count = w;
}

static int store_put_locked(bnet_hsts_store_t* s, const char* domain,
                            int include_subdomains, int64_t expires) {
    for (size_t i = 0; i < s->count; i++) {
        if (strcmp(s->entries[i].domain, domain) == 0) {
            s->entries[i].include_subdomains = include_subdomains;
            s->entries[i].expires = expires;
            return 0;
        }
    }
    if (s->count == s->cap) {
        size_t ncap = s->cap ? s->cap * 2 : 8;
        hsts_entry_t* ne = (hsts_entry_t*)realloc(s->entries, ncap * sizeof(*ne));
        if (!ne) return -1;
        s->entries = ne;
        s->cap = ncap;
    }
    hsts_entry_t* e = &s->entries[s->count++];
    memset(e, 0, sizeof(*e));
    snprintf(e->domain, sizeof(e->domain), "%s", domain);
    e->include_subdomains = include_subdomains;
    e->expires = expires;
    return 0;
}

static void hsts_autosave(bnet_hsts_store_t* store) {
    if (!store || !store->persist_enabled) return;
    if (!store->persist_path[0] && bnet_fs_is_readonly()) return;
    (void)bnet_hsts_save(store, store->persist_path[0] ? store->persist_path : NULL);
}

int bnet_hsts_observe(bnet_hsts_store_t* store, const char* host,
                      const char* header_value, int64_t now, int is_https) {
    if (!store || !is_https || !host || !header_value) return 0;
    char h[256];
    host_lower(host, h, sizeof(h));
    if (!valid_host(h)) return 0;
    int have_max_age = 0;
    int64_t max_age = 0;
    int include_sub = 0;
    const char* p = header_value;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';' || *p == ',') p++;
        const char* s = p;
        while (*p && *p != ';' && *p != ',') p++;
        size_t n = (size_t)(p - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
        if (n == 0) continue;
        const char* eq = (const char*)memchr(s, '=', n);
        char name[64];
        size_t nn = eq ? (size_t)(eq - s) : n;
        while (nn > 0 && (s[nn - 1] == ' ' || s[nn - 1] == '\t')) nn--;
        if (nn >= sizeof(name)) continue;
        memcpy(name, s, nn);
        name[nn] = '\0';
        if (strcasecmp(name, "max-age") == 0) {
            if (!eq) { have_max_age = 0; break; }
            const char* v = eq + 1;
            const char* ve = s + n;
            while (v < ve && (*v == ' ' || *v == '\t')) v++;
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
            if (v < ve && *v == '"' && ve[-1] == '"' && ve - v >= 2) { v++; ve--; }
            if (v >= ve) { have_max_age = 0; break; }
            int64_t val = 0;
            int bad = 0;
            for (const char* q = v; q < ve; q++) {
                if (*q < '0' || *q > '9') { bad = 1; break; }
                val = val * 10 + (*q - '0');
                if (val > 1000000000000LL) val = 1000000000000LL;
            }
            if (bad) { have_max_age = 0; break; }
            max_age = val;
            have_max_age = 1;
        } else if (strcasecmp(name, "includeSubDomains") == 0) {
            include_sub = 1;
        }
    }
    if (!have_max_age) return 0;
    int64_t changed = 0;
    bnet_mutex_lock(&store->lock);
    if (max_age <= 0) {
        store_remove_locked(store, h);
        changed = 1;
    } else {
        int64_t expires = now + max_age;
        const int64_t max_epoch = 253402300799LL; /* 9999-12-31T23:59:59Z */
        if (expires > max_epoch || expires < now) expires = max_epoch;
        /* Avoid rewriting the persistence file on every HTTPS response: if
         * the existing entry already has the same policy and its expiry only
         * slides forward by <= 1 hour, keep it (it is refreshed on a later
         * response when the stored expiry approaches). */
        int skip = 0;
        for (size_t i = 0; i < store->count; i++) {
            hsts_entry_t* e = &store->entries[i];
            if (strcmp(e->domain, h) != 0) continue;
            if (e->include_subdomains == include_sub && e->expires <= expires &&
                expires - e->expires <= 3600)
                skip = 1;
            break;
        }
        if (!skip && store_put_locked(store, h, include_sub, expires) == 0) changed = 1;
    }
    bnet_mutex_unlock(&store->lock);
    if (changed) hsts_autosave(store);
    return changed ? 1 : 0;
}

int bnet_hsts_clear(bnet_hsts_store_t* store) {
    if (!store) return -1;
    bnet_mutex_lock(&store->lock);
    store->count = 0;
    bnet_mutex_unlock(&store->lock);
    hsts_autosave(store);
    return 0;
}

int bnet_hsts_delete(bnet_hsts_store_t* store, const char* host) {
    if (!store || !host) return -1;
    char h[256];
    host_lower(host, h, sizeof(h));
    bnet_mutex_lock(&store->lock);
    store_remove_locked(store, h);
    bnet_mutex_unlock(&store->lock);
    hsts_autosave(store);
    return 0;
}

size_t bnet_hsts_count(bnet_hsts_store_t* store) {
    if (!store) return 0;
    int64_t now = store_now(store);
    bnet_mutex_lock(&store->lock);
    size_t w = 0, n = 0;
    for (size_t i = 0; i < store->count; i++) {
        if (store->entries[i].expires && store->entries[i].expires <= now) continue;
        if (w != i) store->entries[w] = store->entries[i];
        w++;
        n++;
    }
    store->count = w;
    bnet_mutex_unlock(&store->lock);
    return n + HSTS_BUILTIN_COUNT;
}

int bnet_hsts_list(bnet_hsts_store_t* store, bnet_hsts_info_t** out_list,
                   size_t* out_count) {
    if (!out_list || !out_count) return -1;
    *out_list = NULL;
    *out_count = 0;
    if (!store) return -1;
    int64_t now = store_now(store);
    bnet_mutex_lock(&store->lock);
    size_t dyn = 0;
    for (size_t i = 0; i < store->count; i++) {
        if (!store->entries[i].expires || store->entries[i].expires > now) dyn++;
    }
    size_t total = dyn + HSTS_BUILTIN_COUNT;
    bnet_hsts_info_t* list = (bnet_hsts_info_t*)calloc(total, sizeof(*list));
    if (!list) {
        bnet_mutex_unlock(&store->lock);
        return -1;
    }
    size_t k = 0;
    for (size_t i = 0; i < store->count; i++) {
        hsts_entry_t* e = &store->entries[i];
        if (e->expires && e->expires <= now) continue;
        snprintf(list[k].domain, sizeof(list[k].domain), "%s", e->domain);
        list[k].include_subdomains = e->include_subdomains;
        list[k].builtin = 0;
        list[k].expires = e->expires;
        k++;
    }
    bnet_mutex_unlock(&store->lock);
    for (size_t i = 0; i < HSTS_BUILTIN_COUNT; i++) {
        snprintf(list[k].domain, sizeof(list[k].domain), "%s", kBuiltinHsts[i].domain);
        list[k].include_subdomains = kBuiltinHsts[i].include_subdomains;
        list[k].builtin = 1;
        list[k].expires = 0;
        k++;
    }
    *out_list = list;
    *out_count = k;
    return 0;
}

void bnet_hsts_list_free(bnet_hsts_info_t* list) { free(list); }

int bnet_hsts_save(bnet_hsts_store_t* store, const char* path) {
    if (!store) return -1;
    char default_path[320];
    if (!path) {
        if (bnet_hsts_default_path(default_path, sizeof(default_path)) != 0) return -1;
        path = default_path;
    }
    int64_t now = store_now(store);
    size_t cap = 4096;
    size_t len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) return -1;
    const char* header = "# NekoBrowse hsts v1\n";
    size_t hl = strlen(header);
    memcpy(buf, header, hl);
    len = hl;
    bnet_mutex_lock(&store->lock);
    for (size_t i = 0; i < store->count; i++) {
        hsts_entry_t* e = &store->entries[i];
        if (e->expires && e->expires <= now) continue;
        char line[400];
        int n = snprintf(line, sizeof(line), "%s\t%d\t%lld\n", e->domain,
                         e->include_subdomains ? 1 : 0, (long long)e->expires);
        if (n <= 0 || (size_t)n >= sizeof(line)) continue;
        if (len + (size_t)n + 1 > cap) {
            size_t ncap = cap * 2;
            while (ncap < len + (size_t)n + 1) ncap *= 2;
            if (ncap > 4u * 1024u * 1024u) break;
            char* nb = (char*)realloc(buf, ncap);
            if (!nb) break;
            buf = nb;
            cap = ncap;
        }
        memcpy(buf + len, line, (size_t)n);
        len += (size_t)n;
    }
    bnet_mutex_unlock(&store->lock);
    int rc = bnet_fs_write_atomic(path, buf, len);
    free(buf);
    return rc == 0 ? 0 : -1;
}

int bnet_hsts_load(bnet_hsts_store_t* store, const char* path) {
    if (!store) return -1;
    char default_path[320];
    if (!path) {
        if (bnet_hsts_default_path(default_path, sizeof(default_path)) != 0) return -1;
        path = default_path;
    }
    void* raw = NULL;
    size_t len = 0;
    if (bnet_fs_read(path, &raw, &len, 2u * 1024u * 1024u) != 0) return -1;
    char* text = (char*)raw;
    size_t pos = 0;
    int64_t now = store_now(store);
    int loaded = 0;
    while (pos < len) {
        char* line = text + pos;
        char* nl = (char*)memchr(line, '\n', len - pos);
        if (nl) { *nl = '\0'; pos = (size_t)(nl - text) + 1; }
        else pos = len;
        size_t ll = strlen(line);
        while (ll > 0 && (line[ll - 1] == '\r' || line[ll - 1] == ' ')) line[--ll] = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;
        char* f1 = line;
        char* t1 = strchr(f1, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char* f2 = t1 + 1;
        char* t2 = strchr(f2, '\t');
        if (!t2) continue;
        *t2 = '\0';
        char* f3 = t2 + 1;
        char h[256];
        host_lower(f1, h, sizeof(h));
        if (!valid_host(h)) continue;
        int sub = atoi(f2) != 0;
        int64_t exp = (int64_t)strtoll(f3, NULL, 10);
        if (exp != 0 && exp <= now) continue;
        bnet_mutex_lock(&store->lock);
        (void)store_put_locked(store, h, sub, exp);
        bnet_mutex_unlock(&store->lock);
        loaded++;
    }
    free(raw);
    return loaded >= 0 ? 0 : -1;
}

void bnet_hsts_set_clock(bnet_hsts_store_t* store, int64_t (*now_fn)(void*), void* user) {
    if (!store) return;
    bnet_mutex_lock(&store->lock);
    store->clock_fn = now_fn;
    store->clock_user = user;
    bnet_mutex_unlock(&store->lock);
}

void bnet_hsts_set_persist(bnet_hsts_store_t* store, int enabled, const char* path) {
    if (!store) return;
    bnet_mutex_lock(&store->lock);
    store->persist_enabled = enabled ? 1 : 0;
    if (path && path[0]) snprintf(store->persist_path, sizeof(store->persist_path), "%s", path);
    else store->persist_path[0] = '\0';
    bnet_mutex_unlock(&store->lock);
}
