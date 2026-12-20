#include <pxe/abi.h>
#include <pxe/sys.h>
#include <pxe/gui.h>
#include <pxe/gfx.h>
#include <pxe/str.h>

#define ABOUT_WIN_W      420
#define ABOUT_WIN_H      220
#define ABOUT_BTN_H      20
#define ABOUT_BTN_MARGIN 30

#define CREDITS_BTN_X    10
#define CREDITS_BTN_W    88
#define OK_BTN_W         50
#define BACK_BTN_W       50

#define CREDITS_TOP      30
#define CREDITS_ROW_H    16

typedef enum {
    CREDITS_SECTION = 0,
    CREDITS_NAME    = 1,
    CREDITS_DESC    = 2,
    CREDITS_BLANK   = 3
} credit_kind_t;

typedef struct {
    uint8_t kind;
    const char* text;
} credit_line_t;

/* Chinese credit lines (shown in the second-level Credits view). */
static const credit_line_t k_credits_zh[] = {
    { CREDITS_SECTION, "系统与工具链" },
    { CREDITS_NAME,    "Virtual_Desktop" },
    { CREDITS_DESC,    "Pixel Neko OS 内核、桌面环境、" },
    { CREDITS_DESC,    "SDK 与 PXE 工具链" },
    { CREDITS_BLANK,   "" },
    { CREDITS_SECTION, "内置游戏与早期网络" },
    { CREDITS_NAME,    "Tairitsu_tty" },
    { CREDITS_DESC,    "2048 / 飞行棋 aerochess / 五子棋 gomoku" },
    { CREDITS_DESC,    "扫雷 minesweeper / 黑白棋 othello /" },
    { CREDITS_DESC,    "纸牌接龙 solitaire 等内置游戏，" },
    { CREDITS_DESC,    "以及早期网络栈部分初始代码。" },
    { CREDITS_BLANK,   "" },
    { CREDITS_SECTION, "第三方开源组件" },
    { CREDITS_DESC,    "FreeType、picolibc、mimalloc、" },
    { CREDITS_DESC,    "libcpuid、Limine 等" },
    { CREDITS_DESC,    "完整许可文本见" },
    { CREDITS_DESC,    "docs/THIRD_PARTY_NOTICES.md" },
};

/* English credit lines. */
static const credit_line_t k_credits_en[] = {
    { CREDITS_SECTION, "System & Toolchain" },
    { CREDITS_NAME,    "Virtual_Desktop" },
    { CREDITS_DESC,    "Kernel, desktop, SDK & PXE toolchain" },
    { CREDITS_BLANK,   "" },
    { CREDITS_SECTION, "Built-in Games & Early Networking" },
    { CREDITS_NAME,    "Tairitsu_tty" },
    { CREDITS_DESC,    "Built-in games on the Pixel Neko OS toolchain:" },
    { CREDITS_DESC,    "2048, aerochess, gomoku, minesweeper," },
    { CREDITS_DESC,    "othello, solitaire and more;" },
    { CREDITS_DESC,    "plus early network stack initial code." },
    { CREDITS_BLANK,   "" },
    { CREDITS_SECTION, "Third-Party Open Source" },
    { CREDITS_DESC,    "FreeType, picolibc, mimalloc," },
    { CREDITS_DESC,    "libcpuid, Limine and more." },
    { CREDITS_DESC,    "Full license texts:" },
    { CREDITS_DESC,    "docs/THIRD_PARTY_NOTICES.md" },
};

typedef struct {
    int page;               /* 0 = About, 1 = Credits */
    int ok_pressed;
    int credits_pressed;
    int back_pressed;
    int credits_scroll;
} about_state_t;

typedef struct {
    int x, y, w, h;
    int visible;
    int total;
    int max_scroll;
} credits_scroll_geom_t;

static void credits_scroll_geom(const pxe_win_surface_t* surf, int total,
                                credits_scroll_geom_t* g) {
    int top = CREDITS_TOP;
    int bottom = surf->height - (ABOUT_BTN_MARGIN + 4);
    int ch = bottom - top;
    if (ch < CREDITS_ROW_H) ch = CREDITS_ROW_H;
    int visible = ch / CREDITS_ROW_H;
    if (visible < 1) visible = 1;

    g->x = surf->width - 16;
    g->y = top;
    g->w = 14;
    g->h = ch;
    g->visible = visible;
    g->total = total;
    g->max_scroll = (total > visible) ? (total - visible) : 0;
}

static void credits_clamp_scroll(const pxe_win_surface_t* surf,
                                 about_state_t* st, int total) {
    credits_scroll_geom_t g;
    credits_scroll_geom(surf, total, &g);
    if (st->credits_scroll < 0) st->credits_scroll = 0;
    if (st->credits_scroll > g.max_scroll) st->credits_scroll = g.max_scroll;
}

static void draw_line_clipped(const pxe_win_surface_t* surf, int x, int y,
                              const char* text, int max_px, uint32_t color) {
    if (!text || !text[0]) return;
    char buf[128];
    const char* use = text;
    if (max_px > 0 && pxe_text_width(text) > max_px) {
        utf8_clip_by_pixels(text, max_px, 0, buf, sizeof(buf));
        use = buf;
    }
    if (use[0]) pxe_draw_text(surf, x, y, use, color);
}

static void draw_emblem(const pxe_win_surface_t* surf) {
    /* Classic TBMK 4-square emblem */
    int lx = (surf->width - 41) / 2;
    int ly = 8;
    pxe_fill_rect(surf, lx - 7, ly + 3, 55, 15, PXE_COL_DARK_BLUE);
    pxe_draw_hline(surf, lx - 4, ly + 3, 49, PXE_COL_BLUE);

    for (int y = 0; y < 12; y++) {
        for (int x = 0; x < 12; x++) {
            uint32_t c = (y == 0 || x == 0) ? PXE_COL_RED : PXE_COL_DARK_RED;
            pxe_put_pixel(surf, lx + x, ly + y, c);
        }
    }
    for (int y = 0; y < 12; y++) {
        for (int x = 0; x < 12; x++) {
            uint32_t c = (y == 0 || x == 0) ? PXE_COL_GREEN : PXE_COL_DARK_GREEN;
            pxe_put_pixel(surf, lx + 10 + x, ly + y, c);
        }
    }
    for (int y = 0; y < 12; y++) {
        for (int x = 0; x < 12; x++) {
            uint32_t c = (y == 0 || x == 0) ? PXE_COL_CYAN : PXE_COL_DARK_CYAN;
            pxe_put_pixel(surf, lx + 19 + x, ly + 7 + y, c);
        }
    }
    for (int y = 0; y < 12; y++) {
        for (int x = 0; x < 12; x++) {
            uint32_t c = (y == 0 || x == 0) ? PXE_COL_MAGENTA : PXE_COL_DARK_MAGENTA;
            pxe_put_pixel(surf, lx + 29 + x, ly + 7 + y, c);
        }
    }

    pxe_draw_text(surf, lx + 2,  ly + 24, "T", PXE_COL_DARK_BLUE);
    pxe_draw_text(surf, lx + 10, ly + 24, "B", PXE_COL_DARK_GREEN);
    pxe_draw_text(surf, lx + 18, ly + 24, "M", PXE_COL_DARK_CYAN);
    pxe_draw_text(surf, lx + 26, ly + 24, "K", PXE_COL_DARK_MAGENTA);
}

static void render_about_page(const pxe_win_surface_t* surf,
                              const pxe_basic_sysinfo_t* info,
                              const about_state_t* st) {
    int zh = (info->ui_lang != PXE_LANG_EN);
    pxe_fill_rect(surf, 0, 0, surf->width, surf->height, pxe_ui_window_bg(surf));

    draw_emblem(surf);

    char line[96];
    snprintf(line, sizeof(line), zh ? "开发代号: %s" : "Codename %s",
             info->os_codename[0] ? info->os_codename : "Pixel Neko Next");
    draw_line_clipped(surf, 10, 44, line, surf->width - 20, PXE_COL_BLACK);

    snprintf(line, sizeof(line), zh ? "系统版本: %s" : "Version %s",
             info->os_build[0] ? info->os_build : "Unknown");
    draw_line_clipped(surf, 10, 64, line, surf->width - 20, PXE_COL_BLACK);

    pxe_draw_text(surf, 10, 84,
                  zh ? "作者：Virtual_Desktop" : "Author: Virtual_Desktop",
                  PXE_COL_BLACK);
    pxe_draw_text(surf, 10, 104,
                  zh ? "基于 MIT 许可证发布" : "Released under the MIT License",
                  PXE_COL_BLACK);

    pxe_draw_text(surf, 10, 124, zh ? "处理器:" : "CPU:", PXE_COL_BLACK);
    char cpu_disp[64];
    int cpu_x = zh ? 68 : 50;
    int max_chars = (surf->width - cpu_x - 8) / 8;
    if (max_chars < 1) max_chars = 1;
    if (max_chars > (int)sizeof(cpu_disp) - 1) max_chars = (int)sizeof(cpu_disp) - 1;
    strncpy(cpu_disp, info->cpu_model[0] ? info->cpu_model : "x86_64", (size_t)max_chars);
    cpu_disp[max_chars] = '\0';
    pxe_draw_text(surf, cpu_x, 124, cpu_disp, PXE_COL_BLACK);

    snprintf(line, sizeof(line),
             zh ? "物理内存: %u MB / 可用: %u MB" : "Total RAM: %u MB / Usable: %u MB",
             (unsigned)info->total_ram_mb, (unsigned)info->usable_ram_mb);
    draw_line_clipped(surf, 10, 144, line, surf->width - 20, PXE_COL_BLACK);

    int btn_y = surf->height - ABOUT_BTN_MARGIN;
    pxe_draw_button(surf, CREDITS_BTN_X, btn_y, CREDITS_BTN_W, ABOUT_BTN_H,
                    zh ? "鸣谢…" : "Credits...", st->credits_pressed, 1);
    pxe_draw_button(surf, surf->width - 10 - OK_BTN_W, btn_y, OK_BTN_W, ABOUT_BTN_H,
                    zh ? "确定" : "OK", st->ok_pressed, 1);
}

static void render_credits_page(const pxe_win_surface_t* surf,
                                const pxe_basic_sysinfo_t* info,
                                about_state_t* st) {
    int zh = (info->ui_lang != PXE_LANG_EN);
    const credit_line_t* rows = zh ? k_credits_zh : k_credits_en;
    int total = zh ? (int)(sizeof(k_credits_zh) / sizeof(k_credits_zh[0]))
                   : (int)(sizeof(k_credits_en) / sizeof(k_credits_en[0]));

    pxe_fill_rect(surf, 0, 0, surf->width, surf->height, pxe_ui_window_bg(surf));

    pxe_draw_text(surf, 10, 8,
                  zh ? "致谢与鸣谢" : "Credits & Acknowledgements",
                  PXE_COL_DARK_BLUE);
    pxe_draw_hline(surf, 10, 25, surf->width - 20, PXE_COL_DARK_GRAY);
    pxe_draw_hline(surf, 10, 26, surf->width - 20, PXE_COL_WHITE);

    credits_scroll_geom_t g;
    credits_scroll_geom(surf, total, &g);
    credits_clamp_scroll(surf, st, total);

    int show_sb = (g.max_scroll > 0);
    int content_right = show_sb ? (surf->width - 20) : (surf->width - 10);
    int first = st->credits_scroll;
    int last = first + g.visible;
    if (last > total) last = total;

    for (int i = first; i < last; i++) {
        const credit_line_t* row = &rows[i];
        if (row->kind == CREDITS_BLANK) continue;
        int y = CREDITS_TOP + (i - first) * CREDITS_ROW_H;
        int x = 10;
        uint32_t color = PXE_COL_DARK_GRAY;
        if (row->kind == CREDITS_SECTION) {
            color = PXE_COL_DARK_BLUE;
        } else if (row->kind == CREDITS_NAME) {
            x = 18;
            color = PXE_COL_BLACK;
        } else {
            x = 18;
            color = PXE_COL_DARK_GRAY;
        }
        draw_line_clipped(surf, x, y, row->text, content_right - x, color);
    }

    if (show_sb) {
        pxe_draw_scrollbar(surf, g.x, g.y, g.w, g.h,
                           st->credits_scroll, g.visible, g.total);
    }

    int btn_y = surf->height - ABOUT_BTN_MARGIN;
    pxe_draw_button(surf, surf->width - 10 - BACK_BTN_W, btn_y, BACK_BTN_W, ABOUT_BTN_H,
                    zh ? "返回" : "Back", st->back_pressed, 1);
}

static void render_about(const pxe_win_surface_t* surf,
                         const pxe_basic_sysinfo_t* info,
                         about_state_t* st) {
    if (st->page == 1) {
        render_credits_page(surf, info, st);
    } else {
        render_about_page(surf, info, st);
    }
}

static void handle_credits_scrollbar_click(const pxe_win_surface_t* surf,
                                           about_state_t* st,
                                           const pxe_basic_sysinfo_t* info,
                                           int mx, int my) {
    int zh = (info->ui_lang != PXE_LANG_EN);
    int total = zh ? (int)(sizeof(k_credits_zh) / sizeof(k_credits_zh[0]))
                   : (int)(sizeof(k_credits_en) / sizeof(k_credits_en[0]));
    credits_scroll_geom_t g;
    credits_scroll_geom(surf, total, &g);
    if (g.max_scroll <= 0) return;
    if (!pxe_point_in_rect(mx, my, g.x, g.y, g.w, g.h)) return;

    int btn_h = 14;
    if (my < g.y + btn_h) {
        st->credits_scroll--;
    } else if (my >= g.y + g.h - btn_h) {
        st->credits_scroll++;
    } else if (my < g.y + g.h / 2) {
        st->credits_scroll -= g.visible;
    } else {
        st->credits_scroll += g.visible;
    }
    credits_clamp_scroll(surf, st, total);
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.x = 80;
    desc.y = 52;
    desc.w = ABOUT_WIN_W;
    desc.h = ABOUT_WIN_H;
    desc.min_w = ABOUT_WIN_W;
    desc.min_h = ABOUT_WIN_H;
    desc.format = PXE_CANVAS_RGB32;
    desc.flags = PXE_WIN_DEFAULT;
    strcpy(desc.title, pxe_is_zh() ? "关于本机" : "About");

    pxe_win_surface_t surf;
    int win_id = pxe_win_create(&desc, &surf);
    if (win_id < 0) return 1;

    pxe_basic_sysinfo_t info;
    memset(&info, 0, sizeof(info));
    pxe_sys_get_basic_info(&info);
    int last_zh = (info.ui_lang != PXE_LANG_EN);
    pxe_win_set_title(win_id, last_zh ? "关于本机" : "About");

    about_state_t st;
    memset(&st, 0, sizeof(st));

    render_about(&surf, &info, &st);
    pxe_win_present(win_id);

    int running = 1;
    while (running) {
        pxe_event_t ev;
        int rc = pxe_win_wait_event(win_id, &ev);
        if (rc < 0) break;
        if (rc == 0) continue;

        int dirty = 0;
        int btn_y = surf.height - ABOUT_BTN_MARGIN;
        int ok_x = surf.width - 10 - OK_BTN_W;
        int back_x = surf.width - 10 - BACK_BTN_W;

        switch (ev.type) {
            case PXE_EV_CLOSE:
                running = 0;
                break;
            case PXE_EV_REDRAW:
            case PXE_EV_ACTIVATE: {
                pxe_sys_get_basic_info(&info);
                int now_zh = (info.ui_lang != PXE_LANG_EN);
                if (now_zh != last_zh) {
                    last_zh = now_zh;
                    pxe_win_set_title(win_id, now_zh ? "关于本机" : "About");
                }
                dirty = 1;
                break;
            }
            case PXE_EV_KEY_DOWN:
                if (st.page == 0) {
                    if (ev.key == PXE_KEY_ENTER || ev.key == ' ' || ev.key == PXE_KEY_ESC) {
                        running = 0;
                    }
                } else {
                    if (ev.key == PXE_KEY_ESC || ev.key == PXE_KEY_ENTER) {
                        st.page = 0;
                        st.back_pressed = 0;
                        dirty = 1;
                    }
                }
                break;
            case PXE_EV_MOUSE_DOWN:
                if (ev.buttons & PXE_BTN_LEFT) {
                    if (st.page == 0) {
                        if (pxe_point_in_rect(ev.x, ev.y, ok_x, btn_y, OK_BTN_W, ABOUT_BTN_H)) {
                            st.ok_pressed = 1;
                            dirty = 1;
                        } else if (pxe_point_in_rect(ev.x, ev.y, CREDITS_BTN_X, btn_y,
                                                     CREDITS_BTN_W, ABOUT_BTN_H)) {
                            st.credits_pressed = 1;
                            dirty = 1;
                        }
                    } else {
                        if (pxe_point_in_rect(ev.x, ev.y, back_x, btn_y,
                                              BACK_BTN_W, ABOUT_BTN_H)) {
                            st.back_pressed = 1;
                            dirty = 1;
                        } else {
                            int before = st.credits_scroll;
                            handle_credits_scrollbar_click(&surf, &st, &info, ev.x, ev.y);
                            if (st.credits_scroll != before) dirty = 1;
                        }
                    }
                }
                break;
            case PXE_EV_MOUSE_UP:
                if (st.page == 0) {
                    if (st.ok_pressed) {
                        int inside = pxe_point_in_rect(ev.x, ev.y, ok_x, btn_y,
                                                       OK_BTN_W, ABOUT_BTN_H);
                        st.ok_pressed = 0;
                        if (inside) {
                            running = 0;
                        } else {
                            dirty = 1;
                        }
                    } else if (st.credits_pressed) {
                        int inside = pxe_point_in_rect(ev.x, ev.y, CREDITS_BTN_X, btn_y,
                                                       CREDITS_BTN_W, ABOUT_BTN_H);
                        st.credits_pressed = 0;
                        if (inside) {
                            st.page = 1;
                            st.credits_scroll = 0;
                        }
                        dirty = 1;
                    }
                } else if (st.back_pressed) {
                    int inside = pxe_point_in_rect(ev.x, ev.y, back_x, btn_y,
                                                   BACK_BTN_W, ABOUT_BTN_H);
                    st.back_pressed = 0;
                    if (inside) {
                        st.page = 0;
                    }
                    dirty = 1;
                }
                break;
            case PXE_EV_MOUSE_WHEEL:
                if (st.page == 1 && ev.arg0 != 0) {
                    int zh = (info.ui_lang != PXE_LANG_EN);
                    int total = zh ? (int)(sizeof(k_credits_zh) / sizeof(k_credits_zh[0]))
                                   : (int)(sizeof(k_credits_en) / sizeof(k_credits_en[0]));
                    st.credits_scroll -= ev.arg0 * 3;
                    credits_clamp_scroll(&surf, &st, total);
                    dirty = 1;
                }
                break;
            default:
                break;
        }

        if (dirty && running) {
            render_about(&surf, &info, &st);
            pxe_win_present(win_id);
        }
    }

    pxe_win_destroy(win_id);
    return 0;
}
