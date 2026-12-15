/* Neko Browse v3 settings persistence and getters. */
#include "bsettings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bset_strcasecmp(const char* a, const char* b) {
    while (*a && *b) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca - cb;
        ++a; ++b;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static void bset_trim(char* s) {
    if (!s) return;
    char* p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
}

int bsettings_clamp_zoom(int pct) {
    if (pct < BZOOM_MIN) pct = BZOOM_MIN;
    if (pct > BZOOM_MAX) pct = BZOOM_MAX;
    return pct;
}

uint32_t bsettings_clamp_heap_mb(int mb) {
    if (mb < BJS_HEAP_MIN_MB) mb = BJS_HEAP_MIN_MB;
    if (mb > BJS_HEAP_MAX_MB) mb = BJS_HEAP_MAX_MB;
    return (uint32_t)mb;
}

void bsettings_normalize(bsettings_t* s) {
    if (!s) return;
    if (s->search_engine < 0 || s->search_engine >= BSEARCH_COUNT) s->search_engine = BSEARCH_BAIDU;
    if (s->ua_mode != BUA_COMPAT && s->ua_mode != BUA_NEKO) s->ua_mode = BUA_COMPAT;
    s->js_enabled = s->js_enabled ? 1 : 0;
    s->images_enabled = s->images_enabled ? 1 : 0;
    if (s->third_party_cookies != BCOOKIE_ALLOW_THIRD &&
        s->third_party_cookies != BCOOKIE_BLOCK_THIRD)
        s->third_party_cookies = BCOOKIE_ALLOW_THIRD;
    s->default_zoom_pct = bsettings_clamp_zoom(s->default_zoom_pct);
    if (s->default_zoom_pct == 0) s->default_zoom_pct = BZOOM_DEFAULT;
    if (s->js_heap_limit_mb == 0) s->js_heap_limit_mb = BJS_HEAP_DEFAULT_MB;
    s->js_heap_limit_mb = bsettings_clamp_heap_mb((int)s->js_heap_limit_mb);
}

void bsettings_defaults(bsettings_t* s) {
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->search_engine = BSEARCH_BAIDU;
    s->ua_mode = BUA_COMPAT;
    s->js_enabled = 1;
    s->images_enabled = 1;
    s->third_party_cookies = BCOOKIE_ALLOW_THIRD;
    s->default_zoom_pct = BZOOM_DEFAULT;
    s->js_heap_limit_mb = BJS_HEAP_DEFAULT_MB;
}

static int bset_parse_bool(const char* v, int* out) {
    if (!v) return -1;
    if (bset_strcasecmp(v, "1") == 0 || bset_strcasecmp(v, "true") == 0 ||
        bset_strcasecmp(v, "yes") == 0 || bset_strcasecmp(v, "on") == 0) { *out = 1; return 0; }
    if (bset_strcasecmp(v, "0") == 0 || bset_strcasecmp(v, "false") == 0 ||
        bset_strcasecmp(v, "no") == 0 || bset_strcasecmp(v, "off") == 0) { *out = 0; return 0; }
    return -1;
}

int bsettings_parse(bsettings_t* s, const char* text, size_t len) {
    if (!s) return -1;
    bsettings_defaults(s);
    if (!text) return 0;
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n') ++end;
        size_t linelen = end - pos;
        while (linelen > 0 && (text[pos + linelen - 1] == '\r' || text[pos + linelen - 1] == ' ' ||
                               text[pos + linelen - 1] == '\t'))
            linelen--;
        char line[256];
        if (linelen >= sizeof(line)) linelen = sizeof(line) - 1;
        memcpy(line, text + pos, linelen);
        line[linelen] = 0;
        pos = end + 1;
        char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p || *p == '#' || *p == ';' || *p == '[') continue;
        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char* key = p;
        char* val = eq + 1;
        bset_trim(key);
        bset_trim(val);
        if (bset_strcasecmp(key, "search_engine") == 0) {
            if (bset_strcasecmp(val, "baidu") == 0 || bset_strcasecmp(val, "0") == 0) s->search_engine = BSEARCH_BAIDU;
            else if (bset_strcasecmp(val, "bing") == 0 || bset_strcasecmp(val, "1") == 0) s->search_engine = BSEARCH_BING;
        } else if (bset_strcasecmp(key, "ua_mode") == 0) {
            if (bset_strcasecmp(val, "compat") == 0 || bset_strcasecmp(val, "chromium") == 0 ||
                bset_strcasecmp(val, "0") == 0) s->ua_mode = BUA_COMPAT;
            else if (bset_strcasecmp(val, "neko") == 0 || bset_strcasecmp(val, "pure") == 0 ||
                     bset_strcasecmp(val, "1") == 0) s->ua_mode = BUA_NEKO;
        } else if (bset_strcasecmp(key, "js_enabled") == 0) {
            int b; if (bset_parse_bool(val, &b) == 0) s->js_enabled = b;
        } else if (bset_strcasecmp(key, "images_enabled") == 0) {
            int b; if (bset_parse_bool(val, &b) == 0) s->images_enabled = b;
        } else if (bset_strcasecmp(key, "third_party_cookies") == 0) {
            if (bset_strcasecmp(val, "allow") == 0 || bset_strcasecmp(val, "0") == 0) s->third_party_cookies = BCOOKIE_ALLOW_THIRD;
            else if (bset_strcasecmp(val, "block") == 0 || bset_strcasecmp(val, "1") == 0) s->third_party_cookies = BCOOKIE_BLOCK_THIRD;
        } else if (bset_strcasecmp(key, "default_zoom") == 0 || bset_strcasecmp(key, "zoom") == 0) {
            int v = atoi(val);
            if (v > 0) s->default_zoom_pct = v;
        } else if (bset_strcasecmp(key, "js_heap_limit_mb") == 0 || bset_strcasecmp(key, "js_heap_limit") == 0) {
            int v = atoi(val);
            if (v > 0) s->js_heap_limit_mb = (uint32_t)v;
        }
    }
    bsettings_normalize(s);
    return 0;
}

int bsettings_serialize(const bsettings_t* s, char* out, size_t cap) {
    if (!s || !out || cap == 0) return -1;
    bsettings_t n = *s;
    bsettings_normalize(&n);
    int len = snprintf(out, cap,
                       "# Neko Browse v3 settings\n"
                       "search_engine=%s\n"
                       "ua_mode=%s\n"
                       "js_enabled=%d\n"
                       "images_enabled=%d\n"
                       "third_party_cookies=%s\n"
                       "default_zoom=%d\n"
                       "js_heap_limit_mb=%u\n",
                       n.search_engine == BSEARCH_BING ? "bing" : "baidu",
                       n.ua_mode == BUA_NEKO ? "neko" : "compat",
                       n.js_enabled ? 1 : 0,
                       n.images_enabled ? 1 : 0,
                       n.third_party_cookies == BCOOKIE_BLOCK_THIRD ? "block" : "allow",
                       n.default_zoom_pct,
                       (unsigned)n.js_heap_limit_mb);
    if (len < 0 || (size_t)len >= cap) return -1;
    return len;
}

int bsettings_load(bsettings_t* s, const bsettings_io_t* io) {
    if (!s) return -1;
    bsettings_defaults(s);
    if (!io || !io->read) return -1;
    char buf[4096];
    int n = io->read(io->user, buf, sizeof(buf));
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    buf[n] = 0;
    return bsettings_parse(s, buf, (size_t)n);
}

int bsettings_save(const bsettings_t* s, const bsettings_io_t* io) {
    if (!s || !io || !io->write) return -1;
    char buf[1024];
    int n = bsettings_serialize(s, buf, sizeof(buf));
    if (n < 0) return -1;
    return io->write(io->user, buf, (size_t)n) == 0 ? 0 : -1;
}

const char* bsettings_user_agent(const bsettings_t* s) {
    if (s && s->ua_mode == BUA_NEKO) return BNEKO_UA_PURE;
    return BNEKO_UA_COMPAT;
}

const char* bsettings_ua_name(int ua_mode) {
    return ua_mode == BUA_NEKO ? "NekoBrowse only" : "Chromium compatible + NekoBrowse/3.0";
}

const char* bsettings_search_name(int engine) {
    return engine == BSEARCH_BING ? "Bing" : "Baidu";
}

const char* bsettings_search_home(int engine) {
    return engine == BSEARCH_BING ? "https://cn.bing.com/" : "https://www.baidu.com/";
}

static const char* bset_hex = "0123456789ABCDEF";

int bsettings_search_url(int engine, const char* query, char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    if (!query) query = "";
    char enc[1024];
    size_t o = 0;
    for (const unsigned char* p = (const unsigned char*)query; *p; ++p) {
        unsigned char c = *p;
        int unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                         (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            if (o + 1 >= sizeof(enc)) break;
            enc[o++] = (char)c;
        } else {
            if (o + 3 >= sizeof(enc)) break;
            enc[o++] = '%';
            enc[o++] = bset_hex[c >> 4];
            enc[o++] = bset_hex[c & 15];
        }
    }
    enc[o] = 0;
    int n;
    if (engine == BSEARCH_BING)
        n = snprintf(out, cap, "https://cn.bing.com/search?q=%s&FORM=BESBTB", enc);
    else
        n = snprintf(out, cap, "https://www.baidu.com/s?ie=utf-8&wd=%s", enc);
    if (n < 0 || (size_t)n >= cap) return -1;
    return n;
}

int bsettings_js_enabled(const bsettings_t* s) { return s && s->js_enabled ? 1 : 0; }
int bsettings_images_enabled(const bsettings_t* s) { return s && s->images_enabled ? 1 : 0; }
int bsettings_block_third_party_cookies(const bsettings_t* s) {
    return s && s->third_party_cookies == BCOOKIE_BLOCK_THIRD ? 1 : 0;
}
int bsettings_default_zoom(const bsettings_t* s) {
    return s ? bsettings_clamp_zoom(s->default_zoom_pct) : BZOOM_DEFAULT;
}
uint32_t bsettings_js_heap_limit_mb(const bsettings_t* s) {
    return s ? (s->js_heap_limit_mb ? s->js_heap_limit_mb : BJS_HEAP_DEFAULT_MB) : BJS_HEAP_DEFAULT_MB;
}
uint32_t bsettings_js_heap_bytes(const bsettings_t* s) {
    return bsettings_js_heap_limit_mb(s) * 1024u * 1024u;
}
