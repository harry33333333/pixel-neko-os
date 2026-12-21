/* Phase A4: kernel wall clock, timezone table and calendar conversion.
 * No floating point or libc dependencies (kernel builds with -mgeneral-regs-only). */
#include "neko_time.h"
#include "spinlock.h"
#include "cpu.h"
#include "string.h"

typedef struct {
    const char* name;
    int         offset_min;
} tz_entry_t;

/* Fixed-offset subset (no DST rules); covers the UI dropdown and common zones. */
static const tz_entry_t g_tz_table[] = {
    { "UTC",                   0 },
    { "GMT",                   0 },
    { "Asia/Shanghai",       480 },
    { "Asia/Chongqing",      480 },
    { "Asia/Hong_Kong",      480 },
    { "Asia/Taipei",         480 },
    { "Asia/Singapore",      480 },
    { "Asia/Tokyo",          540 },
    { "Asia/Seoul",          540 },
    { "Asia/Kolkata",        330 },
    { "Asia/Bangkok",        420 },
    { "Asia/Dubai",          240 },
    { "Europe/London",         0 },
    { "Europe/Paris",         60 },
    { "Europe/Berlin",        60 },
    { "Europe/Madrid",        60 },
    { "Europe/Moscow",       180 },
    { "America/New_York",   -300 },
    { "America/Chicago",    -360 },
    { "America/Denver",     -420 },
    { "America/Los_Angeles",-480 },
    { "America/Sao_Paulo",  -180 },
    { "Australia/Sydney",    600 },
    { "Pacific/Auckland",    720 },
};

#define TZ_TABLE_COUNT (sizeof(g_tz_table) / sizeof(g_tz_table[0]))

static spinlock_t g_time_lock = SPINLOCK_INIT;
static int64_t  g_base_unix_ms = 0;
static uint64_t g_base_mono_ns = 0;
static int64_t  g_last_adjust_ms = 0;
static bool     g_time_inited = false;
static int32_t  g_tz_offset_min = 480;
static char     g_tz_name[32] = "Asia/Shanghai";

/* Days since 1970-01-01 from a civil date (Howard Hinnant's algorithm). */
static int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

static void civil_from_days(int64_t z, int* out_y, unsigned* out_m, unsigned* out_d) {
    z += 719468LL;
    int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    unsigned doe = (unsigned)(z - era * 146097LL);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int y = (int)yoe + (int)(era * 400LL);
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
    unsigned m = mp + (mp < 10u ? 3u : (unsigned)-9);
    y += (m <= 2u);
    *out_y = y;
    *out_m = m;
    *out_d = d;
}

static void unix_sec_to_fields(int64_t sec, uint16_t* year, uint8_t* month,
                               uint8_t* day, uint8_t* hour, uint8_t* minute,
                               uint8_t* second) {
    int64_t days = sec / 86400LL;
    int64_t rem = sec % 86400LL;
    if (rem < 0) { rem += 86400LL; days -= 1; }
    int y = 1970;
    unsigned m = 1, d = 1;
    civil_from_days(days, &y, &m, &d);
    if (y < 1970) y = 1970;
    if (y > 9999) y = 9999;
    if (year) *year = (uint16_t)y;
    if (month) *month = (uint8_t)m;
    if (day) *day = (uint8_t)d;
    if (hour) *hour = (uint8_t)(rem / 3600);
    if (minute) *minute = (uint8_t)((rem % 3600) / 60);
    if (second) *second = (uint8_t)(rem % 60);
}

void time_init(uint16_t year, uint8_t month, uint8_t day,
               uint8_t hour, uint8_t minute, uint8_t second) {
    if (year < 2000 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour > 23 || minute > 59 || second > 59) {
        year = 2026; month = 1; day = 1; hour = 0; minute = 0; second = 0;
    }
    int64_t days = days_from_civil(year, month, day);
    int64_t sec = days * 86400LL + (int64_t)hour * 3600LL +
                  (int64_t)minute * 60LL + second;
    uint64_t flags = spin_lock_irqsave(&g_time_lock);
    g_base_unix_ms = sec * 1000LL;
    g_base_mono_ns = cpu_monotonic_ns();
    g_last_adjust_ms = 0;
    g_time_inited = true;
    spin_unlock_irqrestore(&g_time_lock, flags);
}

/* Seed the wall clock from the CMOS RTC.  The BIOS RTC holds local wall time
 * in the configured timezone (default Asia/Shanghai = UTC+8), so the UTC
 * base is local minus the timezone offset: with the default UTC+8 the clock
 * displays exactly the BIOS time (the old code treated the RTC as UTC and
 * then added +8 on display, showing the BIOS time 8 hours ahead). */
void time_init_local(uint16_t year, uint8_t month, uint8_t day,
                     uint8_t hour, uint8_t minute, uint8_t second) {
    if (year < 2000 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour > 23 || minute > 59 || second > 59) {
        year = 2026; month = 1; day = 1; hour = 0; minute = 0; second = 0;
    }
    int64_t days = days_from_civil(year, month, day);
    int64_t sec = days * 86400LL + (int64_t)hour * 3600LL +
                  (int64_t)minute * 60LL + second;
    sec -= (int64_t)g_tz_offset_min * 60LL;
    uint64_t flags = spin_lock_irqsave(&g_time_lock);
    g_base_unix_ms = sec * 1000LL;
    g_base_mono_ns = cpu_monotonic_ns();
    g_last_adjust_ms = 0;
    g_time_inited = true;
    spin_unlock_irqrestore(&g_time_lock, flags);
}

uint64_t time_get_unix_ms(void) {
    uint64_t flags = spin_lock_irqsave(&g_time_lock);
    if (!g_time_inited) {
        g_base_unix_ms = 1767225600000LL; /* 2026-01-01T00:00:00Z fallback */
        g_base_mono_ns = cpu_monotonic_ns();
        g_time_inited = true;
    }
    uint64_t now_ns = cpu_monotonic_ns();
    int64_t elapsed_ms = (now_ns >= g_base_mono_ns)
        ? (int64_t)((now_ns - g_base_mono_ns) / 1000000ULL) : 0;
    int64_t ms = g_base_unix_ms + elapsed_ms;
    spin_unlock_irqrestore(&g_time_lock, flags);
    return ms > 0 ? (uint64_t)ms : 0;
}

uint64_t time_get_unix_sec(void) {
    return time_get_unix_ms() / 1000ULL;
}

void time_get_utc_fields(uint16_t* year, uint8_t* month, uint8_t* day,
                         uint8_t* hour, uint8_t* minute, uint8_t* second) {
    unix_sec_to_fields((int64_t)time_get_unix_sec(), year, month, day, hour, minute, second);
}

int time_get_tz_offset_min(void) {
    return g_tz_offset_min;
}

const char* time_get_tz_name(void) {
    return g_tz_name;
}

int time_lookup_tz_name(const char* name, int* out_offset_min) {
    if (!name || !name[0]) return -1;
    for (size_t i = 0; i < TZ_TABLE_COUNT; ++i) {
        if (strcmp(g_tz_table[i].name, name) == 0) {
            if (out_offset_min) *out_offset_min = g_tz_table[i].offset_min;
            return 0;
        }
    }
    /* Accept "UTC+8", "UTC-5", "UTC+05:30" style labels as a convenience. */
    if ((name[0] == 'U' || name[0] == 'u') && (name[1] == 'T' || name[1] == 't') &&
        (name[2] == 'C' || name[2] == 'c') && (name[3] == '+' || name[3] == '-')) {
        int sign = name[3] == '-' ? -1 : 1;
        int h = 0, m = 0, n = 0;
        const char* p = name + 4;
        while (*p >= '0' && *p <= '9') { h = h * 10 + (*p - '0'); p++; n++; }
        if (*p == ':') {
            p++;
            while (*p >= '0' && *p <= '9') { m = m * 10 + (*p - '0'); p++; }
        }
        if (n >= 1 && n <= 2 && h <= 14 && m < 60) {
            if (out_offset_min) *out_offset_min = sign * (h * 60 + m);
            return 0;
        }
    }
    return -1;
}

static void format_utc_label(int minutes, char* out, size_t cap) {
    if (!out || cap < 8) return;
    int sign = minutes < 0 ? -1 : 1;
    int a = minutes < 0 ? -minutes : minutes;
    char tmp[16];
    int n = 0;
    tmp[n++] = 'U'; tmp[n++] = 'T'; tmp[n++] = 'C';
    tmp[n++] = sign < 0 ? '-' : '+';
    int h = a / 60, m = a % 60;
    if (h >= 10) tmp[n++] = (char)('0' + h / 10);
    tmp[n++] = (char)('0' + h % 10);
    if (m) {
        tmp[n++] = ':';
        tmp[n++] = (char)('0' + m / 10);
        tmp[n++] = (char)('0' + m % 10);
    }
    tmp[n] = 0;
    size_t i = 0;
    while (tmp[i] && i + 1 < cap) { out[i] = tmp[i]; i++; }
    out[i] = 0;
}

int time_set_tz_offset_min(int minutes) {
    if (minutes < -12 * 60 || minutes > 14 * 60) return -1;
    g_tz_offset_min = minutes;
    /* Keep the name consistent if it no longer matches the offset. */
    int known = 0;
    if (time_lookup_tz_name(g_tz_name, &known) == 0 && known == minutes) return 0;
    char label[32];
    format_utc_label(minutes, label, sizeof(label));
    strncpy(g_tz_name, label, sizeof(g_tz_name) - 1);
    g_tz_name[sizeof(g_tz_name) - 1] = 0;
    return 0;
}

int time_set_tz_name(const char* name) {
    int offset = 0;
    if (time_lookup_tz_name(name, &offset) != 0) return -1;
    if (offset < -12 * 60 || offset > 14 * 60) return -1;
    g_tz_offset_min = offset;
    strncpy(g_tz_name, name, sizeof(g_tz_name) - 1);
    g_tz_name[sizeof(g_tz_name) - 1] = 0;
    return 0;
}

void time_set_timezone_ex(int offset_min, const char* name) {
    if (offset_min >= -12 * 60 && offset_min <= 14 * 60) {
        g_tz_offset_min = offset_min;
        if (name && name[0]) {
            strncpy(g_tz_name, name, sizeof(g_tz_name) - 1);
            g_tz_name[sizeof(g_tz_name) - 1] = 0;
        } else {
            format_utc_label(offset_min, g_tz_name, sizeof(g_tz_name));
        }
    } else {
        /* Out-of-range persisted value: fall back to the documented default. */
        g_tz_offset_min = 480;
        strcpy(g_tz_name, "Asia/Shanghai");
    }
}

void time_get_local_fields(uint16_t* year, uint8_t* month, uint8_t* day,
                           uint8_t* hour, uint8_t* minute, uint8_t* second) {
    int64_t local = (int64_t)time_get_unix_sec() + (int64_t)g_tz_offset_min * 60LL;
    if (local < 0) local = 0;
    unix_sec_to_fields(local, year, month, day, hour, minute, second);
}

void time_adjust_utc_ms(int64_t delta_ms) {
    /* Clamp to +-10 years so a dead/wrong CMOS RTC can still be corrected. */
    const int64_t max_adjust = 3650LL * 24 * 3600 * 1000;
    if (delta_ms > max_adjust) delta_ms = max_adjust;
    if (delta_ms < -max_adjust) delta_ms = -max_adjust;
    uint64_t flags = spin_lock_irqsave(&g_time_lock);
    if (!g_time_inited) {
        g_base_unix_ms = 1767225600000LL;
        g_base_mono_ns = cpu_monotonic_ns();
        g_time_inited = true;
    }
    uint64_t now_ns = cpu_monotonic_ns();
    int64_t elapsed_ms = (now_ns >= g_base_mono_ns)
        ? (int64_t)((now_ns - g_base_mono_ns) / 1000000ULL) : 0;
    g_base_unix_ms = g_base_unix_ms + elapsed_ms + delta_ms;
    g_base_mono_ns = now_ns;
    g_last_adjust_ms += delta_ms;
    spin_unlock_irqrestore(&g_time_lock, flags);
}

void time_set_utc_ms(int64_t utc_ms) {
    if (utc_ms < 946684800000LL) return; /* reject pre-2000 values */
    uint64_t flags = spin_lock_irqsave(&g_time_lock);
    g_base_unix_ms = utc_ms;
    g_base_mono_ns = cpu_monotonic_ns();
    g_time_inited = true;
    spin_unlock_irqrestore(&g_time_lock, flags);
}

int64_t time_get_last_adjust_ms(void) {
    return g_last_adjust_ms;
}
