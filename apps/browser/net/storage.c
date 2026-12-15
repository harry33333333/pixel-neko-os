/*
 * Web Storage (B4): localStorage per-origin persisted files and sessionStorage
 * per-tab memory. Same per-origin 5 MiB quota for both.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bnet_platform.h"
#include "policy.h"

#define STORAGE_DEFAULT_REL "system\\browser\\storage"
#define STORAGE_MAX_FILE (8u * 1024u * 1024u)

typedef struct kv_entry {
    char* key;
    char* value;
    struct kv_entry* next;
} kv_entry_t;

typedef struct origin_store {
    char origin[300];
    kv_entry_t* entries;
    size_t used;
    int loaded;
    struct origin_store* next;
} origin_store_t;

struct bnet_storage {
    bnet_mutex_t lock;
    char dir[320];
    int persist;
    int dir_ready;
    origin_store_t* origins;
};

struct bnet_session_storage {
    bnet_storage_t* core;
};

static bnet_mutex_t g_storage_global_lock = BNET_MUTEX_INIT;
static bnet_storage_t* g_storage_global = NULL;
static volatile int g_indexeddb_available = BNET_HAS_FAKE_INDEXEDDB;

static void join_path(char* out, size_t cap, const char* dir, const char* name) {
    size_t n = strlen(dir);
    char sep = '/';
    for (size_t i = 0; i < n; i++) {
        if (dir[i] == '\\') { sep = '\\'; break; }
    }
    if (n > 0 && (dir[n - 1] == '\\' || dir[n - 1] == '/')) {
        snprintf(out, cap, "%s%s", dir, name);
    } else {
        snprintf(out, cap, "%s%c%s", dir, sep, name);
    }
}

int bnet_storage_origin_from_url(const char* url, char* out, size_t cap) {
    if (!out || cap == 0) return BNET_ERR_INVALID;
    out[0] = '\0';
    if (!url) return BNET_ERR_INVALID;
    bnet_url_t u;
    if (bnet_url_parse(url, &u) != BNET_OK) return BNET_ERR_INVALID;
    /* Origin is schemeful and includes a non-default port. */
    int default_port = u.https ? 443 : 80;
    int n;
    if (u.port != default_port)
        n = snprintf(out, cap, "%s://%s:%u", u.scheme, u.host, (unsigned)u.port);
    else
        n = snprintf(out, cap, "%s://%s", u.scheme, u.host);
    if (n <= 0 || (size_t)n >= cap) { out[0] = '\0'; return BNET_ERR_INVALID; }
    return BNET_OK;
}

static int normalize_origin(const char* in, char* out, size_t cap) {
    if (!in || !in[0] || !out || cap == 0) return BNET_ERR_INVALID;
    if (bnet_storage_origin_from_url(in, out, cap) != BNET_OK) return BNET_ERR_INVALID;
    return BNET_OK;
}

static uint64_t fnv1a64(const char* s) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    return h;
}

static void hash_filename(const char* origin, char* out, size_t cap) {
    uint64_t h = fnv1a64(origin);
    snprintf(out, cap, "%016llx.ls", (unsigned long long)h);
}

/* Percent-encoding for TSV fields ('%', TAB, CR, LF and other CTLs). */
static char* tsv_encode(const char* s, size_t len) {
    char* out = (char*)malloc(len * 3 + 1);
    if (!out) return NULL;
    size_t o = 0;
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '%' || c < 0x20 || c == 0x7f) {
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

static void free_origin(origin_store_t* o) {
    if (!o) return;
    kv_entry_t* e = o->entries;
    while (e) {
        kv_entry_t* next = e->next;
        free(e->key);
        free(e->value);
        free(e);
        e = next;
    }
    free(o);
}

static origin_store_t* find_origin(origin_store_t* list, const char* origin) {
    for (origin_store_t* o = list; o; o = o->next) {
        if (strcmp(o->origin, origin) == 0) return o;
    }
    return NULL;
}

static kv_entry_t* find_entry(origin_store_t* o, const char* key) {
    for (kv_entry_t* e = o->entries; e; e = e->next) {
        if (strcmp(e->key, key) == 0) return e;
    }
    return NULL;
}

static void origin_file_path(bnet_storage_t* s, const char* origin, char* out, size_t cap) {
    char name[64];
    hash_filename(origin, name, sizeof(name));
    join_path(out, cap, s->dir, name);
}

static void origin_load(bnet_storage_t* s, origin_store_t* o) {
    if (o->loaded || !s->persist) { o->loaded = 1; return; }
    o->loaded = 1;
    char path[420];
    origin_file_path(s, o->origin, path, sizeof(path));
    void* raw = NULL;
    size_t len = 0;
    if (bnet_fs_read(path, &raw, &len, STORAGE_MAX_FILE) != 0) return;
    char* text = (char*)raw;
    size_t pos = 0;
    int saw_header = 0, origin_ok = 0;
    while (pos < len) {
        char* line = text + pos;
        char* nl = (char*)memchr(line, '\n', len - pos);
        if (nl) { *nl = '\0'; pos = (size_t)(nl - text) + 1; }
        else pos = len;
        size_t ll = strlen(line);
        while (ll > 0 && line[ll - 1] == '\r') line[--ll] = '\0';
        if (line[0] == '\0') continue;
        if (line[0] == '#') {
            if (strncmp(line, "# NekoBrowse localStorage v1", 28) == 0) {
                saw_header = 1;
            } else if (strncmp(line, "# origin ", 9) == 0) {
                char* dec = tsv_decode(line + 9);
                if (dec && strcmp(dec, o->origin) == 0) origin_ok = 1;
                free(dec);
            }
            continue;
        }
        if (!saw_header || !origin_ok) continue;
        char* tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        char* key = tsv_decode(line);
        char* val = tsv_decode(tab + 1);
        if (!key || !val) { free(key); free(val); continue; }
        size_t add = strlen(key) + strlen(val);
        kv_entry_t* old = find_entry(o, key);
        if (old) {
            o->used -= strlen(old->key) + strlen(old->value);
            free(old->value);
            old->value = val;
            free(key);
            o->used += strlen(old->key) + strlen(old->value);
        } else if (o->used + add <= BNET_STORAGE_QUOTA_BYTES) {
            kv_entry_t* e = (kv_entry_t*)calloc(1, sizeof(*e));
            if (!e) { free(key); free(val); continue; }
            e->key = key;
            e->value = val;
            e->next = o->entries;
            o->entries = e;
            o->used += add;
        } else {
            free(key); free(val);
        }
    }
    free(raw);
}

static int origin_save(bnet_storage_t* s, origin_store_t* o) {
    if (!s->persist) return 0;
    if (bnet_fs_is_readonly()) return 0; /* Live CD: memory only */
    char path[420];
    origin_file_path(s, o->origin, path, sizeof(path));
    char* e_origin = tsv_encode(o->origin, strlen(o->origin));
    if (!e_origin) return -1;
    size_t cap = strlen(o->origin) * 3 + 64;
    for (kv_entry_t* e = o->entries; e; e = e->next) {
        cap += strlen(e->key) * 3 + strlen(e->value) * 3 + 2;
    }
    char* buf = (char*)malloc(cap + 64);
    if (!buf) { free(e_origin); return -1; }
    int n = snprintf(buf, cap + 64, "# NekoBrowse localStorage v1\n# origin %s\n", e_origin);
    free(e_origin);
    if (n <= 0) { free(buf); return -1; }
    size_t len = (size_t)n;
    for (kv_entry_t* e = o->entries; e; e = e->next) {
        char* ek = tsv_encode(e->key, strlen(e->key));
        char* ev = tsv_encode(e->value, strlen(e->value));
        if (!ek || !ev) { free(ek); free(ev); continue; }
        size_t need = strlen(ek) + strlen(ev) + 2;
        if (len + need + 1 > cap + 64) {
            size_t ncap = (len + need + 1) * 2;
            char* nb = (char*)realloc(buf, ncap);
            if (!nb) { free(ek); free(ev); break; }
            buf = nb;
            cap = ncap - 64;
        }
        memcpy(buf + len, ek, strlen(ek)); len += strlen(ek);
        buf[len++] = '\t';
        memcpy(buf + len, ev, strlen(ev)); len += strlen(ev);
        buf[len++] = '\n';
        free(ek); free(ev);
    }
    int rc = bnet_fs_write_atomic(path, buf, len);
    free(buf);
    return rc;
}

static origin_store_t* get_origin_locked(bnet_storage_t* s, const char* origin, int create) {
    (void)create;
    origin_store_t* o = find_origin(s->origins, origin);
    if (o) { origin_load(s, o); return o; }
    /* Create an in-memory node even for reads so the persisted file can be
     * loaded lazily on first access. */
    o = (origin_store_t*)calloc(1, sizeof(*o));
    if (!o) return NULL;
    snprintf(o->origin, sizeof(o->origin), "%s", origin);
    o->next = s->origins;
    s->origins = o;
    origin_load(s, o);
    return o;
}

static int core_get(bnet_storage_t* s, const char* origin_in, const char* key, char** out_value) {
    if (out_value) *out_value = NULL;
    if (!s || !origin_in || !key) return BNET_ERR_INVALID;
    char origin[300];
    if (normalize_origin(origin_in, origin, sizeof(origin)) != BNET_OK) return BNET_ERR_INVALID;
    bnet_mutex_lock(&s->lock);
    origin_store_t* o = get_origin_locked(s, origin, 0);
    kv_entry_t* e = o ? find_entry(o, key) : NULL;
    int rc;
    if (!e) {
        rc = 1;
    } else {
        char* copy = strdup(e->value);
        if (!copy) rc = BNET_ERR_NOMEM;
        else { if (out_value) *out_value = copy; else free(copy); rc = 0; }
    }
    bnet_mutex_unlock(&s->lock);
    return rc;
}

static int core_set(bnet_storage_t* s, const char* origin_in, const char* key, const char* value) {
    if (!s || !origin_in || !key || !value) return BNET_ERR_INVALID;
    char origin[300];
    if (normalize_origin(origin_in, origin, sizeof(origin)) != BNET_OK) return BNET_ERR_INVALID;
    size_t klen = strlen(key), vlen = strlen(value);
    bnet_mutex_lock(&s->lock);
    origin_store_t* o = get_origin_locked(s, origin, 1);
    if (!o) { bnet_mutex_unlock(&s->lock); return BNET_ERR_NOMEM; }
    kv_entry_t* e = find_entry(o, key);
    size_t old_total = e ? strlen(e->key) + strlen(e->value) : 0;
    size_t new_total = klen + vlen;
    if (o->used - old_total + new_total > BNET_STORAGE_QUOTA_BYTES) {
        bnet_mutex_unlock(&s->lock);
        return BNET_ERR_QUOTA;
    }
    char* vcopy = strdup(value);
    if (!vcopy) { bnet_mutex_unlock(&s->lock); return BNET_ERR_NOMEM; }
    if (e) {
        free(e->value);
        e->value = vcopy;
        o->used = o->used - old_total + new_total;
    } else {
        kv_entry_t* ne = (kv_entry_t*)calloc(1, sizeof(*ne));
        char* kcopy = strdup(key);
        if (!ne || !kcopy) {
            free(ne); free(kcopy); free(vcopy);
            bnet_mutex_unlock(&s->lock);
            return BNET_ERR_NOMEM;
        }
        ne->key = kcopy;
        ne->value = vcopy;
        ne->next = o->entries;
        o->entries = ne;
        o->used += new_total;
    }
    (void)origin_save(s, o);
    bnet_mutex_unlock(&s->lock);
    return 0;
}

static int core_remove(bnet_storage_t* s, const char* origin_in, const char* key) {
    if (!s || !origin_in || !key) return BNET_ERR_INVALID;
    char origin[300];
    if (normalize_origin(origin_in, origin, sizeof(origin)) != BNET_OK) return BNET_ERR_INVALID;
    bnet_mutex_lock(&s->lock);
    origin_store_t* o = get_origin_locked(s, origin, 0);
    if (!o) { bnet_mutex_unlock(&s->lock); return 1; }
    kv_entry_t** link = &o->entries;
    int removed = 0;
    while (*link) {
        kv_entry_t* e = *link;
        if (strcmp(e->key, key) == 0) {
            *link = e->next;
            o->used -= strlen(e->key) + strlen(e->value);
            free(e->key); free(e->value); free(e);
            removed = 1;
            break;
        }
        link = &e->next;
    }
    if (removed) (void)origin_save(s, o);
    bnet_mutex_unlock(&s->lock);
    return removed ? 0 : 1;
}

static int core_clear(bnet_storage_t* s, const char* origin_in) {
    if (!s || !origin_in) return BNET_ERR_INVALID;
    char origin[300];
    if (normalize_origin(origin_in, origin, sizeof(origin)) != BNET_OK) return BNET_ERR_INVALID;
    bnet_mutex_lock(&s->lock);
    origin_store_t* o = get_origin_locked(s, origin, 0);
    if (o) {
        kv_entry_t* e = o->entries;
        while (e) {
            kv_entry_t* next = e->next;
            free(e->key); free(e->value); free(e);
            e = next;
        }
        o->entries = NULL;
        o->used = 0;
        (void)origin_save(s, o);
    }
    bnet_mutex_unlock(&s->lock);
    return 0;
}

static int core_length(bnet_storage_t* s, const char* origin_in, size_t* out_count) {
    if (out_count) *out_count = 0;
    if (!s || !origin_in || !out_count) return BNET_ERR_INVALID;
    char origin[300];
    if (normalize_origin(origin_in, origin, sizeof(origin)) != BNET_OK) return BNET_ERR_INVALID;
    bnet_mutex_lock(&s->lock);
    origin_store_t* o = get_origin_locked(s, origin, 0);
    size_t n = 0;
    if (o) for (kv_entry_t* e = o->entries; e; e = e->next) n++;
    bnet_mutex_unlock(&s->lock);
    *out_count = n;
    return 0;
}

static int core_keys(bnet_storage_t* s, const char* origin_in, char*** out_keys, size_t* out_count) {
    if (!out_keys || !out_count) return BNET_ERR_INVALID;
    *out_keys = NULL;
    *out_count = 0;
    if (!s || !origin_in) return BNET_ERR_INVALID;
    char origin[300];
    if (normalize_origin(origin_in, origin, sizeof(origin)) != BNET_OK) return BNET_ERR_INVALID;
    bnet_mutex_lock(&s->lock);
    origin_store_t* o = get_origin_locked(s, origin, 0);
    size_t n = 0;
    if (o) for (kv_entry_t* e = o->entries; e; e = e->next) n++;
    if (n == 0) { bnet_mutex_unlock(&s->lock); return 0; }
    char** keys = (char**)calloc(n, sizeof(char*));
    if (!keys) { bnet_mutex_unlock(&s->lock); return BNET_ERR_NOMEM; }
    size_t k = 0;
    for (kv_entry_t* e = o->entries; e && k < n; e = e->next) {
        keys[k] = strdup(e->key);
        if (!keys[k]) {
            for (size_t j = 0; j < k; j++) free(keys[j]);
            free(keys);
            bnet_mutex_unlock(&s->lock);
            return BNET_ERR_NOMEM;
        }
        k++;
    }
    bnet_mutex_unlock(&s->lock);
    *out_keys = keys;
    *out_count = k;
    return 0;
}

static int core_used(bnet_storage_t* s, const char* origin_in, size_t* out_bytes) {
    if (out_bytes) *out_bytes = 0;
    if (!s || !origin_in || !out_bytes) return BNET_ERR_INVALID;
    char origin[300];
    if (normalize_origin(origin_in, origin, sizeof(origin)) != BNET_OK) return BNET_ERR_INVALID;
    bnet_mutex_lock(&s->lock);
    origin_store_t* o = get_origin_locked(s, origin, 0);
    if (out_bytes) *out_bytes = o ? o->used : 0;
    bnet_mutex_unlock(&s->lock);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Public localStorage / sessionStorage API                                  */
/* ------------------------------------------------------------------------- */

int bnet_storage_default_dir(char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    return bnet_fs_system_path(STORAGE_DEFAULT_REL, out, cap) == 0 ? 0 : -1;
}

static bnet_storage_t* core_new(const char* dir, int persist) {
    bnet_storage_t* s = (bnet_storage_t*)calloc(1, sizeof(*s));
    if (!s) return NULL;
    bnet_mutex_init(&s->lock);
    s->persist = persist ? 1 : 0;
    if (dir && dir[0]) {
        snprintf(s->dir, sizeof(s->dir), "%s", dir);
    } else if (persist) {
        if (bnet_storage_default_dir(s->dir, sizeof(s->dir)) != 0) s->dir[0] = '\0';
    }
    return s;
}

bnet_storage_t* bnet_storage_new(const char* dir) {
    return core_new(dir, 1);
}

void bnet_storage_free(bnet_storage_t* storage) {
    if (!storage) return;
    origin_store_t* o = storage->origins;
    while (o) {
        origin_store_t* next = o->next;
        free_origin(o);
        o = next;
    }
    bnet_mutex_destroy(&storage->lock);
    free(storage);
}

bnet_storage_t* bnet_storage_global(void) {
    bnet_mutex_lock(&g_storage_global_lock);
    if (!g_storage_global) g_storage_global = bnet_storage_new(NULL);
    bnet_storage_t* s = g_storage_global;
    bnet_mutex_unlock(&g_storage_global_lock);
    return s;
}

int bnet_storage_local_get(bnet_storage_t* storage, const char* origin,
                           const char* key, char** out_value) {
    return core_get(storage, origin, key, out_value);
}

int bnet_storage_local_set(bnet_storage_t* storage, const char* origin,
                           const char* key, const char* value) {
    return core_set(storage, origin, key, value);
}

int bnet_storage_local_remove(bnet_storage_t* storage, const char* origin, const char* key) {
    return core_remove(storage, origin, key);
}

int bnet_storage_local_clear(bnet_storage_t* storage, const char* origin) {
    return core_clear(storage, origin);
}

int bnet_storage_local_length(bnet_storage_t* storage, const char* origin, size_t* out_count) {
    return core_length(storage, origin, out_count);
}

int bnet_storage_local_keys(bnet_storage_t* storage, const char* origin,
                            char*** out_keys, size_t* out_count) {
    return core_keys(storage, origin, out_keys, out_count);
}

void bnet_storage_free_keys(char** keys, size_t count) {
    if (!keys) return;
    for (size_t i = 0; i < count; i++) free(keys[i]);
    free(keys);
}

int bnet_storage_local_used(bnet_storage_t* storage, const char* origin, size_t* out_bytes) {
    return core_used(storage, origin, out_bytes);
}

typedef struct {
    bnet_storage_t* s;
    int rc;
} flush_ctx_t;

static int flush_dir_cb(const char* name, void* user) {
    flush_ctx_t* ctx = (flush_ctx_t*)user;
    size_t n = strlen(name);
    if (n < 3 || strcmp(name + n - 3, ".ls") != 0) return 0;
    char path[420];
    join_path(path, sizeof(path), ctx->s->dir, name);
    if (bnet_fs_unlink(path) != 0 && ctx->rc == 0) ctx->rc = -1;
    return 0;
}

int bnet_storage_flush(bnet_storage_t* storage) {
    if (!storage) return -1;
    bnet_mutex_lock(&storage->lock);
    if (storage->persist) {
        int rc = 0;
        for (origin_store_t* o = storage->origins; o; o = o->next) {
            if (origin_save(storage, o) != 0) rc = -1;
        }
        bnet_mutex_unlock(&storage->lock);
        return rc;
    }
    bnet_mutex_unlock(&storage->lock);
    return 0;
}

void bnet_storage_clear_all(bnet_storage_t* storage) {
    if (!storage) return;
    bnet_mutex_lock(&storage->lock);
    origin_store_t* o = storage->origins;
    while (o) {
        origin_store_t* next = o->next;
        free_origin(o);
        o = next;
    }
    storage->origins = NULL;
    if (storage->persist && storage->dir[0] && !bnet_fs_is_readonly()) {
        flush_ctx_t ctx = { storage, 0 };
        (void)bnet_fs_listdir(storage->dir, flush_dir_cb, &ctx);
    }
    bnet_mutex_unlock(&storage->lock);
}

int bnet_local_storage_get(const char* origin, const char* key, char** out_value) {
    return core_get(bnet_storage_global(), origin, key, out_value);
}
int bnet_local_storage_set(const char* origin, const char* key, const char* value) {
    return core_set(bnet_storage_global(), origin, key, value);
}
int bnet_local_storage_remove(const char* origin, const char* key) {
    return core_remove(bnet_storage_global(), origin, key);
}
int bnet_local_storage_clear(const char* origin) {
    return core_clear(bnet_storage_global(), origin);
}
int bnet_local_storage_length(const char* origin, size_t* out_count) {
    return core_length(bnet_storage_global(), origin, out_count);
}
int bnet_local_storage_keys(const char* origin, char*** out_keys, size_t* out_count) {
    return core_keys(bnet_storage_global(), origin, out_keys, out_count);
}

/* sessionStorage: per-tab memory-only core. */

bnet_session_storage_t* bnet_session_storage_new(void) {
    bnet_session_storage_t* ss = (bnet_session_storage_t*)calloc(1, sizeof(*ss));
    if (!ss) return NULL;
    ss->core = core_new(NULL, 0);
    if (!ss->core) { free(ss); return NULL; }
    return ss;
}

void bnet_session_storage_free(bnet_session_storage_t* storage) {
    if (!storage) return;
    bnet_storage_free(storage->core);
    free(storage);
}

int bnet_session_storage_get(bnet_session_storage_t* storage, const char* origin,
                             const char* key, char** out_value) {
    return storage ? core_get(storage->core, origin, key, out_value) : BNET_ERR_INVALID;
}
int bnet_session_storage_set(bnet_session_storage_t* storage, const char* origin,
                             const char* key, const char* value) {
    return storage ? core_set(storage->core, origin, key, value) : BNET_ERR_INVALID;
}
int bnet_session_storage_remove(bnet_session_storage_t* storage, const char* origin,
                                const char* key) {
    return storage ? core_remove(storage->core, origin, key) : BNET_ERR_INVALID;
}
int bnet_session_storage_clear(bnet_session_storage_t* storage, const char* origin) {
    return storage ? core_clear(storage->core, origin) : BNET_ERR_INVALID;
}
int bnet_session_storage_length(bnet_session_storage_t* storage, const char* origin,
                                size_t* out_count) {
    return storage ? core_length(storage->core, origin, out_count) : BNET_ERR_INVALID;
}
int bnet_session_storage_keys(bnet_session_storage_t* storage, const char* origin,
                              char*** out_keys, size_t* out_count) {
    return storage ? core_keys(storage->core, origin, out_keys, out_count) : BNET_ERR_INVALID;
}

int bnet_storage_indexeddb_available(void) {
    return __atomic_load_n(&g_indexeddb_available, __ATOMIC_ACQUIRE) ? 1 : 0;
}

void bnet_storage_set_indexeddb_available(int available) {
    __atomic_store_n(&g_indexeddb_available, available ? 1 : 0, __ATOMIC_RELEASE);
}
