#ifndef _PXE_GFX_H
#define _PXE_GFX_H

#include "abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Classic Pixel Neko 256-color palette -> 0x00RRGGBB lookup */
uint32_t pxe_palette_to_rgb32(uint8_t color_idx);

/* Pixel & primitive drawing on pxe_win_surface_t (supports both PAL8 and RGB32) */
void pxe_put_pixel(const pxe_win_surface_t* surf, int x, int y, uint32_t color);
void pxe_put_rgb32(const pxe_win_surface_t* surf, int x, int y, uint32_t rgb32);
void pxe_fill_rect(const pxe_win_surface_t* surf, int x, int y, int w, int h, uint32_t color);
void pxe_draw_rect(const pxe_win_surface_t* surf, int x, int y, int w, int h, uint32_t color);
void pxe_draw_hline(const pxe_win_surface_t* surf, int x, int y, int w, uint32_t color);
void pxe_draw_vline(const pxe_win_surface_t* surf, int x, int y, int h, uint32_t color);

/* Classic 8x16 and 5x7 Pixel Neko bitmap font rendering (with UTF-8 / CJK support) */
void pxe_draw_char(const pxe_win_surface_t* surf, int x, int y, char c, uint32_t fg);
void pxe_draw_codepoint(const pxe_win_surface_t* surf, int x, int y, uint32_t cp, uint32_t fg);
void pxe_draw_text(const pxe_win_surface_t* surf, int x, int y, const char* text, uint32_t fg);
void pxe_draw_text_small(const pxe_win_surface_t* surf, int x, int y, const char* text, uint32_t fg);
int  pxe_text_width(const char* text);
int  pxe_text_width_small(const char* text);

/* TrueType ClearType smooth font rendering (Phase 1, FreeType 2 FTL) */
#define PXE_FONT_FLAG_NONE       0u
#define PXE_FONT_FLAG_BOLD       (1u << 0)
#define PXE_FONT_FLAG_MONO       (1u << 1)
#define PXE_FONT_FLAG_CLEARTYPE  (1u << 2)
#define PXE_FONT_FLAG_GLOW       (1u << 3)
#define PXE_FONT_FLAG_GRAYSCALE  (1u << 4)
#define PXE_FONT_FLAG_BGR        (1u << 5)

int  pxe_ttf_available(void);
void pxe_draw_text_ttf(const pxe_win_surface_t* surf, int x, int y,
                       const char* text, uint32_t rgb32_fg,
                       int size_px, uint32_t flags);
int  pxe_text_width_ttf(const char* text, int size_px, uint32_t flags);

/* Classic Mac Platinum / Win9x 3D UI Widgets.
 * When pxe_ui_theme_active() != PXE_THEME_TIER_CLASSIC and the surface is a
 * truecolour RGB32 canvas, these render the modern Neko look (4px rounded
 * soft buttons with ClearType labels, flat 1px light-grey borders and rounded
 * scrollbars).  Classic theme and PAL8 (8bpp) canvases keep the original
 * Platinum appearance unchanged. */
void pxe_draw_bevel_box(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                        int sunken, uint32_t fill_col);
void pxe_draw_button(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                     const char* label, int pressed, int enabled);
void pxe_draw_scrollbar(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                        int offset, int visible_rows, int total_rows);

/* Optional widget states for the *_ex variants (Neko modern look). */
#define PXE_BTN_STATE_NORMAL   0u
#define PXE_BTN_STATE_HOVER    (1u << 0) /* highlight / hover fill */
#define PXE_BTN_STATE_PRESSED  (1u << 1) /* pressed fill */

/* Extended modern-aware widget entry points (classic fallback included). */
void pxe_draw_button_ex(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                        const char* label, uint32_t state, int enabled);
void pxe_draw_scrollbar_ex(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                           int offset, int visible_rows, int total_rows,
                           int thumb_pressed);

/* Lightweight WM theme tier probe (PXE_THEME_TIER_* in <pxe/abi.h>).
 * The value comes from pxe_basic_sysinfo_t.ui_theme_active and is cached so
 * widget drawing does not issue a syscall per control; it is refreshed at
 * most every ~100 ms so a theme switch made in the control panel is picked
 * up by already running applications.  pxe_ui_theme_invalidate() forces an
 * immediate refresh on the next call (e.g. on window activation). */
uint32_t pxe_ui_theme_active(void);
void     pxe_ui_theme_invalidate(void);

/* Theme-synchronized surface colors and modern controls (Neko Basic / Crystal). */
int      pxe_ui_is_modern(const pxe_win_surface_t* surf);
int      pxe_ui_is_crystal(const pxe_win_surface_t* surf);
uint32_t pxe_ui_window_bg(const pxe_win_surface_t* surf);
uint32_t pxe_ui_panel_bg(const pxe_win_surface_t* surf);
uint32_t pxe_ui_border_col(const pxe_win_surface_t* surf);
uint32_t pxe_ui_accent_col(const pxe_win_surface_t* surf);
void     pxe_draw_tab(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                      const char* label, int active);
void     pxe_draw_choice_btn(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                             const char* label, int active, int small);

static inline int pxe_point_in_rect(int px, int py, int rx, int ry, int rw, int rh) {
    return px >= rx && px < rx + rw && py >= ry && py < ry + rh;
}

/* Phase P1: SSE2 32bpp 2D Blit & Affine Transform primitives (0xAARRGGBB) */
#define PXE_BLEND_COPY       0
#define PXE_BLEND_ALPHA      1
#define PXE_BLEND_ADDITIVE   2

void pxe_blit_copy(uint32_t* dst, int dst_pitch_bytes,
                   const uint32_t* src, int src_pitch_bytes,
                   int w, int h);
void pxe_blit_fill_alpha(uint32_t* dst, int dst_pitch_bytes,
                         int w, int h, uint32_t argb);
void pxe_blit_alpha(uint32_t* dst, int dst_pitch_bytes,
                    const uint32_t* src, int src_pitch_bytes,
                    int w, int h, uint8_t global_alpha);
void pxe_blit_tint_alpha(uint32_t* dst, int dst_pitch_bytes,
                         const uint32_t* src, int src_pitch_bytes,
                         int w, int h, uint32_t tint_argb);
void pxe_blit_additive(uint32_t* dst, int dst_pitch_bytes,
                       const uint32_t* src, int src_pitch_bytes,
                       int w, int h, uint32_t tint_argb);
/* Affine 2x3 transform from dst pixel (dx,dy) -> src 16.16 fixed-point (u,v):
 *   u = m[0]*dx + m[1]*dy + m[2]
 *   v = m[3]*dx + m[4]*dy + m[5]
 * Supports copy, alpha, and additive blending with optional bilinear filtering. */
void pxe_blit_transform(uint32_t* dst, int dst_x, int dst_y, int dst_w, int dst_h,
                        int dst_stride_px, int dst_clip_w, int dst_clip_h,
                        const uint32_t* src, int src_w, int src_h, int src_stride_px,
                        const int32_t mat2x3_16_16[6], uint32_t tint_argb,
                        int blend_mode, int bilinear);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_GFX_H */

