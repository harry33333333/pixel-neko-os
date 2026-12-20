/* ==========================================================================
 * Neko Browse v3 - URL / URLSearchParams (Lexbor URL) and TextEncoder /
 * TextDecoder (Lexbor encoding: UTF-8, GBK/GB18030, Big5, EUC-KR, Shift_JIS,
 * EUC-JP, windows-125x, UTF-16, ...).
 * ==========================================================================
 */
#include "neko_js_internal.h"

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    int error;
} neko_buf_t;

static int neko_buf_add(neko_buf_t *b, const void *data, size_t len)
{
    if (b->len + len + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 128;
        char *p;
        while (cap < b->len + len + 1)
            cap *= 2;
        p = (char *)realloc(b->data, cap);
        if (!p) {
            b->error = 1;
            return -1;
        }
        b->data = p;
        b->cap = cap;
    }
    if (len)
        memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = 0;
    return 0;
}

static lxb_status_t neko_buf_cb(const lxb_char_t *data, size_t len, void *ctx)
{
    neko_buf_t *b = (neko_buf_t *)ctx;
    if (neko_buf_add(b, data, len) < 0)
        return LXB_STATUS_ERROR_MEMORY_ALLOCATION;
    return LXB_STATUS_OK;
}

static lxb_status_t neko_buf_cb_void(const lxb_char_t *data, size_t len, void *ctx)
{
    return neko_buf_cb(data, len, ctx);
}

static char *neko_buf_take(neko_buf_t *b, size_t *out_len)
{
    char *r = b->data;
    if (!r)
        r = neko_strdup("");
    if (out_len)
        *out_len = b->len;
    if (!b->data)
        b->len = 0;
    b->data = NULL;
    b->cap = 0;
    return r;
}

/* ------------------------------------------------------------------------- */
/* generic URL helpers                                                       */
/* ------------------------------------------------------------------------- */

static char *neko_url_part(lxb_url_t *url, int part)
{
    neko_buf_t b;
    lxb_status_t st = LXB_STATUS_OK;
    memset(&b, 0, sizeof(b));
    switch (part) {
    case 0: /* href */
        st = lxb_url_serialize(url, neko_buf_cb, &b, false);
        break;
    case 1: /* origin */
    {
        const char *scheme = (const char *)url->scheme.name.data;
        size_t slen = url->scheme.name.length;
        if (url->scheme.type == LXB_URL_SCHEMEL_TYPE_HTTP ||
            url->scheme.type == LXB_URL_SCHEMEL_TYPE_HTTPS ||
            url->scheme.type == LXB_URL_SCHEMEL_TYPE_WS ||
            url->scheme.type == LXB_URL_SCHEMEL_TYPE_WSS ||
            url->scheme.type == LXB_URL_SCHEMEL_TYPE_FTP) {
            neko_buf_add(&b, scheme, slen);
            neko_buf_add(&b, "://", 3);
            lxb_url_serialize_host(&url->host, neko_buf_cb, &b);
            if (url->has_port) {
                neko_buf_add(&b, ":", 1);
                lxb_url_serialize_port(url, neko_buf_cb, &b);
            }
        } else {
            neko_buf_add(&b, "null", 4);
        }
        break;
    }
    case 2: /* protocol */
        st = lxb_url_serialize_scheme(url, neko_buf_cb, &b);
        neko_buf_add(&b, ":", 1);
        break;
    case 3: /* username */
        st = lxb_url_serialize_username(url, neko_buf_cb, &b);
        break;
    case 4: /* password */
        st = lxb_url_serialize_password(url, neko_buf_cb, &b);
        break;
    case 5: /* host */
        st = lxb_url_serialize_host(&url->host, neko_buf_cb, &b);
        if (url->has_port) {
            neko_buf_add(&b, ":", 1);
            lxb_url_serialize_port(url, neko_buf_cb, &b);
        }
        break;
    case 6: /* hostname */
        st = lxb_url_serialize_host(&url->host, neko_buf_cb, &b);
        break;
    case 7: /* port */
        if (url->has_port)
            st = lxb_url_serialize_port(url, neko_buf_cb, &b);
        break;
    case 8: /* pathname */
        st = lxb_url_serialize_path(&url->path, neko_buf_cb, &b);
        break;
    case 9: /* search */
        if (url->query.data != NULL) {
            neko_buf_add(&b, "?", 1);
            st = lxb_url_serialize_query(url, neko_buf_cb, &b);
        }
        break;
    case 10: /* hash */
        if (url->fragment.data != NULL) {
            neko_buf_add(&b, "#", 1);
            st = lxb_url_serialize_fragment(url, neko_buf_cb, &b);
        }
        break;
    default:
        break;
    }
    (void)st;
    return neko_buf_take(&b, NULL);
}

char *neko_url_component_of(const char *href, int part)
{
    lxb_url_parser_t *p;
    lxb_url_t *u;
    char *out;
    if (!href)
        return neko_strdup("");
    p = lxb_url_parser_create();
    if (!p)
        return neko_strdup("");
    lxb_url_parser_init(p, NULL);
    u = lxb_url_parse(p, NULL, (const lxb_char_t *)href, strlen(href));
    if (!u) {
        lxb_url_parser_memory_destroy(p);
        lxb_url_parser_destroy(p, true);
        return neko_strdup("");
    }
    out = neko_url_part(u, part);
    lxb_url_parser_memory_destroy(p);
    lxb_url_parser_destroy(p, true);
    return out;
}

char *neko_url_origin_of(const char *url_str)
{
    lxb_url_parser_t *p;
    lxb_url_t *u;
    char *out;
    if (!url_str || !*url_str)
        return NULL;
    p = lxb_url_parser_create();
    if (!p)
        return NULL;
    lxb_url_parser_init(p, NULL);
    u = lxb_url_parse(p, NULL, (const lxb_char_t *)url_str, strlen(url_str));
    if (!u) {
        lxb_url_parser_memory_destroy(p);
        lxb_url_parser_destroy(p, true);
        return NULL;
    }
    /* raw query includes delimiter handling done in neko_url_part; for origin
     * use a temporary fake object without fragment concerns */
    out = neko_url_part(u, 1);
    lxb_url_parser_memory_destroy(p);
    lxb_url_parser_destroy(p, true);
    return out;
}

char *neko_url_resolve(neko_js_t *js, const char *base, const char *rel)
{
    lxb_url_parser_t *p;
    lxb_url_t *base_url = NULL, *u = NULL;
    neko_buf_t b;
    (void)js;
    memset(&b, 0, sizeof(b));
    if (!rel)
        return neko_strdup("");
    if (!base || !*base) {
        /* no base: return specifier for absolute URLs, otherwise join as path */
        if (strstr(rel, "://") || rel[0] == '/')
            return neko_strdup(rel);
    }
    p = lxb_url_parser_create();
    if (!p)
        return NULL;
    lxb_url_parser_init(p, NULL);
    if (base && *base)
        base_url = lxb_url_parse(p, NULL, (const lxb_char_t *)base, strlen(base));
    if (base_url)
        u = lxb_url_parse(p, base_url, (const lxb_char_t *)rel, strlen(rel));
    if (u) {
        lxb_url_serialize(u, neko_buf_cb, &b, false);
        lxb_url_parser_memory_destroy(p);
        lxb_url_parser_destroy(p, true);
        return neko_buf_take(&b, NULL);
    }
    lxb_url_parser_memory_destroy(p);
    lxb_url_parser_destroy(p, true);
    /* non-URL base (about:blank, file paths...): do a simple path join */
    if (strstr(rel, "://"))
        return neko_strdup(rel);
    if (base && *base) {
        char *slash = strrchr(base, '/');
        if (slash && rel[0] != '/') {
            size_t n = (size_t)(slash - base + 1) + strlen(rel) + 1;
            char *r = (char *)malloc(n);
            if (r) {
                memcpy(r, base, (size_t)(slash - base + 1));
                strcpy(r + (slash - base + 1), rel);
            }
            return r;
        }
    }
    return neko_strdup(rel);
}

int neko_url_parse_into(const char *base, const char *rel, char **out_href, char **out_origin)
{
    lxb_url_parser_t *p;
    lxb_url_t *base_url = NULL, *u = NULL;
    char *href = NULL, *origin = NULL;
    p = lxb_url_parser_create();
    if (!p)
        return -1;
    lxb_url_parser_init(p, NULL);
    if (base && *base)
        base_url = lxb_url_parse(p, NULL, (const lxb_char_t *)base, strlen(base));
    u = lxb_url_parse(p, base_url, (const lxb_char_t *)rel, strlen(rel));
    if (u) {
        href = neko_url_part(u, 0);
        origin = neko_url_part(u, 1);
    }
    lxb_url_parser_memory_destroy(p);
    lxb_url_parser_destroy(p, true);
    if (!u) {
        free(href);
        free(origin);
        return -1;
    }
    if (out_href)
        *out_href = href;
    else
        free(href);
    if (out_origin)
        *out_origin = origin;
    else
        free(origin);
    return 0;
}

static char *neko_origin_from_url(lxb_url_t *url)
{
    return neko_url_part(url, 1);
}

void neko_update_origin(neko_js_t *js)
{
    char *origin;
    if (!js)
        return;
    origin = neko_url_origin_of(js->url);
    if (origin) {
        snprintf(js->origin, sizeof(js->origin), "%s", origin);
        free(origin);
    } else {
        js->origin[0] = 0;
    }
}

/* ------------------------------------------------------------------------- */
/* base64 / percent helpers                                                  */
/* ------------------------------------------------------------------------- */

static const char neko_b64_tab[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char *neko_b64_encode(const uint8_t *data, size_t len)
{
    size_t out_len = ((len + 2) / 3) * 4;
    char *out = (char *)malloc(out_len + 1);
    size_t i, o = 0;
    if (!out)
        return NULL;
    for (i = 0; i + 2 < len; i += 3) {
        uint32_t v = ((uint32_t)data[i] << 16) | ((uint32_t)data[i + 1] << 8) | data[i + 2];
        out[o++] = neko_b64_tab[(v >> 18) & 63];
        out[o++] = neko_b64_tab[(v >> 12) & 63];
        out[o++] = neko_b64_tab[(v >> 6) & 63];
        out[o++] = neko_b64_tab[v & 63];
    }
    if (i < len) {
        uint32_t v = (uint32_t)data[i] << 16;
        out[o++] = neko_b64_tab[(v >> 18) & 63];
        if (i + 1 < len) {
            v |= (uint32_t)data[i + 1] << 8;
            out[o++] = neko_b64_tab[(v >> 12) & 63];
            out[o++] = neko_b64_tab[(v >> 6) & 63];
            out[o++] = '=';
        } else {
            out[o++] = neko_b64_tab[(v >> 12) & 63];
            out[o++] = '=';
            out[o++] = '=';
        }
    }
    out[o] = 0;
    return out;
}

static int neko_b64_val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

uint8_t *neko_b64_decode(const char *text, size_t len, size_t *out_len)
{
    size_t cap = (len / 4 + 1) * 3 + 4;
    uint8_t *out = (uint8_t *)malloc(cap);
    size_t i, o = 0;
    int vals[4], n = 0;
    if (!out)
        return NULL;
    for (i = 0; i < len; i++) {
        int c = (unsigned char)text[i];
        int v;
        if (c == '=' || c == '\r' || c == '\n' || c == ' ' || c == '\t') {
            if (c == '=') {
                /* flush group as padded */
                if (n >= 2) {
                    if (o + 2 >= cap) {
                        cap *= 2;
                        out = (uint8_t *)realloc(out, cap);
                        if (!out)
                            return NULL;
                    }
                    out[o++] = (uint8_t)((vals[0] << 2) | (vals[1] >> 4));
                    if (n >= 3)
                        out[o++] = (uint8_t)(((vals[1] & 15) << 4) | (vals[2] >> 2));
                }
                n = 0;
            }
            continue;
        }
        v = neko_b64_val(c);
        if (v < 0) {
            free(out);
            return NULL;
        }
        vals[n++] = v;
        if (n == 4) {
            if (o + 3 >= cap) {
                cap *= 2;
                out = (uint8_t *)realloc(out, cap);
                if (!out)
                    return NULL;
            }
            out[o++] = (uint8_t)((vals[0] << 2) | (vals[1] >> 4));
            out[o++] = (uint8_t)(((vals[1] & 15) << 4) | (vals[2] >> 2));
            out[o++] = (uint8_t)(((vals[2] & 3) << 6) | vals[3]);
            n = 0;
        }
    }
    if (n >= 2) {
        if (o + 2 >= cap) {
            cap += 4;
            out = (uint8_t *)realloc(out, cap);
            if (!out)
                return NULL;
        }
        out[o++] = (uint8_t)((vals[0] << 2) | (vals[1] >> 4));
        if (n >= 3)
            out[o++] = (uint8_t)(((vals[1] & 15) << 4) | (vals[2] >> 2));
    }
    if (out_len)
        *out_len = o;
    return out;
}

static int neko_hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

char *neko_percent_decode(const char *s, size_t len, size_t *out_len, int plus_as_space)
{
    char *out = (char *)malloc(len + 1);
    size_t i, o = 0;
    if (!out)
        return NULL;
    for (i = 0; i < len; i++) {
        if (s[i] == '%' && i + 2 < len) {
            int h = neko_hexval((unsigned char)s[i + 1]);
            int l = neko_hexval((unsigned char)s[i + 2]);
            if (h >= 0 && l >= 0) {
                out[o++] = (char)((h << 4) | l);
                i += 2;
                continue;
            }
        }
        if (plus_as_space && s[i] == '+')
            out[o++] = ' ';
        else
            out[o++] = s[i];
    }
    out[o] = 0;
    if (out_len)
        *out_len = o;
    return out;
}

char *neko_percent_encode(const char *s, size_t len, int space_as_plus)
{
    size_t cap = len * 3 + 1;
    char *out = (char *)malloc(cap);
    size_t i, o = 0;
    static const char hex[] = "0123456789ABCDEF";
    if (!out)
        return NULL;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '*' || c == '-' || c == '.' || c == '_') {
            out[o++] = (char)c;
        } else if (c == ' ' && space_as_plus) {
            out[o++] = '+';
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = 0;
    return out;
}

/* ------------------------------------------------------------------------- */
/* text decoding / encoding                                                  */
/* ------------------------------------------------------------------------- */

int neko_encoding_name_canonical(const char *label, char **out)
{
    const lxb_encoding_data_t *data;
    char lower[64];
    size_t i, len;
    if (out)
        *out = NULL;
    if (!label)
        label = "utf-8";
    len = strlen(label);
    if (len >= sizeof(lower))
        len = sizeof(lower) - 1;
    for (i = 0; i < len; i++) {
        char c = label[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        lower[i] = c;
    }
    lower[len] = 0;
    data = lxb_encoding_data_by_name((const lxb_char_t *)lower, len);
    if (!data)
        return -1;
    if (out)
        *out = neko_strdup((const char *)data->name);
    return 0;
}

/* Decode input bytes using Lexbor encoding `encoding` into a UTF-8 buffer. */
int neko_decode_text(const char *encoding, const uint8_t *bytes, size_t len,
                     int fatal, int ignore_bom, char **out, size_t *out_len,
                     char **out_encoding)
{
    const lxb_encoding_data_t *decoder;
    lxb_encoding_decode_t dec;
    lxb_codepoint_t cp[4096];
    lxb_char_t outbuf[4096];
    const lxb_encoding_data_t *utf8 = lxb_encoding_data(LXB_ENCODING_UTF_8);
    lxb_encoding_encode_t enc;
    const lxb_char_t *p, *end;
    lxb_status_t st, de;
    neko_buf_t b;
    char name_buf[64];
    const char *label = encoding ? encoding : "utf-8";
    char *canon = NULL;
    memset(&b, 0, sizeof(b));
    if (out)
        *out = NULL;
    if (out_len)
        *out_len = 0;
    if (neko_encoding_name_canonical(label, &canon) < 0)
        return -1;
    snprintf(name_buf, sizeof(name_buf), "%s", canon ? canon : "utf-8");
    if (out_encoding)
        *out_encoding = neko_strdup(name_buf);
    decoder = lxb_encoding_data_by_name((const lxb_char_t *)name_buf, strlen(name_buf));
    free(canon);
    if (!decoder)
        return -1;
    if (!ignore_bom) {
        if (decoder->encoding == LXB_ENCODING_UTF_8 &&
            len >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
            bytes += 3;
            len -= 3;
        } else if (decoder->encoding == LXB_ENCODING_UTF_16LE &&
                   len >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
            bytes += 2;
            len -= 2;
        } else if (decoder->encoding == LXB_ENCODING_UTF_16BE &&
                   len >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) {
            bytes += 2;
            len -= 2;
        }
    }
    lxb_encoding_decode_init(&dec, decoder, cp, sizeof(cp) / sizeof(cp[0]));
    if (!fatal) {
        lxb_encoding_decode_replace_set(&dec, LXB_ENCODING_REPLACEMENT_BUFFER,
                                        LXB_ENCODING_REPLACEMENT_BUFFER_LEN);
    }
    lxb_encoding_encode_init(&enc, utf8, outbuf, sizeof(outbuf));
    p = (const lxb_char_t *)bytes;
    end = p + len;
    st = LXB_STATUS_OK;
    do {
        const lxb_codepoint_t *cp_begin, *cp_end;
        size_t used;
        de = decoder->decode(&dec, &p, end);
        if (fatal && de != LXB_STATUS_OK && de != LXB_STATUS_SMALL_BUFFER)
            goto fatal_error;
        cp_begin = cp;
        used = lxb_encoding_decode_buf_used(&dec);
        cp_end = cp_begin + used;
        while (cp_begin < cp_end) {
            lxb_status_t es = utf8->encode(&enc, &cp_begin, cp_end);
            size_t olen = lxb_encoding_encode_buf_used(&enc);
            if (neko_buf_add(&b, outbuf, olen) < 0) {
                st = LXB_STATUS_ERROR_MEMORY_ALLOCATION;
                goto done;
            }
            lxb_encoding_encode_buf_used_set(&enc, 0);
            if (es != LXB_STATUS_SMALL_BUFFER && cp_begin >= cp_end)
                break;
        }
        lxb_encoding_decode_buf_used_set(&dec, 0);
    } while (de == LXB_STATUS_SMALL_BUFFER);
    (void)lxb_encoding_decode_finish(&dec);
    if (lxb_encoding_decode_buf_used(&dec)) {
        const lxb_codepoint_t *cp_begin = cp;
        const lxb_codepoint_t *cp_end = cp_begin + lxb_encoding_decode_buf_used(&dec);
        while (cp_begin < cp_end) {
            lxb_status_t es = utf8->encode(&enc, &cp_begin, cp_end);
            size_t olen = lxb_encoding_encode_buf_used(&enc);
            if (neko_buf_add(&b, outbuf, olen) < 0)
                break;
            lxb_encoding_encode_buf_used_set(&enc, 0);
            if (es != LXB_STATUS_SMALL_BUFFER && cp_begin >= cp_end)
                break;
        }
    }
    if (b.error) {
        st = LXB_STATUS_ERROR_MEMORY_ALLOCATION;
        goto done;
    }
    (void)lxb_encoding_encode_finish(&enc);
    if (lxb_encoding_encode_buf_used(&enc))
        neko_buf_add(&b, outbuf, lxb_encoding_encode_buf_used(&enc));
    if (out)
        *out = neko_buf_take(&b, out_len);
    else if (out_len)
        *out_len = b.len;
    free(b.data);
    return 0;

fatal_error:
    st = LXB_STATUS_ERROR;
done:
    free(b.data);
    if (out_encoding) {
        free(*out_encoding);
        *out_encoding = NULL;
    }
    (void)st;
    return -1;
}

int neko_encode_utf8(const char *input, size_t len, char **out, size_t *out_len)
{
    if (out)
        *out = neko_strndup(input ? input : "", len);
    if (out_len)
        *out_len = len;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* URL object                                                                */
/* ------------------------------------------------------------------------- */

static void neko_url_release(neko_url_t *u)
{
    if (!u)
        return;
    if (u->parser) {
        lxb_url_parser_memory_destroy(u->parser);
        lxb_url_parser_destroy(u->parser, true);
        u->parser = NULL;
    }
    u->url = NULL;
}

static int neko_url_init(neko_url_t *u, const char *href, size_t href_len,
                         const char *base, size_t base_len, int *bad_base)
{
    lxb_url_t *base_url = NULL;
    if (bad_base)
        *bad_base = 0;
    u->parser = lxb_url_parser_create();
    if (!u->parser)
        return -1;
    lxb_url_parser_init(u->parser, NULL);
    if (base && base_len > 0) {
        base_url = lxb_url_parse(u->parser, NULL, (const lxb_char_t *)base, base_len);
        if (!base_url) {
            if (bad_base)
                *bad_base = 1;
            neko_url_release(u);
            return -1;
        }
    }
    u->url = lxb_url_parse(u->parser, base_url, (const lxb_char_t *)href, href_len);
    if (!u->url) {
        neko_url_release(u);
        return -1;
    }
    return 0;
}

static JSValue neko_url_obj_create(neko_js_t *js, JSValueConst new_target,
                                   const char *href, size_t href_len,
                                   const char *base, size_t base_len)
{
    JSContext *ctx = js->ctx;
    neko_url_t *u = NULL;
    JSValue obj;
    int bad_base = 0;
    obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_URL, sizeof(neko_url_t), (void **)&u);
    if (JS_IsException(obj))
        return obj;
    u->search_params = JS_UNDEFINED;
    if (neko_url_init(u, href, href_len, base, base_len, &bad_base) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowTypeError(ctx, "%s", bad_base ? "Invalid base URL" : "Invalid URL");
    }
    return obj;
}

/* create URLSearchParams wrapper.  If sp_in is non-NULL it is adopted. */
static JSValue neko_params_obj_create(neko_js_t *js, JSValueConst new_target,
                                      lxb_url_search_params_t *sp_in,
                                      lxb_url_parser_t *parser, lexbor_mraw_t *mraw,
                                      int owns_mraw, neko_url_t *owner,
                                      JSValueConst owner_obj, const char *init, size_t init_len)
{
    JSContext *ctx = js->ctx;
    neko_urlparams_t *pp = NULL;
    JSValue obj;
    lxb_url_search_params_t *sp = sp_in;
    if (getenv("NEKO_DEBUG_URL")) fprintf(stderr, "[params] create iface=%d mraw=%p init=%p len=%zu\n", NEKO_IF_URLSearchParams, (void *)mraw, (const void *)init, init_len);
    obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_URLSearchParams,
                                 sizeof(neko_urlparams_t), (void **)&pp);
    if (getenv("NEKO_DEBUG_URL")) fprintf(stderr, "[params] wrapper=%p pp=%p\n", (void *)(intptr_t)JS_VALUE_GET_PTR(obj), (void *)pp);
    if (JS_IsException(obj))
        return obj;
    pp->parser = parser;
    pp->mraw = mraw;
    pp->owns_mraw = owns_mraw;
    pp->owner = owner;
    pp->owner_obj = (owner && JS_IsObject(owner_obj)) ? JS_DupValue(ctx, owner_obj) : JS_UNDEFINED;
    if (!sp) {
        if (getenv("NEKO_DEBUG_URL")) fprintf(stderr, "[params] init lexbor\n");
        if (!mraw) {
            pp->mraw = lexbor_mraw_create();
            if (!pp->mraw || lexbor_mraw_init(pp->mraw, 256) != LXB_STATUS_OK) {
                if (pp->mraw) {
                    lexbor_mraw_destroy(pp->mraw, true);
                    pp->mraw = NULL;
                }
                JS_FreeValue(ctx, obj);
                return JS_ThrowInternalError(ctx, "out of memory");
            }
            pp->owns_mraw = 1;
            mraw = pp->mraw;
        }
        sp = lxb_url_search_params_init(mraw, (const lxb_char_t *)init, init_len);
        if (getenv("NEKO_DEBUG_URL")) fprintf(stderr, "[params] sp=%p\n", (void *)sp);
        if (!sp) {
            JS_FreeValue(ctx, obj);
            return JS_ThrowTypeError(ctx, "Invalid URLSearchParams initializer");
        }
    }
    pp->params = sp;
    return obj;
}

static void neko_url_reload_params(neko_js_t *js, neko_url_t *u)
{
    neko_urlparams_t *pp;
    lxb_url_search_params_t *sp;
    if (JS_IsUndefined(u->search_params))
        return;
    pp = (neko_urlparams_t *)neko_get_opaque(js, u->search_params, NULL);
    if (!pp || !pp->mraw)
        return;
    sp = lxb_url_search_params_init(pp->mraw,
                                    u->url->query.data ? u->url->query.data : (const lxb_char_t *)"",
                                    u->url->query.data ? u->url->query.length : 0);
    if (sp) {
        if (pp->params)
            lxb_url_search_params_destroy(pp->params);
        pp->params = sp;
    }
}

void neko_urlparams_sync_to_url(neko_urlparams_t *pp)
{
    neko_buf_t b;
    if (!pp || !pp->owner || !pp->owner->url || !pp->params)
        return;
    memset(&b, 0, sizeof(b));
    lxb_url_search_params_serialize(pp->params, neko_buf_cb_void, &b);
    lxb_url_api_search_set(pp->owner->url, pp->owner->parser,
                           (const lxb_char_t *)(b.data ? b.data : ""), b.len);
    free(b.data);
}

void neko_url_sync_from_urlparams(neko_js_t *js, neko_url_t *url)
{
    neko_url_reload_params(js, url);
}

JSValue neko_url_search_params_get(neko_js_t *js, neko_url_t *url, JSValueConst url_obj)
{
    JSContext *ctx = js->ctx;
    JSValue params;
    if (getenv("NEKO_DEBUG_URL")) fprintf(stderr, "[params] get search_params=%d data=%p\n", (int)(!JS_IsUndefined(url->search_params)), (void *)(url->url ? url->url->query.data : NULL));
    if (!JS_IsUndefined(url->search_params))
        return JS_DupValue(ctx, url->search_params);
    params = neko_params_obj_create(js, JS_UNDEFINED, NULL, NULL,
                                    NULL, 0,
                                    url, url_obj,
                                    (const char *)(url->url->query.data ? url->url->query.data : (const lxb_char_t *)""),
                                    url->url->query.data ? url->url->query.length : 0);
    if (JS_IsException(params))
        return params;
    url->search_params = params; /* strong ref, marked by neko_url_mark; GC owns it */
    return JS_DupValue(ctx, params);
}

JSValue neko_url_construct(neko_js_t *js, JSValueConst new_target, int iface,
                           int argc, JSValueConst *argv)
{
    JSContext *ctx = js->ctx;
    if (iface == NEKO_IF_URL) {
        const char *href = NULL, *base = NULL;
        size_t href_len = 0, base_len = 0;
        int have_base = 0;
        if (argc < 1 || neko_is_nullish(argv[0])) {
            const char *s = "undefined";
            return neko_url_obj_create(js, new_target, s, strlen(s), NULL, 0);
        }
        if (neko_arg_string(ctx, argv[0], &href, &href_len) < 0)
            return JS_EXCEPTION;
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            if (neko_arg_string(ctx, argv[1], &base, &base_len) < 0) {
                JS_FreeCString(ctx, href);
                return JS_EXCEPTION;
            }
            have_base = 1;
        }
        {
            JSValue r = neko_url_obj_create(js, new_target, href, href_len, base, have_base ? base_len : 0);
            JS_FreeCString(ctx, href);
            if (have_base)
                JS_FreeCString(ctx, base);
            return r;
        }
    }
    if (iface == NEKO_IF_URLSearchParams) {
        lxb_url_search_params_t *sp = NULL;
        lexbor_mraw_t *mraw = NULL;
        char *init = NULL;
        size_t init_len = 0;
        int owns = 0;
        JSValue r;
        const char *s = "";
        size_t slen = 0;
        int have_init = 0;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            int got_iface = -1;
            void *op = neko_get_opaque(js, argv[0], &got_iface);
            if (op && got_iface == NEKO_IF_URLSearchParams) {
                neko_urlparams_t *other = (neko_urlparams_t *)op;
                neko_buf_t b;
                memset(&b, 0, sizeof(b));
                lxb_url_search_params_serialize(other->params, neko_buf_cb_void, &b);
                s = b.data ? b.data : "";
                slen = b.len;
                have_init = 1;
                init = b.data;
            } else if (JS_IsObject(argv[0])) {
                /* own enumerable properties become name=value pairs */
                JSPropertyEnum *props = NULL;
                uint32_t nprops = 0, i;
                neko_buf_t b;
                memset(&b, 0, sizeof(b));
                if (JS_GetOwnPropertyNames(ctx, &props, &nprops, argv[0],
                                           JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
                    for (i = 0; i < nprops; i++) {
                        const char *key = JS_AtomToCString(ctx, props[i].atom);
                        JSValue val = JS_GetProperty(ctx, argv[0], props[i].atom);
                        char *vs = neko_value_to_utf8(ctx, val, NULL);
                        char *ek, *ev;
                        size_t ekl, evl;
                        JS_FreeValue(ctx, val);
                        if (!key || !vs) {
                            if (key) JS_FreeCString(ctx, key);
                            free(vs);
                            if (b.data) neko_buf_add(&b, "&", 1);
                            continue;
                        }
                        ek = neko_percent_encode(key, strlen(key), 1);
                        ev = neko_percent_encode(vs, strlen(vs), 1);
                        if (b.len > 0)
                            neko_buf_add(&b, "&", 1);
                        if (ek) neko_buf_add(&b, ek, strlen(ek));
                        neko_buf_add(&b, "=", 1);
                        if (ev) neko_buf_add(&b, ev, strlen(ev));
                        free(ek); free(ev); free(vs);
                        JS_FreeCString(ctx, key);
                    }
                    JS_FreePropertyEnum(ctx, props, nprops);
                }
                s = b.data ? b.data : "";
                slen = b.len;
                init = b.data;
                have_init = 1;
            } else {
                if (neko_arg_string(ctx, argv[0], &s, &slen) < 0)
                    return JS_EXCEPTION;
                have_init = 2;
            }
        }
        if (!have_init) {
            s = "";
            slen = 0;
        }
        const char *q = s;
        size_t qlen = slen;
        if (q && qlen > 0 && q[0] == '?') {
            q++;
            qlen--;
        }
        mraw = lexbor_mraw_create();
        if (!mraw || lexbor_mraw_init(mraw, 256) != LXB_STATUS_OK) {
            if (mraw) lexbor_mraw_destroy(mraw, true);
            if (have_init == 1) free(init);
            if (have_init == 2) JS_FreeCString(ctx, s);
            return JS_ThrowInternalError(ctx, "out of memory");
        }
        sp = lxb_url_search_params_init(mraw, (const lxb_char_t *)q, qlen);
        if (have_init == 1)
            free(init);
        if (have_init == 2)
            JS_FreeCString(ctx, s);
        if (!sp) {
            lexbor_mraw_destroy(mraw, true);
            return JS_ThrowTypeError(ctx, "Invalid URLSearchParams initializer");
        }
        owns = 1;
        r = neko_params_obj_create(js, new_target, sp, NULL, mraw, owns, NULL,
                                   JS_UNDEFINED, NULL, 0);
        return r;
    }
    if (iface == NEKO_IF_TextEncoder) {
        void *op = NULL;
        JSValue obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_TextEncoder,
                                             sizeof(neko_text_encoder_t), &op);
        if (!JS_IsException(obj))
            ((neko_text_encoder_t *)op)->js = js;
        return obj;
    }
    if (iface == NEKO_IF_TextDecoder) {
        const char *label = "utf-8";
        size_t label_len = 0;
        int fatal = 0, ignore_bom = 0;
        char *canon = NULL;
        neko_text_decoder_t *td = NULL;
        JSValue obj;
        if (argc > 0 && !neko_is_nullish(argv[0])) {
            if (neko_arg_string(ctx, argv[0], &label, &label_len) < 0)
                return JS_EXCEPTION;
        } else {
            label = "utf-8";
            label_len = 5;
        }
        if (neko_encoding_name_canonical(label, &canon) < 0) {
            if (argc > 0 && !neko_is_nullish(argv[0]))
                JS_FreeCString(ctx, label);
            return JS_ThrowRangeError(ctx, "The encoding label provided ('%.*s') is not supported",
                                      (int)label_len, label);
        }
        if (argc > 0 && !neko_is_nullish(argv[0]))
            JS_FreeCString(ctx, label);
        if (argc > 1 && JS_IsObject(argv[1])) {
            JSValue v = JS_GetPropertyStr(ctx, argv[1], "fatal");
            if (!JS_IsException(v) && !JS_IsUndefined(v)) { int b = 0; if (JS_ToBool(ctx, v) > 0) b = 1; fatal = b; }
            JS_FreeValue(ctx, v);
            v = JS_GetPropertyStr(ctx, argv[1], "ignoreBOM");
            if (!JS_IsException(v) && !JS_IsUndefined(v)) { int b = 0; if (JS_ToBool(ctx, v) > 0) b = 1; ignore_bom = b; }
            JS_FreeValue(ctx, v);
        }
        obj = neko_new_wrapper_proto(js, new_target, NEKO_IF_TextDecoder,
                                     sizeof(neko_text_decoder_t), (void **)&td);
        if (JS_IsException(obj)) {
            free(canon);
            return obj;
        }
        td->js = js;
        td->encoding = canon ? canon : neko_strdup("utf-8");
        td->fatal = fatal;
        td->ignore_bom = ignore_bom;
        return obj;
    }
    return JS_ThrowTypeError(ctx, "Illegal constructor");
}

/* ------------------------------------------------------------------------- */
/* finalize / mark                                                           */
/* ------------------------------------------------------------------------- */

int neko_url_finalize(neko_js_t *js, int iface, void *opaque)
{
    JSContext *ctx = js->ctx;
    if (iface == NEKO_IF_URL) {
        neko_url_t *u = (neko_url_t *)opaque;
        /* u->search_params is a GC-traced (marked) reference; do not free JS
         * values from the finalizer.  The params object keeps the URL wrapper
         * alive through owner_obj while it exists, and owns its own Lexbor
         * mraw, so finalization order between the two is safe. */
        neko_url_release(u);
        return 0;
    }
    if (iface == NEKO_IF_URLSearchParams) {
        neko_urlparams_t *pp = (neko_urlparams_t *)opaque;
        if (pp->params)
            lxb_url_search_params_destroy(pp->params);
        if (pp->mraw)
            lexbor_mraw_destroy(pp->mraw, true);
        return 0;
    }
    if (iface == NEKO_IF_TextDecoder) {
        neko_text_decoder_t *td = (neko_text_decoder_t *)opaque;
        free(td->encoding);
        return 0;
    }
    (void)ctx;
    return 0;
}

void neko_url_mark(neko_js_t *js, int iface, void *opaque, JS_MarkFunc *mark_func)
{
    if (iface == NEKO_IF_URL) {
        neko_url_t *u = (neko_url_t *)opaque;
        if (!JS_IsUndefined(u->search_params))
            JS_MarkValue(js->rt, u->search_params, mark_func);
    } else if (iface == NEKO_IF_URLSearchParams) {
        neko_urlparams_t *pp = (neko_urlparams_t *)opaque;
        if (JS_IsObject(pp->owner_obj))
            JS_MarkValue(js->rt, pp->owner_obj, mark_func);
    }
}

/* ------------------------------------------------------------------------- */
/* URL dispatch                                                              */
/* ------------------------------------------------------------------------- */

static JSValue neko_url_getter(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_url_t *u = (neko_url_t *)neko_this_iface(ctx, this_val, NEKO_IF_URL, "URL");
    int part;
    if (!u)
        return JS_EXCEPTION;
    switch (attr_id) {
    case NEKO_ATTR_URL_href: part = 0; break;
    case NEKO_ATTR_URL_origin: part = 1; break;
    case NEKO_ATTR_URL_protocol: part = 2; break;
    case NEKO_ATTR_URL_username: part = 3; break;
    case NEKO_ATTR_URL_password: part = 4; break;
    case NEKO_ATTR_URL_host: part = 5; break;
    case NEKO_ATTR_URL_hostname: part = 6; break;
    case NEKO_ATTR_URL_port: part = 7; break;
    case NEKO_ATTR_URL_pathname: part = 8; break;
    case NEKO_ATTR_URL_search: part = 9; break;
    case NEKO_ATTR_URL_hash: part = 10; break;
    case NEKO_ATTR_URL_searchParams:
        return neko_url_search_params_get(js, u, this_val);
    default:
        return JS_ThrowTypeError(ctx, "Unknown URL attribute");
    }
    {
        char *s = neko_url_part(u->url, part);
        JSValue r;
        if (!s)
            return JS_ThrowInternalError(ctx, "out of memory");
        r = JS_NewString(ctx, s);
        free(s);
        return r;
    }
}

static JSValue neko_url_setter(JSContext *ctx, JSValueConst this_val, int attr_id, JSValueConst val)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_url_t *u = (neko_url_t *)neko_this_iface(ctx, this_val, NEKO_IF_URL, "URL");
    const char *s;
    size_t len = 0;
    if (!u)
        return JS_EXCEPTION;
    if (neko_arg_string(ctx, val, &s, &len) < 0)
        return JS_EXCEPTION;
    switch (attr_id) {
    case NEKO_ATTR_URL_href: lxb_url_api_href_set(u->url, u->parser, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_protocol: lxb_url_api_protocol_set(u->url, u->parser, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_username: lxb_url_api_username_set(u->url, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_password: lxb_url_api_password_set(u->url, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_host: lxb_url_api_host_set(u->url, u->parser, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_hostname: lxb_url_api_hostname_set(u->url, u->parser, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_port: lxb_url_api_port_set(u->url, u->parser, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_pathname: lxb_url_api_pathname_set(u->url, u->parser, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_search: lxb_url_api_search_set(u->url, u->parser, (const lxb_char_t *)s, len); break;
    case NEKO_ATTR_URL_hash: lxb_url_api_hash_set(u->url, u->parser, (const lxb_char_t *)s, len); break;
    default: break;
    }
    JS_FreeCString(ctx, s);
    if (attr_id == NEKO_ATTR_URL_href || attr_id == NEKO_ATTR_URL_search)
        neko_url_reload_params(js, u);
    return JS_UNDEFINED;
}

JSValue neko_url_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id,
                          int is_set, JSValueConst val, int method_id,
                          int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_url_t *u;
    (void)val;
    if (method_id < 0)
        return is_set ? neko_url_setter(ctx, this_val, attr_id, val) : neko_url_getter(ctx, this_val, attr_id);
    u = (neko_url_t *)neko_this_iface(ctx, this_val, NEKO_IF_URL, "URL");
    if (!u)
        return JS_EXCEPTION;
    switch (method_id) {
    case NEKO_M_URL_toString:
    case NEKO_M_URL_toJSON: {
        char *s = neko_url_part(u->url, 0);
        JSValue r = JS_NewString(ctx, s ? s : "");
        free(s);
        return r;
    }
    default:
        break;
    }
    (void)js;
    return JS_ThrowTypeError(ctx, "Unknown URL method");
}

/* ------------------------------------------------------------------------- */
/* URLSearchParams dispatch                                                  */
/* ------------------------------------------------------------------------- */

static JSValue neko_params_getter(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_urlparams_t *pp = (neko_urlparams_t *)neko_this_iface(ctx, this_val, NEKO_IF_URLSearchParams, "URLSearchParams");
    if (!pp)
        return JS_EXCEPTION;
    if (attr_id == NEKO_ATTR_URLSearchParams_size)
        return JS_NewUint32(ctx, (uint32_t)pp->params->length);
    return JS_ThrowTypeError(ctx, "Unknown URLSearchParams attribute");
}

JSValue neko_urlparams_dispatch(JSContext *ctx, JSValueConst this_val, int attr_id,
                                int is_set, JSValueConst val, int method_id,
                                int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    neko_urlparams_t *pp;
    lxb_url_search_params_t *sp;
    (void)val;
    if (method_id < 0) {
        if (is_set)
            return JS_UNDEFINED;
        return neko_params_getter(ctx, this_val, attr_id);
    }
    pp = (neko_urlparams_t *)neko_this_iface(ctx, this_val, NEKO_IF_URLSearchParams, "URLSearchParams");
    if (!pp)
        return JS_EXCEPTION;
    sp = pp->params;
    switch (method_id) {
    case NEKO_M_URLSearchParams_append:
    case NEKO_M_URLSearchParams_set: {
        const char *n, *v;
        size_t nl = 0, vl = 0;
        if (argc < 2)
            return JS_ThrowTypeError(ctx, "URLSearchParams: 2 arguments required");
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0)
            return JS_EXCEPTION;
        if (neko_arg_string(ctx, argv[1], &v, &vl) < 0) {
            JS_FreeCString(ctx, n);
            return JS_EXCEPTION;
        }
        if (method_id == NEKO_M_URLSearchParams_append)
            lxb_url_search_params_append(sp, (const lxb_char_t *)n, nl, (const lxb_char_t *)v, vl);
        else
            lxb_url_search_params_set(sp, (const lxb_char_t *)n, nl, (const lxb_char_t *)v, vl);
        JS_FreeCString(ctx, n);
        JS_FreeCString(ctx, v);
        neko_urlparams_sync_to_url(pp);
        return JS_UNDEFINED;
    }
    case NEKO_M_URLSearchParams_delete: {
        const char *n;
        size_t nl = 0;
        if (argc < 1)
            return JS_UNDEFINED;
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0)
            return JS_EXCEPTION;
        lxb_url_search_params_delete(sp, (const lxb_char_t *)n, nl, NULL, 0);
        JS_FreeCString(ctx, n);
        neko_urlparams_sync_to_url(pp);
        return JS_UNDEFINED;
    }
    case NEKO_M_URLSearchParams_get: {
        const char *n;
        size_t nl = 0;
        lexbor_str_t *sv;
        if (argc < 1)
            return JS_NULL;
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0)
            return JS_EXCEPTION;
        sv = lxb_url_search_params_get(sp, (const lxb_char_t *)n, nl);
        JS_FreeCString(ctx, n);
        if (!sv)
            return JS_NULL;
        return JS_NewStringLen(ctx, (const char *)sv->data, sv->length);
    }
    case NEKO_M_URLSearchParams_getAll: {
        const char *n;
        size_t nl = 0, count, i;
        lexbor_str_t **buf;
        JSValue arr;
        if (argc < 1)
            return JS_NewArray(ctx);
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0)
            return JS_EXCEPTION;
        count = lxb_url_search_params_get_count(sp, (const lxb_char_t *)n, nl);
        arr = JS_NewArray(ctx);
        if (count == 0) {
            JS_FreeCString(ctx, n);
            return arr;
        }
        buf = (lexbor_str_t **)calloc(count, sizeof(*buf));
        if (!buf) {
            JS_FreeCString(ctx, n);
            JS_FreeValue(ctx, arr);
            return JS_ThrowInternalError(ctx, "out of memory");
        }
        count = lxb_url_search_params_get_all(sp, (const lxb_char_t *)n, nl, buf, count);
        for (i = 0; i < count; i++)
            JS_SetPropertyUint32(ctx, arr, (uint32_t)i,
                                 JS_NewStringLen(ctx, (const char *)buf[i]->data, buf[i]->length));
        free(buf);
        JS_FreeCString(ctx, n);
        return arr;
    }
    case NEKO_M_URLSearchParams_has: {
        const char *n, *v = NULL;
        size_t nl = 0, vl = 0;
        int r;
        if (argc < 1)
            return JS_NewBool(ctx, 0);
        if (neko_arg_string(ctx, argv[0], &n, &nl) < 0)
            return JS_EXCEPTION;
        if (argc > 1 && !neko_is_nullish(argv[1])) {
            if (neko_arg_string(ctx, argv[1], &v, &vl) < 0) {
                JS_FreeCString(ctx, n);
                return JS_EXCEPTION;
            }
        }
        r = lxb_url_search_params_has(sp, (const lxb_char_t *)n, nl,
                                      (const lxb_char_t *)v, vl) ? 1 : 0;
        JS_FreeCString(ctx, n);
        if (v)
            JS_FreeCString(ctx, v);
        return JS_NewBool(ctx, r);
    }
    case NEKO_M_URLSearchParams_sort:
        lxb_url_search_params_sort(sp);
        neko_urlparams_sync_to_url(pp);
        return JS_UNDEFINED;
    case NEKO_M_URLSearchParams_forEach: {
        lxb_url_search_entry_t *e;
        JSValue cb, this_arg;
        int callable;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "URLSearchParams.forEach: callback required");
        cb = argv[0];
        this_arg = argc > 1 ? argv[1] : JS_UNDEFINED;
        callable = JS_IsFunction(ctx, cb);
        if (!callable)
            return JS_ThrowTypeError(ctx, "URLSearchParams.forEach: callback is not a function");
        for (e = sp->first; e; e = e->next) {
            JSValue av[3], r;
            av[0] = JS_NewStringLen(ctx, (const char *)e->value.data, e->value.length);
            av[1] = JS_NewStringLen(ctx, (const char *)e->name.data, e->name.length);
            av[2] = JS_DupValue(ctx, this_val);
            neko_exec_begin(js);
            r = JS_Call(ctx, cb, this_arg, 3, av);
            neko_exec_end(js);
            JS_FreeValue(ctx, av[0]);
            JS_FreeValue(ctx, av[1]);
            JS_FreeValue(ctx, av[2]);
            if (JS_IsException(r)) {
                neko_capture_exception(js, "URLSearchParams.forEach");
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, r);
        }
        return JS_UNDEFINED;
    }
    case NEKO_M_URLSearchParams_toString: {
        neko_buf_t b;
        JSValue r;
        memset(&b, 0, sizeof(b));
        lxb_url_search_params_serialize(sp, neko_buf_cb_void, &b);
        r = JS_NewStringLen(ctx, b.data ? b.data : "", b.len);
        free(b.data);
        return r;
    }
    default:
        break;
    }
    return JS_ThrowTypeError(ctx, "Unknown URLSearchParams method");
}

/* ------------------------------------------------------------------------- */
/* TextEncoder / TextDecoder dispatch                                        */
/* ------------------------------------------------------------------------- */

static JSValue neko_encoder_getter(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    if (!neko_this_iface(ctx, this_val, NEKO_IF_TextEncoder, "TextEncoder"))
        return JS_EXCEPTION;
    (void)attr_id;
    return JS_NewString(ctx, "utf-8");
}

static JSValue neko_decoder_getter(JSContext *ctx, JSValueConst this_val, int attr_id)
{
    neko_text_decoder_t *td = (neko_text_decoder_t *)neko_this_iface(ctx, this_val, NEKO_IF_TextDecoder, "TextDecoder");
    if (!td)
        return JS_EXCEPTION;
    switch (attr_id) {
    case NEKO_ATTR_TextDecoder_encoding: return JS_NewString(ctx, td->encoding);
    case NEKO_ATTR_TextDecoder_fatal: return JS_NewBool(ctx, td->fatal);
    case NEKO_ATTR_TextDecoder_ignoreBOM: return JS_NewBool(ctx, td->ignore_bom);
    default: return JS_ThrowTypeError(ctx, "Unknown TextDecoder attribute");
    }
}

static int neko_get_input_bytes(JSContext *ctx, JSValueConst v, const uint8_t **data, size_t *len)
{
    JSValue ab;
    size_t off = 0, blen = 0, bpe = 1;
    if (JS_IsArrayBuffer(v)) {
        *data = JS_GetArrayBuffer(ctx, len, v);
        return *data ? 0 : -1;
    }
    ab = JS_GetTypedArrayBuffer(ctx, v, &off, &blen, &bpe);
    if (JS_IsException(ab)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        return -1;
    }
    {
        size_t total = 0;
        uint8_t *p = JS_GetArrayBuffer(ctx, &total, ab);
        if (!p) {
            JS_FreeValue(ctx, ab);
            return -1;
        }
        if (off > total)
            off = total;
        if (blen > total - off)
            blen = total - off;
        *data = p + off;
        *len = blen;
    }
    JS_FreeValue(ctx, ab);
    return 0;
}

JSValue neko_textcodec_dispatch(JSContext *ctx, JSValueConst this_val, int iface,
                                int attr_id, int is_set, JSValueConst val,
                                int method_id, int argc, JSValueConst *argv)
{
    neko_js_t *js = neko_js_from_ctx(ctx);
    (void)val;
    if (iface == NEKO_IF_TextEncoder) {
        if (method_id < 0)
            return neko_encoder_getter(ctx, this_val, attr_id);
        if (!neko_this_iface(ctx, this_val, NEKO_IF_TextEncoder, "TextEncoder"))
            return JS_EXCEPTION;
        switch (method_id) {
        case NEKO_M_TextEncoder_encode: {
            const char *s = "";
            size_t len = 0;
            JSValue r;
            if (argc > 0 && !neko_is_nullish(argv[0])) {
                if (neko_arg_string(ctx, argv[0], &s, &len) < 0)
                    return JS_EXCEPTION;
            } else if (argc > 0) {
                s = "null";
                len = 4;
            }
            r = JS_NewUint8ArrayCopy(ctx, (const uint8_t *)s, len);
            if (argc > 0 && !neko_is_nullish(argv[0]))
                JS_FreeCString(ctx, s);
            return r;
        }
        case NEKO_M_TextEncoder_encodeInto: {
            const char *s = "";
            size_t len = 0, dst_len = 0;
            uint8_t *dst;
            size_t n;
            JSValue out;
            if (argc < 2)
                return JS_ThrowTypeError(ctx, "TextEncoder.encodeInto: 2 arguments required");
            if (neko_arg_string(ctx, argv[0], &s, &len) < 0)
                return JS_EXCEPTION;
            dst = JS_GetUint8Array(ctx, &dst_len, argv[1]);
            if (!dst) {
                JS_FreeCString(ctx, s);
                return JS_ThrowTypeError(ctx, "TextEncoder.encodeInto: destination is not a Uint8Array");
            }
            n = len < dst_len ? len : dst_len;
            if (n)
                memcpy(dst, s, n);
            JS_FreeCString(ctx, s);
            out = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, out, "read", JS_NewUint32(ctx, (uint32_t)n));
            JS_SetPropertyStr(ctx, out, "written", JS_NewUint32(ctx, (uint32_t)n));
            return out;
        }
        default:
            break;
        }
        return JS_ThrowTypeError(ctx, "Unknown TextEncoder method");
    }
    if (iface == NEKO_IF_TextDecoder) {
        neko_text_decoder_t *td;
        if (method_id < 0)
            return neko_decoder_getter(ctx, this_val, attr_id);
        td = (neko_text_decoder_t *)neko_this_iface(ctx, this_val, NEKO_IF_TextDecoder, "TextDecoder");
        if (!td)
            return JS_EXCEPTION;
        if (method_id == NEKO_M_TextDecoder_decode) {
            const uint8_t *bytes = NULL;
            size_t blen = 0, out_len = 0;
            char *out = NULL;
            JSValue r;
            if (argc > 0 && !neko_is_nullish(argv[0])) {
                if (neko_get_input_bytes(ctx, argv[0], &bytes, &blen) < 0)
                    return JS_ThrowTypeError(ctx, "TextDecoder.decode: argument is not a BufferSource");
            }
            if (neko_decode_text(td->encoding, bytes, blen, td->fatal, td->ignore_bom,
                                 &out, &out_len, NULL) < 0)
                return JS_ThrowTypeError(ctx, "TextDecoder.decode: invalid %s input", td->encoding);
            r = JS_NewStringLen(ctx, out ? out : "", out_len);
            free(out);
            return r;
        }
        return JS_ThrowTypeError(ctx, "Unknown TextDecoder method");
    }
    (void)js;
    return JS_ThrowTypeError(ctx, "Illegal invocation");
}
