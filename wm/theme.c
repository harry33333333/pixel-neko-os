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
#include "settings.h"
#include "image_dec.h"
#include "vfs.h"
#include "wm.h"
#include "ui_compat.h"
#include "log.h"
#include "string.h"
#include "limine.h"
#include "gfx_accel.h"
#include "compositor_gpu.h"

#if defined(__has_include)
#if __has_include("sys_sound.h")
#include "sys_sound.h"
#define WM_THEME_HAVE_SYS_SOUND_H 1
#endif
#endif
#ifndef WM_THEME_HAVE_SYS_SOUND_H
void sys_sound_on_theme_commit(const pxe_theme_desc_t* desc);
void sys_sound_on_first_frame(void);
void sys_sound_poll(void);
#endif

extern volatile int g_shutting_down;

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
static uint8_t g_pref_font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
static int g_boot_applied = 0;
static int g_boot_sound_pending = 0;
static pxe_theme_desc_t g_active_desc;
static char g_active_path[256];
static int g_active_desc_valid = 0;

/* Preview/commit/revert session state (§5.5). */
static int g_session_active = 0;
static uint32_t g_session_owner = 0;
static pxe_theme_desc_t g_session_revert_desc;
static char g_session_revert_path[256];
static uint32_t g_theme_revision = 1;

uint32_t wm_theme_get_revision(void) {
    return g_theme_revision;
}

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
    .corner_radius   = 8,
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

static void apply_font_aa_pref(int bpp) {
    if (g_pref_font_aa == PXE_FONT_AA_BITMAP) {
        font_ttf_set_aa_mode(FONT_AA_BITMAP);
        font_ttf_set_legacy_override(0);
        return;
    }
    font_ttf_set_legacy_override(1);
    font_aa_mode_t mode;
    if (bpp <= 8) {
        mode = FONT_AA_BITMAP;
    } else if (bpp < 24) {
        mode = FONT_AA_GRAYSCALE;
    } else if (g_pref_font_aa == PXE_FONT_AA_GRAYSCALE) {
        mode = FONT_AA_GRAYSCALE;
    } else if (g_pref_font_aa == PXE_FONT_AA_CLEARTYPE_BGR) {
        mode = FONT_AA_CLEARTYPE_BGR;
    } else {
        mode = FONT_AA_CLEARTYPE_RGB;
    }
    font_ttf_set_aa_mode(mode);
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
        /* Tier 2 requires 32bpp, non-safe/installer, a self-tested GPU DWM
         * backend advertising realtime blur (not faulted) and a ready GPU
         * compositor.  Otherwise keep the Crystal preference and render
         * Tier 1 (Basic) until a capable GPU is available. */
        int gpu_ok = (bpp == 32) && !g_last_safe &&
                     ((gfx_accel_get_dwm_caps() & PDV_GFX_CAP_DWM_BLUR) != 0u) &&
                     !gfx_accel_dwm_has_faulted() &&
                     wm_gpu_compositor_is_ready();
        active = gpu_ok ? WM_THEME_NEKO_CRYSTAL : WM_THEME_NEKO_BASIC;
    } else {
        active = WM_THEME_NEKO_BASIC;
    }

    apply_active_metrics(active);
    g_theme_revision++;
    if (active != WM_THEME_NEKO_CRYSTAL) {
        /* Leaving Tier 2 frees the GPU redirected surfaces. */
        wm_gpu_compositor_suspend();
    }

    /* Font AA mode follows the theme preference: 24/32bpp truecolour uses
     * the requested ClearType/gray mode, 16bpp falls back to grayscale AA,
     * bitmap themes disable the legacy TTF override. */
    apply_font_aa_pref(bpp);

    if (g_theme.glass) {
        /* Entering Neko Basic/Crystal refreshes the offline wallpaper blur
         * cache immediately (no-op for solid backgrounds or low memory). */
        if (screen_w > 0 && screen_h > 0 && screen_bpp >= 16) {
            (void)wallpaper_ensure_blur_cache(screen_w, screen_h, screen_bpp);
        }
    } else {
        wallpaper_invalidate_blur_cache();
    }
}

void wm_theme_gpu_fault_fallback(void) {
    /* Hot-degrade to Tier 1 Neko Basic while preserving the Crystal
     * preference; the GPU compositor has already set its sticky failed flag
     * (and the driver reports has_faulted on real 3D faults), so this
     * renegotiation selects Basic. */
    wm_theme_negotiate(g_last_bpp, g_last_safe);
    if (g_active_tier == WM_THEME_NEKO_CRYSTAL) {
        apply_active_metrics(WM_THEME_NEKO_BASIC);
        apply_font_aa_pref(g_last_bpp);
        g_theme_revision++;
    }
    if (screen_w > 0 && screen_h > 0 && screen_bpp >= 16) {
        (void)wallpaper_ensure_blur_cache(screen_w, screen_h, screen_bpp);
    }
    wm_request_desktop_redraw();
}

void wm_theme_init(void) {
    if (!g_boot_applied) {
        /* Default preference: Neko Basic with default glass. */
        g_pref_tier = WM_THEME_NEKO_BASIC;
        g_active_tier = WM_THEME_NEKO_BASIC;
        g_glass_customized = 1;
        g_custom_glass_color = WM_THEME_NEKO_GLASS_COLOR;
        g_custom_glass_opacity = WM_THEME_BASIC_GLASS_OPACITY;
        g_pref_font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
        wm_theme_get_metrics(g_pref_tier, &g_theme);
    }
    g_last_bpp = 32;
    g_last_safe = 0;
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

/* =========================================================================
 * Phase 4: built-in themes, descriptor validation, apply & session control
 * ========================================================================= */

void wm_theme_set_font_aa(uint8_t font_aa) {
    if (font_aa > PXE_FONT_AA_CLEARTYPE_BGR) font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
    g_pref_font_aa = font_aa;
    apply_font_aa_pref(g_last_bpp);
}

uint8_t wm_theme_get_font_aa(void) {
    return g_pref_font_aa;
}

static void theme_copy(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (src) {
        while (src[i] && i + 1 < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static int theme_str_terminated(const char* s, size_t cap) {
    for (size_t i = 0; i < cap; i++) {
        if (s[i] == '\0') return 1;
    }
    return 0;
}

int wm_theme_desc_validate(const pxe_theme_desc_t* desc) {
    if (!desc) return 0;
    if (desc->size != (uint16_t)sizeof(pxe_theme_desc_t) ||
        desc->version != PXE_THEME_DESC_VERSION) {
        return 0;
    }
    if (desc->tier > PXE_THEME_TIER_NEKO_CRYSTAL ||
        desc->font_aa > PXE_FONT_AA_CLEARTYPE_BGR ||
        desc->glass_opacity > 100u ||
        desc->desktop_mode > PXE_DESKTOP_MODE_WALLPAPER ||
        desc->wallpaper_mode > 4u ||
        desc->sound_scheme > PXE_SOUND_SILENT ||
        desc->sound_volume > 100u) {
        return 0;
    }
    if ((desc->glass_color & 0xFF000000u) != 0u ||
        (desc->desktop_color & 0xFF000000u) != 0u) {
        return 0;
    }
    if (!theme_str_terminated(desc->wallpaper_path, sizeof(desc->wallpaper_path)) ||
        !theme_str_terminated(desc->startup_wav, sizeof(desc->startup_wav)) ||
        !theme_str_terminated(desc->shutdown_wav, sizeof(desc->shutdown_wav)) ||
        !theme_str_terminated(desc->theme_name, sizeof(desc->theme_name)) ||
        desc->theme_name[0] == '\0') {
        return 0;
    }
    return 1;
}

int wm_theme_safe_mode_requested(void) {
    extern volatile struct limine_kernel_file_request kernel_file_request;
    if (!kernel_file_request.response ||
        !kernel_file_request.response->kernel_file ||
        !kernel_file_request.response->kernel_file->cmdline) {
        return 0;
    }
    const char* cmd = kernel_file_request.response->kernel_file->cmdline;
    const char* needle = "safe_mode=1";
    size_t nlen = strlen(needle);
    for (size_t i = 0; cmd[i]; i++) {
        if (strncmp(cmd + i, needle, nlen) == 0) return 1;
    }
    return 0;
}

int wm_theme_find_system_drive(void) {
    char drv = settings_get_active_drive();
    if (drv) return (int)(unsigned char)drv;
    return 0;
}

static const char* const k_builtin_filenames[WM_THEME_BUILTIN_COUNT] = {
    "Neko Crystal.pth",
    "Neko Basic.pth",
    "Classic.pth",
};

static const char* const k_builtin_texts[WM_THEME_BUILTIN_COUNT] = {
    "; Pixel Neko OS Theme\n"
    "[theme]\n"
    "format=1\n"
    "name=Neko Crystal\n"
    "name_zh=Neko \xe6\xb0\xb4\xe6\x99\xb6\n"
    "author=Virtual_Desktop\n"
    "builtin=1\n"
    "\n"
    "[visual]\n"
    "tier=crystal\n"
    "glass_color=#F4EEF8\n"
    "glass_opacity=50\n"
    "font_aa=cleartype_rgb\n"
    "\n"
    "[desktop]\n"
    "mode=wallpaper\n"
    "wallpaper=%SYSTEM%\\wallpapers\\neko_aurora.png\n"
    "wallpaper_mode=fill\n"
    "color=#C8D8F0\n"
    "\n"
    "[sounds]\n"
    "scheme=wav\n"
    "startup=%SYSTEM%\\sounds\\startup.wav\n"
    "shutdown=%SYSTEM%\\sounds\\shutdown.wav\n"
    "volume=80\n",
    "; Pixel Neko OS Theme\n"
    "[theme]\n"
    "format=1\n"
    "name=Neko Basic\n"
    "name_zh=Neko \xe5\x9f\xba\xe7\xa1\x80\n"
    "author=Virtual_Desktop\n"
    "builtin=1\n"
    "\n"
    "[visual]\n"
    "tier=basic\n"
    "glass_color=#F4EEF8\n"
    "glass_opacity=55\n"
    "font_aa=cleartype_rgb\n"
    "\n"
    "[desktop]\n"
    "mode=wallpaper\n"
    "wallpaper=%SYSTEM%\\wallpapers\\neko_aurora.png\n"
    "wallpaper_mode=fill\n"
    "color=#C8D8F0\n"
    "\n"
    "[sounds]\n"
    "scheme=wav\n"
    "startup=%SYSTEM%\\sounds\\startup.wav\n"
    "shutdown=%SYSTEM%\\sounds\\shutdown.wav\n"
    "volume=80\n",
    "; Pixel Neko OS Theme\n"
    "[theme]\n"
    "format=1\n"
    "name=Classic\n"
    "name_zh=\xe7\xbb\x8f\xe5\x85\xb8\n"
    "author=Virtual_Desktop\n"
    "builtin=1\n"
    "\n"
    "[visual]\n"
    "tier=classic\n"
    "font_aa=bitmap\n"
    "\n"
    "[desktop]\n"
    "mode=color\n"
    "color=#A8A8A8\n"
    "\n"
    "[sounds]\n"
    "scheme=wav\n"
    "startup=%SYSTEM%\\sounds\\startup.wav\n"
    "shutdown=%SYSTEM%\\sounds\\shutdown.wav\n"
    "volume=80\n",
};

const char* wm_theme_builtin_filename(int index) {
    if (index < 0 || index >= WM_THEME_BUILTIN_COUNT) return "";
    return k_builtin_filenames[index];
}

const char* wm_theme_builtin_text(int index) {
    if (index < 0 || index >= WM_THEME_BUILTIN_COUNT) return "";
    return k_builtin_texts[index];
}

static void theme_make_system_path(char drive, const char* suffix, char* out, size_t cap) {
    size_t i = 0;
    if (!out || cap == 0) return;
    out[i++] = drive ? drive : 'C';
    if (i + 1 < cap) out[i++] = ':';
    if (suffix) {
        for (size_t k = 0; suffix[k] && i + 1 < cap; k++) out[i++] = suffix[k];
    }
    out[i] = '\0';
}

void wm_theme_builtin_desc(int index, pxe_theme_desc_t* out) {
    if (!out) return;
    if (index < 0 || index >= WM_THEME_BUILTIN_COUNT) index = 1;
    memset(out, 0, sizeof(*out));
    out->size = (uint16_t)sizeof(*out);
    out->version = PXE_THEME_DESC_VERSION;
    char drive = (char)wm_theme_find_system_drive();
    if (!drive) drive = 'C';
    switch (index) {
        case 0:
            out->tier = PXE_THEME_TIER_NEKO_CRYSTAL;
            out->font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
            out->glass_opacity = 50u;
            out->desktop_mode = PXE_DESKTOP_MODE_WALLPAPER;
            theme_copy(out->theme_name, sizeof(out->theme_name), "Neko Crystal");
            break;
        case 2:
            out->tier = PXE_THEME_TIER_CLASSIC;
            out->font_aa = PXE_FONT_AA_BITMAP;
            out->glass_opacity = 55u;
            out->desktop_mode = PXE_DESKTOP_MODE_COLOR;
            theme_copy(out->theme_name, sizeof(out->theme_name), "Classic");
            break;
        default:
            out->tier = PXE_THEME_TIER_NEKO_BASIC;
            out->font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
            out->glass_opacity = 55u;
            out->desktop_mode = PXE_DESKTOP_MODE_WALLPAPER;
            theme_copy(out->theme_name, sizeof(out->theme_name), "Neko Basic");
            break;
    }
    out->glass_color = WM_THEME_NEKO_GLASS_COLOR;
    out->desktop_color = (out->tier == PXE_THEME_TIER_CLASSIC)
                             ? WM_DESKTOP_COLOR_DEFAULT : 0x00C8D8F0u;
    out->wallpaper_mode = 0u; /* Fill */
    out->sound_scheme = PXE_SOUND_WAV;
    out->sound_volume = 80u;
    if (out->desktop_mode == PXE_DESKTOP_MODE_WALLPAPER) {
        theme_make_system_path(drive, "\\system\\wallpapers\\neko_aurora.png",
                               out->wallpaper_path, sizeof(out->wallpaper_path));
    }
    theme_make_system_path(drive, "\\system\\sounds\\startup.wav",
                           out->startup_wav, sizeof(out->startup_wav));
    theme_make_system_path(drive, "\\system\\sounds\\shutdown.wav",
                           out->shutdown_wav, sizeof(out->shutdown_wav));
}

static int theme_match_system_token(const char* p) {
    static const char k_tok[] = "%SYSTEM%";
    for (int i = 0; i < 8; i++) {
        char c = p[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c != k_tok[i]) return 0;
    }
    return 1;
}

static int theme_is_system_subpath(const char* p) {
    if (!p || !p[0] || p[1] != ':') return 0;
    static const char k_sys[] = "\\system\\";
    for (int i = 0; k_sys[i]; i++) {
        char c = p[2 + i];
        if (c == '/') c = '\\';
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != k_sys[i]) return 0;
    }
    return 1;
}

static void theme_resolve_path(const char* in, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!in || !in[0]) return;
    char drive = (char)wm_theme_find_system_drive();
    if (!drive) drive = 'C';
    if (theme_match_system_token(in)) {
        size_t i = 0;
        out[i++] = drive;
        if (i + 1 < cap) out[i++] = ':';
        const char* sys = "\\system";
        for (size_t k = 0; sys[k] && i + 1 < cap; k++) out[i++] = sys[k];
        for (size_t k = 8; in[k] && i + 1 < cap; k++) {
            out[i++] = (in[k] == '/') ? '\\' : in[k];
        }
        out[i] = '\0';
        return;
    }
    if (in[1] == ':') {
        theme_copy(out, cap, in);
        /* If a \system\... asset points to another drive letter (e.g. C: while
         * running Live CD on D:) and doesn't exist there, remap to the active
         * system partition when present. */
        if (theme_is_system_subpath(out)) {
            char cur = out[0];
            if (cur >= 'a' && cur <= 'z') cur = (char)(cur - 'a' + 'A');
            if (cur != drive) {
                vfs_dirent_t ent;
                if (vfs_find_file(out, &ent) != VFS_OK || ent.is_dir) {
                    char alt[256];
                    alt[0] = drive;
                    alt[1] = ':';
                    theme_copy(alt + 2, sizeof(alt) - 2, out + 2);
                    if (vfs_find_file(alt, &ent) == VFS_OK && !ent.is_dir) {
                        theme_copy(out, cap, alt);
                    }
                }
            }
        }
        return;
    }
    size_t i = 0;
    out[i++] = drive;
    if (i + 1 < cap) out[i++] = ':';
    for (size_t k = 0; in[k] && i + 1 < cap; k++) out[i++] = in[k];
    out[i] = '\0';
}

static int apply_wallpaper_desc(const pxe_theme_desc_t* desc) {
    char path[256];
    theme_resolve_path(desc->wallpaper_path, path, sizeof(path));
    if (desc->desktop_mode != PXE_DESKTOP_MODE_WALLPAPER || !path[0]) {
        wallpaper_clear();
        settings_clear_wallpaper();
        settings_set_desktop_color(desc->desktop_color & 0x00FFFFFFu);
        return 0;
    }
    image_t img;
    image_init(&img);
    char err[64];
    err[0] = '\0';
    if (image_load_from_file(path, &img, err, sizeof(err)) != 0) {
        log_printf("[THEME] wallpaper missing or decode failed: %s (%s); fallback #A8A8A8\n",
                   path, err[0] ? err : "unknown");
        image_free(&img);
        wallpaper_clear();
        settings_clear_wallpaper();
        settings_set_desktop_color(WM_DESKTOP_COLOR_DEFAULT);
        return -1;
    }
    wallpaper_mode_t mode = (desc->wallpaper_mode <= WP_MODE_CENTER)
                                ? (wallpaper_mode_t)desc->wallpaper_mode
                                : WP_MODE_FILL;
    int rc = wallpaper_set_image(&img, mode);
    image_free(&img);
    if (rc != 0) {
        log_printf("[THEME] wallpaper allocation failed: %s; fallback #A8A8A8\n", path);
        wallpaper_clear();
        settings_clear_wallpaper();
        settings_set_desktop_color(WM_DESKTOP_COLOR_DEFAULT);
        return -1;
    }
    settings_set_desktop_color(desc->desktop_color & 0x00FFFFFFu);
    settings_set_wallpaper(path, mode);
    return 0;
}

int wm_theme_apply_desc(const pxe_theme_desc_t* desc, const char* theme_path) {
    if (!desc || !wm_theme_desc_validate(desc)) return PXE_THEME_RC_ERR_INVALID;
    int safe = (ui_install_mode_requested() || wm_theme_safe_mode_requested()) ? 1 : 0;
    int bpp = screen_bpp;

    /* 1. Prepare wallpaper / solid background before switching metrics. */
    pxe_theme_desc_t resolved = *desc;
    if (resolved.desktop_mode == PXE_DESKTOP_MODE_WALLPAPER && resolved.wallpaper_path[0]) {
        char wp_res[256];
        theme_resolve_path(resolved.wallpaper_path, wp_res, sizeof(wp_res));
        theme_copy(resolved.wallpaper_path, sizeof(resolved.wallpaper_path), wp_res);
    }
    if (resolved.startup_wav[0]) {
        char sw_res[256];
        theme_resolve_path(resolved.startup_wav, sw_res, sizeof(sw_res));
        theme_copy(resolved.startup_wav, sizeof(resolved.startup_wav), sw_res);
    }
    if (resolved.shutdown_wav[0]) {
        char dw_res[256];
        theme_resolve_path(resolved.shutdown_wav, dw_res, sizeof(dw_res));
        theme_copy(resolved.shutdown_wav, sizeof(resolved.shutdown_wav), dw_res);
    }
    (void)apply_wallpaper_desc(&resolved);

    /* 2. Atomically switch metrics, tier preference, glass & font AA. */
    g_pref_font_aa = (resolved.font_aa <= PXE_FONT_AA_CLEARTYPE_BGR)
                         ? resolved.font_aa : PXE_FONT_AA_CLEARTYPE_RGB;
    g_custom_glass_color = resolved.glass_color & 0x00FFFFFFu;
    g_custom_glass_opacity = resolved.glass_opacity > 100u ? 100u : resolved.glass_opacity;
    g_glass_customized = 1;
    g_pref_tier = (wm_theme_tier_t)resolved.tier;
    wm_theme_negotiate(bpp, safe);

    g_active_desc = resolved;
    g_active_desc_valid = 1;
    theme_copy(g_active_path, sizeof(g_active_path), theme_path ? theme_path : "");
    g_theme_revision++;

    int rc = PXE_THEME_RC_OK;
    if (resolved.tier == PXE_THEME_TIER_NEKO_CRYSTAL &&
        wm_theme_get_active_tier() != WM_THEME_NEKO_CRYSTAL) {
        rc = PXE_THEME_RC_CRYSTAL_UNAVAILABLE;
    }
    wm_request_desktop_redraw();
    return rc;
}

int wm_theme_boot_apply_desc(const pxe_theme_desc_t* desc, const char* theme_path) {
    int rc = wm_theme_apply_desc(desc, theme_path);
    if (rc < 0) {
        pxe_theme_desc_t def;
        wm_theme_builtin_desc(1, &def);
        char path[256];
        char drive = (char)wm_theme_find_system_drive();
        if (!drive) drive = 'C';
        char suffix[128];
        int n = 0;
        const char* pre = "\\system\\themes\\";
        const char* fn = wm_theme_builtin_filename(1);
        for (int i = 0; pre[i]; i++) suffix[n++] = pre[i];
        for (int i = 0; fn[i]; i++) suffix[n++] = fn[i];
        suffix[n] = '\0';
        theme_make_system_path(drive, suffix, path, sizeof(path));
        rc = wm_theme_apply_desc(&def, path);
    }
    g_boot_applied = 1;
    g_boot_sound_pending = 1;
    return rc;
}

int wm_theme_boot_was_applied(void) {
    return g_boot_applied;
}

void wm_theme_boot_note_committed(const pxe_theme_desc_t* desc, const char* theme_path) {
    if (desc && wm_theme_desc_validate(desc)) {
        g_active_desc = *desc;
        g_active_desc_valid = 1;
    }
    theme_copy(g_active_path, sizeof(g_active_path), theme_path ? theme_path : "");
}

void wm_theme_boot_commit_sound(void) {
    if (!g_boot_sound_pending) return;
    g_boot_sound_pending = 0;
    if (g_active_desc_valid) {
        sys_sound_on_theme_commit(&g_active_desc);
    }
}

/* ---- Session / persistence helpers ---- */

static int persist_committed(const pxe_theme_desc_t* desc, const char* theme_path) {
    settings_set_committed_theme(desc, theme_path);
    if (settings_is_system_readonly() || !settings_storage_available()) {
        return PXE_THEME_RC_READONLY_FALLBACK;
    }
    if (!settings_save()) {
        log_printf("[THEME] failed to persist committed theme to PIXEL.pse\n");
        return PXE_THEME_RC_READONLY_FALLBACK;
    }
    return PXE_THEME_RC_OK;
}

static int combine_rc(int crystal_rc, int persist_rc) {
    if (crystal_rc == PXE_THEME_RC_CRYSTAL_UNAVAILABLE) {
        return PXE_THEME_RC_CRYSTAL_UNAVAILABLE;
    }
    return persist_rc;
}

/* Field-wise descriptor equality (ignores the 4 alignment padding bytes
 * between shutdown_wav and theme_name). */
static int theme_desc_same(const pxe_theme_desc_t* a, const pxe_theme_desc_t* b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    if (a->size != b->size || a->version != b->version ||
        a->tier != b->tier || a->font_aa != b->font_aa ||
        a->glass_opacity != b->glass_opacity ||
        a->desktop_mode != b->desktop_mode ||
        a->glass_color != b->glass_color ||
        a->desktop_color != b->desktop_color ||
        a->wallpaper_mode != b->wallpaper_mode ||
        a->sound_scheme != b->sound_scheme ||
        a->sound_volume != b->sound_volume ||
        a->reserved0 != b->reserved0) {
        return 0;
    }
    return strcmp(a->wallpaper_path, b->wallpaper_path) == 0 &&
           strcmp(a->startup_wav, b->startup_wav) == 0 &&
           strcmp(a->shutdown_wav, b->shutdown_wav) == 0 &&
           strcmp(a->theme_name, b->theme_name) == 0;
}

int wm_theme_session_begin(uint32_t owner_pid) {
    if (g_shutting_down) return PXE_THEME_RC_ERR_SHUTDOWN;
    if (g_session_active) {
        if (g_session_owner != owner_pid) return PXE_THEME_RC_ERR_BUSY;
        return PXE_THEME_RC_OK;
    }
    if (g_active_desc_valid) {
        g_session_revert_desc = g_active_desc;
    } else {
        const pxe_theme_desc_t* committed = settings_get_committed_theme();
        if (committed && wm_theme_desc_validate(committed)) {
            g_session_revert_desc = *committed;
        } else {
            wm_theme_builtin_desc(1, &g_session_revert_desc);
        }
    }
    theme_copy(g_session_revert_path, sizeof(g_session_revert_path),
               g_active_path[0] ? g_active_path : settings_get_theme_path());
    g_session_owner = owner_pid;
    g_session_active = 1;
    return PXE_THEME_RC_OK;
}

int wm_theme_session_set(uint32_t owner_pid, const pxe_theme_desc_t* desc,
                         const char* theme_path) {
    if (g_shutting_down) return PXE_THEME_RC_ERR_SHUTDOWN;
    if (!desc || !wm_theme_desc_validate(desc)) return PXE_THEME_RC_ERR_INVALID;
    if (!g_session_active) return PXE_THEME_RC_ERR_NO_SESSION;
    if (g_session_owner != owner_pid) return PXE_THEME_RC_ERR_BUSY;
    int rc = wm_theme_apply_desc(desc, theme_path && theme_path[0] ? theme_path : g_active_path);
    return rc;
}

int wm_theme_session_commit(uint32_t owner_pid, const pxe_theme_desc_t* desc,
                            const char* theme_path) {
    if (g_shutting_down) return PXE_THEME_RC_ERR_SHUTDOWN;
    if (!g_session_active) return PXE_THEME_RC_ERR_NO_SESSION;
    if (g_session_owner != owner_pid) return PXE_THEME_RC_ERR_BUSY;
    const pxe_theme_desc_t* target = g_active_desc_valid ? &g_active_desc : desc;
    if (desc) {
        if (!wm_theme_desc_validate(desc)) return PXE_THEME_RC_ERR_INVALID;
        if (!theme_desc_same(desc, &g_active_desc) ||
            (theme_path && strcmp(theme_path, g_active_path) != 0)) {
            int arc = wm_theme_apply_desc(desc, theme_path);
            if (arc < 0) return arc;
        }
        target = g_active_desc_valid ? &g_active_desc : desc;
    }
    if (!target || !wm_theme_desc_validate(target)) return PXE_THEME_RC_ERR_INVALID;
    char path[256];
    if (theme_path && theme_path[0]) theme_copy(path, sizeof(path), theme_path);
    else theme_copy(path, sizeof(path), g_active_path[0] ? g_active_path : settings_get_theme_path());
    int crystal_rc = (target->tier == PXE_THEME_TIER_NEKO_CRYSTAL &&
                      wm_theme_get_active_tier() != WM_THEME_NEKO_CRYSTAL)
                         ? PXE_THEME_RC_CRYSTAL_UNAVAILABLE : PXE_THEME_RC_OK;
    int persist_rc = persist_committed(target, path);
    g_active_desc = *target;
    g_active_desc_valid = 1;
    theme_copy(g_active_path, sizeof(g_active_path), path);
    g_session_active = 0;
    g_session_owner = 0;
    sys_sound_on_theme_commit(&g_active_desc);
    return combine_rc(crystal_rc, persist_rc);
}

static int session_revert_impl(uint32_t owner_pid, int check_owner) {
    if (!g_session_active) return PXE_THEME_RC_ERR_NO_SESSION;
    if (check_owner && g_session_owner != owner_pid) return PXE_THEME_RC_ERR_BUSY;
    pxe_theme_desc_t desc = g_session_revert_desc;
    char path[256];
    theme_copy(path, sizeof(path), g_session_revert_path);
    g_session_active = 0;
    g_session_owner = 0;
    (void)wm_theme_apply_desc(&desc, path);
    /* Revert only restores visuals; sound preload was never touched by
     * previews and persistence was never written. */
    return PXE_THEME_RC_OK;
}

int wm_theme_session_revert(uint32_t owner_pid) {
    if (g_shutting_down) return PXE_THEME_RC_ERR_SHUTDOWN;
    return session_revert_impl(owner_pid, 1);
}

int wm_theme_session_apply(uint32_t owner_pid, const pxe_theme_desc_t* desc,
                           const char* theme_path) {
    if (g_shutting_down) return PXE_THEME_RC_ERR_SHUTDOWN;
    if (!desc || !wm_theme_desc_validate(desc)) return PXE_THEME_RC_ERR_INVALID;
    if (g_session_active && g_session_owner != owner_pid) return PXE_THEME_RC_ERR_BUSY;
    int crystal_rc = wm_theme_apply_desc(desc, theme_path);
    if (crystal_rc < 0) return crystal_rc;
    char path[256];
    theme_copy(path, sizeof(path), theme_path ? theme_path : "");
    int persist_rc = persist_committed(&g_active_desc, path);
    theme_copy(g_active_path, sizeof(g_active_path), path);
    g_session_active = 0;
    g_session_owner = 0;
    sys_sound_on_theme_commit(&g_active_desc);
    return combine_rc(crystal_rc, persist_rc);
}

void wm_theme_sync_external_wallpaper(const char* path, uint8_t active,
                                      uint8_t mode) {
    pxe_theme_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    if (g_active_desc_valid) {
        desc = g_active_desc;
    } else {
        const pxe_theme_desc_t* committed = settings_get_committed_theme();
        if (committed && wm_theme_desc_validate(committed)) {
            desc = *committed;
        } else {
            wm_theme_builtin_desc(1, &desc);
        }
    }

    if (active) {
        desc.desktop_mode = PXE_DESKTOP_MODE_WALLPAPER;
        desc.wallpaper_mode = (mode <= WP_MODE_CENTER) ? mode : WP_MODE_FILL;
        if (path && path[0]) {
            char resolved[256];
            theme_resolve_path(path, resolved, sizeof(resolved));
            theme_copy(desc.wallpaper_path, sizeof(desc.wallpaper_path), resolved);
        }
    } else {
        desc.desktop_mode = PXE_DESKTOP_MODE_COLOR;
        desc.wallpaper_path[0] = '\0';
        desc.desktop_color = settings_get_desktop_color() & 0x00FFFFFFu;
    }

    g_active_desc = desc;
    g_active_desc_valid = 1;
    /* Clear theme_path since desktop background was customized outside a .pth preset,
     * keeping it updated in memory (and persisted in local mode). */
    g_active_path[0] = '\0';
    settings_set_committed_theme(&desc, "");
    if (!settings_is_system_readonly() && settings_storage_available()) {
        (void)settings_save();
    }

    wallpaper_invalidate_blur_cache();
    if (g_theme.glass && screen_w > 0 && screen_h > 0 && screen_bpp >= 16) {
        (void)wallpaper_ensure_blur_cache(screen_w, screen_h, screen_bpp);
    }
    g_theme_revision++;
    wm_request_desktop_redraw();
}

void wm_theme_session_on_process_exit(uint32_t pid) {
    if (pid == 0) return;
    if (g_session_active && g_session_owner == pid) {
        if (g_shutting_down) {
            /* Powering off: previews were never persisted, so no disk work. */
            g_session_active = 0;
            g_session_owner = 0;
            return;
        }
        log_printf("[THEME] owner PID %u exited; auto-reverting preview theme\n", pid);
        (void)session_revert_impl(pid, 0);
    }
}

void wm_theme_session_get_current(pxe_theme_desc_t* out_desc, char* out_path,
                                  uint32_t out_path_cap) {
    pxe_theme_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    const pxe_theme_desc_t* committed = settings_get_committed_theme();
    if (committed && wm_theme_desc_validate(committed)) {
        desc = *committed;
    } else if (g_active_desc_valid) {
        desc = g_active_desc;
    } else {
        wm_theme_builtin_desc(1, &desc);
    }
    if (out_desc) *out_desc = desc;
    if (out_path && out_path_cap > 0) {
        const char* p = settings_get_theme_path();
        if (!p || !p[0]) p = g_active_path;
        if (!p || !p[0]) {
            char drive = (char)wm_theme_find_system_drive();
            if (!drive) drive = 'C';
            char suffix[128];
            int n = 0;
            const char* pre = "\\system\\themes\\";
            const char* fn = wm_theme_builtin_filename(1);
            for (int i = 0; pre[i]; i++) suffix[n++] = pre[i];
            for (int i = 0; fn[i]; i++) suffix[n++] = fn[i];
            suffix[n] = '\0';
            theme_make_system_path(drive, suffix, out_path, out_path_cap);
        } else {
            theme_copy(out_path, out_path_cap, p);
        }
    }
}

/* Minimal serializer used for legacy migration .pth generation (kernel does
 * not parse text; this only writes a valid §5.3 file). Returns length or -1. */
static void ser_append(char* out, int cap, int* pos, const char* s) {
    if (!s) return;
    while (*s && *pos < cap - 1) out[(*pos)++] = *s++;
    out[*pos] = '\0';
}

static void ser_append_uint(char* out, int cap, int* pos, unsigned int v) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && n < 12);
    while (n > 0 && *pos < cap - 1) out[(*pos)++] = tmp[--n];
    out[*pos] = '\0';
}

static void ser_append_hex(char* out, int cap, int* pos, uint32_t rgb) {
    static const char hex[] = "0123456789ABCDEF";
    ser_append(out, cap, pos, "#");
    char tmp[7];
    tmp[0] = hex[(rgb >> 20) & 0xF];
    tmp[1] = hex[(rgb >> 16) & 0xF];
    tmp[2] = hex[(rgb >> 12) & 0xF];
    tmp[3] = hex[(rgb >> 8) & 0xF];
    tmp[4] = hex[(rgb >> 4) & 0xF];
    tmp[5] = hex[rgb & 0xF];
    tmp[6] = '\0';
    ser_append(out, cap, pos, tmp);
}

static void ser_append_path(char* out, int cap, int* pos, const char* path,
                            char drive) {
    if (!path || !path[0]) return;
    if (drive && path[0] == drive && path[1] == ':' &&
        strncmp(path + 2, "\\system", 7) == 0) {
        ser_append(out, cap, pos, "%SYSTEM%");
        ser_append(out, cap, pos, path + 9);
    } else {
        ser_append(out, cap, pos, path);
    }
}

int wm_theme_serialize_desc(const pxe_theme_desc_t* desc, char drive,
                            char* out, int cap) {
    if (!out || cap < 16) return -1;
    int pos = 0;
    out[0] = '\0';
    char d = drive ? drive : (char)wm_theme_find_system_drive();
    ser_append(out, cap, &pos, "; Pixel Neko OS Theme\n[theme]\nformat=1\n");
    ser_append(out, cap, &pos, "name=");
    ser_append(out, cap, &pos, desc->theme_name);
    ser_append(out, cap, &pos, "\nname_zh=");
    ser_append(out, cap, &pos, desc->theme_name);
    ser_append(out, cap, &pos, "\nauthor=Virtual_Desktop\nbuiltin=0\n[visual]\ntier=");
    ser_append(out, cap, &pos, desc->tier == PXE_THEME_TIER_NEKO_CRYSTAL ? "crystal" :
                                    desc->tier == PXE_THEME_TIER_NEKO_BASIC ? "basic" : "classic");
    ser_append(out, cap, &pos, "\nglass_color=");
    ser_append_hex(out, cap, &pos, desc->glass_color & 0x00FFFFFFu);
    ser_append(out, cap, &pos, "\nglass_opacity=");
    ser_append_uint(out, cap, &pos, desc->glass_opacity);
    ser_append(out, cap, &pos, "\nfont_aa=");
    ser_append(out, cap, &pos, desc->font_aa == PXE_FONT_AA_BITMAP ? "bitmap" :
                                    desc->font_aa == PXE_FONT_AA_GRAYSCALE ? "grayscale" :
                                    desc->font_aa == PXE_FONT_AA_CLEARTYPE_BGR ? "cleartype_bgr" : "cleartype_rgb");
    ser_append(out, cap, &pos, "\n[desktop]\nmode=");
    ser_append(out, cap, &pos, desc->desktop_mode == PXE_DESKTOP_MODE_WALLPAPER ? "wallpaper" : "color");
    ser_append(out, cap, &pos, "\nwallpaper=");
    ser_append_path(out, cap, &pos, desc->wallpaper_path, d);
    ser_append(out, cap, &pos, "\nwallpaper_mode=");
    static const char* const modes[5] = { "fill", "fit", "stretch", "tile", "center" };
    ser_append(out, cap, &pos, desc->wallpaper_mode <= 4u ? modes[desc->wallpaper_mode] : "fill");
    ser_append(out, cap, &pos, "\ncolor=");
    ser_append_hex(out, cap, &pos, desc->desktop_color & 0x00FFFFFFu);
    ser_append(out, cap, &pos, "\n[sounds]\nscheme=");
    ser_append(out, cap, &pos, desc->sound_scheme == PXE_SOUND_BEEPER ? "beeper" :
                                    desc->sound_scheme == PXE_SOUND_SILENT ? "silent" : "wav");
    ser_append(out, cap, &pos, "\nstartup=");
    ser_append_path(out, cap, &pos, desc->startup_wav, d);
    ser_append(out, cap, &pos, "\nshutdown=");
    ser_append_path(out, cap, &pos, desc->shutdown_wav, d);
    ser_append(out, cap, &pos, "\nvolume=");
    ser_append_uint(out, cap, &pos, desc->sound_volume);
    ser_append(out, cap, &pos, "\n");
    return pos;
}
