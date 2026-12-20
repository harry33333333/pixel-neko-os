/*
 * Pixel Neko OS — Kernel TrueType ClearType Smooth Font Subsystem (Phase 1)
 *
 * Pure-integer FreeType 2 (FTL) with v40 Subpixel Hinting, 3x LCD + 5-tap FIR,
 * Gamma 1.8 linear-light LUT blending, LRU glyph cache, and shared read-only
 * physical page pool for Ring 0 + Ring 3 zero-copy sharing.
 */

#include "font.h"
#include "wm.h"
#include "utf8.h"
#include "vfs.h"
#include "pmm.h"
#include "mm.h"
#include "heap.h"
#include "settings.h"
#include "string.h"
#include "log.h"
#include "neko_abi.h"
#include "spinlock.h"
#include "font_ttf_engine.h"

static phys_addr_t      g_ttf_shm_phys  = 0;
static size_t           g_ttf_shm_pages = 0;
static size_t           g_ttf_shm_size  = 0;
static void*            g_ttf_shm_ptr   = NULL;
static ttf_engine_ctx_t g_ttf_ctx;
static kmutex_t         g_ttf_lock      = KMUTEX_INIT;
static font_aa_mode_t   g_ttf_aa_mode   = FONT_AA_CLEARTYPE_RGB;
static int              g_ttf_legacy_override = 1;

static const char* const s_default_face_files[NEKO_TTF_MAX_FACES] = {
    "NotoSans-Regular.ttf",
    "NotoSans-Bold.ttf",
    "NotoSansMono-Regular.ttf",
    "NotoSansSC-Regular.ttf",
};

static void build_font_path(char* out, size_t out_sz, char drv, const char* filename) {
    if (out_sz < 24) return;
    out[0] = drv;
    out[1] = ':';
    const char* prefix = "\\system\\fonts\\";
    size_t pos = 2;
    for (size_t i = 0; prefix[i] && pos + 1 < out_sz; i++) out[pos++] = prefix[i];
    for (size_t i = 0; filename[i] && pos + 1 < out_sz; i++) out[pos++] = filename[i];
    out[pos] = '\0';
}

/* Optional lightweight parser for system/fonts/fonts.ini custom ui_sans / ui_mono keys */
static void parse_fonts_ini_overrides(char drv, char face_names[NEKO_TTF_MAX_FACES][64]) {
    char ini_path[64];
    build_font_path(ini_path, sizeof(ini_path), drv, "fonts.ini");
    vfs_dirent_t ent;
    if (vfs_find_file(ini_path, &ent) != VFS_OK || ent.is_dir || ent.size == 0 || ent.size > 16384u) {
        return;
    }
    char* buf = (char*)kmalloc((size_t)ent.size + 1u);
    if (!buf) return;
    int rd = vfs_read_file(ini_path, (unsigned char*)buf, (unsigned int)ent.size);
    if (rd <= 0) {
        kfree(buf);
        return;
    }
    buf[rd] = '\0';

    char* p = buf;
    while (*p) {
        char* line = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        if (*p) { *p++ = '\0'; }
        while (*p == '\n' || *p == '\r') p++;

        while (*line == ' ' || *line == '\t') line++;
        if (*line == '\0' || *line == '#' || *line == ';' || *line == '[') continue;

        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char* key = line;
        char* val = eq + 1;

        /* Trim trailing spaces on key */
        size_t kl = strlen(key);
        while (kl > 0 && (key[kl - 1] == ' ' || key[kl - 1] == '\t')) key[--kl] = '\0';
        while (*val == ' ' || *val == '\t') val++;
        size_t vl = strlen(val);
        while (vl > 0 && (val[vl - 1] == ' ' || val[vl - 1] == '\t')) val[--vl] = '\0';
        if (vl == 0 || vl >= 60) continue;

        /* Only accept explicit .ttf filenames for ui_sans / ui_sans_bold / ui_mono / ui_cjk */
        if (vl > 4 && strcmp(val + vl - 4, ".ttf") == 0) {
            if (strcmp(key, "ui_sans") == 0) {
                strncpy(face_names[NEKO_TTF_FACE_SANS_REG], val, 63);
                face_names[NEKO_TTF_FACE_SANS_REG][63] = '\0';
            } else if (strcmp(key, "ui_sans_bold") == 0) {
                strncpy(face_names[NEKO_TTF_FACE_SANS_BOLD], val, 63);
                face_names[NEKO_TTF_FACE_SANS_BOLD][63] = '\0';
            } else if (strcmp(key, "ui_mono") == 0) {
                strncpy(face_names[NEKO_TTF_FACE_MONO_REG], val, 63);
                face_names[NEKO_TTF_FACE_MONO_REG][63] = '\0';
            } else if (strcmp(key, "ui_cjk") == 0) {
                strncpy(face_names[NEKO_TTF_FACE_CJK_REG], val, 63);
                face_names[NEKO_TTF_FACE_CJK_REG][63] = '\0';
            }
        }
    }
    kfree(buf);
}

static bool try_load_ttf_pool_drive(char drv) {
    if (drv < 'A' || drv > 'Z') return false;

    char face_names[NEKO_TTF_MAX_FACES][64];
    for (uint32_t i = 0; i < NEKO_TTF_MAX_FACES; i++) {
        strncpy(face_names[i], s_default_face_files[i], 63);
        face_names[i][63] = '\0';
    }
    parse_fonts_ini_overrides(drv, face_names);

    /* Probe sizes of available TTF files on this drive */
    uint32_t sizes[NEKO_TTF_MAX_FACES];
    uint32_t offsets[NEKO_TTF_MAX_FACES];
    uint32_t cursor = (uint32_t)((sizeof(neko_ttf_shm_header_t) + 15u) & ~15u);
    uint32_t found_count = 0;

    for (uint32_t i = 0; i < NEKO_TTF_MAX_FACES; i++) {
        sizes[i] = 0;
        offsets[i] = 0;
        char path[96];
        build_font_path(path, sizeof(path), drv, face_names[i]);
        vfs_dirent_t ent;
        if (vfs_find_file(path, &ent) == VFS_OK && !ent.is_dir && ent.size > 0u) {
            if ((uint64_t)cursor + (uint64_t)ent.size <= (uint64_t)NEKO_TTF_FONT_MAX_BYTES) {
                offsets[i] = cursor;
                sizes[i] = ent.size;
                cursor = (uint32_t)((cursor + ent.size + 15u) & ~15u);
                found_count++;
            }
        }
    }

    if (found_count == 0u) return false;

    size_t pages = ((size_t)cursor + PAGE_SIZE - 1u) / PAGE_SIZE;
    phys_addr_t phys = pmm_alloc_pages(pages);
    if (!phys) {
        log_printf("[FONT-TTF] Failed to allocate %zu pages for TTF shared pool\n", pages);
        return false;
    }
    void* kv = phys_to_virt(phys);
    if (!kv) {
        pmm_free_pages(phys, pages);
        return false;
    }
    memset(kv, 0, pages * PAGE_SIZE);

    neko_ttf_shm_header_t* hdr = (neko_ttf_shm_header_t*)kv;
    hdr->magic      = NEKO_TTF_SHM_MAGIC;
    hdr->version    = NEKO_TTF_SHM_VERSION;
    hdr->total_size = cursor;
    hdr->face_count = 0;

    for (uint32_t i = 0; i < NEKO_TTF_MAX_FACES; i++) {
        if (sizes[i] == 0u) continue;
        char path[96];
        build_font_path(path, sizeof(path), drv, face_names[i]);
        int rd = vfs_read_file(path, (unsigned char*)kv + offsets[i], sizes[i]);
        if (rd == (int)sizes[i]) {
            hdr->faces[i].offset   = offsets[i];
            hdr->faces[i].size     = sizes[i];
            hdr->faces[i].flags    = 1u;
            hdr->faces[i].reserved = 0u;
            hdr->face_count++;
        }
    }

    if (hdr->face_count == 0u) {
        pmm_free_pages(phys, pages);
        return false;
    }

    if (!ttf_engine_init(&g_ttf_ctx, hdr, kmalloc, kfree)) {
        log_printf("[FONT-TTF] FreeType initialization failed for drive %c:\n", drv);
        pmm_free_pages(phys, pages);
        return false;
    }

    g_ttf_shm_phys  = phys;
    g_ttf_shm_pages = pages;
    g_ttf_shm_size  = cursor;
    g_ttf_shm_ptr   = kv;
    log_printf("[FONT-TTF] Loaded %u faces from %c:\\system\\fonts\\ (%u KiB, %zu shared pages)\n",
               hdr->face_count, drv, (unsigned)(cursor / 1024u), pages);
    return true;
}

void font_ttf_init(void) {
    if (g_ttf_ctx.ready) return;

    char sys_drv = settings_get_system_drive();
    char cd_drv  = vfs_get_boot_cdrom_letter();

    if (sys_drv && try_load_ttf_pool_drive(sys_drv)) return;
    if (cd_drv && cd_drv != sys_drv && try_load_ttf_pool_drive(cd_drv)) return;
    for (char d = 'C'; d <= 'Z'; d++) {
        if (d == sys_drv || d == cd_drv) continue;
        if (try_load_ttf_pool_drive(d)) return;
    }
    log_printf("[FONT-TTF] No system TTF fonts found; bitmap fallback active\n");
}

int font_ttf_is_ready(void) {
    return g_ttf_ctx.ready;
}

void font_ttf_set_aa_mode(font_aa_mode_t mode) {
    if (mode >= FONT_AA_BITMAP && mode <= FONT_AA_CLEARTYPE_BGR) {
        g_ttf_aa_mode = mode;
    }
}

font_aa_mode_t font_ttf_get_aa_mode(void) {
    return g_ttf_aa_mode;
}

void font_ttf_set_legacy_override(int enable_ttf_for_legacy) {
    g_ttf_legacy_override = enable_ttf_for_legacy ? 1 : 0;
}

int font_ttf_get_legacy_override(void) {
    return g_ttf_legacy_override;
}

uint64_t font_ttf_get_shm_phys(void) {
    return (uint64_t)g_ttf_shm_phys;
}

size_t font_ttf_get_shm_pages(void) {
    return g_ttf_shm_pages;
}

size_t font_ttf_get_shm_size(void) {
    return g_ttf_shm_size;
}

const void* font_ttf_get_shm_ptr(void) {
    return g_ttf_shm_ptr;
}

/* Soft white Vista Aero title glow halo behind text bounding box (32bpp/24bpp) */
static void draw_glow_halo_fb(unsigned char* vga, int x, int y, int w, int h) {
    if (!vga || w <= 0 || h <= 0 || screen_bpp < 24) return;
    int pad = 4;
    int x0 = x - pad;
    int y0 = y - pad;
    int x1 = x + w + pad;
    int y1 = y + h + pad;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > screen_w) x1 = screen_w;
    if (y1 > screen_h) y1 = screen_h;

    for (int py = y0; py < y1; py++) {
        int dy = 0;
        if (py < y) dy = y - py;
        else if (py >= y + h) dy = py - (y + h - 1);
        for (int px = x0; px < x1; px++) {
            int dx = 0;
            if (px < x) dx = x - px;
            else if (px >= x + w) dx = px - (x + w - 1);
            int dist2 = dx * dx + dy * dy;
            int max2 = pad * pad;
            if (dist2 >= max2) continue;
            uint32_t alpha = (uint32_t)((max2 - dist2) * 88 / max2);
            if (alpha > 88u) alpha = 88u;
            if (screen_bpp == 32) {
                uint32_t* p = (uint32_t*)(vga + (size_t)py * (size_t)screen_pitch + (size_t)px * 4u);
                *p = ttf_blend_gray_rgb32(*p, 0x00FFFFFFu, (uint8_t)alpha);
            } else if (screen_bpp == 24) {
                uint8_t* p = vga + (size_t)py * (size_t)screen_pitch + (size_t)px * 3u;
                uint32_t dst = ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
                uint32_t out = ttf_blend_gray_rgb32(dst, 0x00FFFFFFu, (uint8_t)alpha);
                p[0] = (uint8_t)(out & 0xFFu);
                p[1] = (uint8_t)((out >> 8) & 0xFFu);
                p[2] = (uint8_t)((out >> 16) & 0xFFu);
            }
        }
    }
}

static void blit_glyph_fb(unsigned char* vga, const ttf_glyph_entry_t* g,
                          int gx, int gy, uint32_t fg, int bgr) {
    if (!vga || !g || g->width_px <= 0 || g->height_px <= 0) return;
    const uint8_t* bm = g_ttf_ctx.pool + g->pool_off;

    for (int row = 0; row < g->height_px; row++) {
        int py = gy + row;
        if (py < 0 || py >= screen_h) continue;
        const uint8_t* srow = bm + row * g->pitch;

        if (screen_bpp == 32) {
            uint32_t* drow = (uint32_t*)(vga + (size_t)py * (size_t)screen_pitch);
            if (g->is_lcd) {
                for (int col = 0; col < g->width_px; col++) {
                    int px = gx + col;
                    if (px < 0 || px >= screen_w) continue;
                    uint8_t aR = srow[col * 3 + 0];
                    uint8_t aG = srow[col * 3 + 1];
                    uint8_t aB = srow[col * 3 + 2];
                    if ((aR | aG | aB) == 0u) continue;
                    drow[px] = ttf_blend_lcd_rgb32(drow[px], fg, aR, aG, aB, bgr);
                }
            } else {
                for (int col = 0; col < g->width_px; col++) {
                    int px = gx + col;
                    if (px < 0 || px >= screen_w) continue;
                    uint8_t a = srow[col];
                    if (a == 0u) continue;
                    drow[px] = ttf_blend_gray_rgb32(drow[px], fg, a);
                }
            }
        } else if (screen_bpp == 24) {
            uint8_t* drow = vga + (size_t)py * (size_t)screen_pitch;
            if (g->is_lcd) {
                for (int col = 0; col < g->width_px; col++) {
                    int px = gx + col;
                    if (px < 0 || px >= screen_w) continue;
                    uint8_t aR = srow[col * 3 + 0];
                    uint8_t aG = srow[col * 3 + 1];
                    uint8_t aB = srow[col * 3 + 2];
                    if ((aR | aG | aB) == 0u) continue;
                    uint8_t* p = drow + px * 3;
                    uint32_t dst = ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
                    uint32_t out = ttf_blend_lcd_rgb32(dst, fg, aR, aG, aB, bgr);
                    p[0] = (uint8_t)(out & 0xFFu);
                    p[1] = (uint8_t)((out >> 8) & 0xFFu);
                    p[2] = (uint8_t)((out >> 16) & 0xFFu);
                }
            } else {
                for (int col = 0; col < g->width_px; col++) {
                    int px = gx + col;
                    if (px < 0 || px >= screen_w) continue;
                    uint8_t a = srow[col];
                    if (a == 0u) continue;
                    uint8_t* p = drow + px * 3;
                    uint32_t dst = ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
                    uint32_t out = ttf_blend_gray_rgb32(dst, fg, a);
                    p[0] = (uint8_t)(out & 0xFFu);
                    p[1] = (uint8_t)((out >> 8) & 0xFFu);
                    p[2] = (uint8_t)((out >> 16) & 0xFFu);
                }
            }
        } else if (screen_bpp == 16) {
            uint16_t* drow = (uint16_t*)(vga + (size_t)py * (size_t)screen_pitch);
            for (int col = 0; col < g->width_px; col++) {
                int px = gx + col;
                if (px < 0 || px >= screen_w) continue;
                uint8_t a = g->is_lcd ? srow[col * 3 + 1] : srow[col];
                if (a == 0u) continue;
                drow[px] = ttf_blend_gray_rgb565(drow[px], fg, a);
            }
        }
    }
}

static unsigned char rgb32_nearest_pal8(uint32_t rgb32) {
    uint32_t r = ((rgb32 >> 16) & 0xFFu) * 5u / 255u;
    uint32_t g = ((rgb32 >> 8)  & 0xFFu) * 5u / 255u;
    uint32_t b = ( rgb32        & 0xFFu) * 5u / 255u;
    if (r == 0 && g == 0 && b == 0) return 0;
    if (r == 5 && g == 5 && b == 5) return 15;
    return (unsigned char)(32u + r + g * 6u + b * 36u);
}

static int font_measure_text_ttf_locked(const char* text, int size_px, uint32_t flags) {
    if (size_px <= 0) size_px = 14;

    int use_lcd = (screen_bpp >= 24) &&
                  (g_ttf_aa_mode == FONT_AA_CLEARTYPE_RGB || g_ttf_aa_mode == FONT_AA_CLEARTYPE_BGR) &&
                  !(flags & FONT_FLAG_GRAYSCALE);

    int max_w = 0;
    int cur_w = 0;
    uint32_t prev_gid = 0;
    uint8_t prev_fid = 0xFFu;
    const char* p = text;

    while (*p) {
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        if (cp == '\n') {
            if (cur_w > max_w) max_w = cur_w;
            cur_w = 0;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        const ttf_glyph_entry_t* g = ttf_engine_get_glyph(&g_ttf_ctx, cp, size_px, flags, use_lcd);
        if (!g) {
            cur_w += (cp < 0x80u) ? 8 : 16;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        if (prev_fid == g->face_id && prev_gid != 0u) {
            cur_w += ttf_engine_get_kerning(&g_ttf_ctx, g->face_id, size_px, prev_gid, g->glyph_idx);
        }
        cur_w += g->advance_x;
        prev_gid = g->glyph_idx;
        prev_fid = g->face_id;
    }
    return (cur_w > max_w) ? cur_w : max_w;
}

int font_measure_text_ttf(const char* text, int size_px, uint32_t flags) {
    if (!text) return 0;
    if (!g_ttf_ctx.ready || g_ttf_aa_mode == FONT_AA_BITMAP || screen_bpp <= 8) {
        return (size_px <= 12) ? font_text_width_small(text) : font_text_width(text);
    }
    kmutex_lock(&g_ttf_lock);
    int w = font_measure_text_ttf_locked(text, size_px, flags);
    kmutex_unlock(&g_ttf_lock);
    return w;
}

void font_draw_text_ttf(unsigned char* vga, int x, int y, const char* text,
                        uint32_t rgb32_fg, int size_px, uint32_t flags) {
    if (!vga || !text) return;
    if (size_px <= 0) size_px = 14;

    /* 8bpp or bitmap mode or TTF not loaded: fall back cleanly to bitmap font */
    if (screen_bpp <= 8 || g_ttf_aa_mode == FONT_AA_BITMAP || !g_ttf_ctx.ready) {
        unsigned char pal = rgb32_nearest_pal8(rgb32_fg);
        int saved = g_ttf_legacy_override;
        g_ttf_legacy_override = 0;
        if (size_px <= 12) font_draw_text_small(vga, x, y, text, pal);
        else               font_draw_text(vga, x, y, text, pal);
        g_ttf_legacy_override = saved;
        return;
    }

    int use_lcd = (screen_bpp >= 24) &&
                  (g_ttf_aa_mode == FONT_AA_CLEARTYPE_RGB || g_ttf_aa_mode == FONT_AA_CLEARTYPE_BGR) &&
                  !(flags & FONT_FLAG_GRAYSCALE);
    if (flags & FONT_FLAG_CLEARTYPE) {
        if (screen_bpp >= 24 && !(flags & FONT_FLAG_GRAYSCALE)) use_lcd = 1;
    }
    int use_bgr = (g_ttf_aa_mode == FONT_AA_CLEARTYPE_BGR) || ((flags & FONT_FLAG_BGR) != 0u);

    kmutex_lock(&g_ttf_lock);
    if (flags & FONT_FLAG_GLOW) {
        int tw = font_measure_text_ttf_locked(text, size_px, flags);
        draw_glow_halo_fb(vga, x, y, tw, size_px + 2);
    }

    int ascender = ttf_engine_get_ascender(&g_ttf_ctx, size_px, flags);
    int line_h = size_px + (size_px / 4);
    if (line_h < size_px + 2) line_h = size_px + 2;

    int pen_x = x;
    int baseline_y = y + ascender;
    uint32_t prev_gid = 0;
    uint8_t prev_fid = 0xFFu;
    unsigned char pal_fallback = rgb32_nearest_pal8(rgb32_fg);
    const char* p = text;

    while (*p) {
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        if (cp == '\n') {
            pen_x = x;
            baseline_y += line_h;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        const ttf_glyph_entry_t* g = ttf_engine_get_glyph(&g_ttf_ctx, cp, size_px, flags, use_lcd);
        if (!g) {
            font_draw_codepoint(vga, pen_x, baseline_y - ascender, cp, pal_fallback);
            pen_x += (cp < 0x80u) ? 8 : 16;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        if (prev_fid == g->face_id && prev_gid != 0u) {
            pen_x += ttf_engine_get_kerning(&g_ttf_ctx, g->face_id, size_px, prev_gid, g->glyph_idx);
        }
        int gx = pen_x + g->bearing_x;
        int gy = baseline_y - g->bearing_y;
        blit_glyph_fb(vga, g, gx, gy, rgb32_fg & 0x00FFFFFFu, use_bgr);
        pen_x += g->advance_x;
        prev_gid = g->glyph_idx;
        prev_fid = g->face_id;
    }
    kmutex_unlock(&g_ttf_lock);
}

void font_draw_text_ttf_surface(void* pixels, int width, int height, int pitch,
                                uint32_t format, int x, int y, const char* text,
                                uint32_t rgb32_fg, int size_px, uint32_t flags) {
    if (!pixels || !text || width <= 0 || height <= 0 || pitch <= 0) return;
    if (!g_ttf_ctx.ready || format != PXE_CANVAS_RGB32) return;
    if (size_px <= 0) size_px = 14;
    rgb32_fg &= 0x00FFFFFFu;

    int use_lcd = !(flags & FONT_FLAG_GRAYSCALE) &&
                  (g_ttf_aa_mode == FONT_AA_CLEARTYPE_RGB || g_ttf_aa_mode == FONT_AA_CLEARTYPE_BGR ||
                   (flags & FONT_FLAG_CLEARTYPE));
    int use_bgr = (g_ttf_aa_mode == FONT_AA_CLEARTYPE_BGR) || ((flags & FONT_FLAG_BGR) != 0u);

    kmutex_lock(&g_ttf_lock);
    int ascender = ttf_engine_get_ascender(&g_ttf_ctx, size_px, flags);
    int line_h = size_px + (size_px / 4);
    if (line_h < size_px + 2) line_h = size_px + 2;

    int pen_x = x;
    int baseline_y = y + ascender;
    uint32_t prev_gid = 0;
    uint8_t prev_fid = 0xFFu;
    const char* p = text;

    while (*p) {
        uint32_t cp = utf8_decode_next(&p);
        if (cp == 0u) break;
        if (cp == '\n') {
            pen_x = x;
            baseline_y += line_h;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        const ttf_glyph_entry_t* g = ttf_engine_get_glyph(&g_ttf_ctx, cp, size_px, flags, use_lcd);
        if (!g) {
            pen_x += (cp < 0x80u) ? 8 : 16;
            prev_gid = 0;
            prev_fid = 0xFFu;
            continue;
        }
        if (prev_fid == g->face_id && prev_gid != 0u) {
            pen_x += ttf_engine_get_kerning(&g_ttf_ctx, g->face_id, size_px, prev_gid, g->glyph_idx);
        }
        int gx = pen_x + g->bearing_x;
        int gy = baseline_y - g->bearing_y;
        const uint8_t* bm = g_ttf_ctx.pool + g->pool_off;
        for (int row = 0; row < g->height_px; row++) {
            int py = gy + row;
            if (py < 0 || py >= height) continue;
            const uint8_t* srow = bm + row * g->pitch;
            uint32_t* drow = (uint32_t*)((uint8_t*)pixels + (size_t)py * (size_t)pitch);
            if (g->is_lcd) {
                for (int col = 0; col < g->width_px; col++) {
                    int px = gx + col;
                    if (px < 0 || px >= width) continue;
                    uint8_t aR = srow[col * 3 + 0];
                    uint8_t aG = srow[col * 3 + 1];
                    uint8_t aB = srow[col * 3 + 2];
                    if ((aR | aG | aB) == 0u) continue;
                    drow[px] = ttf_blend_lcd_rgb32(drow[px], rgb32_fg, aR, aG, aB, use_bgr);
                }
            } else {
                for (int col = 0; col < g->width_px; col++) {
                    int px = gx + col;
                    if (px < 0 || px >= width) continue;
                    uint8_t a = srow[col];
                    if (a == 0u) continue;
                    drow[px] = ttf_blend_gray_rgb32(drow[px], rgb32_fg, a);
                }
            }
        }
        pen_x += g->advance_x;
        prev_gid = g->glyph_idx;
        prev_fid = g->face_id;
    }
    kmutex_unlock(&g_ttf_lock);
}

