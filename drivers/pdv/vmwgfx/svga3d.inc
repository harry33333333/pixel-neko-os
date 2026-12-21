/*
 * svga3d.inc -- VMware SVGA 3D acceleration backend for Pixel Neko OS.
 *
 * Clean-room implementation written solely from the public VMware SVGA3D
 * hardware specification (device register / FIFO command / DX9 shader token
 * definitions published by VMware under the MIT licence).  No code is taken
 * from any copyleft source.
 *
 * This file is included by vmwgfx.c and shares its register accessors, FIFO
 * ring emitter, OTable / MOB / STDU scanout infrastructure and logging.
 *
 * Ring 0 hard rule: no floating-point types or arithmetic anywhere in this
 * translation unit (-mgeneral-regs-only).  Every IEEE-754 binary32 bit
 * pattern that is fed to the GPU (vertex streams, clip-space transform
 * constants, UVs, shader constants) is produced by pure integer bit
 * manipulation below.
 *
 * Device classification (plan section 7.5):
 *   - no SVGA_CAP_3D / FIFO not ready / 3D_HWVERSION < WS8_B1  -> "VMware SVGA II"
 *   - caps + WS8_B1 + offscreen render/readback self-test PASS -> "VMware SVGA 3D"
 *   - self-test failure or runtime FIFO/Fence timeout           -> "VMware SVGA II (3D Fallback)"
 * The 2D / STDU framebuffer path is never touched by a 3D fault.
 *
 * Phase 6 (Neko Crystal / Tier 2): real-time GPU blur pipeline.
 *   draw_crystal_glass() expands the glass region, then runs
 *     Pass 0 : Back RT -> 1/2 res BlurA (linear downsample, ps_tex_tint)
 *     Pass 1 : BlurA  -> BlurB        (ps_blur_separable, horizontal)
 *     Pass 2 : BlurB  -> BlurA        (ps_blur_separable, vertical)
 *     Pass 3 : BlurA + 64x64 mask atlas -> Back RT (ps_crystal_glass, alpha blended)
 *   Only the (radius-expanded) glass rectangle is touched - never the whole
 *   screen.  PDV_GFX_CAP_DWM_BLUR is only advertised after the offscreen
 *   self-test verified the blur + crystal-glass passes by GPU readback.
 */

#ifndef PIXEL_NEKO_SVGA3D_INC
#define PIXEL_NEKO_SVGA3D_INC

/* --------------------------------------------------------------------------
 * SVGA3D protocol definitions (public MIT-licensed SVGA3D specification)
 * -------------------------------------------------------------------------- */

/* FIFO slots that carry the host 3D hardware version. */
#define SVGA3D_FIFO_3D_HWVERSION          7U
#define SVGA3D_FIFO_3D_HWVERSION_REVISED  17U
/* SVGA_FIFO_CAP_3D_HWVERSION_REVISED shares its bit with SVGA_FIFO_CAP_GMR2. */
#define SVGA3D_FIFO_CAP_HWVERSION_REVISED SVGA_FIFO_CAP_GMR2
#define SVGA3D_HWVERSION_WS65_B1          0x00020000U
#define SVGA3D_HWVERSION_WS8_B1           0x00020001U

/* FIFO command ids (3D command set). */
#define SVGA3D_CMD_SURFACE_DEFINE         1040U
#define SVGA3D_CMD_SURFACE_DESTROY        1041U
#define SVGA3D_CMD_SURFACE_COPY           1042U
#define SVGA3D_CMD_SURFACE_STRETCHBLT     1043U
#define SVGA3D_CMD_SURFACE_DMA            1044U
#define SVGA3D_CMD_CONTEXT_DEFINE         1045U
#define SVGA3D_CMD_CONTEXT_DESTROY        1046U
#define SVGA3D_CMD_SETZRANGE              1048U
#define SVGA3D_CMD_SETRENDERSTATE         1049U
#define SVGA3D_CMD_SETRENDERTARGET        1050U
#define SVGA3D_CMD_SETTEXTURESTATE        1051U
#define SVGA3D_CMD_SETVIEWPORT            1055U
/* 1056 is SVGA_3D_CMD_SETCLIPPLANE (never emitted: no clip planes enabled). */
#define SVGA3D_CMD_CLEAR                  1057U
#define SVGA3D_CMD_PRESENT                1058U
#define SVGA3D_CMD_SHADER_DEFINE          1059U
#define SVGA3D_CMD_SHADER_DESTROY         1060U
#define SVGA3D_CMD_SET_SHADER             1061U
#define SVGA3D_CMD_SET_SHADER_CONST       1062U
#define SVGA3D_CMD_DRAW_PRIMITIVES        1063U
#define SVGA3D_CMD_SETSCISSORRECT         1064U
#define SVGA3D_CMD_BLIT_SURFACE_TO_SCREEN 1069U
#define SVGA3D_CMD_READBACK_GB_IMAGE      1103U
#define SVGA3D_CMD_DEFINE_GB_CONTEXT      1107U
#define SVGA3D_CMD_DESTROY_GB_CONTEXT     1108U
#define SVGA3D_CMD_BIND_GB_CONTEXT        1109U
#define SVGA3D_CMD_DEFINE_GB_SHADER       1112U
#define SVGA3D_CMD_BIND_GB_SHADER         1114U
/* Guest-backed contexts take shader constants through the inline GB command.
 * Its body has the same layout as SVGA3dCmdSetShaderConst (cid, regStart,
 * shaderType, constType, values...) but the legacy 1062 form is a no-op for a
 * MOB-backed context. */
#define SVGA3D_CMD_SET_GB_SHADERCONSTS_INLINE 1130U

/* Surface formats (SVGA3D_X8R8G8B8 / SVGA3D_R5G6B5 live in vmwgfx.c). */
#define SVGA3D_A8R8G8B8 2U
#define SVGA3D_BUFFER   37U

/* Minimum guest-backed context MOB size (>= sizeof(SVGAGBContextData)). */
#define SVGA3D_CTX_MOB_BYTES (64U * 1024U)

/* Surface flags. */
#define SVGA3D_SURFACE_HINT_DYNAMIC      (1U << 2)
#define SVGA3D_SURFACE_HINT_VERTEXBUFFER (1U << 4)
#define SVGA3D_SURFACE_HINT_TEXTURE      (1U << 5)
#define SVGA3D_SURFACE_HINT_RT_LOCKABLE  (1U << 14)

/* Transfer direction for SVGA_3D_CMD_SURFACE_DMA. */
#define SVGA3D_WRITE_HOST_VRAM 1U
#define SVGA3D_READ_HOST_VRAM  2U

/* Clear flags. */
#define SVGA3D_CLEAR_COLOR 0x1U

/* Render target types. */
#define SVGA3D_RT_COLOR0 2U

/* Render states used by the compositor pipeline. */
#define SVGA3D_RS_ZENABLE            1U
#define SVGA3D_RS_ZWRITEENABLE       2U
#define SVGA3D_RS_ALPHATESTENABLE    3U
#define SVGA3D_RS_DITHERENABLE       4U
#define SVGA3D_RS_BLENDENABLE        5U
#define SVGA3D_RS_FOGENABLE          6U
#define SVGA3D_RS_STENCILENABLE      8U
#define SVGA3D_RS_LIGHTINGENABLE     9U
#define SVGA3D_RS_CLIPPLANEENABLE    27U
#define SVGA3D_RS_FILLMODE           29U
#define SVGA3D_RS_SHADEMODE          30U
#define SVGA3D_RS_SRCBLEND           32U
#define SVGA3D_RS_DSTBLEND           33U
#define SVGA3D_RS_BLENDEQUATION      34U
#define SVGA3D_RS_CULLMODE           35U
#define SVGA3D_RS_COLORWRITEENABLE   47U
#define SVGA3D_RS_SCISSORTESTENABLE  55U
#define SVGA3D_RS_FRONTWINDING       43U
#define SVGA3D_RS_COORDINATETYPE     44U

#define SVGA3D_BLENDOP_ZERO         1U
#define SVGA3D_BLENDOP_ONE          2U
#define SVGA3D_BLENDOP_SRCALPHA     5U
#define SVGA3D_BLENDOP_INVSRCALPHA  6U
#define SVGA3D_BLENDEQ_ADD          1U
#define SVGA3D_FACE_NONE            1U
#define SVGA3D_FILLMODE_SOLID       3U
#define SVGA3D_SHADEMODE_SMOOTH     2U
#define SVGA3D_COORDINATE_LEFTHANDED 1U
#define SVGA3D_FRONTWINDING_CW      1U

/* Texture (sampler) stage states. */
#define SVGA3D_TS_BIND_TEXTURE 1U
#define SVGA3D_TS_ADDRESSU     8U
#define SVGA3D_TS_ADDRESSV     9U
#define SVGA3D_TS_MIPFILTER    10U
#define SVGA3D_TS_MAGFILTER    11U
#define SVGA3D_TS_MINFILTER    12U

#define SVGA3D_TEX_ADDRESS_CLAMP    3U
#define SVGA3D_TEX_FILTER_NONE      0U
#define SVGA3D_TEX_FILTER_LINEAR    2U
#define SVGA3D_TEX_ADDRESS_WRAP     1U

/* Shader types / constant register types. */
#define SVGA3D_SHADERTYPE_VS         1U
#define SVGA3D_SHADERTYPE_PS         2U
#define SVGA3D_CONST_TYPE_FLOAT      0U

/* Primitive types, vertex declaration types and usages. */
#define SVGA3D_PRIMITIVE_TRIANGLESTRIP 5U
#define SVGA3D_DECLUSAGE_POSITION      0U
#define SVGA3D_DECLUSAGE_TEXCOORD      5U
#define SVGA3D_DECLUSAGE_COLOR         10U
#define SVGA3D_DECLTYPE_FLOAT2         1U
#define SVGA3D_DECLTYPE_FLOAT4         3U
#define SVGA3D_DECLMETHOD_DEFAULT      0U

/* Pre-assembled DX9 SM 2.0 bytecode + shader ids. */
#include "svga3d_shaders.h"

/* --------------------------------------------------------------------------
 * Hardware limits / guest state
 * -------------------------------------------------------------------------- */
#define SVGA3D_MAX_SURFACES   52
#define SVGA3D_MAX_DIMENSION  4096
/* SVGA3D_BUFFER surfaces are 1D byte arrays: their "width" is a byte count and
 * is not bounded by the 2D texture dimension limit. */
#define SVGA3D_MAX_BUFFER_BYTES 65536
/* Surface ids stay below 56: the GBObjects OTable page holds 64 entries of
 * 64 bytes and sid 0 is reserved for the legacy/STDU framebuffer surface. */
#define SVGA3D_SID_LIMIT      56U

#define SVGA3D_BACKEND_NONE      0
#define SVGA3D_BACKEND_LEGACY    1  /* GMR2 + SVGA_3D_CMD_* legacy surface set   */
#define SVGA3D_BACKEND_GBOBJECTS 2  /* MOB + GBObjects objects + STDU present    */

#define SVGA3D_FENCE_LOOPS   200000
#define SVGA3D_STAGE_BYTES   (256U * 1024U)
#define SVGA3D_STAGE_BAND    (128U * 1024U)  /* synchronous upload band region    */
#define SVGA3D_STAGE_VB_BASE SVGA3D_STAGE_BAND
#define SVGA3D_STAGE_VB_SIZE (SVGA3D_STAGE_BYTES - SVGA3D_STAGE_BAND)

/* Vertex buffer surface: 48 x 1 A8R8G8B8 = 192 bytes, 4 vertices x 48 bytes.
 * Per-vertex layout (float32): position xyzw @0, colour rgba @16,
 * texcoord0 uv @32, texcoord1 uv @40.
 *
 * The GBObjects backend keeps the vertex buffer in a guest-backed
 * SVGA3D_BUFFER surface.  FIFO execution is asynchronous, so a draw issued
 * later must not overwrite the slot an earlier (still queued) draw reads:
 * vertices are staged into a ring of SVGA3D_VB_SLOTS slots inside that surface
 * and only wrap (with a fence wait) once the ring is exhausted. */
#define SVGA3D_VB_WIDTH      48
#define SVGA3D_VB_PITCH      192U
#define SVGA3D_VB_BYTES      192U
#define SVGA3D_VB_SLOTS      128
#define SVGA3D_VB_RING_BYTES (SVGA3D_VB_SLOTS * SVGA3D_VB_BYTES)
#define SVGA3D_VERTEX_STRIDE 48U
#define SVGA3D_VB_COUNT      4

/* Context id inside the single 3D context. */
#define SVGA3D_CID        0U

/* 64x64 procedural mask / crystal-highlight atlas (A8R8G8B8).
 * Layout (texels):
 *   rows  0..15 : x  0..15 rounded top-left corner   (radius 8, highlight ramp)
 *                 x 16..31 rounded top-right corner  (mirrored)
 *                 x 32..47 top strip (square, highlight ramp)
 *                 x 48..63 square top strip (corner_radius == 0 mode)
 *   rows 16..63 : full-width opaque body, highlight 0
 * .a = corner coverage mask, .r = vertical crystal highlight. */
#define SVGA3D_MASK_DIM        64
#define SVGA3D_MASK_BYTES      (SVGA3D_MASK_DIM * SVGA3D_MASK_DIM * 4U)
#define SVGA3D_MASK_TL         0
#define SVGA3D_MASK_TR         1
#define SVGA3D_MASK_TOPMID     2
#define SVGA3D_MASK_SQTOP      3
#define SVGA3D_MASK_BODY       4
#define SVGA3D_MASK_REGION_CNT 5
/* Radius in ATLAS TEXELS.  The 16x16 TL/TR tile is mapped onto a
 * corner_radius x corner_radius (8x8) screen-pixel quad, so the texel radius
 * must be 2 * corner_radius (16) for the visible 8px Neko Crystal corner to
 * match the CPU wm_corner8_alpha table.  With the old value 8 the mask was
 * downscaled 2:1 and the corner only looked ~4px rounded. */
#define SVGA3D_MASK_CORNER_R   16

/* Blur kernel constants: 9-tap gaussian folded into 5 bilinear taps.
 *   offsets (in blur-surface texels): 18/13 and 42/13, scaled by radius/12
 *     -> inner = 3*radius / (26 * dim), outer = 7*radius / (26 * dim)
 *   weights: 84/370, 117/370, 26/370 (sum = 1.0 exactly) */
#define SVGA3D_BLUR_DEFAULT_RADIUS 12U

/* Guest-side surface record. */
typedef struct {
    int in_use;
    int exported; /* 1 = visible through a pdv_gpu_surf_t handle */
    uint8_t is_gb;
    uint32_t sid;
    int width;
    int height;
    uint32_t format;
    uint32_t pitch; /* guest scan pitch in bytes (always width * 4) */
    uint32_t mobid;
    pdv_dma_buffer_t buf; /* GB: guest backing pages (legacy: unused) */
    pdv_dma_buffer_t pt;  /* GB: MOB page table pages (legacy: unused) */
} svga3d_surface_t;

/* Guest-side shader MOB record (GBObjects backend). */
typedef struct {
    pdv_dma_buffer_t code;
    pdv_dma_buffer_t pt;
    uint32_t mobid;
} svga3d_shader_mob_t;

/* ---- global 3D state ---- */
static svga3d_surface_t g_s3d_surfaces[SVGA3D_MAX_SURFACES];
static svga3d_shader_mob_t g_s3d_shader_mobs[SVGA3D_SHID_COUNT];
static pdv_dma_buffer_t g_s3d_stage_dma;
static pdv_dma_buffer_t g_s3d_ctx_mob;
static pdv_dma_buffer_t g_s3d_ctx_pt;

static int g_s3d_mode = SVGA3D_BACKEND_NONE;
static int g_s3d_ops_published;
static int g_s3d_backend_ready;
static int g_s3d_ready;
static int g_s3d_faulted;
static int g_s3d_selftesting;
static uint32_t g_s3d_caps;
static uint32_t g_s3d_hwversion;
static uint32_t g_s3d_next_mobid = 1;
static uint32_t g_s3d_ctx_mobid;
static uint32_t g_s3d_gmr_id;
static int g_s3d_vb_slot = -1;
static uint32_t g_s3d_vb_sid;
static int g_s3d_mask_slot = -1;
static int g_s3d_blur_a_slot = -1;
static int g_s3d_blur_b_slot = -1;
static uint32_t g_s3d_blur_w;
static uint32_t g_s3d_blur_h;
static int g_s3d_back_handle;
static uint32_t g_s3d_back_sid;
static uint32_t g_s3d_rt_sid;
static int g_s3d_rt_w;
static int g_s3d_rt_h;
static int g_s3d_frame_open;
static int g_s3d_st_bound;
static uint32_t g_s3d_st_sid;
static size_t g_s3d_vb_used;
/* Bit i is set while surface slot i is referenced by FIFO work that has been
 * submitted but not yet fenced.  A guest write to such a GB surface (its MOB
 * is the backing store the device reads) must wait for the fence first. */
static uint64_t g_s3d_inflight;

/* --------------------------------------------------------------------------
 * Pure integer IEEE-754 binary32 construction (ring 0: no FP registers)
 * -------------------------------------------------------------------------- */

/* Pack sign + magnitude / 2^frac_bits into an IEEE-754 binary32 bit pattern. */
static uint32_t svga3d_f32_pack(uint32_t sign, uint32_t mag, int frac_bits) {
    if (mag == 0U) return 0U;
    int msb = 31;
    while (msb > 0 && ((mag >> msb) & 1U) == 0U) msb--;
    int exp = msb - frac_bits + 127;
    if (exp <= 0) return 0U;                        /* underflow -> +0.0 */
    if (exp >= 255) return sign | 0x7F800000U;      /* saturate to inf    */
    uint32_t mant;
    if (msb > 23) {
        int shift = msb - 23;
        mant = mag >> shift;
        if (((mag >> (shift - 1)) & 1U) != 0U) {
            mant++;
            if (mant >= 0x01000000U) {
                mant >>= 1;
                exp++;
                if (exp >= 255) return sign | 0x7F800000U;
            }
        }
    } else {
        mant = mag << (23 - msb);
    }
    return sign | ((uint32_t)exp << 23) | (mant & 0x007FFFFFU);
}

/* IEEE-754 bits of (int32_t)v. */
static uint32_t svga3d_f32_from_i32(int32_t v) {
    if (v == 0) return 0U;
    if (v < 0) {
        uint32_t mag = (uint32_t)(-(v + 1)) + 1U;
        return svga3d_f32_pack(0x80000000U, mag, 0);
    }
    return svga3d_f32_pack(0U, (uint32_t)v, 0);
}

/* IEEE-754 bits of a signed 16.16 fixed point value. */
static uint32_t svga3d_f32_from_q16(int32_t q16) {
    if (q16 == 0) return 0U;
    if (q16 < 0) {
        uint32_t mag = (uint32_t)(-(q16 + 1)) + 1U;
        return svga3d_f32_pack(0x80000000U, mag, 16);
    }
    return svga3d_f32_pack(0U, (uint32_t)q16, 16);
}

/* IEEE-754 bits of (num / den), num >= 0, den > 0, 24-bit mantissa accuracy. */
static uint32_t svga3d_f32_div(uint32_t num, uint32_t den) {
    if (num == 0U || den == 0U) return 0U;
    uint64_t m = ((uint64_t)num << 40) / (uint64_t)den;
    if (m == 0ULL) return 0U;
    int msb = 63;
    while (msb > 0 && ((m >> msb) & 1ULL) == 0ULL) msb--;
    int exp = msb - 40 + 127;
    if (exp <= 0) return 0U;
    if (exp >= 255) return 0x7F800000U;
    uint32_t mant;
    if (msb > 23) {
        int shift = msb - 23;
        mant = (uint32_t)(m >> shift);
        if (((m >> (shift - 1)) & 1ULL) != 0ULL) {
            mant++;
            if (mant >= 0x01000000U) {
                mant >>= 1;
                exp++;
                if (exp >= 255) return 0x7F800000U;
            }
        }
    } else {
        mant = (uint32_t)(m << (23 - msb));
    }
    return ((uint32_t)exp << 23) | (mant & 0x007FFFFFU);
}

/* IEEE-754 bits of (num / den) computed through a rounded 16.16 intermediate. */
static uint32_t svga3d_f32_ratio_q16(uint32_t num, uint32_t den) {
    if (den == 0U) return 0U;
    if (num > den) num = den;
    uint64_t q = (((uint64_t)num << 16) + ((uint64_t)den >> 1)) / (uint64_t)den;
    if (q > 0x7FFFFFFFULL) q = 0x7FFFFFFFULL;
    return svga3d_f32_from_q16((int32_t)q);
}

/* IEEE-754 bits of an 8-bit normalized unsigned channel (c / 255). */
static uint32_t svga3d_f32_from_u8_norm(uint8_t c) {
    if (c == 255U) return 0x3F800000U; /* exactly 1.0f */
    if (c == 0U) return 0U;
    return svga3d_f32_div((uint32_t)c, 255U);
}

/* Floor(sqrt(v)) by restoring bit-by-bit (pure integer). */
static uint32_t svga3d_isqrt32(uint32_t v) {
    uint32_t res = 0U;
    uint32_t bit = 1U << 30;
    while (bit > v) bit >>= 2;
    while (bit != 0U) {
        if (v >= res + bit) {
            v -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

/* --------------------------------------------------------------------------
 * Forward declarations
 * -------------------------------------------------------------------------- */
static void svga3d_fault(const char* reason);
static int svga3d_emit_fence_wait(void);
static int svga3d_emit_define_surface_legacy(uint32_t sid, uint32_t flags,
                                             uint32_t format, int w, int h);
static int svga3d_emit_destroy_surface_legacy(uint32_t sid);
static int svga3d_emit_surface_dma(uint32_t gmr_id, uint32_t offset, uint32_t pitch,
                                   uint32_t sid, uint32_t transfer, int w, int h,
                                   uint32_t row_bytes);
static int svga3d_emit_surface_copy(uint32_t src_sid, uint32_t dst_sid,
                                    int srcx, int srcy, int dstx, int dsty, int w, int h);
static int svga3d_emit_update_gb_image(uint32_t sid, int x, int y, int w, int h);
static int svga3d_emit_readback_gb_image(uint32_t sid);
static int svga3d_emit_bind_st(uint32_t stid, uint32_t sid);
static int svga3d_emit_update_st(uint32_t stid, int x, int y, int w, int h);
static int svga3d_bind_rt(uint32_t sid, int w, int h);
static int svga3d_surface_alloc(int w, int h, uint32_t format, uint32_t flags,
                                int is_back, int exported);
static void svga3d_surface_free(int slot);
static int svga3d_upload_rect_internal(int slot, int dx, int dy,
                                        const void* src, int src_pitch, int w, int h);
static int svga3d_readback_internal(int slot, void* dst, int dst_pitch);
static void svga3d_draw_quad_ex(int x0, int y0, int x1, int y1, uint32_t ps_shid,
                                uint32_t tex0, uint32_t u0, uint32_t v0, uint32_t u1, uint32_t v1,
                                uint32_t tex1, uint32_t m0, uint32_t n0, uint32_t m1, uint32_t n1,
                                const uint32_t color[4], const uint32_t c0[4],
                                const uint32_t c1[4], uint32_t blend);
static void svga3d_blur_destroy(void);
static int svga3d_crystal_glass_internal(int rt_slot, int x, int y, int w, int h,
                                         int corner_radius, uint32_t tint_argb,
                                         uint8_t blur_radius, uint8_t highlight_alpha);

/* FIFO/device usable for 3D command emission (also true during bring-up). */
static int svga3d_resource_ok(void) {
    return g_fifo_ready && g_active && !g_s3d_faulted;
}

static int svga3d_usable(void) {
    return g_s3d_ready && svga3d_resource_ok();
}

/* --------------------------------------------------------------------------
 * Command emission helpers
 * -------------------------------------------------------------------------- */

static int svga3d_submit(const uint32_t* words, unsigned int count) {
    if (!g_fifo_ready || !g_active) return 0;
    if (!svga_fifo_emit((const unsigned int*)words, count)) {
        svga3d_fault("FIFO command submission failed");
        return 0;
    }
    return 1;
}

static int svga3d_fence_supported(void) {
    return (svga_fifo_read(SVGA_FIFO_CAPABILITIES) & SVGA_FIFO_CAP_FENCE) != 0U;
}

/* Wake the SVGA host FIFO processor explicitly. */
static void svga3d_fifo_kick(void) {
    if ((g_capabilities & SVGA_CAP_EXTENDED_FIFO) &&
        g_fifo_min >= (SVGA_FIFO_BUSY + 1U) * 4U) {
        svga_fifo_write(SVGA_FIFO_BUSY, 1U);
    }
    svga_hw_mb();
    svga_write_reg(SVGA_REG_SYNC, 1U);
}

/* Emit SVGA_CMD_FENCE and wait (bounded) for the device to reach it. */
static int svga3d_emit_fence_wait(void) {
    if (!g_fifo_ready || !g_active) return 0;
    if (!svga3d_fence_supported()) {
        /* No fence capability: fall back to the legacy SVGA_REG_SYNC drain. */
        vmware_svga_sync_hard();
        if (!g_fifo_ready) {
            svga3d_fault("SVGA sync timeout");
            return 0;
        }
        g_s3d_inflight = 0ULL;
        return 1;
    }
    unsigned int seq = ++g_fence_seq;
    if (seq == 0U) seq = ++g_fence_seq;
    uint32_t cmd[2];
    cmd[0] = SVGA_CMD_FENCE;
    cmd[1] = seq;
    if (!svga_fifo_emit(cmd, 2U)) {
        svga3d_fault("FIFO fence emit failed");
        return 0;
    }

    /* Fast path: avoid a VM-exit if the host already retired the fence. */
    for (int i = 0; i < 4096; i++) {
        if ((int)(svga_fifo_read(SVGA_FIFO_FENCE) - seq) >= 0) {
            g_s3d_inflight = 0ULL;
            return 1;
        }
        __asm__ __volatile__("pause");
    }

    /* Explicitly kick SVGA_REG_SYNC so a sleeping host FIFO thread wakes up
     * and processes the queued 3D draw/readback commands (cold-start shader
     * compilation on VMware Workstation / Fusion can take hundreds of ms). */
    svga3d_fifo_kick();

    int has_mono = (g_kapi && g_kapi->monotonic_ns != NULL) ? 1 : 0;
    uint64_t start_ns = has_mono ? g_kapi->monotonic_ns() : 0ULL;
    uint64_t last_ns = start_ns;
    uint64_t timeout_ns = (!g_s3d_ready || g_s3d_selftesting)
                              ? 3000000000ULL /* 3.0 s during 3D bring-up / self-test */
                              : 1500000000ULL; /* 1.5 s during steady-state rendering */
    unsigned int no_progress_ticks = 0U;

    for (unsigned int i = 0U; ; i++) {
        if ((int)(svga_fifo_read(SVGA_FIFO_FENCE) - seq) >= 0) {
            g_s3d_inflight = 0ULL;
            return 1;
        }
        if (!has_mono && i >= (unsigned int)SVGA3D_FENCE_LOOPS) {
            break;
        }
        if ((i & 0x3FFU) == 0x3FFU) {
            if (has_mono) {
                uint64_t now_ns = g_kapi->monotonic_ns();
                if (now_ns > start_ns && (now_ns - start_ns) >= timeout_ns) {
                    break;
                }
                if (now_ns == last_ns) {
                    if (++no_progress_ticks >= 256U) break; /* frozen clock guard */
                } else {
                    last_ns = now_ns;
                    no_progress_ticks = 0U;
                }
            }
            /* Re-ring SVGA_REG_SYNC if the host cleared BUSY while unread
             * commands remain in the FIFO ring. */
            if (svga_fifo_read(SVGA_FIFO_NEXT_CMD) != svga_fifo_read(SVGA_FIFO_STOP)) {
                if (!((g_capabilities & SVGA_CAP_EXTENDED_FIFO) &&
                      g_fifo_min >= (SVGA_FIFO_BUSY + 1U) * 4U) ||
                    svga_fifo_read(SVGA_FIFO_BUSY) == 0U) {
                    svga3d_fifo_kick();
                }
            }
            /* Light I/O pace (~1 us on real hardware) to avoid starving the
             * hypervisor host thread during long GPU readbacks. */
            outb(0x80, 0);
        } else {
            __asm__ __volatile__("pause");
        }
    }

    {
        unsigned int got_fence = svga_fifo_read(SVGA_FIFO_FENCE);
        unsigned int next_cmd  = svga_fifo_read(SVGA_FIFO_NEXT_CMD);
        unsigned int stop_cmd  = svga_fifo_read(SVGA_FIFO_STOP);
        unsigned int fifo_busy = ((g_capabilities & SVGA_CAP_EXTENDED_FIFO) &&
                                  g_fifo_min >= (SVGA_FIFO_BUSY + 1U) * 4U)
                                     ? svga_fifo_read(SVGA_FIFO_BUSY)
                                     : 0U;
        unsigned int reg_busy  = svga_read_reg(SVGA_REG_BUSY);
        klog_warn("[SVGA3D] fence wait timed out: want=%u got=%u next=%u stop=%u fifo_busy=%u reg_busy=%u",
                  seq, got_fence, next_cmd, stop_cmd, fifo_busy, reg_busy);
    }
    svga3d_fault("FIFO fence timeout");
    return 0;
}

static int svga3d_emit_define_surface_legacy(uint32_t sid, uint32_t flags,
                                             uint32_t format, int w, int h) {
    uint32_t words[14];
    words[0] = SVGA3D_CMD_SURFACE_DEFINE;
    words[1] = 48U; /* 9 header words (36 bytes) + one SVGA3dSize (12 bytes) */
    words[2] = sid;
    words[3] = flags;
    words[4] = format;
    words[5] = 1U; /* face[0].numMipLevels */
    words[6] = 0U;
    words[7] = 0U;
    words[8] = 0U;
    words[9] = 0U;
    words[10] = 0U;
    words[11] = (uint32_t)w;
    words[12] = (uint32_t)h;
    words[13] = 1U; /* depth */
    return svga3d_submit(words, 14U);
}

static int svga3d_emit_destroy_surface_legacy(uint32_t sid) {
    uint32_t words[3];
    words[0] = SVGA3D_CMD_SURFACE_DESTROY;
    words[1] = 4U;
    words[2] = sid;
    return svga3d_submit(words, 3U);
}

static int svga3d_emit_define_gb_surface(uint32_t sid, uint32_t flags,
                                         uint32_t format, int w, int h) {
    uint32_t words[11];
    words[0] = SVGA_3D_CMD_DEFINE_GB_SURFACE;
    words[1] = 36U;
    words[2] = sid;
    words[3] = flags;
    words[4] = format;
    words[5] = 1U; /* numMipLevels */
    words[6] = 0U; /* multisampleCount */
    words[7] = 0U; /* autogenFilter */
    words[8] = (uint32_t)w;
    words[9] = (uint32_t)h;
    words[10] = 1U;
    return svga3d_submit(words, 11U);
}

static int svga3d_emit_bind_gb_surface(uint32_t sid, uint32_t mobid) {
    uint32_t words[4];
    words[0] = SVGA_3D_CMD_BIND_GB_SURFACE;
    words[1] = 8U;
    words[2] = sid;
    words[3] = mobid;
    return svga3d_submit(words, 4U);
}

static int svga3d_emit_destroy_gb_surface(uint32_t sid) {
    uint32_t words[3];
    words[0] = SVGA_3D_CMD_DESTROY_GB_SURFACE;
    words[1] = 4U;
    words[2] = sid;
    return svga3d_submit(words, 3U);
}

static int svga3d_emit_destroy_gb_mob(uint32_t mobid) {
    uint32_t words[3];
    words[0] = SVGA_3D_CMD_DESTROY_GB_MOB;
    words[1] = 4U;
    words[2] = mobid;
    return svga3d_submit(words, 3U);
}

static int svga3d_emit_surface_dma(uint32_t gmr_id, uint32_t offset, uint32_t pitch,
                                   uint32_t sid, uint32_t transfer, int w, int h,
                                   uint32_t row_bytes) {
    uint32_t words[21];
    words[0]  = SVGA3D_CMD_SURFACE_DMA;
    words[1]  = 76U; /* SVGAGuestImage(3) + SVGA3dSurfaceImageId(3) + transfer(1) +
                      * SVGA3dCopyBox(9) + SVGA3dCmdSurfaceDMASuffix(3) */
    words[2]  = gmr_id;
    words[3]  = offset;
    words[4]  = pitch;
    words[5]  = sid;
    words[6]  = 0U; /* face */
    words[7]  = 0U; /* mipmap */
    words[8]  = transfer;
    words[9]  = 0U;          /* box.x */
    words[10] = 0U;          /* box.y */
    words[11] = 0U;          /* box.z */
    words[12] = (uint32_t)w; /* box.w */
    words[13] = (uint32_t)h; /* box.h */
    words[14] = 1U;          /* box.d */
    words[15] = 0U;          /* box.srcx */
    words[16] = 0U;          /* box.srcy */
    words[17] = 0U;          /* box.srcz */
    /* SurfaceDMA suffix: above we already placed the staging offset in
     * guest.ptr.offset (and left the copy box's srcx/srcy at 0), so
     * maximumOffset is the last byte touched *relative to the guestPtr base*:
     * (h-1) * pitch plus the byte width of the final box row (which is box.w
     * bytes for a SVGA3D_BUFFER surface and box.w * 4 for 32bpp images).
     * Flags stay 0 (no discard / unsynchronized). */
    uint32_t max_offset = (uint32_t)(h - 1) * pitch + row_bytes;
    words[18] = 12U;         /* suffixSize */
    words[19] = max_offset;  /* maximumOffset (from guestPtr base) */
    words[20] = 0U;          /* flags: discard=0, unsynchronized=0 */
    return svga3d_submit(words, 21U);
}

static int svga3d_emit_surface_copy(uint32_t src_sid, uint32_t dst_sid,
                                    int srcx, int srcy, int dstx, int dsty, int w, int h) {
    uint32_t words[17];
    words[0]  = SVGA3D_CMD_SURFACE_COPY;
    words[1]  = 60U; /* 6 image words (24 bytes) + one SVGA3dCopyBox (36 bytes) */
    words[2]  = src_sid;
    words[3]  = 0U;
    words[4]  = 0U;
    words[5]  = dst_sid;
    words[6]  = 0U;
    words[7]  = 0U;
    words[8]  = (uint32_t)dstx;
    words[9]  = (uint32_t)dsty;
    words[10] = 0U; /* z */
    words[11] = (uint32_t)w;
    words[12] = (uint32_t)h;
    words[13] = 1U; /* d */
    words[14] = (uint32_t)srcx;
    words[15] = (uint32_t)srcy;
    words[16] = 0U; /* srcz */
    return svga3d_submit(words, 17U);
}

static int svga3d_emit_update_gb_image(uint32_t sid, int x, int y, int w, int h) {
    uint32_t words[11];
    words[0] = SVGA_3D_CMD_UPDATE_GB_IMAGE;
    words[1] = 36U;
    words[2] = sid;
    words[3] = 0U; /* face */
    words[4] = 0U; /* mipmap */
    words[5] = (uint32_t)x;
    words[6] = (uint32_t)y;
    words[7] = 0U; /* z */
    words[8] = (uint32_t)w;
    words[9] = (uint32_t)h;
    words[10] = 1U; /* d */
    return svga3d_submit(words, 11U);
}

static int svga3d_emit_readback_gb_image(uint32_t sid) {
    uint32_t words[5];
    words[0] = SVGA3D_CMD_READBACK_GB_IMAGE;
    words[1] = 12U;
    words[2] = sid;
    words[3] = 0U;
    words[4] = 0U;
    return svga3d_submit(words, 5U);
}

static int svga3d_emit_define_gb_mob64(uint32_t mobid, uint32_t depth,
                                       uint64_t root_ppn, size_t size_bytes) {
    uint32_t words[7];
    words[0] = SVGA_3D_CMD_DEFINE_GB_MOB64;
    words[1] = 20U;
    words[2] = mobid;
    words[3] = depth;
    words[4] = (uint32_t)(root_ppn & 0xFFFFFFFFULL);
    words[5] = (uint32_t)(root_ppn >> 32);
    words[6] = (uint32_t)size_bytes;
    return svga3d_submit(words, 7U);
}

static int svga3d_emit_define_gb_context(uint32_t cid) {
    uint32_t words[3];
    words[0] = SVGA3D_CMD_DEFINE_GB_CONTEXT;
    words[1] = 4U;
    words[2] = cid;
    return svga3d_submit(words, 3U);
}

static int svga3d_emit_bind_gb_context(uint32_t cid, uint32_t mobid, uint32_t valid) {
    uint32_t words[5];
    words[0] = SVGA3D_CMD_BIND_GB_CONTEXT;
    words[1] = 12U;
    words[2] = cid;
    words[3] = mobid;
    words[4] = valid;
    return svga3d_submit(words, 5U);
}

static int svga3d_emit_context_define_legacy(uint32_t cid) {
    uint32_t words[3];
    words[0] = SVGA3D_CMD_CONTEXT_DEFINE;
    words[1] = 4U;
    words[2] = cid;
    return svga3d_submit(words, 3U);
}

static int svga3d_emit_define_shader_legacy(uint32_t shid, uint32_t type,
                                            const uint32_t* code, unsigned int ncode) {
    if (ncode == 0U || ncode > 80U) return 0;
    uint32_t words[86];
    words[0] = SVGA3D_CMD_SHADER_DEFINE;
    words[1] = 12U + ncode * 4U;
    words[2] = SVGA3D_CID;
    words[3] = shid;
    words[4] = type;
    for (unsigned int i = 0U; i < ncode; i++) words[5U + i] = code[i];
    return svga3d_submit(words, 5U + ncode);
}

static int svga3d_emit_define_gb_shader(uint32_t shid, uint32_t type, uint32_t size_bytes) {
    uint32_t words[5];
    words[0] = SVGA3D_CMD_DEFINE_GB_SHADER;
    words[1] = 12U;
    words[2] = shid;
    words[3] = type;
    words[4] = size_bytes;
    return svga3d_submit(words, 5U);
}

static int svga3d_emit_bind_gb_shader(uint32_t shid, uint32_t mobid, uint32_t offset) {
    uint32_t words[5];
    words[0] = SVGA3D_CMD_BIND_GB_SHADER;
    words[1] = 12U;
    words[2] = shid;
    words[3] = mobid;
    words[4] = offset;
    return svga3d_submit(words, 5U);
}

static int svga3d_emit_set_shader(uint32_t type, uint32_t shid) {
    uint32_t words[5];
    words[0] = SVGA3D_CMD_SET_SHADER;
    words[1] = 12U;
    words[2] = SVGA3D_CID;
    words[3] = type;
    words[4] = shid;
    return svga3d_submit(words, 5U);
}

static int svga3d_emit_set_const(uint32_t reg, uint32_t type, const uint32_t values[4]) {
    uint32_t words[10];
    /* SVGA3dCmdSetGBShaderConstInline and SVGA3dCmdSetShaderConst share the
     * exact same body layout; only the command id differs.  MOB-backed (GB)
     * contexts only honour the inline GB variant. */
    words[0] = (g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS)
                   ? SVGA3D_CMD_SET_GB_SHADERCONSTS_INLINE
                   : SVGA3D_CMD_SET_SHADER_CONST;
    words[1] = 32U;
    words[2] = SVGA3D_CID;
    words[3] = reg;
    words[4] = type;
    words[5] = SVGA3D_CONST_TYPE_FLOAT;
    words[6] = values[0];
    words[7] = values[1];
    words[8] = values[2];
    words[9] = values[3];
    return svga3d_submit(words, 10U);
}

static int svga3d_emit_render_states(const uint32_t* pairs, unsigned int npairs) {
    if (npairs == 0U || npairs > 24U) return 0;
    uint32_t words[64];
    words[0] = SVGA3D_CMD_SETRENDERSTATE;
    words[1] = 4U + npairs * 8U;
    words[2] = SVGA3D_CID;
    for (unsigned int i = 0U; i < npairs * 2U; i++) words[3U + i] = pairs[i];
    return svga3d_submit(words, 3U + npairs * 2U);
}

static int svga3d_emit_texture_states(const uint32_t* triples, unsigned int ntriples) {
    if (ntriples == 0U || ntriples > 16U) return 0;
    uint32_t words[60];
    words[0] = SVGA3D_CMD_SETTEXTURESTATE;
    words[1] = 4U + ntriples * 12U;
    words[2] = SVGA3D_CID;
    for (unsigned int i = 0U; i < ntriples * 3U; i++) words[3U + i] = triples[i];
    return svga3d_submit(words, 3U + ntriples * 3U);
}

static int svga3d_emit_clear(uint32_t color) {
    if (g_s3d_rt_w <= 0 || g_s3d_rt_h <= 0) return 0;
    uint32_t words[11];
    words[0]  = SVGA3D_CMD_CLEAR;
    words[1]  = 36U; /* cid, flag, color, depth, stencil + one SVGA3dRect */
    words[2]  = SVGA3D_CID;
    words[3]  = SVGA3D_CLEAR_COLOR;
    words[4]  = color;
    words[5]  = svga3d_f32_from_i32(1); /* depth (unused) */
    words[6]  = 0U;
    words[7]  = 0U;                   /* rect.x */
    words[8]  = 0U;                   /* rect.y */
    words[9]  = (uint32_t)g_s3d_rt_w; /* rect.w */
    words[10] = (uint32_t)g_s3d_rt_h; /* rect.h */
    return svga3d_submit(words, 11U);
}

static int svga3d_emit_present(uint32_t sid) {
    uint32_t words[3];
    words[0] = SVGA3D_CMD_PRESENT;
    words[1] = 4U;
    words[2] = sid;
    return svga3d_submit(words, 3U);
}

static int svga3d_emit_blit_to_screen(uint32_t sid, int w, int h) {
    uint32_t words[14];
    words[0] = SVGA3D_CMD_BLIT_SURFACE_TO_SCREEN;
    words[1] = 48U; /* image(3) + srcRect(4) + destScreenId(1) + destRect(4) */
    words[2] = sid;
    words[3] = 0U;
    words[4] = 0U;
    words[5] = 0U; /* srcRect.left */
    words[6] = 0U; /* srcRect.top */
    words[7] = (uint32_t)w;
    words[8] = (uint32_t)h;
    words[9] = 0U; /* destScreenId */
    words[10] = 0U;
    words[11] = 0U;
    words[12] = (uint32_t)w;
    words[13] = (uint32_t)h;
    return svga3d_submit(words, 14U);
}

static int svga3d_emit_bind_st(uint32_t stid, uint32_t sid) {
    uint32_t words[6];
    words[0] = SVGA_3D_CMD_BIND_GB_SCREENTARGET;
    words[1] = 16U;
    words[2] = stid;
    words[3] = sid;
    words[4] = 0U; /* face */
    words[5] = 0U; /* mipmap */
    return svga3d_submit(words, 6U);
}

static int svga3d_emit_update_st(uint32_t stid, int x, int y, int w, int h) {
    uint32_t words[7];
    words[0] = SVGA_3D_CMD_UPDATE_GB_SCREENTARGET;
    words[1] = 20U;
    words[2] = stid;
    words[3] = (uint32_t)x;
    words[4] = (uint32_t)y;
    words[5] = (uint32_t)w;
    words[6] = (uint32_t)h;
    return svga3d_submit(words, 7U);
}

/* Build and emit SVGA_3D_CMD_DRAW_PRIMITIVES for a screen-space triangle strip
 * reading four vertices (pos/color/t0/t1) from the shared vertex buffer,
 * starting at byte offset vb_offset inside that SVGA3D_BUFFER surface. */
static int svga3d_emit_draw_strip(uint32_t vb_sid, uint32_t vb_offset) {
    uint32_t words[48];
    words[0] = SVGA3D_CMD_DRAW_PRIMITIVES;
    words[1] = 184U; /* 12 + 4 * 36 + 1 * 28 */
    words[2] = SVGA3D_CID;
    words[3] = 4U; /* numVertexDecls */
    words[4] = 1U; /* numRanges */
    /* decl 0: position -> v0 (FLOAT4), offset 0 */
    words[5]  = SVGA3D_DECLTYPE_FLOAT4;
    words[6]  = SVGA3D_DECLMETHOD_DEFAULT;
    words[7]  = SVGA3D_DECLUSAGE_POSITION;
    words[8]  = 0U; /* usageIndex */
    words[9]  = vb_sid;
    words[10] = vb_offset;
    words[11] = SVGA3D_VERTEX_STRIDE;
    words[12] = 0U; /* rangeHint.first */
    words[13] = 0U; /* rangeHint.last (0,0 = no range hint) */
    /* decl 1: colour -> v1 (FLOAT4), offset 16 */
    words[14] = SVGA3D_DECLTYPE_FLOAT4;
    words[15] = SVGA3D_DECLMETHOD_DEFAULT;
    words[16] = SVGA3D_DECLUSAGE_COLOR;
    words[17] = 0U;
    words[18] = vb_sid;
    words[19] = vb_offset + 16U;
    words[20] = SVGA3D_VERTEX_STRIDE;
    words[21] = 0U;
    words[22] = 0U;
    /* decl 2: texcoord0 -> v2 (FLOAT2), offset 32 */
    words[23] = SVGA3D_DECLTYPE_FLOAT2;
    words[24] = SVGA3D_DECLMETHOD_DEFAULT;
    words[25] = SVGA3D_DECLUSAGE_TEXCOORD;
    words[26] = 0U;
    words[27] = vb_sid;
    words[28] = vb_offset + 32U;
    words[29] = SVGA3D_VERTEX_STRIDE;
    words[30] = 0U;
    words[31] = 0U;
    /* decl 3: texcoord1 -> v3 (FLOAT2), offset 40 */
    words[32] = SVGA3D_DECLTYPE_FLOAT2;
    words[33] = SVGA3D_DECLMETHOD_DEFAULT;
    words[34] = SVGA3D_DECLUSAGE_TEXCOORD;
    words[35] = 1U;
    words[36] = vb_sid;
    words[37] = vb_offset + 40U;
    words[38] = SVGA3D_VERTEX_STRIDE;
    words[39] = 0U;
    words[40] = 0U;
    /* range 0: triangle strip, 2 triangles, non-indexed */
    words[41] = SVGA3D_PRIMITIVE_TRIANGLESTRIP;
    words[42] = 2U;
    words[43] = SVGA3D_INVALID_ID; /* non-indexed draw */
    words[44] = 0U;
    words[45] = 0U;
    words[46] = 0U;
    words[47] = 0U;
    return svga3d_submit(words, 48U);
}

/* --------------------------------------------------------------------------
 * MOB helper (GBObjects backend)
 * -------------------------------------------------------------------------- */

/* Define a guest-backed MOB over the pages of `data` (page aligned DMA).  The
 * optional page table pages are allocated into `pt_out` and must stay alive
 * until the MOB is destroyed. */
static int svga3d_mob_define(const pdv_dma_buffer_t* data, pdv_dma_buffer_t* pt_out,
                             uint32_t mobid) {
    if (!pdv_dma_is_valid(data)) return 0;
    memset(pt_out, 0, sizeof(*pt_out));
    unsigned int num_pages = (unsigned int)((data->size + 4095U) / 4096U);
    if (num_pages == 0U) return 0;

    unsigned int pt_pages = 0U;
    unsigned int num_l1 = 0U;
    unsigned int depth = SVGA3D_MOBFMT_PT64_0;
    if (num_pages > 1U) {
        if (num_pages <= 512U) {
            pt_pages = 1U;
            depth = SVGA3D_MOBFMT_PT64_1;
        } else {
            num_l1 = (num_pages + 511U) / 512U;
            if (num_l1 > 512U) return 0;
            pt_pages = num_l1 + 1U;
            depth = SVGA3D_MOBFMT_PT64_2;
        }
    }

    uint64_t base_ppn = (uint64_t)(data->phys >> 12);
    uint64_t root_ppn = base_ppn;
    if (pt_pages > 0U) {
        if (g_kapi->dma_alloc((size_t)pt_pages * 4096U, PDV_DMA_BIT_MASK(64),
                              PDV_PAGE_SIZE, pt_out) != 0 ||
            !pdv_dma_is_valid(pt_out)) {
            return 0;
        }
        svga_zero_dma(pt_out, (size_t)pt_pages * 4096U);
        volatile uint64_t* entries = (volatile uint64_t*)pt_out->virt;
        for (unsigned int p = 0U; p < num_pages; p++) {
            entries[p] = base_ppn + (uint64_t)p;
        }
        uint64_t pt_ppn_base = (uint64_t)(pt_out->phys >> 12);
        if (depth == SVGA3D_MOBFMT_PT64_1) {
            root_ppn = pt_ppn_base;
        } else {
            size_t l0_off = (size_t)num_l1 * 512U;
            for (unsigned int k = 0U; k < num_l1; k++) {
                entries[l0_off + k] = pt_ppn_base + (uint64_t)k;
            }
            root_ppn = pt_ppn_base + (uint64_t)num_l1;
        }
        g_kapi->dma_sync_for_device(pt_out);
    }

    if (!svga3d_emit_define_gb_mob64(mobid, depth, root_ppn, (size_t)num_pages * 4096U)) {
        if (pdv_dma_is_valid(pt_out)) {
            g_kapi->dma_free(pt_out);
            memset(pt_out, 0, sizeof(*pt_out));
        }
        return 0;
    }
    return 1;
}

/* --------------------------------------------------------------------------
 * Legacy GMR2 transport (staging pool mapped as one GMR)
 * -------------------------------------------------------------------------- */

static int svga3d_gmr_setup(void) {
    g_s3d_gmr_id = g_screen_obj_active ? 1U : 0U;
    if (g_gmr_max_ids > 0U && g_s3d_gmr_id >= g_gmr_max_ids) return 0;
    unsigned int num_pages = SVGA3D_STAGE_BYTES / 4096U;
    if (g_gmrs_max_pages > 0U && num_pages > g_gmrs_max_pages) return 0;

    memset(&g_s3d_stage_dma, 0, sizeof(g_s3d_stage_dma));
    if (g_kapi->dma_alloc(SVGA3D_STAGE_BYTES, PDV_DMA_BIT_MASK(64),
                          PDV_PAGE_SIZE, &g_s3d_stage_dma) != 0 ||
        !pdv_dma_is_valid(&g_s3d_stage_dma)) {
        return 0;
    }
    svga_zero_dma(&g_s3d_stage_dma, SVGA3D_STAGE_BYTES);

    uint32_t def[3];
    def[0] = SVGA_CMD_DEFINE_GMR2;
    def[1] = g_s3d_gmr_id;
    def[2] = num_pages;
    if (!svga3d_submit(def, 3U)) return 0;

    uint64_t base_ppn = (uint64_t)(g_s3d_stage_dma.phys >> 12);
    int use_ppn64 = ((base_ppn + (uint64_t)num_pages - 1ULL) > 0xFFFFFFFFULL);
    uint32_t remap[160];
    for (unsigned int off = 0U; off < num_pages;) {
        unsigned int chunk = num_pages - off;
        if (chunk > 64U) chunk = 64U;
        remap[0] = SVGA_CMD_REMAP_GMR2;
        remap[1] = g_s3d_gmr_id;
        remap[2] = use_ppn64 ? SVGA_REMAP_GMR2_PPN64 : SVGA_REMAP_GMR2_PPN32;
        remap[3] = off;
        remap[4] = chunk;
        unsigned int w = 5U;
        for (unsigned int p = 0U; p < chunk; p++) {
            uint64_t ppn = base_ppn + (uint64_t)off + (uint64_t)p;
            if (use_ppn64) {
                remap[w++] = (uint32_t)(ppn & 0xFFFFFFFFULL);
                remap[w++] = (uint32_t)(ppn >> 32);
            } else {
                remap[w++] = (uint32_t)ppn;
            }
        }
        if (!svga3d_submit(remap, w)) return 0;
        off += chunk;
    }
    g_kapi->dma_sync_for_device(&g_s3d_stage_dma);
    return 1;
}

/* --------------------------------------------------------------------------
 * Surface allocation / release
 * -------------------------------------------------------------------------- */

static int svga3d_alloc_slot(void) {
    for (int i = 0; i < SVGA3D_MAX_SURFACES; i++) {
        if (!g_s3d_surfaces[i].in_use) return i;
    }
    return -1;
}

/* Lowest surface id that is not used by a live surface. */
static uint32_t svga3d_alloc_sid(void) {
    for (uint32_t sid = 1U; sid < SVGA3D_SID_LIMIT; sid++) {
        int used = 0;
        for (int i = 0; i < SVGA3D_MAX_SURFACES; i++) {
            if (g_s3d_surfaces[i].in_use && g_s3d_surfaces[i].sid == sid) {
                used = 1;
                break;
            }
        }
        if (!used) return sid;
    }
    return 0U;
}

/* Lowest MOB id (1..240, within the 4 KiB MOB OTable) not held by a live object. */
static uint32_t svga3d_alloc_mobid(void) {
    for (uint32_t mobid = 1U; mobid < 240U; mobid++) {
        int used = (g_s3d_ctx_mobid == mobid) ? 1 : 0;
        for (int i = 0; !used && i < SVGA3D_SHID_COUNT; i++) {
            if (g_s3d_shader_mobs[i].mobid == mobid) used = 1;
        }
        for (int i = 0; !used && i < SVGA3D_MAX_SURFACES; i++) {
            if (g_s3d_surfaces[i].in_use && g_s3d_surfaces[i].mobid == mobid) used = 1;
        }
        if (!used) return mobid;
    }
    return 0U;
}

static int svga3d_surface_alloc(int w, int h, uint32_t format, uint32_t flags,
                                int is_back, int exported) {
    int max_w = (format == SVGA3D_BUFFER) ? SVGA3D_MAX_BUFFER_BYTES : SVGA3D_MAX_DIMENSION;
    if (w <= 0 || h <= 0 || w > max_w || h > SVGA3D_MAX_DIMENSION) return -1;
    int slot = svga3d_alloc_slot();
    if (slot < 0) return -1;

    svga3d_surface_t* s = &g_s3d_surfaces[slot];
    memset(s, 0, sizeof(*s));
    s->in_use = 1;
    s->exported = exported ? 1 : 0;
    s->sid = svga3d_alloc_sid();
    if (s->sid == 0U) {
        memset(s, 0, sizeof(*s));
        return -1;
    }
    s->width = w;
    s->height = h;
    s->format = format;
    s->pitch = (format == SVGA3D_BUFFER) ? (uint32_t)w : ((uint32_t)w * 4U);

    if (g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS) {
        s->is_gb = 1;
        size_t bytes = (size_t)s->pitch * (size_t)(unsigned int)h;
        size_t alloc_bytes = (bytes + 4095U) & ~(size_t)4095U;
        if (g_otable_dma.size == 0U) { /* GBObjects requires the OTable pages */
            memset(s, 0, sizeof(*s));
            return -1;
        }
        if (g_kapi->dma_alloc(alloc_bytes, PDV_DMA_BIT_MASK(64), PDV_PAGE_SIZE, &s->buf) != 0 ||
            !pdv_dma_is_valid(&s->buf)) {
            memset(s, 0, sizeof(*s));
            return -1;
        }
        svga_zero_dma(&s->buf, alloc_bytes);
        s->mobid = svga3d_alloc_mobid();
        if (s->mobid == 0U || !svga3d_mob_define(&s->buf, &s->pt, s->mobid)) {
            if (pdv_dma_is_valid(&s->buf)) g_kapi->dma_free(&s->buf);
            memset(s, 0, sizeof(*s));
            return -1;
        }
        if (!svga3d_emit_define_gb_surface(s->sid, flags, format, w, h) ||
            !svga3d_emit_bind_gb_surface(s->sid, s->mobid)) {
            memset(s, 0, sizeof(*s));
            return -1;
        }
    } else {
        if (!svga3d_emit_define_surface_legacy(s->sid, flags, format, w, h)) {
            memset(s, 0, sizeof(*s));
            return -1;
        }
    }

    if (is_back) {
        g_s3d_back_handle = slot + 1;
        g_s3d_back_sid = s->sid;
    }
    return slot;
}

static void svga3d_surface_free(int slot) {
    if (slot < 0 || slot >= SVGA3D_MAX_SURFACES) return;
    svga3d_surface_t* s = &g_s3d_surfaces[slot];
    if (!s->in_use) return;

    int emit_ok = svga3d_resource_ok();
    if (emit_ok) {
        if (s->is_gb) {
            /* Wait for prior work before freeing guest pages the GPU may read. */
            (void)svga3d_emit_fence_wait();
            if (g_s3d_faulted) emit_ok = 0;
        }
        if (emit_ok) {
            if (s->is_gb) {
                (void)svga3d_emit_destroy_gb_surface(s->sid);
                (void)svga3d_emit_destroy_gb_mob(s->mobid);
            } else {
                (void)svga3d_emit_destroy_surface_legacy(s->sid);
            }
        }
    }
    if (s->is_gb) {
        if (pdv_dma_is_valid(&s->pt)) g_kapi->dma_free(&s->pt);
        if (pdv_dma_is_valid(&s->buf)) g_kapi->dma_free(&s->buf);
    }
    uint32_t sid = s->sid;
    int was_back = (g_s3d_back_handle == slot + 1) ? 1 : 0;
    memset(s, 0, sizeof(*s));
    if (slot < 64) g_s3d_inflight &= ~((uint64_t)1ULL << slot);
    if (was_back) {
        g_s3d_back_handle = 0;
        g_s3d_back_sid = 0;
    }
    if (g_s3d_rt_sid == sid) {
        g_s3d_rt_sid = 0;
        g_s3d_rt_w = 0;
        g_s3d_rt_h = 0;
    }
    if (g_s3d_mask_slot == slot) g_s3d_mask_slot = -1;
    if (g_s3d_blur_a_slot == slot) {
        g_s3d_blur_a_slot = -1;
        g_s3d_blur_w = 0;
        g_s3d_blur_h = 0;
    }
    if (g_s3d_blur_b_slot == slot) {
        g_s3d_blur_b_slot = -1;
        g_s3d_blur_w = 0;
        g_s3d_blur_h = 0;
    }
    if (g_s3d_vb_slot == slot) {
        g_s3d_vb_slot = -1;
        g_s3d_vb_sid = 0U;
    }
    if (g_s3d_st_bound && g_s3d_st_sid == sid) {
        /* The scanned-out surface is gone: put ST0 back on the framebuffer. */
        if (g_stdu_active && g_fifo_ready && g_active && !g_s3d_faulted) {
            (void)svga3d_emit_bind_st(0U, 0U);
            (void)svga3d_emit_update_st(0U, 0, 0, g_width, g_height);
        }
        g_s3d_st_bound = 0;
        g_s3d_st_sid = 0U;
    }
    /* The ping-pong pair belongs to the back buffer; release it with it. */
    if (was_back) svga3d_blur_destroy();
}

/* --------------------------------------------------------------------------
 * 64x64 procedural corner-mask / crystal-highlight atlas
 * -------------------------------------------------------------------------- */

/* Anti-aliased quarter-disc coverage for the top-left corner of a 16x16 tile.
 * `u`/`v` are tile-local texel indices (0 = outermost row/column). */
static uint32_t svga3d_corner_alpha(int u, int v, int r) {
    const int q = 16; /* sub-texel units per texel (Q4) */
    int cx = r * q, cy = r * q;
    int px = u * q + q / 2, py = v * q + q / 2;
    int dx = cx - px, dy = cy - py;
    if (dx <= 0 || dy <= 0) return 255U;
    uint32_t d2 = (uint32_t)(dx * dx + dy * dy);
    uint32_t d = svga3d_isqrt32(d2);
    int r16 = r * q;
    int t = (int)(((int)r16 - (int)d) * 255) / q;
    int a = t + 127;
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    return (uint32_t)a;
}

/* One texel of the atlas: 0xAARRGGBB, R = crystal highlight, A = corner mask. */
static uint32_t svga3d_mask_pixel(int x, int y) {
    uint32_t hl = 0U;
    uint32_t mask = 255U;
    if (y < 16) {
        hl = (uint32_t)(255 - (y * 255) / 15);
        if (x < 16) {
            mask = svga3d_corner_alpha(x, y, SVGA3D_MASK_CORNER_R);
        } else if (x < 32) {
            mask = svga3d_corner_alpha(31 - x, y, SVGA3D_MASK_CORNER_R);
        }
    }
    return (mask << 24) | (hl << 16);
}

/* Texel ranges (inclusive) of the five atlas regions. */
static const uint8_t g_s3d_mask_regions[SVGA3D_MASK_REGION_CNT][4] = {
    {  0,  0, 15, 15 }, /* SVGA3D_MASK_TL     */
    { 16,  0, 31, 15 }, /* SVGA3D_MASK_TR     */
    { 32,  0, 47, 15 }, /* SVGA3D_MASK_TOPMID */
    { 48,  0, 63, 15 }, /* SVGA3D_MASK_SQTOP  */
    {  0, 16, 63, 63 }, /* SVGA3D_MASK_BODY   */
};

/* UV rectangle (texel centres) of an atlas region, as binary32 bit patterns. */
static void svga3d_mask_uv(int region, uint32_t* m0, uint32_t* n0,
                           uint32_t* m1, uint32_t* n1) {
    const uint32_t dim2 = SVGA3D_MASK_DIM * 2U;
    if (region < 0 || region >= SVGA3D_MASK_REGION_CNT) region = SVGA3D_MASK_BODY;
    const uint8_t* rg = g_s3d_mask_regions[region];
    *m0 = svga3d_f32_ratio_q16((uint32_t)rg[0] * 2U + 1U, dim2);
    *n0 = svga3d_f32_ratio_q16((uint32_t)rg[1] * 2U + 1U, dim2);
    *m1 = svga3d_f32_ratio_q16((uint32_t)rg[2] * 2U + 1U, dim2);
    *n1 = svga3d_f32_ratio_q16((uint32_t)rg[3] * 2U + 1U, dim2);
}

static int svga3d_mask_init(void) {
    if (g_s3d_mask_slot >= 0) return 1;
    uint32_t flags = SVGA3D_SURFACE_HINT_TEXTURE | SVGA3D_SURFACE_HINT_DYNAMIC;
    int slot = svga3d_surface_alloc(SVGA3D_MASK_DIM, SVGA3D_MASK_DIM,
                                    SVGA3D_A8R8G8B8, flags, 0, 0);
    if (slot < 0) return 0;
    pdv_dma_buffer_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (g_kapi->dma_alloc(SVGA3D_MASK_BYTES, PDV_DMA_BIT_MASK(64),
                          PDV_PAGE_SIZE, &tmp) != 0 ||
        !pdv_dma_is_valid(&tmp)) {
        svga3d_surface_free(slot);
        return 0;
    }
    uint32_t* px = (uint32_t*)tmp.virt;
    for (int y = 0; y < SVGA3D_MASK_DIM; y++) {
        for (int x = 0; x < SVGA3D_MASK_DIM; x++) {
            px[y * SVGA3D_MASK_DIM + x] = svga3d_mask_pixel(x, y);
        }
    }
    g_kapi->dma_sync_for_device(&tmp);
    int ok = svga3d_upload_rect_internal(slot, 0, 0, tmp.virt,
                                         SVGA3D_MASK_DIM * 4,
                                         SVGA3D_MASK_DIM, SVGA3D_MASK_DIM);
    g_kapi->dma_free(&tmp);
    if (!ok) {
        svga3d_surface_free(slot);
        return 0;
    }
    g_s3d_mask_slot = slot;
    return 1;
}

/* --------------------------------------------------------------------------
 * Blur ping-pong surfaces (half resolution, driver internal)
 * -------------------------------------------------------------------------- */

static void svga3d_blur_destroy(void) {
    if (g_s3d_blur_a_slot >= 0) svga3d_surface_free(g_s3d_blur_a_slot);
    if (g_s3d_blur_b_slot >= 0) svga3d_surface_free(g_s3d_blur_b_slot);
    g_s3d_blur_a_slot = -1;
    g_s3d_blur_b_slot = -1;
    g_s3d_blur_w = 0U;
    g_s3d_blur_h = 0U;
}

static int svga3d_blur_ensure(int rt_w, int rt_h) {
    if (rt_w <= 1 || rt_h <= 1) return 0;
    uint32_t bw = ((uint32_t)rt_w + 1U) >> 1;
    uint32_t bh = ((uint32_t)rt_h + 1U) >> 1;
    if (g_s3d_blur_a_slot >= 0 && g_s3d_blur_b_slot >= 0 &&
        g_s3d_blur_w == bw && g_s3d_blur_h == bh) {
        return 1;
    }
    svga3d_blur_destroy();
    uint32_t flags = SVGA3D_SURFACE_HINT_RENDERTARGET | SVGA3D_SURFACE_HINT_TEXTURE |
                     SVGA3D_SURFACE_HINT_DYNAMIC | SVGA3D_SURFACE_HINT_RT_LOCKABLE;
    int a = svga3d_surface_alloc((int)bw, (int)bh, SVGA3D_X8R8G8B8, flags, 0, 0);
    if (a < 0) return 0;
    int b = svga3d_surface_alloc((int)bw, (int)bh, SVGA3D_X8R8G8B8, flags, 0, 0);
    if (b < 0) {
        svga3d_surface_free(a);
        return 0;
    }
    g_s3d_blur_a_slot = a;
    g_s3d_blur_b_slot = b;
    g_s3d_blur_w = bw;
    g_s3d_blur_h = bh;
    return 1;
}

/* --------------------------------------------------------------------------
 * Vertex buffer upload + quad drawing
 * -------------------------------------------------------------------------- */

static int svga3d_stage_vb_reserve(size_t bytes, size_t* out_offset) {
    if (!pdv_dma_is_valid(&g_s3d_stage_dma) || bytes > SVGA3D_STAGE_VB_SIZE) return 0;
    if (g_s3d_vb_used + bytes > SVGA3D_STAGE_VB_SIZE) {
        if (!svga3d_emit_fence_wait()) return 0;
        g_s3d_vb_used = 0U;
    }
    *out_offset = SVGA3D_STAGE_VB_BASE + g_s3d_vb_used;
    g_s3d_vb_used += (bytes + 15U) & ~(size_t)15U;
    return 1;
}

/* Stage one quad's vertices and return the byte offset the draw must read
 * them from inside the vertex buffer surface. */
static int svga3d_vb_upload(const uint32_t* data, size_t bytes, uint32_t* out_offset) {
    if (out_offset) *out_offset = 0U;
    if (g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS) {
        if (g_s3d_vb_slot < 0) return 0;
        svga3d_surface_t* vb = &g_s3d_surfaces[g_s3d_vb_slot];
        if (!vb->in_use || !pdv_dma_is_valid(&vb->buf)) return 0;
        /* The GB vertex buffer is a ring of SVGA3D_VB_SLOTS 192-byte slots
         * inside one SVGA3D_BUFFER surface.  Wrapping the ring drains the
         * FIFO first so no queued draw can observe a slot being reused. */
        if (bytes > (size_t)vb->pitch) return 0;
        if (g_s3d_vb_used + bytes > (size_t)vb->pitch) {
            if (!svga3d_emit_fence_wait()) return 0;
            g_s3d_vb_used = 0U;
        }
        size_t offset = g_s3d_vb_used;
        memcpy((unsigned char*)vb->buf.virt + offset, data, bytes);
        g_s3d_vb_used += (bytes + 15U) & ~(size_t)15U;
        g_kapi->dma_sync_for_device(&vb->buf);
        if (!svga3d_emit_update_gb_image(vb->sid, (int)offset, 0, (int)bytes, 1)) {
            return 0;
        }
        if (out_offset) *out_offset = (uint32_t)offset;
        return 1;
    }
    size_t offset = 0U;
    if (!svga3d_stage_vb_reserve(bytes, &offset)) return 0;
    memcpy((unsigned char*)g_s3d_stage_dma.virt + offset, data, bytes);
    g_kapi->dma_sync_for_device(&g_s3d_stage_dma);
    return svga3d_emit_surface_dma(g_s3d_gmr_id, (uint32_t)offset, SVGA3D_VB_PITCH,
                                   g_s3d_vb_sid, SVGA3D_WRITE_HOST_VRAM,
                                   (int)SVGA3D_VB_BYTES, 1, SVGA3D_VB_BYTES);
}

/* Four-vertex triangle strip; each vertex is 12 DWORD = 48 bytes:
 * pos xyzw, colour rgba, texcoord0 uv, texcoord1 uv. */
static void svga3d_build_vb(uint32_t* vb, int x0, int y0, int x1, int y1,
                            const uint32_t color[4],
                            uint32_t u0, uint32_t v0, uint32_t u1, uint32_t v1,
                            uint32_t m0, uint32_t n0, uint32_t m1, uint32_t n1) {
    const int px[4] = { x0, x1, x0, x1 };
    const int py[4] = { y0, y0, y1, y1 };
    const uint32_t pu[4] = { u0, u1, u0, u1 };
    const uint32_t pv[4] = { v0, v0, v1, v1 };
    const uint32_t pm[4] = { m0, m1, m0, m1 };
    const uint32_t pn[4] = { n0, n0, n1, n1 };
    uint32_t one = svga3d_f32_from_i32(1);
    for (int i = 0; i < SVGA3D_VB_COUNT; i++) {
        uint32_t* v = vb + i * 12;
        v[0] = svga3d_f32_from_i32(px[i]);
        v[1] = svga3d_f32_from_i32(py[i]);
        v[2] = 0U;
        v[3] = one;
        v[4] = color[0];
        v[5] = color[1];
        v[6] = color[2];
        v[7] = color[3];
        v[8] = pu[i];
        v[9] = pv[i];
        v[10] = pm[i];
        v[11] = pn[i];
    }
}

static int svga3d_bind_rt(uint32_t sid, int w, int h) {
    if (w <= 0 || h <= 0) return 0;
    uint32_t words[10];
    words[0] = SVGA3D_CMD_SETRENDERTARGET;
    words[1] = 20U;
    words[2] = SVGA3D_CID;
    words[3] = SVGA3D_RT_COLOR0;
    words[4] = sid;
    words[5] = 0U;
    words[6] = 0U;
    if (!svga3d_submit(words, 7U)) return 0;

    words[0] = SVGA3D_CMD_SETVIEWPORT;
    words[1] = 20U;
    words[2] = SVGA3D_CID;
    words[3] = 0U;
    words[4] = 0U;
    words[5] = (uint32_t)w;
    words[6] = (uint32_t)h;
    if (!svga3d_submit(words, 7U)) return 0;

    words[0] = SVGA3D_CMD_SETZRANGE;
    words[1] = 12U;
    words[2] = SVGA3D_CID;
    words[3] = 0U;                     /* zRange.min = 0.0f */
    words[4] = svga3d_f32_from_i32(1); /* zRange.max = 1.0f */
    if (!svga3d_submit(words, 5U)) return 0;

    words[0] = SVGA3D_CMD_SETSCISSORRECT;
    words[1] = 20U;
    words[2] = SVGA3D_CID;
    words[3] = 0U;
    words[4] = 0U;
    words[5] = (uint32_t)w;
    words[6] = (uint32_t)h;
    if (!svga3d_submit(words, 7U)) return 0;

    /* Orthographic pixel-to-NDC transform for the legacy SVGA3D/D3D9
     * rasterizer.  Unlike D3D11, the SVGA3D device evaluates attributes at
     * *integer* pixel centres: Mesa's svga driver documents "the svga/d3d9
     * convention is that pixel centers are at integer coordinates" and biases
     * GL screen-space vertices by (-0.5,-0.5) to compensate.  The integer
     * coordinates emitted by svga3d_build_vb() are vertex indices, so the
     * projection has to put vertex x on screen pixel coordinate (x - 0.5):
     *   ndc_x = 2x/w - (w+1)/w      ndc_y = (h+1)/h - 2y/h
     * With the pixel-edge mapping (2x/w - 1) every attribute fetch lands half
     * a pixel/texel to the right and below.  Self-test stages 1 and 2 still
     * pass (their samples are far from the geometric boundaries) but stage 3
     * reads a half-texel-shifted blur edge.  v26A451c reverted this half-pixel
     * shift on the false premise that SVGA3D used half-integer centres, which
     * is the root cause of the stage3 "blur not applied" fallback. */
    uint32_t c0[4] = { svga3d_f32_div(2U, (uint32_t)w), 0U, 0U,
                       svga3d_f32_div((uint32_t)w + 1U, (uint32_t)w) | 0x80000000U };
    uint32_t c1[4] = { 0U, svga3d_f32_div(2U, (uint32_t)h) | 0x80000000U, 0U,
                       svga3d_f32_div((uint32_t)h + 1U, (uint32_t)h) };
    uint32_t c2[4] = { 0U, 0U, 0U, 0U };
    uint32_t c3[4] = { 0U, 0U, 0U, svga3d_f32_from_i32(1) };
    if (!svga3d_emit_set_const(0U, SVGA3D_SHADERTYPE_VS, c0)) return 0;
    if (!svga3d_emit_set_const(1U, SVGA3D_SHADERTYPE_VS, c1)) return 0;
    if (!svga3d_emit_set_const(2U, SVGA3D_SHADERTYPE_VS, c2)) return 0;
    if (!svga3d_emit_set_const(3U, SVGA3D_SHADERTYPE_VS, c3)) return 0;

    g_s3d_rt_sid = sid;
    g_s3d_rt_w = w;
    g_s3d_rt_h = h;
    return 1;
}

/* ---- guest-write ordering against queued GPU work ------------------------- */

/* Mark the surface owning `sid` as referenced by FIFO work that has not been
 * fenced yet.  Guest writes into its MOB must drain the FIFO first. */
static void svga3d_mark_inflight_sid(uint32_t sid) {
    if (sid == 0U) return;
    for (int i = 0; i < SVGA3D_MAX_SURFACES && i < 64; i++) {
        if (g_s3d_surfaces[i].in_use && g_s3d_surfaces[i].sid == sid) {
            g_s3d_inflight |= (uint64_t)1ULL << i;
            return;
        }
    }
}

/* Called before the guest writes a surface's backing pages: a pending draw
 * could still be reading them, so fence first when the slot is in flight. */
static int svga3d_surface_drain_if_inflight(int slot) {
    if (slot < 0 || slot >= SVGA3D_MAX_SURFACES || slot >= 64) return 1;
    if ((g_s3d_inflight & ((uint64_t)1ULL << slot)) == 0ULL) return 1;
    return svga3d_emit_fence_wait();
}

static void svga3d_surface_mark_inflight(int slot) {
    if (slot >= 0 && slot < SVGA3D_MAX_SURFACES && slot < 64) {
        g_s3d_inflight |= (uint64_t)1ULL << slot;
    }
}

/* Generic screen-space quad draw into the currently bound render target. */
static void svga3d_draw_quad_ex(int x0, int y0, int x1, int y1, uint32_t ps_shid,
                                uint32_t tex0, uint32_t u0, uint32_t v0, uint32_t u1, uint32_t v1,
                                uint32_t tex1, uint32_t m0, uint32_t n0, uint32_t m1, uint32_t n1,
                                const uint32_t color[4], const uint32_t c0[4],
                                const uint32_t c1[4], uint32_t blend) {
    if (!svga3d_resource_ok()) return;
    if (!g_s3d_frame_open && !g_s3d_selftesting) return;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }

    uint32_t vb[SVGA3D_VB_COUNT * 12];
    svga3d_build_vb(vb, x0, y0, x1, y1, color, u0, v0, u1, v1, m0, n0, m1, n1);
    uint32_t vb_offset = 0U;
    if (!svga3d_vb_upload(vb, SVGA3D_VB_BYTES, &vb_offset)) return;

    uint32_t ts[6];
    unsigned int nts = 0U;
    if (tex0 != 0U) {
        ts[nts++] = 0U; /* stage 0 */
        ts[nts++] = SVGA3D_TS_BIND_TEXTURE;
        ts[nts++] = tex0;
    }
    if (tex1 != 0U) {
        ts[nts++] = 1U; /* stage 1 */
        ts[nts++] = SVGA3D_TS_BIND_TEXTURE;
        ts[nts++] = tex1;
    }
    if (nts > 0U) {
        if (!svga3d_emit_texture_states(ts, nts / 3U)) return;
    }
    if (!svga3d_emit_set_shader(SVGA3D_SHADERTYPE_PS, ps_shid)) return;
    if (c0) {
        if (!svga3d_emit_set_const(0U, SVGA3D_SHADERTYPE_PS, c0)) return;
    }
    if (c1) {
        if (!svga3d_emit_set_const(1U, SVGA3D_SHADERTYPE_PS, c1)) return;
    }
    uint32_t rs[2];
    rs[0] = SVGA3D_RS_BLENDENABLE;
    rs[1] = blend ? 1U : 0U;
    if (!svga3d_emit_render_states(rs, 1U)) return;

    /* The draw reads its textures and writes the bound render target; both
     * must not be overwritten from the guest until a fence completes. */
    svga3d_mark_inflight_sid(tex0);
    svga3d_mark_inflight_sid(tex1);
    svga3d_mark_inflight_sid(g_s3d_rt_sid);
    (void)svga3d_emit_draw_strip(g_s3d_vb_sid, vb_offset);
}

/* --------------------------------------------------------------------------
 * Incremental upload / readback (legacy GMR2 + GBObjects MOB)
 * -------------------------------------------------------------------------- */

/* Copy one row of 32bpp pixels; for X8R8G8B8 surfaces the (undefined) alpha
 * byte is forced to 0xFF so hardware texture sampling always yields alpha 1. */
static void svga3d_copy_row(unsigned char* dst, const unsigned char* src,
                            uint32_t pixels, int force_opaque) {
    if (!force_opaque) {
        memcpy(dst, src, (size_t)pixels * 4U);
        return;
    }
    for (uint32_t i = 0U; i < pixels; i++) {
        uint32_t v;
        memcpy(&v, src + (size_t)i * 4U, 4U);
        v |= 0xFF000000U;
        memcpy(dst + (size_t)i * 4U, &v, 4U);
    }
}

static int svga3d_upload_rect_internal(int slot, int dx, int dy,
                                       const void* src, int src_pitch, int w, int h) {
    if (slot < 0 || slot >= SVGA3D_MAX_SURFACES) return 0;
    svga3d_surface_t* s = &g_s3d_surfaces[slot];
    if (!s->in_use || !svga3d_resource_ok()) return 0;
    if (!src || w <= 0 || h <= 0 || src_pitch <= 0) return 0;
    if (dx < 0 || dy < 0 || dx + w > s->width || dy + h > s->height) return 0;
    int force_opaque = (s->format == SVGA3D_X8R8G8B8) ? 1 : 0;

    if (s->is_gb) {
        if (!pdv_dma_is_valid(&s->buf)) return 0;
        if (!svga3d_surface_drain_if_inflight(slot)) return 0;
        unsigned char* dst = (unsigned char*)s->buf.virt;
        for (int r = 0; r < h; r++) {
            unsigned char* drow = dst + (size_t)(unsigned int)(dy + r) * (size_t)s->pitch +
                                 (size_t)(unsigned int)dx * 4U;
            const unsigned char* srow = (const unsigned char*)src +
                                        (size_t)(unsigned int)r * (size_t)(unsigned int)src_pitch;
            svga3d_copy_row(drow, srow, (uint32_t)w, force_opaque);
        }
        g_kapi->dma_sync_for_device(&s->buf);
        if (!svga3d_emit_update_gb_image(s->sid, dx, dy, w, h)) return 0;
        svga3d_surface_mark_inflight(slot);
        return 1;
    }

    /* Legacy: stage the rect through the GMR2 pool, define a scratch surface
     * of the exact dirty-rect size, DMA it up and copy it into place. */
    unsigned int row_bytes = (unsigned int)w * 4U;
    if (row_bytes == 0U || row_bytes > SVGA3D_STAGE_BAND) return 0;
    int max_rows = (int)(SVGA3D_STAGE_BAND / row_bytes);
    if (max_rows < 1) return 0;
    uint32_t scratch_flags = SVGA3D_SURFACE_HINT_DYNAMIC | SVGA3D_SURFACE_HINT_TEXTURE;
    for (int row = 0; row < h; row += max_rows) {
        int rows = h - row;
        if (rows > max_rows) rows = max_rows;
        unsigned char* stage = (unsigned char*)g_s3d_stage_dma.virt;
        for (int r = 0; r < rows; r++) {
            const unsigned char* srow = (const unsigned char*)src +
                                        (size_t)(unsigned int)(row + r) * (size_t)(unsigned int)src_pitch;
            svga3d_copy_row(stage + (size_t)(unsigned int)r * (size_t)row_bytes,
                            srow, (uint32_t)w, force_opaque);
        }
        g_kapi->dma_sync_for_device(&g_s3d_stage_dma);

        uint32_t scratch_sid = svga3d_alloc_sid();
        if (scratch_sid == 0U) return 0;
        if (!svga3d_emit_define_surface_legacy(scratch_sid, scratch_flags, s->format, w, rows)) return 0;
        if (!svga3d_emit_surface_dma(g_s3d_gmr_id, 0U, row_bytes, scratch_sid,
                                     SVGA3D_WRITE_HOST_VRAM, w, rows, row_bytes)) return 0;
        if (!svga3d_emit_surface_copy(scratch_sid, s->sid, 0, 0, dx, dy + row, w, rows)) return 0;
        if (!svga3d_emit_destroy_surface_legacy(scratch_sid)) return 0;
        /* Bounded wait keeps the staging band reusable and the queue shallow. */
        if (!svga3d_emit_fence_wait()) return 0;
    }
    return 1;
}

static int svga3d_readback_internal(int slot, void* dst, int dst_pitch) {
    if (slot < 0 || slot >= SVGA3D_MAX_SURFACES) return 0;
    svga3d_surface_t* s = &g_s3d_surfaces[slot];
    if (!s->in_use || !svga3d_resource_ok() || !dst || dst_pitch <= 0) return 0;

    if (s->is_gb) {
        if (!pdv_dma_is_valid(&s->buf)) return 0;
        if (!svga3d_emit_readback_gb_image(s->sid)) return 0;
        if (!svga3d_emit_fence_wait()) return 0;
        g_kapi->dma_sync_for_cpu(&s->buf);
        const unsigned char* src = (const unsigned char*)s->buf.virt;
        for (int r = 0; r < s->height; r++) {
            memcpy((unsigned char*)dst + (size_t)(unsigned int)r * (size_t)(unsigned int)dst_pitch,
                   src + (size_t)(unsigned int)r * (size_t)s->pitch,
                   (size_t)s->pitch);
        }
        /* READBACK_GB_IMAGE flushes the rendered content into the guest pages;
         * pair it with an update of the same image so the device may reference
         * the surface again (rendering or sampling) afterwards. */
        if (!svga3d_emit_update_gb_image(s->sid, 0, 0, s->width, s->height)) return 0;
        svga3d_surface_mark_inflight(slot);
        return 1;
    }

    /* Legacy: copy into a scratch surface, DMA it down into the GMR pool. */
    unsigned int row_bytes = s->pitch;
    if (row_bytes == 0U || row_bytes > SVGA3D_STAGE_BAND) return 0;
    int max_rows = (int)(SVGA3D_STAGE_BAND / row_bytes);
    if (max_rows < 1) return 0;
    uint32_t scratch_flags = SVGA3D_SURFACE_HINT_DYNAMIC;
    for (int row = 0; row < s->height; row += max_rows) {
        int rows = s->height - row;
        if (rows > max_rows) rows = max_rows;
        uint32_t scratch_sid = svga3d_alloc_sid();
        if (scratch_sid == 0U) return 0;
        if (!svga3d_emit_define_surface_legacy(scratch_sid, scratch_flags, s->format, s->width, rows)) return 0;
        if (!svga3d_emit_surface_copy(s->sid, scratch_sid, 0, row, 0, 0, s->width, rows)) return 0;
        if (!svga3d_emit_surface_dma(g_s3d_gmr_id, 0U, row_bytes, scratch_sid,
                                     SVGA3D_READ_HOST_VRAM, s->width, rows, row_bytes)) return 0;
        if (!svga3d_emit_destroy_surface_legacy(scratch_sid)) return 0;
        if (!svga3d_emit_fence_wait()) return 0;
        g_kapi->dma_sync_for_cpu(&g_s3d_stage_dma);
        const unsigned char* stage = (const unsigned char*)g_s3d_stage_dma.virt;
        for (int r = 0; r < rows; r++) {
            memcpy((unsigned char*)dst + (size_t)(unsigned int)(row + r) * (size_t)(unsigned int)dst_pitch,
                   stage + (size_t)(unsigned int)r * (size_t)row_bytes,
                   (size_t)row_bytes);
        }
    }
    return 1;
}

/* --------------------------------------------------------------------------
 * Phase 6: real-time 4-pass crystal-glass blur pipeline
 * -------------------------------------------------------------------------- */

/* One ps_crystal_glass composite quad for dest sub-rect (rsx, rsy, rsw, rsh)
 * inside the expanded glass region [ex0.., ey0..] and mask atlas region. */
static int svga3d_glass_composite_quad(int rsx, int rsy, int rsw, int rsh,
                                       int ex0, int ey0, uint32_t hx0, uint32_t hy0,
                                       uint32_t bw, uint32_t bh,
                                       uint32_t blur_sid, uint32_t mask_sid,
                                       int mask_region,
                                       const uint32_t tint[4], const uint32_t hl[4]) {
    if (rsw <= 0 || rsh <= 0) return 1;
    uint32_t den_u = 2U * bw;
    uint32_t den_v = 2U * bh;
    /* full-res X maps to blur UV (2*hx0 + X - ex0) / (2*bw) */
    uint32_t u0 = svga3d_f32_ratio_q16(2U * hx0 + (uint32_t)(rsx - ex0), den_u);
    uint32_t v0 = svga3d_f32_ratio_q16(2U * hy0 + (uint32_t)(rsy - ey0), den_v);
    uint32_t u1 = svga3d_f32_ratio_q16(2U * hx0 + (uint32_t)(rsx + rsw - ex0), den_u);
    uint32_t v1 = svga3d_f32_ratio_q16(2U * hy0 + (uint32_t)(rsy + rsh - ey0), den_v);
    uint32_t m0, n0, m1, n1;
    svga3d_mask_uv(mask_region, &m0, &n0, &m1, &n1);
    svga3d_draw_quad_ex(rsx, rsy, rsx + rsw, rsy + rsh, SVGA3D_SHID_CRYSTAL,
                        blur_sid, u0, v0, u1, v1,
                        mask_sid, m0, n0, m1, n1,
                        tint, tint, hl, 1U);
    return svga3d_resource_ok();
}

/* 4-pass pipeline: Back RT -> 1/2 res BlurA -> H blur BlurB -> V blur BlurA
 * -> ps_crystal_glass composite back onto the render target. */
static int svga3d_crystal_glass_internal(int rt_slot, int x, int y, int w, int h,
                                         int corner_radius, uint32_t tint_argb,
                                         uint8_t blur_radius, uint8_t highlight_alpha) {
    if (rt_slot < 0 || rt_slot >= SVGA3D_MAX_SURFACES) return 0;
    svga3d_surface_t* rt = &g_s3d_surfaces[rt_slot];
    if (!rt->in_use || !svga3d_resource_ok()) return 0;
    if (w <= 0 || h <= 0) return 0;
    if (x < 0 || y < 0 || x + w > rt->width || y + h > rt->height) return 0;
    if (g_s3d_mask_slot < 0 || !g_s3d_surfaces[g_s3d_mask_slot].in_use) return 0;
    if (!svga3d_blur_ensure(rt->width, rt->height)) return 0;
    int aslot = g_s3d_blur_a_slot;
    int bslot = g_s3d_blur_b_slot;
    if (aslot < 0 || bslot < 0) return 0;
    svga3d_surface_t* ba = &g_s3d_surfaces[aslot];
    svga3d_surface_t* bb = &g_s3d_surfaces[bslot];
    uint32_t mask_sid = g_s3d_surfaces[g_s3d_mask_slot].sid;
    uint32_t bw = g_s3d_blur_w;
    uint32_t bh = g_s3d_blur_h;

    /* Expand the source region by the blur radius so the kernel never reads
     * stale backdrop; the composite only covers the requested glass rect. */
    uint32_t radius = (blur_radius == 0U) ? SVGA3D_BLUR_DEFAULT_RADIUS : (uint32_t)blur_radius;
    if (radius > 64U) radius = 64U;
    int exp = (int)radius;
    int ex0 = x - exp; if (ex0 < 0) ex0 = 0;
    int ey0 = y - exp; if (ey0 < 0) ey0 = 0;
    int ex1 = x + w + exp; if (ex1 > rt->width) ex1 = rt->width;
    int ey1 = y + h + exp; if (ey1 > rt->height) ey1 = rt->height;
    uint32_t hx0 = (uint32_t)ex0 >> 1;
    uint32_t hy0 = (uint32_t)ey0 >> 1;
    uint32_t hw = ((uint32_t)(ex1 - ex0) + 1U) >> 1;
    uint32_t hh = ((uint32_t)(ey1 - ey0) + 1U) >> 1;
    if (hw == 0U) hw = 1U;
    if (hh == 0U) hh = 1U;
    if (hx0 + hw > bw) hw = bw - hx0;
    if (hy0 + hh > bh) hh = bh - hy0;
    if (hw == 0U || hh == 0U) return 0;

    const uint32_t white[4] = { 0x3F800000U, 0x3F800000U, 0x3F800000U, 0x3F800000U };
    uint32_t prev_sid = g_s3d_rt_sid;
    int prev_w = g_s3d_rt_w;
    int prev_h = g_s3d_rt_h;

    /* Pass 0: downsample Back RT -> BlurA (1/2 resolution). */
    if (!svga3d_bind_rt(ba->sid, (int)bw, (int)bh)) return 0;
    uint32_t du0 = svga3d_f32_ratio_q16(hx0 * 2U, (uint32_t)rt->width);
    uint32_t dv0 = svga3d_f32_ratio_q16(hy0 * 2U, (uint32_t)rt->height);
    uint32_t du1 = svga3d_f32_ratio_q16((hx0 + hw) * 2U, (uint32_t)rt->width);
    uint32_t dv1 = svga3d_f32_ratio_q16((hy0 + hh) * 2U, (uint32_t)rt->height);
    svga3d_draw_quad_ex((int)hx0, (int)hy0, (int)(hx0 + hw), (int)(hy0 + hh),
                        SVGA3D_SHID_TEX, rt->sid, du0, dv0, du1, dv1,
                        0U, 0U, 0U, 0U, 0U, white, white, NULL, 0U);

    uint32_t bu0 = svga3d_f32_ratio_q16(hx0, bw);
    uint32_t bv0 = svga3d_f32_ratio_q16(hy0, bh);
    uint32_t bu1 = svga3d_f32_ratio_q16(hx0 + hw, bw);
    uint32_t bv1 = svga3d_f32_ratio_q16(hy0 + hh, bh);

    uint32_t weights[4];
    weights[0] = svga3d_f32_div(84U, 370U);  /* 0.2270270270 centre */
    weights[1] = svga3d_f32_div(117U, 370U); /* 0.3162162162 first ring */
    weights[2] = svga3d_f32_div(26U, 370U);  /* 0.0702702703 outer ring */
    weights[3] = 0U;

    /* Pass 1: horizontal blur BlurA -> BlurB. */
    uint32_t c0h[4];
    c0h[0] = svga3d_f32_div(3U * radius, 26U * bw);
    c0h[1] = 0U;
    c0h[2] = svga3d_f32_div(7U * radius, 26U * bw);
    c0h[3] = 0U;
    if (!svga3d_bind_rt(bb->sid, (int)bw, (int)bh)) return 0;
    svga3d_draw_quad_ex((int)hx0, (int)hy0, (int)(hx0 + hw), (int)(hy0 + hh),
                        SVGA3D_SHID_BLUR, ba->sid, bu0, bv0, bu1, bv1,
                        0U, 0U, 0U, 0U, 0U, white, c0h, weights, 0U);

    /* Pass 2: vertical blur BlurB -> BlurA. */
    uint32_t c0v[4];
    c0v[0] = 0U;
    c0v[1] = svga3d_f32_div(3U * radius, 26U * bh);
    c0v[2] = 0U;
    c0v[3] = svga3d_f32_div(7U * radius, 26U * bh);
    if (!svga3d_bind_rt(ba->sid, (int)bw, (int)bh)) return 0;
    svga3d_draw_quad_ex((int)hx0, (int)hy0, (int)(hx0 + hw), (int)(hy0 + hh),
                        SVGA3D_SHID_BLUR, bb->sid, bu0, bv0, bu1, bv1,
                        0U, 0U, 0U, 0U, 0U, white, c0v, weights, 0U);

    /* Pass 3: ps_crystal_glass composite back onto the render target. */
    if (!svga3d_bind_rt(rt->sid, rt->width, rt->height)) return 0;
    uint32_t tint[4];
    tint[0] = svga3d_f32_from_u8_norm((uint8_t)((tint_argb >> 16) & 0xFFU));
    tint[1] = svga3d_f32_from_u8_norm((uint8_t)((tint_argb >> 8) & 0xFFU));
    tint[2] = svga3d_f32_from_u8_norm((uint8_t)(tint_argb & 0xFFU));
    tint[3] = svga3d_f32_from_u8_norm((uint8_t)((tint_argb >> 24) & 0xFFU));
    uint32_t hl[4];
    hl[0] = svga3d_f32_from_u8_norm(highlight_alpha);
    hl[1] = 0U;
    hl[2] = 0U;
    hl[3] = 0U;

    int ok = 1;
    if (corner_radius <= 0) {
        /* Rectangular mode (top bar, menus): square mask + top highlight band. */
        int band = h < 8 ? h : 8;
        ok = svga3d_glass_composite_quad(x, y, w, band, ex0, ey0, hx0, hy0, bw, bh,
                                         ba->sid, mask_sid, SVGA3D_MASK_SQTOP,
                                         tint, hl);
        if (ok && h > band) {
            ok = svga3d_glass_composite_quad(x, y + band, w, h - band, ex0, ey0, hx0, hy0,
                                             bw, bh, ba->sid, mask_sid, SVGA3D_MASK_BODY,
                                             tint, hl);
        }
    } else {
        /* Rounded top corners: TL/TR corner tiles + top strip + body. */
        int cr = corner_radius;
        if (cr > w / 2) cr = w / 2;
        if (cr > h / 2) cr = h / 2;
        if (cr < 1) cr = 1;
        ok = svga3d_glass_composite_quad(x, y, cr, cr, ex0, ey0, hx0, hy0, bw, bh,
                                         ba->sid, mask_sid, SVGA3D_MASK_TL, tint, hl);
        if (ok) {
            ok = svga3d_glass_composite_quad(x + w - cr, y, cr, cr, ex0, ey0, hx0, hy0,
                                             bw, bh, ba->sid, mask_sid, SVGA3D_MASK_TR,
                                             tint, hl);
        }
        if (ok && w > 2 * cr) {
            ok = svga3d_glass_composite_quad(x + cr, y, w - 2 * cr, cr, ex0, ey0, hx0, hy0,
                                             bw, bh, ba->sid, mask_sid, SVGA3D_MASK_TOPMID,
                                             tint, hl);
        }
        if (ok && h > cr) {
            ok = svga3d_glass_composite_quad(x, y + cr, w, h - cr, ex0, ey0, hx0, hy0,
                                             bw, bh, ba->sid, mask_sid, SVGA3D_MASK_BODY,
                                             tint, hl);
        }
    }

    if (prev_sid != 0U && prev_sid != rt->sid && svga3d_resource_ok()) {
        (void)svga3d_bind_rt(prev_sid, prev_w, prev_h);
    }
    return ok;
}

/* --------------------------------------------------------------------------
 * Backend bring-up
 * -------------------------------------------------------------------------- */

static int svga3d_define_states(void) {
    static const uint32_t k_states[] = {
        SVGA3D_RS_ZENABLE, 0U,
        SVGA3D_RS_ZWRITEENABLE, 0U,
        SVGA3D_RS_ALPHATESTENABLE, 0U,
        SVGA3D_RS_STENCILENABLE, 0U,
        SVGA3D_RS_CULLMODE, SVGA3D_FACE_NONE,
        SVGA3D_RS_SCISSORTESTENABLE, 0U,
        SVGA3D_RS_COLORWRITEENABLE, 0xFU,
        SVGA3D_RS_DITHERENABLE, 0U,
        SVGA3D_RS_LIGHTINGENABLE, 0U,
        SVGA3D_RS_FOGENABLE, 0U,
        SVGA3D_RS_CLIPPLANEENABLE, 0U,
        SVGA3D_RS_COORDINATETYPE, SVGA3D_COORDINATE_LEFTHANDED,
        SVGA3D_RS_FRONTWINDING, SVGA3D_FRONTWINDING_CW,
        SVGA3D_RS_SHADEMODE, SVGA3D_SHADEMODE_SMOOTH,
        SVGA3D_RS_FILLMODE, SVGA3D_FILLMODE_SOLID,
        SVGA3D_RS_SRCBLEND, SVGA3D_BLENDOP_SRCALPHA,
        SVGA3D_RS_DSTBLEND, SVGA3D_BLENDOP_INVSRCALPHA,
        SVGA3D_RS_BLENDEQUATION, SVGA3D_BLENDEQ_ADD,
        SVGA3D_RS_BLENDENABLE, 0U,
    };
    static const uint32_t k_tex_states[] = {
        0U, SVGA3D_TS_ADDRESSU, SVGA3D_TEX_ADDRESS_CLAMP,
        0U, SVGA3D_TS_ADDRESSV, SVGA3D_TEX_ADDRESS_CLAMP,
        0U, SVGA3D_TS_MAGFILTER, SVGA3D_TEX_FILTER_LINEAR,
        0U, SVGA3D_TS_MINFILTER, SVGA3D_TEX_FILTER_LINEAR,
        0U, SVGA3D_TS_MIPFILTER, SVGA3D_TEX_FILTER_NONE,
        1U, SVGA3D_TS_ADDRESSU, SVGA3D_TEX_ADDRESS_CLAMP,
        1U, SVGA3D_TS_ADDRESSV, SVGA3D_TEX_ADDRESS_CLAMP,
        1U, SVGA3D_TS_MAGFILTER, SVGA3D_TEX_FILTER_LINEAR,
        1U, SVGA3D_TS_MINFILTER, SVGA3D_TEX_FILTER_LINEAR,
        1U, SVGA3D_TS_MIPFILTER, SVGA3D_TEX_FILTER_NONE,
    };
    if (!svga3d_emit_render_states(k_states, (unsigned int)(sizeof(k_states) / (2U * sizeof(uint32_t))))) {
        return 0;
    }
    if (!svga3d_emit_texture_states(k_tex_states, (unsigned int)(sizeof(k_tex_states) / (3U * sizeof(uint32_t))))) {
        return 0;
    }
    return 1;
}

static int svga3d_shader_mob_setup(int index, uint32_t shid, uint32_t type,
                                   const uint32_t* code, unsigned int nwords) {
    svga3d_shader_mob_t* m = &g_s3d_shader_mobs[index];
    memset(m, 0, sizeof(*m));
    if (g_kapi->dma_alloc(4096U, PDV_DMA_BIT_MASK(64), PDV_PAGE_SIZE, &m->code) != 0 ||
        !pdv_dma_is_valid(&m->code)) {
        return 0;
    }
    svga_zero_dma(&m->code, 4096U);
    memcpy(m->code.virt, code, (size_t)nwords * 4U);
    g_kapi->dma_sync_for_device(&m->code);
    m->mobid = svga3d_alloc_mobid();
    if (m->mobid == 0U || !svga3d_mob_define(&m->code, &m->pt, m->mobid)) return 0;
    if (!svga3d_emit_define_gb_shader(shid, type, nwords * 4U)) return 0;
    if (!svga3d_emit_bind_gb_shader(shid, m->mobid, 0U)) return 0;
    return 1;
}

static int svga3d_backend_init(void) {
    g_s3d_next_mobid = 1U;
    /* Vertex buffer surface: SVGA3D_BUFFER (1D byte buffer, width = byte size).
     * GBObjects ring several quads through it, so the surface spans the whole
     * ring; the legacy backend stages through its GMR band instead. */
    int vb_bytes = (g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS)
                       ? (int)SVGA3D_VB_RING_BYTES
                       : (int)SVGA3D_VB_BYTES;
    uint32_t vb_flags = SVGA3D_SURFACE_HINT_DYNAMIC | SVGA3D_SURFACE_HINT_VERTEXBUFFER;
    g_s3d_vb_slot = svga3d_surface_alloc(vb_bytes, 1, SVGA3D_BUFFER,
                                         vb_flags, 0, 0);
    if (g_s3d_vb_slot < 0) return 0;
    g_s3d_vb_sid = g_s3d_surfaces[g_s3d_vb_slot].sid;

    if (g_s3d_mode == SVGA3D_BACKEND_LEGACY) {
        if (!svga3d_gmr_setup()) return 0;
        if (!svga3d_emit_context_define_legacy(SVGA3D_CID)) return 0;
        if (!svga3d_emit_define_shader_legacy(SVGA3D_SHID_VS, SVGA3D_SHADERTYPE_VS,
                                              svga3d_vs_passthrough,
                                              (unsigned int)(sizeof(svga3d_vs_passthrough) / sizeof(uint32_t)))) {
            return 0;
        }
        if (!svga3d_emit_define_shader_legacy(SVGA3D_SHID_SOLID, SVGA3D_SHADERTYPE_PS,
                                              svga3d_ps_solid,
                                              (unsigned int)(sizeof(svga3d_ps_solid) / sizeof(uint32_t)))) {
            return 0;
        }
        if (!svga3d_emit_define_shader_legacy(SVGA3D_SHID_TEX, SVGA3D_SHADERTYPE_PS,
                                              svga3d_ps_tex_tint,
                                              (unsigned int)(sizeof(svga3d_ps_tex_tint) / sizeof(uint32_t)))) {
            return 0;
        }
        if (!svga3d_emit_define_shader_legacy(SVGA3D_SHID_BLUR, SVGA3D_SHADERTYPE_PS,
                                              svga3d_ps_blur_separable,
                                              (unsigned int)(sizeof(svga3d_ps_blur_separable) / sizeof(uint32_t)))) {
            return 0;
        }
        if (!svga3d_emit_define_shader_legacy(SVGA3D_SHID_CRYSTAL, SVGA3D_SHADERTYPE_PS,
                                              svga3d_ps_crystal_glass,
                                              (unsigned int)(sizeof(svga3d_ps_crystal_glass) / sizeof(uint32_t)))) {
            return 0;
        }
    } else {
        /* GBObjects: context backed by an empty guest state MOB sized >=
         * SVGA3D_CONTEXT_DATA_SIZE (sizeof(SVGAGBContextData)). */
        memset(&g_s3d_ctx_mob, 0, sizeof(g_s3d_ctx_mob));
        if (g_kapi->dma_alloc(SVGA3D_CTX_MOB_BYTES, PDV_DMA_BIT_MASK(64),
                              PDV_PAGE_SIZE, &g_s3d_ctx_mob) != 0 ||
            !pdv_dma_is_valid(&g_s3d_ctx_mob)) {
            return 0;
        }
        svga_zero_dma(&g_s3d_ctx_mob, SVGA3D_CTX_MOB_BYTES);
        g_s3d_ctx_mobid = svga3d_alloc_mobid();
        if (g_s3d_ctx_mobid == 0U ||
            !svga3d_mob_define(&g_s3d_ctx_mob, &g_s3d_ctx_pt, g_s3d_ctx_mobid)) return 0;
        if (!svga3d_emit_define_gb_context(SVGA3D_CID)) return 0;
        if (!svga3d_emit_bind_gb_context(SVGA3D_CID, g_s3d_ctx_mobid, 0U)) return 0;
        if (!svga3d_shader_mob_setup(0, SVGA3D_SHID_VS, SVGA3D_SHADERTYPE_VS,
                                     svga3d_vs_passthrough,
                                     (unsigned int)(sizeof(svga3d_vs_passthrough) / sizeof(uint32_t)))) {
            return 0;
        }
        if (!svga3d_shader_mob_setup(1, SVGA3D_SHID_SOLID, SVGA3D_SHADERTYPE_PS,
                                     svga3d_ps_solid,
                                     (unsigned int)(sizeof(svga3d_ps_solid) / sizeof(uint32_t)))) {
            return 0;
        }
        if (!svga3d_shader_mob_setup(2, SVGA3D_SHID_TEX, SVGA3D_SHADERTYPE_PS,
                                     svga3d_ps_tex_tint,
                                     (unsigned int)(sizeof(svga3d_ps_tex_tint) / sizeof(uint32_t)))) {
            return 0;
        }
        if (!svga3d_shader_mob_setup(3, SVGA3D_SHID_BLUR, SVGA3D_SHADERTYPE_PS,
                                     svga3d_ps_blur_separable,
                                     (unsigned int)(sizeof(svga3d_ps_blur_separable) / sizeof(uint32_t)))) {
            return 0;
        }
        if (!svga3d_shader_mob_setup(4, SVGA3D_SHID_CRYSTAL, SVGA3D_SHADERTYPE_PS,
                                     svga3d_ps_crystal_glass,
                                     (unsigned int)(sizeof(svga3d_ps_crystal_glass) / sizeof(uint32_t)))) {
            return 0;
        }
    }

    if (!svga3d_define_states()) return 0;
    if (!svga3d_emit_set_shader(SVGA3D_SHADERTYPE_VS, SVGA3D_SHID_VS)) return 0;
    return svga3d_emit_fence_wait();
}

/* --------------------------------------------------------------------------
 * Strict offscreen 3D self-test.
 *   Stage 1: constant clear + textured quad (projection / tex_tint path)
 *   Stage 2: solid quad (vertex colour path)
 *   Stage 3: 4-pass real-time blur over a step edge (blur must smooth it)
 *   Stage 4: ps_crystal_glass tint + rounded corner mask + highlight
 * Every stage is verified by GPU readback; any mismatch faults the device.
 * -------------------------------------------------------------------------- */

static int svga3d_selftest(void) {
    enum { ST_DIM = 32, ST_BYTES = ST_DIM * ST_DIM * 4 };
    int ok = 0;
    int rt_slot = -1;
    int tex_slot = -1;
    const char* fail = "allocation failed";
    pdv_dma_buffer_t pattern;
    memset(&pattern, 0, sizeof(pattern));

    g_s3d_selftesting = 1;
    if (g_kapi->dma_alloc((size_t)ST_BYTES, PDV_DMA_BIT_MASK(64), PDV_PAGE_SIZE, &pattern) != 0 ||
        !pdv_dma_is_valid(&pattern)) {
        goto done;
    }
    uint32_t* px = (uint32_t*)pattern.virt;
    for (int y = 0; y < ST_DIM; y++) {
        for (int x = 0; x < ST_DIM; x++) {
            uint32_t c;
            if (y < ST_DIM / 2) c = (x < ST_DIM / 2) ? 0xFFFFFFFFU : 0xFFFF0000U;
            else                c = (x < ST_DIM / 2) ? 0xFF00FF00U : 0xFF000000U;
            px[y * ST_DIM + x] = c;
        }
    }
    g_kapi->dma_sync_for_device(&pattern);

    /* RT is X8R8G8B8 and the texture is A8R8G8B8. */
    uint32_t rt_flags = SVGA3D_SURFACE_HINT_RENDERTARGET | SVGA3D_SURFACE_HINT_TEXTURE |
                        SVGA3D_SURFACE_HINT_DYNAMIC | SVGA3D_SURFACE_HINT_RT_LOCKABLE;
    uint32_t tex_flags = SVGA3D_SURFACE_HINT_TEXTURE | SVGA3D_SURFACE_HINT_DYNAMIC;
    fail = "surface allocation failed";
    rt_slot = svga3d_surface_alloc(ST_DIM, ST_DIM, SVGA3D_X8R8G8B8, rt_flags, 0, 0);
    if (rt_slot < 0) goto done;
    tex_slot = svga3d_surface_alloc(ST_DIM, ST_DIM, SVGA3D_A8R8G8B8, tex_flags, 0, 0);
    if (tex_slot < 0) goto done;
    uint32_t rt_sid = g_s3d_surfaces[rt_slot].sid;
    uint32_t tex_sid = g_s3d_surfaces[tex_slot].sid;

    fail = "texture upload failed";
    if (!svga3d_upload_rect_internal(tex_slot, 0, 0, pattern.virt, ST_DIM * 4, ST_DIM, ST_DIM)) goto done;
    fail = "render target bind failed";
    if (!svga3d_bind_rt(rt_sid, ST_DIM, ST_DIM)) goto done;

    const uint32_t white[4] = { 0x3F800000U, 0x3F800000U, 0x3F800000U, 0x3F800000U };

    /* ---- Stage 1: clear + textured quad (projection + ps_tex_tint) ---- */
    fail = "stage1 setup";
    if (!svga3d_emit_clear(0xFF102030U)) goto done;
    svga3d_draw_quad_ex(0, 0, ST_DIM, ST_DIM, SVGA3D_SHID_TEX, tex_sid,
                        0U, 0U, svga3d_f32_from_i32(1), svga3d_f32_from_i32(1),
                        0U, 0U, 0U, 0U, 0U, white, white, NULL, 0U);
    fail = "stage1 readback";
    if (!svga3d_readback_internal(rt_slot, pattern.virt, ST_DIM * 4)) goto done;
    g_kapi->dma_sync_for_cpu(&pattern);
    px = (uint32_t*)pattern.virt;
    fail = "stage1 pixel mismatch";
    if ((px[(8 * ST_DIM) + 8] & 0x00FFFFFFU) != 0x00FFFFFFU ||
        (px[(8 * ST_DIM) + 24] & 0x00FFFFFFU) != 0x00FF0000U ||
        (px[(24 * ST_DIM) + 8] & 0x00FFFFFFU) != 0x0000FF00U ||
        (px[(24 * ST_DIM) + 24] & 0x00FFFFFFU) != 0x00000000U) {
        klog_warn("[SVGA3D] stage1 sample px: (8,8)=0x%08x (24,8)=0x%08x (8,24)=0x%08x (24,24)=0x%08x",
                  px[(8 * ST_DIM) + 8], px[(8 * ST_DIM) + 24],
                  px[(24 * ST_DIM) + 8], px[(24 * ST_DIM) + 24]);
        goto done;
    }

    /* ---- Stage 2: clear + solid quad (vertex colour path) ---- */
    fail = "stage2 setup";
    if (!svga3d_emit_clear(0xFF102030U)) goto done;
    uint32_t solid_col[4];
    solid_col[0] = svga3d_f32_from_u8_norm(0xA0U);
    solid_col[1] = svga3d_f32_from_u8_norm(0xB0U);
    solid_col[2] = svga3d_f32_from_u8_norm(0xC0U);
    solid_col[3] = 0x3F800000U;
    svga3d_draw_quad_ex(4, 4, 12, 12, SVGA3D_SHID_SOLID, 0U, 0U, 0U, 0U, 0U,
                        0U, 0U, 0U, 0U, 0U, solid_col, solid_col, NULL, 0U);
    fail = "stage2 readback";
    if (!svga3d_readback_internal(rt_slot, pattern.virt, ST_DIM * 4)) goto done;
    g_kapi->dma_sync_for_cpu(&pattern);
    px = (uint32_t*)pattern.virt;
    fail = "stage2 pixel mismatch";
    if ((px[(8 * ST_DIM) + 8] & 0x00FFFFFFU) != 0x00A0B0C0U ||
        (px[(2 * ST_DIM) + 2] & 0x00FFFFFFU) != 0x00102030U ||
        (px[0] & 0x00FFFFFFU) != 0x00102030U) {
        klog_warn("[SVGA3D] stage2 sample px: (8,8)=0x%08x (2,2)=0x%08x (0,0)=0x%08x",
                  px[(8 * ST_DIM) + 8], px[(2 * ST_DIM) + 2], px[0]);
        goto done;
    }

    /* ---- Stage 3: real-time 4-pass blur smoothing a white/black step edge.
     * Left half white, right half black, glass tinted black at 50% alpha:
     * out = (1 - tint_a) * blur.  Without a working blur the step edge would
     * read 0 or 127; a smoothed edge reads ~50 on the 50%-tinted result. ---- */
    fail = "stage3 setup";
    if (!svga3d_emit_clear(0xFF000000U)) goto done;
    svga3d_draw_quad_ex(0, 0, ST_DIM / 2, ST_DIM, SVGA3D_SHID_SOLID, 0U, 0U, 0U, 0U, 0U,
                        0U, 0U, 0U, 0U, 0U, white, white, NULL, 0U);
    fail = "stage3 crystal glass pipeline";
    if (!svga3d_crystal_glass_internal(rt_slot, 0, 0, ST_DIM, ST_DIM, 0, 0x80000000U,
                                       12U, 0U)) {
        goto done;
    }
    fail = "stage3 readback";
    if (!svga3d_readback_internal(rt_slot, pattern.virt, ST_DIM * 4)) goto done;
    g_kapi->dma_sync_for_cpu(&pattern);
    px = (uint32_t*)pattern.virt;
    fail = "stage3 blur not applied";
    {
        uint32_t white_r = (px[(16 * ST_DIM) + 2] >> 16) & 0xFFU;
        uint32_t edge_r  = (px[(16 * ST_DIM) + 16] >> 16) & 0xFFU;
        uint32_t black_r = (px[(16 * ST_DIM) + 29] >> 16) & 0xFFU;
        if (white_r < 110U || white_r > 145U ||
            edge_r < 40U || edge_r > 90U ||
            black_r > 12U) {
            klog_warn("[SVGA3D] stage3 sample r: white=%u edge=%u black=%u",
                      white_r, edge_r, black_r);
            goto done;
        }
    }

    /* ---- Stage 4: crystal glass tint + rounded corner mask ---- */
    fail = "stage4 setup";
    if (!svga3d_emit_clear(0xFF000000U)) goto done;
    if (!svga3d_crystal_glass_internal(rt_slot, 0, 0, ST_DIM, ST_DIM, 8, 0xFFFFFFFFU,
                                       12U, 0U)) {
        fail = "stage4 crystal glass pipeline";
        goto done;
    }
    fail = "stage4 readback";
    if (!svga3d_readback_internal(rt_slot, pattern.virt, ST_DIM * 4)) goto done;
    g_kapi->dma_sync_for_cpu(&pattern);
    px = (uint32_t*)pattern.virt;
    fail = "stage4 pixel mismatch";
    if ((px[(16 * ST_DIM) + 16] & 0x00FFFFFFU) != 0x00FFFFFFU ||
        (px[(2 * ST_DIM) + 16] & 0x00FFFFFFU) != 0x00FFFFFFU ||
        (px[0] & 0x00FFFFFFU) > 0x00000008U) {
        klog_warn("[SVGA3D] stage4 sample px: (16,16)=0x%08x (16,2)=0x%08x (0,0)=0x%08x",
                  px[(16 * ST_DIM) + 16], px[(2 * ST_DIM) + 16], px[0]);
        goto done;
    }

    /* ---- Stage 5: crystal highlight (opaque black tint + hl_a = 1) ---- */
    fail = "stage5 setup";
    if (!svga3d_emit_clear(0xFF000000U)) goto done;
    if (!svga3d_crystal_glass_internal(rt_slot, 0, 0, ST_DIM, ST_DIM, 0, 0xFF000000U,
                                       12U, 255U)) {
        fail = "stage5 crystal glass pipeline";
        goto done;
    }
    fail = "stage5 readback";
    if (!svga3d_readback_internal(rt_slot, pattern.virt, ST_DIM * 4)) goto done;
    g_kapi->dma_sync_for_cpu(&pattern);
    px = (uint32_t*)pattern.virt;
    fail = "stage5 pixel mismatch";
    if (((px[(1 * ST_DIM) + 16] >> 16) & 0xFFU) < 150U ||
        (px[(20 * ST_DIM) + 16] & 0x00FFFFFFU) > 0x00000004U) {
        klog_warn("[SVGA3D] stage5 sample px: (16,1)=0x%08x (16,20)=0x%08x",
                  px[(1 * ST_DIM) + 16], px[(20 * ST_DIM) + 16]);
        goto done;
    }
    ok = 1;

done:
    if (!ok && !g_s3d_faulted) {
        klog_warn("[SVGA3D] self-test stage failed: %s", fail);
    }
    svga3d_blur_destroy();
    if (rt_slot >= 0) svga3d_surface_free(rt_slot);
    if (tex_slot >= 0) svga3d_surface_free(tex_slot);
    if (pdv_dma_is_valid(&pattern)) g_kapi->dma_free(&pattern);
    g_s3d_selftesting = 0;
    g_s3d_back_handle = 0;
    g_s3d_back_sid = 0;
    g_s3d_rt_sid = 0;
    g_s3d_rt_w = 0;
    g_s3d_rt_h = 0;
    g_s3d_vb_used = 0U;
    g_s3d_frame_open = 0;
    return ok;
}
/* --------------------------------------------------------------------------
 * Device classification, runtime fault handling and mode-change hooks
 * -------------------------------------------------------------------------- */

static void svga3d_release_resources(void) {
    for (int i = 0; i < SVGA3D_MAX_SURFACES; i++) {
        svga3d_surface_t* s = &g_s3d_surfaces[i];
        if (!s->in_use) continue;
        if (s->is_gb) {
            if (pdv_dma_is_valid(&s->pt)) g_kapi->dma_free(&s->pt);
            if (pdv_dma_is_valid(&s->buf)) g_kapi->dma_free(&s->buf);
        }
        memset(s, 0, sizeof(*s));
    }
    for (int i = 0; i < SVGA3D_SHID_COUNT; i++) {
        svga3d_shader_mob_t* m = &g_s3d_shader_mobs[i];
        if (pdv_dma_is_valid(&m->pt)) g_kapi->dma_free(&m->pt);
        if (pdv_dma_is_valid(&m->code)) g_kapi->dma_free(&m->code);
        memset(m, 0, sizeof(*m));
    }
    if (pdv_dma_is_valid(&g_s3d_ctx_pt)) g_kapi->dma_free(&g_s3d_ctx_pt);
    if (pdv_dma_is_valid(&g_s3d_ctx_mob)) g_kapi->dma_free(&g_s3d_ctx_mob);
    if (pdv_dma_is_valid(&g_s3d_stage_dma)) g_kapi->dma_free(&g_s3d_stage_dma);
    memset(&g_s3d_ctx_pt, 0, sizeof(g_s3d_ctx_pt));
    memset(&g_s3d_ctx_mob, 0, sizeof(g_s3d_ctx_mob));
    memset(&g_s3d_stage_dma, 0, sizeof(g_s3d_stage_dma));
    g_s3d_ctx_mobid = 0U;
    g_s3d_vb_slot = -1;
    g_s3d_vb_sid = 0U;
    g_s3d_mask_slot = -1;
    g_s3d_blur_a_slot = -1;
    g_s3d_blur_b_slot = -1;
    g_s3d_blur_w = 0U;
    g_s3d_blur_h = 0U;
    g_s3d_back_handle = 0;
    g_s3d_back_sid = 0U;
    g_s3d_rt_sid = 0U;
    g_s3d_rt_w = 0;
    g_s3d_rt_h = 0;
    g_s3d_frame_open = 0;
    g_s3d_vb_used = 0U;
    g_s3d_inflight = 0ULL;
    g_s3d_st_bound = 0;
    g_s3d_st_sid = 0U;
}

static void svga3d_fault(const char* reason) {
    int already = g_s3d_faulted;
    g_s3d_faulted = 1;
    g_s3d_ready = 0;
    g_s3d_backend_ready = 0;
    g_s3d_caps = 0U;
    g_s3d_frame_open = 0;
    /* Keep the ops table published so the WM can observe has_faulted(). */
    g_s3d_ops_published = 1;

    /* Put the STDU scanout back on the framebuffer surface so 2D stays live. */
    if (!already && g_s3d_st_bound && g_stdu_active && g_fifo_ready && g_active) {
        (void)svga3d_emit_bind_st(0U, 0U);
        (void)svga3d_emit_update_st(0U, 0, 0, g_width, g_height);
        g_s3d_st_bound = 0;
        g_s3d_st_sid = 0U;
    } else {
        g_s3d_st_bound = 0;
        g_s3d_st_sid = 0U;
    }

    svga3d_release_resources();
    g_s3d_mode = SVGA3D_BACKEND_NONE;
    if (!already) {
        g_name = "VMware SVGA II (3D Fallback)";
        g_status = "FIFO 2D active (3D fallback: 2D display intact)";
        klog_warn("[SVGA3D] fault: %s -> falling back to VMware SVGA II (2D intact)",
                  reason ? reason : "unknown");
    }
}

/* Called from the driver probe so a re-probe starts from a clean slate. */
static void svga3d_probe_reset(void) {
    svga3d_release_resources();
    g_s3d_mode = SVGA3D_BACKEND_NONE;
    g_s3d_ops_published = 0;
    g_s3d_backend_ready = 0;
    g_s3d_ready = 0;
    g_s3d_faulted = 0;
    g_s3d_selftesting = 0;
    g_s3d_caps = 0U;
    g_s3d_hwversion = 0U;
    g_s3d_next_mobid = 1U;
}

/* Destroy 3D objects while the FIFO/STDU state is still intact, before a
 * mode change tears the display pipeline down. */
static void svga3d_before_mode_change(void) {
    if (g_s3d_ops_published && g_fifo_ready && g_active && !g_s3d_faulted) {
        for (int i = 0; i < SVGA3D_MAX_SURFACES; i++) {
            svga3d_surface_t* s = &g_s3d_surfaces[i];
            if (!s->in_use) continue;
            if (s->is_gb) {
                (void)svga3d_emit_destroy_gb_surface(s->sid);
                (void)svga3d_emit_destroy_gb_mob(s->mobid);
            } else {
                (void)svga3d_emit_destroy_surface_legacy(s->sid);
            }
        }
        (void)svga3d_emit_fence_wait();
    }
    svga3d_release_resources();
    g_s3d_mode = SVGA3D_BACKEND_NONE;
    g_s3d_ops_published = 0;
    g_s3d_backend_ready = 0;
    g_s3d_ready = 0;
    g_s3d_faulted = 0;
    g_s3d_caps = 0U;
    g_name = g_base_name;
}

static uint32_t svga3d_read_hwversion(void) {
    uint32_t fifo_caps = g_fifo ? svga_fifo_read(SVGA_FIFO_CAPABILITIES) : 0U;
    uint32_t rev = 0U;
    uint32_t leg = 0U;
    if (g_fifo) {
        if (fifo_caps & SVGA3D_FIFO_CAP_HWVERSION_REVISED) {
            rev = svga_fifo_read(SVGA3D_FIFO_3D_HWVERSION_REVISED);
            if (rev == 0xFFFFFFFFU) rev = 0U;
        }
        leg = svga_fifo_read(SVGA3D_FIFO_3D_HWVERSION);
        if (leg == 0xFFFFFFFFU) leg = 0U;
    }
    uint32_t ver = (rev != 0U) ? rev : leg;
    if (ver == 0U && (g_capabilities & SVGA_CAP_GBOBJECTS) != 0U) {
        /* Modern VMware Workstation / Fusion with SVGA_CAP_GBOBJECTS (Win7+
         * virtual hardware) leaves legacy FIFO 3D_HWVERSION cleared to 0;
         * GBObjects itself guarantees >= SVGA3D_HWVERSION_WS8_B1. */
        ver = SVGA3D_HWVERSION_WS8_B1;
    }
    klog_info("[SVGA3D] probe hwver=0x%x (rev=0x%x leg=0x%x fifo_caps=0x%x caps=0x%x stdu=%d)",
              ver, rev, leg, fifo_caps, g_capabilities, g_stdu_active);
    return ver;
}

/* Classify the adapter strictly per plan 7.5 after every successful mode set. */
static void svga3d_after_mode_set(void) {
    if (!g_active || !g_fifo_ready || !g_fifo) return;
    if ((g_capabilities & SVGA_CAP_3D) == 0U) return; /* pure 2D "VMware SVGA II" */

    uint32_t hwver = svga3d_read_hwversion();
    if (hwver < SVGA3D_HWVERSION_WS8_B1) {
        /* Official vmwgfx standard (Linux drivers/gpu/drm/vmwgfx/vmwgfx_cmd.c,
         * vmw_supports_3d()): the minimum 3D hardware version is WS8_B1
         * (2.1), not WS65_B1 (2.0).  Older 3D engines stay 2D. */
        g_status = "FIFO 2D active (3D HWVERSION unsupported)";
        return;
    }
    g_s3d_ops_published = 1;
    g_s3d_hwversion = hwver;

    int mode = SVGA3D_BACKEND_NONE;
    if ((g_capabilities & SVGA_CAP_GBOBJECTS) != 0U && g_stdu_active &&
        pdv_dma_is_valid(&g_otable_dma)) {
        mode = SVGA3D_BACKEND_GBOBJECTS;
    } else if ((g_capabilities & SVGA_CAP_GMR2) != 0U) {
        mode = SVGA3D_BACKEND_LEGACY;
    }
    if (mode == SVGA3D_BACKEND_NONE) {
        svga3d_fault("no DMA-capable 3D transport");
        return;
    }

    g_s3d_mode = mode;
    g_s3d_backend_ready = 0;
    if (!svga3d_backend_init()) {
        svga3d_fault("3D backend bring-up failed");
        return;
    }
    g_s3d_backend_ready = 1;
    if (!svga3d_mask_init()) {
        svga3d_fault("3D mask atlas upload failed");
        return;
    }
    if (!svga3d_selftest()) {
        g_s3d_backend_ready = 0;
        svga3d_fault("offscreen 3D self-test failed");
        return;
    }

    g_s3d_ready = 1;
    g_s3d_faulted = 0;
    g_s3d_caps = PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_BLUR | PDV_GFX_CAP_DWM_PAGEFLIP;
    int gb = (mode == SVGA3D_BACKEND_GBOBJECTS);
    if (g_is_fusion) {
        g_name = gb ? "VMware SVGA 3D (GBObjects, Fusion)" : "VMware SVGA 3D (Fusion)";
    } else {
        g_name = gb ? "VMware SVGA 3D (GBObjects)" : "VMware SVGA 3D";
    }
    g_status = gb ? "3D-capable profile: SVGA3D GBObjects active (3D DWM ready)"
                  : "3D-capable profile: SVGA3D Legacy active (3D DWM ready)";
    klog_info("[SVGA3D] self-test PASS (%s hwversion=0x%x backend=%s)",
              g_name, hwver, gb ? "GBObjects+MOB" : "Legacy+GMR2");
}

/* --------------------------------------------------------------------------
 * pdv_dwm_ops_t implementation
 * -------------------------------------------------------------------------- */

static uint32_t svga3d_get_caps(void) {
    return svga3d_usable() ? g_s3d_caps : 0U;
}

static pdv_gpu_surf_t svga3d_surf_create(int w, int h, uint32_t format) {
    if (!svga3d_usable()) return 0U;
    uint32_t fmt = (format == PDV_DWM_FMT_ARGB8888) ? SVGA3D_A8R8G8B8 : SVGA3D_X8R8G8B8;
    uint32_t flags = SVGA3D_SURFACE_HINT_RENDERTARGET | SVGA3D_SURFACE_HINT_TEXTURE |
                     SVGA3D_SURFACE_HINT_DYNAMIC | SVGA3D_SURFACE_HINT_RT_LOCKABLE;
    int is_back = 0;
    if (!g_s3d_selftesting && g_s3d_back_handle == 0) {
        is_back = 1;
        if (g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS && g_stdu_active) {
            flags |= SVGA3D_SURFACE_SCREENTARGET;
        }
    }
    int slot = svga3d_surface_alloc(w, h, fmt, flags, is_back, 1);
    if (slot < 0) return 0U;
    return (pdv_gpu_surf_t)(slot + 1);
}

static void svga3d_surf_destroy(pdv_gpu_surf_t surf) {
    if (surf == 0U || surf > SVGA3D_MAX_SURFACES) return;
    if (!g_s3d_surfaces[surf - 1U].in_use || !g_s3d_surfaces[surf - 1U].exported) return;
    svga3d_surface_free((int)surf - 1);
}

static int svga3d_surf_upload_rect(pdv_gpu_surf_t surf, int dx, int dy,
                                   const void* src_pixels, int src_pitch,
                                   int w, int h) {
    if (!svga3d_usable() || surf == 0U || surf > SVGA3D_MAX_SURFACES) return 0;
    if (!g_s3d_surfaces[surf - 1U].in_use || !g_s3d_surfaces[surf - 1U].exported) return 0;
    return svga3d_upload_rect_internal((int)surf - 1, dx, dy, src_pixels, src_pitch, w, h);
}

static int svga3d_frame_begin(void) {
    if (!svga3d_usable()) return 0;
    /* Bounded drain of the previous frame keeps the FIFO queue shallow. */
    if (!svga3d_emit_fence_wait()) return 0;
    g_s3d_vb_used = 0U;
    g_s3d_frame_open = 0;
    if (g_s3d_back_handle <= 0) return 0;
    svga3d_surface_t* rt = &g_s3d_surfaces[g_s3d_back_handle - 1];
    if (!rt->in_use) return 0;
    if (!svga3d_bind_rt(rt->sid, rt->width, rt->height)) return 0;
    g_s3d_frame_open = 1;
    return 1;
}

static void svga3d_draw_quad_solid(int x, int y, int w, int h, uint32_t argb) {
    if (!svga3d_usable() || w <= 0 || h <= 0) return;
    uint32_t blend = ((argb >> 24) & 0xFFU) != 0xFFU ? 1U : 0U;
    uint32_t c[4];
    c[0] = svga3d_f32_from_u8_norm((uint8_t)((argb >> 16) & 0xFFU));
    c[1] = svga3d_f32_from_u8_norm((uint8_t)((argb >> 8) & 0xFFU));
    c[2] = svga3d_f32_from_u8_norm((uint8_t)(argb & 0xFFU));
    c[3] = svga3d_f32_from_u8_norm((uint8_t)((argb >> 24) & 0xFFU));
    svga3d_draw_quad_ex(x, y, x + w, y + h, SVGA3D_SHID_SOLID, 0U, 0U, 0U, 0U, 0U,
                        0U, 0U, 0U, 0U, 0U, c, c, NULL, blend);
}

static void svga3d_draw_quad_tex(pdv_gpu_surf_t src, int sx, int sy, int sw, int sh,
                                 int dx, int dy, int dw, int dh,
                                 uint32_t tint_argb, uint32_t flags) {
    if (!svga3d_usable() || src == 0U || src > SVGA3D_MAX_SURFACES) return;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    svga3d_surface_t* s = &g_s3d_surfaces[src - 1];
    if (!s->in_use || !s->exported) return;
    if (sx < 0 || sy < 0 || sx + sw > s->width || sy + sh > s->height) return;
    uint32_t u0 = svga3d_f32_ratio_q16((uint32_t)sx, (uint32_t)s->width);
    uint32_t v0 = svga3d_f32_ratio_q16((uint32_t)sy, (uint32_t)s->height);
    uint32_t u1 = svga3d_f32_ratio_q16((uint32_t)(sx + sw), (uint32_t)s->width);
    uint32_t v1 = svga3d_f32_ratio_q16((uint32_t)(sy + sh), (uint32_t)s->height);
    uint32_t blend = (flags & PDV_DWM_FLAG_ALPHA_BLEND) != 0U ? 1U : 0U;
    if (blend == 0U && ((tint_argb >> 24) & 0xFFU) != 0xFFU) blend = 1U;
    uint32_t c[4];
    c[0] = svga3d_f32_from_u8_norm((uint8_t)((tint_argb >> 16) & 0xFFU));
    c[1] = svga3d_f32_from_u8_norm((uint8_t)((tint_argb >> 8) & 0xFFU));
    c[2] = svga3d_f32_from_u8_norm((uint8_t)(tint_argb & 0xFFU));
    c[3] = svga3d_f32_from_u8_norm((uint8_t)((tint_argb >> 24) & 0xFFU));
    svga3d_draw_quad_ex(dx, dy, dx + dw, dy + dh, SVGA3D_SHID_TEX, s->sid,
                        u0, v0, u1, v1, 0U, 0U, 0U, 0U, 0U, c, c, NULL, blend);
}

/* Tier 2 real-time crystal glass: full 4-pass GPU blur + glass composite. */
static void svga3d_draw_crystal_glass(int x, int y, int w, int h,
                                      int corner_radius, uint32_t tint_argb,
                                      uint8_t blur_radius, uint8_t highlight_alpha) {
    if (!svga3d_usable() || w <= 0 || h <= 0) return;
    if (g_s3d_back_handle <= 0) return;
    int rt_slot = g_s3d_back_handle - 1;
    if (!g_s3d_surfaces[rt_slot].in_use) return;
    (void)svga3d_crystal_glass_internal(rt_slot, x, y, w, h, corner_radius,
                                        tint_argb, blur_radius, highlight_alpha);
}

static int svga3d_frame_present(int wait_vblank) {
    (void)wait_vblank; /* presentation is fence ordered; tearing is prevented by the fence wait */
    if (!svga3d_usable() || g_s3d_back_handle <= 0) return 0;
    svga3d_surface_t* rt = &g_s3d_surfaces[g_s3d_back_handle - 1];
    if (!rt->in_use) return 0;

    int ok = 0;
    if (g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS && g_stdu_active) {
        if (!g_s3d_st_bound || g_s3d_st_sid != rt->sid) {
            if (!svga3d_emit_bind_st(0U, rt->sid)) return 0;
            g_s3d_st_bound = 1;
            g_s3d_st_sid = rt->sid;
        }
        ok = svga3d_emit_update_st(0U, 0, 0, rt->width, rt->height);
    } else if (g_screen_obj_active) {
        ok = svga3d_emit_blit_to_screen(rt->sid, rt->width, rt->height);
    } else {
        ok = svga3d_emit_present(rt->sid);
    }
    if (!ok) return 0;
    if (!svga3d_emit_fence_wait()) return 0;
    g_s3d_frame_open = 0;
    return 1;
}

static int svga3d_has_faulted(void) {
    return g_s3d_faulted ? 1 : 0;
}

static const pdv_dwm_ops_t g_svga3d_dwm_ops = {
    .get_caps             = svga3d_get_caps,
    .surf_create          = svga3d_surf_create,
    .surf_destroy         = svga3d_surf_destroy,
    .surf_upload_rect     = svga3d_surf_upload_rect,
    .frame_begin          = svga3d_frame_begin,
    .draw_quad_solid      = svga3d_draw_quad_solid,
    .draw_quad_tex        = svga3d_draw_quad_tex,
    .draw_crystal_glass   = svga3d_draw_crystal_glass,
    .frame_present        = svga3d_frame_present,
    .has_faulted          = svga3d_has_faulted,
};

static const pdv_dwm_ops_t* vmware_svga_get_dwm_ops(void) {
    return g_s3d_ops_published ? &g_svga3d_dwm_ops : NULL;
}

#endif /* PIXEL_NEKO_SVGA3D_INC */
