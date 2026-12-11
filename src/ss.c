/*
 * ss.c - shared helpers for the example screensavers (see ss.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#include <string.h>
#include <stdio.h>
#include "ss.h"

/* ------------------------------------------------------------ arguments */
static void copy_val(char *dst, int cap, const char *s, int n)
{
    if (n >= cap) n = cap - 1;
    memcpy(dst, s, (size_t)n);
    dst[n] = 0;
}

void ss_args_parse(int argc, char **argv, struct ss_args *a)
{
    memset(a, 0, sizeof *a);
    strcpy(a->tz, "UTC");
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i];
        while (s && *s) {
            while (*s == ' ') s++;
            const char *e = s;
            while (*e && *e != ' ') e++;
            int n = (int)(e - s);
            if (n > 3 && !strncmp(s, "tz=", 3)) copy_val(a->tz, sizeof a->tz, s + 3, n - 3);
            else if (n > 6 && !strncmp(s, "store=", 6)) copy_val(a->store, sizeof a->store, s + 6, n - 6);
            else if (n == 9 && !strncmp(s, "preview=1", 9)) a->preview = 1;
            s = e;
        }
    }
    int n = (int)strlen(a->store);                   /* no trailing slash */
    while (n && a->store[n - 1] == '/') a->store[--n] = 0;
}

/* --------------------------------------------------------- civil time */
const char *const ss_weekday[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
const char *const ss_month[12] = { "January", "February", "March", "April", "May", "June", "July",
                                   "August", "September", "October", "November", "December" };

static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int64_t ss_from_civil(int year, int mon, int mday, int hour, int min, int sec)
{
    return days_from_civil(year, mon, mday) * 86400 + hour * 3600 + min * 60 + sec;
}

void ss_civil(int64_t t, struct ss_tm *tm)
{
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int64_t secs = t - days * 86400;
    tm->hour = (int)(secs / 3600);
    tm->min = (int)(secs / 60 % 60);
    tm->sec = (int)(secs % 60);
    tm->wday = (int)((days % 7 + 11) % 7);           /* 1970-01-01 was a Thursday */
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int doe = (int)(z - era * 146097);
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = (int)(yoe + era * 400);
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    tm->mday = doy - (153 * mp + 2) / 5 + 1;
    tm->mon = mp < 10 ? mp + 3 : mp - 9;
    tm->year = y + (tm->mon <= 2);
    tm->yday = (int)(days - days_from_civil(tm->year, 1, 1));
}

/* ----------------------------------------------------------- timezones */
/* A small built-in table: the console has no tz database. Standard offset
 * in minutes east of UTC and the daylight-saving rule in force (2026). */
enum { R_NONE, R_EU, R_US, R_AU, R_NZ };
static const struct { const char *name; short off; char rule; } zones[] = {
    { "UTC", 0, R_NONE }, { "Etc/UTC", 0, R_NONE }, { "GMT", 0, R_NONE }, { "Etc/GMT", 0, R_NONE },
    { "Europe/London", 0, R_EU }, { "Europe/Dublin", 0, R_EU }, { "Europe/Lisbon", 0, R_EU },
    { "Atlantic/Canary", 0, R_EU }, { "Atlantic/Faroe", 0, R_EU }, { "Atlantic/Reykjavik", 0, R_NONE },
    { "Europe/Paris", 60, R_EU }, { "Europe/Berlin", 60, R_EU }, { "Europe/Madrid", 60, R_EU },
    { "Europe/Rome", 60, R_EU }, { "Europe/Amsterdam", 60, R_EU }, { "Europe/Brussels", 60, R_EU },
    { "Europe/Vienna", 60, R_EU }, { "Europe/Zurich", 60, R_EU }, { "Europe/Stockholm", 60, R_EU },
    { "Europe/Oslo", 60, R_EU }, { "Europe/Copenhagen", 60, R_EU }, { "Europe/Prague", 60, R_EU },
    { "Europe/Warsaw", 60, R_EU }, { "Europe/Budapest", 60, R_EU }, { "Europe/Belgrade", 60, R_EU },
    { "Europe/Zagreb", 60, R_EU }, { "Europe/Ljubljana", 60, R_EU }, { "Europe/Bratislava", 60, R_EU },
    { "Europe/Luxembourg", 60, R_EU }, { "Europe/Monaco", 60, R_EU }, { "Europe/Malta", 60, R_EU },
    { "Europe/Andorra", 60, R_EU }, { "Europe/Tirane", 60, R_EU }, { "Europe/Sarajevo", 60, R_EU },
    { "Europe/Skopje", 60, R_EU }, { "Europe/Podgorica", 60, R_EU }, { "Africa/Lagos", 60, R_NONE },
    { "Europe/Athens", 120, R_EU }, { "Europe/Helsinki", 120, R_EU }, { "Europe/Kyiv", 120, R_EU },
    { "Europe/Kiev", 120, R_EU }, { "Europe/Bucharest", 120, R_EU }, { "Europe/Sofia", 120, R_EU },
    { "Europe/Riga", 120, R_EU }, { "Europe/Tallinn", 120, R_EU }, { "Europe/Vilnius", 120, R_EU },
    { "Asia/Nicosia", 120, R_EU }, { "Africa/Johannesburg", 120, R_NONE }, { "Africa/Cairo", 120, R_NONE },
    { "Europe/Istanbul", 180, R_NONE }, { "Europe/Moscow", 180, R_NONE }, { "Europe/Minsk", 180, R_NONE },
    { "Asia/Riyadh", 180, R_NONE }, { "Africa/Nairobi", 180, R_NONE }, { "Asia/Tehran", 210, R_NONE },
    { "Asia/Dubai", 240, R_NONE }, { "Asia/Kabul", 270, R_NONE }, { "Asia/Karachi", 300, R_NONE },
    { "Asia/Tashkent", 300, R_NONE }, { "Asia/Kolkata", 330, R_NONE }, { "Asia/Calcutta", 330, R_NONE },
    { "Asia/Colombo", 330, R_NONE }, { "Asia/Kathmandu", 345, R_NONE }, { "Asia/Dhaka", 360, R_NONE },
    { "Asia/Yangon", 390, R_NONE }, { "Asia/Bangkok", 420, R_NONE }, { "Asia/Jakarta", 420, R_NONE },
    { "Asia/Ho_Chi_Minh", 420, R_NONE }, { "Asia/Singapore", 480, R_NONE }, { "Asia/Shanghai", 480, R_NONE },
    { "Asia/Hong_Kong", 480, R_NONE }, { "Asia/Taipei", 480, R_NONE }, { "Asia/Manila", 480, R_NONE },
    { "Asia/Kuala_Lumpur", 480, R_NONE }, { "Australia/Perth", 480, R_NONE }, { "Asia/Seoul", 540, R_NONE },
    { "Asia/Tokyo", 540, R_NONE }, { "Australia/Darwin", 570, R_NONE }, { "Australia/Adelaide", 570, R_AU },
    { "Australia/Brisbane", 600, R_NONE }, { "Australia/Sydney", 600, R_AU }, { "Australia/Melbourne", 600, R_AU },
    { "Australia/Canberra", 600, R_AU }, { "Australia/Hobart", 600, R_AU }, { "Pacific/Guam", 600, R_NONE },
    { "Pacific/Auckland", 720, R_NZ }, { "Pacific/Fiji", 720, R_NONE },
    { "America/St_Johns", -210, R_US }, { "America/Halifax", -240, R_US }, { "America/Caracas", -240, R_NONE },
    { "America/Puerto_Rico", -240, R_NONE }, { "America/Sao_Paulo", -180, R_NONE },
    { "America/Argentina/Buenos_Aires", -180, R_NONE }, { "America/Montevideo", -180, R_NONE },
    { "America/New_York", -300, R_US }, { "America/Toronto", -300, R_US }, { "America/Detroit", -300, R_US },
    { "America/Bogota", -300, R_NONE }, { "America/Lima", -300, R_NONE }, { "America/Cancun", -300, R_NONE },
    { "America/Chicago", -360, R_US }, { "America/Winnipeg", -360, R_US }, { "America/Mexico_City", -360, R_NONE },
    { "America/Denver", -420, R_US }, { "America/Edmonton", -420, R_US }, { "America/Phoenix", -420, R_NONE },
    { "America/Los_Angeles", -480, R_US }, { "America/Vancouver", -480, R_US }, { "America/Tijuana", -480, R_US },
    { "America/Anchorage", -540, R_US }, { "Pacific/Honolulu", -600, R_NONE },
};

static int weekday(int y, int m, int d) { return (int)((days_from_civil(y, m, d) % 7 + 11) % 7); }
static int nth_sunday(int y, int m, int n) { int d = 1 + (7 - weekday(y, m, 1)) % 7; return d + 7 * (n - 1); }
static int last_sunday(int y, int m)
{
    static const int ml[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int last = ml[m - 1] + (m == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0));
    return last - weekday(y, m, last);
}

/* Is daylight saving on at UTC instant t? (std = standard offset, minutes) */
static int dst_on(int rule, int std, int64_t t)
{
    struct ss_tm tm;
    ss_civil(t + std * 60, &tm);
    int y = tm.year;
    int64_t s, e, so = (int64_t)std * 60;
    switch (rule) {
    case R_EU:                                       /* 01:00 UTC, last Sunday March .. October */
        s = ss_from_civil(y, 3, last_sunday(y, 3), 1, 0, 0);
        e = ss_from_civil(y, 10, last_sunday(y, 10), 1, 0, 0);
        return t >= s && t < e;
    case R_US:                                       /* 02:00 local, 2nd Sunday March .. 1st Sunday November */
        s = ss_from_civil(y, 3, nth_sunday(y, 3, 2), 2, 0, 0) - so;
        e = ss_from_civil(y, 11, nth_sunday(y, 11, 1), 1, 0, 0) - so;
        return t >= s && t < e;
    case R_AU:                                       /* 1st Sunday October .. 1st Sunday April (south) */
        s = ss_from_civil(y, 10, nth_sunday(y, 10, 1), 2, 0, 0) - so;
        e = ss_from_civil(y, 4, nth_sunday(y, 4, 1), 2, 0, 0) - so;
        return t >= s || t < e;
    case R_NZ:                                       /* last Sunday September .. 1st Sunday April */
        s = ss_from_civil(y, 9, last_sunday(y, 9), 2, 0, 0) - so;
        e = ss_from_civil(y, 4, nth_sunday(y, 4, 1), 2, 0, 0) - so;
        return t >= s || t < e;
    default:
        return 0;
    }
}

int ss_tz_offset_min(const char *tz, int64_t t, int *known)
{
    if (known) *known = 1;
    if (tz && !strncmp(tz, "Etc/GMT", 7) && (tz[7] == '+' || tz[7] == '-')) {
        int h = 0;
        for (const char *p = tz + 8; *p >= '0' && *p <= '9'; p++) h = h * 10 + (*p - '0');
        if (h <= 14) return tz[7] == '+' ? -h * 60 : h * 60;   /* POSIX sign: Etc/GMT+5 = UTC-5 */
    }
    for (unsigned i = 0; tz && i < sizeof zones / sizeof zones[0]; i++)
        if (!strcmp(zones[i].name, tz)) return zones[i].off + (dst_on(zones[i].rule, zones[i].off, t) ? 60 : 0);
    if (known) *known = 0;
    return 0;
}

/* ---------------------------------------------------------------- rng */
void ss_rng_seed(struct ss_rng *r, uint64_t seed) { r->s = seed ? seed : 0x9E3779B97F4A7C15ULL; }
uint32_t ss_rand(struct ss_rng *r)
{
    r->s ^= r->s >> 12; r->s ^= r->s << 25; r->s ^= r->s >> 27;
    return (uint32_t)((r->s * 0x2545F4914F6CDD1DULL) >> 32);
}
float ss_randf(struct ss_rng *r) { return (float)(ss_rand(r) >> 8) * (1.0f / 16777216.0f); }
int   ss_randi(struct ss_rng *r, int n) { return n > 0 ? (int)(((uint64_t)ss_rand(r) * (uint64_t)n) >> 32) : 0; }

/* ---------------------------------------------------------------- pgl */
#ifndef SS_NO_GL
#include <GL/gl.h>
void ss_ortho(int w, int h)
{
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, w, h, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}
#endif
