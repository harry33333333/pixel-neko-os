/*
 * CORS checks for fetch/XHR (Fetch standard, simplified to what the browser
 * layer needs): simple request classification, preflight checks and
 * Access-Control-Allow-Origin/Credentials/Methods/Headers validation.
 */
#include "cors.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static int token_in_list(const char* list, const char* token) {
    if (!list || !token || !*token) return 0;
    size_t tl = strlen(token);
    const char* p = list;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char* s = p;
        while (*p && *p != ',') p++;
        size_t n = (size_t)(p - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
        if (n == tl && strncasecmp(s, token, tl) == 0) return 1;
    }
    return 0;
}

static int equals_nocase_trimmed(const char* value, const char* expected) {
    if (!value) return 0;
    while (*value == ' ' || *value == '\t') value++;
    size_t n = strlen(value);
    while (n > 0 && (value[n - 1] == ' ' || value[n - 1] == '\t')) n--;
    size_t el = strlen(expected);
    return n == el && strncasecmp(value, expected, el) == 0;
}

int bnet_cors_method_is_simple(const char* method) {
    if (!method) return 0;
    return strcasecmp(method, "GET") == 0 || strcasecmp(method, "HEAD") == 0 ||
           strcasecmp(method, "POST") == 0;
}

int bnet_cors_content_type_is_simple(const char* content_type) {
    if (!content_type) return 1;
    while (*content_type == ' ' || *content_type == '\t') content_type++;
    const char* semi = strchr(content_type, ';');
    size_t n = semi ? (size_t)(semi - content_type) : strlen(content_type);
    while (n > 0 && (content_type[n - 1] == ' ' || content_type[n - 1] == '\t')) n--;
    static const char* simple[] = { "application/x-www-form-urlencoded", "multipart/form-data",
                                    "text/plain", NULL };
    for (int i = 0; simple[i]; i++) {
        size_t sl = strlen(simple[i]);
        if (n == sl && strncasecmp(content_type, simple[i], sl) == 0) return 1;
    }
    return 0;
}

static int unsafe_header_value(const char* value) {
    if (!value) return 0;
    for (const unsigned char* p = (const unsigned char*)value; *p; p++) {
        if (*p == 0x09) continue;
        if (*p < 0x20 || *p == 0x7f) return 1;
        if (strchr("\"()<>@,;:\\/[]?={}", *p)) return 1;
    }
    return 0;
}

int bnet_cors_header_is_safelisted(const char* name, const char* value) {
    if (!name) return 0;
    if (strcasecmp(name, "accept") == 0 || strcasecmp(name, "accept-language") == 0 ||
        strcasecmp(name, "content-language") == 0) {
        return !unsafe_header_value(value);
    }
    if (strcasecmp(name, "content-type") == 0) {
        return bnet_cors_content_type_is_simple(value);
    }
    if (strcasecmp(name, "range") == 0) {
        /* Only a single byte range is safelisted. */
        if (!value) return 1;
        while (*value == ' ') value++;
        if (strncasecmp(value, "bytes=", 6) != 0) return 0;
        const char* r = value + 6;
        if (!*r || strchr(r, ',')) return 0;
        if (!isdigit((unsigned char)*r)) return 0;
        while (isdigit((unsigned char)*r)) r++;
        if (*r != '-') return 0;
        r++;
        while (isdigit((unsigned char)*r)) r++;
        return *r == '\0';
    }
    if (strcasecmp(name, "dpr") == 0 || strcasecmp(name, "downlink") == 0 ||
        strcasecmp(name, "save-data") == 0 || strcasecmp(name, "viewport-width") == 0 ||
        strcasecmp(name, "width") == 0) {
        return 1;
    }
    return 0;
}

int bnet_cors_request_needs_preflight(const char* method, const char* header_names,
                                      const char* content_type) {
    if (!bnet_cors_method_is_simple(method)) return 1;
    if (content_type && !bnet_cors_content_type_is_simple(content_type)) return 1;
    if (!header_names) return 0;
    const char* p = header_names;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        const char* s = p;
        while (*p && *p != ',') p++;
        size_t n = (size_t)(p - s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
        if (n == 0) continue;
        char name[128];
        if (n >= sizeof(name)) return 1;
        memcpy(name, s, n);
        name[n] = '\0';
        if (strcasecmp(name, "content-type") == 0) continue; /* checked above */
        if (!bnet_cors_header_is_safelisted(name, "")) return 1;
    }
    return 0;
}

static int acao_allows(const char* request_origin, int credentials, const char* acao) {
    if (!request_origin || !acao) return 0;
    while (*acao == ' ' || *acao == '\t') acao++;
    size_t n = strlen(acao);
    while (n > 0 && (acao[n - 1] == ' ' || acao[n - 1] == '\t')) n--;
    if (n == 0) return 0;
    char value[300];
    if (n >= sizeof(value)) return 0;
    memcpy(value, acao, n);
    value[n] = '\0';
    if (strcmp(value, "*") == 0) return credentials ? 0 : 1;
    /* Origin comparison is case-insensitive for scheme/host; our origins are
     * canonical lowercase so a case-insensitive compare is right. */
    return strcasecmp(value, request_origin) == 0;
}

static int acac_allows(int credentials, const char* acac) {
    if (!credentials) return 1;
    return equals_nocase_trimmed(acac, "true");
}

int bnet_cors_check_actual(const char* request_origin, int credentials,
                           const char* acao, const char* acac) {
    if (!request_origin || !request_origin[0]) return BNET_ERR_CORS;
    if (!acao_allows(request_origin, credentials, acao)) return BNET_ERR_CORS;
    if (!acac_allows(credentials, acac)) return BNET_ERR_CORS;
    return BNET_OK;
}

int bnet_cors_check_preflight(const char* request_origin, int credentials,
                              const char* method, const char* requested_headers,
                              const char* acao, const char* acac,
                              const char* acam, const char* acah) {
    if (bnet_cors_check_actual(request_origin, credentials, acao, acac) != BNET_OK)
        return BNET_ERR_CORS;
    if (!method || !*method) return BNET_ERR_CORS;
    if (!acam) return BNET_ERR_CORS;
    if (!token_in_list(acam, method)) {
        int wildcard = 0;
        const char* p = acam;
        while (*p == ' ' || *p == '\t') p++;
        wildcard = (*p == '*' && (p[1] == '\0' || p[1] == ' ' || p[1] == '\t' || p[1] == ','));
        if (!wildcard || credentials) return BNET_ERR_CORS;
    }
    if (requested_headers && *requested_headers) {
        const char* p = requested_headers;
        while (*p) {
            while (*p == ',' || *p == ' ' || *p == '\t') p++;
            const char* s = p;
            while (*p && *p != ',') p++;
            size_t n = (size_t)(p - s);
            while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
            if (n == 0) continue;
            char name[128];
            if (n >= sizeof(name)) return BNET_ERR_CORS;
            memcpy(name, s, n);
            name[n] = '\0';
            if (!acah || !*acah) return BNET_ERR_CORS;
            int star = 0;
            {
                const char* q = acah;
                while (*q == ' ' || *q == '\t') q++;
                star = (*q == '*' && (q[1] == '\0' || q[1] == ' ' || q[1] == '\t' || q[1] == ','));
            }
            if (star && !credentials) continue;
            if (!token_in_list(acah, name)) return BNET_ERR_CORS;
        }
    }
    return BNET_OK;
}

int bnet_cors_build_preflight_headers(const char* request_origin,
                                      const char* method,
                                      const char* requested_headers,
                                      char* out, size_t cap) {
    if (!out || cap == 0 || !request_origin || !method || !*method) return -1;
    int n = snprintf(out, cap, "Origin: %s\r\nAccess-Control-Request-Method: %s\r\n",
                     request_origin, method);
    if (n <= 0 || (size_t)n >= cap) return -1;
    size_t used = (size_t)n;
    if (requested_headers && *requested_headers) {
        int m = snprintf(out + used, cap - used, "Access-Control-Request-Headers: %s\r\n",
                         requested_headers);
        if (m <= 0 || (size_t)m >= cap - used) return -1;
        used += (size_t)m;
    }
    return (int)used;
}
