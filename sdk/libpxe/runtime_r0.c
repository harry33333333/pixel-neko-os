#include <pxe/sys.h>
#include <pxe/mem.h>
#include <pxe/str.h>
#include <pxe/gui.h>
#include <pxe/gfx.h>
#include <pxe/fs.h>
#include <pxe/audio.h>
#include <pxe/ring0.h>

const pxe_ring0_api_t* __pxe_r0_api = (const pxe_ring0_api_t*)0;

/* =========================================================================
 * System Runtime (<pxe/sys.h>)
 * ========================================================================= */

void pxe_exit(int status) {
    if (__pxe_r0_api && __pxe_r0_api->exit) {
        __pxe_r0_api->exit(status);
    }
    for (;;) {
        __asm__ volatile ("pause");
    }
}

int pxe_getpid(void) {
    return (__pxe_r0_api && __pxe_r0_api->getpid) ? __pxe_r0_api->getpid() : -1;
}

void pxe_yield(void) {
    if (__pxe_r0_api && __pxe_r0_api->yield) __pxe_r0_api->yield();
}

void pxe_sleep_ms(uint32_t ms) {
    if (__pxe_r0_api && __pxe_r0_api->sleep_ms) __pxe_r0_api->sleep_ms(ms);
}

void pxe_sleep_us(uint64_t us) {
    uint32_t ms = (uint32_t)((us + 999ULL) / 1000ULL);
    if (ms == 0 && us > 0) ms = 1;
    pxe_sleep_ms(ms);
}

uint64_t pxe_get_ticks(void) {
    return (__pxe_r0_api && __pxe_r0_api->get_ticks) ? __pxe_r0_api->get_ticks() : 0ULL;
}

uint64_t pxe_get_time_ns(void) {
    if (__pxe_r0_api &&
        __pxe_r0_api->struct_size >= sizeof(pxe_ring0_api_t) &&
        __pxe_r0_api->get_time_ns) {
        return __pxe_r0_api->get_time_ns();
    }
    return pxe_get_ticks() * 10000000ULL;
}

int pxe_spawn(const char* path, int argc, const char* const* argv) {
    return (__pxe_r0_api && __pxe_r0_api->spawn)
        ? __pxe_r0_api->spawn(path, argc, argv) : -1;
}

int pxe_waitpid(int pid, int* out_status) {
    return (__pxe_r0_api && __pxe_r0_api->waitpid)
        ? __pxe_r0_api->waitpid(pid, out_status) : -1;
}

void pxe_debug_log(const char* msg) {
    if (__pxe_r0_api && __pxe_r0_api->debug_log) __pxe_r0_api->debug_log(msg);
}

int pxe_get_rtc_time(pxe_rtc_time_t* out) {
    return (__pxe_r0_api && __pxe_r0_api->get_rtc_time)
        ? __pxe_r0_api->get_rtc_time(out) : -1;
}

int pxe_sys_get_basic_info(pxe_basic_sysinfo_t* out) {
    return (__pxe_r0_api && __pxe_r0_api->get_basic_sysinfo)
        ? __pxe_r0_api->get_basic_sysinfo(out) : -1;
}

int pxe_display_get_caps(pxe_display_caps_t* out) {
    return (__pxe_r0_api && __pxe_r0_api->get_display_caps)
        ? __pxe_r0_api->get_display_caps(out) : -1;
}

int pxe_display_set_mode(int width, int height, int bpp) {
    if (!__pxe_r0_api || !__pxe_r0_api->sys_config) return -1;
    int wh = (width & 0xFFFF) | ((height & 0xFFFF) << 16);
    return __pxe_r0_api->sys_config(PXE_CFG_SET_RESOLUTION, wh, bpp, (const char*)0);
}

int pxe_display_apply_mode(int width, int height, int bpp) {
    if (!__pxe_r0_api || !__pxe_r0_api->sys_config) return -1;
    int wh = (width & 0xFFFF) | ((height & 0xFFFF) << 16);
    return __pxe_r0_api->sys_config(PXE_CFG_APPLY_RESOLUTION, wh, bpp, (const char*)0);
}

int pxe_display_set_mode_ex(int width, int height, int bpp, int refresh_hz) {
    if (!__pxe_r0_api || !__pxe_r0_api->sys_config) return -1;
    int wh = (width & 0xFFFF) | ((height & 0xFFFF) << 16);
    int br = (bpp & 0xFFFF) | (((refresh_hz > 0 ? refresh_hz : 0) & 0xFFFF) << 16);
    return __pxe_r0_api->sys_config(PXE_CFG_SET_RESOLUTION, wh, br, (const char*)0);
}

int pxe_display_apply_mode_ex(int width, int height, int bpp, int refresh_hz) {
    if (!__pxe_r0_api || !__pxe_r0_api->sys_config) return -1;
    int wh = (width & 0xFFFF) | ((height & 0xFFFF) << 16);
    int br = (bpp & 0xFFFF) | (((refresh_hz > 0 ? refresh_hz : 0) & 0xFFFF) << 16);
    return __pxe_r0_api->sys_config(PXE_CFG_APPLY_RESOLUTION, wh, br, (const char*)0);
}

int pxe_system_reboot(void) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SYSTEM_REBOOT, 0, 0,
                                   (const char*)0) : -1;
}

int pxe_set_drag_full_window(int enabled) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_DRAG_FULL_WIN, enabled ? 1 : 0, 0,
                                   (const char*)0) : -1;
}

int pxe_set_resize_full_window(int enabled) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_RESIZE_FULL_WIN, enabled ? 1 : 0, 0,
                                   (const char*)0) : -1;
}

int pxe_system_shutdown(void) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SYSTEM_SHUTDOWN, 0, 0,
                                   (const char*)0) : -1;
}

int pxe_kill_pid(uint32_t pid) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_KILL_PID, (int)pid, 0,
                                   (const char*)0) : -1;
}

int pxe_beep_tone(int freq_hz, int duration_ms) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_BEEP_TONE, freq_hz, duration_ms,
                                   (const char*)0) : -1;
}

int pxe_desktop_shell_ctl(int op) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_DESKTOP_SHELL, op, 0,
                                   (const char*)0) : -1;
}

int pxe_ime_set_cursor_pos(int client_x, int client_y) {
    int xy = (client_x & 0xFFFF) | ((client_y & 0xFFFF) << 16);
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_IME_POS, xy, 0,
                                   (const char*)0) : -1;
}

int pxe_notify_desktop(void) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_NOTIFY_DESKTOP, 0, 0,
                                   (const char*)0) : -1;
}

int pxe_get_ime_phrase_count(void) {
    int rc = (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_IME_STATUS, 0, 0,
                                   (const char*)0) : 0;
    return rc > 0 ? rc : 0;
}

/* Phase 4: theme session control.  Ring 0 applications have no ring0 API hook
 * for SYS_THEME_CTL (theme sessions are owned by the Ring 3 control panel),
 * so mutating operations fail gracefully instead of corrupting WM state. */
int pxe_theme_ctl(uint32_t op, const pxe_theme_desc_t* desc, const char* theme_path) {
    (void)op;
    (void)desc;
    (void)theme_path;
    return PXE_THEME_RC_ERR_INVALID;
}

int pxe_theme_get_current(pxe_theme_desc_t* out_desc, char* out_path,
                          uint32_t out_path_cap) {
    if (out_path && out_path_cap > 0) out_path[0] = '\0';
    if (!out_desc) return PXE_THEME_RC_ERR_INVALID;
    memset(out_desc, 0, sizeof(*out_desc));
    out_desc->size = (uint16_t)sizeof(*out_desc);
    out_desc->version = PXE_THEME_DESC_VERSION;
    out_desc->tier = PXE_THEME_TIER_NEKO_BASIC;
    out_desc->font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
    out_desc->glass_opacity = 55;
    out_desc->desktop_mode = PXE_DESKTOP_MODE_COLOR;
    out_desc->glass_color = 0x00F4EEF8u;
    out_desc->desktop_color = 0x00A8A8A8u;
    out_desc->sound_scheme = PXE_SOUND_WAV;
    out_desc->sound_volume = 80;
    if (__pxe_r0_api && __pxe_r0_api->get_basic_sysinfo) {
        pxe_basic_sysinfo_t info;
        memset(&info, 0, sizeof(info));
        if (__pxe_r0_api->get_basic_sysinfo(&info) == 0) {
            if (info.ui_theme_active <= PXE_THEME_TIER_NEKO_CRYSTAL) {
                out_desc->tier = info.ui_theme_active;
            }
            out_desc->desktop_color = info.desktop_color & 0x00FFFFFFu;
        }
    }
    strcpy(out_desc->theme_name, "Neko Basic");
    return PXE_THEME_RC_OK;
}

int pxe_desktop_set_pattern(int pattern) {
    (void)pattern;
    return 0; /* ABI compat stub: 8x8 desktop patterns were removed */
}

int pxe_desktop_set_color(uint32_t rgb) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_DESKTOP_COLOR,
                                   (int)(rgb & 0x00FFFFFFu), 0, (const char*)0) : -1;
}

int pxe_desktop_set_wallpaper(const char* path, int mode) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_WALLPAPER, mode, 0, path) : -1;
}

int pxe_desktop_set_wallpaper_mode(int mode) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_WALLPAPER_MODE, mode, 0, (const char*)0) : -1;
}

int pxe_desktop_clear_wallpaper(void) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_CLEAR_WALLPAPER, 0, 0, (const char*)0) : -1;
}

int pxe_desktop_restore_default_wallpaper(void) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_RESTORE_DEFAULT, 0, 0,
                                   (const char*)0) : -1;
}

int pxe_clock_set_options(int show_date, int show_seconds) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_CLOCK_OPTIONS,
                                   show_date ? 1 : 0,
                                   show_seconds ? 1 : 0,
                                   (const char*)0) : -1;
}

int pxe_mouse_set_speed(int speed) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_MOUSE_SPEED, speed, 0, (const char*)0) : -1;
}

int pxe_set_language(int lang) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SET_LANG, lang ? 1 : 0, 0, (const char*)0) : -1;
}

int pxe_is_zh(void) {
    pxe_basic_sysinfo_t info;
    if (pxe_sys_get_basic_info(&info) == 0) {
        return info.ui_lang != PXE_LANG_EN;
    }
    return 1;
}

int pxe_settings_save(void) {
    return (__pxe_r0_api && __pxe_r0_api->sys_config)
        ? __pxe_r0_api->sys_config(PXE_CFG_SAVE_SETTINGS, 0, 0, (const char*)0) : -1;
}

/* =========================================================================
 * Process-Tracked Kernel Heap (<pxe/mem.h>)
 * ========================================================================= */

void* pxe_sbrk(intptr_t delta) {
    (void)delta;
    return (void*)(intptr_t)-1;
}

void* malloc(size_t size) {
    return (__pxe_r0_api && __pxe_r0_api->r0_malloc)
        ? __pxe_r0_api->r0_malloc(size) : (void*)0;
}

void* calloc(size_t nmemb, size_t size) {
    if (nmemb == 0 || size == 0) return malloc(16);
    if (nmemb > (~((size_t)0)) / size) return (void*)0;
    size_t total = nmemb * size;
    void* p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void* realloc(void* ptr, size_t size) {
    return (__pxe_r0_api && __pxe_r0_api->r0_realloc)
        ? __pxe_r0_api->r0_realloc(ptr, size) : (void*)0;
}

void free(void* ptr) {
    if (__pxe_r0_api && __pxe_r0_api->r0_free) __pxe_r0_api->r0_free(ptr);
}

/* =========================================================================
 * GUI & Windowing (<pxe/gui.h>)
 * ========================================================================= */

int __pxe_ttf_metrics_active = 0;

int pxe_win_create(const pxe_win_desc_t* desc, pxe_win_surface_t* out_surface) {
    int rc = (__pxe_r0_api && __pxe_r0_api->win_create)
        ? __pxe_r0_api->win_create(desc, out_surface) : -1;
    if (rc >= 0 && desc && desc->format == PXE_CANVAS_RGB32) {
        __pxe_ttf_metrics_active = 1;
    }
    return rc;
}

int pxe_win_destroy(int win_id) {
    return (__pxe_r0_api && __pxe_r0_api->win_destroy)
        ? __pxe_r0_api->win_destroy(win_id) : -1;
}

int pxe_win_set_title(int win_id, const char* title) {
    return (__pxe_r0_api && __pxe_r0_api->win_set_title)
        ? __pxe_r0_api->win_set_title(win_id, title) : -1;
}

int pxe_win_set_menu(int win_id, const pxe_menu_bar_t* menu_bar) {
    return (__pxe_r0_api && __pxe_r0_api->win_set_menu)
        ? __pxe_r0_api->win_set_menu(win_id, menu_bar) : -1;
}

int pxe_win_get_surface(int win_id, pxe_win_surface_t* out_surface) {
    return (__pxe_r0_api && __pxe_r0_api->win_get_surface)
        ? __pxe_r0_api->win_get_surface(win_id, out_surface) : -1;
}

int pxe_win_swap_buffer(int win_id, pxe_win_surface_t* out_surface) {
    return (__pxe_r0_api && __pxe_r0_api->win_swap_buffer)
        ? __pxe_r0_api->win_swap_buffer(win_id, out_surface) : -1;
}

void pxe_net_ctrl_init(pxe_net_ctrl_t* req, uint32_t cmd) {
    if (!req) return;
    memset(req, 0, sizeof(*req));
    req->cmd = cmd;
}

int pxe_net_ctrl(pxe_net_ctrl_t* req) {
    if (!req) return -1;
    if (__pxe_r0_api &&
        __pxe_r0_api->struct_size >= sizeof(pxe_ring0_api_t) &&
        __pxe_r0_api->net_ctrl) {
        return __pxe_r0_api->net_ctrl(req);
    }
    return -1;
}

int pxe_win_present(int win_id) {
    return (__pxe_r0_api && __pxe_r0_api->win_present)
        ? __pxe_r0_api->win_present(win_id, 0, 0, -1, -1) : -1;
}

int pxe_win_present_rect(int win_id, int x, int y, int w, int h) {
    return (__pxe_r0_api && __pxe_r0_api->win_present)
        ? __pxe_r0_api->win_present(win_id, x, y, w, h) : -1;
}

int pxe_win_poll_event(int win_id, pxe_event_t* out_ev) {
    return (__pxe_r0_api && __pxe_r0_api->win_poll_event)
        ? __pxe_r0_api->win_poll_event(win_id, out_ev, 0) : -1;
}

int pxe_win_wait_event(int win_id, pxe_event_t* out_ev) {
    return (__pxe_r0_api && __pxe_r0_api->win_poll_event)
        ? __pxe_r0_api->win_poll_event(win_id, out_ev, 1) : -1;
}

int pxe_clipboard_get(char* buf, size_t max_len) {
    return (__pxe_r0_api && __pxe_r0_api->clipboard_op)
        ? __pxe_r0_api->clipboard_op(0, buf, max_len) : -1;
}

int pxe_clipboard_set(const char* text) {
    return (__pxe_r0_api && __pxe_r0_api->clipboard_op)
        ? __pxe_r0_api->clipboard_op(1, (char*)(uintptr_t)text, 0) : -1;
}

void pxe_notify_banner(const char* message) {
    if (__pxe_r0_api && __pxe_r0_api->notify_banner) __pxe_r0_api->notify_banner(message);
}

void pxe_beep(void) {
    if (__pxe_r0_api && __pxe_r0_api->beep) __pxe_r0_api->beep();
}

const void* __pxe_get_cjk_font_table(void) {
    if (__pxe_r0_api &&
        __pxe_r0_api->struct_size >= sizeof(pxe_ring0_api_t) &&
        __pxe_r0_api->get_cjk_font) {
        return __pxe_r0_api->get_cjk_font();
    }
    return (const void*)0;
}

int pxe_ttf_available(void) {
    if (__pxe_r0_api &&
        __pxe_r0_api->struct_size >= sizeof(pxe_ring0_api_t) &&
        __pxe_r0_api->get_ttf_shm &&
        __pxe_r0_api->draw_text_ttf &&
        __pxe_r0_api->measure_text_ttf) {
        size_t sz = 0;
        return (__pxe_r0_api->get_ttf_shm(&sz) != (const void*)0 && sz > 0) ? 1 : 0;
    }
    return 0;
}

void pxe_draw_text_ttf(const pxe_win_surface_t* surf, int x, int y,
                       const char* text, uint32_t rgb32_fg,
                       int size_px, uint32_t flags) {
    if (!surf || !text) return;
    if (surf->format == PXE_CANVAS_RGB32 &&
        __pxe_r0_api &&
        __pxe_r0_api->struct_size >= sizeof(pxe_ring0_api_t) &&
        __pxe_r0_api->draw_text_ttf &&
        pxe_ttf_available()) {
        __pxe_r0_api->draw_text_ttf(surf, x, y, text, rgb32_fg, size_px, flags);
        return;
    }
    if (size_px > 0 && size_px <= 12) pxe_draw_text_small(surf, x, y, text, rgb32_fg);
    else                              pxe_draw_text(surf, x, y, text, rgb32_fg);
}

int pxe_text_width_ttf(const char* text, int size_px, uint32_t flags) {
    if (!text) return 0;
    if (__pxe_r0_api &&
        __pxe_r0_api->struct_size >= sizeof(pxe_ring0_api_t) &&
        __pxe_r0_api->measure_text_ttf &&
        pxe_ttf_available()) {
        return __pxe_r0_api->measure_text_ttf(text, size_px, flags);
    }
    return (size_px > 0 && size_px <= 12) ? pxe_text_width_small(text) : pxe_text_width(text);
}

/* =========================================================================
 * Filesystem (<pxe/fs.h>)
 * ========================================================================= */

int pxe_open(const char* path) {
    return (__pxe_r0_api && __pxe_r0_api->fs_open)
        ? __pxe_r0_api->fs_open(path) : -1;
}

int pxe_create(const char* path) {
    return (__pxe_r0_api && __pxe_r0_api->fs_create)
        ? __pxe_r0_api->fs_create(path) : -1;
}

int pxe_read(int fd, void* buf, size_t count) {
    return (__pxe_r0_api && __pxe_r0_api->fs_read)
        ? __pxe_r0_api->fs_read(fd, buf, count) : -1;
}

int pxe_write(int fd, const void* buf, size_t count) {
    return (__pxe_r0_api && __pxe_r0_api->fs_write)
        ? __pxe_r0_api->fs_write(fd, buf, count) : -1;
}

int pxe_seek(int fd, uint64_t offset) {
    return (__pxe_r0_api && __pxe_r0_api->fs_seek)
        ? __pxe_r0_api->fs_seek(fd, offset) : -1;
}

int pxe_close(int fd) {
    return (__pxe_r0_api && __pxe_r0_api->fs_close)
        ? __pxe_r0_api->fs_close(fd) : -1;
}

int pxe_stat(const char* path, pxe_dirent_t* out) {
    return (__pxe_r0_api && __pxe_r0_api->fs_stat)
        ? __pxe_r0_api->fs_stat(path, out) : -1;
}

int pxe_read_file(const char* path, void* buf, size_t max_size) {
    return (__pxe_r0_api && __pxe_r0_api->fs_read_file)
        ? __pxe_r0_api->fs_read_file(path, buf, max_size) : -1;
}

int pxe_write_file(const char* path, const void* buf, size_t size) {
    return (__pxe_r0_api && __pxe_r0_api->fs_write_file)
        ? __pxe_r0_api->fs_write_file(path, buf, size) : -1;
}

int pxe_copy_file(const char* src_path, const char* dst_path,
                  void (*progress_cb)(uint64_t copied, uint64_t total)) {
    if (!src_path || !dst_path) return -1;
    pxe_dirent_t st;
    if (pxe_stat(src_path, &st) != 0 || st.is_dir) return -1;

    int src_fd = pxe_open(src_path);
    if (src_fd < 0) return -1;

    int dst_fd = pxe_create(dst_path);
    if (dst_fd < 0) {
        pxe_close(src_fd);
        return -1;
    }

    if (st.size == 0) {
        pxe_close(dst_fd);
        pxe_close(src_fd);
        if (progress_cb) progress_cb(0, 0);
        return 0;
    }

    const size_t chunk_sz = 65536u;
    uint8_t* buf = (uint8_t*)malloc(chunk_sz);
    if (!buf) {
        pxe_close(dst_fd);
        pxe_close(src_fd);
        pxe_unlink(dst_path);
        return -1;
    }

    uint64_t copied = 0;
    int ok = 1;
    while (copied < st.size) {
        uint64_t rem = st.size - copied;
        size_t want = (rem > (uint64_t)chunk_sz) ? chunk_sz : (size_t)rem;
        int n = pxe_read(src_fd, buf, want);
        if (n <= 0) {
            ok = 0;
            break;
        }
        int off = 0;
        while (off < n) {
            int w = pxe_write(dst_fd, buf + off, (size_t)(n - off));
            if (w <= 0) {
                ok = 0;
                break;
            }
            off += w;
        }
        if (!ok) break;
        copied += (uint64_t)n;
        if (progress_cb) progress_cb(copied, st.size);
    }

    free(buf);
    pxe_close(dst_fd);
    pxe_close(src_fd);

    if (!ok || copied != st.size) {
        pxe_unlink(dst_path);
        return -1;
    }
    return 0;
}

int pxe_listdir(const char* path, pxe_dirent_t* out_entries, int max_entries) {
    return (__pxe_r0_api && __pxe_r0_api->fs_listdir)
        ? __pxe_r0_api->fs_listdir(path, out_entries, max_entries) : -1;
}

int pxe_mkdir(const char* path) {
    return (__pxe_r0_api && __pxe_r0_api->fs_mkdir)
        ? __pxe_r0_api->fs_mkdir(path) : -1;
}

int pxe_unlink(const char* path) {
    return (__pxe_r0_api && __pxe_r0_api->fs_unlink)
        ? __pxe_r0_api->fs_unlink(path) : -1;
}

int pxe_rename(const char* old_path, const char* new_path) {
    return (__pxe_r0_api && __pxe_r0_api->fs_rename)
        ? __pxe_r0_api->fs_rename(old_path, new_path) : -1;
}

int pxe_get_drives(pxe_drive_info_t* out_drives, int max_drives) {
    return (__pxe_r0_api && __pxe_r0_api->fs_get_drives)
        ? __pxe_r0_api->fs_get_drives(out_drives, max_drives) : -1;
}

int pxe_eject_drive(char drive_letter) {
    return (__pxe_r0_api && __pxe_r0_api->fs_eject)
        ? __pxe_r0_api->fs_eject(drive_letter) : -1;
}

/* =========================================================================
 * Audio Engine (<pxe/audio.h>)
 * ========================================================================= */

int pxe_audio_play_file(const char* path) {
    return (__pxe_r0_api && __pxe_r0_api->audio_cmd)
        ? __pxe_r0_api->audio_cmd(PXE_AUD_PLAY_FILE, 0, path, (void*)0) : -1;
}

void pxe_audio_pause(void) {
    if (__pxe_r0_api && __pxe_r0_api->audio_cmd) {
        (void)__pxe_r0_api->audio_cmd(PXE_AUD_PAUSE, 0, (const char*)0, (void*)0);
    }
}

void pxe_audio_resume(void) {
    if (__pxe_r0_api && __pxe_r0_api->audio_cmd) {
        (void)__pxe_r0_api->audio_cmd(PXE_AUD_RESUME, 0, (const char*)0, (void*)0);
    }
}

void pxe_audio_stop(void) {
    if (__pxe_r0_api && __pxe_r0_api->audio_cmd) {
        (void)__pxe_r0_api->audio_cmd(PXE_AUD_STOP, 0, (const char*)0, (void*)0);
    }
}

void pxe_audio_seek(uint32_t seconds) {
    if (__pxe_r0_api && __pxe_r0_api->audio_cmd) {
        (void)__pxe_r0_api->audio_cmd(PXE_AUD_SEEK, (int)seconds, (const char*)0, (void*)0);
    }
}

void pxe_audio_set_volume(int volume) {
    if (__pxe_r0_api && __pxe_r0_api->audio_cmd) {
        (void)__pxe_r0_api->audio_cmd(PXE_AUD_SET_VOLUME, volume, (const char*)0, (void*)0);
    }
}

void pxe_audio_toggle_mute(void) {
    if (__pxe_r0_api && __pxe_r0_api->audio_cmd) {
        (void)__pxe_r0_api->audio_cmd(PXE_AUD_TOGGLE_MUTE, 0, (const char*)0, (void*)0);
    }
}

int pxe_audio_get_status(pxe_audio_status_t* out_status) {
    return (__pxe_r0_api && __pxe_r0_api->audio_cmd)
        ? __pxe_r0_api->audio_cmd(PXE_AUD_GET_STATUS, 0, (const char*)0, out_status) : -1;
}

int pxe_audio_feed_pcm(const void* samples, uint32_t sample_count,
                       int src_rate, int src_channels, int src_bits, int src_float) {
    if (!__pxe_r0_api || !__pxe_r0_api->audio_cmd) return -1;
    pxe_pcm_chunk_t chunk;
    chunk.samples      = samples;
    chunk.sample_count = sample_count;
    chunk.src_rate     = src_rate;
    chunk.src_channels = src_channels;
    chunk.src_bits     = src_bits;
    chunk.src_float    = src_float;
    return __pxe_r0_api->audio_cmd(PXE_AUD_FEED_PCM, 0, (const char*)0, &chunk);
}

int pxe_audio_stream_open(int sample_rate, int channels, int bit_depth, int low_latency) {
    if (!__pxe_r0_api || !__pxe_r0_api->audio_cmd) return -1;
    pxe_audio_stream_cfg_t cfg;
    cfg.sample_rate = sample_rate;
    cfg.channels    = channels;
    cfg.bit_depth   = bit_depth;
    cfg.low_latency = low_latency;
    return __pxe_r0_api->audio_cmd(PXE_AUD_STREAM_OPEN, 0, (const char*)0, &cfg);
}

void pxe_audio_stream_flush(void) {
    if (__pxe_r0_api && __pxe_r0_api->audio_cmd) {
        (void)__pxe_r0_api->audio_cmd(PXE_AUD_STREAM_FLUSH, 0, (const char*)0, (void*)0);
    }
}

int pxe_audio_get_timing(pxe_audio_timing_t* out_timing) {
    return (__pxe_r0_api && __pxe_r0_api->audio_cmd)
        ? __pxe_r0_api->audio_cmd(PXE_AUD_GET_TIMING, 0, (const char*)0, out_timing) : -1;
}

/* =========================================================================
 * Privileged Ring 0 Introspection & Hardware Wrappers (<pxe/ring0.h>)
 * ========================================================================= */

int pxe_r0_enum_processes(pxe_r0_proc_info_t* out_list, int max_count) {
    return (__pxe_r0_api && __pxe_r0_api->enum_processes)
        ? __pxe_r0_api->enum_processes(out_list, max_count) : -1;
}

int pxe_r0_kill_process(uint32_t pid, int exit_code) {
    return (__pxe_r0_api && __pxe_r0_api->kill_process)
        ? __pxe_r0_api->kill_process(pid, exit_code) : -1;
}

int pxe_r0_focus_process_window(uint32_t pid) {
    return (__pxe_r0_api && __pxe_r0_api->focus_process_window)
        ? __pxe_r0_api->focus_process_window(pid) : -1;
}

void pxe_r0_get_memory_summary(pxe_r0_mem_info_t* out) {
    if (__pxe_r0_api && __pxe_r0_api->get_memory_summary) {
        __pxe_r0_api->get_memory_summary(out);
    }
}

int pxe_r0_enum_pci_devices(pxe_r0_pci_info_t* out, int max_count) {
    return (__pxe_r0_api && __pxe_r0_api->enum_pci_devices)
        ? __pxe_r0_api->enum_pci_devices(out, max_count) : -1;
}

int pxe_r0_enum_usb_devices(pxe_r0_usb_info_t* out, int max_count) {
    return (__pxe_r0_api && __pxe_r0_api->enum_usb_devices)
        ? __pxe_r0_api->enum_usb_devices(out, max_count) : -1;
}

int pxe_r0_enum_pdv_drivers(pxe_r0_pdv_info_t* out, int max_count) {
    return (__pxe_r0_api && __pxe_r0_api->enum_pdv_drivers)
        ? __pxe_r0_api->enum_pdv_drivers(out, max_count) : -1;
}

int pxe_r0_load_pdv_file(const char* pdv_path) {
    return (__pxe_r0_api && __pxe_r0_api->load_pdv_file)
        ? __pxe_r0_api->load_pdv_file(pdv_path) : -1;
}

int pxe_r0_rescan_pdevice_dir(void) {
    return (__pxe_r0_api && __pxe_r0_api->rescan_pdevice_dir)
        ? __pxe_r0_api->rescan_pdevice_dir() : -1;
}

int pxe_r0_enum_disks_and_parts(pxe_r0_part_info_t* out, int max_count) {
    return (__pxe_r0_api && __pxe_r0_api->enum_disks_and_parts)
        ? __pxe_r0_api->enum_disks_and_parts(out, max_count) : -1;
}

int pxe_r0_format_partition(int part_idx, int fs_type, const char* label) {
    return (__pxe_r0_api && __pxe_r0_api->format_partition)
        ? __pxe_r0_api->format_partition(part_idx, fs_type, label) : -1;
}

int pxe_r0_raw_disk_rw(int disk_id, uint64_t lba, uint32_t count, void* buf, bool is_write) {
    return (__pxe_r0_api && __pxe_r0_api->raw_disk_rw)
        ? __pxe_r0_api->raw_disk_rw(disk_id, lba, count, buf, is_write ? 1 : 0) : -1;
}

int pxe_r0_vfs_remount_all(void) {
    return (__pxe_r0_api && __pxe_r0_api->vfs_remount_all)
        ? __pxe_r0_api->vfs_remount_all() : -1;
}

void pxe_r0_power_control(int action) {
    if (__pxe_r0_api && __pxe_r0_api->power_control) {
        __pxe_r0_api->power_control(action);
    }
}

int pxe_r0_sync_filesystems(void) {
    return (__pxe_r0_api && __pxe_r0_api->sync_filesystems)
        ? __pxe_r0_api->sync_filesystems() : -1;
}

int pxe_r0_init_uninit_disk(void) {
    return (__pxe_r0_api && __pxe_r0_api->init_uninit_disk)
        ? __pxe_r0_api->init_uninit_disk() : -1;
}

int pxe_r0_get_cpu_stats(pxe_r0_cpu_summary_t* out_summary,
                         pxe_r0_cpu_core_stat_t* out_cores, int max_cores) {
    if (__pxe_r0_api &&
        __pxe_r0_api->struct_size >= sizeof(pxe_ring0_api_t) &&
        __pxe_r0_api->get_cpu_stats) {
        return __pxe_r0_api->get_cpu_stats(out_summary, out_cores, max_cores);
    }
    return -1;
}
