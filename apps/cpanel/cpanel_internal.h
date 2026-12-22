#ifndef CPANEL_INTERNAL_H
#define CPANEL_INTERNAL_H

#include <pxe/abi.h>
#include <pxe/sys.h>
#include <pxe/gui.h>
#include <pxe/gfx.h>
#include <pxe/audio.h>
#include <pxe/str.h>
#include <pxe/mem.h>
#include <pxe/fs.h>
#include <pxe/theme.h>

/* Top tab bar (modeled after apps/taskmgr) */
#define CPANEL_TAB_BAR_H      26
#define CPANEL_TAB_GENERAL    0
#define CPANEL_TAB_NET        1
#define CPANEL_TAB_WIFI       2
#define CPANEL_TAB_THEME      3
#define CPANEL_TAB_COUNT      4

/* Fixed width of the legacy general/display panel inside the wider window */
#define CPANEL_GENERAL_PANEL_W 360
#define CPANEL_GENERAL_MIN_H   474
#define CPANEL_NET_MIN_H       360
#define CPANEL_WIFI_MIN_H      360
#define CPANEL_THEME_MIN_H     500

/* ------------------------------------------------------------------ */
/* Shared small line-edit helper                                       */
/* ------------------------------------------------------------------ */
#define CPANEL_EDIT_MAX 128

typedef struct {
    char text[CPANEL_EDIT_MAX];
    int  len;      /* bytes used (not counting NUL) */
    int  cap;      /* max bytes allowed */
    int  cursor;   /* byte offset of the caret */
    int  focused;  /* hint for renderers */
} cpanel_edit_t;

void cpanel_edit_init(cpanel_edit_t* e, const char* text, int cap);
void cpanel_edit_set(cpanel_edit_t* e, const char* text);
void cpanel_edit_clear(cpanel_edit_t* e);
/* Handle a PXE_EV_KEY_DOWN event. Returns 1 if the text/cursor changed. */
int  cpanel_edit_key(cpanel_edit_t* e, const pxe_event_t* ev);

/* ------------------------------------------------------------------ */
/* Shared string / formatting helpers                                  */
/* ------------------------------------------------------------------ */
void cpanel_strlcpy(char* dst, size_t dst_cap, const char* src, size_t src_cap);
int  cpanel_parse_ipv4(const char* s, uint32_t* out);
void cpanel_format_ipv4(uint32_t ip, char* out, size_t cap);
void cpanel_format_bytes(uint64_t bytes, char* out, size_t cap);
int  cpanel_parse_port(const char* s, uint32_t* out);
int  cpanel_text_has_cjk(const char* s);
int  cpanel_text_y(int y, int h, const char* s, int small);

/* ------------------------------------------------------------------ */
/* Shared drawing helpers                                              */
/* ------------------------------------------------------------------ */
void cpanel_draw_tab_bar(const pxe_win_surface_t* surf, int zh, int active_tab);
/* Returns tab index for a window-relative point, or -1. */
int  cpanel_tab_hit(int x, int y, int width, int zh);

void cpanel_draw_toggle(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                        const char* label, int active);
void cpanel_draw_field(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                       const cpanel_edit_t* e, int masked, int focused, int bad);
void cpanel_draw_selector(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                          const char* text, int enabled);
/* Returns 1 for left arrow zone, 2 for right arrow zone, 0 for body. */
int  cpanel_selector_hit(int mx, int my, int x, int y, int w, int h);
void cpanel_draw_text_clipped(const pxe_win_surface_t* surf, int x, int y, int max_w,
                              const char* text, uint32_t fg, int small);
/* Draws wrapped small text, returns the number of lines drawn. */
int  cpanel_draw_text_wrapped(const pxe_win_surface_t* surf, int x, int y, int max_w,
                              int max_lines, const char* text, uint32_t fg);

/* ------------------------------------------------------------------ */
/* Tab 1: general / display & system                                   */
/* ------------------------------------------------------------------ */
#define CPANEL_DROPDOWN_VIS 8
#define CPANEL_MAX_RES      64
#define CPANEL_MAX_HZ       16

typedef struct {
    pxe_basic_sysinfo_t info;
    pxe_display_caps_t  caps;

    uint16_t res_w[CPANEL_MAX_RES];
    uint16_t res_h[CPANEL_MAX_RES];
    uint8_t  res_pref[CPANEL_MAX_RES];
    int      res_count;

    uint16_t hz_vals[CPANEL_MAX_HZ];
    uint8_t  hz_bpp_masks[CPANEL_MAX_HZ];
    int      hz_count;

    int sel_res;
    int sel_bpp;
    int sel_hz;
    int res_scroll;
    int mouse_speed; /* 1..5 */
    int volume;      /* 0..100 */
    int res_open;
    int bpp_open;
    int hz_open;
    int drag_mouse;
    int drag_vol;
    int drag_res_sb;
    int res_sb_drag_y;
    int res_sb_drag_off;

    int      revert_sec;
    uint64_t revert_start_ns;
    int prev_w;
    int prev_h;
    int prev_bpp;
    int prev_hz;
    int pending_reboot;
    int pending_w;
    int pending_h;
    int pending_bpp;
    int pending_hz;
    int restart_confirm;

    /* Phase A4: timezone selector and SNTP configuration. */
    int tz_index;
    char ntp_servers[PXE_NTP_SERVER_MAX];
    uint32_t ntp_interval_sec;
    int ntp_enabled;
    int ntp_loaded;
    int ntp_modal;
    cpanel_edit_t ntp_edit;

    char notice[128];
    int zh;

    /* Scrolling / sizing (panel-local content coordinates) */
    int scroll_y;
    int view_h;
    int content_h;
    int want_close;
    int want_tab;   /* >= 0: coordinator switches to that tab (e.g. Personalize) */
} cpanel_general_t;

void cpanel_general_init(cpanel_general_t* g);
void cpanel_general_sync(cpanel_general_t* g);
void cpanel_general_redraw(cpanel_general_t* g);
void cpanel_general_render(const cpanel_general_t* g, const pxe_win_surface_t* surf);
int  cpanel_general_tick(cpanel_general_t* g);
int  cpanel_general_event(cpanel_general_t* g, const pxe_event_t* ev,
                          const pxe_win_surface_t* surf, int win_id);
void cpanel_general_discard(cpanel_general_t* g);

#define CP_TR(cp, zh_s, en_s) ((cp)->zh ? (zh_s) : (en_s))

/* ------------------------------------------------------------------ */
/* Tab 2: network & proxy                                              */
/* ------------------------------------------------------------------ */
#define CPANEL_NET_MAX_IFACES 8
#define CPANEL_NET_FIELD_COUNT 11

enum {
    CPANEL_NET_F_IP = 0,
    CPANEL_NET_F_MASK,
    CPANEL_NET_F_GATEWAY,
    CPANEL_NET_F_DNS1,
    CPANEL_NET_F_DNS2,
    CPANEL_NET_F_PING,
    CPANEL_NET_F_PROXY_HOST,
    CPANEL_NET_F_PROXY_PORT,
    CPANEL_NET_F_PROXY_USER,
    CPANEL_NET_F_PROXY_PASS,
    CPANEL_NET_F_PROXY_BYPASS
};

typedef struct {
    int zh;

    uint32_t iface_count;
    pxe_net_iface_t ifaces[CPANEL_NET_MAX_IFACES];
    int sel;          /* 0 = auto, 1..iface_count = explicit interface */
    int active_iface; /* resolved index into ifaces[], or -1 */
    pxe_net_iface_t info;
    int has_info;

    int ipv4_mode;    /* 0 = DHCP, 1 = static */
    cpanel_edit_t fields[CPANEL_NET_FIELD_COUNT];
    int focus;        /* -1 = none, else field index */
    uint32_t bad_mask;

    int proxy_type;
    int proxy_loaded;

    char notice[192];
    int notice_kind;  /* 0 info, 1 ok, 2 error */

    int scroll_y;
    int view_h;
    int content_h;
    int initialized;
    uint64_t last_refresh_ms;
} cpanel_net_t;

void cpanel_net_init(cpanel_net_t* n, int zh);
void cpanel_net_refresh(cpanel_net_t* n);
void cpanel_net_on_show(cpanel_net_t* n);
void cpanel_net_render(const cpanel_net_t* n, const pxe_win_surface_t* surf);
int  cpanel_net_event(cpanel_net_t* n, const pxe_event_t* ev,
                      int win_w, int content_h);
int  cpanel_net_tick(cpanel_net_t* n);

/* ------------------------------------------------------------------ */
/* Tab 3: Wi-Fi                                                        */
/* ------------------------------------------------------------------ */
#define CPANEL_WIFI_MAX_AP    32
#define CPANEL_WIFI_MAX_KNOWN 16
#define CPANEL_WIFI_ROW_H     28
#define CPANEL_WIFI_PRIO_MAX  99

typedef struct {
    char     ssid[33];
    uint32_t security;
    int32_t  rssi;
    uint32_t channel;
} cpanel_wifi_ap_t;

typedef struct {
    char     ssid[33];
    uint32_t priority;
    uint32_t auto_connect;
    uint32_t security;
} cpanel_wifi_known_t;

typedef struct {
    int zh;
    int wifi_enabled;

    int scanning;
    uint32_t scan_total;
    uint32_t scan_index;
    uint64_t scan_started_ns;
    uint64_t scan_last_poll_ns;
    uint64_t scan_completed_ns;
    cpanel_wifi_ap_t aps[CPANEL_WIFI_MAX_AP];
    int ap_count;
    int scroll_row;

    cpanel_wifi_known_t known[CPANEL_WIFI_MAX_KNOWN];
    int known_count;
    int known_sel;

    int connected;
    char connected_ssid[33];
    int32_t connected_rssi;
    uint32_t connected_channel;
    uint32_t connected_security;
    /* v26A453e: kernel WIFI_STATUS state machine. */
    int connecting;
    uint32_t link_state;       /* PXE_WIFI_STATE_* bitmask */
    int last_error;            /* signed kernel error from WIFI_STATUS.mode */
    uint32_t iface_ip, iface_netmask, iface_gateway, iface_dns1, iface_dns2;
    char target_ssid[33];
    int have_target;
    uint64_t status_poll_ns;

    /* Password modal */
    int modal;
    int modal_ap;
    cpanel_edit_t password;
    int show_plain;
    int auto_connect;
    char modal_msg[96];

    char status[192];
    int status_kind; /* 0 info, 1 ok, 2 error */

    int scroll_y;
    int view_h;
    int content_h;
    int visible_rows;
} cpanel_wifi_t;

void cpanel_wifi_init(cpanel_wifi_t* w, int zh);
void cpanel_wifi_on_show(cpanel_wifi_t* w);
void cpanel_wifi_render(cpanel_wifi_t* w, const pxe_win_surface_t* surf);
void cpanel_wifi_render_modal(const cpanel_wifi_t* w, const pxe_win_surface_t* surf);
int  cpanel_wifi_event(cpanel_wifi_t* w, const pxe_event_t* ev,
                       int win_w, int win_h, int content_h);
int  cpanel_wifi_tick(cpanel_wifi_t* w);

/* ------------------------------------------------------------------ */
/* Tab 4: personalization (themes, backgrounds, glass, fonts, sound)   */
/* ------------------------------------------------------------------ */
#define CP_THEME_MAX_ENTRIES   PXE_THEME_SCAN_MAX
#define CP_THEME_THUMB_W       96
#define CP_THEME_THUMB_H       60
#define CP_THEME_THUMB_SLOTS   12

/* Theme page modal dialogs */
#define CP_THEME_MODAL_NONE       0
#define CP_THEME_MODAL_UNSAVED    1
#define CP_THEME_MODAL_SAVEAS     2
#define CP_THEME_MODAL_OVERWRITE  3
#define CP_THEME_MODAL_CRYSTAL    4
#define CP_THEME_MODAL_PATH       5
#define CP_THEME_MODAL_ERROR      6
#define CP_THEME_MODAL_DELETE     7
#define CP_THEME_MODAL_COPY       8

/* Deferred action chosen in the "unsaved theme" modal */
#define CP_THEME_PENDING_NONE     0
#define CP_THEME_PENDING_CLOSE    1
#define CP_THEME_PENDING_TAB      2
#define CP_THEME_PENDING_CARD     3
#define CP_THEME_PENDING_DEFAULT  4
#define CP_THEME_PENDING_ARG      5

/* Path modal targets */
#define CP_THEME_PATH_WALLPAPER   0
#define CP_THEME_PATH_STARTUP     1
#define CP_THEME_PATH_SHUTDOWN    2

/* Local text edit buffer (CPANEL_EDIT_MAX is too small for 159-byte names) */
#define CP_THEME_EDIT_MAX 260
typedef struct {
    char text[CP_THEME_EDIT_MAX];
    int  len;
    int  cap;
    int  cursor;
} cp_theme_edit_t;

typedef struct {
    int zh;

    pxe_theme_entry_t* entries;   /* heap array [CP_THEME_MAX_ENTRIES] */
    int entry_count;
    int selected;                 /* index in entries (or unsaved slot when dirty) */
    int base_selected;            /* entry index the edit started from, -1 = none */
    int dirty;
    int session_active;           /* PREVIEW_BEGIN issued */
    int based_user;               /* 1 = based on a user theme (save allowed) */
    int based_builtin;            /* 1 = based on a built-in theme (read-only) */
    char base_name[PXE_THEME_NAME_BYTES + 1];
    char base_path[PXE_THEME_PATH_MAX];
    int readonly;                 /* system disk is read-only (LiveCD) */
    char drive;
    pxe_theme_desc_t desc;        /* currently edited descriptor */
    pxe_theme_desc_t saved;       /* snapshot used for the dirty comparison */
    pxe_basic_sysinfo_t info;
    uint32_t pref_tier;
    uint32_t active_tier;
    char gpu_name[48];

    /* modal state */
    int modal;
    int modal_pending;
    int modal_pending_tab;
    int modal_pending_card;
    int modal_path_target;
    char modal_error_title[48];
    char modal_error_msg[192];
    char modal_info[300];
    char pending_copy_path[PXE_THEME_PATH_MAX];
    char pending_copy_name[PXE_THEME_NAME_BYTES + 1];
    char pending_arg_path[PXE_THEME_PATH_MAX];
    cp_theme_edit_t name_edit;
    cp_theme_edit_t path_edit;
    char name_error[112];
    char overwrite_name[PXE_THEME_NAME_BYTES + 1];

    /* interaction state */
    int rgb_field;                /* 0 none, 1 R, 2 G, 3 B */
    cp_theme_edit_t rgb_edit;     /* 3-digit buffer for the focused RGB field */
    int drag_glass;
    int drag_volume;
    int scroll_y;
    int view_h;
    int content_h;
    int want_close;
    int want_tab;                 /* >= 0: coordinator switches to that tab */

    char notice[192];
    int notice_kind;              /* 0 info, 1 ok, 2 error */
    int top_banner;               /* 1 = "已应用主题" banner at the top */

    /* thumbnail cache */
    uint32_t thumb_key[CP_THEME_THUMB_SLOTS];
    uint32_t* thumb_buf;          /* heap: SLOTS * 96 * 60 ARGB pixels */
} cpanel_theme_t;

void cpanel_theme_init(cpanel_theme_t* t, int zh);
void cpanel_theme_on_show(cpanel_theme_t* t);
void cpanel_theme_redraw(cpanel_theme_t* t);
void cpanel_theme_render(cpanel_theme_t* t, const pxe_win_surface_t* surf);
void cpanel_theme_render_modal(const cpanel_theme_t* t, const pxe_win_surface_t* surf);
int  cpanel_theme_event(cpanel_theme_t* t, const pxe_event_t* ev,
                        const pxe_win_surface_t* page_surf, const pxe_win_surface_t* win_surf);
int  cpanel_theme_content_height(const cpanel_theme_t* t);
int  cpanel_theme_tick(cpanel_theme_t* t);
void cpanel_theme_close(cpanel_theme_t* t);
void cpanel_theme_set_zh(cpanel_theme_t* t, int zh);
/* Returns 1 when the window may close now, 0 when the unsaved modal intercepts. */
int  cpanel_theme_request_close(cpanel_theme_t* t);
/* Returns 1 when switching to `tab` is allowed now, 0 when intercepted. */
int  cpanel_theme_request_tab(cpanel_theme_t* t, int target_tab);
/* Applies a .pth file given on the command line / activation payload. */
void cpanel_theme_apply_arg(cpanel_theme_t* t, const char* path);

#endif /* CPANEL_INTERNAL_H */
