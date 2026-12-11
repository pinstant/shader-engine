# Kernel ABI reference (v1)

The complete interface between a game and the kernel:
[`include/pinstant/pin_abi.h`](../include/pinstant/pin_abi.h). This page
summarises it. The header is the source of truth.

Most games never call the table directly. They use libpin, libc and pgl,
which call it for them. The raw table is `__pin_abi` (or `pin_abi()`) from
`<pinstant/pin.h>`.

**Status:** SDK 1.0.0-rc17 exposes ABI v1.0 and separately negotiated extensions. Preserve all shipped entry offsets and layouts; new APIs must be additive. This is still an SDK release candidate, not a final 1.0.0 release. See the [complete table catalog](abi-catalog.md).

## Versioning rules

- `PIN_ABI_MAJOR` (1) names an incompatible generation. The kernel keeps every
  released major working forever.
- Within a major the table is **append-only**. Entries are never reordered,
  removed, or changed in signature or meaning. Struct sizes and layouts never
  change; new fields go into new structs.
- Each appended batch bumps `PIN_ABI_MINOR` (0 today).
- A game states its major twice: in the ELF note (the loader can refuse it
  before running it) and at run time through
  `pin_boot.get_abi(major, min_size)`.
- Before calling an entry newer than the kernel might have, check it:

  ```c
  if (PIN_ABI_HAS(pin_abi(), some_new_call)) pin_abi()->some_new_call(...);
  ```

  `PIN_ABI_HAS(api, fn)` is true when `api->size` covers that entry.
- Every pointer in the table is non-NULL. A call the kernel does not implement
  returns `PIN_E_NOSYS`.
- All structs use fixed-size types and explicit padding. Sizes are asserted at
  the end of the header. LP64, little-endian, AAPCS64.

## Errors

Functions returning `int` or `int64_t` return `>= 0` on success and a negative
`PIN_E_*` code on failure, unless noted.

| Code | Value | Meaning |
|---|---|---|
| `PIN_OK` | 0 | success |
| `PIN_E_INVAL` | -1 | bad argument |
| `PIN_E_NOSYS` | -2 | not implemented by this kernel (yet) |
| `PIN_E_NOMEM` | -3 | out of memory (heap, GPU pool, handles) |
| `PIN_E_NOENT` | -4 | no such file, directory or object |
| `PIN_E_EXIST` | -5 | already exists |
| `PIN_E_ACCES` | -6 | not allowed (write to the game folder, path escapes, missing permission) |
| `PIN_E_IO` | -7 | card I/O error |
| `PIN_E_NOSPC` | -8 | card full or save quota exceeded |
| `PIN_E_BADF` | -9 | bad file or BO handle |
| `PIN_E_TIMEDOUT` | -10 | wait timed out |
| `PIN_E_BUSY` | -11 | resource busy (BO still in use by the GPU) |
| `PIN_E_GPU_HUNG` | -12 | a GPU job faulted or hung; the GPU was reset |
| `PIN_E_NOTDIR` | -13 | not a directory |
| `PIN_E_ISDIR` | -14 | is a directory |
| `PIN_E_NAMETOOLONG` | -15 | path too long |
| `PIN_E_GONE` | -16 | the card was removed: save what you can, then exit |
| `PIN_E_AGAIN` | -17 | try again later (queue full) |
| `PIN_E_NOTCONN` | -18 | network down / no address yet |
| `PIN_E_REFUSED` | -19 | connection refused |
| `PIN_E_RESET` | -20 | connection reset or aborted |
| `PIN_E_EOF` | -21 | peer closed and all data was read |
| `PIN_E_NOTFOUND` | -22 | name did not resolve |

## Entry and boot

```c
void _pin_start(const struct pin_boot *boot);   /* ELF entry, in libpin's crt0 */
```

`struct pin_boot` (128 bytes):

| Field | Meaning |
|---|---|
| `magic` | `PIN_BOOT_MAGIC` (0x544F4F42, "BOOT") |
| `size` | `sizeof(struct pin_boot)` as the kernel knows it |
| `abi_major_min`, `abi_major_max` | ABI majors this kernel serves |
| `get_abi(major, min_size)` | returns the table for `major` if served and at least `min_size` bytes, else NULL. Valid until `sys_exit`. |
| `argc`, `argv` | arguments; `argv[0]` = game id; read-only kernel memory |
| `game_id` | manifest id |
| `game_version` | manifest `version` |
| `app_type` | `PIN_APP_GAME` (0), `PIN_APP_SHELL` (1), `PIN_APP_ENGINE` (2) or `PIN_APP_APP` (3, rc7: manifest `"type": "app"`, a program that is not a game; listed under Apps; may request `net`) |
| `launch_reason` | `PIN_LAUNCH_*` (see [architecture.md](architecture.md#launch-reasons)) |
| `last_exit_code`, `last_app_id` | shells: the app that just ended and its exit code |
| `permissions` | `PIN_PERM_*` bits granted |
| `engine` | engines started for a game: `struct pin_engine_launch *` (else NULL); see [Engines](#engines-rc3) |

libpin keeps it for you: `pin_boot_info()`, `pin_game_id()`.

### ELF note

Section `.note.pinstant`, name `"Pinstant"`, type `PIN_NOTE_TYPE_ABI` (1),
descriptor `struct pin_elf_note_desc` (32 bytes): `abi_major`,
`abi_min_size` (the table size the program needs: `sizeof(struct pin_abi)`,
or `PIN_ABI_SIZE_1_<n>` when built with `build.abi_min_minor` = n; libpin
asks `get_abi` for the same size), `stack_size`
(information), `flags` (0), `sdk_version[16]`. `pin build` adds it.

## The table

77 entries after a 16-byte header (`abi_major`, `abi_minor`, `size`, pad).
`PIN_ABI_SIZE_1_0` = 632 bytes.
"Perm" is the manifest permission an entry needs; "-" means any program.

### sys

| Entry | Perm | Meaning |
|---|---|---|
| `void sys_log(int level, const char *msg, size_t len)` | - | Write to the kernel log. `'\n'` ends a line. Levels `PIN_LOG_DEBUG/INFO/WARN/ERROR` (0..3). |
| `void sys_exit(int code)` | - | End the program and return to the shell. Does not return. |
| `int sys_info(struct pin_sys_info *out)` | - | Board, RAM, CPU, kernel version, UI language, flags. Set `out->size` first. |
| `void sys_yield(void)` | - | Let the kernel do housekeeping. Call once per frame (`pin_input_update` does). |

`struct pin_sys_info` (144 bytes): `size`, `abi_major`, `abi_minor`,
`cpu_count` (v1: 1), `cpu_hz`, `ram_bytes`, `board[32]`,
`kernel_version[32]`, `language[8]` (BCP-47), `flags`
(`PIN_SYS_ONLINE`, `PIN_SYS_SIGNED_IN`, `PIN_SYS_DEV`).

### mem

| Entry | Perm | Meaning |
|---|---|---|
| `int mem_region(uint32_t which, struct pin_mem_region *out)` | - | `PIN_MEM_HEAP` (0): the game's heap (`base`, `size`, `flags`: `PIN_MEM_CACHED`). libpin hands it to `malloc`. |
| `void mem_cache_clean(const void *addr, size_t len)` | - | D-cache clean to the point of coherency (CPU writes -> GPU/HVS). |
| `void mem_cache_invalidate(void *addr, size_t len)` | - | D-cache invalidate (GPU writes -> CPU). |
| `void mem_icache_sync(const void *addr, size_t len)` | - | Make freshly written code executable (JIT). |

### gpu (V3D 4.2, shaped like DRM v3d)

| Entry | Perm | Meaning |
|---|---|---|
| `int gpu_get_param(uint32_t param, uint64_t *value)` | - | `PIN_V3D_PARAM_*`: DRM numbering 0..13, plus `POOL_SIZE` (0x1000), `POOL_USED` (0x1001), `UP` (0x1002). |
| `int gpu_bo_create(uint64_t size, uint32_t flags, struct pin_bo *out)` | - | Allocate a buffer object. Flags: `PIN_BO_CACHED` (hint), `PIN_BO_SCANOUT` (will be shown by the HVS). |
| `int gpu_bo_free(uint32_t handle)` | - | Free a BO. Deferred until GPU jobs using it finish. |
| `int gpu_bo_info(uint32_t handle, struct pin_bo *out)` | - | Mapping and GPU address of a BO. |
| `int64_t gpu_submit_cl(const struct pin_v3d_submit_cl *s)` | - | Submit a bin + render job. Returns a fence > 0. **v1: synchronous.** |
| `int64_t gpu_submit_tfu(const struct pin_v3d_submit_tfu *s)` | - | Texture formatting unit job. **v1: `PIN_E_NOSYS`.** |
| `int64_t gpu_submit_csd(const struct pin_v3d_submit_csd *s)` | - | Compute job. **v1: `PIN_E_NOSYS`.** |
| `int gpu_wait(int64_t fence, uint64_t timeout_us)` | - | 0 when done, `PIN_E_TIMEDOUT`, `PIN_E_GPU_HUNG`. |
| `int gpu_wait_bo(uint32_t handle, uint64_t timeout_us)` | - | Wait until no job uses the BO. |

`struct pin_bo` (32 bytes): `handle`, `offset` (GPU virtual address of
byte 0), `size` (rounded to 4 KB), `map` (CPU mapping, valid until free),
`flags` (granted flags).

`struct pin_v3d_submit_cl` (72 bytes) follows `drm_v3d_submit_cl`:
`bcl_start/end` (binner CL; equal means render only), `rcl_start/end`,
`in_sync_bcl`, `in_sync_rcl` (v1: must be 0), `out_sync` (ignored; the fence
is the return value), `qma`, `qms`, `qts`, `bo_handles` (user pointer,
may be 0 in v1), `bo_handle_count`, `flags`, `perfmon_id`, `extensions` (0).
`pin_v3d_submit_tfu` (80 bytes) and `pin_v3d_submit_csd` (88 bytes) mirror
the DRM structs.

### display

| Entry | Perm | Meaning |
|---|---|---|
| `int display_info(struct pin_display_info *out)` | - | Screen mode, plane limits, formats, alignment. Set `out->size` first. |
| `int display_commit(const struct pin_plane *planes, uint32_t count, uint32_t flags)` | - | Replace the whole plane set atomically at the next vblank. `PIN_COMMIT_WAIT`: return once it is on screen. May block while the game is paused. |
| `int display_wait_vsync(uint64_t *vblank_count)` | - | Block until the next vblank. May block while the game is paused. |

`struct pin_display_info` (72 bytes): `size`, `width`, `height`,
`refresh_mhz` (60000 = 60 Hz), `max_planes`, `formats` (bit per
`PIN_FMT_*`), `max_src_width/height`, `pitch_align`, `addr_align`.

`struct pin_plane` (56 bytes): `bo_handle` (0 = disabled), `bo_offset`,
`format`, `pitch`, `src_w`, `src_h`, `dst_x`, `dst_y`, `dst_w`, `dst_h`
(0,0 = fit the screen keeping aspect), `alpha` (0..255), `filter`, `flags`.
Plane 0 is the bottom layer.

Formats: `PIN_FMT_XRGB8888` (1), `ARGB8888` (2), `RGB565` (3), `XBGR8888` (4),
`ABGR8888` (5). Filters: `PIN_FILTER_DEFAULT` (0), `NEAREST` (1),
`SMOOTH` (2).

**As built in the v1 kernel:** `max_planes = 1`, formats XRGB8888 and
ARGB8888, scaled by the HVS. The header comment says `>= 4`; do not rely on
more than `display_info` reports.

### input / events

| Entry | Perm | Meaning |
|---|---|---|
| `int event_poll(struct pin_event *out, uint32_t max)` | - | Copy up to `max` queued events. Returns the number written (0 = none). |
| `int input_keys(uint8_t state[32])` | - | Bitmap of held keys: bit `u` = HID usage `u`. |
| `int input_pad(uint32_t slot, struct pin_pad_state *out)` | - | (rc4) Snapshot of pad slot 0..3: `buttons` (bit `1u << PIN_PAD_*`), `axis[6]`, `kind` (0 = empty), `vid`, `pid`. `PIN_E_INVAL` for a bad slot. |

`struct pin_event` (24 bytes): `type`, `device`, `code`, `mods`
(`PIN_MOD_CTRL/SHIFT/ALT/GUI`), `value`, `value2`, `time_us`.

| Event | Value | Notes |
|---|---|---|
| `PIN_EV_KEY_DOWN` (1) | repeat count (0 = first) | `code` = HID usage (page 7) |
| `PIN_EV_KEY_UP` (2) | | |
| `PIN_EV_PAD_BUTTON` (3) | 1 down / 0 up | `device` = slot + 1 (1..4), `code` = `PIN_PAD_*` |
| `PIN_EV_PAD_AXIS` (4) | -32768..32767 sticks (+Y = down), 0..32767 triggers | `code` = `PIN_PAD_AXIS_*`; raw (no deadzone), sent on change |
| `MOUSE_MOVE` (5), `MOUSE_BUTTON` (6) | | later |
| `PIN_EV_DEVICE_ADDED` (16), `DEVICE_REMOVED` (17) | | `device` = id; pads: slot + 1 and `code` = `PIN_PAD_KIND_*` |
| `PIN_EV_QUIT_REQUEST` (32) | grace ms | save and exit |
| `PIN_EV_CARD_REMOVED` (33) | | exit |
| `PIN_EV_PAUSED` (34) | | overlay open; next present/vsync blocks |
| `PIN_EV_RESUMED` (35) | µs paused/suspended | |
| `PIN_EV_SUSPENDING` (36) | | flush saves now |
| `PIN_EV_OVERLAY_ACTIVATE` (37) | slot (SLOTS items) | `code` = item id; `value2` = `PIN_OVSLOT_SAVE/LOAD/DELETE` |
| `PIN_EV_OVERLAY_CHANGE` (38) | new value | `code` = item id |
| `PIN_EV_CARD_CHANGED` (48) | | `storage.all`: see `card_info` |
| `PIN_EV_NET_CHANGED` (49) | | `net`: see `net_info` |
| `PIN_EV_JOB_DONE` (50) | result | `storage.all`: format/adopt finished |
| `PIN_EV_SESSION_FIRST..LAST` (64..79) | | reserved |

The Home key (HID 0x4A) is reserved by the OS and never delivered.
See [architecture.md](architecture.md#lifecycle).

### fs

| Entry | Perm | Meaning |
|---|---|---|
| `int fs_open(uint32_t root, const char *path, uint32_t flags)` | root-dependent | Returns an fd >= 0. Flags `PIN_O_READ/WRITE/CREATE/TRUNC/EXCL/APPEND/DIRECTORY`. |
| `int64_t fs_read(int fd, void *buf, uint64_t len)` | - | Bytes read (0 = end). |
| `int64_t fs_write(int fd, const void *buf, uint64_t len)` | - | Bytes written. |
| `int64_t fs_seek(int fd, int64_t off, int whence)` | - | `PIN_SEEK_SET/CUR/END`; returns the new position. |
| `int fs_sync(int fd)` | - | Data is on the card when this returns. |
| `int fs_close(int fd)` | - | |
| `int fs_readdir(int fd, struct pin_dirent *out)` | - | 1 = entry, 0 = end. Open the directory with `PIN_O_DIRECTORY`. |
| `int fs_stat(uint32_t root, const char *path, struct pin_stat *out)` | root-dependent | Size, mtime (UTC µs), type `PIN_FT_FILE/DIR`. |
| `int fs_rename(uint32_t root, const char *from, const char *to)` | root-dependent | Replaces `to` atomically. |
| `int fs_remove(uint32_t root, const char *path)` | root-dependent | File or empty directory. |
| `int fs_mkdir(uint32_t root, const char *path)` | root-dependent | |
| `int fs_info(uint32_t root, struct pin_fs_info *out)` | root-dependent | `total_bytes`, `free_bytes` (what you may still write), `flags` (`PIN_FS_READONLY`). |

Roots: `PIN_ROOT_GAME` (0, read-only), `PIN_ROOT_SAVE` (1, read-write),
`PIN_ROOT_CARD` (2, `storage.all`), `PIN_ROOT_APPS` (3, `apps.manage`,
read-only), `PIN_ROOT_SAVES` (4, `saves.all`), `PIN_ROOT_ENGINE` (5, engines,
read-only), `PIN_ROOT_ENGINE_SAVE` (6, engines, read-write), `PIN_ROOT_SYSTEM`
(7, rc5: the system drive's `/system/` folder; see below). For an engine
started for a game, `GAME`/`SAVE` are that **game's** folders. Path rules:
[files-and-saves.md](files-and-saves.md#path-rules).

`PIN_ROOT_SYSTEM` (rc5) is the `/system/` folder of the console's system
drive (the USB key labelled `PINSTANTSYS`): `shell.json`, `shells/<id>/<version>/`,
`config/`, `stores.json`, ... It returns `PIN_E_GONE` when the console has no
system drive (older kernels: `PIN_E_INVAL`). It needs `"system"`, with two
exceptions: `"net"` and `"saves.all"` programs may use `stores.json` (and
`stores.json.pin-tmp`), and `"net"` programs may read (not write)
`certs/cacert.pem`, the Mozilla root bundle the OS update ships for
`libpinhttp`. Anything else is `PIN_E_ACCES`.

`PIN_ROOT_LOCAL` (8, rc7, any program, read-write) is the program's own
folder on the system drive (`1:/system/local/<id>/`), created on first use.
It is never synced to the cloud and never on the removable card: keep
secrets that must stay on this console there (pairing keys, device
identities). `PIN_E_GONE` when the console has no system drive.

| Permission | Access |
|---|---|
| `system` | the whole folder, read-write |
| `net` or `saves.all` (without `system`) | only the files `stores.json` and `stores.json.pin-tmp` (the per-store sign-ins libpinsys keeps) |
| anything else | `PIN_E_ACCES` |

### time

| Entry | Perm | Meaning |
|---|---|---|
| `uint64_t time_us(void)` | - | Monotonic microseconds since boot. |
| `int time_utc(int64_t *unix_us)` | - | Best known UTC. Returns quality: `PIN_TIME_UNKNOWN` (0), `ESTIMATED` (1), `SYNCED` (2). |
| `void time_sleep_us(uint64_t us)` | - | Sleep. |

### audio

| Entry | Perm | Meaning |
|---|---|---|
| `int audio_open(struct pin_audio_config *cfg)` | - | Open output (`rate`, `channels`, `format` = `PIN_AUDIO_S16`, `buffer_frames`); read back what you got. |
| `int audio_write(const void *frames, uint32_t count)` | - | Queue frames; returns frames queued (may be fewer). |
| `int audio_queued(void)` | - | Frames still to play. |
| `int audio_close(void)` | - | |

One push stream per app. Output is the active HDMI port at 48 kHz 16-bit
stereo; the kernel resamples (linear) from any `rate` 4000..192000 Hz and mixes
system sounds in.

- `audio_open`: `format` = `PIN_AUDIO_S16` (interleaved, native-endian),
  `channels` 1 or 2, `rate` is kept as given. `buffer_frames` is clamped to
  256..16384 and written back. A second open without close reconfigures (the
  queue is dropped). Returns `PIN_E_NOSYS` when the console has no audio
  output (DVI sink): games must cope.
- `audio_write` never blocks; it returns the frames taken (0 = queue full).
- Keep `audio_queued()` at about 1..3 video frames' worth (1600..4800 at
  48 kHz). An underrun is silence, never a repeated loop. Pushing one video
  frame's worth of sound per frame is fine: the kernel holds a stream back
  until about two writes plus a cushion are queued, re-primes with silence
  after a gap, and follows small producer/display drift (up to 0.3 %, e.g.
  59.94 against 60 Hz). Programs that trim their own rate or keep a fixed
  top-up level play at normal speed. Open with `buffer_frames` above the
  level you aim for: the queue is capped there, and `audio_write` takes
  only what fits. The kernel logs one line per program when it stops:
  `audio: <app> gaps N buf ms avg/min ppm P`.
- While the system overlay is open (`PAUSED`..`RESUMED`) the kernel mutes
  with a short ramp and keeps the queue.
- Volume is a system setting; there is no per-app volume.
- `audio_close` (or exit) stops and drops the queue.
- Engines mix in the program and push one stream at their native rate.

### AAC decoder (rc10, any program; `pin_aac.h`)

| Entry | Meaning |
|---|---|
| `int aac_open(const void *asc, uint32_t asc_len, uint32_t flags, struct pin_aac_info *info)` | A decoder for an AudioSpecificConfig (MP4 esds, or `pin_aac_asc_from_adts`); `flags` = `PIN_AAC_FMT_F32` or `_S16`. Returns a handle; `PIN_E_INVAL` bad config, `PIN_E_NOTSUP` channel layout, `PIN_E_NOMEM` no decoder free. |
| `int64_t aac_decode(int h, const void *pkt, uint32_t len, void *pcm, uint32_t pcm_cap, struct pin_aac_frame *out)` | One access unit (up to `PIN_AAC_MAX_PACKET` = 8192 bytes) to interleaved PCM. Returns samples per channel (0 = none yet); `PIN_E_IO` damaged packet (carry on with the next), `PIN_E_INVAL` `pcm_cap` too small (ask for `PIN_AAC_MAX_PCM_BYTES`). |
| `int aac_reset(int h)` | After a seek: restart from the config. |
| `int aac_close(int h)` | Also done when the program exits. |

- AAC-LC and HE-AAC v1/v2 (SBR, PS), decoded inside the OS by faad2 2.11.4
  (GPL-2.0-or-later); the program links none of it. Patents: see
  [libraries.md](libraries.md), "Codecs and patents".
- Output is at most stereo: 5.1 is downmixed; channel configuration 0 (PCE)
  and 7.1 give `PIN_E_NOTSUP`. HE-AAC reports the output rate (twice the
  core's) and 2048 samples per packet.
- The first packet after `aac_open` or `aac_reset` gives 0 samples. After
  that, packet k's samples are packet k's audio (as ffmpeg decodes it), so
  pinmp4's per-packet trims apply to them; the first MP4 packet is normally
  all priming, the one that gives nothing.
- Up to `PIN_AAC_MAX_DECODERS` (4) per program, 8 in the system. Packets are
  copied, so the buffer may be reused at once. Decoding runs in the calling
  program's time (about 20 us per LC stereo packet on a PC).
- Older kernels: the table ends before `aac_open`; check `PIN_ABI_HAS`.

### audio streams (rc11, any program; `pin_audio.h`)

Entries 127..140: sounds (`audio_sound_load`, `_load_file`, `_free`), voices from a sound
(`audio_play`), streams (`audio_stream_create`, `_write`, `_queued`, `_end`, `_flush`,
`_play_buffer`), any voice (`audio_voice_ctl`, `_state`, `_destroy`) and `audio_stream_mark`
(reserved). Events `PIN_EV_AUDIO_NEED` (51), `_DRAINED` (52), `_MARK` (53, reserved). Formats
`PIN_AUDIO_S16` (1), `_F32` (2), `_U8` (3). The design: the console's `docs/audio-streams.md`.

- **Audio memory is yours.** Rings (`pin_stream_cfg.ring`) and sounds live in your program's
  memory: they count against it and are part of a suspend image, and the kernel reads them while
  they play. `audio_sound_load` does not copy (keep the PCM until `audio_sound_free`);
  `audio_stream_play_buffer` plays the buffer in place. `pin_audio.h`'s `pin_sound_load` copies
  and `pin_stream_create` allocates the ring for you.
- A pointer outside the program, or a stale handle, gives `PIN_E_INVAL`. `audio_sound_load_file`
  and `audio_stream_mark` give `PIN_E_NOTSUP` for now.
- The old `audio_open` / `write` / `queued` / `close` stay; the kernel runs them as one stream.
- rc12: `pin_voice_state.marks_played` / `last_mark` (were padding) let a background tick, which
  gets no events, follow the stream marks.

### media session (rc12, any program; `pin_media.h`)

Entries 141..145: `media_session_update`, `media_session_end`, `media_session_get`,
`media_command`, `media_command_take`. Events `PIN_EV_MEDIA_COMMAND` (54, value = the command)
and `PIN_EV_MEDIA_CHANGED` (55, value = the new serial). The OS "Now Playing": the app registers
a session (`pin_media_info`: state, caps, title / artist / album, duration and position, volume,
queue place, up to 128x128 ARGB art), the mini-dash shows a card with its controls, and the
user's presses come back as `PIN_MEDIA_CMD_*` commands. The design: the console's
`docs/media-session.md`.

- `media_session_update` with `PIN_MEDIA_STOPPED`, or `media_session_end`, ends the session.
  The OS advances the position while `PLAYING`; update again after a seek, pause or stall.
- `media_session_get(PIN_MEDIA_ACTIVE | PIN_MEDIA_OWN_APP, ...)` gives the session with its
  position extrapolated to now; `serial` and `art_serial` change with it.
- The owner pops commands with `media_command_take` (1 = one taken, 0 = none); it works in a
  background tick too. Only shells and the session's own app may send (`PIN_E_ACCES` otherwise);
  `PIN_MEDIA_CMD_CUSTOM` (up to 1024 bytes) goes to your own app.

### permissions

| Entry | Perm | Meaning |
|---|---|---|
| `uint64_t sys_permissions(void)` | - | `PIN_PERM_*` bits granted. |

| Bit | Manifest name | Unlocks |
|---|---|---|
| `PIN_PERM_STORAGE_ALL` (1<<0) | `storage.all` | `PIN_ROOT_CARD`, `card_*`, card events |
| `PIN_PERM_APPS_MANAGE` (1<<1) | `apps.manage` | `PIN_ROOT_APPS`, `app_*` |
| `PIN_PERM_NET` (1<<2) | `net` | `net_*` |
| `PIN_PERM_SAVES_ALL` (1<<3) | `saves.all` | `PIN_ROOT_SAVES` |
| `PIN_PERM_SYSTEM` (1<<4) | `system` | `sys_setting_*`, `sys_reboot`, `time_set_utc`, `PIN_ROOT_SYSTEM`, `remote_*` |

v1: checked at the ABI, **not enforced by hardware** (EL2, no isolation).

### card (storage.all)

| Entry | Perm | Meaning |
|---|---|---|
| `int card_info(struct pin_card_info *out)` | storage.all | Card state `PIN_CARD_*`, file system, size, free, label, volume id, job progress (0..1000, -1 none), error and busy text. `generation` changes on any change. |
| `int card_format(uint32_t flags)` | storage.all | Async: **erases the card**. Progress in `card_info`; `PIN_EV_JOB_DONE` at the end. |
| `int card_adopt(uint32_t flags)` | storage.all | Async: create `/pinstant` on a FOREIGN card, keeping its files. |

Card states: `NONE` (0), `BUSY` (1), `UNREADABLE` (2), `FOREIGN` (3),
`READY` (4), `NEWER` (5, read-only), `ERROR` (6). File systems:
`PIN_CARDFS_NONE` (0), `FAT32` (3), `EXFAT` (4).

### app (apps.manage)

| Entry | Perm | Meaning |
|---|---|---|
| `int app_scan(struct pin_app_entry *out, uint32_t max, uint32_t first)` | apps.manage | List installed apps from index `first`. Returns entries written. The kernel validates manifests. |
| `int app_launch(const char *id, const char *args, uint32_t flags)` | apps.manage | Does not return on success: the shell is unloaded, the app runs, then the shell restarts with `PIN_LAUNCH_APP_EXITED`. Flags: `PIN_LAUNCH_F_NONE`. |
| `int app_suspended(char id[65])` | apps.manage | 1 and the id of the suspended app, or 0. |
| `int app_resume(void)` | apps.manage | Does not return on success: the shell is unloaded and the app resumes. |
| `int app_quit_suspended(uint32_t grace_ms)` | apps.manage | Resume it with `QUIT_REQUEST`, wait, return its exit code. |

`struct pin_app_entry` (104 bytes): `id[65]`, `type`, `playable` (ABI served,
entry present, manifest valid), `version`, `sdk_api`, `permissions`
(requested).

### net (net)

Non-blocking and poll-style; nothing blocks. Call every frame. The kernel
moves packets in `sys_yield()` and between calls. IPv4 only, addresses as
`uint32_t` in network byte order. Client TCP and UDP.

**Wired in kernels built with the network (`USE_NET`, the default console build: Ethernet, and Wi-Fi on kernels that have it). A kernel built without it returns `PIN_E_NOSYS` from every `net_*` entry.** Programs need the `net` permission.

| Entry | Meaning |
|---|---|
| `int net_info(struct pin_net_info *out)` | Link and address (`PIN_NET_LINK`, `PIN_NET_CONFIGURED`), IPv4, netmask, gateway, DNS, MAC of the default interface (ethernet when it has an address, else Wi-Fi). Set `out->size = sizeof *out`: the kernel fills that many bytes and writes back how many it filled. rc6 appended `iface` (`PIN_NET_IFACE_ETH`/`_WIFI`), `wifi_state` (`PIN_WIFI_NONE/OFF/IDLE/SCANNING/JOINING/CONNECTED/FAILED`), `ssid`, `rssi_dbm` and `wifi_channel` (bytes 64-111); a program built with the 64-byte struct gets the first 64 bytes, as before. |
| `int net_resolve_start(const char *name)` | Start a lookup. `.local` via mDNS, dotted quad, else DNS. Returns a handle. |
| `int net_resolve_result(int h, uint32_t *ip_be)` | 0 pending, 1 done, < 0 failed. The handle is freed when done or failed. |
| `void net_resolve_cancel(int h)` | |
| `int net_tcp_connect(uint32_t ip_be, uint16_t port)` | Returns a handle; poll `net_state`. |
| `int net_state(int h)` | `PIN_NET_S_CONNECTING` (1), `OPEN` (2), `PEER_CLOSED` (3), or `PIN_E_*`. |
| `int64_t net_send(int h, const void *p, uint64_t n)` | Bytes queued; 0 = buffer full. |
| `int64_t net_send_space(int h)` | |
| `int64_t net_recv(int h, void *p, uint64_t n)` | > 0 bytes, 0 none yet, `PIN_E_EOF` or error. |
| `int64_t net_recv_avail(int h)` | |
| `int net_close(int h)` | Graceful close (FIN); frees the handle. |
| `int net_abort(int h)` | Reset (RST); frees the handle. |
| `int net_udp_open(uint16_t local_port)` | 0 = ephemeral port. |
| `int64_t net_udp_sendto(int h, uint32_t ip_be, uint16_t port, const void *p, uint64_t n)` | |
| `int64_t net_udp_recvfrom(int h, void *p, uint64_t n, uint32_t *ip_be, uint16_t *port)` | 0 = none. |

### system (system)

| Entry | Meaning |
|---|---|
| `int sys_setting_get(const char *key, char *value, uint32_t cap)` | Returns the length, or `PIN_E_NOENT`. |
| `int sys_setting_set(const char *key, const char *value)` | Persisted. |
| `void sys_reboot(uint32_t how)` | `PIN_REBOOT_NORMAL` (0) or `PIN_REBOOT_POWEROFF` (1, shows "safe to unplug"). Does not return. |
| `int time_set_utc(int64_t unix_us, int quality)` | Anchor the clock (e.g. from a server `Date` header). |
| `int sys_random(void *buf, uint32_t n)` | rc7, **any app**. `n` (at most 65536) bytes from the hardware random number generator (BCM2711 RNG200). Returns `n`, `PIN_E_INVAL`, `PIN_E_AGAIN` while the generator is still warming up after boot (kernels from 2026-12-06: it never blocks for that; try again a frame later), or `PIN_E_IO` if the generator failed (it never returns weaker data). |
| `int sys_open_page(uint32_t page)` | rc6, **any app** (no permission). Opens the kernel's system mini-dash on `PIN_SYSPAGE_HOME` (0) or `PIN_SYSPAGE_WIFI` (1). You get `PIN_EV_PAUSED` / `PIN_EV_RESUMED` around it (and `PIN_EV_NET_CHANGED` if the network changed). Returns 0 once it is open (your program is paused from its next event poll or present until the panel closes), `PIN_E_INVAL` for an unknown page, `PIN_E_NOSYS` on a kernel without the mini-dash. |

Setting keys (values up to 255 bytes): `shell` (default shell id, `""` =
built-in), `language` (BCP-47), `timezone` (IANA). Shells may add their own
keys prefixed `x-<shell id>.`.

A shell started from the system drive that calls `sys_exit()` is started
again by the boot flow, which re-reads `system/shell.json`. That is how a
shell restarts into another version (rc5; no extra call).

### storage management (apps.manage, rc7)

For Settings > Storage. Devices are the game card (`PIN_DEV_CARD`) and the
system drive (`PIN_DEV_SYSTEM`); an index stays valid until
`card_info().generation` changes.

| Entry | Meaning |
|---|---|
| `int storage_device(uint32_t i, struct pin_storage_device *out)` | Device `i`: kind, present, read-only, `can_install`, size, free, label. Set `out->size`. `PIN_E_NOENT` past the end. |
| `int app_usage(const char *id, struct pin_app_usage *out)` | Where an app is installed and its package, save and suspend bytes. The kernel caches the sizes; `PIN_E_AGAIN` while it is still counting (ask again next frame). |
| `int app_uninstall(const char *id, uint32_t flags)` | Job. `PIN_UNINSTALL_KEEP_SAVES` keeps its save folder. `PIN_E_BUSY`: a job runs, the app is suspended (delete the suspend first), or something depends on it (an engine in use, the running shell). |
| `int app_move(const char *id, uint32_t device)` | Job: move an app to another device. `PIN_E_BUSY` as above, `PIN_E_NOSPC`. |
| `int app_clear_saves(const char *id)` | Delete its save folder. `PIN_E_BUSY` while it runs or is suspended. |
| `int job_status(struct pin_job_status *out)` | The running (or last) job: `PIN_JOB_IDLE/RUNNING/DONE/FAILED`, progress 0..1000, result, a short text and the error for the player. `PIN_EV_JOB_DONE` (value = result) when a job ends. |

How the console does it (nothing blocks a frame):

- Device 0 is the game card, device 1 the system drive. Today only the card
  has `can_install` (apps run from the card), so `app_move` returns
  `PIN_E_INVAL`; hide "Move" while only one device can take apps.
- `app_uninstall` takes the app out of `app_scan` at once (its folders go to
  a trash folder), then deletes the files in the background as the job.
  Without `PIN_UNINSTALL_KEEP_SAVES` it also removes the save folder and the
  app's `PIN_ROOT_LOCAL` folder. A request that is refused (`PIN_E_BUSY`,
  ...) is also reported through `job_status` (`FAILED`, with the reason in
  `error`, e.g. "Quake uses this engine"), unless a job is running.
- `app_clear_saves` returns 0 at once; the files are deleted in the
  background (no job).
- `app_suspend_delete` drops both the RAM copy and the card copy.

### input hints (rc7, any app)

| Entry | Meaning |
|---|---|
| `int input_last_device(int32_t *pad_kind)` | What the player used last, so button hints can match it: `PIN_INPUT_KEYBOARD` (0) or `PIN_INPUT_PAD` (1), then `*pad_kind` = that pad's `PIN_PAD_KIND_*` (pass NULL if you don't need it). It switches when a key or pad button goes down or a stick passes the deadzone (stick noise never flips it). Keyboard until either happens. |

### screensavers (rc7, shells)

The kernel tracks idle time and runs the screensaver chosen in
`system/config/screensaver.json` over the dashboard while it is in front.
A screensaver is a `"type": "app"` package in the "Screen savers"
category; it starts with `boot.launch_reason == PIN_LAUNCH_SCREENSAVER` (6)
and `argv[1]` = `"tz=<IANA zone> store=<store URL> [preview=1]"`. The
kernel ends it on the first key, button or stick movement without any event
or grace time, so it must keep nothing it can't lose. No sound, no
mini-dash, no suspend; `net` only if the manifest asks for it.

| Entry | Meaning |
|---|---|
| `int screensaver_run(const char *id)` | Shell (`apps.manage`): run a screensaver now over the shell (Settings > Preview). `id` NULL or `""` = the configured choice (or a random one). Returns when it has ended: its exit code, -9 = woken by input; `PIN_E_NOENT` none installed, `PIN_E_BUSY` one already runs. |
| `int screensaver_inhibit(uint32_t on)` | Shell: 1 = no idle screensaver while you work (downloads, installs, video); 0 = allowed again. Also cleared when the shell exits. |

### suspend to disk (rc7)

Shapes from the console's `docs/suspend-design.md` (section 6):
`suspend_mode`, `suspend_write`, `suspend_thumb`, `suspend_done`,
`suspend_read`, `suspend_info` (any app), and for shells (`apps.manage`)
`app_suspend_list`, `app_resume_id`, `app_suspend_delete`,
`app_suspend_import`; events `PIN_EV_SUSPEND_SAVE` (39) and
`PIN_EV_RESTORED` (40), `PIN_LAUNCH_RESUME` (5), `PIN_BO_VOLATILE`. See
`pin_abi.h` for each entry. Not implemented by the kernel yet
(`PIN_E_NOSYS`).

### remote tools (system, rc5)

The LAN service PC tools use (`pinctl`, TCP 7800,
[remote-tools.md](remote-tools.md)). Off by default; the setting is kept in
`system/remote.json`. While it is on, a 6-digit pairing code is always ready.

| Entry | Meaning |
|---|---|
| `int remote_status(struct pin_remote_status *out)` | 0, or `PIN_E_NOSYS` when the kernel has no remote service. Set `out->size` first. |
| `int remote_set_enabled(uint32_t on)` | Switch it on/off (persisted). |
| `int remote_client(uint32_t i, struct pin_remote_client *out)` | Paired PC `i`; `PIN_E_NOENT` past the end. |
| `int remote_revoke(const char *id)` | Drop a paired PC (its token); `PIN_E_NOENT` if unknown. |

`struct pin_remote_status` (64 bytes): `size`, `flags`
(`PIN_REMOTE_ENABLED`, `PIN_REMOTE_LISTENING`), `port`, `n_paired`,
`code_expires_s`, `pairing_code[8]` ("" when off), `ipv4[4]`.
`struct pin_remote_client` (120 bytes): `id[24]`, `name[64]`,
`paired_unix_s`, `last_seen_unix_s` (0 = not since boot).

### overlay tab (rc3)

| Entry | Perm | Meaning |
|---|---|---|
| `int overlay_set(const char *title, const struct pin_overlay_item *items, uint32_t count)` | - | Replace the app's overlay tab (copied, strings included); `count` 0 removes it. At most `PIN_OVERLAY_MAX_ITEMS` (32). |
| `int overlay_update(const struct pin_overlay_item *item)` | - | Change one item, matched by `id`. |
| `int overlay_slot_image(uint32_t item_id, uint32_t slot, const void *xrgb8888, uint32_t w, uint32_t h, uint32_t stride)` | - | Thumbnail of a save-state slot (copied, scaled to fit 320x180); NULL clears it. |

`struct pin_overlay_item` (56 bytes): `id` (1..65535), `kind`
(`PIN_OVI_BUTTON` 1, `TOGGLE` 2, `CHOICE` 3, `SLIDER` 4, `INFO` 5, `SLOTS` 6,
`HEADER` 7), `flags` (`PIN_OVF_DISABLED`, `HIDDEN`, `RESUMES`, `CONFIRM`),
`value`, `min`, `max`, `step`, `label`, `text`. While the overlay is open a
blocked present/vsync returns early when an overlay event is queued.
Guide: [making-an-engine.md](making-an-engine.md#the-overlay-tab).

### Engines (rc3)

`struct pin_engine_launch` (88 bytes), from `pin_boot.engine`: `size`,
`format_api`, `format`, `game_id`, `game_version`, `content_count`,
`content` (paths relative to `PIN_ROOT_GAME`, main first), `manifest_json`,
`manifest_len`, `flags`. The default engine per format comes from the card
file `pinstant/system/engines.json` (`{"defaults": {"<format>": "<engine
id>"}}`); otherwise the installed engine with the smallest id that
provides the format.

## v1 kernel limits (as built)

| Area | Limit |
|---|---|
| Image | linked at 0, loaded at a 2 MB aligned base |
| Entry stack | 256 KB kernel stack; libpin switches to the game's own stack at once |
| Heap | from `mem_region(PIN_MEM_HEAP)` |
| CPU | one core (`cpu_count` = 1) |
| Display | `max_planes` = 1, XRGB8888/ARGB8888, HVS-scaled |
| GPU | `gpu_submit_cl` synchronous; TFU and CSD return `PIN_E_NOSYS` |
| Audio | one stream, resampled to 48 kHz stereo HDMI (`USE_AUDIO` builds) |
| Pads | 4 slots (`USE_PADS` builds) |
| Network | `net_*` wired in `USE_NET` builds (the default); `PIN_E_NOSYS` without |
| Isolation | none (EL2); permissions checked at the ABI only |

## Struct sizes

| Struct | Bytes |
|---|---|
| `pin_elf_note_desc` | 32 |
| `pin_boot` | 128 |
| `pin_sys_info` | 144 |
| `pin_mem_region` | 24 |
| `pin_bo` | 32 |
| `pin_v3d_submit_cl` / `_tfu` / `_csd` | 72 / 80 / 88 |
| `pin_display_info` | 72 |
| `pin_plane` | 56 |
| `pin_event` | 24 |
| `pin_stat` | 24 |
| `pin_dirent` | 280 |
| `pin_fs_info` | 24 |
| `pin_audio_config` | 16 |
| `pin_card_info` | 256 |
| `pin_app_entry` | 104 |
| `pin_net_info` | 112 (64 before rc6; size-versioned) |
| `pin_engine_launch` | 88 |
| `pin_overlay_item` | 56 |
| `pin_pad_state` | 32 |
| `pin_remote_status` | 64 |
| `pin_remote_client` | 120 |
| `pin_suspend_info` / `pin_suspend_entry` | 48 / 128 |
| `pin_storage_device` / `pin_app_usage` / `pin_job_status` | 96 / 56 / 144 |
| `pin_aac_info` / `pin_aac_frame` | 16 / 16 |
| `pin_audio_fmt` / `pin_voice_cfg` / `pin_stream_cfg` / `pin_voice_state` | 16 / 48 / 96 / 32 |
| `pin_media_info` / `pin_media_status` / `pin_media_cmd` | 320 / 400 / 24 |
| `pin_abi` | 16 + 8 x 98 = 800 |
