/* Neko Browse v3 PXE entry: window/event loop, canvas implementation, platform
 * hooks (files, clipboard, cookies, cache, storage, downloads, memory info)
 * and the adapter to the per-tab renderer threads.
 *
 * The v2 browser (apps/browser/browser.c) stays untouched and buildable until
 * the lead switches apps/browser/Makefile to this file plus the v3 sources.
 */
#include <pxe/gfx.h>
#include <pxe/gui.h>
#include <pxe/sys.h>
#include <pxe/str.h>
#include <pxe/mem.h>
#include <pxe/mimalloc.h>
#include <pxe/fs.h>
#include <pxe/thread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "browser_net.h"
#include "net/cache.h"
#include "net/storage.h"
#include "net/bnet_platform.h"
#include "net/policy.h"
#include "net/transport.h"
#include "net/transport_curl.h"
#include "sysutil.h"
#include "ui/browser_shell.h"
#include "ui/shell_internal.h"
#include "renderer_platform.h"
#include "../renderer/tab_thread.h"

/* ------------------------------------------------------------------------- */
/* Renderer tab-thread adapter                                               */
/* ------------------------------------------------------------------------- */
#define AD_MAX_HANDLES 24
typedef struct ad_handle {
    void*    handle;
    uint32_t tab_id;
} ad_handle_t;
static ad_handle_t g_ad_handles[AD_MAX_HANDLES];
static volatile uint32_t g_ad_lock;

static void ad_lock(void) {
    while (__atomic_test_and_set(&g_ad_lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) || defined(__i386__)
        __asm__ volatile("pause");
#endif
    }
}
static void ad_unlock(void) { __atomic_clear(&g_ad_lock, __ATOMIC_RELEASE); }

static void ad_register_handle(void* handle, uint32_t tab_id) {
    ad_lock();
    for (int i = 0; i < AD_MAX_HANDLES; ++i) {
        if (!g_ad_handles[i].handle) {
            g_ad_handles[i].handle = handle;
            g_ad_handles[i].tab_id = tab_id;
            break;
        }
    }
    ad_unlock();
}

static uint32_t ad_tab_id_for(void* handle) {
    uint32_t id = 0;
    ad_lock();
    for (int i = 0; i < AD_MAX_HANDLES; ++i) {
        if (g_ad_handles[i].handle == handle) { id = g_ad_handles[i].tab_id; break; }
    }
    ad_unlock();
    return id;
}

static void ad_forget_handle(void* handle) {
    ad_lock();
    for (int i = 0; i < AD_MAX_HANDLES; ++i) {
        if (g_ad_handles[i].handle == handle) {
            g_ad_handles[i].handle = NULL;
            g_ad_handles[i].tab_id = 0;
            break;
        }
    }
    ad_unlock();
}

static void* ad_tab_create(void* backend, const bshell_tab_config_t* cfg) {
    (void)backend;
    if (!cfg) return NULL;
    /* Register before the thread starts: it may fetch its initial document
     * immediately, and the platform bridge needs the tab's out_q. */
    browser_renderer_platform_tab_register(cfg->tab_id, cfg->out_q);
    browser_renderer_platform_tab_set_insecure(cfg->tab_id, cfg->allow_insecure);
    void* handle = neko_tab_thread_create(cfg);
    if (!handle) {
        browser_renderer_platform_tab_unregister(cfg->tab_id);
        return NULL;
    }
    ad_register_handle(handle, cfg->tab_id);
    return handle;
}
static void ad_tab_destroy(void* backend, void* handle) {
    (void)backend;
    uint32_t tab_id = ad_tab_id_for(handle);
    neko_tab_thread_destroy(handle);
    if (tab_id) browser_renderer_platform_tab_unregister(tab_id);
    ad_forget_handle(handle);
    (void)pxe_mimalloc_trim();
}
static void ad_tab_navigate(void* backend, void* handle, const char* url) {
    (void)backend;
    /* A new user/script navigation starts with normal certificate checking. */
    uint32_t tab_id = ad_tab_id_for(handle);
    if (tab_id) browser_renderer_platform_tab_set_insecure(tab_id, 0);
    neko_tab_thread_navigate(handle, url);
}
static void ad_tab_reload(void* backend, void* handle, int bypass_cache) {
    (void)backend;
    neko_tab_thread_reload(handle, bypass_cache);
}
static void ad_tab_cert_proceed(void* backend, void* handle) {
    (void)backend;
    /* tab_thread ignores BIN_CERT_PROCEED, so remember the override for the
     * platform fetch and reload the current page through the thread. */
    uint32_t tab_id = ad_tab_id_for(handle);
    if (tab_id) browser_renderer_platform_tab_set_insecure(tab_id, 1);
    neko_tab_thread_reload(handle, 1);
}
static void ad_tab_stop(void* backend, void* handle) {
    (void)backend;
    neko_tab_thread_stop(handle);
}
static void ad_tab_discard(void* backend, void* handle) {
    (void)backend;
    neko_tab_thread_discard(handle);
    (void)pxe_mimalloc_trim();
}
static void ad_tab_view_source(void* backend, void* handle, const char* url) {
    (void)backend;
    if (!url) return;
    /* tab_thread strips this prefix and loads the raw bytes as plain text; the
     * platform bridge also marks the next document response as text/plain. */
    uint32_t tab_id = ad_tab_id_for(handle);
    if (tab_id) browser_renderer_platform_tab_view_source(tab_id, 1);
    char view_url[BURL_MAX];
    if (strncmp(url, "view-source:", 12) == 0) {
        snprintf(view_url, sizeof(view_url), "%s", url);
    } else {
        snprintf(view_url, sizeof(view_url), "view-source:%s", url);
    }
    neko_tab_thread_view_source(handle, view_url);
}
static void ad_shutdown(void* backend) {
    (void)backend;
    neko_tab_thread_shutdown(backend);
}

/* ------------------------------------------------------------------------- */
/* Globals                                                                   */
/* ------------------------------------------------------------------------- */
static pxe_win_surface_t g_surf;
static int g_wid = -1;
static int g_running = 1;
static bshell_t g_shell;            /* ~2.5 MiB in BSS */
static char g_browser_dir[128];
static char g_downloads_dir[128];
static int g_last_block3p = -1;
static int g_last_ua_mode = -1;
static int g_have_surface = 0;

typedef struct dl_job {
    uint32_t id;
    bnet_download_t* job;
    int last_state;
    char error[96];
} dl_job_t;
static dl_job_t g_dl_jobs[BSHELL_MAX_DOWNLOADS];

/* ------------------------------------------------------------------------- */
/* Paths                                                                     */
/* ------------------------------------------------------------------------- */
static void path_join(char* out, size_t cap, const char* dir, const char* name) {
    snprintf(out, cap, "%s\\%s", dir, name);
}

static void init_paths(void) {
    if (bsys_browser_dir(g_browser_dir, sizeof(g_browser_dir)) != 0)
        bsys_system_path(g_browser_dir, sizeof(g_browser_dir), "system\\browser");
    bsys_mkdir(g_browser_dir);
    if (bsys_system_path(g_downloads_dir, sizeof(g_downloads_dir), "Downloads") != 0)
        snprintf(g_downloads_dir, sizeof(g_downloads_dir), "Downloads");
    bsys_mkdir(g_downloads_dir);
}

/* ------------------------------------------------------------------------- */
/* Platform hooks                                                            */
/* ------------------------------------------------------------------------- */
static int plat_file_read(void* user, const char* name, char* out, size_t cap) {
    (void)user;
    char path[320];
    path_join(path, sizeof(path), g_browser_dir, name);
    void* raw = NULL;
    size_t len = 0;
    if (bsys_read_file(path, &raw, &len, cap) != 0 || !raw) return -1;
    if (len >= cap) len = cap - 1;
    memcpy(out, raw, len);
    out[len] = 0;
    free(raw);
    return (int)len;
}

static int plat_file_write(void* user, const char* name, const char* data, size_t len) {
    (void)user;
    char path[320];
    path_join(path, sizeof(path), g_browser_dir, name);
    return bsys_write_file(path, data, len);
}

static int plat_clipboard_get(void* user, char* out, size_t cap) {
    (void)user;
    int n = pxe_clipboard_get(out, cap);
    return n > 0 ? n : -1;
}

static int plat_clipboard_set(void* user, const char* text) {
    (void)user;
    /* The PXE syscall returns the number of bytes copied (>= 0). */
    return pxe_clipboard_set(text) >= 0 ? 0 : -1;
}

static uint64_t plat_now_ms(void* user) {
    (void)user;
    return pxe_get_time_ns() / 1000000ULL;
}

static void plat_debug_log(void* user, const char* line) {
    (void)user;
    if (line) pxe_debug_log(line);
}

static void plat_clear_data(void* user, unsigned mask) {
    (void)user;
    if (mask & BSHELL_CLEAR_COOKIES) {
        bnet_cookie_clear_all(bnet_cookie_global());
        (void)bnet_cookies_save();
    }
    if (mask & BSHELL_CLEAR_CACHE) {
        bnet_cache_clear(bnet_cache_global());
    }
    if (mask & BSHELL_CLEAR_STORAGE) {
        bnet_storage_clear_all(bnet_storage_global());
        (void)bnet_storage_flush(bnet_storage_global());
    }
    (void)pxe_mimalloc_trim();
}

static int plat_cookie_sites(void* user, bshell_cookie_site_t* out, int max) {
    (void)user;
    bnet_cookie_site_info_t* list = NULL;
    size_t count = 0;
    if (bnet_cookie_site_list(bnet_cookie_global(), &list, &count) != 0 || !list) return 0;
    int n = 0;
    for (size_t i = 0; i < count && n < max; ++i) {
        if (!list[i].site[0]) continue;
        snprintf(out[n].site, sizeof(out[n].site), "%s", list[i].site);
        out[n].count = (int)list[i].cookie_count;
        n++;
    }
    bnet_cookie_site_list_free(list);
    return n;
}

static int plat_cookie_site_clear(void* user, const char* site) {
    (void)user;
    if (!site || !site[0]) return -1;
    int rc = bnet_cookie_delete_site(bnet_cookie_global(), site);
    (void)bnet_cookies_save();
    return rc >= 0 ? 0 : -1;
}

static int plat_license_read(void* user, const char* file, char* out, size_t cap) {
    (void)user;
    if (!file || !file[0]) return -1;
    char rel[160];
    snprintf(rel, sizeof(rel), "system\\licenses\\%s", file);
    char path[320];
    if (!bsys_find_system_file(rel, path, sizeof(path))) return -1;
    void* raw = NULL;
    size_t len = 0;
    if (bsys_read_file(path, &raw, &len, cap) != 0 || !raw) return -1;
    if (len >= cap) len = cap - 1;
    memcpy(out, raw, len);
    out[len] = 0;
    free(raw);
    return (int)len;
}

static dl_job_t* dl_find(uint32_t id) {
    for (int i = 0; i < BSHELL_MAX_DOWNLOADS; ++i)
        if (g_dl_jobs[i].job && g_dl_jobs[i].id == id) return &g_dl_jobs[i];
    return NULL;
}

static int plat_download_start(void* user, uint32_t id, const char* url, const char* filename) {
    (void)user;
    char dest[400];
    path_join(dest, sizeof(dest), g_downloads_dir, filename);
    dl_job_t* slot = NULL;
    for (int i = 0; i < BSHELL_MAX_DOWNLOADS; ++i) {
        if (!g_dl_jobs[i].job) { slot = &g_dl_jobs[i]; break; }
    }
    if (!slot) return -1;
    memset(slot, 0, sizeof(*slot));
    slot->id = id;
    slot->last_state = BSHELL_DL_RUNNING;
    if (bnet_download_start(url, dest, NULL, NULL, &slot->job) != BNET_OK || !slot->job) {
        slot->job = NULL;
        return -1;
    }
    return 0;
}

static void plat_download_cancel(void* user, uint32_t id) {
    (void)user;
    dl_job_t* slot = dl_find(id);
    if (slot && slot->job) (void)bnet_download_cancel(slot->job);
}

static void downloads_poll(void) {
    for (int i = 0; i < BSHELL_MAX_DOWNLOADS; ++i) {
        dl_job_t* slot = &g_dl_jobs[i];
        if (!slot->job) continue;
        uint64_t rec = 0;
        int64_t total = -1;
        int st = bnet_download_state(slot->job, &rec, &total);
        if (st == BNET_DL_RUNNING) {
            if (rec != 0) bshell_download_update(&g_shell, slot->id, rec,
                    total > 0 ? (uint64_t)total : 0, BSHELL_DL_RUNNING, NULL);
            continue;
        }
        char final_url[BNET_MAX_URL];
        int status = 0;
        char err[BNET_MAX_ERROR];
        err[0] = 0;
        (void)bnet_download_result(slot->job, final_url, sizeof(final_url), &status, err, sizeof(err));
        int sh_state = BSHELL_DL_FAILED;
        if (st == BNET_DL_DONE) sh_state = BSHELL_DL_DONE;
        else if (st == BNET_DL_CANCELED) sh_state = BSHELL_DL_CANCELED;
        bshell_download_update(&g_shell, slot->id, rec, total > 0 ? (uint64_t)total : 0,
                               sh_state, err[0] ? err : NULL);
        bnet_download_free(slot->job);
        memset(slot, 0, sizeof(*slot));
    }
}

static int plat_memory_info(void* user, uint64_t* available, uint64_t* total) {
    (void)user;
    pxe_meminfo_t mi;
    memset(&mi, 0, sizeof(mi));
    if (pxe_sys_query_meminfo(&mi) != 0) return -1;
    if (available) *available = mi.free_bytes;
    if (total) *total = mi.total_bytes;
    return 0;
}

static void plat_request_quit(void* user) { (void)user; g_running = 0; }

/* ------------------------------------------------------------------------- */
/* Canvas implementation                                                     */
/* ------------------------------------------------------------------------- */
static void cv_fill(void* user, int x, int y, int w, int h, uint32_t color) {
    (void)user;
    if (w > 0 && h > 0) pxe_fill_rect(&g_surf, x, y, w, h, color);
}
static void cv_rect(void* user, int x, int y, int w, int h, uint32_t color) {
    (void)user;
    if (w > 0 && h > 0) pxe_draw_rect(&g_surf, x, y, w, h, color);
}
static void cv_hline(void* user, int x, int y, int w, uint32_t color) {
    (void)user;
    if (w > 0) pxe_draw_hline(&g_surf, x, y, w, color);
}
static void cv_vline(void* user, int x, int y, int h, uint32_t color) {
    (void)user;
    if (h > 0) pxe_draw_vline(&g_surf, x, y, h, color);
}

static size_t utf8_step(const unsigned char* p, uint32_t* out_cp) {
    unsigned char c = p[0];
    size_t n = 1;
    uint32_t cp = c;
    if ((c & 0xE0) == 0xC0) { n = 2; cp = ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F); }
    else if ((c & 0xF0) == 0xE0) { n = 3; cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); }
    else if ((c & 0xF8) == 0xF0) { n = 4; cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F); }
    else if (c >= 0x80) { n = 1; cp = '?'; }
    for (size_t i = 1; i < n; ++i) if (!p[i] || (p[i] & 0xC0) != 0x80) { n = 1; cp = '?'; break; }
    *out_cp = cp;
    return n;
}

static void cv_text(void* user, int x, int y, int max_w, const char* text, uint32_t fg) {
    (void)user;
    if (!text || !text[0]) return;
    if (max_w <= 0 || pxe_text_width(text) <= max_w) {
        pxe_draw_text(&g_surf, x, y, text, fg);
        return;
    }
    char buf[1024];
    int w = 0, o = 0;
    const unsigned char* p = (const unsigned char*)text;
    while (*p && o < (int)sizeof(buf) - 5) {
        uint32_t cp = 0;
        size_t n = utf8_step(p, &cp);
        char ch[5];
        memcpy(ch, p, n);
        ch[n] = 0;
        int cw = pxe_text_width(ch);
        if (cw <= 0) cw = (cp < 0x80u) ? 8 : 14;
        if (w + cw > max_w) break;
        memcpy(buf + o, p, n);
        o += (int)n;
        w += cw;
        p += n;
    }
    buf[o] = 0;
    if (o > 0) pxe_draw_text(&g_surf, x, y, buf, fg);
}

static int cv_text_width(void* user, const char* text) {
    (void)user;
    return text ? pxe_text_width(text) : 0;
}

static void cv_blit(void* user, int x, int y, int w, int h, const uint32_t* pixels,
                    int stride, int src_x, int src_y) {
    (void)user;
    if (!g_surf.pixels || !pixels || w <= 0 || h <= 0) return;
    int sx0 = src_x, sy0 = src_y;
    int dx0 = x, dy0 = y;
    int cw = w, ch = h;
    if (dx0 < 0) { sx0 -= dx0; cw += dx0; dx0 = 0; }
    if (dy0 < 0) { sy0 -= dy0; ch += dy0; dy0 = 0; }
    if (dx0 + cw > (int)g_surf.width) cw = (int)g_surf.width - dx0;
    if (dy0 + ch > (int)g_surf.height) ch = (int)g_surf.height - dy0;
    if (cw <= 0 || ch <= 0) return;
    uint32_t* dst = (uint32_t*)g_surf.pixels;
    size_t row_bytes = (size_t)cw * sizeof(uint32_t);
    for (int row = 0; row < ch; ++row) {
        const uint32_t* src = pixels + (size_t)(sy0 + row) * (size_t)stride + (size_t)sx0;
        uint32_t* d = dst + (size_t)(dy0 + row) * (size_t)g_surf.stride + (size_t)dx0;
        memcpy(d, src, row_bytes);
    }
}

static void fill_canvas(bshell_canvas_t* cv) {
    memset(cv, 0, sizeof(*cv));
    cv->user = &g_surf;
    cv->width = (int)g_surf.width;
    cv->height = (int)g_surf.height;
    cv->fill_rect = cv_fill;
    cv->draw_rect = cv_rect;
    cv->hline = cv_hline;
    cv->vline = cv_vline;
    cv->text = cv_text;
    cv->text_width = cv_text_width;
    cv->blit = cv_blit;
}

/* ------------------------------------------------------------------------- */
/* Rendering / main loop helpers                                             */
/* ------------------------------------------------------------------------- */
static void render_frame(void) {
    if (!g_have_surface || !g_surf.pixels) return;
    if ((int)g_surf.width != g_shell.width || (int)g_surf.height != g_shell.height)
        bshell_resize(&g_shell, (int)g_surf.width, (int)g_surf.height);
    bshell_canvas_t cv;
    fill_canvas(&cv);
    bshell_render(&g_shell, &cv);
    (void)pxe_win_swap_buffer(g_wid, &g_surf);
    (void)pxe_win_present(g_wid);
}

static void sync_external_settings(void) {
    int block = bsettings_block_third_party_cookies(&g_shell.settings);
    if (block != g_last_block3p) {
        g_last_block3p = block;
        bnet_cookie_set_third_party_block(bnet_cookie_global(), block);
    }
    int ua = (g_shell.settings.ua_mode == BUA_NEKO) ? BNET_UA_MODE_NEKO_ONLY
                                                    : BNET_UA_MODE_CHROMIUM_NEKO;
    if (ua != g_last_ua_mode) {
        g_last_ua_mode = ua;
        bnet_set_user_agent_mode(ua);
    }
}

static void update_ime_cursor(void) {
    int x = 0, y = 0;
    if (bshell_ime_cursor(&g_shell, &x, &y))
        (void)pxe_ime_set_cursor_pos(x, y);
}

static int event_button(uint32_t mask) {
    if (mask & PXE_BTN_LEFT) return BSHELL_BTN_LEFT;
    if (mask & PXE_BTN_MIDDLE) return BSHELL_BTN_MIDDLE;
    if (mask & PXE_BTN_RIGHT) return BSHELL_BTN_RIGHT;
    return BSHELL_BTN_LEFT;
}

static void toggle_fullscreen(void) {
    int cur = pxe_win_get_state(g_wid);
    int target = cur == PXE_WIN_STATE_FULLSCREEN ? PXE_WIN_STATE_NORMAL : PXE_WIN_STATE_FULLSCREEN;
    if (pxe_win_set_state(g_wid, target) == 0 && pxe_win_get_surface(g_wid, &g_surf) == 0) {
        g_have_surface = 1;
        bshell_resize(&g_shell, (int)g_surf.width, (int)g_surf.height);
    }
}

static void handle_event(const pxe_event_t* ev) {
    switch (ev->type) {
        case PXE_EV_CLOSE:
            g_running = 0;
            break;
        case PXE_EV_RESIZE:
        case PXE_EV_STATE_CHANGE:
            if (pxe_win_get_surface(g_wid, &g_surf) == 0) {
                g_have_surface = 1;
                if ((int)g_surf.width != g_shell.width || (int)g_surf.height != g_shell.height)
                    bshell_resize(&g_shell, (int)g_surf.width, (int)g_surf.height);
            }
            bshell_set_dirty(&g_shell);
            break;
        case PXE_EV_REDRAW:
            bshell_set_dirty(&g_shell);
            break;
        case PXE_EV_ACTIVATE:
            if (ev->text[0]) (void)bshell_new_tab(&g_shell, ev->text, 1);
            break;
        case PXE_EV_MOUSE_DOWN:
            bshell_mouse_down(&g_shell, ev->x, ev->y, event_button(ev->buttons), ev->modifiers);
            update_ime_cursor();
            break;
        case PXE_EV_MOUSE_UP:
            bshell_mouse_up(&g_shell, ev->x, ev->y, event_button(ev->buttons), ev->modifiers);
            update_ime_cursor();
            break;
        case PXE_EV_MOUSE_MOVE:
            bshell_mouse_move(&g_shell, ev->x, ev->y, ev->buttons);
            break;
        case PXE_EV_MOUSE_WHEEL: {
            int delta = ev->arg0;
            if (delta > 6) delta = 6;
            if (delta < -6) delta = -6;
            bshell_mouse_wheel(&g_shell, ev->x, ev->y, delta, ev->modifiers);
            break;
        }
        case PXE_EV_KEY_DOWN:
            bshell_key_down(&g_shell, ev->key, ev->modifiers, ev->text[0] ? ev->text : NULL);
            update_ime_cursor();
            break;
#ifdef PXE_EV_KEY_UP
        case PXE_EV_KEY_UP:
            bshell_key_up(&g_shell, ev->key, ev->modifiers);
            break;
#endif
        default:
            break;
    }
}

static void setup_memory_limits(void) {
    pxe_meminfo_t mi;
    memset(&mi, 0, sizeof(mi));
    if (pxe_sys_query_meminfo(&mi) != 0 || mi.total_bytes == 0) return;
    uint64_t total = mi.total_bytes;
    uint64_t discard = total / 4;
    if (discard < 64ull * 1024ull * 1024ull) discard = 64ull * 1024ull * 1024ull;
    if (discard > 256ull * 1024ull * 1024ull) discard = 256ull * 1024ull * 1024ull;
    if (discard > total / 2) discard = total / 2;
    uint64_t close_b = total / 10;
    if (close_b < 24ull * 1024ull * 1024ull) close_b = 24ull * 1024ull * 1024ull;
    if (close_b > 64ull * 1024ull * 1024ull) close_b = 64ull * 1024ull * 1024ull;
    if (close_b >= discard) close_b = discard / 2;
    bshell_set_memory_limits(&g_shell, discard, close_b);
}

/* ------------------------------------------------------------------------- */
/* Main                                                                      */
/* ------------------------------------------------------------------------- */
int main(int argc, char** argv) {
    init_paths();
    memset(g_dl_jobs, 0, sizeof(g_dl_jobs));

    bshell_platform_t plat;
    memset(&plat, 0, sizeof(plat));
    plat.file_read = plat_file_read;
    plat.file_write = plat_file_write;
    plat.clipboard_get = plat_clipboard_get;
    plat.clipboard_set = plat_clipboard_set;
    plat.now_ms = plat_now_ms;
    plat.debug_log = plat_debug_log;
    plat.clear_data = plat_clear_data;
    plat.cookie_sites = plat_cookie_sites;
    plat.cookie_site_clear = plat_cookie_site_clear;
    plat.license_read = plat_license_read;
    plat.download_start = plat_download_start;
    plat.download_cancel = plat_download_cancel;
    plat.memory_info = plat_memory_info;
    plat.request_quit = plat_request_quit;

    bshell_backend_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.tab_create = ad_tab_create;
    ops.tab_destroy = ad_tab_destroy;
    ops.tab_navigate = ad_tab_navigate;
    ops.tab_reload = ad_tab_reload;
    ops.tab_cert_proceed = ad_tab_cert_proceed;
    ops.tab_stop = ad_tab_stop;
    ops.tab_discard = ad_tab_discard;
    ops.tab_view_source = ad_tab_view_source;
    ops.shutdown = ad_shutdown;

    /* Tune mimalloc to return freed pages promptly (250 ms page purge, 500 ms
     * arena purge) and cap the in-memory HTTP cache to 16 MiB so read-only
     * Live CD sessions do not pin up to 64 MiB of cached network bodies. */
    pxe_mimalloc_configure_purge(250, 2);

    /* Network services: load cookies and flush them on exit. Cache/storage
     * globals self-initialise on first use. */
    (void)bcurl_transport_register();
    (void)bnet_transport_set_active_backend(BNET_BACKEND_CURL);
    bnet_cache_set_memory_limit(bnet_cache_global(), 16u * 1024u * 1024u);
    (void)bnet_cookies_load();
    browser_renderer_platform_init();

    bshell_init(&g_shell, &plat, &ops, NULL);
    setup_memory_limits();
    sync_external_settings();

    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.x = -1;
    desc.y = -1;
    desc.w = BSHELL_DEF_W;
    desc.h = BSHELL_DEF_H;
    desc.min_w = BSHELL_MIN_W;
    desc.min_h = BSHELL_MIN_H;
    desc.format = PXE_CANVAS_RGB32;
    desc.flags = PXE_WIN_RESIZABLE | PXE_WIN_ALLOW_FULLSCREEN | PXE_WIN_CENTERED;
    strncpy(desc.title, "Neko Browse", sizeof(desc.title) - 1);
    g_wid = pxe_win_create(&desc, &g_surf);
    if (g_wid < 0) return 1;
    g_have_surface = 1;
    bshell_resize(&g_shell, (int)g_surf.width, (int)g_surf.height);

    if (argc > 1 && argv[1] && argv[1][0]) {
        char url[BURL_MAX];
        snprintf(url, sizeof(url), "%s", argv[1]);
        /* bshell_navigate resolves explicit URLs, scheme-less hosts and
         * search queries the same way as the omnibox. */
        (void)bshell_navigate(&g_shell, url);
    }

    uint64_t last_trim_ms = bnet_mono_ms();
    while (g_running) {
        pxe_event_t ev;
        pxe_event_t pending_mm;
        int has_mm = 0;
        int rc;
        while ((rc = pxe_win_poll_event(g_wid, &ev)) > 0 && g_running) {
            if (ev.type == PXE_EV_MOUSE_MOVE) {
                pending_mm = ev;
                has_mm = 1;
                continue;
            }
            if (has_mm) {
                handle_event(&pending_mm);
                has_mm = 0;
            }
            handle_event(&ev);
        }
        if (has_mm && g_running) handle_event(&pending_mm);
        if (!g_running) break;
        if (rc < 0) break;

        if (g_shell.toggle_fullscreen) {
            g_shell.toggle_fullscreen = 0;
            toggle_fullscreen();
        }
        (void)bshell_pump(&g_shell);
        downloads_poll();
        bshell_tick(&g_shell);
        sync_external_settings();
        uint64_t now_ms = bnet_mono_ms();
        (void)bnet_cookies_autosave_tick(now_ms);
        if (g_shell.quit_requested) break;

        if (bshell_take_dirty(&g_shell)) render_frame();

        bshell_tab_t* tab = bshell_active_tab(&g_shell);
        int busy = (tab && tab->loading) || g_shell.mem_pressure > 0;
        for (int i = 0; i < BSHELL_MAX_DOWNLOADS && !busy; ++i)
            if (g_dl_jobs[i].job) busy = 1;
        uint64_t trim_interval = g_shell.mem_pressure > 0 ? 2000ULL : 8000ULL;
        if (now_ms >= last_trim_ms + trim_interval && (!tab || !tab->loading || g_shell.mem_pressure > 0)) {
            (void)pxe_mimalloc_trim();
            last_trim_ms = now_ms;
        }
        pxe_sleep_ms(busy ? 4 : 8);
    }

    /* ---- Clean shutdown ---- */
    for (int i = 0; i < BSHELL_MAX_DOWNLOADS; ++i) {
        if (g_dl_jobs[i].job) {
            (void)bnet_download_cancel(g_dl_jobs[i].job);
            bnet_download_free(g_dl_jobs[i].job);
            g_dl_jobs[i].job = NULL;
        }
    }
    bshell_shutdown(&g_shell);
    (void)bnet_cookies_save();
    (void)bnet_storage_flush(bnet_storage_global());
    if (g_wid >= 0) pxe_win_destroy(g_wid);
    return 0;
}
