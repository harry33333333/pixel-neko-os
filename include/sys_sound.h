#ifndef SYS_SOUND_H
#define SYS_SOUND_H

#include <stdint.h>
#include "../sdk/include/pxe/abi.h"

/*
 * Pixel Neko OS system power sounds (Neko Crystal plan 6).
 *
 * Scheme selection follows the committed theme descriptor:
 *   PXE_SOUND_WAV    - play startup.wav after the desktop is on screen and
 *                      shutdown.wav from the preloaded PCM buffer at power off.
 *   PXE_SOUND_BEEPER - speaker_boot_chord() at splash, speaker_*_chord() at
 *                      shutdown/reboot (legacy behaviour).
 *   PXE_SOUND_SILENT - no sound at all.
 *
 * All Ring 0 code here is pure integer (built with -mgeneral-regs-only).
 */

/* Read the committed sound scheme/volume/wav paths and preload the shutdown
 * WAV into the resident PCM buffer (called once from ui_desktop_start()). */
void sys_sound_init(void);

/* Arm the deferred startup sound (scheme B: played after the first desktop
 * frame, never during splash). */
void sys_sound_schedule_startup(void);

/* Called by the WM once the first desktop frame has been presented to the
 * LFB; records the timestamp used to defer the startup sound. */
void sys_sound_on_first_frame(void);

/* Non-blocking pump called from the WM/compositor loop; fires the scheduled
 * startup sound when the desktop is ready. */
void sys_sound_poll(void);

/* Apply a newly committed theme descriptor (startup load, THEME_COMMIT and
 * THEME_APPLY only - never on THEME_PREVIEW_SET) and refresh the resident
 * shutdown PCM buffer. */
void sys_sound_on_theme_commit(const pxe_theme_desc_t* desc);

/* Play the shutdown/reboot sound. Must be called after g_shutting_down has
 * been latched and all disk writes have been flushed; never touches disk. */
void sys_sound_play_power(int is_reboot);

#endif /* SYS_SOUND_H */
