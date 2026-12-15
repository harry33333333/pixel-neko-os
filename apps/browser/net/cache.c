/*
 * Neko Browse v3 HTTP cache (B3).
 *
 * - Memory LRU (default 64 MiB) + optional disk directory (default 512 MiB,
 *   <sysdrive>:\system\browser\cache\, memory-only on Live CD / read-only).
 * - Cache-Control (max-age, no-cache, no-store, immutable,
 *   stale-while-revalidate, must-revalidate, private, public), Expires,
 *   ETag / Last-Modified validators; freshness recomputation for 304s.
 * - In-flight request coalescing per URL.
 * Entries are keyed by URL; bodies are stored content-decoded by the caller.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bnet_platform.h"
#include "http_date.h"

#define CACHE_BUCKETS 257
#define CACHE_DEFAULT_REL "system\\browser\\cache"
#define CACHE_DISK_MAGIC "NBKCACHE1"
#define CACHE_META_FLAG_NO_CACHE       0x01
#define CACHE_META_FLAG_MUST_REVALIDATE 0x02
#define CACHE_META_FLAG_IMMUTABLE      0x04
#define CACHE_META_FLAG_PRIVATE        0x08
#define CACHE_META_FLAG_MEMORY_ONLY    0x10
#define CACHE_META_FLAG_NO_STORE       0x20

typedef struct cache_entry {
    char* url;
    bnet_cache_meta_t meta;
    uint8_t* body;          /* NULL when only the disk copy is kept */
    size_t body_len;        /* stored body length (even when body == NULL) */
    int on_disk;
    size_t disk_size;
    uint64_t last_use;
    struct cache_entry* hnext;
    struct cache_entry* lru_prev; /* toward MRU (head) */
    struct cache_entry* lru_next; /* toward LRU (tail) */
} cache_entry_t;

typedef struct inflight_node {
    char* url;
    struct inflight_node* next;
} inflight_node_t;

struct bnet_cache {
    bnet_mutex_t lock;
    bnet_cond_t cond;
    cache_entry_t* buckets[CACHE_BUCKETS];
    cache_entry_t* lru_head; /* most recently used */
    cache_entry_t* lru_tail; /* least recently used */
    size_t mem_bytes;
    size_t mem_entries;
    size_t disk_bytes;
    size_t disk_entries;
    size_t mem_limit;
    size_t disk_limit;
    int disk_enabled;
    int readonly;
    char disk_dir[320];
    uint64_t seq;
    int64_t (*clock_fn)(void*);
    void* clock_user;
    inflight_node_t* inflight;
};

struct bnet_cache_entry {
    bnet_cache_meta_t meta;
    uint8_t* body;
    size_t body_len;
};

static bnet_mutex_t g_cache_global_lock = BNET_MUTEX_INIT;
static bnet_cache_t* g_cache_global = NULL;

/* =========================================================================
 * Small helpers
 * ========================================================================= */

static unsigned cache_bucket(const char* s) {
    unsigned h = 2166136261u;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h % CACHE_BUCKETS;
}

static uint64_t cache_hash64(const char* s) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    return h;
}

static void join_path(char* out, size_t cap, const char* dir, const char* name) {
    size_t n = strlen(dir);
    char sep = '/';
    for (size_t i = 0; i < n; i++) {
        if (dir[i] == '\\') { sep = '\\'; break; }
    }
    if (n > 0 && (dir[n - 1] == '\\' || dir[n - 1] == '/'))
        snprintf(out, cap, "%s%s", dir, name);
    else
        snprintf(out, cap, "%s%c%s", dir, sep, name);
}

static void cache_entry_path(bnet_cache_t* cache, const char* url, char* out, size_t cap) {
    char name[40];
    snprintf(name, sizeof(name), "%016llx.cache", (unsigned long long)cache_hash64(url));
    join_path(out, cap, cache->disk_dir, name);
}

static int64_t cache_now(bnet_cache_t* cache) {
    if (cache->clock_fn) return cache->clock_fn(cache->clock_user);
    return bnet_time_sec();
}

static size_t entry_mem_cost(const cache_entry_t* e) {
    size_t cost = 512 + strlen(e->url);
    cost += strlen(e->meta.etag) + strlen(e->meta.last_modified) + strlen(e->meta.content_type);
    if (e->body) cost += e->body_len;
    return cost;
}

static void cache_touch_locked(bnet_cache_t* cache, cache_entry_t* e) {
    e->last_use = ++cache->seq;
    if (cache->lru_head == e) return;
    if (e->lru_prev) e->lru_prev->lru_next = e->lru_next;
    if (e->lru_next) e->lru_next->lru_prev = e->lru_prev;
    if (cache->lru_tail == e) cache->lru_tail = e->lru_prev;
    e->lru_prev = NULL;
    e->lru_next = cache->lru_head;
    if (cache->lru_head) cache->lru_head->lru_prev = e;
    cache->lru_head = e;
    if (!cache->lru_tail) cache->lru_tail = e;
}

static void cache_lru_unlink_locked(bnet_cache_t* cache, cache_entry_t* e) {
    if (e->lru_prev) e->lru_prev->lru_next = e->lru_next;
    else if (cache->lru_head == e) cache->lru_head = e->lru_next;
    if (e->lru_next) e->lru_next->lru_prev = e->lru_prev;
    else if (cache->lru_tail == e) cache->lru_tail = e->lru_prev;
    e->lru_prev = e->lru_next = NULL;
}

static cache_entry_t** cache_find_link_locked(bnet_cache_t* cache, const char* url) {
    unsigned b = cache_bucket(url);
    cache_entry_t** link = &cache->buckets[b];
    while (*link) {
        if (strcmp((*link)->url, url) == 0) return link;
        link = &(*link)->hnext;
    }
    return link;
}

/* Removes an entry from all indexes and frees it (optionally deletes the
 * disk file). */
static void cache_remove_entry_locked(bnet_cache_t* cache, cache_entry_t* e, int delete_file) {
    if (delete_file && e->on_disk && cache->disk_dir[0]) {
        char path[400];
        cache_entry_path(cache, e->url, path, sizeof(path));
        (void)bnet_fs_unlink(path);
    }
    cache_entry_t** link = cache_find_link_locked(cache, e->url);
    if (*link == e) *link = e->hnext;
    else {
        while (*link && *link != e) link = &(*link)->hnext;
        if (*link == e) *link = e->hnext;
    }
    cache_lru_unlink_locked(cache, e);
    size_t cost = entry_mem_cost(e);
    if (cache->mem_bytes >= cost) cache->mem_bytes -= cost; else cache->mem_bytes = 0;
    if (cache->mem_entries > 0) cache->mem_entries--;
    if (e->on_disk) {
        if (cache->disk_bytes >= e->disk_size) cache->disk_bytes -= e->disk_size;
        else cache->disk_bytes = 0;
        if (cache->disk_entries > 0) cache->disk_entries--;
    }
    free(e->url);
    free(e->body);
    free(e);
}

static void cache_drop_body_locked(bnet_cache_t* cache, cache_entry_t* e) {
    if (!e->body) return;
    size_t cost = entry_mem_cost(e);
    if (cache->mem_bytes >= cost) cache->mem_bytes -= cost; else cache->mem_bytes = 0;
    free(e->body);
    e->body = NULL;
    cache->mem_bytes += entry_mem_cost(e);
}

static void cache_evict_memory_locked(bnet_cache_t* cache) {
    while (cache->mem_bytes > cache->mem_limit) {
        /* Find the least recently used entry that still occupies body memory. */
        cache_entry_t* victim = NULL;
        for (cache_entry_t* e = cache->lru_tail; e; e = e->lru_prev) {
            if (e->body) { victim = e; break; }
        }
        if (!victim) break;
        if (victim->on_disk) cache_drop_body_locked(cache, victim);
        else cache_remove_entry_locked(cache, victim, 0);
    }
}

static void cache_evict_disk_locked(bnet_cache_t* cache) {
    while (cache->disk_bytes > cache->disk_limit) {
        cache_entry_t* victim = NULL;
        for (cache_entry_t* e = cache->lru_tail; e; e = e->lru_prev) {
            if (e->on_disk) { victim = e; break; }
        }
        if (!victim) break;
        cache_remove_entry_locked(cache, victim, 1);
    }
}

/* =========================================================================
 * Disk serialisation
 * ========================================================================= */

static char* pct_encode(const char* s) {
    size_t len = strlen(s ? s : "");
    char* out = (char*)malloc(len * 3 + 1);
    if (!out) return NULL;
    size_t o = 0;
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '%' || c == '\t' || c == '\n' || c == '\r' || c < 0x20 || c == 0x7f) {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        } else {
            out[o++] = (char)c;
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

static char* pct_decode(const char* s, size_t len) {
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

static unsigned meta_flags(const bnet_cache_meta_t* m) {
    unsigned f = 0;
    if (m->no_cache) f |= CACHE_META_FLAG_NO_CACHE;
    if (m->must_revalidate) f |= CACHE_META_FLAG_MUST_REVALIDATE;
    if (m->immutable) f |= CACHE_META_FLAG_IMMUTABLE;
    if (m->is_private) f |= CACHE_META_FLAG_PRIVATE;
    if (m->memory_only) f |= CACHE_META_FLAG_MEMORY_ONLY;
    if (m->no_store) f |= CACHE_META_FLAG_NO_STORE;
    return f;
}

static int disk_write_entry(bnet_cache_t* cache, const char* url,
                            const bnet_cache_meta_t* meta, const uint8_t* body, size_t len,
                            char* path, size_t path_cap, size_t* out_size) {
    if (!cache->disk_enabled || cache->readonly || !cache->disk_dir[0]) return -1;
    cache_entry_path(cache, url, path, path_cap);
    char* e_url = pct_encode(url);
    char* e_ct = pct_encode(meta->content_type);
    char* e_et = pct_encode(meta->etag);
    char* e_lm = pct_encode(meta->last_modified);
    if (!e_url || !e_ct || !e_et || !e_lm) {
        free(e_url); free(e_ct); free(e_et); free(e_lm);
        return -1;
    }
    char header[2048];
    int hn = snprintf(header, sizeof(header),
                      CACHE_DISK_MAGIC "\n"
                      "%s\t%d\t%s\t%s\t%s\t%lld\t%lld\t%lld\t%lld\t%lld\t%u\t%llu\n",
                      e_url, meta->status, e_ct, e_et, e_lm,
                      (long long)meta->date, (long long)meta->expires,
                      (long long)meta->stored_at, (long long)meta->fresh_until,
                      (long long)meta->swr_until, meta_flags(meta),
                      (unsigned long long)len);
    free(e_url); free(e_ct); free(e_et); free(e_lm);
    if (hn <= 0 || (size_t)hn >= sizeof(header)) return -1;
    size_t total = (size_t)hn + len;
    uint8_t* buf = (uint8_t*)malloc(total ? total : 1);
    if (!buf) return -1;
    memcpy(buf, header, (size_t)hn);
    if (len) memcpy(buf + hn, body, len);
    int rc = bnet_fs_write_atomic(path, buf, total);
    free(buf);
    if (rc != 0) return -1;
    if (out_size) *out_size = total;
    return 0;
}

/* Parses a disk cache file. If load_body is 0, body is not allocated. */
static int disk_parse_buffer(const char* text, size_t len, int load_body,
                             char** out_url, bnet_cache_meta_t* out_meta,
                             uint8_t** out_body, size_t* out_body_len,
                             size_t* out_stored_len) {
    int rc = -1;
    char* url = NULL;
    uint8_t* body = NULL;
    size_t body_len = 0;
    char* line1 = (char*)memchr(text, '\n', len);
    if (!line1) return -1;
    size_t magic_len = (size_t)(line1 - text);
    if (magic_len != strlen(CACHE_DISK_MAGIC) || memcmp(text, CACHE_DISK_MAGIC, magic_len) != 0)
        return -1;
    const char* p = line1 + 1;
    const char* end = text + len;
    const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
    if (!nl) return -1;
    size_t mlen = (size_t)(nl - p);
    char meta_line[4096];
    if (mlen >= sizeof(meta_line)) return -1;
    memcpy(meta_line, p, mlen);
    meta_line[mlen] = '\0';
    const char* payload = nl + 1;
    size_t payload_len = (size_t)(end - payload);

    char* fields[12];
    int nf = 0;
    char* q = meta_line;
    while (nf < 12) {
        fields[nf++] = q;
        char* tab = strchr(q, '\t');
        if (!tab) { if (nf < 12) return -1; break; }
        *tab = '\0';
        q = tab + 1;
    }
    if (nf != 12) return -1;
    bnet_cache_meta_t m;
    memset(&m, 0, sizeof(m));
    url = pct_decode(fields[0], strlen(fields[0]));
    char* ct = pct_decode(fields[2], strlen(fields[2]));
    char* et = pct_decode(fields[3], strlen(fields[3]));
    char* lm = pct_decode(fields[4], strlen(fields[4]));
    if (!url || !ct || !et || !lm) {
        free(url); free(ct); free(et); free(lm);
        return -1;
    }
    m.status = atoi(fields[1]);
    snprintf(m.content_type, sizeof(m.content_type), "%s", ct);
    snprintf(m.etag, sizeof(m.etag), "%s", et);
    snprintf(m.last_modified, sizeof(m.last_modified), "%s", lm);
    free(ct); free(et); free(lm);
    m.date = (int64_t)strtoll(fields[5], NULL, 10);
    m.expires = (int64_t)strtoll(fields[6], NULL, 10);
    m.stored_at = (int64_t)strtoll(fields[7], NULL, 10);
    m.fresh_until = (int64_t)strtoll(fields[8], NULL, 10);
    m.swr_until = (int64_t)strtoll(fields[9], NULL, 10);
    unsigned flags = (unsigned)strtoul(fields[10], NULL, 10);
    m.no_cache = (flags & CACHE_META_FLAG_NO_CACHE) ? 1 : 0;
    m.must_revalidate = (flags & CACHE_META_FLAG_MUST_REVALIDATE) ? 1 : 0;
    m.immutable = (flags & CACHE_META_FLAG_IMMUTABLE) ? 1 : 0;
    m.is_private = (flags & CACHE_META_FLAG_PRIVATE) ? 1 : 0;
    m.memory_only = (flags & CACHE_META_FLAG_MEMORY_ONLY) ? 1 : 0;
    m.no_store = (flags & CACHE_META_FLAG_NO_STORE) ? 1 : 0;
    body_len = (size_t)strtoull(fields[11], NULL, 10);
    if (body_len > payload_len) { free(url); return -1; }
    if (out_stored_len) *out_stored_len = body_len;
    if (load_body && body_len > 0) {
        body = (uint8_t*)malloc(body_len);
        if (!body) { free(url); return -1; }
        memcpy(body, payload, body_len);
    }
    *out_url = url;
    *out_meta = m;
    if (out_body) *out_body = body; else free(body);
    if (out_body_len) *out_body_len = body_len;
    rc = 0;
    return rc;
}

static int disk_read_entry(bnet_cache_t* cache, const char* url, int load_body,
                           bnet_cache_meta_t* out_meta, uint8_t** out_body,
                           size_t* out_body_len, size_t* out_file_size) {
    char path[400];
    cache_entry_path(cache, url, path, sizeof(path));
    void* raw = NULL;
    size_t len = 0;
    size_t max = cache->disk_limit + 65536u;
    if (max < 1024u * 1024u) max = 1024u * 1024u;
    if (bnet_fs_read(path, &raw, &len, max) != 0) return -1;
    char* file_url = NULL;
    size_t stored_len = 0;
    bnet_cache_meta_t m;
    uint8_t* body = NULL;
    if (disk_parse_buffer((const char*)raw, len, load_body, &file_url, &m, &body,
                          out_body_len, &stored_len) != 0) {
        free(raw);
        return -1;
    }
    free(raw);
    if (!file_url || strcmp(file_url, url) != 0) {
        free(file_url); free(body);
        return -1;
    }
    free(file_url);
    *out_meta = m;
    if (out_body) *out_body = body; else free(body);
    if (out_file_size) *out_file_size = len;
    return 0;
}

/* =========================================================================
 * Cache-Control / metadata parsing
 * ========================================================================= */

int bnet_cache_parse_cache_control(const char* value, bnet_cache_control_t* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!value) return 0;
    const char* p = value;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char* s = p;
        while (*p && *p != ',') p++;
        size_t n = (size_t)(p - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
        if (n == 0) continue;
        const char* eq = (const char*)memchr(s, '=', n);
        char name[40];
        size_t nn = eq ? (size_t)(eq - s) : n;
        while (nn > 0 && (s[nn - 1] == ' ' || s[nn - 1] == '\t')) nn--;
        if (nn >= sizeof(name)) continue;
        memcpy(name, s, nn);
        name[nn] = '\0';
        int has_val = 0;
        int64_t val = 0;
        if (eq) {
            const char* v = eq + 1;
            const char* ve = s + n;
            while (v < ve && (*v == ' ' || *v == '\t')) v++;
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
            if (v < ve && *v == '"' && ve[-1] == '"' && ve - v >= 2) { v++; ve--; }
            if (v < ve) {
                int ok = 1;
                int64_t acc = 0;
                for (const char* q = v; q < ve; q++) {
                    if (*q < '0' || *q > '9') { ok = 0; break; }
                    if (acc < 1000000000000LL) acc = acc * 10 + (*q - '0');
                }
                if (ok) { has_val = 1; val = acc; }
            }
        }
        if (strcasecmp(name, "max-age") == 0) {
            if (has_val) { out->has_max_age = 1; out->max_age = val; }
        } else if (strcasecmp(name, "stale-while-revalidate") == 0) {
            if (has_val) { out->has_stale_while_revalidate = 1; out->stale_while_revalidate = val; }
        } else if (strcasecmp(name, "no-cache") == 0) {
            out->no_cache = 1;
        } else if (strcasecmp(name, "no-store") == 0) {
            out->no_store = 1;
        } else if (strcasecmp(name, "immutable") == 0) {
            out->immutable = 1;
        } else if (strcasecmp(name, "must-revalidate") == 0) {
            out->must_revalidate = 1;
        } else if (strcasecmp(name, "proxy-revalidate") == 0) {
            out->proxy_revalidate = 1;
        } else if (strcasecmp(name, "public") == 0) {
            out->is_public = 1;
        } else if (strcasecmp(name, "private") == 0) {
            out->is_private = 1;
        }
    }
    return 0;
}

int bnet_cache_meta_has_validator(const bnet_cache_meta_t* meta) {
    return meta && (meta->etag[0] || meta->last_modified[0]);
}

int bnet_cache_meta_from_response(bnet_cache_meta_t* meta, int status,
                                  const char* cache_control, const char* expires,
                                  const char* date, const char* etag,
                                  const char* last_modified, const char* content_type,
                                  int64_t now) {
    if (!meta) return 0;
    memset(meta, 0, sizeof(*meta));
    meta->status = status;
    if (content_type) snprintf(meta->content_type, sizeof(meta->content_type), "%s", content_type);
    if (etag) snprintf(meta->etag, sizeof(meta->etag), "%s", etag);
    if (last_modified) snprintf(meta->last_modified, sizeof(meta->last_modified), "%s", last_modified);
    int64_t exp = 0, datev = 0;
    if (expires) (void)bnet_http_date_parse(expires, &exp);
    if (date) (void)bnet_http_date_parse(date, &datev);
    meta->expires = exp;
    meta->date = datev;
    bnet_cache_control_t cc;
    bnet_cache_parse_cache_control(cache_control, &cc);
    meta->no_cache = cc.no_cache;
    meta->must_revalidate = cc.must_revalidate || cc.proxy_revalidate;
    meta->immutable = cc.immutable;
    meta->is_private = cc.is_private;
    meta->memory_only = cc.is_private;
    meta->no_store = cc.no_store;
    if (cc.no_store) return 0;
    switch (status) {
        case 200: case 203: case 204: case 404: case 410:
            break;
        default:
            return 0;
    }
    int64_t base = datev > 0 ? datev : now;
    int64_t lifetime = 0;
    if (cc.has_max_age) {
        lifetime = cc.max_age > 0 ? cc.max_age : 0;
    } else if (exp > 0) {
        lifetime = exp > base ? exp - base : 0;
    }
    if (lifetime < 0) lifetime = 0;
    if (lifetime > 100LL * 365 * 86400) lifetime = 100LL * 365 * 86400;
    int64_t swr = 0;
    if (cc.has_stale_while_revalidate && cc.stale_while_revalidate > 0) {
        swr = cc.stale_while_revalidate;
        if (swr > 100LL * 365 * 86400) swr = 100LL * 365 * 86400;
    }
    meta->stored_at = now;
    meta->fresh_until = cc.no_cache ? now : now + lifetime;
    meta->swr_until = meta->fresh_until + swr;
    if (lifetime <= 0 && !bnet_cache_meta_has_validator(meta)) return 0;
    return 1;
}

void bnet_cache_meta_refresh(bnet_cache_meta_t* meta, const char* cache_control,
                             const char* expires, const char* date,
                             const char* etag, const char* last_modified,
                             int64_t now) {
    if (!meta) return;
    int64_t old_lifetime = meta->fresh_until - meta->stored_at;
    if (old_lifetime < 0) old_lifetime = 0;
    int64_t old_swr = meta->swr_until - meta->fresh_until;
    if (old_swr < 0) old_swr = 0;
    int64_t old_flags_no_cache = meta->no_cache;
    int64_t old_flags_must = meta->must_revalidate;
    int64_t old_flags_immutable = meta->immutable;
    int64_t old_flags_private = meta->is_private;
    int64_t old_flags_memory = meta->memory_only;
    bnet_cache_control_t cc;
    int have_cc = cache_control && cache_control[0] != '\0';
    if (have_cc) {
        bnet_cache_parse_cache_control(cache_control, &cc);
        meta->no_cache = cc.no_cache;
        meta->must_revalidate = cc.must_revalidate || cc.proxy_revalidate;
        meta->immutable = cc.immutable;
        if (cc.is_private) { meta->is_private = 1; meta->memory_only = 1; }
    }
    int64_t exp = 0, datev = 0;
    int has_exp = expires && expires[0] && bnet_http_date_parse(expires, &exp);
    if (date && date[0] && bnet_http_date_parse(date, &datev)) meta->date = datev;
    else datev = 0;
    int64_t base = datev > 0 ? datev : now;
    int64_t lifetime = old_lifetime;
    if (have_cc && cc.has_max_age) {
        lifetime = cc.max_age > 0 ? cc.max_age : 0;
    } else if (has_exp) {
        lifetime = exp > base ? exp - base : 0;
    }
    if (lifetime > 100LL * 365 * 86400) lifetime = 100LL * 365 * 86400;
    if (lifetime < 0) lifetime = 0;
    int64_t swr = old_swr;
    if (have_cc && cc.has_stale_while_revalidate) {
        swr = cc.stale_while_revalidate > 0 ? cc.stale_while_revalidate : 0;
    }
    if (etag && etag[0]) snprintf(meta->etag, sizeof(meta->etag), "%s", etag);
    if (last_modified && last_modified[0])
        snprintf(meta->last_modified, sizeof(meta->last_modified), "%s", last_modified);
    if (has_exp) meta->expires = exp;
    meta->stored_at = now;
    meta->fresh_until = meta->no_cache ? now : now + lifetime;
    meta->swr_until = meta->fresh_until + swr;
    (void)old_flags_no_cache; (void)old_flags_must; (void)old_flags_immutable;
    (void)old_flags_private; (void)old_flags_memory;
}

/* =========================================================================
 * Lifecycle / configuration
 * ========================================================================= */

bnet_cache_t* bnet_cache_new(void) {
    bnet_cache_t* c = (bnet_cache_t*)calloc(1, sizeof(*c));
    if (!c) return NULL;
    bnet_mutex_init(&c->lock);
    bnet_cond_init(&c->cond);
    c->mem_limit = BNET_CACHE_DEFAULT_MEMORY;
    c->disk_limit = BNET_CACHE_DEFAULT_DISK;
    return c;
}

void bnet_cache_free(bnet_cache_t* cache) {
    if (!cache) return;
    bnet_mutex_lock(&cache->lock);
    for (int b = 0; b < CACHE_BUCKETS; b++) {
        cache_entry_t* e = cache->buckets[b];
        while (e) {
            cache_entry_t* next = e->hnext;
            cache_remove_entry_locked(cache, e, 0);
            e = next;
        }
    }
    while (cache->inflight) {
        inflight_node_t* n = cache->inflight;
        cache->inflight = n->next;
        free(n->url);
        free(n);
    }
    bnet_mutex_unlock(&cache->lock);
    bnet_cond_destroy(&cache->cond);
    bnet_mutex_destroy(&cache->lock);
    free(cache);
}

bnet_cache_t* bnet_cache_global(void) {
    bnet_mutex_lock(&g_cache_global_lock);
    if (!g_cache_global) {
        g_cache_global = bnet_cache_new();
        if (g_cache_global) {
            char dir[320];
            if (!bnet_fs_is_readonly() && bnet_cache_default_dir(dir, sizeof(dir)) == 0)
                (void)bnet_cache_set_disk_dir(g_cache_global, dir, 0);
        }
    }
    bnet_cache_t* c = g_cache_global;
    bnet_mutex_unlock(&g_cache_global_lock);
    return c;
}

void bnet_cache_set_memory_limit(bnet_cache_t* cache, size_t bytes) {
    if (!cache) return;
    bnet_mutex_lock(&cache->lock);
    cache->mem_limit = bytes;
    cache_evict_memory_locked(cache);
    bnet_mutex_unlock(&cache->lock);
}

void bnet_cache_set_disk_limit(bnet_cache_t* cache, size_t bytes) {
    if (!cache) return;
    bnet_mutex_lock(&cache->lock);
    cache->disk_limit = bytes;
    cache_evict_disk_locked(cache);
    bnet_mutex_unlock(&cache->lock);
}

int bnet_cache_default_dir(char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    return bnet_fs_system_path(CACHE_DEFAULT_REL, out, cap) == 0 ? 0 : -1;
}

typedef struct {
    bnet_cache_t* cache;
    int64_t now;
    size_t added;
} scan_ctx_t;

static int scan_dir_cb(const char* name, void* user) {
    scan_ctx_t* ctx = (scan_ctx_t*)user;
    bnet_cache_t* cache = ctx->cache;
    size_t n = strlen(name);
    if (n < 6 || strcmp(name + n - 6, ".cache") != 0) return 0;
    char path[400];
    join_path(path, sizeof(path), cache->disk_dir, name);
    void* raw = NULL;
    size_t len = 0;
    if (bnet_fs_read(path, &raw, &len, 128u * 1024u * 1024u) != 0) return 0;
    char* url = NULL;
    bnet_cache_meta_t meta;
    size_t stored_len = 0;
    if (disk_parse_buffer((const char*)raw, len, 0, &url, &meta, NULL, &stored_len, NULL) != 0) {
        free(raw);
        return 0;
    }
    free(raw);
    if (!url) return 0;
    /* Ensure the filename matches the URL hash (ignore foreign files). */
    char expect[40];
    snprintf(expect, sizeof(expect), "%016llx.cache", (unsigned long long)cache_hash64(url));
    if (strcmp(expect, name) != 0) { free(url); return 0; }
    cache_entry_t** link = cache_find_link_locked(cache, url);
    if (*link) { free(url); return 0; }
    cache_entry_t* e = (cache_entry_t*)calloc(1, sizeof(*e));
    if (!e) { free(url); return 0; }
    e->url = url;
    e->meta = meta;
    e->body = NULL;
    e->body_len = stored_len;
    e->on_disk = 1;
    e->disk_size = len;
    unsigned b = cache_bucket(url);
    e->hnext = cache->buckets[b];
    cache->buckets[b] = e;
    cache_touch_locked(cache, e);
    cache->mem_bytes += entry_mem_cost(e);
    cache->mem_entries++;
    cache->disk_bytes += len;
    cache->disk_entries++;
    ctx->added++;
    return 0;
}

int bnet_cache_set_disk_dir(bnet_cache_t* cache, const char* dir, int readonly) {
    if (!cache) return -1;
    bnet_mutex_lock(&cache->lock);
    cache->disk_enabled = 0;
    cache->readonly = readonly ? 1 : 0;
    cache->disk_dir[0] = '\0';
    if (readonly || !dir || !dir[0]) {
        bnet_mutex_unlock(&cache->lock);
        return 0;
    }
    snprintf(cache->disk_dir, sizeof(cache->disk_dir), "%s", dir);
    cache->disk_enabled = 1;
    scan_ctx_t ctx = { cache, cache_now(cache), 0 };
    (void)bnet_fs_listdir(cache->disk_dir, scan_dir_cb, &ctx);
    bnet_mutex_unlock(&cache->lock);
    return 0;
}

const char* bnet_cache_disk_dir(bnet_cache_t* cache) {
    return cache ? cache->disk_dir : "";
}

void bnet_cache_set_clock(bnet_cache_t* cache, int64_t (*now_fn)(void*), void* user) {
    if (!cache) return;
    bnet_mutex_lock(&cache->lock);
    cache->clock_fn = now_fn;
    cache->clock_user = user;
    bnet_mutex_unlock(&cache->lock);
}

void bnet_cache_clear_memory(bnet_cache_t* cache) {
    if (!cache) return;
    bnet_mutex_lock(&cache->lock);
    for (int b = 0; b < CACHE_BUCKETS; b++) {
        cache_entry_t* e = cache->buckets[b];
        while (e) {
            cache_entry_t* next = e->hnext;
            if (e->on_disk) cache_drop_body_locked(cache, e);
            else cache_remove_entry_locked(cache, e, 0);
            e = next;
        }
    }
    bnet_mutex_unlock(&cache->lock);
}

static int cache_unlink_dir_cb(const char* name, void* user) {
    bnet_cache_t* cache = (bnet_cache_t*)user;
    size_t n = strlen(name);
    if (n < 6 || strcmp(name + n - 6, ".cache") != 0) return 0;
    char path[400];
    join_path(path, sizeof(path), cache->disk_dir, name);
    (void)bnet_fs_unlink(path);
    return 0;
}

void bnet_cache_clear(bnet_cache_t* cache) {
    if (!cache) return;
    bnet_mutex_lock(&cache->lock);
    for (int b = 0; b < CACHE_BUCKETS; b++) {
        cache_entry_t* e = cache->buckets[b];
        while (e) {
            cache_entry_t* next = e->hnext;
            cache_remove_entry_locked(cache, e, 1);
            e = next;
        }
    }
    /* Remove orphaned disk files too. */
    if (cache->disk_dir[0]) (void)bnet_fs_listdir(cache->disk_dir, cache_unlink_dir_cb, cache);
    cache->mem_bytes = 0;
    cache->mem_entries = 0;
    cache->disk_bytes = 0;
    cache->disk_entries = 0;
    bnet_mutex_unlock(&cache->lock);
}

int bnet_cache_evict_disk_to(bnet_cache_t* cache, size_t limit) {
    if (!cache) return -1;
    bnet_mutex_lock(&cache->lock);
    cache->disk_limit = limit;
    cache_evict_disk_locked(cache);
    bnet_mutex_unlock(&cache->lock);
    return 0;
}

/* =========================================================================
 * Put / lookup / update
 * ========================================================================= */

int bnet_cache_put(bnet_cache_t* cache, const char* url,
                   const bnet_cache_meta_t* meta, const uint8_t* body, size_t len) {
    if (!cache || !url || !meta) return -1;
    if (meta->no_store) return -1;
    bnet_mutex_lock(&cache->lock);
    cache_entry_t** link = cache_find_link_locked(cache, url);
    if (*link) cache_remove_entry_locked(cache, *link, 1);
    cache_entry_t* e = (cache_entry_t*)calloc(1, sizeof(*e));
    if (!e) { bnet_mutex_unlock(&cache->lock); return -1; }
    e->url = strdup(url);
    e->meta = *meta;
    e->body_len = len;
    if (len > 0) {
        e->body = (uint8_t*)malloc(len);
        if (!e->body) {
            free(e->url); free(e);
            bnet_mutex_unlock(&cache->lock);
            return -1;
        }
        if (body) memcpy(e->body, body, len);
        else memset(e->body, 0, len);
    }
    unsigned b = cache_bucket(url);
    e->hnext = cache->buckets[b];
    cache->buckets[b] = e;
    cache_touch_locked(cache, e);
    cache->mem_bytes += entry_mem_cost(e);
    cache->mem_entries++;
    if (cache->disk_enabled && !cache->readonly && !meta->memory_only && cache->disk_dir[0]) {
        char path[400];
        size_t fsize = 0;
        if (disk_write_entry(cache, url, meta, e->body, len, path, sizeof(path), &fsize) == 0) {
            e->on_disk = 1;
            e->disk_size = fsize;
            cache->disk_bytes += fsize;
            cache->disk_entries++;
        }
    }
    cache_evict_memory_locked(cache);
    cache_evict_disk_locked(cache);
    bnet_mutex_unlock(&cache->lock);
    return 0;
}

/* Ensures the in-memory entry has its body loaded from disk. */
static int cache_load_body_locked(bnet_cache_t* cache, cache_entry_t* e) {
    if (e->body || e->body_len == 0) return 0;
    if (!e->on_disk) return -1;
    bnet_cache_meta_t m;
    uint8_t* body = NULL;
    size_t blen = 0;
    if (disk_read_entry(cache, e->url, 1, &m, &body, &blen, NULL) != 0) return -1;
    if (!body) { free(body); return -1; }
    if (blen != e->body_len) {
        free(body);
        return -1;
    }
    e->body = body;
    cache->mem_bytes += blen;
    return 0;
}

int bnet_cache_update(bnet_cache_t* cache, const char* url,
                      const bnet_cache_meta_t* meta, int64_t now) {
    (void)now;
    if (!cache || !url || !meta) return -1;
    bnet_mutex_lock(&cache->lock);
    cache_entry_t** link = cache_find_link_locked(cache, url);
    if (!*link) { bnet_mutex_unlock(&cache->lock); return -1; }
    cache_entry_t* e = *link;
    if (e->on_disk && e->body_len > 0 && !e->body) {
        if (cache_load_body_locked(cache, e) != 0) {
            bnet_mutex_unlock(&cache->lock);
            return -1;
        }
    }
    e->meta = *meta;
    if (cache->disk_enabled && !cache->readonly && !meta->memory_only && cache->disk_dir[0]) {
        char path[400];
        size_t fsize = 0;
        if (disk_write_entry(cache, url, meta, e->body, e->body_len, path, sizeof(path), &fsize) == 0) {
            if (e->on_disk) {
                if (cache->disk_bytes >= e->disk_size) cache->disk_bytes -= e->disk_size;
                else cache->disk_bytes = 0;
            } else {
                cache->disk_entries++;
                e->on_disk = 1;
            }
            e->disk_size = fsize;
            cache->disk_bytes += fsize;
        }
    } else if (e->on_disk && meta->memory_only) {
        char path[400];
        cache_entry_path(cache, url, path, sizeof(path));
        (void)bnet_fs_unlink(path);
        if (cache->disk_bytes >= e->disk_size) cache->disk_bytes -= e->disk_size;
        else cache->disk_bytes = 0;
        if (cache->disk_entries > 0) cache->disk_entries--;
        e->on_disk = 0;
        e->disk_size = 0;
    }
    cache_touch_locked(cache, e);
    cache_evict_memory_locked(cache);
    cache_evict_disk_locked(cache);
    bnet_mutex_unlock(&cache->lock);
    return 0;
}

bnet_cache_entry_t* bnet_cache_lookup(bnet_cache_t* cache, const char* url,
                                      int64_t now, int allow_stale) {
    if (!cache || !url) return NULL;
    bnet_mutex_lock(&cache->lock);
    cache_entry_t** link = cache_find_link_locked(cache, url);
    if (!*link && cache->disk_enabled) {
        /* Not in the index: try the disk file directly. */
        bnet_cache_meta_t m;
        uint8_t* body = NULL;
        size_t blen = 0, fsize = 0;
        if (disk_read_entry(cache, url, 1, &m, &body, &blen, &fsize) == 0) {
            cache_entry_t* e = (cache_entry_t*)calloc(1, sizeof(*e));
            if (e && (e->url = strdup(url))) {
                e->meta = m;
                e->body = body;
                e->body_len = blen;
                e->on_disk = 1;
                e->disk_size = fsize;
                unsigned b = cache_bucket(url);
                e->hnext = cache->buckets[b];
                cache->buckets[b] = e;
                cache_touch_locked(cache, e);
                cache->mem_bytes += entry_mem_cost(e);
                cache->mem_entries++;
                cache->disk_bytes += fsize;
                cache->disk_entries++;
                link = cache_find_link_locked(cache, url);
                body = NULL;
            } else {
                free(e ? e->url : NULL);
                free(e);
            }
            free(body);
        }
    }
    cache_entry_t* e = *link;
    if (!e) { bnet_mutex_unlock(&cache->lock); return NULL; }
    int fresh = now < e->meta.fresh_until;
    int usable = 0;
    if (fresh) usable = 1;
    else if (allow_stale == 2) usable = 1;
    else if (allow_stale == 1 && now < e->meta.swr_until) usable = 1;
    if (!usable) { bnet_mutex_unlock(&cache->lock); return NULL; }
    if (!e->body && e->body_len > 0) {
        if (cache_load_body_locked(cache, e) != 0) {
            cache_remove_entry_locked(cache, e, 0);
            bnet_mutex_unlock(&cache->lock);
            return NULL;
        }
    }
    bnet_cache_entry_t* snap = (bnet_cache_entry_t*)calloc(1, sizeof(*snap));
    if (!snap) { bnet_mutex_unlock(&cache->lock); return NULL; }
    snap->meta = e->meta;
    snap->body_len = e->body_len;
    if (e->body_len > 0) {
        snap->body = (uint8_t*)malloc(e->body_len);
        if (!snap->body) {
            free(snap);
            bnet_mutex_unlock(&cache->lock);
            return NULL;
        }
        memcpy(snap->body, e->body, e->body_len);
    }
    cache_touch_locked(cache, e);
    cache_evict_memory_locked(cache);
    bnet_mutex_unlock(&cache->lock);
    return snap;
}

void bnet_cache_entry_release(bnet_cache_entry_t* entry) {
    if (!entry) return;
    free(entry->body);
    free(entry);
}

const bnet_cache_meta_t* bnet_cache_entry_meta(const bnet_cache_entry_t* entry) {
    return entry ? &entry->meta : NULL;
}

const uint8_t* bnet_cache_entry_body(const bnet_cache_entry_t* entry, size_t* out_len) {
    if (out_len) *out_len = entry ? entry->body_len : 0;
    return entry ? entry->body : NULL;
}

int bnet_cache_entry_is_fresh(const bnet_cache_entry_t* entry, int64_t now) {
    return entry && now < entry->meta.fresh_until;
}

int bnet_cache_entry_is_usable_stale(const bnet_cache_entry_t* entry, int64_t now) {
    return entry && !bnet_cache_entry_is_fresh(entry, now) && now < entry->meta.swr_until;
}

void bnet_cache_stats(bnet_cache_t* cache, size_t* mem_bytes, size_t* mem_entries,
                      size_t* disk_bytes, size_t* disk_entries) {
    if (mem_bytes) *mem_bytes = 0;
    if (mem_entries) *mem_entries = 0;
    if (disk_bytes) *disk_bytes = 0;
    if (disk_entries) *disk_entries = 0;
    if (!cache) return;
    bnet_mutex_lock(&cache->lock);
    if (mem_bytes) *mem_bytes = cache->mem_bytes;
    if (mem_entries) *mem_entries = cache->mem_entries;
    if (disk_bytes) *disk_bytes = cache->disk_bytes;
    if (disk_entries) *disk_entries = cache->disk_entries;
    bnet_mutex_unlock(&cache->lock);
}

/* =========================================================================
 * In-flight request coalescing
 * ========================================================================= */

int bnet_cache_inflight_enter(bnet_cache_t* cache, const char* url) {
    if (!cache || !url) return -1;
    bnet_mutex_lock(&cache->lock);
    for (inflight_node_t* n = cache->inflight; n; n = n->next) {
        if (strcmp(n->url, url) == 0) {
            bnet_mutex_unlock(&cache->lock);
            return 2;
        }
    }
    inflight_node_t* n = (inflight_node_t*)calloc(1, sizeof(*n));
    if (!n || !(n->url = strdup(url))) {
        free(n);
        bnet_mutex_unlock(&cache->lock);
        return -1;
    }
    n->next = cache->inflight;
    cache->inflight = n;
    bnet_mutex_unlock(&cache->lock);
    return 1;
}

int bnet_cache_inflight_wait(bnet_cache_t* cache, const char* url, uint64_t timeout_ms) {
    if (!cache || !url) return -1;
    uint64_t deadline = bnet_mono_ms() + timeout_ms;
    bnet_mutex_lock(&cache->lock);
    for (;;) {
        int still = 0;
        for (inflight_node_t* n = cache->inflight; n; n = n->next) {
            if (strcmp(n->url, url) == 0) { still = 1; break; }
        }
        if (!still) break;
        uint64_t now = bnet_mono_ms();
        if (now >= deadline) break;
        uint64_t rem = deadline - now;
        if (rem > 50) rem = 50;
        (void)bnet_cond_timedwait(&cache->cond, &cache->lock, rem);
    }
    bnet_mutex_unlock(&cache->lock);
    return 0;
}

void bnet_cache_inflight_leave(bnet_cache_t* cache, const char* url) {
    if (!cache || !url) return;
    bnet_mutex_lock(&cache->lock);
    inflight_node_t** link = &cache->inflight;
    while (*link) {
        inflight_node_t* n = *link;
        if (strcmp(n->url, url) == 0) {
            *link = n->next;
            free(n->url);
            free(n);
            break;
        }
        link = &n->next;
    }
    bnet_cond_broadcast(&cache->cond);
    bnet_mutex_unlock(&cache->lock);
}
