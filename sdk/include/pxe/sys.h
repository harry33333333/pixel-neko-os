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

#endif /* _PXE_SYS_H */

