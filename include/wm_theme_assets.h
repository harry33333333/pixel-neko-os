#ifndef WM_THEME_ASSETS_H
#define WM_THEME_ASSETS_H

#include <stdint.h>

/*
 * Pre-rendered Neko theme asset atlas (Neko Crystal plan §3.2-§3.4).
 * All bitmaps are generated once with integer math (distance-squared +
 * integer sqrt) and are pure ring-0 safe (no float/double).
 */

#define WM_THEME_BTN_SIZE          14
#define WM_THEME_CORNER_RADIUS     5
#define WM_THEME_CORNER_RADIUS_CRYSTAL 8
#define WM_THEME_CLIENT_CORNER_R   6
#define WM_THEME_SHADOW_BASIC      6
#define WM_THEME_SHADOW_CRYSTAL   12
#define WM_THEME_SHADOW_MAX       12

/* Title-bar glass bead kinds and states. */
typedef enum {
    WM_THEME_BTN_CLOSE   = 0,
    WM_THEME_BTN_MIN     = 1,
    WM_THEME_BTN_MAX     = 2,
    WM_THEME_BTN_RESTORE = 3,
} wm_theme_btn_kind_t;

typedef enum {
    WM_THEME_BTN_NORMAL   = 0,
    WM_THEME_BTN_HOVER    = 1,
    WM_THEME_BTN_PRESSED  = 2,
    WM_THEME_BTN_DISABLED = 3,
} wm_theme_btn_state_t;

/* Integer square root (floor). */
uint32_t wm_theme_isqrt32(uint32_t v);

/* Build the button atlas, corner masks and shadow LUTs (idempotent). */
void wm_theme_assets_init(void);

/* Returns a 14x14 ARGB8888 (0xAARRGGBB) bitmap:
 *   kind   - WM_THEME_BTN_*
 *   state  - WM_THEME_BTN_*
 *   active - 1 for the active window, 0 for inactive (grey-white, hover restores colour) */
const uint32_t* wm_theme_button_bitmap(int kind, int state, int active);

/* 5x5 anti-aliased top-left corner masks:
 *   wm_corner_alpha     - coverage 0..255 of the rounded glass corner
 *   wm_corner_outline   - outer 1px dark stroke weight (rgba(0,0,0,0.45))
 *   wm_corner_highlight - inner 1px white highlight weight (rgba(255,255,255,0.50)) */
extern uint8_t wm_corner_alpha[WM_THEME_CORNER_RADIUS][WM_THEME_CORNER_RADIUS];
extern uint8_t wm_corner_outline[WM_THEME_CORNER_RADIUS][WM_THEME_CORNER_RADIUS];
extern uint8_t wm_corner_highlight[WM_THEME_CORNER_RADIUS][WM_THEME_CORNER_RADIUS];

/* 8x8 anti-aliased corner masks for Neko Crystal windows + 6x6 client inner corners. */
extern uint8_t wm_corner8_alpha[WM_THEME_CORNER_RADIUS_CRYSTAL][WM_THEME_CORNER_RADIUS_CRYSTAL];
extern uint8_t wm_corner8_outline[WM_THEME_CORNER_RADIUS_CRYSTAL][WM_THEME_CORNER_RADIUS_CRYSTAL];
extern uint8_t wm_corner8_highlight[WM_THEME_CORNER_RADIUS_CRYSTAL][WM_THEME_CORNER_RADIUS_CRYSTAL];
extern uint8_t wm_client_corner6_alpha[WM_THEME_CLIENT_CORNER_R][WM_THEME_CLIENT_CORNER_R];

void wm_corner_mask_lookup(int radius, int cx, int cy,
                           uint8_t* alpha, uint8_t* outline, uint8_t* highlight);

/* 9-slice outer shadow alpha LUTs (Basic 6px, Crystal 12px). */
extern uint8_t wm_shadow_corner_basic[WM_THEME_SHADOW_BASIC][WM_THEME_SHADOW_BASIC];
extern uint8_t wm_shadow_corner_crystal[WM_THEME_SHADOW_CRYSTAL][WM_THEME_SHADOW_CRYSTAL];

/* Shadow alpha lookup: dx/dy or dist are 1..shadow_size pixels away from the
 * opaque window frame edge. */
uint8_t wm_theme_shadow_corner_alpha(int shadow_size, int dx, int dy);
uint8_t wm_theme_shadow_edge_alpha(int shadow_size, int dist);

#endif /* WM_THEME_ASSETS_H */
