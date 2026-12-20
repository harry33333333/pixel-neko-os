#include "cpanel_internal.h"

static const int k_bpps[4] = { 32, 24, 16, 8 };
static const char* k_bpp_names[4] = {
    "32-bit (TrueCol)", "24-bit (TrueCol)", "16-bit (HighCol)", "8-bit  (256 Col)"
};

static const char* k_bpp_names_zh[4] = {
    "32位 (真彩色)", "24位 (真彩色)", "16位 (增强色)", "8位 (256色)"
};

/* Phase 2 temporary solid desktop colour presets (Phase 4 replaces this
 * control with the full Personalization page). */
#define CPANEL_BG_PRESET_COUNT 12
static const uint32_t k_bg_presets[CPANEL_BG_PRESET_COUNT] = {
    0xA8A8A8u, /* Classic gray (default) */
    0x5A7FA8u, /* Slate blue */
    0x6E8F6Eu, /* Moss green */
    0x8F7A5Au, /* Sandstone */
    0x7D6A9Au, /* Soft violet */
    0xA86A7Au, /* Rosewood */
    0x4A6F78u, /* Ocean teal */
    0x2E3440u, /* Midnight */
    0xC8C0B0u, /* Warm white */
    0x3C3C3Cu, /* Charcoal */
    0x8FA8C8u, /* Sky blue */
    0xB8A0C8u  /* Lavender */
};

static int bg_preset_find(uint32_t rgb) {
    for (int i = 0; i < CPANEL_BG_PRESET_COUNT; i++) {
        if (k_bg_presets[i] == rgb) return i;
    }
    return -1;
}

static uint8_t bpp_idx_to_mask(int b_idx) {
    if (b_idx == 0) return PXE_DISP_BPP_32;
    if (b_idx == 1) return PXE_DISP_BPP_24;
    if (b_idx == 2) return PXE_DISP_BPP_16;
    if (b_idx == 3) return PXE_DISP_BPP_8;
    return 0u;
}

static void rebuild_hz_list(cpanel_general_t* cp, int prefer_hz) {
    cp->hz_count = 0;
    if (cp->sel_res < 0 || cp->sel_res >= cp->res_count) {
        cp->sel_hz = 0;
        return;
    }
    uint16_t tw = cp->res_w[cp->sel_res];
    uint16_t th = cp->res_h[cp->sel_res];
    for (int i = 0; i < cp->caps.mode_count && cp->hz_count < CPANEL_MAX_HZ; i++) {
        if (cp->caps.modes[i].width != tw || cp->caps.modes[i].height != th) continue;
        uint16_t hz = cp->caps.modes[i].refresh_hz ? cp->caps.modes[i].refresh_hz : 60U;
        int dup = -1;
        for (int j = 0; j < cp->hz_count; j++) {
            if (cp->hz_vals[j] == hz) {
                dup = j;
                break;
            }
        }
        if (dup >= 0) {
            cp->hz_bpp_masks[dup] |= cp->caps.modes[i].bpp_mask;
        } else {
            cp->hz_vals[cp->hz_count] = hz;
            cp->hz_bpp_masks[cp->hz_count] = cp->caps.modes[i].bpp_mask;
            cp->hz_count++;
        }
    }
    if (cp->hz_count == 0) {
        cp->hz_vals[0] = 60U;
        cp->hz_bpp_masks[0] = PXE_DISP_BPP_16 | PXE_DISP_BPP_32;
        cp->hz_count = 1;
    }
    /* Sort ascending by Hz */
    for (int i = 0; i < cp->hz_count; i++) {
        for (int j = i + 1; j < cp->hz_count; j++) {
            if (cp->hz_vals[j] < cp->hz_vals[i]) {
                uint16_t thz = cp->hz_vals[i];
                uint8_t tm = cp->hz_bpp_masks[i];
                cp->hz_vals[i] = cp->hz_vals[j];
                cp->hz_bpp_masks[i] = cp->hz_bpp_masks[j];
                cp->hz_vals[j] = thz;
                cp->hz_bpp_masks[j] = tm;
            }
        }
    }
    int found = -1;
    for (int i = 0; i < cp->hz_count; i++) {
        if ((int)cp->hz_vals[i] == prefer_hz) {
            found = i;
            break;
        }
    }
    cp->sel_hz = (found >= 0) ? found : 0;
}

static uint8_t current_sel_bpp_mask(const cpanel_general_t* cp) {
    if (!cp || cp->sel_hz < 0 || cp->sel_hz >= cp->hz_count) return 0u;
    return cp->hz_bpp_masks[cp->sel_hz];
}

static int mode_supported(const cpanel_general_t* cp, int r_idx, int b_idx) {
    if (!cp || r_idx < 0 || r_idx >= cp->res_count || b_idx < 0 || b_idx > 3) {
        return 0;
    }
    uint8_t bit = bpp_idx_to_mask(b_idx);
    if (r_idx == cp->sel_res && cp->sel_hz >= 0 && cp->sel_hz < cp->hz_count) {
        return (cp->hz_bpp_masks[cp->sel_hz] & bit) ? 1 : 0;
    }
    uint16_t tw = cp->res_w[r_idx];
    uint16_t th = cp->res_h[r_idx];
    for (int i = 0; i < cp->caps.mode_count; i++) {
        if (cp->caps.modes[i].width == tw && cp->caps.modes[i].height == th &&
            (cp->caps.modes[i].bpp_mask & bit)) {
            return 1;
        }
    }
    return 0;
}

static void format_vram_str(uint64_t bytes, char* out, size_t cap) {
    uint64_t kb = bytes / 1024ULL;
    if (kb >= 1024ULL) {
        snprintf(out, cap, "%u.%uMB",
                 (unsigned)(kb / 1024ULL),
                 (unsigned)(((kb % 1024ULL) * 10ULL) / 1024ULL));
    } else {
        snprintf(out, cap, "%uKB", (unsigned)kb);
    }
}

static int cpanel_vol_from_x(int mx) {
    int off = mx - 128;
    if (off < 0) off = 0;
    if (off > 96) off = 96;
    return (off * 100 + 48) / 96;
}

static int sync_volume_from_sysinfo(cpanel_general_t* cp) {
    pxe_audio_status_t st;
    int vol = cp->volume;
    if (pxe_audio_get_status(&st) == 0) {
        vol = st.muted ? 0 : (int)st.volume;
    } else {
        pxe_basic_sysinfo_t info;
        if (pxe_sys_get_basic_info(&info) == 0) {
            vol = (int)info.volume;
        }
    }
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    if (vol != cp->volume) {
        cp->volume = vol;
        cp->info.volume = (uint8_t)vol;
        return 1;
    }
    return 0;
}

static void cpanel_apply_volume(cpanel_general_t* cp, int vol) {
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    pxe_audio_set_volume(vol);
    pxe_audio_status_t st;
    if (pxe_audio_get_status(&st) == 0) {
        cp->volume = st.muted ? 0 : (int)st.volume;
    } else {
        cp->volume = vol;
    }
    if (cp->volume < 0) cp->volume = 0;
    if (cp->volume > 100) cp->volume = 100;
    cp->info.volume = (uint8_t)cp->volume;
}

static void clamp_res_scroll(cpanel_general_t* cp) {
    int max_scroll = cp->res_count - CPANEL_DROPDOWN_VIS;
    if (max_scroll < 0) max_scroll = 0;
    if (cp->res_scroll > max_scroll) cp->res_scroll = max_scroll;
    if (cp->res_scroll < 0) cp->res_scroll = 0;
}

static const char* const k_tz_names[] = {
    "UTC", "GMT",
    "Asia/Shanghai", "Asia/Chongqing", "Asia/Hong_Kong", "Asia/Taipei",
    "Asia/Singapore", "Asia/Tokyo", "Asia/Seoul", "Asia/Kolkata",
    "Asia/Bangkok", "Asia/Dubai",
    "Europe/London", "Europe/Paris", "Europe/Berlin", "Europe/Madrid",
    "Europe/Moscow",
    "America/New_York", "America/Chicago", "America/Denver",
    "America/Los_Angeles", "America/Sao_Paulo",
    "Australia/Sydney", "Pacific/Auckland",
};
#define CPANEL_TZ_COUNT ((int)(sizeof(k_tz_names) / sizeof(k_tz_names[0])))

static int tz_find_index(const char* name) {
    if (!name) return -1;
    for (int i = 0; i < CPANEL_TZ_COUNT; ++i) {
        if (strcmp(k_tz_names[i], name) == 0) return i;
    }
    return -1;
}

static void sync_time_ntp(cpanel_general_t* cp) {
    char tz[PXE_TIME_TZ_NAME_MAX];
    memset(tz, 0, sizeof(tz));
    if (pxe_time_get_timezone(tz, sizeof(tz)) >= 0 && tz[0]) {
        int idx = tz_find_index(tz);
        if (idx >= 0) cp->tz_index = idx;
    }
    if (cp->tz_index < 0 || cp->tz_index >= CPANEL_TZ_COUNT) cp->tz_index = 2;

    if (!cp->ntp_loaded) {
        strncpy(cp->ntp_servers, "ntp.aliyun.com,ntp.tencent.com,cn.pool.ntp.org",
                sizeof(cp->ntp_servers) - 1);
        cp->ntp_servers[sizeof(cp->ntp_servers) - 1] = '\0';
        cp->ntp_interval_sec = 21600;
        cp->ntp_enabled = 1;
    }
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_NTP_GET);
    if (pxe_net_ctrl(&req) >= 0) {
        cp->ntp_enabled = req.ntp_enabled ? 1 : 0;
        cp->ntp_interval_sec = req.ntp_interval_sec ? req.ntp_interval_sec : 21600u;
        strncpy(cp->ntp_servers, req.ntp_servers, sizeof(cp->ntp_servers) - 1);
        cp->ntp_servers[sizeof(cp->ntp_servers) - 1] = '\0';
        cp->ntp_loaded = 1;
    }
}

void cpanel_general_sync(cpanel_general_t* cp) {
    pxe_sys_get_basic_info(&cp->info);
    cp->zh = (cp->info.ui_lang != PXE_LANG_EN);
    sync_time_ntp(cp);
    if (pxe_display_get_caps(&cp->caps) != 0 || cp->caps.mode_count <= 0) {
        memset(&cp->caps, 0, sizeof(cp->caps));
        cp->caps.struct_size = sizeof(cp->caps);
        cp->caps.current_w = cp->info.screen_w > 0 ? cp->info.screen_w : 640;
        cp->caps.current_h = cp->info.screen_h > 0 ? cp->info.screen_h : 480;
        cp->caps.current_bpp = (cp->info.screen_bpp == 8 || cp->info.screen_bpp == 16)
                               ? cp->info.screen_bpp : 16;
        cp->caps.current_refresh_hz = 60;
        cp->caps.min_w = 640;
        cp->caps.min_h = 480;
        cp->caps.max_w = 1024;
        cp->caps.max_h = 768;
        cp->caps.bpp_mask = PXE_DISP_BPP_8 | PXE_DISP_BPP_16;
        cp->caps.vram_bytes = cp->info.vram_bytes;
        cp->caps.modes[0].width = 640;  cp->caps.modes[0].height = 480;
        cp->caps.modes[0].bpp_mask = PXE_DISP_BPP_8 | PXE_DISP_BPP_16;
        cp->caps.modes[0].refresh_hz = 60;
        cp->caps.modes[1].width = 800;  cp->caps.modes[1].height = 600;
        cp->caps.modes[1].bpp_mask = PXE_DISP_BPP_8 | PXE_DISP_BPP_16;
        cp->caps.modes[1].refresh_hz = 60;
        cp->caps.modes[2].width = 1024; cp->caps.modes[2].height = 768;
        cp->caps.modes[2].bpp_mask = PXE_DISP_BPP_8 | PXE_DISP_BPP_16;
        cp->caps.modes[2].refresh_hz = 60;
        cp->caps.mode_count = 3;
    }
    if (cp->caps.current_refresh_hz <= 0) {
        cp->caps.current_refresh_hz = 60;
    }

    /* Group unique resolutions from bound caps.modes[] */
    cp->res_count = 0;
    for (int i = 0; i < cp->caps.mode_count && cp->res_count < CPANEL_MAX_RES; i++) {
        uint16_t mw = cp->caps.modes[i].width;
        uint16_t mh = cp->caps.modes[i].height;
        int dup = -1;
        for (int j = 0; j < cp->res_count; j++) {
            if (cp->res_w[j] == mw && cp->res_h[j] == mh) {
                dup = j;
                break;
            }
        }
        if (dup >= 0) {
            cp->res_pref[dup] |= cp->caps.modes[i].preferred;
        } else {
            cp->res_w[cp->res_count] = mw;
            cp->res_h[cp->res_count] = mh;
            cp->res_pref[cp->res_count] = cp->caps.modes[i].preferred;
            cp->res_count++;
        }
    }

    /* Drivers may append fallback modes after the EDID list. Sort the
     * complete groups for display without changing their mode tuples. */
    for (int i = 1; i < cp->res_count; ++i) {
        uint16_t w = cp->res_w[i], h = cp->res_h[i];
        uint8_t preferred = cp->res_pref[i];
        int j = i;
        while (j > 0 && (cp->res_w[j - 1] > w ||
               (cp->res_w[j - 1] == w && cp->res_h[j - 1] > h))) {
            cp->res_w[j] = cp->res_w[j - 1];
            cp->res_h[j] = cp->res_h[j - 1];
            cp->res_pref[j] = cp->res_pref[j - 1];
            --j;
        }
        cp->res_w[j] = w;
        cp->res_h[j] = h;
        cp->res_pref[j] = preferred;
    }

    cp->mouse_speed = (int)cp->info.mouse_speed;
    if (cp->mouse_speed < 1) cp->mouse_speed = 1;
    if (cp->mouse_speed > 5) cp->mouse_speed = 5;
    cp->desktop_color = cp->info.desktop_color & 0x00FFFFFFu;
    cp->color_preset = bg_preset_find(cp->desktop_color);
    if (!cp->drag_vol) {
        cp->volume = (int)cp->info.volume;
        if (cp->volume < 0) cp->volume = 0;
        if (cp->volume > 100) cp->volume = 100;
        (void)sync_volume_from_sysinfo(cp);
    }

    int found_res = -1;
    for (int r = 0; r < cp->res_count; r++) {
        if ((int)cp->res_w[r] == cp->info.screen_w &&
            (int)cp->res_h[r] == cp->info.screen_h) {
            found_res = r;
            break;
        }
    }
    if (found_res < 0 && cp->res_count > 0) {
        found_res = cp->res_count - 1;
    }
    cp->sel_res = (found_res >= 0) ? found_res : 0;
    rebuild_hz_list(cp, cp->caps.current_refresh_hz);

    cp->sel_bpp = 2; /* 16-bit fallback default */
    for (int b = 0; b < 4; b++) {
        if (cp->info.screen_bpp == k_bpps[b] && mode_supported(cp, cp->sel_res, b)) {
            cp->sel_bpp = b;
            break;
        }
    }
    if (!mode_supported(cp, cp->sel_res, cp->sel_bpp)) {
        for (int b = 0; b < 4; b++) {
            if (mode_supported(cp, cp->sel_res, b)) {
                cp->sel_bpp = b;
                break;
            }
        }
    }
    if (cp->sel_res >= cp->res_scroll + CPANEL_DROPDOWN_VIS) {
        cp->res_scroll = cp->sel_res - CPANEL_DROPDOWN_VIS + 1;
    } else if (cp->sel_res < cp->res_scroll) {
        cp->res_scroll = cp->sel_res;
    }
    clamp_res_scroll(cp);
}

static void draw_combo(const pxe_win_surface_t* surf, int bx, int by, int bw, int bh,
                       const char* text) {
    pxe_draw_bevel_box(surf, bx, by, bw, bh, 1, PXE_COL_WHITE);
    int abx = bx + bw - 18;
    pxe_draw_bevel_box(surf, abx, by + 1, 17, bh - 2, 0, PXE_COL_LIGHT_GRAY);
    pxe_draw_text_small(surf, abx + 6, by + 6, "v", PXE_COL_BLACK);
    pxe_draw_text_small(surf, bx + 6, by + 6, text, PXE_COL_BLACK);
}

static void draw_mode_btn(const pxe_win_surface_t* surf, int bx, int by, int bw, int bh,
                          const char* label, int active) {
    if (active) {
        pxe_draw_bevel_box(surf, bx, by, bw, bh, 1, PXE_COL_BLUE);
        int tw = pxe_text_width_small(label);
        pxe_draw_text_small(surf, bx + (bw - tw) / 2, by + 6, label, PXE_COL_WHITE);
    } else {
        pxe_draw_bevel_box(surf, bx, by, bw, bh, 0, PXE_COL_LIGHT_GRAY);
        int tw = pxe_text_width_small(label);
        pxe_draw_text_small(surf, bx + (bw - tw) / 2, by + 6, label, PXE_COL_BLACK);
    }
}

static void ntp_save(cpanel_general_t* g, int enabled, const char* servers) {
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_NTP_SET);
    req.ntp_enabled = enabled ? 1u : 0u;
    req.ntp_interval_sec = g->ntp_interval_sec ? g->ntp_interval_sec : 21600u;
    if (servers) {
        strncpy(req.ntp_servers, servers, sizeof(req.ntp_servers) - 1);
        req.ntp_servers[sizeof(req.ntp_servers) - 1] = '\0';
    }
    int rc = pxe_net_ctrl(&req);
    if (rc >= 0) {
        pxe_net_ctrl_t save;
        pxe_net_ctrl_init(&save, PXE_NET_CTRL_SAVE_CONFIG);
        (void)pxe_net_ctrl(&save);
        g->ntp_enabled = enabled ? 1 : 0;
        if (servers) {
            strncpy(g->ntp_servers, servers, sizeof(g->ntp_servers) - 1);
            g->ntp_servers[sizeof(g->ntp_servers) - 1] = '\0';
        }
        snprintf(g->notice, sizeof(g->notice),
                 CP_TR(g, "NTP 设置已保存。", "NTP settings saved."));
    } else {
        pxe_beep();
        snprintf(g->notice, sizeof(g->notice),
                 CP_TR(g, "NTP 设置保存失败。", "Failed to save NTP settings."));
    }
}

void cpanel_general_render(const cpanel_general_t* cp, const pxe_win_surface_t* surf) {
    pxe_fill_rect(surf, 0, 0, surf->width, surf->height, PXE_COL_LIGHT_GRAY);

    /* 1. Mouse Speed Slider (y=12) */
    pxe_draw_text(surf, 10, 10, CP_TR(cp, "鼠标速度:", "Mouse Speed:"), PXE_COL_BLACK);
    int mx_tx = 126, mx_ty = 15;
    pxe_draw_bevel_box(surf, mx_tx, mx_ty, 100, 6, 1, PXE_COL_DARK_GRAY);
    for (int i = 0; i < 5; i++) {
        pxe_draw_vline(surf, mx_tx + i * 20 + 9, mx_ty - 2, 10, PXE_COL_BLACK);
    }
    int hx = mx_tx + (cp->mouse_speed - 1) * 20 + 4;
    pxe_draw_bevel_box(surf, hx, mx_ty - 4, 11, 14, 0, PXE_COL_BLUE);

    char sp_str[8];
    snprintf(sp_str, sizeof(sp_str), "%dx", cp->mouse_speed);
    pxe_draw_text_small(surf, 236, 14, sp_str, PXE_COL_BLACK);

    /* 2. Master Volume Slider (y=36) */
    pxe_draw_text(surf, 10, 34, CP_TR(cp, "系统音量:", "Sound Vol:"), PXE_COL_BLACK);
    int vx_tx = 126, vx_ty = 39;
    pxe_draw_bevel_box(surf, vx_tx, vx_ty, 100, 8, 1, PXE_COL_BLACK);
    int fill_w = (cp->volume * 96 + 50) / 100;
    if (fill_w > 0) pxe_fill_rect(surf, vx_tx + 2, vx_ty + 2, fill_w, 4, PXE_COL_GREEN);
    char v_str[12];
    snprintf(v_str, sizeof(v_str), "%d%%", cp->volume);
    pxe_draw_text_small(surf, 236, 38, v_str, PXE_COL_BLACK);

    /* 3. Resolution, Color Depth & Refresh Rate (y=60, 86, 112) */
    pxe_draw_text(surf, 10, 60, CP_TR(cp, "屏幕分辨率:", "Resolution:"), PXE_COL_BLACK);
    char res_lbl[32];
    if (cp->sel_res >= 0 && cp->sel_res < cp->res_count) {
        snprintf(res_lbl, sizeof(res_lbl), "%u x %u%s",
                 (unsigned)cp->res_w[cp->sel_res],
                 (unsigned)cp->res_h[cp->sel_res],
                 cp->res_pref[cp->sel_res] ? " *" : "");
    } else {
        snprintf(res_lbl, sizeof(res_lbl), "%dx%d",
                 cp->info.screen_w, cp->info.screen_h);
    }
    draw_combo(surf, 126, 58, 204, 20, res_lbl);

    pxe_draw_text(surf, 10, 86, CP_TR(cp, "颜色深度:", "Color Depth:"), PXE_COL_BLACK);
    draw_combo(surf, 126, 84, 204, 20,
               cp->zh ? k_bpp_names_zh[cp->sel_bpp] : k_bpp_names[cp->sel_bpp]);

    pxe_draw_text(surf, 10, 112, CP_TR(cp, "屏幕刷新率:", "Refresh Rate:"), PXE_COL_BLACK);
    char hz_lbl[24];
    int cur_sel_hz = (cp->sel_hz >= 0 && cp->sel_hz < cp->hz_count)
                     ? (int)cp->hz_vals[cp->sel_hz] : 60;
    snprintf(hz_lbl, sizeof(hz_lbl), "%d Hz", cur_sel_hz);
    draw_combo(surf, 126, 110, 204, 20, hz_lbl);

    /* 4. Solid Desktop Background Colour (y=140) */
    pxe_draw_text(surf, 10, 140, CP_TR(cp, "背景颜色:", "Background:"), PXE_COL_BLACK);
    pxe_draw_button(surf, 126, 138, 22, 20, "<", 0, 1);
    pxe_draw_button(surf, 308, 138, 22, 20, ">", 0, 1);
    pxe_draw_bevel_box(surf, 150, 138, 156, 20, 1, PXE_COL_WHITE);
    for (int sy = 0; sy < 12; sy++) {
        for (int sx = 0; sx < 12; sx++) {
            pxe_put_rgb32(surf, 156 + sx, 142 + sy, cp->desktop_color);
        }
    }
    pxe_draw_rect(surf, 156, 142, 12, 12, PXE_COL_BLACK);
    {
        char bg_hex[16];
        snprintf(bg_hex, sizeof(bg_hex), "#%06X",
                 (unsigned)(cp->desktop_color & 0x00FFFFFFu));
        pxe_draw_text_small(surf, 174, 142, bg_hex, PXE_COL_BLACK);
    }

    /* 5. Wallpaper Mode / Clear / Browse (y=168) */
    pxe_draw_text(surf, 10, 168, CP_TR(cp, "桌面壁纸:", "Wallpaper:"), PXE_COL_BLACK);
    if (cp->info.wallpaper_active) {
        int m = (int)cp->info.wallpaper_mode;
        draw_mode_btn(surf, 96,  166, 34, 20, CP_TR(cp, "填充", "Fill"), m == 0);
        draw_mode_btn(surf, 132, 166, 32, 20, CP_TR(cp, "适应", "Fit"),  m == 1);
        draw_mode_btn(surf, 166, 166, 40, 20, CP_TR(cp, "拉伸", "Strt"), m == 2);
        draw_mode_btn(surf, 208, 166, 34, 20, CP_TR(cp, "平铺", "Tile"), m == 3);
        draw_mode_btn(surf, 244, 166, 40, 20, CP_TR(cp, "居中", "Cntr"), m == 4);
        draw_mode_btn(surf, 286, 166, 30, 20, CP_TR(cp, "关闭", "Off"),  0);
        draw_mode_btn(surf, 318, 166, 34, 20, CP_TR(cp, "路径", "Path"), 0);
    } else {
        pxe_draw_text_small(surf, 96, 170,
                            CP_TR(cp, "无 (当前使用纯色背景)", "None (Solid Color Active)"),
                            PXE_COL_DARK_GRAY);
        draw_mode_btn(surf, 270, 166, 80, 20, CP_TR(cp, "选择文件..", "Set File.."), 0);
    }

    /* 6. Default appearance and top-bar clock (y=194) */
    draw_mode_btn(surf, 96, 194, 102, 20, CP_TR(cp, "默认壁纸", "Default Wall"), 0);
    draw_mode_btn(surf, 204, 194, 56, 20, CP_TR(cp, "日期", "Date"),
                  cp->info.clock_show_date ? 1 : 0);
    draw_mode_btn(surf, 264, 194, 74, 20, CP_TR(cp, "显示秒", "Seconds"),
                  cp->info.clock_show_seconds ? 1 : 0);

    /* 6b. System Language Switch (y=220) */
    pxe_draw_text(surf, 10, 222, CP_TR(cp, "界面语言:", "Language:"), PXE_COL_BLACK);
    draw_mode_btn(surf, 126, 220, 88, 20, "简体中文", cp->zh ? 1 : 0);
    draw_mode_btn(surf, 222, 220, 88, 20, "English",  cp->zh ? 0 : 1);

    /* 6c. Timezone and SNTP (y=246, 274) */
    pxe_draw_text(surf, 10, 250, CP_TR(cp, "时区:", "Timezone:"), PXE_COL_BLACK);
    pxe_draw_button(surf, 126, 246, 22, 20, "<", 0, 1);
    pxe_draw_bevel_box(surf, 150, 246, 156, 20, 1, PXE_COL_WHITE);
    pxe_draw_text_small(surf, 158, 250, k_tz_names[cp->tz_index], PXE_COL_BLACK);
    pxe_draw_button(surf, 308, 246, 22, 20, ">", 0, 1);
    pxe_draw_text(surf, 10, 278, CP_TR(cp, "NTP 校时:", "NTP Sync:"), PXE_COL_BLACK);
    draw_mode_btn(surf, 126, 274, 76, 20,
                  cp->ntp_enabled ? CP_TR(cp, "已启用", "Enabled")
                                  : CP_TR(cp, "已关闭", "Disabled"),
                  cp->ntp_enabled);
    draw_mode_btn(surf, 206, 274, 124, 20,
                  CP_TR(cp, "服务器设置...", "Servers..."), 0);

    /* 7. Driver / VRAM / Persistence info */
    pxe_draw_hline(surf, 10, 302, surf->width - 20, PXE_COL_DARK_GRAY);
    pxe_draw_hline(surf, 10, 303, surf->width - 20, PXE_COL_WHITE);

    const char* drv_name = cp->caps.driver_name[0]
        ? cp->caps.driver_name
        : (cp->info.gfx_backend[0] ? cp->info.gfx_backend : "Framebuffer");
    pxe_draw_text_small(surf, 10, 310, CP_TR(cp, "显示适配器:", "Display:"), PXE_COL_BLACK);
    pxe_draw_text_small(surf, 82, 310, drv_name,
                        (cp->caps.flags & PXE_DISP_FLAG_DRIVER_ACTIVE)
                            ? PXE_COL_DARK_GREEN : PXE_COL_DARK_BLUE);

    char vram_str[16];
    char cap_line[64];
    format_vram_str(cp->caps.vram_bytes, vram_str, sizeof(vram_str));
    if (cp->caps.flags & PXE_DISP_FLAG_UNLIMITED_RES) {
        snprintf(cap_line, sizeof(cap_line),
                 cp->zh ? "显存:%s 上限:%dx%d 当前:%dHz" : "VRAM:%s Max:%dx%d @%dHz",
                 vram_str, cp->caps.max_w, cp->caps.max_h, cp->caps.current_refresh_hz);
    } else if (cp->caps.flags & PXE_DISP_FLAG_DRIVER_ACTIVE) {
        snprintf(cap_line, sizeof(cap_line),
                 cp->zh ? "固定扫描输出: %dx%d @ %dHz" : "Fixed Scanout: %dx%d @ %dHz",
                 cp->caps.current_w, cp->caps.current_h, cp->caps.current_refresh_hz);
    } else {
        snprintf(cap_line, sizeof(cap_line),
                 cp->zh ? "固定帧缓冲: %dx%d @ %dHz" : "Fixed LFB: %dx%d @ %dHz",
                 cp->caps.current_w, cp->caps.current_h, cp->caps.current_refresh_hz);
    }
    pxe_draw_text_small(surf, 10, 328, CP_TR(cp, "能力限制:", "Limits:"), PXE_COL_BLACK);
    pxe_draw_text_small(surf, 82, 328, cap_line,
                        (cp->caps.flags & PXE_DISP_FLAG_DRIVER_ACTIVE)
                            ? PXE_COL_BLACK : PXE_COL_BROWN);

    uint8_t sel_mask = current_sel_bpp_mask(cp);
    char bpp_line[48];
    snprintf(bpp_line, sizeof(bpp_line), "%s%s%s%s%s",
             (sel_mask & PXE_DISP_BPP_8)  ? "8b "  : "",
             (sel_mask & PXE_DISP_BPP_16) ? "16b " : "",
             (sel_mask & PXE_DISP_BPP_24) ? "24b " : "",
             (sel_mask & PXE_DISP_BPP_32) ? "32b"  : "",
             (sel_mask == 0) ? CP_TR(cp, "无", "None") : "");
    pxe_draw_text_small(surf, 10, 346, CP_TR(cp, "支持色深:", "BPP Mode:"), PXE_COL_BLACK);
    pxe_draw_text_small(surf, 82, 346, bpp_line, PXE_COL_DARK_BLUE);

    if (cp->notice[0]) {
        pxe_draw_text_small(surf, 10, 368, cp->notice, PXE_COL_DARK_GREEN);
    } else if (!cp->info.settings_writable) {
        pxe_draw_text_small(surf, 10, 368,
                            CP_TR(cp, "实时模式: 设置仅在本次会话生效",
                                      "Live Mode: settings apply for this session"),
                            PXE_COL_BROWN);
    } else {
        pxe_draw_text_small(surf, 10, 368,
                            CP_TR(cp, "设置变更将持久保存至 SYSTEM.PSE",
                                      "Changes persist to SYSTEM.PSE"),
                            PXE_COL_DARK_GRAY);
    }

    /* 8. Bottom Actions (y=394) */
    if (cp->revert_sec > 0) {
        char rbuf[32];
        snprintf(rbuf, sizeof(rbuf),
                 CP_TR(cp, "%2d 秒后还原...", "Revert in %2ds..."), cp->revert_sec);
        pxe_draw_text(surf, 12, 398, rbuf, PXE_COL_DARK_RED);
        pxe_draw_button(surf, 188, 394, 156, 24, CP_TR(cp, "保留更改", "Keep (OK)"), 0, 1);
    } else {
        pxe_draw_button(surf, 10,  394, 108, 24, CP_TR(cp, "应用模式", "Apply Mode"), 0, 1);
        pxe_draw_button(surf, 126, 394, 108, 24, CP_TR(cp, "保存 (.pse)", "Save (.pse)"), 0, 1);
        pxe_draw_button(surf, 242, 394, 108, 24, CP_TR(cp, "确定", "OK"), 0, 1);
    }

    /* 9. Open Dropdowns on top */
    if (cp->res_open) {
        int vis = (cp->res_count <= CPANEL_DROPDOWN_VIS)
                  ? cp->res_count : CPANEL_DROPDOWN_VIS;
        if (vis < 1) vis = 1;
        int has_sb = (cp->res_count > CPANEL_DROPDOWN_VIS);
        int dx = 126, dy = 78, dw = 204, dh = vis * 18 + 2;
        int list_w = has_sb ? (dw - 18) : (dw - 2);
        pxe_fill_rect(surf, dx, dy, dw, dh, PXE_COL_WHITE);
        pxe_draw_rect(surf, dx, dy, dw, dh, PXE_COL_BLACK);
        for (int row = 0; row < vis; row++) {
            int idx = cp->res_scroll + row;
            if (idx >= cp->res_count) break;
            int iy = dy + 1 + row * 18;
            if (idx == cp->sel_res) {
                pxe_fill_rect(surf, dx + 1, iy, list_w, 18, PXE_COL_BLUE);
            }
            char item_lbl[32];
            snprintf(item_lbl, sizeof(item_lbl), "%u x %u%s",
                     (unsigned)cp->res_w[idx],
                     (unsigned)cp->res_h[idx],
                     cp->res_pref[idx] ? " *" : "");
            uint32_t fg = (idx == cp->sel_res) ? PXE_COL_WHITE : PXE_COL_BLACK;
            pxe_draw_text_small(surf, dx + 6, iy + 5, item_lbl, fg);
        }
        if (has_sb) {
            pxe_draw_scrollbar(surf, dx + dw - 17, dy + 1, 16, dh - 2,
                               cp->res_scroll, vis, cp->res_count);
        }
    } else if (cp->bpp_open) {
        int dx = 126, dy = 104, dw = 204, dh = 4 * 18 + 2;
        pxe_fill_rect(surf, dx, dy, dw, dh, PXE_COL_WHITE);
        pxe_draw_rect(surf, dx, dy, dw, dh, PXE_COL_BLACK);
        for (int i = 0; i < 4; i++) {
            int iy = dy + 1 + i * 18;
            int sup = mode_supported(cp, cp->sel_res, i);
            if (i == cp->sel_bpp && sup) {
                pxe_fill_rect(surf, dx + 1, iy, dw - 2, 18, PXE_COL_BLUE);
            }
            char ubuf[40];
            const char* lbl = cp->zh ? k_bpp_names_zh[i] : k_bpp_names[i];
            if (!sup) {
                snprintf(ubuf, sizeof(ubuf),
                         cp->zh ? "%d位 (不支持)" : "%d-bit (Unsupported)", k_bpps[i]);
                lbl = ubuf;
            }
            uint32_t fg = !sup ? PXE_COL_DARK_GRAY :
                          (i == cp->sel_bpp ? PXE_COL_WHITE : PXE_COL_BLACK);
            pxe_draw_text_small(surf, dx + 6, iy + 4, lbl, fg);
        }
    } else if (cp->hz_open) {
        int vis = (cp->hz_count > 0) ? cp->hz_count : 1;
        if (vis > 8) vis = 8;
        int dx = 126, dy = 130, dw = 204, dh = vis * 18 + 2;
        pxe_fill_rect(surf, dx, dy, dw, dh, PXE_COL_WHITE);
        pxe_draw_rect(surf, dx, dy, dw, dh, PXE_COL_BLACK);
        for (int i = 0; i < vis && i < cp->hz_count; i++) {
            int iy = dy + 1 + i * 18;
            if (i == cp->sel_hz) {
                pxe_fill_rect(surf, dx + 1, iy, dw - 2, 18, PXE_COL_BLUE);
            }
            char item_lbl[32];
            snprintf(item_lbl, sizeof(item_lbl), "%u Hz", (unsigned)cp->hz_vals[i]);
            uint32_t fg = (i == cp->sel_hz) ? PXE_COL_WHITE : PXE_COL_BLACK;
            pxe_draw_text_small(surf, dx + 6, iy + 4, item_lbl, fg);
        }
    }

    /* 10. Wallpaper File Path Prompt Modal */
    if (cp->wp_modal) {
        int dw = 280, dh = 96;
        int dx = (surf->width - dw) / 2;
        int dy = (surf->height - dh) / 2;
        pxe_draw_bevel_box(surf, dx, dy, dw, dh, 0, PXE_COL_LIGHT_GRAY);
        pxe_fill_rect(surf, dx + 2, dy + 2, dw - 4, 18, PXE_COL_DARK_BLUE);
        pxe_draw_text(surf, dx + 8, dy + 3, CP_TR(cp, "设置壁纸", "Set Wallpaper"), PXE_COL_WHITE);
        pxe_draw_text_small(surf, dx + 10, dy + 25, "BMP / PNG / JPG:", PXE_COL_BLACK);
        pxe_draw_bevel_box(surf, dx + 10, dy + 38, dw - 20, 20, 1, PXE_COL_WHITE);
        const char* vis = cp->wp_path;
        while (*vis && pxe_text_width_small(vis) > dw - 30) {
            (void)utf8_decode_next(&vis);
        }
        pxe_draw_text_small(surf, dx + 14, dy + 42, vis, PXE_COL_BLACK);
        pxe_draw_vline(surf, dx + 14 + pxe_text_width_small(vis), dy + 42, 12, PXE_COL_BLACK);
        pxe_draw_button(surf, dx + 54, dy + 66, 72, 22, CP_TR(cp, "应用", "Apply"), 0, 1);
        pxe_draw_button(surf, dx + 154, dy + 66, 72, 22, CP_TR(cp, "取消", "Cancel"), 0, 1);
    }

    if (cp->ntp_modal) {
        int dw = 320, dh = 112;
        int dx = (surf->width - dw) / 2;
        int dy = (surf->height - dh) / 2;
        pxe_draw_bevel_box(surf, dx, dy, dw, dh, 0, PXE_COL_LIGHT_GRAY);
        pxe_fill_rect(surf, dx + 2, dy + 2, dw - 4, 18, PXE_COL_DARK_BLUE);
        pxe_draw_text(surf, dx + 8, dy + 3,
                      CP_TR(cp, "NTP 服务器", "NTP Servers"), PXE_COL_WHITE);
        pxe_draw_text_small(surf, dx + 10, dy + 26,
                            CP_TR(cp, "服务器列表 (逗号分隔):",
                                      "Servers (comma separated):"),
                            PXE_COL_BLACK);
        pxe_draw_bevel_box(surf, dx + 10, dy + 42, dw - 20, 20, 1, PXE_COL_WHITE);
        const char* vis = cp->ntp_edit.text;
        while (*vis && pxe_text_width_small(vis) > dw - 34) {
            (void)utf8_decode_next(&vis);
        }
        pxe_draw_text_small(surf, dx + 14, dy + 46, vis, PXE_COL_BLACK);
        int cx = dx + 14 + pxe_text_width_small(vis);
        if (cx > dx + dw - 16) cx = dx + dw - 16;
        pxe_draw_vline(surf, cx, dy + 45, 14, PXE_COL_BLACK);
        pxe_draw_button(surf, dx + 64, dy + 80, 84, 22,
                        CP_TR(cp, "应用", "Apply"), 0, 1);
        pxe_draw_button(surf, dx + 172, dy + 80, 84, 22,
                        CP_TR(cp, "取消", "Cancel"), 0, 1);
    }

    if (cp->restart_confirm) {
        int dw = 300, dh = 104;
        int dx = (surf->width - dw) / 2;
        int dy = (surf->height - dh) / 2;
        pxe_draw_bevel_box(surf, dx, dy, dw, dh, 0, PXE_COL_LIGHT_GRAY);
        pxe_fill_rect(surf, dx + 2, dy + 2, dw - 4, 18, PXE_COL_DARK_BLUE);
        pxe_draw_text(surf, dx + 8, dy + 3, CP_TR(cp, "需要重启", "Restart Required"), PXE_COL_WHITE);
        pxe_draw_text_small(surf, dx + 12, dy + 26,
                            CP_TR(cp, "所选显示模式需要重启生效。",
                                      "The selected display mode needs a restart."),
                            PXE_COL_BLACK);
        char mode_line[48];
        snprintf(mode_line, sizeof(mode_line),
                 cp->zh ? "%d x %d, %d位色深" : "%d x %d, %d-bit",
                 cp->pending_w, cp->pending_h, cp->pending_bpp);
        pxe_draw_text_small(surf, dx + 12, dy + 42, mode_line, PXE_COL_DARK_BLUE);
        pxe_draw_text_small(surf, dx + 12, dy + 56,
                            CP_TR(cp, "立即重启？取消将保持当前模式。",
                                      "Restart now? Cancel keeps the current mode."),
                            PXE_COL_DARK_GRAY);
        pxe_draw_button(surf, dx + 50, dy + 76, 86, 22, CP_TR(cp, "立即重启", "Restart"), 0, 1);
        pxe_draw_button(surf, dx + 164, dy + 76, 86, 22, CP_TR(cp, "取消", "Cancel"), 0, 1);
    }
}

static void start_apply_mode(cpanel_general_t* cp) {
    if (cp->sel_res < 0 || cp->sel_res >= cp->res_count) {
        pxe_beep();
        snprintf(cp->notice, sizeof(cp->notice), "No valid resolution selected.");
        return;
    }
    int tw = (int)cp->res_w[cp->sel_res];
    int th = (int)cp->res_h[cp->sel_res];
    int tb = k_bpps[cp->sel_bpp];
    int thz = (cp->sel_hz >= 0 && cp->sel_hz < cp->hz_count)
              ? (int)cp->hz_vals[cp->sel_hz] : 60;
    if (!mode_supported(cp, cp->sel_res, cp->sel_bpp)) {
        pxe_beep();
        snprintf(cp->notice, sizeof(cp->notice), "Unsupported mode / VRAM limit.");
        return;
    }
    if (tw == cp->info.screen_w && th == cp->info.screen_h &&
        tb == cp->info.screen_bpp && thz == cp->caps.current_refresh_hz) {
        snprintf(cp->notice, sizeof(cp->notice), "Already using this display mode.");
        return;
    }
    cp->prev_w = cp->info.screen_w;
    cp->prev_h = cp->info.screen_h;
    cp->prev_bpp = cp->info.screen_bpp;
    cp->prev_hz = cp->caps.current_refresh_hz > 0 ? cp->caps.current_refresh_hz : 60;
    cp->pending_reboot = 0;
    int mode_result = pxe_display_apply_mode_ex(tw, th, tb, thz);
    if (mode_result == 0) {
        cp->revert_sec = 15;
        cp->revert_start_ns = pxe_get_time_ns();
        cpanel_general_sync(cp);
        snprintf(cp->notice, sizeof(cp->notice),
                 CP_TR(cp, "请点击“保留更改”确认显示模式。", "Click Keep (OK) to confirm mode."));
    } else if (mode_result > 0) {
        cp->pending_reboot = 1;
        cp->pending_w = tw;
        cp->pending_h = th;
        cp->pending_bpp = tb;
        cp->pending_hz = thz;
        cp->revert_sec = 15;
        cp->revert_start_ns = pxe_get_time_ns();
        snprintf(cp->notice, sizeof(cp->notice),
                 CP_TR(cp, "需要重启生效，请点击“保留更改”。",
                           "Restart required. Click Keep to confirm."));
    } else {
        pxe_beep();
        snprintf(cp->notice, sizeof(cp->notice),
                 CP_TR(cp, "显示模式切换被拒绝。", "Display mode switch rejected."));
    }
}

void cpanel_general_discard(cpanel_general_t* cp) {
    if (!cp) return;
    cp->restart_confirm = 0;
    cp->pending_reboot = 0;
    cp->revert_sec = 0;
    if (cp->prev_w >= 640 && cp->prev_h >= 480) {
        (void)pxe_display_apply_mode_ex(cp->prev_w, cp->prev_h, cp->prev_bpp,
                                        cp->prev_hz > 0 ? cp->prev_hz : 60);
    }
    cpanel_general_sync(cp);
}

static void confirm_restart_mode(cpanel_general_t* cp) {
    if (!cp || !cp->pending_reboot) return;
    int width = cp->pending_w;
    int height = cp->pending_h;
    int bpp = cp->pending_bpp;
    int hz = cp->pending_hz > 0 ? cp->pending_hz : 60;
    cp->restart_confirm = 0;
    if (pxe_display_set_mode_ex(width, height, bpp, hz) != 0 ||
        pxe_system_reboot() != 0) {
        pxe_beep();
        cpanel_general_discard(cp);
        snprintf(cp->notice, sizeof(cp->notice),
                 "Restart failed; current display mode was restored.");
    }
}

void cpanel_general_init(cpanel_general_t* g) {
    memset(g, 0, sizeof(*g));
    cpanel_general_sync(g);
    snprintf(g->wp_path, sizeof(g->wp_path), "%c:\\WALLPAPER.BMP",
             g->info.system_drive ? g->info.system_drive : 'C');
    g->wp_len = (int)strlen(g->wp_path);
}

void cpanel_general_redraw(cpanel_general_t* g) {
    int old_w = g->info.screen_w;
    int old_h = g->info.screen_h;
    int old_bpp = g->info.screen_bpp;
    int old_hz = g->caps.current_refresh_hz;
    int old_sel_res = g->sel_res;
    int old_sel_bpp = g->sel_bpp;
    int old_sel_hz_val = (g->sel_hz >= 0 && g->sel_hz < g->hz_count)
                         ? (int)g->hz_vals[g->sel_hz] : 60;
    int old_scroll = g->res_scroll;
    cpanel_general_sync(g);
    if (g->info.screen_w == old_w &&
        g->info.screen_h == old_h &&
        g->info.screen_bpp == old_bpp &&
        g->caps.current_refresh_hz == old_hz &&
        old_sel_res >= 0 && old_sel_res < g->res_count) {
        g->sel_res = old_sel_res;
        rebuild_hz_list(g, old_sel_hz_val);
        if (mode_supported(g, g->sel_res, old_sel_bpp)) {
            g->sel_bpp = old_sel_bpp;
        }
        g->res_scroll = old_scroll;
        clamp_res_scroll(g);
    }
}

int cpanel_general_tick(cpanel_general_t* g) {
    int dirty = 0;

    /* Strict 1-second monotonic countdown using pxe_get_time_ns() */
    if (g->revert_sec > 0) {
        uint64_t now_ns = pxe_get_time_ns();
        uint64_t elapsed_sec = (now_ns >= g->revert_start_ns)
                                   ? ((now_ns - g->revert_start_ns) / 1000000000ULL)
                                   : 0ULL;
        int remain = 15 - (int)elapsed_sec;
        if (remain < 0) remain = 0;
        if (remain != g->revert_sec) {
            g->revert_sec = remain;
            if (g->revert_sec <= 0) {
                g->revert_sec = 0;
                g->pending_reboot = 0;
                g->restart_confirm = 0;
                pxe_display_apply_mode_ex(g->prev_w, g->prev_h, g->prev_bpp,
                                          g->prev_hz > 0 ? g->prev_hz : 60);
                cpanel_general_sync(g);
                snprintf(g->notice, sizeof(g->notice),
                         CP_TR(g, "已自动还原显示模式。", "Reverted display mode."));
            }
            dirty = 1;
        }
    }

    if (!g->drag_vol && sync_volume_from_sysinfo(g)) {
        dirty = 1;
    }
    return dirty;
}

int cpanel_general_event(cpanel_general_t* g, const pxe_event_t* ev,
                         const pxe_win_surface_t* surf, int win_id) {
    int mx = ev->x, my = ev->y;

    if (ev->type == PXE_EV_MOUSE_MOVE && (ev->buttons & PXE_BTN_LEFT)) {
        int dirty = 0;
        if (g->drag_mouse) {
            int val = ((ev->x - 126) / 20) + 1;
            if (val < 1) val = 1;
            if (val > 5) val = 5;
            if (val != g->mouse_speed) {
                g->mouse_speed = val;
                pxe_mouse_set_speed(val);
                dirty = 1;
            }
        } else if (g->drag_vol) {
            int vol = cpanel_vol_from_x(ev->x);
            if (vol != g->volume) {
                cpanel_apply_volume(g, vol);
                dirty = 1;
            }
        } else if (g->drag_res_sb && g->res_open && g->res_count > CPANEL_DROPDOWN_VIS) {
            int vis = CPANEL_DROPDOWN_VIS;
            int dh = vis * 18 + 2;
            int track_h = (dh - 2) - 28;
            int thumb_h = (track_h * vis) / g->res_count;
            if (thumb_h < 12) thumb_h = 12;
            if (thumb_h > track_h) thumb_h = track_h;
            int avail = track_h - thumb_h;
            int max_sc = g->res_count - vis;
            if (avail > 0 && max_sc > 0) {
                int dy_drag = ev->y - g->res_sb_drag_y;
                int half = (dy_drag >= 0) ? (avail / 2) : -(avail / 2);
                int next_off = g->res_sb_drag_off + (dy_drag * max_sc + half) / avail;
                if (next_off < 0) next_off = 0;
                if (next_off > max_sc) next_off = max_sc;
                if (next_off != g->res_scroll) {
                    g->res_scroll = next_off;
                    dirty = 1;
                }
            }
        }
        return dirty;
    }

    if (ev->type == PXE_EV_MOUSE_UP) {
        int dirty = 0;
        if (g->drag_mouse) {
            g->drag_mouse = 0;
            pxe_settings_save();
            dirty = 1;
        }
        if (g->drag_vol) {
            g->drag_vol = 0;
            pxe_settings_save();
            dirty = 1;
        }
        if (g->drag_res_sb) {
            g->drag_res_sb = 0;
            dirty = 1;
        }
        return dirty;
    }

    if (ev->type == PXE_EV_KEY_DOWN && g->restart_confirm) {
        if (ev->key == PXE_KEY_ENTER) {
            confirm_restart_mode(g);
        } else if (ev->key == PXE_KEY_ESC) {
            cpanel_general_discard(g);
            snprintf(g->notice, sizeof(g->notice),
                     "Restart cancelled; display mode unchanged.");
        }
        return 1;
    }

    if (ev->type == PXE_EV_KEY_DOWN && g->ntp_modal) {
        if (ev->key == PXE_KEY_ESC) {
            g->ntp_modal = 0;
        } else if (ev->key == PXE_KEY_ENTER) {
            g->ntp_modal = 0;
            ntp_save(g, g->ntp_enabled, g->ntp_edit.text);
        } else {
            (void)cpanel_edit_key(&g->ntp_edit, ev);
        }
        return 1;
    }

    if (ev->type == PXE_EV_KEY_DOWN && g->wp_modal) {
        if (ev->key == PXE_KEY_ESC) {
            g->wp_modal = 0;
        } else if (ev->key == PXE_KEY_ENTER) {
            g->wp_modal = 0;
            int mode = g->info.wallpaper_active ? (int)g->info.wallpaper_mode : 0;
            if (pxe_desktop_set_wallpaper(g->wp_path, mode) == 0) {
                pxe_settings_save();
                cpanel_general_sync(g);
                snprintf(g->notice, sizeof(g->notice), "Wallpaper applied.");
            } else {
                pxe_beep();
                snprintf(g->notice, sizeof(g->notice), "Failed to load wallpaper.");
            }
        } else if (ev->key == PXE_KEY_BACKSPACE) {
            if (g->wp_len > 0) {
                int d = utf8_prev_char_bytes(g->wp_path, g->wp_len);
                g->wp_len -= d;
                g->wp_path[g->wp_len] = '\0';
            }
        } else if (ev->key == PXE_KEY_UTF8 && ev->text[0]) {
            int tl = (int)strlen(ev->text);
            if (g->wp_len + tl < 120) {
                memcpy(g->wp_path + g->wp_len, ev->text, (size_t)tl);
                g->wp_len += tl;
                g->wp_path[g->wp_len] = '\0';
            }
        } else if (ev->key >= 32 && ev->key <= 126 && g->wp_len < 120) {
            g->wp_path[g->wp_len++] = (char)ev->key;
            g->wp_path[g->wp_len] = '\0';
        }
        return 1;
    }

    if (ev->type == PXE_EV_KEY_DOWN && g->res_open) {
        if (ev->key == PXE_KEY_ESC || ev->key == PXE_KEY_ENTER) {
            g->res_open = 0;
            g->drag_res_sb = 0;
        } else if (ev->key == PXE_KEY_UP && g->sel_res > 0) {
            int prev_hz_val = (g->sel_hz >= 0 && g->sel_hz < g->hz_count)
                              ? (int)g->hz_vals[g->sel_hz] : 60;
            g->sel_res--;
            if (g->sel_res < g->res_scroll) g->res_scroll = g->sel_res;
            rebuild_hz_list(g, prev_hz_val);
            if (!mode_supported(g, g->sel_res, g->sel_bpp)) {
                for (int b = 0; b < 4; b++) {
                    if (mode_supported(g, g->sel_res, b)) {
                        g->sel_bpp = b;
                        break;
                    }
                }
            }
        } else if (ev->key == PXE_KEY_DOWN && g->sel_res + 1 < g->res_count) {
            int prev_hz_val = (g->sel_hz >= 0 && g->sel_hz < g->hz_count)
                              ? (int)g->hz_vals[g->sel_hz] : 60;
            g->sel_res++;
            if (g->sel_res >= g->res_scroll + CPANEL_DROPDOWN_VIS) {
                g->res_scroll = g->sel_res - CPANEL_DROPDOWN_VIS + 1;
            }
            rebuild_hz_list(g, prev_hz_val);
            if (!mode_supported(g, g->sel_res, g->sel_bpp)) {
                for (int b = 0; b < 4; b++) {
                    if (mode_supported(g, g->sel_res, b)) {
                        g->sel_bpp = b;
                        break;
                    }
                }
            }
        }
        return 1;
    }

    if (ev->type == PXE_EV_KEY_DOWN) {
        if (g->content_h > g->view_h && !g->bpp_open && !g->hz_open) {
            int page = g->view_h > 60 ? (g->view_h - 40) : 40;
            int max_scroll = g->content_h - g->view_h;
            int ns = g->scroll_y;
            if (ev->key == PXE_KEY_PGUP) ns -= page;
            else if (ev->key == PXE_KEY_PGDN) ns += page;
            else if (ev->key == PXE_KEY_HOME) ns = 0;
            else if (ev->key == PXE_KEY_END) ns = max_scroll;
            else return 0;
            if (ns < 0) ns = 0;
            if (ns > max_scroll) ns = max_scroll;
            if (ns != g->scroll_y) {
                g->scroll_y = ns;
                return 1;
            }
        }
        return 0;
    }

    if (ev->type == PXE_EV_MOUSE_WHEEL && ev->arg0 != 0) {
        int dirty = 0;
        int handled = 0;
        if (g->res_open && g->res_count > 0) {
            g->res_scroll -= ev->arg0;
            int max_scroll = g->res_count - CPANEL_DROPDOWN_VIS;
            if (max_scroll < 0) max_scroll = 0;
            if (g->res_scroll < 0) g->res_scroll = 0;
            if (g->res_scroll > max_scroll) g->res_scroll = max_scroll;
            handled = 1;
            dirty = 1;
        } else if (pxe_point_in_rect(ev->x, ev->y, 124, 33, 104, 20)) {
            int step = (ev->arg0 > 0) ? 5 : -5;
            cpanel_apply_volume(g, g->volume + step);
            pxe_settings_save();
            handled = 1;
            dirty = 1;
        } else if (pxe_point_in_rect(ev->x, ev->y, 126, 58, 204, 20) &&
                   g->res_count > 0) {
            int prev_hz_val = (g->sel_hz >= 0 && g->sel_hz < g->hz_count)
                              ? (int)g->hz_vals[g->sel_hz] : 60;
            g->sel_res -= ev->arg0;
            if (g->sel_res < 0) g->sel_res = 0;
            if (g->sel_res >= g->res_count) g->sel_res = g->res_count - 1;
            rebuild_hz_list(g, prev_hz_val);
            handled = 1;
            dirty = 1;
        } else if (pxe_point_in_rect(ev->x, ev->y, 126, 110, 204, 20) &&
                   g->hz_count > 0) {
            g->sel_hz -= ev->arg0;
            if (g->sel_hz < 0) g->sel_hz = 0;
            if (g->sel_hz >= g->hz_count) g->sel_hz = g->hz_count - 1;
            handled = 1;
            dirty = 1;
        }
        if (!handled && g->content_h > g->view_h) {
            int max_scroll = g->content_h - g->view_h;
            int ns = g->scroll_y - ev->arg0 * 24;
            if (ns < 0) ns = 0;
            if (ns > max_scroll) ns = max_scroll;
            if (ns != g->scroll_y) {
                g->scroll_y = ns;
                dirty = 1;
            }
        }
        return dirty;
    }

    if (ev->type != PXE_EV_MOUSE_DOWN || !(ev->buttons & PXE_BTN_LEFT)) {
        return 0;
    }

    if (g->restart_confirm) {
        int dw = 300, dh = 104;
        int dx = (surf->width - dw) / 2;
        int dy = (surf->height - dh) / 2;
        if (pxe_point_in_rect(mx, my, dx + 50, dy + 76, 86, 22)) {
            confirm_restart_mode(g);
        } else if (pxe_point_in_rect(mx, my, dx + 164, dy + 76, 86, 22)) {
            cpanel_general_discard(g);
            snprintf(g->notice, sizeof(g->notice),
                     "Restart cancelled; display mode unchanged.");
        }
        return 1;
    }

    if (g->ntp_modal) {
        int dw = 320, dh = 112;
        int dx = (surf->width - dw) / 2;
        int dy = (surf->height - dh) / 2;
        if (pxe_point_in_rect(mx, my, dx + 64, dy + 80, 84, 22)) {
            g->ntp_modal = 0;
            ntp_save(g, g->ntp_enabled, g->ntp_edit.text);
        } else if (pxe_point_in_rect(mx, my, dx + 172, dy + 80, 84, 22)) {
            g->ntp_modal = 0;
        }
        return 1;
    }

    if (g->wp_modal) {
        int dw = 280, dh = 96;
        int dx = (surf->width - dw) / 2;
        int dy = (surf->height - dh) / 2;
        if (pxe_point_in_rect(mx, my, dx + 54, dy + 66, 72, 22)) {
            g->wp_modal = 0;
            int mode = g->info.wallpaper_active ? (int)g->info.wallpaper_mode : 0;
            if (pxe_desktop_set_wallpaper(g->wp_path, mode) == 0) {
                pxe_settings_save();
                cpanel_general_sync(g);
                snprintf(g->notice, sizeof(g->notice), "Wallpaper applied.");
            } else {
                pxe_beep();
                snprintf(g->notice, sizeof(g->notice), "Failed to load wallpaper.");
            }
        } else if (pxe_point_in_rect(mx, my, dx + 154, dy + 66, 72, 22)) {
            g->wp_modal = 0;
        }
        return 1;
    }

    if (g->res_open) {
        int vis = (g->res_count <= CPANEL_DROPDOWN_VIS)
                  ? g->res_count : CPANEL_DROPDOWN_VIS;
        if (vis < 1) vis = 1;
        int has_sb = (g->res_count > CPANEL_DROPDOWN_VIS);
        int dx = 126, dy = 78, dw = 204, dh = vis * 18 + 2;
        int list_w = has_sb ? (dw - 18) : (dw - 2);
        int sbx = dx + dw - 17;
        int sby = dy + 1;
        int sbw = 16;
        int sbh = dh - 2;
        if (has_sb && pxe_point_in_rect(mx, my, sbx - 1, sby, sbw + 1, sbh)) {
            int max_sc = g->res_count - CPANEL_DROPDOWN_VIS;
            if (max_sc < 1) max_sc = 1;
            int btn_h = 14;
            int track_y = sby + btn_h;
            int track_bot = sby + sbh - btn_h;
            int track_h = track_bot - track_y;
            if (my < track_y) {
                if (g->res_scroll > 0) g->res_scroll--;
            } else if (my >= track_bot) {
                if (g->res_scroll < max_sc) g->res_scroll++;
            } else {
                int thumb_h = (track_h * vis) / g->res_count;
                if (thumb_h < 12) thumb_h = 12;
                if (thumb_h > track_h) thumb_h = track_h;
                int avail = track_h - thumb_h;
                int thumb_y = track_y + ((avail > 0) ? (g->res_scroll * avail) / max_sc : 0);
                if (my >= thumb_y && my < thumb_y + thumb_h) {
                    g->drag_res_sb = 1;
                    g->res_sb_drag_y = my;
                    g->res_sb_drag_off = g->res_scroll;
                } else if (my < thumb_y) {
                    g->res_scroll -= (vis > 1) ? (vis - 1) : 1;
                    if (g->res_scroll < 0) g->res_scroll = 0;
                } else {
                    g->res_scroll += (vis > 1) ? (vis - 1) : 1;
                    if (g->res_scroll > max_sc) g->res_scroll = max_sc;
                }
            }
            return 1;
        }
        if (pxe_point_in_rect(mx, my, dx + 1, dy + 1, list_w, vis * 18)) {
            int row = (my - (dy + 1)) / 18;
            int idx = g->res_scroll + row;
            if (idx >= 0 && idx < g->res_count) {
                int prev_hz_val = (g->sel_hz >= 0 && g->sel_hz < g->hz_count)
                                  ? (int)g->hz_vals[g->sel_hz] : 60;
                g->sel_res = idx;
                rebuild_hz_list(g, prev_hz_val);
                if (!mode_supported(g, g->sel_res, g->sel_bpp)) {
                    for (int b = 0; b < 4; b++) {
                        if (mode_supported(g, g->sel_res, b)) {
                            g->sel_bpp = b;
                            break;
                        }
                    }
                }
            }
        }
        g->res_open = 0;
        g->drag_res_sb = 0;
        return 1;
    }

    if (g->bpp_open) {
        if (pxe_point_in_rect(mx, my, 126, 105, 204, 4 * 18)) {
            int idx = (my - 105) / 18;
            if (idx >= 0 && idx < 4 && mode_supported(g, g->sel_res, idx)) {
                g->sel_bpp = idx;
            }
        }
        g->bpp_open = 0;
        return 1;
    }

    if (g->hz_open) {
        int vis = (g->hz_count > 0) ? g->hz_count : 1;
        if (vis > 8) vis = 8;
        if (pxe_point_in_rect(mx, my, 126, 131, 204, vis * 18)) {
            int idx = (my - 131) / 18;
            if (idx >= 0 && idx < g->hz_count) {
                g->sel_hz = idx;
                if (!mode_supported(g, g->sel_res, g->sel_bpp)) {
                    for (int b = 0; b < 4; b++) {
                        if (mode_supported(g, g->sel_res, b)) {
                            g->sel_bpp = b;
                            break;
                        }
                    }
                }
            }
        }
        g->hz_open = 0;
        return 1;
    }

    /* Mouse speed slider */
    if (pxe_point_in_rect(mx, my, 122, 8, 108, 22)) {
        int val = ((mx - 126) / 20) + 1;
        if (val < 1) val = 1;
        if (val > 5) val = 5;
        g->mouse_speed = val;
        g->drag_mouse = 1;
        pxe_mouse_set_speed(val);
        return 1;
    }

    /* Volume slider */
    if (pxe_point_in_rect(mx, my, 124, 33, 104, 20)) {
        int vol = cpanel_vol_from_x(mx);
        g->drag_vol = 1;
        cpanel_apply_volume(g, vol);
        return 1;
    }

    /* Dropdowns */
    if (pxe_point_in_rect(mx, my, 126, 58, 204, 20)) {
        g->res_open = 1;
        return 1;
    }
    if (pxe_point_in_rect(mx, my, 126, 84, 204, 20)) {
        g->bpp_open = 1;
        return 1;
    }
    if (pxe_point_in_rect(mx, my, 126, 110, 204, 20)) {
        g->hz_open = 1;
        return 1;
    }

    /* Solid background colour arrows (y=138) */
    if (pxe_point_in_rect(mx, my, 126, 138, 22, 20)) {
        int cur = bg_preset_find(g->desktop_color);
        int next = (cur < 0) ? (CPANEL_BG_PRESET_COUNT - 1)
                             : (cur + CPANEL_BG_PRESET_COUNT - 1) % CPANEL_BG_PRESET_COUNT;
        g->desktop_color = k_bg_presets[next];
        g->color_preset = next;
        pxe_desktop_set_color(g->desktop_color);
        pxe_settings_save();
        snprintf(g->notice, sizeof(g->notice),
                 CP_TR(g, "纯色背景已更新。", "Background colour updated."));
        return 1;
    }
    if (pxe_point_in_rect(mx, my, 308, 138, 22, 20)) {
        int cur = bg_preset_find(g->desktop_color);
        int next = (cur < 0) ? 0 : (cur + 1) % CPANEL_BG_PRESET_COUNT;
        g->desktop_color = k_bg_presets[next];
        g->color_preset = next;
        pxe_desktop_set_color(g->desktop_color);
        pxe_settings_save();
        snprintf(g->notice, sizeof(g->notice),
                 CP_TR(g, "纯色背景已更新。", "Background colour updated."));
        return 1;
    }

    int dirty = 0;

    /* Wallpaper row (y=166) */
    if (g->info.wallpaper_active) {
        if (pxe_point_in_rect(mx, my, 96, 166, 34, 20)) {
            pxe_desktop_set_wallpaper_mode(0);
            pxe_settings_save();
            cpanel_general_sync(g);
            snprintf(g->notice, sizeof(g->notice), "Wallpaper mode: Fill.");
            dirty = 1;
        } else if (pxe_point_in_rect(mx, my, 132, 166, 32, 20)) {
            pxe_desktop_set_wallpaper_mode(1);
            pxe_settings_save();
            cpanel_general_sync(g);
            snprintf(g->notice, sizeof(g->notice), "Wallpaper mode: Fit.");
            dirty = 1;
        } else if (pxe_point_in_rect(mx, my, 166, 166, 40, 20)) {
            pxe_desktop_set_wallpaper_mode(2);
            pxe_settings_save();
            cpanel_general_sync(g);
            snprintf(g->notice, sizeof(g->notice), "Wallpaper mode: Stretch.");
            dirty = 1;
        } else if (pxe_point_in_rect(mx, my, 208, 166, 34, 20)) {
            pxe_desktop_set_wallpaper_mode(3);
            pxe_settings_save();
            cpanel_general_sync(g);
            snprintf(g->notice, sizeof(g->notice), "Wallpaper mode: Tile.");
            dirty = 1;
        } else if (pxe_point_in_rect(mx, my, 244, 166, 40, 20)) {
            pxe_desktop_set_wallpaper_mode(4);
            pxe_settings_save();
            cpanel_general_sync(g);
            snprintf(g->notice, sizeof(g->notice), "Wallpaper mode: Center.");
            dirty = 1;
        } else if (pxe_point_in_rect(mx, my, 286, 166, 30, 20)) {
            pxe_desktop_clear_wallpaper();
            pxe_settings_save();
            cpanel_general_sync(g);
            snprintf(g->notice, sizeof(g->notice), "Wallpaper cleared.");
            dirty = 1;
        } else if (pxe_point_in_rect(mx, my, 318, 166, 34, 20)) {
            g->wp_modal = 1;
            dirty = 1;
        }
    } else if (pxe_point_in_rect(mx, my, 270, 166, 80, 20)) {
        g->wp_modal = 1;
        dirty = 1;
    }

    /* Default appearance and clock options (y=194) */
    if (pxe_point_in_rect(mx, my, 96, 194, 102, 20)) {
        if (pxe_desktop_restore_default_wallpaper() == 0) {
            pxe_settings_save();
            cpanel_general_sync(g);
            snprintf(g->notice, sizeof(g->notice),
                     "Default wallpaper restored.");
        } else {
            pxe_beep();
            snprintf(g->notice, sizeof(g->notice),
                     "Failed to restore default wallpaper.");
        }
        return 1;
    }
    if (pxe_point_in_rect(mx, my, 204, 194, 56, 20)) {
        pxe_clock_set_options(!g->info.clock_show_date,
                              g->info.clock_show_seconds);
        pxe_settings_save();
        cpanel_general_sync(g);
        return 1;
    }
    if (pxe_point_in_rect(mx, my, 264, 194, 74, 20)) {
        pxe_clock_set_options(g->info.clock_show_date,
                              !g->info.clock_show_seconds);
        pxe_settings_save();
        cpanel_general_sync(g);
        return 1;
    }

    /* Language selector (y=220) */
    if (pxe_point_in_rect(mx, my, 126, 220, 88, 20)) {
        pxe_set_language(PXE_LANG_ZH);
        pxe_settings_save();
        cpanel_general_sync(g);
        pxe_win_set_title(win_id, "控制面板");
        snprintf(g->notice, sizeof(g->notice), "界面语言已切换为简体中文。");
        return 1;
    }
    if (pxe_point_in_rect(mx, my, 222, 220, 88, 20)) {
        pxe_set_language(PXE_LANG_EN);
        pxe_settings_save();
        cpanel_general_sync(g);
        pxe_win_set_title(win_id, "Control Panel");
        snprintf(g->notice, sizeof(g->notice), "UI language set to English.");
        return 1;
    }

    /* Timezone selector (y=246) */
    if (pxe_point_in_rect(mx, my, 126, 246, 22, 20)) {
        g->tz_index = (g->tz_index + CPANEL_TZ_COUNT - 1) % CPANEL_TZ_COUNT;
        if (pxe_time_set_timezone(k_tz_names[g->tz_index]) == 0) {
            pxe_settings_save();
            snprintf(g->notice, sizeof(g->notice),
                     CP_TR(g, "时区已设置为 %s。", "Timezone set to %s."),
                     k_tz_names[g->tz_index]);
        } else {
            pxe_beep();
            snprintf(g->notice, sizeof(g->notice),
                     CP_TR(g, "时区设置失败。", "Failed to set timezone."));
        }
        return 1;
    }
    if (pxe_point_in_rect(mx, my, 308, 246, 22, 20)) {
        g->tz_index = (g->tz_index + 1) % CPANEL_TZ_COUNT;
        if (pxe_time_set_timezone(k_tz_names[g->tz_index]) == 0) {
            pxe_settings_save();
            snprintf(g->notice, sizeof(g->notice),
                     CP_TR(g, "时区已设置为 %s。", "Timezone set to %s."),
                     k_tz_names[g->tz_index]);
        } else {
            pxe_beep();
            snprintf(g->notice, sizeof(g->notice),
                     CP_TR(g, "时区设置失败。", "Failed to set timezone."));
        }
        return 1;
    }

    /* SNTP controls (y=274) */
    if (pxe_point_in_rect(mx, my, 126, 274, 76, 20)) {
        ntp_save(g, !g->ntp_enabled, g->ntp_servers);
        return 1;
    }
    if (pxe_point_in_rect(mx, my, 206, 274, 124, 20)) {
        g->ntp_modal = 1;
        g->scroll_y = 0;
        cpanel_edit_init(&g->ntp_edit, g->ntp_servers,
                         (int)sizeof(g->ntp_edit.text) - 1);
        return 1;
    }

    /* Bottom actions (y=394) */
    if (g->revert_sec > 0) {
        if (pxe_point_in_rect(mx, my, 188, 394, 156, 24)) {
            g->revert_sec = 0;
            if (g->pending_reboot) {
                g->restart_confirm = 1;
            } else {
                if (pxe_display_set_mode_ex(g->info.screen_w,
                                            g->info.screen_h,
                                            g->info.screen_bpp,
                                            g->caps.current_refresh_hz) == 0) {
                    pxe_settings_save();
                    cpanel_general_sync(g);
                    snprintf(g->notice, sizeof(g->notice),
                             CP_TR(g, "显示模式已确认保存。", "Display mode confirmed."));
                } else {
                    pxe_beep();
                    snprintf(g->notice, sizeof(g->notice),
                             CP_TR(g, "无法持久化保存显示模式。",
                                      "Could not persist the display mode."));
                }
            }
            return 1;
        }
    } else {
        if (pxe_point_in_rect(mx, my, 10, 394, 108, 24)) {
            start_apply_mode(g);
            return 1;
        } else if (pxe_point_in_rect(mx, my, 126, 394, 108, 24)) {
            if (pxe_settings_save() == 0) {
                snprintf(g->notice, sizeof(g->notice),
                         CP_TR(g, "已保存设置到 .pse 文件。", "Saved settings to .pse."));
            } else {
                pxe_beep();
                snprintf(g->notice, sizeof(g->notice),
                         CP_TR(g, "保存失败 (当前介质只读?)。", "Save failed (read-only medium?)."));
            }
            return 1;
        } else if (pxe_point_in_rect(mx, my, 242, 394, 108, 24)) {
            int tw = (g->sel_res >= 0 && g->sel_res < g->res_count)
                     ? (int)g->res_w[g->sel_res] : g->info.screen_w;
            int th = (g->sel_res >= 0 && g->sel_res < g->res_count)
                     ? (int)g->res_h[g->sel_res] : g->info.screen_h;
            int tb = k_bpps[g->sel_bpp];
            int thz = (g->sel_hz >= 0 && g->sel_hz < g->hz_count)
                      ? (int)g->hz_vals[g->sel_hz] : 60;
            if (tw != g->info.screen_w || th != g->info.screen_h ||
                tb != g->info.screen_bpp || thz != g->caps.current_refresh_hz) {
                start_apply_mode(g);
            } else {
                pxe_desktop_set_color(g->desktop_color);
                pxe_mouse_set_speed(g->mouse_speed);
                pxe_settings_save();
                g->want_close = 1;
            }
            return 1;
        }
    }

    return dirty;
}
