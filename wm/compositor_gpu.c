/*
 * wm/compositor_gpu.c - Tier 2 Neko Crystal GPU realtime blur compositor
 * (Neko Crystal plan §7.4-4, Phase 6).
 *
 * Pure integer Ring 0 code (built with -mgeneral-regs-only, no float/double).
 *
 * Surface ownership (DDK pdv_dwm_ops_t):
 *   back_rt    - first surf_create(): driver primary/back render target
 *   bg_surf    - full-screen XRGB8888 wallpaper/solid background layer
 *   icons_surf - full-screen XRGB8888 desktop icon layer
 *   shadow_surf- full-screen ARGB8888 soft shadow underlay
 *   ui_surf    - full-screen ARGB8888 overlay (title text/beads, menubar text
 *                and tray, dropdown menu labels/hover)
 *   win[i]     - up to 32 window client surfaces (incremental dirty upload)
 *
 * Per frame (scenario §7.4-4):
 *   1. fault check -> hot degrade
 *   2. frame_begin; incremental upload of present_dirty window rects
 *   3. background + desktop icon layer
 *   4. bottom-up Z-order: shadow -> client texture -> draw_crystal_glass
 *      (realtime 4-pass blur in the driver) -> title/button UI overlay
 *   5. 24px menubar glass + highlight/separator + text/tray overlay and
 *      dropdown popup glass (opacity >= 80%)
 *   6. frame_present(1) VBlank/Fence page flip
 *
 * Any fault / timeout / allocation failure destroys GPU surfaces, drops the
 * active tier to Neko Basic (pref stays Crystal), rebuilds the offline blur
 * cache and raises a non-blocking top system notification banner; the caller
 * renders the same frame with the CPU Tier 1 path (no black screen).
 */

#include "compositor_gpu.h"
#include "gfx_accel.h"
#include "wm_theme.h"
#include "wm_theme_assets.h"
#include "compositor_cpu.h"
#include "font.h"
#include "utf8.h"
#include "heap.h"
#include "log.h"
#include "string.h"
#include "ui_cursor_shape.h"
#include "ui_compat.h"
#include "neko_abi.h"

extern int screen_bpp;

#define GPU_STRIP_ROWS_CAP 64
#define GPU_TEXT_MASK_H    40

typedef struct {
    int used;
    int win_id;
    int w, h;
    pdv_gpu_surf_t surf;
    /* Per-window ARGB titlebar overlay (title text + glass beads).  It is
     * drawn immediately after this window in the z-order loop: the old
     * single full-screen ui_surf title layer was drawn on top of every
     * window, so occluded windows' titles/buttons bled through foreground
     * windows (e.g. "系统信息" visible over 文件管理). */
    pdv_gpu_surf_t title_surf;
    int title_w, title_h;
    uint64_t title_sig;
    int title_sig_valid;
    /* Per-window ARGB shadow image ((frame_w+2*sh) x (frame_h+2*sh), the
     * window sits at (sh,sh)).  Drawn immediately before its own window in
     * z-order so the shadow falls on windows below it instead of being
     * swallowed by them (see gpu_build_window_shadow). */
    pdv_gpu_surf_t shadow_surf;
    int shadow_w, shadow_h, shadow_sh;
    uint32_t token;
    int valid;
} gpu_win_surf_t;

typedef struct {
    int surf_w, surf_h;
    pdv_gpu_surf_t back_rt;
    pdv_gpu_surf_t bg_surf;
    pdv_gpu_surf_t icons_surf;
    pdv_gpu_surf_t shadow_surf;
    pdv_gpu_surf_t ui_surf;
    int have_bg;
    int have_icons;
    int icons_active;
    int force_full_next;
    int suspend_pending;
    gpu_win_surf_t wins[WM_GPU_MAX_WINDOWS];
    int presented_once;
    /* Staging strip buffer for uploads / conversions / overlay strips. */
    uint8_t* strip;
    size_t strip_cap;
    /* Scratch mask buffer for TTF text -> ARGB overlay. */
    uint32_t* mask;
    int mask_w;
    int mask_h;
    /* Previous overlay geometry for incremental clearing. */
    int prev_valid;
    int prev_menubar_w, prev_menubar_h;
    uint64_t prev_menubar_sig;
    int prev_menubar_sig_valid;
    int prev_popup_count;
    int prev_popup_x[WM_GPU_MAX_POPUPS];
    int prev_popup_y[WM_GPU_MAX_POPUPS];
    int prev_popup_w[WM_GPU_MAX_POPUPS];
    int prev_popup_h[WM_GPU_MAX_POPUPS];
    int prev_notice_valid;
    int prev_notice_x, prev_notice_y, prev_notice_w, prev_notice_h;
    int prev_vol_valid;
    int prev_vol_x, prev_vol_y, prev_vol_w, prev_vol_h;
    int prev_dragbox_valid;
    int prev_dragbox_x, prev_dragbox_y, prev_dragbox_w, prev_dragbox_h;
    /* Software cursor rendered by the GPU pipeline (the SVGA3D scanout is no
     * longer the CPU backbuffer once Crystal is active). */
    pdv_gpu_surf_t cursor_surf;
    int cursor_x, cursor_y, cursor_visible;
    int cursor_shown_x, cursor_shown_y, cursor_shown_visible;
    struct { int valid; int x, y, w, h; } prev_title[WM_GPU_MAX_WINDOWS];
    struct { int valid; int x, y, w, h, sh; } prev_shadow[WM_GPU_MAX_WINDOWS];
} gpu_state_t;

static gpu_state_t g_gpu;
static int g_gpu_failed = 0;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static const pdv_dwm_ops_t* gpu_ops(void) {
    return gfx_accel_get_dwm_ops();
}

static int gpu_ops_usable(const pdv_dwm_ops_t* ops) {
    if (!ops) return 0;
    if (!ops->get_caps || !ops->surf_create || !ops->surf_destroy ||
        !ops->surf_upload_rect || !ops->frame_begin || !ops->draw_quad_solid ||
        !ops->draw_quad_tex || !ops->draw_crystal_glass ||
        !ops->frame_present || !ops->has_faulted) {
        return 0;
    }
    return 1;
}

static int gpu_min_int(int a, int b) { return a < b ? a : b; }
static int gpu_clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t gpu_max3(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t m = a > b ? a : b;
    return m > c ? m : c;
}

/* Source-over ARGB8888 blend (pure integer). */
static void gpu_argb_blend_pixel(uint32_t* dst, uint32_t src) {
    uint32_t sa = (src >> 24) & 0xFFu;
    if (sa == 0u) return;
    if (sa == 255u) {
        *dst = src;
        return;
    }
    uint32_t d = *dst;
    uint32_t da = (d >> 24) & 0xFFu;
    uint32_t inv = 255u - sa;
    uint32_t out_a = sa + (da * inv + 127u) / 255u;
    if (out_a == 0u) {
        *dst = 0u;
        return;
    }
    uint32_t sr = (src >> 16) & 0xFFu;
    uint32_t sg = (src >> 8) & 0xFFu;
    uint32_t sb = src & 0xFFu;
    uint32_t dr = (d >> 16) & 0xFFu;
    uint32_t dg = (d >> 8) & 0xFFu;
    uint32_t db = d & 0xFFu;
    uint32_t wr = (sr * sa + (dr * da * inv + 127u) / 255u);
    uint32_t wg = (sg * sa + (dg * da * inv + 127u) / 255u);
    uint32_t wb = (sb * sa + (db * da * inv + 127u) / 255u);
    uint32_t out_r = (wr + out_a / 2u) / out_a;
    uint32_t out_g = (wg + out_a / 2u) / out_a;
    uint32_t out_b = (wb + out_a / 2u) / out_a;
    if (out_r > 255u) out_r = 255u;
    if (out_g > 255u) out_g = 255u;
    if (out_b > 255u) out_b = 255u;
    *dst = (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
}

static void gpu_overlay_rect(uint32_t* pixels, int stride_px, int w, int h,
                             int x, int y, int rw, int rh, uint32_t argb) {
    if (!pixels || rw <= 0 || rh <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + rw; if (x1 > w) x1 = w;
    int y1 = y + rh; if (y1 > h) y1 = h;
    for (int py = y0; py < y1; py++) {
        uint32_t* row = pixels + (size_t)py * (size_t)stride_px;
        for (int px = x0; px < x1; px++) {
            gpu_argb_blend_pixel(&row[px], argb);
        }
    }
}

static void gpu_overlay_bitmap(uint32_t* pixels, int stride_px, int w, int h,
                               int x, int y, const uint32_t* src, int sw, int sh) {
    if (!pixels || !src) return;
    for (int sy = 0; sy < sh; sy++) {
        int py = y + sy;
        if (py < 0 || py >= h) continue;
        uint32_t* drow = pixels + (size_t)py * (size_t)stride_px;
        for (int sx = 0; sx < sw; sx++) {
            int px = x + sx;
            if (px < 0 || px >= w) continue;
            uint32_t s = src[sy * sw + sx];
            if ((s >> 24) == 0u) continue;
            gpu_argb_blend_pixel(&drow[px], s);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Text -> ARGB overlay (TTF glyph mask extracted into a transparent strip)  */
/* ------------------------------------------------------------------------- */

static void gpu_clip_utf8(const char* src, int max_w, int size_px, uint32_t flags,
                          char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src || max_w <= 0) return;
    size_t used = 0;
    const char* p = src;
    while (*p) {
        const char* prev = p;
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        size_t adv = (size_t)(p - prev);
        if (used + adv + 1 >= cap) break;
        char tmp[160];
        if (used + adv >= sizeof(tmp)) break;
        for (size_t i = 0; i < used; i++) tmp[i] = out[i];
        for (size_t i = 0; i < adv; i++) tmp[used + i] = prev[i];
        tmp[used + adv] = '\0';
        if (font_measure_text_ttf(tmp, size_px, flags) > max_w) break;
        for (size_t i = 0; i < adv; i++) out[used + i] = prev[i];
        used += adv;
        out[used] = '\0';
    }
}

/*
 * Draw UTF-8 text into an ARGB8888 overlay strip at (x, y) with optional soft
 * white glow.  max_w <= 0 means no clipping.  Text is rendered as a coverage
 * mask through the existing ClearType TTF surface rasteriser so Ring 3
 * ClearType text stays consistent with the CPU compositor.
 */
static void gpu_overlay_text(uint32_t* dst, int dst_stride_px, int dst_w, int dst_h,
                             int x, int y, int max_w, const char* text,
                             uint32_t rgb, int size_px, uint32_t flags, int glow) {
    if (!dst || !text || !text[0] || dst_w <= 0 || dst_h <= 0) return;
    if (!g_gpu.mask || g_gpu.mask_w <= 0) return;
    if (max_w <= 0 || max_w > dst_w) max_w = dst_w;
    if (size_px <= 0) size_px = 13;
    char clipped[160];
    gpu_clip_utf8(text, max_w, size_px, flags, clipped, sizeof(clipped));
    if (!clipped[0]) return;
    int tw = font_measure_text_ttf(clipped, size_px, flags);
    if (tw <= 0) return;
    if (tw > g_gpu.mask_w) tw = g_gpu.mask_w;
    int th = g_gpu.mask_h;
    if (tw > g_gpu.mask_w) return;
    /* Clear only the used mask region. */
    for (int row = 0; row < th; row++) {
        memset((uint8_t*)g_gpu.mask + (size_t)row * (size_t)g_gpu.mask_w * 4u,
               0, (size_t)tw * 4u);
    }
    font_draw_text_ttf_surface(g_gpu.mask, tw, th, g_gpu.mask_w * 4, PXE_CANVAS_RGB32,
                               0, 0, clipped, 0x00FFFFFFu, size_px, flags);
    uint32_t fg_rgb = rgb & 0x00FFFFFFu;
    for (int row = 0; row < th; row++) {
        int py = y + row;
        if (py < 0 || py >= dst_h) continue;
        const uint32_t* mrow = g_gpu.mask + (size_t)row * (size_t)g_gpu.mask_w;
        uint32_t* drow = dst + (size_t)py * (size_t)dst_stride_px;
        for (int col = 0; col < tw; col++) {
            uint32_t m = mrow[col];
            uint32_t cov = gpu_max3((m >> 16) & 0xFFu, (m >> 8) & 0xFFu, m & 0xFFu);
            if (cov == 0u) continue;
            int px = x + col;
            if (px < 0 || px >= dst_w) continue;
            if (glow) {
                uint32_t ga = cov / 3u;
                if (ga == 0u) ga = 1u;
                uint32_t gsrc = (ga << 24) | 0x00FFFFFFu;
                if (px > 0) gpu_argb_blend_pixel(&drow[px - 1], gsrc);
                if (px + 1 < dst_w) gpu_argb_blend_pixel(&drow[px + 1], gsrc);
            }
            uint32_t src = (cov << 24) | fg_rgb;
            gpu_argb_blend_pixel(&drow[px], src);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* GPU surface management                                                    */
/* ------------------------------------------------------------------------- */

static void gpu_destroy_fixed(void) {
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (ops && ops->surf_destroy) {
        for (int i = 0; i < WM_GPU_MAX_WINDOWS; i++) {
            if (g_gpu.wins[i].used && g_gpu.wins[i].surf) {
                ops->surf_destroy(g_gpu.wins[i].surf);
            }
            if (g_gpu.wins[i].used && g_gpu.wins[i].title_surf) {
                ops->surf_destroy(g_gpu.wins[i].title_surf);
            }
            if (g_gpu.wins[i].used && g_gpu.wins[i].shadow_surf) {
                ops->surf_destroy(g_gpu.wins[i].shadow_surf);
            }
        }
        if (g_gpu.ui_surf) ops->surf_destroy(g_gpu.ui_surf);
        if (g_gpu.shadow_surf) ops->surf_destroy(g_gpu.shadow_surf);
        if (g_gpu.icons_surf) ops->surf_destroy(g_gpu.icons_surf);
        if (g_gpu.bg_surf) ops->surf_destroy(g_gpu.bg_surf);
        if (g_gpu.back_rt) ops->surf_destroy(g_gpu.back_rt);
        if (g_gpu.cursor_surf) ops->surf_destroy(g_gpu.cursor_surf);
    }
    memset(g_gpu.wins, 0, sizeof(g_gpu.wins));
    g_gpu.back_rt = 0;
    g_gpu.bg_surf = 0;
    g_gpu.icons_surf = 0;
    g_gpu.shadow_surf = 0;
    g_gpu.ui_surf = 0;
    g_gpu.cursor_surf = 0;
    g_gpu.cursor_shown_x = -1;
    g_gpu.cursor_shown_y = -1;
    g_gpu.cursor_shown_visible = 0;
    g_gpu.surf_w = 0;
    g_gpu.surf_h = 0;
    g_gpu.have_bg = 0;
    g_gpu.have_icons = 0;
    g_gpu.icons_active = 0;
    g_gpu.prev_valid = 0;
    g_gpu.prev_menubar_w = 0;
    g_gpu.prev_menubar_h = 0;
    g_gpu.prev_menubar_sig = 0;
    g_gpu.prev_menubar_sig_valid = 0;
    g_gpu.prev_popup_count = 0;
    g_gpu.prev_notice_valid = 0;
    g_gpu.prev_vol_valid = 0;
    g_gpu.prev_dragbox_valid = 0;
    for (int i = 0; i < WM_GPU_MAX_WINDOWS; i++) {
        g_gpu.prev_title[i].valid = 0;
        g_gpu.prev_shadow[i].valid = 0;
    }
}

static int gpu_ensure_staging(int sw) {
    size_t strip_need = (size_t)(sw + 32) * 4u * GPU_STRIP_ROWS_CAP;
    if (strip_need < 256u * 1024u) strip_need = 256u * 1024u;
    if (!g_gpu.strip || g_gpu.strip_cap < strip_need) {
        if (g_gpu.strip) { kfree(g_gpu.strip); g_gpu.strip = NULL; g_gpu.strip_cap = 0; }
        g_gpu.strip = (uint8_t*)kmalloc(strip_need);
        if (!g_gpu.strip) return 0;
        g_gpu.strip_cap = strip_need;
    }
    int mask_w = sw + 32;
    if (mask_w < 320) mask_w = 320;
    if (!g_gpu.mask || g_gpu.mask_w < mask_w) {
        if (g_gpu.mask) { kfree(g_gpu.mask); g_gpu.mask = NULL; }
        size_t bytes = (size_t)mask_w * GPU_TEXT_MASK_H * 4u;
        g_gpu.mask = (uint32_t*)kmalloc(bytes);
        if (!g_gpu.mask) { g_gpu.mask_w = 0; return 0; }
        g_gpu.mask_w = mask_w;
        g_gpu.mask_h = GPU_TEXT_MASK_H;
    }
    return 1;
}

/* Upload a zeroed rectangle to a surface in strip-sized chunks. */
static int gpu_zero_rect(pdv_gpu_surf_t surf, int x, int y, int w, int h) {
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops || !surf || w <= 0 || h <= 0) return 1;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_gpu.surf_w) w = g_gpu.surf_w - x;
    if (y + h > g_gpu.surf_h) h = g_gpu.surf_h - y;
    if (w <= 0 || h <= 0) return 1;
    size_t row_bytes = (size_t)w * 4u;
    if (!g_gpu.strip || row_bytes > g_gpu.strip_cap) return 0;
    int rows_per = (int)(g_gpu.strip_cap / row_bytes);
    if (rows_per < 1) return 0;
    if (rows_per > h) rows_per = h;
    if (rows_per > GPU_STRIP_ROWS_CAP) rows_per = GPU_STRIP_ROWS_CAP;
    memset(g_gpu.strip, 0, row_bytes * (size_t)rows_per);
    for (int yy = 0; yy < h; ) {
        int n = gpu_min_int(rows_per, h - yy);
        if (!ops->surf_upload_rect(surf, x, y + yy, g_gpu.strip,
                                   (int)row_bytes, w, n)) {
            return 0;
        }
        yy += n;
    }
    return 1;
}

static int gpu_clear_surface(pdv_gpu_surf_t surf, int w, int h) {
    return gpu_zero_rect(surf, 0, 0, w, h);
}

/* 12x17 ARGB software cursor uploaded once per surface generation. */
static int gpu_init_cursor_surface(const pdv_dwm_ops_t* ops) {
    if (!ops) return 0;
    g_gpu.cursor_surf = ops->surf_create(CURSOR_W, CURSOR_H, PDV_DWM_FMT_ARGB8888);
    if (!g_gpu.cursor_surf) return 0;
    uint32_t px[CURSOR_H * CURSOR_W];
    memset(px, 0, sizeof(px));
    for (int y = 0; y < CURSOR_H; y++) {
        for (int x = 0; x < CURSOR_W; x++) {
            char c = ui_cursor_shape[y][x];
            if (c == 'X') px[(size_t)y * CURSOR_W + (size_t)x] = 0xFF000000u;
            else if (c == '.') px[(size_t)y * CURSOR_W + (size_t)x] = 0xFFFFFFFFu;
        }
    }
    if (!ops->surf_upload_rect(g_gpu.cursor_surf, 0, 0, px, CURSOR_W * 4,
                               CURSOR_W, CURSOR_H)) {
        return 0;
    }
    return 1;
}

static int gpu_ensure_fixed(int sw, int sh) {
    if (!g_gpu.strip || g_gpu.surf_w != sw || g_gpu.surf_h != sh) {
        if (!gpu_ensure_staging(sw)) return 0;
    }
    if (g_gpu.back_rt && g_gpu.surf_w == sw && g_gpu.surf_h == sh) return 1;
    if (g_gpu.back_rt || g_gpu.surf_w || g_gpu.surf_h) gpu_destroy_fixed();
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!gpu_ops_usable(ops)) return 0;
    if (ops->has_faulted()) return 0;
    g_gpu.surf_w = sw;
    g_gpu.surf_h = sh;
    /* First public surf_create() is the driver primary / Back RT (SVGA3D
     * convention; NV43 returns its internal Back RT handle). */
    g_gpu.back_rt = ops->surf_create(sw, sh, PDV_DWM_FMT_XRGB8888);
    if (!g_gpu.back_rt) goto fail;
    g_gpu.bg_surf = ops->surf_create(sw, sh, PDV_DWM_FMT_XRGB8888);
    if (!g_gpu.bg_surf) goto fail;
    g_gpu.icons_surf = ops->surf_create(sw, sh, PDV_DWM_FMT_XRGB8888);
    if (!g_gpu.icons_surf) goto fail;
    g_gpu.ui_surf = ops->surf_create(sw, sh, PDV_DWM_FMT_ARGB8888);
    if (!g_gpu.ui_surf) goto fail;
    if (!gpu_init_cursor_surface(ops)) goto fail;
    if (!gpu_clear_surface(g_gpu.ui_surf, sw, sh)) goto fail;
    g_gpu.have_bg = 0;
    g_gpu.have_icons = 0;
    g_gpu.icons_active = 0;
    g_gpu.presented_once = 0;
    g_gpu.prev_valid = 0;
    return 1;
fail:
    gpu_destroy_fixed();
    return 0;
}

int wm_gpu_compositor_is_ready(void) {
    if (g_gpu_failed) return 0;
    if (gfx_accel_dwm_has_faulted()) return 0;
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!gpu_ops_usable(ops)) return 0;
    uint32_t caps = ops->get_caps();
    if ((caps & PDV_GFX_CAP_DWM_COMPOSITE) == 0u) return 0;
    if ((caps & PDV_GFX_CAP_DWM_BLUR) == 0u) return 0;
    if (ops->has_faulted()) return 0;
    return 1;
}

int wm_gpu_compositor_is_active(void) {
    if (screen_bpp != 32) return 0;
    if (!wm_gpu_compositor_is_ready()) return 0;
    return wm_theme_get_active_tier() == WM_THEME_NEKO_CRYSTAL ? 1 : 0;
}

int wm_gpu_compositor_set_cursor(int x, int y, int visible) {
    /* When a hardware cursor overlay is active (e.g. NV43 6600LE RAMDAC
     * cursor), suppress the GPU software cursor so a second lagging cursor
     * ghost is never drawn behind the hardware cursor and plain pointer
     * motion does not force redundant full-screen 3D flips. */
    if (ui_desktop_uses_hw_cursor()) visible = 0;
    visible = visible ? 1 : 0;
    int changed = (visible != g_gpu.cursor_visible) ||
                  (visible && (x != g_gpu.cursor_x || y != g_gpu.cursor_y));
    g_gpu.cursor_visible = visible;
    if (visible) {
        g_gpu.cursor_x = x;
        g_gpu.cursor_y = y;
    }
    return changed;
}

static void gpu_degrade(const char* reason) {
    const char* why = reason ? reason : "unknown";
    int was_crystal = wm_theme_get_active_tier() == WM_THEME_NEKO_CRYSTAL;
    g_gpu_failed = 1;
    gpu_destroy_fixed();
    log_printf("[GPU ] Crystal compositor hot-degrade (%s)\n", why);
    /* Drop active tier to Neko Basic (pref stays Crystal), rebuild offline
     * wallpaper blur cache and raise the non-blocking top banner. */
    wm_theme_gpu_fault_fallback();
    if (was_crystal || wm_theme_get_active_tier() == WM_THEME_NEKO_BASIC) {
        wm_notify_gpu_degrade(why);
    }
}

void wm_gpu_compositor_init(void) {
    g_gpu_failed = 0;
    gpu_destroy_fixed();
    g_gpu.suspend_pending = 0;
    g_gpu.presented_once = 0;
    g_gpu.have_bg = 0;
    g_gpu.have_icons = 0;
}

void wm_gpu_compositor_suspend(void) {
    /* Tier switches may run in a Ring 3 syscall thread while the compositor
     * is mid-frame.  Defer the VRAM surface teardown to the next wm_draw()
     * service point so no GPU command stream can reference a freed surface. */
    g_gpu.suspend_pending = 1;
}

void wm_gpu_compositor_on_mode_change(int w, int h, int bpp) {
    (void)w;
    (void)h;
    (void)bpp;
    g_gpu.suspend_pending = 1;
    g_gpu.presented_once = 0;
    g_gpu.force_full_next = 0;
}

void wm_gpu_compositor_service(void) {
    if (!g_gpu.suspend_pending) return;
    g_gpu.suspend_pending = 0;
    gpu_destroy_fixed();
    g_gpu.presented_once = 0;
    g_gpu.force_full_next = 0;
}

/* Full-screen desktop layer uploads (rendered by wm.c into the backbuffer). */
int wm_gpu_compositor_upload_background(const uint8_t* pixels, int w, int h,
                                        int pitch) {
    if (!pixels || w <= 0 || h <= 0 || pitch < w * 4) return 0;
    if (!wm_gpu_compositor_is_ready()) return 0;
    if (!gpu_ensure_fixed(w, h)) { gpu_degrade("surface allocation failed"); return 0; }
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops || !ops->surf_upload_rect(g_gpu.bg_surf, 0, 0, pixels, pitch, w, h)) {
        gpu_degrade("background upload failed");
        return 0;
    }
    g_gpu.have_bg = 1;
    return 1;
}

int wm_gpu_compositor_upload_icons(const uint8_t* pixels, int w, int h, int pitch) {
    if (!pixels || w <= 0 || h <= 0 || pitch < w * 4) return 0;
    if (!wm_gpu_compositor_is_ready()) return 0;
    if (!gpu_ensure_fixed(w, h)) { gpu_degrade("surface allocation failed"); return 0; }
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops || !ops->surf_upload_rect(g_gpu.icons_surf, 0, 0, pixels, pitch, w, h)) {
        gpu_degrade("icon layer upload failed");
        return 0;
    }
    g_gpu.have_icons = 1;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Window client surfaces                                                    */
/* ------------------------------------------------------------------------- */

static gpu_win_surf_t* gpu_find_win_surf(int win_id) {
    for (int i = 0; i < WM_GPU_MAX_WINDOWS; i++) {
        if (g_gpu.wins[i].used && g_gpu.wins[i].win_id == win_id) return &g_gpu.wins[i];
    }
    return NULL;
}

static int gpu_upload_window_rect(gpu_win_surf_t* ws, const wm_gpu_window_t* w,
                                  int dx, int dy, int rw, int rh,
                                  int round_bottom) {
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops || !ws || !ws->used || !w->pixels) return 0;
    if (dx < 0) { rw += dx; dx = 0; }
    if (dy < 0) { rh += dy; dy = 0; }
    if (dx + rw > ws->w) rw = ws->w - dx;
    if (dy + rh > ws->h) rh = ws->h - dy;
    if (rw <= 0 || rh <= 0) return 1;
    int mask_bot = (round_bottom &&
                    ws->w >= WM_THEME_CLIENT_CORNER_R * 2 &&
                    ws->h >= WM_THEME_CLIENT_CORNER_R);
    if (w->format == PXE_CANVAS_RGB32) {
        if (w->pixels_pitch < rw * 4) return 0;
        if (!mask_bot) {
            const uint8_t* src = w->pixels + (size_t)dy * (size_t)w->pixels_pitch +
                                 (size_t)dx * 4u;
            if (!ops->surf_upload_rect(ws->surf, dx, dy, src, w->pixels_pitch, rw, rh)) {
                return 0;
            }
            return 1;
        }
        if (!g_gpu.strip) return 0;
        size_t row_bytes = (size_t)rw * 4u;
        int rows_per = (int)(g_gpu.strip_cap / row_bytes);
        if (rows_per < 1) return 0;
        if (rows_per > rh) rows_per = rh;
        if (rows_per > GPU_STRIP_ROWS_CAP) rows_per = GPU_STRIP_ROWS_CAP;
        for (int yy = 0; yy < rh; ) {
            int n = gpu_min_int(rows_per, rh - yy);
            uint32_t* out = (uint32_t*)g_gpu.strip;
            for (int row = 0; row < n; row++) {
                int gy = dy + yy + row;
                const uint32_t* srow = (const uint32_t*)(w->pixels +
                    (size_t)gy * (size_t)w->pixels_pitch + (size_t)dx * 4u);
                uint32_t* drow = out + (size_t)row * (size_t)rw;
                int bot_row = (gy >= ws->h - WM_THEME_CLIENT_CORNER_R);
                int cy = ws->h - 1 - gy;
                for (int col = 0; col < rw; col++) {
                    uint32_t a = 0xFFu;
                    if (bot_row) {
                        int gx = dx + col;
                        int cx = -1;
                        if (gx < WM_THEME_CLIENT_CORNER_R) cx = gx;
                        else if (gx >= ws->w - WM_THEME_CLIENT_CORNER_R) cx = ws->w - 1 - gx;
                        if (cx >= 0) a = wm_client_corner6_alpha[cy][cx];
                    }
                    drow[col] = (a << 24) | (srow[col] & 0x00FFFFFFu);
                }
            }
            if (!ops->surf_upload_rect(ws->surf, dx, dy + yy, g_gpu.strip,
                                       (int)row_bytes, rw, n)) {
                return 0;
            }
            yy += n;
        }
        return 1;
    }
    if (w->format == PXE_CANVAS_RGB565) {
        if (w->pixels_pitch < rw * 2) return 0;
        if (!g_gpu.strip) return 0;
        size_t row_bytes = (size_t)rw * 4u;
        int rows_per = (int)(g_gpu.strip_cap / row_bytes);
        if (rows_per < 1) return 0;
        if (rows_per > rh) rows_per = rh;
        if (rows_per > GPU_STRIP_ROWS_CAP) rows_per = GPU_STRIP_ROWS_CAP;
        for (int yy = 0; yy < rh; ) {
            int n = gpu_min_int(rows_per, rh - yy);
            uint32_t* out = (uint32_t*)g_gpu.strip;
            for (int row = 0; row < n; row++) {
                int gy = dy + yy + row;
                const uint16_t* srow = (const uint16_t*)(w->pixels +
                    (size_t)gy * (size_t)w->pixels_pitch +
                    (size_t)dx * 2u);
                uint32_t* drow = out + (size_t)row * (size_t)rw;
                int bot_row = (mask_bot && gy >= ws->h - WM_THEME_CLIENT_CORNER_R);
                int cy = ws->h - 1 - gy;
                for (int col = 0; col < rw; col++) {
                    uint16_t c = srow[col];
                    uint32_t r5 = (c >> 11) & 0x1Fu;
                    uint32_t g6 = (c >> 5) & 0x3Fu;
                    uint32_t b5 = c & 0x1Fu;
                    uint32_t r8 = (r5 << 3) | (r5 >> 2);
                    uint32_t g8 = (g6 << 2) | (g6 >> 4);
                    uint32_t b8 = (b5 << 3) | (b5 >> 2);
                    uint32_t a = 0xFFu;
                    if (bot_row) {
                        int gx = dx + col;
                        int cx = -1;
                        if (gx < WM_THEME_CLIENT_CORNER_R) cx = gx;
                        else if (gx >= ws->w - WM_THEME_CLIENT_CORNER_R) cx = ws->w - 1 - gx;
                        if (cx >= 0) a = wm_client_corner6_alpha[cy][cx];
                    }
                    drow[col] = (a << 24) | (r8 << 16) | (g8 << 8) | b8;
                }
            }
            if (!ops->surf_upload_rect(ws->surf, dx, dy + yy, g_gpu.strip,
                                       (int)row_bytes, rw, n)) {
                return 0;
            }
            yy += n;
        }
        return 1;
    }
    return 0;
}

static int gpu_sync_windows(const wm_gpu_scene_t* sc) {
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops) return 0;
    /* Release surfaces of closed windows when doing a full frame pass. */
    if (sc->full_redraw) {
        for (int i = 0; i < WM_GPU_MAX_WINDOWS; i++) {
            gpu_win_surf_t* ws = &g_gpu.wins[i];
            if (!ws->used) continue;
            int found = 0;
            for (int k = 0; k < sc->window_count; k++) {
                if (sc->windows[k].used && sc->windows[k].win_id == ws->win_id) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                ops->surf_destroy(ws->surf);
                if (ws->title_surf) ops->surf_destroy(ws->title_surf);
                if (ws->shadow_surf) ops->surf_destroy(ws->shadow_surf);
                memset(ws, 0, sizeof(*ws));
            }
        }
    }
    for (int k = 0; k < sc->window_count; k++) {
        const wm_gpu_window_t* w = &sc->windows[k];
        if (!w->used || w->client_w <= 0 || w->client_h <= 0) continue;
        if (w->format != PXE_CANVAS_RGB32 && w->format != PXE_CANVAS_RGB565) return 0;
        if (w->shaded || !w->pixels) {
            /* Shaded windows hide the client; force a full re-upload when
             * the window is expanded again. */
            gpu_win_surf_t* hidden = gpu_find_win_surf(w->win_id);
            if (hidden) hidden->valid = 0;
            continue;
        }
        gpu_win_surf_t* ws = gpu_find_win_surf(w->win_id);
        int recreate = 0;
        if (!ws) {
            for (int i = 0; i < WM_GPU_MAX_WINDOWS; i++) {
                if (!g_gpu.wins[i].used) { ws = &g_gpu.wins[i]; break; }
            }
            if (!ws) return 0;
            memset(ws, 0, sizeof(*ws));
            ws->used = 1;
            ws->win_id = w->win_id;
            recreate = 1;
        }
        if (!recreate && (ws->w != w->client_w || ws->h != w->client_h ||
                          ws->token != w->canvas_token)) {
            if (ws->surf) ops->surf_destroy(ws->surf);
            if (ws->title_surf) ops->surf_destroy(ws->title_surf);
            if (ws->shadow_surf) ops->surf_destroy(ws->shadow_surf);
            ws->surf = 0;
            ws->title_surf = 0;
            ws->shadow_surf = 0;
            ws->title_w = 0;
            ws->title_h = 0;
            ws->shadow_w = 0;
            ws->shadow_h = 0;
            ws->shadow_sh = 0;
            ws->valid = 0;
            recreate = 1;
        }
        int round_bot = (!w->fullscreen && sc->corner_radius >= WM_THEME_CORNER_RADIUS_CRYSTAL);
        if (recreate) {
            ws->w = w->client_w;
            ws->h = w->client_h;
            ws->token = w->canvas_token;
            ws->surf = ops->surf_create(ws->w, ws->h,
                                        round_bot ? PDV_DWM_FMT_ARGB8888 : PDV_DWM_FMT_XRGB8888);
            if (!ws->surf) return 0;
        }
        if (recreate || !ws->valid) {
            if (!gpu_upload_window_rect(ws, w, 0, 0, ws->w, ws->h, round_bot)) return 0;
            ws->valid = 1;
        } else if (w->dirty_w > 0 && w->dirty_h > 0) {
            if (!gpu_upload_window_rect(ws, w, w->dirty_x, w->dirty_y,
                                        w->dirty_w, w->dirty_h, round_bot)) {
                return 0;
            }
        }
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Overlay building: shadows, title texts/beads, menubar, popup items        */
/* ------------------------------------------------------------------------- */

/* Build (or reuse) the ARGB shadow image of one window.  The surface is
 * (frame_w+2*sh) x (frame_h+2*sh) with the window at offset (sh,sh); its RGB
 * is black and its alpha comes from the same wm_theme_shadow_* tables the CPU
 * compositor uses.  gpu_draw_frame() draws it right before its own window in
 * z-order, so the shadow is visible on windows stacked below it.  (The old
 * full-screen shadow_surf underlay was drawn before every window, so any
 * window in front hid the boundary/shadow of the windows beneath it.) */
static int gpu_build_window_shadow(gpu_win_surf_t* ws, const wm_gpu_window_t* w,
                                   int sh) {
    if (!ws || !w) return 0;
    if (sh <= 0) return 1;
    if (sh > WM_THEME_SHADOW_MAX) sh = WM_THEME_SHADOW_MAX;
    int fw = w->frame_w, fh = w->frame_h;
    if (fw <= 0 || fh <= 0) return 1;
    int sw = fw + sh * 2, shh = fh + sh * 2;
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops) return 0;
    if (ws->shadow_surf && ws->shadow_w == sw && ws->shadow_h == shh &&
        ws->shadow_sh == sh) {
        return 1;
    }
    if (ws->shadow_surf) ops->surf_destroy(ws->shadow_surf);
    ws->shadow_surf = 0;
    ws->shadow_w = 0;
    ws->shadow_h = 0;
    ws->shadow_sh = 0;
    ws->shadow_surf = ops->surf_create(sw, shh, PDV_DWM_FMT_ARGB8888);
    if (!ws->shadow_surf) return 0;
    ws->shadow_w = sw;
    ws->shadow_h = shh;
    ws->shadow_sh = sh;
    if (!g_gpu.strip || (size_t)sw * 4u > g_gpu.strip_cap) return 0;
    size_t row_bytes = (size_t)sw * 4u;
    int rows_per = (int)(g_gpu.strip_cap / row_bytes);
    if (rows_per < 1) return 0;
    if (rows_per > shh) rows_per = shh;
    if (rows_per > GPU_STRIP_ROWS_CAP) rows_per = GPU_STRIP_ROWS_CAP;
    for (int yy = 0; yy < shh; ) {
        int n = gpu_min_int(rows_per, shh - yy);
        uint32_t* out = (uint32_t*)g_gpu.strip;
        for (int row = 0; row < n; row++) {
            int ly = yy + row;
            uint32_t* drow = out + (size_t)row * (size_t)sw;
            for (int lx = 0; lx < sw; lx++) {
                int dx = 0, dy = 0;
                if (lx < sh) dx = sh - lx;
                else if (lx >= sh + fw) dx = lx - (sh + fw) + 1;
                if (ly < sh) dy = sh - ly;
                else if (ly >= sh + fh) dy = ly - (sh + fh) + 1;
                int a = 0;
                if (dx > 0 && dy > 0) a = wm_theme_shadow_corner_alpha(sh, dx, dy);
                else if (dx > 0) a = wm_theme_shadow_edge_alpha(sh, dx);
                else if (dy > 0) a = wm_theme_shadow_edge_alpha(sh, dy);
                drow[lx] = (a > 0) ? ((uint32_t)a << 24) : 0u;
            }
        }
        if (!ops->surf_upload_rect(ws->shadow_surf, 0, yy, g_gpu.strip,
                                   (int)row_bytes, sw, n)) {
            return 0;
        }
        yy += n;
    }
    return 1;
}

static uint64_t gpu_sig_mix_u64(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
    return h;
}

static uint64_t gpu_sig_mix_str(uint64_t h, const char* s) {
    if (!s) return gpu_sig_mix_u64(h, 0xFFULL);
    while (*s) {
        h ^= (uint64_t)(unsigned char)(*s++);
        h *= 1099511628211ULL;
    }
    return gpu_sig_mix_u64(h, 0xFEULL);
}

static uint64_t gpu_compute_menubar_sig(const wm_gpu_scene_t* sc) {
    uint64_t h = 14695981039346656037ULL;
    h = gpu_sig_mix_u64(h, (uint64_t)(uint32_t)sc->screen_w);
    h = gpu_sig_mix_u64(h, (uint64_t)(uint32_t)sc->menubar_visible);
    h = gpu_sig_mix_u64(h, (uint64_t)(uint32_t)sc->menubar_h);
    h = gpu_sig_mix_u64(h, (uint64_t)(uint32_t)sc->menu_font_px);
    h = gpu_sig_mix_u64(h, (uint64_t)(uint32_t)screen_bpp);
    h = gpu_sig_mix_u64(h, (uint64_t)(uint32_t)sc->menu_label_count);
    for (int i = 0; i < sc->menu_label_count; i++) {
        const wm_gpu_menu_label_t* ml = &sc->menu_labels[i];
        h = gpu_sig_mix_u64(h, ((uint64_t)(ml->used & 1) << 32) |
                               ((uint64_t)(ml->hovered & 1) << 16) |
                               (uint64_t)(ml->enabled & 1));
        if (!ml->used) continue;
        h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)ml->text_x << 32) |
                               (uint64_t)(uint32_t)ml->text_y);
        h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)ml->hover_x << 32) |
                               (uint64_t)(uint32_t)ml->hover_y);
        h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)ml->hover_w << 32) |
                               (uint64_t)(uint32_t)ml->hover_h);
        h = gpu_sig_mix_str(h, ml->label);
    }
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)sc->hint_x << 32) |
                           (uint64_t)(uint32_t)sc->hint_y);
    h = gpu_sig_mix_str(h, sc->hint_text);
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)sc->clock_x << 32) |
                           (uint64_t)(uint32_t)sc->clock_y);
    h = gpu_sig_mix_str(h, sc->clock_text);
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)sc->tray_net_present << 48) |
                           ((uint64_t)(uint32_t)sc->tray_net_type << 32) |
                           ((uint64_t)(uint32_t)sc->tray_net_link << 16) |
                           (uint64_t)(uint32_t)sc->tray_net_wifi_enabled);
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)sc->tray_net_wifi_rssi << 32) |
                           (uint64_t)(uint32_t)sc->tray_net_x);
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)sc->tray_net_y << 32) |
                           (uint64_t)(uint32_t)sc->tray_net_w);
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)sc->tray_ime_x << 32) |
                           ((uint64_t)(uint32_t)sc->tray_ime_w << 16) |
                           (uint64_t)(uint32_t)sc->tray_ime_active);
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)sc->tray_vol_x << 48) |
                           ((uint64_t)(uint32_t)sc->tray_vol_y << 32) |
                           ((uint64_t)(uint32_t)sc->tray_vol_w << 16) |
                           ((uint64_t)(uint32_t)sc->tray_vol_muted << 8) |
                           (uint64_t)(uint32_t)sc->tray_vol_level);
    return h;
}

static uint64_t gpu_compute_title_sig(const wm_gpu_scene_t* sc,
                                      const wm_gpu_window_t* w) {
    uint64_t h = 14695981039346656037ULL;
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)w->frame_w << 32) |
                           (uint64_t)(uint32_t)sc->titlebar_h);
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)sc->title_font_px << 32) |
                           ((uint64_t)(uint32_t)sc->corner_radius << 16) |
                           ((uint64_t)(uint32_t)sc->title_glow << 8) |
                           (uint64_t)(uint32_t)screen_bpp);
    h = gpu_sig_mix_u64(h, ((uint64_t)(w->active ? 1u : 0u) << 0) |
                           ((uint64_t)(w->no_close ? 1u : 0u) << 1) |
                           ((uint64_t)(w->can_maximize ? 1u : 0u) << 2) |
                           ((uint64_t)(w->maximized ? 1u : 0u) << 3) |
                           ((uint64_t)(w->close_pressed ? 1u : 0u) << 4) |
                           ((uint64_t)(w->max_pressed ? 1u : 0u) << 5) |
                           ((uint64_t)(w->min_pressed ? 1u : 0u) << 6) |
                           ((uint64_t)(uint8_t)w->hover_anim[0] << 8) |
                           ((uint64_t)(uint8_t)w->hover_anim[1] << 16) |
                           ((uint64_t)(uint8_t)w->hover_anim[2] << 24));
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)(w->btn_close_x - w->frame_x) << 32) |
                           (uint64_t)(uint32_t)(w->btn_max_x - w->frame_x));
    h = gpu_sig_mix_u64(h, ((uint64_t)(uint32_t)(w->btn_min_x - w->frame_x) << 32) |
                           (uint64_t)(uint32_t)(w->btn_y - w->frame_y));
    h = gpu_sig_mix_str(h, w->title);
    return h;
}

static void gpu_clear_prev_overlays(int keep_menubar) {
    if (!g_gpu.prev_valid) return;
    if (!keep_menubar && g_gpu.prev_menubar_w > 0 && g_gpu.prev_menubar_h > 0) {
        (void)gpu_zero_rect(g_gpu.ui_surf, 0, 0,
                            g_gpu.prev_menubar_w, g_gpu.prev_menubar_h);
        g_gpu.prev_menubar_w = 0;
        g_gpu.prev_menubar_h = 0;
        g_gpu.prev_menubar_sig_valid = 0;
    }
    for (int i = 0; i < g_gpu.prev_popup_count && i < WM_GPU_MAX_POPUPS; i++) {
        (void)gpu_zero_rect(g_gpu.ui_surf, g_gpu.prev_popup_x[i],
                            g_gpu.prev_popup_y[i], g_gpu.prev_popup_w[i],
                            g_gpu.prev_popup_h[i]);
    }
    if (g_gpu.prev_notice_valid) {
        (void)gpu_zero_rect(g_gpu.ui_surf, g_gpu.prev_notice_x,
                            g_gpu.prev_notice_y, g_gpu.prev_notice_w,
                            g_gpu.prev_notice_h);
        g_gpu.prev_notice_valid = 0;
    }
    if (g_gpu.prev_vol_valid) {
        (void)gpu_zero_rect(g_gpu.ui_surf, g_gpu.prev_vol_x, g_gpu.prev_vol_y,
                            g_gpu.prev_vol_w, g_gpu.prev_vol_h);
        g_gpu.prev_vol_valid = 0;
    }
    if (g_gpu.prev_dragbox_valid) {
        int dx = g_gpu.prev_dragbox_x, dy = g_gpu.prev_dragbox_y;
        int dw = g_gpu.prev_dragbox_w, dh = g_gpu.prev_dragbox_h;
        if (dw > 0 && dh > 0) {
            (void)gpu_zero_rect(g_gpu.ui_surf, dx, dy, dw, 1);
            if (dh > 1) (void)gpu_zero_rect(g_gpu.ui_surf, dx, dy + dh - 1, dw, 1);
            if (dh > 2) {
                (void)gpu_zero_rect(g_gpu.ui_surf, dx, dy + 1, 1, dh - 2);
                if (dw > 1)
                    (void)gpu_zero_rect(g_gpu.ui_surf, dx + dw - 1, dy + 1, 1, dh - 2);
            }
        }
        g_gpu.prev_dragbox_valid = 0;
    }
    for (int i = 0; i < WM_GPU_MAX_WINDOWS; i++) {
        g_gpu.prev_title[i].valid = 0;
        g_gpu.prev_shadow[i].valid = 0;
    }
    g_gpu.prev_popup_count = 0;
    g_gpu.prev_valid = 0;
}

/* Smooth integer ARGB blend between normal and hover bead atlas bitmaps
 * (progress 0..4, matching the CPU theme_neko.c animation). */
static void gpu_blit_bead(uint32_t* strip, int sw, int sh_h,
                          int bx, int by, int kind, int active, int pressed,
                          int disabled, int progress) {
    uint32_t tmp[WM_THEME_BTN_SIZE * WM_THEME_BTN_SIZE];
    const uint32_t* bmp;
    if (disabled) {
        bmp = wm_theme_button_bitmap(kind, WM_THEME_BTN_DISABLED, 0);
    } else if (pressed) {
        bmp = wm_theme_button_bitmap(kind, WM_THEME_BTN_PRESSED, 1);
    } else if (progress > 0) {
        if (progress > 4) progress = 4;
        const uint32_t* n = wm_theme_button_bitmap(kind, WM_THEME_BTN_NORMAL, active);
        const uint32_t* h = wm_theme_button_bitmap(kind, WM_THEME_BTN_HOVER, 1);
        int w = progress;
        int total = WM_THEME_BTN_SIZE * WM_THEME_BTN_SIZE;
        for (int i = 0; i < total; i++) {
            uint32_t a = n[i], b = h[i];
            uint32_t oa = (((a >> 24) & 0xFFu) * (uint32_t)(4 - w) +
                           ((b >> 24) & 0xFFu) * (uint32_t)w + 2u) / 4u;
            uint32_t orr = (((a >> 16) & 0xFFu) * (uint32_t)(4 - w) +
                            ((b >> 16) & 0xFFu) * (uint32_t)w + 2u) / 4u;
            uint32_t og = (((a >> 8) & 0xFFu) * (uint32_t)(4 - w) +
                           ((b >> 8) & 0xFFu) * (uint32_t)w + 2u) / 4u;
            uint32_t ob = ((a & 0xFFu) * (uint32_t)(4 - w) +
                           (b & 0xFFu) * (uint32_t)w + 2u) / 4u;
            tmp[i] = (oa << 24) | (orr << 16) | (og << 8) | ob;
        }
        bmp = tmp;
    } else {
        bmp = wm_theme_button_bitmap(kind, WM_THEME_BTN_NORMAL, active);
    }
    gpu_overlay_bitmap(strip, sw, sw, sh_h, bx, by, bmp,
                       WM_THEME_BTN_SIZE, WM_THEME_BTN_SIZE);
}

static void gpu_render_title_strip(const wm_gpu_scene_t* sc,
                                   const wm_gpu_window_t* w,
                                   uint32_t* strip, int sw, int sh_h) {
    memset(strip, 0, (size_t)sw * (size_t)sh_h * 4u);
    int active = w->active ? 1 : 0;
    /* Bead buttons */
    if (!w->no_close) {
        int bx, by, kind;
        /* close */
        bx = w->btn_close_x - w->frame_x;
        by = w->btn_y - w->frame_y;
        gpu_blit_bead(strip, sw, sh_h, bx, by, WM_THEME_BTN_CLOSE, active,
                      w->close_pressed, 0, w->hover_anim[0]);
        /* zoom / restore */
        bx = w->btn_max_x - w->frame_x;
        by = w->btn_y - w->frame_y;
        if (w->can_maximize) {
            kind = w->maximized ? WM_THEME_BTN_RESTORE : WM_THEME_BTN_MAX;
            gpu_blit_bead(strip, sw, sh_h, bx, by, kind, active,
                          w->max_pressed, 0, w->hover_anim[2]);
        } else {
            kind = WM_THEME_BTN_MAX;
            gpu_blit_bead(strip, sw, sh_h, bx, by, kind, active, 0, 1, 0);
        }
        /* collapse */
        bx = w->btn_min_x - w->frame_x;
        by = w->btn_y - w->frame_y;
        gpu_blit_bead(strip, sw, sh_h, bx, by, WM_THEME_BTN_MIN, active,
                      w->min_pressed, 0, w->hover_anim[1]);
    }
    /* Title text: ClearType Bold + soft glow, clipped between buttons. */
    if (w->title && w->title[0] && sh_h > 4) {
        int size = sc->title_font_px > 0 ? sc->title_font_px : 13;
        uint32_t flags = FONT_FLAG_BOLD;
        if (screen_bpp >= 24) flags |= FONT_FLAG_CLEARTYPE;
        else flags |= FONT_FLAG_GRAYSCALE;
        int left = sc->corner_radius > 0 ? sc->corner_radius : 0;
        int right = sw - left;
        if (!w->no_close) {
            left = w->btn_close_x - w->frame_x + WM_THEME_BTN_SIZE + 4;
            right = w->btn_min_x - w->frame_x - 4;
        }
        int max_w = right - left;
        if (max_w < 16) { left = 2; right = sw - 2; max_w = sw - 4; }
        if (max_w > 0) {
            int tw = font_measure_text_ttf(w->title, size, flags);
            if (tw > max_w) tw = max_w;
            int tx = left + (max_w - tw) / 2;
            int ty = (sh_h - size) / 2;
            if (ty < 2) ty = 2;
            uint32_t color = active ? 0x001A1A24u : 0x006A6A78u;
            gpu_overlay_text(strip, sw, sw, sh_h, tx, ty, max_w, w->title,
                             color, size, flags, sc->title_glow ? 1 : 0);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Menubar tray icons: pixel-identical to the CPU draw_net_indicator() /      */
/* draw_volume_icon() shapes (and colours), rendered into the ARGB strip.     */
/* ------------------------------------------------------------------------- */

static uint32_t gpu_pal_color(int idx) {
    /* ui_compat.c palette32[0..15] (VGA palette). */
    static const uint32_t rgb[16] = {
        0x000000u, 0x000080u, 0x008000u, 0x008080u,
        0x800000u, 0x800080u, 0x804000u, 0xC0C0C0u,
        0x808080u, 0x0000FFu, 0x00FF00u, 0x00FFFFu,
        0xFF0000u, 0xFF00FFu, 0xFFFF00u, 0xFFFFFFu
    };
    return 0xFF000000u | rgb[idx & 15];
}

static void gpu_put_pal(uint32_t* strip, int sw, int sh, int x, int y, int idx) {
    if (x < 0 || y < 0 || x >= sw || y >= sh) return;
    strip[(size_t)y * (size_t)sw + (size_t)x] = gpu_pal_color(idx);
}

static void gpu_net_globe_strip(uint32_t* strip, int sw, int sh,
                                int cx, int cy, int r) {
    if (r < 2) return;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d = dx * dx + dy * dy;
            if (d <= r * r && d >= (r - 1) * (r - 1)) {
                gpu_put_pal(strip, sw, sh, cx + dx, cy + dy, 1);
            }
        }
    }
    for (int dx = -r + 1; dx <= r - 1; dx++) {
        if ((dx & 1) == 0) gpu_put_pal(strip, sw, sh, cx + dx, cy, 1);
        if (dx == 0) {
            for (int dy = -r + 1; dy <= r - 1; dy++) {
                gpu_put_pal(strip, sw, sh, cx, cy + dy, 1);
            }
        }
    }
}

static void gpu_draw_net_indicator(const wm_gpu_scene_t* sc, uint32_t* strip,
                                   int sw, int sh) {
    if (!sc->tray_net_present) return;
    int icon_x = sc->tray_net_x + (sc->tray_net_w - 20) / 2;
    int icon_y = sc->tray_net_y;

    if (sc->tray_net_type == NEKO_NET_IFACE_TYPE_WIFI) {
        if (sc->tray_net_link && sc->tray_net_wifi_enabled) {
            int level = 1;
            int32_t rssi = sc->tray_net_wifi_rssi;
            if (rssi >= -55) level = 4;
            else if (rssi >= -65) level = 3;
            else if (rssi >= -78) level = 2;
            for (int bar = 0; bar < 4; ++bar) {
                int bh = 4 + bar * 3;
                int bx = icon_x + bar * 4;
                int color = (bar < level) ? 10 : 8;
                for (int yy = 0; yy < bh; ++yy) {
                    for (int xx = 0; xx < 2; ++xx) {
                        gpu_put_pal(strip, sw, sh, bx + xx, icon_y + 15 - yy, color);
                    }
                }
            }
        } else {
            gpu_net_globe_strip(strip, sw, sh, icon_x + 8, icon_y + 7, 6);
            for (int i = 0; i < 5; i++) {
                gpu_put_pal(strip, sw, sh, icon_x + 13 + i, icon_y + 9 + i, 12);
                gpu_put_pal(strip, sw, sh, icon_x + 17 - i, icon_y + 9 + i, 12);
            }
        }
        return;
    }

    if (sc->tray_net_link) {
        /* Wired: computer (left) + link cable + globe (right). */
        for (int yy = 0; yy < 7; yy++) {
            for (int xx = 0; xx < 8; xx++) {
                if (yy == 0 || yy == 6 || xx == 0 || xx == 7) {
                    gpu_put_pal(strip, sw, sh, icon_x + 1 + xx, icon_y + 4 + yy, 0);
                }
            }
        }
        for (int xx = 3; xx < 7; xx++) gpu_put_pal(strip, sw, sh, icon_x + xx, icon_y + 11, 0);
        for (int xx = 4; xx < 6; xx++) gpu_put_pal(strip, sw, sh, icon_x + xx, icon_y + 12, 0);
        for (int xx = 9; xx <= 11; xx++) gpu_put_pal(strip, sw, sh, icon_x + xx, icon_y + 8, 10);
        int cx = icon_x + 15, cy = icon_y + 8;
        for (int dy = -4; dy <= 4; dy++) {
            for (int dx = -4; dx <= 4; dx++) {
                int d = dx * dx + dy * dy;
                if (d <= 16 && d >= 9) gpu_put_pal(strip, sw, sh, cx + dx, cy + dy, 1);
            }
        }
        for (int dx = -3; dx <= 3; dx++) gpu_put_pal(strip, sw, sh, cx + dx, cy, 1);
        for (int dy = -3; dy <= 3; dy++) gpu_put_pal(strip, sw, sh, cx, cy + dy, 1);
    } else {
        /* Globe + red cross: network present but not connected. */
        gpu_net_globe_strip(strip, sw, sh, icon_x + 8, icon_y + 7, 6);
        for (int i = 0; i < 5; i++) {
            gpu_put_pal(strip, sw, sh, icon_x + 13 + i, icon_y + 9 + i, 12);
            gpu_put_pal(strip, sw, sh, icon_x + 17 - i, icon_y + 9 + i, 12);
        }
    }
}

static void gpu_draw_volume_icon(const wm_gpu_scene_t* sc, uint32_t* strip,
                                 int sw, int sh) {
    int x = sc->tray_vol_x, y = sc->tray_vol_y;
    int muted = sc->tray_vol_muted;
    int volume = gpu_clamp_int(sc->tray_vol_level, 0, 100);
    for (int row = 0; row < 5; row++) {
        for (int column = 0; column <= row; column++) {
            gpu_put_pal(strip, sw, sh, x + 2 + column, y + 7 + row, 0);
            gpu_put_pal(strip, sw, sh, x + 2 + column, y + 7 - row, 0);
        }
    }
    for (int row = 3; row < 14; row++) {
        gpu_put_pal(strip, sw, sh, x + 5, y + row, 0);
        gpu_put_pal(strip, sw, sh, x + 6, y + row, 0);
    }
    if (!muted && volume > 0) {
        gpu_put_pal(strip, sw, sh, x + 9, y + 7, 0);
        gpu_put_pal(strip, sw, sh, x + 10, y + 8, 0);
        gpu_put_pal(strip, sw, sh, x + 10, y + 9, 0);
        gpu_put_pal(strip, sw, sh, x + 9, y + 10, 0);
    }
    if (!muted && volume > 35) {
        gpu_put_pal(strip, sw, sh, x + 12, y + 5, 0);
        gpu_put_pal(strip, sw, sh, x + 13, y + 6, 0);
        gpu_put_pal(strip, sw, sh, x + 14, y + 7, 0);
        gpu_put_pal(strip, sw, sh, x + 14, y + 8, 0);
        gpu_put_pal(strip, sw, sh, x + 14, y + 9, 0);
        gpu_put_pal(strip, sw, sh, x + 13, y + 10, 0);
        gpu_put_pal(strip, sw, sh, x + 12, y + 11, 0);
    }
    if (muted) {
        for (int offset = 0; offset < 8; offset++) {
            gpu_put_pal(strip, sw, sh, x + 9 + offset, y + 6 + offset, 4);
            gpu_put_pal(strip, sw, sh, x + 16 - offset, y + 6 + offset, 4);
        }
    }
}

/* Volume popup content (text, slider, mute button) uploaded as ARGB overlay.
 * The blurred glass panel itself is drawn by gpu_draw_frame(). */
static int gpu_build_volume_overlay(const wm_gpu_scene_t* sc) {
    if (!sc->vol_popup_open || sc->vol_w <= 0 || sc->vol_h <= 0) return 1;
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops || !g_gpu.strip) return 0;
    int w = sc->vol_w, h = sc->vol_h;
    if ((size_t)w * (size_t)h * 4u > g_gpu.strip_cap) return 0;
    uint32_t* strip = (uint32_t*)g_gpu.strip;
    memset(strip, 0, (size_t)w * (size_t)h * 4u);
    char txt[12];
    int volume = gpu_clamp_int(sc->vol_level, 0, 100);
    if (sc->vol_muted) {
        txt[0] = 'M'; txt[1] = 'U'; txt[2] = 'T'; txt[3] = 'E'; txt[4] = '\0';
    } else if (volume == 100) {
        txt[0] = '1'; txt[1] = '0'; txt[2] = '0'; txt[3] = '%'; txt[4] = '\0';
    } else {
        txt[0] = (char)('0' + volume / 10);
        txt[1] = (char)('0' + volume % 10);
        txt[2] = '%'; txt[3] = '\0';
    }
    int size = sc->menu_font_px > 0 ? sc->menu_font_px : 13;
    uint32_t flags = FONT_FLAG_NONE;
    if (screen_bpp >= 24) flags |= FONT_FLAG_CLEARTYPE;
    else flags |= FONT_FLAG_GRAYSCALE;
    gpu_overlay_text(strip, w, w, h, 13, 6, w - 16, txt, 0x001E1E28u, size, flags, 1);

    int track_x = 24, track_y = 28, track_w = 8, track_h = 78;
    int eff = sc->vol_muted ? 0 : volume;
    int thumb_y = track_y + track_h - 1 - (eff * (track_h - 1) + 50) / 100;
    gpu_overlay_rect(strip, w, w, h, track_x + 1, track_y, track_w - 2, track_h,
                     0x40000000u);
    gpu_overlay_rect(strip, w, w, h, track_x + 2, track_y + 1, track_w - 4,
                     track_h - 2, 0x50FFFFFFu);
    if (eff > 0) {
        int fill_top = thumb_y;
        if (fill_top < track_y + 1) fill_top = track_y + 1;
        int fill_h = (track_y + track_h - 1) - fill_top;
        if (fill_h > 0) {
            gpu_overlay_rect(strip, w, w, h, track_x + 2, fill_top, track_w - 4,
                             fill_h, 0xE03A86E8u);
        }
    }
    int ty0 = thumb_y - 4;
    if (ty0 < track_y) ty0 = track_y;
    if (ty0 + 9 > track_y + track_h) ty0 = track_y + track_h - 9;
    gpu_overlay_rect(strip, w, w, h, track_x - 5, ty0, track_w + 10, 9,
                     sc->vol_drag ? 0xF0FFFFFFu : 0xE0E8E8F2u);
    gpu_overlay_rect(strip, w, w, h, track_x - 5, ty0, track_w + 10, 1, 0x90FFFFFFu);
    gpu_overlay_rect(strip, w, w, h, track_x - 5, ty0 + 8, track_w + 10, 1, 0x40505060u);

    int bx = 5, by = 114;
    uint32_t border = 0xFF1A1A24u;
    uint32_t fill = sc->vol_muted ? 0xD0D87070u : 0xE8FFFFFFu;
    gpu_overlay_rect(strip, w, w, h, bx, by, 46, 22, border);
    gpu_overlay_rect(strip, w, w, h, bx + 1, by + 1, 44, 20, fill);
    const char* label = sc->vol_mute_label ? sc->vol_mute_label : "Mute";
    int lw = font_measure_text_ttf(label, 13, flags);
    int lx = bx + (46 - lw) / 2;
    gpu_overlay_text(strip, w, w, h, lx, by + 3, 46, label,
                     sc->vol_muted ? 0x00FFFFFFu : 0x001A1A24u, 13, flags, 0);

    if (!ops->surf_upload_rect(g_gpu.ui_surf, sc->vol_x, sc->vol_y, strip,
                               w * 4, w, h)) {
        return 0;
    }
    g_gpu.prev_vol_valid = 1;
    g_gpu.prev_vol_x = sc->vol_x;
    g_gpu.prev_vol_y = sc->vol_y;
    g_gpu.prev_vol_w = w;
    g_gpu.prev_vol_h = h;
    return 1;
}

/* "Outline only" window drag / resize rubber band.  The CPU path XOR-inverts
 * every other perimeter pixel of the backbuffer; with Tier 2 that buffer is
 * not scanned out, so the outline moved into the ui_surf overlay: an opaque
 * black/white marching-ants pattern (same (x+y)&1 cadence, always visible on
 * both bright and dark wallpapers).  Built per full frame because the wm
 * requests a full GPU frame whenever the box changes. */
static int gpu_build_dragbox_overlay(const wm_gpu_scene_t* sc) {
    if (!sc->dragbox_on) return 1;
    int bx = sc->dragbox_x, by = sc->dragbox_y;
    int bw = sc->dragbox_w, bh = sc->dragbox_h;
    if (bw <= 0 || bh <= 0) return 1;
    if (bx < 0 || by < 0 || bx + bw > g_gpu.surf_w || by + bh > g_gpu.surf_h)
        return 1;
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops || !g_gpu.strip) return 0;
    if ((size_t)bw * 4u > g_gpu.strip_cap) return 0;
    uint32_t* strip = (uint32_t*)g_gpu.strip;
    for (int i = 0; i < bw; i++) {
        strip[i] = (((bx + i + by) & 1) == 0) ? 0xFF000000u : 0xFFFFFFFFu;
    }
    if (!ops->surf_upload_rect(g_gpu.ui_surf, bx, by, strip, bw * 4, bw, 1))
        return 0;
    if (bh > 1) {
        int y2 = by + bh - 1;
        for (int i = 0; i < bw; i++) {
            strip[i] = (((bx + i + y2) & 1) == 0) ? 0xFF000000u : 0xFFFFFFFFu;
        }
        if (!ops->surf_upload_rect(g_gpu.ui_surf, bx, y2, strip, bw * 4, bw, 1))
            return 0;
    }
    if (bh > 2) {
        int n = bh - 2;
        for (int i = 0; i < n; i++) {
            strip[i] = (((bx + by + 1 + i) & 1) == 0) ? 0xFF000000u : 0xFFFFFFFFu;
        }
        if (!ops->surf_upload_rect(g_gpu.ui_surf, bx, by + 1, strip, 4, 1, n))
            return 0;
        if (bw > 1) {
            int x2 = bx + bw - 1;
            for (int i = 0; i < n; i++) {
                strip[i] = (((x2 + by + 1 + i) & 1) == 0) ? 0xFF000000u : 0xFFFFFFFFu;
            }
            if (!ops->surf_upload_rect(g_gpu.ui_surf, x2, by + 1, strip, 4, 1, n))
                return 0;
        }
    }
    g_gpu.prev_dragbox_valid = 1;
    g_gpu.prev_dragbox_x = bx;
    g_gpu.prev_dragbox_y = by;
    g_gpu.prev_dragbox_w = bw;
    g_gpu.prev_dragbox_h = bh;
    return 1;
}

static int gpu_build_overlays(const wm_gpu_scene_t* sc) {
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops || !g_gpu.strip) return 0;

    const int sw = sc->screen_w;
    const int sh = sc->screen_h;
    const int mb_h = sc->menubar_h;
    uint64_t menubar_sig = gpu_compute_menubar_sig(sc);
    int menubar_cached = (g_gpu.prev_valid && g_gpu.prev_menubar_sig_valid &&
                          g_gpu.prev_menubar_sig == menubar_sig &&
                          sc->menubar_visible && mb_h > 0 && mb_h < sh &&
                          g_gpu.prev_menubar_w == sw &&
                          g_gpu.prev_menubar_h == mb_h);
    gpu_clear_prev_overlays(menubar_cached);
    g_gpu.prev_valid = 1;

    /* ---- Menubar overlay strip (text, tray, hover highlights) ---- */
    if (!menubar_cached && sc->menubar_visible && mb_h > 0 && mb_h < sh) {
        if ((size_t)sw * (size_t)mb_h * 4u > g_gpu.strip_cap) return 0;
        uint32_t* strip = (uint32_t*)g_gpu.strip;
        memset(strip, 0, (size_t)sw * (size_t)mb_h * 4u);
        int menu_size = sc->menu_font_px > 0 ? sc->menu_font_px : 13;
        uint32_t mflags = FONT_FLAG_NONE;
        if (screen_bpp >= 24) mflags |= FONT_FLAG_CLEARTYPE;
        else mflags |= FONT_FLAG_GRAYSCALE;
        /* Menu hover highlight + labels */
        for (int i = 0; i < sc->menu_label_count; i++) {
            const wm_gpu_menu_label_t* ml = &sc->menu_labels[i];
            if (!ml->used || !ml->label) continue;
            if (ml->hovered && ml->hover_w > 0 && ml->hover_h > 0) {
                gpu_overlay_rect(strip, sw, sw, mb_h, ml->hover_x, ml->hover_y,
                                 ml->hover_w, ml->hover_h, 0x5978A0E6u);
            }
            uint32_t color = ml->hovered ? 0x00FFFFFFu :
                             (ml->enabled ? 0x001E1E28u : 0x008A8A94u);
            gpu_overlay_text(strip, sw, sw, mb_h, ml->text_x, ml->text_y, 0,
                             ml->label, color, menu_size, mflags, 0);
        }
        /* Neko rainbow logo: same 12x12 palette-index block the CPU menubar
         * draws at x=10..22 (palette 1..6: blue, green, teal, maroon,
         * purple, brown). */
        {
            static const uint32_t logo_rgb[6] = {
                0xFF000080u, 0xFF008000u, 0xFF008080u,
                0xFF800000u, 0xFF800080u, 0xFF804000u
            };
            int ly0 = (mb_h - 12) / 2;
            for (int yy = 0; yy < 12; yy++) {
                int idx = (((ly0 + yy) / 2) % 6);
                if (ly0 + yy < 0 || ly0 + yy >= mb_h) continue;
                gpu_overlay_rect(strip, sw, sw, mb_h, 10, ly0 + yy, 12, 1,
                                 logo_rgb[idx]);
            }
        }
        /* Fullscreen hint */
        if (sc->hint_text && sc->hint_text[0]) {
            gpu_overlay_text(strip, sw, sw, mb_h, sc->hint_x, sc->hint_y, 0,
                             sc->hint_text, 0x008A8A94u, menu_size, mflags, 0);
        }
        /* Clock */
        if (sc->clock_text[0]) {
            gpu_overlay_text(strip, sw, sw, mb_h, sc->clock_x, sc->clock_y, 0,
                             sc->clock_text, 0x001E1E28u, menu_size, mflags, 0);
        }
        /* Tray: wired/wireless network icon, IME pill, volume speaker.
         * The network and volume glyphs are pixel-identical to the CPU
         * draw_net_indicator()/draw_volume_icon() used by Neko Basic. */
        if (sc->tray_net_w > 0) gpu_draw_net_indicator(sc, strip, sw, mb_h);
        if (sc->tray_ime_w > 0) {
            int pill_h = 16;
            int pill_y = (mb_h - pill_h) / 2;
            if (pill_y < 2) pill_y = 2;
            int pill_x = sc->tray_ime_x + 2;
            int pill_w = sc->tray_ime_w - 4;
            if (pill_w < 24) { pill_x = sc->tray_ime_x; pill_w = sc->tray_ime_w; }
            uint32_t fill = sc->tray_ime_active ? 0xD83474D8u : 0x70FFFFFFu;
            uint32_t edge = sc->tray_ime_active ? 0x802054A8u : 0x38000000u;
            for (int py = 0; py < pill_h; py++) {
                int sy = pill_y + py;
                if (sy < 0 || sy >= mb_h) continue;
                for (int px = 0; px < pill_w; px++) {
                    int sx = pill_x + px;
                    if (sx < 0 || sx >= sw) continue;
                    int rx = (px < 3) ? px : ((pill_w - 1 - px < 3) ? (pill_w - 1 - px) : 3);
                    int ry = (py < 3) ? py : ((pill_h - 1 - py < 3) ? (pill_h - 1 - py) : 3);
                    if (rx + ry < 2) continue;
                    int is_e = (px == 0 || px == pill_w - 1 || py == 0 || py == pill_h - 1 || (rx + ry == 2));
                    gpu_argb_blend_pixel(&strip[sy * sw + sx], is_e ? edge : fill);
                }
            }
            const char* tag = sc->tray_ime_active ? "中" : "EN";
            uint32_t iflags = mflags | (sc->tray_ime_active ? FONT_FLAG_BOLD : 0u);
            int tw = font_measure_text_ttf(tag, 12, iflags);
            int tx = pill_x + (pill_w - tw) / 2;
            int ty = pill_y + (pill_h - 12) / 2 - 1;
            if (ty < pill_y) ty = pill_y;
            gpu_overlay_text(strip, sw, sw, mb_h, tx, ty, pill_w,
                             tag, sc->tray_ime_active ? 0x00FFFFFFu : 0x001E1E28u,
                             12, iflags, 0);
        }
        if (sc->tray_vol_w > 0) gpu_draw_volume_icon(sc, strip, sw, mb_h);
        if (!ops->surf_upload_rect(g_gpu.ui_surf, 0, 0, strip, sw * 4, sw, mb_h)) {
            return 0;
        }
        g_gpu.prev_menubar_w = sw;
        g_gpu.prev_menubar_h = mb_h;
        g_gpu.prev_menubar_sig = menubar_sig;
        g_gpu.prev_menubar_sig_valid = 1;
    }

    if (!gpu_build_volume_overlay(sc)) return 0;

    /* Opened-app notice (drawn below the menubar on the UI overlay). */
    if (sc->notice_text && sc->notice_text[0] && sc->notice_y >= 0 &&
        sc->notice_y + 22 <= sh && sc->notice_x >= 0 && sc->notice_x < sw) {
        int size = sc->menu_font_px > 0 ? sc->menu_font_px : 13;
        uint32_t flags = FONT_FLAG_NONE;
        if (screen_bpp >= 24) flags |= FONT_FLAG_CLEARTYPE;
        else flags |= FONT_FLAG_GRAYSCALE;
        int tw = font_measure_text_ttf(sc->notice_text, size, flags);
        if (tw > 0) {
            int nw = tw + 8;
            if (sc->notice_x + nw > sw) nw = sw - sc->notice_x;
            if (nw > 0 && (size_t)nw * 22u * 4u <= g_gpu.strip_cap) {
                uint32_t* strip = (uint32_t*)g_gpu.strip;
                memset(strip, 0, (size_t)nw * 22u * 4u);
                gpu_overlay_text(strip, nw, nw, 22, 4, 0, nw - 4,
                                 sc->notice_text, 0x001E1E28u, size, flags, 1);
                if (!ops->surf_upload_rect(g_gpu.ui_surf, sc->notice_x,
                                           sc->notice_y, strip, nw * 4, nw, 22)) {
                    return 0;
                }
                g_gpu.prev_notice_valid = 1;
                g_gpu.prev_notice_x = sc->notice_x;
                g_gpu.prev_notice_y = sc->notice_y;
                g_gpu.prev_notice_w = nw;
                g_gpu.prev_notice_h = 22;
            }
        }
    }

    /* ---- Per-window shadow + titlebar overlay ---- */
    for (int i = 0; i < sc->window_count && i < WM_GPU_MAX_WINDOWS; i++) {
        const wm_gpu_window_t* w = &sc->windows[i];
        if (!w->used || w->fullscreen) continue;
        if (w->frame_w <= 0 || w->frame_h <= 0) continue;
        if (sc->shadow_size > 0) {
            gpu_win_surf_t* sws = gpu_find_win_surf(w->win_id);
            if (!sws) {
                for (int k = 0; k < WM_GPU_MAX_WINDOWS; k++) {
                    if (!g_gpu.wins[k].used) { sws = &g_gpu.wins[k]; break; }
                }
                if (sws) {
                    memset(sws, 0, sizeof(*sws));
                    sws->used = 1;
                    sws->win_id = w->win_id;
                }
            }
            if (sws && !gpu_build_window_shadow(sws, w, sc->shadow_size)) return 0;
        }
        if (sc->titlebar_h > 0 && sc->titlebar_h < sh &&
            w->frame_w > 0 && w->frame_w <= sw) {
            size_t bytes = (size_t)w->frame_w * (size_t)sc->titlebar_h * 4u;
            if (bytes <= g_gpu.strip_cap) {
                /* Titlebar overlays live on a per-window ARGB surface and are
                 * composited in z-order right after their own window (see
                 * gpu_draw_frame), never on the top-most full-screen layer. */
                gpu_win_surf_t* ws = gpu_find_win_surf(w->win_id);
                if (!ws) {
                    for (int k = 0; k < WM_GPU_MAX_WINDOWS; k++) {
                        if (!g_gpu.wins[k].used) { ws = &g_gpu.wins[k]; break; }
                    }
                    if (ws) {
                        memset(ws, 0, sizeof(*ws));
                        ws->used = 1;
                        ws->win_id = w->win_id;
                    }
                }
                if (ws) {
                    uint64_t tsig = gpu_compute_title_sig(sc, w);
                    if (!ws->title_surf || ws->title_w != w->frame_w ||
                        ws->title_h != sc->titlebar_h) {
                        if (ws->title_surf) ops->surf_destroy(ws->title_surf);
                        ws->title_surf = 0;
                        ws->title_w = 0;
                        ws->title_h = 0;
                        ws->title_sig_valid = 0;
                        ws->title_surf = ops->surf_create(w->frame_w, sc->titlebar_h,
                                                          PDV_DWM_FMT_ARGB8888);
                        if (!ws->title_surf) return 0;
                        ws->title_w = w->frame_w;
                        ws->title_h = sc->titlebar_h;
                    }
                    if (!ws->title_sig_valid || ws->title_sig != tsig) {
                        gpu_render_title_strip(sc, w, (uint32_t*)g_gpu.strip,
                                               w->frame_w, sc->titlebar_h);
                        if (!ops->surf_upload_rect(ws->title_surf, 0, 0, g_gpu.strip,
                                                   w->frame_w * 4, w->frame_w,
                                                   sc->titlebar_h)) {
                            return 0;
                        }
                        ws->title_sig = tsig;
                        ws->title_sig_valid = 1;
                    }
                }
            }
        }
    }

    /* ---- Dropdown popup item overlay (glass body drawn by GPU) ---- */
    for (int p = 0; p < sc->popup_count && p < WM_GPU_MAX_POPUPS; p++) {
        const wm_gpu_popup_t* pop = &sc->popups[p];
        if (pop->w <= 0 || pop->h <= 0 || pop->x < 0 || pop->y < 0 ||
            pop->x + pop->w > sw || pop->y + pop->h > sh) {
            continue;
        }
        size_t bytes = (size_t)pop->w * (size_t)pop->h * 4u;
        if (bytes > g_gpu.strip_cap) continue;
        uint32_t* strip = (uint32_t*)g_gpu.strip;
        memset(strip, 0, bytes);
        int item_h = pop->item_h > 0 ? pop->item_h : 18;
        int size = sc->menu_font_px > 0 ? sc->menu_font_px : 13;
        uint32_t flags = FONT_FLAG_NONE;
        if (screen_bpp >= 24) flags |= FONT_FLAG_CLEARTYPE;
        else flags |= FONT_FLAG_GRAYSCALE;
        for (int it = 0; it < pop->item_count && it < WM_GPU_MAX_POPUP_ITEMS; it++) {
            int iy = pop->item_y - pop->y + it * item_h;
            if (pop->items[it].hovered) {
                gpu_overlay_rect(strip, pop->w, pop->w, pop->h,
                                 (pop->item_x - pop->x) - 4, iy - 1,
                                 pop->w - 6, item_h - 2, 0x5978A0E6u);
            }
            if (pop->items[it].label && pop->items[it].label[0]) {
                uint32_t color = pop->items[it].enabled ? 0x001E1E28u : 0x008A8A94u;
                gpu_overlay_text(strip, pop->w, pop->w, pop->h,
                                 pop->item_x - pop->x, iy, pop->w - 8,
                                 pop->items[it].label, color, size, flags, 0);
            }
        }
        if (!ops->surf_upload_rect(g_gpu.ui_surf, pop->x, pop->y, strip,
                                   pop->w * 4, pop->w, pop->h)) {
            return 0;
        }
        g_gpu.prev_popup_x[p] = pop->x;
        g_gpu.prev_popup_y[p] = pop->y;
        g_gpu.prev_popup_w[p] = pop->w;
        g_gpu.prev_popup_h[p] = pop->h;
    }
    g_gpu.prev_popup_count = sc->popup_count;
    if (!gpu_build_dragbox_overlay(sc)) return 0;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Single-frame GPU pipeline                                                 */
/* ------------------------------------------------------------------------- */

static int gpu_draw_frame(const wm_gpu_scene_t* sc) {
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops || !gpu_ops_usable(ops)) return 0;
    if (ops->has_faulted()) { gpu_degrade("DWM backend faulted"); return 0; }
    if (!ops->frame_begin()) { gpu_degrade("frame_begin failed"); return 0; }

    const int sw = sc->screen_w;
    const int sh = sc->screen_h;

    /* Step 2/3: background + desktop icon layer (avoid 3x full-screen overdraw:
     * icons_surf already contains the rendered background + icons). */
    if (sc->desktop_icons_active && g_gpu.have_icons && g_gpu.icons_surf) {
        ops->draw_quad_tex(g_gpu.icons_surf, 0, 0, sw, sh, 0, 0, sw, sh,
                           0xFFFFFFFFu, 0u);
    } else if (g_gpu.have_bg && g_gpu.bg_surf) {
        ops->draw_quad_tex(g_gpu.bg_surf, 0, 0, sw, sh, 0, 0, sw, sh,
                           0xFFFFFFFFu, 0u);
    } else {
        uint32_t desk = (sc->desktop_color & 0x00FFFFFFu) | 0xFF000000u;
        ops->draw_quad_solid(0, 0, sw, sh, desk);
    }

    /* Step 4: Z-order bottom-up windows.  Each window's shadow is drawn just
     * before the window itself (from its per-window shadow surface), so the
     * shadow falls on windows below in z-order instead of being hidden by
     * them (the old full-screen underlay was under every window). */
    for (int i = 0; i < sc->window_count && i < WM_GPU_MAX_WINDOWS; i++) {
        const wm_gpu_window_t* w = &sc->windows[i];
        if (!w->used) continue;
        gpu_win_surf_t* ws = gpu_find_win_surf(w->win_id);
        if (w->fullscreen) {
            /* Fullscreen opaque client: no glass; still GPU composed. */
            if (ws && ws->used && ws->valid && w->client_w > 0 && w->client_h > 0) {
                ops->draw_quad_tex(ws->surf, 0, 0, w->client_w, w->client_h,
                                   w->client_x, w->client_y,
                                   w->client_w, w->client_h, 0xFFFFFFFFu, 0u);
            }
            if (w->open_veil_alpha > 0 && w->client_w > 0 && w->client_h > 0) {
                ops->draw_quad_solid(w->client_x, w->client_y, w->client_w,
                                     w->client_h,
                                     ((uint32_t)w->open_veil_alpha << 24) |
                                     WM_GPU_ANIM_OPEN_RGB);
                uint32_t ba = (uint32_t)w->open_veil_alpha * 2u;
                if (ba > 255u) ba = 255u;
                ops->draw_quad_solid(w->client_x, w->client_y, w->client_w, 1,
                                     (ba << 24) | 0x00FFFFFFu);
                ops->draw_quad_solid(w->client_x, w->client_y + w->client_h - 1,
                                     w->client_w, 1,
                                     (ba << 24) | 0x00D8E0F0u);
            }
            continue;
        }
        if (ws && ws->shadow_surf && ws->shadow_w > 0 && ws->shadow_h > 0) {
            ops->draw_quad_tex(ws->shadow_surf, 0, 0, ws->shadow_w, ws->shadow_h,
                               w->frame_x - ws->shadow_sh, w->frame_y - ws->shadow_sh,
                               ws->shadow_w, ws->shadow_h, 0xFFFFFFFFu,
                               PDV_DWM_FLAG_ALPHA_BLEND);
        }
        /* Real-time blurred glass frame (titlebar 23px + 2px border) via
         * the driver 4-pass blur pipeline. */
        int alpha = cpu_glass_alpha((uint8_t)gpu_clamp_int(sc->glass_opacity, 0, 100),
                                    w->active ? 1 : 0);
        uint32_t tint = cpu_glass_tint(sc->glass_color, w->active ? 1 : 0);
        uint32_t tint_argb = ((uint32_t)alpha << 24) | (tint & 0x00FFFFFFu);
        uint8_t hl = sc->glass_highlight ? 102u : 0u;
        /* Real-time blurred glass only on the glass strips: titlebar 23px
         * (with top 5px corners) + 2px side/bottom borders.  The opaque
         * client area is never blurred (plan §7.4-4 "only the glass area"). */
        int tbh = sc->titlebar_h;
        if (tbh <= 0 || tbh > w->frame_h) tbh = w->frame_h;
        if (w->frame_w > 0 && tbh > 0) {
            ops->draw_crystal_glass(w->frame_x, w->frame_y, w->frame_w, tbh,
                                    sc->corner_radius, tint_argb, 8u, hl);
        }
        int bw = sc->border_w;
        int round_bot = (sc->corner_radius >= WM_THEME_CORNER_RADIUS_CRYSTAL);
        /* Render the 2px hairline side/bottom borders as translucent tinted
         * glass quads instead of running three extra 4-pass blur pipelines per
         * window (each 4-pass blur switches render targets 4 times and flushes
         * texture caches, yet is visually indistinguishable at 2px width). */
        if (!w->shaded && bw > 0 && w->frame_h > tbh) {
            int bot_trim = round_bot ? WM_THEME_CLIENT_CORNER_R : 0;
            int side_h = w->frame_h - tbh - bw - bot_trim;
            if (side_h > 0) {
                ops->draw_quad_solid(w->frame_x, w->frame_y + tbh, bw, side_h,
                                     tint_argb);
                ops->draw_quad_solid(w->frame_x + w->frame_w - bw,
                                     w->frame_y + tbh, bw, side_h, tint_argb);
            }
            if (round_bot && w->frame_w > bot_trim * 2) {
                ops->draw_quad_solid(w->frame_x + bot_trim,
                                     w->frame_y + w->frame_h - bw,
                                     w->frame_w - bot_trim * 2, bw, tint_argb);
            } else {
                ops->draw_quad_solid(w->frame_x, w->frame_y + w->frame_h - bw,
                                     w->frame_w, bw, tint_argb);
            }
        }
        if (!w->shaded && ws && ws->used && ws->valid &&
            w->client_w > 0 && w->client_h > 0) {
            ops->draw_quad_tex(ws->surf, 0, 0, w->client_w, w->client_h,
                               w->client_x, w->client_y, w->client_w,
                               w->client_h, 0xFFFFFFFFu,
                               round_bot ? PDV_DWM_FLAG_ALPHA_BLEND : 0u);
        }
        if (w->open_veil_alpha > 0 && w->frame_w > 0 && w->frame_h > 0) {
            ops->draw_quad_solid(w->frame_x, w->frame_y, w->frame_w, w->frame_h,
                                 ((uint32_t)w->open_veil_alpha << 24) |
                                 WM_GPU_ANIM_OPEN_RGB);
            uint32_t ba = (uint32_t)w->open_veil_alpha * 2u;
            if (ba > 255u) ba = 255u;
            ops->draw_quad_solid(w->frame_x, w->frame_y, w->frame_w, 1,
                                 (ba << 24) | 0x00FFFFFFu);
            ops->draw_quad_solid(w->frame_x, w->frame_y + w->frame_h - 1,
                                 w->frame_w, 1,
                                 (ba << 24) | 0x00D8E0F0u);
        }
        /* Titlebar text + glass beads belong to this window only and are
         * drawn here in z-order (after its glass/client), so lower windows'
         * titles can never leak over a window stacked above them. */
        if (ws && ws->title_surf && ws->title_w == w->frame_w &&
            ws->title_h == sc->titlebar_h) {
            ops->draw_quad_tex(ws->title_surf, 0, 0, ws->title_w, ws->title_h,
                               w->frame_x, w->frame_y, ws->title_w, ws->title_h,
                               0xFFFFFFFFu, PDV_DWM_FLAG_ALPHA_BLEND);
        }
    }

    /* Closing window ghosts: fading veil + top/bottom highlight bars. */
    for (int c = 0; c < sc->close_anim_count && c < WM_GPU_MAX_CLOSE_ANIMS; c++) {
        const wm_gpu_close_anim_t* ca = &sc->close_anims[c];
        if (!ca->active || ca->veil_alpha == 0 || ca->w <= 0 || ca->h <= 0) continue;
        ops->draw_quad_solid(ca->x, ca->y, ca->w, ca->h,
                             ((uint32_t)ca->veil_alpha << 24) | WM_GPU_ANIM_CLOSE_RGB);
        uint32_t ba = (uint32_t)ca->veil_alpha * 2u;
        if (ba > 255u) ba = 255u;
        ops->draw_quad_solid(ca->x, ca->y, ca->w, 1, (ba << 24) | 0x00FFFFFFu);
        ops->draw_quad_solid(ca->x, ca->y + ca->h - 1, ca->w, 1,
                             (ba << 24) | 0x00D8E0F0u);
    }

    /* Step 5: 24px menubar glass + highlight/separator lines */
    if (sc->menubar_visible && sc->menubar_h > 0) {
        int op = ((int)sc->glass_opacity * 80) / 100;
        op = gpu_clamp_int(op, 35, 100);
        int alpha = (op * 255) / 100;
        uint32_t tint = sc->glass_color & 0x00FFFFFFu;
        uint32_t tint_argb = ((uint32_t)alpha << 24) | tint;
        uint8_t hl = sc->glass_highlight ? 0x33u : 0u;
        ops->draw_crystal_glass(0, 0, sw, sc->menubar_h, 0, tint_argb, 8u, hl);
        if (sc->menubar_h >= 1) {
            ops->draw_quad_solid(0, sc->menubar_h - 1, sw, 1, 0x8CFFFFFFu);
        }
        if (sc->menubar_h < sh) {
            ops->draw_quad_solid(0, sc->menubar_h, sw, 1, 0x1F000000u);
        }
    }

    /* Step 5b: dropdown popup glass (opacity >= 80%) */
    for (int p = 0; p < sc->popup_count && p < WM_GPU_MAX_POPUPS; p++) {
        const wm_gpu_popup_t* pop = &sc->popups[p];
        if (pop->w <= 0 || pop->h <= 0) continue;
        int op = pop->opacity;
        op = gpu_clamp_int(op, 80, 100);
        int alpha = (op * 255) / 100;
        uint32_t tint = sc->glass_color & 0x00FFFFFFu;
        uint32_t tint_argb = ((uint32_t)alpha << 24) | tint;
        ops->draw_crystal_glass(pop->x, pop->y, pop->w, pop->h,
                                sc->corner_radius > 0 ? sc->corner_radius : 5,
                                tint_argb, 8u, 0u);
    }

    /* Step 4/5 overlay: title text/beads, menubar text/tray, menu items */
    /* Step 5c: volume popup glass (GPU path).  The content of the popup is
     * part of the ui_surf overlay uploaded by gpu_build_volume_overlay(). */
    if (sc->vol_popup_open && sc->vol_w > 0 && sc->vol_h > 0) {
        int op = gpu_clamp_int(sc->glass_opacity, 35, 100);
        int alpha = (op * 255) / 100;
        uint32_t tint_argb = ((uint32_t)alpha << 24) | (sc->glass_color & 0x00FFFFFFu);
        ops->draw_crystal_glass(sc->vol_x, sc->vol_y, sc->vol_w, sc->vol_h,
                                sc->corner_radius > 0 ? sc->corner_radius : 5,
                                tint_argb, 8u, 0u);
    }

    if (g_gpu.ui_surf) {
        ops->draw_quad_tex(g_gpu.ui_surf, 0, 0, sw, sh, 0, 0, sw, sh,
                           0xFFFFFFFFu, PDV_DWM_FLAG_ALPHA_BLEND);
    }
    /* Software cursor is the last overlay of the GPU frame: the SVGA3D STDU
     * scanout shows the Back RT, not the CPU backbuffer the legacy cursor
     * path draws into. */
    if (g_gpu.cursor_surf && g_gpu.cursor_visible && !ui_desktop_uses_hw_cursor()) {
        ops->draw_quad_tex(g_gpu.cursor_surf, 0, 0, CURSOR_W, CURSOR_H,
                           g_gpu.cursor_x, g_gpu.cursor_y, CURSOR_W, CURSOR_H,
                           0xFFFFFFFFu, PDV_DWM_FLAG_ALPHA_BLEND);
    }

    /* Step 6: VBlank / Fence flip */
    if (ops->has_faulted()) { gpu_degrade("fault during frame"); return 0; }
    if (!ops->frame_present(1)) { gpu_degrade("frame_present failed/timeout"); return 0; }
    if (ops->has_faulted()) { gpu_degrade("fault after present"); return 0; }
    g_gpu.presented_once = 1;
    return 1;
}

int wm_gpu_compositor_render(const wm_gpu_scene_t* sc) {
    if (!sc || sc->screen_w <= 0 || sc->screen_h <= 0 || sc->bpp != 32) return 0;
    if (!wm_gpu_compositor_is_ready()) return 0;
    if (g_gpu.suspend_pending) {
        g_gpu.suspend_pending = 0;
        gpu_destroy_fixed();
    }
    if (!gpu_ensure_fixed(sc->screen_w, sc->screen_h)) {
        gpu_degrade("GPU surface allocation failed");
        return 0;
    }
    /* Decide whether anything changed since the last presented frame. */
    int need = sc->full_redraw || !g_gpu.presented_once || !g_gpu.prev_valid ||
               g_gpu.force_full_next;
    if (g_gpu.cursor_visible != g_gpu.cursor_shown_visible ||
        (g_gpu.cursor_visible &&
         (g_gpu.cursor_x != g_gpu.cursor_shown_x ||
          g_gpu.cursor_y != g_gpu.cursor_shown_y))) {
        need = 1;
    }
    if (!need) {
        for (int k = 0; k < sc->window_count; k++) {
            const wm_gpu_window_t* w = &sc->windows[k];
            if (!w->used || w->client_w <= 0 || w->client_h <= 0) continue;
            if (w->dirty_w > 0 && w->dirty_h > 0) { need = 1; break; }
            gpu_win_surf_t* ws = gpu_find_win_surf(w->win_id);
            if (!ws || !ws->used || ws->w != w->client_w || ws->h != w->client_h ||
                ws->token != w->canvas_token) {
                need = 1;
                break;
            }
        }
    }
    if (!need) return 1;
    if (!gpu_sync_windows(sc)) {
        gpu_degrade("window surface/upload failed");
        return 0;
    }
    if (sc->full_redraw || !g_gpu.prev_valid || g_gpu.force_full_next) {
        if (!gpu_build_overlays(sc)) {
            gpu_degrade("overlay upload failed");
            return 0;
        }
        g_gpu.force_full_next = 0;
    }
    if (!gpu_draw_frame(sc)) return 0;
    g_gpu.cursor_shown_x = g_gpu.cursor_x;
    g_gpu.cursor_shown_y = g_gpu.cursor_y;
    g_gpu.cursor_shown_visible = g_gpu.cursor_visible;
    return 1;
}

int wm_gpu_compositor_present_cpu_frame(const uint8_t* pixels, int w, int h,
                                        int pitch) {
    if (!pixels || w <= 0 || h <= 0 || pitch < w * 4) return 0;
    if (!wm_gpu_compositor_is_ready()) return 0;
    if (!gpu_ensure_fixed(w, h)) {
        gpu_degrade("surface allocation failed (cpu frame)");
        return 0;
    }
    const pdv_dwm_ops_t* ops = gpu_ops();
    if (!ops) return 0;
    if (ops->has_faulted()) { gpu_degrade("DWM backend faulted"); return 0; }
    if (!ops->frame_begin()) { gpu_degrade("frame_begin failed"); return 0; }
    if (!ops->surf_upload_rect(g_gpu.bg_surf, 0, 0, pixels, pitch, w, h)) {
        gpu_degrade("cpu frame upload failed");
        return 0;
    }
    /* bg_surf now holds a full CPU-rendered frame; keep desktop layers
     * invalid so the next GPU frame re-uploads background/icons. */
    g_gpu.have_bg = 0;
    g_gpu.have_icons = 0;
    g_gpu.icons_active = 0;
    ops->draw_quad_solid(0, 0, w, h, 0xFF000000u);
    ops->draw_quad_tex(g_gpu.bg_surf, 0, 0, w, h, 0, 0, w, h, 0xFFFFFFFFu, 0u);
    if (ops->has_faulted()) { gpu_degrade("fault during cpu frame"); return 0; }
    if (g_gpu.cursor_surf && g_gpu.cursor_visible && !ui_desktop_uses_hw_cursor()) {
        ops->draw_quad_tex(g_gpu.cursor_surf, 0, 0, CURSOR_W, CURSOR_H,
                           g_gpu.cursor_x, g_gpu.cursor_y, CURSOR_W, CURSOR_H,
                           0xFFFFFFFFu, PDV_DWM_FLAG_ALPHA_BLEND);
    }
    if (!ops->frame_present(1)) { gpu_degrade("frame_present failed/timeout"); return 0; }
    g_gpu.cursor_shown_x = g_gpu.cursor_x;
    g_gpu.cursor_shown_y = g_gpu.cursor_y;
    g_gpu.cursor_shown_visible = g_gpu.cursor_visible;
    g_gpu.presented_once = 1;
    g_gpu.force_full_next = 1;
    return 1;
}
