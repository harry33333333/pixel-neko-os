/*
 * Pixel Neko OS — Shared Pure-Integer FreeType 2 ClearType Engine (Phase 1)
 *
 * Used by both Ring 0 kernel (wm/font_ttf.c) and Ring 3 libpxe (sdk/libpxe/gfx_ttf.c).
 * 100% pure integer (zero float/double), safe under -mgeneral-regs-only.
 */

#ifndef FONT_TTF_ENGINE_H
#define FONT_TTF_ENGINE_H

#include <stdint.h>
#include <stddef.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_LCD_FILTER_H
#include "font_gamma_lut.h"

#define TTF_CACHE_SLOTS  2048u
#define TTF_CACHE_MASK   (TTF_CACHE_SLOTS - 1u)
#define TTF_POOL_BYTES   (512u * 1024u)

#define TTF_ENG_FLAG_BOLD       (1u << 0)
#define TTF_ENG_FLAG_MONO       (1u << 1)
#define TTF_ENG_FLAG_CLEARTYPE  (1u << 2)
#define TTF_ENG_FLAG_GLOW       (1u << 3)
#define TTF_ENG_FLAG_GRAYSCALE  (1u << 4)
#define TTF_ENG_FLAG_BGR        (1u << 5)

typedef struct {
    uint64_t key;        /* 0 = empty slot */
    uint32_t pool_off;
    uint32_t glyph_idx;
    int16_t  width_px;
    int16_t  height_px;
    int16_t  pitch;
    int16_t  bearing_x;
    int16_t  bearing_y;
    int16_t  advance_x;
    uint8_t  face_id;
    uint8_t  is_lcd;
} ttf_glyph_entry_t;

typedef struct {
    FT_Library         lib;
    FT_Face            faces[NEKO_TTF_MAX_FACES];
    int                face_cur_size[NEKO_TTF_MAX_FACES];
    ttf_glyph_entry_t* cache;
    uint8_t*           pool;
    uint32_t           pool_used;
    int                ready;
} ttf_engine_ctx_t;

static inline void ttf_eng_zero(void* dst, size_t n) {
    uint8_t* p = (uint8_t*)dst;
    while (n--) *p++ = 0;
}

static inline void ttf_eng_copy(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    while (n--) *d++ = *s++;
}

static inline uint32_t ttf_blend_lcd_rgb32(uint32_t dst, uint32_t fg,
                                           uint8_t aR, uint8_t aG, uint8_t aB,
                                           int bgr) {
    if (bgr) {
        uint8_t tmp = aR;
        aR = aB;
        aB = tmp;
    }
    if ((aR | aG | aB) == 0u) return dst;
    uint8_t dr = (uint8_t)((dst >> 16) & 0xFFu);
    uint8_t dg = (uint8_t)((dst >> 8)  & 0xFFu);
    uint8_t db = (uint8_t)( dst        & 0xFFu);
    uint8_t fr = (uint8_t)((fg  >> 16) & 0xFFu);
    uint8_t fg_g = (uint8_t)((fg >> 8) & 0xFFu);
    uint8_t fb = (uint8_t)( fg         & 0xFFu);
    uint8_t or_ = font_gamma_blend_ch(dr, fr,   aR);
    uint8_t og  = font_gamma_blend_ch(dg, fg_g, aG);
    uint8_t ob  = font_gamma_blend_ch(db, fb,   aB);
    return ((uint32_t)or_ << 16) | ((uint32_t)og << 8) | (uint32_t)ob;
}

static inline uint32_t ttf_blend_gray_rgb32(uint32_t dst, uint32_t fg, uint8_t a) {
    if (a == 0u) return dst;
    if (a == 255u) return fg & 0x00FFFFFFu;
    uint8_t dr = (uint8_t)((dst >> 16) & 0xFFu);
    uint8_t dg = (uint8_t)((dst >> 8)  & 0xFFu);
    uint8_t db = (uint8_t)( dst        & 0xFFu);
    uint8_t fr = (uint8_t)((fg  >> 16) & 0xFFu);
    uint8_t fg_g = (uint8_t)((fg >> 8) & 0xFFu);
    uint8_t fb = (uint8_t)( fg         & 0xFFu);
    uint8_t or_ = font_gamma_blend_ch(dr, fr,   a);
    uint8_t og  = font_gamma_blend_ch(dg, fg_g, a);
    uint8_t ob  = font_gamma_blend_ch(db, fb,   a);
    return ((uint32_t)or_ << 16) | ((uint32_t)og << 8) | (uint32_t)ob;
}

static inline uint16_t ttf_blend_gray_rgb565(uint16_t dst, uint32_t fg, uint8_t a) {
    if (a == 0u) return dst;
    uint8_t dr = (uint8_t)(((dst >> 11) & 0x1Fu) * 255u / 31u);
    uint8_t dg = (uint8_t)(((dst >> 5)  & 0x3Fu) * 255u / 63u);
    uint8_t db = (uint8_t)(( dst        & 0x1Fu) * 255u / 31u);
    uint8_t fr = (uint8_t)((fg >> 16) & 0xFFu);
    uint8_t fg_g = (uint8_t)((fg >> 8) & 0xFFu);
    uint8_t fb = (uint8_t)( fg        & 0xFFu);
    uint8_t or_ = font_gamma_blend_ch(dr, fr,   a);
    uint8_t og  = font_gamma_blend_ch(dg, fg_g, a);
    uint8_t ob  = font_gamma_blend_ch(db, fb,   a);
    return (uint16_t)((((uint16_t)or_ & 0xF8u) << 8) |
                      (((uint16_t)og  & 0xFCu) << 3) |
                      (((uint16_t)ob  & 0xF8u) >> 3));
}

static int ttf_engine_init(ttf_engine_ctx_t* ctx,
                           const neko_ttf_shm_header_t* hdr,
                           void* (*alloc_fn)(size_t),
                           void  (*free_fn)(void*)) {
    if (!ctx || !hdr || !alloc_fn || !free_fn) return 0;
    if (ctx->ready) return 1;
    if (hdr->magic != NEKO_TTF_SHM_MAGIC || hdr->version != NEKO_TTF_SHM_VERSION) return 0;
    if (hdr->total_size < sizeof(neko_ttf_shm_header_t)) return 0;

    ttf_eng_zero(ctx, sizeof(*ctx));
    if (FT_Init_FreeType(&ctx->lib) != 0) {
        return 0;
    }
    /* Enable 5-tap energy-conserving FIR filter to eliminate LCD color fringing */
    (void)FT_Library_SetLcdFilter(ctx->lib, FT_LCD_FILTER_DEFAULT);

    const uint8_t* base = (const uint8_t*)hdr;
    int loaded_any = 0;
    for (uint32_t i = 0; i < NEKO_TTF_MAX_FACES; i++) {
        const neko_ttf_face_entry_t* fe = &hdr->faces[i];
        if ((fe->flags & 1u) == 0u || fe->size == 0u) continue;
        if ((uint64_t)fe->offset + (uint64_t)fe->size > (uint64_t)hdr->total_size) continue;
        FT_Face face = NULL;
        if (FT_New_Memory_Face(ctx->lib, base + fe->offset, (FT_Long)fe->size, 0, &face) == 0 && face) {
            (void)FT_Select_Charmap(face, FT_ENCODING_UNICODE);
            ctx->faces[i] = face;
            ctx->face_cur_size[i] = 0;
            loaded_any = 1;
        }
    }
    if (!loaded_any) {
        FT_Done_FreeType(ctx->lib);
        ctx->lib = NULL;
        return 0;
    }

    ctx->cache = (ttf_glyph_entry_t*)alloc_fn(sizeof(ttf_glyph_entry_t) * TTF_CACHE_SLOTS);
    ctx->pool  = (uint8_t*)alloc_fn(TTF_POOL_BYTES);
    if (!ctx->cache || !ctx->pool) {
        if (ctx->cache) free_fn(ctx->cache);
        if (ctx->pool)  free_fn(ctx->pool);
        ctx->cache = NULL;
        ctx->pool  = NULL;
        for (uint32_t i = 0; i < NEKO_TTF_MAX_FACES; i++) {
            if (ctx->faces[i]) { FT_Done_Face(ctx->faces[i]); ctx->faces[i] = NULL; }
        }
        FT_Done_FreeType(ctx->lib);
        ctx->lib = NULL;
        return 0;
    }
    ttf_eng_zero(ctx->cache, sizeof(ttf_glyph_entry_t) * TTF_CACHE_SLOTS);
    ctx->pool_used = 0;
    ctx->ready = 1;
    return 1;
}

static inline int ttf_engine_ensure_size(ttf_engine_ctx_t* ctx, uint8_t fid, int size_px) {
    if (fid >= NEKO_TTF_MAX_FACES || !ctx->faces[fid]) return 0;
    if (ctx->face_cur_size[fid] != size_px) {
        if (FT_Set_Pixel_Sizes(ctx->faces[fid], 0, (FT_UInt)size_px) != 0) return 0;
        ctx->face_cur_size[fid] = size_px;
    }
    return 1;
}

static int ttf_engine_get_ascender(ttf_engine_ctx_t* ctx, int size_px, uint32_t flags) {
    /*
     * NotoSans has an unusually tall typographic ascender (~1.07 * em) so
     * using raw metrics.ascender pushes 12-14px UI text ~2-3px too low inside
     * classic 16px/19px/20px titlebars, menus, and buttons. Clamp the baseline
     * offset to ~0.86 * size_px (12px for 14px text, 10px for 12px text) so
     * Latin caps and CJK ideographs sit cleanly centered within the line box.
     */
    int max_asc = (size_px * 6 + 3) / 7;
    if (max_asc < 1) max_asc = 1;
    if (!ctx || !ctx->ready) return max_asc;
    uint8_t pref = (flags & TTF_ENG_FLAG_MONO) ? NEKO_TTF_FACE_MONO_REG :
                   (flags & TTF_ENG_FLAG_BOLD) ? NEKO_TTF_FACE_SANS_BOLD :
                                                 NEKO_TTF_FACE_SANS_REG;
    if (!ctx->faces[pref]) pref = NEKO_TTF_FACE_SANS_REG;
    if (!ctx->faces[pref]) pref = NEKO_TTF_FACE_CJK_REG;
    if (ctx->faces[pref] && ttf_engine_ensure_size(ctx, pref, size_px)) {
        int asc = (int)(ctx->faces[pref]->size->metrics.ascender >> 6);
        if (asc > 0 && asc <= max_asc) return asc;
    }
    return max_asc;
}

static int ttf_engine_get_kerning(ttf_engine_ctx_t* ctx, uint8_t fid, int size_px,
                                  uint32_t prev_gid, uint32_t cur_gid) {
    if (!ctx || !ctx->ready || fid >= NEKO_TTF_MAX_FACES || !ctx->faces[fid]) return 0;
    if (prev_gid == 0u || cur_gid == 0u) return 0;
    FT_Face face = ctx->faces[fid];
    if (!FT_HAS_KERNING(face)) return 0;
    if (!ttf_engine_ensure_size(ctx, fid, size_px)) return 0;
    FT_Vector delta;
    delta.x = 0;
    delta.y = 0;
    if (FT_Get_Kerning(face, prev_gid, cur_gid, FT_KERNING_DEFAULT, &delta) == 0) {
        return (int)(delta.x >> 6);
    }
    return 0;
}

static const ttf_glyph_entry_t* ttf_engine_get_glyph(ttf_engine_ctx_t* ctx,
                                                     uint32_t cp,
                                                     int size_px,
                                                     uint32_t flags,
                                                     int use_lcd) {
    if (!ctx || !ctx->ready) return NULL;
    if (size_px < 6) size_px = 6;
    if (size_px > 96) size_px = 96;

    /* Fallback chain selection */
    uint8_t order[4];
    int order_n = 0;
    if (flags & TTF_ENG_FLAG_MONO) {
        order[order_n++] = NEKO_TTF_FACE_MONO_REG;
        order[order_n++] = NEKO_TTF_FACE_SANS_REG;
        order[order_n++] = NEKO_TTF_FACE_CJK_REG;
    } else if (flags & TTF_ENG_FLAG_BOLD) {
        order[order_n++] = NEKO_TTF_FACE_SANS_BOLD;
        order[order_n++] = NEKO_TTF_FACE_CJK_REG;
        order[order_n++] = NEKO_TTF_FACE_SANS_REG;
    } else {
        order[order_n++] = NEKO_TTF_FACE_SANS_REG;
        order[order_n++] = NEKO_TTF_FACE_CJK_REG;
    }

    uint8_t chosen_fid = 0xFFu;
    FT_UInt gid = 0;
    for (int i = 0; i < order_n; i++) {
        uint8_t fid = order[i];
        if (!ctx->faces[fid]) continue;
        FT_UInt g = FT_Get_Char_Index(ctx->faces[fid], (FT_ULong)cp);
        if (g != 0u) {
            chosen_fid = fid;
            gid = g;
            break;
        }
    }
    if (chosen_fid == 0xFFu) return NULL;

    uint64_t key = ((uint64_t)(cp & 0x1FFFFFu) << 24) |
                   ((uint64_t)((uint32_t)size_px & 0xFFu) << 16) |
                   ((uint64_t)(chosen_fid & 0xFu) << 12) |
                   ((uint64_t)(use_lcd ? 1u : 0u) << 8) |
                   1ULL;

    uint32_t idx = (uint32_t)((key * 11400714819323198485ULL) >> 53) & TTF_CACHE_MASK;
    uint32_t empty_slot = idx;
    int found_empty = 0;

    for (uint32_t probe = 0; probe < 16u; probe++) {
        uint32_t s = (idx + probe) & TTF_CACHE_MASK;
        if (ctx->cache[s].key == key) {
            return &ctx->cache[s];
        }
        if (ctx->cache[s].key == 0ULL && !found_empty) {
            empty_slot = s;
            found_empty = 1;
            break;
        }
    }

    /* Cache miss: rasterize via FreeType 2 */
    if (!ttf_engine_ensure_size(ctx, chosen_fid, size_px)) return NULL;
    FT_Face face = ctx->faces[chosen_fid];

    FT_Int32 load_flags;
    if (chosen_fid == NEKO_TTF_FACE_CJK_REG) {
        /* CJK auto-hinting in LIGHT mode preserves stroke balance and vertical alignment */
        load_flags = FT_LOAD_FORCE_AUTOHINT | FT_LOAD_TARGET_LIGHT;
    } else {
        /* Latin/Mono: v40 ClearType Subpixel Hinting (LCD) or normal hinting */
        load_flags = use_lcd ? FT_LOAD_TARGET_LCD : FT_LOAD_TARGET_NORMAL;
    }

    if (FT_Load_Glyph(face, gid, load_flags) != 0) return NULL;
    if (FT_Render_Glyph(face->glyph,
                        use_lcd ? FT_RENDER_MODE_LCD : FT_RENDER_MODE_NORMAL) != 0) {
        return NULL;
    }

    FT_GlyphSlot slot = face->glyph;
    FT_Bitmap* bm = &slot->bitmap;
    int bm_rows = (int)bm->rows;
    int bm_pitch = (bm->pitch < 0) ? -bm->pitch : bm->pitch;
    int bm_width_px = use_lcd ? ((int)bm->width / 3) : (int)bm->width;
    uint32_t copy_bytes = (uint32_t)(bm_rows * bm_pitch);

    if (copy_bytes > TTF_POOL_BYTES) return NULL;
    if (ctx->pool_used + copy_bytes > TTF_POOL_BYTES) {
        /* Bulk reset when arena fills up (O(1) fragmentation-free eviction) */
        ttf_eng_zero(ctx->cache, sizeof(ttf_glyph_entry_t) * TTF_CACHE_SLOTS);
        ctx->pool_used = 0;
        empty_slot = idx;
    }

    uint32_t off = ctx->pool_used;
    if (copy_bytes > 0u && bm->buffer) {
        if (bm->pitch >= 0) {
            ttf_eng_copy(ctx->pool + off, bm->buffer, copy_bytes);
        } else {
            for (int r = 0; r < bm_rows; r++) {
                const uint8_t* src_row = bm->buffer + (bm_rows - 1 - r) * bm_pitch;
                ttf_eng_copy(ctx->pool + off + (uint32_t)(r * bm_pitch), src_row, (size_t)bm_pitch);
            }
        }
        ctx->pool_used += copy_bytes;
    }

    ttf_glyph_entry_t* ent = &ctx->cache[empty_slot];
    ent->key       = key;
    ent->pool_off  = off;
    ent->glyph_idx = gid;
    ent->width_px  = (int16_t)bm_width_px;
    ent->height_px = (int16_t)bm_rows;
    ent->pitch     = (int16_t)bm_pitch;
    ent->bearing_x = (int16_t)slot->bitmap_left;
    ent->bearing_y = (int16_t)slot->bitmap_top;
    ent->advance_x = (int16_t)((slot->advance.x + 32) >> 6);
    ent->face_id   = chosen_fid;
    ent->is_lcd    = (uint8_t)(use_lcd ? 1u : 0u);
    return ent;
}

#endif /* FONT_TTF_ENGINE_H */

