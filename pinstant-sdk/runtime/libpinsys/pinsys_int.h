// pinsys_int.h - libpinsys internals. SPDX-License-Identifier: MIT
#ifndef PINSYS_INT_H
#define PINSYS_INT_H
#include <stdint.h>
#include <stddef.h>
#include "http.h"
#include "json.h"
#include "sha256.h"
#include "clock.h"
#include "tar.h"

extern char pinsys_server[128];
extern char pinsys_token[128];
extern char pinsys_user[64];

int   pinsys_fail(int code, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void  pinsys_busy(void);
int   pinsys_run(http_req *r);
void  pinsys_url(char *out, size_t cap, const char *path);
int   pinsys_request(const char *method, const char *path, const char *headers, const void *body,
                     size_t body_len, const char *ctype, int auth, char **out, size_t *out_len, http_req *keep);
int   pinsys_rmtree(uint32_t root, const char *path);
int   pinsys_write_file(uint32_t root, const char *path, const void *data, size_t len);
void *pinsys_read_file(uint32_t root, const char *path, size_t *len);
void  pinsys_account_load(void);
int   pinsys_path_ok(const char *p);    // relative, no "..", no "\\", no ':'

// The default store's old address and id (it moved to PINSYS_DEFAULT_STORE_URL,
// same id and accounts): pinsys_stores.c rewrites such entries.
#define PINSYS_MOVED_FROM_URL  "http://store.local:8095"
#define PINSYS_MOVED_STORE_ID  "887cfe62-9518-4f05-8fc5-dc844b2ead5e"
// https (pinsys_core.c): libpinhttp's pin_http_enable_pinsys() hands over its
// transport (plain + verified TLS) and an error describer; 0 = back to plain.
void  pinsys_set_tls(const struct http_transport *t, const char *(*describe)(int terr));
// engines (pinsys_engines.c): installs/uninstalls bump this so the format
// registry rescans lazily.
extern uint32_t pinsys_apps_changed;
// Store bridges (pinsys_bridge.c, docs/store-bridge.md).
struct pinsys_store_identity;
const char *pinsys_bridge_url_id(const char *url);          // "bridge://<id>" -> id, else 0
int  pinsys_store_is_bridge(int i);
void pinsys_bridge_store_id(char out[40], const char *package_id);
int  pinsys_store_add_bridge(const char *url, const struct pinsys_store_identity *id);
int  pinsys_bridge_package_check(const char *raw, size_t len, const char *const *paths, int npaths, char *title, size_t title_cap);
int  pinsys_bridged_item_check(const char *bridge_id, const char *raw, size_t len, const char *const *paths, int npaths);
int  pinsys_bridge_installed(const char *id, const char *title);
int  pinsys_bridge_ensure(const char *id, const char *title);
void pinsys_bridge_removed(const char *id);
int  pinsys_bridge_reconcile(void);
// Explicit confirmed sideload replacement: exact newer identity, full package,
// unchanged permissions/dependencies; never attaches an origin itself.
int pinsys_install_sideload_update(const char *package,const char *id,int from,int to,volatile int *progress);
// Automatic updates: bounded verification/staging, never the blocking job path.
// step:0 pending,1 installed base clean,2 validated stage ready,negative error.
struct pinsys_auto_stage;
struct pinsys_auto_stage *pinsys_auto_stage_open(const char *id,int from);
void pinsys_auto_stage_origin(struct pinsys_auto_stage *job,const char *store_url);   // the origin store's address
int pinsys_auto_stage_trust(struct pinsys_auto_stage *job,const char *origin_manifest);
int pinsys_auto_stage_step(struct pinsys_auto_stage *job);
int pinsys_auto_stage_package(struct pinsys_auto_stage *job,const char *package,int to);
int pinsys_auto_stage_commit(struct pinsys_auto_stage *job);
int pinsys_auto_stage_progress(const struct pinsys_auto_stage *job);
void pinsys_auto_stage_close(struct pinsys_auto_stage *job);
// Recovery/garbage collection is independent of preference; one filesystem
// operation/small directory slice per call,0 pending,1 finished,negative error.
int pinsys_auto_recover_step(void);
void pinsys_auto_recover_retry(void); // caller-controlled backoff/card recovery
// "X-Pinstant-ABI: M.m" + CRLF, for marketplace requests (pinsys_core.c).
const char *pinsys_abi_header(void);
// stores (pinsys_stores.c)
const char *pinsys_store_url(int i);      // "" if no such store
const char *pinsys_store_token(int i);    // "" if signed out
int   pinsys_store_set_account(int i, const char *token, const char *username, const char *display);
void  pinsys_stores_poll(void);         // pinsys_poll: load the list once the card / system drive appears
int   pinsys_enter_origin(const char *id);   // select the origin store; returns the previous index or < 0
void  pinsys_game_clear_origin(const char *id);
struct pinsys_store_identity;
int   pinsys_store_identity_parse(const char *js, size_t len, struct pinsys_store_identity *o);
int   pinsys_store_set_identity(int i, const struct pinsys_store_identity *id);
int   pinsys_store_add_known(const char *url, const char *name, const struct pinsys_store_identity *id);
// 1 if a game/detail/update object says "needs_console_update": true.
int   pinsys_needs_console_update(const char *js, const json_tok_t *t, int n, int obj);
struct pinsys_store_engine;
// Parse a /api/v1/games?type=engine&format= reply (shared with libpinshell's
// async store). Returns the number of matching engines (may exceed max).
int   pinsys_store_engines_parse(const char *js, size_t len, const char *format,
                                 struct pinsys_store_engine *out, int max);

// Cloud save sync as steps (pinsys_account.c): the blocking pinsys_sync_saves
// and libpinshell's sliced one (pin_shell_cloud_download) drive the same rules.
//   S = pinsys_ssync_open(id)            the base state and the local files (card)
//   while (pinsys_ssync_next(S, &op))    1: do op on the game's store, then
//       pinsys_ssync_result(S, status, body, len)   (status < 0: no answer)
//   n = pinsys_ssync_close(S)            .sync.json; files changed, or < 0
// LIST: GET op.path (JSON). GET: the file's bytes (checked and written by
// _result). PUT: send the card file op.card as application/octet-stream with
// op.headers; DELETE with op.headers. Local removes / conflict renames happen
// inside _next.
enum { PINSYS_SSYNC_LIST = 1, PINSYS_SSYNC_GET, PINSYS_SSYNC_PUT, PINSYS_SSYNC_DELETE };
struct pinsys_ssync_op {
    int  kind;
    char method[8];
    char path[600];                     // store-relative
    char headers[160];                  // extra header lines (CRLF-terminated)
    char card[440];                     // PUT: the card file to send
    int  index, count;                  // the file being synced, of how many
};
struct pinsys_ssync;
struct pinsys_ssync *pinsys_ssync_open(const char *id);   // 0: out of memory
int   pinsys_ssync_next(struct pinsys_ssync *S, struct pinsys_ssync_op *op);
void  pinsys_ssync_result(struct pinsys_ssync *S, int status, const char *body, size_t len);
int   pinsys_ssync_close(struct pinsys_ssync *S);

#define PINSYS_GAMES "pinstant/games"
#define PINSYS_SAVES "pinstant/saves"
#define PINSYS_CACHE "pinstant/cache"
#define PINSYS_INBOX "pinstant/inbox"
#endif
