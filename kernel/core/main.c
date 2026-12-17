#include "limine.h"
#include "version.h"
#include "log.h"
#include "cpu.h"
#include "mm.h"
#include "boot_framebuffer.h"
#include "port.h"
#include "speaker.h"
#include "gdt.h"
#include "idt.h"
#include "percpu.h"
#include "smp.h"
#include "pmm.h"
#include "vmm.h"
#include "heap.h"
#include "acpi.h"
#include "apic.h"
#include "dma.h"
#include "panic.h"
#include "fpu.h"
#include "scheduler.h"
#include "process.h"
#include "ipc.h"
#include "syscall.h"
#include "device.h"
#include "pci.h"
#include "input.h"
#include "mouse.h"
#include "usb_core.h"
#include "usb_hid.h"
#include "storage.h"
#include "part.h"
#include "vfs.h"
#include "pdv.h"
#include "pxe.h"
#include "net.h"
#include "neko_time.h"
#include "sntp.h"
#include "p5_test.h"
#include "splash.h"
#include "ui_compat.h"
#include "settings.h"
#include "wm.h"
#include "font.h"
#include "ime.h"
#include "power.h"
#include "random.h"
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

// Global HHDM and memory limits
hhdm_info_t g_hhdm = {0};

// Boot splash mode: false = macOS-style minimal boot screen; true = Classic verbose badge
bool g_verbose_boot = false;
static bool g_acpi_fault_test = false;
bool g_net_smoke_requested;
bool g_acpi_shutdown_test_requested = false;

// --- Limine Protocol Requests (v8.x Standard) ---

__attribute__((used, section(".limine_requests_start_marker")))
static volatile LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests")))
static volatile LIMINE_BASE_REVISION(3);

__attribute__((used, section(".limine_requests")))
volatile struct limine_stack_size_request stack_size_request = {
    .id = LIMINE_STACK_SIZE_REQUEST,
    .revision = 0,
    .stack_size = 65536
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST,
    .revision = 1
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_kernel_address_request kernel_address_request = {
    .id = LIMINE_KERNEL_ADDRESS_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_kernel_file_request kernel_file_request = {
    .id = LIMINE_KERNEL_FILE_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_rsdp_request rsdp_request = {
    .id = LIMINE_RSDP_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_smp_request smp_request = {
    .id = LIMINE_SMP_REQUEST,
    .revision = 0,
    .flags = LIMINE_SMP_X2APIC
};

__attribute__((used, section(".limine_requests_end_marker")))
static volatile LIMINE_REQUESTS_END_MARKER;

// --- Helper Functions ---

static bool cmdline_contains(const char* needle) {
    if (!kernel_file_request.response ||
        !kernel_file_request.response->kernel_file ||
        !kernel_file_request.response->kernel_file->cmdline ||
        !needle) {
        return false;
    }
    const char* haystack = kernel_file_request.response->kernel_file->cmdline;
    size_t nlen = strlen(needle);
    for (size_t i = 0; haystack[i]; i++) {
        if (strncmp(haystack + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static void parse_memory_map(void) {
    if (!memmap_request.response) {
        log_printf("[MM WARN] Limine memmap response not provided!\n");
        return;
    }

    uint64_t entry_count = memmap_request.response->entry_count;
    struct limine_memmap_entry** entries = memmap_request.response->entries;

    uint64_t max_phys = 0;
    uint64_t usable_bytes = 0;
    uint64_t high_ram_bytes = 0;

    log_printf("[MM] Limine MemMap provided %llu entries:\n", entry_count);
    for (uint64_t i = 0; i < entry_count; i++) {
        struct limine_memmap_entry* e = entries[i];
        uint64_t base = e->base;
        uint64_t length = e->length;
        uint64_t end = base + length;

        if (end > max_phys) {
            max_phys = end;
        }

        bool is_ram = false;
        const char* type_str = "UNKNOWN";
        switch (e->type) {
            case LIMINE_MEMMAP_USABLE:
                type_str = "USABLE";
                usable_bytes += length;
                is_ram = true;
                break;
            case LIMINE_MEMMAP_RESERVED:
                type_str = "RESERVED";
                break;
            case LIMINE_MEMMAP_ACPI_RECLAIMABLE:
                type_str = "ACPI_RECLAIMABLE";
                is_ram = true;
                break;
            case LIMINE_MEMMAP_ACPI_NVS:
                type_str = "ACPI_NVS";
                is_ram = true;
                break;
            case LIMINE_MEMMAP_BAD_MEMORY:
                type_str = "BAD_MEMORY";
                break;
            case LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE:
                type_str = "BOOTLOADER_RECLAIMABLE";
                is_ram = true;
                break;
            case LIMINE_MEMMAP_KERNEL_AND_MODULES:
                type_str = "KERNEL_AND_MODULES";
                is_ram = true;
                break;
            case LIMINE_MEMMAP_FRAMEBUFFER:
                type_str = "FRAMEBUFFER";
                break;
        }

        if (is_ram && end > 0x100000ULL) {
            uint64_t high_start = (base < 0x100000ULL) ? 0x100000ULL : base;
            high_ram_bytes += (end - high_start);
        }

        if (i < 16) {
            log_printf("  [0x%016llx - 0x%016llx] (size: %llu KB) -> %s\n",
                       base, end, length / 1024, type_str);
        }
    }

    if (max_phys < 0x100000000ULL) {
        max_phys = 0x100000000ULL;
    }

    uint64_t total_ram_bytes = 0x100000ULL + high_ram_bytes;
    if (total_ram_bytes < usable_bytes) {
        total_ram_bytes = usable_bytes;
    }

    g_hhdm.physical_memory_limit = max_phys;
    g_hhdm.total_usable_bytes = usable_bytes;
    g_hhdm.total_memory_bytes = total_ram_bytes;

    log_printf("[MM] Physical Memory Limit: 0x%llx (%llu MB), Installed RAM: %llu MB, Usable RAM: %llu MB\n",
               g_hhdm.physical_memory_limit, g_hhdm.physical_memory_limit / (1024 * 1024),
               (total_ram_bytes + 0x7FFFFULL) / (1024 * 1024),
               usable_bytes / (1024 * 1024));
}

// Global UI interaction bounds
static int g_btn_x = 0, g_btn_y = 0, g_btn_w = 90, g_btn_h = 24;
static int g_bar_x = 0, g_bar_y = 0, g_bar_w = 0, g_bar_h = 16;

extern const uint8_t _binary_bin_init_elf_start[];
extern const uint8_t _binary_bin_init_elf_end[];

static void draw_button(int x, int y, int w, int h, bool pressed) {
    uint32_t c_white = boot_framebuffer_make_color(255, 255, 255);
    uint32_t c_gray  = boot_framebuffer_make_color(192, 192, 192);
    uint32_t c_black = boot_framebuffer_make_color(0, 0, 0);

    boot_framebuffer_fill_rect(x, y, w, h, c_gray);
    if (!pressed) {
        boot_framebuffer_fill_rect(x, y, w, 2, c_white);
        boot_framebuffer_fill_rect(x, y, 2, h, c_white);
        boot_framebuffer_fill_rect(x + w - 2, y, 2, h, c_black);
        boot_framebuffer_fill_rect(x, y + h - 2, w, 2, c_black);
        boot_framebuffer_draw_string(x + 18, y + 4, "[ OK ]", c_black, c_gray);
    } else {
        boot_framebuffer_fill_rect(x, y, w, 2, c_black);
        boot_framebuffer_fill_rect(x, y, 2, h, c_black);
        boot_framebuffer_fill_rect(x + w - 2, y, 2, h, c_white);
        boot_framebuffer_fill_rect(x, y + h - 2, w, 2, c_white);
        boot_framebuffer_draw_string(x + 19, y + 5, "[ OK ]", c_black, c_gray);
    }
}

// Draw animated 45-degree diagonal striped Barber-Pole progress bar (Classic Mac / Win3.1 style)
static void draw_barber_pole(int x, int y, int w, int h, int frame) {
    if (!g_main_surface.framebuffer_virt || w <= 0 || h <= 0) return;

    uint32_t c_white  = boot_framebuffer_make_color(255, 255, 255);
    uint32_t c_dgray  = boot_framebuffer_make_color(128, 128, 128);
    uint32_t c_stripe = boot_framebuffer_make_color(0, 0, 160); // Classic Navy Blue

    // 1-pixel Inset 3D border
    boot_framebuffer_fill_rect(x, y, w, 1, c_dgray);
    boot_framebuffer_fill_rect(x, y, 1, h, c_dgray);
    boot_framebuffer_fill_rect(x, y + h - 1, w, 1, c_white);
    boot_framebuffer_fill_rect(x + w - 1, y, 1, h, c_white);

    int inner_x = x + 1;
    int inner_y = y + 1;
    int inner_w = w - 2;
    int inner_h = h - 2;

    for (int cy = inner_y; cy < inner_y + inner_h; cy++) {
        for (int cx = 0; cx < inner_w; cx++) {
            int pattern = (cx + (cy - inner_y) + frame) % 16;
            uint32_t color = (pattern < 8) ? c_stripe : c_white;
            boot_framebuffer_putpixel(inner_x + cx, cy, color);
        }
    }
}

// Render real-time bring-up progress badge at screen bottom
static void boot_progress_notify(const char* step_msg) {
    if (!g_main_surface.framebuffer_virt) return;

    if (g_verbose_boot) {
        // Classic Diagnostic Boot: Render step badge at bottom of 50% checkerboard screen
        uint32_t c_white = boot_framebuffer_make_color(255, 255, 255);
        uint32_t c_dgray = boot_framebuffer_make_color(128, 128, 128);
        uint32_t c_blue  = boot_framebuffer_make_color(0, 0, 128);

        int badge_w = 480;
        int badge_h = 24;
        int badge_x = (int)(g_main_surface.width - badge_w) / 2;
        int badge_y = (int)g_main_surface.height - 36;
        if (badge_y < 10) badge_y = 10;

        boot_framebuffer_fill_rect(badge_x, badge_y, badge_w, badge_h, c_white);
        boot_framebuffer_fill_rect(badge_x, badge_y, badge_w, 1, c_dgray);
        boot_framebuffer_fill_rect(badge_x, badge_y, 1, badge_h, c_dgray);
        boot_framebuffer_draw_string(badge_x + 12, badge_y + 4, step_msg, c_blue, c_white);
        boot_framebuffer_flush();
    } else {
        // macOS-style Boot Mode: Advance minimal capsule progress bar
        (void)step_msg;
        boot_screen_tick();
    }
}

// Draw a classic Windows 3.1 / Mac OS 9 style 3D modal window
static void __attribute__((unused)) draw_welcome_window(void) {
    if (!g_main_surface.framebuffer_virt) return;

    int win_w = 560;
    int win_h = 360;
    int win_x = (int)(g_main_surface.width - win_w) / 2;
    int win_y = (int)(g_main_surface.height - win_h) / 2;

    uint32_t c_white = boot_framebuffer_make_color(255, 255, 255);
    uint32_t c_gray  = boot_framebuffer_make_color(192, 192, 192);
    uint32_t c_dgray = boot_framebuffer_make_color(128, 128, 128);
    uint32_t c_black = boot_framebuffer_make_color(0, 0, 0);
    uint32_t c_title = boot_framebuffer_make_color(0, 0, 128);       // Classic Win3.1 Navy Blue
    uint32_t c_green = boot_framebuffer_make_color(0, 128, 0);

    // 1. Drop shadow (Mac/Win3.1 style)
    boot_framebuffer_fill_rect(win_x + 6, win_y + 6, win_w, win_h, c_dgray);

    // 2. Window Body
    boot_framebuffer_fill_rect(win_x, win_y, win_w, win_h, c_gray);

    // 3. 3D Outer Bevel
    // Top & Left white highlight
    boot_framebuffer_fill_rect(win_x, win_y, win_w, 2, c_white);
    boot_framebuffer_fill_rect(win_x, win_y, 2, win_h, c_white);
    // Bottom & Right dark border
    boot_framebuffer_fill_rect(win_x + win_w - 2, win_y, 2, win_h, c_black);
    boot_framebuffer_fill_rect(win_x, win_y + win_h - 2, win_w, 2, c_black);

    // 4. Title Bar
    int title_h = 24;
    boot_framebuffer_fill_rect(win_x + 4, win_y + 4, win_w - 8, title_h, c_title);
    boot_framebuffer_draw_string(win_x + 12, win_y + 8, OS_FULL_STRING, c_white, c_title);

    // 5. Content text lines
    int text_x = win_x + 20;
    int text_y = win_y + 36;

    boot_framebuffer_draw_string(text_x, text_y, "Pixel Neko OS 64-Bit Core Bring-up (P4b Complete)", c_title, c_gray);
    text_y += 20;
    boot_framebuffer_draw_string(text_x, text_y, "Architecture: AMD64, Ring 0 / Ring 3, IST1 #DF, IST2 NMI", c_black, c_gray);
    text_y += 18;

    // CPU Info
    boot_framebuffer_draw_string(text_x, text_y, "CPU Detected: ", c_black, c_gray);
    boot_framebuffer_draw_string(text_x + 104, text_y, g_cpu_info.vendor, c_green, c_gray);
    boot_framebuffer_draw_string(text_x + 210, text_y, cpu_model_string, c_black, c_gray);
    text_y += 18;

    // Memory Info
    uint64_t ram_mb = (pmm_get_total_page_count() * 4096) / (1024 * 1024);
    uint64_t free_mb = (pmm_get_free_page_count() * 4096) / (1024 * 1024);
    char mem_str[64];
    int m_pos = 0;
    uint64_t temp = ram_mb;
    if (temp == 0) mem_str[m_pos++] = '0';
    char digits[16];
    int d_cnt = 0;
    while (temp > 0) {
        digits[d_cnt++] = '0' + (temp % 10);
        temp /= 10;
    }
    while (d_cnt > 0) mem_str[m_pos++] = digits[--d_cnt];
    mem_str[m_pos++] = ' ';
    mem_str[m_pos++] = 'M';
    mem_str[m_pos++] = 'B';
    mem_str[m_pos++] = ' ';
    mem_str[m_pos++] = '(';
    temp = free_mb;
    if (temp == 0) mem_str[m_pos++] = '0';
    d_cnt = 0;
    while (temp > 0) {
        digits[d_cnt++] = '0' + (temp % 10);
        temp /= 10;
    }
    while (d_cnt > 0) mem_str[m_pos++] = digits[--d_cnt];
    mem_str[m_pos++] = ' ';
    mem_str[m_pos++] = 'M';
    mem_str[m_pos++] = 'B';
    mem_str[m_pos++] = ' ';
    mem_str[m_pos++] = 'F';
    mem_str[m_pos++] = 'r';
    mem_str[m_pos++] = 'e';
    mem_str[m_pos++] = 'e';
    mem_str[m_pos++] = ')';
    mem_str[m_pos] = '\0';

    boot_framebuffer_draw_string(text_x, text_y, "PMM Memory  : ", c_black, c_gray);
    boot_framebuffer_draw_string(text_x + 104, text_y, mem_str, c_black, c_gray);
    text_y += 18;

    // VMM & Graphics Info
    boot_framebuffer_draw_string(text_x, text_y, "VMM / Video : 4-Level Paging, PAT Write-Combining Active", c_black, c_gray);
    text_y += 18;

    // ACPI & APIC Info
    boot_framebuffer_draw_string(text_x, text_y, "Interrupts  : Modern APIC (LAPIC Timer Vector 32, IOAPIC Active)", c_black, c_gray);
    text_y += 18;

    // DMA Info
    boot_framebuffer_draw_string(text_x, text_y, "P4b USB     : UHCI/OHCI/EHCI/xHCI, Hub, HID Hotplug", c_black, c_gray);
    text_y += 22;

    // Status Banner
    boot_framebuffer_fill_rect(text_x, text_y, win_w - 40, 26, c_white);
    boot_framebuffer_fill_rect(text_x, text_y, win_w - 40, 1, c_dgray);
    boot_framebuffer_fill_rect(text_x, text_y, 1, 26, c_dgray);
    boot_framebuffer_draw_string(text_x + 8, text_y + 5, "[OK] P4b Full-Stack USB Subsystem Operational!", c_green, c_white);
    text_y += 34;

    // Barber-Pole Progress Bar
    g_bar_x = text_x;
    g_bar_y = text_y;
    g_bar_w = win_w - 40;
    g_bar_h = 16;
    draw_barber_pole(g_bar_x, g_bar_y, g_bar_w, g_bar_h, 0);
    text_y += 22;

    // Hint text
    boot_framebuffer_draw_string(text_x, text_y, "Launching PID 1 ELF process and IPC echo service...", c_dgray, c_gray);

    // Button
    g_btn_w = 90;
    g_btn_h = 24;
    g_btn_x = win_x + (win_w - g_btn_w) / 2;
    g_btn_y = win_y + win_h - 32;
    draw_button(g_btn_x, g_btn_y, g_btn_w, g_btn_h, false);
}

/* Minimum system RAM admission gate: 256 MB class hardware (Core 2 / DDR2+).
 * Allow modest BIOS/ACPI/MMIO reservation below 256 MiB on real 256 MB DIMMs
 * and `qemu -m 256M`, while hard-rejecting any < 256 MB configuration. */
#define MIN_BOOT_INSTALLED_RAM_BYTES (240ULL * 1024ULL * 1024ULL)
#define MIN_BOOT_USABLE_RAM_BYTES    (224ULL * 1024ULL * 1024ULL)

static void ram_append_str(char* dst, size_t cap, size_t* pos, const char* s) {
    if (!dst || !pos || !s) return;
    while (*s && *pos + 1 < cap) {
        dst[(*pos)++] = *s++;
    }
    if (*pos < cap) dst[*pos] = '\0';
}

static void ram_append_u64(char* dst, size_t cap, size_t* pos, uint64_t val) {
    char tmp[24];
    int n = 0;
    if (val == 0) {
        tmp[n++] = '0';
    } else {
        while (val > 0 && n < 23) {
            tmp[n++] = (char)('0' + (val % 10ULL));
            val /= 10ULL;
        }
    }
    while (n > 0 && *pos + 1 < cap) {
        dst[(*pos)++] = tmp[--n];
    }
    if (*pos < cap) dst[*pos] = '\0';
}

static void enforce_minimum_ram_or_halt(void) {
    if (g_hhdm.total_memory_bytes >= MIN_BOOT_INSTALLED_RAM_BYTES &&
        g_hhdm.total_usable_bytes >= MIN_BOOT_USABLE_RAM_BYTES) {
        return;
    }

    uint64_t inst_mb = (g_hhdm.total_memory_bytes + 0x7FFFFULL) / (1024ULL * 1024ULL);
    uint64_t usable_mb = g_hhdm.total_usable_bytes / (1024ULL * 1024ULL);

    log_printf("[FATAL] Insufficient system memory: %llu MB installed (%llu MB usable).\n",
               (unsigned long long)inst_mb, (unsigned long long)usable_mb);
    log_printf("[FATAL] Pixel Neko OS requires at least 256 MB RAM. Boot refused.\n");

    if (g_main_surface.framebuffer_virt && g_main_surface.width >= 320 && g_main_surface.height >= 200) {
        uint32_t c_bg     = boot_framebuffer_make_color(24, 28, 36);
        uint32_t c_box    = boot_framebuffer_make_color(224, 224, 224);
        uint32_t c_hdr    = boot_framebuffer_make_color(168, 28, 28);
        uint32_t c_white  = boot_framebuffer_make_color(255, 255, 255);
        uint32_t c_black  = boot_framebuffer_make_color(0, 0, 0);
        uint32_t c_dgray  = boot_framebuffer_make_color(80, 80, 80);

        boot_framebuffer_fill_rect(0, 0, (int)g_main_surface.width, (int)g_main_surface.height, c_bg);

        int box_w = 500;
        int box_h = 176;
        if (box_w > (int)g_main_surface.width - 24) box_w = (int)g_main_surface.width - 24;
        int bx = ((int)g_main_surface.width - box_w) / 2;
        int by = ((int)g_main_surface.height - box_h) / 2;

        boot_framebuffer_fill_rect(bx, by, box_w, box_h, c_box);
        boot_framebuffer_fill_rect(bx, by, box_w, 2, c_white);
        boot_framebuffer_fill_rect(bx, by, 2, box_h, c_white);
        boot_framebuffer_fill_rect(bx, by + box_h - 2, box_w, 2, c_black);
        boot_framebuffer_fill_rect(bx + box_w - 2, by, 2, box_h, c_black);

        boot_framebuffer_fill_rect(bx + 2, by + 2, box_w - 4, 28, c_hdr);
        boot_framebuffer_draw_string(bx + 14, by + 9,
                                     "BOOT REFUSED - INSUFFICIENT MEMORY", c_white, c_hdr);

        boot_framebuffer_draw_string(bx + 16, by + 46,
                                     "Pixel Neko OS requires at least 256 MB of RAM.",
                                     c_black, c_box);

        char line[96];
        size_t pos = 0;
        line[0] = '\0';
        ram_append_str(line, sizeof(line), &pos, "Detected: ");
        ram_append_u64(line, sizeof(line), &pos, inst_mb);
        ram_append_str(line, sizeof(line), &pos, " MB installed (");
        ram_append_u64(line, sizeof(line), &pos, usable_mb);
        ram_append_str(line, sizeof(line), &pos, " MB usable)");
        boot_framebuffer_draw_string(bx + 16, by + 74, line, c_black, c_box);

        boot_framebuffer_draw_string(bx + 16, by + 106,
                                     "Minimum requirement: 256 MB RAM (Core 2 / DDR2+).",
                                     c_dgray, c_box);
        boot_framebuffer_draw_string(bx + 16, by + 136,
                                     "System halted. Please power off or upgrade RAM.",
                                     c_hdr, c_box);
        boot_framebuffer_flush();
    }

    __asm__ volatile ("cli");
    for (;;) {
        __asm__ volatile ("hlt");
    }
}

// --- 64-Bit Kernel Main Entry Point ---

void kmain(void) {
    // 1. Initialize serial port logger (COM1 @ 0x3F8)
    log_init();
    log_set_full_mode(cmdline_contains("log_full=1"));

    if (cmdline_contains("verbose_boot=1") || cmdline_contains("boot_splash=classic")) {
        g_verbose_boot = true;
    }
    if (cmdline_contains("mode=install")) {
        ui_compat_set_install_mode(true);
        settings_set_boot_mode(SETTINGS_BOOT_INSTALLER);
    } else if (cmdline_contains("mode=local")) {
        settings_set_boot_mode(SETTINGS_BOOT_LOCAL);
    } else {
        settings_set_boot_mode(SETTINGS_BOOT_LIVE);
    }
    g_acpi_shutdown_test_requested = cmdline_contains("shutdown_test=1");
    g_net_smoke_requested = cmdline_contains("net_smoke=1");
    g_acpi_fault_test = cmdline_contains("acpi_selftest=1") ||
                        g_acpi_shutdown_test_requested;
    acpi_set_uacpi_enabled(!cmdline_contains("disable_uacpi=1"));

    log_printf("\n");
    log_printf("============================================================\n");
    log_printf("  Pixel Neko OS 64-Bit Kernel (Darwin %s)\n", OS_BUILD);
    log_printf("  Codename: %s | Baseline Train: %s\n", OS_CODENAME, OS_TRAIN);
    log_printf("============================================================\n");

    // 2. Validate Limine Base Revision
    if (!LIMINE_BASE_REVISION_SUPPORTED) {
        log_printf("[FATAL] Limine base revision 3 is NOT supported by bootloader!\n");
        for (;;) { __asm__ volatile ("pause"); }
    }
    log_printf("[BOOT] Limine Base Revision 3 handshake verified.\n");
    if (log_is_full_mode()) {
        log_printf("[LOG  ] Full diagnostic logging mode enabled (log_full=1).\n");
    }

    // 3. CPUID Feature Detection & Mandatory Feature Verification
    if (!cpu_detect_and_verify()) {
        log_printf("[FATAL] CPU failed mandatory admission check! Halting system.\n");
        for (;;) { __asm__ volatile ("pause"); }
    }
    log_printf("[CPU] All mandatory 64-bit features verified (LM, NX, APIC, SYSCALL, SSE2).\n");

    // 4. Extract HHDM Offset
    if (hhdm_request.response) {
        g_hhdm.hhdm_offset = hhdm_request.response->offset;
        log_printf("[MM] Limine HHDM Base Offset: 0x%016llx\n", g_hhdm.hhdm_offset);
    } else {
        log_printf("[FATAL] Limine HHDM response missing!\n");
        for (;;) { __asm__ volatile ("pause"); }
    }

    // 5. Parse Memory Map
    parse_memory_map();

    // 6. P2.3: Initialize 64-bit GDT, Per-CPU TSS, IST1/IST2 stacks, and BSP GS_BASE
    gdt_init();
    per_cpu_init_bsp();

    // 7. P2.4: Initialize 64-bit IDT (256 vectors, CPU exception stubs, Mac Bomb Panic)
    idt_init();

    // 8. P2.1: Initialize 64-bit Physical Memory Manager (Bitmap Allocator > 4GB)
    pmm_init();

    // 9. P2.2: Initialize 64-bit Virtual Memory Manager (4-Level Paging, PAT Write-Combining)
    vmm_init();

    // 10. Initialize Boot Framebuffer early so any fatal error/panic is immediately visible on screen!
    if (framebuffer_request.response && framebuffer_request.response->framebuffer_count > 0) {
        struct limine_framebuffer* fb = framebuffer_request.response->framebuffers[0];
        if (boot_framebuffer_init(fb)) {
            // Accelerate Boot Framebuffer writes with PAT Write-Combining (WC)
            if (!vmm_remap_framebuffer_wc()) {
                log_printf("[BOOT WARN] Dedicated WC framebuffer mapping unavailable; using Limine mapping.\n");
            }

            if (g_verbose_boot) {
                // Classic Diagnostic Boot: Draw classic Mac OS 50% checkerboard background early
                boot_framebuffer_draw_checkerboard();
                boot_framebuffer_flush();
                boot_progress_notify("Pixel Neko OS :: Framebuffer Ready");
                log_printf("[UI] Early Boot Framebuffer active & 50%% checkerboard rendered.\n");
            } else {
                // macOS-style Boot Mode: Render pure black background, white Neko emblem & capsule progress bar
                boot_screen_macos_init();
                log_printf("[UI] macOS-style minimal boot screen active (%ux%u).\n",
                           g_main_surface.width, g_main_surface.height);
            }
        }
    } else {
        log_printf("[BOOT WARN] No graphic framebuffer returned by Limine! Running in headless serial mode.\n");
    }

    // 10b. Hard minimum RAM gate (>= 256 MB class hardware required)
    enforce_minimum_ram_or_halt();

    // 11. P2.2: Initialize Kernel Heap
    boot_progress_notify("Pixel Neko OS :: [11/23] Initializing Heap...");
    kheap_init();
    random_init();
    log_printf("[RAND] CSPRNG initialized (hardware source: %s)\n",
               random_has_hardware_source() ? "RDRAND/RDSEED" : "TSC/APIC jitter");

    // 12. P2.5: Initialize ACPI Subsystem (RSDP, RSDT/XSDT, MADT, MCFG)
    boot_progress_notify("Pixel Neko OS :: [12/23] Parsing ACPI Tables...");
    acpi_init();
    if (g_acpi_fault_test && !acpi_run_gas_self_test()) {
        log_printf("[ACPI TEST] FADT GAS self-test FAILED\n");
    }

    // 13. P2.6: Initialize Modern Interrupt Subsystem (IMCR, Mask 8259, Local APIC, IOAPIC)
    boot_progress_notify("Pixel Neko OS :: [13/23] Configuring APIC & Interrupts...");
    apic_init();

    // 14. P2.7: Initialize Unified 64-bit DMA Subsystem (ZONE_DMA / DMA32 / NORMAL)
    boot_progress_notify("Pixel Neko OS :: [14/23] Initializing DMA Subsystem...");
    dma_init();

    // 15. P4a.1/P4a.2: Build the bus/device/driver tree and enumerate PCIe
    boot_progress_notify("Pixel Neko OS :: [15/23] Enumerating PCI Bus...");
    device_model_init();
    bus_register("root", BUS_TYPE_ROOT);
    pci_scan_all();

    // 16. P4b: Probe the full USB host-controller matrix and release BIOS/SMM legacy ownership
    // before initializing PS/2, so USB legacy handoff cannot reset the 8042 controller state.
    boot_progress_notify("Pixel Neko OS :: [16/23] Initializing USB Controllers...");
    input_manager_init();
    blkdev_init();
    boot_screen_tick();
    usb_init();
    for (int retry = 0; retry < 4; retry++) {
        usb_poll();
        usb_poll_hid_only();
        usb_delay_ms(25);
    }
    boot_screen_tick();
    log_printf("[P4B] USB controllers=%u devices=%u summary=%s HID(K=%d M=%d)\n",
               usb_get_hci_count(), usb_get_device_count(),
               usb_host_controller_summary(),
               usb_hid_keyboard_count(), usb_hid_mouse_count());

    // 17. P4a.3: Probe PS/2 fallback devices after USB legacy handoff completes
    boot_progress_notify("Pixel Neko OS :: [17/23] Probing PS/2 & Input Devices...");
    ps2_input_init();
    int bound_drivers = driver_probe_all();
    device_tree_dump();
    log_printf("[P4A] PCI backend=%s, device(s)=%d, input drivers bound=%d.\n",
               pci_get_backend_name(), pci_get_device_count(), bound_drivers);

    /* Initialize the network core early; drivers/config load after VFS/Settings. */
    if (!ui_install_mode_requested()) {
        net_core_init();
    } else {
        log_printf("[NET ] Installer mode: skipping network driver init.\n");
    }

    boot_progress_notify("Pixel Neko OS :: [18/23] Probing Storage & Volumes...");
    storage_init();
    boot_screen_tick();
    vfs_init();
    boot_screen_tick();
    (void)p5_run_storage_self_test();
    boot_screen_tick();
    log_printf("[P5 ] Storage block devices=%d partitions=%d\n",
               blkdev_count(), g_partition_count);
    settings_init();
    {
        /* Phase A4: seed the kernel UTC clock from the CMOS RTC (UTC). */
        pxe_rtc_time_t rtc;
        memset(&rtc, 0, sizeof(rtc));
        if (pxe_kern_get_rtc_raw(&rtc) == 0) {
            time_init(rtc.year, rtc.month, rtc.day, rtc.hour, rtc.minute, rtc.second);
        } else {
            time_init(2026, 1, 1, 0, 0, 0);
        }
    }
    font_cjk_init();
    ime_init();
    log_disk_init();
    vfs_migrate_legacy_layout();

    boot_progress_notify("Pixel Neko OS :: [18b/23] Loading Hardware Drivers (PDEVICE)...");
    (void)pdv_autoload_boot_drivers(cmdline_contains("safe_mode=1"),
                                    cmdline_contains("nopdv=1"));
    vfs_mount_initial_floppies();
    boot_screen_tick();

    /* Network drivers start after storage/VFS/settings so net.ini is available
     * before interfaces are configured. */
    if (!ui_install_mode_requested()) {
        net_boot_start();
    }

    if (g_main_surface.framebuffer_virt) {
        boot_screen_finish();
        boot_screen_stop();
        ui_compat_init();
        splash_run();
        if (!ui_install_mode_requested()) {
            (void)settings_load();
        }
    }

    // 18. Check Kernel Load Address
    if (kernel_address_request.response) {
        log_printf("[KERNEL] Phys Base: 0x%llx, Virt Base: 0x%llx\n",
                   kernel_address_request.response->physical_base,
                   kernel_address_request.response->virtual_base);
    }

    // 19. P3.2: Enable native FPU/SSE state and initialize scheduler state
    boot_progress_notify("Pixel Neko OS :: [19/23] Initializing Scheduler...");
    fpu_init();
    scheduler_init();
    process_subsystem_init();
    if (!ui_install_mode_requested()) {
        net_worker_start();
    }

    // 20. P3.3: Configure SYSCALL/SYSRET MSRs and GS-based per-CPU state
    boot_progress_notify("Pixel Neko OS :: [20/23] Configuring SYSCALL & MSRs...");
    syscall_init();

    // 21. P3.5: Create the message queue and shared-memory test objects
    boot_progress_notify("Pixel Neko OS :: [21/23] Initializing IPC Subsystem...");
    ipc_init();

    // 22. P3.1 + P2 PXE: Initialize PXE subsystem, Idle, Compositor, and User ELFs
    boot_progress_notify("Pixel Neko OS :: [22/23] Spawning User ELF Processes...");
    pxe_subsystem_init();
    if (!process_create_idle()) {
        boot_progress_notify("FATAL: Failed to create Idle thread!");
        log_printf("[P3 FATAL] Failed to create Idle thread.\n");
        for (;;) __asm__ volatile ("pause");
    }
    if (!process_create_compositor()) {
        boot_progress_notify("FATAL: Failed to create Compositor thread!");
        log_printf("[P3 FATAL] Failed to create Compositor thread.\n");
        for (;;) __asm__ volatile ("pause");
    }

    const uint8_t* user_elf = _binary_bin_init_elf_start;
    size_t user_elf_size =
        (size_t)(_binary_bin_init_elf_end - _binary_bin_init_elf_start);
    process_t* init_process =
        process_create_user(user_elf, user_elf_size, "init", "init", NULL, NULL);
    if (!init_process) {
        boot_progress_notify("FATAL: Failed to load init ELF!");
        log_printf("[P3 FATAL] Failed to load init ELF.\n");
        for (;;) __asm__ volatile ("pause");
    }

    process_t* echo_process =
        process_create_user(user_elf, user_elf_size, "ipc-echo", "init", "echo",
                            init_process);
    if (!echo_process) {
        boot_progress_notify("FATAL: Failed to load IPC echo ELF!");
        log_printf("[P3 FATAL] Failed to load IPC echo ELF.\n");
        for (;;) __asm__ volatile ("pause");
    }

    log_printf("[P3] Loaded Ring 3 processes: init PID=%u, echo PID=%u.\n",
               init_process->pid, echo_process->pid);

    if (g_main_surface.framebuffer_virt) {
        ui_desktop_start();
        if (ui_install_mode_requested()) {
            wm_installer_activate();
            log_printf("[P6 ] Graphical installer mode active.\n");
        }
        log_printf("[P6 ] Full desktop, splash and nine applications ready.\n");
    }

    log_printf("[SYSTEM] P4b milestone reached: full USB host-controller matrix active.\n");

    // 24. Bring up SMP Application Processors (APs) before entering scheduler
    smp_init();
    log_disk_flush();

    // 25. Splash no longer owns i8042; start reporting just before enabling IRQs.
    ps2_post_splash_reset();
    // Hardware IRQs are enabled by the initial IRET to the selected thread.
    scheduler_start();
}
