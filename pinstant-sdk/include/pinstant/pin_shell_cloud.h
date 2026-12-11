/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 *
 * pin_shell_cloud.h - libpinshell: cloud suspends (PROPOSED, agent A, for
 * agent D's dashboard; agent E: fold into pin_shell.h when it settles).
 * A suspended game's card snapshot (<card>/pinstant/suspend/<id>/suspend.pss)
 * synced with the game's ORIGIN store under the signed-in account
 * (console docs/suspend-design.md 7, docs/marketplace-api.md "Cloud
 * suspends"). Everything runs from pin_shell_poll() in slices: no call
 * blocks, the dashboard keeps its frame rate. One operation at a time.
 *
 * The user's rules (2026-12-06, console docs/suspend-design.md 9):
 *  - every snapshot on the card is uploaded automatically in the
 *    background (pin_shell_cloud_auto, on by default): after each
 *    suspend to the card, from pin_shell_poll();
 *  - a conflict (the cloud has a suspend this console hasn't seen) is
 *    never settled here: it waits in pin_shell_cloud_conflicts() until
 *    the player chooses one of the two (pin_shell_cloud_resolve);
 *  - saves changed since a suspend: ask every time (the kernel flags it
 *    in app_suspend_list; the dashboard asks Resume anyway / Discard).
 *
 * Needs: storage.all + apps.manage (shell), a store with "suspends" in its
 * features, the game installed from that store (sideloaded games: no cloud).
 */
#ifndef PIN_SHELL_CLOUD_H
#define PIN_SHELL_CLOUD_H
#include <stdint.h>

#define PIN_SHELL_HAS_CLOUD 1

enum pin_cloud_state {
    PIN_CLOUD_IDLE = 0,
    PIN_CLOUD_BUSY,                    /* op running; step says where */
    PIN_CLOUD_DONE,                    /* the last op finished */
    PIN_CLOUD_CONFLICT,                /* upload: the cloud has a snapshot this console hasn't seen */
    PIN_CLOUD_FAILED                   /* error says why */
};
enum pin_cloud_op { PIN_CLOUD_OP_NONE = 0, PIN_CLOUD_OP_LIST, PIN_CLOUD_OP_UPLOAD, PIN_CLOUD_OP_DOWNLOAD, PIN_CLOUD_OP_DELETE };
enum pin_cloud_step {
    PIN_CLOUD_STEP_NONE = 0,
    PIN_CLOUD_STEP_LISTING,
    PIN_CLOUD_STEP_HASHING,            /* reading the snapshot for its SHA-256 */
    PIN_CLOUD_STEP_STARTING,           /* opening (or resuming) the upload */
    PIN_CLOUD_STEP_SENDING,            /* chunks; done/total in bytes */
    PIN_CLOUD_STEP_COMMITTING,
    PIN_CLOUD_STEP_RECEIVING,          /* download; done/total in bytes */
    PIN_CLOUD_STEP_IMPORTING,          /* app_suspend_import */
    PIN_CLOUD_STEP_CLAIMING,
    PIN_CLOUD_STEP_DELETING,
    PIN_CLOUD_STEP_SAVES               /* download: the game's saves synced first; done/total in files */
};

struct pin_cloud_suspend {
    char     game_id[72];
    int      store;                    /* libpinsys store index */
    int64_t  rev;                      /* the store's revision */
    char     kind[8];                  /* "image" */
    uint64_t size;                     /* bytes */
    int64_t  created;                  /* unix seconds of the suspend */
    char     device_id[40];            /* the console that suspended it */
    char     device_name[64];
    int      game_version;
    char     title[64];                /* from the snapshot ("" if not sent) */
    int      from_here;                /* suspended on this console */
    int      same_kernel;              /* 1 resumable on this console's kernel build, 0 not, -1 unknown */
    int      claimed;                  /* continued on a console since */
    char     claimed_by[64];           /* its name */
    int      synced;                   /* this card's snapshot is this revision */
};

struct pin_cloud_info {
    int      state, op, step;          /* enum pin_cloud_state / op / step */
    char     game_id[72];
    uint64_t done, total;              /* bytes of the current step */
    int      progress;                 /* 0..1000 over the whole op */
    int64_t  rev;                      /* DONE: the revision; CONFLICT: the cloud's */
    char     conflict_device[64];      /* CONFLICT: who uploaded the cloud's one */
    int64_t  conflict_created;         /* CONFLICT: when that was suspended (unix s) */
    int      error_status;             /* HTTP status, 0 = network / local */
    char     error[96];
    int      automatic;                /* started by the auto-upload, not the dashboard */
};

/* A suspend of the same game here and in the cloud: the player picks one. */
struct pin_cloud_conflict {
    char     game_id[72];
    char     title[64];
    int64_t  here_created;             /* this console's suspend (unix s) */
    char     here_name[64];            /* this console's name */
    int64_t  cloud_rev;
    int64_t  cloud_created;            /* the cloud's (unix s) */
    char     cloud_name[64];           /* the console that uploaded it */
};
#define PIN_CLOUD_KEEP_HERE  1          /* upload this console's, replacing the cloud's */
#define PIN_CLOUD_KEEP_CLOUD 2          /* download the cloud's, replacing the card's */

/* List every store's cloud suspends (signed-in stores with "suspends").
 * 0 started, -1 busy / nothing to ask. */
int  pin_shell_cloud_refresh(void);
int  pin_shell_cloud_count(void);      /* entries of the last list; -1 never listed */
int  pin_shell_cloud_get(int i, struct pin_cloud_suspend *out);           /* 0 ok */
int  pin_shell_cloud_find(const char *game_id, struct pin_cloud_suspend *out); /* index or -1 */

/* Upload this card's snapshot of game_id (resumes an unfinished upload of
 * the same bytes, also after a reboot). It replaces the cloud's snapshot
 * only if that is the revision this console last saw; otherwise CONFLICT
 * (info: who, when). replace = 1 then overwrites the cloud's current one
 * (the store keeps it as "previous" for 7 days). 0 started, -1 refused. */
int  pin_shell_cloud_upload(const char *game_id, int replace);
/* Download the cloud's current snapshot (from the last list), check its
 * size and SHA-256, hand it to the kernel (app_suspend_import), claim it.
 * The game then resumes with app_resume_id. The game's saves are synced
 * first (step SAVES, the same rules as pinsys_sync_saves, sliced: no need
 * to call that before); if that fails the op fails and nothing is
 * downloaded. 0 started, -1 refused. */
int  pin_shell_cloud_download(const char *game_id);
/* Delete the cloud's current snapshot (its previous one stays 7 days). */
int  pin_shell_cloud_delete(const char *game_id);
void pin_shell_cloud_info(struct pin_cloud_info *out);
/* Stop the op (an upload or download resumes from where it was next time).
 * DONE / FAILED / CONFLICT -> IDLE. */
void pin_shell_cloud_cancel(void);

/* Conflicts waiting for the player (from the card: they survive a
 * restart). Returns how many (fills up to max). */
int  pin_shell_cloud_conflicts(struct pin_cloud_conflict *out, int max);
/* The player's choice for game_id: PIN_CLOUD_KEEP_HERE / KEEP_CLOUD.
 * Runs as an op (info). 0 started, -1 refused. */
int  pin_shell_cloud_resolve(const char *game_id, int keep);
/* Automatic background upload of new card snapshots (default on). */
void pin_shell_cloud_auto(int on);

/* This console's name in the cloud ("Living room"); kept on the card. */
int  pin_shell_cloud_set_name(const char *name);
const char *pin_shell_cloud_name(void);

#endif
