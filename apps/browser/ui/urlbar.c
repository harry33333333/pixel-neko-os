/* Address bar helpers for Neko Browse v3. */
#include "urlbar.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ci_equal(char a, char b) {
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
    return a == b;
}

static int starts_with_ci(const char* s, const char* prefix) {
    while (*prefix) {
        if (!*s || !ci_equal(*s, *prefix)) return 0;
        ++s; ++prefix;
    }
    return 1;
}

int burl_prefix_match_ci(const char* text, const char* prefix) {
    if (!text || !prefix) return 0;
    const char* p = prefix;
    const char* t = text;
    while (*p) {
        if (!*t || !ci_equal(*t, *p)) return 0;
        ++t; ++p;
    }
    return (int)(p - prefix);
}

int burl_scheme_is(const char* url, const char* scheme) {
    if (!url || !scheme) return 0;
    size_t n = strlen(scheme);
    for (size_t i = 0; i < n; ++i) {
        if (!ci_equal(url[i], scheme[i])) return 0;
    }
    return url[n] == ':' && url[n + 1] == '/' && url[n + 2] == '/';
}

int burl_is_https(const char* url) { return burl_scheme_is(url, "https"); }
int burl_is_http(const char* url) { return burl_scheme_is(url, "http"); }
int burl_is_neko(const char* url) { return burl_scheme_is(url, "neko"); }

static int is_valid_ipv4(const char* s) {
    int parts = 0, digits = 0, val = 0;
    for (const char* p = s; ; ++p) {
        if (*p >= '0' && *p <= '9') {
            val = val * 10 + (*p - '0');
            if (++digits > 3 || val > 255) return 0;
        } else if (*p == '.' || *p == 0 || *p == ':') {
            if (digits == 0) return 0;
            parts++;
            digits = 0;
            val = 0;
            if (*p == 0) break;
            if (parts >= 4) return 0;
            if (*p == ':') return parts == 4;
        } else {
            return 0;
        }
    }
    return parts == 4;
}

static int host_is_ipv4(const char* s) {
    char host[64];
    size_t n = 0;
    while (s[n] && s[n] != ':' && s[n] != '/' && n + 1 < sizeof(host)) {
        host[n] = s[n];
        ++n;
    }
    host[n] = 0;
    return is_valid_ipv4(host);
}

static int has_whitespace(const char* s) {
    for (; *s; ++s) if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' || *s == '"' || *s == '<' || *s == '>')
        return 1;
    return 0;
}

static int known_scheme(const char* s) {
    if (starts_with_ci(s, "http://") || starts_with_ci(s, "https://") || starts_with_ci(s, "neko://") ||
        starts_with_ci(s, "about:") || starts_with_ci(s, "file://") || starts_with_ci(s, "data:") ||
        starts_with_ci(s, "view-source:"))
        return 1;
    return 0;
}

int burl_looks_like_url(const char* input) {
    if (!input) return 0;
    while (*input == ' ' || *input == '\t') ++input;
    if (!*input) return 0;
    if (known_scheme(input)) return 1;
    if (has_whitespace(input)) return 0;
    if (starts_with_ci(input, "localhost") &&
        (input[9] == 0 || input[9] == ':' || input[9] == '/')) return 1;
    if (is_valid_ipv4(input)) return 1;
    /* Host name with a dot and no colon-spaces ambiguity: require at least one
     * dot, ASCII-ish label chars before the first slash. */
    const char* slash = strchr(input, '/');
    size_t hostlen = slash ? (size_t)(slash - input) : strlen(input);
    if (hostlen == 0 || hostlen >= 256) return 0;
    int has_dot = 0;
    for (size_t i = 0; i < hostlen; ++i) {
        char c = input[i];
        if (c == '.') { has_dot = 1; continue; }
        if (c == ':') {
            /* port */
            if (i == 0) return 0;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
              c == '_' || (unsigned char)c >= 0x80))
            return 0;
    }
    return has_dot;
}

void burl_host(const char* url, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!url) return;
    const char* p = strstr(url, "://");
    if (!p) return;
    p += 3;
    size_t n = 0;
    while (p[n] && p[n] != '/' && p[n] != '?' && p[n] != '#' && n + 1 < cap) {
        out[n] = p[n];
        ++n;
    }
    out[n] = 0;
}

int burl_security_state(const char* url) {
    if (!url) return 0;
    if (burl_is_https(url)) return 1;
    if (burl_is_neko(url)) return 2;
    return 0;
}

int burl_is_builtin(const char* url) {
    if (!burl_is_neko(url)) return 0;
    const char* p = url + 7;
    if (strcmp(p, "home") == 0 || strcmp(p, "home/") == 0) return 1;
    if (strcmp(p, "settings") == 0 || strcmp(p, "settings/") == 0) return 1;
    if (strcmp(p, "about") == 0 || strcmp(p, "about/") == 0) return 1;
    if (strcmp(p, "console") == 0 || strcmp(p, "console/") == 0) return 1;
    if (strcmp(p, "net-internals") == 0 || strcmp(p, "net-internals/") == 0) return 1;
    return 0;
}

int burl_utf8_prev(const char* buf, int pos, int len) {
    if (!buf || pos <= 0) return 0;
    if (pos > len) pos = len;
    pos--;
    while (pos > 0 && (((unsigned char)buf[pos]) & 0xC0) == 0x80) pos--;
    return pos;
}

int burl_utf8_next(const char* buf, int pos, int len) {
    if (!buf || pos >= len) return len;
    if (pos < 0) pos = 0;
    pos++;
    while (pos < len && (((unsigned char)buf[pos]) & 0xC0) == 0x80) pos++;
    return pos;
}

static int burl_first_token_is_host(const char* input) {
    return burl_looks_like_url(input);
}

int burl_resolve(const bsettings_t* settings, const char* input, char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    out[0] = 0;
    if (!input) return -1;
    while (*input == ' ' || *input == '\t' || *input == '\r' || *input == '\n') ++input;
    size_t n = strlen(input);
    while (n > 0 && (input[n - 1] == ' ' || input[n - 1] == '\t' || input[n - 1] == '\r' || input[n - 1] == '\n'))
        --n;
    if (n == 0) return -1;
    char trimmed[BURL_MAX];
    if (n >= sizeof(trimmed)) n = sizeof(trimmed) - 1;
    memcpy(trimmed, input, n);
    trimmed[n] = 0;

    /* Explicit schemes are passed through (normalising neko:// page names). */
    if (known_scheme(trimmed)) {
        if (burl_is_neko(trimmed)) {
            if (burl_is_builtin(trimmed)) {
                snprintf(out, cap, "%s", trimmed);
                return 0;
            }
            if (starts_with_ci(trimmed, "neko://") && trimmed[7]) {
                snprintf(out, cap, "%s", trimmed);
                return 0;
            }
        }
        snprintf(out, cap, "%s", trimmed);
        return 0;
    }
    if (burl_first_token_is_host(trimmed)) {
        int local = starts_with_ci(trimmed, "localhost") || host_is_ipv4(trimmed);
        if (local)
            snprintf(out, cap, "http://%s", trimmed);
        else
            snprintf(out, cap, "https://%s", trimmed);
        return 0;
    }
    bsettings_t defaults;
    if (!settings) { bsettings_defaults(&defaults); settings = &defaults; }
    if (bsettings_search_url(settings->search_engine, trimmed, out, cap) < 0) return -1;
    return 0;
}

static int contains_ci(const char* haystack, const char* needle) {
    if (!haystack || !needle || !*needle) return 0;
    size_t nlen = strlen(needle);
    for (const char* h = haystack; *h; ++h) {
        size_t i = 0;
        while (i < nlen && h[i] && ci_equal(h[i], needle[i])) ++i;
        if (i == nlen) return 1;
    }
    return 0;
}

static int suggest_score(const char* query, const bshell_entry_t* e, int is_bookmark) {
    int score = 0;
    if (!query || !query[0]) {
        score = is_bookmark ? 10 : 20;
        return score;
    }
    if (starts_with_ci(e->url, query)) score = 100;
    else if (starts_with_ci(e->title, query)) score = 85;
    else if (contains_ci(e->url, query)) score = 70;
    else if (contains_ci(e->title, query)) score = 50;
    if (score > 0 && is_bookmark) score += 5;
    return score;
}

static int suggest_already(const burl_suggestion_t* out, int count, const char* url) {
    for (int i = 0; i < count; ++i)
        if (strcmp(out[i].url, url) == 0) return 1;
    return 0;
}

static void suggest_copy(burl_suggestion_t* dst, const bshell_entry_t* e, int kind) {
    size_t n = strlen(e->title);
    if (n >= sizeof(dst->title)) {
        n = sizeof(dst->title) - 1;
        while (n > 0 && (((unsigned char)e->title[n]) & 0xC0) == 0x80) n--;
    }
    memcpy(dst->title, e->title, n);
    dst->title[n] = 0;
    n = strlen(e->url);
    if (n >= sizeof(dst->url)) n = sizeof(dst->url) - 1;
    memcpy(dst->url, e->url, n);
    dst->url[n] = 0;
    dst->kind = kind;
}

int burl_suggest(const char* input,
                 const bshell_entries_t* history,
                 const bshell_entries_t* bookmarks,
                 burl_suggestion_t* out, int max) {
    if (!out || max <= 0) return 0;
    if (max > BURL_SUGGEST_MAX) max = BURL_SUGGEST_MAX;
    if (!input) input = "";
    char query[256];
    size_t qn = strlen(input);
    if (qn >= sizeof(query)) qn = sizeof(query) - 1;
    memcpy(query, input, qn);
    query[qn] = 0;
    while (*query == ' ' || *query == '\t') memmove(query, query + 1, strlen(query));

    int hcount = history ? history->count : 0;
    int bcount = bookmarks ? bookmarks->count : 0;
    if (hcount > BSTORE_MAX_HISTORY) hcount = BSTORE_MAX_HISTORY;
    if (bcount > BSTORE_MAX_BOOKMARKS) bcount = BSTORE_MAX_BOOKMARKS;
    unsigned char hpicked[BSTORE_MAX_HISTORY];
    unsigned char bpicked[BSTORE_MAX_BOOKMARKS];
    memset(hpicked, 0, sizeof(hpicked));
    memset(bpicked, 0, sizeof(bpicked));

    int count = 0;
    while (count < max) {
        int best_score = 0, best_kind = -1, best_idx = -1;
        for (int i = 0; i < hcount; ++i) {
            if (hpicked[i]) continue;
            if (suggest_already(out, count, history->items[i].url)) continue;
            int s = suggest_score(query, &history->items[i], 0);
            if (s > best_score) { best_score = s; best_idx = i; best_kind = 0; }
        }
        for (int i = 0; i < bcount; ++i) {
            if (bpicked[i]) continue;
            if (suggest_already(out, count, bookmarks->items[i].url)) continue;
            int s = suggest_score(query, &bookmarks->items[i], 1);
            if (s > best_score) { best_score = s; best_idx = i; best_kind = 1; }
        }
        if (best_idx < 0) break;
        if (best_kind == 0) {
            hpicked[best_idx] = 1;
            suggest_copy(&out[count], &history->items[best_idx], BURL_KIND_HISTORY);
        } else {
            bpicked[best_idx] = 1;
            suggest_copy(&out[count], &bookmarks->items[best_idx], BURL_KIND_BOOKMARK);
        }
        count++;
    }
    return count;
}
