#ifndef _BROWSER_COMPAT_TIME_H
#define _BROWSER_COMPAT_TIME_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#define CLOCKS_PER_SEC  1000000L

struct timespec {
    time_t tv_sec;
    long   tv_nsec;
};

struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
};

time_t     time(time_t* tloc);
double     difftime(time_t t1, time_t t0);
time_t     mktime(struct tm* tm);
time_t     timegm(struct tm* tm);
struct tm* gmtime(const time_t* timer);
struct tm* gmtime_r(const time_t* timer, struct tm* out);
struct tm* localtime(const time_t* timer);
struct tm* localtime_r(const time_t* timer, struct tm* out);
size_t     strftime(char* s, size_t maxsize, const char* fmt, const struct tm* tm);
int        clock_gettime(int clk_id, struct timespec* tp);
clock_t    clock(void);

#ifdef __cplusplus
}
#endif

#endif
