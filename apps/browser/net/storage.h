#ifndef BROWSER_NET_STORAGE_H
#define BROWSER_NET_STORAGE_H

#include "browser_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Web Storage.
 *  - localStorage: per-origin key/value map, 5 MiB quota per origin, persisted
 *    as <sysdrive>:\system\browser\storage\<origin-hash>.ls (versioned TSV,
 *    atomic temp+rename; memory-only on Live CD).
 *  - sessionStorage: per-tab in-memory map with the same per-origin API and
 *    quota, discarded when the tab closes.
 *  - IndexedDB: P1 hook; the availability flag is consumed by the JS layer
 *    (fake-indexeddb shim owned by the JS/asset agents).
 */
#define BNET_STORAGE_QUOTA_BYTES (5u * 1024u * 1024u)
#define BNET_STORAGE_PERSIST_VERSION 1
#ifndef BNET_HAS_FAKE_INDEXEDDB
#define BNET_HAS_FAKE_INDEXEDDB 0
#endif

typedef struct bnet_storage bnet_storage_t;
typedef struct bnet_session_storage bnet_session_storage_t;

bnet_storage_t* bnet_storage_new(const char* dir);
void bnet_storage_free(bnet_storage_t* storage);
bnet_storage_t* bnet_storage_global(void);
int  bnet_storage_default_dir(char* out, size_t cap);

/* Canonicalises "scheme://host[:port]" (accepts a full URL too, path is
 * ignored). Only http/https have storage; opaque origins return
 * BNET_ERR_INVALID. */
int  bnet_storage_origin_from_url(const char* url, char* out, size_t cap);

/* localStorage: origin may be a canonical origin or any http(s) URL.
 * get: returns 0 and a malloc'd value (free with bnet_free), 1 when missing,
 * or negative on invalid origin.
 * set: returns 0, BNET_ERR_QUOTA when key+value would exceed 5 MiB for the
 * origin, BNET_ERR_INVALID or BNET_ERR_NOMEM. */
int  bnet_storage_local_get(bnet_storage_t* storage, const char* origin,
                            const char* key, char** out_value);
int  bnet_storage_local_set(bnet_storage_t* storage, const char* origin,
                            const char* key, const char* value);
int  bnet_storage_local_remove(bnet_storage_t* storage, const char* origin, const char* key);
int  bnet_storage_local_clear(bnet_storage_t* storage, const char* origin);
int  bnet_storage_local_length(bnet_storage_t* storage, const char* origin, size_t* out_count);
/* Returns malloc'd key array; free with bnet_storage_free_keys. */
int  bnet_storage_local_keys(bnet_storage_t* storage, const char* origin,
                             char*** out_keys, size_t* out_count);
void bnet_storage_free_keys(char** keys, size_t count);
int  bnet_storage_local_used(bnet_storage_t* storage, const char* origin, size_t* out_bytes);
/* Writes all dirty origins now (writes are normally synchronous already). */
int  bnet_storage_flush(bnet_storage_t* storage);
void bnet_storage_clear_all(bnet_storage_t* storage);

/* Global convenience wrappers (JS bindings / browser UI). */
int bnet_local_storage_get(const char* origin, const char* key, char** out_value);
int bnet_local_storage_set(const char* origin, const char* key, const char* value);
int bnet_local_storage_remove(const char* origin, const char* key);
int bnet_local_storage_clear(const char* origin);
int bnet_local_storage_length(const char* origin, size_t* out_count);
int bnet_local_storage_keys(const char* origin, char*** out_keys, size_t* out_count);

/* sessionStorage: independent per-tab in-memory store. */
bnet_session_storage_t* bnet_session_storage_new(void);
void bnet_session_storage_free(bnet_session_storage_t* storage);
int  bnet_session_storage_get(bnet_session_storage_t* storage, const char* origin,
                              const char* key, char** out_value);
int  bnet_session_storage_set(bnet_session_storage_t* storage, const char* origin,
                              const char* key, const char* value);
int  bnet_session_storage_remove(bnet_session_storage_t* storage, const char* origin,
                                 const char* key);
int  bnet_session_storage_clear(bnet_session_storage_t* storage, const char* origin);
int  bnet_session_storage_length(bnet_session_storage_t* storage, const char* origin,
                                 size_t* out_count);
int  bnet_session_storage_keys(bnet_session_storage_t* storage, const char* origin,
                               char*** out_keys, size_t* out_count);

/* IndexedDB feature-detection hook for the JS layer. Defaults to
 * BNET_HAS_FAKE_INDEXEDDB (0 until the JS shim is wired in). */
int  bnet_storage_indexeddb_available(void);
void bnet_storage_set_indexeddb_available(int available);

#ifdef __cplusplus
}
#endif

#endif
