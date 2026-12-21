/* Host test for kernel/time/time.c timezone + calendar math (stubbed clock). */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "neko_time.h"

uint64_t host_monotonic_ns = 1000000000ULL;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void) {
    time_init(2026, 1, 1, 0, 0, 0);
    CHECK(time_get_unix_ms() == 1767225600000ULL);
    host_monotonic_ns += 5000ULL * 1000000ULL;
    CHECK(time_get_unix_ms() == 1767225600000ULL + 5000ULL);
    uint16_t y; uint8_t mo, d, h, mi, s;
    time_get_utc_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2026 && mo == 1 && d == 1 && h == 0 && mi == 0 && s == 5);
    CHECK(strcmp(time_get_tz_name(), "Asia/Shanghai") == 0);
    CHECK(time_get_tz_offset_min() == 480);
    time_get_local_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2026 && mo == 1 && d == 1 && h == 8 && mi == 0 && s == 5);

    /* Cross-year local conversion with a negative offset (no DST rules). */
    CHECK(time_set_tz_name("America/New_York") == 0);
    CHECK(time_get_tz_offset_min() == -300);
    time_get_local_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2025 && mo == 12 && d == 31 && h == 19 && mi == 0 && s == 5);

    /* Offset-only setter formats a UTC+ label and accepts half hours. */
    CHECK(time_set_tz_offset_min(330) == 0);
    CHECK(strcmp(time_get_tz_name(), "UTC+5:30") == 0);
    time_get_local_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(h == 5 && mi == 30 && s == 5);
    int off = 0;
    CHECK(time_lookup_tz_name("Asia/Tokyo", &off) == 0 && off == 540);
    CHECK(time_lookup_tz_name("UTC-5", &off) == 0 && off == -300);
    CHECK(time_lookup_tz_name("UTC+05:30", &off) == 0 && off == 330);
    CHECK(time_lookup_tz_name("No/Such_Zone", &off) != 0);
    CHECK(time_set_tz_name("No/Such_Zone") != 0);
    CHECK(time_set_tz_offset_min(2000) != 0);

    /* SNTP offset adjustment preserves monotonic progression. */
    time_set_tz_name("Asia/Shanghai");
    uint64_t before = time_get_unix_ms();
    host_monotonic_ns += 1000ULL * 1000000ULL;
    time_adjust_utc_ms(2500);
    CHECK(time_get_unix_ms() == before + 1000 + 2500);
    CHECK(time_get_last_adjust_ms() == 2500);
    time_adjust_utc_ms(-2500);
    CHECK(time_get_unix_ms() == before + 1000);

    /* Manual set (cpanel / SNTP jump). */
    time_set_utc_ms(1781524800000LL); /* 2026-06-15 12:00:00 UTC */
    time_get_utc_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2026 && mo == 6 && d == 15 && h == 12 && mi == 0 && s == 0);
    time_get_local_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2026 && mo == 6 && d == 15 && h == 20 && mi == 0 && s == 0);
    time_set_utc_ms(1000); /* rejected pre-2000 value */
    CHECK(time_get_unix_ms() == 1781524800000ULL);

    /* PSE restore path: default fallback on bogus offset. */
    time_set_timezone_ex(9999, "Bogus");
    CHECK(time_get_tz_offset_min() == 480 && strcmp(time_get_tz_name(), "Asia/Shanghai") == 0);
    time_set_timezone_ex(-300, "America/New_York");
    CHECK(time_get_tz_offset_min() == -300 && strcmp(time_get_tz_name(), "America/New_York") == 0);

    /* BIOS RTC carries LOCAL time: default UTC+8 must show the BIOS time as-is
     * (the old boot path treated it as UTC and added +8 again). */
    time_set_timezone_ex(480, "Asia/Shanghai");
    time_init_local(2026, 12, 21, 16, 30, 0);
    time_get_local_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2026 && mo == 12 && d == 21 && h == 16 && mi == 30 && s == 0);
    time_get_utc_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2026 && mo == 12 && d == 21 && h == 8 && mi == 30 && s == 0);
    time_set_timezone_ex(-300, "America/New_York");
    time_get_local_fields(&y, &mo, &d, &h, &mi, &s);
    CHECK(y == 2026 && mo == 12 && d == 21 && h == 3 && mi == 30 && s == 0);

    if (failures) { printf("test_time_logic: %d failure(s)\n", failures); return 1; }
    printf("test_time_logic: OK\n");
    return 0;
}
