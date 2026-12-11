# Architecture

How a Pinstant game is built, loaded and run, and how it shares the machine
with the kernel and the dashboard.

## Kernel and game

Pinstant is a bare-metal console OS for the Raspberry Pi 400. There is no
Linux. The kernel owns the hardware drivers (USB, SD card, HVS display, V3D
GPU, network) and exposes one thin, versioned function table to the running
program: `struct pin_abi` in
[`include/pinstant/pin_abi.h`](../include/pinstant/pin_abi.h).

Everything above that table is SDK code linked **statically into the game**:
libc, libm, libpin (entry, input, saves, 2D), pgl (OpenGL 1.1 on the GPU),
and for shells libpinsys. A new SDK release therefore never changes a game
that is already built. Only `pin_abi.h` is a contract with the kernel.

| Layer | Where | Licence |
|---|---|---|
| Your game | `src/` of your project | yours |
| libpinsys (shells; its HTTP engine also under libpinhttp) | `runtime/libpinsys` | MIT |
| libpinhttp (HTTP + verified HTTPS) | `runtime/libpinhttp`, `runtime/mbedtls` | MIT; mbedTLS Apache-2.0 OR GPL-2.0-or-later; roots MPL-2.0 |
| pgl (GL 1.1 subset) + V3D back-end | `runtime/pgl`, `runtime/v3d` | MIT |
| libpin (crt0, input, saves, 2D, C++ runtime) | `runtime/libpin` | MIT |
| libc, libm | `runtime/libc`, `runtime/libm` | MIT |
| **kernel ABI** (`struct pin_abi`) | `include/pinstant/pin_abi.h` | MIT |
| Kernel and drivers | console firmware, not in the SDK | |

Only one program runs at a time: either a game or the shell (the
dashboard). See [making-a-shell.md](making-a-shell.md) for shells.

## The game image

`game.elf` is an AArch64 ELF64 **static PIE**:

- `ET_DYN`, linked at address 0 by `ldscripts/pinstant.ld`.
- No `PT_INTERP`, no `DT_NEEDED`, no PLT, no TLS.
- Only `R_AARCH64_RELATIVE` dynamic relocations (`--pack-dyn-relocs=none`).
- One `PT_NOTE` with a `Pinstant` note (`.note.pinstant`, built from
  `runtime/libpin/pin_note.c`): ABI major, `sizeof(struct pin_abi)` the game
  needs, the stack size and the SDK version.

`pin build` links it and `pin check` verifies all of the above.

## Boot flow

1. The kernel loads the `PT_LOAD` segments at a 2 MB aligned base, zero-fills
   BSS, applies the `R_AARCH64_RELATIVE` relocations, cleans the D-cache and
   invalidates the I-cache.
2. It calls the entry point `void _pin_start(const struct pin_boot *boot)`
   on a kernel stack (the as-built v1 kernel uses 256 KB; the header promises
   at least 64 KB). FP/SIMD are enabled, the MMU and caches are on.
3. `crt0.S` saves the kernel stack pointer and switches to the game's own
   stack: a `.bss` array of `stack_size` bytes from `pin.json`.
4. `__pin_start_c` checks `boot->magic`, then calls
   `boot->get_abi(PIN_ABI_MAJOR, sizeof(struct pin_abi))`. If the kernel does
   not serve that major, it returns to the kernel with code -4.
5. It sets up the heap from `mem_region(PIN_MEM_HEAP)` (libc `malloc` runs on
   it). With no heap region the game exits with code 3.
6. It routes `printf`/`stdout` to the kernel log and `exit()` to `pin_exit`.
7. It runs the C/C++ constructors in `.init_array`.
8. It calls `pin_main(argc, argv)`. `argv[0]` is the game id when the
   launcher passed no arguments.
9. When `pin_main` returns, or you call `pin_exit(code)` or `exit(code)`,
   libpin runs `atexit`/`__cxa_atexit` handlers (newest first), then
   `.fini_array`, flushes `stdout`, and calls `sys_exit(code)`.

After `sys_exit` the kernel resets the GPU, display and input state it owns,
frees the game's memory and starts the shell again. There is no reboot.

## Memory model

- The game image and its heap lie in one 4 GB window, in practice within
  2 GB of each other, so old code that stores pointer differences in 32-bit
  integers still works.
- The heap is one big cached read-write region. `malloc`, `calloc`,
  `realloc`, `free` and C++ `new`/`delete` all use it.
  `libc_heap_used()` and `libc_heap_size()` report usage.
- The stack is fixed at link time (`build.stack_size`, default 1 MB).
  There is no guard page.
- One core, one thread. There are no threads and no interrupts for the game.
- GPU memory is separate: buffer objects (BOs) from a GPU pool. See below.

## Libraries

| Library | Header | What it gives you |
|---|---|---|
| libpin | `<pinstant/pin.h>` (pulls in input, save, gfx) | `pin_main` entry, logging, time, exit, input, saves, 2D framebuffer, C++ runtime |
| libc | `<stdio.h>`, `<stdlib.h>`, `<string.h>`, ... | A small freestanding libc. Files go through the ABI ([files-and-saves.md](files-and-saves.md)). |
| libm | `<math.h>` | C99 in double and float (no `long double`): trig, hyperbolic, `exp`/`exp2`/`expm1`, `log`/`log2`/`log10`/`log1p`, `pow`, `cbrt`, `hypot`, `frexp`/`ldexp`/`scalbn`/`modf`, exact `fmod`/`remainder`, rounding; `sqrt`, `floor`, ... inline too. |
| pgl | `<GL/gl.h>`, `<pgl/pgl.h>` | OpenGL 1.1 subset on the V3D GPU ([graphics-pgl.md](graphics-pgl.md)). `"libs": ["pgl"]` |
| libpinsys | `<pinstant/pinsys.h>` | Marketplace, installs, deltas, sign-in, save sync (shells). `"libs": ["pinsys"]` |
| libpinhttp | `<pinstant/pin_http.h>` | Pollable HTTP/1.1 + verified HTTPS (TLS 1.2/1.3, mbedTLS) for apps and games ([https.md](https.md)). `"libs": ["pinhttp"]` |
| C++ subset | `include/c++/` | `<array>`, `<algorithm>`, `<utility>`, `<type_traits>`, `<new>`, `<initializer_list>`, C wrappers |
| Rust crates | `rust/` | `pinstant-sys`, `pinstant`, `pinstant-gl` ([rust.md](rust.md)) |

## GPU model

The GPU interface is shaped like Linux's DRM v3d uAPI, so Mesa could later
sit on top of it through a thin shim.

- **Buffer objects.** `gpu_bo_create(size, flags, &bo)` returns a handle, a
  CPU mapping (`bo.map`) and a 32-bit GPU virtual address (`bo.offset`, "the
  offset" in DRM terms). Sizes round up to 4 KB. One GPU address space per
  game.
- **CPU mappings are non-cacheable by default.** Sequential writes are
  fine. Reads from a BO are slow: do not read GPU memory back in
  hot loops. `PIN_BO_CACHED` asks for a cacheable mapping; then you must call
  `mem_cache_clean` before the GPU or HVS reads it. Check `bo.flags` for what
  the kernel actually granted.
- **Jobs.** `gpu_submit_cl` takes a bin and render control list (as
  `drm_v3d_submit_cl`) and returns a 64-bit fence. `gpu_wait(fence, timeout)`
  waits for it. In the v1 kernel `submit_cl` is **synchronous**. TFU and CSD
  jobs return `PIN_E_NOSYS` for now.
- **Scanout.** The display controller (HVS) needs bus addresses below 1 GB,
  so anything you show must live in a BO created with `PIN_BO_SCANOUT`.
- **Display.** `display_commit(planes, count, flags)` replaces the whole set
  of HVS planes atomically at the next vblank. Each plane shows a rectangle of
  a BO, scaled by the HVS to a screen rectangle (`dst_w = dst_h = 0` means fit
  the screen and keep the aspect). The v1 kernel supports **one plane**
  (`max_planes = 1`, XRGB8888/ARGB8888). The system overlay uses its own
  plane above yours.

pgl and `pin_fb` do all of this for you. You only touch the GPU calls if you
write your own renderer.

## File system roots

Each game sees two folders. Paths are relative to a root.

| Root | Folder on the card | Access |
|---|---|---|
| `PIN_ROOT_GAME` | `/pinstant/games/<id>/` (the installed package) | read-only |
| `PIN_ROOT_SAVE` | `/pinstant/saves/<id>/` | read-write, synced to the cloud |

Shells can get more roots with permissions (`PIN_ROOT_CARD`, `PIN_ROOT_APPS`,
`PIN_ROOT_SAVES`). Details: [files-and-saves.md](files-and-saves.md).

## Lifecycle

The OS owns the **Home** key (HID 0x4A). It is never delivered to apps.
Home opens the system overlay, which the kernel draws on its own HVS plane
above the game. From the overlay the player can Resume, Quit the game, or
Suspend it (go to the dashboard with the game frozen in RAM).

v1 pausing is cooperative. The kernel tells the game what is happening with
events, delivered through `event_poll` like key events:

| Event | `value` | What it means | What the game should do |
|---|---|---|---|
| `PIN_EV_PAUSED` (34) | | The overlay opened. Input now goes to the overlay. **Your next present or vsync call blocks** until the game is resumed, suspended or quit. | Stop game time. Mute audio. Release held keys. |
| `PIN_EV_RESUMED` (35) | microseconds spent paused or suspended | The overlay closed, or the game came back from suspend. | Resync timers (subtract the paused time). |
| `PIN_EV_QUIT_REQUEST` (32) | grace period in ms (e.g. 5000) | The player chose Quit. | Save, then exit within the grace period. After it the kernel force-quits. |
| `PIN_EV_SUSPENDING` (36) | | The game is about to be frozen in RAM. | Flush saves **now**. The game may never resume (reboot, or quit from the dashboard). |
| `PIN_EV_CARD_REMOVED` (33) | | The SD card was removed. Files are gone (`PIN_E_GONE`). | Exit. |
| `PIN_EV_SESSION_FIRST`..`LAST` (64..79) | | Reserved for multiplayer sessions and invites (later). | Ignore. |

libpin helps: `pin_input_update()` sets `pin_quit_requested()` on QUIT_REQUEST
and CARD_REMOVED, and `pin_paused()` between PAUSED and RESUMED (it also
clears held keys on PAUSED). See [input.md](input.md).

### When a game stops responding (the app watcher)

The kernel watches the program in front for progress: any present, vsync,
event poll, yield or sleep counts. A 10 Hz timer tick (negligible cost: it
compares two numbers) notices when there has been none for too long:

| Program | No progress for | Then |
|---|---|---|
| Game, full-screen app, modal app | 5 s (10 s while inside a kernel call) | Stopped where it is; the kernel asks "<Game> stopped responding": **Wait** (10 s more, then asked again) or **Close**. No answer in 30 s = Close. |
| Microapp | 1.5 s | Closed without asking. |
| Screensaver | 2 s | Closed without asking. |
| Anything past its `QUIT_REQUEST` grace period | - | Force-closed. |

Close tears the program down like a force-quit (exit code -10; the shell
sees `PIN_LAUNCH_APP_CRASHED`), writes a crash report (app, version, where it
was stopped, the last log lines) to `system/logs/app-hang.log` plus one line
in `app-hangs.log`, and brings the dashboard back - no console reset. The
hardware watchdog (15 s) remains for hangs of the kernel itself.

Long work without frames (loading a level, decompressing) must say so first:
`pin_loading(ms)` (ABI rc9 `sys_loading`; Rust `pinstant::lifecycle::loading`)
allows up to `ms` (at most 30 s) without progress; call it again for more and
`pin_loading(0)` when done. Better still, present a loading screen now and
then.

### Asking to quit or to be suspended

A game or full-screen app can ask for what the player could choose in the
overlay, e.g. from its own pause menu (ABI rc9: `sys_request_quit`,
`sys_request_suspend`; libpin `pin_lifecycle.h`; Rust `pinstant::lifecycle`):

| Call | Accepted: what follows | Typical use |
|---|---|---|
| `pin_request_quit()` | `PIN_EV_QUIT_REQUEST` (value = grace ms), exactly as the overlay's Quit: save, then return from `pin_main`. The dashboard is back as soon as you exit; after the grace period you are force-quit. A modal app or microapp closes at once (as with Home). | "Save & quit" |
| `pin_request_suspend()` | `PIN_EV_SUSPENDING` at your next pause point, exactly as the overlay's Suspend: save, finish the frame; the console freezes you, writes the snapshot to the game card and shows the dashboard. `PIN_EV_RESUMED` (value = time away) when the player resumes you, also after a reboot. | "Save & return to dashboard" |

Because the answer is the same event, one save path serves both: libpin's
`pin_save_requested()` is 1 on the frame QUIT_REQUEST or SUSPENDING arrives.
`pin_can_request_quit()` / `pin_can_request_suspend()` ask without doing
anything (`PIN_REQUEST_CHECK`), for greying out a menu item.

The console may refuse; the call then returns:

| Code | When |
|---|---|
| `PIN_E_NOTSUP` (-23) | Suspend: anything but a game or full-screen app (modal apps, microapps, screensavers, shells). Quit: shells and background microapps (they just `sys_exit`). |
| `PIN_E_ACCES` | Suspend: the game opted out (`"suspend": "none"` in the manifest, or `suspend_mode(PIN_SUSPEND_NONE)`). It can still be suspended in RAM from the overlay. |
| `PIN_E_NOSPC` | Suspend: no game card, or the snapshot would not fit the suspend space (at most 10% of the card's free space; older snapshots are removed first). A cloud quota never refuses: the upload is skipped. |
| `PIN_E_BUSY` | A quit or suspend is already under way, or the overlay is open (the player's own choice wins). A second `pin_request_quit()` returns 0 and changes nothing. |
| `PIN_E_AGAIN` | Suspend: no key or button press in the last 30 s. A suspend has to follow the player's action, so a program can't push the player out on its own (for example right after every resume). |
| `PIN_E_NOSYS` | Suspend on a kernel before rc9. `pin_request_quit()` still works there: libpin raises `pin_quit_requested()` itself. |

Neither call can hold the player up: grace periods and force-quit stay as
they are, Home keeps working, and a quit under way can't be turned into a
suspend. Plain `sys_exit` / returning from `pin_main` still ends a program
at once (use it when the game itself decides to end, after saving).

### Suspend and the shell

Suspend keeps the game's memory, GPU buffers and display state in RAM and
starts the shell in a separate region. One game can be suspended in RAM at a
time. The frozen game is also written to the game card
(`/pinstant/suspend/<id>/`, one snapshot per game, same kernel build), so it
can be resumed after a reboot or after another game ran; a manifest with
`"suspend": "none"` keeps it in RAM only. The shell sees it with
`launch_reason = PIN_LAUNCH_APP_SUSPENDED` and uses:

- `app_suspended(id)`: is a game suspended, and which one.
- `app_resume()`: unload the shell and resume the game (sends `RESUMED`).
- `app_quit_suspended(grace_ms)`: resume it with `QUIT_REQUEST` and wait;
  returns its exit code.

### Launch reasons

`struct pin_boot.launch_reason` tells a program why it was started. Games
normally see `PIN_LAUNCH_NORMAL`. Shells see the others:

| Value | Meaning |
|---|---|
| `PIN_LAUNCH_NORMAL` (0) | Started from the shell or at boot. |
| `PIN_LAUNCH_APP_EXITED` (1) | Shell restarted after an app it launched ended. `last_app_id`, `last_exit_code` say which and how. |
| `PIN_LAUNCH_APP_CRASHED` (2) | As above, but the app ended by a fault or timeout (`last_exit_code < 0`). |
| `PIN_LAUNCH_RECOVERY` (3) | Built-in shell forced (Esc held at boot, or repeated shell crashes). |
| `PIN_LAUNCH_APP_SUSPENDED` (4) | Shell started while `last_app_id` stays suspended in RAM. |

### What the Quake port does

[`ports/quake/src/pin_glue.c`](../ports/quake/src/pin_glue.c) is a compact
example. It drains events with `pin_input_poll()` once per host frame:

| Event | Quake port |
|---|---|
| `PAUSED` | `Key_ClearStates()` so the player stops moving. There is no sound to mute. Its next `pgl_swap()` blocks until resumed. |
| `RESUMED` | Adds `value` to a paused-time counter; `plat_time()` subtracts it, so game time does not jump. |
| `SUSPENDING` | `Host_WriteConfiguration()` (writes `id1/config.cfg` to the save folder). |
| `QUIT_REQUEST` | `Host_Shutdown()` (writes the config), then `pin_exit(0)`. |
| `CARD_REMOVED` | Same as QUIT_REQUEST. |
| Home key | Never arrives (the OS owns it). |

## Permissions and isolation

Shells can ask for permissions in their manifest (`storage.all`,
`apps.manage`, `net`, `saves.all`, `system`); apps (`"type": "app"`) for
`net` and `input.inject`; engines for `net`; games for none. Calls without
the permission return `PIN_E_ACCES`.

Be clear about the limits of v1: **permissions are checked at the ABI, not
enforced by hardware.** Everything runs at EL2 in one address space, so a
malicious program could still touch hardware directly. Real isolation (apps
at EL0 with their own page tables, ABI via SVC) is a later kernel milestone.
Write games that use only the ABI: later kernels will enforce it.

## See also

- [abi-reference.md](abi-reference.md): every table entry.
- [graphics-pgl.md](graphics-pgl.md), [input.md](input.md),
  [files-and-saves.md](files-and-saves.md).
