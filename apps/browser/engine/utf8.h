/* UTF-8 / Unicode helpers shared by the Neko Browse v2 engine.
 * Header-only (static inline) so every engine module can use them without
 * extra link dependencies.  Tolerant of malformed input: bad bytes decode
 * as U+FFFD and consume one byte. */
#ifndef BENGINE_UTF8_H
#define BENGINE_UTF8_H

#include <stddef.h>
#include <stdint.h>

/* Decode one codepoint from s[0..len).  Returns the number of bytes consumed
 * (always >= 1 when len > 0).  *out receives the codepoint (U+FFFD on error). */
static inline int butf8_decode(const char* s, size_t len, uint32_t* out) {
    const unsigned char* p = (const unsigned char*)s;
    if (len == 0) { *out = 0; return 0; }
    unsigned c = p[0];
    if (c < 0x80u) { *out = c; return 1; }
    int n;
    uint32_t cp;
    if (c >= 0xC2u && c <= 0xDFu) { n = 1; cp = c & 0x1Fu; }
    else if (c >= 0xE0u && c <= 0xEFu) { n = 2; cp = c & 0x0Fu; }
    else if (c >= 0xF0u && c <= 0xF4u) { n = 3; cp = c & 0x07u; }
    else { *out = 0xFFFDu; return 1; }
    if (len < (size_t)n + 1u) { *out = 0xFFFDu; return 1; }
    for (int i = 1; i <= n; ++i) {
        unsigned cc = p[i];
        if ((cc & 0xC0u) != 0x80u) { *out = 0xFFFDu; return 1; }
        cp = (cp << 6) | (cc & 0x3Fu);
    }
    if ((n == 2 && cp < 0x800u) || (n == 3 && cp < 0x10000u) ||
        (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) {
        *out = 0xFFFDu;
        return 1;
    }
    *out = cp;
    return n + 1;
}

/* Encode a codepoint into out[0..3]; returns byte count (0 if invalid). */
static inline int butf8_encode(uint32_t cp, char* out) {
    if (cp < 0x80u) { out[0] = (char)cp; return 1; }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    if (cp <= 0x10FFFFu) {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4;
    }
    out[0] = (char)0xEF; out[1] = (char)0xBF; out[2] = (char)0xBD;
    return 3;
}

static inline int butf8_prev(const char* s, int pos) {
    if (pos <= 0) return 0;
    int p = pos - 1;
    while (p > 0 && (((unsigned char)s[p]) & 0xC0u) == 0x80u) --p;
    return p;
}

static inline int butf8_next(const char* s, int pos, int len) {
    if (pos >= len) return len;
    int p = pos + 1;
    while (p < len && (((unsigned char)s[p]) & 0xC0u) == 0x80u) ++p;
    return p;
}

static inline int butf8_char_len(const char* s, int pos, int len) {
    if (pos < 0) pos = 0;
    if (pos >= len) return 0;
    uint32_t cp;
    int n = butf8_decode(s + pos, (size_t)(len - pos), &cp);
    return n;
}

static inline int butf8_is_space(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f' ||
           cp == 0x00A0u || cp == 0x3000u;
}

/* CJK ranges that allow line breaks between any two characters. */
static inline int butf8_is_cjk(uint32_t cp) {
    return (cp >= 0x1100u && cp <= 0x11FFu) ||
           (cp >= 0x2E80u && cp <= 0x9FFFu) ||
           (cp >= 0xA000u && cp <= 0xA4CFu) ||
           (cp >= 0xAC00u && cp <= 0xD7AFu) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE30u && cp <= 0xFE4Fu) ||
           (cp >= 0xFF00u && cp <= 0xFFEFu) ||
           (cp >= 0x20000u && cp <= 0x3FFFFu);
}

/* Characters that should not start a line (simplified kinsoku). */
static inline int butf8_no_line_start(uint32_t cp) {
    switch (cp) {
        case ',' : case '.' : case ';' : case ':' : case '!' : case '?' :
        case ')' : case ']' : case '}' : case '%' :
        case 0x3001u: case 0x3002u: case 0xFF0Cu: case 0xFF0Eu: case 0xFF1Au:
        case 0xFF1Bu: case 0xFF1Fu: case 0xFF01u: case 0xFF09u: case 0x300Du:
        case 0x300Fu: case 0x300Bu: case 0x300Eu: case 0x201Du: case 0x2019u:
        case 0xFF3Du: case 0xFF5Du:
            return 1;
        default: return 0;
    }
}

/* Characters that should not end a line (simplified kinsoku). */
static inline int butf8_no_line_end(uint32_t cp) {
    switch (cp) {
        case '(' : case '[' : case '{' : case 0x00A5u: case 0x00A3u:
        case 0xFF08u: case 0x300Au: case 0x300Cu: case 0x300Eu: case 0xFF3Bu:
        case 0xFF5Bu: case 0x201Cu: case 0x2018u:
            return 1;
        default: return 0;
    }
}

#endif /* BENGINE_UTF8_H */
