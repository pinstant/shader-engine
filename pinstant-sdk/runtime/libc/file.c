// file.c - Pinstant SDK libc: FILE streams on the kernel's sandboxed file
// API (pin_abi.h fs_*), plus read-only in-memory blobs (ramfs_add).
//
// Path rules (docs/files-and-saves.md):
//   "save:/x", "/save/x"  -> the game's save folder only (read-write)
//   "game:/x", "/game/x"  -> the game's install folder only (read-only)
//   anything else ("x", "./x", "/x") is an OVERLAY of both: reads look in
//   the save folder first, then the game folder; writes, renames and
//   removes go to the save folder. So a port that writes "id1/config.cfg"
//   next to its data just works: the file lands in saves/<id>/id1/.
// Writing is crash-safe: fopen(..., "w") writes "<name>.pin-tmp" and
// fclose() syncs it and renames it over <name>. Parent folders in the save
// folder are created on demand.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <pinstant/pin_abi.h>

extern const struct pin_abi *__pin_abi;
extern void (*libc_console_hook)(const char *s);

#define BUFSZ 16384
#define TMP_SUFFIX ".pin-tmp"

enum { K_STD, K_BLOB, K_FD };
enum { B_NONE, B_READ, B_WRITE };

struct libc_file {
    int kind;
    int readable, writable, append;
    int eof, err, ungot;
    // K_BLOB
    const uint8_t *data;
    size_t size;
    // K_FD
    int fd;
    uint32_t root;
    int64_t pos;            // logical position
    uint8_t *buf;
    int bmode;              // B_*
    int64_t bstart;         // file offset of buf[0]
    size_t blen;            // valid bytes (read) / pending bytes (write)
    char *final_name;       // atomic write: rename tmp -> final_name at fclose
    int unlink_at_close;    // tmpfile(): drop the data at fclose instead
    char opened_path[400];  // normalized at open; root records actual overlay choice
};

static FILE std_streams[3] = {
    { K_STD, 1, 0, 0, 0, 0, -1 }, { K_STD, 0, 1, 0, 0, 0, -1 }, { K_STD, 0, 1, 0, 0, 0, -1 } };
FILE *stdin = &std_streams[0], *stdout = &std_streams[1], *stderr = &std_streams[2];

static int to_errno(int e)
{
    switch (e) {
    case PIN_E_NOENT: return ENOENT;
    case PIN_E_NOMEM: return ENOMEM;
    case PIN_E_EXIST: return EEXIST;
    case PIN_E_ACCES: return EACCES;
    case PIN_E_NOSPC: return ENOSPC;
    case PIN_E_BADF:  return EBADF;
    case PIN_E_ISDIR: return EISDIR;
    case PIN_E_NOTDIR: return ENOTDIR;
    case PIN_E_NAMETOOLONG: return ENAMETOOLONG;
    case PIN_E_INVAL: return EINVAL;
    default:          return EIO;
    }
}

// ------------------------------------------------------------ RAM blobs
#define RAMFS_MAX 32
static struct { char name[128]; const void *data; size_t size; } blobs[RAMFS_MAX];

// Strip "./" and leading '/'; collapse "//". Result in out (cap bytes).
// Returns the root selector: -1 overlay, PIN_ROOT_GAME, PIN_ROOT_SAVE.
static int norm(const char *in, char *out, size_t cap)
{
    int root = -1;
    if (!strncmp(in, "save:", 5)) { root = PIN_ROOT_SAVE; in += 5; }
    else if (!strncmp(in, "game:", 5)) { root = PIN_ROOT_GAME; in += 5; }
    else if (!strncmp(in, "/save/", 6)) { root = PIN_ROOT_SAVE; in += 6; }
    else if (!strncmp(in, "/game/", 6)) { root = PIN_ROOT_GAME; in += 6; }
    size_t n = 0;
    while (*in) {
        while (*in == '/') in++;
        if (in[0] == '.' && (in[1] == '/' || in[1] == 0)) { in += in[1] ? 2 : 1; continue; }
        if (!*in) break;
        if (n && n + 1 < cap) out[n++] = '/';
        while (*in && *in != '/') { if (n + 1 < cap) out[n++] = *in; in++; }
    }
    out[n] = 0;
    return root;
}

int ramfs_add(const char *name, void *data, size_t size)
{
    char p[128];
    norm(name, p, sizeof p);
    int free_i = -1;
    for (int i = 0; i < RAMFS_MAX; i++) {
        if (blobs[i].data && !strcasecmp(blobs[i].name, p)) { free_i = i; break; }
        if (!blobs[i].data && free_i < 0) free_i = i;
    }
    if (free_i < 0) return -1;
    strncpy(blobs[free_i].name, p, sizeof blobs[free_i].name - 1);
    blobs[free_i].data = data;
    blobs[free_i].size = size;
    return 0;
}

static int blob_find(const char *p)
{
    for (int i = 0; i < RAMFS_MAX; i++)
        if (blobs[i].data && !strcasecmp(blobs[i].name, p)) return i;
    return -1;
}

long ramfs_size(const char *name)
{
    char p[128];
    norm(name, p, sizeof p);
    int i = blob_find(p);
    return i < 0 ? -1 : (long)blobs[i].size;
}

// ------------------------------------------------------------ helpers
static int mkdirs(const char *path)          // parents of path in the save root
{
    char d[512];
    size_t n = strlen(path);
    if (n >= sizeof d) return PIN_E_NAMETOOLONG;
    memcpy(d, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (d[i] != '/') continue;
        d[i] = 0;
        struct pin_stat st;
        if (__pin_abi->fs_stat(PIN_ROOT_SAVE, d, &st) < 0) {
            int r = __pin_abi->fs_mkdir(PIN_ROOT_SAVE, d);
            if (r < 0 && r != PIN_E_EXIST) return r;
        }
        d[i] = '/';
    }
    return 0;
}

static int exists(uint32_t root, const char *p)
{
    struct pin_stat st;
    return __pin_abi->fs_stat(root, p, &st) >= 0 && st.type == PIN_FT_FILE;
}

static int flush_write(FILE *f)
{
    if (f->bmode != B_WRITE || !f->blen) { if (f->bmode == B_WRITE) f->bmode = B_NONE; return 0; }
    if (__pin_abi->fs_seek(f->fd, f->bstart, PIN_SEEK_SET) < 0) { f->err = 1; return -1; }
    size_t done = 0;
    while (done < f->blen) {
        int64_t w = __pin_abi->fs_write(f->fd, f->buf + done, f->blen - done);
        if (w <= 0) { f->err = 1; errno = to_errno((int)w); return -1; }
        done += (size_t)w;
    }
    f->blen = 0;
    f->bmode = B_NONE;
    return 0;
}

// ------------------------------------------------------------ fopen/fclose
FILE *fopen(const char *name, const char *mode)
{
    if (!name || !mode) { errno = EINVAL; return 0; }
    char p[400];
    int root = norm(name, p, sizeof p);
    int r = mode[0] == 'r', w = mode[0] == 'w', a = mode[0] == 'a';
    int plus = strchr(mode, '+') != 0;
    if (!r && !w && !a) { errno = EINVAL; return 0; }

    FILE *f = calloc(1, sizeof *f);
    if (!f) { errno = ENOMEM; return 0; }
    memcpy(f->opened_path, p, strlen(p) + 1);
    f->ungot = -1;
    f->readable = r || plus;
    f->writable = w || a || plus;
    f->append = a;

    if (r && !plus) {
        int bi = root < 0 ? blob_find(p) : -1;
        if (bi >= 0) {
            f->kind = K_BLOB;
            f->data = blobs[bi].data;
            f->size = blobs[bi].size;
            return f;
        }
    }
    if (!__pin_abi) { free(f); errno = EIO; return 0; }

    f->kind = K_FD;
    int fd;
    if (!f->writable) {
        if (root >= 0) fd = __pin_abi->fs_open((uint32_t)root, p, PIN_O_READ), f->root = (uint32_t)root;
        else {
            fd = __pin_abi->fs_open(PIN_ROOT_SAVE, p, PIN_O_READ);
            f->root = PIN_ROOT_SAVE;
            if (fd < 0) { fd = __pin_abi->fs_open(PIN_ROOT_GAME, p, PIN_O_READ); f->root = PIN_ROOT_GAME; }
        }
    } else {
        if (root == PIN_ROOT_GAME) { free(f); errno = EACCES; return 0; }
        f->root = PIN_ROOT_SAVE;
        if (w) {
            mkdirs(p);
            size_t n = strlen(p);
            f->final_name = malloc(n + 1);
            char *tmp = malloc(n + sizeof TMP_SUFFIX);
            if (!f->final_name || !tmp) { free(f->final_name); free(tmp); free(f); errno = ENOMEM; return 0; }
            memcpy(f->final_name, p, n + 1);
            memcpy(tmp, p, n);
            memcpy(tmp + n, TMP_SUFFIX, sizeof TMP_SUFFIX);
            fd = __pin_abi->fs_open(PIN_ROOT_SAVE, tmp, PIN_O_READ | PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
            free(tmp);
        } else {
            uint32_t fl = PIN_O_READ | PIN_O_WRITE | (a ? PIN_O_CREATE : 0);
            if (a || plus) mkdirs(p);
            // "a"/"r+" on a file that so far only exists in the game folder:
            // start from a copy of it in the save folder.
            if (root < 0 && !exists(PIN_ROOT_SAVE, p) && exists(PIN_ROOT_GAME, p)) {
                int src = __pin_abi->fs_open(PIN_ROOT_GAME, p, PIN_O_READ);
                int dst = __pin_abi->fs_open(PIN_ROOT_SAVE, p, PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC);
                if (src >= 0 && dst >= 0) {
                    uint8_t tmpb[4096];
                    int64_t k;
                    while ((k = __pin_abi->fs_read(src, tmpb, sizeof tmpb)) > 0) __pin_abi->fs_write(dst, tmpb, (uint64_t)k);
                }
                if (src >= 0) __pin_abi->fs_close(src);
                if (dst >= 0) __pin_abi->fs_close(dst);
            }
            fd = __pin_abi->fs_open(PIN_ROOT_SAVE, p, fl);
        }
    }
    if (fd < 0) { errno = to_errno(fd); free(f->final_name); free(f); return 0; }
    f->fd = fd;
    if (a) {
        int64_t end = __pin_abi->fs_seek(fd, 0, PIN_SEEK_END);
        f->pos = end > 0 ? end : 0;
    }
    return f;
}

int pin_file_same_path(FILE *a, FILE *b)
{
    if (!a || !b || a->kind == K_STD || b->kind == K_STD) return 0;
    if (a->kind != b->kind) return 0;
    if (a->kind == K_BLOB) return a->data == b->data && a->size == b->size;
    return a->root == b->root && !strcasecmp(a->opened_path, b->opened_path);
}

int fflush(FILE *f)
{
    if (!f) return 0;
    if (f->kind != K_FD) return 0;
    return flush_write(f) ? EOF : 0;
}

static void fd_forget(FILE *f);

// Close what f has open; f itself stays (freopen reuses it).
static int close_impl(FILE *f)
{
    int ret = 0;
    if (f->kind == K_FD) {
        if (flush_write(f)) ret = EOF;
        if (f->final_name) {
            if (__pin_abi->fs_sync(f->fd) < 0) ret = EOF;
            __pin_abi->fs_close(f->fd);
            char *tmp = malloc(strlen(f->final_name) + sizeof TMP_SUFFIX);
            if (tmp) {
                strcpy(tmp, f->final_name);
                strcat(tmp, TMP_SUFFIX);
                if (f->unlink_at_close) {
                    __pin_abi->fs_remove(PIN_ROOT_SAVE, tmp);
                } else if (ret == 0 && !f->err) {
                    if (__pin_abi->fs_rename(PIN_ROOT_SAVE, tmp, f->final_name) < 0) ret = EOF;
                } else {
                    __pin_abi->fs_remove(PIN_ROOT_SAVE, tmp);   // keep the old file
                }
                free(tmp);
            } else ret = EOF;
            free(f->final_name);
        } else {
            if (f->writable && __pin_abi->fs_sync(f->fd) < 0) ret = EOF;
            __pin_abi->fs_close(f->fd);
        }
        free(f->buf);
    }
    return ret;
}

int fclose(FILE *f)
{
    if (!f || f->kind == K_STD) return 0;
    fd_forget(f);
    int ret = close_impl(f);
    if (f >= std_streams && f < std_streams + 3) { memset(f, 0, sizeof *f); f->kind = K_STD; f->ungot = -1; }   // a freopen'ed std stream
    else free(f);
    return ret;
}

// ------------------------------------------------------------ read/write
static size_t fd_read(FILE *f, uint8_t *d, size_t want)
{
    size_t got = 0;
    if (f->bmode == B_WRITE && flush_write(f)) return 0;
    while (got < want) {
        // from the buffer
        if (f->bmode == B_READ && f->pos >= f->bstart && f->pos < f->bstart + (int64_t)f->blen) {
            size_t off = (size_t)(f->pos - f->bstart);
            size_t k = f->blen - off;
            if (k > want - got) k = want - got;
            memcpy(d + got, f->buf + off, k);
            got += k;
            f->pos += (int64_t)k;
            continue;
        }
        size_t left = want - got;
        if (__pin_abi->fs_seek(f->fd, f->pos, PIN_SEEK_SET) < 0) { f->err = 1; break; }
        if (left >= BUFSZ) {                    // big read: straight into the caller's memory
            int64_t k = __pin_abi->fs_read(f->fd, d + got, left);
            if (k < 0) { f->err = 1; errno = to_errno((int)k); break; }
            if (k == 0) { f->eof = 1; break; }
            got += (size_t)k;
            f->pos += k;
            continue;
        }
        if (!f->buf && !(f->buf = malloc(BUFSZ))) { f->err = 1; break; }
        int64_t k = __pin_abi->fs_read(f->fd, f->buf, BUFSZ);
        if (k < 0) { f->err = 1; errno = to_errno((int)k); f->bmode = B_NONE; break; }
        if (k == 0) { f->eof = 1; f->bmode = B_NONE; break; }
        f->bmode = B_READ;
        f->bstart = f->pos;
        f->blen = (size_t)k;
    }
    return got;
}

size_t fread(void *p, size_t sz, size_t n, FILE *f)
{
    if (!f || !sz || !n || !f->readable) return 0;
    size_t want = sz * n, got = 0;
    uint8_t *d = p;
    if (f->ungot >= 0) { d[got++] = (uint8_t)f->ungot; f->ungot = -1; f->pos++; }
    if (f->kind == K_BLOB) {
        size_t pos = (size_t)f->pos;
        size_t avail = pos < f->size ? f->size - pos : 0;
        size_t k = want - got < avail ? want - got : avail;
        memcpy(d + got, f->data + pos, k);
        f->pos += (int64_t)k;
        got += k;
        if (got < want) f->eof = 1;
        return got / sz;
    }
    if (f->kind != K_FD) return 0;
    got += fd_read(f, d + got, want - got);
    if (got < want) f->eof = 1;
    return got / sz;
}

size_t fwrite(const void *p, size_t sz, size_t n, FILE *f)
{
    if (!f || !sz || !n) return 0;
    size_t len = sz * n;
    if (f->kind == K_STD) {                     // stdout / stderr -> kernel log
        char b[256];
        const char *s = p;
        while (len) {
            size_t k = len < sizeof b - 1 ? len : sizeof b - 1;
            memcpy(b, s, k); b[k] = 0;
            if (libc_console_hook) libc_console_hook(b);
            s += k; len -= k;
        }
        return n;
    }
    if (f->kind != K_FD || !f->writable) { if (f) f->err = 1; return 0; }
    f->ungot = -1;
    if (f->append) {
        if (flush_write(f)) return 0;
        int64_t end = __pin_abi->fs_seek(f->fd, 0, PIN_SEEK_END);
        if (end >= 0) f->pos = end;
    }
    if (f->bmode == B_READ) f->bmode = B_NONE;
    // append to the pending write buffer if contiguous
    if (f->bmode == B_WRITE && f->pos != f->bstart + (int64_t)f->blen && flush_write(f)) return 0;
    if (!f->buf && !(f->buf = malloc(BUFSZ))) { f->err = 1; return 0; }
    const uint8_t *s = p;
    size_t done = 0;
    while (done < len) {
        if (f->bmode != B_WRITE) { f->bmode = B_WRITE; f->bstart = f->pos; f->blen = 0; }
        size_t k = BUFSZ - f->blen;
        if (k > len - done) k = len - done;
        memcpy(f->buf + f->blen, s + done, k);
        f->blen += k;
        f->pos += (int64_t)k;
        done += k;
        if (f->blen == BUFSZ && flush_write(f)) return done / sz;
    }
    return n;
}

int fseek(FILE *f, long off, int wh)
{
    if (!f || f->kind == K_STD) return -1;
    int64_t base;
    if (wh == SEEK_SET) base = 0;
    else if (wh == SEEK_CUR) base = f->pos - (f->ungot >= 0);
    else if (f->kind == K_BLOB) base = (int64_t)f->size;
    else {
        if (flush_write(f)) return -1;
        base = __pin_abi->fs_seek(f->fd, 0, PIN_SEEK_END);
        if (base < 0) return -1;
    }
    if (base + off < 0) { errno = EINVAL; return -1; }
    if (f->kind == K_FD && f->bmode == B_WRITE && base + off != f->pos && flush_write(f)) return -1;
    f->pos = base + off;
    f->eof = 0;
    f->ungot = -1;
    return 0;
}

long ftell(FILE *f)
{
    if (!f || f->kind == K_STD) return -1;
    return (long)f->pos - (f->ungot >= 0);
}
int  feof(FILE *f) { return f ? f->eof : 1; }
int  ferror(FILE *f) { return f ? f->err : 1; }
void clearerr(FILE *f) { if (f) { f->eof = 0; f->err = 0; } }
void rewind(FILE *f) { fseek(f, 0, SEEK_SET); clearerr(f); }

int fgetc(FILE *f)
{
    if (!f) return EOF;
    if (f->ungot >= 0) { int c = f->ungot; f->ungot = -1; f->pos++; return c; }
    unsigned char c;
    if (f->kind == K_BLOB) {
        if ((size_t)f->pos >= f->size) { f->eof = 1; return EOF; }
        return f->data[f->pos++];
    }
    if (f->kind != K_FD) return EOF;
    // fast path: inside the read buffer
    if (f->bmode == B_READ && f->pos >= f->bstart && f->pos < f->bstart + (int64_t)f->blen)
        return f->buf[f->pos++ - f->bstart];
    if (fd_read(f, &c, 1) != 1) { f->eof = 1; return EOF; }
    return c;
}
int getc(FILE *f) { return fgetc(f); }
int ungetc(int c, FILE *f)
{
    if (!f || c == EOF || f->ungot >= 0 || f->pos == 0) return EOF;
    f->ungot = c & 0xff;
    f->pos--;
    f->eof = 0;
    return c;
}

char *fgets(char *s, int n, FILE *f)
{
    int i = 0;
    while (i < n - 1) {
        int c = fgetc(f);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (!i) return 0;
    s[i] = 0;
    return s;
}

int fputc(int c, FILE *f) { char ch = (char)c; return fwrite(&ch, 1, 1, f) ? c : EOF; }
int putc(int c, FILE *f) { return fputc(c, f); }
int fputs(const char *s, FILE *f) { size_t n = strlen(s); return !n || fwrite(s, 1, n, f) ? 0 : EOF; }

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    va_list aq;
    va_copy(aq, ap);
    int n = vsnprintf(0, 0, fmt, aq);
    va_end(aq);
    char sb[512], *b = n < (int)sizeof sb ? sb : malloc((size_t)n + 1);
    if (!b) return -1;
    vsnprintf(b, (size_t)n + 1, fmt, ap);
    fwrite(b, 1, (size_t)n, f);
    if (b != sb) free(b);
    return n;
}
int fprintf(FILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(f, fmt, ap); va_end(ap); return r; }

// ------------------------------------------------------------ namespace ops
int remove(const char *name)
{
    char p[400];
    int root = norm(name, p, sizeof p);
    if (root == PIN_ROOT_GAME || !__pin_abi) { errno = EACCES; return -1; }
    int r = __pin_abi->fs_remove(PIN_ROOT_SAVE, p);
    if (r < 0) { errno = to_errno(r); return -1; }
    return 0;
}
int unlink(const char *name) { return remove(name); }

int rename(const char *a, const char *b)
{
    char pa[400], pb[400];
    int ra = norm(a, pa, sizeof pa), rb = norm(b, pb, sizeof pb);
    if (ra == PIN_ROOT_GAME || rb == PIN_ROOT_GAME || !__pin_abi) { errno = EACCES; return -1; }
    mkdirs(pb);
    int r = __pin_abi->fs_rename(PIN_ROOT_SAVE, pa, pb);
    if (r < 0) { errno = to_errno(r); return -1; }
    return 0;
}

int mkdir(const char *name, int mode)
{
    (void)mode;
    char p[400];
    int root = norm(name, p, sizeof p);
    if (root == PIN_ROOT_GAME || !__pin_abi) { errno = EACCES; return -1; }
    mkdirs(p);
    int r = __pin_abi->fs_mkdir(PIN_ROOT_SAVE, p);
    if (r < 0) { errno = to_errno(r); return -1; }
    return 0;
}

int access(const char *name, int mode)
{
    (void)mode;
    char p[400];
    int root = norm(name, p, sizeof p);
    if (root < 0 && blob_find(p) >= 0) return 0;
    if (!__pin_abi) return -1;
    struct pin_stat st;
    if (root >= 0) return __pin_abi->fs_stat((uint32_t)root, p, &st) < 0 ? -1 : 0;
    if (__pin_abi->fs_stat(PIN_ROOT_SAVE, p, &st) >= 0) return 0;
    return __pin_abi->fs_stat(PIN_ROOT_GAME, p, &st) < 0 ? -1 : 0;
}

// ------------------------------------------------------------ more stdio
// (weak, like libc2.c: ports with their own stand-ins still link)
#define W __attribute__((weak))
W FILE *freopen(const char *name, const char *mode, FILE *f)
{
    if (!f) { errno = EINVAL; return 0; }
    if (!name) return f;                                   // mode change only: nothing to do
    FILE *n = fopen(name, mode);
    int is_std = f >= std_streams && f < std_streams + 3;
    fd_forget(f);
    if (f->kind != K_STD) close_impl(f);
    if (!n) {
        if (is_std) { memset(f, 0, sizeof *f); f->kind = K_STD; f->ungot = -1; }
        else free(f);
        return 0;
    }
    *f = *n;                                               // f keeps its address (stdout etc.)
    free(n);
    return f;
}

static unsigned tmp_seq;

W char *tmpnam(char *s)
{
    static char b[L_tmpnam];
    char *o = s ? s : b;
    for (int tries = 0; tries < TMP_MAX; tries++) {
        snprintf(o, L_tmpnam, "save:/tmp/pin-tmp%u", ++tmp_seq);
        if (access(o, F_OK) < 0) return o;
    }
    return 0;
}

W FILE *tmpfile(void)
{
    char n[L_tmpnam];
    if (!tmpnam(n)) { errno = EEXIST; return 0; }
    FILE *f = fopen(n, "w+");
    if (f) f->unlink_at_close = 1;
    return f;
}

W int  setvbuf(FILE *f, char *buf, int mode, size_t size) { (void)buf; (void)size; return f && mode >= _IOFBF && mode <= _IONBF ? 0 : -1; }
W void setbuf(FILE *f, char *buf) { (void)f; (void)buf; }
W int   fseeko(FILE *f, off_t off, int whence) { return fseek(f, (long)off, whence); }
W off_t ftello(FILE *f) { return (off_t)ftell(f); }
W int getchar(void) { return EOF; }

// ------------------------------------------------------------ POSIX fds
// open() / read() / write() / lseek() / close() over FILE streams, so they
// follow the same path rules and crash-safe writes. fd 0..2 are the std
// streams.
static FILE *fdtab[FOPEN_MAX];

static FILE *fd_file(int fd)
{
    if (fd >= 0 && fd < 3) return fd == 0 ? stdin : fd == 1 ? stdout : stderr;
    if (fd < 3 || fd >= FOPEN_MAX || !fdtab[fd]) { errno = EBADF; return 0; }
    return fdtab[fd];
}

static int fd_new(FILE *f)
{
    for (int i = 3; i < FOPEN_MAX; i++) if (!fdtab[i]) { fdtab[i] = f; return i; }
    errno = EMFILE;
    return -1;
}

static void fd_forget(FILE *f)
{
    for (int i = 3; i < FOPEN_MAX; i++) if (fdtab[i] == f) fdtab[i] = 0;
}

W int fileno(FILE *f)
{
    if (!f) { errno = EBADF; return -1; }
    if (f == stdin) return 0;
    if (f == stdout) return 1;
    if (f == stderr) return 2;
    for (int i = 3; i < FOPEN_MAX; i++) if (fdtab[i] == f) return i;
    return fd_new(f);
}

W FILE *fdopen(int fd, const char *mode) { (void)mode; return fd_file(fd); }

W int open(const char *path, int flags, ...)
{
    if (!path) { errno = EINVAL; return -1; }
    int acc = flags & O_ACCMODE;
    int ex = access(path, F_OK) == 0;
    if ((flags & O_CREAT) && (flags & O_EXCL) && ex) { errno = EEXIST; return -1; }
    const char *mode;
    if (acc == O_RDONLY) mode = "r";
    else if (flags & O_TRUNC) mode = acc == O_RDWR ? "w+" : "w";
    else if (flags & O_APPEND) mode = acc == O_RDWR ? "a+" : "a";
    else if (ex) mode = "r+";
    else if (flags & O_CREAT) mode = "w+";
    else { errno = ENOENT; return -1; }
    FILE *f = fopen(path, mode);
    if (!f) return -1;
    int fd = fd_new(f);
    if (fd < 0) fclose(f);
    return fd;
}

W int creat(const char *path, mode_t mode) { (void)mode; return open(path, O_WRONLY | O_CREAT | O_TRUNC); }

W ssize_t read(int fd, void *buf, size_t n)
{
    FILE *f = fd_file(fd);
    if (!f) return -1;
    if (!f->readable) { errno = EBADF; return -1; }
    size_t k = fread(buf, 1, n, f);
    if (!k && f->err) { if (!errno) errno = EIO; return -1; }
    return (ssize_t)k;
}

W ssize_t write(int fd, const void *buf, size_t n)
{
    FILE *f = fd_file(fd);
    if (!f) return -1;
    if (f->kind != K_STD && !f->writable) { errno = EBADF; return -1; }
    if (!n) return 0;
    size_t k = fwrite(buf, 1, n, f);
    if (!k) { if (!errno) errno = EIO; return -1; }
    return (ssize_t)k;
}

W off_t lseek(int fd, off_t off, int whence)
{
    FILE *f = fd_file(fd);
    if (!f) return -1;
    if (f->kind == K_STD) { errno = ESPIPE; return -1; }
    if (fseek(f, (long)off, whence)) { if (!errno) errno = EINVAL; return -1; }
    return (off_t)ftell(f);
}

W int close(int fd)
{
    if (fd >= 0 && fd < 3) return 0;
    FILE *f = fd_file(fd);
    if (!f) return -1;
    return fclose(f) ? -1 : 0;
}

W int fsync(int fd)
{
    FILE *f = fd_file(fd);
    if (!f) return -1;
    if (f->kind != K_FD) return 0;
    if (flush_write(f)) return -1;
    return __pin_abi->fs_sync(f->fd) < 0 ? -1 : 0;
}

W int isatty(int fd) { (void)fd; return 0; }

W int rmdir(const char *name)
{
    struct stat st;
    if (stat(name, &st)) return -1;
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
    return remove(name);
}

// ------------------------------------------------------------ stat
static void fill_stat(struct stat *st, uint64_t size, int64_t mtime_us, int dir)
{
    memset(st, 0, sizeof *st);
    st->st_mode = dir ? (S_IFDIR | 0755) : (S_IFREG | 0644);
    st->st_nlink = 1;
    st->st_size = (off_t)size;
    st->st_blksize = 4096;
    st->st_blocks = (long)((size + 511) / 512);
    st->st_atime = st->st_mtime = st->st_ctime = (time_t)(mtime_us / 1000000);
}

W int stat(const char *path, struct stat *st)
{
    if (!path || !st) { errno = EINVAL; return -1; }
    char p[400];
    int root = norm(path, p, sizeof p);
    if (root < 0) {
        int bi = blob_find(p);
        if (bi >= 0) { fill_stat(st, blobs[bi].size, 0, 0); return 0; }
    }
    if (!__pin_abi) { errno = ENOENT; return -1; }
    struct pin_stat ps;
    int r;
    if (root >= 0) r = __pin_abi->fs_stat((uint32_t)root, p, &ps);
    else if ((r = __pin_abi->fs_stat(PIN_ROOT_SAVE, p, &ps)) < 0) r = __pin_abi->fs_stat(PIN_ROOT_GAME, p, &ps);
    if (r < 0) { errno = to_errno(r); return -1; }
    fill_stat(st, ps.size, ps.mtime_us, ps.type == PIN_FT_DIR);
    return 0;
}

W int fstat(int fd, struct stat *st)
{
    FILE *f = fd_file(fd);
    if (!f || !st) return -1;
    if (f->kind == K_STD) { memset(st, 0, sizeof *st); st->st_mode = S_IFCHR | 0600; return 0; }
    if (f->kind == K_BLOB) { fill_stat(st, f->size, 0, 0); return 0; }
    if (flush_write(f)) return -1;
    int64_t end = __pin_abi->fs_seek(f->fd, 0, PIN_SEEK_END);
    if (end < 0) { errno = to_errno((int)end); return -1; }
    fill_stat(st, (uint64_t)end, 0, 0);
    return 0;
}
