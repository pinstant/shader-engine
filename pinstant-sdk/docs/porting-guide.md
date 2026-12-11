# Porting an existing C engine

This guide uses the Quake port in [`ports/quake`](../ports/quake) as a worked
example. Quake (GLQuake renderer) builds as a Pinstant package with about 650
lines of platform code (much of it adapted from id's own null drivers) and a handful of small `#ifdef PI400` changes.

## What the platform gives you

- One core, one thread, no interrupts, no processes. A single main loop.
- A freestanding C library: `stdio` files (mapped to the game and save
  folders), `malloc`, strings, `qsort`, `setjmp`/`longjmp`, `time`/`clock`,
  libm. See [architecture.md](architecture.md#libraries).
- OpenGL 1.1 immediate mode on the GPU through pgl
  ([graphics-pgl.md](graphics-pgl.md)), or a CPU framebuffer (`pin_fb`).
- Keyboard events with HID codes ([input.md](input.md)).
- No sound yet (audio calls return `PIN_E_NOSYS` on the v1 kernel), no
  network for games, no mouse or pads yet.

## Step by step

### 1. Pick the platform files to replace

Most engines have a small set of OS-specific files. Replace them; keep the
rest as is. Quake's:

| Original | Pinstant version | What it does |
|---|---|---|
| `sys_linux.c` / `sys_null.c` | `src/sys_pi.c` | files (through libc), errors, time, the main loop |
| `gl_vidlinux.c` | `src/gl_vidpi.c` | GL "window": `pgl_init` at start, `pgl_swap` in `GL_EndRendering` |
| `in_*.c` | `src/in_pi.c` | input driver (empty: keys come through `Sys_SendKeyEvents`) |
| `snd_*.c`, `cd_*.c` | `snd_null.c`, `cd_null.c` | no sound, no CD audio |
| `net_udp.c` etc. | `net_loop.c`, `net_none.c` | single player only |
| (new) | `src/pi_platform.h`, `src/pin_glue.c` | the small interface to the SDK, and `pin_main` |

A thin interface like `pi_platform.h` (time, print, next key event, frame
hook, quit, error, render size) keeps SDK calls in one file. That makes the
engine code easy to diff against upstream.

### 2. Entry point and main loop

Implement `int pin_main(int argc, char **argv)` and call the engine's main
from it. The engine's endless loop is fine: exit by calling `pin_exit(code)`
(or `exit`). Call `pin_yield()` (or `pin_input_update()`) once per frame so
the kernel can do housekeeping. Quake does this in `plat_frame()`.

`argv[0]` is the game id. Extra launcher arguments follow it.

### 3. Graphics

- GL 1.1 engines: link pgl (`"libs": ["pgl"]`), call `pgl_init(w, h)` where the
  engine creates its window and `pgl_swap()` where it swaps buffers. Check the
  supported subset in [graphics-pgl.md](graphics-pgl.md#what-is-supported).
  Points and lines draw nothing; fog and scissor are ignored.
- Software renderers: draw into `pin_fb.pixels` (XRGB8888) and call
  `pin_fb_present`. Convert palettes yourself.
- Pick a render size and let the HVS scale it. Quake renders 1280x720.

### 4. Input

Map HID usages to the engine's key codes. Quake's `hid_to_quake()` in
`pin_glue.c` is a complete table. Ignore `KEY_DOWN` events with `value > 0` if
the engine does its own repeat. The Home key never arrives.

### 5. Files

Usually nothing to do. The libc overlay
([files-and-saves.md](files-and-saves.md#libc-file-streams)) reads from the
save folder first, then the install folder, and writes to the save folder.
Quake opens `./id1/pak0.pak` (found in the install folder) and writes
`id1/config.cfg` and savegames (they land in the save folder).

- Ship data with `build.data`:
  `"data": [{"from": "data/id1", "to": "id1"}]`.
- Make sure the engine `fclose`s files it writes. Writes become visible
  (atomically) at `fclose`.
- POSIX `open`/`read`/`write` file descriptors do not exist. Use `stdio`.
  Quake's `console.c` log append was switched to `stdio` under `#ifdef PI400`.
- In-memory files: `ramfs_add()`. Quake adds an `autoexec.cfg` with extra key
  bindings this way.

### 6. Memory and stack

- `malloc` works on a large heap. Engines that want one big block can
  allocate it at start (Quake takes a 96 MB hunk with `malloc`).
- Set `build.stack_size` to what the engine needs (Quake: 1 MB). There is no
  guard page, so a stack overflow corrupts memory silently.

### 7. Lifecycle

Handle `QUIT_REQUEST`, `SUSPENDING`, `PAUSED`, `RESUMED` and `CARD_REMOVED`
([architecture.md](architecture.md#lifecycle)). At minimum: save on
`SUSPENDING`, save and exit on `QUIT_REQUEST`, and subtract paused time from
the engine clock on `RESUMED`. See the table of what Quake does there.

### 8. Compiler flags

Old C code often needs relaxed flags. Quake uses:

| Flag | Why |
|---|---|
| `-fcommon` | Old code defines the same global in several files (tentative definitions). Modern clang defaults to `-fno-common`, which gives duplicate symbol errors. |
| `-fno-strict-aliasing` | Type-punning through pointers. |
| `-fwrapv` | Code that relies on signed overflow wrapping. |
| `-w` | Silence thousands of warnings in 1990s code (only for third-party code you do not plan to fix). |

Defines go in `build.defines` (Quake: `GLQUAKE`, `PI400`, `QUAKE_HUD=0`).
`PINSTANT=1` and `PIN_GAME_ID="<id>"` are always defined.

### 9. Fix engine bugs the platform exposes

Expect a few real fixes. In Quake, `gl_draw.c` re-uploaded every named
texture on each map load, so GPU memory grew without bound; the port caches
textures by name and checksum. `sbar.c` always redraws the status bar because
pgl clears every frame.

Mark every change with `#ifdef` (Quake uses `PI400`) and a short comment, so
it is easy to review and to merge upstream fixes.

### 10. Package, art, licence

- Art: `pin art` for placeholders, then real art ([packaging.md](packaging.md#art)).
- Licence: set `manifest.license`, add licence files with `build.licenses`,
  and for GPL code add a source link ([publishing.md](publishing.md#licences)).

## Checklist

- [ ] `pin doctor` is OK.
- [ ] Platform files replaced; engine code changes marked with `#ifdef`.
- [ ] `pin_main` calls the engine; `pin_yield()` or `pin_input_update()` every frame.
- [ ] Graphics through pgl or `pin_fb`; render size chosen.
- [ ] Keys mapped from HID usages; nothing bound to Home.
- [ ] Data shipped with `build.data`; written files are `fclose`d.
- [ ] Lifecycle events handled (save on SUSPENDING and QUIT_REQUEST, pause time).
- [ ] `stack_size` set; big allocations checked for NULL.
- [ ] `pin build` passes `pin check`; `pin package` passes art and manifest checks.
- [ ] Tested on hardware: start, play, quit from the overlay, suspend and resume.
- [ ] Licences recorded; source link for GPL code; `version` bumped for each upload.

## Common pitfalls

| Pitfall | What to do |
|---|---|
| Threads (`pthread`, worker threads) | Not available. Run the work in the main loop, or split it over frames. |
| C++ exceptions and RTTI | Not available (`-fno-exceptions -fno-rtti`). `dynamic_cast` and `typeid` do not compile; `throw` does not compile. |
| Dynamic linking, `dlopen`, plugins | Not available. Link everything statically. `pin check` rejects `DT_NEEDED` and PLT relocations. |
| Thread-local storage | Not supported. Make `__thread` / `thread_local` variables plain globals. |
| Reading GPU memory | BOs are non-cacheable: CPU reads are very slow. Keep CPU copies. |
| `assert` | `assert()` compiles to nothing in the SDK libc. Use your own check that logs and calls `pin_panic`. |
| `stdin`, `getenv`, `system` | `stdin` is empty, `getenv` returns NULL, `system` returns -1. |
| POSIX file APIs (`open`, `stat`, `opendir`, `mmap`) | Not available (`mkdir`, `access`, `unlink`, `rename` are). Use `stdio`, `pin_save_*`, or the `fs_*` ABI calls. |
| Writing to the install folder | Fails. Writes go to the save folder through the overlay. |
| Busy-wait timing loops | Use `pin_time_us()` and present at vsync. Remember the game can be paused. |
| Expecting sound | The v1 kernel has no audio. Make sure the engine runs with sound off. |
| Absolute paths like `/usr/share/game` | Use relative paths; the overlay strips a leading `/`. |
| Huge `.bss` arrays | They count against the game region like heap. Prefer `malloc` and check the result. |
| `-fno-common` link errors | Add `-fcommon` to `cflags`. |
| Relocations other than `R_AARCH64_RELATIVE` | Usually from assembly or odd code models. `pin check` names the type. Build everything with the SDK flags (`-fPIE`). |
