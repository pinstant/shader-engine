# Guide for AI coding agents

Rules for agents that create or port games with the Pinstant SDK. Dense on
purpose. Each rule links to the full doc. Follow them exactly; do not invent
APIs. If a header does not declare it, it does not exist.

## 0. Facts

- Target: Raspberry Pi 400, bare metal, AArch64 Cortex-A72, one core, one
  thread, no OS services. Not Linux, not POSIX.
- Output: `game.elf`, an AArch64 static PIE linked at 0, only
  `R_AARCH64_RELATIVE` relocations, with a `.note.pinstant` note. `pin build`
  makes it; never hand-link.
- Entry: `int pin_main(int argc, char **argv)` (C) or `pinstant::main!(f)`
  (Rust). Never define `main` or `_start`.
- Kernel interface: `include/pinstant/pin_abi.h` only. Everything else is SDK
  code linked into the game.
- ABI v1 is `1.0-rc7`, not frozen. SDK is 1.0.0, MIT. Versioning rules:
  [versioning.md](versioning.md).
- Three program kinds: **game** (native ELF), **engine** (native ELF that
  runs games of a *format*; never shown as a game) and **shell** (a
  dashboard). Plus **engine-run games**: packages with content files and
  `requires.format`, no code. See section 14.

## 1. Commands

```sh
python tools/pin.py doctor                                   # must end "doctor: OK"
python tools/pin.py new com.example.game [dir] --template 2d|3d --lang c|cpp|rust [--title "T"] [--tags a,b]
python tools/pin.py new com.example.game3d [dir] --template 3d --graphics opengl   # 3d only; opengl (pgl) is the default; vulkan (docs/vulkan.md): C/C++ only, needs an OS with the Vulkan GPU interface to the store
python tools/pin.py new com.example.nes [dir] --kind engine --format nes --ext nes [--format-kind system|runtime] [--system-name "NES"]
python tools/pin.py new com.example.romgame [dir] --kind engine-game --format nes --content game.nes
python tools/pin.py build [dir]                              # compile, link, pin check, stage build/pkg/
python tools/pin.py check build/game.elf                     # validate an ELF
python tools/pin.py package [dir]                            # dist/<id>-<version>.tar.zst
python tools/pin.py run [dir] --card E:   |   --to <folder>  # copy package to card inbox / folder
python tools/pin.py art [dir] [--force]                      # placeholder art at exact sizes
python tools/pin.py publish [dir] [--channel release]        # package + upload (pinpub); default: public store, dev channel
python tools/pin.py vendor [dir]                             # copy the SDK into dir/pinstant-sdk
python tools/pin.py sdk [--force]                            # rebuild SDK libraries
```

`pin` = `tools/pin` (sh) or `tools\pin.cmd` (Windows). Add `-v` before the
command to see every compiler call. Details: [getting-started.md](getting-started.md).

On a real console, deploy and debug over the LAN with `pinctl` (`tools/pinctl/pinctl.py`):
`deploy-shell`, `launch`, `logs -f`, `shot`, `key`, `deploy-os --wait`. Rules: [remote-tools.md](remote-tools.md#for-ai-agents).

## 2. pin.json template (C)

```json
{
  "sdk_min": "1.0.0-rc10",
  "manifest": {
    "id": "com.example.game",
    "title": "Game",
    "version": 1,
    "version_name": "1.0.0",
    "creator": { "id": "example", "name": "Example" },
    "category": "Arcade",
    "age_rating": { "system": "PEGI", "value": 3 },
    "description": "One or two sentences. Controls: arrows move, Space jumps.",
    "license": "MIT",
    "links": [],
    "media": {
      "icon": "media/icon.png", "hero": "media/hero.png", "logo": "media/logo.png",
      "card": "media/card.png", "cover": "media/cover.png"
    }
  },
  "build": {
    "sources": ["src/*.c"],
    "include": ["src"],
    "libs": [],
    "defines": [],
    "cflags": ["-Wall"],
    "stack_size": 1048576,
    "data": [],
    "licenses": []
  }
}
```

- Do not write `entry`, `sdk_api`, `abi`, `sdk_version`, `sdk_min`, `sdk_built` or `files`; `pin` adds them.
- `tags`: optional, <= 10, `[a-z0-9-]`; never `emulated` or `native` (derived).
- `libs`: SDK libraries: `"pgl"`, `"pinsys"`, `"pinshell"`, `"pinui"`, `"pinhttp"` (HTTP + verified
  HTTPS, [https.md](https.md)). Unknown names fail.
- `data`: `[{"from": "<project path>", "to": "<package path>"}]`.
- `age_rating.value`: 3, 7, 12, 16 or 18. `id`: reverse-DNS, lowercase, <= 64.
- `permissions`: never for games. Apps (`"type": "app"`) may ask for `"net"` (e.g. with
  `"libs": ["pinhttp"]`) and `"input.inject"`; shells for more. `"type": "shell"` is for shells only.
- Full field list: [getting-started.md](getting-started.md#7-pinjson),
  [packaging.md](packaging.md#manifest-fields).

## 3. C

```c
#include <pinstant/pin.h>          /* libpin: log, time, input, saves, pin_fb */

int pin_main(int argc, char **argv)
{
    struct pin_fb fb;
    if (pin_fb_init(&fb, 640, 360) < 0) pin_panic("no framebuffer");
    while (!pin_quit_requested()) {
        pin_input_update();                         /* exactly once per frame */
        if (pin_key_pressed(PIN_KEY_ESCAPE)) break;
        pin_fb_clear(&fb, PIN_RGB(0, 0, 0));
        pin_fb_present(&fb);                        /* vsync */
    }
    return 0;
}
```

- 3D: `"libs": ["pgl"]`, `#include <GL/gl.h>` and `<pgl/pgl.h>`,
  `pgl_init(w, h)` once, `pgl_swap()` per frame, `pgl_shutdown()` at the end.
  Immediate mode only (`glBegin`/`glEnd`), triangles/quads/polygons only (no
  points or lines), no vertex arrays, no fog, no scissor, no GLU.
  See [graphics-pgl.md](graphics-pgl.md#what-is-supported) before using any
  GL call.
- Never mix `pin_fb` and pgl on the same frame.
- Logging: `pin_log("x=%d", x)`, `printf` (goes to the kernel log).
- Time: `pin_time_us()`, `pin_time()` (seconds since start), `pin_utc()`.
- libc is small. Available headers: `assert.h` (no-op), `ctype.h`,
  `errno.h`, `fcntl.h` (empty), `math.h`, `setjmp.h`, `stdio.h`, `stdlib.h`,
  `string.h`, `strings.h`, `sys/stat.h`, `time.h`, `unistd.h`, plus clang's
  `stdint.h`, `stddef.h`, `stdarg.h`, `stdbool.h`. Check the header before
  calling anything.

## 4. C++

- Name sources `*.cpp` (or `.cc`, `.cxx`). `pin new --lang cpp` sets
  `"sources": ["src/*.cpp"]`. Standard: `build.cxx_std` (default `c++17`).
- Always compiled with `-fno-exceptions -fno-rtti`. No `try`/`throw`, no
  `dynamic_cast`, no `typeid`.
- Headers that exist (`include/c++/`): `<algorithm>` (subset: min/max/clamp,
  fill, copy, find, count, sort, lower_bound, ...), `<array>`, `<utility>`
  (move, forward, swap, pair, ...), `<type_traits>`, `<new>`,
  `<initializer_list>`, `<cassert>`, `<cctype>`, `<climits>`, `<cmath>`,
  `<cstdarg>`, `<cstddef>`, `<cstdint>`, `<cstdio>`, `<cstdlib>`,
  `<cstring>`. Nothing else: **no `<string>`, `<vector>`, `<map>`,
  `<memory>`, `<functional>`, `<iostream>`, `<thread>`.** Write small
  containers yourself or use C arrays and `malloc`.
- `new`/`delete` (incl. aligned and nothrow) use the SDK heap. Out of memory
  in plain `new` calls `pin_panic`.
- Static constructors run before `pin_main`; static destructors and `atexit`
  handlers run at `pin_exit`.
- Wrap SDK headers: they already have `extern "C"`.
- Example: `samples/hello-cpp`.

## 5. Rust

- Read [rust.md](rust.md). Crates in `rust/`: `pinstant-sys` (raw FFI),
  `pinstant` (safe API: fb, input, save, time, log, sys), `pinstant-gl`
  (pgl bindings).
- `#![no_std]`, `extern crate alloc;`, `crate-type = ["staticlib"]`,
  `panic = "abort"`, entry via `pinstant::main!(game)`.
- `pin.json` build: `{"lang": "rust", "cargo": ".", "libs": [...], "stack_size": ..., "data": []}`.
- Needs `rustup target add aarch64-unknown-none`.
- Examples: `samples/hello-rust`, `samples/triangle-rust`.

## 6. Files and saves

- Read-only data: put it in the package with `build.data`; read it with
  `fopen("path", "rb")` or `pin_game_load("path", &len)`.
- Saves: `pin_save_write("slot1.sav", &s, sizeof s)` (atomic),
  `pin_save_read`, `pin_save_load`. Or `fopen("x", "wb")` + `fclose` (atomic
  at `fclose`; always `fclose`).
- libc paths: `save:x` / `/save/x` = save folder, `game:x` / `/game/x` =
  install folder, anything else = overlay (read save then game, write save).
- Keep saves small, versioned (magic + version), and only rewrite on change.
  Never touch `.sync.json`. Details: [files-and-saves.md](files-and-saves.md).

## 7. Lifecycle (required)

- Loop on `!pin_quit_requested()` and call `pin_input_update()` once per frame.
- Save on `PIN_EV_SUSPENDING` and on `PIN_EV_QUIT_REQUEST` (use
  `pin_input_event_hook`). Exit within the grace period (`value` ms).
- On `PIN_EV_RESUMED`, subtract `value` µs from game time.
- Home (HID 0x4A) is reserved; never bind it.
- Present/vsync may block while paused; do not treat that as a hang.
- One save path: `if (pin_save_requested()) save();` right after
  `pin_input_update()` covers QUIT_REQUEST and SUSPENDING, whoever asked.
- In-game "Save & quit": `pin_request_quit()`. "Save & return to
  dashboard": `pin_request_suspend()` (fall back to `pin_request_quit()` if
  it returns < 0). Do not save or exit there yourself: the event that
  follows does it. Grey the item out when `pin_can_request_suspend() < 0`.
  Never call them without a player action (a suspend is refused with
  `PIN_E_AGAIN` unless a key or button was pressed in the last 30 s).
  Modal apps and microapps: quit only (suspend is `PIN_E_NOTSUP`). Rust:
  `pinstant::lifecycle`. Sample: `samples/lifecycle`.
- Never go 5 s without presenting or polling events: the app watcher asks the
  player to close a game that does. Before long work without frames call
  `pin_loading(ms)` (max 30000), and `pin_loading(0)` after.
- Details: [architecture.md](architecture.md#lifecycle), [input.md](input.md).

## 8. Verify

1. `pin build` must print a `pin check: OK` line like:
   `pin check: OK  AArch64 static PIE, 3 PT_LOAD, image N bytes, entry 0x..., N R_AARCH64_RELATIVE relocs, ABI v1, SDK 1.0.0`
   and `pin: staged build/pkg/ (<id> v<version>, game, sdk_api 1, ABI 1.0, SDK 1.0.0)`
   (`engine` for engines; an engine-run game prints `engine-run game, format <f>`
   and has no `pin check` line).
2. Any `pin: manifest: ...` line is an error to fix in `pin.json` or `media/`.
3. `pin package` must print `pinpkg: dist/<id>-<version>.tar.zst (...)`.
4. If `pin check` reports relocation types, `DT_NEEDED`, PLT, `DT_RELR` or
   `PT_INTERP`: remove whatever causes it (assembly, `-fno-PIE`, prebuilt
   libraries). Do not edit the linker script.
5. Running on hardware needs a person with a console: `pin run --card <drive>`.
   Say so in your report; do not claim it was tested on hardware unless it was.

## 9. Art

- Five PNGs in `media/`: icon 512x512 opaque, hero 1920x620 opaque (no
  text/logo, subject in the right two-thirds, readable when darkened), logo
  up to 1280x400 transparent and trimmed, card 1280x720 opaque, cover 600x900
  opaque (optional). 8-bit PNG.
- `pin art` writes placeholders for missing files (`--force` overwrites).
  They are valid but plain: tell the user real art is needed before publishing.
- Store-only: `store/screenshots/*.png|jpg` (1920x1080, 3..10),
  `store/video.mp4|webm` (<= 90 s, <= 1080p).
- Never use third-party logos or trademarks. Generate original art or use
  art the user provides with a licence.
- Details: [packaging.md](packaging.md#art).

## 10. Versions

- `manifest.version` is an integer that must **increase on every published
  build**. Bump it before each `pin publish`. `version_name` is free text.

## 11. Licensing

- The SDK is MIT; `licenses/pinstant-sdk.txt` is added to every package
  automatically. Never remove it.
- Set `manifest.license` (SPDX id). Add licence files for your code and every
  third-party component with `build.licenses`.
- GPL code: the whole game must be GPL-compatible, the full source must be
  public, and `links` must contain `{"type": "source", "url": "..."}`.
- Do not include game data you have no right to redistribute. Do not commit
  commercial data files.
- Details: [publishing.md](publishing.md#licences).

## 12. Publishing

1. The user signs in once: `python tools/pinpub/pinpub.py login --token ...`
   (or sets `PINPUB_TOKEN`). Never invent, print or commit tokens.
2. The creator id in the manifest must be registered and owned by the user.
3. Bump `version`, then `pin publish`. That goes to the public store's
   **dev channel**: no review, and only consoles in developer mode (the
   dev Pi) see it. Test builds always go there. **A release
   (`pin publish --channel release`, or `pinpub promote`) needs the user's
   explicit go every time.** Check the `pin: publishing to ..., channel: ...`
   line before the upload. The old NAS store is being retired: don't use it
   unless told to.
4. Check with `python tools/pinpub/pinpub.py status <id>` (add `--json` to parse).
5. Shells and anything with `permissions` wait for admin approval.
   Other stores: `pin publish --store <name|url>` (see `pin stores list`;
   [publishing.md](publishing.md#publishing-to-other-stores)). Never add a
   store or publish to one the user did not name.
6. Ask the user before publishing. Publishing is public and versions cannot
   be reused.

Details: [publishing.md](publishing.md), [marketplace-api.md](marketplace-api.md).

## 13. Never do this

- Never call anything that is not in an SDK header. No POSIX (`open`, `mmap`,
  `pthread`, `fork`, sockets), no `dlopen`, no inline system registers or
  direct hardware access. v1 does not enforce this, but later kernels will.
- Never write to the install folder or outside the save folder.
- Never busy-wait for long without `pin_input_update()`/`pin_yield()`.
- Never read pixels back from GPU buffers in a loop (non-cacheable memory).
- Never edit `pin_abi.h`, the linker script or SDK runtime files to make a
  game build. Fix the game instead, or report the SDK problem.
- Never reuse or lower `version`. Never change a published `id`.
- Never ship placeholder art as final without telling the user.
- Never bind the Home key.
- Never claim hardware testing you did not do.

## 14. Engines and engine-run games

- Engine: `pin new <id> --kind engine --format <f>`; manifest `"type":
  "engine"`, `"provides": [{"format", "name", "kind", "extensions",
  "format_api", "system"?}]`. `kind` is `system` (emulated hardware: fill in
  the `system` block and replace the art in `media/systems/<f>/`) or
  `runtime` (e.g. `doom-wad`). Engines may request only `"net"`.
- Launch info: `#include <pinstant/pin_engine.h>`; `pin_engine_launch()`
  (NULL = opened without a game: show a short notice and exit),
  `pin_engine_content(0)` (main file, read it with `pin_game_load`),
  `pin_engine_manifest_str("title", buf, n)`.
- Roots: game folder read-only (`PIN_ROOT_GAME`), the **game's** save folder
  read-write (`pin_save_*`: battery saves, save states), engine folder
  read-only (`pin_engine_data_load`), engine-wide settings read-write
  (`pin_engine_settings_write/_load`).
- Save states: `pin_state_write(slot, data, len, thumb, w, h)`,
  `pin_state_load/exists/delete`. Start each state with magic + version.
- Overlay tab: `pin_overlay_set(title, items, n)` with `struct
  pin_overlay_item` (BUTTON, TOGGLE, CHOICE, SLIDER, INFO, SLOTS, HEADER);
  after `pin_input_update()` drain `pin_overlay_next(&ev)` (`ev.code` = item
  id); update with `pin_overlay_update`. Don't run emulation while
  `pin_paused()`. Never draw into the overlay.
- Engine-run game: `pin new <id> --kind engine-game --format <f> --content
  <file>`; manifest `requires` + `content` (main first), no code. Only
  package content you may redistribute.
- No `dlopen`: libretro cores are compiled into the engine. The core's
  licence covers the engine (GPL core = GPL engine + source link).
- Details: [making-an-engine.md](making-an-engine.md).
