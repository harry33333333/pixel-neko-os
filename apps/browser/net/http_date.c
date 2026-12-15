/*
 * HTTP-date parser/formatter (RFC 9110 §5.6.7) used by Cookie Expires, cache
 * freshness and Last-Modified validators. Pure C, no libc time/locale
 * dependencies (works identically on the PXE host and in host unit tests).
 */
#include "http_date.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_leap(int y) {
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

static int days_in_month(int y, int m) {
    static const int dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 0;
    if (m == 2 && is_leap(y)) return 29;
    return dm[m - 1];
}

/* Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant). */
static int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int* out_y, int* out_m, int* out_d) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2);
    *out_y = (int)y;
    *out_m = (int)m;
    *out_d = (int)d;
}

static int month_from_name(const char* s, size_t n) {
    static const char* names[12] = { "jan", "feb", "mar", "apr", "may", "jun",
                                     "jul", "aug", "sep", "oct", "nov", "dec" };
    if (n < 3) return -1;
    for (int i = 0; i < 12; i++) {
        if (tolower((unsigned char)s[0]) == names[i][0] &&
            tolower((unsigned char)s[1]) == names[i][1] &&
            tolower((unsigned char)s[2]) == names[i][2]) return i + 1;
    }
    return -1;
}

int bnet_http_date_parse(const char* text, int64_t* out_epoch) {
    if (!text || !out_epoch) return 0;
    /* Tokenise on spaces, commas, tabs and hyphens; find HH:MM:SS first. */
    char tokens[16][24];
    int ntokens = 0;
    int hour = -1, min = -1, sec = -1;
    int time_token = -1;
    const char* p = text;
    while (*p == ' ' || *p == '\t') p++;
    while (*p && ntokens < 16) {
        if (*p == ' ' || *p == '\t' || *p == ',' || *p == '-') { p++; continue; }
        size_t n = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '-') {
            if (n + 1 < sizeof(tokens[0])) tokens[ntokens][n++] = *p;
            p++;
        }
        tokens[ntokens][n] = '\0';
        /* Time token? digits ':' digits ':' digits */
        if (time_token < 0 && n == 8 && tokens[ntokens][2] == ':' && tokens[ntokens][5] == ':' &&
            isdigit((unsigned char)tokens[ntokens][0]) && isdigit((unsigned char)tokens[ntokens][1]) &&
            isdigit((unsigned char)tokens[ntokens][3]) && isdigit((unsigned char)tokens[ntokens][4]) &&
            isdigit((unsigned char)tokens[ntokens][6]) && isdigit((unsigned char)tokens[ntokens][7])) {
            hour = (tokens[ntokens][0] - '0') * 10 + (tokens[ntokens][1] - '0');
            min = (tokens[ntokens][3] - '0') * 10 + (tokens[ntokens][4] - '0');
            sec = (tokens[ntokens][6] - '0') * 10 + (tokens[ntokens][7] - '0');
            time_token = ntokens;
        }
        ntokens++;
    }
    if (time_token < 0) return 0;
    if (hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 || sec > 60) return 0;

    int month = 0, day = -1, year = -1;
    int have_day = 0, have_year = 0;
    for (int i = 0; i < ntokens; i++) {
        if (i == time_token) continue;
        size_t n = strlen(tokens[i]);
        if (n == 0) continue;
        if (isdigit((unsigned char)tokens[i][0])) {
            int all_digits = 1;
            for (size_t k = 0; k < n; k++) if (!isdigit((unsigned char)tokens[i][k])) all_digits = 0;
            if (!all_digits) continue;
            long v = atoi(tokens[i]);
            if (!have_day) { day = (int)v; have_day = 1; }
            else if (!have_year) {
                if (n == 2) year = (int)v + (v < 70 ? 2000 : 1900);
                else if (n == 4) year = (int)v;
                else return 0;
                have_year = 1;
            }
        } else {
            int m = month_from_name(tokens[i], n);
            if (m > 0 && month == 0) month = m;
        }
    }
    if (month == 0 || !have_day || !have_year) return 0;
    if (day < 1 || day > days_in_month(year, month)) return 0;
    if (year < 1601 || year > 9999) return 0;
    int64_t days = days_from_civil(year, month, day);
    *out_epoch = days * 86400 + hour * 3600 + min * 60 + (sec > 59 ? 59 : sec);
    return 1;
}

int bnet_http_date_format(int64_t epoch, char* out, size_t cap) {
    if (!out || cap == 0) return -1;
    static const char* wdays[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char* months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    int64_t days = epoch / 86400;
    int64_t secs = epoch % 86400;
    if (secs < 0) { secs += 86400; days -= 1; }
    int y, m, d;
    civil_from_days(days, &y, &m, &d);
    if (y < 0 || y > 9999) return -1;
    int wd = (int)((days + 4) % 7);
    if (wd < 0) wd += 7;
    int hh = (int)(secs / 3600);
    int mm = (int)((secs % 3600) / 60);
    int ss = (int)(secs % 60);
    int n = snprintf(out, cap, "%s, %02d %s %04d %02d:%02d:%02d GMT",
                     wdays[wd], d, months[m - 1], y, hh, mm, ss);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}
