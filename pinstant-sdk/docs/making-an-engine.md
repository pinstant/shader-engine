# Making an engine

An **engine** is a native Pinstant program that runs games in some
**format**: a NES emulator runs `nes` games, a Doom source port runs
`doom-wad` games, a Z-machine interpreter runs `zcode` games. Engines are
installed like games but are **never shown as games**. Players see the games
that run on them. (PLATFORM_PLAN.md section 6d.)

There are two kinds of package:

| Package | `type` | Has code? | Key fields |
|---|---|---|---|
| Engine | `"engine"` | yes, `game.elf` | `provides` |
| Engine-run game | `"game"` | no | `requires`, `content` |

```sh
pin new com.example.nes   nes   --kind engine      --format nes --ext nes   # C (add --lang cpp|rust)
pin new com.example.mygame mygame --kind engine-game --format nes --content mygame.nes
```

## The engine manifest

```json
"manifest": {
  "id": "com.example.nes", "title": "Example NES", "type": "engine",
  "category": "Engines",
  "provides": [
    {"format": "nes", "name": "NES", "extensions": [".nes"], "format_api": 1}
  ],
  ...
}
```

- `format`: short lowercase id, `[a-z0-9-]{1,32}`. The marketplace keeps a
  registry of formats. The first engine to publish a format names it, and
  admins curate the list. Reuse an existing id when your engine runs the
  same files as another engine.
- `name`: what players see ("Needs an engine for **NES**"), at most 31
  characters.
- `extensions`: the file types the engine opens, lowercase with the dot.
  These are informational in v1. Later they will be used for
  player-supplied content.
- `format_api`: your engine's version of the contract for this format,
  starting at 1. Bump it only when you need new game manifest fields that
  older engines don't understand.
- One engine may provide several formats, such as `gb` and `gbc`.
- Engines are normal, unprivileged programs. The only permission they may
  request is `net`, and requesting it means an admin must approve the
  engine.
- Everything else (art, rating, creator, links, licence) works as for
  games. Engine art shows in the store's **Engines** category and in
  Settings › Engines.

### Systems and runtimes

Every format has a `kind` (PLATFORM_PLAN.md 6e):

| Kind | Meaning | Examples |
|---|---|---|
| `"system"` | emulated hardware | `atari-2600`, `nes`, `gb` |
| `"runtime"` (the default) | game data for an engine that is not emulating hardware | `doom-wad`, `zcode`, PICO-8-style carts |

Games of a `system` format are **emulated games**. The marketplace and the
dashboard tag them `emulated` and show the system as a filter. Native games
are tagged `native`. Neither tag goes in a manifest.

A `system` format carries the system's metadata and art **in the engine
package**, so the dashboard's Systems view works offline:

```json
{"format": "atari-2600", "name": "Atari 2600", "kind": "system",
 "extensions": [".a26"], "format_api": 1,
 "system": {"name": "Atari 2600", "maker": "Atari", "year": 1977, "generation": 2,
            "description": "...",
            "media": {"icon": "media/systems/atari-2600/icon.png",
                      "hero": "media/systems/atari-2600/hero.png",
                      "logo": "media/systems/atari-2600/logo.png",
                      "card": "media/systems/atari-2600/card.png"}}}
```

- The art has the same sizes and rules as game art (see
  [packaging.md](packaging.md#art)): icon 512x512, hero 1920x620, logo
  transparent at most 1280x400, card 1280x720.
- `pin new --kind engine --system-name "Atari 2600"` writes this block with
  TODO fields and placeholder art. `pin build` warns until you replace the
  TODOs.
- Use `--format-kind runtime` for formats that aren't hardware.
- The marketplace registry may curate or override system metadata.
- Official console logos are trademarks. Use original art unless the user
  decides otherwise and the rights are clear.

Any manifest may also have `"tags": ["homebrew", "arcade"]`: at most 10,
each `[a-z0-9-]`. The `pin new --tags` option sets them.

## The engine-run game manifest

```json
"manifest": {
  "id": "com.example.mygame", "title": "My Game", "type": "game",
  "requires": {"format": "nes"},
  "content": ["content/mygame.nes"],
  ...
}
"build": {"data": [{"from": "content", "to": "content"}]}
```

- No `entry` and no `sdk_api`: `pin build` has nothing to compile. It only
  stages the files.
- `content` lists the files the engine needs, **main file first**. You can
  list more files, for example extra discs or a PWAD after the IWAD. Paths
  are relative to the package. Every listed file must be in the package.
- You may add `"format_api": N` to `requires` if the game needs a newer
  engine contract.
- Rights: only package content that you may redistribute (your own game,
  freeware or shareware whose terms allow it). The marketplace reviews this.

## How a game is launched

The dashboard only knows the formats that an installed engine provides.
Games whose format has no engine don't appear in Home or Games; Library and
the store show "Needs an engine for NES" with an Install button. When the
player starts an engine-run game:

1. The kernel picks the **default engine** for the format.
   - The default is stored in the card file `pinstant/system/engines.json`
     as `{"defaults": {"nes": "<engine id>"}}`, and the player changes it in
     Settings › Engines.
   - If that engine isn't installed, or no default is set, the kernel uses
     the installed engine with the smallest id that provides the format.
2. The kernel starts that engine with `pin_boot.app_type == PIN_APP_ENGINE`
   and `pin_boot.engine` pointing at `struct pin_engine_launch`. That struct
   holds:
   - the format and `format_api`;
   - the game's id, version and full `manifest.json` text;
   - the `content` paths.
3. File roots while the engine runs:

| Root | Folder | Access | Use |
|---|---|---|---|
| `PIN_ROOT_GAME` | the **game's** folder | read-only | content files (`pin_game_load`, `fopen("rom.nes")`) |
| `PIN_ROOT_SAVE` | the **game's** save folder | read-write | battery saves, save states, per-game settings (`pin_save_*`, `fopen("x","wb")`) |
| `PIN_ROOT_ENGINE` | the engine's own folder | read-only | data you ship: BIOS files, shaders, fonts (`pin_engine_data_load`) |
| `PIN_ROOT_ENGINE_SAVE` | `/pinstant/saves/<engine id>/` | read-write | engine-wide settings (`pin_engine_settings_write/_load`) |

Because saves live in the **game's** save folder, cloud save sync (section 8)
works per game with no engine-specific code. If the player switches engines,
the new engine sees the same folder. Use plain, documented file names
(`battery.sav`) where an emulator community has a convention.

An engine opened on its own (`pin_engine_launch()` returns NULL) should show
a short "start a game from the dashboard" screen or its settings, then exit.

```c
#include <pinstant/pin.h>
#include <pinstant/pin_engine.h>

int pin_main(int argc, char **argv)
{
    const struct pin_engine_launch *l = pin_engine_launch();
    if (!l) return show_about_screen();
    size_t len;
    void *rom = pin_game_load(pin_engine_content(0), &len);
    char title[64];
    pin_engine_manifest_str("title", title, sizeof title);
    ...
}
```

## Saves and save states

Engines own their saves:

- **Battery or in-game saves:** write them to the game's save folder with
  `pin_save_write("battery.sav", ...)`. It is atomic: the data goes to a
  `.pin-tmp` file, which is synced and then renamed over the old one. Only
  rewrite a save when it changed, for example when the game's save RAM goes
  quiet for a second.
- **Save states:** `pin_state_write(slot, data, len, thumb, w, h)` writes
  `states/<slot>.state` and `states/<slot>.thumb` (XRGB8888, at most
  320x180) atomically. The matching calls are `pin_state_load`,
  `pin_state_exists`, `pin_state_delete`, and `pin_state_show_thumb(item,
  slot)` (which hands the thumbnail to the overlay).
  - Keep states small: compress them if they are bigger than about 1 MB.
    They are synced, and the save quota applies (section 8).
  - Start the state with a magic number and a version, so the engine can
    reject states from a different engine or version.
- **Flush on suspend and quit:** save on `PIN_EV_SUSPENDING` and
  `PIN_EV_QUIT_REQUEST` exactly like a game does (see
  [architecture.md](architecture.md#lifecycle)).

## The overlay tab

A running engine may add **one tab** to the system overlay, the menu the
Home key opens. The tab is **declarative**:

- You give the kernel a list of items.
- The kernel draws them in the system style and handles focus and input.
- You get events back.
- You never draw into the overlay.

| Kind | Shows | Event |
|---|---|---|
| `PIN_OVI_BUTTON` | label (+ `text` hint) | `ACTIVATE` |
| `PIN_OVI_TOGGLE` | on/off (`value` 0/1) | `CHANGE`, `value` = new |
| `PIN_OVI_CHOICE` | one of `text`'s `\n`-separated options | `CHANGE`, `value` = index |
| `PIN_OVI_SLIDER` | `value` in `min..max` by `step` | `CHANGE` |
| `PIN_OVI_INFO` | label + read-only `text` | none |
| `PIN_OVI_SLOTS` | `max` save-state slots (<= 16) with thumbnails; `text` = one line per slot, `""` = empty | `ACTIVATE`, `value` = slot, `value2` = `PIN_OVSLOT_SAVE/LOAD/DELETE` |
| `PIN_OVI_HEADER` | section heading | none |

Flags:

| Flag | Effect |
|---|---|
| `PIN_OVF_DISABLED` | The item is shown greyed out. |
| `PIN_OVF_HIDDEN` | The item is not shown. |
| `PIN_OVF_RESUMES` | Activating the item also closes the overlay, for example "Load state" or "Reset". |
| `PIN_OVF_CONFIRM` | The kernel asks "Are you sure?" before sending the event. |

Ids are yours (1..65535) and come back in `event.code`.

```c
static char slots_text[64];
static struct pin_overlay_item items[] = {
    { .id = 1, .kind = PIN_OVI_SLOTS,  .max = 4, .label = "Save states", .text = slots_text },
    { .id = 2, .kind = PIN_OVI_CHOICE, .label = "Scaling", .text = "Sharp\nSmooth" },
    { .id = 3, .kind = PIN_OVI_BUTTON, .flags = PIN_OVF_CONFIRM | PIN_OVF_RESUMES, .label = "Reset" },
};
pin_overlay_set("My NES", items, 3);       /* the kernel copies everything */
...
pin_input_update();
struct pin_event ev;
while (pin_overlay_next(&ev)) { ... handle, then pin_overlay_update(&items[i]); }
```

- `pin_overlay_set` replaces the whole tab. `count` = 0 removes it.
- `pin_overlay_update` changes one item, matched by id.
- `pin_overlay_slot_image` sets a slot thumbnail; NULL pixels clear it.
- **While the overlay is open, the game is paused.** Your present or vsync
  call blocks until the overlay closes, **except** that it returns early
  when an overlay event is queued. So the normal loop keeps working:
  1. `pin_input_update` collects the event.
  2. Your code handles it, for example by writing the state and updating
     the slot text and thumbnail.
  3. The next present blocks again.

  Don't advance emulation while `pin_paused()` is true.
- On kernels without the overlay calls the wrappers return `PIN_E_NOSYS`.
  The engine should still run; save states are then simply unavailable.
- Native games may use the same API.

## Settings › Engines

- Settings › Engines lists each format that installed engines provide, with
  its engines and the default. Shells read this list with
  `pin_shell_format_count/get` and set the default with
  `pin_shell_format_set_default` (which writes `engines.json`). libpinsys
  provides the same information to SDK-built shells.
- Later, a game's details page may get a per-game engine override.

## Wrapping a libretro core

[libretro](https://docs.libretro.com/development/cores/developing-cores/) is
the emulator plug-in API that RetroArch uses. Hundreds of cores implement
it, so wrapping cores is the quickest way to get many formats. A generic
libretro **front-end engine** is the planned next step for the platform.
Until it exists, you can wrap one core yourself:

- **Static linking only.** The Pinstant kernel has no `dlopen`, so compile
  the core's sources into your engine (`build.sources`, its defines in
  `build.defines`). Build it as C with the SDK libc. Cores that need
  threads, `mmap` or C++ exceptions need porting first (see
  [porting-guide.md](porting-guide.md)).
- **Mapping:**

  | libretro | Pinstant |
  |---|---|
  | `retro_load_game` (path or data) | `pin_game_load(pin_engine_content(0))`; pass `data`/`size`, or `path` if `need_fullpath` (libc `fopen` reads the game folder) |
  | `RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY` | `"/engine"`: ship BIOS files you may redistribute in the engine package and read them through `PIN_ROOT_ENGINE` (libc `game:`-style path or `pin_engine_data_load`) |
  | `RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY` | the game's save folder (`save:`) |
  | `retro_get_memory_data(RETRO_MEMORY_SAVE_RAM)` | write it to `battery.sav` with `pin_save_write` when it changes and on suspend/quit; load it after `retro_load_game` |
  | `retro_serialize_size` / `retro_serialize` / `retro_unserialize` | `pin_state_write` / `pin_state_load` from the `PIN_OVI_SLOTS` item |
  | `retro_video_refresh` (XRGB8888 / RGB565) | convert into a `pin_fb`, or upload it as a pgl texture and draw it scaled; `pin_fb_present` / `pgl_swap` |
  | `retro_input_state` | `pin_key_down` (pads later) |
  | `retro_audio_sample_batch` | drop the samples for now (audio is `PIN_E_NOSYS` in v1) |
  | core options (`RETRO_ENVIRONMENT_SET_CORE_OPTIONS*`) | `PIN_OVI_CHOICE` items; keep the values in `pin_engine_settings_write` |
  | `retro_run` pacing | one `retro_run` per 60 Hz present; skip it while `pin_paused()` |

- **Licences:** the libretro API header (`libretro.h`) is MIT. Each core has
  its own licence, and that licence covers your whole engine. Many cores are
  GPL: then the engine must be GPL, with `links` containing the source URL
  (see [publishing.md](publishing.md)). Some cores are non-commercial only;
  check before you publish.

## Checklist

- `pin new --kind engine` and set `provides`. `pin build` must print
  `pin check: OK` and `(…, engine, sdk_api 1, …)`.
- Make a test game with `pin new --kind engine-game --format <yours>`.
- Write saves and states to the game's save folder, atomically, small.
- Add an overlay tab with save states and the options players need. Keep
  emulation paused while the overlay is open.
- Handle `pin_engine_launch() == NULL`.
- Set the licence and attributions for every core or library you use.
- Hardware test: install the engine and the game package on a card (`pin
  run --card`). Say whether it was tested on hardware.
