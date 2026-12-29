/* NV43 (GeForce 6600LE) NV40_3D (class 0x4097) GPU DWM compositor backend.
 *
 * Clean-room MIT implementation written solely from public hardware
 * documentation: the Envytools NV30/NV40 3D method/bitfield descriptions and
 * the public NV40 3D class (0x4097) method map.  No GPL/LGPL source was used.
 *
 * Included by nvg7x.c *after* nv43_2d.inc: it reuses the NV43 2D pushbuffer
 * ring, the PRAMIN instance helpers, the DMA/VRAM instance descriptor that
 * nv43_init_objects() built, and the CRTC scanout helpers.
 *
 * Ring 0 rule (-mgeneral-regs-only): there is no floating-point type, literal or
 * operation anywhere in this file.  Every IEEE-754 single precision word that
 * is pushed to the 3D pipe (vertices, UVs, colors, viewport transforms) or
 * embedded into the FP30 microcode is produced by integer bit arithmetic.
 *
 * Phase 6 scope (Neko_Crystal_plan.md 7.3 / 7.4): Tier 2 Neko Crystal.
 *   - 64B aligned VRAM layout: Front FB @0, Back RT, 1/2-resolution blur
 *     ping-pong A/B, fixed 1 MiB Shader & UI Atlas pool (4 FP30 programs +
 *     64x64 crystal glass mask/highlight atlas + vertex slots), dynamic
 *     surface heap to work_off.
 *   - NV40_3D object (handle 0x80000020, instance 0x1210, class 0x02084097,
 *     subchannel 7) with a 2D-in-3D pipeline: linear NPOT RECT textures,
 *     bilinear filtering, depth/stencil/cull disabled.
 *   - Four pre-assembled FP30 programs from nv43_shaders.h (fp_solid,
 *     fp_tex_tint, fp_blur_separable, fp_crystal_glass) plus one 8-output
 *     pass-through vertex program.
 *   - draw_crystal_glass() = real-time 4-pass pipeline restricted to the
 *     (expanded) glass rect: 1/2 downsample -> H blur -> V blur ->
 *     fp_crystal_glass composite back into the Back RT.
 *   - Full pdv_dwm_ops_t, VBlank page flip, off-screen readback self-test
 *     (solid + texture + blur + crystal glass) that only advertises
 *     PDV_GFX_CAP_DWM_BLUR once every pass verified, and PFIFO/PGRAPH fault
 *     isolation that keeps 2D, scanout and the hardware cursor alive. */

#include "nv43_shaders.h"

/* ------------------------------------------------------------------------- */
/* NV40_3D object identity (plan 7.4-1)                                       */
/* ------------------------------------------------------------------------- */
#define NV43_HANDLE_3D        0x80000020U
#define NV43_3D_INST          0x1210U
/* NV40 graphics object descriptor (Nouveau nv40_gr_object_bind): word 0 holds
 * the 16-bit class ID (0x4097) only, with words 1..4 cleared on LE hosts. */
#define NV43_3D_CLASS_WORD    0x00004097U
#define NV43_SUB_3D           7U
/* Methods 0x0180..0x01FC take RAMHT object handles (looked up by PFIFO puller)
 * and PGRAPH validates the DMA object class (0x003D = NV_DMA_IN_MEMORY RW). */
#define NV43_HANDLE_3D_DMA    0x80000021U
#define NV43_3D_DMA_INST      0x1214U
#define NV43_3D_DMA_CLASS_RW  0x0000303DU
/* RAMHT "null object" (NV01_NULL_CLASS 0x0030) used to explicitly unbind
 * unused DMA slots (notably DMA_FENCE, which rejects the generic VRAM DMA
 * object).  The method argument is the RAMHT handle 0, so PFIFO needs a real
 * handle-0 entry: a bare 0 without this object raises CACHE_ERROR(NO_HASH). */
#define NV43_HANDLE_NULL      0x00000000U
#define NV43_3D_NULL_INST     0x1218U
#define NV43_3D_NULL_CLASS_W0 0x00001030U
#define NV43_3D_NULL_LIMIT    0xFFFFFFFFU

/* PFIFO puller/cache diagnostics (NV4x).  CACHE1_GET indexes the 0x90000
 * method/data pair array; PULL0.HASH_FAILED pinpoints a RAMHT miss. */
#define NV43_PFIFO_CACHE1_PULL0   0x003250U
#define NV43_PFIFO_CACHE1_PULL1   0x003254U
#define NV43_PFIFO_CACHE1_HASH    0x003258U
#define NV43_PFIFO_CACHE1_GET     0x003270U
#define NV43_PFIFO_CACHE1_METHOD  0x00090000U
#define NV43_PFIFO_CACHE1_DATA    0x00090004U

_Static_assert((NV43_3D_DMA_INST + 1U - 0x1000U) * 16U <= NV43_PRAMIN_MAP_SIZE,
               "NV43 PRAMIN mapping must include the 3D VRAM DMA descriptor");
_Static_assert((NV43_3D_NULL_INST + 1U - 0x1000U) * 16U <= NV43_PRAMIN_MAP_SIZE,
               "NV43 PRAMIN mapping must include the 3D null object");

/* NV40_3D (class 0x4097) method addresses.  All fit the 13 bit method field
 * of the NV4x pushbuffer packet header used by NV43_PACKET(). */
#define NV43_3D_M_DMA_NOTIFY          0x0180U
#define NV43_3D_M_DMA_TEXTURE0        0x0184U
#define NV43_3D_M_DMA_TEXTURE1        0x0188U
#define NV43_3D_M_DMA_COLOR1          0x018CU
#define NV43_3D_M_DMA_UNK190          0x0190U
#define NV43_3D_M_DMA_COLOR0          0x0194U
#define NV43_3D_M_DMA_ZETA            0x0198U
#define NV43_3D_M_DMA_VTXBUF0         0x019CU
#define NV43_3D_M_DMA_VTXBUF1         0x01A0U
#define NV43_3D_M_DMA_FENCE           0x01A4U
#define NV43_3D_M_DMA_QUERY           0x01A8U
#define NV43_3D_M_DMA_UNK1AC          0x01ACU
#define NV43_3D_M_DMA_UNK1B0          0x01B0U
#define NV43_3D_M_DMA_COLOR2          0x01B4U
#define NV43_3D_M_DMA_COLOR3          0x01B8U
#define NV43_3D_M_RT_HORIZ            0x0200U
#define NV43_3D_M_RT_VERT             0x0204U
#define NV43_3D_M_RT_FORMAT           0x0208U
#define NV43_3D_M_COLOR0_PITCH        0x020CU
#define NV43_3D_M_COLOR0_OFFSET       0x0210U
#define NV43_3D_M_ZETA_OFFSET         0x0214U
#define NV43_3D_M_COLOR1_OFFSET       0x0218U
#define NV43_3D_M_COLOR1_PITCH        0x021CU
#define NV43_3D_M_RT_ENABLE           0x0220U
#define NV43_3D_M_ZETA_PITCH          0x022CU
#define NV43_3D_M_COLOR2_PITCH        0x0280U
#define NV43_3D_M_COLOR3_PITCH        0x0284U
#define NV43_3D_M_COLOR2_OFFSET       0x0288U
#define NV43_3D_M_COLOR3_OFFSET       0x028CU
#define NV43_3D_M_VIEWPORT_TX_ORIGIN  0x02B8U
#define NV43_3D_M_VIEWPORT_CLIP_MODE  0x02BCU
#define NV43_3D_M_VIEWPORT_CLIP_HORIZ 0x02C0U
#define NV43_3D_M_DITHER_ENABLE       0x0300U
#define NV43_3D_M_ALPHA_FUNC_ENABLE   0x0304U
#define NV43_3D_M_ALPHA_FUNC_FUNC     0x0308U
#define NV43_3D_M_ALPHA_FUNC_REF      0x030CU
#define NV43_3D_M_BLEND_FUNC_ENABLE   0x0310U
#define NV43_3D_M_BLEND_FUNC_SRC      0x0314U
#define NV43_3D_M_BLEND_FUNC_DST      0x0318U
#define NV43_3D_M_BLEND_EQUATION      0x0320U
#define NV43_3D_M_COLOR_MASK          0x0324U
#define NV43_3D_M_STENCIL_ENABLE0     0x0328U
#define NV43_3D_M_STENCIL_MASK0       0x032CU
#define NV43_3D_M_STENCIL_ENABLE1     0x0348U
#define NV43_3D_M_SHADE_MODEL         0x0368U
#define NV43_3D_M_MRT_BLEND_ENABLE    0x036CU
#define NV43_3D_M_MRT_COLOR_MASK      0x0370U
#define NV43_3D_M_COLOR_LOGIC_OP_EN   0x0374U
#define NV43_3D_M_COLOR_LOGIC_OP_OP   0x0378U
#define NV43_3D_M_DEPTH_BOUNDS_EN     0x0380U
#define NV43_3D_M_DEPTH_RANGE_NEAR    0x0394U
#define NV43_3D_M_MIPMAP_ROUNDING     0x03B0U
#define NV43_3D_M_LINE_SMOOTH_ENABLE  0x03BCU
#define NV43_3D_M_SCISSOR_HORIZ       0x08C0U
#define NV43_3D_M_SCISSOR_VERT        0x08C4U
#define NV43_3D_M_FP_ACTIVE_PROGRAM   0x08E4U
#define NV43_3D_M_VIEWPORT_HORIZ      0x0A00U
#define NV43_3D_M_VIEWPORT_VERT       0x0A04U
#define NV43_3D_M_VIEWPORT_TRANSLATE  0x0A20U
#define NV43_3D_M_POLYGON_OFFSET_PT   0x0A60U
#define NV43_3D_M_DEPTH_FUNC          0x0A6CU
#define NV43_3D_M_DEPTH_WRITE_ENABLE  0x0A70U
#define NV43_3D_M_DEPTH_TEST_ENABLE   0x0A74U
#define NV43_3D_M_POLYGON_OFFSET_FAC  0x0A78U
#define NV43_3D_M_TEX_FILTER_OPT0     0x0B00U
#define NV43_3D_M_UNK_0B40            0x0B40U
#define NV43_3D_M_VP_UPLOAD_INST0     0x0B80U
#define NV43_3D_M_VERTEX_TWO_SIDE_EN  0x142CU
#define NV43_3D_M_FP_REG_CONTROL      0x1450U
#define NV43_3D_M_FLATSHADE_FIRST     0x1454U
#define NV43_3D_M_EDGEFLAG            0x145CU
#define NV43_3D_M_VP_CLIP_PLANES_EN   0x1478U
#define NV43_3D_M_POLY_STIPPLE_EN     0x147CU
#define NV43_3D_M_POLY_STIPPLE_PAT    0x1480U
#define NV43_3D_M_VTXBUF0             0x1680U
#define NV43_3D_M_VTX_CACHE_INV_1710  0x1710U
#define NV43_3D_M_VTX_CACHE_INVALIDATE 0x1714U
#define NV43_3D_M_R1718               0x1718U
#define NV43_3D_M_VB_ELEMENT_BASE     0x173CU
#define NV43_3D_M_VTXFMT0             0x1740U
#define NV43_3D_M_QUERY_ENABLE        0x17CCU
#define NV43_3D_M_VERTEX_BEGIN_END    0x1808U
#define NV43_3D_M_VB_VERTEX_BATCH     0x1814U
#define NV43_3D_M_POLYGON_MODE_FRONT  0x1828U
#define NV43_3D_M_POLYGON_MODE_BACK   0x182CU
#define NV43_3D_M_CULL_FACE           0x1830U
#define NV43_3D_M_FRONT_FACE          0x1834U
#define NV43_3D_M_POLY_SMOOTH_EN      0x1838U
#define NV43_3D_M_CULL_FACE_ENABLE    0x183CU
#define NV43_3D_M_TEX_SIZE1_0         0x1840U
#define NV43_3D_M_TEX_OFFSET0         0x1A00U
#define NV43_3D_M_TEX_FORMAT0         0x1A04U
#define NV43_3D_M_TEX_WRAP0           0x1A08U
#define NV43_3D_M_TEX_ENABLE0         0x1A0CU
#define NV43_3D_M_TEX_SWIZZLE0        0x1A10U
#define NV43_3D_M_TEX_FILTER0         0x1A14U
#define NV43_3D_M_TEX_NPOT_SIZE0      0x1A18U
#define NV43_3D_M_FP_CONTROL          0x1D60U
#define NV43_3D_M_CONST_READ_LIMITS   0x1D64U
#define NV43_3D_M_DEPTH_CONTROL       0x1D78U
#define NV43_3D_M_MULTISAMPLE_CTL     0x1D7CU
#define NV43_3D_M_COORD_CONVENTIONS   0x1D88U
#define NV43_3D_M_PRIM_RESTART_EN     0x1DACU
#define NV43_3D_M_LINE_STIPPLE_EN     0x1DB4U
#define NV43_3D_M_ENGINE              0x1E94U
#define NV43_3D_M_RENDER_ENABLE       0x1E98U
#define NV43_3D_M_VP_UPLOAD_FROM_ID   0x1E9CU
#define NV43_3D_M_VP_START_FROM_ID    0x1EA0U
#define NV43_3D_M_ZCULL_CONTROL0      0x1EA4U
#define NV43_3D_M_POINT_SPRITE        0x1EE8U
#define NV43_3D_M_TRANSFORM_TIMEOUT   0x1EF8U
#define NV43_3D_M_ATTRIB_COLOR        0x1FC4U
#define NV43_3D_M_ATTRIB_TEX_COORD    0x1FC8U
#define NV43_3D_M_ATTRIB_TEX_COORD_EX 0x1FCCU
#define NV43_3D_M_ATTRIB_UCLIP0       0x1FD0U
#define NV43_3D_M_ATTRIB_UCLIP1       0x1FD4U
#define NV43_3D_M_TEX_CACHE_CTL       0x1FD8U
#define NV43_3D_M_VP_ATTRIB_EN        0x1FF0U
#define NV43_3D_M_VP_RESULT_EN        0x1FF4U

/* Per-unit texture method strides: TEX_*0 + 0x20 * unit, TEX_SIZE1 is
 * 0x1840 + 4 * unit, TEX_FILTER_OPTIMIZATION is 0x0B00 + 4 * unit. */
#define NV43_3D_M_TEX_UNIT_STRIDE     0x20U

/* Field encodings (public NV40 3D bitfield layout). */
#define NV43_3D_RT_FMT_COLOR_X8R8G8B8   0x00000005U
#define NV43_3D_RT_FMT_COLOR_A8R8G8B8   0x00000008U
#define NV43_3D_RT_FMT_ZETA_Z24S8       0x00000040U
#define NV43_3D_RT_FMT_TYPE_LINEAR      0x00000100U
#define NV43_3D_RT_ENABLE_COLOR0        0x00000001U

#define NV43_3D_BLEND_ONE               0x0001U
#define NV43_3D_BLEND_SRC_ALPHA         0x0302U
#define NV43_3D_BLEND_ONE_MINUS_SRC_ALPHA 0x0303U
#define NV43_3D_BLEND_FUNC_ADD          0x8006U

#define NV43_3D_FUNC_ALWAYS             0x0207U
#define NV43_3D_CULL_BACK               0x0405U
#define NV43_3D_FRONT_FACE_CCW          0x0901U
#define NV43_3D_POLY_MODE_FILL          0x1B02U
#define NV43_3D_SHADE_SMOOTH            0x1D01U
#define NV43_3D_BEGIN_END_TRI_STRIP     0x0006U
#define NV43_3D_BEGIN_END_STOP          0x0000U

#define NV43_3D_VTXFMT_V32_FLOAT        0x00000002U
/* Unified 8-stream vertex layout (plan 7.4-3 / 4-pass glass):
 *   a0 pos, a1 COL0 (tint), a2 COL1 (highlight alpha),
 *   a3..a7 f[TEX0..TEX4] (centre + the four blur taps).
 * Each stream is a float4, 128 byte stride. */
#define NV43_3D_VERT_STRIDE             128U
#define NV43_3D_VERT_STREAMS            8U
#define NV43_3D_VTXFMT_F32X4 \
    (NV43_3D_VTXFMT_V32_FLOAT | (4U << 4) | (NV43_3D_VERT_STRIDE << 8))
#define NV43_3D_VP_ATTRIB_MASK          0x000000FFU

/* Linear NPOT A8R8G8B8 RECT texture (plan 7.4-2). */
#define NV43_3D_TEXFMT_FORMAT_A8R8G8B8  0x00000500U
#define NV43_3D_TEXFMT_LINEAR           0x00002000U
#define NV43_3D_TEXFMT_RECT             0x00004000U
#define NV43_3D_TEXFMT_NO_BORDER        0x00000008U
#define NV43_3D_TEXFMT_DIMS_2D          0x00000020U
#define NV43_3D_TEXFMT_DMA0             0x00000001U
#define NV43_3D_TEXFMT_UNK15            0x00008000U
#define NV43_3D_TEXFMT_MIP_COUNT_1      (1U << 16)
#define NV43_3D_TEXEN_ENABLE            0x80000000U
#define NV43_3D_TEXWRAP_CLAMP_U         (3U | (3U << 8) | (3U << 16))
/* NV40 TEX_FILTER bit 13 (0x2000) is required on real silicon but is
 * unnamed in Envytools.  Mesa programs it for every sampler and in its NV40
 * blit path: nv30_texture.c ("so->filt = filter_mode(cso) | 0x00002000") and
 * nv30_transfer.c ("MIN_LINEAR | MAG_LINEAR | 0x00002000", likewise for
 * NEAREST).  The v26A454a1 6600LE log trapped at mthd=0x1a14 (TEX_FILTER0)
 * with data=0x02020000, i.e. this value without bit 13. */
#define NV43_3D_TEXFILTER_UNK13         0x00002000U
#define NV43_3D_TEXFILTER_NEAREST       (NV43_3D_TEXFILTER_UNK13 | 0x00010000U | 0x01000000U)
#define NV43_3D_TEXFILTER_LINEAR        (NV43_3D_TEXFILTER_UNK13 | 0x00020000U | 0x02000000U)
/* S0 selects S1 for all components, S1 writes identity swizzle. */
#define NV43_3D_TEXSWZ_IDENTITY         0x0000AAE4U

/* FP_ACTIVE_PROGRAM DMA selector bit, ENGINE mode, RENDER_ENABLE, DEPTH_CONTROL. */
#define NV43_3D_FP_DMA0                 0x00000001U
/* NV40_3D ENGINE (0x1E94): 0x00000103 selects NV40 window-space pass-through
 * VP + FP mode (matching Mesa nv30_transfer.c and nv30_draw.c when vertices
 * carry screen-space pixel coordinates with VIEWPORT_TRANSLATE=(0,0,0,0) and
 * VIEWPORT_SCALE=(1,1,1,1), bypassing clip-space frustum clipping).  Normal
 * clip-space VP mode uses 0x00000011; bare 0x00000001 leaves VP/pass-through
 * bits unset on NV40/NV43 silicon. */
#define NV43_3D_ENGINE_PASSTHRU         0x00000103U
/* NV40_3D RENDER_ENABLE (0x1E98): mode in bits [25:24] must be 1 (always
 * render); 0 disables rendering on real NV40/NV43 silicon. */
#define NV43_3D_RENDER_ENABLE_ALWAYS    0x01000000U
/* NV40_3D DEPTH_CONTROL (0x1D78): bit 0=0 (no z near/far clip), bit 4=1
 * (clamp depth), matching Mesa nv30_state.c when depth_clip_near is false. */
#define NV43_3D_DEPTH_CTL_CLAMP         0x00000010U
#define NV43_3D_MIPMAP_ROUNDING_DOWN    0x00100000U
#define NV43_3D_LOGIC_OP_COPY           0x00001503U
/* VP_RESULT_EN: COL0 (o[1]) -> bit0, COL1 (o[2]) -> bit1,
 * TEXn (o[7+n]) -> bit(14+n).  HPOS (o[0]) is always written. */
#define NV43_3D_VP_RESULT_COL0          0x00000001U
#define NV43_3D_VP_RESULT_COL1          0x00000002U
#define NV43_3D_VP_RESULT_TEX(n)        (0x00004000U << (n))
#define NV43_3D_VP_RESULT_ALL \
    (NV43_3D_VP_RESULT_COL0 | NV43_3D_VP_RESULT_COL1 | \
     NV43_3D_VP_RESULT_TEX(0) | NV43_3D_VP_RESULT_TEX(1) | \
     NV43_3D_VP_RESULT_TEX(2) | NV43_3D_VP_RESULT_TEX(3) | \
     NV43_3D_VP_RESULT_TEX(4))

/* ------------------------------------------------------------------------- */
/* VRAM layout & dynamic surface heap (plan 7.3)                              */
/* ------------------------------------------------------------------------- */
#define NV43_3D_SURF_MAX      64
#define NV43_3D_BLOCK_MAX     128
#define NV43_3D_ATLAS_BYTES   (1024U * 1024U)  /* fixed Shader & UI Atlas pool */
#define NV43_3D_ALIGN          64U
#define NV43_3D_TEX_UNITS      2

/* Offsets inside the Shader & UI Atlas pool.  NV40 FP_ACTIVE_PROGRAM masks
 * the program base address to 256-byte alignment (bits [31:8], with DMA0/DMA1
 * in bits [1:0]), so atlas_off and every FP30 program offset are 256B aligned. */
#define NV43_3D_AT_FP_SOLID   0x0000U  /* fp_solid            8 dwords (0x000..0x01F) */
#define NV43_3D_AT_FP_TEX     0x0100U  /* fp_tex_tint        12 dwords (0x100..0x12F) */
#define NV43_3D_AT_FP_BLUR    0x0200U  /* fp_blur_separable  64 dwords (0x200..0x2FF) */
#define NV43_3D_AT_FP_GLASS   0x0300U  /* fp_crystal_glass   40 dwords (0x300..0x39F) */
#define NV43_3D_AT_GLASS_TEX  0x1000U  /* 64x64 crystal mask/highlight atlas (16 KiB) */
#define NV43_3D_AT_GLASS_TEX_BYTES (64U * 64U * 4U)
#define NV43_3D_AT_VERT       0x5000U  /* per-quad vertex slots */
#define NV43_3D_AT_VERT_SZ    512U     /* 4 vertices x 128 byte stride */
#define NV43_3D_AT_VERT_SLOTS 96U      /* 0x5000..0x11000 */

/* Crystal glass mask / highlight atlas geometry (plan 7.4-3). */
#define NV43_GLASS_TEX_SIDE   64
#define NV43_GLASS_TEX_PITCH  (NV43_GLASS_TEX_SIDE * 4)
#define NV43_GLASS_CAP        8    /* corner cap block in atlas texels */
#define NV43_GLASS_CORNER_R   8    /* Neko Crystal corner radius in px (== atlas texels) */
#define NV43_GLASS_SOLID_X    16   /* flat "solid + highlight" block */
#define NV43_GLASS_SOLID_W    32
#define NV43_GLASS_SOLID_Y    16
#define NV43_GLASS_SOLID_H    48

#define NV43_3D_FRONT_OFF     0x00000000U  /* DWM Front Scanout FB */

/* Off-screen self-test geometry (32x32 RT, 16x16 textured quad). */
#define NV43_3D_SELF_SIZE     32
#define NV43_3D_SELF_TEX      16
#define NV43_3D_SELF_DEST_X   8
#define NV43_3D_SELF_DEST_Y   8
#define NV43_3D_SELF_SOLID    0xFF2A6CD0U
#define NV43_3D_SELF_SENTINEL 0x5A5AA5A5U  /* pre-draw RT sentinel for readback diagnostics */
#define NV43_3D_SELF_BG       0xFF203040U  /* blur / glass stage background */
#define NV43_3D_SELF_TINT     0xFF0000FFU  /* opaque tint used by the glass checks */

#define NV43_3D_WAIT_SPIN     100000U

/* Cached 3D state flags. */
#define NV43_3D_F_STATIC      0x01U  /* object bound + static pipeline state valid */

/* Fragment program ids (index into g_nv43_fp_tbl + 1). */
#define NV43_3D_FP_NONE       0U
#define NV43_3D_FP_SOLID_P    1U
#define NV43_3D_FP_TEX_P      2U
#define NV43_3D_FP_BLUR_P     3U
#define NV43_3D_FP_GLASS_P    4U

typedef struct {
    uint16_t used;
    uint16_t w;
    uint16_t h;
    uint32_t off;
    uint32_t size;
    uint32_t pitch;
    uint32_t format;
    uint32_t fixed;   /* 1 = handle aliases the fixed Back RT, not heap backed */
    volatile uint8_t* map; /* Persistent BAR1 WC mapping for fast rect uploads */
} nv43_3d_surf_t;

typedef struct {
    uint32_t off;
    uint32_t size;
    uint8_t  used;
} nv43_3d_block_t;

typedef struct {
    int      active;         /* layout + self-test good for the current mode */
    int      layout_ready;   /* [0..work_off) partition valid */
    int      faulted;        /* sticky 3D fault (DWM caps forced to 0) */
    int      obj_ready;      /* NV40_3D object registered in RAMHT/PRAMIN */
    int      selftest_done;  /* off-screen readback self-test passed */
    int      blur_ready;     /* blur + crystal glass passes verified */
    int      back_handle_issued; /* fixed Back RT handle handed out */
    int      frame_open;
    int      draws_pending;
    uint32_t flags;
    uint32_t cur_fp;         /* NV43_3D_FP_* */
    uint32_t cur_blend;      /* cached blend enable */
    int      tex_valid[NV43_3D_TEX_UNITS];
    uint32_t tex_off[NV43_3D_TEX_UNITS];
    uint32_t tex_pitch[NV43_3D_TEX_UNITS];
    uint32_t tex_npot[NV43_3D_TEX_UNITS];
    uint32_t tex_filter[NV43_3D_TEX_UNITS];
    /* VRAM partition (64B aligned, all inside [0..work_off)). */
    uint32_t front_off;
    uint32_t back_off;
    uint32_t blur_a_off;
    uint32_t blur_b_off;
    uint32_t blur_bytes;
    uint32_t blur_w;
    uint32_t blur_h;
    uint32_t blur_pitch;
    uint32_t atlas_off;
    uint32_t heap_start;
    uint32_t heap_end;
    uint32_t mode_w;      /* desktop mode the layout was built for */
    uint32_t mode_h;
    uint32_t mode_pitch;
    uint32_t rt_w;        /* current render target (Back RT / blur / off-screen) */
    uint32_t rt_h;
    uint32_t rt_pitch;
    uint32_t rt_off;
    uint32_t rt_fmt;
    uint32_t vert_slot;
    volatile uint32_t* vert_map; /* Persistent BAR1 WC mapping for vertex slots */
    nv43_3d_surf_t  surf[NV43_3D_SURF_MAX];
    nv43_3d_block_t block[NV43_3D_BLOCK_MAX];
    int      block_count;
} nv43_3d_state_t;

static nv43_3d_state_t g_nv43_3d;

typedef struct {
    int32_t u0, v0, u1, v1; /* Q16.16 texture coordinates at the quad corners */
} nv43_3d_uv_t;

/* ------------------------------------------------------------------------- */
/* Integer IEEE-754 single precision construction (no floating-point in Ring 0) */
/* ------------------------------------------------------------------------- */
static int nv43_f32_msb32(uint32_t v) {
    int b = 0;
    while (v >>= 1U) ++b;
    return b; /* floor(log2(v)) for v != 0 */
}

/* Build sign|exponent|mantissa for value = mag * 2^exp2 (mag != 0) with
 * round-to-nearest-even into the 24 bit significand. */
static uint32_t nv43_f32_from_scaled(uint32_t mag, int exp2, int negative) {
    if (mag == 0U) return negative ? 0x80000000U : 0U;
    int msb = nv43_f32_msb32(mag);
    int exp = msb + exp2;
    int shift = 23 - msb;
    uint32_t q;
    if (shift >= 0) {
        q = mag << shift; /* exact: mag < 2^(msb+1) */
    } else {
        int r = -shift;
        q = mag >> r;
        uint32_t half = 1U << (r - 1);
        uint32_t rem = mag & ((1U << r) - 1U);
        if (rem > half || (rem == half && (q & 1U))) q++;
        if (q == (1U << 24)) {
            q >>= 1;
            exp++;
        }
    }
    int biased = exp + 127;
    uint32_t sign = negative ? 0x80000000U : 0U;
    if (biased <= 0) return sign;            /* underflow to (signed) zero */
    if (biased >= 255) return sign | 0x7F800000U;
    return sign | ((uint32_t)biased << 23) | (q & 0x7FFFFFU);
}

/* int32 -> IEEE-754 single (screen coordinates). */
static uint32_t nv43_f32_from_i32(int32_t v) {
    int negative = v < 0;
    uint32_t mag = negative ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
    return nv43_f32_from_scaled(mag, 0, negative);
}

/* Q16.16 fixed point -> IEEE-754 single (sub-pixel texture coords). */
static uint32_t nv43_f32_from_q16(int32_t q16) {
    int negative = q16 < 0;
    uint32_t mag = negative ? (uint32_t)(-(int64_t)q16) : (uint32_t)q16;
    return nv43_f32_from_scaled(mag, -16, negative);
}

/* 8 bit UNORM -> IEEE-754 single (c / 255, correctly rounded). */
static uint32_t nv43_f32_from_u8_norm(uint8_t c) {
    if (c == 0U) return 0U;
    if (c == 255U) return 0x3F800000U;
    int msb = nv43_f32_msb32((uint32_t)c);  /* 0..7 */
    int exp = msb - 8;
    uint64_t num = (uint64_t)c << (31 - msb);
    uint64_t q = num / 255U;
    uint64_t rem = num % 255U;
    if (rem * 2U > 255U || (rem * 2U == 255U && (q & 1U))) q++;
    if (q == (1U << 24)) {
        q >>= 1;
        exp++;
    }
    return ((uint32_t)(exp + 127) << 23) | ((uint32_t)q & 0x7FFFFFU);
}

/* ------------------------------------------------------------------------- */
/* Pushbuffer / fault plumbing                                                */
/* ------------------------------------------------------------------------- */
static void nv43_3d_fault(const char* reason);

static int nv43_3d_submit(const uint32_t* words, uint32_t count) {
    if (g_nv43_3d.faulted) return 0;
    if (!nv43_submit(words, count)) {
        nv43_3d_fault("pushbuffer emit rejected");
        return 0;
    }
    g_nv43_3d.draws_pending = 1;
    return 1;
}

#define NV43_3D_SUBMIT(...) nv43_3d_submit((const uint32_t[]){__VA_ARGS__}, \
    (uint32_t)(sizeof((const uint32_t[]){__VA_ARGS__}) / sizeof(uint32_t)))
#define NV43_3D_P(method, count) NV43_PACKET(NV43_SUB_3D, (method), (count))

/* Wait for the shared NV43 pushbuffer to drain, faulting only the 3D path.
 * nv43_wait_idle() (2D) intentionally stays untouched: a 3D timeout must not
 * take down the 2D engine, scanout or the hardware cursor. */
static int nv43_3d_wait_idle(void) {
    if (g_nv43_3d.faulted) return 0;
    if (!g_nv43.pending) return 1;
    if (!g_nv43.user) {
        nv43_3d_fault("no user channel mapping");
        return 0;
    }
    for (unsigned int i = 0; i < NV43_3D_WAIT_SPIN; ++i) {
        uint32_t get = pdv_mmio_read32(g_nv43.user + NV43_USER_GET);
        if ((get & 3U) || get > NV43_CMD_BYTES) {
            nv43_3d_fault("invalid DMA_GET");
            return 0;
        }
        if (nv43_read(NV43_PFIFO_INTR) || nv43_read(NV43_PGRAPH_INTR)) {
            nv43_3d_fault("PFIFO/PGRAPH interrupt");
            return 0;
        }
        if (get == g_nv43.put * 4U &&
            (nv43_read(NV43_PFIFO_CACHE_STATUS) & NV43_PFIFO_CACHE_EMPTY) &&
            nv43_read(NV43_PGRAPH_STATUS) == 0U) {
            if (nv43_read(NV43_PFIFO_INTR) || nv43_read(NV43_PGRAPH_INTR)) {
                nv43_3d_fault("PFIFO/PGRAPH interrupt");
                return 0;
            }
            g_nv43.pending = 0;
            g_nv43_3d.draws_pending = 0;
            return 1;
        }
        __asm__ __volatile__("pause");
    }
    nv43_3d_fault("idle timeout");
    return 0;
}

/* Ensure NV43 CRTC uses MMIO PCRTC_START (bit 0) and latches start-address
 * flips on VSYNC rather than HSYNC (clear bit 1 = NV10 START_ADDRESS_HSYNC). */
static void nv43_3d_config_vsync_start(void) {
    if (!g_nv43.eligible || !g_regs) return;
    uint32_t cfg = nvidia_pcrtc_read(NV_CRTC_CONFIG_REG);
    uint32_t want = (cfg & ~NV_CRTC_CONFIG_HSYNC_START) | NV_CRTC_CONFIG_MMIO_START;
    if (cfg != want) nvidia_pcrtc_write(NV_CRTC_CONFIG_REG, want);
}

/* Wait for one hardware VBlank edge on the active CRTC head after writing
 * NV_CRTC_START_REG so the VSYNC-latched flip has actually taken effect before
 * the old Front FB is recycled as the next frame's Back RT.  Monitor both
 * PCRTC_INTR_0 bit 0 and the VGA 0x3DA bit 3 rising edge in the same bounded
 * loop so boards that gate PCRTC_INTR_0 when masked never stall waiting for
 * the fallback timeout. */
static void nv43_3d_wait_vblank_latch(void) {
    if (!g_regs) return;
    nvidia_pcrtc_write(NV_PCRTC_INTR_0, 1U);
    (void)nvidia_pcrtc_read(NV_PCRTC_INTR_0);
    volatile unsigned char* pcio = nvidia_pcio();
    unsigned int status_port = pcio ? nvidia_vga_status_port() : 0U;
    int prev_vb = pcio ? ((pdv_mmio_read8(pcio + status_port) & 0x08U) != 0U) : 0;
    for (unsigned int i = 0; i < 40000U; ++i) {
        if (nvidia_pcrtc_read(NV_PCRTC_INTR_0) & 1U) {
            nvidia_pcrtc_write(NV_PCRTC_INTR_0, 1U);
            return;
        }
        if (pcio) {
            int cur_vb = (pdv_mmio_read8(pcio + status_port) & 0x08U) != 0U;
            if (cur_vb && !prev_vb) return;
            prev_vb = cur_vb;
        }
        __asm__ __volatile__("pause");
    }
}

/* Restore the scanout to the DWM Front FB at VRAM offset 0x00000000.  The DWM
 * pipeline is only ever enabled when the kernel 2D LFB already lives at
 * offset 0 (see nv43_3d_configure), so this is simultaneously the crisp
 * "Front FB" fallback and the 2D desktop buffer the CPU/2D compositor uses. */
static void nv43_3d_restore_scanout(void) {
    if (!g_nv43.eligible || !g_regs) return;
    nv43_3d_config_vsync_start();
    nvidia_pcrtc_write(NV_CRTC_START_REG, NV43_3D_FRONT_OFF);
    (void)nvidia_pcrtc_read(NV_CRTC_START_REG);
}

static void nv43_3d_status_text(void) {
    if (g_nv43_3d.faulted) {
        g_status = g_nv43.cursor_ready ? "NV43 2D + HW Cursor active (3D DWM fault)"
                                       : "NV43 2D active (3D DWM fault)";
    } else if (g_nv43_3d.active && g_nv43_3d.selftest_done) {
        g_status = g_nv43.cursor_ready ? "NV43 2D + 3D DWM Crystal + HW Cursor active"
                                       : "NV43 2D + 3D DWM Crystal active";
    }
}

/* Drop every surface handle and reserve nothing: the heap is rebuilt by the
 * next successful nv43_3d_configure(). */
static void nv43_3d_layout_clear(void) {
    for (int i = 0; i < NV43_3D_SURF_MAX; ++i) g_nv43_3d.surf[i] = (nv43_3d_surf_t){0};
    for (int i = 0; i < NV43_3D_BLOCK_MAX; ++i) g_nv43_3d.block[i] = (nv43_3d_block_t){0};
    g_nv43_3d.block_count = 0;
    g_nv43_3d.layout_ready = 0;
    g_nv43_3d.frame_open = 0;
    g_nv43_3d.vert_slot = 0;
    g_nv43_3d.vert_map = NULL;
    for (int u = 0; u < NV43_3D_TEX_UNITS; ++u) g_nv43_3d.tex_valid[u] = 0;
    g_nv43_3d.blur_ready = 0;
    g_nv43_3d.back_handle_issued = 0;
    g_nv43_3d.flags &= ~NV43_3D_F_STATIC;
}

/* Runtime fault isolation (plan 7.4-5): clear the DWM capabilities, put the
 * scanout back on Front FB 0x00000000 and leave 2D / scanout / HW cursor
 * completely intact.  The 2D engine keeps running on the shared ring; if the
 * FIFO itself is wedged the existing nv43_wait_idle() path degrades 2D to the
 * CPU LFB as it already did before Phase 5. */
static void nv43_3d_fault(const char* reason) {
    if (g_nv43_3d.faulted) return;
    uint32_t pf_intr = g_regs ? nv43_read(NV43_PFIFO_INTR) : 0U;
    uint32_t pf_cache = g_regs ? nv43_read(NV43_PFIFO_CACHE_STATUS) : 0U;
    uint32_t pf_get = g_nv43.user ? pdv_mmio_read32(g_nv43.user + NV43_USER_GET) : 0U;
    uint32_t pf_put = g_nv43.put * 4U;
    uint32_t pg_intr = g_regs ? nv43_read(NV43_PGRAPH_INTR) : 0U;
    uint32_t pg_nstatus = g_regs ? nv43_read(0x400104U) : 0U;
    uint32_t pg_nsource = g_regs ? nv43_read(0x400108U) : 0U;
    uint32_t pg_addr = g_regs ? nv43_read(0x400704U) : 0U;
    uint32_t pg_data = g_regs ? nv43_read(0x400708U) : 0U;
    uint32_t pg_subc = (pg_addr >> 16) & 7U;
    uint32_t pg_mthd = pg_addr & 0x1FFCU;
    uint32_t pg_class = g_regs
        ? (nv43_read(0x400160U + pg_subc * 4U) & 0xFFFFU) : 0U;
    uint32_t pf_pull0 = g_regs ? nv43_read(NV43_PFIFO_CACHE1_PULL0) : 0U;
    uint32_t pf_pull1 = g_regs ? nv43_read(NV43_PFIFO_CACHE1_PULL1) : 0U;
    uint32_t pf_hash = g_regs ? nv43_read(NV43_PFIFO_CACHE1_HASH) : 0U;
    uint32_t pf_cget = g_regs ? nv43_read(NV43_PFIFO_CACHE1_GET) : 0U;
    uint32_t pf_cmthd = 0U;
    uint32_t pf_cdata = 0U;
    if (g_regs && (pf_intr & 1U)) {
        uint32_t ptr = (pf_cget & 0x7FFU) >> 2;
        pf_cmthd = nv43_read(NV43_PFIFO_CACHE1_METHOD + ptr * 8U);
        pf_cdata = nv43_read(NV43_PFIFO_CACHE1_DATA + ptr * 8U);
    }
    g_nv43_3d.faulted = 1;
    g_nv43_3d.active = 0;
    g_nv43_3d.obj_ready = 0;
    g_nv43_3d.draws_pending = 0;
    g_nv43_3d.frame_open = 0;
    nv43_3d_layout_clear();
    /* Acknowledge any pending PFIFO/PGRAPH interrupt, then reset and rebind
     * the shared PFIFO+PGRAPH engines cleanly for 2D so a stalled 3D puller
     * (e.g. CACHE_ERROR) never leaves subsequent 2D waits wedged. */
    if (g_regs) {
        nv43_write(NV43_PFIFO_INTR, 0xFFFFFFFFU);
        nv43_write(NV43_PGRAPH_INTR, 0xFFFFFFFFU);
    }
    g_nv43.pending = 0;
    nv43_recover_2d_engine();
    nv43_3d_restore_scanout();
    nv43_3d_status_text();
    klog_info("[NV43] 3D DWM disabled (%s); PFIFO intr=%08x cache=%08x GET=%08x PUT=%08x",
              reason, pf_intr, pf_cache, pf_get, pf_put);
    klog_info("[NV43] 3D PGRAPH intr=%08x nstatus=%08x nsource=%08x class=%04x subc=%u mthd=%04x data=%08x",
              pg_intr, pg_nstatus, pg_nsource, pg_class, pg_subc, pg_mthd, pg_data);
    if (pf_intr & 1U) {
        klog_info("[NV43] 3D PFIFO CACHE_ERROR: GET=%08x PULL0=%08x PULL1=%08x "
                  "HASH=%08x cache_subc=%u cache_mthd=%04x cache_data=%08x",
                  pf_cget, pf_pull0, pf_pull1, pf_hash,
                  (unsigned)((pf_cmthd >> 13) & 7U),
                  (unsigned)(pf_cmthd & 0x1FFCU), pf_cdata);
    }
    if (pg_mthd == NV43_3D_M_DMA_FENCE && g_nv43.pramin) {
        uint32_t dbase = (NV43_3D_DMA_INST - 0x1000U) * 4U;
        klog_info("[NV43] 3D DMA_FENCE data=0x%08x (null handle is 0) "
                  "DMA object w0=%08x w1=%08x w2=%08x w3=%08x\n",
                  pg_data, g_nv43.pramin[dbase], g_nv43.pramin[dbase + 1U],
                  g_nv43.pramin[dbase + 2U], g_nv43.pramin[dbase + 3U]);
    }
}

/* ------------------------------------------------------------------------- */
/* VRAM helpers                                                               */
/* ------------------------------------------------------------------------- */
static uint32_t nv43_3d_align64(uint32_t v) { return (v + 63U) & ~63U; }

static int nv43_3d_vram_write(uint32_t off, const uint32_t* src, uint32_t words) {
    if (!words) return 1;
    volatile uint32_t* dst =
        (volatile uint32_t*)g_kapi->mmio_map_wc(g_bar1 + off, (size_t)words * 4U);
    if (!dst) return 0;
    for (uint32_t i = 0; i < words; ++i) dst[i] = src[i];
    __asm__ __volatile__("" ::: "memory");
    g_kapi->fb_flush();
    (void)dst[0]; /* Drain posted PCIe BAR1 writes to VRAM. */
    return 1;
}

static int nv43_3d_range_ok(uint32_t off, uint32_t size) {
    if (!g_nv43_3d.layout_ready) return 0;
    if (!size || (off & (NV43_3D_ALIGN - 1U))) return 0;
    if (off < g_nv43_3d.heap_start) return 0;
    if (off >= g_nv43_3d.heap_end) return 0;
    if ((uint64_t)size > (uint64_t)g_nv43_3d.heap_end - (uint64_t)off) return 0;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* 64B aligned first-fit surface heap with neighbour coalescing               */
/* ------------------------------------------------------------------------- */
static int nv43_3d_heap_alloc(uint32_t size, uint32_t* out_off) {
    if (!size || !out_off || !g_nv43_3d.layout_ready) return 0;
    size = nv43_3d_align64(size);
    size_t need = (size_t)size;
    for (int i = 0; i < g_nv43_3d.block_count; ++i) {
        nv43_3d_block_t* b = &g_nv43_3d.block[i];
        if (b->used || b->size < need) continue;
        uint32_t rest = b->size - size;
        if (rest >= NV43_3D_ALIGN) {
            if (g_nv43_3d.block_count >= NV43_3D_BLOCK_MAX) continue;
            for (int j = g_nv43_3d.block_count; j > i + 1; --j)
                g_nv43_3d.block[j] = g_nv43_3d.block[j - 1];
            g_nv43_3d.block_count++;
            b = &g_nv43_3d.block[i];
            g_nv43_3d.block[i + 1].off = b->off + size;
            g_nv43_3d.block[i + 1].size = rest;
            g_nv43_3d.block[i + 1].used = 0;
            b->size = size;
        }
        if (!nv43_3d_range_ok(b->off, b->size)) continue;
        if (!nv43_range_is_linear(b->off, b->size)) continue;
        b->used = 1;
        *out_off = b->off;
        return 1;
    }
    return 0;
}

static void nv43_3d_heap_free(uint32_t off) {
    for (int i = 0; i < g_nv43_3d.block_count; ++i) {
        nv43_3d_block_t* b = &g_nv43_3d.block[i];
        if (b->used == 0 || b->off != off) continue;
        b->used = 0;
        /* Merge with the next neighbour first, then with the previous one. */
        if (i + 1 < g_nv43_3d.block_count &&
            g_nv43_3d.block[i + 1].used == 0 &&
            (uint64_t)b->off + b->size == g_nv43_3d.block[i + 1].off) {
            b->size += g_nv43_3d.block[i + 1].size;
            for (int j = i + 1; j + 1 < g_nv43_3d.block_count; ++j)
                g_nv43_3d.block[j] = g_nv43_3d.block[j + 1];
            g_nv43_3d.block_count--;
        }
        if (i > 0 && g_nv43_3d.block[i - 1].used == 0 &&
            (uint64_t)g_nv43_3d.block[i - 1].off + g_nv43_3d.block[i - 1].size ==
                g_nv43_3d.block[i].off) {
            g_nv43_3d.block[i - 1].size += g_nv43_3d.block[i].size;
            for (int j = i; j + 1 < g_nv43_3d.block_count; ++j)
                g_nv43_3d.block[j] = g_nv43_3d.block[j + 1];
            g_nv43_3d.block_count--;
        }
        return;
    }
}

/* ------------------------------------------------------------------------- */
/* Pass-through vertex program (NV40 VP, 4 dwords per instruction)            */
/* ------------------------------------------------------------------------- */
/* One MOV per incoming vertex attribute:
 *   a0 -> o0  (HPOS)   a1 -> o1  (COL0)   a2 -> o2  (COL1)
 *   a3 -> o7  (TEX0)   a4 -> o8  (TEX1)   a5 -> o9  (TEX2)
 *   a6 -> o10 (TEX3)   a7 -> o11 (TEX4)
 * The last instruction carries the VP "last instruction" bit (bit 0 of w3). */
#define NV43_VP_MOV_W0        0x401F9C6CU
#define NV43_VP_MOV_W1(attr)  (0x0040000DU | ((uint32_t)(attr) << 8))
#define NV43_VP_MOV_W2        0x8106C083U
#define NV43_VP_MOV_W3(dst)   (0x6041FF80U | ((uint32_t)(dst) << 2))
#define NV43_VP_MOV_LAST      0x00000001U
#define NV43_3D_VP_OUT_HPOS   0U
#define NV43_3D_VP_OUT_COL0   1U
#define NV43_3D_VP_OUT_COL1   2U
#define NV43_3D_VP_OUT_TEX(n) (7U + (uint32_t)(n))

#define NV43_VP_INSTR(attr, dst) \
    NV43_VP_MOV_W0, NV43_VP_MOV_W1(attr), NV43_VP_MOV_W2, NV43_VP_MOV_W3(dst)

static const uint32_t g_nv43_vp_pass[32] = {
    NV43_VP_INSTR(0, NV43_3D_VP_OUT_HPOS),
    NV43_VP_INSTR(1, NV43_3D_VP_OUT_COL0),
    NV43_VP_INSTR(2, NV43_3D_VP_OUT_COL1),
    NV43_VP_INSTR(3, NV43_3D_VP_OUT_TEX(0)),
    NV43_VP_INSTR(4, NV43_3D_VP_OUT_TEX(1)),
    NV43_VP_INSTR(5, NV43_3D_VP_OUT_TEX(2)),
    NV43_VP_INSTR(6, NV43_3D_VP_OUT_TEX(3)),
    NV43_VP_MOV_W0, NV43_VP_MOV_W1(7), NV43_VP_MOV_W2,
    NV43_VP_MOV_W3(NV43_3D_VP_OUT_TEX(4)) | NV43_VP_MOV_LAST,
};

/* FP30 program table: atlas offset + FP_CONTROL (temporary register count). */
static const struct { uint32_t off, ctrl; } g_nv43_fp_tbl[4] = {
    {NV43_3D_AT_FP_SOLID, NV43_FP_CTRL_SOLID},
    {NV43_3D_AT_FP_TEX,   NV43_FP_CTRL_TEX},
    {NV43_3D_AT_FP_BLUR,  NV43_FP_CTRL_BLUR},
    {NV43_3D_AT_FP_GLASS, NV43_FP_CTRL_GLASS},
};

/* ------------------------------------------------------------------------- */
/* Crystal glass mask + vertical highlight atlas (64x64, pure integer)        */
/* ------------------------------------------------------------------------- */
/* R channel = crystal highlight intensity, A channel = corner coverage mask.
 *   TL cap block  [0,8) x [0,8)   : 8 px quarter-disc coverage, AA 4x4
 *   TR cap block  [56,64) x [0,8) : mirrored top-right corner
 *   solid block   [16,48) x [16,64): mask = 255, vertical highlight gradient
 * The highlight phase of the cap rows matches the top rows of the solid
 * block (cap row j == solid row 16 + j), so the top strip and the body quads
 * produce one continuous crystal highlight. */
static uint32_t nv43_glass_atlas_pixel(int x, int y) {
    int hl = 0;
    uint32_t alpha = 0xFFU;
    int lx = -1;
    if (y < NV43_GLASS_CAP) {
        if (x < NV43_GLASS_CAP) lx = x;
        else if (x >= NV43_GLASS_TEX_SIDE - NV43_GLASS_CAP)
            lx = NV43_GLASS_TEX_SIDE - 1 - x;
    }
    if (lx >= 0) {
        /* 4x4 sub-sample coverage of the 8 px quarter disc centred at (8,8). */
        int cov = 0;
        const int centre = NV43_GLASS_CORNER_R * 8;
        for (int sy = 0; sy < 4; ++sy) {
            for (int sx = 0; sx < 4; ++sx) {
                int fx = lx * 8 + sx * 2 + 1;
                int fy = y * 8 + sy * 2 + 1;
                int dx = fx - centre, dy = fy - centre;
                int outside = (dx < 0 && dy < 0 &&
                               dx * dx + dy * dy > centre * centre);
                if (!outside) cov++;
            }
        }
        alpha = (uint32_t)(cov * 255 / 16);
        hl = (NV43_GLASS_SOLID_H - y) * 255 / NV43_GLASS_SOLID_H;
    } else if (x >= NV43_GLASS_SOLID_X &&
               x < NV43_GLASS_SOLID_X + NV43_GLASS_SOLID_W &&
               y >= NV43_GLASS_SOLID_Y) {
        hl = (NV43_GLASS_TEX_SIDE - y) * 255 / NV43_GLASS_SOLID_H;
    }
    if (hl < 0) hl = 0;
    if (hl > 255) hl = 255;
    return (alpha << 24) | ((uint32_t)hl << 16);
}

static int nv43_3d_upload_glass_atlas(uint32_t off) {
    volatile uint32_t* dst = (volatile uint32_t*)g_kapi->mmio_map_wc(
        g_bar1 + off, NV43_3D_AT_GLASS_TEX_BYTES);
    if (!dst) return 0;
    for (int y = 0; y < NV43_GLASS_TEX_SIDE; ++y)
        for (int x = 0; x < NV43_GLASS_TEX_SIDE; ++x)
            dst[(uint32_t)y * (uint32_t)NV43_GLASS_TEX_SIDE + (uint32_t)x] =
                nv43_glass_atlas_pixel(x, y);
    __asm__ __volatile__("" ::: "memory");
    g_kapi->fb_flush();
    (void)dst[0];
    return 1;
}

/* ------------------------------------------------------------------------- */
/* NV40_3D object registration + static 2D-in-3D state                        */
/* ------------------------------------------------------------------------- */
/* Insert RAMHT handle 0 with the NV4x linear probe starting at hash 0.  Slot
 * 0 is already occupied in our channel by the 2D surface object
 * (0x80000010 hashes to 0), so the null handle normally lands in the next
 * free slot; the hardware lookup for method argument 0 probes the same way. */
static int nv43_3d_insert_null_handle(void) {
    for (uint32_t slot = 0; slot < 512U; ++slot) {
        uint32_t h = pdv_mmio_read32(g_nv43.pramin + slot * 2U);
        uint32_t ctx = pdv_mmio_read32(g_nv43.pramin + slot * 2U + 1U);
        if (h == NV43_HANDLE_NULL && ctx != 0U) return 1; /* already present */
        if (h == 0U && ctx == 0U) {
            pdv_mmio_write32(g_nv43.pramin + slot * 2U, NV43_HANDLE_NULL);
            pdv_mmio_write32(g_nv43.pramin + slot * 2U + 1U,
                             0x00100000U | NV43_3D_NULL_INST);
            return 1;
        }
    }
    return 0;
}

static int nv43_3d_init_object(void) {
    if (!g_nv43.pramin) return 0;
    uint32_t h = NV43_HANDLE_3D;
    uint32_t hash = (h ^ (h >> 9) ^ (h >> 18) ^ (h >> 27)) & 0x1FFU;
    uint32_t dh = NV43_HANDLE_3D_DMA;
    uint32_t dhash = (dh ^ (dh >> 9) ^ (dh >> 18) ^ (dh >> 27)) & 0x1FFU;
    /* Never stomp a 2D object's RAMHT slot or collide with our own DMA slot. */
    if (hash == dhash ||
        pdv_mmio_read32(g_nv43.pramin + hash * 2U) != 0U ||
        pdv_mmio_read32(g_nv43.pramin + dhash * 2U) != 0U) {
        klog_info("[NV43] 3D: RAMHT slot 0x%x/0x%x busy (%08x/%08x)", hash, dhash,
                  pdv_mmio_read32(g_nv43.pramin + hash * 2U),
                  pdv_mmio_read32(g_nv43.pramin + dhash * 2U));
        return 0;
    }
    /* Register a class-0x003D (RW) VRAM DMA object in PRAMIN and RAMHT so
     * PFIFO puller resolves methods 0x0180..0x01FC cleanly on real NV43. */
    nv43_instance_word(NV43_3D_DMA_INST, 0, NV43_3D_DMA_CLASS_RW);
    nv43_instance_word(NV43_3D_DMA_INST, 1,
                       g_nv43.work_off + NV43_SCRATCH_BYTES - 1U);
    nv43_instance_word(NV43_3D_DMA_INST, 2, 2U);
    /* Dwords 2 and 3 are both the frame+flags word (nouveau nv04_dmaobj_bind
     * writes flags2|offset to 0x08 and 0x0c alike). */
    nv43_instance_word(NV43_3D_DMA_INST, 3, 2U);
    pdv_mmio_write32(g_nv43.pramin + dhash * 2U, NV43_HANDLE_3D_DMA);
    pdv_mmio_write32(g_nv43.pramin + dhash * 2U + 1U, NV43_3D_DMA_INST);

    pdv_mmio_write32(g_nv43.pramin + hash * 2U, NV43_HANDLE_3D);
    pdv_mmio_write32(g_nv43.pramin + hash * 2U + 1U, 0x00100000U | NV43_3D_INST);
    nv43_instance_word(NV43_3D_INST, 0, NV43_3D_CLASS_WORD);
    nv43_instance_word(NV43_3D_INST, 1, 0U);
    nv43_instance_word(NV43_3D_INST, 2, 0U);
    nv43_instance_word(NV43_3D_INST, 3, 0U);
    nv43_instance_word(NV43_3D_INST, 4, 0U);
    nv43_instance_word(NV43_3D_INST, 5, 0U);
    /* Register the NV01_NULL_CLASS object at RAMHT handle 0.  Methods
     * 0x0180..0x01FC always resolve their argument through RAMHT, so binding
     * DMA_FENCE to "null" (0) only works when handle 0 has a real entry; the
     * previous handle-0-less binding raised PFIFO CACHE_ERROR (HASH_FAILED)
     * at the first method after 0x01A0.  The NV4x null instance layout is
     * class marker word0=0x00001030 and limit word1=0xFFFFFFFF. */
    nv43_instance_word(NV43_3D_NULL_INST, 0, NV43_3D_NULL_CLASS_W0);
    nv43_instance_word(NV43_3D_NULL_INST, 1, NV43_3D_NULL_LIMIT);
    nv43_instance_word(NV43_3D_NULL_INST, 2, 0U);
    nv43_instance_word(NV43_3D_NULL_INST, 3, 0U);
    if (!nv43_3d_insert_null_handle()) return 0;
    klog_info("[NV43] 3D: NV40_3D object ready handle=%08x inst=0x%x dma=%08x->0x%x class=%08x sub=%u",
              NV43_HANDLE_3D, NV43_3D_INST, NV43_HANDLE_3D_DMA, NV43_3D_DMA_INST,
              NV43_3D_CLASS_WORD, NV43_SUB_3D);
    return 1;
}

/* Program a render target (Back RT during composition, the 1/2 resolution
 * blur ping-pong targets, or an off-screen surface during the self-test). */
static int nv43_3d_emit_rt(uint32_t off, uint32_t w, uint32_t h,
                           uint32_t pitch, uint32_t format) {
    if (!w || !h || (off & 63U) || (pitch & 63U) || pitch < w * 4U) return 0;
    uint32_t rt_format = (format == PDV_DWM_FMT_ARGB8888
                              ? NV43_3D_RT_FMT_COLOR_A8R8G8B8
                              : NV43_3D_RT_FMT_COLOR_X8R8G8B8) |
                         NV43_3D_RT_FMT_TYPE_LINEAR | NV43_3D_RT_FMT_ZETA_Z24S8;
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_RT_HORIZ, 3U), w << 16, h << 16, rt_format,
            NV43_3D_P(NV43_3D_M_VIEWPORT_HORIZ, 2U), w << 16, h << 16,
            NV43_3D_P(NV43_3D_M_VIEWPORT_TX_ORIGIN, 2U), 0U, 0U,
            NV43_3D_P(NV43_3D_M_VIEWPORT_CLIP_HORIZ, 2U),
            (w - 1U) << 16, (h - 1U) << 16,
            /* NV40 3D has no scissor-enable bit: SCISSOR_HORIZ/VERT always
             * clip the rasteriser.  Program the full render target here. */
            NV43_3D_P(NV43_3D_M_SCISSOR_HORIZ, 2U), w << 16, h << 16,
            /* NV40 PGRAPH validates ALL four MRT surface pitches (>= 64B,
             * 64B aligned) even when RT_ENABLE selects COLOR0 only; leaving
             * COLOR1_PITCH at its post-reset 0 triggers PGRAPH INVALID_STATE
             * with NSOURCE=0x00040000 (DMA_WIDTH_B) on real NV43 silicon. */
            NV43_3D_P(NV43_3D_M_ZETA_PITCH, 1U), pitch,
            NV43_3D_P(NV43_3D_M_COLOR0_PITCH, 5U), pitch, off, off, off, 64U,
            NV43_3D_P(NV43_3D_M_COLOR2_PITCH, 4U), 64U, 64U, off, off,
            NV43_3D_P(NV43_3D_M_RT_ENABLE, 1U), NV43_3D_RT_ENABLE_COLOR0,
            NV43_3D_P(NV43_3D_M_COORD_CONVENTIONS, 1U), h))
        return 0;
    g_nv43_3d.rt_off = off;
    g_nv43_3d.rt_w = w;
    g_nv43_3d.rt_h = h;
    g_nv43_3d.rt_pitch = pitch;
    g_nv43_3d.rt_fmt = format;
    /* Invalidate any texture unit currently pointing at this render target so
     * the next sample flushes L2 via TEX_CACHE_CTL. */
    for (int u = 0; u < NV43_3D_TEX_UNITS; ++u)
        if (g_nv43_3d.tex_valid[u] && g_nv43_3d.tex_off[u] == off)
            g_nv43_3d.tex_valid[u] = 0;
    return 1;
}

static int nv43_3d_bind_fp(uint32_t which) {
    if (which == NV43_3D_FP_NONE || which > 4U) return 0;
    if (g_nv43_3d.cur_fp == which) return 1;
    uint32_t prog = g_nv43_3d.atlas_off + g_nv43_fp_tbl[which - 1U].off;
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_FP_ACTIVE_PROGRAM, 1U),
            prog | NV43_3D_FP_DMA0,
            NV43_3D_P(NV43_3D_M_FP_CONTROL, 1U), g_nv43_fp_tbl[which - 1U].ctrl,
            NV43_3D_P(NV43_3D_M_UNK_0B40, 1U), 0U,
            NV43_3D_P(NV43_3D_M_TEX_CACHE_CTL, 1U), 2U,
            NV43_3D_P(NV43_3D_M_TEX_CACHE_CTL, 1U), 1U))
        return 0;
    g_nv43_3d.cur_fp = which;
    return 1;
}

static int nv43_3d_bind_blend(int on) {
    on = on ? 1 : 0;
    if (g_nv43_3d.cur_blend == (uint32_t)on) return 1;
    uint32_t src = on ? ((NV43_3D_BLEND_ONE << 16) | NV43_3D_BLEND_SRC_ALPHA) : 0U;
    uint32_t dst = on ? ((NV43_3D_BLEND_ONE_MINUS_SRC_ALPHA << 16) |
                         NV43_3D_BLEND_ONE_MINUS_SRC_ALPHA) : 0U;
    uint32_t eqn = (NV43_3D_BLEND_FUNC_ADD << 16) | NV43_3D_BLEND_FUNC_ADD;
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_BLEND_FUNC_ENABLE, 3U), (uint32_t)on, src, dst,
            NV43_3D_P(NV43_3D_M_BLEND_EQUATION, 1U), eqn,
            NV43_3D_P(NV43_3D_M_MRT_BLEND_ENABLE, 2U), 0U, 0U))
        return 0;
    g_nv43_3d.cur_blend = (uint32_t)on;
    return 1;
}

/* Bind a linear NPOT A8R8G8B8 + LN + PITCH RECT texture on texture unit
 * 0 or 1.  The crystal glass pass samples the blurred background on unit 0
 * and the 64x64 mask/highlight atlas on unit 1. */
static int nv43_3d_bind_tex(int unit, uint32_t off, uint32_t w, uint32_t h,
                            uint32_t pitch, uint32_t filter) {
    if (unit < 0 || unit >= NV43_3D_TEX_UNITS) return 0;
    uint32_t npot = (w << 16) | h;
    if (g_nv43_3d.tex_valid[unit] && g_nv43_3d.tex_off[unit] == off &&
        g_nv43_3d.tex_pitch[unit] == pitch && g_nv43_3d.tex_npot[unit] == npot &&
        g_nv43_3d.tex_filter[unit] == filter)
        return 1;
    /* NV40_3D TEX_FORMAT uses TEX_NPOT_SIZE (0x1A18) for dimensions and
     * TEX_SIZE1 (0x1840) for linear pitch; do not write NV30-only log2 size
     * bits [31:20] into TEX_FORMAT or NV30-only RECT_PITCH into TEX_SWIZZLE.
     *
     * Bit 15 (0x8000) is NOT a NV30 log2 size bit: it is part of the NV40
     * TEX_FORMAT encoding.  Envytools leaves it unnamed, but Mesa programs it
     * for every NV40 texture view (nv30_texture.c: "so->fmt |= 0x00008000";
     * older nvfx nv40_fragtex.c: "txf |= 0x8000") and its NV40 blit path also
     * sets it (nv30_transfer.c: "texfmt |= 0x00008000").  Real NV43 PGRAPH
     * rejects TEX_FORMAT without it with DATA_ERROR / INVALID_VALUE: the
     * v26A453k 6600LE log trapped at mthd=0x1a04 with data=0x00016529
     * (= this value without 0x8000). */
    uint32_t fmt = NV43_3D_TEXFMT_FORMAT_A8R8G8B8 | NV43_3D_TEXFMT_LINEAR |
                   NV43_3D_TEXFMT_RECT | NV43_3D_TEXFMT_NO_BORDER |
                   NV43_3D_TEXFMT_DIMS_2D | NV43_3D_TEXFMT_DMA0 |
                   NV43_3D_TEXFMT_UNK15 | NV43_3D_TEXFMT_MIP_COUNT_1;
    uint32_t swz = NV43_3D_TEXSWZ_IDENTITY;
    uint32_t base = NV43_3D_M_TEX_OFFSET0 + (uint32_t)unit * NV43_3D_M_TEX_UNIT_STRIDE;
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(base, 8U), off, fmt,
            NV43_3D_TEXWRAP_CLAMP_U, NV43_3D_TEXEN_ENABLE, swz, filter, npot, 0U,
            NV43_3D_P(NV43_3D_M_TEX_SIZE1_0 + 4U * (uint32_t)unit, 1U),
            (1U << 20) | pitch,
            NV43_3D_P(NV43_3D_M_TEX_FILTER_OPT0 + 4U * (uint32_t)unit, 1U), 0U,
            NV43_3D_P(NV43_3D_M_TEX_CACHE_CTL, 1U), 2U,
            NV43_3D_P(NV43_3D_M_TEX_CACHE_CTL, 1U), 1U))
        return 0;
    g_nv43_3d.tex_valid[unit] = 1;
    g_nv43_3d.tex_off[unit] = off;
    g_nv43_3d.tex_pitch[unit] = pitch;
    g_nv43_3d.tex_npot[unit] = npot;
    g_nv43_3d.tex_filter[unit] = filter;
    return 1;
}

/* Upload the four FP30 programs + the 64x64 crystal atlas into the Shader &
 * UI Atlas pool and program the complete 2D-in-3D state (depth/stencil/cull
 * off, identity viewport, 8-stream vertex layout, pass-through VP). */
static int nv43_3d_emit_static(void) {
    if (!g_nv43_3d.atlas_off) return 0;
    if (!nv43_3d_vram_write(g_nv43_3d.atlas_off + NV43_3D_AT_FP_SOLID,
                            nv43_fp_solid, (uint32_t)NV43_FP_SOLID_DWORDS) ||
        !nv43_3d_vram_write(g_nv43_3d.atlas_off + NV43_3D_AT_FP_TEX,
                            nv43_fp_tex_tint, (uint32_t)NV43_FP_TEX_DWORDS) ||
        !nv43_3d_vram_write(g_nv43_3d.atlas_off + NV43_3D_AT_FP_BLUR,
                            nv43_fp_blur_separable, (uint32_t)NV43_FP_BLUR_DWORDS) ||
        !nv43_3d_vram_write(g_nv43_3d.atlas_off + NV43_3D_AT_FP_GLASS,
                            nv43_fp_crystal_glass, (uint32_t)NV43_FP_GLASS_DWORDS) ||
        !nv43_3d_upload_glass_atlas(g_nv43_3d.atlas_off + NV43_3D_AT_GLASS_TEX))
        return 0;

    /* Select the NV40_3D object on subchannel 7 and bind the DMA slots via
     * its RAMHT handle (methods 0x0180..0x01FC are translated by PFIFO).
     * Binding COLOR1..COLOR3, VTXBUF1 and QUERY avoids uninitialized zero DMA
     * slots in PGRAPH after reset without a preloaded grctx.
     *
     * DMA_FENCE is the exception: real NV43 PGRAPH rejects the ordinary VRAM
     * DMA object with NSOURCE=PROTECTION_ERROR (0x4) / NSTATUS=INVALID_STATE
     * at method 0x01a4.  It requires a fence notifier whose VRAM address is
     * 4KiB aligned (the DMA object's "adjust" field must be 0); Mesa allocates
     * a dedicated notifier for that.  We never use FENCE_OFFSET / FENCE_VALUE,
     * so bind the RAMHT handle 0 null object (registered by
     * nv43_3d_init_object) to leave the slot unbound without a NO_HASH
     * CACHE_ERROR.
     *
     * DMA_QUERY is not emitted: the driver never issues queries and the slot
     * expects a dedicated notifier-class object rather than the generic VRAM
     * DMA object used for the texture/RT/vertex slots. */
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(0x0000U, 1U), NV43_HANDLE_3D,
            NV43_3D_P(NV43_3D_M_DMA_NOTIFY, 10U),
            NV43_HANDLE_3D_DMA,  /* DMA_NOTIFY */
            NV43_HANDLE_3D_DMA,  /* DMA_TEXTURE0 */
            NV43_HANDLE_3D_DMA,  /* DMA_TEXTURE1 */
            NV43_HANDLE_3D_DMA,  /* DMA_COLOR1 */
            NV43_HANDLE_NULL,    /* DMA_UNK190 */
            NV43_HANDLE_3D_DMA,  /* DMA_COLOR0 */
            NV43_HANDLE_3D_DMA,  /* DMA_ZETA */
            NV43_HANDLE_3D_DMA,  /* DMA_VTXBUF0 */
            NV43_HANDLE_3D_DMA,  /* DMA_VTXBUF1 */
            NV43_HANDLE_NULL,    /* DMA_FENCE */
            NV43_3D_P(NV43_3D_M_DMA_UNK1AC, 4U),
            NV43_HANDLE_NULL,    /* DMA_UNK1AC */
            NV43_HANDLE_NULL,    /* DMA_UNK1B0 */
            NV43_HANDLE_3D_DMA,  /* DMA_COLOR2 */
            NV43_HANDLE_3D_DMA)) /* DMA_COLOR3 */
        return 0;

    uint32_t f0 = nv43_f32_from_i32(0);
    uint32_t f1 = nv43_f32_from_i32(1);

    static const struct { uint16_t method; uint32_t value; } disables[] = {
        /* NV40_3D mandatory pipeline / ZCULL / attribute routing setup
         * (Mesa nv30_screen.c NV40_3D_CLASS init).  Without ATTRIB_COLOR /
         * ATTRIB_TEX_COORD (0x1FC4..0x1FD4) after a fresh PGRAPH reset, VP
         * outputs COL0/COL1/TEX0..4 are not routed to the FP inputs. */
        {NV43_3D_M_ZCULL_CONTROL0,       0x00000010U},
        {NV43_3D_M_ZCULL_CONTROL0 + 4U,  0x01000100U},
        {NV43_3D_M_ZCULL_CONTROL0 + 8U,  0xFF800006U},
        {NV43_3D_M_ATTRIB_COLOR,         0x06144321U},
        {NV43_3D_M_ATTRIB_TEX_COORD,     0xEDCBA987U},
        {NV43_3D_M_ATTRIB_TEX_COORD_EX,  0x0000006FU},
        {NV43_3D_M_ATTRIB_UCLIP0,        0x00171615U},
        {NV43_3D_M_ATTRIB_UCLIP1,        0x001B1A19U},
        {NV43_3D_M_CONST_READ_LIMITS,    0x01D300D4U},
        {NV43_3D_M_MIPMAP_ROUNDING,      NV43_3D_MIPMAP_ROUNDING_DOWN},
        /* Required NV40/NV43 fragment register control (Mesa nv30_screen.c). */
        {NV43_3D_M_FP_REG_CONTROL,       0x00000004U},
        {NV43_3D_M_FLATSHADE_FIRST,      0U},
        {NV43_3D_M_EDGEFLAG,             1U},
        {NV43_3D_M_VB_ELEMENT_BASE,      0U},
        {NV43_3D_M_DEPTH_FUNC,           NV43_3D_FUNC_ALWAYS},
        {NV43_3D_M_DEPTH_WRITE_ENABLE,   0U},
        {NV43_3D_M_DEPTH_TEST_ENABLE,    0U},
        {NV43_3D_M_DEPTH_BOUNDS_EN,      0U},
        {NV43_3D_M_STENCIL_ENABLE0,      0U},
        {NV43_3D_M_STENCIL_MASK0,        0xFFU},
        {NV43_3D_M_STENCIL_ENABLE1,      0U},
        {NV43_3D_M_ALPHA_FUNC_ENABLE,    0U},
        {NV43_3D_M_ALPHA_FUNC_FUNC,      NV43_3D_FUNC_ALWAYS},
        {NV43_3D_M_ALPHA_FUNC_REF,       0xFFU},
        {NV43_3D_M_CULL_FACE,            NV43_3D_CULL_BACK},
        {NV43_3D_M_FRONT_FACE,           NV43_3D_FRONT_FACE_CCW},
        {NV43_3D_M_CULL_FACE_ENABLE,     0U},
        {NV43_3D_M_POLYGON_MODE_FRONT,   NV43_3D_POLY_MODE_FILL},
        {NV43_3D_M_POLYGON_MODE_BACK,    NV43_3D_POLY_MODE_FILL},
        {NV43_3D_M_POLY_SMOOTH_EN,       0U},
        {NV43_3D_M_POLY_STIPPLE_EN,      0U},
        {NV43_3D_M_POLYGON_OFFSET_PT,    0U},
        {NV43_3D_M_POLYGON_OFFSET_PT + 4U, 0U},
        {NV43_3D_M_POLYGON_OFFSET_PT + 8U, 0U},
        {NV43_3D_M_POLYGON_OFFSET_FAC,   0U},
        {NV43_3D_M_POLYGON_OFFSET_FAC + 4U, 0U},
        {NV43_3D_M_SHADE_MODEL,          NV43_3D_SHADE_SMOOTH},
        {NV43_3D_M_DITHER_ENABLE,        0U},
        {NV43_3D_M_COLOR_LOGIC_OP_EN,    0U},
        {NV43_3D_M_COLOR_LOGIC_OP_OP,    NV43_3D_LOGIC_OP_COPY},
        {NV43_3D_M_LINE_SMOOTH_ENABLE,   0U},
        {NV43_3D_M_LINE_STIPPLE_EN,      0U},
        {NV43_3D_M_POINT_SPRITE,         0U},
        {NV43_3D_M_QUERY_ENABLE,         0U},
        {NV43_3D_M_RENDER_ENABLE,        NV43_3D_RENDER_ENABLE_ALWAYS},
        /* Full-area scissor until the first emit_rt() narrows it. */
        {NV43_3D_M_SCISSOR_HORIZ,        4095U << 16},
        {NV43_3D_M_SCISSOR_VERT,         4095U << 16},
        {NV43_3D_M_PRIM_RESTART_EN,      0U},
        {NV43_3D_M_VERTEX_TWO_SIDE_EN,   0U},
        {NV43_3D_M_VP_CLIP_PLANES_EN,    0U},
        {NV43_3D_M_DEPTH_CONTROL,        NV43_3D_DEPTH_CTL_CLAMP},
        /* Enable all 16 sample-coverage bits (post-reset 0 discards samples). */
        {NV43_3D_M_MULTISAMPLE_CTL,      0xFFFF0000U},
        {NV43_3D_M_COORD_CONVENTIONS,    0U},
        {NV43_3D_M_COLOR_MASK,           0x01010101U},
        {NV43_3D_M_MRT_COLOR_MASK,       0U},
        {NV43_3D_M_MRT_BLEND_ENABLE,     0U},
        {NV43_3D_M_BLEND_FUNC_ENABLE,    0U},
        /* NV40_3D TRANSFORM_TIMEOUT (0x1EF8) packs two 16-bit fields:
         *   [15:0]  = instruction timeout count (0xFFFF)
         *   [31:16] = VP temp register count (32 = 0x0020 or 48 = 0x0030).
         * Leaving bits [31:16] as 0 (0x0000FFFF) triggers PGRAPH DATA_ERROR /
         * INVALID_VALUE on real NV43 silicon. */
        {NV43_3D_M_TRANSFORM_TIMEOUT,    0x0020FFFFU},
        {NV43_3D_M_VTX_CACHE_INV_1710,   0U},
        {NV43_3D_M_VTX_CACHE_INVALIDATE, 0U},
    };
    for (unsigned int i = 0; i < sizeof(disables) / sizeof(disables[0]); ++i)
        if (!NV43_3D_SUBMIT(NV43_3D_P(disables[i].method, 1U), disables[i].value))
            return 0;

    /* Initialize polygon stipple pattern to all-ones, clear
     * TEX_COORD_CONTROL[0..7], and disable all 16 fragment texture units
     * until bound by nv43_3d_bind_tex(). */
    for (uint32_t s = 0; s < 32U; ++s) {
        if (!NV43_3D_SUBMIT(NV43_3D_P(NV43_3D_M_POLY_STIPPLE_PAT + s * 4U, 1U),
                            0xFFFFFFFFU))
            return 0;
    }
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_UNK_0B40, 8U), 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U))
        return 0;
    for (uint32_t u = 0; u < 16U; ++u) {
        uint32_t en = NV43_3D_M_TEX_ENABLE0 + u * NV43_3D_M_TEX_UNIT_STRIDE;
        if (!NV43_3D_SUBMIT(NV43_3D_P(en, 1U), 0U)) return 0;
    }

    /* Identity viewport for NV40 window-space pass-through mode (matching
     * Mesa nv30_transfer.c / nv30_draw.c: translate=0, scale=(1,1,1,1)). */
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_VIEWPORT_TRANSLATE, 8U), f0, f0, f0, f0,
            f1, f1, f1, f1,
            NV43_3D_P(NV43_3D_M_DEPTH_RANGE_NEAR, 2U), f0, f1))
        return 0;

    /* Pass-through vertex program in the VP instruction memory (index 0). */
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_FROM_ID, 1U), 0U,
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_INST0, 4U),
            g_nv43_vp_pass[0], g_nv43_vp_pass[1], g_nv43_vp_pass[2], g_nv43_vp_pass[3],
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_INST0, 4U),
            g_nv43_vp_pass[4], g_nv43_vp_pass[5], g_nv43_vp_pass[6], g_nv43_vp_pass[7],
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_INST0, 4U),
            g_nv43_vp_pass[8], g_nv43_vp_pass[9], g_nv43_vp_pass[10], g_nv43_vp_pass[11],
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_INST0, 4U),
            g_nv43_vp_pass[12], g_nv43_vp_pass[13], g_nv43_vp_pass[14], g_nv43_vp_pass[15],
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_INST0, 4U),
            g_nv43_vp_pass[16], g_nv43_vp_pass[17], g_nv43_vp_pass[18], g_nv43_vp_pass[19],
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_INST0, 4U),
            g_nv43_vp_pass[20], g_nv43_vp_pass[21], g_nv43_vp_pass[22], g_nv43_vp_pass[23],
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_INST0, 4U),
            g_nv43_vp_pass[24], g_nv43_vp_pass[25], g_nv43_vp_pass[26], g_nv43_vp_pass[27],
            NV43_3D_P(NV43_3D_M_VP_UPLOAD_INST0, 4U),
            g_nv43_vp_pass[28], g_nv43_vp_pass[29], g_nv43_vp_pass[30], g_nv43_vp_pass[31],
            NV43_3D_P(NV43_3D_M_VP_START_FROM_ID, 1U), 0U,
            NV43_3D_P(NV43_3D_M_VP_ATTRIB_EN, 2U), NV43_3D_VP_ATTRIB_MASK,
            NV43_3D_VP_RESULT_ALL,
            NV43_3D_P(NV43_3D_M_ENGINE, 1U), NV43_3D_ENGINE_PASSTHRU))
        return 0;

    /* Eight float4 vertex streams (pos, COL0, COL1, TEX0..TEX4) with a 128
     * byte interleaved stride; explicitly disable streams 8..15 (size=0). */
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_VTXFMT0, 16U), NV43_3D_VTXFMT_F32X4,
            NV43_3D_VTXFMT_F32X4, NV43_3D_VTXFMT_F32X4, NV43_3D_VTXFMT_F32X4,
            NV43_3D_VTXFMT_F32X4, NV43_3D_VTXFMT_F32X4, NV43_3D_VTXFMT_F32X4,
            NV43_3D_VTXFMT_F32X4,
            NV43_3D_VTXFMT_V32_FLOAT, NV43_3D_VTXFMT_V32_FLOAT,
            NV43_3D_VTXFMT_V32_FLOAT, NV43_3D_VTXFMT_V32_FLOAT,
            NV43_3D_VTXFMT_V32_FLOAT, NV43_3D_VTXFMT_V32_FLOAT,
            NV43_3D_VTXFMT_V32_FLOAT, NV43_3D_VTXFMT_V32_FLOAT))
        return 0;

    /* Activate fp_solid so the cached program state matches the hardware. */
    g_nv43_3d.cur_fp = NV43_3D_FP_NONE;
    if (!nv43_3d_bind_fp(NV43_3D_FP_SOLID_P)) return 0;
    g_nv43_3d.cur_blend = 0;
    for (int u = 0; u < NV43_3D_TEX_UNITS; ++u) g_nv43_3d.tex_valid[u] = 0;
    g_nv43_3d.flags |= NV43_3D_F_STATIC;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Vertex slot + quad submission (unified 8-stream layout)                    */
/* ------------------------------------------------------------------------- */
static uint32_t nv43_3d_vert_slot(void) {
    if (g_nv43_3d.vert_slot >= NV43_3D_AT_VERT_SLOTS) {
        if (!nv43_3d_wait_idle()) return 0xFFFFFFFFU;
        g_nv43_3d.vert_slot = 0;
    }
    return g_nv43_3d.atlas_off + NV43_3D_AT_VERT +
           g_nv43_3d.vert_slot++ * NV43_3D_AT_VERT_SZ;
}

/* Clip one axis of a scaled quad to [0, limit) while keeping the source
 * mapping proportional.  Pure integer, no overflow. */
static int nv43_3d_clip_axis(int* s, int* sl, int* d, int* dl, int limit) {
    if (*dl <= 0 || *sl <= 0 || limit <= 0) return 0;
    int64_t s0 = *s, sl0 = *sl, d0 = *d, dl0 = *dl;
    if (d0 < 0) {
        int64_t cut = -d0;
        if (cut >= dl0) return 0;
        int64_t so = (cut * sl0 + dl0 / 2) / dl0;
        if (so >= sl0) return 0;
        s0 += so; sl0 -= so; d0 += cut; dl0 -= cut;
    }
    int64_t over = d0 + dl0 - limit;
    if (over > 0) {
        if (over >= dl0) return 0;
        int64_t so = (over * sl0 + dl0 / 2) / dl0;
        if (so >= sl0) return 0;
        sl0 -= so; dl0 -= over;
    }
    if (dl0 <= 0 || sl0 <= 0) return 0;
    *s = (int)s0; *sl = (int)sl0; *d = (int)d0; *dl = (int)dl0;
    return 1;
}

/* Write four triangle-strip vertices in the unified 8-stream layout:
 *   a0 pos, a1 COL0, a2 COL1, a3..a7 = TC0..TC4 (q16 -> IEEE-754).
 * Every IEEE-754 pattern comes from the pure integer helpers above. */
static int nv43_3d_upload_quad8(uint32_t slot, int dx0, int dy0, int dx1, int dy1,
                                uint32_t col0, uint32_t col1,
                                const nv43_3d_uv_t tc[5]) {
    if (!g_nv43_3d.vert_map && g_nv43_3d.atlas_off) {
        g_nv43_3d.vert_map = (volatile uint32_t*)g_kapi->mmio_map_wc(
            g_bar1 + g_nv43_3d.atlas_off + NV43_3D_AT_VERT,
            (size_t)NV43_3D_AT_VERT_SLOTS * NV43_3D_AT_VERT_SZ);
    }
    uint32_t vert_base = g_nv43_3d.atlas_off + NV43_3D_AT_VERT;
    volatile uint32_t* v;
    if (g_nv43_3d.vert_map && slot >= vert_base &&
        slot - vert_base + NV43_3D_AT_VERT_SZ <=
            NV43_3D_AT_VERT_SLOTS * NV43_3D_AT_VERT_SZ) {
        v = g_nv43_3d.vert_map + ((slot - vert_base) >> 2);
    } else {
        v = (volatile uint32_t*)g_kapi->mmio_map_wc(g_bar1 + slot,
                                                    NV43_3D_AT_VERT_SZ);
    }
    if (!v) return 0;
    uint32_t fz = nv43_f32_from_i32(0);
    uint32_t fw = nv43_f32_from_i32(1);
    uint32_t c0[4], c1[4];
    c0[0] = nv43_f32_from_u8_norm((uint8_t)(col0 >> 16));
    c0[1] = nv43_f32_from_u8_norm((uint8_t)(col0 >> 8));
    c0[2] = nv43_f32_from_u8_norm((uint8_t)col0);
    c0[3] = nv43_f32_from_u8_norm((uint8_t)(col0 >> 24));
    c1[0] = nv43_f32_from_u8_norm((uint8_t)(col1 >> 16));
    c1[1] = nv43_f32_from_u8_norm((uint8_t)(col1 >> 8));
    c1[2] = nv43_f32_from_u8_norm((uint8_t)col1);
    c1[3] = nv43_f32_from_u8_norm((uint8_t)(col1 >> 24));
    int px[4] = {dx0, dx1, dx0, dx1};
    int py[4] = {dy0, dy0, dy1, dy1};
    for (int i = 0; i < 4; ++i) {
        uint32_t b = (uint32_t)i * (NV43_3D_VERT_STRIDE / 4U);
        int ud = (i == 1 || i == 3) ? 1 : 0; /* right edge */
        int vd = (i >= 2) ? 1 : 0;           /* bottom edge */
        v[b + 0U] = nv43_f32_from_i32(px[i]);
        v[b + 1U] = nv43_f32_from_i32(py[i]);
        v[b + 2U] = fz;
        v[b + 3U] = fw;
        for (int k = 0; k < 4; ++k) v[b + 4U + (uint32_t)k] = c0[k];
        for (int k = 0; k < 4; ++k) v[b + 8U + (uint32_t)k] = c1[k];
        for (int t = 0; t < 5; ++t) {
            uint32_t tb = b + 12U + 4U * (uint32_t)t;
            int32_t u = ud ? tc[t].u1 : tc[t].u0;
            int32_t w = vd ? tc[t].v1 : tc[t].v0;
            v[tb + 0U] = nv43_f32_from_q16(u);
            v[tb + 1U] = nv43_f32_from_q16(w);
            v[tb + 2U] = fz;
            v[tb + 3U] = fw;
        }
    }
    __asm__ __volatile__("" ::: "memory");
    g_kapi->fb_flush();
    (void)v[0];
    return 1;
}

/* Emit one quad in the unified layout with already-resolved geometry. */
static int nv43_3d_emit_quad8(int dx0, int dy0, int dx1, int dy1,
                              uint32_t col0, uint32_t col1,
                              const nv43_3d_uv_t tc[5],
                              uint32_t fp_prog, int blend) {
    if (g_nv43_3d.faulted || !g_nv43_3d.layout_ready) return 0;
    if (dx1 <= dx0 || dy1 <= dy0) return 1;
    uint32_t slot = nv43_3d_vert_slot();
    if (slot == 0xFFFFFFFFU) return 0;
    if (!nv43_3d_upload_quad8(slot, dx0, dy0, dx1, dy1, col0, col1, tc))
        return 0;
    if (!nv43_3d_bind_blend(blend)) return 0;
    if (!nv43_3d_bind_fp(fp_prog)) return 0;
    return NV43_3D_SUBMIT(
        NV43_3D_P(NV43_3D_M_VTXBUF0, 8U), slot, slot + 16U, slot + 32U,
        slot + 48U, slot + 64U, slot + 80U, slot + 96U, slot + 112U,
        NV43_3D_P(NV43_3D_M_VTX_CACHE_INV_1710, 1U), 0U,
        NV43_3D_P(NV43_3D_M_VTX_CACHE_INVALIDATE, 1U), 0U,
        NV43_3D_P(NV43_3D_M_R1718, 1U), 0U,
        NV43_3D_P(NV43_3D_M_R1718, 1U), 0U,
        NV43_3D_P(NV43_3D_M_R1718, 1U), 0U,
        NV43_3D_P(NV43_3D_M_VERTEX_BEGIN_END, 1U), NV43_3D_BEGIN_END_TRI_STRIP,
        NV43_3D_P(NV43_3D_M_VB_VERTEX_BATCH, 1U), (3U << 24) | 0U,
        NV43_3D_P(NV43_3D_M_VERTEX_BEGIN_END, 1U), NV43_3D_BEGIN_END_STOP);
}

/* Simple quad path (solid fill or 1-texture copy) with proportional clipping
 * of the destination rect and its source rectangle. */
static int nv43_3d_emit_quad(int textured, int dx, int dy, int dw, int dh,
                             int sx, int sy, int sw, int sh, uint32_t argb,
                             int blend) {
    if (g_nv43_3d.faulted || !g_nv43_3d.layout_ready) return 0;
    if (dw <= 0 || dh <= 0) return 1;
    int limit_w = (int)g_nv43_3d.rt_w, limit_h = (int)g_nv43_3d.rt_h;
    if (!nv43_3d_clip_axis(&sx, &sw, &dx, &dw, limit_w) ||
        !nv43_3d_clip_axis(&sy, &sh, &dy, &dh, limit_h))
        return 1; /* fully clipped: nothing to draw, not a failure */
    if (!textured) {
        sw = dw;
        sh = dh;
    }
    nv43_3d_uv_t tc[5];
    tc[0].u0 = sx << 16;
    tc[0].v0 = sy << 16;
    tc[0].u1 = (sx + sw) << 16;
    tc[0].v1 = (sy + sh) << 16;
    for (int i = 1; i < 5; ++i) tc[i] = tc[0];
    return nv43_3d_emit_quad8(dx, dy, dx + dw, dy + dh, argb, 0xFFFFFFFFU, tc,
                              textured ? NV43_3D_FP_TEX_P : NV43_3D_FP_SOLID_P,
                              blend);
}

static int nv43_3d_draw_solid_impl(int x, int y, int w, int h, uint32_t argb) {
    int blend = (argb >> 24) != 0xFFU;
    return nv43_3d_emit_quad(0, x, y, w, h, 0, 0, w, h, argb, blend);
}

static int nv43_3d_draw_tex_impl(uint32_t off, uint32_t tw, uint32_t th,
                                 uint32_t tpitch, uint32_t filter,
                                 int sx, int sy, int sw, int sh,
                                 int dx, int dy, int dw, int dh,
                                 uint32_t tint, int blend) {
    if (!nv43_3d_bind_tex(0, off, tw, th, tpitch, filter)) return 0;
    return nv43_3d_emit_quad(1, dx, dy, dw, dh, sx, sy, sw, sh, tint, blend);
}

/* ------------------------------------------------------------------------- */
/* Real-time 4-pass crystal glass pipeline (plan 7.4-3 / 7.4-4)               */
/* ------------------------------------------------------------------------- */
/* Composite one sub-quad of the crystal glass pass: samples the blurred
 * background (unit 0, half-resolution coords) and the 64x64 mask/highlight
 * atlas (unit 1, atlas pixel coords). */
static int nv43_3d_glass_quad(int dx0, int dy0, int dx1, int dy1,
                              int ax0, int ay0, int ax1, int ay1,
                              uint32_t tint, uint32_t hl) {
    if (dx1 <= dx0 || dy1 <= dy0) return 1;
    nv43_3d_uv_t tc[5];
    tc[0].u0 = dx0 << 15; /* full-res pixel -> half-res coordinate (Q16.16) */
    tc[0].v0 = dy0 << 15;
    tc[0].u1 = dx1 << 15;
    tc[0].v1 = dy1 << 15;
    tc[1].u0 = ax0 << 16;
    tc[1].v0 = ay0 << 16;
    tc[1].u1 = ax1 << 16;
    tc[1].v1 = ay1 << 16;
    tc[2] = tc[1];
    tc[3] = tc[1];
    tc[4] = tc[1];
    return nv43_3d_emit_quad8(dx0, dy0, dx1, dy1, tint, hl, tc,
                              NV43_3D_FP_GLASS_P, 1);
}

static int nv43_3d_glass_impl(int x, int y, int w, int h, int corner_radius,
                              uint32_t tint, uint8_t highlight_alpha,
                              uint8_t blur_radius) {
    if (g_nv43_3d.faulted || !g_nv43_3d.layout_ready) return 0;
    if (w <= 0 || h <= 0 || !g_nv43_3d.blur_w || !g_nv43_3d.blur_h) return 0;

    /* Clip the panel against the current render target (Back RT / off-screen). */
    int64_t cx0 = x, cy0 = y, cx1 = (int64_t)x + w, cy1 = (int64_t)y + h;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > (int64_t)g_nv43_3d.rt_w) cx1 = (int64_t)g_nv43_3d.rt_w;
    if (cy1 > (int64_t)g_nv43_3d.rt_h) cy1 = (int64_t)g_nv43_3d.rt_h;
    if (cx1 <= cx0 || cy1 <= cy0) return 1;
    int px0 = (int)cx0, py0 = (int)cy0, px1 = (int)cx1, py1 = (int)cy1;

    uint32_t save_off = g_nv43_3d.rt_off;
    uint32_t save_w = g_nv43_3d.rt_w, save_h = g_nv43_3d.rt_h;
    uint32_t save_pitch = g_nv43_3d.rt_pitch, save_fmt = g_nv43_3d.rt_fmt;

    /* The blur kernel is canonical at radius 6 (half-res pixels); the caller's
     * blur_radius scales the tap offsets while the weights stay constant. */
    int radius = blur_radius ? (int)blur_radius : NV43_BLUR_REF_RADIUS;
    int32_t off1 = (int32_t)(((int64_t)NV43_BLUR_OFF1_Q16 * radius) /
                             NV43_BLUR_REF_RADIUS);
    int32_t off2 = (int32_t)(((int64_t)NV43_BLUR_OFF2_Q16 * radius) /
                             NV43_BLUR_REF_RADIUS);

    /* Half-resolution window covering the clipped panel, expanded by the
     * outermost tap radius + bilinear edge pad so neither Pass 2/3 nor Pass 4
     * ever samples stale ping-pong texels from an earlier frame. */
    int margin = (int)(((int64_t)off2 + 65535) >> 16) + 2;
    int hx = (px0 >> 1) - margin, hy = (py0 >> 1) - margin;
    int hx1 = ((px1 + 1) >> 1) + margin, hy1 = ((py1 + 1) >> 1) + margin;
    if (hx < 0) hx = 0;
    if (hy < 0) hy = 0;
    if (hx1 > (int)g_nv43_3d.blur_w) hx1 = (int)g_nv43_3d.blur_w;
    if (hy1 > (int)g_nv43_3d.blur_h) hy1 = (int)g_nv43_3d.blur_h;
    if (hx1 <= hx || hy1 <= hy) return 1;

    nv43_3d_uv_t tc[5];
    /* ---- Pass 1: 1/2 downsample of the panel region into ping-pong A ---- */
    if (!nv43_3d_emit_rt(g_nv43_3d.blur_a_off, g_nv43_3d.blur_w, g_nv43_3d.blur_h,
                         g_nv43_3d.blur_pitch, PDV_DWM_FMT_ARGB8888))
        return 0;
    if (!nv43_3d_bind_tex(0, save_off, save_w, save_h, save_pitch,
                          NV43_3D_TEXFILTER_LINEAR))
        return 0;
    tc[0].u0 = (hx << 1) << 16;
    tc[0].v0 = (hy << 1) << 16;
    tc[0].u1 = (hx1 << 1) << 16;
    tc[0].v1 = (hy1 << 1) << 16;
    for (int i = 1; i < 5; ++i) tc[i] = tc[0];
    if (!nv43_3d_emit_quad8(hx, hy, hx1, hy1, 0xFFFFFFFFU, 0xFFFFFFFFU, tc,
                            NV43_3D_FP_TEX_P, 0))
        return 0;

    /* ---- Pass 2: horizontal separable blur A -> B ---- */
    if (!nv43_3d_emit_rt(g_nv43_3d.blur_b_off, g_nv43_3d.blur_w, g_nv43_3d.blur_h,
                         g_nv43_3d.blur_pitch, PDV_DWM_FMT_ARGB8888))
        return 0;
    if (!nv43_3d_bind_tex(0, g_nv43_3d.blur_a_off, g_nv43_3d.blur_w,
                          g_nv43_3d.blur_h, g_nv43_3d.blur_pitch,
                          NV43_3D_TEXFILTER_LINEAR))
        return 0;
    nv43_3d_uv_t base;
    base.u0 = hx << 16;
    base.v0 = hy << 16;
    base.u1 = hx1 << 16;
    base.v1 = hy1 << 16;
    tc[0] = base;
    tc[1] = (nv43_3d_uv_t){base.u0 + off1, base.v0, base.u1 + off1, base.v1};
    tc[2] = (nv43_3d_uv_t){base.u0 - off1, base.v0, base.u1 - off1, base.v1};
    tc[3] = (nv43_3d_uv_t){base.u0 + off2, base.v0, base.u1 + off2, base.v1};
    tc[4] = (nv43_3d_uv_t){base.u0 - off2, base.v0, base.u1 - off2, base.v1};
    if (!nv43_3d_emit_quad8(hx, hy, hx1, hy1, 0xFFFFFFFFU, 0xFFFFFFFFU, tc,
                            NV43_3D_FP_BLUR_P, 0))
        return 0;

    /* ---- Pass 3: vertical separable blur B -> A (same microcode) ---- */
    if (!nv43_3d_emit_rt(g_nv43_3d.blur_a_off, g_nv43_3d.blur_w, g_nv43_3d.blur_h,
                         g_nv43_3d.blur_pitch, PDV_DWM_FMT_ARGB8888))
        return 0;
    if (!nv43_3d_bind_tex(0, g_nv43_3d.blur_b_off, g_nv43_3d.blur_w,
                          g_nv43_3d.blur_h, g_nv43_3d.blur_pitch,
                          NV43_3D_TEXFILTER_LINEAR))
        return 0;
    tc[0] = base;
    tc[1] = (nv43_3d_uv_t){base.u0, base.v0 + off1, base.u1, base.v1 + off1};
    tc[2] = (nv43_3d_uv_t){base.u0, base.v0 - off1, base.u1, base.v1 - off1};
    tc[3] = (nv43_3d_uv_t){base.u0, base.v0 + off2, base.u1, base.v1 + off2};
    tc[4] = (nv43_3d_uv_t){base.u0, base.v0 - off2, base.u1, base.v1 - off2};
    if (!nv43_3d_emit_quad8(hx, hy, hx1, hy1, 0xFFFFFFFFU, 0xFFFFFFFFU, tc,
                            NV43_3D_FP_BLUR_P, 0))
        return 0;

    /* ---- Pass 4: fp_crystal_glass composite back into the saved target ---- */
    if (!nv43_3d_emit_rt(save_off, save_w, save_h, save_pitch, save_fmt))
        return 0;
    if (!nv43_3d_bind_tex(0, g_nv43_3d.blur_a_off, g_nv43_3d.blur_w,
                          g_nv43_3d.blur_h, g_nv43_3d.blur_pitch,
                          NV43_3D_TEXFILTER_LINEAR) ||
        !nv43_3d_bind_tex(1, g_nv43_3d.atlas_off + NV43_3D_AT_GLASS_TEX,
                          NV43_GLASS_TEX_SIDE, NV43_GLASS_TEX_SIDE,
                          NV43_GLASS_TEX_PITCH, NV43_3D_TEXFILTER_LINEAR))
        return 0;
    uint32_t col0 = tint;
    uint32_t col1 = (uint32_t)highlight_alpha << 16; /* f[COL1].x = hl_a */

    int rounded = (corner_radius > 0) &&
                  (px1 - px0 >= 2 * NV43_GLASS_CAP) &&
                  (py1 - py0 >= NV43_GLASS_CAP);
    if (!rounded) {
        /* Rect / top-bar mode: one quad over the whole panel. */
        if (!nv43_3d_glass_quad(px0, py0, px1, py1,
                                NV43_GLASS_SOLID_X, NV43_GLASS_SOLID_Y,
                                NV43_GLASS_SOLID_X + NV43_GLASS_SOLID_W,
                                NV43_GLASS_SOLID_Y + NV43_GLASS_SOLID_H,
                                col0, col1))
            return 0;
    } else {
        /* Rounded top corners (8 px, bottom corners stay square, matching the
         * theme_neko window chrome):
         *   TL cap 8x8 + TR cap 8x8 sampled 1:1 from the atlas corner blocks,
         *   a top strip between them and the body below the caps.  Corners
         *   that were clipped away by the panel clip are not capped. */
        int left_cap = (px0 == x);
        int right_cap = (px1 == x + w);
        if (left_cap &&
            !nv43_3d_glass_quad(px0, py0, px0 + NV43_GLASS_CAP, py0 + NV43_GLASS_CAP,
                                0, 0, NV43_GLASS_CAP, NV43_GLASS_CAP, col0, col1))
            return 0;
        if (right_cap &&
            !nv43_3d_glass_quad(px1 - NV43_GLASS_CAP, py0, px1, py0 + NV43_GLASS_CAP,
                                NV43_GLASS_TEX_SIDE - NV43_GLASS_CAP, 0,
                                NV43_GLASS_TEX_SIDE, NV43_GLASS_CAP, col0, col1))
            return 0;
        if (!nv43_3d_glass_quad(px0 + (left_cap ? NV43_GLASS_CAP : 0), py0,
                                px1 - (right_cap ? NV43_GLASS_CAP : 0),
                                py0 + NV43_GLASS_CAP,
                                NV43_GLASS_SOLID_X, NV43_GLASS_SOLID_Y,
                                NV43_GLASS_SOLID_X + NV43_GLASS_SOLID_W,
                                NV43_GLASS_SOLID_Y + NV43_GLASS_CAP, col0, col1))
            return 0;
        if (!nv43_3d_glass_quad(px0, py0 + NV43_GLASS_CAP, px1, py1,
                                NV43_GLASS_SOLID_X,
                                NV43_GLASS_SOLID_Y + NV43_GLASS_CAP,
                                NV43_GLASS_SOLID_X + NV43_GLASS_SOLID_W,
                                NV43_GLASS_SOLID_Y + NV43_GLASS_SOLID_H,
                                col0, col1))
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Self-test pattern                                                          */
/* ------------------------------------------------------------------------- */
/* Deterministic ARGB pattern for the self-test source texture.  The vertical
 * component is mirrored (ys) and the destination rect is vertically centred,
 * so the readback verdict does not depend on the rasterizer's y-origin
 * convention. */
static uint32_t nv43_3d_self_tex_pixel(int x, int y) {
    int ys = y < (NV43_3D_SELF_TEX / 2) ? y : (NV43_3D_SELF_TEX - 1 - y);
    return 0xFF000000U | ((uint32_t)(x * 16) << 16) |
           ((uint32_t)(ys * 32) << 8) | (uint32_t)((x ^ ys) * 8 + 4);
}

static uint32_t nv43_3d_self_expected(int x, int y) {
    if (x >= NV43_3D_SELF_DEST_X && x < NV43_3D_SELF_DEST_X + NV43_3D_SELF_TEX &&
        y >= NV43_3D_SELF_DEST_Y && y < NV43_3D_SELF_DEST_Y + NV43_3D_SELF_TEX)
        return nv43_3d_self_tex_pixel(x - NV43_3D_SELF_DEST_X,
                                      y - NV43_3D_SELF_DEST_Y);
    return NV43_3D_SELF_SOLID;
}

/* Per-channel comparison with a tolerance (the GPU blends and the
 * floating-point kernel round trip keep 8 bit UNORM results within +/-1 LSB). */
static int nv43_3d_argb_near(uint32_t got, uint32_t want, int tol) {
    for (int sh = 0; sh < 32; sh += 8) {
        int a = (int)((got >> sh) & 0xFFU);
        int b = (int)((want >> sh) & 0xFFU);
        if (a - b > tol || b - a > tol) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* pdv_dwm_ops_t implementation                                               */
/* ------------------------------------------------------------------------- */
static uint32_t nv43_3d_get_caps(void) {
    if (g_nv43_3d.faulted || g_nv43.faulted || !g_nv43.engine_ready ||
        !g_nv43_3d.selftest_done || !g_nv43_3d.blur_ready || !g_nv43_3d.active)
        return 0U;
    return PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_BLUR |
           PDV_GFX_CAP_DWM_PAGEFLIP;
}

static int nv43_3d_has_faulted(void) { return g_nv43_3d.faulted ? 1 : 0; }

static pdv_gpu_surf_t nv43_3d_surf_create_locked(int w, int h, uint32_t format) {
    if (g_nv43_3d.faulted || !g_nv43_3d.layout_ready) return 0U;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return 0U;
    if (format != PDV_DWM_FMT_XRGB8888 && format != PDV_DWM_FMT_ARGB8888) return 0U;
    /* WM GPU compositor convention (Phase 6): the first mode-sized public
     * surf_create returns a handle aliasing the fixed Back RT instead of
     * burning another screen-sized block out of the dynamic heap.  The handle
     * follows the Back RT across front/back page flips, is never texture
     * bound by the compositor and is not heap backed (surf_destroy only
     * releases the handle slot). */
    if (!g_nv43_3d.back_handle_issued && g_nv43_3d.active &&
        w == (int)g_nv43_3d.mode_w && h == (int)g_nv43_3d.mode_h) {
        int slot = -1;
        for (int i = 0; i < NV43_3D_SURF_MAX; ++i)
            if (!g_nv43_3d.surf[i].used) { slot = i; break; }
        if (slot < 0) return 0U;
        g_nv43_3d.surf[slot] = (nv43_3d_surf_t){
            .used = 1,
            .w = (uint16_t)w,
            .h = (uint16_t)h,
            .off = g_nv43_3d.back_off,
            .size = g_nv43_3d.mode_pitch * g_nv43_3d.mode_h,
            .pitch = g_nv43_3d.mode_pitch,
            .format = format,
            .fixed = 1,
        };
        g_nv43_3d.back_handle_issued = 1;
        return (pdv_gpu_surf_t)(slot + 1);
    }
    uint32_t pitch = nv43_3d_align64((uint32_t)w * 4U);
    uint64_t bytes = (uint64_t)pitch * (uint64_t)(uint32_t)h;
    if (bytes > 0x04000000ULL) return 0U;
    int slot = -1;
    for (int i = 0; i < NV43_3D_SURF_MAX; ++i)
        if (!g_nv43_3d.surf[i].used) { slot = i; break; }
    if (slot < 0) return 0U;
    uint32_t off = 0U;
    if (!nv43_3d_heap_alloc((uint32_t)bytes, &off)) return 0U;
    g_nv43_3d.surf[slot] = (nv43_3d_surf_t){
        .used = 1,
        .w = (uint16_t)w,
        .h = (uint16_t)h,
        .off = off,
        .size = (uint32_t)bytes,
        .pitch = pitch,
        .format = format,
    };
    return (pdv_gpu_surf_t)(slot + 1);
}

static void nv43_3d_surf_destroy_locked(pdv_gpu_surf_t s) {
    if (!s || s > NV43_3D_SURF_MAX) return;
    nv43_3d_surf_t* e = &g_nv43_3d.surf[s - 1U];
    if (!e->used) return;
    if (e->fixed) {
        /* Back RT handle teardown (e.g. switching from Tier 2 Crystal back to
         * Tier 1 Basic): wait idle and restore scanout to Front FB 0 so CPU
         * Tier 1 immediately renders to the visible buffer. */
        if (!g_nv43_3d.faulted && g_nv43_3d.draws_pending) (void)nv43_3d_wait_idle();
        if (g_nv43_3d.front_off != NV43_3D_FRONT_OFF) {
            nv43_3d_restore_scanout();
            nv43_3d_wait_vblank_latch();
            g_nv43_3d.back_off = g_nv43_3d.front_off;
            g_nv43_3d.front_off = NV43_3D_FRONT_OFF;
        }
        g_nv43_3d.back_handle_issued = 0;
        *e = (nv43_3d_surf_t){0};
        return;
    }
    if (!g_nv43_3d.faulted && g_nv43_3d.draws_pending) (void)nv43_3d_wait_idle();
    for (int u = 0; u < NV43_3D_TEX_UNITS; ++u)
        if (g_nv43_3d.tex_valid[u] && g_nv43_3d.tex_off[u] == e->off)
            g_nv43_3d.tex_valid[u] = 0; /* the slot may be reallocated later */
    nv43_3d_heap_free(e->off);
    *e = (nv43_3d_surf_t){0};
}

/* CPU write-combining row copy + memory barrier (plan 7.4-4 step 1). */
static int nv43_3d_surf_upload_rect_locked(pdv_gpu_surf_t s, int dx, int dy,
                                           const void* src_pixels, int src_pitch,
                                           int w, int h) {
    if (g_nv43_3d.faulted || !s || s > NV43_3D_SURF_MAX) return 0;
    nv43_3d_surf_t* e = &g_nv43_3d.surf[s - 1U];
    if (!e->used || !src_pixels || src_pitch <= 0 || w <= 0 || h <= 0) return 0;
    if ((int64_t)w * 4 > (int64_t)src_pitch) return 0;
    if (dx < 0 || dy < 0 || dx > (int)e->w - w || dy > (int)e->h - h) return 0;
    if (g_nv43_3d.draws_pending && !nv43_3d_wait_idle()) return 0;
    uint32_t first = e->off + (uint32_t)dy * e->pitch + (uint32_t)dx * 4U;
    size_t span = (size_t)(h - 1) * e->pitch + (size_t)w * 4U;
    if (!e->map && e->size > 0U && !e->fixed) {
        e->map = (volatile uint8_t*)g_kapi->mmio_map_wc(g_bar1 + e->off,
                                                        (size_t)e->size);
    }
    volatile uint8_t* dst = e->map
        ? (e->map + (size_t)dy * e->pitch + (size_t)dx * 4U)
        : (volatile uint8_t*)g_kapi->mmio_map_wc(g_bar1 + first, span);
    if (!dst) return 0;
    const uint8_t* s8 = (const uint8_t*)src_pixels;
    for (int row = 0; row < h; ++row) {
        const uint8_t* srow = s8 + (size_t)row * (size_t)src_pitch;
        volatile uint8_t* drow8 = dst + (size_t)row * e->pitch;
        int col = 0;
        if (w > 0 && ((uintptr_t)drow8 & 7U) == 4U) {
            uint32_t px;
            __builtin_memcpy(&px, srow, 4U);
            *(volatile uint32_t*)drow8 = px;
            col = 1;
        }
        if (((uintptr_t)(drow8 + (size_t)col * 4U) & 7U) == 0U) {
            for (; col + 1 < w; col += 2) {
                uint64_t px2;
                __builtin_memcpy(&px2, srow + (size_t)col * 4U, 8U);
                *(volatile uint64_t*)(drow8 + (size_t)col * 4U) = px2;
            }
        }
        for (; col < w; ++col) {
            uint32_t px;
            __builtin_memcpy(&px, srow + (size_t)col * 4U, 4U);
            *(volatile uint32_t*)(drow8 + (size_t)col * 4U) = px;
        }
    }
    __asm__ __volatile__("" ::: "memory");
    g_kapi->fb_flush();
    (void)dst[0]; /* Drain posted PCIe BAR1 WC writes before GPU texture reads. */
    for (int u = 0; u < NV43_3D_TEX_UNITS; ++u)
        if (g_nv43_3d.tex_valid[u] && g_nv43_3d.tex_off[u] == e->off)
            g_nv43_3d.tex_valid[u] = 0;
    return 1;
}

static pdv_gpu_surf_t nv43_3d_surf_create(int w, int h, uint32_t format) {
    nv43_lock();
    pdv_gpu_surf_t s = nv43_3d_surf_create_locked(w, h, format);
    nv43_unlock();
    return s;
}

static void nv43_3d_surf_destroy(pdv_gpu_surf_t s) {
    nv43_lock();
    nv43_3d_surf_destroy_locked(s);
    nv43_unlock();
}

static int nv43_3d_surf_upload_rect(pdv_gpu_surf_t s, int dx, int dy,
                                    const void* src_pixels, int src_pitch,
                                    int w, int h) {
    nv43_lock();
    int r = nv43_3d_surf_upload_rect_locked(s, dx, dy, src_pixels, src_pitch, w, h);
    nv43_unlock();
    return r;
}

static int nv43_3d_frame_begin(void) {
    nv43_lock();
    if (!g_nv43_3d.active || g_nv43_3d.faulted || !g_nv43_3d.layout_ready) {
        nv43_unlock();
        return 0;
    }
    if (g_nv43_3d.frame_open) {
        nv43_unlock();
        return 0; /* previous frame was never presented */
    }
    if (!(g_nv43_3d.flags & NV43_3D_F_STATIC)) {
        if (!nv43_3d_emit_static()) {
            nv43_unlock();
            return 0;
        }
    }
    if (!nv43_3d_emit_rt(g_nv43_3d.back_off, g_nv43_3d.mode_w, g_nv43_3d.mode_h,
                         g_nv43_3d.mode_pitch, PDV_DWM_FMT_XRGB8888)) {
        nv43_unlock();
        return 0;
    }
    g_nv43_3d.vert_slot = 0;
    g_nv43_3d.frame_open = 1;
    nv43_unlock();
    return 1;
}

static void nv43_3d_draw_quad_solid(int x, int y, int w, int h, uint32_t argb) {
    nv43_lock();
    if (g_nv43_3d.active && !g_nv43_3d.faulted && g_nv43_3d.frame_open)
        (void)nv43_3d_draw_solid_impl(x, y, w, h, argb);
    nv43_unlock();
}

static void nv43_3d_draw_quad_tex(pdv_gpu_surf_t src, int sx, int sy, int sw, int sh,
                                  int dx, int dy, int dw, int dh,
                                  uint32_t tint_argb, uint32_t flags) {
    nv43_lock();
    if (g_nv43_3d.active && !g_nv43_3d.faulted && g_nv43_3d.frame_open &&
        src && src <= NV43_3D_SURF_MAX) {
        nv43_3d_surf_t* e = &g_nv43_3d.surf[src - 1U];
        if (e->used && sw > 0 && sh > 0 && dw > 0 && dh > 0) {
            uint32_t filter = (flags & PDV_DWM_FLAG_BILINEAR) ? NV43_3D_TEXFILTER_LINEAR
                                                              : NV43_3D_TEXFILTER_NEAREST;
            int blend = (flags & PDV_DWM_FLAG_ALPHA_BLEND) ? 1 : 0;
            (void)nv43_3d_draw_tex_impl(e->off, e->w, e->h, e->pitch, filter,
                                        sx, sy, sw, sh, dx, dy, dw, dh, tint_argb, blend);
        }
    }
    nv43_unlock();
}

/* Real-time crystal glass (plan 7.4-3): Back RT -> 1/2 downsample -> H blur ->
 * V blur -> fp_crystal_glass, only over the (expanded) glass rect.  The
 * render target is left pointing at the surface it was called on, so ordinary
 * 2D-in-3D draws can continue right after it.
 *   corner_radius == 0 : rectangular glass (top bar / menus).
 *   corner_radius  > 0 : 8 px rounded top corners (Neko Crystal radius). */
static void nv43_3d_draw_crystal_glass(int x, int y, int w, int h,
                                       int corner_radius, uint32_t tint_argb,
                                       uint8_t blur_radius, uint8_t highlight_alpha) {
    nv43_lock();
    if (g_nv43_3d.active && !g_nv43_3d.faulted && g_nv43_3d.frame_open)
        (void)nv43_3d_glass_impl(x, y, w, h, corner_radius, tint_argb,
                                 highlight_alpha, blur_radius);
    nv43_unlock();
}

static int nv43_3d_frame_present(int wait_vblank) {
    nv43_lock();
    if (!g_nv43_3d.active || g_nv43_3d.faulted || !g_nv43_3d.frame_open) {
        nv43_unlock();
        return 0;
    }
    if (!nv43_3d_wait_idle()) {
        nv43_unlock();
        return 0;
    }
    g_kapi->fb_flush();
    /* Ensure CRTC uses VSYNC-latched MMIO PCRTC_START (bit 0 set, bit 1 HSYNC
     * flip cleared).  Write NV_CRTC_START_REG *before* waiting for the VBlank
     * latch edge so hardware atomically switches scanout to back_off on VSYNC
     * and the previous front_off is completely idle before we recycle it as
     * the next frame's Back RT. */
    nv43_3d_config_vsync_start();
    uint32_t presented = g_nv43_3d.back_off;
    nvidia_pcrtc_write(NV_CRTC_START_REG, presented);
    (void)nvidia_pcrtc_read(NV_CRTC_START_REG);
    if (wait_vblank) nv43_3d_wait_vblank_latch();
    g_nv43_3d.back_off = g_nv43_3d.front_off;
    g_nv43_3d.front_off = presented;
    /* Keep the Back RT handle (if handed out) pointing at the buffer the next
     * frame_begin() renders into. */
    if (g_nv43_3d.back_handle_issued) {
        for (int i = 0; i < NV43_3D_SURF_MAX; ++i)
            if (g_nv43_3d.surf[i].used && g_nv43_3d.surf[i].fixed)
                g_nv43_3d.surf[i].off = g_nv43_3d.back_off;
    }
    g_nv43_3d.frame_open = 0;
    g_nv43_3d.vert_slot = 0;
    nv43_unlock();
    return 1;
}

static const pdv_dwm_ops_t g_nv43_3d_ops = {
    .get_caps          = nv43_3d_get_caps,
    .surf_create       = nv43_3d_surf_create,
    .surf_destroy      = nv43_3d_surf_destroy,
    .surf_upload_rect  = nv43_3d_surf_upload_rect,
    .frame_begin       = nv43_3d_frame_begin,
    .draw_quad_solid   = nv43_3d_draw_quad_solid,
    .draw_quad_tex     = nv43_3d_draw_quad_tex,
    .draw_crystal_glass = nv43_3d_draw_crystal_glass,
    .frame_present     = nv43_3d_frame_present,
    .has_faulted       = nv43_3d_has_faulted,
};

/* Only NV43 (GeForce 6600LE) registers the NV40_3D backend. */
static const pdv_dwm_ops_t* nv43_3d_get_ops(void) {
    return g_nv43.eligible ? &g_nv43_3d_ops : NULL;
}

/* ------------------------------------------------------------------------- */
/* Off-screen readback self-test (plan 7.4-5)                                 */
/* ------------------------------------------------------------------------- */
/* Map the self-test render target after the GPU drained, or fault cleanly. */
static int nv43_3d_rt_readback(const nv43_3d_surf_t* rte,
                               const volatile uint32_t** out) {
    if (!nv43_3d_wait_idle() || g_nv43_3d.faulted) return 0;
    g_kapi->fb_flush();
    __asm__ __volatile__("mfence" ::: "memory");
    const volatile uint32_t* px = (const volatile uint32_t*)
        g_kapi->mmio_map_wc(g_bar1 + rte->off,
                            (size_t)rte->pitch * NV43_3D_SELF_SIZE);
    if (!px) return 0;
    *out = px;
    return 1;
}

static int nv43_3d_selftest_fail(int stage, int x, int y, uint32_t got, uint32_t want) {
    if (stage == 1)
        klog_info("[NV43] 3D DWM self-test FAIL(stage1) at (%d,%d): got %08x expected %08x",
                  x, y, got, want);
    else if (stage == 2)
        klog_info("[NV43] 3D DWM self-test FAIL(blur) at (%d,%d): got %08x expected %08x",
                  x, y, got, want);
    else if (stage == 3)
        klog_info("[NV43] 3D DWM self-test FAIL(tint) at (%d,%d): got %08x expected %08x",
                  x, y, got, want);
    else if (stage == 4)
        klog_info("[NV43] 3D DWM self-test FAIL(highlight) at (%d,%d): got %08x",
                  x, y, got);
    else
        klog_info("[NV43] 3D DWM self-test FAIL(corner mask) at (%d,%d): got %08x",
                  x, y, got);
    nv43_3d_fault("3D self-test readback mismatch");
    return 0;
}

static int nv43_3d_selftest(void) {
    if (!g_nv43_3d.layout_ready) return 0;
    pdv_gpu_surf_t rt = nv43_3d_surf_create_locked(NV43_3D_SELF_SIZE, NV43_3D_SELF_SIZE,
                                                   PDV_DWM_FMT_ARGB8888);
    pdv_gpu_surf_t tex = nv43_3d_surf_create_locked(NV43_3D_SELF_TEX, NV43_3D_SELF_TEX,
                                                    PDV_DWM_FMT_ARGB8888);
    if (!rt || !tex) {
        klog_info("[NV43] 3D DWM self-test FAIL: surface allocation");
        nv43_3d_fault("self-test surface allocation failed");
        if (rt) nv43_3d_surf_destroy_locked(rt);
        if (tex) nv43_3d_surf_destroy_locked(tex);
        return 0;
    }
    /* Seed the 16x16 source surface one row at a time (keeps the kernel
     * stack frame tiny). */
    int ok = 1;
    for (int y = 0; y < NV43_3D_SELF_TEX && ok; ++y) {
        uint32_t row[NV43_3D_SELF_TEX];
        for (int x = 0; x < NV43_3D_SELF_TEX; ++x)
            row[x] = nv43_3d_self_tex_pixel(x, y);
        ok = nv43_3d_surf_upload_rect_locked(tex, 0, y, row, NV43_3D_SELF_TEX * 4,
                                             NV43_3D_SELF_TEX, 1);
    }
    nv43_3d_surf_t* rte = &g_nv43_3d.surf[rt - 1U];
    uint32_t stride = rte->pitch >> 2;
    /* Pre-seed the off-screen self-test RT with a known sentinel so any
     * readback failure unambiguously distinguishes untouched VRAM from
     * corrupted rasterizer / shader output. */
    for (int y = 0; y < NV43_3D_SELF_SIZE && ok; ++y) {
        uint32_t row[NV43_3D_SELF_SIZE];
        for (int x = 0; x < NV43_3D_SELF_SIZE; ++x) row[x] = NV43_3D_SELF_SENTINEL;
        ok = nv43_3d_surf_upload_rect_locked(rt, 0, y, row, NV43_3D_SELF_SIZE * 4,
                                             NV43_3D_SELF_SIZE, 1);
    }
    if (ok) ok = nv43_3d_emit_static() && nv43_3d_wait_idle();
    if (ok) ok = nv43_3d_emit_rt(rte->off, NV43_3D_SELF_SIZE, NV43_3D_SELF_SIZE,
                                 rte->pitch, PDV_DWM_FMT_ARGB8888) &&
                 nv43_3d_wait_idle();
    /* Stage 1: solid fill of the whole 32x32 RT + 16x16 textured quad.
     * Wait between the two draws so any hardware fault clearly isolates
     * solid-pass vs textured-pass execution. */
    if (ok) {
        ok = nv43_3d_draw_solid_impl(0, 0, NV43_3D_SELF_SIZE, NV43_3D_SELF_SIZE,
                                     NV43_3D_SELF_SOLID) &&
             nv43_3d_wait_idle() &&
             nv43_3d_draw_tex_impl(g_nv43_3d.surf[tex - 1U].off,
                                   NV43_3D_SELF_TEX, NV43_3D_SELF_TEX,
                                   g_nv43_3d.surf[tex - 1U].pitch,
                                   NV43_3D_TEXFILTER_LINEAR,
                                   0, 0, NV43_3D_SELF_TEX, NV43_3D_SELF_TEX,
                                   NV43_3D_SELF_DEST_X, NV43_3D_SELF_DEST_Y,
                                   NV43_3D_SELF_TEX, NV43_3D_SELF_TEX,
                                   0xFFFFFFFFU, 0);
    }
    if (ok) ok = nv43_3d_wait_idle();
    if (!ok || g_nv43_3d.faulted) {
        klog_info("[NV43] 3D DWM self-test FAIL: command stream");
        if (!g_nv43_3d.faulted) nv43_3d_fault("self-test command stream failed");
        nv43_3d_surf_destroy_locked(rt);
        nv43_3d_surf_destroy_locked(tex);
        return 0;
    }
    g_kapi->fb_flush();
    __asm__ __volatile__("mfence" ::: "memory");

    const volatile uint32_t* px = (const volatile uint32_t*)
        g_kapi->mmio_map_wc(g_bar1 + rte->off,
                            (size_t)rte->pitch * NV43_3D_SELF_SIZE);
    if (!px) {
        klog_info("[NV43] 3D DWM self-test FAIL: readback mapping");
        nv43_3d_fault("self-test readback mapping failed");
        nv43_3d_surf_destroy_locked(rt);
        nv43_3d_surf_destroy_locked(tex);
        return 0;
    }
    for (int y = 0; y < NV43_3D_SELF_SIZE; ++y) {
        for (int x = 0; x < NV43_3D_SELF_SIZE; ++x) {
            uint32_t got = px[(uint32_t)y * stride + (uint32_t)x];
            uint32_t want = nv43_3d_self_expected(x, y);
            if (got != want) {
                uint32_t p00 = px[0];
                uint32_t pmid = px[15U * stride + 15U];
                uint32_t ctx_cur = g_regs ? nv43_read(0x40032CU) : 0U;
                uint32_t ctx_ucode = g_regs ? nv43_read(0x400308U) : 0U;
                klog_info("[NV43] 3D DWM self-test diag: sentinel=%08x rt(0,0)=%08x rt(15,15)=%08x grctx=%d cur=%08x ucode=%08x",
                          NV43_3D_SELF_SENTINEL, p00, pmid, g_nv43.grctx_loaded,
                          ctx_cur, ctx_ucode);
                return nv43_3d_selftest_fail(1, x, y, got, want);
            }
        }
    }

    /* ---------------- Stage 2: real-time blur + crystal glass ---------------- */
    /* (a) Blur identity: a uniform source, tint_a = 0 and no highlight must
     *     reproduce the background everywhere (+/-1 for the kernel round trip). */
    if (ok) ok = nv43_3d_draw_solid_impl(0, 0, NV43_3D_SELF_SIZE, NV43_3D_SELF_SIZE,
                                         NV43_3D_SELF_BG);
    if (ok) ok = nv43_3d_glass_impl(4, 4, 24, 24, 0, 0x00000000U, 0,
                                    NV43_BLUR_REF_RADIUS);
    if (ok) ok = nv43_3d_rt_readback(rte, &px);
    if (!ok) {
        if (!g_nv43_3d.faulted) nv43_3d_fault("self-test blur command stream failed");
        nv43_3d_surf_destroy_locked(rt);
        nv43_3d_surf_destroy_locked(tex);
        return 0;
    }
    for (int y = 0; y < NV43_3D_SELF_SIZE; ++y)
        for (int x = 0; x < NV43_3D_SELF_SIZE; ++x) {
            uint32_t got = px[(uint32_t)y * stride + (uint32_t)x];
            if (!nv43_3d_argb_near(got, NV43_3D_SELF_BG, 1))
                return nv43_3d_selftest_fail(2, x, y, got, NV43_3D_SELF_BG);
        }

    /* (b) Tint blend: tint_a = 1.0 must replace RGB with the tint inside the
     *     panel while leaving the outside untouched. */
    if (!nv43_3d_glass_impl(4, 4, 24, 24, 0, NV43_3D_SELF_TINT, 0,
                            NV43_BLUR_REF_RADIUS) ||
        !nv43_3d_rt_readback(rte, &px)) {
        if (!g_nv43_3d.faulted) nv43_3d_fault("self-test tint command stream failed");
        nv43_3d_surf_destroy_locked(rt);
        nv43_3d_surf_destroy_locked(tex);
        return 0;
    }
    for (int y = 0; y < NV43_3D_SELF_SIZE; ++y)
        for (int x = 0; x < NV43_3D_SELF_SIZE; ++x) {
            int inside = (x >= 4 && x < 28 && y >= 4 && y < 28);
            uint32_t want = inside ? NV43_3D_SELF_TINT : NV43_3D_SELF_BG;
            uint32_t got = px[(uint32_t)y * stride + (uint32_t)x];
            if (!nv43_3d_argb_near(got, want, 1))
                return nv43_3d_selftest_fail(3, x, y, got, want);
        }

    /* (c) Atlas highlight: tint_a = 0 with hl_a = 1.0 makes the top row of the
     *     panel saturate to white while the bottom stays close to the
     *     background; the rect mask must stay fully opaque. */
    if (!nv43_3d_glass_impl(4, 4, 24, 24, 0, 0x00000000U, 255,
                            NV43_BLUR_REF_RADIUS) ||
        !nv43_3d_rt_readback(rte, &px)) {
        if (!g_nv43_3d.faulted) nv43_3d_fault("self-test highlight command stream failed");
        nv43_3d_surf_destroy_locked(rt);
        nv43_3d_surf_destroy_locked(tex);
        return 0;
    }
    for (int x = 4; x < 28; ++x) {
        uint32_t top = px[4U * stride + (uint32_t)x];
        uint32_t bot = px[27U * stride + (uint32_t)x];
        if (((top >> 16) & 0xFFU) < 254U || ((top >> 8) & 0xFFU) < 254U ||
            (top & 0xFFU) < 254U || ((top >> 24) & 0xFFU) != 0xFFU)
            return nv43_3d_selftest_fail(4, x, 4, top, 0xFFFFFFFFU);
        if (((bot >> 16) & 0xFFU) >= 200U || ((bot >> 24) & 0xFFU) != 0xFFU)
            return nv43_3d_selftest_fail(4, x, 27, bot, 0x00000000U);
    }

    /* (d) Rounded corner mode: the outermost TL/TR atlas texels have zero
     *     coverage, so the background survives there while the interior and
     *     the square bottom corners take the tint. */
    if (!nv43_3d_draw_solid_impl(0, 0, NV43_3D_SELF_SIZE, NV43_3D_SELF_SIZE,
                                 NV43_3D_SELF_BG) ||
        !nv43_3d_glass_impl(4, 4, 24, 24, NV43_GLASS_CORNER_R, NV43_3D_SELF_TINT, 0,
                            NV43_BLUR_REF_RADIUS) ||
        !nv43_3d_rt_readback(rte, &px)) {
        if (!g_nv43_3d.faulted) nv43_3d_fault("self-test corner command stream failed");
        nv43_3d_surf_destroy_locked(rt);
        nv43_3d_surf_destroy_locked(tex);
        return 0;
    }
    static const struct { uint8_t x, y; uint32_t want; } corner_checks[] = {
        {4, 4, NV43_3D_SELF_BG},    /* TL corner: uncovered  -> background   */
        {27, 4, NV43_3D_SELF_BG},   /* TR corner: uncovered  -> background   */
        {16, 10, NV43_3D_SELF_TINT},/* top strip interior    -> opaque tint  */
        {4, 27, NV43_3D_SELF_TINT}, /* bottom-left (square)  -> opaque tint  */
        {27, 27, NV43_3D_SELF_TINT},/* bottom-right (square) -> opaque tint  */
    };
    for (unsigned int i = 0; i < sizeof(corner_checks) / sizeof(corner_checks[0]); ++i) {
        uint32_t got = px[(uint32_t)corner_checks[i].y * stride + corner_checks[i].x];
        if (!nv43_3d_argb_near(got, corner_checks[i].want, 1))
            return nv43_3d_selftest_fail(5, corner_checks[i].x, corner_checks[i].y,
                                         got, corner_checks[i].want);
    }

    nv43_3d_surf_destroy_locked(rt);
    nv43_3d_surf_destroy_locked(tex);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Mode / layout configuration                                                */
/* ------------------------------------------------------------------------- */
static int nv43_3d_layout(int w, int h, uint32_t pitch, uint32_t limit) {
    if (w <= 0 || h <= 0 || pitch == 0U) return 0;
    if ((pitch & (NV43_3D_ALIGN - 1U)) || pitch < (uint32_t)w * 4U) return 0;
    uint64_t fb = (uint64_t)pitch * (uint64_t)(uint32_t)h;
    if (fb > 0x02000000ULL) return 0;                  /* Front + Back <= 64 MiB */
    uint32_t fb_bytes = (uint32_t)((fb + 63ULL) & ~63ULL);
    uint32_t blur_w = (uint32_t)(w / 2), blur_h = (uint32_t)(h / 2);
    if (!blur_w || !blur_h) return 0;
    uint32_t blur_pitch = nv43_3d_align64(blur_w * 4U);
    uint32_t blur_bytes = (uint32_t)(((uint64_t)blur_pitch * blur_h + 63ULL) & ~63ULL);
    uint64_t back = fb_bytes;
    uint64_t blur_a = back + fb_bytes;
    uint64_t blur_b = blur_a + blur_bytes;
    /* Align the shader/atlas pool to 256 bytes for NV40 FP_ACTIVE_PROGRAM. */
    uint64_t atlas = (blur_b + blur_bytes + 255ULL) & ~255ULL;
    uint64_t heap = atlas + NV43_3D_ATLAS_BYTES;
    if (heap + 64ULL * 1024ULL > (uint64_t)limit) return 0;
    if (!nv43_range_is_linear(0U, (uint32_t)(heap + 64ULL * 1024ULL))) return 0;
    nv43_3d_layout_clear();
    g_nv43_3d.front_off = NV43_3D_FRONT_OFF;
    g_nv43_3d.back_off = (uint32_t)back;
    g_nv43_3d.blur_a_off = (uint32_t)blur_a;
    g_nv43_3d.blur_b_off = (uint32_t)blur_b;
    g_nv43_3d.blur_bytes = blur_bytes;
    g_nv43_3d.blur_w = blur_w;
    g_nv43_3d.blur_h = blur_h;
    g_nv43_3d.blur_pitch = blur_pitch;
    g_nv43_3d.atlas_off = (uint32_t)atlas;
    g_nv43_3d.heap_start = (uint32_t)heap;
    g_nv43_3d.heap_end = limit;
    g_nv43_3d.mode_w = (uint32_t)w;
    g_nv43_3d.mode_h = (uint32_t)h;
    g_nv43_3d.mode_pitch = pitch;
    g_nv43_3d.rt_w = (uint32_t)w;
    g_nv43_3d.rt_h = (uint32_t)h;
    g_nv43_3d.rt_pitch = pitch;
    g_nv43_3d.rt_fmt = PDV_DWM_FMT_XRGB8888;
    /* One free block covering the remainder of [0..work_off). */
    g_nv43_3d.block[0].off = (uint32_t)heap;
    g_nv43_3d.block[0].size = limit - (uint32_t)heap;
    g_nv43_3d.block[0].used = 0;
    g_nv43_3d.block_count = 1;
    g_nv43_3d.layout_ready = 1;
    return 1;
}

/* Called after every successful NV43 modeset (probe and set_mode_ex).  A mode
 * change rebuilds the RT / blur / atlas partition and drops every old surface
 * handle; a sticky fault is never retried at the next modeset. */
static void nv43_3d_configure(const pdv_fb_surface_t* surf) {
    nv43_lock();
    nv43_3d_layout_clear();
    g_nv43_3d.active = 0;
    if (!g_nv43.eligible || !surf) { nv43_unlock(); return; }
    if (g_nv43_3d.faulted) {
        nv43_3d_status_text();
        nv43_unlock();
        return;
    }
    if (!g_nv43.engine_ready || !g_nv43.work_off || !g_nv43.scratch ||
        !g_nv43.ring || !g_nv43.user || !g_nv43.pramin) {
        nv43_unlock();
        return;
    }
    if (surf->bpp != 32 || surf->width < 64U || surf->height < 64U) {
        nv43_unlock();
        return;
    }
    if (surf->framebuffer_phys < g_bar1) {
        nv43_unlock();
        return;
    }
    /* The DWM Front FB is VRAM offset 0, which must also be the kernel's 2D
     * LFB so a runtime fault can simply restore the scanout to 0 and the
     * CPU/2D Neko Basic compositor stays visible. */
    if (surf->framebuffer_phys - g_bar1 != NV43_3D_FRONT_OFF) {
        klog_info("[NV43] 3D DWM off: LFB not at VRAM offset 0 (0x%x)",
                  (unsigned int)(surf->framebuffer_phys - g_bar1));
        nv43_unlock();
        return;
    }
    if (!nv43_3d_layout((int)surf->width, (int)surf->height, surf->pitch,
                        g_nv43.work_off)) {
        klog_info("[NV43] 3D DWM off: VRAM layout does not fit (work_off=0x%x)",
                  g_nv43.work_off);
        nv43_unlock();
        return;
    }
    if (!g_nv43_3d.obj_ready && !nv43_3d_init_object()) {
        nv43_3d_fault("NV40_3D object registration failed");
        nv43_unlock();
        return;
    }
    g_nv43_3d.obj_ready = 1;
    if (!g_nv43_3d.selftest_done) {
        if (!nv43_3d_selftest()) { nv43_unlock(); return; }
        g_nv43_3d.selftest_done = 1;
        klog_info("[NV43] 3D DWM self-test PASS (solid/tex/blur/crystal_glass)");
    }
    /* Restore blur_ready after nv43_3d_layout_clear() on mode changes once the
     * self-test has passed (frame_begin() re-uploads the atlas at the new offset). */
    g_nv43_3d.blur_ready = 1;
    g_nv43_3d.active = 1;
    g_nv43_3d.frame_open = 0;
    g_nv43_3d.vert_slot = 0;
    nv43_3d_config_vsync_start();
    nv43_3d_status_text();
    klog_info("[NV43] 3D DWM ready: front=0x%x back=0x%x blur=0x%x/0x%x (%ux%u p%u) atlas=0x%x heap=0x%x-0x%x %ux%u caps=%08x",
              g_nv43_3d.front_off, g_nv43_3d.back_off, g_nv43_3d.blur_a_off,
              g_nv43_3d.blur_b_off, g_nv43_3d.blur_w, g_nv43_3d.blur_h,
              g_nv43_3d.blur_pitch, g_nv43_3d.atlas_off, g_nv43_3d.heap_start,
              g_nv43_3d.heap_end, g_nv43_3d.mode_w, g_nv43_3d.mode_h,
              nv43_3d_get_caps());
    nv43_unlock();
}
