/* Small static HTML text layout. It does not execute code or load subresources. */
#include "web.h"
#include <pxe/str.h>

struct layout {
    web_page_t* page;
    unsigned columns, row, col, link, style;
    unsigned title_len;
    int whitespace, head, title;
};

static int ws(unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }
static unsigned char lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int alpha(unsigned char c) { c = lower(c); return c >= 'a' && c <= 'z'; }
static int tag_char(unsigned char c) { return alpha(c) || (c >= '0' && c <= '9') || c == '-' || c == ':'; }
static int eq(const char* name, size_t n, const char* lit) {
    for (size_t i = 0; i < n; ++i) if (!lit[i] || lower((unsigned char)name[i]) != (unsigned char)lit[i]) return 0;
    return lit[n] == 0;
}

static uint32_t next_char(const char** cursor, const char* end) {
    const unsigned char* p = (const unsigned char*)*cursor;
    unsigned c = *p++;
    *cursor += 1;
    if (c < 128) return c;
    unsigned n = c >= 0xf0 && c <= 0xf4 ? 3 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xc2 && c < 0xe0 ? 1 : 0;
    if (!n || (size_t)(end - *cursor) < n) return 0xfffd;
    uint32_t cp = c & (0x7f >> (n + 1));
    for (unsigned i = 0; i < n; ++i) {
        if ((p[i] & 0xc0) != 0x80) return 0xfffd;
        cp = (cp << 6) | (p[i] & 63);
    }
    if (cp < (n == 1 ? 0x80u : n == 2 ? 0x800u : 0x10000u) ||
        (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return 0xfffd;
    *cursor += n;
    return cp;
}

static uint32_t entity(const char** cursor, const char* end) {
    const char* start = *cursor + 1;
    const char* p = start;
    while (p < end && p - start < 12 && *p != ';' && *p != '<' && !ws((unsigned char)*p)) ++p;
    uint32_t cp = 0;
    if (p < end && *p == ';' && p != start) {
        if (*start == '#') {
            unsigned base = 10;
            const char* q = start + 1;
            if (q < p && lower((unsigned char)*q) == 'x') { base = 16; ++q; }
            for (; q < p; ++q) {
                unsigned char ch = lower((unsigned char)*q);
                unsigned d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : 99;
                if (d >= base || cp > (0x10ffffu - d) / base) { cp = 0xfffd; break; }
                cp = cp * base + d;
            }
            if (!cp || (cp >= 0xd800 && cp <= 0xdfff)) cp = 0xfffd;
        } else {
            static const struct { const char* name; uint16_t cp; } names[] = {
                {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '},
                {"copy", 0xa9}, {"mdash", 0x2014}, {"ndash", 0x2013}, {"hellip", 0x2026}
            };
            for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
                if (eq(start, (size_t)(p - start), names[i].name)) { cp = names[i].cp; break; }
        }
    }
    *cursor = cp ? p + 1 : start;
    return cp ? cp : '&';
}

static void newline(struct layout* l, int force) {
    if ((force || l->col) && l->row < WEB_MAX_RUNS) ++l->row;
    l->col = 0;
    l->whitespace = 0;
}

static void glyph(struct layout* l, uint32_t cp) {
    web_page_t* pg = l->page;
    if (l->head && !l->title) return;
    char encoded[4];
    int bytes = utf8_encode_one(cp, encoded);
    if (bytes <= 0) return;
    if (l->title) {
        if (l->title_len + (unsigned)bytes < sizeof(pg->title)) {
            memcpy(pg->title + l->title_len, encoded, (size_t)bytes);
            l->title_len += (unsigned)bytes;
            pg->title[l->title_len] = 0;
        }
        return;
    }
    unsigned width = cp < 128 ? 1 : 2;
    if (l->col + width > l->columns) newline(l, 1);
    web_run_t* run = pg->run_count ? &pg->runs[pg->run_count - 1] : NULL;
    if (l->row >= WEB_MAX_RUNS || pg->text_used + (unsigned)bytes > sizeof(pg->text)) {
        pg->clipped = 1; return;
    }
    if (!run || run->line != l->row || run->link != l->link || run->style != l->style) {
        if (pg->run_count == WEB_MAX_RUNS) { pg->clipped = 1; return; }
        run = &pg->runs[pg->run_count++];
        *run = (web_run_t){ .offset = (uint16_t)pg->text_used, .line = (uint16_t)l->row,
            .column = (uint16_t)l->col, .link = (uint8_t)l->link, .style = (uint8_t)l->style };
    }
    memcpy(pg->text + pg->text_used, encoded, (size_t)bytes);
    pg->text_used += (unsigned)bytes;
    run->length += (uint16_t)bytes;
    l->col += width;
    pg->lines = l->row + 1;
}

static void text(struct layout* l, const char* p, const char* end, int html) {
    int pre = !html || (l->style & WEB_STYLE_MONO);
    while (p < end && !l->page->clipped) {
        uint32_t cp = *p == '&' && html ? entity(&p, end) : next_char(&p, end);
        if (cp == '\n' && pre && !l->head && !l->title) { newline(l, 1); continue; }
        if (cp < 128 && ws((unsigned char)cp)) {
            if (pre) { if (cp != '\r') glyph(l, ' '); }
            else l->whitespace = 1;
            continue;
        }
        if (cp < 32 || (cp >= 0x7f && cp <= 0x9f) || (cp >= 0x202a && cp <= 0x202e) ||
            (cp >= 0x2066 && cp <= 0x2069)) continue;
        if (l->whitespace) {
            if (l->col + 2 >= l->columns && !l->title) newline(l, 1);
            else if (l->col || (l->title && l->title_len)) glyph(l, ' ');
            l->whitespace = 0;
        }
        glyph(l, cp);
    }
}

static unsigned link_attr(web_page_t* pg, const char* p, const char* end) {
    if (pg->link_count >= WEB_MAX_LINKS) return 0;
    while (p < end) {
        while (p < end && ws((unsigned char)*p)) ++p;
        const char* name = p;
        while (p < end && tag_char((unsigned char)*p)) ++p;
        if (p == name) { if (p < end) ++p; continue; }
        size_t name_len = (size_t)(p - name);
        while (p < end && ws((unsigned char)*p)) ++p;
        if (p == end || *p != '=') continue;
        ++p;
        while (p < end && ws((unsigned char)*p)) ++p;
        if (p == end) break;
        char quote = *p == '\'' || *p == '"' ? *p++ : 0;
        const char* value = p;
        while (p < end && (quote ? *p != quote : !ws((unsigned char)*p))) ++p;
        const char* stop = p;
        if (quote && p < end) ++p;
        if (eq(name, name_len, "href") && stop > value) {
            char* href = pg->links[pg->link_count];
            size_t n = 0;
            while (value < stop) {
                uint32_t cp = *value == '&' ? entity(&value, stop) : (unsigned char)*value++;
                if (cp <= 32 || cp >= 127 || n == WEB_URL_CAP - 1) return 0;
                href[n++] = (char)cp;
            }
            href[n] = 0;
            return ++pg->link_count;
        }
    }
    return 0;
}

static const char* skip_raw(const char* p, const char* end, const char* name, size_t n) {
    while (p < end) {
        if (*p == '<' && (size_t)(end - p) >= n + 3 && p[1] == '/' &&
            (p[2 + n] == '>' || ws((unsigned char)p[2 + n]))) {
            size_t i = 0;
            while (i < n && lower((unsigned char)p[2 + i]) == lower((unsigned char)name[i])) ++i;
            if (i == n) return p;
        }
        ++p;
    }
    return p;
}

static const char* skip_comment(const char* p, const char* end) {
    while (end - p >= 3) {
        if (p[0] == '-' && p[1] == '-' && p[2] == '>') return p + 3;
        ++p;
    }
    return end;
}

void web_layout(const char* data, size_t length, int html, unsigned columns, web_page_t* out) {
    out->title[0] = 0;
    out->text_used = out->run_count = out->link_count = out->lines = 0;
    out->clipped = 0;
    struct layout l = { .page = out, .columns = columns >= 4 ? columns : 4 };
    const char* p = data;
    const char* end = p + length;
    if (length >= 3 && !memcmp(p, "\xef\xbb\xbf", 3)) p += 3;
    if (!html) { text(&l, p, end, 0); return; }
    while (p < end && !out->clipped) {
        const char* start = p;
        while (p < end && *p != '<') ++p;
        if (p != start) text(&l, start, p, 1);
        if (p == end) break;
        if (end - p >= 4 && !memcmp(p, "<!--", 4)) { p = skip_comment(p + 4, end); continue; }
        const char* tag = ++p;
        int close = p < end && *p == '/';
        if (close) tag = ++p;
        int declaration = p < end && (*p == '!' || *p == '?');
        if (!declaration && (p == end || !alpha((unsigned char)*p))) { glyph(&l, '<'); continue; }
        while (p < end && tag_char((unsigned char)*p)) ++p;
        size_t n = (size_t)(p - tag);
        const char* attrs = p;
        char quote = 0;
        while (p < end) {
            char c = *p++;
            if (quote) { if (c == quote) quote = 0; }
            else if (c == '"' || c == '\'') quote = c;
            else if (c == '>') break;
        }
        if (p[-1] != '>' || quote || declaration) continue;
        const char* attr_end = p - 1;
        if (!close && (eq(tag, n, "script") || eq(tag, n, "style") || eq(tag, n, "template"))) {
            p = skip_raw(p, end, tag, n);
            continue;
        }
        if (!close && eq(tag, n, "title")) {
            const char* stop = skip_raw(p, end, tag, n);
            if (!out->title[0]) {
                l.title = 1;
                text(&l, p, stop, 1);
                l.title = l.whitespace = 0;
            }
            p = stop;
        } else if (eq(tag, n, "head")) {
            l.head = !close;
        } else if (eq(tag, n, "body")) {
            l.head = 0;
        } else if (!l.head) {
            if (eq(tag, n, "a")) l.link = close ? 0 : link_attr(out, attrs, attr_end);
            else if (eq(tag, n, "br")) newline(&l, 1);
            else if (eq(tag, n, "li")) { newline(&l, 0); if (!close) { glyph(&l, '-'); glyph(&l, ' '); } }
            else if (eq(tag, n, "p") || eq(tag, n, "div") || eq(tag, n, "section") ||
                     eq(tag, n, "article") || eq(tag, n, "hr") || eq(tag, n, "tr")) newline(&l, 0);
            else if (eq(tag, n, "pre")) { newline(&l, 0); l.style = close ? 0 : WEB_STYLE_MONO; }
            else if (n == 2 && lower((unsigned char)tag[0]) == 'h' && tag[1] >= '1' && tag[1] <= '6') {
                newline(&l, 0);
                l.style = close ? 0 : WEB_STYLE_HEADING;
            }
        }
    }
}
