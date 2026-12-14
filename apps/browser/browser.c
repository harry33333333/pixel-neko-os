/* Neko Browse, a Ring 3 static HTTP browser for Pixel Neko OS. */
#include <pxe/gfx.h>
#include <pxe/gui.h>
#include <pxe/str.h>
#include <pxe/sys.h>
#include "web.h"

#define NAV_HEIGHT 54
#define FOOT_HEIGHT 24
#define PAGE_INSET 24
#define LINE_HEIGHT 20
#define HISTORY 16
#define INK 0x20314au
#define MUTED 0x536985u
#define ACCENT 0x2057b9u
#define BACKDROP 0xeef3f9u
#define BORDER 0xc9d6e6u
#define WHITE 0xffffffu

static const char home[] =
    "<title>Neko Browse | Home</title>"
    "<h1>Neko Browse</h1><p>A lightweight web reader for Pixel Neko OS.</p><br>"
    "<p>Enter an HTTP address above. Ctrl+L selects the address.</p>"
    "<p>Links, back/forward, reload and scrolling work on static pages.</p><br>"
    "<p><a href='http://neverssl.com/'>Visit NeverSSL</a></p><br>"
    "<p>Preview: HTTP only. No HTTPS, JavaScript or CSS.</p>"
    "<p>Do not enter credentials or other sensitive information.</p>";

struct browser {
    pxe_win_surface_t surf;
    int wid, handle, phase, focus, select_all, cursor, scroll, dirty, closed, log_render;
    char address[WEB_URL_CAP], active[WEB_URL_CAP];
    char history[HISTORY][WEB_URL_CAP];
    int hist_pos, hist_count, redirects;
    char status[100];
    web_url_t url;
    web_page_t page;
    char wire[PXE_NET_REPLY_MAX];
    const char* body;
    size_t length, received;
    int html;
};

static struct browser b;

static void copy_address(char dst[WEB_URL_CAP], const char* text) {
    size_t n = strlen(text);
    if (n >= WEB_URL_CAP) n = WEB_URL_CAP - 1;
    memmove(dst, text, n);
    dst[n] = 0;
}

static int visible_lines(void) {
    int n = (b.surf.height - NAV_HEIGHT - FOOT_HEIGHT - 16) / LINE_HEIGHT;
    return n > 0 ? n : 1;
}

static void scroll_by(int delta) {
    int last = (int)b.page.lines - visible_lines();
    if (last < 0) last = 0;
    b.scroll += delta;
    if (b.scroll < 0) b.scroll = 0;
    if (b.scroll > last) b.scroll = last;
    b.dirty = 1;
}

static void layout(void) {
    int columns = (b.surf.width - 2 * PAGE_INSET - 10) / 8;
    web_layout(b.body, b.length, b.html, (unsigned)(columns > 4 ? columns : 4), &b.page);
    scroll_by(0);
}

static void set_page(const char* body, size_t length, int html, const char* status) {
    b.body = body;
    b.length = length;
    b.html = html;
    b.scroll = 0;
    snprintf(b.status, sizeof(b.status), "%s", status);
    layout();
}

static void message(const char* text) { set_page(text, strlen(text), 0, text); }

static void cancel(void) {
    if (b.handle > 0) pxe_net_close(b.handle);
    b.handle = 0;
    b.phase = 0;
}

static void failure(int rc) {
    char diagnostic[96];
    snprintf(diagnostic, sizeof(diagnostic), "[BROWSE] Network request failed: %d (%u bytes)",
             rc, (unsigned)b.received);
    pxe_debug_log(diagnostic);
    cancel();
    switch (rc) {
        case -11: message("Network is busy. Try again after DHCP or the current request finishes."); break;
        case -28: message("Response exceeds the 64 KiB preview limit."); break;
        case -110: message("The network request timed out."); break;
        default: message("Network request failed. Check the address and IPCONFIG."); break;
    }
}

static void open_connection(uint32_t ip) {
    char request[PXE_NET_REQUEST_MAX];
    char authority[264];
    if (b.url.port == 80) snprintf(authority, sizeof(authority), "%s", b.url.host);
    else snprintf(authority, sizeof(authority), "%s:%u", b.url.host, (unsigned)b.url.port);
    int n = snprintf(request, sizeof(request),
        "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: NekoBrowse/0.1\r\n"
        "Accept: text/html, text/plain\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",
        b.url.target, authority);
    if (n <= 0 || (size_t)n >= sizeof(request)) { message("The URL is too long."); return; }
    b.received = 0;
    b.handle = pxe_net_exchange_begin(ip, b.url.port, request, (size_t)n);
    if (b.handle < 0) { failure(b.handle); return; }
    b.phase = 2;
    message("Loading HTTP page...");
}

static void load(const char* address) {
    cancel();
    b.log_render = 0;
    copy_address(b.active, address);
    copy_address(b.address, address);
    b.cursor = (int)strlen(b.address);
    b.focus = b.select_all = 0;
    if (!b.active[0]) {
        set_page(home, sizeof(home) - 1, 1, "Ready | Static HTTP preview");
        return;
    }
    int rc = web_url_parse(b.active, &b.url);
    if (rc == WEB_UNSUPPORTED) { message("Only plain HTTP is supported. HTTPS is unavailable."); return; }
    if (rc != WEB_OK) { message("Invalid HTTP address."); return; }
    if (b.url.ip) { open_connection(b.url.ip); return; }
    b.handle = pxe_net_resolve_begin(b.url.host);
    if (b.handle < 0) { failure(b.handle); return; }
    b.phase = 1;
    message("Resolving host...");
}

static void visit(const char* address) {
    if (strcmp(address, b.history[b.hist_pos])) {
        if (b.hist_pos == HISTORY - 1) {
            memmove(b.history, b.history + 1, (HISTORY - 1) * sizeof(b.history[0]));
            --b.hist_pos;
        }
        copy_address(b.history[++b.hist_pos], address);
        b.hist_count = b.hist_pos + 1;
    }
    b.redirects = 0;
    load(b.history[b.hist_pos]);
}

static void go_history(int delta) {
    int pos = b.hist_pos + delta;
    if (pos < 0 || pos >= b.hist_count) return;
    b.hist_pos = pos;
    b.redirects = 0;
    load(b.history[pos]);
}

static void network_tick(void) {
    uint32_t result;
    int rc = pxe_net_poll(b.handle, &result);
    if (rc < 0) { failure(rc); return; }
    if (b.phase == 1) {
        if (rc == 1) { cancel(); open_connection(result); }
        return;
    }
    if (result > sizeof(b.wire)) { failure(-28); return; }
    if (!rc && result == b.received) return;
    for (; b.received < result;) {
        int n = pxe_net_read(b.handle, b.received, b.wire + b.received, result - b.received);
        if (n <= 0) { failure(n); return; }
        b.received += (size_t)n;
    }
    web_response_t response;
    rc = web_http_parse(b.wire, b.received, rc == 1, &response);
    if (rc == WEB_INCOMPLETE) return;
    cancel();
    if (rc == WEB_REDIRECT) {
        char dest[WEB_URL_CAP];
        if (++b.redirects > 5) message("Too many HTTP redirects.");
        else if (web_follow(&b.url, response.location, dest) != WEB_OK) message("Redirect requires HTTPS or an unsupported URL.");
        else load(dest);
    } else if (rc == WEB_UNSUPPORTED) {
        message("Only uncompressed HTML and plain text can be displayed.");
    } else if (rc != WEB_OK) {
        pxe_debug_log("[BROWSE] Invalid or incomplete HTTP response");
        message("The server returned an invalid or incomplete HTTP response.");
    } else {
        char status[80];
        snprintf(status, sizeof(status), "HTTP %d | %u bytes | Not secure", response.status, (unsigned)response.length);
        set_page(response.body, response.length, response.html, status);
        b.log_render = response.status == 200 && response.html && b.page.run_count != 0;
    }
}

static void button(int x, int w, const char* label, int enabled, int filled) {
    pxe_fill_rect(&b.surf, x, 13, w, 27, filled ? ACCENT : WHITE);
    if (!filled) pxe_draw_rect(&b.surf, x, 13, w, 27, BORDER);
    pxe_draw_text(&b.surf, x + (w - pxe_text_width(label)) / 2, 19, label, filled ? WHITE : enabled ? INK : MUTED);
}

static int addr_start(void) {
    int width = b.surf.width - 257;
    int n = width > 16 ? width / 8 : 1;
    int length = (int)strlen(b.address);
    int cursor = b.focus ? b.cursor : length;
    return cursor >= n ? cursor - n + 1 : 0;
}

static void draw(void) {
    const pxe_win_surface_t* s = &b.surf;
    if (!s->pixels) return;
    int right = s->width;
    pxe_fill_rect(s, 0, 0, right, s->height, WHITE);
    pxe_fill_rect(s, 0, 0, right, NAV_HEIGHT, BACKDROP);
    pxe_draw_hline(s, 0, NAV_HEIGHT - 1, right, BORDER);
    button(10, 31, "<", b.hist_pos > 0, 0);
    button(46, 31, ">", b.hist_pos + 1 < b.hist_count, 0);
    button(82, 62, b.handle ? "Stop" : "Reload", 1, 0);
    button(149, 47, "Home", 1, 0);
    pxe_fill_rect(s, 204, 11, right - 260, 30, WHITE);
    pxe_draw_rect(s, 204, 11, right - 260, 30, b.focus ? ACCENT : BORDER);
    button(right - 49, 39, "Go", 1, 1);
    int start = addr_start();
    char label[WEB_URL_CAP];
    utf8_clip_by_pixels(b.address[0] ? b.address + start : "Enter an HTTP address", right - 280, 0, label, sizeof(label));
    if (b.focus && b.select_all && b.address[0]) pxe_fill_rect(s, 212, 17, pxe_text_width(label), 18, BACKDROP);
    pxe_draw_text(s, 212, 18, label, b.address[0] ? INK : MUTED);
    if (b.focus && !b.select_all && b.cursor >= start)
        pxe_draw_vline(s, 212 + (b.cursor - start) * 8, 17, 18, ACCENT);

    char run_text[WEB_URL_CAP * 2];
    for (unsigned i = 0; i < b.page.run_count; ++i) {
        const web_run_t* run = &b.page.runs[i];
        int row = (int)run->line - b.scroll;
        if (row < 0) continue;
        if (row >= visible_lines()) break;
        if (run->length >= sizeof(run_text)) continue;
        memcpy(run_text, b.page.text + run->offset, run->length);
        run_text[run->length] = 0;
        int x = PAGE_INSET + run->column * 8;
        int y = NAV_HEIGHT + 10 + row * LINE_HEIGHT;
        uint32_t color = run->link ? ACCENT : run->style & WEB_STYLE_MONO ? MUTED : INK;
        if (run->style & WEB_STYLE_HEADING) {
            pxe_fill_rect(s, x - 11, y + 2, 3, 12, ACCENT);
            pxe_draw_text(s, x + 1, y, run_text, color);
        }
        pxe_draw_text(s, x, y, run_text, color);
        if (run->link) pxe_draw_hline(s, x, y + 16, pxe_text_width(run_text), ACCENT);
    }
    int footer = s->height - FOOT_HEIGHT;
    if ((int)b.page.lines > visible_lines()) {
        int track = footer - NAV_HEIGHT - 8;
        int thumb = track * visible_lines() / (int)b.page.lines;
        if (thumb < 8) thumb = 8;
        if (track > thumb) {
            int y = NAV_HEIGHT + 4 + (track - thumb) * b.scroll / ((int)b.page.lines - visible_lines());
            pxe_fill_rect(s, right - 8, y, 4, thumb, BORDER);
        }
    }
    pxe_fill_rect(s, 0, footer, right, FOOT_HEIGHT, BACKDROP);
    pxe_draw_hline(s, 0, footer, right, BORDER);
    utf8_clip_by_pixels(b.page.clipped ? "Preview truncated | Document layout limit reached" : b.status,
                       right - 28, 0, label, sizeof(label));
    pxe_draw_text(s, 12, footer + 4, label, MUTED);
    if (pxe_win_present(b.wid) >= 0 && b.log_render) {
        pxe_debug_log("[BROWSE] HTTP HTML rendered");
        b.log_render = 0;
    }
    b.dirty = 0;
}

static void click_page(int x, int y) {
    if (!b.body || (b.active[0] && web_url_parse(b.active, &b.url) != WEB_OK)) return;
    int row = (y - NAV_HEIGHT - 10) / LINE_HEIGHT;
    if (y < NAV_HEIGHT + 10 || row >= visible_lines()) return;
    for (unsigned i = 0; i < b.page.run_count; ++i) {
        const web_run_t* run = &b.page.runs[i];
        if (run->line != row + b.scroll || !run->link) continue;
        int left = PAGE_INSET + run->column * 8;
        if (x < left || run->length >= WEB_URL_CAP * 2) continue;
        char label[WEB_URL_CAP * 2];
        memcpy(label, b.page.text + run->offset, run->length);
        label[run->length] = 0;
        if (x >= left + pxe_text_width(label)) continue;
        char dest[WEB_URL_CAP];
        const char* ref = b.page.links[run->link - 1];
        if (!b.active[0] ? (web_url_parse(ref, &b.url) == WEB_OK ? (copy_address(dest, ref), 1) : 0)
                          : web_follow(&b.url, ref, dest) == WEB_OK) visit(dest);
        else { snprintf(b.status, sizeof(b.status), "This link needs HTTPS or an unsupported URL."); b.dirty = 1; }
        return;
    }
}

static void insert(char c) {
    if ((unsigned char)c <= 32 || (unsigned char)c >= 127) return;
    if (b.select_all) { b.address[0] = 0; b.cursor = b.select_all = 0; }
    size_t len = strlen(b.address);
    if (len + 1 >= sizeof(b.address)) return;
    memmove(b.address + b.cursor + 1, b.address + b.cursor, len + 1 - (size_t)b.cursor);
    b.address[b.cursor++] = c;
}

static void key(int key, unsigned mods) {
    if (mods & PXE_MOD_CTRL) {
        if (key == 'l' || key == 'L') { b.focus = b.select_all = 1; b.dirty = 1; return; }
        if (key == 'r' || key == 'R') { b.redirects = 0; load(b.active); return; }
        if (b.focus && (key == 'a' || key == 'A')) b.select_all = 1;
        if (b.focus && (key == 'v' || key == 'V')) {
            char clip[WEB_URL_CAP] = {0};
            int n = pxe_clipboard_get(clip, sizeof(clip));
            for (int i = 0; i < n && i < WEB_URL_CAP && clip[i]; ++i) insert(clip[i]);
        }
        b.dirty = 1;
        return;
    }
    if (key == PXE_KEY_ESC && !b.focus && !b.handle &&
        pxe_win_get_state(b.wid) == PXE_WIN_STATE_FULLSCREEN) {
        if (pxe_win_set_state(b.wid, PXE_WIN_STATE_NORMAL) == 0) {
            if (pxe_win_get_surface(b.wid, &b.surf) == 0) layout();
            b.dirty = 1;
        }
        return;
    }
    if (key == PXE_KEY_F11) {
        int cur = pxe_win_get_state(b.wid);
        int target = cur == PXE_WIN_STATE_FULLSCREEN
                         ? PXE_WIN_STATE_NORMAL : PXE_WIN_STATE_FULLSCREEN;
        if (pxe_win_set_state(b.wid, target) == 0) {
            if (pxe_win_get_surface(b.wid, &b.surf) == 0) layout();
            b.dirty = 1;
        }
        return;
    }
    if (key == PXE_KEY_ESC && b.handle) { cancel(); message("Stopped."); return; }
    if (key == PXE_KEY_F5) { b.redirects = 0; load(b.active); return; }
    if (!b.focus) {
        if (key == PXE_KEY_DOWN) scroll_by(1);
        else if (key == PXE_KEY_UP) scroll_by(-1);
        else if (key == PXE_KEY_PGDN) scroll_by(visible_lines());
        else if (key == PXE_KEY_PGUP) scroll_by(-visible_lines());
        else if (key == PXE_KEY_HOME) scroll_by(-b.scroll);
        else if (key == PXE_KEY_END) scroll_by((int)b.page.lines);
        return;
    }
    int len = (int)strlen(b.address);
    if (key == PXE_KEY_ENTER) visit(b.address);
    else if (key == PXE_KEY_ESC) { copy_address(b.address, b.active); b.cursor = (int)strlen(b.address); b.focus = b.select_all = 0; }
    else if (key == PXE_KEY_BACKSPACE || key == PXE_KEY_DELETE) {
        if (b.select_all) { b.address[0] = 0; b.cursor = b.select_all = 0; }
        else {
            if (key == PXE_KEY_BACKSPACE && b.cursor > 0) --b.cursor;
            else if (key == PXE_KEY_BACKSPACE) return;
            if (b.cursor < len) memmove(b.address + b.cursor, b.address + b.cursor + 1, (size_t)(len - b.cursor));
        }
    } else if (key == PXE_KEY_LEFT || key == PXE_KEY_RIGHT || key == PXE_KEY_HOME || key == PXE_KEY_END) {
        if (key == PXE_KEY_HOME || (b.select_all && key == PXE_KEY_LEFT)) b.cursor = 0;
        else if (key == PXE_KEY_END || b.select_all) b.cursor = len;
        else if (key == PXE_KEY_LEFT && b.cursor > 0) --b.cursor;
        else if (key == PXE_KEY_RIGHT && b.cursor < len) ++b.cursor;
        b.select_all = 0;
    } else if (key > 32 && key < 127) insert((char)key);
    b.dirty = 1;
}

static void event(const pxe_event_t* ev) {
    if (ev->type == PXE_EV_CLOSE) b.closed = 1;
    else if (ev->type == PXE_EV_REDRAW) b.dirty = 1;
    else if (ev->type == PXE_EV_ACTIVATE && ev->text[0]) visit(ev->text);
    else if (ev->type == PXE_EV_RESIZE) { if (pxe_win_get_surface(b.wid, &b.surf) == 0) layout(); }
    else if (ev->type == PXE_EV_STATE_CHANGE) {
        if (pxe_win_get_surface(b.wid, &b.surf) == 0) layout();
        b.dirty = 1;
    }
    else if (ev->type == PXE_EV_MOUSE_WHEEL) scroll_by(ev->arg0 > 0 ? -3 : 3);
    else if (ev->type == PXE_EV_KEY_DOWN) key(ev->key, ev->modifiers);
    else if (ev->type == PXE_EV_MOUSE_DOWN && (ev->buttons & PXE_BTN_LEFT)) {
        int x = ev->x, y = ev->y;
        if (y >= 10 && y < 42) {
            if (x >= 10 && x < 41) go_history(-1);
            else if (x >= 46 && x < 77) go_history(1);
            else if (x >= 82 && x < 144) {
                if (b.handle) { cancel(); message("Stopped."); }
                else { b.redirects = 0; load(b.active); }
            } else if (x >= 149 && x < 196) visit("");
            else if (x >= 204 && x < b.surf.width - 56) {
                b.cursor = addr_start() + (x <= 212 ? 0 : (x - 212) / 8);
                int len = (int)strlen(b.address);
                if (b.cursor > len) b.cursor = len;
                b.focus = 1; b.select_all = 0; b.dirty = 1;
            } else if (x >= b.surf.width - 49) visit(b.address);
        } else if (y >= NAV_HEIGHT && y < b.surf.height - FOOT_HEIGHT) {
            b.focus = b.select_all = 0;
            click_page(x, y);
            b.dirty = 1;
        }
    }
}

int main(int argc, char** argv) {
    pxe_win_desc_t desc = { .x = -1, .y = -1, .w = 680, .h = 430, .min_w = 460, .min_h = 220,
        .format = PXE_CANVAS_RGB32,
        .flags = PXE_WIN_RESIZABLE | PXE_WIN_ALLOW_FULLSCREEN, .title = "Neko Browse" };
    b.wid = pxe_win_create(&desc, &b.surf);
    if (b.wid < 0) return 1;
    b.hist_count = 1;
    visit(argc > 1 ? argv[1] : "");
    while (!b.closed) {
        pxe_event_t ev;
        int rc;
        while ((rc = pxe_win_poll_event(b.wid, &ev)) > 0 && !b.closed) event(&ev);
        if (b.closed || rc < 0) break;
        if (b.handle) network_tick();
        if (b.dirty) draw();
        if (b.handle) pxe_sleep_ms(10);
        else if (pxe_win_wait_event(b.wid, &ev) > 0) event(&ev);
        else break;
    }
    cancel();
    pxe_win_destroy(b.wid);
    return 0;
}
