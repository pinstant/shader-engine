/*
 * pin_abi.h - the Pinstant kernel ABI: the ONLY interface between a game
 * (game.elf, which carries its own copy of the SDK runtime) and the console
 * kernel. Canonical copy: PinstantSDK/include/pinstant/pin_abi.h. The kernel
 * (Pi400ConsoleProject) includes a verbatim copy.
 *
 * Copyright (c) 2026 The Pinstant SDK authors
 * SPDX-License-Identifier: MIT
 * Games may use any licence (docs/publishing.md).
 *
 * ---------------------------------------------------------------------------
 * VERSIONING RULES (PLATFORM_PLAN.md section 6a) - read before editing
 * ---------------------------------------------------------------------------
 *  - PIN_ABI_MAJOR identifies an incompatible generation. The kernel keeps
 *    EVERY released major working forever (old tables stay; a new major
 *    gets a shim if needed).
 *  - Within a major the function table is APPEND-ONLY. Never reorder,
 *    remove, or change the signature/semantics of an existing entry, and
 *    never change the size or layout of an existing struct. New fields go
 *    into new structs (or the reserved tail of a struct marked so).
 *  - Each appended batch bumps PIN_ABI_MINOR. A game checks that the kernel
 *    table is big enough before calling a newer entry: PIN_ABI_HAS(api, fn).
 *  - A game declares the major it was built for twice: in the ELF note
 *    (so the loader can refuse it before running it) and at run time
 *    (pin_boot.get_abi(major, min_size)).
 *  - All structs use fixed-size types, natural alignment, explicit padding;
 *    sizes are asserted at the bottom of this file. LP64, little-endian,
 *    AAPCS64 calls.
 *
 * ABI v1 status: DRAFT (1.0-rc6: rc2 + engines/overlay (rc3) + gamepads/audio rules (rc4)
 * + system-drive root and remote tools (rc5) + Wi-Fi net_info fields and
 * sys_open_page (rc6) + suspend to disk, "app" type, LOCAL root, sys_random,
 * storage management, input_last_device and screensavers (rc7) + modal apps, microapps,
 * the theme, background ticks and toasts, virtual input devices, app lifecycle
 * requests and the app watcher (rc8; the rc8, virtual-input and rc9 proposals
 * merged: table entries 98..103, 104..107, 108..111) + the OS pointer, the HEVC
 * decoder and UDP deep queues (rc9: entries 112..115, 116..119, 120..122;
 * PIN_E_MUSIC_OWNED reserved for audio v2) + the AAC decoder in the OS (rc10:
 * entries 123..126) + audio streams: sounds, voices and streams (rc11: entries
 * 127..140, events 51..53) + the media session (rc12: entries 141..145,
 * events 54..55) + confirmed storage migration (rc13: entries 146..148)
 * + per-program audio groups (rc14: entry149)
 * + eight-player input snapshots (rc15: entry150)
 * + the Vulkan preview in the SDK (rc16: no table entry added or changed,
 * still 151 entries; names the GPU constants and display commit flags the
 * driver uses, added earlier in reserved space)
 * + the live view, store bridges, pgl effects and the shader tools in the SDK
 * (rc17: no table entry added or changed, still 151 entries; names the
 * suspend-entry flag bits and reserves events 43..45 and PIN_BG_* for a game
 * running under the dashboard; the live view is a separate side table,
 * pin_live_view.h)). It is frozen once Quake runs as a
 * package through the kernel loader; after that only appends are allowed.
 *
 * ---------------------------------------------------------------------------
 * PROGRAM MODEL
 * ---------------------------------------------------------------------------
 *  - game.elf: AArch64 ELF64, ET_DYN static PIE (linked at 0 by the SDK's
 *    ldscripts/pinstant.ld), no PT_INTERP, no DT_NEEDED. Only
 *    R_AARCH64_RELATIVE dynamic relocations. One PT_NOTE carries a
 *    "Pinstant" note (struct pin_elf_note) with the ABI major.
 *  - Loader: maps PT_LOAD segments at a 2 MB aligned base in the game
 *    region, zero-fills memsz > filesz, applies R_AARCH64_RELATIVE
 *    (*(u64*)(base+r_offset) = base + r_addend), cleans D-cache / invalidates
 *    I-cache, then calls e_entry as
 *        void _pin_start(const struct pin_boot *boot);
 *    on a kernel stack of at least 64 KB, with FP/SIMD enabled, MMU and
 *    caches on, IRQs masked as for the kernel's main loop. The SDK crt0
 *    switches to the game's own stack immediately.
 *  - One game runs at a time, at the kernel's exception level (v1: EL2, no
 *    isolation). A game must still only use this ABI: later kernels may run
 *    games at EL0/EL1 and enforce it.
 *  - The game ends by calling sys_exit() (crt0 does it when pin_main
 *    returns). The kernel then resets the GPU/display/input state it owns,
 *    frees the game region and redraws the dashboard - no reboot.
 *  - The game image + heap lie inside one 4 GB window (and in practice
 *    within 2 GB of each other: old code that stores pointer differences in
 *    32-bit ints keeps working).
 *
 * Errors: functions returning int/int64 return >= 0 on success and a
 * negative PIN_E_* code on failure, unless documented otherwise.
 */
#ifndef PINSTANT_PIN_ABI_H
#define PINSTANT_PIN_ABI_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIN_ABI_MAJOR 1
#define PIN_ABI_MINOR 0          /* number of append batches in this major */

/* ------------------------------------------------------------------ errors */
#define PIN_OK            0
#define PIN_E_INVAL      (-1)    /* bad argument */
#define PIN_E_NOSYS      (-2)    /* not implemented by this kernel (yet) */
#define PIN_E_NOMEM      (-3)    /* out of memory (heap, GPU pool, handles) */
#define PIN_E_NOENT      (-4)    /* no such file/directory/object */
#define PIN_E_EXIST      (-5)    /* already exists (PIN_O_EXCL, mkdir) */
#define PIN_E_ACCES      (-6)    /* not allowed (write to the game dir, path escapes the sandbox) */
#define PIN_E_IO         (-7)    /* I/O error (card) */
#define PIN_E_NOSPC      (-8)    /* card full / save quota exceeded */
#define PIN_E_BADF       (-9)    /* bad file/BO handle */
#define PIN_E_TIMEDOUT   (-10)   /* wait timed out */
#define PIN_E_BUSY       (-11)   /* resource busy (BO still used by the GPU) */
#define PIN_E_GPU_HUNG   (-12)   /* a GPU job faulted or hung; GPU was reset */
#define PIN_E_NOTDIR     (-13)
#define PIN_E_ISDIR      (-14)
#define PIN_E_NAMETOOLONG (-15)
#define PIN_E_GONE       (-16)   /* the card was removed: save what you can, then exit */
#define PIN_E_AGAIN      (-17)   /* try again later (queue full) */
#define PIN_E_NOTCONN    (-18)   /* network down / no address yet */
#define PIN_E_REFUSED    (-19)   /* connection refused */
#define PIN_E_RESET      (-20)   /* connection reset / aborted */
#define PIN_E_EOF        (-21)   /* peer closed and all data was read */
#define PIN_E_NOTFOUND   (-22)   /* name did not resolve */
#define PIN_E_NOTSUP     (-23)   /* rc9: not supported for this kind of program (e.g. suspend
                                    for a modal app, microapp, screensaver or shell) */
#define PIN_E_NOSUSPEND  (-24)   /* rc9: app_launch / app_resume_id: the game in RAM can't be
                                    suspended to the card (opted out, no space, snapshot failed);
                                    ask the player, then call again with PIN_LAUNCH_F_QUIT_OK */
#define PIN_E_MUSIC_OWNED (-25)  /* reserved (audio v2, console docs/audio-api.md): another program
                                    owns the music stream */

/* ------------------------------------------------------------- ELF note */
/* Put in section ".note.pinstant" (the SDK's crt0 does this). */
#define PIN_NOTE_NAME   "Pinstant"   /* namesz = 9 incl. NUL, padded to 12 */
#define PIN_NOTE_TYPE_ABI 1
struct pin_elf_note_desc {
    uint32_t abi_major;           /* PIN_ABI_MAJOR the game was built for */
    uint32_t abi_min_size;        /* sizeof(struct pin_abi) the game needs */
    uint32_t stack_size;          /* bytes of stack the game reserves itself (info) */
    uint32_t flags;               /* 0 */
    char     sdk_version[16];     /* "1.0.0", NUL-padded (info) */
};

/* -------------------------------------------------------------- boot */
#define PIN_BOOT_MAGIC 0x544F4F42u   /* "BOOT" */
struct pin_abi;
struct pin_boot {
    uint32_t magic;               /* PIN_BOOT_MAGIC */
    uint32_t size;                /* sizeof(struct pin_boot) as the kernel knows it */
    uint32_t abi_major_min;       /* oldest ABI major this kernel serves */
    uint32_t abi_major_max;       /* newest ABI major this kernel serves */
    /* Returns the kernel's function table for `major` if it serves it and
     * the table is at least `min_size` bytes, else NULL. The returned table
     * stays valid until sys_exit. Calling it again is allowed. */
    const struct pin_abi *(*get_abi)(uint32_t major, uint32_t min_size);
    int32_t  argc;                /* argv[0] = game id; rest from the launcher */
    uint32_t _pad0;
    char   **argv;                /* NULL-terminated, lives in kernel memory, read-only */
    const char *game_id;          /* manifest id, e.g. "com.idsoftware.quake" */
    uint32_t game_version;        /* manifest "version" */
    uint32_t app_type;            /* PIN_APP_* */
    uint32_t launch_reason;       /* PIN_LAUNCH_* */
    int32_t  last_exit_code;      /* shells: exit code of last_app_id (PIN_LAUNCH_APP_EXITED) */
    const char *last_app_id;      /* shells: the app that just ended, else NULL */
    uint64_t permissions;         /* PIN_PERM_* granted (from the manifest, approved) */
    /* rc3: engines (6d). Non-NULL when app_type == PIN_APP_ENGINE and the
     * engine was started to run a game; NULL otherwise (e.g. an engine
     * opened on its own: show a short "this is an engine" screen or its
     * settings). game_id/game_version above are the ENGINE's. */
    const struct pin_engine_launch *engine;
    uint64_t _reserved[5];        /* zero */
};
#define PIN_APP_GAME  0
#define PIN_APP_SHELL 1
#define PIN_APP_ENGINE 2          /* rc3: manifest "type": "engine" (6d) */
#define PIN_APP_APP    3          /* rc7: manifest "type": "app": a program that is not a
                                     game (e.g. a streaming client). Installed, launched,
                                     suspended and stored like a game; listed under Apps,
                                     not Games. May request the "net" permission (games
                                     get no permissions; shells get what they ask for). */
#define PIN_LAUNCH_NORMAL      0  /* started from the shell / at boot */
#define PIN_LAUNCH_APP_EXITED  1  /* shell relaunched after app_launch()ed app ended */
#define PIN_LAUNCH_APP_CRASHED 2  /* ... it ended by a fault/timeout (last_exit_code < 0) */
#define PIN_LAUNCH_RECOVERY    3  /* built-in shell forced (Esc at boot / repeated crashes) */
#define PIN_LAUNCH_APP_SUSPENDED 4 /* shell started while last_app_id stays suspended in RAM */
#define PIN_LAUNCH_RESUME      5  /* rc7: started to continue a state-tier suspend (PIN_SUSPEND_STATE):
                                     read your state with suspend_read, then carry on */
#define PIN_LAUNCH_SCREENSAVER 6  /* rc7: a screensaver (manifest "type": "app", "category":
                                     "Screen savers") started over the idle dashboard. argv[1] =
                                     "tz=<IANA zone> store=<store URL> [preview=1]". The kernel ends
                                     it on the first key, button or stick movement WITHOUT an event
                                     (no QUIT_REQUEST, no grace time): keep nothing you can't lose.
                                     No sound, no mini-dash, no suspend; "net" only if asked for.
                                     docs: Pi400ConsoleProject docs/screensavers.md */
#define PIN_LAUNCH_MODAL       7  /* rc8: a modal app ("type": "app", "presentation": "modal" or
                                     "micro") opened over the dashboard, which stays frozen under a
                                     dim scrim. display_commit's first plane is the WINDOW: shown at
                                     its source size (no scaling), centred, or at dst_x/dst_y when
                                     dst_w/dst_h are set; PIN_FMT_ARGB8888 = per-pixel alpha (not
                                     premultiplied), e.g. rounded corners. B/Esc: exit yourself;
                                     Home: the window goes at once, then QUIT_REQUEST with 500 ms
                                     to save. No suspend, no mini-dash. "net" only if asked for.
                                     docs: Pi400ConsoleProject docs/modal-apps.md */
#define PIN_LAUNCH_MICRO       8  /* rc8: a microapp ("presentation": "micro") opened from the
                                     mini-dash, in its own 32 MB slot; a game may be paused under it
                                     (it stays paused while you run). The window rules of
                                     PIN_LAUNCH_MODAL, over the mini-dash, no scrim, no sound.
                                     Home closes you (back to the mini-dash). argv[1] may be
                                     "open=<arg>": opened from one of your toasts (pin_toast
                                     action "self"), go straight to what <arg> names. */
#define PIN_LAUNCH_BACKGROUND  9  /* rc8: the BACKGROUND instance of a microapp whose manifest has
                                     "background": true. Loaded by the console (not the player) in
                                     its own resident 32 MB slot, separate from the UI instance (they
                                     share only the save folder). Do your setup, then call
                                     micro_background(tick): it does not return. From then on the
                                     KERNEL calls tick(budget_us) at most once every 10 frames with
                                     a hard 2 ms budget, plus spare slices when the game in front has
                                     headroom before its vblank; return nonzero to ask for more time.
                                     A timer interrupt stops a slice that runs over (it carries on in
                                     the next one); 5 base ticks in a row over budget parks the app
                                     until reboot. Only the network, time, memory, log, badges,
                                     notify_at and toasts work: no drawing, input, audio or files
                                     (other calls return PIN_E_ACCES; event_poll returns 0;
                                     sys_yield and time_sleep_us end the slice). Setup gets 2 s of
                                     CPU in total. docs: Pi400ConsoleProject docs/modal-apps.md */

/* Engines (PLATFORM_PLAN.md 6d, rc3). An engine is a native program that
 * runs games of some format ("nes", "doom-wad"...). When the player starts
 * an engine-run game, the kernel starts the default engine for the game's
 * requires.format with pin_boot.engine pointing at this (kernel memory,
 * read-only, valid until sys_exit). Folders, through the normal fs calls:
 *   PIN_ROOT_GAME        the GAME's folder /pinstant/games/<game>/   read-only
 *   PIN_ROOT_SAVE        the GAME's save folder /pinstant/saves/<game>/ read-write
 *                        (battery saves, save states, per-game settings;
 *                        synced per game exactly as for native games, 8)
 *   PIN_ROOT_ENGINE      the engine's own folder /pinstant/games/<engine>/ ro
 *   PIN_ROOT_ENGINE_SAVE engine-wide settings /pinstant/saves/<engine>/ rw
 * Without a game (engine == NULL) GAME/SAVE are the engine's own folders.
 */
struct pin_engine_launch {
    uint32_t size;                /* sizeof(struct pin_engine_launch) as the kernel knows it */
    uint32_t format_api;          /* provides[].format_api of the engine for this format */
    const char *format;           /* "nes", "doom-wad" ([a-z0-9-]{1,32}) */
    const char *game_id;          /* the game's manifest id */
    uint32_t game_version;        /* the game's manifest "version" */
    uint32_t content_count;       /* entries in content[] (>= 1) */
    const char *const *content;   /* manifest "content": paths relative to PIN_ROOT_GAME,
                                     main file first */
    const char *manifest_json;    /* the game's manifest.json, NUL-terminated */
    uint32_t manifest_len;        /* bytes, without the NUL */
    uint32_t flags;               /* 0 */
    uint64_t _reserved[4];        /* zero */
};

/* ------------------------------------------------------------ sys */
#define PIN_LOG_DEBUG 0
#define PIN_LOG_INFO  1
#define PIN_LOG_WARN  2
#define PIN_LOG_ERROR 3

struct pin_sys_info {
    uint32_t size;                /* in: sizeof(struct pin_sys_info); out: bytes filled */
    uint32_t abi_major, abi_minor;
    uint32_t cpu_count;           /* cores the game may use (v1: 1) */
    uint64_t cpu_hz;              /* nominal clock */
    uint64_t ram_bytes;           /* physical RAM */
    char     board[32];           /* "Raspberry Pi 400" */
    char     kernel_version[32];  /* "pinstant 0.4.0" */
    char     language[8];         /* UI language, BCP-47 ("en-GB"), "" unknown */
    uint32_t flags;               /* PIN_SYS_ONLINE ... */
    uint32_t _pad;
    uint64_t _reserved[4];
};
#define PIN_SYS_ONLINE     (1u << 0)   /* network up (information only) */
#define PIN_SYS_SIGNED_IN  (1u << 1)   /* a user is signed in (saves will sync) */
#define PIN_SYS_DEV        (1u << 2)   /* developer/netboot kernel */

/* ------------------------------------------------------------ memory */
#define PIN_MEM_HEAP 0            /* the game's heap: one big cached RW region */
struct pin_mem_region {
    uint64_t base;                /* CPU address */
    uint64_t size;                /* bytes */
    uint32_t flags;               /* PIN_MEM_CACHED ... */
    uint32_t _pad;
};
#define PIN_MEM_CACHED   (1u << 0)

/* -------------------------------------------------------------- GPU (V3D 4.2)
 * Shaped after Linux include/uapi/drm/v3d_drm.h so Mesa's v3dv/v3d can sit
 * on this through a thin drm-shim later. One GPU address space per game.
 * GPU addresses are 32-bit V3D virtual addresses ("offset" in DRM terms).
 */
/* get_param numbering = DRM_V3D_PARAM_* */
#define PIN_V3D_PARAM_V3D_UIFCFG          0
#define PIN_V3D_PARAM_V3D_HUB_IDENT1      1
#define PIN_V3D_PARAM_V3D_HUB_IDENT2      2
#define PIN_V3D_PARAM_V3D_HUB_IDENT3      3
#define PIN_V3D_PARAM_V3D_CORE0_IDENT0    4
#define PIN_V3D_PARAM_V3D_CORE0_IDENT1    5
#define PIN_V3D_PARAM_V3D_CORE0_IDENT2    6
#define PIN_V3D_PARAM_SUPPORTS_TFU        7
#define PIN_V3D_PARAM_SUPPORTS_CSD        8
#define PIN_V3D_PARAM_SUPPORTS_CACHE_FLUSH 9
#define PIN_V3D_PARAM_SUPPORTS_PERFMON    10
#define PIN_V3D_PARAM_SUPPORTS_MULTISYNC_EXT 11
#define PIN_V3D_PARAM_SUPPORTS_CPU_QUEUE  12
#define PIN_V3D_PARAM_MAX_PERF_COUNTERS   13
/* Pinstant-specific params start at 0x1000 */
#define PIN_V3D_PARAM_POOL_SIZE           0x1000  /* GPU memory the game may use, bytes */
#define PIN_V3D_PARAM_POOL_USED           0x1001  /* currently allocated, bytes */
#define PIN_V3D_PARAM_UP                  0x1002  /* 1 = GPU powered and usable */
#define PIN_V3D_PARAM_SUPPORTS_BIN_OVERLAP 0x1003 /* independent bin may overlap prior render */
#define PIN_V3D_PARAM_SUPPORTS_CHAINED_BCL 0x1004 /* binner list may BRANCH across owned BOs */

/* BO creation flags */
#define PIN_BO_CACHED     (1u << 0)   /* hint: CPU-cacheable mapping (then clean before GPU/HVS reads) */
#define PIN_BO_SCANOUT    (1u << 1)   /* will be shown by the display (HVS) */
#define PIN_BO_VOLATILE   (1u << 2)   /* rc7: contents need not survive a suspend to disk (restored
                                         as zero: scratch, depth, intermediate targets); older
                                         kernels ignore the bit */

struct pin_bo {
    uint32_t handle;              /* != 0 */
    uint32_t offset;              /* GPU virtual address of byte 0 */
    uint64_t size;                /* rounded up to 4 KB */
    void    *map;                 /* CPU mapping, valid until bo_free */
    uint32_t flags;               /* flags actually granted (e.g. PIN_BO_CACHED may be dropped) */
    uint32_t _pad;
};

/* drm_v3d_submit_cl, same field order/sizes. Fences: instead of syncobjs,
 * every submit returns a 64-bit fence seqno (>0) and in_sync_* are seqnos
 * to wait for first (0 = none). bo_handles is a user pointer to u32[]. */
struct pin_v3d_submit_cl {
    uint32_t bcl_start;           /* binner CL GPU address (bcl_start == bcl_end: render only) */
    uint32_t bcl_end;
    uint32_t rcl_start;           /* render CL */
    uint32_t rcl_end;
    uint32_t in_sync_bcl;         /* (DRM syncobj slot; v1: must be 0) */
    uint32_t in_sync_rcl;         /* (v1: must be 0) */
    uint32_t out_sync;            /* (v1: ignored; the fence is the return value) */
    uint32_t qma;                 /* tile allocation memory address */
    uint32_t qms;                 /* ... and size */
    uint32_t qts;                 /* tile state data array address */
    uint64_t bo_handles;          /* user pointer to u32 handles referenced (may be 0 in v1) */
    uint32_t bo_handle_count;
    uint32_t flags;               /* PIN_V3D_SUBMIT_CL_FLUSH_CACHE ... */
    uint32_t perfmon_id;          /* 0 */
    uint32_t pad;
    uint64_t extensions;          /* 0 */
};
#define PIN_V3D_SUBMIT_CL_FLUSH_CACHE (1u << 0)
#define PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT (1u << 1) /* requires BIN_OVERLAP; no prior render-to-bin dependency */ /* DRM_V3D_SUBMIT_CL_FLUSH_CACHE */
/* Legacy misnamed alias, retained for source compatibility. This bit requests
 * a cache flush; syncobj output is not implemented by the v1 ABI. */
#define PIN_V3D_SUBMIT_CL_USE_SYNCOBJ_FOR_OUT (1u << 0)
#define PIN_V3D_SUBMIT_EXTENSION              (1u << 1)  /* DRM bit, unused here */

/* drm_v3d_submit_tfu */
struct pin_v3d_submit_tfu {
    uint32_t icfg, iia, iis, ica, iua, ioa, ios;
    uint32_t coef[4];
    uint32_t bo_handles[4];
    uint32_t in_sync;
    uint32_t out_sync;
    uint32_t flags;
    uint64_t extensions;
    /* v3d 7.x fields omitted (V3D 4.2 only) */
};

/* drm_v3d_submit_csd */
struct pin_v3d_submit_csd {
    uint32_t cfg[7];
    uint32_t coef[4];
    uint32_t _pad0;
    uint64_t bo_handles;
    uint32_t bo_handle_count;
    uint32_t in_sync;
    uint32_t out_sync;
    uint32_t perfmon_id;
    uint64_t extensions;
    uint32_t flags;
    uint32_t pad;
};

/* ------------------------------------------------------------ display
 * The screen is composited by the HVS from up to `max_planes` planes, each
 * a rectangle of a buffer (in a BO) scaled to a rectangle of the screen.
 * display_commit() replaces the whole plane set atomically at the next
 * vblank. Plane 0 is the bottom layer.
 * Since 2026-12-06 the kernel shows up to 4 planes (max_planes; 1 when it
 * runs on the firmware's framebuffer), each with its own BO offset, pitch,
 * screen rectangle (dst 0,0 = fitted keeping aspect; partly off screen is
 * cropped), plane alpha and filter; ARGB8888 blends per pixel (straight,
 * not premultiplied) times the plane alpha. An NV12 plane may only be the
 * bottom one. Limits: a plane may not shrink below 2/3 of its source; the
 * scaled planes' source widths add up to at most 6144 pixels (the HVS line
 * buffer; unity planes don't count): PIN_E_NOMEM past that. The console's
 * own layers (mini-dash, toasts, pointer) stay above and aren't counted.
 * Buffers on screen may not be written until a later commit has returned
 * (PIN_COMMIT_WAIT): use two per plane. Freeing a shown BO takes it off
 * the screen first.
 */
#define PIN_FMT_XRGB8888  1       /* u32 0xXXRRGGBB little-endian (bytes B,G,R,X) */
#define PIN_FMT_ARGB8888  2       /* u32 0xAARRGGBB, per-pixel alpha */
#define PIN_FMT_RGB565    3
#define PIN_FMT_XBGR8888  4       /* bytes R,G,B,X (V3D RGBA8 store without R/B swap) */
#define PIN_FMT_ABGR8888  5
#define PIN_FMT_NV12_SAND128 6    /* rc9: the HEVC decoder's frames: 8-bit NV12 in 128-byte columns;
                                     pitch = column height in rows, chroma at + align8(src_h) * 128;
                                     colour in pin_plane.flags (PIN_PLANE_BT709 / _FULL_RANGE) */

#define PIN_FILTER_DEFAULT 0      /* kernel picks (smooth scaling) */
#define PIN_FILTER_NEAREST 1      /* integer / pixel-art scaling */
#define PIN_FILTER_SMOOTH  2      /* polyphase (Mitchell-Netravali) */

struct pin_display_info {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t width, height;       /* screen mode in pixels (e.g. 1920x1080) */
    uint32_t refresh_mhz;         /* 60000 = 60 Hz */
    uint32_t max_planes;          /* planes per commit (>= 1; 4 since 2026-12-06, 1 before) */
    uint32_t formats;             /* bit (1 << PIN_FMT_x) per supported format */
    uint32_t max_src_width, max_src_height;
    uint32_t pitch_align;         /* bytes (e.g. 16) */
    uint32_t addr_align;          /* bytes (e.g. 16) */
    uint64_t commit_flags;        /* PIN_COMMIT_* bits display_commit understands; 0 before 2026-12-09 = it always waits */
    uint64_t _reserved[3];
};

struct pin_plane {
    uint32_t bo_handle;           /* buffer (pin_bo), 0 = plane disabled */
    uint32_t bo_offset;           /* byte offset of the first pixel in the BO */
    uint32_t format;              /* PIN_FMT_* */
    uint32_t pitch;               /* bytes per source line */
    uint32_t src_w, src_h;        /* source size in pixels */
    int32_t  dst_x, dst_y;        /* screen rectangle (may be partly off-screen) */
    uint32_t dst_w, dst_h;        /* 0,0 = fit the screen keeping aspect (letterbox) */
    uint32_t alpha;               /* plane alpha 0..255 (255 = opaque) */
    uint32_t filter;              /* PIN_FILTER_* */
    uint32_t flags;               /* PIN_PLANE_* (YUV formats), else 0 */
    uint32_t _pad;                /* coded luma rows only with PIN_PLANE_SAND_CODED_ROWS; otherwise reserved */
};

#define PIN_PLANE_BT709      (1u << 0)  /* rc9, YUV planes: BT.709 matrix (else BT.601) */
#define PIN_PLANE_FULL_RANGE (1u << 1)  /* rc9, YUV planes: full range (else limited 16..235) */
#define PIN_PLANE_SAND_CODED_ROWS (1u << 2) /* SAND only: _pad = coded luma rows, aligned8; src_h remains visible crop */

#define PIN_COMMIT_WAIT  (1u << 0)  /* return after the new set is on screen (vblank) */
/* The next two only where pin_display_info.commit_flags reports them; older
 * kernels ignore flags and would wait or commit. Never tears: the set still
 * goes on screen whole at a vblank.
 * NOWAIT: request the set for the next vblank and return 0 at once, or
 * PIN_E_AGAIN (nothing changed) while an earlier NOWAIT set has not reached
 * the screen yet. Buffers of the set it replaces stay on screen, and may not
 * be written, until PIN_COMMIT_POLL returns 0. The kernel may still wait
 * (first frame, screensaver, windowed or video planes); 0 is the same answer.
 * POLL: change nothing; 0 = no requested set is still waiting for its vblank,
 * PIN_E_AGAIN = one is. planes/count are ignored. */
#define PIN_COMMIT_NOWAIT (1u << 1)
#define PIN_COMMIT_POLL   (1u << 2)

/* ------------------------------------------------------------------ theme */
/* rc8: theme_get() - the dashboard's look (Settings > Theme), so modal apps
 * and microapps match it. Colours are 0xAARRGGBB, alpha 0xFF except
 * PIN_TC_SCRIM (its alpha is the strength of the dim behind a modal). */
#define PIN_THEME_DARK   0
#define PIN_THEME_LIGHT  1
#define PIN_TC_BG        0   /* window background */
#define PIN_TC_SURFACE   1   /* cards, fields, list rows */
#define PIN_TC_RAISED    2   /* buttons, the focused row */
#define PIN_TC_LINE      3   /* dividers, outlines */
#define PIN_TC_TEXT      4
#define PIN_TC_TEXT_DIM  5
#define PIN_TC_ACCENT    6   /* primary buttons, selection */
#define PIN_TC_ACCENT_HI 7   /* focus ring, highlights */
#define PIN_TC_ACCENT_LO 8   /* pressed */
#define PIN_TC_ON_ACCENT 9   /* text on PIN_TC_ACCENT */
#define PIN_TC_SUCCESS   10
#define PIN_TC_WARNING   11
#define PIN_TC_ERROR     12
#define PIN_TC_INFO      13
#define PIN_TC_SCRIM     14
#define PIN_TC_FOCUS_GAP 15  /* between a control and its focus ring */
#define PIN_TC_COUNT     16
#define PIN_THEME_REDUCE_MOTION (1u << 0)
struct pin_theme {
    uint32_t size;                /* in: sizeof(struct pin_theme); out: bytes filled */
    uint32_t mode;                /* PIN_THEME_DARK / _LIGHT */
    uint32_t color[PIN_TC_COUNT];
    uint32_t radius;              /* corner radius, px at 1920x1080 */
    uint32_t focus_ring;          /* focus ring width, px */
    uint32_t text_scale;          /* percent (100 = design sizes) */
    uint32_t flags;               /* PIN_THEME_* */
    char     font[32];            /* family, "Plus Jakarta Sans" (SDK pinui has it baked) */
    uint32_t _reserved[2];
};                                /* 128 bytes */

/* ------------------------------------------------------------------ toasts */
/* rc8: toast() - a small card the CONSOLE draws in a corner (top right by
 * default) over whatever runs, games included, for about 4 s (6 s when
 * PIN_TOAST_HIGH); several queue. Microapps (the UI or the background tick)
 * and shells only; games get PIN_E_ACCES for now. Per app at most one per
 * 10 s is shown: more in that window are merged into one ("3 new: <the
 * latest body>", with the latest action) shown when it ends. Nothing shows
 * under Do Not Disturb, for a muted app (Settings > Notifications), over a
 * screensaver, the mini-dash or the recovery screen.
 * Home / Guide while it shows follows its action:
 *   "self"   - (microapps) the mini-dash opens with you on top, the game paused
 *              under it, argv[1] = "open=<action_arg>" (PIN_LAUNCH_MICRO);
 *   a route  - (shells only) the dashboard goes there (PIN_EV_OPEN_ROUTE,
 *              route_take); over a game the mini-dash offers "Open in
 *              dashboard", which suspends the game first. Routes:
 *              "library" [app id], "app" <app id>, "updates", "downloads"
 *              [id], "store" <app id>, "settings" [page].
 * Without an action (NULL) Home does what it always does. */
#define PIN_TOAST_HIGH     (1u << 0)   /* urgent: longer, accent edge */
#define PIN_TOAST_NO_OPEN  (1u << 1)   /* Home ignores it */
struct pin_toast {
    uint32_t size;                /* sizeof(struct pin_toast) */
    uint32_t flags;               /* PIN_TOAST_* */
    const char *title;            /* <= 47 bytes; NULL/"" = your app's title */
    const char *body;             /* <= 95 bytes, two lines at most */
    const uint32_t *icon;         /* reserved, NULL: your app's icon is used */
    uint32_t icon_w, icon_h;
    const char *action_target;    /* "self", a route (shells), or NULL */
    const char *action_arg;       /* <= 63 bytes, handed back as is */
};

/* ------------------------------------------------------------ events/input */
#define PIN_EV_NONE        0
#define PIN_EV_KEY_DOWN    1      /* code = HID usage (page 7), value = repeat count (0 = first) */
#define PIN_EV_KEY_UP      2
#define PIN_EV_PAD_BUTTON  3      /* device = pad slot + 1 (1..4), code = PIN_PAD_*, value = 1 down / 0 up */
#define PIN_EV_PAD_AXIS    4      /* device = slot + 1, code = PIN_PAD_AXIS_*, value = -32768..32767 (sticks,
                                     +Y = down) or 0..32767 (triggers); raw, no deadzone; sent on change */
#define PIN_EV_MOUSE_MOVE  5      /* (later) value = dx, value2 = dy */
#define PIN_EV_MOUSE_BUTTON 6     /* (later) */
#define PIN_EV_MOUSE_WHEEL 7      /* value = vertical clicks (+ = away from the player), value2 = horizontal.
                                     Mouse events: device = 0x80 (virtual mice) until real mice have ids */
#define PIN_EV_DEVICE_ADDED   16  /* device = id (pads: slot + 1, code = PIN_PAD_KIND_*),
                                     value = PIN_DEV_SOURCE_* (most games ignore it) */
#define PIN_DEV_SOURCE_USB       0
#define PIN_DEV_SOURCE_VIRTUAL   1  /* created by a program with "input.inject" (streaming, remote play) */
#define PIN_DEV_SOURCE_BLUETOOTH 2
#define PIN_EV_DEVICE_REMOVED 17
/* Lifecycle (PLATFORM_PLAN.md 6c). The system overlay (Home key, HID 0x4A,
 * which is reserved by the OS and never delivered to apps; pad guide
 * button later) sits on its own HVS plane above the game. */
#define PIN_EV_QUIT_REQUEST   32  /* save and sys_exit within the grace period (value = ms, e.g. 5000), else force-quit.
                                     Also the answer to your own sys_request_quit (rc9) */
#define PIN_EV_CARD_REMOVED   33  /* the SD card went away: files are gone (PIN_E_GONE); exit */
#define PIN_EV_PAUSED         34  /* overlay opened: stop game time, mute; your next present/vsync call
                                     blocks until RESUMED (or the game is suspended/quit) */
#define PIN_EV_RESUMED        35  /* overlay closed or game resumed from suspend: resync timers
                                     (value = microseconds spent paused/suspended) */
#define PIN_EV_SUSPENDING     36  /* the game is about to be frozen in RAM (suspend): flush saves now;
                                     the game may never resume (reboot, quit from the dashboard).
                                     rc7: the frozen game is also written to the card and can be
                                     resumed after a reboot (same kernel build); RESUMED's value
                                     is then the time away */
/* rc3: the app's overlay tab (overlay_set). code = item id. Delivered even
 * while PAUSED: a present/vsync blocked by the overlay returns early when
 * one is queued, so handle it (write the save state, update items) and
 * present again (it blocks again until RESUMED). */
#define PIN_EV_OVERLAY_ACTIVATE 37 /* button pressed, or slot action: value = slot, value2 = PIN_OVSLOT_* */
#define PIN_EV_OVERLAY_CHANGE   38 /* toggle/choice/slider changed: value = new value */
/* rc7: suspend to disk (Pi400ConsoleProject docs/suspend-design.md). */
#define PIN_EV_SUSPEND_SAVE   39  /* PIN_SUSPEND_STATE only, after SUSPENDING: write your state with
                                     suspend_write, then suspend_done. value = max bytes kept,
                                     value2 = deadline in ms (else the kernel image is used) */
#define PIN_EV_RESTORED       40  /* you were restored from a disk image (comes before RESUMED).
                                     value = PIN_RESTORE_* flags */
#define PIN_RESTORE_OTHER_CONSOLE   (1u << 0)   /* written on another console */
#define PIN_RESTORE_DEVICES_CHANGED (1u << 1)   /* pads/keyboard differ: re-read pad_state */
#define PIN_RESTORE_HANDLES_RESET   (1u << 2)   /* sockets reset / some fds stale (PIN_E_GONE) */
#define PIN_RESTORE_SAVES_CHANGED   (1u << 3)   /* the save folder changed since the suspend
                                                   (cloud sync); the player chose to resume anyway */
#define PIN_EV_OPEN_ROUTE     41  /* rc8, shells: the player followed a toast's link (Home / Guide on
                                     a system toast, or "Open in dashboard" in the mini-dash). Call
                                     route_take() for the route and its argument and go there */
/* Live dash (the game keeps running under the dashboard). RESERVED: defined so
 * games can be written for them; no console sends them yet. A game that does
 * nothing with them keeps working. docs/live-view.md. */
#define PIN_EV_BACKGROUNDED   43  /* the dashboard is open and has priority; you keep running but
                                     may get less CPU/GPU time. value = PIN_BG_* flags,
                                     value2 = suggested render size, w | h << 16 (0 = unchanged) */
#define PIN_EV_FOREGROUNDED   44  /* full screen, input and priority are yours again */
#define PIN_EV_VIEW_CHANGED   45  /* the suggested render size changed: value = w, value2 = h */
#define PIN_BG_NO_INPUT   (1u << 0)   /* pads and keys go to the dashboard */
#define PIN_BG_THROTTLED  (1u << 1)   /* frames may be dropped */
#define PIN_EV_BG_TICK        42  /* PROPOSED (agent D), shells: a background slice while a screensaver
                                     covers the screen (about every second; value = ms to the next).
                                     Poll the network (pin_shell_poll) and end the slice with a
                                     display commit or wait_vsync; don't draw. Input isn't read
                                     meanwhile. app_launch / app_resume* / screensaver_inhibit(1)
                                     end the screensaver first. The slice also ends at any pause
                                     point after 100 ms. */
/* 64..79 reserved: PIN_EV_SESSION_* (multiplayer sessions / invites, later) */
#define PIN_EV_SESSION_FIRST  64
#define PIN_EV_SESSION_LAST   79
#define PIN_EV_CARD_CHANGED   48  /* storage.all: card state changed (card_info) */
#define PIN_EV_NET_CHANGED    49  /* net: link/address changed (net_info) */
#define PIN_EV_JOB_DONE       50  /* storage.all: card_format/card_adopt finished, value = result */
#define PIN_EV_AUDIO_NEED     51  /* rc11: a stream's queued audio fell below low_water_ms (edge);
                                     code = voice & 0xFFFF, value2 = voice, value = free ring bytes */
#define PIN_EV_AUDIO_DRAINED  52  /* rc11: a stream / an _EVENTS sound voice ended; value 0 = played
                                     out, 1 = ran dry early */
#define PIN_EV_AUDIO_MARK     53  /* rc11: a stream marker was played (value = its id; code = voice & 0xFFFF,
                                     value2 = the voice) */
#define PIN_EV_MEDIA_COMMAND  54  /* rc12: a media command for your session (value = PIN_MEDIA_CMD_*;
                                     take it with media_command_take) */
#define PIN_EV_MEDIA_CHANGED  55  /* rc12: the active media session changed (value = its new serial);
                                     to shells and to the owner app's other instance */

/* ------------------------------------------------------------ gamepads (rc4)
 * Up to 4 pads, slots 0..3 in plug order (a freed slot is reused).
 * pin_event.device = slot + 1 (0 stays "any keyboard"). Xbox 360 / One /
 * Series, DualShock 4, DualSense, Switch Pro and HID gamepads/joysticks are
 * mapped to one layout. The Guide / PS / Home button opens the system
 * overlay and is never delivered (like keyboard Home). */
#define PIN_PAD_A          0     /* bottom face button (Cross on PlayStation) */
#define PIN_PAD_B          1     /* right  (Circle) */
#define PIN_PAD_X          2     /* left   (Square) */
#define PIN_PAD_Y          3     /* top    (Triangle) */
#define PIN_PAD_LB         4
#define PIN_PAD_RB         5
#define PIN_PAD_BACK       6     /* View / Share / Select / Minus */
#define PIN_PAD_START      7     /* Menu / Options / Start / Plus */
#define PIN_PAD_LS         8     /* left stick click */
#define PIN_PAD_RS         9
#define PIN_PAD_UP         10
#define PIN_PAD_DOWN       11
#define PIN_PAD_LEFT       12
#define PIN_PAD_RIGHT      13
#define PIN_PAD_LT         14    /* digital: trigger past 50% (also an axis) */
#define PIN_PAD_RT         15
#define PIN_PAD_MISC       16    /* Share (Xbox Series), touchpad click (DS4/DS5), Capture (Switch) */
#define PIN_PAD_GUIDE      17    /* never delivered to apps: opens the system overlay */
#define PIN_PAD_AXIS_LX    0
#define PIN_PAD_AXIS_LY    1
#define PIN_PAD_AXIS_RX    2
#define PIN_PAD_AXIS_RY    3
#define PIN_PAD_AXIS_LT    4
#define PIN_PAD_AXIS_RT    5
#define PIN_PAD_AXES       6
#define PIN_PAD_KIND_NONE     0
#define PIN_PAD_KIND_GENERIC  1  /* HID gamepad/joystick, mapped from its report descriptor */
#define PIN_PAD_KIND_XBOX360  2
#define PIN_PAD_KIND_XBOXONE  3  /* One / Series (GIP) */
#define PIN_PAD_KIND_PS4      4
#define PIN_PAD_KIND_PS5      5
#define PIN_PAD_KIND_SWITCH   6  /* Switch Pro / 8BitDo in Switch mode */
/* rc7: input_last_device(): what the player used last, for button hints */
#define PIN_INPUT_KEYBOARD 0
#define PIN_INPUT_PAD      1
#define PIN_PAD_SLOTS      8  /* legacy game slot0..7 = assigned Player1..8 */
#define PIN_INPUT_PLAYERS  8
struct pin_pad_state {
    uint32_t buttons;            /* bit (1u << PIN_PAD_*) held; GUIDE never set */
    int16_t  axis[PIN_PAD_AXES]; /* as the AXIS events */
    uint16_t kind;               /* PIN_PAD_KIND_*, 0 = no pad in this slot */
    uint16_t vid, pid;           /* USB ids */
    uint16_t source;             /* PIN_DEV_SOURCE_* (0 for an empty slot) */
    uint16_t _pad[4];            /* rc15: [0] player1..8, [1] device ID (0 unknown); rest zero */
};
/* rc15: devices assigned to a player, independent of physical pad slots.
 * Only the active foreground program may read these snapshots. Keyboard
 * state excludes OS-reserved keys. Mouse counters are cumulative; subtract
 * consecutive snapshots for deltas. Initialize size before each call. */
#define PIN_PLAYER_F_PAD      1u
#define PIN_PLAYER_F_KEYBOARD 2u
#define PIN_PLAYER_F_MOUSE    4u
struct pin_player_state {
    uint32_t size, flags, buttons, devices;
    int16_t axis[PIN_PAD_AXES];
    uint16_t pad_kind, pad_source;
    uint8_t keys[32];             /* HID usage bitmap */
    int64_t mouse_x, mouse_y, mouse_wheel;
    uint32_t mouse_buttons, reserved;
    uint64_t reserved2[2];
};
/* Shells map pads like the kernel's own UI: d-pad / left stick = arrows,
 * A = Enter, B = Esc, Start = Enter, Back = Tab. */

/* modifier bits in pin_event.mods (left/right merged) */
#define PIN_MOD_CTRL   (1u << 0)
#define PIN_MOD_SHIFT  (1u << 1)
#define PIN_MOD_ALT    (1u << 2)
#define PIN_MOD_GUI    (1u << 3)

/* ------------------------------------------------------------ overlay tab
 * rc3 (6c/6d). A running app may add ONE tab to the system overlay (Home).
 * It is declarative: the app hands the kernel a list of items; the kernel
 * copies them (strings included), draws them in the system style and sends
 * PIN_EV_OVERLAY_* events. Apps never draw into the overlay. Engines use it
 * for save states, display options etc.; native games may use it too.
 * The tab goes away when the app exits. */
#define PIN_OVI_BUTTON  1         /* label; text = optional hint line. -> ACTIVATE */
#define PIN_OVI_TOGGLE  2         /* value 0/1. -> CHANGE */
#define PIN_OVI_CHOICE  3         /* text = options separated by '\n'; value = index. -> CHANGE */
#define PIN_OVI_SLIDER  4         /* value in [min, max] by step. -> CHANGE */
#define PIN_OVI_INFO    5         /* label + text (read-only line) */
#define PIN_OVI_SLOTS   6         /* save-state slots: max = slot count (<= 16); text = one line
                                     per slot ('\n'-separated, "" = empty slot); images via
                                     overlay_slot_image. -> ACTIVATE (value = slot, value2 = PIN_OVSLOT_*) */
#define PIN_OVI_HEADER  7         /* section heading (label) */

#define PIN_OVF_DISABLED (1u << 0)  /* shown greyed out */
#define PIN_OVF_HIDDEN   (1u << 1)  /* not shown */
#define PIN_OVF_RESUMES  (1u << 2)  /* activating it also closes the overlay (e.g. "Load state") */
#define PIN_OVF_CONFIRM  (1u << 3)  /* the kernel asks "Are you sure?" before sending the event */

#define PIN_OVSLOT_SAVE   1
#define PIN_OVSLOT_LOAD   2
#define PIN_OVSLOT_DELETE 3

#define PIN_OVERLAY_MAX_ITEMS 32
struct pin_overlay_item {
    uint32_t id;                  /* app-chosen, 1..65535, unique in the tab (event code) */
    uint16_t kind;                /* PIN_OVI_* */
    uint16_t flags;               /* PIN_OVF_* */
    int32_t  value;               /* toggle / choice / slider value; slots: highlighted slot */
    int32_t  min, max, step;      /* slider range; slots: max = slot count */
    const char *label;            /* UTF-8, <= 63 bytes shown */
    const char *text;             /* see PIN_OVI_*; NULL = "" */
    uint64_t _reserved[2];        /* zero */
};

struct pin_event {
    uint16_t type;                /* PIN_EV_* */
    uint16_t device;              /* input device id (0 = any keyboard) */
    uint16_t code;                /* HID usage / button / axis */
    uint16_t mods;                /* PIN_MOD_* at the time of the event */
    int32_t  value;
    int32_t  value2;
    uint64_t time_us;             /* time_us() when it happened */
};

/* ------------------------------------------------------------ files
 * Two roots per game. Paths are relative, '/' separated, UTF-8, no "." or
 * ".." components, no leading '/', <= 255 bytes; anything else gives
 * PIN_E_ACCES. "" names the root folder itself (for PIN_O_DIRECTORY).
 * Names are case-insensitive (FAT) but case-preserving.
 *   PIN_ROOT_GAME: the installed game folder (/pinstant/games/<id>/), read-only.
 *   PIN_ROOT_SAVE: the save folder (/pinstant/saves/<id>/), read-write,
 *                  synced to the cloud (PLATFORM_PLAN.md section 8).
 * Write files atomically: write "<name>.pin-tmp", fs_sync, fs_rename over the
 * old file (the SDK's save helpers and libc's fopen("w") do this).
 */
#define PIN_ROOT_GAME 0
#define PIN_ROOT_SAVE 1
/* Privileged roots (shells; PIN_E_ACCES without the permission): */
#define PIN_ROOT_CARD  2          /* storage.all: the whole card volume, read-write */
#define PIN_ROOT_APPS  3          /* apps.manage: /pinstant/games/ (all installed apps), read-only */
#define PIN_ROOT_SAVES 4          /* saves.all: /pinstant/saves/ (every app's saves), read-write */
/* Engines (rc3, PIN_E_ACCES for other apps; see struct pin_engine_launch): */
#define PIN_ROOT_ENGINE      5    /* the engine's install folder, read-only */
#define PIN_ROOT_ENGINE_SAVE 6    /* the engine's own save folder (engine-wide settings), read-write */
/* rc5: the system drive's /system/ folder (USB key PINSTANTSYS, PLATFORM_PLAN
 * 3a: shell.json, shells/, config/, stores.json, ...). PIN_E_GONE when the
 * console has no system drive. "system": read-write. Only "net" or
 * "saves.all" (store clients): just the files "stores.json" and
 * "stores.json.pin-tmp" (per-store sign-ins); anything else PIN_E_ACCES. */
#define PIN_ROOT_SYSTEM      7
/* rc7: the program's own LOCAL folder, read-write, any program: on the
 * console's system drive (1:/system/local/<id>/), never synced to the cloud
 * and never on the removable card. For secrets that must stay on this
 * console (pairing keys, device identities). Created on first use.
 * PIN_E_GONE when the console has no system drive. */
#define PIN_ROOT_LOCAL       8

#define PIN_O_READ      (1u << 0)
#define PIN_O_WRITE     (1u << 1)
#define PIN_O_CREATE    (1u << 2)
#define PIN_O_TRUNC     (1u << 3)
#define PIN_O_EXCL      (1u << 4)
#define PIN_O_APPEND    (1u << 5)
#define PIN_O_DIRECTORY (1u << 6)  /* open a directory for fs_readdir */

#define PIN_SEEK_SET 0
#define PIN_SEEK_CUR 1
#define PIN_SEEK_END 2

#define PIN_FT_FILE 1
#define PIN_FT_DIR  2

struct pin_stat {
    uint64_t size;                /* bytes */
    int64_t  mtime_us;            /* modification time, UTC microseconds since 1970 (0 = unknown) */
    uint32_t type;                /* PIN_FT_* */
    uint32_t _pad;
};

struct pin_dirent {
    char     name[256];           /* NUL-terminated, no path */
    uint64_t size;
    int64_t  mtime_us;
    uint32_t type;                /* PIN_FT_* */
    uint32_t _pad;
};

struct pin_fs_info {
    uint64_t total_bytes;         /* the root's volume (or quota) */
    uint64_t free_bytes;          /* what this game may still write */
    uint32_t flags;               /* PIN_FS_READONLY */
    uint32_t _pad;
};
#define PIN_FS_READONLY (1u << 0)

/* ------------------------------------------------------------ time */
#define PIN_TIME_UNKNOWN   0      /* never synced: value is a guess (since boot) */
#define PIN_TIME_ESTIMATED 1      /* last server time + time since then */
#define PIN_TIME_SYNCED    2      /* from the server (Date header) this session */

/* ------------------------------------------------------------ audio
 * One push stream per app. Output: the active HDMI port, 48 kHz 16-bit
 * stereo; the kernel resamples (linear) from any rate 4000..192000 and mixes
 * system sounds in. audio_open: format PIN_AUDIO_S16, channels 1 or 2,
 * rate kept as given; buffer_frames clamped to 256..16384 and written back;
 * a second open reconfigures (queue dropped); PIN_E_NOSYS when the console
 * has no audio output (DVI sink...): games must cope. audio_write never
 * blocks (returns frames taken, 0 = full). Keep audio_queued() at about
 * 1..3 video frames' worth. Underrun = silence. While the overlay is open
 * (PAUSED..RESUMED) the kernel mutes with a short ramp and keeps the queue.
 * Volume is a system setting (no per-app volume). audio_close (or exit)
 * stops and drops the queue. Engines: mix in the program, push one stream. */
#define PIN_AUDIO_S16 1           /* interleaved signed 16-bit */
struct pin_audio_config {
    uint32_t rate;                /* Hz, e.g. 48000 (kernel may adjust: read back) */
    uint32_t channels;            /* 1 or 2 */
    uint32_t format;              /* PIN_AUDIO_S16 */
    uint32_t buffer_frames;       /* requested queue length (latency) */
};

/* ------------------------------------------------------------ audio streams (rc11)
 * Sounds, voices and streams (console docs/audio-streams.md; MonoGame's
 * SoundEffect / SoundEffectInstance / DynamicSoundEffectInstance). Every
 * voice is mixed by the OS at 48 kHz (resampled per voice). The old
 * audio_open/write/queued/close above stay: one stream underneath.
 * Audio memory is yours: rings and sounds live in your program's memory
 * (they count against it and are part of a suspend image); the kernel
 * reads them while they play. A pointer outside the program gives
 * PIN_E_INVAL. Calls never block. A stale handle gives PIN_E_INVAL. */
#define PIN_AUDIO_F32 2           /* interleaved float32, -1..1 */
#define PIN_AUDIO_U8  3           /* unsigned 8-bit (128 = silence) */
/* rc11 (stage 5): encoded streams, decoded by the OS (pin_stream_cfg.fmt.format; rate and
   channels 0 = from the stream; ring_bytes, audio_stream_queued and NEED count compressed bytes) */
#define PIN_AUDIO_ENC_MP3    16   /* MP3 (gapless with a LAME / Xing tag) */
#define PIN_AUDIO_ENC_FLAC   17
#define PIN_AUDIO_ENC_AAC    18   /* AAC in ADTS frames */
#define PIN_AUDIO_ENC_VORBIS 19   /* Ogg Vorbis */
#define PIN_AUDIO_ENC_OPUS   20   /* Ogg Opus; PIN_E_NOTSUP on kernels without the decoder */
/* audio_stream_mark kinds: PIN_EV_AUDIO_MARK (value = id) when the audio there is played */
#define PIN_MARK_TRACK 1          /* a track boundary: an encoded stream's decoder starts afresh there (gapless) */
#define PIN_MARK_EVENT 2          /* only the event */
typedef int32_t pin_sound_t;      /* >= 0 */
typedef int32_t pin_voice_t;      /* >= 0; carries a generation */
struct pin_audio_fmt {
    uint32_t rate;                /* 4000..192000 Hz */
    uint16_t channels;            /* 1 or 2 */
    uint16_t format;              /* PIN_AUDIO_S16 / _F32 / _U8 */
    uint32_t _pad[2];
};
#define PIN_VOICE_PAUSED      (1u << 0)   /* create without starting */
#define PIN_VOICE_LOOP        (1u << 1)
#define PIN_VOICE_HQ          (1u << 2)   /* cubic resampling */
#define PIN_VOICE_EVENTS      (1u << 3)   /* a sound voice sends PIN_EV_AUDIO_DRAINED when it ends */
/* Group IDs passed to audio_group_set (voice flags use IDs shifted by8). */
#define PIN_AUDIO_GROUP_SFX 0u
#define PIN_AUDIO_GROUP_MUSIC 1u
#define PIN_AUDIO_GROUP_VOICE 2u
#define PIN_AUDIO_GROUP_UI 3u
#define PIN_AUDIO_GROUP_VOLUME 1u
#define PIN_AUDIO_GROUP_PAUSE 2u
#define PIN_AUDIO_GROUP_DUCK 3u
#define PIN_AUDIO_EFFECT_NONE 0u
#define PIN_AUDIO_EFFECT_ECHO 1u
#define PIN_VOICE_GROUP_SHIFT 8           /* bits 8..9: the volume group */
#define PIN_VOICE_GROUP_MASK  (3u << 8)
#define PIN_VOICE_GROUP_SFX   (0u << 8)
#define PIN_VOICE_GROUP_MUSIC (1u << 8)
#define PIN_VOICE_GROUP_VOICE (2u << 8)
#define PIN_VOICE_GROUP_UI    (3u << 8)
#define PIN_STREAM_RESUME     0x100000u   /* on run-out wait silent and re-prime (start_ms) */
#define PIN_STREAM_FOLLOW     0x200000u   /* speed follows the fill level (up to 0.3 %) */
struct pin_voice_cfg {            /* all-zero = defaults */
    uint32_t size;                /* sizeof(struct pin_voice_cfg) */
    uint32_t flags;               /* PIN_VOICE_* */
    int32_t  volume;              /* 0..65536 = 0..1.0; 0 means 1.0 */
    int32_t  pan;                 /* -32768..32767 */
    uint32_t pitch;               /* 16.16 rate factor, 0 = 1.0 (0.25..4.0) */
    uint32_t loop_start, loop_end;/* frames; loop_end 0 = the whole sound */
    uint32_t fade_in_ms;
    uint32_t effect;              /* 0 = none (PIN_FX_* later) */
    uint32_t _pad[3];
};
struct pin_stream_cfg {
    uint32_t size;                /* sizeof(struct pin_stream_cfg) */
    struct pin_audio_fmt fmt;
    uint32_t ring_bytes;          /* the ring's length (whole frames); 4 KB .. 8 MB */
    uint32_t low_water_ms;        /* PIN_EV_AUDIO_NEED below this (0 = no events) */
    uint32_t start_ms;            /* play once this much is queued; the re-prime level for RESUME */
    uint32_t flags;               /* PIN_STREAM_* and PIN_VOICE_* */
    uint32_t _pad0;
    uint64_t ring;                /* your memory: ring_bytes long, 16-byte aligned, kept until
                                     audio_voice_destroy or exit (pin_stream_create mallocs it) */
    struct pin_voice_cfg voice;
};
#define PIN_VSTATE_STOPPED  0
#define PIN_VSTATE_STARTING 1      /* priming */
#define PIN_VSTATE_PLAYING  2
#define PIN_VSTATE_PAUSED   3
#define PIN_VSTATE_DRAINED  4
struct pin_voice_state {
    uint32_t state;               /* PIN_VSTATE_* */
    uint32_t queued_bytes;
    uint64_t frames_played;
    uint32_t underruns;
    uint32_t low_water_ms;
    uint32_t marks_played;        /* rc12 (was _pad): PIN_EV_AUDIO_MARK count so far (background ticks
                                     have no events) */
    uint32_t last_mark;           /* rc12 (was _pad): the id of the last mark played */
};
/* audio_voice_ctl ops (ramps are 5 ms at least) */
#define PIN_VOICE_OP_PLAY         1
#define PIN_VOICE_OP_PAUSE        2
#define PIN_VOICE_OP_RESUME       3
#define PIN_VOICE_OP_STOP         4  /* fade; a sound voice is freed, a stream keeps its ring */
#define PIN_VOICE_OP_VOLUME       5
#define PIN_VOICE_OP_PAN          6
#define PIN_VOICE_OP_PITCH        7
#define PIN_VOICE_OP_LOOP         8
#define PIN_VOICE_OP_EFFECT_PARAM 9

/* ------------------------------------------------------------ media session (rc12)
 * The OS "Now Playing" (console docs/media-session.md). An app that plays
 * media registers a session with media_session_update; the mini-dash shows
 * a card with its controls and sends commands back. The owner gets
 * PIN_EV_MEDIA_COMMAND (event loop) and pops each with media_command_take
 * (this also works in a background tick). Only shells and the session's own
 * app may send commands (others: PIN_E_ACCES). */
#define PIN_MEDIA_STOPPED   0     /* media_session_update with STOPPED ends the session */
#define PIN_MEDIA_PLAYING   1
#define PIN_MEDIA_PAUSED    2
#define PIN_MEDIA_BUFFERING 3
#define PIN_MEDIA_CAN_PAUSE  (1u << 0)   /* caps */
#define PIN_MEDIA_CAN_NEXT   (1u << 1)
#define PIN_MEDIA_CAN_PREV   (1u << 2)
#define PIN_MEDIA_CAN_SEEK   (1u << 3)
#define PIN_MEDIA_CAN_VOLUME (1u << 4)
#define PIN_MEDIA_F_ART_CLEAR (1u << 0)  /* pin_media_info.flags: drop the art */
#define PIN_MEDIA_ACTIVE   0      /* media_session_get: the session the mini-dash shows */
#define PIN_MEDIA_OWN_APP  1      /* media_session_get: your own app's session */
#define PIN_MEDIA_CMD_PLAY    1
#define PIN_MEDIA_CMD_PAUSE   2
#define PIN_MEDIA_CMD_TOGGLE  3
#define PIN_MEDIA_CMD_NEXT    4
#define PIN_MEDIA_CMD_PREV    5
#define PIN_MEDIA_CMD_SEEK    6   /* arg = position in ms */
#define PIN_MEDIA_CMD_STOP    7
#define PIN_MEDIA_CMD_VOLUME  8   /* arg = 0..65536 */
#define PIN_MEDIA_CMD_CUSTOM 16   /* data: up to PIN_MEDIA_CUSTOM_MAX bytes, to your own app */
#define PIN_MEDIA_CUSTOM_MAX 1024
#define PIN_MEDIA_SRC_OS   0      /* pin_media_cmd.source */
#define PIN_MEDIA_SRC_APP  1
#define PIN_MEDIA_SRC_KEY  2      /* a media key */
struct pin_media_info {           /* media_session_update */
    uint32_t size;                /* sizeof */
    uint32_t state;               /* PIN_MEDIA_* */
    uint32_t caps;                /* PIN_MEDIA_CAN_* */
    uint32_t flags;               /* PIN_MEDIA_F_* */
    char     title[128];          /* UTF-8, NUL-terminated */
    char     artist[64];
    char     album[64];
    uint64_t duration_ms;         /* 0 = unknown / live */
    uint64_t position_ms;         /* as of this call; the OS advances it while PLAYING */
    int32_t  volume;              /* 0..65536, -1 unknown */
    uint32_t queue_pos;           /* 1-based; 0 = no queue */
    uint32_t queue_len;
    uint32_t art_w, art_h;        /* ARGB art, at most 128x128 */
    uint32_t _pad;
    const uint32_t *art;          /* copied; NULL keeps the last one */
};
struct pin_media_status {         /* media_session_get */
    uint32_t size;                /* in: sizeof */
    uint32_t state;               /* PIN_MEDIA_* (STOPPED: no session) */
    uint32_t caps;
    uint32_t serial;              /* changes on every change */
    char     app_id[72];
    char     title[128];
    char     artist[64];
    char     album[64];
    uint64_t duration_ms;
    uint64_t position_ms;         /* extrapolated to now */
    int32_t  volume;
    uint32_t queue_pos, queue_len;
    uint32_t art_serial;          /* changes when the art changes */
    uint32_t *art_out;            /* in: your buffer for the art, or NULL */
    uint32_t art_cap;             /* in: art_out's size in pixels */
    uint32_t art_w, art_h;        /* out: 0x0 = no art */
    uint32_t _pad;
};
struct pin_media_cmd {            /* media_command_take */
    uint32_t cmd;                 /* PIN_MEDIA_CMD_* */
    uint32_t len;                 /* CUSTOM data bytes */
    uint32_t source;              /* PIN_MEDIA_SRC_* */
    uint32_t _pad;
    int64_t  arg;
};


/* ============================================================ shell / privileged
 * Used by "shell" apps (dashboards: manifest "type":"shell") and anything
 * else granted the matching manifest permission. A call without the
 * permission returns PIN_E_ACCES. v1 NOTE: permissions are checked here,
 * at the ABI, but not enforced by hardware (everything runs at EL2); real
 * isolation (EL0 + own page tables) is a later kernel milestone.
 * Policy (marketplace, installs/updates, sign-in, save sync) is NOT in the
 * kernel: it lives in the SDK library libpinsys on top of these calls.
 */
#define PIN_PERM_STORAGE_ALL (1ull << 0)   /* "storage.all": PIN_ROOT_CARD, card_*, card events */
#define PIN_PERM_APPS_MANAGE (1ull << 1)   /* "apps.manage": PIN_ROOT_APPS, app_launch, app_scan */
#define PIN_PERM_NET         (1ull << 2)   /* "net": net_* */
#define PIN_PERM_SAVES_ALL   (1ull << 3)   /* "saves.all": PIN_ROOT_SAVES */
#define PIN_PERM_SYSTEM      (1ull << 4)   /* "system": settings, reboot, time_set_utc, PIN_ROOT_SYSTEM, remote_* */
#define PIN_PERM_INPUT_INJECT (1ull << 5)  /* "input.inject": vinput_* (virtual keyboards, mice, pads).
                                              Store admin approval only; never for games */

/* --- card (storage.all) --- */
#define PIN_CARD_NONE       0     /* no card */
#define PIN_CARD_BUSY       1     /* detecting / mounting / formatting: wait */
#define PIN_CARD_UNREADABLE 2     /* no FAT32/exFAT volume: offer format */
#define PIN_CARD_FOREIGN    3     /* FAT/exFAT without /pinstant: offer adopt or format */
#define PIN_CARD_READY      4     /* pinstant card mounted */
#define PIN_CARD_NEWER      5     /* volume.json format newer than this kernel: read-only */
#define PIN_CARD_ERROR      6

#define PIN_CARDFS_NONE  0
#define PIN_CARDFS_FAT32 3
#define PIN_CARDFS_EXFAT 4

struct pin_card_info {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t state;               /* PIN_CARD_* */
    uint32_t fs;                  /* PIN_CARDFS_* */
    uint32_t read_only;
    uint64_t size_bytes;          /* card capacity */
    uint64_t free_bytes;          /* free space on the volume */
    uint32_t generation;          /* changes whenever anything here changes */
    int32_t  progress;            /* running job 0..1000, -1 none */
    int32_t  format;              /* volume.json "format", 0 none */
    uint32_t _pad;
    char     label[24];
    char     volume_id[40];
    char     error[64];
    char     busy_text[48];
    uint64_t _reserved[4];
};

/* --- apps (apps.manage) --- */
struct pin_app_entry {
    char     id[65];              /* folder name under /pinstant/games/ */
    uint8_t  type;                /* PIN_APP_* */
    uint8_t  playable;            /* sdk_api served + entry present + manifest valid */
    uint8_t  _pad[5];
    uint32_t version;             /* manifest "version" */
    uint32_t sdk_api;
    uint64_t permissions;         /* PIN_PERM_* requested by the manifest */
    uint64_t _reserved[2];
};
#define PIN_LAUNCH_F_NONE 0
#define PIN_LAUNCH_F_QUIT_OK 1u   /* rc9: the player agreed to quit the game that can't be suspended
                                     (QUIT_REQUEST + the save window, as Quit), then launch */

/* rc7: storage management (apps.manage): Settings > Storage. Devices are
 * the game card and the system drive (key); an index stays valid until
 * card_info().generation changes. */
#define PIN_DEV_CARD   0
#define PIN_DEV_SYSTEM 1
#define PIN_DEV_F_HOLDS_SYSTEM 1u
struct pin_storage_device {       /* storage_device() */
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t kind;                /* PIN_DEV_* */
    uint32_t present;
    uint32_t read_only;
    uint32_t can_install;         /* apps may be installed or moved here */
    uint32_t flags;               /* PIN_DEV_F_*; zero on older kernels */
    uint64_t size_bytes;
    uint64_t free_bytes;
    char     label[24];
    uint64_t _reserved[4];
};
struct pin_app_usage {            /* app_usage() */
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t device;              /* storage_device index the app is installed on */
    uint64_t app_bytes;           /* package files */
    uint64_t save_bytes;          /* its save folder */
    uint64_t suspend_bytes;       /* its suspend on the card (rc7 suspend), 0 if none */
    uint64_t _reserved[3];
};
/* Long jobs (uninstall, move): one at a time. job_status() follows it;
 * PIN_EV_JOB_DONE (value = result) when it ends, and app_scan shows the
 * change. */
#define PIN_JOB_IDLE    0
#define PIN_JOB_RUNNING 1
#define PIN_JOB_DONE    2
#define PIN_JOB_FAILED  3
struct pin_job_status {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t state;               /* PIN_JOB_* (DONE/FAILED: the last job, until the next starts) */
    int32_t  progress;            /* 0..1000 while running, -1 unknown */
    int32_t  result;              /* DONE/FAILED: 0 or PIN_E_* */
    char     text[48];            /* what it is doing ("Moving Quake") */
    char     error[64];           /* FAILED: why, for the player */
    uint64_t _reserved[2];
};
#define PIN_UNINSTALL_KEEP_SAVES (1u << 0)

/* --- net (net) ---
 * Non-blocking, poll-style (shape from the console's nsock.h): nothing ever
 * blocks; call these every frame. The kernel moves packets in sys_yield()
 * (pin_input_update calls it) and between your calls. Received data waits
 * in the socket until read (TCP window re-opens as you read). IPv4 only in
 * v1; addresses are u32 in network byte order ("ip_be"). Client TCP only. */
#define PIN_NET_S_CONNECTING  1
#define PIN_NET_S_OPEN        2
#define PIN_NET_S_PEER_CLOSED 3   /* FIN received: buffered data still readable */
struct pin_net_info {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t flags;               /* PIN_NET_LINK | PIN_NET_CONFIGURED */
    uint8_t  ipv4[4], netmask[4], gateway[4], dns[4];
    uint8_t  mac[6];
    uint16_t _pad;
    uint64_t _reserved[4];
    /* rc6 (bytes 64..111): filled only when the caller's size covers them.
     * A program built against the 64-byte struct still gets 64 bytes. */
    uint32_t iface;               /* PIN_NET_IFACE_*: the default interface */
    uint32_t wifi_state;          /* PIN_WIFI_* */
    char     ssid[33];            /* NUL-terminated; "" when not on Wi-Fi */
    int8_t   rssi_dbm;            /* Wi-Fi signal, 0 = unknown */
    uint8_t  wifi_channel;        /* 0 = unknown */
    uint8_t  _pad2[5];
};
#define PIN_NET_LINK       (1u << 0)  /* link up (default interface) */
#define PIN_NET_CONFIGURED (1u << 1)  /* has an address (DHCP done) */
#define PIN_NET_INFO_SIZE_RC5 64      /* the struct before rc6 */
#define PIN_NET_IFACE_ETH  0
#define PIN_NET_IFACE_WIFI 1
#define PIN_WIFI_NONE      0          /* no Wi-Fi driver / chip */
#define PIN_WIFI_OFF       1
#define PIN_WIFI_IDLE      2          /* on, not joined */
#define PIN_WIFI_SCANNING  3
#define PIN_WIFI_JOINING   4
#define PIN_WIFI_CONNECTED 5
#define PIN_WIFI_FAILED    6          /* last join failed (wrong key, no AP) */

/* --- system (system) --- */
/* Suspend to disk (rc7). Every game is suspendable to the card by default
 * (the kernel image tier: memory + GPU buffers, same kernel build only).
 * The manifest key "suspend": "image" | "state" | "none" or suspend_mode()
 * changes it: STATE = the game writes its own (small, portable) state on
 * PIN_EV_SUSPEND_SAVE and reads it back after PIN_LAUNCH_RESUME; NONE = RAM
 * suspend only, never written to the card. */
#define PIN_SUSPEND_IMAGE 0
#define PIN_SUSPEND_STATE 1
#define PIN_SUSPEND_NONE  2

struct pin_suspend_info {        /* suspend_info(), after PIN_LAUNCH_RESUME */
    uint32_t size;               /* sizeof(struct pin_suspend_info) */
    uint32_t flags;              /* PIN_RESTORE_* */
    uint64_t blob_bytes;         /* what suspend_read will return in total */
    uint32_t writer_version;     /* game_version that wrote it */
    uint32_t writer_abi_minor;
    int64_t  created_unix_us;    /* 0 = unknown */
    uint64_t _reserved[2];
};

struct pin_suspend_entry {       /* app_suspend_list() (shell, apps.manage) */
    char     id[72];             /* game id (for engine-run games: the game, not the engine) */
    uint32_t kind;               /* PIN_SUSPEND_IMAGE / PIN_SUSPEND_STATE */
    uint32_t valid;              /* 1 = resumable on this console now */
    uint32_t reason;             /* valid == 0: PIN_SUSPEND_BAD_* */
    uint32_t in_ram;             /* 1 = also frozen in RAM right now */
    uint64_t bytes;              /* on the card */
    int64_t  created_unix_us;
    uint64_t _reserved[3];
};
#define PIN_SUSPEND_BAD_KERNEL   1   /* written by another kernel build (image tier) */
#define PIN_SUSPEND_BAD_GAME     2   /* the game or its engine changed since */
#define PIN_SUSPEND_BAD_DAMAGED  3
#define PIN_SUSPEND_F_SAVES_CHANGED (1u << 0)   /* pin_suspend_entry._reserved[0]: the save folder changed since */
#define PIN_SUSPEND_F_STILL         (1u << 1)   /* ... and: its last frame can be read (pin_live_view.h still_read) */

/* App lifecycle requests (rc9; games and apps). The program asks for what
 * the player could choose in the mini-dash, and gets the same events, so one
 * save path serves both:
 *   sys_request_quit    -> PIN_EV_QUIT_REQUEST (value = grace ms): save, then
 *                          sys_exit / return from pin_main. The dashboard is
 *                          back as soon as you exit; after the grace period
 *                          you are force-quit, as from the mini-dash. A modal
 *                          app or microapp closes at once (as with Home).
 *   sys_request_suspend -> PIN_EV_SUSPENDING at your next pause point; finish
 *                          the frame, then you are frozen, written to the card
 *                          and the dashboard comes back. PIN_EV_RESUMED (value =
 *                          time away) when the player resumes you - maybe after
 *                          a reboot. For "Save & return to dashboard" items.
 * Both return 0 when accepted, or an error; the console may refuse:
 *   PIN_E_NOTSUP  this kind of program can't: quit - shells and background
 *                 microapps (just sys_exit); suspend - anything but a game or
 *                 full-screen app (modal apps, microapps, screensavers, shells)
 *   PIN_E_ACCES   suspend: you opted out ("suspend": "none" in the manifest,
 *                 or suspend_mode(PIN_SUSPEND_NONE))
 *   PIN_E_NOSPC   suspend: no game card, or no room for the snapshot within the
 *                 console's suspend space (a cloud quota never refuses: the
 *                 upload is skipped)
 *   PIN_E_BUSY    a quit / suspend is already under way, or the mini-dash is
 *                 open (the player's own choice wins)
 *   PIN_E_AGAIN   suspend: no key or button press in the last 30 s - it must
 *                 follow the player's action (a program can't push the player
 *                 out on its own, e.g. right after every resume)
 *   PIN_E_NOSYS   older kernel (check PIN_ABI_HAS first; libpin does)
 * A second sys_request_quit while one is under way returns 0 and changes
 * nothing; neither call extends a grace period or delays the mini-dash.
 *
 * The app watcher (rc9): a program that makes no progress (no present,
 * vsync, event poll, yield or sleep) for 5 s (1.5 s for a microapp, 2 s for
 * a screensaver; +5 s while inside a kernel call) is stopped and the player
 * asked "<Game> stopped responding" - Wait (10 s more) or Close. Close tears
 * it down like a force-quit (exit code -10) and writes a crash report to
 * system/logs/app-hang.log. Microapps and screensavers are closed without
 * asking, and so is a program still running past its QUIT_REQUEST grace.
 * Long work without frames (loading a level, decompressing) should say so:
 *   sys_loading(ms)     -> up to ms (capped at 30000) without progress is
 *                          fine; call it again for more, 0 when done.
 *                          Returns the ms granted. */
#define PIN_REQUEST_CHECK (1u << 0)   /* flags: only say whether it would be accepted now
                                         (e.g. to grey out a menu item); nothing happens */

/* sys_open_page (rc6, any app): open the kernel's system mini-dash on a
 * page. The caller gets PIN_EV_PAUSED / PIN_EV_RESUMED around it, plus
 * PIN_EV_NET_CHANGED if the network changed meanwhile. */
#define PIN_SYSPAGE_HOME    0
#define PIN_SYSPAGE_WIFI    1
#define PIN_REBOOT_NORMAL   0
#define PIN_REBOOT_POWEROFF 1     /* halt (no power switch on the Pi 400: shows "safe to unplug") */
/* A shell started from the system drive that calls sys_exit() is started
 * again by the boot flow, which re-reads system/shell.json: that is how a
 * shell restarts itself into another (pinned / newer) version (rc5). */
/* settings keys (string values, <= 255 bytes):
 *   "shell"     default shell app id ("" = built-in)
 *   "language"  BCP-47 UI language
 *   "timezone"  IANA name
 *   others: free for shells, prefix "x-<shell id>." */

/* --- remote tools (system; rc5) ---
 * The LAN remote service for PC tools (pinctl; TCP 7800, PLATFORM_PLAN 3a).
 * Off by default; the setting is kept in system/remote.json. While it is on,
 * a 6-digit pairing code is always ready (a PC pairs with it and gets a
 * token); remote_client lists the paired PCs, remote_revoke drops one. */
#define PIN_REMOTE_ENABLED   (1u << 0)
#define PIN_REMOTE_LISTENING (1u << 1)   /* the TCP listener is up (needs the network) */
#define PIN_REMOTE_FORCED    (1u << 2)   /* developer mode forced on (system/devmode on the key, or a dev kernel): Settings can't turn it off */
struct pin_remote_status {
    uint32_t size;                /* in: sizeof; out: bytes filled */
    uint32_t flags;               /* PIN_REMOTE_* */
    uint16_t port;                /* TCP port (7800) */
    uint16_t n_paired;            /* paired PCs */
    int32_t  code_expires_s;      /* seconds the pairing code stays valid, 0 = no code */
    char     pairing_code[8];     /* 6 digits + NUL while enabled, else "" */
    uint8_t  ipv4[4];             /* where a PC reaches the console, 0.0.0.0 = no address */
    uint32_t _pad;
    uint64_t _reserved[4];
};
struct pin_remote_client {
    char     id[24];              /* token id, for remote_revoke */
    char     name[64];            /* the PC's name */
    int64_t  paired_unix_s;       /* 0 = unknown */
    int64_t  last_seen_unix_s;    /* 0 = not since boot */
    uint64_t _reserved[2];
};

/* ------------------------------------------------------------ virtual input
 * A program with "input.inject" creates a keyboard, mouse or gamepad and
 * pushes events into it; the console treats it like a USB device (events,
 * held keys, Home / Guide, button hints, the screensaver). The player sees
 * an indicator and can revoke it. Everything is released when the owner
 * exits, crashes or is suspended. Console docs/virtual-input.md. */
#define PIN_VDEV_KEYBOARD 1
#define PIN_VDEV_MOUSE    2
#define PIN_VDEV_PAD      3
struct pin_vdev_desc {
    uint32_t size;          /* sizeof(struct pin_vdev_desc) */
    uint32_t type;          /* PIN_VDEV_* */
    uint32_t pad_kind;      /* pads: PIN_PAD_KIND_* (button hints follow it); 0 = Xbox One */
    int32_t  player;        /* pads: slot 0..3 wanted, -1 = first free */
    const char *name;       /* shown in the indicator, up to 31 bytes */
};
#define PIN_VEV_KEY          1   /* code = HID usage (modifiers 0xE0..0xE7 too), value = 1 down / 0 up */
#define PIN_VEV_MOUSE_MOVE   2   /* value = dx, value2 = dy */
#define PIN_VEV_MOUSE_BUTTON 3   /* code = 0 left, 1 right, 2 middle; value = down */
#define PIN_VEV_MOUSE_WHEEL  4   /* value = vertical clicks, value2 = horizontal */
#define PIN_VEV_PAD_BUTTON   5   /* code = PIN_PAD_* (GUIDE works as Home), value = down */
#define PIN_VEV_PAD_AXIS     6   /* code = PIN_PAD_AXIS_*: sticks -32768..32767, triggers 0..32767 */
struct pin_vev { uint16_t type, code; int32_t value, value2; };

/* ------------------------------------------------------------ the OS pointer (rc9)
 * Opt in and the console draws a glass mouse pointer on its own display
 * plane (no frame time for you). It follows the mouse in 1920x1080 screen
 * space, hides after idle_hide_ms without movement and on pad / key input,
 * and comes back when the mouse moves. Yours while you are on screen; it
 * goes when you exit. Console docs/pointer.md. */
#define PIN_POINTER_OFF 0
#define PIN_POINTER_ON  1
#define PIN_POINTER_HIDE_ON_PAD (1u << 0)   /* default on */
#define PIN_POINTER_HIDE_ON_KEY (1u << 1)   /* default on */
#define PIN_POINTER_NO_JELLY    (1u << 2)   /* no wobble */
#define PIN_POINTER_PLAIN       (1u << 3)   /* frosted only, no refraction */
struct pin_pointer_state {
    int32_t  x, y;            /* hotspot, 1920x1080 screen space */
    uint32_t buttons;         /* bit 0 left, 1 right, 2 middle */
    uint32_t visible;         /* drawn now (0 while auto-hidden) */
    uint32_t _pad[4];
};
struct pin_pointer_config {
    uint32_t size;            /* sizeof(struct pin_pointer_config) */
    uint32_t flags;           /* PIN_POINTER_HIDE_* | NO_JELLY | PLAIN */
    uint32_t idle_hide_ms;    /* 0 = never hide when still (default 5000) */
    uint32_t speed_pct;       /* mouse counts -> pixels (default 100) */
    uint32_t height_px;       /* arrow height, 0 = default (58) */
    uint32_t _pad[3];
};

/* ------------------------------------------------------------ the HEVC decoder (rc9)
 * The Pi 4's stateless HEVC block ("rpivid"), for streaming clients
 * (MoonStream). The program builds each picture's register commands itself
 * (MoonStream core/rpivid_cmd.c); the kernel checks them (registers on a
 * whitelist, every address is a BO handle + offset inside that BO) and runs
 * the job. Frames go to ordinary gpu_bo_create(..., PIN_BO_SCANOUT) BOs in
 * PIN_FMT_NV12_SAND128 and onto the screen with display_commit. Clean the
 * bitstream BO to the point of coherency before vdec_submit. One decoder,
 * one program at a time. Console src/kernel/vdec/. */
#define PIN_VDEC_HEVC 1
struct pin_vdec_reloc {       /* patch cmds[cmd_index].val with a physical address (RPI_BFBASE only) */
    uint32_t cmd_index;
    uint32_t bo_handle, bo_offset;
    uint32_t _pad;
};
#define PIN_VDEC_REG_ADDR (1u << 0)   /* value = byte offset in bo_handle (the kernel adds the base) */
#define PIN_VDEC_REG_LEN  (1u << 1)   /* value = a stride in bytes (written as (len + 63) >> 6); the kernel uses it to bound the address register it pairs with */
struct pin_vdec_reg {         /* a phase-2 register write */
    uint32_t offset;          /* register offset (whitelisted) */
    uint32_t flags;           /* PIN_VDEC_REG_* */
    uint32_t bo_handle, _pad;
    uint64_t value;
};
struct pin_vdec_job {
    uint32_t size;            /* sizeof(struct pin_vdec_job) */
    uint32_t n_cmds;
    uint64_t cmds;            /* address of n_cmds u32 {reg, val} pairs (phase 1) */
    uint64_t relocs;          /* address of n_relocs struct pin_vdec_reloc */
    uint32_t n_relocs;
    uint32_t n_regs;
    uint64_t regs;            /* address of n_regs struct pin_vdec_reg (phase 2) */
    uint32_t pic_height_ctbs;
    uint32_t timeout_us;      /* 0 = the kernel's default */
};

/* ------------------------------------------------------------ UDP deep queues (rc9)
 * For streams: raise a socket's queue (net_udp_set_queue), read many
 * datagrams per call (net_udp_recv_batch) and watch the drops
 * (net_udp_stats). The kernel has no network interrupts: the NIC ring
 * (256 frames, ~3 ms at line rate) is drained per frame and by every
 * receive call, so a stream loop keeps calling net_udp_recv_batch while it
 * waits. */
struct pin_udp_msg {
    void    *buf;             /* in: where the datagram goes */
    uint32_t cap;             /* in: bytes at buf */
    uint32_t len;             /* out: datagram length (truncated to cap) */
    uint32_t ip_be;           /* out: sender, network order */
    uint16_t port;            /* out: sender port */
    uint16_t flags;           /* out: 0 */
};
struct pin_udp_stats {
    uint64_t rx_datagrams, rx_bytes;  /* queued on this socket since it opened */
    uint64_t rx_dropped;              /* this socket's queue was full */
    uint32_t queued, depth;           /* now / capacity (datagrams) */
    uint32_t nic_rx_discards, _pad;   /* the whole NIC: frames lost because its RX ring was full */
};

/* ----------------------------------------------------- AAC decoder (rc10)
 * AAC-LC and HE-AAC v1/v2, decoded by the OS (faad2 2.11.4, GPL-2.0-or-later,
 * inside the kernel; a program links none of it). pin_aac.h wraps these.
 * Check PIN_ABI_HAS(api, aac_open) first: older kernels end the table before it.
 * One packet (access unit) per call; PCM is interleaved, at most stereo
 * (5.1 is downmixed; 7.1 / PCE layouts: PIN_E_NOTSUP). The first packet
 * after open or reset gives 0 samples. Up to PIN_AAC_MAX_DECODERS per
 * program; they are closed when it exits. */
#define PIN_AAC_FMT_F32       0u    /* aac_open flags: float32 -1..1 */
#define PIN_AAC_FMT_S16       1u    /* int16 */
#define PIN_AAC_MAX_ASC       64u   /* AudioSpecificConfig bytes */
#define PIN_AAC_MAX_PACKET    8192u /* bytes per aac_decode */
#define PIN_AAC_MAX_SAMPLES   2048u /* per channel per packet (HE-AAC) */
#define PIN_AAC_MAX_PCM_BYTES (PIN_AAC_MAX_SAMPLES * 2u * 4u)
#define PIN_AAC_MAX_DECODERS  4
struct pin_aac_info {             /* aac_open */
    uint32_t sample_rate;         /* output rate (HE-AAC: twice the core's) */
    uint8_t  channels;            /* output channels: 1 or 2 */
    uint8_t  object_type;         /* 2 LC, 5 SBR, 29 PS (from the config) */
    uint8_t  sbr, ps;             /* signalled in the config (implicit SBR shows later) */
    uint32_t frame_samples;       /* per channel per packet: 1024, or 2048 with SBR */
    uint32_t _reserved;
};
struct pin_aac_frame {            /* aac_decode */
    uint32_t samples;             /* per channel, = the return value */
    uint32_t sample_rate;
    uint8_t  channels;
    uint8_t  error;               /* the decoder's error code when it returned PIN_E_IO */
    uint8_t  sbr, ps;             /* found in this packet */
    uint32_t _reserved;
};

/* ============================================================ the table
 * v1 (minor 0). APPEND ONLY. Every pointer is non-NULL; an unimplemented
 * call returns PIN_E_NOSYS.
 */
/* rc13: privileged, confirmed single-SD migration. Saves are mandatory. */
#define PIN_MIGRATION_INCLUDE_SUSPEND 1u
#define PIN_MIGRATION_COPY_GAMES 2u
#define PIN_MIGRATION_CANCEL 0x80000000u
enum {
    PIN_MIGRATION_IDLE, PIN_MIGRATION_SCANNING, PIN_MIGRATION_READY,
    PIN_MIGRATION_BACKUP, PIN_MIGRATION_VERIFY_BACKUP, PIN_MIGRATION_ERASE,
    PIN_MIGRATION_FORMAT, PIN_MIGRATION_COPY_SYSTEM, PIN_MIGRATION_RESTORE,
    PIN_MIGRATION_VERIFY_RESTORE, PIN_MIGRATION_PUBLISH, PIN_MIGRATION_DONE,
    PIN_MIGRATION_ERROR, PIN_MIGRATION_NEEDS_RESUME
};
struct pin_storage_migration {
    uint32_t size, state, requested_flags, selected_flags;
    uint64_t confirm_token, card_sectors, backup_free, saves_bytes, suspend_bytes,
             games_bytes, bytes_done, bytes_total;
    uint32_t progress;
    int32_t error;
    char message[96];
    uint32_t games_total, games_selected;
    uint32_t reserved[6];
};

struct pin_abi {
    uint32_t abi_major;           /* == major requested */
    uint32_t abi_minor;           /* PIN_ABI_MINOR of the kernel */
    uint32_t size;                /* sizeof(struct pin_abi) as the kernel knows it */
    uint32_t _pad;

    /* --- sys --- */
    void    (*sys_log)(int level, const char *msg, size_t len);   /* one line or part of one; '\n' ends a line */
    void    (*sys_exit)(int code) __attribute__((noreturn));      /* back to the dashboard */
    int     (*sys_info)(struct pin_sys_info *out);
    void    (*sys_yield)(void);                                    /* let the kernel do housekeeping (call once per frame) */

    /* --- memory --- */
    int     (*mem_region)(uint32_t which, struct pin_mem_region *out);
    void    (*mem_cache_clean)(const void *addr, size_t len);       /* D-cache clean to PoC (CPU -> GPU/HVS) */
    void    (*mem_cache_invalidate)(void *addr, size_t len);        /* D-cache invalidate (GPU -> CPU) */
    void    (*mem_icache_sync)(const void *addr, size_t len);       /* after writing code (JIT) */

    /* --- GPU --- */
    int     (*gpu_get_param)(uint32_t param, uint64_t *value);
    int     (*gpu_bo_create)(uint64_t size, uint32_t flags, struct pin_bo *out);
    int     (*gpu_bo_free)(uint32_t handle);          /* deferred by the kernel until GPU jobs using it finish */
    int     (*gpu_bo_info)(uint32_t handle, struct pin_bo *out);   /* = DRM MMAP_BO + GET_BO_OFFSET */
    int64_t (*gpu_submit_cl)(const struct pin_v3d_submit_cl *s);  /* -> fence seqno > 0 */
    int64_t (*gpu_submit_tfu)(const struct pin_v3d_submit_tfu *s);
    int64_t (*gpu_submit_csd)(const struct pin_v3d_submit_csd *s);
    int     (*gpu_wait)(int64_t fence, uint64_t timeout_us);       /* 0 done, PIN_E_TIMEDOUT, PIN_E_GPU_HUNG */
    int     (*gpu_wait_bo)(uint32_t handle, uint64_t timeout_us);  /* = DRM WAIT_BO */

    /* --- display --- */
    int     (*display_info)(struct pin_display_info *out);
    int     (*display_commit)(const struct pin_plane *planes, uint32_t count, uint32_t flags);
    int     (*display_wait_vsync)(uint64_t *vblank_count);         /* blocks until the next vblank */

    /* --- events / input --- */
    int     (*event_poll)(struct pin_event *out, uint32_t max);    /* -> number written (0 = none) */
    int     (*input_keys)(uint8_t state[32]);                      /* bit u = HID usage u held */

    /* --- files --- */
    int     (*fs_open)(uint32_t root, const char *path, uint32_t flags);   /* -> fd >= 0 */
    int64_t (*fs_read)(int fd, void *buf, uint64_t len);
    int64_t (*fs_write)(int fd, const void *buf, uint64_t len);
    int64_t (*fs_seek)(int fd, int64_t off, int whence);           /* -> new position */
    int     (*fs_sync)(int fd);                                    /* data on the card */
    int     (*fs_close)(int fd);
    int     (*fs_readdir)(int fd, struct pin_dirent *out);         /* 1 = entry, 0 = end */
    int     (*fs_stat)(uint32_t root, const char *path, struct pin_stat *out);
    int     (*fs_rename)(uint32_t root, const char *from, const char *to);   /* replaces `to` atomically */
    int     (*fs_remove)(uint32_t root, const char *path);         /* file or empty dir */
    int     (*fs_mkdir)(uint32_t root, const char *path);
    int     (*fs_info)(uint32_t root, struct pin_fs_info *out);

    /* --- time --- */
    uint64_t (*time_us)(void);                                     /* monotonic, since boot */
    int     (*time_utc)(int64_t *unix_us);                         /* -> PIN_TIME_* quality */
    void    (*time_sleep_us)(uint64_t us);

    /* --- audio --- */
    int     (*audio_open)(struct pin_audio_config *cfg);           /* in/out */
    int     (*audio_write)(const void *frames, uint32_t count);    /* -> frames queued (may be < count) */
    int     (*audio_queued)(void);                                 /* frames still to play */
    int     (*audio_close)(void);

    /* --- permissions --- */
    uint64_t (*sys_permissions)(void);                             /* PIN_PERM_* granted */

    /* --- card (storage.all) --- */
    int     (*card_info)(struct pin_card_info *out);
    int     (*card_format)(uint32_t flags);                        /* async: erases the card! progress in card_info, PIN_EV_JOB_DONE */
    int     (*card_adopt)(uint32_t flags);                         /* async: create /pinstant on a FOREIGN card, keep files */

    /* --- apps (apps.manage) --- */
    int     (*app_scan)(struct pin_app_entry *out, uint32_t max, uint32_t first);  /* -> entries written; kernel validates manifests */
    int     (*app_launch)(const char *id, const char *args, uint32_t flags);       /* does not return on success:
                                                                                     the shell is unloaded, the app runs, then the
                                                                                     shell is started again with launch_reason
                                                                                     PIN_LAUNCH_APP_EXITED + last_exit_code.
                                                                                     rc9: a game still in RAM is first suspended
                                                                                     to the card (progress card shown); if it
                                                                                     can't be: PIN_E_NOSUSPEND, see F_QUIT_OK */
    int     (*app_suspended)(char id[65]);                         /* -> 1 + id of the suspended app, 0 none */
    int     (*app_resume)(void);                                   /* does not return on success (shell unloaded, app resumes) */
    int     (*app_quit_suspended)(uint32_t grace_ms);              /* resume it with QUIT_REQUEST and wait; returns its exit code */
    /* --- net (net) --- */
    int     (*net_info)(struct pin_net_info *out);
    int     (*net_resolve_start)(const char *name);                /* -> handle; ".local" via mDNS, dotted quad, else DNS */
    int     (*net_resolve_result)(int h, uint32_t *ip_be);         /* 0 pending, 1 done (handle freed), < 0 failed (freed) */
    void    (*net_resolve_cancel)(int h);
    int     (*net_tcp_connect)(uint32_t ip_be, uint16_t port);     /* -> handle; poll net_state */
    int     (*net_state)(int h);                                   /* PIN_NET_S_* or PIN_E_* */
    int64_t (*net_send)(int h, const void *p, uint64_t n);         /* bytes queued, 0 = buffer full */
    int64_t (*net_send_space)(int h);
    int64_t (*net_recv)(int h, void *p, uint64_t n);               /* > 0 bytes, 0 none yet, PIN_E_EOF / error */
    int64_t (*net_recv_avail)(int h);
    int     (*net_close)(int h);                                   /* graceful (FIN), frees the handle */
    int     (*net_abort)(int h);                                   /* RST, frees the handle */
    int     (*net_udp_open)(uint16_t local_port);                  /* 0 = ephemeral */
    int64_t (*net_udp_sendto)(int h, uint32_t ip_be, uint16_t port, const void *p, uint64_t n);
    int64_t (*net_udp_recvfrom)(int h, void *p, uint64_t n, uint32_t *ip_be, uint16_t *port);   /* 0 = none */

    /* --- system (system) --- */
    int     (*sys_setting_get)(const char *key, char *value, uint32_t cap);   /* -> length, PIN_E_NOENT */
    int     (*sys_setting_set)(const char *key, const char *value);           /* persisted on the card / kernel store */
    void    (*sys_reboot)(uint32_t how) __attribute__((noreturn));
    int     (*time_set_utc)(int64_t unix_us, int quality);                    /* anchor the clock (server Date header) */

    /* --- overlay tab (rc3; any app) --- */
    int     (*overlay_set)(const char *title, const struct pin_overlay_item *items, uint32_t count);
                                                                   /* replace the whole tab; count 0 removes it */
    int     (*overlay_update)(const struct pin_overlay_item *item); /* change one item (matched by id) */
    int     (*overlay_slot_image)(uint32_t item_id, uint32_t slot, const void *xrgb8888,
                                  uint32_t w, uint32_t h, uint32_t stride_bytes);
                                                                   /* thumbnail (copied, scaled to fit
                                                                      320x180); NULL pixels clears it */

    /* --- gamepads (rc4; any app) --- */
    int     (*input_pad)(uint32_t slot, struct pin_pad_state *out); /* slot 0..7: 0 = ok (kind 0 = empty),
                                                                       PIN_E_INVAL */

    /* --- remote tools (rc5; system) --- */
    int     (*remote_status)(struct pin_remote_status *out);       /* 0 ok; PIN_E_NOSYS: no remote service */
    int     (*remote_set_enabled)(uint32_t on);                    /* 0 ok; persisted (system/remote.json) */
    int     (*remote_client)(uint32_t i, struct pin_remote_client *out);   /* 0 ok, PIN_E_NOENT past the end */
    int     (*remote_revoke)(const char *id);                      /* 0 ok, PIN_E_NOENT: no such PC */

    /* --- system mini-dash (rc6; any app) --- */
    int     (*sys_open_page)(uint32_t page);                       /* PIN_SYSPAGE_*: 0 = opened (paused from your next poll),
                                                                      PIN_E_INVAL unknown page,
                                                                      PIN_E_NOSYS no mini-dash in this kernel */

    /* --- suspend to disk (rc7) --- */
    int     (*suspend_mode)(uint32_t mode, uint32_t flags);        /* PIN_SUSPEND_*; overrides the manifest.
                                                                      PIN_E_ACCES: NONE not allowed here */
    int64_t (*suspend_write)(const void *p, uint64_t n);           /* during SUSPEND_SAVE: append; -> n or < 0 */
    int     (*suspend_thumb)(const void *xrgb, uint32_t w, uint32_t h, uint32_t stride); /* optional picture
                                                                      for the dashboard tile (else the last frame) */
    int     (*suspend_done)(int status);                           /* 0 = commit; < 0 = can't now (kernel image) */
    int64_t (*suspend_read)(void *p, uint64_t n, uint64_t off);    /* after PIN_LAUNCH_RESUME: bytes, 0 at end */
    int     (*suspend_info)(struct pin_suspend_info *out);         /* 0 ok, PIN_E_NOENT: not resuming */
    /* shell (apps.manage) */
    int     (*app_suspend_list)(struct pin_suspend_entry *out, uint32_t max, uint32_t first); /* -> count */
    int     (*app_resume_id)(const char *id);                      /* from RAM or the card; no return on success.
                                                                      rc9: a different game in RAM goes to the
                                                                      card first; PIN_E_NOSUSPEND if it can't */
    int     (*app_suspend_delete)(const char *id);                 /* 0 ok, PIN_E_NOENT */
    int     (*app_suspend_import)(const char *id);                 /* check a downloaded suspend.pss (cloud) */

    /* --- random numbers (rc7; any app) --- */
    int     (*sys_random)(void *buf, uint32_t n);                  /* n bytes from the hardware RNG (BCM2711
                                                                      RNG200), n <= 65536: n on success,
                                                                      PIN_E_INVAL, PIN_E_IO if the generator
                                                                      failed (never weaker data) */

    /* --- storage management (rc7; apps.manage) --- */
    int     (*storage_device)(uint32_t i, struct pin_storage_device *out); /* 0 ok, PIN_E_NOENT past the end */
    int     (*app_usage)(const char *id, struct pin_app_usage *out);   /* 0 ok, PIN_E_NOENT; sizes are cached by
                                                                      the kernel (PIN_E_AGAIN: still counting,
                                                                      ask again next frame) */
    int     (*app_uninstall)(const char *id, uint32_t flags);      /* job: PIN_UNINSTALL_*. 0 started,
                                                                      PIN_E_BUSY a job runs, the app is suspended
                                                                      (delete the suspend first) or something
                                                                      depends on it (engine, shell in use) */
    int     (*app_move)(const char *id, uint32_t device);          /* job: to another storage_device.
                                                                      PIN_E_BUSY as above, PIN_E_NOSPC */
    int     (*app_clear_saves)(const char *id);                    /* 0 ok (saves of a running/suspended app:
                                                                      PIN_E_BUSY) */
    int     (*job_status)(struct pin_job_status *out);             /* 0 ok */

    /* --- input hints (rc7; any app) --- */
    int     (*input_last_device)(int32_t *pad_kind);               /* PIN_INPUT_KEYBOARD or PIN_INPUT_PAD (then
                                                                      *pad_kind = PIN_PAD_KIND_* of that pad, if
                                                                      pad_kind != NULL): the device a key or button
                                                                      last went down on, or a stick moved past
                                                                      the deadzone. Keyboard until either happens */

    /* --- screensavers (rc7; docs/screensavers.md). The kernel tracks idle
     * time and runs the screensaver chosen in system/config/screensaver.json
     * over the dashboard when it is in front; these are for the shell. --- */
    int     (*screensaver_run)(const char *id);                    /* shell (apps.manage): run one NOW over the
                                                                      shell (Settings > Preview); id NULL or ""
                                                                      = the configured choice / random. Returns
                                                                      when it has ended (any input): its exit
                                                                      code, -9 = woken. PIN_E_NOENT: none
                                                                      installed, PIN_E_BUSY: one runs */
    int     (*screensaver_inhibit)(uint32_t on);                   /* shell: 1 = no idle screensaver while you
                                                                      work (downloads, installs, video); 0 =
                                                                      allowed again (also when you exit) */

    /* --- modal apps, microapps, theme (rc8; docs/modal-apps.md) --- */
    int     (*theme_get)(struct pin_theme *t);                     /* any program: the current theme, filled up
                                                                      to t->size; 0 ok */
    int     (*micro_badge)(uint32_t count, const char *text);      /* this app's badge on its mini-dash tile
                                                                      (count and/or <= 39 bytes of text); 0,
                                                                      NULL clears. Kept until cleared or reboot */
    int     (*micro_notify_at)(uint64_t when_us, const char *text); /* at time_us() >= when_us the console
                                                                      raises this app's badge (count + 1,
                                                                      text) and the mini-dash may show the
                                                                      text; none of your code runs. One per
                                                                      app (a new call replaces it), 0 cancels.
                                                                      PIN_E_NOMEM: too many apps waiting.
                                                                      It also shows a toast (action "self",
                                                                      arg "alarm") */
    int     (*micro_background)(int (*tick)(uint32_t budget_us));   /* PIN_LAUNCH_BACKGROUND only: register
                                                                      the tick; never returns. PIN_E_ACCES
                                                                      anywhere else */
    int     (*toast)(const struct pin_toast *t);                   /* 0 shown or queued, 1 merged into a
                                                                      held one, PIN_E_BUSY dropped (DND,
                                                                      muted, queue full), PIN_E_ACCES */
    int     (*route_take)(char *route, uint32_t route_n, char *arg, uint32_t arg_n); /* shells, after
                                                                      PIN_EV_OPEN_ROUTE: 1 = route + arg
                                                                      filled, 0 = none */

    /* --- virtual input (entries 104..107; "input.inject", see above) --- */
    int     (*vinput_create)(const struct pin_vdev_desc *d);       /* handle > 0; PIN_E_ACCES (no "input.inject",
                                                                      or revoked by the player), PIN_E_BUSY
                                                                      (4 per program, 8 in all, pad slot taken),
                                                                      PIN_E_INVAL */
    int     (*vinput_push)(int h, const struct pin_vev *ev, uint32_t n); /* in order, applied together; returns how
                                                                      many were applied (1000/s per device after
                                                                      a burst of 256, the rest dropped) */
    int     (*vinput_release)(int h);                              /* everything held goes up */
    int     (*vinput_destroy)(int h);                              /* release, then remove */

    /* --- app lifecycle requests and the app watcher (entries 108..111; games and apps, see above) --- */
    int     (*sys_request_quit)(uint32_t flags);                   /* 0 accepted: QUIT_REQUEST follows; PIN_E_* */
    int     (*sys_request_suspend)(uint32_t flags);                /* 0 accepted: SUSPENDING follows; PIN_E_* */
    int     (*sys_loading)(uint32_t ms);                           /* app watcher: busy loading for up to ms (<= 30000),
                                                                      0 = done; -> ms granted */
    int     (*app_suspend_to_card)(void);                          /* shell (apps.manage): write the game held in
                                                                      RAM (hold Home) to the card now; the
                                                                      progress card shows. 0 ok (or already
                                                                      there), PIN_E_NOENT none in RAM,
                                                                      PIN_E_NOSUSPEND opted out / no space /
                                                                      failed (it stays in RAM) */

    /* --- the OS pointer (entries 112..115, rc9) --- */
    int     (*pointer_show)(uint32_t on);                          /* PIN_POINTER_ON / _OFF */
    int     (*pointer_set_pos)(int32_t x, int32_t y);              /* owner only: a jump (no wobble) */
    int     (*pointer_get)(struct pin_pointer_state *out);
    int     (*pointer_config)(const struct pin_pointer_config *c); /* owner only, after pointer_show */

    /* --- the HEVC decoder (entries 116..119, rc9) --- */
    int     (*vdec_open)(uint32_t codec, uint32_t max_w, uint32_t max_h); /* PIN_VDEC_HEVC; PIN_E_BUSY if
                                                                      another program has it */
    int     (*vdec_close)(void);                                   /* also when you exit */
    int     (*vdec_submit)(const struct pin_vdec_job *job);        /* returns at once; PIN_E_BUSY while one
                                                                      runs, PIN_E_INVAL a refused command */
    int     (*vdec_poll)(uint32_t *p1_us, uint32_t *p2_us);        /* 0 done (phase times), PIN_E_AGAIN not
                                                                      yet, PIN_E_IO bitstream error,
                                                                      PIN_E_TIMEDOUT hung (reset) */

    /* --- UDP deep queues (entries 120..122, rc9; net) --- */
    int64_t (*net_udp_set_queue)(int h, uint32_t datagrams);       /* default 512, up to 8192; -> new depth */
    int64_t (*net_udp_recv_batch)(int h, struct pin_udp_msg *m, uint32_t n); /* up to n (<= 1024) queued
                                                                      datagrams; -> count, 0 = none */
    int     (*net_udp_stats)(int h, struct pin_udp_stats *out);

    /* --- the AAC decoder (entries 123..126, rc10; pin_aac.h) --- */
    int     (*aac_open)(const void *asc, uint32_t asc_len, uint32_t flags, struct pin_aac_info *info);
                                                                   /* -> handle; PIN_E_INVAL bad config,
                                                                      PIN_E_NOTSUP layout, PIN_E_NOMEM */
    int64_t (*aac_decode)(int h, const void *pkt, uint32_t len, void *pcm, uint32_t pcm_cap,
                          struct pin_aac_frame *out);           /* -> samples per channel (0: none yet);
                                                                      PIN_E_IO damaged packet (go on),
                                                                      PIN_E_INVAL pcm_cap too small */
    int     (*aac_reset)(int h);                                   /* after a seek */
    int     (*aac_close)(int h);

    /* --- audio streams (entries 127..140, rc11; console docs/audio-streams.md) --- */
    pin_sound_t (*audio_sound_load)(const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f);
                                                                   /* NOT copied: keep pcm alive and unchanged
                                                                      until audio_sound_free (pin_sound_load copies) */
    pin_sound_t (*audio_sound_load_file)(const char *path, uint32_t flags); /* .wav / .ogg; PIN_E_NOTSUP
                                                                      until the kernel decodes them */
    int     (*audio_sound_free)(pin_sound_t s);                    /* its voices fade out first */
    pin_voice_t (*audio_play)(pin_sound_t s, const struct pin_voice_cfg *c);
    pin_voice_t (*audio_stream_create)(const struct pin_stream_cfg *c);  /* c->ring: your memory */
    int64_t (*audio_stream_write)(pin_voice_t v, const void *data, uint32_t bytes); /* -> bytes copied */
    int64_t (*audio_stream_queued)(pin_voice_t v);                 /* bytes not yet mixed */
    int     (*audio_stream_end)(pin_voice_t v);                    /* play out what's queued, then DRAINED */
    int     (*audio_stream_flush)(pin_voice_t v);                  /* drop what's queued (seek) */
    pin_voice_t (*audio_stream_play_buffer)(const void *data, uint32_t bytes, const struct pin_audio_fmt *f,
                                            const struct pin_voice_cfg *c); /* data IS the ring (zero copy):
                                                                      keep it until the voice is destroyed */
    int     (*audio_voice_ctl)(pin_voice_t v, uint32_t op, int32_t value, uint32_t ramp_ms);
    int     (*audio_voice_state)(pin_voice_t v, struct pin_voice_state *out);
    int     (*audio_voice_destroy)(pin_voice_t v);                 /* stop (fade), free the handle */
    int     (*audio_stream_mark)(pin_voice_t v, uint32_t kind, uint32_t id); /* PIN_MARK_* at what is
                                                                      written so far; PIN_E_NOMEM: 8 pending */

    /* --- media session (entries 141..145, rc12; console docs/media-session.md) --- */
    int     (*media_session_update)(const struct pin_media_info *info); /* create / update yours;
                                                                      STOPPED ends it */
    int     (*media_session_end)(void);
    int     (*media_session_get)(uint32_t which, struct pin_media_status *out); /* PIN_MEDIA_ACTIVE /
                                                                      _OWN_APP */
    int     (*media_command)(uint32_t cmd, int64_t arg, const void *data, uint32_t len);
                                                                   /* to the active session (CUSTOM: your
                                                                      own app); shells and the owner only */
    int     (*media_command_take)(struct pin_media_cmd *out, void *data, uint32_t cap); /* owner: 1 = one
                                                                      taken, 0 = none */

    /* --- storage migration (entries 146..148, rc13; storage.all AND system) --- */
    int     (*storage_migration_plan)(uint32_t options, struct pin_storage_migration *out);
    int     (*storage_migration_start)(uint64_t confirm_token, uint32_t selected_flags);
    int     (*storage_migration_status)(struct pin_storage_migration *out);

    /* rc14, entry149: calling program's group only, no extra permission.
     * VOLUME/DUCK gain0..65536; PAUSE0/1. ramp0 =>5ms, otherwise1..60000ms.
     * Invalid args PIN_E_INVAL; group-owner allocation failure PIN_E_NOMEM. */
    int     (*audio_group_set)(uint32_t group, uint32_t op, int32_t value, uint32_t ramp_ms);

    /* rc15, entry150: player0..7; active foreground only. PIN_E_ACCES for
     * background/overlay callers, PIN_E_INVAL for bad player/buffer/size. */
    int     (*input_player)(uint32_t player, struct pin_player_state *out);

    /* --- end of v1.0. Append new entries below this line only. --- */
};

/* Table size of each released ABI minor of major 1 (append one line per
 * batch: PIN_ABI_SIZE_1_<minor>). A program built with this header asks
 * for the whole table (sizeof(struct pin_abi)) unless it is built with
 * -DPIN_ABI_MIN_MINOR=<n> (pin.json "build": {"abi_min_minor": n}); then
 * it asks only for minor n's table and MUST guard every newer entry with
 * PIN_ABI_HAS. docs/versioning.md. */
#define PIN_ABI_SIZE_1_0 (16 + 8 * 151)
#define PIN_ABI_SIZE_PASTE_(maj, min) PIN_ABI_SIZE_##maj##_##min
#define PIN_ABI_SIZE_FOR(maj, min) PIN_ABI_SIZE_PASTE_(maj, min)

/* Is entry `fn` present in the kernel's table `api`? */
#define PIN_ABI_HAS(api, fn) \
    ((api)->size >= offsetof(struct pin_abi, fn) + sizeof((api)->fn))

/* ---------------------------------------------------- frozen sizes (LP64) */
#if defined(__aarch64__) || defined(__x86_64__)
#ifdef __cplusplus
#define PIN_ABI_ASSERT_SIZE(t, n) static_assert(sizeof(t) == (n), #t " size is part of the ABI")
#else
#define PIN_ABI_ASSERT_SIZE(t, n) _Static_assert(sizeof(t) == (n), #t " size is part of the ABI")
#endif
PIN_ABI_ASSERT_SIZE(struct pin_elf_note_desc, 32);
PIN_ABI_ASSERT_SIZE(struct pin_boot, 128);
PIN_ABI_ASSERT_SIZE(struct pin_sys_info, 144);
PIN_ABI_ASSERT_SIZE(struct pin_mem_region, 24);
PIN_ABI_ASSERT_SIZE(struct pin_bo, 32);
PIN_ABI_ASSERT_SIZE(struct pin_v3d_submit_cl, 72);
PIN_ABI_ASSERT_SIZE(struct pin_v3d_submit_tfu, 80);
PIN_ABI_ASSERT_SIZE(struct pin_v3d_submit_csd, 88);
PIN_ABI_ASSERT_SIZE(struct pin_display_info, 72);
PIN_ABI_ASSERT_SIZE(struct pin_plane, 56);
PIN_ABI_ASSERT_SIZE(struct pin_event, 24);
PIN_ABI_ASSERT_SIZE(struct pin_stat, 24);
PIN_ABI_ASSERT_SIZE(struct pin_dirent, 280);
PIN_ABI_ASSERT_SIZE(struct pin_fs_info, 24);
PIN_ABI_ASSERT_SIZE(struct pin_audio_config, 16);
PIN_ABI_ASSERT_SIZE(struct pin_card_info, 256);
PIN_ABI_ASSERT_SIZE(struct pin_app_entry, 104);
PIN_ABI_ASSERT_SIZE(struct pin_net_info, 112);
PIN_ABI_ASSERT_SIZE(struct pin_engine_launch, 88);
PIN_ABI_ASSERT_SIZE(struct pin_overlay_item, 56);
PIN_ABI_ASSERT_SIZE(struct pin_pad_state, 32);
PIN_ABI_ASSERT_SIZE(struct pin_player_state, 112);
PIN_ABI_ASSERT_SIZE(struct pin_vev, 12);
PIN_ABI_ASSERT_SIZE(struct pin_vdev_desc, 24);
PIN_ABI_ASSERT_SIZE(struct pin_pointer_state, 32);
PIN_ABI_ASSERT_SIZE(struct pin_pointer_config, 32);
PIN_ABI_ASSERT_SIZE(struct pin_vdec_reloc, 16);
PIN_ABI_ASSERT_SIZE(struct pin_vdec_reg, 24);
PIN_ABI_ASSERT_SIZE(struct pin_vdec_job, 48);
PIN_ABI_ASSERT_SIZE(struct pin_udp_msg, 24);
PIN_ABI_ASSERT_SIZE(struct pin_udp_stats, 40);
PIN_ABI_ASSERT_SIZE(struct pin_aac_info, 16);
PIN_ABI_ASSERT_SIZE(struct pin_aac_frame, 16);
PIN_ABI_ASSERT_SIZE(struct pin_audio_fmt, 16);
PIN_ABI_ASSERT_SIZE(struct pin_voice_cfg, 48);
PIN_ABI_ASSERT_SIZE(struct pin_stream_cfg, 96);
PIN_ABI_ASSERT_SIZE(struct pin_voice_state, 32);
PIN_ABI_ASSERT_SIZE(struct pin_media_info, 320);
PIN_ABI_ASSERT_SIZE(struct pin_media_status, 400);
PIN_ABI_ASSERT_SIZE(struct pin_media_cmd, 24);
PIN_ABI_ASSERT_SIZE(struct pin_remote_status, 64);
PIN_ABI_ASSERT_SIZE(struct pin_remote_client, 120);
PIN_ABI_ASSERT_SIZE(struct pin_suspend_info, 48);
PIN_ABI_ASSERT_SIZE(struct pin_suspend_entry, 128);
PIN_ABI_ASSERT_SIZE(struct pin_storage_device, 96);
PIN_ABI_ASSERT_SIZE(struct pin_app_usage, 56);
PIN_ABI_ASSERT_SIZE(struct pin_job_status, 144);
PIN_ABI_ASSERT_SIZE(struct pin_storage_migration, 216);
PIN_ABI_ASSERT_SIZE(struct pin_abi, PIN_ABI_SIZE_1_0);   /* = PIN_ABI_SIZE_1_<PIN_ABI_MINOR> */
#undef PIN_ABI_ASSERT_SIZE
#endif

#ifdef __cplusplus
}
#endif
#endif /* PINSTANT_PIN_ABI_H */
