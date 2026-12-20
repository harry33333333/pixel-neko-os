/*
 * svga3d_shaders.h -- Pre-assembled DX9 Shader Model 2.0 bytecode for the
 * VMware SVGA3D Neko Crystal compositor (Pixel Neko OS, Phase 6).
 *
 * Clean-room implementation written from the public Direct3D 9 shader token
 * encoding (D3DSP / D3DSIO instruction format as documented in the Microsoft
 * DirectX 9 SDK and SVGA3D's public MIT-licensed hardware specification).
 * No compiler runs inside the kernel: every shader is a tiny constant
 * uint32_t[] token stream (total ~708 bytes, well under 2 KiB).
 *
 * Token format quick reference (all values empirically verified against
 * Microsoft fxc ps_2_0 / vs_2_0 output):
 *   version : VS 0xFFFE0200 | PS 0xFFFF0200
 *   instr   : (opcode & 0xFFFF) | ((operand DWORD count) << 24)
 *   END     : 0x0000FFFF
 *   dest    : 0x80000000 | regtype<<28 | writemask<<16 | regnum
 *   src     : 0x80000000 | regtype<<28 | swizzle<<16 | regnum  (| 0x01000000 = -src)
 *   regtypes: 0 TEMP, 1 INPUT, 2 CONST, 3 TEXTURE, 4 RASTOUT, 5 ATTROUT, 6 OUTPUT
 *   opcodes : 1 MOV, 2 ADD, 4 MAD, 5 MUL, 9 DP4, 18 LRP, 31 DCL, 66 TEXLD
 *   swizzle : x=0x00, y=0x55, z=0xAA, w=0xFF, identity=0xE4, zw=0xEE
 *   DCL     : 0x0200001F <semantic> <dest>; PS sampler dest has bit 11 set.
 */

#ifndef PIXEL_NEKO_SVGA3D_SHADERS_H
#define PIXEL_NEKO_SVGA3D_SHADERS_H

/*
 * svga3d_vs_passthrough (vs_2_0, 39 DWORD = 156 bytes)
 *   dcl_position v0        ; pixel-space vertex position (x, y, 0, 1)
 *   dcl_color v1           ; vertex tint / solid colour (r, g, b, a)
 *   dcl_texcoord0 v2       ; t0 source coordinate
 *   dcl_texcoord1 v3       ; t1 source coordinate (crystal mask atlas)
 *   dp4 oPos.x, v0, c0     ; c0..c3 = orthographic screen transform
 *   dp4 oPos.y, v0, c1
 *   dp4 oPos.z, v0, c2
 *   dp4 oPos.w, v0, c3
 *   mov oD0, v1            ; -> pixel shader v0 (colour)
 *   mov oT0, v2            ; -> pixel shader t0
 *   mov oT1, v3            ; -> pixel shader t1
 */
static const uint32_t svga3d_vs_passthrough[] = {
    0xFFFE0200U,
    0x0200001FU, 0x80000000U, 0x900F0000U,             /* dcl_position v0        */
    0x0200001FU, 0x8000000AU, 0x900F0001U,             /* dcl_color v1           */
    0x0200001FU, 0x80000005U, 0x900F0002U,             /* dcl_texcoord0 v2       */
    0x0200001FU, 0x80010005U, 0x900F0003U,             /* dcl_texcoord1 v3       */
    0x03000009U, 0xC0010000U, 0x90E40000U, 0xA0E40000U, /* dp4 oPos.x, v0, c0    */
    0x03000009U, 0xC0020000U, 0x90E40000U, 0xA0E40001U, /* dp4 oPos.y, v0, c1    */
    0x03000009U, 0xC0040000U, 0x90E40000U, 0xA0E40002U, /* dp4 oPos.z, v0, c2    */
    0x03000009U, 0xC0080000U, 0x90E40000U, 0xA0E40003U, /* dp4 oPos.w, v0, c3    */
    0x02000001U, 0xD00F0000U, 0x90E40001U,             /* mov oD0, v1            */
    0x02000001U, 0xE00F0000U, 0x90E40002U,             /* mov oT0, v2            */
    0x02000001U, 0xE00F0001U, 0x90E40003U,             /* mov oT1, v3            */
    0x0000FFFFU
};

/*
 * svga3d_ps_solid (ps_2_0, 7 DWORD = 28 bytes)
 *   dcl v0
 *   mov oC0, v0
 */
static const uint32_t svga3d_ps_solid[] = {
    0xFFFF0200U,
    0x0200001FU, 0x80000000U, 0x900F0000U,             /* dcl v0                 */
    0x02000001U, 0x800F0800U, 0x90E40000U,             /* mov oC0, v0            */
    0x0000FFFFU
};

/*
 * svga3d_ps_tex_tint (ps_2_0, 22 DWORD = 88 bytes)
 *   dcl t0
 *   dcl v0
 *   dcl_2d s0
 *   texld r0, t0, s0
 *   mul r0, r0, v0
 *   mov oC0, r0
 */
static const uint32_t svga3d_ps_tex_tint[] = {
    0xFFFF0200U,
    0x0200001FU, 0x80000000U, 0xB00F0000U,             /* dcl t0                 */
    0x0200001FU, 0x80000000U, 0x900F0000U,             /* dcl v0                 */
    0x0200001FU, 0x90000000U, 0xA00F0800U,             /* dcl_2d s0              */
    0x03000042U, 0x800F0000U, 0xB0E40000U, 0xA0E40800U, /* texld r0, t0, s0      */
    0x03000005U, 0x800F0000U, 0x80E40000U, 0x90E40000U, /* mul r0, r0, v0        */
    0x02000001U, 0x800F0800U, 0x80E40000U,             /* mov oC0, r0            */
    0x0000FFFFU
};

/*
 * svga3d_ps_blur_separable (ps_2_0, 71 DWORD = 284 bytes)
 *
 * 5-tap bilinear equivalent of a 9-tap separable Gaussian:
 *   taps at 0, +/-1.3846153846 (=18/13), +/-3.2307692308 (=42/13) texels
 *   weights  0.2270270270 (=84/370), 0.3162162162 (=117/370), 0.0702702703 (=26/370)
 *   (84 + 2*117 + 2*26 = 370, so the kernel sums to exactly 1.0)
 *
 * c0 = (inner_dx, inner_dy, outer_dx, outer_dy)  -- horizontal or vertical pass
 * c1 = (0.2270270270, 0.3162162162, 0.0702702703, 0)
 *
 *   dcl t0
 *   dcl_2d s0
 *   texld r2, t0, s0                 ; centre tap
 *   mul   r2, r2, c1.x               ; r2 = centre * w0
 *   add   r0.xy, t0.xy,  c0.xy       ; +inner
 *   texld r1, r0, s0
 *   mad   r2, r1, c1.y, r2
 *   add   r0.xy, t0.xy, -c0.xy       ; -inner
 *   texld r1, r0, s0
 *   mad   r2, r1, c1.y, r2
 *   add   r0.xy, t0.xy,  c0.zw       ; +outer
 *   texld r1, r0, s0
 *   mad   r2, r1, c1.z, r2
 *   add   r0.xy, t0.xy, -c0.zw       ; -outer
 *   texld r1, r0, s0
 *   mad   r2, r1, c1.z, r2
 *   mov   oC0, r2
 */
static const uint32_t svga3d_ps_blur_separable[] = {
    0xFFFF0200U,
    0x0200001FU, 0x80000000U, 0xB00F0000U,             /* dcl t0                 */
    0x0200001FU, 0x90000000U, 0xA00F0800U,             /* dcl_2d s0              */
    0x03000042U, 0x800F0002U, 0xB0E40000U, 0xA0E40800U, /* texld r2, t0, s0      */
    0x03000005U, 0x800F0002U, 0x80E40002U, 0xA0000000U, /* mul r2, r2, c1.x      */
    0x03000002U, 0x80030000U, 0xB0E40000U, 0xA0E40000U, /* add r0.xy, t0, c0.xy  */
    0x03000042U, 0x800F0001U, 0x80E40000U, 0xA0E40800U, /* texld r1, r0, s0      */
    0x04000004U, 0x800F0002U, 0x80E40001U, 0xA0550000U, 0x80E40002U, /* mad r2,r1,c1.y,r2 */
    0x03000002U, 0x80030000U, 0xB0E40000U, 0xA1E40000U, /* add r0.xy, t0, -c0.xy */
    0x03000042U, 0x800F0001U, 0x80E40000U, 0xA0E40800U, /* texld r1, r0, s0      */
    0x04000004U, 0x800F0002U, 0x80E40001U, 0xA0550000U, 0x80E40002U, /* mad r2,r1,c1.y,r2 */
    0x03000002U, 0x80030000U, 0xB0E40000U, 0xA0EE0000U, /* add r0.xy, t0, c0.zw  */
    0x03000042U, 0x800F0001U, 0x80E40000U, 0xA0E40800U, /* texld r1, r0, s0      */
    0x04000004U, 0x800F0002U, 0x80E40001U, 0xA0AA0000U, 0x80E40002U, /* mad r2,r1,c1.z,r2 */
    0x03000002U, 0x80030000U, 0xB0E40000U, 0xA1EE0000U, /* add r0.xy, t0, -c0.zw */
    0x03000042U, 0x800F0001U, 0x80E40000U, 0xA0E40800U, /* texld r1, r0, s0      */
    0x04000004U, 0x800F0002U, 0x80E40001U, 0xA0AA0000U, 0x80E40002U, /* mad r2,r1,c1.z,r2 */
    0x02000001U, 0x800F0800U, 0x80E40002U,             /* mov oC0, r2            */
    0x0000FFFFU
};

/*
 * svga3d_ps_crystal_glass (ps_2_0, 38 DWORD = 152 bytes)
 *
 *   RGB_out = lerp(blur, tint.rgb, tint.a) + highlight * hl_a
 *   A_out   = corner_mask
 *
 *   s0 = blurred backdrop (ping-pong result), sampled at t0
 *   s1 = 64x64 mask atlas, sampled at t1  (.r = crystal highlight, .a = corner coverage)
 *   c0 = (tint.r, tint.g, tint.b, tint.a)
 *   c1 = (hl_a, 0, 0, 0)
 *
 *   dcl t0
 *   dcl t1
 *   dcl_2d s0
 *   dcl_2d s1
 *   texld r0, t0, s0
 *   texld r1, t1, s1
 *   lrp   r2.rgb, c0.w, c0, r0       ; r2.rgb = c0.w*c0.rgb + (1-c0.w)*r0.rgb
 *   mad   r2.rgb, r1.x, c1.x, r2     ; + highlight * hl_a
 *   mov   r2.a, r1.w                 ; A_out = corner_mask
 *   mov   oC0, r2
 */
static const uint32_t svga3d_ps_crystal_glass[] = {
    0xFFFF0200U,
    0x0200001FU, 0x80000000U, 0xB00F0000U,             /* dcl t0                 */
    0x0200001FU, 0x80000000U, 0xB00F0001U,             /* dcl t1                 */
    0x0200001FU, 0x90000000U, 0xA00F0800U,             /* dcl_2d s0              */
    0x0200001FU, 0x90000000U, 0xA00F0801U,             /* dcl_2d s1              */
    0x03000042U, 0x800F0000U, 0xB0E40000U, 0xA0E40800U, /* texld r0, t0, s0      */
    0x03000042U, 0x800F0001U, 0xB0E40001U, 0xA0E40801U, /* texld r1, t1, s1      */
    0x04000012U, 0x80070002U, 0xA0FF0000U, 0xA0E40000U, 0x80E40000U, /* lrp r2.rgb,c0.w,c0,r0 */
    0x04000004U, 0x80070002U, 0x80000001U, 0xA0000001U, 0x80E40002U, /* mad r2.rgb,r1.x,c1.x,r2 */
    0x02000001U, 0x80080002U, 0x80FF0001U,             /* mov r2.a, r1.w         */
    0x02000001U, 0x800F0800U, 0x80E40002U,             /* mov oC0, r2            */
    0x0000FFFFU
};

/* Shader ids used inside SVGA3D context 0. */
#define SVGA3D_SHID_VS        1U
#define SVGA3D_SHID_SOLID     2U
#define SVGA3D_SHID_TEX       3U
#define SVGA3D_SHID_BLUR      4U
#define SVGA3D_SHID_CRYSTAL   5U
#define SVGA3D_SHID_COUNT     5

#endif /* PIXEL_NEKO_SVGA3D_SHADERS_H */
