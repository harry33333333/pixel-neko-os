/*
 * Pixel Neko OS — Control Panel "Personalization" page (Phase 4, §5.6/§5.7)
 *
 * Theme cards with live thumbnails, desktop background, visual effects,
 * glass colour/opacity, font smoothing sample, system sound + previews,
 * save / save-as / delete / restore-default, read-only media guard, unsaved
 * change interception and double-click .pth application.
 */
#include "cpanel_internal.h"
#include <pxe/file_dialog.h>

#define CPTH_TR(t, zh_s, en_s) ((t)->zh ? (zh_s) : (en_s))

/* ---------------------------------------------------------------------- */
/* Layout constants (content coordinates; window width is fixed at 480)    */
/* ---------------------------------------------------------------------- */
#define TH_M              8
#define TH_LABEL_X        8
#define TH_CTRL_X         88
#define TH_CARD_W         96
#define TH_CARD_H         60
#define TH_CARD_FRAME_W   100
#define TH_CARD_FRAME_H   64
#define TH_CARD_STRIDE_X  112
#define TH_CARD_STRIDE_Y  86
#define TH_CARDS_PER_ROW  4
#define TH_CARDS_TOP      26
#define TH_BG_H           106
#define TH_VISUAL_H       100
#define TH_SOUND_H        106
#define TH_ACTIONS_H      44

/* Desktop background presets (12 solid colours, §5.6) */
#define TH_BG_PRESET_COUNT 12
static const uint32_t k_bg_presets[TH_BG_PRESET_COUNT] = {
    0xA8A8A8u, 0x5A7FA8u, 0x6E8F6Eu, 0x8F7A5Au, 0x7D6A9Au, 0xA86A7Au,
    0x4A6F78u, 0x2E3440u, 0xC8C0B0u, 0x3C3C3Cu, 0x8FA8C8u, 0xB8A0C8u
};
/* Glass colour presets (8) */
#define TH_GLASS_PRESET_COUNT 8
static const uint32_t k_glass_presets[TH_GLASS_PRESET_COUNT] = {
    0xF4EEF8u, 0xE8F0FAu, 0xF2F6EEu, 0xFAF0E6u,
    0xEEF4FCu, 0xF6EEF6u, 0xE4ECF4u, 0xE8E8ECu
};
static const uint8_t k_font_aa_order[4] = {
    PXE_FONT_AA_BITMAP, PXE_FONT_AA_GRAYSCALE,
    PXE_FONT_AA_CLEARTYPE_RGB, PXE_FONT_AA_CLEARTYPE_BGR
};

static void th_apply_arg_now(cpanel_theme_t* t, const char* path);

typedef struct {
    int cards_top;
    int cards_rows;
    int cards_bottom;
    int bg_y;
    int visual_y;
    int sound_y;
    int actions_y;
    int total_h;
    int card_count;
} theme_layout_t;

/* ---------------------------------------------------------------------- */
/* Small helpers                                                           */
/* ---------------------------------------------------------------------- */
static char th_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int th_ieq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (th_upper(*a) != th_upper(*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void th_strlcpy(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        while (i + 1 < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void th_set_notice(cpanel_theme_t* t, int kind, const char* msg) {
    th_strlcpy(t->notice, sizeof(t->notice), msg ? msg : "");
    t->notice_kind = kind;
    t->top_banner = 0;
}

static void th_set_banner(cpanel_theme_t* t, int kind, const char* msg) {
    th_strlcpy(t->notice, sizeof(t->notice), msg ? msg : "");
    t->notice_kind = kind;
    t->top_banner = 1;
}

static void th_edit_init(cp_theme_edit_t* e, const char* text, int cap) {
    memset(e, 0, sizeof(*e));
    if (cap > CP_THEME_EDIT_MAX - 1) cap = CP_THEME_EDIT_MAX - 1;
    if (cap < 1) cap = 1;
    e->cap = cap;
    int n = text ? (int)strlen(text) : 0;
    if (n > cap) n = cap;
    if (n > 0 && text) memcpy(e->text, text, (size_t)n);
    e->text[n] = '\0';
    e->len = n;
    e->cursor = n;
}

static int th_edit_insert(cp_theme_edit_t* e, const char* data, int n) {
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

static int th_edit_key(cp_theme_edit_t* e, const pxe_event_t* ev) {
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
        return th_edit_insert(e, ev->text, tl);
    }
    if (key >= 32 && key <= 126) {
        char ch = (char)key;
        return th_edit_insert(e, &ch, 1);
    }
    return 0;
}

/* Draws a label clipped to max_w pixels at the current text size. */
static void th_text_clip(const pxe_win_surface_t* surf, int x, int y, int max_w,
                         const char* text, uint32_t fg, int small) {
    if (max_w <= 0) return;
    cpanel_draw_text_clipped(surf, x, y, max_w, text ? text : "", fg, small);
}

/* Draws a bitmap (non-antialiased) text sample for the "bitmap" AA option. */
static void th_draw_bitmap_sample(const pxe_win_surface_t* surf, int x, int y,
                                  const char* text, uint32_t fg) {
    int cx = x;
    const char* p = text;
    while (*p) {
        const char* prev = p;
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        pxe_draw_codepoint(surf, cx, y, cp, fg);
        cx += (cp < 0x80u) ? 8 : 16;
        (void)prev;
    }
}

static uint32_t th_blend(uint32_t dst, uint32_t src, uint32_t a) {
    if (a == 0u) return dst & 0x00FFFFFFu;
    if (a >= 255u) return src & 0x00FFFFFFu;
    uint32_t ia = 255u - a;
    uint32_t r = (((src >> 16) & 0xFFu) * a + ((dst >> 16) & 0xFFu) * ia + 127u) / 255u;
    uint32_t g = (((src >> 8) & 0xFFu) * a + ((dst >> 8) & 0xFFu) * ia + 127u) / 255u;
    uint32_t b = ((src & 0xFFu) * a + (dst & 0xFFu) * ia + 127u) / 255u;
    return (r << 16) | (g << 8) | b;
}

/* ---------------------------------------------------------------------- */
/* State synchronisation                                                   */
/* ---------------------------------------------------------------------- */
static void th_sync_sysinfo(cpanel_theme_t* t) {
    memset(&t->info, 0, sizeof(t->info));
    if (pxe_sys_get_basic_info(&t->info) != 0) {
        memset(&t->info, 0, sizeof(t->info));
        t->info.ui_lang = (uint8_t)(t->zh ? PXE_LANG_ZH : PXE_LANG_EN);
    }
    t->zh = (t->info.ui_lang != PXE_LANG_EN);
    if (t->info.boot_mode == 2 && t->info.system_drive) {
        t->drive = t->info.system_drive;
    } else if (t->info.cdrom_drive) {
        t->drive = t->info.cdrom_drive;
    } else if (t->info.system_drive) {
        t->drive = t->info.system_drive;
    } else {
        t->drive = 'C';
    }
    t->pref_tier = t->info.ui_theme_pref;
    t->active_tier = t->info.ui_theme_active;
    if (t->info.gfx_backend[0]) {
        th_strlcpy(t->gpu_name, sizeof(t->gpu_name), t->info.gfx_backend);
    } else {
        th_strlcpy(t->gpu_name, sizeof(t->gpu_name), "Unknown");
    }

    int readonly = (t->info.settings_writable == 0) ||
                   (t->info.boot_mode != 2); /* only a writable local install saves */
    pxe_drive_info_t drives[26];
    int dn = pxe_get_drives(drives, 26);
    for (int i = 0; i < dn; i++) {
        if (drives[i].letter == t->drive) {
            if (drives[i].is_readonly || !drives[i].present) readonly = 1;
            break;
        }
    }
    t->readonly = readonly;
}

static void th_invalidate_thumbs(cpanel_theme_t* t) {
    for (int i = 0; i < CP_THEME_THUMB_SLOTS; i++) t->thumb_key[i] = 0u;
}

static void th_rescan(cpanel_theme_t* t) {
    if (!t->entries) return;
    memset(t->entries, 0, sizeof(pxe_theme_entry_t) * CP_THEME_MAX_ENTRIES);
    t->entry_count = pxe_theme_scan(t->drive, t->entries, CP_THEME_MAX_ENTRIES);
    if (t->entry_count < 0) t->entry_count = 0;
    th_invalidate_thumbs(t);
}

static int th_find_entry_by_path(const cpanel_theme_t* t, const char* path) {
    if (!path || !path[0]) return -1;
    for (int i = 0; i < t->entry_count; i++) {
        if (th_ieq(t->entries[i].path, path)) return i;
    }
    return -1;
}

static void th_set_base_from_entry(cpanel_theme_t* t, int idx) {
    t->base_selected = idx;
    if (idx >= 0 && idx < t->entry_count) {
        const pxe_theme_entry_t* e = &t->entries[idx];
        th_strlcpy(t->base_name, sizeof(t->base_name), e->name);
        th_strlcpy(t->base_path, sizeof(t->base_path), e->path);
        t->based_user = (e->kind == PXE_THEME_ITEM_USER) ? 1 : 0;
        t->based_builtin = (e->kind == PXE_THEME_ITEM_BUILTIN) ? 1 : 0;
    } else {
        th_strlcpy(t->base_name, sizeof(t->base_name), t->desc.theme_name);
        t->base_path[0] = '\0';
        t->based_user = 0;
        t->based_builtin = 0;
    }
}

/* Pulls the current live theme from the kernel and clears the edit state. */
static void th_sync_current(cpanel_theme_t* t) {
    th_sync_sysinfo(t);
    pxe_theme_desc_t cur;
    char path[PXE_THEME_PATH_MAX];
    memset(&cur, 0, sizeof(cur));
    path[0] = '\0';
    if (pxe_theme_get_current(&cur, path, sizeof(path)) == PXE_THEME_RC_OK &&
        cur.size == (uint16_t)sizeof(pxe_theme_desc_t)) {
        t->desc = cur;
    } else {
        /* Fallback: memory descriptor of the active tier. */
        int bidx = (t->active_tier == PXE_THEME_TIER_NEKO_CRYSTAL) ? 0 :
                   (t->active_tier == PXE_THEME_TIER_CLASSIC) ? 2 : 1;
        pxe_theme_builtin_desc(bidx, t->drive, &t->desc);
        path[0] = '\0';
    }
    t->saved = t->desc;
    t->dirty = 0;
    t->session_active = 0;
    int idx = th_find_entry_by_path(t, path);
    if (idx < 0 && path[0]) {
        for (int i = 0; i < t->entry_count; i++) {
            if (t->entries[i].valid && t->entries[i].kind != PXE_THEME_ITEM_BROKEN &&
                th_ieq(t->entries[i].desc.theme_name, t->desc.theme_name)) {
                idx = i;
                break;
            }
        }
    }
    th_set_base_from_entry(t, idx);
    t->selected = idx;
}

/* ---------------------------------------------------------------------- */
/* Preview session management                                             */
/* ---------------------------------------------------------------------- */
static void th_show_crystal_modal(cpanel_theme_t* t) {
    t->modal = CP_THEME_MODAL_CRYSTAL;
}

static int th_handle_ctl_rc(cpanel_theme_t* t, int rc, int quiet) {
    th_sync_sysinfo(t);
    if (rc == PXE_THEME_RC_OK) return 1;
    if (rc == PXE_THEME_RC_CRYSTAL_UNAVAILABLE) {
        th_show_crystal_modal(t);
        return 1;
    }
    if (rc == PXE_THEME_RC_READONLY_FALLBACK) {
        if (!quiet) {
            th_set_notice(t, 0, CPTH_TR(t, "只读介质：主题仅在本次会话生效。",
                                           "Read-only media: applied for this session only."));
        }
        return 1;
    }
    if (!quiet) th_set_notice(t, 2, pxe_theme_rc_text(rc, t->zh));
    return 0;
}

/* Sends the edited descriptor to the kernel preview session. */
static void th_preview_push(cpanel_theme_t* t) {
    if (!t->dirty) return;
    if (!t->session_active) {
        int rc = pxe_theme_ctl(PXE_THEME_PREVIEW_BEGIN, (const pxe_theme_desc_t*)0,
                               (const char*)0);
        if (rc == PXE_THEME_RC_OK) {
            t->session_active = 1;
        } else if (rc == PXE_THEME_RC_ERR_BUSY) {
            th_set_notice(t, 2, CPTH_TR(t, "另一个程序正在修改主题，无法实时预览。",
                                           "Another program is editing the theme; preview unavailable."));
            return;
        } else if (rc != PXE_THEME_RC_ERR_BUSY) {
            /* READONLY_FALLBACK / other: still attempt PREVIEW_SET below. */
            t->session_active = 1;
        }
    }
    const char* path = t->based_user ? t->base_path : (const char*)0;
    int rc = pxe_theme_ctl(PXE_THEME_PREVIEW_SET, &t->desc, path);
    (void)th_handle_ctl_rc(t, rc, 0);
}

/* Recomputes the dirty flag; starts/ends the preview session accordingly.
 * On read-only / Live media, edits are committed directly in memory so they
 * persist for the session instead of reverting when Control Panel closes. */
static void th_mark_changed(cpanel_theme_t* t) {
    if (t->readonly) {
        if (t->session_active) {
            (void)pxe_theme_ctl(PXE_THEME_REVERT, (const pxe_theme_desc_t*)0, (const char*)0);
            t->session_active = 0;
        }
        int rc = pxe_theme_ctl(PXE_THEME_APPLY, &t->desc, "");
        t->saved = t->desc;
        t->dirty = 0;
        t->selected = -1;
        t->base_selected = -1;
        t->base_path[0] = '\0';
        t->based_user = 0;
        t->based_builtin = 0;
        (void)th_handle_ctl_rc(t, rc, 0);
        pxe_ui_theme_invalidate();
        return;
    }
    int now_dirty = (memcmp(&t->desc, &t->saved, sizeof(t->desc)) != 0);
    if (now_dirty) {
        t->dirty = 1;
        t->selected = t->entry_count; /* virtual "[未保存的主题 ●]" card */
        th_preview_push(t);
        pxe_ui_theme_invalidate();
        return;
    }
    /* Back to the saved state: end the preview session cleanly. */
    if (t->session_active) {
        int rc = pxe_theme_ctl(PXE_THEME_REVERT, (const pxe_theme_desc_t*)0,
                               (const char*)0);
        t->session_active = 0;
        if (rc != PXE_THEME_RC_OK && rc != PXE_THEME_RC_ERR_NO_SESSION) {
            th_set_notice(t, 2, pxe_theme_rc_text(rc, t->zh));
        }
    }
    t->dirty = 0;
    t->selected = t->base_selected;
    th_sync_sysinfo(t);
    pxe_ui_theme_invalidate();
}

/* Issues THEME_REVERT and resets the page to the last committed theme. */
static void th_discard_changes(cpanel_theme_t* t) {
    if (t->session_active) {
        (void)pxe_theme_ctl(PXE_THEME_REVERT, (const pxe_theme_desc_t*)0, (const char*)0);
        t->session_active = 0;
    }
    th_sync_sysinfo(t);
    th_rescan(t);
    th_sync_current(t);
}

/* ---------------------------------------------------------------------- */
/* Actions                                                                 */
/* ---------------------------------------------------------------------- */
static void th_apply_entry(cpanel_theme_t* t, int idx) {
    if (idx < 0 || idx >= t->entry_count) return;
    const pxe_theme_entry_t* e = &t->entries[idx];
    if (e->kind == PXE_THEME_ITEM_BROKEN || !e->valid) {
        t->modal = CP_THEME_MODAL_ERROR;
        th_strlcpy(t->modal_error_title, sizeof(t->modal_error_title),
                   CPTH_TR(t, "主题文件损坏", "Broken theme file"));
        if (e->err.line > 0) {
            snprintf(t->modal_error_msg, sizeof(t->modal_error_msg),
                     CPTH_TR(t, "第 %d 行：%s", "Line %d: %s"),
                     e->err.line, e->err.message[0] ? e->err.message : "parse error");
        } else {
            snprintf(t->modal_error_msg, sizeof(t->modal_error_msg), "%s",
                     e->err.message[0] ? e->err.message : "parse error");
        }
        return;
    }
    if (t->session_active) {
        (void)pxe_theme_ctl(PXE_THEME_REVERT, (const pxe_theme_desc_t*)0, (const char*)0);
        t->session_active = 0;
    }
    pxe_theme_desc_t d = e->desc;
    int rc = pxe_theme_ctl(PXE_THEME_APPLY, &d, e->path);
    pxe_ui_theme_invalidate();
    th_sync_sysinfo(t);
    th_rescan(t);
    th_sync_current(t);
    if (rc == PXE_THEME_RC_OK || rc == PXE_THEME_RC_CRYSTAL_UNAVAILABLE ||
        rc == PXE_THEME_RC_READONLY_FALLBACK) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 CPTH_TR(t, "已应用主题「%s」。", "Applied theme \"%s\"."), e->name);
        th_set_notice(t, 1, msg);
        if (rc == PXE_THEME_RC_CRYSTAL_UNAVAILABLE) th_show_crystal_modal(t);
        else if (rc == PXE_THEME_RC_READONLY_FALLBACK) {
            th_set_notice(t, 0, CPTH_TR(t, "只读介质：主题仅在本次会话生效。",
                                           "Read-only media: applied for this session only."));
        }
    } else {
        th_set_notice(t, 2, pxe_theme_rc_text(rc, t->zh));
    }
}

static void th_apply_builtin(cpanel_theme_t* t, int builtin_index) {
    char dir[PXE_THEME_PATH_MAX];
    char path[PXE_THEME_PATH_MAX];
    pxe_theme_dir(t->drive, dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\%s", dir, pxe_theme_builtin_filename(builtin_index));
    pxe_theme_desc_t d;
    pxe_theme_builtin_desc(builtin_index, t->drive, &d);
    if (t->session_active) {
        (void)pxe_theme_ctl(PXE_THEME_REVERT, (const pxe_theme_desc_t*)0, (const char*)0);
        t->session_active = 0;
    }
    int rc = pxe_theme_ctl(PXE_THEME_APPLY, &d, path);
    th_sync_sysinfo(t);
    th_rescan(t);
    th_sync_current(t);
    if (rc == PXE_THEME_RC_OK || rc == PXE_THEME_RC_READONLY_FALLBACK) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 CPTH_TR(t, "已恢复默认主题「%s」。", "Restored default theme \"%s\"."),
                 pxe_theme_builtin_name(builtin_index, t->zh));
        th_set_notice(t, 1, msg);
    } else if (rc == PXE_THEME_RC_CRYSTAL_UNAVAILABLE) {
        th_show_crystal_modal(t);
    } else {
        th_set_notice(t, 2, pxe_theme_rc_text(rc, t->zh));
    }
}

/* Persists `t->desc` to `path` and commits it as the current theme. */
static int th_save_and_commit(cpanel_theme_t* t, const char* path, const char* name) {
    if (t->readonly) {
        th_set_notice(t, 2, CPTH_TR(t, "系统盘只读：无法保存主题。",
                                       "Read-only system disk: cannot save the theme."));
        return 0;
    }
    if (path != t->desc.theme_name) {
        th_strlcpy(t->desc.theme_name, sizeof(t->desc.theme_name), name);
    }
    if (pxe_theme_desc_validate(&t->desc) != PXE_THEME_OK) {
        th_set_notice(t, 2, CPTH_TR(t, "主题数据无效，无法保存。",
                                       "Invalid theme data; not saved."));
        return 0;
    }
    if (pxe_theme_save_file(path, &t->desc, t->drive) != 0) {
        th_set_notice(t, 2, CPTH_TR(t, "保存主题文件失败（磁盘只读或空间不足?）。",
                                       "Failed to write the theme file (read-only disk or no space?)."));
        return 0;
    }
    int rc = pxe_theme_ctl(PXE_THEME_COMMIT, &t->desc, path);
    t->session_active = 0;
    th_sync_sysinfo(t);
    th_rescan(t);
    th_sync_current(t);
    if (rc == PXE_THEME_RC_OK || rc == PXE_THEME_RC_READONLY_FALLBACK) {
        char msg[180];
        snprintf(msg, sizeof(msg),
                 CPTH_TR(t, "主题「%s」已保存并应用。", "Theme \"%s\" saved and applied."), name);
        th_set_notice(t, 1, msg);
        return 1;
    }
    if (rc == PXE_THEME_RC_CRYSTAL_UNAVAILABLE) {
        th_show_crystal_modal(t);
        return 1;
    }
    th_set_notice(t, 2, pxe_theme_rc_text(rc, t->zh));
    return 0;
}

/* Save the edited descriptor over the user theme it was based on. */
static void th_action_save(cpanel_theme_t* t) {
    if (!t->based_user || t->base_path[0] == '\0') {
        th_set_notice(t, 2, CPTH_TR(t, "内置主题只读，请使用「另存为...」。",
                                       "Built-in themes are read-only; use \"Save As...\"."));
        return;
    }
    if (t->readonly) {
        th_set_notice(t, 2, CPTH_TR(t, "系统盘只读：无法保存主题。",
                                       "Read-only system disk: cannot save the theme."));
        return;
    }
    (void)th_save_and_commit(t, t->base_path, t->base_name);
}

static void th_open_saveas(cpanel_theme_t* t) {
    if (t->readonly) {
        th_set_notice(t, 2, CPTH_TR(t, "系统盘只读：无法另存为。",
                                       "Read-only system disk: cannot save as."));
        return;
    }
    th_edit_init(&t->name_edit, t->desc.theme_name, PXE_THEME_NAME_BYTES);
    th_strlcpy(t->name_edit.text, sizeof(t->name_edit.text), t->desc.theme_name);
    t->name_edit.len = (int)strlen(t->name_edit.text);
    t->name_edit.cursor = t->name_edit.len;
    t->name_error[0] = '\0';
    t->modal = CP_THEME_MODAL_SAVEAS;
}

/* Runs the pending deferred action after the unsaved modal resolved. */
static void th_run_pending(cpanel_theme_t* t) {
    int pending = t->modal_pending;
    t->modal_pending = CP_THEME_PENDING_NONE;
    t->modal = CP_THEME_MODAL_NONE;
    switch (pending) {
        case CP_THEME_PENDING_CLOSE:
            t->want_close = 1;
            break;
        case CP_THEME_PENDING_TAB:
            t->want_tab = t->modal_pending_tab;
            break;
        case CP_THEME_PENDING_CARD:
            th_apply_entry(t, t->modal_pending_card);
            break;
        case CP_THEME_PENDING_DEFAULT:
            th_apply_builtin(t, 1);
            break;
        case CP_THEME_PENDING_ARG:
            th_apply_arg_now(t, t->pending_arg_path);
            break;
        default:
            break;
    }
}

/* Attempts to persist the current edit as a new named theme; returns 1 on ok. */
static void th_commit_saveas(cpanel_theme_t* t, const char* name) {
    char path[PXE_THEME_PATH_MAX];
    if (pxe_theme_path_for_name(t->drive, name, path, sizeof(path)) != 0) {
        th_strlcpy(t->name_error, sizeof(t->name_error),
                   CPTH_TR(t, "主题名过长。", "Theme name too long."));
        return;
    }
    if (th_save_and_commit(t, path, name)) {
        t->modal = CP_THEME_MODAL_NONE;
        if (t->modal_pending != CP_THEME_PENDING_NONE) th_run_pending(t);
    } else {
        t->modal = CP_THEME_MODAL_NONE;
        t->modal_pending = CP_THEME_PENDING_NONE;
    }
}

static void th_try_saveas(cpanel_theme_t* t) {
    const char* name = t->name_edit.text;
    int nrc = pxe_theme_name_validate(name, (int*)0, (int*)0);
    if (nrc != PXE_THEME_NAME_OK) {
        th_strlcpy(t->name_error, sizeof(t->name_error),
                   pxe_theme_name_error_text(nrc, t->zh));
        return;
    }
    if (pxe_theme_is_builtin_name(name) || pxe_theme_name_is_builtin_file(name)) {
        th_strlcpy(t->name_error, sizeof(t->name_error),
                   CPTH_TR(t, "内置主题名受保护，请换一个名称。",
                              "Built-in theme names are protected; choose another name."));
        return;
    }
    char path[PXE_THEME_PATH_MAX];
    pxe_theme_dir(t->drive, path, sizeof(path));
    char full[PXE_THEME_PATH_MAX];
    if (pxe_theme_path_for_name(t->drive, name, full, sizeof(full)) != 0) {
        th_strlcpy(t->name_error, sizeof(t->name_error),
                   CPTH_TR(t, "主题名过长。", "Theme name too long."));
        return;
    }
    pxe_dirent_t st;
    if (pxe_stat(full, &st) == 0) {
        th_strlcpy(t->overwrite_name, sizeof(t->overwrite_name), name);
        t->modal = CP_THEME_MODAL_OVERWRITE;
        return;
    }
    th_commit_saveas(t, name);
}

static void th_action_delete(cpanel_theme_t* t) {
    if (t->readonly) {
        th_set_notice(t, 2, CPTH_TR(t, "系统盘只读：无法删除主题。",
                                       "Read-only system disk: cannot delete themes."));
        return;
    }
    if (!t->based_user || t->base_path[0] == '\0') {
        th_set_notice(t, 2, CPTH_TR(t, "内置主题不可删除。", "Built-in themes cannot be deleted."));
        return;
    }
    t->modal = CP_THEME_MODAL_DELETE;
}

static void th_confirm_delete(cpanel_theme_t* t) {
    char path[PXE_THEME_PATH_MAX];
    th_strlcpy(path, sizeof(path), t->base_path);
    int is_current = 1;
    char cur_path[PXE_THEME_PATH_MAX];
    pxe_theme_desc_t cur;
    memset(&cur, 0, sizeof(cur));
    cur_path[0] = '\0';
    if (pxe_theme_get_current(&cur, cur_path, sizeof(cur_path)) == PXE_THEME_RC_OK &&
        cur_path[0] && !th_ieq(cur_path, path)) {
        is_current = 0;
    }
    t->modal = CP_THEME_MODAL_NONE;
    if (t->session_active) {
        (void)pxe_theme_ctl(PXE_THEME_REVERT, (const pxe_theme_desc_t*)0, (const char*)0);
        t->session_active = 0;
    }
    if (pxe_theme_delete_file(path) != 0) {
        th_set_notice(t, 2, CPTH_TR(t, "删除主题文件失败（只读或文件不存在）。",
                                       "Failed to delete the theme file."));
        th_rescan(t);
        th_sync_current(t);
        return;
    }
    if (is_current) {
        /* Deleting the theme in use falls back to Neko Basic and commits it. */
        th_apply_builtin(t, 1);
        th_set_notice(t, 1, CPTH_TR(t, "已删除当前主题，并切换回 Neko 基础。",
                                       "Deleted the active theme and switched back to Neko Basic."));
    } else {
        th_rescan(t);
        th_sync_current(t);
        th_set_notice(t, 1, CPTH_TR(t, "主题已删除。", "Theme deleted."));
    }
}

/* Wallpaper / sound file picker (Windows-style file dialog window) */
static void th_open_path_modal(cpanel_theme_t* t, int target) {
    if (!t) return;
    pxe_file_dialog_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = PXE_FDLG_OPEN;
    opts.zh = t->zh;
    char init_buf[PXE_THEME_PATH_MAX];
    const char* cur = "";
    if (target == CP_THEME_PATH_WALLPAPER) {
        opts.title = CPTH_TR(t, "选择壁纸文件", "Select Wallpaper");
        opts.filter_label = CPTH_TR(t, "图片 (*.bmp;*.png;*.jpg)", "Images (*.bmp;*.png;*.jpg)");
        opts.filter_exts = "bmp;png;jpg;jpeg";
        cur = t->desc.wallpaper_path;
        if (!cur[0]) {
            snprintf(init_buf, sizeof(init_buf), "%c:\\system\\wallpapers", t->drive ? t->drive : 'C');
            cur = init_buf;
        }
    } else if (target == CP_THEME_PATH_STARTUP) {
        opts.title = CPTH_TR(t, "选择开机声音文件", "Select Startup Sound");
        opts.filter_label = CPTH_TR(t, "音频 (*.wav)", "Audio (*.wav)");
        opts.filter_exts = "wav";
        cur = t->desc.startup_wav;
        if (!cur[0]) {
            snprintf(init_buf, sizeof(init_buf), "%c:\\system\\sounds", t->drive ? t->drive : 'C');
            cur = init_buf;
        }
    } else {
        opts.title = CPTH_TR(t, "选择关机声音文件", "Select Shutdown Sound");
        opts.filter_label = CPTH_TR(t, "音频 (*.wav)", "Audio (*.wav)");
        opts.filter_exts = "wav";
        cur = t->desc.shutdown_wav;
        if (!cur[0]) {
            snprintf(init_buf, sizeof(init_buf), "%c:\\system\\sounds", t->drive ? t->drive : 'C');
            cur = init_buf;
        }
    }
    opts.initial_path = cur;

    char chosen[PXE_THEME_PATH_MAX];
    if (pxe_file_dialog_run(&opts, chosen, sizeof(chosen)) == 1 && chosen[0]) {
        char path[PXE_THEME_PATH_MAX];
        if (pxe_theme_path_expand(chosen, t->drive, path, sizeof(path)) != 0) {
            th_set_notice(t, 2, CPTH_TR(t, "路径过长。", "Path is too long."));
            return;
        }
        if (target == CP_THEME_PATH_WALLPAPER) {
            th_strlcpy(t->desc.wallpaper_path, sizeof(t->desc.wallpaper_path), path);
            t->desc.desktop_mode = PXE_THEME_DESKTOP_WALLPAPER;
        } else if (target == CP_THEME_PATH_STARTUP) {
            th_strlcpy(t->desc.startup_wav, sizeof(t->desc.startup_wav), path);
        } else {
            th_strlcpy(t->desc.shutdown_wav, sizeof(t->desc.shutdown_wav), path);
        }
        th_mark_changed(t);
    }
}

static void th_commit_path_modal(cpanel_theme_t* t) {
    char path[PXE_THEME_PATH_MAX];
    if (pxe_theme_path_expand(t->path_edit.text, t->drive, path, sizeof(path)) != 0) {
        th_set_notice(t, 2, CPTH_TR(t, "路径过长。", "Path is too long."));
        t->modal = CP_THEME_MODAL_NONE;
        return;
    }
    if (t->modal_path_target == CP_THEME_PATH_WALLPAPER) {
        th_strlcpy(t->desc.wallpaper_path, sizeof(t->desc.wallpaper_path), path);
        t->desc.desktop_mode = PXE_THEME_DESKTOP_WALLPAPER;
    } else if (t->modal_path_target == CP_THEME_PATH_STARTUP) {
        th_strlcpy(t->desc.startup_wav, sizeof(t->desc.startup_wav), path);
    } else {
        th_strlcpy(t->desc.shutdown_wav, sizeof(t->desc.shutdown_wav), path);
    }
    t->modal = CP_THEME_MODAL_NONE;
    th_mark_changed(t);
}

static void th_preview_sound(cpanel_theme_t* t, int is_startup) {
    if (t->desc.sound_scheme == PXE_THEME_SOUND_SILENT) {
        th_set_notice(t, 0, CPTH_TR(t, "当前声音方案为静音。", "Sound scheme is silent."));
        return;
    }
    if (t->desc.sound_scheme == PXE_THEME_SOUND_BEEPER) {
        /* Beeper: play the boot chord as a short preview. */
        pxe_beep_tone(523, 110);
        pxe_beep_tone(659, 110);
        pxe_beep_tone(784, 160);
        th_set_notice(t, 0, CPTH_TR(t, "蜂鸣器开机和弦试听。", "Beeper chord preview."));
        return;
    }
    const char* path = is_startup ? t->desc.startup_wav : t->desc.shutdown_wav;
    if (!path[0]) {
        th_set_notice(t, 2, CPTH_TR(t, "未设置声音文件。", "No sound file selected."));
        return;
    }
    pxe_dirent_t st;
    if (pxe_stat(path, &st) != 0) {
        th_set_notice(t, 2, CPTH_TR(t, "声音文件不存在。", "Sound file not found."));
        return;
    }
    if (pxe_audio_play_file(path) < 0) {
        pxe_beep();
        th_set_notice(t, 2, CPTH_TR(t, "试听失败（无音频硬件?），已改用蜂鸣器。",
                                       "Preview failed (no audio hardware?); beeped instead."));
        return;
    }
    th_set_notice(t, 0, CPTH_TR(t, "试听中...", "Previewing..."));
}

/* ---------------------------------------------------------------------- */
/* Double-click .pth application (§5.7)                                    */
/* ---------------------------------------------------------------------- */
static void th_apply_arg_now(cpanel_theme_t* t, const char* path) {
    if (!t || !path || !path[0]) return;
    th_sync_sysinfo(t);
    pxe_theme_desc_t d;
    pxe_theme_error_t err;
    memset(&err, 0, sizeof(err));
    int rc = pxe_theme_parse_file(path, t->drive, &d, &err);
    if (rc != PXE_THEME_OK) {
        t->modal = CP_THEME_MODAL_ERROR;
        th_strlcpy(t->modal_error_title, sizeof(t->modal_error_title),
                   CPTH_TR(t, "主题文件解析失败", "Theme file parse error"));
        if (err.line > 0) {
            snprintf(t->modal_error_msg, sizeof(t->modal_error_msg),
                     CPTH_TR(t, "第 %d 行：%s", "Line %d: %s"),
                     err.line, err.message[0] ? err.message : "parse error");
        } else {
            snprintf(t->modal_error_msg, sizeof(t->modal_error_msg), "%s",
                     err.message[0] ? err.message : "parse error");
        }
        return;
    }
    int applied = pxe_theme_ctl(PXE_THEME_APPLY, &d, path);
    th_sync_sysinfo(t);
    th_rescan(t);
    th_sync_current(t);
    if (applied == PXE_THEME_RC_OK || applied == PXE_THEME_RC_CRYSTAL_UNAVAILABLE ||
        applied == PXE_THEME_RC_READONLY_FALLBACK) {
        char msg[200];
        snprintf(msg, sizeof(msg),
                 CPTH_TR(t, "已应用主题「%s」。", "Applied theme \"%s\"."), d.theme_name);
        th_set_banner(t, 1, msg);
        if (applied == PXE_THEME_RC_CRYSTAL_UNAVAILABLE) th_show_crystal_modal(t);
    } else {
        t->modal = CP_THEME_MODAL_ERROR;
        th_strlcpy(t->modal_error_title, sizeof(t->modal_error_title),
                   CPTH_TR(t, "无法应用主题", "Cannot apply theme"));
        th_strlcpy(t->modal_error_msg, sizeof(t->modal_error_msg),
                   pxe_theme_rc_text(applied, t->zh));
        return;
    }
    /* Not inside X:\system\themes and the disk is writable: offer to copy. */
    if (!t->readonly && !pxe_theme_path_in_themes_dir(path, t->drive)) {
        th_strlcpy(t->pending_copy_path, sizeof(t->pending_copy_path), path);
        th_strlcpy(t->pending_copy_name, sizeof(t->pending_copy_name), d.theme_name);
        th_strlcpy(t->modal_info, sizeof(t->modal_info),
                   CPTH_TR(t, "是否同时复制到主题目录？", "Also copy the theme to the themes folder?"));
        t->modal = CP_THEME_MODAL_COPY;
    }
}

void cpanel_theme_apply_arg(cpanel_theme_t* t, const char* path) {
    if (!t || !path || !path[0]) return;
    if (t->dirty) {
        th_strlcpy(t->pending_arg_path, sizeof(t->pending_arg_path), path);
        t->modal = CP_THEME_MODAL_UNSAVED;
        t->modal_pending = CP_THEME_PENDING_ARG;
        return;
    }
    th_apply_arg_now(t, path);
}

static void th_copy_pending_theme(cpanel_theme_t* t) {
    char target[PXE_THEME_PATH_MAX];
    if (pxe_theme_path_for_name(t->drive, t->pending_copy_name, target, sizeof(target)) != 0) {
        th_set_notice(t, 2, CPTH_TR(t, "主题名过长，无法复制。", "Theme name too long to copy."));
        return;
    }
    pxe_dirent_t st;
    if (pxe_stat(target, &st) == 0) {
        th_set_notice(t, 2, CPTH_TR(t, "主题目录中已存在同名主题，未复制。",
                                       "A theme with that name already exists; not copied."));
        return;
    }
    if (pxe_copy_file(t->pending_copy_path, target, (void (*)(uint64_t, uint64_t))0) != 0) {
        th_set_notice(t, 2, CPTH_TR(t, "复制主题文件失败。", "Failed to copy the theme file."));
        return;
    }
    th_rescan(t);
    th_sync_current(t);
    th_set_banner(t, 1, CPTH_TR(t, "主题已复制到主题目录。", "Theme copied to the themes folder."));
}

/* ---------------------------------------------------------------------- */
/* Layout                                                                  */
/* ---------------------------------------------------------------------- */
static void th_layout(const cpanel_theme_t* t, theme_layout_t* L) {
    int cards = t->entry_count + (t->dirty ? 1 : 0);
    int rows = (cards + TH_CARDS_PER_ROW - 1) / TH_CARDS_PER_ROW;
    if (rows < 1) rows = 1;
    L->card_count = cards;
    L->cards_top = TH_CARDS_TOP;
    L->cards_rows = rows;
    L->cards_bottom = L->cards_top + rows * TH_CARD_STRIDE_Y + 4;
    L->bg_y = L->cards_bottom + 10;
    L->visual_y = L->bg_y + TH_BG_H;
    L->sound_y = L->visual_y + TH_VISUAL_H;
    L->actions_y = L->sound_y + TH_SOUND_H;
    L->total_h = L->actions_y + TH_ACTIONS_H;
}

int cpanel_theme_content_height(const cpanel_theme_t* t) {
    theme_layout_t L;
    th_layout(t, &L);
    int h = L.total_h + ((t->top_banner && t->notice[0]) ? 18 : 0);
    if (h < CPANEL_THEME_MIN_H) h = CPANEL_THEME_MIN_H;
    return h;
}

/* ---------------------------------------------------------------------- */
/* Thumbnails (96x60, generated from the descriptor, cached in memory)     */
/* ---------------------------------------------------------------------- */
static uint32_t th_desc_hash(const pxe_theme_desc_t* d, int idx, int broken) {
    uint32_t h = 2166136261u;
    const uint8_t* p = (const uint8_t*)d;
    for (size_t i = 0; i < sizeof(*d); i++) {
        if (p[i] == 0 && i >= offsetof(pxe_theme_desc_t, theme_name)) break;
        h ^= p[i];
        h *= 16777619u;
    }
    h ^= (uint32_t)idx * 2654435761u;
    h ^= broken ? 0xA5A5A5A5u : 0u;
    return h ? h : 1u;
}

static void th_fill_thumb(const pxe_win_surface_t* s, int x, int y, int w, int h, uint32_t rgb) {
    for (int ry = 0; ry < h; ry++) {
        for (int rx = 0; rx < w; rx++) pxe_put_rgb32(s, x + rx, y + ry, rgb);
    }
}

static void th_draw_thumb(cpanel_theme_t* t, int slot, int idx) {
    if (!t->thumb_buf) return;
    uint32_t* px = t->thumb_buf + (size_t)slot * (size_t)(CP_THEME_THUMB_W * CP_THEME_THUMB_H);
    pxe_win_surface_t s;
    memset(&s, 0, sizeof(s));
    s.pixels = px;
    s.width = CP_THEME_THUMB_W;
    s.height = CP_THEME_THUMB_H;
    s.stride = CP_THEME_THUMB_W;
    s.pitch = CP_THEME_THUMB_W * 4;
    s.format = PXE_CANVAS_RGB32;

    int unsaved = (idx >= t->entry_count) || (idx < 0);
    int broken = 0;
    const pxe_theme_desc_t* d = &t->desc;
    const char* name = t->desc.theme_name;
    if (!unsaved && idx < t->entry_count) {
        const pxe_theme_entry_t* e = &t->entries[idx];
        if (e->valid) d = &e->desc;
        name = e->name;
        broken = (e->kind == PXE_THEME_ITEM_BROKEN);
    }

    if (broken) {
        th_fill_thumb(&s, 0, 0, CP_THEME_THUMB_W, CP_THEME_THUMB_H, 0x00D8D8DCu);
        th_fill_thumb(&s, 18, 14, 60, 32, 0x00C0C0C6u);
        pxe_draw_text_small(&s, 26, 24, "!", 0x00A03030u);
        th_text_clip(&s, 4, CP_THEME_THUMB_H - 13, CP_THEME_THUMB_W - 8, name, 0x00404048u, 1);
        return;
    }

    /* Background */
    uint32_t base = (d->desktop_mode == PXE_THEME_DESKTOP_COLOR) ? d->desktop_color
                                                                 : d->glass_color;
    uint32_t top = th_blend(base, 0x00203050u, 120u);
    uint32_t mid = th_blend(base, 0x0080A0D0u, 150u);
    uint32_t bot = th_blend(base, 0x00F0E8F8u, 120u);
    for (int y = 0; y < CP_THEME_THUMB_H; y++) {
        uint32_t col;
        if (y < CP_THEME_THUMB_H / 2) {
            col = th_blend(top, mid, (uint32_t)(y * 2 * 255 / CP_THEME_THUMB_H));
        } else {
            col = th_blend(mid, bot,
                           (uint32_t)((y - CP_THEME_THUMB_H / 2) * 2 * 255 / CP_THEME_THUMB_H));
        }
        for (int x = 0; x < CP_THEME_THUMB_W; x++) pxe_put_rgb32(&s, x, y, col);
    }
    /* Aurora-like soft bands for wallpaper thumbnails */
    if (d->desktop_mode == PXE_THEME_DESKTOP_WALLPAPER) {
        for (int y = 12; y < 46; y++) {
            int band = (y * 7 + 13) % 23;
            uint32_t tint = (band < 8) ? 0x00F0C8E0u : ((band < 16) ? 0x00C8E0F8u : 0x00D8F0E8u);
            uint32_t a = (uint32_t)(40 + band * 3);
            for (int x = 0; x < CP_THEME_THUMB_W; x++) {
                uint32_t cur = 0;
                const uint32_t* row = (const uint32_t*)((const uint8_t*)s.pixels +
                                                        (size_t)y * (size_t)s.pitch);
                cur = row[x] & 0x00FFFFFFu;
                pxe_put_rgb32(&s, x, y, th_blend(cur, tint, a));
            }
        }
        /* Fit / Center letterbox bars use the desktop colour */
        if (d->wallpaper_mode == 1 || d->wallpaper_mode == 4) {
            int bar = (d->wallpaper_mode == 1) ? 8 : 14;
            th_fill_thumb(&s, 0, 0, bar, CP_THEME_THUMB_H, d->desktop_color);
            th_fill_thumb(&s, CP_THEME_THUMB_W - bar, 0, bar, CP_THEME_THUMB_H, d->desktop_color);
        }
    }

    /* Window frame preview (title bar driven by the tier) */
    int fx = 8, fy = 12, fw = CP_THEME_THUMB_W - 16, fh = 36;
    if (d->tier == PXE_THEME_TIER_CLASSIC) {
        th_fill_thumb(&s, fx, fy, fw, fh, 0x00FFFFFFu);
        th_fill_thumb(&s, fx, fy, fw, 7, 0x00C0C0C0u);
        for (int i = 0; i < 8; i++) {
            pxe_put_rgb32(&s, fx + i, fy, 0x00000000u);
            pxe_put_rgb32(&s, fx + i, fy + fh - 1, 0x00000000u);
            pxe_put_rgb32(&s, fx, fy + i, 0x00000000u);
            pxe_put_rgb32(&s, fx + fw - 1, fy + i, 0x00000000u);
        }
        for (int x = 0; x < fw; x++) pxe_put_rgb32(&s, fx + x, fy + 7, 0x00000000u);
        th_fill_thumb(&s, fx + 4, fy + 12, fw - 8, 2, 0x00404040u);
        th_fill_thumb(&s, fx + 4, fy + 18, fw - 20, 2, 0x00808080u);
    } else {
        uint32_t alpha = (uint32_t)d->glass_opacity * 255u / 100u;
        for (int y = 0; y < fh; y++) {
            for (int x = 0; x < fw; x++) {
                uint32_t cur = 0;
                const uint32_t* row = (const uint32_t*)((const uint8_t*)s.pixels +
                                                        (size_t)(fy + y) * (size_t)s.pitch);
                cur = row[fx + x] & 0x00FFFFFFu;
                uint32_t col = (y < 8)
                    ? th_blend(cur, d->glass_color, alpha)
                    : th_blend(cur, 0x00FFFFFFu, 210u);
                pxe_put_rgb32(&s, fx + x, fy + y, col);
            }
        }
        /* 3 glass beads at the left of the title bar */
        pxe_put_rgb32(&s, fx + 4, fy + 4, 0x00F07890u);
        pxe_put_rgb32(&s, fx + 5, fy + 4, 0x00F07890u);
        pxe_put_rgb32(&s, fx + 4, fy + 5, 0x00F07890u);
        pxe_put_rgb32(&s, fx + 5, fy + 5, 0x00D04868u);
        pxe_put_rgb32(&s, fx + 9, fy + 4, 0x009CC8F0u);
        pxe_put_rgb32(&s, fx + 9, fy + 5, 0x005A90D0u);
        pxe_put_rgb32(&s, fx + 13, fy + 4, 0x009CC8F0u);
        pxe_put_rgb32(&s, fx + 13, fy + 5, 0x005A90D0u);
        /* Glass border */
        for (int y = 0; y < fh; y++) {
            pxe_put_rgb32(&s, fx, fy + y, th_blend(d->glass_color, 0x00000000u, 110u));
            pxe_put_rgb32(&s, fx + fw - 1, fy + y, th_blend(d->glass_color, 0x00000000u, 110u));
        }
        for (int x = 0; x < fw; x++) {
            pxe_put_rgb32(&s, fx + x, fy, th_blend(d->glass_color, 0x00000000u, 110u));
            pxe_put_rgb32(&s, fx + x, fy + fh - 1, th_blend(d->glass_color, 0x00000000u, 110u));
        }
        th_fill_thumb(&s, fx + 5, fy + 14, fw - 10, 2, 0x001E1E28u);
        th_fill_thumb(&s, fx + 5, fy + 20, fw - 24, 2, 0x006A6A78u);
    }

    /* Name strip at the bottom */
    for (int y = CP_THEME_THUMB_H - 14; y < CP_THEME_THUMB_H; y++) {
        for (int x = 0; x < CP_THEME_THUMB_W; x++) {
            const uint32_t* row = (const uint32_t*)((const uint8_t*)s.pixels +
                                                    (size_t)y * (size_t)s.pitch);
            pxe_put_rgb32(&s, x, y, th_blend(row[x] & 0x00FFFFFFu, 0x00000000u, 150u));
        }
    }
    th_text_clip(&s, 4, CP_THEME_THUMB_H - 13, CP_THEME_THUMB_W - 8, name, 0x00FFFFFFu, 1);
}

/* Returns the cached slot and a pointer to its pixels (generating if needed). */
static int th_get_thumb(cpanel_theme_t* t, int idx) {
    if (!t->thumb_buf) return -1;
    int broken = 0;
    uint32_t key = 0;
    if (idx >= t->entry_count) {
        key = th_desc_hash(&t->desc, idx, 0) ^ 0x5A5A0000u;
    } else {
        const pxe_theme_entry_t* e = &t->entries[idx];
        broken = (e->kind == PXE_THEME_ITEM_BROKEN);
        key = th_desc_hash(&e->desc, idx, broken);
    }
    for (int i = 0; i < CP_THEME_THUMB_SLOTS; i++) {
        if (t->thumb_key[i] == key) return i;
    }
    int slot = idx % CP_THEME_THUMB_SLOTS;
    t->thumb_key[slot] = key;
    th_draw_thumb(t, slot, idx);
    return slot;
}

/* ---------------------------------------------------------------------- */
/* Rendering                                                               */
/* ---------------------------------------------------------------------- */
static void th_draw_section_label(const pxe_win_surface_t* surf, int x, int y, const char* s) {
    pxe_draw_text(surf, x, y, s, PXE_COL_BLACK);
}

static void th_draw_choice(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                           const char* label, int active) {
    cpanel_draw_toggle(surf, x, y, w, h, label, active);
}

static void th_draw_swatch(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                           uint32_t rgb, int selected) {
    for (int ry = 0; ry < h; ry++) {
        for (int rx = 0; rx < w; rx++) pxe_put_rgb32(surf, x + rx, y + ry, rgb);
    }
    pxe_draw_rect(surf, x, y, w, h, selected ? PXE_COL_BLACK : PXE_COL_DARK_GRAY);
    if (selected) {
        pxe_draw_rect(surf, x - 1, y - 1, w + 2, h + 2, PXE_COL_DARK_BLUE);
    }
}

static void th_draw_divider(const pxe_win_surface_t* surf, int x, int y, int w) {
    if (pxe_ui_is_modern(surf)) {
        pxe_draw_hline(surf, x, y, w, pxe_ui_border_col(surf));
    } else {
        pxe_draw_hline(surf, x, y, w, PXE_COL_DARK_GRAY);
        pxe_draw_hline(surf, x, y + 1, w, PXE_COL_WHITE);
    }
}

static void th_draw_slider(const pxe_win_surface_t* surf, int x, int y, int w,
                           int value, int dragging) {
    if (pxe_ui_is_modern(surf)) {
        uint32_t acc = pxe_ui_accent_col(surf);
        pxe_fill_rect(surf, x, y + 2, w, 4, 0x00E2E7EEu);
        pxe_draw_rect(surf, x, y + 2, w, 4, pxe_ui_border_col(surf));
        int fill_w = (value * (w - 4) + 50) / 100;
        if (fill_w > 0) pxe_fill_rect(surf, x + 1, y + 3, fill_w, 2, acc);
        int knob_x = x + (value * (w - 10) + 50) / 100;
        pxe_fill_rect(surf, knob_x, y - 3, 10, 14, dragging ? acc : 0x00FFFFFFu);
        pxe_draw_rect(surf, knob_x, y - 3, 10, 14, acc);
        return;
    }
    pxe_draw_bevel_box(surf, x, y, w, 8, 1, PXE_COL_WHITE);
    int fill_w = (value * (w - 6) + 50) / 100;
    if (fill_w > 0) pxe_fill_rect(surf, x + 3, y + 2, fill_w, 4, PXE_COL_DARK_BLUE);
    int knob_x = x + 2 + (value * (w - 10) + 50) / 100;
    pxe_draw_bevel_box(surf, knob_x, y - 3, 9, 14, 0, dragging ? PXE_COL_DARK_BLUE : PXE_COL_BLUE);
}

static int th_slider_value(int mx, int x, int w, int dragging) {
    (void)dragging;
    int track = w - 10;
    if (track < 1) track = 1;
    int off = mx - (x + 2) - 4;
    if (off < 0) off = 0;
    if (off > track) off = track;
    return (off * 100 + track / 2) / track;
}

static void th_draw_cards(cpanel_theme_t* t, const pxe_win_surface_t* surf,
                          const theme_layout_t* L) {
    int w = surf->width;
    int usable = w - 16;
    for (int i = 0; i < L->card_count; i++) {
        int col = i % TH_CARDS_PER_ROW;
        int row = i / TH_CARDS_PER_ROW;
        int cx = TH_M + col * TH_CARD_STRIDE_X;
        int cy = L->cards_top + row * TH_CARD_STRIDE_Y;
        if (cx + TH_CARD_FRAME_W > usable + 8) continue;
        int unsaved = (i >= t->entry_count);
        int selected = (t->dirty && unsaved) ||
                       (!t->dirty && t->selected == i && i < t->entry_count);
        if (t->dirty && !unsaved) selected = 0;

        if (pxe_ui_is_modern(surf)) {
            uint32_t acc = pxe_ui_accent_col(surf);
            pxe_fill_rect(surf, cx, cy, TH_CARD_FRAME_W, TH_CARD_FRAME_H, 0x00FFFFFFu);
            pxe_draw_rect(surf, cx, cy, TH_CARD_FRAME_W, TH_CARD_FRAME_H,
                          selected ? acc : pxe_ui_border_col(surf));
            if (selected) {
                pxe_draw_rect(surf, cx + 1, cy + 1, TH_CARD_FRAME_W - 2, TH_CARD_FRAME_H - 2, acc);
            }
        } else {
            pxe_draw_bevel_box(surf, cx, cy, TH_CARD_FRAME_W, TH_CARD_FRAME_H, 0,
                               selected ? PXE_COL_WHITE : PXE_COL_LIGHT_GRAY);
            if (selected) {
                pxe_draw_rect(surf, cx + 1, cy + 1, TH_CARD_FRAME_W - 2, TH_CARD_FRAME_H - 2,
                              PXE_COL_DARK_BLUE);
                pxe_draw_rect(surf, cx + 2, cy + 2, TH_CARD_FRAME_W - 4, TH_CARD_FRAME_H - 4,
                              PXE_COL_DARK_BLUE);
            }
        }
        int slot = th_get_thumb(t, i);
        if (slot >= 0 && t->thumb_buf) {
            const uint32_t* src = t->thumb_buf +
                (size_t)slot * (size_t)(CP_THEME_THUMB_W * CP_THEME_THUMB_H);
            for (int y = 0; y < TH_CARD_H; y++) {
                for (int x = 0; x < TH_CARD_W; x++) {
                    pxe_put_rgb32(surf, cx + 2 + x, cy + 2 + y,
                                  src[y * CP_THEME_THUMB_W + x] & 0x00FFFFFFu);
                }
            }
        }
        /* Card label under the thumbnail */
        const char* label;
        char zbuf[PXE_THEME_NAME_BYTES + 16];
        if (unsaved) {
            label = t->zh ? "未保存的主题 ●" : "Unsaved theme ●";
        } else if (i < t->entry_count) {
            const pxe_theme_entry_t* e = &t->entries[i];
            int bidx = pxe_theme_builtin_index_of_file(e->path);
            if (e->kind == PXE_THEME_ITEM_BUILTIN && bidx >= 0) {
                snprintf(zbuf, sizeof(zbuf), "%s", pxe_theme_builtin_name(bidx, t->zh));
                label = zbuf;
            } else if (e->kind == PXE_THEME_ITEM_BROKEN) {
                snprintf(zbuf, sizeof(zbuf), t->zh ? "损坏: %s" : "Broken: %s", e->name);
                label = zbuf;
            } else {
                snprintf(zbuf, sizeof(zbuf), "%s", e->name);
                label = zbuf;
            }
        } else {
            label = "";
        }
        uint32_t fg = selected ? pxe_ui_accent_col(surf) : (uint32_t)PXE_COL_BLACK;
        if (!unsaved && i < t->entry_count &&
            t->entries[i].kind == PXE_THEME_ITEM_BROKEN) {
            fg = PXE_COL_DARK_GRAY;
        }
        th_text_clip(surf, cx, cy + TH_CARD_FRAME_H + 3, TH_CARD_FRAME_W, label, fg, 1);
    }
}

void cpanel_theme_render(cpanel_theme_t* t, const pxe_win_surface_t* surf) {
    if (!t || !surf) return;
    theme_layout_t L;
    th_layout(t, &L);
    int w = surf->width;
    int max_w = w - 16 - (t->content_h > t->view_h ? 14 : 0);
    if (max_w < 120) max_w = 120;

    pxe_fill_rect(surf, 0, 0, w, surf->height, pxe_ui_window_bg(surf));

    /* Top banner / notice */
    int banner_h = 0;
    if (t->top_banner && t->notice[0]) {
        banner_h = 18;
        pxe_fill_rect(surf, 0, 0, w, banner_h, 0x00DCE6F4u);
        th_text_clip(surf, TH_M, 2, max_w, t->notice,
                     (t->notice_kind == 2) ? PXE_COL_DARK_RED : PXE_COL_DARK_BLUE, 1);
    }
    /* Shift the layout down by the banner height when it is visible */
    L.cards_top += banner_h;
    L.cards_bottom += banner_h;
    L.bg_y += banner_h;
    L.visual_y += banner_h;
    L.sound_y += banner_h;
    L.actions_y += banner_h;

    th_draw_section_label(surf, TH_LABEL_X, L.cards_top - 20,
                          CPTH_TR(t, "主题", "Themes"));
    th_draw_cards(t, surf, &L);

    /* ---------------- Desktop background ---------------- */
    int y = L.bg_y;
    th_draw_divider(surf, TH_M, y - 6, max_w);
    th_draw_section_label(surf, TH_LABEL_X, y + 3, CPTH_TR(t, "桌面背景", "Background"));
    int wallpaper_mode = (t->desc.desktop_mode == PXE_THEME_DESKTOP_WALLPAPER);
    pxe_draw_button(surf, TH_CTRL_X, y, 92, 20,
                    wallpaper_mode ? CPTH_TR(t, "图片壁纸", "Wallpaper")
                                   : CPTH_TR(t, "纯色背景", "Solid Color"), 0, 1);
    if (wallpaper_mode) {
        static const char* k_modes_zh[5] = { "填充", "适应", "拉伸", "平铺", "居中" };
        static const char* k_modes_en[5] = { "Fill", "Fit", "Stretch", "Tile", "Center" };
        for (int i = 0; i < 5; i++) {
            int bx = 186 + i * 52;
            if (bx + 48 > max_w + 8) break;
            th_draw_choice(surf, bx, y, 48, 20,
                           t->zh ? k_modes_zh[i] : k_modes_en[i],
                           t->desc.wallpaper_mode == (uint8_t)i);
        }
    }
    y += 26;
    pxe_draw_text_small(surf, TH_LABEL_X, y + 6, CPTH_TR(t, "壁纸", "Image"), PXE_COL_BLACK);
    if (wallpaper_mode) {
        pxe_draw_bevel_box(surf, TH_CTRL_X, y, 296, 20, 1, PXE_COL_WHITE);
        th_text_clip(surf, TH_CTRL_X + 4, y + 6, 288, t->desc.wallpaper_path, PXE_COL_BLACK, 1);
        pxe_draw_button(surf, 390, y, 58, 20, CPTH_TR(t, "浏览", "Browse"), 0, 1);
    } else {
        pxe_draw_text_small(surf, TH_CTRL_X, y + 6,
                            CPTH_TR(t, "当前使用纯色背景（点击下方色块或输入 RGB）",
                                       "Solid colour active (pick a swatch or type RGB)"),
                            PXE_COL_DARK_GRAY);
    }
    y += 26;
    pxe_draw_text_small(surf, TH_LABEL_X, y + 6, CPTH_TR(t, "纯色", "Color"), PXE_COL_BLACK);
    for (int i = 0; i < TH_BG_PRESET_COUNT; i++) {
        int sx = TH_CTRL_X + i * 18;
        th_draw_swatch(surf, sx, y + 3, 14, 14, k_bg_presets[i],
                       t->desc.desktop_color == k_bg_presets[i]);
    }
    int cur_sw_x = TH_CTRL_X + TH_BG_PRESET_COUNT * 18 + 4;
    th_draw_swatch(surf, cur_sw_x, y, 24, 24, t->desc.desktop_color, 0);
    char hex[16];
    pxe_theme_color_to_hex(t->desc.desktop_color, hex, sizeof(hex));
    pxe_draw_text_small(surf, cur_sw_x + 30, y + 2, hex, PXE_COL_BLACK);
    pxe_draw_text_small(surf, cur_sw_x + 30, y + 13, CPTH_TR(t, "当前", "now"),
                        PXE_COL_DARK_GRAY);
    y += 28;
    pxe_draw_text_small(surf, TH_LABEL_X, y + 5, "RGB", PXE_COL_BLACK);
    for (int ch = 0; ch < 3; ch++) {
        int bx = TH_CTRL_X + ch * 62;
        char lbl[2] = { (char)("RGB"[ch]), 0 };
        pxe_draw_text_small(surf, bx, y + 5, lbl, PXE_COL_BLACK);
        int focused = (t->rgb_field == ch + 1);
        pxe_draw_bevel_box(surf, bx + 12, y + 1, 42, 18, 1, PXE_COL_WHITE);
        if (focused) pxe_draw_rect(surf, bx + 13, y + 2, 40, 16, PXE_COL_DARK_BLUE);
        char val[8];
        if (focused) {
            snprintf(val, sizeof(val), "%s", t->rgb_edit.text);
        } else {
            snprintf(val, sizeof(val), "%u",
                     (unsigned)((t->desc.desktop_color >> (16 - ch * 8)) & 0xFFu));
        }
        pxe_draw_text_small(surf, bx + 17, y + 5, val, PXE_COL_BLACK);
        if (focused) {
            int cx = bx + 17 + pxe_text_width_small(t->rgb_edit.text);
            pxe_draw_vline(surf, cx, y + 4, 12, PXE_COL_BLACK);
        }
    }

    /* ---------------- Visual effects ---------------- */
    y = L.visual_y;
    th_draw_divider(surf, TH_M, y - 6, max_w);
    th_draw_section_label(surf, TH_LABEL_X, y + 3, CPTH_TR(t, "视觉效果", "Visual"));
    for (int i = 0; i < 3; i++) {
        int bx = TH_CTRL_X + i * 122;
        char lbl[40];
        /* tier order on the page: Basic, Crystal, Classic */
        static const uint8_t k_tier_order[3] = {
            PXE_THEME_TIER_NEKO_BASIC, PXE_THEME_TIER_NEKO_CRYSTAL, PXE_THEME_TIER_CLASSIC
        };
        snprintf(lbl, sizeof(lbl), "%s %s", (t->desc.tier == k_tier_order[i]) ? "(•)" : "( )",
                 pxe_theme_tier_label(k_tier_order[i], t->zh));
        th_draw_choice(surf, bx, y, 116, 22, lbl, t->desc.tier == k_tier_order[i]);
    }
    y += 24;
    if (t->pref_tier == PXE_THEME_TIER_NEKO_CRYSTAL &&
        t->active_tier != PXE_THEME_TIER_NEKO_CRYSTAL) {
        pxe_draw_text_small(surf, TH_CTRL_X, y + 3,
                            CPTH_TR(t, "Neko Crystal（当前以 Basic 运行）",
                                       "Neko Crystal (currently running as Basic)"),
                            PXE_COL_DARK_BLUE);
    }
    y += 20;
    pxe_draw_text_small(surf, TH_LABEL_X, y + 5, CPTH_TR(t, "玻璃颜色", "Glass"), PXE_COL_BLACK);
    for (int i = 0; i < TH_GLASS_PRESET_COUNT; i++) {
        int sx = TH_CTRL_X + i * 22;
        th_draw_swatch(surf, sx, y + 3, 16, 16, k_glass_presets[i],
                       t->desc.glass_color == k_glass_presets[i]);
    }
    /* UI shows transparency: 0% = fully opaque glass, 100% = fully clear.
     * The theme descriptor stores glass_opacity (alpha), so invert here. */
    int transparency = 100 - (int)t->desc.glass_opacity;
    pxe_draw_text_small(surf, 272, y + 5, CPTH_TR(t, "透明度", "Transparency"), PXE_COL_BLACK);
    th_draw_slider(surf, 326, y + 7, 86, transparency, t->drag_glass);
    char obuf[8];
    snprintf(obuf, sizeof(obuf), "%u%%", (unsigned)transparency);
    pxe_draw_text_small(surf, 420, y + 5, obuf, PXE_COL_BLACK);
    y += 26;
    pxe_draw_text_small(surf, TH_LABEL_X, y + 5, CPTH_TR(t, "字体平滑", "Font AA"), PXE_COL_BLACK);
    cpanel_draw_selector(surf, TH_CTRL_X, y + 1, 156, 20,
                         pxe_theme_aa_label(t->desc.font_aa, t->zh), 1);
    {
        const char* sample = t->zh ? "Pixel Neko 像素猫" : "Pixel Neko 像素猫";
        int sx = 252;
        int sy = y + 3;
        if (t->desc.font_aa == PXE_FONT_AA_BITMAP) {
            th_draw_bitmap_sample(surf, sx, sy, sample, PXE_COL_BLACK);
        } else {
            uint32_t flags = PXE_FONT_FLAG_CLEARTYPE;
            if (t->desc.font_aa == PXE_FONT_AA_GRAYSCALE) flags = PXE_FONT_FLAG_GRAYSCALE;
            else if (t->desc.font_aa == PXE_FONT_AA_CLEARTYPE_BGR) flags = PXE_FONT_FLAG_BGR | PXE_FONT_FLAG_CLEARTYPE;
            pxe_draw_text_ttf(surf, sx, sy, sample, 0x001E1E28u, 14, flags);
        }
    }

    /* ---------------- System sounds ---------------- */
    y = L.sound_y;
    th_draw_divider(surf, TH_M, y - 6, max_w);
    th_draw_section_label(surf, TH_LABEL_X, y + 3, CPTH_TR(t, "系统声音", "Sounds"));
    for (int i = 0; i < 3; i++) {
        uint8_t scheme = (uint8_t)i;
        int bx = TH_CTRL_X + i * 102;
        char lbl[40];
        snprintf(lbl, sizeof(lbl), "%s %s", (t->desc.sound_scheme == scheme) ? "(•)" : "( )",
                 pxe_theme_sound_label(scheme, t->zh));
        th_draw_choice(surf, bx, y, 98, 22, lbl, t->desc.sound_scheme == scheme);
    }
    y += 26;
    pxe_draw_text_small(surf, TH_LABEL_X, y + 6, CPTH_TR(t, "开机音", "Startup"), PXE_COL_BLACK);
    pxe_draw_bevel_box(surf, TH_CTRL_X, y, 226, 20, 1, PXE_COL_WHITE);
    th_text_clip(surf, TH_CTRL_X + 4, y + 6, 218, t->desc.startup_wav, PXE_COL_BLACK, 1);
    pxe_draw_button(surf, 318, y, 44, 20, CPTH_TR(t, "浏览", "Browse"), 0, 1);
    pxe_draw_button(surf, 366, y, 56, 20, CPTH_TR(t, "试听", "Test"), 0, 1);
    y += 26;
    pxe_draw_text_small(surf, TH_LABEL_X, y + 6, CPTH_TR(t, "关机音", "Shutdown"), PXE_COL_BLACK);
    pxe_draw_bevel_box(surf, TH_CTRL_X, y, 226, 20, 1, PXE_COL_WHITE);
    th_text_clip(surf, TH_CTRL_X + 4, y + 6, 218, t->desc.shutdown_wav, PXE_COL_BLACK, 1);
    pxe_draw_button(surf, 318, y, 44, 20, CPTH_TR(t, "浏览", "Browse"), 0, 1);
    pxe_draw_button(surf, 366, y, 56, 20, CPTH_TR(t, "试听", "Test"), 0, 1);
    y += 26;
    pxe_draw_text_small(surf, TH_LABEL_X, y + 6, CPTH_TR(t, "音量", "Volume"), PXE_COL_BLACK);
    th_draw_slider(surf, TH_CTRL_X, y + 6, 120, (int)t->desc.sound_volume, t->drag_volume);
    char vbuf[8];
    snprintf(vbuf, sizeof(vbuf), "%u%%", (unsigned)t->desc.sound_volume);
    pxe_draw_text_small(surf, TH_CTRL_X + 128, y + 5, vbuf, PXE_COL_BLACK);

    /* ---------------- Actions ---------------- */
    y = L.actions_y;
    th_draw_divider(surf, TH_M, y - 6, max_w);
    int can_save = (!t->readonly && t->based_user && t->dirty) ? 1 : 0;
    int can_saveas = (!t->readonly) ? 1 : 0;
    int can_delete = (!t->readonly && t->based_user) ? 1 : 0;
    pxe_draw_button(surf, 8, y, 104, 24, CPTH_TR(t, "保存主题", "Save Theme"), 0, can_save);
    pxe_draw_button(surf, 120, y, 104, 24, CPTH_TR(t, "另存为...", "Save As..."), 0, can_saveas);
    pxe_draw_button(surf, 232, y, 104, 24, CPTH_TR(t, "删除主题", "Delete Theme"), 0, can_delete);
    pxe_draw_button(surf, 344, y, 104, 24, CPTH_TR(t, "恢复默认", "Restore Default"), 0, 1);

    /* Status line */
    int sy = L.actions_y + 28;
    if (t->notice[0] && !t->top_banner) {
        th_text_clip(surf, TH_M, sy, max_w, t->notice,
                     (t->notice_kind == 2) ? PXE_COL_DARK_RED :
                     (t->notice_kind == 1) ? PXE_COL_DARK_GREEN : PXE_COL_DARK_BLUE, 1);
    } else if (t->readonly) {
        pxe_draw_text_small(surf, TH_M, sy,
                            CPTH_TR(t, "系统盘为只读（LiveCD）：保存/另存为/删除已禁用，仍可切换内置主题。",
                                       "Read-only system disk (LiveCD): saving is disabled, built-in themes still apply."),
                            PXE_COL_BROWN);
    } else if (t->based_builtin && t->dirty) {
        pxe_draw_text_small(surf, TH_M, sy,
                            CPTH_TR(t, "内置主题只读，请使用「另存为...」保存修改。",
                                       "Built-in themes are read-only; use \"Save As...\"."),
                            PXE_COL_BROWN);
    }
}

/* Modal helper: draws a dialog frame with title bar and returns body origin. */
static void th_dialog_frame(const pxe_win_surface_t* surf, int dx, int dy, int dw, int dh,
                            const char* title) {
    if (pxe_ui_is_modern(surf)) {
        pxe_fill_rect(surf, dx, dy, dw, dh, pxe_ui_window_bg(surf));
        pxe_draw_rect(surf, dx, dy, dw, dh, pxe_ui_border_col(surf));
        pxe_fill_rect(surf, dx + 1, dy + 1, dw - 2, 20, pxe_ui_accent_col(surf));
        th_text_clip(surf, dx + 8, dy + 3, dw - 16, title, 0x00FFFFFFu, 0);
        return;
    }
    pxe_draw_bevel_box(surf, dx, dy, dw, dh, 0, PXE_COL_LIGHT_GRAY);
    pxe_fill_rect(surf, dx + 2, dy + 2, dw - 4, 18, PXE_COL_DARK_BLUE);
    th_text_clip(surf, dx + 8, dy + 3, dw - 16, title, PXE_COL_WHITE, 0);
}

static int th_wrap_text(const pxe_win_surface_t* surf, int x, int y, int max_w,
                        int max_lines, const char* text, uint32_t fg) {
    return cpanel_draw_text_wrapped(surf, x, y, max_w, max_lines, text, fg);
}

void cpanel_theme_render_modal(const cpanel_theme_t* t, const pxe_win_surface_t* surf) {
    if (!t || !surf || t->modal == CP_THEME_MODAL_NONE) return;
    int W = surf->width, H = surf->height;
    int dw, dh, dx, dy;
    switch (t->modal) {
        case CP_THEME_MODAL_UNSAVED: {
            dw = 380; dh = 132;
            dx = (W - dw) / 2; dy = (H - dh) / 2;
            th_dialog_frame(surf, dx, dy, dw, dh, CPTH_TR(t, "主题尚未保存", "Theme Not Saved"));
            char msg[320];
            snprintf(msg, sizeof(msg),
                     CPTH_TR(t, "你修改了当前主题。必须保存为主题文件才能保留这些修改，否则将还原为「%s」。",
                                "You changed the current theme. Save it to a theme file to keep it, otherwise it reverts to \"%s\"."),
                     t->base_name[0] ? t->base_name : (t->zh ? "上次主题" : "previous theme"));
            th_wrap_text(surf, dx + 12, dy + 26, dw - 24, 4, msg, PXE_COL_BLACK);
            pxe_draw_button(surf, dx + 12, dy + dh - 32, 132, 24,
                            CPTH_TR(t, "另存为主题...", "Save As Theme..."), 0, 1);
            pxe_draw_button(surf, dx + 150, dy + dh - 32, 136, 24,
                            CPTH_TR(t, "放弃修改并还原", "Discard Changes"), 0, 1);
            pxe_draw_button(surf, dx + 292, dy + dh - 32, 76, 24,
                            CPTH_TR(t, "继续编辑", "Keep Editing"), 0, 1);
            break;
        }
        case CP_THEME_MODAL_SAVEAS: {
            dw = 330; dh = 112;
            dx = (W - dw) / 2; dy = (H - dh) / 2;
            th_dialog_frame(surf, dx, dy, dw, dh, CPTH_TR(t, "另存为主题", "Save Theme As"));
            pxe_draw_text_small(surf, dx + 12, dy + 26,
                                CPTH_TR(t, "主题名 (1-48 字符，不能含 \\ / : * ? \" < > |):",
                                           "Theme name (1-48 chars, no \\ / : * ? \" < > |):"),
                                PXE_COL_BLACK);
            pxe_draw_bevel_box(surf, dx + 12, dy + 40, dw - 24, 20, 1, PXE_COL_WHITE);
            th_text_clip(surf, dx + 16, dy + 46, dw - 40, t->name_edit.text, PXE_COL_BLACK, 1);
            {
                int cx = dx + 16 + pxe_text_width_small(t->name_edit.text);
                if (cx > dx + dw - 18) cx = dx + dw - 18;
                pxe_draw_vline(surf, cx, dy + 45, 12, PXE_COL_BLACK);
            }
            if (t->name_error[0]) {
                th_text_clip(surf, dx + 12, dy + 62, dw - 24, t->name_error,
                             PXE_COL_DARK_RED, 1);
            }
            pxe_draw_button(surf, dx + 70, dy + dh - 28, 78, 22, CPTH_TR(t, "保存", "Save"), 0, 1);
            pxe_draw_button(surf, dx + 180, dy + dh - 28, 78, 22, CPTH_TR(t, "取消", "Cancel"), 0, 1);
            break;
        }
        case CP_THEME_MODAL_OVERWRITE: {
            dw = 320; dh = 100;
            dx = (W - dw) / 2; dy = (H - dh) / 2;
            th_dialog_frame(surf, dx, dy, dw, dh, CPTH_TR(t, "覆盖主题", "Overwrite Theme"));
            char msg[220];
            snprintf(msg, sizeof(msg),
                     CPTH_TR(t, "主题「%s」已存在，是否覆盖该主题文件？",
                                "Theme \"%s\" already exists. Overwrite it?"),
                     t->overwrite_name);
            th_wrap_text(surf, dx + 12, dy + 26, dw - 24, 3, msg, PXE_COL_BLACK);
            pxe_draw_button(surf, dx + 60, dy + dh - 30, 84, 22,
                            CPTH_TR(t, "覆盖", "Overwrite"), 0, 1);
            pxe_draw_button(surf, dx + 176, dy + dh - 30, 84, 22,
                            CPTH_TR(t, "取消", "Cancel"), 0, 1);
            break;
        }
        case CP_THEME_MODAL_CRYSTAL: {
            dw = 400; dh = 150;
            dx = (W - dw) / 2; dy = (H - dh) / 2;
            th_dialog_frame(surf, dx, dy, dw, dh,
                            CPTH_TR(t, "Neko Crystal 当前不可用", "Neko Crystal Unavailable"));
            char msg[400];
            snprintf(msg, sizeof(msg),
                     CPTH_TR(t, "当前显卡（%s）不支持 GPU 实时模糊合成，已改用 Neko Basic 样式显示。主题设置已保留，更换或启用支持的显卡（如 GeForce 6600LE 或 VMware SVGA 3D）后将自动启用。",
                                "The current GPU (%s) does not support real-time GPU blur compositing, so Neko Basic is shown instead. Your theme choice is preserved and will activate automatically with a supported GPU (e.g. GeForce 6600LE or VMware SVGA 3D)."),
                     t->gpu_name[0] ? t->gpu_name : "Unknown");
            th_wrap_text(surf, dx + 12, dy + 26, dw - 24, 6, msg, PXE_COL_BLACK);
            pxe_draw_button(surf, dx + dw / 2 - 36, dy + dh - 32, 72, 24,
                            CPTH_TR(t, "确定", "OK"), 0, 1);
            break;
        }
        case CP_THEME_MODAL_PATH: {
            const char* title = CPTH_TR(t, "选择壁纸文件", "Select Wallpaper");
            if (t->modal_path_target == CP_THEME_PATH_STARTUP) {
                title = CPTH_TR(t, "开机声音文件", "Startup Sound");
            } else if (t->modal_path_target == CP_THEME_PATH_SHUTDOWN) {
                title = CPTH_TR(t, "关机声音文件", "Shutdown Sound");
            }
            dw = 350; dh = 108;
            dx = (W - dw) / 2; dy = (H - dh) / 2;
            th_dialog_frame(surf, dx, dy, dw, dh, title);
            pxe_draw_text_small(surf, dx + 12, dy + 26,
                                CPTH_TR(t, "文件路径 (支持 %SYSTEM% 与 BMP/PNG/JPG/WAV):",
                                           "File path (%SYSTEM% and BMP/PNG/JPG/WAV):"),
                                PXE_COL_BLACK);
            pxe_draw_bevel_box(surf, dx + 12, dy + 40, dw - 24, 20, 1, PXE_COL_WHITE);
            th_text_clip(surf, dx + 16, dy + 46, dw - 40, t->path_edit.text, PXE_COL_BLACK, 1);
            {
                int cx = dx + 16 + pxe_text_width_small(t->path_edit.text);
                if (cx > dx + dw - 18) cx = dx + dw - 18;
                pxe_draw_vline(surf, cx, dy + 45, 12, PXE_COL_BLACK);
            }
            pxe_draw_button(surf, dx + 78, dy + dh - 28, 82, 22, CPTH_TR(t, "应用", "Apply"), 0, 1);
            pxe_draw_button(surf, dx + 190, dy + dh - 28, 82, 22, CPTH_TR(t, "取消", "Cancel"), 0, 1);
            break;
        }
        case CP_THEME_MODAL_ERROR: {
            dw = 360; dh = 122;
            dx = (W - dw) / 2; dy = (H - dh) / 2;
            th_dialog_frame(surf, dx, dy, dw, dh, t->modal_error_title);
            th_wrap_text(surf, dx + 12, dy + 26, dw - 24, 4, t->modal_error_msg, PXE_COL_BLACK);
            pxe_draw_button(surf, dx + dw / 2 - 36, dy + dh - 32, 72, 24,
                            CPTH_TR(t, "确定", "OK"), 0, 1);
            break;
        }
        case CP_THEME_MODAL_DELETE: {
            dw = 330; dh = 104;
            dx = (W - dw) / 2; dy = (H - dh) / 2;
            th_dialog_frame(surf, dx, dy, dw, dh, CPTH_TR(t, "删除主题", "Delete Theme"));
            char msg[240];
            snprintf(msg, sizeof(msg),
                     CPTH_TR(t, "删除主题文件「%s」？若为当前主题将切换回 Neko 基础。",
                                "Delete theme file \"%s\"? If it is active, Neko Basic is restored."),
                     t->base_name);
            th_wrap_text(surf, dx + 12, dy + 26, dw - 24, 3, msg, PXE_COL_BLACK);
            pxe_draw_button(surf, dx + 64, dy + dh - 30, 84, 22,
                            CPTH_TR(t, "删除", "Delete"), 0, 1);
            pxe_draw_button(surf, dx + 180, dy + dh - 30, 84, 22,
                            CPTH_TR(t, "取消", "Cancel"), 0, 1);
            break;
        }
        case CP_THEME_MODAL_COPY: {
            dw = 350; dh = 112;
            dx = (W - dw) / 2; dy = (H - dh) / 2;
            th_dialog_frame(surf, dx, dy, dw, dh, CPTH_TR(t, "应用主题", "Theme Applied"));
            th_wrap_text(surf, dx + 12, dy + 26, dw - 24, 2, t->modal_info, PXE_COL_BLACK);
            th_text_clip(surf, dx + 12, dy + 46, dw - 24, t->pending_copy_path, PXE_COL_DARK_GRAY, 1);
            pxe_draw_button(surf, dx + 70, dy + dh - 30, 84, 22,
                            CPTH_TR(t, "复制", "Copy"), 0, 1);
            pxe_draw_button(surf, dx + 190, dy + dh - 30, 96, 22,
                            CPTH_TR(t, "仅应用", "Apply Only"), 0, 1);
            break;
        }
        default:
            break;
    }
}

/* ---------------------------------------------------------------------- */
/* Event handling                                                          */
/* ---------------------------------------------------------------------- */
static void th_modal_rects(const cpanel_theme_t* t, int W, int H,
                           int* dx, int* dy, int* dw, int* dh) {
    int w = 360, h = 120;
    switch (t->modal) {
        case CP_THEME_MODAL_UNSAVED:   w = 380; h = 132; break;
        case CP_THEME_MODAL_SAVEAS:    w = 330; h = 112; break;
        case CP_THEME_MODAL_OVERWRITE: w = 320; h = 100; break;
        case CP_THEME_MODAL_CRYSTAL:   w = 400; h = 150; break;
        case CP_THEME_MODAL_PATH:      w = 350; h = 108; break;
        case CP_THEME_MODAL_ERROR:     w = 360; h = 122; break;
        case CP_THEME_MODAL_DELETE:    w = 330; h = 104; break;
        case CP_THEME_MODAL_COPY:      w = 350; h = 112; break;
        default: break;
    }
    *dw = w;
    *dh = h;
    *dx = (W - w) / 2;
    *dy = (H - h) / 2;
}

static void th_close_modal(cpanel_theme_t* t) {
    t->modal = CP_THEME_MODAL_NONE;
    t->modal_pending = CP_THEME_PENDING_NONE;
}

static int th_modal_event(cpanel_theme_t* t, const pxe_event_t* ev, int W, int H) {
    int dx, dy, dw, dh;
    th_modal_rects(t, W, H, &dx, &dy, &dw, &dh);
    int mx = ev->x, my = ev->y;
    int is_key = (ev->type == PXE_EV_KEY_DOWN);
    int is_click = (ev->type == PXE_EV_MOUSE_DOWN && (ev->buttons & PXE_BTN_LEFT));

    switch (t->modal) {
        case CP_THEME_MODAL_UNSAVED:
            if (is_key) {
                if (ev->key == PXE_KEY_ESC || ev->key == PXE_KEY_ENTER) {
                    th_close_modal(t); /* keep editing */
                }
                return 1;
            }
            if (is_click) {
                if (pxe_point_in_rect(mx, my, dx + 12, dy + dh - 32, 132, 24)) {
                    th_open_saveas(t); /* keeps modal_pending */
                } else if (pxe_point_in_rect(mx, my, dx + 150, dy + dh - 32, 136, 24)) {
                    th_discard_changes(t);
                    th_run_pending(t);
                } else if (pxe_point_in_rect(mx, my, dx + 292, dy + dh - 32, 76, 24)) {
                    th_close_modal(t);
                }
                return 1;
            }
            return 1;

        case CP_THEME_MODAL_SAVEAS:
            if (is_key) {
                if (ev->key == PXE_KEY_ESC) {
                    th_close_modal(t);
                    return 1;
                }
                if (ev->key == PXE_KEY_ENTER) {
                    th_try_saveas(t);
                    return 1;
                }
                if (th_edit_key(&t->name_edit, ev)) t->name_error[0] = '\0';
                return 1;
            }
            if (is_click) {
                if (pxe_point_in_rect(mx, my, dx + 70, dy + dh - 28, 78, 22)) {
                    th_try_saveas(t);
                } else if (pxe_point_in_rect(mx, my, dx + 180, dy + dh - 28, 78, 22)) {
                    th_close_modal(t);
                }
                return 1;
            }
            return 1;

        case CP_THEME_MODAL_OVERWRITE:
            if (is_key) {
                if (ev->key == PXE_KEY_ESC) t->modal = CP_THEME_MODAL_SAVEAS;
                else if (ev->key == PXE_KEY_ENTER) th_commit_saveas(t, t->overwrite_name);
                return 1;
            }
            if (is_click) {
                if (pxe_point_in_rect(mx, my, dx + 60, dy + dh - 30, 84, 22)) {
                    th_commit_saveas(t, t->overwrite_name);
                } else if (pxe_point_in_rect(mx, my, dx + 176, dy + dh - 30, 84, 22)) {
                    t->modal = CP_THEME_MODAL_SAVEAS;
                }
                return 1;
            }
            return 1;

        case CP_THEME_MODAL_CRYSTAL:
        case CP_THEME_MODAL_ERROR:
            if (is_key) {
                if (ev->key == PXE_KEY_ESC || ev->key == PXE_KEY_ENTER) {
                    t->modal = CP_THEME_MODAL_NONE;
                }
                return 1;
            }
            if (is_click) {
                int bw = (t->modal == CP_THEME_MODAL_CRYSTAL) ? 72 : 72;
                if (pxe_point_in_rect(mx, my, dx + dw / 2 - bw / 2, dy + dh - 32, bw, 24)) {
                    t->modal = CP_THEME_MODAL_NONE;
                }
                return 1;
            }
            return 1;

        case CP_THEME_MODAL_PATH:
            if (is_key) {
                if (ev->key == PXE_KEY_ESC) {
                    t->modal = CP_THEME_MODAL_NONE;
                    return 1;
                }
                if (ev->key == PXE_KEY_ENTER) {
                    th_commit_path_modal(t);
                    return 1;
                }
                (void)th_edit_key(&t->path_edit, ev);
                return 1;
            }
            if (is_click) {
                if (pxe_point_in_rect(mx, my, dx + 78, dy + dh - 28, 82, 22)) {
                    th_commit_path_modal(t);
                } else if (pxe_point_in_rect(mx, my, dx + 190, dy + dh - 28, 82, 22)) {
                    t->modal = CP_THEME_MODAL_NONE;
                }
                return 1;
            }
            return 1;

        case CP_THEME_MODAL_DELETE:
            if (is_key) {
                if (ev->key == PXE_KEY_ESC) t->modal = CP_THEME_MODAL_NONE;
                else if (ev->key == PXE_KEY_ENTER) th_confirm_delete(t);
                return 1;
            }
            if (is_click) {
                if (pxe_point_in_rect(mx, my, dx + 64, dy + dh - 30, 84, 22)) {
                    th_confirm_delete(t);
                } else if (pxe_point_in_rect(mx, my, dx + 180, dy + dh - 30, 84, 22)) {
                    t->modal = CP_THEME_MODAL_NONE;
                }
                return 1;
            }
            return 1;

        case CP_THEME_MODAL_COPY:
            if (is_key) {
                if (ev->key == PXE_KEY_ENTER) {
                    t->modal = CP_THEME_MODAL_NONE;
                    th_copy_pending_theme(t);
                } else if (ev->key == PXE_KEY_ESC) {
                    t->modal = CP_THEME_MODAL_NONE; /* apply only */
                }
                return 1;
            }
            if (is_click) {
                if (pxe_point_in_rect(mx, my, dx + 70, dy + dh - 30, 84, 22)) {
                    t->modal = CP_THEME_MODAL_NONE;
                    th_copy_pending_theme(t);
                } else if (pxe_point_in_rect(mx, my, dx + 190, dy + dh - 30, 96, 22)) {
                    t->modal = CP_THEME_MODAL_NONE;
                }
                return 1;
            }
            return 1;

        default:
            t->modal = CP_THEME_MODAL_NONE;
            return 1;
    }
}

static void th_apply_rgb_edit(cpanel_theme_t* t) {
    if (t->rgb_field < 1 || t->rgb_field > 3) return;
    int v = 0;
    int digits = 0;
    for (const char* p = t->rgb_edit.text; *p; p++) {
        if (*p < '0' || *p > '9') continue;
        v = v * 10 + (*p - '0');
        digits++;
        if (digits >= 3) break;
    }
    if (digits == 0) return;
    if (v > 255) v = 255;
    int shift = (3 - t->rgb_field) * 8;
    uint32_t nv = (t->desc.desktop_color & ~(0xFFu << shift)) | ((uint32_t)v << shift);
    nv &= 0x00FFFFFFu;
    if (nv != t->desc.desktop_color) {
        t->desc.desktop_color = nv;
        t->desc.desktop_mode = PXE_THEME_DESKTOP_COLOR;
        th_mark_changed(t);
    }
}

static void th_focus_rgb(cpanel_theme_t* t, int ch) {
    t->rgb_field = ch + 1;
    unsigned v = (t->desc.desktop_color >> (16 - ch * 8)) & 0xFFu;
    char buf[8];
    snprintf(buf, sizeof(buf), "%u", v);
    th_edit_init(&t->rgb_edit, buf, 3);
}

int cpanel_theme_event(cpanel_theme_t* t, const pxe_event_t* ev,
                       const pxe_win_surface_t* page_surf, const pxe_win_surface_t* win_surf) {
    if (!t || !ev || !win_surf) return 0;
    int W = win_surf->width, H = win_surf->height;
    if (t->modal != CP_THEME_MODAL_NONE) return th_modal_event(t, ev, W, H);

    /* Content coordinates (relative to the scrolled off-screen page canvas) */
    int cx = ev->x;
    int cy = ev->y - CPANEL_TAB_BAR_H + t->scroll_y;

    theme_layout_t L;
    th_layout(t, &L);
    int banner_h = (t->top_banner && t->notice[0]) ? 18 : 0;
    int cards_top = L.cards_top + banner_h;
    int cards_bottom = L.cards_bottom + banner_h;
    int bg_y = L.bg_y + banner_h;
    int vis_y = L.visual_y + banner_h;
    int snd_y = L.sound_y + banner_h;
    int act_y = L.actions_y + banner_h;
    (void)page_surf;

    /* ---- Wheel scrolling ---- */
    if (ev->type == PXE_EV_MOUSE_WHEEL && ev->arg0 != 0) {
        if (t->view_h > 0) {
            int max_sc = t->content_h - t->view_h;
            if (max_sc < 0) max_sc = 0;
            int ns = t->scroll_y - ev->arg0 * 30;
            if (ns < 0) ns = 0;
            if (ns > max_sc) ns = max_sc;
            if (ns != t->scroll_y) {
                t->scroll_y = ns;
                return 1;
            }
        }
        return 0;
    }

    /* ---- Slider dragging ---- */
    if (ev->type == PXE_EV_MOUSE_MOVE && (ev->buttons & PXE_BTN_LEFT)) {
        if (t->drag_glass) {
            int v = th_slider_value(cx, 326, 86, 1);
            int opacity = 100 - v;
            if (opacity != (int)t->desc.glass_opacity) {
                t->desc.glass_opacity = (uint8_t)opacity;
                th_mark_changed(t);
            }
            return 1;
        }
        if (t->drag_volume) {
            int v = th_slider_value(cx, TH_CTRL_X, 120, 1);
            if (v != (int)t->desc.sound_volume) {
                t->desc.sound_volume = (uint8_t)v;
                th_mark_changed(t);
            }
            return 1;
        }
        return 0;
    }
    if (ev->type == PXE_EV_MOUSE_UP) {
        if (t->drag_glass || t->drag_volume) {
            t->drag_glass = 0;
            t->drag_volume = 0;
            return 1;
        }
        return 0;
    }

    /* ---- Keyboard ---- */
    if (ev->type == PXE_EV_KEY_DOWN) {
        if (t->rgb_field > 0) {
            if (ev->key == PXE_KEY_ESC || ev->key == PXE_KEY_ENTER ||
                ev->key == PXE_KEY_TAB) {
                t->rgb_field = 0;
                return 1;
            }
            if (ev->key == PXE_KEY_BACKSPACE) {
                if (th_edit_key(&t->rgb_edit, ev)) th_apply_rgb_edit(t);
                return 1;
            }
            if (ev->key >= '0' && ev->key <= '9') {
                if (t->rgb_edit.len < 3) {
                    char ch = (char)ev->key;
                    if (th_edit_insert(&t->rgb_edit, &ch, 1)) th_apply_rgb_edit(t);
                }
                return 1;
            }
            return 1;
        }
        if (t->view_h > 0 && t->content_h > t->view_h) {
            int page = t->view_h > 60 ? (t->view_h - 40) : 40;
            int max_sc = t->content_h - t->view_h;
            int ns = t->scroll_y;
            if (ev->key == PXE_KEY_PGUP) ns -= page;
            else if (ev->key == PXE_KEY_PGDN) ns += page;
            else if (ev->key == PXE_KEY_HOME) ns = 0;
            else if (ev->key == PXE_KEY_END) ns = max_sc;
            else return 0;
            if (ns < 0) ns = 0;
            if (ns > max_sc) ns = max_sc;
            if (ns != t->scroll_y) {
                t->scroll_y = ns;
                return 1;
            }
        }
        return 0;
    }

    if (ev->type != PXE_EV_MOUSE_DOWN || !(ev->buttons & PXE_BTN_LEFT)) return 0;

    /* ---- Theme cards ---- */
    if (cy >= cards_top && cy < cards_bottom) {
        int col = (cx - TH_M) / TH_CARD_STRIDE_X;
        int row = (cy - cards_top) / TH_CARD_STRIDE_Y;
        if (col >= 0 && col < TH_CARDS_PER_ROW && row >= 0) {
            int idx = row * TH_CARDS_PER_ROW + col;
            int total = t->entry_count + (t->dirty ? 1 : 0);
            int cell_x = TH_M + col * TH_CARD_STRIDE_X;
            int cell_y = cards_top + row * TH_CARD_STRIDE_Y;
            if (idx >= 0 && idx < total &&
                cx >= cell_x && cx < cell_x + TH_CARD_FRAME_W &&
                cy >= cell_y && cy < cell_y + TH_CARD_STRIDE_Y - 2) {
                if (t->rgb_field > 0) t->rgb_field = 0;
                if (idx >= t->entry_count) return 1; /* virtual unsaved card */
                if (t->dirty) {
                    t->modal = CP_THEME_MODAL_UNSAVED;
                    t->modal_pending = CP_THEME_PENDING_CARD;
                    t->modal_pending_card = idx;
                    return 1;
                }
                if (idx != t->selected ||
                    memcmp(&t->entries[idx].desc, &t->desc, sizeof(t->desc)) != 0) {
                    th_apply_entry(t, idx);
                }
                return 1;
            }
        }
    }

    /* ---- Background section ---- */
    if (cy >= bg_y - 4 && cy < bg_y + TH_BG_H) {
        /* mode toggle */
        if (pxe_point_in_rect(cx, cy, TH_CTRL_X, bg_y, 92, 20)) {
            if (t->rgb_field > 0) t->rgb_field = 0;
            if (t->desc.desktop_mode == PXE_THEME_DESKTOP_WALLPAPER) {
                t->desc.desktop_mode = PXE_THEME_DESKTOP_COLOR;
            } else {
                t->desc.desktop_mode = PXE_THEME_DESKTOP_WALLPAPER;
                if (t->desc.wallpaper_path[0] == '\0') {
                    pxe_theme_path_expand("%SYSTEM%\\wallpapers\\neko_aurora.png", t->drive,
                                          t->desc.wallpaper_path,
                                          sizeof(t->desc.wallpaper_path));
                }
            }
            th_mark_changed(t);
            return 1;
        }
        if (t->desc.desktop_mode == PXE_THEME_DESKTOP_WALLPAPER) {
            for (int i = 0; i < 5; i++) {
                int bx = 186 + i * 52;
                if (pxe_point_in_rect(cx, cy, bx, bg_y, 48, 20)) {
                    if (t->rgb_field > 0) t->rgb_field = 0;
                    if (t->desc.wallpaper_mode != (uint8_t)i) {
                        t->desc.wallpaper_mode = (uint8_t)i;
                        th_mark_changed(t);
                    }
                    return 1;
                }
            }
            if (pxe_point_in_rect(cx, cy, TH_CTRL_X, bg_y + 26, 296, 20) ||
                pxe_point_in_rect(cx, cy, 390, bg_y + 26, 58, 20)) {
                if (t->rgb_field > 0) t->rgb_field = 0;
                th_open_path_modal(t, CP_THEME_PATH_WALLPAPER);
                return 1;
            }
        }
        /* 12 solid colour presets */
        for (int i = 0; i < TH_BG_PRESET_COUNT; i++) {
            int sx = TH_CTRL_X + i * 18;
            if (pxe_point_in_rect(cx, cy, sx - 1, bg_y + 50, 16, 20)) {
                if (t->rgb_field > 0) t->rgb_field = 0;
                t->desc.desktop_color = k_bg_presets[i];
                t->desc.desktop_mode = PXE_THEME_DESKTOP_COLOR;
                th_mark_changed(t);
                return 1;
            }
        }
        /* RGB fields */
        for (int ch = 0; ch < 3; ch++) {
            int bx = TH_CTRL_X + ch * 62;
            if (pxe_point_in_rect(cx, cy, bx + 10, bg_y + 78, 46, 22)) {
                th_focus_rgb(t, ch);
                return 1;
            }
        }
        if (t->rgb_field > 0) t->rgb_field = 0;
    }

    /* ---- Visual effects section ---- */
    if (cy >= vis_y - 4 && cy < vis_y + TH_VISUAL_H) {
        static const uint8_t k_tier_order[3] = {
            PXE_THEME_TIER_NEKO_BASIC, PXE_THEME_TIER_NEKO_CRYSTAL, PXE_THEME_TIER_CLASSIC
        };
        for (int i = 0; i < 3; i++) {
            int bx = TH_CTRL_X + i * 122;
            if (pxe_point_in_rect(cx, cy, bx, vis_y, 116, 22)) {
                if (t->rgb_field > 0) t->rgb_field = 0;
                uint8_t tier = k_tier_order[i];
                if (t->desc.tier != tier) {
                    t->desc.tier = tier;
                    if (tier == PXE_THEME_TIER_CLASSIC) {
                        t->desc.font_aa = PXE_FONT_AA_BITMAP;
                    } else {
                        if (t->desc.font_aa == PXE_FONT_AA_BITMAP) {
                            t->desc.font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
                        }
                        /* Guard against a hidden glass frame when the base
                         * theme came from a Classic theme with opacity 0. */
                        if (t->desc.glass_opacity < 20) {
                            t->desc.glass_opacity =
                                (tier == PXE_THEME_TIER_NEKO_CRYSTAL) ? 50 : 55;
                        }
                    }
                    th_mark_changed(t);
                }
                return 1;
            }
        }
        for (int i = 0; i < TH_GLASS_PRESET_COUNT; i++) {
            int sx = TH_CTRL_X + i * 22;
            if (pxe_point_in_rect(cx, cy, sx - 1, vis_y + 42, 18, 22)) {
                if (t->rgb_field > 0) t->rgb_field = 0;
                if (t->desc.glass_color != k_glass_presets[i]) {
                    t->desc.glass_color = k_glass_presets[i];
                    th_mark_changed(t);
                }
                return 1;
            }
        }
        if (pxe_point_in_rect(cx, cy, 320, vis_y + 45, 96, 20)) {
            t->drag_glass = 1;
            int v = th_slider_value(cx, 326, 86, 1);
            int opacity = 100 - v;
            if (opacity != (int)t->desc.glass_opacity) {
                t->desc.glass_opacity = (uint8_t)opacity;
                th_mark_changed(t);
            }
            return 1;
        }
        if (pxe_point_in_rect(cx, cy, TH_CTRL_X, vis_y + 68, 156, 22)) {
            if (t->rgb_field > 0) t->rgb_field = 0;
            int cur = 0;
            for (int i = 0; i < 4; i++) {
                if (k_font_aa_order[i] == t->desc.font_aa) { cur = i; break; }
            }
            uint8_t next = k_font_aa_order[(cur + 1) % 4];
            if (next != t->desc.font_aa) {
                t->desc.font_aa = next;
                th_mark_changed(t);
            }
            return 1;
        }
        if (t->rgb_field > 0) t->rgb_field = 0;
    }

    /* ---- System sounds section ---- */
    if (cy >= snd_y - 4 && cy < snd_y + TH_SOUND_H) {
        for (int i = 0; i < 3; i++) {
            int bx = TH_CTRL_X + i * 102;
            if (pxe_point_in_rect(cx, cy, bx, snd_y, 98, 22)) {
                if (t->rgb_field > 0) t->rgb_field = 0;
                if (t->desc.sound_scheme != (uint8_t)i) {
                    t->desc.sound_scheme = (uint8_t)i;
                    th_mark_changed(t);
                }
                return 1;
            }
        }
        if (pxe_point_in_rect(cx, cy, TH_CTRL_X, snd_y + 26, 226, 20) ||
            pxe_point_in_rect(cx, cy, 318, snd_y + 26, 44, 20)) {
            if (t->rgb_field > 0) t->rgb_field = 0;
            th_open_path_modal(t, CP_THEME_PATH_STARTUP);
            return 1;
        }
        if (pxe_point_in_rect(cx, cy, 366, snd_y + 26, 56, 20)) {
            th_preview_sound(t, 1);
            return 1;
        }
        if (pxe_point_in_rect(cx, cy, TH_CTRL_X, snd_y + 52, 226, 20) ||
            pxe_point_in_rect(cx, cy, 318, snd_y + 52, 44, 20)) {
            if (t->rgb_field > 0) t->rgb_field = 0;
            th_open_path_modal(t, CP_THEME_PATH_SHUTDOWN);
            return 1;
        }
        if (pxe_point_in_rect(cx, cy, 366, snd_y + 52, 56, 20)) {
            th_preview_sound(t, 0);
            return 1;
        }
        if (pxe_point_in_rect(cx, cy, 84, snd_y + 80, 128, 20)) {
            t->drag_volume = 1;
            int v = th_slider_value(cx, TH_CTRL_X, 120, 1);
            if (v != (int)t->desc.sound_volume) {
                t->desc.sound_volume = (uint8_t)v;
                th_mark_changed(t);
            }
            return 1;
        }
        if (t->rgb_field > 0) t->rgb_field = 0;
    }

    /* ---- Action buttons ---- */
    if (pxe_point_in_rect(cx, cy, 8, act_y, 448, 24)) {
        if (t->rgb_field > 0) t->rgb_field = 0;
        if (cx < 120) {
            th_action_save(t);
        } else if (cx < 232) {
            th_open_saveas(t);
        } else if (cx < 344) {
            th_action_delete(t);
        } else {
            if (t->dirty) {
                t->modal = CP_THEME_MODAL_UNSAVED;
                t->modal_pending = CP_THEME_PENDING_DEFAULT;
            } else {
                th_apply_builtin(t, 1);
            }
        }
        return 1;
    }

    /* Clicking anywhere else clears the RGB field focus */
    if (t->rgb_field > 0) {
        t->rgb_field = 0;
        return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Tick & public API                                                       */
/* ---------------------------------------------------------------------- */
int cpanel_theme_tick(cpanel_theme_t* t) {
    if (!t) return 0;
    pxe_basic_sysinfo_t info;
    if (pxe_sys_get_basic_info(&info) != 0) return 0;
    int changed = (info.ui_theme_active != t->info.ui_theme_active ||
                   info.ui_theme_pref != t->info.ui_theme_pref ||
                   info.ui_lang != t->info.ui_lang ||
                   info.wallpaper_active != t->info.wallpaper_active ||
                   info.wallpaper_mode != t->info.wallpaper_mode);
    if (!changed) return 0;
    t->info = info;
    t->zh = (info.ui_lang != PXE_LANG_EN);
    t->pref_tier = info.ui_theme_pref;
    t->active_tier = info.ui_theme_active;
    if (!t->dirty) {
        th_sync_current(t);
    }
    return 1;
}

void cpanel_theme_set_zh(cpanel_theme_t* t, int zh) {
    if (t) t->zh = zh;
}

void cpanel_theme_init(cpanel_theme_t* t, int zh) {
    if (!t) return;
    memset(t, 0, sizeof(*t));
    t->zh = zh;
    t->want_tab = -1;
    t->base_selected = -1;
    t->entries = (pxe_theme_entry_t*)malloc(sizeof(pxe_theme_entry_t) * CP_THEME_MAX_ENTRIES);
    t->thumb_buf = (uint32_t*)malloc(sizeof(uint32_t) * (size_t)CP_THEME_THUMB_SLOTS *
                                     (size_t)(CP_THEME_THUMB_W * CP_THEME_THUMB_H));
    th_invalidate_thumbs(t);
    th_sync_sysinfo(t);
    th_rescan(t);
    th_sync_current(t);
}

void cpanel_theme_on_show(cpanel_theme_t* t) {
    if (!t) return;
    th_sync_sysinfo(t);
    th_rescan(t);
    if (!t->dirty) th_sync_current(t);
}

void cpanel_theme_redraw(cpanel_theme_t* t) {
    if (!t) return;
    th_sync_sysinfo(t);
    th_rescan(t);
    if (!t->dirty) th_sync_current(t);
}

void cpanel_theme_close(cpanel_theme_t* t) {
    if (!t) return;
    if (t->session_active) {
        (void)pxe_theme_ctl(PXE_THEME_REVERT, (const pxe_theme_desc_t*)0, (const char*)0);
        t->session_active = 0;
    }
    if (t->entries) {
        free(t->entries);
        t->entries = (pxe_theme_entry_t*)0;
    }
    if (t->thumb_buf) {
        free(t->thumb_buf);
        t->thumb_buf = (uint32_t*)0;
    }
}

int cpanel_theme_request_close(cpanel_theme_t* t) {
    if (!t) return 1;
    /* While a save dialog is open the window close request is swallowed. */
    if (t->modal == CP_THEME_MODAL_SAVEAS || t->modal == CP_THEME_MODAL_OVERWRITE) return 0;
    if (t->dirty) {
        t->modal = CP_THEME_MODAL_UNSAVED;
        t->modal_pending = CP_THEME_PENDING_CLOSE;
        return 0;
    }
    if (t->session_active) {
        (void)pxe_theme_ctl(PXE_THEME_REVERT, (const pxe_theme_desc_t*)0, (const char*)0);
        t->session_active = 0;
    }
    return 1;
}

int cpanel_theme_request_tab(cpanel_theme_t* t, int target_tab) {
    if (!t) return 1;
    if (t->dirty) {
        t->modal = CP_THEME_MODAL_UNSAVED;
        t->modal_pending = CP_THEME_PENDING_TAB;
        t->modal_pending_tab = target_tab;
        return 0;
    }
    return 1;
}
