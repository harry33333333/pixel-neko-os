/*
 * Host-side regression test for sdk/libpxe/file_dialog.c.
 *
 * Not part of the PXE build.  It links the real file_dialog.c against a tiny
 * fake libpxe runtime so the modal event loop can be exercised deterministically:
 *
 *   gcc -std=gnu11 -O1 -Wall -Wextra -Isdk/include \
 *       apps/cpanel/tests/test_file_dialog_host.c sdk/libpxe/file_dialog.c \
 *       -o /tmp/test_file_dialog_host
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <pxe/abi.h>
#include <pxe/gfx.h>
#include <pxe/gui.h>
#include <pxe/fs.h>
#include <pxe/sys.h>
#include <pxe/mem.h>
#include <pxe/str.h>

/* ---- scripted fake runtime ------------------------------------------- */
#define MAX_EV 256
static pxe_event_t g_ev[MAX_EV];
static int g_ev_rc[MAX_EV];   /* wait/poll return code for that step */
static int g_ev_count;
static int g_ev_pos;

static int g_created;
static int g_destroyed;
static int g_destroyed_at_ev;
static int g_wait_calls;
static int g_present;
static int g_sleeps;
static pxe_win_surface_t g_surf;   /* surface handed to the dialog */

static int g_listdir_calls;
static int g_listdir_fail_calls;
static uint64_t g_ticks = 1000u;
static int g_filter_choice_seen;
static int g_filter_choice_small;
static int g_filter_choice_w;
static char g_filter_choice_lbl[160];
static int g_filter_big_btn_seen;

void pxe_beep(void) {}
int  pxe_is_zh(void) { return 1; }
int  pxe_sys_get_basic_info(pxe_basic_sysinfo_t* out) {
    memset(out, 0, sizeof(*out));
    out->boot_mode = 2;
    out->system_drive = 'D';
    return 0;
}
int  pxe_get_drives(pxe_drive_info_t* out, int max) {
    if (max < 1) return 0;
    memset(&out[0], 0, sizeof(out[0]));
    out[0].letter = 'D';
    out[0].present = 1;
    out[0].mounted = 1;
    out[0].drv_type = 1;
    out[0].is_supported = 1;
    if (max > 1) {
        memset(&out[1], 0, sizeof(out[1]));
        out[1].letter = 'E';
        out[1].present = 1;
        out[1].mounted = 1;
        out[1].drv_type = 1;
        out[1].is_supported = 1;
        return 2;
    }
    return 1;
}
int  pxe_stat(const char* path, pxe_dirent_t* out) {
    if (!path || !out) return -1;
    memset(out, 0, sizeof(*out));
    if (strstr(path, "wallpapers") || (strlen(path) == 3 && path[1] == ':')) {
        out->is_dir = 1;
        strncpy(out->name, "dir", sizeof(out->name) - 1);
        return 0;
    }
    return -1;
}
int  pxe_listdir(const char* path, pxe_dirent_t* out, int max) {
    (void)path;
    g_listdir_calls++;
    if (g_listdir_fail_calls > 0) {
        g_listdir_fail_calls--;
        return -1;
    }
    if (max < 2) return 0;
    memset(&out[0], 0, sizeof(out[0]));
    strcpy(out[0].name, "system");
    out[0].is_dir = 1;
    memset(&out[1], 0, sizeof(out[1]));
    strcpy(out[1].name, "README.TXT");
    out[1].size = 120;
    return 2;
}
uint64_t pxe_get_ticks(void) { return g_ticks; }
void pxe_sleep_ms(uint32_t ms) { (void)ms; g_sleeps++; }

int pxe_win_create(const pxe_win_desc_t* desc, pxe_win_surface_t* out_surf) {
    g_created++;
    memset(&g_surf, 0, sizeof(g_surf));
    (void)desc;
    g_surf.width = 504;
    g_surf.height = 358;
    g_surf.stride = 504;
    g_surf.pitch = 504 * 4;
    g_surf.format = PXE_CANVAS_RGB32;
    g_surf.pixels = calloc((size_t)g_surf.height, (size_t)g_surf.pitch);
    if (out_surf) *out_surf = g_surf;
    return 101;
}
int pxe_win_destroy(int win_id) {
    (void)win_id;
    g_destroyed++;
    g_destroyed_at_ev = g_ev_pos;
    if (g_surf.pixels) { free(g_surf.pixels); g_surf.pixels = NULL; }
    return 0;
}
int pxe_win_get_surface(int win_id, pxe_win_surface_t* out) {
    (void)win_id;
    if (out) *out = g_surf;
    return 0;
}
int pxe_win_present(int win_id) { (void)win_id; g_present++; return 0; }

/* Blocking wait: returns the scripted (rc, event) pair.  rc == 0 means "no
 * event yet, call again" per the documented PXE contract; rc < 0 is an error. */
int pxe_win_wait_event(int win_id, pxe_event_t* out_ev) {
    (void)win_id;
    g_wait_calls++;
    g_ticks++;                    /* let the simulated 100 Hz clock advance */
    if (g_ev_pos >= g_ev_count) {
        /* Script exhausted: behave like a real user clicking Cancel. */
        memset(out_ev, 0, sizeof(*out_ev));
        out_ev->type = PXE_EV_MOUSE_DOWN;
        out_ev->win_id = 101;
        out_ev->buttons = PXE_BTN_LEFT;
        out_ev->x = 504 - 86 + 10;   /* Cancel button */
        out_ev->y = 320 + 8;
        return 1;
    }
    int rc = g_ev_rc[g_ev_pos];
    if (rc != 0) *out_ev = g_ev[g_ev_pos];
    g_ev_pos++;
    return rc;
}
int pxe_win_poll_event(int win_id, pxe_event_t* out_ev) {
    (void)win_id;
    if (out_ev) memset(out_ev, 0, sizeof(*out_ev));
    return 0;
}

/* Drawing is a no-op for the loop test. */
int  pxe_ui_is_modern(const pxe_win_surface_t* s) { (void)s; return 1; }
uint32_t pxe_ui_window_bg(const pxe_win_surface_t* s) { (void)s; return 0x00FFFFFFu; }
uint32_t pxe_ui_panel_bg(const pxe_win_surface_t* s) { (void)s; return 0x00F6F7FAu; }
uint32_t pxe_ui_border_col(const pxe_win_surface_t* s) { (void)s; return 0x00D6DAE4u; }
uint32_t pxe_ui_accent_col(const pxe_win_surface_t* s) { (void)s; return 0x002B72D6u; }
void pxe_put_pixel(const pxe_win_surface_t* s, int x, int y, uint32_t c) { (void)s; (void)x; (void)y; (void)c; }
void pxe_put_rgb32(const pxe_win_surface_t* s, int x, int y, uint32_t c) { (void)s; (void)x; (void)y; (void)c; }
void pxe_fill_rect(const pxe_win_surface_t* s, int x, int y, int w, int h, uint32_t c) { (void)s; (void)x; (void)y; (void)w; (void)h; (void)c; }
void pxe_draw_rect(const pxe_win_surface_t* s, int x, int y, int w, int h, uint32_t c) { (void)s; (void)x; (void)y; (void)w; (void)h; (void)c; }
void pxe_draw_hline(const pxe_win_surface_t* s, int x, int y, int w, uint32_t c) { (void)s; (void)x; (void)y; (void)w; (void)c; }
void pxe_draw_vline(const pxe_win_surface_t* s, int x, int y, int h, uint32_t c) { (void)s; (void)x; (void)y; (void)h; (void)c; }
void pxe_draw_text(const pxe_win_surface_t* s, int x, int y, const char* t, uint32_t c) { (void)s; (void)x; (void)y; (void)t; (void)c; }
void pxe_draw_text_small(const pxe_win_surface_t* s, int x, int y, const char* t, uint32_t c) { (void)s; (void)x; (void)y; (void)t; (void)c; }
int  pxe_text_width(const char* t) { return t ? (int)strlen(t) * 8 : 0; }
int  pxe_text_width_small(const char* t) { return t ? (int)strlen(t) * 6 : 0; }
void pxe_draw_bevel_box(const pxe_win_surface_t* s, int x, int y, int w, int h, int sunken, uint32_t f) { (void)s; (void)x; (void)y; (void)w; (void)h; (void)sunken; (void)f; }
void pxe_draw_button(const pxe_win_surface_t* s, int x, int y, int w, int h, const char* l, int p, int e) {
    (void)s; (void)x; (void)p; (void)e;
    if (y >= 280 && y < 315 && h == 22 && w > 80 && l && l[0]) {
        g_filter_big_btn_seen++;
    }
}
void pxe_draw_scrollbar(const pxe_win_surface_t* s, int x, int y, int w, int h, int o, int v, int t) { (void)s; (void)x; (void)y; (void)w; (void)h; (void)o; (void)v; (void)t; }
void pxe_draw_choice_btn(const pxe_win_surface_t* s, int x, int y, int w, int h, const char* l, int a, int sm) {
    (void)s; (void)a;
    if (x > 250 && y >= 280 && y < 315 && h == 22 && l) {
        g_filter_choice_seen++;
        g_filter_choice_small = sm;
        g_filter_choice_w = w;
        strncpy(g_filter_choice_lbl, l, sizeof(g_filter_choice_lbl) - 1);
        g_filter_choice_lbl[sizeof(g_filter_choice_lbl) - 1] = '\0';
    }
}

/* Minimal UTF-8 helpers (ASCII only is enough for the loop test). */
uint32_t utf8_decode_next(const char** p) {
    if (!p || !*p || !**p) return 0;
    uint32_t cp = (unsigned char)**p;
    (*p)++;
    return cp;
}
int utf8_prev_char_bytes(const char* buf, int cursor) {
    (void)buf;
    return cursor > 0 ? 1 : 0;
}
void utf8_clip_by_pixels(const char* src, int max_px, int small, char* dst, size_t cap) {
    size_t i = 0;
    int cw = small ? 6 : 8;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (src[i] && (int)(i + 1) * cw <= max_px && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

#include <pxe/file_dialog.h>

static void push_ev(int rc, uint32_t type, int32_t x, int32_t y, uint32_t buttons, int32_t key) {
    if (g_ev_count >= MAX_EV) return;
    memset(&g_ev[g_ev_count], 0, sizeof(g_ev[0]));
    g_ev[g_ev_count].type = type;
    g_ev[g_ev_count].win_id = 101;
    g_ev[g_ev_count].x = x;
    g_ev[g_ev_count].y = y;
    g_ev[g_ev_count].buttons = buttons;
    g_ev[g_ev_count].key = key;
    g_ev_rc[g_ev_count] = rc;
    g_ev_count++;
}

static void reset_fake(void) {
    g_ev_count = 0; g_ev_pos = 0;
    g_created = g_destroyed = g_present = g_sleeps = g_listdir_calls = 0;
    g_destroyed_at_ev = 0;
    g_wait_calls = 0;
    g_listdir_fail_calls = 0;
    g_ticks = 1000u;
    g_filter_choice_seen = 0;
    g_filter_choice_small = 0;
    g_filter_choice_w = 0;
    g_filter_choice_lbl[0] = '\0';
    g_filter_big_btn_seen = 0;
}

/* The dialog is 504x358; its footer buttons live at y = 320..344:
 * OK at x = 332..410 and Cancel at x = 418..496. */
#define CANCEL_X (504 - 86 + 20)
#define CANCEL_Y (320 + 8)
#define OK_X     (504 - 172 + 20)
#define OK_Y     (320 + 8)

int main(void) {
    int failures = 0;
    pxe_file_dialog_opts_t opts;
    char out[260];

    /* 1. The event the WM queues at window creation (PXE_EV_REDRAW, wait rc=1)
     *    must not terminate the modal loop: the old loop broke on `!= 0`, i.e.
     *    it closed the dialog right after the first present ("opens for one
     *    frame and disappears").  The dialog may only end on Cancel here. */
    reset_fake();
    memset(&opts, 0, sizeof(opts));
    opts.mode = PXE_FDLG_OPEN;
    opts.zh = 1;
    opts.initial_path = "D:\\system\\wallpapers";
    push_ev(1, PXE_EV_REDRAW, 0, 0, 0, 0);   /* initial WM REDRAW */
    push_ev(1, PXE_EV_REDRAW, 0, 0, 0, 0);
    push_ev(1, PXE_EV_REDRAW, 0, 0, 0, 0);
    push_ev(0, 0, 0, 0, 0, 0);               /* "no event yet" step */
    /* script exhaustion performs a real Cancel click */
    int rc = pxe_file_dialog_run(&opts, out, sizeof(out));
    if (rc != 0 || g_created != 1 || g_destroyed != 1 || g_present < 4 ||
        g_wait_calls < 10) {
        printf("FAIL first-event/rc==0 wait: rc=%d created=%d destroyed=%d present=%d waits=%d\n",
               rc, g_created, g_destroyed, g_present, g_wait_calls);
        failures++;
    } else {
        printf("PASS first-event/rc==0 wait: 3x REDRAW + rc==0 kept the dialog open until Cancel (present=%d, waits=%d)\n",
               g_present, g_wait_calls);
    }

    /* 2. Transient wait errors (rc < 0) must not tear the modal window down
     *    on the first occurrence ("flashed and vanished"). */
    reset_fake();
    for (int i = 0; i < 5; i++) push_ev(-14, 0, 0, 0, 0, 0);
    push_ev(1, PXE_EV_REDRAW, 0, 0, 0, 0);
    rc = pxe_file_dialog_run(&opts, out, sizeof(out));
    if (rc != 0 || g_created != 1 || g_destroyed != 1 || g_sleeps == 0) {
        printf("FAIL transient-error: rc=%d created=%d destroyed=%d sleeps=%d\n",
               rc, g_created, g_destroyed, g_sleeps);
        failures++;
    } else {
        printf("PASS transient-error: %d retries before Cancel (rc<=0 tolerated)\n", g_sleeps);
    }

    /* 3. A press forwarded from the click that opened the dialog (before the
     *    mouse was released) must not operate Cancel/OK. */
    reset_fake();
    push_ev(1, PXE_EV_MOUSE_DOWN, CANCEL_X, CANCEL_Y, PXE_BTN_LEFT, 0);
    push_ev(1, PXE_EV_MOUSE_UP,   CANCEL_X, CANCEL_Y, PXE_BTN_LEFT, 0);
    push_ev(1, PXE_EV_MOUSE_DOWN, OK_X, OK_Y, PXE_BTN_LEFT, 0);
    /* script exhaustion clicks Cancel for real */
    rc = pxe_file_dialog_run(&opts, out, sizeof(out));
    if (rc != 0 || g_created != 1 || g_destroyed != 1 || g_present < 2) {
        printf("FAIL early-click-guard: rc=%d created=%d destroyed=%d present=%d\n",
               rc, g_created, g_destroyed, g_present);
        failures++;
    } else {
        printf("PASS early-click-guard: opening click ignored (present=%d)\n", g_present);
    }

    /* 4. A real Cancel click after the dialog is armed stays a Cancel. */
    reset_fake();
    push_ev(1, PXE_EV_MOUSE_UP, 10, 10, 0, 0);
    rc = pxe_file_dialog_run(&opts, out, sizeof(out));
    if (rc != 0 || g_destroyed != 1) {
        printf("FAIL cancel: rc=%d destroyed=%d\n", rc, g_destroyed);
        failures++;
    } else {
        printf("PASS cancel: returns 0 after a real Cancel click\n");
    }

    /* 5. Reliable fatal wait failure (window gone) still terminates instead of
     *    spinning forever. */
    reset_fake();
    for (int i = 0; i < 400; i++) push_ev(-1, 0, 0, 0, 0, 0);
    rc = pxe_file_dialog_run(&opts, out, sizeof(out));
    if (rc != 0 || g_destroyed != 1 || g_sleeps < 10) {
        printf("FAIL fatal-wait: rc=%d destroyed=%d sleeps=%d\n", rc, g_destroyed, g_sleeps);
        failures++;
    } else {
        printf("PASS fatal-wait: dropped out after %d retries\n", g_sleeps);
    }

    /* 6. An unreadable starting directory (stale initial_path) must fall back
     *    to the drive root instead of leaving the dialog with an empty path. */
    reset_fake();
    g_listdir_fail_calls = 1;
    push_ev(1, PXE_EV_MOUSE_UP, 10, 10, 0, 0);
    rc = pxe_file_dialog_run(&opts, out, sizeof(out));
    if (rc != 0 || g_destroyed != 1 || g_listdir_calls < 2) {
        printf("FAIL initial-path-fallback: rc=%d destroyed=%d listdir=%d\n",
               rc, g_destroyed, g_listdir_calls);
        failures++;
    } else {
        printf("PASS initial-path-fallback: listed %d directories (root fallback used)\n",
               g_listdir_calls);
    }

    /* 7. A long filter label must render with the small font clipped inside
     *    the filter button bounds (not overflowing via full-size pxe_draw_button). */
    reset_fake();
    opts.filter_label = "Text Files (*.txt;*.ini;*.md;*.c;*.h;*.conf;*.log)";
    opts.filter_exts = "txt;ini;md;c;h";
    push_ev(1, PXE_EV_MOUSE_UP, 10, 10, 0, 0);
    rc = pxe_file_dialog_run(&opts, out, sizeof(out));
    if (rc != 0 || g_filter_big_btn_seen != 0 || g_filter_choice_seen == 0 ||
        g_filter_choice_small != 1 || g_filter_choice_w <= 0 ||
        pxe_text_width_small(g_filter_choice_lbl) > g_filter_choice_w - 8) {
        printf("FAIL filter-btn-clip: rc=%d big=%d choice=%d small=%d w=%d tw=%d lbl='%s'\n",
               rc, g_filter_big_btn_seen, g_filter_choice_seen, g_filter_choice_small,
               g_filter_choice_w, pxe_text_width_small(g_filter_choice_lbl),
               g_filter_choice_lbl);
        failures++;
    } else {
        printf("PASS filter-btn-clip: small clipped label '%s' (tw=%d <= w-8=%d)\n",
               g_filter_choice_lbl, pxe_text_width_small(g_filter_choice_lbl),
               g_filter_choice_w - 8);
    }

    if (failures) {
        printf("test_file_dialog_host: %d FAILURE(S)\n", failures);
        return 1;
    }
    printf("test_file_dialog_host: all 7 checks passed\n");
    return 0;
}
