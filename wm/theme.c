/*
 * wm/theme.c - Theme metrics core & tier negotiation (Neko Crystal §2.3, §3.1)
 *
 * Pure integer code (Ring 0 is built with -mgeneral-regs-only).
 * Phase 3 defaults to Neko Basic (Tier 1) with automatic fallback:
 *   - 8bpp or safe/installer mode -> Classic (Tier 0)
 *   - Crystal without GPU DWM    -> Basic active, pref kept Crystal
 */

#include "wm_theme.h"
#include "font.h"
#include "wallpaper.h"

extern int screen_w;
extern int screen_h;
extern int screen_bpp;

wm_theme_metrics_t g_theme;

static wm_theme_tier_t g_pref_tier = WM_THEME_NEKO_BASIC;
static wm_theme_tier_t g_active_tier = WM_THEME_NEKO_BASIC;
static int g_last_bpp = 32;
static int g_last_safe = 0;
static int g_glass_customized = 0;
static uint32_t g_custom_glass_color = WM_THEME_NEKO_GLASS_COLOR;
static uint8_t g_custom_glass_opacity = WM_THEME_BASIC_GLASS_OPACITY;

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

/* Apply a freshly negotiated active tier while preserving user glass
 * overrides and keeping g_theme.tier equal to the active tier. */
static void apply_active_metrics(wm_theme_tier_t active) {
    if (!tier_valid(active)) active = WM_THEME_NEKO_BASIC;
    wm_theme_metrics_t m;
    wm_theme_get_metrics(active, &m);
    if (m.glass && g_glass_customized) {
        m.glass_color = g_custom_glass_color & 0x00FFFFFFu;
        m.glass_opacity = g_custom_glass_opacity > 100u
                              ? 100u : g_custom_glass_opacity;
    }
    m.tier = active;
    g_theme = m;
    g_active_tier = active;
}

void wm_theme_negotiate(int bpp, int safe_or_installer) {
    g_last_bpp = bpp;
    g_last_safe = safe_or_installer ? 1 : 0;

    wm_theme_tier_t active = g_pref_tier;
    if (bpp <= 8 || g_last_safe) {
        active = WM_THEME_CLASSIC;
    } else if (g_pref_tier == WM_THEME_CLASSIC) {
        active = WM_THEME_CLASSIC;
    } else if (g_pref_tier == WM_THEME_NEKO_CRYSTAL) {
        /* Phase 3 has no GPU DWM backend yet: keep the Crystal preference
         * and render the Basic tier until a capable GPU is probed in Phase 5/6. */
        active = WM_THEME_NEKO_BASIC;
    } else {
        active = WM_THEME_NEKO_BASIC;
    }

    apply_active_metrics(active);

    /* Font AA mode: Neko Basic/Crystal use ClearType RGB at 32bpp and
     * grayscale AA at 16bpp. Classic keeps the pre-existing TTF mode. */
    if (g_theme.glass) {
        /* 32/24bpp truecolour uses ClearType RGB; 16bpp uses grayscale AA. */
        font_ttf_set_aa_mode(bpp >= 24 ? FONT_AA_CLEARTYPE_RGB
                                       : FONT_AA_GRAYSCALE);
        /* Entering Neko Basic/Crystal refreshes the offline wallpaper blur
         * cache immediately (no-op for solid backgrounds or low memory). */
        if (screen_w > 0 && screen_h > 0 && screen_bpp >= 16) {
            (void)wallpaper_ensure_blur_cache(screen_w, screen_h, screen_bpp);
        }
    } else {
        wallpaper_invalidate_blur_cache();
    }
}

void wm_theme_init(void) {
    /* Phase 3 default preference: Neko Basic with default glass. */
    g_pref_tier = WM_THEME_NEKO_BASIC;
    g_active_tier = WM_THEME_NEKO_BASIC;
    g_glass_customized = 0;
    g_custom_glass_color = WM_THEME_NEKO_GLASS_COLOR;
    g_custom_glass_opacity = WM_THEME_BASIC_GLASS_OPACITY;
    g_last_bpp = 32;
    g_last_safe = 0;
    wm_theme_get_metrics(g_pref_tier, &g_theme);
}

void wm_theme_set_tier(wm_theme_tier_t tier) {
    if (!tier_valid(tier)) tier = WM_THEME_NEKO_BASIC;
    g_pref_tier = tier;
    wm_theme_negotiate(g_last_bpp, g_last_safe);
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
    wm_theme_negotiate(g_last_bpp, g_last_safe);
}

void wm_theme_set_glass(uint32_t color, uint8_t opacity) {
    g_custom_glass_color = color & 0x00FFFFFFu;
    g_custom_glass_opacity = opacity > 100u ? 100u : opacity;
    g_glass_customized = 1;
    apply_active_metrics(g_active_tier);
}

void wm_theme_reset_glass(void) {
    g_glass_customized = 0;
    wm_theme_negotiate(g_last_bpp, g_last_safe);
}
