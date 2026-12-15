#ifndef BROWSER_NET_CACHE_H
#define BROWSER_NET_CACHE_H

#include "browser_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * HTTP cache: 64 MiB in-memory LRU + optional disk directory (512 MiB cap,
 * <sysdrive>:\system\browser\cache\, memory-only on Live CD). Entries are
 * content-decoded bodies keyed by URL; Cache-Control / Expires freshness,
 * ETag / Last-Modified validators for conditional requests and 304 reuse,
 * stale-while-revalidate (served stale inside the window), and in-flight
 * request coalescing are handled here. Callers integrate through bnet_fetch
 * or the bnet_cache_* API directly.
 */
#define BNET_CACHE_DEFAULT_MEMORY (64u * 1024u * 1024u)
#define BNET_CACHE_DEFAULT_DISK   (512u * 1024u * 1024u)

typedef struct bnet_cache_control {
    int     has_max_age;
    int64_t max_age;
    int     has_stale_while_revalidate;
    int64_t stale_while_revalidate;
    int     no_cache;
    int     no_store;
    int     immutable;
    int     must_revalidate;
    int     proxy_revalidate;
    int     is_public;
    int     is_private;
} bnet_cache_control_t;

/* Parses a Cache-Control header value (comma separated directives, optional
 * quoted delta-seconds). Unknown directives are ignored. Returns 0 or -1. */
int bnet_cache_parse_cache_control(const char* value, bnet_cache_control_t* out);

typedef struct bnet_cache_meta {
    int      status;
    char     content_type[256];
    char     etag[256];
    char     last_modified[128];
    int64_t  date;          /* Date header epoch, or 0 */
    int64_t  expires;       /* Expires header epoch, or 0 */
    int64_t  stored_at;     /* response time (epoch) */
    int64_t  fresh_until;   /* end of freshness lifetime (epoch) */
    int64_t  swr_until;     /* end of stale-while-revalidate window (epoch) */
    int      no_cache;
    int      must_revalidate;
    int      immutable;
    int      is_private;
    int      memory_only;   /* never written to disk (private responses) */
    int      no_store;
} bnet_cache_meta_t;

/* Builds cache metadata from response headers. Returns 1 when the response is
 * storable, 0 when it must not be cached (no-store, status, missing body). */
int bnet_cache_meta_from_response(bnet_cache_meta_t* meta, int status,
                                  const char* cache_control, const char* expires,
                                  const char* date, const char* etag,
                                  const char* last_modified, const char* content_type,
                                  int64_t now);
/* Recomputes freshness from new headers after a 304 (keeps validators when the
 * 304 omits them). */
void bnet_cache_meta_refresh(bnet_cache_meta_t* meta, const char* cache_control,
                             const char* expires, const char* date,
                             const char* etag, const char* last_modified,
                             int64_t now);
int bnet_cache_meta_has_validator(const bnet_cache_meta_t* meta);

typedef struct bnet_cache bnet_cache_t;
typedef struct bnet_cache_entry bnet_cache_entry_t;

bnet_cache_t* bnet_cache_new(void);
void bnet_cache_free(bnet_cache_t* cache);
/* Lazily created global cache configured with default dirs (disk disabled on
 * Live CD). Never freed. */
bnet_cache_t* bnet_cache_global(void);

void   bnet_cache_set_memory_limit(bnet_cache_t* cache, size_t bytes);
void   bnet_cache_set_disk_limit(bnet_cache_t* cache, size_t bytes);
/* Enables the disk cache at dir. readonly nonzero keeps everything in memory.
 * Existing files are scanned into the disk LRU index. Returns 0 or -1. */
int    bnet_cache_set_disk_dir(bnet_cache_t* cache, const char* dir, int readonly);
const char* bnet_cache_disk_dir(bnet_cache_t* cache);
void   bnet_cache_set_clock(bnet_cache_t* cache, int64_t (*now_fn)(void*), void* user);
int    bnet_cache_default_dir(char* out, size_t cap);

void   bnet_cache_clear(bnet_cache_t* cache);       /* drop memory + disk files */
void   bnet_cache_clear_memory(bnet_cache_t* cache);
int    bnet_cache_evict_disk_to(bnet_cache_t* cache, size_t limit); /* testing/tuning */

/* Stores/replaces an entry (only when bnet_cache_meta_from_response accepted
 * it). The body is copied. Returns 0 or negative. */
int    bnet_cache_put(bnet_cache_t* cache, const char* url,
                      const bnet_cache_meta_t* meta, const uint8_t* body, size_t len);
/* Updates metadata for an existing URL (e.g. after 304), refreshing LRU and
 * disk copy. Returns 0 or negative when absent. */
int    bnet_cache_update(bnet_cache_t* cache, const char* url,
                         const bnet_cache_meta_t* meta, int64_t now);
/* Returns a malloc'd snapshot entry (release with bnet_cache_entry_release).
 * allow_stale: 0 = fresh entries only; 1 = also stale entries inside their
 * stale-while-revalidate window; 2 = any cached entry (ONLY_IF_CACHED /
 * validator lookup). Entry is loaded from disk on a memory miss. */
bnet_cache_entry_t* bnet_cache_lookup(bnet_cache_t* cache, const char* url,
                                      int64_t now, int allow_stale);
void   bnet_cache_entry_release(bnet_cache_entry_t* entry);
const bnet_cache_meta_t* bnet_cache_entry_meta(const bnet_cache_entry_t* entry);
const uint8_t* bnet_cache_entry_body(const bnet_cache_entry_t* entry, size_t* out_len);
int    bnet_cache_entry_is_fresh(const bnet_cache_entry_t* entry, int64_t now);
int    bnet_cache_entry_is_usable_stale(const bnet_cache_entry_t* entry, int64_t now);

/* In-flight coalescing: enter() returns 1 for the owner, 2 when another
 * thread is already fetching the same URL, negative on error. Waiters call
 * wait() (bounded by timeout_ms) and then retry lookup/enter. The owner must
 * call leave() on every path after entering. */
int    bnet_cache_inflight_enter(bnet_cache_t* cache, const char* url);
int    bnet_cache_inflight_wait(bnet_cache_t* cache, const char* url, uint64_t timeout_ms);
void   bnet_cache_inflight_leave(bnet_cache_t* cache, const char* url);

void   bnet_cache_stats(bnet_cache_t* cache, size_t* mem_bytes, size_t* mem_entries,
                        size_t* disk_bytes, size_t* disk_entries);

#ifdef __cplusplus
}
#endif

#endif
