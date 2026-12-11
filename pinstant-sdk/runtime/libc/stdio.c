// SPDX-License-Identifier: MIT
// stdio.c - Pinstant SDK libc: printf family, scanf subset (MIT; relicensed from the Pi400ConsoleProject by its authors).
// From the Pi400ConsoleProject kernel libc. Files: file.c.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>

void (*libc_console_hook)(const char *s);

// ---------------------------------------------------------------- printf
struct out { char *buf; size_t cap, len; };

static void put(struct out *o, char c)
{
    if (o->len + 1 < o->cap) o->buf[o->len] = c;
    o->len++;
}
static void puts_n(struct out *o, const char *s, size_t n) { while (n--) put(o, *s++); }

static void pad(struct out *o, char c, int n) { while (n-- > 0) put(o, c); }

// Emit a formatted field: sign/prefix, then digits, honouring width and flags.
static void field(struct out *o, const char *pre, const char *body, size_t blen,
                  int width, int left, int zero)
{
    int plen = (int)strlen(pre), total = plen + (int)blen;
    if (!left && !zero) pad(o, ' ', width - total);
    puts_n(o, pre, (size_t)plen);
    if (!left && zero) pad(o, '0', width - total);
    puts_n(o, body, blen);
    if (left) pad(o, ' ', width - total);
}

static int utoa_buf(char *t, unsigned long long v, int base, int upper)
{
    const char *dg = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char r[32];
    int k = 0, n = 0;
    do { r[k++] = dg[v % (unsigned)base]; v /= (unsigned)base; } while (v);
    while (k) t[n++] = r[--k];
    return n;
}

// %f body for |x| (no sign), prec digits after the point
static int ftoa_f(char *t, double x, int prec)
{
    if (prec > 17) prec = 17;
    if (x >= 1e18) {                     // too big for the integer path
        int e = 0;
        while (x >= 1e18) { x /= 10; e++; }
        int n = utoa_buf(t, (unsigned long long)x, 10, 0);
        while (e-- && n < 300) t[n++] = '0';
        if (prec) { t[n++] = '.'; while (prec--) t[n++] = '0'; }
        return n;
    }
    double scale = 1;
    for (int i = 0; i < prec; i++) scale *= 10;
    unsigned long long ip = (unsigned long long)x;
    double frac = x - (double)ip;
    unsigned long long fp = (unsigned long long)(frac * scale + 0.5);
    if ((double)fp >= scale) { ip++; fp -= (unsigned long long)scale; }
    int n = utoa_buf(t, ip, 10, 0);
    if (prec) {
        t[n++] = '.';
        char r[24];
        int k = utoa_buf(r, fp, 10, 0);
        for (int i = k; i < prec; i++) t[n++] = '0';
        memcpy(t + n, r, (size_t)k);
        n += k;
    }
    return n;
}

static int ftoa_e(char *t, double x, int prec, int upper)
{
    int e = 0;
    if (x != 0) {
        while (x >= 10) { x /= 10; e++; }
        while (x < 1) { x *= 10; e--; }
    }
    int n = ftoa_f(t, x, prec);
    if (t[0] == '1' && t[1] == '0' && (n == 2 || t[2] == '.')) {   // rounded up to 10
        n = ftoa_f(t, x / 10, prec);
        e++;
    }
    t[n++] = upper ? 'E' : 'e';
    t[n++] = e < 0 ? '-' : '+';
    if (e < 0) e = -e;
    if (e < 10) t[n++] = '0';
    n += utoa_buf(t + n, (unsigned)e, 10, 0);
    return n;
}

int vsnprintf(char *s, size_t cap, const char *f, va_list ap)
{
    struct out o = { s, cap, 0 };
    char t[340];
    for (; *f; f++) {
        if (*f != '%') { put(&o, *f); continue; }
        f++;
        int left = 0, zero = 0, plus = 0, space = 0, alt = 0;
        for (;; f++) {
            if (*f == '-') left = 1;
            else if (*f == '0') zero = 1;
            else if (*f == '+') plus = 1;
            else if (*f == ' ') space = 1;
            else if (*f == '#') alt = 1;
            else break;
        }
        int width = 0, prec = -1;
        if (*f == '*') { width = va_arg(ap, int); if (width < 0) { left = 1; width = -width; } f++; }
        else while (isdigit((unsigned char)*f)) width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            f++; prec = 0;
            if (*f == '*') { prec = va_arg(ap, int); f++; }
            else while (isdigit((unsigned char)*f)) prec = prec * 10 + (*f++ - '0');
        }
        int lng = 0;
        for (;; f++) {
            if (*f == 'l') lng++;
            else if (*f == 'z' || *f == 'j' || *f == 't') lng = 2;
            else if (*f == 'h') ;
            else break;
        }
        if (left) zero = 0;
        char c = *f;
        const char *pre = "";
        int n;
        switch (c) {
        case 'd': case 'i': {
            long long v = lng >= 2 ? va_arg(ap, long long) : lng == 1 ? va_arg(ap, long) : va_arg(ap, int);
            unsigned long long u = v < 0 ? (unsigned long long)-v : (unsigned long long)v;
            pre = v < 0 ? "-" : plus ? "+" : space ? " " : "";
            n = utoa_buf(t, u, 10, 0);
            if (prec >= 0) { zero = 0; if (prec == 0 && u == 0) n = 0;
                if (n < prec) { memmove(t + prec - n, t, (size_t)n); memset(t, '0', (size_t)(prec - n)); n = prec; } }
            field(&o, pre, t, (size_t)n, width, left, zero);
            break;
        }
        case 'u': case 'x': case 'X': case 'o': case 'p': {
            unsigned long long u;
            int base = c == 'o' ? 8 : c == 'u' ? 10 : 16;
            if (c == 'p') { u = (uintptr_t)va_arg(ap, void *); pre = "0x"; }
            else u = lng >= 2 ? va_arg(ap, unsigned long long) : lng == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
            if (alt && u && base == 16) pre = c == 'X' ? "0X" : "0x";
            n = utoa_buf(t, u, base, c == 'X');
            if (prec >= 0) { zero = 0;
                if (n < prec) { memmove(t + prec - n, t, (size_t)n); memset(t, '0', (size_t)(prec - n)); n = prec; } }
            field(&o, pre, t, (size_t)n, width, left, zero);
            break;
        }
        case 'c':
            t[0] = (char)va_arg(ap, int);
            field(&o, "", t, 1, width, left, 0);
            break;
        case 's': {
            const char *str = va_arg(ap, const char *);
            if (!str) str = "(null)";
            size_t l = prec >= 0 ? strnlen(str, (size_t)prec) : strlen(str);
            field(&o, "", str, l, width, left, 0);
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': {
            double v = va_arg(ap, double);
            if (prec < 0) prec = 6;
            int neg = v < 0 || (v == 0 && 1 / v < 0);
            if (neg) v = -v;
            pre = neg ? "-" : plus ? "+" : space ? " " : "";
            if (v != v) { n = 3; memcpy(t, "nan", 3); zero = 0; }
            else if (v > 1.7976931348623157e308) { n = 3; memcpy(t, "inf", 3); zero = 0; }
            else if (c == 'f' || c == 'F') n = ftoa_f(t, v, prec);
            else if (c == 'e' || c == 'E') n = ftoa_e(t, v, prec, c == 'E');
            else {
                if (prec == 0) prec = 1;
                int e = 0;
                double w = v;
                if (w != 0) { while (w >= 10) { w /= 10; e++; } while (w < 1) { w *= 10; e--; } }
                if (e < -4 || e >= prec) n = ftoa_e(t, v, prec - 1, c == 'G');
                else n = ftoa_f(t, v, prec - 1 - e);
                if (!alt) {                     // strip trailing zeros
                    char *ep = memchr(t, 'e', (size_t)n);
                    if (!ep) ep = memchr(t, 'E', (size_t)n);
                    int mant = ep ? (int)(ep - t) : n;
                    if (memchr(t, '.', (size_t)mant)) {
                        int m = mant;
                        while (m > 0 && t[m - 1] == '0') m--;
                        if (m > 0 && t[m - 1] == '.') m--;
                        memmove(t + m, t + mant, (size_t)(n - mant));
                        n -= mant - m;
                    }
                }
            }
            field(&o, pre, t, (size_t)n, width, left, zero);
            break;
        }
        case '%': put(&o, '%'); break;
        case 0: f--; break;
        default: put(&o, '%'); put(&o, c); break;
        }
    }
    if (cap) o.buf[o.len < cap ? o.len : cap - 1] = 0;
    return (int)o.len;
}

int vsprintf(char *s, const char *f, va_list ap) { return vsnprintf(s, (size_t)1 << 30, f, ap); }
int snprintf(char *s, size_t n, const char *f, ...) { va_list ap; va_start(ap, f); int r = vsnprintf(s, n, f, ap); va_end(ap); return r; }
int sprintf(char *s, const char *f, ...) { va_list ap; va_start(ap, f); int r = vsprintf(s, f, ap); va_end(ap); return r; }

int vprintf(const char *f, va_list ap)
{
    char b[1024];
    int r = vsnprintf(b, sizeof b, f, ap);
    if (libc_console_hook) libc_console_hook(b);
    return r;
}
int printf(const char *f, ...) { va_list ap; va_start(ap, f); int r = vprintf(f, ap); va_end(ap); return r; }
int puts(const char *s) { if (libc_console_hook) { libc_console_hook(s); libc_console_hook("\n"); } return 0; }
int putchar(int c) { char b[2] = { (char)c, 0 }; if (libc_console_hook) libc_console_hook(b); return c; }

// ---------------------------------------------------------------- scanf
// Subset: %d %i %u %x %f %g %e %s %c %[set] %[^set] %n %%; %* and widths
// supported; whitespace in the format skips any whitespace.
struct src { int (*get)(void *); void (*unget)(int, void *); void *ctx; int count; };

static int s_get(void *c) { const char **p = c; return **p ? (unsigned char)*(*p)++ : EOF; }
static void s_unget(int ch, void *c) { const char **p = c; if (ch != EOF) (*p)--; }
static int f_get(void *c) { return fgetc((FILE *)c); }
static void f_unget(int ch, void *c) { ungetc(ch, (FILE *)c); }

static int sget(struct src *s) { int ch = s->get(s->ctx); if (ch != EOF) s->count++; return ch; }
static void sunget(struct src *s, int ch) { if (ch != EOF) { s->count--; s->unget(ch, s->ctx); } }

static int vscan(struct src *s, const char *f, va_list ap)
{
    int assigned = 0, ch;
    for (; *f; f++) {
        if (isspace((unsigned char)*f)) {
            while ((ch = sget(s)) != EOF && isspace(ch)) ;
            sunget(s, ch);
            continue;
        }
        if (*f != '%') {
            ch = sget(s);
            if (ch != (unsigned char)*f) { sunget(s, ch); return assigned; }
            continue;
        }
        f++;
        int skip = 0, width = 0, lng = 0;
        if (*f == '*') { skip = 1; f++; }
        while (isdigit((unsigned char)*f)) width = width * 10 + (*f++ - '0');
        while (*f == 'l' || *f == 'h') { if (*f == 'l') lng++; f++; }
        char c = *f;
        if (c != 'c' && c != '[' && c != 'n') {
            while ((ch = sget(s)) != EOF && isspace(ch)) ;
            sunget(s, ch);
        }
        char tok[256];
        int n = 0, max = width ? width : (int)sizeof tok - 1;
        if (max > (int)sizeof tok - 1) max = (int)sizeof tok - 1;
        if (c == 'c') {
            if (!width) max = 1;
            while (n < max && (ch = sget(s)) != EOF) tok[n++] = (char)ch;
            if (n < max) return assigned ? assigned : EOF;
            if (!skip) { memcpy(va_arg(ap, char *), tok, (size_t)n); assigned++; }
            continue;
        }
        if (c == 'n') {
            if (!skip) *va_arg(ap, int *) = s->count;
            continue;
        }
        if (c == '[') {                       // scanset: %[abc] %[^ ] %[]x] %[a-z]
            unsigned char set[256];
            int neg = 0;
            memset(set, 0, sizeof set);
            f++;
            if (*f == '^') { neg = 1; f++; }
            if (*f == ']') { set[']'] = 1; f++; }
            for (; *f && *f != ']'; f++) {
                if (f[1] == '-' && f[2] && f[2] != ']') {
                    for (int k = (unsigned char)f[0]; k <= (unsigned char)f[2]; k++) set[k] = 1;
                    f += 2;
                } else set[(unsigned char)*f] = 1;
            }
            if (!*f) return assigned;          // unterminated set
            while (n < max && (ch = sget(s)) != EOF && (set[ch] != neg)) tok[n++] = (char)ch;
            if (n < max || ch != EOF) { if (n < max) sunget(s, ch); }
            if (!n) return assigned ? assigned : (ch == EOF ? EOF : 0);
            tok[n] = 0;
            if (!skip) { memcpy(va_arg(ap, char *), tok, (size_t)n + 1); assigned++; }
            continue;
        }
        if (c == '%') {
            ch = sget(s);
            if (ch != '%') { sunget(s, ch); return assigned; }
            continue;
        }
        while (n < max && (ch = sget(s)) != EOF && !isspace(ch)) {
            if (c != 's') {                  // numeric: stop at junk
                int ok = isdigit(ch) || ch == '-' || ch == '+' ||
                         ((c == 'x' || c == 'i') && (isxdigit(ch) || ch == 'x' || ch == 'X')) ||
                         ((c == 'f' || c == 'g' || c == 'e') && (ch == '.' || ch == 'e' || ch == 'E'));
                if (!ok) break;
            }
            tok[n++] = (char)ch;
        }
        if (n < max) sunget(s, ch);
        tok[n] = 0;
        if (!n) return assigned ? assigned : (ch == EOF ? EOF : 0);
        if (skip) continue;
        switch (c) {
        case 'd': case 'i': case 'u': case 'x': {
            long v = strtol(tok, 0, c == 'x' ? 16 : c == 'i' ? 0 : 10);
            if (lng) *va_arg(ap, long *) = v; else *va_arg(ap, int *) = (int)v;
            break;
        }
        case 'f': case 'g': case 'e': {
            double v = strtod(tok, 0);
            if (lng) *va_arg(ap, double *) = v; else *va_arg(ap, float *) = (float)v;
            break;
        }
        case 's': memcpy(va_arg(ap, char *), tok, (size_t)n + 1); break;
        default: return assigned;
        }
        assigned++;
    }
    return assigned;
}

int sscanf(const char *str, const char *fmt, ...)
{
    const char *p = str;
    struct src s = { s_get, s_unget, &p, 0 };
    va_list ap; va_start(ap, fmt);
    int r = vscan(&s, fmt, ap);
    va_end(ap);
    return r;
}
int vfscanf(FILE *f, const char *fmt, va_list ap)
{
    struct src s = { f_get, f_unget, f, 0 };
    return vscan(&s, fmt, ap);
}
int fscanf(FILE *f, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int r = vfscanf(f, fmt, ap);
    va_end(ap);
    return r;
}

