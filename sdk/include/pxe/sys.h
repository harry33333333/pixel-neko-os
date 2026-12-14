#ifndef _PXE_SYS_H
#define _PXE_SYS_H

#include "abi.h"

void     pxe_exit(int status) __attribute__((noreturn));
int      pxe_getpid(void);
void     pxe_yield(void);
void     pxe_sleep_ms(uint32_t ms);
void     pxe_sleep_us(uint64_t us);
uint64_t pxe_get_ticks(void);
uint64_t pxe_get_time_ns(void);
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
int      pxe_desktop_set_pattern(int pattern);
int      pxe_desktop_set_wallpaper(const char* path, int mode);
int      pxe_desktop_set_wallpaper_mode(int mode);
int      pxe_desktop_clear_wallpaper(void);
int      pxe_desktop_restore_default_wallpaper(void);
int      pxe_clock_set_options(int show_date, int show_seconds);
int      pxe_mouse_set_speed(int speed);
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

/* Cryptographic random bytes from the kernel CSPRNG (Phase 0). */
int      pxe_getrandom(void* buf, size_t len);

/* Full-duplex socket API (Phase 2). IPv4 addresses use 0xAABBCCDD. */
int      pxe_sock_open(int type);
int      pxe_sock_connect(int fd, uint32_t ip, uint16_t port);
int      pxe_sock_connect_host(int fd, const char* host, uint16_t port);
int      pxe_sock_send(int fd, const void* data, size_t len);
int      pxe_sock_recv(int fd, void* data, size_t len);
int      pxe_sock_shutdown(int fd, int how);
int      pxe_sock_close(int fd);
int      pxe_sock_poll(int fd, int events, int timeout_ms);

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
} pxe_net_ctrl_t;

void     pxe_net_ctrl_init(pxe_net_ctrl_t* req, uint32_t cmd);
int      pxe_net_ctrl(pxe_net_ctrl_t* req);

#endif /* _PXE_SYS_H */
