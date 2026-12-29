/* Host-side regression tests for NV43 software logic.
 *
 * Mock MMIO does not model PGRAPH rendering by itself; the NV40_3D tests
 * below include a small transaction-level model of the exact 2D-in-3D command
 * subset the driver emits (object bind, DMA binds, RT setup, 8-stream vertex
 * batches, VB_VERTEX_BATCH, the four FP30 programs fp_solid / fp_tex_tint /
 * fp_blur_separable / fp_crystal_glass, two RECT texture units with bilinear
 * filtering and alpha blending) so that the pushed command stream, the integer
 * IEEE-754 vertex encoding, the 4-pass real-time blur pipeline and the
 * off-screen self-test can be verified end to end without hardware.  Pixel
 * correctness on a real NV43 GeForce 6600LE is still confirmed at boot by the
 * same self-test. */
#include <assert.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <pdv/ddk.h>

static void test_write32(volatile void* address, uint32_t value);
static uint32_t test_read32(const volatile void* address);
static void test_write8(volatile void* address, uint8_t value);
static uint8_t test_read8(const volatile void* address);
#define pdv_mmio_write32 test_write32
#define pdv_mmio_read32 test_read32
#define pdv_mmio_write8 test_write8
#define pdv_mmio_read8 test_read8
#include "../drivers/pdv/nvg7x/nvg7x.c"
#undef pdv_mmio_read8
#undef pdv_mmio_write8
#undef pdv_mmio_read32
#undef pdv_mmio_write32

static uint32_t regs[0x700000U / 4U];
static uint8_t crtc[2][256];
static uint8_t crtc_index[2];
static uint32_t user[0x1000U / 4U];
static uint32_t pramin[NV43_PRAMIN_MAP_SIZE / 4U];
static uint32_t grctx[NV43_GRCTX_MAP_SIZE / 4U];
static uint32_t work[NV43_WORK_BYTES / 4U];
static uint32_t ctxprog_buf[NV43_CP_MAX_INSNS];
static unsigned int ctxprog_len;
static uint32_t pixels[32 * 8];             /* legacy 2D LFB mock (1 KiB) */
static uint8_t vram[3U * 1024U * 1024U];    /* model VRAM for DWM offsets < 3 MiB */
static pdv_fb_surface_t surface;
static pdv_pci_device_t pci;
static uint32_t put_history[8];
static unsigned int nputs, map_count, flush_count, set_surface_count;
static unsigned int vblank_clears, vblank_polls;
static int vblank_armed;
static uint32_t last_start_at_vblank_clear;
static char log_buf[16384];
static size_t log_len;

/* ------------------------------------------------------------------------- */
/* NV40_3D command stream model                                              */
/* ------------------------------------------------------------------------- */
static struct {
    int enabled;
    int corrupt_blur;       /* fault injection: blur passes produce garbage */
    uint32_t parsed_word;
    int obj_bound;
    unsigned int obj_binds;
    uint32_t dma_notify, dma_tex0, dma_tex1, dma_col0, dma_col1, dma_col2, dma_col3;
    uint32_t dma_zeta, dma_vtx0, dma_vtx1, dma_fence, dma_query;
    uint32_t dma_unk190, dma_unk1ac, dma_unk1b0;
    uint32_t fp, fp_control, multisample_ctl, transform_timeout;
    uint32_t engine, render_enable, depth_control, fp_reg_control;
    uint32_t attrib_color, attrib_tex_coord, attrib_tex_coord_ex;
    uint32_t const_read_limits, mipmap_rounding, vp_scale_w;
    unsigned int vtx_inv_1710, r1718_flushes, tex_cache_flushes;
    uint32_t color0_off, color0_pitch, color1_pitch, color2_pitch, color3_pitch;
    uint32_t rt_fmt, rt_w, rt_h;
    uint32_t scissor_x, scissor_y, scissor_w, scissor_h;
    uint32_t tex_off[2], tex_fmt[2], tex_en[2], tex_swz[2], tex_size1[2];
    uint32_t tex_filter[2], tex_npot[2];
    uint32_t vtxbuf[8], vtxfmt[16];
    uint32_t prim, blend, blend_src, blend_dst;
    uint32_t vp_attrib_en, vp_result_en, vp_start, vp_upload_id, vp_upload_slot;
    uint32_t vp_words[8][4];
    unsigned int draws, solid_draws, tex_draws, blur_draws, glass_draws, blend_draws;
    uint32_t rt_hist_off[16], rt_hist_w[16], rt_hist_h[16], rt_hist_pitch[16];
    unsigned int rt_hist_n;
} emu;

static float emu_f32(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static int emu_floor(float f) {
    int i = (int)f;
    if ((float)i > f) i--;
    return i;
}

static void emu_method(uint32_t method, uint32_t v) {
    if (method == NV43_3D_M_DMA_NOTIFY) emu.dma_notify = v;
    else if (method == NV43_3D_M_DMA_TEXTURE0) emu.dma_tex0 = v;
    else if (method == NV43_3D_M_DMA_TEXTURE1) emu.dma_tex1 = v;
    else if (method == NV43_3D_M_DMA_COLOR0) emu.dma_col0 = v;
    else if (method == NV43_3D_M_DMA_COLOR1) emu.dma_col1 = v;
    else if (method == NV43_3D_M_DMA_UNK190) emu.dma_unk190 = v;
    else if (method == NV43_3D_M_DMA_COLOR2) emu.dma_col2 = v;
    else if (method == NV43_3D_M_DMA_COLOR3) emu.dma_col3 = v;
    else if (method == NV43_3D_M_DMA_ZETA) emu.dma_zeta = v;
    else if (method == NV43_3D_M_DMA_VTXBUF0) emu.dma_vtx0 = v;
    else if (method == NV43_3D_M_DMA_VTXBUF1) emu.dma_vtx1 = v;
    else if (method == NV43_3D_M_DMA_FENCE) emu.dma_fence = v;
    else if (method == NV43_3D_M_DMA_QUERY) emu.dma_query = v;
    else if (method == NV43_3D_M_DMA_UNK1AC) emu.dma_unk1ac = v;
    else if (method == NV43_3D_M_DMA_UNK1B0) emu.dma_unk1b0 = v;
    else if (method == NV43_3D_M_RT_HORIZ) emu.rt_w = v >> 16;
    else if (method == NV43_3D_M_RT_VERT) emu.rt_h = v >> 16;
    else if (method == NV43_3D_M_RT_FORMAT) emu.rt_fmt = v;
    else if (method == NV43_3D_M_SCISSOR_HORIZ) {
        emu.scissor_x = v & 0xFFFFU;
        emu.scissor_w = v >> 16;
    } else if (method == NV43_3D_M_SCISSOR_VERT) {
        emu.scissor_y = v & 0xFFFFU;
        emu.scissor_h = v >> 16;
    }
    else if (method == NV43_3D_M_COLOR0_PITCH) emu.color0_pitch = v;
    else if (method == NV43_3D_M_COLOR1_PITCH) emu.color1_pitch = v;
    else if (method == NV43_3D_M_COLOR2_PITCH) emu.color2_pitch = v;
    else if (method == NV43_3D_M_COLOR3_PITCH) emu.color3_pitch = v;
    else if (method == NV43_3D_M_MULTISAMPLE_CTL) emu.multisample_ctl = v;
    else if (method == NV43_3D_M_ENGINE) {
        assert(v == NV43_3D_ENGINE_PASSTHRU);
        emu.engine = v;
    } else if (method == NV43_3D_M_RENDER_ENABLE) {
        /* Mode in bits [25:24] must be 1 (always render); 0 disables draws. */
        assert(v == NV43_3D_RENDER_ENABLE_ALWAYS);
        emu.render_enable = v;
    } else if (method == NV43_3D_M_DEPTH_CONTROL) emu.depth_control = v;
    else if (method == NV43_3D_M_FP_REG_CONTROL) emu.fp_reg_control = v;
    else if (method == NV43_3D_M_ATTRIB_COLOR) emu.attrib_color = v;
    else if (method == NV43_3D_M_ATTRIB_TEX_COORD) emu.attrib_tex_coord = v;
    else if (method == NV43_3D_M_ATTRIB_TEX_COORD_EX) emu.attrib_tex_coord_ex = v;
    else if (method == NV43_3D_M_CONST_READ_LIMITS) emu.const_read_limits = v;
    else if (method == NV43_3D_M_MIPMAP_ROUNDING) emu.mipmap_rounding = v;
    else if (method == 0x0A3CU) emu.vp_scale_w = v;
    else if (method == NV43_3D_M_VTX_CACHE_INV_1710) emu.vtx_inv_1710++;
    else if (method == NV43_3D_M_R1718) emu.r1718_flushes++;
    else if (method == NV43_3D_M_TEX_CACHE_CTL) emu.tex_cache_flushes++;
    else if (method == NV43_3D_M_TRANSFORM_TIMEOUT) {
        /* Real NV43 PGRAPH rejects REGISTER_COUNT==0 (bits 31:16) with
         * DATA_ERROR / INVALID_VALUE; valid allocations are 32 or 48 regs. */
        uint32_t reg_count = v >> 16;
        assert((reg_count == 32U || reg_count == 48U) && (v & 0xFFFFU) != 0U);
        emu.transform_timeout = v;
    }
    else if (method == NV43_3D_M_COLOR0_OFFSET) {
        emu.color0_off = v;
        if (emu.rt_hist_n < 16U) {
            emu.rt_hist_off[emu.rt_hist_n] = v;
            emu.rt_hist_w[emu.rt_hist_n] = emu.rt_w;
            emu.rt_hist_h[emu.rt_hist_n] = emu.rt_h;
            emu.rt_hist_pitch[emu.rt_hist_n] = emu.color0_pitch;
            emu.rt_hist_n++;
        }
    } else if (method == NV43_3D_M_FP_ACTIVE_PROGRAM) {
        /* NV40 FP_ACTIVE_PROGRAM requires 256-byte aligned base addresses. */
        assert(((v & ~3U) & 0xFFU) == 0U);
        emu.fp = v;
    }
    else if (method == NV43_3D_M_FP_CONTROL) emu.fp_control = v;
    else if (method == NV43_3D_M_BLEND_FUNC_ENABLE) emu.blend = v;
    else if (method == NV43_3D_M_BLEND_FUNC_SRC) emu.blend_src = v;
    else if (method == NV43_3D_M_BLEND_FUNC_DST) emu.blend_dst = v;
    else if (method == NV43_3D_M_VP_ATTRIB_EN) emu.vp_attrib_en = v;
    else if (method == NV43_3D_M_VP_RESULT_EN) emu.vp_result_en = v;
    else if (method == NV43_3D_M_VP_START_FROM_ID) emu.vp_start = v;
    else if (method == NV43_3D_M_VP_UPLOAD_FROM_ID) {
        emu.vp_upload_id = v;
        emu.vp_upload_slot = v;
    } else if (method == NV43_3D_M_VERTEX_BEGIN_END) emu.prim = v;
    else if (method >= NV43_3D_M_VTXBUF0 && method < NV43_3D_M_VTXBUF0 + 32U) {
        emu.vtxbuf[(method - NV43_3D_M_VTXBUF0) / 4U] = v;
    } else if (method >= NV43_3D_M_VTXFMT0 && method < NV43_3D_M_VTXFMT0 + 64U) {
        emu.vtxfmt[(method - NV43_3D_M_VTXFMT0) / 4U] = v;
    } else if (method >= NV43_3D_M_TEX_SIZE1_0 && method < NV43_3D_M_TEX_SIZE1_0 + 8U) {
        emu.tex_size1[(method - NV43_3D_M_TEX_SIZE1_0) / 4U] = v;
    } else if (method >= NV43_3D_M_TEX_OFFSET0 && method < NV43_3D_M_TEX_OFFSET0 + 0x40U) {
        uint32_t unit = (method - NV43_3D_M_TEX_OFFSET0) / NV43_3D_M_TEX_UNIT_STRIDE;
        uint32_t sub = (method - NV43_3D_M_TEX_OFFSET0) % NV43_3D_M_TEX_UNIT_STRIDE;
        if (unit < 2U) {
            switch (sub) {
                case 0x00U: emu.tex_off[unit] = v; break;
                case 0x04U:
                    /* NV40_3D TEX_FORMAT: FORMAT is only bits [12:8] and
                     * bits [31:20] are NV30-only log2 sizes, but bit 15
                     * (0x8000) is mandatory.  Missing it raises PGRAPH
                     * DATA_ERROR / INVALID_VALUE on real NV43 (v26A453k log:
                     * mthd=0x1a04 data=0x00016529). */
                    assert((v & NV43_3D_TEXFMT_UNK15) != 0U);
                    assert((v & 0xFFF00000U) == 0U);
                    emu.tex_fmt[unit] = v;
                    break;
                case 0x0CU: emu.tex_en[unit] = v; break;
                case 0x10U: emu.tex_swz[unit] = v; break;
                case 0x14U:
                    /* NV40 TEX_FILTER requires bit 13 (0x2000); Mesa sets it
                     * for every sampler and blit.  Missing it raises PGRAPH
                     * DATA_ERROR / INVALID_VALUE on real NV43 (v26A454a1 log:
                     * mthd=0x1a14 data=0x02020000). */
                    assert((v & NV43_3D_TEXFILTER_UNK13) != 0U);
                    emu.tex_filter[unit] = v;
                    break;
                case 0x18U: emu.tex_npot[unit] = v; break;
                default: break;
            }
        }
    }
}

/* Whitelist of method offsets that the NV40_3D (0x4097) class actually
 * implements on NV43.  The host model used to ignore unknown methods, which
 * hid an illegal-method fault (NV30-only NORMALIZE_ENABLE and an NV20 method
 * at 0x1da4 were being sent to real 6600LE silicon).  Any new method emitted
 * by the driver must be added here and validated against Envytools/Mesa. */
static int emu_valid_3d_method(uint32_t method) {
    switch (method) {
    case NV43_3D_M_DMA_NOTIFY:
    case NV43_3D_M_DMA_TEXTURE0:
    case NV43_3D_M_DMA_TEXTURE1:
    case NV43_3D_M_DMA_COLOR1:
    case NV43_3D_M_DMA_UNK190:
    case NV43_3D_M_DMA_COLOR0:
    case NV43_3D_M_DMA_ZETA:
    case NV43_3D_M_DMA_VTXBUF0:
    case NV43_3D_M_DMA_VTXBUF1:
    case NV43_3D_M_DMA_FENCE:
    case NV43_3D_M_DMA_QUERY:
    case NV43_3D_M_DMA_UNK1AC:
    case NV43_3D_M_DMA_UNK1B0:
    case NV43_3D_M_DMA_COLOR2:
    case NV43_3D_M_DMA_COLOR3:
    case NV43_3D_M_RT_HORIZ:
    case NV43_3D_M_RT_VERT:
    case NV43_3D_M_RT_FORMAT:
    case NV43_3D_M_COLOR0_PITCH:
    case NV43_3D_M_COLOR0_OFFSET:
    case NV43_3D_M_ZETA_OFFSET:
    case NV43_3D_M_COLOR1_OFFSET:
    case NV43_3D_M_COLOR1_PITCH:
    case NV43_3D_M_RT_ENABLE:
    case NV43_3D_M_ZETA_PITCH:
    case NV43_3D_M_COLOR2_PITCH:
    case NV43_3D_M_COLOR3_PITCH:
    case NV43_3D_M_COLOR2_OFFSET:
    case NV43_3D_M_COLOR3_OFFSET:
    case NV43_3D_M_VIEWPORT_TX_ORIGIN:
    case NV43_3D_M_VIEWPORT_CLIP_MODE:
    case NV43_3D_M_DITHER_ENABLE:
    case NV43_3D_M_ALPHA_FUNC_ENABLE:
    case NV43_3D_M_ALPHA_FUNC_FUNC:
    case NV43_3D_M_ALPHA_FUNC_REF:
    case NV43_3D_M_BLEND_FUNC_ENABLE:
    case NV43_3D_M_BLEND_FUNC_SRC:
    case NV43_3D_M_BLEND_FUNC_DST:
    case NV43_3D_M_BLEND_EQUATION:
    case NV43_3D_M_COLOR_MASK:
    case NV43_3D_M_STENCIL_ENABLE0:
    case NV43_3D_M_STENCIL_MASK0:
    case NV43_3D_M_STENCIL_ENABLE1:
    case NV43_3D_M_SHADE_MODEL:
    case NV43_3D_M_MRT_BLEND_ENABLE:
    case NV43_3D_M_MRT_COLOR_MASK:
    case NV43_3D_M_COLOR_LOGIC_OP_EN:
    case NV43_3D_M_COLOR_LOGIC_OP_OP:
    case NV43_3D_M_DEPTH_BOUNDS_EN:
    case NV43_3D_M_DEPTH_RANGE_NEAR:
    case 0x0398U: /* DEPTH_RANGE_FAR (second dword of the packet) */
    case NV43_3D_M_MIPMAP_ROUNDING:
    case NV43_3D_M_LINE_SMOOTH_ENABLE:
    case NV43_3D_M_SCISSOR_HORIZ:
    case NV43_3D_M_SCISSOR_VERT:
    case NV43_3D_M_FP_ACTIVE_PROGRAM:
    case NV43_3D_M_VIEWPORT_HORIZ:
    case NV43_3D_M_VIEWPORT_VERT:
    case NV43_3D_M_POLYGON_OFFSET_PT:
    case 0x0A64U: /* POLYGON_OFFSET_LINE_ENABLE */
    case 0x0A68U: /* POLYGON_OFFSET_FILL_ENABLE */
    case NV43_3D_M_DEPTH_FUNC:
    case NV43_3D_M_DEPTH_WRITE_ENABLE:
    case NV43_3D_M_DEPTH_TEST_ENABLE:
    case NV43_3D_M_POLYGON_OFFSET_FAC:
    case 0x0A7CU: /* POLYGON_OFFSET_UNITS */
    case NV43_3D_M_VERTEX_TWO_SIDE_EN:
    case NV43_3D_M_FP_REG_CONTROL:
    case NV43_3D_M_FLATSHADE_FIRST:
    case NV43_3D_M_EDGEFLAG:
    case NV43_3D_M_VP_CLIP_PLANES_EN:
    case NV43_3D_M_POLY_STIPPLE_EN:
    case NV43_3D_M_VTX_CACHE_INV_1710:
    case NV43_3D_M_VTX_CACHE_INVALIDATE:
    case NV43_3D_M_R1718:
    case NV43_3D_M_VB_ELEMENT_BASE:
    case NV43_3D_M_QUERY_ENABLE:
    case NV43_3D_M_VERTEX_BEGIN_END:
    case NV43_3D_M_VB_VERTEX_BATCH:
    case NV43_3D_M_POLYGON_MODE_FRONT:
    case NV43_3D_M_POLYGON_MODE_BACK:
    case NV43_3D_M_CULL_FACE:
    case NV43_3D_M_FRONT_FACE:
    case NV43_3D_M_POLY_SMOOTH_EN:
    case NV43_3D_M_CULL_FACE_ENABLE:
    case NV43_3D_M_FP_CONTROL:
    case NV43_3D_M_CONST_READ_LIMITS:
    case NV43_3D_M_DEPTH_CONTROL:
    case NV43_3D_M_MULTISAMPLE_CTL:
    case NV43_3D_M_COORD_CONVENTIONS:
    case NV43_3D_M_PRIM_RESTART_EN:
    case NV43_3D_M_LINE_STIPPLE_EN:
    case NV43_3D_M_ENGINE:
    case NV43_3D_M_RENDER_ENABLE:
    case NV43_3D_M_VP_UPLOAD_FROM_ID:
    case NV43_3D_M_VP_START_FROM_ID:
    case NV43_3D_M_ZCULL_CONTROL0:
    case NV43_3D_M_ZCULL_CONTROL0 + 4U:
    case NV43_3D_M_ZCULL_CONTROL0 + 8U:
    case NV43_3D_M_POINT_SPRITE:
    case NV43_3D_M_TRANSFORM_TIMEOUT:
    case NV43_3D_M_ATTRIB_COLOR:
    case NV43_3D_M_ATTRIB_TEX_COORD:
    case NV43_3D_M_ATTRIB_TEX_COORD_EX:
    case NV43_3D_M_ATTRIB_UCLIP0:
    case NV43_3D_M_ATTRIB_UCLIP1:
    case NV43_3D_M_TEX_CACHE_CTL:
    case NV43_3D_M_VP_ATTRIB_EN:
    case NV43_3D_M_VP_RESULT_EN:
        return 1;
    default:
        break;
    }
    /* Multi-dword method blocks used by the driver. */
    if (method == NV43_3D_M_VIEWPORT_CLIP_HORIZ ||
        method == NV43_3D_M_VIEWPORT_CLIP_HORIZ + 4U)
        return 1;
    if (method >= NV43_3D_M_UNK_0B40 && method < NV43_3D_M_UNK_0B40 + 8U * 4U)
        return 1; /* TEX_COORD_CONTROL[0..7] */
    if (method >= 0x0A20U && method <= 0x0A3CU)
        return 1; /* VIEWPORT_TRANSLATE (8 floats) */
    if (method >= 0x0B80U && method <= 0x0B8CU)
        return 1; /* VP_UPLOAD_INST0..3 */
    if (method >= NV43_3D_M_POLY_STIPPLE_PAT &&
        method < NV43_3D_M_POLY_STIPPLE_PAT + 32U * 4U)
        return 1; /* POLYGON_STIPPLE_PATTERN[0..31] */
    if (method >= NV43_3D_M_TEX_FILTER_OPT0 &&
        method <= NV43_3D_M_TEX_FILTER_OPT0 + 4U)
        return 1; /* filter optimization for units 0/1 */
    if (method >= NV43_3D_M_VTXBUF0 &&
        method < NV43_3D_M_VTXBUF0 + 16U * 4U)
        return 1; /* VTXBUF0..15 */
    if (method >= NV43_3D_M_VTXFMT0 &&
        method < NV43_3D_M_VTXFMT0 + 16U * 4U)
        return 1; /* VTXFMT0..15 */
    if (method >= NV43_3D_M_TEX_SIZE1_0 &&
        method < NV43_3D_M_TEX_SIZE1_0 + 8U * 4U)
        return 1; /* TEX_SIZE1 for units 0..7 */
    if (method >= NV43_3D_M_TEX_OFFSET0 && method < 0x1C00U) {
        uint32_t off = (method - NV43_3D_M_TEX_OFFSET0) & 0x1FU;
        return off <= 0x1CU; /* 8 dwords per unit for units 0..15 */
    }
    return 0;
}

static int emu_tex_ok(int unit) {
    if (!(emu.tex_fmt[unit] & NV43_3D_TEXFMT_RECT)) return 0;
    if (!(emu.tex_fmt[unit] & NV43_3D_TEXFMT_LINEAR)) return 0;
    if (!(emu.tex_fmt[unit] & NV43_3D_TEXFMT_DMA0)) return 0;
    if (!(emu.tex_fmt[unit] & NV43_3D_TEXFMT_UNK15)) return 0;
    if ((emu.tex_fmt[unit] & 0x1F00U) != NV43_3D_TEXFMT_FORMAT_A8R8G8B8) return 0;
    if (!(emu.tex_en[unit] & NV43_3D_TEXEN_ENABLE)) return 0;
    if (!(emu.tex_filter[unit] & NV43_3D_TEXFILTER_UNK13)) return 0;
    if ((emu.tex_npot[unit] >> 16) == 0U || (emu.tex_npot[unit] & 0xFFFFU) == 0U)
        return 0;
    return 1;
}

/* Linear RECT texture fetch at texel coordinates (texel centres at i + 0.5). */
static void emu_texel(int unit, int x, int y, float out[4]) {
    int w = (int)(emu.tex_npot[unit] >> 16);
    int h = (int)(emu.tex_npot[unit] & 0xFFFFU);
    uint32_t pitch = emu.tex_size1[unit] & 0xFFFFFU;
    if (x < 0) x = 0;
    if (x >= w) x = w - 1;
    if (y < 0) y = 0;
    if (y >= h) y = h - 1;
    uint32_t t = *(const uint32_t*)(vram + emu.tex_off[unit] +
                                    (uint32_t)y * pitch + (uint32_t)x * 4U);
    out[0] = (float)((t >> 16) & 0xFFU) / 255.0f;
    out[1] = (float)((t >> 8) & 0xFFU) / 255.0f;
    out[2] = (float)(t & 0xFFU) / 255.0f;
    out[3] = (float)((t >> 24) & 0xFFU) / 255.0f;
}

static void emu_sample(int unit, float u, float v, float out[4]) {
    if (!(emu.tex_filter[unit] & 0x02000000U)) { /* nearest */
        emu_texel(unit, emu_floor(u), emu_floor(v), out);
        return;
    }
    float fu = u - 0.5f, fv = v - 0.5f;
    int x0 = emu_floor(fu), y0 = emu_floor(fv);
    float fx = fu - (float)x0, fy = fv - (float)y0;
    float a[4], b[4], c[4], d[4];
    emu_texel(unit, x0, y0, a);
    emu_texel(unit, x0 + 1, y0, b);
    emu_texel(unit, x0, y0 + 1, c);
    emu_texel(unit, x0 + 1, y0 + 1, d);
    for (int k = 0; k < 4; ++k) {
        float top = a[k] + (b[k] - a[k]) * fx;
        float bot = c[k] + (d[k] - c[k]) * fx;
        out[k] = top + (bot - top) * fy;
    }
}

static int emu_f32_to_u8(float v) {
    int i = (int)(v * 255.0f + 0.5f);
    if (i < 0) i = 0;
    if (i > 255) i = 255;
    return i;
}

static void emu_draw_quad(void) {
    emu.draws++;
    if (emu.color0_pitch == 0U || emu.rt_w == 0U) return;
    uint32_t stride = (emu.vtxfmt[0] >> 8) & 0xFFU;
    if (stride < 128U || stride != NV43_3D_VERT_STRIDE) return;
    if ((emu.vtxfmt[0] & 0xFU) != NV43_3D_VTXFMT_V32_FLOAT) return;

    /* Which FP30 program is active? */
    uint32_t base = g_nv43_3d.atlas_off;
    uint32_t prog_addr = emu.fp & ~3U;
    int prog = 0;
    if (prog_addr == base + NV43_3D_AT_FP_SOLID) prog = 1;
    else if (prog_addr == base + NV43_3D_AT_FP_TEX) prog = 2;
    else if (prog_addr == base + NV43_3D_AT_FP_BLUR) prog = 3;
    else if (prog_addr == base + NV43_3D_AT_FP_GLASS) prog = 4;
    if (!prog || (emu.fp & 3U) != NV43_3D_FP_DMA0) return;
    if (prog >= 2 && !emu_tex_ok(0)) return;
    if (prog == 4 && !emu_tex_ok(1)) return;
    if (prog == 1) emu.solid_draws++;
    if (prog == 2) emu.tex_draws++;
    if (prog == 3) emu.blur_draws++;
    if (prog == 4) emu.glass_draws++;

    float pos[4][2], col0[4], col1[4], uv[4][5][2];
    for (int v = 0; v < 4; ++v) {
        uint32_t st = (uint32_t)v * stride;
        const uint32_t* p = (const uint32_t*)(vram + emu.vtxbuf[0] + st);
        pos[v][0] = emu_f32(p[0]);
        pos[v][1] = emu_f32(p[1]);
        const uint32_t* c0 = (const uint32_t*)(vram + emu.vtxbuf[1] + st);
        const uint32_t* c1 = (const uint32_t*)(vram + emu.vtxbuf[2] + st);
        if (v == 0)
            for (int k = 0; k < 4; ++k) {
                col0[k] = emu_f32(c0[k]);
                col1[k] = emu_f32(c1[k]);
            }
        for (int t = 0; t < 5; ++t) {
            const uint32_t* q = (const uint32_t*)(vram + emu.vtxbuf[3 + t] + st);
            uv[v][t][0] = emu_f32(q[0]);
            uv[v][t][1] = emu_f32(q[1]);
        }
    }
    int x0 = (int)(pos[0][0] + 0.5f), y0 = (int)(pos[0][1] + 0.5f);
    int x1 = (int)(pos[1][0] + 0.5f), y1 = (int)(pos[2][1] + 0.5f);
    if (x1 <= x0 || y1 <= y0) return;
    if (emu.blend) emu.blend_draws++;
    static const float wgt[3] = { 0.2270270270f, 0.3162162162f, 0.0702702703f };

    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            if (px < 0 || py < 0 || px >= (int)emu.rt_w || py >= (int)emu.rt_h) continue;
            float fx = ((float)(px - x0) + 0.5f) / (float)(x1 - x0);
            float fy = ((float)(py - y0) + 0.5f) / (float)(y1 - y0);
            float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
            if (prog == 1) { /* fp_solid: MOVR_END r0, f[COL0] */
                r = col0[0]; g = col0[1]; b = col0[2]; a = col0[3];
            } else if (prog == 2) { /* fp_tex_tint */
                float u = uv[0][0][0] + (uv[1][0][0] - uv[0][0][0]) * fx;
                float v = uv[0][0][1] + (uv[2][0][1] - uv[0][0][1]) * fy;
                float s[4];
                emu_sample(0, u, v, s);
                r = s[0] * col0[0]; g = s[1] * col0[1];
                b = s[2] * col0[2]; a = s[3] * col0[3];
            } else if (prog == 3) { /* fp_blur_separable: 5 taps, weights w0/w1/w2 */
                float s[5][4];
                for (int t = 0; t < 5; ++t) {
                    float u = uv[0][t][0] + (uv[1][t][0] - uv[0][t][0]) * fx;
                    float v = uv[0][t][1] + (uv[2][t][1] - uv[0][t][1]) * fy;
                    emu_sample(0, u, v, s[t]);
                }
                if (emu.corrupt_blur) {
                    r = g = b = 0.0f; a = 0.0f;
                } else {
                    float acc[4];
                    for (int k = 0; k < 4; ++k)
                        acc[k] = wgt[0] * s[0][k] +
                                 wgt[1] * (s[1][k] + s[2][k]) +
                                 wgt[2] * (s[3][k] + s[4][k]);
                    r = acc[0]; g = acc[1]; b = acc[2]; a = acc[3];
                }
            } else { /* fp_crystal_glass */
                float u0 = uv[0][0][0] + (uv[1][0][0] - uv[0][0][0]) * fx;
                float v0 = uv[0][0][1] + (uv[2][0][1] - uv[0][0][1]) * fy;
                float u1 = uv[0][1][0] + (uv[1][1][0] - uv[0][1][0]) * fx;
                float v1 = uv[0][1][1] + (uv[2][1][1] - uv[0][1][1]) * fy;
                float s0[4], s1[4];
                emu_sample(0, u0, v0, s0);
                emu_sample(1, u1, v1, s1);
                float tint_a = col0[3];
                float hl_a = col1[0];
                r = s0[0] + (col0[0] - s0[0]) * tint_a + s1[0] * hl_a;
                g = s0[1] + (col0[1] - s0[1]) * tint_a + s1[0] * hl_a;
                b = s0[2] + (col0[2] - s0[2]) * tint_a + s1[0] * hl_a;
                a = s1[3]; /* A_out = corner mask */
            }
            int R = emu_f32_to_u8(r), G = emu_f32_to_u8(g);
            int B = emu_f32_to_u8(b), A = emu_f32_to_u8(a);
            uint32_t* dst = (uint32_t*)(vram + emu.color0_off +
                                        (uint32_t)py * emu.color0_pitch +
                                        (uint32_t)px * 4U);
            if (emu.blend) {
                uint32_t d = *dst;
                uint32_t dr = (d >> 16) & 0xFFU, dg = (d >> 8) & 0xFFU, db = d & 0xFFU;
                uint32_t da = (d >> 24) & 0xFFU;
                uint32_t inv = 255U - (uint32_t)A;
                R = (int)(((uint32_t)R * (uint32_t)A + dr * inv + 127U) / 255U);
                G = (int)(((uint32_t)G * (uint32_t)A + dg * inv + 127U) / 255U);
                B = (int)(((uint32_t)B * (uint32_t)A + db * inv + 127U) / 255U);
                /* Alpha blend state: src alpha factor ONE, dst alpha factor
                 * ONE_MINUS_SRC_ALPHA -> A_out = A + dstA * (1 - A). */
                A = (int)((uint32_t)A + (da * inv + 127U) / 255U);
                if (A > 255) A = 255;
            }
            *dst = ((uint32_t)A << 24) | ((uint32_t)R << 16) |
                   ((uint32_t)G << 8) | (uint32_t)B;
        }
    }
}

static uint32_t emu_ramht_slot(uint32_t handle) {
    uint32_t hash = (handle ^ (handle >> 9) ^ (handle >> 18) ^ (handle >> 27)) & 0x1FFU;
    for (uint32_t probe = 0; probe < 512U; ++probe) {
        uint32_t slot = (hash + probe) & 0x1FFU;
        uint32_t h = pramin[slot * 2U];
        uint32_t ctx = pramin[slot * 2U + 1U];
        if (h == handle && ctx != 0U) return slot;
        if (h == 0U && ctx == 0U) break;
    }
    assert(!"RAMHT lookup failed");
    return 0;
}

static uint32_t emu_ramht_lookup(uint32_t handle, uint32_t* out_engine) {
    uint32_t slot = emu_ramht_slot(handle);
    assert(pramin[slot * 2U] == handle);
    uint32_t val = pramin[slot * 2U + 1U];
    if (out_engine) *out_engine = (val >> 20) & 3U;
    return val & 0xFFFFU;
}

static void emu_process(uint32_t from, uint32_t to) {
    const uint32_t* ring = (const uint32_t*)(const void*)g_nv43.ring;
    if (!ring || to > NV43_CMD_WORDS) return;
    if (from > to) from = 0U;
    uint32_t i = from;
    while (i < to) {
        uint32_t hdr = ring[i];
        if (hdr == 0x20000000U) break; /* jump packet: wrap marker */
        uint32_t count = (hdr >> 18) & 0x7FFU;
        uint32_t sub = (hdr >> 13) & 7U;
        uint32_t method = hdr & 0x1FFFU;
        if (i + 1U + count > to) break;
        if (sub == NV43_SUB_3D) {
            if (method == 0U && count == 1U) {
                uint32_t engine = 0;
                uint32_t inst = emu_ramht_lookup(ring[i + 1U], &engine);
                assert(engine == 1U && inst == NV43_3D_INST);
                emu.obj_binds++;
                emu.obj_bound = (ring[i + 1U] == NV43_HANDLE_3D);
            } else if (emu.obj_bound) {
                if (method == NV43_3D_M_VP_UPLOAD_INST0 && count >= 4U) {
                    /* The VP instruction window auto-advances one 4-dword
                     * instruction per upload packet. */
                    assert(emu_valid_3d_method(method));
                    if (emu.vp_upload_slot < 8U)
                        for (uint32_t k = 0; k < 4U; ++k)
                            emu.vp_words[emu.vp_upload_slot][k] = ring[i + 1U + k];
                    emu.vp_upload_slot++;
                } else {
                    for (uint32_t k = 0; k < count; ++k) {
                        uint32_t m = method + 4U * k;
                        uint32_t v = ring[i + 1U + k];
                        assert(emu_valid_3d_method(m));
                        if (m >= 0x0180U && m < 0x0200U) {
                            /* PFIFO puller translates handles in 0x0180..0x01FC
                             * via RAMHT.  Handle 0 must resolve to the registered
                             * NV01_NULL_CLASS object (used for DMA_FENCE, which
                             * rejects the generic VRAM DMA object); a bare 0
                             * without that RAMHT entry is a CACHE_ERROR(NO_HASH). */
                            uint32_t engine = 0;
                            uint32_t inst = emu_ramht_lookup(v, &engine);
                            uint32_t w0 = pramin[(inst - 0x1000U) * 4U];
                            if (v == 0U) {
                                assert(engine == 1U);
                                assert(inst == NV43_3D_NULL_INST);
                                assert(w0 == NV43_3D_NULL_CLASS_W0);
                                assert(pramin[(inst - 0x1000U) * 4U + 1U] ==
                                       NV43_3D_NULL_LIMIT);
                            } else {
                                assert(engine == 0U && inst >= 0x1000U);
                                assert((w0 & 0xFFFU) == 0x03DU);
                            }
                            v = inst;
                        }
                        emu_method(m, v);
                    }
                }
                if (method == NV43_3D_M_VB_VERTEX_BATCH &&
                    emu.prim == NV43_3D_BEGIN_END_TRI_STRIP) {
                    emu_draw_quad();
                }
            }
        }
        i += 1U + count;
    }
}

static uint32_t test_read32(const volatile void* address) {
    if (address == regs + (NV_PCRTC_BASE + NV_PCRTC_INTR_0) / 4U ||
        address == regs + (NV_PCRTC_BASE + NV_HEAD_STRIDE + NV_PCRTC_INTR_0) / 4U) {
        if (vblank_armed) {
            vblank_polls++;
            if (vblank_polls >= 2U) {
                /* Simulate next hardware VBlank latching bit 0. */
                *(volatile uint32_t*)(uintptr_t)address |= 1U;
                vblank_armed = 0;
            }
        }
    }
    return *(const volatile uint32_t*)address;
}

static void test_write32(volatile void* address, uint32_t value) {
    if (address == regs + NV43_PFIFO_INTR / 4U ||
        address == regs + NV43_PGRAPH_INTR / 4U) {
        *(volatile uint32_t*)address &= ~value; /* write to clear */
        return;
    }
    if (address == regs + (NV_PCRTC_BASE + NV_PCRTC_INTR_0) / 4U ||
        address == regs + (NV_PCRTC_BASE + NV_HEAD_STRIDE + NV_PCRTC_INTR_0) / 4U) {
        *(volatile uint32_t*)address &= ~value;
        if (value & 1U) {
            if (!vblank_armed) {
                vblank_clears++;
                vblank_polls = 0U;
                vblank_armed = 1;
                last_start_at_vblank_clear =
                    regs[(NV_PCRTC_BASE + (unsigned int)g_head * NV_HEAD_STRIDE +
                          NV_CRTC_START_REG) / 4U];
            }
        }
        return;
    }
    if (address == regs + 0x400324U / 4U && value == 0U) {
        ctxprog_len = 0U;
    } else if (address == regs + 0x400328U / 4U) {
        if (ctxprog_len < NV43_CP_MAX_INSNS) ctxprog_buf[ctxprog_len++] = value;
    }
    *(volatile uint32_t*)address = value;
    if (address == regs + 0x400304U / 4U && (value & 1U)) {
        /* Emulate NV40 hardware ctxprog USER_LOAD finishing: NEXT -> CUR. */
        regs[0x40032CU / 4U] = regs[0x400330U / 4U];
    }
    if (address == user + NV43_USER_PUT / 4U) {
        if (nputs < sizeof(put_history) / sizeof(put_history[0])) put_history[nputs] = value;
        nputs++;
        if (emu.enabled) {
            emu_process(emu.parsed_word, value / 4U);
            emu.parsed_word = value / 4U;
        }
        user[NV43_USER_GET / 4U] = value;
    }
}

static void test_write8(volatile void* address, uint8_t value) {
    for (int head = 0; head < 2; ++head) {
        volatile uint8_t* port = (uint8_t*)regs + NV_PCIO_BASE + head * NV_PCIO_HEAD_STRIDE + 0x03D4U;
        if (address == port) {
            crtc_index[head] = value;
            return;
        }
        if (address == port + 1) {
            crtc[head][crtc_index[head]] = value;
            return;
        }
    }
    *(volatile uint8_t*)address = value;
}

static uint8_t test_read8(const volatile void* address) {
    for (int head = 0; head < 2; ++head) {
        const uint8_t* port = (uint8_t*)regs + NV_PCIO_BASE + head * NV_PCIO_HEAD_STRIDE + 0x03D4U;
        if (address == port + 1) return crtc[head][crtc_index[head]];
    }
    return *(const volatile uint8_t*)address;
}

static volatile void* test_map(uint64_t phys, size_t bytes) {
    map_count++;
    if (phys == g_bar0 + NV43_PRAMIN && bytes == sizeof(pramin)) return pramin;
    if (phys == g_bar0 + NV43_GRCTX_BAR0_OFF && bytes == sizeof(grctx)) return grctx;
    if (phys == g_bar0 + NV43_USER && bytes == sizeof(user)) return user;
    uint64_t usable = (uint64_t)g_nv43.vram_bytes - NV43_RAMIN_RESERVE;
    if (usable > pci.bar[1].size) usable = pci.bar[1].size;
    if (phys == g_bar1 + (usable & ~0xFFFULL) - sizeof(work) && bytes == sizeof(work))
        return work;
    return NULL;
}

static volatile void* test_map_wc(uint64_t phys, size_t bytes) {
    uint64_t off = phys >= g_bar1 ? phys - g_bar1 : 0;
    if (off == 0) return pixels; /* legacy 2D LFB mock (offset 0 window) */
    if (off + bytes <= sizeof(vram)) return vram + off;
    return NULL;
}
static void test_sleep_ms(int ms) { (void)ms; }
static void test_set_surface(const pdv_fb_surface_t* surf, unsigned char* new_lfb) {
    (void)new_lfb;
    surface = *surf;
    set_surface_count++;
}
static int test_get_timing_ex(int w, int h, int refresh_hz, pdv_display_timing_t* out) {
    (void)refresh_hz;
    if (w == 1280 && h == 1024) {
        *out = (pdv_display_timing_t){
            .h_display = 1280, .h_total = 1688, .h_sync_start = 1328, .h_sync_end = 1440,
            .v_display = 1024, .v_total = 1066, .v_sync_start = 1025, .v_sync_end = 1028,
            .pixel_clock_khz = 108000, .refresh_hz = 60,
            .h_sync_positive = 1, .v_sync_positive = 1,
        };
        return 1;
    }
    if (w == 1280 && h == 720) {
        *out = (pdv_display_timing_t){
            .h_display = 1280, .h_total = 1650, .h_sync_start = 1390, .h_sync_end = 1430,
            .v_display = 720, .v_total = 750, .v_sync_start = 725, .v_sync_end = 730,
            .pixel_clock_khz = 74250, .refresh_hz = 60,
            .h_sync_positive = 1, .v_sync_positive = 1,
        };
        return 1;
    }
    return 0;
}
static void test_flush(void) { flush_count++; }
static void test_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(log_buf + log_len, sizeof(log_buf) - log_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        log_len += (size_t)n;
        if (log_len >= sizeof(log_buf)) log_len = sizeof(log_buf) - 1U;
    }
}
static unsigned char* test_get_lfb(void) { return (unsigned char*)pixels; }
static void test_get_surface(pdv_fb_surface_t* out) { *out = surface; }
static void test_get_mode(int* w, int* h, int* bpp) {
    *w = (int)surface.width;
    *h = (int)surface.height;
    *bpp = (int)surface.bpp;
}

static const pdv_kernel_api_t api = {
    .mmio_map_uc = test_map,
    .mmio_map_wc = test_map_wc,
    .sleep_ms = test_sleep_ms,
    .log_printf = test_log,
    .fb_flush = test_flush,
    .fb_get_lfb = test_get_lfb,
    .fb_get_surface = test_get_surface,
    .fb_set_surface = test_set_surface,
    .fb_get_desktop_mode = test_get_mode,
    .display_get_mode_timing_ex = test_get_timing_ex,
};

static void setup(void) {
    memset(regs, 0, sizeof(regs));
    memset(crtc, 0, sizeof(crtc));
    memset(crtc_index, 0, sizeof(crtc_index));
    memset(user, 0, sizeof(user));
    memset(pramin, 0, sizeof(pramin));
    memset(grctx, 0, sizeof(grctx));
    memset(ctxprog_buf, 0, sizeof(ctxprog_buf));
    ctxprog_len = 0;
    memset(work, 0, sizeof(work));
    memset(pixels, 0, sizeof(pixels));
    memset(vram, 0, sizeof(vram));
    memset(&emu, 0, sizeof(emu));
    log_len = 0;
    log_buf[0] = 0;
    g_nv43 = (nv43_state_t){0};
    g_nv43_3d = (nv43_3d_state_t){0};
    g_nv43.eligible = 1;
    g_nv43.vram_bytes = 128U << 20;
    g_head = g_nv43_digital = g_nv43_tv = 0;
    g_nv43_pll_single_stage = 0;
    g_nv43_pll_stage2 = NV43_PLL_STAGE2_X4;
    g_nv_mode_count = 0;
    g_has_boot_vpll = 0;
    g_crystal_khz = 27000U;
    g_vpll_ref_khz = 108000U;
    g_max_pclk_khz = 165000U;
    g_vram_size = 128U << 20;
    g_active = 1;
    g_regs = (volatile unsigned char*)regs;
    g_kapi = &api;
    g_bar0 = 0xD0000000U;
    g_bar1 = 0xE0000000U;
    g_bar1_size = 128U << 20;
    pci.bar[0].size = 16U << 20;
    pci.bar[1].size = 64U << 20; /* BAR1 can be smaller than physical VRAM. */
    g_pci = &pci;
    surface = (pdv_fb_surface_t){
        .framebuffer_phys = g_bar1, .width = 32, .height = 8, .pitch = 128, .bpp = 32,
        .red_mask_size = 8, .red_mask_shift = 16, .green_mask_size = 8,
        .green_mask_shift = 8, .blue_mask_size = 8, .blue_mask_shift = 0,
    };
    g_cur_h = (int)surface.height;
    g_cur_pitch = (int)surface.pitch;
    nputs = map_count = flush_count = set_surface_count = 0;
    vblank_clears = vblank_polls = 0;
    vblank_armed = 0;
    last_start_at_vblank_clear = 0xFFFFFFFFU;
    regs[NV43_PFIFO_CACHE_STATUS / 4U] = NV43_PFIFO_CACHE_EMPTY;
}

/* ------------------------------------------------------------------------- */
/* Legacy 2D / modeset tests (unchanged behaviour)                           */
/* ------------------------------------------------------------------------- */
static void test_mapping_and_cursor(void) {
    setup();
    g_nv43.eligible = 0;
    nv43_configure_mode(&surface);
    assert(map_count == 0 && !nvidia_g7x_is_2d_active() && !nvidia_g7x_has_hw_cursor());
    g_nv43.eligible = 1;

    uint32_t end = (uint32_t)pci.bar[1].size - NV43_WORK_BYTES;
    const uint32_t fb_bytes = surface.pitch * surface.height;
    surface.bpp = 24;
    surface.framebuffer_phys = g_bar1 + end - fb_bytes + 1;
    nv43_configure_mode(&surface);
    assert(map_count == 0); /* One byte into the work area is not allowed. */
    surface.framebuffer_phys--;
    regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] = end;
    nv43_configure_mode(&surface);
    assert(map_count == 0); /* Hardware scanout also must not overlap. */
    regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] = 0;
    regs[NV43_PFB_TILE / 4U] = (end & 0xFFFF0000U) | 1U;
    regs[NV43_PFB_TILE / 4U + 1] = 0x03FF0000U;
    nv43_configure_mode(&surface);
    assert(map_count == 0); /* Work area intersects a tiled region. */
    regs[NV43_PFB_TILE / 4U] = 0;
    nv43_configure_mode(&surface);
    assert(map_count == 1 && g_nv43.work_off == end);
    assert(nvidia_g7x_has_hw_cursor() && !nvidia_g7x_is_2d_active());
    assert(g_nv43.cursor[0] == 0xFF000000U && g_nv43.cursor[2 * 64 + 1] == 0xFFFFFFFFU);
    assert(g_nv43.cursor[64 * 64 - 1] == 0);
    assert(nvidia_g7x_set_cursor(9, 13, 1));
    assert(regs[(NV_PRAMDAC_BASE + NV43_RAMDAC_CURSOR_POS) / 4U] == 0x000D0009U);
    assert(nvidia_g7x_flip_scanout(end - fb_bytes));
    assert(!nvidia_g7x_flip_scanout(end - fb_bytes + 1));
}

static void test_ring(void) {
    setup();
    assert(nv43_prepare_vram(&surface));
    g_nv43.user = (volatile uint8_t*)user;
    g_nv43.put = NV43_CMD_WORDS - 3U;
    g_nv43.pending = 1;
    user[NV43_USER_GET / 4U] = g_nv43.put * 4;
    assert(nv43_emit_fill(1, 2, 3, 4, 0x00AA3300U));
    assert(g_nv43.ring[NV43_CMD_WORDS - 3] == 0x20000000U);
    assert(nputs == 2 && flush_count == 2 && put_history[0] == 32 && put_history[1] == 48);
    assert(g_nv43.ring[8] == 0x000CC3FCU && g_nv43.ring[9] == 0x00AA3300U);
    assert(g_nv43.ring[10] == 0x00010002U && g_nv43.ring[11] == 0x00030004U);
    assert(nv43_wait_idle());

    /* GET can reach PUT while the cache is still nonempty: do not return
     * success or leave active PGRAPH behind when that state times out. */
    assert(nv43_emit_blt(1, 2, 3, 4, 5, 6));
    regs[NV43_PMC_ENABLE / 4U] = (1U << 24) | NV43_2D_ENGINES;
    regs[NV43_PFIFO_CACHE_STATUS / 4U] = 0;
    assert(!nv43_wait_idle());
    assert(g_nv43.faulted && !g_nv43.pending);
    assert(regs[NV43_PMC_ENABLE / 4U] == (1U << 24));
    assert(!nv43_emit_blt(1, 2, 3, 4, 5, 6));
}

static void test_mode_rebind(void) {
    setup();
    assert(nv43_prepare_vram(&surface));
    g_nv43.user = (volatile uint8_t*)user;
    g_nv43.engine_ready = 1; /* Emulate an engine that passed the VRAM test. */
    nv43_configure_mode(&surface);
    assert(nvidia_g7x_is_2d_active() && g_nv43.surface_format == NV43_SURF_XRGB8888);
    nvidia_g7x_screen_blt(0, 0, 2, 0, 5, 1);
    assert(g_nv43.pending && g_nv43.surface_format == NV43_SURF_ARGB8888);
    nvidia_g7x_sync();
    assert(!g_nv43.pending);
    assert(nvidia_g7x_set_cursor(3, 4, 1));

    surface.bpp = 24;
    nv43_configure_mode(&surface);
    assert(!nvidia_g7x_is_2d_active() && g_nv43.cursor_visible);
    surface.bpp = 16;
    surface.pitch = 64;
    surface.red_mask_size = surface.blue_mask_size = 5;
    surface.red_mask_shift = 11;
    surface.green_mask_size = 6;
    surface.green_mask_shift = 5;
    nv43_configure_mode(&surface);
    assert(nvidia_g7x_is_2d_active() && g_nv43.surface_format == NV43_SURF_RGB565);
    assert(g_nv43.surface_pitch == 64 && g_nv43.cursor_visible && map_count == 1);
    assert(regs[(NV_PRAMDAC_BASE + NV43_RAMDAC_CURSOR_POS) / 4U] == 0x00040003U);
}

static void test_failed_readback_and_cpu_fallback(void) {
    setup();
    nv43_configure_mode(&surface); /* GET advances, but no pixels change. */
    assert(g_nv43.faulted && !nvidia_g7x_is_2d_active() && nvidia_g7x_has_hw_cursor());
    for (unsigned int i = 0; i < sizeof(pixels) / sizeof(pixels[0]); ++i) assert(pixels[i] == 0);
    unsigned int before = nputs;
    nv43_configure_mode(&surface);
    assert(nputs == before); /* A modeset must not retry a faulted engine. */

    for (unsigned int i = 0; i < 32; ++i) pixels[i] = i | 0xFE000000U;
    nvidia_g7x_screen_blt(0, 0, 3, 0, 12, 1);
    for (unsigned int i = 0; i < 12; ++i) assert(pixels[3 + i] == (i | 0xFE000000U));
    nvidia_g7x_fill_rect(INT_MIN, 0, INT_MAX, 1, 0);
    assert(pixels[0] == 0xFE000000U);
    nvidia_g7x_fill_rect(-1, 0, 3, 1, 0x12345678U);
    assert(pixels[0] == 0x12345678U && pixels[1] == 0x12345678U && pixels[2] == 0xFE000002U);
}

static void test_nv43_modeset(void) {
    setup();
    int single = 0;
    uint32_t stage2 = 0;
    assert(nv43_clock_reference(27000U, 0U, NV43_PLL_STAGE2_X4, 0, &single, &stage2) == 108000U);
    assert(!single && stage2 == NV43_PLL_STAGE2_X4);
    assert(nv43_clock_reference(27000U, 1U << 8, NV43_PLL_STAGE2_X4, 0, &single, &stage2) == 27000U);
    assert(single);
    assert(nv43_clock_reference(27000U, 0U, 0x00000401U, 0, &single, &stage2) == 27000U);
    assert(single);

    g_nv43_digital = 1;
    ((uint8_t*)regs)[NV_PVIO_BASE + 0x03CCU] = 0x2BU;
    regs[(NV_PRAMDAC_BASE + NV43_FP_DEBUG1) / 4U] = 0x10001000U;
    regs[(NV_PRAMDAC_BASE + NV43_FP_TG_CONTROL) / 4U] = 0x00000000U;

    assert(nvidia_g7x_set_mode_ex(1280, 1024, 32, 60, NULL));
    assert(set_surface_count == 1 && surface.width == 1280 && surface.height == 1024);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_HORIZ) / 4U] == 1279U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_HORIZ + 4U) / 4U] == 1687U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_VERT) / 4U] == 1023U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_VERT + 4U) / 4U] == 1065U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_DEBUG1) / 4U] == 0U);
    assert((regs[(NV_PRAMDAC_BASE + NV43_FP_TG_CONTROL) / 4U] &
            (NV43_FP_MODE_MASK | NV43_FP_DISPEN_MASK | NV43_FP_POLARITY_MASK)) ==
           (NV43_FP_MODE_CENTER | NV43_FP_DISPEN_POS | (1U << 4) | 1U));
    assert((regs[(NV_PCRTC_BASE + NV_CRTC_CONFIG_REG) / 4U] & NV_CRTC_CONFIG_MMIO_START) != 0U);

    assert(nvidia_g7x_set_mode_ex(1280, 720, 32, 60, NULL));
    assert(set_surface_count == 2 && surface.width == 1280 && surface.height == 720);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_HORIZ) / 4U] == 1279U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_HORIZ + 4U) / 4U] == 1649U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_VERT) / 4U] == 719U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_VERT + 4U) / 4U] == 749U);
}

/* ------------------------------------------------------------------------- */
/* Integer IEEE-754 helpers                                                   */
/* ------------------------------------------------------------------------- */
static float f32_from_bits(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static void test_f32_helpers(void) {
    assert(nv43_f32_from_i32(0) == 0x00000000U);
    assert(nv43_f32_from_i32(1) == 0x3F800000U);
    assert(nv43_f32_from_i32(-1) == 0xBF800000U);
    assert(nv43_f32_from_i32(2) == 0x40000000U);
    assert(nv43_f32_from_i32(INT32_MIN) == 0xCF000000U);
    assert(nv43_f32_from_i32(INT32_MAX) == 0x4F000000U); /* rounds up to 2^31 */
    for (int32_t v = -70000; v <= 70000; v += 7) {
        float f = (float)v;
        uint32_t want;
        memcpy(&want, &f, 4);
        assert(nv43_f32_from_i32(v) == want);
    }
    static const int32_t edge[] = {INT32_MIN, INT32_MIN + 1, -16777217, -16777216, -16777215,
                                   -65537, -65536, 65535, 65536, 16777215, 16777216,
                                   16777217, INT32_MAX - 1, INT32_MAX};
    for (unsigned int i = 0; i < sizeof(edge) / sizeof(edge[0]); ++i) {
        float f = (float)edge[i];
        uint32_t want;
        memcpy(&want, &f, 4);
        assert(nv43_f32_from_i32(edge[i]) == want);
    }
    assert(nv43_f32_from_q16(0) == 0x00000000U);
    assert(nv43_f32_from_q16(1 << 16) == 0x3F800000U);
    assert(nv43_f32_from_q16(1 << 15) == 0x3F000000U);
    assert(nv43_f32_from_q16(-(1 << 16)) == 0xBF800000U);
    for (int32_t q = -200000; q <= 200000; q += 13) {
        double d = (double)q / 65536.0;
        float f = (float)d;
        uint32_t want;
        memcpy(&want, &f, 4);
        assert(nv43_f32_from_q16(q) == want);
    }
    for (int c = 0; c < 256; ++c) {
        float f = (float)c / 255.0f;
        uint32_t want;
        memcpy(&want, &f, 4);
        assert(nv43_f32_from_u8_norm((uint8_t)c) == want);
        assert(f32_from_bits(want) >= 0.0f && f32_from_bits(want) <= 1.0f);
    }
    /* The blur kernel weights embedded in nv43_shaders.h must be the exact
     * IEEE-754 roundings of the documented coefficients. */
    assert(nv43_f32_from_scaled(243768414U, -30, 0) == NV43_BLUR_W0_F32);
    assert(nv43_f32_from_scaled(339534577U, -30, 0) == NV43_BLUR_W1_F32);
    assert(nv43_f32_from_scaled(75452128U, -30, 0) == NV43_BLUR_W2_F32);
    assert(f32_from_bits(NV43_BLUR_W0_F32) == 0.2270270270f);
    assert(f32_from_bits(NV43_BLUR_W1_F32) == 0.3162162162f);
    assert(f32_from_bits(NV43_BLUR_W2_F32) == 0.0702702703f);
    double sum = (double)f32_from_bits(NV43_BLUR_W0_F32) +
                 2.0 * (double)f32_from_bits(NV43_BLUR_W1_F32) +
                 2.0 * (double)f32_from_bits(NV43_BLUR_W2_F32);
    assert(sum > 0.999999 && sum < 1.000001);
    /* Blur tap offsets (Q16.16) match the documented pixel offsets. */
    assert(f32_from_bits(nv43_f32_from_q16(NV43_BLUR_OFF1_Q16)) > 1.3846f &&
           f32_from_bits(nv43_f32_from_q16(NV43_BLUR_OFF1_Q16)) < 1.3847f);
    assert(f32_from_bits(nv43_f32_from_q16(NV43_BLUR_OFF2_Q16)) > 3.2307f &&
           f32_from_bits(nv43_f32_from_q16(NV43_BLUR_OFF2_Q16)) < 3.2309f);
}

/* ------------------------------------------------------------------------- */
/* Phase 6: FP30 microcode format + crystal glass atlas                       */
/* ------------------------------------------------------------------------- */
static uint32_t fp_logic(const uint32_t* prog, uint32_t i) {
    return NV40_FP_WORD(prog[i]);
}

static void test_3d_shader_microcode(void) {
    /* Sizes: whole 128-bit instructions, large enough for the documented
     * programs and well inside the 1 MiB atlas pool.  Every FP30 program
     * offset must be 256-byte aligned for NV40 FP_ACTIVE_PROGRAM. */
    assert(NV43_FP_SOLID_DWORDS == 8 && NV43_FP_TEX_DWORDS == 12 &&
           NV43_FP_BLUR_DWORDS == 64 && NV43_FP_GLASS_DWORDS == 40);
    assert((NV43_FP_SOLID_DWORDS % 4U) == 0 && (NV43_FP_TEX_DWORDS % 4U) == 0 &&
           (NV43_FP_BLUR_DWORDS % 4U) == 0 && (NV43_FP_GLASS_DWORDS % 4U) == 0);
    assert((NV43_3D_AT_FP_SOLID & 0xFFU) == 0U &&
           (NV43_3D_AT_FP_TEX & 0xFFU) == 0U &&
           (NV43_3D_AT_FP_BLUR & 0xFFU) == 0U &&
           (NV43_3D_AT_FP_GLASS & 0xFFU) == 0U);
    assert(NV43_3D_AT_FP_SOLID + NV43_FP_SOLID_DWORDS * 4U <= NV43_3D_AT_FP_TEX);
    assert(NV43_3D_AT_FP_TEX + NV43_FP_TEX_DWORDS * 4U <= NV43_3D_AT_FP_BLUR);
    assert(NV43_3D_AT_FP_BLUR + NV43_FP_BLUR_DWORDS * 4U <= NV43_3D_AT_FP_GLASS);
    assert(NV43_3D_AT_FP_GLASS + NV43_FP_GLASS_DWORDS * 4U <= NV43_3D_AT_GLASS_TEX);
    assert(NV43_3D_AT_VERT + NV43_3D_AT_VERT_SLOTS * NV43_3D_AT_VERT_SZ <=
           NV43_3D_ATLAS_BYTES);

    const uint32_t* progs[4] = {nv43_fp_solid, nv43_fp_tex_tint,
                                nv43_fp_blur_separable, nv43_fp_crystal_glass};
    const uint32_t lens[4] = {NV43_FP_SOLID_DWORDS, NV43_FP_TEX_DWORDS,
                              NV43_FP_BLUR_DWORDS, NV43_FP_GLASS_DWORDS};
    /* Dword offsets of every instruction word0 inside each program (inline
     * constant blocks occupy the gaps in fp_blur_separable); every program
     * also ends with a 4-dword NOP+END trailer matching Mesa nvfx_fragprog.c. */
    static const uint32_t insn_at[4][10] = {
        {0},
        {0, 4},
        {0, 4, 12, 16, 24, 28, 36, 40, 48, 52},
        {0, 4, 8, 12, 16, 20, 24, 28, 32},
    };
    static const uint32_t insn_n[4] = {1, 2, 10, 9};
    /* On little-endian x86-64 hosts, FP30 microcode words must be stored
     * unswapped (matching Mesa nv30_fragprog.c / nv30_transfer.c). */
    for (int p = 0; p < 4; ++p) {
        unsigned int ends = 0;
        for (uint32_t i = 0; i < lens[p]; ++i) {
            uint32_t w = progs[p][i];
            assert(NV40_FP_WORD(NV40_FP_WORD(w)) == w);
        }
        /* Verify the trailing NOP + END terminator. */
        assert(progs[p][lens[p] - 4U] == NV40_FP_WORD(NV40_FP_END_BIT));
        assert(progs[p][lens[p] - 3U] == 0U &&
               progs[p][lens[p] - 2U] == 0U &&
               progs[p][lens[p] - 1U] == 0U);
        for (uint32_t i = 0; i < insn_n[p]; ++i) {
            uint32_t w0 = fp_logic(progs[p], insn_at[p][i]);
            uint32_t w1 = fp_logic(progs[p], insn_at[p][i] + 1U);
            if (w0 & NV40_FP_END_BIT) ends++;
            assert((w0 & NV40_FP_END_BIT) ==
                   (i + 1U == insn_n[p] ? NV40_FP_END_BIT : 0U));
            /* Every FP30 instruction must carry COND_TR (exec_if_lt|eq|gr) in
             * SRC0 (w1); 0 encodes COND=FL (never execute) on real NV43. */
            assert((w1 & NV40_FP_COND_TR) == NV40_FP_COND_TR);
        }
        assert(ends == 1);
    }
    /* fp_solid: MOVR_END r0, f[COL0] — verify raw little-endian words too. */
    assert(nv43_fp_solid[0] == 0x01003E81U);
    assert(nv43_fp_solid[1] == 0x1C9DC801U);
    assert(nv43_fp_solid[2] == 0x0001C800U);
    assert(nv43_fp_solid[3] == 0x0001C800U);
    assert(fp_logic(nv43_fp_solid, 0) ==
           (NV40_FP_OP(NV40_FP_OP_MOV) | NV40_FP_OUTMASK_ALL |
            NV40_FP_OUT_REG_HALF | NV40_FP_INPUT(NV40_FP_INPUT_COL0) |
            NV40_FP_END_BIT));
    /* fp_tex_tint: TEX r0, f[TEX0], tex0 ; MULR_END r0, r0, f[COL0] */
    assert(nv43_fp_tex_tint[0] == 0x17009E00U);
    assert(nv43_fp_tex_tint[1] == 0x1C9DC801U);
    assert(fp_logic(nv43_fp_tex_tint, 0) == 0x17009E00U);
    assert((fp_logic(nv43_fp_tex_tint, 0) >> 24) == NV40_FP_OP_TEX);
    assert(nv43_fp_tex_tint[4] == 0x02003E81U);
    assert(fp_logic(nv43_fp_tex_tint, 4) == 0x02003E81U);
    assert((fp_logic(nv43_fp_tex_tint, 4) >> 24) == NV40_FP_OP_MUL);
    assert(fp_logic(nv43_fp_tex_tint, 4) & NV40_FP_END_BIT);

    /* fp_blur_separable: 10 instructions + 5 inline constant blocks; the
     * instruction stream carries 5 TEX taps and the three kernel weights. */
    static const uint32_t blur_insn_at[10] = {0, 4, 12, 16, 24, 28, 36, 40, 48, 52};
    static const uint32_t blur_k_at[5] = {8, 20, 32, 44, 56};
    static const uint32_t blur_k_val[5] = {NV43_BLUR_W0_F32, NV43_BLUR_W1_F32,
                                           NV43_BLUR_W1_F32, NV43_BLUR_W2_F32,
                                           NV43_BLUR_W2_F32};
    unsigned int tex_insns = 0, mad_insns = 0;
    static const uint32_t blur_dst[10] = {0, 0, 1, 0, 1, 0, 1, 0, 1, 0};
    for (int i = 0; i < 10; ++i) {
        uint32_t w0 = fp_logic(nv43_fp_blur_separable, blur_insn_at[i]);
        uint32_t op = (w0 >> 24) & 0x3FU;
        assert(((w0 >> 1) & 0x3FU) == blur_dst[i]);
        assert(op == NV40_FP_OP_TEX || op == NV40_FP_OP_MUL || op == NV40_FP_OP_MAD);
        if (op == NV40_FP_OP_TEX) {
            tex_insns++;
            /* tex unit 0, fragment texcoord 4 + n selected in word 0. */
            assert((w0 & (0xFU << 13)) >= (NV40_FP_INPUT(NV40_FP_INPUT_TC(0)) & (0xFU << 13)));
            assert((w0 & (0xFU << 17)) == 0);
        }
        if (op == NV40_FP_OP_MAD) mad_insns++;
        if (i == 9) assert(w0 & NV40_FP_END_BIT);
        else assert((w0 & NV40_FP_END_BIT) == 0);
    }
    assert(tex_insns == 5 && mad_insns == 4);
    for (int i = 0; i < 5; ++i)
        for (int k = 0; k < 4; ++k)
            assert(fp_logic(nv43_fp_blur_separable, blur_k_at[i] + (uint32_t)k) ==
                   blur_k_val[i]);

    /* fp_crystal_glass: TEX, TEX, MOV, ADD, MAD, MOV, MAD, MOV, MOVR_END. */
    static const uint32_t glass_op[9] = {
        NV40_FP_OP_TEX, NV40_FP_OP_TEX, NV40_FP_OP_MOV, NV40_FP_OP_ADD,
        NV40_FP_OP_MAD, NV40_FP_OP_MOV, NV40_FP_OP_MAD, NV40_FP_OP_MOV,
        NV40_FP_OP_MOV,
    };
    static const uint32_t glass_dst[9] = {0, 1, 2, 3, 0, 2, 0, 0, 0};
    for (int i = 0; i < 9; ++i) {
        uint32_t w0 = fp_logic(nv43_fp_crystal_glass, (uint32_t)i * 4U);
        assert(((w0 >> 24) & 0x3FU) == glass_op[i]);
        assert(((w0 >> 1) & 0x3FU) == glass_dst[i]);
        if (i == 8) {
            assert(w0 & NV40_FP_END_BIT);
            assert(w0 & NV40_FP_OUT_REG_HALF);
            assert(w0 & NV40_FP_SATURATE);
        } else {
            assert((w0 & NV40_FP_END_BIT) == 0);
        }
    }
    /* tex0 = unit 0, tex1 = unit 1; COL1 selected for the highlight scalar. */
    assert((fp_logic(nv43_fp_crystal_glass, 0) & (0xFU << 17)) == 0);
    assert((fp_logic(nv43_fp_crystal_glass, 4) & (0xFU << 17)) == (1U << 17));
    assert((fp_logic(nv43_fp_crystal_glass, 20) & (0xFU << 13)) ==
           (NV40_FP_INPUT(NV40_FP_INPUT_COL1) & (0xFU << 13)));
    /* Per-program FP_CONTROL temporary counts. */
    assert(NV43_FP_CTRL_SOLID == (2U << 24) && NV43_FP_CTRL_TEX == (2U << 24) &&
           NV43_FP_CTRL_BLUR == (2U << 24) && NV43_FP_CTRL_GLASS == (4U << 24));

    /* 64x64 crystal atlas: TL/TR cap texels uncovered at the outer corner,
     * interior opaque, highlight fading with y, left/right mirror symmetry. */
    assert(NV43_GLASS_TEX_SIDE == 64 && NV43_GLASS_TEX_PITCH == 256);
    assert((nv43_glass_atlas_pixel(0, 0) >> 24) == 0U);
    assert((nv43_glass_atlas_pixel(63, 0) >> 24) == 0U);
    assert((nv43_glass_atlas_pixel(0, 0) & 0x00FF0000U) == ((uint32_t)255U << 16));
    assert((nv43_glass_atlas_pixel(4, 4) >> 24) == 255U);
    assert((nv43_glass_atlas_pixel(16 + 16, 16) >> 24) == 255U);
    assert(((nv43_glass_atlas_pixel(16 + 16, 16) >> 16) & 0xFFU) == 255U);
    assert(((nv43_glass_atlas_pixel(16 + 16, 63) >> 16) & 0xFFU) < 16U);
    for (int y = 0; y < NV43_GLASS_CAP; ++y) {
        for (int x = 0; x < NV43_GLASS_CAP; ++x) {
            uint32_t a = nv43_glass_atlas_pixel(x, y);
            uint32_t b = nv43_glass_atlas_pixel(63 - x, y);
            assert(a == b); /* TL cap mirrors the TR cap */
            /* corner rows share the top-strip highlight phase */
            assert(((a >> 16) & 0xFFU) ==
                   ((nv43_glass_atlas_pixel(20, 16 + y) >> 16) & 0xFFU));
        }
    }
    /* Coverage is symmetric around the 45 degree diagonal inside the cap
     * (the highlight channel only depends on y). */
    for (int y = 0; y < NV43_GLASS_CAP; ++y)
        for (int x = 0; x < NV43_GLASS_CAP; ++x)
            assert((nv43_glass_atlas_pixel(x, y) >> 24) ==
                   (nv43_glass_atlas_pixel(y, x) >> 24));
    /* v26A452e: Neko Crystal passes corner_radius 8, so the 8x8 cap block
     * must contain an 8 px quarter-disc (the old 5 px radius left the
     * Crystal windows looking almost square). */
    assert(NV43_GLASS_CORNER_R == 8);
    assert((nv43_glass_atlas_pixel(1, 1) >> 24) == 0U);   /* old 5px: 159 */
    assert((nv43_glass_atlas_pixel(0, 2) >> 24) == 0U);   /* old 5px: 79 */
    assert((nv43_glass_atlas_pixel(0, 7) >> 24) == 255U);
}

/* ------------------------------------------------------------------------- */
/* Phase 5/6: VRAM layout + surface heap                                      */
/* ------------------------------------------------------------------------- */
static void test_3d_layout_and_heap(void) {
    setup();
    assert(nv43_prepare_vram(&surface));
    g_nv43.pramin = pramin;
    g_nv43.grctx = grctx;
    g_nv43.user = (volatile uint8_t*)user;
    g_nv43.engine_ready = 1;
    g_nv43.mode_bpp = 32;
    g_nv43.surface_off = 0;
    g_nv43.surface_pitch = 512;
    g_nv43.surface_format = NV43_SURF_XRGB8888;
    g_nv43.cursor_ready = 1;
    g_nv43.put = NV43_CMD_PAD;
    nv43_init_objects();

    surface.width = 128;
    surface.height = 64;
    surface.pitch = 512;
    surface.framebuffer_phys = g_bar1; /* LFB at VRAM offset 0 */

    /* Before configure: no layout, no surface can be created. */
    assert(nv43_3d_surf_create(8, 8, PDV_DWM_FMT_XRGB8888) == 0U);
    assert(g_nv43_3d.atlas_off == 0);

    /* A mode whose LFB is not at offset 0 must not enable the 3D backend. */
    surface.framebuffer_phys = g_bar1 + 0x1000U;
    nv43_3d_configure(&surface);
    assert(!g_nv43_3d.layout_ready && !g_nv43_3d.active && !g_nv43_3d.faulted);
    assert(nv43_3d_get_caps() == 0U && nv43_3d_get_ops() != NULL);
    surface.framebuffer_phys = g_bar1;

    /* Non 32bpp / too small modes are declined without faulting. */
    surface.bpp = 16;
    nv43_3d_configure(&surface);
    assert(!g_nv43_3d.layout_ready && !g_nv43_3d.faulted);
    surface.bpp = 32;

    /* Pure layout check (no self-test): partition is 64B aligned in order. */
    uint32_t limit = g_nv43.work_off;
    assert(nv43_3d_layout(128, 64, 512, limit));
    assert(g_nv43_3d.front_off == 0U);
    assert(g_nv43_3d.back_off == 512U * 64U);
    assert(g_nv43_3d.blur_a_off == g_nv43_3d.back_off + 512U * 64U);
    assert(g_nv43_3d.blur_w == 64 && g_nv43_3d.blur_h == 32 &&
           g_nv43_3d.blur_pitch == 256);
    assert(g_nv43_3d.blur_bytes == (64U * 32U * 4U));
    assert(g_nv43_3d.blur_b_off == g_nv43_3d.blur_a_off + g_nv43_3d.blur_bytes);
    assert(g_nv43_3d.atlas_off == g_nv43_3d.blur_b_off + g_nv43_3d.blur_bytes);
    assert(g_nv43_3d.heap_start == g_nv43_3d.atlas_off + NV43_3D_ATLAS_BYTES);
    assert(g_nv43_3d.heap_end == limit);
    assert((g_nv43_3d.atlas_off & 255U) == 0U && (g_nv43_3d.heap_start & 63U) == 0U);
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].size == limit - g_nv43_3d.heap_start);

    /* Allocate / free / coalesce / reject out-of-range requests. */
    pdv_gpu_surf_t a = nv43_3d_surf_create(64, 32, PDV_DWM_FMT_ARGB8888);
    pdv_gpu_surf_t b = nv43_3d_surf_create(32, 32, PDV_DWM_FMT_XRGB8888);
    pdv_gpu_surf_t c = nv43_3d_surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
    assert(a && b && c && a != b && b != c);
    nv43_3d_surf_t* se = &g_nv43_3d.surf[a - 1U];
    assert(se->off == g_nv43_3d.heap_start && se->pitch == 256 && se->size == 256U * 32U);
    assert((se->off & 63U) == 0U && se->off + se->size <= limit);
    assert(g_nv43_3d.surf[b - 1U].off == se->off + se->size);
    assert(g_nv43_3d.surf[c - 1U].off == g_nv43_3d.surf[b - 1U].off + 128U * 32U);
    assert(g_nv43_3d.block_count == 4); /* a, b, c allocated + 1 tail free block */
    /* Handle validation. */
    assert(nv43_3d_surf_create(0, 4, PDV_DWM_FMT_XRGB8888) == 0U);
    assert(nv43_3d_surf_create(4, 0, PDV_DWM_FMT_XRGB8888) == 0U);
    assert(nv43_3d_surf_create(4, 4, 7U) == 0U);
    assert(nv43_3d_surf_create(99999, 4, PDV_DWM_FMT_XRGB8888) == 0U);
    assert(nv43_3d_surf_create(8192, 8192, PDV_DWM_FMT_XRGB8888) == 0U); /* > 64 MiB */
    /* Free middle then neighbours: handle reuse + coalescing. */
    uint32_t b_off = g_nv43_3d.surf[b - 1U].off;
    assert(nv43_3d_surf_upload_rect(c, -1, 0, vram, 16 * 4, 4, 4) == 0);
    assert(nv43_3d_surf_upload_rect(c, 0, 0, vram, 16 * 4, 17, 1) == 0);
    assert(nv43_3d_surf_upload_rect(c, 0, 0, vram, 16 * 4, 4, 4) == 1);
    nv43_3d_surf_destroy(b);
    assert(g_nv43_3d.surf[b - 1U].used == 0);
    /* Allocate a block that must reuse b's freed hole. */
    pdv_gpu_surf_t d = nv43_3d_surf_create(32, 32, PDV_DWM_FMT_XRGB8888);
    assert(d == b && g_nv43_3d.surf[d - 1U].off == b_off);
    /* Free everything in an order that exercises both merge directions. */
    nv43_3d_surf_destroy(a);
    nv43_3d_surf_destroy(c);
    assert(g_nv43_3d.block_count >= 2);
    nv43_3d_surf_destroy(d);
    assert(g_nv43_3d.block_count == 1);
    assert(g_nv43_3d.block[0].off == g_nv43_3d.heap_start);
    assert(g_nv43_3d.block[0].size == limit - g_nv43_3d.heap_start);
    assert(g_nv43_3d.block[0].used == 0);

    /* All 64 handles, then the 65th must fail; out-of-range handle ignored. */
    pdv_gpu_surf_t h[64];
    for (int i = 0; i < 64; ++i) {
        h[i] = nv43_3d_surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
        assert(h[i] == (pdv_gpu_surf_t)(i + 1));
    }
    assert(nv43_3d_surf_create(16, 16, PDV_DWM_FMT_ARGB8888) == 0U);
    nv43_3d_surf_destroy(0U);
    nv43_3d_surf_destroy(65U);
    assert(g_nv43_3d.surf[0].used == 1);
    for (int i = 0; i < 64; ++i) nv43_3d_surf_destroy(h[i]);
    assert(g_nv43_3d.block_count == 1);

    /* The block list always stays contiguous inside [heap_start, limit). */
    assert(g_nv43_3d.block[0].off + g_nv43_3d.block[0].size == limit);

    /* Mode change drops every handle and rebuilds the pool. */
    pdv_gpu_surf_t keep = nv43_3d_surf_create(32, 32, PDV_DWM_FMT_ARGB8888);
    assert(keep != 0U);
    assert(nv43_3d_layout(160, 80, 640, limit));
    for (int i = 0; i < NV43_3D_SURF_MAX; ++i) assert(g_nv43_3d.surf[i].used == 0);
    assert(g_nv43_3d.mode_w == 160 && g_nv43_3d.mode_h == 80);
    assert(g_nv43_3d.blur_w == 80 && g_nv43_3d.blur_h == 40 &&
           g_nv43_3d.blur_pitch == 320);
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].used == 0);
}

/* ------------------------------------------------------------------------- */
/* NV40_3D registration, command stream, self-test, present                   */
/* ------------------------------------------------------------------------- */
static void setup_3d(int with_gpu) {
    setup();
    emu.enabled = with_gpu;
    surface = (pdv_fb_surface_t){
        .framebuffer_phys = g_bar1, .width = 128, .height = 64, .pitch = 512, .bpp = 32,
        .red_mask_size = 8, .red_mask_shift = 16, .green_mask_size = 8,
        .green_mask_shift = 8, .blue_mask_size = 8, .blue_mask_shift = 0,
    };
    g_cur_w = 128;
    g_cur_h = 64;
    g_cur_pitch = 512;
    assert(nv43_prepare_vram(&surface));
    g_nv43.pramin = pramin;
    g_nv43.grctx = grctx;
    g_nv43.user = (volatile uint8_t*)user;
    g_nv43.engine_ready = 1;
    g_nv43.mode_bpp = 32;
    g_nv43.surface_off = 0;
    g_nv43.surface_pitch = 512;
    g_nv43.surface_format = NV43_SURF_XRGB8888;
    g_nv43.cursor_ready = 1;
    for (unsigned int i = 0; i < NV43_CMD_PAD; ++i) g_nv43.ring[i] = 0;
    g_nv43.put = NV43_CMD_PAD;
    nv43_init_objects();
}

static void test_3d_object_and_selftest(void) {
    setup_3d(1);
    g_nv43_3d.flags = 0;
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active && g_nv43_3d.selftest_done && g_nv43_3d.blur_ready &&
           !g_nv43_3d.faulted);
    assert(strstr(log_buf, "[NV43] 3D DWM self-test PASS (solid/tex/blur/crystal_glass)") != NULL);
    /* The NV40 3D object has no scissor-enable bit and no grctx defaults:
     * every render target must program SCISSOR_HORIZ/VERT to its full
     * rectangle, otherwise the zero-initialised scissor clips every pixel. */
    assert(emu.scissor_x == 0U && emu.scissor_y == 0U &&
           emu.scissor_w == NV43_3D_SELF_SIZE && emu.scissor_h == NV43_3D_SELF_SIZE);
    assert(strstr(g_status, "3D DWM") != NULL);
    assert(nv43_3d_get_ops() != NULL);
    /* The DDK display driver exposes the DWM ops through get_dwm_ops(). */
    assert(g_nvg7x_drv.get_dwm_ops == nvidia_g7x_get_dwm_ops);
    assert(g_nvg7x_drv.get_dwm_ops() == nv43_3d_get_ops());
    g_nv43.eligible = 0;
    assert(nv43_3d_get_ops() == NULL); /* G7x / Pascal have no NV40_3D path */
    g_nv43.eligible = 1;
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    /* Only after the full self-test (including blur + crystal glass) passes
     * are all three DWM capabilities advertised. */
    assert(ops->get_caps() == (PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_BLUR |
                               PDV_GFX_CAP_DWM_PAGEFLIP));
    assert(ops->has_faulted() == 0);
    assert(ops->surf_create && ops->surf_destroy && ops->surf_upload_rect &&
           ops->frame_begin && ops->draw_quad_solid && ops->draw_quad_tex &&
           ops->draw_crystal_glass && ops->frame_present);

    /* NV40_3D object + 3D DMA object registration: RAMHT entries + PRAMIN. */
    uint32_t h = NV43_HANDLE_3D;
    uint32_t hash = (h ^ (h >> 9) ^ (h >> 18) ^ (h >> 27)) & 0x1FFU;
    assert(pramin[hash * 2U] == NV43_HANDLE_3D);
    assert(pramin[hash * 2U + 1U] == (0x00100000U | NV43_3D_INST));
    uint32_t dh = NV43_HANDLE_3D_DMA;
    uint32_t dhash = (dh ^ (dh >> 9) ^ (dh >> 18) ^ (dh >> 27)) & 0x1FFU;
    assert(dhash != hash);
    assert(pramin[dhash * 2U] == NV43_HANDLE_3D_DMA);
    assert(pramin[dhash * 2U + 1U] == NV43_3D_DMA_INST);
    uint32_t dbase = (NV43_3D_DMA_INST - 0x1000U) * 4U;
    assert(pramin[dbase + 0U] == NV43_3D_DMA_CLASS_RW);
    assert(pramin[dbase + 2U] == 2U);
    assert(pramin[dbase + 3U] == 2U);
    /* nv04_dmaobj_bind repeats the frame/flags word in dwords 2 and 3. */
    uint32_t vdbase = (NV43_DMA_VRAM_INST - 0x1000U) * 4U;
    assert(pramin[vdbase + 2U] == 2U && pramin[vdbase + 3U] == 2U);
    uint32_t rdbase = (NV43_DMA_RING_INST - 0x1000U) * 4U;
    assert(pramin[rdbase + 2U] == pramin[rdbase + 3U]);
    uint32_t base = (NV43_3D_INST - 0x1000U) * 4U;
    assert(pramin[base + 0U] == 0x00004097U);
    assert(pramin[base + 1U] == 0U);
    assert(pramin[base + 2U] == 0U);
    assert(pramin[base + 3U] == 0U);
    assert(pramin[base + 4U] == 0U && pramin[base + 5U] == 0U);
    /* The 2D objects must be untouched by the 3D registration. */
    uint32_t h2d = NV43_HANDLE_SURF;
    uint32_t hash2d = (h2d ^ (h2d >> 9) ^ (h2d >> 18) ^ (h2d >> 27)) & 0x1FFU;
    assert(pramin[hash2d * 2U] == NV43_HANDLE_SURF);

    /* Command stream: object bound on subchannel 7, normal DMA slots resolved
     * from NV43_HANDLE_3D_DMA -> NV43_3D_DMA_INST (class 0x003D).  DMA_FENCE
     * must resolve handle 0 to the registered NV01_NULL_CLASS object: PGRAPH
     * rejects the generic DMA object there (it wants a 4KiB-aligned fence
     * notifier), while a method argument of 0 without a RAMHT handle-0 entry
     * raises PFIFO CACHE_ERROR(NO_HASH). */
    uint32_t null_slot = emu_ramht_slot(0U);
    assert(pramin[null_slot * 2U] == 0U);
    assert(pramin[null_slot * 2U + 1U] == (0x00100000U | NV43_3D_NULL_INST));
    uint32_t null_base = (NV43_3D_NULL_INST - 0x1000U) * 4U;
    assert(pramin[null_base] == NV43_3D_NULL_CLASS_W0);
    assert(pramin[null_base + 1U] == NV43_3D_NULL_LIMIT);
    assert(emu.obj_bound && emu.obj_binds >= 1);
    assert(emu.dma_notify == NV43_3D_DMA_INST);
    assert(emu.dma_tex0 == NV43_3D_DMA_INST);
    assert(emu.dma_tex1 == NV43_3D_DMA_INST);
    assert(emu.dma_col0 == NV43_3D_DMA_INST);
    assert(emu.dma_col1 == NV43_3D_DMA_INST);
    assert(emu.dma_unk190 == NV43_3D_NULL_INST);
    assert(emu.dma_col2 == NV43_3D_DMA_INST);
    assert(emu.dma_col3 == NV43_3D_DMA_INST);
    assert(emu.dma_zeta == NV43_3D_DMA_INST);
    assert(emu.dma_vtx0 == NV43_3D_DMA_INST);
    assert(emu.dma_vtx1 == NV43_3D_DMA_INST);
    assert(emu.dma_fence == NV43_3D_NULL_INST);
    assert(emu.dma_query == 0U);
    assert(emu.dma_unk1ac == NV43_3D_NULL_INST);
    assert(emu.dma_unk1b0 == NV43_3D_NULL_INST);
    /* All four MRT surface pitches must be valid (>= 64B, 64B aligned) to avoid
     * PGRAPH INVALID_STATE / DMA_WIDTH_B on real NV43 hardware without grctx. */
    assert(emu.color1_pitch >= 64U && (emu.color1_pitch & 63U) == 0U);
    assert(emu.color2_pitch >= 64U && (emu.color2_pitch & 63U) == 0U);
    assert(emu.color3_pitch >= 64U && (emu.color3_pitch & 63U) == 0U);
    assert(emu.multisample_ctl == 0xFFFF0000U);
    assert(emu.transform_timeout == 0x0020FFFFU);
    assert(emu.engine == NV43_3D_ENGINE_PASSTHRU);
    assert(emu.render_enable == NV43_3D_RENDER_ENABLE_ALWAYS);
    assert(emu.depth_control == NV43_3D_DEPTH_CTL_CLAMP);
    assert(emu.fp_reg_control == 0x00000004U);
    assert(emu.attrib_color == 0x06144321U);
    assert(emu.attrib_tex_coord == 0xEDCBA987U);
    assert(emu.attrib_tex_coord_ex == 0x0000006FU);
    assert(emu.const_read_limits == 0x01D300D4U);
    assert(emu.mipmap_rounding == NV43_3D_MIPMAP_ROUNDING_DOWN);
    assert(emu.vp_scale_w == 0x3F800000U);
    assert(emu.vtx_inv_1710 >= emu.draws && emu.r1718_flushes >= emu.draws * 3U);
    assert(emu.tex_cache_flushes >= 2U);
    /* NV40 TEX_FORMAT/TEX_SWIZZLE must not carry NV30-only high bits. */
    assert((emu.tex_fmt[0] & 0xFFF00000U) == 0U);
    assert((emu.tex_swz[0] & 0xFFFF0000U) == 0U);
    /* Bit 15 is required for every NV40 texture unit; the self-test binds a
     * one-level linear RECT A8R8G8B8 texture, i.e. Mesa's 0x0001E529. */
    assert(emu.tex_fmt[0] == 0x0001E529U);
    assert(emu.tex_fmt[1] == 0x0001E529U);
    /* TEX_FILTER bit 13 is required; the self-test ends with linear filters
     * on both texture units (Mesa's MIN_LINEAR | MAG_LINEAR | 0x2000). */
    assert(emu.tex_filter[0] == 0x02022000U);
    assert(emu.tex_filter[1] == 0x02022000U);
    /* Pass-through vertex program: 8 attributes -> HPOS/COL0/COL1/TEX0..TEX4 */
    assert(emu.vp_words[0][0] == 0x401F9C6CU);
    assert(emu.vp_words[0][3] == (0x6041FF80U | (0U << 2)));   /* o0  HPOS   a0 */
    assert(emu.vp_words[1][3] == (0x6041FF80U | (1U << 2)));   /* o1  COL0   a1 */
    assert(emu.vp_words[2][3] == (0x6041FF80U | (2U << 2)));   /* o2  COL1   a2 */
    assert(emu.vp_words[3][3] == (0x6041FF80U | (7U << 2)));   /* o7  TEX0   a3 */
    assert(emu.vp_words[4][3] == (0x6041FF80U | (8U << 2)));   /* o8  TEX1   a4 */
    assert(emu.vp_words[5][3] == (0x6041FF80U | (9U << 2)));   /* o9  TEX2   a5 */
    assert(emu.vp_words[6][3] == (0x6041FF80U | (10U << 2)));  /* o10 TEX3   a6 */
    assert(emu.vp_words[7][3] == (0x6041FF80U | (11U << 2) | 1U)); /* o11 TEX4 */
    assert(emu.vp_attrib_en == 0xFFU);
    assert(emu.vp_result_en == NV43_3D_VP_RESULT_ALL);
    assert(emu.vp_result_en == 0x0007C003U);
    assert(emu.vp_start == 0U && emu.vp_upload_id == 0U);
    assert(NV43_3D_VTXFMT_F32X4 == 0x8042U);
    for (int i = 0; i < 8; ++i) assert(emu.vtxfmt[i] == NV43_3D_VTXFMT_F32X4);
    for (int i = 8; i < 16; ++i) assert(emu.vtxfmt[i] == NV43_3D_VTXFMT_V32_FLOAT);
    /* The self-test really issued solid, textured, blur and crystal passes:
     * stage 1: 1 solid + 1 tex; stage 2a/2b/2c: 1 solid (2a) + 3x(1 tex +
     * 2 blur + 1 glass); stage 2d: 1 solid + 1 tex + 2 blur + 4 glass. */
    assert(emu.solid_draws == 3 && emu.tex_draws == 5);
    assert(emu.blur_draws == 8 && emu.glass_draws == 7);
    /* The self-test RT was ARGB8888 + linear and reported no faults. */
    assert((emu.rt_fmt & 0x1FU) == NV43_3D_RT_FMT_COLOR_A8R8G8B8);
    assert(emu.rt_fmt & NV43_3D_RT_FMT_TYPE_LINEAR);
    assert(nv43_3d_get_caps() & PDV_GFX_CAP_DWM_BLUR);
    /* Microcode + crystal atlas landed in the VRAM atlas pool. */
    const uint32_t* fp_blur = (const uint32_t*)(vram + g_nv43_3d.atlas_off + NV43_3D_AT_FP_BLUR);
    for (uint32_t i = 0; i < NV43_FP_BLUR_DWORDS; ++i)
        assert(fp_blur[i] == nv43_fp_blur_separable[i]);
    const uint32_t* fp_glass = (const uint32_t*)(vram + g_nv43_3d.atlas_off + NV43_3D_AT_FP_GLASS);
    for (uint32_t i = 0; i < NV43_FP_GLASS_DWORDS; ++i)
        assert(fp_glass[i] == nv43_fp_crystal_glass[i]);
    const uint32_t* atlas = (const uint32_t*)(vram + g_nv43_3d.atlas_off + NV43_3D_AT_GLASS_TEX);
    for (int y = 0; y < NV43_GLASS_TEX_SIDE; ++y)
        for (int x = 0; x < NV43_GLASS_TEX_SIDE; ++x)
            assert(atlas[y * NV43_GLASS_TEX_SIDE + x] == nv43_glass_atlas_pixel(x, y));

    /* No surfaces leaked by the self-test: heap is one free block again. */
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].used == 0);
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
}

static void test_3d_compose_and_present(void) {
    setup_3d(1);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active);
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    uint32_t back = g_nv43_3d.back_off;
    assert(back == 512U * 64U);

    /* Window surface + upload + textured draw + glass + present. */
    pdv_gpu_surf_t win = ops->surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
    assert(win != 0U);
    uint32_t src[16 * 4];
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 16; ++x)
            src[y * 16 + x] = 0xFF000000U | ((uint32_t)(x * 16) << 16) |
                              ((uint32_t)(y * 48) << 8) | 0x40U;
    assert(ops->surf_upload_rect(win, 0, 0, src, 16 * 4, 16, 4) == 1);
    assert(ops->surf_upload_rect(win, 30, 0, src, 16 * 4, 4, 4) == 0); /* OOB */

    assert(ops->frame_begin() == 1);
    assert(ops->frame_begin() == 0); /* a frame is already open */
    ops->draw_quad_solid(0, 0, 128, 64, 0xFF102030U);
    ops->draw_quad_tex(win, 0, 0, 16, 4, 4, 4, 16, 4, 0xFFFFFFFFU, PDV_DWM_FLAG_BILINEAR);
    ops->draw_quad_solid(100, 0, 20, 10, 0x80112233U); /* half transparent -> blend */
    ops->draw_crystal_glass(40, 20, 32, 16, 5, 0x66F4EEF8U, 6, 0x80);
    (void)ops->draw_quad_tex(0U, 0, 0, 1, 1, 0, 0, 1, 1, 0xFFFFFFFFU, 0); /* invalid h: ignore */
    unsigned int pending_draws = emu.draws;
    assert(pending_draws >= 12);
    assert(ops->frame_present(0) == 1);
    assert(regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] == back);
    assert(g_nv43_3d.front_off == back && g_nv43_3d.back_off == 0U);
    assert(emu.blend_draws >= 2);
    /* Verify composed pixels in the presented buffer (format X8R8G8B8). */
    const uint32_t* fb = (const uint32_t*)(vram + back);
    assert((fb[0] & 0x00FFFFFFU) == 0x00102030U);
    /* Textured quad at (4,4): source pixel (x,y) maps to texel (x,y). */
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 16; ++x) {
            uint32_t got = fb[(4 + y) * 128 + (4 + x)] & 0x00FFFFFFU;
            uint32_t want = src[y * 16 + x] & 0x00FFFFFFU;
            assert(got == want);
        }
    }
    /* Nothing was drawn outside the combined quad area. */
    assert((fb[63 * 128 + 127] & 0x00FFFFFFU) == 0x00102030U);

    /* Second frame renders into the other buffer and flips back to offset 0
     * using wait_vblank=1: verify NV_CRTC_CONFIG has MMIO_START set and
     * HSYNC_START cleared, and NV_CRTC_START_REG is written *before* clearing
     * PCRTC_INTR_0 to await the hardware VBlank latch edge. */
    regs[(NV_PCRTC_BASE + NV_CRTC_CONFIG_REG) / 4U] = NV_CRTC_CONFIG_HSYNC_START;
    vblank_clears = 0U;
    vblank_armed = 0;
    assert(ops->frame_begin() == 1);
    assert(g_nv43_3d.rt_off == 0U);
    ops->draw_quad_solid(0, 0, 8, 8, 0xFF00FF00U);
    assert(ops->frame_present(1) == 1);
    assert((regs[(NV_PCRTC_BASE + NV_CRTC_CONFIG_REG) / 4U] &
            (NV_CRTC_CONFIG_MMIO_START | NV_CRTC_CONFIG_HSYNC_START)) ==
           NV_CRTC_CONFIG_MMIO_START);
    assert(vblank_clears >= 1U);
    assert(last_start_at_vblank_clear == 0U);
    assert(regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] == 0U);
    assert(((const uint32_t*)vram)[0] == 0xFF00FF00U);
    assert(g_nv43_3d.front_off == 0U && g_nv43_3d.back_off == back);

    /* Clipping: a quad starting off-screen is clipped proportionally. */
    uint32_t clip_buf = g_nv43_3d.back_off;
    uint32_t stale = ((const uint32_t*)(vram + clip_buf))[2 * 128 + 0];
    assert(stale == 0xFF102030U); /* still holds the first frame's solid fill */
    assert(ops->frame_begin() == 1);
    ops->draw_quad_tex(win, 0, 0, 16, 4, -8, -2, 16, 4, 0xFFFFFFFFU, 0);
    assert(ops->frame_present(0) == 1);
    assert(g_nv43_3d.front_off == clip_buf);
    const uint32_t* fb2 = (const uint32_t*)(vram + g_nv43_3d.front_off);
    /* dest (-8,-2,16,4) clips to (0,0,8,2) and source (0,0,16,4) clips to
     * (8,2,8,2): pixel (0,0) samples texel (8,2), pixel (7,1) texel (15,3). */
    assert(fb2[0] == (0xFF000000U | (128U << 16) | (96U << 8) | 0x40U));
    assert(fb2[1 * 128 + 7] == (0xFF000000U | (240U << 16) | (144U << 8) | 0x40U));
    assert(fb2[2 * 128 + 0] == stale); /* nothing drawn below the clipped height */

    /* Destroying the fixed Back RT handle while scanout is on the secondary
     * buffer (Tier 2 -> Tier 1 suspend) must restore CRTC start to offset 0. */
    pdv_gpu_surf_t back_rt = ops->surf_create(128, 64, PDV_DWM_FMT_XRGB8888);
    assert(back_rt != 0U && g_nv43_3d.front_off == clip_buf);
    ops->surf_destroy(back_rt);
    assert(regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] == 0U);
    assert(g_nv43_3d.front_off == 0U && g_nv43_3d.back_off == clip_buf);

    /* Draws are ignored when no frame is open; fault-free. */
    ops->draw_quad_solid(0, 0, 4, 4, 0xFF000000U);
    assert(!g_nv43_3d.faulted);
    ops->surf_destroy(win);
    assert(g_nv43_3d.surf[win - 1U].used == 0);
    /* Mode switch rebuilds the pool, clears stale handles, and keeps
     * PDV_GFX_CAP_DWM_BLUR active once the self-test has already passed. */
    pdv_gpu_surf_t keep = ops->surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
    assert(keep != 0U);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active && g_nv43_3d.blur_ready &&
           g_nv43_3d.surf[keep - 1U].used == 0);
    assert((ops->get_caps() & PDV_GFX_CAP_DWM_BLUR) != 0U);
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].used == 0);
}

/* ------------------------------------------------------------------------- */
/* Phase 6: real-time 4-pass crystal glass pipeline                           */
/* ------------------------------------------------------------------------- */
/* WM GPU compositor convention: the first mode-sized surf_create aliases the
 * fixed Back RT (no heap block), the remaining layers come from the heap and
 * the handle tracks the page flip. */
static void test_3d_back_rt_handle(void) {
    setup_3d(1);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active);
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    uint32_t heap_size_before = g_nv43_3d.block[0].size;
    uint32_t heap_off_before = g_nv43_3d.block[0].off;

    pdv_gpu_surf_t back = ops->surf_create(128, 64, PDV_DWM_FMT_XRGB8888);
    assert(back != 0U);
    nv43_3d_surf_t* be = &g_nv43_3d.surf[back - 1U];
    assert(be->used && be->fixed == 1U);
    assert(be->off == g_nv43_3d.back_off && be->pitch == 512);
    assert(be->w == 128 && be->h == 64 && be->size == 512U * 64U);
    /* No heap block was consumed for the Back RT handle. */
    assert(g_nv43_3d.block_count == 1);
    assert(g_nv43_3d.block[0].size == heap_size_before &&
           g_nv43_3d.block[0].off == heap_off_before && g_nv43_3d.block[0].used == 0);

    /* The compositor's remaining full-screen layers come from the heap. */
    pdv_gpu_surf_t bg = ops->surf_create(128, 64, PDV_DWM_FMT_XRGB8888);
    pdv_gpu_surf_t icons = ops->surf_create(128, 64, PDV_DWM_FMT_XRGB8888);
    pdv_gpu_surf_t shadow = ops->surf_create(128, 64, PDV_DWM_FMT_ARGB8888);
    pdv_gpu_surf_t ui = ops->surf_create(128, 64, PDV_DWM_FMT_ARGB8888);
    assert(bg && icons && shadow && ui && bg != back && ui != back);
    assert(g_nv43_3d.surf[bg - 1U].fixed == 0U);
    assert(g_nv43_3d.surf[bg - 1U].off >= g_nv43_3d.heap_start);
    /* ... plus the documented 32 window surfaces. */
    pdv_gpu_surf_t wins[32];
    for (int i = 0; i < 32; ++i)
        wins[i] = ops->surf_create(32 + i, 24, PDV_DWM_FMT_XRGB8888);
    for (int i = 0; i < 32; ++i) assert(wins[i] != 0U && wins[i] != back);

    /* The Back RT handle follows the page flip and stays the render target. */
    uint32_t old_front = g_nv43_3d.front_off;
    assert(ops->frame_begin() == 1);
    assert(g_nv43_3d.rt_off == g_nv43_3d.back_off);
    assert(g_nv43_3d.surf[back - 1U].off == g_nv43_3d.back_off);
    ops->draw_quad_solid(0, 0, 16, 16, 0xFF112233U);
    ops->draw_quad_tex(bg, 0, 0, 128, 64, 0, 0, 128, 64, 0xFFFFFFFFU, 0);
    assert(ops->frame_present(0) == 1);
    assert(g_nv43_3d.back_off == old_front);
    assert(g_nv43_3d.surf[back - 1U].off == old_front);
    assert(ops->frame_begin() == 1);
    assert(g_nv43_3d.rt_off == g_nv43_3d.back_off);
    assert(ops->frame_present(0) == 1);

    /* Teardown order: windows, layers, then the Back RT handle last. */
    for (int i = 0; i < 32; ++i) ops->surf_destroy(wins[i]);
    ops->surf_destroy(bg);
    ops->surf_destroy(icons);
    ops->surf_destroy(shadow);
    ops->surf_destroy(ui);
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].used == 0);
    assert(g_nv43_3d.block[0].size == heap_size_before);
    ops->surf_destroy(back);
    assert(g_nv43_3d.surf[back - 1U].used == 0);
    assert(g_nv43_3d.back_handle_issued == 0);
    /* After release the fixed handle is issued again without touching the heap. */
    pdv_gpu_surf_t back2 = ops->surf_create(128, 64, PDV_DWM_FMT_XRGB8888);
    assert(back2 != 0U && g_nv43_3d.surf[back2 - 1U].fixed == 1U);
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].used == 0);

    /* A mode change drops the Back RT handle as well. */
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.back_handle_issued == 0 && g_nv43_3d.surf[back2 - 1U].used == 0);
}

/* ------------------------------------------------------------------------- */
/* Phase 6: real-time 4-pass crystal glass pipeline                           */
/* ------------------------------------------------------------------------- */
static void test_3d_glass_pipeline(void) {
    setup_3d(1);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active && g_nv43_3d.blur_ready);
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    assert(ops->get_caps() == (PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_BLUR |
                               PDV_GFX_CAP_DWM_PAGEFLIP));

    /* ---- Rect / top-bar mode (corner_radius == 0): 4 passes, 1 composite ---- */
    assert(ops->frame_begin() == 1);
    assert(ops->frame_begin() == 0);
    ops->draw_quad_solid(0, 0, 128, 64, 0xFF203040U);
    emu.rt_hist_n = 0;
    unsigned int blur0 = emu.blur_draws, glass0 = emu.glass_draws, tex0 = emu.tex_draws;
    ops->draw_crystal_glass(8, 8, 48, 32, 0, 0xFF808080U, 6, 0);
    /* down-sample (tex) + H blur + V blur + 1 crystal_glass composite */
    assert(emu.tex_draws == tex0 + 1);
    assert(emu.blur_draws == blur0 + 2);
    assert(emu.glass_draws == glass0 + 1);
    /* RT switching sequence: ping-pong A -> B -> A -> back to the Back RT. */
    assert(emu.rt_hist_n == 4);
    assert(emu.rt_hist_off[0] == g_nv43_3d.blur_a_off);
    assert(emu.rt_hist_w[0] == g_nv43_3d.blur_w && emu.rt_hist_h[0] == g_nv43_3d.blur_h);
    assert(emu.rt_hist_off[1] == g_nv43_3d.blur_b_off);
    assert(emu.rt_hist_w[1] == g_nv43_3d.blur_w && emu.rt_hist_h[1] == g_nv43_3d.blur_h);
    assert(emu.rt_hist_off[2] == g_nv43_3d.blur_a_off);
    assert(emu.rt_hist_off[3] == g_nv43_3d.back_off);
    assert(emu.rt_hist_w[3] == 128 && emu.rt_hist_h[3] == 64);
    assert(g_nv43_3d.rt_off == g_nv43_3d.back_off); /* target restored */
    /* Ordinary draws continue on the Back RT right after the glass pass. */
    ops->draw_quad_solid(120, 60, 8, 4, 0xFF00FF00U);
    assert(ops->frame_present(0) == 1);
    const uint32_t* fb = (const uint32_t*)(vram + g_nv43_3d.front_off);
    assert(fb[60 * 128 + 120] == 0xFF00FF00U);
    /* Opaque tint (tint_a = 1.0, no highlight) fills the panel. */
    assert(nv43_3d_argb_near(fb[(8 + 16) * 128 + (8 + 24)], 0xFF808080U, 1));
    /* Outside the panel the background survived. */
    assert(fb[0] == 0xFF203040U);
    assert(fb[8 * 128 + 56] == 0xFF203040U); /* one pixel right of the panel */
    assert(fb[40 * 128 + 32] == 0xFF203040U); /* one pixel below the panel */
    /* Highlight band: tint_a = 0 with hl_a = 1.0 saturates the top row of the
     * panel while the bottom row fades back towards the blurred background. */
    assert(ops->frame_begin() == 1);
    ops->draw_quad_solid(0, 0, 128, 64, 0xFF203040U);
    ops->draw_crystal_glass(8, 8, 48, 32, 0, 0x00000000U, 6, 255);
    assert(ops->frame_present(0) == 1);
    fb = (const uint32_t*)(vram + g_nv43_3d.front_off);
    {
        uint32_t top = fb[8 * 128 + 32];
        uint32_t bot = fb[39 * 128 + 32];
        assert(((top >> 16) & 0xFFU) >= 254U && ((top >> 8) & 0xFFU) >= 254U &&
               (top & 0xFFU) >= 254U);
        assert(((bot >> 16) & 0xFFU) < 120U);
        assert(((top >> 16) & 0xFFU) > ((bot >> 16) & 0xFFU));
    }

    /* ---- Rounded mode (corner_radius > 0): 4 composite quads ---- */
    assert(ops->frame_begin() == 1);
    ops->draw_quad_solid(0, 0, 128, 64, 0xFF203040U);
    emu.rt_hist_n = 0;
    unsigned int gb = emu.glass_draws;
    ops->draw_crystal_glass(8, 8, 48, 32, 5, 0xFF0000FFU, 6, 0);
    assert(emu.glass_draws == gb + 4); /* TL cap, TR cap, top strip, body */
    assert(emu.rt_hist_n == 4);        /* only the pipeline switches RTs */
    assert(ops->frame_present(0) == 1);
    fb = (const uint32_t*)(vram + g_nv43_3d.front_off);
    assert(fb[8 * 128 + 8] == 0xFF203040U);    /* TL corner uncovered */
    assert(fb[8 * 128 + 55] == 0xFF203040U);   /* TR corner uncovered */
    assert(nv43_3d_argb_near(fb[10 * 128 + 30], 0xFF0000FFU, 1)); /* top strip */
    assert(nv43_3d_argb_near(fb[30 * 128 + 30], 0xFF0000FFU, 1)); /* body */
    assert(nv43_3d_argb_near(fb[38 * 128 + 8], 0xFF0000FFU, 1));  /* square BL */
    assert(nv43_3d_argb_near(fb[38 * 128 + 55], 0xFF0000FFU, 1)); /* square BR */
    /* Panel edges: one pixel outside stays background. */
    assert(fb[7 * 128 + 32] == 0xFF203040U && fb[40 * 128 + 32] == 0xFF203040U);

    /* ---- Clipped panels stay safe (partially and fully off-screen) ---- */
    assert(ops->frame_begin() == 1);
    ops->draw_quad_solid(0, 0, 128, 64, 0xFF203040U);
    emu.rt_hist_n = 0;
    ops->draw_crystal_glass(-10, -6, 30, 20, 5, 0xFF00FF00U, 6, 0);
    assert(emu.rt_hist_n == 4);
    ops->draw_crystal_glass(200, 200, 10, 10, 5, 0xFF00FF00U, 6, 0); /* fully clipped */
    assert(emu.rt_hist_n == 4); /* no passes emitted at all */
    assert(ops->frame_present(0) == 1);
    fb = (const uint32_t*)(vram + g_nv43_3d.front_off);
    assert(nv43_3d_argb_near(fb[0], 0xFF00FF00U, 1)); /* visible part tinted */
    assert(fb[20 * 128 + 0] == 0xFF203040U);           /* below the clipped panel */

    /* ---- Blur radius scales the tap offsets, not the weights ---- */
    assert(ops->frame_begin() == 1);
    ops->draw_quad_solid(0, 0, 128, 64, 0xFF203040U);
    emu.rt_hist_n = 0;
    ops->draw_crystal_glass(8, 8, 48, 32, 0, 0x00000000U, 0, 0);
    assert(emu.rt_hist_n == 4);
    assert(ops->frame_present(0) == 1);
    assert(!g_nv43_3d.faulted);
}

/* Self-test failure path: the GPU does not render (no emulator), so the CPU
 * readback mismatches and the 3D backend must fault while 2D stays alive. */
static void test_3d_selftest_failure(void) {
    setup_3d(0);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.faulted);
    assert(!g_nv43_3d.active && !g_nv43_3d.selftest_done && !g_nv43_3d.blur_ready);
    assert(nv43_3d_get_caps() == 0U);
    assert(nv43_3d_get_ops()->has_faulted() == 1);
    assert(nv43_3d_get_ops()->frame_begin() == 0);
    assert(nv43_3d_surf_create(8, 8, PDV_DWM_FMT_ARGB8888) == 0U);
    assert(strstr(log_buf, "3D DWM self-test FAIL") != NULL);
    assert(strstr(log_buf, "[NV43] 3D DWM self-test PASS") == NULL);
    /* 2D engine, scanout and cursor are untouched. */
    assert(!g_nv43.faulted && g_nv43.engine_ready && nvidia_g7x_is_2d_active());
    assert(nvidia_g7x_has_hw_cursor());
    /* A later modeset must not retry the faulted 3D engine. */
    unsigned int before = emu.obj_binds;
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.faulted && emu.obj_binds == before);
}

/* Phase 6 fault injection: a broken separable blur pass must be caught by
 * stage 2 of the self-test, which gates PDV_GFX_CAP_DWM_BLUR. */
static void test_3d_selftest_blur_failure(void) {
    setup_3d(1);
    emu.corrupt_blur = 1;
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.faulted);
    assert(!g_nv43_3d.active && !g_nv43_3d.blur_ready && !g_nv43_3d.selftest_done);
    assert(nv43_3d_get_caps() == 0U);
    assert(nv43_3d_get_ops()->has_faulted() == 1);
    assert(strstr(log_buf, "FAIL(blur)") != NULL);
    assert(strstr(log_buf, "3D DWM self-test PASS") == NULL);
    assert(strstr(log_buf, "3D DWM disabled") != NULL);
    /* Stage 1 (solid + texture) passed before the blur stage failed, so the
     * blur stage is genuinely what gates the BLUR capability. */
    assert(strstr(log_buf, "FAIL(stage1)") == NULL);
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
    assert(nvidia_g7x_has_hw_cursor());
    assert(regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] == 0U);
}

/* Fault injection: a PGRAPH/FIFO stall during frame_present must clear the
 * DWM capabilities (all three), restore the scanout to Front FB 0x00000000
 * and leave the 2D fill path fully operational. */
static void test_3d_timeout_fault_isolation(void) {
    setup_3d(1);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active && !g_nv43_3d.faulted);
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    assert(ops->get_caps() == (PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_BLUR |
                               PDV_GFX_CAP_DWM_PAGEFLIP));
    assert(ops->frame_begin() == 1);
    ops->draw_quad_solid(0, 0, 16, 16, 0xFF223344U);
    ops->draw_crystal_glass(20, 20, 24, 16, 5, 0x66F4EEF8U, 6, 0x80);
    assert(ops->frame_present(0) == 1);
    uint32_t presented = regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U];
    assert(presented == g_nv43_3d.front_off && presented != 0U);

    /* Inject a stalled engine: cache never drains -> idle timeout. */
    assert(ops->frame_begin() == 1);
    ops->draw_quad_solid(0, 0, 16, 16, 0xFF445566U);
    regs[NV43_PFIFO_CACHE_STATUS / 4U] = 0U;
    assert(ops->frame_present(1) == 0);
    assert(ops->has_faulted() == 1);
    assert(ops->get_caps() == 0U);
    assert(!g_nv43_3d.active && !g_nv43_3d.layout_ready && !g_nv43_3d.blur_ready);
    /* Scanout restored to the DWM Front FB at VRAM offset 0x00000000. */
    assert(regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] == 0U);
    assert(ops->frame_begin() == 0);
    assert(ops->surf_create(8, 8, PDV_DWM_FMT_ARGB8888) == 0U);
    assert(strstr(log_buf, "3D DWM disabled") != NULL);
    assert(strstr(g_status, "3D DWM fault") != NULL);
    /* 2D is still alive: the engine never faulted and cursor keeps working. */
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
    /* Recovery re-initialized the NV43 PGRAPH ctxprog + 3D defaults cleanly. */
    assert(g_nv43.grctx_loaded == 1);
    assert(ctxprog_len > 80U && ctxprog_len < NV43_CP_MAX_INSNS);
    assert(ctxprog_buf[ctxprog_len - 1U] == NV43_CP_END);
    {
        /* Every branch target must be resolved, and both non-MMIO 3D load
         * opcodes (0x800001 state3d_3 and 0x800041 NV40 VS state) present. */
        int saw_state3d_3 = 0, saw_vs_load = 0;
        for (unsigned int i = 0; i < ctxprog_len; ++i) {
            assert((ctxprog_buf[i] & 0xFF000000U) != 0xFF000000U);
            if (ctxprog_buf[i] == NV43_CP_LOAD_STATE3D_3) saw_state3d_3 = 1;
            if (ctxprog_buf[i] == NV43_CP_LOAD_NV40_VS) saw_vs_load = 1;
        }
        assert(saw_state3d_3 && saw_vs_load);
    }
    assert(grctx[0] == NV43_GRCTX_INST);
    assert(regs[0x40008CU / 4U] == 0xE0DE8055U);
    assert(regs[0x40032CU / 4U] == (0x01000000U | NV43_GRCTX_INST));
    assert(regs[0x400784U / 4U] == (0x01000000U | NV43_GRCTX_INST));
    assert(regs[0x0032E0U / 4U] == NV43_GRCTX_INST);
    assert(regs[0x402404U / 4U] == 0x00000021U);
    assert(regs[0x402800U / 4U] == 0x00000001U);
    assert(regs[0x402C00U / 4U] == 0x00888001U);
    assert(regs[0x403420U / 4U] == 0x00005555U && regs[0x403428U / 4U] == 0x00005555U);
    assert(regs[0x403440U / 4U] == 0x00001010U);
    assert(regs[0x403600U / 4U] == 0x00000001U && regs[0x403C18U / 4U] == 0x00000001U);
    assert(regs[0x401D40U / 4U] == 0x01012000U);
    regs[NV43_PFIFO_CACHE_STATUS / 4U] = NV43_PFIFO_CACHE_EMPTY;
    assert(nv43_wait_idle());
    unsigned int puts_before = nputs;
    nvidia_g7x_fill_rect(0, 0, 4, 4, 0x00123456U);
    assert(nputs > puts_before);
    assert(nv43_wait_idle());
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
    assert(nvidia_g7x_set_cursor(5, 6, 1));
    assert(regs[(NV_PRAMDAC_BASE + NV43_RAMDAC_CURSOR_POS) / 4U] == 0x00060005U);
    /* A second modeset after a fault keeps the 3D backend disabled. */
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.faulted && ops->get_caps() == 0U);
}

/* Interrupt-driven 3D fault (PGRAPH_INTR) must also isolate cleanly. */
static void test_3d_interrupt_fault(void) {
    setup_3d(1);
    nv43_3d_configure(&surface);
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    assert(ops->frame_begin() == 1);
    ops->draw_crystal_glass(8, 8, 32, 24, 5, 0x66F4EEF8U, 6, 0x80);
    regs[NV43_PGRAPH_INTR / 4U] = 0x00000004U;
    assert(ops->frame_present(0) == 0);
    assert(ops->has_faulted() == 1 && ops->get_caps() == 0U);
    /* The interrupt bit is acknowledged so the 2D path is not blocked. */
    assert(regs[NV43_PGRAPH_INTR / 4U] == 0U);
    assert(regs[NV43_PFIFO_INTR / 4U] == 0U);
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
}

int main(void) {
    test_mapping_and_cursor();
    test_ring();
    test_mode_rebind();
    test_failed_readback_and_cpu_fallback();
    test_nv43_modeset();
    test_f32_helpers();
    test_3d_shader_microcode();
    test_3d_layout_and_heap();
    test_3d_object_and_selftest();
    test_3d_compose_and_present();
    test_3d_back_rt_handle();
    test_3d_glass_pipeline();
    test_3d_selftest_failure();
    test_3d_selftest_blur_failure();
    test_3d_timeout_fault_isolation();
    test_3d_interrupt_fault();
    printf("NV43 driver logic tests passed\n");
    return 0;
}
