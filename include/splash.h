#ifndef SPLASH_H
#define SPLASH_H

#include <stdbool.h>

extern bool g_verbose_boot;

void boot_screen_macos_init(void);
void boot_screen_set_min_progress(int permille);
void boot_screen_finish(void);
void boot_screen_stop(void);
void boot_screen_tick(void);
void splash_run(void);

#endif // SPLASH_H
