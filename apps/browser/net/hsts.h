#ifndef BROWSER_NET_HSTS_H
#define BROWSER_NET_HSTS_H

#include "browser_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Dynamic HSTS store (RFC 6797) with a small built-in list for the target
 * sites (exact hosts: baidu/bilibili/zhihu/bing and their static/API hosts).
 * Persisted atomically as versioned TSV under <sysdrive>:\system\browser\
 * hsts.txt (memory-only on Live CD). */
typedef struct bnet_hsts_store bnet_hsts_store_t;

typedef struct bnet_hsts_info {
    char    domain[256];
    int     include_subdomains;
    int     builtin;
    int64_t expires;      /* epoch seconds; 0 = builtin / no expiry */
} bnet_hsts_info_t;

bnet_hsts_store_t* bnet_hsts_new(void);
void bnet_hsts_free(bnet_hsts_store_t* store);
/* Lazily created, never freed, persistent global store. */
bnet_hsts_store_t* bnet_hsts_global(void);

/* Returns 1 when http://host must be upgraded to https before use. */
int  bnet_hsts_should_upgrade(bnet_hsts_store_t* store, const char* host);
/* Applies a Strict-Transport-Security header received over HTTPS (pass
 * is_https=1). max-age=0 deletes the dynamic entry. Returns 1 when stored or
 * deleted, 0 when ignored. Persists when persistence is enabled. */
int  bnet_hsts_observe(bnet_hsts_store_t* store, const char* host,
                       const char* header_value, int64_t now, int is_https);
int  bnet_hsts_clear(bnet_hsts_store_t* store);
int  bnet_hsts_delete(bnet_hsts_store_t* store, const char* host);
size_t bnet_hsts_count(bnet_hsts_store_t* store);
int  bnet_hsts_list(bnet_hsts_store_t* store, bnet_hsts_info_t** out_list,
                    size_t* out_count); /* dynamic entries + built-ins */
void bnet_hsts_list_free(bnet_hsts_info_t* list);

int  bnet_hsts_default_path(char* out, size_t cap);
int  bnet_hsts_load(bnet_hsts_store_t* store, const char* path);
int  bnet_hsts_save(bnet_hsts_store_t* store, const char* path);
void bnet_hsts_set_clock(bnet_hsts_store_t* store, int64_t (*now_fn)(void*), void* user);
void bnet_hsts_set_persist(bnet_hsts_store_t* store, int enabled, const char* path);

#ifdef __cplusplus
}
#endif

#endif
