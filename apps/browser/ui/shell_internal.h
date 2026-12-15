/* Internal geometry / native-page control layout shared by the shell logic
 * (browser_shell.c) and the renderer (shell_render.c). Not for renderer API
 * consumers. */
#ifndef BUI_SHELL_INTERNAL_H
#define BUI_SHELL_INTERNAL_H

#include "browser_shell.h"

typedef struct brect {
    int x, y, w, h;
} brect_t;

static inline int brect_contains(const brect_t* r, int x, int y) {
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

/* ---- Chrome geometry ---------------------------------------------------- */
void bsui_tab_geom(const bshell_t* s, int* tab_w);
void bsui_tab_rect(const bshell_t* s, int idx, brect_t* rect, brect_t* close_rect);
void bsui_newtab_rect(const bshell_t* s, brect_t* out);
void bsui_nav_btn_rects(const bshell_t* s, brect_t out[4]); /* back, fwd, reload, home */
void bsui_addr_rect(const bshell_t* s, brect_t* out);
void bsui_lock_rect(const bshell_t* s, brect_t* out);
void bsui_addr_side_rects(const bshell_t* s, brect_t out[3]); /* star, downloads, menu */
void bsui_findbar_rect(const bshell_t* s, brect_t* out);
void bsui_suggest_rect(const bshell_t* s, brect_t* out);
void bsui_main_menu_rect(const bshell_t* s, brect_t* out, int rows);
void bsui_context_rect(const bshell_t* s, brect_t* out, int rows);
void bsui_bookmarks_panel_rect(const bshell_t* s, brect_t* out, int* rows);
void bsui_history_panel_rect(const bshell_t* s, brect_t* out, int* rows);
void bsui_downloads_panel_rect(const bshell_t* s, brect_t* out, int* rows);
void bsui_cert_popup_rect(const bshell_t* s, brect_t* out);

/* ---- Menu actions ------------------------------------------------------- */
enum {
    BACT_NONE = 0,
    BACT_NEW_TAB,
    BACT_CLOSE_TAB,
    BACT_BACK,
    BACT_FORWARD,
    BACT_RELOAD,
    BACT_FIND,
    BACT_ZOOM_IN,
    BACT_ZOOM_OUT,
    BACT_ZOOM_RESET,
    BACT_MENU_HISTORY,
    BACT_MENU_BOOKMARKS,
    BACT_MENU_DOWNLOADS,
    BACT_SETTINGS,
    BACT_ABOUT,
    BACT_CONSOLE,
    BACT_NET_INTERNALS,
    BACT_EXIT,
    BACT_OPEN_LINK_NEW_TAB,
    BACT_COPY_LINK,
    BACT_SAVE_IMAGE,
    BACT_COPY_IMAGE,
    BACT_COPY_SELECTION,
    BACT_VIEW_SOURCE,
    BACT_INSPECT,
    BACT_COPY_PAGE_URL
};

typedef struct bsui_action {
    int  id;
    char label[40];
    int  enabled;
} bsui_action_t;

int bsui_main_menu_actions(bshell_t* s, bsui_action_t* out, int max);
int bsui_context_actions(bshell_t* s, bsui_action_t* out, int max);

/* ---- Native page controls ---------------------------------------------- */
enum {
    BSCTL_NONE = 0,
    BSCTL_HOME_SEARCH,
    BSCTL_HOME_SEARCH_BTN,
    BSCTL_HOME_BOOKMARK_BASE,   /* + index 0..7 */
    BSCTL_HOME_HISTORY_BASE = BSCTL_HOME_BOOKMARK_BASE + 8, /* + index 0..9 */
    BSCTL_SET_SEARCH_BAIDU = BSCTL_HOME_HISTORY_BASE + 10,
    BSCTL_SET_SEARCH_BING,
    BSCTL_SET_UA_COMPAT,
    BSCTL_SET_UA_NEKO,
    BSCTL_SET_JS_ON,
    BSCTL_SET_JS_OFF,
    BSCTL_SET_IMG_ON,
    BSCTL_SET_IMG_OFF,
    BSCTL_SET_TP_ALLOW,
    BSCTL_SET_TP_BLOCK,
    BSCTL_SET_ZOOM_MINUS,
    BSCTL_SET_ZOOM_PLUS,
    BSCTL_SET_HEAP_MINUS,
    BSCTL_SET_HEAP_PLUS,
    BSCTL_SET_CLEAR_COOKIES,
    BSCTL_SET_CLEAR_CACHE,
    BSCTL_SET_CLEAR_STORAGE,
    BSCTL_SET_CLEAR_HISTORY,
    BSCTL_SET_CLEAR_ALL,
    BSCTL_SET_COOKIE_DELETE_BASE, /* + site index 0..BSHELL_MAX_COOKIE_SITES-1 */
    BSCTL_ABOUT_LICENSE_BASE = BSCTL_SET_COOKIE_DELETE_BASE + BSHELL_MAX_COOKIE_SITES, /* + idx */
    BSCTL_LICENSE_BACK = BSCTL_ABOUT_LICENSE_BASE + 32,
    BSCTL_CONSOLE_CLEAR,
    BSCTL_CONSOLE_TOGGLE,
    BSCTL_NET_CLEAR,
    BSCTL_NET_TOGGLE,
    BSCTL_ERROR_RELOAD,
    BSCTL_ERROR_CONTINUE,
    BSCTL_CRASH_RELOAD,
    BSCTL_CRASH_CLOSE
};

typedef struct bsui_ctl {
    int     id;
    brect_t r;
} bsui_ctl_t;

/* Layout constants shared by hit-testing and drawing. */
#define BS_HOME_TITLE_Y      26
#define BS_HOME_SUB_Y        52
#define BS_HOME_SEARCH_Y     84
#define BS_HOME_SEARCH_H     32
#define BS_HOME_BM_HEAD_Y    134
#define BS_HOME_BM_Y         156
#define BS_HOME_ROW_H        24
#define BS_HOME_MAX_BM       8
#define BS_HOME_MAX_HIST     10

#define BS_SET_HEAD_Y        22
#define BS_SET_FIRST_ROW_Y   64
#define BS_SET_ROW_H         34
#define BS_SET_CTL_X         220
#define BS_SET_CTL_H         24
#define BS_SET_CLEAR_HEAD_Y  310
#define BS_SET_CLEAR_Y       338
#define BS_SET_COOKIE_HEAD_Y 386
#define BS_SET_COOKIE_Y      410
#define BS_SET_COOKIE_ROW_H  26

#define BS_ABOUT_HEAD_Y      22
#define BS_ABOUT_VER_Y       58
#define BS_ABOUT_LIST_HEAD_Y 132
#define BS_ABOUT_FIRST_Y     156
#define BS_ABOUT_ROW_H       22
#define BS_LICENSE_BACK_Y    20
#define BS_LICENSE_TITLE_Y   56
#define BS_LICENSE_TEXT_Y    84
#define BS_LICENSE_LINE_H    16

#define BS_LOG_HEAD_Y        22
#define BS_LOG_FIRST_Y       60
#define BS_CONSOLE_ROW_H     18
#define BS_NET_ROW_H         30

#define BS_PANEL_HEAD_H      26
#define BS_PANEL_ROW_H       20
#define BS_DL_PANEL_ROW_H    22

int bsui_native_ctls(const bshell_t* s, const bshell_tab_t* tab, bsui_ctl_t* out, int max);
const bsui_ctl_t* bsui_find_ctl(const bsui_ctl_t* ctls, int count, int id);

/* Native page helpers used by both logic and render. */
int  bsui_native_max_scroll(const bshell_t* s, const bshell_tab_t* tab);
void bsui_scrollbar_thumb(const bshell_t* s, const bshell_tab_t* tab,
                          int* thumb_y, int* thumb_h, int* max_scroll, int* view_h);
int  bsui_text_width_px(const char* utf8); /* 8px ASCII / 16px non-ASCII */
int  bsui_license_wrapped_lines(const char* text, int max_chars);
void bsui_ensure_license(bshell_t* s, bshell_tab_t* tab);
void bsui_close_overlays(bshell_t* s);
void bsui_close_find(bshell_t* s);
void bsui_link_hover_clear(bshell_t* s);
void bsui_execute_action(bshell_t* s, int action);
void bsui_cancel_edits(bshell_t* s);
void bsui_addr_begin(bshell_t* s);
void bsui_addr_cancel(bshell_t* s);
void bsui_home_focus(bshell_t* s);
void bsui_find_open(bshell_t* s);
void bsui_find_step(bshell_t* s, int direction);
void bsui_tab_activated(bshell_t* s);
void bsui_page_scroll_by(bshell_t* s, bshell_tab_t* tab, int delta);
void bsui_tab_open_license(bshell_t* s, bshell_tab_t* tab, int index);
int  bsui_tab_open_builtin(bshell_t* s, bshell_tab_t* tab, const char* url);
int  bsui_console_visible(const bshell_t* s, const bshell_tab_t* tab);
int  bsui_netlog_visible(const bshell_t* s, const bshell_tab_t* tab);
int  bsui_send_input_simple(bshell_t* s, bshell_tab_t* tab, uint32_t type, int a, int b,
                            const char* text);

#endif /* BUI_SHELL_INTERNAL_H */
