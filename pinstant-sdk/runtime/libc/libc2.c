// libc2.c - Pinstant SDK libc: the C99 / POSIX pieces ports kept asking for
// (pinstant-libs compat/pincompat.c bridged them until now): string and
// ctype extras, strerror, struct tm time functions (UTC), "C" locale,
// signal() / raise() without asynchronous signals, and a few stdlib extras.
// File-related additions (freopen, tmpfile, stat, open/read/...) are in
// file.c, next to the FILE implementation.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <locale.h>
#include <signal.h>
#include <limits.h>
#include <stdio.h>

// Weak: a port that still brings its own stand-in (say strerror) keeps it
// without a duplicate-symbol error.
#define W __attribute__((weak))

// ------------------------------------------------------------ ctype
W int iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }
W int isgraph(int c) { return c > 32 && c < 127; }
W int ispunct(int c) { return isgraph(c) && !isalnum(c); }
W int isblank(int c) { return c == ' ' || c == '\t'; }

// ------------------------------------------------------------ string
W size_t strspn(const char *s, const char *a)
{
    size_t n = 0;
    while (s[n] && strchr(a, s[n])) n++;
    return n;
}

W size_t strcspn(const char *s, const char *r)
{
    size_t n = 0;
    while (s[n] && !strchr(r, s[n])) n++;
    return n;
}

W char *strpbrk(const char *s, const char *a)
{
    s += strcspn(s, a);
    return *s ? (char *)s : 0;
}

W int strcoll(const char *a, const char *b) { return strcmp(a, b); }     // "C" locale

W size_t strxfrm(char *d, const char *s, size_t n)
{
    size_t len = strlen(s);
    if (n) { size_t k = len < n - 1 ? len : n - 1; memcpy(d, s, k); d[k] = 0; }
    return len;
}

W char *strtok_r(char *s, const char *delim, char **save)
{
    if (!s) s = *save;
    if (!s) return 0;
    s += strspn(s, delim);
    if (!*s) { *save = 0; return 0; }
    char *e = s + strcspn(s, delim);
    if (*e) { *e = 0; *save = e + 1; }
    else *save = 0;
    return s;
}

W char *strtok(char *s, const char *delim)
{
    static char *save;
    return strtok_r(s, delim, &save);
}

W char *strndup(const char *s, size_t n)
{
    size_t len = strnlen(s, n);
    char *d = malloc(len + 1);
    if (d) { memcpy(d, s, len); d[len] = 0; }
    return d;
}

W void *memrchr(const void *s, int c, size_t n)
{
    const unsigned char *p = (const unsigned char *)s + n;
    while (n--) if (*--p == (unsigned char)c) return (void *)p;
    return 0;
}

W char *strerror(int e)
{
    switch (e) {
    case 0:            return "Success";
    case EPERM:        return "Operation not permitted";
    case ENOENT:       return "No such file or directory";
    case EINTR:        return "Interrupted system call";
    case EIO:          return "Input/output error";
    case EBADF:        return "Bad file descriptor";
    case EAGAIN:       return "Resource temporarily unavailable";
    case ENOMEM:       return "Out of memory";
    case EACCES:       return "Permission denied";
    case EEXIST:       return "File exists";
    case ENOTDIR:      return "Not a directory";
    case EISDIR:       return "Is a directory";
    case EINVAL:       return "Invalid argument";
    case ENFILE:       return "Too many open files in system";
    case EMFILE:       return "Too many open files";
    case EFBIG:        return "File too large";
    case ENOSPC:       return "No space left on device";
    case ESPIPE:       return "Illegal seek";
    case EROFS:        return "Read-only file system";
    case EDOM:         return "Numerical argument out of domain";
    case ERANGE:       return "Numerical result out of range";
    case ENAMETOOLONG: return "File name too long";
    case ENOSYS:       return "Function not implemented";
    case ENOTEMPTY:    return "Directory not empty";
    case EILSEQ:       return "Invalid or incomplete multibyte or wide character";
    default:           return "Unknown error";
    }
}

W void perror(const char *s)
{
    if (s && *s) fprintf(stderr, "%s: %s\n", s, strerror(errno));
    else fprintf(stderr, "%s\n", strerror(errno));
}

// ------------------------------------------------------------ stdlib extras
W long long llabs(long long x) { return x < 0 ? -x : x; }
W div_t   div(int a, int b)       { div_t r = { a / b, a % b }; return r; }
W ldiv_t  ldiv(long a, long b)    { ldiv_t r = { a / b, a % b }; return r; }
W lldiv_t lldiv(long long a, long long b) { lldiv_t r = { a / b, a % b }; return r; }

// long is 64-bit on AArch64, so long long is the same width
W long long strtoll(const char *s, char **end, int base) { return strtol(s, end, base); }
W unsigned long long strtoull(const char *s, char **end, int base) { return strtoul(s, end, base); }
W long long atoll(const char *s) { return atol(s); }
W long double strtold(const char *s, char **end) { return strtod(s, end); }

W void *bsearch(const void *key, const void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    const char *b = base;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = cmp(key, b + mid * sz);
        if (!c) return (void *)(b + mid * sz);
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return 0;
}

// ------------------------------------------------------------ time (UTC)
// There are no time zones: localtime() is gmtime() and mktime() reads the
// fields as UTC (pin_abi.h time_utc is the best-known UTC).
// days since 1970-01-01 of a proleptic Gregorian date (m 1..12)
static long days_from_civil(long y, int m, int d)
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

W struct tm *gmtime_r(const time_t *t, struct tm *tm)
{
    long long s = *t;
    long long days = s / 86400, rem = s % 86400;
    if (rem < 0) { rem += 86400; days--; }
    tm->tm_hour = (int)(rem / 3600);
    tm->tm_min = (int)(rem % 3600 / 60);
    tm->tm_sec = (int)(rem % 60);
    tm->tm_wday = (int)((days % 7 + 11) % 7);          // 1970-01-01 was a Thursday
    long long z = days + 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = yoe + era * 400;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y += m <= 2;
    tm->tm_year = (int)(y - 1900);
    tm->tm_mon = m - 1;
    tm->tm_mday = d;
    tm->tm_yday = (int)(days - days_from_civil((long)y, 1, 1));
    tm->tm_isdst = 0;
    return tm;
}

W struct tm *gmtime(const time_t *t) { static struct tm tm; return gmtime_r(t, &tm); }
W struct tm *localtime_r(const time_t *t, struct tm *tm) { return gmtime_r(t, tm); }
W struct tm *localtime(const time_t *t) { return gmtime(t); }

W time_t timegm(struct tm *tm)
{
    // normalise month into the year, the rest falls out of the day count
    long long mon = tm->tm_mon, y = (long long)tm->tm_year + 1900;
    y += mon / 12; mon %= 12;
    if (mon < 0) { mon += 12; y--; }
    long long days = days_from_civil((long)y, (int)mon + 1, 1) + tm->tm_mday - 1;
    long long s = days * 86400 + (long long)tm->tm_hour * 3600 + (long long)tm->tm_min * 60 + tm->tm_sec;
    time_t r = (time_t)s;
    gmtime_r(&r, tm);                                   // normalised fields, wday, yday
    return r;
}

W time_t mktime(struct tm *tm) { return timegm(tm); }
W double difftime(time_t a, time_t b) { return (double)a - (double)b; }

static const char *const wday_name[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const mon_name[12] = { "January", "February", "March", "April", "May", "June", "July",
                                          "August", "September", "October", "November", "December" };

W size_t strftime(char *s, size_t max, const char *f, const struct tm *t)
{
    size_t n = 0;
    char tmp[64];
#define PUT(str) do { const char *p_ = (str); while (*p_) { if (n + 1 >= max) return 0; s[n++] = *p_++; } } while (0)
    for (; *f; f++) {
        if (*f != '%') { if (n + 1 >= max) return 0; s[n++] = *f; continue; }
        f++;
        if (*f == 'E' || *f == 'O') f++;                 // modifiers: ignored ("C" locale)
        int hr12 = t->tm_hour % 12 ? t->tm_hour % 12 : 12;
        switch (*f) {
        case 'a': snprintf(tmp, sizeof tmp, "%.3s", wday_name[(unsigned)t->tm_wday % 7]); break;
        case 'A': snprintf(tmp, sizeof tmp, "%s", wday_name[(unsigned)t->tm_wday % 7]); break;
        case 'b': case 'h': snprintf(tmp, sizeof tmp, "%.3s", mon_name[(unsigned)t->tm_mon % 12]); break;
        case 'B': snprintf(tmp, sizeof tmp, "%s", mon_name[(unsigned)t->tm_mon % 12]); break;
        case 'c': snprintf(tmp, sizeof tmp, "%.3s %.3s %2d %02d:%02d:%02d %d", wday_name[(unsigned)t->tm_wday % 7],
                           mon_name[(unsigned)t->tm_mon % 12], t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec, t->tm_year + 1900); break;
        case 'C': snprintf(tmp, sizeof tmp, "%02d", (t->tm_year + 1900) / 100); break;
        case 'd': snprintf(tmp, sizeof tmp, "%02d", t->tm_mday); break;
        case 'D': snprintf(tmp, sizeof tmp, "%02d/%02d/%02d", t->tm_mon + 1, t->tm_mday, (t->tm_year + 1900) % 100); break;
        case 'e': snprintf(tmp, sizeof tmp, "%2d", t->tm_mday); break;
        case 'F': snprintf(tmp, sizeof tmp, "%d-%02d-%02d", t->tm_year + 1900, t->tm_mon + 1, t->tm_mday); break;
        case 'H': snprintf(tmp, sizeof tmp, "%02d", t->tm_hour); break;
        case 'I': snprintf(tmp, sizeof tmp, "%02d", hr12); break;
        case 'j': snprintf(tmp, sizeof tmp, "%03d", t->tm_yday + 1); break;
        case 'm': snprintf(tmp, sizeof tmp, "%02d", t->tm_mon + 1); break;
        case 'M': snprintf(tmp, sizeof tmp, "%02d", t->tm_min); break;
        case 'n': snprintf(tmp, sizeof tmp, "\n"); break;
        case 'p': snprintf(tmp, sizeof tmp, "%s", t->tm_hour < 12 ? "AM" : "PM"); break;
        case 'r': snprintf(tmp, sizeof tmp, "%02d:%02d:%02d %s", hr12, t->tm_min, t->tm_sec, t->tm_hour < 12 ? "AM" : "PM"); break;
        case 'R': snprintf(tmp, sizeof tmp, "%02d:%02d", t->tm_hour, t->tm_min); break;
        case 's': { struct tm c = *t; snprintf(tmp, sizeof tmp, "%lld", (long long)timegm(&c)); break; }
        case 'S': snprintf(tmp, sizeof tmp, "%02d", t->tm_sec); break;
        case 't': snprintf(tmp, sizeof tmp, "\t"); break;
        case 'T': case 'X': snprintf(tmp, sizeof tmp, "%02d:%02d:%02d", t->tm_hour, t->tm_min, t->tm_sec); break;
        case 'u': snprintf(tmp, sizeof tmp, "%d", t->tm_wday ? t->tm_wday : 7); break;
        case 'w': snprintf(tmp, sizeof tmp, "%d", t->tm_wday); break;
        case 'x': snprintf(tmp, sizeof tmp, "%02d/%02d/%02d", t->tm_mon + 1, t->tm_mday, (t->tm_year + 1900) % 100); break;
        case 'y': snprintf(tmp, sizeof tmp, "%02d", (t->tm_year + 1900) % 100); break;
        case 'Y': snprintf(tmp, sizeof tmp, "%d", t->tm_year + 1900); break;
        case 'z': snprintf(tmp, sizeof tmp, "+0000"); break;
        case 'Z': snprintf(tmp, sizeof tmp, "UTC"); break;
        case 'U': snprintf(tmp, sizeof tmp, "%02d", (t->tm_yday + 7 - t->tm_wday) / 7); break;
        case 'W': snprintf(tmp, sizeof tmp, "%02d", (t->tm_yday + 7 - (t->tm_wday + 6) % 7) / 7); break;
        case '%': snprintf(tmp, sizeof tmp, "%%"); break;
        case 0: f--; tmp[0] = 0; break;
        default: snprintf(tmp, sizeof tmp, "%%%c", *f); break;
        }
        PUT(tmp);
    }
#undef PUT
    if (n >= max) return 0;
    s[n] = 0;
    return n;
}

W char *asctime(const struct tm *t)
{
    static char b[32];
    strftime(b, sizeof b, "%a %b %e %H:%M:%S %Y\n", t);
    return b;
}

W char *ctime(const time_t *t) { return asctime(gmtime(t)); }

// ------------------------------------------------------------ locale ("C")
static char dot[] = ".", empty[] = "";
static struct lconv c_lconv = {
    .decimal_point = dot, .thousands_sep = empty, .grouping = empty,
    .int_curr_symbol = empty, .currency_symbol = empty, .mon_decimal_point = empty,
    .mon_thousands_sep = empty, .mon_grouping = empty, .positive_sign = empty, .negative_sign = empty,
    .int_frac_digits = CHAR_MAX, .frac_digits = CHAR_MAX, .p_cs_precedes = CHAR_MAX, .p_sep_by_space = CHAR_MAX,
    .n_cs_precedes = CHAR_MAX, .n_sep_by_space = CHAR_MAX, .p_sign_posn = CHAR_MAX, .n_sign_posn = CHAR_MAX,
};

W char *setlocale(int category, const char *locale)
{
    static char c[] = "C";
    if (category < LC_ALL || category > LC_MESSAGES) return 0;
    if (!locale || !*locale || !strcmp(locale, "C") || !strcmp(locale, "POSIX")) return c;
    return 0;                                           // only the "C" locale exists
}

W struct lconv *localeconv(void) { return &c_lconv; }

// ------------------------------------------------------------ signals
// No asynchronous signals: signal() records a handler and raise() calls it.
static void (*handlers[NSIG])(int);

W void (*signal(int sig, void (*fn)(int)))(int)
{
    if (sig <= 0 || sig >= NSIG || sig == SIGKILL || sig == SIGSTOP) { errno = EINVAL; return SIG_ERR; }
    void (*old)(int) = handlers[sig] ? handlers[sig] : SIG_DFL;
    handlers[sig] = fn;
    return old;
}

W int raise(int sig)
{
    if (sig <= 0 || sig >= NSIG) { errno = EINVAL; return -1; }
    void (*h)(int) = handlers[sig];
    if (h == SIG_IGN) return 0;
    if (!h || h == SIG_DFL) {
        if (sig == SIGCHLD || sig == SIGWINCH || sig == SIGURG) return 0;   // default: ignore
        abort();
    }
    handlers[sig] = SIG_DFL;                            // C: reset before the call
    h(sig);
    return 0;
}
