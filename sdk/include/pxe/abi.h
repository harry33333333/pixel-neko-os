#ifndef _PXE_ABI_H
#define _PXE_ABI_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/*
 * Pixel Neko OS Shared Application ABI (Ring 3 & Ring 0 Unified Types)
 */

/* Classic 16-color VGA / Mac Platinum base palette indices */
#define PXE_COL_BLACK        0
#define PXE_COL_DARK_BLUE    1
#define PXE_COL_DARK_GREEN   2
#define PXE_COL_DARK_CYAN    3
#define PXE_COL_DARK_RED     4
#define PXE_COL_DARK_MAGENTA 5
#define PXE_COL_BROWN        6
#define PXE_COL_LIGHT_GRAY   7
#define PXE_COL_DARK_GRAY    8
#define PXE_COL_BLUE         9
#define PXE_COL_GREEN        10
#define PXE_COL_CYAN         11
#define PXE_COL_RED          12
#define PXE_COL_MAGENTA      13
#define PXE_COL_YELLOW       14
#define PXE_COL_WHITE        15
#define PXE_COL_TRANSPARENT  255

/* Virtual keycodes matching drivers/input/keyboard.h */
#define PXE_KEY_BACKSPACE    8
#define PXE_KEY_TAB          9
#define PXE_KEY_ENTER        10
#define PXE_KEY_ESC          27
#define PXE_KEY_UP           0x100
#define PXE_KEY_DOWN         0x101
#define PXE_KEY_LEFT         0x102
#define PXE_KEY_RIGHT        0x103
#define PXE_KEY_HOME         0x104
#define PXE_KEY_END          0x105
#define PXE_KEY_PGUP         0x106
#define PXE_KEY_PGDN         0x107
#define PXE_KEY_DELETE       0x108
#define PXE_KEY_F2           0x109
#define PXE_KEY_F5           0x10A
#define PXE_KEY_F10          0x10B
#define PXE_KEY_F11          0x10C
#define PXE_KEY_F1           0x10D
#define PXE_KEY_F3           0x10E
#define PXE_KEY_F4           0x10F
#define PXE_KEY_F6           0x110
#define PXE_KEY_F7           0x111
#define PXE_KEY_F8           0x112
#define PXE_KEY_F9           0x113
#define PXE_KEY_F12          0x114
#define PXE_KEY_KP0          0x115
#define PXE_KEY_KP1          0x116
#define PXE_KEY_KP2          0x117
#define PXE_KEY_KP3          0x118
#define PXE_KEY_KP4          0x119
#define PXE_KEY_KP5          0x11A
#define PXE_KEY_KP6          0x11B
#define PXE_KEY_KP7          0x11C
#define PXE_KEY_KP8          0x11D
#define PXE_KEY_KP9          0x11E
#define PXE_KEY_UTF8         0x1020

/* UI language IDs (pxe_basic_sysinfo_t.ui_lang) */
#define PXE_LANG_EN          0
#define PXE_LANG_ZH          1

/* Canvas pixel format */
#define PXE_CANVAS_PAL8      1u  /* 1 byte/pixel: 256-color classic palette */
#define PXE_CANVAS_RGB32     2u  /* 4 bytes/pixel: 0x00RRGGBB truecolor */
#define PXE_CANVAS_RGB565    3u  /* 2 bytes/pixel: native 16-bit RGB565 */

/* Window creation flags */
#define PXE_WIN_DEFAULT      0u
#define PXE_WIN_RESIZABLE    (1u << 0)
#define PXE_WIN_NO_CLOSE     (1u << 1)
#define PXE_WIN_CENTERED     (1u << 2)
#define PXE_WIN_TRIPLE_BUF   (1u << 3) /* Allocate 3 SHM buffers for tear-free video */
#define PXE_WIN_NO_MAXIMIZE  (1u << 4) /* Window does not expose the Zoom button */
#define PXE_WIN_ALLOW_FULLSCREEN (1u << 5) /* Window may enter true fullscreen */

/* Window presentation states (pxe_win_set_state) */
#define PXE_WIN_STATE_NORMAL     0
#define PXE_WIN_STATE_MAXIMIZED  1
#define PXE_WIN_STATE_FULLSCREEN 2
#define PXE_WIN_STATE_QUERY      0xFFu
#define PXE_WIN_STATE_CURSOR_HIDE 0x100
#define PXE_WIN_STATE_CURSOR_SHOW 0x101

/* Window event types */
#define PXE_EV_NONE          0u
#define PXE_EV_REDRAW        1u
#define PXE_EV_CLOSE         2u
#define PXE_EV_RESIZE        3u
#define PXE_EV_ACTIVATE      4u
#define PXE_EV_MOUSE_DOWN    5u
#define PXE_EV_MOUSE_UP      6u
#define PXE_EV_MOUSE_MOVE    7u
#define PXE_EV_KEY_DOWN      8u
#define PXE_EV_MENU          9u
#define PXE_EV_MOUSE_WHEEL   10u
#define PXE_EV_STATE_CHANGE  11u
#define PXE_EV_KEY_UP        12u
#define PXE_EV_FOCUS_GAINED  13u
#define PXE_EV_FOCUS_LOST    14u

/* Mouse button masks */
#define PXE_BTN_LEFT         (1u << 0)
#define PXE_BTN_RIGHT        (1u << 1)
#define PXE_BTN_MIDDLE       (1u << 2)

/* Keyboard modifier masks (ev.modifiers) */
#define PXE_MOD_CTRL         (1u << 0)
#define PXE_MOD_SHIFT        (1u << 1)
#define PXE_MOD_ALT          (1u << 2)

typedef struct {
    uint32_t type;       /* PXE_EV_* */
    int32_t  win_id;     /* Target window handle */
    int32_t  x;          /* Client-relative X */
    int32_t  y;          /* Client-relative Y */
    int32_t  w;          /* New client width (for PXE_EV_RESIZE) */
    int32_t  h;          /* New client height (for PXE_EV_RESIZE) */
    uint32_t buttons;    /* PXE_BTN_* mask */
    int32_t  key;        /* Keycode for PXE_EV_KEY_DOWN */
    uint32_t modifiers;  /* PXE_MOD_* mask */
    int32_t  arg0;       /* Menu index; wheel delta for PXE_EV_MOUSE_WHEEL */
    int32_t  arg1;       /* Menu item index for PXE_EV_MENU */
    char     text[256];  /* Optional payload (e.g. argv[1] on PXE_EV_ACTIVATE) */
} pxe_event_t;

/* Extended window state change payload: PXE_EV_STATE_CHANGE uses arg0 = state,
 * w/h = new client dimensions, followed by PXE_EV_RESIZE and PXE_EV_REDRAW. */

typedef struct {
    int32_t  x;          /* Screen X (-1 = auto cascade / center) */
    int32_t  y;          /* Screen Y (-1 = auto cascade / center) */
    int32_t  w;          /* Client width in pixels */
    int32_t  h;          /* Client height in pixels */
    int32_t  min_w;      /* Minimum client width */
    int32_t  min_h;      /* Minimum client height */
    uint32_t format;     /* PXE_CANVAS_PAL8 or PXE_CANVAS_RGB32 */
    uint32_t flags;      /* PXE_WIN_* */
    char     title[48];  /* Initial window title */
} pxe_win_desc_t;

typedef struct {
    void*    pixels;     /* Direct pointer to pixel buffer (shared in Ring 3, direct in Ring 0) */
    int32_t  width;      /* Current client width */
    int32_t  height;     /* Current client height */
    int32_t  stride;     /* Row stride in pixels (for PAL8 = bytes, for RGB32 = pixels, pitch = stride*4) */
    int32_t  pitch;      /* Row pitch in bytes */
    uint32_t format;     /* PXE_CANVAS_PAL8 or PXE_CANVAS_RGB32 */
} pxe_win_surface_t;

#define PXE_MAX_MENUS       4
#define PXE_MAX_MENU_ITEMS  10

typedef struct {
    char     label[24];
    uint8_t  enabled;    /* 1 = clickable, 0 = grayed out */
    uint8_t  reserved[7];
} pxe_menu_item_t;

typedef struct {
    char            title[16];
    int32_t         item_count;
    pxe_menu_item_t items[PXE_MAX_MENU_ITEMS];
} pxe_menu_t;

typedef struct {
    int32_t    menu_count;
    pxe_menu_t menus[PXE_MAX_MENUS];
} pxe_menu_bar_t;

/* Real-time clock structure */
typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    uint8_t  reserved;
} pxe_rtc_time_t;

/* Basic non-privileged system summary */
/* CPU feature flags reported in pxe_basic_sysinfo_t.cpu_flags */
#define PXE_CPU_SSE          (1u << 0)
#define PXE_CPU_SSE2         (1u << 1)
#define PXE_CPU_SSE3         (1u << 2)
#define PXE_CPU_SSSE3        (1u << 3)
#define PXE_CPU_SSE41        (1u << 4)
#define PXE_CPU_SSE42        (1u << 5)
#define PXE_CPU_AVX          (1u << 6)
#define PXE_CPU_AVX2         (1u << 7)
#define PXE_CPU_NX           (1u << 8)
#define PXE_CPU_PSE          (1u << 9)
#define PXE_CPU_PAE          (1u << 10)
#define PXE_CPU_APIC         (1u << 11)
#define PXE_CPU_X2APIC       (1u << 12)
#define PXE_CPU_TSC          (1u << 13)
#define PXE_CPU_RDRAND       (1u << 14)

typedef struct {
    char     os_name[32];
    char     os_build[24];
    char     os_codename[24];
    char     cpu_model[64];
    uint32_t cpu_freq_mhz;
    uint32_t total_ram_mb;
    uint32_t usable_ram_mb;
    uint32_t free_ram_mb;
    int32_t  screen_w;
    int32_t  screen_h;
    int32_t  screen_bpp;
    int32_t  boot_mode;       /* 0=Live, 1=Installer, 2=Local */
    char     system_drive;    /* 'C'..'Z' or 0 */
    uint8_t  desktop_pattern; /* legacy 8x8 pattern removed; always 0 */
    uint8_t  mouse_speed;     /* 1..5 */
    uint8_t  volume;          /* 0..100 */
    char     gfx_backend[48];
    char     audio_backend[48];
    /* Extended Phase 3 fields (appended for ABI backward compatibility) */
    char     cdrom_drive;       /* 'C'..'Z' or 0 */
    uint8_t  wallpaper_active;  /* 1 if custom wallpaper active */
    uint8_t  wallpaper_mode;    /* 0=Fill, 1=Fit, 2=Stretch, 3=Tile, 4=Center */
    uint8_t  settings_writable; /* 1 if persistent .pse write supported */
    uint8_t  has_audio_hw;      /* 1 if real audio device active */
    uint8_t  audio_muted;       /* 1 if audio muted */
    uint8_t  gfx_is_2d_hw;      /* 1 if hardware 2D accel active */
    uint8_t  gfx_has_hw_cursor; /* 1 if hardware cursor supported */
    uint16_t mode_support_mask; /* bit (res_idx*4 + bpp_idx): 640/800/1024/1280 x 32/24/16/8 */
    uint16_t _ext_pad;
    uint32_t cpu_flags;         /* PXE_CPU_* bitmask */
    uint64_t vram_bytes;
    char     cpu_vendor[16];
    char     gfx_status[48];
    char     gfx_fallback[48];
    char     audio_probe[48];
    uint8_t  clock_show_date;    /* 1 = show date */
    uint8_t  clock_show_seconds; /* 1 = show seconds */
    uint8_t  ui_lang;            /* PXE_LANG_ZH (1) or PXE_LANG_EN (0) */
    uint8_t  logical_cpus;       /* online logical CPU count (1..128) */
    /* Theme & desktop background fields (appended for ABI backward compatibility) */
    uint32_t desktop_color;      /* solid desktop colour 0x00RRGGBB */
    uint8_t  ui_theme_pref;      /* preferred theme tier (0 classic, 1 basic, 2 crystal) */
    uint8_t  ui_theme_active;    /* effective theme tier currently driving the WM */
    uint8_t  theme_pad[2];       /* theme_pad[0] bits: PXE_THEME_PAD_* (drag/resize previews) */
} pxe_basic_sysinfo_t;

#define PXE_THEME_PAD_DRAG_FULL_WIN 0x01u
#define PXE_THEME_PAD_RESIZE_FULL_WIN 0x02u

/* Display mode & capability query ABI */
#define PXE_DISP_BPP_8              (1u << 0)
#define PXE_DISP_BPP_16             (1u << 1)
#define PXE_DISP_BPP_24             (1u << 2)
#define PXE_DISP_BPP_32             (1u << 3)
#define PXE_DISP_BPP_ALL            (PXE_DISP_BPP_8 | PXE_DISP_BPP_16 | PXE_DISP_BPP_24 | PXE_DISP_BPP_32)

#define PXE_DISP_MAX_MODES          128u
#define PXE_DISP_FLAG_DRIVER_ACTIVE (1u << 0)
#define PXE_DISP_FLAG_HW_2D         (1u << 1)
#define PXE_DISP_FLAG_UNLIMITED_RES (1u << 2)

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t  bpp_mask;
    uint8_t  preferred;
    uint16_t refresh_hz; /* 0 = default 60 Hz for legacy compatibility */
} pxe_display_mode_t;

typedef struct {
    uint32_t           struct_size;
    uint32_t           flags;
    int32_t            current_w;
    int32_t            current_h;
    int32_t            current_bpp;
    int32_t            min_w;
    int32_t            min_h;
    int32_t            max_w;
    int32_t            max_h;
    uint32_t           bpp_mask;
    uint64_t           vram_bytes;
    int32_t            mode_count;
    int32_t            current_refresh_hz;
    char               driver_name[48];
    char               driver_status[48];
    pxe_display_mode_t modes[PXE_DISP_MAX_MODES];
} pxe_display_caps_t;

/* System settings control commands (requires PXE_FLAG_SYS_SETTINGS in Ring 3) */
#define PXE_CFG_SET_RESOLUTION     1
#define PXE_CFG_SET_PATTERN        2
#define PXE_CFG_SET_WALLPAPER      3
#define PXE_CFG_CLEAR_WALLPAPER    4
#define PXE_CFG_SET_MOUSE_SPEED    5
#define PXE_CFG_SAVE_SETTINGS      6
#define PXE_CFG_APPLY_RESOLUTION   7
#define PXE_CFG_SET_WALLPAPER_MODE 8
#define PXE_CFG_SET_CLOCK_OPTIONS  9
#define PXE_CFG_RESTORE_DEFAULT    10
#define PXE_CFG_SYSTEM_REBOOT      11
#define PXE_CFG_SET_LANG           12
#define PXE_CFG_SYSTEM_SHUTDOWN    13
#define PXE_CFG_KILL_PID           14
#define PXE_CFG_BEEP_TONE          15
#define PXE_CFG_DESKTOP_SHELL      16
#define PXE_CFG_SET_IME_POS        17
#define PXE_CFG_NOTIFY_DESKTOP     18
#define PXE_CFG_IME_STATUS         19
#define PXE_CFG_SET_DESKTOP_COLOR  20
#define PXE_CFG_SET_DRAG_FULL_WIN  21
#define PXE_CFG_SET_RESIZE_FULL_WIN 22

/* Theme descriptor ABI (Neko Crystal plan §5.4) */
#define PXE_THEME_DESC_VERSION     1u
#define PXE_THEME_TIER_CLASSIC     0u
#define PXE_THEME_TIER_NEKO_BASIC  1u
#define PXE_THEME_TIER_NEKO_CRYSTAL 2u
#define PXE_THEME_DESKTOP_COLOR    0u
#define PXE_THEME_DESKTOP_WALLPAPER 1u
#define PXE_THEME_SOUND_WAV        0u
#define PXE_THEME_SOUND_BEEPER     1u
#define PXE_THEME_SOUND_SILENT     2u

/* Phase 4 locked cross-module constants (Neko Crystal plan 5.4-5.6) */
#define PXE_SOUND_WAV              0u
#define PXE_SOUND_BEEPER           1u
#define PXE_SOUND_SILENT           2u
#define PXE_FONT_AA_BITMAP         0u
#define PXE_FONT_AA_GRAYSCALE      1u
#define PXE_FONT_AA_CLEARTYPE_RGB  2u
#define PXE_FONT_AA_CLEARTYPE_BGR  3u
#define PXE_DESKTOP_MODE_COLOR     0u
#define PXE_DESKTOP_MODE_WALLPAPER 1u

/* SYS_THEME_CTL operations (Neko Crystal plan 5.5) */
#define PXE_THEME_PREVIEW_BEGIN    0u
#define PXE_THEME_PREVIEW_SET      1u
#define PXE_THEME_COMMIT           2u
#define PXE_THEME_REVERT           3u
#define PXE_THEME_APPLY            4u
#define PXE_THEME_GET_CURRENT      5u

/* SYS_THEME_CTL return codes */
#define PXE_THEME_RC_OK                  0
#define PXE_THEME_RC_CRYSTAL_UNAVAILABLE 1
#define PXE_THEME_RC_READONLY_FALLBACK   2
#define PXE_THEME_RC_ERR_BUSY           (-1)
#define PXE_THEME_RC_ERR_INVALID        (-2)
#define PXE_THEME_RC_ERR_NO_SESSION     (-3)
#define PXE_THEME_RC_ERR_SHUTDOWN       (-4)

typedef struct {
    uint16_t size;                   /* sizeof(pxe_theme_desc_t) */
    uint16_t version;                /* PXE_THEME_DESC_VERSION */
    uint8_t  tier;                   /* 0 classic, 1 basic, 2 crystal */
    uint8_t  font_aa;
    uint8_t  glass_opacity;          /* 0..100 */
    uint8_t  desktop_mode;           /* 0 color, 1 wallpaper */
    uint32_t glass_color;            /* 0x00RRGGBB */
    uint32_t desktop_color;          /* 0x00RRGGBB */
    uint8_t  wallpaper_mode;         /* 0 Fill .. 4 Center */
    uint8_t  sound_scheme;           /* 0 wav, 1 beeper, 2 silent */
    uint8_t  sound_volume;           /* 0..100 */
    uint8_t  reserved0;
    char     wallpaper_path[256];
    char     startup_wav[256];
    char     shutdown_wav[256];
    /* 160 bytes hold up to 48 UTF-8 Chinese characters (<=144B) + NUL, and
     * 8-byte alignment keeps the name at offset 792 (sizeof 952). */
#ifdef __cplusplus
    alignas(8) char theme_name[160];
#else
    _Alignas(8) char theme_name[160];
#endif
} pxe_theme_desc_t;

/* Filesystem directory & drive structures */
typedef struct {
    char     name[128];
    uint8_t  is_dir;
    uint8_t  reserved[7];
    uint64_t size;
} pxe_dirent_t;

typedef struct {
    char     letter;
    uint8_t  present;
    uint8_t  mounted;
    uint8_t  drv_type;       /* 0=Floppy, 1=HDD, 2=CDROM, 3=USB */
    uint8_t  is_readonly;
    uint8_t  is_supported;
    uint8_t  is_free_known;
    uint8_t  reserved;
    uint64_t total_kb;
    uint64_t free_kb;
    char     fs_name[16];
    char     label[32];
} pxe_drive_info_t;

/* Audio subsystem commands & status */
#define PXE_AUD_PLAY_FILE        1
#define PXE_AUD_PAUSE            2
#define PXE_AUD_RESUME           3
#define PXE_AUD_STOP             4
#define PXE_AUD_SEEK             5
#define PXE_AUD_SET_VOLUME       6
#define PXE_AUD_TOGGLE_MUTE      7
#define PXE_AUD_GET_STATUS       8
#define PXE_AUD_FEED_PCM         9
#define PXE_AUD_STREAM_OPEN      10
#define PXE_AUD_STREAM_FLUSH     11
#define PXE_AUD_GET_TIMING       12
#define PXE_AUD_CH_OPEN          13
#define PXE_AUD_CH_WRITE         14
#define PXE_AUD_CH_CLOSE         15
#define PXE_AUD_CH_SET_VOLUME    16
#define PXE_AUD_CH_GET_TIMING    17

typedef struct {
    int32_t  has_hardware;
    int32_t  state;          /* 0=Stopped, 1=Playing, 2=Paused */
    int32_t  volume;         /* 0..100 */
    int32_t  muted;
    int32_t  sample_rate;
    int32_t  channels;
    int32_t  bit_depth;
    int32_t  bitrate_kbps;
    int32_t  position_sec;
    int32_t  duration_sec;
    uint8_t  spectrum[10];   /* 0..15 */
    uint8_t  vu_left;        /* 0..255 */
    uint8_t  vu_right;       /* 0..255 */
    char     hw_name[48];
    char     title[128];
} pxe_audio_status_t;

typedef struct {
    const void*  samples;
    uint32_t     sample_count;
    int32_t      src_rate;
    int32_t      src_channels;
    int32_t      src_bits;
    int32_t      src_float;
} pxe_pcm_chunk_t;

typedef struct {
    int32_t      sample_rate;    /* Requested rate (e.g. 44100 or 48000) */
    int32_t      channels;       /* 1 (Mono) or 2 (Stereo) */
    int32_t      bit_depth;      /* 8, 16, 24, or 32 */
    int32_t      low_latency;    /* 1 = enable low-latency streaming */
} pxe_audio_stream_cfg_t;

typedef struct {
    uint64_t     played_frames;   /* Exact stereo frames played by DAC since open/flush */
    uint64_t     played_us;       /* Microsecond Audio Master Clock (DAC position) */
    uint64_t     monotonic_ns;    /* Kernel monotonic_ns sampled simultaneously */
    uint32_t     sample_rate;     /* Active hardware DAC sample rate (44100 or 48000) */
    uint32_t     queued_bytes;    /* Bytes currently buffered in kernel PCM ring */
    uint32_t     queued_us;       /* Microseconds currently buffered in kernel PCM ring */
    uint32_t     dma_latency_us;  /* Microseconds currently queued in hardware DMA ring */
    uint32_t     queue_capacity;  /* Total kernel PCM ring capacity in bytes */
    uint32_t     underrun_count;  /* Number of DMA half underruns since open/flush */
    uint32_t     state;           /* 0=Stopped, 1=Playing, 2=Paused */
    uint32_t     reserved;
} pxe_audio_timing_t;

#endif /* _PXE_ABI_H */
