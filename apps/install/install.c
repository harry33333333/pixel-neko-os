#include <pxe/abi.h>
#include <pxe/sys.h>
#include <pxe/gui.h>
#include <pxe/gfx.h>
#include <pxe/fs.h>
#include <pxe/mem.h>
#include <pxe/str.h>
#include <pxe/ring0.h>

#include "../../boot/limine/limine-bios-hdd.h"

#define PART_FS_UNKNOWN 0
#define PART_FS_FAT12   1
#define PART_FS_FAT16   2
#define PART_FS_FAT32   3

#define BLK_TYPE_FLOPPY 1
#define BLK_TYPE_ATAPI  3
#define BLK_TYPE_MEMORY 6

#define MAX_RAW_PARTS   32
#define MAX_DIRS        96
#define MAX_FILES       384
#define MAX_LOG_LINES   48

#define STATE_IDLE       0
#define STATE_INSTALLING 1
#define STATE_DONE       2
#define STATE_ERROR      3

#define ROW_H 21
#define SB_W  14

typedef enum {
    STEP_WELCOME = 0,
    STEP_SELECT,
    STEP_REINSTALL_WARN,
    STEP_FORMAT,
    STEP_CONFIRM,
    STEP_PROGRESS,
    STEP_COMPLETE
} install_step_t;

typedef struct {
    char rel[160];
} rel_path_t;

typedef struct {
    char     rel[160];
    uint64_t size;
} copy_item_t;

typedef struct {
    int win_id;
    pxe_win_surface_t surf;

    pxe_basic_sysinfo_t sysinfo;
    pxe_r0_part_info_t  parts[MAX_RAW_PARTS];
    int part_count;
    int sel_part;
    int part_scroll;

    int  fs_choice; /* 3=FAT32, 2=FAT16, 0=Skip Format */
    char preserved_label[32];
    char volume_label[16];
    int  label_focused;
    int  label_modified;
    int  label_part_disk;
    uint64_t label_part_lba;

    int  state;
    int  progress;
    char stage[64];
    char status_detail[80];

    char logs[MAX_LOG_LINES][84];
    int  log_count;

    install_step_t step;
    int install_mode;
    int skip_format;
    int reinstall_ack;
    int install_error;
    int zh;
    uint8_t existing_on_disk[MAX_RAW_PARTS];
    uint8_t existing_on_target[MAX_RAW_PARTS];
    char existing_letter[MAX_RAW_PARTS];
} installer_t;

static uint32_t get_le32(const uint8_t* p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t* p) {
    uint64_t lo = (uint64_t)get_le32(p);
    uint64_t hi = (uint64_t)get_le32(p + 4);
    return lo | (hi << 32);
}

static void put_le16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t* p, uint64_t v) {
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static uint32_t crc32_ieee(const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static int ends_with_ci(const char* s, const char* suf) {
    size_t sl = strlen(s);
    size_t tl = strlen(suf);
    if (sl < tl) return 0;
    return strcasecmp(s + sl - tl, suf) == 0;
}

static int starts_with_ci(const char* s, const char* prefix) {
    while (*prefix) {
        char left = *s++;
        char right = *prefix++;
        if (left >= 'A' && left <= 'Z') left = (char)(left + 32);
        if (right >= 'A' && right <= 'Z') right = (char)(right + 32);
        if (!left || left != right) return 0;
    }
    return 1;
}

static void add_log(installer_t* inst, const char* msg) {
    if (inst->log_count >= MAX_LOG_LINES) {
        for (int i = 1; i < MAX_LOG_LINES; i++) {
            memcpy(inst->logs[i - 1], inst->logs[i], sizeof(inst->logs[0]));
        }
        inst->log_count = MAX_LOG_LINES - 1;
    }
    snprintf(inst->logs[inst->log_count], sizeof(inst->logs[0]), "%s", msg);
    inst->log_count++;
    pxe_debug_log(msg);
}

static void fmt_sectors(uint64_t sectors, char* out, size_t cap) {
    uint64_t mb = (sectors * 512ull) / (1024ull * 1024ull);
    if (mb >= 1024ull) {
        snprintf(out, cap, "%u.%u GB",
                 (unsigned)(mb / 1024ull),
                 (unsigned)(((mb % 1024ull) * 10ull) / 1024ull));
    } else {
        snprintf(out, cap, "%u MB", (unsigned)mb);
    }
}

#define RGB_COL(hex24) (0xFF000000u | (uint32_t)(hex24))

typedef struct {
    int cw, ch;
    int card_x, card_y, card_w, card_h;
    int hdr_h, step_h;
    int body_x, body_y, body_w, body_h;
    int foot_y, foot_h;
    int back_x, back_y, back_w, back_h;
    int next_x, next_y, next_w, next_h;
    int exit_x, exit_y, exit_w, exit_h;
    int shut_x, shut_y, shut_w, shut_h;
    int wbtn_x, wbtn_y, wbtn_w, wbtn_h;
    int list_x, list_y, list_w, list_h, vis_rows;
    int ref_x, ref_y, ref_w, ref_h;
    int init_x, init_y, init_w, init_h;
    int fcard_x, fcard_w, fcard_h, fcard_y0, fcard_y1, fcard_y2;
    int lbl_x, lbl_y, lbl_w, lbl_h;
} nt6_layout_t;

static int part_supports_fat32(const pxe_r0_part_info_t* p) {
    return p && p->total_sectors >= 65536ull;
}

static int part_supports_fat16(const pxe_r0_part_info_t* p) {
    return p && p->total_sectors <= 4194304ull;
}

static int part_supports_skip_fmt(const pxe_r0_part_info_t* p) {
    return p && (p->fs_type == PART_FS_FAT16 || p->fs_type == PART_FS_FAT32);
}

static void calc_nt6_layout(const pxe_win_surface_t* surf, nt6_layout_t* l) {
    memset(l, 0, sizeof(*l));
    l->cw = (surf && surf->width > 0) ? surf->width : 1022;
    l->ch = (surf && surf->height > 0) ? surf->height : 728;

    int compact = (l->cw < 720 || l->ch < 500);
    if (l->cw >= 920) {
        l->card_w = 820;
    } else if (l->cw >= 730) {
        l->card_w = 700;
    } else {
        l->card_w = l->cw - 14;
    }
    if (l->card_w > l->cw - 8) l->card_w = l->cw - 8;

    if (l->ch >= 640) {
        l->card_h = 560;
    } else if (l->ch >= 520) {
        l->card_h = 486;
    } else {
        l->card_h = l->ch - 14;
    }
    if (l->card_h > l->ch - 8) l->card_h = l->ch - 8;

    l->card_x = (l->cw - l->card_w) / 2;
    l->card_y = (l->ch >= 520) ? ((l->ch - l->card_h) / 2 + 8) : ((l->ch - l->card_h) / 2 + 4);
    if (l->card_y + l->card_h > l->ch - 4) l->card_y = l->ch - l->card_h - 4;
    if (l->card_y < 4) l->card_y = 4;

    l->hdr_h  = compact ? 42 : 48;
    l->step_h = compact ? 22 : 26;
    l->foot_h = compact ? 38 : 44;
    l->foot_y = l->card_y + l->card_h - l->foot_h;

    int pad_x = compact ? 14 : 20;
    l->body_x = l->card_x + pad_x;
    l->body_y = l->card_y + l->hdr_h + l->step_h + (compact ? 8 : 10);
    l->body_w = l->card_w - pad_x * 2;
    l->body_h = l->foot_y - l->body_y - (compact ? 6 : 8);

    int btn_h = compact ? 24 : 26;
    int by = l->foot_y + (l->foot_h - btn_h) / 2;
    l->back_w = 94;  l->back_h = btn_h;
    l->back_x = l->card_x + 14; l->back_y = by;

    l->exit_w = 82;  l->exit_h = btn_h;
    l->exit_x = l->back_x + l->back_w + 10; l->exit_y = by;

    l->next_w = 136; l->next_h = btn_h;
    l->next_x = l->card_x + l->card_w - l->next_w - 14; l->next_y = by;

    l->shut_w = 104; l->shut_h = btn_h;
    l->shut_x = l->next_x - l->shut_w - 10; l->shut_y = by;

    /* Welcome "Install now" CTA inside right pane */
    int lw = compact ? 152 : 174;
    l->wbtn_w = compact ? 160 : 176;
    l->wbtn_h = compact ? 30 : 34;
    l->wbtn_x = l->body_x + lw + (compact ? 16 : 22);
    l->wbtn_y = l->body_y + l->body_h - (compact ? 38 : 54);

    /* Partition table & refresh/init controls */
    l->ref_w  = 84;  l->ref_h  = 22;
    l->ref_x  = l->body_x + l->body_w - l->ref_w;
    l->ref_y  = l->body_y + 2;
    l->init_w = 98;  l->init_h = 22;
    l->init_x = l->ref_x - l->init_w - 8;
    l->init_y = l->ref_y;

    l->list_x = l->body_x;
    l->list_y = l->body_y + (compact ? 60 : 66);
    l->list_w = l->body_w - SB_W;
    l->list_h = l->body_h - (compact ? 122 : 138);
    if (l->list_h < 96) l->list_h = 96;
    l->vis_rows = (l->list_h - 4) / ROW_H;
    if (l->vis_rows < 1) l->vis_rows = 1;

    /* Format radio cards & volume label box */
    int card_gap = compact ? 6 : 8;
    l->fcard_x  = l->body_x;
    l->fcard_w  = l->body_w;
    l->fcard_h  = compact ? 48 : 58;
    l->fcard_y0 = l->body_y + (compact ? 36 : 42);
    l->fcard_y1 = l->fcard_y0 + l->fcard_h + card_gap;
    l->fcard_y2 = l->fcard_y1 + l->fcard_h + card_gap;
    l->lbl_x    = l->body_x + (compact ? 104 : 124);
    l->lbl_y    = l->fcard_y2 + l->fcard_h + (compact ? 10 : 14);
    l->lbl_w    = compact ? 156 : 186;
    l->lbl_h    = 24;
}

static void format_preserved_label(const pxe_r0_part_info_t* p, char* out, size_t out_sz) {
    if (!p || !p->label[0] || strcasecmp(p->label, "NO NAME") == 0) {
        snprintf(out, out_sz, "%s", "Unlabeled (Preserved)");
    } else {
        snprintf(out, out_sz, "%s", p->label);
    }
}

static int is_valid_fat_label_char(int ch) {
    if (ch < 0x20 || ch >= 0x7F) return 0;
    if (ch == '*' || ch == '?' || ch == '/' || ch == '\\' || ch == '|' ||
        ch == ',' || ch == '.' || ch == ';' || ch == ':' || ch == '+' ||
        ch == '=' || ch == '[' || ch == ']' || ch == '<' || ch == '>' ||
        ch == '"') {
        return 0;
    }
    return 1;
}

static void init_default_volume_label(const pxe_r0_part_info_t* p, char out[16]) {
    memset(out, 0, 16);
    if (p && p->label[0] && strcasecmp(p->label, "NO NAME") != 0) {
        int pos = 0;
        for (int i = 0; p->label[i] && pos < 11; i++) {
            int c = (unsigned char)p->label[i];
            if (!is_valid_fat_label_char(c)) continue;
            if (c >= 'a' && c <= 'z') c -= 32;
            out[pos++] = (char)c;
        }
        while (pos > 0 && out[pos - 1] == ' ') out[--pos] = '\0';
        if (pos > 0) return;
    }
    snprintf(out, 16, "%s", "PIXELNEKO");
}

static void sync_fs_choice_to_selection(installer_t* inst) {
    if (inst->sel_part < 0 || inst->sel_part >= inst->part_count) {
        snprintf(inst->preserved_label, sizeof(inst->preserved_label), "%s", "Unlabeled (Preserved)");
        return;
    }
    const pxe_r0_part_info_t* p = &inst->parts[inst->sel_part];
    format_preserved_label(p, inst->preserved_label, sizeof(inst->preserved_label));
    if (!inst->label_modified ||
        inst->label_part_disk != p->disk_index ||
        inst->label_part_lba != p->start_lba) {
        init_default_volume_label(p, inst->volume_label);
        inst->label_modified = 0;
        inst->label_part_disk = p->disk_index;
        inst->label_part_lba = p->start_lba;
    }
    if (inst->skip_format) {
        if (part_supports_skip_fmt(p)) {
            inst->fs_choice = 0;
            return;
        }
        inst->skip_format = 0;
    }
    if (inst->fs_choice == 0) {
        inst->fs_choice = part_supports_fat32(p) ? PART_FS_FAT32 : PART_FS_FAT16;
    } else if (inst->fs_choice == PART_FS_FAT32 && !part_supports_fat32(p)) {
        inst->fs_choice = PART_FS_FAT16;
    } else if (inst->fs_choice == PART_FS_FAT16 && !part_supports_fat16(p)) {
        inst->fs_choice = PART_FS_FAT32;
    }
}

static void detect_existing_os(installer_t* inst) {
    for (int i = 0; i < MAX_RAW_PARTS; i++) {
        inst->existing_on_disk[i] = 0;
        inst->existing_on_target[i] = 0;
        inst->existing_letter[i] = 0;
    }
    for (int i = 0; i < inst->part_count; i++) {
        char letter = inst->parts[i].mounted_letter;
        if (!letter) continue;
        char kpath[48], ppath[48];
        pxe_dirent_t st;
        snprintf(kpath, sizeof(kpath), "%c:\\boot\\kernel.elf", letter);
        snprintf(ppath, sizeof(ppath), "%c:\\system\\PAYLOAD.TXT", letter);
        if (pxe_stat(kpath, &st) == 0 && !st.is_dir && st.size > 0 &&
            pxe_stat(ppath, &st) == 0 && !st.is_dir && st.size > 0) {
            inst->existing_on_target[i] = 1;
            inst->existing_letter[i] = letter;
            for (int j = 0; j < inst->part_count; j++) {
                if (inst->parts[j].disk_index == inst->parts[i].disk_index) {
                    inst->existing_on_disk[j] = 1;
                    if (!inst->existing_letter[j]) inst->existing_letter[j] = letter;
                }
            }
        }
    }
}

static void refresh_partitions(installer_t* inst) {
    pxe_sys_get_basic_info(&inst->sysinfo);

    pxe_r0_part_info_t raw[MAX_RAW_PARTS];
    memset(raw, 0, sizeof(raw));
    int n = pxe_r0_enum_disks_and_parts(raw, MAX_RAW_PARTS);
    inst->part_count = 0;

    for (int i = 0; i < n && inst->part_count < MAX_RAW_PARTS; i++) {
        const pxe_r0_part_info_t* r = &raw[i];
        if (r->disk_type == BLK_TYPE_FLOPPY ||
            r->disk_type == BLK_TYPE_ATAPI ||
            r->disk_type == BLK_TYPE_MEMORY) {
            continue;
        }
        if (r->is_removable || r->is_efi_system) continue;
        if (r->total_sectors < 16384ull) continue;
        inst->parts[inst->part_count++] = *r;
    }

    if (inst->part_count == 0) {
        inst->sel_part = -1;
        inst->part_scroll = 0;
    } else {
        if (inst->sel_part < 0 || inst->sel_part >= inst->part_count) {
            inst->sel_part = 0;
        }
    }
    detect_existing_os(inst);
    sync_fs_choice_to_selection(inst);
}

static void draw_nt6_btn(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                         const char* label, int style, int enabled) {
    /* style: 0=silver neutral, 1=NT6 blue primary, 2=NT6 green confirm */
    uint32_t bg, border, hi, fg;
    if (!enabled) {
        bg = RGB_COL(0xDFE4EA);
        border = RGB_COL(0x9AA5B1);
        hi = RGB_COL(0xEDF1F5);
        fg = RGB_COL(0x7B8794);
    } else if (style == 1) {
        bg = RGB_COL(0x0B5ED7);
        border = RGB_COL(0x083B8A);
        hi = RGB_COL(0x4B8DF0);
        fg = RGB_COL(0xFFFFFF);
    } else if (style == 2) {
        bg = RGB_COL(0x168A3E);
        border = RGB_COL(0x0E5C29);
        hi = RGB_COL(0x47B86C);
        fg = RGB_COL(0xFFFFFF);
    } else {
        bg = RGB_COL(0xE8EEF4);
        border = RGB_COL(0x7D8C9C);
        hi = RGB_COL(0xFFFFFF);
        fg = RGB_COL(0x102A43);
    }
    pxe_fill_rect(surf, x, y, w, h, bg);
    if (h > 6) {
        pxe_fill_rect(surf, x + 1, y + 1, w - 2, 2, hi);
    }
    pxe_draw_rect(surf, x, y, w, h, border);
    if (label && label[0]) {
        int tw = pxe_text_width(label);
        if (tw <= w - 8) {
            pxe_draw_text(surf, x + (w - tw) / 2, y + (h - 16) / 2, label, fg);
        } else {
            int sw = pxe_text_width_small(label);
            pxe_draw_text_small(surf, x + (w - sw) / 2, y + (h - 8) / 2, label, fg);
        }
    }
}

static void draw_nt6_backdrop(const pxe_win_surface_t* surf, const installer_t* inst) {
    int bands = 16;
    int band_h = (surf->height + bands - 1) / bands;
    for (int i = 0; i < bands; i++) {
        uint32_t r = (uint32_t)(8 + (i < 8 ? i * 2 : (15 - i) * 2));
        uint32_t g = (uint32_t)(48 + (i < 8 ? i * 7 : (15 - i) * 5));
        uint32_t b = (uint32_t)(78 + (i < 8 ? i * 8 : (15 - i) * 6));
        int yy = i * band_h;
        pxe_fill_rect(surf, 0, yy, surf->width, band_h, RGB_COL((r << 16) | (g << 8) | b));
    }
    /* Subtle NT6 diagonal aurora accent strips */
    pxe_fill_rect(surf, 0, 0, surf->width, 4, RGB_COL(0x38BDF8));
    char brand[96];
    snprintf(brand, sizeof(brand), "Pixel Neko OS Setup  |  Build %s",
             inst->sysinfo.os_build[0] ? inst->sysinfo.os_build : "26A454a4");
    pxe_draw_text_small(surf, 18, 12, brand, RGB_COL(0xE0F2FE));
    if (inst->install_mode) {
        const char* hint = "Use Apple Menu to Restart / Shut Down";
        int hw = pxe_text_width_small(hint);
        if (surf->width - hw - 18 > 280) {
            pxe_draw_text_small(surf, surf->width - hw - 18, 12, hint, RGB_COL(0xBAE6FD));
        }
    }
}

static void draw_neko_badge(const pxe_win_surface_t* surf, int x, int y) {
    pxe_fill_rect(surf, x,      y,      14, 14, RGB_COL(0xDC2626));
    pxe_fill_rect(surf, x + 14, y,      14, 14, RGB_COL(0x16A34A));
    pxe_fill_rect(surf, x,      y + 14, 14, 14, RGB_COL(0x2563EB));
    pxe_fill_rect(surf, x + 14, y + 14, 14, 14, RGB_COL(0xEAB308));
    pxe_draw_rect(surf, x, y, 28, 28, RGB_COL(0x0F172A));
    pxe_fill_rect(surf, x + 9, y + 9, 10, 10, RGB_COL(0xFFFFFF));
    pxe_put_pixel(surf, x + 10, y + 8, RGB_COL(0xFFFFFF));
    pxe_put_pixel(surf, x + 17, y + 8, RGB_COL(0xFFFFFF));
    pxe_put_pixel(surf, x + 12, y + 12, RGB_COL(0x0F172A));
    pxe_put_pixel(surf, x + 15, y + 12, RGB_COL(0x0F172A));
    pxe_put_pixel(surf, x + 13, y + 15, RGB_COL(0x0F172A));
}

static void render_step_welcome(const pxe_win_surface_t* surf, const installer_t* inst,
                                const nt6_layout_t* l) {
    int bx = l->body_x, by = l->body_y, bw = l->body_w, bh = l->body_h;
    int compact = (l->cw < 720 || l->ch < 500);
    int lw = compact ? 152 : 174;
    pxe_fill_rect(surf, bx, by + 4, lw, bh - 10, RGB_COL(0x0D4A6E));
    pxe_draw_rect(surf, bx, by + 4, lw, bh - 10, RGB_COL(0x082F49));
    draw_neko_badge(surf, bx + (lw - 28) / 2, by + (compact ? 26 : 48));
    pxe_draw_text(surf, bx + (compact ? 12 : 20), by + (compact ? 66 : 92),
                  "Pixel Neko OS", RGB_COL(0xFFFFFF));
    pxe_draw_text_small(surf, bx + (compact ? 16 : 26), by + (compact ? 88 : 116),
                        inst->zh ? "Snow Neko 发行版" : "Snow Neko Edition",
                        RGB_COL(0x7DD3FC));
    pxe_draw_hline(surf, bx + 16, by + (compact ? 110 : 140), lw - 32, RGB_COL(0x38BDF8));
    char bstr[40];
    snprintf(bstr, sizeof(bstr), inst->zh ? "版本 %s" : "Build %s",
             inst->sysinfo.os_build[0] ? inst->sysinfo.os_build : "26A454a4");
    pxe_draw_text_small(surf, bx + (compact ? 16 : 26), by + (compact ? 124 : 156),
                        bstr, RGB_COL(0xE0F2FE));
    char mstr[40];
    snprintf(mstr, sizeof(mstr), inst->zh ? "引导光盘: %c:\\" : "Boot CD: %c:\\",
             inst->sysinfo.cdrom_drive ? inst->sysinfo.cdrom_drive : '-');
    pxe_draw_text_small(surf, bx + (compact ? 16 : 26), by + (compact ? 142 : 176),
                        mstr, RGB_COL(0xBAE6FD));

    int rx = bx + lw + (compact ? 16 : 22);
    int rw = bw - lw - (compact ? 16 : 22);
    pxe_draw_text(surf, rx, by + 6,
                  inst->zh ? "欢迎使用 Pixel Neko OS 安装程序" : "Welcome to Pixel Neko OS Setup",
                  RGB_COL(0x0C4A6E));
    pxe_draw_hline(surf, rx, by + 28, rw, RGB_COL(0xCBD5E1));
    char line1[128], line2[128];
    utf8_clip_by_pixels(inst->zh ? "本安装向导将引导您逐步把 Pixel Neko OS 安装到"
                                 : "This guided wizard installs Pixel Neko OS onto an existing",
                        rw, 1, line1, sizeof(line1));
    utf8_clip_by_pixels(inst->zh ? "本地硬盘的现有分区中，并自动配置引导环境。"
                                 : "fixed-disk partition cleanly step by step.",
                        rw, 1, line2, sizeof(line2));
    pxe_draw_text_small(surf, rx, by + (compact ? 36 : 44), line1, RGB_COL(0x334155));
    pxe_draw_text_small(surf, rx, by + (compact ? 50 : 60), line2, RGB_COL(0x334155));

    int ov_y = by + (compact ? 68 : 84);
    int ov_h = compact ? 98 : 108;
    int ov_step = compact ? 16 : 18;
    pxe_fill_rect(surf, rx, ov_y, rw, ov_h, RGB_COL(0xF8FAFC));
    pxe_draw_rect(surf, rx, ov_y, rw, ov_h, RGB_COL(0xCBD5E1));
    pxe_draw_text_small(surf, rx + 10, ov_y + 8,
                        inst->zh ? "安装步骤概览:" : "Setup Steps Overview:", RGB_COL(0x0F172A));
    const char* ov_items[4] = {
        inst->zh ? "1. 选择安装目标磁盘与分区"
                 : "1. Select destination disk & partition",
        inst->zh ? "2. 选择文件系统与系统卷标 (FAT32 / FAT16)"
                 : "2. Choose filesystem & volume label (FAT32/FAT16)",
        inst->zh ? "3. 确认安装摘要并部署系统与引导加载器"
                 : "3. Review configuration & install bootloader",
        inst->zh ? "4. 重启计算机进入本地安装的 Pixel Neko OS"
                 : "4. Reboot into standalone Pixel Neko OS"
    };
    for (int i = 0; i < 4; i++) {
        char oclip[128];
        utf8_clip_by_pixels(ov_items[i], rw - 20, 1, oclip, sizeof(oclip));
        pxe_draw_text_small(surf, rx + 10, ov_y + 26 + i * ov_step, oclip, RGB_COL(0x334155));
    }

    char sysline[96];
    snprintf(sysline, sizeof(sysline),
             inst->zh ? "硬件概况: %u MB 内存 | %dx%d | %s" : "Hardware: %u MB RAM | %dx%d | %s",
             inst->sysinfo.total_ram_mb, inst->sysinfo.screen_w, inst->sysinfo.screen_h,
             inst->install_mode ? (inst->zh ? "安装模式" : "Installer Mode")
                                : (inst->zh ? "Live 会话" : "Live Session"));
    char sysclip[96];
    utf8_clip_by_pixels(sysline, rw, 1, sysclip, sizeof(sysclip));
    pxe_draw_text_small(surf, rx, ov_y + ov_h + (compact ? 10 : 14), sysclip, RGB_COL(0x475569));

    draw_nt6_btn(surf, l->wbtn_x, l->wbtn_y, l->wbtn_w, l->wbtn_h,
                 inst->zh ? "立即安装 >" : "Install now >", 2, 1);
}

static void render_step_select(const pxe_win_surface_t* surf, const installer_t* inst,
                               const nt6_layout_t* l) {
    int bx = l->body_x, by = l->body_y;
    pxe_draw_text(surf, bx, by,
                  inst->zh ? "您想将 Pixel Neko OS 安装到哪里?"
                           : "Where do you want to install Pixel Neko OS?",
                  RGB_COL(0x0C4A6E));
    pxe_draw_text_small(surf, bx, by + 24,
                        inst->zh ? "请选择目标磁盘分区。原有分区表结构将被保留。"
                                 : "Select an existing disk partition. Partition geometry is preserved.",
                        RGB_COL(0x475569));

    draw_nt6_btn(surf, l->init_x, l->init_y, l->init_w, l->init_h,
                 inst->zh ? "初始化磁盘" : "Init Disk", 0, 1);
    draw_nt6_btn(surf, l->ref_x,  l->ref_y,  l->ref_w,  l->ref_h,
                 inst->zh ? "刷新" : "Refresh",   0, 1);

    /* Table Column Header Bar */
    int hdr_y = l->list_y - 20;
    pxe_fill_rect(surf, l->list_x, hdr_y, l->list_w + SB_W, 20, RGB_COL(0xE2E8F0));
    pxe_draw_rect(surf, l->list_x, hdr_y, l->list_w + SB_W, 20, RGB_COL(0x94A3B8));
    pxe_draw_text_small(surf, l->list_x + 8, hdr_y + 6,
                        inst->zh ? "分区   设备         容量       格式    盘符  系统状态"
                                 : "Part   Device       Size       FS      Drv  OS Status",
                        RGB_COL(0x0F172A));

    pxe_fill_rect(surf, l->list_x, l->list_y, l->list_w, l->list_h, RGB_COL(0xFFFFFF));
    pxe_draw_rect(surf, l->list_x, l->list_y, l->list_w, l->list_h, RGB_COL(0x94A3B8));

    if (inst->part_count == 0) {
        pxe_draw_text_small(surf, l->list_x + 14, l->list_y + 28,
                            inst->zh ? "未找到可写入的本地硬盘分区。"
                                     : "No writable fixed-disk partition found.",
                            RGB_COL(0xB91C1C));
        pxe_draw_text_small(surf, l->list_x + 14, l->list_y + 48,
                            inst->zh ? "如果是全新空白虚拟磁盘，请先点击 [初始化磁盘]，再点击 [刷新]。"
                                     : "If the VM disk is blank, click [Init Disk] and then [Refresh].",
                            RGB_COL(0x475569));
    } else {
        for (int i = 0; i < l->vis_rows; i++) {
            int idx = inst->part_scroll + i;
            if (idx >= inst->part_count) break;
            const pxe_r0_part_info_t* p = &inst->parts[idx];
            int ry = l->list_y + 2 + i * ROW_H;
            int sel = (idx == inst->sel_part);
            uint32_t rbg = sel ? RGB_COL(0x0B5ED7)
                               : ((i & 1) ? RGB_COL(0xF8FAFC) : RGB_COL(0xFFFFFF));
            uint32_t rfg = sel ? RGB_COL(0xFFFFFF) : RGB_COL(0x0F172A);
            pxe_fill_rect(surf, l->list_x + 1, ry, l->list_w - 2, ROW_H, rbg);

            char sz[16], drv[6], os_s[24], line[112];
            fmt_sectors(p->total_sectors, sz, sizeof(sz));
            if (p->mounted_letter) snprintf(drv, sizeof(drv), "%c:", p->mounted_letter);
            else snprintf(drv, sizeof(drv), "--");
            if (inst->existing_on_target[idx]) {
                snprintf(os_s, sizeof(os_s), inst->zh ? "已有系统" : "Existing OS");
            } else if (inst->existing_on_disk[idx]) {
                snprintf(os_s, sizeof(os_s), inst->zh ? "磁盘含系统" : "OS on Disk");
            } else {
                snprintf(os_s, sizeof(os_s), inst->zh ? "空闲/其他" : "Clean/Other");
            }

            snprintf(line, sizeof(line),
                     "D%dP%-2d  %-11.11s  %-9.9s  %-6.6s  %-3.3s  %s",
                     p->disk_index, p->part_index,
                     p->disk_name[0] ? p->disk_name : "Disk",
                     sz, p->fs_name[0] ? p->fs_name : "RAW",
                     drv, os_s);
            char lclip[112];
            utf8_clip_by_pixels(line, l->list_w - 14, 1, lclip, sizeof(lclip));
            pxe_draw_text_small(surf, l->list_x + 8, ry + 5, lclip, rfg);
        }
    }
    pxe_draw_scrollbar(surf, l->list_x + l->list_w, l->list_y, SB_W, l->list_h,
                       inst->part_scroll, l->vis_rows, inst->part_count);

    int info_y = l->list_y + l->list_h + 10;
    int info_h = (l->body_y + l->body_h) - info_y - 4;
    if (info_h > 44) {
        pxe_fill_rect(surf, l->body_x, info_y, l->body_w, info_h, RGB_COL(0xF1F5F9));
        pxe_draw_rect(surf, l->body_x, info_y, l->body_w, info_h, RGB_COL(0xCBD5E1));
        if (inst->sel_part >= 0 && inst->sel_part < inst->part_count) {
            const pxe_r0_part_info_t* p = &inst->parts[inst->sel_part];
            char d1[96], d2[96];
            snprintf(d1, sizeof(d1),
                     inst->zh ? "已选: 磁盘 %d 分区 %d (%s) | 起始 LBA: %llu | 扇区数: %llu"
                              : "Selected: Disk %d Partition %d (%s) | Start LBA: %llu | Sectors: %llu",
                     p->disk_index, p->part_index, p->disk_name[0] ? p->disk_name : "HDD",
                     (unsigned long long)p->start_lba, (unsigned long long)p->total_sectors);
            if (inst->existing_on_disk[inst->sel_part]) {
                snprintf(d2, sizeof(d2),
                         inst->zh ? "提示: 在 %c:\\ 上检测到现有 Pixel Neko OS (下一步将弹出警告)。"
                                  : "Notice: Existing Pixel Neko OS found on %c:\\ (Next shows warning).",
                         inst->existing_letter[inst->sel_part] ? inst->existing_letter[inst->sel_part] : '?');
            } else {
                snprintf(d2, sizeof(d2),
                         inst->zh ? "此磁盘上的其余分区数据将保持原样，不会被修改。"
                                  : "All other partitions on this disk remain untouched.");
            }
            pxe_draw_text_small(surf, l->body_x + 10, info_y + 10, d1, RGB_COL(0x0F172A));
            pxe_draw_text_small(surf, l->body_x + 10, info_y + 28, d2,
                                inst->existing_on_disk[inst->sel_part]
                                    ? RGB_COL(0xB45309) : RGB_COL(0x475569));
        } else {
            pxe_draw_text_small(surf, l->body_x + 10, info_y + 18,
                                inst->zh ? "请从上方列表中选择一个目标分区以继续安装。"
                                         : "Select a partition from the list above to continue.",
                                RGB_COL(0x64748B));
        }
    }
}

static void render_step_reinstall_warn(const pxe_win_surface_t* surf, const installer_t* inst,
                                       const nt6_layout_t* l) {
    int bx = l->body_x, by = l->body_y, bw = l->body_w;
    pxe_fill_rect(surf, bx, by + 6, bw, 72, RGB_COL(0xFEF3C7));
    pxe_draw_rect(surf, bx, by + 6, bw, 72, RGB_COL(0xD97706));
    pxe_fill_rect(surf, bx + 16, by + 20, 28, 28, RGB_COL(0xD97706));
    pxe_draw_text(surf, bx + 26, by + 26, "!", RGB_COL(0xFFFFFF));
    pxe_draw_text(surf, bx + 56, by + 18,
                  inst->zh ? "检测到已安装的 Pixel Neko OS" : "Existing Pixel Neko OS Detected",
                  RGB_COL(0x92400E));
    if (inst->sel_part >= 0 && inst->sel_part < inst->part_count) {
        char sub[112];
        char drv = inst->existing_letter[inst->sel_part]
                       ? inst->existing_letter[inst->sel_part] : '?';
        if (inst->existing_on_target[inst->sel_part]) {
            snprintf(sub, sizeof(sub),
                     inst->zh ? "目标磁盘 %d 分区 %d 已包含 Pixel Neko OS (%c:\\)。"
                              : "Target Disk %d Partition %d already contains Pixel Neko OS (%c:\\).",
                     inst->parts[inst->sel_part].disk_index,
                     inst->parts[inst->sel_part].part_index,
                     drv);
        } else {
            snprintf(sub, sizeof(sub),
                     inst->zh ? "磁盘 %d 的其他分区中已包含 Pixel Neko OS (%c:\\)。"
                              : "Another partition on Disk %d already contains Pixel Neko OS (%c:\\).",
                     inst->parts[inst->sel_part].disk_index,
                     drv);
        }
        pxe_draw_text_small(surf, bx + 56, by + 44, sub, RGB_COL(0x78350F));
    }

    pxe_fill_rect(surf, bx, by + 94, bw, 152, RGB_COL(0xFFFFFF));
    pxe_draw_rect(surf, bx, by + 94, bw, 152, RGB_COL(0xCBD5E1));
    pxe_draw_text_small(surf, bx + 16, by + 108,
                        inst->zh ? "继续安装前请注意以下事项:" : "Before continuing, please note:",
                        RGB_COL(0x0F172A));
    pxe_draw_text_small(surf, bx + 20, by + 132,
                        inst->zh ? "- 重新安装会覆盖系统核心文件、APPS\\*.pxe 与 PDEVICE\\*.pdv。"
                                 : "- Reinstalling will overwrite system binaries, APPS\\*.pxe, and PDEVICE\\*.pdv.",
                        RGB_COL(0x334155));
    pxe_draw_text_small(surf, bx + 20, by + 154,
                        inst->zh ? "- 该磁盘上的 MBR 与 Limine Stage 2 引导扇区将被更新。"
                                 : "- Disk MBR/Limine Stage 2 bootloader will be updated on this disk.",
                        RGB_COL(0x334155));
    pxe_draw_text_small(surf, bx + 20, by + 176,
                        inst->zh ? "- 原先保存的系统设置 (\\system\\PIXEL.pse 等) 可能会被重置。"
                                 : "- Existing saved settings (\\system\\PIXEL.pse) may be reset or lost.",
                        RGB_COL(0x334155));
    pxe_draw_text_small(surf, bx + 20, by + 198,
                        inst->zh ? "- 若在下一步选择格式化分区，所选分区上的全部数据都将被清空。"
                                 : "- Choosing Format on the next step erases ALL files on the selected partition.",
                        RGB_COL(0xB91C1C));

    pxe_draw_text_small(surf, bx, by + 262,
                        inst->zh ? "点击 [< 上一步] 更换其他分区，或点击 [继续 >] 执行安装。"
                                 : "Click [< Back] to pick a different partition, or [Continue >] to proceed.",
                        RGB_COL(0x475569));
}

static void draw_format_card(const pxe_win_surface_t* surf, int x, int y, int w, int h,
                             const char* title, const char* desc, int selected, int enabled) {
    uint32_t bg = !enabled ? RGB_COL(0xF1F5F9)
                           : (selected ? RGB_COL(0xEBF4FF) : RGB_COL(0xFFFFFF));
    uint32_t brd = !enabled ? RGB_COL(0xCBD5E1)
                            : (selected ? RGB_COL(0x0B5ED7) : RGB_COL(0x94A3B8));
    pxe_fill_rect(surf, x, y, w, h, bg);
    pxe_draw_rect(surf, x, y, w, h, brd);
    if (selected && enabled) {
        pxe_draw_rect(surf, x + 1, y + 1, w - 2, h - 2, brd);
    }
    /* Radio circle */
    int rx = x + 14, ry = y + (h - 14) / 2;
    pxe_draw_rect(surf, rx, ry, 14, 14, enabled ? RGB_COL(0x0B5ED7) : RGB_COL(0x94A3B8));
    if (selected && enabled) {
        pxe_fill_rect(surf, rx + 3, ry + 3, 8, 8, RGB_COL(0x0B5ED7));
    }
    char tclip[128], dclip[160];
    utf8_clip_by_pixels(title, w - 50, 0, tclip, sizeof(tclip));
    utf8_clip_by_pixels(desc,  w - 50, 1, dclip, sizeof(dclip));
    int ty = (h <= 50) ? (y + 6) : (y + 10);
    int dy = (h <= 50) ? (y + 27) : (y + 32);
    pxe_draw_text(surf, x + 40, ty, tclip,
                  enabled ? RGB_COL(0x0F172A) : RGB_COL(0x94A3B8));
    pxe_draw_text_small(surf, x + 40, dy, dclip,
                        enabled ? (selected ? RGB_COL(0x1E40AF) : RGB_COL(0x475569))
                                : RGB_COL(0x94A3B8));
}

static void render_step_format(const pxe_win_surface_t* surf, const installer_t* inst,
                               const nt6_layout_t* l) {
    const pxe_r0_part_info_t* p =
        (inst->sel_part >= 0 && inst->sel_part < inst->part_count)
            ? &inst->parts[inst->sel_part] : NULL;
    int en_f32  = part_supports_fat32(p);
    int en_f16  = part_supports_fat16(p);
    int en_skip = part_supports_skip_fmt(p);

    pxe_draw_text(surf, l->body_x, l->body_y,
                  inst->zh ? "选择目标文件系统与卷标" : "Select Filesystem & Volume Label",
                  RGB_COL(0x0C4A6E));
    pxe_draw_text_small(surf, l->body_x, l->body_y + 20,
                        inst->zh ? "请选择格式化方式，并可自定义系统盘显示名称（卷标）。"
                                 : "Choose format mode and customize the system volume label.",
                        RGB_COL(0x475569));

    draw_format_card(surf, l->fcard_x, l->fcard_y0, l->fcard_w, l->fcard_h,
                     inst->zh ? "格式化为 FAT32 (推荐)" : "Format as FAT32 (Recommended)",
                     en_f32 ? (inst->zh ? "全新 FAT32 格式化，将清除该分区上的所有原有文件。"
                                        : "Clean FAT32 format. Removes all existing files on partition.")
                            : (inst->zh ? "当前分区小于 FAT32 最小容量要求 (32 MB)。"
                                        : "Partition is smaller than minimum 32 MB for FAT32."),
                     (!inst->skip_format && inst->fs_choice == PART_FS_FAT32), en_f32);

    draw_format_card(surf, l->fcard_x, l->fcard_y1, l->fcard_w, l->fcard_h,
                     inst->zh ? "格式化为 FAT16 (传统兼容)" : "Format as FAT16 (Legacy Compatibility)",
                     en_f16 ? (inst->zh ? "经典 FAT16 格式 (上限约 2 GB)，将清除该分区上的所有文件。"
                                        : "Classic FAT16 format (up to ~2 GB). Removes all files on partition.")
                            : (inst->zh ? "所选分区超过 FAT16 最大容量限制 (~2 GB)。"
                                        : "Partition exceeds ~2 GB FAT16 limit."),
                     (!inst->skip_format && inst->fs_choice == PART_FS_FAT16), en_f16);

    draw_format_card(surf, l->fcard_x, l->fcard_y2, l->fcard_w, l->fcard_h,
                     inst->zh ? "保留现有文件系统 (直接释放 / 升级安装)"
                              : "Keep Existing Filesystem (Direct Release / Upgrade)",
                     en_skip ? (inst->zh ? "保留现有 FAT16/FAT32 卷数据，直接写入系统文件。"
                                         : "Keeps existing FAT16/FAT32 volume and writes OS files directly.")
                             : (inst->zh ? "仅适用于已存在有效 FAT16 或 FAT32 文件系统的分区。"
                                         : "Requires an existing formatted FAT16 or FAT32 partition."),
                     (inst->skip_format || inst->fs_choice == 0), en_skip);

    pxe_draw_text_small(surf, l->body_x, l->lbl_y + 8,
                        inst->zh ? "系统盘名称:" : "Volume Label:", RGB_COL(0x0F172A));
    pxe_fill_rect(surf, l->lbl_x, l->lbl_y, l->lbl_w, l->lbl_h, RGB_COL(0xFFFFFF));
    uint32_t box_brd = inst->label_focused ? RGB_COL(0x0B5ED7) : RGB_COL(0x94A3B8);
    pxe_draw_rect(surf, l->lbl_x, l->lbl_y, l->lbl_w, l->lbl_h, box_brd);
    if (inst->label_focused) {
        pxe_draw_rect(surf, l->lbl_x + 1, l->lbl_y + 1, l->lbl_w - 2, l->lbl_h - 2, box_brd);
    }
    if (inst->volume_label[0]) {
        pxe_draw_text_small(surf, l->lbl_x + 8, l->lbl_y + 8,
                            inst->volume_label, RGB_COL(0x0F172A));
    } else if (!inst->label_focused) {
        pxe_draw_text_small(surf, l->lbl_x + 8, l->lbl_y + 8,
                            inst->zh ? "(默认名称)" : "(Default)", RGB_COL(0x94A3B8));
    }
    if (inst->label_focused) {
        int tw = pxe_text_width_small(inst->volume_label);
        int cx = l->lbl_x + 8 + tw + 1;
        if (cx < l->lbl_x + l->lbl_w - 4) {
            pxe_fill_rect(surf, cx, l->lbl_y + 5, 1, l->lbl_h - 10, RGB_COL(0x0B5ED7));
        }
    }
    int hint_x = l->lbl_x + l->lbl_w + 10;
    int hint_w = (l->body_x + l->body_w) - hint_x;
    if (hint_w > 60) {
        char hclip[96];
        utf8_clip_by_pixels(
            inst->zh ? "(点击可修改，最多11位英文/数字)" : "(Click to edit, max 11 chars)",
            hint_w, 1, hclip, sizeof(hclip));
        pxe_draw_text_small(surf, hint_x, l->lbl_y + 8, hclip, RGB_COL(0x64748B));
    }
}

static void render_step_confirm(const pxe_win_surface_t* surf, const installer_t* inst,
                                const nt6_layout_t* l) {
    int bx = l->body_x, by = l->body_y, bw = l->body_w;
    pxe_draw_text(surf, bx, by,
                  inst->zh ? "准备就绪，即将安装 Pixel Neko OS" : "Ready to Install Pixel Neko OS",
                  RGB_COL(0x0C4A6E));
    pxe_draw_text_small(surf, bx, by + 22,
                        inst->zh ? "在写入磁盘前，请核对下方安装配置摘要。"
                                 : "Review the installation summary below before modifying your disk.",
                        RGB_COL(0x475569));

    int compact = (l->cw < 720 || l->ch < 500);
    int sum_y = by + (compact ? 38 : 44);
    int sum_h = compact ? 164 : 184;
    int row_step = compact ? 24 : 28;
    pxe_fill_rect(surf, bx, sum_y, bw, sum_h, RGB_COL(0xFFFFFF));
    pxe_draw_rect(surf, bx, sum_y, bw, sum_h, RGB_COL(0x94A3B8));

    if (inst->sel_part >= 0 && inst->sel_part < inst->part_count) {
        const pxe_r0_part_info_t* p = &inst->parts[inst->sel_part];
        char sz[16], r1[88], r2[88], r3[88], r4[88], r5[88];
        fmt_sectors(p->total_sectors, sz, sizeof(sz));
        snprintf(r1, sizeof(r1),
                 inst->zh ? "磁盘 %d，分区 %d  (%s)" : "Disk %d, Partition %d  (%s)",
                 p->disk_index, p->part_index, p->disk_name[0] ? p->disk_name : "Fixed Disk");
        snprintf(r2, sizeof(r2),
                 inst->zh ? "%s  (%llu 扇区, 起始 LBA %llu)" : "%s  (%llu sectors, Start LBA %llu)",
                 sz, (unsigned long long)p->total_sectors, (unsigned long long)p->start_lba);
        const char* fs_action =
            (inst->fs_choice == 0)
                ? (inst->zh ? "保留现有 FAT 文件系统 (跳过格式化)" : "Keep existing FAT filesystem (Skip Format)")
                : (inst->fs_choice == PART_FS_FAT32
                       ? (inst->zh ? "格式化为 FAT32" : "Format as FAT32")
                       : (inst->zh ? "格式化为 FAT16" : "Format as FAT16"));
        snprintf(r3, sizeof(r3), "%s", fs_action);
        snprintf(r4, sizeof(r4), "%s",
                 inst->volume_label[0] ? inst->volume_label
                                       : (inst->zh ? "(无卷标)" : "(Unlabeled)"));
        snprintf(r5, sizeof(r5),
                 inst->zh ? "Limine BIOS Stage 1/2 + 本地离线引导配置"
                          : "Limine BIOS Stage 1/2 + Local Offline Boot Config");

        int y0 = sum_y + (compact ? 10 : 14);
        int vx = bx + (compact ? 128 : 150);
        int vw = bw - (vx - bx) - 10;
        char cbuf[96];
        pxe_draw_text_small(surf, bx + 14, y0 + 0 * row_step, inst->zh ? "目标分区:" : "Target Partition:", RGB_COL(0x475569));
        utf8_clip_by_pixels(r1, vw, 1, cbuf, sizeof(cbuf));
        pxe_draw_text_small(surf, vx, y0 + 0 * row_step, cbuf, RGB_COL(0x0F172A));
        pxe_draw_text_small(surf, bx + 14, y0 + 1 * row_step, inst->zh ? "分区几何/大小:" : "Geometry / Size:", RGB_COL(0x475569));
        utf8_clip_by_pixels(r2, vw, 1, cbuf, sizeof(cbuf));
        pxe_draw_text_small(surf, vx, y0 + 1 * row_step, cbuf, RGB_COL(0x0F172A));
        pxe_draw_text_small(surf, bx + 14, y0 + 2 * row_step, inst->zh ? "文件系统处理:" : "Filesystem Mode:", RGB_COL(0x475569));
        utf8_clip_by_pixels(r3, vw, 1, cbuf, sizeof(cbuf));
        pxe_draw_text_small(surf, vx, y0 + 2 * row_step, cbuf,
                            inst->fs_choice == 0 ? RGB_COL(0x166534) : RGB_COL(0xB91C1C));
        pxe_draw_text_small(surf, bx + 14, y0 + 3 * row_step, inst->zh ? "系统盘名称:" : "Volume Label:", RGB_COL(0x475569));
        utf8_clip_by_pixels(r4, vw, 1, cbuf, sizeof(cbuf));
        pxe_draw_text_small(surf, vx, y0 + 3 * row_step, cbuf, RGB_COL(0x0B5ED7));
        pxe_draw_text_small(surf, bx + 14, y0 + 4 * row_step, inst->zh ? "引导加载器:" : "Bootloader:", RGB_COL(0x475569));
        utf8_clip_by_pixels(r5, vw, 1, cbuf, sizeof(cbuf));
        pxe_draw_text_small(surf, vx, y0 + 4 * row_step, cbuf, RGB_COL(0x0F172A));
        pxe_draw_text_small(surf, bx + 14, y0 + 5 * row_step, inst->zh ? "安装源介质:" : "Payload Source:", RGB_COL(0x475569));
        char r6[64];
        snprintf(r6, sizeof(r6),
                 inst->zh ? "光盘 / Live 介质 (%c:\\payload)" : "Optical / Live Media (%c:\\payload)",
                 inst->sysinfo.cdrom_drive ? inst->sysinfo.cdrom_drive : '-');
        utf8_clip_by_pixels(r6, vw, 1, cbuf, sizeof(cbuf));
        pxe_draw_text_small(surf, vx, y0 + 5 * row_step, cbuf, RGB_COL(0x0F172A));
    }

    int nw_y = sum_y + sum_h + (compact ? 10 : 12);
    int nw_h = compact ? 36 : 42;
    char wclip[128];
    if (inst->fs_choice != 0) {
        pxe_fill_rect(surf, bx, nw_y, bw, nw_h, RGB_COL(0xFEF2F2));
        pxe_draw_rect(surf, bx, nw_y, bw, nw_h, RGB_COL(0xDC2626));
        utf8_clip_by_pixels(
            inst->zh ? "警告: 点击 [开始安装] 将格式化所选分区并清空其中所有数据!"
                     : "Warning: Clicking [Install] will FORMAT the selected partition and erase all data!",
            bw - 20, 1, wclip, sizeof(wclip));
        pxe_draw_text_small(surf, bx + 10, nw_y + (nw_h - 10) / 2, wclip, RGB_COL(0x991B1B));
    } else {
        pxe_fill_rect(surf, bx, nw_y, bw, nw_h, RGB_COL(0xECFDF5));
        pxe_draw_rect(surf, bx, nw_y, bw, nw_h, RGB_COL(0x16A34A));
        utf8_clip_by_pixels(
            inst->zh ? "现有 FAT 分区数据将被保留。点击 [开始安装] 部署系统文件与引导。"
                     : "Existing FAT partition preserved. Click [Install] to release files & update boot.",
            bw - 20, 1, wclip, sizeof(wclip));
        pxe_draw_text_small(surf, bx + 10, nw_y + (nw_h - 10) / 2, wclip, RGB_COL(0x166534));
    }
}

static void render_step_progress(const pxe_win_surface_t* surf, const installer_t* inst,
                                 const nt6_layout_t* l) {
    int bx = l->body_x, by = l->body_y, bw = l->body_w, bh = l->body_h;
    pxe_draw_text(surf, bx, by,
                  inst->zh ? "正在安装 Pixel Neko OS..." : "Installing Pixel Neko OS...",
                  RGB_COL(0x0C4A6E));
    pxe_draw_text_small(surf, bx, by + 22,
                        inst->zh ? "正在写入系统与引导文件，安装完成前请勿关闭电源。"
                                 : "Your computer stays active during setup. Please do not power off.",
                        RGB_COL(0x475569));

    static const char* const k_tasks[5] = {
        "Preparing and mounting target partition",
        "Scanning installation payload media (\\payload)",
        "Copying kernel, system apps (.pxe) & drivers (.pdv)",
        "Deploying offline Limine boot configuration",
        "Installing Limine BIOS bootloader & verifying files"
    };
    static const char* const k_tasks_zh[5] = {
        "正在准备并挂载目标分区",
        "正在扫描安装介质文件 (\\payload)",
        "正在复制内核、系统应用 (.pxe) 与驱动 (.pdv)",
        "正在部署本地离线 Limine 引导配置",
        "正在写入 Limine BIOS 引导并校验文件完整性"
    };
    static const int k_min_pct[5] = { 0, 18, 24, 68, 82 };
    static const int k_done_pct[5] = { 18, 24, 68, 82, 100 };

    pxe_fill_rect(surf, bx, by + 40, bw, 114, RGB_COL(0xFFFFFF));
    pxe_draw_rect(surf, bx, by + 40, bw, 114, RGB_COL(0xCBD5E1));
    for (int i = 0; i < 5; i++) {
        int ty = by + 48 + i * 20;
        int done = (inst->progress >= k_done_pct[i]);
        int active = (!done && inst->progress >= k_min_pct[i]);
        const char* tag = done ? "[OK]" : (active ? "[>>]" : "[  ]");
        uint32_t col = done ? RGB_COL(0x15803D)
                            : (active ? RGB_COL(0x0B5ED7) : RGB_COL(0x94A3B8));
        pxe_draw_text_small(surf, bx + 14, ty, tag, col);
        pxe_draw_text_small(surf, bx + 46, ty,
                            inst->zh ? k_tasks_zh[i] : k_tasks[i],
                            done ? RGB_COL(0x166534)
                                 : (active ? RGB_COL(0x0F172A) : RGB_COL(0x64748B)));
    }

    char pct_s[16];
    snprintf(pct_s, sizeof(pct_s), "%3d%%", inst->progress);
    pxe_draw_text_small(surf, bx, by + 162,
                        inst->stage[0] ? inst->stage : (inst->zh ? "正在处理..." : "Working..."),
                        RGB_COL(0x0F172A));
    pxe_draw_text_small(surf, bx + bw - 30, by + 162, pct_s, RGB_COL(0x0F172A));

    int bar_y = by + 178;
    pxe_fill_rect(surf, bx, bar_y, bw, 18, RGB_COL(0xE2E8F0));
    pxe_draw_rect(surf, bx, bar_y, bw, 18, RGB_COL(0x94A3B8));
    int fw = ((bw - 4) * inst->progress) / 100;
    if (fw > bw - 4) fw = bw - 4;
    if (fw > 0) {
        pxe_fill_rect(surf, bx + 2, bar_y + 2, fw, 14, RGB_COL(0x22A84B));
        pxe_fill_rect(surf, bx + 2, bar_y + 2, fw, 5,  RGB_COL(0x4ADE80));
    }

    if (inst->status_detail[0]) {
        pxe_draw_text_small(surf, bx, by + 202, inst->status_detail, RGB_COL(0x475569));
    }

    int log_y = by + 218;
    int log_h = bh - 222;
    if (log_h >= 48) {
        pxe_fill_rect(surf, bx, log_y, bw, log_h, RGB_COL(0x0F172A));
        pxe_draw_rect(surf, bx, log_y, bw, log_h, RGB_COL(0x334155));
        int max_vis = (log_h - 8) / 13;
        int start_l = (inst->log_count > max_vis) ? (inst->log_count - max_vis) : 0;
        for (int i = start_l; i < inst->log_count; i++) {
            pxe_draw_text_small(surf, bx + 8, log_y + 5 + (i - start_l) * 13,
                                inst->logs[i], RGB_COL(0x4ADE80));
        }
    }
}

static void render_step_complete(const pxe_win_surface_t* surf, const installer_t* inst,
                                 const nt6_layout_t* l) {
    int bx = l->body_x, by = l->body_y, bw = l->body_w, bh = l->body_h;
    int ok = (inst->install_error == 0);
    pxe_fill_rect(surf, bx, by + 6, bw, 76,
                  ok ? RGB_COL(0xECFDF5) : RGB_COL(0xFEF2F2));
    pxe_draw_rect(surf, bx, by + 6, bw, 76,
                  ok ? RGB_COL(0x16A34A) : RGB_COL(0xDC2626));
    pxe_fill_rect(surf, bx + 16, by + 22, 32, 32,
                  ok ? RGB_COL(0x16A34A) : RGB_COL(0xDC2626));
    pxe_draw_text(surf, bx + 24, by + 30, ok ? "OK" : "!!", RGB_COL(0xFFFFFF));

    if (ok) {
        pxe_draw_text(surf, bx + 60, by + 18,
                      inst->zh ? "Pixel Neko OS 安装完成" : "Pixel Neko OS Installation Complete",
                      RGB_COL(0x14532D));
        pxe_draw_text_small(surf, bx + 60, by + 44,
                            inst->zh ? "系统文件与 Limine 引导程序已成功写入磁盘。"
                                     : "System files and Limine bootloader were written successfully.",
                            RGB_COL(0x166534));
        pxe_draw_text_small(surf, bx + 60, by + 60,
                            inst->zh ? "请移除安装光盘/ISO 镜像后点击 [立即重启]。"
                                     : "Remove installation CD/ISO media before clicking [Reboot System].",
                            RGB_COL(0x15803D));
    } else {
        char etitle[64];
        snprintf(etitle, sizeof(etitle),
                 inst->zh ? "安装失败 (错误 %d)" : "Installation Failed (Error %d)",
                 inst->install_error);
        pxe_draw_text(surf, bx + 60, by + 18, etitle, RGB_COL(0x991B1B));
        pxe_draw_text_small(surf, bx + 60, by + 44,
                            inst->stage[0] ? inst->stage
                                           : (inst->zh ? "请查看下方安装日志排查问题。" : "Check installation log below."),
                            RGB_COL(0xB91C1C));
    }

    int log_y = by + 96;
    int log_h = bh - 102;
    if (log_h >= 60) {
        pxe_fill_rect(surf, bx, log_y, bw, log_h, RGB_COL(0x0F172A));
        pxe_draw_rect(surf, bx, log_y, bw, log_h, RGB_COL(0x334155));
        int max_vis = (log_h - 10) / 14;
        int start_l = (inst->log_count > max_vis) ? (inst->log_count - max_vis) : 0;
        for (int i = start_l; i < inst->log_count; i++) {
            pxe_draw_text_small(surf, bx + 10, log_y + 6 + (i - start_l) * 14,
                                inst->logs[i],
                                ok ? RGB_COL(0x4ADE80) : RGB_COL(0xFCA5A5));
        }
    }
}

static void render_installer(const installer_t* inst) {
    const pxe_win_surface_t* surf = &inst->surf;
    nt6_layout_t l;
    calc_nt6_layout(surf, &l);

    draw_nt6_backdrop(surf, inst);

    /* Dialog outer shadow & frame */
    pxe_fill_rect(surf, l.card_x + 4, l.card_y + 4, l.card_w, l.card_h, RGB_COL(0x041C2B));
    pxe_fill_rect(surf, l.card_x, l.card_y, l.card_w, l.card_h, RGB_COL(0xF8FAFC));
    pxe_draw_rect(surf, l.card_x, l.card_y, l.card_w, l.card_h, RGB_COL(0x0B2D45));

    /* Card top header */
    pxe_fill_rect(surf, l.card_x + 1, l.card_y + 1, l.card_w - 2, l.hdr_h, RGB_COL(0xFFFFFF));
    draw_neko_badge(surf, l.card_x + 14, l.card_y + (l.hdr_h - 28) / 2);
    pxe_draw_text(surf, l.card_x + 52, l.card_y + (l.hdr_h <= 42 ? 5 : 8),
                  inst->zh ? "安装 Pixel Neko OS" : "Install Pixel Neko OS", RGB_COL(0x0F172A));
    pxe_draw_text_small(surf, l.card_x + 52, l.card_y + (l.hdr_h <= 42 ? 25 : 28),
                        inst->zh ? "系统引导安装向导 (Ring 0)" : "Guided Setup Wizard (Ring 0)",
                        RGB_COL(0x64748B));

    /* Two-phase NT6 setup progress breadcrumb bar */
    int sy = l.card_y + l.hdr_h;
    int st_ty = sy + (l.step_h - 8) / 2;
    pxe_fill_rect(surf, l.card_x + 1, sy, l.card_w - 2, l.step_h, RGB_COL(0xE6EEF6));
    pxe_draw_hline(surf, l.card_x + 1, sy, l.card_w - 2, RGB_COL(0xCBD5E1));
    pxe_draw_hline(surf, l.card_x + 1, sy + l.step_h - 1, l.card_w - 2, RGB_COL(0xB8C9DB));

    int phase_collect = (inst->step <= STEP_CONFIRM);
    int phase_install = (inst->step >= STEP_PROGRESS);
    pxe_draw_text_small(surf, l.card_x + 20, st_ty,
                        phase_collect ? (inst->zh ? "[*] 1. 收集信息" : "[*] 1. Collecting information")
                                      : (inst->zh ? "[OK] 1. 收集信息" : "[OK] 1. Collecting information"),
                        phase_collect ? RGB_COL(0x0B5ED7) : RGB_COL(0x15803D));
    pxe_draw_text_small(surf, l.card_x + 250, st_ty,
                        inst->step == STEP_COMPLETE && inst->install_error == 0
                            ? (inst->zh ? "[OK] 2. 正在安装 Pixel Neko OS" : "[OK] 2. Installing Pixel Neko OS")
                            : (phase_install ? (inst->zh ? "[*] 2. 正在安装 Pixel Neko OS" : "[*] 2. Installing Pixel Neko OS")
                                             : (inst->zh ? "[ ] 2. 正在安装 Pixel Neko OS" : "[ ] 2. Installing Pixel Neko OS")),
                        inst->step == STEP_COMPLETE && inst->install_error == 0
                            ? RGB_COL(0x15803D)
                            : (phase_install ? RGB_COL(0x0B5ED7) : RGB_COL(0x64748B)));

    /* Current step body */
    switch (inst->step) {
        case STEP_WELCOME:        render_step_welcome(surf, inst, &l); break;
        case STEP_SELECT:         render_step_select(surf, inst, &l); break;
        case STEP_REINSTALL_WARN: render_step_reinstall_warn(surf, inst, &l); break;
        case STEP_FORMAT:         render_step_format(surf, inst, &l); break;
        case STEP_CONFIRM:        render_step_confirm(surf, inst, &l); break;
        case STEP_PROGRESS:       render_step_progress(surf, inst, &l); break;
        case STEP_COMPLETE:       render_step_complete(surf, inst, &l); break;
    }

    /* Footer bar */
    pxe_fill_rect(surf, l.card_x + 1, l.foot_y, l.card_w - 2, l.foot_h - 1, RGB_COL(0xE9EEF4));
    pxe_draw_hline(surf, l.card_x + 1, l.foot_y, l.card_w - 2, RGB_COL(0xCBD5E1));

    if (inst->step == STEP_WELCOME) {
        if (!inst->install_mode) {
            draw_nt6_btn(surf, l.back_x, l.back_y, l.back_w, l.back_h, inst->zh ? "退出" : "Exit", 0, 1);
        }
        draw_nt6_btn(surf, l.next_x, l.next_y, l.next_w, l.next_h, inst->zh ? "下一步 >" : "Next >", 1, 1);
    } else if (inst->step == STEP_SELECT) {
        draw_nt6_btn(surf, l.back_x, l.back_y, l.back_w, l.back_h, inst->zh ? "< 上一步" : "< Back", 0, 1);
        draw_nt6_btn(surf, l.next_x, l.next_y, l.next_w, l.next_h, inst->zh ? "下一步 >" : "Next >", 1, inst->sel_part >= 0);
    } else if (inst->step == STEP_REINSTALL_WARN) {
        draw_nt6_btn(surf, l.back_x, l.back_y, l.back_w, l.back_h, inst->zh ? "< 上一步" : "< Back", 0, 1);
        draw_nt6_btn(surf, l.next_x, l.next_y, l.next_w, l.next_h, inst->zh ? "继续 >" : "Continue >", 1, 1);
    } else if (inst->step == STEP_FORMAT) {
        draw_nt6_btn(surf, l.back_x, l.back_y, l.back_w, l.back_h, inst->zh ? "< 上一步" : "< Back", 0, 1);
        draw_nt6_btn(surf, l.next_x, l.next_y, l.next_w, l.next_h, inst->zh ? "下一步 >" : "Next >", 1, 1);
    } else if (inst->step == STEP_CONFIRM) {
        draw_nt6_btn(surf, l.back_x, l.back_y, l.back_w, l.back_h, inst->zh ? "< 上一步" : "< Back", 0, 1);
        draw_nt6_btn(surf, l.next_x, l.next_y, l.next_w, l.next_h, inst->zh ? "开始安装" : "Install", 2, 1);
    } else if (inst->step == STEP_PROGRESS) {
        pxe_draw_text_small(surf, l.card_x + 18, l.foot_y + 16,
                            inst->zh ? "正在安装... 请耐心等待安装程序完成。"
                                     : "Installing... Please wait until setup finishes.",
                            RGB_COL(0xB91C1C));
    } else if (inst->step == STEP_COMPLETE) {
        if (inst->install_error == 0) {
            if (!inst->install_mode) {
                draw_nt6_btn(surf, l.back_x, l.back_y, l.back_w, l.back_h, inst->zh ? "退出" : "Exit", 0, 1);
            }
            draw_nt6_btn(surf, l.shut_x, l.shut_y, l.shut_w, l.shut_h, inst->zh ? "立即关机" : "Shut Down", 0, 1);
            draw_nt6_btn(surf, l.next_x, l.next_y, l.next_w, l.next_h, inst->zh ? "立即重启" : "Reboot System", 2, 1);
        } else {
            draw_nt6_btn(surf, l.back_x, l.back_y, l.back_w + 18, l.back_h, inst->zh ? "< 重试安装" : "< Retry Setup", 0, 1);
            draw_nt6_btn(surf, l.next_x, l.next_y, l.next_w, l.next_h, inst->zh ? "立即重启" : "Reboot System", 1, 1);
        }
    }
}

static void pump_and_present(installer_t* inst) {
    pxe_event_t ev;
    while (pxe_win_poll_event(inst->win_id, &ev) > 0) {
        /* Drain queue to keep WM responsive during long copies */
    }
    render_installer(inst);
    pxe_win_present(inst->win_id);
}

static void set_stage(installer_t* inst, int pct, const char* stage, const char* detail) {
    inst->progress = pct;
    snprintf(inst->stage, sizeof(inst->stage), "%s", stage);
    snprintf(inst->status_detail, sizeof(inst->status_detail), "%s", detail ? detail : "");
    pump_and_present(inst);
}

static int find_payload_source_drive(installer_t* inst, char* out_letter) {
    pxe_basic_sysinfo_t info;
    memset(&info, 0, sizeof(info));
    pxe_sys_get_basic_info(&info);

    pxe_dirent_t st;
    char probe[48];
    if (info.cdrom_drive) {
        snprintf(probe, sizeof(probe), "%c:\\payload\\system\\PAYLOAD.TXT", info.cdrom_drive);
        if (pxe_stat(probe, &st) == 0 && !st.is_dir) {
            *out_letter = info.cdrom_drive;
            return 0;
        }
    }

    pxe_drive_info_t drvs[26];
    int dn = pxe_get_drives(drvs, 26);
    for (int i = 0; i < dn; i++) {
        if (!drvs[i].present || !drvs[i].letter) continue;
        snprintf(probe, sizeof(probe), "%c:\\payload\\system\\PAYLOAD.TXT", drvs[i].letter);
        if (pxe_stat(probe, &st) == 0 && !st.is_dir) {
            *out_letter = drvs[i].letter;
            return 0;
        }
    }
    (void)inst;
    return -1;
}

static int prepare_gpt_bios_embed(int disk_id, uint16_t size_a, uint16_t size_b,
                                  uint64_t* loc_a, uint64_t* loc_b) {
    uint8_t mbr[512];
    uint8_t gpt[512];
    if (pxe_r0_raw_disk_rw(disk_id, 0, 1, mbr, false) != 0) return -15;
    if (pxe_r0_raw_disk_rw(disk_id, 1, 1, gpt, false) != 0) return -15;

    if (memcmp(gpt, "EFI PART", 8) != 0) return 1; /* Not GPT, use MBR */

    int has_ee = 0;
    for (int i = 0; i < 4; i++) {
        if (mbr[446 + i * 16 + 4] == 0xEEu) {
            has_ee = 1;
            break;
        }
    }
    if (!has_ee) return 1;

    uint32_t hdr_size = get_le32(gpt + 12);
    uint64_t backup_lba = get_le64(gpt + 32);
    uint64_t first_usable = get_le64(gpt + 40);
    uint64_t part_lba = get_le64(gpt + 72);
    uint32_t num_entries = get_le32(gpt + 80);
    uint32_t entry_size = get_le32(gpt + 84);

    if (hdr_size < 92 || hdr_size > 512) return -12;
    if (entry_size < 128 || (512u % entry_size) != 0 || num_entries == 0 || num_entries > 256u) {
        return -12;
    }

    uint32_t table_sects = (num_entries * entry_size + 511u) / 512u;
    uint8_t* tbl = (uint8_t*)malloc((size_t)table_sects * 512u);
    if (!tbl) return -11;
    if (pxe_r0_raw_disk_rw(disk_id, part_lba, table_sects, tbl, false) != 0) {
        free(tbl);
        return -15;
    }

    int last_used = -1;
    for (uint32_t i = 0; i < num_entries; i++) {
        const uint8_t* ent = tbl + (size_t)i * entry_size;
        int nonzero = 0;
        for (int b = 0; b < 16; b++) {
            if (ent[b] != 0) {
                nonzero = 1;
                break;
            }
        }
        if (nonzero) last_used = (int)i;
    }

    uint32_t used_count = (last_used >= 0) ? (uint32_t)(last_used + 1) : 1u;
    uint32_t per_sec = 512u / entry_size;
    uint32_t used_secs = (used_count + per_sec - 1u) / per_sec;
    uint32_t new_count = used_secs * per_sec;
    uint64_t gap_start = part_lba + (uint64_t)used_secs;
    uint64_t stage2_sects = (uint64_t)((size_a + size_b) / 512u);

    if (gap_start + stage2_sects > first_usable) {
        free(tbl);
        return -12;
    }

    *loc_a = gap_start;
    *loc_b = gap_start + (uint64_t)(size_a / 512u);

    uint32_t tbl_crc = crc32_ieee(tbl, (size_t)new_count * entry_size);
    free(tbl);

    put_le32(gpt + 80, new_count);
    put_le32(gpt + 88, tbl_crc);
    put_le32(gpt + 16, 0);
    put_le32(gpt + 16, crc32_ieee(gpt, hdr_size));
    if (pxe_r0_raw_disk_rw(disk_id, 1, 1, gpt, true) != 0) return -12;

    if (backup_lba > first_usable) {
        uint8_t sec_gpt[512];
        if (pxe_r0_raw_disk_rw(disk_id, backup_lba, 1, sec_gpt, false) != 0) return -12;
        if (memcmp(sec_gpt, "EFI PART", 8) == 0) {
            put_le32(sec_gpt + 80, new_count);
            put_le32(sec_gpt + 88, tbl_crc);
            put_le32(sec_gpt + 16, 0);
            put_le32(sec_gpt + 16, crc32_ieee(sec_gpt, hdr_size));
            if (pxe_r0_raw_disk_rw(disk_id, backup_lba, 1, sec_gpt, true) != 0) return -12;
        }
    }
    return 0;
}

static int install_limine_bios_sectors(installer_t* inst, int disk_id) {
    const uint8_t* image = binary_limine_hdd_bin_data;
    size_t image_size = sizeof(binary_limine_hdd_bin_data);
    if (image_size <= 512u) return -15;

    size_t stage2_size = image_size - 512u;
    size_t stage2_sects = (stage2_size + 511u) / 512u;
    uint16_t size_a = (uint16_t)((stage2_sects / 2u) * 512u + ((stage2_sects % 2u) ? 512u : 0u));
    uint16_t size_b = (uint16_t)((stage2_sects / 2u) * 512u);

    uint8_t original_mbr[512];
    if (pxe_r0_raw_disk_rw(disk_id, 0, 1, original_mbr, false) != 0) return -15;

    uint64_t loc_a = 0, loc_b = 0;
    int gpt_res = prepare_gpt_bios_embed(disk_id, size_a, size_b, &loc_a, &loc_b);
    if (gpt_res < 0) return gpt_res;
    if (gpt_res > 0) {
        /* Standard MBR gap */
        uint64_t min_start = 0xFFFFFFFFFFFFFFFFull;
        for (int i = 0; i < 4; i++) {
            const uint8_t* pe = original_mbr + 446 + i * 16;
            uint8_t ptype = pe[4];
            uint32_t st = get_le32(pe + 8);
            uint32_t sc = get_le32(pe + 12);
            if (ptype != 0 && sc > 0 && st > 0 && (uint64_t)st < min_start) {
                min_start = (uint64_t)st;
            }
        }
        loc_a = 1ull;
        loc_b = 1ull + (uint64_t)(size_a / 512u);
        if (min_start == 0xFFFFFFFFFFFFFFFFull || (1ull + (uint64_t)stage2_sects) > min_start) {
            add_log(inst, "MBR gap too small for Limine stage2.");
            return -12;
        }
    }

    /* Stage 2 first half */
    size_t head_bytes = (size_t)size_a;
    uint8_t* head_buf = (uint8_t*)malloc(head_bytes);
    if (!head_buf) return -11;
    memcpy(head_buf, image + 512u, head_bytes);
    int w1 = pxe_r0_raw_disk_rw(disk_id, loc_a, (uint32_t)(size_a / 512u), head_buf, true);
    free(head_buf);
    if (w1 != 0) return -15;

    /* Stage 2 second half */
    size_t tail_off = 512u + (size_t)size_a;
    size_t tail_size = image_size - tail_off;
    size_t tail_sects = (tail_size + 511u) / 512u;
    uint8_t* tail_buf = (uint8_t*)calloc(tail_sects, 512u);
    if (!tail_buf) return -11;
    memcpy(tail_buf, image + tail_off, tail_size);
    int w2 = pxe_r0_raw_disk_rw(disk_id, loc_b, (uint32_t)tail_sects, tail_buf, true);
    free(tail_buf);
    if (w2 != 0) return -15;

    /* MBR Stage 1 */
    uint8_t bootsector[512];
    memcpy(bootsector, image, 512u);
    memcpy(bootsector + 440, original_mbr + 440, 70u);
    put_le16(bootsector + 0x1A4, size_a);
    put_le16(bootsector + 0x1A6, size_b);
    put_le64(bootsector + 0x1A8, loc_a * 512ull);
    put_le64(bootsector + 0x1B0, loc_b * 512ull);

    if (pxe_r0_raw_disk_rw(disk_id, 0, 1, bootsector, true) != 0) return -15;

    /* Read-back verify MBR and first sector of stage2 */
    uint8_t verify_mbr[512];
    if (pxe_r0_raw_disk_rw(disk_id, 0, 1, verify_mbr, false) != 0 ||
        verify_mbr[510] != 0x55u || verify_mbr[511] != 0xAAu ||
        memcmp(verify_mbr + 446, original_mbr + 446, 64u) != 0) {
        return -15;
    }

    uint8_t verify_s2[512];
    if (pxe_r0_raw_disk_rw(disk_id, loc_a, 1, verify_s2, false) != 0 ||
        memcmp(verify_s2, image + 512u, 64u) != 0) {
        return -15;
    }

    char msg[80];
    snprintf(msg, sizeof(msg), "Limine BIOS Stage1/2 OK (LBA %llu / %llu).",
             (unsigned long long)loc_a, (unsigned long long)loc_b);
    add_log(inst, msg);
    return 0;
}

static int read_exact_bytes(int fd, uint8_t* buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        int r = pxe_read(fd, buf + got, n - got);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int verify_file_bytes_equal(const char* src, const char* dst) {
    pxe_dirent_t s1, s2;
    if (pxe_stat(src, &s1) != 0 || pxe_stat(dst, &s2) != 0) return -1;
    if (s1.is_dir || s2.is_dir || s1.size == 0 || s1.size != s2.size) return -1;
    int f1 = pxe_open(src);
    int f2 = pxe_open(dst);
    if (f1 < 0 || f2 < 0) {
        if (f1 >= 0) pxe_close(f1);
        if (f2 >= 0) pxe_close(f2);
        return -1;
    }
    uint8_t b1[256], b2[256];
    uint64_t rem = s1.size;
    int rc = 0;
    while (rem > 0) {
        size_t chunk = (rem > sizeof(b1)) ? sizeof(b1) : (size_t)rem;
        if (read_exact_bytes(f1, b1, chunk) != 0 ||
            read_exact_bytes(f2, b2, chunk) != 0 ||
            memcmp(b1, b2, chunk) != 0) {
            rc = -1;
            break;
        }
        rem -= chunk;
    }
    if (rc == 0) {
        uint8_t extra;
        if (pxe_read(f1, &extra, 1) > 0 || pxe_read(f2, &extra, 1) > 0) {
            rc = -1;
        }
    }
    pxe_close(f1);
    pxe_close(f2);
    return rc;
}

static int run_installation(installer_t* inst) {
    if (inst->sel_part < 0 || inst->sel_part >= inst->part_count) return -1;
    pxe_r0_part_info_t target = inst->parts[inst->sel_part];

    inst->state = STATE_INSTALLING;
    inst->log_count = 0;

    /* Step 1: Format or Skip Format + Resolve target drive letter */
    char target_letter = 0;

    if (inst->fs_choice == 0) {
        if (target.fs_type != PART_FS_FAT16 && target.fs_type != PART_FS_FAT32) {
            add_log(inst, "Error: Skip Format requires existing FAT16/FAT32.");
            return -2;
        }
        set_stage(inst, 10, "Keeping existing filesystem...", "Applying volume label & remounting");
        add_log(inst, "Skipping format on existing FAT partition.");
        if (inst->label_modified && inst->volume_label[0]) {
            if (pxe_r0_format_partition(target.part_index, 0, inst->volume_label) == 0) {
                char lmsg[80];
                snprintf(lmsg, sizeof(lmsg), "Updated volume label to '%s'.", inst->volume_label);
                add_log(inst, lmsg);
            }
        }
    } else {
        set_stage(inst, 6, "Formatting target partition...",
                  inst->fs_choice == PART_FS_FAT32 ? "Creating FAT32 filesystem"
                                                   : "Creating FAT16 filesystem");
        char fmsg[80];
        snprintf(fmsg, sizeof(fmsg), "Formatting P%d (%s, label='%s')...",
                 target.part_index,
                 inst->fs_choice == PART_FS_FAT32 ? "FAT32" : "FAT16",
                 inst->volume_label[0] ? inst->volume_label : "NO NAME");
        add_log(inst, fmsg);
        if (pxe_r0_format_partition(target.part_index, inst->fs_choice,
                                    inst->volume_label[0] ? inst->volume_label : "") != 0) {
            add_log(inst, "Format partition failed!");
            return -2;
        }
    }

    set_stage(inst, 15, "Mounting target volume...", "Refreshing VFS partition table");
    pxe_r0_vfs_remount_all();
    refresh_partitions(inst);

    for (int i = 0; i < inst->part_count; i++) {
        if (inst->parts[i].disk_index == target.disk_index &&
            inst->parts[i].start_lba == target.start_lba) {
            inst->sel_part = i;
            target_letter = inst->parts[i].mounted_letter;
            break;
        }
    }
    if (!target_letter) {
        add_log(inst, "Failed to mount target partition drive letter.");
        return -13;
    }

    char mmsg[64];
    snprintf(mmsg, sizeof(mmsg), "Target mounted at %c:\\", target_letter);
    add_log(inst, mmsg);

    /* Step 2: Locate CD payload */
    set_stage(inst, 18, "Scanning installation source media...", "Looking for \\payload\\system\\PAYLOAD.TXT");
    char src_letter = 0;
    if (find_payload_source_drive(inst, &src_letter) != 0) {
        add_log(inst, "Missing \\payload\\system\\PAYLOAD.TXT on any drive.");
        return -10;
    }
    snprintf(mmsg, sizeof(mmsg), "Source payload media found on %c:\\payload", src_letter);
    add_log(inst, mmsg);

    /* Discover directory tree iteratively */
    rel_path_t* dirs = (rel_path_t*)calloc(MAX_DIRS, sizeof(rel_path_t));
    copy_item_t* files = (copy_item_t*)calloc(MAX_FILES, sizeof(copy_item_t));
    pxe_dirent_t* ents = (pxe_dirent_t*)calloc(256, sizeof(pxe_dirent_t));
    if (!dirs || !files || !ents) {
        free(dirs); free(files); free(ents);
        return -11;
    }

    int dir_head = 0;
    int dir_tail = 1;
    dirs[0].rel[0] = '\0';
    int file_count = 0;

    while (dir_head < dir_tail) {
        const char* rel = dirs[dir_head++].rel;
        char src_dir[256];
        char dst_dir[256];
        if (rel[0]) {
            snprintf(src_dir, sizeof(src_dir), "%c:\\payload\\%s", src_letter, rel);
            snprintf(dst_dir, sizeof(dst_dir), "%c:\\%s", target_letter, rel);
            pxe_mkdir(dst_dir);
        } else {
            snprintf(src_dir, sizeof(src_dir), "%c:\\payload", src_letter);
        }

        int cnt = pxe_listdir(src_dir, ents, 256);
        if (cnt < 0) continue;
        for (int i = 0; i < cnt; i++) {
            if (!ents[i].name[0]) continue;
            if (strcmp(ents[i].name, ".") == 0 || strcmp(ents[i].name, "..") == 0) continue;
            char next_rel[160];
            if (rel[0]) {
                snprintf(next_rel, sizeof(next_rel), "%.80s\\%.76s", rel, ents[i].name);
            } else {
                snprintf(next_rel, sizeof(next_rel), "%.156s", ents[i].name);
            }
            if (ents[i].is_dir) {
                if (dir_tail < MAX_DIRS) {
                    snprintf(dirs[dir_tail].rel, sizeof(dirs[dir_tail].rel), "%.159s", next_rel);
                    dir_tail++;
                }
            } else {
                if (file_count < MAX_FILES) {
                    snprintf(files[file_count].rel, sizeof(files[file_count].rel), "%.159s", next_rel);
                    files[file_count].size = ents[i].size;
                    file_count++;
                }
            }
        }
    }
    free(ents);
    free(dirs);

    if (file_count <= 0) {
        free(files);
        add_log(inst, "No payload files found inside \\payload.");
        return -10;
    }

    snprintf(mmsg, sizeof(mmsg), "Copying %d payload files...", file_count);
    set_stage(inst, 24, mmsg,
              "Includes boot files, APPS, PDEVICE, GAME and Desktop");
    add_log(inst, mmsg);

    /* Step 3: Copy & verify every payload file */
    int pxe_copied = 0;
    int pdv_copied = 0;
    for (int i = 0; i < file_count; i++) {
        /* Skip Live-ISO limine.conf copies; Step 4 deploys limine-installed.conf directly. */
        if (strcasecmp(files[i].rel, "limine.conf") == 0 ||
            strcasecmp(files[i].rel, "boot\\limine.conf") == 0 ||
            strcasecmp(files[i].rel, "boot\\limine\\limine.conf") == 0) {
            continue;
        }

        char src_file[256], dst_file[256];
        snprintf(src_file, sizeof(src_file), "%c:\\payload\\%s", src_letter, files[i].rel);
        snprintf(dst_file, sizeof(dst_file), "%c:\\%s", target_letter, files[i].rel);
        /*
         * Existing-system upgrades preserve the user's Desktop, icon
         * layout, and custom file associations (system\assoc.ini).
         */
        pxe_dirent_t existing;
        if ((starts_with_ci(files[i].rel, "Desktop\\") ||
             strcasecmp(files[i].rel, "system\\assoc.ini") == 0) &&
            pxe_stat(dst_file, &existing) == 0) {
            continue;
        }

        int pct = 24 + ((i * 42) / file_count);
        snprintf(inst->status_detail, sizeof(inst->status_detail), "Copying %d/%d: %s",
                 i + 1, file_count, files[i].rel);
        inst->progress = pct;
        if ((i % 3) == 0 || files[i].size > 65536ull) {
            pump_and_present(inst);
        }

        if (pxe_copy_file(src_file, dst_file, NULL) != 0) {
            char emsg[84];
            snprintf(emsg, sizeof(emsg), "Copy failed: %s", files[i].rel);
            add_log(inst, emsg);
            free(files);
            return -14;
        }
        pxe_dirent_t vst;
        if (pxe_stat(dst_file, &vst) != 0 || vst.is_dir || vst.size != files[i].size) {
            char emsg[84];
            snprintf(emsg, sizeof(emsg), "Size verify failed: %s", files[i].rel);
            add_log(inst, emsg);
            free(files);
            return -14;
        }
        if (ends_with_ci(files[i].rel, ".pxe")) pxe_copied++;
        if (ends_with_ci(files[i].rel, ".pdv")) pdv_copied++;
    }
    free(files);

    snprintf(mmsg, sizeof(mmsg), "Payload OK: %d files (%d .pxe, %d .pdv).",
             file_count, pxe_copied, pdv_copied);
    add_log(inst, mmsg);

    /* Step 4: Deploy limine.conf for offline boot */
    set_stage(inst, 68, "Deploying Limine offline configuration...",
              "Writing boot\\limine.conf and \\limine.conf");
    char bdir1[16], bdir2[24];
    snprintf(bdir1, sizeof(bdir1), "%c:\\boot", target_letter);
    snprintf(bdir2, sizeof(bdir2), "%c:\\boot\\limine", target_letter);
    pxe_mkdir(bdir1);
    pxe_mkdir(bdir2);

    char cfg_src[64];
    snprintf(cfg_src, sizeof(cfg_src), "%c:\\payload\\system\\limine-installed.conf", src_letter);
    pxe_dirent_t cst;
    if (pxe_stat(cfg_src, &cst) != 0) {
        snprintf(cfg_src, sizeof(cfg_src), "%c:\\system\\limine-installed.conf", target_letter);
    }

    const char* stale_cfgs[] = {
        "limine.cfg", "limine\\limine.conf", "limine\\limine.cfg",
        "boot\\limine.cfg", "boot\\limine\\limine.cfg",
        "EFI\\BOOT\\limine.conf", "EFI\\BOOT\\limine.cfg"
    };
    for (size_t i = 0; i < sizeof(stale_cfgs) / sizeof(stale_cfgs[0]); i++) {
        char spath[64];
        snprintf(spath, sizeof(spath), "%c:\\%s", target_letter, stale_cfgs[i]);
        (void)pxe_unlink(spath);
    }

    const char* cfg_targets[3] = {
        "boot\\limine.conf", "boot\\limine\\limine.conf", "limine.conf"
    };
    for (int i = 0; i < 3; i++) {
        char cdst[64];
        snprintf(cdst, sizeof(cdst), "%c:\\%s", target_letter, cfg_targets[i]);
        (void)pxe_unlink(cdst);
        if (pxe_copy_file(cfg_src, cdst, NULL) != 0 ||
            verify_file_bytes_equal(cfg_src, cdst) != 0) {
            add_log(inst, "Failed to deploy/verify limine.conf!");
            return -14;
        }
    }
    pxe_r0_sync_filesystems();

    /* Step 5: Verify critical boot and modular files */
    set_stage(inst, 74, "Verifying installed files...",
              "Checking kernel.elf, limine, APPS\\*.pxe & PDEVICE\\");
    const char* req_files[] = {
        "limine.conf",
        "boot\\limine.conf",
        "boot\\limine\\limine-bios.sys",
        "boot\\kernel.elf",
        "system\\limine-installed.conf",
        "system\\PAYLOAD.TXT",
        "APPS\\install.pxe",
        "APPS\\sysinfo.pxe",
        "APPS\\taskmgr.pxe"
    };
    for (size_t i = 0; i < sizeof(req_files) / sizeof(req_files[0]); i++) {
        char p[80];
        pxe_dirent_t rst;
        snprintf(p, sizeof(p), "%c:\\%s", target_letter, req_files[i]);
        if (pxe_stat(p, &rst) != 0 || rst.is_dir || rst.size == 0) {
            char emsg[84];
            snprintf(emsg, sizeof(emsg), "Missing required file: %s", req_files[i]);
            add_log(inst, emsg);
            return -14;
        }
    }

    char pdev_dir[32];
    pxe_dirent_t pdev_st;
    snprintf(pdev_dir, sizeof(pdev_dir), "%c:\\PDEVICE", target_letter);
    if (pxe_stat(pdev_dir, &pdev_st) != 0 || !pdev_st.is_dir) {
        pxe_mkdir(pdev_dir);
    }

    /* Step 6: Install Limine BIOS MBR + Stage 2 */
    set_stage(inst, 82, "Installing Limine BIOS Bootloader...",
              "Writing Stage 2 and Stage 1 MBR");
    int bios_rc = install_limine_bios_sectors(inst, target.disk_index);
    if (bios_rc != 0) {
        add_log(inst, "Limine BIOS Stage 1/2 installation failed!");
        return bios_rc;
    }

    /* Step 7: Sync filesystems */
    set_stage(inst, 95, "Syncing filesystems...", "Flushing FAT metadata and caches");
    pxe_r0_sync_filesystems();
    pxe_r0_vfs_remount_all();

    set_stage(inst, 100, "Installation Complete!",
              "Remove CD media and click Reboot System.");
    add_log(inst, "Success! Pixel Neko OS is ready for offline boot.");
    return 0;
}

static void start_install(installer_t* inst) {
    if (inst->sel_part < 0 || inst->sel_part >= inst->part_count) return;
    inst->install_error = 0;
    inst->step = STEP_PROGRESS;
    int rc = run_installation(inst);
    inst->install_error = rc;
    if (rc == 0) {
        inst->state = STATE_DONE;
        pxe_beep();
    } else {
        inst->state = STATE_ERROR;
        char est[64];
        snprintf(est, sizeof(est),
                 inst->zh ? "安装失败 (错误码 %d)。" : "Installation failed (code %d).", rc);
        snprintf(inst->stage, sizeof(inst->stage), "%s", est);
        pxe_beep();
    }
    inst->step = STEP_COMPLETE;
    pump_and_present(inst);
}

static void handle_installer_click(installer_t* inst, int mx, int my, int* running) {
    nt6_layout_t l;
    calc_nt6_layout(&inst->surf, &l);

    switch (inst->step) {
        case STEP_WELCOME:
            if (!inst->install_mode &&
                pxe_point_in_rect(mx, my, l.back_x, l.back_y, l.back_w, l.back_h)) {
                *running = 0;
                return;
            }
            if (pxe_point_in_rect(mx, my, l.wbtn_x, l.wbtn_y, l.wbtn_w, l.wbtn_h) ||
                pxe_point_in_rect(mx, my, l.next_x, l.next_y, l.next_w, l.next_h)) {
                inst->step = STEP_SELECT;
                refresh_partitions(inst);
            }
            break;

        case STEP_SELECT:
            if (pxe_point_in_rect(mx, my, l.init_x, l.init_y, l.init_w, l.init_h)) {
                int irc = pxe_r0_init_uninit_disk();
                pxe_r0_vfs_remount_all();
                refresh_partitions(inst);
                char msg[80];
                snprintf(msg, sizeof(msg), "Init Disk finished (rc=%d, parts=%d).",
                         irc, inst->part_count);
                add_log(inst, msg);
                return;
            }
            if (pxe_point_in_rect(mx, my, l.ref_x, l.ref_y, l.ref_w, l.ref_h)) {
                pxe_r0_vfs_remount_all();
                refresh_partitions(inst);
                add_log(inst, "Refreshed disk and partition list.");
                return;
            }
            {
                int max_scr = inst->part_count - l.vis_rows;
                if (max_scr < 0) max_scr = 0;
                if (pxe_point_in_rect(mx, my, l.list_x + l.list_w, l.list_y, SB_W, l.list_h)) {
                    if (my < l.list_y + l.list_h / 2) {
                        if (inst->part_scroll > 0) inst->part_scroll--;
                    } else {
                        if (inst->part_scroll < max_scr) inst->part_scroll++;
                    }
                    return;
                }
                if (pxe_point_in_rect(mx, my, l.list_x, l.list_y, l.list_w, l.list_h)) {
                    int row = (my - l.list_y - 2) / ROW_H;
                    int idx = inst->part_scroll + row;
                    if (row >= 0 && idx >= 0 && idx < inst->part_count) {
                        inst->sel_part = idx;
                        sync_fs_choice_to_selection(inst);
                    }
                    return;
                }
            }
            if (pxe_point_in_rect(mx, my, l.back_x, l.back_y, l.back_w, l.back_h)) {
                inst->step = STEP_WELCOME;
                return;
            }
            if (pxe_point_in_rect(mx, my, l.next_x, l.next_y, l.next_w, l.next_h) &&
                inst->sel_part >= 0 && inst->sel_part < inst->part_count) {
                inst->reinstall_ack = 0;
                sync_fs_choice_to_selection(inst);
                inst->step = inst->existing_on_disk[inst->sel_part]
                                 ? STEP_REINSTALL_WARN : STEP_FORMAT;
            }
            break;

        case STEP_REINSTALL_WARN:
            if (pxe_point_in_rect(mx, my, l.back_x, l.back_y, l.back_w, l.back_h)) {
                inst->reinstall_ack = 0;
                inst->step = STEP_SELECT;
            } else if (pxe_point_in_rect(mx, my, l.next_x, l.next_y, l.next_w, l.next_h)) {
                inst->reinstall_ack = 1;
                inst->step = STEP_FORMAT;
            }
            break;

        case STEP_FORMAT: {
            const pxe_r0_part_info_t* p =
                (inst->sel_part >= 0 && inst->sel_part < inst->part_count)
                    ? &inst->parts[inst->sel_part] : NULL;
            if (pxe_point_in_rect(mx, my, l.lbl_x, l.lbl_y, l.lbl_w, l.lbl_h)) {
                inst->label_focused = 1;
                return;
            }
            inst->label_focused = 0;
            if (pxe_point_in_rect(mx, my, l.fcard_x, l.fcard_y0, l.fcard_w, l.fcard_h)) {
                if (part_supports_fat32(p)) {
                    inst->skip_format = 0;
                    inst->fs_choice = PART_FS_FAT32;
                }
                return;
            }
            if (pxe_point_in_rect(mx, my, l.fcard_x, l.fcard_y1, l.fcard_w, l.fcard_h)) {
                if (part_supports_fat16(p)) {
                    inst->skip_format = 0;
                    inst->fs_choice = PART_FS_FAT16;
                }
                return;
            }
            if (pxe_point_in_rect(mx, my, l.fcard_x, l.fcard_y2, l.fcard_w, l.fcard_h)) {
                if (part_supports_skip_fmt(p)) {
                    inst->skip_format = 1;
                    inst->fs_choice = 0;
                }
                return;
            }
            if (pxe_point_in_rect(mx, my, l.back_x, l.back_y, l.back_w, l.back_h)) {
                inst->label_focused = 0;
                inst->step = (inst->sel_part >= 0 && inst->existing_on_disk[inst->sel_part])
                                 ? STEP_REINSTALL_WARN : STEP_SELECT;
                return;
            }
            if (pxe_point_in_rect(mx, my, l.next_x, l.next_y, l.next_w, l.next_h)) {
                inst->label_focused = 0;
                sync_fs_choice_to_selection(inst);
                inst->step = STEP_CONFIRM;
            }
            break;
        }

        case STEP_CONFIRM:
            if (pxe_point_in_rect(mx, my, l.back_x, l.back_y, l.back_w, l.back_h)) {
                inst->step = STEP_FORMAT;
            } else if (pxe_point_in_rect(mx, my, l.next_x, l.next_y, l.next_w, l.next_h)) {
                start_install(inst);
            }
            break;

        case STEP_PROGRESS:
            break;

        case STEP_COMPLETE:
            if (inst->install_error == 0) {
                if (!inst->install_mode &&
                    pxe_point_in_rect(mx, my, l.back_x, l.back_y, l.back_w, l.back_h)) {
                    *running = 0;
                    return;
                }
                if (pxe_point_in_rect(mx, my, l.shut_x, l.shut_y, l.shut_w, l.shut_h)) {
                    pxe_r0_sync_filesystems();
                    pxe_r0_power_control(PXE_POWER_SHUTDOWN);
                    return;
                }
                if (pxe_point_in_rect(mx, my, l.next_x, l.next_y, l.next_w, l.next_h)) {
                    pxe_r0_sync_filesystems();
                    pxe_r0_power_control(PXE_POWER_REBOOT);
                }
            } else {
                if (pxe_point_in_rect(mx, my, l.back_x, l.back_y, l.back_w + 18, l.back_h)) {
                    inst->state = STATE_IDLE;
                    inst->progress = 0;
                    inst->install_error = 0;
                    inst->step = STEP_SELECT;
                    refresh_partitions(inst);
                    return;
                }
                if (pxe_point_in_rect(mx, my, l.next_x, l.next_y, l.next_w, l.next_h)) {
                    pxe_r0_sync_filesystems();
                    pxe_r0_power_control(PXE_POWER_REBOOT);
                }
            }
            break;
    }
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    installer_t* inst = (installer_t*)calloc(1, sizeof(installer_t));
    if (!inst) return 1;

    inst->fs_choice = PART_FS_FAT32;
    inst->sel_part = -1;
    inst->state = STATE_IDLE;
    inst->step = STEP_WELCOME;
    inst->zh = pxe_is_zh();
    strcpy(inst->preserved_label, inst->zh ? "无卷标 (保留)" : "Unlabeled (Preserved)");
    strcpy(inst->stage, inst->zh ? "请选择目标分区并按步骤继续安装。"
                                 : "Select a target partition and proceed step by step.");

    refresh_partitions(inst);
    inst->install_mode = (inst->sysinfo.boot_mode == 1) ? 1 : 0;
    if (!inst->install_mode) {
        pxe_notify_banner(inst->zh ? "本地/Live 模式下已禁用系统安装程序"
                                   : "INSTALL is disabled in Local/Live mode");
        pxe_beep();
        free(inst);
        return 1;
    }
    add_log(inst, "Installer ready. Ring 0 privileged disk/VFS APIs active.");

    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    if (inst->install_mode) {
        int fw = (inst->sysinfo.screen_w > 64) ? (inst->sysinfo.screen_w - 2) : 798;
        int fh = (inst->sysinfo.screen_h > 64) ? (inst->sysinfo.screen_h - 40) : 560;
        desc.x = 0;
        desc.y = 20;
        desc.w = fw;
        desc.h = fh;
        desc.min_w = fw;
        desc.min_h = fh;
        desc.flags = PXE_WIN_NO_CLOSE;
    } else {
        int ww = (inst->sysinfo.screen_w > 700) ? 680 : (inst->sysinfo.screen_w - 16);
        int wh = (inst->sysinfo.screen_h > 530) ? 472 : (inst->sysinfo.screen_h - 48);
        if (ww < 540) ww = 540;
        if (wh < 400) wh = 400;
        desc.x = -1;
        desc.y = -1;
        desc.w = ww;
        desc.h = wh;
        desc.min_w = ww;
        desc.min_h = wh;
        desc.flags = PXE_WIN_NO_CLOSE | PXE_WIN_CENTERED;
    }
    desc.format = PXE_CANVAS_RGB32;
    strcpy(desc.title, inst->zh ? "Pixel Neko OS 安装程序" : "Install Pixel Neko OS");

    inst->win_id = pxe_win_create(&desc, &inst->surf);
    if (inst->win_id < 0) {
        free(inst);
        return 1;
    }

    int running = 1;
    int dirty = 1;

    while (running) {
        pxe_event_t ev;
        int rc;
        while ((rc = pxe_win_poll_event(inst->win_id, &ev)) > 0) {
            switch (ev.type) {
                case PXE_EV_CLOSE:
                    if (!inst->install_mode && inst->state != STATE_INSTALLING) running = 0;
                    break;
                case PXE_EV_RESIZE:
                    pxe_win_get_surface(inst->win_id, &inst->surf);
                    dirty = 1;
                    break;
                case PXE_EV_REDRAW: {
                    int new_zh = pxe_is_zh();
                    if (new_zh != inst->zh) {
                        inst->zh = new_zh;
                        pxe_win_set_title(inst->win_id,
                                          inst->zh ? "Pixel Neko OS 安装程序" : "Install Pixel Neko OS");
                    }
                    dirty = 1;
                    break;
                }
                case PXE_EV_ACTIVATE:
                    dirty = 1;
                    break;
                case PXE_EV_MOUSE_DOWN: {
                    if (!(ev.buttons & PXE_BTN_LEFT)) break;
                    if (inst->state == STATE_INSTALLING) break;
                    handle_installer_click(inst, ev.x, ev.y, &running);
                    dirty = 1;
                    break;
                }
                case PXE_EV_KEY_DOWN: {
                    if (inst->step == STEP_FORMAT && inst->label_focused &&
                        inst->state != STATE_INSTALLING) {
                        int k = ev.key;
                        if (k == PXE_KEY_BACKSPACE) {
                            size_t len = strlen(inst->volume_label);
                            if (len > 0) {
                                inst->volume_label[len - 1] = '\0';
                                inst->label_modified = 1;
                                dirty = 1;
                            }
                        } else if (k == PXE_KEY_ENTER || k == PXE_KEY_ESC) {
                            inst->label_focused = 0;
                            dirty = 1;
                        } else if (is_valid_fat_label_char(k)) {
                            size_t len = strlen(inst->volume_label);
                            if (len < 11) {
                                if (k >= 'a' && k <= 'z') k -= 32;
                                if (!(len == 0 && k == ' ')) {
                                    inst->volume_label[len] = (char)k;
                                    inst->volume_label[len + 1] = '\0';
                                    inst->label_modified = 1;
                                    dirty = 1;
                                }
                            }
                        }
                    }
                    break;
                }
                default:
                    break;
            }
        }
        if (rc < 0) break;

        if (dirty && running) {
            render_installer(inst);
            pxe_win_present(inst->win_id);
            dirty = 0;
        } else if (running) {
            pxe_sleep_ms(30);
        }
    }

    pxe_win_destroy(inst->win_id);
    free(inst);
    return 0;
}
