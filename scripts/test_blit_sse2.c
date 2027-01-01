#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <pxe/gfx.h>

static int iabs(int v) { return v < 0 ? -v : v; }

int main(void) {
    uint32_t dst[64];
    uint32_t src[64];

    /* 1. Copy blit */
    for (int i = 0; i < 64; i++) {
        dst[i] = 0;
        src[i] = 0xFF102030u + (uint32_t)i;
    }
    pxe_blit_copy(dst, 8 * 4, src, 8 * 4, 8, 8);
    assert(memcmp(dst, src, sizeof(dst)) == 0);

    /* 2. Alpha blend (50% red over blue -> ~128, 0, 128) */
    for (int i = 0; i < 16; i++) {
        dst[i] = 0xFF0000FFu;
        src[i] = 0x80FF0000u;
    }
    pxe_blit_alpha(dst, 16 * 4, src, 16 * 4, 15, 1, 255);
    for (int i = 0; i < 15; i++) {
        int r = (int)((dst[i] >> 16) & 0xFFu);
        int g = (int)((dst[i] >> 8) & 0xFFu);
        int b = (int)(dst[i] & 0xFFu);
        assert(iabs(r - 128) <= 2);
        assert(g == 0);
        assert(iabs(b - 127) <= 2);
    }

    /* 3. Tint + Alpha (white src * green tint @ alpha 255 -> pure green) */
    for (int i = 0; i < 16; i++) {
        dst[i] = 0xFF000000u;
        src[i] = 0xFFFFFFFFu;
    }
    pxe_blit_tint_alpha(dst, 16 * 4, src, 16 * 4, 13, 1, 0xFF00FF00u);
    for (int i = 0; i < 13; i++) {
        assert((dst[i] & 0x00FFFFFFu) == 0x0000FF00u);
    }

    /* 4. Additive saturation (200 + 200 -> 255 clamped) */
    for (int i = 0; i < 16; i++) {
        dst[i] = 0xFFC86432u;
        src[i] = 0xFFC8C8C8u;
    }
    pxe_blit_additive(dst, 16 * 4, src, 16 * 4, 9, 1, 0xFFFFFFFFu);
    for (int i = 0; i < 9; i++) {
        assert(((dst[i] >> 16) & 0xFFu) == 255u);
        assert(((dst[i] >> 8) & 0xFFu) == 255u);
        assert((dst[i] & 0xFFu) == 250u);
    }

    /* 5. Affine transform (identity 1:1 copy via 16.16 fixed point) */
    memset(dst, 0, sizeof(dst));
    for (int i = 0; i < 16; i++) src[i] = 0xFFAA5511u;
    int32_t id_mat[6] = { 1 << 16, 0, 0, 0, 1 << 16, 0 };
    pxe_blit_transform(dst, 0, 0, 4, 4, 8, 8, 8, src, 4, 4, 4,
                       id_mat, 0xFFFFFFFFu, PXE_BLEND_ALPHA, 0);
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            assert(dst[y * 8 + x] == 0xFFAA5511u);
        }
    }

    /* 6. Alpha solid fill */
    for (int i = 0; i < 16; i++) dst[i] = 0xFF000000u;
    pxe_blit_fill_alpha(dst, 16 * 4, 11, 1, 0x80FFFFFFu);
    for (int i = 0; i < 11; i++) {
        int r = (int)((dst[i] >> 16) & 0xFFu);
        assert(iabs(r - 128) <= 2);
    }

    printf("test_blit_sse2: PASS\n");
    return 0;
}

