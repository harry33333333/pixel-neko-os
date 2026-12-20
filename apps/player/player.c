#include <pxe/abi.h>
#include <pxe/sys.h>
#include <pxe/gui.h>
#include <pxe/gfx.h>
#include <pxe/file_dialog.h>
#include <pxe/fs.h>
#include <pxe/audio.h>
#include <pxe/mem.h>
#include <pxe/str.h>

#define MAX_PLAYLIST 64

typedef struct {
    char name[128];
    char path[256];
} track_item_t;

typedef struct {
    pxe_audio_status_t st;
    char current_path[256];
    char display_title[128];
    int  marquee_pos;
    int  marquee_tick;
    int  blink_tick;

    int  drag_seek;
    int  drag_vol;
    int  seek_target_sec;
    int  pressed_btn; /* 0..6 or -1 */

    track_item_t playlist[MAX_PLAYLIST];
    int          track_count;
    int          track_sel;
    int          track_scroll;
    uint64_t     last_click_ticks;
    int          last_click_idx;

    int  open_modal;
    char open_input[256];
    int  open_len;

    uint8_t* back_pixels;
    uint8_t* bg_cache;
    int      back_w;
    int      back_h;
    int      back_pitch;
    size_t   back_cap;
    int      zh;
} player_t;

#define PL_TR(pl, z, e) ((pl)->zh ? (z) : (e))

static int has_audio_ext(const char* name) {
    const char* dot = strrchr(name, '.');
    if (!dot) return 0;
    return strcasecmp(dot, ".wav") == 0 ||
           strcasecmp(dot, ".mp3") == 0 ||
           strcasecmp(dot, ".flac") == 0 ||
           strcasecmp(dot, ".cda") == 0;
}

static void extract_dir(const char* path, char* out_dir, size_t cap) {
    strncpy(out_dir, path, cap - 1);
    out_dir[cap - 1] = '\0';
    size_t len = strlen(out_dir);
    while (len > 0 && out_dir[len - 1] != '\\' && out_dir[len - 1] != '/') {
        len--;
    }
    if (len == 0) {
        strncpy(out_dir, "C:\\", cap - 1);
        out_dir[cap - 1] = '\0';
        return;
    }
    if (len > 3 && (out_dir[len - 1] == '\\' || out_dir[len - 1] == '/')) {
        len--;
    }
    out_dir[len] = '\0';
}

static void scan_dir_tracks(player_t* pl, const char* dir_path) {
    pxe_dirent_t* ents = (pxe_dirent_t*)malloc(sizeof(pxe_dirent_t) * 128);
    if (!ents) return;
    int n = pxe_listdir(dir_path, ents, 128);
    if (n > 0) {
        size_t dlen = strlen(dir_path);
        const char* sep = (dlen > 0 && (dir_path[dlen - 1] == '\\' || dir_path[dlen - 1] == '/'))
                          ? "" : "\\";
        for (int i = 0; i < n && pl->track_count < MAX_PLAYLIST; i++) {
            if (ents[i].is_dir) continue;
            if (!has_audio_ext(ents[i].name)) continue;
            track_item_t* it = &pl->playlist[pl->track_count];
            strncpy(it->name, ents[i].name, sizeof(it->name) - 1);
            it->name[sizeof(it->name) - 1] = '\0';
            snprintf(it->path, sizeof(it->path), "%s%s%s", dir_path, sep, ents[i].name);
            if (pl->current_path[0] && strcasecmp(it->path, pl->current_path) == 0) {
                pl->track_sel = pl->track_count;
            }
            pl->track_count++;
        }
    }
    free(ents);
}

static void refresh_playlist_around(player_t* pl, const char* path_hint) {
    pl->track_count = 0;
    pl->track_sel = -1;
    pl->track_scroll = 0;

    if (path_hint && path_hint[0]) {
        char dir[256];
        extract_dir(path_hint, dir, sizeof(dir));
        scan_dir_tracks(pl, dir);
        return;
    }

    pxe_basic_sysinfo_t info;
    memset(&info, 0, sizeof(info));
    if (pxe_sys_get_basic_info(&info) == 0) {
        if (info.system_drive) {
            char root[8];
            snprintf(root, sizeof(root), "%c:\\", info.system_drive);
            scan_dir_tracks(pl, root);
        }
        if (info.cdrom_drive && info.cdrom_drive != info.system_drive) {
            char root[8];
            snprintf(root, sizeof(root), "%c:\\", info.cdrom_drive);
            scan_dir_tracks(pl, root);
        }
    }
    pxe_drive_info_t drvs[24];
    int dn = pxe_get_drives(drvs, 24);
    for (int i = 0; i < dn; i++) {
        if (drvs[i].present && drvs[i].mounted && drvs[i].drv_type == 2) {
            if (drvs[i].letter == info.system_drive ||
                drvs[i].letter == info.cdrom_drive) {
                continue;
            }
            char root[8];
            snprintf(root, sizeof(root), "%c:\\", drvs[i].letter);
            scan_dir_tracks(pl, root);
        }
    }
}

static void play_track(player_t* pl, const char* path) {
    if (!path || !path[0]) return;
    pxe_dirent_t dst;
    if (pxe_stat(path, &dst) == 0 && dst.is_dir) {
        pl->track_count = 0;
        pl->track_sel = -1;
        pl->track_scroll = 0;
        scan_dir_tracks(pl, path);
        return;
    }

    strncpy(pl->current_path, path, sizeof(pl->current_path) - 1);
    pl->current_path[sizeof(pl->current_path) - 1] = '\0';

    const char* bn = path;
    for (const char* p = path; *p; p++) {
        if (*p == '\\' || *p == '/') bn = p + 1;
    }
    strncpy(pl->display_title, bn, sizeof(pl->display_title) - 1);
    pl->display_title[sizeof(pl->display_title) - 1] = '\0';
    pl->marquee_pos = 0;

    pxe_audio_play_file(path);
    pxe_audio_get_status(&pl->st);
    if (pl->st.title[0]) {
        strncpy(pl->display_title, pl->st.title, sizeof(pl->display_title) - 1);
        pl->display_title[sizeof(pl->display_title) - 1] = '\0';
    }
    refresh_playlist_around(pl, path);
}

static void play_delta_track(player_t* pl, int delta) {
    if (pl->track_count <= 0) {
        pxe_audio_seek(0);
        return;
    }
    if (delta < 0 && pl->st.position_sec > 3) {
        pxe_audio_seek(0);
        return;
    }
    int next = pl->track_sel + delta;
    if (next < 0) next = pl->track_count - 1;
    if (next >= pl->track_count) next = 0;
    pl->track_sel = next;
    play_track(pl, pl->playlist[next].path);
}

static void launch_files_browser(void) {
    pxe_basic_sysinfo_t info;
    memset(&info, 0, sizeof(info));
    pxe_sys_get_basic_info(&info);
    char path[64];
    pxe_dirent_t st;
    if (info.system_drive) {
        snprintf(path, sizeof(path), "%c:\\APPS\\files.pxe", info.system_drive);
        if (pxe_stat(path, &st) == 0) {
            pxe_spawn(path, 0, NULL);
            return;
        }
    }
    if (info.cdrom_drive) {
        snprintf(path, sizeof(path), "%c:\\APPS\\files.pxe", info.cdrom_drive);
        if (pxe_stat(path, &st) == 0) {
            pxe_spawn(path, 0, NULL);
        }
    }
}

static const int k_btn_x[7] = { 10, 50, 96, 142, 188, 228, 278 };
static const int k_btn_w[7] = { 36, 42, 42,  42,  36,  46,  54 };
static const char* k_btn_lbl[7] = { "|<<", ">", "||", "[]", ">>|", "Open", "Mute" };

static int ensure_backbuffer(player_t* pl, const pxe_win_surface_t* surf) {
    if (!surf || !surf->pixels || surf->width <= 0 || surf->height <= 0 || surf->pitch <= 0) {
        return -1;
    }
    size_t need = (size_t)surf->height * (size_t)surf->pitch;
    if (pl->back_pixels && pl->bg_cache &&
        pl->back_w == surf->width && pl->back_h == surf->height &&
        pl->back_pitch == surf->pitch && pl->back_cap >= need) {
        return 0;
    }
    if (need > pl->back_cap) {
        uint8_t* np = (uint8_t*)malloc(need);
        uint8_t* nb = (uint8_t*)malloc(need);
        if (!np || !nb) {
            if (np) free(np);
            if (nb) free(nb);
            return -1;
        }
        if (pl->back_pixels) free(pl->back_pixels);
        if (pl->bg_cache) free(pl->bg_cache);
        pl->back_pixels = np;
        pl->bg_cache = nb;
        pl->back_cap = need;
    }
    pl->back_w = surf->width;
    pl->back_h = surf->height;
    pl->back_pitch = surf->pitch;

    pxe_win_surface_t bg_surf = *surf;
    bg_surf.pixels = pl->bg_cache;
    if (pxe_ui_is_modern(&bg_surf)) {
        pxe_fill_rect(&bg_surf, 0, 0, bg_surf.width, bg_surf.height, pxe_ui_window_bg(&bg_surf));
    } else if (bg_surf.format == PXE_CANVAS_RGB32) {
        uint32_t c_hi = pxe_palette_to_rgb32(PXE_COL_LIGHT_GRAY);
        uint32_t c_lo = pxe_palette_to_rgb32(PXE_COL_DARK_GRAY);
        for (int y = 0; y < bg_surf.height; y++) {
            uint32_t* row = (uint32_t*)(pl->bg_cache + (size_t)y * (size_t)bg_surf.pitch);
            for (int x = 0; x < bg_surf.width; x++) {
                row[x] = ((x + y) & 1) ? c_hi : c_lo;
            }
        }
    } else {
        for (int y = 0; y < bg_surf.height; y++) {
            uint8_t* row = pl->bg_cache + (size_t)y * (size_t)bg_surf.pitch;
            for (int x = 0; x < bg_surf.width; x++) {
                row[x] = (uint8_t)(((x + y) & 1) ? PXE_COL_LIGHT_GRAY : PXE_COL_DARK_GRAY);
            }
        }
    }
    return 0;
}

static void render_player_lcd_seek(const pxe_win_surface_t* surf, const player_t* pl) {
    /* 1. Retro LCD panel */
    int lcd_x = 10, lcd_y = 8, lcd_w = surf->width - 20, lcd_h = 68;
    pxe_draw_bevel_box(surf, lcd_x, lcd_y, lcd_w, lcd_h, 1, PXE_COL_BLACK);

    if (!pl->st.has_hardware) {
        uint32_t wc = ((pl->blink_tick / 10) & 1) ? PXE_COL_RED : PXE_COL_DARK_RED;
        pxe_draw_text(surf, lcd_x + 12, lcd_y + 8, PL_TR(pl, "[!] 未检测到音频硬件", "[!] NO OUTPUT DEVICE"), wc);
        pxe_draw_text(surf, lcd_x + 12, lcd_y + 26, PL_TR(pl, "需要兼容 PCI 声卡", "Supported PCI Audio Card"), PXE_COL_YELLOW);
        pxe_draw_text_small(surf, lcd_x + 12, lcd_y + 48, PL_TR(pl, "总线上未找到声卡设备", "Hardware not detected on bus"), PXE_COL_DARK_GRAY);
    } else {
        const char* tag = "[STOP]";
        uint32_t tcol = PXE_COL_DARK_GRAY;
        if (pl->st.state == 1) { tag = "[PLAY]"; tcol = PXE_COL_GREEN; }
        else if (pl->st.state == 2) { tag = "[PAUS]"; tcol = PXE_COL_YELLOW; }
        pxe_draw_text(surf, lcd_x + 6, lcd_y + 5, tag, tcol);

        int csec = (pl->drag_seek && pl->seek_target_sec >= 0)
                   ? pl->seek_target_sec : pl->st.position_sec;
        int dsec = pl->st.duration_sec;
        char tbuf[24];
        if (dsec > 0) {
            snprintf(tbuf, sizeof(tbuf), "%02d:%02d / %02d:%02d",
                     csec / 60, csec % 60, dsec / 60, dsec % 60);
        } else {
            snprintf(tbuf, sizeof(tbuf), "%02d:%02d / --:--", csec / 60, csec % 60);
        }
        pxe_draw_text(surf, lcd_x + 60, lcd_y + 5, tbuf, PXE_COL_GREEN);

        char dsp[24];
        if (pl->st.sample_rate > 0) {
            snprintf(dsp, sizeof(dsp), "%dkHz %db %dch",
                     pl->st.sample_rate / 1000, pl->st.bit_depth, pl->st.channels);
        } else {
            snprintf(dsp, sizeof(dsp), "44.1k/48k DSP");
        }
        pxe_draw_text_small(surf, lcd_x + 186, lcd_y + 9, dsp, PXE_COL_BLUE);

        const char* title = pl->display_title[0] ? pl->display_title
                                                 : PL_TR(pl, "媒体播放器就绪", "NekoPlayer ready");
        int max_px = lcd_w - 14;
        if (max_px < 48) max_px = 48;
        if (pxe_text_width_small(title) <= max_px) {
            pxe_draw_text_small(surf, lcd_x + 6, lcd_y + 21, title, PXE_COL_WHITE);
        } else {
            const char* p = title;
            int skip = pl->marquee_pos;
            while (skip > 0 && *p) {
                (void)utf8_decode_next(&p);
                skip--;
            }
            char circ[280];
            size_t ci = 0;
            if (*p) {
                size_t rem = strlen(p);
                if (rem > sizeof(circ) - 6) rem = sizeof(circ) - 6;
                memcpy(circ, p, rem);
                ci = rem;
            }
            const char* sep = "    ";
            for (int si = 0; si < 4 && ci < sizeof(circ) - 2; si++) {
                if (skip > 0) { skip--; continue; }
                circ[ci++] = sep[si];
            }
            size_t trem = strlen(title);
            if (ci + trem >= sizeof(circ)) trem = sizeof(circ) - 1 - ci;
            if (trem > 0) {
                memcpy(circ + ci, title, trem);
                ci += trem;
            }
            circ[ci] = '\0';
            char mbuf[160];
            utf8_clip_by_pixels(circ, max_px, 1, mbuf, sizeof(mbuf));
            pxe_draw_text_small(surf, lcd_x + 6, lcd_y + 21, mbuf, PXE_COL_WHITE);
        }

        /* 10-band Spectrum Analyzer */
        for (int bi = 0; bi < 10; bi++) {
            int bx = lcd_x + 6 + bi * 16;
            int val = pl->st.spectrum[bi];
            if (val > 15) val = 15;
            for (int seg = 0; seg < 15; seg++) {
                int sy = lcd_y + 64 - seg * 2;
                uint32_t col = (seg < val)
                    ? ((seg < 8) ? PXE_COL_DARK_GREEN : (seg < 12) ? PXE_COL_YELLOW : PXE_COL_RED)
                    : PXE_COL_DARK_GRAY;
                pxe_draw_hline(surf, bx, sy, 12, col);
            }
        }

        /* Stereo VU meters */
        pxe_draw_text_small(surf, lcd_x + 174, lcd_y + 43, "L", PXE_COL_GREEN);
        pxe_draw_text_small(surf, lcd_x + 174, lcd_y + 53, "R", PXE_COL_GREEN);
        int vu_w = lcd_w - 196;
        if (vu_w < 40) vu_w = 40;
        int vl = (pl->st.vu_left * vu_w) / 255;
        int vr = (pl->st.vu_right * vu_w) / 255;
        for (int vx = 0; vx < vu_w; vx++) {
            uint32_t cl = (vx < vl) ? ((vx > vu_w * 4 / 5) ? PXE_COL_RED :
                                       (vx > vu_w * 3 / 5) ? PXE_COL_YELLOW : PXE_COL_GREEN) : PXE_COL_DARK_GRAY;
            uint32_t cr = (vx < vr) ? ((vx > vu_w * 4 / 5) ? PXE_COL_RED :
                                       (vx > vu_w * 3 / 5) ? PXE_COL_YELLOW : PXE_COL_GREEN) : PXE_COL_DARK_GRAY;
            pxe_draw_vline(surf, lcd_x + 186 + vx, lcd_y + 44, 5, cl);
            pxe_draw_vline(surf, lcd_x + 186 + vx, lcd_y + 54, 5, cr);
        }
    }

    /* 2. Seek bar (y=84) */
    int sb_x = 10, sb_y = 84, sb_w = surf->width - 20, sb_h = 10;
    pxe_draw_bevel_box(surf, sb_x, sb_y, sb_w, sb_h, 1, PXE_COL_BLACK);
    int csec = (pl->drag_seek && pl->seek_target_sec >= 0) ? pl->seek_target_sec : pl->st.position_sec;
    int prog_w = 0;
    if (pl->st.duration_sec > 0) {
        prog_w = (csec * (sb_w - 8)) / pl->st.duration_sec;
        if (prog_w < 0) prog_w = 0;
        if (prog_w > sb_w - 8) prog_w = sb_w - 8;
    }
    if (prog_w > 0) {
        pxe_fill_rect(surf, sb_x + 2, sb_y + 2, prog_w, sb_h - 4, PXE_COL_BLUE);
    }
    pxe_draw_bevel_box(surf, sb_x + 2 + prog_w, sb_y - 2, 7, sb_h + 4, 0, PXE_COL_LIGHT_GRAY);
}

static void render_player_body(const pxe_win_surface_t* surf, const player_t* pl) {
    /* 3. Transport buttons (y=104) */
    int dis = !pl->st.has_hardware;
    for (int i = 0; i < 7; i++) {
        int en = (i == 5) ? 1 : !dis;
        int prs = (pl->pressed_btn == i) || (i == 6 && pl->st.muted);
        const char* lbl = k_btn_lbl[i];
        if (pl->zh && i == 5) lbl = "打开";
        if (pl->zh && i == 6) lbl = "静音";
        pxe_draw_button(surf, k_btn_x[i], 104, k_btn_w[i], 22, lbl, prs, en);
    }

    /* 4. Volume & Device info (y=134..168) */
    pxe_fill_rect(surf, 10, 134, 38, 16, pxe_ui_window_bg(surf));
    pxe_draw_text(surf, 10, 134, PL_TR(pl, "音量", "VOL:"), PXE_COL_BLACK);
    pxe_draw_bevel_box(surf, 50, 137, 100, 10, 1, PXE_COL_BLACK);
    int vfill = ((pl->st.muted ? 0 : pl->st.volume) * 96 + 50) / 100;
    if (vfill > 0) pxe_fill_rect(surf, 52, 139, vfill, 6, pl->st.muted ? PXE_COL_DARK_GRAY : PXE_COL_GREEN);
    char vtxt[16];
    snprintf(vtxt, sizeof(vtxt), "%d%%%s", pl->st.volume,
             pl->st.muted ? PL_TR(pl, " [静音]", " [MUTE]") : "");
    pxe_fill_rect(surf, 156, 135, 92, 14, pxe_ui_window_bg(surf));
    pxe_draw_text_small(surf, 158, 139, vtxt, PXE_COL_BLACK);

    pxe_fill_rect(surf, 10, 154, surf->width - 20, 18, pxe_ui_window_bg(surf));
    char dev_str[80], dev_clip[80];
    if (pl->st.has_hardware) {
        snprintf(dev_str, sizeof(dev_str), "%s: %s",
                 PL_TR(pl, "设备", "DEV"),
                 pl->st.hw_name[0] ? pl->st.hw_name : "Audio DSP");
    } else {
        snprintf(dev_str, sizeof(dev_str), "%s",
                 PL_TR(pl, "设备: 无可用音频硬件", "DEV: NO AUDIO HARDWARE"));
    }
    utf8_clip_by_pixels(dev_str, surf->width - 28, 1, dev_clip, sizeof(dev_clip));
    pxe_draw_text_small(surf, 14, 157, dev_clip, pl->st.has_hardware ? PXE_COL_BLACK : PXE_COL_DARK_RED);

    /* 5. Playlist panel (y=176..height-8) */
    int py = 176;
    int ph = surf->height - py - 8;
    if (ph >= 28) {
        pxe_draw_bevel_box(surf, 10, py, surf->width - 20, ph, 1, PXE_COL_WHITE);
        int sbw = 14;
        int list_w = surf->width - 24 - sbw;
        int vis = (ph - 4) / 16;
        if (vis < 1) vis = 1;
        if (pl->track_count == 0) {
            pxe_draw_text_small(surf, 18, py + 8,
                                PL_TR(pl, "暂无音频文件 (点击“打开”浏览)",
                                          "No .wav/.mp3/.flac in playlist (click Open)."),
                                PXE_COL_DARK_GRAY);
        } else {
            for (int r = 0; r < vis; r++) {
                int idx = pl->track_scroll + r;
                if (idx >= pl->track_count) break;
                int ry = py + 2 + r * 16;
                int sel = (idx == pl->track_sel);
                if (sel) {
                    pxe_fill_rect(surf, 12, ry, list_w, 16, PXE_COL_BLUE);
                }
                char line[160], clipped[160];
                snprintf(line, sizeof(line), "%02d. %s", idx + 1, pl->playlist[idx].name);
                utf8_clip_by_pixels(line, list_w - 10, 1, clipped, sizeof(clipped));
                pxe_draw_text_small(surf, 16, ry + 2, clipped, sel ? PXE_COL_WHITE : PXE_COL_BLACK);
            }
        }
        pxe_draw_scrollbar(surf, surf->width - 12 - sbw, py + 2, sbw, ph - 4,
                           pl->track_scroll, vis, pl->track_count);
    }

    /* 6. Open modal */
    if (pl->open_modal) {
        int dw = 290, dh = 96;
        int dx = (surf->width - dw) / 2;
        int dy = (surf->height - dh) / 2;
        pxe_draw_bevel_box(surf, dx, dy, dw, dh, 0, PXE_COL_LIGHT_GRAY);
        pxe_fill_rect(surf, dx + 2, dy + 2, dw - 4, 18, PXE_COL_DARK_BLUE);
        pxe_draw_text(surf, dx + 8, dy + 3,
                      PL_TR(pl, "打开音频 / 目录", "Open Audio / Folder"), PXE_COL_WHITE);
        pxe_draw_bevel_box(surf, dx + 10, dy + 30, dw - 20, 22, 1, PXE_COL_WHITE);
        const char* vis_in = pl->open_input;
        while (*vis_in && pxe_text_width_small(vis_in) > dw - 30) {
            (void)utf8_decode_next(&vis_in);
        }
        pxe_draw_text_small(surf, dx + 14, dy + 35, vis_in, PXE_COL_BLACK);
        pxe_draw_vline(surf, dx + 14 + pxe_text_width_small(vis_in), dy + 34, 14, PXE_COL_BLACK);
        pxe_draw_button(surf, dx + 14,  dy + 62, 76, 22, PL_TR(pl, "播放", "Play"), 0, 1);
        pxe_draw_button(surf, dx + 100, dy + 62, 92, 22, PL_TR(pl, "文件...", "Files..."), 0, 1);
        pxe_draw_button(surf, dx + 202, dy + 62, 74, 22, PL_TR(pl, "取消", "Cancel"), 0, 1);
    }
}

static void present_player_frame(player_t* pl, int win_id, const pxe_win_surface_t* surf,
                                 int full_redraw) {
    size_t bpp = (surf->format == PXE_CANVAS_RGB32) ? 4u : 1u;
    if (ensure_backbuffer(pl, surf) != 0) {
        pxe_fill_rect(surf, 0, 0, surf->width, surf->height, pxe_ui_window_bg(surf));
        render_player_lcd_seek(surf, pl);
        render_player_body(surf, pl);
        pxe_win_present(win_id);
        return;
    }

    /* Refresh cached background when theme changes dynamically */
    {
        pxe_win_surface_t bg_surf = *surf;
        bg_surf.pixels = pl->bg_cache;
        if (pxe_ui_is_modern(&bg_surf)) {
            pxe_fill_rect(&bg_surf, 0, 0, bg_surf.width, bg_surf.height, pxe_ui_window_bg(&bg_surf));
        }
    }

    pxe_win_surface_t off = *surf;
    off.pixels = pl->back_pixels;
    size_t row_bytes = (size_t)surf->width * bpp;
    if (full_redraw || pl->open_modal) {
        size_t total = (size_t)surf->height * (size_t)surf->pitch;
        memcpy(pl->back_pixels, pl->bg_cache, total);
        render_player_lcd_seek(&off, pl);
        render_player_body(&off, pl);
        for (int y = 0; y < surf->height; y++) {
            memcpy((uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch,
                   pl->back_pixels + (size_t)y * (size_t)surf->pitch, row_bytes);
        }
        pxe_win_present(win_id);
    } else {
        int y0 = 8;
        int rh = 92;
        if (y0 + rh > surf->height) rh = surf->height - y0;
        if (rh > 0) {
            for (int y = y0; y < y0 + rh; y++) {
                memcpy(pl->back_pixels + (size_t)y * (size_t)surf->pitch,
                       pl->bg_cache + (size_t)y * (size_t)surf->pitch, row_bytes);
            }
            render_player_lcd_seek(&off, pl);
            int x0 = 8;
            int rw = surf->width - 16;
            if (rw > 0) {
                for (int y = y0; y < y0 + rh; y++) {
                    memcpy((uint8_t*)surf->pixels + (size_t)y * (size_t)surf->pitch + (size_t)x0 * bpp,
                           pl->back_pixels + (size_t)y * (size_t)surf->pitch + (size_t)x0 * bpp,
                           (size_t)rw * bpp);
                }
                pxe_win_present_rect(win_id, x0, y0, rw, rh);
            }
        }
    }
}

static void player_open_dialog(player_t* pl) {
    pxe_file_dialog_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = PXE_FDLG_OPEN;
    opts.zh = pl->zh;
    opts.title = PL_TR(pl, "打开音频文件", "Open Audio File");
    opts.filter_label = PL_TR(pl, "音频 (*.wav;*.mp3;*.flac)", "Audio (*.wav;*.mp3;*.flac)");
    opts.filter_exts = "wav;mp3;flac";
    char init_buf[256];
    if (pl->current_path[0]) {
        opts.initial_path = pl->current_path;
    } else {
        pxe_basic_sysinfo_t info;
        char drv = 'C';
        if (pxe_sys_get_basic_info(&info) == 0) {
            if (info.system_drive) drv = info.system_drive;
            else if (info.cdrom_drive) drv = info.cdrom_drive;
        }
        snprintf(init_buf, sizeof(init_buf), "%c:\\system\\sounds", drv);
        opts.initial_path = init_buf;
    }
    char chosen[256];
    if (pxe_file_dialog_run(&opts, chosen, sizeof(chosen)) == 1 && chosen[0]) {
        play_track(pl, chosen);
    }
}

int main(int argc, char** argv) {
    player_t* pl = (player_t*)calloc(1, sizeof(player_t));
    if (!pl) return 1;
    pl->pressed_btn = -1;
    pl->seek_target_sec = -1;
    pl->track_sel = -1;
    pl->last_click_idx = -1;
    pl->zh = pxe_is_zh();

    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.x = 130;
    desc.y = 56;
    desc.w = 342;
    desc.h = 292;
    desc.min_w = 342;
    desc.min_h = 212;
    desc.format = PXE_CANVAS_RGB32;
    desc.flags = PXE_WIN_RESIZABLE;
    strcpy(desc.title, PL_TR(pl, "媒体播放器", "NekoPlayer"));

    pxe_win_surface_t surf;
    int win_id = pxe_win_create(&desc, &surf);
    if (win_id < 0) {
        free(pl);
        return 1;
    }

    pxe_audio_get_status(&pl->st);
    if (!pl->st.has_hardware) {
        strcpy(pl->display_title, PL_TR(pl, "无可用音频输出设备", "No Output Device"));
    } else {
        strcpy(pl->display_title, PL_TR(pl, "媒体播放器已就绪", "NekoPlayer ready. Open a file."));
    }

    if (argc > 1 && argv[1] && argv[1][0]) {
        play_track(pl, argv[1]);
    } else {
        refresh_playlist_around(pl, NULL);
    }

    {
        pxe_basic_sysinfo_t info;
        char drv = 'C';
        if (pxe_sys_get_basic_info(&info) == 0) {
            if (info.system_drive) drv = info.system_drive;
            else if (info.cdrom_drive) drv = info.cdrom_drive;
        }
        snprintf(pl->open_input, sizeof(pl->open_input), "%c:\\", drv);
        pl->open_len = 3;
    }

    int dirty = 1;
    int lcd_dirty = 0;
    int running = 1;
    uint64_t next_anim_tick = 0;

    while (running) {
        pxe_event_t ev;
        int rc;
        while ((rc = pxe_win_poll_event(win_id, &ev)) > 0) {
            if (ev.type == PXE_EV_CLOSE) {
                running = 0;
                break;
            } else if (ev.type == PXE_EV_RESIZE) {
                if (pxe_win_get_surface(win_id, &surf) == 0) dirty = 1;
            } else if (ev.type == PXE_EV_REDRAW) {
                int new_zh = pxe_is_zh();
                if (new_zh != pl->zh) {
                    pl->zh = new_zh;
                    pxe_win_set_title(win_id, PL_TR(pl, "媒体播放器", "NekoPlayer"));
                }
                dirty = 1;
            } else if (ev.type == PXE_EV_ACTIVATE) {
                if (ev.text[0]) play_track(pl, ev.text);
                dirty = 1;
            } else if (ev.type == PXE_EV_KEY_DOWN) {
                if (pl->open_modal) {
                    if (ev.key == PXE_KEY_ESC) {
                        pl->open_modal = 0;
                        dirty = 1;
                    } else if (ev.key == PXE_KEY_ENTER) {
                        pl->open_modal = 0;
                        if (pl->open_len > 0) play_track(pl, pl->open_input);
                        dirty = 1;
                    } else if (ev.key == PXE_KEY_BACKSPACE) {
                        if (pl->open_len > 0) {
                            int d = utf8_prev_char_bytes(pl->open_input, pl->open_len);
                            pl->open_len -= d;
                            pl->open_input[pl->open_len] = '\0';
                            dirty = 1;
                        }
                    } else if (ev.key == PXE_KEY_UTF8 && ev.text[0]) {
                        int tl = (int)strlen(ev.text);
                        if (pl->open_len + tl < 250) {
                            memcpy(pl->open_input + pl->open_len, ev.text, (size_t)tl);
                            pl->open_len += tl;
                            pl->open_input[pl->open_len] = '\0';
                            dirty = 1;
                        }
                    } else if (ev.key >= 32 && ev.key <= 126 && pl->open_len < 250) {
                        pl->open_input[pl->open_len++] = (char)ev.key;
                        pl->open_input[pl->open_len] = '\0';
                        dirty = 1;
                    }
                } else {
                    if (ev.key == ' ' && pl->st.has_hardware) {
                        if (pl->st.state == 1) pxe_audio_pause();
                        else if (pl->st.state == 2) pxe_audio_resume();
                        else if (pl->current_path[0]) play_track(pl, pl->current_path);
                        dirty = 1;
                    } else if (ev.key == 'm' || ev.key == 'M') {
                        if (pl->st.has_hardware) { pxe_audio_toggle_mute(); dirty = 1; }
                    } else if (ev.key == PXE_KEY_ESC) {
                        running = 0;
                    }
                }
            } else if (ev.type == PXE_EV_MOUSE_MOVE && (ev.buttons & PXE_BTN_LEFT)) {
                if (pl->drag_seek && pl->st.duration_sec > 0) {
                    int sb_w = surf.width - 20;
                    int ox = ev.x - 10;
                    if (ox < 0) ox = 0;
                    if (ox > sb_w) ox = sb_w;
                    pl->seek_target_sec = (ox * pl->st.duration_sec) / sb_w;
                    dirty = 1;
                } else if (pl->drag_vol) {
                    int off = ev.x - 52;
                    if (off < 0) off = 0;
                    if (off > 96) off = 96;
                    int vx = (off * 100 + 48) / 96;
                    pxe_audio_set_volume(vx);
                    pxe_audio_get_status(&pl->st);
                    dirty = 1;
                }
            } else if (ev.type == PXE_EV_MOUSE_WHEEL && ev.arg0 != 0) {
                if (pxe_point_in_rect(ev.x, ev.y, 50, 134, 100, 16)) {
                    int vx = pl->st.volume + (ev.arg0 > 0 ? 5 : -5);
                    if (vx < 0) vx = 0;
                    if (vx > 100) vx = 100;
                    pxe_audio_set_volume(vx);
                    pxe_audio_get_status(&pl->st);
                    dirty = 1;
                }
            } else if (ev.type == PXE_EV_MOUSE_UP) {
                if (pl->drag_seek) {
                    if (pl->seek_target_sec >= 0) {
                        pxe_audio_seek((uint32_t)pl->seek_target_sec);
                    }
                    pl->drag_seek = 0;
                    pl->seek_target_sec = -1;
                    dirty = 1;
                }
                pl->drag_vol = 0;
                if (pl->pressed_btn >= 0) {
                    int bi = pl->pressed_btn;
                    pl->pressed_btn = -1;
                    if (pxe_point_in_rect(ev.x, ev.y, k_btn_x[bi], 104, k_btn_w[bi], 22)) {
                        if (bi == 0 && pl->st.has_hardware) play_delta_track(pl, -1);
                        else if (bi == 1 && pl->st.has_hardware) {
                            if (pl->st.state == 2) pxe_audio_resume();
                            else if (pl->current_path[0]) play_track(pl, pl->current_path);
                            else if (pl->track_count > 0) {
                                int idx = (pl->track_sel >= 0) ? pl->track_sel : 0;
                                play_track(pl, pl->playlist[idx].path);
                            }
                        } else if (bi == 2 && pl->st.has_hardware) {
                            if (pl->st.state == 1) pxe_audio_pause();
                            else if (pl->st.state == 2) pxe_audio_resume();
                        } else if (bi == 3 && pl->st.has_hardware) {
                            pxe_audio_stop();
                        } else if (bi == 4 && pl->st.has_hardware) {
                            play_delta_track(pl, 1);
                        } else if (bi == 5) {
                            player_open_dialog(pl);
                        } else if (bi == 6 && pl->st.has_hardware) {
                            pxe_audio_toggle_mute();
                        }
                    }
                    dirty = 1;
                }
            } else if (ev.type == PXE_EV_MOUSE_DOWN && (ev.buttons & PXE_BTN_LEFT)) {
                int mx = ev.x, my = ev.y;
                if (pl->open_modal) {
                    int dw = 290, dh = 96;
                    int dx = (surf.width - dw) / 2;
                    int dy = (surf.height - dh) / 2;
                    if (pxe_point_in_rect(mx, my, dx + 14, dy + 62, 76, 22)) {
                        pl->open_modal = 0;
                        if (pl->open_len > 0) play_track(pl, pl->open_input);
                    } else if (pxe_point_in_rect(mx, my, dx + 100, dy + 62, 92, 22)) {
                        pl->open_modal = 0;
                        launch_files_browser();
                    } else if (pxe_point_in_rect(mx, my, dx + 202, dy + 62, 74, 22)) {
                        pl->open_modal = 0;
                    }
                    dirty = 1;
                    continue;
                }

                /* Seek bar */
                if (pxe_point_in_rect(mx, my, 10, 82, surf.width - 20, 14) && pl->st.has_hardware) {
                    if (pl->st.duration_sec > 0) {
                        int sb_w = surf.width - 20;
                        int ox = mx - 10;
                        if (ox < 0) ox = 0;
                        if (ox > sb_w) ox = sb_w;
                        pl->seek_target_sec = (ox * pl->st.duration_sec) / sb_w;
                    }
                    pl->drag_seek = 1;
                    dirty = 1;
                    continue;
                }

                /* Volume slider */
                if (pxe_point_in_rect(mx, my, 50, 134, 100, 16)) {
                    int off = mx - 52;
                    if (off < 0) off = 0;
                    if (off > 96) off = 96;
                    int vx = (off * 100 + 48) / 96;
                    pxe_audio_set_volume(vx);
                    pxe_audio_get_status(&pl->st);
                    pl->drag_vol = 1;
                    dirty = 1;
                    continue;
                }

                /* Transport buttons */
                int hit_btn = -1;
                for (int i = 0; i < 7; i++) {
                    if (pxe_point_in_rect(mx, my, k_btn_x[i], 104, k_btn_w[i], 22)) {
                        if (i == 5 || pl->st.has_hardware) hit_btn = i;
                        break;
                    }
                }
                if (hit_btn >= 0) {
                    pl->pressed_btn = hit_btn;
                    dirty = 1;
                    continue;
                }

                /* Playlist */
                int py = 176, ph = surf.height - py - 8;
                if (ph >= 28 && pxe_point_in_rect(mx, my, 10, py, surf.width - 20, ph)) {
                    int sbw = 14;
                    int vis = (ph - 4) / 16;
                    if (vis < 1) vis = 1;
                    int max_scr = (pl->track_count > vis) ? (pl->track_count - vis) : 0;
                    if (mx >= surf.width - 12 - sbw) {
                        if (my < py + 16) {
                            if (pl->track_scroll > 0) pl->track_scroll--;
                        } else if (my >= py + ph - 16) {
                            if (pl->track_scroll < max_scr) pl->track_scroll++;
                        }
                    } else if (pl->track_count > 0) {
                        int idx = pl->track_scroll + (my - (py + 2)) / 16;
                        if (idx >= 0 && idx < pl->track_count) {
                            uint64_t now = pxe_get_ticks();
                            if (idx == pl->last_click_idx && (now - pl->last_click_ticks) < 40) {
                                pl->track_sel = idx;
                                play_track(pl, pl->playlist[idx].path);
                                pl->last_click_idx = -1;
                            } else {
                                pl->track_sel = idx;
                                pl->last_click_idx = idx;
                                pl->last_click_ticks = now;
                            }
                        }
                    }
                    dirty = 1;
                }
            }
        }
        if (rc < 0) break;

        /* Periodic telemetry update for spectrum / VU / marquee / clock */
        uint64_t now_tick = pxe_get_ticks();
        pxe_audio_status_t cur;
        if (pxe_audio_get_status(&cur) == 0) {
            int core_changed = (cur.state != pl->st.state ||
                                cur.position_sec != pl->st.position_sec ||
                                cur.duration_sec != pl->st.duration_sec ||
                                cur.volume != pl->st.volume ||
                                cur.muted != pl->st.muted ||
                                cur.has_hardware != pl->st.has_hardware);
            int meter_changed = (cur.state == 1 && now_tick >= next_anim_tick &&
                                 (cur.vu_left != pl->st.vu_left ||
                                  cur.vu_right != pl->st.vu_right ||
                                  memcmp(cur.spectrum, pl->st.spectrum, sizeof(cur.spectrum)) != 0));
            if (core_changed || meter_changed) {
                if (cur.state != pl->st.state ||
                    cur.volume != pl->st.volume ||
                    cur.muted != pl->st.muted ||
                    cur.has_hardware != pl->st.has_hardware) {
                    dirty = 1;
                } else {
                    lcd_dirty = 1;
                }
                pl->st = cur;
            }
        }

        if (!pl->st.has_hardware) {
            pl->blink_tick++;
            if ((pl->blink_tick % 10) == 0) lcd_dirty = 1;
        } else if (pl->st.state == 1 && now_tick >= next_anim_tick) {
            int max_px = surf.width - 34;
            if (max_px < 48) max_px = 48;
            if (pxe_text_width_small(pl->display_title) > max_px) {
                int cp_cnt = 0;
                const char* p = pl->display_title;
                while (*p) { (void)utf8_decode_next(&p); cp_cnt++; }
                pl->marquee_tick++;
                if ((pl->marquee_tick % 2) == 0) {
                    pl->marquee_pos++;
                    if (pl->marquee_pos >= cp_cnt + 4) pl->marquee_pos = 0;
                    lcd_dirty = 1;
                }
            }
        }

        if (now_tick >= next_anim_tick) {
            next_anim_tick = now_tick + 7; /* ~70 ms (~14 Hz) smooth meter & marquee pacing */
        }

        if ((dirty || lcd_dirty) && running) {
            present_player_frame(pl, win_id, &surf, dirty);
            dirty = 0;
            lcd_dirty = 0;
        }
        if (running) {
            pxe_sleep_ms((pl->drag_seek || pl->drag_vol) ? 16 : 45);
        }
    }

    pxe_audio_stop();
    pxe_win_destroy(win_id);
    if (pl->back_pixels) free(pl->back_pixels);
    if (pl->bg_cache) free(pl->bg_cache);
    free(pl);
    return 0;
}

