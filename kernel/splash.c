#include "splash.h"
#include "boot_framebuffer.h"
#include "gfx_accel.h"
#include "port.h"
#include "timer.h"
#include "ui_compat.h"
#include <stdbool.h>
#include <stdint.h>

#define NEKO_LOGO_W 28
#define NEKO_LOGO_H 24

/* Minimalist solid-white Pixel Neko silhouette (macOS boot style) */
static const char* const k_neko_logo[NEKO_LOGO_H] = {
    "   ##                  ##   ",
    "  ####                ####  ",
    "  #####              #####  ",
    "  ######            ######  ",
    "  #######          #######  ",
    "  ########        ########  ",
    "  ########################  ",
    " ########################## ",
    " ########################## ",
    "############################",
    "######   ##########   ######",
    "#####     ########     #####",
    "#####     ########     #####",
    "######   ##########   ######",
    "############################",
    "############    ############",
    " ############  ############ ",
    " ########################## ",
    "  ########################  ",
    "   ######################   ",
    "    ####################    ",
    "      ################      ",
    "        ############        ",
    "           ######           "
};

typedef struct {
    int width;
    int height;
    int scale;
    int logo_x;
    int logo_y;
    int logo_w;
    int logo_h;
    int bar_x;
    int bar_y;
    int bar_w;
    int bar_h;
} macos_boot_layout_t;

static volatile bool g_boot_screen_active = false;
static int g_boot_progress_permille = 0;

static void boot_calc_layout(int w, int h, macos_boot_layout_t* out) {
    if (w < 640) w = 640;
    if (h < 480) h = 480;

    int scale;
    int bar_w;
    int bar_h = 6;
    int gap;

    if (w >= 1024 && h >= 768) {
        scale = 4;   /* 112x96 logo */
        bar_w = 224;
        gap = 52;
    } else if (w >= 800 && h >= 600) {
        scale = 3;   /* 84x72 logo */
        bar_w = 184;
        gap = 40;
    } else {
        scale = 2;   /* 56x48 logo (640x480 fallback) */
        bar_w = 152;
        gap = 32;
    }

    int logo_w = NEKO_LOGO_W * scale;
    int logo_h = NEKO_LOGO_H * scale;
    int total_h = logo_h + gap + bar_h;
    int optical_shift = h / 24;

    out->width = w;
    out->height = h;
    out->scale = scale;
    out->logo_w = logo_w;
    out->logo_h = logo_h;
    out->logo_x = (w - logo_w) / 2;
    out->logo_y = (h - total_h) / 2 - optical_shift;
    if (out->logo_y < 16) out->logo_y = 16;

    out->bar_w = bar_w;
    out->bar_h = bar_h;
    out->bar_x = (w - bar_w) / 2;
    out->bar_y = out->logo_y + logo_h + gap;
}

static void boot_draw_logo(const macos_boot_layout_t* l) {
    uint32_t c_white = boot_framebuffer_make_color(255, 255, 255);
    for (int r = 0; r < NEKO_LOGO_H; r++) {
        const char* row = k_neko_logo[r];
        for (int c = 0; c < NEKO_LOGO_W; c++) {
            if (row[c] == '#') {
                boot_framebuffer_fill_rect(
                    l->logo_x + c * l->scale,
                    l->logo_y + r * l->scale,
                    l->scale,
                    l->scale,
                    c_white);
            }
        }
    }
}

static void boot_draw_progress_bar(const macos_boot_layout_t* l, int permille) {
    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;

    uint32_t c_black = boot_framebuffer_make_color(0, 0, 0);
    uint32_t c_track = boot_framebuffer_make_color(48, 48, 52);
    uint32_t c_fill  = boot_framebuffer_make_color(255, 255, 255);

    int fill_w = (l->bar_w * permille) / 1000;
    if (permille > 0 && fill_w < 4) fill_w = 4;
    if (fill_w > l->bar_w) fill_w = l->bar_w;

    for (int py = 0; py < l->bar_h; py++) {
        int inset = 0;
        if (py == 0 || py == l->bar_h - 1) inset = 2;
        else if (py == 1 || py == l->bar_h - 2) inset = 1;

        for (int px = 0; px < l->bar_w; px++) {
            uint32_t col;
            if (px < inset || px >= l->bar_w - inset) {
                col = c_black;
            } else if (px < fill_w) {
                col = c_fill;
            } else {
                col = c_track;
            }
            boot_framebuffer_putpixel((uint32_t)(l->bar_x + px),
                                      (uint32_t)(l->bar_y + py), col);
        }
    }
}

static void boot_render_full(int permille, bool present_accel) {
    if (!g_main_surface.framebuffer_virt) return;
    macos_boot_layout_t l;
    boot_calc_layout((int)g_main_surface.width, (int)g_main_surface.height, &l);

    uint32_t c_black = boot_framebuffer_make_color(0, 0, 0);
    boot_framebuffer_clear(c_black);
    boot_draw_logo(&l);
    boot_draw_progress_bar(&l, permille);
    boot_framebuffer_flush();
    if (present_accel) {
        gfx_accel_present_rect(0, 0, l.width, l.height);
    }
}

static void boot_render_bar_only(int permille, bool present_accel) {
    if (!g_main_surface.framebuffer_virt) return;
    macos_boot_layout_t l;
    boot_calc_layout((int)g_main_surface.width, (int)g_main_surface.height, &l);

    boot_draw_progress_bar(&l, permille);
    boot_framebuffer_flush();
    if (present_accel) {
        gfx_accel_present_rect(l.bar_x, l.bar_y, l.bar_w, l.bar_h);
    }
}

/* Drain any stale keystrokes or mouse packets left in the 8042 buffer */
static void splash_drain_input(void) {
    for (int i = 0; i < 64; i++) {
        if (!(inb(0x64) & 0x01)) break;
        (void)inb(0x60);
    }
}

/* Check if user explicitly pressed Esc (0x01) to skip remaining animation */
static int splash_poll_skip(void) {
    while (inb(0x64) & 0x01) {
        unsigned char st = inb(0x64);
        unsigned char data = inb(0x60);
        if (!(st & 0x20) && data == 0x01) {
            return 1;
        }
    }
    return 0;
}

void boot_screen_macos_init(void) {
    if (!g_main_surface.framebuffer_virt) return;
    g_boot_progress_permille = 30;
    g_boot_screen_active = true;
    boot_render_full(g_boot_progress_permille, false);
}

void boot_screen_set_min_progress(int permille) {
    if (!g_boot_screen_active || g_verbose_boot) return;
    if (!g_main_surface.framebuffer_virt) return;
    if (permille > 780) permille = 780;
    if (permille > g_boot_progress_permille) {
        g_boot_progress_permille = permille;
        boot_render_bar_only(g_boot_progress_permille, false);
    }
}

void boot_screen_stop(void) {
    g_boot_screen_active = false;
}

void boot_screen_tick(void) {
    if (!g_boot_screen_active || g_verbose_boot) return;
    if (!g_main_surface.framebuffer_virt) return;

    if (g_boot_progress_permille < 760) {
        int remaining = 760 - g_boot_progress_permille;
        int step = remaining / 24;
        if (step < 4) step = 4;
        if (step > 18) step = 18;
        g_boot_progress_permille += step;
        if (g_boot_progress_permille > 760) g_boot_progress_permille = 760;
        boot_render_bar_only(g_boot_progress_permille, false);
    }
}

void splash_run(void) {
    if (!g_main_surface.framebuffer_virt) return;
    if (g_verbose_boot) return;

    int skip = 0;
    bool installer_mode = ui_install_mode_requested();
    splash_drain_input();

    if (g_boot_progress_permille < 720) {
        g_boot_progress_permille = 720;
    }

    uint32_t prev_w = g_main_surface.width;
    uint32_t prev_h = g_main_surface.height;
    uint16_t prev_bpp = g_main_surface.bpp;

    /* Initialize display accelerator only outside installer mode */
    if (!installer_mode) {
        gfx_accel_init();
    }

    bool accel_present = !installer_mode;
    if (g_main_surface.width != prev_w ||
        g_main_surface.height != prev_h ||
        g_main_surface.bpp != prev_bpp) {
        boot_render_full(g_boot_progress_permille, accel_present);
    } else {
        boot_render_bar_only(g_boot_progress_permille, accel_present);
    }

    /* Smoothly animate the white capsule progress bar to 100% */
    while (g_boot_progress_permille < 1000) {
        timer_update();
        if (!skip && splash_poll_skip()) {
            skip = 1;
            g_boot_progress_permille = 1000;
            boot_render_bar_only(g_boot_progress_permille, accel_present);
            break;
        }
        g_boot_progress_permille += 20;
        if (g_boot_progress_permille > 1000) {
            g_boot_progress_permille = 1000;
        }
        boot_render_bar_only(g_boot_progress_permille, accel_present);
        sleep_ms(20);
    }

    if (!skip) {
        sleep_ms(180);
    }

    splash_drain_input();
    g_boot_screen_active = false;
}
