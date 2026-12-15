/* Neko Browse v3 persistent browser settings (system\browser\settings.ini).
 *
 * Pure C: parsing/serialising and getters do not touch the OS.  The shell
 * entry supplies bsettings_io_t callbacks backed by bsys_read_file /
 * bsys_write_file.  Renderer, network and JS layers query settings through
 * the getters below (or receive a snapshot in their tab configuration).
 */
#ifndef BUI_BSETTINGS_H
#define BUI_BSETTINGS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BUA_COMPAT 0   /* Chromium-compatible UA + NekoBrowse/3.0 token (default) */
#define BUA_NEKO   1   /* pure NekoBrowse/3.0 UA */

#define BSEARCH_BAIDU 0
#define BSEARCH_BING  1
#define BSEARCH_COUNT 2

#define BCOOKIE_ALLOW_THIRD 0  /* allow SameSite=None; Secure third-party cookies */
#define BCOOKIE_BLOCK_THIRD 1  /* block all cookies on cross-site subresource requests */

#define BZOOM_MIN 50
#define BZOOM_MAX 200
#define BZOOM_STEP 10
#define BZOOM_DEFAULT 100

#define BJS_HEAP_MIN_MB 64
#define BJS_HEAP_MAX_MB 4096
#define BJS_HEAP_DEFAULT_MB 512
#define BJS_HEAP_STEP_MB 128

#define BSETTINGS_DEFAULT_ZOOM BZOOM_DEFAULT
#define BSETTINGS_DEFAULT_HEAP_MB BJS_HEAP_DEFAULT_MB

/* Chromium version used in the compatibility UA. Keep in sync with
 * BNET_CHROME_VERSION in browser_net.h and bnet_user_agent_for_mode() in
 * net/policy.c so navigator.userAgent and the HTTP User-Agent header match. */
#define BNEKO_CHROME_MAJOR "140"
#define BNEKO_CHROME_FULL  "140.0.0.0"
#define BNEKO_UA_COMPAT \
    "Mozilla/5.0 (X11; PixelNeko x86_64) AppleWebKit/537.36 (KHTML, like Gecko) " \
    "Chrome/" BNEKO_CHROME_FULL " Safari/537.36 NekoBrowse/3.0"
#define BNEKO_UA_PURE "NekoBrowse/3.0"

typedef struct bsettings {
    int      search_engine;        /* BSEARCH_* */
    int      ua_mode;              /* BUA_* */
    int      js_enabled;           /* 0/1 */
    int      images_enabled;       /* 0/1 */
    int      third_party_cookies;  /* BCOOKIE_* */
    int      default_zoom_pct;     /* BZOOM_MIN..BZOOM_MAX */
    uint32_t js_heap_limit_mb;     /* BJS_HEAP_MIN_MB..BJS_HEAP_MAX_MB */
} bsettings_t;

typedef struct bsettings_io {
    void* user;
    /* Fill out with the file contents (NUL-terminated) and return bytes read,
     * or -1 when the file does not exist / cannot be read. */
    int (*read)(void* user, char* out, size_t cap);
    /* Write len bytes; return 0 on success. */
    int (*write)(void* user, const char* data, size_t len);
} bsettings_io_t;

void bsettings_defaults(bsettings_t* s);
/* Tolerant parser; unknown keys are ignored. Returns 0 on success. */
int  bsettings_parse(bsettings_t* s, const char* text, size_t len);
/* Returns bytes written (excluding NUL) or -1 when cap is too small. */
int  bsettings_serialize(const bsettings_t* s, char* out, size_t cap);
/* Load/save through callbacks. load returns 0 when a file was read and
 * parsed, -1 when missing/unreadable (settings are left at defaults). */
int  bsettings_load(bsettings_t* s, const bsettings_io_t* io);
int  bsettings_save(const bsettings_t* s, const bsettings_io_t* io);

/* Clamp/normalise all fields. */
void bsettings_normalize(bsettings_t* s);

/* ---- Getter API for renderer / net / JS ---- */
const char* bsettings_user_agent(const bsettings_t* s);
const char* bsettings_ua_name(int ua_mode);              /* "Chromium compatible + NekoBrowse/3.0" / "NekoBrowse only" */
const char* bsettings_search_name(int engine);           /* "Baidu" / "Bing" */
const char* bsettings_search_home(int engine);           /* https://www.baidu.com/ ... */
int         bsettings_search_url(int engine, const char* query, char* out, size_t cap);
int         bsettings_js_enabled(const bsettings_t* s);
int         bsettings_images_enabled(const bsettings_t* s);
int         bsettings_block_third_party_cookies(const bsettings_t* s);
int         bsettings_default_zoom(const bsettings_t* s);
uint32_t    bsettings_js_heap_bytes(const bsettings_t* s);
uint32_t    bsettings_js_heap_limit_mb(const bsettings_t* s);
/* clamps value into [BZOOM_MIN, BZOOM_MAX]; returns normalised value. */
int         bsettings_clamp_zoom(int pct);
/* clamps heap MiB into [BJS_HEAP_MIN_MB, BJS_HEAP_MAX_MB]; returns value. */
uint32_t    bsettings_clamp_heap_mb(int mb);

#ifdef __cplusplus
}
#endif

#endif /* BUI_BSETTINGS_H */
