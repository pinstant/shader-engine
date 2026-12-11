/*
 * ss.h - shared helpers for the example screensavers (apps/screensavers):
 * the launch arguments the kernel passes, local time from an IANA zone
 * name, a small random generator and pgl 2D set-up.
 *
 * A screensaver is an app with "type": "app", "category": "screensaver"
 * (docs/screensavers.md). The kernel starts it over the idle dashboard with
 * argv[1] = "tz=<IANA zone> store=<store base URL> [preview=1]" and ends it
 * on the first key, button or stick movement without asking it: it needs no
 * input code, no quit handling and no saves.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef SS_H
#define SS_H

#include <stdint.h>

struct ss_args {
    char tz[48];        /* IANA zone ("Europe/London"), "UTC" if not given */
    char store[96];     /* the console's default store, "" if not given */
    int  preview;       /* started from Settings > Screensaver > Preview */
};
void ss_args_parse(int argc, char **argv, struct ss_args *a);

/* Minutes east of UTC in zone tz at the UTC instant t (Unix seconds),
 * daylight saving included. Unknown zones count as UTC (*known = 0). */
int ss_tz_offset_min(const char *tz, int64_t t, int *known);

struct ss_tm { int year, mon, mday, hour, min, sec, wday, yday; };   /* mon 1-12, wday 0 = Sunday */
void    ss_civil(int64_t t, struct ss_tm *tm);                        /* t: seconds (any zone) */
int64_t ss_from_civil(int year, int mon, int mday, int hour, int min, int sec);
extern const char *const ss_weekday[7], *const ss_month[12];

/* xorshift64*: a fast, decent generator (seed it with the time) */
struct ss_rng { uint64_t s; };
void     ss_rng_seed(struct ss_rng *r, uint64_t seed);
uint32_t ss_rand(struct ss_rng *r);
float    ss_randf(struct ss_rng *r);                 /* [0, 1) */
int      ss_randi(struct ss_rng *r, int n);          /* [0, n) */

/* pgl: pixel coordinates (origin top-left) over a w x h target */
void ss_ortho(int w, int h);

static inline float ss_clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }
static inline float ss_smooth(float t) { t = ss_clampf(t, 0, 1); return t * t * (3 - 2 * t); }

#endif
