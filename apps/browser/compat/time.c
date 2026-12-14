/*
 * Calendar / wall-clock support for Neko Browse.
 * Wall-clock time comes from the CMOS RTC (UTC), monotonic time from
 * pxe_get_time_ns(). gmtime/mktime use pure integer civil-date math.
 */
#include <time.h>

#include <string.h>
#include <sys/time.h>

#include <pxe/sys.h>

static int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

static void civil_from_days(int64_t z, int* y, unsigned* m, unsigned* d) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    unsigned dd = doy - (153u * mp + 2u) / 5u + 1u;
    unsigned mm = mp + (mp < 10u ? 3u : (unsigned)-9);
    *y = (int)(yy + (mm <= 2u ? 1 : 0));
    *m = mm;
    *d = dd;
}

time_t time(time_t* tloc) {
    pxe_rtc_time_t rtc;
    memset(&rtc, 0, sizeof(rtc));
    time_t t = 0;
    if (pxe_get_rtc_time(&rtc) == 0) {
        int year = (int)rtc.year;
        if (year < 100) year += 2000;
        unsigned month = rtc.month, day = rtc.day;
        if (month < 1 || month > 12) month = 1;
        if (day < 1 || day > 31) day = 1;
        int64_t days = days_from_civil(year, month, day);
        t = (time_t)(days * 86400LL + (int64_t)rtc.hour * 3600LL +
                     (int64_t)rtc.minute * 60LL + (int64_t)rtc.second);
    }
    if (tloc) *tloc = t;
    return t;
}

double difftime(time_t t1, time_t t0) {
    return (double)t1 - (double)t0;
}

struct tm* gmtime_r(const time_t* timer, struct tm* out) {
    if (!timer || !out) return NULL;
    int64_t secs = (int64_t)*timer;
    int64_t days = secs / 86400;
    int64_t rem = secs % 86400;
    if (rem < 0) { rem += 86400; days -= 1; }
    int y; unsigned m, d;
    civil_from_days(days, &y, &m, &d);
    out->tm_year = y - 1900;
    out->tm_mon = (int)m - 1;
    out->tm_mday = (int)d;
    out->tm_hour = (int)(rem / 3600);
    out->tm_min = (int)((rem % 3600) / 60);
    out->tm_sec = (int)(rem % 60);
    int64_t wd = (days + 4) % 7;
    if (wd < 0) wd += 7;
    out->tm_wday = (int)wd;
    out->tm_yday = (int)(days - days_from_civil(y, 1, 1));
    out->tm_isdst = 0;
    return out;
}

struct tm* gmtime(const time_t* timer) {
    static struct tm tm_buf;
    return gmtime_r(timer, &tm_buf);
}

struct tm* localtime_r(const time_t* timer, struct tm* out) {
    /* Pixel Neko OS has no per-user timezone database; treat local as UTC. */
    return gmtime_r(timer, out);
}

struct tm* localtime(const time_t* timer) {
    static struct tm tm_buf;
    return localtime_r(timer, &tm_buf);
}

time_t timegm(struct tm* tm) {
    if (!tm) return 0;
    int year = tm->tm_year + 1900;
    int mon = tm->tm_mon + 1;
    while (mon > 12) { mon -= 12; year++; }
    while (mon < 1) { mon += 12; year--; }
    int64_t days = days_from_civil(year, (unsigned)mon, 1) + (tm->tm_mday - 1);
    time_t t = (time_t)(days * 86400LL + (int64_t)tm->tm_hour * 3600LL +
                        (int64_t)tm->tm_min * 60LL + (int64_t)tm->tm_sec);
    struct tm norm;
    if (gmtime_r(&t, &norm)) {
        norm.tm_isdst = tm->tm_isdst;
        *tm = norm;
    }
    return t;
}

time_t mktime(struct tm* tm) {
    return timegm(tm);
}

size_t strftime(char* s, size_t maxsize, const char* fmt, const struct tm* tm) {
    if (!s || maxsize == 0 || !fmt || !tm) return 0;
    static const char* wday_abbr[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char* wday_full[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char* mon_abbr[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    static const char* mon_full[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
    size_t pos = 0;
    int year = tm->tm_year + 1900;
    int wday = tm->tm_wday < 0 ? 0 : (tm->tm_wday > 6 ? 6 : tm->tm_wday);
    int mon = tm->tm_mon < 0 ? 0 : (tm->tm_mon > 11 ? 11 : tm->tm_mon);
    for (const char* f = fmt; *f; f++) {
        if (*f != '%') {
            if (pos + 1 >= maxsize) break;
            s[pos++] = *f;
            continue;
        }
        f++;
        if (!*f) break;
        char tmp[32];
        const char* add = tmp;
        switch (*f) {
            case 'Y': snprintf(tmp, sizeof(tmp), "%04d", year); break;
            case 'y': snprintf(tmp, sizeof(tmp), "%02d", year % 100); break;
            case 'm': snprintf(tmp, sizeof(tmp), "%02d", mon + 1); break;
            case 'd': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_mday); break;
            case 'e': snprintf(tmp, sizeof(tmp), "%2d", tm->tm_mday); break;
            case 'H': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_hour); break;
            case 'I': snprintf(tmp, sizeof(tmp), "%02d", (tm->tm_hour % 12) ? (tm->tm_hour % 12) : 12); break;
            case 'M': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_min); break;
            case 'S': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_sec); break;
            case 'j': snprintf(tmp, sizeof(tmp), "%03d", tm->tm_yday + 1); break;
            case 'w': snprintf(tmp, sizeof(tmp), "%d", wday); break;
            case 'u': snprintf(tmp, sizeof(tmp), "%d", wday == 0 ? 7 : wday); break;
            case 'p': add = tm->tm_hour < 12 ? "AM" : "PM"; break;
            case 'a': add = wday_abbr[wday]; break;
            case 'A': add = wday_full[wday]; break;
            case 'b': add = mon_abbr[mon]; break;
            case 'B': add = mon_full[mon]; break;
            case 'Z': add = "UTC"; break;
            case 'z': add = "+0000"; break;
            case 'T': snprintf(tmp, sizeof(tmp), "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec); break;
            case 'F': snprintf(tmp, sizeof(tmp), "%04d-%02d-%02d", year, mon + 1, tm->tm_mday); break;
            case 'D': snprintf(tmp, sizeof(tmp), "%02d/%02d/%02d", mon + 1, tm->tm_mday, year % 100); break;
            case 'n': add = "\n"; break;
            case 't': add = "\t"; break;
            case '%': add = "%"; break;
            default: snprintf(tmp, sizeof(tmp), "%%%c", *f); break;
        }
        size_t n = strlen(add);
        if (pos + n >= maxsize) break;
        memcpy(s + pos, add, n);
        pos += n;
    }
    s[pos] = '\0';
    return pos;
}

int clock_gettime(int clk_id, struct timespec* tp) {
    if (!tp) return -1;
    if (clk_id == CLOCK_MONOTONIC) {
        uint64_t ns = pxe_get_time_ns();
        tp->tv_sec = (time_t)(ns / 1000000000ULL);
        tp->tv_nsec = (long)(ns % 1000000000ULL);
        return 0;
    }
    uint64_t ns = pxe_get_time_ns();
    time_t sec = time(NULL);
    tp->tv_sec = sec + (time_t)(ns / 1000000000ULL);
    tp->tv_nsec = (long)(ns % 1000000000ULL);
    return 0;
}

int gettimeofday(struct timeval* tv, void* tz) {
    (void)tz;
    if (!tv) return -1;
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return -1;
    tv->tv_sec = ts.tv_sec;
    tv->tv_usec = (suseconds_t)(ts.tv_nsec / 1000L);
    return 0;
}

clock_t clock(void) {
    return (clock_t)(pxe_get_time_ns() / 1000ULL);
}
