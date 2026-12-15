/* Phase C document layer for Neko Browse v3.
 *
 * Parsing, charset conversion, lifecycle and DOM hooks are implemented on
 * Lexbor. No HTML parser of litehtml (Gumbo) is used anywhere.
 */
#include "doc.h"
#include "renderer.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#include "lexbor/html/parser.h"
#include "lexbor/html/serialize.h"
#include "lexbor/dom/interfaces/attr.h"
#include "lexbor/dom/interfaces/text.h"
#include "lexbor/dom/interfaces/element.h"
#include "lexbor/html/interfaces/template_element.h"
#include "lexbor/tag/tag.h"
#include "lexbor/ns/ns.h"
#include "lexbor/encoding/encoding.h"
#include "lexbor/encoding/decode.h"
#include "lexbor/encoding/encode.h"

#ifndef NEKO_DOC_MAX_RAW
#define NEKO_DOC_MAX_RAW (64u * 1024u * 1024u)
#endif

struct neko_doc {
    neko_doc_cbs cbs;

    lxb_html_parser_t   *parser;
    lxb_html_document_t *html;
    lxb_dom_document_t  *dom;

    int scripting;

    /* node event callbacks (must outlive the DOM) */
    lxb_dom_document_node_cb_t node_cb;
    int  hooks_enabled;
    int  suppress_hooks;

    /* parse script/style callbacks */
    lxb_html_document_parse_cb_t parse_cb;
    int has_parse_cb;

    /* streaming charset handling */
    int  started;
    int  finished;
    int  enc_known;
    int  enc_source;
    lxb_encoding_t enc_id;
    const lxb_encoding_data_t *enc_data;
    char enc_name[64];
    char content_type[256];
    char fallback_encoding[64];
    uint8_t *raw;
    size_t raw_len, raw_cap;
    int bom_checked;
    int meta_checked;
    int dec_started;
    lxb_encoding_decode_t dec;
    lxb_codepoint_t cps[4096];
    uint8_t *out_buf;
    size_t out_cap;

    /* lifecycle */
    int ready;          /* neko_ready_state */
    int complete_fired;

    /* meta refresh */
    int meta_refresh_delay;
    char meta_refresh_url[1024];

    char error[256];
};

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int ascii_lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int ci_eq(const uint8_t *a, size_t alen, const char *b)
{
    size_t blen = strlen(b);
    if(alen != blen) return 0;
    for(size_t i = 0; i < alen; i++)
        if(ascii_lower(a[i]) != ascii_lower((unsigned char)b[i])) return 0;
    return 1;
}

static int is_ws(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static int is_alpha(uint8_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static void copy_lower(const uint8_t *s, size_t n, char *out, size_t cap)
{
    if(cap == 0) return;
    size_t j = 0;
    for(size_t i = 0; i < n && j + 1 < cap; i++) out[j++] = (char)ascii_lower(s[i]);
    out[j] = 0;
}

static int is_valid_utf8(const uint8_t *b, size_t len)
{
    size_t i = 0;
    while(i < len)
    {
        uint8_t c = b[i];
        if(c < 0x80) { i++; continue; }
        size_t n;
        if((c & 0xE0) == 0xC0) n = 2;
        else if((c & 0xF0) == 0xE0) n = 3;
        else if((c & 0xF8) == 0xF0) n = 4;
        else return 0;
        if(i + n > len) return 0;
        if(c < 0xC2 || c > 0xF4) return 0;
        for(size_t k = 1; k < n; k++)
            if((b[i + k] & 0xC0) != 0x80) return 0;
        if(n == 3)
        {
            if(c == 0xE0 && b[i + 1] < 0xA0) return 0;
            if(c == 0xED && b[i + 1] >= 0xA0) return 0;
        }
        if(n == 4)
        {
            if(c == 0xF0 && b[i + 1] < 0x90) return 0;
            if(c == 0xF4 && b[i + 1] >= 0x90) return 0;
        }
        i += n;
    }
    return 1;
}

int neko_utf8_valid(const uint8_t *bytes, size_t len) { return is_valid_utf8(bytes, len); }

int neko_charset_normalize(const char *label, char *out, size_t cap)
{
    if(!label || !*label || cap == 0) return 0;
    /* trim whitespace and surrounding quotes */
    size_t n = strlen(label);
    size_t a = 0, b = n;
    while(a < b && (is_ws((uint8_t)label[a]) || label[a] == '"' || label[a] == '\'')) a++;
    while(b > a && (is_ws((uint8_t)label[b - 1]) || label[b - 1] == '"' || label[b - 1] == '\'')) b--;
    if(b <= a || b - a >= 63) return 0;
    char tmp[64];
    copy_lower((const uint8_t *)label + a, b - a, tmp, sizeof(tmp));
    const lxb_encoding_data_t *data = lxb_encoding_data_by_name((const lxb_char_t *)tmp, strlen(tmp));
    if(!data) return 0;
    lxb_encoding_t id = data->encoding;
    if(id == LXB_ENCODING_UTF_16LE || id == LXB_ENCODING_UTF_16BE) id = LXB_ENCODING_UTF_8;
    else if(id == LXB_ENCODING_X_USER_DEFINED) id = LXB_ENCODING_WINDOWS_1252;
    const char *name = NULL;
    switch(id)
    {
    case LXB_ENCODING_UTF_8: name = "utf-8"; break;
    case LXB_ENCODING_GBK: name = "gbk"; break;
    case LXB_ENCODING_GB18030: name = "gb18030"; break;
    case LXB_ENCODING_BIG5: name = "big5"; break;
    case LXB_ENCODING_EUC_JP: name = "euc-jp"; break;
    case LXB_ENCODING_SHIFT_JIS: name = "shift_jis"; break;
    case LXB_ENCODING_EUC_KR: name = "euc-kr"; break;
    case LXB_ENCODING_WINDOWS_1252: name = "windows-1252"; break;
    default: name = data->name ? (const char *)data->name : tmp; break;
    }
    snprintf(out, cap, "%s", name);
    return 1;
}

/* Extract charset=... from a Content-Type style string. */
static int extract_charset_param(const uint8_t *s, size_t len, char *out, size_t cap)
{
    for(size_t i = 0; i + 7 <= len; i++)
    {
        if(!ci_eq(s + i, 7, "charset")) continue;
        if(i > 0 && (is_alpha(s[i - 1]) || s[i - 1] == '-' || s[i - 1] == '_')) continue;
        size_t j = i + 7;
        while(j < len && is_ws(s[j])) j++;
        if(j >= len || s[j] != '=') continue;
        j++;
        while(j < len && is_ws(s[j])) j++;
        if(j >= len) return 0;
        size_t start, end;
        if(s[j] == '"' || s[j] == '\'')
        {
            uint8_t quote = s[j++];
            start = j;
            while(j < len && s[j] != quote) j++;
            end = j;
        }
        else
        {
            start = j;
            while(j < len && !is_ws(s[j]) && s[j] != ';' && s[j] != ',') j++;
            end = j;
        }
        if(end <= start) return 0;
        char label[64];
        if(end - start >= sizeof(label)) return 0;
        memcpy(label, s + start, end - start);
        label[end - start] = 0;
        return neko_charset_normalize(label, out, cap);
    }
    return 0;
}

int neko_charset_from_content_type(const char *content_type, char *out, size_t cap)
{
    if(!content_type) return 0;
    return extract_charset_param((const uint8_t *)content_type, strlen(content_type), out, cap);
}

/* Parse one attribute value starting at *pi; writes decoded raw bytes (no
 * entity decoding needed for charset/url values in practice, but we decode
 * &amp; &quot; &#...; minimally). Returns pointer and length. */
typedef struct { const uint8_t *p; size_t n; } slice_t;

static int parse_attr_name(const uint8_t *b, size_t len, size_t *pi, slice_t *name)
{
    size_t i = *pi;
    if(i >= len) return 0;
    size_t start = i;
    while(i < len && !is_ws(b[i]) && b[i] != '=' && b[i] != '>' && b[i] != '/') i++;
    if(i == start) return 0;
    name->p = b + start; name->n = i - start;
    *pi = i;
    return 1;
}

static void parse_attr_value(const uint8_t *b, size_t len, size_t *pi, slice_t *val)
{
    size_t i = *pi;
    while(i < len && is_ws(b[i])) i++;
    val->p = (const uint8_t *)""; val->n = 0;
    if(i < len && b[i] == '=')
    {
        i++;
        while(i < len && is_ws(b[i])) i++;
        if(i < len && (b[i] == '"' || b[i] == '\''))
        {
            uint8_t q = b[i++];
            size_t start = i;
            while(i < len && b[i] != q) i++;
            val->p = b + start; val->n = i - start;
            if(i < len) i++;
        }
        else
        {
            size_t start = i;
            while(i < len && !is_ws(b[i]) && b[i] != '>') i++;
            val->p = b + start; val->n = i - start;
        }
    }
    *pi = i;
}

int neko_charset_prescan_meta(const uint8_t *b, size_t len, char *out, size_t cap)
{
    if(len > 1024) len = 1024;
    size_t i = 0;
    while(i < len)
    {
        if(b[i] != '<') { i++; continue; }
        if(i + 3 < len && b[i + 1] == '!' && b[i + 2] == '-' && b[i + 3] == '-')
        {
            i += 4;
            while(i + 2 < len && !(b[i] == '-' && b[i + 1] == '-')) i++;
            if(i + 2 < len && b[i + 2] == '>') i += 3; else break;
            continue;
        }
        if(i + 1 < len && (b[i + 1] == '!' || b[i + 1] == '?' || (b[i + 1] == '/' && i + 2 < len && !is_alpha(b[i + 2]))))
        {
            i++;
            while(i < len && b[i] != '>') i++;
            if(i < len) i++;
            continue;
        }
        if(i + 1 < len && b[i + 1] == '/' && i + 2 < len && is_alpha(b[i + 2]))
        {
            /* end tag: skip */
            i += 2;
            while(i < len && b[i] != '>') i++;
            if(i < len) i++;
            continue;
        }
        if(i + 1 < len && is_alpha(b[i + 1]))
        {
            size_t j = i + 1, ns = j;
            while(j < len && (is_alpha(b[j]) || (b[j] >= '0' && b[j] <= '9') || b[j] == '-' || b[j] == ':')) j++;
            slice_t tagname = { b + ns, j - ns };
            int is_meta = ci_eq(tagname.p, tagname.n, "meta");
            if(j < len && (is_ws(b[j]) || b[j] == '>' || b[j] == '/'))
            {
                size_t k = j;
                /* parse attributes up to '>' */
                slice_t charset = {0}, http_equiv = {0}, content = {0};
                int have_charset = 0, have_equiv = 0, have_content = 0;
                while(k < len)
                {
                    while(k < len && (is_ws(b[k]) || b[k] == '/')) k++;
                    if(k >= len || b[k] == '>') { if(k < len) k++; break; }
                    slice_t an;
                    if(!parse_attr_name(b, len, &k, &an)) { k++; continue; }
                    slice_t av;
                    parse_attr_value(b, len, &k, &av);
                    if(is_meta)
                    {
                        if(ci_eq(an.p, an.n, "charset")) { charset = av; have_charset = 1; }
                        else if(ci_eq(an.p, an.n, "http-equiv")) { http_equiv = av; have_equiv = 1; }
                        else if(ci_eq(an.p, an.n, "content")) { content = av; have_content = 1; }
                    }
                }
                if(is_meta)
                {
                    if(have_charset && charset.n > 0)
                    {
                        char label[96];
                        if(charset.n < sizeof(label))
                        {
                            memcpy(label, charset.p, charset.n); label[charset.n] = 0;
                            if(neko_charset_normalize(label, out, cap)) return 1;
                        }
                    }
                    if(have_equiv && have_content && ci_eq(http_equiv.p, http_equiv.n, "content-type"))
                    {
                        if(extract_charset_param(content.p, content.n, out, cap)) return 1;
                    }
                }
                i = k;
                continue;
            }
        }
        i++;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* DOM hooks                                                           */
/* ------------------------------------------------------------------ */

static neko_doc *doc_from_node(lxb_dom_node_t *node)
{
    if(!node || !node->owner_document) return NULL;
    return (neko_doc *)node->owner_document->user;
}

static lxb_status_t hook_insert(lxb_dom_node_t *node)
{
    neko_doc *d = doc_from_node(node);
    if(d && d->hooks_enabled && !d->suppress_hooks && d->cbs.on_mutated)
        d->cbs.on_mutated(d->cbs.user, node, NEKO_DOM_INSERT);
    return LXB_STATUS_OK;
}
static lxb_status_t hook_remove(lxb_dom_node_t *node)
{
    neko_doc *d = doc_from_node(node);
    if(d && d->hooks_enabled && !d->suppress_hooks && d->cbs.on_mutated)
        d->cbs.on_mutated(d->cbs.user, node, NEKO_DOM_REMOVE);
    return LXB_STATUS_OK;
}
static lxb_status_t hook_destroy(lxb_dom_node_t *node)
{
    neko_doc *d = doc_from_node(node);
    if(d && d->hooks_enabled && !d->suppress_hooks && d->cbs.on_mutated)
        d->cbs.on_mutated(d->cbs.user, node, NEKO_DOM_DESTROY);
    return LXB_STATUS_OK;
}
static lxb_status_t hook_set_value(lxb_dom_node_t *node, const lxb_char_t *value, size_t length)
{
    (void)value; (void)length;
    neko_doc *d = doc_from_node(node);
    if(d && d->hooks_enabled && !d->suppress_hooks && d->cbs.on_mutated)
        d->cbs.on_mutated(d->cbs.user, node, NEKO_DOM_SET_VALUE);
    return LXB_STATUS_OK;
}

void neko_doc_install_dom_hooks(neko_doc *d)
{
    if(!d || !d->dom) return;
    d->node_cb.insert = hook_insert;
    d->node_cb.remove = hook_remove;
    d->node_cb.destroy = hook_destroy;
    d->node_cb.set_value = hook_set_value;
    d->dom->node_cb = &d->node_cb;
}

void neko_doc_suppress_hooks(neko_doc *d, int suppress)
{
    if(d) d->suppress_hooks = suppress;
}

void neko_doc_set_hooks(neko_doc *d, int enabled)
{
    if(d) d->hooks_enabled = enabled;
}

/* Parser callbacks for <script>/<style>. */
static lxb_status_t parse_cb_script(lxb_html_tree_t *tree, lxb_dom_node_t *node)
{
    neko_doc *d = tree && tree->document ? (neko_doc *)tree->document->dom_document.user : NULL;
    if(!d) return LXB_STATUS_OK;
    if(d->cbs.on_script) d->cbs.on_script(d->cbs.user, node);
    return LXB_STATUS_OK;
}
static lxb_status_t parse_cb_style(lxb_html_tree_t *tree, lxb_dom_node_t *node)
{
    neko_doc *d = tree && tree->document ? (neko_doc *)tree->document->dom_document.user : NULL;
    if(!d) return LXB_STATUS_OK;
    if(d->cbs.on_style) d->cbs.on_style(d->cbs.user, node);
    return LXB_STATUS_OK;
}

/* ------------------------------------------------------------------ */
/* Decoding                                                            */
/* ------------------------------------------------------------------ */

static int parser_feed(neko_doc *d, const uint8_t *data, size_t len)
{
    if(len == 0) return 0;
    lxb_status_t st = lxb_html_parse_chunk_process(d->parser, data, len);
    if(st != LXB_STATUS_OK)
    {
        snprintf(d->error, sizeof(d->error), "Lexbor parse error %d", (int)st);
        return -1;
    }
    return 0;
}

static int emit_codepoints(neko_doc *d, const lxb_codepoint_t *cps, size_t count)
{
    if(count == 0) return 0;
    size_t need = count * 4 + 16;
    if(need > d->out_cap)
    {
        size_t ncap = d->out_cap ? d->out_cap : 4096;
        while(ncap < need) ncap *= 2;
        uint8_t *nb = (uint8_t *)realloc(d->out_buf, ncap);
        if(!nb) { snprintf(d->error, sizeof(d->error), "out of memory (decode buffer)"); return -1; }
        d->out_buf = nb; d->out_cap = ncap;
    }
    const lxb_encoding_data_t *utf8 = lxb_encoding_data(LXB_ENCODING_UTF_8);
    lxb_encoding_encode_t enc;
    if(lxb_encoding_encode_init(&enc, utf8, (lxb_char_t *)d->out_buf, d->out_cap) != LXB_STATUS_OK)
        return -1;
    const lxb_codepoint_t *p = cps, *end = cps + count;
    (void)utf8->encode(&enc, &p, end);
    if(enc.buffer_used > 0) parser_feed(d, d->out_buf, enc.buffer_used);
    return 0;
}

static int decoder_init(neko_doc *d)
{
    if(d->dec_started) return 0;
    if(!d->enc_data) { snprintf(d->error, sizeof(d->error), "no encoding selected"); return -1; }
    memset(&d->dec, 0, sizeof(d->dec));
    if(lxb_encoding_decode_init(&d->dec, d->enc_data, d->cps, sizeof(d->cps) / sizeof(d->cps[0])) != LXB_STATUS_OK)
    {
        snprintf(d->error, sizeof(d->error), "decoder init failed");
        return -1;
    }
    static const lxb_codepoint_t replacement = 0xFFFD;
    d->dec.replace_to = &replacement;
    d->dec.replace_len = 1;
    d->dec_started = 1;
    return 0;
}

static int decode_and_feed(neko_doc *d, const uint8_t *data, size_t len, int final)
{
    if(decoder_init(d) != 0) return -1;
    const lxb_char_t *p = data;
    const lxb_char_t *end = data + len;
    int guard = 0;
    for(;;)
    {
        const lxb_char_t *before = p;
        size_t used_before;
        d->dec.buffer_out = d->cps;
        d->dec.buffer_length = sizeof(d->cps) / sizeof(d->cps[0]);
        d->dec.buffer_used = 0;
        lxb_status_t st = d->enc_data->decode(&d->dec, &p, end);
        used_before = d->dec.buffer_used;
        if(d->dec.buffer_used > 0 && emit_codepoints(d, d->cps, d->dec.buffer_used) != 0) return -1;
        if(st == LXB_STATUS_OK)
        {
            if(p >= end) break;
            if(p == before) { if(p < end) p++; else break; }
            continue;
        }
        if(st == LXB_STATUS_SMALL_BUFFER)
        {
            if(p == before && used_before == 0)
            {
                /* no output and no input consumed: force progress */
                if(p < end) p++; else break;
            }
            continue;
        }
        if(st == LXB_STATUS_CONTINUE) break;
        /* hard error: guarantee progress to avoid infinite loops */
        if(p == before)
        {
            if(p < end) p++;
            else break;
        }
        if(++guard > 100000000) break;
    }
    if(final)
    {
        d->dec.buffer_out = d->cps;
        d->dec.buffer_length = sizeof(d->cps) / sizeof(d->cps[0]);
        d->dec.buffer_used = 0;
        (void)lxb_encoding_decode_finish(&d->dec);
        if(d->dec.buffer_used > 0) emit_codepoints(d, d->cps, d->dec.buffer_used);
    }
    return 0;
}

/* Pick encoding by label. Returns 1 when accepted. */
static int select_encoding(neko_doc *d, const char *label, int source)
{
    if(!label || !*label) return 0;
    const lxb_encoding_data_t *data = lxb_encoding_data_by_name((const lxb_char_t *)label, strlen(label));
    if(!data) return 0;
    d->enc_data = data;
    d->enc_id = data->encoding;
    d->enc_source = source;
    d->enc_known = 1;
    switch(data->encoding)
    {
    case LXB_ENCODING_UTF_8: snprintf(d->enc_name, sizeof(d->enc_name), "utf-8"); break;
    case LXB_ENCODING_GBK: snprintf(d->enc_name, sizeof(d->enc_name), "gbk"); break;
    case LXB_ENCODING_GB18030: snprintf(d->enc_name, sizeof(d->enc_name), "gb18030"); break;
    case LXB_ENCODING_UTF_16LE: snprintf(d->enc_name, sizeof(d->enc_name), "utf-16le"); break;
    case LXB_ENCODING_UTF_16BE: snprintf(d->enc_name, sizeof(d->enc_name), "utf-16be"); break;
    case LXB_ENCODING_BIG5: snprintf(d->enc_name, sizeof(d->enc_name), "big5"); break;
    case LXB_ENCODING_EUC_JP: snprintf(d->enc_name, sizeof(d->enc_name), "euc-jp"); break;
    case LXB_ENCODING_SHIFT_JIS: snprintf(d->enc_name, sizeof(d->enc_name), "shift_jis"); break;
    case LXB_ENCODING_EUC_KR: snprintf(d->enc_name, sizeof(d->enc_name), "euc-kr"); break;
    case LXB_ENCODING_WINDOWS_1252: snprintf(d->enc_name, sizeof(d->enc_name), "windows-1252"); break;
    default: snprintf(d->enc_name, sizeof(d->enc_name), "%s", data->name ? (const char *)data->name : label); break;
    }
    return 1;
}

static size_t bom_skip_bytes(const neko_doc *d, const uint8_t *raw, size_t len)
{
    if(d->enc_id == LXB_ENCODING_UTF_8 && len >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) return 3;
    if(d->enc_id == LXB_ENCODING_UTF_16LE && len >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) return 2;
    if(d->enc_id == LXB_ENCODING_UTF_16BE && len >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) return 2;
    return 0;
}

/* Decode everything currently buffered in raw and feed the parser. */
static int flush_raw(neko_doc *d)
{
    if(!d->enc_known || d->raw_len == 0 || !d->raw) return 0;
    size_t skip = bom_skip_bytes(d, d->raw, d->raw_len);
    if(d->enc_id == LXB_ENCODING_UTF_8 && d->raw_len < 3 && (d->raw[0] == 0xEF || d->raw[0] == 0xBB)) skip = 0;
    int rc = decode_and_feed(d, d->raw + skip, d->raw_len - skip, 0);
    d->raw_len = 0;
    return rc;
}

static int raw_append(neko_doc *d, const uint8_t *bytes, size_t len)
{
    if(d->raw_len + len > NEKO_DOC_MAX_RAW)
    {
        snprintf(d->error, sizeof(d->error), "document too large");
        return -1;
    }
    if(d->raw_len + len > d->raw_cap)
    {
        size_t ncap = d->raw_cap ? d->raw_cap : 8192;
        while(ncap < d->raw_len + len) ncap *= 2;
        uint8_t *nb = (uint8_t *)realloc(d->raw, ncap);
        if(!nb) { snprintf(d->error, sizeof(d->error), "out of memory (raw buffer)"); return -1; }
        d->raw = nb; d->raw_cap = ncap;
    }
    memcpy(d->raw + d->raw_len, bytes, len);
    d->raw_len += len;
    return 0;
}

/* Decide encoding from buffered bytes: BOM then meta prescan (1024 bytes). */
static void sniff_buffered(neko_doc *d, int at_end)
{
    if(d->enc_known) return;
    if(!d->bom_checked && d->raw_len >= 3)
    {
        d->bom_checked = 1;
        const char *label = NULL;
        if(d->raw[0] == 0xEF && d->raw[1] == 0xBB && d->raw[2] == 0xBF) label = "utf-8";
        else if(d->raw[0] == 0xFF && d->raw[1] == 0xFE) label = "utf-16le";
        else if(d->raw[0] == 0xFE && d->raw[1] == 0xFF) label = "utf-16be";
        if(label && select_encoding(d, label, NEKO_ENC_SOURCE_BOM)) return;
    }
    if(!d->enc_known && !d->meta_checked && d->raw_len >= 1024)
    {
        d->meta_checked = 1;
        char label[64];
        if(neko_charset_prescan_meta(d->raw, 1024, label, sizeof(label)))
            if(select_encoding(d, label, NEKO_ENC_SOURCE_META)) return;
    }
    if(at_end && !d->enc_known)
    {
        d->meta_checked = 1;
        char label[64];
        if(neko_charset_prescan_meta(d->raw, d->raw_len, label, sizeof(label)))
        {
            if(select_encoding(d, label, NEKO_ENC_SOURCE_META)) return;
        }
        if(!d->enc_known)
        {
            /* default: UTF-8; when the bytes are not valid UTF-8, use the
             * locale fallback (zh-CN -> GB18030). */
            if(is_valid_utf8(d->raw, d->raw_len))
            {
                select_encoding(d, "utf-8", NEKO_ENC_SOURCE_DEFAULT);
            }
            else if(d->fallback_encoding[0] && select_encoding(d, d->fallback_encoding, NEKO_ENC_SOURCE_FALLBACK))
            {
                /* selected fallback */
            }
            else
            {
                select_encoding(d, "utf-8", NEKO_ENC_SOURCE_DEFAULT);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle / title / meta refresh                                    */
/* ------------------------------------------------------------------ */

static void notify_ready(neko_doc *d, int state)
{
    d->ready = state;
    if(d->html)
    {
        d->html->ready_state = (state == NEKO_READY_LOADING) ? LXB_HTML_DOCUMENT_READY_STATE_LOADING
                               : (state == NEKO_READY_INTERACTIVE) ? LXB_HTML_DOCUMENT_READY_STATE_INTERACTIVE
                                                                   : LXB_HTML_DOCUMENT_READY_STATE_COMPLETE;
    }
    if(d->cbs.on_ready_state) d->cbs.on_ready_state(d->cbs.user, state);
}

static void notify_title(neko_doc *d)
{
    if(!d->html || !d->cbs.on_title) return;
    size_t len = 0;
    const lxb_char_t *t = lxb_html_document_title(d->html, &len);
    if(!t) t = (const lxb_char_t *)"";
    char *tmp = (char *)malloc(len + 1);
    if(!tmp) return;
    memcpy(tmp, t, len); tmp[len] = 0;
    d->cbs.on_title(d->cbs.user, tmp);
    free(tmp);
}

static void scan_meta_refresh(neko_doc *d)
{
    d->meta_refresh_delay = 0;
    d->meta_refresh_url[0] = 0;
    if(!d->dom) return;
    /* breadth-first walk for <meta http-equiv=refresh content=...> */
    lxb_dom_node_t *stack[256];
    int sp = 0;
    lxb_dom_node_t *body = d->dom->element ? &d->dom->element->node : NULL;
    if(body) stack[sp++] = body;
    while(sp > 0)
    {
        lxb_dom_node_t *n = stack[--sp];
        if(n->type == LXB_DOM_NODE_TYPE_ELEMENT)
        {
            lxb_dom_element_t *el = lxb_dom_interface_element(n);
            if(n->ns == LXB_NS_HTML && n->local_name == LXB_TAG_META)
            {
                size_t hlen = 0, clen = 0;
                const lxb_char_t *he = lxb_dom_element_get_attribute(el, (const lxb_char_t *)"http-equiv", 10, &hlen);
                const lxb_char_t *ct = lxb_dom_element_get_attribute(el, (const lxb_char_t *)"content", 7, &clen);
                if(he && ct && ci_eq(he, hlen, "refresh"))
                {
                    size_t i = 0;
                    while(i < clen && is_ws(ct[i])) i++;
                    size_t ds = i;
                    long delay = 0;
                    while(i < clen && ct[i] >= '0' && ct[i] <= '9') { delay = delay * 10 + (ct[i] - '0'); i++; }
                    if(i > ds)
                    {
                        while(i < clen && (is_ws(ct[i]) || ct[i] == ';' || ct[i] == ',')) i++;
                        size_t us = i, ue = clen;
                        /* url= prefix */
                        if(i + 3 < clen && ci_eq(ct + i, 3, "url"))
                        {
                            size_t j = i + 3;
                            while(j < clen && is_ws(ct[j])) j++;
                            if(j < clen && ct[j] == '=')
                            {
                                j++;
                                while(j < clen && is_ws(ct[j])) j++;
                                us = j;
                            }
                        }
                        while(ue > us && is_ws(ct[ue - 1])) ue--;
                        if(ue > us && (ct[us] == '"' || ct[us] == '\''))
                        {
                            uint8_t q = ct[us++];
                            if(ue > us && ct[ue - 1] == q) ue--;
                        }
                        d->meta_refresh_delay = (int)delay;
                        size_t ul = ue - us;
                        if(ul >= sizeof(d->meta_refresh_url)) ul = sizeof(d->meta_refresh_url) - 1;
                        memcpy(d->meta_refresh_url, ct + us, ul);
                        d->meta_refresh_url[ul] = 0;
                    }
                    break;
                }
            }
            for(lxb_dom_node_t *c = n->last_child; c; c = c->prev)
                if(sp < 256) stack[sp++] = c;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

neko_doc *neko_doc_create(const neko_doc_cbs *cbs)
{
    neko_doc *d = (neko_doc *)calloc(1, sizeof(neko_doc));
    if(!d) return NULL;
    if(cbs) d->cbs = *cbs;
    d->scripting = 1;
    d->ready = NEKO_READY_LOADING;
    d->enc_source = NEKO_ENC_SOURCE_DEFAULT;
    return d;
}

static void free_runtime(neko_doc *d)
{
    if(d->parser)
    {
        lxb_html_parser_destroy(d->parser);
        d->parser = NULL;
    }
    d->html = NULL;
    d->dom = NULL;
    d->started = 0;
    d->finished = 0;
    d->enc_known = 0;
    d->enc_data = NULL;
    d->enc_id = LXB_ENCODING_UNDEFINED;
    d->enc_name[0] = 0;
    d->enc_source = NEKO_ENC_SOURCE_DEFAULT;
    d->raw_len = 0;
    d->bom_checked = 0;
    d->meta_checked = 0;
    d->dec_started = 0;
    d->meta_refresh_url[0] = 0;
    d->meta_refresh_delay = 0;
    d->complete_fired = 0;
    d->ready = NEKO_READY_LOADING;
    d->hooks_enabled = 0;
    d->suppress_hooks = 0;
    d->has_parse_cb = 0;
}

void neko_doc_destroy(neko_doc *d)
{
    if(!d) return;
    free_runtime(d);
    free(d->raw);
    free(d->out_buf);
    free(d);
}

void neko_doc_set_cbs(neko_doc *d, const neko_doc_cbs *cbs)
{
    if(!d) return;
    if(cbs) d->cbs = *cbs; else memset(&d->cbs, 0, sizeof(d->cbs));
}

void neko_doc_set_scripting(neko_doc *d, int enabled)
{
    if(d) d->scripting = enabled ? 1 : 0;
}

int neko_doc_scripting(const neko_doc *d) { return d ? d->scripting : 0; }

int neko_doc_begin(neko_doc *d, const char *content_type, const char *fallback_encoding)
{
    if(!d) return -1;
    free_runtime(d);
    d->error[0] = 0;
    snprintf(d->content_type, sizeof(d->content_type), "%s", content_type ? content_type : "");
    snprintf(d->fallback_encoding, sizeof(d->fallback_encoding), "%s", fallback_encoding ? fallback_encoding : "");

    d->parser = lxb_html_parser_create();
    if(!d->parser) { snprintf(d->error, sizeof(d->error), "parser alloc failed"); return -1; }
    if(lxb_html_parser_init(d->parser) != LXB_STATUS_OK)
    {
        snprintf(d->error, sizeof(d->error), "parser init failed");
        lxb_html_parser_destroy(d->parser); d->parser = NULL;
        return -1;
    }
    lxb_html_parser_scripting_set(d->parser, d->scripting ? true : false);
    d->html = lxb_html_parse_chunk_begin(d->parser);
    if(!d->html)
    {
        snprintf(d->error, sizeof(d->error), "document creation failed");
        lxb_html_parser_destroy(d->parser); d->parser = NULL;
        return -1;
    }
    d->dom = lxb_dom_interface_document(d->html);
    d->dom->user = d;
    d->suppress_hooks = 1;

    if(d->cbs.on_script || d->cbs.on_style)
    {
        d->parse_cb.script = d->cbs.on_script ? parse_cb_script : NULL;
        d->parse_cb.style = d->cbs.on_style ? parse_cb_style : NULL;
        d->html->parse_cb = &d->parse_cb;
        d->has_parse_cb = 1;
    }
    d->started = 1;

    /* HTTP header charset first */
    char label[64];
    if(neko_charset_from_content_type(content_type, label, sizeof(label)))
        select_encoding(d, label, NEKO_ENC_SOURCE_HEADER);

    notify_ready(d, NEKO_READY_LOADING);
    return 0;
}

int neko_doc_feed(neko_doc *d, const uint8_t *bytes, size_t len)
{
    if(!d || !d->started || d->finished) return -1;
    if(len == 0) return 0;
    if(d->enc_known)
    {
        /* BOM skip for the first bytes of a known-encoding stream */
        if(!d->bom_checked)
        {
            if(d->raw_len < 3)
            {
                if(raw_append(d, bytes, len) != 0) return -1;
                if(d->raw_len < 3 && d->enc_id != LXB_ENCODING_UTF_16LE && d->enc_id != LXB_ENCODING_UTF_16BE)
                    return 0;
                d->bom_checked = 1;
                int rc = flush_raw(d);
                if(d->enc_id == LXB_ENCODING_UTF_8 && d->raw_len == 0 && d->dec_started) { /* flushed */ }
                return rc;
            }
        }
        return decode_and_feed(d, bytes, len, 0);
    }

    if(raw_append(d, bytes, len) != 0) return -1;
    sniff_buffered(d, 0);
    if(d->enc_known)
    {
        int rc = flush_raw(d);
        return rc;
    }
    return 0;
}

int neko_doc_end(neko_doc *d)
{
    if(!d || !d->started || d->finished) return -1;
    sniff_buffered(d, 1);
    if(flush_raw(d) != 0) return -1;
    if(d->enc_known && !d->dec_started)
    {
        /* empty body */
        if(decoder_init(d) != 0) return -1;
    }
    if(decode_and_feed(d, NULL, 0, 1) != 0) return -1;
    lxb_status_t st = lxb_html_parse_chunk_end(d->parser);
    if(st != LXB_STATUS_OK)
    {
        snprintf(d->error, sizeof(d->error), "parse finish error %d", (int)st);
        d->finished = 1;
        return -1;
    }
    d->finished = 1;
    d->suppress_hooks = 0;
    d->hooks_enabled = 1;
    d->dom->scripting = d->scripting ? true : false;
    d->dom->node_cb = &d->node_cb;
    d->node_cb.insert = hook_insert;
    d->node_cb.remove = hook_remove;
    d->node_cb.destroy = hook_destroy;
    d->node_cb.set_value = hook_set_value;

    scan_meta_refresh(d);
    notify_ready(d, NEKO_READY_INTERACTIVE);
    if(d->cbs.on_dom_content_loaded) d->cbs.on_dom_content_loaded(d->cbs.user);
    notify_title(d);
    return 0;
}

int neko_doc_load(neko_doc *d, const uint8_t *bytes, size_t len, const char *content_type, const char *fallback_encoding)
{
    if(neko_doc_begin(d, content_type, fallback_encoding) != 0) return -1;
    if(len > 0 && neko_doc_feed(d, bytes, len) != 0) return -1;
    return neko_doc_end(d);
}

void neko_doc_mark_complete(neko_doc *d)
{
    if(!d || d->complete_fired) return;
    d->complete_fired = 1;
    notify_ready(d, NEKO_READY_COMPLETE);
    if(d->cbs.on_load) d->cbs.on_load(d->cbs.user);
}

lxb_html_document_t *neko_doc_html(neko_doc *d) { return d ? d->html : NULL; }
lxb_dom_document_t *neko_doc_dom(neko_doc *d) { return d ? d->dom : NULL; }
const char *neko_doc_encoding(neko_doc *d) { return d ? d->enc_name : ""; }
const char *neko_doc_encoding_source(neko_doc *d)
{
    if(!d) return "default";
    switch(d->enc_source)
    {
    case NEKO_ENC_SOURCE_HEADER: return "header";
    case NEKO_ENC_SOURCE_BOM: return "bom";
    case NEKO_ENC_SOURCE_META: return "meta";
    case NEKO_ENC_SOURCE_FALLBACK: return "fallback";
    default: return "default";
    }
}
int neko_doc_ready_state(neko_doc *d) { return d ? d->ready : 0; }
const char *neko_doc_error(neko_doc *d) { return d ? d->error : "no document"; }
int neko_doc_was_meta_reloaded(neko_doc *d) { (void)d; return 0; }
const char *neko_doc_meta_refresh_url(neko_doc *d) { return d ? d->meta_refresh_url : ""; }
int neko_doc_meta_refresh_delay(neko_doc *d) { return d ? d->meta_refresh_delay : -1; }

size_t neko_doc_title(neko_doc *d, char *buf, size_t cap)
{
    if(cap) buf[0] = 0;
    if(!d || !d->html) return 0;
    size_t len = 0;
    const lxb_char_t *t = lxb_html_document_title(d->html, &len);
    if(!t) return 0;
    size_t n = cap ? (len < cap - 1 ? len : cap - 1) : 0;
    if(cap) { memcpy(buf, t, n); buf[n] = 0; }
    return len;
}

/* ------------------------------------------------------------------ */
/* Fragment parsing / serialization                                    */
/* ------------------------------------------------------------------ */

typedef struct { char *data; size_t len, cap; } strbuf_t;

static lxb_status_t collect_serialized(const lxb_char_t *data, size_t len, void *ctx)
{
    strbuf_t *b = (strbuf_t *)ctx;
    if(b->len + len + 1 > b->cap)
    {
        size_t ncap = b->cap ? b->cap : 256;
        while(ncap < b->len + len + 1) ncap *= 2;
        char *nb = (char *)realloc(b->data, ncap);
        if(!nb) return LXB_STATUS_ERROR_MEMORY_ALLOCATION;
        b->data = nb; b->cap = ncap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = 0;
    return LXB_STATUS_OK;
}

char *neko_doc_inner_html(lxb_dom_node_t *node, size_t *out_len)
{
    strbuf_t b = {0};
    if(out_len) *out_len = 0;
    if(!node) return NULL;
    for(lxb_dom_node_t *c = node->first_child; c; c = c->next)
    {
        if(lxb_html_serialize_tree_cb(c, collect_serialized, &b) != LXB_STATUS_OK) break;
    }
    if(!b.data) { b.data = (char *)calloc(1, 1); }
    if(out_len) *out_len = b.len;
    return b.data;
}

char *neko_doc_outer_html(lxb_dom_node_t *node, size_t *out_len)
{
    strbuf_t b = {0};
    if(out_len) *out_len = 0;
    if(!node) return NULL;
    if(lxb_html_serialize_tree_cb(node, collect_serialized, &b) != LXB_STATUS_OK)
    {
        free(b.data); b.data = NULL; b.len = 0;
    }
    if(!b.data) b.data = (char *)calloc(1, 1);
    if(out_len) *out_len = b.len;
    return b.data;
}

int neko_doc_insert_html(neko_doc *d, lxb_dom_node_t *parent, lxb_dom_node_t *before,
                         lxb_dom_element_t *context, const char *html, size_t len)
{
    if(!d || !d->html || !parent || !html) return -1;
    if(!context) context = d->dom->element;
    if(!context) return -1;
    if(len == 0) return 0;
    lxb_dom_node_t *root = lxb_html_document_parse_fragment(d->html, context, (const lxb_char_t *)html, len);
    if(!root) return -1;
    /* root is the temporary <html> wrapper holding the parsed nodes; move
     * its children into the destination document. */
    lxb_dom_node_t *child = root->first_child;
    while(child)
    {
        lxb_dom_node_t *next = child->next;
        lxb_dom_node_t *move = child;
        if(before) lxb_dom_node_insert_before(before, move);
        else       lxb_dom_node_insert_child(parent, move);
        child = next;
    }
    return 0;
}

/* Simple TODO placeholder: adopt is not implemented because Lexbor's fragment
 * parser already creates nodes with the destination document's allocators
 * when called through lxb_html_document_parse_fragment(). JS bindings should
 * still verify owner_document on inserted nodes. */
