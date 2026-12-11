// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// pinshell_int.h - libpinshell internals.
//
// shell_abi.c is the only file that includes pin_abi.h; it exposes the
// kernel calls below with neutral types and everything else includes
// pin_shell.h (+ this header). Since pin_shell.h DRAFT 0.3 the two headers
// can be included together (card/net structs are pin_shell_*, PIN_CARD_*
// shared), so this split is only a tidy boundary now, not a requirement.
#ifndef PINSHELL_INT_H
#define PINSHELL_INT_H

#include <stdint.h>
#include <stddef.h>

// --------------------------------------------------------------- shell_abi.c
// Kernel error codes libpinshell looks at (== PIN_E_*; checked in shell_abi.c).
#define PSA_E_INVAL  (-1)
#define PSA_E_NOSYS  (-2)
#define PSA_E_NOENT  (-4)
#define PSA_E_ACCES  (-6)
#define PSA_E_BUSY   (-11)

typedef struct {
    int      state;                  // PIN_CARD_* (shared with pin_shell.h)
    int      fs;                     // PIN_CARDFS_* (same numbering as pin_shell.h PIN_FS_*)
    int      read_only, format, progress;
    uint32_t generation;
    uint64_t size_bytes, free_bytes;
    char     label[24], volume_id[40], error[64], busy_text[48];
} psa_card_t;

typedef struct {
    char id[65];
    int  shell, playable, version, sdk_api;
} psa_app_t;

#define PSA_ROOT_CARD   0
#define PSA_ROOT_APPS   1
#define PSA_ROOT_SYSTEM 2            // the system drive's /system/ (ABI rc5)
#define PSA_ROOT_GAME   3            // this shell's own install folder

int      psa_card_info(psa_card_t *o);                 // 0 ok, < 0 (no permission / NOSYS)
int      psa_card_format(void);
int      psa_card_adopt(void);
int      psa_app_scan(psa_app_t *out, int max, int first);
int      psa_app_launch(const char *id);              // 0 after modal close; full-screen success does not return
int      psa_app_suspended(char id[65]);              // 1 = present
int      psa_app_resume(void);                         // returns only on failure
int      psa_app_quit_suspended(uint32_t grace_ms);
// Network: -1 = no network service; else bit0 link, bit1 configured; ip = a.b.c.d
int      psa_net(char ip[16]);
uint64_t psa_now_ms(void);
void     psa_yield(void);                             // sys_yield: the kernel moves network packets here
int64_t  psa_utc_s(void);
int      psa_setting_get(const char *key, char *val, int cap);   // length or < 0
const char *psa_self_id(void);
// Boot: the app that ran before this (re)start. 0 = there was one.
int      psa_last_run(char *id, int idsz, int *status);
void    *psa_read(int root, const char *path, size_t *len);      // malloc'd, NUL-terminated
// Calls fn(name, is_dir, size, ctx) for every entry of a folder; < 0 if absent.
int      psa_list(int root, const char *dir, void (*fn)(const char *name, int is_dir, uint64_t size, void *ctx), void *ctx);
int      psa_exists(int root, const char *path);
int      psa_write(int root, const char *path, const void *data, size_t len);   // atomic; 0 / < 0
int      psa_rmtree(int root, const char *path);  // a file or a whole folder; 0 (also if absent) / < 0
void     psa_exit(int code) __attribute__((noreturn));
// Remote tools (ABI rc5; "system"). < 0: no such call / permission / service.
typedef struct {
    int  enabled, listening, port, n_paired, code_expires_s;
    char pairing_code[8], ip[16];
    int  forced;                     // developer mode forced on (PIN_REMOTE_FORCED)
} psa_remote_t;
int      psa_remote_status(psa_remote_t *o);
int      psa_remote_set_enabled(int on);
int      psa_remote_client(int i, char id[24], char name[64], int64_t *paired, int64_t *last_seen);
int      psa_remote_revoke(const char *id);
void     psa_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Observe kernel events (chained onto pin_input_event_hook). type: PSA_EV_*.
#define PSA_EV_CARD 1
#define PSA_EV_NET  2
#define PSA_EV_JOB  3
void     psa_hook_events(void (*fn)(int type, int value));

// --------------------------------------------------------------- shell_image.c
// Decode PNG/JPEG bytes to ARGB8888 (malloc'd w*h u32). NULL on failure.
uint32_t *ps_decode_image(const void *data, size_t len, int *w, int *h);

// --------------------------------------------------------------- shell_core.c
extern int ps_in_job;                 // a blocking job runs (busy hook active)
void ps_init(void);
void ps_busy_tick(void);              // called by the libpinsys busy hook
int  ps_card_ready(void);             // READY (writable card with /pinstant)
int  ps_net_online(void);
void ps_apps_rescan(void);            // re-read the installed list (after installs)
void ps_card_touch(void);             // bump the card generation (inbox count etc.)
int  ps_app_title(const char *id, char *title, int n);   // 0 if installed
void ps_set_server_ok(int ok);
const char *ps_server_hostport(void);

// Automatic updates (shell_auto.c), foreground-only.
void ps_auto_poll(void);
void ps_auto_before_http(void);
void ps_auto_manual(void);
int ps_auto_manual_step(void); /*0 waiting,1 safe,negative unresolved journal */

// --------------------------------------------------------------- shell_system.c
// Called from ps_init: links shell_system.o into every shell, so its 0.7
// calls replace weak stand-ins a shell may carry (apps/dashboard shell_v07.c).
void ps_system_init(void);

// --------------------------------------------------------------- shell_bridge.c
// Store bridges: "bridge://<package id>" stores answered by a script
// (docs/store-bridge.md).
void ps_bridge_init(void);            // registers the scheme with the HTTP client
void ps_bridge_sync(void);            // installed bridge packages <-> store entries (cheap; every poll)
void ps_bridge_close_all(void);
void ps_bridge_forget(const char *id);
int  ps_bridge_local(int s);          // store s is a bridge that works without the network
int  ps_bridge_failing(int s, char *why, size_t cap);
int  ps_bridge_open_count(void);
uint32_t ps_bridge_longest_poll_us(void);
void ps_bridge_folder(const char *id, const char *name, char *out, size_t cap);
void ps_bridge_sweep_begin(void);
int  ps_bridge_sweep_allows(int s);
void ps_bridge_sweep_end(void);

// --------------------------------------------------------------- shell_store.c
void ps_store_init(void);
void ps_store_poll(void);             // async HTTP, decodes, account polling, jobs
int  ps_store_busy(void);             // a download/install job is queued or running
// --------------------------------------------------------------- 6e proposal
// Proposed pin_shell.h 0.5 additions (systems + tags, PLATFORM_PLAN 6e),
// implemented in shell_core.c under PIN_SHELL_HAS_SYSTEMS. Until pin_shell.h
// declares them (and defines PIN_SHELL_HAS_SYSTEMS), builds that define
// PIN_SHELL_PROPOSE_05 (the host tests) get them from here.
#if defined(PIN_SHELL_PROPOSE_05) && !defined(PIN_SHELL_HAS_SYSTEMS)
#define PIN_SHELL_HAS_SYSTEMS 1
struct pin_image;
struct pin_system_info {
    char format[33];                   /* "nes" */
    char name[48];                     /* "Nintendo Entertainment System" */
    char short_name[32];               /* the format's display name, "NES" */
    char maker[48];
    int  year, generation;             /* 0 = unknown */
    char description[512];
    char engine_name[64];              /* default engine */
    int  n_games;                      /* installed games of this system */
};
/* Systems (formats of kind "system" with an installed engine), by format id.
 * Indices are valid until pin_shell_apps_generation() changes. */
int  pin_shell_system_count(void);
int  pin_shell_system_get(int i, struct pin_system_info *out);           /* 0 ok */
/* kind: PIN_ART_ICON, _HERO, _LOGO or _CARD (from the default engine's package) */
struct pin_image pin_shell_system_art(int i, int kind);
/* Tags of installed app i: manifest tags, then derived "emulated" (system
 * format) / "native" (own ELF). Returns the count (only max written). */
int  pin_shell_app_tags(int i, char (*tags)[33], int max);
int  pin_shell_app_has_tag(int i, const char *tag);
/* Every tag of the installed games (derived ones included), sorted. */
int  pin_shell_tag_count(void);
int  pin_shell_tag_get(int i, char *tag, int n);                         /* 0 ok */
/* Installed games (never engines) of a system (format id) and/or with a tag
 * (NULL/"" = any): fills app indices, returns the count. */
int  pin_shell_apps_filter(const char *system_format, const char *tag, int *idx, int max);
/* Store game compatibility with this console's ABI (X-Pinstant-ABI):
 * 1 runs here, 0 needs a console system update, -1 unknown. (Alternative:
 * append "int compatible, needs_console_update;" to struct pin_store_game.) */
int  pin_shell_store_compat(const char *id);
#endif

// --------------------------------------------------------------- 7c proposal
// Proposed pin_shell.h 0.8 additions (send to console: a theme background
// from a phone, PLATFORM_PLAN 7c; store API docs/marketplace-api.md "Send
// to console"), implemented in shell_send.c. Same pattern as 0.5 / 0.6:
// until pin_shell.h has them (with #define PIN_SHELL_HAS_SEND 1), builds
// defining PIN_SHELL_PROPOSE_08 get them from here (shell_send.c does).
#if defined(PIN_SHELL_PROPOSE_08) && !defined(PIN_SHELL_HAS_SEND)
#define PIN_SHELL_HAS_SEND 1
struct pin_image;
enum pin_send_state {
    PIN_SEND_IDLE = 0,
    PIN_SEND_STARTING,                 /* asking the store for a code */
    PIN_SEND_WAITING,                  /* code + url valid: show the QR code */
    PIN_SEND_DOWNLOADING,              /* the phone uploaded; fetching the file */
    PIN_SEND_DONE,                     /* the file is here: pin_shell_send_take() */
    PIN_SEND_EXPIRED,                  /* 10 minutes passed (or the code was used elsewhere) */
    PIN_SEND_FAILED                    /* error says why; start again */
};
struct pin_send_info {
    int  state;                        /* enum pin_send_state */
    char kind[16];                     /* "background" */
    char code[16];
    char url[192];                     /* <store>/u/<code>: show as a QR code */
    int  expires_in;                   /* seconds left (WAITING) */
    /* the uploaded file (DOWNLOADING, DONE) */
    char file_id[48];
    char name[96];                     /* the phone's file name */
    char mime[32];                     /* "image/jpeg" */
    char fit[12];                      /* "cover" / "contain" (already applied) */
    int  width, height;                /* 1920x1080 for backgrounds */
    int  size;                         /* bytes */
    int  progress;                     /* 0..1000 while DOWNLOADING */
    int  error_status;                 /* HTTP status of the failure, 0 = network */
    char error[96];                    /* "" unless FAILED */
};
/* Open a code (POST /api/v1/console/uploads) for kind ("background") with
 * the default store's device token, then long-poll it and download the
 * file from pin_shell_poll(); nothing blocks. A new start cancels the
 * previous one (here and at the store). 0 started, -1 refused (no network,
 * not signed in, bad kind): pin_shell_send_info().error. */
int  pin_shell_send_start(const char *kind);
void pin_shell_send_info(struct pin_send_info *out);
/* DONE: hand over the file bytes (malloc'd; free() them) and go IDLE.
 * The SHA-256 the store announced is already checked. 0 ok, -1 not DONE. */
int  pin_shell_send_take(void **data, size_t *len);
/* The player left the screen: the code stops working (also at the store). */
void pin_shell_send_cancel(void);
/* Decode PNG / JPEG bytes (a background, a downloaded picture) to ARGB8888.
 * pixels is malloc'd: release it with pin_shell_image_free(). NULL pixels =
 * not an image this decoder reads (or out of memory). */
struct pin_image pin_shell_image_decode(const void *data, size_t len);
void pin_shell_image_free(struct pin_image *img);
#endif
void ps_send_poll(void);              // shell_send.c, from pin_shell_poll()
void ps_web_poll(void);               // shell_web.c (7b), from pin_shell_poll()

// --------------------------------------------------------------- 7a proposal
// Proposed pin_shell.h 0.6 additions (several stores, PLATFORM_PLAN 7a),
// implemented in shell_store.c / shell_core.c under PIN_SHELL_HAS_STORES.
// Same pattern as 0.5: until pin_shell.h has them (with
// #define PIN_SHELL_HAS_STORES 1), builds defining PIN_SHELL_PROPOSE_06 get
// them from here. The older calls keep working: browse / results / library
// cover all enabled stores, detail / art / get use the first enabled store
// that lists the game (else the default), the account calls the default
// store, update the game's origin store.
#if defined(PIN_SHELL_PROPOSE_06) && !defined(PIN_SHELL_HAS_STORES)
#define PIN_SHELL_HAS_STORES 1
struct pin_image;
struct pin_account;
struct pin_store_detail;
struct pin_store_info {
    char id[40];                       /* store_id, "" until the store has answered */
    char name[64];
    char url[128];
    int  enabled, is_default, signed_in;
    char user_name[64];
    int  state;                        /* enum pin_store_state of this store's browse */
    char error[96];                    /* why it failed ("" if fine) */
    int  n_results;                    /* its part of the merged results */
};
struct pin_store_identity {            /* GET <url>/api/v1/store */
    char store_id[40], name[64], description[256], url[128];
    char operator_name[64], terms_url[160];
    int  api_version;
    int  already_added;                /* that URL or store_id is in the list */
};
/* The list (index 0 = the default store). Indices change on add/remove:
 * pin_shell_store_generation() changes then. */
int  pin_shell_store_count(void);
int  pin_shell_store_info(int s, struct pin_store_info *out);            /* 0 ok */
/* Ask a URL who it is, without adding it (show it to the player first).
 * 0 = out filled, 1 = asking, -1 = failed (pin_shell_store_error()). */
int  pin_shell_store_identity(const char *url, struct pin_store_identity *out);
/* Add (asks its identity first: 1 = call again, 0 = added, -1 = refused:
 * duplicate URL / store_id, not a store, no card). name NULL = its own. */
int  pin_shell_store_add(const char *url, const char *name);
int  pin_shell_store_remove(int s);                    /* not the default; -1 while busy */
int  pin_shell_store_set_enabled(int s, int on);
int  pin_shell_store_rename(int s, const char *name);
/* Browse one store (s >= 0) or all enabled stores (s = -1); the store
 * switcher. pin_shell_store_browse() keeps the last choice. */
void pin_shell_store_browse_in(int s, const char *query, const char *category, const char *creator_id);
/* The store of merged result i / library entry i (badge, detail page). */
int  pin_shell_store_result_store(int i);
int  pin_shell_library_store(int i);
/* A game of a given store (two stores may list the same id). */
int  pin_shell_store_detail_at(int s, const char *id, struct pin_store_detail *out);   /* 0 / 1 loading / -1 */
struct pin_image pin_shell_store_art_at(int s, const char *id, int kind);
int  pin_shell_store_get_from(int s, const char *id);  /* installs it with s as its origin */
/* Confirmed full replacement of a sideload only; exact store identity and
 * installed/target versions. Queues after confirmation, attaches only on success. */
/* Explicit confirmation includes disk resume-state compatibility risk. */
int pin_shell_store_adopt_update(int s,const char *store_id,const char *id,int from,int to);
/* Accounts per store (sign-in, library); signing out keeps games playable. */
void pin_shell_store_account(int s, struct pin_account *out);
int  pin_shell_store_sign_in(int s);                   /* one sign-in at a time; cancel: pin_shell_sign_in_cancel */
int  pin_shell_store_sign_out(int s);
/* Origin of installed app i: its store index; -1 = that store was removed
 * (it stays playable, no updates); -2 = sideloaded ("Sideloaded": no store,
 * no updates, no save sync until linked; also built-in apps and games
 * installed by pre-7a SDK code). */
#define PIN_SHELL_ORIGIN_GONE       (-1)
#define PIN_SHELL_ORIGIN_SIDELOADED (-2)
int  pin_shell_app_origin(int i);
/* Link a (sideloaded) app to store s: updates and save sync then use s. */
int  pin_shell_app_set_origin(int i, int s);
#endif

// --------------------------------------------------------------- 3a proposal
// pin_shell.h 0.7 (dashboard versions + remote tools, PLATFORM_PLAN 3a),
// proposed by D and implemented in shell_system.c. pin_shell.h already
// declares them (PIN_SHELL_HAS_VERSIONS / PIN_SHELL_HAS_REMOTE); builds
// against an older pin_shell.h that define PIN_SHELL_PROPOSE_07 get them
// from here. Backed by ABI 1.0-rc5: PIN_ROOT_SYSTEM (system/shells/<id>/,
// system/shell.json) and remote_status / remote_set_enabled /
// remote_client / remote_revoke; restart = sys_exit (the boot flow starts
// the active version again).
#if defined(PIN_SHELL_PROPOSE_07) && !defined(PIN_SHELL_HAS_VERSIONS)
#define PIN_SHELL_HAS_VERSIONS 1
struct pin_shell_version {
    char     version[32];              /* "1.4.2" */
    int      installed, in_store;
    int      running;                  /* the one drawing this */
    int      active;                   /* the one the next start launches */
    int      pinned;
    int64_t  released;                 /* unix seconds, 0 = unknown */
    uint64_t size_bytes;
    char     notes[160];               /* what's new, one line */
};
uint32_t pin_shell_versions_generation(void);
int  pin_shell_versions_state(void);
int  pin_shell_version_count(void);
int  pin_shell_version_get(int i, struct pin_shell_version *out);
int  pin_shell_version_follow_latest(void);
int  pin_shell_version_set_follow_latest(int on);
int  pin_shell_version_pin(const char *version);
int  pin_shell_version_progress(void);
void pin_shell_restart_shell(void);
#endif
#if defined(PIN_SHELL_PROPOSE_07) && !defined(PIN_SHELL_HAS_REMOTE)
#define PIN_SHELL_HAS_REMOTE 1
struct pin_remote_info {
    int  enabled, listening, port;
    char pairing_code[8];
    int  code_expires_s;
    int  n_paired;
    char ip[16];
};
struct pin_remote_pc {
    char     id[24], name[64];
    int64_t  paired, last_seen;
};
void pin_shell_remote(struct pin_remote_info *out);
int  pin_shell_remote_set_enabled(int on);
int  pin_shell_remote_pc(int i, struct pin_remote_pc *out);
int  pin_shell_remote_revoke(const char *id);
#endif

// Audio stream (shell_sound.c): the app's one push stream, 48 kHz mono s16.
int  psa_audio_open(uint32_t rate, uint32_t channels, uint32_t buffer_frames);   // 0 ok
int  psa_audio_write(const int16_t *frames, uint32_t count);                    // frames taken
int  psa_audio_queued(void);
void ps_sound_poll(void);                                                        // shell_sound.c

#endif
