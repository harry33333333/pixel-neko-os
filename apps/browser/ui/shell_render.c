/* Neko Browse v3 shell renderer.  All drawing goes through bshell_canvas_t;
 * the PXE entry implements the canvas with pxe_fill_rect / pxe_draw_text /
 * pxe_text_width.  Native page rows are skipped unless fully inside the page
 * area because the PXE canvas has no rectangular clip. */
#include "shell_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COL_BG          0xF0F2F5u
#define COL_TOOL        0xE4E9F0u
#define COL_TAB         0xD3DAE3u
#define COL_TAB_ACTIVE  0xFFFFFFu
#define COL_BORDER      0xAAB4C0u
#define COL_INK         0x172033u
#define COL_MUTED       0x5A6878u
#define COL_ACCENT      0x2563EBu
#define COL_ACCENT_SOFT 0xDBEAFEu
#define COL_WHITE       0xFFFFFFu
#define COL_PAGE        0xF4F6FBu
#define COL_ERROR       0xB91C1Cu
#define COL_WARN        0xB45309u
#define COL_OK          0x166534u
#define COL_HOVER       0xEFF4FFu
#define COL_LINK        0x1D4ED8u
#define COL_SCRUB       0x9AA8B8u
#define COL_TRACK       0xD7DEE7u

static void cv_fill(bshell_canvas_t* cv, int x, int y, int w, int h, uint32_t color) {
    if (w > 0 && h > 0) cv->fill_rect(cv->user, x, y, w, h, color);
}
static void cv_rect(bshell_canvas_t* cv, int x, int y, int w, int h, uint32_t color) {
    if (w > 0 && h > 0) cv->draw_rect(cv->user, x, y, w, h, color);
}
static void cv_hline(bshell_canvas_t* cv, int x, int y, int w, uint32_t color) {
    if (w > 0) cv->hline(cv->user, x, y, w, color);
}
static void cv_text(bshell_canvas_t* cv, int x, int y, int max_w, const char* text, uint32_t color) {
    if (text && text[0] && max_w > 0) cv->text(cv->user, x, y, max_w, text, color);
}
static int cv_tw(bshell_canvas_t* cv, const char* text) {
    if (!text) return 0;
    if (cv->text_width) return cv->text_width(cv->user, text);
    return bsui_text_width_px(text);
}

static void draw_button(bshell_canvas_t* cv, const brect_t* r, const char* label, int active) {
    if (!r || r->w <= 0 || r->h <= 0) return;
    cv_fill(cv, r->x, r->y, r->w, r->h, active ? COL_ACCENT : COL_WHITE);
    cv_rect(cv, r->x, r->y, r->w, r->h, active ? COL_ACCENT : COL_BORDER);
    int w = cv_tw(cv, label);
    int tx = r->x + (r->w - w) / 2;
    if (tx < r->x + 3) tx = r->x + 3;
    cv_text(cv, tx, r->y + (r->h - 16) / 2, r->w - 6, label, active ? COL_WHITE : COL_INK);
}

static int view_row_ok(const bshell_t* s, int y, int h) {
    return y >= BSHELL_CHROME_H && y + h <= BSHELL_CHROME_H + bshell_content_h(s);
}

static void format_bytes(uint64_t bytes, char* out, size_t cap) {
    if (bytes >= 1024ull * 1024ull * 1024ull)
        snprintf(out, cap, "%llu.%lluGB", (unsigned long long)(bytes / (1024ull * 1024ull * 1024ull)),
                 (unsigned long long)((bytes % (1024ull * 1024ull * 1024ull)) / (1024ull * 1024ull * 1024ull / 10)));
    else if (bytes >= 1024ull * 1024ull)
        snprintf(out, cap, "%lluKB", (unsigned long long)(bytes / 1024ull));
    else if (bytes >= 1024ull)
        snprintf(out, cap, "%lluKB", (unsigned long long)(bytes / 1024ull));
    else
        snprintf(out, cap, "%lluB", (unsigned long long)bytes);
}

/* Draw wrapped text (UTF-8, byte-safe) inside the page area; returns next y. */
static int draw_wrapped(bshell_canvas_t* cv, int x, int y, int max_w, int max_lines,
                        const char* text, uint32_t color) {
    if (!text) return y;
    int max_chars = max_w / 8;
    if (max_chars < 8) max_chars = 8;
    char line[256];
    int col = 0, lines = 0;
    const unsigned char* p = (const unsigned char*)text;
    while (*p && lines < max_lines) {
        if (*p == '\r') { p++; continue; }
        if (*p == '\n') {
            line[col] = 0;
            cv_text(cv, x, y, max_w, line, color);
            y += 18;
            lines++;
            col = 0;
            p++;
            continue;
        }
        unsigned char c = *p;
        int adv = 1;
        if ((c & 0xE0) == 0xC0) adv = 2;
        else if ((c & 0xF0) == 0xE0) adv = 3;
        else if ((c & 0xF8) == 0xF0) adv = 4;
        for (int i = 1; i < adv; ++i) if (!p[i]) adv = i;
        if (col >= max_chars || col + adv >= (int)sizeof(line)) {
            line[col] = 0;
            cv_text(cv, x, y, max_w, line, color);
            y += 18;
            lines++;
            col = 0;
            if (lines >= max_lines) break;
        }
        for (int i = 0; i < adv; ++i) line[col++] = (char)p[i];
        p += adv;
    }
    if (col > 0 && lines < max_lines) {
        line[col] = 0;
        cv_text(cv, x, y, max_w, line, color);
        y += 18;
    }
    return y;
}

/* ------------------------------------------------------------------------- */
/* Native pages                                                              */
/* ------------------------------------------------------------------------- */
static const char* err_title(int kind) {
    switch (kind) {
        case BERR_DNS: return "This site can't be reached";
        case BERR_TIMEOUT: return "Connection timed out";
        case BERR_CERT: return "Your connection is not private";
        case BERR_TLS: return "Secure connection failed";
        case BERR_CONNECT: return "This site can't be reached";
        case BERR_HTTP: return "The server returned an error";
        default: return "This page couldn't be loaded";
    }
}

static void draw_page_home(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab,
                           const bsui_ctl_t* ctls, int nctl) {
    int base = BSHELL_CHROME_H - tab->native_scroll;
    cv_fill(cv, 0, BSHELL_CHROME_H, bshell_content_w(s), bshell_content_h(s), COL_PAGE);
    int cw = bshell_content_w(s);
    int inner = cw - 48;
    if (inner < 80) inner = 80;

    if (view_row_ok(s, base + BS_HOME_TITLE_Y, 20))
        cv_text(cv, 24, base + BS_HOME_TITLE_Y, inner, "Neko Browse", COL_ACCENT);
    if (view_row_ok(s, base + BS_HOME_SUB_Y, 16))
        cv_text(cv, 24, base + BS_HOME_SUB_Y, inner, "Search the web or continue from your bookmarks and history.", COL_MUTED);

    const bsui_ctl_t* search = bsui_find_ctl(ctls, nctl, BSCTL_HOME_SEARCH);
    const bsui_ctl_t* btn = bsui_find_ctl(ctls, nctl, BSCTL_HOME_SEARCH_BTN);
    if (search && view_row_ok(s, search->r.y, search->r.h)) {
        const brect_t* r = &search->r;
        cv_fill(cv, r->x, r->y, r->w, r->h, COL_WHITE);
        cv_rect(cv, r->x, r->y, r->w, r->h, s->focus == BSHELL_FOCUS_HOME ? COL_ACCENT : COL_BORDER);
        const char* text = s->home_edit[0] ? s->home_edit : "Search the web or type a URL";
        uint32_t color = s->home_edit[0] ? COL_INK : COL_MUTED;
        cv_text(cv, r->x + 8, r->y + 8, r->w - 16, text, color);
        if (s->focus == BSHELL_FOCUS_HOME) {
            int prefix = 0;
            int cut = s->home_cursor;
            if (cut > s->home_len) cut = s->home_len;
            char tmp[256];
            if (cut >= (int)sizeof(tmp)) cut = (int)sizeof(tmp) - 1;
            memcpy(tmp, s->home_edit, (size_t)cut);
            tmp[cut] = 0;
            prefix = cv_tw(cv, tmp);
            int cx = r->x + 8 + prefix;
            if (cx > r->x + r->w - 8) cx = r->x + r->w - 8;
            cv->vline(cv->user, cx, r->y + 5, r->h - 10, COL_ACCENT);
        }
    }
    if (btn && view_row_ok(s, btn->r.y, btn->r.h)) draw_button(cv, &btn->r, "Search", 0);

    int nbm = s->bookmarks.count > BS_HOME_MAX_BM ? BS_HOME_MAX_BM : s->bookmarks.count;
    if (view_row_ok(s, base + BS_HOME_BM_HEAD_Y, 16))
        cv_text(cv, 24, base + BS_HOME_BM_HEAD_Y, inner, "Bookmarks", COL_INK);
    if (nbm == 0 && view_row_ok(s, base + BS_HOME_BM_Y, 16))
        cv_text(cv, 24, base + BS_HOME_BM_Y, inner, "No bookmarks yet - press Ctrl+D on a page to add one.", COL_MUTED);
    for (int i = 0; i < nbm; ++i) {
        const bsui_ctl_t* c = bsui_find_ctl(ctls, nctl, BSCTL_HOME_BOOKMARK_BASE + i);
        if (!c || !view_row_ok(s, c->r.y, c->r.h)) continue;
        const bshell_entry_t* e = &s->bookmarks.items[i];
        cv_fill(cv, c->r.x, c->r.y, c->r.w, c->r.h, COL_WHITE);
        cv_rect(cv, c->r.x, c->r.y, c->r.w, c->r.h, 0xDDE3ECu);
        const char* title = e->title[0] ? e->title : e->url;
        int tmax = c->r.w * 45 / 100;
        cv_text(cv, c->r.x + 6, c->r.y + 3, tmax, title, COL_INK);
        cv_text(cv, c->r.x + 6 + tmax + 6, c->r.y + 3, c->r.w - tmax - 18, e->url, COL_LINK);
    }

    int hist_head_y = BS_HOME_BM_Y + nbm * BS_HOME_ROW_H + 8;
    int nhist = s->history.count > BS_HOME_MAX_HIST ? BS_HOME_MAX_HIST : s->history.count;
    if (view_row_ok(s, base + hist_head_y, 16))
        cv_text(cv, 24, base + hist_head_y, inner, "Recent history", COL_INK);
    if (nhist == 0 && view_row_ok(s, base + hist_head_y + 22, 16))
        cv_text(cv, 24, base + hist_head_y + 22, inner, "No history yet.", COL_MUTED);
    for (int i = 0; i < nhist; ++i) {
        const bsui_ctl_t* c = bsui_find_ctl(ctls, nctl, BSCTL_HOME_HISTORY_BASE + i);
        if (!c || !view_row_ok(s, c->r.y, c->r.h)) continue;
        const bshell_entry_t* e = &s->history.items[i];
        const char* title = e->title[0] ? e->title : e->url;
        int tmax = c->r.w * 45 / 100;
        cv_text(cv, c->r.x + 4, c->r.y + 3, tmax, title, COL_INK);
        cv_text(cv, c->r.x + 10 + tmax, c->r.y + 3, c->r.w - tmax - 16, e->url, COL_MUTED);
    }
}

static const char* settings_button_label(const bshell_t* s, int id, int* active) {
    *active = 0;
    switch (id) {
        case BSCTL_SET_SEARCH_BAIDU: *active = s->settings.search_engine == BSEARCH_BAIDU; return "Baidu";
        case BSCTL_SET_SEARCH_BING: *active = s->settings.search_engine == BSEARCH_BING; return "Bing";
        case BSCTL_SET_UA_COMPAT: *active = s->settings.ua_mode == BUA_COMPAT; return "Compatible";
        case BSCTL_SET_UA_NEKO: *active = s->settings.ua_mode == BUA_NEKO; return "Neko only";
        case BSCTL_SET_JS_ON: *active = s->settings.js_enabled != 0; return "On";
        case BSCTL_SET_JS_OFF: *active = s->settings.js_enabled == 0; return "Off";
        case BSCTL_SET_IMG_ON: *active = s->settings.images_enabled != 0; return "On";
        case BSCTL_SET_IMG_OFF: *active = s->settings.images_enabled == 0; return "Off";
        case BSCTL_SET_TP_ALLOW: *active = s->settings.third_party_cookies == BCOOKIE_ALLOW_THIRD; return "Allow";
        case BSCTL_SET_TP_BLOCK: *active = s->settings.third_party_cookies == BCOOKIE_BLOCK_THIRD; return "Block";
        case BSCTL_SET_ZOOM_MINUS: return "-";
        case BSCTL_SET_ZOOM_PLUS: return "+";
        case BSCTL_SET_HEAP_MINUS: return "-";
        case BSCTL_SET_HEAP_PLUS: return "+";
        case BSCTL_SET_CLEAR_COOKIES: return "Cookies";
        case BSCTL_SET_CLEAR_CACHE: return "Cache";
        case BSCTL_SET_CLEAR_STORAGE: return "Storage";
        case BSCTL_SET_CLEAR_HISTORY: return "History";
        case BSCTL_SET_CLEAR_ALL: return "All";
        default: return NULL;
    }
}

static void draw_page_settings(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab,
                               const bsui_ctl_t* ctls, int nctl) {
    int base = BSHELL_CHROME_H - tab->native_scroll;
    int cw = bshell_content_w(s);
    int inner = cw - 48;
    if (inner < 80) inner = 80;
    cv_fill(cv, 0, BSHELL_CHROME_H, cw, bshell_content_h(s), COL_PAGE);

    if (view_row_ok(s, base + BS_SET_HEAD_Y, 20))
        cv_text(cv, 24, base + BS_SET_HEAD_Y, inner, "Settings", COL_ACCENT);

    struct { const char* label; int ctl; } rows[7] = {
        {"Default search engine", BSCTL_SET_SEARCH_BAIDU},
        {"User-Agent", BSCTL_SET_UA_COMPAT},
        {"JavaScript", BSCTL_SET_JS_ON},
        {"Images", BSCTL_SET_IMG_ON},
        {"Third-party cookies", BSCTL_SET_TP_ALLOW},
        {"Default zoom", BSCTL_SET_ZOOM_MINUS},
        {"JS heap limit", BSCTL_SET_HEAP_MINUS},
    };
    for (int i = 0; i < 7; ++i) {
        const bsui_ctl_t* c = bsui_find_ctl(ctls, nctl, rows[i].ctl);
        if (!c) continue;
        int y = c->r.y;
        if (view_row_ok(s, y, 24)) {
            cv_text(cv, 24, y + 4, BS_SET_CTL_X - 30, rows[i].label, COL_INK);
            if (i == 5) {
                char val[24];
                snprintf(val, sizeof(val), "%d%%", s->settings.default_zoom_pct);
                cv_text(cv, c->r.x + 38, y + 4, 80, val, COL_INK);
            } else if (i == 6) {
                char val[32];
                snprintf(val, sizeof(val), "%u MiB", (unsigned)s->settings.js_heap_limit_mb);
                cv_text(cv, c->r.x + 38, y + 4, 120, val, COL_INK);
            }
        }
    }
    if (view_row_ok(s, base + BS_SET_CLEAR_HEAD_Y, 16))
        cv_text(cv, 24, base + BS_SET_CLEAR_HEAD_Y, inner, "Clear browsing data", COL_INK);
    if (view_row_ok(s, base + BS_SET_COOKIE_HEAD_Y, 16))
        cv_text(cv, 24, base + BS_SET_COOKIE_HEAD_Y, inner, "Cookies and site data", COL_INK);
    if (s->cookie_site_count == 0 && view_row_ok(s, base + BS_SET_COOKIE_Y, 16))
        cv_text(cv, 24, base + BS_SET_COOKIE_Y, inner, "No cookies stored.", COL_MUTED);

    for (int i = 0; i < nctl; ++i) {
        const bsui_ctl_t* c = &ctls[i];
        if (c->id >= BSCTL_SET_COOKIE_DELETE_BASE &&
            c->id < BSCTL_SET_COOKIE_DELETE_BASE + BSHELL_MAX_COOKIE_SITES) {
            if (!view_row_ok(s, c->r.y, c->r.h)) continue;
            int idx = c->id - BSCTL_SET_COOKIE_DELETE_BASE;
            if (idx >= s->cookie_site_count) continue;
            char line[200];
            snprintf(line, sizeof(line), "%s (%d)", s->cookie_sites[idx].site, s->cookie_sites[idx].count);
            cv_text(cv, 24, c->r.y + 4, c->r.x - 32, line, COL_INK);
            draw_button(cv, &c->r, "Delete", 0);
            continue;
        }
        int active = 0;
        const char* label = settings_button_label(s, c->id, &active);
        if (!label) continue;
        if (!view_row_ok(s, c->r.y, c->r.h)) continue;
        draw_button(cv, &c->r, label, active);
    }
}

static void draw_page_about(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab,
                            const bsui_ctl_t* ctls, int nctl) {
    int base = BSHELL_CHROME_H - tab->native_scroll;
    int cw = bshell_content_w(s);
    int inner = cw - 48;
    if (inner < 80) inner = 80;
    cv_fill(cv, 0, BSHELL_CHROME_H, cw, bshell_content_h(s), COL_PAGE);
    if (view_row_ok(s, base + BS_ABOUT_HEAD_Y, 20))
        cv_text(cv, 24, base + BS_ABOUT_HEAD_Y, inner, "About Neko Browse", COL_ACCENT);
    char line[220];
    snprintf(line, sizeof(line), "Neko Browse %s - Pixel Neko OS %s", BSHELL_VERSION, BSHELL_OS_VERSION);
    if (view_row_ok(s, base + BS_ABOUT_VER_Y, 16)) cv_text(cv, 24, base + BS_ABOUT_VER_Y, inner, line, COL_INK);
    if (view_row_ok(s, base + BS_ABOUT_VER_Y + 22, 16))
        cv_text(cv, 24, base + BS_ABOUT_VER_Y + 22, inner,
                "Rendering: Lexbor HTML5/DOM + litehtml layout + QuickJS-NG JavaScript.", COL_MUTED);
    if (view_row_ok(s, base + BS_ABOUT_VER_Y + 42, 16))
        cv_text(cv, 24, base + BS_ABOUT_VER_Y + 42, inner,
                "Networking: libcurl multi + nghttp2 + Mbed TLS, RFC 6265bis CookieJar.", COL_MUTED);
    if (view_row_ok(s, base + BS_ABOUT_LIST_HEAD_Y, 16))
        cv_text(cv, 24, base + BS_ABOUT_LIST_HEAD_Y, inner, "Third-party components and licenses", COL_INK);
    int count = bshell_license_count();
    for (int i = 0; i < count; ++i) {
        const bsui_ctl_t* c = bsui_find_ctl(ctls, nctl, BSCTL_ABOUT_LICENSE_BASE + i);
        if (!c || !view_row_ok(s, c->r.y, c->r.h)) continue;
        cv_text(cv, 24, c->r.y + 3, c->r.w - 84, bshell_license_name(i), COL_INK);
        brect_t b;
        b.x = c->r.x + c->r.w - 66;
        b.y = c->r.y + 2;
        b.w = 60;
        b.h = c->r.h - 4;
        draw_button(cv, &b, "View", 0);
    }
}

static void draw_page_license(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab,
                              const bsui_ctl_t* ctls, int nctl) {
    int base = BSHELL_CHROME_H - tab->native_scroll;
    int cw = bshell_content_w(s);
    int inner = cw - 48;
    if (inner < 80) inner = 80;
    cv_fill(cv, 0, BSHELL_CHROME_H, cw, bshell_content_h(s), COL_PAGE);
    const bsui_ctl_t* back = bsui_find_ctl(ctls, nctl, BSCTL_LICENSE_BACK);
    if (back && view_row_ok(s, back->r.y, back->r.h)) draw_button(cv, &back->r, "Back to about", 0);
    char line[200];
    int idx = tab->license_index;
    snprintf(line, sizeof(line), "%s - %s", bshell_license_name(idx), bshell_license_id(idx));
    if (view_row_ok(s, base + BS_LICENSE_TITLE_Y, 16))
        cv_text(cv, 24, base + BS_LICENSE_TITLE_Y, inner, line, COL_INK);
    if (s->license_missing) {
        if (view_row_ok(s, base + BS_LICENSE_TEXT_Y, 16))
            cv_text(cv, 24, base + BS_LICENSE_TEXT_Y, inner, "License text is not available on this system.", COL_MUTED);
        snprintf(line, sizeof(line), "Expected file: system\\licenses\\%s", bshell_license_file(idx));
        if (view_row_ok(s, base + BS_LICENSE_TEXT_Y + BS_LICENSE_LINE_H, 16))
            cv_text(cv, 24, base + BS_LICENSE_TEXT_Y + BS_LICENSE_LINE_H, inner, line, COL_MUTED);
        return;
    }
    int max_chars = inner / 8;
    if (max_chars < 8) max_chars = 8;
    char out[512];
    int col = 0, lineno = 0;
    const unsigned char* p = (const unsigned char*)s->license_buf;
    while (*p) {
        if (*p == '\r') { p++; continue; }
        int newline = (*p == '\n');
        if (newline) p++;
        if (!newline) {
            unsigned char c = *p;
            int adv = 1;
            if ((c & 0xE0) == 0xC0) adv = 2;
            else if ((c & 0xF0) == 0xE0) adv = 3;
            else if ((c & 0xF8) == 0xF0) adv = 4;
            for (int i = 1; i < adv; ++i) if (!p[i]) adv = i;
            if (col >= max_chars || col + adv >= (int)sizeof(out)) {
                out[col] = 0;
                int y = base + BS_LICENSE_TEXT_Y + lineno * BS_LICENSE_LINE_H;
                if (view_row_ok(s, y, 16)) cv_text(cv, 24, y, inner, out, COL_INK);
                lineno++;
                col = 0;
            }
            for (int i = 0; i < adv; ++i) out[col++] = (char)p[i];
            p += adv;
        }
        if (newline || col >= max_chars) {
            if (newline && col == 0) {
                /* blank line */
                lineno++;
                continue;
            }
            out[col] = 0;
            int y = base + BS_LICENSE_TEXT_Y + lineno * BS_LICENSE_LINE_H;
            if (view_row_ok(s, y, 16)) cv_text(cv, 24, y, inner, out, COL_INK);
            lineno++;
            col = 0;
        }
    }
    if (col > 0) {
        out[col] = 0;
        int y = base + BS_LICENSE_TEXT_Y + lineno * BS_LICENSE_LINE_H;
        if (view_row_ok(s, y, 16)) cv_text(cv, 24, y, inner, out, COL_INK);
    }
}

static uint32_t console_level_color(uint32_t level) {
    switch (level) {
        case 3: return COL_ERROR;
        case 2: return COL_WARN;
        case 1: return COL_LINK;
        case 4: return COL_MUTED;
        default: return COL_INK;
    }
}

static const char* console_level_name(uint32_t level) {
    switch (level) {
        case 3: return "ERROR";
        case 2: return "WARN";
        case 1: return "INFO";
        case 4: return "DEBUG";
        default: return "LOG";
    }
}

static void draw_page_console(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab,
                              const bsui_ctl_t* ctls, int nctl) {
    int base = BSHELL_CHROME_H - tab->native_scroll;
    int cw = bshell_content_w(s);
    int inner = cw - 48;
    if (inner < 80) inner = 80;
    cv_fill(cv, 0, BSHELL_CHROME_H, cw, bshell_content_h(s), COL_PAGE);
    if (view_row_ok(s, base + BS_LOG_HEAD_Y, 18))
        cv_text(cv, 24, base + BS_LOG_HEAD_Y, 200, "JS Console", COL_ACCENT);
    const bsui_ctl_t* toggle = bsui_find_ctl(ctls, nctl, BSCTL_CONSOLE_TOGGLE);
    const bsui_ctl_t* clear = bsui_find_ctl(ctls, nctl, BSCTL_CONSOLE_CLEAR);
    if (toggle && view_row_ok(s, toggle->r.y, toggle->r.h))
        draw_button(cv, &toggle->r, s->console_show_all ? "Show: All tabs" : "Show: This tab", 0);
    if (clear && view_row_ok(s, clear->r.y, clear->r.h)) draw_button(cv, &clear->r, "Clear", 0);
    int visible = 0;
    int row = 0;
    for (int i = 0; i < s->console_count; ++i) {
        int idx = (s->console_head - 1 - i + BSHELL_CONSOLE_MAX) % BSHELL_CONSOLE_MAX;
        const bshell_console_entry_t* e = &s->console[idx];
        if (!s->console_show_all && e->tab_id != tab->id) continue;
        visible++;
        int y = base + BS_LOG_FIRST_Y + row * BS_CONSOLE_ROW_H;
        row++;
        if (!view_row_ok(s, y, BS_CONSOLE_ROW_H)) continue;
        char line[700];
        if (s->console_show_all)
            snprintf(line, sizeof(line), "[tab #%u %s] %s", (unsigned)e->tab_id,
                     console_level_name(e->level), e->text);
        else
            snprintf(line, sizeof(line), "[%s] %s", console_level_name(e->level), e->text);
        cv_text(cv, 24, y + 1, inner, line, console_level_color(e->level));
    }
    if (visible == 0 && view_row_ok(s, base + BS_LOG_FIRST_Y, 16))
        cv_text(cv, 24, base + BS_LOG_FIRST_Y, inner,
                s->console_show_all ? "No console messages yet." : "No console messages for this tab.", COL_MUTED);
}

static void draw_page_net(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab,
                          const bsui_ctl_t* ctls, int nctl) {
    int base = BSHELL_CHROME_H - tab->native_scroll;
    int cw = bshell_content_w(s);
    int inner = cw - 48;
    if (inner < 80) inner = 80;
    cv_fill(cv, 0, BSHELL_CHROME_H, cw, bshell_content_h(s), COL_PAGE);
    if (view_row_ok(s, base + BS_LOG_HEAD_Y, 18))
        cv_text(cv, 24, base + BS_LOG_HEAD_Y, 220, "Network internals", COL_ACCENT);
    const bsui_ctl_t* toggle = bsui_find_ctl(ctls, nctl, BSCTL_NET_TOGGLE);
    const bsui_ctl_t* clear = bsui_find_ctl(ctls, nctl, BSCTL_NET_CLEAR);
    if (toggle && view_row_ok(s, toggle->r.y, toggle->r.h))
        draw_button(cv, &toggle->r, s->netlog_show_all ? "Show: All tabs" : "Show: This tab", 0);
    if (clear && view_row_ok(s, clear->r.y, clear->r.h)) draw_button(cv, &clear->r, "Clear", 0);
    int visible = 0, row = 0;
    for (int i = 0; i < s->netlog_count; ++i) {
        int idx = (s->netlog_head - 1 - i + BSHELL_NETLOG_MAX) % BSHELL_NETLOG_MAX;
        const bshell_net_entry_t* e = &s->netlog[idx];
        if (!s->netlog_show_all && e->tab_id != tab->id) continue;
        visible++;
        int y = base + BS_LOG_FIRST_Y + row * BS_NET_ROW_H;
        row++;
        if (!view_row_ok(s, y, BS_NET_ROW_H - 2)) continue;
        char flags[16];
        int fi = 0;
        if (e->flags & BNETLOG_COOKIE_SENT) flags[fi++] = 'K';
        if (e->flags & BNETLOG_SET_COOKIE) flags[fi++] = 'S';
        if (e->flags & BNETLOG_FROM_CACHE) flags[fi++] = 'C';
        if (e->flags & BNETLOG_TLS) flags[fi++] = 'T';
        if (e->flags & BNETLOG_THIRD_PARTY_BLOCKED) flags[fi++] = 'B';
        if (e->flags & BNETLOG_ERROR) flags[fi++] = 'X';
        if (e->flags & BNETLOG_REDIRECT) flags[fi++] = 'R';
        if (fi == 0) flags[fi++] = '-';
        flags[fi] = 0;
        char size[24];
        format_bytes(e->bytes, size, sizeof(size));
        char line[800];
        snprintf(line, sizeof(line), "[%s] %d  %dms  %s  %s%s", flags, e->status,
                 e->duration_ms, size, e->url, s->netlog_show_all ? "" : "");
        cv_text(cv, 24, y + 2, inner, line, (e->flags & BNETLOG_ERROR) ? COL_ERROR : COL_INK);
        char line2[512];
        int n = snprintf(line2, sizeof(line2), "   ");
        if (e->flags & BNETLOG_COOKIE_SENT) n += snprintf(line2 + n, sizeof(line2) - (size_t)n, "cookie-sent ");
        if (e->flags & BNETLOG_SET_COOKIE) n += snprintf(line2 + n, sizeof(line2) - (size_t)n, "set-cookie ");
        if (e->flags & BNETLOG_FROM_CACHE) n += snprintf(line2 + n, sizeof(line2) - (size_t)n, "from-cache ");
        if (e->flags & BNETLOG_TLS) n += snprintf(line2 + n, sizeof(line2) - (size_t)n, "tls ");
        if (e->flags & BNETLOG_THIRD_PARTY_BLOCKED) n += snprintf(line2 + n, sizeof(line2) - (size_t)n, "third-party-blocked ");
        if (e->error[0] && n < (int)sizeof(line2) - 8)
            snprintf(line2 + n, sizeof(line2) - (size_t)n, "error: %s", e->error);
        cv_text(cv, 24, y + 16, inner, line2, COL_MUTED);
    }
    if (visible == 0 && view_row_ok(s, base + BS_LOG_FIRST_Y, 16))
        cv_text(cv, 24, base + BS_LOG_FIRST_Y, inner,
                s->netlog_show_all ? "No network requests recorded." : "No network requests recorded for this tab.", COL_MUTED);
}

static void draw_page_error(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab,
                            const bsui_ctl_t* ctls, int nctl) {
    int cw = bshell_content_w(s);
    int inner = cw - 80;
    if (inner < 80) inner = 80;
    cv_fill(cv, 0, BSHELL_CHROME_H, cw, bshell_content_h(s), COL_PAGE);
    int y = BSHELL_CHROME_H + 36;
    cv_text(cv, 40, y, inner, err_title(tab->error_kind), COL_ERROR);
    y += 34;
    y = draw_wrapped(cv, 40, y, inner, 4,
                     tab->error_detail[0] ? tab->error_detail : "The page could not be loaded.", COL_INK);
    y += 8;
    char url_line[600];
    snprintf(url_line, sizeof(url_line), "Address: %.*s", 560,
             tab->error_url[0] ? tab->error_url : tab->url);
    cv_text(cv, 40, y, inner, url_line, COL_MUTED);
    y += 24;
    if (tab->error_kind == BERR_CERT) {
        cv_text(cv, 40, y, inner, "The certificate is not trusted. Going back is recommended.", COL_MUTED);
        y += 20;
    }
    y += 12;
    const bsui_ctl_t* reload = bsui_find_ctl(ctls, nctl, BSCTL_ERROR_RELOAD);
    const bsui_ctl_t* cont = bsui_find_ctl(ctls, nctl, BSCTL_ERROR_CONTINUE);
    if (reload) draw_button(cv, &reload->r, "Reload", 0);
    if (cont) draw_button(cv, &cont->r, "Continue anyway (unsafe)", 0);
}

static void draw_page_crash(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab,
                            const bsui_ctl_t* ctls, int nctl) {
    int cw = bshell_content_w(s);
    int inner = cw - 80;
    if (inner < 80) inner = 80;
    cv_fill(cv, 0, BSHELL_CHROME_H, cw, bshell_content_h(s), COL_PAGE);
    int y = BSHELL_CHROME_H + 36;
    cv_text(cv, 40, y, inner, "Aw, snap! This tab crashed", COL_ERROR);
    y += 34;
    y = draw_wrapped(cv, 40, y, inner, 3,
                     tab->error_detail[0] ? tab->error_detail :
                     "The renderer process for this tab stopped working. Other tabs are unaffected.",
                     COL_INK);
    y += 10;
    char url_line[600];
    snprintf(url_line, sizeof(url_line), "Address: %.*s", 560,
             tab->error_url[0] ? tab->error_url : tab->url);
    cv_text(cv, 40, y, inner, url_line, COL_MUTED);
    const bsui_ctl_t* reload = bsui_find_ctl(ctls, nctl, BSCTL_CRASH_RELOAD);
    const bsui_ctl_t* close = bsui_find_ctl(ctls, nctl, BSCTL_CRASH_CLOSE);
    if (reload) draw_button(cv, &reload->r, "Reload", 0);
    if (close) draw_button(cv, &close->r, "Close tab", 0);
}

static void draw_native_page(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab) {
    if (tab->page == BPAGE_LICENSE) bsui_ensure_license(s, tab);
    int max_scroll = bsui_native_max_scroll(s, tab);
    if (max_scroll < 0) max_scroll = 0;
    if (tab->native_scroll > max_scroll) tab->native_scroll = max_scroll;
    if (tab->native_scroll < 0) tab->native_scroll = 0;
    bsui_ctl_t ctls[160];
    int nctl = bsui_native_ctls(s, tab, ctls, 160);
    switch (tab->page) {
        case BPAGE_HOME: draw_page_home(s, cv, tab, ctls, nctl); break;
        case BPAGE_SETTINGS: draw_page_settings(s, cv, tab, ctls, nctl); break;
        case BPAGE_ABOUT: draw_page_about(s, cv, tab, ctls, nctl); break;
        case BPAGE_LICENSE: draw_page_license(s, cv, tab, ctls, nctl); break;
        case BPAGE_CONSOLE: draw_page_console(s, cv, tab, ctls, nctl); break;
        case BPAGE_NET_INTERNALS: draw_page_net(s, cv, tab, ctls, nctl); break;
        case BPAGE_ERROR: draw_page_error(s, cv, tab, ctls, nctl); break;
        case BPAGE_CRASH: draw_page_crash(s, cv, tab, ctls, nctl); break;
        default: break;
    }
}

/* ------------------------------------------------------------------------- */
/* Renderer frame page + scrollbar                                           */
/* ------------------------------------------------------------------------- */
static void draw_renderer_page(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab) {
    int cx = bshell_content_x(s), cy = bshell_content_y(s);
    int cw = bshell_content_w(s), ch = bshell_content_h(s);
    cv_fill(cv, cx, cy, cw, ch, COL_WHITE);
    if (tab->frame && tab->frame->pixels) {
        int w = (int)tab->frame->width;
        int h = (int)tab->frame->height;
        if (w > cw) w = cw;
        if (h > ch) h = ch;
        if (w > 0 && h > 0 && cv->blit)
            cv->blit(cv->user, cx, cy, w, h, tab->frame->pixels, (int)tab->frame->stride, 0, 0);
        if (w < cw) cv_fill(cv, cx + w, cy, cw - w, ch, COL_WHITE);
        if (h < ch) cv_fill(cv, cx, cy + h, cw, ch - h, COL_WHITE);
    } else {
        if (tab->loading) {
            char msg[80];
            snprintf(msg, sizeof(msg), "Loading... %d%%", tab->progress / 10);
            cv_text(cv, cx + 24, cy + 24, cw - 48, msg, COL_MUTED);
        } else {
            cv_text(cv, cx + 24, cy + 24, cw - 48, "This page has no content.", COL_MUTED);
        }
    }
    if (tab->loading) {
        int bw = cw * (tab->progress > 0 ? tab->progress : 80) / 1000;
        if (bw < 24) bw = 24;
        if (bw > cw) bw = cw;
        cv_fill(cv, 0, BSHELL_CHROME_H - 3, bw, 2, COL_ACCENT);
    }
    /* Page scrollbar. */
    int ty, th, maxs, vh;
    bsui_scrollbar_thumb(s, tab, &ty, &th, &maxs, &vh);
    cv_fill(cv, cw, cy, BSHELL_SB_W, ch, COL_TOOL);
    cv->vline(cv->user, cw, cy, ch, COL_BORDER);
    if (maxs > 0) {
        cv_fill(cv, cw + 2, cy + 1, BSHELL_SB_W - 4, ch - 2, COL_TRACK);
        cv_fill(cv, cw + 2, ty, BSHELL_SB_W - 4, th, COL_SCRUB);
        cv_rect(cv, cw + 2, ty, BSHELL_SB_W - 4, th, COL_MUTED);
    }
}

static void draw_native_scrollbar(bshell_t* s, bshell_canvas_t* cv, bshell_tab_t* tab) {
    int cw = bshell_content_w(s), cy = bshell_content_y(s), ch = bshell_content_h(s);
    int ty, th, maxs, vh;
    bsui_scrollbar_thumb(s, tab, &ty, &th, &maxs, &vh);
    cv_fill(cv, cw, cy, BSHELL_SB_W, ch, COL_TOOL);
    cv->vline(cv->user, cw, cy, ch, COL_BORDER);
    if (maxs > 0) {
        cv_fill(cv, cw + 2, cy + 1, BSHELL_SB_W - 4, ch - 2, COL_TRACK);
        cv_fill(cv, cw + 2, ty, BSHELL_SB_W - 4, th, COL_SCRUB);
        cv_rect(cv, cw + 2, ty, BSHELL_SB_W - 4, th, COL_MUTED);
    }
}

/* ------------------------------------------------------------------------- */
/* Chrome                                                                    */
/* ------------------------------------------------------------------------- */
static const char* tab_title_for(const bshell_tab_t* tab) {
    if (tab->title[0]) return tab->title;
    if (tab->url[0]) return tab->url;
    return "New Tab";
}

static void draw_tabs_bar(bshell_t* s, bshell_canvas_t* cv) {
    cv_fill(cv, 0, 0, s->width, BSHELL_TABS_H, COL_TAB);
    cv_hline(cv, 0, BSHELL_TABS_H - 1, s->width, COL_BORDER);
    static const char spinner[] = "|/-\\";
    int spin = (int)((s->now_ms / 150) & 3);
    for (int i = 0; i < s->tab_count; ++i) {
        bshell_tab_t* tab = bshell_tab_at(s, i);
        if (!tab) continue;
        brect_t tr, cr;
        bsui_tab_rect(s, i, &tr, &cr);
        if (tr.x >= s->width) break;
        int active = (i == s->active);
        cv_fill(cv, tr.x, 0, tr.w, BSHELL_TABS_H, active ? COL_TAB_ACTIVE : COL_TAB);
        cv->vline(cv->user, tr.x + tr.w - 1, 0, BSHELL_TABS_H, COL_BORDER);
        if (active) cv_hline(cv, tr.x, 0, tr.w, COL_ACCENT);
        int text_w = tr.w - 10;
        if (cr.w > 0) text_w -= cr.w + 3;
        if (text_w < 8) text_w = 8;
        const char* label = tab_title_for(tab);
        cv_text(cv, tr.x + 6, (BSHELL_TABS_H - 16) / 2, text_w, label,
                active ? COL_INK : COL_MUTED);
        if (tab->loading) {
            char sp[2] = { spinner[spin], 0 };
            int sx = cr.w > 0 ? cr.x - 12 : tr.x + tr.w - 14;
            cv_text(cv, sx, (BSHELL_TABS_H - 16) / 2, 12, sp, COL_ACCENT);
        } else if (tab->discarded) {
            int sx = cr.w > 0 ? cr.x - 24 : tr.x + tr.w - 28;
            cv_text(cv, sx, (BSHELL_TABS_H - 16) / 2, 24, "zZ", COL_MUTED);
        }
        if (cr.w > 0) cv_text(cv, cr.x + 2, (BSHELL_TABS_H - 16) / 2, cr.w, "x", COL_MUTED);
    }
    brect_t nr;
    bsui_newtab_rect(s, &nr);
    if (nr.x + nr.w <= s->width && s->tab_count < BSHELL_MAX_TABS) {
        cv_fill(cv, nr.x + 1, 2, nr.w - 2, BSHELL_TABS_H - 5, COL_TAB);
        cv_text(cv, nr.x + 10, (BSHELL_TABS_H - 16) / 2, nr.w - 12, "+", COL_INK);
    }
}

static void draw_nav_bar(bshell_t* s, bshell_canvas_t* cv) {
    int y0 = BSHELL_TABS_H;
    cv_fill(cv, 0, y0, s->width, BSHELL_NAV_H, COL_TOOL);
    cv_hline(cv, 0, BSHELL_CHROME_H - 1, s->width, COL_BORDER);
    bshell_tab_t* tab = bshell_active_tab(s);
    brect_t nav[4];
    bsui_nav_btn_rects(s, nav);
    const char* labels[4];
    labels[0] = "<";
    labels[1] = ">";
    labels[2] = (tab && tab->loading) ? "X" : "R";
    labels[3] = "H";
    for (int i = 0; i < 4; ++i) {
        int enabled = 1;
        if (i == 0) enabled = bshell_can_back(tab);
        if (i == 1) enabled = bshell_can_forward(tab);
        cv_fill(cv, nav[i].x, nav[i].y, nav[i].w, nav[i].h, COL_WHITE);
        cv_rect(cv, nav[i].x, nav[i].y, nav[i].w, nav[i].h, COL_BORDER);
        int tw = cv_tw(cv, labels[i]);
        cv_text(cv, nav[i].x + (nav[i].w - tw) / 2, nav[i].y + (nav[i].h - 16) / 2,
                nav[i].w - 4, labels[i], enabled ? COL_INK : 0xB8C0CCu);
    }
    brect_t addr;
    bsui_addr_rect(s, &addr);
    cv_fill(cv, addr.x, addr.y, addr.w, addr.h, COL_WHITE);
    cv_rect(cv, addr.x, addr.y, addr.w, addr.h, s->focus == BSHELL_FOCUS_ADDR ? COL_ACCENT : COL_BORDER);
    brect_t lockr;
    bsui_lock_rect(s, &lockr);
    const char* lock_text = "!";
    uint32_t lock_color = COL_ERROR;
    if (tab) {
        if (tab->secure == 1) { lock_text = "TLS"; lock_color = COL_OK; }
        else if (tab->secure == 2) { lock_text = "neko"; lock_color = COL_ACCENT; }
        else if (tab->secure == 3) { lock_text = "!"; lock_color = COL_ERROR; }
        else { lock_text = "!"; lock_color = COL_ERROR; }
    }
    cv_text(cv, lockr.x + 2, lockr.y + 2, lockr.w, lock_text, lock_color);

    int text_x = addr.x + 32;
    int avail_w = addr.x + addr.w - 6 - text_x;
    if (avail_w < 16) avail_w = 16;
    if (s->focus == BSHELL_FOCUS_ADDR) {
        int start = 0;
        while (start < s->addr_cursor) {
            char tmp[BURL_MAX];
            int end = s->addr_len;
            if (end > 2047) end = 2047;
            memcpy(tmp, s->addr_edit, (size_t)end);
            tmp[end] = 0;
            int prefix = cv_tw(cv, tmp + start) - cv_tw(cv, tmp + s->addr_cursor);
            if (prefix <= avail_w - 2) break;
            start = burl_utf8_next(s->addr_edit, start, s->addr_len);
        }
        char tmp[BURL_MAX];
        int n = s->addr_len;
        if (n > BURL_MAX - 1) n = BURL_MAX - 1;
        memcpy(tmp, s->addr_edit + start, (size_t)(n - start));
        tmp[n - start] = 0;
        int sel_w = 0;
        if (s->addr_sel_all && s->addr_len > 0) {
            char tmp2[BURL_MAX];
            int m = s->addr_len;
            if (m > BURL_MAX - 1) m = BURL_MAX - 1;
            memcpy(tmp2, s->addr_edit, (size_t)m);
            tmp2[m] = 0;
            sel_w = cv_tw(cv, tmp2);
            if (sel_w > avail_w) sel_w = avail_w;
            if (sel_w > 0) cv_fill(cv, text_x, addr.y + 5, sel_w, 18, COL_ACCENT_SOFT);
        }
        cv_text(cv, text_x, addr.y + 6, avail_w, tmp, s->addr_len ? COL_INK : COL_MUTED);
        /* Inline completion from the top history/bookmark suggestion. */
        if (!s->addr_sel_all && s->addr_cursor == s->addr_len && s->addr_len > 0 &&
            s->suggestion_count > 0 && s->suggestion_visible) {
            int m = burl_prefix_match_ci(s->suggestions[0].url, s->addr_edit);
            if (m == s->addr_len && strlen(s->suggestions[0].url) > (size_t)m) {
                char full[BURL_MAX];
                memcpy(full, s->addr_edit, (size_t)s->addr_len);
                full[s->addr_len] = 0;
                int typed_w = cv_tw(cv, full);
                cv_text(cv, text_x + typed_w, addr.y + 6, avail_w - typed_w,
                        s->suggestions[0].url + m, COL_MUTED);
            }
        }
        int cursor_x = text_x + (s->addr_cursor >= start
                                 ? cv_tw(cv, tmp) - cv_tw(cv, tmp + (s->addr_cursor - start)) : 0);
        if (cursor_x < text_x) cursor_x = text_x;
        if (cursor_x > addr.x + addr.w - 6) cursor_x = addr.x + addr.w - 6;
        cv->vline(cv->user, cursor_x, addr.y + 6, 16, COL_ACCENT);
    } else {
        const char* text = (tab && tab->display_url[0]) ? tab->display_url : "Search or enter address";
        uint32_t color = (tab && tab->display_url[0]) ? COL_INK : COL_MUTED;
        cv_text(cv, text_x, addr.y + 6, avail_w, text, color);
    }

    brect_t side[3];
    bsui_addr_side_rects(s, side);
    int starred = tab && bshell_is_bookmarked(s, tab->url);
    draw_button(cv, &side[0], "*", starred);
    draw_button(cv, &side[1], "DL", s->overlay == BSHELL_OVERLAY_DOWNLOADS);
    draw_button(cv, &side[2], "...", s->overlay == BSHELL_OVERLAY_MAIN);
}

static void draw_find_bar(bshell_t* s, bshell_canvas_t* cv) {
    if (!s->find_open) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    brect_t fr;
    bsui_findbar_rect(s, &fr);
    cv_fill(cv, fr.x, fr.y, fr.w, fr.h, COL_WHITE);
    cv_rect(cv, fr.x, fr.y, fr.w, fr.h, s->focus == BSHELL_FOCUS_FIND ? COL_ACCENT : COL_BORDER);
    int avail = fr.w - 44;
    if (avail < 30) avail = 30;
    if (s->focus == BSHELL_FOCUS_FIND && s->find_sel_all && s->find_len > 0) {
        int w = cv_tw(cv, s->find_edit);
        if (w > avail) w = avail;
        cv_fill(cv, fr.x + 6, fr.y + 5, w, 18, COL_ACCENT_SOFT);
    }
    cv_text(cv, fr.x + 8, fr.y + 6, avail, s->find_edit[0] ? s->find_edit : "Find in page", s->find_edit[0] ? COL_INK : COL_MUTED);
    if (s->focus == BSHELL_FOCUS_FIND) {
        char tmp[BSHELL_MAX_FIND];
        int cut = s->find_cursor;
        if (cut > s->find_len) cut = s->find_len;
        memcpy(tmp, s->find_edit, (size_t)cut);
        tmp[cut] = 0;
        int cx = fr.x + 8 + cv_tw(cv, tmp);
        if (cx > fr.x + fr.w - 36) cx = fr.x + fr.w - 36;
        cv->vline(cv->user, cx, fr.y + 6, 16, COL_ACCENT);
    }
    char count[32];
    if (tab->find_active && tab->find_text[0]) {
        if (tab->find_count > 0)
            snprintf(count, sizeof(count), "%d/%d", tab->find_current, tab->find_count);
        else
            snprintf(count, sizeof(count), "0/0");
    } else {
        count[0] = 0;
    }
    if (count[0]) cv_text(cv, fr.x + fr.w - 78, fr.y + 6, 46, count, COL_MUTED);
    cv_text(cv, fr.x + fr.w - 24, fr.y + 6, 18, "x", COL_MUTED);
}

static void draw_status_bar(bshell_t* s, bshell_canvas_t* cv) {
    int y = s->height - BSHELL_STATUS_H;
    cv_fill(cv, 0, y, s->width, BSHELL_STATUS_H, COL_TOOL);
    cv_hline(cv, 0, y, s->width, COL_BORDER);
    bshell_tab_t* tab = bshell_active_tab(s);
    char line[400];
    line[0] = 0;
    if (s->status_flash[0]) {
        snprintf(line, sizeof(line), "%s", s->status_flash);
    } else if (tab && tab->hover_url[0]) {
        snprintf(line, sizeof(line), "%.*s", (int)sizeof(line) - 1, tab->hover_url);
    } else if (tab && tab->loading) {
        snprintf(line, sizeof(line), "Loading... %d%%", tab->progress / 10);
    } else if (tab && tab->page == BPAGE_ERROR && tab->error_url[0]) {
        snprintf(line, sizeof(line), "Failed to load: %.*s", (int)sizeof(line) - 19, tab->error_url);
    } else if (tab && tab->url[0]) {
        snprintf(line, sizeof(line), "%.*s", (int)sizeof(line) - 1, tab->url);
    }
    int right_w = 0;
    char right[64];
    right[0] = 0;
    if (tab && tab->zoom_pct != BZOOM_DEFAULT) {
        snprintf(right, sizeof(right), "Zoom %d%%", tab->zoom_pct);
        right_w = cv_tw(cv, right) + 12;
    }
    cv_text(cv, 6, y + 2, s->width - 12 - right_w, line, COL_MUTED);
    if (right[0]) {
        int rw = cv_tw(cv, right);
        cv_text(cv, s->width - rw - 8, y + 2, rw + 2, right, COL_MUTED);
    }
}

static void draw_ctl_label(bshell_canvas_t* cv, const brect_t* r, const char* label, int active) {
    draw_button(cv, r, label, active);
}

/* ------------------------------------------------------------------------- */
/* Overlays                                                                  */
/* ------------------------------------------------------------------------- */
static void draw_suggestions(bshell_t* s, bshell_canvas_t* cv) {
    if (s->focus != BSHELL_FOCUS_ADDR || !s->suggestion_visible || s->suggestion_count <= 0) return;
    brect_t r;
    bsui_suggest_rect(s, &r);
    cv_fill(cv, r.x, r.y, r.w, r.h, COL_WHITE);
    cv_rect(cv, r.x, r.y, r.w, r.h, COL_BORDER);
    for (int i = 0; i < s->suggestion_count; ++i) {
        int y = r.y + 2 + i * 24;
        if (i == s->suggestion_sel) cv_fill(cv, r.x + 1, y, r.w - 2, 24, COL_HOVER);
        const burl_suggestion_t* sg = &s->suggestions[i];
        int tmax = r.w * 45 / 100;
        if (tmax < 80) tmax = 80;
        const char* title = sg->title[0] ? sg->title : sg->url;
        cv_text(cv, r.x + 8, y + 4, tmax - 12, title, COL_INK);
        cv_text(cv, r.x + 8 + tmax, y + 4, r.w - tmax - 16, sg->url,
                sg->kind == BURL_KIND_BOOKMARK ? COL_ACCENT : COL_MUTED);
    }
}

static void draw_main_menu(bshell_t* s, bshell_canvas_t* cv) {
    if (s->overlay != BSHELL_OVERLAY_MAIN) return;
    bsui_action_t acts[20];
    int n = bsui_main_menu_actions(s, acts, 20);
    brect_t r;
    bsui_main_menu_rect(s, &r, n);
    cv_fill(cv, r.x, r.y, r.w, r.h, COL_WHITE);
    cv_rect(cv, r.x, r.y, r.w, r.h, COL_BORDER);
    for (int i = 0; i < n; ++i) {
        int y = r.y + 4 + i * 22;
        if (y + 22 > r.y + r.h) break;
        cv_text(cv, r.x + 10, y + 3, r.w - 20, acts[i].label, acts[i].enabled ? COL_INK : 0xB8C0CCu);
    }
}

static void draw_bookmarks_panel(bshell_t* s, bshell_canvas_t* cv) {
    if (s->overlay != BSHELL_OVERLAY_BOOKMARKS) return;
    brect_t r; int rows;
    bsui_bookmarks_panel_rect(s, &r, &rows);
    cv_fill(cv, r.x, r.y, r.w, r.h, COL_WHITE);
    cv_rect(cv, r.x, r.y, r.w, r.h, COL_BORDER);
    cv_text(cv, r.x + 8, r.y + 5, r.w - 16, "Bookmarks", COL_INK);
    if (s->bookmarks.count == 0) {
        cv_text(cv, r.x + 12, r.y + BS_PANEL_HEAD_H + 2, r.w - 24,
                "Empty - press Ctrl+D on a page to add one.", COL_MUTED);
        return;
    }
    for (int i = 0; i < rows && i < s->bookmarks.count; ++i) {
        int y = r.y + BS_PANEL_HEAD_H + i * BS_PANEL_ROW_H;
        const bshell_entry_t* e = &s->bookmarks.items[i];
        const char* title = e->title[0] ? e->title : e->url;
        cv_text(cv, r.x + 8, y + 2, r.w - 16, title, COL_LINK);
    }
}

static void draw_history_panel(bshell_t* s, bshell_canvas_t* cv) {
    if (s->overlay != BSHELL_OVERLAY_HISTORY) return;
    brect_t r; int rows;
    bsui_history_panel_rect(s, &r, &rows);
    cv_fill(cv, r.x, r.y, r.w, r.h, COL_WHITE);
    cv_rect(cv, r.x, r.y, r.w, r.h, COL_BORDER);
    cv_text(cv, r.x + 8, r.y + 5, r.w - 16, "History", COL_INK);
    if (s->history.count == 0) {
        cv_text(cv, r.x + 12, r.y + BS_PANEL_HEAD_H + 2, r.w - 24, "No history yet.", COL_MUTED);
        return;
    }
    for (int i = 0; i < rows && i < s->history.count; ++i) {
        int y = r.y + BS_PANEL_HEAD_H + i * BS_PANEL_ROW_H;
        const bshell_entry_t* e = &s->history.items[i];
        const char* title = e->title[0] ? e->title : e->url;
        cv_text(cv, r.x + 8, y + 2, r.w - 16, title, COL_LINK);
    }
}

static void draw_downloads_panel(bshell_t* s, bshell_canvas_t* cv) {
    if (s->overlay != BSHELL_OVERLAY_DOWNLOADS) return;
    brect_t r; int rows;
    bsui_downloads_panel_rect(s, &r, &rows);
    cv_fill(cv, r.x, r.y, r.w, r.h, COL_WHITE);
    cv_rect(cv, r.x, r.y, r.w, r.h, COL_BORDER);
    cv_text(cv, r.x + 8, r.y + 5, r.w - 16, "Downloads", COL_INK);
    if (s->download_count == 0) {
        cv_text(cv, r.x + 12, r.y + BS_PANEL_HEAD_H + 2, r.w - 24, "No downloads yet.", COL_MUTED);
        return;
    }
    for (int i = 0; i < rows && i < s->download_count; ++i) {
        int y = r.y + BS_PANEL_HEAD_H + i * BS_DL_PANEL_ROW_H;
        const bshell_download_t* d = &s->downloads[i];
        char line[220];
        if (d->state == BSHELL_DL_RUNNING) {
            int pct = d->total > 0 ? (int)(d->received * 100 / d->total) : 0;
            snprintf(line, sizeof(line), "%s  %d%%", d->filename, pct);
        } else if (d->state == BSHELL_DL_DONE) {
            snprintf(line, sizeof(line), "%s  done", d->filename);
        } else if (d->state == BSHELL_DL_FAILED) {
            snprintf(line, sizeof(line), "%s  failed", d->filename);
        } else {
            snprintf(line, sizeof(line), "%s  canceled", d->filename);
        }
        int maxw = r.w - 16 - (d->state == BSHELL_DL_RUNNING ? 60 : 0);
        cv_text(cv, r.x + 8, y + 3, maxw, line,
                d->state == BSHELL_DL_FAILED ? COL_ERROR :
                d->state == BSHELL_DL_DONE ? COL_OK : COL_INK);
        if (d->state == BSHELL_DL_RUNNING) {
            brect_t cb;
            cb.x = r.x + r.w - 68; cb.y = y + 2; cb.w = 60; cb.h = 18;
            draw_button(cv, &cb, "Cancel", 0);
        }
    }
}

static void draw_context_menu(bshell_t* s, bshell_canvas_t* cv) {
    if (s->overlay != BSHELL_OVERLAY_CONTEXT) return;
    bsui_action_t acts[16];
    int n = bsui_context_actions(s, acts, 16);
    brect_t r;
    bsui_context_rect(s, &r, n);
    cv_fill(cv, r.x, r.y, r.w, r.h, COL_WHITE);
    cv_rect(cv, r.x, r.y, r.w, r.h, COL_BORDER);
    for (int i = 0; i < n; ++i) {
        int y = r.y + 4 + i * 22;
        cv_text(cv, r.x + 10, y + 3, r.w - 20, acts[i].label, acts[i].enabled ? COL_INK : 0xB8C0CCu);
    }
}

static void draw_cert_popup(bshell_t* s, bshell_canvas_t* cv) {
    if (s->overlay != BSHELL_OVERLAY_CERT) return;
    bshell_tab_t* tab = bshell_active_tab(s);
    if (!tab) return;
    brect_t r;
    bsui_cert_popup_rect(s, &r);
    cv_fill(cv, r.x, r.y, r.w, r.h, COL_WHITE);
    cv_rect(cv, r.x, r.y, r.w, r.h, COL_BORDER);
    int x = r.x + 12, w = r.w - 24;
    cv_text(cv, x, r.y + 8, w, tab->secure == 1 ? "Connection is secure" : "Connection is not secure",
            tab->secure == 1 ? COL_OK : COL_ERROR);
    cv_text(cv, x, r.y + 28, w, tab->url, COL_MUTED);
    char line[200];
    snprintf(line, sizeof(line), "Subject: %s", tab->cert_subject[0] ? tab->cert_subject : "(not reported)");
    cv_text(cv, x, r.y + 48, w, line, COL_INK);
    snprintf(line, sizeof(line), "Issuer: %s", tab->cert_issuer[0] ? tab->cert_issuer : "(not reported)");
    cv_text(cv, x, r.y + 68, w, line, COL_INK);
    if (tab->cert_days >= 0)
        snprintf(line, sizeof(line), "Certificate valid: %s, expires in %d days",
                 tab->cert_valid ? "yes" : "no", tab->cert_days);
    else
        snprintf(line, sizeof(line), "Certificate valid: %s", tab->cert_valid ? "yes" : "unknown");
    cv_text(cv, x, r.y + 88, w, line, tab->cert_valid ? COL_INK : COL_WARN);
    cv_text(cv, x, r.y + r.h - 22, w, "Click anywhere to close", COL_MUTED);
}

/* ------------------------------------------------------------------------- */
/* Top-level render                                                          */
/* ------------------------------------------------------------------------- */
void bshell_render(bshell_t* s, bshell_canvas_t* cv) {
    if (!s || !cv) return;
    cv_fill(cv, 0, 0, s->width, s->height, COL_BG);
    bshell_tab_t* tab = bshell_active_tab(s);
    int cw = bshell_content_w(s), cy = bshell_content_y(s), ch = bshell_content_h(s);
    if (!tab) {
        cv_fill(cv, 0, cy, cw, ch, COL_PAGE);
        cv_text(cv, 24, cy + 24, cw - 48, "No open tabs. Press Ctrl+T to open a new tab.", COL_MUTED);
    } else if (tab->page == BPAGE_NONE) {
        draw_renderer_page(s, cv, tab);
    } else {
        draw_native_page(s, cv, tab);
        draw_native_scrollbar(s, cv, tab);
    }
    draw_tabs_bar(s, cv);
    draw_nav_bar(s, cv);
    draw_find_bar(s, cv);
    draw_status_bar(s, cv);
    draw_suggestions(s, cv);
    draw_main_menu(s, cv);
    draw_bookmarks_panel(s, cv);
    draw_history_panel(s, cv);
    draw_downloads_panel(s, cv);
    draw_context_menu(s, cv);
    draw_cert_popup(s, cv);
    (void)draw_ctl_label;
}
