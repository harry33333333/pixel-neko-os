#ifndef BROWSER_NET_POLICY_H
#define BROWSER_NET_POLICY_H

#include "browser_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Resource types and request priorities                                     */
/* ------------------------------------------------------------------------- */
typedef enum {
    BNET_RT_DOCUMENT   = 0,
    BNET_RT_STYLESHEET = 1,
    BNET_RT_SCRIPT     = 2,
    BNET_RT_IMAGE      = 3,
    BNET_RT_FONT       = 4,
    BNET_RT_XHR        = 5,
    BNET_RT_MEDIA      = 6,
    BNET_RT_BEACON     = 7,
    BNET_RT_FRAME      = 8,
    BNET_RT_WORKER     = 9,
    BNET_RT_OTHER      = 10
} bnet_resource_type_t;

/* Lower numeric value = higher priority. Main document > CSS > sync JS >
 * font > first-screen images > everything else > beacons. */
typedef enum {
    BNET_PRIO_MAIN_DOCUMENT  = 0,
    BNET_PRIO_STYLESHEET     = 1,
    BNET_PRIO_SYNC_SCRIPT    = 2,
    BNET_PRIO_FONT           = 3,
    BNET_PRIO_IMAGE_FIRST    = 4,
    BNET_PRIO_OTHER          = 5,
    BNET_PRIO_BEACON         = 6
} bnet_priority_t;

int bnet_priority_for_resource(int resource_type);

/* ------------------------------------------------------------------------- */
/* Origins, sites and SameSite helpers                                       */
/* ------------------------------------------------------------------------- */
/* Serialises "scheme://host[:port]" (default ports omitted, lowercase scheme
 * and host). Returns BNET_OK or BNET_ERR_INVALID for opaque origins. */
int  bnet_origin_serialize(const char* url, char* out, size_t cap);
int  bnet_origin_equal(const char* origin_a, const char* origin_b);
/* True when both URLs parse as http(s) and share scheme, host and port. */
int  bnet_urls_same_origin(const char* url_a, const char* url_b);
/* Schemeful site: "scheme://registrable-domain" (IP/single-label hosts are
 * used as-is). Returns BNET_OK or BNET_ERR_INVALID. */
int  bnet_site_for_url(const char* url, char* out, size_t cap);
/* Serialised site strings are compared case-insensitively. */
int  bnet_sites_equal(const char* site_a, const char* site_b);
int  bnet_urls_same_site(const char* url_a, const char* url_b);

/* ------------------------------------------------------------------------- */
/* Referrer-Policy                                                           */
/* ------------------------------------------------------------------------- */
typedef enum {
    BNET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN = 0, /* default */
    BNET_REFERRER_NO_REFERRER = 1,
    BNET_REFERRER_NO_REFERRER_WHEN_DOWNGRADE = 2,
    BNET_REFERRER_ORIGIN = 3,
    BNET_REFERRER_ORIGIN_WHEN_CROSS_ORIGIN = 4,
    BNET_REFERRER_SAME_ORIGIN = 5,
    BNET_REFERRER_STRICT_ORIGIN = 6,
    BNET_REFERRER_UNSAFE_URL = 7
} bnet_referrer_policy_t;

/* Parses a Referrer-Policy header (possibly a comma separated list; the last
 * valid token wins). Unknown/empty input returns the default policy. */
int         bnet_referrer_policy_parse(const char* header);
const char* bnet_referrer_policy_name(int policy);
/* Generates the Referer header value for a request from document_url to
 * target_url. Returns 0 (out may be empty) or negative for invalid input. */
int bnet_referrer_generate(int policy, const char* document_url,
                           const char* target_url, char* out, size_t cap);

/* ------------------------------------------------------------------------- */
/* Mixed content                                                             */
/* ------------------------------------------------------------------------- */
#define BNET_MIXED_ALLOW   0
#define BNET_MIXED_UPGRADE 1
#define BNET_MIXED_BLOCK   2
/* Applies the browser mixed-content policy to a request from page_url for
 * resource_url of type resource_type. For UPGRADE, out_url receives the
 * https:// version (otherwise the unchanged/allowed URL). Returns
 * BNET_MIXED_* or negative on invalid input. Images/media are upgraded,
 * scripts/stylesheets/XHR/fonts/frames/workers/beacons are blocked. */
int bnet_mixed_content_action(const char* page_url, const char* resource_url,
                              int resource_type, char* out_url, size_t out_cap);
const char* bnet_mixed_content_action_name(int action);

/* ------------------------------------------------------------------------- */
/* User-Agent, Accept and language                                          */
/* ------------------------------------------------------------------------- */
#define BNET_UA_MODE_CHROMIUM_NEKO 0 /* default: Chromium-compatible + NekoBrowse/3.0 */
#define BNET_UA_MODE_NEKO_ONLY     1 /* pure NekoBrowse/3.0 */
#define BNET_CHROME_VERSION        "140.0.0.0"
int         bnet_user_agent_mode(void);
void        bnet_set_user_agent_mode(int mode);
const char* bnet_user_agent_for_mode(int mode);
/* Current UA string; navigator.userAgent must use this same value. */
const char* bnet_user_agent(void);
const char* bnet_platform_name(void);      /* "Linux x86_64" */
const char* bnet_accept_language(void);    /* "zh-CN,zh;q=0.9,en;q=0.8" */
const char* bnet_accept_for_resource(int resource_type);
/* Case-insensitive comma-separated token test ("close" in "keep-alive, close"). */
int bnet_header_has_token(const char* value, const char* token);

/* ------------------------------------------------------------------------- */
/* Cache modes (values stored in bnet_request_t.cache_mode)                  */
/* ------------------------------------------------------------------------- */
#define BNET_CACHE_MODE_DEFAULT        0
#define BNET_CACHE_MODE_NO_STORE       1 /* skip read and write */
#define BNET_CACHE_MODE_RELOAD         2 /* normal reload: revalidate validators */
#define BNET_CACHE_MODE_BYPASS         3 /* skip read and write (Ctrl+F5) */
#define BNET_CACHE_MODE_ONLY_IF_CACHED 4 /* back/forward: cache only */

/* Values stored in bnet_request_t.cache_status */
#define BNET_CACHE_STATUS_NONE        0
#define BNET_CACHE_STATUS_MISS        1
#define BNET_CACHE_STATUS_HIT         2
#define BNET_CACHE_STATUS_REVALIDATED 3
#define BNET_CACHE_STATUS_STALE       4
#define BNET_CACHE_STATUS_BYPASS      5

/* Values stored in bnet_request_t.cors_mode */
#define BNET_CORS_MODE_NO_CORS   0
#define BNET_CORS_MODE_CORS      1
#define BNET_CORS_MODE_SAME_ORIGIN 2
/* Values stored in bnet_request_t.credentials_mode */
#define BNET_CRED_OMIT       0
#define BNET_CRED_SAME_ORIGIN 1
#define BNET_CRED_INCLUDE    2

/* ------------------------------------------------------------------------- */
/* Per-tab request/memory limiter and breaker                                */
/* ------------------------------------------------------------------------- */
#define BNET_LIMITER_DEFAULT_REQUESTS   512u
#define BNET_LIMITER_DEFAULT_CONCURRENT 16u
#define BNET_LIMITER_DEFAULT_MEMORY     (256u * 1024u * 1024u)

typedef struct bnet_limiter bnet_limiter_t;
typedef void (*bnet_limiter_trip_fn)(void* user, const char* reason,
                                     uint64_t value, uint64_t limit);
bnet_limiter_t* bnet_limiter_new(uint32_t max_requests, uint32_t max_concurrent,
                                 uint64_t max_memory);
bnet_limiter_t* bnet_limiter_new_default(void);
void bnet_limiter_free(bnet_limiter_t* limiter);
void bnet_limiter_set_hook(bnet_limiter_t* limiter, bnet_limiter_trip_fn fn, void* user);
/* Accounts one started request. Returns 0 or BNET_ERR_LIMIT when the breaker
 * is tripped / concurrency is exhausted. */
int  bnet_limiter_begin(bnet_limiter_t* limiter, int priority);
/* Accounts completion of a request and adds its buffered bytes to memory. */
void bnet_limiter_end(bnet_limiter_t* limiter, uint64_t bytes);
void bnet_limiter_add_memory(bnet_limiter_t* limiter, uint64_t bytes);
int  bnet_limiter_tripped(const bnet_limiter_t* limiter);
const char* bnet_limiter_message(const bnet_limiter_t* limiter);
void bnet_limiter_reset(bnet_limiter_t* limiter);
void bnet_limiter_stats(const bnet_limiter_t* limiter, uint32_t* requests,
                        uint32_t* concurrent, uint64_t* memory);

#ifdef __cplusplus
}
#endif

#endif
