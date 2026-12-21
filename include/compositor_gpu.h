#ifndef COMPOSITOR_GPU_H
#define COMPOSITOR_GPU_H

#include <stdint.h>
#include "../sdk/ddk/include/pdv/ddk.h"

/*
 * Tier 2 Neko Crystal GPU compositor (Neko Crystal plan §7.4-4, Phase 6).
 *
 * Pure integer Ring 0 code (built with -mgeneral-regs-only).  The compositor
 * owns the GPU redirected surfaces (wallpaper, desktop icon layer, up to 32
 * window client surfaces plus shadow / UI overlay surfaces), drives the
 * per-frame DDK pdv_dwm_ops_t pipeline and performs the hot-degrade loop back
 * to the Tier 1 CPU Neko Basic compositor on any fault or timeout.
 */

#define WM_GPU_MAX_WINDOWS     32
#define WM_GPU_MAX_MENU_LABELS 8
#define WM_GPU_MAX_POPUPS      2
#define WM_GPU_MAX_POPUP_ITEMS 16
#define WM_GPU_MAX_CLOSE_ANIMS 4

/* Window open/close transition veil colours (pure integer fade). */
#define WM_GPU_ANIM_OPEN_RGB   0x0032405Au
#define WM_GPU_ANIM_CLOSE_RGB  0x0032405Au

typedef struct {
    int active;
    int x, y, w, h;
    uint8_t veil_alpha;
} wm_gpu_close_anim_t;

typedef struct {
    int used;
    int win_id;
    const char* title;
    /* Frame geometry in screen coordinates. */
    int frame_x, frame_y, frame_w, frame_h;
    /* Client geometry in screen coordinates. */
    int client_x, client_y, client_w, client_h;
    int shaded;
    int fullscreen;
    int active;
    int maximized;
    int can_maximize;
    int no_close;
    int hover_btn;
    int close_pressed, min_pressed, max_pressed;
    /* Smooth glass-bead hover progress 0..4 (close, collapse, zoom). */
    int hover_anim[3];
    /* Window open fade veil alpha 0..255 (0 = no animation). */
    int open_veil_alpha;
    /* Button positions in screen coordinates (same convention as
     * wm_neko_frame_t used by the CPU trail drawing path). */
    int btn_close_x, btn_min_x, btn_max_x, btn_y;
    /* Client canvas.  PXE_CANVAS_RGB32 uploads directly; PXE_CANVAS_RGB565 is
     * converted through the compositor strip buffer. */
    int format;
    const uint8_t* pixels;
    int pixels_pitch;
    uint32_t canvas_token;
    /* Pending dirty rect in client coordinates (w <= 0 => full upload). */
    int dirty_x, dirty_y, dirty_w, dirty_h;
    int title_dirty;
} wm_gpu_window_t;

typedef struct {
    int used;
    const char* label;
    int text_x, text_y;
    int hover_x, hover_y, hover_w, hover_h;
    int hovered;
    int enabled;
} wm_gpu_menu_label_t;

typedef struct {
    int x, y, w, h;
    int item_x, item_y, item_h;
    int item_count;
    struct {
        const char* label;
        int enabled;
        int hovered;
    } items[WM_GPU_MAX_POPUP_ITEMS];
    int opacity;
} wm_gpu_popup_t;

typedef struct {
    int screen_w, screen_h, bpp;
    int full_redraw;
    int menubar_visible;
    int menubar_h;
    int title_font_px;
    int menu_font_px;
    int title_glow;
    int shadow_size;
    int corner_radius;
    int titlebar_h;
    int border_w;
    uint32_t glass_color;
    int glass_opacity;
    int glass_highlight;
    uint32_t desktop_color;
    int desktop_icons_active;
    int menu_label_count;
    wm_gpu_menu_label_t menu_labels[WM_GPU_MAX_MENU_LABELS];
    int popup_count;
    wm_gpu_popup_t popups[WM_GPU_MAX_POPUPS];
    int clock_x, clock_y;
    char clock_text[32];
    int tray_vol_x, tray_vol_y, tray_vol_w, tray_vol_muted, tray_vol_level;
    int tray_net_x, tray_net_y, tray_net_w, tray_net_present, tray_net_link;
    /* Wired vs wireless tray icon selection (same logic as the CPU menubar):
     * Ethernet = computer + cable + globe / globe+X, Wi-Fi = signal bars
     * (connected) or globe + red X (radio off/disconnected). */
    int tray_net_type;
    int tray_net_wifi_enabled;
    int tray_net_wifi_rssi;
    int tray_ime_x, tray_ime_y, tray_ime_w, tray_ime_active;
    int hint_x, hint_y;
    const char* hint_text;
    int notice_x, notice_y;
    const char* notice_text;
    /* Volume popup (top-bar tray): real-time blurred panel + ARGB controls,
     * rendered by the GPU pipeline instead of forcing a CPU Tier 1 frame. */
    int vol_popup_open;
    int vol_x, vol_y, vol_w, vol_h;
    int vol_level, vol_muted, vol_drag;
    const char* vol_mute_label;
    /* Rubber-band outline for "outline only" window drag / resize. */
    int dragbox_on;
    int dragbox_x, dragbox_y, dragbox_w, dragbox_h;
    int close_anim_count;
    wm_gpu_close_anim_t close_anims[WM_GPU_MAX_CLOSE_ANIMS];
    int window_count;
    wm_gpu_window_t windows[WM_GPU_MAX_WINDOWS];
} wm_gpu_scene_t;

/* Capability negotiation query used by wm_theme_negotiate(): GPU DWM ops
 * present, self-test PASS (DWM_BLUR advertised), not faulted and 32bpp. */
int  wm_gpu_compositor_is_ready(void);

/* True while Tier 2 Crystal is active and the GPU compositor is usable. */
int  wm_gpu_compositor_is_active(void);

/* Lifecycle: reset at wm_init; suspend (release GPU surfaces) when leaving
 * Tier 2; called on resolution/colour-depth changes. */
void wm_gpu_compositor_init(void);
void wm_gpu_compositor_suspend(void);
void wm_gpu_compositor_on_mode_change(int w, int h, int bpp);
/* Process deferred surface teardown at a safe compositor frame boundary. */
void wm_gpu_compositor_service(void);

/* Full-screen desktop layers rendered by the shell into the CPU backbuffer
 * and uploaded to their GPU surfaces (only when their signatures change). */
int  wm_gpu_compositor_upload_background(const uint8_t* pixels, int w, int h,
                                         int pitch);
int  wm_gpu_compositor_upload_icons(const uint8_t* pixels, int w, int h,
                                    int pitch);

/* Render + present one GPU frame.  Returns 1 when the frame was presented to
 * the GPU scanout, 0 when the caller must fall back to the CPU Tier 1 path
 * for this frame (hot degrade or GPU unavailable). */
int  wm_gpu_compositor_render(const wm_gpu_scene_t* scene);

/* Present a complete CPU-rendered frame through the GPU primary surface
 * (used for modal/dialog/unsupported-format frames while Crystal stays the
 * active tier, so the GPU scanout keeps showing the desktop). */
int  wm_gpu_compositor_present_cpu_frame(const uint8_t* pixels, int w, int h,
                                         int pitch);

/* Software cursor owned by the GPU compositor.  Returns 1 when the cursor
 * position/visibility changed and the caller should schedule a GPU frame. */
int  wm_gpu_compositor_set_cursor(int x, int y, int visible);

/* Implemented in wm/wm.c: non-blocking top system notification banner. */
void wm_notify_gpu_degrade(const char* reason);

/* Implemented in wm/theme.c: hot-degrade active tier to Basic while keeping
 * pref_tier = Crystal and rebuilding the offline blur cache. */
void wm_theme_gpu_fault_fallback(void);

#endif /* COMPOSITOR_GPU_H */
