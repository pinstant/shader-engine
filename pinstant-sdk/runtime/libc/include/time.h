// SPDX-License-Identifier: MIT
#ifndef _TIME_H
#define _TIME_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
typedef long time_t;
typedef long clock_t;
#define CLOCKS_PER_SEC 1000000L

// struct tm and its functions (SDK 1.0; ports that defined struct tm
// themselves test PIN_LIBC_HAS_TM). There are no time zones: everything is
// UTC, localtime() is gmtime() and mktime() reads the fields as UTC.
#define PIN_LIBC_HAS_TM 1
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};
struct timespec { time_t tv_sec; long tv_nsec; };
time_t  time(time_t *t);          // best-known UTC seconds (pin_abi time_utc)
clock_t clock(void);              // microseconds since the game started
struct tm *gmtime(const time_t *t);
struct tm *gmtime_r(const time_t *t, struct tm *out);
struct tm *localtime(const time_t *t);    // = gmtime (UTC)
struct tm *localtime_r(const time_t *t, struct tm *out);
time_t  mktime(struct tm *t);              // fields read as UTC, normalised
time_t  timegm(struct tm *t);
double  difftime(time_t a, time_t b);
size_t  strftime(char *s, size_t max, const char *fmt, const struct tm *t);
char   *asctime(const struct tm *t);
char   *ctime(const time_t *t);
#ifdef __cplusplus
}
#endif
#endif
