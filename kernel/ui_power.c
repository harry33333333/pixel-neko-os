#include "power.h"
#include "acpi.h"
#include "audio.h"
#include "fat.h"
#include "font.h"
#include "log.h"
#include "port.h"
#include "sys_sound.h"
#include "wm.h"
#include "compositor_gpu.h"

/* Global shutdown latch (see include/power.h). Latched before any audio or
 * ACPI work so the scheduler stops handing the CPU to Ring 3 / WM threads. */
volatile int g_shutting_down = 0;

/*
 * Common prologue for both power paths (Neko Crystal plan 6.4):
 *   1. latch g_shutting_down so no other thread may run or grab the audio
 *      device while we are on our way out;
 *   2. stop any playing media;
 *   3. flush every pending disk write - after this point the power path never
 *      touches storage again (the power sound plays from RAM);
 *   4. shut the disk logger down so nothing can queue new writes behind us.
 */
static void power_begin(void) {
    g_shutting_down = 1;
    __asm__ volatile("" ::: "memory");

    audio_stop();

    log_disk_flush();
    fat_flush_all();
    log_disk_shutdown();
}

void sys_reboot(void) {
    log_printf("[POWER] Preparing system reboot...\n");

    power_begin();
    sys_sound_play_power(1);

    acpi_reboot();

    for (int timeout = 0; timeout < 100000; timeout++) {
        if (!(inb(0x64) & 0x02)) break;
    }
    outb(0x64, 0xFE);
    for (;;) __asm__ volatile ("cli; hlt");
}

void sys_shutdown(void) {
    log_printf("[POWER] Preparing ACPI S5 shutdown...\n");

    power_begin();
    sys_sound_play_power(0);

    acpi_shutdown();

    /* If hardware did not power off, display the classic safe power-off screen.
     * Storage has already been flushed and shut down: draw from RAM only. */
    log_printf("[POWER] Safe shutdown fallback screen active\n");
    for (int y = 0; y < screen_h; y++) {
        for (int x = 0; x < screen_w; x++) {
            PUT_PIXEL(backbuffer, x, y, 0);
        }
    }
    const char* msg = "It is now safe to turn off your computer.";
    int len = 0;
    while (msg[len]) len++;
    int tx = (screen_w - len * 8) / 2;
    int ty = (screen_h - 16) / 2;
    font_draw_text(backbuffer, tx, ty, msg, 14);
    copy_fullscreen_to_lfb(backbuffer);
    if (wm_gpu_compositor_is_active()) {
        (void)wm_gpu_compositor_present_cpu_frame(backbuffer, screen_w, screen_h,
                                                  screen_pitch);
    }

    __asm__ volatile ("cli");
    for (;;) __asm__ volatile ("hlt");
}
