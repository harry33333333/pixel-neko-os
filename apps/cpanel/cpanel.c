#include "cpanel_internal.h"

/* ================================================================== */
/* Shared line edit helper                                            */
/* ================================================================== */
void cpanel_edit_init(cpanel_edit_t* e, const char* text, int cap) {
    memset(e, 0, sizeof(*e));
    if (cap > CPANEL_EDIT_MAX - 1) cap = CPANEL_EDIT_MAX - 1;
    if (cap < 1) cap = 1;
    e->cap = cap;
    if (text) {
        int n = (int)strlen(text);
        if (n > cap) n = cap;
        memcpy(e->text, text, (size_t)n);
        e->text[n] = '\0';
        e->len = n;
    }
    e->cursor = e->len;
}

void cpanel_edit_set(cpanel_edit_t* e, const char* text) {
    if (!e) return;
    int cap = e->cap;
    int focused = e->focused;
    if (cap < 1) cap = CPANEL_EDIT_MAX - 1;
    if (cap > CPANEL_EDIT_MAX - 1) cap = CPANEL_EDIT_MAX - 1;
    int n = text ? (int)strlen(text) : 0;
    if (n > cap) n = cap;
    if (n > 0 && text) memcpy(e->text, text, (size_t)n);
    e->text[n] = '\0';
    e->len = n;
    e->cursor = n;
    e->cap = cap;
    e->focused = focused;
}

void cpanel_edit_clear(cpanel_edit_t* e) {
    if (!e) return;
    e->text[0] = '\0';
    e->len = 0;
    e->cursor = 0;
}

static int edit_insert(cpanel_edit_t* e, const char* data, int n) {
    if (!e || !data || n <= 0) return 0;
    if (e->len + n > e->cap) return 0;
    int cur = e->cursor;
    if (cur < 0) cur = 0;
    if (cur > e->len) cur = e->len;
    memmove(e->text + cur + n, e->text + cur, (size_t)(e->len - cur + 1));
    memcpy(e->text + cur, data, (size_t)n);
    e->len += n;
    e->cursor = cur + n;
    return 1;
}

int cpanel_edit_key(cpanel_edit_t* e, const pxe_event_t* ev) {
    if (!e || !ev || ev->type != PXE_EV_KEY_DOWN) return 0;
    int key = ev->key;
    if (key == PXE_KEY_BACKSPACE) {
        if (e->cursor <= 0) return 0;
        int d = utf8_prev_char_bytes(e->text, e->cursor);
        if (d <= 0) d = 1;
        memmove(e->text + e->cursor - d, e->text + e->cursor,
                (size_t)(e->len - e->cursor + 1));
        e->cursor -= d;
        e->len -= d;
        return 1;
    }
    if (key == PXE_KEY_DELETE) {
        if (e->cursor >= e->len) return 0;
        int d = utf8_next_char_bytes(e->text, e->cursor, e->len);
        if (d <= 0) d = 1;
        memmove(e->text + e->cursor, e->text + e->cursor + d,
                (size_t)(e->len - e->cursor - d + 1));
        e->len -= d;
        return 1;
    }
    if (key == PXE_KEY_LEFT) {
        if (e->cursor <= 0) return 0;
        int d = utf8_prev_char_bytes(e->text, e->cursor);
        if (d <= 0) d = 1;
        e->cursor -= d;
        return 1;
    }
    if (key == PXE_KEY_RIGHT) {
        if (e->cursor >= e->len) return 0;
        int d = utf8_next_char_bytes(e->text, e->cursor, e->len);
        if (d <= 0) d = 1;
        e->cursor += d;
        return 1;
    }
    if (key == PXE_KEY_HOME) {
        if (e->cursor == 0) return 0;
        e->cursor = 0;
        return 1;
    }
    if (key == PXE_KEY_END) {
        if (e->cursor == e->len) return 0;
        e->cursor = e->len;
        return 1;
    }
    if (key == PXE_KEY_UTF8) {
        if (!ev->text[0]) return 0;
        int tl = 0;
        while (tl < 255 && ev->text[tl]) tl++;
        return edit_insert(e, ev->text, tl);
    }
    if (key >= 32 && key <= 126) {
        char ch = (char)key;
        return edit_insert(e, &ch, 1);
    }
    return 0;
}

/* ================================================================== */
/* Shared string / formatting helpers                                 */
/* ================================================================== */
void cpanel_strlcpy(char* dst, size_t dst_cap, const char* src, size_t src_cap) {
    if (!dst || dst_cap == 0) return;
    size_t n = 0;
    if (src) {
        while (n + 1 < dst_cap && n < src_cap && src[n]) {
            dst[n] = src[n];
            n++;
        }
    }
    dst[n] = '\0';
}

int cpanel_parse_ipv4(const char* s, uint32_t* out) {
    if (!s || !out) return -1;
    uint32_t ip = 0;
    int part = 0;
    int digits = 0;
    int parts = 0;
    for (;;) {
        char ch = *s++;
        if (ch >= '0' && ch <= '9') {
            part = part * 10 + (ch - '0');
            if (part > 255) return -1;
            digits = 1;
        } else if (ch == '.' || ch == '\0') {
            if (!digits || parts >= 4) return -1;
            ip = (ip << 8) | (uint32_t)part;
            parts++;
            part = 0;
            digits = 0;
            if (ch == '\0') break;
        } else {
            return -1;
        }
    }
    if (parts != 4) return -1;
    *out = ip;
    return 0;
}

void cpanel_format_ipv4(uint32_t ip, char* out, size_t cap) {
    if (!out || cap == 0) return;
    snprintf(out, cap, "%u.%u.%u.%u",
             (unsigned)((ip >> 24) & 0xFFu),
             (unsigned)((ip >> 16) & 0xFFu),
             (unsigned)((ip >> 8) & 0xFFu),
             (unsigned)(ip & 0xFFu));
}

void cpanel_format_bytes(uint64_t bytes, char* out, size_t cap) {
    if (!out || cap == 0) return;
    if (bytes < 1024ULL) {
        snprintf(out, cap, "%u B", (unsigned)bytes);
        return;
    }
    static const char* k_units[4] = { "KB", "MB", "GB", "TB" };
    uint64_t unit = 1024ULL;
    int idx = 0;
    while (idx < 3 && bytes >= unit * 1024ULL) {
        unit *= 1024ULL;
        idx++;
    }
    uint64_t whole = bytes / unit;
    uint64_t frac = ((bytes % unit) * 10ULL) / unit;
    if (whole >= 100ULL) {
        snprintf(out, cap, "%llu %s", (unsigned long long)whole, k_units[idx]);
    } else {
        snprintf(out, cap, "%llu.%llu %s",
                 (unsigned long long)whole, (unsigned long long)frac,
                 k_units[idx]);
    }
}

int cpanel_parse_port(const char* s, uint32_t* out) {
    if (!s || !out || !*s) return -1;
    uint32_t v = 0;
    int digits = 0;
    for (const char* p = s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        v = v * 10u + (uint32_t)(*p - '0');
        if (v > 65535u) return -1;
        digits++;
        if (digits > 5) return -1;
    }
    if (v == 0) return -1;
    *out = v;
    return 0;
}

int cpanel_text_has_cjk(const char* s) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if (*p >= 0x80u) return 1;
    }
    return 0;
}

int cpanel_text_y(int y, int h, const char* s, int small) {
    int th = small ? (cpanel_text_has_cjk(s) ? 12 : 7) : 16;
    return y + (h - th) / 2;
}

/* ================================================================== */
/* Shared drawing helpers                                             */
/* ================================================================== */
static void tab_rects(int zh, int x[4], int w[4]) {
    if (zh) {
        x[0] = 8;   w[0] = 104;
        x[1] = 118; w[1] = 104;
        x[2] = 228; w[2] = 62;
        x[3] = 296; w[3] = 76;
    } else {
        x[0] = 8;   w[0] = 146;
        x[1] = 160; w[1] = 140;
        x[2] = 306; w[2] = 62;
        x[3] = 374; w[3] = 98;
    }
}

void cpanel_draw_tab_bar(const pxe_win_surface_t* surf, int zh, int active_tab) {
    pxe_fill_rect(surf, 0, 0, surf->width, CPANEL_TAB_BAR_H, pxe_ui_panel_bg(surf));
    pxe_draw_hline(surf, 0, CPANEL_TAB_BAR_H - 1, surf->width, pxe_ui_border_col(surf));

    int tx[4], tw[4];
    tab_rects(zh, tx, tw);
    const char* labels[4];
    labels[0] = zh ? "显示与系统" : "Display & System";
    labels[1] = zh ? "网络与代理" : "Network & Proxy";
    labels[2] = "Wi-Fi";
    labels[3] = zh ? "个性化" : "Personalize";

    for (int i = 0; i < CPANEL_TAB_COUNT; i++) {
        pxe_draw_tab(surf, tx[i], 3, tw[i], CPANEL_TAB_BAR_H - 4,
                     labels[i], i == active_tab);
    }
}

int cpanel_tab_hit(int x, int y, int width, int zh) {
    (void)width;
    if (y < 0 || y >= CPANEL_TAB_BAR_H) return -1;
    int tx[4], tw[4];
    tab_rects(zh, tx, tw);
    for (int i = 0; i < CPANEL_TAB_COUNT; i++) {
        if (pxe_point_in_rect(x, y, tx[i], 0, tw[i], CPANEL_TAB_BAR_H)) {
            return i;
        }
    }
    return -1;
}

void cpanel_draw_toggle(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                        const char* label, int active) {
    if (w < 4 || h < 4) return;
    pxe_draw_choice_btn(surf, x, y, w, h, label, active, 1);
}

/* Measure a NUL-terminated prefix of a display string with the same metrics
 * pxe_draw_text_small() uses (TrueType ClearType when available, otherwise
 * the 6/12px pixel font).  Do not assume 6px per ASCII char: the Wi-Fi
 * password caret drifted away from the asterisks under the TTF font. */
static int cpanel_prefix_width_small(const char* s, int bytes) {
    if (!s || bytes <= 0) return 0;
    char tmp[CPANEL_EDIT_MAX * 2 + 1];
    if (bytes > (int)sizeof(tmp) - 1) bytes = (int)sizeof(tmp) - 1;
    memcpy(tmp, s, (size_t)bytes);
    tmp[bytes] = '\0';
    return pxe_text_width_small(tmp);
}

void cpanel_draw_field(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                       const cpanel_edit_t* e, int masked, int focused, int bad) {
    pxe_draw_bevel_box(surf, x, y, w, h, 1, PXE_COL_WHITE);
    if (focused || bad) {
        pxe_draw_rect(surf, x + 1, y + 1, w - 2, h - 2,
                      bad ? PXE_COL_DARK_RED : PXE_COL_DARK_BLUE);
    }
    if (!e) return;

    char disp[CPANEL_EDIT_MAX * 2 + 1];
    int di = 0;
    int cursor_chars = 0;
    const char* p = e->text;
    int off = 0;
    while (*p) {
        const char* prev = p;
        uint32_t cp = utf8_decode_next(&p);
        int adv = (int)(p - prev);
        if (masked) {
            if (di + 1 < (int)sizeof(disp)) disp[di++] = '*';
        } else {
            if (di + adv < (int)sizeof(disp)) {
                memcpy(disp + di, prev, (size_t)adv);
                di += adv;
            }
        }
        (void)cp;
        if (off < e->cursor) cursor_chars++;
        off += adv;
    }
    disp[di] = '\0';
    int cursor_off = masked ? cursor_chars
                            : (e->cursor < di ? e->cursor : di);
    int cursor_px = cpanel_prefix_width_small(disp, cursor_off);

    int text_x = x + 5;
    int text_w = w - 10;
    if (text_w < 6) text_w = 6;

    int skip_px = 0;
    int skip_i = 0;
    while (skip_i < di && cursor_px - skip_px > text_w - 4) {
        const char* q = disp + skip_i;
        (void)utf8_decode_next(&q);
        int next = (int)(q - disp);
        if (next <= skip_i) next = skip_i + 1;
        skip_i = next;
        skip_px = cpanel_prefix_width_small(disp, skip_i);
    }

    /* Build the visible slice with real font metrics so the clipped right
     * edge matches the caret calculations above. */
    char vis[CPANEL_EDIT_MAX * 2 + 1];
    int vi = 0;
    const char* q = disp + skip_i;
    while (*q) {
        const char* prev = q;
        (void)utf8_decode_next(&q);
        int adv = (int)(q - prev);
        if (vi + adv >= (int)sizeof(vis)) break;
        memcpy(vis + vi, prev, (size_t)adv);
        vi += adv;
        vis[vi] = '\0';
        if (cpanel_prefix_width_small(vis, vi) > text_w) {
            vi -= adv;
            vis[vi] = '\0';
            break;
        }
    }
    vis[vi] = '\0';
    int ty = cpanel_text_y(y, h, vis[0] ? vis : "A", 1);
    if (vis[0]) pxe_draw_text_small(surf, text_x, ty, vis, PXE_COL_BLACK);

    if (focused) {
        int cx = text_x + (cursor_px - skip_px);
        if (cx < text_x) cx = text_x;
        if (cx >= text_x + text_w) cx = text_x + text_w - 1;
        pxe_draw_vline(surf, cx, y + 4, h - 8, PXE_COL_BLACK);
    }
}

void cpanel_draw_selector(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                          const char* text, int enabled) {
    pxe_draw_bevel_box(surf, x, y, w, h, 1, PXE_COL_WHITE);
    uint32_t fg = enabled ? PXE_COL_BLACK : PXE_COL_DARK_GRAY;
    pxe_draw_text_small(surf, x + 5, cpanel_text_y(y, h, "<", 1), "<", fg);
    pxe_draw_text_small(surf, x + w - 11, cpanel_text_y(y, h, ">", 1), ">", fg);
    int avail = w - 32;
    if (avail < 6) avail = 6;
    const char* t = text ? text : "";
    int tw = pxe_text_width_small(t);
    int tx = x + 16;
    if (tw < avail) tx += (avail - tw) / 2;
    int ty = cpanel_text_y(y, h, t[0] ? t : "A", 1);
    cpanel_draw_text_clipped(surf, tx, ty, avail, t, fg, 1);
}

int cpanel_selector_hit(int mx, int my, int x, int y, int w, int h) {
    if (!pxe_point_in_rect(mx, my, x, y, w, h)) return -1;
    if (mx < x + 20) return 1;
    if (mx >= x + w - 20) return 2;
    return 0;
}

void cpanel_draw_text_clipped(const pxe_win_surface_t* surf, int x, int y, int max_w,
                              const char* text, uint32_t fg, int small) {
    if (!surf || !text || !*text || max_w <= 0) return;
    char buf[256];
    utf8_clip_by_pixels(text, max_w, small ? 1 : 0, buf, sizeof(buf));
    if (!buf[0]) return;
    if (small) pxe_draw_text_small(surf, x, y, buf, fg);
    else pxe_draw_text(surf, x, y, buf, fg);
}

int cpanel_draw_text_wrapped(const pxe_win_surface_t* surf, int x, int y, int max_w,
                             int max_lines, const char* text, uint32_t fg) {
    if (!surf || !text || !*text || max_w <= 0 || max_lines <= 0) return 0;
    int line = 0;
    const char* p = text;
    char buf[256];
    while (*p && line < max_lines) {
        while (*p == '\n' || *p == ' ') p++;
        if (!*p) break;
        const char* line_start = p;
        size_t oi = 0;
        int w = 0;
        while (*p && *p != '\n') {
            const char* prev = p;
            uint32_t cp = utf8_decode_next(&p);
            int cw = (cp < 0x80u) ? 6 : 12;
            int adv = (int)(p - prev);
            if (w + cw > max_w && p > line_start) {
                p = prev;
                break;
            }
            if (oi + (size_t)adv + 1 >= sizeof(buf)) {
                p = prev;
                break;
            }
            for (int k = 0; k < adv; k++) buf[oi++] = prev[k];
            w += cw;
        }
        buf[oi] = '\0';
        if (buf[0]) pxe_draw_text_small(surf, x, y + line * 13, buf, fg);
        line++;
        if (*p == '\n') p++;
        if (p == line_start) break;
    }
    return line;
}

/* ================================================================== */
/* Coordinator                                                        */
/* ================================================================== */
typedef struct {
    int win_id;
    pxe_win_surface_t surf;
    int zh;
    int active_tab;
    int running;

    uint8_t* fb;
    size_t fb_cap;
    pxe_win_surface_t fbs;

    cpanel_general_t gen;
    cpanel_net_t net;
    cpanel_wifi_t wifi;
    cpanel_theme_t theme;
} cpanel_app_t;

static void clamp_range(int* v, int lo, int hi) {
    if (hi < lo) hi = lo;
    if (*v < lo) *v = lo;
    if (*v > hi) *v = hi;
}

static void app_update_metrics(cpanel_app_t* app) {
    int body_h = app->surf.height - CPANEL_TAB_BAR_H;
    if (body_h < 0) body_h = 0;

    app->gen.view_h = body_h;
    app->gen.content_h = body_h > CPANEL_GENERAL_MIN_H ? body_h : CPANEL_GENERAL_MIN_H;
    clamp_range(&app->gen.scroll_y, 0, app->gen.content_h - body_h);

    app->net.view_h = body_h;
    app->net.content_h = body_h > CPANEL_NET_MIN_H ? body_h : CPANEL_NET_MIN_H;
    clamp_range(&app->net.scroll_y, 0, app->net.content_h - body_h);

    app->wifi.view_h = body_h;
    app->wifi.content_h = body_h > CPANEL_WIFI_MIN_H ? body_h : CPANEL_WIFI_MIN_H;
    clamp_range(&app->wifi.scroll_y, 0, app->wifi.content_h - body_h);

    app->theme.view_h = body_h;
    int theme_h = cpanel_theme_content_height(&app->theme);
    app->theme.content_h = theme_h > body_h ? theme_h : body_h;
    clamp_range(&app->theme.scroll_y, 0, app->theme.content_h - body_h);
}

static int app_ensure_fb(cpanel_app_t* app, int w, int h) {
    if (w <= 0 || h <= 0) return 0;
    size_t bpp = (app->surf.format == PXE_CANVAS_RGB32) ? 4u : 1u;
    size_t pitch = (size_t)w * bpp;
    size_t need = pitch * (size_t)h;
    if (need > app->fb_cap) {
        uint8_t* nb = (uint8_t*)realloc(app->fb, need);
        if (!nb) return 0;
        app->fb = nb;
        app->fb_cap = need;
    }
    app->fbs.pixels = app->fb;
    app->fbs.width = w;
    app->fbs.height = h;
    app->fbs.stride = w;
    app->fbs.pitch = (int)pitch;
    app->fbs.format = app->surf.format;
    return 1;
}

static void app_sync_zh(cpanel_app_t* app) {
    if (app->gen.zh != app->zh) {
        app->zh = app->gen.zh;
        pxe_win_set_title(app->win_id, app->zh ? "控制面板" : "Control Panel");
    }
    app->net.zh = app->zh;
    app->wifi.zh = app->zh;
    cpanel_theme_set_zh(&app->theme, app->zh);
}

static void app_render(cpanel_app_t* app) {
    int w = app->surf.width;
    int h = app->surf.height;
    if (w <= 0 || h <= 0) return;
    int body_y = CPANEL_TAB_BAR_H;
    int body_h = h - body_y;
    if (body_h < 0) body_h = 0;

    app_update_metrics(app);

    int content_h;
    int scroll;
    if (app->active_tab == CPANEL_TAB_NET) {
        content_h = app->net.content_h;
        scroll = app->net.scroll_y;
    } else if (app->active_tab == CPANEL_TAB_WIFI) {
        content_h = app->wifi.content_h;
        scroll = app->wifi.scroll_y;
    } else if (app->active_tab == CPANEL_TAB_THEME) {
        content_h = app->theme.content_h;
        scroll = app->theme.scroll_y;
    } else {
        content_h = app->gen.content_h;
        scroll = app->gen.scroll_y;
    }
    if (!app_ensure_fb(app, w, content_h)) return;

    pxe_fill_rect(&app->fbs, 0, 0, w, content_h, pxe_ui_window_bg(&app->fbs));

    size_t bpp = (app->fbs.format == PXE_CANVAS_RGB32) ? 4u : 1u;
    if (app->active_tab == CPANEL_TAB_GENERAL) {
        int ox = (w - CPANEL_GENERAL_PANEL_W) / 2;
        if (ox < 0) ox = 0;
        pxe_win_surface_t panel = app->fbs;
        panel.pixels = (uint8_t*)app->fbs.pixels + (size_t)ox * bpp;
        panel.width = CPANEL_GENERAL_PANEL_W;
        cpanel_general_render(&app->gen, &panel);
    } else if (app->active_tab == CPANEL_TAB_NET) {
        cpanel_net_render(&app->net, &app->fbs);
    } else if (app->active_tab == CPANEL_TAB_THEME) {
        cpanel_theme_render(&app->theme, &app->fbs);
    } else {
        cpanel_wifi_render(&app->wifi, &app->fbs);
    }

    /* Blit the visible body slice from the off-screen canvas. */
    size_t row_bytes = (size_t)w * bpp;
    for (int row = 0; row < body_h; row++) {
        int sy = row + scroll;
        if (sy < 0 || sy >= content_h) break;
        uint8_t* dst = (uint8_t*)app->surf.pixels +
                       (size_t)(body_y + row) * (size_t)app->surf.pitch;
        uint8_t* src = (uint8_t*)app->fbs.pixels +
                       (size_t)sy * (size_t)app->fbs.pitch;
        memcpy(dst, src, row_bytes);
    }

    if (content_h > body_h && body_h > 32 && w > 24) {
        pxe_draw_scrollbar(&app->surf, w - 16, body_y, 16, body_h,
                           scroll, body_h, content_h);
    }

    cpanel_draw_tab_bar(&app->surf, app->zh, app->active_tab);

    if (app->active_tab == CPANEL_TAB_WIFI && app->wifi.modal) {
        cpanel_wifi_render_modal(&app->wifi, &app->surf);
    }
    if (app->active_tab == CPANEL_TAB_THEME && app->theme.modal != CP_THEME_MODAL_NONE) {
        cpanel_theme_render_modal(&app->theme, &app->surf);
    }

    pxe_win_present(app->win_id);
}

static void app_select_tab(cpanel_app_t* app, int tab) {
    if (tab < 0 || tab >= CPANEL_TAB_COUNT) return;
    if (app->active_tab == tab) return;
    if (app->active_tab == CPANEL_TAB_THEME && tab != CPANEL_TAB_THEME) {
        /* Unsaved theme changes intercept tab switching (§5.6-5). */
        if (!cpanel_theme_request_tab(&app->theme, tab)) return;
    }
    app->active_tab = tab;
    if (tab == CPANEL_TAB_NET) {
        cpanel_net_on_show(&app->net);
    } else if (tab == CPANEL_TAB_WIFI) {
        cpanel_wifi_on_show(&app->wifi);
    } else if (tab == CPANEL_TAB_THEME) {
        cpanel_theme_on_show(&app->theme);
    }
    app_update_metrics(app);
}

int main(int argc, char** argv) {
    static cpanel_app_t app;
    memset(&app, 0, sizeof(app));
    app.active_tab = CPANEL_TAB_GENERAL;
    const char* arg_pth = NULL;
    if (argc > 1 && argv[1]) {
        size_t alen = strlen(argv[1]);
        if (strcasecmp(argv[1], "net") == 0) {
            app.active_tab = CPANEL_TAB_NET;
        } else if (strcasecmp(argv[1], "wifi") == 0) {
            app.active_tab = CPANEL_TAB_WIFI;
        } else if (strcasecmp(argv[1], "theme") == 0 ||
                   strcasecmp(argv[1], "personalize") == 0) {
            app.active_tab = CPANEL_TAB_THEME;
        } else if (alen > 4 && strcasecmp(argv[1] + alen - 4, ".pth") == 0) {
            app.active_tab = CPANEL_TAB_THEME;
            arg_pth = argv[1];
        }
    }

    cpanel_general_init(&app.gen);
    app.zh = app.gen.zh;
    app.net.zh = app.zh;
    app.wifi.zh = app.zh;

    cpanel_net_init(&app.net, app.zh);
    cpanel_wifi_init(&app.wifi, app.zh);
    cpanel_theme_init(&app.theme, app.zh);

    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.x = -1;
    desc.y = -1;
    desc.w = 480;
    desc.h = 504; /* room for the Window Resize Mode row (min_h stays 430) */
    desc.min_w = 480;
    desc.min_h = 430;
    desc.format = PXE_CANVAS_RGB32;
    desc.flags = PXE_WIN_CENTERED | PXE_WIN_NO_MAXIMIZE;
    strcpy(desc.title, app.zh ? "控制面板" : "Control Panel");

    app.win_id = pxe_win_create(&desc, &app.surf);
    if (app.win_id < 0) return 1;
    pxe_win_set_title(app.win_id, app.zh ? "控制面板" : "Control Panel");

    app_update_metrics(&app);
    if (app.active_tab == CPANEL_TAB_WIFI) cpanel_wifi_on_show(&app.wifi);
    if (arg_pth) cpanel_theme_apply_arg(&app.theme, arg_pth);
    app_render(&app);
    app.running = 1;

    while (app.running) {
        pxe_event_t ev;
        int rc;
        int dirty = 0;

        while ((rc = pxe_win_poll_event(app.win_id, &ev)) > 0) {
            if (ev.type == PXE_EV_CLOSE) {
                if (app.gen.revert_sec > 0 || app.gen.pending_reboot ||
                    app.gen.restart_confirm) {
                    cpanel_general_discard(&app.gen);
                }
                if (!cpanel_theme_request_close(&app.theme)) {
                    dirty = 1;
                    continue;
                }
                app.running = 0;
                break;
            } else if (ev.type == PXE_EV_REDRAW || ev.type == PXE_EV_ACTIVATE) {
                if (ev.type == PXE_EV_REDRAW) {
                    cpanel_general_redraw(&app.gen);
                    cpanel_theme_redraw(&app.theme);
                }
                app_sync_zh(&app);
                if (ev.type == PXE_EV_ACTIVATE) {
                    int old_tab = app.active_tab;
                    if (ev.text[0]) {
                        size_t tlen = strlen(ev.text);
                        if (strcasecmp(ev.text, "net") == 0) {
                            app_select_tab(&app, CPANEL_TAB_NET);
                        } else if (strcasecmp(ev.text, "wifi") == 0) {
                            app_select_tab(&app, CPANEL_TAB_WIFI);
                        } else if (strcasecmp(ev.text, "general") == 0 ||
                                   strcasecmp(ev.text, "display") == 0) {
                            app_select_tab(&app, CPANEL_TAB_GENERAL);
                        } else if (strcasecmp(ev.text, "theme") == 0 ||
                                   strcasecmp(ev.text, "personalize") == 0) {
                            app_select_tab(&app, CPANEL_TAB_THEME);
                        } else if (tlen > 4 &&
                                   strcasecmp(ev.text + tlen - 4, ".pth") == 0) {
                            if (app.active_tab != CPANEL_TAB_THEME) {
                                app_select_tab(&app, CPANEL_TAB_THEME);
                            }
                            cpanel_theme_apply_arg(&app.theme, ev.text);
                        }
                    }
                    if (app.active_tab == old_tab) {
                        if (app.active_tab == CPANEL_TAB_NET) {
                            cpanel_net_on_show(&app.net);
                        } else if (app.active_tab == CPANEL_TAB_WIFI) {
                            cpanel_wifi_on_show(&app.wifi);
                        } else if (app.active_tab == CPANEL_TAB_THEME) {
                            cpanel_theme_on_show(&app.theme);
                        }
                    }
                }
                dirty = 1;
            } else if (ev.type == PXE_EV_RESIZE || ev.type == PXE_EV_STATE_CHANGE) {
                if (pxe_win_get_surface(app.win_id, &app.surf) == 0) {
                    app_update_metrics(&app);
                    dirty = 1;
                }
            } else if (ev.type == PXE_EV_MOUSE_DOWN &&
                       (ev.buttons & PXE_BTN_LEFT) &&
                       ev.y < CPANEL_TAB_BAR_H) {
                if (app.active_tab == CPANEL_TAB_THEME &&
                    app.theme.modal != CP_THEME_MODAL_NONE) {
                    /* Modal dialogs swallow tab-bar clicks. */
                    dirty = 1;
                    continue;
                }
                int t = cpanel_tab_hit(ev.x, ev.y, app.surf.width, app.zh);
                if (t >= 0) app_select_tab(&app, t);
                dirty = 1;
            } else if (app.active_tab == CPANEL_TAB_GENERAL) {
                pxe_event_t lev = ev;
                int ox = (app.surf.width - CPANEL_GENERAL_PANEL_W) / 2;
                if (ox < 0) ox = 0;
                lev.x = ev.x - ox;
                lev.y = ev.y - CPANEL_TAB_BAR_H + app.gen.scroll_y;
                pxe_win_surface_t ps;
                memset(&ps, 0, sizeof(ps));
                ps.width = CPANEL_GENERAL_PANEL_W;
                ps.height = app.gen.content_h;
                ps.format = app.surf.format;
                if (cpanel_general_event(&app.gen, &lev, &ps, app.win_id)) {
                    dirty = 1;
                }
                if (app.gen.want_close) {
                    app.gen.want_close = 0;
                    app.running = 0;
                    break;
                }
                app_sync_zh(&app);
            } else if (app.active_tab == CPANEL_TAB_NET) {
                if (cpanel_net_event(&app.net, &ev, app.surf.width,
                                     app.net.content_h)) {
                    dirty = 1;
                }
            } else if (app.active_tab == CPANEL_TAB_WIFI) {
                if (cpanel_wifi_event(&app.wifi, &ev, app.surf.width,
                                      app.surf.height, app.wifi.content_h)) {
                    dirty = 1;
                }
            } else if (app.active_tab == CPANEL_TAB_THEME) {
                if (cpanel_theme_event(&app.theme, &ev, &app.fbs, &app.surf)) {
                    dirty = 1;
                }
                if (app.theme.want_close) {
                    app.theme.want_close = 0;
                    app.running = 0;
                    break;
                }
                if (app.theme.want_tab >= 0) {
                    int tab = app.theme.want_tab;
                    app.theme.want_tab = -1;
                    app_select_tab(&app, tab);
                    dirty = 1;
                }
            }
        }
        if (rc < 0) break;
        if (!app.running) break;

        if (cpanel_general_tick(&app.gen)) dirty = 1;
        if (app.gen.want_tab >= 0) {
            int tab = app.gen.want_tab;
            app.gen.want_tab = -1;
            app_select_tab(&app, tab);
            dirty = 1;
        }
        if (cpanel_wifi_tick(&app.wifi)) dirty = 1;
        if (cpanel_theme_tick(&app.theme)) dirty = 1;
        if (app.active_tab == CPANEL_TAB_NET && cpanel_net_tick(&app.net)) {
            dirty = 1;
        }
        app_sync_zh(&app);

        if (dirty) {
            app_render(&app);
        } else {
            pxe_sleep_ms(15);
        }
    }

    if (app.fb) free(app.fb);
    cpanel_theme_close(&app.theme);
    pxe_win_destroy(app.win_id);
    return 0;
}
