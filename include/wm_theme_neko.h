#ifndef WM_THEME_NEKO_H
#define WM_THEME_NEKO_H

#include <stdint.h>
#include "compositor_cpu.h"

/*
 * Neko Basic / Crystal window & menubar drawing (Neko Crystal plan §3.2-§3.4).
 * All glass pixels go through the CPU Win8 compositor (compositor_cpu.c);
 * buttons/corners/shadows come from the integer pre-rendered atlas
 * (theme_assets.c).  Ring 0 safe, no float/double.
 */

typedef struct {
    int x, y, w, h;          /* window frame rect in screen space */
    int client_w, client_h;
    int shaded;
    int active;
    int resizable;
    int can_maximize;
    int maximized;
    int no_close;
    int btn_close_x, btn_min_x, btn_max_x, btn_y;
    int close_pressed, min_pressed, max_pressed;
    int hover_btn;           /* 0 none, 1 close, 2 min, 3 max */
    int hover_anim[3];       /* 0..4 smooth bead hover progress (close/min/max) */
} wm_neko_frame_t;

/* Draw shadow + glass frame + title + bead buttons (no client pixels). */
void wm_neko_draw_window(unsigned char* buf, const wm_neko_frame_t* f,
                         const char* title,
                         const cpu_rect_t* below, int below_count,
                         uint32_t geom_generation);

/* Draw only the outer shadow (used when propagating dirty rects). */
void wm_neko_draw_shadow(unsigned char* buf, int x, int y, int w, int h);

/* Transparent 24px top menu bar backplate + bottom highlight/separator lines. */
void wm_neko_draw_menubar_glass(unsigned char* buf, int mb_h);

/* Glass dropdown / tooltip panel (opacity >= 80%, rounded corners + border). */
void wm_neko_draw_glass_popup(unsigned char* buf, int x, int y, int w, int h);

/* Menu item hover highlight: 4px rounded rgba(120,160,230,0.35). */
void wm_neko_draw_hover_item(unsigned char* buf, int x, int y, int w, int h);

/* Windows-style translucent rounded glass selection / hover tile
 * (used by desktop icons, Alt+Tab switcher rows, IME selected candidate). */
void wm_neko_draw_selection_box(unsigned char* buf, int x, int y, int w, int h,
                                int selected);

/* Frosted glass modal dialog card (shadow + glass body + optional title bar). */
void wm_neko_draw_dialog_card(unsigned char* buf, int x, int y, int w, int h,
                              const char* title);

/* Themed rounded crystal button for modal dialogs (style: 0=neutral, 1=primary
 * blue, 2=danger crimson). */
void wm_neko_draw_button(unsigned char* buf, int x, int y, int w, int h,
                         const char* label, int style, int hovered, int pressed);

/* 1px translucent highlight line helper (e.g. menubar separators). */
void wm_neko_draw_highlight_line(unsigned char* buf, int x, int y, int w, uint32_t argb);

#endif /* WM_THEME_NEKO_H */
