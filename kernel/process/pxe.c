#include "pxe.h"
#include "neko_time.h"
#include "apic.h"
#include "audio.h"
#include "blkdev.h"
#include "boot_framebuffer.h"
#include "cpu.h"
#include "desktop.h"
#include "percpu.h"
#include "smp.h"
#include "format.h"
#include "gfx_accel.h"
#include "heap.h"
#include "ime.h"
#include "log.h"
#include "mm.h"
#include "mouse.h"
#include "neko_abi.h"
#include "net.h"
#include "part.h"
#include "pci.h"
#include "pdv.h"
#include "pmm.h"
#include "port.h"
#include "power.h"
#include "scheduler.h"
#include "settings.h"
#include "spinlock.h"
#include "speaker.h"
#include "string.h"
#include "timer.h"
#include "ui_compat.h"
#include "usb_core.h"
#include "version.h"
#include "vfs.h"
#include "vmm.h"
#include "wallpaper.h"
#include "wm_theme.h"
#include "wm.h"
#include "font.h"

extern int screen_w;
extern int screen_h;
extern int screen_bpp;
extern int total_ram_mb;
extern int usable_ram_mb;
extern volatile int g_shutting_down;
#include "image_dec.h"
#include "wallpaper.h"
#include "cpu.h"
#include "desktop.h"
#include "display_modes.h"
#include "wm.h"
#include "fat.h"
#include "gfx_accel.h"
#include "audio.h"

char g_clipboard[NEKO_CLIPBOARD_MAX] = {0};

/* Ring 0 PXE high-half slot arena: [0xFFFFFFFFC0000000 .. 0xFFFFFFFFE0000000) */
#define PXE_R0_ARENA_BASE  0xFFFFFFFFC0000000ULL
#define PXE_R0_SLOT_STRIDE 0x0000000001000000ULL /* 16 MB per Ring 0 PXE process */
#define PXE_R0_MAX_SLOTS   32

/* Ring 3 PIE default base & user stack */
#define PXE_R3_PIE_BASE    0x0000000000400000ULL
#define PXE_R3_STACK_TOP   0x00007ffffff00000ULL
#define PXE_MAX_FILE_BYTES     (256U * 1024U * 1024U)
#define PXE_STREAM_CHUNK_PAGES 16U
#define PXE_STREAM_CHUNK_BYTES (PXE_STREAM_CHUNK_PAGES * PAGE_SIZE)
#define PXE_R0_ALLOC_MAGIC 0x50584552304D454DULL

/* ELF64 structures for ET_DYN / ET_EXEC loading */
#define PXE_ELF_MAG0       0x7FU
#define PXE_ELF_MAG1       'E'
#define PXE_ELF_MAG2       'L'
#define PXE_ELF_MAG3       'F'
#define PXE_ELFCLASS64     2U
#define PXE_ELFDATA2LSB    1U
#define PXE_ET_EXEC        2U
#define PXE_ET_DYN         3U
#define PXE_EM_X86_64      62U
#define PXE_PT_LOAD        1U
#define PXE_PF_X           0x1U
#define PXE_PF_W           0x2U
#define PXE_PF_R           0x4U
#define PXE_SHT_RELA       4U

#define PXE_R_X86_64_NONE      0U
#define PXE_R_X86_64_64        1U
#define PXE_R_X86_64_GLOB_DAT  6U
#define PXE_R_X86_64_JUMP_SLOT 7U
#define PXE_R_X86_64_RELATIVE  8U

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} __attribute__((packed)) pxe_elf64_ehdr_t;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} __attribute__((packed)) pxe_elf64_phdr_t;

typedef struct {
    uint32_t sh_name;
    uint32_t sh_type;
    uint64_t sh_flags;
    uint64_t sh_addr;
    uint64_t sh_offset;
    uint64_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_addralign;
    uint64_t sh_entsize;
} __attribute__((packed)) pxe_elf64_shdr_t;

typedef struct {
    uint32_t st_name;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
} __attribute__((packed)) pxe_elf64_sym_t;

typedef struct {
    uint64_t r_offset;
    uint64_t r_info;
    int64_t  r_addend;
} __attribute__((packed)) pxe_elf64_rela_t;

static uint32_t g_pxe_crc_table[256];
static bool g_pxe_crc_ready = false;
static bool g_r0_slots[PXE_R0_MAX_SLOTS];

static const pxe_ring0_api_t g_pxe_ring0_api;

static inline uint64_t pxe_irq_save(void) {
    uint64_t rflags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    return rflags;
}

static inline void pxe_irq_restore(uint64_t rflags) {
    if (rflags & (1ULL << 9)) {
        __asm__ volatile ("sti" ::: "memory");
    }
}

static char pxe_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int pxe_strcasecmp(const char* a, const char* b) {
    if (!a || !b) return a == b ? 0 : -1;
    while (*a && *b) {
        char ca = pxe_ascii_lower(*a++);
        char cb = pxe_ascii_lower(*b++);
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
    }
    return (int)(unsigned char)pxe_ascii_lower(*a) -
           (int)(unsigned char)pxe_ascii_lower(*b);
}

static void pxe_init_crc32(void) {
    if (g_pxe_crc_ready) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++) {
            c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
        }
        g_pxe_crc_table[i] = c;
    }
    g_pxe_crc_ready = true;
}

static bool pxe_stream_read_exact(vfs_stream_t* st, uint64_t offset, void* dst, size_t len) {
    if (!st || (!dst && len > 0)) return false;
    if (len == 0) return true;
    if (vfs_stream_seek(st, offset) != 0) return false;
    uint8_t* out = (uint8_t*)dst;
    size_t done = 0;
    while (done < len) {
        size_t rem = len - done;
        unsigned int step = (rem > 0x40000000U) ? 0x40000000U : (unsigned int)rem;
        int rd = vfs_stream_read(st, out + done, step);
        if (rd <= 0) return false;
        done += (size_t)rd;
    }
    return true;
}

static bool pxe_compute_stream_crc32(vfs_stream_t* st, size_t file_sz,
                                     uint8_t* chunk_buf, size_t chunk_cap,
                                     uint32_t* out_crc) {
    if (!st || !chunk_buf || chunk_cap == 0 || !out_crc) return false;
    if (vfs_stream_seek(st, 0) != 0) return false;
    pxe_init_crc32();
    uint32_t crc = 0xFFFFFFFFU;
    size_t pos = 0;
    while (pos < file_sz) {
        size_t rem = file_sz - pos;
        size_t want = (rem < chunk_cap) ? rem : chunk_cap;
        int rd = vfs_stream_read(st, chunk_buf, (unsigned int)want);
        if (rd <= 0) return false;
        size_t got = (size_t)rd;
        if (pos < 0x34U && pos + got > 0x30U) {
            for (size_t i = 0; i < got; i++) {
                size_t abs_off = pos + i;
                uint8_t byte = (abs_off >= 0x30U && abs_off < 0x34U) ? 0U : chunk_buf[i];
                crc = g_pxe_crc_table[(crc ^ byte) & 0xFFU] ^ (crc >> 8);
            }
        } else {
            for (size_t i = 0; i < got; i++) {
                crc = g_pxe_crc_table[(crc ^ chunk_buf[i]) & 0xFFU] ^ (crc >> 8);
            }
        }
        pos += got;
    }
    *out_crc = crc ^ 0xFFFFFFFFU;
    return true;
}

void pxe_subsystem_init(void) {
    pxe_init_crc32();
    memset(g_r0_slots, 0, sizeof(g_r0_slots));
    log_printf("[PXE ] Dual-Ring (*.pxe) executable subsystem ready.\n");
}

bool pxe_is_trusted_apps_path(const char* path) {
    if (!path || strlen(path) < 8) return false;
    if (path[1] != ':') return false;

    char letter = path[0];
    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 32);

    char sys_drv = settings_get_system_drive();
    char cd_drv  = vfs_get_boot_cdrom_letter();
    if (letter != sys_drv && letter != cd_drv) {
        vfs_drive_t* drv = vfs_get_drive(letter);
        if (!drv || !drv->present || !drv->mounted ||
            (drv->drv_type != VFS_DRV_CDROM && drv->drv_type != VFS_DRV_USB)) {
            return false;
        }
    }

    /* Require exact "<DRV>:\APPS\<file>.pxe" without ".." traversal */
    const char* p = path + 2;
    if (p[0] != '\\' && p[0] != '/') return false;
    if (pxe_ascii_lower(p[1]) != 'a' ||
        pxe_ascii_lower(p[2]) != 'p' ||
        pxe_ascii_lower(p[3]) != 'p' ||
        pxe_ascii_lower(p[4]) != 's' ||
        (p[5] != '\\' && p[5] != '/')) {
        return false;
    }
    for (size_t i = 6; p[i]; i++) {
        if (p[i] == '.' && p[i + 1] == '.') return false;
    }
    return true;
}

/* =========================================================================
 * Shared Kernel Runtime Backend (Ring 3 Syscalls + Ring 0 Direct Dispatch)
 * ========================================================================= */

static spinlock_t g_cmos_rtc_lock = SPINLOCK_INIT;

static unsigned char pxe_cmos_read(unsigned char reg) {
    outb(0x70, reg);
    return inb(0x71);
}

static void pxe_cmos_write(unsigned char reg, unsigned char value) {
    outb(0x70, reg);
    outb(0x71, value);
}

static uint8_t pxe_bcd_to_bin(uint8_t b) {
    return (uint8_t)(((b >> 4) * 10U) + (b & 0x0FU));
}

int pxe_kern_get_rtc_raw(pxe_rtc_time_t* out) {
    if (!out) return -1;
    uint64_t irq_flags = spin_lock_irqsave(&g_cmos_rtc_lock);

    uint8_t sec = 0, min = 0, hr = 0, day = 0, mon = 0, yr = 0, regb = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        int timeout = 10000;
        while ((pxe_cmos_read(0x0A) & 0x80U) && --timeout > 0) {}

        uint8_t s1 = pxe_cmos_read(0x00);
        uint8_t m1 = pxe_cmos_read(0x02);
        uint8_t h1 = pxe_cmos_read(0x04);
        uint8_t d1 = pxe_cmos_read(0x07);
        uint8_t mo1 = pxe_cmos_read(0x08);
        uint8_t y1 = pxe_cmos_read(0x09);
        regb = pxe_cmos_read(0x0B);

        uint8_t s2 = pxe_cmos_read(0x00);
        uint8_t m2 = pxe_cmos_read(0x02);
        uint8_t h2 = pxe_cmos_read(0x04);
        sec = s1; min = m1; hr = h1; day = d1; mon = mo1; yr = y1;
        if (s1 == s2 && m1 == m2 && h1 == h2) {
            break;
        }
    }
    spin_unlock_irqrestore(&g_cmos_rtc_lock, irq_flags);

    if (!(regb & 0x04U)) {
        sec = pxe_bcd_to_bin(sec);
        min = pxe_bcd_to_bin(min);
        hr  = pxe_bcd_to_bin((uint8_t)(hr & 0x7FU));
        day = pxe_bcd_to_bin(day);
        mon = pxe_bcd_to_bin(mon);
        yr  = pxe_bcd_to_bin(yr);
    }

    memset(out, 0, sizeof(*out));
    out->year   = (uint16_t)(2000U + yr);
    out->month  = mon;
    out->day    = day;
    out->hour   = hr;
    out->minute = min;
    out->second = sec;
    return 0;
}

static unsigned char pxe_bin_to_bcd(uint8_t value) {
    return (unsigned char)(((value / 10u) << 4) | (value % 10u));
}

/* Write the CMOS RTC (century fixed to 20xx).  The RTC stores local wall time;
 * callers pass the displayed local fields.  Returns 0 on success. */
static int pxe_kern_set_rtc_raw(const pxe_rtc_time_t* t) {
    if (!t || t->year < 2000 || t->year > 2099 || t->month < 1 || t->month > 12 ||
        t->day < 1 || t->day > 31 || t->hour > 23 || t->minute > 59 ||
        t->second > 59) {
        return -1;
    }
    uint64_t irq_flags = spin_lock_irqsave(&g_cmos_rtc_lock);
    int timeout = 100000;
    while ((pxe_cmos_read(0x0A) & 0x80U) && --timeout > 0) {}
    uint8_t regb = pxe_cmos_read(0x0B);
    int binary = (regb & 0x04U) != 0;
    pxe_cmos_write(0x0B, (uint8_t)(regb | 0x80U)); /* SET: stop RTC updates */
    /* Force 24-hour mode so the hour byte below is unambiguous. */
    regb |= 0x02U;
    uint8_t sec = binary ? t->second : pxe_bin_to_bcd(t->second);
    uint8_t min = binary ? t->minute : pxe_bin_to_bcd(t->minute);
    uint8_t hour = binary ? t->hour : pxe_bin_to_bcd(t->hour);
    uint8_t day = binary ? t->day : pxe_bin_to_bcd(t->day);
    uint8_t mon = binary ? t->month : pxe_bin_to_bcd(t->month);
    uint8_t yr = (uint8_t)(t->year - 2000);
    if (!binary) yr = pxe_bin_to_bcd(yr);
    pxe_cmos_write(0x00, sec);
    pxe_cmos_write(0x02, min);
    pxe_cmos_write(0x04, hour);
    pxe_cmos_write(0x07, day);
    pxe_cmos_write(0x08, mon);
    pxe_cmos_write(0x09, yr);
    pxe_cmos_write(0x0B, (uint8_t)((regb | 0x02U) & ~0x80U));
    spin_unlock_irqrestore(&g_cmos_rtc_lock, irq_flags);
    return 0;
}

/* Keep the BIOS RTC aligned with the local wall clock after a timezone change
 * or an SNTP correction: the RTC is the local-time source for the next boot. */
void pxe_kern_sync_rtc_from_local(void) {
    pxe_rtc_time_t now;
    memset(&now, 0, sizeof(now));
    time_get_local_fields(&now.year, &now.month, &now.day,
                          &now.hour, &now.minute, &now.second);
    (void)pxe_kern_set_rtc_raw(&now);
}

/* Phase A4: exposed RTC view is the SNTP-corrected wall clock converted to the
 * configured local timezone (default Asia/Shanghai, UTC+8). */
int pxe_kern_get_rtc(pxe_rtc_time_t* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    time_get_local_fields(&out->year, &out->month, &out->day,
                          &out->hour, &out->minute, &out->second);
    return 0;
}

int pxe_kern_get_basic_sysinfo(pxe_basic_sysinfo_t* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    strncpy(out->os_name, OS_NAME, sizeof(out->os_name) - 1);
    strncpy(out->os_build, KERNEL_BUILD, sizeof(out->os_build) - 1);
    strncpy(out->os_codename, OS_CODENAME, sizeof(out->os_codename) - 1);
    strncpy(out->cpu_model, cpu_model_string, sizeof(out->cpu_model) - 1);
    strncpy(out->cpu_vendor, g_cpu_info.vendor, sizeof(out->cpu_vendor) - 1);
    out->cpu_freq_mhz    = g_cpu_info.mhz;
    out->total_ram_mb    = (uint32_t)total_ram_mb;
    out->usable_ram_mb   = (uint32_t)usable_ram_mb;
    out->free_ram_mb     = (uint32_t)((pmm_get_free_page_count() * PAGE_SIZE) / (1024ULL * 1024ULL));
    out->screen_w        = screen_w;
    out->screen_h        = screen_h;
    out->screen_bpp      = screen_bpp;
    if (ui_install_mode_requested()) {
        out->boot_mode = 1;
    } else if (settings_get_boot_mode() == SETTINGS_BOOT_LOCAL &&
               settings_get_system_drive() != 0) {
        out->boot_mode = 2;
    } else {
        out->boot_mode = 0;
    }
    out->system_drive      = settings_get_active_drive();
    out->cdrom_drive       = vfs_get_boot_cdrom_letter();
    out->desktop_pattern   = 0; /* legacy 8x8 pattern removed (ABI stub) */
    out->mouse_speed       = (uint8_t)mouse_get_speed();
    out->volume            = (uint8_t)audio_get_volume();
    out->wallpaper_active  = (uint8_t)(wallpaper_is_active() ? 1 : 0);
    out->wallpaper_mode    = (uint8_t)wallpaper_get_mode();
    out->settings_writable = (uint8_t)(settings_storage_available() ? 1 : 0);
    out->has_audio_hw      = (uint8_t)(audio_has_hardware() ? 1 : 0);
    out->audio_muted       = (uint8_t)(audio_is_muted() ? 1 : 0);
    out->gfx_is_2d_hw      = (uint8_t)(gfx_accel_is_hardware_2d_active() ? 1 : 0);
    out->gfx_has_hw_cursor = (uint8_t)(gfx_accel_has_hardware_cursor() ? 1 : 0);
    out->vram_bytes        = (uint64_t)gfx_accel_get_vram_size();
    out->clock_show_date    = (uint8_t)(settings_get_clock_show_date() ? 1 : 0);
    out->clock_show_seconds = (uint8_t)(settings_get_clock_show_seconds() ? 1 : 0);
    out->ui_lang            = (uint8_t)(settings_is_language_zh() ? PXE_LANG_ZH : PXE_LANG_EN);
    out->desktop_color      = g_desktop_color & 0x00FFFFFFu;
    out->ui_theme_pref      = (uint8_t)wm_theme_get_pref_tier();
    out->ui_theme_active    = (uint8_t)wm_theme_get_active_tier();
    out->theme_pad[0]       = (uint8_t)(settings_get_drag_full_window()
                                        ? PXE_THEME_PAD_DRAG_FULL_WIN : 0u) |
                              (uint8_t)(settings_get_resize_full_window()
                                        ? PXE_THEME_PAD_RESIZE_FULL_WIN : 0u);
    out->theme_pad[1]       = 0;
    {
        uint32_t online_cpus = smp_get_online_cpus();
        if (online_cpus < 1u) online_cpus = 1u;
        if (online_cpus > 255u) online_cpus = 255u;
        out->logical_cpus = (uint8_t)online_cpus;
    }

    static const int k_res_w[4] = { 640, 800, 1024, 1280 };
    static const int k_res_h[4] = { 480, 600,  768, 1024 };
    static const int k_bpps[4]  = { 32, 24, 16, 8 };
    uint16_t mask = 0;
    for (int r = 0; r < 4; r++) {
        for (int b = 0; b < 4; b++) {
            if (gfx_accel_supports_bpp(k_res_w[r], k_res_h[r], k_bpps[b])) {
                mask |= (uint16_t)(1u << (r * 4 + b));
            }
        }
    }
    out->mode_support_mask = mask;

    uint32_t cflags = 0;
    if (g_cpu_info.basic_edx & (1u << 25)) cflags |= PXE_CPU_SSE;
    if (g_cpu_info.has_sse2 || (g_cpu_info.basic_edx & (1u << 26))) cflags |= PXE_CPU_SSE2;
    if (g_cpu_info.has_sse3 || (g_cpu_info.basic_ecx & (1u << 0)))  cflags |= PXE_CPU_SSE3;
    if (g_cpu_info.basic_ecx & (1u << 9))  cflags |= PXE_CPU_SSSE3;
    if (g_cpu_info.basic_ecx & (1u << 19)) cflags |= PXE_CPU_SSE41;
    if (g_cpu_info.basic_ecx & (1u << 20)) cflags |= PXE_CPU_SSE42;
    if (g_cpu_info.basic_ecx & (1u << 28)) cflags |= PXE_CPU_AVX;
    if (g_cpu_info.has_nx)                 cflags |= PXE_CPU_NX;
    if (g_cpu_info.basic_edx & (1u << 3))  cflags |= PXE_CPU_PSE;
    if (g_cpu_info.basic_edx & (1u << 6))  cflags |= PXE_CPU_PAE;
    if (g_cpu_info.has_apic)               cflags |= PXE_CPU_APIC;
    if (g_cpu_info.basic_ecx & (1u << 21)) cflags |= PXE_CPU_X2APIC;
    if (g_cpu_info.basic_edx & (1u << 4))  cflags |= PXE_CPU_TSC;
    if (g_cpu_info.basic_ecx & (1u << 30)) cflags |= PXE_CPU_RDRAND;
    out->cpu_flags = cflags;

    if (gfx_accel_get_name()) {
        strncpy(out->gfx_backend, gfx_accel_get_name(), sizeof(out->gfx_backend) - 1);
    }
    if (gfx_accel_get_status()) {
        strncpy(out->gfx_status, gfx_accel_get_status(), sizeof(out->gfx_status) - 1);
    }
    if (gfx_accel_get_fallback_reason()) {
        strncpy(out->gfx_fallback, gfx_accel_get_fallback_reason(), sizeof(out->gfx_fallback) - 1);
    }
    if (audio_get_hardware_name()) {
        strncpy(out->audio_backend, audio_get_hardware_name(), sizeof(out->audio_backend) - 1);
    }
    if (audio_get_probe_status()) {
        strncpy(out->audio_probe, audio_get_probe_status(), sizeof(out->audio_probe) - 1);
    }
    return 0;
}

int pxe_kern_get_display_caps(pxe_display_caps_t* out) {
    if (!out) return -NEKO_EINVAL;
    memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);

    int has_drv = gfx_accel_has_valid_driver();
    uint32_t flags = 0;
    if (has_drv) {
        flags |= PXE_DISP_FLAG_DRIVER_ACTIVE;
    }
    if (gfx_accel_can_modeset_hw()) {
        flags |= PXE_DISP_FLAG_UNLIMITED_RES;
    }
    if (gfx_accel_is_hardware_2d_active()) {
        flags |= PXE_DISP_FLAG_HW_2D;
    }
    out->flags       = flags;
    out->current_w   = screen_w;
    out->current_h   = screen_h;
    out->current_bpp = screen_bpp;
    out->min_w       = GFX_MIN_WIDTH;
    out->min_h       = GFX_MIN_HEIGHT;
    out->max_w       = gfx_accel_get_max_width();
    out->max_h       = gfx_accel_get_max_height();
    out->bpp_mask    = (uint32_t)gfx_accel_get_supported_bpp_mask();
    out->vram_bytes  = (uint64_t)gfx_accel_get_vram_size();

    if (gfx_accel_get_name()) {
        strncpy(out->driver_name, gfx_accel_get_name(), sizeof(out->driver_name) - 1);
    }
    if (gfx_accel_get_status()) {
        strncpy(out->driver_status, gfx_accel_get_status(),
                sizeof(out->driver_status) - 1);
        size_t used = strlen(out->driver_status);
        const char* source = display_modes_source();
        if (source && used + 4 < sizeof(out->driver_status)) {
            out->driver_status[used++] = ' ';
            out->driver_status[used++] = '|';
            out->driver_status[used++] = ' ';
            out->driver_status[used] = '\0';
            strncpy(out->driver_status + used, source,
                    sizeof(out->driver_status) - used - 1);
        }
    }

    out->current_refresh_hz = gfx_accel_get_current_refresh_hz();

    int total = gfx_accel_get_mode_count();
    if (total > (int)PXE_DISP_MAX_MODES) total = (int)PXE_DISP_MAX_MODES;
    int written = 0;
    for (int i = 0; i < total; i++) {
        int mw = 0, mh = 0;
        unsigned char bmask = 0;
        unsigned char pref = 0;
        unsigned short hz = 60U;
        if (gfx_accel_get_mode_ex(i, &mw, &mh, &bmask, &pref, &hz)) {
            out->modes[written].width = (uint16_t)mw;
            out->modes[written].height = (uint16_t)mh;
            out->modes[written].bpp_mask = bmask;
            out->modes[written].preferred = pref;
            out->modes[written].refresh_hz = hz ? hz : 60U;
            written++;
        }
    }
    out->mode_count = written;
    return 0;
}

static int pxe_display_mode_request(int width, int height, int bpp,
                                    int refresh_hz, bool commit) {
    if (refresh_hz <= 0) refresh_hz = 60;
    if (!gfx_accel_can_change_mode_ex(width, height, bpp, refresh_hz)) {
        return -NEKO_EINVAL;
    }
    int cur_hz = gfx_accel_get_current_refresh_hz();
    if (gfx_accel_can_modeset_hw()) {
        if (width != screen_w || height != screen_h || bpp != screen_bpp ||
            refresh_hz != cur_hz ||
            (int)g_main_surface.width != width ||
            (int)g_main_surface.height != height ||
            (int)g_main_surface.bpp != bpp) {
            if (!gfx_accel_try_set_mode_ex(width, height, bpp, refresh_hz)) {
                if (settings_get_boot_mode() == SETTINGS_BOOT_LOCAL) {
                    if (!commit) return 1;
                    if (!settings_stage_boot_resolution(width, height, bpp)) {
                        return -NEKO_EINVAL;
                    }
                    settings_set_resolution_ex(width, height, bpp, refresh_hz);
                    wm_notify_banner("Display mode staged; restart confirmation required.");
                    return 0;
                }
                return -NEKO_EINVAL;
            }
        }
        if (commit) {
            settings_set_resolution_ex(width, height, bpp, gfx_accel_get_current_refresh_hz());
        }
        wm_request_desktop_redraw();
        return 0;
    }

    if (!commit) {
        if (width == screen_w && height == screen_h && bpp == screen_bpp) {
            if (refresh_hz != cur_hz) {
                (void)gfx_accel_try_set_mode_ex(width, height, bpp, refresh_hz);
            }
            return 0;
        }
        if (settings_get_boot_mode() != SETTINGS_BOOT_LOCAL) {
            return -NEKO_EINVAL;
        }
        return 1;
    }

    int target_w = width;
    int target_h = height;
    int target_bpp = bpp;
    if (target_w == screen_w && target_h == screen_h &&
        target_bpp == screen_bpp) {
        (void)gfx_accel_try_set_mode_ex(target_w, target_h, target_bpp, refresh_hz);
        settings_set_resolution_ex(target_w, target_h, target_bpp,
                                   gfx_accel_get_current_refresh_hz());
        wm_request_desktop_redraw();
        return 0;
    }
    if (settings_get_boot_mode() != SETTINGS_BOOT_LOCAL ||
        !settings_stage_boot_resolution(target_w, target_h, target_bpp)) {
        return -NEKO_EINVAL;
    }

    wm_notify_banner("Display mode staged; restart confirmation required.");
    return 0;
}

int pxe_kern_sys_config(process_t* proc, int cmd, int arg0, int arg1, const char* str_arg) {
    bool is_unpriv_ok = (cmd == PXE_CFG_SET_IME_POS ||
                         cmd == PXE_CFG_NOTIFY_DESKTOP ||
                         cmd == PXE_CFG_IME_STATUS ||
                         (cmd == PXE_CFG_DESKTOP_SHELL && arg0 == 0));
    if (!is_unpriv_ok && proc && proc->exec_ring == 3 &&
        !(proc->pxe_flags & PXE_FLAG_SYS_SETTINGS)) {
        return -NEKO_EPERM;
    }
    switch (cmd) {
        case PXE_CFG_SET_RESOLUTION: {
            int w = arg0 & 0xFFFF;
            int h = (arg0 >> 16) & 0xFFFF;
            int bpp = arg1 & 0xFFFF;
            int refresh_hz = (arg1 >> 16) & 0xFFFF;
            if (w < GFX_MIN_WIDTH || h < GFX_MIN_HEIGHT) return -NEKO_EINVAL;
            return pxe_display_mode_request(w, h, bpp, refresh_hz, true);
        }
        case PXE_CFG_APPLY_RESOLUTION: {
            int w = arg0 & 0xFFFF;
            int h = (arg0 >> 16) & 0xFFFF;
            int bpp = arg1 & 0xFFFF;
            int refresh_hz = (arg1 >> 16) & 0xFFFF;
            if (w < GFX_MIN_WIDTH || h < GFX_MIN_HEIGHT) return -NEKO_EINVAL;
            return pxe_display_mode_request(w, h, bpp, refresh_hz, false);
        }
        case PXE_CFG_SYSTEM_REBOOT:
            sys_reboot();
        case PXE_CFG_SET_PATTERN:
            /* ABI compat stub: 8x8 desktop patterns were removed. */
            (void)arg0;
            return 0;
        case PXE_CFG_SET_DESKTOP_COLOR:
            settings_set_desktop_color((uint32_t)arg0 & 0x00FFFFFFu);
            wm_request_desktop_redraw();
            return 0;
        case PXE_CFG_SET_WALLPAPER: {
            if (!str_arg || !str_arg[0]) return -NEKO_EINVAL;
            image_t img;
            image_init(&img);
            char err_msg[96];
            err_msg[0] = '\0';
            if (image_load_from_file(str_arg, &img, err_msg, sizeof(err_msg)) != 0) {
                return -NEKO_EINVAL;
            }
            wallpaper_mode_t mode = (arg0 >= 0 && arg0 <= WP_MODE_CENTER)
                ? (wallpaper_mode_t)arg0 : WP_MODE_FILL;
            int rc = wallpaper_set_image(&img, mode);
            image_free(&img);
            if (rc != 0) return -NEKO_ENOMEM;
            settings_set_wallpaper(str_arg, mode);
            wm_theme_sync_external_wallpaper(str_arg, 1u, (uint8_t)mode);
            return 0;
        }
        case PXE_CFG_SET_WALLPAPER_MODE: {
            wallpaper_mode_t mode = (arg0 >= 0 && arg0 <= WP_MODE_CENTER)
                ? (wallpaper_mode_t)arg0 : WP_MODE_FILL;
            settings_set_wallpaper_mode(mode);
            wm_theme_sync_external_wallpaper(NULL, wallpaper_is_active() ? 1u : 0u,
                                             (uint8_t)mode);
            return 0;
        }
        case PXE_CFG_CLEAR_WALLPAPER:
            wallpaper_clear();
            settings_clear_wallpaper();
            wm_theme_sync_external_wallpaper(NULL, 0u, 0u);
            return 0;
        case PXE_CFG_RESTORE_DEFAULT:
            settings_restore_default_wallpaper();
            wm_theme_sync_external_wallpaper(NULL, 0u, 0u);
            return 0;
        case PXE_CFG_SET_CLOCK_OPTIONS:
            settings_set_clock_options(arg0 != 0, arg1 != 0);
            wm_request_desktop_redraw();
            return 0;
        case PXE_CFG_SET_MOUSE_SPEED:
            settings_set_mouse_speed(arg0);
            return 0;
        case PXE_CFG_SET_DRAG_FULL_WIN:
            settings_set_drag_full_window(arg0 != 0);
            return 0;
        case PXE_CFG_SET_RESIZE_FULL_WIN:
            settings_set_resize_full_window(arg0 != 0);
            return 0;
        case PXE_CFG_SET_LANG:
            settings_set_language_zh(arg0 != 0);
            wm_notify_media_changed();
            return 0;
        case PXE_CFG_SAVE_SETTINGS:
            return settings_save() ? 0 : -1;
        case PXE_CFG_SYSTEM_SHUTDOWN:
            sys_shutdown();
            return 0;
        case PXE_CFG_KILL_PID:
            return process_kill((uint32_t)arg0, -1);
        case PXE_CFG_BEEP_TONE: {
            unsigned int f = (arg0 >= 20 && arg0 <= 20000) ? (unsigned int)arg0 : 880u;
            unsigned int d = (arg1 >= 10 && arg1 <= 5000) ? (unsigned int)arg1 : 120u;
            speaker_play(f, d);
            return 0;
        }
        case PXE_CFG_DESKTOP_SHELL:
            if (arg0 == 1) desktop_shell_set_active(true);
            else if (arg0 == 2) desktop_shell_set_active(false);
            return desktop_shell_is_active() ? 1 : 0;
        case PXE_CFG_SET_IME_POS: {
            int cx = (int)(int16_t)(arg0 & 0xFFFF);
            int cy = (int)(int16_t)((arg0 >> 16) & 0xFFFF);
            wm_set_ime_cursor(proc ? proc->pid : 0u, cx, cy);
            return 0;
        }
        case PXE_CFG_NOTIFY_DESKTOP:
            desktop_refresh();
            wm_request_desktop_redraw();
            return 0;
        case PXE_CFG_IME_STATUS:
            return ime_has_full_lexicon() ? (int)ime_get_phrase_count() : 0;
        default:
            return -NEKO_EINVAL;
    }
}

int pxe_kern_theme_ctl(process_t* proc, uint32_t op, const pxe_theme_desc_t* desc,
                       const char* theme_path) {
    if (op != PXE_THEME_GET_CURRENT && proc && proc->exec_ring == 3 &&
        !(proc->pxe_flags & PXE_FLAG_SYS_SETTINGS)) {
        return -NEKO_EPERM;
    }
    if (g_shutting_down) return PXE_THEME_RC_ERR_SHUTDOWN;
    uint32_t owner = proc ? proc->pid : 0u;
    switch (op) {
        case PXE_THEME_PREVIEW_BEGIN:
            return wm_theme_session_begin(owner);
        case PXE_THEME_PREVIEW_SET:
            return wm_theme_session_set(owner, desc, theme_path);
        case PXE_THEME_COMMIT:
            return wm_theme_session_commit(owner, desc, theme_path);
        case PXE_THEME_REVERT:
            return wm_theme_session_revert(owner);
        case PXE_THEME_APPLY:
            return wm_theme_session_apply(owner, desc, theme_path);
        default:
            return PXE_THEME_RC_ERR_INVALID;
    }
}

int pxe_kern_theme_get_current(pxe_theme_desc_t* out_desc, char* out_path,
                               uint32_t out_path_cap) {
    if (!out_desc) return -NEKO_EINVAL;
    wm_theme_session_get_current(out_desc, out_path, out_path_cap);
    return PXE_THEME_RC_OK;
}

int pxe_kern_clipboard_op(int is_set, char* buf, size_t max_len) {
    if (!buf) return -1;
    if (is_set) {
        size_t n = strlen(buf);
        if (n >= sizeof(g_clipboard)) n = sizeof(g_clipboard) - 1;
        memcpy(g_clipboard, buf, n);
        g_clipboard[n] = '\0';
        return (int)n;
    } else {
        if (max_len == 0) return 0;
        size_t n = strlen(g_clipboard);
        if (n >= max_len) n = max_len - 1;
        memcpy(buf, g_clipboard, n);
        buf[n] = '\0';
        return (int)n;
    }
}

int pxe_kern_fs_open(process_t* proc, const char* path) {
    if (!proc || !path || !path[0]) return -1;
    int fd = -1;
    for (int i = 0; i < PROCESS_MAX_STREAMS; i++) {
        if (!proc->streams[i]) {
            fd = i;
            break;
        }
    }
    if (fd < 0) return -1;

    vfs_stream_t* stream = (vfs_stream_t*)kmalloc(sizeof(vfs_stream_t));
    if (!stream) return -1;
    if (vfs_stream_open(path, stream) != 0) {
        kfree(stream);
        return -1;
    }
    proc->streams[fd] = stream;
    return fd;
}

int pxe_kern_fs_create(process_t* proc, const char* path) {
    if (!proc || !path || !path[0]) return -1;
    int fd = -1;
    for (int i = 0; i < PROCESS_MAX_STREAMS; i++) {
        if (!proc->streams[i]) {
            fd = i;
            break;
        }
    }
    if (fd < 0) return -1;

    vfs_stream_t* stream = (vfs_stream_t*)kmalloc(sizeof(vfs_stream_t));
    if (!stream) return -1;
    if (vfs_stream_create(path, stream) != 0) {
        kfree(stream);
        return -1;
    }
    proc->streams[fd] = stream;
    desktop_notify_path_changed(path);
    return fd;
}

int pxe_kern_fs_read(process_t* proc, int fd, void* buf, size_t count) {
    if (!proc || !buf || fd < 0 || fd >= PROCESS_MAX_STREAMS) return -1;
    vfs_stream_t* stream = (vfs_stream_t*)proc->streams[fd];
    if (!stream || !stream->is_open) return -1;
    if (count == 0) return 0;
    if (count > 0x40000000U) count = 0x40000000U;
    return vfs_stream_read(stream, buf, (unsigned int)count);
}

int pxe_kern_fs_write(process_t* proc, int fd, const void* buf, size_t count) {
    if (!proc || fd < 0 || fd >= PROCESS_MAX_STREAMS) return -1;
    vfs_stream_t* stream = (vfs_stream_t*)proc->streams[fd];
    if (!stream || !stream->is_open || !stream->is_write) return -1;
    if (count == 0) return 0;
    if (!buf) return -1;
    if (count > 0x40000000U) count = 0x40000000U;
    return vfs_stream_write(stream, buf, (unsigned int)count);
}

int pxe_kern_fs_seek(process_t* proc, int fd, uint64_t offset) {
    if (!proc || fd < 0 || fd >= PROCESS_MAX_STREAMS) return -1;
    vfs_stream_t* stream = (vfs_stream_t*)proc->streams[fd];
    if (!stream || !stream->is_open) return -1;
    return vfs_stream_seek(stream, offset);
}

int pxe_kern_fs_close(process_t* proc, int fd) {
    if (!proc || fd < 0 || fd >= PROCESS_MAX_STREAMS) return -1;
    vfs_stream_t* stream = (vfs_stream_t*)proc->streams[fd];
    if (!stream) return -1;
    if (stream->is_open) {
        vfs_stream_close(stream);
        if (stream->is_write) desktop_notify_path_changed(stream->path);
    }
    kfree(stream);
    proc->streams[fd] = NULL;
    return 0;
}

int pxe_kern_fs_stat(const char* path, pxe_dirent_t* out) {
    if (!path || !out) return -1;
    vfs_dirent_t ent;
    if (vfs_find_file(path, &ent) != VFS_OK) return -1;
    memset(out, 0, sizeof(*out));
    strncpy(out->name, ent.name, sizeof(out->name) - 1);
    out->is_dir = ent.is_dir;
    out->size   = ent.size;
    return 0;
}

int pxe_kern_fs_read_file(const char* path, void* buf, size_t max_size) {
    if (!path || !buf || max_size == 0) return -1;
    if (max_size > 0x40000000U) max_size = 0x40000000U;
    return vfs_read_file(path, (unsigned char*)buf, (unsigned int)max_size);
}

int pxe_kern_fs_write_file(const char* path, const void* buf, size_t size) {
    if (!path || (!buf && size > 0)) return -1;
    static const unsigned char empty_byte = 0;
    const unsigned char* ptr = buf ? (const unsigned char*)buf : &empty_byte;
    int result = vfs_write_file(path, ptr, (unsigned int)size);
    if (result == 0) desktop_notify_path_changed(path);
    return result;
}

static pxe_dirent_t* g_listdir_out = NULL;
static int g_listdir_cap = 0;
static int g_listdir_cnt = 0;

static void pxe_listdir_cb(const vfs_dirent_t* ent) {
    if (!ent || !g_listdir_out || g_listdir_cnt >= g_listdir_cap) return;
    if (strcmp(ent->name, ".") == 0 || strcmp(ent->name, "..") == 0) return;
    pxe_dirent_t* dst = &g_listdir_out[g_listdir_cnt++];
    memset(dst, 0, sizeof(*dst));
    strncpy(dst->name, ent->name, sizeof(dst->name) - 1);
    dst->is_dir = ent->is_dir;
    dst->size   = ent->size;
}

int pxe_kern_fs_listdir(const char* path, pxe_dirent_t* out, int max_entries) {
    if (!path || !out || max_entries <= 0) return -1;
    g_listdir_out = out;
    g_listdir_cap = max_entries;
    g_listdir_cnt = 0;
    int rc = vfs_list_dir(path, pxe_listdir_cb);
    int cnt = g_listdir_cnt;
    g_listdir_out = NULL;
    g_listdir_cap = 0;
    g_listdir_cnt = 0;
    return (rc == VFS_OK) ? cnt : -1;
}

int pxe_kern_fs_mkdir(const char* path) {
    int result = vfs_mkdir(path);
    if (result == VFS_OK) desktop_notify_path_changed(path);
    return result;
}

int pxe_kern_fs_unlink(const char* path) {
    int result = vfs_unlink(path);
    if (result == VFS_OK) desktop_notify_path_changed(path);
    return result;
}

int pxe_kern_fs_rename(const char* old_path, const char* new_path) {
    int result = vfs_rename(old_path, new_path);
    if (result == VFS_OK) {
        desktop_notify_path_changed(old_path);
        desktop_notify_path_changed(new_path);
    }
    return result;
}

int pxe_kern_fs_get_drives(pxe_drive_info_t* out, int max_drives) {
    if (!out || max_drives <= 0) return -1;
    (void)vfs_poll_media();
    int count = 0;
    for (int i = 0; i < 26 && count < max_drives; i++) {
        vfs_drive_t* d = &g_vfs_drives[i];
        if (!d->present) continue;
        pxe_drive_info_t* dst = &out[count++];
        memset(dst, 0, sizeof(*dst));
        dst->letter       = d->letter;
        dst->present      = (uint8_t)d->present;
        dst->mounted      = (uint8_t)d->mounted;
        dst->drv_type     = (uint8_t)d->drv_type;
        dst->is_readonly  = (uint8_t)d->is_readonly;
        dst->is_supported = (uint8_t)d->is_supported;
        uint64_t tot = d->total_kb, fre = d->free_kb;
        int known = d->is_free_known;
        vfs_get_drive_space(d->letter, &tot, &fre, &known);
        dst->total_kb      = tot;
        dst->free_kb       = fre;
        dst->is_free_known = (uint8_t)known;
        const char* fs_str = vfs_get_fs_name(d->fs_type);
        if (fs_str) strncpy(dst->fs_name, fs_str, sizeof(dst->fs_name) - 1);
        strncpy(dst->label, d->label, sizeof(dst->label) - 1);
    }
    return count;
}

int pxe_kern_fs_eject(char letter) {
    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 32);
    return vfs_eject_media(letter);
}

int pxe_kern_audio_get_status(pxe_audio_status_t* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->has_hardware = audio_has_hardware();
    out->state        = (int32_t)audio_get_state();
    out->volume       = audio_get_volume();
    out->muted        = audio_is_muted();
    const audio_info_t* info = audio_get_info();
    if (info) {
        out->sample_rate  = info->sample_rate;
        out->channels     = info->channels;
        out->bit_depth    = info->bit_depth;
        out->bitrate_kbps = info->bitrate_kbps;
    }
    out->position_sec = (int32_t)audio_get_position_sec();
    out->duration_sec = (int32_t)audio_get_duration_sec();
    audio_get_spectrum(out->spectrum);
    audio_get_vu(&out->vu_left, &out->vu_right);
    if (audio_get_hardware_name()) {
        strncpy(out->hw_name, audio_get_hardware_name(), sizeof(out->hw_name) - 1);
    }
    if (audio_get_title()) {
        strncpy(out->title, audio_get_title(), sizeof(out->title) - 1);
    }
    return 0;
}

static uint32_t g_audio_owner_pid = 0;

void pxe_audio_on_process_exit(uint32_t pid) {
    if (pid != 0) {
        audio_ch_close_for_pid(pid);
    }
    if (pid != 0 && g_audio_owner_pid == pid) {
        g_audio_owner_pid = 0;
        audio_stop();
    }
}

int pxe_kern_audio_cmd(int cmd, int arg, const char* path, void* io_buf) {
    switch (cmd) {
        case PXE_AUD_PLAY_FILE: {
            if (!path || !path[0]) return -1;
            int rc = audio_play_file(path);
            if (rc >= 0) {
                g_audio_owner_pid = process_current_pid();
            }
            return rc;
        }
        case PXE_AUD_PAUSE:
            audio_pause();
            return 0;
        case PXE_AUD_RESUME:
            audio_resume();
            return 0;
        case PXE_AUD_STOP:
            g_audio_owner_pid = 0;
            audio_stop();
            return 0;
        case PXE_AUD_SEEK:
            audio_seek_sec((unsigned int)arg);
            return 0;
        case PXE_AUD_SET_VOLUME:
            audio_set_volume(arg);
            return 0;
        case PXE_AUD_TOGGLE_MUTE:
            audio_toggle_mute();
            return 0;
        case PXE_AUD_GET_STATUS:
            return pxe_kern_audio_get_status((pxe_audio_status_t*)io_buf);
        case PXE_AUD_FEED_PCM: {
            const pxe_pcm_chunk_t* ch = (const pxe_pcm_chunk_t*)io_buf;
            if (!ch || !ch->samples || ch->sample_count == 0) return -1;
            int rc = audio_feed_raw_pcm(ch->samples, ch->sample_count,
                                        ch->src_rate, ch->src_channels,
                                        ch->src_bits, ch->src_float);
            if (rc >= 0) {
                g_audio_owner_pid = process_current_pid();
                audio_service_dma_irq();
            }
            return rc;
        }
        case PXE_AUD_STREAM_OPEN: {
            const pxe_audio_stream_cfg_t* cfg = (const pxe_audio_stream_cfg_t*)io_buf;
            if (!cfg) return -1;
            int rc = audio_stream_open(cfg->sample_rate, cfg->channels,
                                       cfg->bit_depth, cfg->low_latency);
            if (rc >= 0) {
                g_audio_owner_pid = process_current_pid();
            }
            return rc;
        }
        case PXE_AUD_STREAM_FLUSH:
            audio_stream_flush();
            return 0;
        case PXE_AUD_GET_TIMING: {
            pxe_audio_timing_t* out = (pxe_audio_timing_t*)io_buf;
            if (!out) return -1;
            audio_timing_t kt;
            int rc = audio_get_timing(&kt);
            if (rc < 0) return rc;
            memset(out, 0, sizeof(*out));
            out->played_frames  = kt.played_frames;
            out->played_us      = kt.played_us;
            out->monotonic_ns   = kt.monotonic_ns;
            out->sample_rate    = kt.sample_rate;
            out->queued_bytes   = kt.queued_bytes;
            out->queued_us      = kt.queued_us;
            out->dma_latency_us = kt.dma_latency_us;
            out->queue_capacity = kt.queue_capacity;
            out->underrun_count = kt.underrun_count;
            out->state          = kt.state;
            return 0;
        }
        case PXE_AUD_CH_OPEN: {
            const pxe_audio_stream_cfg_t* cfg = (const pxe_audio_stream_cfg_t*)io_buf;
            if (!cfg) return -1;
            return audio_ch_open(process_current_pid(), cfg->sample_rate,
                                 cfg->channels, cfg->bit_depth, cfg->low_latency);
        }
        case PXE_AUD_CH_WRITE: {
            const pxe_pcm_chunk_t* ch = (const pxe_pcm_chunk_t*)io_buf;
            if (!ch || !ch->samples || ch->sample_count == 0) return -1;
            return audio_ch_write(process_current_pid(), arg, ch->samples, ch->sample_count);
        }
        case PXE_AUD_CH_CLOSE:
            return audio_ch_close(process_current_pid(), arg);
        case PXE_AUD_CH_SET_VOLUME: {
            int ch_id = (arg >> 16) & 0xFFFF;
            int vol   = arg & 0xFF;
            int muted = (arg >> 8) & 0x1;
            return audio_ch_set_volume(process_current_pid(), ch_id, vol, muted);
        }
        case PXE_AUD_CH_GET_TIMING: {
            pxe_audio_timing_t* out = (pxe_audio_timing_t*)io_buf;
            if (!out) return -1;
            audio_timing_t kt;
            int rc = audio_ch_get_timing(process_current_pid(), arg, &kt);
            if (rc < 0) return rc;
            memset(out, 0, sizeof(*out));
            out->played_frames  = kt.played_frames;
            out->played_us      = kt.played_us;
            out->monotonic_ns   = kt.monotonic_ns;
            out->sample_rate    = kt.sample_rate;
            out->queued_bytes   = kt.queued_bytes;
            out->queued_us      = kt.queued_us;
            out->dma_latency_us = kt.dma_latency_us;
            out->queue_capacity = kt.queue_capacity;
            out->underrun_count = kt.underrun_count;
            out->state          = kt.state;
            return 0;
        }
        default:
            return -1;
    }
}

/* =========================================================================
 * Ring 0 Direct Dispatch Table Implementation (g_pxe_ring0_api)
 * ========================================================================= */

static void r0_api_exit(int status) {
    process_exit_current(status);
    scheduler_yield_kernel();
    for (;;) { __asm__ volatile ("pause"); }
}

static int r0_api_getpid(void) {
    return (int)process_current_pid();
}

static void r0_api_yield(void) {
    scheduler_mark_current_ready();
    scheduler_yield_kernel();
}

static void r0_api_sleep_ms(uint32_t ms) {
    uint64_t ticks = (ms + 9U) / 10U;
    if (ticks == 0) ticks = 1;
    scheduler_block_current(scheduler_get_ticks() + ticks);
    scheduler_yield_kernel();
}

static uint64_t r0_api_get_ticks(void) {
    return scheduler_get_ticks();
}

static int r0_api_spawn(const char* path, int argc, const char* const* argv) {
    return pxe_spawn_file(path, argc, argv, process_current(), true);
}

static int r0_api_waitpid(int pid, int* out_status) {
    process_t* parent = process_current();
    if (!parent || pid <= 0) return -NEKO_ECHILD;
    process_t* child = process_find_by_pid((uint32_t)pid);
    if (!child) return -NEKO_ECHILD;
    if (child->state != PROCESS_ZOMBIE) return -NEKO_EAGAIN;
    if (out_status) *out_status = child->exit_status;
    child->waited = true;
    return pid;
}

static void r0_api_debug_log(const char* msg) {
    if (!msg) return;
    log_printf("[RING0:%u] %s\n", process_current_pid(), msg);
}

static int r0_api_sys_config(int cmd, int arg0, int arg1, const char* str_arg) {
    return pxe_kern_sys_config(process_current(), cmd, arg0, arg1, str_arg);
}

/* Process-tracked Ring 0 heap (auto-freed on process exit) */
static void* r0_api_malloc(size_t size) {
    if (size == 0) size = 1;
    process_t* p = process_current();
    r0_alloc_node_t* node = (r0_alloc_node_t*)kmalloc(sizeof(r0_alloc_node_t) + size);
    if (!node) return NULL;
    node->size  = size;
    node->magic = PXE_R0_ALLOC_MAGIC;
    node->prev  = NULL;

    uint64_t flags = pxe_irq_save();
    if (p) {
        node->next = p->r0_allocs;
        if (p->r0_allocs) p->r0_allocs->prev = node;
        p->r0_allocs = node;
        p->r0_heap_bytes += size;
    } else {
        node->next = NULL;
    }
    pxe_irq_restore(flags);
    return (void*)(node + 1);
}

static void r0_api_free(void* ptr) {
    if (!ptr) return;
    r0_alloc_node_t* node = ((r0_alloc_node_t*)ptr) - 1;
    if (node->magic != PXE_R0_ALLOC_MAGIC) return;
    node->magic = 0;

    process_t* p = process_current();
    uint64_t flags = pxe_irq_save();
    if (node->prev) {
        node->prev->next = node->next;
    } else if (p && p->r0_allocs == node) {
        p->r0_allocs = node->next;
    }
    if (node->next) {
        node->next->prev = node->prev;
    }
    if (p) {
        if (p->r0_heap_bytes >= node->size) p->r0_heap_bytes -= node->size;
        else p->r0_heap_bytes = 0;
    }
    pxe_irq_restore(flags);
    kfree(node);
}

static void* r0_api_realloc(void* ptr, size_t size) {
    if (!ptr) return r0_api_malloc(size);
    if (size == 0) {
        r0_api_free(ptr);
        return NULL;
    }
    r0_alloc_node_t* old_node = ((r0_alloc_node_t*)ptr) - 1;
    if (old_node->magic != PXE_R0_ALLOC_MAGIC) return NULL;
    if (size <= old_node->size) return ptr;

    void* new_ptr = r0_api_malloc(size);
    if (!new_ptr) return NULL;
    memcpy(new_ptr, ptr, old_node->size);
    r0_api_free(ptr);
    return new_ptr;
}

static int r0_api_win_create(const pxe_win_desc_t* desc, pxe_win_surface_t* out_surf) {
    return wm_pxe_win_create(process_current(), desc, out_surf);
}

static int r0_api_win_destroy(int win_id) {
    return wm_pxe_win_destroy(process_current_pid(), win_id);
}

static int r0_api_win_set_title(int win_id, const char* title) {
    return wm_pxe_win_set_title(process_current_pid(), win_id, title);
}

static int r0_api_win_set_menu(int win_id, const pxe_menu_bar_t* menu) {
    return wm_pxe_win_set_menu(process_current_pid(), win_id, menu);
}

static int r0_api_win_get_surface(int win_id, pxe_win_surface_t* out_surf) {
    return wm_pxe_win_get_surface(process_current(), win_id, out_surf);
}

static int r0_api_win_swap_buffer(int win_id, pxe_win_surface_t* out_surf) {
    return wm_pxe_win_swap_buffer(process_current(), win_id, out_surf);
}

static int r0_api_win_present(int win_id, int x, int y, int w, int h) {
    return wm_pxe_win_present(process_current_pid(), win_id, x, y, w, h);
}

static int r0_api_win_poll_event(int win_id, pxe_event_t* out_ev, int block) {
    uint32_t pid = process_current_pid();
    for (;;) {
        int rc = wm_pxe_win_poll_event(pid, win_id, out_ev);
        if (rc != 0 || !block) return rc;
        scheduler_block_on_window(win_id, 5);
        scheduler_yield_kernel();
    }
}

static int r0_api_fs_open(const char* path) {
    return pxe_kern_fs_open(process_current(), path);
}

static int r0_api_fs_create(const char* path) {
    return pxe_kern_fs_create(process_current(), path);
}

static int r0_api_fs_read(int fd, void* buf, size_t count) {
    return pxe_kern_fs_read(process_current(), fd, buf, count);
}

static int r0_api_fs_write(int fd, const void* buf, size_t count) {
    return pxe_kern_fs_write(process_current(), fd, buf, count);
}

static int r0_api_fs_seek(int fd, uint64_t offset) {
    return pxe_kern_fs_seek(process_current(), fd, offset);
}

static int r0_api_fs_close(int fd) {
    return pxe_kern_fs_close(process_current(), fd);
}

/* Ring 0 Privileged Introspection & Hardware APIs */
static int r0_api_enum_processes(pxe_r0_proc_info_t* out_list, int max_count) {
    if (!out_list || max_count <= 0) return -1;
    uint64_t flags = pxe_irq_save();
    int count = 0;
    for (process_t* p = process_head(); p && count < max_count; p = p->next) {
        pxe_r0_proc_info_t* dst = &out_list[count++];
        memset(dst, 0, sizeof(*dst));
        dst->pid             = p->pid;
        dst->ppid            = p->ppid;
        dst->exec_ring       = p->exec_ring;
        dst->state           = (uint8_t)p->state;
        dst->window_count    = (uint16_t)wm_pxe_count_windows_for_pid(p->pid);
        dst->cpu_ticks_total = p->cpu_ticks_total;
        dst->mem_bytes_used  = p->mem_pages_used * PAGE_SIZE + p->r0_heap_bytes;
        strncpy(dst->name, p->name, sizeof(dst->name) - 1);
        strncpy(dst->exe_path, p->exe_path, sizeof(dst->exe_path) - 1);
    }
    pxe_irq_restore(flags);
    return count;
}

static int r0_api_kill_process(uint32_t pid, int exit_code) {
    return process_kill_force(pid, exit_code);
}

static int r0_api_focus_process_window(uint32_t pid) {
    return wm_pxe_focus_pid(pid, NULL);
}

static void r0_api_get_memory_summary(pxe_r0_mem_info_t* out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    uint64_t tot  = pmm_get_total_page_count();
    uint64_t fre  = pmm_get_free_page_count();
    uint64_t used = (tot >= fre) ? (tot - fre) : 0;
    out->total_pages      = tot;
    out->free_pages       = fre;
    out->used_pages       = used;
    out->total_bytes      = tot * PAGE_SIZE;
    out->free_bytes       = fre * PAGE_SIZE;
    out->pdv_loaded_count = (uint64_t)pdv_get_loaded_count();

    uint64_t flags = pxe_irq_save();
    uint64_t pcnt = 0;
    for (process_t* p = process_head(); p; p = p->next) {
        if (p->state != PROCESS_ZOMBIE) pcnt++;
    }
    pxe_irq_restore(flags);
    out->process_count = pcnt;
}

static int r0_api_enum_pci_devices(pxe_r0_pci_info_t* out, int max_count) {
    if (!out || max_count <= 0) return -1;
    int total = pci_get_device_count();
    int count = 0;
    for (int i = 0; i < total && count < max_count; i++) {
        const pci_device_t* dev = pci_get_device(i);
        if (!dev) continue;
        pxe_r0_pci_info_t* dst = &out[count++];
        memset(dst, 0, sizeof(*dst));
        dst->segment       = dev->segment;
        dst->bus           = dev->bus;
        dst->slot          = dev->slot;
        dst->function      = dev->function;
        dst->class_code    = dev->class_code;
        dst->subclass      = dev->subclass;
        dst->prog_if       = dev->prog_if;
        dst->vendor_id     = dev->vendor;
        dst->device_id     = dev->device;
        dst->subsys_vendor = dev->subsystem_vendor;
        dst->subsys_device = dev->subsystem_device;
        dst->revision      = dev->revision;
        dst->irq_line      = dev->irq_line;
        dst->bar0_addr     = dev->bar[0].address;
        dst->bar0_size     = dev->bar[0].size;
        const char* cname  = pci_class_name(dev->class_code, dev->subclass);
        if (cname) strncpy(dst->class_name, cname, sizeof(dst->class_name) - 1);
    }
    return count;
}

static int r0_api_enum_usb_devices(pxe_r0_usb_info_t* out, int max_count) {
    if (!out || max_count <= 0) return -1;
    int count = 0;
    for (uint8_t addr = 1; addr <= 126 && count < max_count; addr++) {
        usb_device_t* dev = usb_find_device_by_address(addr);
        if (!dev) continue;
        pxe_r0_usb_info_t* dst = &out[count++];
        memset(dst, 0, sizeof(*dst));
        dst->address        = dev->address;
        dst->speed          = dev->speed;
        dst->port           = dev->port;
        dst->parent_hub     = dev->parent_hub_address;
        dst->class_code     = dev->class_code;
        dst->subclass       = dev->subclass;
        dst->protocol       = dev->protocol;
        dst->endpoint_count = dev->endpoint_count;
        dst->vendor_id      = dev->vendor;
        dst->product_id     = dev->product;
        if (dev->hci && dev->hci->name) {
            strncpy(dst->hci_name, dev->hci->name, sizeof(dst->hci_name) - 1);
        }
        const char* sp = usb_speed_name(dev->speed);
        if (sp) strncpy(dst->speed_name, sp, sizeof(dst->speed_name) - 1);
    }
    return count;
}

static int r0_api_enum_pdv_drivers(pxe_r0_pdv_info_t* out, int max_count) {
    if (!out || max_count <= 0) return -1;
    int total = pdv_get_loaded_count();
    int count = 0;
    for (int i = 0; i < total && count < max_count; i++) {
        const pdv_module_info_t* info = pdv_get_loaded_info(i);
        if (!info) continue;
        pxe_r0_pdv_info_t* dst = &out[count++];
        memset(dst, 0, sizeof(*dst));
        strncpy(dst->filename, info->filename, sizeof(dst->filename) - 1);
        strncpy(dst->driver_name, info->driver_name, sizeof(dst->driver_name) - 1);
        strncpy(dst->provider, info->provider, sizeof(dst->provider) - 1);
        strncpy(dst->version_str, info->version_str, sizeof(dst->version_str) - 1);
        dst->driver_class = info->driver_class;
        dst->base_virt    = info->base_virt;
        dst->rx_pages     = (uint32_t)info->rx_pages;
        dst->ro_pages     = (uint32_t)info->ro_pages;
        dst->rw_pages     = (uint32_t)info->rw_pages;
    }

    /* Network drivers are ordinary PDEVICE\*.pdv modules now (class
     * PDV_CLASS_NETWORK).  Do not synthesise a "(built-in)" pseudo entry:
     * the driver list must show exactly the modules the PDV loader really
     * mapped (e1000.pdv, rtl8139.pdv, rtl8168.pdv, ar9280.pdv, ...) with
     * their real filename / version / page counts, like every other PDV. */
    return count;
}

static int r0_api_load_pdv_file(const char* pdv_path) {
    if (!pdv_path || !pdv_path[0]) return -1;
    return pdv_load_file(pdv_path, false, true);
}

static int r0_api_rescan_pdevice_dir(void) {
    return pdv_autoload_boot_drivers(false, false);
}

static int r0_api_net_ctrl(pxe_net_ctrl_t* req) {
    /* pxe_net_ctrl_t and neko_net_ctrl_t are layout-identical ABI mirrors. */
    return net_ctrl_dispatch(process_current_pid(), (neko_net_ctrl_t*)req);
}

static int r0_api_enum_disks_and_parts(pxe_r0_part_info_t* out, int max_count) {
    if (!out || max_count <= 0) return -1;
    int count = 0;
    for (int i = 0; i < g_partition_count && count < max_count; i++) {
        partition_entry_t* pe = &g_partitions[i];
        if (!pe->dev) continue;
        pxe_r0_part_info_t* dst = &out[count++];
        memset(dst, 0, sizeof(*dst));
        dst->part_index         = i;
        dst->disk_index         = pe->dev->id;
        dst->disk_type          = (uint8_t)pe->dev->type;
        dst->sys_id             = pe->sys_id;
        dst->fs_type            = (uint8_t)pe->fs_type;
        dst->is_removable       = (uint8_t)pe->dev->is_removable;
        dst->is_efi_system      = (uint8_t)pe->is_efi_system;
        dst->start_lba          = pe->start_lba;
        dst->total_sectors      = pe->total_sectors;
        dst->disk_total_sectors = pe->dev->total_sectors;
        strncpy(dst->disk_name, pe->dev->name, sizeof(dst->disk_name) - 1);
        const char* fsn = vfs_get_fs_name(pe->fs_type);
        if (fsn) strncpy(dst->fs_name, fsn, sizeof(dst->fs_name) - 1);
        strncpy(dst->label, pe->label, sizeof(dst->label) - 1);

        for (int d = 0; d < 26; d++) {
            if (g_vfs_drives[d].present &&
                g_vfs_drives[d].dev == pe->dev &&
                g_vfs_drives[d].start_lba == pe->start_lba) {
                dst->mounted_letter = g_vfs_drives[d].letter;
                break;
            }
        }
    }
    return count;
}

static int r0_api_format_partition(int part_idx, int fs_type, const char* label) {
    partition_entry_t* pe = part_get(part_idx);
    if (!pe || !pe->dev) return -1;
    if (fs_type == 0) {
        return set_partition_volume_label(pe->dev, pe->start_lba, pe->total_sectors, label);
    }
    return format_partition_with_label(pe->dev, pe->start_lba, pe->total_sectors,
                                       (part_fs_type_t)fs_type, label);
}

static int r0_api_raw_disk_rw(int disk_id, uint64_t lba, uint32_t count, void* buf, int is_write) {
    blkdev_t* dev = blkdev_get(disk_id);
    if (!dev || !buf || count == 0) return -1;
    return is_write ? block_write(dev, lba, count, buf) : block_read(dev, lba, count, buf);
}

static int r0_api_vfs_remount_all(void) {
    fat_flush_all();
    part_scan_all();
    vfs_init();
    return 0;
}

static void r0_api_power_control(int action) {
    fat_flush_all();
    if (action == PXE_POWER_REBOOT) {
        sys_reboot();
    } else if (action == PXE_POWER_SHUTDOWN) {
        sys_shutdown();
    }
}

static int r0_api_sync_filesystems(void) {
    fat_flush_all();
    return 0;
}

static int r0_api_init_uninit_disk(void) {
    blkdev_t* dev = part_get_uninit_disk();
    if (!dev) return -1;
    part_initialize_disk(dev);
    part_clear_uninit_disk();
    part_scan_all();
    vfs_init();
    return 0;
}

static const void* r0_api_get_cjk_font(void) {
    return font_cjk_get_table();
}

static const void* r0_api_get_ttf_shm(size_t* out_size) {
    if (out_size) *out_size = font_ttf_get_shm_size();
    return font_ttf_get_shm_ptr();
}

static void r0_api_draw_text_ttf(const pxe_win_surface_t* surf, int x, int y,
                                 const char* text, uint32_t rgb32_fg,
                                 int size_px, uint32_t flags) {
    if (!surf || !surf->pixels || !text) return;
    font_draw_text_ttf_surface(surf->pixels, surf->width, surf->height, surf->pitch,
                               surf->format, x, y, text, rgb32_fg, size_px, flags);
}

static int r0_api_measure_text_ttf(const char* text, int size_px, uint32_t flags) {
    return font_measure_text_ttf(text, size_px, flags);
}

static int r0_api_get_cpu_stats(pxe_r0_cpu_summary_t* out_summary,
                                pxe_r0_cpu_core_stat_t* out_cores,
                                int max_cores) {
    smp_topology_t topo;
    smp_get_topology(&topo);

    uint32_t total_cpus = smp_get_cpu_count();
    if (total_cpus == 0) total_cpus = 1;
    if (total_cpus > SMP_MAX_CPUS) total_cpus = SMP_MAX_CPUS;

    if (out_summary) {
        memset(out_summary, 0, sizeof(*out_summary));
        out_summary->logical_cpus   = topo.logical_cpus;
        out_summary->physical_cores = topo.physical_cores;
        out_summary->packages       = topo.packages;
        out_summary->smt_enabled    = topo.smt_enabled ? 1u : 0u;
        out_summary->base_mhz       = g_cpu_info.mhz;
        out_summary->uptime_ms      = apic_get_ticks_ms();
        strncpy(out_summary->cpu_brand, cpu_model_string, sizeof(out_summary->cpu_brand) - 1);

        uint64_t flags = pxe_irq_save();
        uint32_t pcnt = 0;
        for (process_t* p = process_head(); p; p = p->next) {
            if (p->state != PROCESS_ZOMBIE) pcnt++;
        }
        pxe_irq_restore(flags);
        out_summary->process_count = pcnt;
        out_summary->thread_count  = scheduler_get_thread_count();
    }

    int written = 0;
    if (out_cores && max_cores > 0) {
        for (uint32_t i = 0; i < total_cpus && written < max_cores; i++) {
            per_cpu_t* c = smp_get_cpu(i);
            if (!c || !c->online) continue;
            pxe_r0_cpu_core_stat_t* dst = &out_cores[written++];
            memset(dst, 0, sizeof(*dst));
            dst->cpu_id       = c->cpu_id;
            dst->lapic_id     = c->lapic_id;
            dst->package_id   = (uint16_t)c->package_id;
            dst->core_id      = (uint16_t)c->core_id;
            dst->smt_id       = (uint8_t)c->smt_id;
            dst->core_type    = c->core_type;
            dst->online       = c->online;
            dst->ticks_total  = c->ticks_total;
            dst->ticks_idle   = c->ticks_idle;
            dst->ticks_kernel = c->ticks_kernel;
            dst->ticks_user   = c->ticks_user;
        }
    }
    return written;
}

static uint64_t r0_api_get_time_ns(void) {
    return cpu_monotonic_ns();
}

static const pxe_ring0_api_t g_pxe_ring0_api = {
    .api_version          = PXE_R0_API_VERSION,
    .struct_size          = sizeof(pxe_ring0_api_t),
    .exit                 = r0_api_exit,
    .getpid               = r0_api_getpid,
    .yield                = r0_api_yield,
    .sleep_ms             = r0_api_sleep_ms,
    .get_ticks            = r0_api_get_ticks,
    .spawn                = r0_api_spawn,
    .waitpid              = r0_api_waitpid,
    .debug_log            = r0_api_debug_log,
    .get_rtc_time         = pxe_kern_get_rtc,
    .get_basic_sysinfo    = pxe_kern_get_basic_sysinfo,
    .sys_config           = r0_api_sys_config,
    .r0_malloc            = r0_api_malloc,
    .r0_realloc           = r0_api_realloc,
    .r0_free              = r0_api_free,
    .win_create           = r0_api_win_create,
    .win_destroy          = r0_api_win_destroy,
    .win_set_title        = r0_api_win_set_title,
    .win_set_menu         = r0_api_win_set_menu,
    .win_get_surface      = r0_api_win_get_surface,
    .win_present          = r0_api_win_present,
    .win_poll_event       = r0_api_win_poll_event,
    .clipboard_op         = pxe_kern_clipboard_op,
    .notify_banner        = wm_notify_banner,
    .beep                 = speaker_beep,
    .fs_open              = r0_api_fs_open,
    .fs_read              = r0_api_fs_read,
    .fs_seek              = r0_api_fs_seek,
    .fs_close             = r0_api_fs_close,
    .fs_stat              = pxe_kern_fs_stat,
    .fs_read_file         = pxe_kern_fs_read_file,
    .fs_write_file        = pxe_kern_fs_write_file,
    .fs_listdir           = pxe_kern_fs_listdir,
    .fs_mkdir             = pxe_kern_fs_mkdir,
    .fs_unlink            = pxe_kern_fs_unlink,
    .fs_rename            = pxe_kern_fs_rename,
    .fs_get_drives        = pxe_kern_fs_get_drives,
    .fs_eject             = pxe_kern_fs_eject,
    .audio_cmd            = pxe_kern_audio_cmd,
    .enum_processes       = r0_api_enum_processes,
    .kill_process         = r0_api_kill_process,
    .focus_process_window = r0_api_focus_process_window,
    .get_memory_summary   = r0_api_get_memory_summary,
    .enum_pci_devices     = r0_api_enum_pci_devices,
    .enum_usb_devices     = r0_api_enum_usb_devices,
    .enum_pdv_drivers     = r0_api_enum_pdv_drivers,
    .load_pdv_file        = r0_api_load_pdv_file,
    .rescan_pdevice_dir   = r0_api_rescan_pdevice_dir,
    .enum_disks_and_parts = r0_api_enum_disks_and_parts,
    .format_partition     = r0_api_format_partition,
    .raw_disk_rw          = r0_api_raw_disk_rw,
    .vfs_remount_all      = r0_api_vfs_remount_all,
    .power_control        = r0_api_power_control,
    .sync_filesystems     = r0_api_sync_filesystems,
    .init_uninit_disk     = r0_api_init_uninit_disk,
    .get_display_caps     = pxe_kern_get_display_caps,
    .fs_create            = r0_api_fs_create,
    .fs_write             = r0_api_fs_write,
    .get_cjk_font         = r0_api_get_cjk_font,
    .get_cpu_stats        = r0_api_get_cpu_stats,
    .get_time_ns          = r0_api_get_time_ns,
    .win_swap_buffer      = r0_api_win_swap_buffer,
    .net_ctrl             = r0_api_net_ctrl,
    .get_ttf_shm          = r0_api_get_ttf_shm,
    .draw_text_ttf        = r0_api_draw_text_ttf,
    .measure_text_ttf     = r0_api_measure_text_ttf
};

/* =========================================================================
 * Dual-Ring ELF64 PIE / EXEC Loader & Reaper
 * ========================================================================= */

void pxe_release_r0_image(process_t* p) {
    if (!p || p->r0_slot < 0 || p->r0_slot >= PXE_R0_MAX_SLOTS) return;

    pagetable_t kpml4 = vmm_get_kernel_pml4();
    for (int s = 0; s < 4; s++) {
        if (p->r0_seg_pages[s] > 0 && p->r0_seg_vbase[s] != 0) {
            for (size_t pg = 0; pg < p->r0_seg_pages[s]; pg++) {
                vmm_unmap_page(kpml4, p->r0_seg_vbase[s] + pg * PAGE_SIZE);
            }
        }
        if (p->r0_seg_phys[s] && p->r0_seg_pages[s] > 0) {
            pmm_free_pages(p->r0_seg_phys[s], p->r0_seg_pages[s]);
        }
        p->r0_seg_vbase[s] = 0;
        p->r0_seg_phys[s]  = 0;
        p->r0_seg_pages[s] = 0;
    }

    uint64_t flags = pxe_irq_save();
    g_r0_slots[p->r0_slot] = false;
    p->r0_slot = -1;
    pxe_irq_restore(flags);
}

static bool pxe_read_and_validate_elf64(vfs_stream_t* st, uint64_t elf_base,
                                        size_t elf_size, pxe_elf64_ehdr_t* out_eh) {
    if (!st || !out_eh || elf_size < sizeof(pxe_elf64_ehdr_t)) return false;
    if (!pxe_stream_read_exact(st, elf_base, out_eh, sizeof(*out_eh))) return false;
    if (out_eh->e_ident[0] != PXE_ELF_MAG0 || out_eh->e_ident[1] != PXE_ELF_MAG1 ||
        out_eh->e_ident[2] != PXE_ELF_MAG2 || out_eh->e_ident[3] != PXE_ELF_MAG3) {
        return false;
    }
    if (out_eh->e_ident[4] != PXE_ELFCLASS64 || out_eh->e_ident[5] != PXE_ELFDATA2LSB) return false;
    if (out_eh->e_type != PXE_ET_DYN && out_eh->e_type != PXE_ET_EXEC) return false;
    if (out_eh->e_machine != PXE_EM_X86_64) return false;
    if (out_eh->e_phentsize < sizeof(pxe_elf64_phdr_t) || out_eh->e_phnum == 0) return false;
    uint64_t ph_end = out_eh->e_phoff + (uint64_t)out_eh->e_phnum * out_eh->e_phentsize;
    if (ph_end < out_eh->e_phoff || ph_end > elf_size) return false;
    return true;
}

static bool pxe_write_va_via_pml4(pagetable_t pml4, uint64_t va, const void* src, size_t len) {
    const uint8_t* s = (const uint8_t*)src;
    size_t done = 0;
    while (done < len) {
        uint64_t cur = va + done;
        uint64_t page_off = cur & (PAGE_SIZE - 1);
        size_t step = (size_t)(PAGE_SIZE - page_off);
        if (step > len - done) step = len - done;
        phys_addr_t page_phys = 0;
        if (!vmm_virt_to_phys(pml4, cur & PAGE_MASK, &page_phys)) return false;
        uint8_t* dst = (uint8_t*)phys_to_virt(page_phys) + page_off;
        memcpy(dst, s + done, step);
        done += step;
    }
    return true;
}

static bool pxe_write_r0_seg(process_t* p, uint64_t va, const void* src, size_t len) {
    const uint8_t* s = (const uint8_t*)src;
    size_t done = 0;
    while (done < len) {
        uint64_t cur = va + done;
        bool placed = false;
        for (int seg = 0; seg < 4; seg++) {
            uint64_t base = p->r0_seg_vbase[seg];
            uint64_t end  = base + p->r0_seg_pages[seg] * PAGE_SIZE;
            if (p->r0_seg_pages[seg] > 0 && cur >= base && cur < end) {
                size_t step = (size_t)(end - cur);
                if (step > len - done) step = len - done;
                uint8_t* dst = (uint8_t*)phys_to_virt(p->r0_seg_phys[seg]) + (cur - base);
                memcpy(dst, s + done, step);
                done += step;
                placed = true;
                break;
            }
        }
        if (!placed) return false;
    }
    return true;
}

static bool pxe_apply_elf_relocations_stream(const pxe_elf64_ehdr_t* eh, vfs_stream_t* st,
                                             uint64_t elf_base, size_t elf_size,
                                             uint8_t* chunk_buf, size_t chunk_cap,
                                             uint64_t load_bias, process_t* proc, bool is_ring0) {
    if (eh->e_shoff == 0 || eh->e_shnum == 0 ||
        eh->e_shentsize < sizeof(pxe_elf64_shdr_t)) {
        return true;
    }
    uint64_t sh_end = eh->e_shoff + (uint64_t)eh->e_shnum * eh->e_shentsize;
    if (sh_end < eh->e_shoff || sh_end > elf_size) {
        return false;
    }

    size_t batch_cap = chunk_cap / sizeof(pxe_elf64_rela_t);
    if (batch_cap == 0) return false;

    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        pxe_elf64_shdr_t sh;
        if (!pxe_stream_read_exact(st, elf_base + eh->e_shoff + (uint64_t)i * eh->e_shentsize,
                                   &sh, sizeof(sh))) {
            return false;
        }
        if (sh.sh_type != PXE_SHT_RELA || sh.sh_size == 0) continue;
        if (sh.sh_offset + sh.sh_size < sh.sh_offset ||
            sh.sh_offset + sh.sh_size > elf_size) {
            return false;
        }

        bool has_symtab = false;
        pxe_elf64_shdr_t sym_sh;
        memset(&sym_sh, 0, sizeof(sym_sh));
        size_t sym_count = 0;
        size_t sym_stride = sizeof(pxe_elf64_sym_t);
        if (sh.sh_link < eh->e_shnum) {
            if (!pxe_stream_read_exact(st,
                                       elf_base + eh->e_shoff + (uint64_t)sh.sh_link * eh->e_shentsize,
                                       &sym_sh, sizeof(sym_sh))) {
                return false;
            }
            if (sym_sh.sh_offset + sym_sh.sh_size >= sym_sh.sh_offset &&
                sym_sh.sh_offset + sym_sh.sh_size <= elf_size &&
                sym_sh.sh_entsize >= sizeof(pxe_elf64_sym_t)) {
                has_symtab = true;
                sym_stride = (size_t)sym_sh.sh_entsize;
                sym_count = (size_t)(sym_sh.sh_size / sym_stride);
            }
        }

        size_t rela_cnt = (size_t)(sh.sh_size / sizeof(pxe_elf64_rela_t));
        size_t r_base = 0;
        while (r_base < rela_cnt) {
            size_t batch_cnt = rela_cnt - r_base;
            if (batch_cnt > batch_cap) batch_cnt = batch_cap;
            if (!pxe_stream_read_exact(st,
                                       elf_base + sh.sh_offset + (uint64_t)r_base * sizeof(pxe_elf64_rela_t),
                                       chunk_buf, batch_cnt * sizeof(pxe_elf64_rela_t))) {
                return false;
            }
            const pxe_elf64_rela_t* relas = (const pxe_elf64_rela_t*)chunk_buf;
            for (size_t k = 0; k < batch_cnt; k++) {
                uint32_t rtype = (uint32_t)(relas[k].r_info & 0xFFFFFFFFULL);
                uint32_t sym_i = (uint32_t)(relas[k].r_info >> 32);
                if (rtype == PXE_R_X86_64_NONE) continue;

                uint64_t target_va = load_bias + relas[k].r_offset;
                uint64_t val = 0;

                if (rtype == PXE_R_X86_64_RELATIVE) {
                    val = (uint64_t)((int64_t)load_bias + relas[k].r_addend);
                } else if (rtype == PXE_R_X86_64_64 ||
                           rtype == PXE_R_X86_64_GLOB_DAT ||
                           rtype == PXE_R_X86_64_JUMP_SLOT) {
                    if (!has_symtab || sym_i >= sym_count) return false;
                    pxe_elf64_sym_t sym;
                    if (!pxe_stream_read_exact(st,
                                               elf_base + sym_sh.sh_offset + (uint64_t)sym_i * sym_stride,
                                               &sym, sizeof(sym))) {
                        return false;
                    }
                    uint64_t sym_val = sym.st_value;
                    if (sym_val != 0) sym_val += load_bias;
                    if (rtype == PXE_R_X86_64_64) {
                        val = (uint64_t)((int64_t)sym_val + relas[k].r_addend);
                    } else {
                        val = sym_val;
                    }
                } else {
                    log_printf("[PXE ] Unsupported ELF64 relocation type %u\n", rtype);
                    return false;
                }

                bool ok = is_ring0
                    ? pxe_write_r0_seg(proc, target_va, &val, sizeof(val))
                    : pxe_write_va_via_pml4(proc->pml4, target_va, &val, sizeof(val));
                if (!ok) {
                    log_printf("[PXE ] Relocation target 0x%llx out of mapped segments\n",
                               (unsigned long long)target_va);
                    return false;
                }
            }
            r_base += batch_cnt;
        }
    }
    return true;
}

static process_t* pxe_load_ring3_process(const pxe_header_t* hdr, const pxe_elf64_ehdr_t* eh,
                                         vfs_stream_t* st, uint64_t elf_base, size_t elf_size,
                                         uint8_t* chunk_buf, size_t chunk_cap,
                                         const char* path, int argc, const char* const* argv,
                                         process_t* parent) {
    if (eh->e_type != PXE_ET_DYN && eh->e_type != PXE_ET_EXEC) return NULL;
    uint64_t load_bias = (eh->e_type == PXE_ET_DYN) ? PXE_R3_PIE_BASE : 0ULL;

    const char* pname = hdr->app_name[0] ? hdr->app_name : "pxe_app";
    process_t* proc = process_create_empty(pname, parent);
    if (!proc) return NULL;

    proc->exec_ring = PXE_RING_3;
    proc->pxe_flags = hdr->flags;
    proc->is_pxe    = true;
    strncpy(proc->exe_path, path, sizeof(proc->exe_path) - 1);

    uint64_t max_seg_end = 0;
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        pxe_elf64_phdr_t ph;
        if (!pxe_stream_read_exact(st, elf_base + eh->e_phoff + (uint64_t)i * eh->e_phentsize,
                                   &ph, sizeof(ph))) {
            vmm_destroy_address_space(proc->pml4);
            kfree(proc);
            return NULL;
        }
        if (ph.p_type != PXE_PT_LOAD || ph.p_memsz == 0) continue;
        if (ph.p_filesz > ph.p_memsz ||
            ph.p_offset + ph.p_filesz < ph.p_offset ||
            ph.p_offset + ph.p_filesz > elf_size) {
            vmm_destroy_address_space(proc->pml4);
            kfree(proc);
            return NULL;
        }

        uint64_t seg_va_start = (load_bias + ph.p_vaddr) & PAGE_MASK;
        uint64_t seg_va_end   = ((load_bias + ph.p_vaddr + ph.p_memsz) + PAGE_SIZE - 1) & PAGE_MASK;
        if (seg_va_start < 0x10000ULL || seg_va_end < seg_va_start ||
            seg_va_end >= 0x0000000040000000ULL) {
            vmm_destroy_address_space(proc->pml4);
            kfree(proc);
            return NULL;
        }
        if (seg_va_end > max_seg_end) max_seg_end = seg_va_end;

        uint64_t pte_flags = PTE_PRESENT | PTE_USER;
        if (ph.p_flags & PXE_PF_W) pte_flags |= PTE_WRITABLE;
        if (!(ph.p_flags & PXE_PF_X)) pte_flags |= PTE_NX;

        for (uint64_t va = seg_va_start; va < seg_va_end; va += PAGE_SIZE) {
            phys_addr_t existing = 0;
            if (!vmm_virt_to_phys(proc->pml4, va, &existing)) {
                phys_addr_t page = pmm_alloc_page();
                if (!page) {
                    vmm_destroy_address_space(proc->pml4);
                    kfree(proc);
                    return NULL;
                }
                memset(phys_to_virt(page), 0, PAGE_SIZE);
                if (!vmm_map_page(proc->pml4, va, page, pte_flags)) {
                    pmm_free_page(page);
                    vmm_destroy_address_space(proc->pml4);
                    kfree(proc);
                    return NULL;
                }
                proc->mem_pages_used++;
            }
        }

        if (ph.p_filesz > 0) {
            size_t copied = 0;
            while (copied < (size_t)ph.p_filesz) {
                size_t step = (size_t)ph.p_filesz - copied;
                if (step > chunk_cap) step = chunk_cap;
                if (!pxe_stream_read_exact(st, elf_base + ph.p_offset + copied,
                                           chunk_buf, step) ||
                    !pxe_write_va_via_pml4(proc->pml4, load_bias + ph.p_vaddr + copied,
                                           chunk_buf, step)) {
                    vmm_destroy_address_space(proc->pml4);
                    kfree(proc);
                    return NULL;
                }
                copied += step;
            }
        }
    }

    if (eh->e_type == PXE_ET_DYN) {
        if (!pxe_apply_elf_relocations_stream(eh, st, elf_base, elf_size,
                                              chunk_buf, chunk_cap,
                                              load_bias, proc, false)) {
            vmm_destroy_address_space(proc->pml4);
            kfree(proc);
            return NULL;
        }
    }

    /* Map shared read-only CJK bitmap font at fixed VA (inside [0x600000000000, 0x700000000000)) */
    {
        phys_addr_t font_phys = (phys_addr_t)font_cjk_get_phys();
        size_t font_pages = font_cjk_get_pages();
        if (font_phys && font_pages > 0) {
            for (size_t pg = 0; pg < font_pages; pg++) {
                if (!vmm_map_page(proc->pml4,
                                  NEKO_CJK_FONT_R3_VA + pg * PAGE_SIZE,
                                  font_phys + pg * PAGE_SIZE,
                                  PTE_PRESENT | PTE_USER | PTE_NX)) {
                    vmm_destroy_address_space(proc->pml4);
                    kfree(proc);
                    return NULL;
                }
            }
        }
    }

    /* Configure Ring 3 heap above loaded segments */
    uint64_t heap_start = (max_seg_end + 0xFFFFFULL) & ~0xFFFFFULL;
    if (heap_start < 0x0000000010000000ULL) heap_start = 0x0000000010000000ULL;
    proc->heap_base  = heap_start;
    proc->heap_brk   = heap_start;
    /* Phase A2: heap_max from .pxi (0 in legacy images => 1 GiB default). */
    uint64_t heap_max = hdr->heap_max_size ? (uint64_t)hdr->heap_max_size
                                           : (uint64_t)PXE_HEAP_MAX_DEFAULT;
    if (heap_max < 1024ULL * 1024ULL) heap_max = 1024ULL * 1024ULL;
    if (heap_max > (uint64_t)PXE_HEAP_MAX_LIMIT) heap_max = (uint64_t)PXE_HEAP_MAX_LIMIT;
    proc->heap_limit = heap_start + heap_max;
    if (hdr->heap_init_size > 0) {
        uint32_t init_heap = hdr->heap_init_size;
        if (init_heap > 8U * 1024U * 1024U) init_heap = 8U * 1024U * 1024U;
        (void)process_sbrk(proc, (int64_t)init_heap);
    }

    /* Allocate Ring 3 user stack & build System V argc/argv frame */
    size_t stack_pages = (hdr->stack_size > 0)
        ? ((hdr->stack_size + PAGE_SIZE - 1) / PAGE_SIZE)
        : 16;
    if (stack_pages < 4) stack_pages = 4;
    if (stack_pages > 128) stack_pages = 128;

    uint64_t stack_base = PXE_R3_STACK_TOP - stack_pages * PAGE_SIZE;
    for (size_t pg = 0; pg < stack_pages; pg++) {
        phys_addr_t spage = pmm_alloc_page();
        if (!spage) {
            vmm_destroy_address_space(proc->pml4);
            kfree(proc);
            return NULL;
        }
        memset(phys_to_virt(spage), 0, PAGE_SIZE);
        if (!vmm_map_page(proc->pml4, stack_base + pg * PAGE_SIZE, spage,
                          PTE_PRESENT | PTE_WRITABLE | PTE_USER | PTE_NX)) {
            pmm_free_page(spage);
            vmm_destroy_address_space(proc->pml4);
            kfree(proc);
            return NULL;
        }
        proc->mem_pages_used++;
    }

    int safe_argc = (argc > 0) ? argc : 1;
    if (safe_argc > 16) safe_argc = 16;
    uint64_t arg_ptrs[16];
    uint64_t sp = PXE_R3_STACK_TOP - 64;

    for (int i = safe_argc - 1; i >= 0; i--) {
        const char* s = (argv && i < argc && argv[i]) ? argv[i] : pname;
        size_t slen = strlen(s) + 1;
        if (slen > 192) slen = 192;
        sp -= slen;
        pxe_write_va_via_pml4(proc->pml4, sp, s, slen - 1);
        uint8_t nul = 0;
        pxe_write_va_via_pml4(proc->pml4, sp + slen - 1, &nul, 1);
        arg_ptrs[i] = sp;
    }

    sp &= ~0xFULL;
    if (((safe_argc + 2) & 1) != 0) {
        sp -= 8;
    }
    uint64_t zero64 = 0;
    sp -= 8;
    pxe_write_va_via_pml4(proc->pml4, sp, &zero64, 8);
    for (int i = safe_argc - 1; i >= 0; i--) {
        sp -= 8;
        pxe_write_va_via_pml4(proc->pml4, sp, &arg_ptrs[i], 8);
    }
    uint64_t argc64 = (uint64_t)safe_argc;
    sp -= 8;
    pxe_write_va_via_pml4(proc->pml4, sp, &argc64, 8);

    uint64_t entry_va = load_bias + eh->e_entry;
    process_register(proc);
    if (!process_create_user_thread(proc, entry_va, sp)) {
        uint32_t fpid = proc->pid;
        process_unlink(proc);
        if (fpid) process_free_task_id(fpid);
        vmm_destroy_address_space(proc->pml4);
        kfree(proc);
        return NULL;
    }
    return proc;
}

static process_t* pxe_load_ring0_process(const pxe_header_t* hdr, const pxe_elf64_ehdr_t* eh,
                                         vfs_stream_t* st, uint64_t elf_base, size_t elf_size,
                                         uint8_t* chunk_buf, size_t chunk_cap,
                                         const char* path, int argc, const char* const* argv,
                                         process_t* parent) {
    if (eh->e_type != PXE_ET_DYN) {
        log_printf("[PXE ] Ring 0 PXE '%s' must be ELF64 PIE (ET_DYN).\n", path);
        return NULL;
    }

    uint64_t flags = pxe_irq_save();
    int slot = -1;
    for (int i = 0; i < PXE_R0_MAX_SLOTS; i++) {
        if (!g_r0_slots[i]) {
            g_r0_slots[i] = true;
            slot = i;
            break;
        }
    }
    pxe_irq_restore(flags);
    if (slot < 0) {
        log_printf("[PXE ] All %d Ring 0 PXE slots are in use.\n", PXE_R0_MAX_SLOTS);
        return NULL;
    }

    uint64_t load_bias = PXE_R0_ARENA_BASE + (uint64_t)slot * PXE_R0_SLOT_STRIDE;
    const char* pname = hdr->app_name[0] ? hdr->app_name : "pxe_r0";
    process_t* proc = process_create_r0_empty(pname, parent);
    if (!proc) {
        g_r0_slots[slot] = false;
        return NULL;
    }

    proc->exec_ring   = PXE_RING_0;
    proc->pxe_flags   = hdr->flags;
    proc->is_pxe      = true;
    proc->r0_slot     = slot;
    proc->r0_mod_base = load_bias;
    strncpy(proc->exe_path, path, sizeof(proc->exe_path) - 1);

    uint32_t seg_pte_flags[4] = {0, 0, 0, 0};
    int seg_idx = 0;

    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        pxe_elf64_phdr_t ph;
        if (!pxe_stream_read_exact(st, elf_base + eh->e_phoff + (uint64_t)i * eh->e_phentsize,
                                   &ph, sizeof(ph))) {
            pxe_release_r0_image(proc);
            kfree(proc);
            return NULL;
        }
        if (ph.p_type != PXE_PT_LOAD || ph.p_memsz == 0) continue;
        if (seg_idx >= 4 || ph.p_filesz > ph.p_memsz ||
            ph.p_offset + ph.p_filesz < ph.p_offset ||
            ph.p_offset + ph.p_filesz > elf_size) {
            pxe_release_r0_image(proc);
            kfree(proc);
            return NULL;
        }

        uint64_t rel_start = ph.p_vaddr & PAGE_MASK;
        uint64_t rel_end   = (ph.p_vaddr + ph.p_memsz + PAGE_SIZE - 1) & PAGE_MASK;
        if (rel_end < rel_start || rel_end > PXE_R0_SLOT_STRIDE) {
            pxe_release_r0_image(proc);
            kfree(proc);
            return NULL;
        }

        size_t pages = (size_t)((rel_end - rel_start) / PAGE_SIZE);
        phys_addr_t phys = pmm_alloc_pages(pages);
        if (!phys) {
            pxe_release_r0_image(proc);
            kfree(proc);
            return NULL;
        }
        memset(phys_to_virt(phys), 0, pages * PAGE_SIZE);

        if (ph.p_filesz > 0) {
            size_t page_off = (size_t)(ph.p_vaddr - rel_start);
            if (!pxe_stream_read_exact(st, elf_base + ph.p_offset,
                                       (uint8_t*)phys_to_virt(phys) + page_off,
                                       (size_t)ph.p_filesz)) {
                pmm_free_pages(phys, pages);
                pxe_release_r0_image(proc);
                kfree(proc);
                return NULL;
            }
        }

        proc->r0_seg_vbase[seg_idx] = load_bias + rel_start;
        proc->r0_seg_phys[seg_idx]  = phys;
        proc->r0_seg_pages[seg_idx] = pages;
        proc->mem_pages_used       += pages;
        seg_pte_flags[seg_idx]      = ph.p_flags;
        seg_idx++;
    }

    if (seg_idx == 0 ||
        !pxe_apply_elf_relocations_stream(eh, st, elf_base, elf_size,
                                          chunk_buf, chunk_cap,
                                          load_bias, proc, true)) {
        pxe_release_r0_image(proc);
        kfree(proc);
        return NULL;
    }

    /* Enforce strict W^X PTEs in kernel PML4 */
    pagetable_t kpml4 = vmm_get_kernel_pml4();
    for (int s = 0; s < seg_idx; s++) {
        uint64_t pte = PTE_PRESENT;
        if (seg_pte_flags[s] & PXE_PF_X) {
            /* R-X code segment */
            pte = PTE_PRESENT;
        } else if (seg_pte_flags[s] & PXE_PF_W) {
            /* RW- data/bss/got segment */
            pte = PTE_PRESENT | PTE_WRITABLE | PTE_NX;
        } else {
            /* R-- rodata segment */
            pte = PTE_PRESENT | PTE_NX;
        }
        for (size_t pg = 0; pg < proc->r0_seg_pages[s]; pg++) {
            if (!vmm_map_page(kpml4,
                              proc->r0_seg_vbase[s] + pg * PAGE_SIZE,
                              proc->r0_seg_phys[s] + pg * PAGE_SIZE,
                              pte)) {
                pxe_release_r0_image(proc);
                kfree(proc);
                return NULL;
            }
        }
    }

    size_t stack_pages = (hdr->stack_size > 0)
        ? ((hdr->stack_size + PAGE_SIZE - 1) / PAGE_SIZE)
        : 16;
    if (stack_pages < 8) stack_pages = 8;
    if (stack_pages > 64) stack_pages = 64;

    uint64_t entry_va = load_bias + eh->e_entry;
    process_register(proc);
    if (!process_create_r0_thread(proc, entry_va, argc, argv,
                                  (uint64_t)(uintptr_t)&g_pxe_ring0_api, stack_pages)) {
        uint32_t fpid = proc->pid;
        process_unlink(proc);
        if (fpid) process_free_task_id(fpid);
        pxe_release_r0_image(proc);
        kfree(proc);
        return NULL;
    }
    return proc;
}

int pxe_spawn_file(const char* path, int argc, const char* const* argv,
                   process_t* parent, bool bypass_r0_prompt) {
    if (!path || !path[0]) return -NEKO_ENOENT;

    vfs_stream_t st;
    if (vfs_stream_open(path, &st) != 0) {
        log_printf("[PXE ] File not found: %s\n", path);
        return -NEKO_ENOENT;
    }

    if (st.size < sizeof(pxe_header_t) || st.size > PXE_MAX_FILE_BYTES) {
        log_printf("[PXE ] Invalid PXE file size (%llu bytes): %s\n",
                   (unsigned long long)st.size, path);
        vfs_stream_close(&st);
        return -NEKO_EINVAL;
    }

    size_t file_sz = (size_t)st.size;
    pxe_header_t hdr;
    if (!pxe_stream_read_exact(&st, 0, &hdr, sizeof(hdr))) {
        vfs_stream_close(&st);
        return -NEKO_ENOENT;
    }

    if (hdr.magic != PXE_MAGIC ||
        hdr.abi_version != PXE_ABI_VERSION_1_0 ||
        hdr.arch != PXE_ARCH_X86_64 ||
        hdr.header_size < sizeof(pxe_header_t) ||
        (hdr.exec_ring != PXE_RING_3 && hdr.exec_ring != PXE_RING_0)) {
        log_printf("[PXE ] Invalid PXE header in %s\n", path);
        vfs_stream_close(&st);
        return -NEKO_EINVAL;
    }

    if ((uint64_t)hdr.elf_offset + (uint64_t)hdr.elf_size < (uint64_t)hdr.elf_offset ||
        (uint64_t)hdr.elf_offset + (uint64_t)hdr.elf_size > file_sz ||
        hdr.elf_size < sizeof(pxe_elf64_ehdr_t)) {
        log_printf("[PXE ] Invalid ELF payload bounds in %s\n", path);
        vfs_stream_close(&st);
        return -NEKO_EINVAL;
    }

    phys_addr_t chunk_phys = pmm_alloc_pages(PXE_STREAM_CHUNK_PAGES);
    if (!chunk_phys) {
        vfs_stream_close(&st);
        return -NEKO_ENOMEM;
    }
    uint8_t* chunk_buf = (uint8_t*)phys_to_virt(chunk_phys);

    uint32_t calc_crc = 0;
    if (!pxe_compute_stream_crc32(&st, file_sz, chunk_buf, PXE_STREAM_CHUNK_BYTES, &calc_crc)) {
        pmm_free_pages(chunk_phys, PXE_STREAM_CHUNK_PAGES);
        vfs_stream_close(&st);
        return -NEKO_ENOENT;
    }
    if (calc_crc != hdr.checksum_crc32) {
        log_printf("[PXE ] CRC32 mismatch in %s (expected 0x%08x, got 0x%08x)\n",
                   path, hdr.checksum_crc32, calc_crc);
        pmm_free_pages(chunk_phys, PXE_STREAM_CHUNK_PAGES);
        vfs_stream_close(&st);
        return -NEKO_EINVAL;
    }

    /* Block INSTALL (install.pxe) in Local hard disk boot and Live Desktop modes */
    const char* base = path;
    for (const char* p = path; *p; p++) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    if ((pxe_strcasecmp(base, "install.pxe") == 0 ||
         pxe_strcasecmp(hdr.app_name, "install") == 0) &&
        !ui_install_mode_requested()) {
        log_printf("[PXE ] Refusing to launch installer '%s' outside mode=install\n", path);
        wm_notify_banner("INSTALL is disabled in Local/Live mode");
        speaker_beep();
        pmm_free_pages(chunk_phys, PXE_STREAM_CHUNK_PAGES);
        vfs_stream_close(&st);
        return -NEKO_EPERM;
    }

    /* Single-instance check: focus existing live process if already running */
    if (hdr.flags & PXE_FLAG_SINGLE_INST) {
        uint64_t irq_f = pxe_irq_save();
        process_t* existing = NULL;
        for (process_t* q = process_head(); q; q = q->next) {
            if (q->state != PROCESS_ZOMBIE && q->is_pxe &&
                (pxe_strcasecmp(q->exe_path, path) == 0 ||
                 (hdr.app_name[0] && pxe_strcasecmp(q->name, hdr.app_name) == 0))) {
                existing = q;
                break;
            }
        }
        uint32_t existing_pid = existing ? existing->pid : 0;
        pxe_irq_restore(irq_f);

        if (existing_pid != 0) {
            const char* arg1 = (argv && argc > 1) ? argv[1] : NULL;
            wm_pxe_focus_pid(existing_pid, arg1);
            pmm_free_pages(chunk_phys, PXE_STREAM_CHUNK_PAGES);
            vfs_stream_close(&st);
            return (int)existing_pid;
        }
    }

    /* Gate untrusted Ring 0 binaries behind desktop user confirmation */
    if (hdr.exec_ring == PXE_RING_0 && !bypass_r0_prompt &&
        !pxe_is_trusted_apps_path(path)) {
        const char* arg1 = (argv && argc > 1) ? argv[1] : NULL;
        pmm_free_pages(chunk_phys, PXE_STREAM_CHUNK_PAGES);
        vfs_stream_close(&st);
        wm_request_ring0_launch(path, arg1);
        return 0;
    }

    uint64_t elf_base = (uint64_t)hdr.elf_offset;
    size_t elf_sz = (size_t)hdr.elf_size;
    pxe_elf64_ehdr_t eh;
    if (!pxe_read_and_validate_elf64(&st, elf_base, elf_sz, &eh)) {
        log_printf("[PXE ] Invalid embedded ELF64 in %s\n", path);
        pmm_free_pages(chunk_phys, PXE_STREAM_CHUNK_PAGES);
        vfs_stream_close(&st);
        return -NEKO_EINVAL;
    }

    const char* def_argv[1] = { path };
    int final_argc = (argc > 0 && argv) ? argc : 1;
    const char* const* final_argv = (argc > 0 && argv) ? argv : def_argv;

    process_t* child = (hdr.exec_ring == PXE_RING_0)
        ? pxe_load_ring0_process(&hdr, &eh, &st, elf_base, elf_sz,
                                 chunk_buf, PXE_STREAM_CHUNK_BYTES,
                                 path, final_argc, final_argv, parent)
        : pxe_load_ring3_process(&hdr, &eh, &st, elf_base, elf_sz,
                                 chunk_buf, PXE_STREAM_CHUNK_BYTES,
                                 path, final_argc, final_argv, parent);

    pmm_free_pages(chunk_phys, PXE_STREAM_CHUNK_PAGES);
    vfs_stream_close(&st);
    if (!child) {
        log_printf("[PXE ] Failed to spawn %s\n", path);
        return -NEKO_ENOMEM;
    }

    log_printf("[PXE ] Spawned '%s' (PID=%u, Ring %u, path=%s)\n",
               child->name, child->pid, (unsigned int)child->exec_ring, path);
    return (int)child->pid;
}

static bool pxe_try_apps_candidate(char drv, const char* filename, char* out_path, int out_size) {
    if (drv < 'A' || drv > 'Z' || !filename || !*filename || !out_path) return false;
    int flen = (int)strlen(filename);
    if (8 + flen + 1 > out_size) return false;
    out_path[0] = drv;
    out_path[1] = ':';
    out_path[2] = '\\';
    out_path[3] = 'A';
    out_path[4] = 'P';
    out_path[5] = 'P';
    out_path[6] = 'S';
    out_path[7] = '\\';
    memcpy(out_path + 8, filename, (size_t)flen + 1);

    vfs_stream_t stream;
    if (vfs_stream_open(out_path, &stream) == 0) {
        vfs_stream_close(&stream);
        return true;
    }
    return false;
}

bool pxe_resolve_builtin_app_path(const char* filename, char* out_path, int out_size) {
    if (!filename || !*filename || !out_path || out_size < 16) return false;

    char sys_drv = settings_get_system_drive();
    char cd_drv  = vfs_get_boot_cdrom_letter();
    bool local_mode = (settings_get_boot_mode() == SETTINGS_BOOT_LOCAL);

    if (local_mode) {
        if (sys_drv && pxe_try_apps_candidate(sys_drv, filename, out_path, out_size)) {
            return true;
        }
        if (cd_drv && cd_drv != sys_drv &&
            pxe_try_apps_candidate(cd_drv, filename, out_path, out_size)) {
            return true;
        }
        for (char d = 'C'; d <= 'Z'; d++) {
            if (d == sys_drv || d == cd_drv) continue;
            vfs_drive_t* drv = vfs_get_drive(d);
            if (!drv || !drv->present || !drv->mounted) continue;
            if (drv->drv_type != VFS_DRV_CDROM && drv->drv_type != VFS_DRV_USB) continue;
            if (pxe_try_apps_candidate(d, filename, out_path, out_size)) {
                return true;
            }
        }
    } else {
        if (cd_drv && pxe_try_apps_candidate(cd_drv, filename, out_path, out_size)) {
            return true;
        }
        for (char d = 'C'; d <= 'Z'; d++) {
            if (d == sys_drv || d == cd_drv) continue;
            vfs_drive_t* drv = vfs_get_drive(d);
            if (!drv || !drv->present || !drv->mounted) continue;
            if (drv->drv_type != VFS_DRV_CDROM && drv->drv_type != VFS_DRV_USB) continue;
            if (pxe_try_apps_candidate(d, filename, out_path, out_size)) {
                return true;
            }
        }
        if (sys_drv && sys_drv != cd_drv &&
            pxe_try_apps_candidate(sys_drv, filename, out_path, out_size)) {
            return true;
        }
    }
    for (char d = 'C'; d <= 'Z'; d++) {
        if (d == sys_drv || d == cd_drv) continue;
        if (pxe_try_apps_candidate(d, filename, out_path, out_size)) {
            return true;
        }
    }
    out_path[0] = '\0';
    return false;
}

bool pxe_load_builtin_icon16(const char* filename, uint8_t out_icon[16][16]) {
    if (!filename || !*filename || !out_icon) return false;
    char path[96];
    if (!pxe_resolve_builtin_app_path(filename, path, (int)sizeof(path))) return false;
    return pxe_load_icon16_path(path, out_icon);
}

bool pxe_load_icon16_path(const char* path, uint8_t out_icon[16][16]) {
    if (!path || !*path || !out_icon) return false;
    vfs_stream_t stream;
    if (vfs_stream_open(path, &stream) != 0) return false;

    pxe_header_t hdr;
    int hn = vfs_stream_read(&stream, &hdr, sizeof(hdr));
    if (hn != (int)sizeof(hdr) || hdr.magic != PXE_MAGIC ||
        hdr.rsrc_size < sizeof(pxe_resource_t) || hdr.rsrc_offset < sizeof(hdr)) {
        vfs_stream_close(&stream);
        return false;
    }

    if (vfs_stream_seek(&stream, (uint64_t)hdr.rsrc_offset) != 0) {
        vfs_stream_close(&stream);
        return false;
    }

    pxe_resource_t rsrc;
    int rn = vfs_stream_read(&stream, &rsrc, sizeof(rsrc));
    vfs_stream_close(&stream);
    if (rn != (int)sizeof(rsrc)) return false;

    bool has_pixel = false;
    for (int i = 0; i < 256; i++) {
        if (rsrc.icon_16x16[i] != 255u) {
            has_pixel = true;
            break;
        }
    }
    if (!has_pixel) return false;

    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            out_icon[y][x] = rsrc.icon_16x16[y * 16 + x];
        }
    }
    return true;
}

int pxe_launch_builtin_app(const char* filename, const char* arg1, bool bypass_r0_prompt) {
    char path[96];
    if (!pxe_resolve_builtin_app_path(filename, path, (int)sizeof(path))) {
        log_printf("[PXE ] Built-in app not found: %s\n", filename ? filename : "(null)");
        wm_notify_banner("App not found in APPS\\");
        return -1;
    }

    const char* argv[2];
    argv[0] = path;
    argv[1] = (arg1 && arg1[0]) ? arg1 : NULL;
    int argc = (arg1 && arg1[0]) ? 2 : 1;
    int pid = pxe_spawn_file(path, argc, argv, NULL, bypass_r0_prompt);
    if (pid < 0) {
        wm_notify_banner("Failed to launch app");
        return pid;
    }
    return pid;
}

int pxe_ui_launch_from_path(const char* path, const char* arg1) {
    if (!path || !path[0]) return -1;

    vfs_stream_t stream;
    if (vfs_stream_open(path, &stream) != 0) {
        wm_notify_banner("Cannot open PXE");
        return -1;
    }
    pxe_header_t hdr;
    int n = vfs_stream_read(&stream, &hdr, sizeof(hdr));
    vfs_stream_close(&stream);
    if (n != (int)sizeof(hdr) || hdr.magic != PXE_MAGIC) {
        wm_notify_banner("Invalid PXE file");
        return -1;
    }

    const char* argv[2];
    argv[0] = path;
    argv[1] = (arg1 && arg1[0]) ? arg1 : NULL;
    int argc = (arg1 && arg1[0]) ? 2 : 1;
    int pid = pxe_spawn_file(path, argc, argv, NULL, false);
    if (pid < 0) {
        wm_notify_banner("PXE launch failed");
    }
    return pid;
}
