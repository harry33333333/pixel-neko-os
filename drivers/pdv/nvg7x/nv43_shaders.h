/* NV43 (GeForce 6600LE) NV40 FP30 pre-assembled fragment program microcode.
 *
 * Clean-room MIT implementation written solely from public hardware
 * documentation (Envytools NV30/NV40 fragment program instruction layout and
 * the public NV40 3D class method map).  No GPL/LGPL source was used and there
 * is no shader compiler in the kernel: the four programs below are static
 * 128-bit-instruction arrays that are uploaded verbatim into the Shader & UI
 * Atlas VRAM pool by nv43_3d.inc.
 *
 * Ring 0 rule: no floating-point type, literal or operation anywhere.  The blur
 * kernel weights are IEEE-754 single precision bit patterns produced by integer
 * arithmetic (nv43_f32_from_scaled(q30, -30, 0)) and verified bit-exact by the
 * host unit test in scripts/test_nv43.c.
 *
 * Program list (Neko_Crystal_plan.md 7.4):
 *   nv43_fp_solid           MOVR_END r0, f[COL0]
 *   nv43_fp_tex_tint        TEX r0, f[TEX0], tex0 + MULR_END r0, r0, f[COL0]
 *   nv43_fp_blur_separable  5 bilinear taps == 9-tap separable gaussian; the
 *                           H/V step offsets arrive through the vertex
 *                           attributes f[TEX1..TEX4], so one single microcode
 *                           serves both passes without rewriting VRAM.
 *   nv43_fp_crystal_glass   RGB = lerp(blur, tint_rgb, tint_a) + hl * hl_a
 *                           A   = corner mask (tex1 = 64x64 atlas) */

#ifndef NV43_SHADERS_H
#define NV43_SHADERS_H

/* ------------------------------------------------------------------------- */
/* NV40 FP30 instruction word encoding (4 dwords = 128 bit per instruction)   */
/* ------------------------------------------------------------------------- */
/*   w0     = opcode<<24 | outmask<<9 | out_reg<<1 | OUT_REG_HALF(bit7)
 *            | input_src<<13 | tex_unit<<17 | saturate(bit31) | END(bit0)
 *   w1     = source 0 + condition mask:
 *            type(bits 0-1) | index<<2 | swizzle<<9 | negate(bit17)
 *            | exec_if_lt/eq/gr(bits 18-20) | cond_swizzle(bits 21-28)
 *   w2/w3  = source 1/2:
 *            type(bits 0-1) | index<<2 | swizzle<<9 | negate(bit17)
 *   Source types: 0 temp, 1 fragment input, 2 inline constant.
 *   A constant referenced by an instruction is stored as 4 extra dwords
 *   directly after the 4 dwords of that instruction.
 *
 * On little-endian hosts (x86 / x86-64), NV40 FP30 instruction words and
 * inline float32 constants are stored directly in native 32-bit word order
 * (Mesa nv30_fragprog.c writes fp->insn verbatim under !UTIL_ARCH_BIG_ENDIAN,
 * and nv30_transfer.c emits unswapped words such as 0x17009e00 / 0x1c9dc801).
 * Only big-endian hosts swap the two 16-bit half-words.  Previously applying
 * the half-word swap unconditionally on x86-64 corrupted every FP30 opcode,
 * END bit, write mask, COND_TR mask and blur constant, leaving Stage 1
 * readback at 0x00000000 on real 6600LE silicon with zero PFIFO/PGRAPH faults. */
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && \
    __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define NV40_FP_WORD(w) ((((uint32_t)(w)) >> 16) | (((uint32_t)(w)) << 16))
#else
#define NV40_FP_WORD(w) ((uint32_t)(w))
#endif

#define NV40_FP_END_BIT          0x00000001U

#define NV40_FP_OP_MOV           0x01U
#define NV40_FP_OP_MUL           0x02U
#define NV40_FP_OP_ADD           0x03U
#define NV40_FP_OP_MAD           0x04U
#define NV40_FP_OP_TEX           0x17U
#define NV40_FP_OP(op)           (((uint32_t)(op)) << 24)

#define NV40_FP_OUT_X            (1U << 9)
#define NV40_FP_OUT_Y            (1U << 10)
#define NV40_FP_OUT_Z            (1U << 11)
#define NV40_FP_OUT_W            (1U << 12)
#define NV40_FP_OUTMASK_ALL      (0xFU << 9)
#define NV40_FP_OUT_REG(r)       (((uint32_t)(r)) << 1)
#define NV40_FP_OUT_REG_HALF     0x00000080U /* result.color / half register */
#define NV40_FP_SATURATE         0x80000000U

#define NV40_FP_INPUT_COL0       0x1U  /* fragment primary color   */
#define NV40_FP_INPUT_COL1       0x2U  /* fragment secondary color */
#define NV40_FP_INPUT_TC(n)      (0x4U + (uint32_t)(n))
#define NV40_FP_INPUT(src)       (((uint32_t)(src)) << 13)
#define NV40_FP_TEX_UNIT(u)      (((uint32_t)(u)) << 17)

#define NV40_FP_SRC_TEMP(i)      (((uint32_t)(i)) << 2)
#define NV40_FP_SRC_INPUT        1U
#define NV40_FP_SRC_CONST        2U
#define NV40_FP_SWZ(x, y, z, w)  (((uint32_t)(x) << 9) | ((uint32_t)(y) << 11) | \
                                  ((uint32_t)(z) << 13) | ((uint32_t)(w) << 15))
#define NV40_FP_SWZ_ID           NV40_FP_SWZ(0, 1, 2, 3) /* 0x0001C800 */
#define NV40_FP_SWZ_XXXX         NV40_FP_SWZ(0, 0, 0, 0)
#define NV40_FP_SWZ_WWWW         NV40_FP_SWZ(3, 3, 3, 3)
#define NV40_FP_NEGATE           0x00020000U
/* Unconditional execution mask in SRC0 (w1): exec_if_lt|eq|gr (7 << 18) with
 * identity condition swizzle (.xyzw = 0xE4 << 21).  Leaving bits 18..20 zero
 * encodes COND=FL (never execute) on real NV40/NV43 silicon. */
#define NV40_FP_COND_TR          ((7U << 18) | (0xE4U << 21)) /* 0x1C9C0000U */

/* One unconditional 4-dword instruction in target host word order. */
#define NV40_FP_I4(w0, w1, w2, w3) \
    NV40_FP_WORD(w0), NV40_FP_WORD((w1) | NV40_FP_COND_TR), \
    NV40_FP_WORD(w2), NV40_FP_WORD(w3)
#define NV40_FP_NONE_SRC         (NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID) /* 0x0001C800U */
/* Inline 4-dword constant block (scalar broadcast: r = g = b = a). */
#define NV40_FP_CONST4(bits) \
    NV40_FP_WORD(bits), NV40_FP_WORD(bits), NV40_FP_WORD(bits), NV40_FP_WORD(bits)
/* Trailing NOP + END instruction (matching Mesa nvfx_fragprog.c) so the
 * hardware prefetcher always encounters a valid END terminator after the final
 * instruction or inline constant block. */
#define NV40_FP_TRAILER_END \
    NV40_FP_WORD(NV40_FP_END_BIT), 0U, 0U, 0U

/* 5 bilinear taps equivalent to the 9-tap separable gaussian kernel:
 *   w0 + 2*w1 + 2*w2 == 0.2270270270 + 2*0.3162162162 + 2*0.0702702703 == 1.0
 * Offsets in half-resolution pixels: +/-1.3846153846 (w1), +/-3.2307692308 (w2). */
#define NV43_BLUR_W0_F32         0x3E6879C6U /* 0.2270270270 (q30 243768414) */
#define NV43_BLUR_W1_F32         0x3EA1E718U /* 0.3162162162 (q30 339534577) */
#define NV43_BLUR_W2_F32         0x3D8FE9DCU /* 0.0702702703 (q30  75452128) */
/* Q16.16 texture coordinate offsets (in half-resolution pixels). */
#define NV43_BLUR_OFF1_Q16       90742       /*  1.3846153846 */
#define NV43_BLUR_OFF2_Q16       211732      /*  3.2307692308 */
#define NV43_BLUR_REF_RADIUS     6           /* offsets are canonical at radius 6 */

/* Per-program FP_CONTROL value: bits 31:24 hold the number of temporaries
 * (minimum 2, matching the reference NV40 encoding). */
#define NV43_FP_CTRL_SOLID       (2U << 24)
#define NV43_FP_CTRL_TEX         (2U << 24)
#define NV43_FP_CTRL_BLUR        (2U << 24) /* r0 accumulator, r1 sample */
#define NV43_FP_CTRL_GLASS       (4U << 24) /* r0..r3 */

/* ------------------------------------------------------------------------- */
/* 1) fp_solid: MOVR_END r0, f[COL0]                                          */
/* ------------------------------------------------------------------------- */
static const uint32_t nv43_fp_solid[8] = {
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MOV) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG_HALF | NV40_FP_INPUT(NV40_FP_INPUT_COL0) |
                   NV40_FP_END_BIT,
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    NV40_FP_TRAILER_END,
};

/* ------------------------------------------------------------------------- */
/* 2) fp_tex_tint: TEX r0, f[TEX0], tex0 ; MULR_END r0, r0, f[COL0]           */
/* ------------------------------------------------------------------------- */
static const uint32_t nv43_fp_tex_tint[12] = {
    /* TEX r0, f[TEX0] from texture unit 0 (RECT / LN / PITCH). */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_TEX) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_INPUT(NV40_FP_INPUT_TC(0)) | NV40_FP_TEX_UNIT(0U),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MULR_END result.color = texel * fragment.color. */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MUL) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG_HALF | NV40_FP_INPUT(NV40_FP_INPUT_COL0) |
                   NV40_FP_END_BIT,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID, NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID,
               NV40_FP_NONE_SRC),
    NV40_FP_TRAILER_END,
};

/* ------------------------------------------------------------------------- */
/* 3) fp_blur_separable: 5-tap bilinear == 9-tap separable gaussian           */
/* ------------------------------------------------------------------------- */
/* r0 = w0*T(TC0) + w1*(T(TC1) + T(TC2)) + w2*(T(TC3) + T(TC4))
 * TC0 is the center coordinate, TC1/TC2 are the +/-1.3846 offsets and
 * TC3/TC4 the +/-3.2308 offsets along either the horizontal or the vertical
 * axis (the vertex program supplies them), so the same microcode runs both
 * blur passes and the VRAM program never has to be rewritten between them. */
static const uint32_t nv43_fp_blur_separable[64] = {
    /* TEX r0, f[TEX0] : center tap */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_TEX) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_INPUT(NV40_FP_INPUT_TC(0)) | NV40_FP_TEX_UNIT(0U),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MUL r0, r0, c0(w0) */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MUL) | NV40_FP_OUTMASK_ALL,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID,
               NV40_FP_SRC_CONST | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC),
    NV40_FP_CONST4(NV43_BLUR_W0_F32),
    /* TEX r1, f[TEX1] : +1.3846 tap */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_TEX) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG(1) |
                   NV40_FP_INPUT(NV40_FP_INPUT_TC(1)) | NV40_FP_TEX_UNIT(0U),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MAD r0, r1, c1(w1), r0 */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MAD) | NV40_FP_OUTMASK_ALL,
               NV40_FP_SRC_TEMP(1) | NV40_FP_SWZ_ID,
               NV40_FP_SRC_CONST | NV40_FP_SWZ_ID,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID),
    NV40_FP_CONST4(NV43_BLUR_W1_F32),
    /* TEX r1, f[TEX2] : -1.3846 tap */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_TEX) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG(1) |
                   NV40_FP_INPUT(NV40_FP_INPUT_TC(2)) | NV40_FP_TEX_UNIT(0U),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MAD r0, r1, c1(w1), r0 */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MAD) | NV40_FP_OUTMASK_ALL,
               NV40_FP_SRC_TEMP(1) | NV40_FP_SWZ_ID,
               NV40_FP_SRC_CONST | NV40_FP_SWZ_ID,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID),
    NV40_FP_CONST4(NV43_BLUR_W1_F32),
    /* TEX r1, f[TEX3] : +3.2308 tap */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_TEX) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG(1) |
                   NV40_FP_INPUT(NV40_FP_INPUT_TC(3)) | NV40_FP_TEX_UNIT(0U),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MAD r0, r1, c2(w2), r0 */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MAD) | NV40_FP_OUTMASK_ALL,
               NV40_FP_SRC_TEMP(1) | NV40_FP_SWZ_ID,
               NV40_FP_SRC_CONST | NV40_FP_SWZ_ID,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID),
    NV40_FP_CONST4(NV43_BLUR_W2_F32),
    /* TEX r1, f[TEX4] : -3.2308 tap */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_TEX) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG(1) |
                   NV40_FP_INPUT(NV40_FP_INPUT_TC(4)) | NV40_FP_TEX_UNIT(0U),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MADR_END result.color = r1*c2(w2) + r0 */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MAD) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG_HALF | NV40_FP_END_BIT,
               NV40_FP_SRC_TEMP(1) | NV40_FP_SWZ_ID,
               NV40_FP_SRC_CONST | NV40_FP_SWZ_ID,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID),
    NV40_FP_CONST4(NV43_BLUR_W2_F32),
    NV40_FP_TRAILER_END,
};

/* ------------------------------------------------------------------------- */
/* 4) fp_crystal_glass (plan 7.4-3):                                          */
/*      RGB_out = lerp(blur, tint_rgb, tint_a) + highlight * hl_a             */
/*      A_out   = corner_mask                                                 */
/*    tex0 = blurred background, tex1 = 64x64 atlas (r = highlight, a = mask) */
/*    f[COL0] = tint (rgb + tint_a), f[COL1] = hl_a                           */
/* ------------------------------------------------------------------------- */
static const uint32_t nv43_fp_crystal_glass[40] = {
    /* TEX r0, f[TEX0], tex0 : blurred background */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_TEX) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_INPUT(NV40_FP_INPUT_TC(0)) | NV40_FP_TEX_UNIT(0U),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* TEX r1, f[TEX1], tex1 : crystal atlas (r = highlight, a = corner mask) */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_TEX) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG(1) |
                   NV40_FP_INPUT(NV40_FP_INPUT_TC(1)) | NV40_FP_TEX_UNIT(1U),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MOV r2, f[COL0].wwww : tint_a broadcast */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MOV) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG(2) |
                   NV40_FP_INPUT(NV40_FP_INPUT_COL0),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_WWWW, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* ADD r3, f[COL0], -r0 : tint - blur */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_ADD) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG(3) |
                   NV40_FP_INPUT(NV40_FP_INPUT_COL0),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_ID,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID | NV40_FP_NEGATE,
               NV40_FP_NONE_SRC),
    /* MAD r0, r3, r2, r0 : lerp(blur, tint, tint_a) */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MAD) | NV40_FP_OUTMASK_ALL,
               NV40_FP_SRC_TEMP(3) | NV40_FP_SWZ_ID,
               NV40_FP_SRC_TEMP(2) | NV40_FP_SWZ_ID,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID),
    /* MOV r2, f[COL1].xxxx : hl_a broadcast */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MOV) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG(2) |
                   NV40_FP_INPUT(NV40_FP_INPUT_COL1),
               NV40_FP_SRC_INPUT | NV40_FP_SWZ_XXXX, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MAD r0, r1.xxxx, r2, r0 : += highlight * hl_a */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MAD) | NV40_FP_OUTMASK_ALL,
               NV40_FP_SRC_TEMP(1) | NV40_FP_SWZ_XXXX,
               NV40_FP_SRC_TEMP(2) | NV40_FP_SWZ_ID,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID),
    /* MOV r0.w, r1.wwww : A_out = corner_mask */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MOV) | NV40_FP_OUT_W,
               NV40_FP_SRC_TEMP(1) | NV40_FP_SWZ_WWWW, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    /* MOVR_END_SAT result.color = saturate(r0) */
    NV40_FP_I4(NV40_FP_OP(NV40_FP_OP_MOV) | NV40_FP_OUTMASK_ALL |
                   NV40_FP_OUT_REG_HALF | NV40_FP_SATURATE | NV40_FP_END_BIT,
               NV40_FP_SRC_TEMP(0) | NV40_FP_SWZ_ID, NV40_FP_NONE_SRC,
               NV40_FP_NONE_SRC),
    NV40_FP_TRAILER_END,
};

/* Word counts in dwords (all multiples of 4). */
#define NV43_FP_SOLID_DWORDS   (sizeof(nv43_fp_solid) / sizeof(uint32_t))
#define NV43_FP_TEX_DWORDS     (sizeof(nv43_fp_tex_tint) / sizeof(uint32_t))
#define NV43_FP_BLUR_DWORDS    (sizeof(nv43_fp_blur_separable) / sizeof(uint32_t))
#define NV43_FP_GLASS_DWORDS   (sizeof(nv43_fp_crystal_glass) / sizeof(uint32_t))

#endif /* NV43_SHADERS_H */
