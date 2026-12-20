/*
 * Pixel Neko OS — Reusable Windows-style File Open / Save Dialog
 *
 * Pure integer Ring 0 & Ring 3 safe UI component built on pxe_win_create(),
 * pxe_get_drives(), pxe_listdir(), and theme-synchronized libpxe widgets.
 */
#include <pxe/file_dialog.h>
#include <pxe/gui.h>
#include <pxe/gfx.h>
#include <pxe/fs.h>
#include <pxe/sys.h>
#include <pxe/mem.h>
#include <pxe/str.h>

#define FDLG_W          504
#define FDLG_H          358
#define FDLG_MAX_ITEMS  256
#define FDLG_ROW_H      20
#define FDLG_SB_W       14
#define FDLG_SIDE_W     96
#define FDLG_PATH_MAX   256
/* The modal window is created from inside the parent's mouse-down handler, so
 * its buttons stay inert until the spawning click has been released or this
 * grace window (100 Hz ticks) elapsed. */
#define FDLG_INPUT_GRACE_TICKS   15u
/* Consecutive failed waits tolerated before giving up on a destroyed window. */
#define FDLG_WAIT_ERROR_LIMIT    100

#define FD_TR(st, zh_s, en_s) ((st)->zh ? (zh_s) : (en_s))

typedef struct {
    char     name[64];
    uint64_t size;
    uint8_t  is_dir;
} fdlg_item_t;

typedef struct {
    int  mode;
    int  zh;
    int  win_id;
    char cur_dir[FDLG_PATH_MAX];
    char filename[128];
    int  fname_len;
    int  fname_focus;
    char filter_label[64];
    char filter_exts[96];
    int  filter_active;

    pxe_drive_info_t drives[26];
    int drive_count;
    char sys_drive;

    fdlg_item_t* items;
    int item_count;
    int selected;
    int scroll;
    int last_click_idx;
    uint64_t last_click_tick;

    char notice[96];
    int  notice_err;

    int  done;
    int  confirmed;
    char result_path[FDLG_PATH_MAX];
} fdlg_state_t;

static char fd_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int fd_icmp(const char* a, const char* b) {
    while (*a && *b) {
        char ca = fd_upper(*a);
        char cb = fd_upper(*b);
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)fd_upper(*a) - (int)(unsigned char)fd_upper(*b);
}

static void fd_copy(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        while (src[i] && i + 1 < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void fd_clip_text(const pxe_win_surface_t* surf, int x, int y, int max_w,
                         const char* text, uint32_t fg, int small) {
    if (!text || !text[0] || max_w <= 0) return;
    char buf[160];
    utf8_clip_by_pixels(text, max_w, small, buf, sizeof(buf));
    if (small) pxe_draw_text_small(surf, x, y, buf, fg);
    else pxe_draw_text(surf, x, y, buf, fg);
}

static int fd_match_ext(const char* name, const char* exts) {
    if (!exts || !exts[0]) return 1;
    const char* dot = (const char*)0;
    for (const char* p = name; *p; p++) {
        if (*p == '.') dot = p + 1;
    }
    if (!dot || !*dot) return 0;

    const char* p = exts;
    while (*p) {
        while (*p == ';' || *p == ' ' || *p == '*' || *p == '.') p++;
        if (!*p) break;
        const char* start = p;
        while (*p && *p != ';') p++;
        size_t elen = (size_t)(p - start);
        while (elen > 0 && start[elen - 1] == ' ') elen--;
        if (elen == 1 && start[0] == '*') return 1;
        if (elen > 0) {
            const char* d = dot;
            size_t i = 0;
            while (i < elen && d[i] && fd_upper(start[i]) == fd_upper(d[i])) i++;
            if (i == elen && d[i] == '\0') return 1;
        }
    }
    return 0;
}

static void fd_join_path(char* out, size_t cap, const char* dir, const char* name) {
    if (!out || cap < 4) return;
    size_t dl = strlen(dir);
    if (dl > 0 && (dir[dl - 1] == '\\' || dir[dl - 1] == '/')) {
        snprintf(out, cap, "%s%s", dir, name);
    } else {
        snprintf(out, cap, "%s\\%s", dir, name);
    }
}

static int fd_drive_is_readonly(const fdlg_state_t* st, char letter) {
    letter = fd_upper(letter);
    for (int i = 0; i < st->drive_count; i++) {
        if (fd_upper(st->drives[i].letter) == letter) {
            return st->drives[i].is_readonly ? 1 : 0;
        }
    }
    return 0;
}

static void fd_load_dir(fdlg_state_t* st, const char* dir) {
    if (!dir || !dir[0]) return;
    char norm[FDLG_PATH_MAX];
    fd_copy(norm, sizeof(norm), dir);
    for (char* p = norm; *p; p++) {
        if (*p == '/') *p = '\\';
    }
    size_t len = strlen(norm);
    while (len > 3 && norm[len - 1] == '\\') {
        norm[--len] = '\0';
    }
    if (len == 2 && norm[1] == ':') {
        norm[2] = '\\';
        norm[3] = '\0';
    }

    pxe_dirent_t* raw = (pxe_dirent_t*)malloc(sizeof(pxe_dirent_t) * FDLG_MAX_ITEMS);
    if (!raw) return;
    int n = pxe_listdir(norm, raw, FDLG_MAX_ITEMS);
    if (n < 0) {
        free(raw);
        fd_copy(st->notice, sizeof(st->notice),
                FD_TR(st, "无法读取该目录。", "Cannot open directory."));
        st->notice_err = 1;
        return;
    }

    fd_copy(st->cur_dir, sizeof(st->cur_dir), norm);
    st->item_count = 0;
    st->selected = -1;
    st->scroll = 0;
    st->notice[0] = '\0';
    st->notice_err = 0;

    for (int i = 0; i < n && st->item_count < FDLG_MAX_ITEMS; i++) {
        if (strcmp(raw[i].name, ".") == 0 || strcmp(raw[i].name, "..") == 0) continue;
        if (!raw[i].is_dir && st->filter_active && st->filter_exts[0]) {
            if (!fd_match_ext(raw[i].name, st->filter_exts)) continue;
        }
        fdlg_item_t* it = &st->items[st->item_count++];
        fd_copy(it->name, sizeof(it->name), raw[i].name);
        it->size = raw[i].size;
        it->is_dir = raw[i].is_dir;
    }
    free(raw);

    /* Insertion sort: directories first, then case-insensitive name. */
    for (int i = 1; i < st->item_count; i++) {
        fdlg_item_t key = st->items[i];
        int j = i - 1;
        while (j >= 0) {
            int swap = 0;
            if (key.is_dir != st->items[j].is_dir) {
                swap = key.is_dir > st->items[j].is_dir;
            } else {
                swap = fd_icmp(key.name, st->items[j].name) < 0;
            }
            if (!swap) break;
            st->items[j + 1] = st->items[j];
            j--;
        }
        st->items[j + 1] = key;
    }
}

static void fd_go_up(fdlg_state_t* st) {
    size_t len = strlen(st->cur_dir);
    if (len <= 3) return; /* already at "X:\" */
    char parent[FDLG_PATH_MAX];
    fd_copy(parent, sizeof(parent), st->cur_dir);
    if (parent[len - 1] == '\\') parent[--len] = '\0';
    while (len > 3 && parent[len - 1] != '\\') len--;
    if (len <= 3) {
        parent[2] = '\\';
        parent[3] = '\0';
    } else {
        parent[len - 1] = '\0';
    }
    fd_load_dir(st, parent);
}

static void fd_confirm(fdlg_state_t* st) {
    char target[FDLG_PATH_MAX];
    if (st->filename[0] == '\0') {
        if (st->selected >= 0 && st->selected < st->item_count &&
            st->items[st->selected].is_dir) {
            fd_join_path(target, sizeof(target), st->cur_dir, st->items[st->selected].name);
            fd_load_dir(st, target);
            return;
        }
        fd_copy(st->notice, sizeof(st->notice),
                FD_TR(st, "请先选择或输入文件名。", "Please select or enter a filename."));
        st->notice_err = 1;
        return;
    }

    if (st->filename[1] == ':') {
        fd_copy(target, sizeof(target), st->filename);
    } else {
        fd_join_path(target, sizeof(target), st->cur_dir, st->filename);
    }

    pxe_dirent_t de;
    int exists = (pxe_stat(target, &de) == 0);
    if (exists && de.is_dir) {
        st->filename[0] = '\0';
        st->fname_len = 0;
        fd_load_dir(st, target);
        return;
    }

    if (st->mode == PXE_FDLG_OPEN) {
        if (!exists) {
            fd_copy(st->notice, sizeof(st->notice),
                    FD_TR(st, "找不到指定的文件。", "File not found."));
            st->notice_err = 1;
            pxe_beep();
            return;
        }
    } else {
        if (target[0] && target[1] == ':' && fd_drive_is_readonly(st, target[0])) {
            fd_copy(st->notice, sizeof(st->notice),
                    FD_TR(st, "目标磁盘为只读介质，无法保存。", "Target drive is read-only."));
            st->notice_err = 1;
            pxe_beep();
            return;
        }
    }

    fd_copy(st->result_path, sizeof(st->result_path), target);
    st->confirmed = 1;
    st->done = 1;
}

static void fd_fmt_size(uint64_t sz, char* out, size_t cap) {
    if (sz >= 1024ULL * 1024ULL) {
        snprintf(out, cap, "%llu.%llu MB",
                 (unsigned long long)(sz / (1024ULL * 1024ULL)),
                 (unsigned long long)(((sz % (1024ULL * 1024ULL)) * 10ULL) / (1024ULL * 1024ULL)));
    } else if (sz >= 1024ULL) {
        snprintf(out, cap, "%llu KB", (unsigned long long)(sz / 1024ULL));
    } else {
        snprintf(out, cap, "%llu B", (unsigned long long)sz);
    }
}

static void fd_draw_folder_icon(const pxe_win_surface_t* surf, int x, int y) {
    pxe_fill_rect(surf, x + 1, y + 2, 6, 3, 0x00E6B422u);
    pxe_fill_rect(surf, x + 1, y + 4, 13, 9, 0x00F4C842u);
    pxe_draw_rect(surf, x + 1, y + 4, 13, 9, 0x00B88918u);
}

static void fd_draw_file_icon(const pxe_win_surface_t* surf, int x, int y) {
    pxe_fill_rect(surf, x + 2, y + 2, 10, 12, 0x00FFFFFFu);
    pxe_draw_rect(surf, x + 2, y + 2, 10, 12, 0x00788296u);
    pxe_draw_hline(surf, x + 4, y + 6, 6, 0x009AA4B8u);
    pxe_draw_hline(surf, x + 4, y + 9, 5, 0x009AA4B8u);
}

static void fd_render(const fdlg_state_t* st, const pxe_win_surface_t* surf) {
    int W = surf->width;
    int H = surf->height;
    int modern = pxe_ui_is_modern(surf);

    pxe_fill_rect(surf, 0, 0, W, H, pxe_ui_window_bg(surf));

    /* Top bar: Up + current path + Refresh */
    pxe_draw_button(surf, 8, 8, 56, 22, FD_TR(st, "上级", "Up"), 0, strlen(st->cur_dir) > 3);
    pxe_draw_bevel_box(surf, 70, 8, W - 144, 22, 1, PXE_COL_WHITE);
    fd_clip_text(surf, 76, 13, W - 156, st->cur_dir, PXE_COL_BLACK, 1);
    pxe_draw_button(surf, W - 68, 8, 60, 22, FD_TR(st, "刷新", "Refresh"), 0, 1);

    int body_y = 36;
    int body_h = H - 114;
    if (body_h < 80) body_h = 80;

    /* Left sidebar: quick desktop + mounted drives */
    int sx = 8, sw = FDLG_SIDE_W;
    pxe_draw_bevel_box(surf, sx, body_y, sw, body_h, 1,
                       modern ? pxe_ui_panel_bg(surf) : (uint32_t)PXE_COL_WHITE);
    int dy = body_y + 6;
    /* Desktop shortcut */
    {
        char dpath[48];
        snprintf(dpath, sizeof(dpath), "%c:\\Desktop", st->sys_drive ? st->sys_drive : 'C');
        int is_desk = (fd_icmp(st->cur_dir, dpath) == 0);
        pxe_draw_choice_btn(surf, sx + 5, dy, sw - 10, 22, FD_TR(st, "桌面", "Desktop"), is_desk, 1);
        dy += 26;
    }
    pxe_draw_hline(surf, sx + 6, dy, sw - 12, pxe_ui_border_col(surf));
    dy += 5;

    char cur_drv = fd_upper(st->cur_dir[0]);
    for (int i = 0; i < st->drive_count; i++) {
        if (dy + 24 > body_y + body_h - 4) break;
        char letter = fd_upper(st->drives[i].letter);
        int active = (letter == cur_drv);
        const char* tag = "";
        if (st->drives[i].drv_type == 2 || st->drives[i].is_readonly) tag = FD_TR(st, "光驱", "CD");
        else if (st->drives[i].drv_type == 3) tag = FD_TR(st, "U盘", "USB");
        else if (st->drives[i].drv_type == 0) tag = FD_TR(st, "软驱", "FDD");
        else tag = FD_TR(st, "磁盘", "HDD");
        char lbl[24];
        snprintf(lbl, sizeof(lbl), "%c:\\ %s", letter, tag);
        pxe_draw_choice_btn(surf, sx + 5, dy, sw - 10, 22, lbl, active, 1);
        dy += 25;
    }

    /* Right file list */
    int lx = sx + sw + 8;
    int lw = W - lx - 8;
    pxe_draw_bevel_box(surf, lx, body_y, lw, body_h, 1, PXE_COL_WHITE);

    int hdr_h = 20;
    pxe_fill_rect(surf, lx + 1, body_y + 1, lw - 2, hdr_h, pxe_ui_panel_bg(surf));
    pxe_draw_hline(surf, lx + 1, body_y + hdr_h, lw - 2, pxe_ui_border_col(surf));
    pxe_draw_text_small(surf, lx + 24, body_y + 5, FD_TR(st, "名称", "Name"), PXE_COL_DARK_GRAY);
    pxe_draw_text_small(surf, lx + lw - FDLG_SB_W - 72, body_y + 5, FD_TR(st, "大小", "Size"), PXE_COL_DARK_GRAY);

    int list_y = body_y + hdr_h + 2;
    int list_h = body_h - hdr_h - 4;
    int list_w = lw - FDLG_SB_W - 4;
    int vis = list_h / FDLG_ROW_H;
    if (vis < 1) vis = 1;

    if (st->item_count == 0) {
        pxe_draw_text_small(surf, lx + 14, list_y + 10,
                            FD_TR(st, "(此文件夹为空或无匹配文件)", "(No matching files)"),
                            PXE_COL_DARK_GRAY);
    } else {
        uint32_t sel_bg = pxe_ui_accent_col(surf);
        for (int r = 0; r < vis; r++) {
            int idx = st->scroll + r;
            if (idx >= st->item_count) break;
            int ry = list_y + r * FDLG_ROW_H;
            int is_sel = (idx == st->selected);
            if (is_sel) {
                pxe_fill_rect(surf, lx + 2, ry, list_w, FDLG_ROW_H, sel_bg);
            }
            const fdlg_item_t* it = &st->items[idx];
            if (it->is_dir) fd_draw_folder_icon(surf, lx + 5, ry + 3);
            else fd_draw_file_icon(surf, lx + 5, ry + 3);

            uint32_t fg = is_sel ? (uint32_t)PXE_COL_WHITE : (uint32_t)PXE_COL_BLACK;
            fd_clip_text(surf, lx + 24, ry + 4, list_w - 96, it->name, fg, 1);

            char sbuf[24];
            if (it->is_dir) fd_copy(sbuf, sizeof(sbuf), FD_TR(st, "<文件夹>", "<DIR>"));
            else fd_fmt_size(it->size, sbuf, sizeof(sbuf));
            fd_clip_text(surf, lx + list_w - 68, ry + 4, 64, sbuf,
                         is_sel ? (uint32_t)PXE_COL_WHITE : (uint32_t)PXE_COL_DARK_GRAY, 1);
        }
    }

    pxe_draw_scrollbar(surf, lx + lw - FDLG_SB_W - 2, list_y, FDLG_SB_W, list_h,
                       st->scroll, vis, st->item_count);

    /* Bottom controls */
    int fy = body_y + body_h + 10;
    pxe_draw_text_small(surf, 10, fy + 5, FD_TR(st, "文件名:", "File:"), PXE_COL_BLACK);
    int fn_x = 64;
    int fn_w = st->filter_exts[0] ? (W - 210) : (W - 74);
    pxe_draw_bevel_box(surf, fn_x, fy, fn_w, 22, 1, PXE_COL_WHITE);
    if (st->fname_focus) {
        pxe_draw_rect(surf, fn_x + 1, fy + 1, fn_w - 2, 20, pxe_ui_accent_col(surf));
    }
    const char* vis_fn = st->filename;
    while (*vis_fn && pxe_text_width_small(vis_fn) > fn_w - 14) {
        (void)utf8_decode_next(&vis_fn);
    }
    pxe_draw_text_small(surf, fn_x + 5, fy + 5, vis_fn, PXE_COL_BLACK);
    if (st->fname_focus) {
        int cx = fn_x + 5 + pxe_text_width_small(vis_fn);
        if (cx < fn_x + fn_w - 4) {
            pxe_draw_vline(surf, cx, fy + 4, 14, PXE_COL_BLACK);
        }
    }

    if (st->filter_exts[0]) {
        const char* flbl = st->filter_active
                               ? (st->filter_label[0] ? st->filter_label : st->filter_exts)
                               : FD_TR(st, "所有文件 (*.*)", "All Files (*.*)");
        int fx = fn_x + fn_w + 8;
        int fw = W - (fn_x + fn_w + 16);
        char clip_flbl[128];
        utf8_clip_by_pixels(flbl, fw - 10, 1, clip_flbl, sizeof(clip_flbl));
        pxe_draw_choice_btn(surf, fx, fy, fw, 22, clip_flbl, 0, 1);
    }

    int by = fy + 30;
    if (st->notice[0]) {
        fd_clip_text(surf, 10, by + 5, W - 200, st->notice,
                     st->notice_err ? PXE_COL_DARK_RED : PXE_COL_DARK_BLUE, 1);
    }
    const char* ok_lbl = (st->mode == PXE_FDLG_SAVE)
                             ? FD_TR(st, "保存", "Save")
                             : FD_TR(st, "打开", "Open");
    pxe_draw_button(surf, W - 172, by, 78, 24, ok_lbl, 0, 1);
    pxe_draw_button(surf, W - 86,  by, 78, 24, FD_TR(st, "取消", "Cancel"), 0, 1);
}

static int fd_edit_key(fdlg_state_t* st, const pxe_event_t* ev) {
    if (ev->key == PXE_KEY_BACKSPACE) {
        if (st->fname_len <= 0) return 0;
        int d = utf8_prev_char_bytes(st->filename, st->fname_len);
        if (d <= 0) d = 1;
        st->fname_len -= d;
        st->filename[st->fname_len] = '\0';
        return 1;
    }
    if (ev->key == PXE_KEY_UTF8 && ev->text[0]) {
        int tl = (int)strlen(ev->text);
        if (st->fname_len + tl < (int)sizeof(st->filename) - 1) {
            memcpy(st->filename + st->fname_len, ev->text, (size_t)tl);
            st->fname_len += tl;
            st->filename[st->fname_len] = '\0';
            return 1;
        }
        return 0;
    }
    if (ev->key >= 32 && ev->key <= 126) {
        if (st->fname_len + 1 < (int)sizeof(st->filename) - 1) {
            st->filename[st->fname_len++] = (char)ev->key;
            st->filename[st->fname_len] = '\0';
            return 1;
        }
    }
    return 0;
}

int pxe_file_dialog_run(const pxe_file_dialog_opts_t* opts,
                        char* out_path, size_t out_cap) {
    if (!out_path || out_cap < 8) return -1;
    out_path[0] = '\0';

    fdlg_state_t* st = (fdlg_state_t*)calloc(1, sizeof(fdlg_state_t));
    if (!st) return -1;
    st->items = (fdlg_item_t*)calloc(FDLG_MAX_ITEMS, sizeof(fdlg_item_t));
    if (!st->items) {
        free(st);
        return -1;
    }

    st->mode = opts ? opts->mode : PXE_FDLG_OPEN;
    st->zh = opts ? opts->zh : pxe_is_zh();
    st->selected = -1;
    st->last_click_idx = -1;
    st->fname_focus = (st->mode == PXE_FDLG_SAVE) ? 1 : 0;

    if (opts && opts->filter_exts && opts->filter_exts[0]) {
        fd_copy(st->filter_exts, sizeof(st->filter_exts), opts->filter_exts);
        st->filter_active = 1;
        if (opts->filter_label && opts->filter_label[0]) {
            fd_copy(st->filter_label, sizeof(st->filter_label), opts->filter_label);
        }
    }

    /* Detect active system drive and all mounted drives */
    pxe_basic_sysinfo_t info;
    memset(&info, 0, sizeof(info));
    if (pxe_sys_get_basic_info(&info) == 0) {
        if (info.boot_mode == 2 && info.system_drive) st->sys_drive = info.system_drive;
        else if (info.cdrom_drive) st->sys_drive = info.cdrom_drive;
        else if (info.system_drive) st->sys_drive = info.system_drive;
    }
    st->drive_count = pxe_get_drives(st->drives, 26);
    if (st->drive_count < 0) st->drive_count = 0;
    if (!st->sys_drive && st->drive_count > 0) st->sys_drive = st->drives[0].letter;
    if (!st->sys_drive) st->sys_drive = 'C';

    /* Determine starting directory and default filename */
    char start_dir[FDLG_PATH_MAX];
    snprintf(start_dir, sizeof(start_dir), "%c:\\", st->sys_drive);
    if (opts && opts->default_name && opts->default_name[0]) {
        fd_copy(st->filename, sizeof(st->filename), opts->default_name);
        st->fname_len = (int)strlen(st->filename);
    }
    if (opts && opts->initial_path && opts->initial_path[0]) {
        char initp[FDLG_PATH_MAX];
        fd_copy(initp, sizeof(initp), opts->initial_path);
        for (char* p = initp; *p; p++) if (*p == '/') *p = '\\';
        pxe_dirent_t de;
        if (pxe_stat(initp, &de) == 0 && de.is_dir) {
            fd_copy(start_dir, sizeof(start_dir), initp);
        } else {
            char* last_sl = (char*)0;
            for (char* p = initp; *p; p++) if (*p == '\\') last_sl = p;
            if (last_sl) {
                if (*(last_sl + 1)) {
                    fd_copy(st->filename, sizeof(st->filename), last_sl + 1);
                    st->fname_len = (int)strlen(st->filename);
                }
                if (last_sl == initp + 2 && initp[1] == ':') {
                    initp[3] = '\0';
                } else {
                    *last_sl = '\0';
                }
                if (pxe_stat(initp, &de) == 0 && de.is_dir) {
                    fd_copy(start_dir, sizeof(start_dir), initp);
                }
            }
        }
    }

    fd_load_dir(st, start_dir);
    if (!st->cur_dir[0]) {
        /*
         * The requested starting directory could not be listed (stale
         * initial_path on a removed or read-only drive, ...).  Fall back to
         * the system drive root (then the first mounted drive) so the modal
         * window never opens with an empty, unusable path bar.
         */
        char root[8];
        snprintf(root, sizeof(root), "%c:\\", st->sys_drive ? st->sys_drive : 'C');
        fd_load_dir(st, root);
        if (!st->cur_dir[0] && st->drive_count > 0) {
            snprintf(root, sizeof(root), "%c:\\", fd_upper(st->drives[0].letter));
            fd_load_dir(st, root);
        }
    }

    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.x = 160;
    desc.y = 90;
    desc.w = FDLG_W;
    desc.h = FDLG_H;
    desc.min_w = FDLG_W;
    desc.min_h = FDLG_H;
    desc.format = PXE_CANVAS_RGB32;
    desc.flags = 0;
    if (opts && opts->title && opts->title[0]) {
        fd_copy(desc.title, sizeof(desc.title), opts->title);
    } else if (st->mode == PXE_FDLG_SAVE) {
        fd_copy(desc.title, sizeof(desc.title), FD_TR(st, "保存文件", "Save File"));
    } else {
        fd_copy(desc.title, sizeof(desc.title), FD_TR(st, "打开文件", "Open File"));
    }

    pxe_win_surface_t surf;
    st->win_id = pxe_win_create(&desc, &surf);
    if (st->win_id < 0) {
        free(st->items);
        free(st);
        return -1;
    }

    /*
     * Drop any event already queued on the fresh window (the WM pushes an
     * initial PXE_EV_REDRAW, and a replayed press from the click that opened
     * the dialog must never reach the modal handler).  The dialog repaints
     * unconditionally below, so the initial REDRAW carries no information.
     */
    for (int i = 0; i < 64; i++) {
        pxe_event_t stale;
        memset(&stale, 0, sizeof(stale));
        if (pxe_win_poll_event(st->win_id, &stale) <= 0) break;
    }

    uint64_t open_tick = pxe_get_ticks();
    int input_armed = 0;
    int wait_errors = 0;
    int dirty = 1;
    while (!st->done) {
        if (dirty) {
            fd_render(st, &surf);
            pxe_win_present(st->win_id);
            dirty = 0;
        }
        pxe_event_t ev;
        memset(&ev, 0, sizeof(ev));
        int wait_rc = pxe_win_wait_event(st->win_id, &ev);
        /*
         * pxe_win_wait_event() returns >0 when an event was fetched, <0 on a
         * wait/syscall error, and 0 only if a runtime ever reports "no event
         * yet".  The modal loop must therefore treat only the explicit
         * PXE_EV_CLOSE / ESC / button actions as "finished": the previous
         * `!= 0 break` closed the dialog on the very first event (the initial
         * REDRAW queued by the WM at creation), i.e. right after its first
         * present - the "opens for one frame and disappears" bug.
         */
        if (wait_rc < 0) {
            /*
             * A failed wait (WM busy or a transient error from the blocking
             * WIN_POLL_EV path) must not tear down the freshly created modal
             * window right away either; retry for a while and only give up
             * when the window is gone for good.
             */
            if (++wait_errors >= FDLG_WAIT_ERROR_LIMIT) break;
            pxe_sleep_ms(10);
            continue;
        }
        wait_errors = 0;
        if (wait_rc == 0) continue;      /* no event yet: keep the dialog open */
        if (ev.type == PXE_EV_NONE) continue;

        if (!input_armed) {
            uint64_t now = pxe_get_ticks();
            int released = (ev.type == PXE_EV_MOUSE_UP) ||
                           ((ev.type == PXE_EV_MOUSE_MOVE ||
                             ev.type == PXE_EV_MOUSE_DOWN) &&
                            (ev.buttons & PXE_BTN_LEFT) == 0);
            if (released || (now >= open_tick &&
                             (now - open_tick) >= FDLG_INPUT_GRACE_TICKS)) {
                input_armed = 1;
            }
        }

        int W = surf.width;
        int H = surf.height;
        int body_y = 36;
        int body_h = H - 114;
        if (body_h < 80) body_h = 80;
        int lx = 8 + FDLG_SIDE_W + 8;
        int lw = W - lx - 8;
        int list_y = body_y + 22;
        int list_h = body_h - 24;
        int list_w = lw - FDLG_SB_W - 4;
        int vis = list_h / FDLG_ROW_H;
        if (vis < 1) vis = 1;
        int fy = body_y + body_h + 10;
        int fn_x = 64;
        int fn_w = st->filter_exts[0] ? (W - 210) : (W - 74);
        int by = fy + 30;

        if (ev.type == PXE_EV_CLOSE) {
            st->done = 1;
            st->confirmed = 0;
        } else if (ev.type == PXE_EV_REDRAW || ev.type == PXE_EV_RESIZE ||
                   ev.type == PXE_EV_ACTIVATE || ev.type == PXE_EV_STATE_CHANGE) {
            pxe_win_get_surface(st->win_id, &surf);
            dirty = 1;
        } else if (ev.type == PXE_EV_MOUSE_WHEEL && ev.arg0 != 0) {
            int max_sc = st->item_count - vis;
            if (max_sc < 0) max_sc = 0;
            int ns = st->scroll - ev.arg0 * 3;
            if (ns < 0) ns = 0;
            if (ns > max_sc) ns = max_sc;
            if (ns != st->scroll) {
                st->scroll = ns;
                dirty = 1;
            }
        } else if (ev.type == PXE_EV_KEY_DOWN) {
            if (ev.key == PXE_KEY_ESC) {
                st->done = 1;
                st->confirmed = 0;
            } else if (ev.key == PXE_KEY_ENTER) {
                fd_confirm(st);
                dirty = 1;
            } else if (ev.key == PXE_KEY_UP && st->item_count > 0) {
                if (st->selected <= 0) st->selected = 0;
                else st->selected--;
                if (st->selected < st->scroll) st->scroll = st->selected;
                if (!st->items[st->selected].is_dir) {
                    fd_copy(st->filename, sizeof(st->filename), st->items[st->selected].name);
                    st->fname_len = (int)strlen(st->filename);
                }
                dirty = 1;
            } else if (ev.key == PXE_KEY_DOWN && st->item_count > 0) {
                if (st->selected < 0) st->selected = 0;
                else if (st->selected + 1 < st->item_count) st->selected++;
                if (st->selected >= st->scroll + vis) st->scroll = st->selected - vis + 1;
                if (!st->items[st->selected].is_dir) {
                    fd_copy(st->filename, sizeof(st->filename), st->items[st->selected].name);
                    st->fname_len = (int)strlen(st->filename);
                }
                dirty = 1;
            } else if (ev.key == PXE_KEY_BACKSPACE && !st->fname_focus) {
                fd_go_up(st);
                dirty = 1;
            } else if (st->fname_focus || ev.key >= 32 || ev.key == PXE_KEY_UTF8 || ev.key == PXE_KEY_BACKSPACE) {
                st->fname_focus = 1;
                if (fd_edit_key(st, &ev)) {
                    st->notice[0] = '\0';
                    dirty = 1;
                }
            }
        } else if (input_armed && ev.type == PXE_EV_MOUSE_DOWN &&
                   (ev.buttons & PXE_BTN_LEFT)) {
            int mx = ev.x, my = ev.y;
            if (pxe_point_in_rect(mx, my, 8, 8, 56, 22)) {
                fd_go_up(st);
                dirty = 1;
            } else if (pxe_point_in_rect(mx, my, W - 68, 8, 60, 22)) {
                st->drive_count = pxe_get_drives(st->drives, 26);
                if (st->drive_count < 0) st->drive_count = 0;
                fd_load_dir(st, st->cur_dir);
                dirty = 1;
            } else if (pxe_point_in_rect(mx, my, 8, body_y, FDLG_SIDE_W, body_h)) {
                st->fname_focus = 0;
                int dy = body_y + 6;
                if (pxe_point_in_rect(mx, my, 13, dy, FDLG_SIDE_W - 10, 22)) {
                    char dpath[48];
                    snprintf(dpath, sizeof(dpath), "%c:\\Desktop", st->sys_drive ? st->sys_drive : 'C');
                    fd_load_dir(st, dpath);
                    dirty = 1;
                } else {
                    dy += 31;
                    for (int i = 0; i < st->drive_count; i++) {
                        if (dy + 24 > body_y + body_h - 4) break;
                        if (pxe_point_in_rect(mx, my, 13, dy, FDLG_SIDE_W - 10, 22)) {
                            char root[8];
                            snprintf(root, sizeof(root), "%c:\\", fd_upper(st->drives[i].letter));
                            fd_load_dir(st, root);
                            dirty = 1;
                            break;
                        }
                        dy += 25;
                    }
                }
            } else if (pxe_point_in_rect(mx, my, lx + 2, list_y, list_w, list_h)) {
                st->fname_focus = 0;
                int row = (my - list_y) / FDLG_ROW_H;
                int idx = st->scroll + row;
                if (idx >= 0 && idx < st->item_count) {
                    uint64_t now = pxe_get_ticks();
                    int dbl = (idx == st->last_click_idx && now >= st->last_click_tick &&
                               (now - st->last_click_tick) < 45u);
                    st->selected = idx;
                    st->last_click_idx = idx;
                    st->last_click_tick = now;
                    st->notice[0] = '\0';
                    const fdlg_item_t* it = &st->items[idx];
                    if (it->is_dir) {
                        if (dbl) {
                            char nextp[FDLG_PATH_MAX];
                            fd_join_path(nextp, sizeof(nextp), st->cur_dir, it->name);
                            fd_load_dir(st, nextp);
                        }
                    } else {
                        fd_copy(st->filename, sizeof(st->filename), it->name);
                        st->fname_len = (int)strlen(st->filename);
                        if (dbl) {
                            fd_confirm(st);
                        }
                    }
                    dirty = 1;
                }
            } else if (pxe_point_in_rect(mx, my, lx + lw - FDLG_SB_W - 2, list_y, FDLG_SB_W, list_h)) {
                int max_sc = st->item_count - vis;
                if (max_sc > 0) {
                    if (my < list_y + 14) {
                        if (st->scroll > 0) st->scroll--;
                    } else if (my >= list_y + list_h - 14) {
                        if (st->scroll < max_sc) st->scroll++;
                    } else {
                        int track_h = list_h - 28;
                        if (track_h > 0) {
                            int pos = ((my - (list_y + 14)) * max_sc) / track_h;
                            if (pos < 0) pos = 0;
                            if (pos > max_sc) pos = max_sc;
                            st->scroll = pos;
                        }
                    }
                    dirty = 1;
                }
            } else if (pxe_point_in_rect(mx, my, fn_x, fy, fn_w, 22)) {
                st->fname_focus = 1;
                dirty = 1;
            } else if (st->filter_exts[0] &&
                       pxe_point_in_rect(mx, my, fn_x + fn_w + 8, fy, W - (fn_x + fn_w + 16), 22)) {
                st->filter_active = !st->filter_active;
                fd_load_dir(st, st->cur_dir);
                dirty = 1;
            } else if (pxe_point_in_rect(mx, my, W - 172, by, 78, 24)) {
                fd_confirm(st);
                dirty = 1;
            } else if (pxe_point_in_rect(mx, my, W - 86, by, 78, 24)) {
                st->done = 1;
                st->confirmed = 0;
            }
        }
    }

    int ok = st->confirmed;
    if (ok) fd_copy(out_path, out_cap, st->result_path);
    pxe_win_destroy(st->win_id);
    free(st->items);
    free(st);
    return ok ? 1 : 0;
}
