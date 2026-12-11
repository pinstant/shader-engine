# Files and saves

A game can read its own install folder and read and write its save folder.
Nothing else. The save folder is synced to the cloud when the player is
signed in.

## The two roots

| Root | Folder on the card | Access | Use for |
|---|---|---|---|
| `PIN_ROOT_GAME` | `/pinstant/games/<id>/` | read-only | the files of your package (data, levels, music) |
| `PIN_ROOT_SAVE` | `/pinstant/saves/<id>/` | read-write | save games, settings, high scores |

The install folder is replaced on every update. Never try to write there; it
returns `PIN_E_ACCES`.

## Path rules

The kernel checks every path:

- Relative to the root, `/` separated, UTF-8.
- No leading `/`, no `.` or `..` components, at most 255 bytes. Anything else
  gives `PIN_E_ACCES`.
- `""` names the root folder itself (open it with `PIN_O_DIRECTORY` to list it).
- Names are case-insensitive (the card is FAT) but case-preserving.

libc and libpin are a bit more forgiving: they strip `./` and leading or
repeated `/` before calling the kernel.

## Write atomically

A crash or a pulled card must never leave a half-written save. Write the whole
file under a temporary name, sync it, then rename it over the old file. The
SDK helpers and libc `fopen("w")` do this for you, using the suffix
`.pin-tmp`:

1. write `<name>.pin-tmp`
2. `fs_sync`
3. `fs_rename` over `<name>` (atomic)

If anything fails, the temp file is removed and the old file stays. Files
ending in `.pin-tmp` are skipped by `pin_save_list`, by packaging and by
cloud sync.

## libpin save helpers (`<pinstant/pin_save.h>`)

| Function | Meaning |
|---|---|
| `int pin_save_write(const char *path, const void *data, size_t len)` | Write a whole file atomically. Creates parent folders. Returns 0 or `PIN_E_*`. |
| `int64_t pin_save_read(const char *path, void *buf, size_t cap)` | Read up to `cap` bytes. Returns the file size (may be more than `cap`) or `PIN_E_*`. |
| `void *pin_save_load(const char *path, size_t *len)` | Read the whole file into `malloc`'d memory with a NUL byte added. NULL if missing. Free it with `free`. |
| `int pin_save_exists(const char *path)` | 1 if it exists. |
| `int pin_save_delete(const char *path)` | Remove a file or empty folder. |
| `int pin_save_list(const char *dir, fn, ctx)` | Call `fn(name, size, is_dir, ctx)` for each entry of `dir` (`""` = top). Returns the count or `PIN_E_*`. |
| `int64_t pin_save_free_bytes(void)` | Bytes the game may still write to its save folder. |
| `void *pin_game_load(const char *path, size_t *len)` | Like `pin_save_load`, but from the read-only install folder. |

```c
struct save { uint32_t magic, version; int32_t level, score; };

struct save s = { 0x31564153u, 1, level, score };
if (pin_save_write("slot1.sav", &s, sizeof s) < 0) show_error();

struct save in;
if (pin_save_read("slot1.sav", &in, sizeof in) == sizeof in && in.magic == 0x31564153u) { /* ... */ }
```

See `samples/saves` for a complete example.

## libc FILE streams

The SDK libc (`runtime/libc/file.c`) maps `stdio` onto the two roots, so
ported code that uses `fopen` mostly just works.

| Path you pass | Goes to |
|---|---|
| `save:x`, `save:/x`, `/save/x` | the save folder only (read-write) |
| `game:x`, `game:/x`, `/game/x` | the install folder only (read-only; writing gives `EACCES`) |
| anything else (`x`, `./x`, `/x`) | an **overlay** of both |

The overlay works like this:

- **Reads** look in the save folder first, then in the install folder.
- **Writes, renames, removes and `mkdir`** go to the save folder. Parent
  folders are created on demand.
- `fopen(path, "a")` or `"r+"` on a file that so far exists only in the
  install folder first copies it into the save folder, then opens that copy.

So a port that writes `id1/config.cfg` next to its data just works: the file
lands in `saves/<id>/id1/config.cfg`, and later reads find it there first.

Atomic writes: `fopen(..., "w")` (and `"w+"`) writes `<name>.pin-tmp`;
`fclose()` syncs it and renames it over `<name>`. If a write failed, `fclose`
removes the temp file and keeps the old one. **Always `fclose` files you
write**, or nothing is saved. Files opened with `"a"` or `"r+"` are written in
place and synced at `fclose`.

Other functions: `fread`, `fwrite`, `fseek`, `ftell`, `fgetc`, `fgets`,
`fputc`, `fputs`, `fprintf`, `fscanf`/`vfscanf`, `ungetc`, `feof`, `ferror`, `fflush`,
`remove`/`unlink`, `rename`, `mkdir` (`<sys/stat.h>`), `access`
(`<unistd.h>`). `stdout` and `stderr` go to the kernel log; `stdin` is
empty. There is no `opendir`; use `pin_save_list` or `fs_open` with
`PIN_O_DIRECTORY`.

`pin_file_same_path(a, b)` compares the resolved namespace and normalized
case-insensitive path recorded when two streams were opened. This distinguishes
the save copy from the installed copy of the same filename. It is path identity,
not an inode or replacement detector; do not use it across renames/replacements
of open files. Standard streams never compare equal through this helper.
FILE operations remain main-context-only; worker ports must dispatch them to
main, including variadic scans. `pin_thread_libc_init` alone does not make stdio
worker-safe.

### In-memory files

`ramfs_add(name, data, size)` registers a read-only in-memory file (up to 32,
names up to 127 bytes). An overlay-path `fopen(name, "r")` and `access` find
it before the card. The Quake port uses this to add an `autoexec.cfg`
without shipping a file. `ramfs_size(name)` returns its size or -1.

## Raw ABI calls

For full control use the `fs_*` calls from
[abi-reference.md](abi-reference.md#fs) with `PIN_ROOT_GAME` or
`PIN_ROOT_SAVE`. Follow the same atomic write pattern.

## Cloud save sync

When the player is signed in, the console syncs each game's save folder with
the marketplace server (PLATFORM_PLAN.md section 8). The game does nothing
special. The shell runs the sync through libpinsys (`pinsys_sync_saves`);
the plan schedules it at game exit, at boot and every few minutes on the
dashboard.

Rules, per file:

| Situation | Result |
|---|---|
| changed only on the console | uploaded |
| changed only on the server | downloaded |
| changed on both | the newer `modified` time wins on both sides; the losing copy is kept locally as `<path>.conflict-<unix time>` (and as a revision on the server) |
| deleted on one side, unchanged on the other | deleted on the other side |

Sync state lives in `.sync.json` in the save folder. It belongs to the
console: do not write or delete it. Files named `.sync.json`, `*.pin-tmp`,
`*.part` and anything containing `.conflict-` are not synced. Neither is
anything in a folder named `.cache` at the top of the save folder: use it for
data that is only worth keeping on this console and can be rebuilt (a graphics
driver's pipeline cache). It is removed with the rest of the save folder when
the program is uninstalled.

The console has no real-time clock. It takes the time from the server when
online, and estimates it when offline (`pin_utc` returns the quality).
`modified` times of offline saves are the best guess the console has.

### Rules for sync-friendly saves

- Write whole files atomically (the helpers do).
- Keep files small (kilobytes, not megabytes) and few. One file per slot.
- Do not rewrite unchanged files: every write is a new cloud revision.
- Put a magic number and a format version in every save, and handle old and
  newer versions.
- Expect `<name>.conflict-<time>` files to appear. Ignore them, or offer them
  to the player.

### What not to put in saves

- Caches, shader binaries, downloaded or generated data you can rebuild.
  Keep them in RAM or regenerate them, or, when rebuilding is slow, put them
  in `.cache/` (above), which is never synced.
- Copies of your game data (it is already in the install folder).
- Logs that grow without limit. Use `pin_log` instead.
- Secrets or anything personal you would not want on a server.

## Space and errors

- `pin_save_free_bytes()` (or `fs_info`) tells you how much you may still
  write. A full card or quota gives `PIN_E_NOSPC`.
- If the card is removed while the game runs, file calls return `PIN_E_GONE`
  and a `PIN_EV_CARD_REMOVED` event arrives. Exit.
