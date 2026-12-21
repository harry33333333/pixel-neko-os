#include "settings.h"
#include "audio.h"
#include "boot_framebuffer.h"
#include "fat.h"
#include "gfx_accel.h"
#include "image_dec.h"
#include "limine.h"
#include "log.h"
#include "mouse.h"
#include "string.h"
#include "vfs.h"
#include "neko_time.h"

#define PSE_MAGIC 0x31455350u /* "PSE1" */
#define PSE_VERSION 3u
#define PSE_VERSION_V1 1u
#define PSE_VERSION_V2 2u
#define PSE_WALLPAPER_PATH_MAX 256
#define PSE_THEME_PATH_MAX 256
#define PSE_TZ_NAME_MAX 24
#define PSE_CLOCK_HIDE_DATE     0x01u
#define PSE_CLOCK_HIDE_SECONDS  0x02u
#define PSE_VOLUME_VALID        0x04u
#define PSE_VOLUME_MUTED        0x08u
#define PSE_FLAG_LANG_EN        0x10u
#define PSE_FLAG_DRAG_OUTLINE   0x20u
#define PSE_FLAG_RESIZE_OUTLINE 0x40u
#define PSE_BOOT_CONFIG_MAX     32768

/* v3 layout (current): v2 prefix + solid desktop colour + theme path +
 * committed theme snapshot (Neko Crystal plan §4.5 / §5.4). */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t sequence;
    uint16_t width;
    uint16_t height;
    uint8_t bpp;
    uint8_t mouse_speed;
    uint8_t pattern;          /* legacy v1/v2 field; dropped (always 0) */
    uint8_t wallpaper_mode;
    uint8_t wallpaper_active;
    uint8_t reserved[3];
    char wallpaper_path[PSE_WALLPAPER_PATH_MAX];
    /* v2: timezone (appended before checksum) */
    int16_t tz_offset_min;
    uint8_t tz_valid;
    uint8_t reserved2;
    int8_t  reserved3[2];
    char tz_name[PSE_TZ_NAME_MAX];
    /* v3 additions */
    uint32_t desktop_color;
    char theme_path[PSE_THEME_PATH_MAX];
    pxe_theme_desc_t committed_theme;
    uint32_t checksum;
} __attribute__((packed)) pse_config_t;

/* v2 layout (version 2, size 314) kept for backward compatible reads. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t sequence;
    uint16_t width;
    uint16_t height;
    uint8_t bpp;
    uint8_t mouse_speed;
    uint8_t pattern;
    uint8_t wallpaper_mode;
    uint8_t wallpaper_active;
    uint8_t reserved[3];
    char wallpaper_path[PSE_WALLPAPER_PATH_MAX];
    int16_t tz_offset_min;
    uint8_t tz_valid;
    uint8_t reserved2;
    int8_t  reserved3[2];
    char tz_name[PSE_TZ_NAME_MAX];
    uint32_t checksum;
} __attribute__((packed)) pse_config_v2_t;

/* v1 layout (version 1, size 284) kept for backward compatible reads. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t sequence;
    uint16_t width;
    uint16_t height;
    uint8_t bpp;
    uint8_t mouse_speed;
    uint8_t pattern;
    uint8_t wallpaper_mode;
    uint8_t wallpaper_active;
    uint8_t reserved[3];
    char wallpaper_path[PSE_WALLPAPER_PATH_MAX];
    uint32_t checksum;
} __attribute__((packed)) pse_config_v1_t;

extern volatile struct limine_kernel_file_request kernel_file_request;
extern int screen_w;
extern int screen_h;
extern int screen_bpp;
uint32_t g_desktop_color = WM_DESKTOP_COLOR_DEFAULT;

static settings_boot_mode_t g_boot_mode = SETTINGS_BOOT_LIVE;
static char g_system_drive = 0;

char settings_get_system_drive(void) {
    return g_system_drive;
}

char settings_get_active_drive(void) {
    if (g_boot_mode == SETTINGS_BOOT_LOCAL && g_system_drive) {
        return g_system_drive;
    }
    char cd = vfs_get_boot_cdrom_letter();
    if (cd) {
        vfs_drive_t* drv = vfs_get_drive(cd);
        if (drv && drv->present && drv->mounted) {
            return cd;
        }
    }
    if (g_system_drive) return g_system_drive;
    for (char d = 'C'; d <= 'Z'; d++) {
        vfs_drive_t* drv = vfs_get_drive(d);
        if (!drv || !drv->present || !drv->mounted || !drv->is_supported) continue;
        char probe[40];
        probe[0] = d;
        probe[1] = ':';
        strcpy(probe + 2, "\\system\\fonts\\fonts.ini");
        vfs_dirent_t ent;
        if (vfs_find_file(probe, &ent) == VFS_OK && !ent.is_dir) {
            return d;
        }
    }
    return 0;
}
static char g_config_path[2][40];
static int g_active_slot = -1;
static uint32_t g_sequence = 0;
static int g_saved_width = 0;
static int g_saved_height = 0;
static int g_saved_bpp = 0;
static int g_saved_refresh_hz = 60;
static char g_wallpaper_path[PSE_WALLPAPER_PATH_MAX];
static char g_theme_path[PSE_THEME_PATH_MAX];
static pxe_theme_desc_t g_committed_theme;
static bool g_missing_notice_logged = false;
static bool g_clock_show_date = true;
static bool g_clock_show_seconds = true;
static bool g_lang_zh = true;
static bool g_drag_full_window = true;
static bool g_resize_full_window = true;

static unsigned int copy_text(char* target, unsigned int capacity,
                              const char* source) {
    unsigned int index = 0;
    if (!target || capacity == 0) return 0;
    while (source && source[index] && index + 1 < capacity) {
        target[index] = source[index];
        index++;
    }
    target[index] = '\0';
    return index;
}

static void append_text(char* target, unsigned int capacity,
                        const char* source) {
    unsigned int used = 0;
    if (!target || !source || capacity == 0) return;
    while (target[used] && used + 1 < capacity) used++;
    copy_text(target + used, capacity - used, source);
}

static void make_drive_path(char* output, unsigned int capacity, char drive,
                            const char* suffix) {
    if (!output || capacity < 4) return;
    output[0] = drive;
    output[1] = ':';
    output[2] = '\0';
    append_text(output, capacity, suffix);
}

static bool file_exists(const char* path) {
    vfs_dirent_t entry;
    return path && vfs_find_file(path, &entry) == VFS_OK && !entry.is_dir;
}

static bool path_has_file(char drive, const char* suffix) {
    char path[96];
    make_drive_path(path, sizeof(path), drive, suffix);
    return file_exists(path);
}

static bool boot_disk_matches(blkdev_t* dev, uint32_t disk_id) {
    if (!dev || disk_id == 0) return true;
    unsigned char mbr[512];
    if (block_read(dev, 0, 1, mbr) != 0) return false;
    uint32_t signature = (uint32_t)mbr[440] |
                         ((uint32_t)mbr[441] << 8) |
                         ((uint32_t)mbr[442] << 16) |
                         ((uint32_t)mbr[443] << 24);
    return signature == disk_id;
}

static bool find_system_partition(void) {
    if (g_boot_mode != SETTINGS_BOOT_LOCAL) return false;
    if (kernel_file_request.response &&
        kernel_file_request.response->kernel_file &&
        kernel_file_request.response->kernel_file->media_type ==
            LIMINE_MEDIA_TYPE_OPTICAL) {
        log_printf("[SETTINGS] Local mode rejected on optical boot media\n");
        return false;
    }

    const struct limine_file* boot_file =
        kernel_file_request.response ?
            kernel_file_request.response->kernel_file : NULL;
    uint32_t boot_disk_id = boot_file ? boot_file->mbr_disk_id : 0;
    for (int relaxed = 0; relaxed < 2; relaxed++) {
        for (char letter = 'C'; letter <= 'Z'; letter++) {
            vfs_drive_t* drive = vfs_get_drive(letter);
            if (!drive || !drive->present || !drive->mounted ||
                drive->is_readonly ||
                (drive->drv_type != VFS_DRV_HDD &&
                 drive->drv_type != VFS_DRV_USB) ||
                !drive->dev || !drive->is_supported) {
                continue;
            }
            if (drive->fs_type != PART_FS_FAT12 &&
                drive->fs_type != PART_FS_FAT16 &&
                drive->fs_type != PART_FS_FAT32 &&
                drive->fs_type != PART_FS_EXFAT) {
                continue;
            }
            if (relaxed == 0 &&
                !boot_disk_matches(drive->dev, boot_disk_id)) {
                continue;
            }
            /*
             * PAYLOAD.TXT is optional for systems installed by older
             * releases.  The kernel plus the system app directory are the
             * stable identity of an installed Pixel Neko volume.
             */
            if (path_has_file(letter, "\\boot\\kernel.elf") &&
                (path_has_file(letter, "\\APPS\\files.pxe") ||
                 path_has_file(letter, "\\system\\PAYLOAD.TXT"))) {
                g_system_drive = letter;
                make_drive_path(g_config_path[0], sizeof(g_config_path[0]),
                                letter, "\\system\\PIXEL.pse");
                make_drive_path(g_config_path[1], sizeof(g_config_path[1]),
                                letter, "\\system\\PIXEL2.pse");
                log_printf("[SETTINGS] system partition=%c (%s): config=%s\n",
                           letter, relaxed ? "fallback scan" : "boot disk",
                           g_config_path[0]);
                return true;
            }
        }
    }
    return false;
}

static uint32_t pse_crc32(const uint8_t* data, size_t length) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t index = 0; index < length; index++) {
        crc ^= data[index];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static bool text_has_terminator(const char* text, size_t capacity) {
    for (size_t index = 0; index < capacity; index++) {
        if (text[index] == '\0') return true;
    }
    return false;
}

static bool pse_common_valid(uint32_t magic, uint16_t version, uint16_t size,
                             uint16_t expected_version, uint16_t expected_size,
                             uint32_t sequence, uint8_t mouse_speed,
                             uint8_t pattern, uint8_t wallpaper_mode,
                             uint8_t wallpaper_active, const char* wallpaper_path,
                             size_t path_size) {
    if (magic != PSE_MAGIC || version != expected_version ||
        size != expected_size ||
        sequence == 0 ||
        mouse_speed < 1 || mouse_speed > 5 ||
        pattern > 5 || wallpaper_mode > WP_MODE_CENTER ||
        wallpaper_active > 1 ||
        !text_has_terminator(wallpaper_path, path_size)) {
        return false;
    }
    return true;
}

static bool pse_valid_v1(const pse_config_v1_t* config) {
    if (!config ||
        !pse_common_valid(config->magic, config->version, config->size,
                          PSE_VERSION_V1, sizeof(*config), config->sequence,
                          config->mouse_speed, config->pattern,
                          config->wallpaper_mode, config->wallpaper_active,
                          config->wallpaper_path, sizeof(config->wallpaper_path))) {
        return false;
    }
    uint32_t expected = pse_crc32(
        (const uint8_t*)config, sizeof(*config) - sizeof(config->checksum));
    return expected == config->checksum;
}

static bool pse_valid_v2(const pse_config_v2_t* config) {
    if (!config ||
        !pse_common_valid(config->magic, config->version, config->size,
                          PSE_VERSION_V2, sizeof(*config), config->sequence,
                          config->mouse_speed, config->pattern,
                          config->wallpaper_mode, config->wallpaper_active,
                          config->wallpaper_path, sizeof(config->wallpaper_path)) ||
        config->tz_valid > 1 ||
        !text_has_terminator(config->tz_name, sizeof(config->tz_name))) {
        return false;
    }
    uint32_t expected = pse_crc32(
        (const uint8_t*)config, sizeof(*config) - sizeof(config->checksum));
    return expected == config->checksum;
}

static bool pse_theme_desc_valid(const pxe_theme_desc_t* desc) {
    if (!desc) return false;
    /* An all-zero descriptor means "no committed snapshot yet". */
    if (desc->size == 0 && desc->version == 0) return true;
    if (desc->size != (uint16_t)sizeof(pxe_theme_desc_t) ||
        desc->version != PXE_THEME_DESC_VERSION) {
        return false;
    }
    if (desc->tier > PXE_THEME_TIER_NEKO_CRYSTAL ||
        desc->glass_opacity > 100u ||
        desc->desktop_mode > 1u ||
        desc->wallpaper_mode > WP_MODE_CENTER ||
        desc->sound_scheme > PXE_THEME_SOUND_SILENT ||
        desc->sound_volume > 100u ||
        (desc->glass_color & 0xFF000000u) != 0u ||
        (desc->desktop_color & 0xFF000000u) != 0u) {
        return false;
    }
    if (!text_has_terminator(desc->wallpaper_path, sizeof(desc->wallpaper_path)) ||
        !text_has_terminator(desc->startup_wav, sizeof(desc->startup_wav)) ||
        !text_has_terminator(desc->shutdown_wav, sizeof(desc->shutdown_wav)) ||
        !text_has_terminator(desc->theme_name, sizeof(desc->theme_name))) {
        return false;
    }
    return true;
}

static bool pse_valid_v3(const pse_config_t* config) {
    if (!config ||
        config->magic != PSE_MAGIC ||
        config->version != PSE_VERSION ||
        config->size != (uint16_t)sizeof(*config) ||
        config->sequence == 0 ||
        config->mouse_speed < 1 || config->mouse_speed > 5 ||
        config->wallpaper_mode > WP_MODE_CENTER ||
        config->wallpaper_active > 1 ||
        config->tz_valid > 1 ||
        (config->desktop_color & 0xFF000000u) != 0u ||
        !text_has_terminator(config->wallpaper_path, sizeof(config->wallpaper_path)) ||
        !text_has_terminator(config->tz_name, sizeof(config->tz_name)) ||
        !text_has_terminator(config->theme_path, sizeof(config->theme_path))) {
        return false;
    }
    pxe_theme_desc_t desc;
    memcpy(&desc, (const void*)&config->committed_theme, sizeof(desc));
    if (!pse_theme_desc_valid(&desc)) {
        return false;
    }
    uint32_t expected = pse_crc32(
        (const uint8_t*)config, sizeof(*config) - sizeof(config->checksum));
    return expected == config->checksum;
}

static void pse_init_v3_defaults(pse_config_t* config, uint32_t sequence) {
    memset(config, 0, sizeof(*config));
    config->magic = PSE_MAGIC;
    config->version = PSE_VERSION;
    config->size = (uint16_t)sizeof(*config);
    config->sequence = sequence;
    config->desktop_color = WM_DESKTOP_COLOR_DEFAULT;
    config->theme_path[0] = '\0';
    config->committed_theme.size = 0;
    config->committed_theme.version = 0;
    config->checksum = 0;
}

static bool read_slot_path(const char* path, pse_config_t* config,
                           uint16_t* out_src_version) {
    if (!path || !path[0] || !config) return false;
    pse_config_t buffer;
    memset(&buffer, 0, sizeof(buffer));
    int read = vfs_read_file(path, (unsigned char*)&buffer, sizeof(buffer));
    if (read == (int)sizeof(pse_config_t) && pse_valid_v3(&buffer)) {
        *config = buffer;
        if (out_src_version) *out_src_version = PSE_VERSION;
        return true;
    }
    if (read == (int)sizeof(pse_config_v2_t)) {
        pse_config_v2_t v2;
        memcpy(&v2, &buffer, sizeof(v2));
        if (!pse_valid_v2(&v2)) return false;
        pse_init_v3_defaults(config, v2.sequence);
        config->width = v2.width;
        config->height = v2.height;
        config->bpp = v2.bpp;
        config->mouse_speed = v2.mouse_speed;
        config->pattern = 0; /* legacy pattern field dropped */
        config->wallpaper_mode = v2.wallpaper_mode;
        config->wallpaper_active = v2.wallpaper_active;
        memcpy(config->reserved, v2.reserved, sizeof(config->reserved));
        memcpy(config->wallpaper_path, v2.wallpaper_path, sizeof(config->wallpaper_path));
        config->tz_offset_min = v2.tz_offset_min;
        config->tz_valid = v2.tz_valid;
        config->reserved2 = v2.reserved2;
        config->reserved3[0] = v2.reserved3[0];
        config->reserved3[1] = v2.reserved3[1];
        memcpy(config->tz_name, v2.tz_name, sizeof(config->tz_name));
        if (out_src_version) *out_src_version = PSE_VERSION_V2;
        return true;
    }
    if (read == (int)sizeof(pse_config_v1_t)) {
        pse_config_v1_t v1;
        memcpy(&v1, &buffer, sizeof(v1));
        if (!pse_valid_v1(&v1)) return false;
        pse_init_v3_defaults(config, v1.sequence);
        config->width = v1.width;
        config->height = v1.height;
        config->bpp = v1.bpp;
        config->mouse_speed = v1.mouse_speed;
        config->pattern = 0; /* legacy pattern field dropped */
        config->wallpaper_mode = v1.wallpaper_mode;
        config->wallpaper_active = v1.wallpaper_active;
        memcpy(config->reserved, v1.reserved, sizeof(config->reserved));
        memcpy(config->wallpaper_path, v1.wallpaper_path, sizeof(config->wallpaper_path));
        config->tz_offset_min = 0;
        config->tz_valid = 0;
        config->tz_name[0] = '\0';
        if (out_src_version) *out_src_version = PSE_VERSION_V1;
        return true;
    }
    return false;
}

static bool read_slot_ex(int slot, pse_config_t* config, uint16_t* out_src_version) {
    if (slot < 0 || slot > 1) return false;
    return read_slot_path(g_config_path[slot], config, out_src_version);
}

static bool read_slot(int slot, pse_config_t* config) {
    return read_slot_ex(slot, config, NULL);
}

static bool pse_resolution_known(int width, int height, int bpp) {
    if (width < GFX_MIN_WIDTH || height < GFX_MIN_HEIGHT) return false;
    if (width > 16384 || height > 16384) return false;
    return (bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32);
}

static char* append_unsigned(char* out, unsigned int value) {
    char digits[12];
    int count = 0;
    do {
        digits[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value && count < (int)sizeof(digits));
    while (count > 0) *out++ = digits[--count];
    return out;
}

static void format_boot_resolution(char* out, size_t capacity,
                                   int width, int height, int bpp) {
    if (!out || capacity < 12) return;
    char* cursor = out;
    cursor = append_unsigned(cursor, (unsigned int)width);
    *cursor++ = 'x';
    cursor = append_unsigned(cursor, (unsigned int)height);
    *cursor++ = 'x';
    cursor = append_unsigned(cursor, (unsigned int)bpp);
    *cursor = '\0';
}

static bool replace_first_resolution(char* text, int length,
                                     size_t capacity,
                                     const char* resolution,
                                     int* out_length) {
    if (!text || !resolution || length <= 0 || (size_t)length >= capacity) {
        return false;
    }
    size_t new_length = strlen(resolution);
    int cursor = 0;
    while (cursor < length) {
        int line_start = cursor;
        while (line_start < length &&
               (text[line_start] == ' ' || text[line_start] == '\t')) {
            line_start++;
        }
        static const char key[] = "resolution:";
        bool match = line_start + (int)sizeof(key) - 1 <= length;
        for (size_t index = 0; match && index < sizeof(key) - 1; index++) {
            if (text[line_start + (int)index] != key[index]) match = false;
        }
        int line_end = cursor;
        while (line_end < length && text[line_end] != '\r' &&
               text[line_end] != '\n') {
            line_end++;
        }
        if (match) {
            int value_start = line_start + (int)sizeof(key) - 1;
            while (value_start < line_end &&
                   (text[value_start] == ' ' || text[value_start] == '\t')) {
                value_start++;
            }
            int old_length = line_end - value_start;
            int delta = (int)new_length - old_length;
            if ((size_t)(length + delta) >= capacity) return false;
            memmove(text + line_end + delta, text + line_end,
                    (size_t)(length - line_end + 1));
            memcpy(text + value_start, resolution, new_length);
            if (out_length) *out_length = length + delta;
            return true;
        }
        cursor = line_end;
        while (cursor < length &&
               (text[cursor] == '\r' || text[cursor] == '\n')) {
            cursor++;
        }
    }
    return false;
}

bool settings_stage_boot_resolution(int width, int height, int bpp) {
    if (!pse_resolution_known(width, height, bpp) ||
        settings_get_boot_mode() != SETTINGS_BOOT_LOCAL) {
        return false;
    }
    char drive = settings_get_system_drive();
    if (!drive) return false;

    char resolution[24];
    format_boot_resolution(resolution, sizeof(resolution),
                           width, height, bpp);
    static char source[PSE_BOOT_CONFIG_MAX];
    static char updated[PSE_BOOT_CONFIG_MAX];
    static const char* const suffixes[] = {
        "\\boot\\limine.conf",
        "\\limine.conf",
        "\\boot\\limine\\limine.conf"
    };
    int updated_files = 0;
    for (size_t index = 0;
         index < sizeof(suffixes) / sizeof(suffixes[0]); index++) {
        char path[64];
        path[0] = drive;
        path[1] = ':';
        strcpy(path + 2, suffixes[index]);
        memset(source, 0, sizeof(source));
        int length = vfs_read_file(path, (unsigned char*)source,
                                   sizeof(source) - 1);
        if (length <= 0) continue;
        memcpy(updated, source, (size_t)length + 1);
        int updated_length = 0;
        if (!replace_first_resolution(updated, length, sizeof(updated),
                                      resolution, &updated_length)) {
            continue;
        }
        if (vfs_write_file(path, (const unsigned char*)updated,
                           (unsigned int)updated_length) == 0) {
            updated_files++;
        }
    }
    if (updated_files == 0) {
        log_printf("[SETTINGS] Could not update a writable Limine config.\n");
        return false;
    }

    settings_set_resolution(width, height, bpp);
    if (!settings_save()) {
        log_printf("[SETTINGS] Mode config written, but .pse save failed.\n");
        return false;
    }
    (void)vfs_sync_usb_drives();
    log_printf("[SETTINGS] Staged real boot mode %dx%dx%d in %d config file(s)\n",
               width, height, bpp, updated_files);
    return true;
}

static void apply_resolution(const pse_config_t* config) {
    int old_w = screen_w;
    int old_h = screen_h;
    int old_bpp = screen_bpp;
    int old_hz = gfx_accel_get_current_refresh_hz();
    int width = config->width;
    int height = config->height;
    int bpp = config->bpp;
    int hz = (config->reserved[2] >= 24u) ? (int)config->reserved[2] : 60;

    if (!pse_resolution_known(width, height, bpp)) {
        log_printf("[SETTINGS] invalid resolution %dx%d@%d; using %dx%d@%d\n",
                   width, height, bpp, old_w, old_h, old_bpp);
        goto fallback;
    }
    if (width == old_w && height == old_h && bpp == old_bpp && hz == old_hz) {
        g_saved_width = width;
        g_saved_height = height;
        g_saved_bpp = bpp;
        g_saved_refresh_hz = hz;
        return;
    }
    if (!gfx_accel_can_change_mode_ex(width, height, bpp, hz)) {
        if (hz != 60) {
            log_printf("[SETTINGS] unsupported refresh %dHz for %dx%d@%d; "
                       "falling back to 60Hz\n",
                       hz, width, height, bpp);
        }
        hz = 60;
        if (!gfx_accel_can_change_mode_ex(width, height, bpp, hz)) {
            log_printf("[SETTINGS] unsupported resolution %dx%d@%d; "
                       "keeping %dx%d@%d\n",
                       width, height, bpp, old_w, old_h, old_bpp);
            goto fallback;
        }
    }
    if (!gfx_accel_try_set_mode_ex(width, height, bpp, hz)) {
        log_printf("[SETTINGS] failed resolution %dx%d@%d (%dHz); "
                   "rolling back to %dx%d@%d\n",
                   width, height, bpp, hz, old_w, old_h, old_bpp);
        gfx_accel_try_set_mode_ex(old_w, old_h, old_bpp, old_hz);
        goto fallback;
    }
    g_saved_width = width;
    g_saved_height = height;
    g_saved_bpp = bpp;
    g_saved_refresh_hz = gfx_accel_get_current_refresh_hz();
    log_printf("[SETTINGS] restored resolution %dx%d@%d (%dHz)\n",
               width, height, bpp, g_saved_refresh_hz);
    return;

fallback:
    g_saved_width = old_w;
    g_saved_height = old_h;
    g_saved_bpp = old_bpp;
    g_saved_refresh_hz = old_hz;
}

void settings_set_boot_mode(settings_boot_mode_t mode) {
    g_boot_mode = mode;
}

settings_boot_mode_t settings_get_boot_mode(void) {
    return g_boot_mode;
}

void settings_init(void) {
    wallpaper_init();
    g_system_drive = 0;
    g_config_path[0][0] = '\0';
    g_config_path[1][0] = '\0';
    g_active_slot = -1;
    g_sequence = 0;
    g_saved_width = 0;
    g_saved_height = 0;
    g_saved_bpp = 0;
    g_wallpaper_path[0] = '\0';
    g_theme_path[0] = '\0';
    g_desktop_color = WM_DESKTOP_COLOR_DEFAULT;
    memset(&g_committed_theme, 0, sizeof(g_committed_theme));
    g_missing_notice_logged = false;
    g_clock_show_date = true;
    g_clock_show_seconds = true;
    g_lang_zh = true;
    g_drag_full_window = true;
    g_resize_full_window = true;
    time_set_timezone_ex(480, "Asia/Shanghai");

    if (g_boot_mode != SETTINGS_BOOT_LOCAL) {
        log_printf("[SETTINGS] persistent config disabled in %s mode\n",
                   g_boot_mode == SETTINGS_BOOT_INSTALLER ?
                       "installer" : "live");
        return;
    }
    if (!find_system_partition()) {
        log_printf("[SETTINGS] local boot has no writable installed system "
                   "partition; persistence disabled\n");
        return;
    }

    pse_config_t records[2];
    bool valid0 = read_slot(0, &records[0]);
    bool valid1 = read_slot(1, &records[1]);
    int sel = -1;
    if (valid0 && valid1) {
        sel = (records[1].sequence > records[0].sequence) ? 1 : 0;
    } else if (valid0) {
        sel = 0;
    } else if (valid1) {
        sel = 1;
    }
    if (sel >= 0) {
        g_lang_zh = (records[sel].reserved[0] & PSE_FLAG_LANG_EN) == 0;
        g_drag_full_window = (records[sel].reserved[0] & PSE_FLAG_DRAG_OUTLINE) == 0;
        g_resize_full_window = (records[sel].reserved[0] & PSE_FLAG_RESIZE_OUTLINE) == 0;
        if (records[sel].tz_valid) {
            time_set_timezone_ex(records[sel].tz_offset_min, records[sel].tz_name);
        }
    }
}

bool settings_storage_available(void) {
    return g_boot_mode == SETTINGS_BOOT_LOCAL && g_system_drive != 0 &&
           g_config_path[0][0] != '\0';
}

int settings_is_system_readonly(void) {
    if (g_boot_mode != SETTINGS_BOOT_LOCAL) return 1;
    if (!g_system_drive) return 1;
    vfs_drive_t* drive = vfs_get_drive(g_system_drive);
    if (!drive || !drive->present || !drive->mounted) return 1;
    if (!drive->is_supported || drive->is_readonly) return 1;
    return 0;
}

uint8_t settings_peek_sound_scheme(void) {
    /* Peek only the committed v3 theme snapshot's sound_scheme byte without
     * triggering a full settings_load() (boot chime selection in §6.3). */
    static pse_config_t buffer;
    if (!g_config_path[0][0] && !g_config_path[1][0]) return PXE_SOUND_WAV;
    int best = -1;
    uint32_t best_seq = 0;
    uint8_t scheme = PXE_SOUND_WAV;
    for (int s = 0; s < 2; s++) {
        if (!g_config_path[s][0]) continue;
        memset(&buffer, 0, sizeof(buffer));
        int rd = vfs_read_file(g_config_path[s], (unsigned char*)&buffer,
                               sizeof(buffer));
        if (rd != (int)sizeof(pse_config_t) || !pse_valid_v3(&buffer)) continue;
        if (best < 0 || buffer.sequence > best_seq) {
            best = s;
            best_seq = buffer.sequence;
            pxe_theme_desc_t desc;
            memcpy(&desc, (const void*)&buffer.committed_theme, sizeof(desc));
            if (wm_theme_desc_validate(&desc)) {
                scheme = desc.sound_scheme;
            } else {
                scheme = PXE_SOUND_WAV;
            }
        }
    }
    if (scheme > PXE_SOUND_SILENT) scheme = PXE_SOUND_WAV;
    return scheme;
}

void settings_theme_on_commit(const pxe_theme_desc_t* desc, const char* theme_path) {
    settings_set_committed_theme(desc, theme_path);
}

const char* settings_get_committed_theme_path(void) {
    return g_theme_path;
}

static const char k_migrated_theme_name[] =
    "\xe6\x88\x91\xe7\x9a\x84\xe4\xb8\xbb\xe9\xa2\x98"
    " (\xe5\x8d\x87\xe7\xba\xa7\xe8\xbf\x81\xe7\xa7\xbb)";
static const char k_migrated_theme_file[] =
    "\xe6\x88\x91\xe7\x9a\x84\xe4\xb8\xbb\xe9\xa2\x98"
    " (\xe5\x8d\x87\xe7\xba\xa7\xe8\xbf\x81\xe7\xa7\xbb).pth";

static void make_drive_path2(char* out, unsigned int cap, char drive,
                             const char* suffix1, const char* suffix2) {
    if (!out || cap < 4) return;
    out[0] = drive ? drive : 'C';
    out[1] = ':';
    out[2] = '\0';
    append_text(out, cap, suffix1);
    if (suffix2) append_text(out, cap, suffix2);
}

static void settings_ensure_builtin_themes(void) {
    if (settings_is_system_readonly()) return;
    char drive = g_system_drive;
    if (!drive) return;
    char dir[40];
    make_drive_path2(dir, sizeof(dir), drive, "\\system\\themes", NULL);
    vfs_dirent_t ent;
    if (vfs_find_file(dir, &ent) != VFS_OK || !ent.is_dir) {
        (void)vfs_mkdir(dir);
    }
    for (int i = 0; i < WM_THEME_BUILTIN_COUNT; i++) {
        char path[96];
        make_drive_path2(path, sizeof(path), drive, "\\system\\themes\\",
                         wm_theme_builtin_filename(i));
        if (vfs_find_file(path, &ent) == VFS_OK && !ent.is_dir) continue;
        const char* text = wm_theme_builtin_text(i);
        unsigned int len = (unsigned int)strlen(text);
        if (vfs_write_file(path, (const unsigned char*)text, len) == VFS_OK) {
            log_printf("[THEME] restored built-in theme %s\n", path);
        } else {
            log_printf("[THEME] failed to restore built-in theme %s\n", path);
        }
    }
}

static void settings_resolve_legacy_wallpaper(const pse_config_t* rec, char drive,
                                              char* out, unsigned int cap) {
    out[0] = '\0';
    if (!rec || !rec->wallpaper_path[0]) return;
    if (rec->wallpaper_path[1] == ':') {
        copy_text(out, cap, rec->wallpaper_path);
        return;
    }
    out[0] = drive ? drive : 'C';
    out[1] = ':';
    out[2] = '\0';
    append_text(out, cap, rec->wallpaper_path);
}

static void settings_theme_make_migration(const pse_config_t* rec, char drive,
                                          pxe_theme_desc_t* desc,
                                          char* out_path, unsigned int path_cap) {
    wm_theme_builtin_desc(1, desc);
    copy_text(desc->theme_name, sizeof(desc->theme_name), k_migrated_theme_name);
    desc->desktop_color = WM_DESKTOP_COLOR_DEFAULT;
    desc->sound_scheme = PXE_SOUND_WAV;
    desc->sound_volume = 80u;
    if (rec->wallpaper_active && rec->wallpaper_path[0]) {
        desc->desktop_mode = PXE_DESKTOP_MODE_WALLPAPER;
        settings_resolve_legacy_wallpaper(rec, drive, desc->wallpaper_path,
                                          sizeof(desc->wallpaper_path));
        desc->wallpaper_mode = (rec->wallpaper_mode <= WP_MODE_CENTER)
                                   ? rec->wallpaper_mode : WP_MODE_FILL;
    } else {
        desc->desktop_mode = PXE_DESKTOP_MODE_COLOR;
        desc->wallpaper_path[0] = '\0';
        desc->wallpaper_mode = WP_MODE_FILL;
    }
    make_drive_path2(out_path, path_cap, drive, "\\system\\themes\\",
                     k_migrated_theme_file);
}

static void settings_theme_make_v3_default(const pse_config_t* rec, char drive,
                                           pxe_theme_desc_t* desc,
                                           char* out_path, unsigned int path_cap) {
    wm_theme_builtin_desc(1, desc);
    if (rec->wallpaper_active && rec->wallpaper_path[0]) {
        desc->desktop_mode = PXE_DESKTOP_MODE_WALLPAPER;
        settings_resolve_legacy_wallpaper(rec, drive, desc->wallpaper_path,
                                          sizeof(desc->wallpaper_path));
        desc->wallpaper_mode = (rec->wallpaper_mode <= WP_MODE_CENTER)
                                   ? rec->wallpaper_mode : WP_MODE_FILL;
    } else if (rec->desktop_color != WM_DESKTOP_COLOR_DEFAULT) {
        desc->desktop_mode = PXE_DESKTOP_MODE_COLOR;
        desc->desktop_color = rec->desktop_color & 0x00FFFFFFu;
        desc->wallpaper_path[0] = '\0';
    }
    make_drive_path2(out_path, path_cap, drive, "\\system\\themes\\",
                     wm_theme_builtin_filename(1));
}

static void settings_write_migration_file(const pxe_theme_desc_t* desc,
                                          char drive, const char* path) {
    if (settings_is_system_readonly() || !drive || !path || !path[0]) return;
    char text[2048];
    int len = wm_theme_serialize_desc(desc, drive, text, (int)sizeof(text));
    if (len <= 0) return;
    if (vfs_write_file(path, (const unsigned char*)text, (unsigned int)len) == VFS_OK) {
        log_printf("[THEME] wrote migration theme %s\n", path);
    } else {
        log_printf("[THEME] failed to write migration theme %s\n", path);
    }
}

/* Read-only media (LiveCD / write-protected system volume): locate a valid
 * PIXEL.pse on any readable system partition so legacy configs can still be
 * migrated in memory without any disk writes. */
static int settings_find_readonly_theme_config(pse_config_t* out, uint16_t* out_ver,
                                               char* out_drive) {
    for (char d = 'C'; d <= 'Z'; d++) {
        vfs_drive_t* drv = vfs_get_drive(d);
        if (!drv || !drv->present || !drv->mounted || !drv->is_supported) continue;
        char p0[48], p1[48];
        make_drive_path2(p0, sizeof(p0), d, "\\system\\PIXEL.pse", NULL);
        make_drive_path2(p1, sizeof(p1), d, "\\system\\PIXEL2.pse", NULL);
        pse_config_t r0, r1;
        uint16_t v0 = 0, v1 = 0;
        bool ok0 = read_slot_path(p0, &r0, &v0);
        bool ok1 = read_slot_path(p1, &r1, &v1);
        if (!ok0 && !ok1) continue;
        int sel = 0;
        if (ok0 && ok1) sel = (r1.sequence > r0.sequence) ? 1 : 0;
        else if (ok1) sel = 1;
        if (out) *out = sel ? r1 : r0;
        if (out_ver) *out_ver = sel ? v1 : v0;
        if (out_drive) *out_drive = d;
        return 1;
    }
    return 0;
}

bool settings_load(void) {
    g_saved_width = screen_w;
    g_saved_height = screen_h;
    g_saved_bpp = screen_bpp;
    if (!settings_storage_available()) {
        /* LiveCD / read-only / installer fallback: apply the theme in memory
         * only; never write .pth or PIXEL.pse on read-only media. */
        if (g_boot_mode == SETTINGS_BOOT_INSTALLER) return false;
        pxe_theme_desc_t desc;
        char path[256];
        path[0] = '\0';
        char drive = settings_get_active_drive();
        if (!drive) drive = 'C';
        /* In Live mode, stay strictly on the Live CD partition — never import
         * stale PIXEL.pse files from unrelated local hard disks.  Only a
         * write-protected local install reads an existing local PIXEL.pse. */
        pse_config_t rec;
        uint16_t srcver = 0;
        char recdrive = 0;
        int found = (g_boot_mode == SETTINGS_BOOT_LOCAL)
                        ? settings_find_readonly_theme_config(&rec, &srcver, &recdrive)
                        : 0;
        if (found) {
            char sysdrv = recdrive ? recdrive : drive;
            if (srcver <= PSE_VERSION_V2) {
                settings_theme_make_migration(&rec, sysdrv, &desc, path, sizeof(path));
                log_printf("[THEME] read-only legacy v%u config: migrated in memory only (no writes)\n",
                           (unsigned)srcver);
            } else {
                pxe_theme_desc_t snap;
                memcpy(&snap, (const void*)&rec.committed_theme, sizeof(snap));
                copy_text(path, sizeof(path), rec.theme_path);
                if (wm_theme_desc_validate(&snap)) {
                    desc = snap;
                } else {
                    settings_theme_make_v3_default(&rec, sysdrv, &desc, path, sizeof(path));
                }
                log_printf("[THEME] read-only v3 config: applied in memory only (no writes)\n");
            }
        } else {
            wm_theme_builtin_desc(1, &desc);
            make_drive_path2(path, sizeof(path), drive, "\\system\\themes\\",
                             wm_theme_builtin_filename(1));
        }
        (void)wm_theme_boot_apply_desc(&desc, path);
        settings_set_committed_theme(&desc, path);
        log_printf("[THEME] read-only/live boot: applied theme in memory only (%s)\n", path);
        return false;
    }

    settings_ensure_builtin_themes();

    pse_config_t records[2];
    bool valid[2];
    uint16_t srcver[2] = { 0, 0 };
    valid[0] = read_slot_ex(0, &records[0], &srcver[0]);
    valid[1] = read_slot_ex(1, &records[1], &srcver[1]);
    int selected = -1;
    if (valid[0] && valid[1]) {
        selected = records[1].sequence > records[0].sequence ? 1 : 0;
    } else if (valid[0]) {
        selected = 0;
    } else if (valid[1]) {
        selected = 1;
    }

    if (selected < 0) {
        if (!g_missing_notice_logged &&
            (file_exists(g_config_path[0]) || file_exists(g_config_path[1]))) {
            log_printf("[SETTINGS] no valid .pse record; using defaults\n");
            g_missing_notice_logged = true;
        }
        /* §5.8: fresh install / missing or corrupt PIXEL.pse -> Neko Basic.pth
         * (Neko Aurora + WAV) and commit it to PIXEL.pse v3. */
        pxe_theme_desc_t def;
        char path[256];
        wm_theme_builtin_desc(1, &def);
        make_drive_path2(path, sizeof(path), g_system_drive, "\\system\\themes\\",
                         wm_theme_builtin_filename(1));
        (void)wm_theme_boot_apply_desc(&def, path);
        settings_set_committed_theme(&def, path);
        if (!settings_is_system_readonly()) {
            (void)settings_save();
        }
        log_printf("[THEME] default theme applied: Neko Basic (%s)\n", path);
        return false;
    }

    g_active_slot = selected;
    g_sequence = records[selected].sequence;
    if ((valid[0] != valid[1]) && selected >= 0) {
        log_printf("[SETTINGS] recovered valid .pse slot %d\n", selected + 1);
    }
    mouse_set_speed(records[selected].mouse_speed);
    g_clock_show_date =
        (records[selected].reserved[0] & PSE_CLOCK_HIDE_DATE) == 0;
    g_clock_show_seconds =
        (records[selected].reserved[0] & PSE_CLOCK_HIDE_SECONDS) == 0;
    g_lang_zh =
        (records[selected].reserved[0] & PSE_FLAG_LANG_EN) == 0;
    g_drag_full_window =
        (records[selected].reserved[0] & PSE_FLAG_DRAG_OUTLINE) == 0;
    g_resize_full_window =
        (records[selected].reserved[0] & PSE_FLAG_RESIZE_OUTLINE) == 0;
    if (records[selected].tz_valid) {
        time_set_timezone_ex(records[selected].tz_offset_min,
                             records[selected].tz_name);
    } else {
        time_set_timezone_ex(480, "Asia/Shanghai");
    }
    if (records[selected].reserved[0] & PSE_VOLUME_VALID) {
        int vol = (int)records[selected].reserved[1];
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;
        audio_set_volume(vol);
        audio_set_muted((records[selected].reserved[0] & PSE_VOLUME_MUTED) != 0);
    }
    apply_resolution(&records[selected]);

    /* Theme resolution & legacy migration (§5.8). */
    {
        pxe_theme_desc_t desc;
        char path[256];
        path[0] = '\0';
        int needs_persist = 0;
        int needs_migration_file = 0;
        if (srcver[selected] <= PSE_VERSION_V2) {
            settings_theme_make_migration(&records[selected], g_system_drive,
                                          &desc, path, sizeof(path));
            needs_migration_file = 1;
            needs_persist = 1;
            log_printf("[THEME] migrating legacy v%u PIXEL.pse (%s)\n",
                       (unsigned)srcver[selected],
                       records[selected].wallpaper_active ? "wallpaper" : "solid #A8A8A8");
        } else {
            pxe_theme_desc_t snap;
            memcpy(&snap, (const void*)&records[selected].committed_theme,
                   sizeof(snap));
            copy_text(path, sizeof(path), records[selected].theme_path);
            if (wm_theme_desc_validate(&snap)) {
                desc = snap;
            } else {
                settings_theme_make_v3_default(&records[selected], g_system_drive,
                                               &desc, path, sizeof(path));
                needs_persist = 1;
                log_printf("[THEME] v3 config without committed snapshot; rebuilt defaults\n");
            }
        }
        if (needs_migration_file) {
            settings_write_migration_file(&desc, g_system_drive, path);
        }
        (void)wm_theme_boot_apply_desc(&desc, path);
        settings_set_committed_theme(&desc, path);
        if (needs_persist && !settings_is_system_readonly()) {
            if (!settings_save()) {
                log_printf("[THEME] warning: could not persist theme state\n");
            }
        }
        g_committed_theme = desc;
        copy_text(g_theme_path, sizeof(g_theme_path), path);
    }
    log_printf("[SETTINGS] loaded slot=%d seq=%u v%u mouse=%d wallpaper=%s "
               "desktop_color=0x%06x tier=%u\n",
               selected + 1, g_sequence, (unsigned)records[selected].version,
               mouse_get_speed(),
               wallpaper_is_active() ? "on" : "fallback",
               g_desktop_color, (unsigned)g_committed_theme.tier);
    return true;
}

void settings_set_mouse_speed(int speed) {
    if (speed >= 1 && speed <= 5) mouse_set_speed(speed);
}

void settings_set_resolution(int width, int height, int bpp) {
    g_saved_width = width;
    g_saved_height = height;
    g_saved_bpp = bpp;
    g_saved_refresh_hz = gfx_accel_get_current_refresh_hz();
}

void settings_set_resolution_ex(int width, int height, int bpp, int refresh_hz) {
    g_saved_width = width;
    g_saved_height = height;
    g_saved_bpp = bpp;
    g_saved_refresh_hz = (refresh_hz >= 24 && refresh_hz <= 255) ? refresh_hz : 60;
}

int settings_get_refresh_hz(void) {
    return g_saved_refresh_hz > 0 ? g_saved_refresh_hz : 60;
}

void settings_set_desktop_color(uint32_t rgb) {
    g_desktop_color = rgb & 0x00FFFFFFu;
}

uint32_t settings_get_desktop_color(void) {
    return g_desktop_color;
}

const pxe_theme_desc_t* settings_get_committed_theme(void) {
    return &g_committed_theme;
}

const char* settings_get_theme_path(void) {
    return g_theme_path;
}

void settings_set_committed_theme(const pxe_theme_desc_t* desc, const char* theme_path) {
    if (desc) {
        g_committed_theme = *desc;
    } else {
        memset(&g_committed_theme, 0, sizeof(g_committed_theme));
    }
    g_theme_path[0] = '\0';
    if (theme_path) {
        copy_text(g_theme_path, sizeof(g_theme_path), theme_path);
    }
}

void settings_set_clock_options(bool show_date, bool show_seconds) {
    g_clock_show_date = show_date;
    g_clock_show_seconds = show_seconds;
}

bool settings_get_clock_show_date(void) {
    return g_clock_show_date;
}

bool settings_get_clock_show_seconds(void) {
    return g_clock_show_seconds;
}

void settings_set_language_zh(bool zh) {
    g_lang_zh = zh;
}

bool settings_is_language_zh(void) {
    return g_lang_zh;
}

void settings_set_drag_full_window(bool enabled) {
    g_drag_full_window = enabled;
}

bool settings_get_drag_full_window(void) {
    return g_drag_full_window;
}

void settings_set_resize_full_window(bool enabled) {
    g_resize_full_window = enabled;
}

bool settings_get_resize_full_window(void) {
    return g_resize_full_window;
}

void settings_restore_default_wallpaper(void) {
    wallpaper_clear();
    g_wallpaper_path[0] = '\0';
    g_desktop_color = WM_DESKTOP_COLOR_DEFAULT;
}

void settings_set_wallpaper(const char* path, wallpaper_mode_t mode) {
    wallpaper_set_mode(mode);
    g_wallpaper_path[0] = '\0';
    if (!path || !path[0]) return;
    if (g_system_drive && path[0] && path[1] == ':' &&
        (path[0] == g_system_drive ||
         (path[0] >= 'a' && path[0] <= 'z' &&
          path[0] - 32 == g_system_drive))) {
        copy_text(g_wallpaper_path, sizeof(g_wallpaper_path), path + 2);
    } else {
        copy_text(g_wallpaper_path, sizeof(g_wallpaper_path), path);
    }
}

void settings_set_wallpaper_mode(wallpaper_mode_t mode) {
    wallpaper_set_mode(mode);
}

void settings_clear_wallpaper(void) {
    wallpaper_clear();
    g_wallpaper_path[0] = '\0';
}

bool settings_save(void) {
    if (!settings_storage_available()) return false;

    int target = g_active_slot < 0 ? 0 : 1 - g_active_slot;
    pse_config_t config;
    memset(&config, 0, sizeof(config));
    config.magic = PSE_MAGIC;
    config.version = PSE_VERSION;
    config.size = sizeof(config);
    config.sequence = ++g_sequence;
    config.width = (uint16_t)g_saved_width;
    config.height = (uint16_t)g_saved_height;
    config.bpp = (uint8_t)g_saved_bpp;
    config.mouse_speed = (uint8_t)mouse_get_speed();
    config.pattern = 0; /* removed legacy 8x8 pattern field */
    config.wallpaper_mode = (uint8_t)wallpaper_get_mode();
    config.wallpaper_active =
        (uint8_t)(wallpaper_is_active() && g_wallpaper_path[0]);
    config.reserved[0] = (uint8_t)(
        (g_clock_show_date ? 0u : PSE_CLOCK_HIDE_DATE) |
        (g_clock_show_seconds ? 0u : PSE_CLOCK_HIDE_SECONDS) |
        PSE_VOLUME_VALID |
        (audio_is_muted() ? PSE_VOLUME_MUTED : 0u) |
        (g_lang_zh ? 0u : PSE_FLAG_LANG_EN) |
        (g_drag_full_window ? 0u : PSE_FLAG_DRAG_OUTLINE) |
        (g_resize_full_window ? 0u : PSE_FLAG_RESIZE_OUTLINE));
    config.reserved[1] = (uint8_t)audio_get_master_volume();
    config.reserved[2] = (uint8_t)((g_saved_refresh_hz >= 24 && g_saved_refresh_hz <= 255)
                                       ? g_saved_refresh_hz : 60);
    {
        int tz = time_get_tz_offset_min();
        if (tz < -12 * 60 || tz > 14 * 60) tz = 480;
        config.tz_offset_min = (int16_t)tz;
        config.tz_valid = 1;
        config.reserved2 = 0;
        config.reserved3[0] = 0;
        config.reserved3[1] = 0;
        copy_text(config.tz_name, sizeof(config.tz_name), time_get_tz_name());
    }
    copy_text(config.wallpaper_path, sizeof(config.wallpaper_path),
              g_wallpaper_path);
    config.desktop_color = g_desktop_color & 0x00FFFFFFu;
    copy_text(config.theme_path, sizeof(config.theme_path), g_theme_path);
    config.committed_theme = g_committed_theme;
    config.checksum = pse_crc32(
        (const uint8_t*)&config, sizeof(config) - sizeof(config.checksum));

    if (vfs_write_file(g_config_path[target], (const unsigned char*)&config,
                       sizeof(config)) != VFS_OK) {
        g_sequence--;
        log_printf("[SETTINGS] failed to write %s; previous slot retained\n",
                   g_config_path[target]);
        return false;
    }
    fat_flush_all();

    pse_config_t verify;
    if (!read_slot(target, &verify) ||
        verify.sequence != config.sequence) {
        g_sequence--;
        log_printf("[SETTINGS] .pse verify failed; previous slot retained\n");
        return false;
    }

    g_active_slot = target;
    log_printf("[SETTINGS] saved slot=%d seq=%u res=%dx%d@%d mouse=%d "
               "desktop_color=0x%06x\n",
               target + 1, g_sequence, g_saved_width, g_saved_height,
               g_saved_bpp, mouse_get_speed(), g_desktop_color);
    return true;
}
