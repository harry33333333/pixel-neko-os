#include "../../include/neko_abi.h"
#include <pxe/sys.h>
#include <pxe/mem.h>
#include <pxe/str.h>
#include <pxe/gui.h>
#include <pxe/fs.h>
#include <pxe/audio.h>

static inline long _pxe_syscall0(long num) {
    long ret = num;
    __asm__ volatile (
        "syscall"
        : "+a"(ret)
        :
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline long _pxe_syscall1(long num, long a0) {
    long ret = num;
    __asm__ volatile (
        "syscall"
        : "+a"(ret)
        : "D"(a0)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline long _pxe_syscall2(long num, long a0, long a1) {
    long ret = num;
    __asm__ volatile (
        "syscall"
        : "+a"(ret)
        : "D"(a0), "S"(a1)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline long _pxe_syscall3(long num, long a0, long a1, long a2) {
    long ret = num;
    __asm__ volatile (
        "syscall"
        : "+a"(ret)
        : "D"(a0), "S"(a1), "d"(a2)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline long _pxe_syscall4(long num, long a0, long a1, long a2, long a3) {
    register long r10 __asm__("r10") = a3;
    long ret = num;
    __asm__ volatile (
        "syscall"
        : "+a"(ret)
        : "D"(a0), "S"(a1), "d"(a2), "r"(r10)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline long _pxe_syscall5(long num, long a0, long a1, long a2, long a3, long a4) {
    register long r10 __asm__("r10") = a3;
    register long r8 __asm__("r8") = a4;
    long ret = num;
    __asm__ volatile (
        "syscall"
        : "+a"(ret)
        : "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8)
        : "rcx", "r11", "memory"
    );
    return ret;
}

/* =========================================================================
 * System Runtime (<pxe/sys.h>)
 * ========================================================================= */

void pxe_exit(int status) {
    (void)_pxe_syscall1(NEKO_SYSCALL_EXIT, (long)status);
    for (;;) {
        __asm__ volatile ("pause");
    }
}

int pxe_getpid(void) {
    return (int)_pxe_syscall0(NEKO_SYSCALL_GETPID);
}

void pxe_yield(void) {
    (void)_pxe_syscall0(NEKO_SYSCALL_YIELD);
}

void pxe_sleep_ms(uint32_t ms) {
    uint64_t ticks = (ms + 9u) / 10u;
    if (ms > 0 && ticks == 0) ticks = 1;
    (void)_pxe_syscall1(NEKO_SYSCALL_SLEEP, (long)ticks);
}

void pxe_sleep_us(uint64_t us) {
    (void)_pxe_syscall1(NEKO_SYSCALL_SLEEP_US, (long)us);
}

uint64_t pxe_get_ticks(void) {
    return (uint64_t)_pxe_syscall0(NEKO_SYSCALL_GETTICKS);
}

uint64_t pxe_get_time_ns(void) {
    return (uint64_t)_pxe_syscall0(NEKO_SYSCALL_GET_TIME_NS);
}

uint64_t pxe_get_ticks_ms(void) {
    return pxe_get_time_ns() / 1000000ULL;
}

void* pxe_shm_attach(uint64_t shm_id) {
    long rc = _pxe_syscall1(NEKO_SYSCALL_SHM_ATTACH, (long)shm_id);
    if (rc < 0) return NULL;
    return (void*)(uintptr_t)rc;
}

int pxe_spawn(const char* path, int argc, const char* const* argv) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_SPAWN, (long)path, (long)argc, (long)argv);
}

int pxe_waitpid(int pid, int* out_status) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_WAITPID, (long)pid, (long)out_status);
}

_Static_assert(PXE_NET_REQUEST_MAX == NEKO_NET_REQUEST_MAX, "network request ABI");
_Static_assert(PXE_NET_REPLY_MAX == NEKO_NET_REPLY_MAX, "network reply ABI");

static int net_begin_request(uint32_t op, uint32_t ip, uint16_t port,
                             int timeout, const void* data, size_t len) {
    if (timeout < 0 || len > NEKO_NET_REQUEST_MAX || (len && !data)) return -NEKO_EINVAL;
    neko_net_request_t request = { .operation = op, .ip = ip, .port = port,
        .timeout_ms = (uint32_t)timeout, .length = (uint32_t)len };
    if (len) memcpy(request.data, data, len);
    return (int)_pxe_syscall1(NEKO_SYSCALL_NET_BEGIN, (long)&request);
}

int pxe_net_poll(int handle, uint32_t* value) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_NET_STATUS, handle, (long)value);
}

int pxe_net_read(int handle, size_t offset, void* dst, size_t cap) {
    if (cap > NEKO_NET_READ_MAX) cap = NEKO_NET_READ_MAX;
    if (!cap) return 0;
    return (int)_pxe_syscall4(NEKO_SYSCALL_NET_READ, handle, (long)offset, (long)dst, (long)cap);
}

void pxe_net_close(int handle) {
    (void)_pxe_syscall1(NEKO_SYSCALL_NET_CLOSE, handle);
}

static int net_wait_request(int handle, uint32_t* value) {
    if (handle < 0) return handle;
    int status;
    while (!(status = pxe_net_poll(handle, value))) pxe_sleep_ms(10);
    pxe_net_close(handle);
    return status == 1 ? 0 : status;
}

int pxe_net_ping(uint32_t ip, int timeout_ms) {
    uint32_t value;
    int rc = net_wait_request(net_begin_request(NEKO_NET_PING, ip, 0, timeout_ms, NULL, 0), &value);
    return rc < 0 ? rc : (int)value;
}

int pxe_net_dhcp(void) {
    uint32_t value;
    return net_wait_request(net_begin_request(NEKO_NET_DHCP, 0, 0, 4500, NULL, 0), &value);
}

int pxe_net_resolve_begin(const char* name) {
    if (!name) return -NEKO_EINVAL;
    size_t len = 0;
    while (len <= 254 && name[len]) ++len;
    if (!len || len > 254) return -NEKO_EINVAL;
    return net_begin_request(NEKO_NET_RESOLVE, 0, 0, 4500, name, len);
}

int pxe_net_resolve(const char* name, uint32_t* out_ip) {
    return net_wait_request(pxe_net_resolve_begin(name), out_ip);
}

int pxe_net_tcp_probe(uint32_t ip, uint16_t port, int timeout_ms) {
    uint32_t value;
    return net_wait_request(net_begin_request(NEKO_NET_TCP_PROBE, ip, port, timeout_ms, NULL, 0), &value);
}

int pxe_net_exchange_begin(uint32_t ip, uint16_t port, const void* data, size_t len) {
    return net_begin_request(NEKO_NET_TCP_EXCHANGE, ip, port, 10000, data, len);
}

void pxe_debug_log(const char* msg) {
    if (!msg) return;
    (void)_pxe_syscall3(NEKO_SYSCALL_WRITE, 1, (long)msg, (long)strlen(msg));
}

int pxe_getrandom(void* buf, size_t len) {
    if (!buf && len) return -NEKO_EINVAL;
    return (int)_pxe_syscall3(NEKO_SYSCALL_GETRANDOM, (long)buf, (long)len, 0);
}

int pxe_get_rtc_time(pxe_rtc_time_t* out) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_GET_RTC, (long)out);
}

int pxe_sys_get_basic_info(pxe_basic_sysinfo_t* out) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_GET_SYSINFO, (long)out);
}

int pxe_display_get_caps(pxe_display_caps_t* out) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_GET_DISP_CAPS, (long)out);
}

int pxe_display_set_mode(int width, int height, int bpp) {
    int wh = (width & 0xFFFF) | ((height & 0xFFFF) << 16);
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_RESOLUTION,
                              (long)wh, (long)bpp, 0);
}

int pxe_display_apply_mode(int width, int height, int bpp) {
    int wh = (width & 0xFFFF) | ((height & 0xFFFF) << 16);
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_APPLY_RESOLUTION,
                              (long)wh, (long)bpp, 0);
}

int pxe_display_set_mode_ex(int width, int height, int bpp, int refresh_hz) {
    int wh = (width & 0xFFFF) | ((height & 0xFFFF) << 16);
    int br = (bpp & 0xFFFF) | (((refresh_hz > 0 ? refresh_hz : 0) & 0xFFFF) << 16);
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_RESOLUTION,
                              (long)wh, (long)br, 0);
}

int pxe_display_apply_mode_ex(int width, int height, int bpp, int refresh_hz) {
    int wh = (width & 0xFFFF) | ((height & 0xFFFF) << 16);
    int br = (bpp & 0xFFFF) | (((refresh_hz > 0 ? refresh_hz : 0) & 0xFFFF) << 16);
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_APPLY_RESOLUTION,
                              (long)wh, (long)br, 0);
}

int pxe_system_reboot(void) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SYSTEM_REBOOT,
                              0, 0, 0);
}

int pxe_desktop_set_pattern(int pattern) {
    (void)pattern;
    return 0; /* ABI compat stub: 8x8 desktop patterns were removed */
}

int pxe_desktop_set_color(uint32_t rgb) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_DESKTOP_COLOR,
                              (long)(rgb & 0x00FFFFFFu), 0, 0);
}

int pxe_desktop_set_wallpaper(const char* path, int mode) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_WALLPAPER,
                              (long)mode, 0, (long)path);
}

int pxe_desktop_set_wallpaper_mode(int mode) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_WALLPAPER_MODE,
                              (long)mode, 0, 0);
}

int pxe_desktop_clear_wallpaper(void) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_CLEAR_WALLPAPER,
                              0, 0, 0);
}

int pxe_desktop_restore_default_wallpaper(void) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_RESTORE_DEFAULT,
                              0, 0, 0);
}

int pxe_clock_set_options(int show_date, int show_seconds) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG,
                              PXE_CFG_SET_CLOCK_OPTIONS,
                              show_date ? 1 : 0,
                              show_seconds ? 1 : 0, 0);
}

int pxe_mouse_set_speed(int speed) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_MOUSE_SPEED,
                              (long)speed, 0, 0);
}

int pxe_set_drag_full_window(int enabled) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_DRAG_FULL_WIN,
                              enabled ? 1 : 0, 0, 0);
}

int pxe_set_resize_full_window(int enabled) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_RESIZE_FULL_WIN,
                              enabled ? 1 : 0, 0, 0);
}

int pxe_set_language(int lang) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_LANG,
                              lang ? 1 : 0, 0, 0);
}

int pxe_is_zh(void) {
    pxe_basic_sysinfo_t info;
    if (pxe_sys_get_basic_info(&info) == 0) {
        return info.ui_lang != PXE_LANG_EN;
    }
    return 1;
}

int pxe_settings_save(void) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SAVE_SETTINGS,
                              0, 0, 0);
}

int pxe_system_shutdown(void) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SYSTEM_SHUTDOWN,
                              0, 0, 0);
}

int pxe_kill_pid(uint32_t pid) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_KILL_PID,
                              (long)pid, 0, 0);
}

int pxe_beep_tone(int freq_hz, int duration_ms) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_BEEP_TONE,
                              (long)freq_hz, (long)duration_ms, 0);
}

int pxe_desktop_shell_ctl(int op) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_DESKTOP_SHELL,
                              (long)op, 0, 0);
}

int pxe_ime_set_cursor_pos(int client_x, int client_y) {
    int xy = (client_x & 0xFFFF) | ((client_y & 0xFFFF) << 16);
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_SET_IME_POS,
                              (long)xy, 0, 0);
}

int pxe_notify_desktop(void) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_NOTIFY_DESKTOP,
                              0, 0, 0);
}

int pxe_get_ime_phrase_count(void) {
    int rc = (int)_pxe_syscall4(NEKO_SYSCALL_SYS_CONFIG, PXE_CFG_IME_STATUS,
                                0, 0, 0);
    return rc > 0 ? rc : 0;
}

/* =========================================================================
 * Theme session control (<pxe/sys.h>, Phase 4 SYS_THEME_CTL = 103)
 * ========================================================================= */

int pxe_theme_ctl(uint32_t op, const pxe_theme_desc_t* desc, const char* theme_path) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_THEME_CTL, (long)op,
                              (long)desc, (long)theme_path);
}

int pxe_theme_get_current(pxe_theme_desc_t* out_desc, char* out_path, uint32_t out_path_cap) {
    /* Kernel convention: rdi = op, rsi = out_desc, rdx = out_path, r10 = cap. */
    return (int)_pxe_syscall4(NEKO_SYSCALL_THEME_CTL, (long)PXE_THEME_GET_CURRENT,
                              (long)out_desc, (long)out_path, (long)out_path_cap);
}

/* =========================================================================
 * Userland Heap Allocator (<pxe/mem.h>) backed by NEKO_SYSCALL_SBRK
 * ========================================================================= */

#define PXE_HEAP_MAGIC 0x50584548u /* 'PXEH' */

typedef struct pxe_mblk {
    size_t size;
    uint32_t magic;
    uint32_t free;
    struct pxe_mblk* prev;
    struct pxe_mblk* next;
} __attribute__((aligned(16))) pxe_mblk_t;

static pxe_mblk_t* g_heap_head = (pxe_mblk_t*)0;
static pxe_mblk_t* g_heap_tail = (pxe_mblk_t*)0;
static volatile uint32_t g_heap_spin = 0u;

static inline void heap_lock(void) {
    while (__atomic_exchange_n(&g_heap_spin, 1u, __ATOMIC_ACQUIRE) != 0u) {
        __asm__ volatile ("pause" : : : "memory");
    }
}

static inline void heap_unlock(void) {
    __atomic_store_n(&g_heap_spin, 0u, __ATOMIC_RELEASE);
}

void* pxe_sbrk(intptr_t delta) {
    long ret = _pxe_syscall1(NEKO_SYSCALL_SBRK, (long)delta);
    if (ret < 0) return (void*)(intptr_t)-1;
    return (void*)(uintptr_t)ret;
}

static void heap_split(pxe_mblk_t* blk, size_t need) {
    if (blk->size >= need + sizeof(pxe_mblk_t) + 32u) {
        pxe_mblk_t* rem = (pxe_mblk_t*)((uint8_t*)(blk + 1) + need);
        rem->size  = blk->size - need - sizeof(pxe_mblk_t);
        rem->magic = PXE_HEAP_MAGIC;
        rem->free  = 1u;
        rem->prev  = blk;
        rem->next  = blk->next;
        if (blk->next) {
            blk->next->prev = rem;
        } else {
            g_heap_tail = rem;
        }
        blk->next = rem;
        blk->size = need;
    }
}

void* malloc(size_t size) {
    if (size == 0) size = 16;
    size = (size + 15u) & ~((size_t)15u);

    heap_lock();
    for (pxe_mblk_t* cur = g_heap_head; cur; cur = cur->next) {
        if (cur->free && cur->size >= size) {
            cur->free = 0u;
            heap_split(cur, size);
            heap_unlock();
            return (void*)(cur + 1);
        }
    }

    size_t req = sizeof(pxe_mblk_t) + size;
    size_t chunk = (req + 65535u) & ~((size_t)65535u);
    void* mem = pxe_sbrk((intptr_t)chunk);
    if (mem == (void*)(intptr_t)-1) {
        heap_unlock();
        return (void*)0;
    }

    pxe_mblk_t* blk = (pxe_mblk_t*)mem;
    blk->size  = chunk - sizeof(pxe_mblk_t);
    blk->magic = PXE_HEAP_MAGIC;
    blk->free  = 0u;
    blk->prev  = g_heap_tail;
    blk->next  = (pxe_mblk_t*)0;
    if (g_heap_tail) {
        g_heap_tail->next = blk;
    } else {
        g_heap_head = blk;
    }
    g_heap_tail = blk;

    heap_split(blk, size);
    heap_unlock();
    return (void*)(blk + 1);
}

void free(void* ptr) {
    if (!ptr) return;
    heap_lock();
    pxe_mblk_t* blk = ((pxe_mblk_t*)ptr) - 1;
    if (blk->magic != PXE_HEAP_MAGIC || blk->free) {
        heap_unlock();
        return;
    }
    blk->free = 1u;

    if (blk->next && blk->next->magic == PXE_HEAP_MAGIC && blk->next->free &&
        (uint8_t*)(blk + 1) + blk->size == (uint8_t*)blk->next) {
        pxe_mblk_t* nxt = blk->next;
        blk->size += sizeof(pxe_mblk_t) + nxt->size;
        blk->next = nxt->next;
        if (nxt->next) nxt->next->prev = blk;
        else g_heap_tail = blk;
    }

    if (blk->prev && blk->prev->magic == PXE_HEAP_MAGIC && blk->prev->free &&
        (uint8_t*)(blk->prev + 1) + blk->prev->size == (uint8_t*)blk) {
        pxe_mblk_t* prv = blk->prev;
        prv->size += sizeof(pxe_mblk_t) + blk->size;
        prv->next = blk->next;
        if (blk->next) blk->next->prev = prv;
        else g_heap_tail = prv;
    }
    heap_unlock();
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
    if (!ptr) return malloc(size);
    if (size == 0) {
        free(ptr);
        return (void*)0;
    }
    size_t aligned = (size + 15u) & ~((size_t)15u);
    heap_lock();
    pxe_mblk_t* blk = ((pxe_mblk_t*)ptr) - 1;
    if (blk->magic != PXE_HEAP_MAGIC) {
        heap_unlock();
        return (void*)0;
    }
    if (blk->size >= aligned) {
        heap_split(blk, aligned);
        heap_unlock();
        return ptr;
    }
    size_t old_size = blk->size;
    heap_unlock();

    void* next_ptr = malloc(aligned);
    if (!next_ptr) return (void*)0;
    memcpy(next_ptr, ptr, old_size);
    free(ptr);
    return next_ptr;
}

/* =========================================================================
 * GUI & Windowing (<pxe/gui.h>)
 * ========================================================================= */

int __pxe_ttf_metrics_active = 0;

int pxe_win_create(const pxe_win_desc_t* desc, pxe_win_surface_t* out_surface) {
    int rc = (int)_pxe_syscall2(NEKO_SYSCALL_WIN_CREATE, (long)desc, (long)out_surface);
    if (rc >= 0 && desc && desc->format == PXE_CANVAS_RGB32) {
        __pxe_ttf_metrics_active = 1;
    }
    return rc;
}

int pxe_win_destroy(int win_id) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_WIN_DESTROY, (long)win_id);
}

int pxe_win_set_title(int win_id, const char* title) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_WIN_SET_TITLE, (long)win_id, (long)title);
}

int pxe_win_set_menu(int win_id, const pxe_menu_bar_t* menu_bar) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_WIN_SET_MENU, (long)win_id, (long)menu_bar);
}

int pxe_win_get_surface(int win_id, pxe_win_surface_t* out_surface) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_WIN_GET_SURF, (long)win_id, (long)out_surface);
}

int pxe_win_swap_buffer(int win_id, pxe_win_surface_t* out_surface) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_WIN_SWAP_BUF, (long)win_id, (long)out_surface);
}

int pxe_win_present(int win_id) {
    return (int)_pxe_syscall5(NEKO_SYSCALL_WIN_PRESENT, (long)win_id, 0, 0, -1, -1);
}

int pxe_win_present_rect(int win_id, int x, int y, int w, int h) {
    return (int)_pxe_syscall5(NEKO_SYSCALL_WIN_PRESENT, (long)win_id, (long)x, (long)y, (long)w, (long)h);
}

int pxe_win_set_state(int win_id, int state) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_WIN_SET_STATE, (long)win_id, (long)state);
}

int pxe_win_get_state(int win_id) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_WIN_SET_STATE, (long)win_id, (long)PXE_WIN_STATE_QUERY);
}

int pxe_win_set_cursor_visible(int win_id, int visible) {
    int op = visible ? PXE_WIN_STATE_CURSOR_SHOW : PXE_WIN_STATE_CURSOR_HIDE;
    return (int)_pxe_syscall2(NEKO_SYSCALL_WIN_SET_STATE, (long)win_id, (long)op);
}

/* =========================================================================
 * Phase 2: full-duplex socket and network control API
 * ========================================================================= */
int pxe_sock_open(int type) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_OPEN, NEKO_AF_INET, (long)type, 0);
}

int pxe_sock_connect(int fd, uint32_t ip, uint16_t port) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_CONNECT, (long)fd, (long)ip, (long)port);
}

int pxe_sock_connect_host(int fd, const char* host, uint16_t port) {
    if (!host || !host[0]) return -NEKO_EINVAL;
    uint32_t ip = 0;
    unsigned octet = 0, seen = 0, parts = 0;
    int is_ip = 1;
    for (const char* p = host; *p; ++p) {
        if (*p >= '0' && *p <= '9') {
            octet = octet * 10 + (unsigned)(*p - '0');
            if (octet > 255) { is_ip = 0; break; }
            seen = 1;
        } else if (*p == '.') {
            if (!seen) { is_ip = 0; break; }
            ip = (ip << 8) | octet;
            octet = 0; seen = 0; parts++;
        } else { is_ip = 0; break; }
    }
    if (is_ip && seen && parts == 3) {
        ip = (ip << 8) | octet;
    } else {
        int rc = pxe_net_resolve(host, &ip);
        if (rc < 0) return rc;
    }
    return pxe_sock_connect(fd, ip, port);
}

int pxe_sock_send(int fd, const void* data, size_t len) {
    if (!data && len) return -NEKO_EINVAL;
    return (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_SEND, (long)fd, (long)data, (long)len);
}

int pxe_sock_recv(int fd, void* data, size_t len) {
    if (!data && len) return -NEKO_EINVAL;
    return (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_RECV, (long)fd, (long)data, (long)len);
}

int pxe_sock_shutdown(int fd, int how) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_SOCK_SHUTDOWN, (long)fd, (long)how);
}

int pxe_sock_close(int fd) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_SOCK_CLOSE, (long)fd);
}

int pxe_sock_poll(int fd, int events, int timeout_ms) {
    uint64_t deadline = timeout_ms > 0
        ? pxe_get_time_ns() + (uint64_t)timeout_ms * 1000000ULL : 0;
    for (;;) {
        pxe_pollfd_t pfd = { .fd = fd, .events = (int16_t)events, .revents = 0 };
        int rc = (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_POLL, (long)&pfd, 1, 0);
        if (rc < 0) return rc;
        if (pfd.revents) return (int)pfd.revents;
        if (timeout_ms <= 0) return 0;
        uint64_t now = pxe_get_time_ns();
        if (now >= deadline) return 0;
        uint64_t remain_ms = (deadline - now + 999999ULL) / 1000000ULL;
        uint32_t slice = remain_ms > 20ULL ? 20u : (uint32_t)remain_ms;
        if (!slice) slice = 1;
        /* Kernel blocks this syscall for a slice and returns 0 on wake. */
        pxe_pollfd_t wait_fd = { .fd = fd, .events = (int16_t)events, .revents = 0 };
        rc = (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_POLL, (long)&wait_fd, 1, (long)slice);
        if (rc < 0) return rc;
        if (wait_fd.revents) return (int)wait_fd.revents;
    }
}

void pxe_net_ctrl_init(pxe_net_ctrl_t* req, uint32_t cmd) {
    if (!req) return;
    memset(req, 0, sizeof(*req));
    req->cmd = cmd;
}

int pxe_net_ctrl(pxe_net_ctrl_t* req) {
    if (!req) return -NEKO_EINVAL;
    return (int)_pxe_syscall3(NEKO_SYSCALL_NET_CTRL, (long)req->cmd, (long)req,
                              (long)sizeof(*req));
}

int pxe_win_poll_event(int win_id, pxe_event_t* out_ev) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_WIN_POLL_EV, (long)win_id, (long)out_ev, 0);
}

int pxe_win_wait_event(int win_id, pxe_event_t* out_ev) {
    int rc;
    do {
        rc = (int)_pxe_syscall3(NEKO_SYSCALL_WIN_POLL_EV, (long)win_id, (long)out_ev, 1);
    } while (rc == 0);
    return rc;
}

int pxe_clipboard_get(char* buf, size_t max_len) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_CLIPBOARD, 0, (long)buf, (long)max_len);
}

int pxe_clipboard_set(const char* text) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_CLIPBOARD, 1, (long)text, 0);
}

void pxe_notify_banner(const char* message) {
    (void)_pxe_syscall1(NEKO_SYSCALL_NOTIFY_BANNER, (long)message);
}

void pxe_beep(void) {
    (void)_pxe_syscall0(NEKO_SYSCALL_BEEP);
}

const void* __pxe_get_cjk_font_table(void) {
    return (const void*)(uintptr_t)NEKO_CJK_FONT_R3_VA;
}

const void* __pxe_get_ttf_shm(size_t* out_size) {
    static const void* s_cached_ptr = (const void*)0;
    static size_t      s_cached_size = 0;
    static int         s_probed = 0;
    if (!s_probed) {
        uint64_t sz = 0;
        long rc = _pxe_syscall1(NEKO_SYSCALL_FONT_GET_SHM, (long)&sz);
        if (rc > 0 && sz > 0) {
            s_cached_ptr = (const void*)(uintptr_t)rc;
            s_cached_size = (size_t)sz;
        }
        s_probed = 1;
    }
    if (out_size) *out_size = s_cached_size;
    return s_cached_ptr;
}

/* =========================================================================
 * Filesystem (<pxe/fs.h>)
 * ========================================================================= */

int pxe_open(const char* path) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_FS_OPEN, (long)path);
}

int pxe_create(const char* path) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_FS_CREATE, (long)path);
}

int pxe_read(int fd, void* buf, size_t count) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_FS_READ, (long)fd, (long)buf, (long)count);
}

int pxe_write(int fd, const void* buf, size_t count) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_FS_WRITE, (long)fd, (long)buf, (long)count);
}

int pxe_seek(int fd, uint64_t offset) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_FS_SEEK, (long)fd, (long)offset);
}

int pxe_close(int fd) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_FS_CLOSE, (long)fd);
}

int pxe_stat(const char* path, pxe_dirent_t* out) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_FS_STAT, (long)path, (long)out);
}

int pxe_read_file(const char* path, void* buf, size_t max_size) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_FS_READ_FILE, (long)path, (long)buf, (long)max_size);
}

int pxe_write_file(const char* path, const void* buf, size_t size) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_FS_WRITE_FILE, (long)path, (long)buf, (long)size);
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
    return (int)_pxe_syscall3(NEKO_SYSCALL_FS_LISTDIR, (long)path, (long)out_entries, (long)max_entries);
}

int pxe_mkdir(const char* path) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_FS_MKDIR, (long)path);
}

int pxe_unlink(const char* path) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_FS_UNLINK, (long)path);
}

int pxe_rename(const char* old_path, const char* new_path) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_FS_RENAME, (long)old_path, (long)new_path);
}

int pxe_get_drives(pxe_drive_info_t* out_drives, int max_drives) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_FS_GET_DRIVES, (long)out_drives, (long)max_drives);
}

int pxe_eject_drive(char drive_letter) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_FS_EJECT, (long)(unsigned char)drive_letter);
}

/* =========================================================================
 * Audio Engine (<pxe/audio.h>)
 * ========================================================================= */

int pxe_audio_play_file(const char* path) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_PLAY_FILE, 0, (long)path, 0);
}

void pxe_audio_pause(void) {
    (void)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_PAUSE, 0, 0, 0);
}

void pxe_audio_resume(void) {
    (void)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_RESUME, 0, 0, 0);
}

void pxe_audio_stop(void) {
    (void)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_STOP, 0, 0, 0);
}

void pxe_audio_seek(uint32_t seconds) {
    (void)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_SEEK, (long)seconds, 0, 0);
}

void pxe_audio_set_volume(int volume) {
    (void)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_SET_VOLUME, (long)volume, 0, 0);
}

void pxe_audio_toggle_mute(void) {
    (void)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_TOGGLE_MUTE, 0, 0, 0);
}

int pxe_audio_get_status(pxe_audio_status_t* out_status) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_GET_STATUS, 0, 0, (long)out_status);
}

int pxe_audio_feed_pcm(const void* samples, uint32_t sample_count,
                       int src_rate, int src_channels, int src_bits, int src_float) {
    pxe_pcm_chunk_t chunk;
    chunk.samples      = samples;
    chunk.sample_count = sample_count;
    chunk.src_rate     = src_rate;
    chunk.src_channels = src_channels;
    chunk.src_bits     = src_bits;
    chunk.src_float    = src_float;
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_FEED_PCM, 0, 0, (long)&chunk);
}

int pxe_audio_stream_open(int sample_rate, int channels, int bit_depth, int low_latency) {
    pxe_audio_stream_cfg_t cfg;
    cfg.sample_rate = sample_rate;
    cfg.channels    = channels;
    cfg.bit_depth   = bit_depth;
    cfg.low_latency = low_latency;
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_STREAM_OPEN, 0, 0, (long)&cfg);
}

void pxe_audio_stream_flush(void) {
    (void)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_STREAM_FLUSH, 0, 0, 0);
}

int pxe_audio_get_timing(pxe_audio_timing_t* out_timing) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_GET_TIMING, 0, 0, (long)out_timing);
}

int pxe_audio_ch_open(int sample_rate, int channels, int bit_depth, int low_latency) {
    pxe_audio_stream_cfg_t cfg;
    cfg.sample_rate = sample_rate;
    cfg.channels    = channels;
    cfg.bit_depth   = bit_depth;
    cfg.low_latency = low_latency;
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_CH_OPEN, 0, 0, (long)&cfg);
}

int pxe_audio_ch_write(int ch_id, const void* samples, uint32_t frame_count) {
    pxe_pcm_chunk_t chunk;
    chunk.samples      = samples;
    chunk.sample_count = frame_count;
    chunk.src_rate     = 44100;
    chunk.src_channels = 2;
    chunk.src_bits     = 16;
    chunk.src_float    = 0;
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_CH_WRITE, (long)ch_id, 0, (long)&chunk);
}

int pxe_audio_ch_close(int ch_id) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_CH_CLOSE, (long)ch_id, 0, 0);
}

int pxe_audio_ch_set_volume(int ch_id, int volume, int muted) {
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    long packed = ((long)(ch_id & 0xFFFF) << 16) | ((long)(muted ? 1 : 0) << 8) | (long)(volume & 0xFF);
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_CH_SET_VOLUME, packed, 0, 0);
}

int pxe_audio_ch_get_timing(int ch_id, pxe_audio_timing_t* out_timing) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_AUDIO_CMD, PXE_AUD_CH_GET_TIMING, (long)ch_id, 0, (long)out_timing);
}

/* =========================================================================
 * Phase A2-A6: VM, poll-multi, waker, socket options, time, TLS, queries
 * ========================================================================= */

_Static_assert(sizeof(pxe_pollfd_t) == sizeof(neko_pollfd_t), "pollfd ABI");
_Static_assert(sizeof(pxe_net_ctrl_t) == sizeof(neko_net_ctrl_t), "net ctrl ABI");
_Static_assert(sizeof(pxe_time_status_t) == sizeof(neko_time_status_t), "time status ABI");
_Static_assert(sizeof(pxe_meminfo_t) == sizeof(neko_meminfo_t), "meminfo ABI");
_Static_assert(PXE_POLLIN == NEKO_POLLIN && PXE_POLLOUT == NEKO_POLLOUT &&
               PXE_POLLERR == NEKO_POLLERR && PXE_POLLHUP == NEKO_POLLHUP &&
               PXE_POLLNVAL == NEKO_POLLNVAL, "poll events ABI");

int pxe_vm_map_ex(void* hint, size_t length, uint32_t prot, void** out_addr) {
    if (!out_addr || length == 0) return -NEKO_EINVAL;
    long rc = _pxe_syscall4(NEKO_SYSCALL_VM_MAP, (long)hint, (long)length,
                            (long)prot, 0);
    if (rc < 0) return (int)rc;
    *out_addr = (void*)(uintptr_t)rc;
    return 0;
}

void* pxe_vm_map(void* hint, size_t length, uint32_t prot) {
    void* addr = (void*)0;
    if (pxe_vm_map_ex(hint, length, prot, &addr) != 0) return (void*)0;
    return addr;
}

int pxe_vm_unmap(void* addr, size_t length) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_VM_UNMAP, (long)addr, (long)length);
}

int pxe_vm_protect(void* addr, size_t length, uint32_t prot) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_VM_PROTECT, (long)addr, (long)length,
                              (long)prot);
}

int pxe_sock_poll_multi_until(pxe_pollfd_t* fds, int nfds, uint64_t deadline_ns) {
    if (!fds || nfds < 0 || nfds > (int)NEKO_SOCK_POLL_MAX) return -NEKO_EINVAL;
    for (;;) {
        for (int i = 0; i < nfds; ++i) fds[i].revents = 0;
        int64_t raw_timeout = -1;
        if (deadline_ns == UINT64_MAX) {
            raw_timeout = 0;
        } else if (deadline_ns != 0) {
            uint64_t now = pxe_get_time_ns();
            if (now >= deadline_ns) return 0;
            uint64_t remain_ms = (deadline_ns - now + 999999ULL) / 1000000ULL;
            if (remain_ms > 50ULL) remain_ms = 50ULL;
            if (remain_ms == 0) remain_ms = 1;
            raw_timeout = (int64_t)remain_ms;
        }
        int rc = (int)_pxe_syscall4(NEKO_SYSCALL_SOCK_POLL_MULTI, (long)fds,
                                    (long)nfds, (long)raw_timeout, 0);
        if (rc < 0) return rc;
        if (rc > 0) return rc;
        if (deadline_ns == UINT64_MAX) return 0;
        if (deadline_ns != 0 && pxe_get_time_ns() >= deadline_ns) return 0;
    }
}

int pxe_sock_poll_multi(pxe_pollfd_t* fds, int nfds, int timeout_ms) {
    if (nfds < 0 || nfds > (int)NEKO_SOCK_POLL_MAX) return -NEKO_EINVAL;
    if (timeout_ms < 0) return pxe_sock_poll_multi_until(fds, nfds, 0);
    if (timeout_ms == 0) return pxe_sock_poll_multi_until(fds, nfds, UINT64_MAX);
    uint64_t deadline = pxe_get_time_ns() + (uint64_t)timeout_ms * 1000000ULL;
    return pxe_sock_poll_multi_until(fds, nfds, deadline);
}

int pxe_sock_setopt(int fd, int opt, int value) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SOCK_OPT, (long)fd, (long)opt,
                              (long)value, 1);
}

int pxe_sock_getopt(int fd, int opt) {
    return (int)_pxe_syscall4(NEKO_SYSCALL_SOCK_OPT, (long)fd, (long)opt, 0, 0);
}

int pxe_sock_get_error(int fd, int* out_error) {
    int rc = pxe_sock_getopt(fd, PXE_SO_ERROR);
    if (rc == -NEKO_ENOENT) return -NEKO_ENOENT;
    if (out_error) *out_error = rc;
    return 0;
}

int pxe_sock_waker_open(uint32_t flags) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_WAKER, 0, (long)flags, 0);
}

int pxe_sock_waker_write(int handle, uint64_t value) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_WAKER, 1, (long)handle, (long)value);
}

int pxe_sock_waker_read(int handle, uint64_t* out_value) {
    uint64_t value = 0;
    long rc = _pxe_syscall3(NEKO_SYSCALL_SOCK_WAKER, 2, (long)handle,
                            (long)&value);
    if (rc == 0 && out_value) *out_value = value;
    return (int)rc;
}

int pxe_sock_waker_close(int handle) {
    return (int)_pxe_syscall3(NEKO_SYSCALL_SOCK_WAKER, 3, (long)handle, 0);
}

int64_t pxe_get_unix_time_ms(void) {
    return (int64_t)_pxe_syscall1(NEKO_SYSCALL_TIME, NEKO_TIME_GET_UNIX_MS);
}

int pxe_time_get_tz_offset_min(void) {
    return (int)_pxe_syscall1(NEKO_SYSCALL_TIME, NEKO_TIME_GET_TZ_OFFSET);
}

int pxe_time_set_tz_offset_min(int minutes) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_TIME, NEKO_TIME_SET_TZ_OFFSET,
                              (long)minutes);
}

int pxe_time_set_timezone(const char* name) {
    if (!name || !name[0]) return -NEKO_EINVAL;
    return (int)_pxe_syscall2(NEKO_SYSCALL_TIME, NEKO_TIME_SET_TZ_NAME,
                              (long)name);
}

int pxe_time_get_timezone(char* buf, size_t cap) {
    if (!buf || cap == 0) return -NEKO_EINVAL;
    return (int)_pxe_syscall3(NEKO_SYSCALL_TIME, NEKO_TIME_GET_TZ_NAME,
                              (long)buf, (long)cap);
}

int pxe_time_set_unix_ms(int64_t utc_ms) {
    return (int)_pxe_syscall2(NEKO_SYSCALL_TIME, NEKO_TIME_SET_UNIX_MS,
                              (long)utc_ms);
}

int pxe_time_get_status(pxe_time_status_t* out) {
    if (!out) return -NEKO_EINVAL;
    memset(out, 0, sizeof(*out));
    return (int)_pxe_syscall3(NEKO_SYSCALL_TIME, NEKO_TIME_GET_STATUS,
                              (long)out, 0);
}

int pxe_time_timezone_lookup(const char* name, int* out_offset_min) {
    static const struct { const char* name; int offset; } zones[] = {
        { "UTC", 0 }, { "GMT", 0 }, { "Asia/Shanghai", 480 },
        { "Asia/Chongqing", 480 }, { "Asia/Hong_Kong", 480 },
        { "Asia/Taipei", 480 }, { "Asia/Singapore", 480 },
        { "Asia/Tokyo", 540 }, { "Asia/Seoul", 540 },
        { "Asia/Kolkata", 330 }, { "Asia/Bangkok", 420 },
        { "Asia/Dubai", 240 }, { "Europe/London", 0 },
        { "Europe/Paris", 60 }, { "Europe/Berlin", 60 },
        { "Europe/Madrid", 60 }, { "Europe/Moscow", 180 },
        { "America/New_York", -300 }, { "America/Chicago", -360 },
        { "America/Denver", -420 }, { "America/Los_Angeles", -480 },
        { "America/Sao_Paulo", -180 }, { "Australia/Sydney", 600 },
        { "Pacific/Auckland", 720 },
    };
    if (!name || !name[0]) return -NEKO_EINVAL;
    for (size_t i = 0; i < sizeof(zones) / sizeof(zones[0]); ++i) {
        if (strcmp(name, zones[i].name) == 0) {
            if (out_offset_min) *out_offset_min = zones[i].offset;
            return 0;
        }
    }
    if ((name[0] == 'U' || name[0] == 'u') && (name[1] == 'T' || name[1] == 't') &&
        (name[2] == 'C' || name[2] == 'c') && (name[3] == '+' || name[3] == '-')) {
        int sign = name[3] == '-' ? -1 : 1;
        int h = 0, m = 0, n = 0;
        const char* p = name + 4;
        while (*p >= '0' && *p <= '9') { h = h * 10 + (*p - '0'); p++; n++; }
        if (*p == ':') {
            p++;
            while (*p >= '0' && *p <= '9') { m = m * 10 + (*p - '0'); p++; }
        }
        if (n >= 1 && n <= 2 && h <= 14 && m < 60) {
            if (out_offset_min) *out_offset_min = sign * (h * 60 + m);
            return 0;
        }
    }
    return -NEKO_EINVAL;
}

int pxe_sys_query_meminfo(pxe_meminfo_t* out) {
    if (!out) return -NEKO_EINVAL;
    return (int)_pxe_syscall3(NEKO_SYSCALL_SYS_QUERY, NEKO_SYS_QUERY_MEMINFO,
                              (long)out, (long)sizeof(*out));
}

int pxe_thread_set_tls(void* base) {
    if ((uint64_t)(uintptr_t)base >= NEKO_USER_LIMIT) return -NEKO_EINVAL;
    return (int)_pxe_syscall2(NEKO_SYSCALL_SET_FS_BASE, (long)base, 0);
}

void* pxe_thread_get_tls(void) {
    long rc = _pxe_syscall2(NEKO_SYSCALL_SET_FS_BASE, 0, 1);
    return (void*)(uintptr_t)rc;
}

static int runtime_parse_ipv4(const char* host, uint32_t* out_ip) {
    if (!host) return 0;
    uint32_t ip = 0;
    unsigned octet = 0, seen = 0, parts = 0;
    for (const char* p = host; *p; ++p) {
        if (*p >= '0' && *p <= '9') {
            octet = octet * 10 + (unsigned)(*p - '0');
            if (octet > 255) return 0;
            seen = 1;
        } else if (*p == '.') {
            if (!seen) return 0;
            ip = (ip << 8) | octet;
            octet = 0; seen = 0; parts++;
        } else {
            return 0;
        }
    }
    if (!seen || parts != 3) return 0;
    ip = (ip << 8) | octet;
    if (out_ip) *out_ip = ip;
    return 1;
}

int pxe_net_resolve_all(const char* host, uint32_t* out_ips, int max_ips,
                        int timeout_ms) {
    if (!host || !host[0] || !out_ips || max_ips <= 0) return -NEKO_EINVAL;
    if (max_ips > (int)PXE_NET_RESOLVE_MAX) max_ips = (int)PXE_NET_RESOLVE_MAX;
    size_t hlen = strlen(host);
    if (hlen == 0 || hlen >= 256) return -NEKO_EINVAL;
    uint32_t literal = 0;
    if (runtime_parse_ipv4(host, &literal) && literal != 0 && literal != 0xffffffffu) {
        out_ips[0] = literal;
        return 1;
    }
    if (timeout_ms <= 0) timeout_ms = 5000;
    pxe_net_ctrl_t req;
    memset(&req, 0, sizeof(req));
    req.cmd = PXE_NET_CTRL_RESOLVE_ALL;
    strncpy(req.host, host, sizeof(req.host) - 1);
    uint64_t deadline = pxe_get_time_ns() + (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        int rc = pxe_net_ctrl(&req);
        if (rc == 0) {
            int n = (int)req.resolve_count;
            if (n > max_ips) n = max_ips;
            if (n <= 0) return -NEKO_ENOENT;
            for (int i = 0; i < n; ++i) out_ips[i] = req.resolve_ip[i];
            return n;
        }
        if (rc != -NEKO_EAGAIN) return rc;
        uint64_t now = pxe_get_time_ns();
        if (now >= deadline) return -NEKO_ETIMEDOUT;
        pxe_sleep_ms(2);
    }
}
