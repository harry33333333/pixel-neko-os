// wm.c - 完整版（含文件管理器）
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "wm.h"
static int in_cl(int mx, int my, int cx, int cy);
static int in_mi(int mx, int my, int cx, int cy);
static int in_mx(int mx, int my, int cx, int cy);
static int rs_dir(int mx, int my, int wx, int wy, int ww, int wh);
static int top_visible_win_id(void);
static void get_win_geom(int id, int* rx, int* ry, int* rw, int* rh, int* vis, int* min);
#include "font.h"
#include "utf8.h"
#include "version.h"
#include "port.h"
#include "audio.h"
#include "wallpaper.h"
#include "wm_theme.h"
#include "wm_theme_assets.h"
#include "compositor_cpu.h"
#include "compositor_gpu.h"
#include "wm_theme_neko.h"
#include "image_dec.h"
#include "log.h"
#include "limine.h"

#if defined(__has_include)
#if __has_include("sys_sound.h")
#include "sys_sound.h"
#define WM_HAVE_SYS_SOUND_H 1
#endif
#endif
#ifndef WM_HAVE_SYS_SOUND_H
void sys_sound_on_theme_commit(const pxe_theme_desc_t* desc);
void sys_sound_on_first_frame(void);
void sys_sound_poll(void);
#endif
#include "speaker.h"
#include "input.h"
#include "keyboard.h"
#include "mm.h"
#include "pmm.h"
#include "vmm.h"
#include "process.h"
#include "scheduler.h"
#include "neko_abi.h"
#include "pxe.h"
#include "net.h"
#include "string.h"
#include "power.h"
#include "vfs.h"
#include "cpu.h"
#include "ui_compat.h"
#include "part.h"
#include "desktop.h"
#include "settings.h"
#include "ime.h"

#define WM_TR(zh, en) (settings_is_language_zh() ? (zh) : (en))

extern int total_ram_mb;
extern int usable_ram_mb;

int redraw = 0;
static int need_mr = 0;

// Opened message for visual confirmation when an app is opened
static char opened_msg[48] = "";
static int opened_msg_timer = 0; // ticks

/* Phase 6: non-blocking top system notification banner for GPU hot-degrade. */
static char g_gpu_banner[96] = "";
static int g_gpu_banner_timer = 0;
/* Pending client-content update collected while the GPU compositor is active. */
static volatile int g_gpu_client_dirty = 0;
/* Last rubber-band drag/resize outline handed to the Tier 2 GPU compositor
 * (the legacy path XOR-draws it into the CPU backbuffer, which is not
 * scanned out while the GPU compositor owns the STDU surface). */
static int g_gpu_dragbox_on = 0;
static int g_gpu_dragbox_x = 0, g_gpu_dragbox_y = 0;
static int g_gpu_dragbox_w = 0, g_gpu_dragbox_h = 0;

static void show_opened(const char* name)
{
    int i=0;
    while(name[i] && i < (int)sizeof(opened_msg)-1) { opened_msg[i] = name[i]; i++; }
    opened_msg[i] = 0;
    opened_msg_timer = 120; // show for ~120 ticks
    redraw = 1; need_mr = 1;
}

static int icon_dragging = -1;
static int icon_drag_ox = 0, icon_drag_oy = 0;
static int icon_drag_active = 0, icon_drag_bx = 0, icon_drag_by = 0;
static int icon_pressed = -1;
static int icon_press_ox = 0, icon_press_oy = 0;
static int icon_press_moved = 0;
static int menu_open = 0, menu_index = -1;
extern volatile int global_tick;
static int input_event_tick = -1;
static int g_net_hover = 0;
static int g_net_last_present = -1;
static int g_net_last_link = -1;
static int g_net_last_zh = -1;
static uint32_t g_net_last_ip = 0;
static int last_click_icon = -1, last_s = -1;
static int desktop_menu_mode;
static int desktop_menu_item = -1;
static int desktop_menu_x;
static int desktop_menu_y;
static void draw_desktop_context_menu(unsigned char* v);
static void draw_desktop_rename_dialog(unsigned char* v);
// Track previous click release for double-click timing (separate from visual selection)
static int last_click_icon_prev = -1, last_click_time_prev = 0;

#define WM_LEGACY_COUNT 0
#define WM_DYN_MAX      32
#define WM_DYN_BASE     100
#define WM_Z_COUNT      (WM_LEGACY_COUNT + WM_DYN_MAX)
#define WM_EV_QUEUE_CAP 64

typedef struct {
    bool            used;
    int             win_id;
    uint32_t        owner_pid;
    int             x, y;
    int             client_w;
    int             client_h;
    int             min_w;
    int             min_h;
    int             alloc_stride;
    int             alloc_h;
    int             pitch;
    uint32_t        format;
    uint32_t        flags;
    int             shaded;
    uint8_t         win_state;      /* PXE_WIN_STATE_* */
    uint8_t         restore_shaded;
    uint8_t         pre_fs_state;   /* state before entering fullscreen */
    int             restore_x;
    int             restore_y;
    int             restore_w;
    int             restore_h;
    char            title[48];
    phys_addr_t     canvas_phys;
    size_t          canvas_pages;
    void*           canvas_kvirt;
    uint64_t        canvas_uvirt;
    uint32_t        buf_count;
    uint32_t        front_buf;
    uint32_t        back_buf;
    size_t          slot_bytes;
    bool            has_menu;
    pxe_menu_bar_t  menu_bar;
    bool            present_dirty;
    int             dirty_rx;
    int             dirty_ry;
    int             dirty_rw;
    int             dirty_rh;
    uint32_t        open_anim_start; /* tick when the open fade started (0=none) */
    uint32_t        open_anim_create_tick; /* tick at window creation (timeout guard) */
    uint8_t         open_anim_pending;     /* waiting for first frame present */
    uint8_t         hover_anim[3];   /* 0..4 smooth bead hover progress */
    uint8_t         hide_cursor;     /* 1 = hide OS pointer over client area */
    uint32_t        create_seq;      /* unique per window instance (GPU token) */
    pxe_event_t     ev_queue[WM_EV_QUEUE_CAP];
    int             ev_head;
    int             ev_tail;
    int             ev_count;
} wm_dyn_win_t;

static wm_dyn_win_t g_dyn_wins[WM_DYN_MAX];
static volatile int g_pxe_present_dirty = 0;
/* Set by a mouse-button edge and consumed by the next window present.  A
 * post-click app repaint used to take the incremental direct-scanout path;
 * forcing one full composite guarantees the first click's visual result is
 * visible even when the scanout backend was just recovering from a fault. */
static volatile int g_click_full_refresh_pending = 0;
static volatile int g_pxe_layout_dirty = 0;
static int g_fs_menubar_reveal = 0;
/* Geometry generation: bumped whenever window geometry / Z-order changes so
 * compositor_cpu.c can reuse cached occluder spans. */
static volatile uint32_t g_geom_generation = 1;
/* Last pointer position (for menubar/button hover states) and hovered title
 * bar bead: 0 none, 1 close, 2 collapse, 3 zoom. */
static int g_mouse_x = -1;
static int g_mouse_y = -1;
static int g_hover_btn_win = -1;
static int g_hover_btn = 0;
static int g_hover_icon = -1;
static int in_icon(int mx, int my, int i);
static int g_first_frame_drawn = 0;
static int g_first_frame_notified = 0;

#define WM_ANIM_TICKS        15   /* ~150 ms at the 100 Hz tick */
#define WM_HOVER_ANIM_MAX    4    /* 4 animation steps */
#define WM_CLOSE_ANIM_MAX    4
typedef struct {
    int active;
    int x, y, w, h;
    uint32_t start;
} wm_close_anim_t;
static wm_close_anim_t g_close_anims[WM_CLOSE_ANIM_MAX];
static uint32_t g_win_create_seq = 0;

static inline int wm_is_neko_theme(void);

static int wm_theme_safe_flag(void) {
    return (ui_install_mode_requested() || wm_theme_safe_mode_requested()) ? 1 : 0;
}

/* Window open/close and bead hover animations: Neko Basic / Crystal only,
 * skipped in Classic, safe mode and installer mode.  Pure integer ticks. */
static inline int wm_animations_enabled(void) {
    return wm_is_neko_theme() && !ui_install_mode_requested() &&
           !wm_theme_safe_mode_requested();
}

static inline uint32_t wm_anim_now(void) {
    return global_tick > 0 ? (uint32_t)global_tick : 1u;
}

static int wm_open_veil_alpha(const wm_dyn_win_t* dw) {
    if (!dw || !wm_animations_enabled()) return 0;
    if (dw->open_anim_pending && !dw->open_anim_start) return 120;
    if (!dw->open_anim_start) return 0;
    uint32_t now = wm_anim_now();
    uint32_t elapsed = now >= dw->open_anim_start ? now - dw->open_anim_start : 0;
    if (elapsed >= WM_ANIM_TICKS) return 0;
    int alpha = (int)((WM_ANIM_TICKS - elapsed) * 120u / WM_ANIM_TICKS);
    return alpha > 0 ? alpha : 0;
}

static int wm_close_anim_alpha(const wm_close_anim_t* a) {
    if (!a || !a->active || !wm_animations_enabled()) return 0;
    uint32_t now = wm_anim_now();
    uint32_t elapsed = now >= a->start ? now - a->start : 0;
    if (elapsed >= WM_ANIM_TICKS) return 0;
    int alpha = (int)((WM_ANIM_TICKS - elapsed) * 120u / WM_ANIM_TICKS);
    return alpha > 0 ? alpha : 0;
}

static void wm_close_anim_push(int x, int y, int w, int h) {
    if (!wm_animations_enabled() || w <= 0 || h <= 0) return;
    int slot = -1;
    for (int i = 0; i < WM_CLOSE_ANIM_MAX; i++) {
        if (!g_close_anims[i].active) { slot = i; break; }
    }
    if (slot < 0) {
        /* Replace the oldest ghosting rectangle. */
        slot = 0;
        for (int i = 1; i < WM_CLOSE_ANIM_MAX; i++) {
            if (g_close_anims[i].start < g_close_anims[slot].start) slot = i;
        }
    }
    g_close_anims[slot].active = 1;
    g_close_anims[slot].x = x;
    g_close_anims[slot].y = y;
    g_close_anims[slot].w = w;
    g_close_anims[slot].h = h;
    g_close_anims[slot].start = wm_anim_now();
}

static inline void wm_bump_geom_generation(void) {
    g_geom_generation++;
    if (g_geom_generation == 0) g_geom_generation = 1;
    cpu_compositor_reset_cache();
}
static inline int wm_is_neko_theme(void) {
    return g_theme.tier != WM_THEME_CLASSIC;
}

static inline int win_is_fullscreen(const wm_dyn_win_t* dw) {
    return dw && dw->win_state == PXE_WIN_STATE_FULLSCREEN;
}
static inline int win_is_maximized(const wm_dyn_win_t* dw) {
    return dw && dw->win_state == PXE_WIN_STATE_MAXIMIZED;
}
/* ---- Theme-driven window frame geometry (wm_theme_metrics_t) ----
 * Every window/titlebar/menubar constant below is derived from g_theme so
 * Classic keeps its historic pixel geometry while Neko Basic / Crystal share
 * identical client rectangles (Phase 3 switches the default tier). */
static inline int win_frame_w(int client_w) {
    return client_w + 2 * g_theme.border_w;
}
static inline int win_frame_h(int client_h) {
    return client_h + g_theme.titlebar_h + g_theme.border_w;
}
static inline int win_shaded_h(void) {
    return win_frame_h(0);
}
/* Title-bar buttons: btn_size x btn_size hit boxes inset by btn_margin.
 * Classic (btn_size 12, btn_margin 4, btn_gap 4) keeps the historic Mac
 * Platinum positions: close at wx+4, collapse at ww-16, zoom at ww-30. */
/* Classic boxes keep a 2px inter-box gap inside the btn_gap metric; the
 * same derivation keeps the pinstripe guard and button boxes in sync. */
#define WM_TITLE_BTN_GAP_INSET 2
static inline int win_btn_close_x(int wx) {
    return wx + g_theme.btn_margin;
}
static inline int win_btn_min_x(int wx, int ww) {
    if (wm_is_neko_theme()) {
        /* Neko (§3.4): zoom is the outermost right bead, collapse sits left. */
        return wx + ww - g_theme.btn_margin - g_theme.btn_size * 2 - g_theme.btn_gap;
    }
    return wx + ww - g_theme.btn_margin - g_theme.btn_size;
}
static inline int win_btn_max_x(int wx, int ww) {
    if (wm_is_neko_theme()) {
        return wx + ww - g_theme.btn_margin - g_theme.btn_size;
    }
    /* Gap between the two right-hand hit boxes: btn_gap - 2 (Classic: 14px
     * pitch -> ww-30 / ww-16). */
    int gap = g_theme.btn_gap - WM_TITLE_BTN_GAP_INSET;
    if (gap < 0) gap = 0;
    return win_btn_min_x(wx, ww) - g_theme.btn_size - gap;
}
static inline int win_btn_draw_y(int wy) {
    int draw_size = wm_is_neko_theme() ? g_theme.btn_size : (g_theme.btn_size - 1);
    if (draw_size < 1) draw_size = 1;
    return wy + (g_theme.titlebar_h - draw_size) / 2;
}
/* Hit boxes are vertically aligned with the drawn button boxes so the
 * visible glyph of every title-bar button is fully clickable (Classic: wy+4,
 * Neko 23/14: wy+5). */
static inline int win_btn_hit_y(int wy) {
    return win_btn_draw_y(wy);
}
static inline void win_client_origin(const wm_dyn_win_t* dw, int* cx, int* cy) {
    if (win_is_fullscreen(dw)) {
        if (cx) *cx = dw->x;
        if (cy) *cy = dw->y;
    } else {
        if (cx) *cx = dw->x + g_theme.border_w;
        if (cy) *cy = dw->y + g_theme.titlebar_h;
    }
}
static inline int win_can_maximize(const wm_dyn_win_t* dw) {
    return dw && (dw->flags & PXE_WIN_RESIZABLE) &&
           !(dw->flags & PXE_WIN_NO_MAXIMIZE);
}
static inline int win_can_fullscreen(const wm_dyn_win_t* dw) {
    return dw && (dw->flags & PXE_WIN_ALLOW_FULLSCREEN) &&
           !(dw->flags & PXE_WIN_NO_CLOSE);
}
static wm_dyn_win_t* top_fullscreen_win(void) {
    int id = top_visible_win_id();
    if (id >= WM_DYN_BASE && id < WM_DYN_BASE + WM_DYN_MAX) {
        wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
        if (dw->used && !dw->shaded && win_is_fullscreen(dw)) return dw;
    }
    return NULL;
}
static int wm_menubar_visible(void) {
    return desktop_shell_is_active() &&
           (!top_fullscreen_win() || g_fs_menubar_reveal || menu_open);
}

#define WM_DIRTY_RECT_CAP 32
typedef struct {
    int x, y, w, h;
} wm_dirty_rect_t;
static wm_dirty_rect_t g_dirty_rects[WM_DIRTY_RECT_CAP];
static int g_dirty_rect_count = 0;

static void wm_push_dirty_rect(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > screen_w) w = screen_w - x;
    if (y + h > screen_h) h = screen_h - y;
    if (w <= 0 || h <= 0) return;
    if (g_dirty_rect_count < WM_DIRTY_RECT_CAP) {
        g_dirty_rects[g_dirty_rect_count].x = x;
        g_dirty_rects[g_dirty_rect_count].y = y;
        g_dirty_rects[g_dirty_rect_count].w = w;
        g_dirty_rects[g_dirty_rect_count].h = h;
        g_dirty_rect_count++;
    } else {
        redraw = 1;
        need_mr = 1;
    }
}

int wm_pop_dirty_rect(int* x, int* y, int* w, int* h) {
    if (g_dirty_rect_count <= 0) return 0;
    g_dirty_rect_count--;
    if (x) *x = g_dirty_rects[g_dirty_rect_count].x;
    if (y) *y = g_dirty_rects[g_dirty_rect_count].y;
    if (w) *w = g_dirty_rects[g_dirty_rect_count].w;
    if (h) *h = g_dirty_rects[g_dirty_rect_count].h;
    return 1;
}
static int g_pxe_capture_win = -1;
static int g_last_pxe_mx = -1;
static int g_last_pxe_my = -1;
static int g_last_title_click_win = -1;
static int g_last_title_click_tick = 0;

/* Crash Bomb Dialog State */
static volatile int crash_dialog_active = 0;
static int crash_ok_pressed = 0;
static uint32_t crash_pid = 0;
static char crash_app_name[32];
static char crash_exc_name[40];
static uint64_t crash_rip = 0;
static uint64_t crash_cr2 = 0;

/* Ring 0 Execution Confirmation Dialog State */
static volatile int r0_confirm_active = 0;
static int r0_cancel_pressed = 0;
static int r0_run_pressed = 0;
static char r0_confirm_path[128];
static char r0_confirm_arg1[128];
static int r0_confirm_has_arg1 = 0;

static int g_ime_anchor_win = -1;
static int g_ime_anchor_x = -1;
static int g_ime_anchor_y = -1;

static int z_order[WM_Z_COUNT] = {
    100, 101, 102, 103, 104, 105, 106, 107,
    108, 109, 110, 111, 112, 113, 114, 115,
    116, 117, 118, 119, 120, 121, 122, 123,
    124, 125, 126, 127, 128, 129, 130, 131
};

static void get_win_geom(int id, int* rx, int* ry, int* rw, int* rh, int* vis, int* min);
static int top_visible_win_id(void);

void bring_to_top(int id) {
    int i;
    for (i = 0; i < WM_Z_COUNT; i++) {
        if (z_order[i] == id) break;
    }
    if (i < WM_Z_COUNT) {
        for (int j = i; j < WM_Z_COUNT - 1; j++) z_order[j] = z_order[j + 1];
        z_order[WM_Z_COUNT - 1] = id;
    }
    wm_bump_geom_generation();
}

static int top_visible_win_id(void) {
    for (int i = WM_Z_COUNT - 1; i >= 0; i--) {
        int id = z_order[i];
        int rx = 0, ry = 0, rw = 0, rh = 0, vis = 0, min = 0;
        get_win_geom(id, &rx, &ry, &rw, &rh, &vis, &min);
        if (vis) return id;
    }
    return -1;
}

static int dragging=0, dgo=0, dgoy=0, dgw=0;
static int drag_active=0, drag_bx=0, drag_by=0, drag_bw=0, drag_bh=0;
static int clp=0, clcx=0, clcy=0, clw=0;
static int mip=0, miw=0;
static int mxp=0, mxw=0;

static int resizing=0, rs_win_id=-1;
static int rs_active=0, rs_bx=0, rs_by=0, rs_bw=0, rs_bh=0;
static int power_confirm=0;
static int power_cancel_pressed=0, power_ok_pressed=0;
static int volume_popup_open=0;
static int volume_drag_active=0;
static int uninit_dialog_active=0;
static int uninit_dialog_checked=0;
static int uninit_ignore_pressed=0, uninit_init_pressed=0;
static int alt_tab_active=0;
static int alt_tab_win_ids[WM_DYN_MAX];
static int alt_tab_count=0;
static int alt_tab_sel=0;
static int desktop_focused=0;
static int desktop_rename_active=0;
static int desktop_rename_idx=-1;
static char desktop_rename_buf[128];
static int desktop_rename_len=0;
static int desktop_rename_ok_pressed=0;
static int desktop_rename_cancel_pressed=0;

static void icon(unsigned char* v, int x, int y, int desktop_index,
                 unsigned char bg, const char* lb, int sel, int hovered, bool shortcut);

static unsigned char cmos_read(unsigned char a){outb(0x70,a);return inb(0x71);}
static int bcd_to_int(unsigned char b){return(b>>4)*10+(b&0x0F);}
static void get_time(int*h,int*m,int*s){
    int timeout = 10000;
    while ((cmos_read(0x0A) & 0x80) && --timeout);
    unsigned char sec = cmos_read(0x00);
    unsigned char min = cmos_read(0x02);
    unsigned char hr  = cmos_read(0x04);
    unsigned char regb = cmos_read(0x0B);
    if (!(regb & 0x04)) {
        *h = bcd_to_int(hr);
        *m = bcd_to_int(min);
        *s = bcd_to_int(sec);
    } else {
        *h = hr;
        *m = min;
        *s = sec;
    }
}

static void get_date(int* year,int* month,int* day){
    int timeout = 10000;
    while ((cmos_read(0x0A) & 0x80) && --timeout);
    unsigned char day_raw = cmos_read(0x07);
    unsigned char month_raw = cmos_read(0x08);
    unsigned char year_raw = cmos_read(0x09);
    unsigned char regb = cmos_read(0x0B);
    if (!(regb & 0x04)) {
        *day = bcd_to_int(day_raw);
        *month = bcd_to_int(month_raw);
        *year = 2000 + bcd_to_int(year_raw);
    } else {
        *day = day_raw;
        *month = month_raw;
        *year = 2000 + year_raw;
    }
}

static void put_two_digits(char* out, int value) {
    out[0] = (char)('0' + (value / 10) % 10);
    out[1] = (char)('0' + value % 10);
}

static int format_clock_text(char* out, int capacity) {
    if (!out || capacity < 6) return 0;
    out[0] = '\0';
    int hour = 0, minute = 0, second = 0;
    int year = 0, month = 0, day = 0;
    get_time(&hour, &minute, &second);
    int used = 0;
    if (settings_get_clock_show_date()) {
        get_date(&year, &month, &day);
        if (capacity < used + 11) {
            out[used] = '\0';
            return used;
        }
        char year_text[5];
        year_text[0] = (char)('0' + (year / 1000) % 10);
        year_text[1] = (char)('0' + (year / 100) % 10);
        year_text[2] = (char)('0' + (year / 10) % 10);
        year_text[3] = (char)('0' + year % 10);
        year_text[4] = '\0';
        for (int i = 0; i < 4; i++) out[used++] = year_text[i];
        out[used++] = '-';
        put_two_digits(out + used, month);
        used += 2;
        out[used++] = '-';
        put_two_digits(out + used, day);
        used += 2;
        out[used++] = ' ';
    }
    put_two_digits(out + used, hour);
    used += 2;
    out[used++] = ':';
    put_two_digits(out + used, minute);
    used += 2;
    if (settings_get_clock_show_seconds() && used + 3 <= capacity - 1) {
        out[used++] = ':';
        put_two_digits(out + used, second);
        used += 2;
    }
    out[used] = '\0';
    return used;
}

static int wm_menu_font_px(void) {
    return g_theme.menu_font_px > 0 ? g_theme.menu_font_px : 13;
}

static uint32_t wm_ttf_flags(uint32_t flags) {
    if (screen_bpp >= 24) flags |= FONT_FLAG_CLEARTYPE;
    else flags |= FONT_FLAG_GRAYSCALE;
    return flags;
}

static int wm_menu_text_width(const char* text) {
    if (!text) return 0;
    if (!g_theme.glass) return font_text_width(text);
    int w = font_measure_text_ttf(text, wm_menu_font_px(), wm_ttf_flags(0u));
    if (w <= 0) w = font_text_width(text);
    return w;
}

/* Text in menubar/popup context: Classic keeps the exact font_draw_text path;
 * Neko draws crisp 13px ClearType dark text (#1E1E28) without harsh glow boxes. */
static void wm_text_pal(unsigned char* v, int x, int y, const char* text, int pal) {
    if (g_theme.glass) {
        uint32_t rgb = (pal == 8) ? 0x008A8A94u : 0x001E1E28u;
        font_draw_text_ttf(v, x, y, text, rgb, wm_menu_font_px(),
                           wm_ttf_flags(0u));
    } else {
        font_draw_text(v, x, y, text, (unsigned char)pal);
    }
}

static int wm_tray_y0(void) {
    return g_theme.glass ? ((g_theme.menubar_h - 16) / 2) : 2;
}

static int wm_bar_text_y(void) {
    if (!g_theme.glass) return 2;
    int y = (g_theme.menubar_h - wm_menu_font_px()) / 2 + 1;
    return y < 2 ? 2 : y;
}

static int wm_clock_x(int* out_width) {
    char clock_text[32];
    int clock_length = format_clock_text(clock_text, sizeof(clock_text));
    int w = g_theme.glass ? wm_menu_text_width(clock_text) : clock_length * 8;
    if (out_width) *out_width = w;
    int x = screen_w - w - 10;
    if (x < 24) x = 24;
    return x;
}

static void notification_volume_span(int* out_x, int* out_width) {
    int clock_x = wm_clock_x(NULL);
    int x = clock_x - 28;
    if (x < 18) x = 18;
    if (out_x) *out_x = x;
    if (out_width) *out_width = 24;
}

static void notification_ime_span(int* out_x, int* out_width) {
    int vol_x = 0;
    notification_volume_span(&vol_x, NULL);
    int x = vol_x - 40;
    if (x < 18) x = 18;
    if (out_x) *out_x = x;
    if (out_width) *out_width = 36;
}

static void notification_net_span(int* out_x, int* out_width) {
    int ime_x = 0;
    notification_ime_span(&ime_x, NULL);
    int x = ime_x - 46;
    if (x < 18) x = 18;
    if (out_x) *out_x = x;
    if (out_width) *out_width = 40;
}

static void draw_net_globe(unsigned char* v, int cx, int cy, int r) {
    if (r < 2) return;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d = dx * dx + dy * dy;
            if (d <= r * r && d >= (r - 1) * (r - 1)) {
                PUT_PIXEL(v, cx + dx, cy + dy, 1);
            }
        }
    }
    for (int dx = -r + 1; dx <= r - 1; dx++) {
        if ((dx & 1) == 0) PUT_PIXEL(v, cx + dx, cy, 1);
        if (dx == 0) {
            for (int dy = -r + 1; dy <= r - 1; dy++) {
                PUT_PIXEL(v, cx + dx, cy + dy, 1);
            }
        }
    }
}

static void format_ipv4_text(uint32_t ip, char* out, size_t cap) {
    if (!out || cap == 0) return;
    size_t pos = 0;
    for (int i = 0; i < 4; i++) {
        if (i > 0 && pos + 1 < cap) out[pos++] = '.';
        uint32_t v = (ip >> (24 - i * 8)) & 0xFFu;
        char tmp[4];
        int n = 0;
        if (v == 0) {
            tmp[n++] = '0';
        } else {
            while (v > 0 && n < (int)sizeof(tmp)) {
                tmp[n++] = (char)('0' + (v % 10u));
                v /= 10u;
            }
        }
        while (n > 0 && pos + 1 < cap) out[pos++] = tmp[--n];
    }
    out[pos] = '\0';
}

static void draw_net_indicator(unsigned char* v) {
    int x = 0, w = 0;
    notification_net_span(&x, &w);

    net_info_t info;
    net_get_info(&info);
    if (!info.present) return;

    int icon_x = x + (w - 20) / 2;
    int icon_y = wm_tray_y0();

    if (info.type == NEKO_NET_IFACE_TYPE_WIFI) {
        if (info.link_up && info.wifi_enabled) {
            int level = 1;
            int32_t rssi = info.wifi_rssi;
            if (rssi >= -55) level = 4;
            else if (rssi >= -65) level = 3;
            else if (rssi >= -78) level = 2;
            for (int bar = 0; bar < 4; ++bar) {
                int bh = 4 + bar * 3;
                int bx = icon_x + bar * 4;
                unsigned char color = (bar < level) ? 10 : 8;
                for (int yy = 0; yy < bh; ++yy) {
                    for (int xx = 0; xx < 2; ++xx) {
                        PUT_PIXEL(v, bx + xx, icon_y + 15 - yy, color);
                    }
                }
            }
        } else {
            draw_net_globe(v, icon_x + 8, icon_y + 7, 6);
            for (int i = 0; i < 5; i++) {
                PUT_PIXEL(v, icon_x + 13 + i, icon_y + 9 + i, 12);
                PUT_PIXEL(v, icon_x + 17 - i, icon_y + 9 + i, 12);
            }
        }
        return;
    }

    if (info.link_up) {
        /* Computer (left) + link cable + globe (right). */
        for (int yy = 0; yy < 7; yy++) {
            for (int xx = 0; xx < 8; xx++) {
                if (yy == 0 || yy == 6 || xx == 0 || xx == 7) {
                    PUT_PIXEL(v, icon_x + 1 + xx, icon_y + 4 + yy, 0);
                }
            }
        }
        for (int xx = 3; xx < 7; xx++) PUT_PIXEL(v, icon_x + xx, icon_y + 11, 0);
        for (int xx = 4; xx < 6; xx++) PUT_PIXEL(v, icon_x + xx, icon_y + 12, 0);
        for (int xx = 9; xx <= 11; xx++) PUT_PIXEL(v, icon_x + xx, icon_y + 8, 10);

        /* Small globe grid. */
        int cx = icon_x + 15;
        int cy = icon_y + 8;
        for (int dy = -4; dy <= 4; dy++) {
            for (int dx = -4; dx <= 4; dx++) {
                int d = dx * dx + dy * dy;
                if (d <= 16 && d >= 9) PUT_PIXEL(v, cx + dx, cy + dy, 1);
            }
        }
        for (int dx = -3; dx <= 3; dx++) PUT_PIXEL(v, cx + dx, cy, 1);
        for (int dy = -3; dy <= 3; dy++) PUT_PIXEL(v, cx, cy + dy, 1);
    } else {
        /* Globe grid + red cross: network present but not connected. */
        draw_net_globe(v, icon_x + 8, icon_y + 7, 6);
        for (int i = 0; i < 5; i++) {
            PUT_PIXEL(v, icon_x + 13 + i, icon_y + 9 + i, 12);
            PUT_PIXEL(v, icon_x + 17 - i, icon_y + 9 + i, 12);
        }
    }
}

static void draw_ime_indicator(unsigned char* v) {
    int ime_x = 0, ime_w = 0;
    notification_ime_span(&ime_x, &ime_w);
    bool zh = ime_is_enabled();
    if (g_theme.glass) {
        int pill_h = 16;
        int pill_y = (g_theme.menubar_h - pill_h) / 2;
        if (pill_y < 2) pill_y = 2;
        int pill_x = ime_x + 2;
        int pill_w = ime_w - 4;
        if (pill_w < 24) { pill_x = ime_x; pill_w = ime_w; }
        /* Modern rounded pill: blue accent when Chinese IME active, subtle frosted pill for EN */
        uint32_t fill_argb = zh ? 0xD83474D8u : 0x70FFFFFFu;
        uint32_t border_argb = zh ? 0x802054A8u : 0x38000000u;
        for (int py = 0; py < pill_h; py++) {
            int sy = pill_y + py;
            if (sy < 0 || sy >= screen_h) continue;
            for (int px = 0; px < pill_w; px++) {
                int sx = pill_x + px;
                if (sx < 0 || sx >= screen_w) continue;
                /* 3px rounded corner trim */
                int rx = (px < 3) ? px : ((pill_w - 1 - px < 3) ? (pill_w - 1 - px) : 3);
                int ry = (py < 3) ? py : ((pill_h - 1 - py < 3) ? (pill_h - 1 - py) : 3);
                if (rx + ry < 2) continue;
                int is_edge = (px == 0 || px == pill_w - 1 || py == 0 || py == pill_h - 1 || (rx + ry == 2));
                cpu_blend_argb_pixel(v, screen_pitch, screen_bpp, sx, sy,
                                     is_edge ? border_argb : fill_argb);
            }
        }
        const char* tag = zh ? "中" : "EN";
        int fpx = 12;
        uint32_t flags = wm_ttf_flags(zh ? FONT_FLAG_BOLD : 0u);
        int tw = font_measure_text_ttf(tag, fpx, flags);
        int tx = pill_x + (pill_w - tw) / 2;
        int ty = pill_y + (pill_h - fpx) / 2 - 1;
        if (ty < pill_y) ty = pill_y;
        uint32_t fg_rgb = zh ? 0x00FFFFFFu : 0x001E1E28u;
        font_draw_text_ttf(v, tx, ty, tag, fg_rgb, fpx, flags);
        if (!ime_has_full_lexicon()) {
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp,
                                pill_x + pill_w - 5, pill_y + 2, 3, 3, 0xFFE89020u);
        }
        return;
    }

    unsigned char bg = zh ? 1 : 7;
    unsigned char fg = zh ? 15 : 0;
    int ime_y0 = 2;
    int ime_y1 = g_theme.menubar_h - 3;
    for (int yy = ime_y0; yy <= ime_y1; yy++) {
        for (int xx = ime_x; xx < ime_x + ime_w; xx++) PUT_PIXEL(v, xx, yy, bg);
    }
    for (int xx = ime_x; xx < ime_x + ime_w; xx++) {
        PUT_PIXEL(v, xx, ime_y0, 0);
        PUT_PIXEL(v, xx, ime_y1, 0);
    }
    for (int yy = ime_y0; yy <= ime_y1; yy++) {
        PUT_PIXEL(v, ime_x, yy, 0);
        PUT_PIXEL(v, ime_x + ime_w - 1, yy, 0);
    }
    const char* tag = zh ? "[中]" : "[EN]";
    font_draw_text(v, ime_x + (ime_w - font_text_width(tag)) / 2, ime_y0, tag, fg);
    if (!ime_has_full_lexicon()) {
        /* Amber dot warns that full IME.PNY failed to load (fallback core table active) */
        for (int yy = 4; yy < 7; yy++) {
            for (int xx = ime_x + ime_w - 5; xx < ime_x + ime_w - 2; xx++) {
                PUT_PIXEL(v, xx, yy, 12);
            }
        }
    }
}

static void notification_volume_panel(int* out_x, int* out_y,
                                      int* out_width, int* out_height) {
    int icon_x = 0, icon_width = 0;
    notification_volume_span(&icon_x, &icon_width);
    int x = icon_x - 16;
    if (x + 56 > screen_w) x = screen_w - 56;
    if (x < 2) x = 2;
    if (out_x) *out_x = x;
    if (out_y) *out_y = g_theme.menubar_h + 2;
    if (out_width) *out_width = 56;
    if (out_height) *out_height = 144;
}

static void draw_volume_icon(unsigned char* v, int x, int y) {
    int muted = audio_is_muted();
    int volume = audio_get_volume();
    for (int row = 0; row < 5; row++) {
        for (int column = 0; column <= row; column++) {
            PUT_PIXEL(v, x + 2 + column, y + 7 + row, 0);
            PUT_PIXEL(v, x + 2 + column, y + 7 - row, 0);
        }
    }
    for (int row = 3; row < 14; row++) {
        PUT_PIXEL(v, x + 5, y + row, 0);
        PUT_PIXEL(v, x + 6, y + row, 0);
    }
    if (!muted && volume > 0) {
        PUT_PIXEL(v, x + 9, y + 7, 0);
        PUT_PIXEL(v, x + 10, y + 8, 0);
        PUT_PIXEL(v, x + 10, y + 9, 0);
        PUT_PIXEL(v, x + 9, y + 10, 0);
    }
    if (!muted && volume > 35) {
        PUT_PIXEL(v, x + 12, y + 5, 0);
        PUT_PIXEL(v, x + 13, y + 6, 0);
        PUT_PIXEL(v, x + 14, y + 7, 0);
        PUT_PIXEL(v, x + 14, y + 8, 0);
        PUT_PIXEL(v, x + 14, y + 9, 0);
        PUT_PIXEL(v, x + 13, y + 10, 0);
        PUT_PIXEL(v, x + 12, y + 11, 0);
    }
    if (muted) {
        for (int offset = 0; offset < 8; offset++) {
            PUT_PIXEL(v, x + 9 + offset, y + 6 + offset, 4);
            PUT_PIXEL(v, x + 16 - offset, y + 6 + offset, 4);
        }
    }
}

static void wm_sync_volume_state(void);

static void volume_set_from_y(int y) {
    int panel_x = 0, panel_y = 0, panel_w = 0, panel_h = 0;
    notification_volume_panel(&panel_x, &panel_y, &panel_w, &panel_h);
    (void)panel_x;
    (void)panel_w;
    (void)panel_h;
    int track_top = panel_y + 28;
    int track_height = 78;
    int span = track_height - 1;
    int offset = track_top + track_height - 1 - y;
    if (offset < 0) offset = 0;
    if (offset > span) offset = span;
    int volume = (offset * 100 + span / 2) / span;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    audio_set_volume(volume);
    wm_sync_volume_state();
    redraw = 1;
    need_mr = 1;
}

static void draw_volume_popup(unsigned char* v) {
    if (!volume_popup_open) return;
    int x = 0, y = 0, w = 0, h = 0;
    notification_volume_panel(&x, &y, &w, &h);
    if (g_theme.glass) {
        wm_neko_draw_glass_popup(v, x, y, w, h);
    } else {
        for (int py = y; py < y + h && py < screen_h; py++) {
            for (int px = x; px < x + w && px < screen_w; px++) {
                PUT_PIXEL(v, px, py, 15);
            }
        }
        for (int px = x; px < x + w; px++) {
            PUT_PIXEL(v, px, y, 0);
            PUT_PIXEL(v, px, y + h - 1, 0);
        }
        for (int py = y; py < y + h; py++) {
            PUT_PIXEL(v, x, py, 0);
            PUT_PIXEL(v, x + w - 1, py, 0);
        }
    }

    char volume_text[12];
    int volume = audio_get_volume();
    if (audio_is_muted()) {
        volume_text[0] = 'M';
        volume_text[1] = 'U';
        volume_text[2] = 'T';
        volume_text[3] = 'E';
        volume_text[4] = '\0';
    } else if (volume == 100) {
        volume_text[0] = '1';
        volume_text[1] = '0';
        volume_text[2] = '0';
        volume_text[3] = '%';
        volume_text[4] = '\0';
    } else {
        volume_text[0] = (char)('0' + volume / 10);
        volume_text[1] = (char)('0' + volume % 10);
        volume_text[2] = '%';
        volume_text[3] = '\0';
    }
    if (g_theme.glass) {
        font_draw_text_ttf(v, x + 13, y + 6, volume_text, 0x001E1E28u,
                           wm_menu_font_px(), wm_ttf_flags(FONT_FLAG_GLOW));
    } else {
        font_draw_text(v, x + 13, y + 6, volume_text, 0);
    }

    int track_x = x + 24;
    int track_y = y + 28;
    int track_w = 8;
    int track_h = 78;
    int eff_vol = audio_is_muted() ? 0 : volume;
    int thumb_y = track_y + track_h - 1 -
                  (eff_vol * (track_h - 1) + 50) / 100;
    int button_x = x + 5;
    int button_y = y + 114;

    if (g_theme.glass) {
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, track_x + 1, track_y,
                            track_w - 2, track_h, 0x40000000u);
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, track_x + 2, track_y + 1,
                            track_w - 4, track_h - 2, 0x50FFFFFFu);
        if (eff_vol > 0) {
            int fill_top = thumb_y;
            if (fill_top < track_y + 1) fill_top = track_y + 1;
            int fill_h = (track_y + track_h - 1) - fill_top;
            if (fill_h > 0) {
                cpu_blend_argb_rect(v, screen_pitch, screen_bpp, track_x + 2, fill_top,
                                    track_w - 4, fill_h, 0xE03A86E8u);
            }
        }
        int ty0 = thumb_y - 4;
        if (ty0 < track_y) ty0 = track_y;
        if (ty0 + 9 > track_y + track_h) ty0 = track_y + track_h - 9;
        wm_neko_draw_button(v, track_x - 5, ty0, track_w + 10, 9, NULL, 0,
                            volume_drag_active ? 1 : 0, 0);
        int mhov = (g_mouse_x >= button_x && g_mouse_x < button_x + 46 &&
                    g_mouse_y >= button_y && g_mouse_y < button_y + 22);
        wm_neko_draw_button(v, button_x, button_y, 46, 22,
                            WM_TR("静音", "Mute"),
                            audio_is_muted() ? 1 : 0, mhov, 0);
        return;
    }

    for (int py = track_y; py < track_y + track_h; py++) {
        for (int px = track_x; px < track_x + track_w; px++) {
            PUT_PIXEL(v, px, py, 8);
        }
    }
    if (eff_vol > 0) {
        int fill_top = thumb_y;
        if (fill_top < track_y + 1) fill_top = track_y + 1;
        for (int py = fill_top; py < track_y + track_h - 1; py++) {
            for (int px = track_x + 1; px < track_x + track_w - 1; px++) {
                PUT_PIXEL(v, px, py, 1);
            }
        }
    }
    for (int py = thumb_y - 4; py <= thumb_y + 4; py++) {
        for (int px = track_x - 5; px < track_x + track_w + 5; px++) {
            if (py >= track_y && py < track_y + track_h) {
                PUT_PIXEL(v, px, py, (py == thumb_y || px == track_x - 5 ||
                                      px == track_x + track_w + 4) ? 0 : 7);
            }
        }
    }

    for (int py = button_y; py < button_y + 22; py++) {
        for (int px = button_x; px < button_x + 46; px++) {
            PUT_PIXEL(v, px, py,
                      audio_is_muted() ? 1 : 7);
        }
    }
    for (int px = button_x; px < button_x + 46; px++) {
        PUT_PIXEL(v, px, button_y, 0);
        PUT_PIXEL(v, px, button_y + 21, 0);
    }
    for (int py = button_y; py < button_y + 22; py++) {
        PUT_PIXEL(v, button_x, py, 0);
        PUT_PIXEL(v, button_x + 45, py, 0);
    }
    font_draw_text(v, button_x + 7, button_y + 3, WM_TR("静音", "Mute"),
                   audio_is_muted() ? 15 : 0);
}

static void cl_btn(unsigned char* v, int cx, int cy, int p)
{
    for(int y=cy;y<cy+11;y++)for(int x=cx;x<cx+11;x++)PUT_PIXEL(v, x, y, 15);
    for(int i=0;i<11;i++){ PUT_PIXEL(v, cx+i, cy, 0); PUT_PIXEL(v, cx+i, cy+10, 0); PUT_PIXEL(v, cx, cy+i, 0); PUT_PIXEL(v, cx+10, cy+i, 0); }
    if(p){
        for(int y=cy+1;y<cy+10;y++)for(int x=cx+1;x<cx+10;x++)PUT_PIXEL(v, x, y, 0);
    }else{
        for(int i=3;i<8;i++){ PUT_PIXEL(v, cx+i, cy+3, 0); PUT_PIXEL(v, cx+i, cy+7, 0); PUT_PIXEL(v, cx+3, cy+i, 0); PUT_PIXEL(v, cx+7, cy+i, 0); }
    }
}

static void mi_btn(unsigned char* v, int cx, int cy, int p)
{
    for(int y=cy;y<cy+11;y++)for(int x=cx;x<cx+11;x++)PUT_PIXEL(v, x, y, 15);
    for(int i=0;i<11;i++){ PUT_PIXEL(v, cx+i, cy, 0); PUT_PIXEL(v, cx+i, cy+10, 0); PUT_PIXEL(v, cx, cy+i, 0); PUT_PIXEL(v, cx+10, cy+i, 0); }
    if(p){
        for(int y=cy+1;y<cy+10;y++)for(int x=cx+1;x<cx+10;x++)PUT_PIXEL(v, x, y, 0);
    }else{
        for(int i=2;i<9;i++){ PUT_PIXEL(v, cx+i, cy+2, 0); PUT_PIXEL(v, cx+i, cy+8, 0); PUT_PIXEL(v, cx+2, cy+i, 0); PUT_PIXEL(v, cx+8, cy+i, 0); }
        for(int i=3;i<8;i++) PUT_PIXEL(v, cx+i, cy+3, 0);
    }
}

static void mx_btn(unsigned char* v, int cx, int cy, int p)
{
    for(int y=cy;y<cy+11;y++)for(int x=cx;x<cx+11;x++)PUT_PIXEL(v, x, y, 15);
    for(int i=0;i<11;i++){ PUT_PIXEL(v, cx+i, cy, 0); PUT_PIXEL(v, cx+i, cy+10, 0); PUT_PIXEL(v, cx, cy+i, 0); PUT_PIXEL(v, cx+10, cy+i, 0); }
    if(p){
        for(int y=cy+1;y<cy+10;y++)for(int x=cx+1;x<cx+10;x++)PUT_PIXEL(v, x, y, 0);
    }else{
        /* Classic Mac OS Zoom/Maximize box: inner top-left square inside frame */
        for(int i=0;i<7;i++){
            PUT_PIXEL(v, cx+i, cy+6, 0);
            PUT_PIXEL(v, cx+6, cy+i, 0);
        }
    }
}

static void window_ex(unsigned char* v, int wx, int wy, const char* t, int ww, int wh,
                      int rs, int active, int no_close, int zm)
{
    int bw = g_theme.border_w;
    int tbh = g_theme.titlebar_h;
    // Outer border (border_w px of black) + inner background
    for(int y=wy;y<wy+wh&&y<screen_h;y++)for(int x=wx;x<wx+ww&&x<screen_w;x++) {
        if (x < 0 || y < 0) continue;
        if(y < wy + bw || y >= wy + wh - bw || x < wx + bw || x >= wx + ww - bw) PUT_PIXEL(v, x, y, 0);
        else PUT_PIXEL(v, x, y, 7);
    }
    
    // Title bar area (white)
    for(int y=wy+bw;y<wy+tbh-1&&y<screen_h;y++)for(int x=wx+bw;x<wx+ww-bw&&x<screen_w;x++) {
        if (x >= 0 && y >= 0) PUT_PIXEL(v, x, y, 15);
    }
    int sep_y = wy + tbh - 1;
    if (sep_y >= 0 && sep_y < screen_h) {
        for(int x=wx;x<wx+ww&&x<screen_w;x++) {
            if (x >= 0) PUT_PIXEL(v, x, sep_y, 0);
        }
    }
    
    int tw_px = font_text_width(t);
    int tx = wx + (ww - tw_px) / 2;
    int close_x = win_btn_close_x(wx);
    int min_x = win_btn_min_x(wx, ww);
    int max_x = win_btn_max_x(wx, ww);
    int right_guard = zm ? (g_theme.btn_margin + 2 * g_theme.btn_size + g_theme.btn_gap)
                         : (g_theme.btn_margin + g_theme.btn_size + g_theme.btn_gap - WM_TITLE_BTN_GAP_INSET);
    
    if (active) {
        // Draw stripes inside the title bar band
        int stripe_y0 = wy + 2 + bw;
        int stripe_y1 = wy + tbh - 2 - bw;
        for (int y = stripe_y0; y <= stripe_y1; y+=2) {
            if (y < 0 || y >= screen_h) continue;
            for (int x = wx + bw + 1; x < wx + ww - bw - 1 && x < screen_w; x++) {
                if (x < 0) continue;
                if ((!no_close && ((x >= close_x && x <= close_x + g_theme.btn_size) ||
                                   (x >= wx + ww - right_guard &&
                                    x <= wx + ww - g_theme.btn_margin - WM_TITLE_BTN_GAP_INSET))) ||
                    (x >= tx-4 && x <= tx+tw_px+4)) continue;
                PUT_PIXEL(v, x, y, 0);
            }
        }
    }
    
    int btn_y = win_btn_draw_y(wy);
    if (!no_close) {
        cl_btn(v,close_x,btn_y,0);
        if (zm) {
            mx_btn(v,max_x,btn_y,0);
        }
        mi_btn(v,min_x,btn_y,0);
    }
    
    font_draw_text(v,tx,wy+bw+1,t,0);
    
    if(rs){
        int c=10;
        for(int i=0;i<c;i++)for(int j=0;j<=i;j++){
            int px=wx+ww-c+j,py=wy+wh-c+i;
            if(px>=0&&px<screen_w&&py>=0&&py<screen_h)PUT_PIXEL(v, px, py, 8);
        }
    }
}

static void wrap_desktop_label(const char* label, char* line1,
                               char* line2) {
    line1[0] = '\0';
    line2[0] = '\0';
    if (!label) return;
    if (font_text_width(label) <= 56) {
        strncpy(line1, label, 47);
        line1[47] = '\0';
        return;
    }

    const int max_line1_px = 56;
    const char* p = label;
    const char* last_space = NULL;
    const char* fit_end = label;
    int cur_w = 0;

    while (*p) {
        const char* prev = p;
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        int cw = (cp < 0x80u) ? 8 : 16;
        if (cur_w + cw > max_line1_px) break;
        cur_w += cw;
        fit_end = p;
        if (cp == ' ') last_space = prev;
    }

    const char* split_end = (last_space && last_space > label) ? last_space : fit_end;
    if (split_end == label && *label) {
        const char* one = label;
        (void)utf8_decode_next(&one);
        split_end = one;
    }

    size_t len1 = (size_t)(split_end - label);
    while (len1 > 0 && label[len1 - 1] == ' ') len1--;
    if (len1 > 47) len1 = 47;
    for (size_t i = 0; i < len1; i++) line1[i] = label[i];
    line1[len1] = '\0';

    const char* rest = split_end;
    while (*rest == ' ') rest++;
    if (*rest) {
        utf8_clip_by_pixels(rest, 56, 0, line2, 48);
    }
}

static int label_equals_ci(const char* left, const char* right) {
    if (!left || !right) return 0;
    while (*left && *right) {
        char a = *left++;
        char b = *right++;
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return 0;
    }
    return *left == '\0' && *right == '\0';
}

static unsigned char desktop_fallback_icon(const desktop_item_t* item) {
    static const unsigned char alternate[] = { 1, 2, 4, 7, 8, 9, 10, 11 };
    if (!item) return 6;
    if (item->kind == DESKTOP_ITEM_FOLDER ||
        (item->kind == DESKTOP_ITEM_SHORTCUT &&
         item->target_kind == DESKTOP_TARGET_FOLDER)) {
        return 5;
    }
    if (label_equals_ci(item->display_name, "About This Machine") ||
        label_equals_ci(item->name, "About This Machine.pnk")) return 1;
    if (label_equals_ci(item->display_name, "Clock") ||
        label_equals_ci(item->name, "Clock.pnk")) return 2;
    if (label_equals_ci(item->display_name, "Calculator") ||
        label_equals_ci(item->name, "Calculator.pnk")) return 4;
    if (label_equals_ci(item->display_name, "Control Panel") ||
        label_equals_ci(item->name, "Control Panel.pnk")) return 6;
    if (label_equals_ci(item->display_name, "System Information") ||
        label_equals_ci(item->name, "System Information.pnk")) return 7;
    if (label_equals_ci(item->display_name, "Notepad") ||
        label_equals_ci(item->name, "Notepad.pnk")) return 3;
    if (label_equals_ci(item->display_name, "Media Player") ||
        label_equals_ci(item->name, "Media Player.pnk")) return 10;
    if (label_equals_ci(item->display_name, "Image Viewer") ||
        label_equals_ci(item->name, "Image Viewer.pnk")) return 9;
    if (label_equals_ci(item->display_name, "File Management") ||
        label_equals_ci(item->name, "File Management.pnk")) return 5;
    return alternate[(unsigned char)item->display_name[0] %
                     (sizeof(alternate) / sizeof(alternate[0]))];
}

static void wrap_desktop_label_ttf(const char* label, int fpx, uint32_t flags,
                                   int max_px, char* line1, char* line2) {
    line1[0] = '\0';
    line2[0] = '\0';
    if (!label || !label[0]) return;
    int full_w = font_measure_text_ttf(label, fpx, flags);
    if (full_w <= 0) {
        wrap_desktop_label(label, line1, line2);
        return;
    }
    if (full_w <= max_px) {
        strncpy(line1, label, 47);
        line1[47] = '\0';
        return;
    }
    const char* p = label;
    const char* last_space = NULL;
    const char* fit_end = label;
    char tmp[64];
    while (*p) {
        const char* prev = p;
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        size_t len = (size_t)(p - label);
        if (len >= sizeof(tmp)) break;
        memcpy(tmp, label, len);
        tmp[len] = '\0';
        if (font_measure_text_ttf(tmp, fpx, flags) > max_px) break;
        fit_end = p;
        if (cp == ' ') last_space = prev;
    }
    const char* split_end = (last_space && last_space > label) ? last_space : fit_end;
    if (split_end == label && *label) {
        const char* one = label;
        (void)utf8_decode_next(&one);
        split_end = one;
    }
    size_t len1 = (size_t)(split_end - label);
    while (len1 > 0 && label[len1 - 1] == ' ') len1--;
    if (len1 > 47) len1 = 47;
    for (size_t i = 0; i < len1; i++) line1[i] = label[i];
    line1[len1] = '\0';

    const char* rest = split_end;
    while (*rest == ' ') rest++;
    if (*rest) {
        size_t used = 0;
        const char* rp = rest;
        while (*rp) {
            const char* rprev = rp;
            uint32_t cp = utf8_decode_next(&rp);
            if (cp == 0u) break;
            size_t adv = (size_t)(rp - rprev);
            if (used + adv >= 47) break;
            memcpy(tmp, rest, used + adv);
            tmp[used + adv] = '\0';
            if (font_measure_text_ttf(tmp, fpx, flags) > max_px) break;
            used += adv;
        }
        if (used == 0 && *rest) {
            const char* one = rest;
            (void)utf8_decode_next(&one);
            used = (size_t)(one - rest);
            if (used > 47) used = 47;
        }
        memcpy(line2, rest, used);
        line2[used] = '\0';
    }
}

static void icon(unsigned char* v, int x, int y, int desktop_index,
                 unsigned char bg, const char* lb, int sel, int hovered, bool shortcut)
{
    char line1[48];
    char line2[48];
    line1[0] = '\0';
    line2[0] = '\0';
    int neko_fpx = 12;
    uint32_t neko_flags = wm_ttf_flags(FONT_FLAG_GLOW);
    int tw1 = 0, tw2 = 0;

    if (g_theme.glass) {
        if (lb) {
            wrap_desktop_label_ttf(lb, neko_fpx, neko_flags, 66, line1, line2);
            tw1 = line1[0] ? font_measure_text_ttf(line1, neko_fpx, neko_flags) : 0;
            tw2 = line2[0] ? font_measure_text_ttf(line2, neko_fpx, neko_flags) : 0;
            if (tw1 <= 0 && line1[0]) tw1 = font_text_width(line1);
            if (tw2 <= 0 && line2[0]) tw2 = font_text_width(line2);
        }
        if (sel || hovered) {
            int max_tw = tw1 > tw2 ? tw1 : tw2;
            int tile_w = max_tw + 14;
            if (tile_w < 64) tile_w = 64;
            if (tile_w > 82) tile_w = 82;
            int tile_x = x + 16 - tile_w / 2;
            if (tile_x < 0) tile_x = 0;
            if (tile_x + tile_w > screen_w) tile_x = screen_w - tile_w;
            int tile_y = y - 4;
            int tile_h = line2[0] ? 68 : 54;
            wm_neko_draw_selection_box(v, tile_x, tile_y, tile_w, tile_h, sel ? 1 : 0);
        }
    } else if (sel) {
        for(int i=y-4; i<y+70; i++) for(int j=x-4; j<x+36; j++) PUT_PIXEL(v, j, i, 11);
    }
    
    unsigned char ic[16][16];
    for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=255;

    bool custom_ok = false;
    if (desktop_index >= 0 &&
        desktop_load_icon(desktop_index, ic)) {
        custom_ok = true;
    }

    if (custom_ok) {
    } else if(bg==1){
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=9;
        for(int j=0;j<16;j++) ic[0][j]=11;
        for(int i=0;i<16;i++) ic[i][0]=11;
        for(int j=0;j<16;j++) ic[15][j]=1;
        for(int i=0;i<16;i++) ic[i][15]=1;
        for(int i=3;i<7;i++)for(int j=6;j<10;j++) ic[i][j]=15;
        for(int i=8;i<9;i++)for(int j=6;j<10;j++) ic[i][j]=15;
        for(int i=10;i<12;i++)for(int j=7;j<9;j++) ic[i][j]=15;
    }else if(bg==2){
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=8;
        for(int i=2;i<14;i++)for(int j=2;j<14;j++) ic[i][j]=15;
        for(int j=2;j<14;j++){ic[2][j]=0;ic[13][j]=0;}
        for(int i=2;i<14;i++){ic[i][2]=0;ic[i][13]=0;}
        ic[8][7]=0;ic[8][8]=0;ic[8][9]=0;
        ic[5][7]=0;ic[6][7]=0;ic[7][7]=0;
        ic[8][7]=4;
    }else if(bg==4){
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=7;
        for(int j=0;j<16;j++) ic[0][j]=15;
        for(int i=0;i<16;i++) ic[i][0]=15;
        for(int j=0;j<16;j++) ic[15][j]=0;
        for(int i=0;i<16;i++) ic[i][15]=0;
        for(int i=2;i<6;i++)for(int j=2;j<14;j++) ic[i][j]=2;
        for(int j=2;j<14;j++) ic[2][j]=0;
        for(int i=7;i<10;i++)for(int j=2;j<6;j++) ic[i][j]=15;
        for(int i=7;i<10;i++)for(int j=7;j<11;j++) ic[i][j]=15;
        for(int i=11;i<14;i++)for(int j=2;j<6;j++) ic[i][j]=15;
        for(int i=11;i<14;i++)for(int j=7;j<11;j++) ic[i][j]=15;
        for(int i=7;i<14;i++)for(int j=12;j<14;j++) ic[i][j]=4;
        ic[3][8]=0;ic[3][9]=0;ic[3][10]=0;ic[3][11]=0;
    }else if(bg==3){ // Notepad
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=7;
        for(int i=1;i<15;i++)for(int j=2;j<13;j++) ic[i][j]=15;
        for(int j=2;j<13;j++) {ic[0][j]=0; ic[15][j]=0;}
        for(int i=0;i<16;i++) {ic[i][1]=0; ic[i][13]=0;}
        for(int i=3;i<13;i+=3)for(int j=4;j<11;j++) ic[i][j]=0;
    }else if(bg==6){
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=8;
        for(int j=0;j<16;j++) ic[0][j]=15;
        for(int i=0;i<16;i++) ic[i][0]=15;
        for(int j=0;j<16;j++) ic[15][j]=0;
        for(int i=0;i<16;i++) ic[i][15]=0;
        for(int j=3;j<13;j++) ic[4][j]=15;
        for(int j=3;j<13;j++) ic[8][j]=15;
        for(int j=3;j<13;j++) ic[12][j]=15;
        for(int i=3;i<7;i++)for(int j=7;j<9;j++) ic[i][j]=9;
        ic[5][7]=11;ic[3][7]=11;
    }else if(bg==5){
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=7;
        for(int j=0;j<16;j++) ic[0][j]=15;
        for(int i=0;i<16;i++) ic[i][0]=15;
        for(int j=0;j<16;j++) ic[15][j]=0;
        for(int i=0;i<16;i++) ic[i][15]=0;
        for(int i=3;i<13;i++)for(int j=3;j<13;j++) ic[i][j]=6;
        for(int j=3;j<13;j++) ic[3][j]=14;
        for(int i=3;i<5;i++)for(int j=3;j<7;j++) ic[i][j]=14;
    }else if(bg==7){ // SysInfo (Computer)
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=7;
        for(int i=2;i<10;i++)for(int j=2;j<14;j++) ic[i][j]=15;
        for(int j=2;j<14;j++){ ic[2][j]=0; ic[9][j]=0; }
        for(int i=2;i<10;i++){ ic[i][2]=0; ic[i][13]=0; }
        for(int i=3;i<9;i++)for(int j=3;j<13;j++) ic[i][j]=1; // blue screen
        for(int j=5;j<11;j++) ic[10][j]=8;
        for(int j=3;j<13;j++) ic[11][j]=0;
        for(int j=3;j<13;j++) ic[12][j]=15;
    }else if(bg==8){ // Puzzle (15-Puzzle grid)
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=7;
        for(int j=0;j<16;j++){ ic[0][j]=15; ic[15][j]=0; }
        for(int i=0;i<16;i++){ ic[i][0]=15; ic[i][15]=0; }
        for(int i=1;i<15;i++){ ic[i][7]=0; ic[7][i]=0; }
        ic[3][3]=4; ic[3][4]=4; // tile 1
        ic[3][11]=2; ic[3][12]=2; // tile 2
        ic[11][3]=1; ic[11][4]=1; // tile 3
        ic[11][11]=8; ic[12][11]=8; // empty slot
    }else if(bg==9){ // Image Viewer (Photo frame with sun and mountain)
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=7;
        for(int j=1;j<15;j++) { ic[1][j]=15; ic[14][j]=0; }
        for(int i=1;i<15;i++) { ic[i][1]=15; ic[i][14]=0; }
        for(int i=2;i<14;i++)for(int j=2;j<14;j++) ic[i][j]=9; // blue sky
        ic[3][10]=14; ic[3][11]=14; ic[4][10]=14; ic[4][11]=14; // sun
        for(int j=2;j<9;j++) ic[13][j]=2;
        for(int j=3;j<8;j++) ic[12][j]=2;
        for(int j=4;j<7;j++) ic[11][j]=2;
        ic[10][5]=10; ic[10][6]=10;
        for(int j=7;j<14;j++) ic[13][j]=10;
        for(int j=8;j<13;j++) ic[12][j]=10;
        for(int j=9;j<12;j++) ic[11][j]=10;
        ic[10][10]=15; ic[10][11]=15; // snow peak
    }else if(bg==10){ // Audio Player (Vinyl record / CD with musical note)
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=7;
        for(int j=1;j<15;j++) { ic[1][j]=15; ic[14][j]=0; }
        for(int i=1;i<15;i++) { ic[i][1]=15; ic[i][14]=0; }
        for(int i=2;i<14;i++)for(int j=2;j<14;j++) ic[i][j]=0; // black vinyl
        ic[3][7]=8; ic[3][8]=8; ic[12][7]=8; ic[12][8]=8;
        ic[7][3]=8; ic[8][3]=8; ic[7][12]=8; ic[8][12]=8;
        for(int i=6;i<=9;i++)for(int j=6;j<=9;j++) ic[i][j]=11;
        ic[7][7]=0; ic[8][8]=0;
        ic[3][10]=14; ic[3][11]=14; ic[3][12]=14;
        ic[4][10]=14; ic[4][12]=14;
        ic[5][10]=14; ic[5][12]=14;
        ic[6][9]=14; ic[6][10]=14; ic[6][11]=14; ic[6][12]=14;
    }else if(bg==11){ // Installer (Hard Drive with install arrow)
        for(int i=0;i<16;i++)for(int j=0;j<16;j++) ic[i][j]=255;
        for(int i=6;i<15;i++)for(int j=1;j<15;j++) ic[i][j]=7;
        for(int j=1;j<15;j++){ ic[6][j]=15; ic[14][j]=0; }
        for(int i=6;i<15;i++){ ic[i][1]=15; ic[i][14]=0; }
        for(int j=3;j<13;j++) ic[8][j]=8;
        for(int j=3;j<13;j++) ic[12][j]=0;
        ic[10][11]=10; // green LED
        ic[1][7]=2; ic[1][8]=2;
        ic[2][7]=2; ic[2][8]=2;
        ic[3][7]=2; ic[3][8]=2;
        ic[4][5]=2; ic[4][6]=2; ic[4][7]=2; ic[4][8]=2; ic[4][9]=2; ic[4][10]=2;
        ic[5][6]=2; ic[5][7]=2; ic[5][8]=2; ic[5][9]=2;
        ic[6][7]=2; ic[6][8]=2;
    }
    
    for(int i=0;i<16;i++){
        for(int j=0;j<16;j++){
            unsigned char c = ic[i][j];
            if(c != 255){
                PUT_PIXEL(v, x+j*2, y+i*2, c);
                PUT_PIXEL(v, x+j*2+1, y+i*2, c);
                PUT_PIXEL(v, x+j*2, y+i*2+1, c);
                PUT_PIXEL(v, x+j*2+1, y+i*2+1, c);
            }
        }
    }

    if (shortcut) {
        if (g_theme.glass) {
            /* Clean Windows-style white rounded badge with blue diagonal arrow. */
            int bx = x + 21, by = y + 21;
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx, by, 11, 11, 0xF0FFFFFFu);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx, by, 11, 1, 0x70607898u);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx, by + 10, 11, 1, 0x70607898u);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx, by, 1, 11, 0x70607898u);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx + 10, by, 1, 11, 0x70607898u);
            /* Blue up-right shortcut arrow inside badge */
            uint32_t arrow_argb = 0xFF1E78D8u;
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx + 4, by + 3, 4, 1, arrow_argb);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx + 7, by + 3, 1, 4, arrow_argb);
            for (int k = 0; k < 5; k++) {
                cpu_blend_argb_pixel(v, screen_pitch, screen_bpp, bx + 3 + k, by + 7 - k, arrow_argb);
                if (k < 4) cpu_blend_argb_pixel(v, screen_pitch, screen_bpp, bx + 4 + k, by + 7 - k, arrow_argb);
            }
        } else {
            for (int i = 22; i < 32; i++) {
                for (int j = 22; j < 32; j++) PUT_PIXEL(v, x + j, y + i, 15);
            }
            for (int i = 0; i < 10; i++) {
                PUT_PIXEL(v, x + 22 + i, y + 22, 0);
                PUT_PIXEL(v, x + 22 + i, y + 31, 0);
                PUT_PIXEL(v, x + 22, y + 22 + i, 0);
                PUT_PIXEL(v, x + 31, y + 22 + i, 0);
            }
            for (int i = 0; i < 5; i++) {
                PUT_PIXEL(v, x + 25 + i, y + 26 + i, 0);
                PUT_PIXEL(v, x + 25 + i, y + 28 + i, 0);
            }
            PUT_PIXEL(v, x + 23, y + 28, 0);
            PUT_PIXEL(v, x + 24, y + 27, 0);
        }
    }
    
    if (lb) {
        if (g_theme.glass) {
            /* Adapt label contrast for dark solid desktops vs bright Aurora/light walls. */
            int dark_bg = 0;
            if (!wallpaper_is_active()) {
                uint32_t dc = g_desktop_color & 0x00FFFFFFu;
                int lum = ((int)((dc >> 16) & 0xFFu) * 30 +
                           (int)((dc >> 8) & 0xFFu) * 59 +
                           (int)(dc & 0xFFu) * 11) / 100;
                if (lum < 110) dark_bg = 1;
            }
            int tx1 = x + 16 - tw1 / 2;
            int tx2 = x + 16 - tw2 / 2;
            int y1 = line2[0] ? (y + 35) : (y + 36);
            int y2 = y + 49;
            if (dark_bg) {
                uint32_t plain_f = wm_ttf_flags(0u);
                font_draw_text_ttf(v, tx1 + 1, y1 + 1, line1, 0x00080C14u, neko_fpx, plain_f);
                font_draw_text_ttf(v, tx1, y1, line1, 0x00FFFFFFu, neko_fpx, plain_f);
                if (line2[0]) {
                    font_draw_text_ttf(v, tx2 + 1, y2 + 1, line2, 0x00080C14u, neko_fpx, plain_f);
                    font_draw_text_ttf(v, tx2, y2, line2, 0x00FFFFFFu, neko_fpx, plain_f);
                }
            } else {
                uint32_t fg = sel ? 0x00102038u : 0x00181E2Cu;
                font_draw_text_ttf(v, tx1, y1, line1, fg, neko_fpx, neko_flags);
                if (line2[0]) {
                    font_draw_text_ttf(v, tx2, y2, line2, fg, neko_fpx, neko_flags);
                }
            }
        } else {
            wrap_desktop_label(lb, line1, line2);
            tw1 = font_text_width(line1);
            tw2 = font_text_width(line2);
            int tx1 = x + 16 - tw1 / 2;
            int tx2 = x + 16 - tw2 / 2;
            int y1 = line2[0] ? y + 34 : y + 36;
            if (sel) {
                int label_w = tw1 > tw2 ? tw1 : tw2;
                int label_left = x + 16 - label_w / 2 - 2;
                int label_right = x + 16 + (label_w + 1) / 2 + 2;
                for(int yy=y1-2; yy<y+68; yy++) {
                    for(int xx=label_left; xx<label_right; xx++) {
                        PUT_PIXEL(v, xx, yy, 1);
                    }
                }
                font_draw_text(v, tx1, y1, line1, 15);
                if (line2[0]) font_draw_text(v, tx2, y+50, line2, 15);
            } else {
                font_draw_text(v, tx1, y1, line1, 0);
                if (line2[0]) font_draw_text(v, tx2, y+50, line2, 0);
            }
        }
    }
}

static void power_dialog_geom(int* out_dx, int* out_dy, int* out_dw, int* out_dh,
                              int* out_cbx, int* out_obx, int* out_oby,
                              int* out_bw, int* out_bh) {
    int dw = g_theme.glass ? 304 : 220;
    int dh = g_theme.glass ? 132 : 80;
    int dx = (screen_w - dw) / 2;
    int dy = (screen_h - dh) / 2;
    int bw = g_theme.glass ? 112 : 80;
    int bh = g_theme.glass ? 28  : 22;
    int cbx = g_theme.glass ? (dx + 30) : (dx + 20);
    int obx = g_theme.glass ? (dx + dw - 30 - bw) : (dx + 110);
    int oby = g_theme.glass ? (dy + dh - 40) : (dy + 48);
    if (out_dx) *out_dx = dx;
    if (out_dy) *out_dy = dy;
    if (out_dw) *out_dw = dw;
    if (out_dh) *out_dh = dh;
    if (out_cbx) *out_cbx = cbx;
    if (out_obx) *out_obx = obx;
    if (out_oby) *out_oby = oby;
    if (out_bw) *out_bw = bw;
    if (out_bh) *out_bh = bh;
}

static void draw_power_dialog(unsigned char* v)
{
    int dx = 0, dy = 0, dw = 0, dh = 0, cbx = 0, obx = 0, oby = 0, bw = 0, bh = 0;
    power_dialog_geom(&dx, &dy, &dw, &dh, &cbx, &obx, &oby, &bw, &bh);

    if (g_theme.glass) {
        const char* title = (power_confirm == 1)
            ? WM_TR("重新启动计算机", "Restart Computer")
            : WM_TR("关闭计算机", "Shut Down Computer");
        const char* msg = (power_confirm == 1)
            ? WM_TR("确定要立即重新启动系统吗？", "Are you sure you want to restart now?")
            : WM_TR("确定要立即关闭系统吗？", "Are you sure you want to shut down now?");
        const char* sub = WM_TR("请先保存正在进行的工作。", "Any unsaved work will be lost.");
        const char* ok_lbl = (power_confirm == 1)
            ? WM_TR("重新启动", "Restart")
            : WM_TR("关机", "Shut Down");

        wm_neko_draw_dialog_card(v, dx, dy, dw, dh, title);

        /* Circular power / restart emblem on the left. */
        int icx = dx + 34, icy = dy + 58;
        uint32_t badge_rgb = (power_confirm == 1) ? 0x003A86E8u : 0x00D94646u;
        for (int py = -14; py <= 14; py++) {
            for (int px = -14; px <= 14; px++) {
                int d2 = px * px + py * py;
                if (d2 <= 196) {
                    int a = (d2 <= 169) ? 232 : 130;
                    cpu_blend_weighted_pixel(v, screen_pitch, screen_bpp,
                                             icx + px, icy + py, badge_rgb, a);
                }
            }
        }
        /* White power glyph (ring + stem) or restart glyph (arc + arrow). */
        for (int py = -7; py <= 7; py++) {
            for (int px = -7; px <= 7; px++) {
                int d2 = px * px + py * py;
                if (d2 >= 25 && d2 <= 49) {
                    if (power_confirm == 1) {
                        if (!(py < -2 && px > 2)) {
                            cpu_blend_weighted_pixel(v, screen_pitch, screen_bpp,
                                                     icx + px, icy + py, 0x00FFFFFFu, 240);
                        }
                    } else {
                        if (!(py < -3 && px >= -3 && px <= 3)) {
                            cpu_blend_weighted_pixel(v, screen_pitch, screen_bpp,
                                                     icx + px, icy + py, 0x00FFFFFFu, 240);
                        }
                    }
                }
            }
        }
        if (power_confirm == 1) {
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, icx + 3, icy - 7, 4, 2, 0xF5FFFFFFu);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, icx + 5, icy - 7, 2, 4, 0xF5FFFFFFu);
        } else {
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, icx - 1, icy - 8, 2, 7, 0xF5FFFFFFu);
        }

        uint32_t tf = wm_ttf_flags(0u);
        font_draw_text_ttf(v, dx + 60, dy + 42, msg, 0x00181C28u, 13, tf | FONT_FLAG_BOLD);
        font_draw_text_ttf(v, dx + 60, dy + 61, sub, 0x00545C6Cu, 12, tf);

        int cancel_hov = (g_mouse_x >= cbx && g_mouse_x < cbx + bw &&
                          g_mouse_y >= oby && g_mouse_y < oby + bh);
        int ok_hov = (g_mouse_x >= obx && g_mouse_x < obx + bw &&
                      g_mouse_y >= oby && g_mouse_y < oby + bh);
        wm_neko_draw_button(v, cbx, oby, bw, bh, WM_TR("取消", "Cancel"),
                            0, cancel_hov, power_cancel_pressed);
        wm_neko_draw_button(v, obx, oby, bw, bh, ok_lbl,
                            (power_confirm == 1) ? 1 : 2, ok_hov, power_ok_pressed);
        return;
    }

    for(int y=dy;y<dy+dh;y++)for(int x=dx;x<dx+dw;x++)PUT_PIXEL(v, x, y, 8);
    for(int y=dy+2;y<dy+dh-2;y++)for(int x=dx+2;x<dx+dw-2;x++)PUT_PIXEL(v, x, y, 7);
    for(int x=dx+2;x<dx+dw-2;x++){PUT_PIXEL(v, x, dy+2, 15);PUT_PIXEL(v, x, dy+dh-3, 0);}
    for(int y=dy+2;y<dy+dh-2;y++){PUT_PIXEL(v, dx+2, y, 15);PUT_PIXEL(v, dx+dw-3, y, 0);}
    if (power_confirm == 1) {
        font_draw_text(v,dx+52,dy+10,WM_TR("重新启动？", "Restart?"),0);
        font_draw_text(v,dx+46,dy+28,WM_TR("确定要重启吗？", "Are you sure?"),0);
    } else {
        font_draw_text(v,dx+52,dy+10,WM_TR("关闭系统？", "Shutdown?"),0);
        font_draw_text(v,dx+46,dy+28,WM_TR("确定要关机吗？", "Are you sure?"),0);
    }
    int bx=cbx,by=oby;
    for(int y=by;y<by+bh;y++)for(int x=bx;x<bx+bw;x++)PUT_PIXEL(v, x, y, power_cancel_pressed?0:7);
    for(int x=bx;x<bx+bw;x++){PUT_PIXEL(v, x, by, power_cancel_pressed?0:15);PUT_PIXEL(v, x, by+bh-1, power_cancel_pressed?15:0);}
    for(int y=by;y<by+bh;y++){PUT_PIXEL(v, bx, y, power_cancel_pressed?0:15);PUT_PIXEL(v, bx+bw-1, y, power_cancel_pressed?15:0);}
    {
        const char* cancel_lbl = WM_TR("取消", "Cancel");
        font_draw_text(v, bx + (bw - font_text_width(cancel_lbl)) / 2, by + 3, cancel_lbl, power_cancel_pressed ? 15 : 0);
    }

    bx=obx;
    for(int y=by;y<by+bh;y++)for(int x=bx;x<bx+bw;x++)PUT_PIXEL(v, x, y, power_ok_pressed?4:4);
    for(int x=bx;x<bx+bw;x++){PUT_PIXEL(v, x, by, power_ok_pressed?0:12);PUT_PIXEL(v, x, by+bh-1, power_ok_pressed?12:0);}
    for(int y=by;y<by+bh;y++){PUT_PIXEL(v, bx, y, power_ok_pressed?0:12);PUT_PIXEL(v, bx+bw-1, y, power_ok_pressed?12:0);}
    {
        const char* ok_lbl = WM_TR("确定", "OK");
        font_draw_text(v, bx + (bw - font_text_width(ok_lbl)) / 2, by + 3, ok_lbl, 15);
    }
}

static void draw_uninit_disk_dialog(unsigned char* v)
{
    int dw = 280, dh = 86;
    int dx = (screen_w - dw) / 2;
    int dy = (screen_h - dh) / 2;
    int cbx = dx + 24, oby = dy + 52, obx = dx + 156;

    if (g_theme.glass) {
        wm_neko_draw_dialog_card(v, dx, dy, dw, dh,
                                 WM_TR("检测到未初始化磁盘", "Uninitialized Disk Detected"));
        font_draw_text_ttf(v, dx + 14, dy + 33,
                           WM_TR("是否立即初始化该磁盘？", "Initialize this drive now?"),
                           0x00242A38u, 12, wm_ttf_flags(0u));
        int ihov = (g_mouse_x >= cbx && g_mouse_x < cbx + 100 &&
                    g_mouse_y >= oby && g_mouse_y < oby + 22);
        int okhov = (g_mouse_x >= obx && g_mouse_x < obx + 100 &&
                     g_mouse_y >= oby && g_mouse_y < oby + 22);
        wm_neko_draw_button(v, cbx, oby, 100, 22, WM_TR("忽略", "Ignore"),
                            0, ihov, uninit_ignore_pressed);
        wm_neko_draw_button(v, obx, oby, 100, 22, WM_TR("初始化", "Initialize"),
                            1, okhov, uninit_init_pressed);
        return;
    }

    for(int y=dy;y<dy+dh;y++)for(int x=dx;x<dx+dw;x++)PUT_PIXEL(v, x, y, 8);
    for(int y=dy+2;y<dy+dh-2;y++)for(int x=dx+2;x<dx+dw-2;x++)PUT_PIXEL(v, x, y, 7);
    for(int x=dx+2;x<dx+dw-2;x++){PUT_PIXEL(v, x, dy+2, 15);PUT_PIXEL(v, x, dy+dh-3, 0);}
    for(int y=dy+2;y<dy+dh-2;y++){PUT_PIXEL(v, dx+2, y, 15);PUT_PIXEL(v, dx+dw-3, y, 0);}

    font_draw_text(v, dx+24, dy+12, WM_TR("检测到未初始化磁盘", "Uninitialized Disk Detected"), 0);
    font_draw_text(v, dx+32, dy+28, WM_TR("是否立即初始化该磁盘？", "Initialize this drive now?"), 0);

    for(int y=oby;y<oby+22;y++)for(int x=cbx;x<cbx+100;x++)PUT_PIXEL(v, x, y, uninit_ignore_pressed?0:7);
    for(int x=cbx;x<cbx+100;x++){PUT_PIXEL(v, x, oby, uninit_ignore_pressed?0:15);PUT_PIXEL(v, x, oby+21, uninit_ignore_pressed?15:0);}
    for(int y=oby;y<oby+22;y++){PUT_PIXEL(v, cbx, y, uninit_ignore_pressed?0:15);PUT_PIXEL(v, cbx+99, y, uninit_ignore_pressed?15:0);}
    {
        const char* ign = WM_TR("忽略", "Ignore");
        font_draw_text(v, cbx + (100 - font_text_width(ign)) / 2, oby + 3, ign, uninit_ignore_pressed ? 15 : 0);
    }

    for(int y=oby;y<oby+22;y++)for(int x=obx;x<obx+100;x++)PUT_PIXEL(v, x, y, uninit_init_pressed?0:7);
    for(int x=obx;x<obx+100;x++){PUT_PIXEL(v, x, oby, uninit_init_pressed?0:15);PUT_PIXEL(v, x, oby+21, uninit_init_pressed?15:0);}
    for(int y=oby;y<oby+22;y++){PUT_PIXEL(v, obx, y, uninit_init_pressed?0:15);PUT_PIXEL(v, obx+99, y, uninit_init_pressed?15:0);}
    {
        const char* ini = WM_TR("初始化", "Initialize");
        font_draw_text(v, obx + (100 - font_text_width(ini)) / 2, oby + 3, ini, uninit_init_pressed ? 15 : 0);
    }
}

static void wm_dyn_push_simple(wm_dyn_win_t* dw, uint32_t type);

static void alt_tab_rebuild_list(void) {
    alt_tab_count = 0;
    for (int i = WM_Z_COUNT - 1; i >= 0; i--) {
        int id = z_order[i];
        if (id >= WM_DYN_BASE && id < WM_DYN_BASE + WM_DYN_MAX) {
            const wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
            if (dw->used && alt_tab_count < WM_DYN_MAX) {
                alt_tab_win_ids[alt_tab_count++] = id;
            }
        }
    }
}

static void alt_tab_commit(int sel_idx) {
    if (sel_idx >= 0 && sel_idx < alt_tab_count) {
        int target_id = alt_tab_win_ids[sel_idx];
        if (target_id >= WM_DYN_BASE && target_id < WM_DYN_BASE + WM_DYN_MAX) {
            wm_dyn_win_t* dw = &g_dyn_wins[target_id - WM_DYN_BASE];
            if (dw->used) {
                dw->shaded = 0;
                bring_to_top(target_id);
                wm_dyn_push_simple(dw, PXE_EV_REDRAW);
            }
        }
    }
    alt_tab_active = 0;
    alt_tab_count = 0;
    alt_tab_sel = 0;
    redraw = 1;
    need_mr = 1;
}

static void alt_tab_popup_geom(int* out_x, int* out_y, int* out_w, int* out_h,
                               int* out_vis, int* out_first) {
    int row_h = g_theme.glass ? 26 : 20;
    int hdr_h = g_theme.glass ? 34 : 24;
    int ftr_h = g_theme.glass ? 26 : 22;
    int max_vis = (screen_h - 100) / row_h;
    if (max_vis > 10) max_vis = 10;
    if (max_vis < 3) max_vis = 3;
    int vis = alt_tab_count < max_vis ? alt_tab_count : max_vis;
    if (vis < 1) vis = 1;
    int first = 0;
    if (alt_tab_sel >= vis) first = alt_tab_sel - vis + 1;
    if (first + vis > alt_tab_count) first = alt_tab_count - vis;
    if (first < 0) first = 0;

    int dw = g_theme.glass ? 360 : 300;
    if (dw > screen_w - 24) dw = screen_w - 24;
    int dh = hdr_h + ftr_h + vis * row_h;
    int dx = (screen_w - dw) / 2;
    int dy = (screen_h - dh) / 2;
    if (out_x) *out_x = dx;
    if (out_y) *out_y = dy;
    if (out_w) *out_w = dw;
    if (out_h) *out_h = dh;
    if (out_vis) *out_vis = vis;
    if (out_first) *out_first = first;
}

static void draw_alt_tab_switcher(unsigned char* v) {
    if (!alt_tab_active || alt_tab_count <= 0) return;
    int dx = 0, dy = 0, dw = 0, dh = 0, vis = 0, first = 0;
    alt_tab_popup_geom(&dx, &dy, &dw, &dh, &vis, &first);

    if (g_theme.glass) {
        wm_neko_draw_dialog_card(v, dx, dy, dw, dh,
                                 WM_TR("切换窗口 (Alt+Tab)", "Switch Window (Alt+Tab)"));
        int list_y = dy + 34;
        int row_h = 26;
        uint32_t tf = wm_ttf_flags(0u);
        int fpx = g_theme.menu_font_px > 0 ? g_theme.menu_font_px : 13;

        for (int i = 0; i < vis && (first + i) < alt_tab_count; i++) {
            int idx = first + i;
            int ry = list_y + i * row_h;
            int wid = alt_tab_win_ids[idx];
            const wm_dyn_win_t* w = NULL;
            if (wid >= WM_DYN_BASE && wid < WM_DYN_BASE + WM_DYN_MAX &&
                g_dyn_wins[wid - WM_DYN_BASE].used) {
                w = &g_dyn_wins[wid - WM_DYN_BASE];
            }
            bool sel = (idx == alt_tab_sel);
            bool hov = (!sel && g_mouse_x >= dx + 10 && g_mouse_x < dx + dw - 10 &&
                        g_mouse_y >= ry && g_mouse_y < ry + row_h - 2);
            if (sel || hov) {
                wm_neko_draw_selection_box(v, dx + 10, ry, dw - 20, row_h - 2, sel ? 1 : 0);
            }
            /* Mini window icon glyph on the left of each row. */
            int gx = dx + 18, gy = ry + 5;
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, gx, gy, 14, 13,
                                sel ? 0xD8FFFFFFu : 0xB8F0F4FAu);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, gx, gy, 14, 4,
                                sel ? 0xE83A86E8u : 0xB07894B8u);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, gx, gy, 14, 1, 0x70284060u);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, gx, gy + 12, 14, 1, 0x70284060u);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, gx, gy, 1, 13, 0x70284060u);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, gx + 13, gy, 1, 13, 0x70284060u);

            char label[64];
            const char* raw_title = (w && w->title[0]) ? w->title : WM_TR("未命名窗口", "Untitled");
            if (w && w->shaded) {
                char clipped[40];
                utf8_clip_by_pixels(raw_title, dw - 110, 0, clipped, sizeof(clipped));
                int pos = 0;
                while (clipped[pos] && pos < (int)sizeof(label) - 16) {
                    label[pos] = clipped[pos];
                    pos++;
                }
                const char* tag = WM_TR(" (已折叠)", " (Shaded)");
                while (*tag && pos < (int)sizeof(label) - 1) label[pos++] = *tag++;
                label[pos] = '\0';
            } else {
                utf8_clip_by_pixels(raw_title, dw - 54, 0, label, sizeof(label));
            }
            uint32_t text_rgb = sel ? 0x00102038u : 0x00242834u;
            font_draw_text_ttf(v, dx + 38, ry + (row_h - 2 - fpx) / 2, label,
                               text_rgb, fpx, sel ? (tf | FONT_FLAG_BOLD) : tf);
        }

        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, dx + 10, dy + dh - 24, dw - 20, 1,
                            0x20000000u);
        const char* hint = WM_TR("松开 Alt 确认切换  ·  Esc 取消",
                                 "Release Alt to switch  ·  Esc cancel");
        font_draw_text_ttf(v, dx + 12, dy + dh - 19, hint, 0x00525A6Au, 11, tf);
        return;
    }

    for (int y = dy; y < dy + dh; y++) {
        for (int x = dx; x < dx + dw; x++) PUT_PIXEL(v, x, y, 7);
    }
    for (int x = dx; x < dx + dw; x++) {
        PUT_PIXEL(v, x, dy, 15);
        PUT_PIXEL(v, x, dy + dh - 1, 0);
    }
    for (int y = dy; y < dy + dh; y++) {
        PUT_PIXEL(v, dx, y, 15);
        PUT_PIXEL(v, dx + dw - 1, y, 0);
    }
    for (int y = dy + 2; y < dy + 20; y++) {
        for (int x = dx + 2; x < dx + dw - 2; x++) PUT_PIXEL(v, x, y, 1);
    }
    font_draw_text(v, dx + 8, dy + 3,
                   WM_TR("切换窗口 (Alt+Tab)", "Switch Window (Alt+Tab)"), 15);

    int list_y = dy + 24;
    for (int i = 0; i < vis && (first + i) < alt_tab_count; i++) {
        int idx = first + i;
        int ry = list_y + i * 20;
        int wid = alt_tab_win_ids[idx];
        const wm_dyn_win_t* w = NULL;
        if (wid >= WM_DYN_BASE && wid < WM_DYN_BASE + WM_DYN_MAX &&
            g_dyn_wins[wid - WM_DYN_BASE].used) {
            w = &g_dyn_wins[wid - WM_DYN_BASE];
        }
        bool sel = (idx == alt_tab_sel);
        if (sel) {
            for (int y = ry; y < ry + 18; y++) {
                for (int x = dx + 6; x < dx + dw - 6; x++) PUT_PIXEL(v, x, y, 1);
            }
        }
        char label[64];
        const char* raw_title = (w && w->title[0]) ? w->title : WM_TR("未命名窗口", "Untitled");
        if (w && w->shaded) {
            char clipped[40];
            utf8_clip_by_pixels(raw_title, dw - 86, 0, clipped, sizeof(clipped));
            int pos = 0;
            while (clipped[pos] && pos < (int)sizeof(label) - 16) {
                label[pos] = clipped[pos];
                pos++;
            }
            const char* tag = WM_TR(" (折叠)", " (Shaded)");
            while (*tag && pos < (int)sizeof(label) - 1) label[pos++] = *tag++;
            label[pos] = '\0';
        } else {
            utf8_clip_by_pixels(raw_title, dw - 24, 0, label, sizeof(label));
        }
        font_draw_text(v, dx + 12, ry + 1, label, sel ? 15 : 0);
    }

    const char* hint = WM_TR("松开 Alt 确认切换 | Esc 取消", "Release Alt to switch | Esc cancel");
    font_draw_text_small(v, dx + 8, dy + dh - 15, hint, 8);
}

static inline void put_rgb32_pixel(unsigned char* v, int px, int py, uint32_t rgb) {
    if (px < 0 || px >= screen_w || py < 0 || py >= screen_h) return;
    if (screen_bpp >= 32) {
        *(uint32_t*)(v + (size_t)py * (size_t)screen_pitch + (size_t)px * 4) = rgb & 0x00FFFFFFu;
    } else if (screen_bpp == 24) {
        unsigned char* p = v + (size_t)py * (size_t)screen_pitch + (size_t)px * 3;
        p[0] = (unsigned char)(rgb & 0xFFu);
        p[1] = (unsigned char)((rgb >> 8) & 0xFFu);
        p[2] = (unsigned char)((rgb >> 16) & 0xFFu);
    } else if (screen_bpp == 16) {
        uint8_t r = (uint8_t)((rgb >> 16) & 0xFFu);
        uint8_t g = (uint8_t)((rgb >> 8) & 0xFFu);
        uint8_t b = (uint8_t)(rgb & 0xFFu);
        *(uint16_t*)(v + (size_t)py * (size_t)screen_pitch + (size_t)px * 2) = RGB16(r, g, b);
    } else {
        uint32_t r = ((rgb >> 16) & 0xFFu) * 5u / 255u;
        uint32_t g = ((rgb >> 8) & 0xFFu) * 5u / 255u;
        uint32_t b = (rgb & 0xFFu) * 5u / 255u;
        v[(size_t)py * (size_t)screen_pitch + (size_t)px] = (unsigned char)(32u + r + g * 6u + b * 36u);
    }
}

static void blit_dyn_client_rect(unsigned char* v, const wm_dyn_win_t* dw,
                                 int rx0, int ry0, int rw, int rh) {
    if (!v || dw->shaded || !dw->canvas_kvirt) return;
    int fs = win_is_fullscreen(dw);
    int ww_cur = fs ? dw->client_w : win_frame_w(dw->client_w);
    int wh_cur = fs ? dw->client_h : win_frame_h(dw->client_h);
    int is_rs = (!fs && (dw->flags & PXE_WIN_RESIZABLE)) ? 1 : 0;

    int cw = dw->client_w;
    int ch = dw->client_h;
    if (cw > dw->alloc_stride) cw = dw->alloc_stride;
    if (ch > dw->alloc_h) ch = dw->alloc_h;

    if (rx0 < 0) { rw += rx0; rx0 = 0; }
    if (ry0 < 0) { rh += ry0; ry0 = 0; }
    int rx1 = rx0 + rw;
    int ry1 = ry0 + rh;
    if (rx1 > cw) rx1 = cw;
    if (ry1 > ch) ry1 = ch;
    if (rx0 >= rx1 || ry0 >= ry1) return;

    int cx0 = 0, cy0 = 0;
    win_client_origin(dw, &cx0, &cy0);
    const uint8_t* front_base = (const uint8_t*)dw->canvas_kvirt +
                                (size_t)dw->front_buf * dw->slot_bytes;

    int rx_clip0 = rx0;
    int rx_clip1 = rx1;
    if (cx0 + rx_clip0 < 0) rx_clip0 = -cx0;
    if (cx0 + rx_clip1 > screen_w) rx_clip1 = screen_w - cx0;
    int span = rx_clip1 - rx_clip0;

    if (span > 0) {
        if (dw->format == PXE_CANVAS_RGB32) {
            int round_bot = (!fs && g_theme.glass &&
                             g_theme.corner_radius >= WM_THEME_CORNER_RADIUS_CRYSTAL &&
                             cw >= WM_THEME_CLIENT_CORNER_R * 2 &&
                             ch >= WM_THEME_CLIENT_CORNER_R);
            if (screen_bpp == 32 && !round_bot) {
                size_t copy_bytes = (size_t)span * 4U;
                for (int ry = ry0; ry < ry1; ry++) {
                    if (((ry - ry0) & 31) == 31) scheduler_compositor_pointer_checkpoint();
                    int sy = cy0 + ry;
                    if (sy < 0 || sy >= screen_h) continue;
                    const uint8_t* src = front_base + (size_t)ry * (size_t)dw->pitch +
                                         (size_t)rx_clip0 * 4U;
                    uint8_t* dst = v + (size_t)sy * (size_t)screen_pitch +
                                   (size_t)(cx0 + rx_clip0) * 4U;
                    memcpy(dst, src, copy_bytes);
                }
            } else {
                for (int ry = ry0; ry < ry1; ry++) {
                    if (((ry - ry0) & 31) == 31) scheduler_compositor_pointer_checkpoint();
                    int sy = cy0 + ry;
                    if (sy < 0 || sy >= screen_h) continue;
                    const uint32_t* src = (const uint32_t*)(front_base +
                                                            (size_t)ry * (size_t)dw->pitch);
                    int in_bot = (round_bot && ry >= ch - WM_THEME_CLIENT_CORNER_R);
                    if (!in_bot && screen_bpp == 32) {
                        uint8_t* dst = v + (size_t)sy * (size_t)screen_pitch +
                                       (size_t)(cx0 + rx_clip0) * 4U;
                        memcpy(dst, src + rx_clip0, (size_t)span * 4U);
                    } else {
                        int cy_c = ch - 1 - ry;
                        for (int rx = rx_clip0; rx < rx_clip1; rx++) {
                            uint32_t rgb = src[rx] & 0x00FFFFFFu;
                            if (in_bot) {
                                int cx_c = -1;
                                if (rx < WM_THEME_CLIENT_CORNER_R) cx_c = rx;
                                else if (rx >= cw - WM_THEME_CLIENT_CORNER_R) cx_c = cw - 1 - rx;
                                if (cx_c >= 0) {
                                    uint8_t ca = wm_client_corner6_alpha[cy_c][cx_c];
                                    if (ca == 0u) continue;
                                    if (ca < 255u) {
                                        cpu_blend_weighted_pixel(v, screen_pitch, screen_bpp,
                                                                 cx0 + rx, sy, rgb, (int)ca);
                                        continue;
                                    }
                                }
                            }
                            put_rgb32_pixel(v, cx0 + rx, sy, rgb);
                        }
                    }
                }
            }
        } else if (dw->format == PXE_CANVAS_RGB565) {
            if (screen_bpp == 16) {
                size_t copy_bytes = (size_t)span * 2U;
                for (int ry = ry0; ry < ry1; ry++) {
                    if (((ry - ry0) & 31) == 31) scheduler_compositor_pointer_checkpoint();
                    int sy = cy0 + ry;
                    if (sy < 0 || sy >= screen_h) continue;
                    const uint8_t* src = front_base + (size_t)ry * (size_t)dw->pitch +
                                         (size_t)rx_clip0 * 2U;
                    uint8_t* dst = v + (size_t)sy * (size_t)screen_pitch +
                                   (size_t)(cx0 + rx_clip0) * 2U;
                    memcpy(dst, src, copy_bytes);
                }
            } else {
                for (int ry = ry0; ry < ry1; ry++) {
                    if (((ry - ry0) & 31) == 31) scheduler_compositor_pointer_checkpoint();
                    int sy = cy0 + ry;
                    if (sy < 0 || sy >= screen_h) continue;
                    const uint16_t* src = (const uint16_t*)(front_base +
                                                            (size_t)ry * (size_t)dw->pitch);
                    for (int rx = rx_clip0; rx < rx_clip1; rx++) {
                        uint16_t c16 = src[rx];
                        uint32_t r5 = (c16 >> 11) & 0x1FU;
                        uint32_t g6 = (c16 >> 5) & 0x3FU;
                        uint32_t b5 = c16 & 0x1FU;
                        uint32_t rgb = (((r5 << 3) | (r5 >> 2)) << 16) |
                                       (((g6 << 2) | (g6 >> 4)) << 8) |
                                       ((b5 << 3) | (b5 >> 2));
                        put_rgb32_pixel(v, cx0 + rx, sy, rgb);
                    }
                }
            }
        } else {
            for (int ry = ry0; ry < ry1; ry++) {
                if (((ry - ry0) & 31) == 31) scheduler_compositor_pointer_checkpoint();
                int sy = cy0 + ry;
                if (sy < 0 || sy >= screen_h) continue;
                const uint8_t* src = front_base + (size_t)ry * (size_t)dw->pitch;
                for (int rx = rx_clip0; rx < rx_clip1; rx++) {
                    uint8_t c = src[rx];
                    if (c != 255) {
                        PUT_PIXEL(v, cx0 + rx, sy, c);
                    }
                }
            }
        }
    }

    if (is_rs && !(g_theme.glass && g_theme.corner_radius >= WM_THEME_CORNER_RADIUS_CRYSTAL)) {
        int c = 10;
        int grip_rx0 = dw->client_w + 1 - c;
        int grip_ry0 = dw->client_h + 1 - c;
        if (rx1 > grip_rx0 && ry1 > grip_ry0) {
            for (int i = 0; i < c; i++) {
                int py = dw->y + wh_cur - c + i;
                int dry = py - cy0;
                if (dry < ry0 || dry >= ry1 || py < 0 || py >= screen_h) continue;
                for (int j = 0; j <= i; j++) {
                    int px = dw->x + ww_cur - c + j;
                    int drx = px - cx0;
                    if (drx >= rx0 && drx < rx1 && px >= 0 && px < screen_w) {
                        PUT_PIXEL(v, px, py, 8);
                    }
                }
            }
        }
    }
}

static void wm_build_neko_frame(wm_neko_frame_t* f, const wm_dyn_win_t* dw,
                                int win_id, int active) {
    int ww = win_frame_w(dw->client_w);
    int wh = dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h);
    memset(f, 0, sizeof(*f));
    f->x = dw->x;
    f->y = dw->y;
    f->w = ww;
    f->h = wh;
    f->client_w = dw->client_w;
    f->client_h = dw->client_h;
    f->shaded = dw->shaded ? 1 : 0;
    f->active = active ? 1 : 0;
    f->resizable = (dw->flags & PXE_WIN_RESIZABLE) ? 1 : 0;
    f->can_maximize = win_can_maximize(dw) ? 1 : 0;
    f->maximized = win_is_maximized(dw) ? 1 : 0;
    f->no_close = (dw->flags & PXE_WIN_NO_CLOSE) ? 1 : 0;
    f->btn_close_x = win_btn_close_x(dw->x);
    f->btn_min_x = win_btn_min_x(dw->x, ww);
    f->btn_max_x = win_btn_max_x(dw->x, ww);
    f->btn_y = win_btn_draw_y(dw->y);
    f->close_pressed = (clp && (clw - 1) == win_id) ? 1 : 0;
    f->min_pressed = (mip && (miw - 1) == win_id) ? 1 : 0;
    f->max_pressed = (mxp && (mxw - 1) == win_id) ? 1 : 0;
    f->hover_btn = (g_hover_btn_win == win_id) ? g_hover_btn : 0;
    f->hover_anim[0] = dw->hover_anim[0];
    f->hover_anim[1] = dw->hover_anim[1];
    f->hover_anim[2] = dw->hover_anim[2];
}

/* Collect the opaque rectangles of all windows below z_idx in Z-order. */
static void wm_collect_below_rects(int z_idx, cpu_rect_t* out, int* out_count) {
    int n = 0;
    for (int j = 0; j < z_idx && j < WM_Z_COUNT; j++) {
        int id = z_order[j];
        if (id < WM_DYN_BASE || id >= WM_DYN_BASE + WM_DYN_MAX) continue;
        const wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
        if (!dw->used) continue;
        if (win_is_fullscreen(dw)) {
            if (n < CPU_GLASS_MAX_OCCLUDERS) {
                out[n].x = dw->x;
                out[n].y = dw->y;
                out[n].w = dw->client_w;
                out[n].h = dw->client_h;
                n++;
            }
            continue;
        }
        if (n < CPU_GLASS_MAX_OCCLUDERS) {
            out[n].x = dw->x;
            out[n].y = dw->y;
            out[n].w = win_frame_w(dw->client_w);
            out[n].h = dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h);
            n++;
        }
    }
    if (out_count) *out_count = n;
}

static void blit_dyn_window(unsigned char* v, const wm_dyn_win_t* dw, int active,
                            const cpu_rect_t* below, int below_count, int win_id) {
    int fs = win_is_fullscreen(dw);
    int ww_cur = fs ? dw->client_w : win_frame_w(dw->client_w);
    int wh_cur = fs ? dw->client_h : (dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h));
    int no_cl = (dw->flags & PXE_WIN_NO_CLOSE) ? 1 : 0;
    int is_rs = (!fs && (dw->flags & PXE_WIN_RESIZABLE)) ? 1 : 0;

    if (!fs) {
        if (g_theme.glass) {
            wm_neko_frame_t f;
            wm_build_neko_frame(&f, dw, win_id, active);
            wm_neko_draw_window(v, &f, dw->title, below, below_count,
                                g_geom_generation);
        } else {
            window_ex(v, dw->x, dw->y, dw->title, ww_cur, wh_cur, is_rs, active, no_cl,
                      win_can_maximize(dw));
        }
    }
    blit_dyn_client_rect(v, dw, 0, 0, dw->client_w, dw->client_h);
    /* Lightweight open fade-in veil (Neko Basic/Crystal only). */
    int open_veil = wm_open_veil_alpha(dw);
    if (open_veil > 0) {
        int vx = dw->x;
        int vy = dw->y;
        int vw = ww_cur;
        int vh = wh_cur;
        if (vx < 0) { vw += vx; vx = 0; }
        if (vy < 0) { vh += vy; vy = 0; }
        if (vx + vw > screen_w) vw = screen_w - vx;
        if (vy + vh > screen_h) vh = screen_h - vy;
        if (vw > 0 && vh > 0) {
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, vx, vy, vw, vh,
                                ((uint32_t)open_veil << 24) | WM_GPU_ANIM_OPEN_RGB);
            int ba = open_veil * 2;
            if (ba > 255) ba = 255;
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, vx, vy, vw, 1,
                                ((uint32_t)ba << 24) | 0x00FFFFFFu);
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, vx, vy + vh - 1, vw, 1,
                                ((uint32_t)ba << 24) | 0x00D8E0F0u);
        }
    }
}

static void format_hex64(uint64_t val, char* out) {
    static const char hex[] = "0123456789ABCDEF";
    out[0] = '0';
    out[1] = 'x';
    for (int i = 0; i < 16; i++) {
        out[2 + i] = hex[(val >> ((15 - i) * 4)) & 0xFu];
    }
    out[18] = '\0';
}

static size_t crash_append_str(char* dst, size_t cap, size_t pos, const char* src) {
    if (!dst || cap == 0 || pos >= cap - 1 || !src) return pos;
    while (*src && pos < cap - 1) {
        dst[pos++] = *src++;
    }
    dst[pos] = '\0';
    return pos;
}

static size_t crash_append_u32(char* dst, size_t cap, size_t pos, uint32_t val) {
    char rev[16];
    int n = 0;
    if (val == 0) {
        rev[n++] = '0';
    } else {
        while (val > 0 && n < (int)sizeof(rev)) {
            rev[n++] = (char)('0' + (val % 10u));
            val /= 10u;
        }
    }
    while (n > 0 && pos < cap - 1) {
        dst[pos++] = rev[--n];
    }
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

static void draw_crash_dialog(unsigned char* v) {
    int dw = 380, dh = 144;
    int dx = (screen_w - dw) / 2;
    int dy = (screen_h - dh) / 2;

    if (g_theme.glass) {
        wm_neko_draw_dialog_card(v, dx, dy, dw, dh,
                                 WM_TR("应用程序已停止工作", "Application Crashed"));
    } else {
        for(int y=dy;y<dy+dh;y++)for(int x=dx;x<dx+dw;x++)PUT_PIXEL(v, x, y, 0);
        for(int y=dy+2;y<dy+dh-2;y++)for(int x=dx+2;x<dx+dw-2;x++)PUT_PIXEL(v, x, y, 15);
        for(int y=dy+4;y<dy+dh-4;y++)for(int x=dx+4;x<dx+dw-4;x++) {
            if (y==dy+4||y==dy+dh-5||x==dx+4||x==dx+dw-5) PUT_PIXEL(v, x, y, 0);
            else PUT_PIXEL(v, x, y, 7);
        }
    }

    /* Classic Mac System Bomb Icon (scaled 2x at dx+16, dy+18 or dy+36 in Neko) */
    int bx0 = dx + 16, by0 = g_theme.glass ? (dy + 40) : (dy + 18);
    for (int iy = 4; iy < 15; iy++) {
        for (int ix = 2; ix < 13; ix++) {
            int ddx = ix - 7, ddy = iy - 9;
            if (ddx*ddx + ddy*ddy <= 24) {
                unsigned char col = (ix == 5 && iy == 7) ? 15 : 0;
                PUT_PIXEL(v, bx0+ix*2, by0+iy*2, col);
                PUT_PIXEL(v, bx0+ix*2+1, by0+iy*2, col);
                PUT_PIXEL(v, bx0+ix*2, by0+iy*2+1, col);
                PUT_PIXEL(v, bx0+ix*2+1, by0+iy*2+1, col);
            }
        }
    }
    for (int k = 0; k < 4; k++) {
        PUT_PIXEL(v, bx0+18+k, by0+8-k, 8);
        PUT_PIXEL(v, bx0+19+k, by0+8-k, 0);
    }
    PUT_PIXEL(v, bx0+23, by0+3, 14); PUT_PIXEL(v, bx0+24, by0+2, 12);
    PUT_PIXEL(v, bx0+22, by0+2, 12); PUT_PIXEL(v, bx0+25, by0+4, 14);

    char line1[64];
    line1[0] = '\0';
    size_t p1 = crash_append_str(line1, sizeof(line1), 0, WM_TR("应用: ", "App: "));
    p1 = crash_append_str(line1, sizeof(line1), p1, crash_app_name);
    p1 = crash_append_str(line1, sizeof(line1), p1, " (PID ");
    p1 = crash_append_u32(line1, sizeof(line1), p1, crash_pid);
    (void)crash_append_str(line1, sizeof(line1), p1, ")");

    char line2[64];
    line2[0] = '\0';
    size_t p2 = crash_append_str(line2, sizeof(line2), 0, "Fault: ");
    (void)crash_append_str(line2, sizeof(line2), p2, crash_exc_name);

    char rip_hex[20];
    format_hex64(crash_rip, rip_hex);
    char line3[64];
    line3[0] = '\0';
    size_t p3 = crash_append_str(line3, sizeof(line3), 0, "RIP: ");
    (void)crash_append_str(line3, sizeof(line3), p3, rip_hex);

    char cr2_hex[20];
    format_hex64(crash_cr2, cr2_hex);
    char line4[64];
    line4[0] = '\0';
    size_t p4 = crash_append_str(line4, sizeof(line4), 0, "CR2: ");
    (void)crash_append_str(line4, sizeof(line4), p4, cr2_hex);

    int obx = dx + dw - 96, oby = dy + dh - 32;
    if (g_theme.glass) {
        uint32_t tf = wm_ttf_flags(0u);
        font_draw_text_ttf(v, dx + 54, dy + 36, line1, 0x00181C28u, 13, tf | FONT_FLAG_BOLD);
        font_draw_text_ttf(v, dx + 54, dy + 54, line2, 0x00C02828u, 12, tf);
        font_draw_text_ttf(v, dx + 54, dy + 72, line3, 0x004A5260u, 12, tf);
        font_draw_text_ttf(v, dx + 54, dy + 88, line4, 0x004A5260u, 12, tf);
        int hov = (g_mouse_x >= obx && g_mouse_x < obx + 80 &&
                   g_mouse_y >= oby && g_mouse_y < oby + 22);
        wm_neko_draw_button(v, obx, oby, 80, 22, WM_TR("确定", "OK"),
                            1, hov, crash_ok_pressed);
        return;
    }

    font_draw_text(v, dx + 54, dy + 14, WM_TR("抱歉，应用程序发生崩溃。", "Sorry, an application crashed."), 0);
    font_draw_text(v, dx + 54, dy + 34, line1, 0);
    font_draw_text(v, dx + 54, dy + 52, line2, 4);
    font_draw_text(v, dx + 54, dy + 70, line3, 8);
    font_draw_text(v, dx + 54, dy + 88, line4, 8);

    for(int y=oby;y<oby+22;y++)for(int x=obx;x<obx+80;x++)PUT_PIXEL(v, x, y, crash_ok_pressed?0:7);
    for(int x=obx;x<obx+80;x++){PUT_PIXEL(v, x, oby, crash_ok_pressed?0:15);PUT_PIXEL(v, x, oby+21, crash_ok_pressed?15:0);}
    for(int y=oby;y<oby+22;y++){PUT_PIXEL(v, obx, y, crash_ok_pressed?0:15);PUT_PIXEL(v, obx+79, y, crash_ok_pressed?15:0);}
    font_draw_text(v, obx + 32, oby + 3, "OK", crash_ok_pressed ? 15 : 0);
}

static void draw_r0_confirm_dialog(unsigned char* v) {
    int dw = 380, dh = 124;
    int dx = (screen_w - dw) / 2;
    int dy = (screen_h - dh) / 2;
    int cbx = dx + 40, oby = dy + 86, obx = dx + 210;

    char disp_path[128];
    utf8_clip_by_pixels(r0_confirm_path, 340, 0, disp_path, sizeof(disp_path));

    if (g_theme.glass) {
        wm_neko_draw_dialog_card(v, dx, dy, dw, dh,
                                 WM_TR("Ring 0 内核可执行程序", "Ring 0 Kernel Executable"));
        int tx0 = dx + 26, ty0 = dy + 36;
        for (int r = 0; r < 22; r++) {
            int half = r / 2;
            for (int c = -half; c <= half; c++) {
                uint32_t col = (r == 21 || c == -half || c == half) ? 0xE0B07000u : 0xF0F5C238u;
                cpu_blend_argb_pixel(v, screen_pitch, screen_bpp, tx0 + c, ty0 + r, col);
            }
        }
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, tx0, ty0 + 7, 2, 7, 0xF01E1E28u);
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, tx0, ty0 + 16, 2, 2, 0xF01E1E28u);

        uint32_t tf = wm_ttf_flags(0u);
        font_draw_text_ttf(v, dx + 50, dy + 38,
                           WM_TR("是否授予完全 Ring 0 硬件权限？", "Grant full Ring 0 hardware access?"),
                           0x00181C28u, 13, tf | FONT_FLAG_BOLD);
        font_draw_text_ttf(v, dx + 50, dy + 58, disp_path, 0x00245AA8u, 12, tf);
        int chov = (g_mouse_x >= cbx && g_mouse_x < cbx + 110 &&
                    g_mouse_y >= oby && g_mouse_y < oby + 22);
        int ohov = (g_mouse_x >= obx && g_mouse_x < obx + 130 &&
                    g_mouse_y >= oby && g_mouse_y < oby + 22);
        wm_neko_draw_button(v, cbx, oby, 110, 22, WM_TR("取消", "Cancel"),
                            0, chov, r0_cancel_pressed);
        wm_neko_draw_button(v, obx, oby, 130, 22, WM_TR("运行 (Ring 0)", "Run (Ring 0)"),
                            2, ohov, r0_run_pressed);
        return;
    }

    for(int y=dy;y<dy+dh;y++)for(int x=dx;x<dx+dw;x++)PUT_PIXEL(v, x, y, 8);
    for(int y=dy+2;y<dy+dh-2;y++)for(int x=dx+2;x<dx+dw-2;x++)PUT_PIXEL(v, x, y, 7);
    for(int x=dx+2;x<dx+dw-2;x++){PUT_PIXEL(v, x, dy+2, 15);PUT_PIXEL(v, x, dy+dh-3, 0);}
    for(int y=dy+2;y<dy+dh-2;y++){PUT_PIXEL(v, dx+2, y, 15);PUT_PIXEL(v, dx+dw-3, y, 0);}

    /* Yellow Warning Triangle */
    int tx0 = dx + 26, ty0 = dy + 16;
    for (int r = 0; r < 24; r++) {
        int half = r / 2;
        for (int c = -half; c <= half; c++) {
            unsigned char col = (r == 23 || c == -half || c == half) ? 0 : 14;
            PUT_PIXEL(v, tx0 + c, ty0 + r, col);
        }
    }
    for (int r = 7; r <= 15; r++) { PUT_PIXEL(v, tx0, ty0 + r, 0); PUT_PIXEL(v, tx0 + 1, ty0 + r, 0); }
    PUT_PIXEL(v, tx0, ty0 + 19, 0); PUT_PIXEL(v, tx0 + 1, ty0 + 19, 0);

    font_draw_text(v, dx + 52, dy + 14, WM_TR("Ring 0 内核可执行程序", "Ring 0 Kernel Executable"), 4);
    font_draw_text(v, dx + 52, dy + 34, WM_TR("是否授予完全 Ring 0 硬件权限？", "Grant full Ring 0 hardware access?"), 0);

    font_draw_text(v, dx + 20, dy + 56, disp_path, 1);

    for(int y=oby;y<oby+22;y++)for(int x=cbx;x<cbx+110;x++)PUT_PIXEL(v, x, y, r0_cancel_pressed?0:7);
    for(int x=cbx;x<cbx+110;x++){PUT_PIXEL(v, x, oby, r0_cancel_pressed?0:15);PUT_PIXEL(v, x, oby+21, r0_cancel_pressed?15:0);}
    for(int y=oby;y<oby+22;y++){PUT_PIXEL(v, cbx, y, r0_cancel_pressed?0:15);PUT_PIXEL(v, cbx+109, y, r0_cancel_pressed?15:0);}
    {
        const char* cl = WM_TR("取消", "Cancel");
        font_draw_text(v, cbx + (110 - font_text_width(cl)) / 2, oby + 3, cl, r0_cancel_pressed ? 15 : 0);
    }

    for(int y=oby;y<oby+22;y++)for(int x=obx;x<obx+130;x++)PUT_PIXEL(v, x, y, 4);
    for(int x=obx;x<obx+130;x++){PUT_PIXEL(v, x, oby, r0_run_pressed?0:12);PUT_PIXEL(v, x, oby+21, r0_run_pressed?12:0);}
    for(int y=oby;y<oby+22;y++){PUT_PIXEL(v, obx, y, r0_run_pressed?0:12);PUT_PIXEL(v, obx+129, y, r0_run_pressed?12:0);}
    {
        const char* rl = WM_TR("运行 (Ring 0)", "Run (Ring 0)");
        font_draw_text(v, obx + (130 - font_text_width(rl)) / 2, oby + 3, rl, 15);
    }
}

static wm_dyn_win_t* get_active_pxe_menubar_win(void) {
    int active_id = top_visible_win_id();
    if (active_id >= WM_DYN_BASE && active_id < WM_DYN_BASE + WM_DYN_MAX) {
        wm_dyn_win_t* dw = &g_dyn_wins[active_id - WM_DYN_BASE];
        if (dw->used && dw->has_menu && dw->menu_bar.menu_count > 0) {
            return dw;
        }
    }
    return NULL;
}

static void get_pxe_menu_span(const pxe_menu_bar_t* mb, int idx, int* out_x, int* out_w) {
    int cur_x = 30;
    for (int i = 0; i < mb->menu_count && i < PXE_MAX_MENUS; i++) {
        int tw = wm_menu_text_width(mb->menus[i].title) + 16;
        if (tw < 40) tw = 40;
        if (i == idx) {
            *out_x = cur_x;
            *out_w = tw;
            return;
        }
        cur_x += tw + 4;
    }
    *out_x = cur_x;
    *out_w = 40;
}

static void draw_others(unsigned char* v, int dgw)
{
    int active_win = top_visible_win_id();
    for (int i = 0; i < WM_Z_COUNT; i++) {
        int id = z_order[i];
        if (id + 1 == dgw) continue;
        if (id >= WM_DYN_BASE && id < WM_DYN_BASE + WM_DYN_MAX) {
            const wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
            if (dw->used) {
                cpu_rect_t below[CPU_GLASS_MAX_OCCLUDERS];
                int below_count = 0;
                wm_collect_below_rects(i, below, &below_count);
                blit_dyn_window(v, dw, (active_win == id), below, below_count, id);
                scheduler_compositor_pointer_checkpoint();
            }
        }
    }
}

static void draw_all(unsigned char* v)
{
    draw_others(v, 0);
}

static void draw_menu_popup(unsigned char* v, int x, int y, int w, int h)
{
    if (g_theme.glass) {
        wm_neko_draw_glass_popup(v, x, y, w, h);
        return;
    }
    for(int py = y; py < y + h && py < screen_h; py++) {
        for(int px = x; px < x + w && px < screen_w; px++) {
            PUT_PIXEL(v, px, py, 15);
        }
    }
    for(int px = x; px < x + w && px < screen_w; px++) {
        PUT_PIXEL(v, px, y, 0);
        PUT_PIXEL(v, px, y + h - 1, 0);
    }
    for(int py = y; py < y + h && py < screen_h; py++) {
        PUT_PIXEL(v, x, py, 0);
        PUT_PIXEL(v, x + w - 1, py, 0);
    }
    for(int py = y + 2; py < y + h + 2 && py < screen_h; py++) {
        if (x + w < screen_w) PUT_PIXEL(v, x + w, py, 0);
        if (x + w + 1 < screen_w) PUT_PIXEL(v, x + w + 1, py, 0);
    }
    for(int px = x + 2; px < x + w + 2 && px < screen_w; px++) {
        if (y + h < screen_h) PUT_PIXEL(v, px, y + h, 0);
        if (y + h + 1 < screen_h) PUT_PIXEL(v, px, y + h + 1, 0);
    }
}

static void draw_net_tooltip(unsigned char* v) {
    if (!g_net_hover) return;

    net_info_t info;
    net_get_info(&info);
    if (!info.present) return;

    char line1[64];
    char line2[64];
    line2[0] = '\0';

    if (info.type == NEKO_NET_IFACE_TYPE_WIFI && info.link_up) {
        strcpy(line1, WM_TR("Wi-Fi 已连接", "Wi-Fi connected"));
        if (info.ssid[0]) {
            strncpy(line1, info.ssid, sizeof(line1) - 1);
            line1[sizeof(line1) - 1] = '\0';
        }
        line2[0] = 0;
        if (info.name[0]) {
            strncpy(line2, info.name, sizeof(line2) - 1);
            line2[sizeof(line2) - 1] = '\0';
        }
        if (info.ip) {
            size_t used = strlen(line2);
            if (used + 6 < sizeof(line2)) {
                strcpy(line2 + used, " · ");
                format_ipv4_text(info.ip, line2 + used + 3, sizeof(line2) - used - 3);
            }
        }
    } else if (info.link_up) {
        strcpy(line1, WM_TR("网络已连接", "Network connected"));
        line2[0] = 0;
        if (info.name[0]) {
            strncpy(line2, info.name, sizeof(line2) - 1);
            line2[sizeof(line2) - 1] = '\0';
        }
        if (info.ip != 0) {
            size_t used = strlen(line2);
            if (used + 7 < sizeof(line2)) {
                strcpy(line2 + used, " IPv4 ");
                format_ipv4_text(info.ip, line2 + used + 6, sizeof(line2) - used - 6);
            }
        } else {
            strcpy(line2, WM_TR("等待 DHCP 地址", "Waiting for DHCP"));
        }
    } else {
        strcpy(line1, WM_TR("网络未连接", "Network not connected"));
        strcpy(line2, WM_TR("网卡: ", "Adapter: "));
        size_t used = strlen(line2);
        if (used < sizeof(line2) - 1) {
            strncpy(line2 + used, info.driver, sizeof(line2) - used - 1);
            line2[sizeof(line2) - 1] = '\0';
        }
    }

    int tw1 = font_text_width(line1);
    int tw2 = line2[0] ? font_text_width(line2) : 0;
    int text_w = tw1 > tw2 ? tw1 : tw2;
    int box_w = text_w + 12;
    if (box_w < 72) box_w = 72;
    if (box_w > screen_w - 4) box_w = screen_w - 4;

    int span_x = 0, span_w = 0;
    notification_net_span(&span_x, &span_w);
    int box_x = span_x + (span_w - box_w) / 2;
    if (box_x < 2) box_x = 2;
    if (box_x + box_w > screen_w - 2) box_x = screen_w - box_w - 2;

    int box_h = line2[0] ? 42 : 26;
    int tip_y = g_theme.menubar_h + 2;
    draw_menu_popup(v, box_x, tip_y, box_w, box_h);
    wm_text_pal(v, box_x + 6, tip_y + 4, line1, 0);
    if (line2[0]) {
        wm_text_pal(v, box_x + 6, tip_y + 20, line2, 0);
    }
}

static void wm_menu_popup_hover(unsigned char* v, int px, int py, int pw,
                                int cnt, int item_y) {
    if (!g_theme.glass) return;
    (void)py;
    if (g_mouse_x < px || g_mouse_x >= px + pw) return;
    if (g_mouse_y < item_y || g_mouse_y >= item_y + cnt * 18) return;
    int idx = (g_mouse_y - item_y) / 18;
    if (idx < 0 || idx >= cnt) return;
    wm_neko_draw_hover_item(v, px + 2, item_y + idx * 18 - 1, pw - 4, 16);
}

static void draw_menubar(unsigned char* v)
{
    bool install_mode = ui_install_mode_requested();
    wm_dyn_win_t* pxe_mb_win = (!install_mode) ? get_active_pxe_menubar_win() : NULL;
    int mb_h = g_theme.menubar_h;
    int popup_y = mb_h;
    int item_y = popup_y + 4;
    int hl_y0 = 2;
    int hl_y1 = mb_h - 3;
    int text_y = wm_bar_text_y();

    if (g_theme.glass) {
        wm_neko_draw_menubar_glass(v, mb_h);
    } else {
        for(int y=0; y<mb_h; y++) for(int x=0; x<screen_w; x++) PUT_PIXEL(v, x, y, 15);
        for(int x=0; x<screen_w; x++) PUT_PIXEL(v, x, mb_h, 0);
    }
    int logo_y0 = (mb_h - 12) / 2;
    for(int y=logo_y0; y<logo_y0+12; y++) for(int x=10; x<22; x++) PUT_PIXEL(v, x, y, (y/2)%6+1);

    if (menu_open && install_mode && menu_index != 4) {
        menu_open = 0;
        menu_index = -1;
    }

    if (pxe_mb_win) {
        const pxe_menu_bar_t* mb = &pxe_mb_win->menu_bar;
        for (int m = 0; m < mb->menu_count && m < PXE_MAX_MENUS; m++) {
            int mx_pos = 0, mw = 0;
            get_pxe_menu_span(mb, m, &mx_pos, &mw);
            if (menu_open && menu_index == m) {
                if (g_theme.glass) {
                    wm_neko_draw_hover_item(v, mx_pos - 4, 2, mw, mb_h - 4);
                } else {
                    for (int y = hl_y0; y <= hl_y1; y++) {
                        for (int x = mx_pos - 4; x < mx_pos + mw - 4 && x < screen_w; x++) {
                            PUT_PIXEL(v, x, y, 1);
                        }
                    }
                }
                wm_text_pal(v, mx_pos + 4, text_y, mb->menus[m].title, 15);
            } else {
                wm_text_pal(v, mx_pos + 4, text_y, mb->menus[m].title, 0);
            }
        }
        if (menu_open) {
            if (menu_index == 4) {
                draw_menu_popup(v, 4, popup_y, 176, 5*18+4);
                wm_menu_popup_hover(v, 4, popup_y, 176, 5, item_y);
                wm_text_pal(v, 10, item_y, WM_TR("关于 Pixel Neko", "About Pixel Neko"), 0);
                wm_text_pal(v, 10, item_y+18, WM_TR("系统信息", "System Information"), 0);
                wm_text_pal(v, 10, item_y+36, WM_TR("任务管理器", "Task Manager"), 0);
                wm_text_pal(v, 10, item_y+54, WM_TR("重新启动计算机", "Restart Computer"), 0);
                wm_text_pal(v, 10, item_y+72, WM_TR("关闭计算机", "Shut Down Computer"), 0);
            } else if (menu_index >= 0 && menu_index < mb->menu_count && menu_index < PXE_MAX_MENUS) {
                const pxe_menu_t* pm = &mb->menus[menu_index];
                int mx_pos = 0, mw = 0;
                get_pxe_menu_span(mb, menu_index, &mx_pos, &mw);
                int cnt = pm->item_count;
                if (cnt < 1) cnt = 1;
                if (cnt > PXE_MAX_MENU_ITEMS) cnt = PXE_MAX_MENU_ITEMS;
                draw_menu_popup(v, mx_pos - 4, popup_y, 176, cnt * 18 + 4);
                wm_menu_popup_hover(v, mx_pos - 4, popup_y, 176, cnt, item_y);
                if (pm->item_count <= 0) {
                    wm_text_pal(v, mx_pos + 4, item_y, WM_TR("(空)", "(Empty)"), 8);
                } else {
                    for (int it = 0; it < cnt; it++) {
                        wm_text_pal(v, mx_pos + 4, item_y + it * 18,
                                    pm->items[it].label,
                                    pm->items[it].enabled ? 0 : 8);
                    }
                }
            }
        }
    } else if (menu_open) {
        if (menu_index != 4 && !install_mode) {
            int mx = 30 + menu_index * 40;
            int mw = 40;
            if (g_theme.glass) {
                wm_neko_draw_hover_item(v, mx - 4, 2, mw, mb_h - 4);
            } else {
                for(int y=hl_y0; y<=hl_y1; y++) for(int x=mx-4; x<mx+mw; x++) PUT_PIXEL(v, x, y, 1);
            }
        }
        if (!install_mode) {
            wm_text_pal(v, 30, text_y, WM_TR("文件", "File"), menu_index==0?15:0);
            wm_text_pal(v, 70, text_y, WM_TR("编辑", "Edit"), menu_index==1?15:0);
            wm_text_pal(v, 110, text_y, WM_TR("视图", "View"), menu_index==2?15:0);
        }

        if (menu_index == 4) { // Apple Logo
            if (install_mode) {
                draw_menu_popup(v, 4, popup_y, 176, 2*18+4);
                wm_menu_popup_hover(v, 4, popup_y, 176, 2, item_y);
                wm_text_pal(v, 10, item_y, WM_TR("重新启动计算机", "Restart Computer"), 0);
                wm_text_pal(v, 10, item_y+18, WM_TR("关闭计算机", "Shut Down Computer"), 0);
            } else {
                draw_menu_popup(v, 4, popup_y, 176, 5*18+4);
                wm_menu_popup_hover(v, 4, popup_y, 176, 5, item_y);
                wm_text_pal(v, 10, item_y, WM_TR("关于 Pixel Neko", "About Pixel Neko"), 0);
                wm_text_pal(v, 10, item_y+18, WM_TR("系统信息", "System Information"), 0);
                wm_text_pal(v, 10, item_y+36, WM_TR("任务管理器", "Task Manager"), 0);
                wm_text_pal(v, 10, item_y+54, WM_TR("重新启动计算机", "Restart Computer"), 0);
                wm_text_pal(v, 10, item_y+72, WM_TR("关闭计算机", "Shut Down Computer"), 0);
            }
        } else if (!install_mode && menu_index == 0) { // File
            draw_menu_popup(v, 30, popup_y, 110, 1*18+4);
            wm_menu_popup_hover(v, 30, popup_y, 110, 1, item_y);
            wm_text_pal(v, 38, item_y, WM_TR("(空)", "(Empty)"), 8);
        } else if (!install_mode && menu_index == 1) { // Edit
            draw_menu_popup(v, 66, popup_y, 120, 6*18+4);
            wm_menu_popup_hover(v, 66, popup_y, 120, 6, item_y);
            wm_text_pal(v, 74, item_y, WM_TR("撤销", "Undo"), 8);
            wm_text_pal(v, 74, item_y+18, WM_TR("剪切", "Cut"), 8);
            wm_text_pal(v, 74, item_y+36, WM_TR("复制", "Copy"), 8);
            wm_text_pal(v, 74, item_y+54, WM_TR("粘贴", "Paste"), 8);
            wm_text_pal(v, 74, item_y+72, WM_TR("全选", "Select All"), 8);
            wm_text_pal(v, 74, item_y+90, WM_TR("清除", "Clear"), 8);
        } else if (!install_mode && menu_index == 2) { // View
            draw_menu_popup(v, 106, popup_y, 160, 1*18+4);
            wm_menu_popup_hover(v, 106, popup_y, 160, 1, item_y);
            wm_text_pal(v, 114, item_y, WM_TR("重新排列桌面", "Rearrange Desktop"),
                        desktop_is_mutable() ? 0 : 8);
        }
    } else if (!install_mode) {
        wm_text_pal(v, 30, text_y, WM_TR("文件", "File"), 0);
        wm_text_pal(v, 70, text_y, WM_TR("编辑", "Edit"), 0);
        wm_text_pal(v, 110, text_y, WM_TR("视图", "View"), 0);
    }

    char clock_text[32];
    int clock_w = 0;
    (void)format_clock_text(clock_text, sizeof(clock_text));
    int clock_x = wm_clock_x(&clock_w);
    (void)clock_w;
    draw_net_indicator(v);
    draw_ime_indicator(v);
    if (top_fullscreen_win()) {
        const char* hint = WM_TR("全屏 · F11 退出", "Fullscreen · F11 exits");
        int hw = wm_menu_text_width(hint);
        int hx = screen_w / 2 - hw / 2;
        if (hx < 26) hx = 26;
        wm_text_pal(v, hx, text_y, hint, 8);
    }
    int volume_x = 0;
    notification_volume_span(&volume_x, NULL);
    draw_volume_icon(v, volume_x, wm_tray_y0());
    wm_text_pal(v, clock_x, text_y, clock_text, 0);

    if (opened_msg[0]) {
        int ox = screen_w / 2 - 40;
        if (ox < 10) ox = 10;
        wm_text_pal(v, ox, mb_h + 2, opened_msg, 0);
    }
    draw_volume_popup(v);
    draw_net_tooltip(v);
}

static void clamp_win_pos(int* x, int* y, int* w, int* h, int min_w, int min_h) {
    int max_w = screen_w - 8;
    int max_h = screen_h - g_theme.menubar_h - 8;
    if (*w > max_w) *w = max_w;
    if (*h > max_h) *h = max_h;
    if (*w < min_w && min_w <= max_w) *w = min_w;
    if (*h < min_h && min_h <= max_h) *h = min_h;
    if (*x + *w > screen_w) *x = screen_w - *w;
    if (*y + *h > screen_h) *y = screen_h - *h;
    if (*x < 0) *x = 0;
    if (*y < g_theme.menubar_h) *y = g_theme.menubar_h;
}

static inline uint64_t wm_irq_save(void) {
    uint64_t rflags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    return rflags;
}

static inline void wm_irq_restore(uint64_t rflags) {
    if (rflags & (1ULL << 9)) {
        __asm__ volatile ("sti" ::: "memory");
    }
}

static void wm_dyn_push_event(wm_dyn_win_t* dw, const pxe_event_t* ev) {
    if (!dw || !dw->used || !ev) return;
    uint64_t flags = wm_irq_save();
    if ((ev->type == PXE_EV_MOUSE_MOVE || ev->type == PXE_EV_REDRAW) &&
        dw->ev_count > 0) {
        int last_idx = (dw->ev_tail - 1 + WM_EV_QUEUE_CAP) % WM_EV_QUEUE_CAP;
        if (dw->ev_queue[last_idx].type == ev->type) {
            dw->ev_queue[last_idx] = *ev;
            wm_irq_restore(flags);
            scheduler_wake_win_waiters(dw->win_id);
            return;
        }
    }
    if (dw->ev_count < WM_EV_QUEUE_CAP) {
        dw->ev_queue[dw->ev_tail] = *ev;
        dw->ev_tail = (dw->ev_tail + 1) % WM_EV_QUEUE_CAP;
        dw->ev_count++;
    }
    wm_irq_restore(flags);
    scheduler_wake_win_waiters(dw->win_id);
}

static void wm_dyn_push_simple(wm_dyn_win_t* dw, uint32_t type) {
    if (!dw || !dw->used) return;
    pxe_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.win_id = dw->win_id;
    ev.w = dw->client_w;
    ev.h = dw->client_h;
    wm_dyn_push_event(dw, &ev);
}

static void wm_sync_volume_state(void) {
    static int last_volume_state = -1;
    static int last_mute_state = -1;
    int current_volume = audio_get_volume();
    int current_mute = audio_is_muted() ? 1 : 0;
    if (current_volume != last_volume_state ||
        current_mute != last_mute_state) {
        int had_prev = (last_volume_state != -1);
        last_volume_state = current_volume;
        last_mute_state = current_mute;
        redraw = 1;
        need_mr = 1;
        if (had_prev) {
            for (int s = 0; s < WM_DYN_MAX; s++) {
                if (g_dyn_wins[s].used) {
                    wm_dyn_push_simple(&g_dyn_wins[s], PXE_EV_REDRAW);
                }
            }
        }
    }
}

/* Grow a window's backing surface when the display resolution increases.
 * The Ring 3 mapping keeps its virtual address so the application only needs
 * to re-query pxe_win_get_surface() after the RESIZE notification. */
static int wm_grow_canvas(wm_dyn_win_t* dw, int need_stride, int need_h) {
    if (!dw || !dw->used) return 0;
    if (need_stride < dw->alloc_stride) need_stride = dw->alloc_stride;
    if (need_h < dw->alloc_h) need_h = dw->alloc_h;
    if (need_stride == dw->alloc_stride && need_h == dw->alloc_h) return 0;

    int bpp_bytes = (dw->format == PXE_CANVAS_RGB32) ? 4 :
                    (dw->format == PXE_CANVAS_RGB565 ? 2 : 1);
    uint32_t req_bufs = dw->buf_count ? dw->buf_count : 1U;
    uint64_t slot_raw = (uint64_t)(unsigned int)need_stride *
                        (uint64_t)(unsigned int)need_h *
                        (uint64_t)(unsigned int)bpp_bytes;
    uint64_t slot_aligned = (slot_raw + PAGE_SIZE - 1ULL) & ~(uint64_t)(PAGE_SIZE - 1ULL);
    if (!slot_aligned || slot_aligned * req_bufs > NEKO_SHM_STRIDE) return -1;
    size_t new_pages = (size_t)((slot_aligned * req_bufs + PAGE_SIZE - 1ULL) / PAGE_SIZE);
    phys_addr_t new_phys = pmm_alloc_pages(new_pages);
    if (!new_phys) return -1;
    uint8_t* new_kvirt = (uint8_t*)phys_to_virt(new_phys);
    memset(new_kvirt, 0, new_pages * PAGE_SIZE);
    /* Preserve both front and back buffer contents across the resize. */
    size_t copy_bytes = (size_t)((uint64_t)dw->slot_bytes < slot_aligned
                                     ? (uint64_t)dw->slot_bytes : slot_aligned);
    for (uint32_t b = 0; b < req_bufs; ++b) {
        if ((uint8_t*)dw->canvas_kvirt + (size_t)b * dw->slot_bytes + copy_bytes >
            (uint8_t*)dw->canvas_kvirt + dw->canvas_pages * PAGE_SIZE) continue;
        memcpy(new_kvirt + (size_t)b * (size_t)slot_aligned,
               (uint8_t*)dw->canvas_kvirt + (size_t)b * dw->slot_bytes,
               copy_bytes);
    }

    process_t* owner = process_find_by_pid(dw->owner_pid);
    if (owner && owner->exec_ring == 3 && dw->canvas_uvirt) {
        if (!process_map_shared(owner, new_phys, dw->canvas_uvirt, new_pages * PAGE_SIZE)) {
            pmm_free_pages(new_phys, new_pages);
            return -1;
        }
        if (owner->mem_pages_used >= dw->canvas_pages) {
            owner->mem_pages_used -= dw->canvas_pages;
        } else {
            owner->mem_pages_used = 0;
        }
        owner->mem_pages_used += new_pages;
    }
    if (dw->canvas_phys && dw->canvas_pages) {
        pmm_free_pages(dw->canvas_phys, dw->canvas_pages);
    }
    dw->canvas_phys = new_phys;
    dw->canvas_pages = new_pages;
    dw->canvas_kvirt = new_kvirt;
    dw->alloc_stride = need_stride;
    dw->alloc_h = need_h;
    dw->pitch = need_stride * bpp_bytes;
    dw->slot_bytes = (size_t)slot_aligned;
    return 1;
}

void wm_on_resolution_change(int w, int h) {
    volume_popup_open = 0;
    volume_drag_active = 0;
    for (int c = 0; c < WM_CLOSE_ANIM_MAX; c++) g_close_anims[c].active = 0;
    wallpaper_invalidate_blur_cache();
    wm_gpu_compositor_on_mode_change(w, h, screen_bpp);
    wm_theme_negotiate(screen_bpp, wm_theme_safe_flag());
    wm_theme_assets_init();
    wm_bump_geom_generation();
    desktop_on_resolution_change(w, h);
    for (int s = 0; s < WM_DYN_MAX; s++) {
        wm_dyn_win_t* dw = &g_dyn_wins[s];
        if (!dw->used) continue;
        int ow = win_frame_w(dw->client_w);
        int oh = win_frame_h(dw->client_h);
        int old_cw = dw->client_w;
        int old_ch = dw->client_h;
        int grew = 0;
        if (dw->flags & PXE_WIN_RESIZABLE) {
            if (dw->win_state == PXE_WIN_STATE_FULLSCREEN) {
                grew = wm_grow_canvas(dw, screen_w, screen_h);
                int ncw = (screen_w > 64) ? screen_w : dw->min_w;
                int nch = (screen_h > 64) ? screen_h : dw->min_h;
                if (ncw > dw->alloc_stride) ncw = dw->alloc_stride;
                if (nch > dw->alloc_h) nch = dw->alloc_h;
                dw->x = 0;
                dw->y = 0;
                dw->client_w = ncw;
                dw->client_h = nch;
                if (ncw != old_cw || nch != old_ch || grew > 0) {
                    wm_dyn_push_simple(dw, PXE_EV_RESIZE);
                    wm_dyn_push_simple(dw, PXE_EV_REDRAW);
                } else {
                    wm_dyn_push_simple(dw, PXE_EV_REDRAW);
                }
                continue;
            }
            if (dw->win_state == PXE_WIN_STATE_MAXIMIZED) {
                grew = wm_grow_canvas(dw, screen_w, screen_h);
                int ncw = (screen_w > 64) ? (screen_w - 2 * g_theme.border_w) : dw->min_w;
                int nch = (screen_h > 64)
                              ? (screen_h - g_theme.menubar_h - g_theme.titlebar_h - g_theme.border_w)
                              : dw->min_h;
                if (ncw < dw->min_w) ncw = dw->min_w;
                if (nch < dw->min_h) nch = dw->min_h;
                if (ncw > dw->alloc_stride) ncw = dw->alloc_stride;
                if (nch > dw->alloc_h) nch = dw->alloc_h;
                dw->x = 0;
                dw->y = g_theme.menubar_h;
                dw->client_w = ncw;
                dw->client_h = nch;
                if (ncw != old_cw || nch != old_ch || grew > 0) {
                    wm_dyn_push_simple(dw, PXE_EV_RESIZE);
                    wm_dyn_push_simple(dw, PXE_EV_REDRAW);
                } else {
                    wm_dyn_push_simple(dw, PXE_EV_REDRAW);
                }
                continue;
            }
            grew = wm_grow_canvas(dw, screen_w, screen_h);
            clamp_win_pos(&dw->x, &dw->y, &ow, &oh,
                          dw->min_w + 2 * g_theme.border_w,
                          dw->min_h + g_theme.titlebar_h + g_theme.border_w);
            int ncw = ow - 2 * g_theme.border_w;
            int nch = oh - g_theme.titlebar_h - g_theme.border_w;
            if (ncw > dw->alloc_stride) ncw = dw->alloc_stride;
            if (nch > dw->alloc_h) nch = dw->alloc_h;
            dw->client_w = ncw;
            dw->client_h = nch;
            if (ncw != old_cw || nch != old_ch || grew > 0) {
                wm_dyn_push_simple(dw, PXE_EV_RESIZE);
                wm_dyn_push_simple(dw, PXE_EV_REDRAW);
            }
        } else {
            if (dw->x + ow > screen_w) dw->x = screen_w - ow;
            if (dw->y + oh > screen_h) dw->y = screen_h - oh;
            if (dw->x < 0) dw->x = 0;
            if (dw->y < g_theme.menubar_h) dw->y = g_theme.menubar_h;
        }
    }
    redraw = 1;
    need_mr = 1;
}

static int wm_try_load_default_wallpaper(void) {
    char drv = settings_get_system_drive();
    char cd = vfs_get_boot_cdrom_letter();
    char order[4];
    int n = 0;
    if (drv) order[n++] = drv;
    if (cd && cd != drv && n < 3) order[n++] = cd;
    for (char d = 'C'; d <= 'Z' && n < 3; d++) {
        if (d != drv && d != cd) order[n++] = d;
    }
    for (int i = 0; i < n; i++) {
        char path[64];
        int p = 0;
        path[p++] = order[i];
        path[p++] = ':';
        const char* suffix = "\\system\\wallpapers\\neko_aurora.png";
        for (int k = 0; suffix[k] && p < (int)sizeof(path) - 1; k++) {
            path[p++] = suffix[k];
        }
        path[p] = '\0';
        vfs_dirent_t ent;
        if (vfs_find_file(path, &ent) != VFS_OK || ent.is_dir) continue;
        image_t img;
        image_init(&img);
        char err[64];
        err[0] = '\0';
        if (image_load_from_file(path, &img, err, sizeof(err)) == 0) {
            int rc = wallpaper_set_image(&img, WP_MODE_FILL);
            image_free(&img);
            if (rc == 0) {
                log_printf("[WM ] default wallpaper loaded: %s\n", path);
                return 1;
            }
        } else {
            image_free(&img);
            log_printf("[WM ] default wallpaper decode failed: %s (%s)\n", path,
                       err[0] ? err : "unknown");
        }
    }
    return 0;
}

/* Does a PIXEL.pse / PIXEL2.pse exist on the installed system partition?
 * Legacy v1/v2 configs (migrated with desktop_color=#A8A8A8) must NOT be
 * overridden by the Neko Aurora default before the Phase 4 migration. */
static int wm_system_has_pse_file(void) {
    char drv = settings_get_system_drive();
    if (!drv) return 0;
    const char* suffixes[2] = { "\\system\\PIXEL.pse", "\\system\\PIXEL2.pse" };
    for (int i = 0; i < 2; i++) {
        char path[48];
        int p = 0;
        path[p++] = drv;
        path[p++] = ':';
        for (int k = 0; suffixes[i][k] && p < (int)sizeof(path) - 1; k++) {
            path[p++] = suffixes[i][k];
        }
        path[p] = '\0';
        vfs_dirent_t ent;
        if (vfs_find_file(path, &ent) == VFS_OK && !ent.is_dir) return 1;
    }
    return 0;
}

/* Phase 3 interim default: when no PIXEL.pse exists, load
 * system/wallpapers/neko_aurora.png as the default Neko Basic wallpaper.
 * If the file is missing, g_desktop_color (#A8A8A8) stays as the fallback. */
static void wm_load_default_wallpaper_if_needed(void) {
    if (ui_install_mode_requested()) return;
    if (wm_theme_boot_was_applied()) return;
    if (wallpaper_is_active()) return;
    if (wm_system_has_pse_file()) return; /* existing config: keep its state */
    const pxe_theme_desc_t* committed = settings_get_committed_theme();
    if (committed && committed->size != 0) return;
    if (settings_get_theme_path()[0] != '\0') return;
    if (g_desktop_color != WM_DESKTOP_COLOR_DEFAULT) return;
    if (!wm_try_load_default_wallpaper()) {
        log_printf("[WM ] default wallpaper unavailable; using solid #A8A8A8\n");
    }
}

void wm_init(void){
    for (int c = 0; c < WM_CLOSE_ANIM_MAX; c++) g_close_anims[c].active = 0;
    wm_gpu_compositor_init();
    wm_theme_init();
    wm_theme_assets_init();
    wm_theme_negotiate(screen_bpp, wm_theme_safe_flag());
    wm_load_default_wallpaper_if_needed();
    wm_theme_boot_commit_sound();
    cpu_compositor_reset_cache();
    wm_bump_geom_generation();
    desktop_init();
    redraw = 1;
    need_mr = 1;
}

void wm_installer_activate(void) {
    menu_open = 0;
    menu_index = -1;
    pxe_launch_builtin_app("install.pxe", NULL, true);
    redraw = 1;
    need_mr = 1;
}

static bool dyn_rect_occluded(int z_idx, int sx, int sy, int sw, int sh) {
    int sx2 = sx + sw;
    int sy2 = sy + sh;
    for (int j = z_idx + 1; j < WM_Z_COUNT; j++) {
        int oid = z_order[j];
        int ox = 0, oy = 0, ow = 0, oh = 0, ovis = 0, omin = 0;
        get_win_geom(oid, &ox, &oy, &ow, &oh, &ovis, &omin);
        if (!ovis || omin) continue;
        if (g_theme.glass) {
            /* §4.4: glass titlebar/border/shadow are translucent and never
             * cull lower content; only an upper window's opaque client area
             * can occlude. */
            if (oid >= WM_DYN_BASE && oid < WM_DYN_BASE + WM_DYN_MAX) {
                const wm_dyn_win_t* odw = &g_dyn_wins[oid - WM_DYN_BASE];
                if (win_is_fullscreen(odw)) {
                    /* Fullscreen windows have no glass frame: the whole rect
                     * returned by get_win_geom() is opaque. */
                    if (sx < ox + ow && sx2 > ox && sy < oy + oh && sy2 > oy) {
                        return true;
                    }
                    continue;
                }
            }
            int cw = ow - 2 * g_theme.border_w;
            int ch = oh - g_theme.titlebar_h - g_theme.border_w;
            if (cw <= 0 || ch <= 0) continue;
            int cx = ox + g_theme.border_w;
            int cy = oy + g_theme.titlebar_h;
            if (sx < cx + cw && sx2 > cx && sy < cy + ch && sy2 > cy) {
                return true;
            }
            continue;
        }
        /* Include the window drop shadow on bottom/right */
        int sh = g_theme.shadow_size > 0 ? g_theme.shadow_size : (2 * g_theme.border_w);
        if (sx < ox + ow + sh && sx2 > ox && sy < oy + oh + sh && sy2 > oy) {
            return true;
        }
    }
    return false;
}

/* Glass theme: does the rect intersect any upper window frame/shadow or the
 * menubar?  Used to gate the Direct Scanout fast path so translucent glass
 * above is never bypassed. */
static bool dyn_rect_overlaps_glass(int z_idx, int sx, int sy, int sw, int sh) {
    if (!g_theme.glass) return false;
    int sx2 = sx + sw;
    int sy2 = sy + sh;
    if (wm_menubar_visible() && sy < g_theme.menubar_h + 1) return true;
    int shd = g_theme.shadow_size;
    for (int j = z_idx + 1; j < WM_Z_COUNT; j++) {
        int oid = z_order[j];
        int ox = 0, oy = 0, ow = 0, oh = 0, ovis = 0, omin = 0;
        get_win_geom(oid, &ox, &oy, &ow, &oh, &ovis, &omin);
        if (!ovis || omin) continue;
        if (sx < ox + ow + shd && sx2 > ox - shd &&
            sy < oy + oh + shd && sy2 > oy - shd) {
            return true;
        }
    }
    return false;
}

/* §4.4 dirty propagation: when lower content changes, any upper glass
 * frame/shadow or the menubar intersecting the dirty rect must be
 * re-composited bottom-to-top.  Because re-tinting an in-place glass frame
 * over its own previous pixels would compound the translucent tint, we
 * escalate to a full Z-ordered recomposition (bottom->top) that redraws the
 * fresh backdrop, every window and the top menubar exactly once. */
static void wm_glass_propagate_rect(unsigned char* v, int rx, int ry, int rw, int rh,
                                    int min_z_idx) {
    (void)v;
    if (!g_theme.glass || rw <= 0 || rh <= 0) return;
    int rx2 = rx + rw;
    int ry2 = ry + rh;
    int need = 0;
    if (wm_menubar_visible() && ry < g_theme.menubar_h + 1 && ry2 > 0) {
        need = 1;
    }
    int shd = g_theme.shadow_size;
    for (int i = min_z_idx + 1; !need && i < WM_Z_COUNT; i++) {
        int id = z_order[i];
        if (id < WM_DYN_BASE || id >= WM_DYN_BASE + WM_DYN_MAX) continue;
        const wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
        if (!dw->used || win_is_fullscreen(dw)) continue;
        int ww = win_frame_w(dw->client_w);
        int wh = dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h);
        int bx = dw->x - shd;
        int by = dw->y - shd;
        int bw = ww + 2 * shd;
        int bh = wh + 2 * shd;
        if (rx < bx + bw && rx2 > bx && ry < by + bh && ry2 > by) {
            need = 1;
        }
    }
    if (need) {
        redraw = 1;
        need_mr = 1;
    }
}

/* Which title-bar bead is under the cursor? 0 none, 1 close, 2 collapse,
 * 3 zoom.  Hit areas are shared with the press/release handlers. */
static int wm_hit_title_button(int win_x, int win_y, int win_w,
                               const wm_dyn_win_t* dw, int mx, int my) {
    if (!dw || !dw->used || win_is_fullscreen(dw)) return 0;
    if (dw->flags & PXE_WIN_NO_CLOSE) return 0;
    int cy = win_btn_hit_y(win_y);
    int cx = win_btn_close_x(win_x);
    if (in_cl(mx, my, cx, cy)) return 1;
    if (win_can_maximize(dw)) {
        int mxx = win_btn_max_x(win_x, win_w);
        if (in_mx(mx, my, mxx, cy)) return 3;
    }
    int mcx = win_btn_min_x(win_x, win_w);
    if (in_mi(mx, my, mcx, cy)) return 2;
    return 0;
}

static void wm_update_hover(unsigned char* v, int mx, int my) {
    if (!g_theme.glass) return;
    int new_win = -1;
    int new_btn = 0;
    int over_any_win = 0;
    int new_icon = -1;
    if (!wm_is_dragging() && !menu_open && !power_confirm && !crash_dialog_active &&
        !r0_confirm_active && !uninit_dialog_active && !volume_popup_open &&
        !alt_tab_active && !desktop_rename_active && !desktop_menu_mode) {
        /* Scan Z-order from the top so hovering an inactive window's bead
         * restores its colour as well. */
        for (int z = WM_Z_COUNT - 1; z >= 0; z--) {
            int id = z_order[z];
            if (id < WM_DYN_BASE || id >= WM_DYN_BASE + WM_DYN_MAX) continue;
            wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
            if (!dw->used || dw->shaded) continue;
            int rx = 0, ry = 0, rw = 0, rh = 0, vis = 0, min = 0;
            get_win_geom(id, &rx, &ry, &rw, &rh, &vis, &min);
            if (!vis || min) continue;
            if (win_is_fullscreen(dw)) {
                /* Opaque fullscreen window covers everything below it. */
                if (mx >= rx && mx < rx + rw && my >= ry && my < ry + rh) {
                    over_any_win = 1;
                    break;
                }
                continue;
            }
            new_btn = wm_hit_title_button(rx, ry, rw, dw, mx, my);
            if (new_btn) new_win = id;
            if (new_btn || (mx >= rx && mx < rx + rw && my >= ry && my < ry + rh)) {
                over_any_win = 1;
                break; /* pointer is over this window (opaque client or bead) */
            }
        }
        if (!over_any_win && desktop_shell_is_active() &&
            !ui_install_mode_requested() && my >= g_theme.menubar_h) {
            int num_icons = desktop_count();
            for (int i = num_icons - 1; i >= 0; i--) {
                if (in_icon(mx, my, i)) {
                    new_icon = i;
                    break;
                }
            }
        }
    }
    int changed = (new_win != g_hover_btn_win || new_btn != g_hover_btn ||
                   new_icon != g_hover_icon);
    if (!changed) return;
    g_hover_btn_win = new_win;
    g_hover_btn = new_btn;
    g_hover_icon = new_icon;
    (void)v;
    /* Hover changes require a clean Z-ordered recomposition. */
    redraw = 1;
    need_mr = 1;
}

/* Nearest 8bpp palette index for an arbitrary 0x00RRGGBB colour. */
static uint8_t wm_nearest_palette_index(uint32_t rgb) {
    int r = (int)((rgb >> 16) & 0xFFu);
    int g = (int)((rgb >> 8) & 0xFFu);
    int b = (int)(rgb & 0xFFu);
    int best = 0;
    int best_d = 0x7FFFFFFF;
    for (int i = 0; i < 256; i++) {
        uint32_t p = palette32[i];
        int dr = r - (int)((p >> 16) & 0xFFu);
        int dg = g - (int)((p >> 8) & 0xFFu);
        int db = b - (int)(p & 0xFFu);
        int d = dr * dr + dg * dg + db * db;
        if (d < best_d) {
            best_d = d;
            best = i;
            if (d == 0) break;
        }
    }
    return (uint8_t)best;
}

/* Solid desktop background fill in native framebuffer format (§4.2). */
static void wm_fill_desktop_color(unsigned char* v) {
    uint32_t rgb = g_desktop_color & 0x00FFFFFFu;
    if (screen_bpp >= 32) {
        for (int y = 0; y < screen_h; y++) {
            if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
            uint32_t* row = (uint32_t*)(v + (size_t)y * (size_t)screen_pitch);
            for (int x = 0; x < screen_w; x++) row[x] = rgb;
        }
    } else if (screen_bpp == 24) {
        unsigned char b0 = (unsigned char)(rgb & 0xFFu);
        unsigned char b1 = (unsigned char)((rgb >> 8) & 0xFFu);
        unsigned char b2 = (unsigned char)((rgb >> 16) & 0xFFu);
        for (int y = 0; y < screen_h; y++) {
            if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
            unsigned char* row = v + (size_t)y * (size_t)screen_pitch;
            for (int x = 0; x < screen_w; x++) {
                row[x * 3 + 0] = b0;
                row[x * 3 + 1] = b1;
                row[x * 3 + 2] = b2;
            }
        }
    } else if (screen_bpp == 16) {
        uint16_t c16 = RGB16((rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu, rgb & 0xFFu);
        for (int y = 0; y < screen_h; y++) {
            if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
            uint16_t* row = (uint16_t*)(v + (size_t)y * (size_t)screen_pitch);
            for (int x = 0; x < screen_w; x++) row[x] = c16;
        }
    } else {
        uint8_t idx = wm_nearest_palette_index(rgb);
        for (int y = 0; y < screen_h; y++) {
            if ((y & 31) == 0) scheduler_compositor_pointer_checkpoint();
            memset(v + (size_t)y * (size_t)screen_pitch, idx, (size_t)screen_w);
        }
    }
}

/* =========================================================================
 * Phase 6: Tier 2 Neko Crystal GPU compositor integration
 * ========================================================================= */

static uint32_t wm_gpu_hash_u32(uint32_t h, uint32_t v) {
    h ^= v;
    h *= 16777619u;
    return h ? h : 2166136261u;
}

static uint32_t wm_gpu_hash_str(uint32_t h, const char* s) {
    if (!s) return wm_gpu_hash_u32(h, 0x9E3779B9u);
    while (*s) {
        h = wm_gpu_hash_u32(h, (uint8_t)*s++);
    }
    return h;
}

/* Render wallpaper or solid desktop colour into the backbuffer (shared by
 * the CPU Tier 1 path and the GPU surface upload path). */
static void wm_render_desktop_background(unsigned char* v) {
    if (wallpaper_is_active()) {
        wallpaper_render(v, screen_w, screen_h, screen_bpp, screen_pitch);
        if (g_theme.glass) {
            if (!wm_gpu_compositor_is_active()) {
                (void)wallpaper_ensure_blur_cache(screen_w, screen_h, screen_bpp);
            }
        } else {
            wallpaper_invalidate_blur_cache();
        }
    } else {
        wallpaper_invalidate_blur_cache();
        wm_fill_desktop_color(v);
    }
}

static void wm_render_desktop_icons(unsigned char* v) {
    if (ui_install_mode_requested() || !desktop_shell_is_active()) return;
    int num_icons = desktop_count();
    for (int i = 0; i < num_icons; i++) {
        desktop_item_t* item = desktop_get(i);
        if (!item) continue;
        unsigned char fallback_bg = desktop_fallback_icon(item);
        icon(v, item->x, item->y, i, fallback_bg,
             item->display_name, last_click_icon == i,
             (g_theme.glass && g_hover_icon == i),
             item->kind == DESKTOP_ITEM_SHORTCUT);
    }
}

/* Upload wallpaper/solid and desktop icon layers only when their signature
 * changes (theme revision, wallpaper/colour, desktop items/selection). */
static uint32_t g_gpu_bg_sig_last = 0;
static uint32_t g_gpu_icons_sig_last = 0;
static uint32_t g_gpu_rev_last = 0;
static int g_gpu_bg_valid = 0;
static int g_gpu_icons_valid = 0;

static int wm_gpu_prepare_desktop(unsigned char* v) {
    if (!wm_gpu_compositor_is_active()) return 0;

    uint32_t rev = wm_theme_get_revision();
    if (rev != g_gpu_rev_last) {
        g_gpu_rev_last = rev;
        g_gpu_bg_valid = 0;
        g_gpu_icons_valid = 0;
    }
    uint32_t bg_sig = 2166136261u;
    bg_sig = wm_gpu_hash_u32(bg_sig, (uint32_t)screen_w);
    bg_sig = wm_gpu_hash_u32(bg_sig, (uint32_t)screen_h);
    bg_sig = wm_gpu_hash_u32(bg_sig, (uint32_t)screen_bpp);
    bg_sig = wm_gpu_hash_u32(bg_sig, (uint32_t)wallpaper_is_active());
    bg_sig = wm_gpu_hash_u32(bg_sig, (uint32_t)wallpaper_get_mode());
    bg_sig = wm_gpu_hash_u32(bg_sig, g_desktop_color);
    bg_sig = wm_gpu_hash_u32(bg_sig, rev);
    bg_sig = wm_gpu_hash_u32(bg_sig, wm_theme_get_pref_tier());
    if (!g_gpu_bg_valid || bg_sig != g_gpu_bg_sig_last) {
        wm_render_desktop_background(v);
        if (!wm_gpu_compositor_upload_background(v, screen_w, screen_h,
                                                 screen_pitch)) {
            return 0;
        }
        g_gpu_bg_sig_last = bg_sig;
        g_gpu_bg_valid = 1;
        g_gpu_icons_valid = 0;
    }
    if (!ui_install_mode_requested() && desktop_shell_is_active()) {
        uint32_t isig = 2166136261u;
        isig = wm_gpu_hash_u32(isig, (uint32_t)screen_w);
        isig = wm_gpu_hash_u32(isig, (uint32_t)screen_h);
        isig = wm_gpu_hash_u32(isig, rev);
        isig = wm_gpu_hash_u32(isig, (uint32_t)desktop_count());
        isig = wm_gpu_hash_u32(isig, (uint32_t)(last_click_icon + 1));
        isig = wm_gpu_hash_u32(isig, (uint32_t)(g_hover_icon + 1));
        int n = desktop_count();
        for (int i = 0; i < n; i++) {
            desktop_item_t* item = desktop_get(i);
            if (!item) continue;
            isig = wm_gpu_hash_u32(isig, (uint32_t)item->x);
            isig = wm_gpu_hash_u32(isig, (uint32_t)item->y);
            isig = wm_gpu_hash_u32(isig, (uint32_t)item->kind);
            isig = wm_gpu_hash_str(isig, item->display_name);
        }
        if (!g_gpu_icons_valid || isig != g_gpu_icons_sig_last) {
            wm_render_desktop_background(v);
            wm_render_desktop_icons(v);
            if (!wm_gpu_compositor_upload_icons(v, screen_w, screen_h,
                                                screen_pitch)) {
                return 0;
            }
            g_gpu_icons_sig_last = isig;
            g_gpu_icons_valid = 1;
        }
    }
    return 1;
}

/* Modal / legacy overlays that the GPU pipeline intentionally leaves to the
 * CPU Tier 1 renderer for this frame (no tier change, no GPU surfaces lost). */
static int wm_gpu_cpu_overlay_required(void) {
    if (power_confirm || crash_dialog_active || r0_confirm_active ||
        uninit_dialog_active) return 1;
    if (desktop_rename_active || alt_tab_active || ime_has_composition()) return 1;
    if (desktop_menu_mode) return 1;
    return 0;
}

/* Non-blocking top system banner raised on GPU hot-degrade (implemented in
 * this file for wm/compositor_gpu.c). */
void wm_notify_gpu_degrade(const char* reason) {
    (void)reason;
    const char* msg = WM_TR("GPU 3D 加速异常，已切换至 Neko Basic",
                            "GPU 3D fault: switched to Neko Basic");
    int i = 0;
    while (msg[i] && i < (int)sizeof(g_gpu_banner) - 1) {
        g_gpu_banner[i] = msg[i];
        i++;
    }
    g_gpu_banner[i] = '\0';
    g_gpu_banner_timer = 180;
    redraw = 1;
    need_mr = 1;
}

static void wm_draw_gpu_banner(unsigned char* v) {
    if (!v || g_gpu_banner_timer <= 0 || !g_gpu_banner[0]) return;
    int fp = wm_menu_font_px();
    uint32_t flags = wm_ttf_flags(FONT_FLAG_NONE);
    int tw = font_measure_text_ttf(g_gpu_banner, fp, flags);
    if (tw <= 0) tw = (int)strlen(g_gpu_banner) * 8;
    int bw = tw + 24;
    if (bw > screen_w - 16) bw = screen_w - 16;
    if (bw < 120) bw = 120;
    int bx = (screen_w - bw) / 2;
    int by = g_theme.menubar_h + 8;
    if (by + 28 > screen_h) by = screen_h - 30;
    cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx, by, bw, 26, 0xD8202028u);
    cpu_blend_argb_rect(v, screen_pitch, screen_bpp, bx, by, bw, 1, 0x80FFFFFFu);
    font_draw_text_ttf(v, bx + 12, by + 6, g_gpu_banner, 0x00FFFFFFu, fp,
                       flags | FONT_FLAG_GLOW);
}

static void wm_gpu_scene_add_popup(wm_gpu_scene_t* sc, int x, int y, int w, int h,
                                   int item_x, int item_y, int item_h) {
    if (!sc || sc->popup_count >= WM_GPU_MAX_POPUPS) return;
    wm_gpu_popup_t* pop = &sc->popups[sc->popup_count++];
    memset(pop, 0, sizeof(*pop));
    pop->x = x; pop->y = y; pop->w = w; pop->h = h;
    pop->item_x = item_x; pop->item_y = item_y; pop->item_h = item_h;
    pop->opacity = g_theme.glass_opacity < 80 ? 80 : g_theme.glass_opacity;
}

static void wm_gpu_popup_add_item(wm_gpu_popup_t* pop, const char* label, int enabled) {
    if (!pop || pop->item_count >= WM_GPU_MAX_POPUP_ITEMS) return;
    int idx = pop->item_count++;
    pop->items[idx].label = label;
    pop->items[idx].enabled = enabled;
    pop->items[idx].hovered = 0;
}

static void wm_gpu_fill_menubar_scene(wm_gpu_scene_t* sc) {
    if (!sc->menubar_visible) return;
    int mb_h = g_theme.menubar_h;
    int text_y = wm_bar_text_y();
    bool install_mode = ui_install_mode_requested();
    wm_dyn_win_t* pxe_mb_win = (!install_mode) ? get_active_pxe_menubar_win() : NULL;

    if (pxe_mb_win) {
        const pxe_menu_bar_t* mb = &pxe_mb_win->menu_bar;
        for (int m = 0; m < mb->menu_count && m < PXE_MAX_MENUS &&
                        sc->menu_label_count < WM_GPU_MAX_MENU_LABELS; m++) {
            int mx_pos = 0, mw = 0;
            get_pxe_menu_span(mb, m, &mx_pos, &mw);
            wm_gpu_menu_label_t* ml = &sc->menu_labels[sc->menu_label_count++];
            memset(ml, 0, sizeof(*ml));
            ml->used = 1;
            ml->label = mb->menus[m].title;
            ml->text_x = mx_pos + 4;
            ml->text_y = text_y;
            ml->enabled = 1;
            ml->hovered = (menu_open && menu_index == m) ? 1 : 0;
            ml->hover_x = mx_pos - 4;
            ml->hover_y = 2;
            ml->hover_w = mw;
            ml->hover_h = mb_h - 4;
        }
    } else if (!install_mode) {
        const char* labels[3] = {
            WM_TR("文件", "File"),
            WM_TR("编辑", "Edit"),
            WM_TR("视图", "View")
        };
        const int txs[3] = { 30, 70, 110 };
        for (int m = 0; m < 3; m++) {
            wm_gpu_menu_label_t* ml = &sc->menu_labels[sc->menu_label_count++];
            memset(ml, 0, sizeof(*ml));
            ml->used = 1;
            ml->label = labels[m];
            ml->text_x = txs[m];
            ml->text_y = text_y;
            ml->enabled = 1;
            ml->hovered = (menu_open && menu_index == m) ? 1 : 0;
            ml->hover_x = txs[m] - 4;
            ml->hover_y = 2;
            ml->hover_w = 40;
            ml->hover_h = mb_h - 4;
        }
    }

    if (top_fullscreen_win()) {
        const char* hint = WM_TR("全屏 · F11 退出", "Fullscreen · F11 exits");
        int hw = wm_menu_text_width(hint);
        int hx = screen_w / 2 - hw / 2;
        if (hx < 26) hx = 26;
        sc->hint_text = hint;
        sc->hint_x = hx;
        sc->hint_y = text_y;
    }

    int clock_x = wm_clock_x(NULL);
    (void)format_clock_text(sc->clock_text, sizeof(sc->clock_text));
    sc->clock_x = clock_x;
    sc->clock_y = text_y;

    int vx = 0, vw = 0;
    notification_volume_span(&vx, &vw);
    sc->tray_vol_x = vx;
    sc->tray_vol_y = wm_tray_y0();
    sc->tray_vol_w = vw;
    sc->tray_vol_muted = audio_is_muted() ? 1 : 0;
    sc->tray_vol_level = audio_get_volume();

    int nx = 0, nw = 0;
    notification_net_span(&nx, &nw);
    net_info_t ni;
    memset(&ni, 0, sizeof(ni));
    net_get_info(&ni);
    sc->tray_net_x = nx;
    sc->tray_net_y = wm_tray_y0();
    sc->tray_net_w = nw;
    sc->tray_net_present = ni.present ? 1 : 0;
    sc->tray_net_link = ni.link_up ? 1 : 0;
    sc->tray_net_type = ni.type;
    sc->tray_net_wifi_enabled = ni.wifi_enabled ? 1 : 0;
    sc->tray_net_wifi_rssi = ni.wifi_rssi;

    int ix = 0, iw = 0;
    notification_ime_span(&ix, &iw);
    sc->tray_ime_x = ix;
    sc->tray_ime_y = wm_tray_y0();
    sc->tray_ime_w = iw;
    sc->tray_ime_active = ime_is_enabled() ? 1 : 0;

    if (opened_msg[0]) {
        int ox = screen_w / 2 - 40;
        if (ox < 10) ox = 10;
        sc->notice_text = opened_msg;
        sc->notice_x = ox;
        sc->notice_y = mb_h + 2;
    }

    /* Dropdown popup geometry/labels mirrored from draw_menubar(). */
    if (menu_open && sc->popup_count < WM_GPU_MAX_POPUPS) {
        int popup_y = mb_h;
        int item_y = popup_y + 4;
        int item_h = 18;
        if (!install_mode && menu_index == 4) {
            if (pxe_mb_win) {
                int cnt = 5;
                wm_gpu_scene_add_popup(sc, 4, popup_y, 176, cnt * item_h + 4,
                                       10, item_y, item_h);
                wm_gpu_popup_t* pop = &sc->popups[sc->popup_count - 1];
                wm_gpu_popup_add_item(pop, WM_TR("关于 Pixel Neko", "About Pixel Neko"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("系统信息", "System Information"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("任务管理器", "Task Manager"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("重新启动计算机", "Restart Computer"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("关闭计算机", "Shut Down Computer"), 1);
            } else if (install_mode) {
                int cnt = 2;
                wm_gpu_scene_add_popup(sc, 4, popup_y, 176, cnt * item_h + 4,
                                       10, item_y, item_h);
                wm_gpu_popup_t* pop = &sc->popups[sc->popup_count - 1];
                wm_gpu_popup_add_item(pop, WM_TR("重新启动计算机", "Restart Computer"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("关闭计算机", "Shut Down Computer"), 1);
            } else {
                int cnt = 5;
                wm_gpu_scene_add_popup(sc, 4, popup_y, 176, cnt * item_h + 4,
                                       10, item_y, item_h);
                wm_gpu_popup_t* pop = &sc->popups[sc->popup_count - 1];
                wm_gpu_popup_add_item(pop, WM_TR("关于 Pixel Neko", "About Pixel Neko"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("系统信息", "System Information"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("任务管理器", "Task Manager"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("重新启动计算机", "Restart Computer"), 1);
                wm_gpu_popup_add_item(pop, WM_TR("关闭计算机", "Shut Down Computer"), 1);
            }
        } else if (pxe_mb_win) {
            const pxe_menu_bar_t* mb = &pxe_mb_win->menu_bar;
            if (menu_index >= 0 && menu_index < mb->menu_count &&
                menu_index < PXE_MAX_MENUS) {
                const pxe_menu_t* pm = &mb->menus[menu_index];
                int mx_pos = 0, mw = 0;
                get_pxe_menu_span(mb, menu_index, &mx_pos, &mw);
                int cnt = pm->item_count;
                if (cnt < 1) cnt = 1;
                if (cnt > PXE_MAX_MENU_ITEMS) cnt = PXE_MAX_MENU_ITEMS;
                wm_gpu_scene_add_popup(sc, mx_pos - 4, popup_y, 176,
                                       cnt * item_h + 4, mx_pos + 4, item_y, item_h);
                wm_gpu_popup_t* pop = &sc->popups[sc->popup_count - 1];
                if (pm->item_count <= 0) {
                    wm_gpu_popup_add_item(pop, WM_TR("(空)", "(Empty)"), 0);
                } else {
                    for (int it = 0; it < cnt; it++) {
                        wm_gpu_popup_add_item(pop, pm->items[it].label,
                                              pm->items[it].enabled ? 1 : 0);
                    }
                }
            }
        } else {
            if (menu_index == 0) {
                wm_gpu_scene_add_popup(sc, 30, popup_y, 110, 1 * item_h + 4,
                                       38, item_y, item_h);
                wm_gpu_popup_t* pop = &sc->popups[sc->popup_count - 1];
                wm_gpu_popup_add_item(pop, WM_TR("(空)", "(Empty)"), 0);
            } else if (menu_index == 1) {
                wm_gpu_scene_add_popup(sc, 66, popup_y, 120, 6 * item_h + 4,
                                       74, item_y, item_h);
                wm_gpu_popup_t* pop = &sc->popups[sc->popup_count - 1];
                wm_gpu_popup_add_item(pop, WM_TR("撤销", "Undo"), 0);
                wm_gpu_popup_add_item(pop, WM_TR("剪切", "Cut"), 0);
                wm_gpu_popup_add_item(pop, WM_TR("复制", "Copy"), 0);
                wm_gpu_popup_add_item(pop, WM_TR("粘贴", "Paste"), 0);
                wm_gpu_popup_add_item(pop, WM_TR("全选", "Select All"), 0);
                wm_gpu_popup_add_item(pop, WM_TR("清除", "Clear"), 0);
            } else if (menu_index == 2) {
                wm_gpu_scene_add_popup(sc, 106, popup_y, 160, 1 * item_h + 4,
                                       114, item_y, item_h);
                wm_gpu_popup_t* pop = &sc->popups[sc->popup_count - 1];
                wm_gpu_popup_add_item(pop, WM_TR("重新排列桌面", "Rearrange Desktop"),
                                      desktop_is_mutable() ? 1 : 0);
            }
        }
        /* Resolve hovered item index for the open popup. */
        if (sc->popup_count > 0) {
            wm_gpu_popup_t* pop = &sc->popups[0];
            int cnt = pop->item_count;
            if (g_mouse_x >= pop->x && g_mouse_x < pop->x + pop->w &&
                g_mouse_y >= pop->item_y &&
                g_mouse_y < pop->item_y + cnt * pop->item_h) {
                int idx = (g_mouse_y - pop->item_y) / pop->item_h;
                if (idx >= 0 && idx < cnt) pop->items[idx].hovered = 1;
            }
        }
    }
}

static int wm_gpu_build_scene(wm_gpu_scene_t* sc, int full_redraw) {
    if (!sc) return 0;
    memset(sc, 0, sizeof(*sc));
    sc->screen_w = screen_w;
    sc->screen_h = screen_h;
    sc->bpp = screen_bpp;
    sc->full_redraw = full_redraw;
    sc->title_font_px = g_theme.title_font_px;
    sc->menu_font_px = g_theme.menu_font_px;
    sc->title_glow = g_theme.title_glow ? 1 : 0;
    sc->shadow_size = g_theme.shadow_size;
    sc->corner_radius = g_theme.corner_radius;
    sc->titlebar_h = g_theme.titlebar_h;
    sc->border_w = g_theme.border_w;
    sc->glass_color = g_theme.glass_color;
    sc->glass_opacity = g_theme.glass_opacity;
    sc->glass_highlight = g_theme.glass_highlight ? 1 : 0;
    sc->desktop_color = g_desktop_color;
    sc->desktop_icons_active = (!ui_install_mode_requested() &&
                                desktop_shell_is_active()) ? 1 : 0;
    sc->menubar_h = g_theme.menubar_h;
    wm_dyn_win_t* fsw = top_fullscreen_win();
    sc->menubar_visible = (desktop_shell_is_active() &&
                           (!fsw || g_fs_menubar_reveal || menu_open)) ? 1 : 0;
    wm_gpu_fill_menubar_scene(sc);

    int active_id = top_visible_win_id();
    int count = 0;
    for (int zi = 0; zi < WM_Z_COUNT && count < WM_GPU_MAX_WINDOWS; zi++) {
        int id = z_order[zi];
        if (id < WM_DYN_BASE || id >= WM_DYN_BASE + WM_DYN_MAX) continue;
        wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
        if (!dw->used) continue;
        if (dw->format != PXE_CANVAS_RGB32 && dw->format != PXE_CANVAS_RGB565) {
            return 0; /* unsupported canvas format: CPU frame fallback */
        }
        wm_gpu_window_t* w = &sc->windows[count++];
        memset(w, 0, sizeof(*w));
        w->used = 1;
        w->win_id = id;
        w->title = dw->title;
        int fs = win_is_fullscreen(dw);
        int ww = fs ? dw->client_w : win_frame_w(dw->client_w);
        int wh = fs ? dw->client_h :
                 (dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h));
        w->frame_x = dw->x;
        w->frame_y = dw->y;
        w->frame_w = ww;
        w->frame_h = wh;
        int ccx = 0, ccy = 0;
        win_client_origin(dw, &ccx, &ccy);
        w->client_x = ccx;
        w->client_y = ccy;
        w->client_w = dw->client_w;
        w->client_h = dw->client_h;
        w->shaded = dw->shaded ? 1 : 0;
        w->fullscreen = fs;
        w->active = (id == active_id) ? 1 : 0;
        w->maximized = win_is_maximized(dw) ? 1 : 0;
        w->can_maximize = win_can_maximize(dw) ? 1 : 0;
        w->no_close = (dw->flags & PXE_WIN_NO_CLOSE) ? 1 : 0;
        w->hover_btn = (g_hover_btn_win == id) ? g_hover_btn : 0;
        w->close_pressed = (clp && (clw - 1) == id) ? 1 : 0;
        w->min_pressed = (mip && (miw - 1) == id) ? 1 : 0;
        w->max_pressed = (mxp && (mxw - 1) == id) ? 1 : 0;
        w->btn_close_x = win_btn_close_x(dw->x);
        w->btn_min_x = win_btn_min_x(dw->x, ww);
        w->btn_max_x = win_btn_max_x(dw->x, ww);
        w->btn_y = win_btn_draw_y(dw->y);
        w->format = (int)dw->format;
        w->pixels_pitch = dw->pitch;
        w->canvas_token = wm_gpu_hash_u32(2166136261u, (uint32_t)(uintptr_t)dw->canvas_kvirt);
        w->canvas_token = wm_gpu_hash_u32(w->canvas_token, dw->front_buf);
        w->canvas_token = wm_gpu_hash_u32(w->canvas_token, (uint32_t)dw->slot_bytes);
        w->canvas_token = wm_gpu_hash_u32(w->canvas_token, dw->create_seq);
        if (dw->canvas_kvirt && !dw->shaded && dw->client_w > 0 && dw->client_h > 0) {
            w->pixels = (const uint8_t*)dw->canvas_kvirt +
                        (size_t)dw->front_buf * dw->slot_bytes;
        }
        w->title_dirty = 1;
        w->open_veil_alpha = wm_open_veil_alpha(dw);
        w->hover_anim[0] = dw->hover_anim[0];
        w->hover_anim[1] = dw->hover_anim[1];
        w->hover_anim[2] = dw->hover_anim[2];
        /* Capture and consume pending incremental client dirty rect. */
        uint64_t fl = wm_irq_save();
        int had_dirty = dw->present_dirty ? 1 : 0;
        int drx = dw->dirty_rx, dry = dw->dirty_ry;
        int drw = dw->dirty_rw, drh = dw->dirty_rh;
        dw->present_dirty = false;
        dw->dirty_rx = 0;
        dw->dirty_ry = 0;
        dw->dirty_rw = 0;
        dw->dirty_rh = 0;
        wm_irq_restore(fl);
        if (had_dirty && !dw->shaded && w->pixels &&
            dw->client_w > 0 && dw->client_h > 0) {
            int cw = dw->client_w;
            int ch = dw->client_h;
            if (drw <= 0 || drh <= 0) {
                drx = 0; dry = 0; drw = cw; drh = ch;
            } else {
                if (drx < 0) { drw += drx; drx = 0; }
                if (dry < 0) { drh += dry; dry = 0; }
                if (drx + drw > cw) drw = cw - drx;
                if (dry + drh > ch) drh = ch - dry;
            }
            if (drw > 0 && drh > 0) {
                w->dirty_x = drx;
                w->dirty_y = dry;
                w->dirty_w = drw;
                w->dirty_h = drh;
            }
        }
    }
    sc->window_count = count;
    if (wm_animations_enabled()) {
        int cc = 0;
        for (int c = 0; c < WM_CLOSE_ANIM_MAX && cc < WM_GPU_MAX_CLOSE_ANIMS; c++) {
            wm_close_anim_t* ca = &g_close_anims[c];
            if (!ca->active) continue;
            int alpha = wm_close_anim_alpha(ca);
            if (alpha <= 0) { ca->active = 0; continue; }
            sc->close_anims[cc].active = 1;
            sc->close_anims[cc].x = ca->x;
            sc->close_anims[cc].y = ca->y;
            sc->close_anims[cc].w = ca->w;
            sc->close_anims[cc].h = ca->h;
            sc->close_anims[cc].veil_alpha = (uint8_t)alpha;
            cc++;
        }
        sc->close_anim_count = cc;
    }
    /* Volume popup: drawn by the GPU pipeline (blurred glass + ARGB overlay)
     * so switching it on no longer forces a CPU Tier 1 frame. */
    if (volume_popup_open) {
        int vx = 0, vy = 0, vw = 0, vh = 0;
        notification_volume_panel(&vx, &vy, &vw, &vh);
        sc->vol_popup_open = 1;
        sc->vol_x = vx;
        sc->vol_y = vy;
        sc->vol_w = vw;
        sc->vol_h = vh;
        sc->vol_level = audio_get_volume();
        sc->vol_muted = audio_is_muted() ? 1 : 0;
        sc->vol_drag = volume_drag_active ? 1 : 0;
        sc->vol_mute_label = WM_TR("静音", "Mute");
    }
    {
        int dbx = 0, dby = 0, dbw = 0, dbh = 0;
        if (wm_get_drag_box(&dbx, &dby, &dbw, &dbh)) {
            sc->dragbox_on = 1;
            sc->dragbox_x = dbx;
            sc->dragbox_y = dby;
            sc->dragbox_w = dbw;
            sc->dragbox_h = dbh;
        }
    }
    return 1;
}

static wm_gpu_scene_t g_gpu_scene;

/* Attempt to render + present a Tier 2 GPU frame.  Returns 1 when the frame
 * was handled by the GPU compositor; 0 to fall back to CPU Tier 1 drawing. */
static int wm_gpu_render_frame(unsigned char* v, int full_redraw) {
    if (!v || !wm_gpu_compositor_is_active()) return 0;
    if (!wm_gpu_build_scene(&g_gpu_scene, full_redraw)) return 0;
    if (!wm_gpu_prepare_desktop(v)) return 0;
    if (!wm_gpu_compositor_render(&g_gpu_scene)) return 0;
    return 1;
}

/* Close transition ghosts: a soft fading veil + top/bottom highlight lines
 * over the rect the destroyed window used to occupy. */
static void wm_draw_close_anims_cpu(unsigned char* v) {
    if (!v || !wm_animations_enabled()) return;
    for (int c = 0; c < WM_CLOSE_ANIM_MAX; c++) {
        wm_close_anim_t* a = &g_close_anims[c];
        if (!a->active) continue;
        int alpha = wm_close_anim_alpha(a);
        if (alpha <= 0) { a->active = 0; continue; }
        int x = a->x, y = a->y, w = a->w, h = a->h;
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > screen_w) w = screen_w - x;
        if (y + h > screen_h) h = screen_h - y;
        if (w <= 0 || h <= 0) continue;
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, x, y, w, h,
                            ((uint32_t)alpha << 24) | WM_GPU_ANIM_CLOSE_RGB);
        int ba = alpha * 2;
        if (ba > 255) ba = 255;
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, x, y, w, 1,
                            ((uint32_t)ba << 24) | 0x00FFFFFFu);
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, x, y + h - 1, w, 1,
                            ((uint32_t)ba << 24) | 0x00D8E0F0u);
    }
}

void wm_draw(unsigned char* v){
    wm_gpu_compositor_service();
    if (v && wm_gpu_compositor_is_active()) {
        int dbx = 0, dby = 0, dbw = 0, dbh = 0;
        int db_on = wm_get_drag_box(&dbx, &dby, &dbw, &dbh) ? 1 : 0;
        if (db_on != g_gpu_dragbox_on ||
            (db_on && (dbx != g_gpu_dragbox_x || dby != g_gpu_dragbox_y ||
                       dbw != g_gpu_dragbox_w || dbh != g_gpu_dragbox_h))) {
            g_gpu_dragbox_on = db_on;
            g_gpu_dragbox_x = dbx;
            g_gpu_dragbox_y = dby;
            g_gpu_dragbox_w = dbw;
            g_gpu_dragbox_h = dbh;
            /* Full pass so the ui_surf overlay is rebuilt with the new box. */
            redraw = 1;
        }
        int full = redraw ? 1 : 0;
        if (full || g_gpu_client_dirty) {
            if (!wm_gpu_cpu_overlay_required() &&
                wm_gpu_render_frame(v, full)) {
                redraw = 0;
                g_gpu_client_dirty = 0;
                g_first_frame_drawn = 1;
                return;
            }
            /* GPU unavailable/fault: force full CPU frame (same frame). */
            redraw = 1;
            g_gpu_client_dirty = 0;
        } else {
            redraw = 0;
            g_first_frame_drawn = 1;
            return;
        }
    }
    if(redraw){
        extern void mouse_invalidate(void);
        mouse_invalidate();
        g_dirty_rect_count = 0;
        wm_render_desktop_background(v);
        wm_render_desktop_icons(v);
        draw_all(v);
        wm_draw_close_anims_cpu(v);
        if (desktop_shell_is_active()) {
            wm_dyn_win_t* fsw = top_fullscreen_win();
            if (!fsw || g_fs_menubar_reveal || menu_open) {
                draw_menubar(v);
            }
        }
        if (!uninit_dialog_checked && !ui_install_mode_requested()) {
            uninit_dialog_checked = 1;
            if (part_get_uninit_disk() != NULL) {
                uninit_dialog_active = 1;
            }
        }
        if(uninit_dialog_active) { draw_uninit_disk_dialog(v); }
        if(r0_confirm_active)    { draw_r0_confirm_dialog(v); }
        if(crash_dialog_active)  { draw_crash_dialog(v); }
        if(power_confirm)        { draw_power_dialog(v); }
        if (desktop_shell_is_active()) {
            draw_desktop_context_menu(v);
        }
        if (desktop_rename_active) {
            draw_desktop_rename_dialog(v);
        }
        if (alt_tab_active) {
            draw_alt_tab_switcher(v);
        }
        if (g_gpu_banner_timer > 0 && g_gpu_banner[0]) {
            wm_draw_gpu_banner(v);
        }
        if (ime_has_composition()) {
            int ax = 16, ay = screen_h - 62;
            if (desktop_rename_active) {
                ax = (screen_w - 300) / 2 + 16;
                ay = (screen_h - 110) / 2 + 64;
            } else {
                int act = top_visible_win_id();
                if (act >= WM_DYN_BASE && act < WM_DYN_BASE + WM_DYN_MAX &&
                    g_dyn_wins[act - WM_DYN_BASE].used) {
                    const wm_dyn_win_t* dw = &g_dyn_wins[act - WM_DYN_BASE];
                    int ocx = 0, ocy = 0;
                    win_client_origin(dw, &ocx, &ocy);
                    if (g_ime_anchor_win == act && g_ime_anchor_x >= 0 && g_ime_anchor_y >= 0) {
                        ax = ocx + g_ime_anchor_x;
                        ay = ocy + g_ime_anchor_y;
                    } else {
                        ax = ocx + 12;
                        ay = ocy + dw->client_h + 22;
                        if (ay + 48 > screen_h) ay = ocy + 24;
                    }
                }
            }
            ime_draw_popup(v, ax, ay);
        }
        /* If the GPU compositor is still active (modal overlay / unsupported
         * window format fallback), push this complete CPU frame through the
         * GPU primary surface so the GPU scanout keeps showing the desktop. */
        if (v && wm_gpu_compositor_is_active()) {
            g_gpu_bg_valid = 0;
            g_gpu_icons_valid = 0;
            (void)wm_gpu_compositor_present_cpu_frame(v, screen_w, screen_h,
                                                      screen_pitch);
        }
    }
    redraw=0;
    g_first_frame_drawn = 1;
}


static int in_icon(int mx, int my, int i) {
    desktop_item_t* item = desktop_get(i);
    if (!item) return 0;
    if (g_theme.glass) {
        return mx >= item->x - 16 && mx < item->x + 48 &&
               my >= item->y - 4 && my < item->y + 66;
    }
    return mx >= item->x - 4 && mx < item->x + 36 &&
           my >= item->y - 4 && my < item->y + 72;
}

static void open_icon_app(int clicked_icon) {
    if (ui_install_mode_requested() || !desktop_get(clicked_icon)) return;
    desktop_open_item(clicked_icon);
    last_click_icon = -1;
    last_click_icon_prev = -1;
    last_click_time_prev = 0;
    icon_pressed = -1;
    icon_dragging = -1;
    redraw = 1;
    need_mr = 1;
}

static void desktop_open_cmd_dir(const char* dir_path) {
    const char* target = (dir_path && dir_path[0]) ? dir_path : desktop_get_dir_path();
    desktop_focused = 0;
    if (pxe_launch_builtin_app("cmd.pxe", target, false) < 0) {
        wm_notify_banner(WM_TR("无法启动命令提示符", "Failed to start Command Prompt"));
    }
}

static void desktop_begin_rename(int idx) {
    if (!desktop_is_mutable()) {
        wm_notify_banner(WM_TR("实时模式桌面为只读", "Live Desktop is read-only"));
        return;
    }
    desktop_item_t* item = desktop_get(idx);
    if (!item) return;
    if (item->locked || vfs_path_is_protected(item->path)) {
        wm_notify_banner(WM_TR("受保护的桌面项目无法重命名", "Protected desktop item cannot be renamed"));
        return;
    }
    desktop_rename_active = 1;
    desktop_rename_idx = idx;
    desktop_rename_ok_pressed = 0;
    desktop_rename_cancel_pressed = 0;
    const char* src_name = (item->kind == DESKTOP_ITEM_SHORTCUT)
                               ? item->display_name
                               : item->name;
    strncpy(desktop_rename_buf, src_name, sizeof(desktop_rename_buf) - 1);
    desktop_rename_buf[sizeof(desktop_rename_buf) - 1] = '\0';
    desktop_rename_len = (int)strlen(desktop_rename_buf);
    redraw = 1;
    need_mr = 1;
}

static void desktop_commit_rename(void) {
    char error[96] = { 0 };
    int rc = desktop_rename_item(desktop_rename_idx, desktop_rename_buf,
                                 error, sizeof(error));
    desktop_rename_active = 0;
    desktop_rename_idx = -1;
    desktop_rename_ok_pressed = 0;
    desktop_rename_cancel_pressed = 0;
    if (rc != VFS_OK) {
        wm_notify_banner(error[0] ? error : WM_TR("重命名失败", "Rename failed"));
    } else {
        show_opened(WM_TR("已重命名项目", "Item Renamed"));
    }
    redraw = 1;
    need_mr = 1;
}

static void draw_desktop_rename_dialog(unsigned char* v) {
    if (!desktop_rename_active) return;
    int dw = 300, dh = 112;
    int dx = (screen_w - dw) / 2;
    int dy = (screen_h - dh) / 2;
    int ix = dx + 14, iy = dy + 36, iw = dw - 28, ih = 22;
    int oby = dy + 74;
    int cbx = dx + 46, obx = dx + 164;

    if (g_theme.glass) {
        wm_neko_draw_dialog_card(v, dx, dy, dw, dh,
                                 WM_TR("重命名桌面项目", "Rename Desktop Item"));
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, ix, iy, iw, ih, 0xF8FFFFFFu);
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, ix, iy, iw, 1, 0xCC4590F0u);
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, ix, iy + ih - 1, iw, 1, 0xCC4590F0u);
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, ix, iy, 1, ih, 0xCC4590F0u);
        cpu_blend_argb_rect(v, screen_pitch, screen_bpp, ix + iw - 1, iy, 1, ih, 0xCC4590F0u);
        uint32_t tf = wm_ttf_flags(0u);
        int fpx = wm_menu_font_px();
        font_draw_text_ttf(v, ix + 6, iy + (ih - fpx) / 2, desktop_rename_buf,
                           0x00181C28u, fpx, tf);
        int bw_text = font_measure_text_ttf(desktop_rename_buf, fpx, tf);
        if (bw_text <= 0 && desktop_rename_buf[0]) bw_text = font_text_width(desktop_rename_buf);
        int cur_x = ix + 6 + bw_text;
        if (cur_x < ix + iw - 4) {
            cpu_blend_argb_rect(v, screen_pitch, screen_bpp, cur_x + 1, iy + 4, 1, ih - 8,
                                0xE02468C8u);
        }
        int chov = (g_mouse_x >= cbx && g_mouse_x < cbx + 90 &&
                    g_mouse_y >= oby && g_mouse_y < oby + 22);
        int ohov = (g_mouse_x >= obx && g_mouse_x < obx + 90 &&
                    g_mouse_y >= oby && g_mouse_y < oby + 22);
        wm_neko_draw_button(v, cbx, oby, 90, 22, WM_TR("取消", "Cancel"),
                            0, chov, desktop_rename_cancel_pressed);
        wm_neko_draw_button(v, obx, oby, 90, 22, WM_TR("确定", "OK"),
                            1, ohov, desktop_rename_ok_pressed);
        return;
    }

    for (int y = dy + 2; y < dy + dh + 2 && y < screen_h; y++) {
        for (int x = dx + 2; x < dx + dw + 2 && x < screen_w; x++) {
            PUT_PIXEL(v, x, y, 0);
        }
    }
    for (int y = dy; y < dy + dh; y++) {
        for (int x = dx; x < dx + dw; x++) {
            PUT_PIXEL(v, x, y, 7);
        }
    }
    for (int x = dx; x < dx + dw; x++) {
        PUT_PIXEL(v, x, dy, 0);
        PUT_PIXEL(v, x, dy + dh - 1, 0);
        if (x > dx && x < dx + dw - 1) {
            PUT_PIXEL(v, x, dy + 1, 15);
            PUT_PIXEL(v, x, dy + dh - 2, 8);
        }
    }
    for (int y = dy; y < dy + dh; y++) {
        PUT_PIXEL(v, dx, y, 0);
        PUT_PIXEL(v, dx + dw - 1, y, 0);
        if (y > dy && y < dy + dh - 1) {
            PUT_PIXEL(v, dx + 1, y, 15);
            PUT_PIXEL(v, dx + dw - 2, y, 8);
        }
    }
    for (int y = dy + 2; y < dy + 20; y++) {
        for (int x = dx + 2; x < dx + dw - 2; x++) {
            PUT_PIXEL(v, x, y, 1);
        }
    }
    font_draw_text(v, dx + 10, dy + 4,
                   WM_TR("重命名桌面项目", "Rename Desktop Item"), 15);

    for (int y = iy; y < iy + ih; y++) {
        for (int x = ix; x < ix + iw; x++) {
            PUT_PIXEL(v, x, y, 15);
        }
    }
    for (int x = ix; x < ix + iw; x++) {
        PUT_PIXEL(v, x, iy, 0);
        PUT_PIXEL(v, x, iy + ih - 1, 0);
    }
    for (int y = iy; y < iy + ih; y++) {
        PUT_PIXEL(v, ix, y, 0);
        PUT_PIXEL(v, ix + iw - 1, y, 0);
    }
    font_draw_text(v, ix + 5, iy + 4, desktop_rename_buf, 0);
    int cur_x = ix + 5 + font_text_width(desktop_rename_buf);
    if (cur_x < ix + iw - 4) {
        for (int y = iy + 3; y < iy + ih - 3; y++) PUT_PIXEL(v, cur_x, y, 0);
    }

    for (int y = oby; y < oby + 22; y++) {
        for (int x = cbx; x < cbx + 90; x++) {
            PUT_PIXEL(v, x, y, desktop_rename_cancel_pressed ? 8 : 7);
        }
        for (int x = obx; x < obx + 90; x++) {
            PUT_PIXEL(v, x, y, desktop_rename_ok_pressed ? 0 : 1);
        }
    }
    for (int x = cbx; x < cbx + 90; x++) {
        PUT_PIXEL(v, x, oby, desktop_rename_cancel_pressed ? 0 : 15);
        PUT_PIXEL(v, x, oby + 21, desktop_rename_cancel_pressed ? 15 : 0);
    }
    for (int y = oby; y < oby + 22; y++) {
        PUT_PIXEL(v, cbx, y, desktop_rename_cancel_pressed ? 0 : 15);
        PUT_PIXEL(v, cbx + 89, y, desktop_rename_cancel_pressed ? 15 : 0);
    }
    for (int x = obx; x < obx + 90; x++) {
        PUT_PIXEL(v, x, oby, 0);
        PUT_PIXEL(v, x, oby + 21, 0);
    }
    for (int y = oby; y < oby + 22; y++) {
        PUT_PIXEL(v, obx, y, 0);
        PUT_PIXEL(v, obx + 89, y, 0);
    }
    const char* cl = WM_TR("取消", "Cancel");
    const char* ol = WM_TR("确定", "OK");
    font_draw_text(v, cbx + (90 - font_text_width(cl)) / 2, oby + 4,
                   cl, desktop_rename_cancel_pressed ? 15 : 0);
    font_draw_text(v, obx + (90 - font_text_width(ol)) / 2, oby + 4,
                   ol, 15);
}

static void draw_desktop_context_menu(unsigned char* v) {
    if (!desktop_menu_mode) return;
    int width = desktop_menu_mode == 1 ? 170 : 176;
    int rows = 7;
    int height = rows * 18 + 4;
    draw_menu_popup(v, desktop_menu_x, desktop_menu_y, width, height);
    wm_menu_popup_hover(v, desktop_menu_x, desktop_menu_y, width, rows, desktop_menu_y + 4);
    bool mut = desktop_is_mutable();
    if (desktop_menu_mode == 1) {
        desktop_item_t* item = desktop_get(desktop_menu_item);
        bool locked = !mut || !item || item->locked || vfs_path_is_protected(item->path);
        const char* labels[7] = {
            WM_TR("打开", "Open"),
            WM_TR("在此打开 CMD", "Open CMD Here"),
            WM_TR("剪切", "Cut"),
            WM_TR("复制", "Copy"),
            WM_TR("重命名...", "Rename..."),
            WM_TR("删除", "Delete"),
            WM_TR("属性", "Properties")
        };
        for (int r = 0; r < 7; r++) {
            int disabled = ((r == 2 || r == 4 || r == 5) && locked) ? 1 : 0;
            wm_text_pal(v, desktop_menu_x + 8, desktop_menu_y + 4 + r * 18,
                        labels[r], disabled ? 8 : 0);
        }
    } else {
        bool can_paste = mut && desktop_clipboard_can_paste();
        const char* labels[7] = {
            WM_TR("粘贴", "Paste"),
            mut ? WM_TR("新建文件夹", "New Folder") : WM_TR("实时模式: 只读", "Live: Read-only"),
            WM_TR("新建文本文档", "New Text File"),
            WM_TR("在此打开 CMD", "Open CMD Here"),
            WM_TR("在文件管理打开", "Open in Files"),
            WM_TR("重新排列桌面", "Rearrange Desktop"),
            WM_TR("刷新", "Refresh")
        };
        int dis[7] = { !can_paste, !mut, !mut, 0, 0, !mut, 0 };
        for (int r = 0; r < 7; r++) {
            wm_text_pal(v, desktop_menu_x + 8, desktop_menu_y + 4 + r * 18,
                        labels[r], dis[r] ? 8 : 0);
        }
    }
}

static int in_title_btn(int mx, int my, int cx, int cy) {
    int pad = wm_is_neko_theme() ? 2 : 0;
    return (mx >= cx - pad && mx < cx + g_theme.btn_size + pad &&
            my >= cy - pad && my < cy + g_theme.btn_size + pad);
}
static int in_cl(int mx, int my, int cx, int cy) { return in_title_btn(mx, my, cx, cy); }
static int in_mi(int mx, int my, int cx, int cy) { return in_title_btn(mx, my, cx, cy); }
static int in_mx(int mx, int my, int cx, int cy) { return in_title_btn(mx, my, cx, cy); }

static void wm_push_state_change(wm_dyn_win_t* dw) {
    if (!dw || !dw->used) return;
    pxe_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = PXE_EV_STATE_CHANGE;
    ev.win_id = dw->win_id;
    ev.arg0 = (int32_t)dw->win_state;
    ev.w = dw->client_w;
    ev.h = dw->client_h;
    wm_dyn_push_event(dw, &ev);
}

/* Change a dynamic window's presentation state. Geometry is restored exactly
 * when leaving maximized/fullscreen. Returns 1 if state changed. */
static int wm_apply_win_state(wm_dyn_win_t* dw, int new_state) {
    if (!dw || !dw->used) return 0;
    if (new_state != PXE_WIN_STATE_NORMAL &&
        new_state != PXE_WIN_STATE_MAXIMIZED &&
        new_state != PXE_WIN_STATE_FULLSCREEN) return 0;
    if (new_state == PXE_WIN_STATE_MAXIMIZED && !win_can_maximize(dw)) return 0;
    if (new_state == PXE_WIN_STATE_FULLSCREEN && !win_can_fullscreen(dw)) return 0;
    if (dw->win_state == (uint8_t)new_state) return 0;

    int old_state = dw->win_state;
    int old_cw = dw->client_w;
    int old_ch = dw->client_h;
    int old_x = dw->x;
    int old_y = dw->y;

    /* Remember the normal geometry and shade state before leaving NORMAL. */
    if (old_state == PXE_WIN_STATE_NORMAL) {
        dw->restore_x = dw->x;
        dw->restore_y = dw->y;
        dw->restore_w = dw->client_w;
        dw->restore_h = dw->client_h;
        dw->restore_shaded = (uint8_t)(dw->shaded ? 1 : 0);
    }
    if (old_state == PXE_WIN_STATE_FULLSCREEN && new_state == PXE_WIN_STATE_NORMAL) {
        /* Exiting fullscreen restores the pre-fullscreen state (Normal or Max). */
        if (dw->pre_fs_state == PXE_WIN_STATE_MAXIMIZED) new_state = PXE_WIN_STATE_MAXIMIZED;
    }

    if (new_state == PXE_WIN_STATE_FULLSCREEN) {
        dw->pre_fs_state = (uint8_t)(old_state == PXE_WIN_STATE_FULLSCREEN
                                         ? dw->pre_fs_state
                                         : (old_state == PXE_WIN_STATE_MAXIMIZED
                                                ? PXE_WIN_STATE_MAXIMIZED
                                                : PXE_WIN_STATE_NORMAL));
        dw->shaded = 0;
        int ncw = screen_w > 64 ? screen_w : dw->min_w;
        int nch = screen_h > 64 ? screen_h : dw->min_h;
        if (ncw > dw->alloc_stride) ncw = dw->alloc_stride;
        if (nch > dw->alloc_h) nch = dw->alloc_h;
        dw->x = 0;
        dw->y = 0;
        dw->client_w = ncw;
        dw->client_h = nch;
        dw->win_state = PXE_WIN_STATE_FULLSCREEN;
        g_fs_menubar_reveal = 0;
        menu_open = 0;
        menu_index = -1;
    } else if (new_state == PXE_WIN_STATE_MAXIMIZED) {
        dw->shaded = 0;
        int ncw = (screen_w > 64) ? (screen_w - 2 * g_theme.border_w) : dw->min_w;
        int nch = (screen_h > 64)
                      ? (screen_h - g_theme.menubar_h - g_theme.titlebar_h - g_theme.border_w)
                      : dw->min_h;
        if (ncw < dw->min_w) ncw = dw->min_w;
        if (nch < dw->min_h) nch = dw->min_h;
        if (ncw > dw->alloc_stride) ncw = dw->alloc_stride;
        if (nch > dw->alloc_h) nch = dw->alloc_h;
        dw->x = 0;
        dw->y = g_theme.menubar_h;
        dw->client_w = ncw;
        dw->client_h = nch;
        dw->win_state = PXE_WIN_STATE_MAXIMIZED;
        dw->pre_fs_state = PXE_WIN_STATE_NORMAL;
        if (old_state == PXE_WIN_STATE_FULLSCREEN) g_fs_menubar_reveal = 0;
    } else {
        int rw = win_frame_w(dw->restore_w >= dw->min_w ? dw->restore_w : dw->min_w);
        int rh = win_frame_h(dw->restore_h >= dw->min_h ? dw->restore_h : dw->min_h);
        int rx = dw->restore_x;
        int ry = dw->restore_y;
        clamp_win_pos(&rx, &ry, &rw, &rh,
                      dw->min_w + 2 * g_theme.border_w,
                      dw->min_h + g_theme.titlebar_h + g_theme.border_w);
        int ncw = rw - 2 * g_theme.border_w;
        int nch = rh - g_theme.titlebar_h - g_theme.border_w;
        if (ncw > dw->alloc_stride) ncw = dw->alloc_stride;
        if (nch > dw->alloc_h) nch = dw->alloc_h;
        dw->x = rx;
        dw->y = ry;
        dw->client_w = ncw;
        dw->client_h = nch;
        dw->shaded = dw->restore_shaded ? 1 : 0;
        dw->win_state = PXE_WIN_STATE_NORMAL;
        if (old_state == PXE_WIN_STATE_FULLSCREEN) {
            g_fs_menubar_reveal = 0;
            menu_open = 0;
            menu_index = -1;
        }
    }
    wm_push_state_change(dw);
    if (dw->client_w != old_cw || dw->client_h != old_ch ||
        dw->x != old_x || dw->y != old_y) {
        wm_dyn_push_simple(dw, PXE_EV_RESIZE);
    }
    wm_dyn_push_simple(dw, PXE_EV_REDRAW);
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    wm_bump_geom_generation();
    redraw = 1;
    need_mr = 1;
    return 1;
}

static void wm_toggle_maximize_dyn(wm_dyn_win_t* dw) {
    if (!dw || !dw->used || !win_can_maximize(dw)) return;
    int target = (dw->win_state == PXE_WIN_STATE_MAXIMIZED)
                     ? PXE_WIN_STATE_NORMAL
                     : PXE_WIN_STATE_MAXIMIZED;
    (void)wm_apply_win_state(dw, target);
}

static void wm_toggle_fullscreen_dyn(wm_dyn_win_t* dw) {
    if (!dw || !dw->used || !win_can_fullscreen(dw)) return;
    if (dw->win_state == PXE_WIN_STATE_FULLSCREEN) {
        int target = dw->pre_fs_state == PXE_WIN_STATE_MAXIMIZED
                         ? PXE_WIN_STATE_MAXIMIZED
                         : PXE_WIN_STATE_NORMAL;
        (void)wm_apply_win_state(dw, target);
    } else {
        (void)wm_apply_win_state(dw, PXE_WIN_STATE_FULLSCREEN);
    }
}
static int rs_dir(int mx, int my, int wx, int wy, int ww, int wh) {
    if(mx>=wx+ww-10 && mx<wx+ww && my>=wy+wh-10 && my<wy+wh) return 1;
    return 0;
}
int wm_is_dragging(void){return dragging || resizing || (icon_dragging != -1);}
int wm_get_drag_box(int* x, int* y, int* w, int* h){
    if (drag_active) {
        if (x) *x = drag_bx;
        if (y) *y = drag_by;
        if (w) *w = drag_bw;
        if (h) *h = drag_bh;
        return 1;
    }
    if (rs_active) {
        if (x) *x = rs_bx;
        if (y) *y = rs_by;
        if (w) *w = rs_bw;
        if (h) *h = rs_bh;
        return 1;
    }
    if (icon_drag_active) {
        if (x) *x = icon_drag_bx;
        if (y) *y = icon_drag_by;
        if (w) *w = 36;
        if (h) *h = 70;
        return 1;
    }
    return 0;
}
int wm_need_mouse_reset(void){int r=need_mr;need_mr=0;return r;}
void wm_set_input_event_tick(int tick){input_event_tick=tick;}
int wm_get_input_event_tick(void){
    return input_event_tick >= 0 ? input_event_tick : global_tick;
}

static void get_win_geom(int id, int* rx, int* ry, int* rw, int* rh, int* vis, int* min) {
    *rx = *ry = *rw = *rh = *vis = *min = 0;
    if (id >= WM_DYN_BASE && id < WM_DYN_BASE + WM_DYN_MAX) {
        const wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
        if (dw->used) {
            *rx = dw->x;
            *ry = dw->y;
            if (win_is_fullscreen(dw)) {
                *rw = dw->client_w;
                *rh = dw->client_h;
            } else {
                *rw = win_frame_w(dw->client_w);
                *rh = dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h);
            }
            *vis = 1;
            *min = win_is_fullscreen(dw) ? 0 : dw->shaded;
        }
    }
}

void wm_mouse_wheel(int mx, int my, int wheel) {
    if (!wheel) return;

    int volume_x = 0, volume_width = 0;
    notification_volume_span(&volume_x, &volume_width);
    int panel_x = 0, panel_y = 0, panel_w = 0, panel_h = 0;
    notification_volume_panel(&panel_x, &panel_y, &panel_w, &panel_h);
    int over_volume = (my >= 0 && my < g_theme.menubar_h &&
                       mx >= volume_x && mx < volume_x + volume_width) ||
                      (volume_popup_open && mx >= panel_x &&
                       mx < panel_x + panel_w && my >= panel_y &&
                       my < panel_y + panel_h);
    if (over_volume) {
        if (audio_is_muted()) {
            if (wheel > 0) audio_toggle_mute();
            else return;
        }
        int volume = audio_get_volume() + (wheel > 0 ? 5 : -5);
        if (volume < 0) volume = 0;
        if (volume > 100) volume = 100;
        audio_set_volume(volume);
        wm_sync_volume_state();
        redraw = 1;
        need_mr = 1;
        return;
    }

    for (int z = WM_Z_COUNT - 1; z >= 0; z--) {
        int id = z_order[z];
        int x = 0, y = 0, w = 0, h = 0, visible = 0, minimized = 0;
        get_win_geom(id, &x, &y, &w, &h, &visible, &minimized);
        if (!visible) continue;
        if (mx < x || mx >= x + w || my < y || my >= y + h) continue;
        if (minimized || id < WM_DYN_BASE ||
            id >= WM_DYN_BASE + WM_DYN_MAX) {
            return;
        }
        wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
        if (!dw->used) return;
        int ocx = 0, ocy = 0;
        win_client_origin(dw, &ocx, &ocy);
        int client_x = mx - ocx;
        int client_y = my - ocy;
        if (client_x < 0 || client_x >= dw->client_w ||
            client_y < 0 || client_y >= dw->client_h) {
            return;
        }
        pxe_event_t event;
        memset(&event, 0, sizeof(event));
        event.type = PXE_EV_MOUSE_WHEEL;
        event.win_id = dw->win_id;
        event.x = client_x;
        event.y = client_y;
        event.arg0 = wheel;
        wm_dyn_push_event(dw, &event);
        return;
    }
}

static void wm_push_ime_commit(wm_dyn_win_t* dw, const char* utf8) {
    if (!dw || !dw->used || dw->shaded || !utf8 || !utf8[0]) return;
    if ((unsigned char)utf8[0] < 0x80u && utf8[1] == '\0') {
        pxe_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = PXE_EV_KEY_DOWN;
        ev.win_id = dw->win_id;
        ev.key = (int)(unsigned char)utf8[0];
        wm_dyn_push_event(dw, &ev);
        return;
    }
    const char* p = utf8;
    while (*p) {
        char chunk[64];
        size_t clen = 0;
        while (*p) {
            const char* prev = p;
            (void)utf8_decode_next(&p);
            size_t adv = (size_t)(p - prev);
            if (clen + adv >= sizeof(chunk) - 1) {
                p = prev;
                break;
            }
            memcpy(chunk + clen, prev, adv);
            clen += adv;
        }
        if (clen == 0) break;
        chunk[clen] = '\0';
        pxe_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = PXE_EV_KEY_DOWN;
        ev.win_id = dw->win_id;
        ev.key = PXE_KEY_UTF8;
        memcpy(ev.text, chunk, clen + 1);
        wm_dyn_push_event(dw, &ev);
    }
}

static int wm_translate_input_key(int key) {
    if (key == INPUT_CODE_ENTER) return PXE_KEY_ENTER;
    if (key >= INPUT_CODE_UP && key <= INPUT_CODE_DELETE) {
        return PXE_KEY_UP + (key - INPUT_CODE_UP);
    }
    switch (key) {
        case INPUT_CODE_F1:  return PXE_KEY_F1;
        case INPUT_CODE_F2:  return PXE_KEY_F2;
        case INPUT_CODE_F3:  return PXE_KEY_F3;
        case INPUT_CODE_F4:  return PXE_KEY_F4;
        case INPUT_CODE_F5:  return PXE_KEY_F5;
        case INPUT_CODE_F6:  return PXE_KEY_F6;
        case INPUT_CODE_F7:  return PXE_KEY_F7;
        case INPUT_CODE_F8:  return PXE_KEY_F8;
        case INPUT_CODE_F9:  return PXE_KEY_F9;
        case INPUT_CODE_F10: return PXE_KEY_F10;
        case INPUT_CODE_F11: return PXE_KEY_F11;
        case INPUT_CODE_F12: return PXE_KEY_F12;
        case INPUT_CODE_KP0: return PXE_KEY_KP0;
        case INPUT_CODE_KP1: return PXE_KEY_KP1;
        case INPUT_CODE_KP2: return PXE_KEY_KP2;
        case INPUT_CODE_KP3: return PXE_KEY_KP3;
        case INPUT_CODE_KP4: return PXE_KEY_KP4;
        case INPUT_CODE_KP5: return PXE_KEY_KP5;
        case INPUT_CODE_KP6: return PXE_KEY_KP6;
        case INPUT_CODE_KP7: return PXE_KEY_KP7;
        case INPUT_CODE_KP8: return PXE_KEY_KP8;
        case INPUT_CODE_KP9: return PXE_KEY_KP9;
        default: return key;
    }
}

void wm_handle_key_up(int key) {
    if (desktop_focused) return;
    int active_win = top_visible_win_id();
    if (active_win < WM_DYN_BASE || active_win >= WM_DYN_BASE + WM_DYN_MAX) return;
    wm_dyn_win_t* dw = &g_dyn_wins[active_win - WM_DYN_BASE];
    if (!dw->used || dw->shaded) return;
    int pxe_key = wm_translate_input_key(key);
    int mods = (keyboard_get_ctrl() ? PXE_MOD_CTRL : 0) |
               (keyboard_get_shift() ? PXE_MOD_SHIFT : 0) |
               (keyboard_get_alt() ? PXE_MOD_ALT : 0);
    pxe_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = PXE_EV_KEY_UP;
    ev.win_id = dw->win_id;
    ev.key = pxe_key;
    ev.modifiers = (uint32_t)mods;
    wm_dyn_push_event(dw, &ev);
}

int wm_should_hide_cursor(int mx, int my) {
    if (desktop_focused || menu_open || wm_is_dragging()) return 0;
    int active_win = top_visible_win_id();
    if (active_win < WM_DYN_BASE || active_win >= WM_DYN_BASE + WM_DYN_MAX) return 0;
    wm_dyn_win_t* dw = &g_dyn_wins[active_win - WM_DYN_BASE];
    if (!dw->used || dw->shaded || !dw->hide_cursor) return 0;
    int ocx = 0, ocy = 0;
    win_client_origin(dw, &ocx, &ocy);
    if (mx >= ocx && mx < ocx + dw->client_w &&
        my >= ocy && my < ocy + dw->client_h) {
        return 1;
    }
    return 0;
}

void wm_update(unsigned char* v, int mx, int my, int mb, int mb_press, int mb_release)
{
    static int last_processed_tick = 0;
    static int last_status_tick = -1;
    static int last_focus_dyn = -1;
    static net_info_t net_state;
    /* First LFB push has already happened when the main loop calls us. */
    if (g_first_frame_drawn && !g_first_frame_notified) {
        g_first_frame_notified = 1;
        sys_sound_on_first_frame();
    }
    sys_sound_poll();
    int dt = global_tick - last_processed_tick;
    if (dt < 0) dt = 0;
    g_mouse_x = mx;
    g_mouse_y = my;
    if (mb_press || mb_release) g_click_full_refresh_pending = 1;

    /* Deliver focus gained / lost transitions to dynamic PXE windows. */
    {
        int cur_focus = desktop_focused ? -1 : top_visible_win_id();
        if (cur_focus < WM_DYN_BASE || cur_focus >= WM_DYN_BASE + WM_DYN_MAX) {
            cur_focus = -1;
        }
        if (cur_focus != last_focus_dyn) {
            if (last_focus_dyn >= WM_DYN_BASE && last_focus_dyn < WM_DYN_BASE + WM_DYN_MAX) {
                wm_dyn_win_t* old_dw = &g_dyn_wins[last_focus_dyn - WM_DYN_BASE];
                if (old_dw->used) {
                    pxe_event_t fev;
                    memset(&fev, 0, sizeof(fev));
                    fev.type = PXE_EV_FOCUS_LOST;
                    fev.win_id = old_dw->win_id;
                    wm_dyn_push_event(old_dw, &fev);
                }
            }
            if (cur_focus >= WM_DYN_BASE && cur_focus < WM_DYN_BASE + WM_DYN_MAX) {
                wm_dyn_win_t* new_dw = &g_dyn_wins[cur_focus - WM_DYN_BASE];
                if (new_dw->used) {
                    pxe_event_t fev;
                    memset(&fev, 0, sizeof(fev));
                    fev.type = PXE_EV_FOCUS_GAINED;
                    fev.win_id = new_dw->win_id;
                    wm_dyn_push_event(new_dw, &fev);
                }
            }
            last_focus_dyn = cur_focus;
        }
    }

    /* Tier 2 owns the only visible scanout, so its GPU frame draws the
     * software cursor.  Schedule a new GPU frame whenever the pointer moves. */
    if (wm_gpu_compositor_set_cursor(mx, my, !wm_should_hide_cursor(mx, my)) &&
        wm_gpu_compositor_is_active()) {
        g_gpu_client_dirty = 1;
    }

    if (global_tick != last_status_tick) {
        last_status_tick = global_tick;
        net_get_info(&net_state);
        wm_sync_volume_state();
    }
    int net_x = 0, net_w = 0;
    notification_net_span(&net_x, &net_w);
    int net_hover = net_state.present && my >= 0 && my < g_theme.menubar_h &&
                    mx >= net_x && mx < net_x + net_w;
    int net_zh = settings_is_language_zh();
    if (net_hover != g_net_hover ||
        net_state.present != g_net_last_present ||
        net_state.link_up != g_net_last_link ||
        net_state.ip != g_net_last_ip ||
        net_zh != g_net_last_zh) {
        g_net_hover = net_hover;
        g_net_last_present = net_state.present;
        g_net_last_link = net_state.link_up;
        g_net_last_ip = net_state.ip;
        g_net_last_zh = net_zh;
        redraw = 1;
        need_mr = 1;
    }

    /* Fullscreen top-edge menubar reveal with hysteresis: entering the top
     * row (or clicking it) reveals the bar; moving below menubar_h+4 hides it. */
    {
        wm_dyn_win_t* fs_top = top_fullscreen_win();
        if (fs_top) {
            int want = g_fs_menubar_reveal;
            if (my <= 0) want = 1;
            else if (my > g_theme.menubar_h + 4) want = 0;
            if (menu_open || volume_popup_open) want = 1;
            if (want != g_fs_menubar_reveal) {
                g_fs_menubar_reveal = want;
                redraw = 1;
                need_mr = 1;
            }
        } else if (g_fs_menubar_reveal) {
            g_fs_menubar_reveal = 0;
            redraw = 1;
            need_mr = 1;
        }
    }

    if (dt > 0) {
        last_processed_tick = global_tick;
        if (opened_msg_timer > 0) {
            opened_msg_timer -= dt;
            if (opened_msg_timer <= 0) {
                opened_msg_timer = 0;
                opened_msg[0] = 0;
                redraw = 1;
                need_mr = 1;
            }
        }
        if (g_gpu_banner_timer > 0) {
            g_gpu_banner_timer -= dt;
            if (g_gpu_banner_timer <= 0) {
                g_gpu_banner_timer = 0;
                g_gpu_banner[0] = '\0';
                redraw = 1;
                need_mr = 1;
            }
        }
        /* Step window open/close and glass-bead hover animations (Neko tiers
         * only; Classic / safe / installer reset state). */
        int anim_running = 0;
        int anim_on = wm_animations_enabled();
        for (int s = 0; s < WM_DYN_MAX; s++) {
            wm_dyn_win_t* adw = &g_dyn_wins[s];
            if (!adw->used) continue;
            if (!anim_on) {
                adw->open_anim_pending = 0;
                adw->open_anim_start = 0;
                adw->hover_anim[0] = 0;
                adw->hover_anim[1] = 0;
                adw->hover_anim[2] = 0;
                continue;
            }
            if (adw->open_anim_pending && !adw->open_anim_start) {
                uint32_t now = wm_anim_now();
                anim_running = 1;
                if (now >= adw->open_anim_create_tick &&
                    now - adw->open_anim_create_tick >= 30u) {
                    adw->open_anim_pending = 0;
                    adw->open_anim_start = now;
                }
            }
            if (adw->open_anim_start) {
                uint32_t now = wm_anim_now();
                uint32_t el = now >= adw->open_anim_start ?
                              now - adw->open_anim_start : 0;
                /* Always request the final clean frame after clearing. */
                anim_running = 1;
                if (el >= WM_ANIM_TICKS) adw->open_anim_start = 0;
            }
            for (int b = 0; b < 3; b++) {
                int target = (g_hover_btn_win == adw->win_id &&
                              g_hover_btn == (b + 1)) ? WM_HOVER_ANIM_MAX : 0;
                if ((int)adw->hover_anim[b] != target) {
                    if ((int)adw->hover_anim[b] < target) adw->hover_anim[b]++;
                    else adw->hover_anim[b]--;
                    anim_running = 1;
                }
            }
        }
        if (!anim_on) {
            for (int c = 0; c < WM_CLOSE_ANIM_MAX; c++) g_close_anims[c].active = 0;
        } else {
            uint32_t now = wm_anim_now();
            for (int c = 0; c < WM_CLOSE_ANIM_MAX; c++) {
                wm_close_anim_t* ca = &g_close_anims[c];
                if (!ca->active) continue;
                uint32_t el = now >= ca->start ? now - ca->start : 0;
                anim_running = 1;
                if (el >= WM_ANIM_TICKS) ca->active = 0;
            }
        }
        if (anim_running) {
            redraw = 1;
            need_mr = 1;
        }
    }

    if (g_pxe_layout_dirty) {
        g_pxe_layout_dirty = 0;
        redraw = 1;
        need_mr = 1;
    }

    if (g_theme.glass) {
        wm_update_hover(v, mx, my);
        if (menu_open || desktop_menu_mode || power_confirm || alt_tab_active ||
            uninit_dialog_active || r0_confirm_active || crash_dialog_active ||
            desktop_rename_active || volume_popup_open) {
            static int last_overlay_hover_y = -999;
            static int last_overlay_hover_x = -999;
            if (my != last_overlay_hover_y || mx != last_overlay_hover_x) {
                last_overlay_hover_y = my;
                last_overlay_hover_x = mx;
                redraw = 1;
                need_mr = 1;
            }
        }
    }

    int volume_x = 0, volume_width = 0;
    notification_volume_span(&volume_x, &volume_width);
    int panel_x = 0, panel_y = 0, panel_w = 0, panel_h = 0;
    notification_volume_panel(&panel_x, &panel_y, &panel_w, &panel_h);
    int volume_icon_hit =
        mx >= volume_x && mx < volume_x + volume_width && my >= 0 && my < g_theme.menubar_h;
    int volume_slider_hit =
        mx >= panel_x + 14 && mx < panel_x + 43 &&
        my >= panel_y + 24 && my < panel_y + 108;
    int volume_mute_hit =
        mx >= panel_x + 5 && mx < panel_x + 51 &&
        my >= panel_y + 114 && my < panel_y + 136;

    if (volume_drag_active) {
        if (mb & INPUT_MOUSE_LEFT) {
            volume_set_from_y(my);
            if (g_pxe_present_dirty) {
                g_pxe_present_dirty = 0;
                redraw = 1;
                need_mr = 1;
            }
            return;
        }
        volume_drag_active = 0;
        (void)settings_save();
        if (mb_release) {
            redraw = 1;
            need_mr = 1;
            return;
        }
    }
    if (volume_popup_open && mb_press) {
        int volume_panel_hit =
            mx >= panel_x && mx < panel_x + panel_w &&
            my >= panel_y && my < panel_y + panel_h;
        if (volume_icon_hit) {
            volume_popup_open = 0;
            redraw = 1;
            need_mr = 1;
            return;
        } else if (volume_mute_hit) {
            audio_toggle_mute();
            wm_sync_volume_state();
            (void)settings_save();
            redraw = 1;
            need_mr = 1;
            return;
        } else if (volume_slider_hit) {
            volume_drag_active = 1;
            volume_set_from_y(my);
            redraw = 1;
            need_mr = 1;
            return;
        } else if (volume_panel_hit) {
            redraw = 1;
            need_mr = 1;
            return;
        } else {
            /* Close popup and allow the click to pass through to windows below */
            volume_popup_open = 0;
            redraw = 1;
            need_mr = 1;
        }
    }

    if (!wm_is_dragging()) {
        int present_pending = 0;
        uint64_t pfl = wm_irq_save();
        present_pending = g_pxe_present_dirty;
        g_pxe_present_dirty = 0;
        wm_irq_restore(pfl);
        if (present_pending) {
        int force_click_full = 0;
        if (g_click_full_refresh_pending) {
            g_click_full_refresh_pending = 0;
            force_click_full = 1;
        }
        if (force_click_full) {
            redraw = 1;
            need_mr = 1;
        } else if (wm_gpu_compositor_is_active() &&
                   !wm_gpu_cpu_overlay_required()) {
            /* GPU compositor consumes window dirty rects in wm_draw(); the
             * GPU frame is recomposited incrementally in that same tick. */
            g_gpu_client_dirty = 1;
        } else if (redraw || !v || power_confirm || crash_dialog_active ||
            r0_confirm_active || uninit_dialog_active || menu_open ||
            volume_popup_open || icon_dragging != -1 || opened_msg[0] != 0 ||
            ime_has_composition() || alt_tab_active) {
            redraw = 1;
            need_mr = 1;
        } else {
            bool need_full = false;
            for (int i = 0; i < WM_Z_COUNT; i++) {
                int id = z_order[i];
                if (id < WM_DYN_BASE || id >= WM_DYN_BASE + WM_DYN_MAX) continue;
                wm_dyn_win_t* dw = &g_dyn_wins[id - WM_DYN_BASE];
                if (!dw->used || !dw->present_dirty) continue;

                uint64_t fl = wm_irq_save();
                dw->present_dirty = false;
                int drx = dw->dirty_rx;
                int dry = dw->dirty_ry;
                int drw = dw->dirty_rw;
                int drh = dw->dirty_rh;
                dw->dirty_rx = 0;
                dw->dirty_ry = 0;
                dw->dirty_rw = 0;
                dw->dirty_rh = 0;
                wm_irq_restore(fl);

                if (dw->shaded || !dw->canvas_kvirt) continue;
                int cw = dw->client_w;
                int ch = dw->client_h;
                if (cw > dw->alloc_stride) cw = dw->alloc_stride;
                if (ch > dw->alloc_h) ch = dw->alloc_h;
                if (drw <= 0 || drh <= 0) {
                    drx = 0;
                    dry = 0;
                    drw = cw;
                    drh = ch;
                } else {
                    if (drx < 0) { drw += drx; drx = 0; }
                    if (dry < 0) { drh += dry; dry = 0; }
                    if (drx + drw > cw) drw = cw - drx;
                    if (dry + drh > ch) drh = ch - dry;
                }
                if (drw <= 0 || drh <= 0) continue;

                int d_cx = 0, d_cy = 0;
                win_client_origin(dw, &d_cx, &d_cy);
                int sx = d_cx + drx;
                int sy = d_cy + dry;
                if (dyn_rect_occluded(i, sx, sy, drw, drh)) {
                    need_full = true;
                    break;
                }
                /* Direct Scanout fast path: unobstructed truecolor/RGB565 window bypasses backbuffer */
                bool direct_ok = false;
                if (!redraw && !dragging && !power_confirm && !crash_dialog_active &&
                    !r0_confirm_active && !uninit_dialog_active && !menu_open &&
                    !volume_popup_open && icon_dragging == -1 && g_dirty_rect_count == 0 &&
                    !dyn_rect_overlaps_glass(i, sx, sy, drw, drh) &&
                    (dw->format == PXE_CANVAS_RGB32 || dw->format == PXE_CANVAS_RGB565)) {
                    const uint8_t* front = (const uint8_t*)dw->canvas_kvirt +
                                           (size_t)dw->front_buf * dw->slot_bytes;
                    bool hits_grip = (dw->flags & PXE_WIN_RESIZABLE) &&
                                     (drx + drw > dw->client_w - 10) &&
                                     (dry + drh > dw->client_h - 10);
                    if (!hits_grip) {
                        direct_ok = copy_direct_surface_to_lfb(
                            front, dw->pitch, dw->format,
                            drx, dry, sx, sy, drw, drh);
                    } else if (dry < dw->client_h - 10) {
                        /* Resizable windows (e.g. VPlayer) still direct-scanout the
                         * entire body above the 10px resize grip strip, avoiding
                         * full-frame backbuffer double-copying on CPU 0. */
                        int main_h = (dw->client_h - 10) - dry;
                        if (main_h > 0 && main_h < drh &&
                            copy_direct_surface_to_lfb(
                                front, dw->pitch, dw->format,
                                drx, dry, sx, sy, drw, main_h)) {
                            int rem_y = dry + main_h;
                            int rem_h = drh - main_h;
                            blit_dyn_client_rect(v, dw, drx, rem_y, drw, rem_h);
                            wm_push_dirty_rect(sx, sy + main_h, drw, rem_h);
                            wm_glass_propagate_rect(v, sx, sy + main_h, drw, rem_h, i);
                            direct_ok = true;
                        }
                    }
                }
                if (!direct_ok) {
                    blit_dyn_client_rect(v, dw, drx, dry, drw, drh);
                    wm_push_dirty_rect(sx, sy, drw, drh);
                    wm_glass_propagate_rect(v, sx, sy, drw, drh, i);
                }
            }
            if (need_full) {
                redraw = 1;
                need_mr = 1;
            }
        }
        }
    }

    // Poll RTC every ~0.5s. global_tick is a 100 Hz counter (apic_get_ticks), so 50 ticks.
    static int last_rtc_tick = 0;
    static char last_clock_text[32];
    if (global_tick - last_rtc_tick >= 50 || global_tick < last_rtc_tick || last_s == -1) {
        last_rtc_tick = global_tick;
        int h, m, s;
        get_time(&h, &m, &s);
        last_s = s;
        char next_clock[32];
        format_clock_text(next_clock, sizeof(next_clock));
        if (strcmp(next_clock, last_clock_text) != 0) {
            if (!dragging) {
                if (!redraw && v && !power_confirm && !crash_dialog_active &&
                    !r0_confirm_active && !uninit_dialog_active && !menu_open &&
                    !volume_popup_open && icon_dragging == -1) {
                    if (g_theme.glass) {
                        /* Glass menubar: redraw the transparent bar in place. */
                        if (wm_gpu_compositor_is_active()) {
                            /* GPU scanout owns the screen; rebuild the Crystal
                             * overlay (menubar clock/tray) via a full frame. */
                            redraw = 1;
                            need_mr = 1;
                        } else if (wm_menubar_visible() && !g_net_hover && !opened_msg[0]) {
                            draw_menubar(v);
                            wm_push_dirty_rect(0, 0, screen_w, g_theme.menubar_h + 1);
                        } else {
                            redraw = 1;
                        }
                    } else {
                        int old_width = (int)strlen(last_clock_text) * 8;
                        int new_width = (int)strlen(next_clock) * 8;
                        int width = old_width > new_width ? old_width : new_width;
                        int volume_x = 0, volume_width = 0;
                        notification_volume_span(&volume_x, &volume_width);
                        int ime_x = 0;
                        notification_ime_span(&ime_x, NULL);
                        int cx0 = screen_w - width - 84;
                        if (ime_x - 4 < cx0) cx0 = ime_x - 4;
                        if (cx0 < 24) cx0 = 24;
                        for (int cy = 0; cy < g_theme.menubar_h; cy++) {
                            for (int cx = cx0; cx < screen_w; cx++) {
                                PUT_PIXEL(v, cx, cy, 15);
                            }
                        }
                        int tx = screen_w - new_width - 10;
                        if (tx < 24) tx = 24;
                        if (wm_menubar_visible()) {
                            draw_ime_indicator(v);
                            draw_volume_icon(v, volume_x, 2);
                            font_draw_text(v, tx, 2, next_clock, 0);
                            wm_push_dirty_rect(cx0, 0, screen_w - cx0, g_theme.menubar_h);
                        }
                    }
                } else {
                    redraw = 1;
                }
            }
            strncpy(last_clock_text, next_clock,
                    sizeof(last_clock_text) - 1);
            last_clock_text[sizeof(last_clock_text) - 1] = '\0';
        }
    }

    /* Highest-priority emergency Task Manager hotkey (Ctrl+Shift+Esc),
     * always works even across crash/modal dialogs or when Desktop Shell is down. */
    if (keyboard_consume_taskmgr_hotkey() && !ui_install_mode_requested()) {
        power_confirm = 0;
        crash_dialog_active = 0;
        r0_confirm_active = 0;
        uninit_dialog_active = 0;
        menu_open = 0;
        desktop_menu_mode = 0;
        alt_tab_active = 0;
        pxe_launch_builtin_app("taskmgr.pxe", NULL, true);
        redraw = 1;
        need_mr = 1;
        return;
    }

    if(power_confirm){
        int dx = 0, dy = 0, dw = 0, dh = 0, cbx = 0, obx = 0, oby = 0, bw = 0, bh = 0;
        power_dialog_geom(&dx, &dy, &dw, &dh, &cbx, &obx, &oby, &bw, &bh);
        (void)dx; (void)dy; (void)dw; (void)dh;

        if(mb_press && mx>=cbx && mx<cbx+bw && my>=oby && my<oby+bh){power_cancel_pressed=1;redraw=1;need_mr=1;}
        if(mb_release && power_cancel_pressed){power_cancel_pressed=0;
            if(mx>=cbx && mx<cbx+bw && my>=oby && my<oby+bh){power_confirm=0;redraw=1;}else{redraw=1;}}
        if(mb_press && mx>=obx && mx<obx+bw && my>=oby && my<oby+bh){power_ok_pressed=1;redraw=1;need_mr=1;}
        if(mb_release && power_ok_pressed){power_ok_pressed=0;
            if(mx>=obx && mx<obx+bw && my>=oby && my<oby+bh){
                if(power_confirm==1) {
                    sys_reboot();
                } else {
                    sys_shutdown();
                }
            }else{redraw=1;}}
        int pkey = keyboard_get_key();
        if (pkey == 27) {
            power_confirm = 0;
            power_cancel_pressed = 0;
            power_ok_pressed = 0;
            redraw = 1;
            need_mr = 1;
        } else if (pkey == INPUT_CODE_ENTER || pkey == '\n' || pkey == '\r') {
            if (power_confirm == 1) sys_reboot();
            else sys_shutdown();
        }
        if(redraw) { need_mr=1; }
        return;
    }

    if (crash_dialog_active) {
        int dw = 380, dh = 144;
        int dx = (screen_w - dw) / 2;
        int dy = (screen_h - dh) / 2;
        int obx = dx + dw - 96, oby = dy + dh - 32;

        if (mb_press && mx >= obx && mx < obx + 80 && my >= oby && my < oby + 22) {
            crash_ok_pressed = 1;
            redraw = 1;
            need_mr = 1;
        }
        if (mb_release && crash_ok_pressed) {
            crash_ok_pressed = 0;
            if (mx >= obx && mx < obx + 80 && my >= oby && my < oby + 22) {
                crash_dialog_active = 0;
            }
            redraw = 1;
            need_mr = 1;
        }
        if (keyboard_get_key() == '\n') {
            crash_dialog_active = 0;
            crash_ok_pressed = 0;
            redraw = 1;
            need_mr = 1;
        }
        return;
    }

    if (r0_confirm_active) {
        int dw = 380, dh = 124;
        int dx = (screen_w - dw) / 2;
        int dy = (screen_h - dh) / 2;
        int cbx = dx + 40, obx = dx + 210, oby = dy + 86;

        if (mb_press && mx >= cbx && mx < cbx + 110 && my >= oby && my < oby + 22) {
            r0_cancel_pressed = 1;
            redraw = 1;
            need_mr = 1;
        }
        if (mb_release && r0_cancel_pressed) {
            r0_cancel_pressed = 0;
            if (mx >= cbx && mx < cbx + 110 && my >= oby && my < oby + 22) {
                r0_confirm_active = 0;
            }
            redraw = 1;
            need_mr = 1;
        }
        if (mb_press && mx >= obx && mx < obx + 130 && my >= oby && my < oby + 22) {
            r0_run_pressed = 1;
            redraw = 1;
            need_mr = 1;
        }
        if (mb_release && r0_run_pressed) {
            r0_run_pressed = 0;
            if (mx >= obx && mx < obx + 130 && my >= oby && my < oby + 22) {
                char launch_path[128];
                char launch_arg1[128];
                int has_arg1 = r0_confirm_has_arg1;
                strcpy(launch_path, r0_confirm_path);
                strcpy(launch_arg1, r0_confirm_arg1);
                r0_confirm_active = 0;
                redraw = 1;
                need_mr = 1;
                const char* argv_local[2];
                argv_local[0] = launch_path;
                argv_local[1] = has_arg1 ? launch_arg1 : NULL;
                pxe_spawn_file(launch_path, has_arg1 ? 2 : 1, argv_local, NULL, true);
            } else {
                redraw = 1;
                need_mr = 1;
            }
        }
        return;
    }

    if(uninit_dialog_active){
        int dw = 280, dh = 86;
        int dx = (screen_w - dw) / 2;
        int dy = (screen_h - dh) / 2;
        int cbx = dx + 24, obx = dx + 156, oby = dy + 52;

        if(mb_press && mx>=cbx && mx<cbx+100 && my>=oby && my<oby+22){uninit_ignore_pressed=1;need_mr=1;}
        if(mb_release && uninit_ignore_pressed){uninit_ignore_pressed=0;
            if(mx>=cbx && mx<cbx+100 && my>=oby && my<oby+22){
                part_clear_uninit_disk();
                uninit_dialog_active=0;
                redraw=1;
            } else {redraw=1;}
        }
        if(mb_press && mx>=obx && mx<obx+100 && my>=oby && my<oby+22){uninit_init_pressed=1;need_mr=1;}
        if(mb_release && uninit_init_pressed){uninit_init_pressed=0;
            if(mx>=obx && mx<obx+100 && my>=oby && my<oby+22){
                blkdev_t* d = part_get_uninit_disk();
                if (d) {
                    part_initialize_disk(d);
                    part_clear_uninit_disk();
                    vfs_init();
                }
                uninit_dialog_active=0;
                redraw=1;
                show_opened(WM_TR("磁盘已初始化", "Disk Initialized"));
            } else {redraw=1;}
        }
        if(redraw) { need_mr=1; }
        return;
    }

    int active_win = top_visible_win_id();
    wm_dyn_win_t* pxe_mb_win = (!ui_install_mode_requested()) ? get_active_pxe_menubar_win() : NULL;

    // Menu bar interaction
    if (desktop_shell_is_active() && menu_open && mb_press) {
        bool inst_mode = ui_install_mode_requested();
        int mb_h = g_theme.menubar_h;
        int item_y = mb_h + 4;
        if (menu_index == 4) { // Apple Logo
            int item_count = inst_mode ? 2 : 5;
            if (mx >= 4 && mx < 4 + 176 && my >= mb_h && my < mb_h + item_count*18 + 4) {
                int item = (my - item_y) / 18;
                if (inst_mode) {
                    if (item == 0) { power_confirm = 1; }
                    if (item == 1) { power_confirm = 2; }
                } else if (item >= 0 && item < 5) {
                    if (item == 0) { pxe_launch_builtin_app("about.pxe", NULL, false); }
                    if (item == 1) { pxe_launch_builtin_app("sysinfo.pxe", NULL, true); }
                    if (item == 2) { pxe_launch_builtin_app("taskmgr.pxe", NULL, true); }
                    if (item == 3) { power_confirm = 1; }
                    if (item == 4) { power_confirm = 2; }
                }
            }
        } else if (pxe_mb_win && !inst_mode) {
            const pxe_menu_bar_t* mb_bar = &pxe_mb_win->menu_bar;
            if (menu_index >= 0 && menu_index < mb_bar->menu_count && menu_index < PXE_MAX_MENUS) {
                const pxe_menu_t* pm = &mb_bar->menus[menu_index];
                int mx_pos = 0, mw = 0;
                get_pxe_menu_span(mb_bar, menu_index, &mx_pos, &mw);
                int cnt = pm->item_count;
                if (cnt > PXE_MAX_MENU_ITEMS) cnt = PXE_MAX_MENU_ITEMS;
                if (cnt > 0 && mx >= mx_pos - 4 && mx < mx_pos - 4 + 176 &&
                    my >= mb_h && my < mb_h + cnt * 18 + 4) {
                    int item = (my - item_y) / 18;
                    if (item >= 0 && item < cnt && pm->items[item].enabled) {
                        pxe_event_t ev;
                        memset(&ev, 0, sizeof(ev));
                        ev.type = PXE_EV_MENU;
                        ev.win_id = pxe_mb_win->win_id;
                        ev.arg0 = menu_index;
                        ev.arg1 = item;
                        wm_dyn_push_event(pxe_mb_win, &ev);
                    }
                }
            }
        } else if (menu_index == 2 && !inst_mode) { // View
            if (mx >= 106 && mx < 106 + 160 && my >= mb_h && my < mb_h + 1*18 + 4) {
                if (desktop_is_mutable()) {
                    desktop_rearrange();
                    show_opened(WM_TR("已重新排列桌面", "Desktop Rearranged"));
                } else {
                    wm_notify_banner(WM_TR("实时模式桌面为只读", "Live Desktop is read-only"));
                }
            }
        }
        menu_open = 0;
        redraw = 1;
        need_mr = 1;
        return;
    }

    if (desktop_shell_is_active() && wm_menubar_visible() && mb_press && my < g_theme.menubar_h) {
        bool inst_mode = ui_install_mode_requested();
        int ime_x = 0, ime_width = 0;
        notification_ime_span(&ime_x, &ime_width);
        int volume_x = 0, volume_width = 0;
        notification_volume_span(&volume_x, &volume_width);
        int net_x = 0, net_width = 0;
        notification_net_span(&net_x, &net_width);
        if (mx >= net_x && mx < net_x + net_width) {
            menu_open = 0;
            volume_popup_open = 0;
            (void)pxe_launch_builtin_app("cpanel.pxe", "wifi", false);
            redraw = 1;
            need_mr = 1;
            return;
        }
        if (mx >= ime_x && mx < ime_x + ime_width) {
            ime_toggle();
            menu_open = 0;
            volume_popup_open = 0;
            redraw = 1;
            need_mr = 1;
        } else if (mx >= volume_x && mx < volume_x + volume_width) {
            volume_popup_open = !volume_popup_open;
            volume_drag_active = 0;
            redraw = 1;
            need_mr = 1;
        } else if (mx >= 4 && mx < 24) {
            menu_open = (menu_open && menu_index == 4) ? 0 : 1;
            menu_index = 4;
            redraw = 1;
            need_mr = 1;
        } else if (!inst_mode && pxe_mb_win) {
            const pxe_menu_bar_t* mb_bar = &pxe_mb_win->menu_bar;
            int hit = -1;
            for (int m = 0; m < mb_bar->menu_count && m < PXE_MAX_MENUS; m++) {
                int mx_pos = 0, mw = 0;
                get_pxe_menu_span(mb_bar, m, &mx_pos, &mw);
                if (mx >= mx_pos - 4 && mx < mx_pos + mw - 4) {
                    hit = m;
                    break;
                }
            }
            if (hit != -1) {
                menu_open = (menu_open && menu_index == hit) ? 0 : 1;
                menu_index = hit;
                redraw = 1;
                need_mr = 1;
            } else {
                menu_open = 0;
                redraw = 1;
            }
        } else if (!inst_mode && mx >= 30 && mx < 62) { menu_open = (menu_open && menu_index == 0) ? 0 : 1; menu_index = 0; redraw = 1; need_mr = 1; }
        else if (!inst_mode && mx >= 70 && mx < 102) { menu_open = (menu_open && menu_index == 1) ? 0 : 1; menu_index = 1; redraw = 1; need_mr = 1; }
        else if (!inst_mode && mx >= 110 && mx < 142) { menu_open = (menu_open && menu_index == 2) ? 0 : 1; menu_index = 2; redraw = 1; need_mr = 1; }
        else { menu_open = 0; redraw = 1; }
        return;
    }

    // Mouse motion delivery to dynamic PXE windows
    if ((mx != g_last_pxe_mx || my != g_last_pxe_my) && !wm_is_dragging() && !menu_open) {
        g_last_pxe_mx = mx;
        g_last_pxe_my = my;
        int target_id = (g_pxe_capture_win >= WM_DYN_BASE) ? g_pxe_capture_win : active_win;
        if (target_id >= WM_DYN_BASE && target_id < WM_DYN_BASE + WM_DYN_MAX) {
            wm_dyn_win_t* dw = &g_dyn_wins[target_id - WM_DYN_BASE];
            if (dw->used && !dw->shaded) {
                int ocx = 0, ocy = 0;
                win_client_origin(dw, &ocx, &ocy);
                int cx = mx - ocx;
                int cy = my - ocy;
                if (g_pxe_capture_win == target_id ||
                    (cx >= 0 && cx < dw->client_w && cy >= 0 && cy < dw->client_h)) {
                    pxe_event_t ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.type = PXE_EV_MOUSE_MOVE;
                    ev.win_id = dw->win_id;
                    ev.x = cx;
                    ev.y = cy;
                    ev.buttons = (uint32_t)mb;
                    wm_dyn_push_event(dw, &ev);
                }
            }
        }
    }

    if (mb_release) {
        if (g_pxe_capture_win >= WM_DYN_BASE && g_pxe_capture_win < WM_DYN_BASE + WM_DYN_MAX) {
            wm_dyn_win_t* dw = &g_dyn_wins[g_pxe_capture_win - WM_DYN_BASE];
            if (dw->used) {
                pxe_event_t ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = PXE_EV_MOUSE_UP;
                ev.win_id = dw->win_id;
                int ocx = 0, ocy = 0;
                win_client_origin(dw, &ocx, &ocy);
                ev.x = mx - ocx;
                ev.y = my - ocy;
                ev.buttons = (uint32_t)mb_release;
                wm_dyn_push_event(dw, &ev);
            }
            if (mb == 0) {
                g_pxe_capture_win = -1;
            }
        }
    }

    if (ime_has_composition() && mb_press) {
        char commit[64];
        if (ime_handle_mouse(mx, my, mb_press, commit, sizeof(commit))) {
            if (commit[0] && active_win >= WM_DYN_BASE && active_win < WM_DYN_BASE + WM_DYN_MAX) {
                wm_push_ime_commit(&g_dyn_wins[active_win - WM_DYN_BASE], commit);
            }
            redraw = 1;
            need_mr = 1;
            return;
        }
    }

    // Keyboard input to active window (plus global shortcuts, Alt+Tab & IME)
    if (keyboard_consume_ime_hotkey()) {
        ime_toggle();
        redraw = 1;
        need_mr = 1;
    }
    if (keyboard_consume_taskmgr_hotkey() && !ui_install_mode_requested()) {
        alt_tab_active = 0;
        if (menu_open) {
            menu_open = 0;
            redraw = 1;
            need_mr = 1;
        }
        pxe_launch_builtin_app("taskmgr.pxe", NULL, true);
    }
    {
        int alt_tab_steps = keyboard_consume_alt_tab();
        if (alt_tab_steps != 0 && !ui_install_mode_requested()) {
            if (!alt_tab_active) {
                alt_tab_rebuild_list();
                alt_tab_sel = 0;
            }
            if (alt_tab_count > 0) {
                alt_tab_active = 1;
                int delta = alt_tab_steps % alt_tab_count;
                alt_tab_sel = (alt_tab_sel + delta + alt_tab_count) % alt_tab_count;
                if (menu_open) {
                    menu_open = 0;
                    menu_index = -1;
                }
                if (desktop_menu_mode) {
                    desktop_menu_mode = 0;
                }
                redraw = 1;
                need_mr = 1;
            }
        }
        if (alt_tab_active) {
            if (alt_tab_count <= 0) {
                alt_tab_active = 0;
                redraw = 1;
                need_mr = 1;
            } else if (!keyboard_get_alt()) {
                alt_tab_commit(alt_tab_sel);
            } else if (mb_press) {
                int dx = 0, dy = 0, dw = 0, dh = 0, vis = 0, first = 0;
                alt_tab_popup_geom(&dx, &dy, &dw, &dh, &vis, &first);
                int row_h = g_theme.glass ? 26 : 20;
                int list_y = dy + (g_theme.glass ? 34 : 24);
                int pad_x = g_theme.glass ? 10 : 6;
                if (mx >= dx + pad_x && mx < dx + dw - pad_x &&
                    my >= list_y && my < list_y + vis * row_h) {
                    int row = (my - list_y) / row_h;
                    if (first + row < alt_tab_count) {
                        alt_tab_commit(first + row);
                        return;
                    }
                } else {
                    alt_tab_active = 0;
                    redraw = 1;
                    need_mr = 1;
                }
            }
        }
    }
    int key = keyboard_get_key();
    while (key != 0) {
        if (alt_tab_active) {
            if (key == 27) {
                alt_tab_active = 0;
                alt_tab_count = 0;
                alt_tab_sel = 0;
                redraw = 1;
                need_mr = 1;
            } else if (key == INPUT_CODE_ENTER) {
                alt_tab_commit(alt_tab_sel);
            } else if ((key == INPUT_CODE_DOWN || key == INPUT_CODE_RIGHT) && alt_tab_count > 0) {
                alt_tab_sel = (alt_tab_sel + 1) % alt_tab_count;
                redraw = 1;
                need_mr = 1;
            } else if ((key == INPUT_CODE_UP || key == INPUT_CODE_LEFT) && alt_tab_count > 0) {
                alt_tab_sel = (alt_tab_sel + alt_tab_count - 1) % alt_tab_count;
                redraw = 1;
                need_mr = 1;
            }
            key = keyboard_get_key();
            continue;
        }
        if (key == 27 && keyboard_get_ctrl() && keyboard_get_shift() &&
            !ui_install_mode_requested()) {
            power_confirm = 0;
            crash_dialog_active = 0;
            r0_confirm_active = 0;
            uninit_dialog_active = 0;
            menu_open = 0;
            desktop_menu_mode = 0;
            desktop_rename_active = 0;
            alt_tab_active = 0;
            redraw = 1;
            need_mr = 1;
            pxe_launch_builtin_app("taskmgr.pxe", NULL, true);
            key = keyboard_get_key();
            continue;
        }
        if (desktop_rename_active) {
            if (key == 27) {
                desktop_rename_active = 0;
                desktop_rename_idx = -1;
                redraw = 1;
                need_mr = 1;
            } else if (key == INPUT_CODE_ENTER || key == '\n' || key == '\r') {
                desktop_commit_rename();
            } else if (key == '\b' || key == 127) {
                while (desktop_rename_len > 0) {
                    uint8_t ch = (uint8_t)desktop_rename_buf[desktop_rename_len - 1];
                    desktop_rename_len--;
                    desktop_rename_buf[desktop_rename_len] = '\0';
                    if ((ch & 0xC0) != 0x80) break;
                }
                redraw = 1;
                need_mr = 1;
            } else {
                int mods = keyboard_get_ctrl() ? PXE_MOD_CTRL : 0;
                char ime_commit[80];
                if (ime_process_key(key, mods, ime_commit, sizeof(ime_commit))) {
                    size_t ilen = strlen(ime_commit);
                    if (ilen > 0 && desktop_rename_len + (int)ilen < (int)sizeof(desktop_rename_buf) - 1) {
                        memcpy(desktop_rename_buf + desktop_rename_len, ime_commit, ilen);
                        desktop_rename_len += (int)ilen;
                        desktop_rename_buf[desktop_rename_len] = '\0';
                    }
                    redraw = 1;
                    need_mr = 1;
                } else if (key >= 32 && key < 127 &&
                           desktop_rename_len < (int)sizeof(desktop_rename_buf) - 2) {
                    desktop_rename_buf[desktop_rename_len++] = (char)key;
                    desktop_rename_buf[desktop_rename_len] = '\0';
                    redraw = 1;
                    need_mr = 1;
                }
            }
            key = keyboard_get_key();
            continue;
        }
        if ((desktop_focused || active_win < 0) &&
            desktop_shell_is_active() && !ui_install_mode_requested()) {
            int mods = keyboard_get_ctrl() ? PXE_MOD_CTRL : 0;
            bool handled_desk = false;
            if (key == INPUT_CODE_F5) {
                if (vfs_poll_media()) wm_notify_media_changed();
                desktop_refresh();
                show_opened(WM_TR("已刷新桌面", "Desktop Refreshed"));
                handled_desk = true;
            } else if (key == INPUT_CODE_F2 && last_click_icon >= 0) {
                desktop_begin_rename(last_click_icon);
                handled_desk = true;
            } else if (key == INPUT_CODE_DELETE && last_click_icon >= 0) {
                char error[96] = { 0 };
                int rc = desktop_delete_item(last_click_icon, error, sizeof(error));
                if (rc != VFS_OK) {
                    wm_notify_banner(error[0] ? error : WM_TR("无法删除桌面项目", "Unable to delete desktop item"));
                } else {
                    last_click_icon = -1;
                    last_click_icon_prev = -1;
                    show_opened(WM_TR("已删除项目", "Item Deleted"));
                }
                handled_desk = true;
            } else if ((key == INPUT_CODE_ENTER || key == '\n' || key == '\r') &&
                       last_click_icon >= 0) {
                open_icon_app(last_click_icon);
                handled_desk = true;
            } else if ((mods & PXE_MOD_CTRL) &&
                       (key == 'c' || key == 'C' || key == 3) &&
                       last_click_icon >= 0) {
                if (desktop_clipboard_copy_cut(last_click_icon, false) == 0) {
                    show_opened(WM_TR("已复制项目", "Copied"));
                }
                handled_desk = true;
            } else if ((mods & PXE_MOD_CTRL) &&
                       (key == 'x' || key == 'X' || key == 24) &&
                       last_click_icon >= 0) {
                if (desktop_clipboard_copy_cut(last_click_icon, true) == 0) {
                    show_opened(WM_TR("已剪切项目", "Cut"));
                } else {
                    wm_notify_banner(WM_TR("受保护项目或实时模式不可剪切", "Protected item or read-only Live mode"));
                }
                handled_desk = true;
            } else if ((mods & PXE_MOD_CTRL) &&
                       (key == 'v' || key == 'V' || key == 22)) {
                char error[96] = { 0 };
                int rc = desktop_clipboard_paste(error, sizeof(error));
                if (rc == VFS_OK) {
                    show_opened(WM_TR("已粘贴到桌面", "Pasted to Desktop"));
                } else if (rc != VFS_ERR_NOT_FOUND && rc != VFS_ERR_UNSUPPORTED) {
                    wm_notify_banner(error[0] ? error : WM_TR("粘贴失败", "Paste failed"));
                }
                handled_desk = true;
            } else if ((key == INPUT_CODE_DOWN || key == INPUT_CODE_RIGHT ||
                        key == INPUT_CODE_UP || key == INPUT_CODE_LEFT) &&
                       desktop_count() > 0) {
                int cnt = desktop_count();
                int step = (key == INPUT_CODE_DOWN || key == INPUT_CODE_RIGHT) ? 1 : -1;
                if (last_click_icon < 0) last_click_icon = 0;
                else last_click_icon = (last_click_icon + step + cnt) % cnt;
                last_click_icon_prev = last_click_icon;
                handled_desk = true;
            }
            if (handled_desk) {
                redraw = 1;
                need_mr = 1;
                key = keyboard_get_key();
                continue;
            }
        }
        if (active_win >= WM_DYN_BASE && active_win < WM_DYN_BASE + WM_DYN_MAX) {
            wm_dyn_win_t* s_dw = &g_dyn_wins[active_win - WM_DYN_BASE];
            if (s_dw->used) {
                if (key == INPUT_CODE_F11 && win_can_fullscreen(s_dw)) {
                    wm_toggle_fullscreen_dyn(s_dw);
                    key = keyboard_get_key();
                    continue;
                }
                if (key == INPUT_CODE_F10 && keyboard_get_alt() && win_can_maximize(s_dw)) {
                    wm_toggle_maximize_dyn(s_dw);
                    key = keyboard_get_key();
                    continue;
                }
            }
        }
        if (active_win >= WM_DYN_BASE && active_win < WM_DYN_BASE + WM_DYN_MAX) {
            wm_dyn_win_t* dw = &g_dyn_wins[active_win - WM_DYN_BASE];
            if (dw->used && !dw->shaded) {
                int pxe_key = wm_translate_input_key(key);
                int mods = (keyboard_get_ctrl() ? PXE_MOD_CTRL : 0) |
                           (keyboard_get_shift() ? PXE_MOD_SHIFT : 0) |
                           (keyboard_get_alt() ? PXE_MOD_ALT : 0);
                char ime_commit[80];
                if (ime_process_key(key, mods, ime_commit, sizeof(ime_commit))) {
                    if (ime_commit[0]) wm_push_ime_commit(dw, ime_commit);
                    redraw = 1;
                    need_mr = 1;
                    key = keyboard_get_key();
                    continue;
                }
                pxe_event_t ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = PXE_EV_KEY_DOWN;
                ev.win_id = dw->win_id;
                ev.key = pxe_key;
                ev.modifiers = (uint32_t)mods;
                wm_dyn_push_event(dw, &ev);
            }
        }
        key = keyboard_get_key();
    }

    if (desktop_poll()) {
        redraw = 1;
        need_mr = 1;
    }

    if (desktop_rename_active) {
        int dw = 300, dh = 112;
        int dx = (screen_w - dw) / 2;
        int dy = (screen_h - dh) / 2;
        int oby = dy + 74;
        int cbx = dx + 46, obx = dx + 164;
        if (mb_press & INPUT_MOUSE_LEFT) {
            desktop_rename_cancel_pressed = (mx >= cbx && mx < cbx + 90 && my >= oby && my < oby + 22);
            desktop_rename_ok_pressed = (mx >= obx && mx < obx + 90 && my >= oby && my < oby + 22);
            redraw = 1;
            need_mr = 1;
        } else if (mb_release & INPUT_MOUSE_LEFT) {
            int was_cancel = desktop_rename_cancel_pressed;
            int was_ok = desktop_rename_ok_pressed;
            desktop_rename_cancel_pressed = 0;
            desktop_rename_ok_pressed = 0;
            if (was_cancel && mx >= cbx && mx < cbx + 90 && my >= oby && my < oby + 22) {
                desktop_rename_active = 0;
                desktop_rename_idx = -1;
            } else if (was_ok && mx >= obx && mx < obx + 90 && my >= oby && my < oby + 22) {
                desktop_commit_rename();
            }
            redraw = 1;
            need_mr = 1;
        }
        return;
    }

    if (desktop_menu_mode && mb_press) {
        int width = desktop_menu_mode == 1 ? 170 : 176;
        int rows = 7;
        if (mx >= desktop_menu_x && mx < desktop_menu_x + width &&
            my >= desktop_menu_y &&
            my < desktop_menu_y + rows * 18 + 4) {
            int item = (my - desktop_menu_y - 4) / 18;
            if (desktop_menu_mode == 1) {
                desktop_item_t* selected = desktop_get(desktop_menu_item);
                if (item == 0) {
                    open_icon_app(desktop_menu_item);
                } else if (item == 1) {
                    const char* cdir = desktop_get_dir_path();
                    if (selected && (selected->kind == DESKTOP_ITEM_FOLDER ||
                                     selected->target_kind == DESKTOP_TARGET_FOLDER)) {
                        cdir = (selected->kind == DESKTOP_ITEM_FOLDER)
                                   ? selected->path
                                   : selected->target;
                    }
                    desktop_open_cmd_dir(cdir);
                } else if (item == 2) {
                    if (desktop_clipboard_copy_cut(desktop_menu_item, true) == 0) {
                        show_opened(WM_TR("已剪切项目", "Cut"));
                    } else {
                        wm_notify_banner(WM_TR("受保护项目或实时模式不可剪切", "Protected item or read-only Live mode"));
                    }
                } else if (item == 3) {
                    if (desktop_clipboard_copy_cut(desktop_menu_item, false) == 0) {
                        show_opened(WM_TR("已复制项目", "Copied"));
                    }
                } else if (item == 4) {
                    desktop_begin_rename(desktop_menu_item);
                } else if (item == 5) {
                    char error[96] = { 0 };
                    int result = desktop_delete_item(desktop_menu_item,
                                                     error, sizeof(error));
                    if (result != VFS_OK) {
                        wm_notify_banner(error[0] ? error :
                                         WM_TR("无法删除桌面项目", "Unable to delete desktop item"));
                    } else {
                        show_opened(WM_TR("已删除项目", "Item Deleted"));
                    }
                } else if (item == 6) {
                    if (selected) {
                        char prop[320];
                        size_t pos = 0;
                        const char* s1 = selected->display_name;
                        const char* sep = " | ";
                        const char* s2 = selected->target[0] ? selected->target : selected->path;
                        while (*s1 && pos + 1 < sizeof(prop)) prop[pos++] = *s1++;
                        while (*sep && pos + 1 < sizeof(prop)) prop[pos++] = *sep++;
                        while (*s2 && pos + 1 < sizeof(prop)) prop[pos++] = *s2++;
                        prop[pos] = '\0';
                        wm_notify_banner(prop);
                    }
                }
            } else {
                if (item == 0) {
                    char error[96] = { 0 };
                    int rc = desktop_clipboard_paste(error, sizeof(error));
                    if (rc == VFS_OK) {
                        show_opened(WM_TR("已粘贴到桌面", "Pasted to Desktop"));
                    } else {
                        wm_notify_banner(error[0] ? error : WM_TR("粘贴失败", "Paste failed"));
                    }
                } else if (item == 1) {
                    char error[96] = { 0 };
                    if (desktop_create_folder(error, sizeof(error)) != VFS_OK) {
                        wm_notify_banner(error[0] ? error :
                                         WM_TR("无法创建桌面文件夹", "Unable to create desktop folder"));
                    } else {
                        show_opened(WM_TR("已创建文件夹", "Folder Created"));
                    }
                } else if (item == 2) {
                    char error[96] = { 0 };
                    if (desktop_create_text_file(error, sizeof(error)) != VFS_OK) {
                        wm_notify_banner(error[0] ? error :
                                         WM_TR("无法创建文本文档", "Unable to create text file"));
                    } else {
                        show_opened(WM_TR("已新建文本文档", "Text File Created"));
                    }
                } else if (item == 3) {
                    desktop_open_cmd_dir(desktop_get_dir_path());
                } else if (item == 4) {
                    desktop_focused = 0;
                    pxe_launch_builtin_app("files.pxe", desktop_get_dir_path(), false);
                } else if (item == 5) {
                    if (desktop_is_mutable()) {
                        desktop_rearrange();
                        show_opened(WM_TR("已重新排列桌面", "Desktop Rearranged"));
                    } else {
                        wm_notify_banner(WM_TR("实时模式桌面为只读", "Live Desktop is read-only"));
                    }
                } else if (item == 6) {
                    if (vfs_poll_media()) wm_notify_media_changed();
                    desktop_refresh();
                    show_opened(WM_TR("已刷新桌面", "Desktop Refreshed"));
                }
            }
        }
        desktop_menu_mode = 0;
        desktop_menu_item = -1;
        redraw = 1;
        need_mr = 1;
        return;
    }

    // Handle active desktop icon drag (fast outline box)
    if (icon_dragging != -1) {
        if (mb & 1) {
            int nix = mx - icon_drag_ox;
            int niy = my - icon_drag_oy;
            if (nix < 0) nix = 0;
            if (nix + 36 > screen_w) nix = screen_w - 36;
            if (niy < g_theme.menubar_h) niy = g_theme.menubar_h;
            if (niy + 70 > screen_h) niy = screen_h - 70;
            icon_drag_bx = nix;
            icon_drag_by = niy;
            icon_drag_active = 1;
        } else {
            if (icon_drag_active) {
                (void)desktop_set_position(icon_dragging, icon_drag_bx,
                                           icon_drag_by);
            }
            icon_dragging = -1;
            icon_drag_active = 0;
            redraw = 1;
            need_mr = 1;
        }
        return;
    }

    // Handle pending desktop icon press (transition to drag or release to select)
    if (icon_pressed != -1) {
        desktop_item_t* pressed_item = desktop_get(icon_pressed);
        if (!pressed_item) {
            icon_pressed = -1;
            need_mr = 1;
            return;
        }
        if (mb & 1) {
            int dx = mx - (pressed_item->x + icon_press_ox);
            int dy = my - (pressed_item->y + icon_press_oy);
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            if (dx > 6 || dy > 6) {
                if (!desktop_is_mutable()) {
                    icon_pressed = -1;
                    icon_press_moved = 1;
                    redraw = 1;
                    need_mr = 1;
                    return;
                }
                icon_dragging = icon_pressed;
                icon_drag_ox = icon_press_ox;
                icon_drag_oy = icon_press_oy;
                icon_drag_bx = pressed_item->x;
                icon_drag_by = pressed_item->y;
                icon_drag_active = 1;
                icon_pressed = -1;
                icon_press_moved = 1;
                return;
            }
        } else {
            if (!icon_press_moved && in_icon(mx, my, icon_pressed)) {
                if (last_click_icon_prev == icon_pressed &&
                    (wm_get_input_event_tick() - last_click_time_prev) <
                    WM_DOUBLE_CLICK_TICKS) {
                    open_icon_app(icon_pressed);
                    return;
                } else {
                    last_click_icon_prev = icon_pressed;
                    last_click_time_prev = wm_get_input_event_tick();
                    redraw = 1;
                }
            }
            icon_pressed = -1;
            need_mr = 1;
        }
    }

    // Handle active window resize (live preview or fast outline box)
    if (resizing) {
        wm_dyn_win_t* rdw = NULL;
        if (rs_win_id >= WM_DYN_BASE && rs_win_id < WM_DYN_BASE + WM_DYN_MAX) {
            wm_dyn_win_t* cand = &g_dyn_wins[rs_win_id - WM_DYN_BASE];
            if (cand->used) rdw = cand;
        }
        if (mb & 1) {
            int nw = 0, nh = 0, rx = 0, ry = 0;
            if (rdw) {
                wm_dyn_win_t* dw = rdw;
                rx = dw->x;
                ry = dw->y;
                nw = mx - rx;
                nh = my - ry;
                int min_frame_w = dw->min_w + 2 * g_theme.border_w;
                int min_frame_h = dw->min_h + g_theme.titlebar_h + g_theme.border_w;
                if (nw < min_frame_w) nw = min_frame_w;
                if (nh < min_frame_h) nh = min_frame_h;
                if (nw > dw->alloc_stride + 2 * g_theme.border_w) nw = dw->alloc_stride + 2 * g_theme.border_w;
                if (nh > dw->alloc_h + g_theme.titlebar_h + g_theme.border_w) nh = dw->alloc_h + g_theme.titlebar_h + g_theme.border_w;
            }

            if (rx + nw > screen_w) nw = screen_w - rx;
            if (ry + nh > screen_h) nh = screen_h - ry;

            rs_bx = rx; rs_by = ry; rs_bw = nw; rs_bh = nh;
            if (settings_get_resize_full_window() && rdw) {
                /* Live resize preview (same switch idea as drag-full-window):
                 * apply the client size immediately instead of drawing a
                 * rubber band.  Repeated sizes are no-ops. */
                int ncw = nw - 2 * g_theme.border_w;
                int nch = nh - g_theme.titlebar_h - g_theme.border_w;
                if (ncw < rdw->min_w) ncw = rdw->min_w;
                if (nch < rdw->min_h) nch = rdw->min_h;
                if (ncw > rdw->alloc_stride) ncw = rdw->alloc_stride;
                if (nch > rdw->alloc_h) nch = rdw->alloc_h;
                rs_active = 0;
                if (ncw != rdw->client_w || nch != rdw->client_h) {
                    rdw->client_w = ncw;
                    rdw->client_h = nch;
                    if (rdw->win_state != PXE_WIN_STATE_NORMAL)
                        rdw->win_state = PXE_WIN_STATE_NORMAL;
                    wm_dyn_push_simple(rdw, PXE_EV_RESIZE);
                    wm_dyn_push_simple(rdw, PXE_EV_REDRAW);
                    wm_bump_geom_generation();
                    redraw = 1;
                    need_mr = 1;
                }
            } else {
                rs_active = 1;
            }
        } else {
            if (rs_active) {
                if (rs_win_id >= WM_DYN_BASE && rs_win_id < WM_DYN_BASE + WM_DYN_MAX) {
                    wm_dyn_win_t* dw = &g_dyn_wins[rs_win_id - WM_DYN_BASE];
                    if (dw->used) {
                        int ncw = rs_bw - 2 * g_theme.border_w;
                        int nch = rs_bh - g_theme.titlebar_h - g_theme.border_w;
                        if (ncw < dw->min_w) ncw = dw->min_w;
                        if (nch < dw->min_h) nch = dw->min_h;
                        if (ncw > dw->alloc_stride) ncw = dw->alloc_stride;
                        if (nch > dw->alloc_h) nch = dw->alloc_h;
                        if (ncw != dw->client_w || nch != dw->client_h) {
                            dw->client_w = ncw;
                            dw->client_h = nch;
                            if (dw->win_state != PXE_WIN_STATE_NORMAL) {
                                dw->win_state = PXE_WIN_STATE_NORMAL;
                            }
                            wm_dyn_push_simple(dw, PXE_EV_RESIZE);
                            wm_dyn_push_simple(dw, PXE_EV_REDRAW);
                        }
                    }
                }
            }
            resizing = 0;
            rs_active = 0;
            rs_win_id = -1;
            dgw = 0;
            wm_bump_geom_generation();
            redraw = 1;
            need_mr = 1;
        }
        return;
    }

    // Handle active window title-bar drag (live window move or fast outline box)
    if (dragging) {
        if (mb & 1) {
            int nwx = mx - dgo;
            int nwy = my - dgoy;
            int nww = 100, nwh = win_shaded_h();
            int win_id = dgw - 1;
            wm_dyn_win_t* dw = NULL;
            if (win_id >= WM_DYN_BASE && win_id < WM_DYN_BASE + WM_DYN_MAX) {
                dw = &g_dyn_wins[win_id - WM_DYN_BASE];
                if (dw->used) {
                    nww = win_frame_w(dw->client_w);
                    nwh = dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h);
                } else {
                    dw = NULL;
                }
            }
            if (nwx + nww > screen_w) nwx = screen_w - nww;
            if (nwy + nwh > screen_h) nwy = screen_h - nwh;
            if (nwx < 0) nwx = 0;
            if (nwy < g_theme.menubar_h) nwy = g_theme.menubar_h;

            if (settings_get_drag_full_window() && dw) {
                drag_active = 0;
                if (dw->x != nwx || dw->y != nwy) {
                    dw->x = nwx;
                    dw->y = nwy;
                    if (dw->win_state != PXE_WIN_STATE_NORMAL) {
                        dw->win_state = PXE_WIN_STATE_NORMAL;
                    }
                    wm_bump_geom_generation();
                    redraw = 1;
                    need_mr = 1;
                }
            } else {
                drag_bx = nwx;
                drag_by = nwy;
                drag_bw = nww;
                drag_bh = nwh;
                drag_active = 1;
            }
        } else {
            if (drag_active) {
                int win_id = dgw - 1;
                if (win_id >= WM_DYN_BASE && win_id < WM_DYN_BASE + WM_DYN_MAX) {
                    wm_dyn_win_t* dw = &g_dyn_wins[win_id - WM_DYN_BASE];
                    if (dw->used) {
                        dw->x = drag_bx;
                        dw->y = drag_by;
                        if (dw->win_state != PXE_WIN_STATE_NORMAL) {
                            dw->win_state = PXE_WIN_STATE_NORMAL;
                        }
                    }
                }
            }
            dragging = 0;
            drag_active = 0;
            dgw = 0;
            wm_bump_geom_generation();
            redraw = 1;
            need_mr = 1;
        }
        return;
    }

    // Handle pending Close / Minimize button releases
    if (mb_release && clp) {
        if (in_cl(mx, my, clcx, clcy)) {
            int win_id = clw - 1;
            if (win_id >= WM_DYN_BASE && win_id < WM_DYN_BASE + WM_DYN_MAX) {
                wm_dyn_win_t* dw = &g_dyn_wins[win_id - WM_DYN_BASE];
                if (dw->used) {
                    wm_dyn_push_simple(dw, PXE_EV_CLOSE);
                }
            }
        }
        clp = 0;
        clw = 0;
        redraw = 1;
        need_mr = 1;
        return;
    }
    if (mb_release && mip) {
        int win_id = miw - 1;
        if (win_id >= WM_DYN_BASE && win_id < WM_DYN_BASE + WM_DYN_MAX) {
            wm_dyn_win_t* dw = &g_dyn_wins[win_id - WM_DYN_BASE];
            int mcx = win_btn_min_x(dw->x, win_frame_w(dw->client_w));
            int mcy = win_btn_hit_y(dw->y);
            if (dw->used && in_mi(mx, my, mcx, mcy)) {
                dw->shaded = !dw->shaded;
                wm_bump_geom_generation();
            }
        }
        mip = 0;
        miw = 0;
        redraw = 1;
        need_mr = 1;
        return;
    }

    if (mb_release && mxp) {
        int win_id = mxw - 1;
        if (win_id >= WM_DYN_BASE && win_id < WM_DYN_BASE + WM_DYN_MAX) {
            wm_dyn_win_t* dw = &g_dyn_wins[win_id - WM_DYN_BASE];
            int mxx = win_btn_max_x(dw->x, win_frame_w(dw->client_w));
            int mxy = win_btn_hit_y(dw->y);
            if (dw->used && (dw->flags & PXE_WIN_RESIZABLE) && in_mx(mx, my, mxx, mxy)) {
                wm_toggle_maximize_dyn(dw);
            }
        }
        mxp = 0;
        mxw = 0;
        redraw = 1;
        need_mr = 1;
        return;
    }

    // Handle new mouse button press: check topmost window first, then desktop icons
    if (mb_press && !clp && !mip && !mxp) {
        int top_id = -1;
        int win_x = 0, win_y = 0, win_w = 0, win_h = 0, win_min = 0;
        for (int i = WM_Z_COUNT - 1; i >= 0; i--) {
            int id = z_order[i];
            int rx, ry, rw, rh, vis, min;
            get_win_geom(id, &rx, &ry, &rw, &rh, &vis, &min);
            if (vis && mx >= rx && mx < rx + rw && my >= ry && my < ry + rh) {
                top_id = id;
                win_x = rx; win_y = ry; win_w = rw; win_h = rh; win_min = min;
                break;
            }
        }

        if (top_id != -1) {
            bring_to_top(top_id);
            if (last_click_icon != -1 || last_click_icon_prev != -1) {
                last_click_icon = -1;
                last_click_icon_prev = -1;
            }
            redraw = 1;
            need_mr = 1;

            bool no_close = false;
            bool no_drag = false;
            bool top_fs = false;
            wm_dyn_win_t* top_dw = NULL;
            if (top_id >= WM_DYN_BASE && top_id < WM_DYN_BASE + WM_DYN_MAX) {
                top_dw = &g_dyn_wins[top_id - WM_DYN_BASE];
                uint32_t wflags = top_dw->flags;
                no_close = (wflags & PXE_WIN_NO_CLOSE) != 0;
                top_fs = win_is_fullscreen(top_dw) != 0;
                if (top_fs || top_dw->shaded) no_drag = true;
                if (win_is_maximized(top_dw)) no_drag = true;
                if (ui_install_mode_requested() && no_close) {
                    no_drag = true;
                }
            }

            // 1. Check Close, Maximize (resizable only) & Minimize buttons on title bar
            if (!no_close && !top_fs) {
                int cx = win_btn_close_x(win_x);
                int cy = win_btn_hit_y(win_y);
                if (in_cl(mx, my, cx, cy)) {
                    clp = 1; clw = top_id + 1; clcx = cx; clcy = cy;
                    if (g_theme.glass) { redraw = 1; }
                    else cl_btn(v, cx, win_btn_draw_y(win_y), 1);
                    need_mr = 1;
                    return;
                }
                if (top_dw && win_can_maximize(top_dw)) {
                    int mxx = win_btn_max_x(win_x, win_w);
                    int mxy = win_btn_hit_y(win_y);
                    if (in_mx(mx, my, mxx, mxy)) {
                        mxp = 1; mxw = top_id + 1;
                        if (g_theme.glass) { redraw = 1; }
                        else mx_btn(v, mxx, win_btn_draw_y(win_y), 1);
                        need_mr = 1;
                        return;
                    }
                }
                int mcx = win_btn_min_x(win_x, win_w);
                int mcy = win_btn_hit_y(win_y);
                if (in_mi(mx, my, mcx, mcy)) {
                    mip = 1; miw = top_id + 1;
                    if (g_theme.glass) { redraw = 1; }
                    else mi_btn(v, mcx, win_btn_draw_y(win_y), 1);
                    need_mr = 1;
                    return;
                }
            }

            // 2. Check Title Bar for Window Dragging (full titlebar_h height)
            int title_bottom = win_y + g_theme.titlebar_h;
            if (!top_fs && top_dw && my >= win_y && my < title_bottom) {
                int tick = wm_get_input_event_tick();
                if (g_last_title_click_win == top_id &&
                    tick - g_last_title_click_tick < WM_DOUBLE_CLICK_TICKS) {
                    g_last_title_click_win = -1;
                    wm_toggle_maximize_dyn(top_dw);
                    return;
                }
                g_last_title_click_win = top_id;
                g_last_title_click_tick = tick;
            }
            if (!no_drag && !top_fs && my >= win_y && my < title_bottom) {
                dragging = 1;
                drag_active = 0;
                dgw = top_id + 1;
                dgo = mx - win_x;
                dgoy = my - win_y;
                drag_bx = win_x;
                drag_by = win_y;
                drag_bw = win_w;
                drag_bh = win_h;
                return;
            }

            // 3. If window is not minimized, check Resize Corner or Content Click
            if (!win_min) {
                int real_h = win_h;
                bool can_resize = false;
                if (top_id >= WM_DYN_BASE && top_id < WM_DYN_BASE + WM_DYN_MAX) {
                    can_resize = (g_dyn_wins[top_id - WM_DYN_BASE].flags & PXE_WIN_RESIZABLE) != 0 &&
                                 g_dyn_wins[top_id - WM_DYN_BASE].win_state == PXE_WIN_STATE_NORMAL;
                }
                if (can_resize && rs_dir(mx, my, win_x, win_y, win_w, real_h)) {
                    resizing = 1;
                    rs_active = 0;
                    rs_win_id = top_id;
                    rs_bx = win_x;
                    rs_by = win_y;
                    rs_bw = win_w;
                    rs_bh = real_h;
                    dgw = 0;
                    return;
                }

                if (top_id >= WM_DYN_BASE && top_id < WM_DYN_BASE + WM_DYN_MAX) {
                    desktop_focused = 0;
                    wm_dyn_win_t* dw = &g_dyn_wins[top_id - WM_DYN_BASE];
                    if (dw->used) {
                        g_pxe_capture_win = top_id;
                        pxe_event_t ev;
                        memset(&ev, 0, sizeof(ev));
                        ev.type = PXE_EV_MOUSE_DOWN;
                        ev.win_id = dw->win_id;
                        int ocx = 0, ocy = 0;
                        win_client_origin(dw, &ocx, &ocy);
                        ev.x = mx - ocx;
                        ev.y = my - ocy;
                        ev.buttons = (uint32_t)(mb ? mb : mb_press);
                        wm_dyn_push_event(dw, &ev);
                    }
                }
            }
            return;
        }

        // Clicked on desktop background (not inside any window)
        if (!ui_install_mode_requested() && desktop_shell_is_active()) {
            desktop_focused = 1;
            int total_icons = desktop_count();
            int clicked_icon = -1;
            for (int i = total_icons - 1; i >= 0; i--) {
                if (in_icon(mx, my, i)) {
                    clicked_icon = i;
                    break;
                }
            }
            if (mb_press & INPUT_MOUSE_RIGHT) {
                desktop_menu_mode = clicked_icon != -1 ? 1 : 2;
                desktop_menu_item = clicked_icon;
                if (clicked_icon != -1) {
                    last_click_icon = clicked_icon;
                }
                desktop_menu_x = mx;
                desktop_menu_y = my;
                int menu_w = desktop_menu_mode == 1 ? 170 : 176;
                int menu_rows = 7;
                if (desktop_menu_x + menu_w > screen_w) {
                    desktop_menu_x = screen_w - menu_w;
                }
                if (desktop_menu_y + menu_rows * 18 + 4 > screen_h) {
                    desktop_menu_y = screen_h - (menu_rows * 18 + 4);
                }
                if (desktop_menu_x < 4) desktop_menu_x = 4;
                if (desktop_menu_y < 22) desktop_menu_y = 22;
                redraw = 1;
                need_mr = 1;
                return;
            }
            if (clicked_icon != -1) {
                desktop_item_t* clicked_item = desktop_get(clicked_icon);
                if (!clicked_item) return;
                if (last_click_icon_prev == clicked_icon &&
                    (wm_get_input_event_tick() - last_click_time_prev) <
                    WM_DOUBLE_CLICK_TICKS) {
                    open_icon_app(clicked_icon);
                    return;
                }
                icon_pressed = clicked_icon;
                icon_press_ox = mx - clicked_item->x;
                icon_press_oy = my - clicked_item->y;
                icon_press_moved = 0;
                last_click_icon = clicked_icon;
                redraw = 1;
                need_mr = 1;
                return;
            }
        }

        if (last_click_icon != -1 || last_click_icon_prev != -1) {
            last_click_icon = -1;
            last_click_icon_prev = -1;
            redraw = 1;
            need_mr = 1;
        }
    }

    if(redraw) need_mr=1;
}

/* =========================================================================
 * Public PXE Dynamic Compositor & Notification API
 * ========================================================================= */

static void wm_pxe_destroy_slot(int slot) {
    if (slot < 0 || slot >= WM_DYN_MAX) return;
    uint64_t flags = wm_irq_save();
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (!dw->used) {
        wm_irq_restore(flags);
        return;
    }

    int win_id = dw->win_id;
    uint32_t owner_pid = dw->owner_pid;
    phys_addr_t cphys = dw->canvas_phys;
    size_t cpages = dw->canvas_pages;
    uint64_t uvirt = dw->canvas_uvirt;

    wm_bump_geom_generation();
    memset(dw, 0, sizeof(*dw));
    if (g_pxe_capture_win == win_id) g_pxe_capture_win = -1;
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    wm_irq_restore(flags);

    process_t* owner = process_find_by_pid(owner_pid);
    if (owner) {
        if (uvirt && owner->pml4 && owner->pml4 != vmm_get_kernel_pml4()) {
            for (size_t pg = 0; pg < cpages; pg++) {
                vmm_unmap_page(owner->pml4, uvirt + pg * PAGE_SIZE);
            }
        }
        if (owner->mem_pages_used >= cpages) {
            owner->mem_pages_used -= cpages;
        } else {
            owner->mem_pages_used = 0;
        }
    }

    if (cphys && cpages > 0) {
        pmm_free_pages(cphys, cpages);
    }

    scheduler_wake_win_waiters(win_id);
    g_pxe_present_dirty = 1;
}

int wm_pxe_win_create(struct process* proc, const pxe_win_desc_t* desc, pxe_win_surface_t* out_surf) {
    if (!proc || !desc || !out_surf) return -1;

    uint32_t win_flags = desc->flags;
    if (proc->pxe_flags & PXE_FLAG_NO_CLOSE) {
        win_flags |= PXE_WIN_NO_CLOSE;
    }
    bool install_locked = ui_install_mode_requested() &&
                          ((win_flags & PXE_WIN_NO_CLOSE) != 0);
    if (install_locked) {
        win_flags |= PXE_WIN_NO_CLOSE;
        win_flags &= ~PXE_WIN_RESIZABLE;
    }

    uint32_t format = PXE_CANVAS_PAL8;
    if (desc->format == PXE_CANVAS_RGB32) format = PXE_CANVAS_RGB32;
    else if (desc->format == PXE_CANVAS_RGB565) format = PXE_CANVAS_RGB565;
    int max_cw = (screen_w > 64) ? (screen_w - 2 * g_theme.border_w) : 638;
    int max_ch = (screen_h > 64)
                     ? (screen_h - g_theme.menubar_h - g_theme.titlebar_h - g_theme.border_w)
                     : 440;
    int cw = install_locked ? max_cw : desc->w;
    int ch = install_locked ? max_ch : desc->h;
    if (cw < 64) cw = 64;
    if (cw > max_cw) cw = max_cw;
    if (ch < 32) ch = 32;
    if (ch > max_ch) ch = max_ch;

    int min_w = (desc->min_w > 64) ? desc->min_w : 64;
    int min_h = (desc->min_h > 32) ? desc->min_h : 32;
    if (min_w > cw) min_w = cw;
    if (min_h > ch) min_h = ch;

    int res_w = (screen_w > cw) ? screen_w : cw;
    int res_h = (screen_h > ch) ? screen_h : ch;
    if (res_w < 1280) res_w = 1280;
    if (res_h < 1024) res_h = 1024;

    int alloc_stride = (win_flags & PXE_WIN_RESIZABLE) ? res_w : cw;
    int alloc_h      = (win_flags & PXE_WIN_RESIZABLE) ? res_h : ch;
    int bpp_bytes    = (format == PXE_CANVAS_RGB32) ? 4 :
                       (format == PXE_CANVAS_RGB565 ? 2 : 1);
    uint32_t req_bufs = (win_flags & PXE_WIN_TRIPLE_BUF) ? 3U : 1U;
    uint64_t slot_raw = (uint64_t)(unsigned int)alloc_stride *
                        (uint64_t)(unsigned int)alloc_h *
                        (uint64_t)(unsigned int)bpp_bytes;
    uint64_t slot_aligned = (slot_raw + PAGE_SIZE - 1ULL) & ~(uint64_t)(PAGE_SIZE - 1ULL);
    if (slot_aligned * req_bufs > NEKO_SHM_STRIDE) {
        /* Fallback clamp within SHM stride */
        alloc_stride = cw;
        alloc_h = ch;
        slot_raw = (uint64_t)(unsigned int)alloc_stride *
                   (uint64_t)(unsigned int)alloc_h *
                   (uint64_t)(unsigned int)bpp_bytes;
        slot_aligned = (slot_raw + PAGE_SIZE - 1ULL) & ~(uint64_t)(PAGE_SIZE - 1ULL);
        if (slot_aligned * req_bufs > NEKO_SHM_STRIDE) {
            req_bufs = 1U;
            if (slot_aligned > NEKO_SHM_STRIDE) return -1;
        }
    }
    int pitch        = alloc_stride * bpp_bytes;
    size_t slot_sz   = (size_t)slot_aligned;
    size_t total_sz  = slot_sz * (size_t)req_bufs;
    size_t pages     = (total_sz + PAGE_SIZE - 1) / PAGE_SIZE;

    uint64_t irq_flags = wm_irq_save();
    int slot = -1;
    for (int i = 0; i < WM_DYN_MAX; i++) {
        if (!g_dyn_wins[i].used) {
            slot = i;
            memset(&g_dyn_wins[i], 0, sizeof(g_dyn_wins[i]));
            g_dyn_wins[i].used = true;
            g_dyn_wins[i].win_id = WM_DYN_BASE + i;
            g_dyn_wins[i].owner_pid = proc->pid;
            break;
        }
    }
    wm_irq_restore(irq_flags);
    if (slot < 0) return -1;

    phys_addr_t cphys = pmm_alloc_pages(pages);
    if (!cphys) {
        g_dyn_wins[slot].used = false;
        return -1;
    }

    void* kvirt = phys_to_virt(cphys);
    if (format == PXE_CANVAS_RGB32) {
        uint32_t* p32 = (uint32_t*)kvirt;
        size_t count = (pages * PAGE_SIZE) / 4;
        for (size_t k = 0; k < count; k++) p32[k] = 0x00C0C0C0u;
    } else if (format == PXE_CANVAS_RGB565) {
        uint16_t* p16 = (uint16_t*)kvirt;
        size_t count = (pages * PAGE_SIZE) / 2;
        for (size_t k = 0; k < count; k++) p16[k] = 0x0000u;
    } else {
        memset(kvirt, PXE_COL_LIGHT_GRAY, pages * PAGE_SIZE);
    }

    uint64_t uvirt = 0;
    if (proc->exec_ring == 3) {
        uvirt = proc->next_shm_virt;
        proc->next_shm_virt += NEKO_SHM_STRIDE;
        if (!process_map_shared(proc, cphys, uvirt, pages * PAGE_SIZE)) {
            pmm_free_pages(cphys, pages);
            g_dyn_wins[slot].used = false;
            return -1;
        }
    }
    proc->mem_pages_used += pages;

    static int s_cascade = 0;
    int ow = win_frame_w(cw);
    int oh = win_frame_h(ch);
    int wx_pos = desc->x;
    int wy_pos = desc->y;
    if (install_locked) {
        wx_pos = 0;
        wy_pos = g_theme.menubar_h;
    } else if (win_flags & PXE_WIN_CENTERED) {
        wx_pos = (screen_w - ow) / 2;
        wy_pos = g_theme.menubar_h + (screen_h - g_theme.menubar_h - oh) / 2;
    } else if (wx_pos < 0 || wy_pos < 0) {
        int step = s_cascade % 6;
        s_cascade++;
        wx_pos = 72 + step * 24;
        wy_pos = 42 + step * 22;
    }
    if (wx_pos + ow > screen_w) wx_pos = screen_w - ow;
    if (wy_pos + oh > screen_h) wy_pos = screen_h - oh;
    if (wx_pos < 0) wx_pos = 0;
    if (wy_pos < g_theme.menubar_h) wy_pos = g_theme.menubar_h;

    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    dw->x = wx_pos;
    dw->y = wy_pos;
    dw->client_w = cw;
    dw->client_h = ch;
    dw->min_w = min_w;
    dw->min_h = min_h;
    dw->alloc_stride = alloc_stride;
    dw->alloc_h = alloc_h;
    dw->pitch = pitch;
    dw->format = format;
    dw->flags = win_flags;
    dw->shaded = 0;
    dw->canvas_phys = cphys;
    dw->canvas_pages = pages;
    dw->canvas_kvirt = kvirt;
    dw->canvas_uvirt = uvirt;
    dw->buf_count = req_bufs;
    dw->front_buf = 0U;
    dw->back_buf  = (req_bufs > 1U) ? 1U : 0U;
    dw->slot_bytes = slot_sz;
    strncpy(dw->title, desc->title, sizeof(dw->title) - 1);
    dw->title[sizeof(dw->title) - 1] = '\0';
    dw->open_anim_pending = wm_animations_enabled() ? 1 : 0;
    dw->open_anim_start = 0;
    dw->open_anim_create_tick = wm_anim_now();
    dw->create_seq = ++g_win_create_seq;
    dw->hover_anim[0] = 0;
    dw->hover_anim[1] = 0;
    dw->hover_anim[2] = 0;

    size_t draw_off = (size_t)dw->back_buf * dw->slot_bytes;
    out_surf->pixels = (proc->exec_ring == 3)
                           ? (void*)(uintptr_t)(uvirt + draw_off)
                           : (void*)((uint8_t*)kvirt + draw_off);
    out_surf->width  = cw;
    out_surf->height = ch;
    out_surf->stride = alloc_stride;
    out_surf->pitch  = pitch;
    out_surf->format = format;

    irq_flags = wm_irq_save();
    bring_to_top(dw->win_id);
    desktop_focused = 0;
    wm_irq_restore(irq_flags);

    wm_dyn_push_simple(dw, PXE_EV_REDRAW);
    wm_notify_banner(dw->title);
    wm_bump_geom_generation();
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    return dw->win_id;
}

int wm_pxe_win_destroy(uint32_t owner_pid, int win_id) {
    int slot = win_id - WM_DYN_BASE;
    if (slot < 0 || slot >= WM_DYN_MAX) return -1;
    if (!g_dyn_wins[slot].used || g_dyn_wins[slot].owner_pid != owner_pid) return -1;
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (wm_animations_enabled() && !g_shutting_down) {
        int fs = win_is_fullscreen(dw);
        int ww = fs ? dw->client_w : win_frame_w(dw->client_w);
        int wh = fs ? dw->client_h :
                 (dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h));
        wm_close_anim_push(dw->x, dw->y, ww, wh);
    }
    wm_pxe_destroy_slot(slot);
    return 0;
}

void wm_pxe_destroy_all_for_pid(uint32_t pid) {
    if (pid == 0) return;
    for (int i = 0; i < WM_DYN_MAX; i++) {
        if (g_dyn_wins[i].used && g_dyn_wins[i].owner_pid == pid) {
            if (wm_animations_enabled() && !g_shutting_down) {
                wm_dyn_win_t* dw = &g_dyn_wins[i];
                int fs = win_is_fullscreen(dw);
                int ww = fs ? dw->client_w : win_frame_w(dw->client_w);
                int wh = fs ? dw->client_h :
                         (dw->shaded ? win_shaded_h() : win_frame_h(dw->client_h));
                wm_close_anim_push(dw->x, dw->y, ww, wh);
            }
            wm_pxe_destroy_slot(i);
        }
    }
}

int wm_pxe_win_set_title(uint32_t owner_pid, int win_id, const char* title) {
    int slot = win_id - WM_DYN_BASE;
    if (slot < 0 || slot >= WM_DYN_MAX || !title) return -1;
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (!dw->used || dw->owner_pid != owner_pid) return -1;
    strncpy(dw->title, title, sizeof(dw->title) - 1);
    dw->title[sizeof(dw->title) - 1] = '\0';
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    return 0;
}

int wm_pxe_win_set_menu(uint32_t owner_pid, int win_id, const pxe_menu_bar_t* menu) {
    int slot = win_id - WM_DYN_BASE;
    if (slot < 0 || slot >= WM_DYN_MAX) return -1;
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (!dw->used || dw->owner_pid != owner_pid) return -1;
    if (!menu || menu->menu_count <= 0) {
        dw->has_menu = false;
        memset(&dw->menu_bar, 0, sizeof(dw->menu_bar));
    } else {
        dw->menu_bar = *menu;
        if (dw->menu_bar.menu_count > PXE_MAX_MENUS) {
            dw->menu_bar.menu_count = PXE_MAX_MENUS;
        }
        dw->has_menu = true;
    }
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    return 0;
}

int wm_pxe_win_set_state(uint32_t owner_pid, int win_id, int state) {
    int slot = win_id - WM_DYN_BASE;
    if (slot < 0 || slot >= WM_DYN_MAX) return -NEKO_EINVAL;
    uint64_t flags = wm_irq_save();
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (!dw->used || dw->owner_pid != owner_pid) {
        wm_irq_restore(flags);
        return -NEKO_ENOENT;
    }
    if (state == PXE_WIN_STATE_QUERY) {
        int cur = (int)dw->win_state;
        wm_irq_restore(flags);
        return cur;
    }
    if (state == PXE_WIN_STATE_CURSOR_HIDE || state == PXE_WIN_STATE_CURSOR_SHOW) {
        dw->hide_cursor = (state == PXE_WIN_STATE_CURSOR_HIDE) ? 1u : 0u;
        g_pxe_present_dirty = 1;
        wm_irq_restore(flags);
        return 0;
    }
    if (state != PXE_WIN_STATE_NORMAL && state != PXE_WIN_STATE_MAXIMIZED &&
        state != PXE_WIN_STATE_FULLSCREEN) {
        wm_irq_restore(flags);
        return -NEKO_EINVAL;
    }
    if (state == PXE_WIN_STATE_MAXIMIZED && !win_can_maximize(dw)) {
        wm_irq_restore(flags);
        return -NEKO_EPERM;
    }
    if (state == PXE_WIN_STATE_FULLSCREEN && !win_can_fullscreen(dw)) {
        wm_irq_restore(flags);
        return -NEKO_EPERM;
    }
    wm_irq_restore(flags);
    wm_apply_win_state(dw, state);
    return 0;
}

int wm_pxe_win_get_surface(struct process* proc, int win_id, pxe_win_surface_t* out_surf) {
    int slot = win_id - WM_DYN_BASE;
    if (!proc || !out_surf || slot < 0 || slot >= WM_DYN_MAX) return -1;
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (!dw->used || dw->owner_pid != proc->pid) return -1;
    size_t draw_off = (size_t)dw->back_buf * dw->slot_bytes;
    out_surf->pixels = (proc->exec_ring == 3)
                           ? (void*)(uintptr_t)(dw->canvas_uvirt + draw_off)
                           : (void*)((uint8_t*)dw->canvas_kvirt + draw_off);
    out_surf->width  = dw->client_w;
    out_surf->height = dw->client_h;
    out_surf->stride = dw->alloc_stride;
    out_surf->pitch  = dw->pitch;
    out_surf->format = dw->format;
    return 0;
}

int wm_pxe_win_swap_buffer(struct process* proc, int win_id, pxe_win_surface_t* out_surf) {
    int slot = win_id - WM_DYN_BASE;
    if (!proc || slot < 0 || slot >= WM_DYN_MAX) return -1;
    uint64_t flags = wm_irq_save();
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (!dw->used || dw->owner_pid != proc->pid) {
        wm_irq_restore(flags);
        return -1;
    }
    if (dw->buf_count > 1U) {
        dw->front_buf = dw->back_buf;
        dw->back_buf  = (dw->back_buf + 1U) % dw->buf_count;
    }
    int cw = dw->client_w;
    int ch = dw->client_h;
    if (cw > dw->alloc_stride) cw = dw->alloc_stride;
    if (ch > dw->alloc_h) ch = dw->alloc_h;
    dw->dirty_rx = 0;
    dw->dirty_ry = 0;
    dw->dirty_rw = cw;
    dw->dirty_rh = ch;
    dw->present_dirty = true;
    if (dw->open_anim_pending) {
        dw->open_anim_pending = 0;
        dw->open_anim_start = wm_anim_now();
        g_pxe_layout_dirty = 1;
    }
    g_pxe_present_dirty = 1;
    if (out_surf) {
        size_t draw_off = (size_t)dw->back_buf * dw->slot_bytes;
        out_surf->pixels = (proc->exec_ring == 3)
                               ? (void*)(uintptr_t)(dw->canvas_uvirt + draw_off)
                               : (void*)((uint8_t*)dw->canvas_kvirt + draw_off);
        out_surf->width  = dw->client_w;
        out_surf->height = dw->client_h;
        out_surf->stride = dw->alloc_stride;
        out_surf->pitch  = dw->pitch;
        out_surf->format = dw->format;
    }
    wm_irq_restore(flags);
    return 0;
}

int wm_pxe_win_present(uint32_t owner_pid, int win_id, int rx, int ry, int rw, int rh) {
    int slot = win_id - WM_DYN_BASE;
    if (slot < 0 || slot >= WM_DYN_MAX) return -1;
    uint64_t flags = wm_irq_save();
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (!dw->used || dw->owner_pid != owner_pid) {
        wm_irq_restore(flags);
        return -1;
    }

    int cw = dw->client_w;
    int ch = dw->client_h;
    if (cw > dw->alloc_stride) cw = dw->alloc_stride;
    if (ch > dw->alloc_h) ch = dw->alloc_h;

    if (rw <= 0 || rh <= 0) {
        rx = 0;
        ry = 0;
        rw = cw;
        rh = ch;
    } else {
        /* Safe partial present: clip with 64-bit math so extreme rectangles
         * cannot overflow or produce negative dirty extents. */
        int64_t x0 = rx, y0 = ry, x1 = (int64_t)rx + rw, y1 = (int64_t)ry + rh;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > cw) x1 = cw;
        if (y1 > ch) y1 = ch;
        if (x1 <= x0 || y1 <= y0) {
            rw = 0;
            rh = 0;
        } else {
            rx = (int)x0;
            ry = (int)y0;
            rw = (int)(x1 - x0);
            rh = (int)(y1 - y0);
        }
    }

    if (rw > 0 && rh > 0) {
        if (!dw->present_dirty || dw->dirty_rw <= 0 || dw->dirty_rh <= 0) {
            dw->dirty_rx = rx;
            dw->dirty_ry = ry;
            dw->dirty_rw = rw;
            dw->dirty_rh = rh;
        } else {
            int x0 = (dw->dirty_rx < rx) ? dw->dirty_rx : rx;
            int y0 = (dw->dirty_ry < ry) ? dw->dirty_ry : ry;
            int ex1 = dw->dirty_rx + dw->dirty_rw;
            int ex2 = rx + rw;
            int ey1 = dw->dirty_ry + dw->dirty_rh;
            int ey2 = ry + rh;
            int x1 = (ex1 > ex2) ? ex1 : ex2;
            int y1 = (ey1 > ey2) ? ey1 : ey2;
            dw->dirty_rx = x0;
            dw->dirty_ry = y0;
            dw->dirty_rw = x1 - x0;
            dw->dirty_rh = y1 - y0;
        }
        dw->present_dirty = true;
        if (dw->open_anim_pending) {
            dw->open_anim_pending = 0;
            dw->open_anim_start = wm_anim_now();
            g_pxe_layout_dirty = 1;
        }
        g_pxe_present_dirty = 1;
    }
    wm_irq_restore(flags);
    scheduler_wake_compositor();
    return 0;
}

int wm_pxe_win_poll_event(uint32_t owner_pid, int win_id, pxe_event_t* out_ev) {
    int slot = win_id - WM_DYN_BASE;
    if (!out_ev || slot < 0 || slot >= WM_DYN_MAX) return -1;
    uint64_t flags = wm_irq_save();
    wm_dyn_win_t* dw = &g_dyn_wins[slot];
    if (!dw->used || dw->owner_pid != owner_pid) {
        wm_irq_restore(flags);
        return -1;
    }
    if (dw->ev_count <= 0) {
        wm_irq_restore(flags);
        return 0;
    }
    *out_ev = dw->ev_queue[dw->ev_head];
    dw->ev_head = (dw->ev_head + 1) % WM_EV_QUEUE_CAP;
    dw->ev_count--;
    wm_irq_restore(flags);
    return 1;
}

int wm_pxe_count_windows_for_pid(uint32_t pid) {
    int cnt = 0;
    for (int i = 0; i < WM_DYN_MAX; i++) {
        if (g_dyn_wins[i].used && g_dyn_wins[i].owner_pid == pid) cnt++;
    }
    return cnt;
}

int wm_pxe_focus_pid(uint32_t pid, const char* activate_arg) {
    int focused = 0;
    for (int i = 0; i < WM_DYN_MAX; i++) {
        wm_dyn_win_t* dw = &g_dyn_wins[i];
        if (dw->used && dw->owner_pid == pid) {
            dw->shaded = 0;
            uint64_t flags = wm_irq_save();
            bring_to_top(dw->win_id);
            wm_irq_restore(flags);

            pxe_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = PXE_EV_ACTIVATE;
            ev.win_id = dw->win_id;
            if (activate_arg && activate_arg[0]) {
                strncpy(ev.text, activate_arg, sizeof(ev.text) - 1);
            }
            wm_dyn_push_event(dw, &ev);
            focused = 1;
        }
    }
    if (focused) {
        wm_bump_geom_generation();
        g_pxe_layout_dirty = 1;
        g_pxe_present_dirty = 1;
    }
    return focused ? 0 : -1;
}

void wm_set_ime_cursor(uint32_t owner_pid, int client_x, int client_y) {
    uint64_t flags = wm_irq_save();
    int act = top_visible_win_id();
    if (act >= WM_DYN_BASE && act < WM_DYN_BASE + WM_DYN_MAX &&
        g_dyn_wins[act - WM_DYN_BASE].used &&
        g_dyn_wins[act - WM_DYN_BASE].owner_pid == owner_pid) {
        g_ime_anchor_win = act;
        g_ime_anchor_x = client_x;
        g_ime_anchor_y = client_y;
    }
    wm_irq_restore(flags);
}

void wm_notify_banner(const char* msg) {
    if (!msg) return;
    uint64_t flags = wm_irq_save();
    int i = 0;
    while (msg[i] && i < (int)sizeof(opened_msg) - 1) {
        opened_msg[i] = msg[i];
        i++;
    }
    opened_msg[i] = '\0';
    opened_msg_timer = 120;
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    wm_irq_restore(flags);
}

void wm_notify_app_crash(uint32_t pid, const char* app_name, const char* exc_name, uint64_t rip, uint64_t cr2) {
    uint64_t flags = wm_irq_save();
    crash_pid = pid;
    memset(crash_app_name, 0, sizeof(crash_app_name));
    memset(crash_exc_name, 0, sizeof(crash_exc_name));
    if (app_name) strncpy(crash_app_name, app_name, sizeof(crash_app_name) - 1);
    if (exc_name) strncpy(crash_exc_name, exc_name, sizeof(crash_exc_name) - 1);
    crash_rip = rip;
    crash_cr2 = cr2;
    crash_ok_pressed = 0;
    crash_dialog_active = 1;
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    wm_irq_restore(flags);
    if (app_name) {
        for (const char* c = app_name; *c; c++) {
            if ((c[0] == 'f' || c[0] == 'F') &&
                (c[1] == 'i' || c[1] == 'I') &&
                (c[2] == 'l' || c[2] == 'L') &&
                (c[3] == 'e' || c[3] == 'E') &&
                (c[4] == 's' || c[4] == 'S' || c[4] == '.')) {
                desktop_shell_set_active(false);
                break;
            }
        }
    }
    speaker_beep();
}

void wm_request_ring0_launch(const char* path, const char* arg1) {
    if (!path || !path[0]) return;
    uint64_t flags = wm_irq_save();
    memset(r0_confirm_path, 0, sizeof(r0_confirm_path));
    memset(r0_confirm_arg1, 0, sizeof(r0_confirm_arg1));
    strncpy(r0_confirm_path, path, sizeof(r0_confirm_path) - 1);
    if (arg1 && arg1[0]) {
        strncpy(r0_confirm_arg1, arg1, sizeof(r0_confirm_arg1) - 1);
        r0_confirm_has_arg1 = 1;
    } else {
        r0_confirm_has_arg1 = 0;
    }
    r0_cancel_pressed = 0;
    r0_run_pressed = 0;
    r0_confirm_active = 1;
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    wm_irq_restore(flags);
    speaker_beep();
}

void wm_request_desktop_redraw(void) {
    uint64_t flags = wm_irq_save();
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    redraw = 1;
    wm_irq_restore(flags);
}

void wm_notify_media_changed(void) {
    uint64_t flags = wm_irq_save();
    g_pxe_layout_dirty = 1;
    g_pxe_present_dirty = 1;
    redraw = 1;
    wm_irq_restore(flags);
    desktop_refresh();

    for (int s = 0; s < WM_DYN_MAX; s++) {
        if (g_dyn_wins[s].used) {
            pxe_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = PXE_EV_REDRAW;
            ev.win_id = g_dyn_wins[s].win_id;
            ev.w = g_dyn_wins[s].client_w;
            ev.h = g_dyn_wins[s].client_h;
            ev.arg0 = 1;
            wm_dyn_push_event(&g_dyn_wins[s], &ev);
        }
    }
}
