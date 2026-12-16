/* Neko Browse v3 shell input handling: keyboard, mouse, text editing,
 * native-page controls, menus and actions. */
#include "shell_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void sh_copy(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (((unsigned char)src[n]) & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* ------------------------------------------------------------------------- */
/* Edit buffer helpers                                                       */
/* ------------------------------------------------------------------------- */
typedef struct sh_edit {
    char* buf;
    int* len;
    int* cursor;
    int* sel_all;
    int  cap;
    int  kind; /* 0 = address bar, 1 = find bar, 2 = home search */
} sh_edit_t;

static int sh_edit_get(bshell_t* s, sh_edit_t* e) {
    memset(e, 0, sizeof(*e));
    switch (s->focus) {
        case BSHELL_FOCUS_ADDR:
            e->buf = s->addr_edit; e->len = &s->addr_len; e->cursor = &s->addr_cursor;
            e->sel_all = &s->addr_sel_all; e->cap = BURL_MAX; e->kind = 0;
            return 1;
        case BSHELL_FOCUS_FIND:
            e->buf = s->find_edit; e->len = &s->find_len; e->cursor = &s->find_cursor;
            e->sel_all = &s->find_sel_all; e->cap = BSHELL_MAX_FIND; e->kind = 1;
            return 1;
        case BSHELL_FOCUS_HOME:
            e->buf = s->home_edit; e->len = &s->home_len; e->cursor = &s->home_cursor;
            e->sel_all = &s->home_sel_all; e->cap = (int)sizeof(s->home_edit); e->kind = 2;
            return 1;
        default:
            return 0;
    }
}

static void sh_edit_insert(sh_edit_t* e, const char* text, size_t n) {
    if (!text || n == 0) return;
    if (*e->sel_all) {
        *e->len = 0;
        *e->cursor = 0;
        *e->sel_all = 0;
        e->buf[0] = 0;
    }
    size_t cap = (size_t)e->cap;
    if ((size_t)*e->len >= cap - 1) return;
    size_t room = cap - 1 - (size_t)*e->len;
    if (n > room) {
        n = room;
        while (n > 0 && (((unsigned char)text[n]) & 0xC0) == 0x80) n--;
    }
    if (n == 0) return;
    memmove(e->buf + *e->cursor + n, e->buf + *e->cursor,
            (size_t)(*e->len - *e->cursor) + 1);
    memcpy(e->buf + *e->cursor, text, n);
    *e->cursor += (int)n;
    *e->len += (int)n;
}

static void sh_edit_backspace(sh_edit_t* e) {
    if (*e->sel_all) {
        *e->len = 0;
        *e->cursor = 0;
        *e->sel_all = 0;
        e->buf[0] = 0;
        return;
    }
    if (*e->cursor <= 0) return;
    int prev = burl_utf8_prev(e->buf, *e->cursor, *e->len);
    memmove(e->buf + prev, e->buf + *e->cursor, (size_t)(*e->len - *e->cursor) + 1);
    *e->len -= *e->cursor - prev;
    *e->cursor = prev;
}

static void sh_edit_delete(sh_edit_t* e) {
    if (*e->sel_all) {
        *e->len = 0;
        *e->cursor = 0;
        *e->sel_all = 0;
        e->buf[0] = 0;
        return;
    }
    if (*e->cursor >= *e->len) return;
    int next = burl_utf8_next(e->buf, *e->cursor, *e->len);
    memmove(e->buf + *e->cursor, e->buf + next, (size_t)(*e->len - next) + 1);
    *e->len -= next - *e->cursor;
}

static char* sh_clipboard_read(bshell_t* s, int* out_len) {
    if (out_len) *out_len = 0;
    if (!s->platform.clipboard_get) return NULL;
    char* buf = (char*)malloc(BSHELL_CLIPBOARD_MAX + 1);
    if (!buf) return NULL;
    int n = s->platform.clipboard_get(s->platform.user, buf, BSHELL_CLIPBOARD_MAX);
    if (n <= 0) { free(buf); return NULL; }
    if ((size_t)n > BSHELL_CLIPBOARD_MAX) n = (int)BSHELL_CLIPBOARD_MAX;
    buf[n] = 0;
    if (out_len) *out_len = n;
    return buf;
}

static void sh_edit_paste(bshell_t* s, sh_edit_t* e) {
    int n = 0;
    char* clip = sh_clipboard_read(s, &n);
    if (!clip) { bshell_flash(s, "Clipboard is empty"); return; }
    /* Single-line editors: flatten CR/LF to spaces. */
    char* flat = (char*)malloc((size_t)n + 1);
    if (!flat) { free(clip); return; }
    int m = 0;
    for (int i = 0; i < n; ++i) {
        char c = clip[i];
        if (c == '\r') continue;
        if (c == '\n' || c == '\t') c = ' ';
        flat[m++] = c;
    }
    flat[m] = 0;
    sh_edit_insert(e, flat, (size_t)m);
    free(flat);
    free(clip);
}

static void sh_addr_update_suggest(bshell_t* s) {
    s->suggestion_count = burl_suggest(s->addr_edit, &s->history, &s->bookmarks,
                                       s->suggestions, BURL_SUGGEST_MAX);
    s->suggestion_sel = -1;
    s->suggestion_visible = (s->addr_modified && s->suggestion_count > 0) ? 1 : 0;
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* small helpers                                                             */
/* ------------------------------------------------------------------------- */
static int sh_key_lower(int key) {
    if (key >= 'A' && key <= 'Z') return key + 32;
    return key;
}

static int sh_point_in_content(const bshell_t* s, int x, int y) {
    return x >= bshell_content_x(s) && x < bshell_content_x(s) + bshell_content_w(s) &&
           y >= bshell_content_y(s) && y < bshell_content_y(s) + bshell_content_h(s);
}

static int sh_prefix_width(const char* buf, int cursor) {
    if (!buf || cursor <= 0) return 0;
    int w = 0, i = 0;
    size_t n = strlen(buf);
    if ((size_t)cursor > n) cursor = (int)n;
    while (i < cursor && buf[i]) {
        unsigned char c = (unsigned char)buf[i];
        int adv = 1;
        if ((c & 0xE0) == 0xC0) adv = 2;
        else if ((c & 0xF0) == 0xE0) adv = 3;
        else if ((c & 0xF8) == 0xF0) adv = 4;
        if (i + adv > cursor) adv = cursor - i;
        w += (c < 0x80) ? 8 : 16;
        i += adv;
    }
    return w;
}

static void sh_send_key_input(bshell_t* s, bshell_tab_t* tab, uint32_t type, int key,
                              uint32_t mods, const char* utf8) {
    binput_t in;
    memset(&in, 0, sizeof(in));
    in.type = type;
    in.key = key;
    in.modifiers = mods;
    if (type == BIN_KEY_DOWN) {
        char one[2] = { (char)key, 0 };
        const char* text = NULL;
        if (key == BKEY_UTF8 && utf8 && utf8[0]) text = utf8;
        else if (key >= 32 && key < 127 && !(mods & (BSHELL_MOD_CTRL | BSHELL_MOD_ALT))) text = one;
        if (text) {
            size_t n = strlen(text);
            if (n > sizeof(in.text) - 1) n = sizeof(in.text) - 1;
            while (n > 0 && (((unsigned char)text[n]) & 0xC0) == 0x80) n--;
            memcpy(in.text, text, n);
            in.text[n] = 0;
            in.text_len = (uint32_t)n;
        }
    }
    (void)bshell_send_input(s, tab, &in);
}

static void sh_send_mouse_input(bshell_t* s, bshell_tab_t* tab, uint32_t type, int x, int y,
                                int button_mask, uint32_t mods, uint32_t buttons) {
    binput_t in;
    memset(&in, 0, sizeof(in));
    in.type = type;
    in.x = x;
    in.y = y;
    in.a = button_mask;
    in.modifiers = mods;
    in.buttons = buttons;
    (void)bshell_send_input(s, tab, &in);
}

static void sh_paste_to_renderer(bshell_t* s, bshell_tab_t* tab) {
    int n = 0;
    char* clip = sh_clipboard_read(s, &n);
    if (!clip) { bshell_flash(s, "Clipboard is empty"); return; }
    binput_t in;
    memset(&in, 0, sizeof(in));
    in.type = BIN_PASTE;
    in.data = (char*)malloc((size_t)n + 1);
    if (!in.data) { free(clip); return; }
    memcpy(in.data, clip, (size_t)n);
    in.data[n] = 0;
    in.data_len = (uint32_t)n;
    in.text[0] = 0;
    free(clip);
    if (bshell_send_input(s, tab, &in) != 0) free(in.data);
}

/* ------------------------------------------------------------------------- */
/* Find bar                                                                  */
/* ------------------------------------------------------------------------- */
void bsui_find_open(bshell_t* s) {
    if (!s) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    s->find_open = 1;
    sh_copy(s->find_edit, sizeof(s->find_edit), tab->find_text);
    s->find_len = (int)strlen(s->find_edit);
    s->find_cursor = s->find_len;
    s->find_sel_all = 1;
    s->focus = BSHELL_FOCUS_FIND;
    s->overlay = BSHELL_OVERLAY_NONE;
    s->suggestion_visible = 0;
    s->dirty = 1;
}

void bsui_close_find(bshell_t* s) {
    if (!s) return;
    if (s->find_open) {
        bshell_tab_t* tab = bshell_active_tab(s);
        if (tab) {
            tab->find_active = 0;
            tab->find_text[0] = 0;
            tab->find_count = 0;
            tab->find_current = 0;
            (void)bsui_send_input_simple(s, tab, BIN_FIND, 0, 0, "");
        }
    }
    s->find_open = 0;
    s->find_edit[0] = 0;
    s->find_len = 0;
    s->find_cursor = 0;
    s->find_sel_all = 0;
    if (s->focus == BSHELL_FOCUS_FIND) s->focus = BSHELL_FOCUS_NONE;
    s->dirty = 1;
}

void bsui_find_step(bshell_t* s, int direction) {
    if (!s) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab || !s->find_open) return;
    if (!s->find_edit[0]) return;
    (void)bsui_send_input_simple(s, tab, BIN_FIND, direction >= 0 ? 1 : 2, 0, s->find_edit);
    s->dirty = 1;
}

static void sh_find_changed(bshell_t* s) {
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    sh_copy(tab->find_text, sizeof(tab->find_text), s->find_edit);
    tab->find_active = s->find_len > 0 ? 1 : 0;
    tab->find_count = 0;
    tab->find_current = 0;
    if (tab->page == BPAGE_NONE)
        (void)bsui_send_input_simple(s, tab, BIN_FIND, 0, 0, s->find_edit);
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* Address bar / home search                                                 */
/* ------------------------------------------------------------------------- */
void bsui_addr_begin(bshell_t* s) {
    if (!s) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    sh_copy(s->addr_edit, sizeof(s->addr_edit), tab->url);
    s->addr_len = (int)strlen(s->addr_edit);
    s->addr_cursor = s->addr_len;
    s->addr_sel_all = 1;
    s->addr_modified = 0;
    s->suggestion_visible = 0;
    s->suggestion_count = 0;
    s->suggestion_sel = -1;
    s->overlay = BSHELL_OVERLAY_NONE;
    s->focus = BSHELL_FOCUS_ADDR;
    s->dirty = 1;
}

void bsui_addr_cancel(bshell_t* s) {
    if (!s) return;
    if (s->focus == BSHELL_FOCUS_ADDR) s->focus = BSHELL_FOCUS_NONE;
    s->addr_sel_all = 0;
    s->suggestion_visible = 0;
    s->suggestion_count = 0;
    s->suggestion_sel = -1;
    s->dirty = 1;
}

void bsui_home_focus(bshell_t* s) {
    if (!s) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab || tab->page != BPAGE_HOME) return;
    if (s->focus != BSHELL_FOCUS_HOME) {
        s->home_edit[0] = 0;
        s->home_len = 0;
        s->home_cursor = 0;
    }
    s->focus = BSHELL_FOCUS_HOME;
    s->home_sel_all = 1;
    s->home_cursor = s->home_len;
    s->overlay = BSHELL_OVERLAY_NONE;
    s->dirty = 1;
}

void bsui_cancel_edits(bshell_t* s) {
    if (!s) return;
    if (s->focus == BSHELL_FOCUS_ADDR) bsui_addr_cancel(s);
    else if (s->focus == BSHELL_FOCUS_HOME) {
        s->focus = BSHELL_FOCUS_NONE;
        s->home_sel_all = 0;
        s->dirty = 1;
    } else if (s->focus == BSHELL_FOCUS_FIND) {
        s->focus = BSHELL_FOCUS_NONE;
        s->find_sel_all = 0;
        s->dirty = 1;
    }
    s->suggestion_visible = 0;
    s->suggestion_sel = -1;
    s->dirty = 1;
}

static void sh_edit_changed(bshell_t* s, sh_edit_t* e) {
    if (e->kind == 0) {
        s->addr_modified = 1;
        sh_addr_update_suggest(s);
    } else if (e->kind == 1) {
        sh_find_changed(s);
    }
    s->dirty = 1;
}

static void sh_addr_complete(bshell_t* s, const char* url) {
    sh_copy(s->addr_edit, sizeof(s->addr_edit), url);
    s->addr_len = (int)strlen(s->addr_edit);
    s->addr_cursor = s->addr_len;
    s->addr_sel_all = 0;
    s->addr_modified = 0;
    s->suggestion_visible = 0;
    s->suggestion_count = 0;
    s->suggestion_sel = -1;
    s->dirty = 1;
}

static void sh_addr_commit(bshell_t* s) {
    char text[BURL_MAX];
    sh_copy(text, sizeof(text), s->addr_edit);
    bsui_addr_cancel(s);
    if (text[0]) (void)bshell_navigate(s, text);
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* Actions                                                                   */
/* ------------------------------------------------------------------------- */
static void sh_open_overlay(bshell_t* s, int overlay) {
    bsui_cancel_edits(s);
    s->overlay = overlay;
    s->suggestion_visible = 0;
    s->dirty = 1;
}

void bsui_execute_action(bshell_t* s, int action) {
    if (!s) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    switch (action) {
        case BACT_NEW_TAB: (void)bshell_new_tab(s, "", 1); break;
        case BACT_CLOSE_TAB: bshell_close_tab(s, s->active); break;
        case BACT_BACK: bshell_tab_back(s); break;
        case BACT_FORWARD: bshell_tab_forward(s); break;
        case BACT_RELOAD: bshell_tab_reload(s, 0); break;
        case BACT_FIND: bsui_find_open(s); break;
        case BACT_ZOOM_IN:
            if (tab) bshell_tab_set_zoom(s, tab->zoom_pct + BZOOM_STEP);
            break;
        case BACT_ZOOM_OUT:
            if (tab) bshell_tab_set_zoom(s, tab->zoom_pct - BZOOM_STEP);
            break;
        case BACT_ZOOM_RESET:
            if (tab) bshell_tab_set_zoom(s, BZOOM_DEFAULT);
            break;
        case BACT_MENU_HISTORY: sh_open_overlay(s, BSHELL_OVERLAY_HISTORY); break;
        case BACT_MENU_BOOKMARKS: sh_open_overlay(s, BSHELL_OVERLAY_BOOKMARKS); break;
        case BACT_MENU_DOWNLOADS: sh_open_overlay(s, BSHELL_OVERLAY_DOWNLOADS); break;
        case BACT_SETTINGS: sh_open_overlay(s, BSHELL_OVERLAY_NONE); (void)bshell_navigate(s, "neko://settings"); break;
        case BACT_ABOUT: sh_open_overlay(s, BSHELL_OVERLAY_NONE); (void)bshell_navigate(s, "neko://about"); break;
        case BACT_CONSOLE: sh_open_overlay(s, BSHELL_OVERLAY_NONE); (void)bshell_navigate(s, "neko://console"); break;
        case BACT_NET_INTERNALS: sh_open_overlay(s, BSHELL_OVERLAY_NONE); (void)bshell_navigate(s, "neko://net-internals"); break;
        case BACT_EXIT: s->quit_requested = 1; break;
        case BACT_OPEN_LINK_NEW_TAB:
            if (s->ctx_link[0]) (void)bshell_new_tab(s, s->ctx_link, 1);
            break;
        case BACT_COPY_LINK:
            if (s->platform.clipboard_set && s->ctx_link[0] &&
                s->platform.clipboard_set(s->platform.user, s->ctx_link) == 0)
                bshell_flash(s, "Link address copied");
            else
                bshell_flash(s, "Nothing to copy");
            break;
        case BACT_SAVE_IMAGE:
            if (s->ctx_image[0]) bshell_download_start(s, s->ctx_image);
            break;
        case BACT_COPY_IMAGE:
            if (s->platform.clipboard_set && s->ctx_image[0] &&
                s->platform.clipboard_set(s->platform.user, s->ctx_image) == 0)
                bshell_flash(s, "Image address copied");
            else
                bshell_flash(s, "Nothing to copy");
            break;
        case BACT_COPY_SELECTION:
            if (s->platform.clipboard_set && s->ctx_selection[0] &&
                s->platform.clipboard_set(s->platform.user, s->ctx_selection) == 0)
                bshell_flash(s, "Copied");
            else
                bshell_flash(s, "Nothing to copy");
            break;
        case BACT_VIEW_SOURCE: bshell_tab_view_source(s); break;
        case BACT_INSPECT:
            if (tab && tab->backend_handle) {
                binput_t in;
                memset(&in, 0, sizeof(in));
                in.type = BIN_INSPECT;
                in.x = s->ctx_x - bshell_content_x(s);
                in.y = s->ctx_y - bshell_content_y(s);
                (void)bshell_send_input(s, tab, &in);
                bshell_flash(s, "Inspecting element - see neko://console");
            }
            break;
        case BACT_COPY_PAGE_URL:
            if (tab && tab->url[0] && s->platform.clipboard_set &&
                s->platform.clipboard_set(s->platform.user, tab->url) == 0)
                bshell_flash(s, "Page address copied");
            else
                bshell_flash(s, "Nothing to copy");
            break;
        default:
            break;
    }
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* Settings / native page clicks                                             */
/* ------------------------------------------------------------------------- */
static void sh_settings_change(bshell_t* s, const char* msg) {
    bshell_settings_changed(s);
    if (msg) bshell_flash(s, msg);
}

static void sh_native_click(bshell_t* s, bshell_tab_t* tab, int x, int y) {
    bsui_ctl_t ctls[160];
    int count = bsui_native_ctls(s, tab, ctls, 160);
    int hit = -1;
    for (int i = 0; i < count; ++i) {
        if (brect_contains(&ctls[i].r, x, y)) { hit = i; break; }
    }
    if (s->focus == BSHELL_FOCUS_HOME) {
        int on_search = 0;
        for (int i = 0; i < count; ++i)
            if ((ctls[i].id == BSCTL_HOME_SEARCH || ctls[i].id == BSCTL_HOME_SEARCH_BTN) &&
                brect_contains(&ctls[i].r, x, y))
                on_search = 1;
        if (!on_search) {
            s->focus = BSHELL_FOCUS_NONE;
            s->home_sel_all = 0;
        }
    }
    if (hit < 0) { s->dirty = 1; return; }
    int id = ctls[hit].id;
    int inner_w = s->width - BSHELL_SB_W - 48;
    if (inner_w < 80) inner_w = 80;
    (void)inner_w;

    if (id == BSCTL_HOME_SEARCH) { bsui_home_focus(s); return; }
    if (id == BSCTL_HOME_SEARCH_BTN) {
        char text[256];
        sh_copy(text, sizeof(text), s->home_edit);
        s->focus = BSHELL_FOCUS_NONE;
        s->home_sel_all = 0;
        if (text[0]) { s->home_edit[0] = 0; s->home_len = 0; s->home_cursor = 0; (void)bshell_navigate(s, text); }
        return;
    }
    if (id >= BSCTL_HOME_BOOKMARK_BASE && id < BSCTL_HOME_BOOKMARK_BASE + BS_HOME_MAX_BM) {
        int idx = id - BSCTL_HOME_BOOKMARK_BASE;
        if (idx < s->bookmarks.count) {
            char url[BURL_MAX];
            sh_copy(url, sizeof(url), s->bookmarks.items[idx].url);
            (void)bshell_navigate_url(s, tab, url, 1);
        }
        return;
    }
    if (id >= BSCTL_HOME_HISTORY_BASE && id < BSCTL_HOME_HISTORY_BASE + BS_HOME_MAX_HIST) {
        int idx = id - BSCTL_HOME_HISTORY_BASE;
        if (idx < s->history.count) {
            char url[BURL_MAX];
            sh_copy(url, sizeof(url), s->history.items[idx].url);
            (void)bshell_navigate_url(s, tab, url, 1);
        }
        return;
    }
    if (id >= BSCTL_SET_COOKIE_DELETE_BASE &&
        id < BSCTL_SET_COOKIE_DELETE_BASE + BSHELL_MAX_COOKIE_SITES) {
        int idx = id - BSCTL_SET_COOKIE_DELETE_BASE;
        if (idx < s->cookie_site_count && s->platform.cookie_site_clear) {
            char site[128];
            sh_copy(site, sizeof(site), s->cookie_sites[idx].site);
            (void)s->platform.cookie_site_clear(s->platform.user, site);
            char msg[200];
            snprintf(msg, sizeof(msg), "Cookies cleared for %s", site);
            bshell_flash(s, msg);
            bshell_cookie_sites_refresh(s);
        }
        return;
    }
    if (id >= BSCTL_ABOUT_LICENSE_BASE && id < BSCTL_ABOUT_LICENSE_BASE + 32) {
        int idx = id - BSCTL_ABOUT_LICENSE_BASE;
        if (idx < bshell_license_count()) bsui_tab_open_license(s, tab, idx);
        return;
    }
    switch (id) {
        case BSCTL_SET_SEARCH_BAIDU: s->settings.search_engine = BSEARCH_BAIDU; sh_settings_change(s, "Search engine: Baidu"); break;
        case BSCTL_SET_SEARCH_BING: s->settings.search_engine = BSEARCH_BING; sh_settings_change(s, "Search engine: Bing"); break;
        case BSCTL_SET_UA_COMPAT: s->settings.ua_mode = BUA_COMPAT; sh_settings_change(s, "User-Agent: Chromium compatible"); break;
        case BSCTL_SET_UA_NEKO: s->settings.ua_mode = BUA_NEKO; sh_settings_change(s, "User-Agent: NekoBrowse only"); break;
        case BSCTL_SET_JS_ON: s->settings.js_enabled = 1; sh_settings_change(s, "JavaScript enabled"); break;
        case BSCTL_SET_JS_OFF: s->settings.js_enabled = 0; sh_settings_change(s, "JavaScript disabled"); break;
        case BSCTL_SET_IMG_ON: s->settings.images_enabled = 1; sh_settings_change(s, "Images enabled"); break;
        case BSCTL_SET_IMG_OFF: s->settings.images_enabled = 0; sh_settings_change(s, "Images disabled"); break;
        case BSCTL_SET_TP_ALLOW: s->settings.third_party_cookies = BCOOKIE_ALLOW_THIRD; sh_settings_change(s, "Third-party cookies allowed"); break;
        case BSCTL_SET_TP_BLOCK: s->settings.third_party_cookies = BCOOKIE_BLOCK_THIRD; sh_settings_change(s, "Third-party cookies blocked"); break;
        case BSCTL_SET_ZOOM_MINUS:
            s->settings.default_zoom_pct = bsettings_clamp_zoom(s->settings.default_zoom_pct - BZOOM_STEP);
            sh_settings_change(s, NULL);
            break;
        case BSCTL_SET_ZOOM_PLUS:
            s->settings.default_zoom_pct = bsettings_clamp_zoom(s->settings.default_zoom_pct + BZOOM_STEP);
            sh_settings_change(s, NULL);
            break;
        case BSCTL_SET_HEAP_MINUS: {
            int v = (int)s->settings.js_heap_limit_mb - BJS_HEAP_STEP_MB;
            s->settings.js_heap_limit_mb = bsettings_clamp_heap_mb(v);
            sh_settings_change(s, NULL);
            break;
        }
        case BSCTL_SET_HEAP_PLUS: {
            int v = (int)s->settings.js_heap_limit_mb + BJS_HEAP_STEP_MB;
            s->settings.js_heap_limit_mb = bsettings_clamp_heap_mb(v);
            sh_settings_change(s, NULL);
            break;
        }
        case BSCTL_SET_CLEAR_COOKIES: bshell_clear_data(s, BSHELL_CLEAR_COOKIES); break;
        case BSCTL_SET_CLEAR_CACHE: bshell_clear_data(s, BSHELL_CLEAR_CACHE); break;
        case BSCTL_SET_CLEAR_STORAGE: bshell_clear_data(s, BSHELL_CLEAR_STORAGE); break;
        case BSCTL_SET_CLEAR_HISTORY: bshell_clear_data(s, BSHELL_CLEAR_HISTORY); break;
        case BSCTL_SET_CLEAR_ALL: bshell_clear_data(s, BSHELL_CLEAR_ALL); break;
        case BSCTL_LICENSE_BACK:
            tab->page = BPAGE_ABOUT;
            tab->license_index = -1;
            tab->native_scroll = 0;
            break;
        case BSCTL_CONSOLE_CLEAR: bshell_console_clear(s, s->console_show_all); break;
        case BSCTL_CONSOLE_TOGGLE: s->console_show_all = !s->console_show_all; tab->native_scroll = 0; break;
        case BSCTL_NET_CLEAR: bshell_netlog_clear(s, s->netlog_show_all); break;
        case BSCTL_NET_TOGGLE: s->netlog_show_all = !s->netlog_show_all; tab->native_scroll = 0; break;
        case BSCTL_ERROR_RELOAD: bshell_tab_reload_error(s); break;
        case BSCTL_ERROR_CONTINUE: bshell_tab_continue_cert(s); break;
        case BSCTL_CRASH_RELOAD: bshell_tab_reload(s, 0); break;
        case BSCTL_CRASH_CLOSE: bshell_close_tab(s, s->active); break;
        default: break;
    }
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* Mouse                                                                     */
/* ------------------------------------------------------------------------- */
static int sh_overlay_click(bshell_t* s, int x, int y) {
    bshell_tab_t* tab = bshell_active_tab(s);
    switch (s->overlay) {
        case BSHELL_OVERLAY_CERT:
            bsui_close_overlays(s);
            return 1;
        case BSHELL_OVERLAY_MAIN: {
            bsui_action_t acts[20];
            int n = bsui_main_menu_actions(s, acts, 20);
            brect_t r;
            bsui_main_menu_rect(s, &r, n);
            int inside = brect_contains(&r, x, y);
            int row = (y - (r.y + 4)) / 22;
            int chosen = 0;
            if (inside && y >= r.y + 4 && row >= 0 && row < n) {
                if (acts[row].enabled) {
                    int id = acts[row].id;
                    bsui_close_overlays(s);
                    bsui_execute_action(s, id);
                    chosen = 1;
                }
            }
            if (!chosen) bsui_close_overlays(s);
            return 1;
        }
        case BSHELL_OVERLAY_CONTEXT: {
            bsui_action_t acts[16];
            int n = bsui_context_actions(s, acts, 16);
            brect_t r;
            bsui_context_rect(s, &r, n);
            int inside = brect_contains(&r, x, y);
            int row = (y - (r.y + 4)) / 22;
            int chosen = 0;
            if (inside && y >= r.y + 4 && row >= 0 && row < n) {
                if (acts[row].enabled) {
                    int id = acts[row].id;
                    bsui_close_overlays(s);
                    bsui_execute_action(s, id);
                    chosen = 1;
                }
            }
            if (!chosen) bsui_close_overlays(s);
            return 1;
        }
        case BSHELL_OVERLAY_BOOKMARKS: {
            brect_t r; int rows;
            bsui_bookmarks_panel_rect(s, &r, &rows);
            if (brect_contains(&r, x, y)) {
                if (y >= r.y + BS_PANEL_HEAD_H) {
                    int idx = (y - (r.y + BS_PANEL_HEAD_H)) / BS_PANEL_ROW_H;
                    if (idx >= 0 && idx < rows && idx < s->bookmarks.count) {
                        char url[BURL_MAX];
                        sh_copy(url, sizeof(url), s->bookmarks.items[idx].url);
                        bsui_close_overlays(s);
                        if (tab) (void)bshell_navigate_url(s, tab, url, 1);
                    }
                }
                return 1;
            }
            bsui_close_overlays(s);
            return 1;
        }
        case BSHELL_OVERLAY_HISTORY: {
            brect_t r; int rows;
            bsui_history_panel_rect(s, &r, &rows);
            if (brect_contains(&r, x, y)) {
                if (y >= r.y + BS_PANEL_HEAD_H) {
                    int idx = (y - (r.y + BS_PANEL_HEAD_H)) / BS_PANEL_ROW_H;
                    if (idx >= 0 && idx < rows && idx < s->history.count) {
                        char url[BURL_MAX];
                        sh_copy(url, sizeof(url), s->history.items[idx].url);
                        bsui_close_overlays(s);
                        if (tab) (void)bshell_navigate_url(s, tab, url, 1);
                    }
                }
                return 1;
            }
            bsui_close_overlays(s);
            return 1;
        }
        case BSHELL_OVERLAY_DOWNLOADS: {
            brect_t r; int rows;
            bsui_downloads_panel_rect(s, &r, &rows);
            if (!brect_contains(&r, x, y)) { bsui_close_overlays(s); return 1; }
            if (y >= r.y + BS_PANEL_HEAD_H) {
                int idx = (y - (r.y + BS_PANEL_HEAD_H)) / BS_DL_PANEL_ROW_H;
                if (idx >= 0 && idx < rows && idx < s->download_count) {
                    bshell_download_t* d = &s->downloads[idx];
                    if (d->state == BSHELL_DL_RUNNING && x >= r.x + r.w - 74)
                        bshell_download_cancel(s, d->id);
                }
            }
            return 1;
        }
        default:
            return 0;
    }
}

/* Returns 1 when the click was consumed by the address bar / suggestion UI;
 * 0 when editing was cancelled and the click should continue normally. */
static int sh_suggest_click(bshell_t* s, int x, int y) {
    brect_t addr;
    bsui_addr_rect(s, &addr);
    if (s->focus == BSHELL_FOCUS_ADDR && s->suggestion_visible) {
        brect_t r;
        bsui_suggest_rect(s, &r);
        if (brect_contains(&r, x, y)) {
            int row = (y - (r.y + 2)) / 24;
            if (y >= r.y + 2 && row >= 0 && row < s->suggestion_count) {
                char url[BURL_MAX];
                sh_copy(url, sizeof(url), s->suggestions[row].url);
                bsui_addr_cancel(s);
                bshell_tab_t* tab = bshell_active_tab(s);
                if (tab) (void)bshell_navigate_url(s, tab, url, 1);
            }
            return 1;
        }
    }
    if (s->focus == BSHELL_FOCUS_ADDR) {
        if (brect_contains(&addr, x, y)) {
            s->addr_sel_all = 1;
            s->addr_cursor = s->addr_len;
            s->suggestion_visible = 0;
            s->dirty = 1;
            return 1;
        }
        bsui_addr_cancel(s);
        return 0;
    }
    if (brect_contains(&addr, x, y)) {
        bsui_addr_begin(s);
        return 1;
    }
    return 0;
}

static void sh_scroll_to(bshell_t* s, bshell_tab_t* tab, int target) {
    if (!s || !tab) return;
    if (tab->page != BPAGE_NONE) {
        tab->native_scroll = target;
        int max = bsui_native_max_scroll(s, tab);
        if (tab->native_scroll > max) tab->native_scroll = max;
        if (tab->native_scroll < 0) tab->native_scroll = 0;
    } else {
        int view_h = bshell_content_h(s);
        int max = tab->content_height - view_h;
        if (max < 0) max = 0;
        if (target < 0) target = 0;
        if (target > max) target = max;
        tab->scroll_y = target;
        (void)bsui_send_input_simple(s, tab, BIN_SCROLL, tab->scroll_x, target, NULL);
    }
    s->dirty = 1;
}

static void sh_scroll_step(bshell_t* s, bshell_tab_t* tab, int delta) {
    if (tab->page != BPAGE_NONE) sh_scroll_to(s, tab, tab->native_scroll + delta);
    else sh_scroll_to(s, tab, tab->scroll_y + delta);
}

void bshell_mouse_down(bshell_t* s, int x, int y, int button, uint32_t mods) {
    if (!s) return;
    s->dirty = 1;
    if (s->overlay != BSHELL_OVERLAY_NONE) {
        (void)sh_overlay_click(s, x, y);
        return;
    }
    if (button == BSHELL_BTN_LEFT) {
        if (s->focus != BSHELL_FOCUS_ADDR) {
            brect_t lockr;
            bsui_lock_rect(s, &lockr);
            if (brect_contains(&lockr, x, y)) {
                bshell_tab_t* t = bshell_active_tab(s);
                if (t) {
                    if (t->secure == 1) {
                        s->overlay = BSHELL_OVERLAY_CERT;
                        s->focus = BSHELL_FOCUS_NONE;
                    } else if (t->secure == 3) {
                        bshell_flash(s, "Certificate error: see the warning on the page");
                    } else if (t->secure == 2) {
                        bshell_flash(s, "Neko internal page");
                    } else {
                        bshell_flash(s, "Not secure: this page is not using HTTPS");
                    }
                }
                return;
            }
        }
        if (sh_suggest_click(s, x, y)) return;
    }
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;

    if (button == BSHELL_BTN_MIDDLE) {
        if (y < BSHELL_TABS_H) {
            for (int i = 0; i < s->tab_count; ++i) {
                brect_t tr, cr;
                bsui_tab_rect(s, i, &tr, &cr);
                if (brect_contains(&tr, x, y)) { (void)bshell_close_tab(s, i); return; }
            }
            brect_t nr;
            bsui_newtab_rect(s, &nr);
            if (brect_contains(&nr, x, y)) (void)bshell_new_tab(s, "", 1);
            return;
        }
        if (sh_point_in_content(s, x, y) && tab->page == BPAGE_NONE) {
            int px = x - bshell_content_x(s);
            int py = y - bshell_content_y(s);
            sh_send_mouse_input(s, tab, BIN_MOUSE_DOWN, px, py, (int)BIPC_BTN_MIDDLE, mods, BIPC_BTN_MIDDLE);
            sh_send_mouse_input(s, tab, BIN_MOUSE_UP, px, py, (int)BIPC_BTN_MIDDLE, mods, 0);
        }
        return;
    }
    if (button == BSHELL_BTN_RIGHT) {
        if (sh_point_in_content(s, x, y) && tab->page == BPAGE_NONE) {
            bsui_cancel_edits(s);
            s->ctx_x = x;
            s->ctx_y = y;
            s->ctx_pending = 1;
            binput_t in;
            memset(&in, 0, sizeof(in));
            in.type = BIN_CONTEXT_MENU;
            in.x = x - bshell_content_x(s);
            in.y = y - bshell_content_y(s);
            (void)bshell_send_input(s, tab, &in);
        }
        return;
    }
    if (button != BSHELL_BTN_LEFT) return;

    if (y < BSHELL_TABS_H) {
        for (int i = 0; i < s->tab_count; ++i) {
            brect_t tr, cr;
            bsui_tab_rect(s, i, &tr, &cr);
            if (cr.w > 0 && brect_contains(&cr, x, y)) { (void)bshell_close_tab(s, i); return; }
            if (brect_contains(&tr, x, y)) { (void)bshell_select_tab(s, i); return; }
        }
        brect_t nr;
        bsui_newtab_rect(s, &nr);
        if (brect_contains(&nr, x, y)) (void)bshell_new_tab(s, "", 1);
        return;
    }
    if (y < BSHELL_CHROME_H) {
        brect_t nav[4];
        bsui_nav_btn_rects(s, nav);
        if (brect_contains(&nav[0], x, y)) { bshell_tab_back(s); return; }
        if (brect_contains(&nav[1], x, y)) { bshell_tab_forward(s); return; }
        if (brect_contains(&nav[2], x, y)) {
            if (tab->loading) bshell_tab_stop(s);
            else bshell_tab_reload(s, (mods & BSHELL_MOD_SHIFT) ? 1 : 0);
            return;
        }
        if (brect_contains(&nav[3], x, y)) { bshell_tab_home(s); return; }
        brect_t side[3];
        bsui_addr_side_rects(s, side);
        if (brect_contains(&side[0], x, y)) { (void)bshell_bookmark_toggle_active(s); return; }
        if (brect_contains(&side[1], x, y)) {
            sh_open_overlay(s, s->overlay == BSHELL_OVERLAY_DOWNLOADS ? BSHELL_OVERLAY_NONE : BSHELL_OVERLAY_DOWNLOADS);
            return;
        }
        if (brect_contains(&side[2], x, y)) {
            sh_open_overlay(s, s->overlay == BSHELL_OVERLAY_MAIN ? BSHELL_OVERLAY_NONE : BSHELL_OVERLAY_MAIN);
            return;
        }
        return;
    }
    if (s->find_open) {
        brect_t fr;
        bsui_findbar_rect(s, &fr);
        if (brect_contains(&fr, x, y)) {
            if (x >= fr.x + fr.w - 28) bsui_close_find(s);
            else {
                s->focus = BSHELL_FOCUS_FIND;
                s->overlay = BSHELL_OVERLAY_NONE;
                s->find_sel_all = 1;
                s->find_cursor = s->find_len;
            }
            s->dirty = 1;
            return;
        }
    }
    if (y >= s->height - BSHELL_STATUS_H) return;
    if (y < bshell_content_y(s)) return;
    int cw = bshell_content_w(s);
    if (x >= cw && x < s->width) {
        int ty, th, maxs, vh;
        bsui_scrollbar_thumb(s, tab, &ty, &th, &maxs, &vh);
        if (maxs > 0) {
            if (y >= ty && y < ty + th) {
                s->sb_dragging = 1;
                s->sb_drag_start_y = y;
                s->sb_drag_start_scroll = tab->page != BPAGE_NONE ? tab->native_scroll : tab->scroll_y;
                s->sb_tab_id = tab->id;
            } else if (y < ty) {
                sh_scroll_step(s, tab, -(vh - 32));
            } else {
                sh_scroll_step(s, tab, vh - 32);
            }
        }
        return;
    }
    if (!sh_point_in_content(s, x, y)) return;
    if (tab->page == BPAGE_NONE) {
        bsui_cancel_edits(s);
        int px = x - bshell_content_x(s);
        int py = y - bshell_content_y(s);
        sh_send_mouse_input(s, tab, BIN_MOUSE_DOWN, px, py, (int)BIPC_BTN_LEFT, mods, BIPC_BTN_LEFT);
        s->page_mouse_down = 1;
        s->page_mouse_button = BSHELL_BTN_LEFT;
        return;
    }
    sh_native_click(s, tab, x, y);
}

void bshell_mouse_up(bshell_t* s, int x, int y, int button, uint32_t mods) {
    if (!s) return;
    s->dirty = 1;
    if (s->sb_dragging) s->sb_dragging = 0;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    if (s->page_mouse_down && button == s->page_mouse_button && tab->page == BPAGE_NONE) {
        int px = x - bshell_content_x(s);
        int py = y - bshell_content_y(s);
        sh_send_mouse_input(s, tab, BIN_MOUSE_UP, px, py, (int)BIPC_BTN_LEFT, mods, 0);
        s->page_mouse_down = 0;
    }
}

void bshell_mouse_move(bshell_t* s, int x, int y, uint32_t buttons) {
    if (!s) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    if (s->sb_dragging) {
        if (!(buttons & 1u)) { s->sb_dragging = 0; return; }
        if (tab->id != s->sb_tab_id) { s->sb_dragging = 0; return; }
        int ty, th, maxs, vh;
        bsui_scrollbar_thumb(s, tab, &ty, &th, &maxs, &vh);
        int track = vh - th;
        if (maxs > 0 && track > 0) {
            int delta = (int)(((long long)(y - s->sb_drag_start_y) * maxs) / track);
            int target = s->sb_drag_start_scroll + delta;
            if (target < 0) target = 0;
            if (target > maxs) target = maxs;
            if (tab->page != BPAGE_NONE) {
                tab->native_scroll = target;
                s->dirty = 1;
            } else {
                tab->scroll_y = target;
                (void)bsui_send_input_simple(s, tab, BIN_SCROLL, tab->scroll_x, target, NULL);
                s->dirty = 1;
            }
        }
        return;
    }
    if (sh_point_in_content(s, x, y) && tab->page == BPAGE_NONE && tab->backend_handle) {
        /* Leave headroom in in_q so critical events (RESIZE, CLICK, KEY) are never dropped. */
        if (bq_count(&tab->in_q) + 8 < BIPC_IN_CAP) {
            binput_t in;
            memset(&in, 0, sizeof(in));
            in.type = BIN_MOUSE_MOVE;
            in.x = x - bshell_content_x(s);
            in.y = y - bshell_content_y(s);
            in.buttons = buttons;
            in.modifiers = 0;
            (void)bshell_send_input(s, tab, &in);
        }
    }
}

void bshell_mouse_leave(bshell_t* s) {
    if (!s) return;
    s->sb_dragging = 0;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (tab) {
        if (tab->page == BPAGE_NONE && tab->backend_handle)
            (void)bsui_send_input_simple(s, tab, BIN_MOUSE_LEAVE, 0, 0, NULL);
        tab->hover_url[0] = 0;
    }
    s->dirty = 1;
}

void bshell_mouse_wheel(bshell_t* s, int x, int y, int delta, uint32_t mods) {
    if (!s) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    if (x < bshell_content_x(s) || x >= s->width ||
        y < bshell_content_y(s) || y >= bshell_content_y(s) + bshell_content_h(s))
        return;
    if (delta == 0) return;
    if (mods & BSHELL_MOD_CTRL) {
        int step = delta > 0 ? BZOOM_STEP : -BZOOM_STEP;
        bshell_tab_set_zoom(s, tab->zoom_pct + step);
        return;
    }
    if (tab->page == BPAGE_NONE) {
        binput_t in;
        memset(&in, 0, sizeof(in));
        in.type = BIN_MOUSE_WHEEL;
        in.x = x - bshell_content_x(s);
        in.y = y - bshell_content_y(s);
        /* Convert wheel notches into CSS pixels (matching native page speed). */
        in.a = delta * 48;
        in.modifiers = mods;
        (void)bshell_send_input(s, tab, &in);
    } else {
        bsui_page_scroll_by(s, tab, -delta * 48);
    }
    s->dirty = 1;
}

/* ------------------------------------------------------------------------- */
/* Keyboard                                                                  */
/* ------------------------------------------------------------------------- */
static void sh_edit_copy(bshell_t* s, sh_edit_t* e) {
    if (!*e->sel_all) {
        bshell_flash(s, "Select all (Ctrl+A) to copy the whole field");
        return;
    }
    if (s->platform.clipboard_set && s->platform.clipboard_set(s->platform.user, e->buf) == 0)
        bshell_flash(s, "Copied");
    else
        bshell_flash(s, "Clipboard unavailable");
}

static int sh_edit_key(bshell_t* s, int key, uint32_t mods, const char* utf8) {
    sh_edit_t e;
    if (!sh_edit_get(s, &e)) return 0;
    int ctrl = (mods & BSHELL_MOD_CTRL) != 0;
    int shift = (mods & BSHELL_MOD_SHIFT) != 0;
    int alt = (mods & BSHELL_MOD_ALT) != 0;
    if (ctrl) {
        int k = sh_key_lower(key);
        if (k == 'a') {
            *e.sel_all = 1;
            *e.cursor = *e.len;
            s->dirty = 1;
            return 1;
        }
        if (k == 'c' || k == 'x') {
            sh_edit_copy(s, &e);
            if (k == 'x' && *e.sel_all) {
                *e.len = 0;
                *e.cursor = 0;
                *e.sel_all = 0;
                e.buf[0] = 0;
                sh_edit_changed(s, &e);
            }
            s->dirty = 1;
            return 1;
        }
        if (k == 'v') {
            sh_edit_paste(s, &e);
            sh_edit_changed(s, &e);
            s->dirty = 1;
            return 1;
        }
        return 0;
    }
    if (key == BKEY_LEFT) {
        if (*e.sel_all) { *e.cursor = 0; *e.sel_all = 0; }
        else *e.cursor = burl_utf8_prev(e.buf, *e.cursor, *e.len);
        s->dirty = 1;
        return 1;
    }
    if (key == BKEY_RIGHT) {
        if (*e.sel_all) { *e.cursor = *e.len; *e.sel_all = 0; }
        else *e.cursor = burl_utf8_next(e.buf, *e.cursor, *e.len);
        s->dirty = 1;
        return 1;
    }
    if (key == BKEY_HOME) { *e.cursor = 0; *e.sel_all = 0; s->dirty = 1; return 1; }
    if (key == BKEY_END) { *e.cursor = *e.len; *e.sel_all = 0; s->dirty = 1; return 1; }
    if (key == BKEY_BACKSPACE || key == BKEY_DELETE) {
        if (key == BKEY_BACKSPACE) sh_edit_backspace(&e);
        else sh_edit_delete(&e);
        sh_edit_changed(s, &e);
        s->dirty = 1;
        return 1;
    }
    if (key == BKEY_ENTER) {
        if (e.kind == 0) {
            if (s->suggestion_visible && s->suggestion_sel >= 0 &&
                s->suggestion_sel < s->suggestion_count) {
                char url[BURL_MAX];
                sh_copy(url, sizeof(url), s->suggestions[s->suggestion_sel].url);
                bsui_addr_cancel(s);
                bshell_tab_t* tab = bshell_active_tab(s);
                if (tab) (void)bshell_navigate_url(s, tab, url, 1);
            } else {
                sh_addr_commit(s);
            }
        } else if (e.kind == 1) {
            bsui_find_step(s, shift ? -1 : 1);
        } else {
            char text[256];
            sh_copy(text, sizeof(text), s->home_edit);
            s->focus = BSHELL_FOCUS_NONE;
            s->home_sel_all = 0;
            if (text[0]) {
                s->home_edit[0] = 0;
                s->home_len = 0;
                s->home_cursor = 0;
                (void)bshell_navigate(s, text);
            }
        }
        s->dirty = 1;
        return 1;
    }
    if (e.kind == 0 && key == BKEY_TAB) {
        if (s->suggestion_visible && s->suggestion_count > 0) {
            int pick = (s->suggestion_sel >= 0 && s->suggestion_sel < s->suggestion_count)
                           ? s->suggestion_sel : 0;
            sh_addr_complete(s, s->suggestions[pick].url);
        } else if (s->suggestion_count > 0) {
            int m = burl_prefix_match_ci(s->suggestions[0].url, s->addr_edit);
            if (m == s->addr_len && strlen(s->suggestions[0].url) > (size_t)m)
                sh_addr_complete(s, s->suggestions[0].url);
        }
        return 1;
    }
    if (e.kind == 0 && (key == BKEY_DOWN || key == BKEY_UP)) {
        if (!s->suggestion_visible) {
            if (key == BKEY_DOWN && s->suggestion_count > 0) {
                s->suggestion_visible = 1;
                s->suggestion_sel = 0;
            }
        } else if (s->suggestion_count > 0) {
            if (key == BKEY_DOWN)
                s->suggestion_sel = (s->suggestion_sel < 0) ? 0 : (s->suggestion_sel + 1) % s->suggestion_count;
            else
                s->suggestion_sel = (s->suggestion_sel <= 0) ? s->suggestion_count - 1 : s->suggestion_sel - 1;
        }
        s->dirty = 1;
        return 1;
    }
    const char* text = NULL;
    char one[2] = { (char)key, 0 };
    if (key == BKEY_UTF8 && utf8 && utf8[0]) text = utf8;
    else if (key >= 32 && key < 127 && !alt) text = one;
    if (text) {
        sh_edit_insert(&e, text, strlen(text));
        sh_edit_changed(s, &e);
        s->dirty = 1;
        return 1;
    }
    return 0;
}

static int sh_global_key(bshell_t* s, bshell_tab_t* tab, int key, uint32_t mods) {
    int ctrl = (mods & BSHELL_MOD_CTRL) != 0;
    int shift = (mods & BSHELL_MOD_SHIFT) != 0;
    int alt = (mods & BSHELL_MOD_ALT) != 0;
    int k = sh_key_lower(key);
    if (key == BKEY_F5) {
        bshell_tab_reload(s, (ctrl || shift) ? 1 : 0);
        return 1;
    }
    if (key == BKEY_F3) {
        if (s->find_open) bsui_find_step(s, shift ? -1 : 1);
        else bsui_find_open(s);
        return 1;
    }
    if (alt) {
        if (key == BKEY_LEFT) { bshell_tab_back(s); return 1; }
        if (key == BKEY_RIGHT) { bshell_tab_forward(s); return 1; }
        if (key == BKEY_HOME) { bshell_tab_home(s); return 1; }
        if (k == 'd') { bsui_addr_begin(s); return 1; }
        return 0;
    }
    if (!ctrl) return 0;
    if (k == 't') { (void)bshell_new_tab(s, "", 1); return 1; }
    if (k == 'w') { (void)bshell_close_tab(s, s->active); return 1; }
    if (key == BKEY_TAB) { bshell_next_tab(s, shift ? -1 : 1); return 1; }
    if (k == 'l') {
        if (s->focus == BSHELL_FOCUS_ADDR) {
            s->addr_sel_all = 1;
            s->addr_cursor = s->addr_len;
            s->suggestion_visible = 0;
            s->dirty = 1;
        } else {
            bsui_addr_begin(s);
        }
        return 1;
    }
    if (k == 'f') { bsui_find_open(s); return 1; }
    if (k == 'r') { bshell_tab_reload(s, shift ? 1 : 0); return 1; }
    if (k == 'h') { sh_open_overlay(s, BSHELL_OVERLAY_HISTORY); return 1; }
    if (k == 'j') { sh_open_overlay(s, BSHELL_OVERLAY_DOWNLOADS); return 1; }
    if (k == 'd') { (void)bshell_bookmark_toggle_active(s); return 1; }
    if (k == 'u') { bshell_tab_view_source(s); return 1; }
    if (k == 'g') {
        if (s->find_open) bsui_find_step(s, shift ? -1 : 1);
        else bsui_find_open(s);
        return 1;
    }
    if (key == '=' || key == '+') {
        if (tab) bshell_tab_set_zoom(s, tab->zoom_pct + BZOOM_STEP);
        return 1;
    }
    if (key == '-') {
        if (tab) bshell_tab_set_zoom(s, tab->zoom_pct - BZOOM_STEP);
        return 1;
    }
    if (key == '0') {
        if (tab) bshell_tab_set_zoom(s, BZOOM_DEFAULT);
        return 1;
    }
    return 0;
}

void bshell_key_down(bshell_t* s, int key, uint32_t mods, const char* utf8) {
    if (!s) return;
    s->dirty = 1;
    if (key == BKEY_F11) { s->toggle_fullscreen = 1; return; }
    if (key == BKEY_ESC) {
        if (s->overlay != BSHELL_OVERLAY_NONE) { bsui_close_overlays(s); return; }
        if (s->focus == BSHELL_FOCUS_ADDR) {
            if (s->suggestion_visible) { s->suggestion_visible = 0; s->suggestion_sel = -1; }
            else bsui_addr_cancel(s);
            return;
        }
        if (s->focus == BSHELL_FOCUS_HOME) {
            s->focus = BSHELL_FOCUS_NONE;
            s->home_sel_all = 0;
            return;
        }
        if (s->focus == BSHELL_FOCUS_FIND) { bsui_close_find(s); return; }
        if (s->find_open) { bsui_close_find(s); return; }
        bshell_tab_t* tab = bshell_active_tab(s);
        if (tab && tab->loading) { bshell_tab_stop(s); return; }
        return;
    }
    if (s->overlay != BSHELL_OVERLAY_NONE) bsui_close_overlays(s);
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    if (sh_global_key(s, tab, key, mods)) return;
    if (s->focus != BSHELL_FOCUS_NONE) {
        if (sh_edit_key(s, key, mods, utf8)) return;
        return;
    }
    int ctrl = (mods & BSHELL_MOD_CTRL) != 0;
    int alt = (mods & BSHELL_MOD_ALT) != 0;
    if (ctrl) {
        int k = sh_key_lower(key);
        if (k == 'c') {
            if (tab->page == BPAGE_NONE) (void)bsui_send_input_simple(s, tab, BIN_COPY, 0, 0, NULL);
            else bshell_flash(s, "Nothing selected");
            return;
        }
        if (k == 'v') {
            if (tab->page == BPAGE_NONE) sh_paste_to_renderer(s, tab);
            return;
        }
        if (k == 'a') {
            if (tab->page == BPAGE_NONE) (void)bsui_send_input_simple(s, tab, BIN_SELECT_ALL, 0, 0, NULL);
            return;
        }
        return;
    }
    if (tab->page == BPAGE_NONE) {
        sh_send_key_input(s, tab, BIN_KEY_DOWN, key, mods, utf8);
        return;
    }
    /* Native page keyboard scrolling and typing into the home search box. */
    int page_h = bshell_content_h(s);
    if (key == BKEY_UP) bsui_page_scroll_by(s, tab, -48);
    else if (key == BKEY_DOWN) bsui_page_scroll_by(s, tab, 48);
    else if (key == BKEY_PGUP) bsui_page_scroll_by(s, tab, -(page_h - 40));
    else if (key == BKEY_PGDN) bsui_page_scroll_by(s, tab, page_h - 40);
    else if (key == BKEY_HOME) bsui_page_scroll_by(s, tab, -tab->native_scroll);
    else if (key == BKEY_END) bsui_page_scroll_by(s, tab, 1000000);
    else if (key == ' ' && tab->page == BPAGE_HOME && !tab->find_active) bsui_page_scroll_by(s, tab, page_h - 40);
    else if (tab->page == BPAGE_HOME && !alt) {
        char one[2] = { (char)key, 0 };
        const char* text = NULL;
        if (key == BKEY_UTF8 && utf8 && utf8[0]) text = utf8;
        else if (key >= 32 && key < 127) text = one;
        if (text) {
            sh_edit_t e;
            s->focus = BSHELL_FOCUS_HOME;
            s->home_edit[0] = 0;
            s->home_len = 0;
            s->home_cursor = 0;
            s->home_sel_all = 0;
            if (sh_edit_get(s, &e)) {
                sh_edit_insert(&e, text, strlen(text));
                sh_edit_changed(s, &e);
            }
        }
    }
}

void bshell_key_up(bshell_t* s, int key, uint32_t mods) {
    if (!s) return;
    if (s->overlay != BSHELL_OVERLAY_NONE) return;
    if (s->focus != BSHELL_FOCUS_NONE) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab || tab->page != BPAGE_NONE) return;
    sh_send_key_input(s, tab, BIN_KEY_UP, key, mods, NULL);
}

void bshell_text_input(bshell_t* s, const char* utf8) {
    if (!s || !utf8 || !utf8[0]) return;
    if (s->overlay != BSHELL_OVERLAY_NONE) return;
    if (s->focus != BSHELL_FOCUS_NONE) {
        sh_edit_t e;
        if (sh_edit_get(s, &e)) {
            sh_edit_insert(&e, utf8, strlen(utf8));
            sh_edit_changed(s, &e);
            s->dirty = 1;
        }
        return;
    }
    bshell_tab_t* tab = bshell_active_tab(s);
    if (tab && tab->page == BPAGE_NONE) sh_send_key_input(s, tab, BIN_KEY_DOWN, BKEY_UTF8, 0, utf8);
}

int bshell_ime_cursor(const bshell_t* s, int* out_x, int* out_y) {
    if (!s || !out_x || !out_y) return 0;
    if (s->focus == BSHELL_FOCUS_ADDR) {
        brect_t a;
        bsui_addr_rect(s, &a);
        int x = a.x + 32 + sh_prefix_width(s->addr_edit, s->addr_cursor);
        if (x > a.x + a.w - 8) x = a.x + a.w - 8;
        *out_x = x;
        *out_y = a.y + 6;
        return 1;
    }
    if (s->focus == BSHELL_FOCUS_FIND) {
        brect_t f;
        bsui_findbar_rect(s, &f);
        int x = f.x + 8 + sh_prefix_width(s->find_edit, s->find_cursor);
        if (x > f.x + f.w - 32) x = f.x + f.w - 32;
        *out_x = x;
        *out_y = f.y + 6;
        return 1;
    }
    if (s->focus == BSHELL_FOCUS_HOME) {
        bshell_tab_t* tab = bshell_active_tab((bshell_t*)s);
        if (tab && tab->page == BPAGE_HOME) {
            bsui_ctl_t ctls[32];
            int n = bsui_native_ctls(s, tab, ctls, 32);
            const bsui_ctl_t* c = bsui_find_ctl(ctls, n, BSCTL_HOME_SEARCH);
            if (c) {
                int x = c->r.x + 8 + sh_prefix_width(s->home_edit, s->home_cursor);
                if (x > c->r.x + c->r.w - 8) x = c->r.x + c->r.w - 8;
                *out_x = x;
                *out_y = c->r.y + 8;
                return 1;
            }
        }
    }
    return 0;
}
