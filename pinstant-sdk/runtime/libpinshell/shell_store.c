// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_store.c - libpinshell: store browsing, store art and screenshots,
// game detail, creators, the user's library, device-code sign-in and
// downloads/installs, on libpinsys (docs/marketplace-api.md).
//
// Several stores (PLATFORM_PLAN.md 7a): every enabled store in libpinsys'
// list is browsed; results are merged in store order and every game,
// detail, image and library entry belongs to one store (index into the
// list). A store that is offline or fails only marks itself (per-store
// status); the others keep working. The older single-store calls mean
// "all enabled stores" (browse, results, library) or "the first enabled
// store that has the game, else the default store" (detail, art, get);
// the account calls mean the default store. Updates use the game's origin
// store (libpinsys), installs record the store they came from.
//
// Browsing and art never block: they are GET requests on libpinsys' non-
// blocking HTTP client (http.h), driven from pin_shell_poll(). Jobs the user
// starts (sign-in, sign-out, get/update a game) call the blocking libpinsys
// functions from pin_shell_poll(); those run the busy hook every ~30 ms, so
// the shell keeps drawing (and browsing keeps working) meanwhile.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin.h>
#include <pinstant/pin_shell.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"
#include "pinshell_int.h"

#define MAX_INFLIGHT     8         // our async requests (http.c has 16 request / 8 connection slots)
#define MAX_ART_INFLIGHT 3
#define MAX_BODY         (16u << 20)
#define ART_BUDGET       (48u << 20)   // decoded store art kept in RAM
#define ART_FORGET_MS    3000      // a wanted image nobody asked for since then is not fetched
#define MAX_DETAILS      8
#define MAX_CATS         64
#define MAX_DLS          32
#define RETRY_MS         15000
#define NS               PINSYS_MAX_STORES

static uint32_t store_gen = 1;
static char store_err[96];
static void browse_start(void);
static void stores_sync(void);

static uint32_t hash_str(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
    return h;
}

static void urlenc(char *out, size_t cap, const char *s)
{
    static const char hx[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; s && *s && o + 4 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-._~", c)) out[o++] = (char)c;
        else { out[o++] = '%'; out[o++] = hx[c >> 4]; out[o++] = hx[c & 15]; }
    }
    out[o] = 0;
}

static int id_ok(const char *id)
{
    if (!id || !id[0] || strlen(id) > 64) return 0;
    for (const char *p = id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '_'))
            return 0;
    return 1;
}

// ================================================================== stores
// Per-store browse / library state. Index = libpinsys store index; the
// tables below are reset when the list's shape (count, URLs) changes.
typedef struct {
    int      enabled;
    int      browse_loaded, browse_wanted, browse_failed;
    int     *results, n_results;
    int      cats_loaded;
    char   (*cats)[32];            // this store's own categories (a bridge: its sections), MAX_CATS at most
    int      n_cats;
    uint64_t err_t;
    char     err[96];
    int     *lib, n_lib, lib_loaded, lib_dirty;
    int      ident;                // 0 untried, 1 loading, 2 done
    int      page, pages;          // browse: the last page loaded / how many the store has
} sstate_t;

static sstate_t ss[NS];
static int n_ss;
static uint32_t shape_sig;

static int store_on(int s) { return s >= 0 && s < n_ss && ss[s].enabled; }
// Requests to store s can be made now: the network is up, or s is a bridge
// that needs none (it reads the card).
static int reach(int s) { return ps_net_online() || (s >= 0 && s < n_ss && ps_bridge_local(s)); }
static int any_reach(void);

static void store_url(char *out, size_t cap, int s, const char *path)
{
    if (!strncmp(path, "http://", 7) || !strncmp(path, "https://", 8)) snprintf(out, cap, "%s", path);
    else snprintf(out, cap, "%s%s", pinsys_store_url(s), path);
}

// ================================================================== async HTTP
enum { K_CATS = 1, K_BROWSE, K_DETAIL, K_LIBRARY, K_CREATOR, K_IMAGE, K_ENGINES, K_IDENT, K_PROBE };

typedef struct {
    int      used, done, err, status, kind, store;
    uint32_t tag;                  // image serial
    char     key[136];             // game / creator id / URL
    char     url[640];
    char    *buf;
    size_t   n, cap;
    int      too_big;
    http_req r;
} areq_t;

static areq_t reqs[MAX_INFLIGHT];

static int a_data(http_req *r, const void *d, size_t n)
{
    areq_t *q = r->user;
    if (q->n + n + 1 > q->cap) {
        size_t c = q->cap ? q->cap * 2 : 8192;
        while (c < q->n + n + 1) c *= 2;
        if (c > MAX_BODY) { q->too_big = 1; return -1; }
        char *b = realloc(q->buf, c);
        if (!b) return -1;
        q->buf = b;
        q->cap = c;
    }
    memcpy(q->buf + q->n, d, n);
    q->n += n;
    q->buf[q->n] = 0;
    return 0;
}

static void a_done(http_req *r, int err)
{
    areq_t *q = r->user;
    q->done = 1;
    q->err = err;
    q->status = r->status;
}

static int inflight(int kind)
{
    int n = 0;
    for (int i = 0; i < MAX_INFLIGHT; i++) n += reqs[i].used && (!kind || reqs[i].kind == kind);
    return n;
}

static areq_t *find_req(int kind, int store, const char *key)
{
    for (int i = 0; i < MAX_INFLIGHT; i++)
        if (reqs[i].used && reqs[i].kind == kind && (store < 0 || reqs[i].store == store) && (!key || !strcmp(reqs[i].key, key)))
            return &reqs[i];
    return 0;
}

static void req_free(areq_t *q)
{
    free(q->buf);
    memset(q, 0, sizeof *q);
}

static void req_cancel(areq_t *q)
{
    if (!q || !q->used) return;
    if (!q->done) http_cancel(&q->r);
    req_free(q);
}

// GET path (server-relative, or an absolute URL) on store s.
static areq_t *req_get(int kind, int s, const char *path, int auth, const char *key, uint32_t tag)
{
    if (s < 0 || s >= n_ss || !reach(s)) return 0;
    areq_t *q = 0;
    for (int i = 0; i < MAX_INFLIGHT && !q; i++) if (!reqs[i].used) q = &reqs[i];
    if (!q) return 0;
    memset(q, 0, sizeof *q);
    store_url(q->url, sizeof q->url, s, path);
    http_req_init(&q->r, "GET", q->url);
    const char *tok = pinsys_store_token(s);
    if (auth && tok[0]) q->r.bearer = tok;
    if (kind != K_IMAGE) q->r.headers = pinsys_abi_header();   // compatible / needs_console_update
    q->r.on_data = a_data;
    q->r.on_done = a_done;
    q->r.user = q;
    q->r.timeout_ms = 15000;
    q->kind = kind;
    q->store = s;
    q->tag = tag;
    snprintf(q->key, sizeof q->key, "%s", key ? key : "");
    if (http_request(&q->r) != HTTP_OK) { memset(q, 0, sizeof *q); return 0; }
    q->used = 1;
    return q;
}

// Parse a finished JSON response. Returns token count (> 0) or < 0.
static int parse_body(areq_t *q, json_tok_t **tp)
{
    *tp = 0;
    if (!q->buf || !q->n) return -1;
    int max = (int)(q->n / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    if (!t) return -1;
    int n = json_parse(q->buf, q->n, t, max);
    if (n <= 0) { free(t); return -1; }
    *tp = t;
    return n;
}

static void set_err_from(areq_t *q, const char *what)
{
    struct pinsys_store si;
    char nm[64] = "";
    if (n_ss > 1 && !pinsys_store_get(q->store, &si)) snprintf(nm, sizeof nm, "%s: ", si.name);
    char *e = q->store >= 0 && q->store < NS ? ss[q->store].err : store_err;
    if (q->store >= 0 && pinsys_store_is_bridge(q->store)) {
        // a bridge answers in the store API's error shape: say what it said
        char msg[300] = "";
        json_tok_t t[16];
        int n = q->err == HTTP_OK && q->buf ? json_parse(q->buf, q->n, t, 16) : -1;
        if (n > 0 && t[0].type == JSON_OBJ) json_get_str(q->buf, t, n, 0, "error", msg, sizeof msg);   // {"error": "<what happened>", "code"}
        if (msg[0]) snprintf(e, 96, "%s%.80s", n_ss > 2 ? nm : "", msg);
        else snprintf(e, 96, "%sthe bridge did not answer (%d)", nm, q->err != HTTP_OK ? q->err : q->status);
        snprintf(store_err, sizeof store_err, "%s", e);
        return;
    }
    if (q->err != HTTP_OK) snprintf(e, 96, "%s%s: cannot reach the store (%d)", nm, what, q->err);
    else snprintf(e, 96, "%s%s: the store answered HTTP %d", nm, what, q->status);
    snprintf(store_err, sizeof store_err, "%s", e);
}

// ================================================================== games we know about
static const char *const media_key[PIN_ART_KINDS] = { "icon", "hero", "logo", "card", "cover" };
static const char *const media_small[PIN_ART_KINDS] = { "256", "960", "half", "640", "300" };
static const char *const summary_key[PIN_ART_KINDS] = { "icon_url", "hero_url", "logo_url", "card_url", "cover_url" };

typedef struct {
    struct pin_store_game g;
    int      store;
    int      compat;               // 1 compatible, 0 needs a console update, -1 unknown
    uint32_t hash;
    char     art[PIN_ART_KINDS][160];
} game_t;

static game_t *games;
static int n_games, cap_games;

static game_t *game_find(int s, const char *id)
{
    uint32_t h = hash_str(id);
    for (int i = 0; i < n_games; i++)
        if (games[i].hash == h && games[i].store == s && !strcmp(games[i].g.id, id)) return &games[i];
    return 0;
}

// The store a store-less call means for a game id: the first enabled store
// that lists it, else the first enabled store (normally the default).
// A store is only asked about a game it listed itself or that was installed
// from it. An installed game from another store, from a bridge, or copied
// onto the card (sideloaded) is nobody else's business: -1, no request.
// (An id that is neither listed nor installed has no owner yet - a web
// command, a link - and goes to the first enabled store as before.)
static int game_store(const char *id)
{
    char title_[4];
    if (id && id[0] && (!ps_app_title(id, title_, sizeof title_) || pinsys_installed_version(id) > 0)) {   // on the card, however it got there
        int o = pinsys_game_origin(id);
        if (o >= 0) return store_on(o) ? o : -1;
        for (int s = 0; s < n_ss; s++) if (store_on(s) && game_find(s, id)) return s;   // it offered this id itself
        return -1;
    }
    for (int s = 0; s < n_ss; s++) if (store_on(s) && game_find(s, id)) return s;
    for (int s = 0; s < n_ss; s++) if (store_on(s)) return s;
    return 0;
}

static int game_index(int s, const char *id)
{
    game_t *g = game_find(s, id);
    if (g) return (int)(g - games);
    if (n_games == cap_games) {
        int c = cap_games ? cap_games * 2 : 64;
        void *p = realloc(games, sizeof *games * (size_t)c);
        if (!p) return -1;
        games = p;
        cap_games = c;
    }
    g = &games[n_games];
    memset(g, 0, sizeof *g);
    snprintf(g->g.id, sizeof g->g.id, "%s", id);
    g->hash = hash_str(id);
    g->store = s;
    g->compat = -1;
    return n_games++;
}

// Number token x10, rounded ("4.5" -> 45); 0 for null / not a number.
static int num_x10(const char *js, const json_tok_t *t)
{
    if (t->type != JSON_NUM) return 0;
    int v = 0, frac = -1, i = t->start;
    for (; i < t->end && js[i] >= '0' && js[i] <= '9'; i++) v = v * 10 + (js[i] - '0');
    if (i < t->end && js[i] == '.') {
        i++;
        if (i < t->end && js[i] >= '0' && js[i] <= '9') frac = js[i++] - '0';
        if (frac >= 0 && i < t->end && js[i] >= '5' && js[i] <= '9') frac++;
    }
    return v * 10 + (frac > 0 ? frac : 0);
}

// Summary (or detail) object of store s -> games table. Returns the index or -1.
static int parse_summary(int s, const char *js, json_tok_t *t, int n, int o)
{
    char id[72] = "";
    if (o < 0 || t[o].type != JSON_OBJ || json_get_str(js, t, n, o, "id", id, sizeof id) < 0 || !id_ok(id)) return -1;
    int gi = game_index(s, id);
    if (gi < 0) return -1;
    game_t *G = &games[gi];
    struct pin_store_game *g = &G->g;
    int64_t v;
    json_get_str(js, t, n, o, "title", g->title, sizeof g->title);
    if (!json_get_int(js, t, n, o, "latest_version", &v)) g->latest_version = (int)v;
    json_get_str(js, t, n, o, "version_name", g->version_name, sizeof g->version_name);
    json_get_str(js, t, n, o, "category", g->category, sizeof g->category);
    int ar = json_obj_get(js, t, n, o, "age_rating");
    if (ar >= 0 && t[ar].type == JSON_OBJ) {
        json_get_str(js, t, n, ar, "system", g->age_system, sizeof g->age_system);
        if (!json_get_int(js, t, n, ar, "value", &v)) g->age_value = (int)v;
    }
    int cr = json_obj_get(js, t, n, o, "creator");
    if (cr >= 0 && t[cr].type == JSON_OBJ) {
        json_get_str(js, t, n, cr, "id", g->creator_id, sizeof g->creator_id);
        json_get_str(js, t, n, cr, "name", g->creator_name, sizeof g->creator_name);
    }
    int ra = json_obj_get(js, t, n, o, "rating_avg");
    g->rating_x10 = ra >= 0 ? num_x10(js, &t[ra]) : 0;
    if (!json_get_int(js, t, n, o, "rating_count", &v)) g->rating_count = (int)v;
    if (!json_get_int(js, t, n, o, "size", &v) && v > 0) g->size_bytes = (uint64_t)v;
    char st[24] = "";
    if (!json_get_str(js, t, n, o, "status", st, sizeof st)) g->pending = !strcmp(st, "pending_approval");
    if (!json_get_str(js, t, n, o, "channel", st, sizeof st)) g->dev = !strcmp(st, "dev");
    int nc = json_obj_get(js, t, n, o, "needs_console_update"), b = 0;
    if (nc >= 0 && !json_bool(js, &t[nc], &b)) G->compat = !b;
    // engines (6d): type; requires {format,name} (engine-run game) or provides[0] (engine)
    char ty[16] = "";
    if (json_get_str(js, t, n, o, "type", ty, sizeof ty) == 0 && ty[0]) snprintf(g->type, sizeof g->type, "%s", ty);
    else if (!g->type[0]) snprintf(g->type, sizeof g->type, "game");
    int fo = json_obj_get(js, t, n, o, "requires");
    if (fo < 0 || t[fo].type != JSON_OBJ) {
        int pa = json_obj_get(js, t, n, o, "provides");
        fo = pa >= 0 && t[pa].type == JSON_ARR && t[pa].size > 0 ? json_arr_get(t, n, pa, 0) : -1;
        if (fo >= 0 && t[fo].type != JSON_OBJ) fo = -1;
    }
    if (fo >= 0 || json_obj_get(js, t, n, o, "requires") >= 0) {     // present (even null): authoritative
        g->format[0] = g->format_name[0] = 0;
        if (fo >= 0) {
            json_get_str(js, t, n, fo, "format", g->format, sizeof g->format);
            json_get_str(js, t, n, fo, "name", g->format_name, sizeof g->format_name);
        }
    }
    if (g->format[0] && !g->format_name[0]) pinsys_format_name(g->format, g->format_name, sizeof g->format_name);
    // art: the summary's small variants, else media.<kind>.<small>
    int md = json_obj_get(js, t, n, o, "media");
    for (int k = 0; k < PIN_ART_KINDS; k++) {
        char u[160] = "";
        if (json_get_str(js, t, n, o, summary_key[k], u, sizeof u) < 0) u[0] = 0;
        if (!u[0] && md >= 0 && t[md].type == JSON_OBJ) {
            int mk = json_obj_get(js, t, n, md, media_key[k]);
            if (mk >= 0 && t[mk].type == JSON_OBJ && json_get_str(js, t, n, mk, media_small[k], u, sizeof u) < 0) u[0] = 0;
        }
        if (!u[0] && k == PIN_ART_CARD) json_get_str(js, t, n, o, "banner_url", u, sizeof u);
        if (u[0] && strcmp(u, G->art[k])) snprintf(G->art[k], sizeof G->art[k], "%s", u);
    }
    return gi;
}

// ================================================================== images (store art + screenshots)
typedef struct {
    uint32_t  serial, hash;
    int       store;
    char      id[65];
    int       kind;                // 0..PIN_ART_KINDS-1 art, 100+i screenshot i of the detail
    char      url[160];
    int       state;               // 0 wanted, 1 loading, 2 ready, 3 failed, 4 downloaded (to decode)
    uint32_t *px;
    int       w, h;
    char     *raw;
    size_t    rawlen;
    uint64_t  used_ms;
} img_t;

static img_t *imgs;
static int n_imgs, cap_imgs;
static uint32_t img_serial;
static size_t img_bytes;

static img_t *img_find(int s, const char *id, int kind)
{
    uint32_t h = hash_str(id);
    for (int i = 0; i < n_imgs; i++)
        if (imgs[i].hash == h && imgs[i].kind == kind && imgs[i].store == s && !strcmp(imgs[i].id, id)) return &imgs[i];
    return 0;
}

static void img_drop(int i)
{
    img_t *m = &imgs[i];
    if (m->state == 1) {
        for (int k = 0; k < MAX_INFLIGHT; k++)
            if (reqs[k].used && reqs[k].kind == K_IMAGE && reqs[k].tag == m->serial) req_cancel(&reqs[k]);
    }
    if (m->px) img_bytes -= (size_t)m->w * (size_t)m->h * 4;
    free(m->px);
    free(m->raw);
    imgs[i] = imgs[--n_imgs];
}

static img_t *img_want(int s, const char *id, int kind, const char *url)
{
    img_t *m = img_find(s, id, kind);
    uint64_t now = psa_now_ms();
    if (m && strcmp(m->url, url)) { img_drop((int)(m - imgs)); m = 0; }   // art changed
    if (!m) {
        if (n_imgs == cap_imgs) {
            int c = cap_imgs ? cap_imgs * 2 : 64;
            void *p = realloc(imgs, sizeof *imgs * (size_t)c);
            if (!p) return 0;
            imgs = p;
            cap_imgs = c;
        }
        m = &imgs[n_imgs++];
        memset(m, 0, sizeof *m);
        m->serial = ++img_serial;
        m->hash = hash_str(id);
        m->store = s;
        snprintf(m->id, sizeof m->id, "%s", id);
        m->kind = kind;
        snprintf(m->url, sizeof m->url, "%s", url);
    }
    m->used_ms = now;
    return m;
}

static struct pin_image img_out(const img_t *m)
{
    struct pin_image g = { 0, 0, 0 };
    if (m && m->state == 2 && m->px) { g.pixels = m->px; g.w = m->w; g.h = m->h; }
    return g;
}

static void img_finished(areq_t *q)
{
    for (int i = 0; i < n_imgs; i++) {
        img_t *m = &imgs[i];
        if (m->serial != q->tag) continue;
        if (q->err == HTTP_OK && q->status == 200 && q->buf && q->n) {
            m->raw = q->buf;
            m->rawlen = q->n;
            q->buf = 0;
            m->state = 4;
        } else {
            m->state = 3;
        }
        return;
    }
}

static void img_pump(void)
{
    uint64_t now = psa_now_ms();
    // forget wanted images nobody looks at any more
    for (int i = 0; i < n_imgs; i++)
        if (imgs[i].state == 0 && now - imgs[i].used_ms > ART_FORGET_MS) img_drop(i--);
    // decode one downloaded image per call (tens of ms at most)
    for (int i = 0; i < n_imgs; i++) {
        img_t *m = &imgs[i];
        if (m->state != 4) continue;
        m->px = ps_decode_image(m->raw, m->rawlen, &m->w, &m->h);
        free(m->raw);
        m->raw = 0;
        m->state = m->px ? 2 : 3;
        if (m->px) img_bytes += (size_t)m->w * (size_t)m->h * 4;
        break;
    }
    // start fetches: most recently wanted first
    while (inflight(K_IMAGE) < MAX_ART_INFLIGHT && inflight(0) < MAX_INFLIGHT) {
        img_t *best = 0;
        for (int i = 0; i < n_imgs; i++)
            if (imgs[i].state == 0 && (!best || imgs[i].used_ms > best->used_ms)) best = &imgs[i];
        if (!best) break;
        if (!req_get(K_IMAGE, best->store, best->url, 0, best->id, best->serial)) break;
        best->state = 1;
    }
    // over budget: drop the least recently used images not shown this second
    while (img_bytes > ART_BUDGET) {
        int lru = -1;
        for (int i = 0; i < n_imgs; i++)
            if (imgs[i].state == 2 && now - imgs[i].used_ms > 1000 && (lru < 0 || imgs[i].used_ms < imgs[lru].used_ms)) lru = i;
        if (lru < 0) break;
        img_drop(lru);
    }
}

// ================================================================== store lists
static char f_query[96], f_cat[48], f_creator[64];
static int f_store = -1;                   // -1 all enabled stores
static int *results, n_results = -1;
static char cats[MAX_CATS][32];
static int n_cats;

// Merged results: the loaded stores' lists in store order.
static void merge_results(void)
{
    int total = 0;
    for (int s = 0; s < n_ss; s++) if (ss[s].browse_loaded) total += ss[s].n_results;
    int *r = malloc(sizeof *r * (size_t)(total + 1)), k = 0;
    for (int s = 0; r && s < n_ss; s++)
        for (int i = 0; ss[s].browse_loaded && i < ss[s].n_results; i++) r[k++] = ss[s].results[i];
    free(results);
    results = r;
    n_results = r ? k : 0;
}

static int browse_in(int s) { return store_on(s) && (f_store < 0 || f_store == s); }

// A list is fetched a page of 100 at a time: the first page shows at once,
// the rest follow one after another (BROWSE_MAX_PAGES at most).
#define BROWSE_MAX_PAGES 30
static int browse_page(int s, int page)
{
    char q[320], e1[200], e2[100], e3[130];
    urlenc(e1, sizeof e1, f_query);
    urlenc(e2, sizeof e2, f_cat);
    urlenc(e3, sizeof e3, f_creator);
    if (page > 1) snprintf(q, sizeof q, "/api/v1/games?per_page=100&page=%d&q=%s&category=%s&creator=%s", page, e1, e2, e3);
    else snprintf(q, sizeof q, "/api/v1/games?per_page=100&q=%s&category=%s&creator=%s", e1, e2, e3);
    return req_get(K_BROWSE, s, q, 1, 0, (uint32_t)page) != 0;   // signed in: own pending too
}

static void browse_start_one(int s)
{
    req_cancel(find_req(K_BROWSE, s, 0));
    ss[s].page = ss[s].pages = 0;
    ss[s].browse_wanted = !browse_page(s, 1);                    // retried by the poll
}

static void browse_start(void)
{
    for (int s = 0; s < n_ss; s++) {
        ss[s].browse_loaded = ss[s].browse_failed = 0;
        ss[s].n_results = 0;
        if (browse_in(s)) browse_start_one(s);
        else { req_cancel(find_req(K_BROWSE, s, 0)); ss[s].browse_wanted = 0; }
    }
    merge_results();
    n_results = -1;
}

static void cats_add(const char *c)
{
    for (int i = 0; i < n_cats; i++) if (!strcmp(cats[i], c)) return;
    if (n_cats < MAX_CATS && c[0]) snprintf(cats[n_cats++], sizeof cats[0], "%s", c);
}

// The categories on offer are those of the store being browsed: one store's
// own list when it was picked (pin_shell_store_browse_in), else every enabled
// store's, merged in store order. A bridge's sections are not the default
// store's categories, so the two must not be shown as one row.
static void cats_view(void)
{
    n_cats = 0;
    for (int s = 0; s < n_ss; s++) {
        if (!store_on(s) || (f_store >= 0 && f_store != s)) continue;
        for (int i = 0; i < ss[s].n_cats; i++) cats_add(ss[s].cats[i]);
    }
}

static void cats_finished(areq_t *q)
{
    json_tok_t *t;
    sstate_t *S = &ss[q->store];
    int n = q->err == HTTP_OK && q->status == 200 ? parse_body(q, &t) : -1;
    if (n <= 0) { set_err_from(q, "Categories"); S->err_t = psa_now_ms(); return; }
    int a = json_obj_get(q->buf, t, n, 0, "categories");
    if (!S->cats) S->cats = calloc(MAX_CATS, sizeof S->cats[0]);
    S->n_cats = 0;
    for (int i = 0; S->cats && a >= 0 && t[a].type == JSON_ARR && i < t[a].size; i++) {
        int o = json_arr_get(t, n, a, i);
        char c[32] = "";
        if (o < 0) continue;
        if (t[o].type == JSON_OBJ) json_get_str(q->buf, t, n, o, "name", c, sizeof c);
        else if (t[o].type == JSON_STR) json_str(q->buf, &t[o], c, sizeof c);
        int dup = !c[0];
        for (int k = 0; k < S->n_cats && !dup; k++) dup = !strcmp(S->cats[k], c);
        if (!dup && S->n_cats < MAX_CATS) snprintf(S->cats[S->n_cats++], sizeof S->cats[0], "%s", c);
    }
    free(t);
    S->cats_loaded = 1;
    cats_view();
    store_gen++;
}

static void browse_finished(areq_t *q)
{
    json_tok_t *t;
    sstate_t *S = &ss[q->store];
    int n = q->err == HTTP_OK && q->status == 200 ? parse_body(q, &t) : -1;
    int page = q->tag > 1 ? (int)q->tag : 1;
    if (n <= 0 && page > 1) {                  // a later page failed: keep what is shown
        psa_log("store %d: page %d of the list failed (%d, HTTP %d)", q->store, page, q->err, q->status);
        S->pages = S->page;
        return;
    }
    if (n <= 0) {
        set_err_from(q, "Store");
        S->err_t = psa_now_ms();
        S->browse_loaded = 0;
        S->browse_failed = 1;
        S->n_results = 0;
        merge_results();
        store_gen++;
        return;
    }
    int a = t[0].type == JSON_ARR ? 0 : json_obj_get(q->buf, t, n, 0, "games");
    int cnt = a >= 0 && t[a].type == JSON_ARR ? t[a].size : 0;
    int keep = page > 1 && S->browse_loaded ? S->n_results : 0;
    int *r = malloc(sizeof *r * (size_t)(keep + cnt + 1));
    int k = 0;
    for (int i = 0; r && i < keep; i++) r[k++] = S->results[i];
    for (int i = 0; r && i < cnt; i++) {
        int gi = parse_summary(q->store, q->buf, t, n, json_arr_get(t, n, a, i)), dup = 0;
        for (int j = 0; gi >= 0 && j < k && !dup; j++) dup = r[j] == gi;
        if (gi >= 0 && !dup) r[k++] = gi;
    }
    int64_t pages = 1;
    if (t[0].type == JSON_OBJ) json_get_int(q->buf, t, n, 0, "pages", &pages);
    free(t);
    free(S->results);
    S->results = r;
    S->n_results = r ? k : 0;
    S->page = page;
    S->pages = pages < 1 ? 1 : pages > BROWSE_MAX_PAGES ? BROWSE_MAX_PAGES : (int)pages;
    if (cnt > 0 && S->page < S->pages && !browse_page(q->store, S->page + 1)) S->pages = S->page;   // no slot: stop here
    S->browse_loaded = 1;
    S->browse_failed = 0;
    S->err[0] = 0;
    merge_results();
    store_err[0] = 0;
    for (int s = 0; s < n_ss; s++) if (browse_in(s) && ss[s].err[0]) snprintf(store_err, sizeof store_err, "%s", ss[s].err);
    store_gen++;
}

static int any_reach(void)
{
    if (ps_net_online()) return 1;
    for (int s = 0; s < n_ss; s++) if (browse_in(s) && reach(s)) return 1;
    return 0;
}

static int any_loaded(void)
{
    for (int s = 0; s < n_ss; s++) if (browse_in(s) && ss[s].browse_loaded) return 1;
    return 0;
}

static int all_failed(void)
{
    int any = 0;
    for (int s = 0; s < n_ss; s++) {
        if (!browse_in(s)) continue;
        any = 1;
        if (!ss[s].browse_failed) return 0;
    }
    return any;
}

int pin_shell_store_state(void)
{
    ps_init();
    stores_sync();
    if (!any_reach()) return PIN_STORE_OFFLINE;
    if (any_loaded()) return PIN_STORE_READY;
    if (all_failed()) return PIN_STORE_ERROR;
    return PIN_STORE_LOADING;
}

const char *pin_shell_store_error(void) { return store_err; }
uint32_t pin_shell_store_generation(void) { ps_init(); stores_sync(); return store_gen; }

void pin_shell_store_browse(const char *query, const char *category, const char *creator_id)
{
    ps_init();
    stores_sync();
    snprintf(f_query, sizeof f_query, "%s", query ? query : "");
    snprintf(f_cat, sizeof f_cat, "%s", category ? category : "");
    snprintf(f_creator, sizeof f_creator, "%s", creator_id ? creator_id : "");
    store_gen++;
    browse_start();
}

// -1 while loading: no store answered yet and some are still busy. Once one
// store answered, its results show; slower stores append later.
int pin_shell_store_result_count(void)
{
    ps_init();
    stores_sync();
    if (!any_reach()) return n_results < 0 ? 0 : n_results;
    if (any_loaded()) return n_results < 0 ? 0 : n_results;
    for (int s = 0; s < n_ss; s++)
        if (browse_in(s) && !ss[s].browse_failed && (find_req(K_BROWSE, s, 0) || ss[s].browse_wanted)) return -1;
    return 0;
}

int pin_shell_store_result(int i, struct pin_store_game *out)
{
    if (i < 0 || i >= n_results || !results) return -1;
    *out = games[results[i]].g;
    return 0;
}

int pin_shell_store_category_count(void) { ps_init(); cats_view(); return n_cats; }
const char *pin_shell_store_category(int i) { return i >= 0 && i < n_cats ? cats[i] : ""; }

// ================================================================== creators
typedef struct { char id[48]; char name[64]; int state, store; uint64_t t; } creator_t;   // state 1 loading, 2 ok, 3 failed
static creator_t creators[32];

static void creator_finished(areq_t *q)
{
    creator_t *c = 0;
    for (int i = 0; i < 32; i++) if (creators[i].state == 1 && creators[i].store == q->store && !strcmp(creators[i].id, q->key)) c = &creators[i];
    if (!c) return;
    json_tok_t *t;
    int n = q->err == HTTP_OK && q->status == 200 ? parse_body(q, &t) : -1;
    c->state = 3;
    c->t = psa_now_ms();
    if (n > 0) {
        if (json_get_str(q->buf, t, n, 0, "name", c->name, sizeof c->name) == 0 && c->name[0]) c->state = 2;
        int a = json_obj_get(q->buf, t, n, 0, "games");
        for (int i = 0; a >= 0 && t[a].type == JSON_ARR && i < t[a].size; i++) parse_summary(q->store, q->buf, t, n, json_arr_get(t, n, a, i));
        free(t);
        store_gen++;
    }
}

int pin_shell_store_creator_name(const char *creator_id, char *name, int n)
{
    ps_init();
    stores_sync();
    if (n > 0) name[0] = 0;
    if (!creator_id || !creator_id[0] || n <= 0) return -1;
    int s = -1;
    for (int i = 0; i < n_games; i++)
        if (!strcmp(games[i].g.creator_id, creator_id)) {
            if (games[i].g.creator_name[0]) { snprintf(name, (size_t)n, "%s", games[i].g.creator_name); return 0; }
            if (s < 0) s = games[i].store;
        }
    if (s < 0) s = game_store("");
    creator_t *c = 0, *lru = &creators[0];
    for (int i = 0; i < 32; i++) {
        if (creators[i].state && creators[i].store == s && !strcmp(creators[i].id, creator_id)) c = &creators[i];
        if (creators[i].t < lru->t) lru = &creators[i];
    }
    if (c && c->state == 2) { snprintf(name, (size_t)n, "%s", c->name); return 0; }
    if (c && (c->state == 1 || psa_now_ms() - c->t < RETRY_MS)) return -1;
    if (!id_ok(creator_id)) return -1;
    if (!c) c = lru;
    char path[120];
    snprintf(path, sizeof path, "/api/v1/creators/%s", creator_id);
    if (req_get(K_CREATOR, s, path, 0, creator_id, 0)) {
        memset(c, 0, sizeof *c);
        snprintf(c->id, sizeof c->id, "%s", creator_id);
        c->state = 1;
        c->store = s;
        c->t = psa_now_ms();
    }
    return -1;
}

// ================================================================== detail
typedef struct {
    char     id[65];
    int      store;
    int      state;                // 1 loading, 2 ready, 3 failed
    uint64_t t;
    struct pin_store_detail d;
    char     shot_url[PIN_STORE_MAX_SHOTS][160];
} detail_t;

static detail_t details[MAX_DETAILS];

static detail_t *detail_find(int s, const char *id)
{
    for (int i = 0; i < MAX_DETAILS; i++) if (details[i].state && details[i].store == s && !strcmp(details[i].id, id)) return &details[i];
    return 0;
}

static detail_t *detail_start(int s, const char *id)
{
    detail_t *d = detail_find(s, id);
    if (d && (d->state == 1 || d->state == 2 || psa_now_ms() - d->t < RETRY_MS)) return d;
    if (!id_ok(id) || !store_on(s)) return 0;
    if (!d) {
        d = &details[0];
        for (int i = 0; i < MAX_DETAILS; i++) {
            if (!details[i].state) { d = &details[i]; break; }
            if (details[i].t < d->t) d = &details[i];
        }
    }
    char path[120];
    snprintf(path, sizeof path, "/api/v1/games/%s", id);
    if (!req_get(K_DETAIL, s, path, 1, id, 0)) return 0;
    memset(d, 0, sizeof *d);
    snprintf(d->id, sizeof d->id, "%s", id);
    d->store = s;
    d->state = 1;
    d->t = psa_now_ms();
    return d;
}

static void detail_finished(areq_t *q)
{
    detail_t *d = detail_find(q->store, q->key);
    if (!d || d->state != 1) return;
    d->t = psa_now_ms();
    json_tok_t *t;
    int n = q->err == HTTP_OK && q->status == 200 ? parse_body(q, &t) : -1;
    int gi = n > 0 ? parse_summary(q->store, q->buf, t, n, 0) : -1;
    if (gi < 0) { d->state = 3; free(t); store_gen++; return; }
    const char *js = q->buf;
    struct pin_store_detail *o = &d->d;
    o->s = games[gi].g;
    json_get_str(js, t, n, 0, "description", o->description, sizeof o->description);
    int lk = json_obj_get(js, t, n, 0, "links");
    for (int k = 0; lk >= 0 && t[lk].type == JSON_ARR && k < t[lk].size && o->n_links < PIN_SHELL_MAX_LINKS; k++) {
        int e = json_arr_get(t, n, lk, k);
        struct pin_link *L = &o->links[o->n_links];
        if (e < 0 || t[e].type != JSON_OBJ) continue;
        json_get_str(js, t, n, e, "type", L->type, sizeof L->type);
        if (json_get_str(js, t, n, e, "url", L->url, sizeof L->url) == 0 && L->url[0]) o->n_links++;
    }
    int sh = json_obj_get(js, t, n, 0, "screenshots");
    if (sh < 0 || t[sh].type != JSON_ARR) {
        int md = json_obj_get(js, t, n, 0, "media");
        sh = md >= 0 && t[md].type == JSON_OBJ ? json_obj_get(js, t, n, md, "screenshots") : -1;
    }
    for (int k = 0; sh >= 0 && t[sh].type == JSON_ARR && k < t[sh].size && o->n_shots < PIN_STORE_MAX_SHOTS; k++) {
        int e = json_arr_get(t, n, sh, k);
        char u[160] = "";
        if (e < 0 || t[e].type != JSON_OBJ) continue;
        if (json_get_str(js, t, n, e, "thumb_url", u, sizeof u) < 0 || !u[0]) json_get_str(js, t, n, e, "url", u, sizeof u);
        if (!u[0]) continue;
        snprintf(d->shot_url[o->n_shots], sizeof d->shot_url[0], "%s", u);
        o->n_shots++;
    }
    char v[160] = "";
    json_get_str(js, t, n, 0, "video_url", v, sizeof v);
    if (v[0]) store_url(o->video_url, sizeof o->video_url, q->store, v);
    free(t);
    d->state = 2;
    store_gen++;
}

static int detail_at(int s, const char *id, struct pin_store_detail *out)
{
    if (!out || !id_ok(id) || s < 0 || s >= n_ss) return -1;
    detail_t *d = detail_find(s, id);
    if (!d || d->state == 3) {
        if (!reach(s)) return -1;
        d = detail_start(s, id);
        if (!d) return store_on(s) ? 1 : -1;      // no free request slot yet: retried on the next call
    }
    if (d->state == 1) return 1;
    if (d->state != 2) return -1;
    d->t = psa_now_ms();
    *out = d->d;
    // the summary part may have been refreshed by a later browse
    game_t *g = game_find(s, id);
    if (g) out->s = g->g;
    for (int k = 0; k < out->n_shots; k++) out->shots[k] = img_out(img_want(s, id, 100 + k, d->shot_url[k]));
    return 0;
}

int pin_shell_store_detail(const char *id, struct pin_store_detail *out)
{
    ps_init();
    stores_sync();
    if (!id_ok(id)) return -1;
    return detail_at(game_store(id), id, out);
}

static struct pin_image art_at(int s, const char *id, int kind)
{
    struct pin_image g = { 0, 0, 0 };
    if (!id || kind < 0 || kind >= PIN_ART_KINDS || s < 0 || s >= n_ss) return g;
    game_t *G = game_find(s, id);
    if (!G) {                                // not in any list yet: the detail has the art URLs
        if (reach(s) && id_ok(id)) detail_start(s, id);
        return g;
    }
    if (!G->art[kind][0]) return g;
    return img_out(img_want(s, id, kind, G->art[kind]));
}

struct pin_image pin_shell_store_art(const char *id, int kind)
{
    ps_init();
    stores_sync();
    return art_at(id ? game_store(id) : 0, id, kind);
}

// ================================================================== engines for a format (6d)
// "Needs an engine for NES" -> Install: the marketplace's public engines for
// a format (GET /api/v1/games?type=engine&format=<f>; libpinsys keeps only
// items whose type is "engine" and whose provides lists the format). Asked
// of the first enabled store.
typedef struct { char format[33]; int state; uint64_t t; char id[65]; } engfor_t;   // state 1 loading, 2 found, 3 none, 4 error
static engfor_t engfor[8];

static void engfor_finished(areq_t *q)
{
    engfor_t *e = 0;
    for (int i = 0; i < 8; i++) if (engfor[i].state == 1 && !strcmp(engfor[i].format, q->key)) e = &engfor[i];
    if (!e) return;
    e->t = psa_now_ms();
    struct pinsys_store_engine one;
    int r = q->err == HTTP_OK && q->status == 200 && q->buf ? pinsys_store_engines_parse(q->buf, q->n, e->format, &one, 1) : -1;
    if (r > 0) {
        e->state = 2;
        snprintf(e->id, sizeof e->id, "%s", one.id);
        json_tok_t *t;                           // the engines' summaries: store art/title for the offer
        int n = parse_body(q, &t);
        int a = n > 0 ? (t[0].type == JSON_ARR ? 0 : json_obj_get(q->buf, t, n, 0, "games")) : -1;
        for (int i = 0; a >= 0 && t[a].type == JSON_ARR && i < t[a].size; i++) {
            int o = json_arr_get(t, n, a, i);
            char ty[16] = "";
            if (o >= 0 && json_get_str(q->buf, t, n, o, "type", ty, sizeof ty) == 0 && !strcmp(ty, "engine")) parse_summary(q->store, q->buf, t, n, o);
        }
        if (n > 0) free(t);
    } else e->state = r == 0 ? 3 : 4;
    store_gen++;
}

int pin_shell_store_engine_for(const char *format, char *engine_id, int n)
{
    ps_init();
    stores_sync();
    if (engine_id && n > 0) engine_id[0] = 0;
    if (!format || !format[0] || strlen(format) > 32 || !id_ok(format)) return -1;
    engfor_t *e = 0, *lru = 0;
    for (int i = 0; i < 8; i++) {
        if (engfor[i].state && !strcmp(engfor[i].format, format)) e = &engfor[i];
        if (!lru || (lru->state && (!engfor[i].state || engfor[i].t < lru->t))) lru = &engfor[i];
    }
    uint64_t now = psa_now_ms();
    if (e && e->state == 2) { if (engine_id && n > 0) snprintf(engine_id, (size_t)n, "%s", e->id); return 0; }
    if (e && e->state == 1) return find_req(K_ENGINES, -1, format) ? 1 : (e->state = 4, -1);
    if (e && now - e->t < RETRY_MS) return -1;   // none / failed recently
    if (!ps_net_online()) return -1;
    char path[160];
    snprintf(path, sizeof path, "/api/v1/games?type=engine&format=%s&per_page=100", format);
    if (!req_get(K_ENGINES, game_store(""), path, 0, format, 0)) return 1;   // no free slot: retried on the next call
    if (!e) e = lru;
    memset(e, 0, sizeof *e);
    snprintf(e->format, sizeof e->format, "%s", format);
    e->state = 1;
    e->t = now;
    return 1;
}

// ================================================================== account (per store)
static int flow, flow_store;               // flow: 0 none, 1 start queued, 2 device code shown
static struct pinsys_signin si;
static uint64_t next_poll_ms, expires_ms;
static char acct_err[64];
static int acct_err_store;
static int job_signout = -1;               // store to sign out of, -1 none

static void account_of(int s, struct pin_account *o)
{
    memset(o, 0, sizeof *o);
    struct pinsys_store st;
    if (flow == 1 && flow_store == s) o->state = PIN_ACCT_STARTING;
    else if (flow == 2 && flow_store == s) {
        o->state = PIN_ACCT_DEVICE_CODE;
        snprintf(o->user_code, sizeof o->user_code, "%s", si.user_code);
        snprintf(o->verify_url, sizeof o->verify_url, "%s", si.verification_url);
        uint64_t now = psa_now_ms();
        o->expires_s = expires_ms > now ? (int)((expires_ms - now) / 1000) : 0;
    } else if (!pinsys_store_get(s, &st) && st.signed_in) {
        o->state = PIN_ACCT_SIGNED_IN;
        snprintf(o->user_name, sizeof o->user_name, "%s", st.user_name);
    } else if (acct_err[0] && acct_err_store == s) o->state = PIN_ACCT_ERROR;
    else o->state = PIN_ACCT_SIGNED_OUT;
    if (acct_err_store == s) snprintf(o->error, sizeof o->error, "%s", acct_err);
}

void pin_shell_account(struct pin_account *o) { ps_init(); stores_sync(); account_of(0, o); }

static int sign_in_at(int s)
{
    if (flow) return flow_store == s ? 0 : -1;  // one sign-in at a time
    acct_err_store = s;
    if (s < 0 || s >= n_ss) return -1;
    if (!ps_net_online()) { snprintf(acct_err, sizeof acct_err, "Not connected to the network"); return -1; }
    if (!ps_card_ready() && pinsys_stores_location() != PINSYS_STORES_SYSTEM) {   // kept on the system drive, else the card
        snprintf(acct_err, sizeof acct_err, "Insert a Pinstant card first (the sign-in is kept on it)");
        return -1;
    }
    acct_err[0] = 0;
    flow = 1;
    flow_store = s;
    store_gen++;
    return 0;
}

int pin_shell_sign_in(void) { ps_init(); stores_sync(); return sign_in_at(0); }

void pin_shell_sign_in_cancel(void)
{
    ps_init();
    flow = 0;
    acct_err[0] = 0;
    memset(&si, 0, sizeof si);
    store_gen++;
}

static int sign_out_at(int s)
{
    if (!pinsys_store_signed_in(s) || job_signout >= 0) return -1;
    job_signout = s;
    return 0;
}

int pin_shell_sign_out(void) { ps_init(); stores_sync(); return sign_out_at(0); }

// ================================================================== library (per store, merged)
static int *lib, n_lib;

static void lib_merge(void)
{
    int total = 0;
    for (int s = 0; s < n_ss; s++) if (ss[s].lib_loaded) total += ss[s].n_lib;
    int *r = malloc(sizeof *r * (size_t)(total + 1)), k = 0;
    for (int s = 0; r && s < n_ss; s++)
        for (int i = 0; ss[s].lib_loaded && i < ss[s].n_lib; i++) r[k++] = ss[s].lib[i];
    free(lib);
    lib = r;
    n_lib = r ? k : 0;
}

static void lib_clear(int s)
{
    free(ss[s].lib);
    ss[s].lib = 0;
    ss[s].n_lib = 0;
    ss[s].lib_loaded = 0;
    req_cancel(find_req(K_LIBRARY, s, 0));
    lib_merge();
}

static void lib_finished(areq_t *q)
{
    sstate_t *S = &ss[q->store];
    if (q->status == 401) {                  // token revoked on the server
        acct_err_store = q->store;
        snprintf(acct_err, sizeof acct_err, "Signed out by the server: sign in again");
        if (job_signout < 0) job_signout = q->store;   // never call blocking libpinsys from here (busy hook path)
        lib_clear(q->store);
        store_gen++;
        return;
    }
    json_tok_t *t;
    int n = q->err == HTTP_OK && q->status == 200 ? parse_body(q, &t) : -1;
    if (n <= 0) { S->lib_dirty = 1; S->err_t = psa_now_ms(); return; }
    int a = t[0].type == JSON_ARR ? 0 : json_obj_get(q->buf, t, n, 0, "games");
    int cnt = a >= 0 && t[a].type == JSON_ARR ? t[a].size : 0;
    int *r = malloc(sizeof *r * (size_t)(cnt + 1)), k = 0;
    for (int i = 0; r && i < cnt; i++) {
        int gi = parse_summary(q->store, q->buf, t, n, json_arr_get(t, n, a, i));
        if (gi >= 0) r[k++] = gi;
    }
    free(t);
    free(S->lib);
    S->lib = r;
    S->n_lib = r ? k : 0;
    S->lib_loaded = 1;
    lib_merge();
    store_gen++;
}

static int any_signed_in(void)
{
    for (int s = 0; s < n_ss; s++) if (store_on(s) && pinsys_store_signed_in(s)) return 1;
    return 0;
}

int pin_shell_library_state(void)
{
    ps_init();
    stores_sync();
    if (!any_signed_in()) return 0;
    for (int s = 0; s < n_ss; s++) if (store_on(s) && pinsys_store_signed_in(s) && !ss[s].lib_loaded) return 1;
    return 2;
}

int pin_shell_library_count(void) { ps_init(); stores_sync(); return n_lib; }

int pin_shell_library_get(int i, struct pin_store_game *out)
{
    if (i < 0 || i >= n_lib) return -1;
    *out = games[lib[i]].g;
    return 0;
}

int pin_shell_library_owns(const char *id)
{
    if (!id) return 0;
    for (int i = 0; i < n_lib; i++) if (!strcmp(games[lib[i]].g.id, id)) return 1;
    return 0;
}

// ================================================================== downloads
typedef struct {
    char     id[65];
    int      store;
    int      adopt, expected_from, expected_to;
    char     store_id[40],store_base[128];
    int      state, update, phase;           // phase: 0 download, 1 install
    uint64_t total;
    volatile uint64_t bytes;
    volatile int inst;
    char     error[64];
} dl_t;

static dl_t dls[MAX_DLS];
static int n_dls;

static dl_t *dl_find(const char *id)
{
    for (int i = 0; i < n_dls; i++) if (!strcmp(dls[i].id, id)) return &dls[i];
    return 0;
}

int ps_store_busy(void)
{
    if (flow == 1 || job_signout >= 0) return 1;
    for (int i = 0; i < n_dls; i++)
        if (dls[i].state == PIN_DL_QUEUED || dls[i].state == PIN_DL_DOWNLOADING || dls[i].state == PIN_DL_INSTALLING) return 1;
    return 0;
}

static int dl_queue(int s, const char *id, int update)
{
    ps_auto_manual();
    ps_init();
    if (!id_ok(id) || s < 0 || s >= n_ss || !reach(s)) return -1;
    if (update && !ps_card_ready()) return -1;
    if (!update && !ps_card_ready() && !pinsys_store_signed_in(s)) return -1;   // nowhere to put it
    dl_t *d = dl_find(id);
    if (d && (d->state == PIN_DL_QUEUED || d->state == PIN_DL_DOWNLOADING || d->state == PIN_DL_INSTALLING)) return 0;
    if (!d) {
        if (n_dls == MAX_DLS) {              // reuse a finished slot
            for (int i = 0; i < n_dls && !d; i++) if (dls[i].state == PIN_DL_DONE || dls[i].state == PIN_DL_FAILED) d = &dls[i];
            if (!d) return -1;
        } else d = &dls[n_dls++];
    }
    memset((void *)d, 0, sizeof *d);
    snprintf(d->id, sizeof d->id, "%s", id);
    d->store = s;
    d->state = PIN_DL_QUEUED;
    d->update = update;
    game_t *g = game_find(s, id);
    if (g) d->total = g->g.size_bytes;
    store_gen++;
    return 0;
}

int pin_shell_store_get(const char *id) { stores_sync(); return id_ok(id) ? dl_queue(game_store(id), id, 0) : -1; }
int pin_shell_store_update(const char *id)
{
    stores_sync();
    if (!id_ok(id)) return -1;
    int o = pinsys_game_origin(id);              // updates come from the origin store only
    return dl_queue(o < 0 ? 0 : o, id, 1);       // sideloaded / store gone: the job fails with libpinsys' message
}

// Explicit user-confirmed adoption is separate from normal origin-bound update.
int pin_shell_store_adopt_update(int store,const char *store_id,const char *id,int from,int to)
{
    ps_init();stores_sync();
    if(ps_in_job||!id_ok(id)||!store_id||!store_id[0]||from<1||to<=from||!store_on(store)||!ps_card_ready())return -1;
    if(pinsys_store_is_bridge(store))return -1; /* a copied app is never linked to a bridge */
    struct pinsys_store selected;
    if(pinsys_store_get(store,&selected)||strcmp(selected.id,store_id)||!selected.enabled||
       pinsys_installed_version(id)!=from||pinsys_game_origin(id)!=PINSYS_ORIGIN_SIDELOADED)return -1;
    dl_t *existing=dl_find(id);
    if(existing&&(existing->state==PIN_DL_QUEUED||existing->state==PIN_DL_DOWNLOADING||existing->state==PIN_DL_INSTALLING))return -1;
    int r=dl_queue(store,id,1);if(r)return r;
    dl_t *d=dl_find(id);if(!d)return -1;
    d->adopt=1;d->expected_from=from;d->expected_to=to;
    snprintf(d->store_id,sizeof d->store_id,"%s",selected.id);
    snprintf(d->store_base,sizeof d->store_base,"%s",selected.url);
    return 0;
}

void pin_shell_download_status(const char *id, struct pin_dl_status *o)
{
    memset(o, 0, sizeof *o);
    dl_t *d = id ? dl_find(id) : 0;
    if (!d) return;
    o->state = d->state;
    o->total_bytes = d->total;
    o->done_bytes = d->bytes;
    snprintf(o->error, sizeof o->error, "%s", d->error);
    if (d->state == PIN_DL_DOWNLOADING && d->inst > 0) o->state = PIN_DL_INSTALLING;   // update path: no byte count
    if (o->state == PIN_DL_DOWNLOADING) o->progress = d->total ? (int)(d->bytes * 1000 / d->total) : 0;
    else if (o->state == PIN_DL_INSTALLING) o->progress = d->inst;
    else if (o->state == PIN_DL_DONE) o->progress = 1000;
    if (o->progress < 0) o->progress = 0;
    if (o->progress > 1000) o->progress = 1000;
}

// Fresh install with byte progress (active store = d->store): detail -> full
// package -> download -> install; the store becomes the game's origin.
static int get_full(dl_t *d)
{
    char path[120], *js = 0;
    size_t len;
    // A bridge builds the package when asked to: the answer then has "full".
    // d->total stays 0 meanwhile (the screens show "Preparing").
    int bridged = pinsys_store_is_bridge(d->store);
    snprintf(path, sizeof path, "/api/v1/games/%s%s", d->id, bridged ? "?prepare=1" : "");
    if (bridged) d->total = 0;
    int st = pinsys_api("GET", path, 0, 0, &js, &len);
    if (st != 200) {
        if (bridged && js) {                    // say what the bridge said
            json_tok_t et[16];
            char msg[300] = "";
            int en = json_parse(js, len, et, 16);
            if (en > 0 && et[0].type == JSON_OBJ) json_get_str(js, et, en, 0, "error", msg, sizeof msg);
            if (msg[0]) st = pinsys_fail(PINSYS_E_STATUS, "%s", msg);
        }
        free(js);
        return st < 0 ? st : PINSYS_E_STATUS;
    }
    int max = (int)(len / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    int n = t ? json_parse(js, len, t, max) : -1, r = PINSYS_E_FORMAT;
    int f = n > 0 ? json_obj_get(js, t, n, 0, "full") : -1;
    if (n > 0 && pinsys_needs_console_update(js, t, n, 0)) {
        f = -1;
        r = pinsys_fail(PINSYS_E_CONSOLE, "%s needs a console system update", d->id);
    }
    char url[300] = "", sha[72] = "", pkg[160];
    int64_t size = 0, ver = 0;
    if (f >= 0 && t[f].type == JSON_OBJ && json_get_str(js, t, n, f, "url", url, sizeof url) == 0 &&
        !json_get_int(js, t, n, f, "size", &size) && size > 0) {
        json_get_str(js, t, n, f, "sha256", sha, sizeof sha);
        json_get_int(js, t, n, f, "version", &ver);
        d->total = (uint64_t)size;
        snprintf(pkg, sizeof pkg, "pinstant/cache/%s-%d.tar.zst", d->id, (int)ver);
        r = pinsys_download(url, pkg, (uint64_t)size, strlen(sha) == 64 ? sha : 0, &d->bytes);
        if (!r) {
            d->phase = 1;
            d->state = PIN_DL_INSTALLING;
            r = pinsys_install_package(pkg, PINSYS_INSTALL_FORCE | PINSYS_INSTALL_FROM_STORE, 0, &d->inst);
            pinsys_card_rmtree(pkg);
            if (!r) pinsys_game_set_origin(d->id, d->store);
        }
    }
    free(t);
    free(js);
    return r;
}

static int adopt_safe(dl_t *d)
{
    struct pinsys_store selected;char suspended[65];
    if(pinsys_store_get(d->store,&selected)||!selected.enabled||strcmp(selected.id,d->store_id)||strcmp(selected.url,d->store_base)){
        pinsys_fail(PINSYS_E_CONFLICT,"Selected store changed; confirm Update again");return 0;
    }
    if(pinsys_installed_version(d->id)!=d->expected_from||pinsys_game_origin(d->id)!=PINSYS_ORIGIN_SIDELOADED){
        pinsys_fail(PINSYS_E_CONFLICT,"Local version or store link changed; confirm again");return 0;
    }
    if(psa_app_suspended(suspended)!=0){pinsys_fail(PINSYS_E_CONFLICT,"Quit the game paused in memory before updating");return 0;}
    const struct pin_abi *a=__pin_abi;
    if(!a||a->size<offsetof(struct pin_abi,app_suspend_list)+sizeof a->app_suspend_list||!a->app_suspend_list){
        pinsys_fail(PINSYS_E_CONFLICT,"Console cannot check saved games safely");return 0;
    }
    struct pin_suspend_entry list[49];int count=a->app_suspend_list(list,49,0);
    if(count<0||count>48){pinsys_fail(PINSYS_E_CONFLICT,"Saved-game list unavailable or too large");return 0;}
    int valid=0,invalid=0;
    for(int i=0;i<count;i++){
        // This API is exclusively the explicit Update-and-attach confirmation.
        // Its warning authorizes possible disk resume incompatibility, never
        // overwriting an app frozen in RAM. Preserve every snapshot file.
        if(list[i].in_ram){pinsys_fail(PINSYS_E_CONFLICT,"Quit the game paused in memory before updating");return 0;}
        if(list[i].valid)valid++;else invalid++;
    }
    if(count)psa_log("confirmed manual adoption: preserving disk snapshots resumable=%d invalid=%d",valid,invalid);
    return 1;
}
static int adopt_full(dl_t *d)
{
    if(!adopt_safe(d))return PINSYS_E_CONFLICT;
    char path[140],*js=0;size_t length=0;
    snprintf(path,sizeof path,"/api/v1/games/%s",d->id);
    int status=pinsys_api("GET",path,0,0,&js,&length);
    if(status!=200){free(js);return pinsys_fail(PINSYS_E_STATUS,"Selected store returned HTTP %d",status);}
    int cap=(int)(length/2)+64;json_tok_t *tokens=length<256u*1024u?malloc((size_t)cap*sizeof *tokens):0;
    int n=tokens?json_parse(js,length,tokens,cap):-1,r=PINSYS_E_VERIFY;char id[65],sid[40],url[300],sha[65];int64_t latest=0,to=0,bytes=0;
    int full=n>0?json_obj_get(js,tokens,n,0,"full"):-1,origin=n>0?json_obj_get(js,tokens,n,0,"origin"):-1;
    if(n>0&&!json_get_str(js,tokens,n,0,"id",id,sizeof id)&&!strcmp(id,d->id)&&
       !json_get_int(js,tokens,n,0,"latest_version",&latest)&&latest==d->expected_to&&full>=0&&origin>=0&&
       !json_get_str(js,tokens,n,origin,"store_id",sid,sizeof sid)&&!strcmp(sid,d->store_id)&&
       !json_get_int(js,tokens,n,full,"version",&to)&&to==d->expected_to&&to>d->expected_from&&
       !json_get_int(js,tokens,n,full,"size",&bytes)&&bytes>0&&bytes<=1900LL*1024*1024&&
       !json_get_str(js,tokens,n,full,"url",url,sizeof url)&&url[0]&&
       !json_get_str(js,tokens,n,full,"sha256",sha,sizeof sha)&&strlen(sha)==64&&
       !pinsys_needs_console_update(js,tokens,n,0)){
        int hex=1;for(int i=0;i<64;i++)if(!((sha[i]>='0'&&sha[i]<='9')||(sha[i]>='a'&&sha[i]<='f')))hex=0;
        if(hex){
            char pkg[180];snprintf(pkg,sizeof pkg,"pinstant/cache/adopt-%s-%d.tar.zst",d->id,d->expected_to);
            d->total=(uint64_t)bytes;r=pinsys_download(url,pkg,(uint64_t)bytes,sha,&d->bytes);
            if(!r&&!adopt_safe(d))r=PINSYS_E_CONFLICT;
            if(!r){d->phase=1;d->state=PIN_DL_INSTALLING;r=pinsys_install_sideload_update(pkg,d->id,d->expected_from,d->expected_to,&d->inst);}
            pinsys_card_rmtree(pkg);
            if(!r){
                struct pinsys_store check;
                if(pinsys_store_get(d->store,&check)||strcmp(check.id,d->store_id)||strcmp(check.url,d->store_base)||!check.enabled)
                    r=pinsys_fail(PINSYS_E_STORE,"Update installed; selected store changed before linking");
                else if(pinsys_game_set_origin(d->id,d->store))r=pinsys_fail(PINSYS_E_STORE,"Update installed; store link could not be saved");
            }
        }
    }
    if(r==PINSYS_E_VERIFY)pinsys_fail(r,"Store identity, version or verified package no longer matches");
    free(tokens);free(js);return r;
}

static void run_download(dl_t *d)
{
    ps_in_job = 1;
    d->state = PIN_DL_DOWNLOADING;
    int r = 0, was = pinsys_store_active();
    pinsys_store_use(d->store);
    if (!d->adopt && !d->update && pinsys_signed_in()) {
        char path[120], *js = 0;
        snprintf(path, sizeof path, "/api/v1/me/library/%s", d->id);
        int st = pinsys_api("POST", path, "{}", 1, &js, 0);
        free(js);
        if (st == 200 || st == 201) ss[d->store].lib_dirty = 1;
        else psa_log("library add %s: HTTP %d", d->id, st);
    }
    if (ps_card_ready()) {
        int inst = pinsys_installed_version(d->id) > 0;
        if(d->adopt)r=adopt_full(d);
        else if (d->update || (inst && pinsys_game_origin(d->id) == d->store)) {
            if (pinsys_store_is_bridge(d->store)) d->total = 0;      // prepared first, as in get_full
            r = pinsys_update_game(d->id, &d->inst);
        }
        else r = get_full(d);                    // new, or the same id from another store: this store becomes the origin
    }
    pinsys_store_use(was);
    ps_in_job = 0;
    if (r < 0) {
        d->state = PIN_DL_FAILED;
        snprintf(d->error, sizeof d->error, "%s", pinsys_last_error()[0] ? pinsys_last_error() : "Install failed");
    } else {
        d->state = PIN_DL_DONE;
        d->inst = 1000;
    }
    psa_log("%s %s: %d", d->update ? "update" : "get", d->id, r);
    ps_apps_rescan();
    ps_card_touch();
    store_gen++;
}

// ================================================================== store list sync
static uint32_t shape_of(void)
{
    uint32_t h = 2166136261u;
    int n = pinsys_store_count();
    for (int s = 0; s < n; s++) {
        struct pinsys_store st;
        pinsys_store_get(s, &st);
        h ^= hash_str(st.url) + (uint32_t)st.enabled * 7u + (uint32_t)s;
        h *= 16777619u;
    }
    return h ^ (uint32_t)n;
}

static void reset_store_data(void)
{
    for (int i = 0; i < MAX_INFLIGHT; i++) if (reqs[i].kind != K_PROBE) req_cancel(&reqs[i]);
    while (n_imgs) img_drop(n_imgs - 1);
    free(games); games = 0; n_games = cap_games = 0;
    for (int s = 0; s < NS; s++) { free(ss[s].results); free(ss[s].lib); free(ss[s].cats); }
    memset(ss, 0, sizeof ss);
    free(results); results = 0; n_results = -1;
    free(lib); lib = 0; n_lib = 0;
    memset(details, 0, sizeof details);
    memset(creators, 0, sizeof creators);
    memset(engfor, 0, sizeof engfor);
    n_cats = 0;
    store_err[0] = 0;
}

// Follow libpinsys' list: a changed shape (count / URLs / enabled) drops
// everything fetched before (indices moved) and browses again.
static void stores_sync(void)
{
    static uint32_t list_gen;
    if (pinsys_stores_generation() != list_gen) {   // accounts loaded / changed (pinsys_poll reload)
        list_gen = pinsys_stores_generation();
        store_gen++;
    }
    uint32_t sig = shape_of();
    if (sig == shape_sig && n_ss) return;
    int first = !n_ss;
    shape_sig = sig;
    reset_store_data();
    n_ss = pinsys_store_count();
    for (int s = 0; s < n_ss; s++) {
        struct pinsys_store st;
        pinsys_store_get(s, &st);
        ss[s].enabled = st.enabled;
        ss[s].browse_wanted = 1;
        ss[s].lib_dirty = 1;
        ss[s].ident = st.id[0] ? 2 : 0;
    }
    if (flow && flow_store >= n_ss) flow = 0;
    if (!first) { browse_start(); ps_apps_rescan(); }   // origins may point elsewhere now
    store_gen++;
}

// ================================================================== store list API (proposed 0.6)
// identity of a URL before adding it (one slot)
static struct { char url[128]; int state; struct pinsys_store_identity id; char err[96]; } probe;   // 1 loading, 2 ok, 3 failed

static void ident_finished(areq_t *q)
{
    struct pinsys_store_identity id;
    int ok = q->err == HTTP_OK && q->status == 200 && q->buf && !pinsys_store_identity_parse(q->buf, q->n, &id);
    if (q->kind == K_PROBE) {
        if (strcmp(probe.url, q->key) || probe.state != 1) return;
        if (ok) { probe.id = id; probe.state = 2; }
        else {
            probe.state = 3;
            if (q->err != HTTP_OK) snprintf(probe.err, sizeof probe.err, "Cannot reach %s", q->key);
            else snprintf(probe.err, sizeof probe.err, "Not a Pinstant store (HTTP %d)", q->status);
        }
        store_gen++;
        return;
    }
    ss[q->store].ident = 2;                   // K_IDENT: fill in a missing store_id (once per session)
    if (ok && !ps_in_job) pinsys_store_set_identity(q->store, &id);
}

#ifdef PIN_SHELL_HAS_STORES
int pin_shell_store_count(void) { ps_init(); stores_sync(); return n_ss; }

int pin_shell_store_info(int s, struct pin_store_info *o)
{
    ps_init();
    stores_sync();
    struct pinsys_store st;
    if (!o || pinsys_store_get(s, &st)) return -1;
    memset(o, 0, sizeof *o);
    snprintf(o->id, sizeof o->id, "%s", st.id);
    snprintf(o->name, sizeof o->name, "%s", st.name);
    snprintf(o->url, sizeof o->url, "%s", st.url);
    o->enabled = st.enabled;
    o->is_default = st.is_default;
    o->signed_in = st.signed_in;
    snprintf(o->user_name, sizeof o->user_name, "%s", st.user_name);
    sstate_t *S = &ss[s];
    o->state = !st.enabled ? PIN_STORE_OFFLINE : !reach(s) ? PIN_STORE_OFFLINE : S->browse_loaded ? PIN_STORE_READY
             : S->browse_failed ? PIN_STORE_ERROR : PIN_STORE_LOADING;
    snprintf(o->error, sizeof o->error, "%s", S->err);
    o->n_results = S->browse_loaded ? S->n_results : 0;
    return 0;
}

int pin_shell_store_identity(const char *url, struct pin_store_identity *o)
{
    ps_init();
    stores_sync();
    if (!url || (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) || strlen(url) > 120) return -1;
    char u[128];
    snprintf(u, sizeof u, "%s", url);
    size_t n = strlen(u);
    while (n && u[n - 1] == '/') u[--n] = 0;
    if (strcmp(probe.url, u) || (probe.state == 3 && !find_req(K_PROBE, -1, u))) {
        if (!strcmp(probe.url, u) && probe.state == 3) { snprintf(store_err, sizeof store_err, "%s", probe.err); return -1; }
        memset(&probe, 0, sizeof probe);
        snprintf(probe.url, sizeof probe.url, "%s", u);
        char full[200];
        snprintf(full, sizeof full, "%s/api/v1/store", u);
        if (!req_get(K_PROBE, 0, full, 0, u, 0)) { probe.url[0] = 0; return ps_net_online() ? 1 : -1; }
        probe.state = 1;
    }
    if (probe.state == 1) return 1;
    if (probe.state == 3) { snprintf(store_err, sizeof store_err, "%s", probe.err); return -1; }
    if (o) {
        memset(o, 0, sizeof *o);
        snprintf(o->store_id, sizeof o->store_id, "%s", probe.id.store_id);
        snprintf(o->name, sizeof o->name, "%s", probe.id.name);
        snprintf(o->description, sizeof o->description, "%s", probe.id.description);
        snprintf(o->url, sizeof o->url, "%s", probe.url);
        snprintf(o->operator_name, sizeof o->operator_name, "%s", probe.id.operator_name);
        snprintf(o->terms_url, sizeof o->terms_url, "%s", probe.id.terms_url);
        o->api_version = probe.id.api_version;
        o->already_added = pinsys_store_find(probe.id.store_id, probe.url) >= 0;
    }
    return 0;
}

int pin_shell_store_add(const char *url, const char *name)
{
    struct pin_store_identity id;
    int r = pin_shell_store_identity(url, &id);
    if (r) return r;                             // 1 = still asking the store
    if (!ps_card_ready()) { snprintf(store_err, sizeof store_err, "Insert a Pinstant card first"); return -1; }
    int i = pinsys_store_add_known(probe.url, name, &probe.id);
    if (i < 0) { snprintf(store_err, sizeof store_err, "%s", pinsys_last_error()); return -1; }
    stores_sync();
    return 0;
}

static int list_edit(int r)
{
    if (r < 0) { snprintf(store_err, sizeof store_err, "%s", pinsys_last_error()[0] ? pinsys_last_error() : "Cannot change the store list"); return -1; }
    stores_sync();
    store_gen++;
    return 0;
}

int pin_shell_store_remove(int s)
{
    ps_init();
    if (ps_store_busy() || ps_in_job) return -1;
    // A bridge's entry belongs to its package: it goes when the bridge is uninstalled.
    if (pinsys_store_is_bridge(s)) { snprintf(store_err, sizeof store_err, "Uninstall the bridge to remove it"); return -1; }
    return list_edit(pinsys_store_remove(s));
}
int pin_shell_store_set_enabled(int s, int on) { ps_init(); return ps_in_job ? -1 : list_edit(pinsys_store_set_enabled(s, on)); }
int pin_shell_store_rename(int s, const char *name) { ps_init(); return ps_in_job ? -1 : list_edit(pinsys_store_rename(s, name)); }

void pin_shell_store_browse_in(int s, const char *query, const char *category, const char *creator_id)
{
    f_store = s >= 0 && s < n_ss ? s : -1;
    pin_shell_store_browse(query, category, creator_id);
}

int pin_shell_store_result_store(int i) { return i >= 0 && i < n_results && results ? games[results[i]].store : -1; }
int pin_shell_library_store(int i) { return i >= 0 && i < n_lib ? games[lib[i]].store : -1; }
int pin_shell_store_detail_at(int s, const char *id, struct pin_store_detail *out) { ps_init(); stores_sync(); return detail_at(s, id, out); }
struct pin_image pin_shell_store_art_at(int s, const char *id, int kind) { ps_init(); stores_sync(); return art_at(s, id, kind); }
int pin_shell_store_get_from(int s, const char *id) { ps_init(); stores_sync(); return store_on(s) ? dl_queue(s, id, 0) : -1; }
void pin_shell_store_account(int s, struct pin_account *o) { ps_init(); stores_sync(); account_of(s, o); }
int pin_shell_store_sign_in(int s) { ps_init(); stores_sync(); return sign_in_at(s); }
int pin_shell_store_sign_out(int s) { ps_init(); stores_sync(); return s >= 0 && s < n_ss ? sign_out_at(s) : -1; }
#endif

#ifdef PIN_SHELL_HAS_SYSTEMS
// Proposed 0.5: 1 = runs on this console, 0 = needs a console system update,
// -1 = unknown (not loaded yet / old server). From the store lists/detail,
// which carry X-Pinstant-ABI.
int pin_shell_store_compat(const char *id)
{
    game_t *g = id ? game_find(game_store(id), id) : 0;
    return g ? g->compat : -1;
}
#endif

// ================================================================== poll
void ps_store_init(void)
{
    stores_sync();
    n_results = -1;
}

static void finish_requests(void)
{
    for (int i = 0; i < MAX_INFLIGHT; i++) {
        areq_t *q = &reqs[i];
        if (!q->used || !q->done) continue;
        if (q->store == 0 && q->kind != K_PROBE) {
            if (q->err == HTTP_OK) ps_set_server_ok(1);
            else if (q->err == HTTP_ERR_DNS || q->err == HTTP_ERR_CONNECT || q->err == HTTP_ERR_TIMEOUT) ps_set_server_ok(0);
        }
        switch (q->kind) {
        case K_CATS:    cats_finished(q); break;
        case K_BROWSE:  browse_finished(q); break;
        case K_DETAIL:  detail_finished(q); break;
        case K_LIBRARY: lib_finished(q); break;
        case K_CREATOR: creator_finished(q); break;
        case K_IMAGE:   img_finished(q); break;
        case K_ENGINES: engfor_finished(q); break;
        case K_IDENT:
        case K_PROBE:   ident_finished(q); break;
        }
        req_free(q);
    }
}

static int any_reach_at_all(void)
{
    for (int s = 0; s < n_ss; s++) if (store_on(s) && reach(s)) return 1;
    return 0;
}

void ps_store_poll(void)
{
    static int was_online;
    int online = ps_net_online();
    finish_requests();
    if (!ps_in_job) stores_sync();
    if (!online) {
        if (was_online) {                    // went offline: drop what is in flight (a card-only bridge carries on)
            for (int i = 0; i < MAX_INFLIGHT; i++) if (reqs[i].used && !reach(reqs[i].store)) req_cancel(&reqs[i]);
            for (int i = 0; i < n_imgs; i++) if (imgs[i].state == 1 && !reach(imgs[i].store)) imgs[i].state = 0;
            for (int i = 0; i < MAX_DETAILS; i++) if (details[i].state == 1 && !reach(details[i].store)) details[i].state = 0;
            for (int i = 0; i < 32; i++) if (creators[i].state == 1) creators[i].state = 0;
            for (int i = 0; i < 8; i++) if (engfor[i].state == 1) engfor[i].state = 0;
            if (probe.state == 1) probe.url[0] = 0;
            for (int s = 0; s < n_ss; s++) { if (reach(s)) continue; ss[s].browse_wanted = 1; if (ss[s].ident == 1) ss[s].ident = 0; }
            store_gen++;
        }
        was_online = 0;
        if (!any_reach_at_all()) return;
    }
    uint64_t now = psa_now_ms();
    int back = online && !was_online;
    was_online = online;
    for (int s = 0; s < n_ss; s++) {
        sstate_t *S = &ss[s];
        if (!S->enabled || !reach(s)) continue;
        if (back) { S->browse_wanted = S->browse_wanted || !S->browse_loaded; S->err[0] = 0; S->err_t = 0; }
        int retry_ok = !S->err_t || now - S->err_t >= RETRY_MS;
        if (!S->cats_loaded && retry_ok && !find_req(K_CATS, s, 0)) req_get(K_CATS, s, "/api/v1/categories", 0, 0, 0);
        if (browse_in(s) && !find_req(K_BROWSE, s, 0) &&
            ((S->browse_wanted && (retry_ok || !S->err[0])) || (!S->browse_loaded && S->browse_failed && retry_ok))) {
            S->browse_failed = 0;
            browse_start_one(s);
        }
        if (pinsys_store_signed_in(s) && (S->lib_dirty || !S->lib_loaded) && retry_ok && !find_req(K_LIBRARY, s, 0)) {
            if (req_get(K_LIBRARY, s, "/api/v1/me/library", 1, 0, 0)) S->lib_dirty = 0;
        }
        if (!pinsys_store_signed_in(s) && S->lib_loaded) { lib_clear(s); store_gen++; }
        if (!S->ident && !find_req(K_IDENT, s, 0) && req_get(K_IDENT, s, "/api/v1/store", 0, 0, 0)) S->ident = 1;
    }
    img_pump();

    if (ps_in_job) return;                   // light path (busy hook): no new jobs
    // ---- jobs (blocking, busy hook keeps the shell drawing) ----
    if (flow == 1) {
        ps_in_job = 1;
        int was = pinsys_store_active();
        pinsys_store_use(flow_store);
        int r = pinsys_signin_start("Pinstant console", &si);
        pinsys_store_use(was);
        ps_in_job = 0;
        if (!flow) return;                   // cancelled meanwhile
        if (r) {
            flow = 0;
            acct_err_store = flow_store;
            snprintf(acct_err, sizeof acct_err, "%s", pinsys_last_error()[0] ? pinsys_last_error() : "Sign-in failed");
        } else {
            flow = 2;
            now = psa_now_ms();
            next_poll_ms = now + (uint64_t)(si.interval_s > 0 ? si.interval_s : 5) * 1000;
            expires_ms = now + (uint64_t)(si.expires_in_s > 0 ? si.expires_in_s : 600) * 1000;
        }
        store_gen++;
        return;
    }
    if (flow == 2 && now >= expires_ms) {
        flow = 0;
        acct_err_store = flow_store;
        snprintf(acct_err, sizeof acct_err, "The code expired: try again");
        store_gen++;
    }
    if (flow == 2 && now >= next_poll_ms) {
        ps_in_job = 1;
        int was = pinsys_store_active();
        pinsys_store_use(flow_store);
        int r = pinsys_signin_poll(&si);
        pinsys_store_use(was);
        ps_in_job = 0;
        if (flow != 2) return;               // cancelled meanwhile
        now = psa_now_ms();
        if (r == 0) {
            flow = 0;
            acct_err[0] = 0;
            if (flow_store < n_ss) ss[flow_store].lib_dirty = 1;
            store_gen++;
        } else if (r == PINSYS_E_DENIED) {
            flow = 0;
            acct_err_store = flow_store;
            snprintf(acct_err, sizeof acct_err, "Sign-in was denied or expired");
            store_gen++;
        } else {
            next_poll_ms = now + (uint64_t)(si.interval_s > 0 ? si.interval_s : 5) * 1000;
        }
        return;
    }
    if (job_signout >= 0) {
        int s = job_signout;
        ps_in_job = 1;
        pinsys_store_signout(s);
        ps_in_job = 0;
        job_signout = -1;
        if (s < n_ss) lib_clear(s);
        store_gen++;
        return;
    }
    for (int i = 0; i < n_dls; i++)
        if (dls[i].state == PIN_DL_QUEUED) {
            int ready=ps_auto_manual_step();if(!ready)return;
            if(ready<0){dls[i].state=PIN_DL_FAILED;snprintf(dls[i].error,sizeof dls[i].error,"Previous update needs storage recovery");store_gen++;return;}
            run_download(&dls[i]);return;
        }
}
