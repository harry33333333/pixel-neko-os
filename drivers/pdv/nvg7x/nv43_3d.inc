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
 * Ring 0 rule (-mgeneral-regs-only): there is no float/double anywhere in this
 * file.  Every IEEE-754 single precision word that is pushed to the 3D pipe
 * (vertices, UVs, colors, viewport transforms) is produced by integer bit
 * arithmetic (nv43_f32_from_i32 / nv43_f32_from_q16 / nv43_f32_from_u8_norm).
 *
 * Phase 5 scope (Neko_Crystal_plan.md 7.3 / 7.4):
 *   - 64B aligned VRAM layout: Front FB @0, Back RT, blur ping-pong A/B,
 *     fixed 1 MiB Shader & UI Atlas pool, dynamic surface heap to work_off.
 *   - NV40_3D object (handle 0x80000020, instance 0x1210, class 0x02084097,
 *     subchannel 7) with a minimal 2D-in-3D pipeline: linear NPOT RECT
 *     A8R8G8B8 textures, bilinear filtering, depth/stencil/cull disabled.
 *   - Two pre-assembled FP30 micro programs (fp_solid, fp_tex_tint) plus one
 *     pass-through vertex program (Phase 6 extends this with the separable
 *     blur and fp_crystal_glass in nv43_shaders.h).
 *   - Full pdv_dwm_ops_t implementation, VBlank page flip, off-screen
 *     readback self-test and PFIFO/PGRAPH fault isolation that keeps 2D,
 *     scanout and the hardware cursor alive. */

/* ------------------------------------------------------------------------- */
/* NV40_3D object identity (plan 7.4-1)                                       */
/* ------------------------------------------------------------------------- */
#define NV43_HANDLE_3D        0x80000020U
#define NV43_3D_INST          0x1210U
#define NV43_3D_CLASS_WORD    0x02084097U
#define NV43_SUB_3D           7U

/* NV40_3D (class 0x4097) method addresses.  All fit the 13 bit method field
 * of the NV4x pushbuffer packet header used by NV43_PACKET(). */
#define NV43_3D_M_DMA_NOTIFY          0x0180U
#define NV43_3D_M_DMA_TEXTURE0        0x0184U
#define NV43_3D_M_DMA_TEXTURE1        0x0188U
#define NV43_3D_M_DMA_COLOR0          0x0194U
#define NV43_3D_M_DMA_ZETA            0x0198U
#define NV43_3D_M_DMA_VTXBUF0         0x019CU
#define NV43_3D_M_RT_HORIZ            0x0200U
#define NV43_3D_M_RT_VERT             0x0204U
#define NV43_3D_M_RT_FORMAT           0x0208U
#define NV43_3D_M_COLOR0_PITCH        0x020CU
#define NV43_3D_M_COLOR0_OFFSET       0x0210U
#define NV43_3D_M_ZETA_OFFSET         0x0214U
#define NV43_3D_M_RT_ENABLE           0x0220U
#define NV43_3D_M_ZETA_PITCH          0x022CU
#define NV43_3D_M_VIEWPORT_TX_ORIGIN  0x02B8U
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
#define NV43_3D_M_COLOR_LOGIC_OP_EN    0x0374U
#define NV43_3D_M_NORMALIZE_ENABLE    0x037CU
#define NV43_3D_M_DEPTH_RANGE_NEAR    0x0394U
#define NV43_3D_M_LINE_SMOOTH_ENABLE  0x03BCU
#define NV43_3D_M_FP_ACTIVE_PROGRAM   0x08E4U
#define NV43_3D_M_VIEWPORT_HORIZ      0x0A00U
#define NV43_3D_M_VIEWPORT_VERT       0x0A04U
#define NV43_3D_M_VIEWPORT_TRANSLATE  0x0A20U
#define NV43_3D_M_POLYGON_OFFSET_PT   0x0A60U
#define NV43_3D_M_DEPTH_FUNC          0x0A6CU
#define NV43_3D_M_DEPTH_WRITE_ENABLE  0x0A70U
#define NV43_3D_M_DEPTH_TEST_ENABLE   0x0A74U
#define NV43_3D_M_TEX_FILTER_OPT0     0x0B00U
#define NV43_3D_M_UNK_0B40            0x0B40U
#define NV43_3D_M_VP_UPLOAD_INST0     0x0B80U
#define NV43_3D_M_VERTEX_TWO_SIDE_EN  0x142CU
#define NV43_3D_M_VP_CLIP_PLANES_EN   0x1478U
#define NV43_3D_M_POLY_STIPPLE_EN     0x147CU
#define NV43_3D_M_VTXBUF0             0x1680U
#define NV43_3D_M_VTX_CACHE_INVALIDATE 0x1714U
#define NV43_3D_M_VTXFMT0             0x1740U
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
#define NV43_3D_M_DEPTH_CONTROL       0x1D78U
#define NV43_3D_M_COORD_CONVENTIONS   0x1D88U
#define NV43_3D_M_RT_UNK_1DA4         0x1DA4U
#define NV43_3D_M_PRIM_RESTART_EN     0x1DACU
#define NV43_3D_M_LINE_STIPPLE_EN     0x1DB4U
#define NV43_3D_M_ENGINE              0x1E94U
#define NV43_3D_M_VP_UPLOAD_FROM_ID   0x1E9CU
#define NV43_3D_M_VP_START_FROM_ID    0x1EA0U
#define NV43_3D_M_TEX_CACHE_CTL       0x1FD8U
#define NV43_3D_M_VP_ATTRIB_EN        0x1FF0U
#define NV43_3D_M_VP_RESULT_EN        0x1FF4U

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
#define NV43_3D_VERT_STRIDE             48U  /* pos(16) + color(16) + uv(16) */
#define NV43_3D_VTXFMT_F32X4 \
    (NV43_3D_VTXFMT_V32_FLOAT | (4U << 4) | (NV43_3D_VERT_STRIDE << 8))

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
#define NV43_3D_TEXFILTER_NEAREST       (0x00010000U | 0x01000000U)
#define NV43_3D_TEXFILTER_LINEAR        (0x00020000U | 0x02000000U)
/* S0 selects S1 for all components, S1 writes identity swizzle. */
#define NV43_3D_TEXSWZ_IDENTITY         0x0000AAE4U

/* FP_ACTIVE_PROGRAM DMA selector bits and mode. */
#define NV43_3D_FP_DMA0                 0x00000001U
#define NV43_3D_FP_DMA1                 0x00000002U
/* NV40 FP_CONTROL: bits 31:24 hold the temp register count (min 2). */
#define NV43_3D_FP_CONTROL_VAL          (2U << 24)
#define NV43_3D_ENGINE_FP_VP            0x00000103U
/* VP_RESULT_EN bits as emitted by the reference NV40 stack: COL0 -> bit0,
 * TEX0 (o[7]) -> bit14.  HPOS (o[0]) is always written. */
#define NV43_3D_VP_RESULT_COL0          0x00000001U
#define NV43_3D_VP_RESULT_TEX0          0x00004000U

/* ------------------------------------------------------------------------- */
/* VRAM layout & dynamic surface heap (plan 7.3)                              */
/* ------------------------------------------------------------------------- */
#define NV43_3D_SURF_MAX      64
#define NV43_3D_BLOCK_MAX     128
#define NV43_3D_ATLAS_BYTES   (1024U * 1024U)  /* fixed Shader & UI Atlas pool */
#define NV43_3D_ALIGN          64U

/* Offsets inside the Shader & UI Atlas pool. */
#define NV43_3D_AT_FP_SOLID   0x0000U  /* fp_solid      8 dwords */
#define NV43_3D_AT_FP_TEX     0x0040U  /* fp_tex_tint  12 dwords */
#define NV43_3D_AT_FP_BLUR    0x0080U  /* Phase 6: fp_blur_separable */
#define NV43_3D_AT_FP_GLASS   0x00C0U  /* Phase 6: fp_crystal_glass */
#define NV43_3D_AT_MASK       0x0100U  /* Phase 6: corner/shadow/highlight atlases */
#define NV43_3D_AT_VERT       0x1000U  /* per-quad vertex slots */
#define NV43_3D_AT_VERT_SZ    256U
#define NV43_3D_AT_VERT_SLOTS 96U      /* 0x1000..0x7000 */

#define NV43_3D_FRONT_OFF     0x00000000U  /* DWM Front Scanout FB */

/* Off-screen self-test geometry (32x32 RT, 16x16 textured quad). */
#define NV43_3D_SELF_SIZE     32
#define NV43_3D_SELF_TEX      16
#define NV43_3D_SELF_DEST_X   8
#define NV43_3D_SELF_DEST_Y   8
#define NV43_3D_SELF_SOLID    0xFF2A6CD0U

#define NV43_3D_WAIT_SPIN     100000U

/* Cached 3D state flags. */
#define NV43_3D_F_STATIC      0x01U  /* object bound + static pipeline state valid */

typedef struct {
    uint16_t used;
    uint16_t w;
    uint16_t h;
    uint32_t off;
    uint32_t size;
    uint32_t pitch;
    uint32_t format;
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
    int      blur_ready;     /* Phase 6 hook (nv43_shaders.h) for CAP_DWM_BLUR */
    int      frame_open;
    int      draws_pending;
    uint32_t flags;
    uint32_t cur_fp;         /* 0 none, 1 fp_solid, 2 fp_tex_tint */
    uint32_t cur_blend;      /* cached blend enable */
    int      cur_tex_valid;
    uint32_t cur_tex_off;
    uint32_t cur_tex_pitch;
    uint32_t cur_tex_npot;
    uint32_t cur_tex_filter;
    /* VRAM partition (64B aligned, all inside [0..work_off)). */
    uint32_t front_off;
    uint32_t back_off;
    uint32_t blur_a_off;
    uint32_t blur_b_off;
    uint32_t blur_bytes;
    uint32_t atlas_off;
    uint32_t heap_start;
    uint32_t heap_end;
    uint32_t mode_w;      /* desktop mode the layout was built for */
    uint32_t mode_h;
    uint32_t mode_pitch;
    uint32_t rt_w;        /* current render target (Back RT or off-screen) */
    uint32_t rt_h;
    uint32_t rt_pitch;
    uint32_t rt_off;
    uint32_t vert_slot;
    nv43_3d_surf_t  surf[NV43_3D_SURF_MAX];
    nv43_3d_block_t block[NV43_3D_BLOCK_MAX];
    int      block_count;
} nv43_3d_state_t;

static nv43_3d_state_t g_nv43_3d;

#define NV43_3D_FP_NONE 0U
#define NV43_3D_FP_SOLID_P 1U
#define NV43_3D_FP_TEX_P   2U

/* ------------------------------------------------------------------------- */
/* Integer IEEE-754 single precision construction (no float/double in Ring 0) */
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
        q = mag << shift; /* exact: mag < 2^(msb+1) (msb <= 23) */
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

/* int32 -> IEEE-754 single (e.g. screen coordinates). */
static uint32_t nv43_f32_from_i32(int32_t v) {
    int negative = v < 0;
    uint32_t mag = negative ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
    return nv43_f32_from_scaled(mag, 0, negative);
}

/* Q16.16 fixed point -> IEEE-754 single (e.g. sub-pixel texture coords). */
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
    /* q = round((c / 255) * 2^(23 - exp)) = round(c * 2^(31 - msb) / 255) */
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

/* Restore the scanout to the DWM Front FB at VRAM offset 0x00000000.  The DWM
 * pipeline is only ever enabled when the kernel 2D LFB already lives at
 * offset 0 (see nv43_3d_configure), so this is simultaneously the crisp
 * "Front FB" fallback and the 2D desktop buffer the CPU/2D compositor uses. */
static void nv43_3d_restore_scanout(void) {
    if (!g_nv43.eligible || !g_regs) return;
    nvidia_pcrtc_write(NV_CRTC_START_REG, NV43_3D_FRONT_OFF);
}

static void nv43_3d_status_text(void) {
    if (g_nv43_3d.faulted) {
        g_status = g_nv43.cursor_ready ? "NV43 2D + HW Cursor active (3D DWM fault)"
                                       : "NV43 2D active (3D DWM fault)";
    } else if (g_nv43_3d.active && g_nv43_3d.selftest_done) {
        g_status = g_nv43.cursor_ready ? "NV43 2D + 3D DWM + HW Cursor active"
                                       : "NV43 2D + 3D DWM active";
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
    g_nv43_3d.cur_tex_valid = 0;
    g_nv43_3d.flags &= ~NV43_3D_F_STATIC;
}

/* Runtime fault isolation (plan 7.4-5): clear the DWM capabilities, put the
 * scanout back on Front FB 0x00000000 and leave 2D / scanout / HW cursor
 * completely intact.  The 2D engine keeps running on the shared ring; if the
 * FIFO itself is wedged the existing nv43_wait_idle() path degrades 2D to the
 * CPU LFB as it already did before Phase 5. */
static void nv43_3d_fault(const char* reason) {
    if (g_nv43_3d.faulted) return;
    g_nv43_3d.faulted = 1;
    g_nv43_3d.active = 0;
    g_nv43_3d.draws_pending = 0;
    g_nv43_3d.frame_open = 0;
    nv43_3d_layout_clear();
    /* Acknowledge any pending PFIFO/PGRAPH interrupt so the 2D submit path is
     * not permanently blocked by a stale interrupt bit. */
    if (g_regs) {
        nv43_write(NV43_PFIFO_INTR, 0xFFFFFFFFU);
        nv43_write(NV43_PGRAPH_INTR, 0xFFFFFFFFU);
    }
    nv43_3d_restore_scanout();
    nv43_3d_status_text();
    klog_info("[NV43] 3D DWM disabled (%s); 2D/scanout/cursor preserved",
              reason);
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
/* Pre-assembled shader microcode                                             */
/* ------------------------------------------------------------------------- */
/* NV40 FP30 instruction word layout (4 dwords per instruction):
 *   w0 = opcode<<24 | outmask<<9 | out_reg<<1 | OUT_REG_HALF(bit7)
 *        | input_src<<13 | tex_unit<<17 | sat(bit31) | program_end(bit0)
 *   w1/w2/w3 = source 0/1/2 selection:
 *        type(bits0-1) | index<<2 | swizzle<<9 | negate(bit17)
 * Swizzle identity (x,y,z,w) = 0xE4; packed at bit 9 -> 0x0001C800.
 * Source types: 0 temp, 1 input, 2 constant. */
#define NV43_FP_W_SWZ      0x0001C800U
#define NV43_FP_W_INPUT    (NV43_FP_W_SWZ | 1U)
#define NV43_FP_W_TEMP0    (NV43_FP_W_SWZ | 0U)
#define NV43_FP_W_CONST    (NV43_FP_W_SWZ | 2U)
#define NV43_FP_OUT_MASK   0x00001E00U  /* write x,y,z,w */
#define NV43_FP_OUT_HALF   0x00000080U  /* result color / half-register flag */
#define NV43_FP_SRC_COL0   (0x1U << 13) /* fragment input: primary color */
#define NV43_FP_SRC_TC0    (0x4U << 13) /* fragment input: texcoord 0 */
#define NV43_FP_OP_MOV     0x01000000U
#define NV43_FP_OP_MUL     0x02000000U
#define NV43_FP_OP_TEX     0x17000000U
#define NV43_FP_PROG_END   0x00000001U

/* fp_solid: result.color = fragment.color (per-vertex tint, no constants). */
static const uint32_t g_nv43_fp_solid[8] = {
    NV43_FP_OP_MOV | NV43_FP_OUT_MASK | NV43_FP_OUT_HALF | NV43_FP_SRC_COL0,
    NV43_FP_W_INPUT, NV43_FP_W_INPUT, NV43_FP_W_INPUT,
    NV43_FP_PROG_END, 0U, 0U, 0U,
};

/* fp_tex_tint: r0 = TEX(texture0, v[TC0]); result.color = r0 * fragment.color */
static const uint32_t g_nv43_fp_tex_tint[12] = {
    NV43_FP_OP_TEX | NV43_FP_OUT_MASK | NV43_FP_SRC_TC0,
    NV43_FP_W_INPUT, NV43_FP_W_INPUT, NV43_FP_W_INPUT,
    NV43_FP_OP_MUL | NV43_FP_OUT_MASK | NV43_FP_OUT_HALF | NV43_FP_SRC_COL0,
    NV43_FP_W_TEMP0, NV43_FP_W_INPUT, NV43_FP_W_INPUT,
    NV43_FP_PROG_END, 0U, 0U, 0U,
};
_Static_assert(sizeof(g_nv43_fp_solid) <= NV43_3D_AT_FP_TEX - NV43_3D_AT_FP_SOLID,
               "fp_solid must fit before fp_tex_tint in the atlas pool");
_Static_assert(sizeof(g_nv43_fp_tex_tint) <= NV43_3D_AT_FP_BLUR - NV43_3D_AT_FP_TEX,
               "fp_tex_tint must fit before the Phase 6 blur slot");

/* Pass-through NV40 vertex program: one MOV per incoming vertex attribute:
 *   a0 -> o0 (HPOS), a1 -> o1 (COL0), a2 -> o7 (TEX0).  The last instruction
 * carries the VP "last instruction" bit (bit 0 of word 3). */
#define NV43_VP_MOV_W0        0x401F9C6CU
#define NV43_VP_MOV_W1(attr)  (0x0040000DU | ((uint32_t)(attr) << 8))
#define NV43_VP_MOV_W2        0x8106C083U
#define NV43_VP_MOV_W3(dst)   (0x6041FF80U | ((uint32_t)(dst) << 2))
#define NV43_VP_MOV_LAST      0x00000001U
#define NV43_3D_VP_OUT_HPOS   0U
#define NV43_3D_VP_OUT_COL0   1U
#define NV43_3D_VP_OUT_TEX0   7U

static const uint32_t g_nv43_vp_pass[12] = {
    NV43_VP_MOV_W0, NV43_VP_MOV_W1(0), NV43_VP_MOV_W2, NV43_VP_MOV_W3(NV43_3D_VP_OUT_HPOS),
    NV43_VP_MOV_W0, NV43_VP_MOV_W1(1), NV43_VP_MOV_W2, NV43_VP_MOV_W3(NV43_3D_VP_OUT_COL0),
    NV43_VP_MOV_W0, NV43_VP_MOV_W1(2), NV43_VP_MOV_W2,
    NV43_VP_MOV_W3(NV43_3D_VP_OUT_TEX0) | NV43_VP_MOV_LAST,
};

/* ------------------------------------------------------------------------- */
/* NV40_3D object registration + static 2D-in-3D state                        */
/* ------------------------------------------------------------------------- */
static int nv43_3d_init_object(void) {
    if (!g_nv43.pramin) return 0;
    uint32_t h = NV43_HANDLE_3D;
    uint32_t hash = (h ^ (h >> 9) ^ (h >> 18) ^ (h >> 27)) & 0x1FFU;
    /* Never stomp a 2D object's RAMHT slot. */
    if (pdv_mmio_read32(g_nv43.pramin + hash * 2U) != 0U) {
        klog_info("[NV43] 3D: RAMHT slot 0x%x busy (%08x)", hash,
                  pdv_mmio_read32(g_nv43.pramin + hash * 2U));
        return 0;
    }
    pdv_mmio_write32(g_nv43.pramin + hash * 2U, NV43_HANDLE_3D);
    pdv_mmio_write32(g_nv43.pramin + hash * 2U + 1U, 0x00100000U | NV43_3D_INST);
    nv43_instance_word(NV43_3D_INST, 0, NV43_3D_CLASS_WORD);
    nv43_instance_word(NV43_3D_INST, 1, 0U);
    nv43_instance_word(NV43_3D_INST, 2, NV43_DMA_VRAM_INST);
    nv43_instance_word(NV43_3D_INST, 3, NV43_DMA_VRAM_INST);
    nv43_instance_word(NV43_3D_INST, 4, 0U);
    nv43_instance_word(NV43_3D_INST, 5, 0U);
    klog_info("[NV43] 3D: NV40_3D object ready handle=%08x inst=0x%x class=%08x sub=%u",
              NV43_HANDLE_3D, NV43_3D_INST, NV43_3D_CLASS_WORD, NV43_SUB_3D);
    return 1;
}

/* Program a render target (Back RT during composition, off-screen surface
 * during the self-test).  Mirrors the public NV40 RT setup sequence. */
static int nv43_3d_emit_rt(uint32_t off, uint32_t w, uint32_t h,
                           uint32_t pitch, uint32_t format) {
    if (!w || !h || (off & 63U) || (pitch & 63U) || pitch < w * 4U) return 0;
    uint32_t rt_format = (format == PDV_DWM_FMT_ARGB8888
                              ? NV43_3D_RT_FMT_COLOR_A8R8G8B8
                              : NV43_3D_RT_FMT_COLOR_X8R8G8B8) |
                         NV43_3D_RT_FMT_TYPE_LINEAR | NV43_3D_RT_FMT_ZETA_Z24S8;
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_RT_UNK_1DA4, 1U), 0U,
            NV43_3D_P(NV43_3D_M_RT_HORIZ, 3U), w << 16, h << 16, rt_format,
            NV43_3D_P(NV43_3D_M_VIEWPORT_HORIZ, 2U), w << 16, h << 16,
            NV43_3D_P(NV43_3D_M_VIEWPORT_TX_ORIGIN, 4U), 0U, 0U,
            (w - 1U) << 16, (h - 1U) << 16,
            NV43_3D_P(NV43_3D_M_ZETA_PITCH, 1U), pitch,
            NV43_3D_P(NV43_3D_M_COLOR0_PITCH, 3U), pitch, off, off,
            NV43_3D_P(NV43_3D_M_RT_ENABLE, 1U), NV43_3D_RT_ENABLE_COLOR0,
            NV43_3D_P(NV43_3D_M_COORD_CONVENTIONS, 1U), h))
        return 0;
    g_nv43_3d.rt_w = w;
    g_nv43_3d.rt_h = h;
    g_nv43_3d.rt_pitch = pitch;
    g_nv43_3d.rt_off = off;
    return 1;
}

static int nv43_3d_bind_fp(uint32_t which) {
    if (g_nv43_3d.cur_fp == which) return 1;
    uint32_t prog = g_nv43_3d.atlas_off +
                    (which == NV43_3D_FP_TEX_P ? NV43_3D_AT_FP_TEX
                                               : NV43_3D_AT_FP_SOLID);
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_FP_ACTIVE_PROGRAM, 1U),
            prog | NV43_3D_FP_DMA0,
            NV43_3D_P(NV43_3D_M_FP_CONTROL, 1U), NV43_3D_FP_CONTROL_VAL,
            NV43_3D_P(NV43_3D_M_UNK_0B40, 1U), 0U))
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
            NV43_3D_P(NV43_3D_M_MRT_BLEND_ENABLE, 2U), on ? 0x0EU : 0U, 0xFFF0U))
        return 0;
    g_nv43_3d.cur_blend = (uint32_t)on;
    return 1;
}

/* Bind a linear NPOT A8R8G8B8 + LN + PITCH RECT texture on unit 0. */
static int nv43_3d_bind_tex(uint32_t off, uint32_t w, uint32_t h, uint32_t pitch,
                            uint32_t filter) {
    uint32_t npot = (w << 16) | h;
    if (g_nv43_3d.cur_tex_valid && g_nv43_3d.cur_tex_off == off &&
        g_nv43_3d.cur_tex_pitch == pitch && g_nv43_3d.cur_tex_npot == npot &&
        g_nv43_3d.cur_tex_filter == filter)
        return 1;
    uint32_t lw = (uint32_t)nv43_f32_msb32(w), lh = (uint32_t)nv43_f32_msb32(h);
    uint32_t fmt = NV43_3D_TEXFMT_FORMAT_A8R8G8B8 | NV43_3D_TEXFMT_LINEAR |
                   NV43_3D_TEXFMT_RECT | NV43_3D_TEXFMT_NO_BORDER |
                   NV43_3D_TEXFMT_DIMS_2D | NV43_3D_TEXFMT_DMA0 |
                   NV43_3D_TEXFMT_UNK15 | NV43_3D_TEXFMT_MIP_COUNT_1 |
                   (lw << 20) | (lh << 24);
    uint32_t swz = (pitch << 16) | NV43_3D_TEXSWZ_IDENTITY;
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_TEX_OFFSET0, 8U), off, fmt,
            NV43_3D_TEXWRAP_CLAMP_U, NV43_3D_TEXEN_ENABLE, swz, filter, npot, 0U,
            NV43_3D_P(NV43_3D_M_TEX_SIZE1_0, 1U), (1U << 20) | pitch,
            NV43_3D_P(NV43_3D_M_TEX_FILTER_OPT0, 1U), 0U,
            NV43_3D_P(NV43_3D_M_TEX_CACHE_CTL, 1U), 2U,
            NV43_3D_P(NV43_3D_M_TEX_CACHE_CTL, 1U), 1U))
        return 0;
    g_nv43_3d.cur_tex_valid = 1;
    g_nv43_3d.cur_tex_off = off;
    g_nv43_3d.cur_tex_pitch = pitch;
    g_nv43_3d.cur_tex_npot = npot;
    g_nv43_3d.cur_tex_filter = filter;
    return 1;
}

/* Upload the shaders + pass-through VP into the atlas pool and program the
 * complete 2D-in-3D state (depth/stencil/cull off, identity viewport). */
static int nv43_3d_emit_static(void) {
    if (!g_nv43_3d.atlas_off) return 0;
    if (!nv43_3d_vram_write(g_nv43_3d.atlas_off + NV43_3D_AT_FP_SOLID,
                            g_nv43_fp_solid,
                            (uint32_t)(sizeof(g_nv43_fp_solid) / 4U)) ||
        !nv43_3d_vram_write(g_nv43_3d.atlas_off + NV43_3D_AT_FP_TEX,
                            g_nv43_fp_tex_tint,
                            (uint32_t)(sizeof(g_nv43_fp_tex_tint) / 4U)))
        return 0;

    /* Select the NV40_3D object on subchannel 7 and bind every DMA slot to
     * the VRAM instance descriptor built by nv43_init_objects(). */
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(0x0000U, 1U), NV43_HANDLE_3D,
            NV43_3D_P(NV43_3D_M_DMA_NOTIFY, 3U), NV43_DMA_VRAM_INST,
            NV43_DMA_VRAM_INST, NV43_DMA_VRAM_INST,
            NV43_3D_P(NV43_3D_M_DMA_COLOR0, 3U), NV43_DMA_VRAM_INST,
            NV43_DMA_VRAM_INST, NV43_DMA_VRAM_INST))
        return 0;

    uint32_t f0 = nv43_f32_from_i32(0);
    uint32_t f1 = nv43_f32_from_i32(1);

    static const struct { uint16_t method; uint32_t value; } disables[] = {
        {NV43_3D_M_DEPTH_FUNC,         NV43_3D_FUNC_ALWAYS},
        {NV43_3D_M_DEPTH_WRITE_ENABLE, 0U},
        {NV43_3D_M_DEPTH_TEST_ENABLE,  0U},
        {NV43_3D_M_STENCIL_ENABLE0,    0U},
        {NV43_3D_M_STENCIL_MASK0,      0xFFU},
        {NV43_3D_M_STENCIL_ENABLE1,    0U},
        {NV43_3D_M_ALPHA_FUNC_ENABLE,  0U},
        {NV43_3D_M_ALPHA_FUNC_FUNC,    NV43_3D_FUNC_ALWAYS},
        {NV43_3D_M_ALPHA_FUNC_REF,     0xFFU},
        {NV43_3D_M_CULL_FACE,          NV43_3D_CULL_BACK},
        {NV43_3D_M_FRONT_FACE,         NV43_3D_FRONT_FACE_CCW},
        {NV43_3D_M_CULL_FACE_ENABLE,   0U},
        {NV43_3D_M_POLYGON_MODE_FRONT, NV43_3D_POLY_MODE_FILL},
        {NV43_3D_M_POLYGON_MODE_BACK,  NV43_3D_POLY_MODE_FILL},
        {NV43_3D_M_POLY_SMOOTH_EN,     0U},
        {NV43_3D_M_POLY_STIPPLE_EN,    0U},
        {NV43_3D_M_POLYGON_OFFSET_PT,  0U},
        {NV43_3D_M_POLYGON_OFFSET_PT + 4U, 0U},
        {NV43_3D_M_POLYGON_OFFSET_PT + 8U, 0U},
        {NV43_3D_M_SHADE_MODEL,        NV43_3D_SHADE_SMOOTH},
        {NV43_3D_M_DITHER_ENABLE,      0U},
        {NV43_3D_M_COLOR_LOGIC_OP_EN,  0U},
        {NV43_3D_M_NORMALIZE_ENABLE,   0U},
        {NV43_3D_M_LINE_SMOOTH_ENABLE, 0U},
        {NV43_3D_M_LINE_STIPPLE_EN,    0U},
        {NV43_3D_M_PRIM_RESTART_EN,    0U},
        {NV43_3D_M_VERTEX_TWO_SIDE_EN, 0U},
        {NV43_3D_M_VP_CLIP_PLANES_EN,  0U},
        {NV43_3D_M_DEPTH_CONTROL,      0U},
        {NV43_3D_M_COORD_CONVENTIONS,  0U},
        {NV43_3D_M_COLOR_MASK,         0x01010101U},
        {NV43_3D_M_MRT_COLOR_MASK,     0xFFF0U},
        {NV43_3D_M_MRT_BLEND_ENABLE,   0U},
        {NV43_3D_M_BLEND_FUNC_ENABLE,  0U},
        {NV43_3D_M_ENGINE,             NV43_3D_ENGINE_FP_VP},
        {NV43_3D_M_VTX_CACHE_INVALIDATE, 0U},
    };
    for (unsigned int i = 0; i < sizeof(disables) / sizeof(disables[0]); ++i)
        if (!NV43_3D_SUBMIT(NV43_3D_P(disables[i].method, 1U), disables[i].value))
            return 0;

    /* Identity viewport: clip space == screen pixels (ORIGIN_NORMAL). */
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
            NV43_3D_P(NV43_3D_M_VP_START_FROM_ID, 1U), 0U,
            NV43_3D_P(NV43_3D_M_VP_ATTRIB_EN, 2U), 0x00000007U,
            NV43_3D_VP_RESULT_COL0 | NV43_3D_VP_RESULT_TEX0))
        return 0;

    /* Three float4 vertex streams with a 48 byte interleaved stride. */
    if (!NV43_3D_SUBMIT(
            NV43_3D_P(NV43_3D_M_VTXFMT0, 3U), NV43_3D_VTXFMT_F32X4,
            NV43_3D_VTXFMT_F32X4, NV43_3D_VTXFMT_F32X4))
        return 0;

    /* Activate fp_solid so the cached program state matches the hardware. */
    g_nv43_3d.cur_fp = NV43_3D_FP_NONE;
    if (!nv43_3d_bind_fp(NV43_3D_FP_SOLID_P)) return 0;
    g_nv43_3d.cur_blend = 0;
    g_nv43_3d.cur_tex_valid = 0;
    g_nv43_3d.flags |= NV43_3D_F_STATIC;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Vertex slot + quad submission                                              */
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

/* Write the four triangle-strip vertices (pos, color, uv) into a VRAM slot.
 * All IEEE-754 patterns come from the pure integer helpers above. */
static int nv43_3d_upload_quad(uint32_t slot, int dx, int dy, int dw, int dh,
                               uint32_t argb, int sx, int sy, int sw, int sh) {
    volatile uint32_t* v =
        (volatile uint32_t*)g_kapi->mmio_map_wc(g_bar1 + slot, NV43_3D_AT_VERT_SZ);
    if (!v) return 0;
    uint32_t fz = nv43_f32_from_i32(0);
    uint32_t fw = nv43_f32_from_i32(1);
    uint32_t cr = nv43_f32_from_u8_norm((uint8_t)(argb >> 16));
    uint32_t cg = nv43_f32_from_u8_norm((uint8_t)(argb >> 8));
    uint32_t cb = nv43_f32_from_u8_norm((uint8_t)argb);
    uint32_t ca = nv43_f32_from_u8_norm((uint8_t)(argb >> 24));
    int px[4] = {dx, dx + dw, dx, dx + dw};
    int py[4] = {dy, dy, dy + dh, dy + dh};
    int ux[4] = {sx, sx + sw, sx, sx + sw};
    int uy[4] = {sy, sy, sy + sh, sy + sh};
    for (int i = 0; i < 4; ++i) {
        uint32_t b = (uint32_t)i * (NV43_3D_VERT_STRIDE / 4U);
        v[b + 0U] = nv43_f32_from_i32(px[i]);
        v[b + 1U] = nv43_f32_from_i32(py[i]);
        v[b + 2U] = fz;
        v[b + 3U] = fw;
        v[b + 4U] = cr;
        v[b + 5U] = cg;
        v[b + 6U] = cb;
        v[b + 7U] = ca;
        v[b + 8U] = nv43_f32_from_q16(ux[i] << 16);
        v[b + 9U] = nv43_f32_from_q16(uy[i] << 16);
        v[b + 10U] = fz;
        v[b + 11U] = fw;
    }
    __asm__ __volatile__("" ::: "memory");
    g_kapi->fb_flush();
    return 1;
}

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
    uint32_t slot = nv43_3d_vert_slot();
    if (slot == 0xFFFFFFFFU) return 0;
    if (!nv43_3d_upload_quad(slot, dx, dy, dw, dh, argb, sx, sy, sw, sh))
        return 0;
    if (!nv43_3d_bind_blend(blend)) return 0;
    if (!nv43_3d_bind_fp(textured ? NV43_3D_FP_TEX_P : NV43_3D_FP_SOLID_P))
        return 0;
    return NV43_3D_SUBMIT(
        NV43_3D_P(NV43_3D_M_VTXBUF0, 3U), slot, slot + 16U, slot + 32U,
        NV43_3D_P(NV43_3D_M_VERTEX_BEGIN_END, 1U), NV43_3D_BEGIN_END_TRI_STRIP,
        NV43_3D_P(NV43_3D_M_VB_VERTEX_BATCH, 1U), (3U << 24) | 0U,
        NV43_3D_P(NV43_3D_M_VERTEX_BEGIN_END, 1U), NV43_3D_BEGIN_END_STOP);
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
    if (!nv43_3d_bind_tex(off, tw, th, tpitch, filter)) return 0;
    return nv43_3d_emit_quad(1, dx, dy, dw, dh, sx, sy, sw, sh, tint, blend);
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

/* ------------------------------------------------------------------------- */
/* pdv_dwm_ops_t implementation                                               */
/* ------------------------------------------------------------------------- */
static uint32_t nv43_3d_get_caps(void) {
    if (g_nv43_3d.faulted || g_nv43.faulted || !g_nv43.engine_ready ||
        !g_nv43_3d.selftest_done || !g_nv43_3d.active)
        return 0U;
    uint32_t caps = PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_PAGEFLIP;
    /* Phase 6 hook: nv43_shaders.h raises blur_ready once the separable blur
     * and fp_crystal_glass programs pass their own off-screen check. */
    if (g_nv43_3d.blur_ready) caps |= PDV_GFX_CAP_DWM_BLUR;
    return caps;
}

static int nv43_3d_has_faulted(void) { return g_nv43_3d.faulted ? 1 : 0; }

static pdv_gpu_surf_t nv43_3d_surf_create(int w, int h, uint32_t format) {
    if (g_nv43_3d.faulted || !g_nv43_3d.layout_ready) return 0U;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return 0U;
    if (format != PDV_DWM_FMT_XRGB8888 && format != PDV_DWM_FMT_ARGB8888) return 0U;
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

static void nv43_3d_surf_destroy(pdv_gpu_surf_t s) {
    if (!s || s > NV43_3D_SURF_MAX) return;
    nv43_3d_surf_t* e = &g_nv43_3d.surf[s - 1U];
    if (!e->used) return;
    if (!g_nv43_3d.faulted && g_nv43_3d.draws_pending) (void)nv43_3d_wait_idle();
    if (g_nv43_3d.cur_tex_valid && g_nv43_3d.cur_tex_off == e->off)
        g_nv43_3d.cur_tex_valid = 0; /* the slot may be reallocated later */
    nv43_3d_heap_free(e->off);
    *e = (nv43_3d_surf_t){0};
}

/* CPU write-combining row copy + memory barrier (plan 7.4-4 step 1). */
static int nv43_3d_surf_upload_rect(pdv_gpu_surf_t s, int dx, int dy,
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
    volatile uint8_t* dst =
        (volatile uint8_t*)g_kapi->mmio_map_wc(g_bar1 + first, span);
    if (!dst) return 0;
    const uint8_t* s8 = (const uint8_t*)src_pixels;
    for (int row = 0; row < h; ++row) {
        const uint8_t* srow = s8 + (size_t)row * (size_t)src_pitch;
        volatile uint32_t* drow = (volatile uint32_t*)(dst + (size_t)row * e->pitch);
        for (int col = 0; col < w; ++col) {
            const uint8_t* p = srow + (size_t)col * 4U;
            drow[col] = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        }
    }
    __asm__ __volatile__("" ::: "memory");
    g_kapi->fb_flush();
    return 1;
}

static int nv43_3d_frame_begin(void) {
    if (!g_nv43_3d.active || g_nv43_3d.faulted || !g_nv43_3d.layout_ready) return 0;
    if (g_nv43_3d.frame_open) return 0; /* previous frame was never presented */
    if (!(g_nv43_3d.flags & NV43_3D_F_STATIC)) {
        if (!nv43_3d_emit_static()) return 0;
    }
    if (!nv43_3d_emit_rt(g_nv43_3d.back_off, g_nv43_3d.mode_w, g_nv43_3d.mode_h,
                         g_nv43_3d.mode_pitch, PDV_DWM_FMT_XRGB8888))
        return 0;
    g_nv43_3d.vert_slot = 0;
    g_nv43_3d.frame_open = 1;
    return 1;
}

static void nv43_3d_draw_quad_solid(int x, int y, int w, int h, uint32_t argb) {
    if (!g_nv43_3d.active || g_nv43_3d.faulted || !g_nv43_3d.frame_open) return;
    (void)nv43_3d_draw_solid_impl(x, y, w, h, argb);
}

static void nv43_3d_draw_quad_tex(pdv_gpu_surf_t src, int sx, int sy, int sw, int sh,
                                  int dx, int dy, int dw, int dh,
                                  uint32_t tint_argb, uint32_t flags) {
    if (!g_nv43_3d.active || g_nv43_3d.faulted || !g_nv43_3d.frame_open) return;
    if (!src || src > NV43_3D_SURF_MAX) return;
    nv43_3d_surf_t* e = &g_nv43_3d.surf[src - 1U];
    if (!e->used || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    uint32_t filter = (flags & PDV_DWM_FLAG_BILINEAR) ? NV43_3D_TEXFILTER_LINEAR
                                                      : NV43_3D_TEXFILTER_NEAREST;
    int blend = (flags & PDV_DWM_FLAG_ALPHA_BLEND) ? 1 : 0;
    (void)nv43_3d_draw_tex_impl(e->off, e->w, e->h, e->pitch, filter,
                                sx, sy, sw, sh, dx, dy, dw, dh, tint_argb, blend);
}

/* Phase 5 placeholder: tinted glass panel + 1px crystal highlight band.
 * Phase 6 replaces the body with Downsample -> Blur H -> Blur V ->
 * fp_crystal_glass using the blur ping-pong buffers and the FP30 blur/glass
 * programs (nv43_shaders.h), advertising PDV_GFX_CAP_DWM_BLUR. */
static void nv43_3d_draw_crystal_glass(int x, int y, int w, int h,
                                       int corner_radius, uint32_t tint_argb,
                                       uint8_t blur_radius, uint8_t highlight_alpha) {
    (void)corner_radius;
    (void)blur_radius;
    if (!g_nv43_3d.active || g_nv43_3d.faulted || !g_nv43_3d.frame_open) return;
    (void)nv43_3d_draw_solid_impl(x, y, w, h, tint_argb);
    if (highlight_alpha && w > 2 && h > 2)
        (void)nv43_3d_draw_solid_impl(x + 1, y + 1, w - 2, 2,
                                      ((uint32_t)highlight_alpha << 24) | 0x00FFFFFFU);
}

static int nv43_3d_frame_present(int wait_vblank) {
    if (!g_nv43_3d.active || g_nv43_3d.faulted || !g_nv43_3d.frame_open) return 0;
    if (!nv43_3d_wait_idle()) return 0;
    g_kapi->fb_flush();
    if (wait_vblank) nvidia_wait_vblank();
    /* Single 32-bit CRTC start write flips the scanout to the freshly
     * rendered Back RT (VBlank aligned, tear free). */
    nvidia_pcrtc_write(NV_CRTC_START_REG, g_nv43_3d.back_off);
    uint32_t presented = g_nv43_3d.back_off;
    g_nv43_3d.back_off = g_nv43_3d.front_off;
    g_nv43_3d.front_off = presented;
    g_nv43_3d.frame_open = 0;
    g_nv43_3d.vert_slot = 0;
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
static int nv43_3d_selftest(void) {
    if (!g_nv43_3d.layout_ready) return 0;
    pdv_gpu_surf_t rt = nv43_3d_surf_create(NV43_3D_SELF_SIZE, NV43_3D_SELF_SIZE,
                                            PDV_DWM_FMT_ARGB8888);
    pdv_gpu_surf_t tex = nv43_3d_surf_create(NV43_3D_SELF_TEX, NV43_3D_SELF_TEX,
                                             PDV_DWM_FMT_ARGB8888);
    if (!rt || !tex) {
        klog_info("[NV43] 3D DWM self-test FAIL: surface allocation");
        nv43_3d_fault("self-test surface allocation failed");
        if (rt) nv43_3d_surf_destroy(rt);
        if (tex) nv43_3d_surf_destroy(tex);
        return 0;
    }
    /* Seed the 16x16 source surface one row at a time (keeps the kernel
     * stack frame tiny). */
    int ok = 1;
    for (int y = 0; y < NV43_3D_SELF_TEX && ok; ++y) {
        uint32_t row[NV43_3D_SELF_TEX];
        for (int x = 0; x < NV43_3D_SELF_TEX; ++x)
            row[x] = nv43_3d_self_tex_pixel(x, y);
        ok = nv43_3d_surf_upload_rect(tex, 0, y, row, NV43_3D_SELF_TEX * 4,
                                      NV43_3D_SELF_TEX, 1);
    }
    nv43_3d_surf_t* rte = &g_nv43_3d.surf[rt - 1U];
    if (ok) ok = nv43_3d_emit_static();
    if (ok) ok = nv43_3d_emit_rt(rte->off, NV43_3D_SELF_SIZE, NV43_3D_SELF_SIZE,
                                 rte->pitch, PDV_DWM_FMT_ARGB8888);
    if (ok) {
        /* 1) solid fill of the whole 32x32 RT, 2) 16x16 textured quad. */
        ok = nv43_3d_draw_solid_impl(0, 0, NV43_3D_SELF_SIZE, NV43_3D_SELF_SIZE,
                                     NV43_3D_SELF_SOLID) &&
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
        nv43_3d_surf_destroy(rt);
        nv43_3d_surf_destroy(tex);
        return 0;
    }
    g_kapi->fb_flush();

    const volatile uint32_t* px = (const volatile uint32_t*)
        g_kapi->mmio_map_wc(g_bar1 + rte->off,
                            (size_t)rte->pitch * NV43_3D_SELF_SIZE);
    if (!px) {
        klog_info("[NV43] 3D DWM self-test FAIL: readback mapping");
        nv43_3d_fault("self-test readback mapping failed");
        nv43_3d_surf_destroy(rt);
        nv43_3d_surf_destroy(tex);
        return 0;
    }
    uint32_t stride = rte->pitch >> 2;
    for (int y = 0; y < NV43_3D_SELF_SIZE; ++y) {
        for (int x = 0; x < NV43_3D_SELF_SIZE; ++x) {
            uint32_t got = px[(uint32_t)y * stride + (uint32_t)x];
            uint32_t want = nv43_3d_self_expected(x, y);
            if (got != want) {
                klog_info("[NV43] 3D DWM self-test FAIL at (%d,%d): got %08x expected %08x",
                          x, y, got, want);
                nv43_3d_fault("3D self-test readback mismatch");
                nv43_3d_surf_destroy(rt);
                nv43_3d_surf_destroy(tex);
                return 0;
            }
        }
    }
    nv43_3d_surf_destroy(rt);
    nv43_3d_surf_destroy(tex);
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
    uint64_t blur_px = (uint64_t)(uint32_t)(w / 2) * (uint64_t)(uint32_t)(h / 2);
    uint32_t blur_bytes = (uint32_t)((blur_px * 4ULL + 63ULL) & ~63ULL);
    uint64_t back = fb_bytes;
    uint64_t blur_a = back + fb_bytes;
    uint64_t blur_b = blur_a + blur_bytes;
    uint64_t atlas = blur_b + blur_bytes;
    uint64_t heap = atlas + NV43_3D_ATLAS_BYTES;
    if (heap + 64ULL * 1024ULL > (uint64_t)limit) return 0;
    if (!nv43_range_is_linear(0U, (uint32_t)(heap + 64ULL * 1024ULL))) return 0;
    nv43_3d_layout_clear();
    g_nv43_3d.front_off = NV43_3D_FRONT_OFF;
    g_nv43_3d.back_off = (uint32_t)back;
    g_nv43_3d.blur_a_off = (uint32_t)blur_a;
    g_nv43_3d.blur_b_off = (uint32_t)blur_b;
    g_nv43_3d.blur_bytes = blur_bytes;
    g_nv43_3d.atlas_off = (uint32_t)atlas;
    g_nv43_3d.heap_start = (uint32_t)heap;
    g_nv43_3d.heap_end = limit;
    g_nv43_3d.mode_w = (uint32_t)w;
    g_nv43_3d.mode_h = (uint32_t)h;
    g_nv43_3d.mode_pitch = pitch;
    g_nv43_3d.rt_w = (uint32_t)w;
    g_nv43_3d.rt_h = (uint32_t)h;
    g_nv43_3d.rt_pitch = pitch;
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
    nv43_3d_layout_clear();
    g_nv43_3d.active = 0;
    if (!g_nv43.eligible || !surf) return;
    if (g_nv43_3d.faulted) {
        nv43_3d_status_text();
        return;
    }
    if (!g_nv43.engine_ready || !g_nv43.work_off || !g_nv43.scratch ||
        !g_nv43.ring || !g_nv43.user || !g_nv43.pramin)
        return;
    if (surf->bpp != 32 || surf->width < 64U || surf->height < 64U) return;
    if (surf->framebuffer_phys < g_bar1) return;
    /* The DWM Front FB is VRAM offset 0, which must also be the kernel's 2D
     * LFB so a runtime fault can simply restore the scanout to 0 and the
     * CPU/2D Neko Basic compositor stays visible. */
    if (surf->framebuffer_phys - g_bar1 != NV43_3D_FRONT_OFF) {
        klog_info("[NV43] 3D DWM off: LFB not at VRAM offset 0 (0x%x)",
                  (unsigned int)(surf->framebuffer_phys - g_bar1));
        return;
    }
    if (!nv43_3d_layout((int)surf->width, (int)surf->height, surf->pitch,
                        g_nv43.work_off)) {
        klog_info("[NV43] 3D DWM off: VRAM layout does not fit (work_off=0x%x)",
                  g_nv43.work_off);
        return;
    }
    if (!g_nv43_3d.obj_ready && !nv43_3d_init_object()) {
        nv43_3d_fault("NV40_3D object registration failed");
        return;
    }
    g_nv43_3d.obj_ready = 1;
    if (!g_nv43_3d.selftest_done) {
        if (!nv43_3d_selftest()) return;
        g_nv43_3d.selftest_done = 1;
        klog_info("[NV43] 3D DWM self-test PASS");
    }
    g_nv43_3d.active = 1;
    g_nv43_3d.frame_open = 0;
    g_nv43_3d.vert_slot = 0;
    nv43_3d_status_text();
    klog_info("[NV43] 3D DWM ready: front=0x%x back=0x%x blur=0x%x/0x%x atlas=0x%x heap=0x%x-0x%x %ux%u fmt=%08x",
              g_nv43_3d.front_off, g_nv43_3d.back_off, g_nv43_3d.blur_a_off,
              g_nv43_3d.blur_b_off, g_nv43_3d.atlas_off, g_nv43_3d.heap_start,
              g_nv43_3d.heap_end, g_nv43_3d.mode_w, g_nv43_3d.mode_h,
              nv43_3d_get_caps());
}
