/*
 * Pixel Neko OS - SSE2 32bpp 2D Blit & Affine Transform Library (MIT)
 *
 * Operates on 0xAARRGGBB (little-endian BGRA bytes) surfaces.
 * x86-64 mandates SSE2 on all CPUs, so <emmintrin.h> is always available
 * in Ring 3 PXE binaries and host unit tests.
 */

#include <stdint.h>
#include <stddef.h>
#include <emmintrin.h>
#include <pxe/gfx.h>

static inline uint32_t mul255_u32(uint32_t a, uint32_t b) {
    uint32_t t = a * b + 128u;
    return (t + (t >> 8)) >> 8;
}

static inline uint32_t blend_alpha_px(uint32_t dst, uint32_t src, uint32_t a) {
    if (a == 0u) return dst;
    if (a >= 255u) return 0xFF000000u | (src & 0x00FFFFFFu);
    uint32_t inv = 255u - a;
    uint32_t rb = (((src & 0x00FF00FFu) * a + (dst & 0x00FF00FFu) * inv + 0x00800080u));
    rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    uint32_t g = (((src & 0x0000FF00u) * a + (dst & 0x0000FF00u) * inv + 0x00008000u));
    g = ((g + ((g >> 8) & 0x0000FF00u)) >> 8) & 0x0000FF00u;
    return 0xFF000000u | rb | g;
}

static inline uint32_t tint_px(uint32_t src, uint32_t tr, uint32_t tg, uint32_t tb, uint32_t ta) {
    uint32_t sa = mul255_u32((src >> 24) & 0xFFu, ta);
    uint32_t sr = mul255_u32((src >> 16) & 0xFFu, tr);
    uint32_t sg = mul255_u32((src >> 8) & 0xFFu, tg);
    uint32_t sb = mul255_u32(src & 0xFFu, tb);
    return (sa << 24) | (sr << 16) | (sg << 8) | sb;
}

static inline uint32_t additive_px(uint32_t dst, uint32_t src, uint32_t a) {
    if (a == 0u) return dst;
    uint32_t sr = mul255_u32((src >> 16) & 0xFFu, a);
    uint32_t sg = mul255_u32((src >> 8) & 0xFFu, a);
    uint32_t sb = mul255_u32(src & 0xFFu, a);
    uint32_t dr = ((dst >> 16) & 0xFFu) + sr; if (dr > 255u) dr = 255u;
    uint32_t dg = ((dst >> 8) & 0xFFu) + sg;  if (dg > 255u) dg = 255u;
    uint32_t db = (dst & 0xFFu) + sb;         if (db > 255u) db = 255u;
    return 0xFF000000u | (dr << 16) | (dg << 8) | db;
}

void pxe_blit_copy(uint32_t* dst, int dst_pitch_bytes,
                   const uint32_t* src, int src_pitch_bytes,
                   int w, int h) {
    if (!dst || !src || w <= 0 || h <= 0) return;
    uint8_t* dp = (uint8_t*)dst;
    const uint8_t* sp = (const uint8_t*)src;
    for (int y = 0; y < h; y++) {
        uint32_t* d = (uint32_t*)dp;
        const uint32_t* s = (const uint32_t*)sp;
        int x = 0;
        for (; x + 4 <= w; x += 4) {
            __m128i v = _mm_loadu_si128((const __m128i*)(s + x));
            _mm_storeu_si128((__m128i*)(d + x), v);
        }
        for (; x < w; x++) {
            d[x] = s[x];
        }
        dp += dst_pitch_bytes;
        sp += src_pitch_bytes;
    }
}

void pxe_blit_fill_alpha(uint32_t* dst, int dst_pitch_bytes,
                         int w, int h, uint32_t argb) {
    if (!dst || w <= 0 || h <= 0) return;
    uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0u) return;

    uint8_t* dp = (uint8_t*)dst;
    if (a == 255u) {
        uint32_t solid = 0xFF000000u | (argb & 0x00FFFFFFu);
        __m128i v = _mm_set1_epi32((int)solid);
        for (int y = 0; y < h; y++) {
            uint32_t* d = (uint32_t*)dp;
            int x = 0;
            for (; x + 4 <= w; x += 4) {
                _mm_storeu_si128((__m128i*)(d + x), v);
            }
            for (; x < w; x++) d[x] = solid;
            dp += dst_pitch_bytes;
        }
        return;
    }

    const __m128i zero = _mm_setzero_si128();
    const __m128i v_a = _mm_set1_epi16((short)a);
    const __m128i v_inv = _mm_set1_epi16((short)(255u - a));
    const __m128i v_128 = _mm_set1_epi16(128);
    const __m128i v_src = _mm_unpacklo_epi8(_mm_set1_epi32((int)argb), zero);
    const __m128i v_sa = _mm_mullo_epi16(v_src, v_a);
    const __m128i v_ff = _mm_set1_epi32((int)0xFF000000u);

    for (int y = 0; y < h; y++) {
        uint32_t* d = (uint32_t*)dp;
        int x = 0;
        for (; x + 2 <= w; x += 2) {
            __m128i dv = _mm_loadl_epi64((const __m128i*)(d + x));
            __m128i d16 = _mm_unpacklo_epi8(dv, zero);
            __m128i sum = _mm_add_epi16(_mm_add_epi16(v_sa, _mm_mullo_epi16(d16, v_inv)), v_128);
            __m128i out16 = _mm_srli_epi16(_mm_add_epi16(sum, _mm_srli_epi16(sum, 8)), 8);
            __m128i out8 = _mm_or_si128(_mm_packus_epi16(out16, zero), v_ff);
            _mm_storel_epi64((__m128i*)(d + x), out8);
        }
        for (; x < w; x++) {
            d[x] = blend_alpha_px(d[x], argb, a);
        }
        dp += dst_pitch_bytes;
    }
}

void pxe_blit_alpha(uint32_t* dst, int dst_pitch_bytes,
                    const uint32_t* src, int src_pitch_bytes,
                    int w, int h, uint8_t global_alpha) {
    if (!dst || !src || w <= 0 || h <= 0 || global_alpha == 0u) return;

    const __m128i zero = _mm_setzero_si128();
    const __m128i v_255 = _mm_set1_epi16(255);
    const __m128i v_128 = _mm_set1_epi16(128);
    const __m128i v_ga = _mm_set1_epi16((short)global_alpha);
    const __m128i v_ff = _mm_set1_epi32((int)0xFF000000u);

    uint8_t* dp = (uint8_t*)dst;
    const uint8_t* sp = (const uint8_t*)src;
    for (int y = 0; y < h; y++) {
        uint32_t* d = (uint32_t*)dp;
        const uint32_t* s = (const uint32_t*)sp;
        int x = 0;
        for (; x + 2 <= w; x += 2) {
            uint32_t s0 = s[x], s1 = s[x + 1];
            uint32_t a0 = (s0 >> 24) & 0xFFu;
            uint32_t a1 = (s1 >> 24) & 0xFFu;
            if ((a0 | a1) == 0u) continue;
            if (global_alpha == 255u && a0 == 255u && a1 == 255u) {
                d[x] = 0xFF000000u | s0;
                d[x + 1] = 0xFF000000u | s1;
                continue;
            }
            __m128i sv = _mm_loadl_epi64((const __m128i*)(s + x));
            __m128i dv = _mm_loadl_epi64((const __m128i*)(d + x));
            __m128i s16 = _mm_unpacklo_epi8(sv, zero);
            __m128i d16 = _mm_unpacklo_epi8(dv, zero);
            /* Broadcast alpha of each pixel across its 4 lanes: shuffle [3,3,3,3] in lo & hi 64b */
            __m128i a_lo = _mm_shufflelo_epi16(s16, _MM_SHUFFLE(3, 3, 3, 3));
            __m128i a16  = _mm_shufflehi_epi16(a_lo, _MM_SHUFFLE(3, 3, 3, 3));
            if (global_alpha != 255u) {
                __m128i t = _mm_add_epi16(_mm_mullo_epi16(a16, v_ga), v_128);
                a16 = _mm_srli_epi16(_mm_add_epi16(t, _mm_srli_epi16(t, 8)), 8);
            }
            __m128i inv = _mm_sub_epi16(v_255, a16);
            __m128i sum = _mm_add_epi16(
                _mm_add_epi16(_mm_mullo_epi16(s16, a16), _mm_mullo_epi16(d16, inv)),
                v_128);
            __m128i out16 = _mm_srli_epi16(_mm_add_epi16(sum, _mm_srli_epi16(sum, 8)), 8);
            __m128i out8 = _mm_or_si128(_mm_packus_epi16(out16, zero), v_ff);
            _mm_storel_epi64((__m128i*)(d + x), out8);
        }
        for (; x < w; x++) {
            uint32_t spx = s[x];
            uint32_t a = (spx >> 24) & 0xFFu;
            if (global_alpha != 255u) a = mul255_u32(a, global_alpha);
            d[x] = blend_alpha_px(d[x], spx, a);
        }
        dp += dst_pitch_bytes;
        sp += src_pitch_bytes;
    }
}

void pxe_blit_tint_alpha(uint32_t* dst, int dst_pitch_bytes,
                         const uint32_t* src, int src_pitch_bytes,
                         int w, int h, uint32_t tint_argb) {
    if (!dst || !src || w <= 0 || h <= 0) return;
    uint32_t ta = (tint_argb >> 24) & 0xFFu;
    if (ta == 0u) return;
    if ((tint_argb & 0x00FFFFFFu) == 0x00FFFFFFu) {
        pxe_blit_alpha(dst, dst_pitch_bytes, src, src_pitch_bytes, w, h, (uint8_t)ta);
        return;
    }

    const __m128i zero = _mm_setzero_si128();
    const __m128i v_255 = _mm_set1_epi16(255);
    const __m128i v_128 = _mm_set1_epi16(128);
    const __m128i v_tint = _mm_unpacklo_epi8(_mm_set1_epi32((int)tint_argb), zero);
    const __m128i v_ff = _mm_set1_epi32((int)0xFF000000u);

    uint32_t tr = (tint_argb >> 16) & 0xFFu;
    uint32_t tg = (tint_argb >> 8) & 0xFFu;
    uint32_t tb = tint_argb & 0xFFu;

    uint8_t* dp = (uint8_t*)dst;
    const uint8_t* sp = (const uint8_t*)src;
    for (int y = 0; y < h; y++) {
        uint32_t* d = (uint32_t*)dp;
        const uint32_t* s = (const uint32_t*)sp;
        int x = 0;
        for (; x + 2 <= w; x += 2) {
            if (((s[x] | s[x + 1]) & 0xFF000000u) == 0u) continue;
            __m128i sv = _mm_loadl_epi64((const __m128i*)(s + x));
            __m128i dv = _mm_loadl_epi64((const __m128i*)(d + x));
            __m128i s16 = _mm_unpacklo_epi8(sv, zero);
            /* Modulate s16 by tint_argb (all 4 channels B,G,R,A) */
            __m128i mt = _mm_add_epi16(_mm_mullo_epi16(s16, v_tint), v_128);
            s16 = _mm_srli_epi16(_mm_add_epi16(mt, _mm_srli_epi16(mt, 8)), 8);

            __m128i a_lo = _mm_shufflelo_epi16(s16, _MM_SHUFFLE(3, 3, 3, 3));
            __m128i a16  = _mm_shufflehi_epi16(a_lo, _MM_SHUFFLE(3, 3, 3, 3));
            __m128i inv  = _mm_sub_epi16(v_255, a16);
            __m128i d16  = _mm_unpacklo_epi8(dv, zero);
            __m128i sum  = _mm_add_epi16(
                _mm_add_epi16(_mm_mullo_epi16(s16, a16), _mm_mullo_epi16(d16, inv)),
                v_128);
            __m128i out16 = _mm_srli_epi16(_mm_add_epi16(sum, _mm_srli_epi16(sum, 8)), 8);
            __m128i out8 = _mm_or_si128(_mm_packus_epi16(out16, zero), v_ff);
            _mm_storel_epi64((__m128i*)(d + x), out8);
        }
        for (; x < w; x++) {
            uint32_t tp = tint_px(s[x], tr, tg, tb, ta);
            d[x] = blend_alpha_px(d[x], tp, (tp >> 24) & 0xFFu);
        }
        dp += dst_pitch_bytes;
        sp += src_pitch_bytes;
    }
}

void pxe_blit_additive(uint32_t* dst, int dst_pitch_bytes,
                       const uint32_t* src, int src_pitch_bytes,
                       int w, int h, uint32_t tint_argb) {
    if (!dst || !src || w <= 0 || h <= 0) return;
    uint32_t ta = (tint_argb >> 24) & 0xFFu;
    if (ta == 0u) return;

    const __m128i zero = _mm_setzero_si128();
    const __m128i v_128 = _mm_set1_epi16(128);
    const __m128i v_tint = _mm_unpacklo_epi8(_mm_set1_epi32((int)tint_argb), zero);
    const __m128i v_ff = _mm_set1_epi32((int)0xFF000000u);

    uint32_t tr = (tint_argb >> 16) & 0xFFu;
    uint32_t tg = (tint_argb >> 8) & 0xFFu;
    uint32_t tb = tint_argb & 0xFFu;

    uint8_t* dp = (uint8_t*)dst;
    const uint8_t* sp = (const uint8_t*)src;
    for (int y = 0; y < h; y++) {
        uint32_t* d = (uint32_t*)dp;
        const uint32_t* s = (const uint32_t*)sp;
        int x = 0;
        for (; x + 2 <= w; x += 2) {
            if (((s[x] | s[x + 1]) & 0xFF000000u) == 0u) continue;
            __m128i sv = _mm_loadl_epi64((const __m128i*)(s + x));
            __m128i dv = _mm_loadl_epi64((const __m128i*)(d + x));
            __m128i s16 = _mm_unpacklo_epi8(sv, zero);
            __m128i mt = _mm_add_epi16(_mm_mullo_epi16(s16, v_tint), v_128);
            s16 = _mm_srli_epi16(_mm_add_epi16(mt, _mm_srli_epi16(mt, 8)), 8);

            __m128i a_lo = _mm_shufflelo_epi16(s16, _MM_SHUFFLE(3, 3, 3, 3));
            __m128i a16  = _mm_shufflehi_epi16(a_lo, _MM_SHUFFLE(3, 3, 3, 3));
            __m128i sc = _mm_add_epi16(_mm_mullo_epi16(s16, a16), v_128);
            sc = _mm_srli_epi16(_mm_add_epi16(sc, _mm_srli_epi16(sc, 8)), 8);
            __m128i sc8 = _mm_packus_epi16(sc, zero);
            __m128i out8 = _mm_or_si128(_mm_adds_epu8(dv, sc8), v_ff);
            _mm_storel_epi64((__m128i*)(d + x), out8);
        }
        for (; x < w; x++) {
            uint32_t tp = tint_px(s[x], tr, tg, tb, ta);
            d[x] = additive_px(d[x], tp, (tp >> 24) & 0xFFu);
        }
        dp += dst_pitch_bytes;
        sp += src_pitch_bytes;
    }
}

static inline uint32_t sample_bilinear(const uint32_t* src, int src_w, int src_h,
                                       int src_stride, int32_t u16, int32_t v16) {
    int x0 = u16 >> 16;
    int y0 = v16 >> 16;
    if (x0 < 0 || y0 < 0 || x0 >= src_w || y0 >= src_h) return 0u;
    int x1 = (x0 + 1 < src_w) ? (x0 + 1) : x0;
    int y1 = (y0 + 1 < src_h) ? (y0 + 1) : y0;
    uint32_t fx = (uint32_t)((u16 >> 8) & 0xFF);
    uint32_t fy = (uint32_t)((v16 >> 8) & 0xFF);
    uint32_t ifx = 256u - fx;
    uint32_t ify = 256u - fy;

    uint32_t c00 = src[y0 * src_stride + x0];
    uint32_t c10 = src[y0 * src_stride + x1];
    uint32_t c01 = src[y1 * src_stride + x0];
    uint32_t c11 = src[y1 * src_stride + x1];

    uint32_t w00 = (ifx * ify) >> 8;
    uint32_t w10 = (fx  * ify) >> 8;
    uint32_t w01 = (ifx * fy)  >> 8;
    uint32_t w11 = (fx  * fy)  >> 8;

    uint32_t a = (((c00 >> 24) & 0xFFu) * w00 + ((c10 >> 24) & 0xFFu) * w10 +
                  ((c01 >> 24) & 0xFFu) * w01 + ((c11 >> 24) & 0xFFu) * w11) >> 8;
    uint32_t r = (((c00 >> 16) & 0xFFu) * w00 + ((c10 >> 16) & 0xFFu) * w10 +
                  ((c01 >> 16) & 0xFFu) * w01 + ((c11 >> 16) & 0xFFu) * w11) >> 8;
    uint32_t g = (((c00 >> 8)  & 0xFFu) * w00 + ((c10 >> 8)  & 0xFFu) * w10 +
                  ((c01 >> 8)  & 0xFFu) * w01 + ((c11 >> 8)  & 0xFFu) * w11) >> 8;
    uint32_t b = ((c00 & 0xFFu) * w00 + (c10 & 0xFFu) * w10 +
                  (c01 & 0xFFu) * w01 + (c11 & 0xFFu) * w11) >> 8;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

void pxe_blit_transform(uint32_t* dst, int dst_x, int dst_y, int dst_w, int dst_h,
                        int dst_stride_px, int dst_clip_w, int dst_clip_h,
                        const uint32_t* src, int src_w, int src_h, int src_stride_px,
                        const int32_t m[6], uint32_t tint_argb,
                        int blend_mode, int bilinear) {
    if (!dst || !src || !m || dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;

    int x0 = dst_x < 0 ? 0 : dst_x;
    int y0 = dst_y < 0 ? 0 : dst_y;
    int x1 = dst_x + dst_w; if (x1 > dst_clip_w) x1 = dst_clip_w;
    int y1 = dst_y + dst_h; if (y1 > dst_clip_h) y1 = dst_clip_h;
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t ta = (tint_argb >> 24) & 0xFFu;
    uint32_t tr = (tint_argb >> 16) & 0xFFu;
    uint32_t tg = (tint_argb >> 8) & 0xFFu;
    uint32_t tb = tint_argb & 0xFFu;
    int has_tint = (tint_argb != 0xFFFFFFFFu);

    for (int y = y0; y < y1; y++) {
        uint32_t* row = dst + (size_t)y * (size_t)dst_stride_px;
        int32_t u = m[0] * x0 + m[1] * y + m[2];
        int32_t v = m[3] * x0 + m[4] * y + m[5];
        for (int x = x0; x < x1; x++) {
            uint32_t spx;
            if (bilinear) {
                spx = sample_bilinear(src, src_w, src_h, src_stride_px, u, v);
            } else {
                int sx = u >> 16;
                int sy = v >> 16;
                if ((unsigned)sx < (unsigned)src_w && (unsigned)sy < (unsigned)src_h) {
                    spx = src[(size_t)sy * (size_t)src_stride_px + (size_t)sx];
                } else {
                    spx = 0u;
                }
            }
            if (spx & 0xFF000000u) {
                if (has_tint) spx = tint_px(spx, tr, tg, tb, ta);
                uint32_t a = (spx >> 24) & 0xFFu;
                if (blend_mode == PXE_BLEND_COPY) {
                    row[x] = 0xFF000000u | (spx & 0x00FFFFFFu);
                } else if (blend_mode == PXE_BLEND_ADDITIVE) {
                    row[x] = additive_px(row[x], spx, a);
                } else {
                    row[x] = blend_alpha_px(row[x], spx, a);
                }
            }
            u += m[0];
            v += m[3];
        }
    }
}

