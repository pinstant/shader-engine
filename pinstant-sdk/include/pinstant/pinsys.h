/*
 * pinsys.h - libpinsys: the console "policy" library any shell (dashboard)
 * links (PLATFORM_PLAN.md 6b). Kernel = mechanism (pin_abi.h), libpinsys =
 * policy: marketplace client (section 7), resumable downloads, package
 * installs and chained delta updates (section 5 / 5.1), device-code sign-in,
 * cloud save sync (section 8) and the clock from the server's Date header.
 *
 * Needs the manifest permissions: storage.all (card files), net (HTTP),
 * saves.all (sync), system (clock anchor). Games normally don't use it.
 *
 * Threading model: one thread. Calls marked (blocking) run until done but
 * call the busy hook (pinsys_set_busy_hook) every ~30 ms so the shell can
 * draw a progress frame, poll input and keep the system responsive. Pass a
 * progress pointer to read how far a long job is. Calls return 0 / >= 0 on
 * success and a negative PINSYS_E_* / PIN_E_* code on failure, with a
 * readable message from pinsys_last_error().
 *
 * Card paths are relative to the card root (PIN_ROOT_CARD), e.g.
 * "pinstant/cache/x.tar.zst".
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PINSYS_H
#define PINSTANT_PINSYS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PINSYS_E_HTTP      (-100)   /* transport error (DNS/connect/timeout) */
#define PINSYS_E_STATUS    (-101)   /* unexpected HTTP status (pinsys_last_status) */
#define PINSYS_E_FORMAT    (-102)   /* bad JSON / package / delta */
#define PINSYS_E_VERIFY    (-103)   /* size or sha256 mismatch */
#define PINSYS_E_AUTH      (-104)   /* not signed in / token rejected */
#define PINSYS_E_PENDING   (-105)   /* sign-in: user has not approved yet */
#define PINSYS_E_DENIED    (-106)   /* sign-in denied / expired */
#define PINSYS_E_OLDER     (-107)   /* package is not newer than the installed version */
#define PINSYS_E_CONFLICT  (-108)   /* save sync: server changed meanwhile (retried later) */
#define PINSYS_E_CONSOLE   (-109)   /* the game needs a newer console system (ABI) */
#define PINSYS_E_STORE     (-110)   /* store list: duplicate / no such store / disabled / default can't be removed */

/* ---- setup ---- */
/* server: "https://pinstant.ezmuze.co.uk" (or a custom origin, no trailing
 * slash); NULL uses the public default. Loads the configured store list and
 * legacy account mirror as needed. Sets up the HTTP transport on
 * the ABI's net calls and anchors the clock from every response. */
int  pinsys_init(const char *server);
void pinsys_set_busy_hook(void (*hook)(void *ctx), void *ctx);
const char *pinsys_last_error(void);
int  pinsys_last_status(void);              /* HTTP status of the last request */
/* https:// servers and stores need libpinhttp (verified TLS, mbedTLS): link
 * "pinhttp" and call pin_http_enable_pinsys() once (before or after
 * pinsys_init). Without it https:// requests fail with PINSYS_E_HTTP and
 * "HTTPS not available in this program". 1 if enabled. */
int  pinsys_https_available(void);
/* Developer mode (the console's remote tools are on): store requests then
 * ask for dev-channel builds too (X-Pinstant-Channel: dev). 0 without the
 * "system" permission. */
int  pinsys_dev_mode(void);
void pinsys_poll(void);                     /* call once per frame (keeps HTTP keep-alive tidy) */
/* The console's ABI (kernel sys_info; PIN_ABI_MAJOR/MINOR if it does not
 * say). Every marketplace request carries it as "X-Pinstant-ABI: M.m", so
 * the server adds "compatible" / "needs_console_update" to games. */
void pinsys_console_abi(uint32_t *major, uint32_t *minor);

/* ---- stores (PLATFORM_PLAN.md 7a) ----
 * The marketplaces this console uses, in PINSYS_STORES_FILE:
 *   [{"id": "<store_id>", "name", "url": "https://host" or "http://host:port", "enabled": bool,
 *     "added": <unix s>, "account": {"username","display","token"} | null}]
 * (other members are kept). Entry 0 is the default store: created from the
 * pinsys_init() server (PINSYS_DEFAULT_STORE_URL) when the file is missing;
 * it can be disabled but not removed; its id stays "" until the server
 * answers GET /api/v1/store (pinsys_store_refresh). Its account is mirrored
 * to the older pinstant/account.json.
 *
 * One store is ACTIVE (default: 0): pinsys_api, the sign-in calls,
 * pinsys_signed_in/user_name/signout and pinsys_get_game work on it.
 * pinsys_update_game and pinsys_sync_saves always use the game's ORIGIN
 * store (recorded at install in pinstant/games/<id>.origin.json =
 * {"store_id","url"}; games without it are SIDELOADED) and fail with
 * PINSYS_E_STORE if the game is sideloaded or its store gone / disabled. Every request
 * carries X-Pinstant-ABI. Store indices change only on add/remove. */
#define PINSYS_STORES_FILE       "pinstant/system/stores.json"
/* Where the list (and the per-store sign-ins) is kept: the console's system
 * drive (system/stores.json, PIN_ROOT_SYSTEM, kernel ABI rc5) when it has
 * one, else the card (PINSYS_STORES_FILE). On the first run with a system
 * drive the card's list is copied there. Written atomically. NONE: neither
 * is reachable yet (card not mounted): pinsys_poll() loads it when one is. */
#define PINSYS_STORES_NONE   0
#define PINSYS_STORES_CARD   1
#define PINSYS_STORES_SYSTEM 2
int  pinsys_stores_location(void);
#define PINSYS_DEFAULT_STORE_URL "https://pinstant.ezmuze.co.uk"   /* = the kernel's SYSUPDATE_DEFAULT_STORE */
#define PINSYS_MAX_STORES        16
struct pinsys_store {
    char    id[40];                         /* store_id (UUID), "" = not known yet */
    char    name[64];
    char    url[128];                       /* "https://host" / "http://host:port", no trailing slash */
    int     enabled, is_default, signed_in;
    int64_t added;                          /* unix seconds */
    char    user_name[64];                  /* display name when signed in */
};
struct pinsys_store_identity {             /* GET <url>/api/v1/store */
    char store_id[40], name[64], description[256], url[128];
    char operator_name[64], terms_url[160], icon_url[160];
    int  api_version, n_features;
    char features[8][16];                   /* "accounts", "saves", "publishing", ... */
};
uint32_t pinsys_stores_generation(void);   /* changes with every list edit */
int  pinsys_store_count(void);
int  pinsys_store_get(int i, struct pinsys_store *out);       /* 0 ok */
int  pinsys_store_find(const char *store_id, const char *url); /* index or -1 */
/* (blocking) Ask a URL who it is, without adding it (show it first). */
int  pinsys_store_fetch_identity(const char *url, struct pinsys_store_identity *out);
/* (blocking) Fetch the identity and append the store (name NULL/"" = its
 * own). Refuses a URL or store_id already listed. Returns the index. */
int  pinsys_store_add(const char *url, const char *name);
int  pinsys_store_remove(int i);                    /* not the default (0) */
int  pinsys_store_set_enabled(int i, int on);
int  pinsys_store_rename(int i, const char *name);
int  pinsys_store_refresh(int i);                   /* (blocking) fill in a missing store_id */
int  pinsys_store_use(int i);                       /* make i the active store */
int  pinsys_store_active(void);
int  pinsys_store_signed_in(int i);
int  pinsys_store_signout(int i);                   /* keeps that store's games playable */
/* Origin of an installed game: store index, PINSYS_ORIGIN_GONE if that
 * store is not in the list any more, PINSYS_ORIGIN_SIDELOADED if it has no
 * store (installed from the inbox or copied; also games installed by SDK
 * code older than 7a). Sideloaded games get no updates or save sync. */
#define PINSYS_ORIGIN_GONE       (-1)
#define PINSYS_ORIGIN_SIDELOADED (-2)
int  pinsys_game_origin(const char *id);
/* Its recorded origin; returns 0 if recorded, 1 if none (sideloaded:
 * store_id and url ""). */
int  pinsys_game_origin_info(const char *id, char store_id[40], char url[128]);
/* Record / change the store a game comes from (also: link a sideloaded
 * game to a store; updates then come from there). */
int  pinsys_game_set_origin(const char *id, int store);

/* ---- raw API access (blocking) ----
 * GET/POST JSON. *out = malloc'd NUL-terminated body (free it); returns the
 * HTTP status (>= 0) or < 0 on transport errors. `auth` adds the bearer. */
int pinsys_api(const char *method, const char *path, const char *json_body, int auth,
               char **out, size_t *out_len);

/* ---- downloads (blocking, resumable) ----
 * Download server path/URL `url` to card path `dest` (a ".part" file is
 * kept and resumed with Range). Verifies size/sha256 when given (sha256
 * may be NULL). progress: bytes so far (optional). */
int pinsys_download(const char *url, const char *dest, uint64_t size, const char *sha256_hex,
                    volatile uint64_t *progress);

/* ---- installs / updates (blocking) ----
 * Install a full package (.tar.zst on the card) into pinstant/games/<id>/,
 * via pinstant/games/<id>.new and a swap; every file's sha256 is checked.
 * flags: PINSYS_INSTALL_FORCE (allow same/older version). On success
 * *id_out (65 bytes, optional) receives the id. progress: permille. */
#define PINSYS_INSTALL_FORCE 1u
/* The package was downloaded from the active store. If that store is a
 * bridge, only engine-run data installs (docs/store-bridge.md). */
#define PINSYS_INSTALL_FROM_STORE 2u
int pinsys_install_package(const char *pkg, uint32_t flags, char *id_out, volatile int *progress);
/* Apply deltas (card paths, in chain order) to the installed game `id`;
 * swaps in only after all applied and verified (PLATFORM_PLAN.md 5.1). */
int pinsys_apply_deltas(const char *id, const char *const *deltas, int count, volatile int *progress);
/* Ask the server, then deltas or full package (downloads into
 * pinstant/cache/), install. Returns the new version, 0 if up to date.
 * Get and update refuse with PINSYS_E_CONSOLE when the server says the
 * game needs_console_update. */
int pinsys_update_game(const char *id, volatile int *progress);
/* Download + install the latest full package of `id` (new install) from
 * the active store, which becomes its origin. */
int pinsys_get_game(const char *id, volatile int *progress);
/* Install every pinstant/inbox/NAME.tar.zst (then delete it). Returns count.
 * Inbox installs are sideloaded (any recorded origin is dropped). */
int pinsys_install_inbox(volatile int *progress);
/* Remove an installed game (keeps its saves unless with_saves). */
int pinsys_uninstall(const char *id, int with_saves);
/* Installed version of `id` (manifest "version"), 0 if not installed. */
int pinsys_installed_version(const char *id);

/* ---- account: device-code sign-in ---- */
struct pinsys_signin {
    char device_code[96];
    char user_code[24];
    char verification_url[128];
    char verification_url_complete[160];
    int  interval_s, expires_in_s;
};
int  pinsys_signin_start(const char *client_name, struct pinsys_signin *s);   /* (blocking, one request) */
/* Poll once (call every interval_s): 0 = signed in (token stored in
 * pinstant/account.json), PINSYS_E_PENDING, PINSYS_E_DENIED, ... */
int  pinsys_signin_poll(struct pinsys_signin *s);
int  pinsys_signed_in(void);
const char *pinsys_user_name(void);         /* display name, "" if none */
int  pinsys_signout(void);

/* ---- cloud saves (PLATFORM_PLAN.md section 8) ----
 * Two-way sync of pinstant/saves/<id>/ with the server; newest "modified"
 * wins on both sides, the loser is kept as "<path>.conflict-<unix>".
 * State per file in pinstant/saves/<id>/.sync.json. Returns files changed. */
int  pinsys_sync_saves(const char *id);
int  pinsys_sync_all(void);                 /* every installed game */

/* ---- engines and formats (PLATFORM_PLAN.md 6d) ----
 * An engine is an installed app with manifest "type": "engine" and
 * "provides": [{"format","name","extensions","format_api"}]; an engine-run
 * game has "requires": {"format"} and "content" instead of an ELF entry.
 * The default engine per format is kept in PINSYS_ENGINES_FILE as
 * {"defaults": {"<format>": "<engine id>"}} (the kernel reads it at launch).
 * Resolution (kernel and SDK agree): defaults[format] if that engine is
 * installed and provides the format; else the installed engine with the
 * smallest id (strcmp) that provides it; none = the game needs an engine.
 * A format's display name is the default engine's provides[].name (else
 * the format id).
 *
 * The registry is scanned from pinstant/games/<id>/manifest.json lazily:
 * installs / uninstalls / set_default through libpinsys mark it stale;
 * call pinsys_formats_scan() after the card changed behind our back. */
#define PINSYS_ENGINES_FILE       "pinstant/system/engines.json"
#define PINSYS_MAX_FORMAT_ENGINES 16
#define PINSYS_MAX_EXTENSIONS     8
#define PINSYS_MAX_TAGS           10        /* manifest "tags" (6e) */
/* Format kinds (6e): provides[].kind "system" (emulated hardware) or
 * "runtime" (default). */
#define PINSYS_FORMAT_RUNTIME 0
#define PINSYS_FORMAT_SYSTEM  1
/* System art kinds: same numbering as pin_shell.h PIN_ART_ICON..CARD. */
#define PINSYS_SYS_ICON 0
#define PINSYS_SYS_HERO 1
#define PINSYS_SYS_LOGO 2
#define PINSYS_SYS_CARD 3
#define PINSYS_SYS_ART  4
struct pinsys_system {                      /* provides[].system of a "system" format */
    char name[48];                          /* "Atari 2600" */
    char maker[48];
    int  year, generation;                  /* 0 = not given */
    char description[512];
    char media[PINSYS_SYS_ART][160];        /* card paths ("pinstant/games/<engine>/media/..."), "" = none */
};
struct pinsys_engine {
    char id[65];
    char name[64];                          /* the engine's manifest title (id if none) */
    char version_name[32];
    int  version;
    int  format_api;                        /* provides[].format_api for this format (default 1) */
};
struct pinsys_format {
    char format[33];                        /* "nes" */
    char name[32];                          /* "NES" */
    int  n_extensions;
    char extensions[PINSYS_MAX_EXTENSIONS][16];   /* of the default engine, ".nes" */
    int  n_engines;                         /* engines providing it, sorted by id (the
                                               default is always included) */
    struct pinsys_engine engines[PINSYS_MAX_FORMAT_ENGINES];
    int  default_engine;                    /* index into engines */
    int  n_games;                           /* installed games requiring the format */
    /* 6e (from the default engine's provides[] entry) */
    int  kind;                              /* PINSYS_FORMAT_* */
    struct pinsys_system system;            /* kind SYSTEM only (else zeroed) */
};
/* Rescan now. Returns the number of formats provided by installed engines. */
int  pinsys_formats_scan(void);
/* Changes whenever the formats, their engines or the defaults change. */
uint32_t pinsys_formats_generation(void);
/* Formats provided by installed engines, sorted by format id. */
int  pinsys_format_count(void);
int  pinsys_format_get(int i, struct pinsys_format *out);     /* 0 ok */
int  pinsys_format_find(const char *format);                  /* index or -1 */
/* Default engine id for a format, NULL if no installed engine provides it.
 * Points into the registry: valid until the next (re)scan. */
const char *pinsys_engine_for(const char *format);
/* Display name of a format ("NES"); the format id if no engine names it. */
void pinsys_format_name(const char *format, char *out, size_t n);
/* Make engine_id the default for format (it must be installed and provide
 * the format); engine_id NULL or "" removes the choice (back to automatic).
 * Writes PINSYS_ENGINES_FILE atomically. 0 or < 0. */
int  pinsys_format_set_default(const char *format, const char *engine_id);
/* requires.format of an installed app ("" for native games and engines).
 * 0 ok, PIN_E_NOENT if not installed. */
int  pinsys_game_format(const char *id, char *format, size_t n);
/* 1 if the installed game is engine-run and no installed engine provides
 * its format, else 0. */
int  pinsys_game_needs_engine(const char *id);
/* Formats required by installed games that no installed engine provides
 * (sorted). Returns the count (may exceed max; only max are written). */
int  pinsys_needed_formats(char (*out)[33], int max);

/* ---- systems and tags (PLATFORM_PLAN.md 6e) ----
 * Systems = formats of kind SYSTEM provided by an installed engine (sorted
 * by format id); they are also in the pinsys_format_* list. */
int  pinsys_system_count(void);
int  pinsys_system_get(int i, struct pinsys_format *out);       /* 0 ok */
/* Tags of an installed game: its manifest "tags" then the derived ones:
 * "emulated" (its format is a system) or "native" (no requires.format, so
 * an ELF). Engines have only their manifest tags. Returns the count (may
 * exceed max; only max are written), PIN_E_NOENT if not installed. */
int  pinsys_game_tags(const char *id, char (*out)[33], int max);
/* Installed games (not engines) matching both filters; system_format NULL
 * or "" = any, tag NULL or "" = any (derived tags work: "emulated",
 * "native"). Fills ids (sorted, may be NULL) and returns the count. */
int  pinsys_games_filter(const char *system_format, const char *tag, char (*ids)[65], int max);
/* Every tag used by installed games (incl. derived ones), sorted. */
int  pinsys_tags(char (*out)[33], int max);

/* Marketplace: public engines providing a format, to offer "Needs an engine
 * for NES" -> Install. (blocking, one request:
 * GET /api/v1/games?type=engine&format=<f>&per_page=100; items are kept only
 * if their "type" is "engine" and their "provides" lists the format, so a
 * server that ignores the filters yields 0.) Returns the count (0 = none),
 * or < 0 on transport / HTTP errors. */
struct pinsys_store_engine {
    char id[65];
    char title[64];
    char version_name[32];
    int  latest_version;
    char format_name[32];                   /* provides[].name, "" if not given */
};
int  pinsys_store_engines_for(const char *format, struct pinsys_store_engine *out, int max);

/* ---- small helpers shells tend to need ---- */
int  pinsys_card_mkdirs(const char *path);  /* create parents of path */
int  pinsys_card_rmtree(const char *path);
int  pinsys_card_write(const char *path, const void *data, size_t len);   /* atomic */
void *pinsys_card_read(const char *path, size_t *len);                   /* malloc'd, NUL-terminated */
int  pinsys_sha256_file(uint32_t root, const char *path, char hex[65], uint64_t *size);

#ifdef __cplusplus
}
#endif
#endif
