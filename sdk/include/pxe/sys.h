#ifndef _PXE_SYS_H
#define _PXE_SYS_H

#include "abi.h"

#ifdef __cplusplus
extern "C" {
#endif

void     pxe_exit(int status) __attribute__((noreturn));
int      pxe_getpid(void);
void     pxe_yield(void);
void     pxe_sleep_ms(uint32_t ms);
void     pxe_sleep_us(uint64_t us);
uint64_t pxe_get_ticks(void);
uint64_t pxe_get_time_ns(void);
uint64_t pxe_get_ticks_ms(void);
void*    pxe_shm_attach(uint64_t shm_id);
int      pxe_spawn(const char* path, int argc, const char* const* argv);
int      pxe_waitpid(int pid, int* out_status);

/* IPv4 is encoded as 0xAABBCCDD for AA.BB.CC.DD. Ring 3 only. */
int      pxe_net_ping(uint32_t ip, int timeout_ms);
int      pxe_net_dhcp(void);
int      pxe_net_resolve(const char* name, uint32_t* out_ip);
int      pxe_net_tcp_probe(uint32_t ip, uint16_t port, int timeout_ms);
#define PXE_NET_REQUEST_MAX 1024u
#define PXE_NET_REPLY_MAX   65536u
/* Start an asynchronous one-shot DNS lookup or TCP exchange; returns a handle or negative errno.
 * poll: 0 pending, 1 done, negative errno for failure. While pending, value is
 * readable reply bytes for TCP (0 for DNS). On success, it is the reply size or IP.
 * close releases the result or cancels it. One network job may be active system-wide. */
int      pxe_net_resolve_begin(const char* name);
int      pxe_net_exchange_begin(uint32_t ip, uint16_t port, const void* data, size_t len);
int      pxe_net_poll(int handle, uint32_t* value);
int      pxe_net_read(int handle, size_t offset, void* dst, size_t cap);
void     pxe_net_close(int handle);
void     pxe_debug_log(const char* msg);

int      pxe_get_rtc_time(pxe_rtc_time_t* out);
int      pxe_sys_get_basic_info(pxe_basic_sysinfo_t* out);
int      pxe_display_get_caps(pxe_display_caps_t* out);

/* Settings control (requires PXE_FLAG_SYS_SETTINGS in Ring 3 or Ring 0) */
int      pxe_display_set_mode(int width, int height, int bpp);
int      pxe_display_apply_mode(int width, int height, int bpp);
int      pxe_display_set_mode_ex(int width, int height, int bpp, int refresh_hz);
int      pxe_display_apply_mode_ex(int width, int height, int bpp, int refresh_hz);
/* ABI compatibility stub: desktop 8x8 patterns were removed in favour of
 * solid colours; old apps keep compiling and the call safely returns 0. */
int      pxe_desktop_set_pattern(int pattern);
int      pxe_desktop_set_color(uint32_t rgb);
int      pxe_desktop_set_wallpaper(const char* path, int mode);
int      pxe_desktop_set_wallpaper_mode(int mode);
int      pxe_desktop_clear_wallpaper(void);
int      pxe_desktop_restore_default_wallpaper(void);
int      pxe_clock_set_options(int show_date, int show_seconds);
int      pxe_mouse_set_speed(int speed);
int      pxe_set_drag_full_window(int enabled);
int      pxe_set_resize_full_window(int enabled);
int      pxe_set_language(int lang);
int      pxe_is_zh(void);
int      pxe_settings_save(void);
int      pxe_system_reboot(void);
int      pxe_system_shutdown(void);
int      pxe_kill_pid(uint32_t pid);
int      pxe_beep_tone(int freq_hz, int duration_ms);
int      pxe_desktop_shell_ctl(int op);
int      pxe_ime_set_cursor_pos(int client_x, int client_y);
int      pxe_notify_desktop(void);
int      pxe_get_ime_phrase_count(void);

/* Phase 4: unified theme session control (SYS_THEME_CTL = 103).
 * op = PXE_THEME_PREVIEW_BEGIN / PREVIEW_SET / COMMIT / REVERT / APPLY /
 * GET_CURRENT.  desc and theme_path may be NULL depending on op. */
int      pxe_theme_ctl(uint32_t op, const pxe_theme_desc_t* desc, const char* theme_path);
int      pxe_theme_get_current(pxe_theme_desc_t* out_desc, char* out_path, uint32_t out_path_cap);

/* Cryptographic random bytes from the kernel CSPRNG (Phase 0). */
int      pxe_getrandom(void* buf, size_t len);

typedef struct {
    int32_t  fd;
    int16_t  events;
    int16_t  revents;
} pxe_pollfd_t;

#define PXE_POLLIN   0x0001
#define PXE_POLLOUT  0x0004
#define PXE_POLLERR  0x0008
#define PXE_POLLHUP  0x0010
#define PXE_POLLNVAL 0x0020

/* ===== Phase A4: time ===== */
#define PXE_TIME_DEFAULT_TZ_OFFSET  480
#define PXE_TIME_TZ_NAME_MAX        32

typedef struct {
    uint32_t size;
    uint32_t synced;
    int64_t  last_sync_unix_ms;
    int64_t  last_offset_ms;
    int64_t  utc_now_ms;
    int32_t  tz_offset_min;
    char     tz_name[PXE_TIME_TZ_NAME_MAX];
    int32_t  sntp_enabled;
    int32_t  sntp_interval_sec;
    uint32_t sync_count;
    uint32_t fail_count;
    uint32_t next_sync_in_sec;
    int32_t  reserved;
    char     server[128];
} pxe_time_status_t;

/* ===== Phase A2: memory pressure query ===== */
typedef struct {
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
    uint64_t process_used_bytes;
    uint32_t page_size;
    uint32_t reserved;
} pxe_meminfo_t;

/* Full-duplex socket API (Phase 2). IPv4 addresses use 0xAABBCCDD. */
int      pxe_sock_open(int type);
int      pxe_sock_connect(int fd, uint32_t ip, uint16_t port);
int      pxe_sock_connect_host(int fd, const char* host, uint16_t port);
int      pxe_sock_send(int fd, const void* data, size_t len);
int      pxe_sock_recv(int fd, void* data, size_t len);
int      pxe_sock_shutdown(int fd, int how);
int      pxe_sock_close(int fd);
int      pxe_sock_poll(int fd, int events, int timeout_ms);
/* Multi-fd poll: waits up to 256 fds (sockets and waker handles). timeout_ms < 0
 * waits forever, 0 polls, >0 waits that many milliseconds. Returns the number
 * of fds with revents, 0 on timeout, or a negative errno. Blocking wrapper. */
int      pxe_sock_poll_multi(pxe_pollfd_t* fds, int nfds, int timeout_ms);
/* Blocking multi-fd poll with an absolute monotonic-ns deadline
 * (0 = wait forever, UINT64_MAX = poll immediately). Used by pthread/bsdsock. */
int      pxe_sock_poll_multi_until(pxe_pollfd_t* fds, int nfds, uint64_t deadline_ns);

/* Per-socket options (see PXE_SO_*). */
#define PXE_SO_RCVBUF               0x1001
#define PXE_SO_TCP_NODELAY          0x1002
#define PXE_SO_KEEPALIVE            0x1003
#define PXE_SO_KEEPALIVE_IDLE       0x1004
#define PXE_SO_CONNECT_TIMEOUT      0x1005
#define PXE_SO_REUSEADDR            0x1006
#define PXE_SO_ERROR                0x1007
#define PXE_SO_STATE                0x1008
#define PXE_SO_KEEPALIVE_INTVL      0x1009
#define PXE_SO_RCVBUF_MIN           4096u
#define PXE_SO_RCVBUF_MAX           (256u * 1024u)
#define PXE_SO_KEEPALIVE_IDLE_DEF   60u
#define PXE_SO_KEEPALIVE_INTVL_DEF  10u
#define PXE_SO_CONNECT_TIMEOUT_DEF  15000u

#define PXE_TCP_CLOSED              0
#define PXE_TCP_SYN_SENT            1
#define PXE_TCP_ESTABLISHED         2
#define PXE_TCP_FIN_WAIT_1          3
#define PXE_TCP_FIN_WAIT_2          4
#define PXE_TCP_CLOSE_WAIT          5
#define PXE_TCP_LAST_ACK            6
#define PXE_TCP_TIME_WAIT           7

int      pxe_sock_setopt(int fd, int opt, int value);
int      pxe_sock_getopt(int fd, int opt);
/* Returns 0 if fd is a valid socket and stores its pending error (0 or a
 * negative errno) in *out_error; -ENOENT when the fd is not a socket. */
int      pxe_sock_get_error(int fd, int* out_error);

/* eventfd-like cross-thread waker. Handles are pollable with PXE_POLLIN. */
int      pxe_sock_waker_open(uint32_t flags);
int      pxe_sock_waker_write(int handle, uint64_t value);
int      pxe_sock_waker_read(int handle, uint64_t* out_value);
int      pxe_sock_waker_close(int handle);

/* Corrected UTC time (SNTP-adjusted; independent of the local timezone). */
int64_t  pxe_get_unix_time_ms(void);
int      pxe_time_get_tz_offset_min(void);
int      pxe_time_set_tz_offset_min(int minutes);
int      pxe_time_set_timezone(const char* name);
int      pxe_time_get_timezone(char* buf, size_t cap);
int      pxe_time_set_unix_ms(int64_t utc_ms);
int      pxe_time_get_status(pxe_time_status_t* out);
int      pxe_time_timezone_lookup(const char* name, int* out_offset_min);

/* Physical memory pressure query. */
int      pxe_sys_query_meminfo(pxe_meminfo_t* out);

#define PXE_NET_CTRL_GET_IFACE      1
#define PXE_NET_CTRL_GET_COUNT      2
#define PXE_NET_CTRL_SET_PREFERRED  3
#define PXE_NET_CTRL_SET_IPV4       4
#define PXE_NET_CTRL_DHCP_RENEW     5
#define PXE_NET_CTRL_GET_PROXY      6
#define PXE_NET_CTRL_SET_PROXY      7
#define PXE_NET_CTRL_SAVE_CONFIG    8
#define PXE_NET_CTRL_RELOAD_CONFIG  9
#define PXE_NET_CTRL_WIFI_ENABLE    10
#define PXE_NET_CTRL_WIFI_SCAN      11
#define PXE_NET_CTRL_WIFI_SCAN_GET  12
#define PXE_NET_CTRL_WIFI_CONNECT   13
#define PXE_NET_CTRL_WIFI_DISCONNECT 14
#define PXE_NET_CTRL_WIFI_STATUS    15
#define PXE_NET_CTRL_WIFI_FORGET    16
#define PXE_NET_CTRL_PING           17
#define PXE_NET_CTRL_WIFI_KNOWN     18
#define PXE_NET_CTRL_WIFI_SET_PRIORITY 19
#define PXE_NET_CTRL_RESOLVE_ALL    20
#define PXE_NET_CTRL_NTP_GET        21
#define PXE_NET_CTRL_NTP_SET        22
#define PXE_NET_RESOLVE_MAX         8
#define PXE_NTP_SERVER_MAX          192

/* Resolve a hostname to up to 8 IPv4 addresses (uses RESOLVE_ALL; blocks up to
 * timeout_ms). Returns the number of addresses (>=1) or a negative errno. */
int      pxe_net_resolve_all(const char* host, uint32_t* out_ips, int max_ips,
                             int timeout_ms);

#define PXE_NET_IFACE_TYPE_ETHERNET 1
#define PXE_NET_IFACE_TYPE_WIFI     2
#define PXE_NET_IFACE_UP            0x01
#define PXE_NET_IFACE_RUNNING       0x02
#define PXE_NET_IFACE_DHCP          0x04
#define PXE_NET_IFACE_DEFAULT       0x08

#define PXE_NET_PROXY_NONE          0
#define PXE_NET_PROXY_HTTP          1
#define PXE_NET_PROXY_SOCKS5        2

#define PXE_WIFI_SEC_OPEN           0
#define PXE_WIFI_SEC_WPA2_PSK       1
#define PXE_WIFI_SEC_WPA2_SHA256    2
#define PXE_WIFI_SEC_WPA3_SAE       3
#define PXE_WIFI_STATE_L2_CONNECTED 0x00000001u
#define PXE_WIFI_STATE_IPV4_READY   0x00000002u
#define PXE_WIFI_STATE_ONLINE       0x00000004u
#define PXE_WIFI_STATE_CONNECTING   0x00000008u

typedef struct {
    uint32_t iface_id;
    uint32_t type;
    uint32_t flags;
    uint32_t mode;
    uint8_t  mac[6];
    uint8_t  pad[2];
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns1;
    uint32_t dns2;
    uint32_t rx_packets;
    uint32_t tx_packets;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    int32_t  link_up;
    int32_t  rssi;
    uint32_t channel;
    uint32_t security;
    char     name[16];
    char     driver[16];
    char     ssid[33];
    char     ssid_hex[65];
} pxe_net_iface_t;

typedef struct {
    uint32_t cmd;
    uint32_t index;
    uint32_t count;
    uint32_t result;
    uint32_t preferred_iface;
    uint32_t wifi_enabled;
    uint32_t proxy_type;
    uint32_t proxy_port;
    uint32_t auto_connect;
    uint32_t priority;
    uint32_t remember;
    int32_t  rssi;
    uint32_t channel;
    uint32_t security;
    uint32_t mode;
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns1;
    uint32_t dns2;
    uint32_t wpa2_sha256;
    char     iface[16];
    char     ssid[33];
    char     password[65];
    char     proxy_host[64];
    char     proxy_user[32];
    char     proxy_pass[32];
    char     proxy_bypass[128];
    pxe_net_iface_t info;
    /* ---- Phase A3/A4 appended fields (kernel accepts legacy shorter size) ---- */
    char     host[256];
    uint32_t resolve_count;
    uint32_t resolve_ttl;
    uint32_t resolve_ip[PXE_NET_RESOLVE_MAX];
    uint32_t ntp_enabled;
    uint32_t ntp_synced;
    uint32_t ntp_last_sync;
    uint32_t ntp_interval_sec;
    char     ntp_servers[PXE_NTP_SERVER_MAX];
} pxe_net_ctrl_t;

void     pxe_net_ctrl_init(pxe_net_ctrl_t* req, uint32_t cmd);
int      pxe_net_ctrl(pxe_net_ctrl_t* req);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_SYS_H */
