/* Host test: kernel/user ABI headers stay layout-compatible (Phase A2-A6). */
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include "include/neko_abi.h"
#include "sdk/include/pxe/sys.h"
#include "sdk/include/pxe/format.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

/* ---- Theme descriptor ABI lock (Neko Crystal plan §5.4) ----
 * theme_name is char[160] (48 UTF-8 Chinese chars = up to 144 bytes + NUL)
 * and sits 8-byte aligned at offset 792, so sizeof is 952 (8B aligned). */
_Static_assert(sizeof(pxe_theme_desc_t) == 952, "pxe_theme_desc_t size must stay 952");
_Static_assert(_Alignof(pxe_theme_desc_t) == 8, "pxe_theme_desc_t must be 8-byte aligned");
_Static_assert(sizeof(pxe_theme_desc_t) % 8 == 0, "pxe_theme_desc_t must be 8B sized");
_Static_assert(offsetof(pxe_theme_desc_t, size) == 0, "theme_desc.size offset");
_Static_assert(offsetof(pxe_theme_desc_t, version) == 2, "theme_desc.version offset");
_Static_assert(offsetof(pxe_theme_desc_t, tier) == 4, "theme_desc.tier offset");
_Static_assert(offsetof(pxe_theme_desc_t, font_aa) == 5, "theme_desc.font_aa offset");
_Static_assert(offsetof(pxe_theme_desc_t, glass_opacity) == 6, "theme_desc.glass_opacity offset");
_Static_assert(offsetof(pxe_theme_desc_t, desktop_mode) == 7, "theme_desc.desktop_mode offset");
_Static_assert(offsetof(pxe_theme_desc_t, glass_color) == 8, "theme_desc.glass_color offset");
_Static_assert(offsetof(pxe_theme_desc_t, desktop_color) == 12, "theme_desc.desktop_color offset");
_Static_assert(offsetof(pxe_theme_desc_t, wallpaper_mode) == 16, "theme_desc.wallpaper_mode offset");
_Static_assert(offsetof(pxe_theme_desc_t, sound_scheme) == 17, "theme_desc.sound_scheme offset");
_Static_assert(offsetof(pxe_theme_desc_t, sound_volume) == 18, "theme_desc.sound_volume offset");
_Static_assert(offsetof(pxe_theme_desc_t, reserved0) == 19, "theme_desc.reserved0 offset");
_Static_assert(offsetof(pxe_theme_desc_t, wallpaper_path) == 20, "theme_desc.wallpaper_path offset");
_Static_assert(offsetof(pxe_theme_desc_t, startup_wav) == 276, "theme_desc.startup_wav offset");
_Static_assert(offsetof(pxe_theme_desc_t, shutdown_wav) == 532, "theme_desc.shutdown_wav offset");
_Static_assert(offsetof(pxe_theme_desc_t, theme_name) == 792, "theme_desc.theme_name offset");
_Static_assert(sizeof(((pxe_theme_desc_t*)0)->theme_name) == 160, "theme_name must be char[160]");
_Static_assert(offsetof(pxe_theme_desc_t, theme_name) % 8 == 0, "theme_name must be 8B aligned");

/* Appended sysinfo fields must not shift any legacy field. */
_Static_assert(offsetof(pxe_basic_sysinfo_t, desktop_pattern) == 177, "legacy desktop_pattern offset");
_Static_assert(offsetof(pxe_basic_sysinfo_t, desktop_color) == 468, "desktop_color offset");
_Static_assert(offsetof(pxe_basic_sysinfo_t, ui_theme_pref) == 472, "ui_theme_pref offset");
_Static_assert(offsetof(pxe_basic_sysinfo_t, ui_theme_active) == 473, "ui_theme_active offset");
_Static_assert(offsetof(pxe_basic_sysinfo_t, theme_pad) == 474, "theme_pad offset");
_Static_assert(sizeof(pxe_basic_sysinfo_t) == 480, "pxe_basic_sysinfo_t size must stay 480");

int main(void) {
    /* Syscall numbers are stable ABI. */
    CHECK(NEKO_SYSCALL_VM_MAP == 93 && NEKO_SYSCALL_VM_UNMAP == 94 &&
          NEKO_SYSCALL_VM_PROTECT == 95 && NEKO_SYSCALL_SOCK_POLL_MULTI == 96 &&
          NEKO_SYSCALL_SOCK_WAKER == 97 && NEKO_SYSCALL_TIME == 98 &&
          NEKO_SYSCALL_SYS_QUERY == 99 && NEKO_SYSCALL_SOCK_OPT == 100 &&
          NEKO_SYSCALL_SET_FS_BASE == 101);
    CHECK(NEKO_SYSCALL_NET_CTRL == 91 && NEKO_SYSCALL_SOCK_SHUTDOWN == 92);
    CHECK(NEKO_SYSCALL_THEME_CTL == 103 && SYS_THEME_CTL == 103);
    CHECK(PXE_SOUND_WAV == 0u && PXE_SOUND_BEEPER == 1u && PXE_SOUND_SILENT == 2u);
    CHECK(PXE_FONT_AA_BITMAP == 0u && PXE_FONT_AA_GRAYSCALE == 1u &&
          PXE_FONT_AA_CLEARTYPE_RGB == 2u && PXE_FONT_AA_CLEARTYPE_BGR == 3u);
    CHECK(PXE_DESKTOP_MODE_COLOR == 0u && PXE_DESKTOP_MODE_WALLPAPER == 1u);
    CHECK(PXE_THEME_PREVIEW_BEGIN == 0u && PXE_THEME_PREVIEW_SET == 1u &&
          PXE_THEME_COMMIT == 2u && PXE_THEME_REVERT == 3u &&
          PXE_THEME_APPLY == 4u && PXE_THEME_GET_CURRENT == 5u);
    CHECK(PXE_THEME_RC_OK == 0 && PXE_THEME_RC_CRYSTAL_UNAVAILABLE == 1 &&
          PXE_THEME_RC_READONLY_FALLBACK == 2 &&
          PXE_THEME_RC_ERR_BUSY == -1 && PXE_THEME_RC_ERR_INVALID == -2 &&
          PXE_THEME_RC_ERR_NO_SESSION == -3 && PXE_THEME_RC_ERR_SHUTDOWN == -4);

    /* Shared primitive types. */
    CHECK(sizeof(neko_pollfd_t) == 8 && sizeof(pxe_pollfd_t) == 8);
    CHECK(sizeof(neko_pollfd_t) == sizeof(pxe_pollfd_t));
    CHECK(NEKO_POLLIN == PXE_POLLIN && NEKO_POLLOUT == PXE_POLLOUT &&
          NEKO_POLLERR == PXE_POLLERR && NEKO_POLLHUP == PXE_POLLHUP &&
          NEKO_POLLNVAL == PXE_POLLNVAL);
    CHECK(NEKO_SO_RCVBUF == PXE_SO_RCVBUF && NEKO_SO_TCP_NODELAY == PXE_SO_TCP_NODELAY &&
          NEKO_SO_KEEPALIVE == PXE_SO_KEEPALIVE && NEKO_SO_KEEPALIVE_IDLE == PXE_SO_KEEPALIVE_IDLE &&
          NEKO_SO_CONNECT_TIMEOUT == PXE_SO_CONNECT_TIMEOUT && NEKO_SO_REUSEADDR == PXE_SO_REUSEADDR &&
          NEKO_SO_ERROR == PXE_SO_ERROR && NEKO_SO_STATE == PXE_SO_STATE);
    CHECK(NEKO_TCP_CLOSED == PXE_TCP_CLOSED && NEKO_TCP_SYN_SENT == PXE_TCP_SYN_SENT &&
          NEKO_TCP_ESTABLISHED == PXE_TCP_ESTABLISHED && NEKO_TCP_TIME_WAIT == PXE_TCP_TIME_WAIT);
    CHECK(NEKO_NET_CTRL_RESOLVE_ALL == PXE_NET_CTRL_RESOLVE_ALL &&
          NEKO_NET_CTRL_NTP_GET == PXE_NET_CTRL_NTP_GET &&
          NEKO_NET_CTRL_NTP_SET == PXE_NET_CTRL_NTP_SET);

    /* net ctrl: legacy prefix size must be independent of appended fields. */
    CHECK(sizeof(neko_net_ctrl_t) == sizeof(pxe_net_ctrl_t));
    CHECK(offsetof(neko_net_ctrl_t, host) == offsetof(pxe_net_ctrl_t, host));
    CHECK(offsetof(neko_net_ctrl_t, resolve_ip) == offsetof(pxe_net_ctrl_t, resolve_ip));
    CHECK(offsetof(neko_net_ctrl_t, ntp_servers) == offsetof(pxe_net_ctrl_t, ntp_servers));
    CHECK(offsetof(neko_net_ctrl_t, info) + sizeof(neko_net_iface_t) <= offsetof(neko_net_ctrl_t, host));
    CHECK(offsetof(neko_net_ctrl_t, ntp_servers) + NEKO_NTP_SERVER_MAX <= sizeof(neko_net_ctrl_t));
    CHECK(sizeof(neko_net_iface_t) == sizeof(pxe_net_iface_t));

    /* Time and memory query structs mirrored exactly. */
    CHECK(sizeof(neko_time_status_t) == sizeof(pxe_time_status_t));
    CHECK(offsetof(neko_time_status_t, utc_now_ms) == offsetof(pxe_time_status_t, utc_now_ms));
    CHECK(offsetof(neko_time_status_t, tz_name) == offsetof(pxe_time_status_t, tz_name));
    CHECK(offsetof(neko_time_status_t, server) == offsetof(pxe_time_status_t, server));
    CHECK(sizeof(neko_meminfo_t) == sizeof(pxe_meminfo_t) && sizeof(pxe_meminfo_t) == 40);
    CHECK(sizeof(pxe_time_status_t) % 8 == 0);

    /* Theme descriptor ABI + new config command. */
    CHECK(PXE_CFG_SET_PATTERN == 2 && PXE_CFG_SET_DESKTOP_COLOR == 20);
    CHECK(PXE_THEME_DESC_VERSION == 1u);
    CHECK(PXE_THEME_TIER_CLASSIC == 0u && PXE_THEME_TIER_NEKO_BASIC == 1u &&
          PXE_THEME_TIER_NEKO_CRYSTAL == 2u);
    CHECK(sizeof(pxe_theme_desc_t) == 952 && sizeof(pxe_theme_desc_t) % 8 == 0);
    CHECK(offsetof(pxe_theme_desc_t, glass_color) == 8);
    CHECK(offsetof(pxe_theme_desc_t, desktop_color) == 12);
    CHECK(offsetof(pxe_theme_desc_t, wallpaper_path) == 20);
    CHECK(offsetof(pxe_theme_desc_t, startup_wav) == 276);
    CHECK(offsetof(pxe_theme_desc_t, shutdown_wav) == 532);
    CHECK(offsetof(pxe_theme_desc_t, theme_name) == 792);
    CHECK(sizeof(((pxe_theme_desc_t*)0)->theme_name) == 160);
    CHECK(offsetof(pxe_theme_desc_t, theme_name) + 160 == sizeof(pxe_theme_desc_t));
    CHECK(sizeof(pxe_basic_sysinfo_t) == 480);
    CHECK(offsetof(pxe_basic_sysinfo_t, desktop_pattern) == 177);
    CHECK(offsetof(pxe_basic_sysinfo_t, desktop_color) == 468);
    CHECK(offsetof(pxe_basic_sysinfo_t, ui_theme_pref) == 472);
    CHECK(offsetof(pxe_basic_sysinfo_t, ui_theme_active) == 473);
    CHECK(offsetof(pxe_basic_sysinfo_t, theme_pad) == 474);

    /* Time constants. */
    CHECK(NEKO_TIME_DEFAULT_TZ_OFFSET == 480 && NEKO_TIME_TZ_NAME_MAX == 32);
    CHECK(NEKO_VM_PROT_READ == 1 && NEKO_VM_PROT_WRITE == 2 && NEKO_VM_PROT_EXEC == 4);
    CHECK(NEKO_VM_ARENA_BASE == 0x1000000000ULL && NEKO_VM_ARENA_BASE + 4ULL * 1024 * 1024 * 1024 < NEKO_VM_ARENA_END);
    CHECK(NEKO_VM_ARENA_END <= NEKO_SHM_BASE);
    CHECK(NEKO_VM_HEAP_MAX_DEFAULT == 1024ULL * 1024 * 1024);
    CHECK(NEKO_VM_HEAP_MAX_LIMIT == 4ULL * 1024 * 1024 * 1024);
    CHECK(NEKO_CLIPBOARD_MAX >= 64u * 1024u);
    CHECK(NEKO_EMFILE == 24);

    /* Linux-style errno parity expected by bsdsock / picolibc. */
    CHECK(NEKO_EAGAIN == 11 && NEKO_ENOENT == 2 && NEKO_EINVAL == 22 &&
          NEKO_ETIMEDOUT == 110 && NEKO_ECONNREFUSED == 111 &&
          NEKO_ECONNRESET == 104 && NEKO_ENOTCONN == 107);

    /* .pxi header stays 128 bytes with heap_max at the tail of reserved[]. */
    CHECK(sizeof(pxe_header_t) == 128);
    CHECK(offsetof(pxe_header_t, reserved) == 0x64);
    CHECK(offsetof(pxe_header_t, heap_max_size) == 0x78);
    CHECK(offsetof(pxe_header_t, app_name) == 0x34 && offsetof(pxe_header_t, app_version) == 0x54);
    CHECK(offsetof(pxe_header_t, checksum_crc32) == 0x30 && offsetof(pxe_header_t, heap_init_size) == 0x24);
    CHECK(PXE_HEAP_MAX_DEFAULT == 1024ULL * 1024ULL * 1024ULL);
    CHECK(PXE_HEAP_MAX_LIMIT == 4ULL * 1024ULL * 1024ULL * 1024ULL);
    CHECK(PXE_HEAP_MAX_DEFAULT == NEKO_VM_HEAP_MAX_DEFAULT);
    CHECK(PXE_HEAP_MAX_LIMIT == NEKO_VM_HEAP_MAX_LIMIT);

    printf("sizes: net_ctrl=%zu (legacy prefix %zu) iface=%zu time_status=%zu meminfo=%zu theme_desc=%zu sysinfo=%zu\n",
           sizeof(neko_net_ctrl_t), offsetof(neko_net_ctrl_t, host),
           sizeof(neko_net_iface_t), sizeof(pxe_time_status_t), sizeof(pxe_meminfo_t),
           sizeof(pxe_theme_desc_t), sizeof(pxe_basic_sysinfo_t));
    if (failures) { printf("test_kernel_abi: %d failure(s)\n", failures); return 1; }
    printf("test_kernel_abi: OK\n");
    return 0;
}
