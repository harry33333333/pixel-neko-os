#ifndef _NEKO_TIME_H
#define _NEKO_TIME_H

#include <stdint.h>
#include <stdbool.h>

/*
 * Phase A4: kernel wall clock.
 *
 * The base UTC time is derived from the CMOS RTC at boot and then advanced
 * with the monotonic clock. SNTP (kernel/time/sntp.c) adjusts the base once
 * synchronized (without touching the CMOS RTC). The local timezone is stored
 * in system\PIXEL.pse (default Asia/Shanghai, UTC+8) and applied by
 * time_get_local_*() and pxe_kern_get_rtc().
 */

void     time_init(uint16_t year, uint8_t month, uint8_t day,
                   uint8_t hour, uint8_t minute, uint8_t second);
uint64_t time_get_unix_ms(void);
uint64_t time_get_unix_sec(void);
/* Corrected UTC calendar fields (independent of timezone). */
void     time_get_utc_fields(uint16_t* year, uint8_t* month, uint8_t* day,
                             uint8_t* hour, uint8_t* minute, uint8_t* second);
/* Corrected local calendar fields (UTC + timezone offset). */
void     time_get_local_fields(uint16_t* year, uint8_t* month, uint8_t* day,
                               uint8_t* hour, uint8_t* minute, uint8_t* second);

int      time_get_tz_offset_min(void);
const char* time_get_tz_name(void);
int      time_set_tz_offset_min(int minutes);
int      time_set_tz_name(const char* name);
int      time_lookup_tz_name(const char* name, int* out_offset_min);
void     time_set_timezone_ex(int offset_min, const char* name); /* PSE restore */

/* Called by SNTP: shift the wall clock by delta (ms) without touching CMOS. */
void     time_adjust_utc_ms(int64_t delta_ms);
void     time_set_utc_ms(int64_t utc_ms);
int64_t  time_get_last_adjust_ms(void);

#endif /* _NEKO_TIME_H */
