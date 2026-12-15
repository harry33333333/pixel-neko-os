/*
 * Original, compact public-suffix helper for Neko Browse.
 *
 * This file contains no Mozilla Public Suffix List data (MPL-2.0). Any
 * single-label name is a public suffix by the implicit "*" rule, so every
 * TLD (generic and country-code) is covered without enumeration; the table
 * below only lists multi-label public suffixes commonly used by registries
 * (China second-level domains including all xx.cn provinces, HK/TW/JP/UK and
 * other popular ccTLD structures).
 */
#include "psl_min.h"

#include <string.h>

#include <ctype.h>

#define PSL_TABLE_VERSION "neko-psl-min-2026.1"

static const char* const kMultiLabelSuffixes[] = {
    /* China (national + all provincial second-level suffixes) */
    "com.cn", "net.cn", "org.cn", "gov.cn", "edu.cn", "ac.cn", "mil.cn",
    "bj.cn", "sh.cn", "tj.cn", "cq.cn", "he.cn", "sx.cn", "nm.cn", "ln.cn",
    "jl.cn", "hl.cn", "js.cn", "zj.cn", "ah.cn", "fj.cn", "jx.cn", "sd.cn",
    "ha.cn", "hb.cn", "hn.cn", "gd.cn", "gx.cn", "hi.cn", "sc.cn", "gz.cn",
    "yn.cn", "xz.cn", "sn.cn", "gs.cn", "qh.cn", "nx.cn", "xj.cn", "tw.cn",
    "hk.cn", "mo.cn",
    /* Hong Kong / Macau / Taiwan */
    "com.hk", "edu.hk", "gov.hk", "idv.hk", "net.hk", "org.hk",
    "com.mo", "edu.mo", "gov.mo", "net.mo", "org.mo",
    "com.tw", "edu.tw", "gov.tw", "idv.tw", "net.tw", "org.tw", "mil.tw",
    /* Japan */
    "ac.jp", "ad.jp", "co.jp", "ed.jp", "go.jp", "gr.jp", "lg.jp", "ne.jp", "or.jp",
    /* United Kingdom */
    "ac.uk", "co.uk", "gov.uk", "ltd.uk", "me.uk", "mod.uk", "net.uk", "nhs.uk",
    "org.uk", "plc.uk", "police.uk", "sch.uk",
    /* Australia / New Zealand */
    "asn.au", "com.au", "edu.au", "gov.au", "id.au", "net.au", "org.au",
    "ac.nz", "co.nz", "geek.nz", "gen.nz", "govt.nz", "kiwi.nz", "maori.nz",
    "net.nz", "org.nz", "school.nz",
    /* Korea */
    "ac.kr", "co.kr", "go.kr", "ne.kr", "or.kr", "re.kr",
    /* Brazil / Latin America */
    "com.br", "net.br", "org.br", "gov.br", "edu.br", "mil.br",
    "com.mx", "org.mx", "gob.mx", "edu.mx",
    "com.ar", "gob.ar", "org.ar", "edu.ar",
    "com.ve", "com.uy", "com.ec", "com.bo", "com.py", "com.pe", "com.co",
    "com.do", "com.gt", "com.sv", "com.hn", "com.ni", "com.pa", "com.cr",
    "com.cu", "com.jm", "com.tt", "com.bz", "co.cr",
    /* Turkey / Middle East / Africa */
    "com.tr", "net.tr", "org.tr", "gov.tr", "edu.tr",
    "com.eg", "com.sa", "co.il", "org.il", "net.il", "ac.il", "gov.il", "muni.il",
    "co.za", "org.za", "net.za", "gov.za", "ac.za",
    "co.ke", "co.zw", "com.ng", "com.gh", "co.ao", "co.mz",
    /* South / Southeast Asia */
    "com.sg", "org.sg", "edu.sg", "gov.sg", "net.sg",
    "com.my", "org.my", "net.my", "edu.my", "gov.my",
    "com.ph", "org.ph", "net.ph", "edu.ph", "gov.ph",
    "co.id", "or.id", "ac.id", "go.id", "web.id", "my.id", "biz.id",
    "co.in", "net.in", "org.in", "gen.in", "firm.in", "ind.in", "ac.in",
    "edu.in", "gov.in", "res.in",
    "com.pk", "com.bd", "com.np", "com.lk", "com.kh", "com.mm", "com.la", "com.bn",
    "co.th", "or.th", "ac.th", "go.th", "in.th",
    "com.vn", "net.vn", "org.vn", "edu.vn", "gov.vn",
    /* Europe / others */
    "com.ua", "net.ua", "org.ua", "gov.ua", "edu.ua",
    "com.pl", "net.pl", "org.pl",
    "com.mt", "com.cy", "com.pt", "com.gr", "com.ro", "com.hr", "com.al",
    "com.es", "com.fr", "com.de", "com.it", "com.nl", "com.be", "com.ch",
    "com.at", "com.se", "com.no", "com.dk", "com.fi", "com.is", "com.ie",
    "com.ru", "com.kz", "com.by", "com.uz", "com.ge", "com.az", "com.am",
    /* Common private/registry suffixes */
    "eu.org", "github.io", "gitlab.io", "appspot.com", "blogspot.com",
    "herokuapp.com", "netlify.app", "vercel.app", "pages.dev", "workers.dev",
    "cloudfront.net", "amazonaws.com", "azurewebsites.net", "googleapis.com",
    NULL
};

const char* bnet_psl_table_version(void) { return PSL_TABLE_VERSION; }

static void lower_copy(const char* in, char* out, size_t cap) {
    size_t n = 0;
    if (!in) { if (cap) out[0] = '\0'; return; }
    while (*in && n + 1 < cap) {
        unsigned char c = (unsigned char)*in++;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        out[n++] = (char)c;
    }
    out[n] = '\0';
}

int bnet_psl_is_ip(const char* host) {
    if (!host || !host[0]) return 0;
    int parts = 0, digits = 0;
    for (const char* p = host; ; p++) {
        if (*p >= '0' && *p <= '9') {
            digits++;
        } else if (*p == '.' || *p == '\0') {
            if (!digits) return 0;
            parts++;
            digits = 0;
            if (*p == '\0') break;
        } else {
            return 0;
        }
    }
    return parts == 4;
}

static int table_contains(const char* suffix) {
    for (size_t i = 0; kMultiLabelSuffixes[i]; i++) {
        if (strcmp(kMultiLabelSuffixes[i], suffix) == 0) return 1;
    }
    return 0;
}

/* Counts labels, requiring non-empty labels (no leading/trailing/double dot). */
static int host_labels(const char* host, int starts[64], int ends[64], int max_labels) {
    int n = 0;
    int start = 0;
    for (int i = 0; ; i++) {
        char c = host[i];
        if (c == '.' || c == '\0') {
            if (i == start) return -1; /* empty label */
            if (n >= max_labels) return -1;
            starts[n] = start;
            ends[n] = i;
            n++;
            if (c == '\0') break;
            start = i + 1;
        }
    }
    return n;
}

int bnet_psl_is_public_suffix(const char* domain) {
    if (!domain || !domain[0]) return 0;
    char low[256];
    lower_copy(domain, low, sizeof(low));
    size_t n = strlen(low);
    while (n > 0 && low[n - 1] == '.') low[--n] = '\0';
    if (!low[0]) return 0;
    if (strchr(low, '.') == NULL) return 1; /* any single label (implicit "*") */
    if (table_contains(low)) return 1;
    /* An explicit suffix with additional labels is not itself a public suffix. */
    return 0;
}

int bnet_psl_registrable_domain(const char* host, char* out, size_t cap) {
    if (!host || !host[0] || !out || cap == 0) return -1;
    char low[256];
    lower_copy(host, low, sizeof(low));
    size_t n = strlen(low);
    while (n > 0 && low[n - 1] == '.') low[--n] = '\0';
    if (!low[0] || n >= sizeof(low)) return -1;
    if (bnet_psl_is_ip(low)) {
        if (strlen(low) + 1 > cap) return -1;
        memcpy(out, low, strlen(low) + 1);
        return 0;
    }
    int starts[64], ends[64];
    int labels = host_labels(low, starts, ends, 64);
    if (labels <= 0) return -1;
    if (labels == 1) return -1; /* single label is a public suffix ("*") */
    /* Longest public suffix made of trailing labels (implicit "*" = 1 label,
     * multi-label table entries up to 3 labels). */
    int suffix_labels = 1;
    for (int k = labels < 3 ? labels : 3; k >= 2; k--) {
        char suffix[256];
        size_t sl = (size_t)(ends[labels - 1] - starts[labels - k]);
        if (sl >= sizeof(suffix)) continue;
        memcpy(suffix, low + starts[labels - k], sl);
        suffix[sl] = '\0';
        if (table_contains(suffix)) {
            suffix_labels = k;
            break;
        }
    }
    if (suffix_labels >= labels) return -1; /* host is itself a public suffix */
    int first = labels - suffix_labels - 1;
    size_t out_len = (size_t)(ends[labels - 1] - starts[first]);
    if (out_len + 1 > cap) return -1;
    memcpy(out, low + starts[first], out_len);
    out[out_len] = '\0';
    return 0;
}

int bnet_psl_domain_matches(const char* host, const char* domain) {
    if (!host || !domain || !host[0] || !domain[0]) return 0;
    char h[256], d[256];
    lower_copy(host, h, sizeof(h));
    lower_copy(domain, d, sizeof(d));
    size_t hl = strlen(h), dl = strlen(d);
    while (hl > 0 && h[hl - 1] == '.') h[--hl] = '\0';
    while (dl > 0 && d[dl - 1] == '.') d[--dl] = '\0';
    while (dl > 0 && d[0] == '.') { memmove(d, d + 1, dl); dl--; }
    if (!dl || hl < dl) return 0;
    if (hl == dl) return strcmp(h, d) == 0;
    return h[hl - dl - 1] == '.' && strcmp(h + hl - dl, d) == 0;
}
