/* Font rasterisation with LRU glyph cache, optional stb_truetype. */
#include "font.h"
#include "utf8.h"
#include "font8x16.h"
#include <stdlib.h>
#include <string.h>

#ifdef BENGINE_USE_STBTRUETYPE
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define BFONT_HAVE_TTF 1
#else
#define BFONT_HAVE_TTF 0
#endif

/* ------------------------------------------------------------------ */
/* optional TrueType font                                              */
/* ------------------------------------------------------------------ */

#if BFONT_HAVE_TTF
static unsigned char* g_ttf_data = NULL;
static size_t g_ttf_len = 0;
static stbtt_fontinfo g_ttf;
static int g_ttf_ok = 0;
#endif

/* ------------------------------------------------------------------ */
/* NKFT CJK table                                                      */
/* ------------------------------------------------------------------ */

static const uint8_t* g_cjk = NULL;
static uint32_t g_cjk_count = 0;
static uint32_t g_cjk_cp_off = 0;
static uint32_t g_cjk_g16_off = 0;
static uint32_t g_cjk_g12_off = 0;
static uint32_t g_cjk_total = 0;

static uint16_t rd16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int bfont_set_cjk_table(const void* table) {
    g_cjk = NULL; g_cjk_count = 0;
    if (!table) return 0;
    const uint8_t* t = (const uint8_t*)table;
    if (t[0] != 'N' || t[1] != 'K' || t[2] != 'F' || t[3] != 'T') return 0;
    uint16_t version = rd16(t + 4);
    uint32_t count = rd32(t + 8);
    uint32_t cp_off = rd32(t + 12);
    uint32_t g16_off = rd32(t + 16);
    uint32_t g12_off = rd32(t + 20);
    uint32_t total = rd32(t + 24);
    if (version != 1 || count == 0 || count > 65536u) return 0;
    if (total < 32u) return 0;
    if (cp_off > total || count > (total - cp_off) / 2u) return 0;
    if (g16_off > total || count > (total - g16_off) / 32u) return 0;
    if (g12_off > total || count > (total - g12_off) / 24u) return 0;
    g_cjk = t;
    g_cjk_count = count;
    g_cjk_cp_off = cp_off;
    g_cjk_g16_off = g16_off;
    g_cjk_g12_off = g12_off;
    g_cjk_total = total;
    return 1;
}

static int cjk_find_glyph(uint32_t cp) {
    if (!g_cjk || cp < 0x80u || cp > 0xFFFFu) return -1;
    const uint8_t* cps = g_cjk + g_cjk_cp_off;
    uint32_t lo = 0, hi = g_cjk_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint16_t v = rd16(cps + (size_t)mid * 2u);
        if (v == (uint16_t)cp) return (int)mid;
        if (v < (uint16_t)cp) lo = mid + 1u;
        else hi = mid;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* TTF loading                                                         */
/* ------------------------------------------------------------------ */

int bfont_load_ttf(const void* data, size_t len) {
#if BFONT_HAVE_TTF
    if (!data || len < 12) return 0;
    unsigned char* copy = (unsigned char*)malloc(len);
    if (!copy) return 0;
    memcpy(copy, data, len);
    int offset = stbtt_GetFontOffsetForIndex(copy, 0);
    if (offset < 0) { free(copy); return 0; }
    stbtt_fontinfo info;
    if (!stbtt_InitFont(&info, copy, offset)) { free(copy); return 0; }
    if (g_ttf_data) free(g_ttf_data);
    g_ttf_data = copy;
    g_ttf_len = len;
    g_ttf = info;
    g_ttf_ok = 1;
    /* glyph cache entries would become stale */
    extern void bfont_clear_cache(void);
    bfont_clear_cache();
    return 1;
#else
    (void)data; (void)len;
    return 0;
#endif
}

int bfont_have_ttf(void) {
#if BFONT_HAVE_TTF
    return g_ttf_ok;
#else
    return 0;
#endif
}

/* ------------------------------------------------------------------ */
/* glyph cache (LRU, hash buckets)                                     */
/* ------------------------------------------------------------------ */

#define FCACHE_BUCKETS 1024
#define FCACHE_MAX 1024
#define FCACHE_MAX_BYTES (4u * 1024u * 1024u)

typedef struct fcache_entry {
    uint32_t cp;
    int px;
    int bucket_next;      /* 1-based index of next entry in bucket, 0 = end */
    int stamp;
    bfont_glyph_t glyph;
    size_t bytes;
} fcache_entry_t;

static fcache_entry_t g_cache[FCACHE_MAX];
static int g_buckets[FCACHE_BUCKETS];
static int g_cache_count = 0;
static size_t g_cache_bytes = 0;
static int g_cache_stamp = 0;

static void cache_reset(void) {
    for (int i = 0; i < FCACHE_MAX; ++i) {
        if (g_cache[i].glyph.alpha) free(g_cache[i].glyph.alpha);
    }
    memset(g_cache, 0, sizeof(g_cache));
    memset(g_buckets, 0, sizeof(g_buckets));
    g_cache_count = 0;
    g_cache_bytes = 0;
    g_cache_stamp = 0;
}

void bfont_clear_cache(void) { cache_reset(); }

void bfont_shutdown(void) {
    cache_reset();
#if BFONT_HAVE_TTF
    if (g_ttf_data) { free(g_ttf_data); g_ttf_data = NULL; }
    g_ttf_len = 0;
    g_ttf_ok = 0;
    memset(&g_ttf, 0, sizeof(g_ttf));
#endif
    bfont_set_cjk_table(NULL);
}

static unsigned cache_hash(uint32_t cp, int px) {
    uint32_t h = cp * 2654435761u + (uint32_t)px * 40503u;
    return (h ^ (h >> 13)) & (FCACHE_BUCKETS - 1);
}

static void cache_unlink(int idx) {
    uint32_t cp = g_cache[idx].cp;
    int px = g_cache[idx].px;
    unsigned h = cache_hash(cp, px);
    int link = g_buckets[h];
    int prev = 0;
    while (link != 0) {
        int cur = link - 1;
        if (cur == idx) {
            int next = g_cache[cur].bucket_next;
            if (prev == 0) g_buckets[h] = next;
            else g_cache[prev - 1].bucket_next = next;
            return;
        }
        prev = link;
        link = g_cache[cur].bucket_next;
    }
}

static void cache_evict_one(void) {
    /* Prefer unused slots; otherwise evict the least recently used entry. */
    int pick = -1;
    int lru_stamp = 0x7FFFFFFF;
    for (int i = 0; i < FCACHE_MAX; ++i) {
        if (g_cache[i].stamp == 0) { pick = i; break; }
        if (g_cache[i].stamp < lru_stamp) { lru_stamp = g_cache[i].stamp; pick = i; }
    }
    if (pick < 0) return;
    if (g_cache[pick].stamp != 0) {
        cache_unlink(pick);
        g_cache_count--;
        g_cache_bytes -= g_cache[pick].bytes;
    }
    if (g_cache[pick].glyph.alpha) free(g_cache[pick].glyph.alpha);
    memset(&g_cache[pick], 0, sizeof(g_cache[pick]));
}

/* ------------------------------------------------------------------ */
/* glyph generation                                                    */
/* ------------------------------------------------------------------ */

static int glyph_is_zero_width(uint32_t cp) {
    return cp == 0 || cp == 0x200Bu || (cp >= 0x200Cu && cp <= 0x200Fu) ||
           cp == 0xFEFFu || cp == 0x00ADu || cp == 0x2060u ||
           (cp >= 0xFE00u && cp <= 0xFE0Fu) || (cp >= 0xE0100u && cp <= 0xE01EFu);
}

static int glyph_is_space(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x00A0u || cp == 0x3000u;
}

static void glyph_empty(bfont_glyph_t* g, float advance) {
    g->w = g->h = 0;
    g->left = g->top = 0;
    g->advance = advance;
    g->alpha = NULL;
}

static int glyph_bitmap_ascii(uint32_t cp, int px, bfont_glyph_t* g) {
    if (cp < 32 || cp > 126) return 0;
    int tw = (px + 1) / 2;
    if (tw < 1) tw = 1;
    int th = px;
    int asc = (px * 13 + 8) / 16;
    if (cp == ' ') {
        glyph_empty(g, (float)tw);
        return 1;
    }
    uint8_t* alpha = (uint8_t*)calloc((size_t)tw * (size_t)th, 1);
    if (!alpha) return 0;
    const uint8_t* src = g_font8x16[cp - 32];
    for (int y = 0; y < th; ++y) {
        int sy = (y * 16) / th;
        if (sy > 15) sy = 15;
        uint8_t bits = src[sy];
        if (!bits) continue;
        for (int x = 0; x < tw; ++x) {
            int sx = (x * 8) / tw;
            if (sx > 7) sx = 7;
            if (bits & (0x80u >> sx)) alpha[y * tw + x] = 255;
        }
    }
    g->w = tw; g->h = th;
    g->left = 0; g->top = -asc;
    g->advance = (float)tw;
    g->alpha = alpha;
    return 1;
}

static int glyph_cjk(uint32_t cp, int px, bfont_glyph_t* g) {
    int idx = cjk_find_glyph(cp);
    if (idx < 0) return 0;
    int tw = px, th = px;
    int asc = (px * 13 + 8) / 16;
    uint8_t* alpha = (uint8_t*)calloc((size_t)tw * (size_t)th, 1);
    if (!alpha) return 0;
    const uint8_t* src = g_cjk + g_cjk_g16_off + (size_t)idx * 32u;
    for (int y = 0; y < th; ++y) {
        int sy = (y * 16) / th;
        if (sy > 15) sy = 15;
        uint16_t bits = (uint16_t)(((uint16_t)src[sy * 2] << 8) | src[sy * 2 + 1]);
        if (!bits) continue;
        for (int x = 0; x < tw; ++x) {
            int sx = (x * 16) / tw;
            if (sx > 15) sx = 15;
            if (bits & (0x8000u >> sx)) alpha[y * tw + x] = 255;
        }
    }
    g->w = tw; g->h = th;
    g->left = 0; g->top = -asc;
    g->advance = (float)px;
    g->alpha = alpha;
    return 1;
}

static int glyph_missing(uint32_t cp, int px, bfont_glyph_t* g) {
    int tw = (int)(px * (butf8_is_cjk(cp) ? 1.0f : 0.6f) + 0.5f);
    if (tw < 4) tw = 4;
    int th = (px * 3) / 4;
    if (th < 5) th = 5;
    int asc = (px * 13 + 8) / 16;
    uint8_t* alpha = (uint8_t*)calloc((size_t)tw * (size_t)th, 1);
    if (!alpha) return 0;
    for (int x = 0; x < tw; ++x) {
        alpha[x] = 160;
        alpha[(th - 1) * tw + x] = 160;
    }
    for (int y = 0; y < th; ++y) {
        alpha[y * tw] = 160;
        alpha[y * tw + tw - 1] = 160;
    }
    g->w = tw; g->h = th;
    g->left = 0; g->top = -asc;
    g->advance = (float)(tw + 1);
    g->alpha = alpha;
    return 1;
}

#if BFONT_HAVE_TTF
static int glyph_ttf(uint32_t cp, int px, bfont_glyph_t* g) {
    if (!g_ttf_ok || cp > 0x10FFFFu) return 0;
    int gi = stbtt_FindGlyphIndex(&g_ttf, (int)cp);
    if (gi == 0) return 0;
    float scale = stbtt_ScaleForPixelHeight(&g_ttf, (float)px);
    int adv, lsb;
    stbtt_GetGlyphHMetrics(&g_ttf, gi, &adv, &lsb);
    int w = 0, h = 0, xoff = 0, yoff = 0;
    unsigned char* bmp = stbtt_GetGlyphBitmap(&g_ttf, 0, scale, gi, &w, &h, &xoff, &yoff);
    if (!bmp || w <= 0 || h <= 0) {
        if (bmp) stbtt_FreeBitmap(bmp, NULL);
        g->w = g->h = 0;
        g->left = g->top = 0;
        g->advance = adv * scale;
        g->alpha = NULL;
        return 1;
    }
    if (w > px * 4 || h > px * 4) { stbtt_FreeBitmap(bmp, NULL); return 0; }
    g->w = w; g->h = h;
    g->left = xoff; g->top = yoff;
    g->advance = adv * scale;
    g->alpha = (uint8_t*)bmp;
    return 1;
}
#endif

static void generate_glyph(uint32_t cp, int px, bfont_glyph_t* g) {
    memset(g, 0, sizeof(*g));
    if (glyph_is_zero_width(cp)) {
        glyph_empty(g, 0.0f);
        return;
    }
    if (cp == '\t') {
        glyph_empty(g, (float)((px + 1) / 2) * 4.0f);
        return;
    }
    if (cp == 0x3000u) {
        glyph_empty(g, (float)px);
        return;
    }
#if BFONT_HAVE_TTF
    if (glyph_ttf(cp, px, g)) return;
#endif
    if (glyph_bitmap_ascii(cp, px, g)) return;
    if (glyph_cjk(cp, px, g)) return;
    /* CJK spaces and NBSP already handled above; try bitmap for NBSP as space */
    if (cp == 0x00A0u) {
        int tw = (px + 1) / 2;
        glyph_empty(g, (float)tw);
        return;
    }
    glyph_missing(cp, px, g);
}

/* ------------------------------------------------------------------ */
/* glyph lookup / cache                                                */
/* ------------------------------------------------------------------ */

static const int g_size_list[] = { 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 28, 32, 36, 40, 48, 56, 64 };
#define BFONT_SIZE_COUNT ((int)(sizeof(g_size_list) / sizeof(g_size_list[0])))

static int quantize_px(int px) {
    if (px <= g_size_list[0]) return g_size_list[0];
    for (int i = 0; i < BFONT_SIZE_COUNT; ++i) {
        if (px == g_size_list[i]) return px;
    }
    if (px >= g_size_list[BFONT_SIZE_COUNT - 1]) return g_size_list[BFONT_SIZE_COUNT - 1];
    return px; /* cache supports arbitrary sizes too */
}

const bfont_glyph_t* bfont_get_glyph(uint32_t cp, int px) {
    px = quantize_px(px);
    unsigned h = cache_hash(cp, px);
    int link = g_buckets[h];
    while (link != 0) {
        int idx = link - 1;
        if (g_cache[idx].cp == cp && g_cache[idx].px == px) {
            g_cache[idx].stamp = ++g_cache_stamp;
            return &g_cache[idx].glyph;
        }
        link = g_cache[idx].bucket_next;
    }
    /* generate */
    bfont_glyph_t g;
    generate_glyph(cp, px, &g);
    size_t bytes = (size_t)g.w * (size_t)g.h + sizeof(fcache_entry_t);
    if (g_cache_count >= FCACHE_MAX || g_cache_bytes + bytes > FCACHE_MAX_BYTES) {
        cache_evict_one();
        if (g_cache_count >= FCACHE_MAX || g_cache_bytes + bytes > FCACHE_MAX_BYTES) {
            if (g_cache_bytes + bytes > FCACHE_MAX_BYTES && g_cache_count > 0) cache_evict_one();
        }
    }
    /* find a free slot */
    int slot = -1;
    for (int i = 0; i < FCACHE_MAX; ++i) {
        if (g_cache[i].stamp == 0) { slot = i; break; }
    }
    if (slot < 0) {
        cache_evict_one();
        for (int i = 0; i < FCACHE_MAX; ++i) {
            if (g_cache[i].stamp == 0) { slot = i; break; }
        }
        if (slot < 0) {
            /* cache is completely full and eviction failed: leak-free fallback
             * would need a caller-owned scratch; reuse the LRU slot directly. */
            static bfont_glyph_t s_fallback;
            slot = 0;
            int lru = 1;
            for (int i = 1; i < FCACHE_MAX; ++i) if (g_cache[i].stamp < g_cache[lru].stamp) lru = i;
            slot = lru;
            cache_unlink(slot);
            g_cache_count--;
            g_cache_bytes -= g_cache[slot].bytes;
            if (g_cache[slot].glyph.alpha) free(g_cache[slot].glyph.alpha);
            memset(&g_cache[slot], 0, sizeof(g_cache[slot]));
            (void)s_fallback;
        }
    }
    fcache_entry_t* e = &g_cache[slot];
    e->cp = cp;
    e->px = px;
    e->glyph = g;
    e->stamp = ++g_cache_stamp;
    e->bytes = bytes;
    e->bucket_next = g_buckets[h];
    g_buckets[h] = slot + 1;
    g_cache_count++;
    g_cache_bytes += bytes;
    return &e->glyph;
}

/* ------------------------------------------------------------------ */
/* metrics and measurement                                             */
/* ------------------------------------------------------------------ */

void bfont_metrics(int px, float* ascent, float* descent, float* line_height) {
    px = quantize_px(px);
    float asc, desc;
#if BFONT_HAVE_TTF
    if (g_ttf_ok) {
        float scale = stbtt_ScaleForPixelHeight(&g_ttf, (float)px);
        int a, d, gap;
        stbtt_GetFontVMetrics(&g_ttf, &a, &d, &gap);
        asc = a * scale;
        desc = -d * scale;
        if (asc < 1) asc = 1;
        if (desc < 1) desc = 1;
    } else
#endif
    {
        asc = (float)((px * 13 + 8) / 16);
        desc = (float)px - asc;
        if (desc < 1) desc = 1;
    }
    if (ascent) *ascent = asc;
    if (descent) *descent = desc;
    if (line_height) *line_height = asc + desc;
}

float bfont_line_height(int px) {
    float a, d, l;
    bfont_metrics(px, &a, &d, &l);
    return l;
}

static float base_advance(uint32_t cp, int px) {
    if (glyph_is_zero_width(cp)) return 0.0f;
    if (cp == '\t') return (float)((px + 1) / 2) * 4.0f;
    if (cp == 0x3000u) return (float)px;
#if BFONT_HAVE_TTF
    if (g_ttf_ok && cp <= 0x10FFFFu) {
        int gi = stbtt_FindGlyphIndex(&g_ttf, (int)cp);
        if (gi != 0) {
            float scale = stbtt_ScaleForPixelHeight(&g_ttf, (float)px);
            int adv, lsb;
            stbtt_GetGlyphHMetrics(&g_ttf, gi, &adv, &lsb);
            return adv * scale;
        }
    }
#endif
    if (cp < 128) {
        if (cp < 32) return 0.0f;
        return (float)((px + 1) / 2);
    }
    if (cjk_find_glyph(cp) >= 0) return (float)px;
    if (cp == 0x00A0u) return (float)((px + 1) / 2);
    return (float)((px * 6 + 5) / 10) + 1.0f;
}

float bfont_char_width(uint32_t cp, int px, int bold) {
    px = quantize_px(px);
    float adv = base_advance(cp, px);
    if (bold && adv > 0.0f) adv += 1.0f;
    return adv;
}

float bfont_text_width(const char* utf8, size_t len, int px, int bold) {
    if (!utf8 || !len) return 0.0f;
    px = quantize_px(px);
    float w = 0.0f;
    size_t i = 0;
    while (i < len) {
        uint32_t cp;
        int n = butf8_decode(utf8 + i, len - i, &cp);
        if (n <= 0) break;
        i += (size_t)n;
        if (cp == '\n' || cp == '\r') continue;
        w += bfont_char_width(cp, px, bold);
    }
    return w;
}
