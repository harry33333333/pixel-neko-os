/* Font engine for Neko Browse v2.
 *
 * Glyph sources (in priority order):
 *   1. TrueType font loaded via bfont_load_ttf() (only when font.c is compiled
 *      with -DBENGINE_USE_STBTRUETYPE and stb_truetype.h is on the include path)
 *   2. Built-in 8x16 bitmap font for ASCII
 *   3. Kernel shared CJK bitmap font (NKFT table) set via bfont_set_cjk_table()
 *   4. Empty replacement box
 *
 * Glyphs are rasterised into alpha masks and kept in an LRU cache keyed by
 * (codepoint, pixel size).  Bold/italic are simulated at draw time. */
#ifndef BENGINE_FONT_H
#define BENGINE_FONT_H

#include <stddef.h>
#include <stdint.h>

#define BENGINE_CJK_FONT_VA 0x00006F0000000000ULL

typedef struct bfont_glyph {
    int w, h;            /* bitmap size in pixels (may be 0 for spaces) */
    int left, top;       /* bitmap top-left offset from pen/baseline */
    float advance;       /* horizontal advance in pixels */
    uint8_t* alpha;      /* w*h coverage mask (owned by the glyph cache) */
} bfont_glyph_t;

static inline int bfont_px_size(float size) {
    int s = (int)(size + 0.5f);
    if (s < 8) s = 8;
    if (s > 64) s = 64;
    return s;
}

/* Configure the kernel CJK bitmap table (NKFT, mapped at BENGINE_CJK_FONT_VA
 * in Ring 3).  Passing NULL disables CJK glyphs.  Returns 1 when the table
 * header looks valid. */
int bfont_set_cjk_table(const void* table);

/* Load TrueType font bytes (copied).  Returns 1 on success.  When compiled
 * without -DBENGINE_USE_STBTRUETYPE this is a stub that returns 0 and the
 * bitmap font is used instead. */
int bfont_load_ttf(const void* data, size_t len);
int bfont_have_ttf(void);

/* Drop all cached glyphs / free the loaded font. */
void bfont_shutdown(void);

/* Ascent, descent (positive pixels below baseline) and line height. */
void bfont_metrics(int px, float* ascent, float* descent, float* line_height);
float bfont_line_height(int px);

/* Fetch a rendered glyph.  The pointer stays valid until the next glyph is
 * requested (the LRU cache may evict entries). */
const bfont_glyph_t* bfont_get_glyph(uint32_t cp, int px);

/* Measure a single codepoint or UTF-8 string (bold adds 1px per glyph). */
float bfont_char_width(uint32_t cp, int px, int bold);
float bfont_text_width(const char* utf8, size_t len, int px, int bold);

#endif /* BENGINE_FONT_H */
