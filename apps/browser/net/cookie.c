/*
 * In-memory CookieJar with optional INI persistence under
 * <drive>:\system\browser\cookies.ini (missing dir/file tolerated).
 */
#include "cookie.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pxe/thread.h>

#include "sysutil.h"

#define BNET_MAX_COOKIES 512
#define BNET_COOKIE_NAME_MAX 96
#define BNET_COOKIE_VALUE_MAX 512
#define BNET_COOKIE_DOMAIN_MAX 128
#define BNET_COOKIE_PATH_MAX 160

typedef struct {
    char    name[BNET_COOKIE_NAME_MAX];
    char    value[BNET_COOKIE_VALUE_MAX];
    char    domain[BNET_COOKIE_DOMAIN_MAX];
    char    path[BNET_COOKIE_PATH_MAX];
    int64_t expires;    /* 0 = session cookie */
    uint8_t secure;
    uint8_t http_only;
    uint8_t host_only;
} bnet_cookie_t;

struct bnet_cookiejar {
    pxe_mutex_t lock;
    bnet_cookie_t* cookies;
    size_t count;
    size_t cap;
};

static struct bnet_cookiejar g_global_jar = {
    .lock = PXE_MUTEX_INIT,
    .cookies = NULL,
    .count = 0,
    .cap = 0
};

static int64_t cookie_now(void) {
    return (int64_t)time(NULL);
}

static char* trim_ws(char* s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    return s;
}

static void lower_str(char* s) {
    for (; *s; s++) *s = (char)tolower((unsigned char)*s);
}

static int cookie_name_ok(const char* s) {
    if (!s || !*s) return 0;
    if (strlen(s) >= BNET_COOKIE_NAME_MAX) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if (*p <= 0x20 || *p >= 0x7f) return 0;
        if (*p == '=' || *p == ';' || *p == ',' || *p == '\\' || *p == '"') return 0;
    }
    return 1;
}

static int cookie_value_ok(const char* s) {
    if (!s) return 0;
    if (strlen(s) >= BNET_COOKIE_VALUE_MAX) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return 0;
    }
    return 1;
}

static int domain_matches(const char* host, const char* domain) {
    size_t hl = strlen(host), dl = strlen(domain);
    if (dl == 0 || hl < dl) return 0;
    if (hl == dl) return strcmp(host, domain) == 0;
    return host[hl - dl - 1] == '.' && strcmp(host + hl - dl, domain) == 0;
}

static int path_matches(const char* req_path, const char* cookie_path) {
    size_t rl = strlen(req_path), cl = strlen(cookie_path);
    if (cl == 0) return 1;
    if (rl < cl) return 0;
    if (strncmp(req_path, cookie_path, cl) != 0) return 0;
    if (rl == cl) return 1;
    if (cookie_path[cl - 1] == '/') return 1;
    if (req_path[cl] == '/') return 1;
    return 0;
}

static void default_cookie_path(const char* req_path, char* out, size_t cap) {
    if (!req_path || req_path[0] != '/') {
        snprintf(out, cap, "/");
        return;
    }
    const char* last = strrchr(req_path, '/');
    if (!last || last == req_path) {
        snprintf(out, cap, "/");
        return;
    }
    size_t n = (size_t)(last - req_path);
    if (n >= cap) n = cap - 1;
    memcpy(out, req_path, n);
    out[n] = '\0';
}

static int month_from_name(const char* s) {
    static const char* names[12] = { "jan", "feb", "mar", "apr", "may", "jun",
                                     "jul", "aug", "sep", "oct", "nov", "dec" };
    for (int i = 0; i < 12; i++) {
        if (strncasecmp(s, names[i], 3) == 0) return i;
    }
    return -1;
}

/* Tolerant HTTP date parser: RFC 1123, RFC 850 and asctime formats. */
static int parse_http_date(const char* s, int64_t* out) {
    if (!s) return 0;
    int hour = -1, min = -1, sec = -1, day = -1, mon = -1, year = -1;
    for (const char* q = s; q[0] && q[1] && q[2] && q[3] && q[4] && q[5] && q[6] && q[7]; q++) {
        if (isdigit((unsigned char)q[0]) && isdigit((unsigned char)q[1]) && q[2] == ':' &&
            isdigit((unsigned char)q[3]) && isdigit((unsigned char)q[4]) && q[5] == ':' &&
            isdigit((unsigned char)q[6]) && isdigit((unsigned char)q[7])) {
            hour = (q[0] - '0') * 10 + (q[1] - '0');
            min = (q[3] - '0') * 10 + (q[4] - '0');
            sec = (q[6] - '0') * 10 + (q[7] - '0');
            break;
        }
    }
    char tok[32];
    size_t tl = 0;
    for (const char* q = s; ; q++) {
        if (*q && isalnum((unsigned char)*q)) {
            if (tl + 1 < sizeof(tok)) tok[tl++] = *q;
            continue;
        }
        if (tl > 0) {
            tok[tl] = '\0';
            if (isdigit((unsigned char)tok[0])) {
                int v = atoi(tok);
                if (tl >= 4) {
                    if (year < 0) year = v;
                } else if (tl <= 2) {
                    if (day < 0) day = v;
                    else if (mon >= 0 && year < 0) year = v;
                }
            } else if (isalpha((unsigned char)tok[0])) {
                int m = month_from_name(tok);
                if (m >= 0 && mon < 0) mon = m;
            }
            tl = 0;
        }
        if (!*q) break;
    }
    if (hour < 0 || min < 0 || sec < 0 || day < 1 || day > 31 || mon < 0 || year < 0) return 0;
    if (year < 100) year += (year < 70) ? 2000 : 1900;
    if (year < 1970 || year > 9999) return 0;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = year - 1900;
    tm.tm_mon = mon;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = min;
    tm.tm_sec = sec;
    time_t t = timegm(&tm);
    if ((int64_t)t <= 0) return 0;
    *out = (int64_t)t;
    return 1;
}

static void jar_remove_expired_locked(bnet_cookiejar_t* jar) {
    int64_t now = cookie_now();
    size_t w = 0;
    for (size_t i = 0; i < jar->count; i++) {
        bnet_cookie_t* c = &jar->cookies[i];
        if (c->expires != 0 && c->expires <= now) continue;
        if (w != i) jar->cookies[w] = jar->cookies[i];
        w++;
    }
    jar->count = w;
}

static int jar_remove_locked(bnet_cookiejar_t* jar, const char* name,
                             const char* domain, const char* path) {
    int removed = 0;
    size_t w = 0;
    for (size_t i = 0; i < jar->count; i++) {
        bnet_cookie_t* c = &jar->cookies[i];
        if (strcmp(c->name, name) == 0 && strcmp(c->domain, domain) == 0 &&
            strcmp(c->path, path) == 0) {
            removed = 1;
            continue;
        }
        if (w != i) jar->cookies[w] = jar->cookies[i];
        w++;
    }
    jar->count = w;
    return removed;
}

bnet_cookiejar_t* bnet_cookie_jar_new(void) {
    bnet_cookiejar_t* jar = (bnet_cookiejar_t*)calloc(1, sizeof(bnet_cookiejar_t));
    if (!jar) return NULL;
    pxe_mutex_init(&jar->lock);
    return jar;
}

void bnet_cookie_jar_free(bnet_cookiejar_t* jar) {
    if (!jar || jar == &g_global_jar) return;
    pxe_mutex_lock(&jar->lock);
    free(jar->cookies);
    jar->cookies = NULL;
    jar->count = 0;
    jar->cap = 0;
    pxe_mutex_unlock(&jar->lock);
    free(jar);
}

void bnet_cookie_jar_clear(bnet_cookiejar_t* jar) {
    if (!jar) return;
    pxe_mutex_lock(&jar->lock);
    jar->count = 0;
    pxe_mutex_unlock(&jar->lock);
}

bnet_cookiejar_t* bnet_cookie_global(void) {
    return &g_global_jar;
}

size_t bnet_cookie_count(bnet_cookiejar_t* jar) {
    if (!jar) return 0;
    pxe_mutex_lock(&jar->lock);
    jar_remove_expired_locked(jar);
    size_t n = jar->count;
    pxe_mutex_unlock(&jar->lock);
    return n;
}

int bnet_cookie_store_header(bnet_cookiejar_t* jar, const char* url, const char* set_cookie) {
    if (!jar || !url || !set_cookie) return -1;
    bnet_url_t u;
    if (bnet_url_parse(url, &u) != 0) return -1;
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", set_cookie);
    char* p = buf;
    char* semi = strchr(p, ';');
    if (semi) *semi = '\0';
    char* eq = strchr(p, '=');
    if (!eq) return -1;
    *eq = '\0';
    char* name = trim_ws(p);
    char* value = trim_ws(eq + 1);
    if (value[0] == '"') {
        size_t vl = strlen(value);
        if (vl >= 2 && value[vl - 1] == '"') {
            value[vl - 1] = '\0';
            value++;
        }
    }
    if (!cookie_name_ok(name) || !cookie_value_ok(value)) return -1;

    bnet_cookie_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.name, sizeof(c.name), "%s", name);
    snprintf(c.value, sizeof(c.value), "%s", value);
    snprintf(c.domain, sizeof(c.domain), "%s", u.host);
    c.host_only = 1;
    default_cookie_path(u.path, c.path, sizeof(c.path));
    c.expires = 0;
    int have_max_age = 0;
    int64_t max_age = 0;
    int max_age_invalid = 0;

    if (semi) {
        char* attr = semi + 1;
        while (attr && *attr) {
            char* next = strchr(attr, ';');
            if (next) *next = '\0';
            char* a = trim_ws(attr);
            if (*a) {
                char* aeq = strchr(a, '=');
                char* aname = a;
                char* aval = NULL;
                if (aeq) {
                    *aeq = '\0';
                    aval = trim_ws(aeq + 1);
                }
                aname = trim_ws(aname);
                if (strcasecmp(aname, "domain") == 0 && aval) {
                    while (*aval == '.') aval++;
                    char d[BNET_COOKIE_DOMAIN_MAX];
                    snprintf(d, sizeof(d), "%s", aval);
                    lower_str(d);
                    if (d[0] && domain_matches(u.host, d)) {
                        snprintf(c.domain, sizeof(c.domain), "%s", d);
                        c.host_only = 0;
                    } else {
                        return -1;
                    }
                } else if (strcasecmp(aname, "path") == 0 && aval) {
                    if (aval[0] == '/' && strlen(aval) < sizeof(c.path))
                        snprintf(c.path, sizeof(c.path), "%s", aval);
                } else if (strcasecmp(aname, "expires") == 0 && aval) {
                    int64_t t = 0;
                    if (parse_http_date(aval, &t)) c.expires = t;
                } else if (strcasecmp(aname, "max-age") == 0 && aval) {
                    char* end = NULL;
                    long long v = strtoll(aval, &end, 10);
                    if (end && end != aval) {
                        have_max_age = 1;
                        max_age = (int64_t)v;
                    } else {
                        max_age_invalid = 1;
                    }
                } else if (strcasecmp(aname, "secure") == 0) {
                    c.secure = 1;
                } else if (strcasecmp(aname, "httponly") == 0) {
                    c.http_only = 1;
                }
            }
            attr = next ? next + 1 : NULL;
        }
    }
    int64_t now = cookie_now();
    if (have_max_age) {
        if (max_age <= 0) c.expires = now - 1;
        else c.expires = now + max_age;
    } else if (max_age_invalid) {
        c.expires = now - 1;
    }

    pxe_mutex_lock(&jar->lock);
    jar_remove_expired_locked(jar);
    if (c.expires != 0 && c.expires <= now) {
        jar_remove_locked(jar, c.name, c.domain, c.path);
        pxe_mutex_unlock(&jar->lock);
        return 0;
    }
    for (size_t i = 0; i < jar->count; i++) {
        bnet_cookie_t* old = &jar->cookies[i];
        if (strcmp(old->name, c.name) == 0 && strcmp(old->domain, c.domain) == 0 &&
            strcmp(old->path, c.path) == 0) {
            *old = c;
            pxe_mutex_unlock(&jar->lock);
            return 0;
        }
    }
    if (jar->count >= BNET_MAX_COOKIES) {
        pxe_mutex_unlock(&jar->lock);
        return -1;
    }
    if (jar->count == jar->cap) {
        size_t ncap = jar->cap ? jar->cap * 2 : 16;
        if (ncap > BNET_MAX_COOKIES) ncap = BNET_MAX_COOKIES;
        bnet_cookie_t* nc = (bnet_cookie_t*)realloc(jar->cookies, ncap * sizeof(bnet_cookie_t));
        if (!nc) {
            pxe_mutex_unlock(&jar->lock);
            return -1;
        }
        jar->cookies = nc;
        jar->cap = ncap;
    }
    jar->cookies[jar->count++] = c;
    pxe_mutex_unlock(&jar->lock);
    return 0;
}

int bnet_cookie_build_header(bnet_cookiejar_t* jar, const char* url, char* out, size_t out_cap) {
    if (!out || out_cap == 0) return -1;
    out[0] = '\0';
    if (!jar || !url) return 0;
    bnet_url_t u;
    if (bnet_url_parse(url, &u) != 0) return 0;
    pxe_mutex_lock(&jar->lock);
    jar_remove_expired_locked(jar);
    size_t used = 0;
    for (size_t i = 0; i < jar->count; i++) {
        bnet_cookie_t* c = &jar->cookies[i];
        if (c->secure && !u.https) continue;
        if (c->host_only) {
            if (strcmp(u.host, c->domain) != 0) continue;
        } else if (!domain_matches(u.host, c->domain)) {
            continue;
        }
        if (!path_matches(u.path, c->path)) continue;
        size_t need = strlen(c->name) + 1 + strlen(c->value) + (used ? 2 : 0);
        if (used + need + 1 > out_cap) break;
        if (used) {
            out[used++] = ';';
            out[used++] = ' ';
        }
        memcpy(out + used, c->name, strlen(c->name)); used += strlen(c->name);
        out[used++] = '=';
        memcpy(out + used, c->value, strlen(c->value)); used += strlen(c->value);
        out[used] = '\0';
    }
    out[used] = '\0';
    pxe_mutex_unlock(&jar->lock);
    return (int)used;
}

/* =========================================================================
 * Persistence
 * ========================================================================= */

int bnet_cookie_default_path(char* out, size_t out_cap) {
    if (!out || out_cap == 0) return -1;
    return bsys_system_path(out, out_cap, "system\\browser\\cookies.ini");
}

static int cookie_save_to_path(bnet_cookiejar_t* jar, const char* path) {
    size_t cap = 4096;
    size_t len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) return -1;
    const char* header = "# NekoBrowse cookies v1\n";
    len = strlen(header);
    memcpy(buf, header, len);
    pxe_mutex_lock(&jar->lock);
    jar_remove_expired_locked(jar);
    int rc = 0;
    for (size_t i = 0; i < jar->count && rc == 0; i++) {
        bnet_cookie_t* c = &jar->cookies[i];
        char line[BNET_COOKIE_NAME_MAX + BNET_COOKIE_VALUE_MAX + BNET_COOKIE_DOMAIN_MAX +
                  BNET_COOKIE_PATH_MAX + 96];
        int n = snprintf(line, sizeof(line), "%s\t%s\t%llu\t%d\t%d\t%lld\t%s\t%s\n",
                         c->domain, c->path, (unsigned long long)c->expires,
                         (int)c->secure, (int)c->http_only, (long long)c->host_only,
                         c->name, c->value);
        if (n <= 0 || (size_t)n >= sizeof(line)) continue;
        if (len + (size_t)n + 1 > cap) {
            size_t ncap = cap * 2;
            while (ncap < len + (size_t)n + 1) ncap *= 2;
            if (ncap > 512u * 1024u) { rc = -1; break; }
            char* nb = (char*)realloc(buf, ncap);
            if (!nb) { rc = -1; break; }
            buf = nb;
            cap = ncap;
        }
        memcpy(buf + len, line, (size_t)n);
        len += (size_t)n;
        buf[len] = '\0';
    }
    pxe_mutex_unlock(&jar->lock);
    if (rc == 0) rc = bsys_write_file(path, buf, len);
    free(buf);
    return rc;
}

static int cookie_load_from_path(bnet_cookiejar_t* jar, const char* path) {
    void* raw = NULL;
    size_t len = 0;
    if (bsys_read_file(path, &raw, &len, 256u * 1024u) != 0) return -1;
    char* text = (char*)raw;
    int loaded = 0;
    size_t pos = 0;
    while (pos < len) {
        char* line = text + pos;
        char* nl = strchr(line, '\n');
        if (nl) {
            *nl = '\0';
            pos = (size_t)(nl - text) + 1;
        } else {
            pos = len;
        }
        size_t ll = strlen(line);
        while (ll > 0 && (line[ll - 1] == '\r' || line[ll - 1] == ' ')) line[--ll] = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;
        char* fields[8];
        int nf = 0;
        char* p = line;
        while (nf < 8) {
            fields[nf++] = p;
            char* tab = strchr(p, '\t');
            if (!tab) break;
            *tab = '\0';
            p = tab + 1;
        }
        if (nf < 8) continue;
        bnet_cookie_t c;
        memset(&c, 0, sizeof(c));
        snprintf(c.domain, sizeof(c.domain), "%s", fields[0]);
        snprintf(c.path, sizeof(c.path), "%s", fields[1]);
        c.expires = (int64_t)strtoll(fields[2], NULL, 10);
        c.secure = (uint8_t)(atoi(fields[3]) != 0);
        c.http_only = (uint8_t)(atoi(fields[4]) != 0);
        c.host_only = (uint8_t)(atoi(fields[5]) != 0);
        snprintf(c.name, sizeof(c.name), "%s", fields[6]);
        snprintf(c.value, sizeof(c.value), "%s", fields[7]);
        if (!cookie_name_ok(c.name) || !cookie_value_ok(c.value) || !c.domain[0] || !c.path[0]) continue;
        if (c.expires != 0 && c.expires <= cookie_now()) continue;
        pxe_mutex_lock(&jar->lock);
        if (jar->count == jar->cap) {
            size_t ncap = jar->cap ? jar->cap * 2 : 16;
            if (ncap > BNET_MAX_COOKIES) ncap = BNET_MAX_COOKIES;
            if (jar->count >= BNET_MAX_COOKIES) {
                pxe_mutex_unlock(&jar->lock);
                break;
            }
            bnet_cookie_t* nc = (bnet_cookie_t*)realloc(jar->cookies, ncap * sizeof(bnet_cookie_t));
            if (!nc) {
                pxe_mutex_unlock(&jar->lock);
                break;
            }
            jar->cookies = nc;
            jar->cap = ncap;
        }
        jar->cookies[jar->count++] = c;
        pxe_mutex_unlock(&jar->lock);
        loaded++;
    }
    free(raw);
    return loaded;
}

int bnet_cookie_jar_load(bnet_cookiejar_t* jar, const char* path) {
    if (!jar) return BNET_ERR_INVALID;
    if (path) return cookie_load_from_path(jar, path) >= 0 ? BNET_OK : BNET_ERR_INVALID;
    char drives[4];
    int nd = bsys_drive_candidates(drives, 4);
    for (int i = 0; i < nd; i++) {
        char p[300];
        if (bsys_system_path_on(drives[i], p, sizeof(p), "system\\browser\\cookies.ini") != 0) continue;
        if (bsys_exists(p)) {
            return cookie_load_from_path(jar, p) >= 0 ? BNET_OK : BNET_ERR_INVALID;
        }
    }
    return BNET_ERR_INVALID;
}

int bnet_cookie_jar_save(bnet_cookiejar_t* jar, const char* path) {
    if (!jar) return BNET_ERR_INVALID;
    if (path) return cookie_save_to_path(jar, path) == 0 ? BNET_OK : BNET_ERR_IO;
    char drives[4];
    int nd = bsys_drive_candidates(drives, 4);
    for (int i = 0; i < nd; i++) {
        char dir[300], file[300];
        if (bsys_system_path_on(drives[i], dir, sizeof(dir), "system\\browser") != 0) continue;
        if (bsys_mkdir(dir) != 0) continue;
        if (bsys_system_path_on(drives[i], file, sizeof(file), "system\\browser\\cookies.ini") != 0) continue;
        if (cookie_save_to_path(jar, file) == 0) return BNET_OK;
    }
    return BNET_ERR_IO;
}

int bnet_cookies_load(void) {
    return bnet_cookie_jar_load(&g_global_jar, NULL);
}

int bnet_cookies_save(void) {
    return bnet_cookie_jar_save(&g_global_jar, NULL);
}

void bnet_cookies_clear(void) {
    bnet_cookie_jar_clear(&g_global_jar);
}
