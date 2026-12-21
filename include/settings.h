#ifndef SETTINGS_H
#define SETTINGS_H

#include "wallpaper.h"
#include "wm_theme.h"
#include <stdbool.h>

typedef enum {
    SETTINGS_BOOT_LIVE = 0,
    SETTINGS_BOOT_INSTALLER,
    SETTINGS_BOOT_LOCAL
} settings_boot_mode_t;

void settings_set_boot_mode(settings_boot_mode_t mode);
settings_boot_mode_t settings_get_boot_mode(void);
void settings_init(void);
char settings_get_system_drive(void);
char settings_get_active_drive(void);
bool settings_load(void);
bool settings_save(void);
bool settings_storage_available(void);
/* Phase 4 cross-module helpers */
uint8_t settings_peek_sound_scheme(void);
int settings_is_system_readonly(void);
/* Theme session / built-in theme / migration support (wm-core internal). */
void settings_theme_on_commit(const pxe_theme_desc_t* desc, const char* theme_path);
const char* settings_get_committed_theme_path(void);
bool settings_stage_boot_resolution(int width, int height, int bpp);
void settings_set_mouse_speed(int speed);
void settings_set_resolution(int w, int h, int bpp);
void settings_set_resolution_ex(int w, int h, int bpp, int refresh_hz);
int  settings_get_refresh_hz(void);
/* Solid desktop background colour (0x00RRGGBB); replaces removed 8x8 patterns. */
void settings_set_desktop_color(uint32_t rgb);
uint32_t settings_get_desktop_color(void);
/* PIXEL.pse v3 committed theme snapshot + theme file path (Phase 4 session). */
const pxe_theme_desc_t* settings_get_committed_theme(void);
void settings_set_committed_theme(const pxe_theme_desc_t* desc, const char* theme_path);
const char* settings_get_theme_path(void);
void settings_set_clock_options(bool show_date, bool show_seconds);
bool settings_get_clock_show_date(void);
bool settings_get_clock_show_seconds(void);
void settings_set_language_zh(bool zh);
bool settings_is_language_zh(void);
void settings_set_drag_full_window(bool enabled);
bool settings_get_drag_full_window(void);
void settings_set_resize_full_window(bool enabled);
bool settings_get_resize_full_window(void);
void settings_restore_default_wallpaper(void);
void settings_set_wallpaper(const char* path, wallpaper_mode_t mode);
void settings_set_wallpaper_mode(wallpaper_mode_t mode);
void settings_clear_wallpaper(void);

#endif // SETTINGS_H
