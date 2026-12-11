// SPDX-License-Identifier: MIT
// stdlib.c - Pinstant SDK libc: heap, conversions, qsort, rand (MIT; relicensed from the Pi400ConsoleProject by its authors).
// From the Pi400ConsoleProject kernel libc.
//
// Heap: one big region of cached RAM given by the kernel, managed with
// boundary tags: each block has a 16-byte header {size|used, prev size},
// free blocks are on a doubly linked list, first fit, split on allocate,
// coalesce with both neighbours on free. Allocations are 16-byte aligned.

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <errno.h>
#include <libc_thread_hooks.h>

// The Pinstant SDK's crt0 calls libc_heap_init() with the heap region the
// kernel gives the game (pin_abi mem_region(PIN_MEM_HEAP)). If something
// allocates before that, __pin_heap_init() (libpin) sets it up.
void __pin_heap_init(void);

typedef struct blk {
    size_t size;            // whole block incl. header; bit 0 = in use
    size_t prev_size;       // size of the physically previous block (0 = first)
    struct blk *next, *prev;  // free list links (free blocks only)
} blk;

#define HDR       16
#define USED      1UL
#define BSIZE(b)  ((b)->size & ~(size_t)15)
#define MINBLK    32

static uint8_t *heap_lo, *heap_hi;
static blk *free_head;
static size_t heap_used;
static uint32_t heap_busy;
static const struct libc_thread_hooks *thread_hooks;
static void (*worker_checkpoint)(void);
int libc_thread_checkpoint_install(void (*checkpoint)(void))
{
    if(!checkpoint)return -1;
    void (*empty)(void)=0;
    if(__atomic_compare_exchange_n(&worker_checkpoint,&empty,checkpoint,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return 0;
    return empty==checkpoint?0:-1;
}
int libc_thread_hooks_install(const struct libc_thread_hooks *hooks)
{
    if (!hooks || !hooks->errno_location || !hooks->wait_word || !hooks->wake_word) return -1;
    const struct libc_thread_hooks *empty = 0;
    if (__atomic_compare_exchange_n(&thread_hooks, &empty, hooks, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;
    return empty == hooks ? 0 : -1;
}
static void heap_enter(void)
{
    for (;;) {
        uint32_t free = 0;
        if (__atomic_compare_exchange_n(&heap_busy, &free, 1, 0,
                                         __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        const struct libc_thread_hooks *h = __atomic_load_n(&thread_hooks, __ATOMIC_ACQUIRE);
        if (h) h->wait_word(&heap_busy, 1, UINT64_MAX);
#ifdef __aarch64__
        else __asm__ volatile("yield" ::: "memory");
#endif
    }
}
static void heap_leave(void)
{
    __atomic_store_n(&heap_busy, 0, __ATOMIC_RELEASE);
    const struct libc_thread_hooks *h = __atomic_load_n(&thread_hooks, __ATOMIC_ACQUIRE);
    if (h) h->wake_word(&heap_busy, 1);
    void (*checkpoint)(void)=__atomic_load_n(&worker_checkpoint,__ATOMIC_ACQUIRE);
    if(checkpoint)checkpoint();
}


static void fl_remove(blk *b)
{
    if (b->prev) b->prev->next = b->next; else free_head = b->next;
    if (b->next) b->next->prev = b->prev;
}
static void fl_insert(blk *b)
{
    b->prev = 0;
    b->next = free_head;
    if (free_head) free_head->prev = b;
    free_head = b;
}

void libc_heap_init(void *base, size_t size)
{
    heap_lo = (uint8_t *)(((uintptr_t)base + 15) & ~(uintptr_t)15);
    size = (size - (size_t)(heap_lo - (uint8_t *)base)) & ~(size_t)15;
    heap_hi = heap_lo + size;
    // sentinel "used" block at the end so coalescing stops there
    blk *b = (blk *)heap_lo;
    b->size = size - HDR;
    b->prev_size = 0;
    blk *end = (blk *)(heap_hi - HDR);
    end->size = USED;               // size 0, used
    end->prev_size = b->size;
    free_head = 0;
    fl_insert(b);
    heap_used = 0;
}

static void lazy_init(void)
{
    if (!heap_lo) __pin_heap_init();
}

static blk *next_blk(blk *b) { return (blk *)((uint8_t *)b + BSIZE(b)); }

static void *malloc_unlocked(size_t n)
{
    if (n > SIZE_MAX - HDR - 15) return 0;
    lazy_init();
    size_t need = (n + HDR + 15) & ~(size_t)15;
    if (need < MINBLK) need = MINBLK;
    for (blk *b = free_head; b; b = b->next) {
        size_t bs = BSIZE(b);
        if (bs < need) continue;
        fl_remove(b);
        if (bs - need >= MINBLK) {       // split: tail stays free
            blk *t = (blk *)((uint8_t *)b + need);
            t->size = bs - need;
            t->prev_size = need;
            next_blk(t)->prev_size = t->size;
            fl_insert(t);
            bs = need;
        }
        b->size = bs | USED;
        heap_used += bs;
        return (uint8_t *)b + HDR;
    }
    return 0;
}

static void free_unlocked(void *p)
{
    if (!p) return;
    blk *b = (blk *)((uint8_t *)p - HDR);
    size_t bs = BSIZE(b);
    heap_used -= bs;
    blk *n = next_blk(b);
    if (!(n->size & USED)) {            // merge with the next block
        fl_remove(n);
        bs += BSIZE(n);
    }
    if (b->prev_size) {                 // merge with the previous block
        blk *pv = (blk *)((uint8_t *)b - b->prev_size);
        if (!(pv->size & USED)) {
            fl_remove(pv);
            bs += BSIZE(pv);
            b = pv;
        }
    }
    b->size = bs;
    next_blk(b)->prev_size = bs;
    fl_insert(b);
}

// The aligned tag is distinguishable from every live block header (USED=1).
#define ALIGNED_TAG (~(size_t)15)
struct aligned_tag { size_t marker; void *raw; };
static void *raw_allocation(void *p)
{
    struct aligned_tag *tag = (struct aligned_tag *)((uint8_t *)p-HDR);
    return tag->marker == ALIGNED_TAG ? tag->raw : p;
}
void *malloc(size_t n)
{
    heap_enter();
    void *p = malloc_unlocked(n);
    heap_leave();
    if (!p) errno = ENOMEM;
    return p;
}
void free(void *p)
{
    if (!p) return;
    heap_enter();
    free_unlocked(raw_allocation(p));
    heap_leave();
}
void *calloc(size_t n, size_t m)
{
    if (n && m > SIZE_MAX/n) { errno = ENOMEM; return 0; }
    size_t t = n*m;
    void *p = malloc(t);
    if (p) memset(p, 0, t);
    return p;
}
void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    if (!n) { free(p); return 0; }
    heap_enter();
    void *raw = raw_allocation(p);
    blk *b = (blk *)((uint8_t *)raw-HDR);
    size_t have = BSIZE(b)-HDR-(size_t)((uint8_t *)p-(uint8_t *)raw);
    if (have >= n) { heap_leave(); return p; }
    void *q = malloc_unlocked(n);
    heap_leave();
    if (!q) { errno = ENOMEM; return 0; }
    // The caller owns both allocations; large data copies need no metadata lock.
    memcpy(q, p, have);
    free(p);
    return q;
}
static void *allocate_aligned(size_t alignment, size_t size)
{
    if (alignment <= 16) return malloc(size);
    if (alignment-1 > SIZE_MAX-HDR || size > SIZE_MAX-(alignment-1)-HDR) {
        errno = ENOMEM; return 0;
    }
    void *raw = malloc(size+alignment-1+HDR);
    if (!raw) return 0;
    uintptr_t address = ((uintptr_t)raw+HDR+alignment-1) & ~(uintptr_t)(alignment-1);
    struct aligned_tag *tag = (struct aligned_tag *)(address-HDR);
    tag->marker = ALIGNED_TAG; tag->raw = raw;
    return (void *)address;
}
void *aligned_alloc(size_t alignment, size_t size)
{
    if (!alignment || (alignment & (alignment-1)) || size % alignment) {
        errno = EINVAL; return 0;
    }
    return allocate_aligned(alignment,size);
}
int posix_memalign(void **out, size_t alignment, size_t size)
{
    if (!out || alignment < sizeof(void *) || (alignment & (alignment-1))) return EINVAL;
    int saved_errno = errno;
    void *p = allocate_aligned(alignment,size);
    errno = saved_errno; // POSIX returns an error number without setting errno.
    if (!p) return ENOMEM;
    *out = p;
    return 0;
}
size_t libc_heap_used(void)
{
    heap_enter(); size_t n = heap_used; heap_leave(); return n;
}
size_t libc_heap_size(void)
{
    heap_enter(); lazy_init(); size_t n = (size_t)(heap_hi-heap_lo); heap_leave(); return n;
}

// --- conversions ---
unsigned long strtoul(const char *s, char **end, int base)
{
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { p += 2; base = 16; }
    else if (base == 0 && p[0] == '0') base = 8;
    else if (base == 0) base = 10;
    unsigned long v = 0;
    const char *start = p;
    for (;; p++) {
        int c = (unsigned char)*p, d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * (unsigned long)base + (unsigned long)d;
    }
    if (end) *end = (char *)(p == start ? s : p);
    return neg ? (unsigned long)-(long)v : v;
}
long strtol(const char *s, char **end, int base) { return (long)strtoul(s, end, base); }
int  atoi(const char *s) { return (int)strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }

double strtod(const char *s, char **end)
{
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    double v = 0;
    int any = 0;
    while (isdigit((unsigned char)*p)) { v = v * 10 + (*p++ - '0'); any = 1; }
    if (*p == '.') {
        p++;
        double f = 0.1;
        while (isdigit((unsigned char)*p)) { v += (*p++ - '0') * f; f *= 0.1; any = 1; }
    }
    if (any && (*p == 'e' || *p == 'E')) {
        const char *q = p + 1;
        int eneg = 0, e = 0;
        if (*q == '+' || *q == '-') eneg = *q++ == '-';
        if (isdigit((unsigned char)*q)) {
            while (isdigit((unsigned char)*q)) e = e * 10 + (*q++ - '0');
            double m = 1;
            while (e--) m *= 10;
            v = eneg ? v / m : v * m;
            p = q;
        }
    }
    if (end) *end = (char *)(any ? p : s);
    return neg ? -v : v;
}
float  strtof(const char *s, char **end) { return (float)strtod(s, end); }
double atof(const char *s) { return strtod(s, 0); }

// --- qsort: introsort-free quicksort (median of three) + insertion sort ---
static void swapb(uint8_t *a, uint8_t *b, size_t n)
{
    while (n--) { uint8_t t = *a; *a++ = *b; *b++ = t; }
}
static void qs(uint8_t *b, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    while (n > 8) {
        uint8_t *lo = b, *mid = b + (n / 2) * sz, *hi = b + (n - 1) * sz;
        if (cmp(mid, lo) < 0) swapb(mid, lo, sz);
        if (cmp(hi, mid) < 0) { swapb(hi, mid, sz); if (cmp(mid, lo) < 0) swapb(mid, lo, sz); }
        swapb(mid, hi - sz, sz);            // pivot at hi-1
        uint8_t *pv = hi - sz, *i = lo, *j = pv;
        for (;;) {
            do i += sz; while (cmp(i, pv) < 0);
            do j -= sz; while (cmp(j, pv) > 0);
            if (i >= j) break;
            swapb(i, j, sz);
        }
        swapb(i, pv, sz);
        size_t left = (size_t)(i - b) / sz, right = n - left - 1;
        if (left < right) { qs(b, left, sz, cmp); b = i + sz; n = right; }
        else { qs(i + sz, right, sz, cmp); n = left; }
    }
    for (size_t k = 1; k < n; k++)
        for (uint8_t *x = b + k * sz; x > b && cmp(x - sz, x) > 0; x -= sz)
            swapb(x - sz, x, sz);
}
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    if (n > 1) qs(base, n, sz, cmp);
}

static unsigned long rnd = 1;
int  rand(void) { rnd = rnd * 1103515245UL + 12345UL; return (int)((rnd >> 16) & RAND_MAX); }
void srand(unsigned s) { rnd = s; }
int  abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
char *getenv(const char *name) { (void)name; return 0; }
int system(const char *cmd) { (void)cmd; return -1; }

void (*libc_exit_hook)(int code);
void exit(int code)
{
    if (libc_exit_hook) libc_exit_hook(code);
#ifdef __aarch64__
    for (;;) __asm__ volatile("wfe");
#else
    for (;;) ;
#endif
}
void abort(void) { exit(134); }

// Retain the data symbol for old single-threaded object files.
#undef errno
int errno;
int *__errno_location(void)
{
    const struct libc_thread_hooks *h = __atomic_load_n(&thread_hooks, __ATOMIC_ACQUIRE);
    if (h) { int *local = h->errno_location(); if (local) return local; }
    return &errno;
}
