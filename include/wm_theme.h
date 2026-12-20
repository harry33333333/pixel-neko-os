#ifndef WM_THEME_H
#define WM_THEME_H

#include <stdint.h>
#include <stdbool.h>
#include "../sdk/include/pxe/abi.h"

/*
 * Pixel Neko OS Theme Metrics (Neko Crystal plan §3.1)
 *
 * Tier ladder:
 *   WM_THEME_CLASSIC      (Tier 0) - legacy Mac Platinum look, 20px menubar,
 *                                    19px striped titlebar, 1px border.
 *   WM_THEME_NEKO_BASIC   (Tier 1) - transparent glass titlebar/menubar (CPU).
 *   WM_THEME_NEKO_CRYSTAL (Tier 2) - GPU realtime blur glass.
 *
 * Phase 2 keeps the default tier at Classic so the classic UI stays
 * pixel-identical to the previous release; Phase 3 flips the default to
 * Neko Basic.  Basic and Crystal share every geometric field, so switching
 * between them never moves client rectangles.
 */

typedef enum {
    WM_THEME_CLASSIC      = 0, /* Tier 0 */
    WM_THEME_NEKO_BASIC   = 1, /* Tier 1 */
    WM_THEME_NEKO_CRYSTAL = 2, /* Tier 2 */
} wm_theme_tier_t;

typedef struct {
    wm_theme_tier_t tier;
    int menubar_h;        /* Classic: 20 | Neko: 24 */
    int titlebar_h;       /* Classic: 19 | Neko: 23 */
    int border_w;         /* Classic: 1  | Neko: 2 (1px dark + 1px highlight) */
    int corner_radius;    /* Classic: 0  | Neko: 5 */
    int shadow_size;      /* Classic: 0  | Basic: 6 | Crystal: 12 */
    int btn_size;         /* Classic: 12 | Neko: 14 */
    int btn_margin;       /* Classic: 4  | Neko: 6 */
    int btn_gap;          /* Classic: 4  | Neko: 6 */
    int title_font_px;    /* Neko: 13 (Bold) */
    int menu_font_px;     /* Neko: 13 */
    bool glass;
    bool glass_highlight; /* Basic: false (flat Win8) | Crystal: true */
    bool title_glow;
    uint32_t glass_color;     /* 0x00RRGGBB, from theme */
    uint8_t  glass_opacity;   /* 0..100, from theme */
} wm_theme_metrics_t;

/* Active metrics consumed by every WM geometry helper. */
extern wm_theme_metrics_t g_theme;

/* Solid desktop background colour (0x00RRGGBB).  Owned by ui_settings.c so
 * the shell and the wallpaper renderer agree on the fallback/letterbox fill. */
extern uint32_t g_desktop_color;

#define WM_DESKTOP_COLOR_DEFAULT 0x00A8A8A8u

/* Theme glass defaults from the built-in Neko themes (used by Neko tiers). */
#define WM_THEME_NEKO_GLASS_COLOR   0x00F4EEF8u
#define WM_THEME_BASIC_GLASS_OPACITY 55u
#define WM_THEME_CRYSTAL_GLASS_OPACITY 50u

/* Load the Phase 2 default metrics (Classic) into g_theme. */
void wm_theme_init(void);

/* Set both the preferred tier (persisted by the theme session) and the
 * active tier.  In Phase 2 the active tier always equals the preferred tier;
 * Phase 5/6 add the Crystal capability fallback here. */
void wm_theme_set_tier(wm_theme_tier_t tier);

/* Preferred tier as requested by the user/theme file. */
wm_theme_tier_t wm_theme_get_pref_tier(void);

/* Effective tier currently driving the compositor. */
wm_theme_tier_t wm_theme_get_active_tier(void);

/* Set only the persisted preference without renegotiating the active tier
 * (used when loading PIXEL.pse at boot). */
void wm_theme_set_pref_tier(wm_theme_tier_t tier);

/* Fill *out with the static metrics for the given tier. */
void wm_theme_get_metrics(wm_theme_tier_t tier, wm_theme_metrics_t* out);

#endif /* WM_THEME_H */
