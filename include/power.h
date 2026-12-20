#ifndef POWER_H
#define POWER_H

/*
 * Latched to 1 the instant sys_shutdown()/sys_reboot() begin. While set, the
 * scheduler refuses to switch to any thread (Ring 3 task, WM/compositor or
 * kernel worker) so no new disk writes or audio owners can preempt the power
 * sound; only hardware IRQs (APIC timer -> audio_service_dma_irq) continue.
 * Defined in kernel/ui_power.c.
 */
extern volatile int g_shutting_down;

void sys_reboot(void) __attribute__((noreturn));
void sys_shutdown(void) __attribute__((noreturn));

#endif
