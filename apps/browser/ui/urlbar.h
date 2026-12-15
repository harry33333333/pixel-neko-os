/* Address bar / omnibox logic for Neko Browse v3: URL detection, search
 * fallback (Baidu / Bing), UTF-8 cursor helpers and history/bookmark
 * autocomplete. Pure C, host-testable. */
#ifndef BUI_URLBAR_H
#define BUI_URLBAR_H

#include <stddef.h>
#include "bsettings.h"
#include "shell_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BURL_MAX 2048
#define BURL_SUGGEST_MAX 8
#define BURL_SUGGEST_TITLE 120
#define BURL_SUGGEST_URL 512

typedef enum {
    BURL_KIND_HISTORY = 0,
    BURL_KIND_BOOKMARK = 1
} burl_kind_t;

typedef struct burl_suggestion {
    char title[BURL_SUGGEST_TITLE];
    char url[BURL_SUGGEST_URL];
    int  kind; /* burl_kind_t */
} burl_suggestion_t;

/* Returns 1 if the input should be treated as a URL (has scheme, is an IPv4
 * literal / localhost[:port], or looks like a host name without whitespace). */
int burl_looks_like_url(const char* input);

/* Resolves omnibox input to a navigation URL: explicit URL, guessed host or
 * default search engine query.  Returns 0 and writes URL, -1 on failure. */
int burl_resolve(const bsettings_t* settings, const char* input, char* out, size_t cap);

/* URL helpers. */
int  burl_scheme_is(const char* url, const char* scheme); /* case-insensitive */
int  burl_is_https(const char* url);
int  burl_is_http(const char* url);
int  burl_is_neko(const char* url);
int  burl_is_builtin(const char* url); /* neko://home|settings|about|console|net-internals */
void burl_host(const char* url, char* out, size_t cap);
/* 0 = not secure (http://), 1 = https, 2 = internal page (neko://) */
int  burl_security_state(const char* url);

/* Fill suggestions from history (most recent first) and bookmarks.  Returns
 * count (0..max).  When input is empty, recent history then bookmarks are
 * returned. */
int burl_suggest(const char* input,
                 const bshell_entries_t* history,
                 const bshell_entries_t* bookmarks,
                 burl_suggestion_t* out, int max);

/* UTF-8 aware cursor movement in a byte buffer [0..len]. */
int burl_utf8_prev(const char* buf, int pos, int len);
int burl_utf8_next(const char* buf, int pos, int len);

/* ASCII case-insensitive prefix test; returns bytes matched or 0. */
int burl_prefix_match_ci(const char* text, const char* prefix);

#ifdef __cplusplus
}
#endif

#endif /* BUI_URLBAR_H */
