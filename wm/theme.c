/*
 * wm/theme.c - Theme metrics core (Neko Crystal plan §3.1)
 *
 * Pure integer code (Ring 0 is built with -mgeneral-regs-only).
 * Phase 2 only needs the metrics abstraction with Classic as the default
 * active tier; the Neko Basic / Crystal metric tables are already defined so
 * Phase 3 can switch tiers without touching wm.c geometry again.
 */

#include "wm_theme.h"

wm_theme_metrics_t g_theme;

static wm_theme_tier_t g_pref_tier = WM_THEME_CLASSIC;
static wm_theme_tier_t g_active_tier = WM_THEME_CLASSIC;

static const wm_theme_metrics_t k_metrics_classic = {
    .tier            = WM_THEME_CLASSIC,
    .menubar_h       = 20,
    .titlebar_h      = 19,
    .border_w        = 1,
    .corner_radius   = 0,
    .shadow_size     = 0,
    .btn_size        = 12,
    .btn_margin      = 4,
    .btn_gap         = 4,
    .title_font_px   = 0,   /* classic bitmap font */
    .menu_font_px    = 0,   /* classic bitmap font */
    .glass           = false,
    .glass_highlight = false,
    .title_glow      = false,
    .glass_color     = 0x00000000u,
    .glass_opacity   = 0u,
};

static const wm_theme_metrics_t k_metrics_neko_basic = {
    .tier            = WM_THEME_NEKO_BASIC,
    .menubar_h       = 24,
    .titlebar_h      = 23,
    .border_w        = 2,
    .corner_radius   = 5,
    .shadow_size     = 6,
    .btn_size        = 14,
    .btn_margin      = 6,
    .btn_gap         = 6,
    .title_font_px   = 13,
    .menu_font_px    = 13,
    .glass           = true,
    .glass_highlight = false, /* Basic: flat Windows 8 style, no highlight */
    .title_glow      = true,
    .glass_color     = WM_THEME_NEKO_GLASS_COLOR,
    .glass_opacity   = WM_THEME_BASIC_GLASS_OPACITY,
};

static const wm_theme_metrics_t k_metrics_neko_crystal = {
    .tier            = WM_THEME_NEKO_CRYSTAL,
    .menubar_h       = 24,
    .titlebar_h      = 23,
    .border_w        = 2,
    .corner_radius   = 5,
    .shadow_size     = 12,
    .btn_size        = 14,
    .btn_margin      = 6,
    .btn_gap         = 6,
    .title_font_px   = 13,
    .menu_font_px    = 13,
    .glass           = true,
    .glass_highlight = true,
    .title_glow      = true,
    .glass_color     = WM_THEME_NEKO_GLASS_COLOR,
    .glass_opacity   = WM_THEME_CRYSTAL_GLASS_OPACITY,
};

static bool tier_valid(wm_theme_tier_t tier) {
    return tier == WM_THEME_CLASSIC ||
           tier == WM_THEME_NEKO_BASIC ||
           tier == WM_THEME_NEKO_CRYSTAL;
}

void wm_theme_get_metrics(wm_theme_tier_t tier, wm_theme_metrics_t* out) {
    if (!out) return;
    if (tier == WM_THEME_NEKO_BASIC) {
        *out = k_metrics_neko_basic;
    } else if (tier == WM_THEME_NEKO_CRYSTAL) {
        *out = k_metrics_neko_crystal;
    } else {
        *out = k_metrics_classic;
    }
}

void wm_theme_init(void) {
    /* Phase 2: default Classic to validate zero regression. Phase 3 switches
     * the default preference to WM_THEME_NEKO_BASIC. */
    g_pref_tier = WM_THEME_CLASSIC;
    g_active_tier = WM_THEME_CLASSIC;
    wm_theme_get_metrics(g_pref_tier, &g_theme);
}

void wm_theme_set_tier(wm_theme_tier_t tier) {
    if (!tier_valid(tier)) tier = WM_THEME_CLASSIC;
    g_pref_tier = tier;
    g_active_tier = tier;
    wm_theme_get_metrics(tier, &g_theme);
}

wm_theme_tier_t wm_theme_get_pref_tier(void) {
    return g_pref_tier;
}

wm_theme_tier_t wm_theme_get_active_tier(void) {
    return g_active_tier;
}

void wm_theme_set_pref_tier(wm_theme_tier_t tier) {
    if (!tier_valid(tier)) return;
    g_pref_tier = tier;
}
